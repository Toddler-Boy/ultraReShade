/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include <algorithm>
#include <array>
#include <cmath>

#include "ultra_screenshot_sdr.hpp"

//-----------------------------------------------------------------------------

namespace
{
	constexpr float	paperWhiteNits = 203.0f;
	constexpr float	hlgPeakNits = 1000.0f;
	constexpr float	hlgSystemGamma = 1.2f;
	constexpr float	whitePointPercentile = 0.999f;
	constexpr float	whitePointFloor = 1.0f;
	constexpr size_t	codeCount = 65536;

	using Light = std::array<float, 3>;
	using Table = std::vector<float>;

	// ST 2084: the code value's absolute light in nits
	[[ nodiscard ]] Table makePqTable ()
	{
		constexpr float	m1 = 0.1593017578125f;
		constexpr float	m2 = 78.84375f;
		constexpr float	c1 = 0.8359375f;
		constexpr float	c2 = 18.8515625f;
		constexpr float	c3 = 18.6875f;

		Table	table ( codeCount );
		for ( size_t i = 0; i < codeCount; ++i )
		{
			const auto	p = std::pow ( float ( i ) / float ( codeCount - 1 ), 1.0f / m2 );
			table[ i ] = 10000.0f * std::pow ( std::max ( p - c1, 0.0f ) / ( c2 - c3 * p ), 1.0f / m1 );
		}
		return table;
	}

	// BT.2100 HLG: the inverse OETF, the code value's scene light from 0 to 1
	[[ nodiscard ]] Table makeHlgTable ()
	{
		constexpr float	a = 0.17883277f;
		constexpr float	b = 0.28466892f;
		constexpr float	c = 0.55991073f;

		Table	table ( codeCount );
		for ( size_t i = 0; i < codeCount; ++i )
		{
			const auto	e = float ( i ) / float ( codeCount - 1 );
			table[ i ] = e <= 0.5f ? e * e / 3.0f : ( std::exp ( ( e - c ) / a ) + b ) / 12.0f;
		}
		return table;
	}

	// One picture's decoder: a pixel's BT.709 light relative to paper white, negatives clamped
	class Decoder
	{
	public:
		explicit Decoder ( const reshade::ultra::HdrTransfer transfer )
			: isHlg ( transfer == reshade::ultra::HdrTransfer::hlg )
		{
			static const Table	pq = makePqTable ();
			static const Table	hlg = makeHlgTable ();
			table = isHlg ? hlg.data () : pq.data ();
		}

		[[ nodiscard ]] Light light ( const uint16_t* pixel ) const
		{
			auto	nits = Light { table[ pixel[ 0 ] ], table[ pixel[ 1 ] ], table[ pixel[ 2 ] ] };

			if ( isHlg )
			{
				const auto	sceneY = 0.2627f * nits[ 0 ] + 0.6780f * nits[ 1 ] + 0.0593f * nits[ 2 ];
				const auto	gain = sceneY > 0.0f ? hlgPeakNits * std::pow ( sceneY, hlgSystemGamma - 1.0f ) : 0.0f;

				for ( auto& n : nits )
					n *= gain;
			}

			const auto	scale = 1.0f / paperWhiteNits;

			return { std::max ( 1.6605f * nits[ 0 ] - 0.5876f * nits[ 1 ] - 0.0728f * nits[ 2 ], 0.0f ) * scale,
					 std::max ( -0.1246f * nits[ 0 ] + 1.1329f * nits[ 1 ] - 0.0083f * nits[ 2 ], 0.0f ) * scale,
					 std::max ( -0.0182f * nits[ 0 ] - 0.1006f * nits[ 1 ] + 1.1187f * nits[ 2 ], 0.0f ) * scale };
		}

	private:
		const float*	table = nullptr;
		bool			isHlg = false;
	};

	[[ nodiscard ]] float luminanceOf ( const Light& light )
	{
		return 0.2126f * light[ 0 ] + 0.7152f * light[ 1 ] + 0.0722f * light[ 2 ];
	}

	[[ nodiscard ]] uint8_t srgbByte ( const float linear )
	{
		const auto	clipped = std::clamp ( linear, 0.0f, 1.0f );
		const auto	encoded = clipped <= 0.0031308f ? 12.92f * clipped : 1.055f * std::pow ( clipped, 1.0f / 2.4f ) - 0.055f;

		return uint8_t ( encoded * 255.0f + 0.5f );
	}

	// The percentile of the values, interpolated between the two nearest; reorders them
	[[ nodiscard ]] float percentileOf ( std::vector<float>& values, const float percentile )
	{
		const auto	position = double ( percentile ) * double ( values.size () - 1 );
		const auto	below = size_t ( position );
		const auto	fraction = float ( position - double ( below ) );

		std::nth_element ( values.begin (), values.begin () + ptrdiff_t ( below ), values.end () );

		const auto	low = values[ below ];

		if ( fraction == 0.0f || below + 1 >= values.size () )
			return low;

		const auto	high = *std::min_element ( values.begin () + ptrdiff_t ( below ) + 1, values.end () );

		return low + fraction * ( high - low );
	}
}
//-----------------------------------------------------------------------------

std::optional<reshade::ultra::HdrGameFormats> reshade::ultra::hdrGameFormatsOf ( const std::string_view name )
{
	if ( name == "hdr" )
		return HdrGameFormats::hdr;
	if ( name == "sdr" )
		return HdrGameFormats::sdr;
	if ( name == "hdrAndSdr" )
		return HdrGameFormats::hdrAndSdr;

	return std::nullopt;
}
//-----------------------------------------------------------------------------

std::vector<uint8_t> reshade::ultra::hdrToSdr ( const uint16_t* hdr, const size_t width, const size_t height, const HdrTransfer transfer )
{
	const auto	count = width * height;

	if ( count == 0 )
		return {};

	const Decoder	decoder ( transfer );

	std::vector<float>	luminances ( count );

	for ( size_t i = 0; i < count; ++i )
		luminances[ i ] = luminanceOf ( decoder.light ( hdr + 3 * i ) );

	const auto	white = std::max ( percentileOf ( luminances, whitePointPercentile ), whitePointFloor );
	const auto	whiteSquared = white * white;

	std::vector<uint8_t>	sdr ( count * 3 );

	for ( size_t i = 0; i < count; ++i )
	{
		const auto	light = decoder.light ( hdr + 3 * i );
		const auto	y = luminanceOf ( light );
		const auto	scale = ( 1.0f + y / whiteSquared ) / ( 1.0f + y );	// Y * (1 + Y / white^2) / (1 + Y), over Y

		for ( size_t c = 0; c < 3; ++c )
			sdr[ 3 * i + c ] = srgbByte ( light[ c ] * scale );
	}

	return sdr;
}
