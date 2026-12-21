/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <filesystem>
#include <string>
#include <vector>

//-----------------------------------------------------------------------------

// A game's home, %APPDATA%\ultraGame\games\<folder>: ultraGame's index (app\installed.json) names it for each
// installed exe, and ReShade runs only in a listed exe. The home is ReShade's base path: reshade.json (ultraGame's, never
// written here), reshade-user.json (the user's changes, the only file ReShade writes), game.json (the title) and the logs folder
namespace reshade::ultra
{
	// Names another index file (its folder's parent takes the place of %APPDATA%\ultraGame); the test application sets it
	inline constexpr wchar_t	indexVariable[] = L"ULTRAGAME_INDEX";

	// The exe's home from the index, empty when the exe is not listed. A plain file read, fit for DllMain; nothing is logged
	// yet, the reason for an empty result goes to the debugger's output
	[[ nodiscard ]] std::filesystem::path findHome ( const std::filesystem::path& exe );

	// Below need the home as the base path
	[[ nodiscard ]] std::filesystem::path curatedSettingsPath ();
	[[ nodiscard ]] std::filesystem::path userSettingsPath ();
	[[ nodiscard ]] std::filesystem::path logsFolder ();
	[[ nodiscard ]] std::filesystem::path logPath ();

	// ultraGame's own settings (settings.json in %APPDATA%\ultraGame): its section hotkeys holds ReShade's [INPUT] keys,
	// screenshots the screenshot folder
	[[ nodiscard ]] std::filesystem::path appSettingsPath ();

	// ultraGame's list of games (app\scan-cache.json in %APPDATA%\ultraGame): their folders, banner pictures and when each was played
	[[ nodiscard ]] std::filesystem::path scanCachePath ();

	// Developer mode (the development tools): development/enabled in ultraGame's settings.json, read once at the first call (after the
	// home is found) and never again, so one value holds for the whole run. A file that is missing or does not read is off
	[[ nodiscard ]] bool isDevelopmentOn ();

	// Developer mode's diagnostics in this game: development/diagnosticsEnabled of the add-on's settings in the home, the user's file before the defaults
	[[ nodiscard ]] bool isDiagnosticsOn ();

	// The ultraGame checkout the environment variable ULTRAGAME_SOURCE names, with Developer mode on; empty otherwise: it holds Data\curation and build.sh,
	// else the variable is ignored and the reason logged (once, so the first call is made with the log open). With one, the theme is
	// read from the checkout
	inline constexpr wchar_t	sourceVariable[] = L"ULTRAGAME_SOURCE";
	[[ nodiscard ]] const std::filesystem::path& sourceFolder ();

	// The folders every game shares, worked out here alone (after findHome). The payload folder holds what games load (reshade\, addons\, ultragame\,
	// present\, shaders\, textures\): runtime\payload in %APPDATA%\ultraGame. NVIDIA's DLLs: a variable's folder, else runtime\nvidia there.
	// The variable is for a test, as ULTRAGAME_INDEX. DXVK's DLLs (x32\, x64\): runtime\dxvk there
	inline constexpr wchar_t	nvidiaVariable[] = L"ULTRAGAME_NVIDIA";
	[[ nodiscard ]] const std::filesystem::path& payloadFolder ();
	[[ nodiscard ]] const std::filesystem::path& nvidiaFolder ();
	[[ nodiscard ]] std::filesystem::path dxvkFolder ();

	// The test application's other payload folder; called before payloadFolder is first used
	void setPayloadFolder ( const std::filesystem::path& folder );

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

	// The game's shown title from its game.json (UTF-8), empty when it has none
	[[ nodiscard ]] const std::string& gameTitle ();

	// Once the log is open: where the home and its files are
	void logHome ();
}
