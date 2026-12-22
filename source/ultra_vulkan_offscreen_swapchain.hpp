/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <vector>

#include <glad/vulkan.h>

namespace reshade::vulkan
{
	class device_impl;
	template <VkObjectType type>
	struct object_data;
}

//-----------------------------------------------------------------------------

// A Vulkan swap chain with no window surface behind it: images of the application's device, handed round in turn, and presents that
// show nothing. An add-on asks for it with swapchain_desc::offscreen and shows the pictures itself at finish_present
namespace reshade::ultra::vkoffscreen
{
	using Impl = reshade::vulkan::object_data<VK_OBJECT_TYPE_SWAPCHAIN_KHR>;

	[[ nodiscard ]] VkResult create ( reshade::vulkan::device_impl* device, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR& swapchain );

	// Waits for the device's queue: an add-on's copy of the last picture may still run
	void destroy ( VkSwapchainKHR swapchain );

	[[ nodiscard ]] bool isOffscreen ( VkSwapchainKHR swapchain );
	[[ nodiscard ]] std::vector<VkImage> images ( VkSwapchainKHR swapchain );

	// ReShade's object of it: the driver keeps private data for its own swap chains only
	void setImpl ( VkSwapchainKHR swapchain, Impl* impl );
	[[ nodiscard ]] Impl* implOf ( VkSwapchainKHR swapchain );

	// The present's part on the queue (its waits, the fence of its images), under the queue's lock; VK_ERROR_OUT_OF_DATE_KHR where
	// the add-on asked for the swap chain to be made anew
	[[ nodiscard ]] VkResult submitPresent ( reshade::vulkan::device_impl* device, VkQueue queue, const VkPresentInfoKHR& info );

	// After finish_present: its images are free again, the waits for this present end
	void finishPresent ( const VkPresentInfoKHR& info );

	// The hook of a device function that takes a swap chain, next itself where it needs none
	[[ nodiscard ]] PFN_vkVoidFunction hookOf ( const char* name, PFN_vkVoidFunction next );
}
