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

#include "ImgDiffBuffer.hpp"
#include <climits>

struct UndoRecord
{
	UndoRecord(int pane, Image *oldbitmap, Image *newbitmap, const int modcountnew[3], int dx, int dy) : 
		pane(pane), oldbitmap(oldbitmap), newbitmap(newbitmap), dx(dx), dy(dy)
	{
		for (int i = 0; i < 3; ++i)
			modcount[i] = modcountnew[i];
	}
	int pane;
	int modcount[3];
	Image *oldbitmap, *newbitmap;
	int dx, dy; // how far the edit moved the image on the canvas (a copy that enlarged it to the left or top)
};

struct UndoRecords
{
	UndoRecords() : m_currentUndoBufIndex(-1)
	{
		clear();
	}

	~UndoRecords()
	{
		clear();
	}

	void push_back(int pane, Image *oldbitmap, Image *newbitmap, int dx = 0, int dy = 0)
	{
		++m_currentUndoBufIndex;
		while (m_currentUndoBufIndex < static_cast<int>(m_undoBuf.size()))
		{
			--m_modcount[m_undoBuf.back().pane];
			delete m_undoBuf.back().newbitmap;
			delete m_undoBuf.back().oldbitmap;
			m_undoBuf.pop_back();
		}
		++m_modcount[pane];
		m_undoBuf.push_back(UndoRecord(pane, oldbitmap, newbitmap, m_modcount, dx, dy));
	}

	const UndoRecord& undo()
	{
		if (m_currentUndoBufIndex < 0)
			throw "no undoable";
		const UndoRecord& rec = m_undoBuf[m_currentUndoBufIndex];
		--m_currentUndoBufIndex;
		return rec;
	}

	const UndoRecord& redo()
	{
		if (m_currentUndoBufIndex >= static_cast<int>(m_undoBuf.size()) - 1)
			throw "no redoable";
		++m_currentUndoBufIndex;
		const UndoRecord& rec = m_undoBuf[m_currentUndoBufIndex];
		return rec;
	}

	bool is_modified(int pane) const
	{
		if (m_currentUndoBufIndex < 0)
			return (m_modcountonsave[pane] != 0);
		else
			return (m_modcountonsave[pane] != m_undoBuf[m_currentUndoBufIndex].modcount[pane]);
	}

	void save(int pane)
	{
		if (m_currentUndoBufIndex < 0)
			m_modcountonsave[pane] = 0;
		else
			m_modcountonsave[pane] = m_undoBuf[m_currentUndoBufIndex].modcount[pane];
	}

	bool undoable() const
	{
		return (m_currentUndoBufIndex >= 0);
	}

	bool redoable() const
	{
		return (m_currentUndoBufIndex < static_cast<int>(m_undoBuf.size()) - 1);
	}

	void clear()
	{
		m_currentUndoBufIndex = -1;
		for (int i = 0; i < 3; ++i)
		{
			m_modcount[i] = 0;
			m_modcountonsave[i] = 0;
		}
		while (!m_undoBuf.empty())
		{
			delete m_undoBuf.back().newbitmap;
			delete m_undoBuf.back().oldbitmap;
			m_undoBuf.pop_back();
		}
	}

	int get_savepoint(int pane) const
	{
		return m_modcountonsave[pane];
	}

	void set_savepoint(int pane, int pos)
	{
		m_modcountonsave[pane] = pos;
	}

	std::vector<UndoRecord> m_undoBuf;
	int m_currentUndoBufIndex;
	int m_modcount[3];
	int m_modcountonsave[3];
};

class CImgMergeBuffer : public CImgDiffBuffer
{
public:
	CImgMergeBuffer()
	{
		for (int i = 0; i < 3; ++i)
			m_bRO[i] = false;
	}

	virtual ~CImgMergeBuffer() = default;

	bool NewImages(int nImages, int nPages, int width, int height)
	{
		CloseImages();
		m_nImages = nImages;
		for (int i = 0; i < nImages; ++i)
			m_filename[i] = L"";
		for (int i = 0; i < m_nImages; ++i)
		{
			m_imgConverter[i].close();
			m_currentPage[i] = 0;
			if (nPages > 1)
			{
				for (int page = 0; page < nPages; ++page)
				{
					Image img{ width, height };
					m_imgOrigMultiPage[i].insertPage(page, img);
				}
				m_imgOrig[i] = m_imgOrigMultiPage[i].getImage(0);
				m_imgOrig32[i] = m_imgOrig[i];
			}
			else
			{
				m_imgOrigMultiPage[i].close();
				m_imgOrig[i] = Image{ width, height };
				m_imgOrig32[i] = m_imgOrig[i];
			}
		}
		return true;
	}

	bool Resize(int pane, int width, int height)
	{
		if (width == m_imgOrig32[pane].width() && height == m_imgOrig32[pane].height())
			return false;

		Image *oldbitmap = new Image(m_imgOrig32[pane]);

		{
			TemporaryTransformation tmp(*this);
			m_imgOrig32[pane].setSize(width, height);
			PasteImageInternal(pane, 0, 0, *oldbitmap);
		}

		Image *newbitmap = new Image(m_imgOrig32[pane]);

		m_undoRecords.push_back(pane, oldbitmap, newbitmap);

		CompareImages();

		return true;
	}

	bool GetReadOnly(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return true;
		return m_bRO[pane];
	}

	void SetReadOnly(int pane, bool readOnly)
	{
		if (pane < 0 || pane >= m_nImages)
			return;
		m_bRO[pane] = readOnly;
	}

	void CopyDiff(int diffIndex, int srcPane, int dstPane)
	{
		if (srcPane < 0 || srcPane >= m_nImages)
			return;
		if (dstPane < 0 || dstPane >= m_nImages)
			return;
		if (diffIndex < 0 || diffIndex >= m_diffCount)
			return;
		if (m_bRO[dstPane] || !CanCopyDiffTo(dstPane))
			return;
		if (srcPane == dstPane)
			return;

		Image *oldbitmap = new Image(m_imgOrig32[dstPane]);
		const Point<unsigned> oldOffset = m_offset[dstPane];

		{
			TemporaryTransformation tmp(*this);
			CopyDiffsInternal({ { diffIndex, srcPane } }, dstPane);
		}

		Image *newbitmap = new Image(m_imgOrig32[dstPane]);
		PushUndoRecord(dstPane, oldbitmap, newbitmap, oldOffset);
		CompareImages();
	}

	void CopyDiffAll(int srcPane, int dstPane)
	{
		if (srcPane < 0 || srcPane >= m_nImages)
			return;
		if (dstPane < 0 || dstPane >= m_nImages)
			return;
		if (m_bRO[dstPane] || !CanCopyDiffTo(dstPane))
			return;
		if (srcPane == dstPane)
			return;

		Image *oldbitmap = new Image(m_imgOrig32[dstPane]);
		const Point<unsigned> oldOffset = m_offset[dstPane];

		{
			TemporaryTransformation tmp(*this);
			std::vector<DiffCopy> copies;
			for (int diffIndex = 0; diffIndex < m_diffCount; ++diffIndex)
				copies.push_back({ diffIndex, srcPane });
			CopyDiffsInternal(copies, dstPane);
		}

		Image *newbitmap = new Image(m_imgOrig32[dstPane]);
		PushUndoRecord(dstPane, oldbitmap, newbitmap, oldOffset);
		CompareImages();
	}

	int CopyDiff3Way(int dstPane)
	{
		if (dstPane < 0 || dstPane >= m_nImages)
			return 0;
		if (m_bRO[dstPane] || !CanCopyDiffTo(dstPane))
			return 0;

		Image *oldbitmap = new Image(m_imgOrig32[dstPane]);
		const Point<unsigned> oldOffset = m_offset[dstPane];
		int nMerged = 0;
		{
			TemporaryTransformation tmp(*this);
			std::vector<DiffCopy> copies;
			for (int diffIndex = 0; diffIndex < m_diffCount; ++diffIndex)
			{
				int srcPane;
				switch (m_diffInfos[diffIndex].op)
				{
				case OP_1STONLY:
					if (dstPane == 1)
						srcPane = 0;
					else
						srcPane = -1;
					break;
				case OP_2NDONLY:
					if (dstPane != 1)
						srcPane = 1;
					else
						srcPane = -1;
					break;
				case OP_3RDONLY:
					if (dstPane == 1)
						srcPane = 2;
					else
						srcPane = -1;
					break;
				case OP_DIFF:
					srcPane = -1;
					break;
				}

				if (srcPane >= 0 && !IsInConflictingLines(diffIndex))
				{
					copies.push_back({ diffIndex, srcPane });
					++nMerged;
				}
			}
			CopyDiffsInternal(copies, dstPane, true);
		}

		Image *newbitmap = new Image(m_imgOrig32[dstPane]);
		PushUndoRecord(dstPane, oldbitmap, newbitmap, oldOffset);
		CompareImages();

		return nMerged;
	}

	bool DeleteRectangle(int pane, int left, int top, int right, int bottom)
	{
		if (pane < 0 || pane >= m_nImages || m_bRO[pane])
			return false;

		Image *oldbitmap = new Image(m_imgOrig32[pane]);

		bool deleted = false;
		{
			TemporaryTransformation tmp(*this);
			// The selection can extend beyond the image (e.g. into the area of a larger image). Clamp it to
			// the image as shown, i.e. after the temporary rotation/flip, which swaps width and height for
			// 90/270 degrees.
			const int width = m_imgOrig32[pane].width(), height = m_imgOrig32[pane].height();
			left = std::clamp(left, 0, width);
			right = std::clamp(right, left, width);
			top = std::clamp(top, 0, height);
			bottom = std::clamp(bottom, top, height);
			for (int i = top; i < bottom; ++i)
			{
				unsigned char* scanline = m_imgOrig32[pane].scanLine(i);
				memset(scanline + left * 4, 0, (right - left) * 4);
			}
			deleted = right > left && bottom > top;
		}
		if (!deleted)
		{
			delete oldbitmap;
			return false;
		}

		Image *newbitmap = new Image(m_imgOrig32[pane]);
		m_undoRecords.push_back(pane, oldbitmap, newbitmap);

		CompareImages();
		return true;
	}

	bool IsModified(int pane) const
	{
		return m_undoRecords.is_modified(pane);
	}

	bool IsUndoable() const
	{
		return m_undoRecords.undoable();
	}

	bool IsRedoable() const
	{
		return m_undoRecords.redoable();
	}

	bool Undo()
	{
		if (!m_undoRecords.undoable())
			return false;
		const UndoRecord& rec = m_undoRecords.undo();
		m_imgOrig32[rec.pane] = *rec.oldbitmap;
		MoveImage(rec.pane, -rec.dx, -rec.dy);
		CompareImages();
		return true;
	}

	bool Redo()
	{
		if (!m_undoRecords.redoable())
			return false;
		const UndoRecord& rec = m_undoRecords.redo();
		m_imgOrig32[rec.pane] = *rec.newbitmap;
		MoveImage(rec.pane, rec.dx, rec.dy);
		CompareImages();
		return true;
	}

	int GetSavePoint(int pane) const
	{
		if (pane < 0 || pane >= m_nImages)
			return 0;
		return m_undoRecords.get_savepoint(pane);
	}

	void SetSavePoint(int pane, int pos)
	{
		if (pane < 0 || pane >= m_nImages)
			return;
		m_undoRecords.set_savepoint(pane, pos);
	}

	bool IsSaveSupported(int pane) const
	{
		return !m_imgConverter[pane].isValid() && m_imgOrig[pane].isSaveSupported();
	}

	int GetBlinkInterval() const
	{
		return m_blinkInterval;
	}

	void SetBlinkInterval(int interval)
	{
		m_blinkInterval = interval;
	}

	int GetOverlayAnimationInterval() const
	{
		return m_overlayAnimationInterval;
	}

	void SetOverlayAnimationInterval(int interval)
	{
		m_overlayAnimationInterval = interval;
	}


	bool SaveImage(int pane)
	{
		if (pane < 0 || pane >= m_nImages)
			return false;
		if (m_bRO[pane])
			return false;
		if (!m_undoRecords.is_modified(pane))
			return true;
		bool result = SaveImageAs(pane, (m_filename[pane] + (m_imgConverter[pane].isValid() ? L".png" : L"")).c_str());
		if (result)
			m_undoRecords.save(pane);
		return result;
	}

	bool SaveImages()
	{
		for (int i = 0; i < m_nImages; ++i)
			if (!SaveImage(i))
				return false;
		return true;
	}

	bool SaveImageAs(int pane, const wchar_t *filename)
	{
		if (pane < 0 || pane >= m_nImages)
			return false;
		m_imgOrig[pane].pullImageKeepingBPP(m_imgOrig32[pane]);
		int savedErrno = errno;
		errno = 0;
		if (m_imgOrigMultiPage[pane].isValid())
		{
			m_imgOrigMultiPage[pane].replacePage(m_currentPage[pane], m_imgOrig[pane]);
			if (!m_imgOrigMultiPage[pane].save(filename))
			{
				m_lastErrorCode = errno != 0 ? errno : ENOTSUP;
				if (errno == 0)
					errno = savedErrno;
				return false;
			}
		}
		else
		{
			if (!m_imgOrig[pane].save(filename))
			{
				m_lastErrorCode = errno != 0 ? errno : ENOTSUP;
				if (errno == 0)
					errno = savedErrno;
				return false;
			}
		}
		m_undoRecords.save(pane);
		m_filename[pane] = filename;
		return true;
	}

	virtual bool CloseImages() override
	{
		m_undoRecords.clear();
		return CImgDiffBuffer::CloseImages();
	}

	void PasteImage(int pane, int x, int y, const Image& image)
	{
		if (pane < 0 || pane >= m_nImages)
			return;

		Image *oldbitmap = new Image(m_imgOrig32[pane]);
		{
			TemporaryTransformation tmp(*this);
			int width = (std::max)(static_cast<int>(m_imgOrig32[pane].width()), x + static_cast<int>(image.width()));
			int height = (std::max)(static_cast<int>(m_imgOrig32[pane].height()), y + static_cast<int>(image.height()));
			if (width != static_cast<int>(m_imgOrig32[pane].width()) || height != static_cast<int>(m_imgOrig32[pane].height()))
			{
				Image tmpImage = m_imgOrig32[pane];
				m_imgOrig32[pane].setSize(width, height);
				PasteImageInternal(pane, 0, 0, tmpImage);
			}
			PasteImageInternal(pane, x, y, image);
		}
		Image *newbitmap = new Image(m_imgOrig32[pane]);
		m_undoRecords.push_back(pane, oldbitmap, newbitmap);
		CompareImages();
	}

protected:
	void InsertRows(int pane, int y, int rows)
	{
		assert(m_temporarilyTransformed);
		Image tmpImage = m_imgOrig32[pane];
		m_imgOrig32[pane].setSize(tmpImage.width(), tmpImage.height() + rows);
		for (int i = 0; i < y; ++i)
			memcpy(m_imgOrig32[pane].scanLine(i), tmpImage.scanLine(i), tmpImage.width() * 4);
		for (unsigned i = y; i < tmpImage.height(); ++i)
			memcpy(m_imgOrig32[pane].scanLine(i + rows), tmpImage.scanLine(i), tmpImage.width() * 4);
	}

	void DeleteRows(int pane, int y, int rows)
	{
		assert(m_temporarilyTransformed);
		Image tmpImage = m_imgOrig32[pane];
		m_imgOrig32[pane].setSize(tmpImage.width(), tmpImage.height() - rows);
		for (int i = 0; i < y; ++i)
			memcpy(m_imgOrig32[pane].scanLine(i), tmpImage.scanLine(i), tmpImage.width() * 4);
		for (unsigned i = y + rows; i < tmpImage.height(); ++i)
			memcpy(m_imgOrig32[pane].scanLine(i - rows), tmpImage.scanLine(i), tmpImage.width() * 4);
	}

	void InsertColumns(int pane, int x, int columns)
	{
		assert(m_temporarilyTransformed);
		Image tmpImage = m_imgOrig32[pane];
		m_imgOrig32[pane].setSize(tmpImage.width() + columns, tmpImage.height());
		for (unsigned i = 0; i < tmpImage.height(); ++i)
		{
			memcpy(m_imgOrig32[pane].scanLine(i), tmpImage.scanLine(i), x * 4);
			memcpy(m_imgOrig32[pane].scanLine(i) + (x + columns) * 4, tmpImage.scanLine(i) + x * 4, (tmpImage.width() - x) * 4);
		}
	}

	void DeleteColumns(int pane, int x, int columns)
	{
		assert(m_temporarilyTransformed);
		Image tmpImage = m_imgOrig32[pane];
		m_imgOrig32[pane].setSize(tmpImage.width() - columns, tmpImage.height());
		for (unsigned i = 0; i < tmpImage.height(); ++i)
		{
			memcpy(m_imgOrig32[pane].scanLine(i), tmpImage.scanLine(i), x * 4);
			memcpy(m_imgOrig32[pane].scanLine(i) + x * 4, tmpImage.scanLine(i) + (x + columns) * 4, (tmpImage.width() - x - columns) * 4);
		}
	}

	void PasteImageInternal(int pane, int x, int y, const Image& image)
	{
		assert(m_temporarilyTransformed);
		if (pane < 0 || pane >= m_nImages)
			return;

		int width = m_imgOrig32[pane].width();
		int height = m_imgOrig32[pane].height();
		if (width == 0 || height == 0)
			return;

		int left = std::clamp(x, 0, width);
		int top = std::clamp(y, 0, height);
		int right = std::clamp(static_cast<int>(x + image.width()), 0, width);
		int bottom = std::clamp(static_cast<int>(y + image.height()), 0, height);
		if (right - left <= 0)
			return;
		if (bottom - top <= 0)
			return;

		for (int i = top; i < bottom; ++i)
			memcpy(m_imgOrig32[pane].scanLine(i) + left * 4, 
				image.scanLine(i - y) + (left - x) * 4, (right - left) * 4);
	}

	void PushUndoRecord(int pane, Image *oldbitmap, Image *newbitmap, const Point<unsigned>& oldOffset)
	{
		m_undoRecords.push_back(pane, oldbitmap, newbitmap,
			static_cast<int>(m_offset[pane].x) - static_cast<int>(oldOffset.x),
			static_cast<int>(m_offset[pane].y) - static_cast<int>(oldOffset.y));
	}

	/**
	 * @brief Moves the image of a pane by (dx, dy) on the canvas (undoing or redoing a copy that
	 * enlarged it to the left or top) and keeps the smallest offset at 0.
	 */
	void MoveImage(int pane, int dx, int dy)
	{
		if (dx == 0 && dy == 0)
			return;
		Point<int> offset[3];
		int minx = INT_MAX, miny = INT_MAX;
		for (int i = 0; i < m_nImages; ++i)
		{
			offset[i].x = static_cast<int>(m_offset[i].x) + (i == pane ? dx : 0);
			offset[i].y = static_cast<int>(m_offset[i].y) + (i == pane ? dy : 0);
			minx = (std::min)(minx, offset[i].x);
			miny = (std::min)(miny, offset[i].y);
		}
		for (int i = 0; i < m_nImages; ++i)
		{
			m_offset[i].x = offset[i].x - minx;
			m_offset[i].y = offset[i].y - miny;
		}
		m_followOffset[pane].x += dx;
		m_followOffset[pane].y += dy;
	}

	struct DiffCopy
	{
		int diffIndex;
		int srcPane;
	};

	bool IsInConflictingLines(int diffIndex) const
	{
		if (m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_NONE)
			return false;
		const bool vertical = m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_VERTICAL;
		const Rect<int>& rc = m_diffInfos[diffIndex].rc;
		const int begin = (vertical ? rc.top : rc.left) * static_cast<int>(m_diffBlockSize);
		const int end = (vertical ? rc.bottom : rc.right) * static_cast<int>(m_diffBlockSize);
		return std::any_of(m_lineDiffInfos.cbegin(), m_lineDiffInfos.cend(), [begin, end](const LineDiffInfo& l)
			{ return l.op == OP_DIFF && (l.dend[0] != l.dend[1] || l.dend[1] != l.dend[2]) && begin <= l.dendmax && end > l.dbegin; });
	}

	void CopyDiffsInternal(const std::vector<DiffCopy>& copies, int dstPane, bool merge = false)
	{
		assert(m_temporarilyTransformed);
		const bool aligned = std::all_of(std::begin(m_offset), std::end(m_offset), [](auto& pt) { return pt.x == 0 && pt.y == 0; });
		// The positions of all differences refer to the destination image as it was when it was compared,
		// so it is enlarged once for all of them, and lines are inserted or deleted after the last pixel is copied.
		ExtendImage(copies, dstPane);
		for (const auto& copy : copies)
			CopyDiffPixels(copy.diffIndex, copy.srcPane, dstPane);
		if (aligned)
			InsertOrDeleteLines(copies, dstPane, merge);
	}

	/// Enlarges the destination image so that it holds all of the differences to be copied into it
	void ExtendImage(const std::vector<DiffCopy>& copies, int dstPane)
	{
		unsigned xmin = UINT_MAX, ymin = UINT_MAX, xmax = 0, ymax = 0;
		for (const auto& copy : copies)
		{
			const int srcPane = copy.srcPane;
			const Rect<int>& rc = m_diffInfos[copy.diffIndex].rc;
			const unsigned left   = (std::max)(rc.left   * m_diffBlockSize, m_offset[srcPane].x);
			const unsigned top    = (std::max)(rc.top    * m_diffBlockSize, m_offset[srcPane].y);
			const unsigned right  = (std::min)(rc.right  * m_diffBlockSize, m_imgPreprocessed[srcPane].width()  + m_offset[srcPane].x);
			const unsigned bottom = (std::min)(rc.bottom * m_diffBlockSize, m_imgPreprocessed[srcPane].height() + m_offset[srcPane].y);
			if (left >= right || top >= bottom)
				continue;
			xmin = (std::min)(xmin, left);
			ymin = (std::min)(ymin, top);
			xmax = (std::max)(xmax, right - 1);
			ymax = (std::max)(ymax, bottom - 1);
		}
		if (xmin > xmax || ymin > ymax)
			return;
		unsigned dsx = 0, dsy = 0, ox = 0, oy = 0;
		if (xmin < m_offset[dstPane].x)
			ox = m_offset[dstPane].x - xmin, dsx += ox;
		if (ymin < m_offset[dstPane].y)
			oy = m_offset[dstPane].y - ymin, dsy += oy;
		if (xmax >= m_imgPreprocessed[dstPane].width() + m_offset[dstPane].x)
			dsx += xmax - (m_imgPreprocessed[dstPane].width()  + m_offset[dstPane].x - 1);
		if (ymax >= m_imgPreprocessed[dstPane].height() + m_offset[dstPane].y)
			dsy += ymax - (m_imgPreprocessed[dstPane].height() + m_offset[dstPane].y - 1);
		if ((dsx > 0 || dsy > 0) && !IsImageScaled(dstPane))
		{
			// (a scaled image is not enlarged; only the pixels that map into it are copied)
			Image imgTemp = m_imgOrig32[dstPane];
			m_imgOrig32[dstPane].setSize(m_imgOrig32[dstPane].width() + dsx, m_imgOrig32[dstPane].height() + dsy);
			m_imgOrig32[dstPane].pasteSubImage(imgTemp, ox, oy);
			m_offset[dstPane].x -= ox;
			m_offset[dstPane].y -= oy;
			m_followOffset[dstPane].x -= ox;
			m_followOffset[dstPane].y -= oy;
		}
	}

	void CopyDiffPixels(int diffIndex, int srcPane, int dstPane)
	{
		const Rect<int>& rc = m_diffInfos[diffIndex].rc;

		// copy the pixels the source pane shows (its scaled image, if it is scaled) into the
		// original pixels of the destination that they stand for
		const Image& imgSrc = GetShownImage(srcPane);
		for (unsigned y = rc.top * m_diffBlockSize; y < rc.bottom * m_diffBlockSize; y += m_diffBlockSize)
		{
			for (unsigned x = rc.left * m_diffBlockSize; x < rc.right * m_diffBlockSize; x += m_diffBlockSize)
			{
				if (m_diff(x / m_diffBlockSize, y / m_diffBlockSize) == diffIndex + 1)
				{
					for (unsigned i = 0; i < m_diffBlockSize; ++i)
					{
						for (unsigned j = 0; j < m_diffBlockSize; ++j)
						{
							int ssx, ssy;
							if (ConvertToScaledPos(srcPane, x + j, y + i, ssx, ssy))
							{
								int sdx, sdy;
								bool inside = ConvertToScaledPos(dstPane, x + j, y + i, sdx, sdy, false);
								// an unscaled destination was enlarged above, so the positions right of or below
								// its previous size are copied too, except the ghost lines of
								// insertion/deletion detection; a scaled one is never enlarged
								bool extendsImage = !IsImageScaled(dstPane) && (
									x + j >= m_offset[dstPane].x + m_imgPreprocessed[dstPane].width() ||
									y + i >= m_offset[dstPane].y + m_imgPreprocessed[dstPane].height());
								bool ghostLine = false;
								if (!inside && extendsImage && m_insertionDeletionDetectionMode != INSERTION_DELETION_DETECTION_NONE)
								{
									const int pos = m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_VERTICAL
										? static_cast<int>(y + i) - static_cast<int>(m_offset[dstPane].y)
										: static_cast<int>(x + j) - static_cast<int>(m_offset[dstPane].x);
									ghostLine = std::any_of(m_lineDiffInfos.cbegin(), m_lineDiffInfos.cend(),
										[dstPane, pos](const LineDiffInfo& lineDiff)
										{
											return lineDiff.dend[dstPane] < pos && pos <= lineDiff.dendmax;
										});
								}
								if ((inside || extendsImage) && !ghostLine && sdx >= 0 && sdy >= 0 &&
									(IsImageScaled(dstPane) || (sdx < static_cast<int>(m_imgOrig32[dstPane].width()) &&
										sdy < static_cast<int>(m_imgOrig32[dstPane].height()))))
								{
									const unsigned char* pixel_src = &imgSrc.scanLine(ssy)[ssx * 4];
									int rdx0, rdy0, rdx1, rdy1;
									ScaledToRealPixels(dstPane, sdx, sdy, rdx0, rdy0, rdx1, rdy1);
									for (int rdy = rdy0; rdy < rdy1; ++rdy)
									{
										unsigned char* scanline_dst = m_imgOrig32[dstPane].scanLine(rdy);
										for (int rdx = rdx0; rdx < rdx1; ++rdx)
											memcpy(&scanline_dst[rdx * 4], pixel_src, 4);
									}
								}
							}
						}
					}
				}
			}
		}
	}

	/// Gives the destination image the lines (rows or columns) of the source image in each group of lines
	/// that differs, where the copied differences cover the whole group
	void InsertOrDeleteLines(const std::vector<DiffCopy>& copies, int dstPane, bool merge)
	{
		if (m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_NONE)
			return;
		// the line diff of scaled images is in scaled rows/columns, which cannot be inserted into the originals
		if (IsAnyImageScaled())
			return;
 		const bool vertical = m_insertionDeletionDetectionMode == INSERTION_DELETION_DETECTION_VERTICAL;
 		Image& imgDst = m_imgOrig32[dstPane];
 		// from the last group to the first, so that the positions of the groups still to come stay valid
 		for (auto it = m_lineDiffInfos.crbegin(); it != m_lineDiffInfos.crend(); ++it)
  		{
 			// several differences can lie in the same lines, side by side or one below the other
 			int srcPane = -1;
 			// when merging, the group of lines itself tells which image has changed
 			if (merge)
 			{
 				if (it->op == OP_1STONLY && dstPane == 1)
 					srcPane = 0;
 				else if (it->op == OP_3RDONLY && dstPane == 1)
 					srcPane = 2;
 				else if (it->op == OP_2NDONLY && dstPane != 1)
 					srcPane = 1;
 				else
 					continue;
 			}
 			int begin = INT_MAX;
 			int end = 0;
 			for (const auto& copy : copies)
  			{
 				const Rect<int>& rc = m_diffInfos[copy.diffIndex].rc;
 				const int rcBegin = (vertical ? rc.top : rc.left) * static_cast<int>(m_diffBlockSize);
 				const int rcEnd = (vertical ? rc.bottom : rc.right) * static_cast<int>(m_diffBlockSize);
 				if (rcBegin > it->dendmax || rcEnd <= it->dbegin)
 					continue;
 				if (srcPane == -1)
 					srcPane = copy.srcPane;
 				if (srcPane == copy.srcPane)
  				{
 					begin = (std::min)(begin, rcBegin);
 					end = (std::max)(end, rcEnd);
  				}
  			}
 			if (srcPane == -1 || begin > it->dbegin || end <= it->dend[srcPane])
 				continue;
 
 			const Image& imgSrc = m_imgOrig32[srcPane];
 			const int lines = it->end[srcPane] + 1 - it->begin[srcPane];
 			const int d = it->dend[srcPane] - it->dend[dstPane];
 			if (vertical)
  			{
 				if (d > 0)
  				{
 					InsertRows(dstPane, it->end[dstPane] + 1, d);
 					const unsigned width = (std::min)(imgSrc.width(), imgDst.width());
 					for (int i = 0; i < lines; ++i)
 						memcpy(imgDst.scanLine(it->begin[dstPane] + i), imgSrc.scanLine(it->begin[srcPane] + i), width * 4);
 				}
 				else if (d < 0)
 				{
 					DeleteRows(dstPane, it->end[dstPane] + 1 + d, -d);
 				}
 			}
 			else
 			{
 				if (d > 0)
 				{
 					InsertColumns(dstPane, it->end[dstPane] + 1, d);
 					const unsigned height = (std::min)(imgSrc.height(), imgDst.height());
 					for (unsigned y = 0; y < height; ++y)
 						memcpy(imgDst.scanLine(y) + it->begin[dstPane] * 4, imgSrc.scanLine(y) + it->begin[srcPane] * 4, lines * 4);
 				}
 				else if (d < 0)
 				{
 					DeleteColumns(dstPane, it->end[dstPane] + 1 + d, -d);
  				}
  			}
  		}
	}

private:
	bool m_bRO[3];
	UndoRecords m_undoRecords;
};

