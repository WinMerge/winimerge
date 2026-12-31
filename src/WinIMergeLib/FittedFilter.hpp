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
#include <cstdint>
#include <future>
#include <thread>
#include <vector>

/**
 * @brief Works out the filter that a reduced copy of an image was made with, from the two images,
 * and resizes with it.
 *
 * Nearly every program computes a pixel of the copy as a weighted sum of pixels of the source, first
 * along one axis and then along the other, and the weight depends only on the distance between the
 * source pixel and the center of the copy's pixel. So the filter is one curve per axis. Every pixel
 * of the copy gives a linear equation for it, far more than are needed, and least squares solves
 * them, for one axis and the other in turn. A curve has some fifty points for an axis, so it cannot
 * hide a change in a part of the image.
 *
 * Programs differ in more than the curve, and each of these ways is tried: see Method.
 */
class FittedFilter
{
public:
	/**
	 * @brief Finds the filter that turns src into ref best. Both are 32-bit images.
	 * @return false if there is nothing to find it from
	 */
	bool Fit(const Image& src, const Image& ref)
	{
		if (src.width() < MIN_SIZE || src.height() < MIN_SIZE || ref.width() < MIN_SIZE || ref.height() < MIN_SIZE)
			return false;
		const Problem problem(src, ref);
		std::vector<Solution> solutions;
		for (const Method& method : { Method{ false, false, false, ONE_PASS }, Method{ true, false, false, ONE_PASS },
			Method{ false, true, false, ONE_PASS }, Method{ false, false, true, ONE_PASS } })
			solutions.push_back(Start(problem, method));
		m_solution = Best(problem, solutions);
		if (m_solution.error > ROUNDING_ERROR && m_solution.error < HUGE_VAL)
		{
			// Now that the curves are nearly known, find out what happens between the passes
			solutions.assign(3, m_solution);
			solutions[1].method.passes = COLUMNS_FIRST;
			solutions[2].method.passes = ROWS_FIRST;
			m_solution = Best(problem, solutions);
		}
		return m_solution.error < HUGE_VAL;
	}

	/**
	 * @brief Resizes a 32-bit image with the filter found.
	 */
	bool Resize(const Image& src, Image& dst, unsigned width, unsigned height) const
	{
		if (m_solution.error == HUGE_VAL || src.width() < MIN_SIZE || src.height() < MIN_SIZE || width < MIN_SIZE || height < MIN_SIZE)
			return false;
		const Method& method = m_solution.method;
		const Taps tx = MakeTaps(m_solution.x, MakeReach(m_solution.x, AllPixels(width), src.width(), width, method.cornerToCorner));
		const Taps ty = MakeTaps(m_solution.y, MakeReach(m_solution.y, AllPixels(height), src.height(), height, method.cornerToCorner));
		float table[256];
		for (int i = 0; i < 256; ++i)
			table[i] = method.linearLight ? ToLight(static_cast<float>(i)) : static_cast<float>(i);
		if (!dst.setSize(width, height))
			return false;
		if (method.passes == ROWS_FIRST)
		{
			Image between;
			if (!between.setSize(width, src.height()))
				return false;
			ForAllRows(src.height(), [&](unsigned y)
			{
				std::vector<float> row(static_cast<size_t>(src.width()) * 4);
				const unsigned char *s = src.scanLine(y);
				std::copy(s, s + row.size(), row.begin());
				FilterRow(row, tx, between.scanLine(y), false);
			});
			ForAllRows(height, [&](unsigned y)
			{
				const std::vector<float> row = FilterColumns(between, ty, y, table);
				unsigned char *d = dst.scanLine(y);
				for (size_t i = 0; i < row.size(); ++i)
					d[i] = ToByte(row[i]);
			});
			return true;
		}
		ForAllRows(height, [&](unsigned y)
		{
			std::vector<float> row = FilterColumns(src, ty, y, table);
			if (method.passes == COLUMNS_FIRST)
				for (float& v : row)
					v = ToByte(v);
			FilterRow(row, tx, dst.scanLine(y), method.linearLight);
		});
		return true;
	}

private:
	static constexpr unsigned MIN_SIZE = 16;
	static constexpr int LINES = 64;            // rows and columns of the copy that are used for an axis
	static constexpr int MAX_LENGTH = 1024;     // pixels that are used of each of them
	static constexpr int ROUNDS = 5;
	static constexpr double ROUNDING_ERROR = 0.3;   // the mean error of a copy that is explained fully
	static constexpr float UNKNOWN = -1e6f;

	enum Passes
	{
		ONE_PASS,          // the values between the two passes are kept as they are
		COLUMNS_FIRST,     // the first pass gives 8-bit values: what is below 0 or above 255 is lost
		ROWS_FIRST
	};

	struct Method
	{
		bool narrow;            // the curve spans a few pixels of the source, however much it is reduced
		bool linearLight;       // amounts of light are averaged, not sRGB values
		bool cornerToCorner;    // the outermost pixels of the copy lie on those of the source (IrfanView)
		Passes passes;
	};

	// Straight lines between equidistant points
	struct Curve
	{
		double radius = 0.0;    // in source pixels
		double step = 1.0;      // the distance between two points
		std::vector<float> values;
	};

	struct Solution
	{
		Method method = {};
		Curve x, y;
		double error = HUGE_VAL;
	};

	template <class T> struct Plane
	{
		int width = 0, height = 0;
		std::vector<T> values;
		Plane() {}
		Plane(int w, int h) : width(w), height(h), values(static_cast<size_t>(w) * h) {}
		T *Row(int y) { return values.data() + static_cast<size_t>(y) * width; }
		const T *Row(int y) const { return values.data() + static_cast<size_t>(y) * width; }
	};

	// For every pixel of the copy, the source pixels in reach and where each lies on the curve
	struct Reach
	{
		int count = 0;
		std::vector<int> index;       // of the source pixel
		std::vector<int> point;       // the point of the curve before it, -1 if it is out of reach
		std::vector<float> part;      // how far it is towards the next one
	};

	// For every pixel of the copy, the source pixels in reach and their weights
	struct Taps
	{
		int count = 0;
		std::vector<int> index;
		std::vector<float> weight;
		int Size() const { return static_cast<int>(index.size() / count); }
	};

	/**
	 * @brief What the curves are fitted to. Programs filter all channels alike, so green is enough.
	 */
	struct Problem
	{
		Plane<unsigned char> src, srcTurned;    // turned: rows and columns are swapped
		int width, height;                      // of the copy
		std::vector<int> rows, otherRows, columns;    // of the copy: `otherRows` judge the result
		std::vector<int> longRow, longColumn;   // the pixels that are used of each row and column
		Plane<unsigned char> refRows, refOtherRows, refColumns;

		Problem(const Image& image, const Image& ref) : width(ref.width()), height(ref.height())
		{
			rows = SomePixels(height, LINES, 0.25);
			otherRows = SomePixels(height, LINES, 0.75);
			columns = SomePixels(width, LINES, 0.25);
			longRow = SomePixels(width, MAX_LENGTH, 0.5);
			longColumn = SomePixels(height, MAX_LENGTH, 0.5);
			src = Pick(image, AllPixels(image.width()), AllPixels(image.height()), false);
			srcTurned = Pick(image, AllPixels(image.width()), AllPixels(image.height()), true);
			refRows = Pick(ref, longRow, rows, false);
			refOtherRows = Pick(ref, longRow, otherRows, false);
			refColumns = Pick(ref, columns, longColumn, true);
		}

		static Plane<unsigned char> Pick(const Image& image, const std::vector<int>& xs, const std::vector<int>& ys, bool turned)
		{
			const int w = static_cast<int>(xs.size()), h = static_cast<int>(ys.size());
			Plane<unsigned char> plane(turned ? h : w, turned ? w : h);
			for (int y = 0; y < h; ++y)
			{
				const unsigned char *s = image.scanLine(ys[y]) + FI_RGBA_GREEN;
				for (int x = 0; x < w; ++x)
					(turned ? plane.Row(x)[y] : plane.Row(y)[x]) = s[xs[x] * 4];
			}
			return plane;
		}
	};

	static float ToLight(float v)
	{
		const double s = v / 255.0;
		return static_cast<float>(255.0 * (s <= 0.04045 ? s / 12.92 : std::pow((s + 0.055) / 1.055, 2.4)));
	}

	static float FromLight(float v)
	{
		const double s = Clamp(v) / 255.0;
		return static_cast<float>(255.0 * (s <= 0.0031308 ? s * 12.92 : 1.055 * std::pow(s, 1 / 2.4) - 0.055));
	}

	static float Clamp(float v)
	{
		return (std::min)((std::max)(v, 0.f), 255.f);
	}

	static unsigned char ToByte(float v)
	{
		return static_cast<unsigned char>(Clamp(v + 0.5f));
	}

	template <class F> static void ForAllRows(unsigned height, F f)
	{
		const unsigned count = (std::max)(1u, (std::min)(std::thread::hardware_concurrency(), height / 16));
		std::vector<std::future<void>> tasks;
		for (unsigned i = 0; i < count; ++i)
		{
			const unsigned from = static_cast<unsigned>(static_cast<std::uint64_t>(height) * i / count);
			const unsigned to = static_cast<unsigned>(static_cast<std::uint64_t>(height) * (i + 1) / count);
			tasks.push_back(std::async(std::launch::async, [&f, from, to] { for (unsigned y = from; y < to; ++y) f(y); }));
		}
		for (std::future<void>& task : tasks)
			task.get();
	}

	static std::vector<int> AllPixels(int size)
	{
		return SomePixels(size, size, 0.0);
	}

	/**
	 * @brief Up to `count` pixels spread evenly over `size`; `shift` (0 to 1) says where they start.
	 */
	static std::vector<int> SomePixels(int size, int count, double shift)
	{
		count = (std::min)(count, size);
		std::vector<int> pixels(count);
		for (int i = 0; i < count; ++i)
			pixels[i] = static_cast<int>((i + shift) * size / count);
		return pixels;
	}

	static Reach MakeReach(const Curve& curve, const std::vector<int>& pixels, int srcSize, int dstSize, bool cornerToCorner)
	{
		Reach r;
		r.count = static_cast<int>(std::floor(2 * curve.radius)) + 1;
		const int points = static_cast<int>(curve.values.size());
		for (int i : pixels)
		{
			const double center = cornerToCorner ? static_cast<double>(i) * (srcSize - 1) / (dstSize - 1) : (i + 0.5) * srcSize / dstSize - 0.5;
			const int first = static_cast<int>(std::ceil(center - curve.radius));
			for (int k = first; k < first + r.count; ++k)
			{
				const double pos = (k - center + curve.radius) / curve.step;
				const int point = static_cast<int>(std::floor(pos));
				r.index.push_back((std::min)((std::max)(k, 0), srcSize - 1));
				r.point.push_back(point >= 0 && point < points - 1 ? point : -1);
				r.part.push_back(static_cast<float>(pos - point));
			}
		}
		return r;
	}

	static Taps MakeTaps(const Curve& curve, const Reach& r)
	{
		Taps taps;
		taps.count = r.count;
		taps.index = r.index;
		taps.weight.resize(r.index.size());
		for (size_t i = 0; i < r.index.size(); i += r.count)
		{
			float sum = 0;
			for (size_t k = i; k < i + r.count; ++k)
			{
				const int point = r.point[k];
				taps.weight[k] = point < 0 ? 0 : curve.values[point] * (1 - r.part[k]) + curve.values[point + 1] * r.part[k];
				sum += taps.weight[k];
			}
			for (size_t k = i; k < i + r.count && sum != 0; ++k)
				taps.weight[k] /= sum;
		}
		return taps;
	}

	/**
	 * @brief Filters along columns: gives one row for each pixel that the taps are for.
	 */
	template <class T, class F> static Plane<float> FilterDown(const Plane<T>& src, const Taps& taps, F value)
	{
		Plane<float> out(src.width, taps.Size());
		for (int y = 0; y < out.height; ++y)
		{
			float *d = out.Row(y);
			for (int k = y * taps.count; k < (y + 1) * taps.count; ++k)
			{
				const float weight = taps.weight[k];
				if (weight == 0)
					continue;
				const T *s = src.Row(taps.index[k]);
				for (int x = 0; x < out.width; ++x)
					d[x] += weight * value(s[x]);
			}
		}
		return out;
	}

	/**
	 * @brief Filters along rows: gives one column for each pixel that the taps are for.
	 */
	template <class T, class F> static Plane<float> FilterAcross(const Plane<T>& src, const Taps& taps, F value)
	{
		Plane<float> out(taps.Size(), src.height);
		std::vector<float> row(src.width);
		for (int y = 0; y < out.height; ++y)
		{
			std::transform(src.Row(y), src.Row(y) + src.width, row.begin(), value);
			float *d = out.Row(y);
			for (int x = 0, i = 0; x < out.width; ++x)
				for (int k = 0; k < taps.count; ++k, ++i)
					d[x] += taps.weight[i] * row[taps.index[i]];
		}
		return out;
	}

	/**
	 * @brief Filters along rows, then `between` is applied, then along columns.
	 */
	template <class F, class G> static Plane<float> FilterAcrossDown(const Plane<unsigned char>& src, const Taps& across, const Taps& down, F value, G between)
	{
		// Only the rows that the second pass reads
		std::vector<int> place(src.height, -1);
		Taps second = down;
		int count = 0;
		for (int& index : second.index)
		{
			if (place[index] < 0)
				place[index] = count++;
			index = place[index];
		}
		Plane<unsigned char> used(src.width, count);
		for (int y = 0; y < src.height; ++y)
			if (place[y] >= 0)
				std::copy(src.Row(y), src.Row(y) + src.width, used.Row(place[y]));
		return FilterDown(FilterAcross(used, across, value), second, between);
	}

	/**
	 * @brief Finds the curve that turns the rows of `src` into those of `ref`, apart from the pixels
	 * marked UNKNOWN. The previous curve tells which pixels are different for another reason: they do
	 * not count either.
	 * @param strict true if the previous curve is nearly right, so that it can tell small changes too
	 */
	static void Solve(const Plane<float>& src, const Plane<float>& ref, const Reach& r, Curve& curve, bool strict)
	{
		const int n = static_cast<int>(curve.values.size());
		std::vector<double> a(static_cast<size_t>(n) * n), b(n);
		std::vector<float> rowA(a.size()), rowB(n), d(n);
		const auto add = [&](float target, float weight)
		{
			for (int i = 0; i < n; ++i)
			{
				const float v = d[i] * weight;
				if (v == 0)
					continue;
				float *line = rowA.data() + static_cast<size_t>(i) * n;
				for (int j = i; j < n; ++j)
					line[j] += v * d[j];
				rowB[i] += v * target;
			}
		};
		const auto flush = [&]
		{
			for (size_t i = 0; i < a.size(); ++i)
				a[i] += rowA[i];
			for (int i = 0; i < n; ++i)
				b[i] += rowB[i];
			std::fill(rowA.begin(), rowA.end(), 0.f);
			std::fill(rowB.begin(), rowB.end(), 0.f);
		};
		const Plane<float> guess = FilterAcross(src, MakeTaps(curve, r), [](float v) { return v; });
		float limit = -UNKNOWN;
		for (int i = 0; i < (strict ? 5 : 1); ++i)
		{
			double missed = 0;
			size_t known = 0;
			for (size_t k = 0; k < guess.values.size(); ++k)
			{
				const float miss = std::abs(guess.values[k] - ref.values[k]);
				if (ref.values[k] == UNKNOWN || miss > limit)
					continue;
				missed += miss;
				++known;
			}
			if (known == 0)
				return;
			limit = static_cast<float>(4 * missed / known) + 2.f;
		}
		for (int y = 0; y < ref.height; ++y)
		{
			const float *s = src.Row(y), *t = ref.Row(y), *g = guess.Row(y);
			for (int x = 0; x < ref.width; ++x)
			{
				if (t[x] == UNKNOWN || std::abs(g[x] - t[x]) > limit)
					continue;
				// The weights around a pixel add up to 1, so only what differs from the pixel in
				// the middle matters
				const size_t from = static_cast<size_t>(x) * r.count;
				const float base = s[r.index[from + r.count / 2]];
				std::fill(d.begin(), d.end(), 0.f);
				float energy = 0;
				for (size_t k = from; k < from + r.count; ++k)
				{
					const int point = r.point[k];
					if (point < 0)
						continue;
					const float v = s[r.index[k]] - base;
					energy += v * v;
					d[point] += v * (1 - r.part[k]);
					d[point + 1] += v * r.part[k];
				}
				if (energy >= 1.f)
					add(t[x] - base, 1.f);
			}
			flush();
		}
		double trace = 0;
		for (int i = 0; i < n; ++i)
			trace += a[static_cast<size_t>(i) * n + i];
		if (trace <= 0)
			return;
		const size_t pixels = r.index.size() / r.count;
		for (size_t x = 0; x < pixels; ++x)
		{
			std::fill(d.begin(), d.end(), 0.f);
			for (size_t k = x * r.count; k < (x + 1) * r.count; ++k)
			{
				if (r.point[k] < 0)
					continue;
				d[r.point[k]] += 1 - r.part[k];
				d[r.point[k] + 1] += r.part[k];
			}
			add(1.f, static_cast<float>(trace / pixels));
			flush();
		}
		// What the pixels leave open is settled by a weak pull towards a smooth curve
		const double smooth = trace / n * 1e-5;
		static const double bend[3] = { 1, -2, 1 };
		for (int i = 0; i < n; ++i)
		{
			a[static_cast<size_t>(i) * n + i] += smooth * 1e-3;
			for (int j = 0; j < 3 && i + 2 < n; ++j)
				for (int k = j; k < 3; ++k)
					a[static_cast<size_t>(i + j) * n + i + k] += smooth * bend[j] * bend[k];
		}
		SolveSymmetric(a, b, n);
		std::copy(b.begin(), b.end(), curve.values.begin());
	}

	/**
	 * @brief Solves a x = b by Cholesky decomposition: a is symmetric and positive definite, and its
	 * upper half is given. b becomes x.
	 */
	static void SolveSymmetric(std::vector<double>& a, std::vector<double>& b, int n)
	{
		const auto at = [&](int i, int j) -> double& { return a[static_cast<size_t>(i) * n + j]; };
		for (int i = 0; i < n; ++i)
		{
			for (int k = 0; k < i; ++k)
				for (int j = i; j < n; ++j)
					at(i, j) -= at(k, i) * at(k, j);
			const double pivot = std::sqrt((std::max)(at(i, i), 1e-30));
			for (int j = i; j < n; ++j)
				at(i, j) /= pivot;
		}
		for (int i = 0; i < n; ++i)
		{
			for (int k = 0; k < i; ++k)
				b[i] -= at(k, i) * b[k];
			b[i] /= at(i, i);
		}
		for (int i = n - 1; i >= 0; --i)
		{
			for (int k = i + 1; k < n; ++k)
				b[i] -= at(i, k) * b[k];
			b[i] /= at(i, i);
		}
	}

	/**
	 * @brief Tents to start from. Both curves have the same number of points, at the same distances
	 * in pixels of the copy (or, for narrow ones, of the source).
	 */
	static Solution Start(const Problem& p, const Method& method)
	{
		const double wideX = method.narrow ? 1.0 : (std::max)(static_cast<double>(p.src.width) / p.width, 1.0);
		const double wideY = method.narrow ? 1.0 : (std::max)(static_cast<double>(p.src.height) / p.height, 1.0);
		const int side = 24 + static_cast<int>(std::ceil(8 / (std::min)(wideX, wideY)));
		Solution s;
		s.method = method;
		for (int i = -side; i <= side; ++i)
			s.x.values.push_back((std::max)(0.f, 1 - std::abs(i) / 8.f));
		s.y.values = s.x.values;
		s.x.step = wideX / 8;
		s.y.step = wideY / 8;
		s.x.radius = side * s.x.step;
		s.y.radius = side * s.y.step;
		return s;
	}

	static Solution Best(const Problem& problem, std::vector<Solution>& solutions)
	{
		std::vector<std::future<void>> tasks;
		for (Solution& s : solutions)
			tasks.push_back(std::async(std::launch::async, [&problem, &s] { Improve(problem, s); }));
		for (std::future<void>& task : tasks)
			task.get();
		return *std::min_element(solutions.begin(), solutions.end(), [](const Solution& a, const Solution& b) { return a.error < b.error; });
	}

	/**
	 * @brief Fits the two curves in turn, and measures how far the result is from the copy.
	 */
	static void Improve(const Problem& p, Solution& s)
	{
		const Method& m = s.method;
		float table[256];
		for (int i = 0; i < 256; ++i)
			table[i] = m.linearLight ? ToLight(static_cast<float>(i)) : static_cast<float>(i);
		const auto value = [&table](unsigned char v) { return table[v]; };
		const auto same = [](float v) { return v; };
		const auto lost = [](float v) { return v - Clamp(v); };
		const auto reach = [&](const Curve& curve, const std::vector<int>& pixels, bool x)
		{
			return x ? MakeReach(curve, pixels, p.src.width, p.width, m.cornerToCorner) : MakeReach(curve, pixels, p.src.height, p.height, m.cornerToCorner);
		};
		const Reach longX = reach(s.x, p.longRow, true), longY = reach(s.y, p.longColumn, false);
		const Reach someX = reach(s.x, p.columns, true), someY = reach(s.y, p.rows, false);
		// One axis: `other` runs across the lines that `curve` is fitted on. What the first pass cut
		// off is taken from its result when `other` is that pass, and put back into the copy when
		// `curve` is.
		const auto solve = [&](const Plane<unsigned char>& src, const Plane<unsigned char>& ref, const Curve& other, const Reach& otherReach,
			Curve& curve, const Reach& r, Passes otherFirst, Passes curveFirst, bool strict)
		{
			const Taps otherTaps = MakeTaps(other, otherReach);
			Plane<float> lines = FilterDown(src, otherTaps, value);
			Plane<float> target(ref.width, ref.height);
			// Black and white may be cut off
			std::transform(ref.values.begin(), ref.values.end(), target.values.begin(),
				[&](unsigned char v) { return v < 2 || v > 253 ? UNKNOWN : value(v); });
			if (m.passes == otherFirst)
				std::transform(lines.values.begin(), lines.values.end(), lines.values.begin(), Clamp);
			if (m.passes == curveFirst)
			{
				const Plane<float> back = FilterAcrossDown(src, MakeTaps(curve, r), otherTaps, value, lost);
				for (size_t i = 0; i < back.values.size(); ++i)
					if (target.values[i] != UNKNOWN)
						target.values[i] += back.values[i];
			}
			Solve(lines, target, r, curve, strict);
		};
		for (int i = 0; i < ROUNDS; ++i)
		{
			// Most programs use one filter for both axes, so what one axis gives helps the other
			// at first. The last rounds fit each on its own.
			solve(p.src, p.refRows, s.y, someY, s.x, longX, COLUMNS_FIRST, ROWS_FIRST, i > 2);
			if (i < ROUNDS - 1)
				s.y.values = s.x.values;
			solve(p.srcTurned, p.refColumns, s.x, someX, s.y, longY, ROWS_FIRST, COLUMNS_FIRST, i > 2);
			if (i < ROUNDS - 2)
				s.x.values = s.y.values;
		}
		// Judged on rows that were not used. A large miss counts as a small one: there the images
		// differ, whatever the filter.
		const Taps tx = MakeTaps(s.x, longX), ty = MakeTaps(s.y, reach(s.y, p.otherRows, false));
		const Plane<float> made = m.passes == ROWS_FIRST ? FilterAcrossDown(p.src, tx, ty, value, Clamp)
			: m.passes == COLUMNS_FIRST ? FilterAcross(FilterDown(p.src, ty, value), tx, Clamp)
			: FilterAcross(FilterDown(p.src, ty, value), tx, same);
		double sum = 0;
		for (size_t i = 0; i < made.values.size(); ++i)
			sum += (std::min)(std::abs((m.linearLight ? FromLight(made.values[i]) : Clamp(made.values[i])) - p.refOtherRows.values[i]), 32.f);
		s.error = sum == sum ? sum / made.values.size() : HUGE_VAL;
	}

	/**
	 * @brief One row of the image filtered along its columns, 4 values per pixel.
	 */
	static std::vector<float> FilterColumns(const Image& src, const Taps& taps, unsigned y, const float *table)
	{
		std::vector<float> row(static_cast<size_t>(src.width()) * 4);
		for (size_t k = static_cast<size_t>(y) * taps.count; k < (static_cast<size_t>(y) + 1) * taps.count; ++k)
		{
			const float weight = taps.weight[k];
			if (weight == 0)
				continue;
			const unsigned char *s = src.scanLine(taps.index[k]);
			for (size_t i = 0; i < row.size(); i += 4)
			{
				for (size_t c = i; c < i + 3; ++c)
					row[c] += weight * table[s[c]];
				row[i + 3] += weight * s[i + 3];
			}
		}
		return row;
	}

	static void FilterRow(const std::vector<float>& row, const Taps& taps, unsigned char *d, bool linearLight)
	{
		for (size_t i = 0; i < taps.index.size(); i += taps.count, d += 4)
		{
			float sum[4] = {};
			for (size_t k = i; k < i + taps.count; ++k)
			{
				const float *s = &row[static_cast<size_t>(taps.index[k]) * 4];
				for (int c = 0; c < 4; ++c)
					sum[c] += taps.weight[k] * s[c];
			}
			for (int c = 0; c < 4; ++c)
				d[c] = ToByte(linearLight && c < 3 ? FromLight(sum[c]) : sum[c]);
		}
	}

	Solution m_solution;
};
