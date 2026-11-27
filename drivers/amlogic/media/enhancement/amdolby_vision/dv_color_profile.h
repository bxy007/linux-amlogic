/* SPDX-License-Identifier: GPL-2.0 */
#ifndef DV_COLOR_PROFILE_H
#define DV_COLOR_PROFILE_H

#include "dv_hdr10_encoding.h"

/* Unified Core3 output color/white-point/SDR-luminance profile engine.
 * Pure 64-bit fixed-point Q20 math (zero floating point, overflow-safe).
 *
 * Modes:
 *   DV_CP_MODE_DV  (1): LLDV native primaries + Bradford white-point adaptation
 *   DV_CP_MODE_HDR (2): VSVDB primaries -> BT.2020 HDR10 + Bradford white point
 *   DV_CP_MODE_SDR (3): VSVDB primaries -> target SDR gamut + Bradford WP
 *                       + (100 / L_max_actual) linear scaling for Core3 mode 3
 *                       hardwired 0.005..100 nit BT.1886 OETF.
 */

enum dv_color_profile_mode {
	DV_CP_MODE_OFF = 0,
	DV_CP_MODE_DV  = 1,
	DV_CP_MODE_HDR = 2,
	DV_CP_MODE_SDR = 3,
};

enum dv_color_gamut_id {
	DV_GAMUT_DISPLAY  = 0,
	DV_GAMUT_BT709    = 1,
	DV_GAMUT_P3       = 2,
	DV_GAMUT_BT2020   = 3,
	DV_GAMUT_ADOBERGB = 4,
	DV_GAMUT_CUSTOM   = 5,
};

#define DV_CP_D65_X 3127U
#define DV_CP_D65_Y 3290U
#define DV_CP_Q20   (1 << 20)

struct dv_color_profile_req {
	u8  mode;
	u8  enable;
	u8  gamut;
	u8  hdr_dovi5;
	u16 wp_x;         /* 1e-4 CIE xy units (3127 = 0.3127) */
	u16 wp_y;         /* 1e-4 CIE xy units (3290 = 0.3290) */
	u16 sdr_max_nits; /* requested SDR peak nits (fallback if dm3[11] invalid) */
	u16 prim[6];      /* custom primaries in 1e-4 units: rx,ry,gx,gy,bx,by */
};

struct dv_color_profile_cache {
	u8  vsvdb[32];
	u32 vsvdb_size;
	struct dv_color_profile_req req;
	u32 generation;
	bool initialized;
	bool valid;
	bool identity;
	bool sdr_fallback;
	s32 color_mat[9]; /* Q20 color+WP matrix (before SDR lum scaling) */
	s32 eff_mat[9];   /* Q20 effective matrix last applied to b2a */
	u32 last_lmax_q18;
	u32 last_scale;
	int status;       /* 0=bypass, 1=applied, -1=bad VSVDB/param, -2=overflow */
};

/* Exact 12-bit limited-range RGB->YCbCr post-matrix coefficients (Q15,
 * packed in Core3 dm3[18..25] format expected by enable_rgb_to_yuv_matrix_for_dvll).
 * Row sums in Q12: Y = 3504 (219<<4), Cb = 0, Cr = 0; Y offset = 256 (16<<4).
 */
static const u32 dv_post_mtx_bt709_12b[8] = {
	0x174807e8U, 0x38004e50U, 0xd4d5f32bU, 0x3800faddU,
	0x000fcd23U, 0x00000100U, 0x00000800U, 0x00000800U
};

static const u32 dv_post_mtx_bt2020_12b[8] = {
	0x1cc4067eU, 0x38004a3eU, 0xd7a3f05dU, 0x3800fb7fU,
	0x000fcc81U, 0x00000100U, 0x00000800U, 0x00000800U
};

static inline void dv_cp_req_reset(struct dv_color_profile_req *req)
{
	memset(req, 0, sizeof(*req));
	req->mode = DV_CP_MODE_OFF;
	req->gamut = DV_GAMUT_BT709;
	req->wp_x = DV_CP_D65_X;
	req->wp_y = DV_CP_D65_Y;
	req->sdr_max_nits = 100;
}

static inline bool dv_cp_wp_is_d65(const struct dv_color_profile_req *req)
{
	return req->wp_x == DV_CP_D65_X && req->wp_y == DV_CP_D65_Y;
}

static void dv_cp_mul3_q20(const s32 a[9], const s32 b[9], s32 out[9])
{
	s32 tmp[9];
	int r, c, k;

	for (r = 0; r < 3; r++) {
		for (c = 0; c < 3; c++) {
			s64 sum = 0;

			for (k = 0; k < 3; k++)
				sum += (s64)a[r * 3 + k] * b[k * 3 + c];
			tmp[r * 3 + c] = (s32)dv_hdr10_round_div(sum, DV_CP_Q20);
		}
	}
	memcpy(out, tmp, sizeof(tmp));
}

/* Build RGB->XYZ (Q20) for primaries xy[6] in 1e-4 units at D65 white. */
static bool dv_cp_rgb_to_xyz_1e4(const s32 xy[6], s32 xyz[9])
{
	static const s32 d65[3] = { 3127, 3290, 3583 };
	s32 p[9], rep[9];
	s64 det, weight;
	int row, col;

	for (col = 0; col < 3; col++) {
		if (xy[2 * col] <= 0 || xy[2 * col + 1] <= 0 ||
		    xy[2 * col] + xy[2 * col + 1] > 10000)
			return false;
		p[col]     = xy[2 * col];
		p[3 + col] = xy[2 * col + 1];
		p[6 + col] = 10000 - xy[2 * col] - xy[2 * col + 1];
	}
	det = dv_hdr10_det(p);
	/* |det| <= 1e12; require triangle area >= 0.01 */
	if (det > -10000000000LL && det < 10000000000LL)
		return false;

	for (col = 0; col < 3; col++) {
		memcpy(rep, p, sizeof(p));
		for (row = 0; row < 3; row++)
			rep[3 * row + col] = d65[row];
		/* |det(rep)| <= 1e12, * 2^20 <= 1.05e18 < S64_MAX */
		weight = dv_hdr10_round_div(dv_hdr10_det(rep) * (s64)DV_CP_Q20, det);
		if (weight <= 0 || weight > (3LL << 20))
			return false;
		for (row = 0; row < 3; row++)
			xyz[row * 3 + col] = (s32)dv_hdr10_round_div(
				(s64)p[row * 3 + col] * weight, d65[1]);
	}
	return true;
}

/* Invert a 3x3 Q20 matrix (such as RGB->XYZ) into Q20. */
static bool dv_cp_invert_q20(const s32 m[9], s32 inv[9])
{
	s32 cof[9];
	s64 det_q20;
	int r, c;

	cof[0] = (s32)dv_hdr10_round_div((s64)m[4] * m[8] - (s64)m[5] * m[7], DV_CP_Q20);
	cof[1] = (s32)dv_hdr10_round_div((s64)m[5] * m[6] - (s64)m[3] * m[8], DV_CP_Q20);
	cof[2] = (s32)dv_hdr10_round_div((s64)m[3] * m[7] - (s64)m[4] * m[6], DV_CP_Q20);
	cof[3] = (s32)dv_hdr10_round_div((s64)m[2] * m[7] - (s64)m[1] * m[8], DV_CP_Q20);
	cof[4] = (s32)dv_hdr10_round_div((s64)m[0] * m[8] - (s64)m[2] * m[6], DV_CP_Q20);
	cof[5] = (s32)dv_hdr10_round_div((s64)m[1] * m[6] - (s64)m[0] * m[7], DV_CP_Q20);
	cof[6] = (s32)dv_hdr10_round_div((s64)m[1] * m[5] - (s64)m[2] * m[4], DV_CP_Q20);
	cof[7] = (s32)dv_hdr10_round_div((s64)m[2] * m[3] - (s64)m[0] * m[5], DV_CP_Q20);
	cof[8] = (s32)dv_hdr10_round_div((s64)m[0] * m[4] - (s64)m[1] * m[3], DV_CP_Q20);

	det_q20 = dv_hdr10_round_div(
		(s64)m[0] * cof[0] + (s64)m[1] * cof[1] + (s64)m[2] * cof[2],
		DV_CP_Q20);
	if (det_q20 > -4096 && det_q20 < 4096)
		return false;

	for (r = 0; r < 3; r++) {
		for (c = 0; c < 3; c++) {
			s64 v = dv_hdr10_round_div((s64)cof[c * 3 + r] * DV_CP_Q20, det_q20);

			if (v < -(8LL << 20) || v > (8LL << 20))
				return false;
			inv[r * 3 + c] = (s32)v;
		}
	}
	return true;
}

/* Bradford chromatic adaptation matrix from D65 to target white (wx, wy) in Q20.
 * Maps D65 white to target white on a D65-calibrated display (e.g. WOLED AWP).
 */
static bool dv_cp_bradford_q20(u16 wx, u16 wy, s32 cat[9])
{
	static const s32 m_bfd[9] = {
		  938580,  279341, -169240,
		 -786642, 1796735,   38483,
		   40790,  -71827, 1079614
	};
	static const s32 m_bfd_inv[9] = {
		 1034937, -154198,  167733,
		  453305,  543540,   51686,
		   -8943,   41988, 1015532
	};
	s32 xyz_src[3], xyz_dst[3], cone_src[3], cone_dst[3], gain[3];
	s32 scaled[9];
	int r, c;

	if (wx == DV_CP_D65_X && wy == DV_CP_D65_Y) {
		memset(cat, 0, 9 * sizeof(*cat));
		cat[0] = cat[4] = cat[8] = DV_CP_Q20;
		return true;
	}
	if (wx < 2000 || wx > 4500 || wy < 2000 || wy > 4500 ||
	    (u32)wx + (u32)wy >= 9500)
		return false;

	xyz_src[0] = (s32)dv_hdr10_round_div((s64)DV_CP_D65_X * DV_CP_Q20, DV_CP_D65_Y);
	xyz_src[1] = DV_CP_Q20;
	xyz_src[2] = (s32)dv_hdr10_round_div(
		(s64)(10000 - DV_CP_D65_X - DV_CP_D65_Y) * DV_CP_Q20, DV_CP_D65_Y);

	xyz_dst[0] = (s32)dv_hdr10_round_div((s64)wx * DV_CP_Q20, wy);
	xyz_dst[1] = DV_CP_Q20;
	xyz_dst[2] = (s32)dv_hdr10_round_div(
		(s64)(10000 - wx - wy) * DV_CP_Q20, wy);

	for (r = 0; r < 3; r++) {
		s64 s0 = 0, s1 = 0;

		for (c = 0; c < 3; c++) {
			s0 += (s64)m_bfd[r * 3 + c] * xyz_src[c];
			s1 += (s64)m_bfd[r * 3 + c] * xyz_dst[c];
		}
		cone_src[r] = (s32)dv_hdr10_round_div(s0, DV_CP_Q20);
		cone_dst[r] = (s32)dv_hdr10_round_div(s1, DV_CP_Q20);
		if (cone_src[r] < 4096 || cone_dst[r] < 4096)
			return false;
		gain[r] = (s32)dv_hdr10_round_div((s64)cone_dst[r] * DV_CP_Q20, cone_src[r]);
	}

	for (r = 0; r < 3; r++)
		for (c = 0; c < 3; c++)
			scaled[r * 3 + c] = (s32)dv_hdr10_round_div(
				(s64)gain[r] * m_bfd[r * 3 + c], DV_CP_Q20);

	dv_cp_mul3_q20(m_bfd_inv, scaled, cat);
	return true;
}

static bool dv_cp_select_dst_primaries(const struct dv_color_profile_req *req,
				       const s32 src_xy[6], s32 dst_xy[6])
{
	static const s32 p_bt709[6]    = { 6400, 3300, 3000, 6000, 1500,  600 };
	static const s32 p_p3[6]       = { 6800, 3200, 2650, 6900, 1500,  600 };
	static const s32 p_bt2020[6]   = { 7080, 2920, 1700, 7970, 1310,  460 };
	static const s32 p_adobergb[6] = { 6400, 3300, 2100, 7100, 1500,  600 };
	int i;

	if (req->mode == DV_CP_MODE_DV) {
		memcpy(dst_xy, src_xy, 6 * sizeof(*dst_xy));
		return true;
	}
	if (req->mode == DV_CP_MODE_HDR) {
		memcpy(dst_xy, p_bt2020, 6 * sizeof(*dst_xy));
		return true;
	}
	switch (req->gamut) {
	case DV_GAMUT_DISPLAY:
		memcpy(dst_xy, src_xy, 6 * sizeof(*dst_xy));
		return true;
	case DV_GAMUT_BT709:
		memcpy(dst_xy, p_bt709, 6 * sizeof(*dst_xy));
		return true;
	case DV_GAMUT_P3:
		memcpy(dst_xy, p_p3, 6 * sizeof(*dst_xy));
		return true;
	case DV_GAMUT_BT2020:
		memcpy(dst_xy, p_bt2020, 6 * sizeof(*dst_xy));
		return true;
	case DV_GAMUT_ADOBERGB:
		memcpy(dst_xy, p_adobergb, 6 * sizeof(*dst_xy));
		return true;
	case DV_GAMUT_CUSTOM:
		for (i = 0; i < 6; i++)
			dst_xy[i] = req->prim[i];
		return true;
	default:
		return false;
	}
}

static bool dv_cp_build_color_matrix(const u8 vsvdb[32], u32 size,
				     const struct dv_color_profile_req *req,
				     s32 out[9], bool *is_identity)
{
	s32 src_q12[6], src_xy[6], dst_xy[6];
	s32 m_src[9], m_dst[9], inv_dst[9], cat[9], tmp[9], res[9];
	s32 row_sum[3], max_rs;
	bool d65 = dv_cp_wp_is_d65(req);
	int i, r;

	*is_identity = false;
	if (!dv_hdr10_primaries(vsvdb, size, src_q12))
		return false;
	for (i = 0; i < 6; i++)
		src_xy[i] = (s32)dv_hdr10_round_div((s64)src_q12[i] * 10000, 4096);
	/* Rounding both coordinates up on x + y == 1 can give 10001. */
	for (i = 0; i < 6; i += 2)
		if (src_xy[i] + src_xy[i + 1] > 10000)
			src_xy[i + 1] = 10000 - src_xy[i];

	if (!dv_cp_rgb_to_xyz_1e4(src_xy, m_src) ||
	    !dv_cp_select_dst_primaries(req, src_xy, dst_xy))
		return false;

	if (d65 && memcmp(src_xy, dst_xy, sizeof(src_xy)) == 0) {
		memset(out, 0, 9 * sizeof(*out));
		out[0] = out[4] = out[8] = DV_CP_Q20;
		*is_identity = true;
		return true;
	}

	if (!dv_cp_rgb_to_xyz_1e4(dst_xy, m_dst))
		return false;
	if (!dv_cp_invert_q20(m_dst, inv_dst))
		return false;
	if (!dv_cp_bradford_q20(req->wp_x, req->wp_y, cat))
		return false;

	dv_cp_mul3_q20(cat, m_src, tmp);
	dv_cp_mul3_q20(inv_dst, tmp, res);

	for (i = 0; i < 9; i++) {
		if (res[i] < -(8 << 20) || res[i] > (8 << 20))
			return false;
	}

	max_rs = 0;
	for (r = 0; r < 3; r++) {
		row_sum[r] = res[r * 3] + res[r * 3 + 1] + res[r * 3 + 2];
		if (row_sum[r] > max_rs)
			max_rs = row_sum[r];
	}

	if (d65) {
		for (r = 0; r < 3; r++) {
			if (row_sum[r] < DV_CP_Q20 - 128 ||
			    row_sum[r] > DV_CP_Q20 + 128)
				return false;
			res[r * 3 + r] += DV_CP_Q20 - row_sum[r];
		}
	} else {
		/* Normalize so peak white channel hits 1.0 without clipping. */
		if (max_rs < (DV_CP_Q20 >> 2))
			return false;
		for (i = 0; i < 9; i++) {
			s64 v = dv_hdr10_round_div((s64)res[i] * DV_CP_Q20, max_rs);

			if (v < -(8LL << 20) || v > (8LL << 20))
				return false;
			res[i] = (s32)v;
		}
	}

	memcpy(out, res, sizeof(res));
	return true;
}

/* Multiply Core3 signed 16-bit B2A by Q20 matrix with optional luminance scale
 * and automatic fractional-scale selection (scale 12 -> 13 when headroom allows,
 * or down to 11/10 if ever needed to prevent saturation).
 */
static bool dv_cp_convert_b2a(const u32 original[5], const s32 mat_q20[9],
			      s32 lum_scale_q20, bool allow_scale_up,
			      u32 converted[5], s32 eff_out[9], u32 *scale_out)
{
	s32 coeff[9], eff[9], result[9];
	s64 raw[9];
	u32 orig_scale = original[4] >> 16;
	u32 chosen_scale;
	s64 max_abs = 0;
	int r, c, k, i;

	memcpy(converted, original, 5 * sizeof(*original));
	if (orig_scale > 15)
		return false;

	for (i = 0; i < 9; i++) {
		s64 e = (lum_scale_q20 == DV_CP_Q20) ? (s64)mat_q20[i] :
			dv_hdr10_round_div((s64)mat_q20[i] * lum_scale_q20, DV_CP_Q20);

		if (e < -(8LL << 20) || e > (8LL << 20))
			return false;
		eff[i] = (s32)e;
		coeff[i] = (s16)(original[i / 2] >> (16 * (i & 1)));
	}

	for (r = 0; r < 3; r++) {
		for (c = 0; c < 3; c++) {
			s64 sum = 0;

			for (k = 0; k < 3; k++)
				sum += (s64)eff[r * 3 + k] * coeff[k * 3 + c];
			raw[r * 3 + c] = sum;
			if (sum > max_abs)
				max_abs = sum;
			else if (-sum > max_abs)
				max_abs = -sum;
		}
	}

	chosen_scale = orig_scale;
	if (allow_scale_up && chosen_scale < 13) {
		/* Check if +1 fractional bit (12 -> 13) fits safely within signed 16-bit. */
		s64 test_max = (max_abs + (1LL << 18)) >> 19;

		if (test_max <= 32760)
			chosen_scale = orig_scale + 1;
	}
	while (chosen_scale > 10) {
		int shift = 20 + (int)orig_scale - (int)chosen_scale;
		s64 rounded_max = (shift > 0) ?
			((max_abs + (1LL << (shift - 1))) >> shift) :
			(max_abs << (-shift));

		if (rounded_max <= 32767)
			break;
		chosen_scale--;
	}

	{
		int shift = 20 + (int)orig_scale - (int)chosen_scale;

		for (i = 0; i < 9; i++) {
			s64 s = raw[i];
			s64 v;

			if (shift > 0) {
				s64 half = 1LL << (shift - 1);

				v = s >= 0 ? ((s + half) >> shift) :
					-((-s + half) >> shift);
			} else {
				v = s << (-shift);
			}
			if (v < -32768 || v > 32767)
				return false;
			result[i] = (s32)v;
		}
	}

	for (i = 0; i < 4; i++)
		converted[i] = (u16)result[2 * i] |
			((u32)(u16)result[2 * i + 1] << 16);
	converted[4] = (original[4] & 0xfff00000U) |
		((chosen_scale & 0x0fU) << 16) | (u16)result[8];
	if (eff_out)
		memcpy(eff_out, eff, sizeof(eff));
	if (scale_out)
		*scale_out = chosen_scale;
	return true;
}

static int dv_cp_update(struct dv_color_profile_cache *cache, u32 dm[26],
			const struct dv_color_profile_req *req,
			const u8 vsvdb[32], u32 size)
{
	static const s32 identity[9] = {
		DV_CP_Q20, 0, 0, 0, DV_CP_Q20, 0, 0, 0, DV_CP_Q20
	};
	u32 converted[5];
	s32 lum_scale_q20 = DV_CP_Q20;
	u32 lmax_q18 = dm[11];
	u32 out_scale = (dm[9] >> 16) & 0x0f;
	bool allow_scale_up = false;
	int status;

	if (!req || !req->enable || req->mode == DV_CP_MODE_OFF) {
		cache->status = 0;
		return 0;
	}

	/* Refresh cached color+WP matrix only when VSVDB or profile request changes. */
	if (!cache->initialized || cache->vsvdb_size != size ||
	    memcmp(cache->vsvdb, vsvdb, sizeof(cache->vsvdb)) != 0 ||
	    memcmp(&cache->req, req, sizeof(*req)) != 0) {
		memcpy(cache->vsvdb, vsvdb, sizeof(cache->vsvdb));
		cache->vsvdb_size = size;
		cache->req = *req;
		cache->initialized = true;
		cache->generation++;
		memset(cache->color_mat, 0, sizeof(cache->color_mat));
		cache->valid = dv_cp_build_color_matrix(
			vsvdb, size, req, cache->color_mat, &cache->identity);
		cache->sdr_fallback = !cache->valid && req->mode == DV_CP_MODE_SDR;
		if (cache->sdr_fallback) {
			struct dv_color_profile_req fallback = *req;

			fallback.gamut = DV_GAMUT_BT709;
			fallback.wp_x = DV_CP_D65_X;
			fallback.wp_y = DV_CP_D65_Y;
			if (!dv_cp_build_color_matrix(vsvdb, size, &fallback,
						      cache->color_mat, &cache->identity))
				memcpy(cache->color_mat, identity, sizeof(identity));
		}
	}

	if (!cache->valid && !cache->sdr_fallback) {
		cache->status = -1;
		return -1;
	}

	if (req->mode == DV_CP_MODE_SDR) {
		/* Core3 mode 3 hardwires BT.1886 OETF to 0.005..100 nits.
		 * Scale b2a by (100 / L_max_actual) so all highlights map to [0, 1].
		 */
		if (lmax_q18 < (50U << 18) || lmax_q18 > (10000U << 18)) {
			u32 fallback = req->sdr_max_nits ? req->sdr_max_nits : 100U;

			lmax_q18 = fallback << 18;
		}
		lum_scale_q20 = (s32)dv_hdr10_round_div(100LL << 38, (s64)lmax_q18);
		allow_scale_up = true;
	} else if (cache->identity) {
		cache->last_lmax_q18 = lmax_q18;
		cache->last_scale = out_scale;
		memcpy(cache->eff_mat, cache->color_mat, sizeof(cache->eff_mat));
		cache->status = 0;
		return 0;
	}

	status = cache->sdr_fallback ? -1 : 1;
	if (!dv_cp_convert_b2a(dm + 5, cache->color_mat, lum_scale_q20,
			       allow_scale_up, converted, cache->eff_mat,
			       &out_scale)) {
		/* Even when the requested colour transform cannot be represented,
		 * keep the separate SDR luminance normalization if it fits. */
		status = -2;
		if (req->mode != DV_CP_MODE_SDR ||
		    !dv_cp_convert_b2a(dm + 5, identity, lum_scale_q20, true,
				       converted, cache->eff_mat, &out_scale)) {
			cache->status = status;
			return status;
		}
	}

	memcpy(dm + 5, converted, sizeof(converted));
	if (req->mode == DV_CP_MODE_SDR) {
		dm[10] = 0;
		dm[11] = 100U << 18;
	}
	cache->last_lmax_q18 = lmax_q18;
	cache->last_scale = out_scale;
	cache->status = status;
	return status;
}

#endif
