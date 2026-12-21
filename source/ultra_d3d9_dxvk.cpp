/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <atomic>
#include <filesystem>

#include <Windows.h>
#include <d3d9.h>

#include "dll_log.hpp"
#include "hook_manager.hpp"
#include "ini_file.hpp"
#include "ultra_d3d9_dxvk.hpp"
#include "ultra_home.hpp"

extern std::filesystem::path get_system_path ();

//-----------------------------------------------------------------------------

namespace
{
	std::atomic<bool>	isHookedAtExports = false;

	// DXVK's d3d9.dll, loaded at the first call; null when it does not load
	[[ nodiscard ]] HMODULE dxvkModule ()
	{
		static const auto	module = []
		{
			// The loader leaves ultraReShade's own layer out of this process: it is hooked once, at the exports
			SetEnvironmentVariableW ( L"DISABLE_VK_LAYER_reshade_1", L"1" );
			reshade::hooks::register_module ( get_system_path () / L"vulkan-1.dll" );
			isHookedAtExports = true;

#ifdef _WIN64
			const auto	path = reshade::ultra::dxvkFolder () / L"x64" / L"d3d9.dll";
#else
			const auto	path = reshade::ultra::dxvkFolder () / L"x32" / L"d3d9.dll";
#endif
			const auto	loaded = LoadLibraryW ( path.c_str () );

			if ( loaded == nullptr )
				reshade::log::message ( reshade::log::level::error, "DXVK's '%s' does not load (error code %lu): the game gets no Direct3D 9.", path.u8string ().c_str (), GetLastError () );
			else
				reshade::log::message ( reshade::log::level::always, "DirectX 9 runs on DXVK, '%s'.", path.u8string ().c_str () );

			return loaded;
		} ();

		return module;
	}

	// An export of DXVK's d3d9.dll; null without DXVK, or when it has none of the name (logged)
	[[ nodiscard ]] FARPROC dxvkExport ( const char* name )
	{
		const auto	module = dxvkModule ();

		if ( module == nullptr )
			return nullptr;

		const auto	found = GetProcAddress ( module, name );

		if ( found == nullptr )
			reshade::log::message ( reshade::log::level::error, "DXVK's d3d9.dll has no %s: the game gets no Direct3D 9.", name );

		return found;
	}
}
//-----------------------------------------------------------------------------

bool reshade::ultra::isDirect3D9OnDxvk ()
{
	static const bool	isOn = reshade::global_config ().get ( "INSTALL", "Direct3D9OnDxvkEnabled" );

	return isOn;
}
//-----------------------------------------------------------------------------

IDirect3D9* reshade::ultra::createDirect3D9OnDxvk ( const unsigned int sdkVersion )
{
	const auto	create = reinterpret_cast<IDirect3D9* ( WINAPI* ) ( UINT )> ( dxvkExport ( "Direct3DCreate9" ) );

	return create != nullptr ? create ( sdkVersion ) : nullptr;
}
//-----------------------------------------------------------------------------

long reshade::ultra::createDirect3D9ExOnDxvk ( const unsigned int sdkVersion, IDirect3D9Ex** d3d )
{
	const auto	create = reinterpret_cast<HRESULT ( WINAPI* ) ( UINT, IDirect3D9Ex** )> ( dxvkExport ( "Direct3DCreate9Ex" ) );

	return create != nullptr ? create ( sdkVersion, d3d ) : D3DERR_NOTAVAILABLE;
}
//-----------------------------------------------------------------------------

bool reshade::ultra::isVulkanHookedAtExports ()
{
	return isHookedAtExports;
}
//-----------------------------------------------------------------------------
