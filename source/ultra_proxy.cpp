/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

// Proxy64.dll / Proxy32.dll: a game's d3d9, d3d11, d3d12, dxgi, opengl32 or dinput8. It loads ultraReShade from its one fixed place and forwards
// every export to the system DLL of its own file name. Win32 only, no CRT; the exports are the sections of res/exports.def (proxy_exports.inc).

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <intrin.h>

#define PROXY_EXPORT( index ) +1
constexpr size_t	proxyCount = 0
#include "proxy_exports.inc"
;
#undef PROXY_EXPORT

// The stubs (6 bytes each) and the resolvers (5 bytes each) are two blocks in export order
constexpr size_t	stubSize = 6;
constexpr size_t	resolverSize = 5;

extern "C"
{
	extern const char	ProxyStub0[];
	extern const char	ProxyStubEnd[];
	extern const char	ProxyResolve0[ proxyCount * resolverSize ];
	extern const char	ProxyResolveEnd[];
	extern IMAGE_DOS_HEADER	__ImageBase;

	// Where each export jumps: its resolver until its first call, then the system DLL's function. Part of the image, so an export
	// works before ProxyMain has run
#define PROXY_EXPORT( index ) const_cast<char*> ( ProxyResolve0 ) + index * resolverSize,
	constinit void*	ProxySlots[ proxyCount ] = {
#include "proxy_exports.inc"
	};
#undef PROXY_EXPORT
}

#ifdef _WIN64
#define PROXY_SYMBOL( name ) #name
#define PROXY_JUMP( index ) "jmp qword ptr [rip + ProxySlots + " #index " * 8]"
#define PROXY_POP_RETURN "pop r10\n"
#else
#define PROXY_SYMBOL( name ) "_" #name
#define PROXY_JUMP( index ) "jmp dword ptr [_ProxySlots + " #index " * 4]"
#define PROXY_POP_RETURN "pop eax\n"
#endif

#define PROXY_EXPORT( index ) \
	".globl " PROXY_SYMBOL ( ProxyStub##index ) "\n" PROXY_SYMBOL ( ProxyStub##index ) ":\n\t" PROXY_JUMP ( index ) "\n"
#define PROXY_RESOLVER( index ) "\tcall " PROXY_SYMBOL ( ProxyResolveCommon ) "\n"

// A resolver calls the common code, which takes the resolver's return address off the stack (the index, and the stack as the caller left
// it), resolves with the argument registers kept (x64: rcx, rdx, r8, r9, xmm0 to xmm3; x86: ecx, edx) and jumps to the target
__asm__ (
	".intel_syntax noprefix\n"
	".text\n"
#include "proxy_exports.inc"
	".globl " PROXY_SYMBOL ( ProxyStubEnd ) "\n" PROXY_SYMBOL ( ProxyStubEnd ) ":\n"
#undef PROXY_EXPORT
#define PROXY_EXPORT( index ) PROXY_RESOLVER ( index )
	".globl " PROXY_SYMBOL ( ProxyResolve0 ) "\n" PROXY_SYMBOL ( ProxyResolve0 ) ":\n"
#include "proxy_exports.inc"
	".globl " PROXY_SYMBOL ( ProxyResolveEnd ) "\n" PROXY_SYMBOL ( ProxyResolveEnd ) ":\n"
	PROXY_SYMBOL ( ProxyResolveCommon ) ":\n"
	"\t" PROXY_POP_RETURN
#ifdef _WIN64
	"\tpush rcx\n\tpush rdx\n\tpush r8\n\tpush r9\n\tsub rsp, 0x68\n"
	"\tmovdqu xmmword ptr [rsp + 0x20], xmm0\n\tmovdqu xmmword ptr [rsp + 0x30], xmm1\n"
	"\tmovdqu xmmword ptr [rsp + 0x40], xmm2\n\tmovdqu xmmword ptr [rsp + 0x50], xmm3\n"
	"\tmov rcx, r10\n\tcall ProxyResolveTarget\n"
	"\tmovdqu xmm0, xmmword ptr [rsp + 0x20]\n\tmovdqu xmm1, xmmword ptr [rsp + 0x30]\n"
	"\tmovdqu xmm2, xmmword ptr [rsp + 0x40]\n\tmovdqu xmm3, xmmword ptr [rsp + 0x50]\n"
	"\tadd rsp, 0x68\n\tpop r9\n\tpop r8\n\tpop rdx\n\tpop rcx\n\tjmp rax\n"
#else
	"\tpush ecx\n\tpush edx\n\tpush eax\n\tcall _ProxyResolveTarget\n\tadd esp, 4\n\tpop edx\n\tpop ecx\n\tjmp eax\n"
#endif
	".att_syntax\n" );
#undef PROXY_EXPORT

namespace
{
#ifdef _WIN64
	constexpr wchar_t	reshadeFile[] = L"\\ultraGame\\runtime\\payload\\reshade\\ReShade64.dll";
#else
	constexpr wchar_t	reshadeFile[] = L"\\ultraGame\\runtime\\payload\\reshade\\ReShade32.dll";
#endif
	constexpr wchar_t	systemNames[][ 13 ] = { L"d3d9.dll", L"d3d11.dll", L"d3d12.dll", L"dxgi.dll", L"opengl32.dll", L"dinput8.dll" };

	constexpr size_t	pathMax = 520;
	wchar_t				systemPath[ pathMax ];
	bool				isSystemDllFound = false;
	HMODULE				systemModule = nullptr;

	// One line for the debugger, built without the CRT
	class Line
	{
	public:
		Line ()
		{
			append ( "ultraReShade proxy: " );
		}

		Line& append ( const char* text )
		{
			for ( ; *text != 0 && length + 1 < capacity; ++text )
				buffer[ length++ ] = *text;

			return *this;
		}

		Line& append ( const wchar_t* text )
		{
			const auto	bytes = WideCharToMultiByte ( CP_UTF8, 0, text, -1, buffer + length, static_cast<int> ( capacity - length ), nullptr, nullptr );

			if ( bytes > 0 )
				length += static_cast<size_t> ( bytes ) - 1;

			return *this;
		}

		Line& append ( unsigned number )
		{
			char	digits[ 10 ];
			auto	count = 0;

			do
				digits[ count++ ] = static_cast<char> ( '0' + number % 10 );
			while ( ( number /= 10 ) != 0 );

			while ( count > 0 && length + 1 < capacity )
				buffer[ length++ ] = digits[ --count ];

			return *this;
		}

		void say ()
		{
			append ( "\n" );
			buffer[ length ] = 0;
			OutputDebugStringA ( buffer );
		}

	private:
		static constexpr size_t	capacity = 768;
		char					buffer[ capacity ];
		size_t					length = 0;
	};

	[[ nodiscard ]] size_t textLength ( const wchar_t* text )
	{
		auto	count = size_t { 0 };

		while ( text[ count ] != 0 )
			++count;

		return count;
	}

	[[ nodiscard ]] bool isSame ( const wchar_t* first, const wchar_t* second )
	{
		return CompareStringOrdinal ( first, -1, second, -1, TRUE ) == CSTR_EQUAL;
	}

	// False (and a line) when the stub and resolver blocks are not the sizes the slots' arithmetic assumes
	[[ nodiscard ]] bool isExportCodeAsBuilt ()
	{
		const auto	stubs = reinterpret_cast<uintptr_t> ( ProxyStubEnd ) - reinterpret_cast<uintptr_t> ( ProxyStub0 );
		const auto	resolvers = reinterpret_cast<uintptr_t> ( ProxyResolveEnd ) - reinterpret_cast<uintptr_t> ( ProxyResolve0 );

		if ( stubs != proxyCount * stubSize || resolvers != proxyCount * resolverSize )
		{
			Line ().append ( "the export code is not the size it was made for: refused." ).say ();
			return false;
		}

		return true;
	}

	// The system DLL of this DLL's file name: its path from the system folder, worked out once; false (and a line) when the name is no
	// system DLL's the proxy knows, or this is the system DLL itself
	[[ nodiscard ]] bool findSystemDll ( HMODULE self )
	{
		if ( isSystemDllFound )
			return true;

		wchar_t		selfPath[ pathMax ];
		const auto	selfLength = GetModuleFileNameW ( self, selfPath, pathMax );

		if ( selfLength == 0 || selfLength >= pathMax )
		{
			Line ().append ( "the path of this DLL can't be read (error code " ).append ( GetLastError () ).append ( "): refused." ).say ();
			return false;
		}

		const wchar_t*	fileName = selfPath;

		for ( const wchar_t* at = selfPath; *at != 0; ++at )
			if ( *at == L'\\' )
				fileName = at + 1;

		auto	isKnown = false;

		for ( const auto& name : systemNames )
			isKnown = isKnown || isSame ( fileName, name );

		if ( ! isKnown )
		{
			Line ().append ( "'" ).append ( selfPath ).append ( "' has no system DLL's name that the proxy forwards to: refused." ).say ();
			return false;
		}

		const auto	folderLength = GetSystemDirectoryW ( systemPath, pathMax );

		if ( folderLength == 0 || folderLength + 1 + textLength ( fileName ) >= pathMax )
		{
			Line ().append ( "the system folder can't be read (error code " ).append ( GetLastError () ).append ( "): refused." ).say ();
			return false;
		}

		systemPath[ folderLength ] = L'\\';

		for ( size_t i = 0; fileName[ i ] != 0; ++i )
			systemPath[ folderLength + 1 + i ] = fileName[ i ];
		systemPath[ folderLength + 1 + textLength ( fileName ) ] = 0;

		if ( isSame ( selfPath, systemPath ) )
		{
			Line ().append ( "'" ).append ( selfPath ).append ( "' is the system DLL itself: refused." ).say ();
			return false;
		}

		isSystemDllFound = true;
		return true;
	}

	// Without ultraReShade the proxy stays a plain forwarder
	void loadUltraReShade ()
	{
		wchar_t		path[ pathMax ];
		const auto	length = GetEnvironmentVariableW ( L"APPDATA", path, pathMax );

		if ( length == 0 || length + textLength ( reshadeFile ) >= pathMax )
		{
			Line ().append ( "no usable APPDATA folder, ultraReShade is not loaded." ).say ();
			return;
		}

		for ( size_t i = 0; i <= textLength ( reshadeFile ); ++i )
			path[ length + i ] = reshadeFile[ i ];

		if ( LoadLibraryW ( path ) == nullptr )
			Line ().append ( "'" ).append ( path ).append ( "' does not load (error code " ).append ( GetLastError () ).append ( "), forwarding only." ).say ();
	}

	// What GetProcAddress takes for an export of this DLL: its name from the export table, else its ordinal. The table is searched for the stub's address
	[[ nodiscard ]] const char* exportLookup ( size_t index )
	{
		const auto	base = reinterpret_cast<const BYTE*> ( &__ImageBase );
		const auto	nt = reinterpret_cast<const IMAGE_NT_HEADERS*> ( base + __ImageBase.e_lfanew );
		const auto	exports = reinterpret_cast<const IMAGE_EXPORT_DIRECTORY*> ( base + nt->OptionalHeader.DataDirectory[ IMAGE_DIRECTORY_ENTRY_EXPORT ].VirtualAddress );
		const auto	functions = reinterpret_cast<const DWORD*> ( base + exports->AddressOfFunctions );
		const auto	names = reinterpret_cast<const DWORD*> ( base + exports->AddressOfNames );
		const auto	ordinals = reinterpret_cast<const WORD*> ( base + exports->AddressOfNameOrdinals );
		const auto	stub = static_cast<DWORD> ( reinterpret_cast<uintptr_t> ( ProxyStub0 ) - reinterpret_cast<uintptr_t> ( base ) + index * stubSize );

		for ( DWORD function = 0; function < exports->NumberOfFunctions; ++function )
		{
			if ( functions[ function ] != stub )
				continue;

			for ( DWORD name = 0; name < exports->NumberOfNames; ++name )
				if ( ordinals[ name ] == function )
					return reinterpret_cast<const char*> ( base + names[ name ] );

			return MAKEINTRESOURCEA ( exports->Base + function );
		}

		return nullptr;
	}

	void WINAPI takeOneValue ( int )
	{
	}

	void WINAPI takeTwoValues ( int, int )
	{
	}

	[[ nodiscard ]] bool isSameName ( const char* first, const char* second )
	{
		for ( ; *first != 0 && *first == *second; ++first, ++second )
			;

		return *first == *second;
	}

	// Windows' compatibility layer sets d3d9.dll's switches (res/exports.def) from inside a DLL load, when no DLL can be loaded, and
	// sets them on the system DLL itself when that loads: the function that takes such a call's values and does nothing, else null
	[[ nodiscard ]] void* switchAnswer ( const char* lookup )
	{
		const auto	ordinal = reinterpret_cast<uintptr_t> ( lookup );

		if ( ordinal == 17 )
			return reinterpret_cast<void*> ( &takeTwoValues );

		if ( ordinal == 16 || ordinal == 18 || ordinal == 19 || ordinal == 22 || ordinal == 23
			 || ( ordinal > 0xFFFF && isSameName ( lookup, "Direct3D9EnableMaximizedWindowedModeShim" ) ) )
			return reinterpret_cast<void*> ( &takeOneValue );

		return nullptr;
	}
}
//-----------------------------------------------------------------------------

extern "C" BOOL WINAPI ProxyMain ( HINSTANCE module, DWORD reason, void* )
{
	if ( reason != DLL_PROCESS_ATTACH )
		return TRUE;

	if ( ! isExportCodeAsBuilt () )
		return FALSE;

	DisableThreadLibraryCalls ( module );

	if ( ! findSystemDll ( module ) )
		return FALSE;

	loadUltraReShade ();
	return TRUE;
}
//-----------------------------------------------------------------------------

// The first call of an export, from the common code with its resolver's return address: the system DLL's function for the slot, a
// switch's stand-in while the system DLL does not load, or the end of the process
extern "C" void* ProxyResolveTarget ( const char* returnAddress )
{
	const auto	index = static_cast<size_t> ( returnAddress - ProxyResolve0 ) / resolverSize - 1;
	const auto	lookup = exportLookup ( index );

	if ( systemModule == nullptr && findSystemDll ( reinterpret_cast<HMODULE> ( &__ImageBase ) ) )
		systemModule = LoadLibraryW ( systemPath );

	if ( systemModule == nullptr )
	{
		const auto	error = GetLastError ();

		if ( const auto answer = switchAnswer ( lookup ); answer != nullptr )
			return answer;

		Line ().append ( "'" ).append ( systemPath ).append ( "' does not load (error code " ).append ( error ).append ( "), the process ends." ).say ();
		__fastfail ( FAST_FAIL_FATAL_APP_EXIT );
	}

	const auto	target = lookup != nullptr ? GetProcAddress ( systemModule, lookup ) : nullptr;

	if ( target == nullptr )
	{
		Line	line;

		if ( reinterpret_cast<uintptr_t> ( lookup ) > 0xFFFF )
			line.append ( lookup );
		else
			line.append ( "ordinal " ).append ( static_cast<unsigned> ( reinterpret_cast<uintptr_t> ( lookup ) ) );

		line.append ( " is not in '" ).append ( systemPath ).append ( "', the process ends." ).say ();
		__fastfail ( FAST_FAIL_FATAL_APP_EXIT );
	}

	ProxySlots[ index ] = reinterpret_cast<void*> ( target );
	return ProxySlots[ index ];
}
//-----------------------------------------------------------------------------
