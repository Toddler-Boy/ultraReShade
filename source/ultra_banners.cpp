/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cwctype>
#include <filesystem>
#include <mutex>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

#include <Windows.h>

#include <reshade.hpp>
#include <reshade_ultra_json.hpp>

#include "dll_log.hpp"
#include "ultra_home.hpp"
#include "ultra_json.hpp"
#include "ultra_ui_image.hpp"
#include "ultra_ui_texture.hpp"

extern std::filesystem::path g_target_executable_path;

//-----------------------------------------------------------------------------

// The banners ultraGame made for the games, in the cartridge label's shape, for the effects that print them: this game's bound to the
// semantic ULTRAGAME_COVER, with UltraGame_CoverReady and UltraGame_CoverCrop set in ultraCRT.fx, and those of the games played last
// before it (the desk's cartridges) to ULTRAGAME_DESK1..3, with UltraGame_DeskReady. Read once, on a thread of their own, only when
// ultraCRT.fx is loaded
namespace
{
	namespace api = reshade::api;
	namespace json = reshade::json;
	namespace log = reshade::log;

	constexpr const char*	effectFile = "ultraCRT.fx";

	// The game's own label first, then the desk's cartridges
	constexpr size_t		deskCartridges = 3;
	constexpr size_t		slots = 1 + deskCartridges;
	constexpr std::array<const char*, slots>	semantics { "ULTRAGAME_COVER", "ULTRAGAME_DESK1", "ULTRAGAME_DESK2", "ULTRAGAME_DESK3" };

	// The part of the picture shown, u0, v0, width, height: the whole image, which has the label's shape
	constexpr std::array<float, 4>	crop { 0.0f, 0.0f, 1.0f, 1.0f };

	constexpr DWORD			joinTimeout = 10'000;

	enum class Load { idle, running, done };

	struct Picture
	{
		std::vector<uint32_t>	pixels;		// R in the lowest byte; empty when there is none
		int						width = 0;
		int						height = 0;
	};

	struct Effect
	{
		api::effect_uniform_variable			ready {};
		api::effect_uniform_variable			cropVariable {};
		api::effect_uniform_variable			deskReady {};
		std::array<api::resource_view, slots>	bound {};
	};

	std::atomic<Load>			load { Load::idle };
	HANDLE						loader = nullptr;
	std::array<Picture, slots>	pictures;		// written by the loader before load is done

	std::mutex													lock;
	std::unordered_map<api::effect_runtime*, Effect>			effects;
	std::unordered_map<api::device*, std::array<::ultra::ui::Texture, slots>>	textures;
	bool														failed[ slots ] {};

	[[ nodiscard ]] std::wstring textAt ( const json::value* object, const char* key )
	{
		const char*	text = nullptr;
		size_t		length = 0;

		if ( ! ReShadeJsonGetString ( ReShadeJsonFind ( object, key ), &text, &length ) )
			return {};

		return std::filesystem::u8path ( std::string ( text, length ) ).wstring ();
	}

	// Lower case with backslashes, as ultraGame keys its folders
	[[ nodiscard ]] std::wstring normal ( std::wstring path )
	{
		std::ranges::transform ( path, path.begin (), [] ( const wchar_t c ) { return c == L'/' ? L'\\' : wchar_t ( std::towlower ( c ) ); } );
		return path;
	}

	[[ nodiscard ]] bool exists ( const std::wstring& path )
	{
		return ! path.empty () && GetFileAttributesW ( path.c_str () ) != INVALID_FILE_ATTRIBUTES;
	}

	// The desk's cartridges: the listed games played last, newest first, then others of the list at random, each with a label banner on
	// disk and never this game
	[[ nodiscard ]] std::vector<std::wstring> deskBanners ( const json::value* root, const std::wstring& ownDir )
	{
		const auto* const	games = ReShadeJsonFind ( root, "games" );
		const auto* const	list = ReShadeJsonFind ( root, "list" );

		const auto	bannerOf = [ games ] ( const std::wstring& dir )
		{
			for ( size_t i = 0, count = ReShadeJsonGetSize ( games ); i < count; ++i )
				if ( const auto* const game = ReShadeJsonAt ( games, i, nullptr ); normal ( textAt ( game, "dir" ) ) == dir )
					return textAt ( game, "bannerLabel" );

			return std::wstring ();
		};

		struct Listed
		{
			std::wstring	banner;
			double			lastPlayed = 0.0;
		};

		std::vector<Listed>	listed;

		for ( size_t i = 0, count = ReShadeJsonGetSize ( list ); i < count; ++i )
		{
			const auto* const	item = ReShadeJsonAt ( list, i, nullptr );
			const auto			dir = normal ( textAt ( item, "dir" ) );

			if ( dir == ownDir )
				continue;

			if ( auto banner = bannerOf ( dir ); exists ( banner ) )
			{
				auto	lastPlayed = 0.0;
				(void) ReShadeJsonGetNumber ( ReShadeJsonFind ( item, "lastPlayed" ), &lastPlayed );
				listed.push_back ( { std::move ( banner ), lastPlayed } );
			}
		}

		std::ranges::shuffle ( listed, std::mt19937 ( uint32_t ( std::chrono::steady_clock::now ().time_since_epoch ().count () ) ) );
		std::ranges::stable_sort ( listed, [] ( const Listed& a, const Listed& b ) { return a.lastPlayed > b.lastPlayed; } );

		std::vector<std::wstring>	banners;

		for ( auto& l : listed )
			if ( banners.size () < deskCartridges )
				banners.push_back ( std::move ( l.banner ) );

		return banners;
	}

	// One picture as stored; none when it can't be read
	[[ nodiscard ]] Picture decode ( const std::wstring& file, const char* what )
	{
		const auto	path = std::filesystem::path ( file ).u8string ();
		Picture		p;

		if ( ! exists ( file ) )
			log::message ( log::level::error, "Banners: the %s '%s' is missing.", what, path.c_str () );
		else if ( ! ::ultra::ui::decodeImage ( file, p.pixels, p.width, p.height ) || p.width <= 0 || p.height <= 0 )
			log::message ( log::level::error, "Banners: the %s '%s' could not be decoded.", what, path.c_str () );
		else
		{
			log::message ( log::level::info, "Banners: the %s '%s', %dx%d.", what, path.c_str (), p.width, p.height );
			return p;
		}

		return {};
	}

	// The loader's thread: ultraGame's entry for the exe this process runs from, its banner, then the desk's
	DWORD WINAPI read ( void* )
	{
		const auto		cache = reshade::ultra::scanCachePath ();
		json::error		error;
		const auto		root = reshade::ultra::readJsonFile ( cache, error );

		if ( root == nullptr )
		{
			log::message ( log::level::error, "Banners: ultraGame's list of games '%s' can't be used: %s", cache.u8string ().c_str (), error.message );
			load = Load::done;
			return 0;
		}

		const auto			exe = normal ( g_target_executable_path.native () );
		const auto* const	games = ReShadeJsonFind ( root.get (), "games" );
		std::wstring		ownDir;
		std::wstring		ownBanner;

		for ( size_t i = 0, count = ReShadeJsonGetSize ( games ); i < count; ++i )
		{
			const auto* const	game = ReShadeJsonAt ( games, i, nullptr );
			const auto			dir = normal ( textAt ( game, "dir" ) );
			const auto			name = textAt ( game, "exe" );

			if ( ! name.empty () && normal ( dir + L"\\" + name ) == exe )
			{
				ownDir = dir;
				ownBanner = textAt ( game, "bannerLabel" );
				break;
			}
		}

		if ( ownBanner.empty () )
			log::message ( log::level::info, "Banners: ultraGame has no banner for this game." );
		else
			pictures[ 0 ] = decode ( ownBanner, "banner" );

		const auto	desk = deskBanners ( root.get (), ownDir );
		log::message ( log::level::info, "Banners: %zu for the desk.", desk.size () );

		for ( size_t i = 0; i < desk.size () && i + 1 < slots; ++i )
			pictures[ 1 + i ] = decode ( desk[ i ], "desk banner" );

		load = Load::done;
		return 0;
	}

	[[ nodiscard ]] bool rebind ( api::effect_runtime* runtime, const char* semantic, const api::resource_view view, api::resource_view& bound )
	{
		if ( view == bound )
			return false;

		runtime->update_texture_bindings ( semantic, view, view );
		bound = view;
		return true;
	}

	void feed ( api::effect_runtime* runtime, const Effect& effect )
	{
		std::array<float, deskCartridges>	desk {};

		for ( size_t i = 0; i < desk.size (); ++i )
			desk[ i ] = effect.bound[ 1 + i ].handle != 0 ? 1.0f : 0.0f;

		runtime->set_uniform_value_bool ( effect.ready, effect.bound[ 0 ].handle != 0 );
		runtime->set_uniform_value_float ( effect.cropVariable, crop.data (), crop.size () );
		runtime->set_uniform_value_float ( effect.deskReady, desk.data (), desk.size () );
	}

	// An effect runtime whose ultraCRT.fx has the banners' uniforms is one that wants them; a reload resets its uniforms and bindings
	void onReloadedEffects ( api::effect_runtime* runtime )
	{
		const auto	ready = runtime->find_uniform_variable ( effectFile, "UltraGame_CoverReady" );
		const auto	cropVariable = runtime->find_uniform_variable ( effectFile, "UltraGame_CoverCrop" );
		const auto	deskReady = runtime->find_uniform_variable ( effectFile, "UltraGame_DeskReady" );

		const std::scoped_lock	guard ( lock );

		if ( ready.handle == 0 || cropVariable.handle == 0 )
		{
			effects.erase ( runtime );
			return;
		}

		const auto&	effect = effects.insert_or_assign ( runtime, Effect { ready, cropVariable, deskReady, {} } ).first->second;
		feed ( runtime, effect );

		if ( auto idle = Load::idle; load.compare_exchange_strong ( idle, Load::running ) )
		{
			loader = CreateThread ( nullptr, 0, &read, nullptr, 0, nullptr );

			if ( loader == nullptr )
			{
				log::message ( log::level::error, "Banners: their loader thread could not be started (error code %lu).", GetLastError () );
				load = Load::done;
			}
		}
	}

	// The first frame the banners are read: made on the effects' device and bound, from then on shown
	void onBeginEffects ( api::effect_runtime* runtime, api::command_list*, api::resource_view, api::resource_view )
	{
		if ( load != Load::done )
			return;

		const std::scoped_lock	guard ( lock );

		const auto	it = effects.find ( runtime );
		if ( it == effects.end () )
			return;

		auto* const	device = runtime->get_device ();
		auto&		made = textures[ device ];
		auto		isChanged = false;

		for ( size_t i = 0; i < slots; ++i )
		{
			const auto&	p = pictures[ i ];

			if ( p.pixels.empty () || failed[ i ] )
				continue;

			if ( ! made[ i ].valid () )
			{
				made[ i ] = ::ultra::ui::createTexture ( device, p.width, p.height, p.pixels.data () );

				if ( ! made[ i ].valid () )
				{
					log::message ( log::level::error, "Banners: the texture for %s could not be made on the device.", semantics[ i ] );
					failed[ i ] = true;
					continue;
				}
			}

			isChanged |= rebind ( runtime, semantics[ i ], made[ i ].view, it->second.bound[ i ] );
		}

		if ( isChanged )
			feed ( runtime, it->second );
	}

	// ReShade keeps a texture binding over a reset of the runtime (a resize) and gives it to the recreated effects
	void onDestroyEffectRuntime ( api::effect_runtime* runtime )
	{
		const std::scoped_lock	guard ( lock );

		const auto	it = effects.find ( runtime );
		if ( it == effects.end () )
			return;

		for ( size_t i = 0; i < slots; ++i )
			(void) rebind ( runtime, semantics[ i ], {}, it->second.bound[ i ] );

		effects.erase ( it );
	}

	void onDestroyDevice ( api::device* device )
	{
		const std::scoped_lock	guard ( lock );

		const auto	it = textures.find ( device );
		if ( it == textures.end () )
			return;

		for ( auto& texture : it->second )
			::ultra::ui::destroyTextureNow ( texture );

		textures.erase ( it );
	}
}
//-----------------------------------------------------------------------------

void register_addon_banners ()
{
	reshade::register_event<reshade::addon_event::reshade_reloaded_effects> ( onReloadedEffects );
	reshade::register_event<reshade::addon_event::reshade_begin_effects> ( onBeginEffects );
	reshade::register_event<reshade::addon_event::destroy_effect_runtime> ( onDestroyEffectRuntime );
	reshade::register_event<reshade::addon_event::destroy_device> ( onDestroyDevice );
}
//-----------------------------------------------------------------------------

void unregister_addon_banners ()
{
	reshade::unregister_event<reshade::addon_event::reshade_reloaded_effects> ( onReloadedEffects );
	reshade::unregister_event<reshade::addon_event::reshade_begin_effects> ( onBeginEffects );
	reshade::unregister_event<reshade::addon_event::destroy_effect_runtime> ( onDestroyEffectRuntime );
	reshade::unregister_event<reshade::addon_event::destroy_device> ( onDestroyDevice );

	if ( loader != nullptr )
	{
		if ( WaitForSingleObject ( loader, joinTimeout ) != WAIT_OBJECT_0 )
			reshade::log::message ( reshade::log::level::error, "Banners: their loader thread did not end in %lu ms.", joinTimeout );

		CloseHandle ( std::exchange ( loader, nullptr ) );
	}

	// The effects stop reading the textures and the GPU finishes what read them, then they go
	const std::scoped_lock	guard ( lock );
	std::unordered_map<reshade::api::command_queue*, bool>	queues;

	for ( auto& [ runtime, effect ] : effects )
	{
		for ( size_t i = 0; i < slots; ++i )
			(void) rebind ( runtime, semantics[ i ], {}, effect.bound[ i ] );

		queues.try_emplace ( runtime->get_command_queue (), true );
	}

	for ( const auto& [ queue, unused ] : queues )
		queue->wait_idle ();

	for ( auto& [ device, made ] : textures )
		for ( auto& texture : made )
			::ultra::ui::destroyTextureNow ( texture );

	textures.clear ();
	effects.clear ();
}
//-----------------------------------------------------------------------------
