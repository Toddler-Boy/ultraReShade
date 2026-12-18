/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <mutex>
#include <string>
#include <vector>

#include <imgui.h>

#include "ultra_ui_surface.hpp"

//-----------------------------------------------------------------------------

namespace ultra::ui::surface
{
namespace
{
	struct Surface
	{
		std::string	id;
		void*		context;
		IsWanted	isWanted;
		Draw		draw;
		float		brightness = 0.0f;
	};

	// The draw lists this frame's surfaces drew into, each with its surface's white
	struct Drawn
	{
		const void*	drawList;
		float		brightness;
	};

	// Held while surfaces are asked and drawn, so a remove waits for the draw of what it removes
	std::recursive_mutex	lock;
	std::vector<Surface>	surfaces;
	std::vector<Drawn>		drawn;		// the presenting thread's

	constexpr float	turn = 6.2831853f;
}

	void add ( const char* id, void* context, IsWanted isWanted, Draw draw )
	{
		if ( id == nullptr || isWanted == nullptr || draw == nullptr )
			return;

		std::scoped_lock	held ( lock );
		std::erase_if ( surfaces, [ id ] ( const Surface& s ) { return s.id == id; } );
		surfaces.push_back ( { id, context, isWanted, draw } );
	}

	void setBrightness ( const char* id, float nits )
	{
		if ( id == nullptr )
			return;

		std::scoped_lock	held ( lock );
		for ( auto& s : surfaces )
			if ( s.id == id )
				s.brightness = std::max ( nits, 0.0f );
	}

	float brightnessOf ( const void* drawList )
	{
		const auto	it = std::ranges::find ( drawn, drawList, &Drawn::drawList );
		return it != drawn.end () ? it->brightness : 0.0f;
	}

	void remove ( const char* id )
	{
		if ( id == nullptr )
			return;

		std::scoped_lock	held ( lock );
		std::erase_if ( surfaces, [ id ] ( const Surface& s ) { return s.id == id; } );
	}

	bool isAnyWanted ( reshade::api::effect_runtime* runtime )
	{
		std::scoped_lock	held ( lock );
		return std::ranges::any_of ( surfaces, [ runtime ] ( const Surface& s ) { return s.isWanted ( s.context, runtime ) != 0; } );
	}

	// Each wanted surface on a window of its own, so its draw list takes its white
	void drawAll ( reshade::api::effect_runtime* runtime, float width, float height )
	{
		std::scoped_lock	held ( lock );
		drawn.clear ();

		constexpr ImGuiWindowFlags	flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoSavedSettings
										  | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav;
		for ( const auto& s : surfaces )
		{
			if ( s.isWanted ( s.context, runtime ) == 0 )
				continue;

			ImGui::SetNextWindowPos ( ImVec2 ( 0.0f, 0.0f ) );
			ImGui::SetNextWindowSize ( ImVec2 ( width, height ) );
			ImGui::PushStyleVar ( ImGuiStyleVar_WindowPadding, ImVec2 ( 0.0f, 0.0f ) );
			ImGui::PushStyleVar ( ImGuiStyleVar_WindowBorderSize, 0.0f );
			if ( ImGui::Begin ( ( "##surface." + s.id ).c_str (), nullptr, flags ) )
			{
				s.draw ( s.context, runtime, width, height );
				drawn.push_back ( { ImGui::GetWindowDrawList (), s.brightness } );
			}
			ImGui::End ();
			ImGui::PopStyleVar ( 2 );
		}
	}

	void fillRoundRect ( float x0, float y0, float x1, float y1, float radius, uint32_t color )
	{
		ImGui::GetWindowDrawList ()->AddRectFilled ( ImVec2 ( x0, y0 ), ImVec2 ( x1, y1 ), color, std::min ( radius, std::min ( x1 - x0, y1 - y0 ) / 2.0f ) );
	}

	void ring ( float x, float y, float radius, float width, float from, float to, uint32_t color )
	{
		const auto	start = std::clamp ( std::min ( from, to ), 0.0f, 1.0f );
		const auto	end = std::clamp ( std::max ( from, to ), 0.0f, 1.0f );
		if ( end <= start || radius <= 0.0f || width <= 0.0f )
			return;

		auto*		list = ImGui::GetWindowDrawList ();
		const auto	angle = [] ( float t ) { return t * turn - turn / 4.0f; };
		const auto	segments = std::max ( int ( std::ceil ( ( end - start ) * 64.0f ) ), 2 );

		list->PathArcTo ( ImVec2 ( x, y ), radius, angle ( start ), angle ( end ), segments );
		list->PathStroke ( color, width );

		// Round ends, except where the ring closes on itself
		if ( end - start < 1.0f )
			for ( const auto t : { start, end } )
				list->AddCircleFilled ( ImVec2 ( x + radius * std::cos ( angle ( t ) ), y + radius * std::sin ( angle ( t ) ) ), width / 2.0f, color );
	}

	void polyline ( const float* xy, uint32_t count, float width, uint32_t color )
	{
		if ( xy == nullptr || count < 2 )
			return;

		std::vector<ImVec2>	points ( count );
		for ( uint32_t i = 0; i < count; ++i )
			points[ i ] = ImVec2 ( xy[ 2 * i ], xy[ 2 * i + 1 ] );
		ImGui::GetWindowDrawList ()->AddPolyline ( points.data (), int ( count ), color, width );
	}
}
