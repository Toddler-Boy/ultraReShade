/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "ultra_vulkan_offscreen_swapchain.hpp"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string_view>

#include "dll_log.hpp"
#include "hook_manager.hpp"
#include "lockfree_linear_map.hpp"
#include "ultra_d3d9_dxvk.hpp"
#include "ultra_swapchain_ids.hpp"
#include "vulkan/vulkan_hooks.hpp"
#include "vulkan/vulkan_impl_device.hpp"
#include "vulkan/vulkan_impl_command_queue.hpp"
#include "vulkan/vulkan_impl_swapchain.hpp"
#include "vulkan/vulkan_impl_type_convert.hpp"

extern lockfree_linear_map<void*, reshade::vulkan::device_impl*, 8> g_vulkan_devices;

//-----------------------------------------------------------------------------

namespace reshade::ultra::vkoffscreen
{
	namespace
	{
		struct Chain
		{
			reshade::vulkan::device_impl*	device = nullptr;
			Impl*							impl = nullptr;
			std::vector<VkImage>			images;
			std::vector<VkDeviceMemory>		memory;
			std::vector<bool>				held;			// acquired, not presented yet
			uint32_t						next = 0;
			uint64_t						presented = 0;	// the highest present id finished
			std::mutex						lock;
			std::condition_variable			changed;
		};

		std::shared_mutex						chainsLock;
		std::vector<std::shared_ptr<Chain>>		chains;

		[[ nodiscard ]] VkSwapchainKHR handleOf ( const Chain& c )
		{
			return (VkSwapchainKHR) reinterpret_cast<uintptr_t> ( &c );
		}

		[[ nodiscard ]] std::shared_ptr<Chain> chainOf ( VkSwapchainKHR swapchain )
		{
			std::shared_lock	held ( chainsLock );
			const auto			it = std::ranges::find_if ( chains, [ swapchain ] ( const auto& c ) { return handleOf ( *c ) == swapchain; } );
			return it != chains.end () ? *it : nullptr;
		}

		void release ( Chain& c )
		{
			const auto&	vk = c.device->_dispatch_table;
			for ( const auto image : c.images )
				vk.DestroyImage ( c.device->_orig, image, nullptr );
			for ( const auto memory : c.memory )
				vk.FreeMemory ( c.device->_orig, memory, nullptr );
			c.images.clear ();
			c.memory.clear ();
		}

		[[ nodiscard ]] VkResult addImage ( Chain& c, const VkImageCreateInfo& info )
		{
			const auto&	vk = c.device->_dispatch_table;
			VkImage		image = VK_NULL_HANDLE;
			if ( const auto r = vk.CreateImage ( c.device->_orig, &info, nullptr, &image ); r != VK_SUCCESS )
				return r;
			c.images.push_back ( image );

			VkMemoryRequirements				needs {};
			VkPhysicalDeviceMemoryProperties	types {};
			vk.GetImageMemoryRequirements ( c.device->_orig, image, &needs );
			vk.GetPhysicalDeviceMemoryProperties ( c.device->_physical_device, &types );
			uint32_t	index = 0;
			while ( index < types.memoryTypeCount && ( ( needs.memoryTypeBits & ( 1u << index ) ) == 0 || ( types.memoryTypes[ index ].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT ) == 0 ) )
				++index;
			if ( index == types.memoryTypeCount )
				return VK_ERROR_OUT_OF_DEVICE_MEMORY;

			const VkMemoryDedicatedAllocateInfo	dedicated { VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, nullptr, image, VK_NULL_HANDLE };
			const VkMemoryAllocateInfo			allocate { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &dedicated, needs.size, index };
			VkDeviceMemory						memory = VK_NULL_HANDLE;
			if ( const auto r = vk.AllocateMemory ( c.device->_orig, &allocate, nullptr, &memory ); r != VK_SUCCESS )
				return r;
			c.memory.push_back ( memory );
			return vk.BindImageMemory ( c.device->_orig, image, memory, 0 );
		}

		// Nanoseconds as Vulkan's calls take them; UINT64_MAX waits without end
		template <typename Ready>
		[[ nodiscard ]] bool waitFor ( Chain& c, std::unique_lock<std::mutex>& held, uint64_t timeout, Ready&& ready )
		{
			constexpr uint64_t	longest = 3600ull * 1000 * 1000 * 1000;
			if ( timeout > longest )
			{
				c.changed.wait ( held, ready );
				return true;
			}
			return c.changed.wait_for ( held, std::chrono::nanoseconds ( timeout ), ready );
		}

		// Each present id of the call, by swap chain
		template <typename Use>
		void eachPresent ( const VkPresentInfoKHR& info, Use&& use )
		{
			const auto* const	ids = find_in_structure_chain<VkPresentIdKHR> ( info.pNext, VK_STRUCTURE_TYPE_PRESENT_ID_KHR );
			const auto* const	ids2 = find_in_structure_chain<VkPresentIdKHR> ( info.pNext, VkStructureType ( 1000479001 ) );	// VkPresentId2KHR, laid out alike
			for ( uint32_t i = 0; i < info.swapchainCount; ++i )
				if ( const auto c = chainOf ( info.pSwapchains[ i ] ); c != nullptr )
				{
					const auto	id = ids != nullptr && ids->pPresentIds != nullptr ? ids->pPresentIds[ i ] : ids2 != nullptr && ids2->pPresentIds != nullptr ? ids2->pPresentIds[ i ] : 0;
					use ( *c, i, id );
				}
		}
	}

	VkResult create ( reshade::vulkan::device_impl* device, const VkSwapchainCreateInfoKHR& info, VkSwapchainKHR& swapchain )
	{
		if ( device->_primary_graphics_queue == nullptr )
			return VK_ERROR_INITIALIZATION_FAILED;

		auto	c = std::make_shared<Chain> ();
		c->device = device;

		VkImageCreateInfo	image { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
		VkImageFormatListCreateInfo	formats { VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO };
		if ( ( info.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR ) != 0 )
		{
			image.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
			if ( const auto* list = find_in_structure_chain<VkImageFormatListCreateInfo> ( info.pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO ); list != nullptr )
			{
				formats.viewFormatCount = list->viewFormatCount;
				formats.pViewFormats = list->pViewFormats;
				image.pNext = &formats;
			}
		}
		image.imageType = VK_IMAGE_TYPE_2D;
		image.format = info.imageFormat;
		image.extent = { info.imageExtent.width, info.imageExtent.height, 1 };
		image.mipLevels = 1;
		image.arrayLayers = info.imageArrayLayers;
		image.samples = VK_SAMPLE_COUNT_1_BIT;
		image.tiling = VK_IMAGE_TILING_OPTIMAL;
		image.usage = info.imageUsage | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
		image.sharingMode = info.imageSharingMode;
		image.queueFamilyIndexCount = info.queueFamilyIndexCount;
		image.pQueueFamilyIndices = info.pQueueFamilyIndices;

		for ( uint32_t i = 0; i < std::max ( info.minImageCount, 2u ); ++i )
			if ( const auto r = addImage ( *c, image ); r != VK_SUCCESS )
			{
				reshade::log::message ( reshade::log::level::error, "Offscreen swap chain: its images of %ux%u cannot be made (error %d).", info.imageExtent.width, info.imageExtent.height, int ( r ) );
				release ( *c );
				return r;
			}
		c->held.assign ( c->images.size (), false );

		swapchain = handleOf ( *c );
		std::unique_lock	held ( chainsLock );
		chains.push_back ( std::move ( c ) );
		return VK_SUCCESS;
	}

	void destroy ( VkSwapchainKHR swapchain )
	{
		std::shared_ptr<Chain>	c;
		{
			std::unique_lock	held ( chainsLock );
			const auto			it = std::ranges::find_if ( chains, [ swapchain ] ( const auto& i ) { return handleOf ( *i ) == swapchain; } );
			if ( it == chains.end () )
				return;
			c = std::move ( *it );
			chains.erase ( it );
		}

		// A wait for a present of it ends with it
		{
			std::scoped_lock	held ( c->lock );
			c->presented = UINT64_MAX;
		}
		c->changed.notify_all ();

		const auto* const								queue = c->device->_primary_graphics_queue;
		const std::unique_lock<std::recursive_mutex>	held ( queue->_mutex );
		c->device->_dispatch_table.QueueWaitIdle ( queue->_orig );
		release ( *c );
	}

	bool isOffscreen ( VkSwapchainKHR swapchain )
	{
		return chainOf ( swapchain ) != nullptr;
	}

	std::vector<VkImage> images ( VkSwapchainKHR swapchain )
	{
		const auto	c = chainOf ( swapchain );
		return c != nullptr ? c->images : std::vector<VkImage> ();
	}

	void setImpl ( VkSwapchainKHR swapchain, Impl* impl )
	{
		const auto	c = chainOf ( swapchain );
		if ( c == nullptr )
			return;
		c->impl = impl;
		if ( impl != nullptr )
			impl->set_private_data ( reinterpret_cast<const uint8_t*> ( &OffscreenVulkanSwapChain ), uint64_t ( OffscreenState::shown ) );
	}

	Impl* implOf ( VkSwapchainKHR swapchain )
	{
		const auto	c = chainOf ( swapchain );
		return c != nullptr ? c->impl : nullptr;
	}

	VkResult submitPresent ( reshade::vulkan::device_impl* device, VkQueue queue, const VkPresentInfoKHR& info )
	{
		const auto&	vk = device->_dispatch_table;
		const auto*	fences = find_in_structure_chain<VkSwapchainPresentFenceInfoKHR> ( info.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR );

		std::vector<VkPipelineStageFlags>	stages ( info.waitSemaphoreCount, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT );
		VkSubmitInfo						submit { VK_STRUCTURE_TYPE_SUBMIT_INFO };
		submit.waitSemaphoreCount = info.waitSemaphoreCount;
		submit.pWaitSemaphores = info.pWaitSemaphores;
		submit.pWaitDstStageMask = stages.data ();
		auto	r = info.waitSemaphoreCount != 0 ? vk.QueueSubmit ( queue, 1, &submit, VK_NULL_HANDLE ) : VK_SUCCESS;
		for ( uint32_t i = 0; r == VK_SUCCESS && fences != nullptr && fences->pFences != nullptr && i < fences->swapchainCount; ++i )
			if ( fences->pFences[ i ] != VK_NULL_HANDLE )
				r = vk.QueueSubmit ( queue, 0, nullptr, fences->pFences[ i ] );
		if ( r != VK_SUCCESS )
			return r;

		eachPresent ( info, [ &r, &info ] ( Chain& c, uint32_t i, uint64_t )
		{
			uint64_t	state = 0;
			if ( c.impl != nullptr )
				c.impl->get_private_data ( reinterpret_cast<const uint8_t*> ( &OffscreenVulkanSwapChain ), &state );
			const auto	result = state == uint64_t ( OffscreenState::anew ) ? VK_ERROR_OUT_OF_DATE_KHR : VK_SUCCESS;
			if ( info.pResults != nullptr )
				info.pResults[ i ] = result;
			if ( result != VK_SUCCESS )
				r = result;
		} );
		return r;
	}

	void finishPresent ( const VkPresentInfoKHR& info )
	{
		eachPresent ( info, [ &info ] ( Chain& c, uint32_t i, uint64_t id )
		{
			{
				std::scoped_lock	held ( c.lock );
				if ( info.pImageIndices[ i ] < c.held.size () )
					c.held[ info.pImageIndices[ i ] ] = false;
				c.presented = std::max ( c.presented, id );
			}
			c.changed.notify_all ();
		} );
	}

	//-------------------------------------------------------------------------
	// The device functions that take a swap chain. The driver knows nothing of an offscreen one: none of them reaches it

	namespace
	{
		// What the loader header compiled in here (glad's) lacks, as the Vulkan headers have it
		struct WaitInfo		{ VkStructureType type; const void* next; uint64_t id; uint64_t timeout; };				// VkPresentWait2InfoKHR
		struct SleepInfo	{ VkStructureType type; const void* next; VkSemaphore semaphore; uint64_t value; };		// VkLatencySleepInfoNV
		struct TimingsInfo	{ VkStructureType type; const void* next; uint32_t count; void* timings; };				// VkGetLatencyMarkerInfoNV
		struct DomainsInfo	{ VkStructureType type; void* next; uint32_t count; void* domains; uint64_t* ids; };	// VkSwapchainTimeDomainPropertiesEXT
		struct PastInfo		{ VkStructureType type; const void* next; VkFlags flags; VkSwapchainKHR swapchain; };	// VkPastPresentationTimingInfoEXT
		struct PastTimings	{ VkStructureType type; void* next; uint64_t timings; uint64_t domains; uint32_t count; void* entries; };	// VkPastPresentationTimingPropertiesEXT

		[[ nodiscard ]] VkResult acquire ( Chain& c, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index )
		{
			{
				std::unique_lock	held ( c.lock );
				const auto			isFree = [ &c ] { return std::ranges::find ( c.held, false ) != c.held.end (); };
				if ( ! waitFor ( c, held, timeout, isFree ) )
					return timeout == 0 ? VK_NOT_READY : VK_TIMEOUT;
				while ( c.held[ c.next ] )
					c.next = ( c.next + 1 ) % uint32_t ( c.held.size () );
				*index = c.next;
				c.held[ c.next ] = true;
				c.next = ( c.next + 1 ) % uint32_t ( c.held.size () );
			}

			// The image's last use went to the queue before: signalled after it
			auto* const										queue = c.device->_primary_graphics_queue;
			const std::unique_lock<std::recursive_mutex>	held ( queue->_mutex );
			VkSubmitInfo									submit { VK_STRUCTURE_TYPE_SUBMIT_INFO };
			submit.signalSemaphoreCount = semaphore != VK_NULL_HANDLE ? 1 : 0;
			submit.pSignalSemaphores = &semaphore;
			return c.device->_dispatch_table.QueueSubmit ( queue->_orig, 1, &submit, fence );
		}

		[[ nodiscard ]] VkResult waitPresented ( Chain& c, uint64_t id, uint64_t timeout )
		{
			std::unique_lock	held ( c.lock );
			return waitFor ( c, held, timeout, [ &c, id ] { return c.presented >= id; } ) ? VK_SUCCESS : VK_TIMEOUT;
		}

		void letGo ( const VkReleaseSwapchainImagesInfoKHR& info, Chain& c )
		{
			{
				std::scoped_lock	held ( c.lock );
				for ( uint32_t i = 0; i < info.imageIndexCount; ++i )
					if ( info.pImageIndices[ i ] < c.held.size () )
						c.held[ info.pImageIndices[ i ] ] = false;
			}
			c.changed.notify_all ();
		}

		// The function the hook stands for, for the swap chains that are the driver's
		template <typename T>
		[[ nodiscard ]] T nextOf ( T, VkDevice device, const char* name )
		{
			const auto	get = isVulkanHookedAtExports () ? reshade::hooks::call ( vkGetDeviceProcAddr ) : g_vulkan_devices.at ( dispatch_key_from_handle ( device ) )->_dispatch_table.GetDeviceProcAddr;
			return reinterpret_cast<T> ( get ( device, name ) );
		}

		#define NEXT( hook, name ) static const auto next = nextOf ( &hook, device, name )

		VkResult VKAPI_CALL getImages ( VkDevice device, VkSwapchainKHR swapchain, uint32_t* count, VkImage* out )
		{
			NEXT ( getImages, "vkGetSwapchainImagesKHR" );
			const auto	c = chainOf ( swapchain );
			if ( c == nullptr )
				return next ( device, swapchain, count, out );

			const auto	all = uint32_t ( c->images.size () );
			if ( out == nullptr )
			{
				*count = all;
				return VK_SUCCESS;
			}
			*count = std::min ( *count, all );
			std::copy_n ( c->images.begin (), *count, out );
			return *count < all ? VK_INCOMPLETE : VK_SUCCESS;
		}

		VkResult VKAPI_CALL acquireNext ( VkDevice device, VkSwapchainKHR swapchain, uint64_t timeout, VkSemaphore semaphore, VkFence fence, uint32_t* index )
		{
			NEXT ( acquireNext, "vkAcquireNextImageKHR" );
			const auto	c = chainOf ( swapchain );
			return c != nullptr ? acquire ( *c, timeout, semaphore, fence, index ) : next ( device, swapchain, timeout, semaphore, fence, index );
		}

		VkResult VKAPI_CALL acquireNext2 ( VkDevice device, const VkAcquireNextImageInfoKHR* info, uint32_t* index )
		{
			NEXT ( acquireNext2, "vkAcquireNextImage2KHR" );
			const auto	c = chainOf ( info->swapchain );
			return c != nullptr ? acquire ( *c, info->timeout, info->semaphore, info->fence, index ) : next ( device, info, index );
		}

		VkResult VKAPI_CALL getStatus ( VkDevice device, VkSwapchainKHR swapchain )
		{
			NEXT ( getStatus, "vkGetSwapchainStatusKHR" );
			return isOffscreen ( swapchain ) ? VK_SUCCESS : next ( device, swapchain );
		}

		VkResult VKAPI_CALL waitForPresent ( VkDevice device, VkSwapchainKHR swapchain, uint64_t id, uint64_t timeout )
		{
			NEXT ( waitForPresent, "vkWaitForPresentKHR" );
			const auto	c = chainOf ( swapchain );
			return c != nullptr ? waitPresented ( *c, id, timeout ) : next ( device, swapchain, id, timeout );
		}

		VkResult VKAPI_CALL waitForPresent2 ( VkDevice device, VkSwapchainKHR swapchain, const WaitInfo* info )
		{
			NEXT ( waitForPresent2, "vkWaitForPresent2KHR" );
			const auto	c = chainOf ( swapchain );
			return c != nullptr ? waitPresented ( *c, info->id, info->timeout ) : next ( device, swapchain, info );
		}

		VkResult VKAPI_CALL releaseImages ( VkDevice device, const VkReleaseSwapchainImagesInfoKHR* info )
		{
			NEXT ( releaseImages, "vkReleaseSwapchainImagesKHR" );
			const auto	c = chainOf ( info->swapchain );
			if ( c == nullptr )
				return next ( device, info );
			letGo ( *info, *c );
			return VK_SUCCESS;
		}

		VkResult VKAPI_CALL releaseImagesExt ( VkDevice device, const VkReleaseSwapchainImagesInfoKHR* info )
		{
			NEXT ( releaseImagesExt, "vkReleaseSwapchainImagesEXT" );
			const auto	c = chainOf ( info->swapchain );
			if ( c == nullptr )
				return next ( device, info );
			letGo ( *info, *c );
			return VK_SUCCESS;
		}

		// An add-on's swap chain on the window has the metadata in hand
		void VKAPI_CALL setHdrMetadata ( VkDevice device, uint32_t count, const VkSwapchainKHR* swapchains, const void* metadata )
		{
			NEXT ( setHdrMetadata, "vkSetHdrMetadataEXT" );
			if ( std::none_of ( swapchains, swapchains + count, isOffscreen ) )
				next ( device, count, swapchains, metadata );
		}

		VkResult VKAPI_CALL setSleepMode ( VkDevice device, VkSwapchainKHR swapchain, const void* info )
		{
			NEXT ( setSleepMode, "vkSetLatencySleepModeNV" );
			return isOffscreen ( swapchain ) ? VK_SUCCESS : next ( device, swapchain, info );
		}

		VkResult VKAPI_CALL latencySleep ( VkDevice device, VkSwapchainKHR swapchain, const SleepInfo* info )
		{
			NEXT ( latencySleep, "vkLatencySleepNV" );
			const auto	c = chainOf ( swapchain );
			if ( c == nullptr )
				return next ( device, swapchain, info );
			const VkSemaphoreSignalInfo	signal { VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO, nullptr, info->semaphore, info->value };
			return c->device->_dispatch_table.SignalSemaphore ( device, &signal );
		}

		void VKAPI_CALL setMarker ( VkDevice device, VkSwapchainKHR swapchain, const void* info )
		{
			NEXT ( setMarker, "vkSetLatencyMarkerNV" );
			if ( ! isOffscreen ( swapchain ) )
				next ( device, swapchain, info );
		}

		void VKAPI_CALL getTimings ( VkDevice device, VkSwapchainKHR swapchain, TimingsInfo* info )
		{
			NEXT ( getTimings, "vkGetLatencyTimingsNV" );
			if ( isOffscreen ( swapchain ) )
				info->count = 0;
			else
				next ( device, swapchain, info );
		}

		VkResult VKAPI_CALL setTimingQueue ( VkDevice device, VkSwapchainKHR swapchain, uint32_t size )
		{
			NEXT ( setTimingQueue, "vkSetSwapchainPresentTimingQueueSizeEXT" );
			return isOffscreen ( swapchain ) ? VK_SUCCESS : next ( device, swapchain, size );
		}

		VkResult VKAPI_CALL getTimingProperties ( VkDevice device, VkSwapchainKHR swapchain, void* properties, uint64_t* counter )
		{
			NEXT ( getTimingProperties, "vkGetSwapchainTimingPropertiesEXT" );
			return isOffscreen ( swapchain ) ? VK_NOT_READY : next ( device, swapchain, properties, counter );
		}

		VkResult VKAPI_CALL getTimeDomains ( VkDevice device, VkSwapchainKHR swapchain, DomainsInfo* domains, uint64_t* counter )
		{
			NEXT ( getTimeDomains, "vkGetSwapchainTimeDomainPropertiesEXT" );
			if ( ! isOffscreen ( swapchain ) )
				return next ( device, swapchain, domains, counter );
			domains->count = 0;
			return VK_SUCCESS;
		}

		VkResult VKAPI_CALL getPastTimings ( VkDevice device, const PastInfo* info, PastTimings* timings )
		{
			NEXT ( getPastTimings, "vkGetPastPresentationTimingEXT" );
			if ( ! isOffscreen ( info->swapchain ) )
				return next ( device, info, timings );
			timings->count = 0;
			return VK_SUCCESS;
		}

		#undef NEXT

		struct Hook
		{
			std::string_view	name;
			PFN_vkVoidFunction	function;
		};
	}

	PFN_vkVoidFunction hookOf ( const char* name, PFN_vkVoidFunction next )
	{
		static const Hook	hooks[] {
			{ "vkGetSwapchainImagesKHR", reinterpret_cast<PFN_vkVoidFunction> ( &getImages ) },
			{ "vkAcquireNextImageKHR", reinterpret_cast<PFN_vkVoidFunction> ( &acquireNext ) },
			{ "vkAcquireNextImage2KHR", reinterpret_cast<PFN_vkVoidFunction> ( &acquireNext2 ) },
			{ "vkGetSwapchainStatusKHR", reinterpret_cast<PFN_vkVoidFunction> ( &getStatus ) },
			{ "vkWaitForPresentKHR", reinterpret_cast<PFN_vkVoidFunction> ( &waitForPresent ) },
			{ "vkWaitForPresent2KHR", reinterpret_cast<PFN_vkVoidFunction> ( &waitForPresent2 ) },
			{ "vkReleaseSwapchainImagesKHR", reinterpret_cast<PFN_vkVoidFunction> ( &releaseImages ) },
			{ "vkReleaseSwapchainImagesEXT", reinterpret_cast<PFN_vkVoidFunction> ( &releaseImagesExt ) },
			{ "vkSetHdrMetadataEXT", reinterpret_cast<PFN_vkVoidFunction> ( &setHdrMetadata ) },
			{ "vkSetLatencySleepModeNV", reinterpret_cast<PFN_vkVoidFunction> ( &setSleepMode ) },
			{ "vkLatencySleepNV", reinterpret_cast<PFN_vkVoidFunction> ( &latencySleep ) },
			{ "vkSetLatencyMarkerNV", reinterpret_cast<PFN_vkVoidFunction> ( &setMarker ) },
			{ "vkGetLatencyTimingsNV", reinterpret_cast<PFN_vkVoidFunction> ( &getTimings ) },
			{ "vkSetSwapchainPresentTimingQueueSizeEXT", reinterpret_cast<PFN_vkVoidFunction> ( &setTimingQueue ) },
			{ "vkGetSwapchainTimingPropertiesEXT", reinterpret_cast<PFN_vkVoidFunction> ( &getTimingProperties ) },
			{ "vkGetSwapchainTimeDomainPropertiesEXT", reinterpret_cast<PFN_vkVoidFunction> ( &getTimeDomains ) },
			{ "vkGetPastPresentationTimingEXT", reinterpret_cast<PFN_vkVoidFunction> ( &getPastTimings ) },
		};

		if ( next == nullptr )
			return nullptr;
		const auto	it = std::ranges::find ( hooks, std::string_view ( name ), &Hook::name );
		return it != std::end ( hooks ) ? it->function : next;
	}
}
