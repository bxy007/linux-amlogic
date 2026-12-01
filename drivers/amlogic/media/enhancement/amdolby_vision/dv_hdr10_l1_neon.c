// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Bit-exact ARM64 NEON pixel scanner for real-time HDR10 dynamic L1 analysis.
 *
 * Compiled with -ffreestanding and without -mgeneral-regs-only in an isolated
 * translation unit (no Linux kernel headers), called strictly between
 * kernel_neon_begin() and kernel_neon_end() from amdolby_vision.c.
 */
#if !defined(__aarch64__)
#error "dv_hdr10_l1_neon.c requires AArch64 (CONFIG_ARM64)"
#endif
#include <arm_neon.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline int32_t dv_l1_neon_clamp_s32(int32_t v, int32_t lo, int32_t hi)
{
	if (v < lo)
		return lo;
	if (v > hi)
		return hi;
	return v;
}

static inline __attribute__((always_inline)) void dv_l1_neon_row16(
	const uint8_t *ry,
	int32x4_t mc0, int32x4_t mc1, int32x4_t mc2, int32x4_t mc3,
	int32x4_t nc0, int32x4_t nc1, int32x4_t nc2, int32x4_t nc3,
	int32x4_t v_yoff, int32x4_t v_ybias, int32_t c_y,
	int32x4_t v_zero, int32x4_t v_4095,
	uint32_t *hist_max, uint32_t *hist_min,
	uint32x4_t *v_row_sum, uint16x8_t *v_abs_max, uint16x8_t *v_abs_min)
{
	uint8x16_t y8 = vld1q_u8(ry);
	uint16x8_t y16_lo = vmovl_u8(vget_low_u8(y8));
	uint16x8_t y16_hi = vmovl_high_u8(y8);

	int32x4_t y0 = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(y16_lo)));
	int32x4_t y1 = vreinterpretq_s32_u32(vmovl_high_u16(y16_lo));
	int32x4_t y2 = vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(y16_hi)));
	int32x4_t y3 = vreinterpretq_s32_u32(vmovl_high_u16(y16_hi));

	int32x4_t yb0 = vmlaq_n_s32(v_ybias, vsubq_s32(y0, v_yoff), c_y);
	int32x4_t yb1 = vmlaq_n_s32(v_ybias, vsubq_s32(y1, v_yoff), c_y);
	int32x4_t yb2 = vmlaq_n_s32(v_ybias, vsubq_s32(y2, v_yoff), c_y);
	int32x4_t yb3 = vmlaq_n_s32(v_ybias, vsubq_s32(y3, v_yoff), c_y);

	int32x4_t px0 = vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(yb0, mc0), 10), v_zero), v_4095);
	int32x4_t px1 = vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(yb1, mc1), 10), v_zero), v_4095);
	int32x4_t px2 = vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(yb2, mc2), 10), v_zero), v_4095);
	int32x4_t px3 = vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(yb3, mc3), 10), v_zero), v_4095);

	int32x4_t pn0 = vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(yb0, nc0), 10), v_zero), v_4095);
	int32x4_t pn1 = vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(yb1, nc1), 10), v_zero), v_4095);
	int32x4_t pn2 = vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(yb2, nc2), 10), v_zero), v_4095);
	int32x4_t pn3 = vminq_s32(vmaxq_s32(vshrq_n_s32(vaddq_s32(yb3, nc3), 10), v_zero), v_4095);

	uint16x8_t pmax_lo = vcombine_u16(vqmovun_s32(px0), vqmovun_s32(px1));
	uint16x8_t pmax_hi = vcombine_u16(vqmovun_s32(px2), vqmovun_s32(px3));
	uint16x8_t pmin_lo = vcombine_u16(vqmovun_s32(pn0), vqmovun_s32(pn1));
	uint16x8_t pmin_hi = vcombine_u16(vqmovun_s32(pn2), vqmovun_s32(pn3));

	uint16_t bmax[16];
	uint16_t bmin[16];

	*v_row_sum = vpadalq_u16(*v_row_sum, pmax_lo);
	*v_row_sum = vpadalq_u16(*v_row_sum, pmax_hi);
	*v_abs_max = vmaxq_u16(*v_abs_max, vmaxq_u16(pmax_lo, pmax_hi));
	*v_abs_min = vminq_u16(*v_abs_min, vminq_u16(pmin_lo, pmin_hi));

	vst1q_u16(bmax, vshrq_n_u16(pmax_lo, 2));
	vst1q_u16(bmax + 8, vshrq_n_u16(pmax_hi, 2));
	vst1q_u16(bmin, vshrq_n_u16(pmin_lo, 2));
	vst1q_u16(bmin + 8, vshrq_n_u16(pmin_hi, 2));

	hist_max[bmax[0]]++;  hist_max[bmax[1]]++;
	hist_max[bmax[2]]++;  hist_max[bmax[3]]++;
	hist_max[bmax[4]]++;  hist_max[bmax[5]]++;
	hist_max[bmax[6]]++;  hist_max[bmax[7]]++;
	hist_max[bmax[8]]++;  hist_max[bmax[9]]++;
	hist_max[bmax[10]]++; hist_max[bmax[11]]++;
	hist_max[bmax[12]]++; hist_max[bmax[13]]++;
	hist_max[bmax[14]]++; hist_max[bmax[15]]++;

	hist_min[bmin[0]]++;  hist_min[bmin[1]]++;
	hist_min[bmin[2]]++;  hist_min[bmin[3]]++;
	hist_min[bmin[4]]++;  hist_min[bmin[5]]++;
	hist_min[bmin[6]]++;  hist_min[bmin[7]]++;
	hist_min[bmin[8]]++;  hist_min[bmin[9]]++;
	hist_min[bmin[10]]++; hist_min[bmin[11]]++;
	hist_min[bmin[12]]++; hist_min[bmin[13]]++;
	hist_min[bmin[14]]++; hist_min[bmin[15]]++;
}

void dv_hdr10_l1_neon_scan_strip(
	const uint8_t *y_plane, const uint8_t *uv_plane,
	uint32_t y_stride, uint32_t uv_stride,
	uint32_t x0, uint32_t x1, uint32_t r_start, uint32_t r_end, uint32_t row_step,
	int32_t c_y, int32_t y_off, int32_t y_bias_plus512,
	int32_t c_vr, int32_t c_ug, int32_t c_vg, int32_t c_ub,
	bool uv_is_nv12,
	uint32_t *hist_max, uint32_t *hist_min,
	uint64_t *sum_max_io, uint16_t *abs_max_io, uint16_t *abs_min_io,
	uint16_t *peak_tiles, uint32_t tile_columns)
{
	const int16x8_t v_128 = vdupq_n_s16(128);
	const int32x4_t v_yoff = vdupq_n_s32(y_off);
	const int32x4_t v_ybias = vdupq_n_s32(y_bias_plus512);
	const int32x4_t v_zero = vdupq_n_s32(0);
	const int32x4_t v_4095 = vdupq_n_s32(4095);
	uint16x8_t v_abs_max = vdupq_n_u16(*abs_max_io);
	uint16x8_t v_abs_min = vdupq_n_u16(*abs_min_io);
	uint64_t sum_max = *sum_max_io;
	uint16_t abs_max = *abs_max_io;
	uint16_t abs_min = *abs_min_io;
	uint32_t r, c;

	for (r = r_start; r < r_end; r += row_step) {
		const uint8_t *ry0 = y_plane + (size_t)r * y_stride;
		const uint8_t *ry1 = ry0 + y_stride;
		const uint8_t *ruv = uv_plane + (size_t)(r >> 1) * uv_stride;
		/* Each 16x16 tile is one vector width by eight row pairs. */
		uint16_t *tile_row = peak_tiles ? peak_tiles +
			((r - r_start) / 16) * tile_columns : NULL;
		uint32x4_t v_row_sum = vdupq_n_u32(0);

		for (c = x0; c + 16 <= x1; c += 16) {
			uint8x8x2_t uv = vld2_u8(ruv + c);
			uint8x8_t v8 = uv_is_nv12 ? uv.val[1] : uv.val[0];
			uint8x8_t u8 = uv_is_nv12 ? uv.val[0] : uv.val[1];

			int16x8_t du16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(u8)), v_128);
			int16x8_t dv16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(v8)), v_128);

			int32x4_t du_lo = vmovl_s16(vget_low_s16(du16));
			int32x4_t du_hi = vmovl_high_s16(du16);
			int32x4_t dv_lo = vmovl_s16(vget_low_s16(dv16));
			int32x4_t dv_hi = vmovl_high_s16(dv16);

			int32x4_t dr_lo = vmulq_n_s32(dv_lo, c_vr);
			int32x4_t dg_lo = vmlaq_n_s32(vmulq_n_s32(du_lo, c_ug), dv_lo, c_vg);
			int32x4_t db_lo = vmulq_n_s32(du_lo, c_ub);
			int32x4_t maxc_lo = vmaxq_s32(dr_lo, vmaxq_s32(dg_lo, db_lo));
			int32x4_t minc_lo = vminq_s32(dr_lo, vminq_s32(dg_lo, db_lo));

			int32x4_t dr_hi = vmulq_n_s32(dv_hi, c_vr);
			int32x4_t dg_hi = vmlaq_n_s32(vmulq_n_s32(du_hi, c_ug), dv_hi, c_vg);
			int32x4_t db_hi = vmulq_n_s32(du_hi, c_ub);
			int32x4_t maxc_hi = vmaxq_s32(dr_hi, vmaxq_s32(dg_hi, db_hi));
			int32x4_t minc_hi = vminq_s32(dr_hi, vminq_s32(dg_hi, db_hi));

			int32x4_t mc0 = vzip1q_s32(maxc_lo, maxc_lo);
			int32x4_t mc1 = vzip2q_s32(maxc_lo, maxc_lo);
			int32x4_t mc2 = vzip1q_s32(maxc_hi, maxc_hi);
			int32x4_t mc3 = vzip2q_s32(maxc_hi, maxc_hi);

			int32x4_t nc0 = vzip1q_s32(minc_lo, minc_lo);
			int32x4_t nc1 = vzip2q_s32(minc_lo, minc_lo);
			int32x4_t nc2 = vzip1q_s32(minc_hi, minc_hi);
			int32x4_t nc3 = vzip2q_s32(minc_hi, minc_hi);
			uint16x8_t pair_peak = tile_row ? vdupq_n_u16(0) : v_abs_max;

			dv_l1_neon_row16(ry0 + c,
					 mc0, mc1, mc2, mc3, nc0, nc1, nc2, nc3,
					 v_yoff, v_ybias, c_y, v_zero, v_4095,
					 hist_max, hist_min,
					 &v_row_sum, &pair_peak, &v_abs_min);
			dv_l1_neon_row16(ry1 + c,
					 mc0, mc1, mc2, mc3, nc0, nc1, nc2, nc3,
					 v_yoff, v_ybias, c_y, v_zero, v_4095,
					 hist_max, hist_min,
					 &v_row_sum, &pair_peak, &v_abs_min);
			if (tile_row) {
				uint32_t tile = (c - x0) / 16;
				uint16_t peak = vmaxvq_u16(pair_peak);

				if (peak > tile_row[tile])
					tile_row[tile] = peak;
				if (peak > abs_max)
					abs_max = peak;
			} else {
				v_abs_max = pair_peak;
			}
		}

		sum_max += (uint64_t)vaddvq_u32(v_row_sum);

		for (; c < x1; c += 2) {
			int32_t u_val = uv_is_nv12 ? ruv[c] : ruv[c + 1];
			int32_t v_val = uv_is_nv12 ? ruv[c + 1] : ruv[c];
			int32_t du = u_val - 128;
			int32_t dv = v_val - 128;
			int32_t dr = dv * c_vr;
			int32_t dg = du * c_ug + dv * c_vg;
			int32_t db = du * c_ub;
			int32_t max_c = dr;
			int32_t min_c = dr;
			uint16_t *tile_peak = tile_row ? tile_row + (c - x0) / 16 : NULL;
			uint8_t ys[4];
			uint32_t k;

			if (dg > max_c)
				max_c = dg;
			if (db > max_c)
				max_c = db;
			if (dg < min_c)
				min_c = dg;
			if (db < min_c)
				min_c = db;

			ys[0] = ry0[c];
			ys[1] = ry0[c + 1];
			ys[2] = ry1[c];
			ys[3] = ry1[c + 1];

			for (k = 0; k < 4; k++) {
				int32_t yb = ((int32_t)ys[k] - y_off) * c_y + y_bias_plus512;
				int32_t pmax = dv_l1_neon_clamp_s32((yb + max_c) >> 10, 0, 4095);
				int32_t pmin = dv_l1_neon_clamp_s32((yb + min_c) >> 10, 0, 4095);

				sum_max += (uint32_t)pmax;
				hist_max[pmax >> 2]++;
				hist_min[pmin >> 2]++;
				if ((uint16_t)pmax > abs_max)
					abs_max = (uint16_t)pmax;
				if (tile_peak && (uint16_t)pmax > *tile_peak)
					*tile_peak = (uint16_t)pmax;
				if ((uint16_t)pmin < abs_min)
					abs_min = (uint16_t)pmin;
			}
		}
	}

	{
		uint16_t vmx = vmaxvq_u16(v_abs_max);
		uint16_t vmn = vminvq_u16(v_abs_min);

		if (vmx > abs_max)
			abs_max = vmx;
		if (vmn < abs_min)
			abs_min = vmn;
	}

	*sum_max_io = sum_max;
	*abs_max_io = abs_max;
	*abs_min_io = abs_min;
}
