/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <cstddef>
#include <d3d9.h>

//-----------------------------------------------------------------------------

// The device's functions below our layer (ultra_d3d9_layer.hpp), by their place in its class's table
namespace reshade::ultra::d3d9
{
	extern void**	deviceTable;		// of DXVK's class

	template <auto method, size_t place>
	struct Below;

	template <typename Class, typename Result, typename... Args, Result ( STDMETHODCALLTYPE Class::*method ) ( Args... ), size_t place>
	struct Below<method, place>
	{
		using Function = Result ( STDMETHODCALLTYPE* ) ( Class*, Args... );

		static constexpr size_t	at = place;

		static Result call ( IDirect3DDevice9* d, Args... args )
		{
			return reinterpret_cast<Function> ( deviceTable[ place ] ) ( static_cast<Class*> ( d ), args... );
		}
	};

	namespace below
	{
		using Reset = Below<&IDirect3DDevice9::Reset, 16>;
		using Present = Below<&IDirect3DDevice9::Present, 17>;
		using CreateTexture = Below<&IDirect3DDevice9::CreateTexture, 23>;
		using CreateRenderTarget = Below<&IDirect3DDevice9::CreateRenderTarget, 28>;
		using UpdateSurface = Below<&IDirect3DDevice9::UpdateSurface, 30>;
		using UpdateTexture = Below<&IDirect3DDevice9::UpdateTexture, 31>;
		using GetRenderTargetData = Below<&IDirect3DDevice9::GetRenderTargetData, 32>;
		using StretchRect = Below<&IDirect3DDevice9::StretchRect, 34>;
		using ColorFill = Below<&IDirect3DDevice9::ColorFill, 35>;
		using SetRenderTarget = Below<&IDirect3DDevice9::SetRenderTarget, 37>;
		using GetRenderTarget = Below<&IDirect3DDevice9::GetRenderTarget, 38>;
		using GetTexture = Below<&IDirect3DDevice9::GetTexture, 64>;
		using SetTexture = Below<&IDirect3DDevice9::SetTexture, 65>;
		using DrawPrimitive = Below<&IDirect3DDevice9::DrawPrimitive, 81>;
		using DrawIndexedPrimitive = Below<&IDirect3DDevice9::DrawIndexedPrimitive, 82>;
		using DrawPrimitiveUP = Below<&IDirect3DDevice9::DrawPrimitiveUP, 83>;
		using DrawIndexedPrimitiveUP = Below<&IDirect3DDevice9::DrawIndexedPrimitiveUP, 84>;
		using CreatePixelShader = Below<&IDirect3DDevice9::CreatePixelShader, 106>;
		using SetPixelShader = Below<&IDirect3DDevice9::SetPixelShader, 107>;
		using GetPixelShader = Below<&IDirect3DDevice9::GetPixelShader, 108>;
		using PresentEx = Below<&IDirect3DDevice9Ex::PresentEx, 121>;
		using CreateRenderTargetEx = Below<&IDirect3DDevice9Ex::CreateRenderTargetEx, 129>;
		using ResetEx = Below<&IDirect3DDevice9Ex::ResetEx, 132>;
	}
}
