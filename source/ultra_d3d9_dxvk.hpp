/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

struct IDirect3D9;
struct IDirect3D9Ex;

//-----------------------------------------------------------------------------

// A DirectX 9 game runs on DXVK: its request for a Direct3D 9 object is answered by DXVK's d3d9.dll from ultraGame's DXVK folder
// (ultra::dxvkFolder), whichever d3d9.dll the game asked. DXVK's Vulkan is hooked at vulkan-1.dll's exports, not as a layer of the
// loader's: a game that runs elevated loads no layer registered for its user
namespace reshade::ultra
{
	// [INSTALL] Direct3D9OnDxvkEnabled, which ultraGame sets for a DirectX 9 game; read once. Without it Direct3D 9 stays Windows'
	// (another game's look at its adapters through Direct3D 9 among them)
	[[ nodiscard ]] bool isDirect3D9OnDxvk ();

	// DXVK's answer to Direct3DCreate9 and Direct3DCreate9Ex, the hooks on vulkan-1.dll put in before DXVK loads. Without DXVK: null
	// (Ex: D3DERR_NOTAVAILABLE), the reason logged once. The second is an HRESULT
	[[ nodiscard ]] IDirect3D9* createDirect3D9OnDxvk ( unsigned int sdkVersion );
	[[ nodiscard ]] long createDirect3D9ExOnDxvk ( unsigned int sdkVersion, IDirect3D9Ex** d3d );

	// Whether Vulkan is hooked at vulkan-1.dll's exports, where a call comes without the loader's layer chain
	[[ nodiscard ]] bool isVulkanHookedAtExports ();
}
