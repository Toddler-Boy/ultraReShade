/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <algorithm>
#include <mutex>
#include <string>

#include <Windows.h>

#include <reshade_ultra_json.hpp>

#include "dll_log.hpp"
#include "ultra_home.hpp"
#include "ultra_json.hpp"

extern std::filesystem::path g_reshade_base_path;
extern std::filesystem::path g_target_executable_path;

//-----------------------------------------------------------------------------

namespace
{
	// %APPDATA%\ultraGame: the index is in its app folder, the homes in its games folder, ultraGame's settings, the payload and NVIDIA's DLLs below it
	std::filesystem::path	rootFolder;
	std::string				title;
	std::filesystem::path	payloadOverride;
	bool					isPayloadWorkedOut = false;

	[[ nodiscard ]] std::wstring environmentValue ( const wchar_t* name )
	{
		const auto		size = GetEnvironmentVariableW ( name, nullptr, 0 );
		std::wstring	value ( size, L'\0' );
		value.resize ( size != 0 ? GetEnvironmentVariableW ( name, value.data (), size ) : 0 );
		return value;
	}

	[[ nodiscard ]] std::filesystem::path indexPath ()
	{
		if ( auto other = environmentValue ( reshade::ultra::indexVariable ); ! other.empty () )
			return std::filesystem::path ( std::move ( other ) );

		const auto	appData = environmentValue ( L"APPDATA" );
		return appData.empty () ? std::filesystem::path () : std::filesystem::path ( appData ) / L"ultraGame" / L"app" / L"installed.json";
	}

	// As the index writes them: lower case, backslashes
	[[ nodiscard ]] std::string indexKey ( const std::filesystem::path& exe )
	{
		auto	text = exe.native ();
		std::ranges::replace ( text, L'/', L'\\' );

		std::wstring	lower ( text.size (), L'\0' );
		const auto		size = LCMapStringEx ( LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.c_str (), static_cast<int> ( text.size () ), lower.data (),
											   static_cast<int> ( lower.size () ), nullptr, nullptr, 0 );
		lower.resize ( static_cast<size_t> ( std::max ( size, 0 ) ) );

		const auto	bytes = WideCharToMultiByte ( CP_UTF8, 0, lower.c_str (), static_cast<int> ( lower.size () ), nullptr, 0, nullptr, nullptr );
		std::string	key ( static_cast<size_t> ( std::max ( bytes, 0 ) ), '\0' );
		WideCharToMultiByte ( CP_UTF8, 0, lower.c_str (), static_cast<int> ( lower.size () ), key.data (), bytes, nullptr, nullptr );
		return key;
	}

	[[ nodiscard ]] std::vector<std::filesystem::path> payloadEffectFolders ()
	{
		const auto&	payload = reshade::ultra::payloadFolder ();
		return { payload / L"ultragame", payload / L"present" / L"reshade-shaders" / L"Shaders", payload / L"shaders" };
	}

	// A file directly in one of them; found files are resolved paths, so the folders are resolved too
	[[ nodiscard ]] bool isInPayloadEffectFolder ( const std::filesystem::path& file )
	{
		std::error_code	error;
		const auto		folder = std::filesystem::weakly_canonical ( file.parent_path (), error );

		return std::ranges::any_of ( payloadEffectFolders (), [ &folder ] ( const std::filesystem::path& payload )
		{
			std::error_code	ignored;
			return _wcsicmp ( std::filesystem::weakly_canonical ( payload, ignored ).c_str (), folder.c_str () ) == 0;
		} );
	}

	// A folder as a value names it, absolute and without a closing separator; empty when it names none
	[[ nodiscard ]] std::filesystem::path folderNamed ( const std::wstring& value )
	{
		if ( value.empty () )
			return {};

		std::error_code	error;
		auto			folder = std::filesystem::absolute ( std::filesystem::path ( value ), error ).lexically_normal ();

		if ( ! folder.has_filename () )
			folder = folder.parent_path ();

		return folder;
	}

	[[ nodiscard ]] std::filesystem::path folderOf ( const wchar_t* variable )
	{
		return folderNamed ( environmentValue ( variable ) );
	}

	void tellDebugger ( const std::wstring& text )
	{
		OutputDebugStringW ( ( L"ultraReShade: " + text + L"\n" ).c_str () );
	}
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::findHome ( const std::filesystem::path& exe )
{
	const auto	index = indexPath ();

	if ( index.empty () )
	{
		tellDebugger ( L"no APPDATA folder, so no index of installed games: inactive." );
		return {};
	}

	json::error	error;
	const auto	root = readJsonFile ( index, error );

	if ( root == nullptr )
	{
		tellDebugger ( std::wstring ( L"the index of installed games can't be used, inactive: " ) + std::filesystem::u8path ( error.message ).wstring () );
		return {};
	}

	const char*	folder = nullptr;
	size_t		length = 0;

	if ( ! ReShadeJsonGetString ( ReShadeJsonFind ( ReShadeJsonFind ( root.get (), "exes" ), indexKey ( exe ).c_str () ), &folder, &length ) || length == 0 )
	{
		tellDebugger ( L"'" + exe.native () + L"' is not in '" + index.native () + L"': inactive." );
		return {};
	}

	rootFolder = index.parent_path ().parent_path ();

	const auto	home = rootFolder / L"games" / std::filesystem::u8path ( std::string ( folder, length ) );

	json::error	recordError;
	const auto	record = readJsonFile ( home / L"game.json", recordError );
	const char*	text = nullptr;

	if ( record != nullptr && ReShadeJsonGetString ( ReShadeJsonFind ( ReShadeJsonFind ( record.get (), "install" ), "title" ), &text, &length ) )
		title.assign ( text, length );

	return home;
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::curatedSettingsPath ()
{
	return g_reshade_base_path / L"reshade.json";
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::userSettingsPath ()
{
	return g_reshade_base_path / L"reshade-user.json";
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::logsFolder ()
{
	return g_reshade_base_path / L"logs";
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::logPath ()
{
	return logsFolder () / L"reshade.log";
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::appSettingsPath ()
{
	return rootFolder / L"settings.json";
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::scanCachePath ()
{
	return rootFolder / L"app" / L"scan-cache.json";
}
//-----------------------------------------------------------------------------

bool reshade::ultra::isDevelopmentOn ()
{
	static const auto	isOn = []
	{
		json::error	error;
		const auto	root = readJsonFile ( appSettingsPath (), error );

		auto		on = false;

		return root != nullptr && ReShadeJsonGetBool ( ReShadeJsonFind ( ReShadeJsonFind ( root.get (), "development" ), "enabled" ), &on ) && on;
	} ();

	return isOn;
}
//-----------------------------------------------------------------------------

bool reshade::ultra::isDiagnosticsOn ()
{
	if ( ! isDevelopmentOn () )
		return false;

	for ( const auto* name : { L"addon-settings.json", L"addon-defaults.json" } )
	{
		json::error	error;
		const auto	root = readJsonFile ( g_reshade_base_path / name, error );
		auto		on = false;

		if ( root != nullptr && ReShadeJsonGetBool ( ReShadeJsonFind ( ReShadeJsonFind ( root.get (), "development" ), "diagnosticsEnabled" ), &on ) )
			return on;
	}

	return false;
}
//-----------------------------------------------------------------------------

const std::filesystem::path& reshade::ultra::sourceFolder ()
{
	static const auto	folder = []
	{
		auto	named = environmentValue ( sourceVariable );
		while ( named.size () > 1 && ( named.back () == L'\\' || named.back () == L'/' ) )
			named.pop_back ();

		if ( named.empty () )
			return std::filesystem::path ();

		if ( ! reshade::ultra::isDevelopmentOn () )
		{
			reshade::log::message ( reshade::log::level::info, "ULTRAGAME_SOURCE is ignored: Developer mode is off." );
			return std::filesystem::path ();
		}

		std::error_code			error;
		const std::filesystem::path	checkout ( named );
		const char*				why = ! std::filesystem::is_directory ( checkout, error ) ? "is not a folder"
									: ! std::filesystem::is_directory ( checkout / L"Data" / L"curation", error ) ? "has no Data\\curation, so it is no ultraGame checkout"
									: ! std::filesystem::is_regular_file ( checkout / L"build.sh", error ) ? "has no build.sh, so it is no ultraGame checkout" : nullptr;

		if ( why == nullptr )
			return checkout;

		reshade::log::message ( reshade::log::level::warning, "ULTRAGAME_SOURCE is ignored: '%s' %s.", checkout.u8string ().c_str (), why );
		return std::filesystem::path ();
	} ();

	return folder;
}
//-----------------------------------------------------------------------------

void reshade::ultra::setPayloadFolder ( const std::filesystem::path& folder )
{
	if ( isPayloadWorkedOut )
	{
		tellDebugger ( L"the payload folder was already worked out, '" + folder.native () + L"' comes too late." );
		return;
	}

	payloadOverride = folderNamed ( folder.native () );
}
//-----------------------------------------------------------------------------

const std::filesystem::path& reshade::ultra::payloadFolder ()
{
	static const auto	folder = []
	{
		isPayloadWorkedOut = true;
		return ! payloadOverride.empty () ? payloadOverride : rootFolder / L"runtime" / L"payload";
	} ();

	return folder;
}
//-----------------------------------------------------------------------------

const std::filesystem::path& reshade::ultra::nvidiaFolder ()
{
	static const auto	folder = []
	{
		auto	named = folderOf ( nvidiaVariable );
		return ! named.empty () ? named : rootFolder / L"runtime" / L"nvidia";
	} ();

	return folder;
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::dxvkFolder ()
{
	return rootFolder / L"runtime" / L"dxvk";
}
//-----------------------------------------------------------------------------

std::filesystem::path reshade::ultra::copiesFolder ()
{
	return g_reshade_base_path / L"loaded";
}
//-----------------------------------------------------------------------------

bool reshade::ultra::makeCopiesFolder ()
{
	const auto		folder = copiesFolder ();
	std::error_code	error;
	std::filesystem::create_directories ( folder, error );

	if ( ! std::filesystem::is_directory ( folder, error ) )
	{
		static std::once_flag	isLogged;
		std::call_once ( isLogged, [ &folder ] { reshade::log::message ( reshade::log::level::error, "The folder for add-on copies, '%s', could not be made.", folder.u8string ().c_str () ); } );
		return false;
	}

	return true;
}
//-----------------------------------------------------------------------------

std::vector<std::filesystem::path> reshade::ultra::effectSearchPaths ()
{
	auto	paths = payloadEffectFolders ();
	paths.push_back ( g_target_executable_path.parent_path () / L"reshade-shaders" / L"Shaders" );
	return paths;
}
//-----------------------------------------------------------------------------

std::vector<std::filesystem::path> reshade::ultra::textureSearchPaths ()
{
	const auto&	payload = payloadFolder ();
	return { payload / L"ultragame", payload / L"textures", g_target_executable_path.parent_path () / L"reshade-shaders" / L"Textures" };
}
//-----------------------------------------------------------------------------

bool reshade::ultra::isEffectListed ( const std::filesystem::path& file, const std::vector<std::string>& named )
{
	if ( ! isInPayloadEffectFolder ( file ) )
		return true;

	const auto	name = file.filename ().native ();
	return std::ranges::any_of ( named, [ &name ] ( const std::string& entry ) { return _wcsicmp ( std::filesystem::u8path ( entry ).c_str (), name.c_str () ) == 0; } );
}
//-----------------------------------------------------------------------------

std::vector<std::filesystem::path> reshade::ultra::listedEffects ( const std::vector<std::filesystem::path>& found, const std::vector<std::string>& named )
{
	std::vector<std::filesystem::path>	payloadFiles;

	for ( const auto& file : found )
		if ( isInPayloadEffectFolder ( file ) && isEffectListed ( file, named ) )
			payloadFiles.push_back ( file );

	std::vector<std::filesystem::path>	listed;

	for ( const auto& file : found )
	{
		if ( ! isInPayloadEffectFolder ( file ) )
		{
			const auto	same = std::ranges::find_if ( payloadFiles, [ &file ] ( const std::filesystem::path& ours ) { return _wcsicmp ( ours.filename ().c_str (), file.filename ().c_str () ) == 0; } );

			if ( same != payloadFiles.end () )
			{
				reshade::log::message ( reshade::log::level::warning, "Effect '%s' has the name of ultraGame's '%s': ultraGame's is the one used.", file.u8string ().c_str (), same->u8string ().c_str () );
				continue;
			}
		}
		else if ( ! isEffectListed ( file, named ) )
			continue;

		listed.push_back ( file );
	}

	return listed;
}
//-----------------------------------------------------------------------------

const std::string& reshade::ultra::gameTitle ()
{
	return title;
}
//-----------------------------------------------------------------------------

void reshade::ultra::logHome ()
{
	reshade::log::message ( reshade::log::level::info, "Home '%s': '%s' with '%s' on top (changes go into the latter), hotkeys from '%s'.",
							g_reshade_base_path.u8string ().c_str (), curatedSettingsPath ().filename ().u8string ().c_str (),
							userSettingsPath ().filename ().u8string ().c_str (), appSettingsPath ().u8string ().c_str () );
	reshade::log::message ( reshade::log::level::info, "Payload folder '%s', NVIDIA folder '%s', add-on copies in '%s'.",
							payloadFolder ().u8string ().c_str (), nvidiaFolder ().u8string ().c_str (), copiesFolder ().u8string ().c_str () );
}
