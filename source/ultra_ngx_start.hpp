/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

//-----------------------------------------------------------------------------

// NVIDIA's DLLs for every game from one folder: where a game or Streamline starts NGX, the NVIDIA folder (ultra::nvidiaFolder) is
// first in the call's folder list, so NGX loads its DLLs from it and not from beside the exe. x64 only, NVIDIA has no 32-bit NGX
namespace reshade::ultra
{
	// Watches the lookups of NGX's start entries from now on, once per process. Its own hook on GetProcAddress, put in before
	// any add-on's, so an add-on's hook on the same function goes in and out without taking it away
	void followNgxStart ();
}
