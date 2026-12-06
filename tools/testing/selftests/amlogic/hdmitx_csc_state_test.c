/* SPDX-License-Identifier: GPL-2.0 */
/* gcc -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined \
 *     tools/testing/selftests/amlogic/hdmitx_csc_state_test.c -o /tmp/hdmitx_csc_test
 */
#include <assert.h>
#include <stdio.h>

#include "../../../../drivers/amlogic/media/vout/hdmitx/hdmi_tx_20/hdmitx_csc_state.h"

static void expect_format(unsigned int vp_conf, unsigned int vp_remap,
	unsigned int vp_pr_cd, unsigned int vpu_fmt, unsigned int tx_invid0,
	bool csc_yuv_to_rgb, unsigned int expected_cs, unsigned int expected_depth)
{
	unsigned int cs, depth;

	assert(hdmitx_decode_pixel_format(vp_conf, vp_remap, vp_pr_cd, vpu_fmt,
					tx_invid0, csc_yuv_to_rgb, &cs, &depth));
	assert(cs == expected_cs);
	assert(depth == expected_depth);
}

static void test_yuv_formats(void)
{
	bool yuv_to_rgb = hdmitx_csc_is_yuv_to_rgb(1, 0x61, 0);

	/* U-Boot 12-bit identity CSC has A2 = 0 for both formats. */
	assert(!yuv_to_rgb);
	/* 4:2:0, CSC_CFG = 0 */
	expect_format(0x24, 0, 0x60, 2, 0x0d, yuv_to_rgb, COLORSPACE_YUV420, 12);
	/* 4:2:2, CSC_CFG = 2 */
	expect_format(0x0d, 2, 0x00, 0, 0x0d, yuv_to_rgb, COLORSPACE_YUV422, 12);

	/* Linux 4:4:4 12-bit with the CSC bypassed. */
	yuv_to_rgb = hdmitx_csc_is_yuv_to_rgb(0, 0x61, 0);
	assert(!yuv_to_rgb);
	expect_format(0x24, 0, 0x60, 0, 0x0d, yuv_to_rgb, COLORSPACE_YUV444, 12);
}

static void test_hdmi_rgb(void)
{
	uint16_t b1 = hdmitx_csc_coeff_from_regs(0x20, 0x00);
	uint16_t uboot_a2 = hdmitx_csc_coeff_from_regs(0x69, 0x26);
	uint16_t linux_a2 = hdmitx_csc_coeff_from_regs(0x69, 0xa8);
	bool yuv_to_rgb;

	/* BT.601, 8-bit. Both A2 values share the high byte. */
	yuv_to_rgb = hdmitx_csc_is_yuv_to_rgb(1, 0x41, b1);
	assert(yuv_to_rgb);
	expect_format(0x46, 0, 0x00, 0, 0x09, yuv_to_rgb, COLORSPACE_RGB444, 8);
	assert(uboot_a2 == 0x6926);
	assert(linux_a2 == 0x69a8);
	assert(uboot_a2 != linux_a2);
	assert(hdmitx_csc_coeff_from_regs(0xe9, 0x1a8) == linux_a2);

	/* BT.709, 10-bit */
	yuv_to_rgb = hdmitx_csc_is_yuv_to_rgb(1, 0x51, b1);
	assert(yuv_to_rgb);
	expect_format(0x24, 0, 0x50, 0, 0x0b, yuv_to_rgb, COLORSPACE_RGB444, 10);
	assert(hdmitx_csc_coeff_from_regs(0x71, 0x5b) == 0x715b);

	/* BT.2020, 12-bit */
	yuv_to_rgb = hdmitx_csc_is_yuv_to_rgb(1, 0x61, b1);
	assert(yuv_to_rgb);
	expect_format(0x24, 0, 0x60, 0, 0x0d, yuv_to_rgb, COLORSPACE_RGB444, 12);
	assert(hdmitx_csc_coeff_from_regs(0x6e, 0x20) == 0x6e20);
}

static void test_dvi_and_bypass(void)
{
	bool yuv_to_rgb;

	/* DVI with stale YCbCr AVI and the RGB matrix in the video path. */
	yuv_to_rgb = hdmitx_csc_is_yuv_to_rgb(1, 0x41, 0x2000);
	assert(yuv_to_rgb);
	expect_format(0x46, 0, 0x00, 0, 0x09, yuv_to_rgb, COLORSPACE_RGB444, 8);

	/* The programmed matrix remains in the registers after bypass. */
	yuv_to_rgb = hdmitx_csc_is_yuv_to_rgb(0, 0x41, 0x2000);
	assert(!yuv_to_rgb);
	expect_format(0x46, 0, 0x00, 0, 0x09, yuv_to_rgb, COLORSPACE_YUV444, 8);

	/* Standard DV RGB tunnel with the YUV444 input mapping. */
	yuv_to_rgb = hdmitx_csc_is_yuv_to_rgb(0, 0x41, 0);
	assert(!yuv_to_rgb);
	expect_format(0x46, 0, 0x00, 0, 0x09, yuv_to_rgb, COLORSPACE_YUV444, 8);

	/* Native RGB, including the alternate bypass selector and mapping mask. */
	expect_format(0x47, 0, 0x40, 0, 0x01, yuv_to_rgb, COLORSPACE_RGB444, 8);
	expect_format(0x24, 0, 0x50, 0, 0x03, yuv_to_rgb, COLORSPACE_RGB444, 10);
	expect_format(0x24, 0, 0x60, 0, 0x05, yuv_to_rgb, COLORSPACE_RGB444, 12);
	expect_format(0x24, 0, 0x70, 0, 0x87, yuv_to_rgb, COLORSPACE_RGB444, 16);
}

static void test_invalid_formats(void)
{
	unsigned int cs, depth;

	/* Active RGB conversion is incompatible with subsampled packing. */
	assert(!hdmitx_decode_pixel_format(0x0d, 2, 0x00, 0, 0x0d, true,
					  &cs, &depth));
	assert(!hdmitx_decode_pixel_format(0x24, 0, 0x60, 2, 0x0d, true,
					  &cs, &depth));

	/* Missing remapper, packer or bypass enable. */
	assert(!hdmitx_decode_pixel_format(0x05, 2, 0x00, 0, 0x0d, false,
					  &cs, &depth));
	assert(!hdmitx_decode_pixel_format(0x04, 0, 0x60, 0, 0x0d, false,
					  &cs, &depth));
	assert(!hdmitx_decode_pixel_format(0x06, 0, 0x00, 0, 0x09, false,
					  &cs, &depth));

	/* Reserved remap code, invalid depth codes and unsupported VPU format. */
	assert(!hdmitx_decode_pixel_format(0x0d, 3, 0x00, 0, 0x0d, false,
					  &cs, &depth));
	assert(!hdmitx_decode_pixel_format(0x24, 0, 0x40, 0, 0x09, false,
					  &cs, &depth));
	assert(!hdmitx_decode_pixel_format(0x24, 0, 0x80, 0, 0x0d, false,
					  &cs, &depth));
	assert(!hdmitx_decode_pixel_format(0x46, 0, 0x50, 0, 0x09, false,
					  &cs, &depth));
	assert(!hdmitx_decode_pixel_format(0x46, 0, 0x00, 3, 0x09, false,
					  &cs, &depth));
}

int main(void)
{
	assert(!hdmitx_csc_is_yuv_to_rgb(1, 0x40, 0x6535)); /* RGB to YUV */
	assert(!hdmitx_csc_is_yuv_to_rgb(1, 0x40, 0x2000)); /* wrong scale */
	assert(hdmitx_csc_is_yuv_to_rgb(3, 0x61, 0xa000)); /* reserved bits */
	test_yuv_formats();
	test_hdmi_rgb();
	test_dvi_and_bypass();
	test_invalid_formats();
	puts("hdmitx_csc_state_test passed");
	return 0;
}
