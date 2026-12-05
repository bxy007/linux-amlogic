/*
 * drivers/amlogic/media/enhancement/amdolby_vision/amdolby_vision.c
 *
 * Copyright (C) 2017 Amlogic, Inc. All rights reserved.
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 */

#include <linux/amlogic/media/vfm/av1_aux.h>
#include <asm/unaligned.h>

#include <linux/types.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/fs.h>
#include <linux/uaccess.h>
#include <linux/io.h>
#include <linux/errno.h>
#include <linux/dma-mapping.h>
#include <linux/platform_device.h>
#include <linux/ratelimit.h>
#include <linux/amlogic/media/vfm/vframe.h>
#include <linux/amlogic/media/video_sink/video.h>
#include <linux/amlogic/media/video_sink/video_signal_notify.h>
#include <linux/amlogic/media/amvecm/amvecm.h>
#include <linux/amlogic/media/vout/vout_notify.h>
#include <linux/amlogic/media/vfm/vframe_provider.h>
#include <linux/amlogic/media/vfm/vframe_receiver.h>
#include <linux/amlogic/media/utils/amstream.h>
#include "../amvecm/arch/vpp_regs.h"
#include "../amvecm/arch/vpp_hdr_regs.h"
#include "../amvecm/arch/vpp_dolbyvision_regs.h"
#include "../amvecm/amcsc.h"
#include "../amvecm/reg_helper.h"
#include <linux/amlogic/media/registers/regs/viu_regs.h>
#include <linux/amlogic/media/amdolbyvision/dolby_vision.h>
#include <linux/cma.h>
#include <linux/amlogic/media/codec_mm/codec_mm.h>
#include <linux/amlogic/media/vpu/vpu.h>
#include <linux/dma-contiguous.h>
#include <linux/amlogic/iomap.h>
#include <linux/poll.h>
#include <linux/compat.h>
#include <linux/workqueue.h>
#include <uapi/linux/amlogic/amdolby_vision_uapi.h>
#include "amdolby_vision.h"
#include "dv5_compat_abi.h"

#include <linux/device.h>
#include <linux/cdev.h>
#include <linux/of.h>
#include <linux/string.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/stat.h>
#include <linux/ctype.h>/* for parse_para_pq */
#include <linux/string.h>
#include <linux/vmalloc.h>
#include <linux/arm-smccc.h>
#include <linux/amlogic/media/vout/lcd/lcd_notify.h>
#include <linux/amlogic/media/vout/hdmi_tx/hdmi_tx_module.h>
#include "../../common/vfm/vfm.h"
#include <linux/math64.h>
#include <linux/ktime.h>
#include "dv_hdr10_encoding.h"
#include "dv_color_profile.h"
#include "dv_std_ycc.h"
#include "dv_std_ipt.h"
#include "dv_dyn_hdr_synth.h"

DEFINE_SPINLOCK(dovi_lock);

static unsigned int dolby_vision_probe_ok;
static const struct dolby_vision_func_s *p_funcs_stb;
static const struct dolby_vision_func_s *p_funcs_old;
static const struct dolby_vision_func_s *p_funcs_new;
static bool dv_setup_done;

#define AMDOLBY_VISION_NAME               "amdolby_vision"
#define AMDOLBY_VISION_CLASS_NAME         "amdolby_vision"

struct amdolby_vision_dev_s {
	dev_t             devt;
	struct cdev       cdev;
	dev_t             devno;
	struct device     *dev;
	struct class      *clsp;
	wait_queue_head_t dv_queue;
};
static struct amdolby_vision_dev_s amdolby_vision_dev;
struct dv_device_data_s dv_meson_dev;

static unsigned int dolby_vision_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
static DEFINE_SPINLOCK(dv_output_lock);
static u32 dv_output_generation = 1;
static u32 dv_core_output_generation;
static u32 dv_packet_output_generation;
static int dv_core_output_mode = -1;
static unsigned int dv_core_output_register_mode;
static bool dv_core_output_post_matrix;
static bool dv_context_reset_pending;
static int dolby_vision_mode_set(const char *val, const struct kernel_param *kp);
static int dv_committed_output_mode_get(char *buf, const struct kernel_param *kp);
static void dv_enable_locked(int enable);
static const struct kernel_param_ops dolby_vision_mode_ops = {
	.set = dolby_vision_mode_set,
	.get = param_get_uint,
};
module_param_cb(dolby_vision_mode, &dolby_vision_mode_ops, &dolby_vision_mode, 0664);
MODULE_PARM_DESC(dolby_vision_mode, "\n dolby_vision_mode\n");

static const struct kernel_param_ops dv_committed_output_mode_ops = {
	.get = dv_committed_output_mode_get,
};
module_param_cb(dv_committed_output_mode, &dv_committed_output_mode_ops, NULL, 0444);
MODULE_PARM_DESC(dv_committed_output_mode, "Applied core and HDMI output mode (-1 while pending)");

static unsigned int dolby_vision_target_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
module_param(dolby_vision_target_mode, uint, 0444);
MODULE_PARM_DESC(dolby_vision_target_mode, "\n dolby_vision_target_mode\n");

static unsigned int dolby_vision_profile = 0xff;
module_param(dolby_vision_profile, uint, 0664);
MODULE_PARM_DESC(dolby_vision_profile, "\n dolby_vision_profile\n");

static unsigned int primary_debug;
module_param(primary_debug, uint, 0664);
MODULE_PARM_DESC(primary_debug, "\n primary_debug\n");

/* STB: if sink support DV, always output DV*/
/*		else always output SDR/HDR */
/* #define DOLBY_VISION_FOLLOW_SINK		0 */

/* STB: output DV only if source is DV*/
/*		and sink support DV*/
/*		else always output SDR/HDR */
/* #define DOLBY_VISION_FOLLOW_SOURCE		1 */

/* STB: always follow dolby_vision_mode */
/* #define DOLBY_VISION_FORCE_OUTPUT_MODE	2 */

static unsigned int dolby_vision_policy = DOLBY_VISION_FOLLOW_SOURCE;
module_param(dolby_vision_policy, uint, 0664);
MODULE_PARM_DESC(dolby_vision_policy, "\n dolby_vision_policy\n");
static unsigned int force_yuv_range;
module_param(force_yuv_range, uint, 0664);
MODULE_PARM_DESC(force_yuv_range, "\n force_yuv_range\n");
static unsigned int last_dolby_vision_policy;

/* === HDR10 === */
/* bit0: follow sink 0: bypass hdr10 to vpp 1: process hdr10 by dolby core */
/* bit1: follow source 0: bypass hdr10 to vpp 1: process hdr10 by dolby core */
/* === HDR10+ === */
/* bit2: 0: bypass hdr10+ to vpp, 1: process hdr10+ as hdr10 by dolby core */
/* === SDR === */
/* bit5: follow sink 0: bypass SDR to vpp, 1: process SDR by dolby core */
/* bit6: follow source 0: bypass SDR to vpp, 1: process SDR by dolby core */
#define HDR_BY_DV_F_SINK 0x1
#define HDR_BY_DV_F_SRC 0x2
#define HDRP_BY_DV 0x4
#define HLG_BY_DV_F_SINK 0x8
#define HLG_BY_DV_F_SRC 0x10
#define SDR_BY_DV_F_SINK 0x20
#define SDR_BY_DV_F_SRC 0x40

static unsigned int dolby_vision_hdr10_policy = (HDR_BY_DV_F_SRC | HLG_BY_DV_F_SRC | SDR_BY_DV_F_SRC);
module_param(dolby_vision_hdr10_policy, uint, 0664);
MODULE_PARM_DESC(dolby_vision_hdr10_policy, "\n dolby_vision_hdr10_policy\n");
static unsigned int last_dolby_vision_hdr10_policy;

static bool dolby_vision_enable;
static int dolby_vision_enable_set(const char *val, const struct kernel_param *kp);
static const struct kernel_param_ops dolby_vision_enable_ops = {
	.set = dolby_vision_enable_set,
	.get = param_get_bool,
};
module_param_cb(dolby_vision_enable, &dolby_vision_enable_ops, &dolby_vision_enable, 0664);
MODULE_PARM_DESC(dolby_vision_enable, "\n dolby_vision_enable\n");

static bool dolby_vision_vsif_hold;
static bool vsif_hold_active;
static int dolby_vision_vsif_hold_set(const char *val, const struct kernel_param *kp);
static const struct kernel_param_ops dolby_vision_vsif_hold_ops = {
	.set = dolby_vision_vsif_hold_set,
	.get = param_get_bool,
};
module_param_cb(dolby_vision_vsif_hold, &dolby_vision_vsif_hold_ops, &dolby_vision_vsif_hold, 0664);
MODULE_PARM_DESC(dolby_vision_vsif_hold, "\n dolby_vision_vsif_hold\n");

static bool dolby_vision_efuse_bypass;
module_param(dolby_vision_efuse_bypass, bool, 0664);
MODULE_PARM_DESC(dolby_vision_efuse_bypass, "\n dolby_vision_efuse_bypass\n");
static bool efuse_mode;

static bool el_mode;

static uint dolby_vision_mask = 7;
module_param(dolby_vision_mask, uint, 0664);
MODULE_PARM_DESC(dolby_vision_mask, "\n dolby_vision_mask\n");

#define BYPASS_PROCESS 0
#define SDR_PROCESS 1
#define HDR_PROCESS 2
#define DV_PROCESS 3

static uint dolby_vision_status;
module_param(dolby_vision_status, uint, 0664);
MODULE_PARM_DESC(dolby_vision_status, "\n dolby_vision_status\n");

static u32 dv_new_blob_max_hz = 60;
module_param(dv_new_blob_max_hz, uint, 0664);
MODULE_PARM_DESC(dv_new_blob_max_hz, "\n dv_new_blob_max_hz\n");

/* delay before first frame toggle when core off->on */
static uint dolby_vision_wait_delay = 2;
module_param(dolby_vision_wait_delay, uint, 0664);
MODULE_PARM_DESC(dolby_vision_wait_delay, "\n dolby_vision_wait_delay\n");
static int dolby_vision_wait_count;

/* reset 1st fake frame (bit 0)*/
/*   and other fake frames (bit 1)*/
/*   and other toggle frames (bit 2) */
static uint dolby_vision_reset = (1 << 1) | (1 << 0);
module_param(dolby_vision_reset, uint, 0664);
MODULE_PARM_DESC(dolby_vision_reset, "\n dolby_vision_reset\n");

/* force run mode */
static uint dolby_vision_run_mode = 0xff; /* not force */
module_param(dolby_vision_run_mode, uint, 0664);
MODULE_PARM_DESC(dolby_vision_run_mode, "\n dolby_vision_run_mode\n");

/* number of fake frame (run mode = 1) */
#define RUN_MODE_DELAY 2
#define RUN_MODE_DELAY_GXM 3

static uint dolby_vision_run_mode_delay = RUN_MODE_DELAY;
module_param(dolby_vision_run_mode_delay, uint, 0664);
MODULE_PARM_DESC(dolby_vision_run_mode_delay, "\n dolby_vision_run_mode_delay\n");

/* reset control -- end << 8 | start */
static uint dolby_vision_reset_delay = (RUN_MODE_DELAY << 8) | RUN_MODE_DELAY;
module_param(dolby_vision_reset_delay, uint, 0664);
MODULE_PARM_DESC(dolby_vision_reset_delay, "\n dolby_vision_reset_delay\n");

static unsigned int dv_ll_output_mode = DOLBY_VISION_OUTPUT_MODE_HDR10;
module_param(dv_ll_output_mode, uint, 0664);
MODULE_PARM_DESC(dv_ll_output_mode, "\n dv_ll_output_mode\n");

#define DOLBY_VISION_LL_DISABLE 0
#define DOLBY_VISION_LL_YUV422  1
#define DOLBY_VISION_LL_RGB444  2
static u32 dolby_vision_ll_policy = DOLBY_VISION_LL_DISABLE;

#define DOLBY_CORE3_OUT_MODE_YCC_TUNNEL 5
uint amdv_multi_dv_mode;
EXPORT_SYMBOL(amdv_multi_dv_mode);
module_param(amdv_multi_dv_mode, uint, 0664);

uint xbmc_dv_l11_vsif = 1;
EXPORT_SYMBOL(xbmc_dv_l11_vsif);
module_param(xbmc_dv_l11_vsif, uint, 0664);

static uint dv_lut_dbg;
module_param(dv_lut_dbg, uint, 0644);
MODULE_PARM_DESC(dv_lut_dbg, "\n DV5 LUT-reapply instrumentation: 0=off (zero cost)\n");
static unsigned long dv_lut1_apply;
module_param(dv_lut1_apply, ulong, 0644);
static unsigned long dv_lut1_miss;
module_param(dv_lut1_miss, ulong, 0644);
static unsigned long dv_lut2_apply;
module_param(dv_lut2_apply, ulong, 0644);
static unsigned long dv_lut2_miss;
module_param(dv_lut2_miss, ulong, 0644);

module_param(dolby_vision_ll_policy, uint, 0664);
MODULE_PARM_DESC(dolby_vision_ll_policy, "\n dolby_vision_ll_policy\n");
static u32 last_dolby_vision_ll_policy = DOLBY_VISION_LL_DISABLE;

static unsigned int dolby_vision_src_format;
module_param(dolby_vision_src_format, uint, 0664);
MODULE_PARM_DESC(dolby_vision_src_format, "\n dolby_vision_src_format\n");

static unsigned int force_mel;
module_param(force_mel, uint, 0664);
MODULE_PARM_DESC(force_mel, "\n force_mel\n");

/*bit0: 0-> efuse, 1->no efuse; */
/*bit1: 1->ko loaded*/
/*bit2: 1-> value updated*/
static int support_info;
int get_dv_support_info(void)
{
	return support_info;
}
EXPORT_SYMBOL(get_dv_support_info);

static uint dolby_vision_on_count;
static bool dolby_vision_el_disable;

#define FLAG_FORCE_CVM				0x01
#define FLAG_BYPASS_CVM				0x02
#define FLAG_BYPASS_VPP				0x04
#define FLAG_USE_SINK_MIN_MAX		0x08
#define FLAG_CLKGATE_WHEN_LOAD_LUT	0x10
#define FLAG_SINGLE_STEP			0x20
#define FLAG_CERTIFICAION			0x40
#define FLAG_CHANGE_SEQ_HEAD		0x80
#define FLAG_DISABLE_COMPOSER		0x100
#define FLAG_BYPASS_CSC				0x200
#define FLAG_CHECK_ES_PTS			0x400
#define FLAG_DISABE_CORE_SETTING	0x800
#define FLAG_DISABLE_DMA_UPDATE		0x1000
#define FLAG_DISABLE_DOVI_OUT		0x2000
#define FLAG_FORCE_DOVI_LL			0x4000
#define FLAG_FORCE_RGB_OUTPUT		0x8000
#define FLAG_DOVI2HDR10_NOMAPPING	0x100000
#define FLAG_PRIORITY_GRAPHIC		0x200000
#define FLAG_DISABLE_LOAD_VSVDB		0x400000    // Not used
#define FLAG_DISABLE_CRC			0x800000
#define FLAG_ENABLE_EL				0x1000000   // Not used
#define FLAG_COPY_CORE1S0			0x2000000
#define FLAG_MUTE					0x4000000
#define FLAG_FORCE_HDMI_PKT			0x8000000
#define FLAG_RX_EMP_VSEM			0x20000000  // Not used
#define FLAG_TOGGLE_FRAME			0x80000000

#define FLAG_FRAME_DELAY_MASK	0xf
#define FLAG_FRAME_DELAY_SHIFT	16

static unsigned int dolby_vision_flags = FLAG_BYPASS_VPP | FLAG_FORCE_CVM;
module_param(dolby_vision_flags, uint, 0664);
MODULE_PARM_DESC(dolby_vision_flags, "\n dolby_vision_flags\n");

/* Sysfs writes can arrive while the vsync path is using the VSVDB. */
static DEFINE_SPINLOCK(vsvdb_lock);
static unsigned int xbmc_dv_vsvdb_inject_num;
static unsigned int xbmc_dv_vsvdb_source_lum_limit_num;
static unsigned int xbmc_dv_hdr10_for_dv_ll_inject_num;

static void reset_vsvdb_counters(void)
{
	xbmc_dv_vsvdb_inject_num = 0;
	xbmc_dv_vsvdb_source_lum_limit_num = 0;
	xbmc_dv_hdr10_for_dv_ll_inject_num = 0;
}

static int vsvdb_counter_set(const char *val, const struct kernel_param *kp)
{
	unsigned long flags;
	int ret;

	spin_lock_irqsave(&vsvdb_lock, flags);
	ret = param_set_uint(val, kp);
	spin_unlock_irqrestore(&vsvdb_lock, flags);
	return ret;
}

static int vsvdb_counter_get(char *buf, const struct kernel_param *kp)
{
	unsigned long flags;
	unsigned int value;

	spin_lock_irqsave(&vsvdb_lock, flags);
	value = *(unsigned int *)kp->arg;
	spin_unlock_irqrestore(&vsvdb_lock, flags);
	return sprintf(buf, "%u", value);
}

static const struct kernel_param_ops vsvdb_counter_ops = {
	.set = vsvdb_counter_set,
	.get = vsvdb_counter_get,
};

module_param_cb(xbmc_dv_vsvdb_inject_num, &vsvdb_counter_ops, &xbmc_dv_vsvdb_inject_num, 0664);
MODULE_PARM_DESC(xbmc_dv_vsvdb_inject_num, "\n xbmc_dv_vsvdb_inject_num\n");
module_param_cb(xbmc_dv_vsvdb_source_lum_limit_num, &vsvdb_counter_ops, &xbmc_dv_vsvdb_source_lum_limit_num, 0664);
MODULE_PARM_DESC(xbmc_dv_vsvdb_source_lum_limit_num, "\n xbmc_dv_vsvdb_source_lum_limit_num\n");
module_param_cb(xbmc_dv_hdr10_for_dv_ll_inject_num, &vsvdb_counter_ops, &xbmc_dv_hdr10_for_dv_ll_inject_num, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_for_dv_ll_inject_num, "\n xbmc_dv_hdr10_for_dv_ll_inject_num\n");

static int xbmc_dv_vsvdb_bool_set(const char *val, const struct kernel_param *kp)
{
	unsigned long flags;
	bool value;
	int ret = strtobool(val ? val : "1", &value);

	if (ret)
		return ret;
	spin_lock_irqsave(&vsvdb_lock, flags);
	WRITE_ONCE(*(bool *)kp->arg, value);
	reset_vsvdb_counters();
	spin_unlock_irqrestore(&vsvdb_lock, flags);
	return 0;
}

static const struct kernel_param_ops xbmc_dv_vsvdb_bool_ops = {
	.flags = KERNEL_PARAM_OPS_FL_NOARG,
	.set = xbmc_dv_vsvdb_bool_set,
	.get = param_get_bool,
};

static char xbmc_dv_vsvdb_payload[15];
static u8 injected_vsvdb[12] = { 0xeb, 0x01, 0x46, 0xd0, 0x00 };

static int vsvdb_payload_set(const char *val, const struct kernel_param *kp)
{
	unsigned long flags;
	size_t len = strlen(val);
	u8 payload[7];

	if (len && val[len - 1] == '\n')
		len--;
	if (len && (len != 2 * sizeof(payload) || hex2bin(payload, val, sizeof(payload))))
		return -EINVAL;

	spin_lock_irqsave(&vsvdb_lock, flags);
	if (len) {
		memcpy(xbmc_dv_vsvdb_payload, val, len);
		memcpy(injected_vsvdb + 5, payload, sizeof(payload));
	}
	xbmc_dv_vsvdb_payload[len] = '\0';
	reset_vsvdb_counters();
	spin_unlock_irqrestore(&vsvdb_lock, flags);
	return 0;
}

static int vsvdb_payload_get(char *buf, const struct kernel_param *kp)
{
	/* Sysfs serializes this getter with vsvdb_payload_set(). */
	return sprintf(buf, "%s", xbmc_dv_vsvdb_payload);
}

static const struct kernel_param_ops vsvdb_payload_ops = {
	.set = vsvdb_payload_set,
	.get = vsvdb_payload_get,
};

static bool xbmc_dv_vsvdb_inject;
module_param_cb(xbmc_dv_vsvdb_inject, &xbmc_dv_vsvdb_bool_ops, &xbmc_dv_vsvdb_inject, 0664);
MODULE_PARM_DESC(xbmc_dv_vsvdb_inject, "\n xbmc_dv_vsvdb_inject\n");

module_param_cb(xbmc_dv_vsvdb_payload, &vsvdb_payload_ops, NULL, 0664);
MODULE_PARM_DESC(xbmc_dv_vsvdb_payload, "\n xbmc_dv_vsvdb_payload\n");

static bool xbmc_dv_vsvdb_v1 = true;
module_param_cb(xbmc_dv_vsvdb_v1, &xbmc_dv_vsvdb_bool_ops, &xbmc_dv_vsvdb_v1, 0664);
MODULE_PARM_DESC(xbmc_dv_vsvdb_v1, "\n xbmc_dv_vsvdb_v1\n");

static bool xbmc_dv_hdr10_for_dv_ll;
module_param_cb(xbmc_dv_hdr10_for_dv_ll, &xbmc_dv_vsvdb_bool_ops, &xbmc_dv_hdr10_for_dv_ll, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_for_dv_ll, "\n xbmc_dv_hdr10_for_dv_ll\n");

static unsigned int xbmc_dv_el_type = 0;
module_param(xbmc_dv_el_type, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_el_type, "\n xbmc_dv_el_type\n");

static unsigned int xbmc_dv_profile = 0;
module_param(xbmc_dv_profile, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_profile, "\n xbmc_dv_profile\n");

// static bool xbmc_dv_hdr10plus_conv = false;
// module_param(xbmc_dv_hdr10plus_conv, bool, 0664);
// MODULE_PARM_DESC(xbmc_dv_hdr10plus_conv, "\n xbmc_dv_hdr10plus_conv\n");

static unsigned int xbmc_dv_type = 0;
module_param(xbmc_dv_type, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_type, "\n xbmc_dv_type\n");

static u16 xbmc_dv_md_source_max_pq = 0;
module_param(xbmc_dv_md_source_max_pq, ushort, 0664);
MODULE_PARM_DESC(xbmc_dv_md_source_max_pq, "\n xbmc_dv_md_source_max_pq\n");

static u16 xbmc_dv_md_source_min_pq = 0;
module_param(xbmc_dv_md_source_min_pq, ushort, 0664);
MODULE_PARM_DESC(xbmc_dv_md_source_min_pq, "\n xbmc_dv_md_source_min_pq\n");

static u16 xbmc_dv_md_level_6_max_lum = 0;
module_param(xbmc_dv_md_level_6_max_lum, ushort, 0664);
MODULE_PARM_DESC(xbmc_dv_md_level_6_max_lum, "\n xbmc_dv_md_level_6_max_lum\n");

static u16 xbmc_dv_md_level_6_min_lum = 0;
module_param(xbmc_dv_md_level_6_min_lum, ushort, 0664);
MODULE_PARM_DESC(xbmc_dv_md_level_6_min_lum, "\n xbmc_dv_md_level_6_min_lum\n");

static u16 xbmc_dv_md_level_6_max_cll = 0;
module_param(xbmc_dv_md_level_6_max_cll, ushort, 0664);
MODULE_PARM_DESC(xbmc_dv_md_level_6_max_cll, "\n xbmc_dv_md_level_6_max_cll\n");

static u16 xbmc_dv_md_level_6_max_fall = 0;
module_param(xbmc_dv_md_level_6_max_fall, ushort, 0664);
MODULE_PARM_DESC(xbmc_dv_md_level_6_max_fall, "\n xbmc_dv_md_level_6_max_fall\n");

static u32 xbmc_dv_hdr10_max_lum = 0;
module_param(xbmc_dv_hdr10_max_lum, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_max_lum, "\n xbmc_dv_hdr10_max_lum\n");

static u32 xbmc_dv_hdr10_min_lum = 0;
module_param(xbmc_dv_hdr10_min_lum, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_min_lum, "\n xbmc_dv_hdr10_min_lum\n");

static u32 xbmc_dv_sdr_src_max_nits = 0;
module_param(xbmc_dv_sdr_src_max_nits, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_sdr_src_max_nits, "\n xbmc_dv_sdr_src_max_nits\n");

/*
 * Dynamic per-frame HDR10 L1 analyzer & Profile 8.1 RPU synthesizer:
 *   mode = 0: disabled (default, zero overhead)
 *   mode = 1: active dynamic P8.1 RPU synthesis on static HDR10
 *   mode = 2: shadow compare against native DV L1 + active on HDR10
 */
static u32 xbmc_dv_hdr10_l1_mode = 0;
static bool dv_l1_mode_reparse_pending;
static void dv_l1_on_mode_change(u32 prev_mode, u32 new_mode);

static int xbmc_dv_hdr10_l1_mode_set(const char *val, const struct kernel_param *kp)
{
	u32 prev = READ_ONCE(xbmc_dv_hdr10_l1_mode);
	u32 next;
	int ret = param_set_uint(val, kp);

	if (ret)
		return ret;
	next = READ_ONCE(xbmc_dv_hdr10_l1_mode);
	if (next > 2) {
		WRITE_ONCE(xbmc_dv_hdr10_l1_mode, prev);
		return -EINVAL;
	}
	if (next != prev)
		dv_l1_on_mode_change(prev, next);
	return 0;
}

static const struct kernel_param_ops xbmc_dv_hdr10_l1_mode_ops = {
	.set = xbmc_dv_hdr10_l1_mode_set,
	.get = param_get_uint,
};
module_param_cb(xbmc_dv_hdr10_l1_mode, &xbmc_dv_hdr10_l1_mode_ops, &xbmc_dv_hdr10_l1_mode, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_l1_mode,
		 "\n 0:off 1:HDR10->P8.1 dynamic L1 2:shadow DV compare + active HDR10\n");

static u32 xbmc_dv_hdr10_l1_dw_ratio = 0;
module_param(xbmc_dv_hdr10_l1_dw_ratio, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_l1_dw_ratio,
		 "\n HEVC DW ratio: 0:auto (<=32fps:1920x1080, >32fps:960x540), 2:mode 5, 4:mode 3\n");

static u32 xbmc_dv_hdr10_l1_pct = DV_HDR10_L1_DEFAULT_PCT;
module_param(xbmc_dv_hdr10_l1_pct, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_l1_pct,
		 "\n max_pq percentile in 1/100000 units (99980 adds spatial peak support, 100000=exact max)\n");

static u32 xbmc_dv_hdr10_l1_smooth = 1;
module_param(xbmc_dv_hdr10_l1_smooth, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_l1_smooth,
		 "\n 1:scene-cut-aware temporal smoothing 0:raw per-frame L1\n");

static u32 xbmc_dv_hdr10_l1_flags = 0;
module_param(xbmc_dv_hdr10_l1_flags, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_l1_flags,
		 "\n bit0:swap64 bit1:swap_uv bit2:y_half_lsb_bias bit3:zero_l5 bit4:log30 bit5:force_scalar\n");

#if defined(CONFIG_ARM64) && defined(CONFIG_KERNEL_MODE_NEON)
#include <asm/neon.h>

extern void dv_hdr10_l1_neon_scan_strip(
	const u8 *y_plane, const u8 *uv_plane,
	u32 y_stride, u32 uv_stride,
	u32 x0, u32 x1, u32 r_start, u32 r_end, u32 row_step,
	s32 c_y, s32 y_off, s32 y_bias_plus512,
	s32 c_vr, s32 c_ug, s32 c_vg, s32 c_ub,
	bool uv_is_nv12,
	u32 *hist_max, u32 *hist_min,
	u64 *sum_max_io, u16 *abs_max_io, u16 *abs_min_io,
	u16 *peak_tiles, u32 tile_columns);

static void dv_hdr10_l1_scan_neon(
	const u8 *y_plane, const u8 *uv_plane,
	u32 y_stride, u32 uv_stride,
	u32 x0, u32 x1, u32 y0, u32 y1, u32 row_step,
	bool full_range, bool uv_is_nv12, s32 y_bias_q10,
	u32 *hist_max, u32 *hist_min,
	u64 *sum_max_pq_out, u16 *abs_max_out, u16 *abs_min_out, u16 *peak_tiles)
{
	const s32 c_y  = full_range ? 16444 : 19147;
	const s32 y_off = full_range ? 0 : 16;
	const s32 c_vr = full_range ? 24249 : 27604;
	const s32 c_ug = full_range ? -2706 : -3080;
	const s32 c_vg = full_range ? -9396 : -10696;
	const s32 c_ub = full_range ? 30938 : 35219;
	const s32 y_bias_plus512 = y_bias_q10 + 512;
	const u32 tile_columns = (x1 - x0 + DV_HDR10_L1_PEAK_TILE - 1) / DV_HDR10_L1_PEAK_TILE;
	u64 sum_max = 0;
	u16 abs_max = 0;
	u16 abs_min = 4095;
	u32 r;

	for (r = y0; r < y1; r += 32) {
		u32 r_end = r + 32;
		u16 *strip_peaks = peak_tiles ? peak_tiles +
			((r - y0) / DV_HDR10_L1_PEAK_TILE) * tile_columns : NULL;

		if (r_end > y1)
			r_end = y1;
		kernel_neon_begin();
		dv_hdr10_l1_neon_scan_strip(
			y_plane, uv_plane, y_stride, uv_stride,
			x0, x1, r, r_end, row_step,
			c_y, y_off, y_bias_plus512,
			c_vr, c_ug, c_vg, c_ub,
			uv_is_nv12,
			hist_max, hist_min,
			&sum_max, &abs_max, &abs_min, strip_peaks, tile_columns);
		kernel_neon_end();
		cond_resched();
	}

	*sum_max_pq_out = sum_max;
	*abs_max_out = abs_max;
	*abs_min_out = abs_min;
}
#endif

#define DV_L1_CACHE_SIZE 64
#define DV_L1_MAX_ACTIVE_SESSIONS 4

struct dv_l1_cache_entry {
	u32 session_id;
	u64 frame_id;
	u32 reset_seq;
	struct dv_hdr10_l1_frame_stats stats;
	bool valid;
};

struct dv_l1_work_slot {
	u32 sid;
	u32 seen_seq;
	struct dv_hdr10_l1_crop_state crop_st;
	struct dv_hdr10_l1_smoother smooth_st;
};

static DEFINE_MUTEX(dv_l1_work_lock);
static DEFINE_SPINLOCK(dv_l1_cache_lock);
static atomic_t dv_l1_reset_seq = ATOMIC_INIT(0);
static u32 dv_l1_next_session;
static u32 dv_l1_active_sessions[DV_L1_MAX_ACTIVE_SESSIONS];
static u32 dv_l1_last_synth_session;
static u64 dv_l1_last_synth_frame_id;
static u32 dv_l1_last_synth_seq;
static u32 dv_l1_tel_seq;
static u32 dv_l1_hist_max[DV_HDR10_L1_HIST_BINS];
static u32 dv_l1_hist_min[DV_HDR10_L1_MIN_HIST_BINS];
static u16 dv_l1_peak_tiles[DV_HDR10_L1_PEAK_TILES_MAX];
static struct dv_l1_work_slot dv_l1_work_slots[DV_L1_MAX_ACTIVE_SESSIONS];
static struct dv_l1_cache_entry dv_l1_cache[DV_L1_CACHE_SIZE];
static u32 dv_l1_cache_head;
static bool dv_l1_last_frame_synth;
/* The hardware setting retains its origin even after its metadata is invalidated. */
static bool dv_l1_applied_setting_from_synth;

struct dv_l1_meta_slot {
	bool is_synth;
	bool new_blob;
	u32 session;
	u64 frame_id;
	u32 seq;
	struct dv_hdr10_l1_rpu_params rpu;
	u16 rpu_rbsp_len;
	u8 rpu_rbsp[AMDV_SYNTH_RPU_MAX_BYTES];
};
static struct dv_l1_meta_slot dv_l1_meta_slots[2];
static struct dv_l1_meta_slot dv_l1_pending_setting_id;
static bool dv_l1_pending_setting_aborted;
static char *synth_snap_md_buf;
static char *synth_snap_comp_buf;

struct dv_out_meta_state {
	bool valid;
	bool synth_active;
	bool legacy_vs10;
	bool synth_fallback;
	bool lldv;
	bool tunnel;
	u8 compat_id;
	u8 source_kind;
	u8 output_mode;
	u8 l1_mode;
	u32 output_generation;
	u32 meta_seq;
	u32 session_id;
	u64 frame_id;
	u16 video_width;
	u16 video_height;
	struct dv_hdr10_l1_rpu_params rpu;
	u16 rpu_rbsp_len;
	u8 rpu_rbsp[AMDV_SYNTH_RPU_MAX_BYTES];
};
static struct dv_out_meta_state dv_pending_out_meta;
static struct dv_out_meta_state dv_applied_out_meta;
static u32 dv_out_meta_seq;

static void dv_l1_invalidate_meta_for_session_locked(u32 sid);
static bool dv_l1_active_synth_valid(const struct vframe_s *vf);
static u32 dv_hdr_l1_capture_mode(void);
static u32 dv_hdr_l1_frame_mode(const struct vframe_s *vf);

static struct {
	u64 frames;
	u64 synth_frames;
	u64 reduced_frames;
	u64 cache_hit;
	u64 cache_miss;
	u64 analysis_skip;
	u64 parse_err;
	u64 cp_reject;
	u64 total_us;
	u32 max_us;
	u32 scene_cuts;
	struct dv_hdr10_l1_frame_stats last;
	u64 shadow_frames;
	u64 shadow_err_min;
	u64 shadow_err_avg;
	u64 shadow_err_max;
	u16 shadow_last_comp[3];
	u16 shadow_last_real[3];
	u16 shadow_last_raw[3];
} dv_l1_tel;

static bool dv_l1_session_active_locked(u32 sid)
{
	int i;

	if (!sid)
		return false;
	for (i = 0; i < DV_L1_MAX_ACTIVE_SESSIONS; i++) {
		if (dv_l1_active_sessions[i] == sid)
			return true;
	}
	return false;
}

static void dv_l1_clear_last_synth_locked(void)
{
	dv_l1_last_frame_synth = false;
	dv_l1_last_synth_session = 0;
	dv_l1_last_synth_frame_id = 0;
	dv_l1_last_synth_seq = 0;
}

static void dv_l1_invalidate_session_cache_locked(u32 sid)
{
	int i;

	if (!sid)
		return;
	for (i = 0; i < DV_L1_CACHE_SIZE; i++) {
		if (dv_l1_cache[i].valid && dv_l1_cache[i].session_id == sid)
			dv_l1_cache[i].valid = false;
	}
	if (dv_l1_last_synth_session == sid)
		dv_l1_clear_last_synth_locked();
	dv_l1_invalidate_meta_for_session_locked(sid);
}

static int dv_hdr10_l1_status_get(char *buf, const struct kernel_param *kp)
{
	unsigned long flags;
	u64 frames, synth, reduced, hit, miss, skip, perr, reject, avg_us, sh_n;
	u64 mae_min = 0, mae_avg = 0, mae_max = 0;
	u32 max_us, cuts;
	struct dv_hdr10_l1_frame_stats last;
	u16 sh_c[3], sh_r[3], sh_raw[3];

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	frames = dv_l1_tel.frames;
	synth = dv_l1_tel.synth_frames;
	reduced = dv_l1_tel.reduced_frames;
	hit = dv_l1_tel.cache_hit;
	miss = dv_l1_tel.cache_miss;
	skip = dv_l1_tel.analysis_skip;
	perr = dv_l1_tel.parse_err;
	reject = dv_l1_tel.cp_reject;
	avg_us = frames ? div64_u64(dv_l1_tel.total_us, frames) : 0;
	max_us = dv_l1_tel.max_us;
	last = dv_l1_tel.last;
	cuts = dv_l1_tel.scene_cuts;
	sh_n = dv_l1_tel.shadow_frames;
	if (sh_n) {
		mae_min = div64_u64(dv_l1_tel.shadow_err_min, sh_n);
		mae_avg = div64_u64(dv_l1_tel.shadow_err_avg, sh_n);
		mae_max = div64_u64(dv_l1_tel.shadow_err_max, sh_n);
	}
	memcpy(sh_c, dv_l1_tel.shadow_last_comp, sizeof(sh_c));
	memcpy(sh_r, dv_l1_tel.shadow_last_real, sizeof(sh_r));
	memcpy(sh_raw, dv_l1_tel.shadow_last_raw, sizeof(sh_raw));
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);

	return scnprintf(buf, PAGE_SIZE,
		"mode=%u ratio=%u pct=%u smooth=%u flags=0x%x neon=%u\n"
		"frames=%llu synth=%llu cache_hit=%llu cache_miss=%llu parse_err=%llu analysis_skip=%llu cp_reject=%llu reduced=%llu\n"
		"dw=%ux%u src=%ux%u crop=%u,%u,%u,%u cuts=%u full_range=%u\n"
		"us_last=%u us_avg=%llu us_max=%u\n"
		"raw=%u,%u,%u l1=%u,%u,%u\n"
		"sample_y=%02x,%02x,%02x,%02x,%02x,%02x,%02x,%02x\n"
		"sample_uv=%02x,%02x,%02x,%02x,%02x,%02x,%02x,%02x\n"
		"shadow_n=%llu mae=%llu,%llu,%llu last_raw=%u,%u,%u last_comp=%u,%u,%u last_real=%u,%u,%u\n",
		xbmc_dv_hdr10_l1_mode, xbmc_dv_hdr10_l1_dw_ratio,
		xbmc_dv_hdr10_l1_pct, xbmc_dv_hdr10_l1_smooth,
		xbmc_dv_hdr10_l1_flags, last.used_neon,
		frames, synth, hit, miss, perr, skip, reject, reduced,
		last.dw_width, last.dw_height, last.src_width, last.src_height,
		last.active_left, last.active_right, last.active_top, last.active_bottom,
		cuts, last.full_range,
		last.analyze_us, avg_us, max_us,
		last.raw_min_pq, last.raw_avg_pq, last.raw_max_pq,
		last.min_pq, last.avg_pq, last.max_pq,
		last.sample_y[0], last.sample_y[1], last.sample_y[2], last.sample_y[3],
		last.sample_y[4], last.sample_y[5], last.sample_y[6], last.sample_y[7],
		last.sample_uv[0], last.sample_uv[1], last.sample_uv[2], last.sample_uv[3],
		last.sample_uv[4], last.sample_uv[5], last.sample_uv[6], last.sample_uv[7],
		sh_n, mae_min, mae_avg, mae_max,
		sh_raw[0], sh_raw[1], sh_raw[2],
		sh_c[0], sh_c[1], sh_c[2],
		sh_r[0], sh_r[1], sh_r[2]);
}

static const struct kernel_param_ops dv_hdr10_l1_status_ops = {
	.get = dv_hdr10_l1_status_get,
};
module_param_cb(dv_hdr10_l1_status, &dv_hdr10_l1_status_ops, NULL, 0444);
MODULE_PARM_DESC(dv_hdr10_l1_status, "\n Dynamic HDR10 L1 analyzer status\n");

int dv_hdr10_l1_want_dw_mode(u32 signal_type, int w, int h, u32 frame_dur,
			     bool is_el, bool is_duallayer)
{
	u32 present = (signal_type >> 29) & 0x1;
	u32 col_present = (signal_type >> 24) & 0x1;
	u32 transfer = (signal_type >> 8) & 0xff;

	u32 mode = dv_hdr_l1_capture_mode();

	if (mode == 0)
		return 0;
	if (is_el)
		return 0;
	/* In active mode 1, keep dual-layer Profile 7 FEL CMA headroom untouched */
	if (mode == 1 && is_duallayer)
		return 0;
	if (w < 640 || h < 360 || w > 4096 || h > 2304)
		return 0;
	/* Only enable double-write for ST.2084 PQ (transfer_characteristics == 16) */
	if (!present || !col_present || transfer != 16)
		return 0;

	if (xbmc_dv_hdr10_l1_dw_ratio >= 4)
		return 3;
	if (xbmc_dv_hdr10_l1_dw_ratio == 2)
		return 5;
	/* Auto (0): 1920x1080 (mode 5) for <=32fps cinema, 960x540 (mode 3) for 50/60fps HFR */
	if (frame_dur > 0 && frame_dur < 3000)
		return 3;
	return 5;
}
EXPORT_SYMBOL(dv_hdr10_l1_want_dw_mode);

u32 dv_hdr10_l1_current_reset_seq(void)
{
	return (u32)atomic_read(&dv_l1_reset_seq);
}
EXPORT_SYMBOL(dv_hdr10_l1_current_reset_seq);

u32 dv_hdr10_l1_session_begin(void)
{
	unsigned long flags;
	u32 sid = 0;
	int i, slot = -1;

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	for (i = 0; i < DV_L1_MAX_ACTIVE_SESSIONS; i++) {
		if (dv_l1_active_sessions[i] == 0) {
			slot = i;
			break;
		}
	}
	if (slot >= 0) {
		dv_l1_next_session++;
		if (dv_l1_next_session == 0)
			dv_l1_next_session = 1;
		sid = dv_l1_next_session;
		dv_l1_active_sessions[slot] = sid;
	}
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
	return sid;
}
EXPORT_SYMBOL(dv_hdr10_l1_session_begin);

void dv_hdr10_l1_session_end(u32 session_id)
{
	unsigned long flags;
	int i;

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	if (session_id == 0) {
		memset(dv_l1_active_sessions, 0, sizeof(dv_l1_active_sessions));
		atomic_inc(&dv_l1_reset_seq);
		memset(dv_l1_cache, 0, sizeof(dv_l1_cache));
		dv_l1_cache_head = 0;
		dv_l1_clear_last_synth_locked();
		dv_l1_invalidate_meta_for_session_locked(0);
	} else {
		for (i = 0; i < DV_L1_MAX_ACTIVE_SESSIONS; i++) {
			if (dv_l1_active_sessions[i] == session_id) {
				dv_l1_active_sessions[i] = 0;
				break;
			}
		}
		dv_l1_invalidate_session_cache_locked(session_id);
	}
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
}
EXPORT_SYMBOL(dv_hdr10_l1_session_end);

void dv_hdr10_l1_reset(void)
{
	unsigned long flags;

	/* Invalidate the analysis epoch across all live decoder sessions. */
	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	atomic_inc(&dv_l1_reset_seq);
	memset(dv_l1_cache, 0, sizeof(dv_l1_cache));
	dv_l1_cache_head = 0;
	dv_l1_clear_last_synth_locked();
	dv_l1_invalidate_meta_for_session_locked(0);
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
}
EXPORT_SYMBOL(dv_hdr10_l1_reset);

static bool dv_hdr10_l1_route_active(const struct vframe_s *vf, bool keep_route)
{
	unsigned long flags;
	bool active;

	if (!dv_hdr_l1_frame_mode(vf))
		return false;
	if (!vf)
		return keep_route;
	if (!vf->hdr10_l1_session)
		return false;

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	active = dv_l1_session_active_locked(vf->hdr10_l1_session);
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
	return active;
}

static bool dv_hdr10_l1_lookup(const struct vframe_s *vf,
			       struct dv_hdr10_l1_frame_stats *out,
			       u32 *out_seq)
{
	unsigned long flags;
	int i;
	u64 miss_n = 0;
	u32 vf_sid;
	u64 vf_fid;
	u32 cur_seq;

	if (!vf || !out)
		return false;

	vf_sid = vf->hdr10_l1_session;
	vf_fid = vf->hdr10_l1_frame_id;
	if (!vf_sid)
		return false;

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	cur_seq = (u32)atomic_read(&dv_l1_reset_seq);
	if (!dv_l1_session_active_locked(vf_sid)) {
		dv_l1_tel.cache_miss++;
		spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
		return false;
	}
	if (!vf_fid) {
		dv_l1_tel.analysis_skip++;
		spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
		return false;
	}
	for (i = 0; i < DV_L1_CACHE_SIZE; i++) {
		u32 idx = (dv_l1_cache_head + DV_L1_CACHE_SIZE - 1 - i) % DV_L1_CACHE_SIZE;
		struct dv_l1_cache_entry *e = &dv_l1_cache[idx];

		if (e->valid && e->session_id == vf_sid &&
		    e->frame_id == vf_fid && e->reset_seq == cur_seq) {
			*out = e->stats;
			if (out_seq)
				*out_seq = cur_seq;
			dv_l1_tel.cache_hit++;
			spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
			return true;
		}
	}
	dv_l1_tel.cache_miss++;
	miss_n = dv_l1_tel.cache_miss;
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);

	if ((xbmc_dv_hdr10_l1_flags & 0x10) && miss_n <= 3)
		pr_info("dv_l1_miss[%llu]: sid=%u fid=%llu pts=%u head=0x%x\n",
			miss_n, vf_sid, vf_fid, vf->pts, vf->compHeadAddr);
	return false;
}

bool dv_hdr10_l1_analyze_vframe_uv(struct vframe_s *vf, u32 session_id,
				   u64 frame_id, u32 enqueue_seq, int dw_ratio,
				   bool backlogged, bool dw_nv12)
{
	const struct canvas_config_s *c0, *c1;
	u32 src_w, src_h, dw_w, dw_h, y_stride, uv_stride, uv_h;
	u32 l1_flags;
	u32 mode = dv_hdr_l1_capture_mode();
	size_t y_size, uv_size, y_alloc_size;
	u8 *y_virt = NULL, *uv_virt = NULL;
	bool full_range, uv_is_nv12, swap64, ok, valid_gen;
	s32 y_bias_q10;
	ktime_t t0;
	u32 elapsed_us;
	u32 cuts = 0;
	struct dv_hdr10_l1_frame_stats stats;
	struct dv_l1_work_slot *slot = NULL;
	unsigned long flags;
	int i;

	if (!vf || !mode)
		return false;
	/* Preserve the existing backlog cutoff for shadow analysis and bypass. */
	if (backlogged && (mode != 1 || !READ_ONCE(dolby_vision_enable)))
		return false;
	if (!session_id || !frame_id)
		return false;
	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	valid_gen = dv_l1_session_active_locked(session_id) &&
		    enqueue_seq == (u32)atomic_read(&dv_l1_reset_seq);
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
	if (!valid_gen)
		return false;
	if (vf->flag & VFRAME_FLAG_VIDEO_SECURE)
		return false;
	if (dw_ratio != 2 && dw_ratio != 4)
		return false;
	if (vf->canvas0Addr != (u32)-1)
		return false;
	if (vf->plane_num != 2)
		return false;

	c0 = &vf->canvas0_config[0];
	c1 = &vf->canvas0_config[1];
	if (!c0->phy_addr || c1->phy_addr <= c0->phy_addr ||
	    c0->block_mode != 0 || c1->block_mode != 0)
		return false;

	src_w = (vf->type & VIDTYPE_COMPRESS) ? vf->compWidth : vf->width;
	src_h = (vf->type & VIDTYPE_COMPRESS) ? vf->compHeight : vf->height;
	if (!src_w || !src_h || src_w > 0xffff || src_h > 0xffff)
		return false;

	y_stride = c0->width;
	uv_stride = c1->width;
	dw_w = (src_w / (u32)dw_ratio) & ~1U;
	dw_h = (src_h / (u32)dw_ratio) & ~1U;
	if (dw_h > c0->height)
		return false;
	uv_h = dw_h >> 1;
	if (c1->height < uv_h)
		return false;

	l1_flags = READ_ONCE(xbmc_dv_hdr10_l1_flags);
	swap64 = (l1_flags & 0x1) != 0;
	if (!dv_hdr10_l1_valid_planes(dw_w, dw_h, y_stride, uv_stride, swap64))
		return false;

	if (y_stride > (u32)(INT_MAX / dw_h) || uv_stride > (u32)(INT_MAX / uv_h))
		return false;
	y_size = (size_t)y_stride * (size_t)dw_h;
	uv_size = (size_t)uv_stride * (size_t)uv_h;

	/* Both L1 producers allocate contiguous DW planes: Y occupies twice
	 * the 64 KiB-rounded chroma allocation and is immediately followed by UV.
	 * Canvas heights alone cannot establish the bounds of these allocations.
	 */
	y_alloc_size = c1->phy_addr - c0->phy_addr;
	if (y_size > y_alloc_size || uv_size > y_alloc_size / 2)
		return false;

	t0 = ktime_get();
	y_virt = codec_mm_vmap(c0->phy_addr, y_size);
	uv_virt = codec_mm_vmap(c1->phy_addr, uv_size);
	if (!y_virt || !uv_virt) {
		if (y_virt)
			codec_mm_unmap_phyaddr(y_virt);
		if (uv_virt)
			codec_mm_unmap_phyaddr(uv_virt);
		return false;
	}

	codec_mm_dma_flush(y_virt, (int)y_size, DMA_FROM_DEVICE);
	codec_mm_dma_flush(uv_virt, (int)uv_size, DMA_FROM_DEVICE);

	full_range = ((vf->signal_type >> 25) & 0x1) != 0;
	uv_is_nv12 = dw_nv12 ^ ((l1_flags & 0x2) != 0);
	y_bias_q10 = (l1_flags & 0x4) ? 7180 : 0;

	mutex_lock(&dv_l1_work_lock);
	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	valid_gen = dv_l1_session_active_locked(session_id) &&
		    enqueue_seq == (u32)atomic_read(&dv_l1_reset_seq);
	if (valid_gen && dv_l1_tel_seq != enqueue_seq) {
		memset(&dv_l1_tel, 0, sizeof(dv_l1_tel));
		dv_l1_tel_seq = enqueue_seq;
	}
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
	if (!valid_gen) {
		mutex_unlock(&dv_l1_work_lock);
		codec_mm_unmap_phyaddr(uv_virt);
		codec_mm_unmap_phyaddr(y_virt);
		return false;
	}
	for (i = 0; i < DV_L1_MAX_ACTIVE_SESSIONS; i++) {
		if (dv_l1_work_slots[i].sid == session_id) {
			slot = &dv_l1_work_slots[i];
			break;
		}
	}
	if (!slot) {
		spin_lock_irqsave(&dv_l1_cache_lock, flags);
		for (i = 0; i < DV_L1_MAX_ACTIVE_SESSIONS; i++) {
			if (dv_l1_work_slots[i].sid == 0 ||
			    !dv_l1_session_active_locked(dv_l1_work_slots[i].sid)) {
				slot = &dv_l1_work_slots[i];
				break;
			}
		}
		spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
		if (!slot)
			slot = &dv_l1_work_slots[session_id % DV_L1_MAX_ACTIVE_SESSIONS];
		memset(slot, 0, sizeof(*slot));
		slot->sid = session_id;
		slot->seen_seq = enqueue_seq;
	} else if (slot->seen_seq != enqueue_seq) {
		memset(&slot->crop_st, 0, sizeof(slot->crop_st));
		memset(&slot->smooth_st, 0, sizeof(slot->smooth_st));
		slot->seen_seq = enqueue_seq;
	}

	{
		dv_hdr10_l1_scan_fn scan_fn = NULL;
#if defined(CONFIG_ARM64) && defined(CONFIG_KERNEL_MODE_NEON)
		if (!(l1_flags & 0x20))
			scan_fn = dv_hdr10_l1_scan_neon;
#endif
		ok = dv_hdr10_l1_analyze_nv21_ex(
			y_virt, uv_virt, y_stride, uv_stride,
			dw_w, dw_h, src_w, src_h,
			full_range, uv_is_nv12, swap64,
			xbmc_dv_hdr10_l1_pct, y_bias_q10,
			xbmc_dv_hdr10_l1_smooth != 0, backlogged,
			scan_fn, dv_l1_peak_tiles,
			dv_l1_hist_max, dv_l1_hist_min,
			&slot->crop_st, &slot->smooth_st, &stats);
	}
	cuts = slot->smooth_st.scene_cuts;
	mutex_unlock(&dv_l1_work_lock);

	codec_mm_unmap_phyaddr(uv_virt);
	codec_mm_unmap_phyaddr(y_virt);

	if (!ok)
		return false;

	elapsed_us = (u32)ktime_to_us(ktime_sub(ktime_get(), t0));
	stats.analyze_us = elapsed_us;

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	if (!dv_l1_session_active_locked(session_id) ||
	    enqueue_seq != (u32)atomic_read(&dv_l1_reset_seq)) {
		spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
		return false;
	}
	dv_l1_cache[dv_l1_cache_head].session_id = session_id;
	dv_l1_cache[dv_l1_cache_head].frame_id = frame_id;
	dv_l1_cache[dv_l1_cache_head].reset_seq = enqueue_seq;
	dv_l1_cache[dv_l1_cache_head].stats = stats;
	dv_l1_cache[dv_l1_cache_head].valid = true;
	dv_l1_cache_head = (dv_l1_cache_head + 1) % DV_L1_CACHE_SIZE;

	dv_l1_tel.frames++;
	if (backlogged)
		dv_l1_tel.reduced_frames++;
	dv_l1_tel.total_us += elapsed_us;
	if (elapsed_us > dv_l1_tel.max_us)
		dv_l1_tel.max_us = elapsed_us;
	dv_l1_tel.scene_cuts = cuts;
	dv_l1_tel.last = stats;
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);

	if ((xbmc_dv_hdr10_l1_flags & 0x10) && (dv_l1_tel.frames % 30 == 1))
		pr_info("dv_l1: f=%llu %ux%u %uus raw=(%u,%u,%u) sm=(%u,%u,%u) crop=(%u,%u,%u,%u) cut=%u\n",
			dv_l1_tel.frames, dw_w, dw_h, elapsed_us,
			stats.raw_min_pq, stats.raw_avg_pq, stats.raw_max_pq,
			stats.min_pq, stats.avg_pq, stats.max_pq,
			stats.active_left, stats.active_right,
			stats.active_top, stats.active_bottom,
			stats.scene_cut);
	return true;
}
EXPORT_SYMBOL(dv_hdr10_l1_analyze_vframe_uv);

bool dv_hdr10_l1_analyze_vframe(struct vframe_s *vf, u32 session_id,
				u64 frame_id, u32 enqueue_seq, int dw_ratio,
				bool backlogged)
{
	return dv_hdr10_l1_analyze_vframe_uv(vf, session_id, frame_id, enqueue_seq,
					    dw_ratio, backlogged,
					    vf && (vf->type & VIDTYPE_VIU_NV12));
}
EXPORT_SYMBOL(dv_hdr10_l1_analyze_vframe);

static u16 xbmc_dv_hdr10_max_cll = 0;
module_param(xbmc_dv_hdr10_max_cll, ushort, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_max_cll, "\n xbmc_dv_hdr10_max_cll\n");

static u16 xbmc_dv_hdr10_max_fall = 0;
module_param(xbmc_dv_hdr10_max_fall, ushort, 0664);
MODULE_PARM_DESC(xbmc_dv_hdr10_max_fall, "\n xbmc_dv_hdr10_max_fall\n");

static bool xbmc_meta_level_5 = false;
module_param(xbmc_meta_level_5, bool, 0664);
MODULE_PARM_DESC(xbmc_meta_level_5, "\n xbmc_meta_level_5\n");

static bool xbmc_meta_level_5_osd_st = false;
module_param(xbmc_meta_level_5_osd_st, bool, 0664);
MODULE_PARM_DESC(xbmc_meta_level_5_osd_st, "\n xbmc_meta_level_5_osd_st\n");

static bool xbmc_meta_level_5_subs_st = false;
module_param(xbmc_meta_level_5_subs_st, bool, 0664);
MODULE_PARM_DESC(xbmc_meta_level_5_subs_st, "\n xbmc_meta_level_5_subs_st\n");

static bool dolby_vision_xbmc_osd = false;
module_param(dolby_vision_xbmc_osd, bool, 0664);
MODULE_PARM_DESC(dolby_vision_xbmc_osd, "\n dolby_vision_xbmc_osd\n");

static bool dolby_vision_subtitles = false;
module_param(dolby_vision_subtitles, bool, 0664);
MODULE_PARM_DESC(dolby_vision_subtitles, "\n dolby_vision_subtitles\n");

static bool xbmc_osd_g2l_srgb = true;
static bool old_xbmc_osd_g2l_srgb = true;
static struct dm_lut_ipcore dv_core2_srgb_lut;
static bool dv_direct_hw_srgb_g2l_active;

/* IEC 61966-2-1 sRGB EOTF in Q24 (0..16777216) for Core2 G_SDR_RGB g_2_l LUT */
static const u32 dv_srgb_eotf_q24[256] = {
	       0,     5092,    10185,    15277,    20369,    25462,    30554,    35646,
	   40739,    45831,    50923,    56146,    61682,    67524,    73676,    80144,
	   86931,    94043,   101483,   109255,   117364,   125813,   134607,   143749,
	  153244,   163095,   173306,   183880,   194821,   206133,   217819,   229883,
	  242327,   255157,   268373,   281981,   295983,   310382,   325182,   340386,
	  355996,   372016,   388449,   405298,   422565,   440255,   458369,   476910,
	  495881,   515286,   535127,   555406,   576126,   597291,   618902,   640963,
	  663476,   686443,   709868,   733752,   758099,   782910,   808189,   833938,
	  860159,   886854,   914027,   941680,   969814,   998433,  1027538,  1057133,
	 1087218,  1117798,  1148873,  1180447,  1212520,  1245097,  1278179,  1311767,
	 1345865,  1380475,  1415598,  1451237,  1487394,  1524071,  1561270,  1598994,
	 1637244,  1676023,  1715332,  1755173,  1795550,  1836463,  1877915,  1919907,
	 1962442,  2005522,  2049149,  2093324,  2138049,  2183328,  2229161,  2275550,
	 2322497,  2370005,  2418074,  2466708,  2515908,  2565675,  2616012,  2666920,
	 2718402,  2770458,  2823092,  2876304,  2930097,  2984472,  3039432,  3094977,
	 3151110,  3207832,  3265145,  3323052,  3381553,  3440650,  3500346,  3560641,
	 3621538,  3683038,  3745144,  3807855,  3871176,  3935106,  3999648,  4064803,
	 4130573,  4196960,  4263965,  4331589,  4399836,  4468706,  4538200,  4608321,
	 4679069,  4750448,  4822457,  4895099,  4968376,  5042288,  5116838,  5192027,
	 5267856,  5344328,  5421443,  5499204,  5577611,  5656667,  5736372,  5816729,
	 5897738,  5979402,  6061722,  6144699,  6228335,  6312631,  6397589,  6483210,
	 6569496,  6656448,  6744068,  6832357,  6921317,  7010948,  7101253,  7192233,
	 7283889,  7376223,  7469237,  7562930,  7657306,  7752366,  7848110,  7944540,
	 8041658,  8139465,  8237963,  8337152,  8437035,  8537612,  8638885,  8740855,
	 8843524,  8946893,  9050964,  9155737,  9261215,  9367397,  9474287,  9581885,
	 9690192,  9799210,  9908940, 10019383, 10130542, 10242416, 10355008, 10468318,
	10582349, 10697100, 10812575, 10928773, 11045697, 11163346, 11281724, 11400831,
	11520668, 11641236, 11762538, 11884573, 12007344, 12130852, 12255098, 12380082,
	12505807, 12632274, 12759484, 12887438, 13016137, 13145583, 13275776, 13406719,
	13538412, 13670857, 13804054, 13938006, 14072712, 14208175, 14344396, 14481375,
	14619114, 14757615, 14896878, 15036905, 15177696, 15319253, 15461578, 15604671,
	15748533, 15893166, 16038571, 16184750, 16331702, 16479430, 16627934, 16777216,
};

static void dv_apply_core2_srgb_g2l(struct dm_lut_ipcore *lut)
{
	u32 lo = lut->g_2_l[0];
	u32 hi = lut->g_2_l[255];
	u64 span;
	int k;

	if (hi <= lo)
		return;

	span = (u64)(hi - lo);
	for (k = 0; k < 256; k++)
		lut->g_2_l[k] = lo +
			(u32)((span * dv_srgb_eotf_q24[k] + (1ULL << 23)) >> 24);
}

static int xbmc_osd_g2l_srgb_set(const char *val, const struct kernel_param *kp)
{
	bool prev = xbmc_osd_g2l_srgb;
	int ret = param_set_bool(val, kp);

	if (ret)
		return ret;

	if (xbmc_osd_g2l_srgb != prev)
		dolby_vision_flags |= FLAG_TOGGLE_FRAME;

	return 0;
}

static const struct kernel_param_ops xbmc_osd_g2l_srgb_ops = {
	.set = xbmc_osd_g2l_srgb_set,
	.get = param_get_bool,
};
module_param_cb(xbmc_osd_g2l_srgb, &xbmc_osd_g2l_srgb_ops, &xbmc_osd_g2l_srgb, 0664);
MODULE_PARM_DESC(xbmc_osd_g2l_srgb, "\n Use sRGB EOTF for Core2 G_SDR_RGB g_2_l LUT\n");

static unsigned int xbmc_dv_vp_tm = 0;
module_param(xbmc_dv_vp_tm, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_vp_tm, "\n xbmc_dv_vp_tm\n");

bool aml_linux_osd_sdr8 = true;
module_param(aml_linux_osd_sdr8, bool, 0664);
MODULE_PARM_DESC(aml_linux_osd_sdr8, "\n aml_linux_osd_sdr8\n");

// extern

unsigned int xbmc_dv_vp = 0;
module_param(xbmc_dv_vp, uint, 0664);
MODULE_PARM_DESC(xbmc_dv_vp, "\n xbmc_dv_vp\n");

bool xbmc_aml_linux_force_422 = false;
module_param(xbmc_aml_linux_force_422, bool, 0664);
MODULE_PARM_DESC(xbmc_aml_linux_force_422, "\n xbmc_aml_linux_force_422\n");

static bool xbmc_dv_deep_color;
module_param(xbmc_dv_deep_color, bool, 0664);
MODULE_PARM_DESC(xbmc_dv_deep_color, "\n xbmc_dv_deep_color\n");
static bool dv_vpp_12bit_active;
static bool dv_box2_vpp_saved;
static u32 dolby_ctrl_backup = 0x22000;
static u32 vpp_data_conv_para0_backup;
static u32 vpp_data_conv_para1_backup;

// extern

/*bit0:reset core1 reg; bit1:reset core2 reg;bit2:reset core3 reg*/
/*bit3: reset core1 lut; bit4: reset core2 lut*/
static unsigned int force_update_reg;
module_param(force_update_reg, uint, 0664);
MODULE_PARM_DESC(force_update_reg, "\n force_update_reg\n");

#define DV_NAME_LEN_MAX 32

static unsigned int htotal_add = 0x140;
static unsigned int vtotal_add = 0x40;
static unsigned int vsize_add;
static unsigned int vwidth = 0x8;
static unsigned int hwidth = 0x8;
static unsigned int vpotch = 0x10;
static unsigned int hpotch = 0x8;
static unsigned int g_htotal_add = 0x40;
static unsigned int g_vtotal_add = 0x80;
static unsigned int g_vsize_add;
static unsigned int g_vwidth = 0x18;
static unsigned int g_hwidth = 0x10;
static unsigned int g_vpotch = 0x10;
static unsigned int g_hpotch = 0x10;

/*dma size:1877x2x64 bit = 30032 byte*/
static unsigned int dma_size = 30032;
static dma_addr_t dma_paddr;
static void *dma_vaddr;
static unsigned int dma_start_line = 0x400;

#define CRC_BUFF_SIZE (256 * 1024)
static char *crc_output_buf;
static u32 crc_output_buff_off;
static u32 crc_count;
static u32 crc_bypass_count;
static u32 setting_update_count;
static s32 crc_read_delay;

static u32 core1_disp_hsize;
static u32 core1_disp_vsize;
static u32 vsync_count;
#define FLAG_VSYNC_CNT 10
#define MAX_TRANSITION_DELAY 5
#define MIN_TRANSITION_DELAY 2
#define MAX_CORE3_MD_SIZE 128 /* 512 byte */
#define DV_CORE3_MD_MAX_WORDS 204U
#define DV_CORE3_META_BYTES (1 + 4 * (DV_CORE3_MD_MAX_WORDS - 1))

static bool is_osd_off;
static bool force_reset_core2;
static int core1_switch;
static int core3_switch;
static bool force_set_lut;

/*core reg must be set at first time. bit0 is for core2, bit1 is for core3*/
static u32 first_reseted;
static char *ko_info;

module_param(vtotal_add, uint, 0664);
MODULE_PARM_DESC(vtotal_add, "\n vtotal_add\n");
module_param(vpotch, uint, 0664);
MODULE_PARM_DESC(vpotch, "\n vpotch\n");

/* for core2 timing setup tuning */
/* g_vtotal_add << 24 | g_vsize_add << 16 */
/* | g_vwidth << 8 | g_vpotch */
static unsigned int g_vtiming;
module_param(g_vtiming, uint, 0664);
MODULE_PARM_DESC(g_vtiming, "\n vpotch\n");

static unsigned int dolby_vision_target_min = 1; /* 0.0001 */

static unsigned int dolby_vision_target_lum_max[9] = {
	4000, 1000, 100,  // DOVI => DOVI/HDR/SDR
	1000, 1000, 100,  // HDR  => DOVI/HDR/SDR
	600,  1000, 100   // SDR  => DOVI/HDR/SDR
};
module_param_array(dolby_vision_target_lum_max, int, NULL, 0664);
MODULE_PARM_DESC(dolby_vision_target_lum_max, "\n dolby_vision_target_lum_max\n");

static unsigned int (*dolby_vision_target_max)[3] = (unsigned int (*)[3])dolby_vision_target_lum_max;

static inline int dv_target_lum_row(int src_format)
{
	switch (src_format) {
	case FORMAT_DOVI:
	case FORMAT_DOVI_LL:
		return FORMAT_DOVI;
	case FORMAT_HDR10:
	case FORMAT_HDR10PLUS:
	case FORMAT_HLG:
	case FORMAT_CUVA:
	case FORMAT_SDR_2020:
		return FORMAT_HDR10;
	default:
		return FORMAT_SDR;
	}
}

static inline int dv_target_lum_col(int dst_format)
{
	return (dst_format >= 0 && dst_format < 3) ? dst_format : FORMAT_SDR;
}

static u32 sdr_src_boost_nits(u32 max_cll)
{
	u32 cll = (max_cll >= 100 && max_cll <= 10000) ? max_cll : 0;

	if (xbmc_dv_sdr_src_max_nits >= 100)
		return (cll && cll < xbmc_dv_sdr_src_max_nits) ?
			cll : xbmc_dv_sdr_src_max_nits;
	if (xbmc_dv_sdr_src_max_nits == 1)
		return cll;
	return 0;
}

static unsigned int dolby_vision_default_max[3][3] = {
	{ 4000, 4000, 100 }, /* DOVI => DOVI/HDR/SDR */
	{ 1000, 1000, 100 }, /* HDR =>  DOVI/HDR/SDR */
	{ 600, 1000, 100 },  /* SDR =>  DOVI/HDR/SDR */
};

static unsigned int dolby_vision_graphic_min = 1; /* 0.0001 */
static unsigned int dolby_vision_graphic_max; /* 100 */
static unsigned int old_dolby_vision_graphic_max;
module_param(dolby_vision_graphic_min, uint, 0664);
MODULE_PARM_DESC(dolby_vision_graphic_min, "\n dolby_vision_graphic_min\n");
module_param(dolby_vision_graphic_max, uint, 0664);
MODULE_PARM_DESC(dolby_vision_graphic_max, "\n dolby_vision_graphic_max\n");

static unsigned int dv_HDR10_graphics_max = 300;
static unsigned int dv_graphic_blend_test;
module_param(dv_graphic_blend_test, uint, 0664);
MODULE_PARM_DESC(dv_graphic_blend_test, "\n dv_graphic_blend_test\n");

static unsigned int dv_target_graphics_max[3][3] = {
	{ 300, 316, 380 }, /* DOVI => DOVI/HDR/SDR */
	{ 300, 316, 100 }, /* HDR =>  DOVI/HDR/SDR */
	{ 300, 316, 100 }, /* SDR =>  DOVI/HDR/SDR */
};
static unsigned int dv_target_graphics_LL_max[3][3] = {
	{ 300, 316, 100 }, /* DOVI => DOVI/HDR/SDR */
	{ 210, 316, 100 }, /* HDR =>  DOVI/HDR/SDR */
	{ 300, 316, 100 }, /* SDR =>  DOVI/HDR/SDR */
};

/*these two parameters form OSD*/
static unsigned int osd_graphic_width = 1920;
static unsigned int osd_graphic_height = 1080;
static unsigned int new_osd_graphic_width = 1920;
static unsigned int new_osd_graphic_height = 1080;

static unsigned int dv_cert_graphic_width = 1920;
static unsigned int dv_cert_graphic_height = 1080;
module_param(dv_cert_graphic_width, uint, 0664);
MODULE_PARM_DESC(dv_cert_graphic_width, "\n dv_cert_graphic_width\n");
module_param(dv_cert_graphic_height, uint, 0664);
MODULE_PARM_DESC(dv_cert_graphic_height, "\n dv_cert_graphic_height\n");

static unsigned int enable_tunnel;
static u32 vpp_data_422T0444_backup;

/* 0: video priority 1: graphic priority */
static unsigned int dolby_vision_graphics_priority;
module_param(dolby_vision_graphics_priority, uint, 0664);
MODULE_PARM_DESC(dolby_vision_graphics_priority, "\n dolby_vision_graphics_priority\n");

// Default to 0 (Off) as dovi.ko used with S922X does not support atsc mode
static unsigned int atsc_sei = 0;
module_param(atsc_sei, uint, 0664);
MODULE_PARM_DESC(atsc_sei, "\n atsc_sei\n");

static struct dv_atsc p_atsc_md;

unsigned int debug_dolby;
module_param(debug_dolby, uint, 0664);
MODULE_PARM_DESC(debug_dolby, "\n debug_dolby\n");

static unsigned int debug_dolby_frame = 0xffff;
module_param(debug_dolby_frame, uint, 0664);
MODULE_PARM_DESC(debug_dolby_frame, "\n debug_dolby_frame\n");

static unsigned int dv_core3_md_dedup = 1;
module_param(dv_core3_md_dedup, uint, 0644);
MODULE_PARM_DESC(dv_core3_md_dedup,
	"\n skip core3 RPU-metadata register writes whose value is unchanged, default 1, 0 = off\n");

#define pr_dolby_dbg(fmt, args...)\
	do {\
		static DEFINE_RATELIMIT_STATE(_pr_dolby_rs, HZ, 1);\
		if (debug_dolby && __ratelimit(&_pr_dolby_rs))\
			pr_info("DOLBY: " fmt, ## args);\
	} while (0)

#define pr_dolby_error(fmt, args...)\
	pr_info_ratelimited("DOLBY ERROR: " fmt, ## args)

#define dump_enable \
	((debug_dolby_frame >= 0xffff) || \
	(debug_dolby_frame + 1 == frame_count))

#define single_step_enable \
	(((debug_dolby_frame >= 0xffff) || \
	((debug_dolby_frame + 1) == frame_count)) && \
	(debug_dolby & 0x80))

#define DV_CORE1_RECONFIG_CNT 2
#define DV_CORE2_RECONFIG_CNT 120

static bool dolby_vision_on;
static bool dolby_vision_core1_on;

static u32 dolby_vision_core1_on_cnt;
static u32 dolby_vision_core2_on_cnt;

static bool dolby_vision_wait_on;
module_param(dolby_vision_wait_on, bool, 0664);
MODULE_PARM_DESC(dolby_vision_wait_on, "\n dolby_vision_wait_on\n");

static bool dolby_vision_on_in_uboot;
static bool dolby_vision_wait_init;

static unsigned int frame_count;
static struct hdr10_parameter hdr10_param;
static struct master_display_info_s hdr10_data;

static char *md_buf[2];
static char *comp_buf[2];
static char *drop_md_buf[2];
static char *drop_comp_buf[2];

static int current_id = 1;

static int backup_comp_size;
static int backup_md_size;
static u32 md_buf_size[2];
static struct dovi_setting_s dovi_setting;
static struct dovi_setting_s new_dovi_setting;

/* Default-off ST-DV YCC experiment. The algorithm's native settings and LUT
 * caches stay native; only one VSYNC submission uses the private bundle.
 * The callback never programs hardware. A request sequence prevents a flag
 * cleared by the VSYNC thread from losing a concurrent sysfs request.
 */
static DEFINE_SPINLOCK(dv_std_ycc_lock);
static bool dv_std_ycc_enabled;
static bool dv_std_ycc_active;
static u32 dv_std_ycc_request;
static u32 dv_std_ycc_handled_request;
static u32 dv_std_ycc_epoch = 1;
static u64 dv_std_ycc_serial;
static int dv_std_ycc_error;
static const char *dv_std_ycc_reason = "disabled";

struct dv_std_ycc_source_cache {
	bool present;
	bool valid;
	u32 epoch;
	u64 serial;
	const struct vframe_s *vf;
	u32 index;
	u64 pts;
	u32 len;
	u8 metadata[DV_STD_YCC_META_MAX];
};

static struct dv_std_ycc_source_cache dv_std_ycc_pending_source;
static struct dv_std_ycc_source_cache dv_std_ycc_committed_source;
/* Used only by the existing serialized control/apply path, never by sysfs. */
static struct dv_std_ycc_source_cache dv_std_ycc_source_work;
static struct dv_std_ycc_setting dv_std_ycc_work;
static struct md_reg_ipcore3 dv_std_ycc_private_md;
static u8 dv_std_ycc_native_payload[DV_STD_YCC_META_MAX];
static u8 dv_std_ycc_last_colour[48];
static bool dv_std_ycc_last_colour_valid;
static u32 dv_std_ycc_last_core3_mode;
static bool dv_std_ycc_last_bypass_csc1;
static u32 dv_std_ycc_cvm_lut[DV_STD_YCC_LUT_WORDS];
static bool dv_std_ycc_cvm_active;
static u16 dv_std_ycc_last_y_offset;
static bool dv_std_ycc_cvm_built;
static u16 dv_std_ycc_cvm_built_y_offset;
static u64 dv_std_ycc_cvm_uploads;

/* Standard-DV direct output IPT shares the frame-matched source cache above,
 * but has a separate request/state. Native algorithm results and metadata stay
 * untouched; Core1/Core2 CVMs are bypassed.
 * When both YCC and IPT are enabled, YCC takes precedence for YCbCr sources,
 * while IPT-encoded sources (signal_color_space == 2) fall back to direct IPT. */
static bool dv_std_ipt_enabled;
static bool dv_std_ipt_active;
static bool dv_std_ipt_bypass_csc1;
static u32 dv_std_ipt_request;
static u32 dv_std_ipt_handled_request;
static int dv_std_ipt_error;
static const char *dv_std_ipt_reason = "disabled";
static struct dv_std_ipt_setting dv_std_ipt_work;
static u8 dv_std_ipt_output_metadata[DV_STD_YCC_META_MAX];
static bool dv_direct_hw_lut_valid;
static bool dv_direct_hw_cvm_active;
static struct dm_lut_ipcore dv_direct_hw_lut;

enum dv_std_direct_route {
	DV_STD_ROUTE_NONE = 0,
	DV_STD_ROUTE_YCC = 1,
	DV_STD_ROUTE_IPT = 2,
};

struct dv_std_direct_hw_verify {
	bool pending;
	u8 wait_vsyncs;
	u8 route;
	u32 request;
	bool bypass_csc1;
	u32 exp_c1_ctrl;
	u32 exp_c2_ctrl_bit0;
};

static struct dv_std_direct_hw_verify dv_std_hw_verify;
static bool dv_std_ycc_hw_failed;
static bool dv_std_ipt_hw_failed;

static int dv_std_ipt_enable_set(const char *val, const struct kernel_param *kp)
{
	unsigned long flags;
	bool enabled;
	int ret = kstrtobool(val, &enabled);

	if (ret)
		return ret;
	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	if (dv_std_ipt_enabled != enabled) {
		dv_std_ipt_enabled = enabled;
		dv_std_ipt_hw_failed = false;
		dv_std_ipt_request++;
	}
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
	dolby_vision_set_toggle_flag(1);
	return 0;
}

static int dv_std_ipt_enable_get(char *buf, const struct kernel_param *kp)
{
	return scnprintf(buf, PAGE_SIZE, "%c\n",
		READ_ONCE(dv_std_ipt_enabled) ? 'Y' : 'N');
}

static int dv_std_ipt_status_get(char *buf, const struct kernel_param *kp)
{
	unsigned long flags;
	int len;

	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	len = scnprintf(buf, PAGE_SIZE,
		"experimental=1 gui_qualified=0 route=direct_ipt enabled=%u active=%u bypass_csc1=%u reason=%s error=%d request=%u handled=%u epoch=%u source=%llu cvm=0 metadata_unchanged=1 verify_pending=%u\n",
		dv_std_ipt_enabled, dv_std_ipt_active, dv_std_ipt_bypass_csc1,
		dv_std_ipt_reason, dv_std_ipt_error, dv_std_ipt_request,
		dv_std_ipt_handled_request, dv_std_ycc_epoch,
		(unsigned long long)dv_std_ycc_committed_source.serial,
		dv_std_hw_verify.pending);
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
	return len;
}

static const struct kernel_param_ops dv_std_ipt_enable_ops = {
	.set = dv_std_ipt_enable_set,
	.get = dv_std_ipt_enable_get,
};
static const struct kernel_param_ops dv_std_ipt_status_ops = {
	.get = dv_std_ipt_status_get,
};
module_param_cb(dv_std_ipt, &dv_std_ipt_enable_ops, NULL, 0600);
module_param_cb(dv_std_ipt_status, &dv_std_ipt_status_ops, NULL, 0400);
MODULE_PARM_DESC(dv_std_ipt,
	"Experimental SC2/G12 standard-DV direct target IPT, default off");
MODULE_PARM_DESC(dv_std_ipt_status,
	"Direct target IPT submission state and native fallback reason");

static int dv_std_ycc_enable_set(const char *val, const struct kernel_param *kp)
{
	unsigned long flags;
	bool enabled;
	int ret = kstrtobool(val, &enabled);

	if (ret)
		return ret;
	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	if (dv_std_ycc_enabled != enabled) {
		dv_std_ycc_enabled = enabled;
		dv_std_ycc_hw_failed = false;
		dv_std_ycc_request++;
		if (dv_std_ipt_enabled || dv_std_ipt_active) {
			dv_std_ipt_hw_failed = false;
			dv_std_ipt_request++;
		}
	}
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
	dolby_vision_set_toggle_flag(1);
	return 0;
}

static int dv_std_ycc_enable_get(char *buf, const struct kernel_param *kp)
{
	return scnprintf(buf, PAGE_SIZE, "%c\n",
		READ_ONCE(dv_std_ycc_enabled) ? 'Y' : 'N');
}

static int dv_std_ycc_status_get(char *buf, const struct kernel_param *kp)
{
	unsigned long flags;
	int len;

	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	len = scnprintf(buf, PAGE_SIZE,
		"experimental=1 video_only=0 gui_qualified=1 route=unit_mode1 enabled=%u active=%u reason=%s error=%d request=%u handled=%u epoch=%u source=%llu cvm=%u y_offset=%u cvm_uploads=%llu "
		"verify_pending=%u ipt_enabled=%u ipt_active=%u ipt_reason=%s ipt_request=%u ipt_handled=%u\n",
		dv_std_ycc_enabled, dv_std_ycc_active, dv_std_ycc_reason,
		dv_std_ycc_error, dv_std_ycc_request,
		dv_std_ycc_handled_request, dv_std_ycc_epoch,
		(unsigned long long)dv_std_ycc_committed_source.serial,
		dv_std_ycc_cvm_active, dv_std_ycc_last_y_offset,
		(unsigned long long)READ_ONCE(dv_std_ycc_cvm_uploads),
		dv_std_hw_verify.pending, dv_std_ipt_enabled, dv_std_ipt_active,
		dv_std_ipt_reason, dv_std_ipt_request, dv_std_ipt_handled_request);
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
	return len;
}

static const struct kernel_param_ops dv_std_ycc_enable_ops = {
	.set = dv_std_ycc_enable_set,
	.get = dv_std_ycc_enable_get,
};
static const struct kernel_param_ops dv_std_ycc_status_ops = {
	.get = dv_std_ycc_status_get,
};
module_param_cb(dv_std_ycc, &dv_std_ycc_enable_ops, NULL, 0600);
module_param_cb(dv_std_ycc_status, &dv_std_ycc_status_ops, NULL, 0400);
MODULE_PARM_DESC(dv_std_ycc,
	"Experimental SC2/G12 unit-bypass/mode1 YCC DV, default off");
MODULE_PARM_DESC(dv_std_ycc_status, "YCC experiment state and native fallback reason");

static u32 dv_std_ycc_source_epoch(void)
{
	return READ_ONCE(dv_std_ycc_epoch);
}

static void dv_std_ycc_invalidate_source(void)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	dv_std_ycc_epoch++;
	dv_std_ycc_hw_failed = false;
	dv_std_ipt_hw_failed = false;
	dv_std_ycc_pending_source.present = false;
	dv_std_ycc_pending_source.valid = false;
	dv_std_ycc_committed_source.valid = false;
	dv_std_hw_verify.pending = false;
	if (dv_std_ycc_active || dv_std_ycc_enabled)
		dv_std_ycc_request++;
	if (dv_std_ipt_active || dv_std_ipt_enabled)
		dv_std_ipt_request++;
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
	/* Keep active latched until native settings are submitted or cores stop. */
}

static void dv_std_ycc_hardware_off(void)
{
	unsigned long flags;

	dv_std_ycc_invalidate_source();
	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	dv_std_ycc_active = false;
	dv_std_ycc_cvm_active = false;
	dv_std_ycc_last_y_offset = 0;
	dv_std_ycc_last_colour_valid = false;
	dv_std_ycc_reason = dv_std_ycc_enabled ? "idle" : "disabled";
	dv_std_ycc_error = 0;
	dv_std_ycc_handled_request = dv_std_ycc_request;
	dv_std_ipt_active = false;
	dv_std_ipt_bypass_csc1 = false;
	dv_std_hw_verify.pending = false;
	dv_direct_hw_lut_valid = false;
	dv_direct_hw_cvm_active = false;
	dv_std_ipt_reason = dv_std_ipt_enabled ? "idle" : "disabled";
	dv_std_ipt_error = 0;
	dv_std_ipt_handled_request = dv_std_ipt_request;
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
}

/* Called only after successful native control_path and source_meta_copy.
 * Do not read a rotating md_buf slot later from the hardware submission path.
 */
static void dv_std_ycc_latch_source(struct vframe_s *vf, u32 epoch,
				   const u8 *metadata, u32 len,
				   bool source_dovi)
{
	struct dv_std_ycc_source_cache *s = &dv_std_ycc_pending_source;
	unsigned long flags;

	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	s->present = true;
	s->valid = false;
	s->epoch = epoch;
	s->serial = ++dv_std_ycc_serial;
	if (source_dovi && epoch == dv_std_ycc_epoch) {
		if (vf && metadata && len >= 71 && len <= sizeof(s->metadata)) {
			s->vf = vf;
			s->index = vf->index;
			s->pts = vf->pts_us64;
			s->len = len;
			memcpy(s->metadata, metadata, len);
			s->valid = true;
		} else if (!vf && dv_std_ycc_committed_source.valid &&
			   dv_std_ycc_committed_source.epoch == epoch) {
			/* A retained-picture/OSD update may have no fresh source VF. */
			u64 serial = s->serial;

			*s = dv_std_ycc_committed_source;
			s->present = true;
			s->serial = serial;
		}
	}
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
}

static void dv_std_ycc_commit_source(void)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	if (dv_std_ycc_pending_source.present) {
		dv_std_ycc_committed_source = dv_std_ycc_pending_source;
		if (dv_std_ycc_committed_source.epoch != dv_std_ycc_epoch)
			dv_std_ycc_committed_source.valid = false;
		dv_std_ycc_pending_source.present = false;
	}
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
}

static bool tv_dovi_setting_update_flag;
static bool dovi_setting_video_flag;
static struct platform_device *dovi_pdev;

#define CP_FLAG_CHANGE_TC       0x000010
#define CP_FLAG_CHANGE_TC2      0x000020
#define CP_FLAG_CONST_TC2       0x200000
#define CP_FLAG_CHANGE_ALL      0xffffffff
/* update all core */
static u32 stb_core_setting_update_flag = CP_FLAG_CHANGE_ALL;
static bool stb_core2_const_flag;
static u32 stb_core_previous_update_flags;

/* 256+(256*4+256*2)*4/8 64bit */
#define STB_DMA_TBL_SIZE (256+(256*4+256*2)*4/8)
static u64 stb_core1_lut[STB_DMA_TBL_SIZE];

static bool mel_mode;
static bool osd_update;
static bool enable_fel;
static bool bypass_all_vpp_pq;

/* 0:not debug mode, 1:force bypass vpp pq, 2:force enable vpp, 3:force do nothing */
static u32 debug_bypass_vpp_pq;

static bool module_installed;

static const char dv_mode_str[6][12] = {
	"IPT",
	"IPT_TUNNEL",
	"HDR10",
	"SDR10",
	"SDR8",
	"BYPASS"
};

#define MAX_PARAM   8

static inline bool is_dv_ll(void)
{
	return (dolby_vision_flags & FLAG_FORCE_DOVI_LL) || (dolby_vision_ll_policy >= DOLBY_VISION_LL_YUV422);
}

static inline bool is_meson_gxm(void)
{
	return (dv_meson_dev.cpu_id == _CPU_MAJOR_ID_GXM);
}

static inline bool is_meson_g12(void)
{
	return (dv_meson_dev.cpu_id == _CPU_MAJOR_ID_G12);
}

static inline bool is_meson_sc2(void)
{
	return (dv_meson_dev.cpu_id == _CPU_MAJOR_ID_SC2);
}

static inline bool is_meson_box(void)
{
	return (is_meson_g12() || is_meson_gxm() || is_meson_sc2());
}

static inline bool is_meson_txlx(void)
{
	return (dv_meson_dev.cpu_id == _CPU_MAJOR_ID_TXLX);
}

static inline bool is_meson_txlx_stbmode(void)
{
	return is_meson_txlx();
}

static inline bool is_meson_tm2(void)
{
	return ((dv_meson_dev.cpu_id == _CPU_MAJOR_ID_TM2) || (dv_meson_dev.cpu_id == _CPU_MAJOR_ID_TM2_REVB));
}

static inline bool is_meson_tm2_stbmode(void)
{
	return is_meson_tm2();
}

static inline bool is_meson_box2(void)
{
	return (is_meson_g12() || is_meson_tm2_stbmode() || is_meson_sc2());
}

static inline int is_graphics_output_off(void)
{
	if (is_meson_box2())
		return !(READ_VPP_REG(OSD1_BLEND_SRC_CTRL) & (0xf << 8)) &&
			   !(READ_VPP_REG(OSD2_BLEND_SRC_CTRL) & (0xf << 8));
	else
		return (!(READ_VPP_REG(VPP_MISC) & (1 << 12)));
}

static bool dv_is_ipt_mode(unsigned int mode)
{
	return mode == DOLBY_VISION_OUTPUT_MODE_IPT ||
	       mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL;
}

static bool dv_is_sdr_core_mode(unsigned int mode)
{
	return mode == DOLBY_VISION_OUTPUT_MODE_SDR10 ||
	       mode == DOLBY_VISION_OUTPUT_MODE_SDR8;
}

static bool dv_exit_dovi_transport(const struct vinfo_s *vinfo)
{
	struct vout_device_s *vdev = vinfo ? vinfo->vout_device : NULL;

	if (!vdev)
		return false;
	if (vdev->fresh_tx_vsif_pkt)
		vdev->fresh_tx_vsif_pkt(EOTF_T_NULL, 0, NULL, true);
	return !vdev->dv_transport_cleared || vdev->dv_transport_cleared();
}

static int sink_support_dolby_vision_uhd(const struct vinfo_s *vinfo,
					 bool uhd_high_fps);
static int sink_support_dolby_vision(const struct vinfo_s *vinfo,
				     struct vframe_s *vf);
static int sink_support_hdr10_plus(const struct vinfo_s *vinfo);

#define DV_HDR_DOVI_AUX_MAX 2048U
/* A few omitted SEIs are common. Never carry data across a random access point. */
#define DV_HDR_SPARSE_HOLD_FRAMES 8U

struct dv_hdr_payload {
	u16 size;
	u8 age;
	bool valid;
	u8 data[DV_DYN_HDR_T35_MAX_BYTES];
};

struct dv_hdr_frame_snapshot {
	u32 cookie, epoch, signal_type;
	u32 hdr10_l1_session;
	u64 frame_id, hdr10_l1_frame_id;
	u8 transfer, raw_mask;
	bool ten_bit, mvc, uhd_high_fps;
	u16 dovi_aux_size;
	u8 dovi_aux[DV_HDR_DOVI_AUX_MAX];
	struct dv_hdr_payload hdr10plus, cuva;
	struct vframe_master_display_colour_s mdc;
};

struct dv_hdr_policy {
	struct amdv_hdr_policy_config config;
	u32 generation;
	u32 min_epoch;
};

struct dv_hdr_route {
	u32 cookie, epoch, generation, wire_token, output_generation;
	u64 frame_id;
	u8 present, transfer, family, action, mode, available, fallback, peak;
	u8 override, priority1, priority2, vp_auto;
	bool native, prepare_wire, hdr10plus_wire, ten_bit;
};

enum dv_hdr_wire_failure {
	DV_HDR_WIRE_OK,
	DV_HDR_WIRE_CONTROL,
	DV_HDR_WIRE_CORE,
	DV_HDR_WIRE_PACKET,
	DV_HDR_WIRE_TRANSPORT,
};

#define DV_HDR_WIRE_RETRIES 8U

struct dv_hdr_wire_attempt {
	u32 token;
	unsigned int failures;
	struct dv_hdr_route control_failed;
};

static DEFINE_SPINLOCK(dv_hdr_lock);
/* The upcoming decoder's policy cannot retarget the previous decoder's frame. */
static struct dv_hdr_policy dv_hdr_staged, dv_hdr_displayed;
static struct dv_hdr_frame_snapshot dv_cur_frame_dyn_snap;
static struct dv_hdr_route dv_hdr_pending_route, dv_hdr_applied_route;
/* Serialized with the Core 3 settings in cur_cp_frame by dv_output_lock. */
static struct dv_hdr_route dv_hdr_packet_route;
static u32 dv_hdr_policy_generation, dv_hdr_state_generation;
static u32 dv_hdr_invalid_cookie, dv_hdr_min_frame_epoch;
static u32 dv_hdr_known_cookie;
static u8 dv_hdr_known_transfer, dv_hdr_known_mask;
static struct amdv_hdr_wire_request dv_hdr_wire_pending, dv_hdr_wire_active;
static struct amdv_hdr_wire_request dv_hdr_wire_previous;
static struct dv_hdr_wire_attempt dv_hdr_wire_attempt;
static u32 dv_hdr_wire_token;
static unsigned long dv_hdr_wire_deadline;
static u32 dv_hdr_wire_denied_cookie, dv_hdr_wire_denied_epoch, dv_hdr_wire_denied_generation;
static u8 dv_hdr_wire_denied_modes, dv_hdr_wire_denied_vp_modes;
static u8 dv_hdr_wire_denied_hlg_modes;
static bool dv_hdr_wire_denied_hdr10plus;

static u8 dv_hdr_frame_transfer(const struct vframe_s *vf)
{
	u8 transfer = vf->src_transfer_characteristic ?:
		(vf->signal_type >> 8) & 0xff;

	return transfer == 0x30 ? 16 : transfer;
}

static u8 dv_hdr_frame_mask(const struct vframe_s *vf)
{
	u8 mask = vf->dyn_hdr_present_mask;

	if (!vf->discard_dv_data && vf->src_fmt.fmt == VFRAME_SIGNAL_FMT_DOVI)
		mask |= AMDV_DYN_MASK_DOVI;
	if (vf->hdr10p_data_buf || ((vf->signal_type >> 8) & 0xff) == 0x30)
		mask |= AMDV_DYN_MASK_HDR10PLUS;
	if (vf->cuva_data_buf || (vf->signal_type & BIT(31)))
		mask |= AMDV_DYN_MASK_VIVID;
	return vf->discard_dv_data ? mask & ~AMDV_DYN_MASK_DOVI : mask;
}

static bool dv_hdr_same_frame(const struct dv_hdr_frame_snapshot *snap,
			      const struct vframe_s *vf)
{
	return snap->cookie == vf->hdr_session_cookie &&
	       snap->epoch == vf->hdr_session_epoch &&
	       snap->frame_id == vf->hdr_frame_id;
}

static const struct dv_hdr_policy *dv_hdr_policy_for_session(u32 cookie, u32 epoch)
{
	const struct dv_hdr_policy *p;

	if (!cookie)
		return NULL;
	p = dv_hdr_staged.config.session_cookie == cookie ?
		&dv_hdr_staged : &dv_hdr_displayed;
	if (p->config.session_cookie != cookie || epoch < p->min_epoch ||
	    (p->config.session_epoch && p->config.session_epoch != epoch))
		return NULL;
	return p;
}

static const struct dv_hdr_policy *dv_hdr_policy_for_frame(const struct vframe_s *vf)
{
	return vf ? dv_hdr_policy_for_session(vf->hdr_session_cookie, vf->hdr_session_epoch) : NULL;
}

static bool dv_hdr_picture_stale_locked(u32 cookie, u32 epoch)
{
	return cookie &&
		((cookie == dv_hdr_invalid_cookie &&
		  (!dv_hdr_min_frame_epoch || epoch < dv_hdr_min_frame_epoch)) ||
		 ((cookie == dv_hdr_staged.config.session_cookie ||
		   cookie == dv_hdr_displayed.config.session_cookie) &&
		  !dv_hdr_policy_for_session(cookie, epoch)));
}

static bool dv_hdr_frame_stale(const struct vframe_s *vf)
{
	unsigned long flags;
	bool stale;

	if (!vf || !vf->hdr_session_cookie)
		return false;
	spin_lock_irqsave(&dv_hdr_lock, flags);
	stale = dv_hdr_picture_stale_locked(vf->hdr_session_cookie, vf->hdr_session_epoch);
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return stale;
}

static u32 dv_hdr_l1_capture_mode(void)
{
	unsigned long flags;
	u32 mode = READ_ONCE(xbmc_dv_hdr10_l1_mode);

	spin_lock_irqsave(&dv_hdr_lock, flags);
	mode = max_t(u32, mode, dv_hdr_staged.config.hdr10_dynamic_l1);
	mode = max_t(u32, mode, dv_hdr_displayed.config.hdr10_dynamic_l1);
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return mode;
}

static u32 dv_hdr_l1_frame_mode(const struct vframe_s *vf)
{
	const struct dv_hdr_policy *p;
	unsigned long flags;
	u32 mode = READ_ONCE(xbmc_dv_hdr10_l1_mode);

	spin_lock_irqsave(&dv_hdr_lock, flags);
	p = dv_hdr_policy_for_frame(vf);
	if (p && (p->config.flags & AMDV_POLICY_F_UPDATE_L1_MODE))
		mode = p->config.hdr10_dynamic_l1;
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return mode;
}

bool amdv_hdr_has_policy(const struct vframe_s *vf)
{
	unsigned long flags;
	bool enabled;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	enabled = dv_hdr_policy_for_frame(vf) != NULL;
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return enabled;
}
EXPORT_SYMBOL(amdv_hdr_has_policy);

static void dv_hdr_latch_payload(struct dv_hdr_payload *payload,
				 const char *data, u32 size, bool cuva)
{
	if (data && size) {
		union {
			struct dv_hdr10plus_metadata hdr10plus;
			struct dv_cuva_metadata vivid;
		} parsed;

		payload->age = 0;
		payload->size = size <= sizeof(payload->data) ? size : 0;
		if (payload->size)
			memcpy(payload->data, data, size);
		payload->valid = cuva ?
			dv_cuva_parse_t35(payload->data, payload->size, &parsed.vivid) :
			dv_hdr10plus_parse_t35(payload->data, payload->size, &parsed.hdr10plus);
	} else if (++payload->age > DV_HDR_SPARSE_HOLD_FRAMES) {
		payload->size = 0;
		payload->valid = false;
		payload->age = DV_HDR_SPARSE_HOLD_FRAMES;
	}
}

void amdv_hdr_latch_frame(const struct vframe_s *vf)
{
	struct dv_hdr_frame_snapshot *snap = &dv_cur_frame_dyn_snap;
	const struct dv_hdr_policy *policy;
	struct av1_aux_record record;
	const u8 *aux;
	u32 remaining;
	unsigned long flags;
	u8 transfer;

	if (!vf || !vf->hdr_session_cookie || !vf->hdr_frame_id)
		return;
	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (vf->hdr_session_cookie == dv_hdr_invalid_cookie &&
	    (!dv_hdr_min_frame_epoch || vf->hdr_session_epoch < dv_hdr_min_frame_epoch))
		goto out;
	policy = dv_hdr_policy_for_frame(vf);
	if (policy)
		dv_hdr_displayed = *policy;
	if (dv_hdr_same_frame(snap, vf))
		goto out;

	transfer = dv_hdr_frame_transfer(vf);
	if (dv_hdr_known_cookie != vf->hdr_session_cookie ||
	    dv_hdr_known_transfer != transfer) {
		dv_hdr_known_cookie = vf->hdr_session_cookie;
		dv_hdr_known_transfer = transfer;
		dv_hdr_known_mask = 0;
	}
	if (snap->cookie != vf->hdr_session_cookie ||
	    snap->epoch != vf->hdr_session_epoch || snap->transfer != transfer ||
	    (vf->flag & VFRAME_FLAG_SYNCFRAME)) {
		snap->hdr10plus.size = 0;
		snap->cuva.size = 0;
		snap->hdr10plus.age = 0;
		snap->cuva.age = 0;
		snap->hdr10plus.valid = false;
		snap->cuva.valid = false;
	}

	snap->cookie = vf->hdr_session_cookie;
	snap->epoch = vf->hdr_session_epoch;
	snap->frame_id = vf->hdr_frame_id;
	snap->hdr10_l1_session = vf->hdr10_l1_session;
	snap->hdr10_l1_frame_id = vf->hdr10_l1_frame_id;
	snap->signal_type = vf->signal_type;
	snap->transfer = transfer;
	snap->raw_mask = dv_hdr_frame_mask(vf);
	snap->ten_bit = (vf->bitdepth & BITDEPTH_YMASK) == BITDEPTH_Y10;
	snap->mvc = vf->type & VIDTYPE_MVC;
	snap->uhd_high_fps = vf->width >= 3840 && vf->height == 2160 && vf->duration < 3200;
	snap->mdc = vf->prop.master_display_colour;
	snap->dovi_aux_size = 0;
	dv_hdr_latch_payload(&snap->hdr10plus, vf->hdr10p_data_buf, vf->hdr10p_data_size, false);
	dv_hdr_latch_payload(&snap->cuva, vf->cuva_data_buf, vf->cuva_data_size, true);
	/* Format discovery lasts for the stream. RPU statistics and TX packets
	 * still require a valid payload in the current epoch. */
	if (snap->hdr10plus.valid)
		dv_hdr_known_mask |= AMDV_DYN_MASK_HDR10PLUS;
	if (snap->cuva.valid)
		dv_hdr_known_mask |= AMDV_DYN_MASK_VIVID;

	/* Retain only the Dolby aux record. No decoder pointers survive a put. */
	if (snap->raw_mask & AMDV_DYN_MASK_DOVI) {
		aux = vf->src_fmt.sei_ptr;
		remaining = vf->src_fmt.sei_size;
		while (aux && av1_aux_next(&aux, &remaining, &record)) {
			u32 size = record.size + 8;

			if (record.type != 0x01000000 && !av1_aux_dovi_rpu_size(&record))
				continue;
			if (size <= sizeof(snap->dovi_aux)) {
				memcpy(snap->dovi_aux, record.data, size);
				snap->dovi_aux_size = size;
			}
			break;
		}
	}
out:
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
}
EXPORT_SYMBOL(amdv_hdr_latch_frame);

static bool dv_hdr_timing_valid(const struct vinfo_s *vinfo)
{
	return vinfo && (vinfo->mode & VMODE_MASK) == VMODE_HDMI &&
		vinfo->width && vinfo->height &&
		vinfo->sync_duration_num && vinfo->sync_duration_den;
}

static u8 dv_hdr_sink_caps_uhd(const struct vinfo_s *vinfo, bool uhd_high_fps)
{
	struct vout_device_s *vdev = vinfo ? vinfo->vout_device : NULL;
	u8 caps = 0;
	u32 hdr;

	if (!vinfo || !vdev)
		return 0;
	hdr = sink_hdr_support(vinfo);
	if (hdr & HDR_SUPPORT)
		caps |= AMDV_RX_CAP_HDR_PQ;
	if (hdr & HLG_SUPPORT)
		caps |= AMDV_RX_CAP_HLG;
	if (vdev->fresh_tx_hdr10plus_pkt && sink_support_hdr10_plus(vinfo))
		caps |= AMDV_RX_CAP_HDR10PLUS;
	if ((hdr & CUVA_SUPPORT) && vdev->fresh_tx_cuva_hdr_vs_emds &&
	    vinfo->hdr_info.cuva_info.rx_mode_sup && vdev->cuva_native_available &&
	    vdev->cuva_native_available())
		caps |= AMDV_RX_CAP_VIVID;
	if (vdev->dv_info && sink_support_dolby_vision_uhd(vinfo, uhd_high_fps)) {
		const struct dv_info *dv = vdev->dv_info;

		if (dv->ver < 2 || dv->Interface >= 2)
			caps |= AMDV_RX_CAP_DV_STD;
		if (dv->ver >= 2 || dv->low_latency)
			caps |= AMDV_RX_CAP_DV_LL;
	}
	return caps;
}

static u8 dv_hdr_actions(u8 caps, bool base_original, bool dolby_original,
			 bool have_vs10)
{
	u8 actions = base_original || (dolby_original && have_vs10) ?
		AMDV_ACTION_MASK_ORIGINAL : 0;

	if (have_vs10) {
		actions |= AMDV_ACTION_MASK_SDR;
		if (caps & AMDV_RX_CAP_HDR_PQ)
			actions |= AMDV_ACTION_MASK_HDR10;
		if (caps & (AMDV_RX_CAP_DV_STD | AMDV_RX_CAP_DV_LL))
			actions |= AMDV_ACTION_MASK_DV;
	}
	return actions;
}

static u8 dv_hdr_target_action(u8 target)
{
	switch (target) {
	case AMDV_TARGET_IPT:
	case AMDV_TARGET_DV:
		return AMDV_VS10_OVERRIDE_DV;
	case AMDV_TARGET_HDR10:
		return AMDV_VS10_OVERRIDE_HDR10;
	case AMDV_TARGET_SDR10:
	case AMDV_TARGET_SDR8:
		return AMDV_VS10_OVERRIDE_SDR;
	default:
		return AMDV_VS10_OVERRIDE_ORIGINAL;
	}
}

static bool dv_hdr_can_action(u8 actions, u8 action)
{
	return actions & BIT(action - AMDV_VS10_OVERRIDE_ORIGINAL);
}

static bool dv_can_use_new_blob(const struct vinfo_s *vinfo, unsigned int vp_mode)
{
	const struct dolby_vision_func_s *funcs = READ_ONCE(p_funcs_new);
	u32 route_hz = vinfo && vinfo->sync_duration_den ?
		vinfo->sync_duration_num / vinfo->sync_duration_den : 0;

	return funcs && funcs->control_path && vp_mode == 0 &&
		route_hz <= READ_ONCE(dv_new_blob_max_hz);
}

static u8 dv_hdr_present_formats(u8 mask, const struct amdv_hdr_policy_config *policy)
{
	return mask | (policy->source_formats & (AMDV_DYN_MASK_HDR10PLUS | AMDV_DYN_MASK_VIVID));
}

struct dv_hdr_sink_env {
	u8 caps_normal;
	u8 caps_uhd_high_fps;
	bool timing_valid;
	bool dv_ll;
	bool have_vs10;
	bool new_blob_wire;
	bool new_blob_vp;
};

static void dv_hdr_read_sink_env(const struct vinfo_s *vinfo, struct dv_hdr_sink_env *env)
{
	env->caps_normal = dv_hdr_sink_caps_uhd(vinfo, false);
	env->caps_uhd_high_fps = dv_hdr_sink_caps_uhd(vinfo, true);
	env->timing_valid = dv_hdr_timing_valid(vinfo);
	env->dv_ll = is_dv_ll();
	env->have_vs10 = module_installed && p_funcs_stb &&
		(!efuse_mode || dolby_vision_efuse_bypass);
	env->new_blob_wire = dv_can_use_new_blob(vinfo, 0);
	env->new_blob_vp = dv_can_use_new_blob(vinfo, READ_ONCE(xbmc_dv_vp));
}

struct dv_hdr_resolve_args {
	const struct amdv_hdr_policy_config *policy;
	u32 generation, cookie, epoch;
	u64 frame_id;
	u8 transfer, present_raw, fresh;
	u8 denied_modes, denied_vp_modes, denied_hlg_modes;
	bool deny_hdr10plus, ten_bit, uhd_high_fps;
};

static void dv_hdr_resolve_from_env(const struct dv_hdr_resolve_args *in,
				    const struct dv_hdr_sink_env *env,
				    struct dv_hdr_route *r)
{
	const struct amdv_hdr_policy_config *p = in->policy;
	u8 caps, base_caps, present, base_target, base_actions;
	u8 order[3], target, family, action, actions, selected_target;
	u8 denied_actions = 0, base_denied_actions;
	bool have_vs10, base_vs10, base_original, dolby_original;
	unsigned int i;

	memset(r, 0, sizeof(*r));
	present = dv_hdr_present_formats(in->present_raw, p);
	r->generation = in->generation;
	r->prepare_wire = p->flags & AMDV_POLICY_F_PREPARE_WIRE;
	r->cookie = in->cookie;
	r->epoch = in->epoch;
	r->frame_id = in->frame_id;
	r->transfer = in->transfer;
	r->present = present;
	r->ten_bit = in->ten_bit;
	r->peak = p->hdr10plus_peak_source;
	r->override = p->action_override;
	r->priority1 = p->priority1;
	r->priority2 = p->priority2;
	caps = in->uhd_high_fps ? env->caps_uhd_high_fps : env->caps_normal;
	if (!r->prepare_wire)
		caps &= ~(env->dv_ll ? AMDV_RX_CAP_DV_STD : AMDV_RX_CAP_DV_LL);
	if (p->flags & AMDV_POLICY_F_UPDATE_RX_CAPS)
		caps &= p->rx_caps;
	if (in->deny_hdr10plus)
		caps &= ~AMDV_RX_CAP_HDR10PLUS;
	if (in->denied_modes & BIT(AMDV_TARGET_IPT))
		caps &= ~AMDV_RX_CAP_DV_LL;
	if (in->denied_modes & BIT(AMDV_TARGET_DV))
		caps &= ~AMDV_RX_CAP_DV_STD;
	if (in->denied_modes & BIT(AMDV_TARGET_HDR10))
		denied_actions |= AMDV_ACTION_MASK_HDR10;
	if (in->denied_modes & (BIT(AMDV_TARGET_SDR8) | BIT(AMDV_TARGET_SDR10)))
		denied_actions |= AMDV_ACTION_MASK_SDR;
	have_vs10 = env->have_vs10;
	base_vs10 = have_vs10 &&
		(r->transfer != 18 ||
		 (r->prepare_wire ? env->new_blob_wire : env->new_blob_vp));
	dolby_original = caps & (AMDV_RX_CAP_DV_STD | AMDV_RX_CAP_DV_LL);
	base_caps = caps;
	base_denied_actions = denied_actions;
	if (r->transfer == 16) {
		base_target = p->target_hdr10;
		base_original = caps & AMDV_RX_CAP_HDR_PQ;
	} else if (r->transfer == 18) {
		base_target = p->target_hlg;
		base_original = caps & AMDV_RX_CAP_HLG;
		if (in->denied_hlg_modes & BIT(AMDV_TARGET_IPT))
			base_caps &= ~AMDV_RX_CAP_DV_LL;
		if (in->denied_hlg_modes & BIT(AMDV_TARGET_DV))
			base_caps &= ~AMDV_RX_CAP_DV_STD;
		if (in->denied_hlg_modes & BIT(AMDV_TARGET_HDR10))
			base_denied_actions |= AMDV_ACTION_MASK_HDR10;
		if (in->denied_hlg_modes & (BIT(AMDV_TARGET_SDR8) | BIT(AMDV_TARGET_SDR10)))
			base_denied_actions |= AMDV_ACTION_MASK_SDR;
	} else {
		base_target = r->ten_bit ? p->target_sdr10 : p->target_sdr8;
		base_original = true;
	}
	base_actions = dv_hdr_actions(base_caps, base_original, false, base_vs10) &
		~base_denied_actions;
	order[0] = p->priority1;
	order[1] = p->priority2;
	order[2] = AMDV_DYN_FMT_DOVI + AMDV_DYN_FMT_HDR10PLUS +
		AMDV_DYN_FMT_VIVID - order[0] - order[1];
	selected_target = base_target;
	r->available = base_actions;

	for (i = 0; i < ARRAY_SIZE(order); i++) {
		bool vivid_rx;

		family = order[i];
		if (!(present & BIT(family - 1)))
			continue;
		actions = base_actions;
		switch (family) {
		case AMDV_DYN_FMT_DOVI:
			target = p->target_dv;
			actions = dv_hdr_actions(caps, false, dolby_original, have_vs10) & ~denied_actions;
			break;
		case AMDV_DYN_FMT_HDR10PLUS:
			if (r->transfer != 16)
				continue;
			target = p->target_hdr10plus;
			break;
		default:
			if (r->transfer != 16 && r->transfer != 18)
				continue;
			vivid_rx = (caps & AMDV_RX_CAP_VIVID) && base_original;
			target = r->transfer == 18 ? p->target_vivid_hlg : p->target_vivid_pq;
			if (target == AMDV_VIVID_TARGET_FOLLOW_BASE)
				target = vivid_rx ? AMDV_TARGET_ORIGINAL : base_target;
			break;
		}
		/* Keep the raw mask for diagnostics and select the base if no other format wins. */
		if (target == AMDV_DYN_TARGET_DISCARD_METADATA)
			continue;
		action = dv_hdr_target_action(target);
		if (!dv_hdr_can_action(actions, action)) {
			r->fallback = action == AMDV_VS10_OVERRIDE_ORIGINAL ?
				AMDV_FB_ORIGINAL_UNAVAILABLE : AMDV_FB_OUTPUT_UNAVAILABLE;
			continue;
		}
		r->family = family;
		r->available = actions;
		selected_target = target;
		break;
	}

	/* Profile 5 and other non-compatible Dolby base layers need DV decoding
	 * even when the sink cannot play native Dolby Vision. */
	if (!r->family && (present & AMDV_DYN_MASK_DOVI) &&
	    r->transfer != 16 && r->transfer != 18) {
		r->family = AMDV_DYN_FMT_DOVI;
		r->available = dv_hdr_actions(caps, false, dolby_original, have_vs10) & ~denied_actions;
		selected_target = p->target_dv;
	}
	r->action = dv_hdr_target_action(selected_target);
	if (r->override) {
		if (dv_hdr_can_action(r->available, r->override))
			r->action = r->override;
		else
			r->fallback = r->override == AMDV_VS10_OVERRIDE_ORIGINAL ?
				AMDV_FB_ORIGINAL_UNAVAILABLE : AMDV_FB_OUTPUT_UNAVAILABLE;
	}
	if (!dv_hdr_can_action(r->available, r->action)) {
		r->fallback = r->action == AMDV_VS10_OVERRIDE_ORIGINAL ?
			AMDV_FB_ORIGINAL_UNAVAILABLE : AMDV_FB_OUTPUT_UNAVAILABLE;
		if (dv_hdr_can_action(r->available, AMDV_VS10_OVERRIDE_HDR10))
			r->action = AMDV_VS10_OVERRIDE_HDR10;
		else if (dv_hdr_can_action(r->available, AMDV_VS10_OVERRIDE_SDR))
			r->action = AMDV_VS10_OVERRIDE_SDR;
		else
			r->action = AMDV_VS10_OVERRIDE_ORIGINAL; /* VPP baseline conversion */
	}

	if (r->family != AMDV_DYN_FMT_DOVI)
		caps = base_caps;
	switch (r->action) {
	case AMDV_VS10_OVERRIDE_DV:
		r->mode = (caps & AMDV_RX_CAP_DV_LL) &&
			(!(caps & AMDV_RX_CAP_DV_STD) || selected_target == AMDV_TARGET_IPT) ?
			AMDV_TARGET_IPT : AMDV_TARGET_DV;
		break;
	case AMDV_VS10_OVERRIDE_HDR10:
		r->mode = AMDV_TARGET_HDR10;
		break;
	case AMDV_VS10_OVERRIDE_SDR:
		r->mode = (r->prepare_wire && r->override == AMDV_VS10_OVERRIDE_SDR) ||
			selected_target == AMDV_TARGET_SDR10 ?
			AMDV_TARGET_SDR10 : AMDV_TARGET_SDR8;
		break;
	default:
		r->mode = r->family == AMDV_DYN_FMT_DOVI && dolby_original ?
			((caps & AMDV_RX_CAP_DV_LL) && !(caps & AMDV_RX_CAP_DV_STD) ?
			 AMDV_TARGET_IPT : AMDV_TARGET_DV) : AMDV_TARGET_ORIGINAL;
		if (r->family == AMDV_DYN_FMT_HDR10PLUS) {
			r->hdr10plus_wire = caps & AMDV_RX_CAP_HDR10PLUS;
			r->native = r->hdr10plus_wire && (in->fresh & AMDV_DYN_MASK_HDR10PLUS);
		}
		else if (r->family == AMDV_DYN_FMT_VIVID)
			r->native = caps & AMDV_RX_CAP_VIVID && (in->fresh & AMDV_DYN_MASK_VIVID);
		if (r->family == AMDV_DYN_FMT_HDR10PLUS || r->family == AMDV_DYN_FMT_VIVID) {
			if (!r->native)
				r->fallback = r->transfer == 18 ? AMDV_FB_STATIC_HLG_NO_RX :
					AMDV_FB_STATIC_HDR10_NO_RX;
		}
		break;
	}
	if (r->prepare_wire && r->family == AMDV_DYN_FMT_DOVI) {
		if (r->mode == AMDV_TARGET_IPT && (p->vp_auto & AMDV_VP_AUTO_LLDV))
			r->vp_auto = 3;
		/* An explicit HDR10 action uses the HDR10 engine mode. */
		else if (r->mode == AMDV_TARGET_HDR10 &&
			 r->override != AMDV_VS10_OVERRIDE_HDR10 &&
			 (p->vp_auto & (AMDV_VP_AUTO_HDR10_VP1 | AMDV_VP_AUTO_HDR10_VP2)))
			r->vp_auto = (p->vp_auto & AMDV_VP_AUTO_HDR10_VP2) ? 2 : 1;
		if (r->vp_auto && (in->denied_vp_modes & BIT(r->vp_auto))) {
			r->vp_auto = 0;
			r->fallback = AMDV_FB_VP_AUTO_UNAVAILABLE;
		}
	}
	if (in->denied_modes & BIT(AMDV_TARGET_ORIGINAL) && r->mode == AMDV_TARGET_ORIGINAL)
		r->prepare_wire = false;
}

static void dv_hdr_resolve_snapshot_locked(const struct dv_hdr_frame_snapshot *snap,
					   const struct dv_hdr_policy *policy,
					   const struct dv_hdr_sink_env *env,
					   struct dv_hdr_route *r)
{
	struct dv_hdr_resolve_args args = {
		.policy = &policy->config,
		.generation = policy->generation,
		.cookie = snap->cookie,
		.epoch = snap->epoch,
		.frame_id = snap->frame_id,
		.transfer = snap->transfer,
		.present_raw = snap->raw_mask,
		.fresh = snap->raw_mask,
		.ten_bit = snap->ten_bit,
		.uhd_high_fps = snap->uhd_high_fps,
	};

	if (dv_hdr_wire_denied_cookie == snap->cookie &&
	    dv_hdr_wire_denied_epoch == snap->epoch &&
	    dv_hdr_wire_denied_generation == policy->generation) {
		args.denied_modes = dv_hdr_wire_denied_modes;
		args.denied_vp_modes = dv_hdr_wire_denied_vp_modes;
		args.denied_hlg_modes = dv_hdr_wire_denied_hlg_modes;
		args.deny_hdr10plus = dv_hdr_wire_denied_hdr10plus;
	}
	if (dv_hdr_known_cookie == snap->cookie &&
	    dv_hdr_known_transfer == snap->transfer)
		args.present_raw |= dv_hdr_known_mask;
	if (snap->hdr10plus.valid)
		args.present_raw |= AMDV_DYN_MASK_HDR10PLUS;
	if (snap->cuva.valid)
		args.present_raw |= AMDV_DYN_MASK_VIVID;
	if (!snap->hdr10plus.valid || snap->hdr10plus.age)
		args.fresh &= ~AMDV_DYN_MASK_HDR10PLUS;
	if (!snap->cuva.valid || snap->cuva.age)
		args.fresh &= ~AMDV_DYN_MASK_VIVID;
	dv_hdr_resolve_from_env(&args, env, r);
}

static bool dv_hdr_resolve(struct vframe_s *vf, struct dv_hdr_route *r)
{
	const struct dv_hdr_policy *policy;
	struct amdv_hdr_policy_config p;
	struct dv_hdr_frame_snapshot *snap = &dv_cur_frame_dyn_snap;
	struct dv_hdr_sink_env env;
	struct dv_hdr_resolve_args args = {};
	unsigned long flags;
	u8 raw;

	if (!vf || !vf->hdr_session_cookie || (vf->type & VIDTYPE_MVC))
		return false;
	dv_hdr_read_sink_env(get_current_vinfo(), &env);
	spin_lock_irqsave(&dv_hdr_lock, flags);
	policy = dv_hdr_policy_for_frame(vf);
	if (!policy) {
		spin_unlock_irqrestore(&dv_hdr_lock, flags);
		return false;
	}
	p = policy->config;
	args.policy = &p;
	args.generation = policy->generation;
	args.cookie = vf->hdr_session_cookie;
	args.epoch = vf->hdr_session_epoch;
	args.frame_id = vf->hdr_frame_id;
	args.ten_bit = (vf->bitdepth & BITDEPTH_YMASK) == BITDEPTH_Y10;
	args.uhd_high_fps = vf->width >= 3840 && vf->height == 2160 && vf->duration < 3200;
	if (dv_hdr_wire_denied_cookie == vf->hdr_session_cookie &&
	    dv_hdr_wire_denied_epoch == vf->hdr_session_epoch &&
	    dv_hdr_wire_denied_generation == args.generation) {
		args.denied_modes = dv_hdr_wire_denied_modes;
		args.denied_vp_modes = dv_hdr_wire_denied_vp_modes;
		args.denied_hlg_modes = dv_hdr_wire_denied_hlg_modes;
		args.deny_hdr10plus = dv_hdr_wire_denied_hdr10plus;
	}
	raw = dv_hdr_frame_mask(vf);
	args.transfer = dv_hdr_frame_transfer(vf);
	args.present_raw = args.fresh = raw;
	if (dv_hdr_known_cookie == vf->hdr_session_cookie &&
	    dv_hdr_known_transfer == args.transfer)
		args.present_raw |= dv_hdr_known_mask;
	if (dv_hdr_same_frame(snap, vf)) {
		raw = snap->raw_mask;
		args.present_raw = raw | dv_hdr_known_mask;
		args.fresh = raw;
		if (snap->hdr10plus.valid)
			args.present_raw |= AMDV_DYN_MASK_HDR10PLUS;
		if (snap->cuva.valid)
			args.present_raw |= AMDV_DYN_MASK_VIVID;
		if (!snap->hdr10plus.valid || snap->hdr10plus.age)
			args.fresh &= ~AMDV_DYN_MASK_HDR10PLUS;
		if (!snap->cuva.valid || snap->cuva.age)
			args.fresh &= ~AMDV_DYN_MASK_VIVID;
	}
	spin_unlock_irqrestore(&dv_hdr_lock, flags);

	dv_hdr_resolve_from_env(&args, &env, r);
	return true;
}

static bool dv_hdr_uses_hdr10_over_ipt(const struct dv_hdr_route *route)
{
	return route->vp_auto == 1 || route->vp_auto == 2;
}

static unsigned int dv_hdr_engine_mode(const struct dv_hdr_route *route)
{
	return dv_hdr_uses_hdr10_over_ipt(route) ? DOLBY_VISION_OUTPUT_MODE_IPT : route->mode;
}

static bool dv_hdr_vp_params_match(const struct dv_hdr_route *route)
{
	/* A newly prepared token can change the hardware parameters while an
	 * earlier session is still displayed. Only commit a matching result.
	 */
	return !route->generation || !route->prepare_wire ||
	       route->mode == AMDV_TARGET_ORIGINAL ||
	       (READ_ONCE(xbmc_dv_vp) == route->vp_auto &&
		READ_ONCE(xbmc_dv_hdr10_for_dv_ll) == dv_hdr_uses_hdr10_over_ipt(route));
}

static bool dv_hdr_wire_matches(const struct amdv_hdr_wire_request *wire,
			       const struct dv_hdr_route *route)
{
	return wire->token && wire->session_cookie == route->cookie &&
	       wire->session_epoch == route->epoch &&
	       wire->policy_generation == route->generation &&
	       wire->mode == route->mode && wire->family == route->family &&
	       wire->transfer == route->transfer &&
	       ((wire->flags & AMDV_HDR_WIRE_VP_MASK) >> AMDV_HDR_WIRE_VP_SHIFT) ==
			route->vp_auto &&
	       !!(wire->flags & AMDV_HDR_WIRE_F_HDR10PLUS) == route->hdr10plus_wire;
}

static bool dv_hdr_route_same_wire(const struct dv_hdr_route *a, const struct dv_hdr_route *b)
{
	return a->cookie == b->cookie && a->epoch == b->epoch &&
		a->generation == b->generation &&
		a->wire_token == b->wire_token && a->output_generation == b->output_generation &&
		a->mode == b->mode && a->family == b->family && a->transfer == b->transfer &&
		a->vp_auto == b->vp_auto && a->hdr10plus_wire == b->hdr10plus_wire;
}

static bool dv_hdr_route_equal(const struct dv_hdr_route *a, const struct dv_hdr_route *b)
{
	return a->frame_id == b->frame_id && a->action == b->action && dv_hdr_route_same_wire(a, b);
}

static bool dv_hdr_wire_valid_locked(const struct amdv_hdr_wire_request *wire)
{
	const struct dv_hdr_policy *policy = wire->session_cookie ==
		dv_hdr_staged.config.session_cookie ? &dv_hdr_staged : &dv_hdr_displayed;

	return wire->token && policy->config.session_cookie == wire->session_cookie &&
		policy->generation == wire->policy_generation &&
		wire->session_epoch >= policy->min_epoch &&
		(!policy->config.session_epoch ||
		 policy->config.session_epoch == wire->session_epoch);
}

static void dv_hdr_wire_deny(const struct amdv_hdr_wire_request *req, bool hlg_backend);

static void dv_hdr_retire_active_wire_locked(void)
{
	if ((dv_hdr_wire_previous.flags & AMDV_HDR_WIRE_F_COMMITTED) &&
	    dv_hdr_wire_valid_locked(&dv_hdr_wire_previous))
		dv_hdr_wire_active = dv_hdr_wire_previous;
	else
		memset(&dv_hdr_wire_active, 0, sizeof(dv_hdr_wire_active));
	memset(&dv_hdr_wire_previous, 0, sizeof(dv_hdr_wire_previous));
}

static void dv_hdr_abort_wire(const struct dv_hdr_route *route, bool rejected)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (route->wire_token && route->wire_token == dv_hdr_wire_active.token &&
	    dv_hdr_wire_matches(&dv_hdr_wire_active, route) &&
	    dv_hdr_wire_valid_locked(&dv_hdr_wire_active)) {
		if (rejected)
			dv_hdr_wire_deny(&dv_hdr_wire_active,
					 route->transfer == 18 && route->family != AMDV_DYN_FMT_DOVI);
		dv_hdr_retire_active_wire_locked();
	}
	if (dv_hdr_route_equal(&dv_hdr_pending_route, route))
		memset(&dv_hdr_pending_route, 0, sizeof(dv_hdr_pending_route));
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
}

static void dv_hdr_wire_deny(const struct amdv_hdr_wire_request *req, bool hlg_backend)
{
	u8 vp = (req->flags & AMDV_HDR_WIRE_VP_MASK) >> AMDV_HDR_WIRE_VP_SHIFT;

	if (dv_hdr_wire_denied_cookie != req->session_cookie ||
	    dv_hdr_wire_denied_epoch != req->session_epoch ||
	    dv_hdr_wire_denied_generation != req->policy_generation) {
		dv_hdr_wire_denied_cookie = req->session_cookie;
		dv_hdr_wire_denied_epoch = req->session_epoch;
		dv_hdr_wire_denied_generation = req->policy_generation;
		dv_hdr_wire_denied_modes = 0;
		dv_hdr_wire_denied_vp_modes = 0;
		dv_hdr_wire_denied_hlg_modes = 0;
		dv_hdr_wire_denied_hdr10plus = false;
	}
	if (vp)
		dv_hdr_wire_denied_vp_modes |= BIT(vp);
	else if (req->flags & AMDV_HDR_WIRE_F_HDR10PLUS)
		dv_hdr_wire_denied_hdr10plus = true;
	else if (hlg_backend)
		dv_hdr_wire_denied_hlg_modes |= BIT(req->mode);
	else
		dv_hdr_wire_denied_modes |= BIT(req->mode);
}

static bool dv_hdr_wire_uses_hlg_blob(const struct amdv_hdr_wire_request *wire)
{
	return wire->token && wire->transfer == 18 &&
		wire->family != AMDV_DYN_FMT_DOVI && wire->mode != AMDV_TARGET_ORIGINAL;
}

enum dv_hdr_wire_queue {
	DV_HDR_WIRE_CHECK,
	DV_HDR_WIRE_DISPLAY,
	DV_HDR_WIRE_CANDIDATE,
};

static bool dv_hdr_link_ready(const struct vinfo_s *vinfo)
{
	const struct hdmitx_dev *tx;

	if (!dv_hdr_timing_valid(vinfo))
		return false;
	tx = get_hdmitx_device();
	return !tx || !vinfo->vout_device || !vinfo->vout_device->dv_transport_cleared ||
		(READ_ONCE(tx->ready) && READ_ONCE(tx->hpd_state) &&
		 READ_ONCE(tx->cur_VIC) != HDMI_Unknown);
}

static bool dv_hdr_wire_ready(struct dv_hdr_route *route, enum dv_hdr_wire_queue queue)
{
	const struct vinfo_s *vinfo = get_current_vinfo();
	unsigned long flags;
	bool hlg_unavailable;

	if (!route->prepare_wire)
		return true;

	hlg_unavailable = queue && dv_hdr_timing_valid(vinfo) &&
		!dv_can_use_new_blob(vinfo, 0);
	spin_lock_irqsave(&dv_hdr_lock, flags);
	route->wire_token = 0;
	if (!dv_hdr_wire_valid_locked(&dv_hdr_wire_pending))
		memset(&dv_hdr_wire_pending, 0, sizeof(dv_hdr_wire_pending));
	if (dv_hdr_wire_active.token && !dv_hdr_wire_valid_locked(&dv_hdr_wire_active))
		dv_hdr_retire_active_wire_locked();
	if (hlg_unavailable) {
		if (dv_hdr_wire_uses_hlg_blob(&dv_hdr_wire_pending))
			memset(&dv_hdr_wire_pending, 0, sizeof(dv_hdr_wire_pending));
		if (dv_hdr_wire_uses_hlg_blob(&dv_hdr_wire_active) &&
		    !(dv_hdr_wire_active.flags & AMDV_HDR_WIRE_F_COMMITTED))
			dv_hdr_retire_active_wire_locked();
		if (route->transfer == 18 && route->family != AMDV_DYN_FMT_DOVI &&
		    route->mode != AMDV_TARGET_ORIGINAL)
			goto out;
	}
	if (queue == DV_HDR_WIRE_CANDIDATE && dv_hdr_wire_pending.token &&
	    !dv_hdr_wire_matches(&dv_hdr_wire_pending, route))
		memset(&dv_hdr_wire_pending, 0, sizeof(dv_hdr_wire_pending));
	if (dv_hdr_wire_matches(&dv_hdr_wire_active, route))
		route->wire_token = dv_hdr_wire_active.token;
	else if ((dv_hdr_wire_previous.flags & AMDV_HDR_WIRE_F_COMMITTED) &&
		 dv_hdr_wire_valid_locked(&dv_hdr_wire_previous) &&
		 dv_hdr_wire_matches(&dv_hdr_wire_previous, route))
		route->wire_token = dv_hdr_wire_previous.token;
	if (!route->wire_token && queue) {
		if (dv_hdr_wire_matches(&dv_hdr_wire_pending, route) &&
		    time_after_eq(jiffies, dv_hdr_wire_deadline)) {
			dv_hdr_wire_deny(&dv_hdr_wire_pending, false);
			memset(&dv_hdr_wire_pending, 0, sizeof(dv_hdr_wire_pending));
			goto out;
		}
		if (!dv_hdr_wire_pending.token) {
			if (!++dv_hdr_wire_token)
				++dv_hdr_wire_token;
			dv_hdr_wire_pending = (struct amdv_hdr_wire_request) {
				.version = AMDV_HDR_WIRE_VERSION,
				.session_cookie = route->cookie,
				.session_epoch = route->epoch,
				.policy_generation = route->generation,
				.token = dv_hdr_wire_token,
				.mode = route->mode,
				.family = route->family,
				.transfer = route->transfer,
				.flags = (route->hdr10plus_wire ? AMDV_HDR_WIRE_F_HDR10PLUS : 0) |
					 (route->vp_auto << AMDV_HDR_WIRE_VP_SHIFT),
			};
			dv_hdr_wire_deadline = jiffies + msecs_to_jiffies(2000);
			if (!dv_hdr_wire_valid_locked(&dv_hdr_wire_pending))
				memset(&dv_hdr_wire_pending, 0, sizeof(dv_hdr_wire_pending));
		}
	}
out:
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return route->wire_token != 0;
}

static bool dv_hdr_wire_committed(const struct dv_hdr_route *route)
{
	unsigned long flags;
	bool committed;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	committed = (route->wire_token == dv_hdr_wire_active.token &&
		     dv_hdr_wire_active.flags & AMDV_HDR_WIRE_F_COMMITTED) ||
		(route->wire_token == dv_hdr_wire_previous.token &&
		 dv_hdr_wire_previous.flags & AMDV_HDR_WIRE_F_COMMITTED);
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return committed;
}

bool amdv_hdr_wait_wire(struct vframe_s *vf)
{
	struct dv_hdr_route route = {};

	return dv_hdr_resolve(vf, &route) && !dv_hdr_wire_ready(&route, DV_HDR_WIRE_CANDIDATE);
}
EXPORT_SYMBOL(amdv_hdr_wait_wire);

/* -ENOENT leaves the legacy CSC policy in charge. NONE means static base. */
int amdv_get_bypass_selected_dyn_format(struct vframe_s *vf)
{
	struct dv_hdr_route route = {};

	if (!dv_hdr_resolve(vf, &route))
		return -ENOENT;
	if (!dv_hdr_wire_ready(&route, DV_HDR_WIRE_CHECK))
		return AMDV_DYN_FMT_NONE;
	if (route.wire_token && !dv_hdr_wire_committed(&route))
		return AMDV_DYN_FMT_NONE;
	if (route.mode == AMDV_TARGET_ORIGINAL && route.native)
		return route.family;
	return AMDV_DYN_FMT_NONE;
}
EXPORT_SYMBOL(amdv_get_bypass_selected_dyn_format);

bool amdv_hdr_original_route(struct vframe_s *vf)
{
	struct dv_hdr_route route = {};

	return dv_hdr_resolve(vf, &route) &&
		route.mode == AMDV_TARGET_ORIGINAL &&
		(route.available & AMDV_ACTION_MASK_ORIGINAL);
}
EXPORT_SYMBOL(amdv_hdr_original_route);

u32 amdv_hdr_copy_t35(struct vframe_s *vf, u8 family, u8 *out, u32 cap)
{
	const struct dv_hdr_frame_snapshot *snap = &dv_cur_frame_dyn_snap;
	const struct dv_hdr_payload *p;
	unsigned long flags;
	u32 size = 0;

	if (!vf || !vf->hdr_session_cookie || !out)
		return 0;
	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (dv_hdr_same_frame(snap, vf)) {
		p = family == AMDV_DYN_FMT_VIVID ? &snap->cuva : &snap->hdr10plus;
		if (p->valid && !p->age && p->size <= cap) {
			size = p->size;
			memcpy(out, p->data, size);
		}
	}
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return size;
}
EXPORT_SYMBOL(amdv_hdr_copy_t35);

static bool dv_hdr_route_valid_locked(const struct dv_hdr_route *route)
{
	return route->output_generation == READ_ONCE(dv_output_generation) &&
		route->cookie == dv_cur_frame_dyn_snap.cookie &&
		route->epoch == dv_cur_frame_dyn_snap.epoch &&
		dv_hdr_displayed.config.session_cookie == route->cookie &&
		dv_hdr_displayed.min_epoch <= route->epoch &&
		dv_hdr_displayed.generation == route->generation &&
		(dv_hdr_staged.config.session_cookie != route->cookie ||
		 dv_hdr_staged.generation == route->generation) &&
		(!route->prepare_wire ||
		 (route->wire_token == dv_hdr_wire_active.token &&
		  dv_hdr_wire_matches(&dv_hdr_wire_active, route) &&
		  dv_hdr_wire_valid_locked(&dv_hdr_wire_active)) ||
		 ((dv_hdr_wire_previous.flags & AMDV_HDR_WIRE_F_COMMITTED) &&
		  route->wire_token == dv_hdr_wire_previous.token &&
		  dv_hdr_wire_matches(&dv_hdr_wire_previous, route) &&
		  dv_hdr_wire_valid_locked(&dv_hdr_wire_previous)));
}

static bool dv_hdr_route_current_locked(const struct dv_hdr_route *route)
{
	return route->frame_id == dv_cur_frame_dyn_snap.frame_id &&
		dv_hdr_route_valid_locked(route);
}

static bool dv_hdr_route_current(const struct dv_hdr_route *route)
{
	unsigned long flags;
	bool valid;

	if (!route->generation)
		return true;
	spin_lock_irqsave(&dv_hdr_lock, flags);
	valid = dv_hdr_route_current_locked(route) && dv_hdr_vp_params_match(route);
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return valid;
}

static void dv_hdr_prepare_route(const struct dv_hdr_route *route)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (dv_hdr_route_current_locked(route))
		dv_hdr_pending_route = *route;
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
}

static void dv_hdr_invalidate_prepared(const struct dv_hdr_route *route)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (dv_hdr_route_equal(&dv_hdr_pending_route, route))
		memset(&dv_hdr_pending_route, 0, sizeof(dv_hdr_pending_route));
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
}

static bool dv_hdr_route_prepared(const struct dv_hdr_route *route)
{
	unsigned long flags;
	bool prepared;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	prepared = dv_hdr_route_equal(&dv_hdr_pending_route, route);
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return prepared;
}

static bool dv_hdr_wire_needs_commit(const struct dv_hdr_route *route)
{
	unsigned long flags;
	bool needs_commit;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	needs_commit = route->wire_token && route->wire_token == dv_hdr_wire_active.token &&
		!(dv_hdr_wire_active.flags & AMDV_HDR_WIRE_F_COMMITTED);
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return needs_commit;
}

/* Caller holds dv_output_lock and has completed the native handoff or Core 3. */
static bool dv_hdr_commit_route(const struct dv_hdr_route *route,
				const struct dv_hdr_route *core)
{
	unsigned long flags;
	bool reapply = false;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (!dv_hdr_route_current_locked(route) || !dv_hdr_vp_params_match(route) ||
	    !dv_hdr_route_equal(&dv_hdr_pending_route, route))
		goto out;
	if (route->mode != AMDV_TARGET_ORIGINAL &&
	    (!core || !dv_hdr_route_equal(core, route) ||
	     !dv_hdr_route_equal(&dv_hdr_packet_route, route)))
		goto out;
	if (route->wire_token && route->wire_token == dv_hdr_wire_active.token &&
	    !(dv_hdr_wire_active.flags & AMDV_HDR_WIRE_F_ATTEMPTED))
		goto out;
	if (memcmp(&dv_hdr_applied_route, route, sizeof(*route))) {
		reapply = dv_hdr_applied_route.generation != route->generation ||
			dv_hdr_applied_route.family != route->family ||
			dv_hdr_applied_route.native != route->native ||
			dv_hdr_applied_route.wire_token != route->wire_token ||
			dv_hdr_applied_route.output_generation != route->output_generation;
		dv_hdr_applied_route = *route;
		++dv_hdr_state_generation;
	}
	if (route->wire_token && route->wire_token == dv_hdr_wire_active.token) {
		dv_hdr_wire_active.flags |= AMDV_HDR_WIRE_F_COMMITTED;
		memset(&dv_hdr_wire_previous, 0, sizeof(dv_hdr_wire_previous));
	}
out:
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return reapply;
}

static bool dv_hdr_accept_frame(const struct dv_hdr_route *route)
{
	unsigned long flags;
	bool accepted = false;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (dv_hdr_route_current_locked(route)) {
		if (route->wire_token == dv_hdr_wire_active.token)
			dv_hdr_wire_active.flags |= AMDV_HDR_WIRE_F_ATTEMPTED;
		accepted = true;
	}
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return accepted;
}

static bool dv_hdr_control_failed(const struct dv_hdr_route *route, bool record)
{
	unsigned long flags;
	bool failed = false;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (route->wire_token && route->wire_token == dv_hdr_wire_attempt.token) {
		if (record && dv_hdr_route_current_locked(route))
			dv_hdr_wire_attempt.control_failed = *route;
		failed = dv_hdr_route_equal(&dv_hdr_wire_attempt.control_failed, route);
	}
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	return failed;
}

/* A failed attempt can only be charged by the display path on a valid link. */
static void dv_hdr_fail_wire(const struct dv_hdr_route *route,
			     const struct vinfo_s *vinfo, enum dv_hdr_wire_failure stage)
{
	static const char * const names[] = {
		[DV_HDR_WIRE_CONTROL] = "control_path",
		[DV_HDR_WIRE_CORE] = "core",
		[DV_HDR_WIRE_PACKET] = "packet",
		[DV_HDR_WIRE_TRANSPORT] = "transport",
	};
	unsigned long flags;
	bool exhausted = false;

	if (!stage || !route->wire_token || vinfo != get_current_vinfo() ||
	    !dv_hdr_link_ready(vinfo))
		return;
	spin_lock_irqsave(&dv_output_lock, flags);
	spin_lock(&dv_hdr_lock);
	if (route->wire_token == dv_hdr_wire_attempt.token &&
	    route->wire_token == dv_hdr_wire_active.token &&
	    (dv_hdr_wire_active.flags & (AMDV_HDR_WIRE_F_ATTEMPTED |
					AMDV_HDR_WIRE_F_COMMITTED)) == AMDV_HDR_WIRE_F_ATTEMPTED &&
	    dv_hdr_route_current_locked(route) &&
	    dv_hdr_wire_attempt.failures < DV_HDR_WIRE_RETRIES)
		exhausted = ++dv_hdr_wire_attempt.failures == DV_HDR_WIRE_RETRIES;
	spin_unlock(&dv_hdr_lock);
	/* Native transport must clear before handoff. Kodi can recover the link. */
	if (exhausted && route->mode != AMDV_TARGET_ORIGINAL)
		dv_hdr_abort_wire(route, true);
	spin_unlock_irqrestore(&dv_output_lock, flags);
	if (exhausted)
		pr_warn_ratelimited("amdv: wire %s token=%u cookie=%u epoch=%u gen=%u mode=%u vp=%u %s\n",
				    names[stage], route->wire_token, route->cookie,
				    route->epoch, route->generation, route->mode, route->vp_auto,
				    route->mode == AMDV_TARGET_ORIGINAL ? "waiting for clear" : "retired");
}

void amdv_hdr_session_reset(u32 cookie, u32 epoch)
{
	unsigned long flags;

	if (!cookie)
		return;
	spin_lock_irqsave(&dv_output_lock, flags);
	spin_lock(&dv_hdr_lock);
	if (dv_hdr_staged.config.session_cookie == cookie) {
		dv_hdr_staged.min_epoch = epoch;
		if (!epoch)
			memset(&dv_hdr_staged, 0, sizeof(dv_hdr_staged));
	}
	if (dv_hdr_displayed.config.session_cookie == cookie) {
		dv_hdr_displayed.min_epoch = epoch;
		if (!epoch)
			memset(&dv_hdr_displayed, 0, sizeof(dv_hdr_displayed));
	}
	if (dv_cur_frame_dyn_snap.cookie == cookie || dv_hdr_invalid_cookie == cookie) {
		dv_hdr_invalid_cookie = cookie;
		dv_hdr_min_frame_epoch = epoch;
		memset(&dv_cur_frame_dyn_snap, 0, sizeof(dv_cur_frame_dyn_snap));
	}
	if (!epoch && dv_hdr_known_cookie == cookie) {
		dv_hdr_known_cookie = 0;
		dv_hdr_known_mask = 0;
	}
	if (dv_hdr_pending_route.cookie == cookie)
		memset(&dv_hdr_pending_route, 0, sizeof(dv_hdr_pending_route));
	if (dv_hdr_applied_route.cookie == cookie)
		memset(&dv_hdr_applied_route, 0, sizeof(dv_hdr_applied_route));
	if (dv_hdr_wire_pending.session_cookie == cookie)
		memset(&dv_hdr_wire_pending, 0, sizeof(dv_hdr_wire_pending));
	if (dv_hdr_wire_active.session_cookie == cookie)
		memset(&dv_hdr_wire_active, 0, sizeof(dv_hdr_wire_active));
	if (dv_hdr_wire_previous.session_cookie == cookie)
		memset(&dv_hdr_wire_previous, 0, sizeof(dv_hdr_wire_previous));
	++dv_hdr_state_generation;
	spin_unlock(&dv_hdr_lock);
	spin_unlock_irqrestore(&dv_output_lock, flags);
}
EXPORT_SYMBOL(amdv_hdr_session_reset);

static int dolby_vision_mode_set(const char *val, const struct kernel_param *kp)
{
	const struct vinfo_s *vinfo;
	unsigned int prev, mode;
	unsigned long flags;
	int ret = kstrtouint(val, 0, &mode);

	if (ret)
		return ret;
	spin_lock_irqsave(&dv_output_lock, flags);
	prev = dolby_vision_mode;
	WRITE_ONCE(dolby_vision_mode, mode);
	if (!++dv_output_generation)
		dv_output_generation = 1;
	if (dolby_vision_enable && is_meson_box2() && !dv_is_ipt_mode(mode)) {
		vinfo = get_current_vinfo();
		if (dv_is_ipt_mode(prev) || (vinfo && vinfo->vout_device &&
		    vinfo->vout_device->dv_transport_cleared &&
		    !vinfo->vout_device->dv_transport_cleared()))
			dv_exit_dovi_transport(vinfo);
	}
	spin_unlock_irqrestore(&dv_output_lock, flags);
	return 0;
}

static u32 CORE1_BASE;
static u32 CORE1_1_BASE;
static u32 CORE2A_BASE;
static u32 CORE3_BASE;
static u32 CORETV_BASE;

static void dolby_vision_addr(void)
{
	if (is_meson_gxm() || is_meson_g12()) {
		CORE1_BASE = 0x3300;
		CORE2A_BASE = 0x3400;
		CORE3_BASE = 0x3600;
	} else if (is_meson_txlx()) {
		CORE2A_BASE = 0x3400;
		CORE3_BASE = 0x3600;
		CORETV_BASE = 0x3300;
	} else if (is_meson_tm2()) {
		CORE1_BASE = 0x3300;
		CORE1_1_BASE = 0x4400;
		CORE2A_BASE = 0x3400;
		CORE3_BASE = 0x3600;
		CORETV_BASE = 0x4300;
	} else if (is_meson_sc2()) {
		CORE1_BASE = 0x3300;
		CORE2A_BASE = 0x3400;
		CORE3_BASE = 0x3600;
	}
}

static inline u32 addr_map(u32 adr)
{

	if (adr & CORE1_OFFSET)
		adr = (adr & 0xffff) + CORE1_BASE;
	else if (adr & CORE1_1_OFFSET)
		adr = (adr & 0xffff) + CORE1_1_BASE;
	else if (adr & CORE2A_OFFSET)
		adr = (adr & 0xffff) + CORE2A_BASE;
	else if (adr & CORE3_OFFSET)
		adr = (adr & 0xffff) + CORE3_BASE;
	else if (adr & CORETV_OFFSET)
		adr = (adr & 0xffff) + CORETV_BASE;

	return adr;
}

static inline u32 VSYNC_RD_DV_REG(u32 adr)
{
	adr = addr_map(adr);
	return VSYNC_RD_MPEG_REG(adr);
}

static inline void VSYNC_WR_DV_REG(u32 adr, u32 val)
{
	adr = addr_map(adr);
	VSYNC_WR_MPEG_REG(adr, val);
}

static inline void VSYNC_WR_DV_REG_BITS(u32 adr, u32 val, u32 start, u32 len)
{
	adr = addr_map(adr);
	VSYNC_WR_MPEG_REG_BITS(adr, val, start, len);
}

static inline u32 READ_VPP_DV_REG(u32 adr)
{
	adr = addr_map(adr);
	return READ_VPP_REG(adr);
}

static inline void WRITE_VPP_DV_REG(u32 adr, const u32 val)
{
	adr = addr_map(adr);
	WRITE_VPP_REG(adr, val);
}

static inline void WRITE_VPP_DV_REG_BITS(u32 adr, u32 val, u32 start, u32 len)
{
	adr = addr_map(adr);
	WRITE_VPP_REG_BITS(adr, val, start, len);
}

static int dv_committed_output_mode_get(char *buf, const struct kernel_param *kp)
{
	const struct vinfo_s *vinfo = get_current_vinfo();
	struct vout_device_s *vdev = vinfo ? vinfo->vout_device : NULL;
	unsigned long flags;
	int mode = -1;

	spin_lock_irqsave(&dv_output_lock, flags);
	if (!dolby_vision_enable && !is_dolby_vision_on() &&
	    dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS &&
	    (!is_meson_box2() || !(READ_VPP_DV_REG(VPP_DOLBY_CTRL) & BIT(3)))) {
		mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
	} else if (dolby_vision_enable && dolby_vision_on &&
		   dv_core_output_generation == dv_output_generation &&
		   dv_packet_output_generation == dv_output_generation &&
		   dv_core_output_mode == dolby_vision_mode) {
		mode = dv_core_output_mode;
		if (!dv_is_ipt_mode(mode) && vdev && vdev->dv_transport_cleared &&
		    !vdev->dv_transport_cleared())
			mode = -1;
		else if (is_meson_box2() && !dv_is_ipt_mode(mode) &&
		    ((READ_VPP_DV_REG(DOLBY_CORE3_REG_START + 1) & 7) !=
		     dv_core_output_register_mode ||
		     (dv_core_output_post_matrix &&
		      ((READ_VPP_DV_REG(VPP_DOLBY_CTRL) & GENMASK(7, 6)) != GENMASK(7, 6) ||
		       !(READ_VPP_DV_REG(VPP_MATRIX_CTRL) & BIT(0))))))
			mode = -1;
	}
	spin_unlock_irqrestore(&dv_output_lock, flags);
	return scnprintf(buf, PAGE_SIZE, "%d\n", mode);
}

/* Apply the same VPP 12-bit precision policy during initial setup and live
 * mode changes. Wire 12->10 rounding/dithering on VPU_HDMI_FMT_CTRL is owned
 * by hdmitx_set_enc_hw() based on actual HDMI wire color_depth.
 */
static void dv_box2_output_precision(u32 mode, bool initialize)
{
	bool vpp12 = mode != DOLBY_VISION_OUTPUT_MODE_BYPASS;

	if (!(dolby_vision_flags & FLAG_CERTIFICAION) &&
	    (initialize || vpp12 != dv_vpp_12bit_active)) {
		VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, vpp12 ? 0x08000800 : 0x20002000);
		VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, vpp12 ? 0x08000800 : 0x20002000);
		if (vpp12 || dv_vpp_12bit_active)
			VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, !vpp12, 12, 1);
		dv_vpp_12bit_active = vpp12;
	}
}

static void dv_box2_restore_output_precision(void)
{
	if (dv_box2_vpp_saved) {
		/* SC2 reads both converters as zero even after nonzero DV writes. */
		if (!is_meson_sc2()) {
			VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, vpp_data_conv_para0_backup);
			VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, vpp_data_conv_para1_backup);
		}
		VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, dolby_ctrl_backup & 7, 0, 3);
		VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, (dolby_ctrl_backup >> 6) & 3, 6, 2);
		VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, (dolby_ctrl_backup >> 12) & 1, 12, 1);
		dv_box2_vpp_saved = false;
	} else if (dv_vpp_12bit_active || xbmc_dv_deep_color) {
		/* The bootloader can hand over an active core without a pre-DV snapshot. */
		VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 12, 1);
	}
	dv_vpp_12bit_active = false;
}

static u32 last_dst_format;

static int dolby_vision_enable_set(const char *val, const struct kernel_param *kp)
{
	unsigned long flags;
	bool enable;
	int ret = kstrtobool(val ? val : "1", &enable);

	if (ret)
		return ret;
	spin_lock_irqsave(&dv_output_lock, flags);
	WRITE_ONCE(dolby_vision_enable, enable);
	if (!enable && is_meson_box2()) {
		if (!dolby_vision_on)
			dv_exit_dovi_transport(get_current_vinfo());
		dv_enable_locked(0);

		amvecm_invalidate_cur_signal_type();
		amvecm_invalidate_output_format();
	}

	if (enable && !dolby_vision_on && is_meson_box2()) {
		last_dst_format = FORMAT_HDR10;
		if (debug_dolby & 2)
			pr_dolby_dbg("dolby_vision_enable=Y: seed last_dst_format=HDR10 so first DV frame fires HDR-clear if dst_format==SDR\n");
	}
	spin_unlock_irqrestore(&dv_output_lock, flags);
	return 0;
}

static int notify_vd_signal_to_amvideo(struct vd_signal_info_s *vd_signal);

static int dolby_vision_vsif_hold_set(const char *val, const struct kernel_param *kp)
{
	unsigned long flags;
	bool hold, notify = false;
	int ret = kstrtobool(val ? val : "1", &hold);

	if (ret)
		return ret;
	spin_lock_irqsave(&dv_output_lock, flags);
	WRITE_ONCE(dolby_vision_vsif_hold, hold);
	if (!hold && vsif_hold_active && dv_exit_dovi_transport(get_current_vinfo())) {
		last_dst_format = FORMAT_SDR;
		vsif_hold_active = false;
		notify = true;
	}
	spin_unlock_irqrestore(&dv_output_lock, flags);
	if (notify) {
		struct vd_signal_info_s vd_signal = { .signal_type = SIGNAL_SDR };

		notify_vd_signal_to_amvideo(&vd_signal);
		if (debug_dolby & 2)
			pr_dolby_dbg("vsif_hold released with swallow active: deferred SDR teardown sent\n");
	}

	return 0;
}

static unsigned int amdolby_vision_poll(struct file *file, poll_table *wait)
{
	struct amdolby_vision_dev_s *devp = file->private_data;
	unsigned int mask = 0;

	poll_wait(file, &devp->dv_queue, wait);
	mask = (POLLIN | POLLRDNORM);

	return mask;
}

static void dump_buffer(const char *prefix, const unsigned char *buffer, const size_t size)
{
  size_t i;
  if (!buffer) {
    pr_info("%s: null buffer\n", prefix);
    return;
  }

  pr_info("%s (%zu):\n", prefix, size);
  for (i = 0; i < size; i += 16) {
    size_t remaining = size - i;
    if (remaining >= 16) {
      pr_info("%02x %02x %02x %02x  %02x %02x %02x %02x  %02x %02x %02x %02x  %02x %02x %02x %02x\n",
              buffer[i],    buffer[i+1],  buffer[i+2],  buffer[i+3],
              buffer[i+4],  buffer[i+5],  buffer[i+6],  buffer[i+7],
              buffer[i+8],  buffer[i+9],  buffer[i+10], buffer[i+11],
              buffer[i+12], buffer[i+13], buffer[i+14], buffer[i+15]);
    } else {
      char line[64] = {0};
      char *ptr = line;
      size_t j;

      for (j = 0; j < remaining; j++) {
        ptr += sprintf(ptr, "%02x%s", buffer[i + j], (j + 1) % 4 == 0 ? "  " : " ");
      }
      pr_info("%s\n", line);
    }
  }
}

static void dump_u32_buffer(const char *prefix, const u32 *buffer, const size_t size, const bool reverse_4)
{
  size_t i;
  if (!buffer) {
    pr_info("%s: null buffer\n", prefix);
    return;
  }

  pr_info("%s (%zu):\n", prefix, size);
  for (i = 0; i < size; i += 4) {
    size_t remaining = size - i;
    if (remaining >= 4) {
      if (reverse_4) {
        pr_info("%08x %08x %08x %08x\n",
                buffer[i+3], buffer[i+2], buffer[i+1], buffer[i]);
      } else {
        pr_info("%08x %08x %08x %08x\n",
                buffer[i], buffer[i+1], buffer[i+2], buffer[i+3]);
      }
    } else {
      char line[64] = {0};
      char *ptr = line;
      size_t j;

      for (j = 0; j < remaining; j++) {
        if (reverse_4) {
          ptr += sprintf(ptr, "%08x%s", buffer[i + (remaining-1-j)], " ");
        } else {
          ptr += sprintf(ptr, "%08x%s", buffer[i + j], " ");
        }
      }
      pr_info("%s\n", line);
    }
  }
}

static void dump_reg_range(const char *prefix, const u32 start_reg, const u32 end_reg)
{
  u32 i;
  pr_info("%s\n", prefix);
  for (i = start_reg; i <= end_reg; i += 4) {
    pr_info("[%4x] = %08x %08x %08x %08x\n",
            i,
            READ_VPP_DV_REG(i),
            READ_VPP_DV_REG(i+1),
            READ_VPP_DV_REG(i+2),
            READ_VPP_DV_REG(i+3));
  }
}

static int prepare_stb_dolby_core1_reg
	(u32 run_mode,
	 u32 *p_core1_dm_regs,
	 u32 *p_core1_comp_regs)
{
	int index = 0;
	int i;

	/* 4 */
	stb_core1_lut[index++] = ((u64)4 << 32) | 4;
	stb_core1_lut[index++] = ((u64)4 << 32) | 4;
	stb_core1_lut[index++] = ((u64)3 << 32) | 1;
	stb_core1_lut[index++] = ((u64)2 << 32) | 1;

	/* 1 + 14 + 10 + 1 */
	stb_core1_lut[index++] = ((u64)1 << 32) | run_mode;

	for (i = 0; i < 14; i++)
		stb_core1_lut[index++] = ((u64)(6 + i) << 32) | p_core1_dm_regs[i];

	for (i = 17; i < 27; i++)
		stb_core1_lut[index++] = ((u64)(6 + i) << 32) | p_core1_dm_regs[i - 3];

	stb_core1_lut[index++] = ((u64)(6 + 27) << 32) | 0;

	/* 173 + 1 */
	for (i = 0; i < 173; i++)
		stb_core1_lut[index++] = ((u64)(6 + 44 + i) << 32) | p_core1_comp_regs[i];

	stb_core1_lut[index++] = ((u64)3 << 32) | 1;

	if (index & 1) {
		pr_dolby_error("stb core1 reg tbl odd size\n");
		stb_core1_lut[index++] = ((u64)3 << 32) | 1;
	}
	return index;
}

static void prepare_stb_dolby_core1_lut(u32 base, u32 *p_core1_lut)
{
	u32 *p_lut;
	int i;

	p_lut = &p_core1_lut[256 * 4]; /* g2l */
	for (i = 0; i < 128; i++) {
		stb_core1_lut[base + i] =
		stb_core1_lut[base + i + 128] = ((u64)p_lut[1] << 32) | ((u64)p_lut[0] & 0xffffffff);
		p_lut += 2;
	}
	p_lut = &p_core1_lut[0]; /* 4 lut */
	for (i = 256; i < 768; i++) {
		stb_core1_lut[base + i] = ((u64)p_lut[1] << 32) | ((u64)p_lut[0] & 0xffffffff);
		p_lut += 2;
	}
}

static bool skip_cvm_tbl[2][2][4][4] = {
	{ /* core1: video */
		{ /* video priority */
			{1, 1, 0, 0}, /* dv in */
			{1, 1, 0, 0}, /* hdr in */
			{0, 0, 1, 0}, /* sdr in */
			{0, 0, 0, 0}  /* only hdmi in */
		},
		{ /* graphic priority */
			{0, 0, 0, 0}, /* dv in */
			{0, 0, 0, 0}, /* hdr in */
			{0, 0, 1, 0}, /* sdr in */
			{0, 0, 0, 0}  /* only hdmi in */
		}
	},
	{ /* core2: graphic */
		{ /* video priority */
			{0, 0, 0, 0}, /* dv in */
			{0, 0, 0, 0}, /* hdr in */
			{0, 0, 1, 0}, /* sdr in */
			{0, 0, 0, 0}  /* only hdmi in */
		},
		{ /* graphic priority */
			{0, 0, 0, 0}, /* dv in */
			{0, 0, 0, 0}, /* hdr in */
			{0, 0, 1, 0}, /* sdr in */
			{0, 0, 0, 0}  /* only hdmi in */
		}
	}
};

static bool need_skip_cvm(unsigned int is_graphic)
{
	unsigned int priority = READ_ONCE(dolby_vision_graphics_priority);
	unsigned int src_idx = new_dovi_setting.src_format == FORMAT_INVALID ?
		FORMAT_SDR : new_dovi_setting.src_format;
	unsigned int dst_idx = new_dovi_setting.dst_format;

	if (dolby_vision_flags & (FLAG_CERTIFICAION | FLAG_FORCE_CVM))
		return false;
	if (is_graphic >= ARRAY_SIZE(skip_cvm_tbl) ||
	    priority >= ARRAY_SIZE(skip_cvm_tbl[0]) ||
	    src_idx >= ARRAY_SIZE(skip_cvm_tbl[0][0]) ||
	    dst_idx >= ARRAY_SIZE(skip_cvm_tbl[0][0][0]))
		return false;

	if (new_dovi_setting.dovi_ll_enable)
		dst_idx = FORMAT_DOVI_LL;
	return skip_cvm_tbl[is_graphic][priority][src_idx][dst_idx];
}

static int stb_dolby_core1_set
	(u32 *p_core1_dm_regs,
	 u32 *p_core1_comp_regs,
	 u32 *p_core1_lut,
	 int hsize,
	 int vsize,
	 int bl_enable,
	 int el_enable,
	 int el_41_mode,
	 bool dovi_src,
	 bool reset)
{
  u32 bypass_flag = 0;
  int composer_enable = el_enable;
  u32 run_mode = 0;
  int reg_size = 0;
  bool bypass_core1 = (!hsize || !vsize || !(dolby_vision_mask & 1));

  if (dolby_vision_on && (dolby_vision_flags & FLAG_DISABE_CORE_SETTING)) return 0;

  WRITE_VPP_DV_REG(DOLBY_TV_CLKGATE_CTRL, 0x2800);
  if (reset) {
    if (!dolby_vision_core1_on) {
      VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 9);
      VSYNC_WR_DV_REG(VIU_SW_RESET, 0);
      VSYNC_WR_DV_REG(DOLBY_TV_CLKGATE_CTRL, 0x2800);
    } else {
      reset = 0;
    }
  }

  if (!bl_enable) VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL5, 0x446);

  VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL0, 0);
  VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL1, ((hsize + 0x80) << 16) | (vsize + 0x40));
  VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL3, (hwidth << 16) | vwidth);
  VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL4, (hpotch << 16) | vpotch);
  VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL2, (hsize << 16) | vsize);
  VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL6, 0xba000000);

  if (dolby_vision_flags & FLAG_DISABLE_COMPOSER) composer_enable = 0;

  /* el dly 3, bl dly 1 after de*/
  VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL0, (el_41_mode ? (0x3 << 4) : (0x1 << 8)) | bl_enable << 0 | composer_enable << 1 | el_41_mode << 2);

  if (el_enable && (dolby_vision_mask & 1)) /* vd2 to core1 */
    VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 0, 17, 1);
  else /* vd2 to vpp */
    VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 1, 17, 1);

  if (dolby_vision_core1_on && !bypass_core1) /* enable core 1 */
    VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 0, 16, 1);
  else if (dolby_vision_core1_on && bypass_core1) /* bypass core 1 */
    VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 1, 16, 1);

  /* run mode = bypass, when fake frame */
  if (!bl_enable) bypass_flag |= 1;
  if (dolby_vision_flags & FLAG_BYPASS_CSC) bypass_flag |= 1 << 12; /* bypass CSC */
  if (dolby_vision_flags & FLAG_BYPASS_CVM) bypass_flag |= 1 << 13; /* bypass CVM */
  if (need_skip_cvm(0)) bypass_flag |= 1 << 13; /* bypass CVM when tunnel out */

#ifdef OLD_VERSION
  /* bypass composer to get 12bit when SDR and HDR source */
  if (!dovi_src) bypass_flag |= 1 << 14; /* bypass composer */
#endif

  if (dolby_vision_run_mode != 0xff) {
    run_mode = dolby_vision_run_mode;
  } else {
    run_mode = (0x7 << 6) | ((el_41_mode ? 3 : 1) << 2) | bypass_flag;
    if (dolby_vision_on_count < dolby_vision_run_mode_delay) {
      run_mode |= 1;
      VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC0, (0x200 << 10) | 0x200);
      VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC1, (0x200 << 10) | 0x200);
    } else if (dolby_vision_on_count == dolby_vision_run_mode_delay) {
      VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC0, (0x200 << 10) | 0x200);
      VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC1, (0x200 << 10) | 0x200);
    } else {
      VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC0, (0x3ff << 20) | (0x3ff << 10) | 0x3ff);
      VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC1, 0);
    }
  }

  if (reset) VSYNC_WR_DV_REG(DOLBY_TV_REG_START + 1, run_mode);

  /* 962e work around to fix the uv swap issue when bl:el = 1:1 */
  if (el_41_mode)
    VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL5, 0x6);
  else
    VSYNC_WR_DV_REG(DOLBY_TV_SWAP_CTRL5, 0xa);

  /* axi dma for reg table */
  reg_size = prepare_stb_dolby_core1_reg(run_mode, p_core1_dm_regs, p_core1_comp_regs);

  /* axi dma for lut table */
  prepare_stb_dolby_core1_lut(reg_size, p_core1_lut);

  if (!dolby_vision_on) {
    /* dma1:11-0 tv_oo+g2l size, dma2:23-12 3d lut size */
    WRITE_VPP_DV_REG(DOLBY_TV_AXI2DMA_CTRL1, 0x00000080 | (reg_size << 23));
    WRITE_VPP_DV_REG(DOLBY_TV_AXI2DMA_CTRL2, (u32)dma_paddr);

    /* dma3:23-12 cvm size */
    WRITE_VPP_DV_REG(DOLBY_TV_AXI2DMA_CTRL3, 0x80100000 | dma_start_line);
    WRITE_VPP_DV_REG(DOLBY_TV_AXI2DMA_CTRL0, 0x01000062);
    WRITE_VPP_DV_REG(DOLBY_TV_AXI2DMA_CTRL0, 0x80400042);
  }

  if (reset) {
    /* dma1:11-0 tv_oo+g2l size, dma2:23-12 3d lut size */
    VSYNC_WR_DV_REG(DOLBY_TV_AXI2DMA_CTRL1, 0x00000080 | (reg_size << 23));
    VSYNC_WR_DV_REG(DOLBY_TV_AXI2DMA_CTRL2, (u32)dma_paddr);

    /* dma3:23-12 cvm size */
    VSYNC_WR_DV_REG(DOLBY_TV_AXI2DMA_CTRL3, 0x80100000 | dma_start_line);
    VSYNC_WR_DV_REG(DOLBY_TV_AXI2DMA_CTRL0, 0x01000062);
    VSYNC_WR_DV_REG(DOLBY_TV_AXI2DMA_CTRL0, 0x80400042);
  }

  tv_dovi_setting_update_flag = true;
  return 0;
}

static void adjust_vpotch(void)
{
  const struct vinfo_s *vinfo = get_current_vinfo();
  int sync_duration_num = 60;

  if (is_meson_txlx_stbmode()) {

    if (vinfo && vinfo->width >= 1920 && vinfo->height >= 1080 && vinfo->field_height >= 1080)
      dma_start_line = 0x400;
    else
      dma_start_line = 0x180;

    /* adjust core2 setting to work around - fixing with 1080p24hz and 480p60hz */
    if (vinfo && vinfo->width < 1280 && vinfo->height < 720 && vinfo->field_height < 720)
      g_vpotch = 0x60;
    else
      g_vpotch = 0x20;

  } else if (is_meson_g12()) {

    if (vinfo) {

      if (vinfo->sync_duration_den)
        sync_duration_num = vinfo->sync_duration_num / vinfo->sync_duration_den;

      if (debug_dolby & 0x100)
        pr_dolby_dbg("vinfo %d %d %d %d %d %d\n",
             vinfo->width, vinfo->height, vinfo->field_height,
             vinfo->sync_duration_num, vinfo->sync_duration_den, sync_duration_num);

      if (vinfo->width < 1280 && vinfo->height < 720 && vinfo->field_height < 720)
        g_vpotch = 0x60;
      else if (vinfo->width == 1280 && vinfo->height == 720)
        g_vpotch = 0x38;
      else if (vinfo->width == 1280 && vinfo->height == 720 && vinfo->field_height < 720)
        g_vpotch = 0x60;
      else if (vinfo->width == 1920 && vinfo->height == 1080 && sync_duration_num < 30)
        g_vpotch = 0x60;
      else if (vinfo->width == 1920 && vinfo->height == 1080 && vinfo->field_height < 1080)
        g_vpotch = 0x60;
      else
        g_vpotch = 0x20;

      if (vinfo->width > 1920)
        htotal_add = 0xc0;
      else
        htotal_add = 0x140;

    } else {
      g_vpotch = 0x20;
    }

  } else if (is_meson_tm2_stbmode()) {

    if (vinfo) {

      if (debug_dolby & 0x100)
        pr_dolby_dbg("vinfo %d %d %d\n", vinfo->width, vinfo->height, vinfo->field_height);

      if ((vinfo->width < 1280) && (vinfo->height < 720) && (vinfo->field_height < 720))
        g_vpotch = 0x60;
      else if ((vinfo->width <= 1920) && (vinfo->height <= 1080) && (vinfo->field_height <= 1080))
        g_vpotch = 0x50;
      else
        g_vpotch = 0x20;
    } else {
      g_vpotch = 0x20;
    }

  } else if (is_meson_sc2()) {

    if (vinfo) {

      if (debug_dolby & 0x100)
        pr_dolby_dbg("vinfo %d %d %d\n", vinfo->width, vinfo->height, vinfo->field_height);

      if (vinfo->width < 1280 && vinfo->height < 720 && vinfo->field_height < 720)
        g_vpotch = 0x60;
      else if (vinfo->width <= 1920 && vinfo->height <= 1080 && vinfo->field_height <= 1080)
        g_vpotch = 0x50;
      else
        g_vpotch = 0x20;

      if (vinfo->width > 1920)
        htotal_add = 0xc0;
      else
        htotal_add = 0x140;

    } else {
      g_vpotch = 0x20;
    }
  }
}

static void adjust_vpotch_tv(void)
{
  const struct vinfo_s *vinfo = get_current_vinfo();

  if (is_meson_tm2()) {
    if (vinfo) {
      if (vinfo && vinfo->width >= 1920 && vinfo->height >= 1080 && vinfo->field_height >= 1080)
        dma_start_line = 0x400;
      else
        dma_start_line = 0x180;
    }
  }
}

static void dolby_core_reset(enum core_type type)
{
  switch (type) {

    case DOLBY_TVCORE:
      if (is_meson_txlx())
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 9);
      else if (is_meson_tm2())
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 1);

      VSYNC_WR_DV_REG(VIU_SW_RESET, 0);
      break;

    case DOLBY_CORE1A:
      if (is_meson_txlx())
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 10);
      else if (is_meson_g12())
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 2);
      else if (is_meson_tm2() || is_meson_sc2())
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 30);

      VSYNC_WR_DV_REG(VIU_SW_RESET, 0);
      break;

    case DOLBY_CORE1B:
      if (is_meson_txlx())
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 10);
      else if (is_meson_g12())
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 3);
      else if (is_meson_tm2() || is_meson_sc2())
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 31);

      VSYNC_WR_DV_REG(VIU_SW_RESET, 0);
      break;

    case DOLBY_CORE2A:
      if (is_meson_tm2() || is_meson_sc2()) {
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 2);
        VSYNC_WR_DV_REG(VIU_SW_RESET, 0);
      }
      break;

    case DOLBY_CORE2B:
      if (is_meson_tm2() || is_meson_sc2()) {
        VSYNC_WR_DV_REG(VIU_SW_RESET, 1 << 3);
        VSYNC_WR_DV_REG(VIU_SW_RESET, 0);
      }
      break;

    default:
      break;
  }
}

int dolby_vision_update_setting(void)
{
	u64 *dma_data;
	u32 size = 0;
	int i;
	u64 *p;

	if (!p_funcs_stb) return -1;

	if (!tv_dovi_setting_update_flag) return 0;

	if (dolby_vision_flags & FLAG_DISABLE_DMA_UPDATE) {
		tv_dovi_setting_update_flag = false;
		setting_update_count++;
		return -1;
	}

	if (!dma_vaddr) return -1;

	if (efuse_mode == 1) {
		tv_dovi_setting_update_flag = false;
		setting_update_count++;
		return -1;
	}

	if (is_meson_txlx_stbmode()) {
		dma_data = stb_core1_lut;
		size = 8 * STB_DMA_TBL_SIZE;
		memcpy(dma_vaddr, dma_data, size);
	}

	if (size && (debug_dolby & 0x800)) {
		p = (u64 *)dma_vaddr;
		pr_info("dma size = %d\n", STB_DMA_TBL_SIZE);
		for (i = 0; i < size / 8; i += 2)
			pr_info("%016llx, %016llx\n", p[i], p[i+1]);
	}

	tv_dovi_setting_update_flag = false;
	setting_update_count = frame_count;

	return -1;
}
EXPORT_SYMBOL(dolby_vision_update_setting);

static int dolby_core1_set
  (u32 *p_core1_dm_regs,
   u32 *p_core1_comp_regs,
   u32 *p_core1_lut,
   int hsize,
   int vsize,
   int bl_enable,
   int el_enable,
   int el_41_mode,
   bool dovi_src,
   bool reset,
   bool new_blob,
   bool force_dm,
   bool direct_output,
   bool bypass_csc1)
{
  u32 bypass_flag = 0;
  /* SWAP_CTRL0 bit 1 enables the EL input handshake. Single-layer
   * reshaping runs inline on the BL using the composer registers.
   */
  bool el_swap_enable = bl_enable && el_enable && (dolby_vision_mask & 1);
  int i;
  bool set_lut = false;
  u32 *last_dm = (u32 *)&dovi_setting.dm_reg1;
  u32 *last_comp = (u32 *)&dovi_setting.comp_reg;
  bool bypass_core1 = (!hsize || !vsize || !(dolby_vision_mask & 1));
  int dolby_copy_core1s0 = (dolby_vision_flags & FLAG_COPY_CORE1S0) && is_meson_tm2_stbmode();

  /* G12A: make sure the BL is enable for the very 1st frame*/
  /* Register: dolby_path_ctrl[0] = 0 to enable BL*/
  /*           dolby_path_ctrl[1] = 0 to enable EL*/
  /*           dolby_path_ctrl[2] = 0 to enable OSD*/
  if (is_meson_box2() && frame_count == 1 && dolby_vision_core1_on == 0) {

    if (debug_dolby & 2) pr_dolby_dbg("((%s %d, register DOLBY_PATH_CTRL: %x))\n", __func__, __LINE__, VSYNC_RD_DV_REG(DOLBY_PATH_CTRL));

    if ((VSYNC_RD_DV_REG(DOLBY_PATH_CTRL) & 0x1) != 0) {
      if (debug_dolby & 2) pr_dolby_dbg("BL is disable for 1st frame. Re-enable BL\n");
      VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 0, 1);
      if (debug_dolby & 2) pr_dolby_dbg("((%s %d, enable_bl, DOLBY_PATH_CTRL: %x))\n", __func__, __LINE__, VSYNC_RD_DV_REG(DOLBY_PATH_CTRL));
    }
    if (el_enable) {
      if ((VSYNC_RD_DV_REG(DOLBY_PATH_CTRL) & 0x10) != 0) {
        if (debug_dolby & 2) pr_dolby_dbg("((%s %d enable el))\n", __func__, __LINE__);
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 1, 1);
        if (debug_dolby & 2) pr_dolby_dbg("((%s %d, enable_el, DOLBY_PATH_CTRL: %x))\n", __func__, __LINE__, VSYNC_RD_DV_REG(DOLBY_PATH_CTRL));
      }
    }
  }

  if (dolby_vision_on && (dolby_vision_flags & FLAG_DISABE_CORE_SETTING)) return 0;

  if (dolby_vision_flags & FLAG_DISABLE_COMPOSER) el_swap_enable = false;

  if (force_update_reg & 8) set_lut = true;

  if (force_update_reg & 1) reset = true;

  if (dolby_vision_on_count == dolby_vision_run_mode_delay) reset = true;

  if ((!dolby_vision_on || reset) && bl_enable) {
    dolby_core_reset(DOLBY_CORE1A);
    reset = true;
  }

  if (dolby_vision_flags & FLAG_CERTIFICAION) reset = true;

  if (dolby_vision_core1_on && dolby_vision_core1_on_cnt < DV_CORE1_RECONFIG_CNT) {
    reset = true;
    dolby_vision_core1_on_cnt++;
  }

  if (stb_core_setting_update_flag & CP_FLAG_CHANGE_TC) set_lut = true;

  if ((bl_enable && el_enable && (dolby_vision_mask & 1)) || dolby_copy_core1s0) {

    if (is_meson_box2()) /* vd2 to core1 */
      VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 1, 1);
    else /* vd2 to core1 */
      VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 0, 17, 1);

  } else {

    if (is_meson_box2()) /* vd2 to vpp */
      VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 1, 1, 1);
    else /* vd2 to vpp */
      VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 1, 17, 1);
  }

  if ((is_meson_box2()) && bl_enable) {

    if (get_vpu_mem_pd_vmod(VPU_DOLBY1A) == VPU_MEM_POWER_DOWN ||
        get_dv_mem_power_flag(VPU_DOLBY1A) == VPU_MEM_POWER_DOWN)
      dv_mem_power_on(VPU_DOLBY1A);

    if (get_vpu_mem_pd_vmod(VPU_PRIME_DOLBY_RAM) == VPU_MEM_POWER_DOWN ||
        get_dv_mem_power_flag(VPU_PRIME_DOLBY_RAM) == VPU_MEM_POWER_DOWN)
      dv_mem_power_on(VPU_PRIME_DOLBY_RAM);
  }

  VSYNC_WR_DV_REG(DOLBY_CORE1_CLKGATE_CTRL, 0);
  VSYNC_WR_DV_REG(DOLBY_CORE1_SWAP_CTRL1, ((hsize + 0x80) << 16) | (vsize + 0x40));
  VSYNC_WR_DV_REG(DOLBY_CORE1_SWAP_CTRL3, (hwidth << 16) | vwidth);
  VSYNC_WR_DV_REG(DOLBY_CORE1_SWAP_CTRL4, (hpotch << 16) | vpotch);
  VSYNC_WR_DV_REG(DOLBY_CORE1_SWAP_CTRL2, (hsize << 16) | vsize);
  VSYNC_WR_DV_REG(DOLBY_CORE1_SWAP_CTRL5, 0xa);

  VSYNC_WR_DV_REG(DOLBY_CORE1_DMA_CTRL, 0x0);
  VSYNC_WR_DV_REG(DOLBY_CORE1_REG_START + 4, 4);
  VSYNC_WR_DV_REG(DOLBY_CORE1_REG_START + 2, 1);

  if (dolby_copy_core1s0) {

    if (get_vpu_mem_pd_vmod(VPU_DOLBY1B) == VPU_MEM_POWER_DOWN ||
        get_dv_mem_power_flag(VPU_DOLBY1B) == VPU_MEM_POWER_DOWN)
      dv_mem_power_on(VPU_DOLBY1B);

    VSYNC_WR_DV_REG(DOLBY_CORE1_1_CLKGATE_CTRL, 0);
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_SWAP_CTRL1, ((hsize + 0x80) << 16) | (vsize + 0x40));
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_SWAP_CTRL3, (hwidth << 16) | vwidth);
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_SWAP_CTRL4, (hpotch << 16) | vpotch);
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_SWAP_CTRL2, (hsize << 16) | vsize);
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_SWAP_CTRL5, 0xa);

    VSYNC_WR_DV_REG(DOLBY_CORE1_1_DMA_CTRL, 0x0);
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_REG_START + 4, 4);
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_REG_START + 2, 1);
  }

#ifdef OLD_VERSION
  /* bypass composer to get 12bit when SDR and HDR source */
  if (!dovi_src) bypass_flag |= 1 << 0;
#endif

  if (dolby_vision_flags & FLAG_BYPASS_CSC) bypass_flag |= 1 << 1;
  if (dolby_vision_flags & FLAG_BYPASS_CVM) bypass_flag |= 1 << 2;
  if (need_skip_cvm(0)) bypass_flag |= 1 << 2;
  if (el_41_mode) bypass_flag |= 1 << 3;

  if (!new_blob && (xbmc_dv_vp != 0) && (xbmc_dv_vp_tm == 3)) bypass_flag |= 1 << 1;
  if ((xbmc_dv_vp != 0) && (xbmc_dv_vp_tm > 1)) bypass_flag |= 1 << 2;

  if (direct_output) {
    if (bypass_csc1)
      bypass_flag |= BIT(1); /* unit route: Composer YCC without source CSC */
    else
      bypass_flag &= ~BIT(1);
    bypass_flag |= BIT(2);  /* native CVM is in the native IPT basis */
  }

  VSYNC_WR_DV_REG(DOLBY_CORE1_REG_START + 1, 0x70 | bypass_flag); /* bypass CVM and/or CSC */
  VSYNC_WR_DV_REG(DOLBY_CORE1_REG_START + 1, 0x70 | bypass_flag); /* for delay */

  if (dolby_copy_core1s0) {
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_REG_START + 1, 0x70 | bypass_flag); /* bypass CVM and/or CSC */
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_REG_START + 1, 0x70 | bypass_flag); /* for delay */
  }

  for (i = 0; i < 27; i++)
    if (reset || force_dm || (p_core1_dm_regs[i] != last_dm[i]))
    {
      VSYNC_WR_DV_REG(DOLBY_CORE1_REG_START + 6 + i, p_core1_dm_regs[i]);
      if (dolby_copy_core1s0)
        VSYNC_WR_DV_REG(DOLBY_CORE1_1_REG_START + 6 + i, p_core1_dm_regs[i]);
    }

  for (i = 0; i < 173; i++)
    if (reset || p_core1_comp_regs[i] != last_comp[i])
    {
      VSYNC_WR_DV_REG(DOLBY_CORE1_REG_START + 6 + 44 + i, p_core1_comp_regs[i]);
      if (dolby_copy_core1s0)
        VSYNC_WR_DV_REG(DOLBY_CORE1_1_REG_START + 6 + 44 + i,p_core1_comp_regs[i]);
    }

  /* metadata program done */
  VSYNC_WR_DV_REG(DOLBY_CORE1_REG_START + 3, 1);
  if (dolby_copy_core1s0)
    VSYNC_WR_DV_REG(DOLBY_CORE1_1_REG_START + 3, 1);

  if (new_blob && set_lut && !reset &&
      !memcmp(p_core1_lut, &dovi_setting.dm_lut1, sizeof(dovi_setting.dm_lut1)))
    set_lut = false;

  if (unlikely(dv_lut_dbg)) {
    bool lut_changed = !reset &&
      memcmp(p_core1_lut, &dovi_setting.dm_lut1, sizeof(dovi_setting.dm_lut1));
    if (set_lut)
      dv_lut1_apply++;
    if (lut_changed && !set_lut)
      dv_lut1_miss++;
  }

  if (set_lut || reset) {
    if (is_meson_gxm() && (dolby_vision_flags & FLAG_CLKGATE_WHEN_LOAD_LUT))
    {
      VSYNC_WR_DV_REG_BITS(DOLBY_CORE1_CLKGATE_CTRL, 2, 2, 2);
      if (dolby_copy_core1s0)
        VSYNC_WR_DV_REG_BITS(DOLBY_CORE1_1_CLKGATE_CTRL, 2, 2, 2);
    }

    VSYNC_WR_DV_REG(DOLBY_CORE1_DMA_CTRL, 0x1401);
    if (dolby_copy_core1s0)
      VSYNC_WR_DV_REG(DOLBY_CORE1_1_DMA_CTRL, 0x1401);

    for (i = 0; i < (256 * 5); i += 4) {
      VSYNC_WR_DV_REG(DOLBY_CORE1_DMA_PORT, p_core1_lut[i+3]);
      VSYNC_WR_DV_REG(DOLBY_CORE1_DMA_PORT, p_core1_lut[i+2]);
      VSYNC_WR_DV_REG(DOLBY_CORE1_DMA_PORT, p_core1_lut[i+1]);
      VSYNC_WR_DV_REG(DOLBY_CORE1_DMA_PORT, p_core1_lut[i]);
      if (dolby_copy_core1s0) {
        VSYNC_WR_DV_REG(DOLBY_CORE1_1_DMA_PORT, p_core1_lut[i+3]);
        VSYNC_WR_DV_REG(DOLBY_CORE1_1_DMA_PORT, p_core1_lut[i+2]);
        VSYNC_WR_DV_REG(DOLBY_CORE1_1_DMA_PORT, p_core1_lut[i+1]);
        VSYNC_WR_DV_REG(DOLBY_CORE1_1_DMA_PORT, p_core1_lut[i]);
      }
    }

    if (is_meson_gxm() && (dolby_vision_flags & FLAG_CLKGATE_WHEN_LOAD_LUT)) {
      VSYNC_WR_DV_REG_BITS(DOLBY_CORE1_CLKGATE_CTRL, 0, 2, 2);
      if (dolby_copy_core1s0)
        VSYNC_WR_DV_REG_BITS(DOLBY_CORE1_1_CLKGATE_CTRL, 0, 2, 2);
    }
  }

  if (dolby_vision_on_count < dolby_vision_run_mode_delay) {

    VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC0, (0x200 << 10) | 0x200);
    VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC1, (0x200 << 10) | 0x200);

    if (is_meson_g12())
      VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 1, 0, 1);
    else
      VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 1, 16, 1);

  } else {

    if (dolby_vision_on_count > dolby_vision_run_mode_delay) {
      VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC0, (0x3ff << 20) | (0x3ff << 10) | 0x3ff);
      VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC1, 0);
    }

    if (dolby_vision_core1_on && !bypass_core1) {

      if (is_meson_g12()) {
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 0, 1);
      } else if (is_meson_tm2_stbmode()) {
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 8, 2);

        if (dolby_copy_core1s0)
          VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 3, 10, 2);
        else
          VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 10, 2);

        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 17, 1);
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 21, 1);
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 24, 2);
        if (dolby_copy_core1s0) {
          VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 1, 19, 1);
          VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 1, 23, 1);
          VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 3, 26, 2);
        }
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 0, 1); /* core1 */

      } else if (is_meson_sc2()) {
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 8, 2);
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 10, 2);
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 17, 1);
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 21, 1);
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 24, 2);
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 0, 1); /* core1 */
      } else
        VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 0, 16, 1); /* enable core 1 */

    } else if (dolby_vision_core1_on && bypass_core1) {
      if (is_meson_g12())
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 1, 0, 1);
      else if (is_meson_tm2_stbmode())
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 3, 0, 2); /* core1 */
      else if (is_meson_sc2())
        VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 3, 0, 2); /* core1 */
      else
        VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 1, 16, 1); /* bypass core 1 */
    }
  }

  if (is_meson_box2()) {

    VSYNC_WR_DV_REG(DOLBY_CORE1_SWAP_CTRL0, (el_41_mode ? (0x3 << 4) : (0x0 << 4)) |
                                             bl_enable | el_swap_enable << 1 | el_41_mode << 2);
    if (dolby_copy_core1s0) {
      VSYNC_WR_DV_REG(DOLBY_CORE1_1_SWAP_CTRL0, (el_41_mode ? (0x3 << 4) : (0x0 << 4)) |
                                                 bl_enable | el_swap_enable << 1 | el_41_mode << 2);
    }
  } else {
    VSYNC_WR_DV_REG(DOLBY_CORE1_SWAP_CTRL0, bl_enable << 0 | el_swap_enable << 1 | el_41_mode << 2); /* enable core1 */
  }

  tv_dovi_setting_update_flag = true;
  return 0;
}

static int dolby_core2_set
  (u32 *p_core2_dm_regs,
   u32 *p_core2_lut,
   int hsize,
   int vsize,
   bool new_blob,
   bool force_dm,
   bool direct_output,
   bool direct_cvm,
   u64 *cvm_upload_counter,
   bool force_reset,
   bool custom_g2l)
{
  int i;
  bool set_lut = false;
  bool reset = false;
  u32 *last_dm = (u32 *)&dovi_setting.dm_reg2;
  u32 bypass_flag = 0;

  if (dolby_vision_on && (dolby_vision_flags & FLAG_DISABE_CORE_SETTING)) return 0;

  if (!dolby_vision_on || force_reset_core2) {
    dolby_core_reset(DOLBY_CORE2A);
    force_reset_core2 = false;
    reset = true;
  }

  if (dolby_vision_on && dolby_vision_core2_on_cnt < DV_CORE2_RECONFIG_CNT) {
    reset = true;
    dolby_vision_core2_on_cnt++;
  }

  if (dolby_vision_flags & FLAG_CERTIFICAION) reset = true;

  if (is_meson_gxm()) {
    if ((first_reseted & 0x1) == 0) {
      first_reseted = (first_reseted | 0x1);
      reset = true;
    }
  } else {
    if (dolby_vision_on_count == 0) reset = true;
  }

  if (force_update_reg & 0x10) set_lut = true;

  if (force_update_reg & 2) reset = true;
  if (force_reset) reset = true;

  if (is_meson_box2()) {
    if (get_vpu_mem_pd_vmod(VPU_DOLBY2) == VPU_MEM_POWER_DOWN || get_dv_mem_power_flag(VPU_DOLBY2) == VPU_MEM_POWER_DOWN)
      dv_mem_power_on(VPU_DOLBY2);
  }

  VSYNC_WR_DV_REG(DOLBY_CORE2A_CLKGATE_CTRL, 0);
  VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL0, 0);

  if (is_meson_box() || is_meson_tm2_stbmode()  || reset) {
    VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL1, ((hsize + g_htotal_add) << 16) | (vsize + ((g_vtiming & 0xff000000)
                                             ? ((g_vtiming >> 24) & 0xff)
                                             : g_vtotal_add) + ((g_vtiming & 0xff0000)
                                             ? ((g_vtiming >> 16) & 0xff)
                                             : g_vsize_add)));
    VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL2, (hsize << 16) | (vsize + ((g_vtiming & 0xff0000)
                                             ? ((g_vtiming >> 16) & 0xff)
                                             : g_vsize_add)));
  }

  VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL3, (g_hwidth << 16) | ((g_vtiming & 0xff00)
                                           ? ((g_vtiming >> 8) & 0xff)
                                           : g_vwidth));

  VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL4, (g_hpotch << 16) | ((g_vtiming & 0xff)
                                           ? (g_vtiming & 0xff)
                                           : g_vpotch));

  if (is_meson_txlx_stbmode())
    VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL5, 0xf8000000);
  else if (is_meson_box2())
    VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL5, 0xa8000000);
  else
    VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL5, 0x0);

  VSYNC_WR_DV_REG(DOLBY_CORE2A_DMA_CTRL, 0x0);
  VSYNC_WR_DV_REG(DOLBY_CORE2A_REG_START + 2, 1);

  if (need_skip_cvm(1)) bypass_flag |= 1 << 0;

  if ((xbmc_dv_vp != 0) && (xbmc_dv_vp_tm > 1)) bypass_flag |= 1 << 0;
  if (direct_output && !direct_cvm) bypass_flag |= BIT(0);

  VSYNC_WR_DV_REG(DOLBY_CORE2A_REG_START + 2, 1);
  VSYNC_WR_DV_REG(DOLBY_CORE2A_REG_START + 1, 2 | bypass_flag);
  VSYNC_WR_DV_REG(DOLBY_CORE2A_REG_START + 1, 2 | bypass_flag);
  /* A direct matrix route may use its matching private graphics curve.
   * Never re-enable native curves in the new basis as an incidental CTRL write.
   */
  VSYNC_WR_DV_REG(DOLBY_CORE2A_CTRL, direct_output && !direct_cvm ? BIT(0) : 0);
  VSYNC_WR_DV_REG(DOLBY_CORE2A_CTRL, direct_output && !direct_cvm ? BIT(0) : 0);

  /* may be set already but .... (from OSMC) TODO: whats at offset 23? */
  p_core2_dm_regs[23] = vsize << 16 | (hsize & 0xffff);

  for (i = 0; i < 24; i++) {
    if (reset || force_dm || p_core2_dm_regs[i] != last_dm[i]) {
      VSYNC_WR_DV_REG(DOLBY_CORE2A_REG_START + 6 + i, p_core2_dm_regs[i]);
      /* Private DM can differ from the deliberately native comparison cache.
       * That does not request a LUT upload on every experimental frame. */
      if (!force_dm) set_lut = true;
    }
  }

  if (new_blob && !set_lut &&
      memcmp(p_core2_lut, &dovi_setting.dm_lut2, sizeof(dovi_setting.dm_lut2)))
    set_lut = true;

  if (stb_core_setting_update_flag & CP_FLAG_CHANGE_TC2)
    set_lut = true;
  else if (stb_core_setting_update_flag & CP_FLAG_CONST_TC2)
    set_lut = false;

  if (new_blob && set_lut && !reset &&
      !memcmp(p_core2_lut, &dovi_setting.dm_lut2, sizeof(dovi_setting.dm_lut2)))
    set_lut = false;

  /* Native TC2 flags/caches describe native tables only. While the private
   * curve or sRGB g_2_l is selected (or being restored), compare against what
   * was actually uploaded; CONST_TC2 must neither suppress a new candidate nor
   * cause an unchanged candidate to be re-uploaded on every video frame.
   */
  if (direct_cvm || dv_direct_hw_cvm_active || custom_g2l || dv_direct_hw_srgb_g2l_active)
    set_lut = !dv_direct_hw_lut_valid ||
      memcmp(p_core2_lut, &dv_direct_hw_lut, sizeof(dv_direct_hw_lut));

  if (unlikely(dv_lut_dbg)) {
    bool lut2_changed = !reset &&
      memcmp(p_core2_lut, &dovi_setting.dm_lut2, sizeof(dovi_setting.dm_lut2));
    if (set_lut)
      dv_lut2_apply++;
    if (lut2_changed && !set_lut)
      dv_lut2_miss++;
  }

  if (debug_dolby & 0x100)
    pr_dolby_dbg("core2a g_potch %x %x, reset %d, set_lut %d, flag %x\n",
                g_hpotch, g_vpotch, reset, set_lut,
                stb_core_setting_update_flag);

  /* core2 metadata program done */

  VSYNC_WR_DV_REG(DOLBY_CORE2A_REG_START + 3, 1);

  if (set_lut || reset || force_set_lut) {

    if (is_meson_gxm() && (dolby_vision_flags & FLAG_CLKGATE_WHEN_LOAD_LUT))
      VSYNC_WR_DV_REG_BITS(DOLBY_CORE2A_CLKGATE_CTRL, 2, 2, 2);

    VSYNC_WR_DV_REG(DOLBY_CORE2A_DMA_CTRL, 0x1401);

    for (i = 0; i < (256 * 5); i += 4) {
      VSYNC_WR_DV_REG(DOLBY_CORE2A_DMA_PORT, p_core2_lut[i + 3]);
      VSYNC_WR_DV_REG(DOLBY_CORE2A_DMA_PORT, p_core2_lut[i + 2]);
      VSYNC_WR_DV_REG(DOLBY_CORE2A_DMA_PORT, p_core2_lut[i + 1]);
      VSYNC_WR_DV_REG(DOLBY_CORE2A_DMA_PORT, p_core2_lut[i]);
    }

    memcpy(&dv_direct_hw_lut, p_core2_lut, sizeof(dv_direct_hw_lut));
    dv_direct_hw_lut_valid = true;
    if (direct_cvm && cvm_upload_counter)
      (*cvm_upload_counter)++;

    /* core2 lookup table program done */

    if (is_meson_gxm() && (dolby_vision_flags & FLAG_CLKGATE_WHEN_LOAD_LUT))
      VSYNC_WR_DV_REG_BITS(DOLBY_CORE2A_CLKGATE_CTRL, 0, 2, 2);

  }
  force_set_lut = false;
  dv_direct_hw_cvm_active = direct_cvm;
  dv_direct_hw_srgb_g2l_active = custom_g2l;

  /* enable core2 */
  VSYNC_WR_DV_REG(DOLBY_CORE2A_SWAP_CTRL0, 1);
  return 0;
}

/* Default-off optical diagnostic: proportional linear RGB from the first LMS
 * component. Submit through the normal Core3 path instead of raw MMIO writes.
 */
static bool dv_core3_test_rgb;
static unsigned int dv_core3_test_rgb_values[3] = {16384, 16384, 16384};

static int dv_core3_test_rgb_set(const char *val, const struct kernel_param *kp)
{
	int ret = param_set_bool(val, kp);

	if (!ret)
		dolby_vision_set_toggle_flag(1);
	return ret;
}

static const struct kernel_param_ops dv_core3_test_rgb_ops = {
	.set = dv_core3_test_rgb_set,
	.get = param_get_bool,
};
module_param_cb(dv_core3_test_rgb, &dv_core3_test_rgb_ops,
		&dv_core3_test_rgb, 0600);
MODULE_PARM_DESC(dv_core3_test_rgb,
	"diag: known Core3 RGB stimulus for DV-as-HDR10, default off");
module_param_array(dv_core3_test_rgb_values, uint, NULL, 0600);
MODULE_PARM_DESC(dv_core3_test_rgb_values,
	"diag: RGB gains in Q16, each clamped to 0..32768 (0..0.5)");

static u32 dv_core3_test_word(u32 index, u32 original, u32 scale, bool enabled)
{
	u32 coeff[3];
	int channel;

	if (!enabled || index < 5 || index > 9 || scale > 15)
		return original;
	for (channel = 0; channel < 3; channel++) {
		u32 gain = min_t(u32, READ_ONCE(dv_core3_test_rgb_values[channel]), 32768);

		coeff[channel] = (((u64)gain << scale) + 32768) >> 16;
	}
	switch (index) {
	case 5:
		return coeff[0];
	case 6:
		return coeff[1] << 16;
	case 7:
		return 0;
	case 8:
		return coeff[2];
	default:
		return original & 0xffff0000;
	}
}

/* Correct the LL algorithm's native RGB output basis for HDR10's BT.2020
 * container. Recompute only when its actual VSVDB changes; no userspace matrix
 * or display-specific constants. Original algorithm results remain untouched.
 */
static DEFINE_SPINLOCK(dv_cp_lock);
static bool dv_hdr10_encoding_enabled = true;
static struct dv_hdr10_encoding_cache dv_hdr10_encoding_cache;
static u8 dv_hdr10_report_target[32];
static s32 dv_hdr10_report_matrix[9];
static u8 dv_hdr10_encoding_seen[32];
static int dv_hdr10_encoding_status;
module_param_named(dv_hdr10_encoding_status, dv_hdr10_encoding_status, int, 0400);
MODULE_PARM_DESC(dv_hdr10_encoding_status,
	"0 bypass, 1 applied, -1 invalid/unsupported VSVDB, -2 coefficient overflow");

static int dv_hdr10_encoding_enable_set(const char *val, const struct kernel_param *kp)
{
	unsigned long flags;
	bool enabled;
	int ret = kstrtobool(val, &enabled);

	if (ret)
		return ret;
	spin_lock_irqsave(&dv_cp_lock, flags);
	dv_hdr10_encoding_enabled = enabled;
	spin_unlock_irqrestore(&dv_cp_lock, flags);
	dolby_vision_set_toggle_flag(1);
	return 0;
}

static int dv_hdr10_encoding_enable_get(char *buf, const struct kernel_param *kp)
{
	return scnprintf(buf, PAGE_SIZE, "%c\n",
		READ_ONCE(dv_hdr10_encoding_enabled) ? 'Y' : 'N');
}

static int dv_hdr10_encoding_config_get(char *buf, const struct kernel_param *kp)
{
	unsigned long flags;
	u8 target[32];
	s32 matrix[9];
	int i, len;

	spin_lock_irqsave(&dv_cp_lock, flags);
	memcpy(target, dv_hdr10_report_target, sizeof(target));
	memcpy(matrix, dv_hdr10_report_matrix, sizeof(matrix));
	spin_unlock_irqrestore(&dv_cp_lock, flags);
	len = scnprintf(buf, PAGE_SIZE, "%*phN", 32, target);
	for (i = 0; i < 9; i++)
		len += scnprintf(buf + len, PAGE_SIZE - len, " %d", matrix[i]);
	return len + scnprintf(buf + len, PAGE_SIZE - len, "\n");
}

static int dv_hdr10_encoding_vsvdb_get(char *buf, const struct kernel_param *kp)
{
	unsigned long flags;
	u8 snapshot[32];

	spin_lock_irqsave(&dv_cp_lock, flags);
	memcpy(snapshot, dv_hdr10_encoding_seen, sizeof(snapshot));
	spin_unlock_irqrestore(&dv_cp_lock, flags);
	return scnprintf(buf, PAGE_SIZE, "%*phN\n", 32, snapshot);
}

static const struct kernel_param_ops dv_hdr10_encoding_enable_ops = {
	.set = dv_hdr10_encoding_enable_set, .get = dv_hdr10_encoding_enable_get,
};
static const struct kernel_param_ops dv_hdr10_encoding_config_ops = {
	.get = dv_hdr10_encoding_config_get,
};
static const struct kernel_param_ops dv_hdr10_encoding_vsvdb_ops = {
	.get = dv_hdr10_encoding_vsvdb_get,
};
module_param_cb(dv_hdr10_encoding, &dv_hdr10_encoding_enable_ops, NULL, 0600);
module_param_cb(dv_hdr10_encoding_config, &dv_hdr10_encoding_config_ops, NULL, 0400);
module_param_cb(dv_hdr10_encoding_vsvdb, &dv_hdr10_encoding_vsvdb_ops, NULL, 0400);
MODULE_PARM_DESC(dv_hdr10_encoding, "Convert DV-as-HDR10 native RGB basis to BT.2020, default on");
MODULE_PARM_DESC(dv_hdr10_encoding_config, "Automatic VSVDB binding and nine signed Q20 coefficients (read only)");

static struct dv_color_profile_req dv_cp_req = {
	.mode = DV_CP_MODE_OFF,
	.enable = 0,
	.gamut = DV_GAMUT_BT709,
	.hdr_dovi5 = 0,
	.wp_x = DV_CP_D65_X,
	.wp_y = DV_CP_D65_Y,
	.sdr_max_nits = 100,
};
static struct dv_color_profile_cache dv_cp_cache;
static u32 dv_cp_gen;

struct dv_l5_picture {
	const struct vframe_s *vf;
	u64 frame_id;
	u32 cookie, epoch;
	u16 width, height;
};

/* Published with the corresponding algorithm result. A sysfs write between
 * parse, Core3 submission and HDMI signalling belongs to the next parse. */
struct dv_cp_frame {
	struct dv_color_profile_req req;
	u32 gen;
	u32 output_generation;
	unsigned int output_mode;
	enum signal_format_enum algo_src_format;
	enum signal_format_enum algo_dst_format;
	bool new_blob;
	bool bl_reshape;
	struct dv_hdr_route hdr_route;
	struct dv_l5_picture l5_picture;
	struct amdv_l5_state_snapshot l5_source;
	bool sdr;
	bool hdr;
	bool l11_valid;
	struct dv5_vsif_parameter_s l11_vsif;
	struct dv5_content_info_s l11_ci;
};
static struct dv_cp_frame new_cp_frame, cur_cp_frame, submitted_cp_frame;
static struct dv_cp_frame core2_cp_frame;
static bool dv_cp_wcg_matrix;
static bool last_sdr_wcg_bt2020;
static u32 last_post_mtx_regs[8];
static bool last_post_mtx_valid;
static bool last_post_mtx_route;
static u32 last_written_dm3[26];
static bool last_written_dm3_valid;
static u32 last_md3[256];

static void dv_core3_submit_metadata(const u32 *words, u32 count, int width, int height,
				      bool scramble, bool reset);

static void dv_core3_metadata_begin(void)
{
	VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 5, 7);
	VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 4, 4);
	VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 4, 2);
	VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 2, 1);
}

static void dv_core3_write_metadata(const u32 *words, u32 count, u32 limit,
				    bool force)
{
	u32 i;

	for (i = 0; i < limit; i++) {
		u32 value = i < count ? words[i] : 0;

		if (force || value != last_md3[i]) {
			VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 0x24 + i, value);
			last_md3[i] = value;
		}
	}
}

static void dv_cp_snapshot_req(struct dv_color_profile_req *out, u32 *gen_out)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_cp_lock, flags);
	*out = dv_cp_req;
	if (gen_out)
		*gen_out = dv_cp_gen;
	spin_unlock_irqrestore(&dv_cp_lock, flags);
}

static const u32 *dv_cp_select_post_matrix(const u32 *dm3_post, bool sdr)
{
	if (!sdr)
		return dm3_post;
	return READ_ONCE(dv_cp_wcg_matrix) ? dv_post_mtx_bt2020_12b :
		dv_post_mtx_bt709_12b;
}

static int xbmc_dv_color_profile_set(const char *val,
				     const struct kernel_param *kp)
{
	struct dv_color_profile_req next;
	char buf[160];
	char *p, *tok;
	unsigned long flags;
	unsigned int value;

	dv_cp_req_reset(&next);
	if (!val || strlcpy(buf, val, sizeof(buf)) >= sizeof(buf))
		return -EINVAL;
	p = strim(buf);
	if (strcmp(p, "off") && strcmp(p, "0")) {
		if (!*p)
			return -EINVAL;
		while ((tok = strsep(&p, " \t")) != NULL) {
			char *key;

			if (!*tok)
				continue;
			key = strsep(&tok, "=");
			if (!tok)
				return -EINVAL;
			if (!strcmp(key, "prim")) {
				int i;

				for (i = 0; i < ARRAY_SIZE(next.prim); i++) {
					char *coord = strsep(&tok, ",");

					if (!coord || kstrtouint(coord, 10, &value) ||
					    value > 10000)
						return -EINVAL;
					next.prim[i] = value;
				}
				if (tok)
					return -EINVAL;
			} else {
				if (kstrtouint(tok, 10, &value))
					return -EINVAL;
				if (!strcmp(key, "mode") && value <= DV_CP_MODE_SDR)
					next.mode = value;
				else if (!strcmp(key, "enable") && value <= 1)
					next.enable = value;
				else if (!strcmp(key, "hdr5") && value <= 1)
					next.hdr_dovi5 = value;
				else if (!strcmp(key, "gamut") && value <= DV_GAMUT_CUSTOM)
					next.gamut = value;
				else if (!strcmp(key, "wpx") && value >= 2000 && value <= 4500)
					next.wp_x = value;
				else if (!strcmp(key, "wpy") && value >= 2000 && value <= 4500)
					next.wp_y = value;
				else if (!strcmp(key, "maxn") && value >= 50 && value <= 10000)
					next.sdr_max_nits = value;
				else
					return -EINVAL;
			}
		}
	}

	spin_lock_irqsave(&dv_cp_lock, flags);
	if (!memcmp(&next, &dv_cp_req, sizeof(next))) {
		spin_unlock_irqrestore(&dv_cp_lock, flags);
		return 0;
	}
	dv_cp_req = next;
	dv_cp_gen++;
	spin_unlock_irqrestore(&dv_cp_lock, flags);

	spin_lock_irqsave(&vsvdb_lock, flags);
	reset_vsvdb_counters();
	spin_unlock_irqrestore(&vsvdb_lock, flags);

	if (dolby_vision_on)
		dolby_vision_set_toggle_flag(1);
	return 0;
}

static int xbmc_dv_color_profile_get(char *buf, const struct kernel_param *kp)
{
	struct dv_color_profile_req r;

	dv_cp_snapshot_req(&r, NULL);
	return scnprintf(buf, PAGE_SIZE,
		"mode=%u enable=%u gamut=%u hdr5=%u wpx=%u wpy=%u maxn=%u prim=%u,%u,%u,%u,%u,%u\n",
		r.mode, r.enable, r.gamut, r.hdr_dovi5, r.wp_x, r.wp_y,
		r.sdr_max_nits, r.prim[0], r.prim[1], r.prim[2],
		r.prim[3], r.prim[4], r.prim[5]);
}

static int dv_color_profile_status_get(char *buf, const struct kernel_param *kp)
{
	unsigned long flags;
	struct dv_color_profile_req r;
	struct dv_color_profile_cache snap;
	u32 gen;
	bool sdr_act, hdr_act, wcg_matrix;
	bool wcg_act = READ_ONCE(last_sdr_wcg_bt2020);
	int len, i;

	spin_lock_irqsave(&dv_cp_lock, flags);
	r = submitted_cp_frame.req;
	gen = submitted_cp_frame.gen;
	sdr_act = submitted_cp_frame.sdr;
	wcg_matrix = dv_cp_wcg_matrix;
	hdr_act = submitted_cp_frame.hdr;
	snap = dv_cp_cache;
	spin_unlock_irqrestore(&dv_cp_lock, flags);

	len = scnprintf(buf, PAGE_SIZE,
		"mode=%u enable=%u status=%d sdr_dovi5=%u hdr_dovi5=%u multi=%u "
		"gamut=%u wp=%u,%u lmax_q18=%u scale=%u post=%s wcg_sdr=%u gen=%u m=",
		r.mode, r.enable, snap.status, sdr_act ? 1 : 0, hdr_act ? 1 : 0,
		amdv_multi_dv_mode ? 1 : 0, r.gamut, r.wp_x, r.wp_y,
		snap.last_lmax_q18, snap.last_scale,
		sdr_act ? (wcg_matrix ? "bt2020" : "bt709") : "dovi",
		wcg_act ? 1 : 0, gen);
	for (i = 0; i < 9; i++)
		len += scnprintf(buf + len, PAGE_SIZE - len, "%s%d",
				 i ? "," : "", snap.eff_mat[i]);
	return len + scnprintf(buf + len, PAGE_SIZE - len, "\n");
}

static const struct kernel_param_ops xbmc_dv_color_profile_ops = {
	.set = xbmc_dv_color_profile_set,
	.get = xbmc_dv_color_profile_get,
};
static const struct kernel_param_ops dv_color_profile_status_ops = {
	.get = dv_color_profile_status_get,
};
module_param_cb(xbmc_dv_color_profile, &xbmc_dv_color_profile_ops, NULL, 0664);
MODULE_PARM_DESC(xbmc_dv_color_profile,
	"Per-mode DV/HDR/SDR color gamut, Bradford white point, and dovi5 SDR profile");
module_param_cb(dv_color_profile_status, &dv_color_profile_status_ops, NULL, 0444);
MODULE_PARM_DESC(dv_color_profile_status,
	"Active DV/HDR/SDR color profile matrix, scale, post-matrix, and WCG status");

static void dv_cp_apply_core3(u32 dm[26], bool hdr10_ll, bool dv_ll_only,
			     const struct dv_cp_frame *frame,
			     const u8 vsvdb[32], u32 size)
{
	const struct dv_color_profile_req *req = &frame->req;
	bool hdr = hdr10_ll || frame->hdr;
	unsigned long flags;
	int hdr_status = 0;

	spin_lock_irqsave(&dv_cp_lock, flags);
	submitted_cp_frame = *frame;
	memcpy(dv_hdr10_encoding_seen, vsvdb, sizeof(dv_hdr10_encoding_seen));
	dv_cp_cache.status = 0;
	dv_cp_cache.last_scale = (dm[9] >> 16) & 15;
	dv_cp_cache.last_lmax_q18 = dm[11];
	memset(dv_cp_cache.eff_mat, 0, sizeof(dv_cp_cache.eff_mat));
	if (hdr && dv_hdr10_encoding_enabled) {
		if (req->enable && req->mode == DV_CP_MODE_HDR) {
			hdr_status = dv_cp_update(&dv_cp_cache, dm, req, vsvdb, size);
			if (hdr_status >= 0) {
				memcpy(dv_hdr10_report_target, vsvdb, sizeof(dv_hdr10_report_target));
				memcpy(dv_hdr10_report_matrix, dv_cp_cache.eff_mat,
				       sizeof(dv_hdr10_report_matrix));
				goto done;
			}
		}
		hdr_status = dv_hdr10_update(&dv_hdr10_encoding_cache, dm, true, true,
					    vsvdb, size);
		memcpy(dv_hdr10_report_target, vsvdb, sizeof(dv_hdr10_report_target));
		memcpy(dv_hdr10_report_matrix, dv_hdr10_encoding_cache.matrix,
		       sizeof(dv_hdr10_report_matrix));
	} else if (frame->sdr || (dv_ll_only && req->enable &&
				  req->mode == DV_CP_MODE_DV && !dv_cp_wp_is_d65(req))) {
		dv_cp_update(&dv_cp_cache, dm, req, vsvdb, size);
	}
done:
	WRITE_ONCE(dv_cp_wcg_matrix, frame->sdr && req->gamut == DV_GAMUT_BT2020 &&
		   dv_cp_cache.status >= 0);
	WRITE_ONCE(dv_hdr10_encoding_status, hdr_status);
	spin_unlock_irqrestore(&dv_cp_lock, flags);
}

bool is_core3_mute_reg(int index)
{
  return (index == 12) ||                  // ipt_scale for ipt (bit depth?)
         (index >= 16 && index <= 17) ||   // rgb2yuv scale for yuv (output_range)
         (index >= 5 && index <= 9);       // lms2rgb coeff for rgb (b2a_coeff)
}

static bool dolby_core3_set
  (u32 md_count,
   u32 *p_core3_dm_regs,
   const u32 *p_core3_md_regs,
   int hsize,
   int vsize,
   int scramble_en,
   u8 pps_state,
   bool force_dm,
   int direct_output_mode,
   bool force_reset)
{
  int i;
  int vsize_hold = 0x10;
  u32 diag_mode = 0;
  u32 cur_dv_mode = dolby_vision_mode;
  u32 *last_dm = (u32 *)&dovi_setting.dm_reg3;
  bool reset = false;
  u32 diag_enable = 0;
  bool reset_post_table = false;
  bool post_matrix;
  bool test_rgb;
  bool hdr10_ll;
  bool sdr_custom = new_cp_frame.sdr;
  bool hdr_custom = new_cp_frame.hdr;
  bool dv_ll_only;
  const u32 *post_mtx_regs;
  u32 output_dm[26];

  if (new_dovi_setting.diagnostic_enable || new_dovi_setting.dovi_ll_enable)
    diag_enable = 1;

  if (dolby_vision_on && (dolby_vision_flags & FLAG_DISABE_CORE_SETTING))
    return false;

  if (!dolby_vision_on || (dolby_vision_flags & FLAG_CERTIFICAION))
    reset = true;

  if (force_update_reg & 4) reset = true;
  if (force_reset) reset = true;

  if (is_meson_gxm()) {
    if ((first_reseted & 0x2) == 0) {
      first_reseted = (first_reseted | 0x2);
      reset = true;
    }
  } else {
    if (dolby_vision_on_count == 0) reset = true;
  }

  if ((cur_dv_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL ||
       cur_dv_mode == DOLBY_VISION_OUTPUT_MODE_IPT) && diag_enable) {

    cur_dv_mode = dv_ll_output_mode & 0xff;

    if (is_meson_box2()) {
      diag_mode = (dolby_vision_ll_policy == DOLBY_VISION_LL_YUV422) ? 0x20 : 3;
    } else {
      diag_mode = 3;
    }
  }

  post_matrix = (new_dovi_setting.dovi_ll_enable && !new_dovi_setting.diagnostic_enable) ||
                sdr_custom || hdr_custom ||
                cur_dv_mode == DOLBY_VISION_OUTPUT_MODE_HDR10 ||
                cur_dv_mode == DOLBY_VISION_OUTPUT_MODE_SDR10 ||
                cur_dv_mode == DOLBY_VISION_OUTPUT_MODE_SDR8;
  /* RGB diagnostic uses the HDR core mode but bypasses RGB-to-YUV. */
  if (is_meson_box2() && new_dovi_setting.diagnostic_enable)
    post_matrix = false;
  dv_core_output_post_matrix = post_matrix;

  if (dolby_vision_on && (last_post_mtx_route != post_matrix ||
                          last_dolby_vision_ll_policy != dolby_vision_ll_policy ||
                          new_dovi_setting.mode_changed ||
                          new_dovi_setting.vsvdb_changed ||
                          (is_meson_box2() &&
                           (new_dovi_setting.diagnostic_enable != dovi_setting.diagnostic_enable ||
                            new_dovi_setting.dovi_ll_enable != dovi_setting.dovi_ll_enable)) ||
                          pps_state)) {

    last_dolby_vision_ll_policy = dolby_vision_ll_policy;
    last_post_mtx_route = post_matrix;
    new_dovi_setting.vsvdb_changed = 0;
    new_dovi_setting.mode_changed = 0;

    /* TODO: verify 962e case */
    if (is_meson_box() || is_meson_tm2_stbmode() || is_meson_sc2()) {

      if (post_matrix) {
        VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 3, 6, 2);  /* post matrix */
        VSYNC_WR_DV_REG_BITS(VPP_MATRIX_CTRL, 1, 0, 1); /* post matrix */
      } else {
        VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 6, 2);  /* post matrix */
        VSYNC_WR_DV_REG_BITS(VPP_MATRIX_CTRL, 0, 0, 1); /* post matrix */
      }

    } else if (is_meson_txlx_stbmode()) {

      if (pps_state == 2) {
        VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 0, 1); /* skip pps/dither/cm */
        VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, 0x08000800);
      } else if (pps_state == 1) {
        VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 0, 1); /* enable pps/dither/cm */
        VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, 0x20002000);
      }

      if (new_dovi_setting.dovi_ll_enable && new_dovi_setting.diagnostic_enable == 0) {
        /*bypass gainoff to vks */
        /*enable wn tp vks*/
        VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 2, 1);
        VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 1, 1);
        VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, 0x8000800);
        VSYNC_WR_DV_REG_BITS(VPP_MATRIX_CTRL, 1, 0, 1); /* post matrix */
      } else {
        /* bypass wm tp vks*/
        VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 2, 1);
        VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 1, 1);
        VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, 0x20002000);
        VSYNC_WR_DV_REG_BITS(VPP_MATRIX_CTRL, 0, 0, 1);
      }
    }
    reset_post_table = true;
  }

  if (dolby_vision_on && is_meson_box2())
    dv_box2_output_precision(dolby_vision_mode, false);

  hdr10_ll = new_dovi_setting.dovi_ll_enable && !new_dovi_setting.diagnostic_enable &&
    READ_ONCE(xbmc_dv_hdr10_for_dv_ll) && cur_dv_mode == DOLBY_VISION_OUTPUT_MODE_HDR10;
  dv_ll_only = new_dovi_setting.dovi_ll_enable && !new_dovi_setting.diagnostic_enable &&
    !hdr10_ll && !sdr_custom && !hdr_custom;
  test_rgb = READ_ONCE(dv_core3_test_rgb) && hdr10_ll;
  for (i = 0; i < 26; i++)
    output_dm[i] = dv_core3_test_word(i, p_core3_dm_regs[i],
      (p_core3_dm_regs[9] >> 16) & 0xf, test_rgb);
  dv_cp_apply_core3(output_dm, hdr10_ll, dv_ll_only, &new_cp_frame,
                    new_dovi_setting.vsvdb_tbl, new_dovi_setting.vsvdb_len);

  post_mtx_regs = dv_cp_select_post_matrix(&p_core3_dm_regs[18], sdr_custom);
  if (post_matrix && !new_dovi_setting.diagnostic_enable &&
      dolby_vision_on &&
      (!last_post_mtx_valid || reset_post_table || reset ||
       memcmp(post_mtx_regs, last_post_mtx_regs, 32))) {
    enable_rgb_to_yuv_matrix_for_dvll(1, (u32 *)post_mtx_regs, 12);
    memcpy(last_post_mtx_regs, post_mtx_regs, 32);
    last_post_mtx_valid = true;
  }

  if (is_meson_box2()) {
    if (get_vpu_mem_pd_vmod(VPU_DOLBY_CORE3) == VPU_MEM_POWER_DOWN ||
        get_dv_mem_power_flag(VPU_DOLBY_CORE3) == VPU_MEM_POWER_DOWN)
      dv_mem_power_on(VPU_DOLBY_CORE3);
  }

  VSYNC_WR_DV_REG(DOLBY_CORE3_CLKGATE_CTRL, 0);
  VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL1, ((hsize + htotal_add) << 16) | (vsize + vtotal_add + vsize_add + vsize_hold * 2));
  VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL2, (hsize << 16) | (vsize + vsize_add));
  VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL3, (0x80 << 16) | vsize_hold);
  VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL4, (0x04 << 16) | vsize_hold);
  VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL5, 0x0000);

  if (cur_dv_mode != DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL)
    VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL6, 0);
  else
    VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL6, 0x10000000);  /* swap UV */

  dv_core3_metadata_begin();

  /* Control Register, address 0x04 2:0 RW */
  /* Output_operating mode*/
  /*   00- IPT 12 bit 444 bypass Dolby Vision output*/
  /*   01- IPT 12 bit tunnelled over RGB 8 bit 444, dolby vision output*/
  /*   02- HDR10 output, RGB 10 bit 444 PQ*/
  /*   03- Deep color SDR, RGB 10 bit 444 Gamma*/
  /*   04- SDR, RGB 8 bit 444 Gamma*/
  if (!new_cp_frame.new_blob && (xbmc_dv_vp != 0) && (xbmc_dv_vp_tm > 4))
  {
    dv_core_output_register_mode = 0;
    VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 1, 0x00);
    VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 1, 0x00);
  }
  else
  {
    u32 core3_out_mode = cur_dv_mode;

    if (direct_output_mode >= 0)
      core3_out_mode = direct_output_mode;
    else if (sdr_custom)
      core3_out_mode = DOLBY_VISION_OUTPUT_MODE_SDR10;
    else if (hdr_custom)
      core3_out_mode = DOLBY_VISION_OUTPUT_MODE_HDR10;
    else if (new_cp_frame.new_blob &&
        dolby_vision_ll_policy == DOLBY_VISION_LL_DISABLE &&
        (cur_dv_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL ||
         cur_dv_mode == DOLBY_VISION_OUTPUT_MODE_IPT))
      core3_out_mode = DOLBY_CORE3_OUT_MODE_YCC_TUNNEL;

    dv_core_output_register_mode = core3_out_mode & 7;
    VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 1, core3_out_mode);
    VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 1, core3_out_mode);
  }

  /* for delay */

  /* from addr 0x06 to 0x1F - Colour Space conversion metadata? */
  for (i = 0; i < 26; i++) {
    if (reset || force_dm || !last_written_dm3_valid ||
        output_dm[i] != last_written_dm3[i] ||
        p_core3_dm_regs[i] != last_dm[i] || is_core3_mute_reg(i)) {
      if ((dolby_vision_flags & FLAG_MUTE) && is_core3_mute_reg(i))
        VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 0x6 + i, 0);
      else
        VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 0x6 + i, output_dm[i]);
      last_written_dm3[i] = output_dm[i];
    }
  }
  last_written_dm3_valid = true;

  /* from addr 0x24 to 0xA4 [padded size] or 0xF0 [max size] - RPU Metadata - only done for IPT Tunnel */
  dv_core3_submit_metadata(p_core3_md_regs, md_count, hsize, vsize, scramble_en, reset);

  /* core3 metadata program done */

  VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 3, 1);

  VSYNC_WR_DV_REG(DOLBY_CORE3_DIAG_CTRL, diag_mode);

  if ((dolby_vision_flags & FLAG_CERTIFICAION) && !(dolby_vision_flags & FLAG_DISABLE_CRC))
    VSYNC_WR_DV_REG(DOLBY_CORE3_CRC_CTRL, 1);

  /* enable core3 */
  VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL0, 1);

  return true;
}

// Used externally
void update_graphic_width_height(unsigned int width,
                                 unsigned int height)
{
  new_osd_graphic_width = width;
  new_osd_graphic_height = height;
}

void update_graphic_status(void)
{
  osd_update = true;
  if (debug_dolby & 2) pr_dolby_dbg("osd update, need toggle\n");
}

static int is_graphic_changed(void)
{
  int ret = 0;

  if (is_graphics_output_off()) {
    if (!is_osd_off) {
      if (debug_dolby & 2) pr_dolby_dbg("osd off\n");
      is_osd_off = true;
      ret |= 1;
    }
  } else if (is_osd_off) {
    /* force reset core2 when osd off->on */
    force_reset_core2 = true;
    if (debug_dolby & 2) pr_dolby_dbg("osd on\n");
    is_osd_off = false;
    ret |= 2;
  }

  if (osd_graphic_width != new_osd_graphic_width ||
      osd_graphic_height != new_osd_graphic_height) {

    if (debug_dolby & 2)
      pr_dolby_dbg("osd changed %d %d-%d %d\n",
                osd_graphic_width, osd_graphic_height,
                new_osd_graphic_width, new_osd_graphic_height);

    /* TODO: g12/tm2/sc2/t7 osd pps is after dolby core2, but */
    /* sometimes osd do crop,should monitor osd size change */
    if (!is_osd_off /*&& !is_meson_tm2() && !is_meson_sc2()*/) {
      osd_graphic_width = new_osd_graphic_width;
      osd_graphic_height = new_osd_graphic_height;
      ret |= 2;
    }
  }

  if (old_dolby_vision_graphic_max != dolby_vision_graphic_max) {

    if (debug_dolby & 2)
     pr_dolby_dbg("graphic max changed %d-%d\n", old_dolby_vision_graphic_max, dolby_vision_graphic_max);

    if (!is_osd_off) {
      old_dolby_vision_graphic_max = dolby_vision_graphic_max;
      ret |= 2;
      force_set_lut = true;
    }
  }

  if (old_xbmc_osd_g2l_srgb != READ_ONCE(xbmc_osd_g2l_srgb)) {
    if (debug_dolby & 2)
      pr_dolby_dbg("osd g2l srgb changed %d-%d\n",
                   old_xbmc_osd_g2l_srgb, READ_ONCE(xbmc_osd_g2l_srgb));
    if (!is_osd_off) {
      old_xbmc_osd_g2l_srgb = READ_ONCE(xbmc_osd_g2l_srgb);
      ret |= 2;
      force_set_lut = true;
    }
  }

  return ret;
}

static int cur_mute_type;
static char mute_type_str[4][4] = {
  "NON",
  "YUV",
  "RGB",
  "IPT"
};

int get_mute_type(void)
{
  if (dolby_vision_ll_policy == DOLBY_VISION_LL_RGB444)
    return MUTE_TYPE_RGB;
  else if ((dolby_vision_ll_policy == DOLBY_VISION_LL_YUV422) ||
           (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_SDR8) ||
           (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_SDR10) ||
           (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_HDR10))
    return MUTE_TYPE_YUV;
  else if ((dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_IPT) ||
           (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL))
    return MUTE_TYPE_IPT;
  else
    return MUTE_TYPE_NONE;
}

static inline int prepare_dv_meta
	(struct md_reg_ipcore3 *out,
	const unsigned char *p_md, const int size)
{
	int i, shift;
	u32 value;
	const unsigned char *p;
	u32 *p_out;

	/* calculate md size in double word */
	out->size = 1 + (size - 1 + 3) / 4;

	/* write metadata into register structure*/
	p = p_md;
	p_out = out->raw_metadata;
	*p_out++ = (size << 8) | p[0];
	shift = 0; value = 0;
	for (i = 1; i < size; i++) {
		value = value | ((u32)p[i] << shift);
		shift += 8;
		if (shift == 32) {
			*p_out++ = value;
			shift = 0; value = 0;
		}
	}
	if (shift != 0)
		*p_out++ = value;

	return out->size;
}

#define CORE_META_LENGTH 512

static size_t dv_unpack_core3_meta(u8 *metadata, size_t capacity, const u32 *words, u32 count)
{
	size_t byte_size, i;

	if (!count)
		return 0;
	/* The first word carries one payload byte; later words carry four. */
	byte_size = (words[0] & 0xffff00) >> 8;
	if (!byte_size || byte_size > capacity ||
	    1 + (byte_size - 1 + 3) / 4 > count)
		return 0;

	metadata[0] = words[0] & 0xff;
	for (i = 1; i < byte_size; i++)
		metadata[i] = words[1 + (i - 1) / 4] >> (((i - 1) % 4) * 8);
	return byte_size;
}

static size_t reverse_dv_meta(u8 *metadata, const struct md_reg_ipcore3 *in)
{
	size_t size = 0;

	if (metadata && in && in->size <= ARRAY_SIZE(in->raw_metadata))
		size = dv_unpack_core3_meta(metadata, CORE_META_LENGTH, in->raw_metadata, in->size);
	if (!size)
		pr_err("reverse_dv_meta: Invalid metadata size\n");
	return size;
}

#define ETSI_META_OFFSET 71
#define DV_L5_BYTES 8

struct dv_l5_core3_cache {
	struct dv_l5_picture picture;
	struct dv_hdr_route route;
	struct amdv_l5_state_snapshot state;
	size_t size, offset;
	u8 payload[DV_CORE3_META_BYTES];
	u8 unmasked[DV_L5_BYTES];
	bool allow_l5;
	bool scene_queued;
};

/* Accessed with dv_output_lock -> dv_l1_cache_lock held. */
static struct dv_l5_core3_cache dv_l5_core3;
static struct md_reg_ipcore3 dv_l5_packed_md;
static struct dv_l5_picture dv_l5_displayed;
static u32 dv_l5_sample_seq, dv_l5_display_seq, dv_l5_display_generation;
/* Set by the unmanaged handoff under dv_output_lock. */
static struct dv_l5_picture dv_l5_bypass_fallback;

static size_t dv_l5_offset(const u8 *payload, size_t size)
{
	size_t cursor = ETSI_META_OFFSET, offset = 0;
	u8 count;

	if (!payload || size < ETSI_META_OFFSET)
		return 0;
	for (count = payload[ETSI_META_OFFSET - 1]; count; count--) {
		u32 len;

		if (size - cursor < 5)
			return 0;
		len = get_unaligned_be32(payload + cursor);
		if (len > size - cursor - 5)
			return 0;
		if (payload[cursor + 4] == 5) {
			if (offset || len != DV_L5_BYTES)
				return 0;
			offset = cursor + 5;
		}
		cursor += 5 + len;
	}
	return cursor == size ? offset : 0;
}

static void dv_l5_read_edges(const u8 *payload, u16 edges[4])
{
	int i;

	for (i = 0; i < 4; i++)
		edges[i] = get_unaligned_be16(payload + 2 * i);
}

static struct dv_l5_picture dv_l5_picture_from_vf(const struct vframe_s *vf)
{
	struct dv_l5_picture picture = {};

	if (vf && !vf->frame_dirty &&
	    !(vf->flag & (VFRAME_FLAG_DROP_FRAME | VFRAME_FLAG_FAKE_FRAME))) {
		bool compressed = vf->type & VIDTYPE_COMPRESS;

		picture.vf = vf;
		picture.frame_id = vf->hdr_frame_id;
		picture.cookie = vf->hdr_session_cookie;
		picture.epoch = vf->hdr_session_epoch;
		picture.width = min_t(u32, compressed ? vf->compWidth : vf->width, U16_MAX);
		picture.height = min_t(u32, compressed ? vf->compHeight : vf->height, U16_MAX);
	}
	return picture;
}

static bool dv_l5_same_picture(const struct dv_l5_picture *a,
			       const struct dv_l5_picture *b)
{
	return a->vf == b->vf && a->frame_id == b->frame_id &&
		a->cookie == b->cookie && a->epoch == b->epoch;
}

static u8 dv_l5_origin(bool dv_output, bool native_dv, bool hdr10_synth,
			u8 dynamic_synth, bool fallback)
{
	if (fallback)
		return AMDV_L5_ORIGIN_FALLBACK;
	if (dv_output) {
		if (hdr10_synth)
			return AMDV_L5_ORIGIN_SYNTH_HDR10;
		switch (dynamic_synth) {
		case AMDV_META_SRC_HDR10PLUS_VS10:
			return AMDV_L5_ORIGIN_SYNTH_HDR10PLUS;
		case AMDV_META_SRC_VIVID_PQ_VS10:
			return AMDV_L5_ORIGIN_SYNTH_VIVID_PQ;
		case AMDV_META_SRC_VIVID_HLG_VS10:
			return AMDV_L5_ORIGIN_SYNTH_VIVID_HLG;
		}
		if (native_dv)
			return AMDV_L5_ORIGIN_NATIVE_DV;
	}
	return AMDV_L5_ORIGIN_LEGACY_VS10;
}

static bool dv_l5_eligible(u8 origin)
{
	return origin >= AMDV_L5_ORIGIN_NATIVE_DV && origin <= AMDV_L5_ORIGIN_SYNTH_VIVID_HLG;
}

static void dv_l5_set_source(struct dv_cp_frame *profile, const struct vframe_s *vf,
			     u8 origin, const struct dv_hdr10_l1_rpu_params *synth,
			     const u8 *payload, size_t size)
{
	struct amdv_l5_state_snapshot *state = &profile->l5_source;
	size_t offset;

	profile->l5_picture = dv_l5_picture_from_vf(vf);
	if (!profile->l5_picture.vf)
		return;

	state->origin = origin;
	state->session_cookie = profile->l5_picture.cookie;
	state->session_epoch = profile->l5_picture.epoch;
	state->src_width = profile->l5_picture.width;
	state->src_height = profile->l5_picture.height;
	if (!state->src_width || !state->src_height || !dv_l5_eligible(origin))
		return;

	if (synth) {
		state->src_l5[0] = synth->active_left;
		state->src_l5[1] = synth->active_right;
		state->src_l5[2] = synth->active_top;
		state->src_l5[3] = synth->active_bottom;
	} else {
		offset = dv_l5_offset(payload, size);
		if (!offset)
			return;
		dv_l5_read_edges(payload + offset, state->src_l5);
	}
	state->flags |= AMDV_L5_F_HAS_SRC_L5;
}

static bool dv_l5_want_allow(void)
{
	return READ_ONCE(xbmc_meta_level_5) &&
		!(READ_ONCE(xbmc_meta_level_5_osd_st) && READ_ONCE(dolby_vision_xbmc_osd)) &&
		!(READ_ONCE(xbmc_meta_level_5_subs_st) && READ_ONCE(dolby_vision_subtitles));
}

static u32 dv_l5_next_sample(void)
{
	if (!++dv_l5_sample_seq)
		++dv_l5_sample_seq;
	return dv_l5_sample_seq;
}

static void dv_l5_pack_mask(struct dv_l5_core3_cache *cache, const u32 *words, bool allow)
{
	u8 *l5 = cache->payload + cache->offset;
	size_t tail = (cache->size - 1 + 3) / 4;
	u32 shift = ((cache->size - 1) % 4) * 8;
	u32 padding = shift ? words[tail] & (~0U << shift) : 0;
	u32 header = words[0] & 0xff000000;

	if (allow)
		memcpy(l5, cache->unmasked, sizeof(cache->unmasked));
	else
		memset(l5, 0, sizeof(cache->unmasked));
	prepare_dv_meta(&dv_l5_packed_md, cache->payload, cache->size);
	/* Preserve the register bits outside the declared ETSI payload. */
	dv_l5_packed_md.raw_metadata[0] |= header;
	dv_l5_packed_md.raw_metadata[tail] |= padding;
	cache->allow_l5 = allow;
}

/* The caller passes the final Core 3 words, including either private YCC submission. */
static const u32 *dv_l5_cache_core3(const u32 *words, u32 count,
				   int width, int height, bool scramble)
{
	struct dv_l5_core3_cache *cache = &dv_l5_core3;
	struct amdv_l5_state_snapshot *state = &cache->state;
	const u32 *output = words;

	cache->picture = new_cp_frame.l5_picture;
	cache->route = new_cp_frame.hdr_route;
	*state = new_cp_frame.l5_source;
	state->output_generation = new_cp_frame.output_generation;
	state->sample_seq = dv_l5_next_sample();
	state->out_width = width;
	state->out_height = height;
	cache->size = 0;
	cache->offset = 0;
	cache->allow_l5 = true;
	cache->scene_queued = false;
	if (!scramble || count > DV_CORE3_MD_MAX_WORDS)
		return words;

#ifdef FORCE_HDMI_META
	if (count > 20 && words[20] == 0x5140a3e) {
		memcpy(dv_l5_packed_md.raw_metadata, words, count * sizeof(*words));
		dv_l5_packed_md.raw_metadata[20] = 0x5140a80;
		output = dv_l5_packed_md.raw_metadata;
	}
#endif
	cache->size = dv_unpack_core3_meta(cache->payload, sizeof(cache->payload), output, count);
	cache->offset = dv_l5_offset(cache->payload, cache->size);
	if (!cache->offset)
		return output;

	cache->scene_queued = cache->payload[1] != 0;
	memcpy(cache->unmasked, cache->payload + cache->offset, sizeof(cache->unmasked));
	if (!dv_l5_eligible(state->origin))
		return output;

	dv_l5_read_edges(cache->unmasked, state->out_l5);
	if (!width || !height || is_dv_ll() || new_dovi_setting.dovi_ll_enable ||
	    new_dovi_setting.diagnostic_enable || dv_hdr_uses_hdr10_over_ipt(&cache->route) ||
	    (dv_core_output_register_mode != DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL &&
	     dv_core_output_register_mode != DOLBY_CORE3_OUT_MODE_YCC_TUNNEL))
		return output;

	state->flags |= AMDV_L5_F_TUNNEL_L5;
	if (dv_l5_want_allow())
		return output;

	dv_l5_pack_mask(cache, output, false);
	if (output != dv_l5_packed_md.raw_metadata && count > dv_l5_packed_md.size)
		memcpy(dv_l5_packed_md.raw_metadata + dv_l5_packed_md.size,
		       output + dv_l5_packed_md.size,
		       (count - dv_l5_packed_md.size) * sizeof(*words));
	return dv_l5_packed_md.raw_metadata;
}

static void dv_core3_submit_metadata(const u32 *words, u32 count, int width, int height,
				      bool scramble, bool reset)
{
	words = dv_l5_cache_core3(words, count, width, height, scramble);
	if (!scramble)
		return;
	if (count > DV_CORE3_MD_MAX_WORDS) {
		pr_dolby_error("core3 metadata size %u > %u !\n", count, DV_CORE3_MD_MAX_WORDS);
		return;
	}
	dv_core3_write_metadata(words, count, max(count, MAX_CORE3_MD_SIZE + 1U),
				!dv_core3_md_dedup || reset);
}

static bool dv_l5_core_matches_display(void)
{
	const struct dv_l5_core3_cache *cache = &dv_l5_core3;

	return dolby_vision_enable && dolby_vision_on &&
		dolby_vision_core1_on && dovi_setting_video_flag &&
		dv_core_output_generation == dv_output_generation &&
		cache->state.output_generation == dv_core_output_generation &&
		dv_core_output_mode == dolby_vision_mode &&
		dv_l5_same_picture(&cache->picture, &dv_l5_displayed) &&
		dv_l5_same_picture(&cache->picture, &cur_cp_frame.l5_picture) &&
		dv_hdr_route_equal(&cache->route, &cur_cp_frame.hdr_route);
}

static bool dv_l5_packet_matches_core(void)
{
	const struct dv_hdr_route *route = &dv_l5_core3.route;

	return dv_packet_output_generation == dv_core_output_generation &&
		(!route->generation ||
		 (dv_hdr_route_equal(route, &dv_hdr_packet_route) &&
		  !dv_hdr_wire_needs_commit(route)));
}

static void dv_l5_update_display(const struct dv_l5_picture *picture)
{
	if (!dv_l5_same_picture(picture, &dv_l5_displayed) ||
	    dv_l5_display_generation != dv_output_generation) {
		dv_l5_displayed = *picture;
		dv_l5_display_generation = dv_output_generation;
		dv_l5_display_seq = dv_l5_next_sample();
	}
}

/* Both locks are held. The cached payload is the only mutable metadata here. */
static void dv_l5_reapply(bool allow)
{
	struct dv_l5_core3_cache *cache = &dv_l5_core3;

	if (!dv_l5_displayed.frame_id ||
	    dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL || is_dv_ll() ||
	    (dolby_vision_flags & (FLAG_DISABE_CORE_SETTING | FLAG_CERTIFICAION)) ||
	    !dv_l5_eligible(cache->state.origin) || !(cache->state.flags & AMDV_L5_F_TUNNEL_L5) ||
	    allow == cache->allow_l5 || !dv_l5_core_matches_display() ||
	    !dv_l5_packet_matches_core())
		return;

	cache->payload[1] = 0; /* The original submission already sent scene_refresh. */
	dv_l5_pack_mask(cache, last_md3, allow);
	dv_core3_metadata_begin();
	dv_core3_write_metadata(dv_l5_packed_md.raw_metadata, dv_l5_packed_md.size,
				dv_l5_packed_md.size, false);
	VSYNC_WR_DV_REG(DOLBY_CORE3_REG_START + 3, 1);
	VSYNC_WR_DV_REG(DOLBY_CORE3_SWAP_CTRL0, 1);
}

void dolby_vision_reapply_l5_on_vs(struct vframe_s *disp_vf)
{
	struct dv_l5_picture picture = dv_l5_picture_from_vf(disp_vf);
	unsigned long flags;

	spin_lock_irqsave(&dv_output_lock, flags);
	spin_lock(&dv_l1_cache_lock);
	if (!get_video_enabled() || dv_hdr_frame_stale(disp_vf))
		picture = (struct dv_l5_picture){};
	dv_l5_update_display(&picture);
	/* A full submission in this VSYNC still has its scene flag in the RDMA batch. */
	if (picture.vf && !dv_l5_core3.scene_queued)
		dv_l5_reapply(dv_l5_want_allow());
	dv_l5_core3.scene_queued = false;
	spin_unlock(&dv_l1_cache_lock);
	spin_unlock_irqrestore(&dv_output_lock, flags);
}
EXPORT_SYMBOL(dolby_vision_reapply_l5_on_vs);

static void dv_l5_snapshot_locked(struct amdv_l5_state_snapshot *state)
{
	const struct dv_l5_picture *picture = &dv_l5_displayed;
	const struct dv_hdr_route *route = &dv_hdr_applied_route;
	bool displayed = picture->vf && get_video_enabled();
	bool stale;

	spin_lock(&dv_hdr_lock);
	stale = dv_hdr_picture_stale_locked(picture->cookie, picture->epoch);
	if (displayed && !stale && dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS &&
	    !dolby_vision_on && !dolby_vision_core1_on &&
	    dv_l5_display_generation == dv_output_generation) {
		bool native = route->generation && route->mode == AMDV_TARGET_ORIGINAL &&
			route->output_generation == dv_output_generation &&
			route->cookie == picture->cookie && route->epoch == picture->epoch &&
			route->frame_id == picture->frame_id;

		if (native || !dv_hdr_policy_for_session(picture->cookie, picture->epoch)) {
			bool fallback = native ? route->fallback :
				dv_l5_same_picture(picture, &dv_l5_bypass_fallback);

			state->flags = AMDV_L5_F_COMMITTED;
			state->origin = fallback ?
				AMDV_L5_ORIGIN_FALLBACK : AMDV_L5_ORIGIN_PASSTHROUGH;
			state->sample_seq = dv_l5_display_seq;
			state->session_cookie = picture->cookie;
			state->session_epoch = picture->epoch;
			state->src_width = picture->width;
			state->src_height = picture->height;
		}
	}
	spin_unlock(&dv_hdr_lock);

	if (displayed && !stale && dv_l5_core_matches_display()) {
		const struct amdv_l5_state_snapshot *core = &dv_l5_core3.state;

		if (dv_l5_packet_matches_core()) {
			*state = *core;
			state->flags |= AMDV_L5_F_COMMITTED;
		} else if (dv_l5_eligible(core->origin)) {
			/* Core 3 identifies the route and session while its packet is pending. */
			state->flags = (core->flags & AMDV_L5_F_TUNNEL_L5) | AMDV_L5_F_TRANSIENT;
			state->origin = core->origin;
			state->session_cookie = core->session_cookie;
			state->session_epoch = core->session_epoch;
		}
		if (is_dv_ll())
			state->flags &= ~AMDV_L5_F_TUNNEL_L5;
	}
	state->version = AMDV_L5_STATE_VERSION;
	state->struct_size = sizeof(*state);
	state->output_generation = dv_output_generation;
}

/* Owned by the video sink's primary vsync path through control_path(). */
static u8 sdr_boost_md_buf[MD_BUF_SIZE];

static u16 dv_rpu_level6_max_cll(const u8 *md, size_t size)
{
	const u8 *block;
	u8 count;

	if (size < ETSI_META_OFFSET || size > MD_BUF_SIZE)
		return 0;

	block = md + ETSI_META_OFFSET;
	size -= ETSI_META_OFFSET;
	for (count = md[ETSI_META_OFFSET - 1]; count && size >= 5; count--) {
		size_t payload_size = get_unaligned_be32(block);

		if (payload_size > size - 5)
			break;
		/* Level 6 stores max mastering, min mastering, MaxCLL and MaxFALL. */
		if (block[4] == 6 && payload_size == 8)
			return get_unaligned_be16(block + 9);

		block += payload_size + 5;
		size -= payload_size + 5;
	}

	return 0;
}

static int dv_sdr_cap_l3_offset(u8 *field, u16 l1_pq, int limit)
{
	u16 offset = min_t(u16, get_unaligned_be16(field),
			   (limit + 4096 - l1_pq) / 2);

	put_unaligned_be16(offset, field);
	return l1_pq + 2 * offset - 4096;
}

static bool dv_sdr_boost_new_md(u8 *md, size_t size, u16 cap_pq)
{
	u8 *l1 = NULL, *l3 = NULL;
	u8 *block;
	size_t remaining;
	u16 min_pq, avg_pq, max_pq;
	u8 count;

	if (size < ETSI_META_OFFSET)
		return false;
	block = md + ETSI_META_OFFSET;
	remaining = size - ETSI_META_OFFSET;

	/* Validate the complete extension layout before modifying any field. */
	for (count = md[ETSI_META_OFFSET - 1]; count; count--) {
		size_t payload_size;
		u8 **level;

		if (remaining < 5)
			return false;
		payload_size = get_unaligned_be32(block);
		if (payload_size > remaining - 5)
			return false;
		if (block[4] == 1 || block[4] == 3) {
			level = block[4] == 1 ? &l1 : &l3;
			if (*level || payload_size != 6 ||
			    get_unaligned_be16(block + 5) > 4095 ||
			    get_unaligned_be16(block + 7) > 4095 ||
			    get_unaligned_be16(block + 9) > 4095)
				return false;
			*level = block + 5;
		}
		block += payload_size + 5;
		remaining -= payload_size + 5;
	}
	if (remaining || (l3 && !l1))
		return false;

	if (get_unaligned_be16(md + 66) > cap_pq)
		put_unaligned_be16(cap_pq, md + 66);
	if (!l1)
		return true;

	max_pq = min(cap_pq, get_unaligned_be16(l1 + 2));
	avg_pq = min(max_pq, get_unaligned_be16(l1 + 4));
	min_pq = min(avg_pq, get_unaligned_be16(l1));
	put_unaligned_be16(max_pq, l1 + 2);
	put_unaligned_be16(avg_pq, l1 + 4);
	put_unaligned_be16(min_pq, l1);
	if (l3) {
		int effective_max, effective_avg;

		/* Lower the offsets only when the effective cap or order requires it. */
		effective_max = dv_sdr_cap_l3_offset(l3 + 2, max_pq, cap_pq);
		effective_avg = dv_sdr_cap_l3_offset(l3 + 4, avg_pq, effective_max);
		dv_sdr_cap_l3_offset(l3, min_pq, effective_avg);
	}

	return true;
}

static void dv_source_meta_dtm(u8 *md, size_t size, bool sdr)
{
	u8 *block = md + ETSI_META_OFFSET;
	size_t remaining = size - ETSI_META_OFFSET;
	u16 source_max_pq = get_unaligned_be16(md + 66);
	u8 count = 0;

	/* Preserve the legacy blob's L1 floor and extension-count policy. */
	while (remaining >= 5) {
		size_t payload_size = get_unaligned_be32(block);
		u8 level = block[4];

		if (payload_size > remaining - 5) {
			pr_err("source_meta_dtm - invalid metadata: Level size exceeds remaining input\n");
			break;
		}
		if (level == 1 && payload_size >= 4) {
			if (!sdr || source_max_pq > 3079 ||
			    get_unaligned_be16(block + 7) > source_max_pq) {
				if (get_unaligned_be16(block + 5) < 17)
					put_unaligned_be16(17, block + 5);
				count++;
			}
		} else if (level >= 1 && !sdr) {
			count++;
		}
		block += payload_size + 5;
		remaining -= payload_size + 5;
	}
	md[ETSI_META_OFFSET - 1] = count;
}

static bool dv_sdr_boost_old_md(u8 *md, size_t size, u16 cap_pq,
			       bool legacy_ll, bool sdr)
{
	bool capped = cap_pq && get_unaligned_be16(md + 66) > cap_pq;

	if (capped)
		put_unaligned_be16(cap_pq, md + 66);
	if ((legacy_ll || capped) && size > ETSI_META_OFFSET)
		dv_source_meta_dtm(md, size, sdr);
	return capped || legacy_ll;
}

static u32 dv_sdr_boost_max_cll(const u8 *md, size_t size,
			       const struct vframe_s *vf, bool synthesized)
{
	u32 max_cll = dv_rpu_level6_max_cll(md, size);

	if (max_cll)
		return max_cll;
	if (vf && vf->prop.master_display_colour.content_light_level.present_flag) {
		max_cll = vf->prop.master_display_colour.content_light_level.max_content;
		if (max_cll >= 100 && max_cll <= 10000)
			return max_cll;
	}
	if (!synthesized) {
		max_cll = READ_ONCE(xbmc_dv_md_level_6_max_cll);
		if (max_cll)
			return max_cll;
	}
	return READ_ONCE(xbmc_dv_hdr10_max_cll);
}

#define LEVEL_5_LENGTH 13
#define LEVEL_5_DATA         \
  "\x00\x00\x00\x08"  /* size  */ \
  "\x05"              /* level */ \
  "\x00\x00\x00\x00"  /* data  */ \
  "\x00\x00\x00\x00"  /* data  */

static unsigned char reversed_meta_buffer[CORE_META_LENGTH];
static unsigned char combo_meta_buffer[MD_BUF_SIZE];

static void dv_l5_transform_edge(u8 *edge, u16 src, u16 dst, u16 offset)
{
	u32 value = get_unaligned_be16(edge);

	if (src && dst)
		value = value * dst / src;
	put_unaligned_be16(min_t(u32, value + offset, 8191), edge);
}

static void dv_l5_transform(u8 *block, u16 h_offset, u16 src_h, u16 dst_h,
			    u16 w_offset, u16 src_w, u16 dst_w)
{
	dv_l5_transform_edge(block + 5, src_w, dst_w, w_offset);
	dv_l5_transform_edge(block + 7, src_w, dst_w, w_offset);
	dv_l5_transform_edge(block + 9, src_h, dst_h, h_offset);
	dv_l5_transform_edge(block + 11, src_h, dst_h, h_offset);
}

// replace core register format meta levels in core_meta with orig meta from source.
static inline void source_meta_copy(
  const unsigned char *orig_meta_buffer,
  size_t orig_meta_size,
  struct md_reg_ipcore3 *core_meta,
  u16 level5_h_o,
  u16 src_height,
  u16 vd1_v,
  u16 level5_w_o,
  u16 src_width,
  u16 vd1_w)
{
  size_t reversed_meta_size;
  size_t combo_meta_size = ETSI_META_OFFSET;
  unsigned char *combo_index;
  const unsigned char *orig_index;
  const unsigned char *orig_end_index;
  size_t pack_capacity;
  size_t remaining_space;
  size_t remaining_input;
  uint8_t num_levels = 0;
  uint8_t level = 0;
  bool level_1_done = false;
  bool level_5_done = false;
  bool level_8_done = false;
  size_t level_size_prev = 0;
  bool source_has_l5;

  if (!orig_meta_buffer || !core_meta)
  {
    pr_err("source_meta_copy: Invalid input parameters (null pointers)\n");
    return;
  }

  // Check if orig_meta_size is valid
  if (orig_meta_size < ETSI_META_OFFSET)
  {
    pr_err("source_meta_copy: Invalid orig_meta_size (%zu) < ETSI_META_OFFSET (%d)\n", orig_meta_size, ETSI_META_OFFSET);
    return;
  }

  // reverse the metadata formatting from register format back to ETSI format.
  reversed_meta_size = reverse_dv_meta(reversed_meta_buffer, core_meta);
  if (reversed_meta_size < ETSI_META_OFFSET)
  {
    pr_err("source_meta_copy: Could not reverse dv metadata.\n");
    return;
  }

  if ((debug_dolby & 4) && dump_enable) {
    dump_buffer("DOLBY source_meta_copy: original ETSI display management metadata", orig_meta_buffer, orig_meta_size);
    dump_buffer("DOLBY source_meta_copy: reversed ETSI display management metadata", reversed_meta_buffer, reversed_meta_size);
  }

  // ETSI GS CCM 001 V1.1.1 (2017-02)
  // 71 Bytes in the main block (including number of ext blocks byte)

  // Copy base ETSI metadata from reversed
  memcpy(combo_meta_buffer, reversed_meta_buffer, ETSI_META_OFFSET);

  combo_index = combo_meta_buffer + ETSI_META_OFFSET;
  orig_index = orig_meta_buffer + ETSI_META_OFFSET;
  orig_end_index = orig_meta_buffer + orig_meta_size;
  pack_capacity =
    (sizeof(core_meta->raw_metadata) / sizeof(u32) - 1) * 4 + 1;
  remaining_space = pack_capacity - ETSI_META_OFFSET;
  remaining_input = orig_meta_size - ETSI_META_OFFSET;
  source_has_l5 = dv_l5_offset(orig_meta_buffer, orig_meta_size) != 0;

  if ((debug_dolby & 4) && dump_enable)
    dump_buffer("DOLBY source_meta_copy: combined ETSI display management metadata BEFORE processing", combo_meta_buffer, combo_meta_size);

  while ((orig_index < orig_end_index) &&
         (remaining_input >= 5) &&
         (remaining_space >= 5))
  {
    size_t payload_size = get_unaligned_be32(orig_index);
    size_t level_size;

    level = orig_index[4];
    if (payload_size > remaining_input - 5)
    {
      pr_err("Invalid metadata: Level size exceeds remaining input\n");
      break;
    }
    level_size = payload_size + 5;

    if (level_1_done && !source_has_l5 && !level_5_done && (level > 5) &&
        (remaining_space >= LEVEL_5_LENGTH))
    {
      memcpy(combo_index, LEVEL_5_DATA, LEVEL_5_LENGTH);
      dv_l5_transform(combo_index, level5_h_o, 0, 0, level5_w_o, 0, 0);
      combo_index += LEVEL_5_LENGTH;
      combo_meta_size += LEVEL_5_LENGTH;
      remaining_space -= LEVEL_5_LENGTH;
      num_levels++;
      level_5_done = true;
    }

    if (level_size > remaining_space)
    {
      pr_err("Invalid metadata: Level size exceeds remaining space\n");
      break;
    }

    level_8_done = ((level == 8) && (level_size_prev != 0) &&
                    (level_size_prev != level_size));

    if (((level > 0) && (level < 5)) ||
        (level == 5 && level_size == LEVEL_5_LENGTH && !level_5_done) ||
        (level == 7) ||
        (!level_8_done && (level == 8)) ||
        (level > 8))
    {
      memcpy(combo_index, orig_index, level_size);
      if (level == 5)
      {
        dv_l5_transform(combo_index, level5_h_o, src_height, vd1_v,
                       level5_w_o, src_width, vd1_w);
        level_5_done = true;
      }
      combo_index += level_size;
      combo_meta_size += level_size;
      remaining_space -= level_size;
      num_levels++;
      if (level == 1)
        level_1_done = true;
      if (level == 8)
        level_size_prev = level_size;
    }

    orig_index += level_size;
    remaining_input -= level_size;
  }

  if (level_1_done && !level_5_done &&
      (remaining_space >= LEVEL_5_LENGTH))
  {
    memcpy(combo_index, LEVEL_5_DATA, LEVEL_5_LENGTH);
    dv_l5_transform(combo_index, level5_h_o, 0, 0, level5_w_o, 0, 0);
    combo_index += LEVEL_5_LENGTH;
    combo_meta_size += LEVEL_5_LENGTH;
    num_levels++;
  }

  combo_meta_buffer[ETSI_META_OFFSET-1] = num_levels; // update number of levels.

  if ((debug_dolby & 4) && dump_enable)
    dump_buffer("DOLBY source_meta_copy: combined ETSI display management metadata AFTER processing", combo_meta_buffer, combo_meta_size);

  // push back into the core format raw_metadata.
  prepare_dv_meta(core_meta, combo_meta_buffer, combo_meta_size);
}

struct dv_std_ycc_submission {
	bool requested;
	bool active;
	bool changed;
	bool cvm_active;
	bool native_refresh;
	bool source_ipt;
	u32 request;
	u32 epoch;
	/* Keep both direct routes on the same VSYNC policy snapshot. */
	struct {
		u32 request;
		bool enabled;
		bool was_active;
		bool was_bypass_csc1;
		bool hw_failed;
	} ipt;
	const char *reason;
	int error;
};

static bool dv_std_ycc_native_metadata_valid(const u8 *p, u32 len)
{
	u32 i, cursor = ETSI_META_OFFSET;

	if (len < ETSI_META_OFFSET || len > DV_STD_YCC_META_MAX ||
	    p[0] || p[1] > 1 || p[50] != 255 || p[51] != 255 ||
	    p[60] != 12 || p[61] != 2 || p[62] != 1 || p[63] != 1)
		return false;
	for (i = 52; i < 60; i++)
		if (p[i])
			return false;
	for (i = 0; i < p[70]; i++) {
		u32 block;

		if (len - cursor < 5)
			return false;
		block = dv_std_ycc_be32(p + cursor);
		if (block > len - cursor - 5)
			return false;
		cursor += 5 + block;
	}
	return cursor == len;
}

/* No MMIO here. Build all three cores and output DM before selecting any of
 * them. Unknown modes, unsupported matrices or a stale source stay native.
 */
static struct dv_std_ycc_submission dv_std_ycc_prepare(int enable,
						       u32 hsize, u32 vsize)
{
	struct dv_std_ycc_submission submit = {0};
	struct dv_std_ycc_input in;
	unsigned long flags;
	bool hw_failed, was_active, colour_valid;
	bool old_bypass_csc1, old_cvm_active;
	u8 old_colour[sizeof(dv_std_ycc_last_colour)];
	u16 old_y_offset;
	u32 len, old_core3_mode;

	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	submit.requested = dv_std_ycc_enabled;
	submit.request = dv_std_ycc_request;
	was_active = dv_std_ycc_active;
	hw_failed = dv_std_ycc_hw_failed;
	submit.epoch = dv_std_ycc_epoch;
	submit.ipt.request = dv_std_ipt_request;
	submit.ipt.enabled = dv_std_ipt_enabled;
	submit.ipt.was_active = dv_std_ipt_active;
	submit.ipt.was_bypass_csc1 = dv_std_ipt_bypass_csc1;
	submit.ipt.hw_failed = dv_std_ipt_hw_failed;
	dv_std_ycc_source_work = dv_std_ycc_pending_source.present ?
		dv_std_ycc_pending_source : dv_std_ycc_committed_source;
	colour_valid = dv_std_ycc_last_colour_valid;
	old_core3_mode = dv_std_ycc_last_core3_mode;
	old_bypass_csc1 = dv_std_ycc_last_bypass_csc1;
	old_cvm_active = dv_std_ycc_cvm_active;
	old_y_offset = dv_std_ycc_last_y_offset;
	memcpy(old_colour, dv_std_ycc_last_colour, sizeof(old_colour));
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);

	submit.reason = "disabled";
	if (!submit.requested)
		goto done;
	submit.reason = "idle";
	if (!enable || !hsize || !vsize)
		goto done;
	submit.reason = "hw_verify_failed";
	if (hw_failed)
		goto done;
	submit.reason = "mode";
	if (!(is_meson_sc2() || is_meson_g12()) || !new_cp_frame.new_blob ||
	    dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL ||
	    dolby_vision_ll_policy != DOLBY_VISION_LL_DISABLE ||
	    new_dovi_setting.src_format != FORMAT_DOVI ||
	    new_dovi_setting.dst_format != FORMAT_DOVI ||
	    new_dovi_setting.dovi_ll_enable || new_dovi_setting.diagnostic_enable ||
	    is_dv_ll() || (dolby_vision_mask & 7) != 7)
		goto done;
	submit.reason = "debug_override";
	if (dolby_vision_run_mode != 0xff || xbmc_dv_vp || force_update_reg ||
	    READ_ONCE(dv_core3_test_rgb) ||
	    (dolby_vision_flags & (FLAG_BYPASS_CSC | FLAG_BYPASS_CVM |
		FLAG_CERTIFICAION | FLAG_SINGLE_STEP | FLAG_DISABLE_DMA_UPDATE |
		FLAG_DISABLE_COMPOSER | FLAG_DISABE_CORE_SETTING)))
		goto done;
	submit.reason = "graphics_not_pq";
	if (new_dovi_setting.g_format != G_HDR_RGB ||
	    new_dovi_setting.g_bitdepth != 10 ||
	    ((u32 *)&new_dovi_setting.dm_reg2)[11] != 1)
		goto done;
	submit.reason = "source_unavailable";
	if (!dv_std_ycc_source_work.valid || dv_std_ycc_source_work.epoch != submit.epoch)
		goto done;
	if (dv_std_ycc_source_work.len >= 71 &&
	    dv_std_ycc_source_work.metadata[61] == 2) {
		submit.source_ipt = true;
		submit.error = DV_STD_YCC_BAD_SOURCE;
		submit.reason = "source_ipt";
		goto done;
	}
	memset(&in, 0, sizeof(in));
	in.source_meta = dv_std_ycc_source_work.metadata;
	in.source_len = dv_std_ycc_source_work.len;
	in.dm1 = (u32 *)&new_dovi_setting.dm_reg1;
	in.dm2 = (u32 *)&new_dovi_setting.dm_reg2;
	in.dm3 = (u32 *)&new_dovi_setting.dm_reg3;
	in.core3_mode = DOLBY_CORE3_OUT_MODE_YCC_TUNNEL;
	submit.error = dv_std_ycc_build(&in, &dv_std_ycc_work);
	submit.reason = "unsupported_parameters";
	if (submit.error != DV_STD_YCC_OK)
		goto done;
	/* The switch selects only the unit-normalized bypass consumer.
	 * When source DM specifies a non-zero Y black offset, Core2 CVM
	 * provides the matching +y_offset affine curve. */
	submit.reason = "unsupported_route";
	if (dv_std_ycc_work.core3_mode != DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL ||
	    !dv_std_ycc_work.bypass_csc1 || !dv_std_ycc_work.bypass_cvm1 ||
	    dv_std_ycc_work.bypass_cvm2 != (dv_std_ycc_work.y_offset == 0))
		goto done;

	len = reverse_dv_meta(dv_std_ycc_native_payload, &new_dovi_setting.md_reg3);
	submit.reason = "native_metadata";
	if (!dv_std_ycc_native_metadata_valid(dv_std_ycc_native_payload, len))
		goto done;
	/* Retain the native version, scene state, luminance policy, block count and
	 * source_meta_copy's L5/L8/user-selected tail. Only the colour description
	 * changes; source chroma420 is never copied onto the output422 transport. */
	memcpy(dv_std_ycc_native_payload + 2, dv_std_ycc_work.metadata + 2, 48);
	memcpy(dv_std_ycc_native_payload + 61, dv_std_ycc_work.metadata + 61, 3);
	submit.cvm_active = !dv_std_ycc_work.bypass_cvm2;
	if (submit.cvm_active &&
	    (!dv_std_ycc_cvm_built ||
	     dv_std_ycc_cvm_built_y_offset != dv_std_ycc_work.y_offset)) {
		dv_std_ycc_build_cvm_lut(dv_std_ycc_work.y_offset,
					 dv_std_ycc_cvm_lut);
		dv_std_ycc_cvm_built_y_offset = dv_std_ycc_work.y_offset;
		dv_std_ycc_cvm_built = true;
	}
	submit.changed = !was_active || !colour_valid ||
		old_core3_mode != dv_std_ycc_work.core3_mode ||
		old_bypass_csc1 != dv_std_ycc_work.bypass_csc1 ||
		old_cvm_active != submit.cvm_active ||
		old_y_offset != dv_std_ycc_work.y_offset ||
		memcmp(old_colour, dv_std_ycc_native_payload + 2, sizeof(old_colour));
	if (submit.changed)
		dv_std_ycc_native_payload[1] = 1;
	memset(&dv_std_ycc_private_md, 0, sizeof(dv_std_ycc_private_md));
	prepare_dv_meta(&dv_std_ycc_private_md, dv_std_ycc_native_payload, len);
	submit.reason = "source_changed";
	if (submit.epoch != dv_std_ycc_source_epoch() || !READ_ONCE(dolby_vision_enable))
		goto done;
	submit.active = true;
	submit.reason = "active";
done:
	if (!submit.active) {
		submit.cvm_active = false;
		submit.changed = was_active;
		if (was_active) {
			len = reverse_dv_meta(dv_std_ycc_native_payload,
					      &new_dovi_setting.md_reg3);
			if (dv_std_ycc_native_metadata_valid(dv_std_ycc_native_payload, len)) {
				dv_std_ycc_native_payload[1] = 1;
				memset(&dv_std_ycc_private_md, 0, sizeof(dv_std_ycc_private_md));
				prepare_dv_meta(&dv_std_ycc_private_md, dv_std_ycc_native_payload, len);
				submit.native_refresh = true;
			}
		}
	}
	return submit;
}

/* Called with dv_std_ycc_lock held after submitting all changed cores. */
static void dv_std_arm_hw_verify(u8 route, u32 request, bool changed,
				 bool bypass_csc1, bool bypass_cvm2)
{
	if (!changed && dv_std_hw_verify.route == route &&
	    dv_std_hw_verify.request == request)
		return;
	dv_std_hw_verify.pending = true;
	dv_std_hw_verify.wait_vsyncs = 2;
	dv_std_hw_verify.route = route;
	dv_std_hw_verify.request = request;
	dv_std_hw_verify.bypass_csc1 = bypass_csc1;
	dv_std_hw_verify.exp_c1_ctrl = 0x70 | BIT(2) | (bypass_csc1 ? BIT(1) : 0);
	dv_std_hw_verify.exp_c2_ctrl_bit0 = bypass_cvm2;
}

static void dv_std_ycc_finish(const struct dv_std_ycc_submission *submit,
			      unsigned int mask, bool programming_allowed)
{
	if (programming_allowed && (!submit->changed || (mask & 7) == 7)) {
		dv_std_ycc_active = submit->active;
		dv_std_ycc_cvm_active = submit->active && submit->cvm_active;
		dv_std_ycc_last_y_offset = submit->active ? dv_std_ycc_work.y_offset : 0;
		dv_std_ycc_last_colour_valid = submit->active;
		if (submit->active)
			memcpy(dv_std_ycc_last_colour,
			       dv_std_ycc_native_payload + 2, sizeof(dv_std_ycc_last_colour));
		if (submit->active) {
			dv_std_ycc_last_core3_mode = dv_std_ycc_work.core3_mode;
			dv_std_ycc_last_bypass_csc1 = dv_std_ycc_work.bypass_csc1;
			dv_std_arm_hw_verify(DV_STD_ROUTE_YCC, submit->request,
					     submit->changed, dv_std_ycc_work.bypass_csc1,
					     !submit->cvm_active);
		} else if (dv_std_hw_verify.route == DV_STD_ROUTE_YCC) {
			dv_std_hw_verify.pending = false;
		}
		dv_std_ycc_handled_request = submit->request;
		dv_std_ycc_reason = submit->reason;
		dv_std_ycc_error = submit->error;
	} else {
		/* Do not claim native restoration when the existing debug flag
		 * prevented the setters from submitting anything. Retry on VSYNC. */
		dv_std_ycc_reason = "settings_blocked";
	}
}

struct dv_std_ipt_submission {
	bool active;
	bool changed;
	bool bypass_csc1;
	u32 request;
	const char *reason;
	int error;
};

/* Called after YCC prepare, which snapshots the common frame-matched source.
 * Only Core1/Core2/Core3 matrices (or P5 unit bypass) and mode1 are private;
 * Core1/Core2 CVMs are bypassed and native Composer, LUT caches and output
 * metadata stay untouched.
 */
static struct dv_std_ipt_submission dv_std_ipt_prepare(int enable,
						       u32 hsize, u32 vsize,
						       const struct dv_std_ycc_submission *ycc)
{
	struct dv_std_ipt_submission submit = {0};
	struct dv_std_ipt_input in;

	submit.request = ycc->ipt.request;
	submit.reason = "disabled";
	if (!ycc->ipt.enabled)
		goto done;
	submit.reason = "ycc_requested";
	if (ycc->requested && !ycc->source_ipt)
		goto done;
	submit.reason = "idle";
	if (!enable || !hsize || !vsize)
		goto done;
	submit.reason = "hw_verify_failed";
	if (ycc->ipt.hw_failed)
		goto done;
	submit.reason = "mode";
	if (!(is_meson_sc2() || is_meson_g12()) || !new_cp_frame.new_blob ||
	    dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL ||
	    dolby_vision_ll_policy != DOLBY_VISION_LL_DISABLE ||
	    new_dovi_setting.src_format != FORMAT_DOVI ||
	    new_dovi_setting.dst_format != FORMAT_DOVI ||
	    new_dovi_setting.dovi_ll_enable || new_dovi_setting.diagnostic_enable ||
	    is_dv_ll() || (dolby_vision_mask & 7) != 7)
		goto done;
	submit.reason = "debug_override";
	if (dolby_vision_run_mode != 0xff || xbmc_dv_vp || force_update_reg ||
	    READ_ONCE(dv_core3_test_rgb) ||
	    (dolby_vision_flags & (FLAG_BYPASS_CSC | FLAG_BYPASS_CVM |
		FLAG_CERTIFICAION | FLAG_SINGLE_STEP | FLAG_DISABLE_DMA_UPDATE |
		FLAG_DISABLE_COMPOSER | FLAG_DISABE_CORE_SETTING)))
		goto done;
	submit.reason = "graphics_not_pq";
	if (new_dovi_setting.g_format != G_HDR_RGB ||
	    new_dovi_setting.g_bitdepth != 10)
		goto done;
	submit.reason = "source_unavailable";
	if (!dv_std_ycc_source_work.valid || dv_std_ycc_source_work.epoch != ycc->epoch)
		goto done;
	memset(&in, 0, sizeof(in));
	in.source_meta = dv_std_ycc_source_work.metadata;
	in.source_len = dv_std_ycc_source_work.len;
	in.output_meta = dv_std_ipt_output_metadata;
	in.output_len = reverse_dv_meta(dv_std_ipt_output_metadata,
				     &new_dovi_setting.md_reg3);
	in.dm1 = (u32 *)&new_dovi_setting.dm_reg1;
	in.dm2 = (u32 *)&new_dovi_setting.dm_reg2;
	in.dm3 = (u32 *)&new_dovi_setting.dm_reg3;
	in.core3_mode = DOLBY_CORE3_OUT_MODE_YCC_TUNNEL;
	submit.error = dv_std_ipt_build(&in, &dv_std_ipt_work);
	submit.reason = dv_std_ipt_result_name(submit.error);
	if (submit.error)
		goto done;
	submit.reason = "unsupported_route";
	if (dv_std_ipt_work.core3_mode != DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL ||
	    !dv_std_ipt_work.bypass_cvm1 ||
	    !dv_std_ipt_work.bypass_cvm2 || !dv_std_ipt_work.gui_rebased)
		goto done;
	submit.reason = "source_changed";
	if (ycc->epoch != dv_std_ycc_source_epoch() || !READ_ONCE(dolby_vision_enable))
		goto done;
	submit.active = true;
	submit.bypass_csc1 = dv_std_ipt_work.bypass_csc1;
	submit.reason = submit.bypass_csc1 ? "active_p5_bypass" : "active";
done:
	submit.changed = (ycc->ipt.was_active != submit.active) ||
			 (submit.active && ycc->ipt.was_bypass_csc1 != submit.bypass_csc1);
	return submit;
}

static void dv_std_ipt_finish(const struct dv_std_ipt_submission *submit,
			      unsigned int mask, bool programming_allowed)
{
	if (programming_allowed && (!submit->changed || (mask & 7) == 7)) {
		dv_std_ipt_active = submit->active;
		dv_std_ipt_bypass_csc1 = submit->active && submit->bypass_csc1;
		if (submit->active) {
			dv_std_arm_hw_verify(DV_STD_ROUTE_IPT, submit->request,
					     submit->changed, submit->bypass_csc1, true);
		} else if (dv_std_hw_verify.route == DV_STD_ROUTE_IPT) {
			dv_std_hw_verify.pending = false;
		}
		dv_std_ipt_handled_request = submit->request;
		dv_std_ipt_reason = submit->reason;
		dv_std_ipt_error = submit->error;
	} else {
		dv_std_ipt_reason = "settings_blocked";
	}
}

static void dv_std_direct_finish(const struct dv_std_ycc_submission *ycc,
				 const struct dv_std_ipt_submission *ipt,
				 unsigned int mask, bool programming_allowed)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	dv_std_ycc_finish(ycc, mask, programming_allowed);
	dv_std_ipt_finish(ipt, mask, programming_allowed);
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
}

/* One-shot post-latch hardware register sanity check for direct STDV routes.
 * Runs at most once per activation/transition after RDMA has flushed (2 VSYNCs).
 * On mismatch, locks the failing route off for this playback and triggers an
 * immediate native restoration on the current VSYNC.
 */
static void dv_std_direct_check_hw_verify(void)
{
	struct dv_std_direct_hw_verify v;
	unsigned long flags;
	u32 c1_ctrl, c2_ctrl, c3_mode, c3_scale;
	u32 dm1_2 = 0, dm1_3 = 0, dm1_4 = 0;
	bool ok;

	if (!READ_ONCE(dv_std_hw_verify.pending))
		return;
	if (!dolby_vision_on || !dolby_vision_core1_on ||
	    (dolby_vision_flags & FLAG_DISABE_CORE_SETTING))
		return;

	spin_lock_irqsave(&dv_std_ycc_lock, flags);
	if (!dv_std_hw_verify.pending || !READ_ONCE(dolby_vision_enable) ||
	    (dv_std_hw_verify.route == DV_STD_ROUTE_YCC ?
	     dv_std_hw_verify.request != dv_std_ycc_request :
	     dv_std_hw_verify.request != dv_std_ipt_request)) {
		spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
		return;
	}
	if (dv_std_hw_verify.wait_vsyncs > 0) {
		dv_std_hw_verify.wait_vsyncs--;
		spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
		return;
	}
	v = dv_std_hw_verify;
	dv_std_hw_verify.pending = false;

	c1_ctrl = READ_VPP_DV_REG(DOLBY_CORE1_REG_START + 1);
	c2_ctrl = READ_VPP_DV_REG(DOLBY_CORE2A_CTRL);
	c3_mode = READ_VPP_DV_REG(DOLBY_CORE3_REG_START + 1);
	c3_scale = READ_VPP_DV_REG(DOLBY_CORE3_REG_START + 6 + 12);
	ok = ((c1_ctrl & 0x77) == v.exp_c1_ctrl) &&
	     ((c2_ctrl & 1) == v.exp_c2_ctrl_bit0) &&
	     ((c3_mode & 7) == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL) &&
	     (c3_scale == 4096);
	if (v.bypass_csc1) {
		dm1_2 = READ_VPP_DV_REG(DOLBY_CORE1_REG_START + 6 + 2);
		dm1_3 = READ_VPP_DV_REG(DOLBY_CORE1_REG_START + 6 + 3);
		dm1_4 = READ_VPP_DV_REG(DOLBY_CORE1_REG_START + 6 + 4);
		if (dm1_2 != 0x00100000 || dm1_3 != 0x08000000 || dm1_4 != 2048)
			ok = false;
	}
	if (ok) {
		spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
		return;
	}

	if (v.route == DV_STD_ROUTE_YCC) {
		dv_std_ycc_hw_failed = true;
		dv_std_ycc_request++;
	} else if (v.route == DV_STD_ROUTE_IPT) {
		dv_std_ipt_hw_failed = true;
		dv_std_ipt_request++;
	}
	spin_unlock_irqrestore(&dv_std_ycc_lock, flags);

	pr_warn("amdolby_vision: dv_std_%s hw verify failed (c1=%08x/%08x c2=%08x/%u c3=%08x/1 scale=%u/4096 dm1=%08x/%08x/%08x), reverting to native\n",
		v.route == DV_STD_ROUTE_YCC ? "ycc" : "ipt",
		c1_ctrl, v.exp_c1_ctrl, c2_ctrl, v.exp_c2_ctrl_bit0,
		c3_mode, c3_scale, dm1_2, dm1_3, dm1_4);

	if ((!new_dovi_setting.video_width || !new_dovi_setting.video_height) &&
	    dovi_setting.video_width && dovi_setting.video_height) {
		new_dovi_setting.video_width = dovi_setting.video_width;
		new_dovi_setting.video_height = dovi_setting.video_height;
	}
	dolby_vision_set_toggle_flag(1);
}

static bool dv_l1_new_setting_valid_locked(void)
{
	if (dv_l1_pending_setting_aborted)
		return false;
	if (dv_l1_pending_setting_id.is_synth) {
		if (!dv_l1_session_active_locked(dv_l1_pending_setting_id.session) ||
		    dv_l1_pending_setting_id.seq != (u32)atomic_read(&dv_l1_reset_seq)) {
			dv_l1_pending_setting_aborted = true;
			memset(&dv_l1_pending_setting_id, 0,
			       sizeof(dv_l1_pending_setting_id));
			return false;
		}
	}
	return true;
}

static bool dv_core2_reuse_lut(bool transition, u32 update_flags)
{
	if (transition)
		stb_core2_const_flag = false;
	else if (update_flags != CP_FLAG_CHANGE_ALL) {
		if (update_flags & CP_FLAG_CHANGE_TC2)
			stb_core2_const_flag = false;
		else if (update_flags & CP_FLAG_CONST_TC2)
			stb_core2_const_flag = true;
	}
	return stb_core2_const_flag;
}

static bool apply_stb_core_settings
  (int enable,
   unsigned int mask,
   bool reset,
   u32 frame_size,
   u8 pps_state,
   bool publish)
{
  unsigned long output_flags;
  const struct vinfo_s *vinfo = get_current_vinfo();
  u32 h_size = (frame_size >> 16) & 0xffff;
  u32 v_size = frame_size & 0xffff;
  u32 graphics_w = osd_graphic_width;
  u32 graphics_h = osd_graphic_height;
  u32 update_bk = stb_core_setting_update_flag;
  int mute_type;
  struct dv_std_ycc_submission ycc;
  struct dv_std_ipt_submission ipt;
  u32 *dm1 = (u32 *)&new_dovi_setting.dm_reg1;
  u32 *dm2 = (u32 *)&new_dovi_setting.dm_reg2;
  u32 *dm3 = (u32 *)&new_dovi_setting.dm_reg3;
  struct md_reg_ipcore3 *md3 = &new_dovi_setting.md_reg3;
  bool force_dm, programming_allowed, core2_transition, core3_programmed = false;

  /* Serialize session invalidation with ALL hardware core commits so a stale or
   * aborted synthesized RPU can never be programmed into Core 1/2/3 via any path
   * (main toggle, force_set_lut, mute/ll_policy refresh, or fake-frame refresh). */
  spin_lock_irqsave(&dv_output_lock, output_flags);
  spin_lock(&dv_l1_cache_lock);
  if (!dolby_vision_enable || ((mask & 4) && !vinfo) ||
      !dv_l1_new_setting_valid_locked() ||
      !dv_hdr_route_current(&new_cp_frame.hdr_route) ||
      (dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS &&
       (new_cp_frame.output_generation != dv_output_generation ||
        new_cp_frame.output_mode != dolby_vision_mode)))
    goto failed;

  if (h_size == 0xffff) h_size = 0;
  if (v_size == 0xffff) v_size = 0;

  if (!vinfo && (READ_ONCE(dv_std_ycc_enabled) || READ_ONCE(dv_std_ycc_active) ||
                 READ_ONCE(dv_std_ipt_enabled) || READ_ONCE(dv_std_ipt_active))) {
    unsigned long flags;

    spin_lock_irqsave(&dv_std_ycc_lock, flags);
    dv_std_ycc_reason = "no_output";
    dv_std_ipt_reason = "no_output";
    spin_unlock_irqrestore(&dv_std_ycc_lock, flags);
    goto failed;
  }

  ycc = dv_std_ycc_prepare(enable, h_size, v_size);
  ipt = dv_std_ipt_prepare(enable, h_size, v_size, &ycc);
  if (ycc.active) {
    dm1 = dv_std_ycc_work.dm1;
    dm2 = dv_std_ycc_work.dm2;
    dm3 = dv_std_ycc_work.dm3;
    md3 = &dv_std_ycc_private_md;
  } else if (ycc.native_refresh) {
    md3 = &dv_std_ycc_private_md;
  }
  if (ipt.active) {
    dm1 = dv_std_ipt_work.dm1;
    dm2 = dv_std_ipt_work.dm2;
    dm3 = dv_std_ipt_work.dm3;
  }
  /* A basis transition is one joint submission, including native restoration.
   * force_dm avoids comparisons against the deliberately native last_dm cache;
   * it never requests a per-frame reset or LUT upload. */
  force_dm = ycc.active || ycc.changed || ipt.active || ipt.changed;
  if (ycc.changed || ipt.changed) {
    mask |= 7;
    reset = true;
  }
  programming_allowed = !(dolby_vision_on &&
    (dolby_vision_flags & FLAG_DISABE_CORE_SETTING));

  core2_transition = (mask & 2) && programming_allowed &&
    (!core2_cp_frame.output_generation ||
     new_cp_frame.output_mode != core2_cp_frame.output_mode ||
     new_cp_frame.new_blob != core2_cp_frame.new_blob ||
     new_cp_frame.algo_src_format != core2_cp_frame.algo_src_format ||
     new_cp_frame.algo_dst_format != core2_cp_frame.algo_dst_format ||
     new_cp_frame.sdr != core2_cp_frame.sdr || new_cp_frame.hdr != core2_cp_frame.hdr);
  if (!core2_transition)
    stb_core_setting_update_flag |= stb_core_previous_update_flags;

  if (is_dolby_vision_stb_mode() && (dolby_vision_flags & FLAG_CERTIFICAION)) {
    graphics_w = dv_cert_graphic_width;
    graphics_h = dv_cert_graphic_height;
  }

  adjust_vpotch();

  if (mask & 1) {  // Core 1
    if (is_meson_txlx_stbmode()) {
      stb_dolby_core1_set(
          (u32 *)&new_dovi_setting.dm_reg1,
          (u32 *)&new_dovi_setting.comp_reg,
          (u32 *)&new_dovi_setting.dm_lut1,
          h_size,
          v_size,
          enable, /* BL enable */
          enable && new_dovi_setting.el_flag, /* EL enable */
          new_dovi_setting.el_halfsize_flag,
          new_dovi_setting.src_format == FORMAT_DOVI,
          reset);
    } else {
      dolby_core1_set(
          dm1,
          (u32 *)&new_dovi_setting.comp_reg,
          (u32 *)&new_dovi_setting.dm_lut1,
          h_size,
          v_size,
          enable, /* BL enable */
          enable && new_dovi_setting.el_flag, /* EL enable */
          new_dovi_setting.el_halfsize_flag,
          new_dovi_setting.src_format == FORMAT_DOVI,
          reset,
          new_cp_frame.new_blob,
          force_dm,
          ycc.active || ipt.active,
          (ycc.active && dv_std_ycc_work.bypass_csc1) ||
          (ipt.active && dv_std_ipt_work.bypass_csc1));
    }
  }

  if (mask & 2) {  // Core 2
    /* revert the core2 lut as last corret one when const case */
    if (dv_core2_reuse_lut(core2_transition, update_bk))
      memcpy(&new_dovi_setting.dm_lut2, &dovi_setting.dm_lut2, sizeof(struct dm_lut_ipcore));
    if (core2_transition)
      force_set_lut = true;

    /* Preserve the exact current native PQ/G2L block; only the four curve
     * tables come from the private YCC black-level affine generator.
     */
    BUILD_BUG_ON(sizeof(dv_std_ycc_cvm_lut) != sizeof(new_dovi_setting.dm_lut2));
    {
      const bool want_core2_srgb =
        READ_ONCE(xbmc_osd_g2l_srgb) &&
        new_dovi_setting.g_format == G_SDR_RGB;
      u32 *core2_lut;

      if (ycc.active && ycc.cvm_active) {
        memcpy(dv_std_ycc_cvm_lut + 1024,
               ((u32 *)&new_dovi_setting.dm_lut2) + 1024, 256 * sizeof(u32));
        if (want_core2_srgb)
          dv_apply_core2_srgb_g2l((struct dm_lut_ipcore *)dv_std_ycc_cvm_lut);
        core2_lut = dv_std_ycc_cvm_lut;
      } else if (want_core2_srgb) {
        memcpy(&dv_core2_srgb_lut, &new_dovi_setting.dm_lut2,
               sizeof(dv_core2_srgb_lut));
        dv_apply_core2_srgb_g2l(&dv_core2_srgb_lut);
        core2_lut = (u32 *)&dv_core2_srgb_lut;
      } else {
        core2_lut = (u32 *)&new_dovi_setting.dm_lut2;
      }

      dolby_core2_set(
          dm2,
          core2_lut,
          graphics_w,
          graphics_h,
          new_cp_frame.new_blob,
          force_dm,
          ycc.active || ipt.active,
          ycc.active && ycc.cvm_active,
          (ycc.active && ycc.cvm_active) ? &dv_std_ycc_cvm_uploads : NULL,
          ycc.changed || ipt.changed,
          want_core2_srgb);
      if (programming_allowed)
        core2_cp_frame = new_cp_frame;
    }
  }

  if (mask & 4) { // Core 3

    // TODO: needs deeper review - check later kernel - looking for interlace?
    v_size = vinfo->height;
    if ((vinfo->width == 720  && vinfo->height == 480  && vinfo->height != vinfo->field_height) ||
        (vinfo->width == 720  && vinfo->height == 576  && vinfo->height != vinfo->field_height) ||
        (vinfo->width == 1920 && vinfo->height == 1080 && vinfo->height != vinfo->field_height) ||
        (vinfo->width == 1920 && vinfo->height == 1080 && vinfo->height != vinfo->field_height &&
         vinfo->sync_duration_num / vinfo->sync_duration_den == 50))
      v_size = v_size / 2;

    mute_type = get_mute_type();
    if ((get_video_mute() == VIDEO_MUTE_ON_DV) && (!(dolby_vision_flags & FLAG_MUTE) || cur_mute_type != mute_type)) {
      /* unmute vpp and mute by core3 */
      if (debug_dolby & 2) pr_dolby_dbg("mute %s\n", mute_type_str[mute_type]);
      VSYNC_WR_MPEG_REG(VPP_CLIP_MISC0, (0x3ff << 20) | (0x3ff << 10) | 0x3ff);
      VSYNC_WR_MPEG_REG(VPP_CLIP_MISC1, (0x0 << 20)   | (0x0 << 10)   | 0x0);
      cur_mute_type = mute_type;
      dolby_vision_flags |= FLAG_MUTE;
    } else if ((get_video_mute() == VIDEO_MUTE_OFF) && (dolby_vision_flags & FLAG_MUTE)) {
      /* vpp unmuted when dv mute */
      /* clean flag to unmute core3 here*/
      if (debug_dolby & 2) pr_dolby_dbg("unmute %s\n", mute_type_str[cur_mute_type]);
      cur_mute_type = MUTE_TYPE_NONE;
      dolby_vision_flags &= ~FLAG_MUTE;
    }

    core3_programmed = dolby_core3_set(
        md3->size,
        dm3,
        md3->raw_metadata,
        vinfo->width,
        v_size,
        (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL),
        pps_state,
        force_dm,
        ycc.active ? (int)dv_std_ycc_work.core3_mode :
          ipt.active ? (int)dv_std_ipt_work.core3_mode : -1,
        ycc.changed || ipt.changed);
  }

  dv_std_direct_finish(&ycc, &ipt, mask, programming_allowed);

  stb_core_setting_update_flag = 0;
  stb_core_previous_update_flags = core2_transition ? 0 : update_bk;
  if (publish) {
    if (new_cp_frame.hdr_route.generation && (!core3_programmed || !programming_allowed))
      goto failed;
    memcpy(&dovi_setting, &new_dovi_setting, sizeof(dovi_setting));
    cur_cp_frame = new_cp_frame;
    if (core3_programmed && programming_allowed) {
      dv_core_output_generation = cur_cp_frame.output_generation;
      dv_core_output_mode = cur_cp_frame.output_mode;
    }
    WRITE_ONCE(dv_l1_applied_setting_from_synth, dv_l1_pending_setting_id.is_synth);
    if (core3_programmed && programming_allowed &&
        dv_pending_out_meta.valid &&
        new_dovi_setting.dst_format == FORMAT_DOVI &&
        dovi_setting_video_flag &&
        !(new_dovi_setting.dovi_ll_enable && READ_ONCE(xbmc_dv_hdr10_for_dv_ll))) {
      dv_out_meta_seq++;
      if (dv_out_meta_seq == 0)
        dv_out_meta_seq = 1;
      dv_applied_out_meta = dv_pending_out_meta;
      dv_applied_out_meta.meta_seq = dv_out_meta_seq;
      dv_applied_out_meta.output_generation = cur_cp_frame.output_generation;
      dv_applied_out_meta.output_mode = (u8)cur_cp_frame.output_mode;
      dv_applied_out_meta.video_width = (u16)min_t(u32, new_dovi_setting.video_width, 0xffffU);
      dv_applied_out_meta.video_height = (u16)min_t(u32, new_dovi_setting.video_height, 0xffffU);
      dv_applied_out_meta.lldv = new_dovi_setting.dovi_ll_enable != 0;
      dv_applied_out_meta.tunnel =
        (cur_cp_frame.output_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL) &&
        !new_dovi_setting.dovi_ll_enable;
    } else {
      memset(&dv_applied_out_meta, 0, sizeof(dv_applied_out_meta));
    }
  }
  spin_unlock(&dv_l1_cache_lock);
  spin_unlock_irqrestore(&dv_output_lock, output_flags);
  return true;

failed:
  if (publish && new_cp_frame.hdr_route.generation) {
    dv_hdr_invalidate_prepared(&new_cp_frame.hdr_route);
    new_cp_frame.output_generation = 0;
    new_dovi_setting.video_width = 0;
    new_dovi_setting.video_height = 0;
  }
  spin_unlock(&dv_l1_cache_lock);
  spin_unlock_irqrestore(&dv_output_lock, output_flags);
  return false;
}

static void osd_bypass(int bypass)
{
  static u32 osd_backup_ctrl;
  static u32 osd_backup_eotf;
  static u32 osd_backup_mtx;

  if (bypass) {
    osd_backup_ctrl = VSYNC_RD_DV_REG(VIU_OSD1_CTRL_STAT);
    osd_backup_eotf = VSYNC_RD_DV_REG(VIU_OSD1_EOTF_CTL);
    osd_backup_mtx = VSYNC_RD_DV_REG(VPP_MATRIX_CTRL);
    VSYNC_WR_DV_REG_BITS(VIU_OSD1_EOTF_CTL, 0, 31, 1);
    VSYNC_WR_DV_REG_BITS(VIU_OSD1_CTRL_STAT, 0, 3, 1);
    VSYNC_WR_DV_REG_BITS(VPP_MATRIX_CTRL, 0, 7, 1);
  } else {
    VSYNC_WR_DV_REG(VPP_MATRIX_CTRL, osd_backup_mtx);
    VSYNC_WR_DV_REG(VIU_OSD1_CTRL_STAT, osd_backup_ctrl);
    VSYNC_WR_DV_REG(VIU_OSD1_EOTF_CTL, osd_backup_eotf);
  }
}

static u32 viu_eotf_ctrl_backup;
static u32 xvycc_lut_ctrl_backup;
static u32 inv_lut_ctrl_backup;
static u32 vpp_vadj_backup;
static u32 vpp_gainoff_backup;
static u32 vpp_ve_enable_ctrl_backup;
static u32 xvycc_vd1_rgb_ctrst_backup;
static bool is_video_effect_bypass;

static void video_effect_bypass(int bypass)
{
  if (debug_bypass_vpp_pq == 1) {
    if ((dolby_vision_flags & FLAG_CERTIFICAION) || bypass_all_vpp_pq)
      dv_pq_ctl(DV_PQ_CERT);
    else
      dv_pq_ctl(DV_PQ_BYPASS);
    return;
  } else if (debug_bypass_vpp_pq == 2) {
    dv_pq_ctl(DV_PQ_REC);
    return;
  } else if (debug_bypass_vpp_pq == 3) {
    return;
  }

  if (bypass) {
    if (!is_video_effect_bypass) {
      if (is_meson_txlx()) {
        viu_eotf_ctrl_backup = VSYNC_RD_DV_REG(VIU_EOTF_CTL);
        xvycc_lut_ctrl_backup = VSYNC_RD_DV_REG(XVYCC_LUT_CTL);
        inv_lut_ctrl_backup = VSYNC_RD_DV_REG(XVYCC_INV_LUT_CTL);
        vpp_vadj_backup = VSYNC_RD_DV_REG(VPP_VADJ_CTRL);
        xvycc_vd1_rgb_ctrst_backup = VSYNC_RD_DV_REG(XVYCC_VD1_RGB_CTRST);
        vpp_ve_enable_ctrl_backup = VSYNC_RD_DV_REG(VPP_VE_ENABLE_CTRL);
        vpp_gainoff_backup = VSYNC_RD_DV_REG(VPP_GAINOFF_CTRL0);
      }
      is_video_effect_bypass = true;
    }
    if (is_meson_txlx()) {
      VSYNC_WR_DV_REG(VIU_EOTF_CTL, 0);
      VSYNC_WR_DV_REG(XVYCC_LUT_CTL, 0);
      VSYNC_WR_DV_REG(XVYCC_INV_LUT_CTL, 0);
      VSYNC_WR_DV_REG(VPP_VADJ_CTRL, 0);
      VSYNC_WR_DV_REG(XVYCC_VD1_RGB_CTRST, 0);
      VSYNC_WR_DV_REG(VPP_VE_ENABLE_CTRL, 0);
      VSYNC_WR_DV_REG(VPP_GAINOFF_CTRL0, 0);
    } else {
      if ((dolby_vision_flags & FLAG_CERTIFICAION) || bypass_all_vpp_pq)
        dv_pq_ctl(DV_PQ_CERT);
      else
        dv_pq_ctl(DV_PQ_BYPASS);
    }
  } else if (is_video_effect_bypass) {
    if (is_meson_txlx()) {
      VSYNC_WR_DV_REG(VIU_EOTF_CTL, viu_eotf_ctrl_backup);
      VSYNC_WR_DV_REG(XVYCC_LUT_CTL, xvycc_lut_ctrl_backup);
      VSYNC_WR_DV_REG(XVYCC_INV_LUT_CTL, inv_lut_ctrl_backup);
      VSYNC_WR_DV_REG(VPP_VADJ_CTRL, vpp_vadj_backup);
      VSYNC_WR_DV_REG(XVYCC_VD1_RGB_CTRST, xvycc_vd1_rgb_ctrst_backup);
      VSYNC_WR_DV_REG(VPP_VE_ENABLE_CTRL, vpp_ve_enable_ctrl_backup);
      VSYNC_WR_DV_REG(VPP_GAINOFF_CTRL0, vpp_gainoff_backup);
    } else {
      dv_pq_ctl(DV_PQ_REC);
    }
    is_video_effect_bypass = false;
  }
}

static void osd_path_enable(int on)
{
  u32 i = 0;
  u32 addr_port;
  u32 data_port;
  struct hdr_osd_lut_s *lut = &hdr_osd_reg.lut_val;

  if (!on) {
    enable_osd_path(0, 0);
    VSYNC_WR_DV_REG(VIU_OSD1_EOTF_CTL, 0);
    VSYNC_WR_DV_REG(VIU_OSD1_OETF_CTL, 0);

  } else {
    enable_osd_path(1, -1);

    if ((hdr_osd_reg.viu_osd1_eotf_ctl & 0x80000000) != 0) {
      addr_port = VIU_OSD1_EOTF_LUT_ADDR_PORT;
      data_port = VIU_OSD1_EOTF_LUT_DATA_PORT;
      VSYNC_WR_DV_REG(addr_port, 0);

      for (i = 0; i < 16; i++)
        VSYNC_WR_DV_REG(data_port, lut->r_map[i * 2] | (lut->r_map[i * 2 + 1] << 16));

      VSYNC_WR_DV_REG(data_port, lut->r_map[EOTF_LUT_SIZE - 1] | (lut->g_map[0] << 16));

      for (i = 0; i < 16; i++)
        VSYNC_WR_DV_REG(data_port, lut->g_map[i * 2 + 1] | (lut->b_map[i * 2 + 2] << 16));

      for (i = 0; i < 16; i++)
        VSYNC_WR_DV_REG(data_port, lut->b_map[i * 2] | (lut->b_map[i * 2 + 1] << 16));

      VSYNC_WR_DV_REG(data_port, lut->b_map[EOTF_LUT_SIZE - 1]);

      /* load eotf matrix */
      VSYNC_WR_DV_REG(VIU_OSD1_EOTF_COEF00_01, hdr_osd_reg.viu_osd1_eotf_coef00_01);
      VSYNC_WR_DV_REG(VIU_OSD1_EOTF_COEF02_10, hdr_osd_reg.viu_osd1_eotf_coef02_10);
      VSYNC_WR_DV_REG(VIU_OSD1_EOTF_COEF11_12, hdr_osd_reg.viu_osd1_eotf_coef11_12);
      VSYNC_WR_DV_REG(VIU_OSD1_EOTF_COEF20_21, hdr_osd_reg.viu_osd1_eotf_coef20_21);
      VSYNC_WR_DV_REG(VIU_OSD1_EOTF_COEF22_RS, hdr_osd_reg.viu_osd1_eotf_coef22_rs);
      VSYNC_WR_DV_REG(VIU_OSD1_EOTF_CTL, hdr_osd_reg.viu_osd1_eotf_ctl);
    }

    /* restore oetf lut */
    if ((hdr_osd_reg.viu_osd1_oetf_ctl & 0xe0000000) != 0) {
      addr_port = VIU_OSD1_OETF_LUT_ADDR_PORT;
      data_port = VIU_OSD1_OETF_LUT_DATA_PORT;

      for (i = 0; i < 20; i++) {
        VSYNC_WR_DV_REG(addr_port, i);
        VSYNC_WR_DV_REG(data_port, lut->or_map[i * 2] | (lut->or_map[i * 2 + 1] << 16));
      }

      VSYNC_WR_DV_REG(addr_port, 20);
      VSYNC_WR_DV_REG(data_port, lut->or_map[41 - 1] | (lut->og_map[0] << 16));

      for (i = 0; i < 20; i++) {
        VSYNC_WR_DV_REG(addr_port, 21 + i);
        VSYNC_WR_DV_REG(data_port, lut->og_map[i * 2 + 1] | (lut->og_map[i * 2 + 2] << 16));
      }

      for (i = 0; i < 20; i++) {
        VSYNC_WR_DV_REG(addr_port, 41 + i);
        VSYNC_WR_DV_REG(data_port, lut->ob_map[i * 2] | (lut->ob_map[i * 2 + 1] << 16));
      }

      VSYNC_WR_DV_REG(addr_port, 61);
      VSYNC_WR_DV_REG(data_port, lut->ob_map[41 - 1]);
      VSYNC_WR_DV_REG(VIU_OSD1_OETF_CTL, hdr_osd_reg.viu_osd1_oetf_ctl);
    }
  }

  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_PRE_OFFSET0_1, hdr_osd_reg.viu_osd1_matrix_pre_offset0_1);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_PRE_OFFSET2, hdr_osd_reg.viu_osd1_matrix_pre_offset2);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_COEF00_01, hdr_osd_reg.viu_osd1_matrix_coef00_01);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_COEF02_10, hdr_osd_reg.viu_osd1_matrix_coef02_10);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_COEF11_12, hdr_osd_reg.viu_osd1_matrix_coef11_12);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_COEF20_21, hdr_osd_reg.viu_osd1_matrix_coef20_21);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_COEF22_30, hdr_osd_reg.viu_osd1_matrix_coef22_30);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_COEF31_32, hdr_osd_reg.viu_osd1_matrix_coef31_32);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_COEF40_41, hdr_osd_reg.viu_osd1_matrix_coef40_41);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_COLMOD_COEF42, hdr_osd_reg.viu_osd1_matrix_colmod_coef42);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_OFFSET0_1, hdr_osd_reg.viu_osd1_matrix_offset0_1);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_OFFSET2, hdr_osd_reg.viu_osd1_matrix_offset2);
  VSYNC_WR_DV_REG(VIU_OSD1_MATRIX_CTRL, hdr_osd_reg.viu_osd1_matrix_ctrl);
}

static inline void destroy_context(void)
{
	dv_std_ycc_invalidate_source();
	if (!p_funcs_stb || !p_funcs_stb->control_path) return;

	p_funcs_stb->control_path(
		FORMAT_INVALID, 0,
		comp_buf[current_id], 0,
		md_buf[current_id], 0,
		0, 0, 0, SIGNAL_RANGE_SMPTE,
		0, 0, 0, 0,
		0,
		&hdr10_param,
		&new_dovi_setting);
}

static u32 viu_misc_ctrl_backup;
static u32 vpp_matrix_backup;
static u32 vpp_dummy1_backup;
static void dv_enable_locked(int enable)
{
	bool core1 = (dolby_vision_mask & 1) && dovi_setting_video_flag;
	bool core2 = (dolby_vision_mask & 2);
	bool core3 = (dolby_vision_mask & 4);

	bool dvll = (((dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL) ||
				  (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_IPT)) &&
				  (dovi_setting.diagnostic_enable == 0) &&
				  dovi_setting.dovi_ll_enable);

	if (enable) {
		if (!dolby_vision_on) {
			const struct vinfo_s *vinfo = get_current_vinfo();

			amvecm_retire_dynamic_hdr(vinfo, AMDV_DYN_FMT_NONE);

			dolby_vision_wait_on = true;
			dolby_ctrl_backup = VSYNC_RD_DV_REG(VPP_DOLBY_CTRL);
			viu_misc_ctrl_backup = VSYNC_RD_DV_REG(VIU_MISC_CTRL1);
			vpp_matrix_backup = VSYNC_RD_DV_REG(VPP_MATRIX_CTRL);
			vpp_dummy1_backup = VSYNC_RD_DV_REG(VPP_DUMMY_DATA1);

			dolby_vision_core1_on = core1;

			dv_box2_vpp_saved = is_meson_box2();
			if (is_meson_txlx() || (dv_box2_vpp_saved && !is_meson_sc2())) {
				vpp_data_conv_para0_backup = VSYNC_RD_DV_REG(VPP_DAT_CONV_PARA0);
				vpp_data_conv_para1_backup = VSYNC_RD_DV_REG(VPP_DAT_CONV_PARA1);
			}

			if (is_meson_txlx()) {
				setting_update_count = 0;

				if (efuse_mode == 1) memset(dma_vaddr, 0x0, 8 * STB_DMA_TBL_SIZE);
				osd_bypass(1);
				if (core3) VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 3, 1); // core3 enable

				VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, !core1, 16, 1); // core1
				VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, !core1, 16, 1); // core1 (again?)
				VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, !core2, 18, 1); // core2

				if (dolby_vision_flags & FLAG_CERTIFICAION) {
					VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 7, 0, 3);   // bypass dither/PPS/SR/CM/EO/OE/vadj2/mtx/gainoff
					video_effect_bypass(1);
					VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, 0x08000800); // u12 to s12 (before vadj1) s12 to u12 (before post blend)
					VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, 0x20002000); // 12->10 before vadj2 10->12 after gainoff
				} else {
					if (dolby_vision_flags & FLAG_BYPASS_VPP) video_effect_bypass(1);
					VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, 0x20002000); // 12->10 before vadj1 10->12 before post blend
					VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, 0x20002000); // 12->10 before vadj2 10->12 after gainoff
				}

				VSYNC_WR_DV_REG(VPP_DUMMY_DATA1, 0x80200);
				VSYNC_WR_DV_REG(VPP_MATRIX_CTRL, 0);

				if (dvll) {
					u32 *reg = (u32 *)&dovi_setting.dm_reg3;
					VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, 0x8000800); // input u12 -0x800 to s12
					VSYNC_WR_DV_REG(VPP_VADJ_CTRL, 0);              // bypass vadj
					VSYNC_WR_DV_REG(VPP_GAINOFF_CTRL0, 0);          // bypass gainoff
					VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 1, 2);  // enable wm tp vks - bypass gainoff to vks
					enable_rgb_to_yuv_matrix_for_dvll(1, &reg[18], 12);
				} else {
					enable_rgb_to_yuv_matrix_for_dvll(0, NULL, 12);
				}

				last_dolby_vision_ll_policy = dolby_vision_ll_policy;
				if (debug_dolby & 2) pr_info("Dolby Vision STB cores turn on\n");

			} else if (is_meson_box2()) {

				hdr_osd_off();
				hdr_vd1_off();
				set_hdr_module_status(VD1_PATH, HDR_MODULE_BYPASS);

				VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, core3, 3, 1); // Core 3
				VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, !core2, 2, 1); // Core 2

				if (is_meson_g12()) {
					hdr_vd1_off();
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, !core1, 0, 1); // core 1
					if (!core1) {
						dv_mem_power_off(VPU_DOLBY1A);
						dv_mem_power_off(VPU_PRIME_DOLBY_RAM);
						VSYNC_WR_DV_REG(DOLBY_CORE1_CLKGATE_CTRL, 0x55555455);
					}
				} else if (is_meson_tm2_stbmode() || is_meson_sc2()) {
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 8, 2);
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 10, 2);
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 24, 2);
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 16, 1);
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 17, 1);
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 20, 1);
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 21, 1);

					if (core1) {
						VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 0, 2); // core 1 on
					} else {
						VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 3, 0, 2); // core 1 off
						dv_mem_power_off(VPU_DOLBY1A);
						dv_mem_power_off(VPU_PRIME_DOLBY_RAM);
						VSYNC_WR_DV_REG(DOLBY_CORE1_CLKGATE_CTRL, 0x55555455);
					}
				}

				if (dolby_vision_flags & FLAG_CERTIFICAION) {
					VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 7, 0, 3);   // bypass dither/PPS/SR/CM/EO/OE/vadj2/mtx/gainoff
					video_effect_bypass(1);
					VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, 0x08000800); // u12 to s12 (before vadj1) s12 to u12 (before post blend)
					VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, 0x20002000); // 12->10 before vadj2 10->12 after gainoff
				} else {
					if (dolby_vision_flags & FLAG_BYPASS_VPP) video_effect_bypass(1);
				}

				dv_box2_output_precision(dolby_vision_mode, true);
				VSYNC_WR_DV_REG(VPP_MATRIX_CTRL, 0);
				VSYNC_WR_DV_REG(VPP_DUMMY_DATA1, 0x80200);

				if (dvll) {
					u32 *reg = (u32 *)&dovi_setting.dm_reg3;
					VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, 0x8000800); // input u12 -0x800 to s12
					VSYNC_WR_DV_REG(VPP_VADJ_CTRL, 0);              // bypass vadj
					VSYNC_WR_DV_REG(VPP_GAINOFF_CTRL0, 0);          // bypass gainoff
					VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 1, 2);  // enable wm tp vks - bypass gainoff to vks
					VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 3, 6, 2);  // post matrix
					enable_rgb_to_yuv_matrix_for_dvll(1, &reg[18], 12);
					last_post_mtx_route = true;
				} else if (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_HDR10 ||
					   dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_SDR10 ||
					   dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_SDR8) {
					u32 *reg = (u32 *)&dovi_setting.dm_reg3;
					const u32 *post_regs = dv_cp_select_post_matrix(
						&reg[18], cur_cp_frame.sdr);
					VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 3, 6, 2);
					enable_rgb_to_yuv_matrix_for_dvll(1, (u32 *)post_regs, 12);
					memcpy(last_post_mtx_regs, post_regs, 32);
					last_post_mtx_valid = true;
					last_post_mtx_route = true;
				} else {
					VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 6, 2);
					enable_rgb_to_yuv_matrix_for_dvll(0, NULL, 12);
					last_post_mtx_valid = false;
					last_post_mtx_route = false;
				}


				last_dolby_vision_ll_policy = dolby_vision_ll_policy;
				if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision G12a turn on%s\n", dolby_vision_core1_on ? ", core1 on" : "");

				if (!dolby_vision_core1_on) frame_count = 0;

			} else {
				VSYNC_WR_DV_REG(VPP_DOLBY_CTRL,
					 (0x0 << 21) |  // cm_datx4_mode
					 (0x0 << 20) |  // reg_front_cti_bit_mode
					 (0x0 << 17) |  // vpp_clip_ext_mode 19:17
					 ((core3 ? (1 << 0) : (0 << 0)) << 16) | // vpp_dolby2_en core3
					 (0x0 << 15) |  // mat_xvy_dat_mode
					 (0x1 << 14) |  // vpp_ve_din_mode
					 (0x1 << 12) |  // mat_vd2_dat_mode 13:12
					 (0x3 << 8)  |  // vpp_dpath_sel 10:8
					 0x1f);         // vpp_uns2s_mode 7:0

				VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1,
					 (0 << 2) | // 23-20 ext mode
					 ((dolby_vision_flags & FLAG_CERTIFICAION) ? (0 << 1) : (1 << 1)) | // 19 osd2 enable
					 !core2,    // 18 core2 bypass
					 18, 6);

				VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, !core1, 16, 1); // core1

				if ((dolby_vision_flags & FLAG_BYPASS_VPP) || (dolby_vision_flags & FLAG_CERTIFICAION))
					video_effect_bypass(1);

				VSYNC_WR_DV_REG(VPP_MATRIX_CTRL, 0);
				VSYNC_WR_DV_REG(VPP_DUMMY_DATA1, 0x20000000);

				if (dvll) {
					u32 *reg = (u32 *)&dovi_setting.dm_reg3;
					VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 3, 6, 2); // post matrix
					enable_rgb_to_yuv_matrix_for_dvll(1, &reg[18], 12);
				} else {
					enable_rgb_to_yuv_matrix_for_dvll(0, NULL, 12);
				}

				last_dolby_vision_ll_policy = dolby_vision_ll_policy;

				// disable osd effect and shadow mode
				osd_path_enable(0);
				if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision turn on%s\n", dolby_vision_core1_on ? ", core1 on" : "");
			}

			dolby_vision_core1_on_cnt = 0;

		} else {

			if (!dolby_vision_core1_on && core1) {

				if (is_meson_box2()) {
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 0, 0, 2); // enable core1
					hdr_vd1_off();
				} else {
					VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 0, 16, 1); // core1
				}

				dolby_vision_core1_on = true;
				dolby_vision_core1_on_cnt = 0;
				if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision core1 turn on\n");

			} else if (dolby_vision_core1_on && !core1) {

				if (is_meson_box2()) {
					VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL, 3, 0, 2); // core1a
					dv_mem_power_off(VPU_DOLBY1A);
					dv_mem_power_off(VPU_PRIME_DOLBY_RAM);
					VSYNC_WR_DV_REG(DOLBY_CORE1_CLKGATE_CTRL, 0x55555455);

					if (is_meson_tm2_stbmode()) {
						dv_mem_power_off(VPU_DOLBY1B);  // core1b
						VSYNC_WR_DV_REG(DOLBY_CORE1_1_CLKGATE_CTRL, 0x55555455);
						VSYNC_WR_DV_REG_BITS(DOLBY_TV_SWAP_CTRL7, 0xf, 4, 4); // coretv
						VSYNC_WR_DV_REG(DOLBY_TV_CLKGATE_CTRL, 0x55555455);
						dv_mem_power_off(VPU_DOLBY0);
						hdr_vd1_off(); // hdr core
					}

				} else {
					VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1, 1, 16, 1); // core1
				}

				dolby_vision_core1_on = false;
				dolby_vision_core1_on_cnt = 0;
				frame_count = 0;
				if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision core1 turn off\n");

			}
		}

		dolby_vision_on = true;
		dolby_vision_wait_on = false;
		dolby_vision_wait_init = false;
		dolby_vision_wait_count = 0;
		vsync_count = 0;

	} else {

		if (dolby_vision_on) {
			unsigned long flags;

			last_post_mtx_valid = false;
			last_post_mtx_route = false;
			last_written_dm3_valid = false;
			spin_lock_irqsave(&dv_cp_lock, flags);
			memset(&new_cp_frame, 0, sizeof(new_cp_frame));
			memset(&cur_cp_frame, 0, sizeof(cur_cp_frame));
			memset(&submitted_cp_frame, 0, sizeof(submitted_cp_frame));
			dv_cp_req_reset(&submitted_cp_frame.req);
			WRITE_ONCE(dv_cp_wcg_matrix, false);
			dv_cp_cache.status = 0;
			dv_cp_cache.last_scale = dv_cp_cache.last_lmax_q18 = 0;
			memset(dv_cp_cache.eff_mat, 0, sizeof(dv_cp_cache.eff_mat));
			spin_unlock_irqrestore(&dv_cp_lock, flags);
			dv_std_ycc_hardware_off();
			if (is_meson_txlx_stbmode()) {

				VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1,
					(1 << 2) | // core2 bypass
					(1 << 1) | // vd2 connect to vpp
					(1 << 0),  // core1 bl bypass
					16, 3);

				VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 3, 1); // core3 disable

				osd_bypass(0);

				if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision STB cores turn off\n");

			} else if (is_meson_box2()) {

				VSYNC_WR_DV_REG_BITS(DOLBY_PATH_CTRL,
					 (1 << 2) | // core2 bypass
					 (1 << 1) | // vd2 connect to vpp
					 (1 << 0),  // core1 bl bypass
					 0, 3);

				VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 3, 1); // core3 disable
				VSYNC_WR_DV_REG(DOLBY_CORE1_CLKGATE_CTRL, 0x55555455); // core1a
				dv_mem_power_off(VPU_DOLBY1A);
				dv_mem_power_off(VPU_PRIME_DOLBY_RAM);

				VSYNC_WR_DV_REG(DOLBY_CORE2A_CLKGATE_CTRL, 0x55555555); // core2
				dv_mem_power_off(VPU_DOLBY2);

				VSYNC_WR_DV_REG(DOLBY_CORE3_CLKGATE_CTRL, 0x55555555); // core3
				dv_mem_power_off(VPU_DOLBY_CORE3);

				if (is_meson_tm2_stbmode()) {
					VSYNC_WR_DV_REG(DOLBY_CORE1_1_CLKGATE_CTRL, 0x55555555); // core1b
					dv_mem_power_off(VPU_DOLBY1B);

					VSYNC_WR_DV_REG(DOLBY_TV_AXI2DMA_CTRL0, 0x01000042); // tv core
					VSYNC_WR_DV_REG_BITS(DOLBY_TV_SWAP_CTRL7, 0xf, 4, 4);
					VSYNC_WR_DV_REG(DOLBY_TV_CLKGATE_CTRL, 0x55555555);
					hdr_vd1_off(); // hdr core
					dv_mem_power_off(VPU_DOLBY0);
				}

				dv_box2_restore_output_precision();
				enable_rgb_to_yuv_matrix_for_dvll(0, NULL, 12);


				{
					const struct vinfo_s *vinfo = get_current_vinfo();
					dv_exit_dovi_transport(vinfo);
					if (READ_ONCE(last_sdr_wcg_bt2020) &&
					    vinfo && vinfo->vout_device && vinfo->vout_device->fresh_tx_hdr_pkt) {
						struct master_display_info_s pkt_hdr10;

						memset(&pkt_hdr10, 0, sizeof(pkt_hdr10));
						pkt_hdr10.features =
							  (1 << 29)
							| (5 << 26)
							| (0 << 25)
							| (1 << 24)
							| (1 << 16) /* bt709 */
							| (1 << 8)  /* bt709 */
							| (1 << 0); /* bt709 */
						vinfo->vout_device->fresh_tx_hdr_pkt(&pkt_hdr10);
						WRITE_ONCE(last_sdr_wcg_bt2020, false);
					}
					if (debug_dolby & 2) pr_dolby_dbg("DV engine off: cleared HDMI VSIF EOTF (was pinning kernel to 12bit force path)\n");
				}

				if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision G12a turn off\n");

			} else {

				VSYNC_WR_DV_REG_BITS(VIU_MISC_CTRL1,
					(1 << 2) | // core2 bypass
					(1 << 1) | // vd2 connect to vpp
					(1 << 0),  // core1 bl bypass
					16, 3);

				VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 16, 1); // core3 disable

				// enable osd effect and use default shadow mode
				osd_path_enable(1);

				if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision turn off\n");
			}

			/* The sysfs fallback also uses this teardown. Blob context is
			 * reset when the video path next enters control_path. */
			dv_context_reset_pending = true;

			last_dolby_vision_ll_policy = DOLBY_VISION_LL_DISABLE;
			stb_core_setting_update_flag = CP_FLAG_CHANGE_ALL;
			stb_core_previous_update_flags = 0;
			stb_core2_const_flag = false;
			core2_cp_frame.output_generation = 0;
			force_set_lut = false;
			memset(&dovi_setting, 0, sizeof(dovi_setting));
			dovi_setting.src_format = FORMAT_SDR;
			WRITE_ONCE(dv_l1_applied_setting_from_synth, false);

			VSYNC_WR_DV_REG(VIU_SW_RESET, 3 << 9);
			VSYNC_WR_DV_REG(VIU_SW_RESET, 0);

			if (is_meson_txlx()) {
				VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, vpp_data_conv_para0_backup);
				VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA1, vpp_data_conv_para1_backup);
				VSYNC_WR_DV_REG(DOLBY_TV_CLKGATE_CTRL, 0x2414);
				VSYNC_WR_DV_REG(DOLBY_CORE2A_CLKGATE_CTRL, 0x4);
				VSYNC_WR_DV_REG(DOLBY_CORE3_CLKGATE_CTRL, 0x414);
				VSYNC_WR_DV_REG(DOLBY_TV_AXI2DMA_CTRL0, 0x01000042);
			}

			if (is_meson_gxm()) {
				VSYNC_WR_DV_REG(DOLBY_CORE1_CLKGATE_CTRL, 0x55555555);
				VSYNC_WR_DV_REG(DOLBY_CORE2A_CLKGATE_CTRL, 0x55555555);
				VSYNC_WR_DV_REG(DOLBY_CORE3_CLKGATE_CTRL, 0x55555555);
			}

			VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC0, (0x3ff << 20) | (0x3ff << 10) | 0x3ff);
			VSYNC_WR_DV_REG(VPP_VD1_CLIP_MISC1, 0);
			video_effect_bypass(0);

			if (is_meson_gxm()) VSYNC_WR_DV_REG(VPP_DOLBY_CTRL, dolby_ctrl_backup);

			// always vd2 to vpp and bypass core 1
			viu_misc_ctrl_backup |= (VSYNC_RD_DV_REG(VIU_MISC_CTRL1) & 2);
			if (is_meson_gxm()) {
				if ((VSYNC_RD_DV_REG(VIU_MISC_CTRL1) & (0xff << 8)) != 0) {
					// sometimes misc_ctrl_backup didn't record afbc bits, need update afbc bit8~bit15 to 0x90
					viu_misc_ctrl_backup |= ((viu_misc_ctrl_backup & 0xFFFF90FF) | 0x9000);
				}
			}

			VSYNC_WR_DV_REG(VIU_MISC_CTRL1, viu_misc_ctrl_backup | (3 << 16));
			VSYNC_WR_DV_REG(VPP_MATRIX_CTRL, vpp_matrix_backup);
			VSYNC_WR_DV_REG(VPP_DUMMY_DATA1, vpp_dummy1_backup);
		}

		frame_count = 0;
		dv_hdr10_l1_reset();
		if (!++dv_output_generation)
			dv_output_generation = 1;
		dv_core_output_generation = 0;
		dv_packet_output_generation = 0;
		dv_core_output_mode = -1;
		vsif_hold_active = false;
		core1_disp_hsize = 0;
		core1_disp_vsize = 0;
		dolby_vision_on = false;
		force_reset_core2 = true;
		dolby_vision_core2_on_cnt = 0;
		dolby_vision_on_in_uboot = false;
		dolby_vision_core1_on = false;
		dolby_vision_core1_on_cnt = 0;
		dolby_vision_wait_on = false;
		dolby_vision_wait_init = false;
		dolby_vision_wait_count = 0;
		dolby_vision_status = BYPASS_PROCESS;
		dolby_vision_target_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
		dolby_vision_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
		dolby_vision_src_format = 0;
		dolby_vision_on_count = 0;
		dolby_vision_enable = 0;
		cur_csc_type[VD1_PATH] = VPP_MATRIX_NULL;
		spin_lock(&dv_l1_cache_lock);
		memset(&dv_pending_out_meta, 0, sizeof(dv_pending_out_meta));
		memset(&dv_applied_out_meta, 0, sizeof(dv_applied_out_meta));
		spin_unlock(&dv_l1_cache_lock);

		// clean mute flag for next time dv on
		dolby_vision_flags &= ~FLAG_MUTE;

		if ((debug_dolby & 2) && (dolby_vision_flags & FLAG_TOGGLE_FRAME))
			pr_dolby_dbg("clear stale TOGGLE_FRAME at DV teardown\n");
		dolby_vision_flags &= ~(FLAG_TOGGLE_FRAME | FLAG_FORCE_HDMI_PKT);

		if (!is_meson_gxm() && !is_meson_txlx()) {
			hdr_osd_off();
			hdr_vd1_off();
			hdr_osd_invalidate();
		}
	}
}

void enable_dolby_vision(int enable)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_output_lock, flags);
	if (!enable || (dolby_vision_enable && dv_core_output_generation == dv_output_generation))
		dv_enable_locked(enable);
	spin_unlock_irqrestore(&dv_output_lock, flags);
}

static void dv_disable_if_bypass(void)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_output_lock, flags);
	if (dolby_vision_enable && dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS)
		dv_enable_locked(0);
	spin_unlock_irqrestore(&dv_output_lock, flags);
}

/* dolby vision enhanced layer receiver */

#define DVEL_RECV_NAME "dvel"

static inline void dvel_vf_put(struct vframe_s *vf)
{
	struct vframe_provider_s *vfp = vf_get_provider(DVEL_RECV_NAME);
	int event = 0;

	if (vfp) {
		vf_put(vf, DVEL_RECV_NAME);
		event |= VFRAME_EVENT_RECEIVER_PUT;
		vf_notify_provider(DVEL_RECV_NAME, event, NULL);
	}
}

static inline struct vframe_s *dvel_vf_peek(void)
{
	return vf_peek(DVEL_RECV_NAME);
}

static inline struct vframe_s *dvel_vf_get(void)
{
	int event = 0;
	struct vframe_s *vf = vf_get(DVEL_RECV_NAME);

	if (vf) {
		event |= VFRAME_EVENT_RECEIVER_GET;
		vf_notify_provider(DVEL_RECV_NAME, event, NULL);
	}
	return vf;
}

static struct vframe_s *dv_vf[16][2];
static void *metadata_parser;
static bool metadata_parser_reset_flag;
static char meta_buf[1024];
static bool dvel_provider_is_dveldec;

static int dvel_receiver_event_fun(int type, void *data, void *arg)
{
	char *provider_name = (char *)data;
	int i;
	unsigned long flags;

	if (type == VFRAME_EVENT_PROVIDER_UNREG) {
		dv_std_ycc_invalidate_source();
		if (debug_dolby & 2) pr_info("%s, provider %s unregistered\n", __func__, provider_name);
		dvel_provider_is_dveldec = false;
		spin_lock_irqsave(&dovi_lock, flags);
		for (i = 0; i < 16; i++) {
			if (dv_vf[i][0]) {
				if (dv_vf[i][1])
					dvel_vf_put(dv_vf[i][1]);
				dv_vf[i][1] = NULL;
			}
			dv_vf[i][0] = NULL;
		}

		spin_unlock_irqrestore(&dovi_lock, flags);
		if (!READ_ONCE(xbmc_dv_hdr10_for_dv_ll)) {
			spin_lock_irqsave(&vsvdb_lock, flags);
			memset(&hdr10_data, 0, sizeof(hdr10_data));
			xbmc_dv_hdr10_for_dv_ll_inject_num = 0;
			spin_unlock_irqrestore(&vsvdb_lock, flags);
		}
		memset(&hdr10_param, 0, sizeof(hdr10_param));
		frame_count = 0;
		setting_update_count = 0;
		crc_count = 0;
		crc_bypass_count = 0;
		dolby_vision_el_disable = false;
		return -1;
	} else if (type == VFRAME_EVENT_PROVIDER_QUREY_STATE) {
		return RECEIVER_ACTIVE;
	} else if (type == VFRAME_EVENT_PROVIDER_REG) {
		dv_std_ycc_invalidate_source();
		if (debug_dolby & 2) pr_info("%s, provider %s registered\n", __func__, provider_name);
		dvel_provider_is_dveldec = provider_name && !strcmp(provider_name, "dveldec");
		spin_lock_irqsave(&dovi_lock, flags);
		for (i = 0; i < 16; i++)
			dv_vf[i][0] = dv_vf[i][1] = NULL;
		spin_unlock_irqrestore(&dovi_lock, flags);
		if (!READ_ONCE(xbmc_dv_hdr10_for_dv_ll)) {
			spin_lock_irqsave(&vsvdb_lock, flags);
			memset(&hdr10_data, 0, sizeof(hdr10_data));
			xbmc_dv_hdr10_for_dv_ll_inject_num = 0;
			spin_unlock_irqrestore(&vsvdb_lock, flags);
		}
		memset(&hdr10_param, 0, sizeof(hdr10_param));
		frame_count = 0;
		setting_update_count = 0;
		crc_count = 0;
		crc_bypass_count = 0;
		dolby_vision_el_disable = false;
	}
	return 0;
}

static const struct vframe_receiver_op_s dvel_vf_receiver = {
	.event_cb = dvel_receiver_event_fun
};

static struct vframe_receiver_s dvel_vf_recv;

void dolby_vision_init_receiver(void *pdev)
{
	ulong alloc_size;
	int i;

	if (debug_dolby & 2) pr_info("%s(%s)\n", __func__, DVEL_RECV_NAME);
	vf_receiver_init(&dvel_vf_recv, DVEL_RECV_NAME, &dvel_vf_receiver, &dvel_vf_recv);
	vf_reg_receiver(&dvel_vf_recv);
	if (debug_dolby & 2) pr_info("%s: %s\n", __func__, dvel_vf_recv.name);
	dovi_pdev = (struct platform_device *)pdev;
	alloc_size = dma_size;
	alloc_size = (alloc_size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
	dma_vaddr = dma_alloc_coherent(&dovi_pdev->dev, alloc_size, &dma_paddr, GFP_KERNEL);
	for (i = 0; i < 2; i++) {
		md_buf[i] = vmalloc(MD_BUF_SIZE);
		if (md_buf[i])
			memset(md_buf[i], 0, MD_BUF_SIZE);
		comp_buf[i] = vmalloc(COMP_BUF_SIZE);
		if (comp_buf[i])
			memset(comp_buf[i], 0, COMP_BUF_SIZE);
		drop_md_buf[i] = vmalloc(MD_BUF_SIZE);
		if (drop_md_buf[i])
			memset(drop_md_buf[i], 0, MD_BUF_SIZE);
		drop_comp_buf[i] = vmalloc(COMP_BUF_SIZE);
		if (drop_comp_buf[i])
			memset(drop_comp_buf[i], 0, COMP_BUF_SIZE);
	}
	synth_snap_md_buf = vmalloc(MD_BUF_SIZE);
	if (synth_snap_md_buf)
		memset(synth_snap_md_buf, 0, MD_BUF_SIZE);
	synth_snap_comp_buf = vmalloc(COMP_BUF_SIZE);
	if (synth_snap_comp_buf)
		memset(synth_snap_comp_buf, 0, COMP_BUF_SIZE);
}

static void dv_l1_discard_parsed_metadata(void)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	dv_l1_clear_last_synth_locked();
	dv_l1_invalidate_meta_for_session_locked(0);
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
}

void dolby_vision_clear_buf(void)
{
	int i;
	unsigned long flags;

	spin_lock_irqsave(&dovi_lock, flags);
	for (i = 0; i < 16; i++) {
		dv_vf[i][0] = NULL;
		dv_vf[i][1] = NULL;
	}
	spin_unlock_irqrestore(&dovi_lock, flags);
	/* The receiver may flush on the first frame already analyzed by the
	 * new provider. Decoders retire the old analysis session on reset, so
	 * discard parsed metadata here and retain frame-matched measurements.
	 */
	dv_l1_discard_parsed_metadata();
}

#define MAX_FILENAME_LENGTH 64
static const char comp_file[] = "%s_comp.%04d.reg";
static const char dm_reg_core1_file[] = "%s_dm_core1.%04d.reg";
static const char dm_reg_core2_file[] = "%s_dm_core2.%04d.reg";
static const char dm_reg_core3_file[] = "%s_dm_core3.%04d.reg";
static const char dm_lut_core1_file[] = "%s_dm_core1.%04d.lut";
static const char dm_lut_core2_file[] = "%s_dm_core2.%04d.lut";

static void dump_struct(void *structure,
			int struct_length,
			const char file_string[],
			int frame_nr)
{
	char fn[MAX_FILENAME_LENGTH];
	struct file *fp;
	loff_t pos = 0;
	mm_segment_t old_fs = get_fs();

	if (frame_nr == 0)
		return;
	set_fs(KERNEL_DS);
	snprintf(fn, MAX_FILENAME_LENGTH, file_string,
		 "/data/tmp/tmp", frame_nr - 1);
	fp = filp_open(fn, O_RDWR | O_CREAT, 0666);
	if (!fp) {
		pr_info("Error open file for writing NULL\n");
	} else {
		vfs_write(fp, structure, struct_length, &pos);
		vfs_fsync(fp, 0);
		filp_close(fp, NULL);
	}
	set_fs(old_fs);
}

void dolby_vision_dump_struct(void)
{
  dump_struct(&dovi_setting.dm_reg1, sizeof(dovi_setting.dm_reg1), dm_reg_core1_file, frame_count);

  if (dovi_setting.el_flag)
    dump_struct(&dovi_setting.comp_reg, sizeof(dovi_setting.comp_reg), comp_file, frame_count);

  if (!is_graphics_output_off())
    dump_struct(&dovi_setting.dm_reg2, sizeof(dovi_setting.dm_reg2), dm_reg_core2_file, frame_count);

  dump_struct(&dovi_setting.dm_reg3, sizeof(dovi_setting.dm_reg3), dm_reg_core3_file, frame_count);
  dump_struct(&dovi_setting.dm_lut1, sizeof(dovi_setting.dm_lut1), dm_lut_core1_file, frame_count);

  if (!is_graphics_output_off())
    dump_struct(&dovi_setting.dm_lut2, sizeof(dovi_setting.dm_lut2), dm_lut_core2_file, frame_count);

  if (debug_dolby & 2) pr_dolby_dbg("setting for frame %d dumped\n", frame_count);
}

static void dump_setting
	(struct dovi_setting_s *setting,
	 int frame_cnt, int debug_flag)
{

	if ((debug_flag & 0x10) && dump_enable && 0) {

		dump_u32_buffer("core1",    (u32 *)&setting->dm_reg1, 27, false);
		dump_u32_buffer("composer", (u32 *)&setting->comp_reg, 173, false);

		if (is_meson_gxm()) {

			dump_reg_range("core1 swap", DOLBY_CORE1_CLKGATE_CTRL, DOLBY_CORE1_DMA_PORT);
			dump_reg_range("core1 real reg", DOLBY_CORE1_REG_START, DOLBY_CORE1_REG_START + 5);
			dump_reg_range("core1 composer real reg", DOLBY_CORE1_REG_START + 50, DOLBY_CORE1_REG_START + 50 + 172);

		} else if (is_meson_txlx_stbmode()) {

			dump_reg_range("core1 swap", DOLBY_CORE1_CLKGATE_CTRL, DOLBY_CORE1_DMA_PORT);
			dump_reg_range("core1 real reg", DOLBY_CORE1_REG_START, DOLBY_CORE1_REG_START + 5);

		}
	}

	if ((debug_flag & 0x20) && dump_enable) {

		dump_u32_buffer("core1 lut tm_lut_i", (u32 *)&setting->dm_lut1.tm_lut_i, 256, true);
		dump_u32_buffer("core1 lut tm_lut_s", (u32 *)&setting->dm_lut1.tm_lut_s, 256, true);
		dump_u32_buffer("core1 lut sm_lut_i", (u32 *)&setting->dm_lut1.sm_lut_i, 256, true);
		dump_u32_buffer("core1 lut sm_lut_s", (u32 *)&setting->dm_lut1.sm_lut_s, 256, true);
		dump_u32_buffer("core1 lut g_2_l", (u32 *)&setting->dm_lut1.g_2_l, 256, true);
	}

	if ((debug_flag & 0x10) && dump_enable && !is_graphics_output_off()) {

		dump_u32_buffer("core2", (u32 *)&setting->dm_reg2, 24, false);

		dump_reg_range("core2 swap", DOLBY_CORE2A_CLKGATE_CTRL, DOLBY_CORE2A_DMA_PORT);
		dump_reg_range("core2 real reg", DOLBY_CORE2A_REG_START, DOLBY_CORE2A_REG_START + 5);
	}

	if ((debug_flag & 0x20) && dump_enable && !is_graphics_output_off()) {

		dump_u32_buffer("core2 lut tm_lut_i", (u32 *)&setting->dm_lut2.tm_lut_i, 256, true);
		dump_u32_buffer("core2 lut tm_lut_s", (u32 *)&setting->dm_lut2.tm_lut_s, 256, true);
		dump_u32_buffer("core2 lut sm_lut_i", (u32 *)&setting->dm_lut2.sm_lut_i, 256, true);
		dump_u32_buffer("core2 lut sm_lut_s", (u32 *)&setting->dm_lut2.sm_lut_s, 256, true);
		dump_u32_buffer("core2 lut g_2_l",
			dv_direct_hw_lut_valid ? (u32 *)&dv_direct_hw_lut.g_2_l : (u32 *)&setting->dm_lut2.g_2_l,
			256, true);

	}

	if ((debug_flag & 0x10) && dump_enable) {

		dump_u32_buffer("core3", (u32 *)&setting->dm_reg3, 26, false);

		dump_reg_range("core3 swap", DOLBY_CORE3_CLKGATE_CTRL, DOLBY_CORE3_OUTPUT_CSC_CRC);
		dump_reg_range("core3 real reg 1", DOLBY_CORE3_REG_START, DOLBY_CORE3_REG_START + 67);
		dump_reg_range("core3 real reg 2", DOLBY_CORE3_REG_START + 0xf8, DOLBY_CORE3_REG_START + 0xfe);
	}

	if ((debug_flag & 0x40) && dump_enable && dolby_vision_mode <= DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL) {

		dump_u32_buffer("core3_meta", setting->md_reg3.raw_metadata, setting->md_reg3.size, false);
	}
}

void dolby_vision_dump_setting(int debug_flag)
{
	if (debug_dolby & 2) pr_dolby_dbg("\n====== setting for frame %d ======\n", frame_count);
	dump_setting(&new_dovi_setting, frame_count, debug_flag);
	if (debug_dolby & 2) pr_dolby_dbg("=== setting for frame %d dumped ===\n\n", frame_count);
}

static int sink_support_dolby_vision_uhd(const struct vinfo_s *vinfo, bool uhd_high_fps)
{
	if (dolby_vision_flags & FLAG_DISABLE_DOVI_OUT)
		return 0;

	if (!((sink_hdr_support(vinfo) & DV_SUPPORT) >> DV_SUPPORT_SHF))
		return 0;

	if (vinfo && uhd_high_fps && !vinfo->vout_device->dv_info->sup_2160p60hz)
		return 0;

	return 1;
}

static int sink_support_dolby_vision(const struct vinfo_s *vinfo, struct vframe_s *vf)
{
	return sink_support_dolby_vision_uhd(vinfo,
		vf && vf->width >= 3840 && vf->height == 2160 && vf->duration < 3200);
}

static int sink_support_hdr(const struct vinfo_s *vinfo)
{
	return sink_hdr_support(vinfo) & HDR_SUPPORT;
}

static int sink_support_hdr10_plus(const struct vinfo_s *vinfo)
{
	return sink_hdr_support(vinfo) & HDRP_SUPPORT;
}

static int current_hdr_cap = -1; /* should set when probe */
static int current_sink_available;

static int is_policy_changed(void)
{
  int ret = 0;

  if (last_dolby_vision_policy != dolby_vision_policy) { // handle policy change
    if (debug_dolby & 2) pr_dolby_dbg("policy changed %d->%d\n", last_dolby_vision_policy, dolby_vision_policy);
    last_dolby_vision_policy = dolby_vision_policy;
    ret |= 1;
  }

  if (last_dolby_vision_ll_policy != dolby_vision_ll_policy) { // handle ll policy change when dolby on
    if (dolby_vision_on) {
      if (debug_dolby & 2) pr_dolby_dbg("ll policy changed %d->%d\n", last_dolby_vision_ll_policy, dolby_vision_ll_policy);
      last_dolby_vision_ll_policy = dolby_vision_ll_policy;
      ret |= 2;
    }
  }

  if (last_dolby_vision_hdr10_policy != dolby_vision_hdr10_policy) { // handle hdr policy change
    if (debug_dolby & 2) pr_dolby_dbg("hdr10 policy changed %d->%d\n", last_dolby_vision_hdr10_policy, dolby_vision_hdr10_policy);
    last_dolby_vision_hdr10_policy = dolby_vision_hdr10_policy;
    ret |= 4;
  }

  return ret;
}

static bool vf_is_hdr10_plus(struct vframe_s *vf);
static bool vf_is_hdr10(struct vframe_s *vf);
static bool vf_is_hlg(struct vframe_s *vf);
static bool is_mvc_frame(struct vframe_s *vf);

static const char * const input_str[] = {
	"NONE",
	"HDR",
	"HDR+",
	"DOVI",
	"PRIME",
	"HLG",
	"SDR",
	"MVC",
	"CUVA"
};

static void update_src_format
	(enum signal_format_enum src_format, struct vframe_s *vf)
{
	unsigned int cur_format = READ_ONCE(dolby_vision_src_format);
	unsigned int new_format;

	if (src_format == FORMAT_DOVI ||
	    src_format == FORMAT_DOVI_LL) {
		new_format = 3;
	} else if (src_format == FORMAT_CUVA) {
		new_format = 8;
	} else if (!vf) {
		return;
	} else if (vf_is_hlg(vf)) {
		new_format = 5;
	} else if (vf_is_hdr10_plus(vf)) {
		new_format = 2;
	} else if (vf_is_hdr10(vf)) {
		new_format = 1;
	} else if (is_mvc_frame(vf)) {
		new_format = 7;
	} else {
		new_format = 6;
	}

	if (cur_format == new_format)
		return;
	WRITE_ONCE(dolby_vision_src_format, new_format);
	if (debug_dolby & 2)
		pr_dolby_dbg("update src fmt: %s => %s, signal_type 0x%x, src fmt %d\n",
			     cur_format < ARRAY_SIZE(input_str) ?
			     input_str[cur_format] : "UNKNOWN",
			     input_str[new_format], vf ? vf->signal_type : 0,
			     src_format);
}

int get_dolby_vision_src_format(void)
{
	return dolby_vision_src_format;
}
EXPORT_SYMBOL(get_dolby_vision_src_format);

static enum signal_format_enum get_cur_src_format(void)
{
	int cur_format = dolby_vision_src_format;
	enum signal_format_enum ret = FORMAT_SDR;

	switch (cur_format) {
	case 1: /* HDR10 */
		ret = FORMAT_HDR10;
		break;
	case 2: /* HDR10+ */
		ret = FORMAT_HDR10PLUS;
		break;
	case 3: /* DOVI */
		ret = FORMAT_DOVI;
		break;
	case 5: /* HLG */
		ret = FORMAT_HLG;
		break;
	case 6: /* SDR */
		ret = FORMAT_SDR;
		break;
	case 7: /* MVC */
		ret = FORMAT_MVC;
		break;
	case 8: /* CUVA */
		ret = FORMAT_CUVA;
		break;
	default:
		break;
	}
	return ret;
}

static inline int mode_check(int *mode, unsigned int check_mode, enum signal_format_enum src_format, char* log)
{
  if (dolby_vision_mode != check_mode) {
    if (debug_dolby) {
      const char* mode_name = (check_mode < 6) ? dv_mode_str[check_mode] : "UNKNOWN";
      const char* src_name =
       (src_format == FORMAT_INVALID)   ? "INVALID" :
       (src_format == FORMAT_DOVI)      ? "DOVI" :
       (src_format == FORMAT_HDR10)     ? "HDR10" :
       (src_format == FORMAT_SDR)       ? "SDR" :
       (src_format == FORMAT_DOVI_LL)   ? "DOVI_LL" :
       (src_format == FORMAT_HLG)       ? "HLG" :
       (src_format == FORMAT_HDR10PLUS) ? "HDR10PLUS" :
       (src_format == FORMAT_SDR_2020)  ? "SDR_2020" :
       (src_format == FORMAT_MVC)       ? "MVC" :
       (src_format == FORMAT_CUVA)      ? "CUVA" : "UNKNOWN";
       pr_dolby_dbg("%s, %s -> %s\n", src_name, log, mode_name);
    }
    *mode = check_mode;
    return 1;
  }
  return 0;
}

static int dolby_vision_policy_process
	(int *mode, enum signal_format_enum src_format, struct vframe_s *vf)
{
	const struct vinfo_s *vinfo;

	if (!dolby_vision_enable || !p_funcs_stb)
		return 0;

	if (src_format == FORMAT_MVC)
		return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "dovi output");

	if (vf) {
		struct dv_hdr_route route = {};

		if (dv_hdr_resolve(vf, &route)) {
			if (!dv_hdr_wire_ready(&route, DV_HDR_WIRE_CHECK))
				return 0;
			return mode_check(mode, dv_hdr_engine_mode(&route), src_format,
					  "frame HDR policy");
		}
	}
	if (src_format == FORMAT_CUVA)
		return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "dovi output");

	vinfo = get_current_vinfo();
	if (src_format == FORMAT_HLG &&
	    !dv_can_use_new_blob(vinfo, READ_ONCE(xbmc_dv_vp)))
		return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "HLG backend unavailable");

	if (dolby_vision_policy == DOLBY_VISION_FORCE_OUTPUT_MODE)
		return mode_check(mode, *mode, src_format, "dovi output");

	if ((efuse_mode == 1) && !dolby_vision_efuse_bypass) // bypass dv_mode with efuse
		return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "efuse");

	if (dolby_vision_policy == DOLBY_VISION_FOLLOW_SINK) {

		if ((src_format == FORMAT_HLG &&
		     !(dolby_vision_hdr10_policy & HLG_BY_DV_F_SINK)) ||
		    (src_format == FORMAT_HDR10PLUS && !(dolby_vision_hdr10_policy & HDRP_BY_DV)))
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "dovi output");

		// if vpp is playing hlg/hdr10+ dolby need bypass at this time
		if (cur_csc_type[VD1_PATH] != 0xffff && (get_hdr_module_status(VD1_PATH) == HDR_MODULE_ON))
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "hdr module on, dovi output");

		if (vinfo && sink_support_dolby_vision(vinfo, vf)) // TV support DOVI, All -> DOVI
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL, src_format, "dovi output");

		if (vinfo && sink_support_hdr(vinfo)) // TV support HDR, All -> HDR
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_HDR10, src_format, "dovi output");

		if (src_format == FORMAT_DOVI || src_format == FORMAT_DOVI_LL) // TV SDR, DOVI to SDR
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_SDR8, src_format, "dovi output");

		if (src_format == FORMAT_HDR10) {	// TV SDR, HDR Handling
			if (dolby_vision_hdr10_policy & HDR_BY_DV_F_SINK) // HDR10 to SDR
				return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_SDR8, src_format, "dovi output");

			if (dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS) // HDR bypass
				return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "dovi output");
		}

		if (is_meson_g12b_cpu() || is_meson_g12a_cpu()) // dv cores keep on if in sdr mode :: SDR to SDR
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_SDR8, src_format, "dovi output");

		if (dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS) // All bypass
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "dovi output");

		return 0;
	}

	if (dolby_vision_policy == DOLBY_VISION_FOLLOW_SOURCE) {

		if ((cur_csc_type[VD1_PATH] != 0xffff) && (get_hdr_module_status(VD1_PATH) == HDR_MODULE_ON) &&
		    (!((src_format == FORMAT_DOVI) || (src_format == FORMAT_DOVI_LL)))) // bypass dolby incase VPP is not in sdr mode
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "hdr module on, dovi output");

		if ((src_format == FORMAT_DOVI) || (src_format == FORMAT_DOVI_LL)) { // DOVI source

			if (vinfo && sink_support_dolby_vision(vinfo, vf))  // TV support DOVI, DOVI -> DOVI
				return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL, src_format, "dovi output");

			if (vinfo && sink_support_hdr(vinfo)) // TV support HDR, DOVI -> HDR
				return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_HDR10, src_format, "dovi output");

			// TV not support DOVI and HDR, DOVI -> SDR
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_SDR10, src_format, "dovi output");
		}

		if ((src_format == FORMAT_HDR10) && (dolby_vision_hdr10_policy & HDR_BY_DV_F_SRC)) {

			if (vinfo && sink_support_hdr(vinfo)) // TV support HDR, HDR -> HDR
				return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_HDR10, src_format, "dovi output");

			// HDR10 to SDR
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_SDR8, src_format, "dovi output");
		}

		if (dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS) // All bypass
			return mode_check(mode, DOLBY_VISION_OUTPUT_MODE_BYPASS, src_format, "dovi output");

		return 0;
	}

	return 0;
}

static char dv_provider[32] = "dvbldec";
static bool dv_provider_is_dvbldec = true;
static bool dv_provider_changed;

void dolby_vision_set_provider(char *prov_name)
{
	if (prov_name && strlen(prov_name) < 32) {
		if (strcmp(dv_provider, prov_name)) {
			dv_std_ycc_invalidate_source();
			strcpy(dv_provider, prov_name);
			dv_provider_is_dvbldec = !strcmp(dv_provider, "dvbldec");
			dv_provider_changed = true;
			if (debug_dolby & 2) pr_dolby_dbg("provider changed to %s\n", dv_provider);
		}
	}
}
EXPORT_SYMBOL(dolby_vision_set_provider);

/* 0: no dv, 1: dv std, 2: dv ll */
int is_dovi_frame(struct vframe_s *vf)
{
	struct provider_aux_req_s req;
	const u8 *data;
	u32 remaining;
	struct av1_aux_record record;
	enum vframe_signal_fmt_e fmt;

	if (!vf) return 0;

	fmt = get_vframe_src_fmt(vf);
	if (fmt == VFRAME_SIGNAL_FMT_DOVI) return true;

	if (fmt != VFRAME_SIGNAL_FMT_INVALID) return false;

	req.vf = vf;
	req.bot_flag = 0;
	req.aux_buf = NULL;
	req.aux_size = 0;
	req.dv_enhance_exist = 0;
	req.low_latency = 0;

	if (vf->source_type == VFRAME_SOURCE_TYPE_OTHERS) {
		if (dv_provider_is_dvbldec)
			vf_notify_provider_by_name
				(dv_provider,
				 VFRAME_EVENT_RECEIVER_GET_AUX_DATA,
				 (void *)&req);
		if (req.dv_enhance_exist) return 1;
		if (!req.aux_buf || req.aux_size <= 0) return 0;
		data = (const u8 *)req.aux_buf;
		remaining = req.aux_size;
		while (av1_aux_next(&data, &remaining, &record)) {
			if ((record.type == DV_SEI && record.size) ||
			    av1_aux_dovi_rpu_size(&record))
				return 1;
		}
	}
	return 0;
}
EXPORT_SYMBOL(is_dovi_frame);

static bool dv_provider_needs_el(struct vframe_s *vf)
{
	struct provider_aux_req_s req;
	enum vframe_signal_fmt_e fmt;

	if (!vf)
		return false;

	fmt = get_vframe_src_fmt(vf);
	/* valid src_fmt = DOVI or invalid src_fmt will check dual layer */
	/* otherwise, it certainly is a non-dv vframe */
	if (fmt != VFRAME_SIGNAL_FMT_DOVI &&
	    fmt != VFRAME_SIGNAL_FMT_INVALID)
		return false;

	req.vf = vf;
	req.bot_flag = 0;
	req.aux_buf = NULL;
	req.aux_size = 0;
	req.dv_enhance_exist = 0;

	if (vf->source_type == VFRAME_SOURCE_TYPE_OTHERS) {
		if (dv_provider_is_dvbldec)
			vf_notify_provider_by_name(dv_provider,
			 VFRAME_EVENT_RECEIVER_GET_AUX_DATA,
			 (void *)&req);
		if (req.dv_enhance_exist)
			return true;
	}
	return false;
}

bool is_dovi_dual_layer_frame(struct vframe_s *vf)
{
	return (!is_meson_sc2() || enable_fel) && dv_provider_needs_el(vf);
}
EXPORT_SYMBOL(is_dovi_dual_layer_frame);

#define signal_color_primaries ((vf->signal_type >> 16) & 0xff)
#define signal_transfer_characteristic ((vf->signal_type >> 8) & 0xff)

static bool vf_is_hlg(struct vframe_s *vf)
{
	return vf && dv_hdr_frame_transfer(vf) == 18;
}

static bool vf_is_hdr10(struct vframe_s *vf)
{
	return ((signal_transfer_characteristic == 16) &&
	        ((signal_color_primaries == 9) ||
	         (signal_color_primaries == 2)));
}

static bool vf_is_hdr10_plus(struct vframe_s *vf)
{
	return ((signal_transfer_characteristic == 0x30 ||
		 (signal_transfer_characteristic == 16 &&
		  (vf->dyn_hdr_present_mask & VFRAME_DYN_HDR_HDR10P))) &&
	        ((signal_color_primaries == 9) ||
	         (signal_color_primaries == 2)));
}

static bool is_mvc_frame(struct vframe_s *vf)
{
	if (!vf) return false;

	return (vf->type & VIDTYPE_MVC);
}

static bool is_cuva_frame(struct vframe_s *vf)
{
	if (!vf) return false;

	return (vf->signal_type & BIT(31)) ||
	       (vf->dyn_hdr_present_mask & VFRAME_DYN_HDR_CUVA);
}

static bool is_hlg_frame(struct vframe_s *vf)
{
	if (!vf) return false;

	return (((get_dolby_vision_hdr_policy() & HDR_BY_DV_F_SRC) == 0) &&
	         (vf_is_hlg(vf)));
}

static bool is_hdr10plus_frame(struct vframe_s *vf)
{
	if (!vf) return false;

	// Return true if:
	// 1. Content is HDR10+
	// 2. Sink supports HDR10+
	// 3. Not using DV policy to process HDR10+ content
	return (vf_is_hdr10_plus(vf) &&
	        sink_support_hdr10_plus(get_current_vinfo()) &&
	        !(dolby_vision_hdr10_policy & HDRP_BY_DV));
}

static bool is_hdr10_frame(struct vframe_s *vf)
{
	if (!vf) return false;

	// Return true if:
	// 1. Content is native HDR10, OR
	// 2. Content is HDR10+ AND either:
	//    a. Sink doesn't support HDR10+, OR
	//    b. DV policy is set to handle HDR10+ as HDR10
	return ((vf_is_hdr10(vf) && !vf_is_hdr10_plus(vf)) ||
	        (vf_is_hdr10_plus(vf) &&
	         ((!sink_support_hdr10_plus(get_current_vinfo())) ||
	          (dolby_vision_hdr10_policy & HDRP_BY_DV))));
}

static enum signal_format_enum dv_legacy_base_format(struct vframe_s *vf)
{
	if (is_cuva_frame(vf))
		return FORMAT_CUVA;
	if (vf_is_hlg(vf))
		return FORMAT_HLG;
	if (is_hdr10plus_frame(vf))
		return FORMAT_HDR10PLUS;
	if (is_hdr10_frame(vf))
		return FORMAT_HDR10;
	if (is_mvc_frame(vf))
		return FORMAT_MVC;
	return FORMAT_SDR;
}

static void dolby_vision_set_wait(int mode, bool init)
{
	unsigned long flags;

	spin_lock_irqsave(&dv_output_lock, flags);
	if (dolby_vision_enable) {
		if (mode != DOLBY_VISION_OUTPUT_MODE_BYPASS &&
		    dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS) {
			if (init)
				dolby_vision_wait_init = true;
			dolby_vision_wait_on = true;
		}
		dolby_vision_target_mode = mode;
	}
	spin_unlock_irqrestore(&dv_output_lock, flags);
}

int dolby_vision_check_mvc(struct vframe_s *vf)
{
	int mode;

	if (is_mvc_frame(vf) && dolby_vision_on) {
		/* mvc source, but dovi enabled, need bypass dv */
		mode = dolby_vision_mode;
		if (dolby_vision_policy_process(&mode, FORMAT_MVC, vf)) {
			dolby_vision_set_wait(mode, false);
			return 1;
		}
	}
	return 0;
}
EXPORT_SYMBOL(dolby_vision_check_mvc);

int dolby_vision_check_hlg(struct vframe_s *vf)
{
	int mode;

	if (!is_dovi_frame(vf) && is_hlg_frame(vf) && !dolby_vision_on) {
		/* hlg source, but dovi not enabled */
		mode = dolby_vision_mode;
		if (dolby_vision_policy_process(&mode, FORMAT_HLG, vf)) {
			dolby_vision_set_wait(mode, false);
			return 1;
		}
	}
	return 0;
}
EXPORT_SYMBOL(dolby_vision_check_hlg);

int dolby_vision_check_hdr10plus(struct vframe_s *vf)
{
	int mode;

	if (!is_dovi_frame(vf) && is_hdr10plus_frame(vf) && !dolby_vision_on) {
		/* hdr10+ source, but dovi not enabled */
		mode = dolby_vision_mode;
		if (dolby_vision_policy_process(&mode, FORMAT_HDR10PLUS, vf)) {
			dolby_vision_set_wait(mode, false);
			return 1;
		}
	}
	return 0;
}
EXPORT_SYMBOL(dolby_vision_check_hdr10plus);

int dolby_vision_check_cuva(struct vframe_s *vf)
{
	int mode;

	if (is_cuva_frame(vf) && !dolby_vision_on) {
		/* dovi source, but dovi not enabled */
		mode = dolby_vision_mode;
		if (dolby_vision_policy_process(&mode, FORMAT_CUVA, vf)) {
			dolby_vision_set_wait(mode, false);
			return 1;
		}
	}
	return 0;
}
EXPORT_SYMBOL(dolby_vision_check_cuva);

int dolby_vision_check_hdr10(struct vframe_s *vf)
{
	int mode;

	if (!is_dovi_frame(vf) && is_hdr10_frame(vf) && !dolby_vision_on) {
		/* hdr10 source, but dovi not enabled */
		mode = dolby_vision_mode;
		if (dolby_vision_policy_process(&mode, FORMAT_HDR10, vf)) {
			dolby_vision_set_wait(mode, false);
			return 1;
		}
	}
	return 0;
}
EXPORT_SYMBOL(dolby_vision_check_hdr10);

void dolby_vision_vf_put(struct vframe_s *vf)
{
	int i;

	if (vf)
		for (i = 0; i < 16; i++) {
			if (dv_vf[i][0] == vf) {
				if (dv_vf[i][1]) {
					if (debug_dolby & 0x100)
						pr_dolby_dbg("put bl(%p-%lld) with el(%p-%lld)\n",
									vf, vf->pts_us64,
									dv_vf[i][1],
									dv_vf[i][1]->pts_us64);
					dvel_vf_put(dv_vf[i][1]);
				} else if (debug_dolby & 0x100) {
					pr_dolby_dbg("--- put bl(%p-%lld) ---\n", vf, vf->pts_us64);
				}
				dv_vf[i][0] = NULL;
				dv_vf[i][1] = NULL;
			}
		}
}
EXPORT_SYMBOL(dolby_vision_vf_put);

struct vframe_s *dolby_vision_vf_peek_el(struct vframe_s *vf)
{
	int i;

	if (dolby_vision_flags && (p_funcs_stb)) {
		for (i = 0; i < 16; i++) {
			if (dv_vf[i][0] == vf) {
				if (dv_vf[i][1] &&
				    dolby_vision_status == BYPASS_PROCESS &&
				    !is_dolby_vision_on())
					dv_vf[i][1]->type |= VIDTYPE_VD2;
				return dv_vf[i][1];
			}
		}
	}
	return NULL;
}
EXPORT_SYMBOL(dolby_vision_vf_peek_el);

static void dolby_vision_vf_add(struct vframe_s *vf, struct vframe_s *el_vf)
{
	int i;

	for (i = 0; i < 16; i++) {
		if (!dv_vf[i][0]) {
			dv_vf[i][0] = vf;
			dv_vf[i][1] = el_vf;
			return;
		}
	}
	if (el_vf)
		dvel_vf_put(el_vf);
}

static int dolby_vision_vf_check(struct vframe_s *vf)
{
	int i;

	for (i = 0; i < 16; i++) {
		if (dv_vf[i][0] == vf) {
			if (debug_dolby & 0x100) {
				if (dv_vf[i][1])
					pr_dolby_dbg("=== bl(%p-%lld) with el(%p-%lld) toggled ===\n",
						     vf,
						     vf->pts_us64,
						     dv_vf[i][1],
						     dv_vf[i][1]->pts_us64);
				else
					pr_dolby_dbg("=== bl(%p-%lld) toggled ===\n",
						     vf,
						     vf->pts_us64);
			}
			return 0;
		}
	}
	return 1;
}

enum dv_hdr_el_match {
	DV_HDR_EL_EMPTY,
	DV_HDR_EL_UNMATCHED,
	DV_HDR_EL_MATCHED,
};

static enum dv_hdr_el_match dv_hdr_find_el(const struct vframe_s *bl)
{
	struct vframe_s *el;
	bool check_pts = dolby_vision_flags & FLAG_CHECK_ES_PTS;

	while ((el = dvel_vf_peek())) {
		if (bl->hdr_session_cookie && el->hdr_session_cookie) {
			if (bl->hdr_session_cookie != el->hdr_session_cookie ||
			    el->hdr_session_epoch > bl->hdr_session_epoch)
				return DV_HDR_EL_UNMATCHED;
			if (el->hdr_session_epoch < bl->hdr_session_epoch)
				goto recycle;
		}
		if (!check_pts || el->pts_us64 == bl->pts_us64)
			return DV_HDR_EL_MATCHED;
		if (el->pts_us64 > bl->pts_us64)
			return DV_HDR_EL_UNMATCHED;
recycle:
		el = dvel_vf_get();
		if (!el)
			break;
		dvel_vf_put(el);
	}
	return DV_HDR_EL_EMPTY;
}

static struct vframe_s *dv_hdr_take_el(const struct vframe_s *bl)
{
	return dv_hdr_find_el(bl) == DV_HDR_EL_MATCHED ? dvel_vf_get() : NULL;
}

static struct vframe_s *dv_hdr_pair_el(struct vframe_s *bl)
{
	struct vframe_s *el;
	int slot = -1;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(dv_vf); i++) {
		if (dv_vf[i][0] == bl) {
			if (dv_vf[i][1])
				return dv_vf[i][1];
			slot = i;
			break;
		}
		if (slot < 0 && !dv_vf[i][0])
			slot = i;
	}
	if (slot < 0)
		return NULL;
	el = dv_hdr_take_el(bl);
	if (el) {
		dv_vf[slot][0] = bl;
		dv_vf[slot][1] = el;
	}
	return el;
}

bool amdv_hdr_wait_drop_el(struct vframe_s *vf)
{
	if (!dvel_provider_is_dveldec || !dv_provider_needs_el(vf))
		return false;

	/* A future or foreign head cannot pair with this BL. */
	return dv_hdr_find_el(vf) == DV_HDR_EL_EMPTY;
}
EXPORT_SYMBOL(amdv_hdr_wait_drop_el);

static void amdv_hdr_drop_el(struct vframe_s *vf)
{
	struct vframe_s *el;

	if (!dvel_provider_is_dveldec ||
	    !(vf->src_fmt.dual_layer || dv_provider_needs_el(vf)) ||
	    !dolby_vision_vf_check(vf))
		return;
	el = dv_hdr_take_el(vf);
	if (el)
		dvel_vf_put(el);
}

/* Retain the matching EL with its displayed BL for live priority changes. */
void amdv_hdr_hold_el(struct vframe_s *vf)
{
	struct vframe_s *el;
	bool managed;

	if (!vf || !dvel_provider_is_dveldec)
		return;
	managed = amdv_hdr_has_policy(vf);
	if (!vf->src_fmt.dual_layer &&
	    !(managed ? dv_provider_needs_el(vf) : is_dovi_dual_layer_frame(vf)))
		return;
	if (managed) {
		dv_hdr_pair_el(vf);
		return;
	}
	if (!dolby_vision_vf_check(vf))
		return;
	el = dv_hdr_take_el(vf);
	if (el)
		dolby_vision_vf_add(vf, el);
}
EXPORT_SYMBOL(amdv_hdr_hold_el);

bool amdv_hdr_allow_el(struct vframe_s *vf)
{
	struct dv_hdr_route route = {};

	return !dv_hdr_resolve(vf, &route) ||
		(route.family == AMDV_DYN_FMT_DOVI && route.mode != AMDV_TARGET_ORIGINAL);
}
EXPORT_SYMBOL(amdv_hdr_allow_el);

static u32 av1_dovi_unpack_rpu(const struct av1_aux_record *record,
			       u8 *output, u32 capacity)
{
	const u8 *p = record->payload;
	u32 size = av1_aux_dovi_rpu_size(record);
	u32 i;

	if (!size || capacity < 5 || size > capacity - 5)
		return 0;
	output[0] = 0;
	output[1] = 0;
	output[2] = 0;
	output[3] = 1;
	output[4] = 0x19;
	if (p[11] & 0x10) {
		for (i = 0; i < size; i++)
			output[5 + i] = ((p[12 + i] & 7) << 5) | (p[13 + i] >> 3);
	} else {
		for (i = 0; i < size; i++)
			output[5 + i] = ((p[11 + i] & 0xf) << 4) | (p[12 + i] >> 4);
	}
	return size + 5;
}

/*return 0: parse ok; 1,2,3: parse err */
int parse_sei_and_meta_ext(struct vframe_s *vf,
	 char *aux_buf,
	 int aux_size,
	 int *total_comp_size,
	 int *total_md_size,
	 void *fmt,
	 int *ret_flags,
	 char *md_buf,
	 char *comp_buf)
{
	const u8 *data;
	u32 remaining;
	struct av1_aux_record record;
	char *p;
	unsigned int size = 0;
	unsigned int type = 0;
	int md_size = 0;
	int comp_size = 0;
	int parser_ready = 0;
	int ret = 2;
	unsigned long flags;
	bool parser_overflow = false;
	int rpu_ret = 0;
	int reset_flag = 0;
	unsigned int rpu_size = 0;
	enum signal_format_enum *src_format = (enum signal_format_enum *)fmt;
	static int parse_process_count;
	static u32 last_play_id;

	if (!aux_buf || aux_size <= 0 || !fmt || !md_buf || !comp_buf ||
	    !total_comp_size || !total_md_size || !ret_flags)
		return 1;

	parse_process_count++;
	if (parse_process_count > 1) {
		pr_err("parser not support multi instance\n");
		ret = 1;
		goto parse_err;
	}

	/* release metadata_parser when new playing */
	if (vf && vf->src_fmt.play_id != last_play_id) {
		if (metadata_parser) {
			if (p_funcs_stb) p_funcs_stb->metadata_parser_release();
			metadata_parser = NULL;
			if (debug_dolby & 2) pr_dolby_dbg("new play, release parser\n");
			dolby_vision_clear_buf();
		}
		last_play_id = vf->src_fmt.play_id;
		if (debug_dolby & 2) pr_dolby_dbg("update play id=%d:\n", last_play_id);
	}

	data = (const u8 *)aux_buf;
	remaining = aux_size;
	while (av1_aux_next(&data, &remaining, &record)) {
		p = (char *)record.payload;
		size = record.size;
		type = record.type;

		if (debug_dolby & 4)
			pr_dolby_dbg("DOLBY parse_sei_and_meta_ext: metadata type=%08x, size=%d:\n", type, size);

		rpu_size = av1_dovi_unpack_rpu(&record, (u8 *)meta_buf, sizeof(meta_buf));
		if ((type == DV_SEI && size) || rpu_size) {
			*total_comp_size = 0;
			*total_md_size = 0;

			if (rpu_size) {
				*src_format = FORMAT_DOVI;
			} else {
				/* HEVC dv meta in sei */
				*src_format = FORMAT_DOVI;
				if (size > (sizeof(meta_buf) - 3))
					size = (sizeof(meta_buf) - 3);
				meta_buf[0] = 0;
				meta_buf[1] = 0;
				meta_buf[2] = 0;
				memcpy(&meta_buf[3], p + 1, size - 1);
				rpu_size = size + 2;
			}

			if ((debug_dolby & 4) && dump_enable)
				dump_buffer("DOLBY parse_sei_and_meta_ext 1: RPU metadata", meta_buf, rpu_size);

			if (!p_funcs_stb) {
				ret = 1;
				goto parse_err;
			}

			/* prepare metadata parser */
			spin_lock_irqsave(&dovi_lock, flags);
			parser_ready = 0;
			if (!metadata_parser) {
				if (p_funcs_stb) {
					metadata_parser = p_funcs_stb->metadata_parser_init(dolby_vision_flags & FLAG_CHANGE_SEQ_HEAD ? 1 : 0);
					p_funcs_stb->metadata_parser_reset(1);
				} else {
						pr_dolby_dbg("p_funcs_stb is null\n");
				}
				if (metadata_parser) {
					parser_ready = 1;
					if (debug_dolby & 1) pr_dolby_dbg("metadata parser init OK\n");
				}
			} else if (module_installed) {

				if (p_funcs_stb->metadata_parser_reset(metadata_parser_reset_flag) == 0)
					metadata_parser_reset_flag = 0;

				parser_ready = 1;
			}

			if (!parser_ready) {
				spin_unlock_irqrestore(&dovi_lock, flags);
				pr_dolby_error("meta(%d), pts(%lld) -> parser init fail\n", rpu_size, vf ? vf->pts_us64 : 0);
				if (dv_l1_active_synth_valid(vf)) {
					*total_comp_size = backup_comp_size;
					*total_md_size = backup_md_size;
				} else {
					*total_comp_size = 0;
					*total_md_size = 0;
				}
				ret = 2;
				goto parse_err;
			}

			md_size = 0;
			comp_size = 0;

			rpu_ret = p_funcs_stb->metadata_parser_process(
						meta_buf, rpu_size,
						comp_buf + *total_comp_size,
						&comp_size,
						md_buf + *total_md_size,
						&md_size,
						true);

			if (rpu_ret < 0) {
				pr_dolby_error("meta(%d), pts(%lld) -> parser process fail\n", rpu_size, vf ? vf->pts_us64 : 0);
				ret = 3;
			} else {
				if (*total_comp_size + comp_size < COMP_BUF_SIZE)
					*total_comp_size += comp_size;
				else
					parser_overflow = true;

				if (*total_md_size + md_size < MD_BUF_SIZE)
					*total_md_size += md_size;
				else
					parser_overflow = true;

				if (rpu_ret == 1) *ret_flags = 1;

				ret = 0;
			}
			spin_unlock_irqrestore(&dovi_lock, flags);
			if (parser_overflow) {
				ret = 2;
				break;
			}
			/*dolby type just appears once in metadata
			 *after parsing dolby type,breaking the
			 *circulation directly
			 */
			break;
		}
	}

	/* continue to check atsc/dvb for dv if not found in sei above */
	if (atsc_sei && *src_format != FORMAT_DOVI) {

		struct dv_vui_parameters vui_param;
		static u32 len_2086_sei;
		u32 len_2094_sei = 0;
		static u8 payload_2086_sei[MAX_LEN_2086_SEI];
		u8 payload_2094_sei[MAX_LEN_2094_SEI];
		unsigned char nal_type;
		unsigned char sei_payload_type = 0;
		unsigned char sei_payload_size = 0;

		if (vf) {
			vui_param.video_fmt_i = (vf->signal_type >> 26) & 7;
			vui_param.video_fullrange_b = (vf->signal_type >> 25) & 1;
			vui_param.color_description_b = (vf->signal_type >> 24) & 1;
			vui_param.color_primaries_i = (vf->signal_type >> 16) & 0xff;
			vui_param.trans_characteristic_i = (vf->signal_type >> 8) & 0xff;
			vui_param.matrix_coeff_i = (vf->signal_type) & 0xff;
			if (debug_dolby & 0x100)
				pr_dolby_dbg("vui_param %d, %d, %d, %d, %d, %d\n",
					vui_param.video_fmt_i,
					vui_param.video_fullrange_b,
					vui_param.color_description_b,
					vui_param.color_primaries_i,
					vui_param.trans_characteristic_i,
					vui_param.matrix_coeff_i);
		}

		p = aux_buf;
		data = (const u8 *)aux_buf;
		remaining = aux_size;

		if ((debug_dolby & 0x200) && dump_enable)
			dump_buffer("DOLBY: aux_buf", p, aux_size);

		while (av1_aux_next(&data, &remaining, &record)) {
			p = (char *)record.payload;
			size = record.size;
			type = record.type;

			if (debug_dolby & 0x100)
				pr_dolby_dbg("type: 0x%x\n", type);

			/*4 byte size + 4 byte type */
			/*1 byte nal_type + 1 byte (layer_id+temporal_id) */
			/*1 byte payload type + 1 byte size + payload data */
			if (type == 0x02000000 && size) {
				nal_type = ((*p) & 0x7E) >> 1; /*nal unit type*/
				if (debug_dolby & 0x100)
					pr_dolby_dbg("nal_type: %d\n", nal_type);

				if (nal_type == PREFIX_SEI_NUT_NAL ||
					nal_type == SUFFIX_SEI_NUT_NAL) {

					if (size < 4)
						break;
					sei_payload_type = *(p + 2);
					sei_payload_size = *(p + 3);
					if (sei_payload_size > size - 4)
						break;

					if (debug_dolby & 0x100)
						pr_dolby_dbg("type %d, size %d\n", sei_payload_type, sei_payload_size);

					if (sei_payload_type == SEI_TYPE_MASTERING_DISP_COLOUR_VOLUME)
					{
						len_2086_sei = sei_payload_size;
						memcpy(payload_2086_sei, p + 4, len_2086_sei);
					}
					else if (sei_payload_type == SEI_TYPE_USERDATA_REGISTERED_ITUT_T35)
					{
						len_2094_sei = sei_payload_size;
						memcpy(payload_2094_sei, p + 4, len_2094_sei);
					}
					if (len_2086_sei > 0 && len_2094_sei > 0)
						break;
				}
			}
		}

		if (len_2094_sei > 0)
		{
			/* source is VS10 */
			*total_comp_size = 0;
			*total_md_size = 0;

			*src_format = FORMAT_DOVI;
			if (vf) p_atsc_md.vui_param = vui_param;

			p_atsc_md.len_2086_sei = len_2086_sei;
			memcpy(p_atsc_md.sei_2086, payload_2086_sei, len_2086_sei);

			p_atsc_md.len_2094_sei = len_2094_sei;
			memcpy(p_atsc_md.sei_2094, payload_2094_sei, len_2094_sei);

			size = sizeof(struct dv_atsc);
			if (size > sizeof(meta_buf)) size = sizeof(meta_buf);

			memcpy(meta_buf, (unsigned char *)(&p_atsc_md), size);

			if ((debug_dolby & 4) && dump_enable)
				dump_buffer("DOLBY parse_sei_and_meta_ext 2: RPU metadata", meta_buf, size);

			if (!p_funcs_stb) {
				ret = 1;
				goto parse_err;
			}

			/* prepare metadata parser */
			spin_lock_irqsave(&dovi_lock, flags);
			parser_ready = 0;
			reset_flag = 2; /*flag: bit0 flag, bit1 0->dv, 1->atsc*/

			if (!metadata_parser) {
				metadata_parser = p_funcs_stb->metadata_parser_init(dolby_vision_flags & FLAG_CHANGE_SEQ_HEAD ? 1 : 0);
				p_funcs_stb->metadata_parser_reset(reset_flag | 1);

				if (metadata_parser) {
					parser_ready = 1;
						if (debug_dolby & 1)
							pr_dolby_dbg("metadata parser init OK\n");
				}

			} else {

				if (p_funcs_stb->metadata_parser_reset
					  (reset_flag | metadata_parser_reset_flag) == 0)
					metadata_parser_reset_flag = 0;

				parser_ready = 1;
			}

			if (!parser_ready) {
				spin_unlock_irqrestore(&dovi_lock, flags);
				pr_dolby_error("meta(%d), pts(%lld) -> parser init fail\n", size, vf->pts_us64);
				if (vf)
					pr_dolby_error("meta(%d), pts(%lld) -> metadata parser init fail\n", size, vf->pts_us64);
				ret = 2;
				goto parse_err;
			}

			md_size = 0;
			comp_size = 0;

			rpu_ret = p_funcs_stb->metadata_parser_process(
			            meta_buf, size,
			            comp_buf + *total_comp_size,
			            &comp_size,
			            md_buf + *total_md_size,
			            &md_size,
			            true);

			if (rpu_ret < 0) {
				pr_dolby_error("meta(%d), pts(%lld)->parser process fail\n",
				               size, vf->pts_us64);
				if (vf)
					pr_dolby_error("meta(%d), pts(%lld) -> metadata parser process fail\n",
					               size, vf->pts_us64);
				ret = 4;
			} else {
				if (*total_comp_size + comp_size < COMP_BUF_SIZE)
					*total_comp_size += comp_size;
				else
					parser_overflow = true;

				if (*total_md_size + md_size < MD_BUF_SIZE)
					*total_md_size += md_size;
				else
					parser_overflow = true;

				if (rpu_ret == 1) *ret_flags = 1;

				ret = 0;
			}
			spin_unlock_irqrestore(&dovi_lock, flags);
			if (parser_overflow)
				ret = 2;
		} else {
			len_2086_sei = 0;
		}
	}

	if (*total_md_size) {

		if (debug_dolby & 1)
			pr_dolby_dbg("meta(%d), pts(%lld) -> md(%d), comp(%d)\n",
			             size, vf ? vf->pts_us64 : 0, *total_md_size, *total_comp_size);

		if ((debug_dolby & 4) && dump_enable) {
			dump_buffer("DOLBY parse_sei_and_meta_ext: parsed ETSI display management metadata", md_buf, *total_md_size);
			dump_buffer("DOLBY parse_sei_and_meta_ext: parsed ETSI composing metadata", comp_buf, *total_comp_size);
		}
	}
parse_err:
	parse_process_count--;
	return ret;
}
EXPORT_SYMBOL(parse_sei_and_meta_ext);

static int parse_sei_and_meta(struct vframe_s *vf,
	 struct provider_aux_req_s *req,
	 int *total_comp_size,
	 int *total_md_size,
	 enum signal_format_enum *src_format,
	 int *ret_flags, bool drop_flag)
{
	int ret = 2;
	char *p_md_buf;
	char *p_comp_buf;
	int next_id = current_id ^ 1;

	if (!req->aux_buf || req->aux_size == 0)
		return 1;

	if (drop_flag) {
		p_md_buf = drop_md_buf[next_id];
		p_comp_buf = drop_comp_buf[next_id];
	} else {
		p_md_buf = md_buf[next_id];
		p_comp_buf = comp_buf[next_id];
	}
	ret = parse_sei_and_meta_ext(vf,
				     req->aux_buf,
				     req->aux_size,
				     total_comp_size,
				     total_md_size,
				     src_format,
				     ret_flags,
				     p_md_buf,
				     p_comp_buf);

	if (ret == 0) {
		unsigned long l1_flags;

		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		current_id = next_id;
		backup_comp_size = *total_comp_size;
		backup_md_size = *total_md_size;
		if (!drop_flag) {
			md_buf_size[next_id] = *total_md_size;
			memset(&dv_l1_meta_slots[next_id], 0,
			       sizeof(dv_l1_meta_slots[next_id]));
		}
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
	}
	if (ret == 3) {
		if (dv_l1_active_synth_valid(vf)) {
			*total_comp_size = backup_comp_size;
			*total_md_size = backup_md_size;
		} else {
			*total_comp_size = 0;
			*total_md_size = 0;
		}
	}
	return ret;
}

static void dv_hdr10_l1_record_shadow(const struct vframe_s *vf,
				      const unsigned char *md,
				      int total_md_size)
{
	struct dv_hdr10_l1_frame_stats st;
	const unsigned char *p, *end;
	size_t rem;
	u16 real_min = 0, real_max = 0, real_avg = 0;
	bool found = false;
	unsigned long flags;

	if (!vf || !md || total_md_size <= ETSI_META_OFFSET)
		return;
	if (!dv_hdr10_l1_lookup(vf, &st, NULL))
		return;

	p = md + ETSI_META_OFFSET;
	end = md + total_md_size;
	rem = (size_t)(total_md_size - ETSI_META_OFFSET);
	while (p < end && rem >= 5) {
		size_t payload = be32_to_cpup((const __be32 *)p);
		u8 level = p[4];
		size_t lsz;

		if (payload > rem - 5)
			break;
		lsz = payload + 5;
		if (level == 1 && lsz >= 11) {
			real_min = ((u16)p[5] << 8) | p[6];
			real_max = ((u16)p[7] << 8) | p[8];
			real_avg = ((u16)p[9] << 8) | p[10];
			found = true;
			break;
		}
		p += lsz;
		rem -= lsz;
	}
	if (!found)
		return;

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	dv_l1_tel.shadow_frames++;
	dv_l1_tel.shadow_err_min += (u64)abs((int)st.raw_min_pq - (int)real_min);
	dv_l1_tel.shadow_err_avg += (u64)abs((int)st.raw_avg_pq - (int)real_avg);
	dv_l1_tel.shadow_err_max += (u64)abs((int)st.raw_max_pq - (int)real_max);
	dv_l1_tel.shadow_last_raw[0] = st.raw_min_pq;
	dv_l1_tel.shadow_last_raw[1] = st.raw_avg_pq;
	dv_l1_tel.shadow_last_raw[2] = st.raw_max_pq;
	dv_l1_tel.shadow_last_comp[0] = st.min_pq;
	dv_l1_tel.shadow_last_comp[1] = st.avg_pq;
	dv_l1_tel.shadow_last_comp[2] = st.max_pq;
	dv_l1_tel.shadow_last_real[0] = real_min;
	dv_l1_tel.shadow_last_real[1] = real_avg;
	dv_l1_tel.shadow_last_real[2] = real_max;
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);

	if ((xbmc_dv_hdr10_l1_flags & 0x10) && (dv_l1_tel.shadow_frames % 30 == 1))
		pr_info("dv_l1_shadow: n=%llu raw=(%u,%u,%u) sm=(%u,%u,%u) real=(%u,%u,%u) crop=(%u,%u,%u,%u)\n",
			dv_l1_tel.shadow_frames,
			st.raw_min_pq, st.raw_avg_pq, st.raw_max_pq,
			st.min_pq, st.avg_pq, st.max_pq,
			real_min, real_avg, real_max,
			st.active_left, st.active_right,
			st.active_top, st.active_bottom);
}

static void dv_hdr10_l1_l9_from_mdcv(struct dv_hdr10_l1_rpu_params *rp,
				   struct vframe_master_display_colour_s *mdc)
{
	u32 rgbw[4][2];
	int type;
	int i;

	rp->l9_primaries = DV_HDR10_L9_BT2020;
	if (!mdc)
		return;
	type = get_primaries_type(mdc);
	if (!type)
		return;
	for (i = 0; i < 3; i++)
		memcpy(rgbw[i], mdc->primaries[type == 2 ? (i + 2) % 3 : i],
		       sizeof(rgbw[i]));
	memcpy(rgbw[3], mdc->white_point, sizeof(rgbw[3]));
	dv_hdr10_l1_set_l9(rp, rgbw);
}

/* The proprietary parser consumes start code + raw 0x19 RBSP. */
static int dv_parse_synth_rbsp(u8 *rpu_buf, u32 rpu_len, int next_id,
			       int *total_comp_size, int *total_md_size)
{
	int comp_size = 0, md_size = 0;
	int parser_ready = 0, rpu_ret = -1;
	unsigned long flags;

	if (rpu_len <= 6 || !p_funcs_stb ||
	    !p_funcs_stb->metadata_parser_process || !md_buf[next_id] ||
	    !comp_buf[next_id])
		return -EINVAL;

	spin_lock_irqsave(&dovi_lock, flags);
	if (!metadata_parser) {
		metadata_parser = p_funcs_stb->metadata_parser_init(
			dolby_vision_flags & FLAG_CHANGE_SEQ_HEAD ? 1 : 0);
		if (metadata_parser) {
			p_funcs_stb->metadata_parser_reset(1);
			parser_ready = 1;
		}
	} else if (module_installed) {
		if (p_funcs_stb->metadata_parser_reset(metadata_parser_reset_flag) == 0)
			metadata_parser_reset_flag = 0;
		parser_ready = 1;
	}

	if (parser_ready) {
		rpu_ret = p_funcs_stb->metadata_parser_process(
			rpu_buf, (int)rpu_len,
			comp_buf[next_id], &comp_size,
			md_buf[next_id], &md_size,
			true);
	}
	spin_unlock_irqrestore(&dovi_lock, flags);

	if (!parser_ready || rpu_ret < 0 || md_size < ETSI_META_OFFSET ||
	    md_size >= MD_BUF_SIZE || comp_size < 0 || comp_size >= COMP_BUF_SIZE) {
		spin_lock_irqsave(&dv_l1_cache_lock, flags);
		dv_l1_tel.parse_err++;
		spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
		pr_warn_ratelimited("dv_l1: synth RPU parse fail ready=%d ret=%d len=%u md=%d comp=%d\n",
				    parser_ready, rpu_ret, rpu_len, md_size, comp_size);
		return -1;
	}

	*total_comp_size = comp_size;
	*total_md_size = md_size;
	return 0;
}

static int dv_hdr10_l1_parse_rpu(struct vframe_s *vf,
				 const struct dv_hdr10_l1_frame_stats *st,
				 const struct hdr10_parameter *hp,
				 bool full_range,
				 int *total_comp_size,
				 int *total_md_size,
				 int *out_next_id,
				 struct dv_hdr10_l1_rpu_params *out_rp,
				 u8 *out_rbsp,
				 u16 *out_rbsp_len)
{
	struct dv_hdr10_l1_rpu_params rp;
	u8 rpu_buf[DV_HDR10_L1_RPU_MAX_BYTES];
	struct vframe_master_display_colour_s *mdc =
		vf ? &vf->prop.master_display_colour : NULL;
	u32 rpu_len, max_dml_nits = 0, min_dml_u = 0;
	u32 max_cll = 0, max_fall = 0;
	int next_id = current_id ^ 1;
	if (!st || !hp)
		return -1;

	/*
	 * Read un-clobbered source MDCV/CLL directly from vframe (and Kodi's
	 * container static metadata fallback) rather than policy-rewritten
	 * hdr10_param (which clamps to 1000 nit / 0 CLL under NATIVE/AUTO).
	 */
	if (mdc && mdc->present_flag) {
		if (mdc->luminance[0] >= 100U * 10000U &&
		    mdc->luminance[0] <= 10000U * 10000U) {
			max_dml_nits = mdc->luminance[0] / 10000U;
			min_dml_u = mdc->luminance[1];
		}
	}
	if (mdc && mdc->content_light_level.present_flag) {
		max_cll = mdc->content_light_level.max_content;
		max_fall = mdc->content_light_level.max_pic_average;
	}
	if ((max_dml_nits < 100 || max_dml_nits > 10000) &&
	    xbmc_dv_hdr10_max_lum >= 100 && xbmc_dv_hdr10_max_lum <= 10000)
		max_dml_nits = xbmc_dv_hdr10_max_lum;
	if (!min_dml_u && xbmc_dv_hdr10_min_lum)
		min_dml_u = xbmc_dv_hdr10_min_lum;
	if (!max_cll && xbmc_dv_hdr10_max_cll)
		max_cll = xbmc_dv_hdr10_max_cll;
	if (!max_fall && xbmc_dv_hdr10_max_fall)
		max_fall = xbmc_dv_hdr10_max_fall;
	if (max_dml_nits < 100 || max_dml_nits > 10000)
		max_dml_nits = hp->max_display_mastering_lum / 10000U;
	if (max_dml_nits < 100 || max_dml_nits > 10000)
		max_dml_nits = 1000;
	if (!min_dml_u)
		min_dml_u = hp->min_display_mastering_lum ?
			hp->min_display_mastering_lum : 50U;
	memset(&rp, 0, sizeof(rp));
	rp.source_max_pq = dv_hdr10_max_lum_to_pq12(max_dml_nits);
	rp.source_min_pq = dv_hdr10_min_lum_to_pq12(min_dml_u);
	rp.min_pq = st->min_pq;
	rp.avg_pq = st->avg_pq;
	rp.max_pq = st->max_pq;
	if (!(xbmc_dv_hdr10_l1_flags & 0x8)) {
		rp.active_left = st->active_left;
		rp.active_right = st->active_right;
		rp.active_top = st->active_top;
		rp.active_bottom = st->active_bottom;
	}
	rp.max_dml = (u16)max_dml_nits;
	rp.min_dml = (u16)min_t(u32, min_dml_u, 65535U);
	rp.max_cll = (u16)min_t(u32, max_cll, 65535U);
	rp.max_fall = (u16)min_t(u32, max_fall, 65535U);
	rp.scene_refresh = st->scene_cut ? 1 : 0;
	dv_hdr10_l1_l9_from_mdcv(&rp, mdc);
	rp.full_range = full_range;
	dv_hdr10_l1_normalize_rpu_params(&rp);

	/*
	 * dovi5/dovi metadata_parser_process() skips [0..4] (00 00 00 01 19)
	 * and feeds raw RBSP directly into bitstream_init() (no HEVC 0x03 EPB).
	 */
	rpu_len = dv_hdr10_l1_build_p81_rbsp(&rp, rpu_buf, sizeof(rpu_buf));
	if (rpu_len <= 6)
		return -1;

	if (dv_parse_synth_rbsp(rpu_buf, rpu_len, next_id,
			       total_comp_size, total_md_size))
		return -1;

	*out_next_id = next_id;
	if (out_rp)
		*out_rp = rp;
	if (out_rbsp && out_rbsp_len) {
		u32 raw_len = rpu_len - 4;

		if (raw_len <= AMDV_SYNTH_RPU_MAX_BYTES) {
			memcpy(out_rbsp, rpu_buf + 4, raw_len);
			*out_rbsp_len = (u16)raw_len;
		} else {
			*out_rbsp_len = 0;
		}
	}
	return 0;
}

static bool dv_hdr_valid_mdcv(const struct vframe_master_display_colour_s *mdc)
{
	return mdc->present_flag && mdc->luminance[0] >= 100U * 10000U &&
	       mdc->luminance[0] <= 10000U * 10000U;
}

static noinline int dv_hdr_parse_dynamic_rpu(struct vframe_s *vf,
				 const struct dv_hdr_route *route,
				 struct dv_out_meta_state *out,
				 bool full_range,
				 int *total_comp_size, int *total_md_size)
{
	struct dv_hdr_frame_snapshot *snap = &dv_cur_frame_dyn_snap;
	struct dv_hdr10_l1_rpu_params *rp = &out->rpu;
	struct dv_hdr10_l1_frame_stats crop;
	struct vframe_master_display_colour_s mdc;
	const struct vframe_master_display_colour_s *frame_mdc =
		&vf->prop.master_display_colour;
	union {
		struct dv_hdr10plus_metadata hdr10plus;
		struct dv_cuva_metadata cuva;
	} metadata;
	u8 rbsp[DV_DYN_HDR_RBSP_MAX_BYTES];
	u32 size, max_nits = 0, min_lum = 0;
	u32 max_cll = 0, max_fall = 0;
	int next_id = current_id ^ 1;
	unsigned long flags;
	bool vivid = route->family == AMDV_DYN_FMT_VIVID;
	bool p84 = vivid && route->transfer == 18;
	bool valid;

	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (!dv_hdr_same_frame(snap, vf)) {
		spin_unlock_irqrestore(&dv_hdr_lock, flags);
		return -ESTALE;
	}
	mdc = snap->mdc;
	rp->full_range = full_range;
	out->session_id = snap->hdr10_l1_session ?: snap->cookie;
	out->frame_id = snap->hdr10_l1_frame_id ?: snap->frame_id;
	if (vivid)
		valid = dv_cuva_parse_t35(snap->cuva.data, snap->cuva.size,
					  &metadata.cuva);
	else
		valid = dv_hdr10plus_parse_t35(snap->hdr10plus.data, snap->hdr10plus.size,
					       &metadata.hdr10plus);
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	if (!valid)
		return -EINVAL;

	if (p84 && (!is_meson_box2() || rp->full_range ||
		    (vf->bitdepth & BITDEPTH_YMASK) != BITDEPTH_Y10 ||
		    (dolby_vision_flags & FLAG_DISABLE_COMPOSER)))
		return -EOPNOTSUPP;

	/*
	 * Decoder-configured container metadata travels with the frame. Use
	 * that fallback per field so a partial CLL update keeps its companion.
	 */
	if (mdc.content_light_level.present_flag) {
		max_cll = mdc.content_light_level.max_content;
		max_fall = mdc.content_light_level.max_pic_average;
	}
	if (frame_mdc->content_light_level.present_flag) {
		max_cll = max_cll ?: frame_mdc->content_light_level.max_content;
		max_fall = max_fall ?: frame_mdc->content_light_level.max_pic_average;
	}
	if (!dv_hdr_valid_mdcv(&mdc) && dv_hdr_valid_mdcv(frame_mdc))
		mdc = *frame_mdc;
	if (dv_hdr_valid_mdcv(&mdc)) {
		max_nits = mdc.luminance[0] / 10000;
		min_lum = mdc.luminance[1];
	}
	rp->max_dml = max_nits ?: (vivid && !p84 ? 4000 : 1000);
	rp->min_dml = min_t(u32, min_lum ?: (vivid && !p84 ? 1 : 50), U16_MAX);
	rp->max_cll = min_t(u32, max_cll, U16_MAX);
	rp->max_fall = min_t(u32, max_fall, U16_MAX);
	/* The P8.4 reshaper uses its own nominal 1000-nit HLG reference. */
	rp->source_min_pq = p84 ? 62 :
		dv_hdr10_l1_nits_to_pq12(min_lum ?: (vivid ? 1 : 0));
	rp->source_max_pq = p84 ? 3079 : dv_hdr10_max_lum_to_pq12(rp->max_dml);
	rp->scene_refresh = !!(vf->flag & VFRAME_FLAG_SYNCFRAME);
	if (!(xbmc_dv_hdr10_l1_flags & 0x8) && dv_hdr10_l1_lookup(vf, &crop, NULL)) {
		rp->active_left = crop.active_left;
		rp->active_right = crop.active_right;
		rp->active_top = crop.active_top;
		rp->active_bottom = crop.active_bottom;
	}
	dv_hdr10_l1_l9_from_mdcv(rp, &mdc);

	if (vivid)
		dv_cuva_set_l1(&metadata.cuva, rp);
	else
		dv_hdr10plus_set_l1(&metadata.hdr10plus, route->peak, rp);
	size = p84 ? dv_dyn_hdr_build_p84_rbsp(rp, rbsp, sizeof(rbsp)) :
		dv_hdr10_l1_build_p81_rbsp(rp, rbsp, sizeof(rbsp));
	if (dv_parse_synth_rbsp(rbsp, size, next_id, total_comp_size, total_md_size) ||
	    (p84 && !*total_comp_size))
		return -EOPNOTSUPP;

	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	current_id = next_id;
	md_buf_size[next_id] = *total_md_size;
	memset(&dv_l1_meta_slots[next_id], 0, sizeof(dv_l1_meta_slots[next_id]));
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);

	out->compat_id = p84 ? DV_DYN_HDR_P84_COMPAT_ID : 1;
	out->source_kind = p84 ? AMDV_META_SRC_VIVID_HLG_VS10 :
		vivid ? AMDV_META_SRC_VIVID_PQ_VS10 : AMDV_META_SRC_HDR10PLUS_VS10;
	if (size - 4 <= sizeof(out->rpu_rbsp)) {
		out->rpu_rbsp_len = size - 4;
		memcpy(out->rpu_rbsp, rbsp + 4, out->rpu_rbsp_len);
	}
	out->synth_active = true;
	return 0;
}

// SMPTE ST.2084 (min) direct PQ lookup table
static const u16 min_direct_to_pq_lut[128] = {
    0,   5,  12,  19,  26,  33,  40,  47,  55,  62,  69,  76,  83,  90,  97, 104,
  111, 117, 124, 130, 137, 143, 150, 156, 162, 168, 174, 180, 186, 192, 198, 204,
  210, 216, 221, 227, 233, 238, 244, 249, 254, 260, 265, 270, 276, 281, 286, 291,
  296, 301, 306, 311, 316, 321, 326, 331, 335, 340, 345, 350, 354, 359, 364, 368,
  373, 377, 382, 386, 391, 395, 399, 404, 408, 412, 417, 421, 425, 429, 433, 438,
  442, 446, 450, 454, 458, 462, 466, 470, 474, 478, 482, 486, 490, 493, 497, 501,
  505, 509, 512, 516, 520, 524, 527, 531, 535, 538, 542, 545, 549, 553, 556, 560,
  563, 567, 570, 574, 577, 580, 584, 587, 591, 594, 597, 601, 604, 607, 611, 614
};

// SMPTE ST.2084 (max) direct PQ lookup table
static const u16 max_direct_to_pq_lut[128] = {
  2081, 2249, 2372, 2467, 2547, 2614, 2672, 2724, 2771, 2813, 2851, 2887, 2920, 2950, 2979, 3006,
  3032, 3056, 3079, 3101, 3121, 3141, 3160, 3178, 3196, 3213, 3229, 3245, 3260, 3275, 3289, 3302,
  3316, 3329, 3341, 3354, 3365, 3377, 3388, 3399, 3410, 3421, 3431, 3441, 3451, 3460, 3470, 3479,
  3488, 3497, 3505, 3514, 3522, 3530, 3538, 3546, 3554, 3561, 3569, 3576, 3583, 3590, 3597, 3604,
  3611, 3618, 3624, 3631, 3637, 3643, 3649, 3656, 3662, 3668, 3673, 3679, 3685, 3690, 3696, 3702,
  3707, 3712, 3718, 3723, 3728, 3733, 3738, 3743, 3748, 3753, 3758, 3762, 3767, 3772, 3776, 3781,
  3785, 3790, 3794, 3799, 3803, 3807, 3811, 3816, 3820, 3824, 3828, 3832, 3836, 3840, 3844, 3848,
  3852, 3855, 3859, 3863, 3867, 3870, 3874, 3878, 3881, 3885, 3888, 3892, 3895, 3899, 3902, 3906
};

#define INORM	50000

static u32 bt2020_primaries[3][2] = {
	{0.17  * INORM + 0.5, 0.797 * INORM + 0.5}, // G
	{0.131 * INORM + 0.5, 0.046 * INORM + 0.5}, // B
	{0.708 * INORM + 0.5, 0.292 * INORM + 0.5}  // R
};

static u32 p3_primaries[3][2] = {
	{0.265 * INORM + 0.5, 0.69  * INORM + 0.5}, // G
	{0.15  * INORM + 0.5, 0.06  * INORM + 0.5}, // B
	{0.68  * INORM + 0.5, 0.32  * INORM + 0.5}  // R
};

static u32 bt709_primaries[3][2] = {
	{0.3   * INORM + 0.5, 0.6   * INORM + 0.5}, // G
	{0.15  * INORM + 0.5, 0.06  * INORM + 0.5}, // B
	{0.64  * INORM + 0.5, 0.33  * INORM + 0.5}  // R
};

static u32 d65_white_point[2] = {
	0.3127 * INORM + 0.5, 0.3290 * INORM + 0.5
};

static const u8 bt2020_vsvdb_cs[6] = {  43, 204,  33,  11, 181,  74 };
static const u8 p3_vsvdb_cs[6]     = {  67, 176,  38,  15, 174,  81 };
static const u8 bt709_vsvdb_cs[6]  = {  76, 153,  38,  15, 163,  84 };

void prepare_hdr10_param(struct vframe_master_display_colour_s *p_mdc,
			 struct hdr10_parameter *p_hdr10_param)
{
	struct vframe_content_light_level_s *p_cll = &p_mdc->content_light_level;
	u8 flag = 0;
	u32 max_lum = 1000 * 10000;
	u32 min_lum = 50;
	int primaries_type = 0;
	u32 max_lum_alt = 9997 * 10000;

	if ((get_primary_policy() == PRIMARIES_NATIVE) || (primary_debug == 1) || (dolby_vision_flags & FLAG_CERTIFICAION))
	{
		p_hdr10_param->min_display_mastering_lum = min_lum;
		p_hdr10_param->max_display_mastering_lum = max_lum;
		p_hdr10_param->r_x = bt2020_primaries[2][0];
		p_hdr10_param->r_y = bt2020_primaries[2][1];
		p_hdr10_param->g_x = bt2020_primaries[0][0];
		p_hdr10_param->g_y = bt2020_primaries[0][1];
		p_hdr10_param->b_x = bt2020_primaries[1][0];
		p_hdr10_param->b_y = bt2020_primaries[1][1];
		p_hdr10_param->w_x = d65_white_point[0];
		p_hdr10_param->w_y = d65_white_point[1];
		p_hdr10_param->max_content_light_level = 0;
		p_hdr10_param->max_frame_avg_light_level = 0;
		return;
	}
	else if ((get_primary_policy() == PRIMARIES_AUTO) || (primary_debug == 2))
	{
		p_hdr10_param->min_display_mastering_lum = min_lum;
		p_hdr10_param->max_display_mastering_lum = max_lum;
		p_hdr10_param->r_x = p3_primaries[2][0];
		p_hdr10_param->r_y = p3_primaries[2][1];
		p_hdr10_param->g_x = p3_primaries[0][0];
		p_hdr10_param->g_y = p3_primaries[0][1];
		p_hdr10_param->b_x = p3_primaries[1][0];
		p_hdr10_param->b_y = p3_primaries[1][1];
		p_hdr10_param->w_x = d65_white_point[0];
		p_hdr10_param->w_y = d65_white_point[1];
		p_hdr10_param->max_content_light_level = 0;
		p_hdr10_param->max_frame_avg_light_level = 0;
		return;
	}

	primaries_type = get_primaries_type(p_mdc);
	if (primaries_type == 2) {
		// GBR -> RGB as dolby will swap back to GBR in send_hdmi_pkt
		if (p_hdr10_param->max_display_mastering_lum != p_mdc->luminance[0] ||
		    p_hdr10_param->min_display_mastering_lum != p_mdc->luminance[1] ||
		    p_hdr10_param->r_x != p_mdc->primaries[2][0] ||
		    p_hdr10_param->r_y != p_mdc->primaries[2][1] ||
		    p_hdr10_param->g_x != p_mdc->primaries[0][0] ||
		    p_hdr10_param->g_y != p_mdc->primaries[0][1] ||
		    p_hdr10_param->b_x != p_mdc->primaries[1][0] ||
		    p_hdr10_param->b_y != p_mdc->primaries[1][1] ||
		    p_hdr10_param->w_x != p_mdc->white_point[0] ||
		    p_hdr10_param->w_y != p_mdc->white_point[1]) {
			flag |= 1;
			p_hdr10_param->max_display_mastering_lum = (p_mdc->luminance[0] > max_lum_alt) ? max_lum_alt : p_mdc->luminance[0];
			p_hdr10_param->min_display_mastering_lum = p_mdc->luminance[1];
			p_hdr10_param->r_x = p_mdc->primaries[2][0];
			p_hdr10_param->r_y = p_mdc->primaries[2][1];
			p_hdr10_param->g_x = p_mdc->primaries[0][0];
			p_hdr10_param->g_y = p_mdc->primaries[0][1];
			p_hdr10_param->b_x = p_mdc->primaries[1][0];
			p_hdr10_param->b_y = p_mdc->primaries[1][1];
			p_hdr10_param->w_x = p_mdc->white_point[0];
			p_hdr10_param->w_y = p_mdc->white_point[1];
		}
	} else if (primaries_type == 1) {
		// RGB -> RGB and dolby will swap to send as GBR in send_hdmi_pkt
		if (p_hdr10_param->max_display_mastering_lum != p_mdc->luminance[0] ||
		    p_hdr10_param->min_display_mastering_lum != p_mdc->luminance[1] ||
		    p_hdr10_param->r_x != p_mdc->primaries[0][0] ||
		    p_hdr10_param->r_y != p_mdc->primaries[0][1] ||
		    p_hdr10_param->g_x != p_mdc->primaries[1][0] ||
		    p_hdr10_param->g_y != p_mdc->primaries[1][1] ||
		    p_hdr10_param->b_x != p_mdc->primaries[2][0] ||
		    p_hdr10_param->b_y != p_mdc->primaries[2][1] ||
		    p_hdr10_param->w_x != p_mdc->white_point[0] ||
		    p_hdr10_param->w_y != p_mdc->white_point[1]) {
			flag |= 1;
			p_hdr10_param->max_display_mastering_lum = (p_mdc->luminance[0] > max_lum_alt) ? max_lum_alt : p_mdc->luminance[0];
			p_hdr10_param->min_display_mastering_lum = p_mdc->luminance[1];
			p_hdr10_param->r_x = p_mdc->primaries[0][0];
			p_hdr10_param->r_y = p_mdc->primaries[0][1];
			p_hdr10_param->g_x = p_mdc->primaries[1][0];
			p_hdr10_param->g_y = p_mdc->primaries[1][1];
			p_hdr10_param->b_x = p_mdc->primaries[2][0];
			p_hdr10_param->b_y = p_mdc->primaries[2][1];
			p_hdr10_param->w_x = p_mdc->white_point[0];
			p_hdr10_param->w_y = p_mdc->white_point[1];
		}
	} else {
		// GBR -> RGB as dolby will swap back to GBR in send_hdmi_pkt
		if (p_hdr10_param->min_display_mastering_lum != min_lum ||
		    p_hdr10_param->max_display_mastering_lum != max_lum ||
		    p_hdr10_param->r_x != bt2020_primaries[2][0] ||
		    p_hdr10_param->r_y != bt2020_primaries[2][1] ||
		    p_hdr10_param->g_x != bt2020_primaries[0][0] ||
		    p_hdr10_param->g_y != bt2020_primaries[0][1] ||
		    p_hdr10_param->b_x != bt2020_primaries[1][0] ||
		    p_hdr10_param->b_y != bt2020_primaries[1][1] ||
		    p_hdr10_param->w_x != d65_white_point[0] ||
		    p_hdr10_param->w_y != d65_white_point[1]) {
			flag |= 2;
			p_hdr10_param->min_display_mastering_lum = min_lum;
			p_hdr10_param->max_display_mastering_lum = max_lum;
			p_hdr10_param->r_x = bt2020_primaries[2][0];
			p_hdr10_param->r_y = bt2020_primaries[2][1];
			p_hdr10_param->g_x = bt2020_primaries[0][0];
			p_hdr10_param->g_y = bt2020_primaries[0][1];
			p_hdr10_param->b_x = bt2020_primaries[1][0];
			p_hdr10_param->b_y = bt2020_primaries[1][1];
			p_hdr10_param->w_x = d65_white_point[0];
			p_hdr10_param->w_y = d65_white_point[1];
		}
	}

	if (p_cll->present_flag) {
		if (p_hdr10_param->max_content_light_level != p_cll->max_content ||
		    p_hdr10_param->max_frame_avg_light_level != p_cll->max_pic_average)
			flag |= 4;
		if (flag & 4) {
			p_hdr10_param->max_content_light_level = p_cll->max_content;
			p_hdr10_param->max_frame_avg_light_level = p_cll->max_pic_average;
		}
	} else {
		if (p_hdr10_param->max_content_light_level != 0 ||
		    p_hdr10_param->max_frame_avg_light_level != 0) {
			p_hdr10_param->max_content_light_level = 0;
			p_hdr10_param->max_frame_avg_light_level = 0;
			flag |= 8;
		}
	}

	if (debug_dolby & 1) {
		pr_dolby_dbg("HDR10: present %d, %d, %d, %d\n", p_mdc->present_flag, p_cll->max_content, flag, primaries_type);
		pr_dolby_dbg("\tR = %04x, %04x\n", p_hdr10_param->r_x, p_hdr10_param->r_y);
		pr_dolby_dbg("\tG = %04x, %04x\n", p_hdr10_param->g_x, p_hdr10_param->g_y);
		pr_dolby_dbg("\tB = %04x, %04x\n", p_hdr10_param->b_x, p_hdr10_param->b_y);
		pr_dolby_dbg("\tW = %04x, %04x\n", p_hdr10_param->w_x, p_hdr10_param->w_y);
		pr_dolby_dbg("\tMax = %d\n", p_hdr10_param->max_display_mastering_lum);
		pr_dolby_dbg("\tMin = %d\n", p_hdr10_param->min_display_mastering_lum);
		pr_dolby_dbg("\tMCLL = %d\n", p_hdr10_param->max_content_light_level);
		pr_dolby_dbg("\tMPALL = %d\n\n", p_hdr10_param->max_frame_avg_light_level);
	}
}

static struct dv5_vsif_parameter_s amdv_l11_vsif;
static struct dv5_content_info_s amdv_l11_ci;
static bool amdv_l11_valid;

void amdv_set_l11(const struct dv5_vsif_parameter_s *vsif,
		  const struct dv5_content_info_s *content_info)
{
	if (!vsif || !content_info) {
		amdv_l11_valid = false;
		return;
	}

	amdv_l11_vsif = *vsif;
	amdv_l11_ci = *content_info;
	amdv_l11_valid = true;
}
EXPORT_SYMBOL(amdv_set_l11);

static int prepare_vsif_pkt
	(struct dv_vsif_para *vsif,
	struct dovi_setting_s *setting,
	const struct vinfo_s *vinfo,
	enum signal_format_enum src_format)
{
	if (!vsif || !vinfo || !setting ||
	    !vinfo->vout_device || !vinfo->vout_device->dv_info)
		return -1;

	vsif->vers.ver2.low_latency = setting->dovi_ll_enable;

	if (src_format == FORMAT_DOVI || src_format == FORMAT_DOVI_LL)
		vsif->vers.ver2.dobly_vision_signal = 1; /*0b0001*/
	else if (src_format == FORMAT_HDR10)
		vsif->vers.ver2.dobly_vision_signal = 3; /*0b0011*/
	else if (src_format == FORMAT_HLG)
		vsif->vers.ver2.dobly_vision_signal = 7; /*0b0111*/
	else if (src_format == FORMAT_SDR || src_format == FORMAT_SDR_2020)
		vsif->vers.ver2.dobly_vision_signal = 5; /*0b0101*/

	if ((debug_dolby & 0x100))
		pr_dolby_dbg("src %d, dobly_vision_signal %d\n",
			     src_format, vsif->vers.ver2.dobly_vision_signal);

	if (xbmc_dv_l11_vsif && cur_cp_frame.new_blob && setting->dovi_ll_enable) {
		const struct dv5_vsif_parameter_s l11_vsif = cur_cp_frame.l11_vsif;
		const struct dv5_content_info_s l11_ci = cur_cp_frame.l11_ci;
		bool have_l11 = cur_cp_frame.l11_valid;
		bool ci_present = have_l11 &&
			(l11_ci.content_type_info > 0 || l11_ci.l11_byte2 > 0 ||
			 l11_ci.l11_byte3 > 0 || l11_ci.white_point > 0);

		if (have_l11 && (l11_vsif.l11_md_present ||
		    (ci_present && vinfo->vout_device->dv_info->dm_version >= 2))) {
			vsif->ver2_l11_flag = 1;

			if (vinfo->vout_device->dv_info->sup_backlight_control &&
			    (setting->ext_md.avail_level_mask & EXT_MD_LEVEL_2) &&
			    (xbmc_dv_vp == 0)) {
				vsif->vers.ver2_l11.backlt_ctrl_MD_present = 1;
				vsif->vers.ver2_l11.eff_tmax_PQ_hi =
					setting->ext_md.level_2.target_max_pq_h & 0xf;
				vsif->vers.ver2_l11.eff_tmax_PQ_low =
					setting->ext_md.level_2.target_max_pq_l;
			}

			if ((setting->ext_md.avail_level_mask & EXT_MD_LEVEL_255) &&
			    (xbmc_dv_vp == 0)) {
				vsif->vers.ver2_l11.auxiliary_MD_present = 1;
				vsif->vers.ver2_l11.auxiliary_runmode =
					setting->ext_md.level_255.run_mode;
				vsif->vers.ver2_l11.auxiliary_runversion =
					setting->ext_md.level_255.run_version;
				vsif->vers.ver2_l11.auxiliary_debug0 =
					setting->ext_md.level_255.dm_debug_0;
			}

			if (l11_vsif.l11_md_present) {
				vsif->vers.ver2_l11.content_type = l11_vsif.content_type & 0xf;
				vsif->vers.ver2_l11.intended_white_point =
					l11_vsif.intended_white_point & 0xf;
				vsif->vers.ver2_l11.l11_byte2 = l11_vsif.l11_byte2;
				vsif->vers.ver2_l11.l11_byte3 = l11_vsif.l11_byte3;
			} else {
				vsif->vers.ver2_l11.content_type =
					l11_ci.content_type_info & 0xf;
				vsif->vers.ver2_l11.intended_white_point =
					l11_ci.white_point & 0xf;
				vsif->vers.ver2_l11.l11_byte2 = l11_ci.l11_byte2;
				vsif->vers.ver2_l11.l11_byte3 = l11_ci.l11_byte3;
			}

			if ((debug_dolby & 0x100))
				pr_dolby_dbg("L11 vsif: md_present %d ci %d dm_ver %d type %d wp %d\n",
					     l11_vsif.l11_md_present, ci_present,
					     vinfo->vout_device->dv_info->dm_version,
					     vsif->vers.ver2_l11.content_type,
					     vsif->vers.ver2_l11.intended_white_point);
			return 0;
		}
	}

	if (vinfo->vout_device->dv_info &&
	    vinfo->vout_device->dv_info->sup_backlight_control &&
	    (setting->ext_md.avail_level_mask & EXT_MD_LEVEL_2) && (xbmc_dv_vp == 0))
	{
		vsif->vers.ver2.backlt_ctrl_MD_present = 1;
		vsif->vers.ver2.eff_tmax_PQ_hi = setting->ext_md.level_2.target_max_pq_h & 0xf;
		vsif->vers.ver2.eff_tmax_PQ_low = setting->ext_md.level_2.target_max_pq_l;
	} else {
		vsif->vers.ver2.backlt_ctrl_MD_present = 0;
		vsif->vers.ver2.eff_tmax_PQ_hi = 0;
		vsif->vers.ver2.eff_tmax_PQ_low = 0;
	}

	if (setting->dovi_ll_enable &&
	    (setting->ext_md.avail_level_mask & EXT_MD_LEVEL_255) && (xbmc_dv_vp == 0))
	{
		vsif->vers.ver2.auxiliary_MD_present = 1;
		vsif->vers.ver2.auxiliary_runmode = setting->ext_md.level_255.run_mode;
		vsif->vers.ver2.auxiliary_runversion = setting->ext_md.level_255.run_version;
		vsif->vers.ver2.auxiliary_debug0 = setting->ext_md.level_255.dm_debug_0;
	} else {
		vsif->vers.ver2.auxiliary_MD_present = 0;
		vsif->vers.ver2.auxiliary_runmode = 0;
		vsif->vers.ver2.auxiliary_runversion = 0;
		vsif->vers.ver2.auxiliary_debug0 = 0;
	}
	return 0;
}

static int notify_vd_signal_to_amvideo(struct vd_signal_info_s *vd_signal)
{
	static int pre_signal = -1;
#ifdef CONFIG_AMLOGIC_MEDIA_VIDEO
	if (pre_signal != vd_signal->signal_type) {
		vd_signal->vd1_signal_type =
			SIGNAL_DOVI;
		vd_signal->vd2_signal_type =
			SIGNAL_DOVI;
		amvideo_notifier_call_chain(
			AMVIDEO_UPDATE_SIGNAL_MODE,
			(void *)vd_signal);
	}
#endif
	pre_signal = vd_signal->signal_type;
	return 0;
}

static inline void clear_hdr10_data_primaries_wp_lum(void)
{
	memset(hdr10_data.primaries, 0, sizeof(hdr10_data.primaries));
	memset(hdr10_data.white_point, 0, sizeof(hdr10_data.white_point));
	memset(hdr10_data.luminance, 0, sizeof(hdr10_data.luminance));
	hdr10_data.max_content = 0;
	hdr10_data.max_frame_average = 0;
}

static inline u32 vsvdb_chroma_to_inorm(u32 v, u32 scale)
{
	return (v * INORM + (scale >> 1)) / scale;
}

static inline bool vsvdb_chroma_matches(const u32 *c, const u8 *std)
{
	int i;

	for (i = 0; i < 6; i++)
		if (c[i] != std[i])
			return false;

	return true;
}

static inline void set_hdr10_data_primaries(const u32 *c, u32 scale)
{
	hdr10_data.primaries[0][0] = vsvdb_chroma_to_inorm(c[0], scale);
	hdr10_data.primaries[0][1] = vsvdb_chroma_to_inorm(c[1], scale);
	hdr10_data.primaries[1][0] = vsvdb_chroma_to_inorm(c[2], scale);
	hdr10_data.primaries[1][1] = vsvdb_chroma_to_inorm(c[3], scale);
	hdr10_data.primaries[2][0] = vsvdb_chroma_to_inorm(c[4], scale);
	hdr10_data.primaries[2][1] = vsvdb_chroma_to_inorm(c[5], scale);
}

static inline bool set_hdr10_data_primaries_std(const u32 *c)
{
	if (vsvdb_chroma_matches(c, bt2020_vsvdb_cs))
		memcpy(hdr10_data.primaries, bt2020_primaries, sizeof(bt2020_primaries));
	else if (vsvdb_chroma_matches(c, p3_vsvdb_cs))
		memcpy(hdr10_data.primaries, p3_primaries, sizeof(p3_primaries));
	else if (vsvdb_chroma_matches(c, bt709_vsvdb_cs))
		memcpy(hdr10_data.primaries, bt709_primaries, sizeof(bt709_primaries));
	else
		return false;

	return true;
}

static inline void set_dolby_vsvdb_source_cs(void)
{
	const u8 *table = new_dovi_setting.vsvdb_tbl;
	u32 len = new_dovi_setting.vsvdb_len;
	s32 xy[6];
	u32 c[6];
	int i;

	memset(hdr10_data.primaries, 0, sizeof(hdr10_data.primaries));
	/* Decode exactly the gamut used by Core 3, including short V1 RY.
	 * Its RGB order becomes GBR in the static HDR10 metadata. */
	if (dv_hdr10_primaries(table, len, xy)) {
		for (i = 0; i < 6; i++)
			c[i] = xy[(i + 2) % 6];
		if ((table[5] >> 5) == 1 && len == 12) {
			for (i = 0; i < 6; i++)
				c[i] >>= 4;
			if (!set_hdr10_data_primaries_std(c))
				set_hdr10_data_primaries(c, 256);
		} else {
			set_hdr10_data_primaries(c, 4096);
		}
	}

	memcpy(hdr10_data.white_point, d65_white_point, sizeof(d65_white_point));
}

static u16 dv_source_pq(unsigned int offset)
{
	int id = current_id;

	if (!md_buf[id] || md_buf_size[id] < offset + sizeof(u16))
		return 0;
	return get_unaligned_be16(md_buf[id] + offset);
}

static inline void extract_dolby_vsvdb_source_lum(u16* min, u16* max)
{
  const unsigned char *x = &new_dovi_setting.vsvdb_tbl[5];
  const unsigned char version = (x[0] >> 5) & 0x07;

  switch (version)
  {
    case 0:
      *min = (x[14] << 4) | (x[13] >> 4);
      *max = (x[15] << 4) | (x[13] & 0x0F);
      break;

    case 1:
      *min = min_direct_to_pq_lut[(x[2] >> 1)];
      *max = max_direct_to_pq_lut[(x[1] >> 1)];
      break;

    case 2:
      *min = 20 * (x[1] >> 3);
      *max = 2055 + 65 * (x[2] >> 3);
      break;
  }

  if ((debug_dolby & 4) && dump_enable)
  	pr_info("DOLBY extract_dolby_vsvdb_source_lum: extract vsvdb lum: version [%d], min [%hu] max [%hu]\n", version, *min, *max);
}

static inline u8 find_closest_lut_index(u16 value, const u16 *lut, int lut_size)
{
  u8 low = 0, high = (lut_size - 1);

  if (value <= lut[low]) return low;
  if (value >= lut[high]) return high;

  while ((high - low) > 1) {
    u8 mid = (low + high) / 2;
    if (lut[mid] == value) return mid;  // Exact match

    (lut[mid] < value) ? (low = mid) : (high = mid);
  }

  return ((value - lut[low]) < (lut[high] - value)) ? low : high;
}

static const u16 max_direct_to_nits_lut[128] = {
   100,  150,  200,  250,  300,  350,  400,  450,  500,  550,  600,  650,  700,  750,  800,  850,
   900,  950, 1000, 1050, 1100, 1150, 1200, 1250, 1300, 1350, 1400, 1450, 1500, 1550, 1600, 1650,
  1700, 1750, 1800, 1850, 1900, 1950, 2000, 2050, 2100, 2150, 2200, 2250, 2300, 2350, 2400, 2450,
  2500, 2550, 2600, 2650, 2700, 2750, 2800, 2850, 2900, 2950, 3000, 3050, 3100, 3150, 3200, 3250,
  3300, 3350, 3400, 3450, 3500, 3550, 3600, 3650, 3700, 3750, 3800, 3850, 3900, 3950, 4000, 4050,
  4100, 4150, 4200, 4250, 4300, 4350, 4400, 4450, 4500, 4550, 4600, 4650, 4700, 4750, 4800, 4850,
  4900, 4950, 5000, 5050, 5100, 5150, 5200, 5250, 5300, 5350, 5400, 5450, 5500, 5550, 5600, 5650,
  5700, 5750, 5800, 5850, 5900, 5950, 6000, 6050, 6100, 6150, 6200, 6250, 6300, 6350, 6400, 6450
};

static const u16 max_direct_to_pq_lut_2[32] = {
  2055, 2120, 2185, 2250, 2315, 2380, 2445, 2510, 2575, 2640, 2705, 2770, 2835, 2900, 2965, 3030,
  3095, 3160, 3225, 3290, 3355, 3420, 3485, 3550, 3615, 3680, 3745, 3810, 3875, 3940, 4005, 4070
};

static const u16 max_direct_to_nits_lut_2_adj[32] = {
    94,  110,  129,  150,  175,  204,  237,  276,  320,  372,  431,  499,  578,  670,  775,  897,
  1037, 1200, 1387, 1605, 1856, 2147, 2485, 2876, 3330, 3857, 4470, 5183, 6014, 6982, 8113, 9434
};

static inline void set_hdr10_data_for_dv_ll(void)
{
	u16 vsvdb_max = 0;
	u16 vsvdb_min = 0;

	hdr10_data.features =
	  (1 << 29)   // 1 video available / present
	| (5 << 26)   // 5 unspecified
	| (0 << 25)   // 0 limited range
	| (1 << 24)   // 1 color available / present
	| (9 << 16)   // 9 primaries bt2020
	| (0x10 << 8) // 16 transfer char. smpte-st-2084
	| (10 << 0);  // 10 matrix co. bt2020c / 9  bt2020nc

	set_dolby_vsvdb_source_cs();

	extract_dolby_vsvdb_source_lum(&vsvdb_min, &vsvdb_max);

	hdr10_data.luminance[0] =
		(vsvdb_max < 2852) ? 0x0258 :
		(vsvdb_max < 3096) ? 0x03E8 :
		(vsvdb_max < 3389) ? 0x07D0 :
		(vsvdb_max < 3697) ? 0x0FA0 : 0x2710;

	switch (vsvdb_max)
	{
		case 3079:
			hdr10_data.max_content = 0x041A;
			break;
		case 3377:
			hdr10_data.max_content = 0x0802;
			break;
		case 3690:
			hdr10_data.max_content = 0x0FD2;
			break;
		case 4070:
			hdr10_data.max_content = 0x2710;
			break;
		default:
		{
			const unsigned char *x = &new_dovi_setting.vsvdb_tbl[5];
			const unsigned char v = (x[0] >> 5) & 0x07;
			u8 vsvdb_max_idx = 0;
			switch (v)
			{
				case 0:
				case 1:
				{
					vsvdb_max_idx = find_closest_lut_index(vsvdb_max, max_direct_to_pq_lut, 128) + 1;
					if (vsvdb_max_idx > 127)
						hdr10_data.max_content = 0x2710;
					else
						hdr10_data.max_content = max_direct_to_nits_lut[vsvdb_max_idx];
					break;
				}
				case 2:
				{
					vsvdb_max_idx = find_closest_lut_index(vsvdb_max, max_direct_to_pq_lut_2, 32) + 1;
					if (vsvdb_max_idx > 30)
						hdr10_data.max_content = 0x2710;
					else
						hdr10_data.max_content = max_direct_to_nits_lut_2_adj[vsvdb_max_idx];
					break;
				}
				default:
					break;
			}
			break;
		}
	}

	hdr10_data.max_frame_average = hdr10_data.max_content * 4 / 10;

	hdr10_data.luminance[1] =
		(vsvdb_min < 10) ? 0x0001 :
		(vsvdb_min < 17) ? 0x0002 :
		(vsvdb_min < 26) ? 0x0005 :
		(vsvdb_min < 38) ? 0x000A :
		(vsvdb_min < 62) ? 0x0014 : 0x0032;

	xbmc_dv_hdr10_for_dv_ll_inject_num += 1;
}

static inline void set_dolby_vsvdb(const unsigned char *vsvdb_tbl, u32 vsvdb_len)
{
	if (vsvdb_len > sizeof(new_dovi_setting.vsvdb_tbl))
		vsvdb_len = sizeof(new_dovi_setting.vsvdb_tbl);
	memset(new_dovi_setting.vsvdb_tbl, 0, sizeof(new_dovi_setting.vsvdb_tbl));
	if (vsvdb_tbl && vsvdb_len)
		memcpy(new_dovi_setting.vsvdb_tbl, vsvdb_tbl, vsvdb_len);
	new_dovi_setting.vsvdb_len = vsvdb_len;
	new_dovi_setting.vsvdb_changed = 1;

	if ((debug_dolby & 4) && dump_enable)
		dump_buffer("DOLBY: set_dolby_vsvdb - VSVDB Table", new_dovi_setting.vsvdb_tbl, new_dovi_setting.vsvdb_len);
}

/* Called with vsvdb_lock held. Compare the receiver's unmodified block:
 * the per-source luminance clamp changes new_dovi_setting in place. */
static void load_dolby_vsvdb(const struct dv_info *dv_info, enum signal_format_enum src_format,
			     bool force_injected_vsvdb)
{
	static u8 last_sink[sizeof(dv_info->rawdata)];
	static u32 last_sink_len;
	u8 sink[sizeof(last_sink)];
	u32 len = 0;

	if (dv_info && dv_info->ieeeoui == 0x00d046 && dv_info->block_flag == CORRECT) {
		len = min_t(u32, dv_info->length + 1, sizeof(sink));
		memcpy(sink, dv_info->rawdata, len);
	}
	if (len != last_sink_len || (len && memcmp(sink, last_sink, len))) {
		memcpy(last_sink, sink, len);
		last_sink_len = len;
		reset_vsvdb_counters();
	}
	if (xbmc_dv_vsvdb_inject_num >= 24)
		return;

	if (len && xbmc_dv_vp == 0) {
		set_dolby_vsvdb(sink, len);
		if ((xbmc_dv_type != 0 || force_injected_vsvdb) && !xbmc_dv_vsvdb_inject)
		{
			unsigned char *x = &new_dovi_setting.vsvdb_tbl[5];
			const unsigned char v = (x[0] >> 5) & 0x07;	
			u16 vsvdb_max = 0;
			u16 vsvdb_min = 0;
			extract_dolby_vsvdb_source_lum(&vsvdb_min, &vsvdb_max);

			if ((src_format == FORMAT_DOVI) || (src_format == FORMAT_DOVI_LL))
				xbmc_dv_md_source_max_pq = dv_source_pq(66);
			else
				xbmc_dv_md_source_max_pq =  vsvdb_max;

			if (xbmc_dv_vsvdb_v1 && (v == 2) && (((vsvdb_max > 2671) && (vsvdb_max < 3907)) || ((vsvdb_max > 3906) && (xbmc_dv_md_source_max_pq != 4095))))
			{
				unsigned char temp, temp_2;
				u8 max_idx_2;
				u16 temp_max_2;
				u8 max_idx_1;

				x[0] = 0x27;
				max_idx_2 = x[2] >> 3;
				temp_max_2 = max_direct_to_pq_lut_2[max_idx_2];
				max_idx_1 = find_closest_lut_index(temp_max_2, max_direct_to_pq_lut, 128);
				if ((max_idx_1 > 17) && (max_idx_1 < 127)) max_idx_1 = max_idx_1 + 1;
				x[1] = max_idx_1 << 1;
				x[2] = 0x01;
				temp = x[3];
				x[3] = (x[5] << 5) | ((x[6] << 2) & 0x1C) | 0x01;
				temp_2 = x[4];
				x[4] = (temp & 0xFE) | ((x[6] >> 3) & 0x01);
				temp = x[5];
				x[5] = (temp_2 & 0xFE) | ((x[6] >> 4) & 0x01);
				temp_2 = x[6];
				x[6] = (temp & 0xF8) | (temp_2 >> 5);
				/* Short V1 has no V2 extension bytes. */
				new_dovi_setting.vsvdb_tbl[0] = 0xeb;
				new_dovi_setting.vsvdb_len = 12;
				memset(x + 7, 0, sizeof(new_dovi_setting.vsvdb_tbl) - 12);
			}
		}
	}

	if (!len || xbmc_dv_vp || ((xbmc_dv_type || force_injected_vsvdb) && xbmc_dv_vsvdb_inject)) {
		if (xbmc_dv_vsvdb_payload[0])
			set_dolby_vsvdb(injected_vsvdb, sizeof(injected_vsvdb));
		else if (!len || xbmc_dv_vp)
			set_dolby_vsvdb(NULL, 0);
	}
	{
		static unsigned char last_loaded_vsvdb_tbl[sizeof(new_dovi_setting.vsvdb_tbl)];
		static u32 last_loaded_vsvdb_len;

		if (new_dovi_setting.vsvdb_len != last_loaded_vsvdb_len ||
		    (new_dovi_setting.vsvdb_len &&
		     memcmp(new_dovi_setting.vsvdb_tbl, last_loaded_vsvdb_tbl,
			    new_dovi_setting.vsvdb_len) != 0)) {
			last_loaded_vsvdb_len = new_dovi_setting.vsvdb_len;
			if (last_loaded_vsvdb_len)
				memcpy(last_loaded_vsvdb_tbl, new_dovi_setting.vsvdb_tbl,
				       last_loaded_vsvdb_len);
			xbmc_dv_vsvdb_source_lum_limit_num = 0;
			xbmc_dv_hdr10_for_dv_ll_inject_num = 0;
		}
	}
	xbmc_dv_vsvdb_inject_num += 1;
}

/* #define HDMI_SEND_ALL_PKT */
static u32 last_dst_format = FORMAT_SDR;
static u32 dv_out_target_max_nits(enum signal_format_enum src_format,
				  enum signal_format_enum dst_format)
{
	if (dst_format < FORMAT_DOVI || dst_format > FORMAT_SDR)
		return 0;

	return dolby_vision_target_max[dv_target_lum_row(src_format)][dst_format];
}

static int send_hdmi_pkt_locked
	(enum signal_format_enum src_format,
	 enum signal_format_enum dst_format,
	 const struct vinfo_s *vinfo, struct vframe_s *vf, bool *packet_ready,
	 enum dv_hdr_wire_failure *failure)
{
	unsigned long vsvdb_flags;
	struct hdr10_infoframe *p_hdr;
	enum signal_format_enum effective_src = src_format;
	int i;
	static int sdr_transition_delay;
	struct vout_device_s *vdev = vinfo ? vinfo->vout_device : NULL;
	bool force_sdr = dst_format == FORMAT_SDR &&
		(dolby_vision_policy == DOLBY_VISION_FORCE_OUTPUT_MODE ||
		 cur_cp_frame.hdr_route.generation) &&
		dv_is_sdr_core_mode(dolby_vision_mode);
	bool hdr10_over_ipt = dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS &&
		dv_hdr_uses_hdr10_over_ipt(&cur_cp_frame.hdr_route);
	bool exits_dv = dst_format == FORMAT_HDR10 || force_sdr;
	int signal = -1;

	if (dst_format == FORMAT_DOVI &&
	    !dolby_vision_on &&
	    dolby_vision_target_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS &&
	    dolby_vision_status == BYPASS_PROCESS) {
		dolby_vision_flags &= ~FLAG_FORCE_HDMI_PKT;
		return -1;
	}
	if (dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS &&
	    cur_cp_frame.output_generation)
		effective_src = cur_cp_frame.algo_src_format;

	if ((debug_dolby & 0x100))
		pr_dolby_dbg("[%s]src_format %d, dst %d, last %d:\n",
		             __func__, effective_src, dst_format, last_dst_format);

	/* A deliberate output change must not inherit a source-gap VSIF hold.
	 * Verify TX accepted the clear before publishing any non-DV metadata.
	 */
	if (hdr10_over_ipt && (dst_format != FORMAT_DOVI || !dovi_setting.dovi_ll_enable))
		return -1;
	if ((exits_dv && last_dst_format == FORMAT_DOVI) ||
	    ((exits_dv || hdr10_over_ipt) && vdev && vdev->dv_transport_cleared &&
	     !vdev->dv_transport_cleared())) {
		dv_packet_output_generation = 0;
		if (!dv_exit_dovi_transport(vinfo)) {
			*failure = DV_HDR_WIRE_TRANSPORT;
			return -1;
		}
	}

	/* A managed conversion takes ownership from the native VPP route. Drop
	 * its delayed packets before sending the new format, even on a held frame.
	 */
	if (cur_cp_frame.hdr_route.generation &&
	    (dv_packet_output_generation != dv_output_generation ||
	     !dv_hdr_route_same_wire(&dv_hdr_packet_route, &cur_cp_frame.hdr_route)) &&
	    (dst_format == FORMAT_HDR10 || dst_format == FORMAT_DOVI || force_sdr))
		amvecm_retire_dynamic_hdr(vinfo, AMDV_DYN_FMT_NONE);

	if (force_sdr) {
		bool wcg = cur_cp_frame.sdr && READ_ONCE(dv_cp_wcg_matrix);

		if (!vdev || !vdev->fresh_tx_hdr_pkt)
			return -1;
		if (last_dst_format != FORMAT_SDR || wcg != READ_ONCE(last_sdr_wcg_bt2020) ||
		    dv_packet_output_generation != dv_output_generation ||
		    !dv_hdr_route_same_wire(&dv_hdr_packet_route, &cur_cp_frame.hdr_route) ||
		    (dolby_vision_flags & FLAG_FORCE_HDMI_PKT)) {
			struct master_display_info_s pkt = {0};

			pkt.features = (1 << 29) | (5 << 26) | (1 << 24) |
				       ((wcg ? C_BT2020 : C_BT709) << 16) |
				       (T_BT709 << 8) | (wcg ? 9 : 1);
			vdev->fresh_tx_hdr_pkt(&pkt);
			WRITE_ONCE(last_sdr_wcg_bt2020, wcg);
		}
		/* A verified SDR packet also covers subsequent frames on this route. */
		*packet_ready = true;
		sdr_transition_delay = 0;
		vsif_hold_active = false;
		last_dst_format = FORMAT_SDR;
		signal = SIGNAL_SDR;
	} else if (dst_format == FORMAT_HDR10) {
		struct master_display_info_s pkt_hdr10;

		memset(&pkt_hdr10, 0, sizeof(pkt_hdr10));
		sdr_transition_delay = 0;
		vsif_hold_active = false;
		WRITE_ONCE(last_sdr_wcg_bt2020, false);
		if (cur_cp_frame.hdr) {
			spin_lock_irqsave(&vsvdb_lock, vsvdb_flags);
			if (xbmc_dv_hdr10_for_dv_ll_inject_num < 24 || !hdr10_data.features)
				set_hdr10_data_for_dv_ll();
			pkt_hdr10 = hdr10_data;
			spin_unlock_irqrestore(&vsvdb_lock, vsvdb_flags);
		} else {
			p_hdr = &dovi_setting.hdr_info;
			pkt_hdr10.features =
				  (1 << 29)   // video available
				| (5 << 26)   // unspecified
				| (0 << 25)   // limit
				| (1 << 24)   // color available
				| (9 << 16)   // bt2020
				| (0x10 << 8) // smpte-st-2084
				| (10 << 0);  // bt2020c

			/* need invert to g,b,r */
			pkt_hdr10.primaries[0][0] = (p_hdr->primaries_x_1_msb << 8) | p_hdr->primaries_x_1_lsb;
			pkt_hdr10.primaries[0][1] = (p_hdr->primaries_y_1_msb << 8) | p_hdr->primaries_y_1_lsb;
			pkt_hdr10.primaries[1][0] = (p_hdr->primaries_x_2_msb << 8) | p_hdr->primaries_x_2_lsb;
			pkt_hdr10.primaries[1][1] = (p_hdr->primaries_y_2_msb << 8) | p_hdr->primaries_y_2_lsb;
			pkt_hdr10.primaries[2][0] = (p_hdr->primaries_x_0_msb << 8) | p_hdr->primaries_x_0_lsb;
			pkt_hdr10.primaries[2][1] = (p_hdr->primaries_y_0_msb << 8) | p_hdr->primaries_y_0_lsb;

			pkt_hdr10.white_point[0] = (p_hdr->white_point_x_msb << 8) | p_hdr->white_point_x_lsb;
			pkt_hdr10.white_point[1] = (p_hdr->white_point_y_msb << 8) | p_hdr->white_point_y_lsb;

			{
				u32 tgt_max = dv_out_target_max_nits(src_format, dst_format);
				u32 tgt_min = dolby_vision_target_min;
				u32 max_lum = (p_hdr->max_display_mastering_lum_msb << 8) | p_hdr->max_display_mastering_lum_lsb;
				u32 min_lum = (p_hdr->min_display_mastering_lum_msb << 8) | p_hdr->min_display_mastering_lum_lsb;
				u32 mcll = ((u32)p_hdr->max_content_light_level_msb << 8) | p_hdr->max_content_light_level_lsb;
				u32 mfall = ((u32)p_hdr->max_frame_avg_light_level_msb << 8) | p_hdr->max_frame_avg_light_level_lsb;
				bool mapped = !dovi_setting.dovi2hdr10_nomapping &&
					(effective_src == FORMAT_DOVI || effective_src == FORMAT_HDR10 ||
					 effective_src == FORMAT_HLG);

				if (mapped && tgt_max && tgt_max <= 0xffff && tgt_max != max_lum) {
					max_lum = tgt_max;
					min_lum = (tgt_min && tgt_min <= 0xffff) ? tgt_min : 0;
					mcll = 0;
					mfall = 0;
				}

				pkt_hdr10.luminance[0] = max_lum;
				pkt_hdr10.luminance[1] = min_lum;
				pkt_hdr10.max_content = mcll;
				pkt_hdr10.max_frame_average = mfall;
			}
		}

		if (vdev && vdev->fresh_tx_hdr_pkt) {
			vdev->fresh_tx_hdr_pkt(&pkt_hdr10);
			*packet_ready = true;
		}
#ifdef HDMI_SEND_ALL_PKT
		if (vinfo && vinfo->vout_device && vinfo->vout_device->fresh_tx_vsif_pkt)
			vinfo->vout_device->fresh_tx_vsif_pkt(0, 0, NULL, true);
#endif
		if (last_dst_format != FORMAT_HDR10 || (dolby_vision_flags & FLAG_FORCE_HDMI_PKT))
			pr_dolby_dbg("send hdmi pkt: HDR10\n");

		last_dst_format = dst_format;
		signal = SIGNAL_HDR10;
		if (debug_dolby & 8) {
			pr_dolby_dbg("Info frame for hdr10:\n");
			for (i = 0; i < 3; i++)
				pr_dolby_dbg("\tprimaries[%1d] = %04x, %04x\n",
					     i,
					     pkt_hdr10.primaries[i][0],
					     pkt_hdr10.primaries[i][1]);
			pr_dolby_dbg("\twhite_point = %04x, %04x\n",
				pkt_hdr10.white_point[0],
				pkt_hdr10.white_point[1]);
			pr_dolby_dbg("\tMax = %d\n",
				pkt_hdr10.luminance[0]);
			pr_dolby_dbg("\tMin = %d\n",
				pkt_hdr10.luminance[1]);
			pr_dolby_dbg("\tMCLL = %d\n",
				pkt_hdr10.max_content);
			pr_dolby_dbg("\tMPALL = %d\n\n",
				pkt_hdr10.max_frame_average);
		}

	} else if (dst_format == FORMAT_DOVI && dovi_setting.dovi_ll_enable &&
		   (hdr10_over_ipt || (!cur_cp_frame.hdr_route.prepare_wire &&
				     READ_ONCE(xbmc_dv_hdr10_for_dv_ll)))) {
		struct master_display_info_s pkt_hdr10;

		sdr_transition_delay = 0;
		spin_lock_irqsave(&vsvdb_lock, vsvdb_flags);

		if (((xbmc_dv_vp == 1) || (xbmc_dv_vp == 2)) &&
		    (effective_src == FORMAT_DOVI || effective_src == FORMAT_DOVI_LL) &&
		    xbmc_dv_hdr10_for_dv_ll_inject_num < 24)
		{	
			hdr10_data.features =
			  (1 << 29)   // 1 video available / present
			| (5 << 26)   // 5 unspecified
			| (0 << 25)   // 0 limited range
			| (1 << 24)   // 1 color available / present
			| (9 << 16)   // 9 primaries bt2020
			| (0x10 << 8) // 16 transfer char. smpte-st-2084
			| (10 << 0);  // 10 matrix co. bt2020c / 9  bt2020nc

			set_dolby_vsvdb_source_cs();

			xbmc_dv_md_source_max_pq = dv_source_pq(66);

			hdr10_data.luminance[0] =
				(xbmc_dv_md_source_max_pq == 3079) ? 0x03E8 :
				(xbmc_dv_md_source_max_pq == 3388) ? 0x07D0 :
				(xbmc_dv_md_source_max_pq == 3696) ? 0x0FA0 :
				(xbmc_dv_md_source_max_pq == 4095) ? 0x2710 :
				(xbmc_dv_md_level_6_max_lum != 0)  ? xbmc_dv_md_level_6_max_lum : xbmc_dv_hdr10_max_lum;

			xbmc_dv_md_source_min_pq = dv_source_pq(64);

			hdr10_data.luminance[1] =
				(xbmc_dv_md_source_min_pq == 0)   ? 0x0001 :
				(xbmc_dv_md_source_min_pq == 7)   ? 0x0001 :
				(xbmc_dv_md_source_min_pq == 10)  ? 0x0002 :
				(xbmc_dv_md_source_min_pq == 17)  ? 0x0005 :
				(xbmc_dv_md_source_min_pq == 26)  ? 0x000A :
				(xbmc_dv_md_source_min_pq == 38)  ? 0x0014 :
				(xbmc_dv_md_source_min_pq == 62)  ? 0x0032 :
				(xbmc_dv_md_level_6_min_lum != 0) ? xbmc_dv_md_level_6_min_lum : xbmc_dv_hdr10_min_lum;

			if (xbmc_dv_el_type == 1)
			{
				hdr10_data.max_content = (xbmc_dv_md_level_6_max_cll != 0) ? xbmc_dv_md_level_6_max_cll : xbmc_dv_hdr10_max_cll;
				hdr10_data.max_frame_average = (xbmc_dv_md_level_6_max_fall != 0) ? xbmc_dv_md_level_6_max_fall : xbmc_dv_hdr10_max_fall;
			}
			else if (xbmc_dv_profile == 5)
			{
				hdr10_data.max_content = xbmc_dv_md_level_6_max_cll;
				hdr10_data.max_frame_average = xbmc_dv_md_level_6_max_fall;
			}
			else
			{
				if (xbmc_dv_md_level_6_max_cll > xbmc_dv_hdr10_max_cll)
				{
					hdr10_data.max_content = xbmc_dv_md_level_6_max_cll;
					hdr10_data.max_frame_average = xbmc_dv_md_level_6_max_fall;
				}
				else
				{
					hdr10_data.max_content = xbmc_dv_hdr10_max_cll;
					hdr10_data.max_frame_average = xbmc_dv_hdr10_max_fall;
				}
			}
			xbmc_dv_hdr10_for_dv_ll_inject_num += 1;
		}
		else
		{
			 if (xbmc_dv_hdr10_for_dv_ll_inject_num < 24 || !hdr10_data.features)
				set_hdr10_data_for_dv_ll();
		}

		pkt_hdr10 = hdr10_data;
		spin_unlock_irqrestore(&vsvdb_lock, vsvdb_flags);

		if (vdev && vdev->fresh_tx_hdr_pkt) {
			vdev->fresh_tx_hdr_pkt(&pkt_hdr10);
			*packet_ready = true;
		}

		last_dst_format = dst_format;
		WRITE_ONCE(last_sdr_wcg_bt2020, false);
		signal = SIGNAL_HDR10;

	} else if (dst_format == FORMAT_DOVI) {
		struct dv_vsif_para vsif;

		sdr_transition_delay = 0;
		WRITE_ONCE(last_sdr_wcg_bt2020, false);

		memset(&vsif, 0, sizeof(vsif));
		if (vinfo) prepare_vsif_pkt(&vsif, &dovi_setting, vinfo, effective_src);

#ifdef HDMI_SEND_ALL_PKT
		{
			struct master_display_info_s pkt_hdr10;

			memset(&pkt_hdr10, 0, sizeof(pkt_hdr10));
			pkt_hdr10.features =
				  (1 << 29)	/* video available */
				| (5 << 26)	/* unspecified */
				| (0 << 25)	/* limit */
				| (1 << 24)	/* color available */
				| (1 << 16)	/* bt709 */
				| (1 << 8)	/* bt709 */
				| (1 << 0);	/* bt709 */
			if (vinfo && vinfo->vout_device &&
			    vinfo->vout_device->fresh_tx_hdr_pkt)
				vinfo->vout_device->fresh_tx_hdr_pkt(&pkt_hdr10);
		}
#endif
		if ((debug_dolby & 4) && dump_enable)		
			pr_info("DOLBY send_hdmi_pkt: dovi_setting.dovi_ll_enable [%x], dovi_setting.diagnostic_enable [%x]\n", dovi_setting.dovi_ll_enable, dovi_setting.diagnostic_enable);
		if (vinfo && vinfo->vout_device && vinfo->vout_device->fresh_tx_vsif_pkt)
		{
			if (dovi_setting.dovi_ll_enable)
				vinfo->vout_device->fresh_tx_vsif_pkt(
				                    EOTF_T_LL_MODE,
				                    (dovi_setting.diagnostic_enable || (xbmc_dv_vp == 5) || (xbmc_dv_vp == 7))
				                      ? RGB_10_12BIT
				                      : ((xbmc_dv_vp == 4) || (xbmc_dv_vp == 6))
				                      ? YUV444_10_12BIT
				                      : YUV422_BIT12,
				                    &vsif, false);
			else
				vinfo->vout_device->fresh_tx_vsif_pkt(
				                    EOTF_T_DOLBYVISION,
				                    (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL)
				                      ? RGB_8BIT
				                      : YUV422_BIT12,
				                    &vsif, false);
			*packet_ready = true;
		}

		if (last_dst_format != FORMAT_DOVI || (dolby_vision_flags & FLAG_FORCE_HDMI_PKT))
			pr_dolby_dbg("send hdmi pkt: %s\n", dovi_setting.dovi_ll_enable ? "LL" : "DV");

		last_dst_format = dst_format;
		vsif_hold_active = false;
		signal = SIGNAL_DOVI;

	} else if (last_dst_format != dst_format) {
		if (last_dst_format == FORMAT_HDR10) {
			sdr_transition_delay = 0;
			if (cur_cp_frame.sdr || !(vf && (is_hlg_frame(vf) ||
				is_hdr10plus_frame(vf)))) {
				struct master_display_info_s pkt_hdr10;

				memset(&pkt_hdr10, 0, sizeof(pkt_hdr10));
				pkt_hdr10.features =
					  (1 << 29)	/* video available */
					| (5 << 26)	/* unspecified */
					| (0 << 25)	/* limit */
					| (1 << 24)	/* color available */
					| (1 << 16)	/* bt709 */
					| (1 << 8)	/* bt709 */
					| (1 << 0);	/* bt709 */
				if (vinfo && vinfo->vout_device &&
				    vinfo->vout_device->fresh_tx_hdr_pkt) {
					vinfo->vout_device->fresh_tx_hdr_pkt
					(&pkt_hdr10);
					last_dst_format = dst_format;
				}
			}

		} else if (last_dst_format == FORMAT_DOVI) {

			if (dolby_vision_vsif_hold) {
				if (!vsif_hold_active) {
					vsif_hold_active = true;
					if (debug_dolby & 2)
						pr_dolby_dbg("send pkt: VSIF held across source gap (disc session)\n");
				}
				sdr_transition_delay = 0;
				if (dolby_vision_flags & FLAG_FORCE_HDMI_PKT)
					dolby_vision_flags &= ~FLAG_FORCE_HDMI_PKT;
				return -1;
			}

			if (vinfo && vinfo->vout_device && vinfo->vout_device->fresh_tx_vsif_pkt) {

				if (vf && (is_hlg_frame(vf) ||
					is_hdr10plus_frame(vf) ||
					is_cuva_frame(vf))) {

					// HLG/HDR10+/cuva case: first switch to SDR immediately.
					if (debug_dolby & 2) pr_dolby_dbg("send pkt: HDR10+/HLG: signal SDR first\n");
					vinfo->vout_device->fresh_tx_vsif_pkt(0, 0, NULL, true);
					last_dst_format = dst_format;
					sdr_transition_delay = 0;

				} else if (sdr_transition_delay >= MAX_TRANSITION_DELAY) {

					if (debug_dolby & 2) pr_dolby_dbg("send pkt: VSIF disabled, signal SDR\n");
					vinfo->vout_device->fresh_tx_vsif_pkt(0, 0, NULL, true);
					last_dst_format = dst_format;
					sdr_transition_delay = 0;

				} else {
					if (sdr_transition_delay == 0) {
						if (debug_dolby & 2) pr_dolby_dbg("send pkt: disable Dovi/H14b VSIF\n");
						vinfo->vout_device->fresh_tx_vsif_pkt(0, 0, NULL, false);
					}
					sdr_transition_delay++;
				}
			}
		}
		signal = SIGNAL_SDR;
	}

	if (!force_sdr && dst_format == FORMAT_SDR && last_dst_format == FORMAT_SDR) {
		bool want_wcg = cur_cp_frame.sdr && READ_ONCE(dv_cp_wcg_matrix);
		bool was_wcg = READ_ONCE(last_sdr_wcg_bt2020);

		if (want_wcg != was_wcg ||
		    (want_wcg && (dolby_vision_flags & FLAG_FORCE_HDMI_PKT))) {
			struct master_display_info_s pkt_hdr10;

			memset(&pkt_hdr10, 0, sizeof(pkt_hdr10));
			pkt_hdr10.features =
				  (1 << 29)                        /* video available */
				| (5 << 26)                        /* unspecified */
				| (0 << 25)                        /* limit */
				| (1 << 24)                        /* color available */
				| ((want_wcg ? 9 : 1) << 16)       /* C_BT2020 or C_BT709 */
				| (1 << 8)                         /* T_BT709 */
				| ((want_wcg ? 9 : 1) << 0);       /* BT.2020nc or BT.709 */
			if (vinfo && vinfo->vout_device &&
			    vinfo->vout_device->fresh_tx_hdr_pkt) {
				vinfo->vout_device->fresh_tx_hdr_pkt(&pkt_hdr10);
				WRITE_ONCE(last_sdr_wcg_bt2020, want_wcg);
			}
		}
	}

	if (dolby_vision_flags & FLAG_FORCE_HDMI_PKT) dolby_vision_flags &= ~FLAG_FORCE_HDMI_PKT;
	return signal;
}

static enum dv_hdr_wire_failure send_hdmi_pkt(enum signal_format_enum src_format,
					     enum signal_format_enum dst_format,
					     const struct vinfo_s *vinfo,
					     struct vframe_s *vf)
{
	struct vout_device_s *vdev = vinfo ? vinfo->vout_device : NULL;
	const struct dv_hdr_route *route = &cur_cp_frame.hdr_route;
	unsigned long flags;
	bool packet_ready = false;
	bool hdr10_over_ipt, sends_dv;
	enum dv_hdr_wire_failure failure = DV_HDR_WIRE_PACKET;
	int signal = -1;

	spin_lock_irqsave(&dv_output_lock, flags);
	hdr10_over_ipt = dv_hdr_uses_hdr10_over_ipt(route);
	sends_dv = dst_format == FORMAT_DOVI && !hdr10_over_ipt;
	if (dolby_vision_enable &&
	    (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS ||
	     (dv_hdr_route_current(route) &&
	      (!route->wire_token || dv_hdr_link_ready(vinfo)) &&
	      dv_core_output_generation == dv_output_generation &&
	      dv_core_output_mode == dolby_vision_mode &&
	      dst_format == dovi_setting.dst_format))) {
		signal = send_hdmi_pkt_locked(src_format, dst_format, vinfo, vf, &packet_ready,
					      &failure);
		if (packet_ready && dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS) {
			bool transport_matches = (sends_dv && !route->wire_token) ||
				!vdev || !vdev->dv_transport_cleared ||
				vdev->dv_transport_cleared() != sends_dv;

			if (transport_matches && (!hdr10_over_ipt || signal == SIGNAL_HDR10) &&
			    (!route->wire_token || dv_hdr_link_ready(vinfo))) {
				dv_packet_output_generation = dv_output_generation;
				dv_hdr_packet_route = *route;
				if (route->generation)
					dv_hdr_commit_route(route, &cur_cp_frame.hdr_route);
				failure = DV_HDR_WIRE_OK;
			} else if (!transport_matches && !sends_dv) {
				failure = DV_HDR_WIRE_TRANSPORT;
			}
		}
		/* Format/WCG hints can change even when TX verification fails. */
		if (failure && (packet_ready || route->generation) &&
		    dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS)
			dv_packet_output_generation = 0;
	}
	if (route->wire_token && failure && dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS)
		signal = -1;
	spin_unlock_irqrestore(&dv_output_lock, flags);
	if (signal >= 0) {
		struct vd_signal_info_s vd_signal = { .signal_type = signal };

		notify_vd_signal_to_amvideo(&vd_signal);
	}
	return failure;
}

static bool dv_hdr_packet_needs_retry(const struct dv_hdr_route *route)
{
	unsigned long flags;
	bool retry;

	spin_lock_irqsave(&dv_output_lock, flags);
	retry = dv_core_output_generation == dv_output_generation &&
		dv_core_output_mode == dolby_vision_mode &&
		dv_hdr_route_equal(&cur_cp_frame.hdr_route, route) &&
		(dv_packet_output_generation != dv_output_generation ||
		 !dv_hdr_route_equal(&dv_hdr_packet_route, route) ||
		 dv_hdr_wire_needs_commit(route));
	spin_unlock_irqrestore(&dv_output_lock, flags);
	return retry;
}

static bool dv_hdr_control_retry(const struct dv_hdr_route *route, const struct vinfo_s *vinfo)
{
	if (!dv_hdr_control_failed(route, false))
		return false;
	dv_hdr_fail_wire(route, vinfo, DV_HDR_WIRE_CONTROL);
	return true;
}

/* A held display frame can complete its packet independently of toggle flags. */
static bool dv_hdr_begin_display(struct vframe_s *vf, bool display_candidate,
				 const struct vinfo_s *vinfo, struct dv_hdr_route *route)
{
	enum dv_hdr_wire_failure failure;

	if (route->prepare_wire &&
	    (!display_candidate || vf->frame_dirty || (vf->flag & VFRAME_FLAG_DROP_FRAME)))
		return false;
	if (!dv_hdr_wire_ready(route, DV_HDR_WIRE_DISPLAY))
		return false;
	route->output_generation = READ_ONCE(dv_output_generation);
	if (route->wire_token &&
	    (!dv_hdr_accept_frame(route) || !dv_hdr_link_ready(vinfo) ||
	     dv_hdr_control_retry(route, vinfo)))
		return false;
	if (route->mode == AMDV_TARGET_ORIGINAL || !dv_hdr_route_prepared(route) ||
	    !dv_hdr_packet_needs_retry(route))
		return true;
	failure = send_hdmi_pkt(dovi_setting.src_format, dovi_setting.dst_format, vinfo, vf);
	dv_hdr_fail_wire(route, vinfo, failure);
	return false;
}

static void dv_hdr_finish_native(const struct dv_hdr_route *candidate, const struct vinfo_s *vinfo)
{
	const struct vout_device_s *vdev = vinfo ? vinfo->vout_device : NULL;
	struct dv_hdr_route route;
	unsigned long flags;
	bool reapply = false, blocked = false;

	spin_lock_irqsave(&dv_output_lock, flags);
	/* The parser can prepare a native fallback for a tokenless conversion. */
	spin_lock(&dv_hdr_lock);
	route = dv_hdr_pending_route;
	spin_unlock(&dv_hdr_lock);
	if (dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS ||
	    route.mode != AMDV_TARGET_ORIGINAL || route.generation != candidate->generation ||
	    route.cookie != candidate->cookie || route.epoch != candidate->epoch ||
	    route.frame_id != candidate->frame_id || route.wire_token != candidate->wire_token ||
	    !dv_hdr_route_current(&route))
		goto out;
	if (vdev && vdev->dv_transport_cleared &&
	    !vdev->dv_transport_cleared() && !dv_exit_dovi_transport(vinfo)) {
		blocked = true;
		goto out;
	}
	if (dolby_vision_enable || dolby_vision_on || dolby_vision_core1_on) {
		dv_enable_locked(0);
		route.output_generation = dv_output_generation;
		dv_hdr_prepare_route(&route);
		if (vdev && vdev->dv_transport_cleared && !vdev->dv_transport_cleared()) {
			blocked = true;
			goto out;
		}
	}
	reapply = dv_hdr_commit_route(&route, NULL);
out:
	spin_unlock_irqrestore(&dv_output_lock, flags);
	if (blocked)
		dv_hdr_fail_wire(&route, vinfo, DV_HDR_WIRE_TRANSPORT);
	if (reapply)
		amvecm_reapply_hdr_route();
}

static void send_hdmi_pkt_ahead
	(enum signal_format_enum dst_format,
	const struct vinfo_s *vinfo)
{
	bool dovi_ll_enable = false;
	bool diagnostic_enable = false;
	unsigned long flags;

	if (!dolby_vision_on &&
	    dolby_vision_target_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS &&
	    dolby_vision_status == BYPASS_PROCESS)
		return;

	if (is_dv_ll())
	{
		dovi_ll_enable = true;
		if (dolby_vision_ll_policy == DOLBY_VISION_LL_RGB444)
			diagnostic_enable = true;
	}

	if (dst_format == FORMAT_DOVI) {
		struct dv_vsif_para vsif;

		memset(&vsif, 0, sizeof(vsif));
		vsif.vers.ver2.low_latency = dovi_ll_enable;
		vsif.vers.ver2.dobly_vision_signal = 1;
		vsif.vers.ver2.backlt_ctrl_MD_present = 0;
		vsif.vers.ver2.eff_tmax_PQ_hi = 0;
		vsif.vers.ver2.eff_tmax_PQ_low = 0;
		vsif.vers.ver2.auxiliary_MD_present = 0;
		vsif.vers.ver2.auxiliary_runmode = 0;
		vsif.vers.ver2.auxiliary_runversion = 0;
		vsif.vers.ver2.auxiliary_debug0 = 0;

		spin_lock_irqsave(&dv_output_lock, flags);
		if (dolby_vision_enable &&
		    (dolby_vision_policy != DOLBY_VISION_FORCE_OUTPUT_MODE ||
		     dv_is_ipt_mode(dolby_vision_mode)) && vinfo && vinfo->vout_device &&
			vinfo->vout_device->fresh_tx_vsif_pkt)
		{
			if (dovi_ll_enable)
				vinfo->vout_device->fresh_tx_vsif_pkt(
				                    EOTF_T_DV_AHEAD,
				                    (diagnostic_enable || (xbmc_dv_vp == 5) || (xbmc_dv_vp == 7))
				                      ? RGB_10_12BIT
				                      : ((xbmc_dv_vp == 4) || (xbmc_dv_vp == 6))
				                      ? YUV444_10_12BIT
				                      : YUV422_BIT12,
				                    &vsif, false);
			else
				vinfo->vout_device->fresh_tx_vsif_pkt(
				                    EOTF_T_DV_AHEAD,
				                    (dolby_vision_target_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL)
				                      ? RGB_8BIT
				                      : YUV422_BIT12,
				                    &vsif, false);
		}
		spin_unlock_irqrestore(&dv_output_lock, flags);
		if (debug_dolby & 2) pr_dolby_dbg("send_hdmi_pkt ahead: %s\n", dovi_ll_enable ? "DV-LL" : "DV-Std");
	}
}

bool is_dv_standard_es(int dvel, int mflag, int width)
{
	return !((dolby_vision_profile == 4) && (dvel == 1) && (mflag == 0) && (width >= 3840));
}

static u32 last_total_md_size;
static u32 last_total_comp_size;
static u32 stb_vd1_display_size;

static void dv_l1_invalidate_pending_meta_for_session_locked(u32 sid)
{
	int i;
	bool cleared_active = false;

	for (i = 0; i < 2; i++) {
		if (dv_l1_meta_slots[i].is_synth &&
		    (sid == 0 || dv_l1_meta_slots[i].session == sid)) {
			memset(&dv_l1_meta_slots[i], 0, sizeof(dv_l1_meta_slots[i]));
			md_buf_size[i] = 0;
			if (i == (current_id & 1))
				cleared_active = true;
		}
	}
	if (dv_l1_pending_setting_id.is_synth &&
	    (sid == 0 || dv_l1_pending_setting_id.session == sid)) {
		dv_l1_pending_setting_aborted = true;
		memset(&dv_l1_pending_setting_id, 0, sizeof(dv_l1_pending_setting_id));
	}
	if (cleared_active) {
		backup_comp_size = 0;
		backup_md_size = 0;
		last_total_md_size = 0;
		last_total_comp_size = 0;
	}
	if (sid == 0 || dv_pending_out_meta.session_id == sid ||
	    dv_pending_out_meta.session_id == 0)
		memset(&dv_pending_out_meta, 0, sizeof(dv_pending_out_meta));
}

static void dv_l1_invalidate_meta_for_session_locked(u32 sid)
{
	dv_l1_invalidate_pending_meta_for_session_locked(sid);
	if (sid == 0 || dv_applied_out_meta.session_id == sid ||
	    dv_applied_out_meta.session_id == 0)
		memset(&dv_applied_out_meta, 0, sizeof(dv_applied_out_meta));
}

static void dv_l1_on_mode_change(u32 prev_mode, u32 new_mode)
{
	unsigned long flags;

	(void)prev_mode;
	spin_lock_irqsave(&dv_l1_cache_lock, flags);
	if (new_mode == 0) {
		dv_l1_clear_last_synth_locked();
		dv_l1_invalidate_meta_for_session_locked(0);
	}
	WRITE_ONCE(dv_l1_mode_reparse_pending, true);
	spin_unlock_irqrestore(&dv_l1_cache_lock, flags);
	dolby_vision_set_toggle_flag(1);
}

static bool dv_l1_same_synth(const struct dv_l1_meta_slot *a,
			    const struct dv_l1_meta_slot *b)
{
	return a->is_synth && b->is_synth &&
	       a->session == b->session && a->frame_id == b->frame_id &&
	       a->seq == b->seq && a->new_blob == b->new_blob;
}

static bool dv_l1_synth_slot_valid_locked(const struct vframe_s *vf,
					 const struct dv_l1_meta_slot *expected)
{
	int cur = current_id & 1;
	const struct dv_l1_meta_slot *slot = &dv_l1_meta_slots[cur];

	return dv_l1_last_frame_synth &&
	       dv_l1_same_synth(slot, expected) &&
	       slot->session == dv_l1_last_synth_session &&
	       slot->frame_id == dv_l1_last_synth_frame_id &&
	       slot->seq == dv_l1_last_synth_seq &&
	       dv_l1_session_active_locked(slot->session) &&
	       slot->frame_id != 0 &&
	       slot->seq == (u32)atomic_read(&dv_l1_reset_seq) &&
	       md_buf_size[cur] >= ETSI_META_OFFSET &&
	       (!vf || (vf->hdr10_l1_session == slot->session &&
			vf->hdr10_l1_frame_id == slot->frame_id));
}

static bool dv_l1_active_synth_valid_locked(const struct vframe_s *vf)
{
	const struct dv_l1_meta_slot *slot = &dv_l1_meta_slots[current_id & 1];

	if (!dv_l1_pending_setting_id.is_synth &&
	    !dv_l1_last_frame_synth && !slot->is_synth)
		return true;
	return dv_l1_synth_slot_valid_locked(vf, slot);
}

static bool dv_l1_synth_source_locked(void)
{
	return dv_l1_last_frame_synth || dv_l1_meta_slots[current_id & 1].is_synth ||
	       dv_l1_pending_setting_id.is_synth ||
	       READ_ONCE(dv_l1_applied_setting_from_synth);
}

static bool dv_l1_snapshot_synth_locked(const struct vframe_s *vf,
					const struct dv_l1_meta_slot *expected,
					int comp_size, u32 md_size,
					struct dv_l1_meta_slot *snapshot)
{
	int cur = current_id & 1;

	if (!dv_l1_synth_slot_valid_locked(vf, expected) ||
	    !synth_snap_md_buf || !synth_snap_comp_buf ||
	    !md_buf[cur] || !comp_buf[cur] ||
	    comp_size < 0 || comp_size > COMP_BUF_SIZE ||
	    (u32)comp_size != last_total_comp_size ||
	    md_size < ETSI_META_OFFSET || md_size > MD_BUF_SIZE ||
	    md_size > md_buf_size[cur])
		return false;

	if (comp_size)
		memcpy(synth_snap_comp_buf, comp_buf[cur], comp_size);
	memcpy(synth_snap_md_buf, md_buf[cur], md_size);
	*snapshot = dv_l1_meta_slots[cur];
	return true;
}

static bool dv_l1_publish_pending_locked(const struct vframe_s *vf,
					 bool used_synth_md,
					 const struct dv_l1_meta_slot *expected,
					 const struct dv_l1_meta_slot *snapshot)
{
	if (used_synth_md &&
	    (!dv_l1_same_synth(snapshot, expected) ||
	     !dv_l1_synth_slot_valid_locked(vf, expected))) {
		dv_l1_pending_setting_aborted = true;
		memset(&dv_l1_pending_setting_id, 0, sizeof(dv_l1_pending_setting_id));
		return false;
	}

	dv_l1_pending_setting_aborted = false;
	if (used_synth_md)
		dv_l1_pending_setting_id = *snapshot;
	else
		memset(&dv_l1_pending_setting_id, 0, sizeof(dv_l1_pending_setting_id));
	return true;
}

static bool dv_l1_active_synth_valid(const struct vframe_s *vf)
{
	unsigned long l1_flags;
	bool ok;

	spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
	ok = dv_l1_active_synth_valid_locked(vf);
	spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
	return ok;
}

static int dv_stb_submit_control_path(const struct dv_cp_frame *profile,
				     char *comp, int comp_size, char *md, int md_size,
				     enum priority_mode_enum pri_mode, int src_bdp,
				     enum cp_signal_range_enum signal_range,
				     u32 graphic_min, u32 graphic_max, u32 target_max,
				     bool no_el, struct hdr10_parameter *hdr10,
				     bool *submitted)
{
	enum signal_format_enum src = profile->algo_src_format;
	enum signal_format_enum dst = profile->algo_dst_format;
	const struct dolby_vision_func_s *funcs = profile->new_blob ?
		READ_ONCE(p_funcs_new) : READ_ONCE(p_funcs_old);

	*submitted = false;
	if (!module_installed || !funcs || !funcs->control_path ||
	    funcs != p_funcs_stb ||
	    !dv_hdr_vp_params_match(&profile->hdr_route) ||
	    (profile->new_blob &&
	     !dv_can_use_new_blob(get_current_vinfo(), READ_ONCE(xbmc_dv_vp))) ||
	    (src != FORMAT_DOVI && src != FORMAT_HDR10 && src != FORMAT_SDR &&
	     !(profile->new_blob && src == FORMAT_HLG)) ||
	    (dst != FORMAT_DOVI && dst != FORMAT_HDR10 && dst != FORMAT_SDR))
		return -EOPNOTSUPP;

	*submitted = true;
	return funcs->control_path(src, dst, comp, comp_size, md, md_size,
				   pri_mode, src_bdp, 0, signal_range,
				   graphic_min, graphic_max * 10000,
				   dolby_vision_target_min, target_max * 10000,
				   no_el, hdr10, &new_dovi_setting);
}

static void dv_stb_clear_pending_locked(void)
{
	WRITE_ONCE(new_cp_frame.output_generation, 0);
	new_dovi_setting.video_width = 0;
	new_dovi_setting.video_height = 0;
	new_dovi_setting.mode_changed = 0;
	spin_lock(&dv_l1_cache_lock);
	dv_l1_pending_setting_aborted = true;
	memset(&dv_l1_pending_setting_id, 0, sizeof(dv_l1_pending_setting_id));
	memset(&dv_pending_out_meta, 0, sizeof(dv_pending_out_meta));
	spin_unlock(&dv_l1_cache_lock);
	dolby_vision_wait_on = false;
	dolby_vision_wait_init = false;
	dolby_vision_wait_count = 0;
}

/* toggle mode: 0: not toggle; 1: toggle frame; 2: use keep frame */
int dolby_vision_parse_metadata(struct vframe_s *vf,
				u8 toggle_mode,
				bool bypass_release,
				bool drop_flag)
{
	const struct vinfo_s *vinfo = get_current_vinfo();
	struct vframe_s *el_vf = NULL;
	struct provider_aux_req_s req;
	struct provider_aux_req_s el_req;
	int flag = -1;
	enum signal_format_enum src_format = FORMAT_SDR;
	enum signal_format_enum algo_src_format;
	enum signal_format_enum check_format;
	enum signal_format_enum dst_format;
	enum signal_format_enum algo_dst_format;
	enum signal_format_enum cur_src_format;
	enum signal_format_enum cur_dst_format;
	bool custom_sdr_dovi5 = false;
	bool custom_hdr_dovi5 = false;
	bool hdr10_synth_want = false;
	bool hdr10_synth_dv = false;
	bool hdr10_keep_synth = false;
	bool hdr10_l1_dst;
	bool used_synth_md = false;
	bool retry_used = false;
	bool submitted = false;
	bool is_true_hdr10_src = false;
	struct dv_l1_meta_slot synth_expected = {};
	struct dv_l1_meta_slot synth_snap_slot = {};
	char *use_comp_buf = NULL;
	char *use_md_buf = NULL;
	u32 l1_lookup_seq = 0;
	u32 l1_mode = dv_hdr_l1_frame_mode(vf);
	struct dv_hdr10_l1_frame_stats l1_stats;
	struct dv_cp_frame profile = {};
	const struct dv_cp_frame *previous_profile;
	struct {
		enum signal_format_enum algo_src_format, algo_dst_format;
		bool sdr, hdr, bl_reshape, new_blob;
		u8 family;
	} previous_route;
	const struct dolby_vision_func_s *active;
	struct dv_hdr_route *route = &profile.hdr_route;
	struct dv_out_meta_state dyn_meta = {};
	bool managed = false;
	bool managed_hdr10_base = false;
	bool dynamic_input = false;
	bool use_dynamic_aux = false;
	bool can_new_hz;
	bool route_new;
	bool pq_use_new;
	bool hdr_src_for_dovi5;
	bool hlg_input;
	bool full_range;
	enum cp_signal_range_enum signal_range;
	unsigned int vp_mode, yuv_range;
	unsigned long output_flags;
	bool reset_context;
	bool route_changed;
	int total_md_size = 0;
	int total_comp_size = 0;
	bool vp_no_ext_md = false;
	u32 md_size_use = 0;
	bool el_flag = 0;
	bool el_halfsize_flag = 1;
	u32 w = 0xffff;
	u32 h = 0xffff;
	int meta_flag_bl = 1;
	int meta_flag_el = 1;
	int src_bdp = 12;
	bool video_frame = false;
	struct vframe_master_display_colour_s *p_mdc;
	unsigned int current_mode = dolby_vision_mode;
	u32 target_lumin_max = 0;
	enum input_mode_enum input_mode = IN_MODE_OTT;
	enum priority_mode_enum pri_mode = V_PRIORITY;
	u32 graphic_min = 50; /* 0.0001 */
	u32 graphic_max = 100; /* 1 */
	int ret_flags = 0;
	static int bypass_frame = -1;
	static int last_current_format = FORMAT_INVALID;
	int ret = -1;
	bool mel_flag = false;
	unsigned long time_use = 0;
	struct timeval start;
	struct timeval end;
	u32 ycc_parse_epoch = 0;
	unsigned long vsvdb_flags;

	memset(&req, 0, (sizeof(struct provider_aux_req_s)));
	memset(&el_req, 0, (sizeof(struct provider_aux_req_s)));

	if (!drop_flag) {
		if (dv_hdr_frame_stale(vf))
			return -1;
		amdv_hdr_latch_frame(vf);
		managed = dv_hdr_resolve(vf, route);
		if (managed && !dv_hdr_wire_ready(route, DV_HDR_WIRE_CHECK))
			return -1;
	}
	if (!managed && (!dolby_vision_enable || !module_installed))
		return -1;
	spin_lock_irqsave(&dv_output_lock, output_flags);
	route->output_generation = managed ? dv_output_generation : 0;
	reset_context = dv_context_reset_pending;
	dv_context_reset_pending = false;
	spin_unlock_irqrestore(&dv_output_lock, output_flags);
	if (reset_context && p_funcs_stb)
		destroy_context();

	if (dv_provider_changed) {
		dv_std_ycc_invalidate_source();
		spin_lock_irqsave(&vsvdb_lock, vsvdb_flags);
		reset_vsvdb_counters();
		spin_unlock_irqrestore(&vsvdb_lock, vsvdb_flags);
		dv_provider_changed = false;
		if (metadata_parser) {
			if (p_funcs_stb)
				p_funcs_stb->metadata_parser_release();
			metadata_parser = NULL;
			pr_dolby_dbg("provider change, release parser\n");
		}
		backup_comp_size = 0;
		backup_md_size = 0;
		md_buf_size[0] = 0;
		md_buf_size[1] = 0;
		last_total_md_size = 0;
		last_total_comp_size = 0;
		dolby_vision_clear_buf();
	}

	if (managed) {
		if (dv_hdr_control_failed(route, false))
			return -1;
		if (route->family != AMDV_DYN_FMT_DOVI ||
		    route->mode == AMDV_TARGET_ORIGINAL)
			amdv_hdr_hold_el(vf);
		if (route->mode == AMDV_TARGET_ORIGINAL) {
			enum signal_format_enum source;

			source = route->family == AMDV_DYN_FMT_VIVID ? FORMAT_CUVA :
				route->family == AMDV_DYN_FMT_HDR10PLUS ? FORMAT_HDR10PLUS :
				route->transfer == 18 ? FORMAT_HLG :
				route->transfer == 16 ? FORMAT_HDR10 : FORMAT_SDR;
			update_src_format(source, vf);
			spin_lock_irqsave(&dv_output_lock, output_flags);
			if (!dv_hdr_route_current(route)) {
				spin_unlock_irqrestore(&dv_output_lock, output_flags);
				return -1;
			}
			dolby_vision_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
			dolby_vision_target_mode = dolby_vision_mode;
			dv_stb_clear_pending_locked();
			dv_hdr_prepare_route(route);
			spin_unlock_irqrestore(&dv_output_lock, output_flags);
			return 1;
		}
		dynamic_input = route->family == AMDV_DYN_FMT_HDR10PLUS ||
				route->family == AMDV_DYN_FMT_VIVID;
		managed_hdr10_base = route->family == AMDV_DYN_FMT_NONE && route->transfer == 16;
		if (!dolby_vision_enable)
			WRITE_ONCE(dolby_vision_enable, true);
		if (route->family == AMDV_DYN_FMT_DOVI && toggle_mode == 2 &&
		    dv_cur_frame_dyn_snap.dovi_aux_size) {
			toggle_mode = 0;
			use_dynamic_aux = true;
		}
	}

	if (vf) {
		video_frame = true;
		w = (vf->type & VIDTYPE_COMPRESS) ? vf->compWidth : vf->width;
		h = (vf->type & VIDTYPE_COMPRESS) ? vf->compHeight : vf->height;
	}

	if (managed && route->family != AMDV_DYN_FMT_DOVI) {
		src_format = route->transfer == 18 ? FORMAT_HLG :
			route->transfer == 16 ? FORMAT_HDR10 : FORMAT_SDR;
		if (src_format == FORMAT_HDR10)
			prepare_hdr10_param(&vf->prop.master_display_colour, &hdr10_param);
		src_bdp = 10;
	} else if (vf && (vf->source_type == VFRAME_SOURCE_TYPE_OTHERS)) {
		enum vframe_signal_fmt_e fmt;
		bool provider_el;

		input_mode = IN_MODE_OTT;
		req.vf = vf;
		req.bot_flag = 0;
		req.aux_buf = NULL;
		req.aux_size = 0;
		req.dv_enhance_exist = 0;

		/* check source format */
		fmt = get_vframe_src_fmt(vf);
		if ((fmt == VFRAME_SIGNAL_FMT_DOVI ||
		    fmt == VFRAME_SIGNAL_FMT_INVALID) &&
		    !vf->discard_dv_data) {
			vf_notify_provider_by_name
				(dv_provider,
				 VFRAME_EVENT_RECEIVER_GET_AUX_DATA,
				  (void *)&req);
		}
		provider_el = req.dv_enhance_exist;

		if ((use_dynamic_aux ||
		     (managed && route->family == AMDV_DYN_FMT_DOVI &&
		      (!req.aux_buf || !req.aux_size))) &&
		    dv_hdr_same_frame(&dv_cur_frame_dyn_snap, vf) &&
		    dv_cur_frame_dyn_snap.dovi_aux_size) {
			req.aux_buf = dv_cur_frame_dyn_snap.dovi_aux;
			req.aux_size = dv_cur_frame_dyn_snap.dovi_aux_size;
			req.dv_enhance_exist |= vf->src_fmt.dual_layer;
		}

		/* use callback aux date first, if invalid, use sei_ptr */
		if ((!req.aux_buf || !req.aux_size) &&
		    (fmt == VFRAME_SIGNAL_FMT_DOVI))
		{
			u32 sei_size = 0;
			char *sei;

			if (debug_dolby & 1)
				pr_dolby_dbg("no aux %p %x, el %d from %s, use sei_ptr\n",
					     req.aux_buf,
					     req.aux_size,
					     req.dv_enhance_exist,
					     dv_provider);

			sei = (char *)get_sei_from_src_fmt(vf, &sei_size);

			if (sei && sei_size) {
				req.aux_buf = sei;
				req.aux_size = sei_size;
				req.dv_enhance_exist = vf->src_fmt.dual_layer;
			}
		}

		if (debug_dolby & 1)
			pr_dolby_dbg("%s get vf %p(%d), fmt %d, aux %p %x, el %d\n",
				     dv_provider, vf, vf->discard_dv_data, fmt,
				     req.aux_buf,
				     req.aux_size,
				     req.dv_enhance_exist);

		/* parse meta in base layer */
		if (toggle_mode != 2) {
			ret = get_md_from_src_fmt(vf);
			if (ret == 1) { /*parse succeeded*/
				meta_flag_bl = 0;
				src_format = FORMAT_DOVI;
				memcpy(md_buf[current_id], vf->src_fmt.md_buf, vf->src_fmt.md_size);
				memcpy(comp_buf[current_id], vf->src_fmt.comp_buf, vf->src_fmt.comp_size);
				total_md_size =  vf->src_fmt.md_size;
				total_comp_size =  vf->src_fmt.comp_size;
				{
					unsigned long l1_flags;

					spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
					md_buf_size[current_id] = total_md_size;
					memset(&dv_l1_meta_slots[current_id & 1], 0,
					       sizeof(dv_l1_meta_slots[current_id & 1]));
					spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
				}
				ret_flags = vf->src_fmt.parse_ret_flags;
				if ((debug_dolby & 4) && dump_enable) {
					dump_buffer("DOLBY: ETSI display management metadata", md_buf[current_id], total_md_size);
					dump_buffer("DOLBY: ETSI composing metadata", comp_buf[current_id], total_comp_size);
				}
			} else {  /*no parse or parse failed*/
				meta_flag_bl =
				parse_sei_and_meta(
					 vf, &req,
					 &total_comp_size,
					 &total_md_size,
					 &src_format,
					 &ret_flags, drop_flag);

				// CE: received not finished metadata from decoder, ignore source format change
				if ((last_current_format == FORMAT_DOVI) && (src_format != FORMAT_DOVI)) src_format = FORMAT_DOVI;
			}

			if (force_mel) ret_flags = 1;

			if (ret_flags && req.dv_enhance_exist) {

				if (dv_provider_is_dvbldec)
					vf_notify_provider_by_name(
						dv_provider,
					 	VFRAME_EVENT_RECEIVER_DOLBY_BYPASS_EL,
						(void *)&req);

				if (debug_dolby & 0x100) pr_dolby_dbg("bypass mel\n");
			}

			if (ret_flags == 1) mel_flag = true;

			// Logic for Profile 4 - which at the moment is not set (dolby_vision_profile) - this is only usage of the module param.
			if (!is_dv_standard_es(req.dv_enhance_exist, ret_flags, w)) {
				src_format = FORMAT_SDR;
				total_comp_size = 0;
				total_md_size = 0;
				src_bdp = 10;
				bypass_release = true;
			}

			if ((is_meson_tm2_stbmode() || is_meson_sc2()) &&
			    (req.dv_enhance_exist && !mel_flag &&
			    ((dolby_vision_flags & FLAG_CERTIFICAION) == 0)) &&
			    !enable_fel) {
				src_format = FORMAT_SDR;
				total_comp_size = 0;
				total_md_size = 0;
				src_bdp = 10;
				bypass_release = true;
			}

		} else if (is_dolby_vision_stb_mode()) {
			unsigned long l1_flags;
			bool synth_source;
			bool last_synth_ok;

			spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
			src_format = dovi_setting.src_format;
			synth_source = dv_l1_synth_source_locked();
			synth_expected = dv_l1_meta_slots[current_id & 1];
			last_synth_ok = dv_l1_synth_slot_valid_locked(vf, &synth_expected);
			if (last_synth_ok && src_format == FORMAT_DOVI) {
				hdr10_keep_synth = true;
				total_md_size = md_buf_size[current_id & 1];
				total_comp_size = last_total_comp_size;
			}
			if (synth_source && !last_synth_ok) {
				dv_l1_clear_last_synth_locked();
				dv_l1_invalidate_meta_for_session_locked(0);
			}
			spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
			if (synth_source && !last_synth_ok && src_format == FORMAT_DOVI) {
				/* Mismatched/stale synthesized RPU must never fall back to generic keep-frame reuse */
				src_format = FORMAT_SDR;
				total_md_size = 0;
				total_comp_size = 0;
			}
		}

		if (!managed && src_format == FORMAT_DOVI && !hdr10_keep_synth &&
		    (vf_is_hlg(vf) || is_cuva_frame(vf)) && !is_dovi_frame(vf))
			src_format = FORMAT_SDR;
		if (src_format != FORMAT_DOVI)
			src_format = dv_legacy_base_format(vf);
		if (src_format == FORMAT_HDR10) {
			/* prepare parameter from SEI for hdr10 */
			p_mdc =	&vf->prop.master_display_colour;
			prepare_hdr10_param(p_mdc, &hdr10_param);
			/* for 962x with v1.4 or stb with v2.3 may use 12 bit */
			src_bdp = 10;
			req.dv_enhance_exist = 0;
		}

		/* TODO: need 962e ? */
		if (src_format == FORMAT_SDR &&
		    is_dolby_vision_stb_mode() &&
		    !req.dv_enhance_exist)
			src_bdp = 10;

		if (((debug_dolby & 1) || frame_count == 0) && toggle_mode == 1)
			pr_debug("DV:[%d,%lld,%d,%s,%d,%d]\n",
				frame_count, vf->pts_us64, src_bdp,
				(src_format == FORMAT_HDR10) ? "HDR10" :
				(src_format == FORMAT_DOVI ? "DOVI" :
				(src_format == FORMAT_HLG ? "HLG" :
				(src_format == FORMAT_HDR10PLUS ? "HDR10+" :
				(src_format == FORMAT_CUVA ? "CUVA" :
				(req.dv_enhance_exist ? "DOVI (el meta)" : "SDR"))))),
				 req.aux_size, req.dv_enhance_exist);

		if (src_format != FORMAT_DOVI && !req.dv_enhance_exist)
			memset(&req, 0, sizeof(req));

		/* check dvel decoder is active, if active, should */
		/* get/put el data, otherwise, dvbl is stuck */
		if ((req.dv_enhance_exist || (managed && provider_el)) &&
		    (toggle_mode == 1 || managed) &&
		    dvel_provider_is_dveldec)
		{
			el_vf = managed ? dv_hdr_pair_el(vf) : dv_hdr_take_el(vf);
			if (el_vf)
			{
				if (debug_dolby & 0x100)
					pr_dolby_dbg("+++ get bl(%p-%lld) with el(%p-%lld) +++\n",
						vf, vf->pts_us64, el_vf, el_vf->pts_us64);

				if (meta_flag_bl) {
					int el_md_size = 0;
					int el_comp_size = 0;

					el_req.vf = el_vf;
					el_req.bot_flag = 0;
					el_req.aux_buf = NULL;
					el_req.aux_size = 0;

					if (dv_provider_is_dvbldec)
						vf_notify_provider_by_name(
						   "dveldec",
						   VFRAME_EVENT_RECEIVER_GET_AUX_DATA,
						   (void *)&el_req);

					if (el_req.aux_buf && el_req.aux_size)
					{
						meta_flag_el = parse_sei_and_meta(
										el_vf, &el_req,
							 			&el_comp_size,
							 			&el_md_size,
							 			&src_format,
							 			&ret_flags, drop_flag);
					}

					if (!meta_flag_el) {
						total_comp_size = el_comp_size;
						total_md_size = el_md_size;
						src_bdp = 12;
					}

					/* force set format as DOVI when meta data error */
					if (meta_flag_el &&
					    el_req.aux_buf &&
					    el_req.aux_size)
						src_format = FORMAT_DOVI;
					
					if (debug_dolby & 0x100)
						pr_dolby_dbg("el mode:src_fmt:%d,meta_flag_el:%d\n",
						             src_format, meta_flag_el);

					if (meta_flag_el && frame_count == 0)
						pr_info("el mode:parser err,aux %p,size:%d\n",
						        el_req.aux_buf, el_req.aux_size);

				}
				if (!managed)
					dolby_vision_vf_add(vf, el_vf);
				el_flag = 1;
				{
					u32 bl_w = (vf->type & VIDTYPE_COMPRESS) ? vf->compWidth : vf->width;
					u32 el_w = (el_vf->type & VIDTYPE_COMPRESS) ? el_vf->compWidth : el_vf->width;

					if (bl_w == el_w)
						el_halfsize_flag = 0;
				}
			} else {
				if ((debug_dolby & 0x100) && !el_vf)
					pr_dolby_error("bl(%p-%lld) not found el\n", vf, vf->pts_us64);
				else if (debug_dolby & 0x100)
					pr_dolby_error("bl(%p-%lld) not found el(%p-%lld)\n",
					               vf, vf->pts_us64, el_vf, el_vf->pts_us64);
			}

		} else if (toggle_mode == 1 && (!managed || dolby_vision_vf_check(vf))) {

			if (debug_dolby & 0x100)
				pr_dolby_dbg("+++ get bl(%p-%lld) +++ at %u\n", vf, vf->pts_us64, __LINE__);

			dolby_vision_vf_add(vf, NULL);
		}

		if (managed && provider_el && !el_vf && !mel_flag && !bypass_release &&
		    (enable_fel || (dolby_vision_flags & FLAG_CERTIFICAION)))
			return -1;

		if (req.dv_enhance_exist && !managed)
			el_flag = 1;

		if (toggle_mode != 2)
		{
			if (!drop_flag) {
				last_total_md_size = total_md_size;
				last_total_comp_size = total_comp_size;
			}

		} else if (meta_flag_bl && meta_flag_el) {

			if (!hdr10_keep_synth) {
				total_md_size = last_total_md_size;
				total_comp_size = last_total_comp_size;
			}

			if (is_dolby_vision_stb_mode()) el_flag = dovi_setting.el_flag;

			mel_flag = mel_mode;

			if (debug_dolby & 2)
				pr_dolby_dbg("update el_flag %d, melFlag %d\n", el_flag, mel_flag);

			meta_flag_bl = 0;
		}

		if (el_flag && !mel_flag && !enable_fel &&
		    ((dolby_vision_flags & FLAG_CERTIFICAION) == 0))
		{
			el_flag = 0;
			dolby_vision_el_disable = true;
		}

		if (src_format != FORMAT_DOVI) {
			el_flag = 0;
			mel_flag = 0;
		}
	} else if (vf) {
		src_format = dv_legacy_base_format(vf);
		if (src_format == FORMAT_HDR10) {
			prepare_hdr10_param(&vf->prop.master_display_colour, &hdr10_param);
			src_bdp = 10;
		}
	}

	if ((src_format == FORMAT_DOVI ||
	     (managed && route->family == AMDV_DYN_FMT_DOVI && !bypass_release)) &&
	    meta_flag_bl && meta_flag_el) {
		/* dovi frame no meta or meta error */
		/* use old setting for this frame   */
		if (debug_dolby & 0x100) pr_dolby_dbg("no meta or meta err!\n");
		return -1;
	}

	/* if not DOVI, release metadata_parser (keep warm during dynamic HDR10->P8.1) */
	if (vf && (src_format != FORMAT_DOVI) && metadata_parser && !bypass_release &&
	    !dynamic_input &&
	    !(l1_mode >= 1 && src_format == FORMAT_HDR10))
	{
		if (p_funcs_stb)
			p_funcs_stb->metadata_parser_release();

		metadata_parser = NULL;
		if (debug_dolby & 2) pr_dolby_dbg("parser release\n");
	}

	if (drop_flag) {
		if (debug_dolby & 2) pr_dolby_dbg("drop frame_count %d\n", frame_count);
		return 1;
	}
	if (route->wire_token && !dv_hdr_link_ready(vinfo))
		return -1;

	check_format = hdr10_keep_synth ? FORMAT_HDR10 : src_format;
	if (dynamic_input)
		check_format = route->family == AMDV_DYN_FMT_HDR10PLUS ?
			FORMAT_HDR10PLUS : FORMAT_CUVA;
	is_true_hdr10_src = (check_format == FORMAT_HDR10) &&
		(managed_hdr10_base || !vf ||
		 (!vf_is_hdr10_plus(vf) && !is_cuva_frame(vf) && !vf_is_hlg(vf)));
	if (vf) {
		update_src_format(check_format, vf);
		last_current_format = check_format;
	}

	spin_lock_irqsave(&dv_output_lock, output_flags);
	if (!dolby_vision_enable) {
		spin_unlock_irqrestore(&dv_output_lock, output_flags);
		return -1;
	}
	current_mode = dolby_vision_mode;

	if (managed) {
		current_mode = dv_hdr_engine_mode(route);
		if (current_mode != dolby_vision_mode ||
		    route->vp_auto != new_cp_frame.hdr_route.vp_auto ||
		    route->generation != new_cp_frame.hdr_route.generation) {
			if (!++dv_output_generation)
				dv_output_generation = 1;
			new_dovi_setting.mode_changed = 1;
		}
		dolby_vision_target_mode = current_mode;
		dolby_vision_mode = current_mode;
	} else if (dolby_vision_policy_process(&current_mode, check_format, vf))
	{
		if (!dolby_vision_wait_init) dolby_vision_set_toggle_flag(1);

		if (debug_dolby & 2) pr_info("[%s]output change from %d to %d\n", __func__, dolby_vision_mode, current_mode);

		dolby_vision_target_mode = current_mode;
		dolby_vision_mode = current_mode;

		if (is_dolby_vision_stb_mode()) new_dovi_setting.mode_changed = 1;

		if (debug_dolby & 2) pr_dolby_dbg("[%s]output change from %d to %d(%d, %p, %d)\n",
					__func__, dolby_vision_mode, current_mode,
					toggle_mode, vf, src_format);
	} else {
		dolby_vision_target_mode = dolby_vision_mode;
	}

	if (get_hdr_module_status(VD1_PATH) != HDR_MODULE_ON && check_format == FORMAT_SDR)
	{
		/* insert 2 SDR frames before send DOVI */
		if ((dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL ||
		     dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_IPT) &&
		    (last_current_format == FORMAT_HLG ||
		     last_current_format == FORMAT_HDR10PLUS))
		{
			bypass_frame = 0;
			if (debug_dolby & 2) pr_dolby_dbg("[%s] source transition from %d to %d\n",
						__func__, last_current_format, check_format);
		}
		last_current_format = check_format;
	}

	if (!managed && bypass_frame >= 0 && bypass_frame < MIN_TRANSITION_DELAY)
	{
		dolby_vision_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
		bypass_frame++;
	} else {
		bypass_frame = -1;
	}

	if (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS &&
	    dolby_vision_wait_count == 0)
	{
		new_dovi_setting.video_width = 0;
		new_dovi_setting.video_height = 0;
		new_dovi_setting.mode_changed = 0;
		dolby_vision_wait_on = false;
		spin_unlock_irqrestore(&dv_output_lock, output_flags);
		if (get_hdr_module_status(VD1_PATH) == HDR_MODULE_BYPASS) return 1;
		return -1;
	}
	/* Tie the algorithm result to the exact output request it computes. */
	profile.output_generation = dv_output_generation;
	if (managed)
		route->output_generation = profile.output_generation;
	profile.output_mode = dolby_vision_mode;
	spin_unlock_irqrestore(&dv_output_lock, output_flags);

	/* update input mode for HDMI in STB core */
	if (is_meson_tm2_stbmode()) dolby_vision_run_mode_delay = 0;

	if (dv_is_ipt_mode(profile.output_mode))
		dst_format = FORMAT_DOVI;
	else if (profile.output_mode == DOLBY_VISION_OUTPUT_MODE_HDR10)
		dst_format = FORMAT_HDR10;
	else
		dst_format = FORMAT_SDR;

	dv_cp_snapshot_req(&profile.req, &profile.gen);
	algo_src_format = src_format;
	if (src_format == FORMAT_HDR10PLUS)
		algo_src_format = FORMAT_HDR10;
	else if (src_format == FORMAT_CUVA)
		algo_src_format = vf_is_hlg(vf) ? FORMAT_HLG : FORMAT_HDR10;

	hlg_input = algo_src_format == FORMAT_HLG ||
		(dynamic_input && route->transfer == 18) ||
		(check_format == FORMAT_CUVA && vf && vf_is_hlg(vf));
	hdr_src_for_dovi5 = algo_src_format == FORMAT_DOVI ||
		algo_src_format == FORMAT_DOVI_LL ||
		algo_src_format == FORMAT_HDR10 || hlg_input;
	vp_mode = READ_ONCE(xbmc_dv_vp);
	can_new_hz = dv_can_use_new_blob(get_current_vinfo(), vp_mode);
	custom_sdr_dovi5 = can_new_hz && hdr_src_for_dovi5 &&
		dst_format == FORMAT_SDR &&
		profile.req.enable && profile.req.mode == DV_CP_MODE_SDR;
	custom_hdr_dovi5 = can_new_hz && hdr_src_for_dovi5 &&
		dst_format == FORMAT_HDR10 &&
		profile.req.enable && profile.req.mode == DV_CP_MODE_HDR &&
		profile.req.hdr_dovi5;
	hdr10_l1_dst = dst_format == FORMAT_DOVI || dst_format == FORMAT_SDR ||
		custom_hdr_dovi5;

	/*
	 * PQ to native SDR uses the legacy blob, including frames from an
	 * active L1 session. HLG needs the new blob at every destination.
	 */
	pq_use_new = dst_format != FORMAT_SDR || custom_sdr_dovi5;
	route_new = can_new_hz &&
		(hlg_input ||
		 (pq_use_new &&
		  (dynamic_input || check_format == FORMAT_HDR10PLUS ||
		   check_format == FORMAT_CUVA ||
		   (check_format == FORMAT_HDR10 && vf && vf_is_hdr10_plus(vf)) ||
		   (check_format == FORMAT_HDR10 && hdr10_l1_dst &&
		    dv_hdr10_l1_route_active(vf, toggle_mode == 2 && cur_cp_frame.new_blob)))) ||
		 (dst_format == FORMAT_DOVI &&
		  (algo_src_format == FORMAT_DOVI || algo_src_format == FORMAT_DOVI_LL)) ||
		 custom_sdr_dovi5 || custom_hdr_dovi5);
	active = route_new || (!p_funcs_old && can_new_hz) ? p_funcs_new : p_funcs_old;
	if (!active || !active->control_path || (hlg_input && !can_new_hz))
		goto unsupported_submission;

	if (active != p_funcs_stb) {
		if (metadata_parser && p_funcs_stb &&
		    p_funcs_stb->metadata_parser_release)
			p_funcs_stb->metadata_parser_release();
		p_funcs_stb = active;
		metadata_parser = NULL;
		metadata_parser_reset_flag = true;
	}
	profile.new_blob = active == p_funcs_new;
	amdv_multi_dv_mode = profile.new_blob;
	yuv_range = READ_ONCE(force_yuv_range);
	full_range = yuv_range == 0x11 ||
		(yuv_range != 0x10 && vf && (vf->signal_type & BIT(25)));
	signal_range = full_range && (profile.new_blob || yuv_range == 0x11) ?
		SIGNAL_RANGE_FULL : SIGNAL_RANGE_SMPTE;

	spin_lock_irqsave(&dv_output_lock, output_flags);
	spin_lock(&dv_l1_cache_lock);
	if (new_dovi_setting.video_width && new_dovi_setting.video_height &&
	    new_cp_frame.output_generation == profile.output_generation &&
	    new_cp_frame.output_mode == profile.output_mode &&
	    dv_l1_new_setting_valid_locked()) {
		cur_src_format = new_dovi_setting.src_format;
		cur_dst_format = new_dovi_setting.dst_format;
		previous_profile = &new_cp_frame;
	} else {
		cur_src_format = dovi_setting.src_format;
		cur_dst_format = dovi_setting.dst_format;
		previous_profile = &cur_cp_frame;
	}
	previous_route.algo_src_format = previous_profile->algo_src_format;
	previous_route.algo_dst_format = previous_profile->algo_dst_format;
	previous_route.sdr = previous_profile->sdr;
	previous_route.hdr = previous_profile->hdr;
	previous_route.bl_reshape = previous_profile->bl_reshape;
	previous_route.new_blob = previous_profile->new_blob;
	previous_route.family = previous_profile->hdr_route.family;
	/* control_path uses the pending register buffer as scratch. */
	WRITE_ONCE(new_cp_frame.output_generation, 0);
	spin_unlock(&dv_l1_cache_lock);
	spin_unlock_irqrestore(&dv_output_lock, output_flags);

	if (hdr10_keep_synth) {
		unsigned long l1_flags;
		bool keep_state_ok;

		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		keep_state_ok = dv_l1_synth_slot_valid_locked(vf, &synth_expected);
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);

		if (!vf && yuv_range != 0x10 && yuv_range != 0x11)
			full_range = synth_expected.rpu.full_range;
		if (l1_mode >= 1 && hdr10_l1_dst && keep_state_ok &&
		    synth_expected.new_blob == profile.new_blob &&
		    synth_expected.rpu.full_range == full_range && total_md_size > 0) {
			hdr10_synth_dv = true;
			src_bdp = 12;
		} else {
			hdr10_keep_synth = false;
			spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
			if (dv_l1_synth_slot_valid_locked(vf, &synth_expected)) {
				dv_l1_clear_last_synth_locked();
				dv_l1_invalidate_meta_for_session_locked(0);
			}
			spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
			total_md_size = 0;
			total_comp_size = 0;
			src_format = FORMAT_HDR10;
			algo_src_format = FORMAT_HDR10;
			if (vf) {
				prepare_hdr10_param(&vf->prop.master_display_colour, &hdr10_param);
				src_bdp = 10;
			}
		}
	} else if (vf && !dynamic_input && l1_mode >= 1 &&
		   src_format == FORMAT_HDR10 && hdr10_l1_dst) {
		if (dv_hdr10_l1_lookup(vf, &l1_stats, &l1_lookup_seq))
			hdr10_synth_want = true;
	}

	if (hdr10_synth_want) {
		unsigned long l1_flags;
		int synth_next_id = 0;
		int synth_comp_size = 0;
		int synth_md_size = 0;
		if (dv_hdr10_l1_parse_rpu(vf, &l1_stats, &hdr10_param, full_range,
					  &synth_comp_size, &synth_md_size,
					  &synth_next_id, &synth_snap_slot.rpu,
					  synth_snap_slot.rpu_rbsp,
					  &synth_snap_slot.rpu_rbsp_len) == 0) {
			bool synth_gen_valid;

			spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
			synth_gen_valid = vf &&
				vf->hdr10_l1_frame_id != 0 &&
				dv_l1_session_active_locked(vf->hdr10_l1_session) &&
				l1_lookup_seq == (u32)atomic_read(&dv_l1_reset_seq);
			if (synth_gen_valid) {
				int slot = synth_next_id & 1;

				dv_l1_last_frame_synth = true;
				dv_l1_last_synth_session = vf->hdr10_l1_session;
				dv_l1_last_synth_frame_id = vf->hdr10_l1_frame_id;
				dv_l1_last_synth_seq = l1_lookup_seq;
				dv_l1_meta_slots[slot].is_synth = true;
				dv_l1_meta_slots[slot].new_blob = profile.new_blob;
				dv_l1_meta_slots[slot].session = vf->hdr10_l1_session;
				dv_l1_meta_slots[slot].frame_id = vf->hdr10_l1_frame_id;
				dv_l1_meta_slots[slot].seq = l1_lookup_seq;
				dv_l1_meta_slots[slot].rpu = synth_snap_slot.rpu;
				dv_l1_meta_slots[slot].rpu_rbsp_len = synth_snap_slot.rpu_rbsp_len;
				memcpy(dv_l1_meta_slots[slot].rpu_rbsp,
				       synth_snap_slot.rpu_rbsp, synth_snap_slot.rpu_rbsp_len);
				synth_expected = dv_l1_meta_slots[slot];
				current_id = slot;
				backup_comp_size = synth_comp_size;
				backup_md_size = synth_md_size;
				md_buf_size[slot] = synth_md_size;
				last_total_md_size = synth_md_size;
				last_total_comp_size = synth_comp_size;
			} else {
				dv_l1_clear_last_synth_locked();
				dv_l1_invalidate_meta_for_session_locked(
					vf ? vf->hdr10_l1_session : 0);
			}
			spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);

			if (synth_gen_valid) {
				total_comp_size = synth_comp_size;
				total_md_size = synth_md_size;
				src_format = FORMAT_DOVI;
				algo_src_format = FORMAT_DOVI;
				src_bdp = 12;
				hdr10_synth_dv = true;
			}
		} else {
			spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
			dv_l1_clear_last_synth_locked();
			dv_l1_invalidate_meta_for_session_locked(
				vf ? vf->hdr10_l1_session : 0);
			spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
		}
	} else if ((vf && toggle_mode != 2) || !dolby_vision_core1_on) {
		unsigned long l1_flags;

		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		dv_l1_clear_last_synth_locked();
		/*
		 * Dynamic input still has its base format before RPU synthesis.
		 * Keep the last committed snapshot until the next output commit.
		 */
		if (dolby_vision_core1_on && dynamic_input && dst_format == FORMAT_DOVI)
			dv_l1_invalidate_pending_meta_for_session_locked(0);
		else if (!dolby_vision_core1_on || src_format != FORMAT_DOVI)
			dv_l1_invalidate_meta_for_session_locked(0);
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
	}

	if (dynamic_input) {
		int parse_error;

		dyn_meta.source_kind = route->family == AMDV_DYN_FMT_HDR10PLUS ?
			AMDV_META_SRC_HDR10PLUS_VS10 : route->transfer == 18 ?
			AMDV_META_SRC_VIVID_HLG_VS10 : AMDV_META_SRC_VIVID_PQ_VS10;
		parse_error = dv_hdr_parse_dynamic_rpu(vf, route, &dyn_meta, full_range,
						       &total_comp_size, &total_md_size);
		if (!parse_error) {
			src_format = FORMAT_DOVI;
			algo_src_format = FORMAT_DOVI;
			src_bdp = 12;
			el_flag = false;
			el_halfsize_flag = false;
			profile.bl_reshape = route->transfer == 18;
		} else {
			total_md_size = 0;
			total_comp_size = 0;
			dyn_meta.synth_fallback = true;
			route->fallback = route->transfer == 18 && parse_error == -EOPNOTSUPP ?
				AMDV_FB_P84_UNSUPPORTED_BLOB : AMDV_FB_METADATA_PARSE_ERR;
			metadata_parser_reset_flag = true;
		}
	}

	if (l1_mode == 2 && !dyn_meta.synth_active && !hdr10_synth_dv && vf &&
	    toggle_mode != 2 && src_format == FORMAT_DOVI &&
	    total_md_size > ETSI_META_OFFSET)
		dv_hdr10_l1_record_shadow(vf, md_buf[current_id], total_md_size);

setup_control_path:
	algo_dst_format = (custom_sdr_dovi5 || custom_hdr_dovi5) ? FORMAT_DOVI : dst_format;
	profile.algo_src_format = algo_src_format;
	profile.algo_dst_format = algo_dst_format;
	if (vf && algo_src_format == FORMAT_HDR10 && src_format != FORMAT_HDR10) {
		prepare_hdr10_param(&vf->prop.master_display_colour, &hdr10_param);
		src_bdp = 10;
	}

	/* STB core check target luminance */
	graphic_min = dolby_vision_graphic_min;
	if (dolby_vision_graphic_max != 0) {
		graphic_max = dolby_vision_graphic_max;
	} else {
		int row = dv_target_lum_row(src_format);
		int col = dv_target_lum_col(dst_format);

		graphic_max = is_dv_ll() ? dv_target_graphics_LL_max[row][col] :
			dv_target_graphics_max[row][col];
		if (dv_graphic_blend_test && dst_format == FORMAT_HDR10)
			graphic_max = dv_HDR10_graphics_max;
	}

	if (dolby_vision_flags & FLAG_USE_SINK_MIN_MAX) {
		if (vinfo->vout_device->dv_info->ieeeoui == 0x00d046)
		{
			if (vinfo->vout_device->dv_info->ver == 0) {
				/* need lookup PQ table ... */
			} else if (vinfo->vout_device->dv_info->ver == 1) {
				if (vinfo->vout_device->dv_info->tmaxLUM) {
					/* Target max luminance = 100+50*CV */
					graphic_max = target_lumin_max =
					              (vinfo->vout_device->dv_info->tmaxLUM * 50 + 100);
					/* Target min luminance = (CV/127)^2 */
					graphic_min = dolby_vision_target_min =
					              vinfo->vout_device->dv_info->tminLUM *
					              vinfo->vout_device->dv_info->tminLUM *
					              10000 / (127 * 127);
				}
			}
		} else if (sink_hdr_support(vinfo) & HDR_SUPPORT) {
			if (vinfo->hdr_info.lumi_max) {
				/* Luminance value = 50 * (2 ^ (CV/32)) */
				graphic_max = target_lumin_max = 50 *
				              (1U << (vinfo->hdr_info.lumi_max >> 5));
				/* Desired Content Min Luminance = */
				/* Desired Content Max Luminance   */
				/* * (CV/255) * (CV/255) / 100	   */
				graphic_min = dolby_vision_target_min =
				              target_lumin_max * 10000
				              * vinfo->hdr_info.lumi_min
				              * vinfo->hdr_info.lumi_min
				              / (255 * 255 * 100);
			}
		}
		if (target_lumin_max) {
			dolby_vision_target_max[0][0] =
			dolby_vision_target_max[0][1] =
			dolby_vision_target_max[1][0] =
			dolby_vision_target_max[1][1] =
			dolby_vision_target_max[2][0] =
			dolby_vision_target_max[2][1] = target_lumin_max;
		} else {
			memcpy(dolby_vision_target_max, dolby_vision_default_max, sizeof(unsigned int[3][3]));
		}
	}

	if (is_osd_off) {
		graphic_min = 0;
		graphic_max = 0;
	}

	route_changed = retry_used || src_format != cur_src_format ||
		dst_format != cur_dst_format ||
		custom_sdr_dovi5 != previous_route.sdr ||
		custom_hdr_dovi5 != previous_route.hdr ||
		profile.bl_reshape != previous_route.bl_reshape ||
		profile.new_blob != previous_route.new_blob ||
		profile.algo_src_format != previous_route.algo_src_format ||
		profile.algo_dst_format != previous_route.algo_dst_format ||
		route->family != previous_route.family;
	if (route_changed) {
		if (debug_dolby & 2)
			pr_dolby_dbg("reset: src:%d-%d, dst:%d-%d, frame_count:%d, flags:0x%x\n",
				     cur_src_format, src_format, cur_dst_format, dst_format,
				     frame_count, dolby_vision_flags);
		destroy_context();
	}

	spin_lock_irqsave(&vsvdb_lock, vsvdb_flags);
	if (route_changed)
		reset_vsvdb_counters();
	load_dolby_vsvdb(vinfo && vinfo->vout_device ? vinfo->vout_device->dv_info : NULL,
			 src_format, custom_sdr_dovi5 || custom_hdr_dovi5);

	if (!profile.new_blob && (xbmc_dv_vp == 0) && is_dv_ll() && (xbmc_dv_vsvdb_source_lum_limit_num < 24))
	{
		unsigned char *x = &new_dovi_setting.vsvdb_tbl[5];
		const unsigned char version = (x[0] >> 5) & 0x07;
		u16 vsvdb_min = 0;
		u16 vsvdb_max = 0;
		u16 calc_vsvdb_max;

		switch (version)
		{
			case 0:
			{
				vsvdb_min = (x[14] << 4) | (x[13] >> 4);
				vsvdb_max = (x[15] << 4) | (x[13] & 0x0F);
				break;
			}
			case 1:
			{
				vsvdb_min = min_direct_to_pq_lut[(x[2] >> 1)];
				vsvdb_max = max_direct_to_pq_lut[(x[1] >> 1)];
				break;
			}
			case 2:
			{
				vsvdb_min = 20 * (x[1] >> 3);
				vsvdb_max = 2055 + 65 * (x[2] >> 3);
				break;
			}
		}
		if ((src_format == FORMAT_DOVI) || (src_format == FORMAT_DOVI_LL))
			xbmc_dv_md_source_max_pq = dv_source_pq(66);
		else
			xbmc_dv_md_source_max_pq =  vsvdb_max;

		calc_vsvdb_max = xbmc_dv_md_source_max_pq ?
			min_t(unsigned short, xbmc_dv_md_source_max_pq, vsvdb_max) : vsvdb_max;
		if ((vsvdb_min != 0) || (vsvdb_max != calc_vsvdb_max))
		{
			u16 new_min = 0;
			u16 new_max = calc_vsvdb_max;

			switch (version)
			{
				case 0:
				{
					x[13] = ((new_min & 0x0F) << 4) | (new_max & 0x0F);
					x[14] = (new_min >> 4) & 0xFF;
					x[15] = (new_max >> 4) & 0xFF;
					break;
				}
				case 1:
				{
					u8 min_idx = 0;
					u8 max_idx;

					if ((xbmc_dv_md_source_max_pq == 3388) && (new_max > 3377)) new_max = 3377;
  					else if ((xbmc_dv_md_source_max_pq == 3696) && (new_max > 3690)) new_max = 3690;
					max_idx = find_closest_lut_index(new_max, max_direct_to_pq_lut, 128);
					x[1] = (max_idx << 1) | (x[1] & 0x01);
					x[2] = (min_idx << 1) | (x[2] & 0x01);
					break;
				}
				case 2:
				{
					if (new_max < 2055) new_max = 2055;
					x[1] = (x[1] & 0x07) | ((new_min / 20) & 0x1F) << 3;
					x[2] = (x[2] & 0x07) | (((new_max - 2055) / 65) & 0x1F) << 3;
					break;
				}
			}
			if ((debug_dolby & 4) && dump_enable) 
				dump_buffer("DOLBY: DV-LL vsvdb with limit", new_dovi_setting.vsvdb_tbl, new_dovi_setting.vsvdb_len);
			if (xbmc_dv_hdr10_for_dv_ll && (xbmc_dv_hdr10_for_dv_ll_inject_num < 24) && (xbmc_dv_vp == 0))
				set_hdr10_data_for_dv_ll();
		}
		xbmc_dv_vsvdb_source_lum_limit_num += 1;
	}
	spin_unlock_irqrestore(&vsvdb_lock, vsvdb_flags);

	/* check video/graphics priority on the fly */
	/* cert: some graphic test also need video pri 5223,5243,5253,5263 */
	if (dolby_vision_flags & FLAG_CERTIFICAION) {
		dolby_vision_graphics_priority = 0;
	} else {
		dolby_vision_graphics_priority = !get_video_enabled();
	}

	if (dolby_vision_graphics_priority || (dolby_vision_flags & FLAG_PRIORITY_GRAPHIC))
		pri_mode = G_PRIORITY;
	else
		pri_mode = V_PRIORITY;

	if (dst_format == FORMAT_DOVI) {
		new_dovi_setting.use_ll_flag = is_dv_ll() ? 1 : 0;
		new_dovi_setting.ll_rgb_desired = ((dolby_vision_flags & FLAG_FORCE_RGB_OUTPUT) ||
		                                   (dolby_vision_ll_policy == DOLBY_VISION_LL_RGB444)) ? 1 : 0;
	} else if (custom_sdr_dovi5 || custom_hdr_dovi5) {
		new_dovi_setting.use_ll_flag = 1;
		new_dovi_setting.ll_rgb_desired = 0;
	} else {
		new_dovi_setting.use_ll_flag = 0;
		new_dovi_setting.ll_rgb_desired = 0;
	}

	if (dst_format == FORMAT_HDR10 &&
	    (dolby_vision_flags & FLAG_DOVI2HDR10_NOMAPPING))
		new_dovi_setting.dovi2hdr10_nomapping = 1;
	else
		new_dovi_setting.dovi2hdr10_nomapping = 0;

	/* always use rgb setting */
	if (aml_linux_osd_sdr8)
	{
		new_dovi_setting.g_bitdepth = 8;
		new_dovi_setting.g_format = G_SDR_RGB;
	}
	else
	{
		new_dovi_setting.g_bitdepth = 10;
		new_dovi_setting.g_format = G_HDR_RGB;
	}

	new_dovi_setting.diagnostic_enable = 0;
	new_dovi_setting.diagnostic_mux_select = 0;
	new_dovi_setting.dovi_ll_enable = 0;

	if (vinfo) {
		new_dovi_setting.vout_width = vinfo->width;
		new_dovi_setting.vout_height = vinfo->height;
	} else {
		new_dovi_setting.vout_width = 0;
		new_dovi_setting.vout_height = 0;
	}

	memset(&new_dovi_setting.ext_md, 0, sizeof(struct ext_md_s));
	if (profile.new_blob &&
	    ((stb_vd1_display_size >> 16) & 0xffff) && (stb_vd1_display_size & 0xffff) &&
	    ((stb_vd1_display_size >> 16) & 0xffff) != 0xffff &&
	    (stb_vd1_display_size & 0xffff) != 0xffff) {
		new_dovi_setting.video_width = stb_vd1_display_size & 0xffff0000;
		new_dovi_setting.video_height = (stb_vd1_display_size & 0xffff) << 16;
	} else {
		new_dovi_setting.video_width = w << 16;
		new_dovi_setting.video_height = h << 16;
	}

	vp_no_ext_md = vp_mode != 0 && xbmc_dv_vp_tm > 1 &&
		(src_format == FORMAT_DOVI || src_format == FORMAT_DOVI_LL);
	if (vp_no_ext_md) {
		new_dovi_setting.use_ll_flag = 0;
		dolby_vision_target_max[FORMAT_DOVI][FORMAT_DOVI] = 10000;
	} else if (dolby_vision_target_max[FORMAT_DOVI][FORMAT_DOVI] == 10000) {
		dolby_vision_target_max[FORMAT_DOVI][FORMAT_DOVI] =
			dolby_vision_default_max[FORMAT_DOVI][FORMAT_DOVI];
	}

	md_size_use = (vp_no_ext_md && total_md_size >= ETSI_META_OFFSET) ?
		ETSI_META_OFFSET : total_md_size;
	use_comp_buf = comp_buf[current_id];
	use_md_buf = md_buf[current_id];
	if ((hdr10_synth_dv || hdr10_keep_synth) && src_format == FORMAT_DOVI) {
		unsigned long l1_flags;
		bool snap_ok;

		used_synth_md = true;
		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		snap_ok = synth_expected.new_blob == profile.new_blob &&
			dv_l1_snapshot_synth_locked(vf, &synth_expected,
						    total_comp_size, md_size_use,
						    &synth_snap_slot);
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);

		if (snap_ok) {
			use_comp_buf = synth_snap_comp_buf;
			use_md_buf = synth_snap_md_buf;
		} else {
			/* The frame lost its synthesized metadata before submission. */
			goto retry_static_hdr10;
		}
	}

	if (use_md_buf && md_size_use >= 68 && md_size_use <= MD_BUF_SIZE &&
	    (src_format == FORMAT_DOVI || src_format == FORMAT_DOVI_LL)) {
		bool sdr = dst_format == FORMAT_SDR;
		bool legacy_ll = !profile.new_blob && vp_mode == 0 &&
			is_dv_ll() && md_size_use > ETSI_META_OFFSET;
		u16 cap_pq = 0;

		if (sdr && vp_mode == 0 && !hlg_input &&
		    READ_ONCE(xbmc_dv_sdr_src_max_nits) &&
		    (!profile.new_blob || custom_sdr_dovi5)) {
			u32 max_cll = dv_sdr_boost_max_cll(use_md_buf, md_size_use, vf,
					used_synth_md || dyn_meta.synth_active);
			u32 nits = sdr_src_boost_nits(max_cll);

			if (nits)
				cap_pq = dv_hdr10_max_lum_to_pq12(nits);
		}

		if (vp_no_ext_md && md_size_use == ETSI_META_OFFSET) {
			memcpy(sdr_boost_md_buf, use_md_buf, md_size_use);
			sdr_boost_md_buf[ETSI_META_OFFSET - 1] = 0;
			use_md_buf = sdr_boost_md_buf;
		} else if (cap_pq || legacy_ll) {
			bool use_scratch;

			memcpy(sdr_boost_md_buf, use_md_buf, md_size_use);
			/* dovi5 keeps source L5 for active-area masking on SC2. */
			if (profile.new_blob)
				use_scratch = dv_sdr_boost_new_md(sdr_boost_md_buf,
								md_size_use, cap_pq);
			else
				use_scratch = dv_sdr_boost_old_md(sdr_boost_md_buf,
								md_size_use, cap_pq,
								legacy_ll, sdr);
			if (use_scratch)
				use_md_buf = sdr_boost_md_buf;
		}
	}

	if ((debug_dolby & 4) && dump_enable) {
		u16 vsvdb_max = 0;
		u16 vsvdb_min = 0;

		xbmc_dv_md_source_max_pq = md_size_use >= 68 ?
			get_unaligned_be16(use_md_buf + 66) : 0;
		xbmc_dv_md_source_min_pq = md_size_use >= 68 ?
			get_unaligned_be16(use_md_buf + 64) : 0;
		pr_dolby_dbg("Before control_path - Source Max[%u], Source Min[%u]\n",
			     xbmc_dv_md_source_max_pq, xbmc_dv_md_source_min_pq);
		extract_dolby_vsvdb_source_lum(&vsvdb_min, &vsvdb_max);
		pr_dolby_dbg("Before control_path - VSVDB Max[%u], VSVDB Min[%u]\n",
			     vsvdb_max, vsvdb_min);
		dump_buffer("DOLBY: Before control path - VSVDB Table",
			    new_dovi_setting.vsvdb_tbl, new_dovi_setting.vsvdb_len);
		dump_buffer("DOLBY: Before control path - RPU metadata", use_md_buf, md_size_use);
	}
	ycc_parse_epoch = dv_std_ycc_source_epoch();

	{
		struct hdr10_parameter hdr10_param_use = hdr10_param;
		enum cp_signal_range_enum signal_range_use = signal_range;

		if (used_synth_md || dyn_meta.synth_active)
			signal_range_use = full_range ? SIGNAL_RANGE_FULL : SIGNAL_RANGE_SMPTE;

		if (xbmc_dv_sdr_src_max_nits && vp_mode == 0 &&
		    dst_format == FORMAT_SDR && algo_src_format == FORMAT_HDR10 &&
		    !hlg_input) {
			u32 max_cll = 0;
			u32 nits;
			bool no_cll;

			if (vf && vf->prop.master_display_colour.content_light_level.present_flag)
				max_cll = vf->prop.master_display_colour.content_light_level.max_content;
			no_cll = src_format != FORMAT_HDR10 && !max_cll;
			nits = sdr_src_boost_nits(max_cll);
			if (nits) {
				u32 cap;

				nits = min_t(u32, nits, 10000);
				cap = nits * 10000;
				if (no_cll || hdr10_param_use.max_display_mastering_lum > cap)
					hdr10_param_use.max_display_mastering_lum = cap;
				if (xbmc_dv_sdr_src_max_nits != 1) {
					if (no_cll || hdr10_param_use.max_content_light_level > nits)
						hdr10_param_use.max_content_light_level = nits;
					if (no_cll || hdr10_param_use.max_frame_avg_light_level > nits)
						hdr10_param_use.max_frame_avg_light_level = nits;
				}
			}
		}

		if (debug_dolby & 0x400)
			do_gettimeofday(&start);
		flag = dv_stb_submit_control_path(&profile,
				use_comp_buf, algo_src_format == FORMAT_DOVI ? total_comp_size : 0,
				use_md_buf, algo_src_format == FORMAT_DOVI ? md_size_use : 0,
				pri_mode, src_bdp, signal_range_use, graphic_min, graphic_max,
				dolby_vision_target_max[dv_target_lum_row(src_format)]
						       [dv_target_lum_col(dst_format)],
				(!el_flag && !mel_flag) ||
					(dolby_vision_flags & FLAG_DISABLE_COMPOSER),
				&hdr10_param_use, &submitted);
		if (!submitted)
			goto unsupported_submission;
	}

	if (debug_dolby & 0x400) {
		do_gettimeofday(&end);
		time_use = (end.tv_sec - start.tv_sec) * 1000000 + (end.tv_usec - start.tv_usec);
		pr_dolby_dbg("controlpath time: %5ld us\n", time_use);
	}

	if (flag < 0 && !retry_used && dyn_meta.synth_active) {
		route->fallback = profile.bl_reshape ? AMDV_FB_P84_UNSUPPORTED_BLOB :
			AMDV_FB_METADATA_PARSE_ERR;
		dyn_meta.synth_active = false;
		dyn_meta.synth_fallback = true;
		dyn_meta.compat_id = 0;
		dyn_meta.rpu_rbsp_len = 0;
		memset(&dyn_meta.rpu, 0, sizeof(dyn_meta.rpu));
		metadata_parser_reset_flag = true;
		if (!profile.bl_reshape)
			goto retry_static_hdr10;

		profile.bl_reshape = false;
		src_format = FORMAT_HLG;
		algo_src_format = FORMAT_HLG;
		src_bdp = 10;
		total_comp_size = 0;
		total_md_size = 0;
		retry_used = true;
		goto setup_control_path;
	}

	if (flag < 0 && !retry_used && used_synth_md) {
		unsigned long l1_flags;

		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		dv_l1_tel.parse_err++;
		dv_l1_tel.cp_reject++;
		if (dv_l1_synth_slot_valid_locked(vf, &synth_expected)) {
			dv_l1_clear_last_synth_locked();
			dv_l1_invalidate_meta_for_session_locked(synth_expected.session);
		}
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
		pr_warn_ratelimited("dv_l1: control_path rejected synth P8.1 (%d), retrying 10-bit HDR10\n",
				    flag);
		goto retry_static_hdr10;
	}

	if (flag == -2 && !retry_used && profile.new_blob &&
	    vf && src_format == FORMAT_DOVI) {
		if (debug_dolby & 2)
			pr_dolby_dbg("dv source but metadata checked as el, force as sdr source\n");
		src_format = FORMAT_SDR;
		algo_src_format = FORMAT_SDR;
		custom_sdr_dovi5 = false;
		custom_hdr_dovi5 = false;
		total_comp_size = 0;
		total_md_size = 0;
		retry_used = true;
		goto setup_control_path;
	}

	if ((src_format == FORMAT_DOVI) && (dst_format == FORMAT_DOVI) && !is_dv_ll() &&
	    (md_size_use >= ETSI_META_OFFSET))
	{
		u16 level5_h_o = 0;
		u16 src_h = 0;
		u16 vd1_h = 0;
		u16 level5_w_o = 0;
		u16 src_w = 0;
		u16 vd1_w = 0;
		if (vf)
		{
			u32 height_diff = 0;
			u32 width_diff = 0;
			u32 disp_v = stb_vd1_display_size & 0xffff;
			u32 disp_w = (stb_vd1_display_size >> 16) & 0xffff;
			src_h = (vf->type & VIDTYPE_COMPRESS) ? vf->compHeight : vf->height;
			src_w = (vf->type & VIDTYPE_COMPRESS) ? vf->compWidth : vf->width;
			if (disp_v && (disp_v != 0xffff))
			{
			  vd1_h = (u16)disp_v;
			  if (vinfo->height > disp_v) height_diff = vinfo->height - disp_v;
			}
			else if (vf->type & VIDTYPE_COMPRESS)
			{
			  if (vinfo->height > vf->compHeight) height_diff = vinfo->height - vf->compHeight;
			}
			else
			{
			  if (vinfo->height > vf->height) height_diff = vinfo->height - vf->height;
			}
			if (disp_w && (disp_w != 0xffff))
			{
			  vd1_w = (u16)disp_w;
			  if (vinfo->width > disp_w) width_diff = vinfo->width - disp_w;
			}
			else if (vf->type & VIDTYPE_COMPRESS)
			{
			  if (vinfo->width > vf->compWidth) width_diff = vinfo->width - vf->compWidth;
			}
			else
			{
			  if (vinfo->width > vf->width) width_diff = vinfo->width - vf->width;
			}
			level5_h_o = (u16)(height_diff / 2);
			level5_w_o = (u16)(width_diff / 2);
		}
		source_meta_copy(use_md_buf, md_size_use, &new_dovi_setting.md_reg3,
				 level5_h_o, src_h, vd1_h, level5_w_o, src_w, vd1_w);
	}

	if (flag >= 0) {
		const struct dv_hdr10_l1_rpu_params *synth = NULL;
		unsigned long l1_flags;
		bool pending_valid, dv_output;
		u8 origin, dynamic_synth;

		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		pending_valid = dv_l1_publish_pending_locked(vf, used_synth_md,
							     &synth_expected,
							     &synth_snap_slot);
		if (pending_valid && hdr10_synth_dv && hdr10_synth_want)
			dv_l1_tel.synth_frames++;
		if (pending_valid && dst_format == FORMAT_DOVI && dynamic_input) {
			dv_pending_out_meta = dyn_meta;
			dv_pending_out_meta.valid = true;
			dv_pending_out_meta.l1_mode = l1_mode;
		} else if (pending_valid && dst_format == FORMAT_DOVI &&
			   (used_synth_md || is_true_hdr10_src)) {
			u32 cur_l1_mode = l1_mode;

			memset(&dv_pending_out_meta, 0, sizeof(dv_pending_out_meta));
			dv_pending_out_meta.valid = true;
			dv_pending_out_meta.l1_mode = (u8)cur_l1_mode;
			if (used_synth_md) {
				dv_pending_out_meta.source_kind = AMDV_META_SRC_HDR10_SYNTH;
				dv_pending_out_meta.synth_active = true;
				dv_pending_out_meta.session_id = synth_snap_slot.session;
				dv_pending_out_meta.frame_id = synth_snap_slot.frame_id;
				dv_pending_out_meta.rpu = synth_snap_slot.rpu;
				dv_pending_out_meta.rpu_rbsp_len = synth_snap_slot.rpu_rbsp_len;
				if (synth_snap_slot.rpu_rbsp_len > 0 &&
				    synth_snap_slot.rpu_rbsp_len <= AMDV_SYNTH_RPU_MAX_BYTES)
					memcpy(dv_pending_out_meta.rpu_rbsp,
					       synth_snap_slot.rpu_rbsp,
					       synth_snap_slot.rpu_rbsp_len);
			} else if (cur_l1_mode == 0) {
				dv_pending_out_meta.source_kind = AMDV_META_SRC_HDR10_LEGACY_VS10;
				dv_pending_out_meta.legacy_vs10 = true;
				dv_pending_out_meta.session_id = vf ? vf->hdr10_l1_session : 0;
				dv_pending_out_meta.frame_id = vf ? vf->hdr10_l1_frame_id : 0;
			} else {
				dv_pending_out_meta.source_kind = AMDV_META_SRC_HDR10_SYNTH;
				dv_pending_out_meta.synth_fallback = true;
				dv_pending_out_meta.session_id = vf ? vf->hdr10_l1_session : 0;
				dv_pending_out_meta.frame_id = vf ? vf->hdr10_l1_frame_id : 0;
			}
		} else {
			memset(&dv_pending_out_meta, 0, sizeof(dv_pending_out_meta));
		}
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);

		if (!pending_valid) {
			if (!retry_used && vf && (managed_hdr10_base || is_hdr10_frame(vf)))
				goto retry_static_hdr10;
			new_dovi_setting.video_width = 0;
			new_dovi_setting.video_height = 0;
			dolby_vision_flags &= ~FLAG_TOGGLE_FRAME;
			return -1;
		}

		stb_core_setting_update_flag |= flag;

		if ((dolby_vision_flags & FLAG_FORCE_DOVI_LL) &&
		    dst_format == FORMAT_DOVI)
			new_dovi_setting.dovi_ll_enable = 1;

		if ((dolby_vision_flags & FLAG_FORCE_RGB_OUTPUT) &&
		    dst_format == FORMAT_DOVI) {
			new_dovi_setting.dovi_ll_enable = 1;
			new_dovi_setting.diagnostic_enable = 1;
			new_dovi_setting.diagnostic_mux_select = 1;
		}

		if (custom_sdr_dovi5 || custom_hdr_dovi5) {
			new_dovi_setting.dovi_ll_enable = 0;
			new_dovi_setting.diagnostic_enable = 0;
			new_dovi_setting.diagnostic_mux_select = 0;
		}
		if (profile.new_blob) {
			profile.l11_valid = amdv_l11_valid;
			profile.l11_vsif = amdv_l11_vsif;
			profile.l11_ci = amdv_l11_ci;
		}
		profile.sdr = custom_sdr_dovi5;
		profile.hdr = custom_hdr_dovi5;
		dv_output = dst_format == FORMAT_DOVI && !dv_hdr_uses_hdr10_over_ipt(route) &&
			!(new_dovi_setting.dovi_ll_enable && !route->prepare_wire &&
			  READ_ONCE(xbmc_dv_hdr10_for_dv_ll));
		dynamic_synth = dyn_meta.synth_active ? dyn_meta.source_kind : AMDV_META_SRC_NONE;
		origin = dv_l5_origin(dv_output, src_format == FORMAT_DOVI, used_synth_md,
				     dynamic_synth,
				     (route->fallback && !used_synth_md && !dynamic_synth) ||
				     dyn_meta.synth_fallback || retry_used ||
				     (dv_output && is_true_hdr10_src && l1_mode && !used_synth_md));
		if (used_synth_md)
			synth = &synth_snap_slot.rpu;
		else if (dyn_meta.synth_active)
			synth = &dyn_meta.rpu;
		dv_l5_set_source(&profile, vf, origin, synth, use_md_buf, md_size_use);

		if (debug_dolby & 0x100)
			pr_dolby_dbg("ll_enable=%d,diagnostic=%d,ll_policy=%d\n",
				     new_dovi_setting.dovi_ll_enable,
				     new_dovi_setting.diagnostic_enable,
				     dolby_vision_ll_policy);

		new_dovi_setting.src_format = src_format;
		new_dovi_setting.dst_format = dst_format;
		new_dovi_setting.el_flag = el_flag;
		new_dovi_setting.el_halfsize_flag = el_halfsize_flag;
		new_dovi_setting.video_width = w;
		new_dovi_setting.video_height = h;
		dovi_setting_video_flag = video_frame;
		spin_lock_irqsave(&dv_output_lock, output_flags);
		if (!dolby_vision_enable || profile.output_generation != dv_output_generation ||
		    profile.output_mode != dolby_vision_mode || !dv_hdr_route_current(route)) {
			spin_unlock_irqrestore(&dv_output_lock, output_flags);
			return -1;
		}
		new_cp_frame = profile;
		if (managed)
			dv_hdr_prepare_route(route);
		spin_unlock_irqrestore(&dv_output_lock, output_flags);
		dv_std_ycc_latch_source(vf, ycc_parse_epoch,
			use_md_buf, md_size_use,
			src_format == FORMAT_DOVI && dst_format == FORMAT_DOVI);

		if (debug_dolby & 1)
		{
			pr_dolby_dbg("video %d: %dx%d %d->%d (T:%d-%d), graphics %d: %dx%d %d->%d, %s\n",
				dovi_setting_video_flag,
				w == 0xffff ? 0 : w,
				h == 0xffff ? 0 : h,
				src_format, dst_format,
				dolby_vision_target_min,
				dolby_vision_target_max[dv_target_lum_row(src_format)][dv_target_lum_col(dst_format)],
				!is_graphics_output_off(),
				osd_graphic_width,
				osd_graphic_height,
				graphic_min,
				graphic_max * 10000,
				pri_mode == V_PRIORITY ? "vpr" : "gpr");
		
			pr_dolby_dbg("flag=%x, md=%d, comp=%d, frame:%d\n",
				flag, total_md_size, total_comp_size,
				frame_count);
		}

		dump_setting(&new_dovi_setting, frame_count, debug_dolby);

		el_mode = el_flag;
		mel_mode = mel_flag;

		return 0; /* setting updated */
	}

	if (flag < 0) {
		unsigned long l1_flags;

		/* control_path writes into the pending buffer even on failure. */
		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		if (used_synth_md || dv_l1_pending_setting_id.is_synth)
			dv_l1_pending_setting_aborted = true;
		memset(&dv_pending_out_meta, 0, sizeof(dv_pending_out_meta));
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);

		if (debug_dolby & 2) pr_dolby_dbg("video %d:%dx%d setting %d->%d(T:%d-%d): pri_mode=%d, no_el=%d, md=%d, frame:%d\n",
			dovi_setting_video_flag,
			w == 0xffff ? 0 : w,
			h == 0xffff ? 0 : h,
			src_format, dst_format,
			dolby_vision_target_min,
			dolby_vision_target_max[dv_target_lum_row(src_format)][dv_target_lum_col(dst_format)],
			pri_mode,
			(!el_flag && !mel_flag),
			total_md_size, frame_count);

		new_dovi_setting.video_width = 0;
		new_dovi_setting.video_height = 0;
		pr_err_ratelimited("amdv: control_path(%d, %d) failed %d\n",
				   src_format, dst_format, flag);

		if ((debug_dolby & 0x2000) && dump_enable && total_md_size > 0)
		{
			dump_buffer("DOLBY: control_path failed, ETSI display management metadata",
			  md_buf[current_id], total_md_size);
		}
	}

	if (route->wire_token || hlg_input || dynamic_input)
		goto unsupported_submission;
	return -1; /* do nothing for this frame */

retry_static_hdr10:
	retry_used = true;
	hdr10_synth_dv = false;
	hdr10_keep_synth = false;
	used_synth_md = false;
	total_comp_size = 0;
	total_md_size = 0;
	src_format = FORMAT_HDR10;
	algo_src_format = FORMAT_HDR10;
	src_bdp = 10;
	if (vf)
		prepare_hdr10_param(&vf->prop.master_display_colour, &hdr10_param);
	goto setup_control_path;

unsupported_submission:
	spin_lock_irqsave(&dv_output_lock, output_flags);
	if (profile.output_generation != dv_output_generation ||
	    profile.output_mode != dolby_vision_mode) {
		spin_unlock_irqrestore(&dv_output_lock, output_flags);
		return -1;
	}
	if (route->wire_token) {
		if (vinfo == get_current_vinfo() && dv_hdr_link_ready(vinfo))
			dv_hdr_control_failed(route, true);
		dv_hdr_invalidate_prepared(route);
		dv_stb_clear_pending_locked();
		spin_unlock_irqrestore(&dv_output_lock, output_flags);
		return -1;
	}
	dv_stb_clear_pending_locked();
	dolby_vision_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
	dolby_vision_target_mode = dolby_vision_mode;
	if (!managed)
		dv_l5_bypass_fallback = dv_l5_picture_from_vf(vf);
	if (managed) {
		if (!route->prepare_wire) {
			route->action = AMDV_VS10_OVERRIDE_ORIGINAL;
			route->mode = AMDV_TARGET_ORIGINAL;
			route->native = false;
			route->hdr10plus_wire = false;
			if (!route->fallback)
				route->fallback = AMDV_FB_OUTPUT_UNAVAILABLE;
			dv_hdr_prepare_route(route);
		}
	}
	spin_unlock_irqrestore(&dv_output_lock, output_flags);
	return 1;
}
EXPORT_SYMBOL(dolby_vision_parse_metadata);

/*dual_layer && parse_ret_flags   =1 =>mel*/
/*dual_layer && parse_ret_flags !=1 =>fel*/
bool vf_is_fel(struct vframe_s *vf)
{
	enum vframe_signal_fmt_e fmt;
	bool fel = false;

	if (!vf) return false;

	fmt = get_vframe_src_fmt(vf);

	if (fmt == VFRAME_SIGNAL_FMT_DOVI) {
		if (debug_dolby & 0x1)
			pr_dolby_dbg("dual layer %d, parse ret flags %d\n",
				     vf->src_fmt.dual_layer,
				     vf->src_fmt.parse_ret_flags);
		if (vf->src_fmt.dual_layer && vf->src_fmt.parse_ret_flags != 1)
			fel = true;
	}
	return fel;
}

/* 0: no el; >0: with el */
/* 1: need wait el vf    */
/* 2: no match el found  */
/* 3: found match el     */
int dolby_vision_wait_metadata(struct vframe_s *vf)
{
	struct vframe_s *el_vf;
	bool needs_el;
	int ret = 0;
	unsigned int mode = dolby_vision_mode;
	enum signal_format_enum check_format;
	const struct vinfo_s *vinfo = get_current_vinfo();
	bool vd1_on = false;

	if (dv_hdr_frame_stale(vf))
		return 0;

	if (single_step_enable) {
		/* wait fake el for "step" */
		if (dolby_vision_flags & FLAG_SINGLE_STEP) return 1;

		dolby_vision_flags |= FLAG_SINGLE_STEP;
	}

	if (dolby_vision_flags & FLAG_CERTIFICAION) {
		bool ott_mode = true;

		if (debug_dolby & 0x1000)
			pr_dolby_dbg("setting_update_count %d, crc_count %d, flag %x\n",
				setting_update_count, crc_count, dolby_vision_flags);

		if (setting_update_count > crc_count &&
			!(dolby_vision_flags & FLAG_DISABLE_CRC)) {
			if (ott_mode)
				return 1;
		}
	}

	needs_el = amdv_hdr_allow_el(vf) && is_dovi_dual_layer_frame(vf);
	if (needs_el && amdv_hdr_has_policy(vf)) {
		switch (dv_hdr_find_el(vf)) {
		case DV_HDR_EL_EMPTY:
			return 1;
		case DV_HDR_EL_UNMATCHED:
			ret = 2;
			break;
		case DV_HDR_EL_MATCHED:
			ret = 3;
			break;
		}
	} else if (needs_el) {
		el_vf = dvel_vf_peek();
		while (el_vf) {
			if (debug_dolby & 0x100)
				pr_dolby_dbg("=== peek bl(%p-%lld) with el(%p-%lld) ===\n",
					     vf, vf->pts_us64,
					     el_vf, el_vf->pts_us64);
			if (el_vf->pts_us64 == vf->pts_us64 ||
			    !(dolby_vision_flags & FLAG_CHECK_ES_PTS)) {
				/* found el */
				ret = 3;
				break;
			} else if (el_vf->pts_us64 < vf->pts_us64) {

				if (debug_dolby & 0x100)
					pr_dolby_dbg("bl(%p-%lld) => skip el pts(%p-%lld)\n",
					             vf, vf->pts_us64, el_vf, el_vf->pts_us64);

				el_vf = dvel_vf_get();
				dvel_vf_put(el_vf);
				vf_notify_provider(DVEL_RECV_NAME, VFRAME_EVENT_RECEIVER_PUT, NULL);

				if (debug_dolby & 0x100)
					pr_dolby_dbg("=== get & put el(%p-%lld) ===\n",
					             el_vf, el_vf->pts_us64);

				el_vf = dvel_vf_peek(); /* skip old el and peek new */
			} else {
				/* no el found */
				ret = 2;
				break;
			}
		}
		/* need wait el */
		if (!el_vf) {
			if (debug_dolby & 0x100)
				pr_dolby_dbg("=== bl wait el(%p-%lld) ===\n", vf, vf->pts_us64);
			ret = 1;
		}
	}

	if (ret == 1) return ret;

	if (!dolby_vision_wait_init && !dolby_vision_core1_on) {
		check_format = is_dovi_frame(vf) ? FORMAT_DOVI :
			dv_legacy_base_format(vf);
		ret = 0;

		if (vf) update_src_format(check_format, vf);

		if (dolby_vision_policy_process(&mode, check_format, vf)) {
			if (mode != DOLBY_VISION_OUTPUT_MODE_BYPASS &&
			    dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS)
			{
				dolby_vision_set_wait(mode, true);

				/*dv off->on, delay vframe*/
				if (dolby_vision_policy == DOLBY_VISION_FOLLOW_SOURCE &&
				    dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS &&
				    mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL &&
				    dolby_vision_wait_delay > 0 &&
				    !vf_is_fel(vf))
				{
					dolby_vision_wait_count = dolby_vision_wait_delay;
				} else {
					dolby_vision_wait_count = 0;
				}

				if (debug_dolby & 2) pr_dolby_dbg("%s dolby_vision_need_wait src=%d mode=%d\n",
							__func__, check_format, mode);
			}
		}
		/*chip after g12 not used bit VPP_MISC 9:11*/
		if (is_meson_gxm() || is_meson_txlx() || is_meson_g12()) {
			if (READ_VPP_DV_REG(VPP_MISC) & (1 << 10))
				vd1_on = true;
		} else if (is_meson_tm2() || is_meson_sc2()) {
			if (READ_VPP_DV_REG(VD1_BLEND_SRC_CTRL) & (1 << 0))
				vd1_on = true;
		}
		/* don't use run mode when sdr -> dv and vd1 not disable */
		if (dolby_vision_wait_init && vd1_on)
			dolby_vision_on_count = dolby_vision_run_mode_delay + 1;
	}

	if (dolby_vision_wait_init && dolby_vision_wait_count > 0) {
		if (debug_dolby & 8)
			pr_dolby_dbg("delay wait %d\n", dolby_vision_wait_count);

		if (!get_disable_video_flag(VD1_PATH)) {
			// update only after app enable video display,
			// to distinguish play start and netflix exit
			send_hdmi_pkt_ahead(FORMAT_DOVI, vinfo);
			dolby_vision_wait_count--;
		} else {
			// exit netflix, still process vf after video disable,
			// wait init will be on, need reset wait init
			dolby_vision_wait_init = false;
			dolby_vision_wait_count = 0;
			if (debug_dolby & 8)
				pr_dolby_dbg("clear dolby_vision_wait_on\n");
		}
		ret = 1;
	} else if (dolby_vision_core1_on && (dolby_vision_on_count <= dolby_vision_run_mode_delay))
		ret = 1;

	if (debug_dolby & 8)
		pr_dolby_dbg("dv wait return %d\n", ret);

	return ret;
}

int dolby_vision_update_metadata(struct vframe_s *vf, bool drop_flag)
{
	int ret = -1;

	if (drop_flag && amdv_hdr_has_policy(vf)) {
		amdv_hdr_drop_el(vf);
		return 1;
	}
	if (!dolby_vision_enable && !amdv_hdr_has_policy(vf))
		return -1;

	// clear dv_vf when render first frame
	if (vf && vf->omx_index == 0)
		dolby_vision_clear_buf();

	if (vf && dolby_vision_vf_check(vf)) {
		ret = dolby_vision_parse_metadata(vf, 1, false, drop_flag);
		frame_count++;
	}

	return ret;
}
EXPORT_SYMBOL(dolby_vision_update_metadata);

/* to re-init the src format after video off -> on case */
int dolby_vision_update_src_format(struct vframe_s *vf, u8 toggle_mode)
{
	unsigned int mode = dolby_vision_mode;
	enum signal_format_enum check_format;

	if (!dolby_vision_enable || !vf)
		return -1;

	/* src_format is valid, need not re-init */
	if (dolby_vision_src_format != 0)
		return 0;

	/* vf is not in the dv queue, new frame case */
	if (dolby_vision_vf_check(vf))
		return 0;

	check_format = is_dovi_frame(vf) ? FORMAT_DOVI :
		dv_legacy_base_format(vf);

	update_src_format(check_format, vf);

	if (!dolby_vision_wait_init &&
	    !dolby_vision_core1_on &&
	    dolby_vision_src_format != 0)
	{
		if (dolby_vision_policy_process(&mode, check_format, vf))
		{
			if (mode != DOLBY_VISION_OUTPUT_MODE_BYPASS &&
			    dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS)
			{
				dolby_vision_set_wait(mode, true);
				if (debug_dolby & 2) pr_dolby_dbg("%s dolby_vision_need_wait src=%d mode=%d\n",
							__func__, check_format, mode);
			}
		}
		/* don't use run mode when sdr -> dv and vd1 not disable */
		if (dolby_vision_wait_init &&
		    (READ_VPP_DV_REG(VPP_MISC) & (1 << 10)))
			dolby_vision_on_count = dolby_vision_run_mode_delay + 1;
	}
	if (debug_dolby & 2) pr_dolby_dbg("%s done vf:%p, src=%d, toggle mode:%d\n",
				__func__, vf, dolby_vision_src_format, toggle_mode);

	return 1;
}
EXPORT_SYMBOL(dolby_vision_update_src_format);

static void update_dolby_vision_status(enum signal_format_enum src_format)
{
	if ((src_format == FORMAT_DOVI || src_format == FORMAT_DOVI_LL) && dolby_vision_status != DV_PROCESS) {
		if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision mode changed to DV_PROCESS %d\n", src_format);
		dolby_vision_status = DV_PROCESS;
	} else if ((src_format == FORMAT_HDR10 || src_format == FORMAT_HLG ||
		    src_format == FORMAT_HDR10PLUS || src_format == FORMAT_CUVA) &&
		   dolby_vision_status != HDR_PROCESS) {
		if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision mode changed to HDR_PROCESS %d\n", src_format);
		dolby_vision_status = HDR_PROCESS;
	} else if ((src_format == FORMAT_SDR || src_format == FORMAT_SDR_2020) &&
		   dolby_vision_status != SDR_PROCESS) {
		if (debug_dolby & 2) pr_dolby_dbg("Dolby Vision mode changed to SDR_PROCESS %d\n", src_format);
		dolby_vision_status = SDR_PROCESS;
	}
}

static u8 last_pps_state;
static void bypass_pps_path(u8 pps_state)
{
	if (is_meson_txlx_package_962E()) {
		if (pps_state == 2) {
			VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 0, 1);
			VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, 0x08000800);
		} else if (pps_state == 1) {
			VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 0, 1);
			VSYNC_WR_DV_REG(VPP_DAT_CONV_PARA0, 0x20002000);
		}
	}
	if (pps_state && last_pps_state != pps_state) {
		if (debug_dolby & 2) pr_dolby_dbg("pps_state %d => %d\n", last_pps_state, pps_state);
		last_pps_state = pps_state;
	}
}

/* toggle mode: 0: not toggle; 1: toggle frame; 2: use keep frame */
/* pps_state 0: no change, 1: pps enable, 2: pps disable */
int dolby_vision_process(struct vframe_s *vf,
			 u32 display_size,
			 u8 toggle_mode, u8 pps_state, bool display_candidate)
{
	u32 h_size = (display_size >> 16) & 0xffff;
	u32 v_size = display_size & 0xffff;
	const struct vinfo_s *vinfo = get_current_vinfo();
	bool reset_flag = false;
	static int sdr_delay;
	unsigned int mode = dolby_vision_mode;
	static bool video_turn_off = true;
	static bool video_on[VD_PATH_MAX];
	int video_status = 0;
	int graphic_status = 0;
	int policy_changed = 0;
	int sink_changed = 0;
	int format_changed = 0;
	bool l1_mode_changed = false;
	u8 core_mask = 0x7;
	struct dv_hdr_route route = {};
	unsigned long flags;
	bool managed, hdr_reparse = false;

	if (dv_hdr_frame_stale(vf))
		return 0;
	amdv_hdr_latch_frame(vf);
	managed = dv_hdr_resolve(vf, &route);
	if (managed) {
		if (!dv_hdr_begin_display(vf, display_candidate, vinfo, &route))
			return 0;
		hdr_reparse = !dv_hdr_route_prepared(&route);
	} else if (!vf) {
		spin_lock_irqsave(&dv_hdr_lock, flags);
		memset(&dv_cur_frame_dyn_snap, 0, sizeof(dv_cur_frame_dyn_snap));
		memset(&dv_hdr_pending_route, 0, sizeof(dv_hdr_pending_route));
		memset(&dv_hdr_applied_route, 0, sizeof(dv_hdr_applied_route));
		spin_unlock_irqrestore(&dv_hdr_lock, flags);
	}
	if (!dolby_vision_enable && !managed)
		return 0;

	if (!is_meson_box() && !is_meson_txlx() && !is_meson_tm2())
		return -1;

	stb_vd1_display_size = display_size;
	if (READ_ONCE(dv_std_ycc_request) != READ_ONCE(dv_std_ycc_handled_request) ||
	    READ_ONCE(dv_std_ipt_request) != READ_ONCE(dv_std_ipt_handled_request))
		dolby_vision_set_toggle_flag(1);

	if (dolby_vision_flags & FLAG_CERTIFICAION) {
		if (vf) {
			h_size = (vf->type & VIDTYPE_COMPRESS) ? vf->compWidth : vf->width;
			v_size = (vf->type & VIDTYPE_COMPRESS) ? vf->compHeight : vf->height;
		} else {
			h_size = 0;
			v_size = 0;
		}
		dolby_vision_on_count = 1 + dolby_vision_run_mode_delay;
	}

	if (dolby_vision_flags & FLAG_TOGGLE_FRAME)
	{

		h_size = (display_size >> 16) & 0xffff;
		v_size = display_size & 0xffff;

		/* stb control path case */
		if (new_dovi_setting.video_width & 0xffff &&
			new_dovi_setting.video_height & 0xffff)
		{
			if (new_dovi_setting.video_width != h_size ||
				new_dovi_setting.video_height != v_size)
			{
				if (debug_dolby & 8)
					pr_dolby_dbg("stb update disp size %d %d->%d %d\n",
								new_dovi_setting.video_width,
								new_dovi_setting.video_height,
								h_size, v_size);
			}
		}
		else if (core1_disp_hsize != h_size || core1_disp_vsize != v_size)
		{
			if (debug_dolby & 8)
				pr_dolby_dbg("stb update display size %d %d->%d %d\n",
							core1_disp_hsize, core1_disp_vsize,
							h_size, v_size);
		}

		if (h_size && v_size) {
			new_dovi_setting.video_width = h_size;
			new_dovi_setting.video_height = v_size;
		} else {
			new_dovi_setting.video_width = 0xffff;
			new_dovi_setting.video_height = 0xffff;
		}

		if ((!vf || toggle_mode != 1) && !sdr_delay) {
			/* log to monitor if has dv toggles not needed */
			/* !sdr_delay: except in transition from DV to SDR */
			if (debug_dolby & 2) pr_dolby_dbg("NULL/RPT frame %p, hdr module %s, video %s\n",
						vf,
							get_hdr_module_status(VD1_PATH) == HDR_MODULE_ON ? "on" : "off",
							get_video_enabled() ? "on" : "off");
		}
	}

	if ((debug_dolby & 0x1000) && (dolby_vision_flags & FLAG_CERTIFICAION))
		pr_dolby_dbg("setting_update_count %d, crc_count %d\n", setting_update_count, crc_count);

	if ((dolby_vision_flags & FLAG_CERTIFICAION) &&
		!(dolby_vision_flags & FLAG_DISABLE_CRC) &&
	    setting_update_count > crc_count &&
	    is_dolby_vision_on())
	{
		s32 delay_count = (dolby_vision_flags >> FLAG_FRAME_DELAY_SHIFT) & FLAG_FRAME_DELAY_MASK;
		bool ott_mode = true;

		if ((is_meson_txlx_stbmode() || is_meson_tm2_stbmode() || is_meson_box()) &&
			setting_update_count == 1 &&
			crc_read_delay == 1)
		{
			/* work around to enable crc for frame 0 */
			VSYNC_WR_DV_REG(DOLBY_CORE3_CRC_CTRL, 1);
			crc_read_delay++;
		} else {
			crc_read_delay++;

			if (debug_dolby & 0x1000)
				pr_dolby_dbg("crc_read_delay %d, delay_count %d\n", crc_read_delay, delay_count);

			if (crc_read_delay > delay_count) {
				if (ott_mode) {
					tv_dolby_vision_insert_crc(crc_count == 0);
					crc_read_delay = 0;
				}
			}
		}
	}

	video_status = is_video_turn_on(video_on, VD1_PATH);
	if (video_status == -1) {
		unsigned long l1_flags;

		dv_std_ycc_invalidate_source();
		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		memset(&dv_pending_out_meta, 0, sizeof(dv_pending_out_meta));
		memset(&dv_applied_out_meta, 0, sizeof(dv_applied_out_meta));
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
		video_turn_off = true;
		if (debug_dolby & 2) pr_dolby_dbg("VD1 video off, video_status -1\n");
	} else if (video_status == 1) {
		video_turn_off = false;
		if (debug_dolby & 2) pr_dolby_dbg("VD1 video on, video_status 1\n");
	}

	if (dolby_vision_mode != dolby_vision_target_mode ||
	    (dolby_vision_mode != DOLBY_VISION_OUTPUT_MODE_BYPASS &&
	     READ_ONCE(dv_core_output_generation) != READ_ONCE(dv_output_generation)))
		format_changed = 1;

	graphic_status = is_graphic_changed();

	/* monitor policy changes */
	l1_mode_changed = xchg(&dv_l1_mode_reparse_pending, false);
	policy_changed = is_policy_changed();
	if (policy_changed || l1_mode_changed || format_changed || (graphic_status & 2) || osd_update) {
		dolby_vision_set_toggle_flag(1);
		if (osd_update) osd_update = false;
	}

	if (!is_dolby_vision_on()) dolby_vision_flags &= ~FLAG_FORCE_HDMI_PKT;

	sink_changed = (is_sink_cap_changed(vinfo, &current_hdr_cap, &current_sink_available) & 2) ? 1 : 0;

	if (sink_changed || policy_changed || l1_mode_changed || format_changed || hdr_reparse ||
	    (video_status == 1 && !(dolby_vision_flags & FLAG_CERTIFICAION)) ||
	    (graphic_status & 2) ||
	    (dolby_vision_flags & FLAG_FORCE_HDMI_PKT))
	{

		if (debug_dolby & 1)
			pr_dolby_dbg("sink %s,cap 0x%x,video %s,osd %s,vf %p,toggle %d\n",
				     current_sink_available ? "on" : "off",
				     current_hdr_cap,
				     video_turn_off ? "off" : "on",
				     is_graphics_output_off() ? "off" : "on",
				     vf, toggle_mode);

		/* do not toggle a new el vf */
		if (toggle_mode == 1) toggle_mode = 0;

		if (vf && !dolby_vision_parse_metadata(vf, toggle_mode, false, false))
		{
			h_size = (display_size >> 16) & 0xffff;
			v_size = display_size & 0xffff;

			new_dovi_setting.video_width = h_size;
			new_dovi_setting.video_height = v_size;

			dolby_vision_set_toggle_flag(1);
		}
	}

	if (route.wire_token) {
		/* Parsing can change the engine mode and its output generation. */
		route.output_generation = READ_ONCE(dv_output_generation);
		if (dv_hdr_control_retry(&route, vinfo))
			return 0;
		if (!dv_hdr_route_prepared(&route))
			return 0; /* RPU/EL may still be missing. */
		if (route.mode != AMDV_TARGET_ORIGINAL && dv_hdr_wire_needs_commit(&route))
			dolby_vision_set_toggle_flag(1);
	}

	if (debug_dolby & 8)
		pr_dolby_dbg("vf %p, turn_off %d, video_status %d, toggle %d, flag %x\n",
		             vf, video_turn_off, video_status, toggle_mode, dolby_vision_flags);

	if ((!vf && video_turn_off) || (video_status == -1)) {

		if (dolby_vision_policy_process(&mode, FORMAT_SDR, vf)) {

			if (debug_dolby & 2) pr_dolby_dbg("Fake SDR, mode->%d\n", mode);

			if (dolby_vision_policy == DOLBY_VISION_FOLLOW_SOURCE &&
			    mode == DOLBY_VISION_OUTPUT_MODE_BYPASS)
			{
				dolby_vision_target_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
				dolby_vision_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
				if (!dolby_vision_core1_on)
					dolby_vision_set_toggle_flag(0);
				dolby_vision_wait_on = false;
				dolby_vision_wait_init = false;
			} else {
				dolby_vision_set_toggle_flag(1);
			}
		}

		if ((dolby_vision_flags & FLAG_TOGGLE_FRAME) ||
		    ((video_status == -1) && dolby_vision_core1_on))
		{
			if (debug_dolby & 2) pr_dolby_dbg("update when video off\n");
			dolby_vision_parse_metadata(NULL, 1, false, false);
			dolby_vision_set_toggle_flag(1);
		}

		if (!vf && video_turn_off &&
		    !dolby_vision_core1_on &&
		    dolby_vision_src_format != 0)
		{
			if (debug_dolby & 2) pr_dolby_dbg("update src_fmt when video off\n");
			dolby_vision_src_format = 0;
		}
	}

	if (managed && dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS) {
		dv_hdr_finish_native(&route, vinfo);
		return 0;
	}

	if (dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS) {
		unsigned long l1_flags;

		spin_lock_irqsave(&dv_l1_cache_lock, l1_flags);
		memset(&dv_pending_out_meta, 0, sizeof(dv_pending_out_meta));
		memset(&dv_applied_out_meta, 0, sizeof(dv_applied_out_meta));
		spin_unlock_irqrestore(&dv_l1_cache_lock, l1_flags);
		/* This branch can return without the normal all-core apply. Restore
		 * the cached native colour basis before its existing SDR delay/stop
		 * logic; an eventual hardware-off also invalidates the source. */
		if ((READ_ONCE(dv_std_ycc_active) || READ_ONCE(dv_std_ipt_active)) && vinfo)
			apply_stb_core_settings(dovi_setting_video_flag, 7, true,
				(dovi_setting.video_width << 16) | dovi_setting.video_height,
				pps_state, false);

		if (vinfo && vinfo->vout_device &&
		    !vinfo->vout_device->dv_info &&
		    vsync_count < FLAG_VSYNC_CNT)
		{
			vsync_count++;
			return 0;
		}

		if (dolby_vision_status != BYPASS_PROCESS ||
		    dolby_vision_on || dolby_vision_core1_on) {
			if (vinfo) {
				if (is_cuva_frame(vf)) { // disable dolby immediately
					if (debug_dolby & 2) pr_dolby_dbg("Dolby bypass: cuva: Switched to SDR first\n");
					send_hdmi_pkt(FORMAT_CUVA, FORMAT_SDR, vinfo, vf);
					dv_disable_if_bypass();
				} else if (vf && is_hdr10plus_frame(vf)) { // disable dolby immediately
					if (debug_dolby & 2) pr_dolby_dbg("Dolby bypass: HDR10+: Switched to SDR first\n");
					send_hdmi_pkt(FORMAT_HDR10PLUS, FORMAT_SDR, vinfo, vf);
					dv_disable_if_bypass();
				} else if (vf && is_hlg_frame(vf)) { // disable dolby immediately
					if (debug_dolby & 2) pr_dolby_dbg("Dolby bypass: HLG: Switched to SDR first\n");
					send_hdmi_pkt(FORMAT_HLG, FORMAT_SDR, vinfo, vf);
					dv_disable_if_bypass();
				} else if (last_dst_format != FORMAT_DOVI) { // disable dolby immediately: non-dovi always hdr to adaptive
					if (debug_dolby & 2) pr_dolby_dbg("Dolby bypass: Switched %d to SDR\n", last_dst_format);
					send_hdmi_pkt(dolby_vision_src_format, FORMAT_SDR, vinfo, vf);
					dv_disable_if_bypass();
				} else {
					// disable dolby after sdr delay:
					// dovi always hdr to adaptive or dovi
					// playback exit in adaptive mode on a dovi tv
					if (sdr_delay == 0) {
						if (debug_dolby & 2) pr_dolby_dbg("Dolby bypass: Start - Switched to SDR\n");
						dolby_vision_set_toggle_flag(1);
					}
					if ((get_video_mute() == VIDEO_MUTE_ON_DV && !(dolby_vision_flags & FLAG_MUTE)) ||
					    (get_video_mute() == VIDEO_MUTE_OFF && dolby_vision_flags & FLAG_MUTE))
						apply_stb_core_settings(
							dovi_setting_video_flag,
							dolby_vision_mask & 0x4, /* core 3 only */
							0,
							(dovi_setting.video_width << 16) | dovi_setting.video_height,
							pps_state, false);

					send_hdmi_pkt(dolby_vision_src_format, FORMAT_SDR, vinfo, vf);

					if (sdr_delay >= MAX_TRANSITION_DELAY) {
						if (debug_dolby & 2) pr_dolby_dbg("Dolby bypass: Done - Switched to SDR\n");
						dv_disable_if_bypass();
						sdr_delay = 0;
					} else {
						sdr_delay++;
					}
				}
			} else {
				dv_disable_if_bypass();
			}
		}

		if (sdr_delay == 0) dolby_vision_flags &= ~FLAG_TOGGLE_FRAME;
		return 0;

	} else if (sdr_delay != 0) {
		/* in case mode change to a mode requiring dolby block */
		sdr_delay = 0;
	}

	if ((dolby_vision_flags & FLAG_CERTIFICAION) ||
	    (dolby_vision_flags & FLAG_BYPASS_VPP))
		video_effect_bypass(1);

	if (!p_funcs_stb) {
		if ((READ_ONCE(dv_std_ycc_active) || READ_ONCE(dv_std_ipt_active)) && vinfo)
			apply_stb_core_settings(dovi_setting_video_flag, 7, true,
				(dovi_setting.video_width << 16) | dovi_setting.video_height,
				pps_state, false);
		dolby_vision_flags &= ~FLAG_TOGGLE_FRAME;
		new_dovi_setting.video_width = 0;
		new_dovi_setting.video_height = 0;
		return 0;
	}

	if (dolby_vision_core1_on &&
	    dolby_vision_core1_on_cnt < DV_CORE1_RECONFIG_CNT &&
	    !(dolby_vision_flags & FLAG_TOGGLE_FRAME)) {

		dolby_vision_set_toggle_flag(1);

		if (!(dolby_vision_flags & FLAG_CERTIFICAION) && (debug_dolby & 0x100))
			pr_dolby_dbg("Need update core1 setting first %d times\n", dolby_vision_core1_on_cnt);
	}

	if (dolby_vision_on && !dolby_vision_core1_on &&
	    dolby_vision_core2_on_cnt &&
	    dolby_vision_core2_on_cnt < DV_CORE2_RECONFIG_CNT &&
	    !(dolby_vision_flags & FLAG_TOGGLE_FRAME) &&
	    !(dolby_vision_flags & FLAG_CERTIFICAION))
	{
		force_set_lut = true;
		dolby_vision_set_toggle_flag(1);

		if (debug_dolby & 0x100)
			pr_dolby_dbg("Need update core2 first %d times\n", dolby_vision_core2_on_cnt);
	}

	dv_std_direct_check_hw_verify();

	if (dolby_vision_flags & FLAG_TOGGLE_FRAME)
	{
		if (!(dolby_vision_flags & FLAG_CERTIFICAION))
			reset_flag = (dolby_vision_reset & 1) &&
			             (!dolby_vision_core1_on) &&
			             (dolby_vision_on_count == 0);

		if (((new_dovi_setting.video_width & 0xffff) &&
			(new_dovi_setting.video_height & 0xffff)) ||
			force_set_lut) {
			enum dv_hdr_wire_failure failure;

			if (new_dovi_setting.video_width == 0xffff) new_dovi_setting.video_width = 0;
			if (new_dovi_setting.video_height == 0xffff) new_dovi_setting.video_height = 0;

			if (!apply_stb_core_settings(
				dovi_setting_video_flag,
				dolby_vision_mask & core_mask,
				reset_flag,
				(new_dovi_setting.video_width << 16) | new_dovi_setting.video_height,
				pps_state, true)) {
				new_dovi_setting.video_width = 0;
				new_dovi_setting.video_height = 0;
				dolby_vision_flags &= ~FLAG_TOGGLE_FRAME;
				dv_hdr_fail_wire(&route, vinfo, DV_HDR_WIRE_CORE);
				return 0;
			}

			dv_std_ycc_commit_source();

			if (core1_disp_hsize != dovi_setting.video_width ||
				core1_disp_vsize != dovi_setting.video_height)
				if (core1_disp_hsize && core1_disp_vsize)
					pr_dolby_dbg("frame size %d %d->%d %d\n",
						core1_disp_hsize,
						core1_disp_vsize,
						dovi_setting.video_width,
						dovi_setting.video_height);

			new_dovi_setting.video_width = new_dovi_setting.video_height = 0;

			if (!dovi_setting.video_width || !dovi_setting.video_height)
				dovi_setting_video_flag = false;

			if (dovi_setting_video_flag && dolby_vision_on_count == 0)
				pr_dolby_dbg("first frame reset %d\n", reset_flag);

			enable_dolby_vision(1);
			bypass_pps_path(pps_state);
			core1_disp_hsize = dovi_setting.video_width;
			core1_disp_vsize = dovi_setting.video_height;

			/* send HDMI packet according to dst_format */
			if (vinfo) {
				failure = send_hdmi_pkt(dovi_setting.src_format, dovi_setting.dst_format,
							vinfo, vf);
				dv_hdr_fail_wire(&route, vinfo, failure);
			}

			update_dolby_vision_status(dovi_setting.src_format);

		} else {

			if ((get_video_mute() == VIDEO_MUTE_ON_DV && !(dolby_vision_flags & FLAG_MUTE)) ||
			    (get_video_mute() == VIDEO_MUTE_OFF && dolby_vision_flags & FLAG_MUTE) ||
			    last_dolby_vision_ll_policy != dolby_vision_ll_policy)

				apply_stb_core_settings(dovi_setting_video_flag,
					dolby_vision_mask & 0x4, /* core 3 only */
					reset_flag,
					(dovi_setting.video_width << 16) | dovi_setting.video_height,
						pps_state, false);

			/* force send hdmi pkt */
			if (dolby_vision_flags & FLAG_FORCE_HDMI_PKT) {
				if (vinfo)
					send_hdmi_pkt(dovi_setting.src_format, dovi_setting.dst_format, vinfo, vf);
			}
		}

		dolby_vision_flags &= ~FLAG_TOGGLE_FRAME;

	} else if (dolby_vision_core1_on && !(dolby_vision_flags & FLAG_CERTIFICAION)) {

		bool reset_flag = (dolby_vision_reset & 2) &&
		                  (dolby_vision_on_count <= (dolby_vision_reset_delay >> 8)) &&
		                  (dolby_vision_on_count >= (dolby_vision_reset_delay & 0xff));

		if (is_meson_txlx_stbmode()) {

			if (dolby_vision_on_count <= dolby_vision_run_mode_delay) {

				apply_stb_core_settings(
					dovi_setting_video_flag,
					dolby_vision_mask & 0x1, /* core 1 only */
					reset_flag,
					(h_size << 16) | v_size,
					pps_state, false);

				bypass_pps_path(pps_state);
				core1_disp_hsize = h_size;
				core1_disp_vsize = v_size;

				if (dolby_vision_on_count <= dolby_vision_run_mode_delay)
					pr_dolby_dbg("fake frame %d reset %d\n", dolby_vision_on_count, reset_flag);
			}

		} else if (is_meson_box() || is_meson_tm2_stbmode()) {

			if ((dolby_vision_on_count <= dolby_vision_run_mode_delay))
			{

				apply_stb_core_settings(
					true, /* always enable */
					dolby_vision_mask & 0x1, /* core 1 only */
					reset_flag,
					(core1_disp_hsize << 16) | core1_disp_vsize,
					pps_state, false);

				if ((dolby_vision_on_count < dolby_vision_run_mode_delay) && (debug_dolby & 0x100))
					pr_dolby_dbg("fake frame (%d %d) %d reset %d\n",
					             core1_disp_hsize,
					             core1_disp_vsize,
					             dolby_vision_on_count,
					             reset_flag);
			}
		}
	}
	/* Managed routes already retry using the accepted frame and its token. */
	if (!managed && vinfo && dolby_vision_policy == DOLBY_VISION_FORCE_OUTPUT_MODE &&
	    (dv_is_sdr_core_mode(dolby_vision_mode) ||
	     dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_HDR10) &&
	    READ_ONCE(dv_packet_output_generation) != READ_ONCE(dv_output_generation))
		send_hdmi_pkt(dovi_setting.src_format, dovi_setting.dst_format, vinfo, vf);

	if (dolby_vision_core1_on) {
		if (dolby_vision_on_count <= dolby_vision_run_mode_delay + 1) dolby_vision_on_count++;
	} else {
		dolby_vision_on_count = 0;
	}

	return 0;
}
EXPORT_SYMBOL(dolby_vision_process);

/* when dolby on in uboot, other module cannot get dolby status
 * in time through dolby_vision_on due to dolby_vision_on
 * is set in register_dv_functions
 * Add dolby_vision_on_in_uboot condition for this case.
 */
bool is_dolby_vision_on(void)
{
	return dolby_vision_on || dolby_vision_wait_on || dolby_vision_on_in_uboot;
}
EXPORT_SYMBOL(is_dolby_vision_on);

bool dolby_vision_lock_native_osd(unsigned long *flags)
{
	spin_lock_irqsave(&dv_output_lock, *flags);
	if (!is_dolby_vision_on())
		return true;

	spin_unlock_irqrestore(&dv_output_lock, *flags);
	return false;
}

void dolby_vision_unlock_native_osd(unsigned long flags)
{
	spin_unlock_irqrestore(&dv_output_lock, flags);
}

bool is_dolby_vision_video_on(void)
{
	return dolby_vision_core1_on;
}
EXPORT_SYMBOL(is_dolby_vision_video_on);

bool for_dolby_vision_certification(void)
{
	return is_dolby_vision_on() && dolby_vision_flags & FLAG_CERTIFICAION;
}
EXPORT_SYMBOL(for_dolby_vision_certification);

void dolby_vision_set_toggle_flag(int flag)
{
	if (flag) {
		dolby_vision_flags |= FLAG_TOGGLE_FRAME;
		if (flag & 2) dolby_vision_flags |= FLAG_FORCE_HDMI_PKT;
	} else {
		dolby_vision_flags &= ~FLAG_TOGGLE_FRAME;
	}
}
EXPORT_SYMBOL(dolby_vision_set_toggle_flag);

void set_dolby_vision_mode(int mode)
{
	unsigned long flags;

	if ((is_meson_box() || is_meson_txlx() || is_meson_tm2()) && dolby_vision_enable)
	{
		if (dolby_vision_policy_process(&mode, get_cur_src_format(), NULL))
		{
			spin_lock_irqsave(&dv_output_lock, flags);
			if (!dolby_vision_enable) {
				spin_unlock_irqrestore(&dv_output_lock, flags);
				return;
			}
			dolby_vision_set_toggle_flag(1);
			if (mode != DOLBY_VISION_OUTPUT_MODE_BYPASS &&
			    dolby_vision_mode == DOLBY_VISION_OUTPUT_MODE_BYPASS)
				dolby_vision_wait_on = true;

			if (debug_dolby & 2) pr_info("DOVI output change from %d to %d\n", dolby_vision_mode, mode);
			dolby_vision_target_mode = mode;
			dolby_vision_mode = mode;
			spin_unlock_irqrestore(&dv_output_lock, flags);
		}
	}
}

int get_dolby_vision_target_mode(void)
{
	return dolby_vision_target_mode;
}
EXPORT_SYMBOL(get_dolby_vision_target_mode);

bool is_dolby_vision_enable(void)
{
	return dolby_vision_enable;
}
EXPORT_SYMBOL(is_dolby_vision_enable);

bool is_dolby_vision_stb_mode(void)
{
	return is_meson_box() || is_meson_txlx_stbmode() || is_meson_tm2_stbmode();
}
EXPORT_SYMBOL(is_dolby_vision_stb_mode);

bool is_dolby_vision_el_disable(void)
{
	return dolby_vision_el_disable;
}
EXPORT_SYMBOL(is_dolby_vision_el_disable);

void set_dolby_vision_policy(int policy)
{
	dolby_vision_policy = policy;
}
EXPORT_SYMBOL(set_dolby_vision_policy);

int get_dolby_vision_policy(void)
{
	return dolby_vision_policy;
}
EXPORT_SYMBOL(get_dolby_vision_policy);

/* bit 0 for HDR10: 1=by dv, 0-by vpp */
/* bit 1 for HLG: 1=by dv, 0-by vpp */
int get_dolby_vision_hdr_policy(void)
{
	int ret = 0;

	if (!is_dolby_vision_enable()) return 0;

	if (dolby_vision_policy == DOLBY_VISION_FOLLOW_SOURCE) {
		/* policy == FOLLOW_SRC, check hdr/hlg policy */
		ret |= (dolby_vision_hdr10_policy & HDR_BY_DV_F_SRC) ? 1 : 0;
		ret |= (dolby_vision_hdr10_policy & HLG_BY_DV_F_SRC) ? 2 : 0;
		ret |= (dolby_vision_hdr10_policy & SDR_BY_DV_F_SRC) ? 0x40 : 0;
	} else if (dolby_vision_policy == DOLBY_VISION_FOLLOW_SINK) {
		/* policy == FOLLOW_SINK, check hdr/hlg policy */
		ret |= (dolby_vision_hdr10_policy & HDR_BY_DV_F_SINK) ? 1 : 0;
		ret |= (dolby_vision_hdr10_policy & HLG_BY_DV_F_SINK) ? 2 : 0;
		ret |= (dolby_vision_hdr10_policy & SDR_BY_DV_F_SINK) ? 0x20 : 0;
	} else {
		/* policy == FORCE, check hdr/hlg policy */
		ret |= (dolby_vision_hdr10_policy & HDR_BY_DV_F_SRC) ? 1 : 0;
		ret |= (dolby_vision_hdr10_policy & HLG_BY_DV_F_SRC) ? 2 : 0;
		ret |= (dolby_vision_hdr10_policy & HDR_BY_DV_F_SINK) ? 1 : 0;
		ret |= (dolby_vision_hdr10_policy & HLG_BY_DV_F_SINK) ? 2 : 0;
		ret |= (dolby_vision_hdr10_policy & SDR_BY_DV_F_SINK) ? 0x20 : 0;
		ret |= (dolby_vision_hdr10_policy & SDR_BY_DV_F_SRC) ? 0x40 : 0;
	}
	return ret;
}
EXPORT_SYMBOL(get_dolby_vision_hdr_policy);

static void parse_param_amdolby_vision(char *buf_orig, char **parm)
{
	char *ps, *token;
	unsigned int n = 0;
	char delim1[3] = " ";
	char delim2[2] = "\n";

	ps = buf_orig;
	strcat(delim1, delim2);
	while (1) {
		token = strsep(&ps, delim1);
		if (!token)
			break;
		if (*token == '\0')
			continue;
		parm[n++] = token;
		if (n >= MAX_PARAM)
			break;
	}
	while (n < MAX_PARAM)
		parm[n++] = "";
}

bool chip_support_dv(void)
{
	return is_meson_txlx() || is_meson_gxm() ||
	       is_meson_g12()  || is_meson_tm2() ||
	       is_meson_sc2();
}

static int dv_register_common(const struct dolby_vision_func_s *func)
{
	int ret = -1;
	unsigned long flags;
	unsigned int reg_clk;
	unsigned int reg_value;
	const struct vinfo_s *vinfo = get_current_vinfo();
	unsigned int ko_info_len = 0;

	if (dolby_vision_probe_ok == 0) {
		if (debug_dolby & 2) pr_info("error:(%s) dv probe fail cannot register\n", __func__);
		return -ENOMEM;
	}

	/*when dv ko load into kernel, this flag will be disabled
	 *otherwise it will effect hdr module
	 */
	if (dolby_vision_on_in_uboot) {
		if (is_vinfo_available(vinfo))
			is_sink_cap_changed(vinfo,
					    &current_hdr_cap,
					    &current_sink_available);
		else
			pr_info("sink not available\n");
		spin_lock_irqsave(&dv_output_lock, flags);
		dolby_vision_on = true;
		dolby_vision_wait_on = false;
		dolby_vision_wait_init = false;
		dolby_vision_on_in_uboot = 0;
		spin_unlock_irqrestore(&dv_output_lock, flags);
	}

	if (!chip_support_dv()) {
		pr_info("chip not support dv\n");
		return ret;
	}

	if (!func || !func->control_path)
		return ret;

	if (!ko_info) {
		ko_info_len = strlen(func->version_info);
		ko_info = vmalloc(ko_info_len + 1);
		if (ko_info) {
			strncpy(ko_info, func->version_info, ko_info_len);
			ko_info[ko_info_len] = '\0';
		}
	}

	if (!p_funcs_stb)
		p_funcs_stb = func;

	if (!dv_setup_done) {
		dv_setup_done = true;
		pr_info("*** register_dv_stb_functions.***\n");
		dolby_vision_hdr10_policy |= SDR_BY_DV_F_SINK;
		dolby_vision_hdr10_policy |= HDR_BY_DV_F_SINK;
		last_dolby_vision_hdr10_policy = dolby_vision_hdr10_policy;
		if (ko_info)
			pr_info("hdr10_policy %d, ko_info %s\n", dolby_vision_hdr10_policy, ko_info);

		if (is_meson_txlx() || is_meson_tm2()) {
			reg_clk = READ_VPP_DV_REG(DOLBY_TV_CLKGATE_CTRL);
			WRITE_VPP_DV_REG(DOLBY_TV_CLKGATE_CTRL, 0x2800);
			reg_value = READ_VPP_DV_REG(DOLBY_TV_REG_START + 1);
			efuse_mode = ((reg_value & 0x400) != 0);
			WRITE_VPP_DV_REG(DOLBY_TV_CLKGATE_CTRL, reg_clk);
		} else {
			reg_value = READ_VPP_DV_REG(DOLBY_CORE1_REG_START + 1);
			efuse_mode = ((reg_value & 0x100) != 0);
		}
		if (debug_dolby & 2) pr_info("efuse_mode=%d reg_value = 0x%x\n", efuse_mode, reg_value);

		support_info = !efuse_mode;             /*bit0=1 => no efuse*/
		support_info = support_info | (1 << 1); /*bit1=1 => ko loaded*/
		support_info = support_info | (1 << 2); /*bit2=1 => updated*/

		if (debug_dolby & 2) pr_info("dv capability %d\n", support_info);

		dovi_setting.src_format = FORMAT_SDR;
		new_dovi_setting.src_format = FORMAT_SDR;

		/*stb core doesn't need run mode*/
		if (is_meson_g12() || is_meson_txlx_stbmode() ||
		    is_meson_tm2_stbmode() || is_meson_sc2())
			dolby_vision_run_mode_delay = 0;
		else if (is_meson_gxm())
			dolby_vision_run_mode_delay = RUN_MODE_DELAY_GXM;

		adjust_vpotch();
		adjust_vpotch_tv();
	}
	module_installed = true;
	return 0;
}

int register_dv_functions(const struct dolby_vision_func_s *func)
{
	int ret = dv_register_common(func);

	if (ret == 0)
		p_funcs_old = func;
	return ret;
}
EXPORT_SYMBOL(register_dv_functions);

int register_dv_functions_multi(const struct dolby_vision_func_s *func)
{
	int ret = dv_register_common(func);

	if (ret == 0)
		p_funcs_new = func;
	return ret;
}
EXPORT_SYMBOL(register_dv_functions_multi);

static void dv_unregister_common(void)
{
	dv_std_ycc_invalidate_source();
	if (!p_funcs_old && !p_funcs_new) {
		module_installed = false;
		if (ko_info) {
			vfree(ko_info);
			ko_info = NULL;
		}
		p_funcs_stb = NULL;
		metadata_parser = NULL;
		dv_setup_done = false;
	} else if (p_funcs_stb != p_funcs_old && p_funcs_stb != p_funcs_new) {
		p_funcs_stb = p_funcs_old ? p_funcs_old : p_funcs_new;
	}
}

int unregister_dv_functions(void)
{
	int ret = -1;

	if (p_funcs_old) {
		if (debug_dolby & 2) pr_info("*** %s ***\n", __func__);
		p_funcs_old = NULL;
		ret = 0;
	}
	dv_unregister_common();
	return ret;
}
EXPORT_SYMBOL(unregister_dv_functions);

int unregister_dv_functions_multi(void)
{
	int ret = -1;

	if (p_funcs_new) {
		if (debug_dolby & 2) pr_info("*** %s ***\n", __func__);
		p_funcs_new = NULL;
		ret = 0;
	}
	dv_unregister_common();
	return ret;
}
EXPORT_SYMBOL(unregister_dv_functions_multi);

void tv_dolby_vision_crc_clear(int flag)
{
	crc_output_buff_off = 0;
	crc_count = 0;
	crc_bypass_count = 0;
	setting_update_count = 0;
	if (!crc_output_buf)
		crc_output_buf = vmalloc(CRC_BUFF_SIZE);
	if (debug_dolby & 2) pr_info("clear crc_output_buf\n");
	if (crc_output_buf)
		memset(crc_output_buf, 0, CRC_BUFF_SIZE);
}

char *tv_dolby_vision_get_crc(u32 *len)
{
	if (!crc_output_buf || !len || crc_output_buff_off == 0)
		return NULL;
	*len = crc_output_buff_off;
	return crc_output_buf;
}

void tv_dolby_vision_insert_crc(bool print)
{
	char str[64];
	int len;
	bool crc_enable;
	u32 crc;

	if (dolby_vision_flags & FLAG_DISABLE_CRC) {
		crc_bypass_count++;
		crc_count++;
		return;
	}

	crc_enable = true; /* (READ_VPP_DV_REG(0x36fb) & 1); */
	crc = READ_VPP_DV_REG(0x36fd);

	if (debug_dolby & 0x1000)
		pr_dolby_dbg("crc_enable %d, crc %x\n", crc_enable, crc);
	if (crc == 0 || !crc_enable || !crc_output_buf) {
		crc_bypass_count++;
		crc_count++;
		return;
	}
	if (crc_count < crc_bypass_count)
		crc_bypass_count = crc_count;
	memset(str, 0, sizeof(str));
	snprintf(str, 64, "crc(%d) = 0x%08x", crc_count - crc_bypass_count, crc);
	len = strlen(str);
	str[len] = 0xa;
	len++;
	memcpy(&crc_output_buf[crc_output_buff_off], &str[0], len);
	crc_output_buff_off += len;
	if (print || (debug_dolby & 2))
		pr_info("%s\n", str);
	crc_count++;
}

void tv_dolby_vision_dma_table_modify(u32 tbl_id, u64 value)
{
	u64 *tbl = NULL;

	if (!dma_vaddr || tbl_id >= 3754) {
		pr_info("No dma table %p to write or id %d overflow\n",
			dma_vaddr, tbl_id);
		return;
	}
	tbl = (u64 *)dma_vaddr;
	pr_info("dma_vaddr:%p, modify table[%d]=0x%llx -> 0x%llx\n",
		dma_vaddr, tbl_id, tbl[tbl_id], value);
	tbl[tbl_id] = value;
}

void tv_dolby_vision_efuse_info(void)
{
	pr_info("\n p_funcs is NULL\n");
	pr_info("efuse_mode:%d\n", efuse_mode);
}

void tv_dolby_vision_el_info(void)
{
	pr_info("el_mode:%d\n", el_mode);
}

static int amdolby_vision_open(struct inode *inode, struct file *file)
{
	struct amdolby_vision_dev_s *devp;
	/* Get the per-device structure that contains this cdev */
	devp = container_of(inode->i_cdev, struct amdolby_vision_dev_s, cdev);
	file->private_data = devp;
	return 0;
}

static ssize_t amdolby_vision_read
	(struct file *file, char __user *buf,
	size_t count, loff_t *ppos)
{
	char *out;
	u32 data_size = 0, res, ret_val = -1;

	if (!is_dolby_vision_enable())
		return ret_val;

	out = tv_dolby_vision_get_crc(&data_size);
	if (data_size > CRC_BUFF_SIZE) {
		pr_err("crc_output_buff_off is out of bound\n");
		tv_dolby_vision_crc_clear(0);
		return ret_val;
	}

	if (out && data_size > 0) {
		res = copy_to_user((void *)buf, (void *)out, data_size);
		ret_val = data_size - res;
		if (debug_dolby & 2) pr_info("%s crc size %d, res: %d, ret: %d\n", __func__, data_size, res, ret_val);
		tv_dolby_vision_crc_clear(0);
	}

	return ret_val;
}

static int amdolby_vision_release(struct inode *inode, struct file *file)
{
	file->private_data = NULL;
	return 0;
}

static long amdv_set_hdr_policy(void __user *argp)
{
	const u32 known = AMDV_POLICY_F_UPDATE_TARGETS | AMDV_POLICY_F_UPDATE_PRIORITY |
		AMDV_POLICY_F_UPDATE_PEAK_SRC | AMDV_POLICY_F_UPDATE_OVERRIDE |
		AMDV_POLICY_F_UPDATE_RX_CAPS | AMDV_POLICY_F_UPDATE_L1_MODE |
		AMDV_POLICY_F_RELEASE | AMDV_POLICY_F_PREPARE_WIRE | AMDV_POLICY_F_UPDATE_SOURCE |
		AMDV_POLICY_F_UPDATE_VP_AUTO;
	const u8 hdr10_vp = AMDV_VP_AUTO_HDR10_VP1 | AMDV_VP_AUTO_HDR10_VP2;
	struct amdv_hdr_policy_config next, *p;
	struct dv_hdr_policy update = {};
	unsigned long flags;

	BUILD_BUG_ON(sizeof(next) != 32);
	if (copy_from_user(&next, argp, sizeof(next)))
		return -EFAULT;
	if (next.version != AMDV_HDR_POLICY_VERSION || !next.flags ||
	    (next.flags & ~known) || !next.session_cookie)
		return -EINVAL;
	if (next.vp_auto && (!(next.flags & AMDV_POLICY_F_UPDATE_VP_AUTO) ||
	    (next.vp_auto & ~(AMDV_VP_AUTO_LLDV | hdr10_vp)) ||
	    (next.vp_auto & hdr10_vp) == hdr10_vp))
		return -EINVAL;
	if (next.source_formats && (!(next.flags & AMDV_POLICY_F_UPDATE_SOURCE) ||
	    (next.source_formats & ~(AMDV_DYN_MASK_DOVI | AMDV_DYN_MASK_HDR10PLUS |
				     AMDV_DYN_MASK_VIVID))))
		return -EINVAL;
	if (next.flags & AMDV_POLICY_F_RELEASE) {
		if (next.flags != AMDV_POLICY_F_RELEASE)
			return -EINVAL;
		spin_lock_irqsave(&dv_output_lock, flags);
		spin_lock(&dv_hdr_lock);
		if (dv_hdr_staged.config.session_cookie == next.session_cookie)
			memset(&dv_hdr_staged, 0, sizeof(dv_hdr_staged));
		if (dv_hdr_displayed.config.session_cookie == next.session_cookie)
			memset(&dv_hdr_displayed, 0, sizeof(dv_hdr_displayed));
		if (dv_hdr_pending_route.cookie == next.session_cookie)
			memset(&dv_hdr_pending_route, 0, sizeof(dv_hdr_pending_route));
		if (dv_hdr_applied_route.cookie == next.session_cookie)
			memset(&dv_hdr_applied_route, 0, sizeof(dv_hdr_applied_route));
		if (dv_hdr_wire_pending.session_cookie == next.session_cookie)
			memset(&dv_hdr_wire_pending, 0, sizeof(dv_hdr_wire_pending));
		if (dv_hdr_wire_active.session_cookie == next.session_cookie)
			memset(&dv_hdr_wire_active, 0, sizeof(dv_hdr_wire_active));
		if (dv_hdr_wire_previous.session_cookie == next.session_cookie)
			memset(&dv_hdr_wire_previous, 0, sizeof(dv_hdr_wire_previous));
		++dv_hdr_state_generation;
		spin_unlock(&dv_hdr_lock);
		spin_unlock_irqrestore(&dv_output_lock, flags);
		dolby_vision_set_toggle_flag(1);
		return 0;
	}
	if ((next.flags & AMDV_POLICY_F_UPDATE_TARGETS) &&
	    (next.target_sdr8 > AMDV_TARGET_ORIGINAL ||
	     next.target_sdr10 > AMDV_TARGET_ORIGINAL ||
	     next.target_hdr10 > AMDV_TARGET_ORIGINAL ||
	     (next.target_hdr10plus > AMDV_TARGET_ORIGINAL &&
	      next.target_hdr10plus != AMDV_DYN_TARGET_DISCARD_METADATA) ||
	     next.target_hlg > AMDV_TARGET_ORIGINAL ||
	     next.target_dv > AMDV_TARGET_ORIGINAL ||
	     next.target_vivid_pq > AMDV_DYN_TARGET_DISCARD_METADATA ||
	     next.target_vivid_hlg > AMDV_DYN_TARGET_DISCARD_METADATA))
		return -EINVAL;
	if ((next.flags & AMDV_POLICY_F_UPDATE_PRIORITY) &&
	    (!next.priority1 || next.priority1 > AMDV_DYN_FMT_VIVID ||
	     !next.priority2 || next.priority2 > AMDV_DYN_FMT_VIVID ||
	     next.priority1 == next.priority2))
		return -EINVAL;
	if (((next.flags & AMDV_POLICY_F_UPDATE_PEAK_SRC) &&
	     next.hdr10plus_peak_source > DV_HDR10PLUS_HISTOGRAM_PLUS) ||
	    ((next.flags & AMDV_POLICY_F_UPDATE_OVERRIDE) &&
	     next.action_override > AMDV_VS10_OVERRIDE_DV) ||
	    ((next.flags & AMDV_POLICY_F_UPDATE_RX_CAPS) && (next.rx_caps & ~0x3f)) ||
	    ((next.flags & AMDV_POLICY_F_UPDATE_L1_MODE) && next.hdr10_dynamic_l1 > 2))
		return -EINVAL;

	spin_lock_irqsave(&dv_output_lock, flags);
	spin_lock(&dv_hdr_lock);
	if (dv_hdr_staged.config.session_cookie == next.session_cookie)
		update = dv_hdr_staged;
	else if (dv_hdr_displayed.config.session_cookie == next.session_cookie)
		update = dv_hdr_displayed;
	else {
		u32 queued_cookie = dv_hdr_staged.config.session_cookie;

		if ((next.session_cookie == dv_hdr_invalid_cookie &&
		     !dv_hdr_min_frame_epoch) ||
		    (queued_cookie && (s32)(next.session_cookie - queued_cookie) < 0)) {
			spin_unlock(&dv_hdr_lock);
			spin_unlock_irqrestore(&dv_output_lock, flags);
			return -ESTALE;
		}
		update.config = (struct amdv_hdr_policy_config) {
			.version = AMDV_HDR_POLICY_VERSION,
			.session_cookie = next.session_cookie,
			.target_sdr8 = AMDV_TARGET_ORIGINAL,
			.target_sdr10 = AMDV_TARGET_ORIGINAL,
			.target_hdr10 = AMDV_TARGET_ORIGINAL,
			.target_hdr10plus = AMDV_TARGET_ORIGINAL,
			.target_hlg = AMDV_TARGET_ORIGINAL,
			.target_dv = AMDV_TARGET_ORIGINAL,
			.target_vivid_pq = AMDV_TARGET_ORIGINAL,
			.target_vivid_hlg = AMDV_TARGET_ORIGINAL,
			.priority1 = AMDV_DYN_FMT_DOVI,
			.priority2 = AMDV_DYN_FMT_HDR10PLUS,
			.hdr10plus_peak_source = DV_HDR10PLUS_HISTOGRAM_PLUS,
		};
	}
	if (next.session_epoch && next.session_epoch < update.min_epoch) {
		spin_unlock(&dv_hdr_lock);
		spin_unlock_irqrestore(&dv_output_lock, flags);
		return -ESTALE;
	}
	p = &update.config;
	p->session_epoch = next.session_epoch;
	if (next.flags & AMDV_POLICY_F_UPDATE_TARGETS) {
		p->target_sdr8 = next.target_sdr8;
		p->target_sdr10 = next.target_sdr10;
		p->target_hdr10 = next.target_hdr10;
		p->target_hdr10plus = next.target_hdr10plus;
		p->target_hlg = next.target_hlg;
		p->target_dv = next.target_dv;
		p->target_vivid_pq = next.target_vivid_pq;
		p->target_vivid_hlg = next.target_vivid_hlg;
	}
	if (next.flags & AMDV_POLICY_F_UPDATE_PRIORITY) {
		p->priority1 = next.priority1;
		p->priority2 = next.priority2;
	}
	if (next.flags & AMDV_POLICY_F_UPDATE_PEAK_SRC)
		p->hdr10plus_peak_source = next.hdr10plus_peak_source;
	if (next.flags & AMDV_POLICY_F_UPDATE_OVERRIDE)
		p->action_override = next.action_override;
	if (next.flags & AMDV_POLICY_F_UPDATE_RX_CAPS)
		p->rx_caps = next.rx_caps;
	if (next.flags & AMDV_POLICY_F_UPDATE_L1_MODE)
		p->hdr10_dynamic_l1 = next.hdr10_dynamic_l1;
	if (next.flags & AMDV_POLICY_F_UPDATE_SOURCE)
		p->source_formats = next.source_formats;
	if (next.flags & AMDV_POLICY_F_UPDATE_VP_AUTO)
		p->vp_auto = next.vp_auto;
	p->flags |= next.flags;
	if (!++dv_hdr_policy_generation)
		dv_hdr_policy_generation = 1;
	update.generation = dv_hdr_policy_generation;
	/* An on-screen override must not overwrite a queued policy for the next file. */
	if (dv_hdr_displayed.config.session_cookie == next.session_cookie &&
	    dv_hdr_staged.config.session_cookie &&
	    dv_hdr_staged.config.session_cookie != next.session_cookie)
		dv_hdr_displayed = update;
	else
		dv_hdr_staged = update;
	spin_unlock(&dv_hdr_lock);
	spin_unlock_irqrestore(&dv_output_lock, flags);

	dolby_vision_set_toggle_flag(1);
	return 0;
}

static bool dv_hdr_snapshot_route_valid_locked(const struct dv_hdr_route *route,
					       const struct dv_hdr_policy *policy)
{
	const struct dv_hdr_frame_snapshot *frame = &dv_cur_frame_dyn_snap;
	u8 present = dv_hdr_present_formats(frame->raw_mask | dv_hdr_known_mask, &policy->config);

	/* A route selection can outlive the frame that prepared it. New source
	 * characteristics or policy must go through resolution again.
	 */
	return route->generation && dv_hdr_route_valid_locked(route) &&
		dv_hdr_vp_params_match(route) &&
		(!route->prepare_wire || !dv_hdr_wire_matches(&dv_hdr_wire_active, route) ||
		 route->wire_token == dv_hdr_wire_active.token) &&
		route->transfer == frame->transfer && route->present == present &&
		(frame->transfer == 16 || frame->transfer == 18 ||
		 route->ten_bit == frame->ten_bit);
}

static bool dv_hdr_snapshot_wire_pending_locked(const struct amdv_hdr_wire_request *wire)
{
	const struct dv_hdr_frame_snapshot *frame = &dv_cur_frame_dyn_snap;

	return !(wire->flags & AMDV_HDR_WIRE_F_COMMITTED) &&
		wire->session_cookie == frame->cookie && wire->session_epoch == frame->epoch &&
		wire->transfer == frame->transfer && dv_hdr_wire_valid_locked(wire);
}

static long amdv_get_hdr_state(void __user *argp)
{
	struct amdv_hdr_state_snapshot state = {
		.version = AMDV_HDR_POLICY_VERSION,
		.struct_size = sizeof(state),
		.policy_caps = AMDV_HDR_POLICY_CAP_DISCARD_METADATA | AMDV_HDR_POLICY_CAP_VP_AUTO |
			AMDV_HDR_POLICY_CAP_WIRE_STAGE,
		.pending_vs10_mode = AMDV_TARGET_PENDING,
		.committed_vs10_mode = AMDV_TARGET_PENDING,
		.effective_vs10_mode = AMDV_TARGET_PENDING,
	};
	const struct dv_hdr_route *pending = &dv_hdr_pending_route;
	const struct dv_hdr_route *applied = &dv_hdr_applied_route;
	const struct dv_hdr_frame_snapshot *frame = &dv_cur_frame_dyn_snap;
	const struct dv_hdr_route *visible = NULL;
	const struct dv_hdr_policy *policy;
	const struct vinfo_s *vinfo = get_current_vinfo();
	const struct vout_device_s *vdev = vinfo ? vinfo->vout_device : NULL;
	struct dv_hdr_sink_env env;
	struct dv_hdr_route resolved;
	unsigned long flags;
	u8 native_owner;
	bool link_ready;

	BUILD_BUG_ON(sizeof(state) != 56);
	spin_lock_irqsave(&dv_output_lock, flags);
	native_owner = vdev && vdev->native_hdr_owner ?
		vdev->native_hdr_owner() : AMDV_DYN_FMT_NONE;
	link_ready = dv_hdr_link_ready(vinfo);
	dv_hdr_read_sink_env(vinfo, &env);
	spin_lock(&dv_l1_cache_lock);
	spin_lock(&dv_hdr_lock);
	state.policy_generation = dv_hdr_policy_generation;
	state.state_generation = dv_hdr_state_generation;
	state.session_cookie = frame->cookie;
	state.session_epoch = frame->epoch;
	state.frame_id = frame->frame_id;
	state.raw_dyn_mask = frame->raw_mask;
	state.transfer_characteristic = frame->transfer;
	policy = frame->mvc ? NULL : dv_hdr_policy_for_session(frame->cookie, frame->epoch);
	if (policy && applied->generation && applied->cookie == frame->cookie &&
	    applied->epoch == frame->epoch &&
	    (!applied->wire_token || link_ready) &&
	    applied->output_generation == dv_output_generation &&
	    (applied->mode == AMDV_TARGET_ORIGINAL ? !dolby_vision_on :
	     dv_core_output_generation == dv_output_generation &&
	     dv_core_output_mode == dv_hdr_engine_mode(applied) &&
	     dv_packet_output_generation == dv_output_generation &&
	     dv_hdr_route_same_wire(&dv_hdr_packet_route, applied))) {
		state.committed_vs10_mode = applied->mode;
		state.native_passthrough_active = applied->native && native_owner == applied->family;
		state.output_generation = dv_output_generation;
		if (dv_applied_out_meta.valid &&
		    dv_applied_out_meta.output_generation == dv_output_generation &&
		    dv_hdr_route_equal(applied, &cur_cp_frame.hdr_route))
			state.output_meta_seq = dv_applied_out_meta.meta_seq;
	}
	if (policy) {
		if (dv_hdr_snapshot_route_valid_locked(pending, policy))
			visible = pending;
		else if (state.committed_vs10_mode != AMDV_TARGET_PENDING &&
			 dv_hdr_snapshot_route_valid_locked(applied, policy))
			visible = applied;
		else if (frame->frame_id && env.timing_valid) {
			dv_hdr_resolve_snapshot_locked(frame, policy, &env, &resolved);
			visible = &resolved;
		}
	}
	if (visible) {
		state.selected_dyn_format = visible->family;
		state.effective_vs10_mode = visible->mode;
		if (visible == &resolved ||
		    state.committed_vs10_mode == AMDV_TARGET_PENDING ||
		    visible->action != applied->action ||
		    !dv_hdr_route_same_wire(visible, applied))
			state.pending_vs10_mode = visible->mode;
		state.available_actions_mask = visible->available;
		state.selected_action = visible->action;
		state.action_override = visible->override;
		state.fallback_reason = visible->fallback;
		state.priority1 = visible->priority1;
		state.priority2 = visible->priority2;
		state.hdr10plus_peak_source = visible->peak;
	} else if (policy) {
		const struct dv_hdr_route *prior = NULL;
		u8 present = dv_hdr_present_formats(frame->raw_mask | dv_hdr_known_mask,
						    &policy->config);

		/* Preserve action visibility across transient HDMI timing gaps. */
		if (frame->frame_id) {
			if (pending->generation && pending->cookie == frame->cookie &&
			    pending->epoch == frame->epoch &&
			    pending->transfer == frame->transfer &&
			    pending->present == present &&
			    pending->priority1 == policy->config.priority1 &&
			    pending->priority2 == policy->config.priority2)
				prior = pending;
			else if (applied->generation && applied->cookie == frame->cookie &&
				 applied->epoch == frame->epoch &&
				 applied->transfer == frame->transfer &&
				 applied->present == present &&
				 applied->priority1 == policy->config.priority1 &&
				 applied->priority2 == policy->config.priority2)
				prior = applied;
		}
		if (prior) {
			state.selected_dyn_format = prior->family;
			state.available_actions_mask = prior->available;
		}
		/* A policy change can precede both the next frame and the wire request. */
		state.action_override = policy->config.action_override;
		if (dv_hdr_snapshot_wire_pending_locked(&dv_hdr_wire_pending))
			state.pending_vs10_mode = dv_hdr_wire_pending.mode;
		else if (dv_hdr_snapshot_wire_pending_locked(&dv_hdr_wire_active))
			state.pending_vs10_mode = dv_hdr_wire_active.mode;
		else
			state.pending_vs10_mode = AMDV_TARGET_UNRESOLVED;
	}
	spin_unlock(&dv_hdr_lock);
	spin_unlock(&dv_l1_cache_lock);
	spin_unlock_irqrestore(&dv_output_lock, flags);

	return copy_to_user(argp, &state, sizeof(state)) ? -EFAULT : 0;
}

static long amdv_get_hdr_wire(void __user *argp)
{
	struct amdv_hdr_wire_request req = {};
	unsigned long flags;

	BUILD_BUG_ON(sizeof(req) != 24);
	spin_lock_irqsave(&dv_hdr_lock, flags);
	if (dv_hdr_wire_valid_locked(&dv_hdr_wire_pending))
		req = dv_hdr_wire_pending;
	else if (dv_hdr_wire_valid_locked(&dv_hdr_wire_active))
		req = dv_hdr_wire_active;
	spin_unlock_irqrestore(&dv_hdr_lock, flags);
	req.version = AMDV_HDR_WIRE_VERSION;
	return copy_to_user(argp, &req, sizeof(req)) ? -EFAULT : 0;
}

static long amdv_ack_hdr_wire(void __user *argp)
{
	struct amdv_hdr_wire_request req;
	struct amdv_hdr_wire_request *tracked;
	unsigned long flags;
	long ret = -ESTALE;

	if (copy_from_user(&req, argp, sizeof(req)))
		return -EFAULT;
	if (req.version != AMDV_HDR_WIRE_VERSION || !req.token ||
	    (req.flags != AMDV_HDR_WIRE_F_APPROVED && req.flags != AMDV_HDR_WIRE_F_REJECT &&
	     req.flags != AMDV_HDR_WIRE_F_REPLAY))
		return -EINVAL;

	spin_lock_irqsave(&dv_output_lock, flags);
	spin_lock(&dv_hdr_lock);
	tracked = req.token == dv_hdr_wire_pending.token ?
		&dv_hdr_wire_pending : &dv_hdr_wire_active;
	if (!tracked->token || req.token != tracked->token ||
	    req.session_cookie != tracked->session_cookie ||
	    req.session_epoch != tracked->session_epoch ||
	    req.policy_generation != tracked->policy_generation ||
	    !dv_hdr_wire_valid_locked(tracked) ||
	    req.mode != tracked->mode || req.family != tracked->family ||
	    req.transfer != tracked->transfer)
		goto out;

	if (req.flags == AMDV_HDR_WIRE_F_REPLAY) {
		if (tracked == &dv_hdr_wire_active &&
		    (tracked->flags & AMDV_HDR_WIRE_F_COMMITTED) &&
		    tracked->mode == AMDV_TARGET_ORIGINAL)
			ret = 0;
		goto out;
	}
	if (req.flags == AMDV_HDR_WIRE_F_REJECT) {
		dv_hdr_wire_deny(tracked, false);
		if (tracked == &dv_hdr_wire_active)
			dv_hdr_retire_active_wire_locked();
		else
			memset(tracked, 0, sizeof(*tracked));
	} else if (tracked == &dv_hdr_wire_pending) {
		if ((dv_hdr_wire_active.flags & AMDV_HDR_WIRE_F_COMMITTED) &&
		    dv_hdr_wire_valid_locked(&dv_hdr_wire_active))
			dv_hdr_wire_previous = dv_hdr_wire_active;
		dv_hdr_wire_active = *tracked;
		dv_hdr_wire_active.flags |= AMDV_HDR_WIRE_F_APPROVED;
		dv_hdr_wire_attempt = (struct dv_hdr_wire_attempt) { .token = tracked->token };
		memset(tracked, 0, sizeof(*tracked));
	}
	ret = 0;
out:
	spin_unlock(&dv_hdr_lock);
	spin_unlock_irqrestore(&dv_output_lock, flags);
	if (!ret && req.flags == AMDV_HDR_WIRE_F_REPLAY) {
		amvecm_reapply_hdr_route();
		return 0;
	}
	if (!ret)
		dolby_vision_set_toggle_flag(1);
	return ret;
}

static long amdv_get_l5_state(void __user *argp)
{
	struct amdv_l5_state_snapshot state = {};
	unsigned long flags;

	BUILD_BUG_ON(sizeof(state) != 56);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, flags) != 8);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, output_generation) != 12);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, sample_seq) != 16);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, session_cookie) != 20);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, session_epoch) != 24);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, src_width) != 28);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, src_l5) != 32);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, out_width) != 40);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, out_l5) != 44);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, origin) != 52);
	BUILD_BUG_ON(offsetof(struct amdv_l5_state_snapshot, reserved) != 53);
	BUILD_BUG_ON(AMDV_IOC_GET_L5_STATE != 0x80384406);

	spin_lock_irqsave(&dv_output_lock, flags);
	spin_lock(&dv_l1_cache_lock);
	dv_l5_snapshot_locked(&state);
	spin_unlock(&dv_l1_cache_lock);
	spin_unlock_irqrestore(&dv_output_lock, flags);

	return copy_to_user(argp, &state, sizeof(state)) ? -EFAULT : 0;
}

static long amdolby_vision_do_ioctl(unsigned int cmd, void __user *argp)
{
	struct amdv_output_meta_snapshot snap;
	struct dv_out_meta_state applied;
	unsigned long output_flags;
	bool active = false;

	BUILD_BUG_ON(sizeof(struct amdv_output_meta_snapshot) != 264);

	if (!argp)
		return -EINVAL;
	switch (cmd) {
	case AMDV_IOC_SET_HDR_POLICY:
		return amdv_set_hdr_policy(argp);
	case AMDV_IOC_GET_HDR_STATE:
		return amdv_get_hdr_state(argp);
	case AMDV_IOC_GET_HDR_WIRE:
		return amdv_get_hdr_wire(argp);
	case AMDV_IOC_ACK_HDR_WIRE:
		return amdv_ack_hdr_wire(argp);
	case AMDV_IOC_GET_L5_STATE:
		return amdv_get_l5_state(argp);
	case AMDV_IOC_GET_OUTPUT_META:
		break;
	default:
		return -ENOTTY;
	}

	memset(&snap, 0, sizeof(snap));
	memset(&applied, 0, sizeof(applied));
	snap.version = AMDV_OUTPUT_META_VERSION;
	snap.struct_size = sizeof(snap);

	spin_lock_irqsave(&dv_output_lock, output_flags);
	spin_lock(&dv_l1_cache_lock);
	if (dolby_vision_enable &&
	    dolby_vision_core1_on &&
	    dovi_setting_video_flag &&
	    dovi_setting.dst_format == FORMAT_DOVI &&
	    dv_is_ipt_mode(dolby_vision_mode) &&
	    dv_applied_out_meta.valid &&
	    dv_applied_out_meta.output_generation == dv_core_output_generation &&
	    dv_applied_out_meta.output_generation == dv_packet_output_generation &&
	    dv_applied_out_meta.output_generation == dv_output_generation &&
	    dv_applied_out_meta.output_mode == (u8)dolby_vision_mode &&
	    (!cur_cp_frame.hdr_route.generation ||
	     dv_hdr_route_equal(&cur_cp_frame.hdr_route, &dv_hdr_packet_route))) {
		applied = dv_applied_out_meta;
		active = true;
	}
	spin_unlock(&dv_l1_cache_lock);
	spin_unlock_irqrestore(&dv_output_lock, output_flags);

	if (active) {
		snap.flags |= AMDV_OUT_META_F_DV_ACTIVE;
		snap.output_generation = applied.output_generation;
		snap.meta_seq = applied.meta_seq;
		snap.session_id = applied.session_id;
		snap.frame_id = applied.frame_id;
		snap.source_kind = applied.source_kind;
		snap.output_mode = applied.output_mode;
		snap.l1_mode = applied.l1_mode;
		snap.video_width = applied.video_width;
		snap.video_height = applied.video_height;
		if (applied.lldv)
			snap.flags |= AMDV_OUT_META_F_LLDV;
		if (applied.tunnel)
			snap.flags |= AMDV_OUT_META_F_TUNNEL;
		if (applied.synth_active) {
			snap.flags |= AMDV_OUT_META_F_SYNTH_ACTIVE |
				      AMDV_OUT_META_F_HAS_L1 |
				      AMDV_OUT_META_F_HAS_L5 |
				      AMDV_OUT_META_F_HAS_L6 |
				      AMDV_OUT_META_F_HAS_SOURCE_PQ |
				      AMDV_OUT_META_F_HAS_L9;
			if (applied.rpu.scene_refresh)
				snap.flags |= AMDV_OUT_META_F_SCENE_REFRESH;
			snap.dv_profile = 8;
			snap.dv_bl_compat_id = applied.compat_id ?: 1;
			snap.cm_version = AMDV_CM_VERSION_40;
			snap.l9_primaries = applied.rpu.l9_primaries;
			snap.full_range = applied.rpu.full_range;
			snap.l1_min_pq = applied.rpu.min_pq;
			snap.l1_max_pq = applied.rpu.max_pq;
			snap.l1_avg_pq = applied.rpu.avg_pq;
			snap.source_min_pq = applied.rpu.source_min_pq;
			snap.source_max_pq = applied.rpu.source_max_pq;
			snap.l5_left_offset = applied.rpu.active_left;
			snap.l5_right_offset = applied.rpu.active_right;
			snap.l5_top_offset = applied.rpu.active_top;
			snap.l5_bottom_offset = applied.rpu.active_bottom;
			snap.l6_max_lum = applied.rpu.max_dml;
			snap.l6_min_lum = applied.rpu.min_dml;
			snap.l6_max_cll = applied.rpu.max_cll;
			snap.l6_max_fall = applied.rpu.max_fall;
			if (applied.rpu_rbsp_len > 0 &&
			    applied.rpu_rbsp_len <= AMDV_SYNTH_RPU_MAX_BYTES) {
				snap.flags |= AMDV_OUT_META_F_HAS_RPU_RBSP;
				snap.rpu_rbsp_len = applied.rpu_rbsp_len;
				memcpy(snap.rpu_rbsp, applied.rpu_rbsp,
				       applied.rpu_rbsp_len);
			}
		} else if (applied.legacy_vs10) {
			snap.flags |= AMDV_OUT_META_F_LEGACY_VS10;
		} else if (applied.synth_fallback) {
			snap.flags |= AMDV_OUT_META_F_SYNTH_FALLBACK;
		}
	}

	if (copy_to_user(argp, &snap, sizeof(snap)))
		return -EFAULT;

	return 0;
}

static long amdolby_vision_ioctl(struct file *file, unsigned int cmd,
				 unsigned long arg)
{
	(void)file;
	return amdolby_vision_do_ioctl(cmd, (void __user *)arg);
}

#ifdef CONFIG_COMPAT
static long amdolby_vision_compat_ioctl(struct file *file, unsigned int cmd,
					unsigned long arg)
{
	(void)file;
	return amdolby_vision_do_ioctl(cmd, compat_ptr(arg));
}
#endif

static const struct file_operations amdolby_vision_fops = {
	.owner          = THIS_MODULE,
	.open           = amdolby_vision_open,
	.read           = amdolby_vision_read,
	.release        = amdolby_vision_release,
	.poll           = amdolby_vision_poll,
	.unlocked_ioctl = amdolby_vision_ioctl,
#ifdef CONFIG_COMPAT
	.compat_ioctl   = amdolby_vision_compat_ioctl,
#endif
};

static ssize_t amdolby_vision_ko_info_show
		(struct class *cla,
		 struct class_attribute *attr, char *buf)
{
	if (ko_info)
		return sprintf(buf, "%s", ko_info);
	else
		return 0;
}

static const char *amdolby_vision_debug_usage_str = {
	"Usage:\n"
	"echo dolby_crc 0/1 > /sys/class/amdolby_vision/debug; dolby_crc insert or clr\n"
	"echo dolby_dma index(D) value(H) > /sys/class/amdolby_vision/debug; dolby dma table modify\n"
	"echo dv_efuse > /sys/class/amdolby_vision/debug; get dv efuse info\n"
	"echo dv_el > /sys/class/amdolby_vision/debug; get dv enhanced layer info\n"
	"echo debug_bypass_vpp_pq 0 > /sys/class/amdolby_vision/debug; not debug mode\n"
	"echo debug_bypass_vpp_pq 1 > /sys/class/amdolby_vision/debug; force disable vpp pq\n"
	"echo debug_bypass_vpp_pq 2 > /sys/class/amdolby_vision/debug; force enable vpp pq\n"
	"echo debug_bypass_vpp_pq 3 > /sys/class/amdolby_vision/debug; force do nothing\n"
	"echo bypass_all_vpp_pq 1 > /sys/class/amdolby_vision/debug; force bypass vpp pq in cert mode\n"
	"echo ko_info > /sys/class/amdolby_vision/debug; query ko info\n"
};

static ssize_t  amdolby_vision_debug_show
		(struct class *cla,
		 struct class_attribute *attr, char *buf)
{
	return sprintf(buf, "%s\n", amdolby_vision_debug_usage_str);
}

static ssize_t amdolby_vision_debug_store
		(struct class *cla,
		 struct class_attribute *attr,
		 const char *buf, size_t count)
{
	char *buf_orig, *parm[MAX_PARAM] = {NULL};
	long val = 0;

	if (!buf) return count;

	buf_orig = kstrdup(buf, GFP_KERNEL);
	if (!buf_orig)
		return count;
	parse_param_amdolby_vision(buf_orig, (char **)&parm);

	if (!strcmp(parm[0], "dolby_crc")) {

		if (kstrtoul(parm[1], 10, &val) < 0) {
			kfree(buf_orig);
			return -EINVAL;
		}

		if (val == 1)
			tv_dolby_vision_crc_clear(val);
		else
			tv_dolby_vision_insert_crc(true);

	} else if (!strcmp(parm[0], "dolby_dma")) {

		long tbl_id;
		long value;

		if (kstrtoul(parm[1], 10, &tbl_id) < 0) {
			kfree(buf_orig);
			return -EINVAL;
		}
		if (kstrtoul(parm[2], 16, &value) < 0) {
			kfree(buf_orig);
			return -EINVAL;
		}

		tv_dolby_vision_dma_table_modify((u32)tbl_id, (u64)value);

	} else if (!strcmp(parm[0], "dv_efuse")) {

		tv_dolby_vision_efuse_info();

	} else if (!strcmp(parm[0], "dv_el")) {

		tv_dolby_vision_el_info();

	} else if (!strcmp(parm[0], "enable_tunnel")) {

		if (kstrtoul(parm[1], 10, &val) < 0) {
			kfree(buf_orig);
			return -EINVAL;
		}

		enable_tunnel = val;
		if (debug_dolby & 2) pr_info("enable_tunnel %d\n", enable_tunnel);
		if (is_meson_sc2()) {
			/* for vdin1 loop back, 444,12bit->422,12bit->444,8bit */
			if (enable_tunnel) {
				if (vpp_data_422T0444_backup == 0) {
					vpp_data_422T0444_backup = VSYNC_RD_DV_REG(VPU_422T0444_CTRL1);
					if (debug_dolby & 2) pr_dolby_dbg("vpp_data_422T0444_backup %x\n", vpp_data_422T0444_backup);
				}
				/* go_field_en and go_line_en bit 24 25 =1 */
				VSYNC_WR_DV_REG(VPU_422T0444_CTRL1, 0x07c0ba14);
			} else {
				if (vpp_data_422T0444_backup != 0)
					VSYNC_WR_DV_REG(VPU_422T0444_CTRL1, vpp_data_422T0444_backup);
			}
		}

	} else if (!strcmp(parm[0], "debug_bypass_vpp_pq")) {

		if (kstrtoul(parm[1], 10, &val) < 0) {
			kfree(buf_orig);
			return -EINVAL;
		}

		debug_bypass_vpp_pq = val;
		if (debug_dolby & 2) pr_info("set debug_bypass_vpp_pq %d\n", debug_bypass_vpp_pq);

	} else if (!strcmp(parm[0], "force_cert_bypass_vpp_pq")) {

		if (kstrtoul(parm[1], 10, &val) < 0) {
			kfree(buf_orig);
			return -EINVAL;
		}

		if (val == 0)
			bypass_all_vpp_pq = 0;
		else
			bypass_all_vpp_pq = 1;
		if (debug_dolby & 2) pr_info("set bypass_all_vpp_pq %d\n", bypass_all_vpp_pq);

	} else if (!strcmp(parm[0], "enable_fel")) {

		if (kstrtoul(parm[1], 10, &val) < 0) {
			kfree(buf_orig);
			return -EINVAL;
		}

		enable_fel = val;
		if (debug_dolby & 2) pr_info("enable_fel %d\n", enable_fel);

	} else if (!strcmp(parm[0], "ko_info")) {

		if (ko_info) pr_info("ko info: %s\n", ko_info);

	} else {

		pr_info("unsupport cmd\n");

	}

	kfree(buf_orig);
	return count;
}

static bool is_recovery_mode(void)
{
	struct file *filp1 = NULL;
	struct file *filp2 = NULL;
	bool  file1_exist = false;
	bool  file2_exist = false;
	const char *recovery_file1 = "/system/bin/recovery";
	const char *recovery_file2 = "/sbin/recovery";

	filp1 = filp_open(recovery_file1, O_RDONLY, 0444);
	if (IS_ERR(filp1)) {
		filp2 = filp_open(recovery_file2, O_RDONLY, 0444);
		if (IS_ERR(filp2)) {
			pr_info("[%s] no file: |%s|%s|\n",
				__func__, recovery_file1, recovery_file2);
		} else {
			file2_exist = true;
			filp_close(filp2, NULL);
		}
	} else {
		file1_exist = true;
		filp_close(filp1, NULL);
	}

	return (file1_exist || file2_exist);
}

unsigned int dolby_vision_check_enable(void)
{
	int uboot_dv_mode = 0;
	int uboot_dv_source_led_yuv = 0;
	int uboot_dv_source_led_rgb = 0;
	int uboot_dv_sink_led = 0;

	const struct vinfo_s *vinfo = get_current_vinfo();

	if ((READ_VPP_DV_REG(DOLBY_CORE3_DIAG_CTRL) & 0xff) == 0x20) {
		/*LL YUV422 mode*/
		uboot_dv_mode = DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL;
		uboot_dv_source_led_yuv = 1;
	} else if ((READ_VPP_DV_REG(DOLBY_CORE3_DIAG_CTRL) & 0xff) == 0x3) {
		/*LL RGB444 mode*/
		uboot_dv_mode = DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL;
		uboot_dv_source_led_rgb = 1;
	} else {
		if (READ_VPP_DV_REG(DOLBY_CORE3_REG_START + 1) == 2) {
			/*HDR10 mode*/
			uboot_dv_mode = DOLBY_VISION_OUTPUT_MODE_HDR10;
		} else if (READ_VPP_DV_REG(DOLBY_CORE3_REG_START + 1) == 4) {
			/*SDR mode*/
			uboot_dv_mode = DOLBY_VISION_OUTPUT_MODE_SDR8;
		} else {
			/*STANDARD RGB444 mode*/
			uboot_dv_mode = DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL;
			uboot_dv_sink_led = 1;
		}
	}

	/*check if dovi enable in uboot*/
	if (is_meson_box2()) {
		if (dolby_vision_on_in_uboot) {
			if (is_recovery_mode()) {/*recovery mode*/
				dolby_vision_on = true;
				if (uboot_dv_source_led_yuv || uboot_dv_sink_led) {
					#ifdef CONFIG_AMLOGIC_HDMITX
					if (uboot_dv_source_led_yuv)
						setup_attr("422,12bit");
					else
						setup_attr("444,8bit");
					#endif
				}

				if (vinfo && vinfo->vout_device && vinfo->vout_device->fresh_tx_vsif_pkt)
					vinfo->vout_device->fresh_tx_vsif_pkt(0, 0, NULL, true);

				enable_dolby_vision(0);
				dolby_vision_on_in_uboot = 0;
			} else {
				dolby_vision_enable = 1;
				if ((uboot_dv_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL) &&
				    (uboot_dv_source_led_yuv == 1)) {
					/*LL YUV422 mode*/
					dolby_vision_mode = uboot_dv_mode;
					dolby_vision_status = DV_PROCESS;
					dolby_vision_ll_policy = DOLBY_VISION_LL_YUV422;
					last_dst_format = FORMAT_DOVI;
					if (debug_dolby & 2) pr_info("dovi enable in uboot and mode is LL 422\n");
				} else if ((uboot_dv_mode == DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL) &&
				           (uboot_dv_source_led_rgb == 1)) {
					/*LL RGB444 mode*/
					dolby_vision_mode = uboot_dv_mode;
					dolby_vision_status = DV_PROCESS;
					dolby_vision_ll_policy = DOLBY_VISION_LL_RGB444;
					last_dst_format = FORMAT_DOVI;
					if (debug_dolby & 2) pr_info("dovi enable in uboot and mode is LL RGB\n");
				} else {
					if (uboot_dv_mode == DOLBY_VISION_OUTPUT_MODE_HDR10) {
						/*HDR10 mode*/
						dolby_vision_hdr10_policy |= HDR_BY_DV_F_SINK;
						dolby_vision_mode = uboot_dv_mode;
						dolby_vision_status = HDR_PROCESS;
						if (debug_dolby & 2) pr_info("dovi enable in uboot and mode is HDR10\n");
						last_dst_format = FORMAT_HDR10;
					} else if (uboot_dv_mode == DOLBY_VISION_OUTPUT_MODE_SDR8) {
						/*SDR mode*/
						dolby_vision_mode = uboot_dv_mode;
						dolby_vision_status = SDR_PROCESS;
						if (debug_dolby & 2) pr_info("dovi enable in uboot and mode is SDR\n");
						last_dst_format = FORMAT_SDR;
					} else {
						/*STANDARD RGB444 mode*/
						dolby_vision_mode = uboot_dv_mode;
						dolby_vision_status = DV_PROCESS;
						dolby_vision_ll_policy = DOLBY_VISION_LL_DISABLE;
						last_dst_format = FORMAT_DOVI;
						if (debug_dolby & 2) pr_info("dovi enable in uboot and mode is DV ST\n");
					}
				}
				dolby_vision_target_mode = dolby_vision_mode;
			}
		} else {
				/* core1a */
				dv_mem_power_off(VPU_DOLBY1A);
				dv_mem_power_off(VPU_PRIME_DOLBY_RAM);
				VSYNC_WR_DV_REG(DOLBY_CORE1_CLKGATE_CTRL, 0x55555455);
				/* core2 */
				dv_mem_power_off(VPU_DOLBY2);
				VSYNC_WR_DV_REG(DOLBY_CORE2A_CLKGATE_CTRL, 0x55555555);
				/* core3 */
				dv_mem_power_off(VPU_DOLBY_CORE3);
				VSYNC_WR_DV_REG(DOLBY_CORE3_CLKGATE_CTRL, 0x55555555);
				if (debug_dolby & 2) pr_info("g12 dovi disable in uboot\n");
			}
	} else if (is_meson_tm2()) {
		if (!dolby_vision_on_in_uboot) {
			/* core1a */
			dv_mem_power_off(VPU_DOLBY1A);
			dv_mem_power_off(VPU_PRIME_DOLBY_RAM);
			VSYNC_WR_DV_REG(DOLBY_CORE1_CLKGATE_CTRL, 0x55555455);
			/* core1b */
			dv_mem_power_off(VPU_DOLBY1B);
			VSYNC_WR_DV_REG(DOLBY_CORE1_1_CLKGATE_CTRL, 0x55555455);
			/* core2 */
			dv_mem_power_off(VPU_DOLBY2);
			VSYNC_WR_DV_REG(DOLBY_CORE2A_CLKGATE_CTRL, 0x55555555);
			/* core3 */
			dv_mem_power_off(VPU_DOLBY_CORE3);
			VSYNC_WR_DV_REG(DOLBY_CORE3_CLKGATE_CTRL, 0x55555555);
			/* tv core */
			VSYNC_WR_DV_REG(DOLBY_TV_AXI2DMA_CTRL0, 0x01000042);
			VSYNC_WR_DV_REG_BITS(DOLBY_TV_SWAP_CTRL7, 0xf, 4, 4);
			dv_mem_power_off(VPU_DOLBY0);
			VSYNC_WR_DV_REG(DOLBY_TV_CLKGATE_CTRL, 0x55555555);
			if (debug_dolby & 2) pr_info("tm2 dovi disable in uboot\n");
		}
	}
	return 0;
}

static ssize_t amdolby_vision_dv_mode_show(struct class *cla,
			struct class_attribute *attr, char *buf)
{
	pr_info("usage: echo mode > /sys/class/amdolby_vision/dv_mode\n");
	pr_info("\tIPT        %d\n", DOLBY_VISION_OUTPUT_MODE_IPT);
	pr_info("\tIPT_TUNNEL %d\n", DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL);
	pr_info("\tHDR10      %d\n", DOLBY_VISION_OUTPUT_MODE_HDR10);
	pr_info("\tSDR10      %d\n", DOLBY_VISION_OUTPUT_MODE_SDR10);
	pr_info("\tSDR8       %d\n", DOLBY_VISION_OUTPUT_MODE_SDR8);
	pr_info("\tBYPASS     %d\n", DOLBY_VISION_OUTPUT_MODE_BYPASS);

	if (is_dolby_vision_enable())
		pr_info("current dv_mode = %s\n", dv_mode_str[dolby_vision_mode]);
	else
		pr_info("current dv_mode = off\n");

	return 0;
}

static ssize_t amdolby_vision_dv_mode_store
		(struct class *cla,
		 struct class_attribute *attr,
		 const char *buf, size_t count)
{
	size_t r;
	int val;

	r = kstrtoint(buf, 0, &val);
	if (r != 0) return -EINVAL;

	if (val >= 0 && val < 6)
		set_dolby_vision_mode(val);
	else if (val & 0x200)
		dolby_vision_dump_struct();
	else if (val & 0x70)
		dolby_vision_dump_setting(val);

	return count;
}

static void parse_param(char *buf_orig, char **parm)
{
	char *ps, *token;
	unsigned int n = 0;
	char delim1[3] = " ";
	char delim2[2] = "\n";

	ps = buf_orig;
	strcat(delim1, delim2);
	while (1) {
		token = strsep(&ps, delim1);
		if (!token) break;
		if (*token == '\0') continue;
		parm[n++] = token;
		if (n >= MAX_PARAM)
			break;
	}
	while (n < MAX_PARAM)
		parm[n++] = "";
}

static ssize_t amdolby_vision_reg_store
		(struct class *cla,
		 struct class_attribute *attr,
		 const char *buf, size_t count)
{
	char *buf_orig, *parm[MAX_PARAM] = {NULL};
	long val = 0;
	unsigned int reg_addr, reg_val;

	if (!buf) return count;

	buf_orig = kstrdup(buf, GFP_KERNEL);
	if (!buf_orig)
		return count;
	parse_param(buf_orig, (char **)&parm);

	if (!strcmp(parm[0], "rv"))
	{
		if (kstrtoul(parm[1], 16, &val) < 0) {
			kfree(buf_orig);
			buf_orig =  NULL;
			return -EINVAL;
		}
		reg_addr = val;
		reg_val = READ_VPP_DV_REG(reg_addr);
		if (debug_dolby & 2) pr_info("reg[0x%04x]=0x%08x\n", reg_addr, reg_val);
	}
	else if (!strcmp(parm[0], "wv"))
	{
		if (kstrtoul(parm[1], 16, &val) < 0) {
			kfree(buf_orig);
			buf_orig =  NULL;
			return -EINVAL;
		}
		reg_addr = val;
		if (kstrtoul(parm[2], 16, &val) < 0) {
			kfree(buf_orig);
			buf_orig =  NULL;
			return -EINVAL;
		}
		reg_val = val;
		WRITE_VPP_DV_REG(reg_addr, reg_val);
	}
	kfree(buf_orig);
	buf_orig =	NULL;

	return count;
}

static ssize_t amdolby_vision_core1_switch_show
		(struct class *cla,
		 struct class_attribute *attr, char *buf)
{
	return snprintf(buf, 40, "%d\n", core1_switch);
}

static ssize_t amdolby_vision_core1_switch_store
		(struct class *cla,
		 struct class_attribute *attr,
		 const char *buf, size_t count)
{
	size_t r;
	u32 reg = 0, mask = 0xfaa1f00, set = 0;

	r = kstrtoint(buf, 0, &core1_switch);
	if (r != 0) return -EINVAL;

	if (is_meson_tm2_stbmode()) {
		reg = VSYNC_RD_DV_REG(DOLBY_PATH_CTRL);
		switch (core1_switch) {
		case NO_SWITCH:
			reg &= ~mask;
			set = reg | 0x0c880c00;
			VSYNC_WR_DV_REG(DOLBY_PATH_CTRL, set);
			break;
		case SWITCH_BEFORE_DVCORE_1:
			reg &= ~mask;
			set = reg | 0x0c881c00;
			VSYNC_WR_DV_REG(DOLBY_PATH_CTRL, set);
			break;
		case SWITCH_BEFORE_DVCORE_2:
			reg &= ~mask;
			set = reg | 0x0c820300;
			VSYNC_WR_DV_REG(DOLBY_PATH_CTRL, set);
			break;
		case SWITCH_AFTER_DVCORE:
			reg &= ~mask;
			set = reg | 0x03280c00;
			VSYNC_WR_DV_REG(DOLBY_PATH_CTRL, set);
			break;
		}
	}
	return count;
}

static ssize_t amdolby_vision_core3_switch_show
		(struct class *cla,
		 struct class_attribute *attr, char *buf)
{
	return snprintf(buf, 40, "%d\n", core3_switch);
}

static ssize_t amdolby_vision_dv_support_info_show
	(struct class *cla,
	 struct class_attribute *attr, char *buf)
{
	pr_dolby_dbg("show dv capability %d\n", support_info);
	return snprintf(buf, 40, "%d\n", support_info);
}

static ssize_t amdolby_vision_core3_switch_store
		(struct class *cla,
		 struct class_attribute *attr,
		 const char *buf, size_t count)
{
	size_t r;

	r = kstrtoint(buf, 0, &core3_switch);
	if (r != 0) return -EINVAL;

	if (is_meson_tm2_stbmode()) {
		switch (core3_switch) {
		case CORE3_AFTER_WM:
			VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 0, 24, 2);
			break;
		case CORE3_AFTER_OSD1_HDR:
			VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 1, 24, 2);
			break;
		case CORE3_AFTER_VD2_HDR:
			VSYNC_WR_DV_REG_BITS(VPP_DOLBY_CTRL, 2, 24, 2);
			break;
		}
	}
	return count;
}

static ssize_t dv_video_on_show
		(struct class *cla,
		 struct class_attribute *attr,
		 char *buf)
{
	ssize_t len = 0;

	len += sprintf(buf + len, "%d\n", is_dolby_vision_video_on());
	return len;
}

static struct class_attribute amdolby_vision_class_attrs[] = {
	__ATTR(ko_info, 0444,
	amdolby_vision_ko_info_show, NULL),
	__ATTR(debug, 0644,
	amdolby_vision_debug_show, amdolby_vision_debug_store),
	__ATTR(dv_mode, 0644,
	amdolby_vision_dv_mode_show, amdolby_vision_dv_mode_store),
	__ATTR(dv_reg, 0220,
	NULL, amdolby_vision_reg_store),
	__ATTR(core1_switch, 0644,
	amdolby_vision_core1_switch_show, amdolby_vision_core1_switch_store),
	__ATTR(core3_switch, 0644,
	amdolby_vision_core3_switch_show, amdolby_vision_core3_switch_store),
	__ATTR(support_info, 0444,
	       amdolby_vision_dv_support_info_show, NULL),
	__ATTR(dv_video_on, 0444,
	       dv_video_on_show, NULL),
	__ATTR_NULL
};

static struct dv_device_data_s dolby_vision_gxm = {
	.cpu_id = _CPU_MAJOR_ID_GXM,
};

static struct dv_device_data_s dolby_vision_txlx = {
	.cpu_id = _CPU_MAJOR_ID_TXLX,
};

static struct dv_device_data_s dolby_vision_g12 = {
	.cpu_id = _CPU_MAJOR_ID_G12,
};

static struct dv_device_data_s dolby_vision_tm2 = {
	.cpu_id = _CPU_MAJOR_ID_TM2,
};

static struct dv_device_data_s dolby_vision_tm2_revb = {
	.cpu_id = _CPU_MAJOR_ID_TM2_REVB,
};

static struct dv_device_data_s dolby_vision_sc2 = {
	.cpu_id = _CPU_MAJOR_ID_SC2,
};

static const struct of_device_id amlogic_dolby_vision_match[] = {
	{
		.compatible = "amlogic, dolby_vision_gxm",
		.data = &dolby_vision_gxm,
	},
	{
		.compatible = "amlogic, dolby_vision_txlx",
		.data = &dolby_vision_txlx,
	},
	{
		.compatible = "amlogic, dolby_vision_g12a",
		.data = &dolby_vision_g12,
	},
	{
		.compatible = "amlogic, dolby_vision_g12b",
		.data = &dolby_vision_g12,
	},
	{
		.compatible = "amlogic, dolby_vision_sm1",
		.data = &dolby_vision_g12,
	},
	{
		.compatible = "amlogic, dolby_vision_tm2",
		.data = &dolby_vision_tm2,
	},
	{
		.compatible = "amlogic, dolby_vision_tm2_revb",
		.data = &dolby_vision_tm2_revb,
	},
	{
		.compatible = "amlogic, dolby_vision_sc2",
		.data = &dolby_vision_sc2,
	},
	{},
};

static int amdolby_vision_probe(struct platform_device *pdev)
{
	int ret = 0;
	int i = 0;
	struct amdolby_vision_dev_s *devp = &amdolby_vision_dev;
	unsigned int val;

	pr_info("\n amdolby_vision probe start & ver: %s\n", DRIVER_VER);
	if (pdev->dev.of_node) {
		const struct of_device_id *match;
		struct dv_device_data_s *dv_meson;
		struct device_node *of_node = pdev->dev.of_node;

		match = of_match_node(amlogic_dolby_vision_match, of_node);
		if (match) {
			dv_meson = (struct dv_device_data_s *)match->data;
			if (dv_meson) {
				memcpy(&dv_meson_dev, dv_meson, sizeof(struct dv_device_data_s));
			} else {
				pr_err("%s data NOT match\n", __func__);
				dolby_vision_probe_ok = 0;
				return -ENODEV;
			}
		} else {
			pr_err("%s NOT match\n", __func__);
			dolby_vision_probe_ok = 0;
			return -ENODEV;
		}
		ret = of_property_read_u32(of_node, "tv_mode", &val);
		if (ret)
			pr_info("Can't find tv_mode.\n");
		else
		{
			if (!!val) {
 				pr_err("%s tv_mode not supported\n", __func__);
				dolby_vision_probe_ok = 0;
				return -ENODEV;
			}
		}
	}
	pr_info("\n cpu_id=%d\n", dv_meson_dev.cpu_id);
	memset(devp, 0, (sizeof(struct amdolby_vision_dev_s)));

	ret = alloc_chrdev_region(&devp->devno, 0, 1, AMDOLBY_VISION_NAME);
	if (ret < 0) goto fail_alloc_region;

	devp->clsp = class_create(THIS_MODULE, AMDOLBY_VISION_CLASS_NAME);
	if (IS_ERR(devp->clsp)) {
		ret = PTR_ERR(devp->clsp);
		goto fail_create_class;
	}

	for (i = 0;  amdolby_vision_class_attrs[i].attr.name; i++) {
		if (class_create_file(devp->clsp, &amdolby_vision_class_attrs[i]) < 0)
			goto fail_class_create_file;
	}

	cdev_init(&devp->cdev, &amdolby_vision_fops);
	devp->cdev.owner = THIS_MODULE;
	ret = cdev_add(&devp->cdev, devp->devno, 1);
	if (ret) goto fail_add_cdev;

	devp->dev = device_create(devp->clsp, NULL, devp->devno, NULL, AMDOLBY_VISION_NAME);
	if (IS_ERR(devp->dev)) {
		ret = PTR_ERR(devp->dev);
		goto fail_create_device;
	}

	dolby_vision_addr();
	dolby_vision_init_receiver(pdev);
	init_waitqueue_head(&devp->dv_queue);
	pr_info("%s: ok\n", __func__);
	dolby_vision_check_enable();
	dolby_vision_probe_ok = 1;

	return 0;

fail_create_device:
	pr_info("[amdolby_vision.] : amdolby_vision device create error.\n");
	cdev_del(&devp->cdev);
fail_add_cdev:
	pr_info("[amdolby_vision.] : amdolby_vision add device error.\n");
fail_class_create_file:
	pr_info("[amdolby_vision.] : amdolby_vision class create file error.\n");
	for (i = 0; amdolby_vision_class_attrs[i].attr.name; i++) {
		class_remove_file(devp->clsp,
		&amdolby_vision_class_attrs[i]);
	}
	class_destroy(devp->clsp);
fail_create_class:
	pr_info("[amdolby_vision.] : amdolby_vision class create error.\n");
	unregister_chrdev_region(devp->devno, 1);
fail_alloc_region:
	pr_info("[amdolby_vision.] : amdolby_vision alloc error.\n");
	pr_info("[amdolby_vision.] : amdolby_vision_init.\n");
	dolby_vision_probe_ok = 0;

	return ret;
}

static int __exit amdolby_vision_remove(struct platform_device *pdev)
{
	struct amdolby_vision_dev_s *devp = &amdolby_vision_dev;
	int i;

	for (i = 0; i < 2; i++) {
		if (md_buf[i]) {
			vfree(md_buf[i]);
			md_buf[i] = NULL;
		}
		if (comp_buf[i]) {
			vfree(comp_buf[i]);
			comp_buf[i] = NULL;
		}
		if (drop_md_buf[i]) {
			vfree(drop_md_buf[i]);
			drop_md_buf[i] = NULL;
		}
		if (drop_comp_buf[i]) {
			vfree(drop_comp_buf[i]);
			drop_comp_buf[i] = NULL;
		}
	}
	if (synth_snap_md_buf) {
		vfree(synth_snap_md_buf);
		synth_snap_md_buf = NULL;
	}
	if (synth_snap_comp_buf) {
		vfree(synth_snap_comp_buf);
		synth_snap_comp_buf = NULL;
	}

	device_destroy(devp->clsp, devp->devno);
	cdev_del(&devp->cdev);
	class_destroy(devp->clsp);
	unregister_chrdev_region(devp->devno, 1);
	pr_info("[ amdolby_vision.] :  amdolby_vision_exit.\n");
	return 0;
}

static struct platform_driver aml_amdolby_vision_driver = {
	.driver = {
		.owner = THIS_MODULE,
		.name = "aml_amdolby_vision_driver",
		.of_match_table = amlogic_dolby_vision_match,
	},
	.probe = amdolby_vision_probe,
	.remove = __exit_p(amdolby_vision_remove),
};

static int __init get_dolby_uboot_status(char *str)
{
	char uboot_dolby_status[DV_NAME_LEN_MAX] = {0};

	snprintf(uboot_dolby_status, DV_NAME_LEN_MAX, "%s", str);
	pr_info("get_dolby_on: %s\n", uboot_dolby_status);

	if (!strcmp(uboot_dolby_status, "1")) {
		dolby_vision_on_in_uboot = 1;
		dolby_vision_enable = 1;
	}
	return 0;
}

__setup("dolby_vision_on=", get_dolby_uboot_status);

static int __init amdolby_vision_init(void)
{
	pr_info("%s:module init\n", __func__);

	if (platform_driver_register(&aml_amdolby_vision_driver)) {
		pr_err("failed to register amdolby_vision module\n");
		return -ENODEV;
	}
	return 0;
}

static void __exit amdolby_vision_exit(void)
{
	pr_info("%s:module exit\n", __func__);
	platform_driver_unregister(&aml_amdolby_vision_driver);
}

module_init(amdolby_vision_init);
module_exit(amdolby_vision_exit);

MODULE_DESCRIPTION("AMLOGIC amdolby_vision driver");
MODULE_LICENSE("GPL");
