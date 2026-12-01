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
#define DV_HDR10_L1_DEFAULT_PCT    99980
#define DV_HDR10_L1_PEAK_TILE      16U
#define DV_HDR10_L1_PEAK_TILES_MAX (128U * 68U) /* 2048x1088 */
#define DV_HDR10_L1_HALF_PEAK_POP  8U
#define DV_HDR10_L1_HALF_PEAK_LIFT 256U /* PQ12 */
#define DV_HDR10_L1_HALF_PEAK_MIN  2081U /* Approximately 100 nit */
#define DV_HDR10_L1_PEAK_PAIR_GAP   192U /* PQ12 */
#define DV_HDR10_L1_PEAK_PAIR_LIFT  128U /* PQ12 */
#define DV_HDR10_L1_PEAK_PAIR_Y_GAP 6U   /* 8-bit luma */
#define DV_HDR10_L1_SCENE_BLEND_LOW  41U  /* 1% PQ */
#define DV_HDR10_L1_SCENE_BLEND_HIGH 123U /* 3% PQ */
#define DV_HDR10_L1_RPU_MAX_BYTES  256
#define DV_HDR10_L9_BT2020         2
#define DV_HDR10_L9_CUSTOM         255

typedef void (*dv_hdr10_l1_scan_fn)(
	const u8 *y_plane, const u8 *uv_plane,
	u32 y_stride, u32 uv_stride,
	u32 x0, u32 x1, u32 y0, u32 y1, u32 row_step,
	bool full_range, bool uv_is_nv12, s32 y_bias_q10,
	u32 *hist_max, u32 *hist_min,
	u64 *sum_max_pq_out, u16 *abs_max_out, u16 *abs_min_out, u16 *peak_tiles);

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
	u16 prev_avg_pq;
	u16 prev_max_pq;
	u16 prev_cdf[DV_HDR10_L1_SIG_BINS];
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
	u8 l9_primaries;
	u8 full_range;   /* 0 = limited (SMPTE), 1 = full range */
	u16 l9_xy[4][2]; /* R, G, B, white, in units of 1/32767 */
};

static inline s64 dv_l1_xy_cross(const u32 a[2], const u32 b[2], const u32 p[2])
{
	return ((s64)b[0] - a[0]) * ((s64)p[1] - a[1]) -
	       ((s64)b[1] - a[1]) * ((s64)p[0] - a[0]);
}

/* Mastering coordinates arrive in ST 2086 units of 1/50000. */
static inline void dv_hdr10_l1_set_l9(struct dv_hdr10_l1_rpu_params *p,
				     const u32 xy[4][2])
{
	/* CMv4.0 preset indices 0–5, in order. */
	static const u16 presets[][4][2] = {
		{{34000,16000}, {13250,34500}, {7500,3000}, {15635,16450}}, /* P3-D65 */
		{{32000,16500}, {15000,30000}, {7500,3000}, {15635,16450}}, /* BT.709 */
		{{35400,14600}, {8500,39850}, {6550,2300}, {15635,16450}}, /* BT.2020 */
		{{31500,17000}, {15500,29750}, {7750,3500}, {15635,16450}}, /* SMPTE-C */
		{{32000,16500}, {14500,30000}, {7500,3000}, {15635,16450}}, /* BT.601 PAL */
		{{34000,16000}, {13250,34500}, {7500,3000}, {15700,17550}}, /* DCI-P3 */
	};
	u32 i, j, k;

	p->l9_primaries = DV_HDR10_L9_BT2020;
	for (i = 0; i < 4; i++) {
		if (!xy[i][0] || xy[i][0] > 50000 || !xy[i][1] ||
		    xy[i][1] > 50000 || xy[i][0] + xy[i][1] > 50001)
			return;
	}
	if (dv_l1_xy_cross(xy[0], xy[1], xy[2]) <= 0 ||
	    dv_l1_xy_cross(xy[0], xy[1], xy[3]) <= 0 ||
	    dv_l1_xy_cross(xy[1], xy[2], xy[3]) <= 0 ||
	    dv_l1_xy_cross(xy[2], xy[0], xy[3]) <= 0)
		return;

	for (k = 0; k < sizeof(presets) / sizeof(presets[0]); k++) {
		bool match = true;

		for (i = 0; i < 4 && match; i++) {
			for (j = 0; j < 2; j++) {
				s32 diff = (s32)xy[i][j] - presets[k][i][j];

				/* Allow the round-trip error of AV1 OBU and ST 2086. */
				if (diff < -1 || diff > 1)
					match = false;
			}
		}
		if (match) {
			p->l9_primaries = (u8)k;
			return;
		}
	}

	p->l9_primaries = DV_HDR10_L9_CUSTOM;
	for (i = 0; i < 4; i++)
		for (j = 0; j < 2; j++)
			p->l9_xy[i][j] = (u16)((xy[i][j] * 32767U + 25000U) / 50000U);
}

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
 * Nearest PQ12 code for a mastering peak in whole nits (100..10000).
 * Generated by logs/20261128-hdr10-vs10-rpu-batch1/tests/gen_pq_thresholds.py
 * using ceil(ST 2084 EOTF((code - 0.5) / 4095)) for codes 2082..4095.
 * Duplicate thresholds are expected when 1 nit spans multiple PQ12 codes.
 */
static inline u16 dv_hdr10_max_lum_to_pq12(u32 nits)
{
	static const u16 thresholds[] = {
		101, 101, 101, 101, 102, 102, 102, 102, 103, 103, 103, 103,
		104, 104, 104, 104, 105, 105, 105, 105, 106, 106, 106, 106,
		107, 107, 107, 108, 108, 108, 108, 109, 109, 109, 109, 110,
		110, 110, 110, 111, 111, 111, 111, 112, 112, 112, 113, 113,
		113, 113, 114, 114, 114, 114, 115, 115, 115, 116, 116, 116,
		116, 117, 117, 117, 118, 118, 118, 118, 119, 119, 119, 120,
		120, 120, 120, 121, 121, 121, 122, 122, 122, 122, 123, 123,
		123, 124, 124, 124, 124, 125, 125, 125, 126, 126, 126, 127,
		127, 127, 127, 128, 128, 128, 129, 129, 129, 130, 130, 130,
		131, 131, 131, 131, 132, 132, 132, 133, 133, 133, 134, 134,
		134, 135, 135, 135, 136, 136, 136, 137, 137, 137, 138, 138,
		138, 139, 139, 139, 140, 140, 140, 141, 141, 141, 142, 142,
		142, 143, 143, 143, 144, 144, 144, 145, 145, 145, 146, 146,
		146, 147, 147, 147, 148, 148, 148, 149, 149, 149, 150, 150,
		151, 151, 151, 152, 152, 152, 153, 153, 153, 154, 154, 155,
		155, 155, 156, 156, 156, 157, 157, 157, 158, 158, 159, 159,
		159, 160, 160, 160, 161, 161, 162, 162, 162, 163, 163, 164,
		164, 164, 165, 165, 165, 166, 166, 167, 167, 167, 168, 168,
		169, 169, 169, 170, 170, 171, 171, 171, 172, 172, 173, 173,
		173, 174, 174, 175, 175, 175, 176, 176, 177, 177, 178, 178,
		178, 179, 179, 180, 180, 180, 181, 181, 182, 182, 183, 183,
		183, 184, 184, 185, 185, 186, 186, 186, 187, 187, 188, 188,
		189, 189, 190, 190, 190, 191, 191, 192, 192, 193, 193, 194,
		194, 194, 195, 195, 196, 196, 197, 197, 198, 198, 199, 199,
		200, 200, 200, 201, 201, 202, 202, 203, 203, 204, 204, 205,
		205, 206, 206, 207, 207, 208, 208, 209, 209, 210, 210, 211,
		211, 212, 212, 212, 213, 213, 214, 214, 215, 215, 216, 216,
		217, 217, 218, 219, 219, 220, 220, 221, 221, 222, 222, 223,
		223, 224, 224, 225, 225, 226, 226, 227, 227, 228, 228, 229,
		229, 230, 230, 231, 232, 232, 233, 233, 234, 234, 235, 235,
		236, 236, 237, 238, 238, 239, 239, 240, 240, 241, 241, 242,
		243, 243, 244, 244, 245, 245, 246, 246, 247, 248, 248, 249,
		249, 250, 251, 251, 252, 252, 253, 253, 254, 255, 255, 256,
		256, 257, 258, 258, 259, 259, 260, 261, 261, 262, 262, 263,
		264, 264, 265, 265, 266, 267, 267, 268, 268, 269, 270, 270,
		271, 272, 272, 273, 273, 274, 275, 275, 276, 277, 277, 278,
		279, 279, 280, 280, 281, 282, 282, 283, 284, 284, 285, 286,
		286, 287, 288, 288, 289, 290, 290, 291, 292, 292, 293, 294,
		294, 295, 296, 296, 297, 298, 298, 299, 300, 300, 301, 302,
		303, 303, 304, 305, 305, 306, 307, 307, 308, 309, 310, 310,
		311, 312, 312, 313, 314, 315, 315, 316, 317, 317, 318, 319,
		320, 320, 321, 322, 323, 323, 324, 325, 326, 326, 327, 328,
		329, 329, 330, 331, 332, 332, 333, 334, 335, 335, 336, 337,
		338, 338, 339, 340, 341, 342, 342, 343, 344, 345, 346, 346,
		347, 348, 349, 349, 350, 351, 352, 353, 353, 354, 355, 356,
		357, 358, 358, 359, 360, 361, 362, 362, 363, 364, 365, 366,
		367, 367, 368, 369, 370, 371, 372, 373, 373, 374, 375, 376,
		377, 378, 379, 379, 380, 381, 382, 383, 384, 385, 385, 386,
		387, 388, 389, 390, 391, 392, 393, 393, 394, 395, 396, 397,
		398, 399, 400, 401, 402, 402, 403, 404, 405, 406, 407, 408,
		409, 410, 411, 412, 413, 414, 415, 416, 416, 417, 418, 419,
		420, 421, 422, 423, 424, 425, 426, 427, 428, 429, 430, 431,
		432, 433, 434, 435, 436, 437, 438, 439, 440, 441, 442, 443,
		444, 445, 446, 447, 448, 449, 450, 451, 452, 453, 454, 455,
		456, 457, 458, 459, 460, 461, 462, 463, 464, 465, 466, 468,
		469, 470, 471, 472, 473, 474, 475, 476, 477, 478, 479, 480,
		481, 483, 484, 485, 486, 487, 488, 489, 490, 491, 493, 494,
		495, 496, 497, 498, 499, 500, 502, 503, 504, 505, 506, 507,
		508, 510, 511, 512, 513, 514, 515, 516, 518, 519, 520, 521,
		522, 524, 525, 526, 527, 528, 529, 531, 532, 533, 534, 535,
		537, 538, 539, 540, 542, 543, 544, 545, 546, 548, 549, 550,
		551, 553, 554, 555, 556, 558, 559, 560, 561, 563, 564, 565,
		567, 568, 569, 570, 572, 573, 574, 576, 577, 578, 579, 581,
		582, 583, 585, 586, 587, 589, 590, 591, 593, 594, 595, 597,
		598, 599, 601, 602, 603, 605, 606, 608, 609, 610, 612, 613,
		614, 616, 617, 619, 620, 621, 623, 624, 626, 627, 628, 630,
		631, 633, 634, 636, 637, 638, 640, 641, 643, 644, 646, 647,
		649, 650, 651, 653, 654, 656, 657, 659, 660, 662, 663, 665,
		666, 668, 669, 671, 672, 674, 675, 677, 678, 680, 681, 683,
		684, 686, 688, 689, 691, 692, 694, 695, 697, 698, 700, 702,
		703, 705, 706, 708, 710, 711, 713, 714, 716, 718, 719, 721,
		722, 724, 726, 727, 729, 731, 732, 734, 736, 737, 739, 740,
		742, 744, 745, 747, 749, 751, 752, 754, 756, 757, 759, 761,
		762, 764, 766, 768, 769, 771, 773, 774, 776, 778, 780, 781,
		783, 785, 787, 789, 790, 792, 794, 796, 797, 799, 801, 803,
		805, 806, 808, 810, 812, 814, 816, 817, 819, 821, 823, 825,
		827, 828, 830, 832, 834, 836, 838, 840, 842, 843, 845, 847,
		849, 851, 853, 855, 857, 859, 861, 863, 864, 866, 868, 870,
		872, 874, 876, 878, 880, 882, 884, 886, 888, 890, 892, 894,
		896, 898, 900, 902, 904, 906, 908, 910, 912, 914, 916, 918,
		920, 923, 925, 927, 929, 931, 933, 935, 937, 939, 941, 943,
		946, 948, 950, 952, 954, 956, 958, 960, 963, 965, 967, 969,
		971, 973, 976, 978, 980, 982, 984, 987, 989, 991, 993, 996,
		998, 1000, 1002, 1004, 1007, 1009, 1011, 1014, 1016, 1018, 1020, 1023,
		1025, 1027, 1030, 1032, 1034, 1036, 1039, 1041, 1043, 1046, 1048, 1050,
		1053, 1055, 1058, 1060, 1062, 1065, 1067, 1069, 1072, 1074, 1077, 1079,
		1081, 1084, 1086, 1089, 1091, 1094, 1096, 1099, 1101, 1103, 1106, 1108,
		1111, 1113, 1116, 1118, 1121, 1123, 1126, 1128, 1131, 1134, 1136, 1139,
		1141, 1144, 1146, 1149, 1151, 1154, 1157, 1159, 1162, 1164, 1167, 1170,
		1172, 1175, 1177, 1180, 1183, 1185, 1188, 1191, 1193, 1196, 1199, 1201,
		1204, 1207, 1210, 1212, 1215, 1218, 1220, 1223, 1226, 1229, 1231, 1234,
		1237, 1240, 1242, 1245, 1248, 1251, 1254, 1256, 1259, 1262, 1265, 1268,
		1271, 1273, 1276, 1279, 1282, 1285, 1288, 1291, 1293, 1296, 1299, 1302,
		1305, 1308, 1311, 1314, 1317, 1320, 1323, 1326, 1329, 1332, 1335, 1338,
		1341, 1344, 1347, 1350, 1353, 1356, 1359, 1362, 1365, 1368, 1371, 1374,
		1377, 1380, 1383, 1386, 1389, 1393, 1396, 1399, 1402, 1405, 1408, 1411,
		1415, 1418, 1421, 1424, 1427, 1430, 1434, 1437, 1440, 1443, 1447, 1450,
		1453, 1456, 1460, 1463, 1466, 1469, 1473, 1476, 1479, 1483, 1486, 1489,
		1493, 1496, 1499, 1503, 1506, 1509, 1513, 1516, 1520, 1523, 1526, 1530,
		1533, 1537, 1540, 1544, 1547, 1550, 1554, 1557, 1561, 1564, 1568, 1571,
		1575, 1578, 1582, 1586, 1589, 1593, 1596, 1600, 1603, 1607, 1611, 1614,
		1618, 1621, 1625, 1629, 1632, 1636, 1640, 1643, 1647, 1651, 1654, 1658,
		1662, 1666, 1669, 1673, 1677, 1681, 1684, 1688, 1692, 1696, 1699, 1703,
		1707, 1711, 1715, 1719, 1722, 1726, 1730, 1734, 1738, 1742, 1746, 1750,
		1754, 1758, 1761, 1765, 1769, 1773, 1777, 1781, 1785, 1789, 1793, 1797,
		1801, 1805, 1809, 1813, 1818, 1822, 1826, 1830, 1834, 1838, 1842, 1846,
		1850, 1855, 1859, 1863, 1867, 1871, 1875, 1880, 1884, 1888, 1892, 1897,
		1901, 1905, 1909, 1914, 1918, 1922, 1927, 1931, 1935, 1940, 1944, 1948,
		1953, 1957, 1961, 1966, 1970, 1975, 1979, 1984, 1988, 1992, 1997, 2001,
		2006, 2010, 2015, 2019, 2024, 2028, 2033, 2038, 2042, 2047, 2051, 2056,
		2061, 2065, 2070, 2074, 2079, 2084, 2088, 2093, 2098, 2103, 2107, 2112,
		2117, 2122, 2126, 2131, 2136, 2141, 2145, 2150, 2155, 2160, 2165, 2170,
		2175, 2179, 2184, 2189, 2194, 2199, 2204, 2209, 2214, 2219, 2224, 2229,
		2234, 2239, 2244, 2249, 2254, 2259, 2264, 2269, 2274, 2279, 2285, 2290,
		2295, 2300, 2305, 2310, 2316, 2321, 2326, 2331, 2336, 2342, 2347, 2352,
		2357, 2363, 2368, 2373, 2379, 2384, 2389, 2395, 2400, 2406, 2411, 2416,
		2422, 2427, 2433, 2438, 2444, 2449, 2455, 2460, 2466, 2471, 2477, 2482,
		2488, 2494, 2499, 2505, 2511, 2516, 2522, 2527, 2533, 2539, 2545, 2550,
		2556, 2562, 2568, 2573, 2579, 2585, 2591, 2597, 2602, 2608, 2614, 2620,
		2626, 2632, 2638, 2644, 2650, 2656, 2662, 2668, 2674, 2680, 2686, 2692,
		2698, 2704, 2710, 2716, 2722, 2728, 2734, 2741, 2747, 2753, 2759, 2765,
		2772, 2778, 2784, 2790, 2797, 2803, 2809, 2816, 2822, 2828, 2835, 2841,
		2847, 2854, 2860, 2867, 2873, 2880, 2886, 2893, 2899, 2906, 2912, 2919,
		2925, 2932, 2939, 2945, 2952, 2959, 2965, 2972, 2979, 2985, 2992, 2999,
		3006, 3012, 3019, 3026, 3033, 3040, 3047, 3053, 3060, 3067, 3074, 3081,
		3088, 3095, 3102, 3109, 3116, 3123, 3130, 3137, 3144, 3151, 3158, 3166,
		3173, 3180, 3187, 3194, 3202, 3209, 3216, 3223, 3231, 3238, 3245, 3253,
		3260, 3267, 3275, 3282, 3289, 3297, 3304, 3312, 3319, 3327, 3334, 3342,
		3349, 3357, 3365, 3372, 3380, 3387, 3395, 3403, 3410, 3418, 3426, 3434,
		3441, 3449, 3457, 3465, 3473, 3480, 3488, 3496, 3504, 3512, 3520, 3528,
		3536, 3544, 3552, 3560, 3568, 3576, 3584, 3592, 3601, 3609, 3617, 3625,
		3633, 3641, 3650, 3658, 3666, 3675, 3683, 3691, 3700, 3708, 3716, 3725,
		3733, 3742, 3750, 3759, 3767, 3776, 3784, 3793, 3801, 3810, 3819, 3827,
		3836, 3845, 3853, 3862, 3871, 3880, 3888, 3897, 3906, 3915, 3924, 3933,
		3942, 3951, 3960, 3969, 3978, 3987, 3996, 4005, 4014, 4023, 4032, 4041,
		4050, 4060, 4069, 4078, 4087, 4097, 4106, 4115, 4125, 4134, 4143, 4153,
		4162, 4172, 4181, 4191, 4200, 4210, 4219, 4229, 4238, 4248, 4258, 4267,
		4277, 4287, 4296, 4306, 4316, 4326, 4336, 4346, 4355, 4365, 4375, 4385,
		4395, 4405, 4415, 4425, 4435, 4445, 4455, 4466, 4476, 4486, 4496, 4506,
		4517, 4527, 4537, 4548, 4558, 4568, 4579, 4589, 4600, 4610, 4621, 4631,
		4642, 4652, 4663, 4673, 4684, 4695, 4705, 4716, 4727, 4738, 4748, 4759,
		4770, 4781, 4792, 4803, 4814, 4825, 4836, 4847, 4858, 4869, 4880, 4891,
		4902, 4913, 4925, 4936, 4947, 4958, 4970, 4981, 4992, 5004, 5015, 5027,
		5038, 5050, 5061, 5073, 5084, 5096, 5108, 5119, 5131, 5143, 5154, 5166,
		5178, 5190, 5202, 5214, 5225, 5237, 5249, 5261, 5273, 5285, 5297, 5310,
		5322, 5334, 5346, 5358, 5371, 5383, 5395, 5407, 5420, 5432, 5445, 5457,
		5470, 5482, 5495, 5507, 5520, 5532, 5545, 5558, 5571, 5583, 5596, 5609,
		5622, 5635, 5647, 5660, 5673, 5686, 5699, 5712, 5726, 5739, 5752, 5765,
		5778, 5791, 5805, 5818, 5831, 5845, 5858, 5872, 5885, 5898, 5912, 5926,
		5939, 5953, 5966, 5980, 5994, 6008, 6021, 6035, 6049, 6063, 6077, 6091,
		6105, 6119, 6133, 6147, 6161, 6175, 6189, 6204, 6218, 6232, 6246, 6261,
		6275, 6289, 6304, 6318, 6333, 6347, 6362, 6377, 6391, 6406, 6421, 6436,
		6450, 6465, 6480, 6495, 6510, 6525, 6540, 6555, 6570, 6585, 6600, 6615,
		6631, 6646, 6661, 6677, 6692, 6707, 6723, 6738, 6754, 6769, 6785, 6800,
		6816, 6832, 6848, 6863, 6879, 6895, 6911, 6927, 6943, 6959, 6975, 6991,
		7007, 7023, 7039, 7056, 7072, 7088, 7105, 7121, 7137, 7154, 7170, 7187,
		7203, 7220, 7237, 7253, 7270, 7287, 7304, 7321, 7338, 7355, 7371, 7389,
		7406, 7423, 7440, 7457, 7474, 7492, 7509, 7526, 7544, 7561, 7578, 7596,
		7614, 7631, 7649, 7667, 7684, 7702, 7720, 7738, 7756, 7774, 7792, 7810,
		7828, 7846, 7864, 7882, 7900, 7919, 7937, 7955, 7974, 7992, 8011, 8029,
		8048, 8067, 8085, 8104, 8123, 8142, 8160, 8179, 8198, 8217, 8236, 8255,
		8275, 8294, 8313, 8332, 8352, 8371, 8390, 8410, 8429, 8449, 8469, 8488,
		8508, 8528, 8547, 8567, 8587, 8607, 8627, 8647, 8667, 8687, 8708, 8728,
		8748, 8768, 8789, 8809, 8830, 8850, 8871, 8891, 8912, 8933, 8954, 8974,
		8995, 9016, 9037, 9058, 9079, 9100, 9122, 9143, 9164, 9185, 9207, 9228,
		9250, 9271, 9293, 9315, 9336, 9358, 9380, 9402, 9424, 9446, 9468, 9490,
		9512, 9534, 9556, 9578, 9601, 9623, 9646, 9668, 9691, 9713, 9736, 9759,
		9781, 9804, 9827, 9850, 9873, 9896, 9919, 9942, 9966, 9989,
	};
	u32 lo = 0;
	u32 hi = sizeof(thresholds) / sizeof(thresholds[0]);

	while (lo < hi) {
		u32 mid = lo + (hi - lo) / 2;

		if (thresholds[mid] <= nits)
			lo = mid + 1;
		else
			hi = mid;
	}
	return (u16)(2081 + lo);
}

/*
 * Detect active area margins in DW pixel coordinates
 * to exclude letterbox/pillarbox black bars from L1 avg/min statistics.
 */
static inline void dv_hdr10_l1_detect_crop(const u8 *y_plane, u32 stride,
					   u32 w, u32 h, bool full_range,
					   bool swap64,
					   u16 *out_left, u16 *out_right,
					   u16 *out_top, u16 *out_bottom)
{
	/* Keep near-black picture detail outside the one-code bar tolerance. */
	const u8 thresh = full_range ? 1 : 17;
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
	if (top + bottom >= (h * 6) / 10 || left + right >= (w * 6) / 10)
		top = bottom = left = right = 0;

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

static inline s32 dv_l1_maxrgb_chroma(const u8 *uv, u32 col, bool uv_is_nv12,
				     s32 c_vr, s32 c_ug, s32 c_vg, s32 c_ub)
{
	const s32 du = (s32)uv[col ^ !uv_is_nv12] - 128;
	const s32 dv = (s32)uv[col ^ uv_is_nv12] - 128;
	s32 chroma = dv * c_vr;
	s32 green = du * c_ug + dv * c_vg;
	s32 blue = du * c_ub;

	if (green > chroma)
		chroma = green;
	if (blue > chroma)
		chroma = blue;
	return chroma;
}

/* Minimum MaxRGB within a 2x2 block sharing one chroma sample. */
static inline u16 dv_l1_block_peak_floor(const u8 *y0, const u8 *y1,
					 const u8 *uv, u32 col,
					 bool uv_is_nv12, const s32 *y_lut,
					 s32 c_vr, s32 c_ug, s32 c_vg, s32 c_ub)
{
	s32 chroma = dv_l1_maxrgb_chroma(uv, col, uv_is_nv12, c_vr, c_ug, c_vg, c_ub);
	u8 y_min = y0[col];

	if (y0[col ^ 1] < y_min)
		y_min = y0[col ^ 1];
	if (y1[col] < y_min)
		y_min = y1[col];
	if (y1[col ^ 1] < y_min)
		y_min = y1[col ^ 1];
	return dv_l1_clamp_u16((y_lut[y_min] + chroma) >> 10, 0, 4095);
}

/*
 * Recover bright detail below the default percentile's population cutoff.
 * Require a bright 4x4 tile spanning four independent chroma samples.
 * Only visit its other blocks when the first block exceeds the cutoff.
 */
static inline u16 dv_l1_supported_peak(const u8 *y, const u8 *uv,
				       u32 y_stride, u32 uv_stride,
				       u32 x0, u32 x1, u32 y0, u32 y1,
				       bool uv_is_nv12, bool swap64,
				       const s32 *y_lut, s32 c_vr, s32 c_ug,
				       s32 c_vg, s32 c_ub,
				       u16 percentile, u16 absolute,
				       const u16 *peak_tiles, u32 tile_columns)
{
	const u32 swap_mask = swap64 ? 7 : 0;
	const u16 cutoff = percentile + 64;
	u16 best = percentile;
	u32 row, col;

	for (row = y0; row + 4 <= y1; row += 4) {
		const u8 *y_top = y + (size_t)row * y_stride;
		const u8 *uv_top = uv + (size_t)(row >> 1) * uv_stride;
		const u16 *tile_row = peak_tiles ? peak_tiles +
			((row - y0) / DV_HDR10_L1_PEAK_TILE) * tile_columns : NULL;

		for (col = x0; col + 4 <= x1; col += 4) {
			u16 peak = absolute;
			u32 block;

			if (tile_row) {
				u32 tile = (col - x0) / DV_HDR10_L1_PEAK_TILE;

				if (tile_row[tile] < cutoff || tile_row[tile] <= best) {
					col = x0 + (tile + 1) * DV_HDR10_L1_PEAK_TILE - 4;
					continue;
				}
			}

			for (block = 0; block < 4 && peak >= cutoff && peak > best; block++) {
				u32 block_row = block >> 1;
				const u8 *y_row = y_top + (size_t)(2 * block_row) * y_stride;
				const u8 *uv_row = uv_top + (size_t)block_row * uv_stride;
				u32 x = (col + 2 * (block & 1)) ^ swap_mask;
				u16 floor = dv_l1_block_peak_floor(y_row, y_row + y_stride,
					uv_row, x, uv_is_nv12, y_lut, c_vr, c_ug, c_vg, c_ub);

				if (floor < peak)
					peak = floor;
			}
			if (peak >= cutoff && peak > best) {
				best = peak;
				if (best == absolute)
					return best;
			}
		}
	}
	return best;
}

struct dv_l1_peak_view {
	const u8 *y, *uv;
	const s32 *y_lut;
	const u16 *peak_tiles;
	u32 tile_columns;
	u32 y_stride, uv_stride;
	u32 x0, x1, y0, y1;
	u32 swap_mask;
	bool uv_is_nv12;
	s32 c_vr, c_ug, c_vg, c_ub;
};

static inline u16 dv_l1_third_highest(u16 a, u16 b, u16 c, u16 d)
{
	u16 low_a = a < b ? a : b;
	u16 low_b = c < d ? c : d;
	u16 high_a = a > b ? a : b;
	u16 high_b = c > d ? c : d;
	u16 upper_low = low_a > low_b ? low_a : low_b;
	u16 lower_high = high_a < high_b ? high_a : high_b;

	return upper_low < lower_high ? upper_low : lower_high;
}

static inline u16 dv_l1_peak_at(const struct dv_l1_peak_view *view, u32 x, u32 y)
{
	const u8 *uv = view->uv + (size_t)(y >> 1) * view->uv_stride;
	u8 luma = view->y[(size_t)y * view->y_stride + (x ^ view->swap_mask)];
	s32 chroma = dv_l1_maxrgb_chroma(uv, (x & ~1U) ^ view->swap_mask,
			view->uv_is_nv12, view->c_vr, view->c_ug, view->c_vg, view->c_ub);

	return dv_l1_clamp_u16((view->y_lut[luma] + chroma) >> 10, 0, 4095);
}

static inline u16 dv_l1_bright_tail(const u32 *hist, u16 absolute)
{
	u32 count = 0;
	s32 bin;

	for (bin = absolute >> 2; bin >= 0; bin--) {
		count += hist[bin];
		if (count >= DV_HDR10_L1_HALF_PEAK_POP)
			return (bin << 2) + 2;
	}
	return 0;
}

/*
 * After a twofold downscale, a source 4x4 highlight can cover only 2x2.
 * At odd x and y the four samples have independent chroma. Every sample
 * must support the peak, including the top-left sample used to prune tiles.
 */
static inline u16 dv_l1_half_size_peak(const struct dv_l1_peak_view *view,
				       u16 cutoff, u16 best, u16 limit)
{
	u32 row, col;

	for (row = view->y0 + 1; row + 1 < view->y1; row += 2) {
		const u16 *tiles = view->peak_tiles +
			((row - view->y0) / DV_HDR10_L1_PEAK_TILE) *
			view->tile_columns;

		for (col = view->x0 + 1; col + 1 < view->x1; col += 2) {
			u32 tile = (col - view->x0) / DV_HDR10_L1_PEAK_TILE;
			u16 peak, sample;

			if (tiles[tile] < cutoff || tiles[tile] <= best) {
				col = view->x0 + (tile + 1) * DV_HDR10_L1_PEAK_TILE - 1;
				continue;
			}
			peak = dv_l1_peak_at(view, col, row);
			if (peak < cutoff || peak <= best)
				continue;
			sample = dv_l1_peak_at(view, col + 1, row);
			if (sample < peak)
				peak = sample;
			if (peak < cutoff || peak <= best)
				continue;
			sample = dv_l1_peak_at(view, col, row + 1);
			if (sample < peak)
				peak = sample;
			if (peak < cutoff || peak <= best)
				continue;
			sample = dv_l1_peak_at(view, col + 1, row + 1);
			if (sample < peak)
				peak = sample;
			if (peak < cutoff || peak <= best)
				continue;
			if (peak >= limit)
				return limit;
			best = peak;
		}
	}
	return best;
}

/* An aligned window shares one UV sample. Require independent luma contrast. */
static inline bool dv_l1_small_peak_luma(const struct dv_l1_peak_view *view,
					 u32 x, u32 y)
{
	const u32 stride = view->y_stride;
	const u32 mask = view->swap_mask;
	const u8 *row = view->y + (size_t)y * stride;
	const u8 *next = row + stride;
	u16 code = dv_l1_third_highest(row[x ^ mask], row[(x + 1) ^ mask],
				       next[x ^ mask], next[(x + 1) ^ mask]);
	u32 lower = 0, count = 0;

	if (y >= view->y0 + 2) {
		const u8 *above = row - (size_t)2 * stride;

		lower += above[x ^ mask] + 2 <= code;
		lower += above[(x + 1) ^ mask] + 2 <= code;
		count += 2;
	}
	if (y + 3 < view->y1) {
		const u8 *below = next + (size_t)2 * stride;

		lower += below[x ^ mask] + 2 <= code;
		lower += below[(x + 1) ^ mask] + 2 <= code;
		count += 2;
	}
	if (x >= view->x0 + 2) {
		u32 left = (x - 2) ^ mask;

		lower += row[left] + 2 <= code;
		lower += next[left] + 2 <= code;
		count += 2;
	}
	if (x + 3 < view->x1) {
		u32 right = (x + 3) ^ mask;

		lower += row[right] + 2 <= code;
		lower += next[right] + 2 <= code;
		count += 2;
	}
	return lower * 2 > count;
}

static inline u16 dv_l1_peak_pair(u16 a, u16 b, u8 ya, u8 yb, u8 yc, u8 yd)
{
	u8 luma = ya < yb ? ya : yb;
	u8 shoulder = yc > yd ? yc : yd;

	if (luma < shoulder + DV_HDR10_L1_PEAK_PAIR_Y_GAP)
		return 0;
	return a < b ? a : b;
}

/* A confirmed window can contain a narrower luma crest across UV cells. */
static inline u16 dv_l1_refine_small_peak(const struct dv_l1_peak_view *view,
					 u32 x, u32 y, const u16 pq[4], u16 floor)
{
	const u8 *row = view->y + (size_t)y * view->y_stride;
	const u8 *next = row + view->y_stride;
	u32 c0 = x ^ view->swap_mask;
	u32 c1 = (x + 1) ^ view->swap_mask;
	u8 a = row[c0], b = row[c1], c = next[c0], d = next[c1];
	u16 top = pq[0] > pq[1] ? pq[0] : pq[1];
	u16 bottom = pq[2] > pq[3] ? pq[2] : pq[3];
	u16 brightest = top > bottom ? top : bottom;
	u16 pair = 0;
	u16 lift;

	/* Only adjacent pairs across a chroma boundary independently support a peak. */
	if (x & 1U) {
		u16 upper = dv_l1_peak_pair(pq[0], pq[1], a, b, c, d);
		u16 lower = dv_l1_peak_pair(pq[2], pq[3], c, d, a, b);

		pair = upper > lower ? upper : lower;
	}
	if (y & 1U) {
		u16 left = dv_l1_peak_pair(pq[0], pq[2], a, c, b, d);
		u16 right = dv_l1_peak_pair(pq[1], pq[3], b, d, a, c);
		u16 vertical = left > right ? left : right;

		if (vertical > pair)
			pair = vertical;
	}
	if (pair <= floor || (u32)(brightest - pair) > DV_HDR10_L1_PEAK_PAIR_GAP)
		return floor;

	/* Move halfway to the weaker member of the pair, with a bounded lift. */
	lift = (pair - floor) / 2;
	if (lift > DV_HDR10_L1_PEAK_PAIR_LIFT)
		lift = DV_HDR10_L1_PEAK_PAIR_LIFT;
	return floor + lift;
}

/* Revisit only windows touching a block with a sample above the peak cutoff. */
static inline u16 dv_l1_small_peak(const struct dv_l1_peak_view *view,
				   u16 cutoff, u16 best, u16 absolute)
{
	u32 row, col;

	for (row = view->y0; row < view->y1; row += 2) {
		const u8 *top = view->y + (size_t)row * view->y_stride;
		const u8 *bottom = top + view->y_stride;
		const u8 *uv = view->uv + (size_t)(row >> 1) * view->uv_stride;
		const u16 *tile_row = view->peak_tiles ? view->peak_tiles +
			((row - view->y0) / DV_HDR10_L1_PEAK_TILE) * view->tile_columns : NULL;

		for (col = view->x0; col < view->x1; col += 2) {
			u32 at = col ^ view->swap_mask;
			u8 y_max;
			s32 chroma, ceiling;
			u32 x, y;

			if (tile_row) {
				u32 tile = (col - view->x0) / DV_HDR10_L1_PEAK_TILE;

				if (tile_row[tile] < cutoff || tile_row[tile] <= best) {
					col = view->x0 + (tile + 1) * DV_HDR10_L1_PEAK_TILE - 2;
					continue;
				}
			}
			y_max = top[at] > top[at ^ 1] ? top[at] : top[at ^ 1];
			if (bottom[at] > y_max)
				y_max = bottom[at];
			if (bottom[at ^ 1] > y_max)
				y_max = bottom[at ^ 1];
			chroma = dv_l1_maxrgb_chroma(uv, at, view->uv_is_nv12,
					view->c_vr, view->c_ug, view->c_vg, view->c_ub);
			ceiling = (view->y_lut[y_max] + chroma) >> 10;
			if (ceiling < cutoff || ceiling <= best)
				continue;

			for (y = row - (row > view->y0); y <= row + 1 && y + 1 < view->y1; y++) {
				for (x = col - (col > view->x0); x <= col + 1 && x + 1 < view->x1; x++) {
					const u16 pq[4] = { dv_l1_peak_at(view, x, y),
						dv_l1_peak_at(view, x + 1, y), dv_l1_peak_at(view, x, y + 1),
						dv_l1_peak_at(view, x + 1, y + 1) };
					u16 peak = dv_l1_third_highest(pq[0], pq[1], pq[2], pq[3]);

					if (peak < cutoff || peak + DV_HDR10_L1_PEAK_PAIR_LIFT <= best)
						continue;
					/* Three bright samples in an unaligned window span two UV cells. */
					if ((x | y) & 1U)
						peak = dv_l1_refine_small_peak(view, x, y, pq, peak);
					else if (peak <= best || !dv_l1_small_peak_luma(view, x, y))
						continue;
					if (peak > best)
						best = peak;
					if (best == absolute)
						return best;
				}
			}
		}
	}
	return best;
}

/* A dimming scene can outgrow the filter without a hard scene cut.
 * Blend toward the current frame with a cubic smoothstep in Q8.
 */
static inline u32 dv_l1_scene_blend_weight(u16 raw, u16 filtered)
{
	u32 diff, t;

	if (filtered <= raw + DV_HDR10_L1_SCENE_BLEND_LOW)
		return 0;
	diff = filtered - raw;
	if (diff >= DV_HDR10_L1_SCENE_BLEND_HIGH)
		return 256;
	t = (diff - DV_HDR10_L1_SCENE_BLEND_LOW) * 256 /
		(DV_HDR10_L1_SCENE_BLEND_HIGH - DV_HDR10_L1_SCENE_BLEND_LOW);
	return (t * t * (768 - 2 * t) + 32768) >> 16;
}

static inline u16 dv_l1_blend_pq(u16 filtered, u16 raw, u32 weight)
{
	return (filtered * (256 - weight) + raw * weight + 128) >> 8;
}

/*
 * Full-precision BT.2020 YCbCr (NV21/NV12) -> MinRGB / MaxRGB PQ12 analyzer.
 * Normally scans every active pixel. Under backlog, sample one row pair
 * per eight rows for L1 while detecting L5 from the full luma plane.
 *
 * hist_max must point to u32[DV_HDR10_L1_HIST_BINS] (4 KB),
 * hist_min must point to u32[DV_HDR10_L1_MIN_HIST_BINS] (4 KB).
 * Optional peak_tiles scratch holds DV_HDR10_L1_PEAK_TILES_MAX values.
 * The accelerated scan records one MaxRGB maximum per active 16x16 tile.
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
	bool enable_smooth, bool backlogged,
	dv_hdr10_l1_scan_fn scan_accel,
	u16 *peak_tiles,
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
	const u32 row_step = backlogged ? 8 : 2;
	s32 y_lut[256];
	u16 det_l = 0, det_r = 0, det_t = 0, det_b = 0;
	u32 x0, x1, y0, y1, r, c;
	u64 sum_max_pq = 0;
	u64 active_pixels;
	u16 abs_max_pq = 0;
	u16 abs_min_pq = 4095;
	u16 raw_min_pq = 0, raw_avg_pq = 0, raw_max_pq = 0;
	u32 hist_diff = 0;
	bool scene_cut = false;
	bool used_neon = false;
	bool small_peaks, half_size_peaks;
	u32 tile_columns, tile_rows;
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
		det_l = crop_st->left;
		det_r = crop_st->right;
		det_t = crop_st->top;
		det_b = crop_st->bottom;
	}

	/* Scan on an even chroma grid and retain the actual margins for L5. */
	x0 = (det_l + 1U) & ~1U;
	x1 = (dw_w - det_r) & ~1U;
	y0 = (det_t + 1U) & ~1U;
	y1 = (dw_h - det_b) & ~1U;
	if (x1 <= x0 + 4 || y1 <= y0 + 4) {
		det_l = det_r = det_t = det_b = 0;
		x0 = 0;
		x1 = dw_w & ~1U;
		y0 = 0;
		y1 = dw_h & ~1U;
	}
	small_peaks = dw_w <= src_w / 4 && dw_h <= src_h / 4;
	half_size_peaks = !small_peaks && dw_w <= src_w / 2 && dw_h <= src_h / 2;
	tile_columns = (x1 - x0 + DV_HDR10_L1_PEAK_TILE - 1) / DV_HDR10_L1_PEAK_TILE;
	tile_rows = (y1 - y0 + DV_HDR10_L1_PEAK_TILE - 1) / DV_HDR10_L1_PEAK_TILE;
	if ((!small_peaks && !half_size_peaks) || !scan_accel || swap64 || backlogged ||
	    max_pct_100k != DV_HDR10_L1_DEFAULT_PCT ||
	    tile_columns * tile_rows > DV_HDR10_L1_PEAK_TILES_MAX)
		peak_tiles = NULL;
	if (peak_tiles)
		memset(peak_tiles, 0, tile_columns * tile_rows * sizeof(*peak_tiles));

	memset(hist_max, 0, DV_HDR10_L1_HIST_BINS * sizeof(u32));
	memset(hist_min, 0, DV_HDR10_L1_MIN_HIST_BINS * sizeof(u32));
	for (i = 0; i < 256; i++)
		y_lut[i] = ((s32)i - y_off) * c_y + y_bias_q10 + 512;

	active_pixels = (u64)(x1 - x0) * ((y1 - y0 + row_step - 2) / row_step) * 2;
	if (!swap64 && scan_accel) {
		scan_accel(y_plane, uv_plane, y_stride, uv_stride,
			   x0, x1, y0, y1, row_step,
			   full_range, uv_is_nv12, y_bias_q10,
			   hist_max, hist_min,
			   &sum_max_pq, &abs_max_pq, &abs_min_pq, peak_tiles);
		used_neon = true;
	} else {
		/*
		 * One chroma lookup serves 4 luma samples; exact BT.2020 MaxRGB/MinRGB.
		 */
		for (r = y0; r < y1; r += row_step) {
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

	if (!backlogged && max_pct_100k == DV_HDR10_L1_DEFAULT_PCT &&
	    abs_max_pq >= raw_max_pq + 64) {
		u16 cutoff = raw_max_pq + 64;

		raw_max_pq = dv_l1_supported_peak(y_plane, uv_plane, y_stride, uv_stride,
			x0, x1, y0, y1, uv_is_nv12, swap64, y_lut,
			c_vr, c_ug, c_vg, c_ub, raw_max_pq, abs_max_pq, peak_tiles, tile_columns);
		/* A fourfold downscale can shrink a real highlight below 4x4. */
		if ((small_peaks || (half_size_peaks && peak_tiles)) &&
		    raw_max_pq < abs_max_pq) {
			const struct dv_l1_peak_view view = {
				.y = y_plane, .uv = uv_plane, .y_lut = y_lut,
				.peak_tiles = peak_tiles, .tile_columns = tile_columns,
				.y_stride = y_stride, .uv_stride = uv_stride,
				.x0 = x0, .x1 = x1, .y0 = y0, .y1 = y1,
				.swap_mask = swap64 ? 7U : 0U, .uv_is_nv12 = uv_is_nv12,
				.c_vr = c_vr, .c_ug = c_ug, .c_vg = c_vg, .c_ub = c_ub,
			};

			if (small_peaks) {
				raw_max_pq = dv_l1_small_peak(&view, cutoff,
					raw_max_pq, abs_max_pq);
			} else {
				u16 limit = dv_l1_bright_tail(hist_max, abs_max_pq);
				u16 max_lift = raw_max_pq + DV_HDR10_L1_HALF_PEAK_LIFT;

				if (cutoff < DV_HDR10_L1_HALF_PEAK_MIN)
					cutoff = DV_HDR10_L1_HALF_PEAK_MIN;
				if (limit > max_lift)
					limit = max_lift;
				if (limit > raw_max_pq && limit >= cutoff)
					raw_max_pq = dv_l1_half_size_peak(&view,
						cutoff, raw_max_pq, limit);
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

	if (smooth_st) {
		u64 n = 0;
		s32 d_avg = (s32)raw_avg_pq - (s32)smooth_st->prev_avg_pq;
		u16 prev_max = smooth_st->prev_max_pq;

		/* CDF distance accounts for how far the brightness distribution moves. */
		for (i = 0; i < DV_HDR10_L1_SIG_BINS; i++) {
			u32 b;
			u16 cdf;
			s32 diff;

			for (b = 0; b < 16; b++)
				n += hist_max[(i << 4) + b];
			cdf = (u16)(n * 1000ULL / active_pixels);
			diff = (s32)cdf - (s32)smooth_st->prev_cdf[i];
			hist_diff += (u32)(diff < 0 ? -diff : diff);
			smooth_st->prev_cdf[i] = cdf;
		}
		/* A whole distribution must move about four 64-code bins to cut. */
		scene_cut = !smooth_st->initialized || hist_diff >= 4000 ||
			    d_avg >= 220 || d_avg <= -220;
		if (!smooth_st->initialized)
			hist_diff = 0;
		smooth_st->prev_avg_pq = raw_avg_pq;
		/* Quarter-scale and reduced scans can lose a narrow highlight. */
		smooth_st->prev_max_pq = half_size_peaks && !backlogged ? raw_max_pq : 4095;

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
			u32 blend;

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
			/* Release a falling peak faster when the whole picture gets darker. */
			blend = d_max < 0 ? dv_l1_scene_blend_weight(raw_avg_pq, smooth_st->avg_pq) : 0;
			if (blend) {
				smooth_st->avg_pq = dv_l1_blend_pq(smooth_st->avg_pq, raw_avg_pq, blend);
				smooth_st->max_pq = dv_l1_blend_pq(smooth_st->max_pq, raw_max_pq, blend);
			}
			if (d_max < 0 && half_size_peaks && !backlogged) {
				/* Release stale highlights when both full scans agree. */
				u16 confirmed = raw_max_pq > prev_max ? raw_max_pq : prev_max;

				blend = dv_l1_scene_blend_weight(confirmed, smooth_st->max_pq) / 2;
				if (blend)
					smooth_st->max_pq = dv_l1_blend_pq(smooth_st->max_pq, confirmed, blend);
			}

			if (smooth_st->max_pq < smooth_st->avg_pq)
				smooth_st->max_pq = smooth_st->avg_pq;
			if (smooth_st->min_pq > smooth_st->avg_pq)
				smooth_st->min_pq = smooth_st->avg_pq;
		}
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
	out->active_left = (u16)((det_l * src_w) / dw_w);
	out->active_right = (u16)((det_r * src_w) / dw_w);
	out->active_top = (u16)((det_t * src_h) / dw_h);
	out->active_bottom = (u16)((det_b * src_h) / dw_h);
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
		enable_smooth, false, NULL, NULL,
		hist_max, hist_min,
		crop_st, smooth_st, out);
}

/* ================= Bit-exact Profile 8.1 RPU NALU Writer ================= */

/*
 * ST 2084 inverse EOTF for luminance in 0.0001 cd/m^2. Use exact half-code
 * thresholds through PQ 128, then interpolate EOTF samples eight codes apart.
 * The interpolation differs from direct nearest-code rounding by at most one.
 */
static inline u16 dv_hdr10_l1_nits_to_pq12(u32 nits_10000)
{
	static const u8 low_thresholds[] = {
		1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4, 5,
		5, 6, 6, 7, 7, 8, 8, 9, 10, 10, 11, 12, 12, 13, 14, 15,
		16, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 29, 30, 31,
		32, 33, 35, 36, 37, 39, 40, 41, 43, 44, 46, 47, 49, 50, 52, 53,
		55, 57, 58, 60, 62, 63, 65, 67, 69, 71, 72, 74, 76, 78, 80, 82,
		84, 86, 88, 91, 93, 95, 97, 99, 102, 104, 106, 109, 111, 113, 116, 118,
		121, 123, 126, 129, 131, 134, 137, 139, 142, 145, 148, 150, 153, 156, 159, 162,
		165, 168, 171, 174, 177, 181, 184, 187, 190, 194, 197, 200, 204, 207, 211, 214,
	};
	static const u32 samples[] = {
		215, 245, 276, 311, 347, 386, 428, 472, 519,
		569, 622, 678, 737, 799, 865, 934, 1007, 1083,
		1163, 1247, 1335, 1427, 1523, 1624, 1729, 1838, 1953,
		2072, 2196, 2325, 2459, 2599, 2744, 2895, 3052, 3214,
		3383, 3558, 3740, 3927, 4122, 4324, 4532, 4748, 4972,
		5203, 5441, 5688, 5943, 6206, 6478, 6759, 7048, 7347,
		7655, 7973, 8301, 8638, 8986, 9345, 9714, 10095, 10486,
		10890, 11305, 11732, 12171, 12623, 13088, 13566, 14057, 14562,
		15082, 15615, 16163, 16727, 17305, 17899, 18509, 19136, 19779,
		20439, 21116, 21811, 22524, 23256, 24006, 24776, 25565, 26375,
		27205, 28056, 28928, 29822, 30738, 31677, 32639, 33624, 34634,
		35668, 36727, 37812, 38923, 40060, 41225, 42417, 43638, 44887,
		46166, 47475, 48814, 50184, 51586, 53020, 54488, 55989, 57524,
		59095, 60701, 62343, 64023, 65740, 67496, 69291, 71126, 73002,
		74919, 76879, 78882, 80929, 83020, 85158, 87342, 89574, 91853,
		94182, 96562, 98992, 101475, 104011, 106600, 109245, 111946, 114705,
		117521, 120397, 123333, 126331, 129392, 132517, 135707, 138963, 142286,
		145679, 149141, 152675, 156282, 159963, 163719, 167551, 171462, 175453,
		179525, 183679, 187917, 192241, 196653, 201153, 205743, 210426, 215202,
		220074, 225043, 230111, 235279, 240550, 245926, 251408, 256998, 262699,
		268511, 274438, 280481, 286643, 292925, 299330, 305860, 312517, 319303,
		326221, 333273, 340462, 347790, 355259, 362873, 370633, 378542, 386603,
		394819, 403192, 411725, 420421, 429283, 438314, 447517, 456895, 466451,
		476189, 486111, 496220, 506521, 517016, 527709, 538604, 549703, 561012,
		572532, 584269, 596226, 608407, 620815, 633455, 646332, 659448, 672809,
		686419, 700281, 714401, 728784, 743433, 758353, 773550, 789028, 804792,
		820847, 837199, 853852, 870812, 888084, 905673, 923586, 941828, 960405,
		979323, 998587, 1018204, 1038180, 1058522, 1079235, 1100326, 1121803, 1143671,
		1165938, 1188611, 1211696, 1235202, 1259135, 1283503, 1308313, 1333575, 1359294,
		1385480, 1412140, 1439284, 1466918, 1495053, 1523697, 1552859, 1582548, 1612773,
		1643543, 1674869, 1706760, 1739226, 1772278, 1805924, 1840177, 1875046, 1910543,
		1946678, 1983463, 2020909, 2059028, 2097831, 2137332, 2177541, 2218472, 2260137,
		2302550, 2345723, 2389670, 2434404, 2479940, 2526291, 2573472, 2621498, 2670383,
		2720143, 2770794, 2822350, 2874828, 2928244, 2982615, 3037958, 3094290, 3151628,
		3209991, 3269396, 3329862, 3391408, 3454052, 3517815, 3582716, 3648776, 3716015,
		3784453, 3854113, 3925016, 3997184, 4070639, 4145405, 4221505, 4298962, 4377801,
		4458047, 4539724, 4622858, 4707475, 4793602, 4881265, 4970492, 5061311, 5153751,
		5247839, 5343607, 5441083, 5540299, 5641286, 5744076, 5848700, 5955192, 6063585,
		6173914, 6286213, 6400518, 6516864, 6635289, 6755831, 6878526, 7003415, 7130536,
		7259930, 7391638, 7525702, 7662164, 7801068, 7942458, 8086379, 8232877, 8381998,
		8533791, 8688304, 8845586, 9005687, 9168659, 9334555, 9503426, 9675328, 9850316,
		10028446, 10209776, 10394364, 10582269, 10773552, 10968276, 11166503, 11368297, 11573724,
		11782850, 11995744, 12212474, 12433112, 12657729, 12886399, 13119196, 13356196, 13597477,
		13843119, 14093201, 14347806, 14607018, 14870922, 15139604, 15413155, 15691663, 15975222,
		16263926, 16557869, 16857150, 17161868, 17472125, 17788024, 18109671, 18437172, 18770639,
		19110182, 19455915, 19807955, 20166421, 20531432, 20903112, 21281587, 21666985, 22059436,
		22459074, 22866034, 23280455, 23702478, 24132248, 24569910, 25015616, 25469517, 25931770,
		26402533, 26881969, 27370244, 27867525, 28373985, 28889800, 29415148, 29950213, 30495180,
		31050239, 31615585, 32191416, 32777933, 33375342, 33983854, 34603682, 35235046, 35878169,
		36533278, 37200606, 37880389, 38572871, 39278298, 39996922, 40729000, 41474794, 42234573,
		43008610, 43797183, 44600578, 45419086, 46253002, 47102631, 47968280, 48850266, 49748911,
		50664543, 51597499, 52548120, 53516758, 54503768, 55509517, 56534375, 57578724, 58642952,
		59727454, 60832637, 61958912, 63106703, 64276440, 65468563, 66683522, 67921777, 69183795,
		70470056, 71781049, 73117274, 74479241, 75867471, 77282497, 78724863, 80195123, 81693847,
		83221614, 84779017, 86366660, 87985162, 89635156, 91317287, 93032214, 94780612, 96563170,
		98380592, 100000000,
	};
	u32 lo = 0, hi, mid, step, dx;

	if (nits_10000 >= 100000000U)
		return 4095;
	if (nits_10000 < samples[0]) {
		hi = sizeof(low_thresholds);
		while (lo < hi) {
			mid = (lo + hi) / 2;
			if (nits_10000 >= low_thresholds[mid])
				lo = mid + 1;
			else
				hi = mid;
		}
		return (u16)lo;
	}
	if (nits_10000 >= 1000000U && nits_10000 % 10000U == 0)
		return dv_hdr10_max_lum_to_pq12(nits_10000 / 10000U);

	hi = sizeof(samples) / sizeof(samples[0]) - 1;
	while (hi - lo > 1) {
		mid = (lo + hi) / 2;
		if (nits_10000 >= samples[mid])
			lo = mid;
		else
			hi = mid;
	}
	step = hi == sizeof(samples) / sizeof(samples[0]) - 1 ? 7 : 8;
	dx = samples[hi] - samples[lo];
	return (u16)(128 + lo * 8 +
		((nits_10000 - samples[lo]) * step + dx / 2) / dx);
}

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

static inline void dv_hdr10_l1_normalize_rpu_params(
	struct dv_hdr10_l1_rpu_params *p)
{
	u16 min_pq, avg_pq, max_pq, src_min, src_max;

	if (!p)
		return;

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

	p->min_pq = min_pq;
	p->avg_pq = avg_pq;
	p->max_pq = max_pq;
	p->source_min_pq = src_min;
	p->source_max_pq = src_max;
	p->active_left = (p->active_left > 8191) ? 8191 : p->active_left;
	p->active_right = (p->active_right > 8191) ? 8191 : p->active_right;
	p->active_top = (p->active_top > 8191) ? 8191 : p->active_top;
	p->active_bottom = (p->active_bottom > 8191) ? 8191 : p->active_bottom;
	if (!p->max_dml)
		p->max_dml = 1000;
	if (!p->min_dml)
		p->min_dml = 50;
}

/*
 * Build a raw RBSP Profile 8.1 RPU buffer directly matching what Amlogic
 * dovi5.ko / dovi.ko metadata_parser_process() expects (no 0x7C NAL header
 * and no HEVC 0x03 emulation prevention bytes, matching parse_sei_and_meta_ext):
 *   [00 00 00 01] [0x19 <payload> <crc32> 0x80]
 * Returns total byte length, or 0 on overflow.
 */
static inline u32 dv_hdr10_l1_build_rbsp(
	const struct dv_hdr10_l1_rpu_params *p,
	u8 *out_buf, u32 out_cap,
	void (*write_curves)(struct dv_l1_bsw *))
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

	write_curves(&w);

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
	dv_l1_bsw_put_ue(&w, p->l9_primaries == DV_HDR10_L9_CUSTOM ? 17 : 1);
	dv_l1_bsw_putn(&w, 9, 8);
	dv_l1_bsw_putn(&w, p->l9_primaries, 8);
	if (p->l9_primaries == DV_HDR10_L9_CUSTOM) {
		for (i = 0; i < 4; i++) {
			dv_l1_bsw_putn(&w, p->l9_xy[i][0], 16);
			dv_l1_bsw_putn(&w, p->l9_xy[i][1], 16);
		}
	}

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

static inline void dv_hdr10_l1_write_identity(struct dv_l1_bsw *w)
{
	u32 i;

	for (i = 0; i < 3; i++) {
		dv_l1_bsw_put_ue(w, 0);    /* num_pivots_minus2 */
		dv_l1_bsw_putn(w, 0, 10);
		dv_l1_bsw_putn(w, 1023, 10);
	}
	dv_l1_bsw_put_ue(w, 0);        /* num_x_partitions_minus1 */
	dv_l1_bsw_put_ue(w, 0);        /* num_y_partitions_minus1 */

	/* 3 channels identity polynomial y = 0 + 1*x */
	for (i = 0; i < 3; i++) {
		dv_l1_bsw_put_ue(w, 0);    /* mapping_idc */
		dv_l1_bsw_put_ue(w, 0);    /* poly_order_minus1 */
		dv_l1_bsw_put1(w, 0);      /* linear_interp_flag */
		dv_l1_bsw_put_se(w, 0);
		dv_l1_bsw_putn(w, 0, 23);
		dv_l1_bsw_put_se(w, 1);
		dv_l1_bsw_putn(w, 0, 23);
	}
}

static inline u32 dv_hdr10_l1_build_p81_rbsp(
	const struct dv_hdr10_l1_rpu_params *p, u8 *out_buf, u32 out_cap)
{
	return dv_hdr10_l1_build_rbsp(p, out_buf, out_cap,
				     dv_hdr10_l1_write_identity);
}

/* Wrap the Amlogic parser's RBSP as Annex B UNSPEC62, escaping the payload. */
static inline u32 dv_l1_rbsp_to_nalu(const u8 *rbsp, u32 rbsp_total,
				    u8 *out_buf, u32 out_cap)
{
	u32 i, out_len = 0, zeros = 0;

	if (rbsp_total <= 4 || !out_buf || out_cap < 6)
		return 0;

	/* Emit Annex-B start code + HEVC UNSPEC62 NAL header (0x7C 0x01) */
	out_buf[out_len++] = 0x00;
	out_buf[out_len++] = 0x00;
	out_buf[out_len++] = 0x00;
	out_buf[out_len++] = 0x01;
	out_buf[out_len++] = 0x7C;
	out_buf[out_len++] = 0x01;

	/* HEVC start-code emulation prevention (00 00 00..03 -> 00 00 03 xx) */
	for (i = 4; i < rbsp_total; i++) {
		u8 b = rbsp[i];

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

static inline u32 dv_hdr10_l1_build_p81_rpu(
	const struct dv_hdr10_l1_rpu_params *p, u8 *out_buf, u32 out_cap)
{
	u8 rbsp[DV_HDR10_L1_RPU_MAX_BYTES];
	u32 size = dv_hdr10_l1_build_p81_rbsp(p, rbsp, sizeof(rbsp));

	return dv_l1_rbsp_to_nalu(rbsp, size, out_buf, out_cap);
}

#endif /* _DV_HDR10_L1_H_ */
