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
#include "ImgConverter.hpp"
#include "Diff.hpp"
#include "ParallelRows.hpp"
#include "ArtCnn.hpp"
#include "BrowserResize.hpp"
#include "FittedFilter.hpp"
#include <string>
#include <algorithm>
#include <cstdio>
#include <cfloat>
#include <climits>
#include <cstring>
#include <cmath>
#include <vector>
#include <memory>
#include <new>
#include <chrono>
#include <cmath>
#include <cassert>
#include <cstdint>
#include <future>
#include <iterator>
#include <atomic>
#include <mutex>
#include <thread>

enum OP_TYPE
{
	OP_NONE = 0, OP_1STONLY, OP_2NDONLY, OP_3RDONLY, OP_DIFF, OP_TRIVIAL
};

template<class T> struct Point
{
	Point(): x(0), y(0) {}
	Point(T x, T y): x(x), y(y) {}
	T x, y;
};

template<class T> struct Size
{
	Size(T cx, T cy): cx(cx), cy(cy) {}
	T cx, cy;
};

template<class T> struct Rect
{
	Rect(T left, T top, T right, T bottom): left(left), top(top), right(right), bottom(bottom) {}
	T left, top, right, bottom;
};

template <class T> struct Array2D
{
	Array2D() : m_width(0), m_height(0), m_data(NULL)
	{
	}

	Array2D(size_t width, size_t height) : m_width(width), m_height(height), m_data(new T[width * height])
	{
		memset(m_data, 0, m_width * m_height * sizeof(T));
	}

	Array2D(const Array2D& other) : m_width(other.m_width), m_height(other.m_height), m_data(new T[other.m_width * other.m_height])
	{
		memcpy(m_data, other.m_data, m_width * m_height * sizeof(T));
	}

	Array2D& operator=(const Array2D& other)
	{
		if (this != &other)
		{
			delete[] m_data;
			m_width  = other.m_width;
			m_height = other.m_height;
			m_data = new T[other.m_width * other.m_height];
			memcpy(m_data, other.m_data, m_width * m_height * sizeof(T));
		}
		return *this;
	}

	~Array2D()
	{
		delete[] m_data;
	}

	void resize(size_t width, size_t height)
	{
		delete[] m_data;
		m_data = new T[width * height];
		m_width  = width;
		m_height = height;
		memset(m_data, 0, sizeof(T) * width * height);
	}

	T& operator()(int x, int y)
	{
		return m_data[y * m_width + x];
	}

	const T& operator()(int x, int y) const
	{
		return m_data[y * m_width + x];
	}

	void clear()
	{
		delete[] m_data;
		m_data = NULL;
		m_width = 0;
		m_height = 0;
	}

	size_t height() const
	{
		return m_height;
	}

	size_t width() const
	{
		return m_width;
	}

	size_t m_width, m_height;
	T* m_data;
};

struct DiffInfo
{
	DiffInfo(int op, int x, int y) : op(op), rc(x, y, x + 1, y + 1) {}
	int op;
	Rect<int> rc;
};

struct LineDiffInfo
{
	LineDiffInfo(int s1 = 0, int e1 = 0, int s2 = 0, int e2 = 0, int s3 = 0, int e3 = 0) :
		begin{ s1, s2, s3 }, end{ e1, e2, e3 },
		dbegin(0), dend{ -1, -1, -1 }, dendmax(-1), op(OP_DIFF) {}

	LineDiffInfo(const LineDiffInfo& src) :
		begin{ src.begin[0], src.begin[1], src.begin[2] },
		end{ src.end[0], src.end[1], src.end[2] }, 
		dbegin(src.dbegin),
		dend{ src.dend[0], src.dend[1], src.dend[2] }, 
		dendmax(src.dendmax), op(src.op)
	{}

	int begin[3];
	int end[3];
	int dbegin;
	int dend[3];
	int dendmax;
	int op;
};

struct DiffStat { int d1, d2, d3, detc; };

namespace
{
	int GetColorDistance2(Image::Color c1, Image::Color c2)
	{
		int rdist = Image::valueR(c1) - Image::valueR(c2);
		int gdist = Image::valueG(c1) - Image::valueG(c2);
		int bdist = Image::valueB(c1) - Image::valueB(c2);
		int adist = Image::valueA(c1) - Image::valueA(c2);
		return rdist * rdist + gdist * gdist + bdist * bdist + adist * adist;
	}

	/* diff3 algorithm. It is almost the same as GNU diff3's algorithm */
	template<typename Element, typename Comp02Func>
	std::vector<Element> Make3WayLineDiff(const std::vector<Element>& diff10, const std::vector<Element>& diff12,
		Comp02Func cmpfunc)
	{
		std::vector<Element> diff3;

		size_t diff10count = diff10.size();
		size_t diff12count = diff12.size();

		size_t diff10i = 0;
		size_t diff12i = 0;
		size_t diff3i = 0;

		bool firstDiffBlockIsDiff12;

		Element dr3, dr10, dr12, dr10first, dr10last, dr12first, dr12last;

		int linelast0 = 0;
		int linelast1 = 0;
		int linelast2 = 0;

		for (;;)
		{
			if (diff10i >= diff10count && diff12i >= diff12count)
				break;

			/*
			 * merge overlapped diff blocks
			 * diff10 is diff blocks between file1 and file0.
			 * diff12 is diff blocks between file1 and file2.
			 *
			 *                      diff12
			 *                 diff10            diff3
			 *                 |~~~|             |~~~|
			 * firstDiffBlock  |   |             |   |
			 *                 |   | |~~~|       |   |
			 *                 |___| |   |       |   |
			 *                       |   |   ->  |   |
			 *                 |~~~| |___|       |   |
			 * lastDiffBlock   |   |             |   |
			 *                 |___|             |___|
			 */

			if (diff10i >= diff10count && diff12i < diff12count)
			{
				dr12first = diff12.at(diff12i);
				dr12last = dr12first;
				firstDiffBlockIsDiff12 = true;
			}
			else if (diff10i < diff10count && diff12i >= diff12count)
			{
				dr10first = diff10.at(diff10i);
				dr10last = dr10first;
				firstDiffBlockIsDiff12 = false;
			}
			else
			{
				dr10first = diff10.at(diff10i);
				dr12first = diff12.at(diff12i);
				dr10last = dr10first;
				dr12last = dr12first;
				if (dr12first.begin[0] <= dr10first.begin[0])
					firstDiffBlockIsDiff12 = true;
				else
					firstDiffBlockIsDiff12 = false;
			}
			bool lastDiffBlockIsDiff12 = firstDiffBlockIsDiff12;

			size_t diff10itmp = diff10i;
			size_t diff12itmp = diff12i;
			for (;;)
			{
				if (diff10itmp >= diff10count || diff12itmp >= diff12count)
					break;

				dr10 = diff10.at(diff10itmp);
				dr12 = diff12.at(diff12itmp);

				if (dr10.end[0] == dr12.end[0])
				{
					diff10itmp++;
					lastDiffBlockIsDiff12 = true;

					dr10last = dr10;
					dr12last = dr12;
					break;
				}

				if (lastDiffBlockIsDiff12)
				{
					if ((std::max)(dr12.begin[0], dr12.end[0]) < dr10.begin[0])
						break;
				}
				else
				{
					if ((std::max)(dr10.begin[0], dr10.end[0]) < dr12.begin[0])
						break;
				}

				if (dr12.end[0] > dr10.end[0])
				{
					diff10itmp++;
					lastDiffBlockIsDiff12 = true;
				}
				else
				{
					diff12itmp++;
					lastDiffBlockIsDiff12 = false;
				}

				dr10last = dr10;
				dr12last = dr12;
			}

			if (lastDiffBlockIsDiff12)
				diff12itmp++;
			else
				diff10itmp++;

			if (firstDiffBlockIsDiff12)
			{
				dr3.begin[1] = dr12first.begin[0];
				dr3.begin[2] = dr12first.begin[1];
				if (diff10itmp == diff10i)
					dr3.begin[0] = dr3.begin[1] - linelast1 + linelast0;
				else
					dr3.begin[0] = dr3.begin[1] - dr10first.begin[0] + dr10first.begin[1];
			}
			else
			{
				dr3.begin[0] = dr10first.begin[1];
				dr3.begin[1] = dr10first.begin[0];
				if (diff12itmp == diff12i)
					dr3.begin[2] = dr3.begin[1] - linelast1 + linelast2;
				else
					dr3.begin[2] = dr3.begin[1] - dr12first.begin[0] + dr12first.begin[1];
			}

			if (lastDiffBlockIsDiff12)
			{
				dr3.end[1] = dr12last.end[0];
				dr3.end[2] = dr12last.end[1];
				if (diff10itmp == diff10i)
					dr3.end[0] = dr3.end[1] - linelast1 + linelast0;
				else
					dr3.end[0] = dr3.end[1] - dr10last.end[0] + dr10last.end[1];
			}
			else
			{
				dr3.end[0] = dr10last.end[1];
				dr3.end[1] = dr10last.end[0];
				if (diff12itmp == diff12i)
					dr3.end[2] = dr3.end[1] - linelast1 + linelast2;
				else
					dr3.end[2] = dr3.end[1] - dr12last.end[0] + dr12last.end[1];
			}

			linelast0 = dr3.end[0] + 1;
			linelast1 = dr3.end[1] + 1;
			linelast2 = dr3.end[2] + 1;

			if (diff10i == diff10itmp)
				dr3.op = OP_3RDONLY;
			else if (diff12i == diff12itmp)
				dr3.op = OP_1STONLY;
			else
			{
				if (!cmpfunc(dr3))
					dr3.op = OP_DIFF;
				else
					dr3.op = OP_2NDONLY;
			}

			diff3.push_back(dr3);

			diff3i++;
			diff10i = diff10itmp;
			diff12i = diff12itmp;
		}

		for (size_t i = 0; i < diff3i; i++)
		{
			Element& dr3r = diff3.at(i);
			if (i < diff3i - 1)
			{
				Element& dr3next = diff3.at(i + 1);
				for (int j = 0; j < 3; j++)
				{
					if (dr3r.end[j] >= dr3next.begin[j])
						dr3r.end[j] = dr3next.begin[j] - 1;
				}
			}
		}

		return diff3;
	}

	bool alineEquals(const unsigned char* scanline1, unsigned width1,
		const unsigned char* scanline2, unsigned width2, double colorDistanceThreshold)
	{
		if (width1 != width2)
			return false;
		if (colorDistanceThreshold > 0)
		{
			for (unsigned x = 0; x < width1; ++x)
			{
				int bdist = scanline1[x * 4 + 0] - scanline2[x * 4 + 0];
				int gdist = scanline1[x * 4 + 1] - scanline2[x * 4 + 1];
				int rdist = scanline1[x * 4 + 2] - scanline2[x * 4 + 2];
				int adist = scanline1[x * 4 + 3] - scanline2[x * 4 + 3];
				int colorDistance2 = rdist * rdist + gdist * gdist + bdist * bdist + adist * adist;
				if (colorDistance2 > colorDistanceThreshold * colorDistanceThreshold)
					return false;
			}
			return true;
		}
		else
		{
			return (memcmp(scanline1, scanline2, width1 * 4) == 0);
		}
	}

	bool alineEquals(const Image& img1, const Image& img2,
		unsigned y1, unsigned y2, double colorDistanceThreshold)
	{
		return alineEquals(img1.scanLine(y1), img1.width(), img2.scanLine(y2), img2.width(), colorDistanceThreshold);
	}
}

class DataForDiff
{
public:
	DataForDiff(const Image& img, double colorDistanceThreshold)
		: m_img(img), m_colorDistanceThreshold(colorDistanceThreshold)
	{
		reverse();
	}
	~DataForDiff()
	{
		reverse();
	}
	void reverse()
	{
		unsigned w = m_img.width();
		unsigned h = m_img.height();
		std::vector<BYTE> tmp(w * 4);
		for (unsigned i = 0; i < h / 2; ++i)
		{
			memcpy(tmp.data(), m_img.scanLine(i), w * 4);
			memcpy(const_cast<BYTE *>(m_img.scanLine(i)), m_img.scanLine(h - i - 1), w * 4);
			memcpy(const_cast<BYTE *>(m_img.scanLine(h - i - 1)), tmp.data(), w * 4);
		}
	}
	unsigned size() const { return m_img.height() * m_img.width() * 4; }
	const char* data() const { return reinterpret_cast<const char *>(m_img.scanLine(m_img.height() - 1)); }
	const char* next(const char* scanline) const
	{
		return scanline + m_img.width() * 4;
	}
	bool equals(const char* scanline1, unsigned size1,
		const char* scanline2, unsigned size2) const
	{
		return alineEquals(reinterpret_cast<const unsigned char *>(scanline1), size1 / 4, 
			reinterpret_cast<const unsigned char *>(scanline2), size2 / 4, m_colorDistanceThreshold);
	}
	unsigned long hash(const char* scanline) const
	{
		unsigned long ha = 5381;
		const char* begin = scanline;
		const char* end = begin + m_img.width() * 4;

		if (m_colorDistanceThreshold > 0.0)
		{
			int w = static_cast<int>(sqrt((m_colorDistanceThreshold * m_colorDistanceThreshold) / 3.0)) * 2;
			if (w == 0)
				w = 1;
			for (const auto* ptr = begin; ptr < end; ptr++)
			{
				ha += (ha << 5);
				ha ^= ((*ptr / w) * w) & 0xFF;
			}
		}
		else
		{
			for (const auto* ptr = begin; ptr < end; ptr++)
			{
				ha += (ha << 5);
				ha ^= *ptr & 0xFF;
			}
		}
		return ha;
	}

private:
	const Image& m_img;
	double m_colorDistanceThreshold;
};

class CImgDiffBuffer
{
	friend class TemporaryTransformation;
	typedef Array2D<int> DiffBlocks;

public:
	enum INSERTION_DELETION_DETECTION_MODE {
		INSERTION_DELETION_DETECTION_NONE = 0, INSERTION_DELETION_DETECTION_VERTICAL, INSERTION_DELETION_DETECTION_HORIZONTAL
	};
	enum OVERLAY_MODE {
		OVERLAY_NONE = 0, OVERLAY_XOR, OVERLAY_ALPHABLEND, OVERLAY_ALPHABLEND_ANIM
	};
	enum WIPE_MODE {
		WIPE_NONE = 0, WIPE_VERTICAL, WIPE_HORIZONTAL
	};
	enum DIFF_ALGORITHM {
		MYERS_DIFF, MINIMAL_DIFF, PATIENCE_DIFF, HISTOGRAM_DIFF, NONE_DIFF
	};
	enum IMAGE_SCALING_MODE {
		IMAGE_SCALING_NONE = 0, IMAGE_SCALING_UP_NEAREST_INTEGER, IMAGE_SCALING_UP_SMOOTH, IMAGE_SCALING_DOWN_MATCHED
	};
	
	enum { BLINK_INTERVAL = 800 };
	enum { OVERLAY_ANIMATION_INTERVAL = 1000 };

	CImgDiffBuffer() : 
		  m_nImages(0)
		, m_showDifferences(true)
		, m_blinkDifferences(false)
		, m_vectorImageZoomRatio(1.0f)
		, m_insertionDeletionDetectionMode(INSERTION_DELETION_DETECTION_NONE)
		, m_overlayMode(OVERLAY_NONE)
		, m_overlayAlpha(0.3)
		, m_wipeMode(WIPE_NONE)
		, m_wipePosition(0)
		, m_wipePosition_old(INT_MAX)
		, m_diffBlockSize(8)
		, m_selDiffColor(Image::Rgb(0xff, 0x40, 0x40))
		, m_selDiffDeletedColor(Image::Rgb(0xf0, 0xc0, 0xc0))
		, m_diffColor(Image::Rgb(0xff, 0xff, 0x40))
		, m_diffDeletedColor(Image::Rgb(0xc0, 0xc0, 0xc0))
		, m_diffColorAlpha(0.7)
		, m_colorDistanceThreshold(0.0)
		, m_preferWICDecoder(false)
		, m_currentDiffIndex(-1)
		, m_diffCount(0)
		, m_angle{}
		, m_horizontalFlip{}
		, m_verticalFlip{}
		, m_temporarilyTransformed(false)
		, m_diffAlgorithm(MYERS_DIFF)
		, m_blinkInterval(BLINK_INTERVAL)
		, m_overlayAnimationInterval(OVERLAY_ANIMATION_INTERVAL)
		, m_lastErrorCode(0)
		, m_followPending(true)
		, m_imageScalingMode(IMAGE_SCALING_NONE)
	{
		for (int i = 0; i < 3; ++i)
			m_currentPage[i] = 0;
		for (int i = 0; i < 3; ++i)
		{
			m_imgDiffIsTransparent[i] = false;
		}
	}

	virtual ~CImgDiffBuffer()
	{
		CloseImages();
	}

	const wchar_t *GetFileName(int pane)
	{
		if (pane < 0 || pane >= m_nImages)
			return NULL;
		return m_filename[pane].c_str();
	}

	int GetPaneCount() const
	{
		return m_nImages;
	}

	bool IsAnyPaneTransparent() const
	{
		for (int i = 0; i < m_nImages; ++i)
			if (m_imgDiffIsTransparent[i])
				return true;
		return false;
	}

	bool IsPaneTransparent(int pane) const
	{
		return (pane >= 0 && pane < m_nImages) ? m_imgDiffIsTransparent[pane] : false;
	}

	Image::Color GetPixelColor(int pane, int x, int y) const
	{
		return m_imgPreprocessed[pane].pixel(x - m_offset[pane].x, y - m_offset[pane].y);
	}

	double GetColorDistance(int pane1, int pane2, int x, int y) const
	{
		return std::sqrt(static_cast<double>(
			::GetColorDistance2(GetPixelColor(pane1, x, y), GetPixelColor(pane2, x, y)) ));
	}

	Image::Color GetDiffColor() const
	{
		return m_diffColor;
	}

	void SetDiffColor(Image::Color clrDiffColor)
	{
		if (memcmp(&m_diffColor, &clrDiffColor, sizeof(m_diffColor)) == 0)
			return;
		m_diffColor = clrDiffColor;
		RefreshImages();
	}

	Image::Color GetDiffDeletedColor() const
	{
		return m_diffDeletedColor;
	}

	void SetDiffDeletedColor(Image::Color clrDiffDeletedColor)
	{
		if (memcmp(&m_diffDeletedColor, &clrDiffDeletedColor, sizeof(m_diffDeletedColor)) == 0)
			return;
		m_diffDeletedColor = clrDiffDeletedColor;
		RefreshImages();
	}

	Image::Color GetSelDiffColor() const
	{
		return m_selDiffColor;
	}

	void SetSelDiffColor(Image::Color clrSelDiffColor)
	{
		if (memcmp(&m_selDiffColor, &clrSelDiffColor, sizeof(m_selDiffColor)) == 0)
			return;
		m_selDiffColor = clrSelDiffColor;
		RefreshImages();
	}

	Image::Color GetSelDiffDeletedColor() const
	{
		return m_selDiffDeletedColor;
	}

	void SetSelDiffDeletedColor(Image::Color clrSelDiffDeletedColor)
	{
		if (memcmp(&m_selDiffDeletedColor, &clrSelDiffDeletedColor, sizeof(m_selDiffDeletedColor)) == 0)
			return;
		m_selDiffDeletedColor = clrSelDiffDeletedColor;
		RefreshImages();
	}

	double GetDiffColorAlpha() const
	{
		return m_diffColorAlpha;
	}

	void SetDiffColorAlpha(double diffColorAlpha)
	{
		if (m_diffColorAlpha == diffColorAlpha)
			return;
		m_diffColorAlpha = diffColorAlpha;
		RefreshImages();
	}

	int  GetCurrentPage(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return -1;
		return m_currentPage[pane];
	}

	void SetCurrentPage(int pane, int page)
	{
		if (page >= 0 && page < GetPageCount(pane))
		{
			if (m_currentPage[pane] != page &&
			    (m_imgOrigMultiPage[pane].isValid() || m_imgConverter[pane].isValid()))
			{
				m_currentPage[pane] = page;
				ChangePage(pane, page);
				CompareImages();
			}
		}
	}

	void SetCurrentPageAll(int page)
	{
		bool frecompare = false;
		for (int pane = 0; pane < m_nImages; ++pane)
		{
			if (page >= 0 && page < GetPageCount(pane))
			{
				if (m_currentPage[pane] != page &&
				    (m_imgOrigMultiPage[pane].isValid() || m_imgConverter[pane].isValid()))
				{
					m_currentPage[pane] = page;
					ChangePage(pane, page);
					frecompare = true;
				}
			}
		}
		if (frecompare)
			CompareImages();
	}

	int  GetCurrentMaxPage() const
	{
		int maxpage = 0;
		for (int i = 0; i < m_nImages; ++i)
		{
			int page = GetCurrentPage(i);
			maxpage = maxpage < page ? page : maxpage;
		}
		return maxpage;
	}

	int  GetPageCount(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return -1;
		if (m_imgOrigMultiPage[pane].isValid())
			return m_imgOrigMultiPage[pane].getPageCount();
		if (m_imgConverter[pane].isValid())
			return m_imgConverter[pane].getPageCount();
		else
			return 1;
	}

	int  GetMaxPageCount() const
	{
		int maxpage = 0;
		for (int i = 0; i < m_nImages; ++i)
		{
			int page = GetPageCount(i);
			maxpage = page > maxpage ? page : maxpage;
		}
		return maxpage;
	}

	double GetColorDistanceThreshold() const
	{
		return m_colorDistanceThreshold;
	}

	void SetColorDistanceThreshold(double threshold)
	{
		if (m_colorDistanceThreshold == threshold)
			return;
		m_colorDistanceThreshold = threshold;
		CompareImages();
	}

	int  GetDiffBlockSize() const
	{
		return m_diffBlockSize;
	}
	
	void SetDiffBlockSize(int blockSize)
	{
		if (m_diffBlockSize == blockSize)
			return;
		m_diffBlockSize = blockSize;
		CompareImages();
	}

	INSERTION_DELETION_DETECTION_MODE GetInsertionDeletionDetectionMode() const
	{
		return m_insertionDeletionDetectionMode;
	}

	void SetInsertionDeletionDetectionMode(INSERTION_DELETION_DETECTION_MODE insertionDeletionDetectionMode)
	{
		if (m_insertionDeletionDetectionMode == insertionDeletionDetectionMode)
			return;
		m_insertionDeletionDetectionMode = insertionDeletionDetectionMode;
		m_followPending = true;
		CompareImages();
	}

	OVERLAY_MODE GetOverlayMode() const
	{
		return m_overlayMode;
	}

	void SetOverlayMode(OVERLAY_MODE overlayMode)
	{
		if (m_overlayMode == overlayMode)
			return;
		m_overlayMode = overlayMode;
		RefreshImages();
	}

	double GetOverlayAlpha() const
	{
		return m_overlayAlpha;
	}

	void SetOverlayAlpha(double overlayAlpha)
	{
		if (m_overlayAlpha == overlayAlpha)
			return;
		m_overlayAlpha = overlayAlpha;
		RefreshImages();
	}

	WIPE_MODE GetWipeMode() const
	{
		return m_wipeMode;
	}

	void SetWipeMode(WIPE_MODE wipeMode)
	{
		if (m_wipeMode == wipeMode)
			return;
		m_wipeMode = wipeMode;
		RefreshImages();
		UpdateDiffTransparencyCache();
	}

	int GetWipePosition() const
	{
		return m_wipePosition;
	}

	void SetWipePosition(int pos)
	{
		if (m_wipePosition == pos)
			return;
		m_wipePosition = pos;
		bool anyTransparent = IsAnyPaneTransparent();
		for (int i = 0; i < m_nImages; ++i)
		{
			if (m_imgDiffIsTransparent[i])
			{
				// Dummy operation with less performance to retrigger redrawing
				// setPixelColor leads to _bHasChanged = TRUE which will enable redrawing
				RGBQUAD color;
				m_imgDiff[i].getFipImage()->getPixelColor(0, 0, &color);
				m_imgDiff[i].getFipImage()->setPixelColor(0, 0, &color);
			}
			else if (anyTransparent)
			{
				// In mixed transparency scenarios (at least one transparent pane),
				// non-transparent images must also be marked as modified so FreeImage
				// rebuilds their internal DIB cache.
				m_imgDiff[i].getFipImage()->setModified(true);
			}
		}
		WipeEffect();
	}


	void SetWipeModePosition(WIPE_MODE wipeMode, int pos)
	{
		if (m_wipeMode == wipeMode && m_wipePosition == pos)
			return;
		m_wipeMode = wipeMode;
		m_wipePosition = pos;
		RefreshImages();
		UpdateDiffTransparencyCache();
		if (m_wipeMode != WIPE_NONE)
			WipeEffect();
	}

	bool GetShowDifferences() const
	{
		return m_showDifferences;
	}

	void SetShowDifferences(bool visible)
	{
		if (m_showDifferences == visible)
			return;
		m_showDifferences = visible;
		CompareImages();
	}

	bool GetBlinkDifferences() const
	{
		return m_blinkDifferences;
	}

	void SetBlinkDifferences(bool blink)
	{
		if (m_blinkDifferences == blink)
			return;
		m_blinkDifferences = blink;
		RefreshImages();
	}

	float GetVectorImageZoomRatio() const
	{
		return m_vectorImageZoomRatio;
	}

	void SetVectorImageZoomRatio(float zoom)
	{
		if (m_vectorImageZoomRatio == zoom)
			return;
		m_vectorImageZoomRatio = zoom;
		for (int pane = 0; pane < m_nImages; ++pane)
		{
			if (m_imgConverter[pane].isValid())
				ChangePage(pane, m_currentPage[pane]);
		}
		m_followPending = true;
		CompareImages();
	}

	float GetRotation(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return 0.f;
		return m_angle[pane];
	}

	void SetRotation(int pane, float angle)
	{
		if (pane < 0 || pane >= m_nImages)
			return;
		if (angle >= 360.f)
			angle = angle - 360.f * (static_cast<int>(angle) / 360);
		else if (angle < 0.f)
			angle = angle + 360.f * (1 + (static_cast<int>(-angle) / 360));
		if (m_angle[pane] == angle)
			return;
		m_angle[pane] = angle;
		m_followPending = true;
		CompareImages();
	}

	bool GetHorizontalFlip(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return false;
		return m_horizontalFlip[pane];
	}

	void SetHorizontalFlip(int pane, bool flip)
	{
		if (pane < 0 || pane >= m_nImages)
			return;
		if (m_horizontalFlip[pane] == flip)
			return;
		m_horizontalFlip[pane] = flip;
		m_followPending = true;
		CompareImages();
	}

	bool GetVerticalFlip(int pane ) const
	{
		if (pane < 0 || pane >= m_nImages)
			return false;
		return m_verticalFlip[pane];
	}

	void SetVerticalFlip(int pane, bool flip)
	{
		if (pane < 0 || pane >= m_nImages)
			return;
		if (m_verticalFlip[pane] == flip)
			return;
		m_verticalFlip[pane] = flip;
		m_followPending = true;
		CompareImages();
	}

	DIFF_ALGORITHM GetDiffAlgorithm() const
	{
		return m_diffAlgorithm;
	}

	void SetDiffAlgorithm(DIFF_ALGORITHM diffAlgorithm)
	{
		if (m_diffAlgorithm == diffAlgorithm)
			return;
		m_diffAlgorithm = diffAlgorithm;
		CompareImages();
	}

	bool GetPreferWICDecoder() const
	{
		return m_preferWICDecoder;
	}

	void SetPreferWICDecoder(bool preferWIC)
	{
		m_preferWICDecoder = preferWIC;
	}

	/**
	 * @brief Whether the view decides where an image lies: with IMAGE_SCALING_UP_NEAREST_INTEGER, an
	 * enlarged image that is still smaller than the largest one (a whole number is seldom the exact
	 * ratio), or a smaller image of the same shape that no whole number can enlarge.
	 */
	bool IsFollowingView(int pane) const
	{
		if (m_imageScalingMode != IMAGE_SCALING_UP_NEAREST_INTEGER || pane < 0 || pane >= m_nImages)
			return false;
		const Size<unsigned> largest = GetLargestPreprocessedSize();
		const unsigned w = m_imgPreprocessed[pane].width(), h = m_imgPreprocessed[pane].height();
		if (w == 0 || h == 0 || (w == largest.cx && h == largest.cy))
			return false;
		return IsImageScaled(pane) || IsSameShape(w, h, largest.cx, largest.cy);
	}

	bool IsFollowingView() const
	{
		for (int i = 0; i < m_nImages; ++i)
			if (IsFollowingView(i))
				return true;
		return false;
	}

	/**
	 * @brief Sets the point (in canvas pixels, normally the middle of the view) at which the images
	 * line up. An image that follows the view is placed at t * (largest size - its size), where t is
	 * the point's position across the canvas (0 at the left or top, 1 at the right or bottom), so the
	 * content under the point is the same in every pane.
	 * @return true if the images were moved (and compared again).
	 */
	bool SetFollowPoint(int x, int y)
	{
		const Size<unsigned> canvas = GetMaxWidthHeight();
		if (canvas.cx == 0 || canvas.cy == 0)
			return false;
		m_followX = (std::clamp)(static_cast<double>(x) / canvas.cx, 0.0, 1.0);
		m_followY = (std::clamp)(static_cast<double>(y) / canvas.cy, 0.0, 1.0);
		bool moved = false;
		for (int i = 0; i < m_nImages; ++i)
		{
			const Point<int> o = CalcFollowOffset(i);
			if (IsFollowingView(i) && (o.x != m_followOffset[i].x || o.y != m_followOffset[i].y))
				moved = true;
		}
		if (!moved)
			return false;
		PlaceFollowingImages();
		ComparePreprocessedImages();
		return true;
	}

	IMAGE_SCALING_MODE GetImageScalingMode() const
	{
		return m_imageScalingMode;
	}

	void SetImageScalingMode(IMAGE_SCALING_MODE mode)
	{
		if (m_imageScalingMode == mode)
			return;
		m_imageScalingMode = mode;
		m_followPending = true;
		CompareImages();
	}

	/**
	 * @brief Returns how much the image in a pane is currently scaled for comparison
	 * (preprocessed size / original size, 1.0 when the image is not scaled).
	 */
	void GetImageScale(int pane, double& scaleX, double& scaleY) const
	{
		scaleX = scaleY = 1.0;
		if (pane < 0 || pane >= m_nImages)
			return;
		scaleX = m_scaledImage[pane].scaleX;
		scaleY = m_scaledImage[pane].scaleY;
	}

	const DiffInfo *GetDiffInfo(int diffIndex) const
	{
		if (diffIndex < 0 || diffIndex >= m_diffCount)
			return NULL;
		return &m_diffInfos[diffIndex];
	}

	int  GetDiffCount() const
	{
		return m_diffCount;
	}

	int  GetConflictCount() const
	{
		int conflictCount = 0;
		for (int i = 0; i < m_diffCount; ++i)
			if (m_diffInfos[i].op == OP_DIFF)
				++conflictCount;
		return conflictCount;
	}

	int  GetCurrentDiffIndex() const
	{
		return m_currentDiffIndex;
	}

	bool FirstDiff()
	{
		int oldDiffIndex = m_currentDiffIndex;
		if (m_diffCount == 0)
			m_currentDiffIndex = -1;
		else
			m_currentDiffIndex = 0;
		if (oldDiffIndex == m_currentDiffIndex)
			return false;
		RefreshImages();
		return true;
	}

	bool LastDiff()
	{
		int oldDiffIndex = m_currentDiffIndex;
		m_currentDiffIndex = m_diffCount - 1;
		if (oldDiffIndex == m_currentDiffIndex)
			return false;
		RefreshImages();
		return true;
	}

	bool NextDiff()
	{
		int oldDiffIndex = m_currentDiffIndex;
		++m_currentDiffIndex;
		if (m_currentDiffIndex >= m_diffCount)
			m_currentDiffIndex = m_diffCount - 1;
		if (oldDiffIndex == m_currentDiffIndex)
			return false;
		RefreshImages();
		return true;
	}

	bool PrevDiff()
	{
		int oldDiffIndex = m_currentDiffIndex;
		if (m_diffCount == 0)
			m_currentDiffIndex = -1;
		else
		{
			--m_currentDiffIndex;
			if (m_currentDiffIndex < 0)
				m_currentDiffIndex = 0;
		}
		if (oldDiffIndex == m_currentDiffIndex)
			return false;
		RefreshImages();
		return true;
	}

	bool FirstConflict()
	{
		int oldDiffIndex = m_currentDiffIndex;
		for (size_t i = 0; i < m_diffInfos.size(); ++i)
			if (m_diffInfos[i].op == OP_DIFF)
				m_currentDiffIndex = static_cast<int>(i);
		if (oldDiffIndex == m_currentDiffIndex)
			return false;
		RefreshImages();
		return true;
	}

	bool LastConflict()
	{
		int oldDiffIndex = m_currentDiffIndex;
		for (int i = static_cast<int>(m_diffInfos.size() - 1); i >= 0; --i)
		{
			if (m_diffInfos[i].op == OP_DIFF)
			{
				m_currentDiffIndex = i;
				break;
			}
		}
		if (oldDiffIndex == m_currentDiffIndex)
			return false;
		RefreshImages();
		return true;
	}

	bool NextConflict()
	{
		int oldDiffIndex = m_currentDiffIndex;
		for (size_t i = m_currentDiffIndex + 1; i < m_diffInfos.size(); ++i)
		{
			if (m_diffInfos[i].op == OP_DIFF)
			{
				m_currentDiffIndex = static_cast<int>(i);
				break;
			}
		}
		if (oldDiffIndex == m_currentDiffIndex)
			return false;
		RefreshImages();
		return true;
	}

	bool PrevConflict()
	{
		int oldDiffIndex = m_currentDiffIndex;
		for (int i = m_currentDiffIndex - 1; i >= 0; --i)
		{
			if (m_diffInfos[i].op == OP_DIFF)
			{
				m_currentDiffIndex = i;
				break;
			}
		}
		if (oldDiffIndex == m_currentDiffIndex)
			return false;
		RefreshImages();
		return true;
	}

	bool SelectDiff(int diffIndex)
	{
		if (diffIndex == m_currentDiffIndex || diffIndex < -1 || diffIndex >= m_diffCount)
			return false;
		m_currentDiffIndex = diffIndex;
		RefreshImages();
		return true;
	}
	
	int  GetNextDiffIndex() const
	{
		if (m_diffCount == 0 || m_currentDiffIndex >= m_diffCount - 1)
			return -1;
		return m_currentDiffIndex + 1;
	}

	int  GetPrevDiffIndex() const
	{
		if (m_diffCount == 0 || m_currentDiffIndex <= 0)
			return -1;
		return m_currentDiffIndex - 1;
	}

	int  GetNextConflictIndex() const
	{
		for (size_t i = m_currentDiffIndex + 1; i < m_diffInfos.size(); ++i)
			if (m_diffInfos[i].op == OP_DIFF)
				return static_cast<int>(i);
		return -1;
	}

	int  GetPrevConflictIndex() const
	{
		for (int i = static_cast<int>(m_currentDiffIndex - 1); i >= 0; --i)
			if (m_diffInfos[i].op == OP_DIFF)
				return i;
		return -1;
	}

	void CompareImages()
	{
		if (m_nImages <= 1)
			return;

		PreprocessImages();
		if (m_followPending)
			PlaceFollowingImages();
		ComparePreprocessedImages();
	}

	// Preprocessing does not read the offsets, so a change of offsets alone
	// only needs this part of CompareImages().
	void ComparePreprocessedImages()
	{
		if (m_nImages <= 1)
			return;

		InitializeDiff();
		if (m_nImages == 2)
		{
			CompareImages2(0, 1, m_diff);
			m_diffCount = MarkDiffIndex(m_diff);
		}
		else if (m_nImages == 3)
		{
			CompareImages2(0, 1, m_diff01);
			CompareImages2(2, 1, m_diff21);
			CompareImages2(0, 2, m_diff02);
			Make3WayDiff(m_diff01, m_diff21, m_diff);
			m_diffCount = MarkDiffIndex3way(m_diff01, m_diff21, m_diff02, m_diff);
		}
		if (m_currentDiffIndex >= m_diffCount)
			m_currentDiffIndex = m_diffCount - 1;
		RefreshImages();
	}

	/**
	 * @brief Makes the diff images out of date, so that they are written again
	 * with the current images, overlay and differences.  FillDiffImage() does
	 * that once a part of them is needed.
	 */
	void RefreshImages()
	{
		if (m_nImages <= 1)
			return;
		InitializeDiffImages();
		for (int pane = 0; pane < m_nImages; ++pane)
			m_filledRect[pane] = Rect<int>(0, 0, 0, 0);
		// The same state of a blink or an animation for all that is filled in later
		m_filledWithMarks = m_showDifferences && !IsBlinkedOff();
		m_filledWithAlpha = GetCurrentOverlayAlpha();
		m_wipePosition_old = INT_MAX;
		if (m_wipeMode != WIPE_NONE)
		{
			FillDiffImagesForWipe();
			WipeEffect();
		}
		UpdateDiffTransparencyCache();
	}

	/**
	 * @brief Writes the pixels of a pane's diff image inside rc (in canvas
	 * pixels) if they are out of date: the image, the overlay and the marks of
	 * the differences.  The panes call this for the part they are about to
	 * draw, so a refresh costs what is visible, however large the images are.
	 */
	void FillDiffImage(int pane, const Rect<int>& rc)
	{
		if (m_nImages <= 1 || pane < 0 || pane >= m_nImages)
			return;
		Rect<int>& filled = m_filledRect[pane];
		if (rc.left >= filled.left && rc.top >= filled.top && rc.right <= filled.right && rc.bottom <= filled.bottom)
			return;

		// Whole blocks, since the differences are marked a block at a time
		const int blockSize = m_diffBlockSize;
		const int left = (std::max)(rc.left, 0) / blockSize * blockSize;
		const int top = (std::max)(rc.top, 0) / blockSize * blockSize;
		const int right = (std::min)((rc.right + blockSize - 1) / blockSize * blockSize, static_cast<int>(m_imgDiff[pane].width()));
		const int bottom = (std::min)((rc.bottom + blockSize - 1) / blockSize * blockSize, static_cast<int>(m_imgDiff[pane].height()));
		if (left >= right || top >= bottom)
			return;

		// The images blended over each pane's own
		static const std::vector<int> overlaySources2[] = { { 1 }, { 0 } };
		static const std::vector<int> overlaySources3[] = { { 1 }, { 0, 2 }, { 1 } };
		const std::vector<int>& overlaySources = (m_nImages == 2) ? overlaySources2[pane] : overlaySources3[pane];
		const BlendTable blend = MakeBlendTable(m_diffColor);
		const BlendTable blendSel = MakeBlendTable(m_selDiffColor);
		// Every step of a band before the next band, while its rows are still
		// in the cache: on a large canvas the steps themselves take less time
		// than going to memory for the pixels.
		ForEachRowBand((bottom - top + blockSize - 1) / blockSize, static_cast<unsigned long long>(right - left) * (bottom - top),
			[&](unsigned bandBegin, unsigned bandEnd)
		{
			const Rect<int> band(left, top + bandBegin * blockSize, right, (std::min)(top + static_cast<int>(bandEnd) * blockSize, bottom));
			CopyPreprocessedImageToDiffImage(pane, band);
			for (int src : overlaySources)
			{
				if (m_overlayMode == OVERLAY_ALPHABLEND || m_overlayMode == OVERLAY_ALPHABLEND_ANIM)
					AlphaBlendImages2(src, pane, m_filledWithAlpha, band);
				else if (m_overlayMode == OVERLAY_XOR)
					XorImages2(src, pane, band);
			}
			if (m_filledWithMarks)
				MarkDiff(pane, m_diff, blend, blendSel, band);
		});
		filled = Rect<int>(left, top, right, bottom);
	}

	void FillDiffImage(int pane)
	{
		FillDiffImage(pane, Rect<int>(0, 0, GetDiffImageWidth(), GetDiffImageHeight()));
	}

	// The wipe swaps pixels between the diff images, which must all be there
	// first and must not be written again behind it.
	void FillDiffImagesForWipe()
	{
		for (int pane = 0; pane < m_nImages; ++pane)
			FillDiffImage(pane);
	}

	// Whether blinking differences are in the half of their period in which they are not marked
	bool IsBlinkedOff() const
	{
		if (!m_blinkDifferences)
			return false;
		auto now = std::chrono::system_clock::now();
		auto tse = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch());
		return (tse.count() % m_blinkInterval) < m_blinkInterval / 2;
	}

	double GetCurrentOverlayAlpha() const
	{
		if (m_overlayMode != OVERLAY_ALPHABLEND_ANIM)
			return m_overlayAlpha;
		auto now = std::chrono::system_clock::now();
		auto tse = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch());
		double t = static_cast<double>(tse.count() % m_overlayAnimationInterval);
		if (t < m_overlayAnimationInterval * 2 / 10)
			return t / (m_overlayAnimationInterval * 2 / 10);
		if (t < m_overlayAnimationInterval * 5 / 10)
			return 1.0;
		if (t < m_overlayAnimationInterval * 7 / 10)
			return ((m_overlayAnimationInterval * 2 / 10) - (t - (m_overlayAnimationInterval * 5 / 10)))
			       / (m_overlayAnimationInterval * 2 / 10);
		return 0.0;
	}

	// Only a wipe reads this, and only then is all of the diff images filled in.
	void UpdateDiffTransparencyCache()
	{
		if (m_wipeMode == WIPE_NONE)
			return;
		for (int i = 0; i < m_nImages; ++i)
		{
			m_imgDiffIsTransparent[i] = m_imgDiff[i].getFipImage()->isTransparent() ? true : false;
		}
	}

	bool OpenImages(int nImages, const wchar_t * const filename[3])
	{
		CloseImages();
		m_nImages = nImages;
		for (int i = 0; i < nImages; ++i)
			m_filename[i] = filename[i];
		return LoadImages();
	}

	virtual bool CloseImages()
	{
		for (int i = 0; i < m_nImages; ++i)
		{
			m_imgConverter[i].close();
			m_imgOrigMultiPage[i].close();
			m_imgOrig[i].clear();
			m_imgOrig32[i].clear();
			m_imgPreprocessed[i].clear();
			m_offset[i].x = 0;
			m_offset[i].y = 0;
			m_followOffset[i].x = 0;
			m_followOffset[i].y = 0;
			m_scaledImage[i] = ScaledImage();
		}
		m_followPending = true;
		m_nImages = 0;
		return true;
	}

	bool SaveDiffImageAs(int pane, const wchar_t *filename)
	{
		if (pane < 0 || pane >= m_nImages)
			return false;
		int savedErrno = errno;
		errno = 0;
		FillDiffImage(pane);
		bool result = !!m_imgDiff[pane].save(filename);
		if (!result)
			m_lastErrorCode = errno != 0 ? errno : ENOTSUP;
		if (errno == 0)
			errno = savedErrno;
		return result;
	}

	int  GetImageWidth(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return -1;
		if (m_temporarilyTransformed || m_angle[pane] == 0.f || m_angle[pane] == 180.f)
			return m_imgOrig32[pane].width();
		else
			return m_imgOrig32[pane].height();
	}

	int  GetImageHeight(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return -1;
		if (m_temporarilyTransformed || m_angle[pane] == 0.f || m_angle[pane] == 180.f)
			return m_imgOrig32[pane].height();
		else
			return m_imgOrig32[pane].width();
	}

	int  GetPreprocessedImageWidth(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return -1;
		return m_imgPreprocessed[pane].width();
	}

	int  GetPreprocessedImageHeight(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return -1;
		return m_imgPreprocessed[pane].height();
	}

	int  GetDiffImageWidth() const
	{
		if (m_nImages <= 0)
			return -1;
		return m_imgDiff[0].width();
	}

	int  GetDiffImageHeight() const
	{
		if (m_nImages <= 0)
			return -1;
		return m_imgDiff[0].height();
	}

	int  GetImageBitsPerPixel(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return -1;
		return m_imgOrig[pane].depth();
	}

	int GetDiffIndexFromPoint(int x, int y) const
	{
		if (x > 0 && y > 0 && 
			x < static_cast<int>(m_imgDiff[0].width()) &&
			y < static_cast<int>(m_imgDiff[0].height()))
		{
			return m_diff(x / m_diffBlockSize, y / m_diffBlockSize) - 1;
		}
		return -1;
	}

	// The diff image, up to date only where FillDiffImage() has been called since the last refresh.
	Image *GetImage(int pane)
	{
		if (pane < 0 || pane >= m_nImages)
			return NULL;
		return &m_imgDiff[pane];
	}

	const Image *GetImage(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return NULL;
		return &m_imgDiff[pane];
	}

	const Image *GetPreprocessedImage(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return NULL;
		return &m_imgPreprocessed[pane];
	}

	const Image *GetOriginalImage(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return NULL;
		return &m_imgOrig[pane];
	}

	Image *GetDiffMapImage(unsigned w, unsigned h)
	{
		m_imgDiffMap.clear();
		m_imgDiffMap.setSize(w, h);
		if (m_nImages == 0)
			return &m_imgDiffMap;
		double diffMapBlockSizeW = static_cast<double>(m_diffBlockSize) * w / m_imgDiff[0].width();
		double diffMapBlockSizeH = static_cast<double>(m_diffBlockSize) * h / m_imgDiff[0].height();
		for (unsigned by = 0; by < m_diff.height(); ++by)
		{
			for (unsigned bx = 0; bx < m_diff.width(); ++bx)
			{
				int diffIndex = m_diff(bx, by);
				if (diffIndex != 0)
				{
					Image::Color color = (diffIndex - 1 == m_currentDiffIndex) ? m_selDiffColor : m_diffColor;
					unsigned bsy = static_cast<unsigned>(diffMapBlockSizeH + 1);
					unsigned y = static_cast<unsigned>(by * diffMapBlockSizeH);
					if (y + bsy - 1 >= h)
						bsy = h - y;
					for (unsigned i = 0; i < bsy; ++i)
					{
						unsigned y = static_cast<unsigned>(by * diffMapBlockSizeH + i);
						unsigned char *scanline = m_imgDiffMap.scanLine(y);
						unsigned bsx = static_cast<unsigned>(diffMapBlockSizeW + 1);
						unsigned x = static_cast<unsigned>(bx * diffMapBlockSizeW);
						if (x + bsx - 1 >= w)
							bsx = w - x;
						for (unsigned j = 0; j < bsx; ++j)
						{
							unsigned x = static_cast<unsigned>(bx * diffMapBlockSizeW + j);
							scanline[x * 4 + 0] = Image::valueB(color);
							scanline[x * 4 + 1] = Image::valueG(color);
							scanline[x * 4 + 2] = Image::valueR(color);
							scanline[x * 4 + 3] = 0xff;
						}
					}
				}
			}
		}
		return &m_imgDiffMap;
	}

	Point<unsigned> GetImageOffset(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return Point<unsigned>();
		return m_offset[pane];
	}

	void AddImageOffset(int pane, int dx, int dy)
	{
		if (pane < 0 || pane >= m_nImages)
			return;
		int minx = INT_MAX, miny = INT_MAX;
		Point<int> offset[3];
		for (int i = 0; i < m_nImages; ++i)
		{
			offset[i].x = m_offset[i].x;
			offset[i].y = m_offset[i].y;
			if (i == pane)
			{
				offset[i].x += dx;
				offset[i].y += dy;
			}
			if (offset[i].x < minx)
				minx = offset[i].x;
			if (offset[i].y < miny)
				miny = offset[i].y;
		}
		for (int i = 0; i < m_nImages; ++i)
		{
			m_offset[i].x = offset[i].x - minx;
			m_offset[i].y = offset[i].y - miny;
		}
		ComparePreprocessedImages();
	}

	bool ConvertToRealPos(int pane, int x, int y, int& rx, int& ry, bool clamp = true) const
	{
		bool inside = ConvertToScaledPos(pane, x, y, rx, ry, clamp);
		if (IsImageScaled(pane))
		{
			// the original pixel that the scaled pixel was resampled from
			const ScaledImage& scaled = m_scaledImage[pane];
			rx = static_cast<int>(std::floor((rx + 0.5) / scaled.scaleX));
			ry = static_cast<int>(std::floor((ry + 0.5) / scaled.scaleY));
			if (clamp)
			{
				rx = std::clamp(rx, 0, static_cast<int>(scaled.srcWidth) - 1);
				ry = std::clamp(ry, 0, static_cast<int>(scaled.srcHeight) - 1);
			}
		}
		return inside;
	}

	/**
	 * @brief Like ConvertToRealPos(), for a position on the boundary between pixels, such as
	 * an edge of a selection. In a scaled image, the result is the boundary in front of the
	 * first original pixel whose centre lies at or after the position, so that a rectangle
	 * converts to the original pixels whose centres lie inside it.
	 */
	bool ConvertToRealEdgePos(int pane, int x, int y, int& rx, int& ry, bool clamp = true) const
	{
		if (!IsImageScaled(pane))
			return ConvertToRealPos(pane, x, y, rx, ry, clamp);
		bool inside = ConvertToScaledPos(pane, x, y, rx, ry, false);
		const ScaledImage& scaled = m_scaledImage[pane];
		rx = ScaledToRealEdge(rx, scaled.scaleX);
		ry = ScaledToRealEdge(ry, scaled.scaleY);
		if (clamp)
		{
			rx = std::clamp(rx, 0, static_cast<int>(scaled.srcWidth));
			ry = std::clamp(ry, 0, static_cast<int>(scaled.srcHeight));
		}
		return inside;
	}

	bool ConvertToScaledPos(int pane, int x, int y, int& rx, int& ry, bool clamp = true) const
	{
		x -= m_offset[pane].x;
		y -= m_offset[pane].y;

		bool inside = true;
		if (m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_NONE ||
			m_lineDiffInfos.size() == 0)
		{
			if (x < 0)
			{
				rx = clamp ? 0 : x;
				inside = false;
			}
			else if (x >= static_cast<int>(m_imgPreprocessed[pane].width()))
			{
				rx = clamp ? (m_imgPreprocessed[pane].width() - 1) : x;
				inside = false;
			}
			else
				rx = x;
			if (y < 0)
			{
				ry = clamp ? 0 : y;
				inside = false;
			}
			else if (y >= static_cast<int>(m_imgPreprocessed[pane].height()))
			{
				ry = clamp ? (m_imgPreprocessed[pane].height() - 1) : y;
				inside = false;
			}
			else
				ry = y;
			return inside;
		}

		if (m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_VERTICAL)
		{
			if (x < 0)
			{
				rx = clamp ? 0 : x;
				inside = false;
			}
			else if (x >= static_cast<int>(m_imgPreprocessed[pane].width()))
			{
				rx = clamp ? (m_imgPreprocessed[pane].width() - 1) : x;
				inside = false;
			}
			else
				rx = x;
			for (auto& lineDiff: m_lineDiffInfos)
			{
				if (y <= lineDiff.dend[pane])
				{
					if (y < 0)
					{
						ry = clamp ? 0 : y;
						inside = false;
					}
					else
						ry = y - lineDiff.dbegin + lineDiff.begin[pane];
					return inside;
				}
				else if (lineDiff.dend[pane] < y && y <= lineDiff.dendmax)
				{
					ry = lineDiff.end[pane];
					inside = false;
					return inside;
				}
			}
			ry = y - m_lineDiffInfos.back().dendmax + m_lineDiffInfos.back().end[pane];
			if (ry >= GetScaledImageHeight(pane))
			{
				if (clamp)
					ry = GetScaledImageHeight(pane) - 1;
				inside = false;
			}
			return inside;
		}
		else
		{
			if (y < 0)
			{
				ry = clamp ? 0 : y;
				inside = false;
			}
			else if (y >= static_cast<int>(m_imgPreprocessed[pane].height()))
			{
				ry = clamp ? (m_imgPreprocessed[pane].height() - 1) : y;
				inside = false;
			}
			else
				ry = y;
			for (auto& lineDiff: m_lineDiffInfos)
			{
				if (x <= lineDiff.dend[pane])
				{
					if (x < 0)
					{
						rx = clamp ? 0 : x;
						inside = false;
					}
					else
						rx = x - lineDiff.dbegin + lineDiff.begin[pane];
					return inside;
				}
				else if (lineDiff.dend[pane] < x && x <= lineDiff.dendmax)
				{
					rx = lineDiff.end[pane];
					inside = false;
					return inside;
				}
			}
			rx = x - m_lineDiffInfos.back().dendmax + m_lineDiffInfos.back().end[pane];
			if (rx >= GetScaledImageWidth(pane))
			{
				if (clamp)
					rx = GetScaledImageWidth(pane) - 1;
				inside = false;
			}
			return inside;
		}
	}

	void CopySubImage(int pane, int x, int y, int x2, int y2, Image& image)
	{
		TemporaryTransformation tmp(*this);
		m_imgOrig32[pane].copySubImage(image, x, y, x2, y2);
	}

	int GetLastErrorCode() const
	{
		return m_lastErrorCode;
	}

protected:
	bool LoadImages()
	{
		int savedErrno = errno;
		errno = 0;
		bool bSucceeded = true;
		for (int i = 0; i < m_nImages; ++i)
		{
			m_imgConverter[i].close();
			m_currentPage[i] = 0;
			m_imgOrigMultiPage[i].load(m_filename[i]);
			if (m_imgOrigMultiPage[i].isValid() && m_imgOrigMultiPage[i].getPageCount() > 1)
			{
				m_imgOrig[i] = m_imgOrigMultiPage[i].getImage(0);
				m_imgOrig32[i] = m_imgOrig[i];
			}
			else
			{
				m_imgOrigMultiPage[i].close();
				bool bLoaded = false;
				const bool useWIC = m_preferWICDecoder && ImgConverter::isSupportedImage(m_filename[i].c_str());
				if (useWIC && m_imgConverter[i].load(m_filename[i].c_str()))
				{
					m_imgConverter[i].render(m_imgOrig[i], 0, m_vectorImageZoomRatio);
					bLoaded = true;
				}
				if (!bLoaded && !m_imgOrig[i].load(m_filename[i]))
				{
					if (!useWIC && ImgConverter::isSupportedImage(m_filename[i].c_str()))
					{
						if (m_imgConverter[i].load(m_filename[i].c_str()))
							m_imgConverter[i].render(m_imgOrig[i], 0, m_vectorImageZoomRatio);
					}
					if (!m_imgConverter[i].isValid() && !m_filename[i].empty())
					{
						bSucceeded = false;
						m_lastErrorCode = (errno != 0) ? errno : ENOTSUP;
					}
				}
				m_imgOrig32[i] = m_imgOrig[i];
				std::map<std::string, std::string> meta = m_imgOrig[i].getMetadata();
				m_horizontalFlip[i] = false;
				m_verticalFlip[i] = false;
				m_angle[i] = 0.f;
				std::string orientation = meta["EXIF_MAIN/Orientation"];
				if (orientation == "top, right side") // 2
					m_horizontalFlip[i] = true;
				else if (orientation == "bottom, right side") // 3
					m_angle[i] = 180.f;
				else if (orientation == "bottom, left side") // 4
					m_verticalFlip[i] = true;
				else if (orientation == "left side, top") // 5
				{
					m_angle[i] = 90.f;
					m_verticalFlip[i] = true;
				}
				else if (orientation == "right side, top") // 6
					m_angle[i] = 270.f;
				else if (orientation == "right side, bottom") // 7
				{
					m_angle[i] = 270.f;
					m_verticalFlip[i] = true;
				}
				else if (orientation == "left side, bottom") // 8
					m_angle[i] = 90.f;
			}
			m_imgOrig32[i].convertTo32Bits();
		}
		if (errno == 0)
			errno = savedErrno;
		return bSucceeded;
	}

	void ChangePage(int pane, int page)
	{
		if (m_imgOrigMultiPage[pane].isValid() || m_imgConverter[pane].isValid())
		{
			if (m_imgOrigMultiPage[pane].isValid())
				m_imgOrig[pane] = m_imgOrigMultiPage[pane].getImage(page);
			else
				m_imgConverter[pane].render(m_imgOrig[pane], page, m_vectorImageZoomRatio);
			m_imgOrig32[pane] = m_imgOrig[pane];
			m_imgOrig32[pane].convertTo32Bits();
			if (m_currentDiffIndex >= 0)
				m_currentDiffIndex = 0;
			// the filters were matched to the previous page, and the scaled images of the
			// other panes can depend on this one
			for (ScaledImage& scaled : m_scaledImage)
			{
				scaled.filter = -1;
				scaled.key = 0;
			}
			m_followPending = true;
		}
	}

	Size<unsigned> GetMaxWidthHeight()
	{
		unsigned wmax = 0;
		unsigned hmax = 0;
		for (int i = 0; i < m_nImages; ++i)
		{
			wmax = (std::max)(wmax, static_cast<unsigned>(m_imgPreprocessed[i].width())  + m_offset[i].x);
			hmax = (std::max)(hmax, static_cast<unsigned>(m_imgPreprocessed[i].height()) + m_offset[i].y);
		}
		return Size<unsigned>(wmax, hmax);
	}

	Size<unsigned> GetLargestPreprocessedSize() const
	{
		Size<unsigned> largest(0, 0);
		for (int i = 0; i < m_nImages; ++i)
		{
			largest.cx = (std::max)(largest.cx, m_imgPreprocessed[i].width());
			largest.cy = (std::max)(largest.cy, m_imgPreprocessed[i].height());
		}
		return largest;
	}

	/**
	 * @brief Whether w x h could be a smaller copy of an image of wmax x hmax: enlarged until it
	 * touches wmax x hmax, it fills it but for the rounding of the copy's size.
	 */
	static bool IsSameShape(unsigned w, unsigned h, unsigned wmax, unsigned hmax)
	{
		const double s = (std::min)(static_cast<double>(wmax) / w, static_cast<double>(hmax) / h);
		return s > 1.0 && std::abs(w * s - wmax) <= s && std::abs(h * s - hmax) <= s;
	}

	/**
	 * @brief Where the view puts pane's image, before manual offsets: see SetFollowPoint().
	 */
	Point<int> CalcFollowOffset(int pane) const
	{
		if (!IsFollowingView(pane))
			return Point<int>(0, 0);
		const Size<unsigned> largest = GetLargestPreprocessedSize();
		return Point<int>(
			static_cast<int>(std::lround((largest.cx - m_imgPreprocessed[pane].width()) * m_followX)),
			static_cast<int>(std::lround((largest.cy - m_imgPreprocessed[pane].height()) * m_followY)));
	}

	/**
	 * @brief Moves the images that follow the view to where the view puts them, under any offset the
	 * user has added with AddImageOffset(). Besides SetFollowPoint(), this is only needed when the
	 * layout changes (opening images, changing the page, rotation, flip, insertion/deletion detection
	 * or the size matching), so that edits such as CopyDiff() or Resize() do not move images.
	 */
	void PlaceFollowingImages()
	{
		m_followPending = false;
		Point<int> offset[3];
		int minx = INT_MAX, miny = INT_MAX;
		for (int i = 0; i < m_nImages; ++i)
		{
			const Point<int> followOffset = CalcFollowOffset(i);
			offset[i].x = static_cast<int>(m_offset[i].x) - m_followOffset[i].x + followOffset.x;
			offset[i].y = static_cast<int>(m_offset[i].y) - m_followOffset[i].y + followOffset.y;
			m_followOffset[i] = followOffset;
			minx = (std::min)(minx, offset[i].x);
			miny = (std::min)(miny, offset[i].y);
		}
		for (int i = 0; i < m_nImages; ++i)
		{
			m_offset[i].x = offset[i].x - minx;
			m_offset[i].y = offset[i].y - miny;
		}
	}

	void InitializeDiff()
	{
		Size<unsigned> size = GetMaxWidthHeight();
		int nBlocksX = (size.cx + m_diffBlockSize - 1) / m_diffBlockSize;
		int nBlocksY = (size.cy + m_diffBlockSize - 1) / m_diffBlockSize;

		m_diff.clear();
		m_diff.resize(nBlocksX, nBlocksY);
		if (m_nImages == 3)
		{
			m_diff01.clear();
			m_diff01.resize(nBlocksX, nBlocksY);
			m_diff21.clear();
			m_diff21.resize(nBlocksX, nBlocksY);
			m_diff02.clear();
			m_diff02.resize(nBlocksX, nBlocksY);
		}
		m_diffInfos.clear();
	}

	/**
	 * @brief Gives the diff images the size of the canvas.  They hold no
	 * particular pixels until RefreshImages() has written them.
	 *
	 * Moving an image outward changes the canvas size at every step.
	 * Image::setSize() would allocate and clear all of the pixels each time,
	 * so the diff images lie over memory that is kept between sizes, with some
	 * to spare.
	 */
	void InitializeDiffImages()
	{
		Size<unsigned> size = GetMaxWidthHeight();
		const size_t bytes = static_cast<size_t>(size.cx) * size.cy * 4;
		for (int i = 0; i < m_nImages; ++i)
		{
			fipImageEx& image = *m_imgDiff[i].getFipImage();
			if (m_imgDiff[i].width() == size.cx && m_imgDiff[i].height() == size.cy && m_imgDiff[i].depth() == 32)
			{
				image.setModified(true); // as setSize() does
				continue;
			}
			DiffImageMemory& memory = m_imgDiffMemory[i];
			if (memory.size < bytes || memory.size / 2 > bytes)
			{
				image.clear();
				memory.size = bytes + bytes / 8;
				memory.pixels.reset(new (std::nothrow) unsigned char[memory.size]);
				if (!memory.pixels)
					memory.size = 0;
			}
			FIBITMAP *dib = memory.pixels ? FreeImage_ConvertFromRawBitsEx(FALSE, memory.pixels.get(), FIT_BITMAP,
				size.cx, size.cy, size.cx * 4, 32, FI_RGBA_RED_MASK, FI_RGBA_GREEN_MASK, FI_RGBA_BLUE_MASK) : nullptr;
			if (dib)
				image = dib;
			else
				m_imgDiff[i].setSize(size.cx, size.cy);
		}
	}

	void CompareImages2(int pane1, int pane2, DiffBlocks& diff)
	{
		ForEachRowBand(static_cast<unsigned>(diff.height()),
			static_cast<unsigned long long>(diff.width()) * diff.height() * m_diffBlockSize * m_diffBlockSize,
			[&](unsigned begin, unsigned end) { CompareBlockRows(pane1, pane2, diff, begin, end); });
	}

	void CompareBlockRows(int pane1, int pane2, DiffBlocks& diff, unsigned begin, unsigned end)
	{
		unsigned x1min = m_imgPreprocessed[pane1].width()  > 0 ? m_offset[pane1].x : -1;
		unsigned y1min = m_imgPreprocessed[pane1].height() > 0 ? m_offset[pane1].y : -1;
		unsigned x2min = m_imgPreprocessed[pane2].width()  > 0 ? m_offset[pane2].x : -1;
		unsigned y2min = m_imgPreprocessed[pane2].height() > 0 ? m_offset[pane2].y : -1;
		unsigned x1max = x1min + m_imgPreprocessed[pane1].width() - 1;
		unsigned y1max = y1min + m_imgPreprocessed[pane1].height() - 1;
		unsigned x2max = x2min + m_imgPreprocessed[pane2].width() - 1;
		unsigned y2max = y2min + m_imgPreprocessed[pane2].height() - 1;

		const unsigned wmax = (std::max)(x1max + 1, x2max + 1);
		const unsigned hmax = (std::max)(y1max + 1, y2max + 1);

		for (unsigned by = begin; by < end; ++by)
		{
			unsigned bsy = (hmax - by * m_diffBlockSize) >= m_diffBlockSize ? m_diffBlockSize : (hmax - by * m_diffBlockSize); 
			for (unsigned i = 0; i < bsy; ++i)
			{
				unsigned y = by * m_diffBlockSize + i;
				if (y < y1min || y > y1max || y < y2min || y > y2max)
				{
					for (unsigned bx = 0; bx < diff.width(); ++bx)
						diff(bx, by) = -1;
				}
				else
				{
					const unsigned char *scanline1 = m_imgPreprocessed[pane1].scanLine(y - y1min);
					const unsigned char *scanline2 = m_imgPreprocessed[pane2].scanLine(y - y2min);
					if (x1min == x2min && x1max == x2max && m_colorDistanceThreshold == 0.0)
					{
						if (memcmp(scanline1, scanline2, (x2max + 1 - x1min) * 4) == 0)
							continue;
					}
					for (unsigned x = 0; x < wmax; ++x)
					{
						// A block marked as differing stays so: skip the rest
						// of it, which on images that differ throughout leaves
						// a few pixels to compare per block.
						if (diff(x / m_diffBlockSize, by) == -1)
						{
							x = (x / m_diffBlockSize + 1) * m_diffBlockSize - 1;
							continue;
						}
						if (x < x1min || x > x1max || x < x2min || x > x2max)
							diff(x / m_diffBlockSize, by) = -1;
						else
						{
							if (m_colorDistanceThreshold > 0.0)
							{
								int bdist = scanline1[(x - x1min) * 4 + 0] - scanline2[(x - x2min) * 4 + 0];
								int gdist = scanline1[(x - x1min) * 4 + 1] - scanline2[(x - x2min) * 4 + 1];
								int rdist = scanline1[(x - x1min) * 4 + 2] - scanline2[(x - x2min) * 4 + 2];
								int adist = scanline1[(x - x1min) * 4 + 3] - scanline2[(x - x2min) * 4 + 3];
								int colorDistance2 = rdist * rdist + gdist * gdist + bdist * bdist + adist * adist;
								if (colorDistance2 > m_colorDistanceThreshold * m_colorDistanceThreshold)
									diff(x / m_diffBlockSize, by) = -1;
							}
							else
							{
								if (scanline1[(x - x1min) * 4 + 0] != scanline2[(x - x2min) * 4 + 0] ||
									scanline1[(x - x1min) * 4 + 1] != scanline2[(x - x2min) * 4 + 1] ||
									scanline1[(x - x1min) * 4 + 2] != scanline2[(x - x2min) * 4 + 2] ||
									scanline1[(x - x1min) * 4 + 3] != scanline2[(x - x2min) * 4 + 3])
								{
									diff(x / m_diffBlockSize, by) = -1;
								}
							}
						}
					}
				}
			}
		}
	}
		
	/**
	 * @brief Numbers the groups of adjacent differing blocks (-1), diagonals
	 * included, from 1 in the order of their first blocks, row by row from the
	 * top left, and adds a DiffInfo with the bounding box of each.
	 *
	 * The first pass gives each block the label of a neighbor it has already
	 * passed, or a new one, and notes which labels turn out to belong to one
	 * group; the second replaces the labels with the numbers of their groups.
	 * Both go through the blocks once in memory order, whatever the shape of
	 * the groups.
	 */
	int MarkDiffIndex(DiffBlocks& diff)
	{
		const int w = static_cast<int>(diff.width());
		const int h = static_cast<int>(diff.height());
		if (w == 0 || h == 0)
			return 0;
		// parent[label] is an earlier label of the same group, or the label
		// itself for the first one of a group.
		std::vector<int> parent(1, 0);
		auto findFirst = [&parent](int label)
		{
			while (parent[label] != label)
				label = parent[label] = parent[parent[label]];
			return label;
		};
		const std::vector<int> noRow(w, 0);
		for (int by = 0; by < h; ++by)
		{
			int *row = &diff(0, by);
			const int *above = (by > 0) ? &diff(0, by - 1) : noRow.data();
			for (int bx = 0; bx < w; ++bx)
			{
				if (row[bx] == 0)
					continue;
				if (above[bx] != 0)
				{
					// adjacent to every other neighbor passed so far
					row[bx] = above[bx];
					continue;
				}
				// left and above left are adjacent to each other
				const int left = (bx > 0) ? (row[bx - 1] != 0 ? row[bx - 1] : above[bx - 1]) : 0;
				const int aboveRight = (bx + 1 < w) ? above[bx + 1] : 0;
				if (left != 0 && aboveRight != 0)
				{
					const int first = findFirst(left), second = findFirst(aboveRight);
					parent[(std::max)(first, second)] = (std::min)(first, second);
				}
				if (left == 0 && aboveRight == 0)
				{
					parent.push_back(static_cast<int>(parent.size()));
					row[bx] = parent.back();
				}
				else
					row[bx] = (left != 0) ? left : aboveRight;
			}
		}

		// The first label of a group is the one its first block got, so going
		// through the labels in order numbers the groups in order too.
		int diffCount = 0;
		std::vector<int> number(parent.size(), 0);
		for (size_t label = 1; label < parent.size(); ++label)
		{
			const int first = findFirst(static_cast<int>(label));
			number[label] = (first == static_cast<int>(label)) ? ++diffCount : number[first];
		}
		m_diffInfos.assign(diffCount, DiffInfo(OP_NONE, 0, 0));
		for (int by = 0; by < h; ++by)
		{
			int *row = &diff(0, by);
			for (int bx = 0; bx < w; ++bx)
			{
				if (row[bx] == 0)
					continue;
				row[bx] = number[row[bx]];
				DiffInfo& info = m_diffInfos[row[bx] - 1];
				if (info.op == OP_NONE)
					info = DiffInfo(OP_DIFF, bx, by);
				info.rc.left = (std::min)(info.rc.left, bx);
				info.rc.right = (std::max)(info.rc.right, bx + 1);
				info.rc.bottom = by + 1;
			}
		}
		return diffCount;
	}

	int MarkDiffIndex3way(const DiffBlocks& diff01, const DiffBlocks& diff21, const DiffBlocks& diff02, DiffBlocks& diff3)
	{
		int diffCount = MarkDiffIndex(diff3);
		std::vector<DiffStat> counter(m_diffInfos.size());
		for (unsigned by = 0; by < diff3.height(); ++by)
		{
			for (unsigned bx = 0; bx < diff3.width(); ++bx)
			{
				int diffIndex = diff3(bx, by);
				if (diffIndex == 0)
					continue;
				--diffIndex;
				if (diff21(bx, by) == 0)
					++counter[diffIndex].d1;
				else if (diff02(bx, by) == 0)
					++counter[diffIndex].d2;
				else if (diff01(bx, by) == 0)
					++counter[diffIndex].d3;
				else
					++counter[diffIndex].detc;
			}
		}
		
		for (size_t i = 0; i < m_diffInfos.size(); ++i)
		{
			int op;
			if (counter[i].d1 != 0 && counter[i].d2 == 0 && counter[i].d3 == 0 && counter[i].detc == 0)
				op = OP_1STONLY;
			else if (counter[i].d1 == 0 && counter[i].d2 != 0 && counter[i].d3 == 0 && counter[i].detc == 0)
				op = OP_2NDONLY;
			else if (counter[i].d1 == 0 && counter[i].d2 == 0 && counter[i].d3 != 0 && counter[i].detc == 0)
				op = OP_3RDONLY;
			else
				op = OP_DIFF;
			m_diffInfos[i].op = op;
		}
		return diffCount;
	}

	void Make3WayDiff(const DiffBlocks& diff01, const DiffBlocks& diff21, DiffBlocks& diff3)
	{
		diff3 = diff01;
		for (unsigned bx = 0; bx < diff3.width(); ++bx)
		{
			for (unsigned by = 0; by < diff3.height(); ++by)
			{
				if (diff21(bx, by) != 0)
					diff3(bx, by) = -1;
			}
		}
	}

	inline Image::Color GetDiffColorFromPosition(int pane, int x, int y, Image::Color diffColor, Image::Color diffDeletedColor)
	{
		x -= m_offset[pane].x;
		y -= m_offset[pane].y;

		if (m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_NONE || 
			m_lineDiffInfos.size() == 0 ||
			x < 0 || x >= static_cast<int>(m_imgPreprocessed[pane].width()) ||
			y < 0 || y >= static_cast<int>(m_imgPreprocessed[pane].height()))
			return diffColor;

		if (m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_VERTICAL)
		{
			for (auto& lineDiff: m_lineDiffInfos)
			{
				if (lineDiff.dbegin <= y && y <= lineDiff.dendmax)
					return diffDeletedColor;
			}
		}
		else
		{
			for (auto& lineDiff : m_lineDiffInfos)
			{
				if (lineDiff.dbegin <= x && x <= lineDiff.dendmax)
					return diffDeletedColor;
			}
		}
		return diffColor;
	}

	// The difference color blended over each value a channel can hold,
	// computed with the same expression a pixel at a time would use, so a
	// lookup gives the same result as the blend for a fraction of the cost.
	struct BlendTable
	{
		unsigned char b[256], g[256], r[256];
	};

	BlendTable MakeBlendTable(Image::Color color) const
	{
		BlendTable table;
		for (int v = 0; v < 256; ++v)
		{
			table.b[v] = static_cast<unsigned char>(v * (1 - m_diffColorAlpha) + Image::valueB(color) * m_diffColorAlpha);
			table.g[v] = static_cast<unsigned char>(v * (1 - m_diffColorAlpha) + Image::valueG(color) * m_diffColorAlpha);
			table.r[v] = static_cast<unsigned char>(v * (1 - m_diffColorAlpha) + Image::valueR(color) * m_diffColorAlpha);
		}
		return table;
	}

	// Marks the differences in rc, which starts at a block.
	void MarkDiff(int pane, const DiffBlocks& diff, const BlendTable& blend, const BlendTable& blendSel, const Rect<int>& rc)
	{
		const unsigned w = m_imgDiff[pane].width();
		const unsigned h = m_imgDiff[pane].height();
		const unsigned blockLeft = rc.left / m_diffBlockSize;
		const unsigned blockTop = rc.top / m_diffBlockSize;
		const unsigned blockRight = (std::min)((rc.right + m_diffBlockSize - 1) / m_diffBlockSize, static_cast<unsigned>(diff.width()));
		const unsigned blockBottom = (std::min)((rc.bottom + m_diffBlockSize - 1) / m_diffBlockSize, static_cast<unsigned>(diff.height()));
		enum { UNMARKED, MARKED, SELECTED };
		std::vector<unsigned char> blockMarks(diff.width());

		// A block row at a time, then a pixel row at a time across it: one
		// scanline lookup per row, and the pixels in memory order.
		for (unsigned by = blockTop; by < blockBottom; ++by)
		{
			bool anyMarked = false;
			for (unsigned bx = blockLeft; bx < blockRight; ++bx)
			{
				int diffIndex = diff(bx, by);
				blockMarks[bx] = UNMARKED;
				if (diffIndex != 0 && (
					(pane == 0 && m_diffInfos[diffIndex - 1].op != OP_3RDONLY) ||
					(pane == 1) ||
					(pane == 2 && m_diffInfos[diffIndex - 1].op != OP_1STONLY)
					))
				{
					blockMarks[bx] = (diffIndex - 1 == m_currentDiffIndex) ? SELECTED : MARKED;
					anyMarked = true;
				}
			}
			if (!anyMarked)
				continue;
			unsigned bsy = (h - by * m_diffBlockSize < m_diffBlockSize) ? (h - by * m_diffBlockSize) : m_diffBlockSize;
			for (unsigned i = 0; i < bsy; ++i)
			{
				unsigned y = by * m_diffBlockSize + i;
				unsigned char *scanline = m_imgDiff[pane].scanLine(y);
				for (unsigned bx = blockLeft; bx < blockRight; ++bx)
				{
					if (blockMarks[bx] == UNMARKED)
						continue;
					const bool selected = (blockMarks[bx] == SELECTED);
					Image::Color color = selected ? m_selDiffColor : m_diffColor;
					Image::Color colorDeleted = selected ? m_selDiffDeletedColor : m_diffDeletedColor;
					const BlendTable& table = selected ? blendSel : blend;
					unsigned bsx = (w - bx * m_diffBlockSize < m_diffBlockSize) ? (w - bx * m_diffBlockSize) : m_diffBlockSize;
					for (unsigned j = 0; j < bsx; ++j)
					{
						unsigned x = bx * m_diffBlockSize + j;
						if (scanline[x * 4 + 3] != 0)
						{
							scanline[x * 4 + 0] = table.b[scanline[x * 4 + 0]];
							scanline[x * 4 + 1] = table.g[scanline[x * 4 + 1]];
							scanline[x * 4 + 2] = table.r[scanline[x * 4 + 2]];
						}
						else
						{
							Image::Color dcolor = GetDiffColorFromPosition(pane, x, y, color, colorDeleted);
							scanline[x * 4 + 0] = Image::valueB(dcolor);
							scanline[x * 4 + 1] = Image::valueG(dcolor);
							scanline[x * 4 + 2] = Image::valueR(dcolor);
							scanline[x * 4 + 3] = static_cast<unsigned char>(0xff * m_diffColorAlpha);
						}
					}
				}
			}
		}
	}

	void WipeEffect()
	{
		const unsigned w = m_imgDiff[0].width();
		const unsigned h = m_imgDiff[0].height();

		if (m_wipePosition <= 0)
			m_wipePosition = 0;

		if (m_wipeMode == WIPE_VERTICAL)
		{
			if (m_wipePosition >= static_cast<int>(h))
				m_wipePosition = h;
			if (m_wipePosition_old == INT_MAX)
				m_wipePosition_old = h;
			const size_t lineBytes = w * 4;
			std::vector<unsigned char> tmp(lineBytes);
			if (m_wipePosition <= m_wipePosition_old)
			{
				for (int y = m_wipePosition; y < m_wipePosition_old; ++y)
				{
					for (int pane = 0; pane < m_nImages - 1; ++pane)
					{
						unsigned char* scanline = m_imgDiff[pane].scanLine(y);
						unsigned char* scanline2 = m_imgDiff[pane + 1].scanLine(y);
						memcpy(tmp.data(), scanline, lineBytes);
						memcpy(scanline, scanline2, lineBytes);
						memcpy(scanline2, tmp.data(), lineBytes);
					}
				}
			}
			else
			{
				for (int y = m_wipePosition_old; y < m_wipePosition; ++y)
				{
					for (int pane = m_nImages - 1; pane > 0; --pane)
					{
						unsigned char* scanline = m_imgDiff[pane].scanLine(y);
						unsigned char* scanline2 = m_imgDiff[pane - 1].scanLine(y);
						memcpy(tmp.data(), scanline, lineBytes);
						memcpy(scanline, scanline2, lineBytes);
						memcpy(scanline2, tmp.data(), lineBytes);
					}
				}
			}
		}
		else if (m_wipeMode == WIPE_HORIZONTAL)
		{
			if (m_wipePosition >= static_cast<int>(w))
				m_wipePosition = w;
			if (m_wipePosition_old == INT_MAX)
				m_wipePosition_old = w;
			
			const size_t pixelBytes = 4;
			unsigned char tmp[4];
			
			for (unsigned y = 0; y < h; ++y)
			{
				for (int pane = 0; pane < m_nImages - 1; ++pane)
				{
					unsigned char* scanline;
					unsigned char* scanline2;
					if (m_wipePosition <= m_wipePosition_old)
					{
						scanline = m_imgDiff[pane].scanLine(y);
						scanline2 = m_imgDiff[pane + 1].scanLine(y);
						for (int x = m_wipePosition; x < m_wipePosition_old; ++x)
						{
							memcpy(tmp, scanline + x * pixelBytes, pixelBytes);
							memcpy(scanline + x * pixelBytes, scanline2 + x * pixelBytes, pixelBytes);
							memcpy(scanline2 + x * pixelBytes, tmp, pixelBytes);
						}
					}
					else
					{
						scanline = m_imgDiff[m_nImages - 2 - pane].scanLine(y);
						scanline2 = m_imgDiff[m_nImages - 1 - pane].scanLine(y);
						for (int x = m_wipePosition_old; x < m_wipePosition; ++x)
						{
							memcpy(tmp, scanline + x * pixelBytes, pixelBytes);
							memcpy(scanline + x * pixelBytes, scanline2 + x * pixelBytes, pixelBytes);
							memcpy(scanline2 + x * pixelBytes, tmp, pixelBytes);
						}
					}
				}
			}
		}
		m_wipePosition_old = m_wipePosition;
	}

	// Writes every pixel of rc: the image at its offset, and around it zero,
	// whose alpha of 0 marks the pixels no image covers.
	void CopyPreprocessedImageToDiffImage(int dst, const Rect<int>& rc)
	{
		const Rect<int> image = IntersectWithImage(dst, rc);
		for (int y = rc.top; y < rc.bottom; ++y)
		{
			unsigned char *scanline_dst = m_imgDiff[dst].scanLine(y);
			if (y < image.top || y >= image.bottom)
			{
				memset(scanline_dst + rc.left * 4, 0, (rc.right - rc.left) * 4);
				continue;
			}
			const int offset_x = static_cast<int>(m_offset[dst].x);
			const int offset_y = static_cast<int>(m_offset[dst].y);
			memset(scanline_dst + rc.left * 4, 0, (image.left - rc.left) * 4);
			memcpy(scanline_dst + image.left * 4, m_imgPreprocessed[dst].scanLine(y - offset_y) + (image.left - offset_x) * 4, (image.right - image.left) * 4);
			memset(scanline_dst + image.right * 4, 0, (rc.right - image.right) * 4);
		}
	}

	// The part of rc that pane's image covers, or an empty rectangle at rc's corner.
	Rect<int> IntersectWithImage(int pane, const Rect<int>& rc) const
	{
		const int offset_x = static_cast<int>(m_offset[pane].x);
		const int offset_y = static_cast<int>(m_offset[pane].y);
		const Rect<int> image(
			(std::max)(rc.left, offset_x), (std::max)(rc.top, offset_y),
			(std::min)(rc.right, offset_x + static_cast<int>(m_imgPreprocessed[pane].width())),
			(std::min)(rc.bottom, offset_y + static_cast<int>(m_imgPreprocessed[pane].height())));
		if (image.left >= image.right || image.top >= image.bottom)
			return Rect<int>(rc.left, rc.top, rc.left, rc.top);
		return image;
	}

	void XorImages2(int src, int dst, const Rect<int>& rc)
	{
		const Rect<int> image = IntersectWithImage(src, rc);
		const int offset_x = static_cast<int>(m_offset[src].x);
		const int offset_y = static_cast<int>(m_offset[src].y);
		for (int y = image.top; y < image.bottom; ++y)
		{
			const unsigned char *scanline_src = m_imgPreprocessed[src].scanLine(y - offset_y);
			unsigned char *scanline_dst = m_imgDiff[dst].scanLine(y);
			for (int x = image.left - offset_x; x < image.right - offset_x; ++x)
			{
				scanline_dst[(x + offset_x) * 4 + 0] ^= scanline_src[x * 4 + 0];
				scanline_dst[(x + offset_x) * 4 + 1] ^= scanline_src[x * 4 + 1];
				scanline_dst[(x + offset_x) * 4 + 2] ^= scanline_src[x * 4 + 2];
			}
		}	
	}

	void AlphaBlendImages2(int src, int dst, double overlayAlpha, const Rect<int>& rc)
	{
		const Rect<int> image = IntersectWithImage(src, rc);
		const int offset_x = static_cast<int>(m_offset[src].x);
		const int offset_y = static_cast<int>(m_offset[src].y);
		for (int y = image.top; y < image.bottom; ++y)
		{
			const unsigned char *scanline_src = m_imgPreprocessed[src].scanLine(y - offset_y);
			unsigned char *scanline_dst = m_imgDiff[dst].scanLine(y);
			for (int x = image.left - offset_x; x < image.right - offset_x; ++x)
			{
				scanline_dst[(x + offset_x) * 4 + 0] = static_cast<unsigned char>(scanline_dst[(x + offset_x) * 4 + 0] * (1 - overlayAlpha) + scanline_src[x * 4 + 0] * overlayAlpha);
				scanline_dst[(x + offset_x) * 4 + 1] = static_cast<unsigned char>(scanline_dst[(x + offset_x) * 4 + 1] * (1 - overlayAlpha) + scanline_src[x * 4 + 1] * overlayAlpha);
				scanline_dst[(x + offset_x) * 4 + 2] = static_cast<unsigned char>(scanline_dst[(x + offset_x) * 4 + 2] * (1 - overlayAlpha) + scanline_src[x * 4 + 2] * overlayAlpha);
				scanline_dst[(x + offset_x) * 4 + 3] = static_cast<unsigned char>(scanline_dst[(x + offset_x) * 4 + 3] * (1 - overlayAlpha) + scanline_src[x * 4 + 3] * overlayAlpha);
			}
		}	
	}

	void CopyImageWithGhostLine(const std::vector<LineDiffInfo>& lineDiffInfos, int npanes, const Image *const src[], Image dst[])
	{
		unsigned nlines;
		if (lineDiffInfos.size() == 0)
		{
			nlines = src[0]->height();
		}
		else
		{
			const LineDiffInfo& lastLineDiff = lineDiffInfos.back();
			nlines = (lastLineDiff.dendmax + 1) + src[0]->height() - (lastLineDiff.end[0] + 1);
		}

		int ydst = 0;
		for (int pane = 0; pane < npanes; ++pane)
			dst[pane].setSize(src[pane]->width(), nlines);
		for (size_t i = 0; i < lineDiffInfos.size(); ++i)
		{
			const LineDiffInfo& lineDiffInfo = lineDiffInfos[i];

			for (int pane = 0; pane < npanes; ++pane)
			{
				int orgydst = ydst;
				for (int ysrc = (i > 0) ? (lineDiffInfos[i - 1].end[pane] + 1) : 0; ysrc < lineDiffInfo.begin[pane]; ++ysrc)
					memcpy(dst[pane].scanLine(ydst++), src[pane]->scanLine(ysrc), src[pane]->width() * 4);
				ydst = orgydst;
			}

			ydst = lineDiffInfo.dbegin;
			for (int pane = 0; pane < npanes; ++pane)
			{
				int orgydst = ydst;
				for (int ysrc = lineDiffInfo.begin[pane]; ysrc <= lineDiffInfo.end[pane]; ++ysrc)
					memcpy(dst[pane].scanLine(ydst++), src[pane]->scanLine(ysrc), src[pane]->width() * 4);
				ydst = orgydst;
			}
			ydst = lineDiffInfo.dendmax + 1;
		}

		for (int pane = 0; pane < npanes; ++pane)
		{
			int orgydst = ydst;
			for (int ysrc = (lineDiffInfos.size() > 0) ? (lineDiffInfos[lineDiffInfos.size() - 1].end[pane] + 1) : 0;
				ysrc < static_cast<int>(src[pane]->height()); ++ysrc)
				memcpy(dst[pane].scanLine(ydst++), src[pane]->scanLine(ysrc), src[pane]->width() * 4);
			ydst = orgydst;
		}
	}

	std::vector<LineDiffInfo> MakeLineDiff(const Image& img1, const Image& img2)
	{
		DataForDiff data1(img1, m_colorDistanceThreshold);
		DataForDiff data2(img2, m_colorDistanceThreshold);
		Diff<DataForDiff> diff(data1, data2);
		std::vector<char> edscript;
		std::vector<LineDiffInfo> lineDiffInfosTmp;
		std::vector<LineDiffInfo> lineDiffInfos;

		diff.diff(static_cast<Diff<DataForDiff>::Algorithm>(m_diffAlgorithm), edscript);

		int i = 0, j = 0;
		for (auto ed : edscript)
		{
			switch (ed)
			{
			case '-':
				lineDiffInfosTmp.emplace_back(i, i, j, j - 1);
				++i;
				break;
			case '+':
				lineDiffInfosTmp.emplace_back(i, i - 1, j, j);
				++j;
				break;
			case '!':
				lineDiffInfosTmp.emplace_back(i, i, j, j);
				++i;
				++j;
				break;
			default:
				++i;
				++j;
				break;
			}
		}

		lineDiffInfos.clear();
		for (size_t i = 0; i < lineDiffInfosTmp.size(); ++i)
		{
			bool skipIt = false;
			// combine it with next ?
			if (i + 1 < (int)lineDiffInfosTmp.size())
			{
				if (lineDiffInfosTmp[i].end[0] + 1 == lineDiffInfosTmp[i + 1].begin[0]
					&& lineDiffInfosTmp[i].end[1] + 1 == lineDiffInfosTmp[i + 1].begin[1])
				{
					// diff[i] and diff[i+1] are contiguous
					// so combine them into diff[i+1] and ignore diff[i]
					lineDiffInfosTmp[i + 1].begin[0] = lineDiffInfosTmp[i].begin[0];
					lineDiffInfosTmp[i + 1].begin[1] = lineDiffInfosTmp[i].begin[1];
					skipIt = true;
				}
			}
			if (!skipIt)
			{
				// Should never have a pair where both are missing
				assert(lineDiffInfosTmp[i].begin[0] >= 0 || lineDiffInfosTmp[i].begin[1] >= 0);

				// Store the diff[i] in the caller list (m_pDiffs)
				lineDiffInfos.push_back(lineDiffInfosTmp[i]);
			}
		}

		return lineDiffInfos;
	}

	unsigned PrimeLineDiffInfos(std::vector<LineDiffInfo>& lineDiffInfos, int npanes, unsigned height0)
	{
		unsigned dlines = 0;
		for (size_t i = 0; i < lineDiffInfos.size(); ++i)
		{
			dlines += lineDiffInfos[i].begin[0] - ((i > 0) ? (lineDiffInfos[i - 1].end[0] + 1) : 0);

			LineDiffInfo& lineDiffInfo = lineDiffInfos[i];
			lineDiffInfo.dbegin = dlines;
			lineDiffInfo.dendmax = 0;
			for (int pane = 0; pane < npanes; ++pane)
			{
				lineDiffInfo.dend[pane] = lineDiffInfo.dbegin + lineDiffInfo.end[pane] - lineDiffInfo.begin[pane];
				if (lineDiffInfo.dendmax < lineDiffInfo.dbegin + lineDiffInfo.end[pane] - lineDiffInfo.begin[pane])
					lineDiffInfo.dendmax = lineDiffInfo.dbegin + lineDiffInfo.end[pane] - lineDiffInfo.begin[pane];
			}
			dlines = lineDiffInfo.dendmax + 1;
		}
		dlines += height0 - (lineDiffInfos.size() > 0 ? lineDiffInfos[lineDiffInfos.size() - 1].end[0] + 1 : 0);
		return dlines;
	}

	class TemporaryTransformation
	{
	public:
		TemporaryTransformation(CImgDiffBuffer& buffer)
			: m_buffer(buffer)
		{
			m_buffer.TransformImages(false);
		}

		~TemporaryTransformation()
		{
			m_buffer.TransformImages(true);
		}
	private:
		CImgDiffBuffer& m_buffer;
	};

	// Filters that are not among FreeImage's
	enum
	{
		RESAMPLE_AREA = -20,
		RESAMPLE_LINEAR_LIGHT,
		RESAMPLE_POINT_CENTER,          // see ResizeImagePoint()
		RESAMPLE_POINT_CENTER_DOWN,
		RESAMPLE_POINT_CORNER,
		RESAMPLE_POINT_END,
		RESAMPLE_BROWSER_PAGE,          // see BrowserResize, in the order of its Way
		RESAMPLE_BROWSER_CANVAS,
		RESAMPLE_BROWSER_BITMAP,
		RESAMPLE_BROWSER_STEPS,
		RESAMPLE_FITTED,                // see FittedFilter
		RESAMPLE_FITTED_THUMBNAIL,      // the same, after taking single pixels at 4 times the size
		RESAMPLE_ARTCNN
	};

	struct ScaledImage
	{
		Image image;               // the scaled image (empty when the pane is not scaled)
		std::uint64_t key = 0;     // identifies the source image, target size and mode of `image`
		unsigned srcWidth = 0;     // size of the (rotated/flipped) original image
		unsigned srcHeight = 0;
		unsigned width = 0;        // size after scaling
		unsigned height = 0;
		double scaleX = 1.0;       // width / srcWidth
		double scaleY = 1.0;       // height / srcHeight
		int filter = -1;           // the filter matched for matchedWidth x matchedHeight
		FittedFilter fitted;       // the filter itself when that is a RESAMPLE_FITTED one
		unsigned matchedWidth = 0;
		unsigned matchedHeight = 0;
	};

	bool IsImageScaled(int pane) const
	{
		return m_scaledImage[pane].scaleX != 1.0 || m_scaledImage[pane].scaleY != 1.0;
	}

	static int ScaledToRealEdge(int e, double scale)
	{
		return static_cast<int>(std::ceil(e / scale - 0.5));
	}

	/**
	 * @brief Returns the original pixels [rx0, rx1) x [ry0, ry1) that the pixel (sx, sy) of the
	 * scaled image stands for: those whose centres lie inside it (the pixel itself when the
	 * image is not scaled, one or none when it is enlarged, one or more when it is shrunk).
	 */
	void ScaledToRealPixels(int pane, int sx, int sy, int& rx0, int& ry0, int& rx1, int& ry1) const
	{
		if (!IsImageScaled(pane))
		{
			rx0 = sx;
			ry0 = sy;
			rx1 = sx + 1;
			ry1 = sy + 1;
			return;
		}
		const ScaledImage& scaled = m_scaledImage[pane];
		rx0 = (std::max)(ScaledToRealEdge(sx, scaled.scaleX), 0);
		ry0 = (std::max)(ScaledToRealEdge(sy, scaled.scaleY), 0);
		rx1 = (std::min)(ScaledToRealEdge(sx + 1, scaled.scaleX), static_cast<int>(scaled.srcWidth));
		ry1 = (std::min)(ScaledToRealEdge(sy + 1, scaled.scaleY), static_cast<int>(scaled.srcHeight));
	}

	/**
	 * @brief Whether differences can be copied into a pane. Not into a pane that is shown through a
	 * smoothing filter (IMAGE_SCALING_UP_SMOOTH, IMAGE_SCALING_DOWN_MATCHED): the copied pixels would
	 * be resampled together with their neighbours again, so the difference would grow instead of
	 * disappear.
	 */
	bool CanCopyDiffTo(int pane) const
	{
		return !IsImageScaled(pane) || m_imageScalingMode == IMAGE_SCALING_UP_NEAREST_INTEGER;
	}

	/**
	 * @brief Returns the image a pane shows: its scaled image, or the original when it is not scaled.
	 */
	const Image& GetShownImage(int pane) const
	{
		return IsImageScaled(pane) ? m_scaledImage[pane].image : m_imgOrig32[pane];
	}

	bool IsAnyImageScaled() const
	{
		for (int i = 0; i < m_nImages; ++i)
			if (IsImageScaled(i))
				return true;
		return false;
	}

	int GetScaledImageWidth(int pane) const
	{
		return IsImageScaled(pane) ? static_cast<int>(m_scaledImage[pane].width) : GetImageWidth(pane);
	}

	int GetScaledImageHeight(int pane) const
	{
		return IsImageScaled(pane) ? static_cast<int>(m_scaledImage[pane].height) : GetImageHeight(pane);
	}

	/**
	 * @brief Computes the size an image of w x h pixels is scaled to for comparison.
	 *
	 * wmin/hmin and wmax/hmax are the smallest and largest widths and heights of all images.
	 * IMAGE_SCALING_UP_NEAREST_INTEGER enlarges by the largest whole-number factor that keeps
	 * the image within wmax x hmax. IMAGE_SCALING_UP_SMOOTH enlarges until the image touches
	 * wmax x hmax, IMAGE_SCALING_DOWN_MATCHED shrinks until it touches wmin x hmin. When the
	 * aspect ratios differ by no more than the rounding of a resized copy, the size snaps to the
	 * reference size so that both edges line up.
	 */
	void CalcScaledImageSize(unsigned w, unsigned h, unsigned wmin, unsigned hmin, unsigned wmax, unsigned hmax,
		unsigned& tw, unsigned& th) const
	{
		tw = w;
		th = h;
		if (w == 0 || h == 0)
			return;
		switch (m_imageScalingMode)
		{
		case IMAGE_SCALING_UP_NEAREST_INTEGER:
		{
			const unsigned k = (std::min)(wmax / w, hmax / h);
			if (k > 1)
			{
				tw = w * k;
				th = h * k;
			}
			break;
		}
		case IMAGE_SCALING_UP_SMOOTH:
		case IMAGE_SCALING_DOWN_MATCHED:
		{
			const bool up = (m_imageScalingMode == IMAGE_SCALING_UP_SMOOTH);
			const unsigned rw = up ? wmax : wmin;
			const unsigned rh = up ? hmax : hmin;
			const double sx = static_cast<double>(rw) / w;
			const double sy = static_cast<double>(rh) / h;
			const double s = up ? (std::min)(sx, sy) : (std::max)(sx, sy);
			if (up ? (s <= 1.0) : (s >= 1.0))
				break;
			const double tolerance = (std::max)(s, 1.0); // one source pixel
			tw = (std::abs(w * s - rw) <= tolerance) ? rw : (std::max)(1u, static_cast<unsigned>(w * s + 0.5));
			th = (std::abs(h * s - rh) <= tolerance) ? rh : (std::max)(1u, static_cast<unsigned>(h * s + 0.5));
			break;
		}
		default:
			break;
		}
	}

	static std::uint64_t HashImage(const Image& img, std::uint64_t seed)
	{
		std::uint64_t hash = 14695981039346656037ULL ^ seed; // FNV-1a
		const unsigned w = img.width(), h = img.height();
		hash = (hash ^ w) * 1099511628211ULL;
		hash = (hash ^ h) * 1099511628211ULL;
		for (unsigned y = 0; y < h; ++y)
		{
			const unsigned char *p = img.scanLine(y);
			for (unsigned x = 0; x < w * 4; x += 8)
			{
				std::uint64_t v = 0;
				memcpy(&v, p + x, (std::min)(8u, w * 4 - x));
				hash = (hash ^ v) * 1099511628211ULL;
			}
		}
		return hash;
	}

	/**
	 * @brief Resamples a 32-bit image with one of FreeImage's filters. With FILTER_BOX at a
	 * whole-number factor this is exactly nearest neighbour. FreeImage keeps 8 bits per channel
	 * between its horizontal and vertical pass, as Pillow and most other resamplers do, which is
	 * what is wanted when reproducing how a smaller copy was made. It enlarges vertically first,
	 * they horizontally, which differs next to hard edges, so an enlargement is done in two steps.
	 */
	static bool ResizeImage(const Image& src, Image& dst, unsigned width, unsigned height, FREE_IMAGE_FILTER filter)
	{
		FIBITMAP *dib = static_cast<FIBITMAP *>(*const_cast<fipImageEx *>(src.getImage()));
		FIBITMAP *resized;
		if (width > src.width() && height != src.height())
		{
			FIBITMAP *widened = FreeImage_Rescale(dib, width, src.height(), filter);
			resized = widened ? FreeImage_Rescale(widened, width, height, filter) : nullptr;
			FreeImage_Unload(widened);
		}
		else
			resized = FreeImage_Rescale(dib, width, height, filter);
		if (!resized)
			return false;
		*dst.getFipImage() = resized;
		return true;
	}

	/**
	 * @brief Shrinks a 32-bit image by area averaging: every source pixel counts in proportion to the
	 * part of it that a destination pixel covers. This is OpenCV's INTER_AREA (used e.g. by Discord)
	 * and what "supersampling" or "box" shrinkers in many programs do; FreeImage's box filter weighs
	 * whole pixels, so it gives the same result only at whole-number factors.
	 */
	static bool ResizeImageArea(const Image& src, Image& dst, unsigned width, unsigned height)
	{
		const unsigned sw = src.width(), sh = src.height();
		if (width == 0 || height == 0 || width > sw || height > sh)
			return false;
		struct Tap { unsigned index; float weight; };
		auto makeTaps = [](unsigned srcSize, unsigned dstSize)
		{
			std::vector<std::vector<Tap>> taps(dstSize);
			const double scale = static_cast<double>(srcSize) / dstSize;
			for (unsigned i = 0; i < dstSize; ++i)
			{
				const double x0 = i * scale, x1 = (i + 1) * scale;
				for (unsigned j = static_cast<unsigned>(x0); j < srcSize && j < x1; ++j)
				{
					const double covered = (std::min)(x1, j + 1.0) - (std::max)(x0, static_cast<double>(j));
					if (covered > 1e-9)
						taps[i].push_back({ j, static_cast<float>(covered / scale) });
				}
			}
			return taps;
		};
		const std::vector<std::vector<Tap>> tx = makeTaps(sw, width), ty = makeTaps(sh, height);
		std::vector<float> sum(static_cast<size_t>(width) * 4);
		if (!dst.setSize(width, height))
			return false;
		for (unsigned y = 0; y < height; ++y)
		{
			std::fill(sum.begin(), sum.end(), 0.f);
			for (const Tap& row : ty[y])
			{
				const unsigned char *s = src.scanLine(row.index);
				for (unsigned x = 0; x < width; ++x)
				{
					float px[4] = {};
					for (const Tap& col : tx[x])
						for (int c = 0; c < 4; ++c)
							px[c] += col.weight * s[col.index * 4 + c];
					for (int c = 0; c < 4; ++c)
						sum[x * 4 + c] += row.weight * px[c];
				}
			}
			unsigned char *d = dst.scanLine(y);
			for (unsigned i = 0; i < width * 4; ++i)
				d[i] = static_cast<unsigned char>((std::min)((std::max)(sum[i] + 0.5f, 0.f), 255.f));
		}
		return true;
	}

	/**
	 * @brief Shrinks a 32-bit image by taking one source pixel for each destination pixel, without any
	 * averaging: the one under the destination pixel's center, under its top left corner (OpenCV's
	 * INTER_NEAREST) or under its bottom right one (the nearest neighbor of Windows Imaging Component).
	 * Where the center lies between two source pixels, as in both directions at 1:2, Pillow's NEAREST
	 * takes the right or lower one and ImageMagick's -sample the left or upper one
	 * (RESAMPLE_POINT_CENTER_DOWN).
	 */
	static bool ResizeImagePoint(const Image& src, Image& dst, unsigned width, unsigned height, int filter)
	{
		const std::uint64_t sw = src.width(), sh = src.height();
		if (width == 0 || height == 0 || sw == 0 || sh == 0)
			return false;
		const auto sourcePos = [filter](unsigned pos, std::uint64_t srcSize, unsigned dstSize)
		{
			const std::uint64_t twicePos = 2ULL * pos + (filter == RESAMPLE_POINT_CORNER ? 0 : filter == RESAMPLE_POINT_END ? 2 : 1);
			const bool down = filter == RESAMPLE_POINT_CENTER_DOWN || filter == RESAMPLE_POINT_END;
			return static_cast<unsigned>((twicePos * srcSize - (down ? 1 : 0)) / (2ULL * dstSize));
		};
		if (!dst.setSize(width, height))
			return false;
		for (unsigned y = 0; y < height; ++y)
		{
			const unsigned char *s = src.scanLine(sourcePos(y, sh, height));
			unsigned char *d = dst.scanLine(y);
			for (unsigned x = 0; x < width; ++x)
				memcpy(d + x * 4, s + sourcePos(x, sw, width) * 4, 4);
		}
		return true;
	}

	/**
	 * @brief Resamples a 32-bit image with Lanczos3 in linear light: the sRGB values are converted to
	 * amounts of light first and back afterwards, as in ImageMagick's "-colorspace RGB -resize".
	 */
	static bool ResizeImageLinearLight(const Image& src, Image& dst, unsigned width, unsigned height)
	{
		const unsigned w = src.width(), h = src.height();
		FIBITMAP *linear = FreeImage_AllocateT(FIT_RGBA16, w, h);
		if (!linear)
			return false;
		std::uint16_t toLinear[256];
		for (int i = 0; i < 256; ++i)
		{
			const double v = i / 255.0;
			toLinear[i] = static_cast<std::uint16_t>(65535.0 * (v <= 0.04045 ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4)) + 0.5);
		}
		for (unsigned y = 0; y < h; ++y)
		{
			const unsigned char *s = src.scanLine(h - 1 - y);
			FIRGBA16 *d = reinterpret_cast<FIRGBA16 *>(FreeImage_GetScanLine(linear, y));
			for (unsigned x = 0; x < w; ++x, s += 4)
			{
				d[x].red = toLinear[s[FI_RGBA_RED]];
				d[x].green = toLinear[s[FI_RGBA_GREEN]];
				d[x].blue = toLinear[s[FI_RGBA_BLUE]];
				d[x].alpha = static_cast<WORD>(s[FI_RGBA_ALPHA] * 257);
			}
		}
		FIBITMAP *resized = FreeImage_Rescale(linear, width, height, FILTER_LANCZOS3);
		FreeImage_Unload(linear);
		if (!resized)
			return false;
		if (!dst.setSize(width, height))
		{
			FreeImage_Unload(resized);
			return false;
		}
		std::vector<unsigned char> toSRGB(65536);
		for (int i = 0; i < 65536; ++i)
		{
			const double v = i / 65535.0;
			toSRGB[i] = static_cast<unsigned char>(255.0 * (v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055) + 0.5);
		}
		for (unsigned y = 0; y < height; ++y)
		{
			const FIRGBA16 *s = reinterpret_cast<const FIRGBA16 *>(FreeImage_GetScanLine(resized, height - 1 - y));
			unsigned char *d = dst.scanLine(y);
			for (unsigned x = 0; x < width; ++x, d += 4)
			{
				d[FI_RGBA_RED] = toSRGB[s[x].red];
				d[FI_RGBA_GREEN] = toSRGB[s[x].green];
				d[FI_RGBA_BLUE] = toSRGB[s[x].blue];
				d[FI_RGBA_ALPHA] = static_cast<unsigned char>((s[x].alpha + 128) / 257);
			}
		}
		FreeImage_Unload(resized);
		return true;
	}

	/**
	 * @brief Enlarges a 32-bit image with the ArtCNN network, which gives sharp lines without
	 * steps or halos: the network gives the brightness at x2, and Lanczos3 the colors and the rest
	 * of the way to the wanted size.
	 */
	static bool ResizeImageArtCnn(const Image& src, Image& dst, unsigned width, unsigned height)
	{
		Image doubled;
		if (!ResizeImage(src, doubled, src.width() * 2, src.height() * 2, FILTER_LANCZOS3) || !ArtCnn::SetBrightness(src, doubled))
			return ResizeImage(src, dst, width, height, FILTER_LANCZOS3);
		if (doubled.width() != width || doubled.height() != height)
			return ResizeImage(doubled, dst, width, height, FILTER_LANCZOS3);
		dst.getFipImage()->swap(*doubled.getFipImage());
		return true;
	}

	static double MeanAbsoluteDifference(const Image& a, const Image& b)
	{
		const unsigned w = a.width(), h = a.height();
		std::uint64_t sum = 0;
		for (unsigned y = 0; y < h; ++y)
		{
			const unsigned char *p = a.scanLine(y), *q = b.scanLine(y);
			for (unsigned x = 0; x < w * 4; ++x)
				sum += (p[x] > q[x]) ? (p[x] - q[x]) : (q[x] - p[x]);
		}
		return (w > 0 && h > 0) ? static_cast<double>(sum) / (static_cast<double>(w) * h * 4) : 0.0;
	}

	/**
	 * @brief Resizes src to width x height with the filter whose result is closest to ref.
	 *
	 * A smaller copy is usually made by a site or program that resamples it. Shrinking the larger
	 * image the same way reproduces the copy almost exactly, so only real changes (and compression
	 * noise) remain as differences. Tried are the common filters (area averaging, bilinear, Mitchell,
	 * Catmull-Rom = "bicubic" in Pillow and libvips, Lanczos3, also in linear light), taking single
	 * pixels, and what browsers do. When none of them explains the copy, its filter is worked out from the images.
	 *
	 * Enlarging the smaller image is the same in reverse: when the larger one was only enlarged from
	 * it with a common filter, hardly any difference remains, which tells it from a real larger
	 * image. Next to a real one, the ArtCNN network is the easiest to judge by eye and usually the
	 * closest, so a filter must be clearly closer to be used.
	 *
	 * When ref has another size (the aspect ratios differ), Catmull-Rom shrinks and ArtCNN enlarges.
	 */
	static bool ResizeImageMatching(const Image& src, Image& dst, unsigned width, unsigned height, const Image *ref, int& chosen, FittedFilter& fitted)
	{
		const bool up = width > src.width() || height > src.height();
		chosen = up ? RESAMPLE_ARTCNN : FILTER_CATMULLROM;
		if (!ref || ref->width() != width || ref->height() != height)
			return ResizeImageWith(src, dst, width, height, chosen);
		// ArtCNN comes last: see below
		static const std::vector<int> enlargers = { FILTER_BILINEAR, FILTER_BICUBIC, FILTER_CATMULLROM, FILTER_LANCZOS3, RESAMPLE_ARTCNN };
		static const std::vector<int> shrinkers = { FILTER_BOX, FILTER_BILINEAR, FILTER_BICUBIC, FILTER_CATMULLROM, FILTER_LANCZOS3,
			RESAMPLE_AREA, RESAMPLE_LINEAR_LIGHT,
			RESAMPLE_POINT_CENTER, RESAMPLE_POINT_CENTER_DOWN, RESAMPLE_POINT_CORNER, RESAMPLE_POINT_END,
			RESAMPLE_BROWSER_PAGE, RESAMPLE_BROWSER_CANVAS, RESAMPLE_BROWSER_BITMAP, RESAMPLE_BROWSER_STEPS };
		const std::vector<int>& filters = up ? enlargers : shrinkers;
		const size_t count = filters.size();
		// Every result is as large as the image to be made, so only as many filters run at once as
		// there are processors (two in a 32-bit process, whose address space is small), and only the
		// best result is kept, besides that of Lanczos3 when enlarging.
		const unsigned workers = sizeof(void *) == 4 ? 2u : (std::max)(1u, std::thread::hardware_concurrency());
		std::vector<double> diff(count, DBL_MAX);
		Image bestImage, lanczosImage;
		size_t bestIndex = count;
		std::atomic<size_t> next(0);
		std::mutex mutex;
		const auto tryFilters = [&]()
		{
			for (size_t i; (i = next++) < count; )
			{
				Image image;
				if (!ResizeImageWith(src, image, width, height, filters[i]))
					continue;
				const double d = MeanAbsoluteDifference(image, *ref);
				std::lock_guard<std::mutex> lock(mutex);
				diff[i] = d;
				if (up && i == count - 1)
					lanczosImage.getFipImage()->swap(*image.getFipImage());
				else if (bestIndex == count || d < diff[bestIndex] || (d == diff[bestIndex] && i < bestIndex))
				{
					bestIndex = i;
					bestImage.getFipImage()->swap(*image.getFipImage());
				}
			}
		};
		std::vector<std::future<void>> tasks;
		try
		{
			for (unsigned i = 1; i < workers && i < count; ++i)
				tasks.push_back(std::async(std::launch::async, tryFilters));
		}
		catch (const std::exception&)
		{
			// no more threads: the ones running and this one do the work
		}
		tryFilters();
		for (std::future<void>& task : tasks)
			task.get();
		size_t best = std::min_element(diff.begin(), diff.end()) - diff.begin();
		// Compared with ArtCNN, a filter's error is below 0.9 for the upscales made with it, JPEG
		// copies included, and above for real larger images (from x1.2 on)
		if (up && diff[best] > 0.9 * diff.back())
			best = count - 1;   // ArtCNN
		if (diff[best] == DBL_MAX)
			return false;
		chosen = filters[best];
		dst.getFipImage()->swap(*((up && best == count - 1) ? lanczosImage : bestImage).getFipImage());
		bestImage.clear();
		lanczosImage.clear();
		// Below this, the copy is explained but for rounding
		if (up || diff[best] < 0.1)
			return true;
		for (int filter : { RESAMPLE_FITTED, RESAMPLE_FITTED_THUMBNAIL })
		{
			Image points, made;
			if (filter == RESAMPLE_FITTED_THUMBNAIL && !ResizeImageThumbnailPoints(src, points, width, height))
				break;
			FittedFilter fit;
			try
			{
				if (!fit.Fit(filter == RESAMPLE_FITTED ? src : points, *ref) || !ResizeImageWith(src, made, width, height, filter, fit))
					continue;
			}
			catch (const std::exception&)
			{
				break;
			}
			const double d = MeanAbsoluteDifference(made, *ref);
			if (d >= 0.95 * diff[best])
				continue;
			diff[best] = d;
			chosen = filter;
			fitted = fit;
			dst.getFipImage()->swap(*made.getFipImage());
		}
		return true;
	}

	/**
	 * @brief Resamples with one of FreeImage's filters or a RESAMPLE_* one.
	 */
	static bool ResizeImageWith(const Image& src, Image& dst, unsigned width, unsigned height, int filter, const FittedFilter& fitted = FittedFilter())
	{
		try
		{
			Image points;
			switch (filter)
			{
			case RESAMPLE_AREA:
				return ResizeImageArea(src, dst, width, height);
			case RESAMPLE_LINEAR_LIGHT:
				return ResizeImageLinearLight(src, dst, width, height);
			case RESAMPLE_POINT_CENTER:
			case RESAMPLE_POINT_CENTER_DOWN:
			case RESAMPLE_POINT_CORNER:
			case RESAMPLE_POINT_END:
				return ResizeImagePoint(src, dst, width, height, filter);
			case RESAMPLE_ARTCNN:
				return ResizeImageArtCnn(src, dst, width, height);
			case RESAMPLE_BROWSER_PAGE:
			case RESAMPLE_BROWSER_CANVAS:
			case RESAMPLE_BROWSER_BITMAP:
			case RESAMPLE_BROWSER_STEPS:
				return BrowserResize::Resize(src, dst, width, height, static_cast<BrowserResize::Way>(filter - RESAMPLE_BROWSER_PAGE));
			case RESAMPLE_FITTED:
				return fitted.Resize(src, dst, width, height);
			case RESAMPLE_FITTED_THUMBNAIL:
				return ResizeImageThumbnailPoints(src, points, width, height) && fitted.Resize(points, dst, width, height);
			default:
				return ResizeImage(src, dst, width, height, static_cast<FREE_IMAGE_FILTER>(filter));
			}
		}
		catch (const std::exception&)
		{
			return false; // out of memory, most likely
		}
	}

	/**
	 * @brief The first step of ImageMagick's -thumbnail: it takes single pixels at 4 times the size of
	 * the thumbnail, when the image is larger than that, and filters only those.
	 */
	static bool ResizeImageThumbnailPoints(const Image& src, Image& dst, unsigned width, unsigned height)
	{
		return src.width() / 4 >= width && src.height() / 4 >= height && ResizeImagePoint(src, dst, width * 4, height * 4, RESAMPLE_POINT_CENTER_DOWN);
	}

	/**
	 * @brief Scales the images according to m_imageScalingMode and points src[pane] at the
	 * scaled image of every pane that is scaled. Must be called while the images are
	 * temporarily transformed (rotated/flipped). Scaled images are cached, so that
	 * comparing again (e.g. after changing the color distance threshold) does not resample.
	 */
	void ScaleImages(const Image *src[3])
	{
		unsigned wmin = UINT_MAX, hmin = UINT_MAX, wmax = 0, hmax = 0;
		for (int i = 0; i < m_nImages; ++i)
		{
			wmin = (std::min)(wmin, m_imgOrig32[i].width());
			hmin = (std::min)(hmin, m_imgOrig32[i].height());
			wmax = (std::max)(wmax, m_imgOrig32[i].width());
			hmax = (std::max)(hmax, m_imgOrig32[i].height());
		}
		for (int i = 0; i < m_nImages; ++i)
		{
			ScaledImage& scaled = m_scaledImage[i];
			const unsigned w = m_imgOrig32[i].width(), h = m_imgOrig32[i].height();
			unsigned tw, th;
			CalcScaledImageSize(w, h, wmin, hmin, wmax, hmax, tw, th);
			scaled.srcWidth = w;
			scaled.srcHeight = h;
			scaled.width = tw;
			scaled.height = th;
			const double scaleX = (w > 0) ? static_cast<double>(tw) / w : 1.0;
			const double scaleY = (h > 0) ? static_cast<double>(th) / h : 1.0;
			if (scaleX != scaled.scaleX || scaleY != scaled.scaleY)
				m_followPending = true;
			scaled.scaleX = scaleX;
			scaled.scaleY = scaleY;
			if (tw == w && th == h)
			{
				scaled.image.clear();
				scaled.key = 0;
				continue;
			}
			const std::uint64_t key = HashImage(m_imgOrig32[i], (static_cast<std::uint64_t>(tw) << 32) ^ (th << 4) ^ m_imageScalingMode);
			if (key != scaled.key || scaled.image.width() != tw || scaled.image.height() != th)
			{
				bool resized;
				if (m_imageScalingMode != IMAGE_SCALING_UP_NEAREST_INTEGER)
				{
					// The filter that reproduces the smallest (or largest) image best describes how
					// the copy was made, so it is chosen once per size; after an edit of either
					// image, this one is only resized again with it.
					const unsigned refWidth = m_imageScalingMode == IMAGE_SCALING_DOWN_MATCHED ? wmin : wmax;
					const unsigned refHeight = m_imageScalingMode == IMAGE_SCALING_DOWN_MATCHED ? hmin : hmax;
					if (scaled.filter == -1 || scaled.matchedWidth != tw || scaled.matchedHeight != th)
					{
						const Image *ref = nullptr;
						for (int j = 0; j < m_nImages && !ref; ++j)
							if (j != i && m_imgOrig32[j].width() == refWidth && m_imgOrig32[j].height() == refHeight)
								ref = &m_imgOrig32[j];
						resized = ResizeImageMatching(m_imgOrig32[i], scaled.image, tw, th, ref, scaled.filter, scaled.fitted);
						scaled.matchedWidth = tw;
						scaled.matchedHeight = th;
					}
					else
						resized = ResizeImageWith(m_imgOrig32[i], scaled.image, tw, th, scaled.filter, scaled.fitted);
				}
				else
					resized = ResizeImage(m_imgOrig32[i], scaled.image, tw, th, FILTER_BOX);
				if (!resized)
				{
					scaled = ScaledImage();
					scaled.srcWidth = scaled.width = w;
					scaled.srcHeight = scaled.height = h;
					continue;
				}
				scaled.key = key;
			}
			src[i] = &scaled.image;
		}
	}

	void TransformImages(bool reverse)
	{
		m_temporarilyTransformed = !reverse;
		for (int pane = 0; pane < m_nImages; ++pane)
		{
			if (!reverse)
			{
				if (m_horizontalFlip[pane])
					m_imgOrig32[pane].flipHorizontal();
				if (m_verticalFlip[pane])
					m_imgOrig32[pane].flipVertical();
				if (m_angle[pane])
					m_imgOrig32[pane].rotate(m_angle[pane]);
			}
			else
			{
				if (m_angle[pane])
					m_imgOrig32[pane].rotate(-m_angle[pane]);
				if (m_horizontalFlip[pane])
					m_imgOrig32[pane].flipHorizontal();
				if (m_verticalFlip[pane])
					m_imgOrig32[pane].flipVertical();
			}
		}
	}

	void PreprocessImages()
	{
		TemporaryTransformation tmp(*this);

		// the images to compare: the originals, or scaled copies (see m_imageScalingMode)
		const Image *src[3] = { &m_imgOrig32[0], &m_imgOrig32[1], &m_imgOrig32[2] };
		ScaleImages(src);

 		// the images whose lines are compared: with horizontal detection, transposed ones
		const Image *lineImages[3] = { src[0], src[1], src[2] };
		auto compfunc02 = [&](const LineDiffInfo & wd3) {
			unsigned wlen0 = wd3.end[0] + 1 - wd3.begin[0];
			unsigned wlen2 = wd3.end[2] + 1 - wd3.begin[2];
			if (wlen0 != wlen2)
				return false;
			for (unsigned i = 0; i < wlen0; ++i)
			{
				if (!alineEquals(
					*lineImages[0], *lineImages[2],
					wd3.begin[0] + i, wd3.begin[2] + i,
					m_colorDistanceThreshold))
					return false;
			}
			return true;
		};

		std::vector<LineDiffInfo> lineDiffInfos10, lineDiffInfos12;
		switch (m_insertionDeletionDetectionMode)
		{
		case INSERTION_DELETION_DETECTION_VERTICAL:
		{
			if (m_nImages == 2)
				 m_lineDiffInfos = MakeLineDiff(*src[0], *src[1]);
			else
			{
				lineDiffInfos10 = MakeLineDiff(*src[1], *src[0]);
				lineDiffInfos12 = MakeLineDiff(*src[1], *src[2]);
				m_lineDiffInfos = ::Make3WayLineDiff(lineDiffInfos10, lineDiffInfos12, compfunc02);
			}
			PrimeLineDiffInfos(m_lineDiffInfos, m_nImages, src[0]->height());
			CopyImageWithGhostLine(m_lineDiffInfos, m_nImages, src, m_imgPreprocessed);
			break;
		}
		case INSERTION_DELETION_DETECTION_HORIZONTAL:
		{
			Image imgTransposed[3] = { *src[0], *src[1], *src[2] };
			for (int pane = 0; pane < m_nImages; ++pane)
				imgTransposed[pane].rotate(-90);
			for (int pane = 0; pane < m_nImages; ++pane)
				lineImages[pane] = &imgTransposed[pane];
			if (m_nImages == 2)
				m_lineDiffInfos = MakeLineDiff(imgTransposed[0], imgTransposed[1]);
			else
			{
				lineDiffInfos10 = MakeLineDiff(imgTransposed[1], imgTransposed[0]);
				lineDiffInfos12 = MakeLineDiff(imgTransposed[1], imgTransposed[2]);
				m_lineDiffInfos = ::Make3WayLineDiff(lineDiffInfos10, lineDiffInfos12, compfunc02);
			}
			PrimeLineDiffInfos(m_lineDiffInfos, m_nImages, src[0]->height());
			const Image *transposed[3] = { &imgTransposed[0], &imgTransposed[1], &imgTransposed[2] };
			CopyImageWithGhostLine(m_lineDiffInfos, m_nImages, transposed, m_imgPreprocessed);
			for (int pane = 0; pane < m_nImages; ++pane)
				m_imgPreprocessed[pane].rotate(90);
			break;
		}
		default:
			m_lineDiffInfos.clear();
			for (int i = 0; i < m_nImages; ++i)
				m_imgPreprocessed[i] = *src[i];
			break;
		}
	}

	int m_nImages;
	MultiPageImages m_imgOrigMultiPage[3];
	Point<unsigned> m_offset[3];
	Image m_imgOrig[3];
	Image m_imgOrig32[3];
	Image m_imgPreprocessed[3];
	struct DiffImageMemory
	{
		std::unique_ptr<unsigned char[]> pixels;
		size_t size = 0;
	};
	DiffImageMemory m_imgDiffMemory[3]; // what m_imgDiff's pixels lie in, so declared before it
	Image m_imgDiff[3];
	Rect<int> m_filledRect[3] = { { 0, 0, 0, 0 }, { 0, 0, 0, 0 }, { 0, 0, 0, 0 } }; // the part of m_imgDiff that is up to date
	bool m_filledWithMarks = false;
	double m_filledWithAlpha = 0.0;
	Image m_imgDiffMap;
	ImgConverter m_imgConverter[3];
	std::wstring m_filename[3];
	bool m_showDifferences;
	bool m_blinkDifferences;
	float m_vectorImageZoomRatio;
	INSERTION_DELETION_DETECTION_MODE m_insertionDeletionDetectionMode;
	OVERLAY_MODE m_overlayMode;
	double m_overlayAlpha;
	WIPE_MODE m_wipeMode;
	int m_wipePosition;
	int m_wipePosition_old;
	unsigned m_diffBlockSize;
	Image::Color m_selDiffColor;
	Image::Color m_selDiffDeletedColor;
	Image::Color m_diffColor;
	Image::Color m_diffDeletedColor;
	double m_diffColorAlpha;
	double m_colorDistanceThreshold;
	float m_angle[3];
	bool m_horizontalFlip[3];
	bool m_verticalFlip[3];
	int m_currentPage[3];
	int m_currentDiffIndex;
	int m_diffCount;
	DiffBlocks m_diff, m_diff01, m_diff21, m_diff02;
	std::vector<DiffInfo> m_diffInfos;
	std::vector<LineDiffInfo> m_lineDiffInfos;
	bool m_temporarilyTransformed;
	DIFF_ALGORITHM m_diffAlgorithm;
	int m_blinkInterval;
	int m_overlayAnimationInterval;
	int m_lastErrorCode;
	bool m_imgDiffIsTransparent[3]{};
	bool m_preferWICDecoder;
	double m_followX = 0.5, m_followY = 0.5;   // the point at which the images line up, as fractions of the canvas
	Point<int> m_followOffset[3];
	bool m_followPending;
	IMAGE_SCALING_MODE m_imageScalingMode;
	ScaledImage m_scaledImage[3];
};
