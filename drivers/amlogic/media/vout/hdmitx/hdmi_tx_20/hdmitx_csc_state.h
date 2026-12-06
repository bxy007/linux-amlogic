/* SPDX-License-Identifier: GPL-2.0 */
#ifndef HDMITX_CSC_STATE_H
#define HDMITX_CSC_STATE_H

#ifdef __KERNEL__
#include <linux/types.h>
#include <linux/amlogic/media/vout/hdmi_tx/hdmi_common.h>
#else
#include <stdbool.h>
#include <stdint.h>

/* AVI colorspace and DWC color-depth encodings from hdmi_common.h. */
enum hdmi_color_space {
	COLORSPACE_RGB444 = 0,
	COLORSPACE_YUV422 = 1,
	COLORSPACE_YUV444 = 2,
	COLORSPACE_YUV420 = 3,
};

enum hdmi_color_depth {
	COLORDEPTH_24B = 4,
	COLORDEPTH_30B = 5,
	COLORDEPTH_36B = 6,
	COLORDEPTH_48B = 7,
};
#endif

static inline uint16_t hdmitx_csc_coeff_from_regs(unsigned int msb,
	unsigned int lsb)
{
	return ((msb & 0x7fu) << 8) | (lsb & 0xffu);
}

static inline bool hdmitx_csc_is_yuv_to_rgb(unsigned int flowctrl,
	unsigned int scale, unsigned int b1)
{
	/* U-Boot can route subsampled YUV through an identity CSC matrix. */
	return (flowctrl & 1u) && (scale & 3u) == 1u &&
		(b1 & 0x7fffu) == 0x2000u;
}

/* The AVI colorspace can change independently of the physical pixel format. */
static inline bool hdmitx_decode_pixel_format(unsigned int vp_conf,
	unsigned int vp_remap, unsigned int vp_pr_cd, unsigned int vpu_fmt,
	unsigned int tx_invid0, bool csc_yuv_to_rgb, unsigned int *cs,
	unsigned int *depth)
{
	static const unsigned int depth_bits[] = { 8, 10, 12, 16 };
	unsigned int depth_code = (vp_pr_cd >> 4) & 0xf;
	unsigned int video_map = tx_invid0 & 0x1f;

	switch (vp_conf & 0x3) {
	case 1: /* YUV422 remapper */
		if (csc_yuv_to_rgb || !(vp_conf & (1u << 3)) ||
		    (vp_remap & 0x3) == 3)
			return false;
		*cs = COLORSPACE_YUV422;
		*depth = depth_bits[vp_remap & 0x3];
		return true;
	case 0: /* deep-color pixel packing */
		if (!(vp_conf & (1u << 5)) || depth_code < COLORDEPTH_30B ||
		    depth_code > COLORDEPTH_48B)
			return false;
		break;
	default: /* 8-bit bypass */
		if (!(vp_conf & (1u << 6)) ||
		    (depth_code && depth_code != COLORDEPTH_24B))
			return false;
		depth_code = COLORDEPTH_24B;
		break;
	}

	switch (vpu_fmt & 0x3) {
	case 0:
		/* Standard DV uses the YUV444 input mapping (0x09). */
		if (csc_yuv_to_rgb || video_map == 0x01 || video_map == 0x03 ||
		    video_map == 0x05 || video_map == 0x07)
			*cs = COLORSPACE_RGB444;
		else
			*cs = COLORSPACE_YUV444;
		break;
	case 2:
		if (csc_yuv_to_rgb)
			return false;
		*cs = COLORSPACE_YUV420;
		break;
	default:
		return false;
	}
	*depth = depth_bits[depth_code - COLORDEPTH_24B];
	return true;
}

#ifdef __KERNEL__
bool hdmitx_hw_csc_is_yuv_to_rgb(void);
#endif

#endif /* HDMITX_CSC_STATE_H */
