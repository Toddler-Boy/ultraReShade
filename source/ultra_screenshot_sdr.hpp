/*
 * Copyright (C) 2026 Michael Hartmann
 * SPDX-License-Identifier: BSD-3-Clause
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

//-----------------------------------------------------------------------------

// The SDR copy of an HDR screenshot: absolute light, BT.2020 to BT.709, paper white 203 nits, extended Reinhard on the luminance
// (white point the 99.9th percentile of the picture's luminance, at least 1), sRGB, 8 bits.
namespace reshade::ultra
{
	enum class HdrTransfer { pq, hlg };

	// Which files a screenshot of an HDR game becomes, ultraGame's setting screenshots/hdrGameFormats
	enum class HdrGameFormats { hdr, sdr, hdrAndSdr };

	// The setting's value for a format ("hdr", "sdr", "hdrAndSdr"), and the format of a value (none for one that is no format's)
	[[ nodiscard ]] std::optional<HdrGameFormats> hdrGameFormatsOf ( std::string_view name );

	[[ nodiscard ]] constexpr bool wantsHdrFile ( const HdrGameFormats formats )	{	return formats != HdrGameFormats::sdr;	}
	[[ nodiscard ]] constexpr bool wantsSdrFile ( const HdrGameFormats formats )	{	return formats != HdrGameFormats::hdr;	}

	// hdr: width * height * 3 values, BT.2100 primaries, full range, as the screenshot's PNG holds them. Returns width * height * 3 bytes,
	// empty for a picture without pixels. HLG is read at a nominal peak of 1000 nits. Slow (a picture of 4K takes about a second):
	// called on a worker thread only
	[[ nodiscard ]] std::vector<uint8_t> hdrToSdr ( const uint16_t* hdr, size_t width, size_t height, HdrTransfer transfer );
}
