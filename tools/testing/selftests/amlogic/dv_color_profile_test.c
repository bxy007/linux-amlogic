/* SPDX-License-Identifier: GPL-2.0 */
/* cc -std=c11 -Wall -Wextra -Werror -fsanitize=undefined,address \
 *    tools/testing/selftests/amlogic/dv_color_profile_test.c -o /tmp/test-profile
 */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;
static s64 div64_s64(s64 a, s64 b) { return a / b; }

#include "../../../../drivers/amlogic/media/enhancement/amdolby_vision/dv_color_profile.h"

/* A V0 primary on x+y=1 whose xy round up in both decimal components. */
static void make_v0(u8 v[32])
{
	const u16 xy[] = { 2688, 1408, 1229, 2458, 614, 246 };
	int i;

	memset(v, 0, 32);
	v[0] = 0xf9;
	v[1] = 1;
	v[2] = 0x46;
	v[3] = 0xd0;
	for (i = 0; i < 3; i++) {
		u16 x = xy[2 * i], y = xy[2 * i + 1];

		v[6 + i * 3] = ((x & 15) << 4) | (y & 15);
		v[7 + i * 3] = x >> 4;
		v[8 + i * 3] = y >> 4;
	}
}

static const u32 native[26] = {
	[5] = 4096, [7] = 4096, [9] = (12U << 16) | 4096,
	[10] = 13, [11] = 400U << 18
};

int main(void)
{
	struct dv_color_profile_cache cp = {0};
	struct dv_hdr10_encoding_cache legacy = {0};
	struct dv_color_profile_req req;
	u32 dm[26], fallback[26];
	u8 v[32];
	int i;

	make_v0(v);
	dv_cp_req_reset(&req);
	req.mode = DV_CP_MODE_HDR;
	req.enable = 1;
	memcpy(dm, native, sizeof(dm));
	assert(dv_hdr10_update(&legacy, dm, true, true, v, 26) == 1);
	memcpy(dm, native, sizeof(dm));
	assert(dv_cp_update(&cp, dm, &req, v, 26) == 1);
	for (i = 0; i < 9; i++)
		assert(abs(cp.eff_mat[i] - legacy.matrix[i]) < 512);
	assert(dm[10] == native[10] && dm[11] == native[11]);

	req.mode = DV_CP_MODE_SDR;
	req.gamut = DV_GAMUT_BT709;
	memcpy(fallback, native, sizeof(fallback));
	assert(dv_cp_update(&cp, fallback, &req, v, 26) == 1);
	assert(fallback[10] == 0 && fallback[11] == (100U << 18));
	/* A bad destination can still normalize luminance and encode BT.709. */
	req.gamut = DV_GAMUT_CUSTOM;
	memcpy(dm, native, sizeof(dm));
	assert(dv_cp_update(&cp, dm, &req, v, 26) == -1 && cp.sdr_fallback);
	assert(!memcmp(dm, fallback, sizeof(dm)));
	/* When the source basis is unknown, apply luminance alone. */
	memset(v, 0, sizeof(v));
	memcpy(dm, native, sizeof(dm));
	assert(dv_cp_update(&cp, dm, &req, v, 26) == -1);
	for (i = 0; i < 9; i++)
		assert(cp.eff_mat[i] == (i % 4 ? 0 : DV_CP_Q20 / 4));
	assert(dm[10] == 0 && dm[11] == (100U << 18));
	assert((dm[5] & 65535) == (1U << cp.last_scale) / 4);
	make_v0(v);
	req.gamut = DV_GAMUT_BT709;
	memcpy(dm, native, sizeof(dm));
	assert(dv_cp_update(&cp, dm, &req, v, 26) == 1 && !cp.sdr_fallback);
	assert(!memcmp(dm, fallback, sizeof(dm)));

	memcpy(dm, native, sizeof(dm));
	dm[9] |= 16U << 16;
	memcpy(fallback, dm, sizeof(dm));
	assert(dv_cp_update(&cp, dm, &req, v, 26) == -2);
	assert(!memcmp(dm, fallback, sizeof(dm)));
	req.mode = DV_CP_MODE_DV;
	req.gamut = DV_GAMUT_DISPLAY;
	memcpy(dm, native, sizeof(dm));
	assert(dv_cp_update(&cp, dm, &req, v, 26) == 0);
	assert(!memcmp(dm, native, sizeof(dm)));
	memcpy(v + 9, v + 6, 3); /* equal R/G: identity shortcut must validate geometry */
	assert(dv_cp_update(&cp, dm, &req, v, 26) == -1);
	puts("Color-profile rounding, HDR basis, SDR fallback, scale and recovery passed");
	return 0;
}
