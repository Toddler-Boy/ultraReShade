/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <filesystem>

#include <Windows.h>

#include "ultra_addon_event.hpp"

extern std::filesystem::path get_module_path ( HMODULE module );

//-----------------------------------------------------------------------------

// Reloading add-ons while the game runs, always: add-ons load from a copy in the copies folder, so a publish can replace their file
// in the payload folder. When the file changes, the old add-on sees every live object destroyed, unloads, the new copy loads and
// sees them all created again. The add-ons loaded after it reload with it (they may use it): out before it, in after it
namespace reshade::ultra
{
	// Starts tracking live objects and clears the copies of processes that ended; false, nothing reloads, when the payload folder
	// has no addons folder (logged)
	[[ nodiscard ]] bool startAddonReload ();
	void stopAddonReload ();

	// The file the loaded add-on's code comes from: the payload folder's file it was copied from, else the module's own.
	// The presenting thread (the add-on list is its)
	[[ nodiscard ]] std::filesystem::path addonSourceOf ( HMODULE module );

	// Where the add-on in file loads from: a fresh copy of this process's in the copies folder; empty when the copy can't be
	// made (logged): file is never loaded in place
	[[ nodiscard ]] std::filesystem::path addonLoadPath ( const std::filesystem::path& file );

	// An add-on that loaded from addonLoadPath ( file ) and registered: watched from now on
	void watchAddon ( HMODULE module, const std::filesystem::path& file );

	// Once per presented frame, outside any add-on event: reloads the add-ons whose file changed (or all, when asked), then
	// runs the exclusive calls. Nothing while the payload folder holds the file "publishing" (written first and removed last by
	// a publish, so add-ons and what they load change as one set)
	void pollAddonReload ();

	// Reloads every watched add-on at the next present, changed or not (the test application's repeated reloads)
	void requestAddonReload ();

	// From any thread: the add-on owner reloads at the next present, changed or not; false where no add-on loads
	[[ nodiscard ]] bool requestAddonReload ( HMODULE owner );

	// From any thread: callback runs once at the next present at which no add-on's changed file waits to reload, after the
	// reloads, on the presenting thread, while no add-on event runs and the GPU is idle. owner is a registered add-on's
	// module or ReShade's own; its calls are dropped when it unregisters or refuses a reload
	[[ nodiscard ]] bool runExclusive ( HMODULE owner, void ( *callback ) ( void* context ), void* context );
	void forgetExclusiveCalls ( HMODULE owner );
}
