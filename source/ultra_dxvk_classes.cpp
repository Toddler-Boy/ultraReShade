/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string_view>
#include <vector>

#include <Windows.h>
#include <psapi.h>

#include "reshade_ultra.hpp"

//-----------------------------------------------------------------------------

namespace
{
	struct Span
	{
		const uint8_t*	from = nullptr;
		const uint8_t*	to = nullptr;

		[[ nodiscard ]] bool holds ( const void* p ) const	{ return p >= from && p < to; }
	};

	struct Sections
	{
		std::vector<Span>	code;
		std::vector<Span>	data;
	};

	[[ nodiscard ]] Sections sectionsOf ( HMODULE m )
	{
		Sections	out;
		const auto*	base = reinterpret_cast<const uint8_t*> ( m );
		const auto*	nt = reinterpret_cast<const IMAGE_NT_HEADERS*> ( base + reinterpret_cast<const IMAGE_DOS_HEADER*> ( base )->e_lfanew );
		const auto*	section = IMAGE_FIRST_SECTION ( nt );
		for ( unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section )
		{
			const auto	span = Span { base + section->VirtualAddress, base + section->VirtualAddress + section->Misc.VirtualSize };
			if ( ( section->Characteristics & IMAGE_SCN_MEM_EXECUTE ) != 0 )
				out.code.push_back ( span );
			else if ( ( section->Characteristics & IMAGE_SCN_MEM_READ ) != 0 && ( section->Characteristics & IMAGE_SCN_MEM_DISCARDABLE ) == 0 )
				out.data.push_back ( span );
		}
		return out;
	}

	// GCC's layout: a class's type information is its own vtable and the name's address; a vtable is the offset to the object's top, the
	// type information's address and the functions
	[[ nodiscard ]] void** vtableIn ( const Sections& s, std::string_view name )
	{
		const auto	pointersTo = [ &s ] ( const void* wanted )
		{
			std::vector<const uintptr_t*>	out;
			for ( const auto& d : s.data )
				for ( const auto* p = reinterpret_cast<const uintptr_t*> ( d.from ); reinterpret_cast<const uint8_t*> ( p + 1 ) <= d.to; ++p )
					if ( *p == reinterpret_cast<uintptr_t> ( wanted ) && d.holds ( p - 1 ) )
						out.push_back ( p );
			return out;
		};

		for ( const auto& d : s.data )
		{
			const auto	text = std::string_view { reinterpret_cast<const char*> ( d.from ), size_t ( d.to - d.from ) };
			for ( auto at = text.find ( name ); at != text.npos; at = text.find ( name, at + 1 ) )
			{
				if ( at + name.size () >= text.size () || text[ at + name.size () ] != 0 )
					continue;
				for ( const auto* namePointer : pointersTo ( text.data () + at ) )
					for ( const auto* typePointer : pointersTo ( namePointer - 1 ) )
					{
						const auto*	functions = typePointer + 1;
						if ( typePointer[ -1 ] != 0 )
							continue;
						// Windows' apphelp.dll puts functions of its own in some places of a D3D9 device's
						if ( std::any_of ( functions, functions + 3, [ &s ] ( uintptr_t f )
							 { return std::ranges::any_of ( s.code, [ f ] ( const Span& c ) { return c.holds ( reinterpret_cast<const void*> ( f ) ); } ); } ) )
							return reinterpret_cast<void**> ( const_cast<uintptr_t*> ( functions ) );
					}
			}
		}
		return nullptr;
	}
}

void** ReShadeFindDxvkClass ( const wchar_t* dll, const char* className )
{
	const auto	search = [ className ] ( HMODULE m )	{ return vtableIn ( sectionsOf ( m ), className ); };

	if ( auto* const first = GetModuleHandleW ( dll ); first != nullptr )
		if ( auto** const found = search ( first ); found != nullptr )
			return found;

	// Windows' own DLL of the name can come first
	std::vector<HMODULE>	modules ( 1024 );
	DWORD					bytes = 0;
	if ( ! K32EnumProcessModules ( GetCurrentProcess (), modules.data (), DWORD ( modules.size () * sizeof ( HMODULE ) ), &bytes ) )
		return nullptr;
	modules.resize ( std::min ( modules.size (), size_t ( bytes ) / sizeof ( HMODULE ) ) );

	for ( auto* m : modules )
	{
		wchar_t	name[ MAX_PATH ] {};
		if ( K32GetModuleBaseNameW ( GetCurrentProcess (), m, name, DWORD ( std::size ( name ) ) ) == 0 || _wcsicmp ( name, dll ) != 0 )
			continue;
		if ( auto** const found = search ( m ); found != nullptr )
			return found;
	}
	return nullptr;
}
