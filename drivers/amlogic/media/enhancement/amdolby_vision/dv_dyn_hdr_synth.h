/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef _DV_DYN_HDR_SYNTH_H_
#define _DV_DYN_HDR_SYNTH_H_

#include "dv_hdr10_l1.h"

#define DV_DYN_HDR_T35_MAX_BYTES 512U
#define DV_DYN_HDR_RBSP_MAX_BYTES 512U
#define DV_DYN_HDR_P84_COMPAT_ID 4U
#define DV_DYN_HDR_PERCENTILES 15

struct dv_dyn_hdr_bits {
	const u8 *data;
	u32 pos;
	u32 end;
	bool failed;
};

static inline u32 dv_dyn_hdr_read(struct dv_dyn_hdr_bits *bits, u32 count)
{
	u32 val = 0;

	if (bits->failed || count > 32 || count > bits->end - bits->pos) {
		bits->failed = true;
		return 0;
	}
	while (count--) {
		u32 pos = bits->pos++;

		val = (val << 1) | ((bits->data[pos / 8] >> (7 - pos % 8)) & 1);
	}
	return val;
}

static inline void dv_dyn_hdr_skip(struct dv_dyn_hdr_bits *bits, u32 count)
{
	if (count <= bits->end - bits->pos)
		bits->pos += count;
	else
		bits->failed = true;
}

/* Window 0 covers the whole picture. The other windows are validated/skipped. */
struct dv_hdr10plus_metadata {
	u32 targeted_system_display_maximum_luminance; /* cd/m^2 */
	u32 maxscl[3]; /* tenths of a cd/m^2 */
	u32 average_maxrgb;
	u32 distribution_values[DV_DYN_HDR_PERCENTILES];
	u16 knee_point_x, knee_point_y;
	u16 bezier_curve_anchors[15];
	u16 fraction_bright_pixels;
	u8 distribution_index[DV_DYN_HDR_PERCENTILES];
	u8 num_distribution_maxrgb_percentiles;
	u8 num_bezier_curve_anchors;
	u8 application_version;
	u8 num_windows;
	u8 color_saturation_weight;
	bool tone_mapping_flag;
	bool color_saturation_mapping_flag;
};

static inline void dv_hdr10plus_skip_peak_grid(struct dv_dyn_hdr_bits *bits)
{
	u32 rows, cols;

	if (!dv_dyn_hdr_read(bits, 1))
		return;
	rows = dv_dyn_hdr_read(bits, 5);
	cols = dv_dyn_hdr_read(bits, 5);
	if (rows < 2 || rows > 25 || cols < 2 || cols > 25)
		bits->failed = true;
	dv_dyn_hdr_skip(bits, rows * cols * 4);
}

static inline bool dv_hdr10plus_parse_t35(const u8 *data, u32 size,
					 struct dv_hdr10plus_metadata *out)
{
	static const u8 signature[] = { 0xb5, 0, 0x3c, 0, 1, 4 };
	struct dv_dyn_hdr_bits bits;
	u32 window, i;

	if (!data || !out || size <= sizeof(signature) ||
	    size > DV_DYN_HDR_T35_MAX_BYTES ||
	    memcmp(data, signature, sizeof(signature)))
		return false;
	memset(out, 0, sizeof(*out));
	bits.data = data;
	bits.pos = sizeof(signature) * 8;
	bits.end = size * 8;
	bits.failed = false;
	out->application_version = dv_dyn_hdr_read(&bits, 8);
	out->num_windows = dv_dyn_hdr_read(&bits, 2);
	if (out->application_version > 1 || !out->num_windows)
		return false;

	dv_dyn_hdr_skip(&bits, (out->num_windows - 1) * 153);
	out->targeted_system_display_maximum_luminance = dv_dyn_hdr_read(&bits, 27);
	dv_hdr10plus_skip_peak_grid(&bits);

	for (window = 0; window < out->num_windows; window++) {
		u32 count, idx, value;

		if (window) {
			dv_dyn_hdr_skip(&bits, 4 * 17);
			count = dv_dyn_hdr_read(&bits, 4);
			dv_dyn_hdr_skip(&bits, count * 24 + 10);
			continue;
		}
		for (i = 0; i < 3; i++)
			out->maxscl[i] = dv_dyn_hdr_read(&bits, 17);
		out->average_maxrgb = dv_dyn_hdr_read(&bits, 17);
		count = dv_dyn_hdr_read(&bits, 4);
		out->num_distribution_maxrgb_percentiles = count;
		for (i = 0; i < count; i++) {
			idx = dv_dyn_hdr_read(&bits, 7);
			value = dv_dyn_hdr_read(&bits, 17);
			if (idx > 100)
				return false;
			out->distribution_index[i] = idx;
			out->distribution_values[i] = value;
		}
		out->fraction_bright_pixels = dv_dyn_hdr_read(&bits, 10);
	}

	dv_hdr10plus_skip_peak_grid(&bits);
	for (window = 0; window < out->num_windows; window++) {
		bool tone_mapping = dv_dyn_hdr_read(&bits, 1);
		bool saturation;
		u32 count;

		if (tone_mapping) {
			u16 x = dv_dyn_hdr_read(&bits, 12);
			u16 y = dv_dyn_hdr_read(&bits, 12);

			count = dv_dyn_hdr_read(&bits, 4);
			if (window) {
				dv_dyn_hdr_skip(&bits, count * 10);
			} else {
				out->knee_point_x = x;
				out->knee_point_y = y;
				out->num_bezier_curve_anchors = count;
				for (i = 0; i < count; i++)
					out->bezier_curve_anchors[i] = dv_dyn_hdr_read(&bits, 10);
			}
		}
		saturation = dv_dyn_hdr_read(&bits, 1);
		if (!window) {
			out->tone_mapping_flag = tone_mapping;
			out->color_saturation_mapping_flag = saturation;
			if (saturation)
				out->color_saturation_weight = dv_dyn_hdr_read(&bits, 6);
		} else if (saturation) {
			dv_dyn_hdr_skip(&bits, 6);
		}
	}
	return !bits.failed;
}

struct dv_cuva_spline {
	u8 th_mode, th_enable_mb, enable_strength;
	u16 th_enable, th_delta1, th_delta2;
};

struct dv_cuva_tone_mapping {
	u16 targeted_system_display_maximum_luminance; /* PQ12 */
	u16 m_p, m_a, m_b;
	u8 m_m, m_n, k1, k2, k3, delta_mode, delta;
	bool base_enable;
	u8 num_splines;
	struct dv_cuva_spline splines[2];
};

struct dv_cuva_metadata {
	u16 minimum_maxrgb_pq, average_maxrgb_pq;
	u16 variance_maxrgb_pq, maximum_maxrgb_pq;
	u8 system_start_code;
	bool tone_mapping_mode;
	u8 num_tone_mapping;
	struct dv_cuva_tone_mapping tone_mapping[2];
	bool color_saturation_mapping;
	u8 num_saturation_gains;
	u8 saturation_gains[7];
};

static inline void dv_cuva_read_curve(struct dv_dyn_hdr_bits *bits,
				     struct dv_cuva_tone_mapping *tm)
{
	u32 i;

	tm->targeted_system_display_maximum_luminance = dv_dyn_hdr_read(bits, 12);
	tm->base_enable = dv_dyn_hdr_read(bits, 1);
	if (tm->base_enable) {
		tm->m_p = dv_dyn_hdr_read(bits, 14);
		tm->m_m = dv_dyn_hdr_read(bits, 6);
		tm->m_a = dv_dyn_hdr_read(bits, 10);
		tm->m_b = dv_dyn_hdr_read(bits, 10);
		tm->m_n = dv_dyn_hdr_read(bits, 6);
		tm->k1 = dv_dyn_hdr_read(bits, 2);
		tm->k2 = dv_dyn_hdr_read(bits, 2);
		tm->k3 = dv_dyn_hdr_read(bits, 4);
		tm->delta_mode = dv_dyn_hdr_read(bits, 3);
		tm->delta = dv_dyn_hdr_read(bits, 7);
	}
	if (!dv_dyn_hdr_read(bits, 1))
		return;
	tm->num_splines = dv_dyn_hdr_read(bits, 1) + 1;
	for (i = 0; i < tm->num_splines; i++) {
		struct dv_cuva_spline *s = &tm->splines[i];

		s->th_mode = dv_dyn_hdr_read(bits, 2);
		if (s->th_mode == 0 || s->th_mode == 2)
			s->th_enable_mb = dv_dyn_hdr_read(bits, 8);
		s->th_enable = dv_dyn_hdr_read(bits, 12);
		s->th_delta1 = dv_dyn_hdr_read(bits, 10);
		s->th_delta2 = dv_dyn_hdr_read(bits, 10);
		s->enable_strength = dv_dyn_hdr_read(bits, 8);
	}
}

static inline bool dv_cuva_parse_t35(const u8 *data, u32 size,
				     struct dv_cuva_metadata *out)
{
	static const u8 signature[] = { 0x26, 0, 4, 0 };
	struct dv_dyn_hdr_bits bits;
	u32 i;

	if (!data || !out || size < sizeof(signature) + 2 ||
	    size > DV_DYN_HDR_T35_MAX_BYTES ||
	    memcmp(data, signature, sizeof(signature)) ||
	    (data[4] != 5 && data[4] != 6))
		return false;
	memset(out, 0, sizeof(*out));
	bits.data = data;
	bits.pos = 5 * 8;
	bits.end = size * 8;
	bits.failed = false;
	out->system_start_code = dv_dyn_hdr_read(&bits, 8);
	if (!out->system_start_code || out->system_start_code > 7)
		return false;
	out->minimum_maxrgb_pq = dv_dyn_hdr_read(&bits, 12);
	out->average_maxrgb_pq = dv_dyn_hdr_read(&bits, 12);
	out->variance_maxrgb_pq = dv_dyn_hdr_read(&bits, 12);
	out->maximum_maxrgb_pq = dv_dyn_hdr_read(&bits, 12);
	if (out->minimum_maxrgb_pq > out->average_maxrgb_pq ||
	    out->average_maxrgb_pq > out->maximum_maxrgb_pq)
		return false;
	out->tone_mapping_mode = dv_dyn_hdr_read(&bits, 1);
	if (out->tone_mapping_mode) {
		out->num_tone_mapping = dv_dyn_hdr_read(&bits, 1) + 1;
		for (i = 0; i < out->num_tone_mapping; i++)
			dv_cuva_read_curve(&bits, &out->tone_mapping[i]);
	}
	out->color_saturation_mapping = dv_dyn_hdr_read(&bits, 1);
	if (out->color_saturation_mapping) {
		out->num_saturation_gains = dv_dyn_hdr_read(&bits, 3);
		for (i = 0; i < out->num_saturation_gains; i++)
			out->saturation_gains[i] = dv_dyn_hdr_read(&bits, 8);
	}
	return !bits.failed;
}

enum dv_hdr10plus_peak_source {
	DV_HDR10PLUS_HISTOGRAM,
	DV_HDR10PLUS_HISTOGRAM_99,
	DV_HDR10PLUS_MAXSCL,
	DV_HDR10PLUS_MAXSCL_LUMINANCE,
	DV_HDR10PLUS_HISTOGRAM_PLUS,
};

static inline void dv_hdr10plus_set_l1(const struct dv_hdr10plus_metadata *m,
				       u8 source, struct dv_hdr10_l1_rpu_params *p)
{
	static const u8 bins[] = { 0, 3, 4, 5, 6, 7, 8 };
	static const u16 weights[] = { 2400, 4900, 5000, 4000, 2000, 998, 498 };
	u32 count = m->num_distribution_maxrgb_percentiles;
	u32 i, peak = 0;
	u16 avg_pq, src_max;

	/* Convert ST 2094-40 MaxRGB from 0.1-nit to 0.0001-nit units. */
	switch (source) {
	case DV_HDR10PLUS_HISTOGRAM:
	case DV_HDR10PLUS_HISTOGRAM_PLUS:
		for (i = 0; i < count; i++)
			if (m->distribution_values[i] > peak)
				peak = m->distribution_values[i];
		peak *= 1000;
		break;
	case DV_HDR10PLUS_HISTOGRAM_99:
		if (count)
			peak = m->distribution_values[count - 1] * 1000;
		break;
	case DV_HDR10PLUS_MAXSCL:
		for (i = 0; i < 3; i++)
			if (m->maxscl[i] > peak)
				peak = m->maxscl[i];
		peak *= 1000;
		break;
	case DV_HDR10PLUS_MAXSCL_LUMINANCE:
		peak = (2627ULL * m->maxscl[0] + 6780ULL * m->maxscl[1] +
			593ULL * m->maxscl[2] + 5ULL) / 10ULL;
		break;
	}

	src_max = p->source_max_pq < 2081 ? 3079 :
		  dv_l1_clamp_u16(p->source_max_pq, 2081, 4095);
	p->source_max_pq = src_max;
	p->max_pq = dv_l1_clamp_u16(peak ? dv_hdr10_l1_nits_to_pq12(peak) :
				    src_max, 2081, src_max);
	if (source == DV_HDR10PLUS_HISTOGRAM_PLUS && count == 9 &&
	    m->distribution_index[1] == 5 && m->distribution_index[2] == 10) {
		u32 weighted_pq = 10000;

		for (i = 0; i < sizeof(bins); i++)
			weighted_pq += weights[i] * dv_hdr10_l1_nits_to_pq12(
				m->distribution_values[bins[i]] * 1000);
		avg_pq = weighted_pq / 20000;
	} else {
		avg_pq = dv_hdr10_l1_nits_to_pq12(m->average_maxrgb * 1000);
	}
	p->avg_pq = dv_l1_clamp_u16(avg_pq, 819, p->max_pq - 1);
	p->min_pq = dv_l1_clamp_u16(p->source_min_pq, 0, p->avg_pq);
	dv_hdr10_l1_normalize_rpu_params(p);
}

static inline void dv_cuva_set_l1(const struct dv_cuva_metadata *m,
				  struct dv_hdr10_l1_rpu_params *p)
{
	p->min_pq = m->minimum_maxrgb_pq;
	p->max_pq = m->maximum_maxrgb_pq;
	p->avg_pq = m->average_maxrgb_pq;
	dv_hdr10_l1_normalize_rpu_params(p);
}

/*
 * Profile 8.4 reshape tables from quietvoid/dovi_tool Profile84
 * (c59b3cf1e64dc052910f13c3e4687829be53581a), based on an iPhone 13 RPU.
 * The pivot deltas, polynomial segments and MMR order belong together.
 *
 * Copyright (c) 2026 quietvoid
 *
 * Permission is hereby granted, free of charge, to any person obtaining a copy
 * of this software and associated documentation files (the "Software"), to deal
 * in the Software without restriction, including without limitation the rights
 * to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
 * copies of the Software, and to permit persons to whom the Software is
 * furnished to do so, subject to the following conditions:
 *
 * The above copyright notice and this permission notice shall be included in all
 * copies or substantial portions of the Software.
 *
 * THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
 * IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
 * FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
 * AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
 * LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
 * OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
 * SOFTWARE.
 */
struct dv_p84_coef {
	s16 integer;
	u32 fraction;
};

static inline void dv_p84_put_coef(struct dv_l1_bsw *w, struct dv_p84_coef c)
{
	dv_l1_bsw_put_se(w, c.integer);
	dv_l1_bsw_putn(w, c.fraction, 23);
}

static inline void dv_p84_write_curves(struct dv_l1_bsw *w)
{
	static const u16 y_pivot_deltas[] = { 63, 69, 230, 256, 256, 37, 16, 8, 7 };
	static const struct dv_p84_coef y_coef[8][3] = {
		{{-1, 7978928}, {1, 8332855}, {-3, 4889184}},
		{{-1, 8269552}, {1, 5186604}, {-2, 3909327}},
		{{0, 1317527}, {0, 5338528}, {-1, 7440486}},
		{{0, 2119979}, {0, 2065496}, {0, 2288524}},
		{{0, 7982780}, {-2, 5409990}, {1, 1585336}},
		{{6, 3460436}, {-14, 3197328}, {8, 615464}},
		{{13, 3921968}, {-30, 6820672}, {16, 5546752}},
		{{28, 1947392}, {-62, 1244640}, {34, 6094272}},
	};
	static const struct dv_p84_coef mmr_constant[] = {{1, 1150183}, {-2, 6266112}};
	static const struct dv_p84_coef uv_coef[2][3][7] = {
		{
			{{-1, 87355}, {-2, 6228986}, {-5, 642500}, {2, 1023296},
			 {5, 6569512}, {9, 5128216}, {-12, 4317296}},
			{{-1, 8299905}, {-1, 5819931}, {3, 2324124}, {-1, 7273546},
			 {-5, 1562484}, {-12, 3679480}, {18, 6357360}},
			{{-1, 8172981}, {0, 3261951}, {-2, 5970055}, {0, 927142},
			 {2, 3525840}, {7, 5110348}, {-19, 6236848}},
		}, {
			{{4, 193104}, {0, 5369128}, {5, 2553116}, {-2, 8009648},
			 {-8, 2772020}, {-1, 3122453}, {1, 2961581}},
			{{-4, 6769788}, {-1, 2565605}, {-6, 7864496}, {1, 4777288},
			 {12, 649616}, {0, 7036536}, {-4, 1666406}},
			{{1, 406265}, {0, 2901521}, {2, 2680224}, {-1, 146340},
			 {-8, 1008052}, {-1, 4366810}, {4, 5080852}},
		}
	};
	u32 i, j, order;

	dv_l1_bsw_put_ue(w, 7); /* 9 luma pivots */
	for (i = 0; i < 9; i++)
		dv_l1_bsw_putn(w, y_pivot_deltas[i], 10);
	for (i = 0; i < 2; i++) {
		dv_l1_bsw_put_ue(w, 0);
		dv_l1_bsw_putn(w, 0, 10);
		dv_l1_bsw_putn(w, 1023, 10);
	}
	dv_l1_bsw_put_ue(w, 0); /* num_x_partitions_minus1 */
	dv_l1_bsw_put_ue(w, 0); /* num_y_partitions_minus1 */

	for (i = 0; i < 8; i++) {
		dv_l1_bsw_put_ue(w, 0); /* polynomial */
		dv_l1_bsw_put_ue(w, 1); /* second order; no linear flag for this order */
		for (j = 0; j < 3; j++)
			dv_p84_put_coef(w, y_coef[i][j]);
	}
	for (i = 0; i < 2; i++) {
		dv_l1_bsw_put_ue(w, 1); /* MMR */
		dv_l1_bsw_putn(w, 2, 2); /* third order */
		dv_p84_put_coef(w, mmr_constant[i]);
		for (order = 0; order < 3; order++)
			for (j = 0; j < 7; j++)
				dv_p84_put_coef(w, uv_coef[i][order][j]);
	}
}

static inline u32 dv_dyn_hdr_build_p84_rbsp(
	const struct dv_hdr10_l1_rpu_params *p, u8 *out_buf, u32 out_cap)
{
	/* CCID 4 describes the HLG base layer, outside the raw RPU syntax. */
	if (!p || p->full_range)
		return 0;
	return dv_hdr10_l1_build_rbsp(p, out_buf, out_cap, dv_p84_write_curves);
}

static inline u32 dv_dyn_hdr_build_p84_rpu(
	const struct dv_hdr10_l1_rpu_params *p, u8 *out_buf, u32 out_cap)
{
	u8 rbsp[DV_DYN_HDR_RBSP_MAX_BYTES];
	u32 size = dv_dyn_hdr_build_p84_rbsp(p, rbsp, sizeof(rbsp));

	return dv_l1_rbsp_to_nalu(rbsp, size, out_buf, out_cap);
}

#endif /* _DV_DYN_HDR_SYNTH_H_ */
