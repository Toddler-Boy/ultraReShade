/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <array>
#include <cstdint>
#include <d3d9.h>

//-----------------------------------------------------------------------------

// D3D9 on DXVK: the game's float render targets by the rule the add-on states (source\ultra_float_clone.hpp), as D3D11 has them
// (source\d3d11\ultra_d3d11_float_clone.hpp). A render target made in a format of the rule is tagged; the first draw into it whose pixel
// shader is one of the rule's makes its RGBA16F clone with its contents, and every use of it from then on goes to the clone. The game is
// always handed its own objects. The calls take the device below our layer (ultra_d3d9_calls.hpp)
namespace reshade::ultra::d3d9::floatClone
{
	// Taken over at the next frame's start
	void setPaused ( bool isPaused );

	// What a device has bound, on the thread that draws
	struct State
	{
		bool					isTrigger = false;		// the game's pixel shader is one of the rule's
		std::array<bool, 4>		isPending {};			// that render target is tagged and has no clone
	};

	void noteTexture ( IDirect3DTexture9* texture );
	void noteSurface ( IDirect3DSurface9* surface );

	// The object to use for the game's, and the game's for one of the device's
	[[ nodiscard ]] IDirect3DBaseTexture9* toUse ( IDirect3DBaseTexture9* texture );
	[[ nodiscard ]] IDirect3DSurface9* toUse ( IDirect3DSurface9* surface );
	void toGame ( IDirect3DBaseTexture9** texture );
	void toGame ( IDirect3DSurface9** surface );

	void noteTarget ( State& state, DWORD index, IDirect3DSurface9* gameTarget );
	void beforeDraw ( IDirect3DDevice9* d, State& state );
	void frameBegins ( IDirect3DDevice9* d );

	// A copy from source into dest is about to be made: a clone's contents go on into a clone
	void beforeCopy ( IDirect3DDevice9* d, IDirect3DSurface9* source, IDirect3DSurface9* dest );
	// The game's own object holds what its clone does (before it is read back), or the other way (after the game's data went into it)
	void fillGame ( IDirect3DDevice9* d, IDirect3DSurface9* surface );
	void fillClone ( IDirect3DDevice9* d, const void* textureOrSurface );
}
