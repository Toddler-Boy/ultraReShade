/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <cstdint>

namespace reshade::api
{
	struct effect_runtime;
}

//-----------------------------------------------------------------------------
// The add-ons' surfaces (reshade_ultra_ui.h surfaceAdd): drawn over the game at every frame one wants it, behind the overlay

namespace ultra::ui::surface
{
	using IsWanted = uint32_t ( * ) ( void* context, void* runtime );
	using Draw = void ( * ) ( void* context, void* runtime, float width, float height );

	// Any thread; remove returns once no draw of it runs. brightness: its white on an HDR display in nits, 0 the overlay's
	void add ( const char* id, void* context, IsWanted isWanted, Draw draw );
	void remove ( const char* id );
	void setBrightness ( const char* id, float nits );

	// The presenting thread: whether any surface wants this frame, then the wanted ones drawn on a window over the whole screen
	[[ nodiscard ]] bool isAnyWanted ( reshade::api::effect_runtime* runtime );
	void drawAll ( reshade::api::effect_runtime* runtime, float width, float height );

	// The presenting thread, at the render of this frame's ImGui data: the white of the surface that drew drawList, 0 for one
	// that is none of theirs (the overlay's)
	[[ nodiscard ]] float brightnessOf ( const void* drawList );

	// On the window being drawn: ring's from and to in turns clockwise from the top
	void fillRoundRect ( float x0, float y0, float x1, float y1, float radius, uint32_t color );
	void ring ( float x, float y, float radius, float width, float from, float to, uint32_t color );
	void polyline ( const float* xy, uint32_t count, float width, uint32_t color );
}
