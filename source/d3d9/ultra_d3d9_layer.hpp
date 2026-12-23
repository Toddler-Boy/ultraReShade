/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

//-----------------------------------------------------------------------------

// A DirectX 9 game's calls on DXVK pass here first: the objects it holds are DXVK's own, but their table of functions is ours, whose entries
// go on through the table of DXVK's class, where a game module puts its own. So a module's functions, and every call made inside one of the
// game's, meet the device as DXVK has it: with the float clones and the add-on's shaders bound
namespace reshade::ultra::d3d9
{
	// The devices a loaded DXVK makes from now on are layered; nothing without one. DXVK asks for its Vulkan instance before it has a device
	void layer ();
}
