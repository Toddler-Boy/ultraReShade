/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <filesystem>
#include <string>
#include <vector>

//-----------------------------------------------------------------------------

// A game's home, %APPDATA%\ultraGame\user\games\<folder>: ultraGame's index (user\installed.json) names it for each
// installed exe, and ReShade runs only in a listed exe. The home is ReShade's base path: reshade.json (ultraGame's, never
// written here), reshade-user.json (the user's changes, the only file ReShade writes) and reshade.log
namespace reshade::ultra
{
	// Names another index file (its folder takes the place of %APPDATA%\ultraGame\user); the test application sets it
	inline constexpr wchar_t	indexVariable[] = L"ULTRAGAME_INDEX";

	// The exe's home from the index, empty when the exe is not listed. A plain file read, fit for DllMain; nothing is logged
	// yet, the reason for an empty result goes to the debugger's output
	[[ nodiscard ]] std::filesystem::path findHome ( const std::filesystem::path& exe );

	// Below need the home as the base path
	[[ nodiscard ]] std::filesystem::path curatedSettingsPath ();
	[[ nodiscard ]] std::filesystem::path userSettingsPath ();
	[[ nodiscard ]] std::filesystem::path logPath ();

	// ultraGame's own settings (settings.json beside the user folder): its section hotkeys holds ReShade's [INPUT] keys,
	// screenshots the screenshot folder
	[[ nodiscard ]] std::filesystem::path appSettingsPath ();

	// Developer mode (the development tools): development/enabled in ultraGame's settings.json, read once at the first call (after the
	// home is found) and never again, so one value holds for the whole run. A file that is missing or does not read is off
	[[ nodiscard ]] bool isDevelopmentOn ();

	// The ultraGame checkout the environment variable ULTRAGAME_SOURCE names, with Developer mode on; empty otherwise: it holds Data\curation and build.sh,
	// else the variable is ignored and the reason logged (once, so the first call is made with the log open). With one, the theme is
	// read from the checkout and its Builds\vs\live is the payload folder
	inline constexpr wchar_t	sourceVariable[] = L"ULTRAGAME_SOURCE";
	[[ nodiscard ]] const std::filesystem::path& sourceFolder ();

	// The folders every game shares, worked out here alone (after findHome). The payload folder holds what games load (addons\, ultragame\,
	// present\, shaders\, textures\): a variable's folder, else the source folder's Builds\vs\live, else payload beside the index's parent.
	// NVIDIA's DLLs: a variable's folder, else nvidia beside the index's parent. The variables are for a test, as ULTRAGAME_INDEX
	inline constexpr wchar_t	payloadVariable[] = L"ULTRAGAME_PAYLOAD";
	inline constexpr wchar_t	nvidiaVariable[] = L"ULTRAGAME_NVIDIA";
	[[ nodiscard ]] const std::filesystem::path& payloadFolder ();
	[[ nodiscard ]] const std::filesystem::path& nvidiaFolder ();

	// The private copies add-ons load from, loaded\ in the home. makeCopiesFolder makes it: false when it can't be made (logged once)
	[[ nodiscard ]] std::filesystem::path copiesFolder ();
	[[ nodiscard ]] bool makeCopiesFolder ();

	// Where effects, their includes and textures are searched: the payload folder's, then the player's own, reshade-shaders\Shaders and
	// \Textures beside the game's exe (nothing is installed there)
	[[ nodiscard ]] std::vector<std::filesystem::path> effectSearchPaths ();
	[[ nodiscard ]] std::vector<std::filesystem::path> textureSearchPaths ();

	// Which effect files of the search folders a game lists: all of the player's, from the payload folder only those the game's files name
	// (named: effect file names). A player's file named like a payload file the game lists is left out, logged
	[[ nodiscard ]] std::vector<std::filesystem::path> listedEffects ( const std::vector<std::filesystem::path>& found, const std::vector<std::string>& named );
	[[ nodiscard ]] bool isEffectListed ( const std::filesystem::path& file, const std::vector<std::string>& named );

	// The game's shown title from its index entry (UTF-8), empty when the entry has none
	[[ nodiscard ]] const std::string& gameTitle ();

	// Once the log is open: where the home and its files are
	void logHome ();
}
