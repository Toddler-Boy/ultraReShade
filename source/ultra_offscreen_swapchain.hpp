/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <dxgi1_6.h>

#include "ultra_swapchain_ids.hpp"

struct ID3D11Device;
struct ID3D12CommandQueue;

//-----------------------------------------------------------------------------

namespace reshade::ultra
{
	// A swap chain with no window surface behind it, on the application's D3D11 device: its back buffer is one shared
	// texture and Present shows nothing. Null (logged) when it cannot be made
	[[ nodiscard ]] IDXGISwapChain4* createOffscreenSwapChain ( IDXGIFactory* factory, ID3D11Device* device, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc );

	// The same on the application's D3D12 command queue: every back buffer index is one shared image, resting in the present state
	[[ nodiscard ]] IDXGISwapChain4* createOffscreenSwapChain ( IDXGIFactory* factory, ID3D12CommandQueue* queue, HWND window, const DXGI_SWAP_CHAIN_DESC1& desc );
}
