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
#include "ArtCnnWeights.hpp"
#include <algorithm>
#include <atomic>
#include <cstring>
#include <exception>
#include <future>
#include <thread>
#include <vector>
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
#include <emmintrin.h>
#elif defined(_M_ARM64) || defined(__ARM_NEON)
#  if defined(_MSC_VER)
#    include <arm64_neon.h>
#  else
#    include <arm_neon.h>
#  endif
#endif

/**
 * @brief Enlarges an image x2 with ArtCNN C4F16, a very small neural network for drawings
 * (https://github.com/Artoriuz/ArtCNN).
 *
 * The network works on brightness only: seven convolutions of 3 x 3 pixels, the inner ones with
 * 16 values per pixel, and the last one gives the brightness of the 2 x 2 pixels that a pixel
 * becomes. Outside the image every value is 0. The image is computed in tiles that fit the
 * processor's cache, on all processors.
 */
class ArtCnn
{
public:
	/**
	 * @brief Gives doubled, which holds src enlarged x2 in another way, the brightness that the
	 * network computes from src. The colors and the alpha channel stay as they are.
	 * @return false if there is not enough memory or no thread can be started; doubled may then be
	 * changed in part.
	 */
	static bool SetBrightness(const Image& src, Image& doubled)
	{
		const int width = src.width(), height = src.height();
		if (width == 0 || height == 0 || static_cast<int>(doubled.width()) != width * 2 || static_cast<int>(doubled.height()) != height * 2)
			return false;
		const int columns = (width + TILE - 1) / TILE, rows = (height + TILE - 1) / TILE;
		std::atomic<int> next{ 0 };
		const auto work = [&]()
		{
			Buffers buf;
			for (int i; (i = next++) < columns * rows; )
			{
				const int x = i % columns * TILE, y = i / columns * TILE;
				ComputeTile(src, doubled, x, y, (std::min)(x + TILE, width), (std::min)(y + TILE, height), buf);
			}
		};
		try
		{
			GetWeights();
			const int count = (std::min)(columns * rows, (std::max)(1, static_cast<int>(std::thread::hardware_concurrency())));
			std::vector<std::future<void>> workers;
			for (int i = 0; i < count; ++i)
				workers.push_back(std::async(std::launch::async, work));
			for (std::future<void>& worker : workers)
				worker.get();
		}
		catch (const std::exception&)
		{
			return false;
		}
		return true;
	}

private:
	static constexpr int LAYERS = 7;
	static constexpr int CHANNELS = 16;
	static constexpr int TILE = 96;                   // width and height of a tile in source pixels
	static constexpr int STRIDE = TILE + 2 * LAYERS;  // every layer needs one more pixel around the tile

	// Four values computed at once
#if defined(_M_X64) || defined(_M_IX86) || defined(__SSE2__)
	typedef __m128 Vec;
	static Vec Load(const float *p) { return _mm_loadu_ps(p); }
	static void Store(float *p, Vec v) { _mm_storeu_ps(p, v); }
	static Vec Fill(float f) { return _mm_set1_ps(f); }
	static Vec MulAdd(Vec a, Vec b, Vec c) { return _mm_add_ps(_mm_mul_ps(a, b), c); }
	static Vec Max(Vec a, Vec b) { return _mm_max_ps(a, b); }
#elif defined(_M_ARM64) || defined(__ARM_NEON)
	typedef float32x4_t Vec;
	static Vec Load(const float *p) { return vld1q_f32(p); }
	static void Store(float *p, Vec v) { vst1q_f32(p, v); }
	static Vec Fill(float f) { return vdupq_n_f32(f); }
	static Vec MulAdd(Vec a, Vec b, Vec c) { return vmlaq_f32(c, a, b); }
	static Vec Max(Vec a, Vec b) { return vmaxq_f32(a, b); }
#else
	struct Vec { float f[4]; };
	static Vec Load(const float *p) { return { { p[0], p[1], p[2], p[3] } }; }
	static void Store(float *p, const Vec& v) { memcpy(p, v.f, sizeof(v.f)); }
	static Vec Fill(float f) { return { { f, f, f, f } }; }
	static Vec MulAdd(const Vec& a, const Vec& b, Vec c) { for (int i = 0; i < 4; ++i) c.f[i] += a.f[i] * b.f[i]; return c; }
	static Vec Max(Vec a, const Vec& b) { for (int i = 0; i < 4; ++i) a.f[i] = (std::max)(a.f[i], b.f[i]); return a; }
#endif

	struct Buffers
	{
		std::vector<float> brightness = std::vector<float>(STRIDE * STRIDE);
		std::vector<float> first = std::vector<float>(STRIDE * STRIDE * CHANNELS);
		std::vector<float> a = std::vector<float>(STRIDE * STRIDE * CHANNELS);
		std::vector<float> b = std::vector<float>(STRIDE * STRIDE * CHANNELS);
		std::vector<float> result = std::vector<float>(STRIDE * STRIDE * 4);
	};

	struct Layer
	{
		int inputs, outputs;
		const float *biases, *weights;
	};

	struct Weights
	{
		std::vector<float> values;
		Layer layers[LAYERS];
		Weights()
		{
			for (short w : ArtCnnWeights)
				values.push_back(w / 4096.f);
			const float *p = values.data();
			for (int i = 0; i < LAYERS; ++i)
			{
				Layer& layer = layers[i];
				layer.inputs = (i == 0) ? 1 : CHANNELS;
				layer.outputs = (i == LAYERS - 1) ? 4 : CHANNELS;
				layer.biases = p;
				layer.weights = p + layer.outputs;
				p = layer.weights + 9 * layer.inputs * layer.outputs;
			}
		}
	};

	static const Weights& GetWeights()
	{
		static const Weights weights;
		return weights;
	}

	static float GetBrightness(const unsigned char *pixel)
	{
		return 0.2126f * pixel[FI_RGBA_RED] + 0.7152f * pixel[FI_RGBA_GREEN] + 0.0722f * pixel[FI_RGBA_BLUE];
	}

	/**
	 * @brief Computes the outputs [first, first + 4 * VECS) of a layer for PIXELS pixels in a row.
	 * src points at the pixel to the upper left of the first one.
	 */
	template<int PIXELS, int VECS>
	static void Convolve(const Layer& layer, int first, bool relu, const float *src, float *dst)
	{
		Vec sum[PIXELS][VECS];
		for (int i = 0; i < PIXELS; ++i)
			for (int v = 0; v < VECS; ++v)
				sum[i][v] = Load(layer.biases + first + v * 4);
		const float *weights = layer.weights + first;
		for (int row = 0; row < 3; ++row, src += STRIDE * layer.inputs)
		{
			for (int input = 0; input < 3 * layer.inputs; ++input, weights += layer.outputs)
			{
				Vec w[VECS];
				for (int v = 0; v < VECS; ++v)
					w[v] = Load(weights + v * 4);
				for (int i = 0; i < PIXELS; ++i)
				{
					const Vec value = Fill(src[input + i * layer.inputs]);
					for (int v = 0; v < VECS; ++v)
						sum[i][v] = MulAdd(value, w[v], sum[i][v]);
				}
			}
		}
		for (int i = 0; i < PIXELS; ++i)
			for (int v = 0; v < VECS; ++v)
				Store(dst + i * layer.outputs + first + v * 4, relu ? Max(sum[i][v], Fill(0.f)) : sum[i][v]);
	}

	template<int VECS>
	static void ConvolveRow(const Layer& layer, bool relu, const float *src, float *dst, int count)
	{
		for (int first = 0; first < layer.outputs; first += VECS * 4)
		{
			int x = 0;
			for (; x + 6 <= count; x += 6)
				Convolve<6, VECS>(layer, first, relu, src + x * layer.inputs, dst + x * layer.outputs);
			for (; x < count; ++x)
				Convolve<1, VECS>(layer, first, relu, src + x * layer.inputs, dst + x * layer.outputs);
		}
	}

	/**
	 * @brief Computes the source pixels [x0, x1) x [y0, y1) and writes them to doubled.
	 */
	static void ComputeTile(const Image& src, Image& doubled, int x0, int y0, int x1, int y1, Buffers& buf)
	{
		const int width = src.width(), height = src.height();
		// position in the buffers of the source pixel (x, y)
		const auto pos = [=](int x, int y) { return static_cast<size_t>(y - y0 + LAYERS) * STRIDE + (x - x0 + LAYERS); };

		// Only pixels inside the image are written below: the ones around it must be 0
		for (std::vector<float> *v : { &buf.brightness, &buf.first, &buf.a, &buf.b })
			std::fill(v->begin(), v->end(), 0.f);
		for (int y = (std::max)(0, y0 - LAYERS); y < (std::min)(height, y1 + LAYERS); ++y)
		{
			const int left = (std::max)(0, x0 - LAYERS), right = (std::min)(width, x1 + LAYERS);
			const unsigned char *s = src.scanLine(y) + left * 4;
			float *d = &buf.brightness[pos(left, y)];
			for (int x = left; x < right; ++x, s += 4)
				*d++ = GetBrightness(s) / 255.f;
		}

		const float *in[LAYERS] = { buf.brightness.data(), buf.first.data(), buf.a.data(), buf.b.data(), buf.a.data(), buf.b.data(), buf.a.data() };
		float *out[LAYERS] = { buf.first.data(), buf.a.data(), buf.b.data(), buf.a.data(), buf.b.data(), buf.a.data(), buf.result.data() };
		for (int i = 0; i < LAYERS; ++i)
		{
			const Layer& layer = GetWeights().layers[i];
			if (i == LAYERS - 1)
			{
				// the last layer gets the sum of what the first one and the one before gave
				for (size_t j = 0; j < buf.a.size(); ++j)
					buf.a[j] += buf.first[j];
			}
			const int margin = LAYERS - 1 - i;
			const int left = (std::max)(0, x0 - margin), right = (std::min)(width, x1 + margin);
			for (int y = (std::max)(0, y0 - margin); y < (std::min)(height, y1 + margin); ++y)
			{
				const float *s = in[i] + pos(left - 1, y - 1) * layer.inputs;
				float *d = out[i] + pos(left, y) * layer.outputs;
				if (layer.outputs == CHANNELS)
					ConvolveRow<2>(layer, i >= 1 && i <= 4, s, d, right - left);
				else
					ConvolveRow<1>(layer, false, s, d, right - left);
			}
		}

		for (int y = y0; y < y1; ++y)
		{
			for (int row = 0; row < 2; ++row)
			{
				const float *s = &buf.result[pos(x0, y) * 4 + row * 2];
				unsigned char *d = doubled.scanLine(y * 2 + row) + x0 * 2 * 4;
				for (int x = x0; x < x1; ++x, s += 4)
				{
					for (int column = 0; column < 2; ++column, d += 4)
					{
						const float change = (std::min)((std::max)(s[column], 0.f), 1.f) * 255.f - GetBrightness(d);
						for (int c : { FI_RGBA_RED, FI_RGBA_GREEN, FI_RGBA_BLUE })
							d[c] = static_cast<unsigned char>((std::min)((std::max)(d[c] + change + 0.5f, 0.f), 255.f));
					}
				}
			}
		}
	}
};
