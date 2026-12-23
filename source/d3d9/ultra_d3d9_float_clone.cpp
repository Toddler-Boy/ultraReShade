/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <algorithm>
#include <atomic>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <utility>

#include <reshade_ultra_host_names.h>

#include "com_ptr.hpp"
#include "com_utils.hpp"
#include "dll_log.hpp"
#include "ultra_d3d9_calls.hpp"
#include "ultra_d3d9_float_clone.hpp"
#include "ultra_float_clone.hpp"

//-----------------------------------------------------------------------------

namespace reshade::ultra::d3d9::floatClone
{
	namespace
	{
		// A tagged render target, the game's own by address, with its clone once it has one. A plain surface has no texture
		struct Image
		{
			IDirect3DTexture9*			texture = nullptr;
			IDirect3DSurface9*			surface = nullptr;
			D3DSURFACE_DESC				desc {};
			com_ptr<IDirect3DTexture9>	cloneTexture;
			com_ptr<IDirect3DSurface9>	clone;
			bool						isFailed = false;
		};

		// Lives as long as the process: a destruction callback can come after everything else is gone
		struct Tables
		{
			std::shared_mutex											lock;
			std::unordered_map<const void*, std::unique_ptr<Image>>		images;		// by the game's surface
			std::unordered_map<const void*, Image*>						known;		// by each of its four objects
		};

		[[ nodiscard ]] Tables& tables ()
		{
			static auto*	t = new Tables;
			return *t;
		}

		std::atomic<size_t>		tagged { 0 };
		std::atomic<size_t>		cloned { 0 };
		std::atomic<bool>		isPauseAsked { false };
		bool					isPaused = false;		// this frame

		[[ nodiscard ]] Image* imageOf ( const void* object )
		{
			if ( object == nullptr || tagged.load ( std::memory_order_relaxed ) == 0 )
				return nullptr;
			auto&				t = tables ();
			std::shared_lock	lock ( t.lock );
			const auto			it = t.known.find ( object );
			return it != t.known.end () ? it->second : nullptr;
		}

		// As imageOf, for binds: null as long as nothing has a clone
		[[ nodiscard ]] Image* clonedOf ( const void* object )
		{
			auto* const	image = cloned.load ( std::memory_order_relaxed ) != 0 ? imageOf ( object ) : nullptr;
			return image != nullptr && image->clone != nullptr ? image : nullptr;
		}

		void forget ( IDirect3DSurface9* surface )
		{
			std::unique_ptr<Image>	gone;		// let go after the lock
			auto&					t = tables ();
			std::unique_lock		lock ( t.lock );
			const auto				it = t.images.find ( surface );
			if ( it == t.images.end () )
				return;
			gone = std::move ( it->second );
			t.images.erase ( it );
			std::erase_if ( t.known, [ image = gone.get () ] ( const auto& k ) { return k.second == image; } );
			tagged.fetch_sub ( 1, std::memory_order_relaxed );
			if ( gone->clone != nullptr )
				cloned.fetch_sub ( 1, std::memory_order_relaxed );
		}

		[[ nodiscard ]] uint32_t formatBitOf ( D3DFORMAT f )
		{
			switch ( f )
			{
				case D3DFMT_A8R8G8B8:
				case D3DFMT_X8R8G8B8:
				case D3DFMT_A8B8G8R8:
				case D3DFMT_X8B8G8R8:		return reshade::host::float_format::rgba8;
				case D3DFMT_A2R10G10B10:
				case D3DFMT_A2B10G10R10:	return reshade::host::float_format::rgb10a2;
				case D3DFMT_A16B16G16R16:	return reshade::host::float_format::rgba16;
				default:					return 0;
			}
		}

		[[ nodiscard ]] bool isInRule ( const D3DSURFACE_DESC& desc )
		{
			return desc.Pool == D3DPOOL_DEFAULT && ( desc.Usage & D3DUSAGE_RENDERTARGET ) != 0 && ( desc.Usage & D3DUSAGE_AUTOGENMIPMAP ) == 0
				   && ( formatBitOf ( desc.Format ) & reshade::ultra::floatClone::ruleFormats () ) != 0;
		}

		void tag ( IDirect3DTexture9* texture, IDirect3DSurface9* surface, const D3DSURFACE_DESC& desc )
		{
			auto	image = std::make_unique<Image> ();
			image->texture = texture;
			image->surface = surface;
			image->desc = desc;

			forget ( surface );
			auto&				t = tables ();
			std::unique_lock	lock ( t.lock );
			t.known[ surface ] = image.get ();
			if ( texture != nullptr )
				t.known[ texture ] = image.get ();
			t.images[ surface ] = std::move ( image );
			tagged.fetch_add ( 1, std::memory_order_relaxed );
		}

		[[ nodiscard ]] bool makeClone ( IDirect3DDevice9* d, Image& image )
		{
			if ( image.clone != nullptr || image.isFailed )
				return image.clone != nullptr;

			const auto&					desc = image.desc;
			com_ptr<IDirect3DTexture9>	texture;
			com_ptr<IDirect3DSurface9>	surface;
			auto						r = D3D_OK;
			if ( image.texture == nullptr )
				r = below::CreateRenderTarget::call ( d, desc.Width, desc.Height, D3DFMT_A16B16G16R16F, desc.MultiSampleType, desc.MultiSampleQuality, FALSE, &surface, nullptr );
			else if ( r = below::CreateTexture::call ( d, desc.Width, desc.Height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A16B16G16R16F, D3DPOOL_DEFAULT, &texture, nullptr ); SUCCEEDED ( r ) )
				r = texture->GetSurfaceLevel ( 0, &surface );
			if ( SUCCEEDED ( r ) )
				r = below::StretchRect::call ( d, image.surface, nullptr, surface.get (), nullptr, D3DTEXF_NONE );
			if ( FAILED ( r ) )
			{
				image.isFailed = true;
				reshade::log::message ( reshade::log::level::warning, "Float clone: a %u x %u render target gets none, the game keeps its own (0x%08lX)", desc.Width, desc.Height,
										static_cast<unsigned long> ( r ) );
				return false;
			}

			auto&				t = tables ();
			std::unique_lock	lock ( t.lock );
			image.cloneTexture = std::move ( texture );
			image.clone = std::move ( surface );
			t.known[ image.clone.get () ] = &image;
			if ( image.cloneTexture != nullptr )
				t.known[ image.cloneTexture.get () ] = &image;
			cloned.fetch_add ( 1, std::memory_order_relaxed );
			return true;
		}

		// A new first target sets the viewport and the scissor rectangle to its whole
		void replaceTarget ( IDirect3DDevice9* d, DWORD index, IDirect3DSurface9* target )
		{
			D3DVIEWPORT9	viewport {};
			RECT			scissor {};
			(void) d->GetViewport ( &viewport );
			(void) d->GetScissorRect ( &scissor );
			(void) below::SetRenderTarget::call ( d, index, target );
			(void) d->SetViewport ( &viewport );
			(void) d->SetScissorRect ( &scissor );
		}

		// Everything bound that has a clone: the clone, or while paused the game's own
		void rebind ( IDirect3DDevice9* d )
		{
			for ( DWORD i = 0; i < 4; ++i )
			{
				com_ptr<IDirect3DSurface9>	target;
				if ( FAILED ( below::GetRenderTarget::call ( d, i, &target ) ) )
					continue;
				if ( const auto* const image = clonedOf ( target.get () ); image != nullptr )
					if ( auto* const wanted = isPaused ? image->surface : image->clone.get (); wanted != target.get () )
						replaceTarget ( d, i, wanted );
			}
			for ( DWORD i = 0; i < 20; ++i )
			{
				const auto						sampler = i < 16 ? i : D3DVERTEXTEXTURESAMPLER0 + i - 16;
				com_ptr<IDirect3DBaseTexture9>	texture;
				if ( FAILED ( below::GetTexture::call ( d, sampler, &texture ) ) )
					continue;
				if ( const auto* const image = clonedOf ( texture.get () ); image != nullptr )
					if ( auto* const wanted = isPaused ? image->texture : image->cloneTexture.get (); wanted != texture.get () )
						(void) below::SetTexture::call ( d, sampler, wanted );
			}
		}
	}

	//-----------------------------------------------------------------------------

	void setPaused ( bool paused )
	{
		isPauseAsked.store ( paused, std::memory_order_relaxed );
	}

	void noteTexture ( IDirect3DTexture9* texture )
	{
		D3DSURFACE_DESC				desc {};
		com_ptr<IDirect3DSurface9>	surface;
		if ( texture->GetLevelCount () != 1 || FAILED ( texture->GetLevelDesc ( 0, &desc ) ) || ! isInRule ( desc ) || FAILED ( texture->GetSurfaceLevel ( 0, &surface ) ) )
			return;
		tag ( texture, surface.get (), desc );
		register_destruction_callback_d3d9 ( texture, [ own = surface.get () ] () { forget ( own ); } );
	}

	void noteSurface ( IDirect3DSurface9* surface )
	{
		D3DSURFACE_DESC	desc {};
		if ( FAILED ( surface->GetDesc ( &desc ) ) || ! isInRule ( desc ) )
			return;
		tag ( nullptr, surface, desc );
		register_destruction_callback_d3d9 ( surface, [ surface ] () { forget ( surface ); } );
	}

	IDirect3DBaseTexture9* toUse ( IDirect3DBaseTexture9* texture )
	{
		const auto* const	image = isPaused ? nullptr : clonedOf ( texture );
		return image != nullptr ? image->cloneTexture.get () : texture;
	}

	IDirect3DSurface9* toUse ( IDirect3DSurface9* surface )
	{
		const auto* const	image = isPaused ? nullptr : clonedOf ( surface );
		return image != nullptr ? image->clone.get () : surface;
	}

	void toGame ( IDirect3DBaseTexture9** texture )
	{
		const auto* const	image = clonedOf ( *texture );
		if ( image == nullptr || image->texture == *texture )
			return;
		image->texture->AddRef ();
		( *texture )->Release ();
		*texture = image->texture;
	}

	void toGame ( IDirect3DSurface9** surface )
	{
		const auto* const	image = clonedOf ( *surface );
		if ( image == nullptr || image->surface == *surface )
			return;
		image->surface->AddRef ();
		( *surface )->Release ();
		*surface = image->surface;
	}

	void noteTarget ( State& state, DWORD index, IDirect3DSurface9* gameTarget )
	{
		if ( index >= state.isPending.size () )
			return;
		const auto* const	image = imageOf ( gameTarget );
		state.isPending[ index ] = image != nullptr && image->clone == nullptr && ! image->isFailed;
	}

	void beforeDraw ( IDirect3DDevice9* d, State& state )
	{
		if ( ! state.isTrigger || isPaused || ! std::ranges::contains ( state.isPending, true ) )
			return;
		auto	isMade = false;
		for ( DWORD i = 0; i < state.isPending.size (); ++i )
		{
			com_ptr<IDirect3DSurface9>	target;
			if ( ! std::exchange ( state.isPending[ i ], false ) || FAILED ( below::GetRenderTarget::call ( d, i, &target ) ) )
				continue;
			if ( auto* const image = imageOf ( target.get () ); image != nullptr )
				isMade = makeClone ( d, *image ) || isMade;
		}
		if ( isMade )
			rebind ( d );
	}

	void frameBegins ( IDirect3DDevice9* d )
	{
		if ( const auto asked = isPauseAsked.load ( std::memory_order_relaxed ); std::exchange ( isPaused, asked ) != asked )
			rebind ( d );
	}

	void beforeCopy ( IDirect3DDevice9* d, IDirect3DSurface9* source, IDirect3DSurface9* dest )
	{
		if ( isPaused || clonedOf ( source ) == nullptr )
			return;
		if ( auto* const image = imageOf ( dest ); image != nullptr && image->clone == nullptr && makeClone ( d, *image ) )
			rebind ( d );
	}

	void fillGame ( IDirect3DDevice9* d, IDirect3DSurface9* surface )
	{
		if ( const auto* const image = isPaused ? nullptr : clonedOf ( surface ); image != nullptr )
			(void) below::StretchRect::call ( d, image->clone.get (), nullptr, image->surface, nullptr, D3DTEXF_NONE );
	}

	void fillClone ( IDirect3DDevice9* d, const void* textureOrSurface )
	{
		if ( const auto* const image = isPaused ? nullptr : clonedOf ( textureOrSurface ); image != nullptr )
			(void) below::StretchRect::call ( d, image->surface, nullptr, image->clone.get (), nullptr, D3DTEXF_NONE );
	}
}
