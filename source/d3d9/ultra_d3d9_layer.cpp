/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <array>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <mutex>
#include <shared_mutex>
#include <type_traits>
#include <unordered_map>
#include <utility>

#include <Windows.h>

#include "addon_manager.hpp"
#include "com_ptr.hpp"
#include "dll_log.hpp"
#include "hook_manager.hpp"
#include "reshade_ultra.hpp"
#include "ultra_d3d9_calls.hpp"
#include "ultra_d3d9_float_clone.hpp"
#include "ultra_d3d9_layer.hpp"
#include "ultra_float_clone.hpp"

//-----------------------------------------------------------------------------

namespace reshade::ultra::d3d9
{
	void**	deviceTable = nullptr;

	namespace
	{
		//---------------------------------------------------------------------
		// The tables

		struct Entry
		{
			size_t	place;
			void*	ours;
		};

		// A class's table and ours above it. An entry that is none of ours jumps to whatever stands in the class's at the time of the call
		struct Layered
		{
			void**	below = nullptr;
			void**	above = nullptr;

			[[ nodiscard ]] bool make ( void** table, std::initializer_list<Entry> ours );
			void put ( void* object ) const		{ *static_cast<void***> ( object ) = above; }
		};

		[[ nodiscard ]] void** tableOf ( void* object )
		{
			return *static_cast<void***> ( object );
		}

		[[ nodiscard ]] bool isCode ( const void* p )
		{
			MEMORY_BASIC_INFORMATION	info {};
			return VirtualQuery ( p, &info, sizeof info ) != 0 && info.State == MEM_COMMIT
				   && ( info.Protect & ( PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY ) ) != 0;
		}

		bool Layered::make ( void** table, std::initializer_list<Entry> ours )
		{
			// Before the functions stand the object's offset and its type
			constexpr size_t	before = 2;
#if defined ( _M_IX86 )
			constexpr size_t	jumpSize = 8;		// jmp [entry]
#else
			constexpr size_t	jumpSize = 16;		// mov r11, entry; jmp [r11]
#endif
			size_t	count = 0;
			while ( isCode ( table[ count ] ) )
				++count;

			const auto	tableSize = ( before + count ) * sizeof ( void* );
			auto* const	memory = static_cast<uint8_t*> ( VirtualAlloc ( nullptr, tableSize + count * jumpSize, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE ) );
			if ( memory == nullptr )
				return false;

			auto** const	made = reinterpret_cast<void**> ( memory ) + before;
			std::memcpy ( memory, table - before, before * sizeof ( void* ) );
			for ( size_t i = 0; i < count; ++i )
			{
				auto* const		jump = memory + tableSize + i * jumpSize;
				const auto		entry = reinterpret_cast<uintptr_t> ( table + i );
#if defined ( _M_IX86 )
				constexpr std::array<uint8_t, 2>	code { 0xFF, 0x25 };
				std::memcpy ( jump, code.data (), code.size () );
				std::memcpy ( jump + 2, &entry, sizeof entry );
#else
				constexpr std::array<uint8_t, 13>	code { 0x49, 0xBB, 0, 0, 0, 0, 0, 0, 0, 0, 0x41, 0xFF, 0x23 };
				std::memcpy ( jump, code.data (), code.size () );
				std::memcpy ( jump + 2, &entry, sizeof entry );
#endif
				made[ i ] = jump;
			}
			for ( const auto& e : ours )
				made[ e.place ] = e.ours;

			DWORD	protection = 0;
			if ( ! VirtualProtect ( memory, tableSize + count * jumpSize, PAGE_EXECUTE_READ, &protection ) )
				return false;
			below = table;
			above = made;
			return true;
		}

		Layered		devices;
		Layered		swapChains;

		//---------------------------------------------------------------------
		// The device

		// Inside one of the game's calls the device is seen as it is
		thread_local bool	isInside = false;

		class Inside
		{
		public:
			Inside () : before ( std::exchange ( isInside, true ) ) {}
			~Inside ()	{ isInside = before; }

			Inside ( const Inside& ) = delete;
			Inside& operator= ( const Inside& ) = delete;

		private:
			bool	before;
		};

		// A game has one device; a new one starts over
		floatClone::State			state;
		IDirect3DPixelShader9*		gameShader = nullptr;		// the add-on's is bound in its place, else null; an address only

		std::shared_mutex									shaderLock;
		std::unordered_map<const void*, uint32_t>			shaderHashes;

		void startOver ()
		{
			state = {};
			gameShader = nullptr;
		}

		[[ nodiscard ]] uint32_t hashOf ( IDirect3DPixelShader9* shader )
		{
			if ( shader == nullptr )
				return 0;
			std::shared_lock	lock ( shaderLock );
			const auto			it = shaderHashes.find ( shader );
			return it != shaderHashes.end () ? it->second : 0;
		}

		// Up to the end token
		[[ nodiscard ]] size_t sizeOf ( const DWORD* code )
		{
			constexpr DWORD	comment = 0xFFFE, end = 0x0000FFFF;
			size_t			i = 1;
			while ( code[ i ] != end )
				i += ( code[ i ] & 0xFFFF ) == comment ? 1 + ( code[ i ] >> 16 & 0x7FFF ) : 1;
			return ( i + 1 ) * sizeof ( DWORD );
		}

		HRESULT STDMETHODCALLTYPE onReset ( IDirect3DDevice9* d, D3DPRESENT_PARAMETERS* p )
		{
			const Inside	inside;
			startOver ();
			return below::Reset::call ( d, p );
		}

		HRESULT STDMETHODCALLTYPE onResetEx ( IDirect3DDevice9Ex* d, D3DPRESENT_PARAMETERS* p, D3DDISPLAYMODEEX* mode )
		{
			const Inside	inside;
			startOver ();
			return below::ResetEx::call ( d, p, mode );
		}

		HRESULT STDMETHODCALLTYPE onPresent ( IDirect3DDevice9* d, const RECT* from, const RECT* to, HWND window, const RGNDATA* dirty )
		{
			const Inside	inside;
			const auto		r = below::Present::call ( d, from, to, window, dirty );
			floatClone::frameBegins ( d );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onPresentEx ( IDirect3DDevice9Ex* d, const RECT* from, const RECT* to, HWND window, const RGNDATA* dirty, DWORD flags )
		{
			const Inside	inside;
			const auto		r = below::PresentEx::call ( d, from, to, window, dirty, flags );
			floatClone::frameBegins ( d );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onPresentChain ( IDirect3DSwapChain9* s, const RECT* from, const RECT* to, HWND window, const RGNDATA* dirty, DWORD flags )
		{
			using Function = HRESULT ( STDMETHODCALLTYPE* ) ( IDirect3DSwapChain9*, const RECT*, const RECT*, HWND, const RGNDATA*, DWORD );
			const auto		isGames = ! isInside;
			const Inside	inside;
			const auto		r = reinterpret_cast<Function> ( swapChains.below[ 3 ] ) ( s, from, to, window, dirty, flags );
			if ( com_ptr<IDirect3DDevice9> d; isGames && SUCCEEDED ( s->GetDevice ( &d ) ) )
				floatClone::frameBegins ( d.get () );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onCreateTexture ( IDirect3DDevice9* d, UINT width, UINT height, UINT levels, DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9** out,
													HANDLE* shared )
		{
			const auto	r = below::CreateTexture::call ( d, width, height, levels, usage, format, pool, out, shared );
			if ( SUCCEEDED ( r ) && ! isInside && ( usage & D3DUSAGE_RENDERTARGET ) != 0 && shared == nullptr )
				floatClone::noteTexture ( *out );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onCreateRenderTarget ( IDirect3DDevice9* d, UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE samples, DWORD quality, BOOL lockable,
														 IDirect3DSurface9** out, HANDLE* shared )
		{
			const auto	r = below::CreateRenderTarget::call ( d, width, height, format, samples, quality, lockable, out, shared );
			if ( SUCCEEDED ( r ) && ! isInside && lockable == FALSE && shared == nullptr )
				floatClone::noteSurface ( *out );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onCreateRenderTargetEx ( IDirect3DDevice9Ex* d, UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE samples, DWORD quality, BOOL lockable,
														   IDirect3DSurface9** out, HANDLE* shared, DWORD usage )
		{
			const auto	r = below::CreateRenderTargetEx::call ( d, width, height, format, samples, quality, lockable, out, shared, usage );
			if ( SUCCEEDED ( r ) && ! isInside && lockable == FALSE && shared == nullptr )
				floatClone::noteSurface ( *out );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onUpdateSurface ( IDirect3DDevice9* d, IDirect3DSurface9* source, const RECT* rect, IDirect3DSurface9* dest, const POINT* at )
		{
			if ( ! isInside )
				floatClone::fillGame ( d, dest );
			const auto	r = below::UpdateSurface::call ( d, source, rect, dest, at );
			if ( SUCCEEDED ( r ) && ! isInside )
				floatClone::fillClone ( d, dest );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onUpdateTexture ( IDirect3DDevice9* d, IDirect3DBaseTexture9* source, IDirect3DBaseTexture9* dest )
		{
			const auto	r = below::UpdateTexture::call ( d, source, dest );
			if ( SUCCEEDED ( r ) && ! isInside )
				floatClone::fillClone ( d, dest );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onGetRenderTargetData ( IDirect3DDevice9* d, IDirect3DSurface9* source, IDirect3DSurface9* dest )
		{
			if ( ! isInside )
				floatClone::fillGame ( d, source );
			return below::GetRenderTargetData::call ( d, source, dest );
		}

		HRESULT STDMETHODCALLTYPE onStretchRect ( IDirect3DDevice9* d, IDirect3DSurface9* source, const RECT* from, IDirect3DSurface9* dest, const RECT* to, D3DTEXTUREFILTERTYPE filter )
		{
			if ( isInside )
				return below::StretchRect::call ( d, source, from, dest, to, filter );
			floatClone::beforeCopy ( d, source, dest );
			return below::StretchRect::call ( d, floatClone::toUse ( source ), from, floatClone::toUse ( dest ), to, filter );
		}

		HRESULT STDMETHODCALLTYPE onColorFill ( IDirect3DDevice9* d, IDirect3DSurface9* surface, const RECT* rect, D3DCOLOR color )
		{
			return below::ColorFill::call ( d, isInside ? surface : floatClone::toUse ( surface ), rect, color );
		}

		HRESULT STDMETHODCALLTYPE onSetRenderTarget ( IDirect3DDevice9* d, DWORD index, IDirect3DSurface9* target )
		{
			if ( isInside )
				return below::SetRenderTarget::call ( d, index, target );
			const Inside	inside;
			const auto		r = below::SetRenderTarget::call ( d, index, floatClone::toUse ( target ) );
			if ( SUCCEEDED ( r ) )
				floatClone::noteTarget ( state, index, target );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onGetRenderTarget ( IDirect3DDevice9* d, DWORD index, IDirect3DSurface9** out )
		{
			const auto	r = below::GetRenderTarget::call ( d, index, out );
			if ( SUCCEEDED ( r ) && ! isInside )
				floatClone::toGame ( out );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onSetTexture ( IDirect3DDevice9* d, DWORD sampler, IDirect3DBaseTexture9* texture )
		{
			return below::SetTexture::call ( d, sampler, isInside ? texture : floatClone::toUse ( texture ) );
		}

		HRESULT STDMETHODCALLTYPE onGetTexture ( IDirect3DDevice9* d, DWORD sampler, IDirect3DBaseTexture9** out )
		{
			const auto	r = below::GetTexture::call ( d, sampler, out );
			if ( SUCCEEDED ( r ) && ! isInside )
				floatClone::toGame ( out );
			return r;
		}

		// The draws, one shape for the four of them
		template <typename Method, typename... Args>
		[[ nodiscard ]] HRESULT draw ( IDirect3DDevice9* d, Args... args )
		{
			if ( isInside )
				return Method::call ( d, args... );
			const Inside	inside;
			floatClone::beforeDraw ( d, state );
			return Method::call ( d, args... );
		}

		HRESULT STDMETHODCALLTYPE onDrawPrimitive ( IDirect3DDevice9* d, D3DPRIMITIVETYPE type, UINT first, UINT count )
		{
			return draw<below::DrawPrimitive> ( d, type, first, count );
		}

		HRESULT STDMETHODCALLTYPE onDrawIndexedPrimitive ( IDirect3DDevice9* d, D3DPRIMITIVETYPE type, INT base, UINT least, UINT vertices, UINT first, UINT count )
		{
			return draw<below::DrawIndexedPrimitive> ( d, type, base, least, vertices, first, count );
		}

		HRESULT STDMETHODCALLTYPE onDrawPrimitiveUP ( IDirect3DDevice9* d, D3DPRIMITIVETYPE type, UINT count, const void* vertices, UINT stride )
		{
			return draw<below::DrawPrimitiveUP> ( d, type, count, vertices, stride );
		}

		HRESULT STDMETHODCALLTYPE onDrawIndexedPrimitiveUP ( IDirect3DDevice9* d, D3DPRIMITIVETYPE type, UINT least, UINT count, UINT primitives, const void* indices, D3DFORMAT format,
															 const void* vertices, UINT stride )
		{
			return draw<below::DrawIndexedPrimitiveUP> ( d, type, least, count, primitives, indices, format, vertices, stride );
		}

		HRESULT STDMETHODCALLTYPE onCreatePixelShader ( IDirect3DDevice9* d, const DWORD* code, IDirect3DPixelShader9** out )
		{
			const auto	r = below::CreatePixelShader::call ( d, code, out );
			if ( FAILED ( r ) || isInside )
				return r;
			const Inside	inside;
			const auto		hash = reshade::ultra::floatClone::hashOfCode ( code, sizeOf ( code ) );
			{
				std::unique_lock	lock ( shaderLock );
				shaderHashes[ *out ] = hash;
			}
			(void) reshade::invoke_addon_event<reshade::addon_event::ultra_d3d9_pixel_shader> ( d, *out, hash, false );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onSetPixelShader ( IDirect3DDevice9* d, IDirect3DPixelShader9* shader )
		{
			const auto	r = below::SetPixelShader::call ( d, shader );
			if ( FAILED ( r ) || isInside )
				return r;
			const Inside	inside;
			const auto		hash = hashOf ( shader );
			state.isTrigger = hash != 0 && reshade::ultra::floatClone::isTriggerHash ( hash );
			gameShader = hash != 0 && reshade::invoke_addon_event<reshade::addon_event::ultra_d3d9_pixel_shader> ( d, shader, hash, true ) ? shader : nullptr;
			return r;
		}

		HRESULT STDMETHODCALLTYPE onGetPixelShader ( IDirect3DDevice9* d, IDirect3DPixelShader9** out )
		{
			if ( isInside || gameShader == nullptr )
				return below::GetPixelShader::call ( d, out );
			if ( out == nullptr )
				return D3DERR_INVALIDCALL;
			gameShader->AddRef ();
			*out = gameShader;
			return D3D_OK;
		}

		template <typename Method, typename Function>
		[[ nodiscard ]] Entry entry ( Function* ours )
		{
			static_assert ( std::is_same_v<typename Method::Function, Function*> );
			return { Method::at, reinterpret_cast<void*> ( ours ) };
		}

		void layerDevice ( IDirect3DDevice9* d )
		{
			static std::once_flag	isMade;
			std::call_once ( isMade, [ d ] ()
			{
				deviceTable = tableOf ( d );
				if ( ! devices.make ( deviceTable, {
						 entry<below::Reset> ( &onReset ),
						 entry<below::Present> ( &onPresent ),
						 entry<below::CreateTexture> ( &onCreateTexture ),
						 entry<below::CreateRenderTarget> ( &onCreateRenderTarget ),
						 entry<below::UpdateSurface> ( &onUpdateSurface ),
						 entry<below::UpdateTexture> ( &onUpdateTexture ),
						 entry<below::GetRenderTargetData> ( &onGetRenderTargetData ),
						 entry<below::StretchRect> ( &onStretchRect ),
						 entry<below::ColorFill> ( &onColorFill ),
						 entry<below::SetRenderTarget> ( &onSetRenderTarget ),
						 entry<below::GetRenderTarget> ( &onGetRenderTarget ),
						 entry<below::GetTexture> ( &onGetTexture ),
						 entry<below::SetTexture> ( &onSetTexture ),
						 entry<below::DrawPrimitive> ( &onDrawPrimitive ),
						 entry<below::DrawIndexedPrimitive> ( &onDrawIndexedPrimitive ),
						 entry<below::DrawPrimitiveUP> ( &onDrawPrimitiveUP ),
						 entry<below::DrawIndexedPrimitiveUP> ( &onDrawIndexedPrimitiveUP ),
						 entry<below::CreatePixelShader> ( &onCreatePixelShader ),
						 entry<below::SetPixelShader> ( &onSetPixelShader ),
						 entry<below::GetPixelShader> ( &onGetPixelShader ),
						 entry<below::PresentEx> ( &onPresentEx ),
						 entry<below::CreateRenderTargetEx> ( &onCreateRenderTargetEx ),
						 entry<below::ResetEx> ( &onResetEx ),
					 } ) )
					reshade::log::message ( reshade::log::level::error, "Direct3D 9: the game's device cannot be layered (error %lu), it keeps its render targets and shaders", GetLastError () );
			} );
			if ( devices.above == nullptr || tableOf ( d ) != devices.below )
				return;

			startOver ();
			if ( com_ptr<IDirect3DSwapChain9> chain; SUCCEEDED ( d->GetSwapChain ( 0, &chain ) ) )
			{
				static std::once_flag	isChainMade;
				std::call_once ( isChainMade, [ & ] () { (void) swapChains.make ( tableOf ( chain.get () ), { { 3, reinterpret_cast<void*> ( &onPresentChain ) } } ); } );
				if ( swapChains.above != nullptr && tableOf ( chain.get () ) == swapChains.below )
					swapChains.put ( chain.get () );
			}
			devices.put ( d );
		}

		//---------------------------------------------------------------------
		// The interface that makes it

		HRESULT STDMETHODCALLTYPE onCreateDevice ( IDirect3D9* d3d, UINT adapter, D3DDEVTYPE type, HWND window, DWORD flags, D3DPRESENT_PARAMETERS* p, IDirect3DDevice9** out )
		{
			const auto	r = reshade::hooks::call ( onCreateDevice ) ( d3d, adapter, type, window, flags, p, out );
			if ( SUCCEEDED ( r ) && out != nullptr && *out != nullptr )
				layerDevice ( *out );
			return r;
		}

		HRESULT STDMETHODCALLTYPE onCreateDeviceEx ( IDirect3D9Ex* d3d, UINT adapter, D3DDEVTYPE type, HWND window, DWORD flags, D3DPRESENT_PARAMETERS* p, D3DDISPLAYMODEEX* mode,
													 IDirect3DDevice9Ex** out )
		{
			const auto	r = reshade::hooks::call ( onCreateDeviceEx ) ( d3d, adapter, type, window, flags, p, mode, out );
			if ( SUCCEEDED ( r ) && out != nullptr && *out != nullptr )
				layerDevice ( *out );
			return r;
		}
	}

	void layer ()
	{
		auto** const	table = ReShadeFindDxvkClass ( L"d3d9.dll", "N4dxvk15D3D9InterfaceExE" );
		if ( table == nullptr )
			return;
		(void) reshade::hooks::install ( "IDirect3D9::CreateDevice", table, 16, &onCreateDevice );
		(void) reshade::hooks::install ( "IDirect3D9Ex::CreateDeviceEx", table, 20, &onCreateDeviceEx );
	}
}
