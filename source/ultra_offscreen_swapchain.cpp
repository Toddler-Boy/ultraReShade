/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "ultra_offscreen_swapchain.hpp"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

#include <d3d11.h>
#include <d3d12.h>

#include "com_ptr.hpp"
#include "dll_log.hpp"

//-----------------------------------------------------------------------------

namespace
{
	struct PrivateEntry
	{
		GUID					name {};
		std::vector<uint8_t>	data;
		com_ptr<IUnknown>		object;		// set: the entry is an interface, data unused
	};

	[[ nodiscard ]] bool isColorSpaceOf ( DXGI_FORMAT format, DXGI_COLOR_SPACE_TYPE colorSpace )
	{
		switch ( colorSpace )
		{
			case DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709:		return true;
			case DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709:		return format == DXGI_FORMAT_R16G16B16A16_FLOAT;
			case DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020:	return format == DXGI_FORMAT_R10G10B10A2_UNORM;
			default:											return false;
		}
	}

	class OffscreenSwapChain final : public IDXGISwapChain4
	{
	public:
		OffscreenSwapChain ( IDXGIFactory* factory, ID3D11Device* device, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc )
			: factory ( factory ), device ( device ), window ( window ), desc ( desc )
		{
			latencyEvent = CreateEventW ( nullptr, TRUE, TRUE, nullptr );
		}

		OffscreenSwapChain ( IDXGIFactory* factory, ID3D12CommandQueue* queue, ID3D12Device* device12, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc )
			: factory ( factory ), queue ( queue ), device12 ( device12 ), window ( window ), desc ( desc )
		{
			latencyEvent = CreateEventW ( nullptr, TRUE, TRUE, nullptr );
		}

		~OffscreenSwapChain ()
		{
			if ( latencyEvent != nullptr )
				CloseHandle ( latencyEvent );
		}

		OffscreenSwapChain ( const OffscreenSwapChain& ) = delete;
		OffscreenSwapChain& operator= ( const OffscreenSwapChain& ) = delete;

		// The back buffer for the description as it is now; a size of zero is the window's client area
		[[ nodiscard ]] HRESULT makeBuffer ()
		{
			if ( desc.Width == 0 || desc.Height == 0 )
			{
				RECT	client {};
				GetClientRect ( window, &client );
				desc.Width = static_cast<UINT> ( std::max ( client.right, 1L ) );
				desc.Height = static_cast<UINT> ( std::max ( client.bottom, 1L ) );
			}

			if ( device12 != nullptr )
				return makeBuffer12 ();

			D3D11_TEXTURE2D_DESC	texture {};
			texture.Width = desc.Width;
			texture.Height = desc.Height;
			texture.MipLevels = 1;
			texture.ArraySize = 1;
			texture.Format = desc.Format;
			texture.SampleDesc = desc.SampleDesc;
			texture.Usage = D3D11_USAGE_DEFAULT;
			texture.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
			if ( ( desc.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS ) != 0 )
				texture.BindFlags |= D3D11_BIND_UNORDERED_ACCESS;
			texture.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;

			buffer.reset ();
			return device->CreateTexture2D ( &texture, nullptr, &buffer );
		}

		// Direct3D 12: one shared image stands for every back buffer, resting in the present state
		[[ nodiscard ]] HRESULT makeBuffer12 ()
		{
			D3D12_HEAP_PROPERTIES	heap {};
			heap.Type = D3D12_HEAP_TYPE_DEFAULT;
			D3D12_RESOURCE_DESC		texture {};
			texture.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
			texture.Width = desc.Width;
			texture.Height = desc.Height;
			texture.DepthOrArraySize = 1;
			texture.MipLevels = 1;
			texture.Format = desc.Format;
			texture.SampleDesc = { 1, 0 };
			texture.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
			if ( ( desc.BufferUsage & DXGI_USAGE_UNORDERED_ACCESS ) != 0 )
				texture.Flags |= D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;

			buffer12.reset ();
			return device12->CreateCommittedResource ( &heap, D3D12_HEAP_FLAG_SHARED, &texture, D3D12_RESOURCE_STATE_PRESENT, nullptr, IID_PPV_ARGS ( &buffer12 ) );
		}

		#pragma region IUnknown
		HRESULT STDMETHODCALLTYPE QueryInterface ( REFIID riid, void** object ) override
		{
			if ( object == nullptr )
				return E_POINTER;

			if ( riid == __uuidof ( IUnknown ) || riid == __uuidof ( IDXGIObject ) || riid == __uuidof ( IDXGIDeviceSubObject )
				 || riid == __uuidof ( IDXGISwapChain ) || riid == __uuidof ( IDXGISwapChain1 ) || riid == __uuidof ( IDXGISwapChain2 )
				 || riid == __uuidof ( IDXGISwapChain3 ) || riid == __uuidof ( IDXGISwapChain4 ) || riid == reshade::ultra::IID_OffscreenSwapChain )
			{
				AddRef ();
				*object = static_cast<IDXGISwapChain4*> ( this );
				return S_OK;
			}

			*object = nullptr;
			return E_NOINTERFACE;
		}

		ULONG STDMETHODCALLTYPE AddRef () override
		{
			return InterlockedIncrement ( &references );
		}

		ULONG STDMETHODCALLTYPE Release () override
		{
			const auto	left = InterlockedDecrement ( &references );
			if ( left == 0 )
				delete this;
			return left;
		}
		#pragma endregion

		#pragma region IDXGIObject
		HRESULT STDMETHODCALLTYPE SetPrivateData ( REFGUID name, UINT size, const void* data ) override
		{
			const std::lock_guard	lock ( mutex );

			std::erase_if ( privateData, [&name] ( const PrivateEntry& entry ) { return entry.name == name; } );
			if ( data == nullptr || size == 0 )
				return S_OK;

			auto&	entry = privateData.emplace_back ();
			entry.name = name;
			entry.data.assign ( static_cast<const uint8_t*> ( data ), static_cast<const uint8_t*> ( data ) + size );
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetPrivateDataInterface ( REFGUID name, const IUnknown* object ) override
		{
			const std::lock_guard	lock ( mutex );

			std::erase_if ( privateData, [&name] ( const PrivateEntry& entry ) { return entry.name == name; } );
			if ( object == nullptr )
				return S_OK;

			auto&	entry = privateData.emplace_back ();
			entry.name = name;
			entry.object = const_cast<IUnknown*> ( object );
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetPrivateData ( REFGUID name, UINT* size, void* data ) override
		{
			if ( size == nullptr )
				return E_INVALIDARG;

			const std::lock_guard	lock ( mutex );

			const auto	found = std::ranges::find_if ( privateData, [&name] ( const PrivateEntry& entry ) { return entry.name == name; } );
			if ( found == privateData.end () )
			{
				*size = 0;
				return DXGI_ERROR_NOT_FOUND;
			}

			const auto	object = found->object.get ();
			const auto	needed = static_cast<UINT> ( object != nullptr ? sizeof ( IUnknown* ) : found->data.size () );
			const auto	given = *size;
			*size = needed;
			if ( data == nullptr )
				return S_OK;
			if ( given < needed )
				return DXGI_ERROR_MORE_DATA;

			if ( object != nullptr )
			{
				object->AddRef ();
				std::memcpy ( data, &object, sizeof ( object ) );
			}
			else
			{
				std::memcpy ( data, found->data.data (), needed );
			}
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetParent ( REFIID riid, void** parent ) override
		{
			return factory->QueryInterface ( riid, parent );
		}
		#pragma endregion

		#pragma region IDXGIDeviceSubObject
		HRESULT STDMETHODCALLTYPE GetDevice ( REFIID riid, void** object ) override
		{
			if ( queue != nullptr )
				return queue->QueryInterface ( riid, object );
			return device->QueryInterface ( riid, object );
		}
		#pragma endregion

		#pragma region IDXGISwapChain
		HRESULT STDMETHODCALLTYPE Present ( UINT, UINT flags ) override
		{
			if ( ( flags & DXGI_PRESENT_TEST ) == 0 )
				InterlockedIncrement ( &presents );
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetBuffer ( UINT index, REFIID riid, void** surface ) override
		{
			if ( surface == nullptr )
				return E_POINTER;
			if ( buffer12 != nullptr && index < desc.BufferCount )
				return buffer12->QueryInterface ( riid, surface );
			if ( index != 0 || buffer == nullptr )
			{
				*surface = nullptr;
				return DXGI_ERROR_INVALID_CALL;
			}
			return buffer->QueryInterface ( riid, surface );
		}

		HRESULT STDMETHODCALLTYPE SetFullscreenState ( BOOL, IDXGIOutput* ) override
		{
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetFullscreenState ( BOOL* fullscreen, IDXGIOutput** target ) override
		{
			if ( fullscreen != nullptr )
				*fullscreen = FALSE;
			if ( target != nullptr )
				*target = nullptr;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetDesc ( DXGI_SWAP_CHAIN_DESC* out ) override
		{
			if ( out == nullptr )
				return E_INVALIDARG;

			*out = {};
			out->BufferDesc.Width = desc.Width;
			out->BufferDesc.Height = desc.Height;
			out->BufferDesc.Format = desc.Format;
			out->SampleDesc = desc.SampleDesc;
			out->BufferUsage = desc.BufferUsage;
			out->BufferCount = desc.BufferCount;
			out->OutputWindow = window;
			out->Windowed = TRUE;
			out->SwapEffect = desc.SwapEffect;
			out->Flags = desc.Flags;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE ResizeBuffers ( UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags ) override
		{
			const auto	before = desc;

			if ( count != 0 )
				desc.BufferCount = count;
			if ( format != DXGI_FORMAT_UNKNOWN )
				desc.Format = format;
			desc.Width = width;
			desc.Height = height;
			desc.Flags = flags;

			const auto	result = makeBuffer ();
			if ( FAILED ( result ) )
			{
				reshade::log::message ( reshade::log::level::error, "Offscreen swap chain: no back buffer of %ux%u, format %d (0x%08lx).",
										desc.Width, desc.Height, static_cast<int> ( desc.Format ), static_cast<unsigned long> ( result ) );
				desc = before;
			}
			return result;
		}

		// As DXGI does for a windowed swap chain: the window's client area takes the size
		HRESULT STDMETHODCALLTYPE ResizeTarget ( const DXGI_MODE_DESC* mode ) override
		{
			if ( mode == nullptr )
				return DXGI_ERROR_INVALID_CALL;

			RECT	outer {};
			RECT	client {};
			GetWindowRect ( window, &outer );
			GetClientRect ( window, &client );
			const auto	frameWidth = ( outer.right - outer.left ) - client.right;
			const auto	frameHeight = ( outer.bottom - outer.top ) - client.bottom;
			SetWindowPos ( window, nullptr, 0, 0, static_cast<int> ( mode->Width ) + frameWidth, static_cast<int> ( mode->Height ) + frameHeight,
						   SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE );
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetContainingOutput ( IDXGIOutput** output ) override
		{
			if ( output == nullptr )
				return E_INVALIDARG;
			*output = nullptr;

			com_ptr<IDXGIDevice>	dxgiDevice;
			com_ptr<IDXGIAdapter>	adapter;
			if ( device12 != nullptr )
			{
				com_ptr<IDXGIFactory4>	factory4;
				if ( FAILED ( factory->QueryInterface ( &factory4 ) ) || FAILED ( factory4->EnumAdapterByLuid ( device12->GetAdapterLuid (), IID_PPV_ARGS ( &adapter ) ) ) )
					return DXGI_ERROR_UNSUPPORTED;
			}
			else if ( FAILED ( device->QueryInterface ( &dxgiDevice ) ) || FAILED ( dxgiDevice->GetAdapter ( &adapter ) ) )
				return DXGI_ERROR_UNSUPPORTED;

			const auto	monitor = MonitorFromWindow ( window, MONITOR_DEFAULTTONEAREST );
			for ( UINT i = 0; ; ++i )
			{
				com_ptr<IDXGIOutput>	candidate;
				if ( FAILED ( adapter->EnumOutputs ( i, &candidate ) ) )
					return DXGI_ERROR_UNSUPPORTED;

				DXGI_OUTPUT_DESC	candidateDesc {};
				if ( SUCCEEDED ( candidate->GetDesc ( &candidateDesc ) ) && candidateDesc.Monitor == monitor )
				{
					*output = candidate.release ();
					return S_OK;
				}
			}
		}

		HRESULT STDMETHODCALLTYPE GetFrameStatistics ( DXGI_FRAME_STATISTICS* stats ) override
		{
			if ( stats == nullptr )
				return E_INVALIDARG;

			*stats = {};
			stats->PresentCount = static_cast<UINT> ( presents );
			stats->PresentRefreshCount = stats->PresentCount;
			stats->SyncRefreshCount = stats->PresentCount;
			QueryPerformanceCounter ( &stats->SyncQPCTime );
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetLastPresentCount ( UINT* count ) override
		{
			if ( count == nullptr )
				return E_INVALIDARG;
			*count = static_cast<UINT> ( presents );
			return S_OK;
		}
		#pragma endregion

		#pragma region IDXGISwapChain1
		HRESULT STDMETHODCALLTYPE GetDesc1 ( DXGI_SWAP_CHAIN_DESC1* out ) override
		{
			if ( out == nullptr )
				return E_INVALIDARG;
			*out = desc;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetFullscreenDesc ( DXGI_SWAP_CHAIN_FULLSCREEN_DESC* out ) override
		{
			if ( out == nullptr )
				return E_INVALIDARG;
			*out = {};
			out->Windowed = TRUE;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetHwnd ( HWND* out ) override
		{
			if ( out == nullptr )
				return E_INVALIDARG;
			*out = window;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetCoreWindow ( REFIID, void** out ) override
		{
			if ( out != nullptr )
				*out = nullptr;
			return DXGI_ERROR_INVALID_CALL;
		}

		HRESULT STDMETHODCALLTYPE Present1 ( UINT interval, UINT flags, const DXGI_PRESENT_PARAMETERS* ) override
		{
			return Present ( interval, flags );
		}

		BOOL STDMETHODCALLTYPE IsTemporaryMonoSupported () override
		{
			return FALSE;
		}

		HRESULT STDMETHODCALLTYPE GetRestrictToOutput ( IDXGIOutput** output ) override
		{
			if ( output == nullptr )
				return E_INVALIDARG;
			*output = nullptr;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetBackgroundColor ( const DXGI_RGBA* color ) override
		{
			if ( color == nullptr )
				return E_INVALIDARG;
			background = *color;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetBackgroundColor ( DXGI_RGBA* color ) override
		{
			if ( color == nullptr )
				return E_INVALIDARG;
			*color = background;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetRotation ( DXGI_MODE_ROTATION ) override
		{
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetRotation ( DXGI_MODE_ROTATION* rotation ) override
		{
			if ( rotation == nullptr )
				return E_INVALIDARG;
			*rotation = DXGI_MODE_ROTATION_IDENTITY;
			return S_OK;
		}
		#pragma endregion

		#pragma region IDXGISwapChain2
		HRESULT STDMETHODCALLTYPE SetSourceSize ( UINT, UINT ) override
		{
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetSourceSize ( UINT* width, UINT* height ) override
		{
			if ( width == nullptr || height == nullptr )
				return E_INVALIDARG;
			*width = desc.Width;
			*height = desc.Height;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetMaximumFrameLatency ( UINT latency ) override
		{
			maxLatency = latency;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE GetMaximumFrameLatency ( UINT* latency ) override
		{
			if ( latency == nullptr )
				return E_INVALIDARG;
			*latency = maxLatency;
			return S_OK;
		}

		// Always signaled: nothing of this swap chain makes a frame wait. The caller closes the handle, as with DXGI's
		HANDLE STDMETHODCALLTYPE GetFrameLatencyWaitableObject () override
		{
			auto	copy = HANDLE {};
			if ( latencyEvent == nullptr || ( desc.Flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT ) == 0
				 || ! DuplicateHandle ( GetCurrentProcess (), latencyEvent, GetCurrentProcess (), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS ) )
				return nullptr;
			return copy;
		}

		HRESULT STDMETHODCALLTYPE SetMatrixTransform ( const DXGI_MATRIX_3X2_F* ) override
		{
			return DXGI_ERROR_INVALID_CALL;
		}

		HRESULT STDMETHODCALLTYPE GetMatrixTransform ( DXGI_MATRIX_3X2_F* ) override
		{
			return DXGI_ERROR_INVALID_CALL;
		}
		#pragma endregion

		#pragma region IDXGISwapChain3
		UINT STDMETHODCALLTYPE GetCurrentBackBufferIndex () override
		{
			return 0;
		}

		HRESULT STDMETHODCALLTYPE CheckColorSpaceSupport ( DXGI_COLOR_SPACE_TYPE colorSpace, UINT* support ) override
		{
			if ( support == nullptr )
				return E_INVALIDARG;
			*support = isColorSpaceOf ( desc.Format, colorSpace ) ? DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT : 0;
			return S_OK;
		}

		HRESULT STDMETHODCALLTYPE SetColorSpace1 ( DXGI_COLOR_SPACE_TYPE colorSpace ) override
		{
			return isColorSpaceOf ( desc.Format, colorSpace ) ? S_OK : E_INVALIDARG;
		}

		HRESULT STDMETHODCALLTYPE ResizeBuffers1 ( UINT count, UINT width, UINT height, DXGI_FORMAT format, UINT flags, const UINT*, IUnknown* const* ) override
		{
			return ResizeBuffers ( count, width, height, format, flags );
		}
		#pragma endregion

		#pragma region IDXGISwapChain4
		HRESULT STDMETHODCALLTYPE SetHDRMetaData ( DXGI_HDR_METADATA_TYPE, UINT, void* ) override
		{
			return S_OK;
		}
		#pragma endregion

	private:
		com_ptr<IDXGIFactory>		factory;
		com_ptr<ID3D11Device>		device;			// Direct3D 11
		com_ptr<ID3D12CommandQueue>	queue;			// Direct3D 12: what the swap chain was made on, and its device
		com_ptr<ID3D12Device>		device12;
		HWND						window;
		DXGI_SWAP_CHAIN_DESC1		desc;
		com_ptr<ID3D11Texture2D>	buffer;
		com_ptr<ID3D12Resource>		buffer12;
		DXGI_RGBA					background {};
		UINT						maxLatency = 1;
		HANDLE						latencyEvent = nullptr;
		volatile LONG				presents = 0;
		volatile LONG				references = 1;
		std::mutex					mutex;			// privateData
		std::vector<PrivateEntry>	privateData;
	};
}

//-----------------------------------------------------------------------------

namespace
{
	[[ nodiscard ]] IDXGISwapChain4* made ( OffscreenSwapChain* swapchain, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc );
}

IDXGISwapChain4* reshade::ultra::createOffscreenSwapChain ( IDXGIFactory* factory, ID3D11Device* device, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc )
{
	return made ( new OffscreenSwapChain ( factory, device, window, desc ), window, desc );
}

IDXGISwapChain4* reshade::ultra::createOffscreenSwapChain ( IDXGIFactory* factory, ID3D12CommandQueue* queue, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc )
{
	com_ptr<ID3D12Device>	device;
	if ( FAILED ( queue->GetDevice ( IID_PPV_ARGS ( &device ) ) ) )
	{
		reshade::log::message ( reshade::log::level::error, "Offscreen swap chain: the command queue gives no device." );
		return nullptr;
	}
	return made ( new OffscreenSwapChain ( factory, queue, device.get (), window, desc ), window, desc );
}

namespace
{
	IDXGISwapChain4* made ( OffscreenSwapChain* swapchain, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc )
	{
		const auto	result = swapchain->makeBuffer ();
		if ( FAILED ( result ) )
		{
			reshade::log::message ( reshade::log::level::error, "Offscreen swap chain: no back buffer of %ux%u, format %d, %u samples (0x%08lx).",
									desc.Width, desc.Height, static_cast<int> ( desc.Format ), desc.SampleDesc.Count, static_cast<unsigned long> ( result ) );
			swapchain->Release ();
			return nullptr;
		}

		reshade::log::message ( reshade::log::level::info, "Offscreen swap chain %p for window %p.", static_cast<void*> ( swapchain ), static_cast<void*> ( window ) );
		return swapchain;
	}
}
