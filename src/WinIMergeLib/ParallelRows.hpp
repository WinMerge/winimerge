/////////////////////////////////////////////////////////////////////////////
//    License (GPLv2+):
//    This program is free software; you can redistribute it and/or modify
//    it under the terms of the GNU General Public License as published by
//    the Free Software Foundation; either version 2 of the License, or
//    (at your option) any later version.
//
//    This program is distributed in the hope that it will be useful, but
//    WITHOUT ANY WARRANTY; without even the implied warranty of
//    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
//    General Public License for more details.
//
//    You should have received a copy of the GNU General Public License
//    along with this program; if not, write to the Free Software
//    Foundation, Inc., 675 Mass Ave, Cambridge, MA 02139, USA.
/////////////////////////////////////////////////////////////////////////////

#pragma once

#include <algorithm>
#include <thread>
#include <vector>
#ifdef _MSC_VER
#include <execution>
#endif

/**
 * @brief Calls func(begin, end) for bands of rows that together cover
 * [0, rows), on several threads when the rows hold enough pixels to be worth
 * it.  A row may only write what no other row reads or writes.
 * @param pixels The number of pixels that func goes through for all rows.
 */
template <class Func>
void ForEachRowBand(unsigned rows, unsigned long long pixels, const Func& func)
{
#ifdef _MSC_VER
	const unsigned long long MIN_PIXELS_PER_BAND = 128 * 1024;
	// A few bands per thread, since threads do not all get on equally fast.
	const unsigned long long bandCount = (std::min)({
		static_cast<unsigned long long>(rows),
		pixels / MIN_PIXELS_PER_BAND,
		(std::max)(std::thread::hardware_concurrency(), 1u) * 4ULL });
	if (bandCount > 1)
	{
		struct Band { unsigned begin, end; };
		std::vector<Band> bands;
		for (unsigned long long i = 0; i < bandCount; ++i)
			bands.push_back({ static_cast<unsigned>(rows * i / bandCount), static_cast<unsigned>(rows * (i + 1) / bandCount) });
		std::for_each(std::execution::par, bands.begin(), bands.end(),
			[&](const Band& band) { func(band.begin, band.end); });
		return;
	}
#endif
	func(0u, rows);
}
