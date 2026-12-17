/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <guiddef.h>

namespace reshade::ultra
{
	// Answered by QueryInterface of an offscreen swap chain only (swapchain_desc::offscreen), with the swap chain itself
	inline constexpr GUID IID_OffscreenSwapChain = { 0x6f0c2c0e, 0x4d1b, 0x4b7a, { 0x9a, 0x35, 0x52, 0x1e, 0x8c, 0x0d, 0x7b, 0x41 } };
}
