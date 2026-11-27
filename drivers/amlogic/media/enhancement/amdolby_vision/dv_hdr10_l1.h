/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Real-time high-precision HDR10 dynamic L1 analyzer and Profile 8.1 RPU
 * synthesizer for Amlogic Dolby Vision (dovi5 / dovi).
 *
 * Shared between Linux kernel (amdolby_vision) and host unit tests.
 */
#ifndef _DV_HDR10_L1_H_
#define _DV_HDR10_L1_H_

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/string.h>
#include <linux/kernel.h>
#else
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#ifndef u8
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
#endif
#endif

#define DV_HDR10_L1_HIST_BINS      1024
#define DV_HDR10_L1_MIN_HIST_BINS  1024
#define DV_HDR10_L1_SIG_BINS       64
#define DV_HDR10_L1_RPU_MAX_BYTES  256

typedef void (*dv_hdr10_l1_scan_fn)(
	const u8 *y_plane, const u8 *uv_plane,
	u32 y_stride, u32 uv_stride,
	u32 x0, u32 x1, u32 y0, u32 y1,
	bool full_range, bool uv_is_nv12, s32 y_bias_q10,
	u32 *hist_max, u32 *hist_min,
	u64 *sum_max_pq_out, u16 *abs_max_out, u16 *abs_min_out);

struct dv_hdr10_l1_frame_stats {
	u16 min_pq;
	u16 avg_pq;
	u16 max_pq;
	u16 raw_min_pq;
	u16 raw_avg_pq;
	u16 raw_max_pq;
	u16 active_left;
	u16 active_right;
	u16 active_top;
	u16 active_bottom;
	u16 dw_width;
	u16 dw_height;
	u16 src_width;
	u16 src_height;
	u16 hist_diff;
	u8 scene_cut;
	u8 valid;
	u8 full_range;
	u8 used_neon;
	u32 analyze_us;
	u8 sample_y[8];
	u8 sample_uv[8];
};

struct dv_hdr10_l1_crop_state {
	bool initialized;
	u16 left;
	u16 right;
	u16 top;
	u16 bottom;
	u16 cand_left;
	u16 cand_right;
	u16 cand_top;
	u16 cand_bottom;
	u16 shrink_count;
	u16 last_w;
	u16 last_h;
};

struct dv_hdr10_l1_smoother {
	bool initialized;
	u16 min_pq;
	u16 avg_pq;
	u16 max_pq;
	u16 prev_sig[DV_HDR10_L1_SIG_BINS];
	u32 scene_cuts;
};

struct dv_hdr10_l1_rpu_params {
	u16 source_min_pq;
	u16 source_max_pq;
	u16 min_pq;
	u16 max_pq;
	u16 avg_pq;
	u16 active_left;
	u16 active_right;
	u16 active_top;
	u16 active_bottom;
	u16 max_dml;
	u16 min_dml;
	u16 max_cll;
	u16 max_fall;
	u8 scene_refresh;
	u8 l9_primaries; /* 0 = P3-D65, 2 = BT.2020 */
	u8 full_range;   /* 0 = limited (SMPTE), 1 = full range */
};

static inline s32 dv_l1_clamp_s32(s32 v, s32 lo, s32 hi)
{
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

static inline u16 dv_l1_clamp_u16(s32 v, u16 lo, u16 hi)
{
	if (v < (s32)lo)
		return lo;
	if (v > (s32)hi)
		return hi;
	return (u16)v;
}

static inline bool dv_hdr10_l1_valid_planes(u32 w, u32 h, u32 y_stride,
					  u32 uv_stride, bool swap64)
{
	if (w < 16 || h < 16 || w > 0xffff || h > 0xffff ||
	    y_stride < w || uv_stride < w)
		return false;
	if (swap64) {
		u32 group_end = (w + 7U) & ~7U;

		return y_stride >= group_end && uv_stride >= group_end &&
		       !((y_stride | uv_stride) & 7);
	}
	return true;
}

/*
 * Convert mastering display minimum luminance in 0.0001 cd/m^2 units
 * (e.g. 50 = 0.005 nit -> 62) to 12-bit SMPTE ST.2084 PQ code [0..4095].
 */
static inline u16 dv_hdr10_min_lum_to_pq12(u32 min_lum_10000)
{
	static const u32 x_pts[] = {
		0, 1, 2, 5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000
	};
	static const u16 y_pts[] = {
		0, 7, 10, 17, 26, 38, 62, 88, 124, 189, 255, 339, 481, 614
	};
	u32 i;

	if (min_lum_10000 == 0)
		return 0;
	if (min_lum_10000 >= 10000)
		return 614;
	for (i = 1; i < (u32)(sizeof(x_pts) / sizeof(x_pts[0])); i++) {
		if (min_lum_10000 <= x_pts[i]) {
			u32 dx = x_pts[i] - x_pts[i - 1];
			u32 dy = y_pts[i] - y_pts[i - 1];
			u32 pos = min_lum_10000 - x_pts[i - 1];

			return (u16)(y_pts[i - 1] + (pos * dy + (dx >> 1)) / dx);
		}
	}
	return 62;
}

/*
 * Detect active area margins (in DW pixel coordinates, rounded to even values)
 * to exclude letterbox/pillarbox black bars from L1 avg/min statistics.
 */
static inline void dv_hdr10_l1_detect_crop(const u8 *y_plane, u32 stride,
					   u32 w, u32 h, bool full_range,
					   bool swap64,
					   u16 *out_left, u16 *out_right,
					   u16 *out_top, u16 *out_bottom)
{
	const u8 thresh = full_range ? 4 : 18;
	const u32 max_v_bar = (h * 3) / 10; /* never crop more than 30% each side */
	const u32 max_h_bar = (w * 3) / 10;
	const u32 row_nonblack_need = (w >= 400) ? (w / 200) : 2;
	const u32 col_nonblack_need = (h >= 200) ? (h / 200) : 2;
	u32 top = 0, bottom = 0, left = 0, right = 0;
	u32 r, c;

	/* Top margin */
	for (r = 0; r < max_v_bar; r++) {
		const u8 *row = y_plane + (size_t)r * stride;
		u32 cnt = 0;

		for (c = 0; c < w; c += 2) {
			u8 yv = row[swap64 ? (c ^ 7) : c];

			if (yv > thresh) {
				if (++cnt >= row_nonblack_need)
					break;
			}
		}
		if (cnt >= row_nonblack_need)
			break;
		top = r + 1;
	}

	/* Bottom margin */
	for (r = 0; r < max_v_bar; r++) {
		const u8 *row = y_plane + (size_t)(h - 1 - r) * stride;
		u32 cnt = 0;

		for (c = 0; c < w; c += 2) {
			u8 yv = row[swap64 ? (c ^ 7) : c];

			if (yv > thresh) {
				if (++cnt >= row_nonblack_need)
					break;
			}
		}
		if (cnt >= row_nonblack_need)
			break;
		bottom = r + 1;
	}

	/* Left margin (within detected vertical span) */
	for (c = 0; c < max_h_bar; c++) {
		u32 idx = swap64 ? (c ^ 7) : c;
		u32 cnt = 0;

		for (r = top; r < h - bottom; r += 2) {
			if (y_plane[(size_t)r * stride + idx] > thresh) {
				if (++cnt >= col_nonblack_need)
					break;
			}
		}
		if (cnt >= col_nonblack_need)
			break;
		left = c + 1;
	}

	/* Right margin */
	for (c = 0; c < max_h_bar; c++) {
		u32 col = w - 1 - c;
		u32 idx = swap64 ? (col ^ 7) : col;
		u32 cnt = 0;

		for (r = top; r < h - bottom; r += 2) {
			if (y_plane[(size_t)r * stride + idx] > thresh) {
				if (++cnt >= col_nonblack_need)
					break;
			}
		}
		if (cnt >= col_nonblack_need)
			break;
		right = c + 1;
	}

	/* If frame appears completely black, do not crop at all */
	if (top + bottom >= (h * 6) / 10 || left + right >= (w * 6) / 10) {
		top = bottom = left = right = 0;
	} else {
		/* Round non-zero margins UP to even pixel boundaries so no bar row leaks into active area */
		if (top)
			top = (top + 1U) & ~1U;
		if (bottom)
			bottom = (bottom + 1U) & ~1U;
		if (left)
			left = (left + 1U) & ~1U;
		if (right)
			right = (right + 1U) & ~1U;
	}

	*out_left = (u16)left;
	*out_right = (u16)right;
	*out_top = (u16)top;
	*out_bottom = (u16)bottom;
}

static inline void dv_hdr10_l1_update_crop(struct dv_hdr10_l1_crop_state *st,
					   u16 w, u16 h,
					   u16 det_l, u16 det_r,
					   u16 det_t, u16 det_b,
					   bool frame_is_dark)
{
	if (!st->initialized || st->last_w != w || st->last_h != h) {
		st->initialized = true;
		st->last_w = w;
		st->last_h = h;
		st->left = det_l;
		st->right = det_r;
		st->top = det_t;
		st->bottom = det_b;
		st->shrink_count = 0;
		return;
	}

	if (frame_is_dark) {
		st->shrink_count = 0;
		return;
	}

	/* Immediate expansion when image content appears outside current crop */
	if (det_l < st->left || det_r < st->right ||
	    det_t < st->top || det_b < st->bottom) {
		if (det_l < st->left)
			st->left = det_l;
		if (det_r < st->right)
			st->right = det_r;
		if (det_t < st->top)
			st->top = det_t;
		if (det_b < st->bottom)
			st->bottom = det_b;
		st->shrink_count = 0;
		return;
	}

	/* Require 12 consecutive frames before shrinking the active area */
	if (det_l > st->left || det_r > st->right ||
	    det_t > st->top || det_b > st->bottom) {
		if (st->shrink_count == 0 ||
		    det_l < st->cand_left || det_r < st->cand_right ||
		    det_t < st->cand_top || det_b < st->cand_bottom) {
			if (st->shrink_count == 0) {
				st->cand_left = det_l;
				st->cand_right = det_r;
				st->cand_top = det_t;
				st->cand_bottom = det_b;
			} else {
				if (det_l < st->cand_left)
					st->cand_left = det_l;
				if (det_r < st->cand_right)
					st->cand_right = det_r;
				if (det_t < st->cand_top)
					st->cand_top = det_t;
				if (det_b < st->cand_bottom)
					st->cand_bottom = det_b;
			}
		}
		st->shrink_count++;
		if (st->shrink_count >= 12) {
			if (st->cand_left > st->left)
				st->left = st->cand_left;
			if (st->cand_right > st->right)
				st->right = st->cand_right;
			if (st->cand_top > st->top)
				st->top = st->cand_top;
			if (st->cand_bottom > st->bottom)
				st->bottom = st->cand_bottom;
			st->shrink_count = 0;
		}
	} else {
		st->shrink_count = 0;
	}
}

/*
 * Full-precision BT.2020 YCbCr (NV21/NV12) -> MinRGB / MaxRGB PQ12 analyzer.
 * Scans EVERY pixel in the active area (zero spatial subsampling).
 *
 * hist_max must point to u32[DV_HDR10_L1_HIST_BINS] (4 KB),
 * hist_min must point to u32[DV_HDR10_L1_MIN_HIST_BINS] (4 KB).
 *
 * max_pct_100k: percentile in 1/100000 units (e.g. 99980 = 99.98%, 100000 = abs max).
 * y_bias_q10:   optional 8-to-10-bit dequantization bias in Q10 PQ12 units (0 or ~7180).
 */
static inline bool dv_hdr10_l1_analyze_nv21_ex(
	const u8 *y_plane, const u8 *uv_plane,
	u32 y_stride, u32 uv_stride,
	u32 dw_w, u32 dw_h,
	u32 src_w, u32 src_h,
	bool full_range, bool uv_is_nv12, bool swap64,
	u32 max_pct_100k, s32 y_bias_q10,
	bool enable_smooth,
	dv_hdr10_l1_scan_fn scan_accel,
	u32 *hist_max, u32 *hist_min,
	struct dv_hdr10_l1_crop_state *crop_st,
	struct dv_hdr10_l1_smoother *smooth_st,
	struct dv_hdr10_l1_frame_stats *out)
{
	/* Q10 BT.2020 YCbCr -> 12-bit PQ [0..4095] coefficients */
	const s32 c_y  = full_range ? 16444 : 19147;
	const s32 y_off = full_range ? 0 : 16;
	const s32 c_vr = full_range ? 24249 : 27604;
	const s32 c_ug = full_range ? -2706 : -3080;
	const s32 c_vg = full_range ? -9396 : -10696;
	const s32 c_ub = full_range ? 30938 : 35219;
	s32 y_lut[256];
	u16 det_l = 0, det_r = 0, det_t = 0, det_b = 0;
	u32 x0, x1, y0, y1, r, c;
	u64 sum_max_pq = 0;
	u64 active_pixels = 0;
	u16 abs_max_pq = 0;
	u16 abs_min_pq = 4095;
	u16 raw_min_pq = 0, raw_avg_pq = 0, raw_max_pq = 0;
	u16 sig[DV_HDR10_L1_SIG_BINS];
	u32 hist_diff = 0;
	bool scene_cut = false;
	bool used_neon = false;
	u32 i;

	if (!y_plane || !uv_plane || !hist_max || !hist_min || !out ||
	    !src_w || !src_h || src_w > 0xffff || src_h > 0xffff ||
	    !dv_hdr10_l1_valid_planes(dw_w, dw_h, y_stride, uv_stride, swap64))
		return false;

	memset(out, 0, sizeof(*out));
	for (i = 0; i < 8; i++) {
		out->sample_y[i] = y_plane[i];
		out->sample_uv[i] = uv_plane[i];
	}

	/* Detect letterbox / pillarbox margins before main pixel pass */
	dv_hdr10_l1_detect_crop(y_plane, y_stride, dw_w, dw_h,
				full_range, swap64,
				&det_l, &det_r, &det_t, &det_b);

	/* Quick check whether frame is near-black (avoid shrinking crop on fades) */
	if (crop_st) {
		bool frame_dark = (det_l == 0 && det_r == 0 &&
				   det_t == 0 && det_b == 0);
		if (frame_dark) {
			/* Verify center row isn't actually dark fade */
			const u8 *mid = y_plane + (size_t)(dw_h >> 1) * y_stride;
			u8 mx = 0;

			for (c = 0; c < dw_w; c += 8) {
				u8 v = mid[swap64 ? (c ^ 7) : c];

				if (v > mx)
					mx = v;
			}
			frame_dark = (mx <= (full_range ? 8 : 24));
		}
		dv_hdr10_l1_update_crop(crop_st, (u16)dw_w, (u16)dw_h,
					det_l, det_r, det_t, det_b, frame_dark);
		x0 = crop_st->left;
		x1 = dw_w - crop_st->right;
		y0 = crop_st->top;
		y1 = dw_h - crop_st->bottom;
	} else {
		x0 = det_l;
		x1 = dw_w - det_r;
		y0 = det_t;
		y1 = dw_h - det_b;
	}

	x0 &= ~1U;
	x1 &= ~1U;
	y0 &= ~1U;
	y1 &= ~1U;
	if (x1 <= x0 + 4 || y1 <= y0 + 4) {
		x0 = 0;
		x1 = dw_w & ~1U;
		y0 = 0;
		y1 = dw_h & ~1U;
	}

	memset(hist_max, 0, DV_HDR10_L1_HIST_BINS * sizeof(u32));
	memset(hist_min, 0, DV_HDR10_L1_MIN_HIST_BINS * sizeof(u32));

	if (!swap64 && scan_accel) {
		scan_accel(y_plane, uv_plane, y_stride, uv_stride,
			   x0, x1, y0, y1,
			   full_range, uv_is_nv12, y_bias_q10,
			   hist_max, hist_min,
			   &sum_max_pq, &abs_max_pq, &abs_min_pq);
		active_pixels = (u64)(x1 - x0) * (u64)(y1 - y0);
		used_neon = true;
	} else {
		for (i = 0; i < 256; i++)
			y_lut[i] = ((s32)i - y_off) * c_y + y_bias_q10 + 512;

		/*
		 * Single full-resolution pass over every 2x2 block in [y0..y1) x [x0..x1).
		 * One chroma lookup serves 4 luma samples; exact BT.2020 MaxRGB/MinRGB.
		 */
		for (r = y0; r < y1; r += 2) {
			const u8 *ry0 = y_plane + (size_t)r * y_stride;
			const u8 *ry1 = ry0 + y_stride;
			const u8 *ruv = uv_plane + (size_t)(r >> 1) * uv_stride;

			if (!swap64) {
				for (c = x0; c < x1; c += 2) {
					s32 u_val, v_val, du, dv;
					s32 dr, dg, db, max_c, min_c;
					s32 yb, pmax, pmin;
					u8 y00, y01, y10, y11, ymax, ymin;

					if (uv_is_nv12) {
						u_val = ruv[c];
						v_val = ruv[c + 1];
					} else {
						v_val = ruv[c];
						u_val = ruv[c + 1];
					}
					du = u_val - 128;
					dv = v_val - 128;
					dr = dv * c_vr;
					dg = du * c_ug + dv * c_vg;
					db = du * c_ub;

					max_c = dr;
					if (dg > max_c)
						max_c = dg;
					if (db > max_c)
						max_c = db;

					min_c = dr;
					if (dg < min_c)
						min_c = dg;
					if (db < min_c)
						min_c = db;

					y00 = ry0[c];
					y01 = ry0[c + 1];
					y10 = ry1[c];
					y11 = ry1[c + 1];

					if (y00 == y01 && y00 == y10 && y00 == y11) {
						yb = y_lut[y00];
						pmax = dv_l1_clamp_s32((yb + max_c) >> 10, 0, 4095);
						pmin = dv_l1_clamp_s32((yb + min_c) >> 10, 0, 4095);
						sum_max_pq += (u32)pmax << 2;
						hist_max[pmax >> 2] += 4;
						hist_min[pmin >> 2] += 4;
						if ((u16)pmax > abs_max_pq)
							abs_max_pq = (u16)pmax;
						if ((u16)pmin < abs_min_pq)
							abs_min_pq = (u16)pmin;
						continue;
					}

					ymax = y00;
					ymin = y00;
					if (y01 > ymax) ymax = y01;
					else if (y01 < ymin) ymin = y01;
					if (y10 > ymax) ymax = y10;
					else if (y10 < ymin) ymin = y10;
					if (y11 > ymax) ymax = y11;
					else if (y11 < ymin) ymin = y11;

					/* Pixel (0,0) */
					yb = y_lut[y00];
					pmax = dv_l1_clamp_s32((yb + max_c) >> 10, 0, 4095);
					pmin = dv_l1_clamp_s32((yb + min_c) >> 10, 0, 4095);
					sum_max_pq += (u32)pmax;
					hist_max[pmax >> 2]++;
					hist_min[pmin >> 2]++;

					/* Pixel (0,1) */
					yb = y_lut[y01];
					pmax = dv_l1_clamp_s32((yb + max_c) >> 10, 0, 4095);
					pmin = dv_l1_clamp_s32((yb + min_c) >> 10, 0, 4095);
					sum_max_pq += (u32)pmax;
					hist_max[pmax >> 2]++;
					hist_min[pmin >> 2]++;

					/* Pixel (1,0) */
					yb = y_lut[y10];
					pmax = dv_l1_clamp_s32((yb + max_c) >> 10, 0, 4095);
					pmin = dv_l1_clamp_s32((yb + min_c) >> 10, 0, 4095);
					sum_max_pq += (u32)pmax;
					hist_max[pmax >> 2]++;
					hist_min[pmin >> 2]++;

					/* Pixel (1,1) */
					yb = y_lut[y11];
					pmax = dv_l1_clamp_s32((yb + max_c) >> 10, 0, 4095);
					pmin = dv_l1_clamp_s32((yb + min_c) >> 10, 0, 4095);
					sum_max_pq += (u32)pmax;
					hist_max[pmax >> 2]++;
					hist_min[pmin >> 2]++;

					pmax = dv_l1_clamp_s32((y_lut[ymax] + max_c) >> 10, 0, 4095);
					pmin = dv_l1_clamp_s32((y_lut[ymin] + min_c) >> 10, 0, 4095);
					if ((u16)pmax > abs_max_pq)
						abs_max_pq = (u16)pmax;
					if ((u16)pmin < abs_min_pq)
						abs_min_pq = (u16)pmin;
				}
			} else {
				for (c = x0; c < x1; c += 2) {
					u32 i0 = c ^ 7;
					u32 i1 = (c + 1) ^ 7;
					s32 u_val, v_val, du, dv;
					s32 dr, dg, db, max_c, min_c;
					s32 yb, pmax, pmin;
					u8 ys[4];
					u32 k;

					if (uv_is_nv12) {
						u_val = ruv[i0];
						v_val = ruv[i1];
					} else {
						v_val = ruv[i0];
						u_val = ruv[i1];
					}
					du = u_val - 128;
					dv = v_val - 128;
					dr = dv * c_vr;
					dg = du * c_ug + dv * c_vg;
					db = du * c_ub;

					max_c = dr;
					if (dg > max_c)
						max_c = dg;
					if (db > max_c)
						max_c = db;

					min_c = dr;
					if (dg < min_c)
						min_c = dg;
					if (db < min_c)
						min_c = db;

					ys[0] = ry0[i0];
					ys[1] = ry0[i1];
					ys[2] = ry1[i0];
					ys[3] = ry1[i1];

					if (ys[0] == ys[1] && ys[0] == ys[2] && ys[0] == ys[3]) {
						yb = y_lut[ys[0]];
						pmax = dv_l1_clamp_s32((yb + max_c) >> 10, 0, 4095);
						pmin = dv_l1_clamp_s32((yb + min_c) >> 10, 0, 4095);
						sum_max_pq += (u32)pmax << 2;
						hist_max[pmax >> 2] += 4;
						hist_min[pmin >> 2] += 4;
						if ((u16)pmax > abs_max_pq)
							abs_max_pq = (u16)pmax;
						if ((u16)pmin < abs_min_pq)
							abs_min_pq = (u16)pmin;
						continue;
					}

					for (k = 0; k < 4; k++) {
						yb = y_lut[ys[k]];
						pmax = dv_l1_clamp_s32((yb + max_c) >> 10, 0, 4095);
						pmin = dv_l1_clamp_s32((yb + min_c) >> 10, 0, 4095);
						sum_max_pq += (u32)pmax;
						hist_max[pmax >> 2]++;
						hist_min[pmin >> 2]++;
						if ((u16)pmax > abs_max_pq)
							abs_max_pq = (u16)pmax;
						if ((u16)pmin < abs_min_pq)
							abs_min_pq = (u16)pmin;
					}
				}
			}
			active_pixels += (u64)(x1 - x0) * 2ULL;
		}
	}

	if (active_pixels == 0)
		return false;

	raw_avg_pq = dv_l1_clamp_u16(
		(s32)((sum_max_pq + (active_pixels >> 1)) / active_pixels),
		0, 4095);

	/* Extract max_pq at requested percentile (or exact max when >= 100000) */
	if (max_pct_100k >= 100000) {
		raw_max_pq = abs_max_pq;
	} else {
		u64 target = (active_pixels * (u64)max_pct_100k + 50000ULL) / 100000ULL;
		u64 acc = 0;

		if (target == 0)
			target = 1;
		raw_max_pq = abs_max_pq;
		for (i = 0; i < DV_HDR10_L1_HIST_BINS; i++) {
			acc += hist_max[i];
			if (acc >= target) {
				u16 bin_hi = (u16)((i << 2) + 2);

				raw_max_pq = (bin_hi > abs_max_pq) ? abs_max_pq : bin_hi;
				break;
			}
		}
	}

	/* Extract min_pq at 0.01% across full [0..4095] 4-code bins (or exact min when >= 100000) */
	if (max_pct_100k >= 100000) {
		raw_min_pq = abs_min_pq;
	} else {
		u64 target = active_pixels / 10000ULL; /* 0.01% dark tail */
		u64 acc = 0;

		raw_min_pq = abs_min_pq;
		for (i = 0; i < DV_HDR10_L1_MIN_HIST_BINS; i++) {
			acc += hist_min[i];
			if (acc > target) {
				if (i == 0) {
					raw_min_pq = abs_min_pq;
				} else {
					u16 bin_mid = (u16)((i << 2) + 2);

					raw_min_pq = (bin_mid < abs_min_pq) ? abs_min_pq : bin_mid;
				}
				break;
			}
		}
	}

	if (raw_max_pq < raw_avg_pq)
		raw_max_pq = raw_avg_pq;
	if (raw_min_pq > raw_avg_pq)
		raw_min_pq = raw_avg_pq;

	/* Build 64-bin normalized histogram signature (sum ~ 1000) for scene-cut */
	for (i = 0; i < DV_HDR10_L1_SIG_BINS; i++) {
		u32 b, bsum = 0;

		for (b = 0; b < 16; b++)
			bsum += hist_max[(i << 4) + b];
		sig[i] = (u16)((((u64)bsum) * 1000ULL) / active_pixels);
	}

	if (smooth_st) {
		if (!smooth_st->initialized) {
			scene_cut = true;
			hist_diff = 2000;
		} else {
			s32 d_max, d_avg;

			for (i = 0; i < DV_HDR10_L1_SIG_BINS; i++) {
				s32 d = (s32)sig[i] - (s32)smooth_st->prev_sig[i];

				hist_diff += (u32)(d < 0 ? -d : d);
			}
			d_max = (s32)raw_max_pq - (s32)smooth_st->max_pq;
			d_avg = (s32)raw_avg_pq - (s32)smooth_st->avg_pq;
			if (d_max < 0)
				d_max = -d_max;
			if (d_avg < 0)
				d_avg = -d_avg;
			if (hist_diff >= 420 || d_max >= 320 || d_avg >= 220)
				scene_cut = true;
		}

		if (!enable_smooth || scene_cut) {
			smooth_st->min_pq = raw_min_pq;
			smooth_st->avg_pq = raw_avg_pq;
			smooth_st->max_pq = raw_max_pq;
			smooth_st->initialized = true;
			if (scene_cut)
				smooth_st->scene_cuts++;
		} else {
			/* Fast attack / gentle decay on max_pq; symmetric smooth on avg/min */
			s32 d_max = (s32)raw_max_pq - (s32)smooth_st->max_pq;
			s32 d_avg = (s32)raw_avg_pq - (s32)smooth_st->avg_pq;
			s32 d_min = (s32)raw_min_pq - (s32)smooth_st->min_pq;

			if (d_max >= 0)
				smooth_st->max_pq = dv_l1_clamp_u16(
					(s32)smooth_st->max_pq + ((d_max + 1) >> 1), 0, 4095);
			else
				smooth_st->max_pq = dv_l1_clamp_u16(
					(s32)smooth_st->max_pq + (d_max / 8), 0, 4095);

			smooth_st->avg_pq = dv_l1_clamp_u16(
				(s32)smooth_st->avg_pq + (d_avg / 4), 0, 4095);
			smooth_st->min_pq = dv_l1_clamp_u16(
				(s32)smooth_st->min_pq + (d_min / 4), 0, 4095);

			if (smooth_st->max_pq < smooth_st->avg_pq)
				smooth_st->max_pq = smooth_st->avg_pq;
			if (smooth_st->min_pq > smooth_st->avg_pq)
				smooth_st->min_pq = smooth_st->avg_pq;
		}
		memcpy(smooth_st->prev_sig, sig, sizeof(sig));
		out->min_pq = smooth_st->min_pq;
		out->avg_pq = smooth_st->avg_pq;
		out->max_pq = smooth_st->max_pq;
	} else {
		out->min_pq = raw_min_pq;
		out->avg_pq = raw_avg_pq;
		out->max_pq = raw_max_pq;
	}

	out->raw_min_pq = raw_min_pq;
	out->raw_avg_pq = raw_avg_pq;
	out->raw_max_pq = raw_max_pq;
	out->dw_width = (u16)dw_w;
	out->dw_height = (u16)dw_h;
	out->src_width = (u16)src_w;
	out->src_height = (u16)src_h;
	/* Scale detected DW margins back to full source coordinates for L5 */
	out->active_left = (u16)((x0 * src_w) / dw_w);
	out->active_right = (u16)(((dw_w - x1) * src_w) / dw_w);
	out->active_top = (u16)((y0 * src_h) / dw_h);
	out->active_bottom = (u16)(((dw_h - y1) * src_h) / dw_h);
	out->hist_diff = (u16)(hist_diff > 65535 ? 65535 : hist_diff);
	out->scene_cut = scene_cut ? 1 : 0;
	out->full_range = full_range ? 1 : 0;
	out->used_neon = used_neon ? 1 : 0;
	out->valid = 1;
	return true;
}

static inline bool dv_hdr10_l1_analyze_nv21(
	const u8 *y_plane, const u8 *uv_plane,
	u32 y_stride, u32 uv_stride,
	u32 dw_w, u32 dw_h, u32 src_w, u32 src_h,
	bool full_range, bool uv_is_nv12, bool swap64,
	u32 max_pct_100k, s32 y_bias_q10,
	bool enable_smooth,
	u32 *hist_max, u32 *hist_min,
	struct dv_hdr10_l1_crop_state *crop_st,
	struct dv_hdr10_l1_smoother *smooth_st,
	struct dv_hdr10_l1_frame_stats *out)
{
	return dv_hdr10_l1_analyze_nv21_ex(
		y_plane, uv_plane, y_stride, uv_stride,
		dw_w, dw_h, src_w, src_h,
		full_range, uv_is_nv12, swap64,
		max_pct_100k, y_bias_q10,
		enable_smooth, NULL,
		hist_max, hist_min,
		crop_st, smooth_st, out);
}

/* ================= Bit-exact Profile 8.1 RPU NALU Writer ================= */

struct dv_l1_bsw {
	u8 *buf;
	u32 cap;
	u32 byte_pos;
	u8 bit_pos; /* 0..7 bits already written into current byte */
};

static inline void dv_l1_bsw_init(struct dv_l1_bsw *w, u8 *buf, u32 cap)
{
	w->buf = buf;
	w->cap = cap;
	w->byte_pos = 0;
	w->bit_pos = 0;
	if (cap > 0)
		buf[0] = 0;
}

static inline void dv_l1_bsw_put1(struct dv_l1_bsw *w, u32 bit)
{
	if (w->byte_pos >= w->cap)
		return;
	if (bit & 1U)
		w->buf[w->byte_pos] |= (u8)(1U << (7 - w->bit_pos));
	w->bit_pos++;
	if (w->bit_pos == 8) {
		w->bit_pos = 0;
		w->byte_pos++;
		if (w->byte_pos < w->cap)
			w->buf[w->byte_pos] = 0;
	}
}

static inline void dv_l1_bsw_putn(struct dv_l1_bsw *w, u64 val, u32 nbits)
{
	u32 i;

	for (i = nbits; i > 0; i--)
		dv_l1_bsw_put1(w, (u32)((val >> (i - 1)) & 1ULL));
}

static inline void dv_l1_bsw_put_ue(struct dv_l1_bsw *w, u32 val)
{
	u32 code = val + 1;
	u32 bits = 0;
	u32 tmp = code;

	while (tmp > 1) {
		tmp >>= 1;
		bits++;
	}
	dv_l1_bsw_putn(w, 0, bits);
	dv_l1_bsw_putn(w, code, bits + 1);
}

static inline void dv_l1_bsw_put_se(struct dv_l1_bsw *w, s32 val)
{
	u32 mapped = (val <= 0) ? (u32)(-2 * val) : (u32)(2 * val - 1);

	dv_l1_bsw_put_ue(w, mapped);
}

static inline void dv_l1_bsw_align(struct dv_l1_bsw *w)
{
	while (w->bit_pos != 0)
		dv_l1_bsw_put1(w, 0);
}

/* MPEG-2 CRC-32 (poly 0x04C11DB7, init 0xFFFFFFFF, no xorout) */
static inline u32 dv_l1_crc32_mpeg2(const u8 *data, u32 len)
{
	u32 crc = 0xFFFFFFFFU;
	u32 i, b;

	for (i = 0; i < len; i++) {
		crc ^= ((u32)data[i]) << 24;
		for (b = 0; b < 8; b++) {
			if (crc & 0x80000000U)
				crc = (crc << 1) ^ 0x04C11DB7U;
			else
				crc <<= 1;
		}
	}
	return crc;
}

/*
 * Build a raw RBSP Profile 8.1 RPU buffer directly matching what Amlogic
 * dovi5.ko / dovi.ko metadata_parser_process() expects (no 0x7C NAL header
 * and no HEVC 0x03 emulation prevention bytes, matching parse_sei_and_meta_ext):
 *   [00 00 00 01] [0x19 <payload> <crc32> 0x80]
 * Returns total byte length, or 0 on overflow.
 */
static inline u32 dv_hdr10_l1_build_p81_rbsp(
	const struct dv_hdr10_l1_rpu_params *p,
	u8 *out_buf, u32 out_cap)
{
	struct dv_l1_bsw w;
	u32 crc, i;
	u16 src_min, src_max, min_pq, avg_pq, max_pq;
	u16 l5_l, l5_r, l5_t, l5_b;

	if (!p || !out_buf || out_cap < 180)
		return 0;

	min_pq = (p->min_pq > 4095) ? 4095 : p->min_pq;
	avg_pq = (p->avg_pq > 4095) ? 4095 : p->avg_pq;
	max_pq = (p->max_pq > 4095) ? 4095 : p->max_pq;
	if (avg_pq < min_pq)
		avg_pq = min_pq;
	if (max_pq < avg_pq)
		max_pq = avg_pq;

	src_min = (p->source_min_pq > 4095) ? 4095 : p->source_min_pq;
	src_max = (p->source_max_pq > 4095) ? 4095 : p->source_max_pq;
	if (src_max < max_pq)
		src_max = max_pq;
	if (src_max < 2081) /* >= 100 nit floor */
		src_max = 3079;
	if (src_min > src_max)
		src_min = 0;

	l5_l = (p->active_left > 8191) ? 8191 : p->active_left;
	l5_r = (p->active_right > 8191) ? 8191 : p->active_right;
	l5_t = (p->active_top > 8191) ? 8191 : p->active_top;
	l5_b = (p->active_bottom > 8191) ? 8191 : p->active_bottom;

	out_buf[0] = 0x00;
	out_buf[1] = 0x00;
	out_buf[2] = 0x00;
	out_buf[3] = 0x01;
	dv_l1_bsw_init(&w, out_buf + 4, out_cap - 4);

	/* RPU prefix */
	dv_l1_bsw_putn(&w, 0x19, 8);

	/* RPU header (Profile 8.1, matches DoViRpuWriter.cpp) */
	dv_l1_bsw_putn(&w, 2, 6);       /* rpu_type = 2 */
	dv_l1_bsw_putn(&w, 18, 11);     /* rpu_format = 18 */
	dv_l1_bsw_putn(&w, 1, 4);       /* vdr_rpu_profile = 1 (P8.1) */
	dv_l1_bsw_putn(&w, 0, 4);       /* vdr_rpu_level = 0 */
	dv_l1_bsw_put1(&w, 1);          /* vdr_seq_info_present_flag */
	dv_l1_bsw_put1(&w, 0);          /* chroma_resampling_explicit_filter_flag */
	dv_l1_bsw_putn(&w, 0, 2);       /* coefficient_data_type = 0 (fixed-point) */
	dv_l1_bsw_put_ue(&w, 23);       /* coefficient_log2_denom = 23 */
	dv_l1_bsw_putn(&w, 1, 2);       /* vdr_rpu_normalized_idc = 1 */

	dv_l1_bsw_put1(&w, p->full_range ? 1 : 0); /* bl_video_full_range_flag */
	dv_l1_bsw_put_ue(&w, 2);        /* bl_bit_depth_minus8 = 2 (10-bit) */
	dv_l1_bsw_put_ue(&w, 2);        /* el_bit_depth_minus8 = 2 */
	dv_l1_bsw_put_ue(&w, 4);        /* vdr_bit_depth_minus8 = 4 (12-bit) */
	dv_l1_bsw_put1(&w, 0);          /* spatial_resampling_filter_flag */
	dv_l1_bsw_putn(&w, 0, 3);       /* reserved_zero_3bits */
	dv_l1_bsw_put1(&w, 0);          /* el_spatial_resampling_filter_flag */
	dv_l1_bsw_put1(&w, 1);          /* disable_residual_flag = 1 (no EL) */

	dv_l1_bsw_put1(&w, 1);          /* vdr_dm_metadata_present_flag */
	dv_l1_bsw_put1(&w, 0);          /* use_prev_vdr_rpu_flag */
	dv_l1_bsw_put_ue(&w, 0);        /* vdr_rpu_id = 0 */

	dv_l1_bsw_put_ue(&w, 0);        /* mapping_color_space */
	dv_l1_bsw_put_ue(&w, 0);        /* mapping_chroma_format_idc */

	/* 3 channels identity pivots [0, 1023] */
	for (i = 0; i < 3; i++) {
		dv_l1_bsw_put_ue(&w, 0);    /* num_pivots_minus2 = 0 */
		dv_l1_bsw_putn(&w, 0, 10);
		dv_l1_bsw_putn(&w, 1023, 10);
	}
	dv_l1_bsw_put_ue(&w, 0);        /* num_x_partitions_minus1 */
	dv_l1_bsw_put_ue(&w, 0);        /* num_y_partitions_minus1 */

	/* 3 channels identity polynomial y = 0 + 1*x */
	for (i = 0; i < 3; i++) {
		dv_l1_bsw_put_ue(&w, 0);    /* mapping_idc = Polynomial */
		dv_l1_bsw_put_ue(&w, 0);    /* poly_order_minus1 = 0 (order 1) */
		dv_l1_bsw_put1(&w, 0);      /* linear_interp_flag = 0 */
		dv_l1_bsw_put_se(&w, 0);    /* coef0 int = 0 */
		dv_l1_bsw_putn(&w, 0, 23);  /* coef0 frac = 0 */
		dv_l1_bsw_put_se(&w, 1);    /* coef1 int = 1 */
		dv_l1_bsw_putn(&w, 0, 23);  /* coef1 frac = 0 */
	}

	/* DM metadata */
	dv_l1_bsw_put_ue(&w, 0);        /* affected_dm_metadata_id */
	dv_l1_bsw_put_ue(&w, 0);        /* current_dm_metadata_id */
	dv_l1_bsw_put_ue(&w, p->scene_refresh ? 1 : 0);

	/* BT.2020 YCbCr -> RGB matrix (Q13) matching base-layer range */
	if (p->full_range) {
		dv_l1_bsw_putn(&w, (u16)(s16)8192, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)0, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)12080, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)8192, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)-1348, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)-4681, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)8192, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)15412, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)0, 16);

		dv_l1_bsw_putn(&w, 0U, 32);
		dv_l1_bsw_putn(&w, 134217728U, 32);
		dv_l1_bsw_putn(&w, 134217728U, 32);
	} else {
		dv_l1_bsw_putn(&w, (u16)(s16)9574, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)0, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)13802, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)9574, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)-1540, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)-5348, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)9574, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)17610, 16);
		dv_l1_bsw_putn(&w, (u16)(s16)0, 16);

		dv_l1_bsw_putn(&w, 16777216U, 32);
		dv_l1_bsw_putn(&w, 134217728U, 32);
		dv_l1_bsw_putn(&w, 134217728U, 32);
	}

	/* BT.2020 RGB -> LMS matrix (Q14) */
	dv_l1_bsw_putn(&w, (u16)(s16)7222, 16);
	dv_l1_bsw_putn(&w, (u16)(s16)8771, 16);
	dv_l1_bsw_putn(&w, (u16)(s16)390, 16);
	dv_l1_bsw_putn(&w, (u16)(s16)2654, 16);
	dv_l1_bsw_putn(&w, (u16)(s16)12430, 16);
	dv_l1_bsw_putn(&w, (u16)(s16)1300, 16);
	dv_l1_bsw_putn(&w, (u16)(s16)0, 16);
	dv_l1_bsw_putn(&w, (u16)(s16)422, 16);
	dv_l1_bsw_putn(&w, (u16)(s16)15962, 16);

	dv_l1_bsw_putn(&w, 65535, 16);  /* signal_eotf = PQ */
	dv_l1_bsw_putn(&w, 0, 16);
	dv_l1_bsw_putn(&w, 0, 16);
	dv_l1_bsw_putn(&w, 0, 32);

	dv_l1_bsw_putn(&w, 12, 5);      /* signal_bit_depth */
	dv_l1_bsw_putn(&w, 0, 2);       /* signal_color_space = YCbCr */
	dv_l1_bsw_putn(&w, 0, 2);       /* signal_chroma_format = 4:2:0 */
	dv_l1_bsw_putn(&w, 1, 2);       /* signal_full_range_flag = 1 */

	dv_l1_bsw_putn(&w, src_min, 12);
	dv_l1_bsw_putn(&w, src_max, 12);
	dv_l1_bsw_putn(&w, 42, 10);     /* source_diagonal */

	/* CM v2.9 extension blocks: L1, L5, L6 */
	dv_l1_bsw_put_ue(&w, 3);
	dv_l1_bsw_align(&w);

	/* L1 */
	dv_l1_bsw_put_ue(&w, 5);
	dv_l1_bsw_putn(&w, 1, 8);
	dv_l1_bsw_putn(&w, min_pq, 12);
	dv_l1_bsw_putn(&w, max_pq, 12);
	dv_l1_bsw_putn(&w, avg_pq, 12);
	dv_l1_bsw_putn(&w, 0, 4);

	/* L5 */
	dv_l1_bsw_put_ue(&w, 7);
	dv_l1_bsw_putn(&w, 5, 8);
	dv_l1_bsw_putn(&w, l5_l, 13);
	dv_l1_bsw_putn(&w, l5_r, 13);
	dv_l1_bsw_putn(&w, l5_t, 13);
	dv_l1_bsw_putn(&w, l5_b, 13);
	dv_l1_bsw_putn(&w, 0, 4);

	/* L6 */
	dv_l1_bsw_put_ue(&w, 8);
	dv_l1_bsw_putn(&w, 6, 8);
	dv_l1_bsw_putn(&w, p->max_dml ? p->max_dml : 1000, 16);
	dv_l1_bsw_putn(&w, p->min_dml ? p->min_dml : 50, 16);
	dv_l1_bsw_putn(&w, p->max_cll, 16);
	dv_l1_bsw_putn(&w, p->max_fall, 16);

	/* CM v4.0 extension blocks: L3 (neutral), L9, L11, L254 */
	dv_l1_bsw_put_ue(&w, 4);
	dv_l1_bsw_align(&w);

	/* L3 */
	dv_l1_bsw_put_ue(&w, 5);
	dv_l1_bsw_putn(&w, 3, 8);
	dv_l1_bsw_putn(&w, 2048, 12);
	dv_l1_bsw_putn(&w, 2048, 12);
	dv_l1_bsw_putn(&w, 2048, 12);
	dv_l1_bsw_putn(&w, 0, 4);

	/* L9 */
	dv_l1_bsw_put_ue(&w, 1);
	dv_l1_bsw_putn(&w, 9, 8);
	dv_l1_bsw_putn(&w, p->l9_primaries, 8);

	/* L11 */
	dv_l1_bsw_put_ue(&w, 4);
	dv_l1_bsw_putn(&w, 11, 8);
	dv_l1_bsw_putn(&w, 1, 8); /* content_type = cinema */
	dv_l1_bsw_putn(&w, 0, 8); /* whitepoint = D65 */
	dv_l1_bsw_putn(&w, 0, 8);
	dv_l1_bsw_putn(&w, 0, 8);

	/* L254 */
	dv_l1_bsw_put_ue(&w, 2);
	dv_l1_bsw_putn(&w, 254, 8);
	dv_l1_bsw_putn(&w, 0, 8); /* dm_mode */
	dv_l1_bsw_putn(&w, 2, 8); /* dm_version_index = 2 (CMv4.0) */

	dv_l1_bsw_align(&w);

	if (w.byte_pos + 5 > out_cap - 4)
		return 0;

	/* CRC32 over payload bytes after 0x19 prefix */
	crc = dv_l1_crc32_mpeg2(out_buf + 5, w.byte_pos - 1);
	dv_l1_bsw_putn(&w, crc, 32);
	dv_l1_bsw_putn(&w, 0x80, 8);
	return 4 + w.byte_pos;
}

/*
 * Build a complete HEVC Annex-B Profile 8.1 RPU NALU (matching Kodi's
 * DoViRpuWriter.cpp):
 *   [00 00 00 01 7C 01] [EBSP(0x19 <payload> <crc32> 0x80)]
 * Returns total byte length, or 0 on overflow.
 */
static inline u32 dv_hdr10_l1_build_p81_rpu(
	const struct dv_hdr10_l1_rpu_params *p,
	u8 *out_buf, u32 out_cap)
{
	u8 rbsp[204];
	u32 rbsp_total, raw_len, i, out_len = 0, zeros = 0;

	if (!p || !out_buf || out_cap < 200)
		return 0;

	rbsp_total = dv_hdr10_l1_build_p81_rbsp(p, rbsp, sizeof(rbsp));
	if (rbsp_total <= 4)
		return 0;
	raw_len = rbsp_total - 4;

	/* Emit Annex-B start code + HEVC UNSPEC62 NAL header (0x7C 0x01) */
	out_buf[out_len++] = 0x00;
	out_buf[out_len++] = 0x00;
	out_buf[out_len++] = 0x00;
	out_buf[out_len++] = 0x01;
	out_buf[out_len++] = 0x7C;
	out_buf[out_len++] = 0x01;

	/* HEVC start-code emulation prevention (00 00 00..03 -> 00 00 03 xx) */
	for (i = 0; i < raw_len; i++) {
		u8 b = rbsp[4 + i];

		if (zeros == 2 && b <= 0x03) {
			if (out_len >= out_cap)
				return 0;
			out_buf[out_len++] = 0x03;
			zeros = 0;
		}
		if (out_len >= out_cap)
			return 0;
		out_buf[out_len++] = b;
		if (b == 0x00)
			zeros++;
		else
			zeros = 0;
	}

	return out_len;
}

#endif /* _DV_HDR10_L1_H_ */
