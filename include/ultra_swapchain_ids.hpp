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

	// Private data of an offscreen Vulkan swap chain only, an OffscreenState. An add-on that cannot show it any more sets anew: the
	// game's next present answers that the swap chain is out of date, and the game makes another
	inline constexpr GUID OffscreenVulkanSwapChain = { 0x2b7d9e54, 0x81c6, 0x4f0a, { 0xb3, 0x6d, 0x0c, 0x95, 0x47, 0xe8, 0x1a, 0xf2 } };

	enum class OffscreenState : unsigned { none, shown, anew };
}
