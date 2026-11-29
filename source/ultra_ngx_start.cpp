/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include <Windows.h>
#include <intrin.h>

#include "dll_log.hpp"
#include "hook_manager.hpp"
#include "ultra_home.hpp"
#include "ultra_ngx_start.hpp"

//-----------------------------------------------------------------------------

#ifdef _WIN64

// NGX knows its caller by the return address, so an entry we hand out changes the folder list and jumps to NGX's entry, never calls it.
// NGX copies the list during the call; ours lives in the calling thread until its next start
namespace
{
	// NVSDK_NGX_FeatureCommonInfo as NGX's core reads it: the list, then what later SDK versions added
	struct CommonInfo
	{
		const wchar_t* const*	paths;
		uint32_t				length;
		void*					internalData;				// since SDK 0x13
		void*					loggingCallback;			// since SDK 0x14
		uint32_t				minimumLoggingLevel;
		bool					isOtherLoggingDisabled;
	};

	static_assert ( sizeof ( CommonInfo ) == 0x28 && offsetof ( CommonInfo, internalData ) == 0x10 && offsetof ( CommonInfo, loggingCallback ) == 0x18 );

	constexpr uint32_t	versionWithInternalData = 0x13;
	constexpr uint32_t	versionWithLogging = 0x14;

	// What the core reads of the struct the game passed with its SDK version
	[[ nodiscard ]] size_t infoBytes ( uint32_t version )
	{
		return version >= versionWithLogging ? sizeof ( CommonInfo ) : version >= versionWithInternalData ? offsetof ( CommonInfo, loggingCallback ) : offsetof ( CommonInfo, internalData );
	}

	enum class Entry : size_t
	{
		d3d11Init, d3d11InitExt, d3d11InitProjectId,
		d3d12Init, d3d12InitExt, d3d12InitProjectId,
		vulkanInit, vulkanInitExt, vulkanInitExt2, vulkanInitProjectId, vulkanInitProjectIdExt,
		count
	};

	constexpr auto	entryCount = static_cast<size_t> ( Entry::count );

	constexpr std::array<const char*, entryCount>	entryNames = {
		"NVSDK_NGX_D3D11_Init", "NVSDK_NGX_D3D11_Init_Ext", "NVSDK_NGX_D3D11_Init_ProjectID",
		"NVSDK_NGX_D3D12_Init", "NVSDK_NGX_D3D12_Init_Ext", "NVSDK_NGX_D3D12_Init_ProjectID",
		"NVSDK_NGX_VULKAN_Init", "NVSDK_NGX_VULKAN_Init_Ext", "NVSDK_NGX_VULKAN_Init_Ext2", "NVSDK_NGX_VULKAN_Init_ProjectID", "NVSDK_NGX_VULKAN_Init_ProjectID_Ext" };

	[[ nodiscard ]] const char* nameOf ( Entry entry )
	{
		return entryNames[ static_cast<size_t> ( entry ) ];
	}

	// NGX's own address of each entry, the first one looked up: the entry we hand out jumps there
	std::array<std::atomic<void*>, entryCount>	realEntries {};
	std::array<std::once_flag, entryCount>		secondAddressLogged;

	template <typename Call>
	[[ nodiscard ]] Call realOf ( Entry entry )
	{
		return reinterpret_cast<Call> ( realEntries[ static_cast<size_t> ( entry ) ].load ( std::memory_order_acquire ) );
	}

	//-------------------------------------------------------------------------

	[[ nodiscard ]] const std::wstring& nvidiaList ()
	{
		static const auto	text = reshade::ultra::nvidiaFolder ().native () + L'\\';
		return text;
	}

	[[ nodiscard ]] std::wstring_view withoutSeparator ( std::wstring_view folder )
	{
		while ( ! folder.empty () && ( folder.back () == L'\\' || folder.back () == L'/' ) )
			folder.remove_suffix ( 1 );

		return folder;
	}

	[[ nodiscard ]] bool isNvidiaFolder ( const wchar_t* folder )
	{
		if ( folder == nullptr )
			return false;

		const auto	a = withoutSeparator ( folder );
		const auto	b = withoutSeparator ( nvidiaList () );
		return a.size () == b.size () && _wcsnicmp ( a.data (), b.data (), a.size () ) == 0;
	}

	[[ nodiscard ]] bool hasNvidiaDlls ()
	{
		std::error_code	error;

		for ( const auto& entry : std::filesystem::directory_iterator ( reshade::ultra::nvidiaFolder (), error ) )
			if ( _wcsnicmp ( entry.path ().filename ().c_str (), L"nvngx", 5 ) == 0 && _wcsicmp ( entry.path ().extension ().c_str (), L".dll" ) == 0 )
				return true;

		return false;
	}

	[[ nodiscard ]] std::string moduleNameOf ( const void* address )
	{
		HMODULE	module = nullptr;
		wchar_t	path[ MAX_PATH ] {};

		if ( ! GetModuleHandleExW ( GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, static_cast<LPCWSTR> ( address ), &module )
			 || GetModuleFileNameW ( module, path, MAX_PATH ) == 0 )
			return "an unknown module";

		return std::filesystem::path ( path ).filename ().u8string ();
	}

	[[ nodiscard ]] std::string listText ( const wchar_t* const* paths, size_t count )
	{
		std::string	text;

		for ( size_t i = 0; i < count; ++i )
			text += ( i == 0 ? "'" : ", '" ) + ( paths[ i ] != nullptr ? std::filesystem::path ( paths[ i ] ).u8string () : std::string ( "null" ) ) + "'";

		return text.empty () ? "none" : text;
	}

	thread_local std::vector<const wchar_t*>	passedPaths;
	thread_local CommonInfo						passedInfo;

	// The list the start entry gets: the game's own where the NVIDIA folder can't be put first, else a copy with it first
	[[ nodiscard ]] const CommonInfo* listFor ( Entry entry, const CommonInfo* game, uint32_t version, const void* returnAddress )
	{
		const auto	caller = moduleNameOf ( returnAddress );
		const auto	count = game != nullptr && game->paths != nullptr ? static_cast<size_t> ( game->length ) : size_t ( 0 );
		const auto	why = ! hasNvidiaDlls () ? "the NVIDIA folder holds no nvngx DLL" : count != 0 && isNvidiaFolder ( game->paths[ 0 ] ) ? "its list starts with the NVIDIA folder already" : nullptr;

		if ( why != nullptr )
		{
			reshade::log::message ( reshade::log::level::info, "NGX start %s by %s passed on unchanged, %s: folders %s.", nameOf ( entry ), caller.c_str (),
									why, listText ( count != 0 ? game->paths : nullptr, count ).c_str () );
			return game;
		}

		passedPaths.assign ( 1, nvidiaList ().c_str () );

		if ( count != 0 )
			passedPaths.insert ( passedPaths.end (), game->paths, game->paths + count );

		passedInfo = {};

		if ( game != nullptr )
			std::memcpy ( &passedInfo, game, infoBytes ( version ) );

		passedInfo.paths = passedPaths.data ();
		passedInfo.length = static_cast<uint32_t> ( passedPaths.size () );

		reshade::log::message ( reshade::log::level::info, "NGX start %s by %s with the NVIDIA folder first: folders %s.", nameOf ( entry ), caller.c_str (),
								listText ( passedInfo.paths, passedPaths.size () ).c_str () );
		return &passedInfo;
	}

	void noteNoList ( Entry entry, const void* returnAddress )
	{
		reshade::log::message ( reshade::log::level::info, "NGX start %s by %s passed on unchanged: the call carries no folder list, so the NVIDIA folder can't be named.",
								nameOf ( entry ), moduleNameOf ( returnAddress ).c_str () );
	}

	//-------------------------------------------------------------------------
	// The start entries as NGX's core takes them (the argument before the list is the game's SDK version). A plain jump: the
	// frame is gone before NGX runs and its caller is the game's

	using Result = uint32_t;
	using D3dInit = Result ( * ) ( uint64_t, const wchar_t*, void*, uint32_t );
	using D3dInitExt = Result ( * ) ( uint64_t, const wchar_t*, void*, uint32_t, const CommonInfo* );
	using D3dInitProjectId = Result ( * ) ( const char*, uint32_t, const char*, const wchar_t*, void*, uint32_t, const CommonInfo* );
	using VulkanInit = Result ( * ) ( uint64_t, const wchar_t*, void*, void*, void*, uint32_t );
	using VulkanInitExt = Result ( * ) ( uint64_t, const wchar_t*, void*, void*, void*, uint32_t, const CommonInfo* );
	using VulkanInitExt2 = Result ( * ) ( uint64_t, const wchar_t*, void*, void*, void*, void*, void*, uint32_t, const CommonInfo* );
	using VulkanInitProjectId = Result ( * ) ( const char*, uint32_t, const char*, const wchar_t*, void*, void*, void*, uint32_t, const CommonInfo* );
	using VulkanInitProjectIdExt = Result ( * ) ( const char*, uint32_t, const char*, const wchar_t*, void*, void*, void*, void*, void*, uint32_t, const CommonInfo* );

	template <Entry E>
	Result thunkD3dInit ( uint64_t appId, const wchar_t* dataPath, void* device, uint32_t version )
	{
		noteNoList ( E, _ReturnAddress () );
		[[ clang::musttail ]] return realOf<D3dInit> ( E ) ( appId, dataPath, device, version );
	}

	template <Entry E>
	Result thunkD3dInitExt ( uint64_t appId, const wchar_t* dataPath, void* device, uint32_t version, const CommonInfo* info )
	{
		const auto	passed = listFor ( E, info, version, _ReturnAddress () );
		[[ clang::musttail ]] return realOf<D3dInitExt> ( E ) ( appId, dataPath, device, version, passed );
	}

	template <Entry E>
	Result thunkD3dInitProjectId ( const char* projectId, uint32_t engine, const char* engineVersion, const wchar_t* dataPath, void* device, uint32_t version, const CommonInfo* info )
	{
		const auto	passed = listFor ( E, info, version, _ReturnAddress () );
		[[ clang::musttail ]] return realOf<D3dInitProjectId> ( E ) ( projectId, engine, engineVersion, dataPath, device, version, passed );
	}

	Result thunkVulkanInit ( uint64_t appId, const wchar_t* dataPath, void* instance, void* physical, void* device, uint32_t version )
	{
		noteNoList ( Entry::vulkanInit, _ReturnAddress () );
		[[ clang::musttail ]] return realOf<VulkanInit> ( Entry::vulkanInit ) ( appId, dataPath, instance, physical, device, version );
	}

	Result thunkVulkanInitExt ( uint64_t appId, const wchar_t* dataPath, void* instance, void* physical, void* device, uint32_t version, const CommonInfo* info )
	{
		const auto	passed = listFor ( Entry::vulkanInitExt, info, version, _ReturnAddress () );
		[[ clang::musttail ]] return realOf<VulkanInitExt> ( Entry::vulkanInitExt ) ( appId, dataPath, instance, physical, device, version, passed );
	}

	Result thunkVulkanInitExt2 ( uint64_t appId, const wchar_t* dataPath, void* instance, void* physical, void* device, void* instanceProc, void* deviceProc, uint32_t version,
								 const CommonInfo* info )
	{
		const auto	passed = listFor ( Entry::vulkanInitExt2, info, version, _ReturnAddress () );
		[[ clang::musttail ]] return realOf<VulkanInitExt2> ( Entry::vulkanInitExt2 ) ( appId, dataPath, instance, physical, device, instanceProc, deviceProc, version, passed );
	}

	Result thunkVulkanInitProjectId ( const char* projectId, uint32_t engine, const char* engineVersion, const wchar_t* dataPath, void* instance, void* physical, void* device,
									  uint32_t version, const CommonInfo* info )
	{
		const auto	passed = listFor ( Entry::vulkanInitProjectId, info, version, _ReturnAddress () );
		[[ clang::musttail ]] return realOf<VulkanInitProjectId> ( Entry::vulkanInitProjectId ) ( projectId, engine, engineVersion, dataPath, instance, physical, device, version, passed );
	}

	Result thunkVulkanInitProjectIdExt ( const char* projectId, uint32_t engine, const char* engineVersion, const wchar_t* dataPath, void* instance, void* physical, void* device,
										 void* instanceProc, void* deviceProc, uint32_t version, const CommonInfo* info )
	{
		const auto	passed = listFor ( Entry::vulkanInitProjectIdExt, info, version, _ReturnAddress () );
		[[ clang::musttail ]] return realOf<VulkanInitProjectIdExt> ( Entry::vulkanInitProjectIdExt ) ( projectId, engine, engineVersion, dataPath, instance, physical, device,
																									 instanceProc, deviceProc, version, passed );
	}

	[[ nodiscard ]] FARPROC thunkOf ( Entry entry )
	{
		switch ( entry )
		{
			case Entry::d3d11Init:				return reinterpret_cast<FARPROC> ( thunkD3dInit<Entry::d3d11Init> );
			case Entry::d3d11InitExt:			return reinterpret_cast<FARPROC> ( thunkD3dInitExt<Entry::d3d11InitExt> );
			case Entry::d3d11InitProjectId:		return reinterpret_cast<FARPROC> ( thunkD3dInitProjectId<Entry::d3d11InitProjectId> );
			case Entry::d3d12Init:				return reinterpret_cast<FARPROC> ( thunkD3dInit<Entry::d3d12Init> );
			case Entry::d3d12InitExt:			return reinterpret_cast<FARPROC> ( thunkD3dInitExt<Entry::d3d12InitExt> );
			case Entry::d3d12InitProjectId:		return reinterpret_cast<FARPROC> ( thunkD3dInitProjectId<Entry::d3d12InitProjectId> );
			case Entry::vulkanInit:				return reinterpret_cast<FARPROC> ( thunkVulkanInit );
			case Entry::vulkanInitExt:			return reinterpret_cast<FARPROC> ( thunkVulkanInitExt );
			case Entry::vulkanInitExt2:			return reinterpret_cast<FARPROC> ( thunkVulkanInitExt2 );
			case Entry::vulkanInitProjectId:	return reinterpret_cast<FARPROC> ( thunkVulkanInitProjectId );
			case Entry::vulkanInitProjectIdExt:	return reinterpret_cast<FARPROC> ( thunkVulkanInitProjectIdExt );
			case Entry::count:					break;
		}

		return nullptr;
	}

	//-------------------------------------------------------------------------

	using GetProcAddressCall = FARPROC ( WINAPI* ) ( HMODULE, LPCSTR );

	GetProcAddressCall	realGetProcAddress = nullptr;

	[[ nodiscard ]] bool findEntry ( const char* name, Entry& entry )
	{
		for ( size_t i = 0; i < entryCount; ++i )
			if ( std::strcmp ( name, entryNames[ i ] ) == 0 )
			{
				entry = static_cast<Entry> ( i );
				return true;
			}

		return false;
	}

	// NGX's feature modules (nvngx_dlss.dll and the like) export the whole API for the core's own use, with other arguments; the core does not
	// export the snippet version
	[[ nodiscard ]] bool isFeatureModule ( HMODULE module )
	{
		return realGetProcAddress ( module, "NVSDK_NGX_GetSnippetVersion" ) != nullptr;
	}

	FARPROC WINAPI onGetProcAddress ( HMODULE module, LPCSTR name )
	{
		const auto	real = realGetProcAddress ( module, name );

		if ( real == nullptr || reinterpret_cast<uintptr_t> ( name ) <= 0xFFFF || std::strncmp ( name, "NVSDK_NGX_", 10 ) != 0 )
			return real;

		auto	entry = Entry::count;

		if ( ! findEntry ( name, entry ) || isFeatureModule ( module ) )
			return real;

		const auto	thunk = thunkOf ( entry );
		void*		expected = nullptr;
		auto&		slot = realEntries[ static_cast<size_t> ( entry ) ];

		if ( thunk != nullptr && ( slot.compare_exchange_strong ( expected, reinterpret_cast<void*> ( real ) ) || expected == reinterpret_cast<void*> ( real ) ) )
			return thunk;

		std::call_once ( secondAddressLogged[ static_cast<size_t> ( entry ) ], [ entry, expected, real ]
		{
			reshade::log::message ( reshade::log::level::warning, "NGX's %s was looked up at %p after %p: the second one is not watched.", nameOf ( entry ),
									reinterpret_cast<void*> ( real ), expected );
		} );
		return real;
	}
}
#endif
//-----------------------------------------------------------------------------

void reshade::ultra::followNgxStart ()
{
#ifdef _WIN64
	static std::once_flag	isFollowing;

	std::call_once ( isFollowing, []
	{
		const auto	target = reinterpret_cast<reshade::hook::address> ( GetProcAddress ( GetModuleHandleW ( L"kernel32.dll" ), "GetProcAddress" ) );

		// Queued, so the lookups wait for the trampoline to be known
		if ( target == nullptr || ! hooks::install ( "GetProcAddress", target, onGetProcAddress, true ) )
		{
			log::message ( log::level::error, "NGX's starts are not watched: GetProcAddress could not be hooked." );
			return;
		}

		realGetProcAddress = hooks::call ( onGetProcAddress, target );

		if ( realGetProcAddress == nullptr || ! hook::apply_queued_actions () )
			log::message ( log::level::error, "NGX's starts are not watched: the hook on GetProcAddress could not be enabled." );
	} );
#endif
}
//-----------------------------------------------------------------------------
