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

#include "image.hpp"
#include <algorithm>
#include <cmath>
#include <new>
#include <vector>

/**
 * @brief Reduces a 32-bit image the way web browsers do.
 *
 * They interpolate between the four pixels around a point, which leaves out most of the image at
 * less than half the size, so they halve it first. Chrome and the programs built on it have three
 * ways to do that, and pages that reduce images themselves add a fourth.
 */
class BrowserResize
{
public:
	enum Way
	{
		PAGE,       // an image shown on a page, or drawn on a canvas in medium or high quality
		CANVAS,     // drawn on a canvas in low quality, the default
		BITMAP,     // createImageBitmap()
		STEPS       // a page's own code: drawn on canvases of half the size each until it nearly fits
	};

	static bool Resize(const Image& src, Image& dst, unsigned width, unsigned height, Way way)
	{
		if (width == 0 || height == 0 || width > src.width() || height > src.height())
			return false;
		int halvings = 0;
		while (src.width() >> (halvings + 1) >= width && src.height() >> (halvings + 1) >= height)
			++halvings;
		Image half;
		switch (way)
		{
		case BITMAP:
			Blend(src, dst, width, height);
			return true;
		case STEPS:
			while (half.width() == 0 ? src.width() > 2 * width : half.width() > 2 * width)
			{
				const Image& from = half.width() == 0 ? src : half;
				Image next;
				Interpolate(from, next, (std::max)(from.width() / 2, 1u), (std::max)(from.height() / 2, 1u));
				half.getFipImage()->swap(*next.getFipImage());
			}
			Interpolate(half.width() == 0 ? src : half, dst, width, height);
			return true;
		default:
			if (halvings > 0)
			{
				// To a half, a quarter, an eighth, ... at once, with the size rounded up
				Image smaller;
				if (way == PAGE)
					Halve(src, smaller, halvings - 1);
				const unsigned round = (1u << halvings) - 1;
				Interpolate(smaller.width() == 0 ? src : smaller, half, (src.width() + round) >> halvings, (src.height() + round) >> halvings);
			}
			if (way == PAGE)
				Blend(halvings > 0 ? half : src, dst, width, height);
			else
				Interpolate(halvings > 0 ? half : src, dst, width, height);
			return true;
		}
	}

private:
	/**
	 * @brief Interpolates between the pixels around the center of each new one.
	 */
	static void Interpolate(const Image& src, Image& dst, unsigned width, unsigned height)
	{
		struct Place { unsigned first, second; float part; };
		const auto places = [](unsigned srcSize, unsigned dstSize)
		{
			std::vector<Place> p(dstSize);
			for (unsigned i = 0; i < dstSize; ++i)
			{
				const double pos = (std::max)((i + 0.5) * srcSize / dstSize - 0.5, 0.0);
				p[i].first = (std::min)(static_cast<unsigned>(pos), srcSize - 1);
				p[i].second = (std::min)(p[i].first + 1, srcSize - 1);
				p[i].part = static_cast<float>(pos - p[i].first);
			}
			return p;
		};
		const std::vector<Place> px = places(src.width(), width), py = places(src.height(), height);
		if (!dst.setSize(width, height))
			throw std::bad_alloc();
		for (unsigned y = 0; y < height; ++y)
		{
			const unsigned char *upper = src.scanLine(py[y].first), *lower = src.scanLine(py[y].second);
			unsigned char *d = dst.scanLine(y);
			for (unsigned x = 0; x < width; ++x)
			{
				const unsigned l = px[x].first * 4, r = px[x].second * 4;
				for (unsigned c = 0; c < 4; ++c)
				{
					const float u = upper[l + c] + (upper[r + c] - upper[l + c]) * px[x].part;
					const float v = lower[l + c] + (lower[r + c] - lower[l + c]) * px[x].part;
					*d++ = static_cast<unsigned char>(u + (v - u) * py[y].part + 0.5f);
				}
			}
		}
	}

	/**
	 * @brief Halves an image some times by averaging. Where the size is odd, three pixels are averaged
	 * 1:2:1.
	 */
	static void Halve(const Image& src, Image& dst, int times)
	{
		for (int i = 0; i < times; ++i)
		{
			const Image& from = i == 0 ? src : dst;
			const unsigned w = from.width(), h = from.height();
			const unsigned dw = (std::max)(w / 2, 1u), dh = (std::max)(h / 2, 1u);
			const auto weights = [](unsigned size) { return size == 1 ? std::vector<int>{ 4 } : size % 2 ? std::vector<int>{ 1, 2, 1 } : std::vector<int>{ 2, 2 }; };
			const std::vector<int> wx = weights(w), wy = weights(h);
			Image half;
			if (!half.setSize(dw, dh))
				throw std::bad_alloc();
			for (unsigned y = 0; y < dh; ++y)
			{
				unsigned char *d = half.scanLine(y);
				for (unsigned x = 0; x < dw; ++x)
				{
					int sum[4] = { 8, 8, 8, 8 };
					for (size_t j = 0; j < wy.size(); ++j)
					{
						const unsigned char *s = from.scanLine(y * 2 + static_cast<int>(j)) + static_cast<size_t>(x) * 8;
						for (size_t k = 0; k < wx.size(); ++k)
							for (int c = 0; c < 4; ++c)
								sum[c] += wy[j] * wx[k] * *s++;
					}
					for (int c = 0; c < 4; ++c)
						*d++ = static_cast<unsigned char>(sum[c] / 16);
				}
			}
			dst.getFipImage()->swap(*half.getFipImage());
		}
	}

	/**
	 * @brief Interpolates in the two halved images whose sizes are the closest and blends the results.
	 * The blend leans to the larger one by half a step, for sharpness.
	 */
	static void Blend(const Image& src, Image& dst, unsigned width, unsigned height)
	{
		const double shrink = std::sqrt(static_cast<double>(src.width()) / width * src.height() / height);
		const double level = (std::max)(std::log2(shrink) - 0.5, 0.0);
		const int times = static_cast<int>(level);
		const float part = static_cast<float>(level - times);
		Image larger;
		Halve(src, larger, times);
		const Image& first = times == 0 ? src : larger;
		Interpolate(first, dst, width, height);
		if (part < 0.002f)
			return;
		Image smaller, other;
		Halve(first, smaller, 1);
		Interpolate(smaller, other, width, height);
		for (unsigned y = 0; y < height; ++y)
		{
			unsigned char *d = dst.scanLine(y);
			const unsigned char *s = other.scanLine(y);
			for (unsigned i = 0; i < width * 4; ++i)
				d[i] = static_cast<unsigned char>(d[i] + (s[i] - d[i]) * part + 0.5f);
		}
	}
};
