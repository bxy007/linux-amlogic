/* SPDX-License-Identifier: GPL-2.0 WITH Linux-syscall-note */
#ifndef _UAPI_AMLOGIC_AMDOLBY_VISION_UAPI_H
#define _UAPI_AMLOGIC_AMDOLBY_VISION_UAPI_H

#include <linux/types.h>
#include <linux/ioctl.h>

#define AMDV_IOC_MAGIC 'D'

#define AMDV_OUTPUT_META_VERSION 1U
#define AMDV_SYNTH_RPU_MAX_BYTES 192U

/* struct amdv_output_meta_snapshot.flags */
#define AMDV_OUT_META_F_DV_ACTIVE      (1U << 0)
#define AMDV_OUT_META_F_SYNTH_ACTIVE   (1U << 1)
#define AMDV_OUT_META_F_LEGACY_VS10    (1U << 2)
#define AMDV_OUT_META_F_SYNTH_FALLBACK (1U << 3)
#define AMDV_OUT_META_F_HAS_L1         (1U << 4)
#define AMDV_OUT_META_F_HAS_L5         (1U << 5)
#define AMDV_OUT_META_F_HAS_L6         (1U << 6)
#define AMDV_OUT_META_F_HAS_SOURCE_PQ  (1U << 7)
#define AMDV_OUT_META_F_HAS_L9         (1U << 8)
#define AMDV_OUT_META_F_LLDV           (1U << 9)
#define AMDV_OUT_META_F_TUNNEL         (1U << 10)
#define AMDV_OUT_META_F_SCENE_REFRESH  (1U << 11)
#define AMDV_OUT_META_F_HAS_RPU_RBSP   (1U << 12)

enum amdv_meta_source_kind {
	AMDV_META_SRC_NONE              = 0,
	AMDV_META_SRC_NATIVE_DV         = 1,
	AMDV_META_SRC_HDR10_SYNTH       = 2,
	AMDV_META_SRC_HDR10_LEGACY_VS10 = 3,
	AMDV_META_SRC_HDR10PLUS_VS10    = 4,
	AMDV_META_SRC_VIVID_VS10        = 5,
	AMDV_META_SRC_VIVID_PQ_VS10     = 5,
	AMDV_META_SRC_SDR_VS10          = 6,
	AMDV_META_SRC_HLG_VS10          = 7,
	AMDV_META_SRC_VIVID_HLG_VS10    = 8,
};

#define AMDV_HDR_POLICY_VERSION 1U

enum amdv_dyn_hdr_format {
	AMDV_DYN_FMT_NONE      = 0,
	AMDV_DYN_FMT_DOVI      = 1,
	AMDV_DYN_FMT_HDR10PLUS = 2,
	AMDV_DYN_FMT_VIVID     = 3,
};

#define AMDV_DYN_MASK_DOVI      (1U << 0)
#define AMDV_DYN_MASK_HDR10PLUS (1U << 1)
#define AMDV_DYN_MASK_VIVID     (1U << 2)

enum amdv_vs10_action_override {
	AMDV_VS10_OVERRIDE_NONE     = 0,
	AMDV_VS10_OVERRIDE_ORIGINAL = 1,
	AMDV_VS10_OVERRIDE_SDR      = 2,
	AMDV_VS10_OVERRIDE_HDR10    = 3,
	AMDV_VS10_OVERRIDE_DV       = 4,
};

/* Saved targets and *_vs10_mode in amdv_hdr_state_snapshot. */
enum amdv_hdr_target {
	AMDV_TARGET_IPT       = 0,
	AMDV_TARGET_DV        = 1,
	AMDV_TARGET_HDR10     = 2,
	AMDV_TARGET_SDR10     = 3,
	AMDV_TARGET_SDR8      = 4,
	AMDV_TARGET_ORIGINAL  = 5,
	/* pending_vs10_mode only: a managed route is waiting for resolution. */
	AMDV_TARGET_UNRESOLVED = 254,
	/* No pending route in pending_vs10_mode, no route in the other modes. */
	AMDV_TARGET_PENDING   = 255,
};

/* Special VS10 target value for Vivid PQ/HLG migrated from legacy hdrvivid.convert=Off:
 * prefer native Vivid RX when supported by the sink, otherwise follow base HDR target
 * (vs10.hdr10 for PQ Vivid, vs10.hdrhlg for HLG Vivid).
 */
#define AMDV_VIVID_TARGET_FOLLOW_BASE 6U

/* Ignore this dynamic format when selecting the frame's output route. */
#define AMDV_DYN_TARGET_DISCARD_METADATA 7U

/* struct amdv_hdr_policy_config.flags */
#define AMDV_POLICY_F_UPDATE_TARGETS  (1U << 0)
#define AMDV_POLICY_F_UPDATE_PRIORITY (1U << 1)
#define AMDV_POLICY_F_UPDATE_PEAK_SRC (1U << 2)
#define AMDV_POLICY_F_UPDATE_OVERRIDE (1U << 3)
#define AMDV_POLICY_F_UPDATE_RX_CAPS  (1U << 4)
#define AMDV_POLICY_F_UPDATE_L1_MODE  (1U << 5)
#define AMDV_POLICY_F_RELEASE         (1U << 6)
/* Require acknowledgement of the transport plan before changing routes. */
#define AMDV_POLICY_F_PREPARE_WIRE    (1U << 7)
#define AMDV_POLICY_F_UPDATE_SOURCE  (1U << 8)
#define AMDV_POLICY_F_UPDATE_VP_AUTO (1U << 9)

/* VP paths eligible for the current source and display profiles. */
#define AMDV_VP_AUTO_LLDV       (1U << 0)
#define AMDV_VP_AUTO_HDR10_VP1  (1U << 1)
#define AMDV_VP_AUTO_HDR10_VP2  (1U << 2)

/* struct amdv_hdr_policy_config.rx_caps */
#define AMDV_RX_CAP_DV_STD    (1U << 0)
#define AMDV_RX_CAP_DV_LL     (1U << 1)
#define AMDV_RX_CAP_HDR_PQ    (1U << 2)
#define AMDV_RX_CAP_HLG       (1U << 3)
#define AMDV_RX_CAP_HDR10PLUS (1U << 4)
#define AMDV_RX_CAP_VIVID     (1U << 5)

struct amdv_hdr_policy_config {
	__u32 version;
	__u32 flags;
	__u32 session_cookie;
	/* Zero follows the decoder across seeks. Otherwise match this epoch. */
	__u32 session_epoch;
	__u8  target_sdr8;
	__u8  target_sdr10;
	__u8  target_hdr10;
	__u8  target_hdr10plus;
	__u8  target_hlg;
	__u8  target_dv;
	__u8  target_vivid_pq;
	__u8  target_vivid_hlg;
	__u8  priority1;
	__u8  priority2;
	__u8  hdr10plus_peak_source;
	__u8  action_override;
	__u8  rx_caps;
	__u8  hdr10_dynamic_l1;
	__u8  source_formats;
	__u8  vp_auto;
};

enum amdv_fallback_reason {
	AMDV_FB_NONE                   = 0,
	AMDV_FB_STATIC_HDR10_NO_RX     = 1,
	AMDV_FB_STATIC_HLG_NO_RX       = 2,
	AMDV_FB_P84_UNSUPPORTED_BLOB   = 3,
	AMDV_FB_METADATA_PARSE_ERR     = 4,
	AMDV_FB_ORIGINAL_UNAVAILABLE   = 5,
	AMDV_FB_OUTPUT_UNAVAILABLE     = 6,
	AMDV_FB_VP_AUTO_UNAVAILABLE    = 7,
};

/* struct amdv_hdr_state_snapshot.available_actions_mask */
#define AMDV_ACTION_MASK_ORIGINAL (1U << 0)
#define AMDV_ACTION_MASK_SDR      (1U << 1)
#define AMDV_ACTION_MASK_HDR10    (1U << 2)
#define AMDV_ACTION_MASK_DV       (1U << 3)

/* struct amdv_hdr_state_snapshot.policy_caps */
#define AMDV_HDR_POLICY_CAP_DISCARD_METADATA (1U << 0)
#define AMDV_HDR_POLICY_CAP_VP_AUTO          (1U << 1)
#define AMDV_HDR_POLICY_CAP_WIRE_STAGE       (1U << 2)

struct amdv_hdr_state_snapshot {
	__u32 version;
	__u32 struct_size;
	__u32 policy_generation;
	__u32 state_generation;
	__u32 session_cookie;
	__u32 session_epoch;
	__aligned_u64 frame_id;
	__u32 output_generation;
	__u32 output_meta_seq;
	__u8  raw_dyn_mask;
	__u8  transfer_characteristic;
	__u8  selected_dyn_format;
	__u8  effective_vs10_mode;
	__u8  pending_vs10_mode;
	__u8  committed_vs10_mode;
	__u8  available_actions_mask;
	__u8  selected_action;
	__u8  action_override;
	__u8  fallback_reason;
	__u8  native_passthrough_active;
	__u8  priority1;
	__u8  priority2;
	__u8  hdr10plus_peak_source;
	__u16 policy_caps;
};

#define AMDV_HDR_WIRE_VERSION 1U
#define AMDV_HDR_WIRE_F_HDR10PLUS (1U << 0)
#define AMDV_HDR_WIRE_F_APPROVED  (1U << 1)
#define AMDV_HDR_WIRE_F_COMMITTED (1U << 2)
#define AMDV_HDR_WIRE_F_REJECT    (1U << 3)
/* Kodi completed a modeset. Re-emit native packets for the held frame. */
#define AMDV_HDR_WIRE_F_REPLAY    (1U << 4)
/* Request mode describes HDMI signaling. VP1/2 use IPT internally. */
#define AMDV_HDR_WIRE_VP_SHIFT    5
#define AMDV_HDR_WIRE_VP_MASK     (3U << AMDV_HDR_WIRE_VP_SHIFT)
/* GET status only. The display layer has accepted a frame for this token. */
#define AMDV_HDR_WIRE_F_ATTEMPTED (1U << 7)

struct amdv_hdr_wire_request {
	__u32 version;
	__u32 session_cookie;
	__u32 session_epoch;
	__u32 policy_generation;
	__u32 token;
	__u8 mode;
	__u8 family;
	__u8 transfer;
	__u8 flags;
};

enum amdv_cm_version_kind {
	AMDV_CM_VERSION_NONE = 0,
	AMDV_CM_VERSION_29   = 1,
	AMDV_CM_VERSION_40   = 2,
};

struct amdv_output_meta_snapshot {
	__u32 version;
	__u32 struct_size;
	__u32 flags;
	__u32 output_generation;
	__u32 meta_seq;
	__u32 session_id;
	__aligned_u64 frame_id;
	__u8  source_kind;
	__u8  output_mode;
	__u8  dv_profile;
	__u8  dv_bl_compat_id;
	__u8  cm_version;
	__u8  l1_mode;
	__u8  l9_primaries;
	__u8  full_range;
	__u16 l1_min_pq;
	__u16 l1_max_pq;
	__u16 l1_avg_pq;
	__u16 source_min_pq;
	__u16 source_max_pq;
	__u16 l5_left_offset;
	__u16 l5_right_offset;
	__u16 l5_top_offset;
	__u16 l5_bottom_offset;
	__u16 l6_max_lum;
	__u16 l6_min_lum;
	__u16 l6_max_cll;
	__u16 l6_max_fall;
	__u16 video_width;
	__u16 video_height;
	__u16 rpu_rbsp_len;
	__u8  rpu_rbsp[AMDV_SYNTH_RPU_MAX_BYTES];
};

#define AMDV_L5_STATE_VERSION 1U
#define AMDV_L5_F_COMMITTED   (1U << 0)
#define AMDV_L5_F_HAS_SRC_L5  (1U << 1)
#define AMDV_L5_F_TUNNEL_L5   (1U << 2)
/* Route identity is known while Core 3's HDMI packet commit is pending. */
#define AMDV_L5_F_TRANSIENT   (1U << 3)

enum amdv_l5_origin {
	AMDV_L5_ORIGIN_NONE            = 0,
	AMDV_L5_ORIGIN_NATIVE_DV       = 1,
	AMDV_L5_ORIGIN_SYNTH_HDR10     = 2,
	AMDV_L5_ORIGIN_SYNTH_HDR10PLUS = 3,
	AMDV_L5_ORIGIN_SYNTH_VIVID_PQ  = 4,
	AMDV_L5_ORIGIN_SYNTH_VIVID_HLG = 5,
	AMDV_L5_ORIGIN_LEGACY_VS10     = 6,
	AMDV_L5_ORIGIN_FALLBACK        = 7,
	AMDV_L5_ORIGIN_PASSTHROUGH     = 8,
};

struct amdv_l5_state_snapshot {
	__u32 version;
	__u32 struct_size;
	__u32 flags;
	__u32 output_generation;
	__u32 sample_seq;
	__u32 session_cookie;
	__u32 session_epoch;
	/* Decoded raster, followed by left, right, top and bottom offsets. */
	__u16 src_width;
	__u16 src_height;
	__u16 src_l5[4];
	/* Core 3 raster and offsets before applying the OSD/subtitle mask. */
	__u16 out_width;
	__u16 out_height;
	__u16 out_l5[4];
	__u8 origin;
	__u8 reserved[3];
};

#define AMDV_IOC_GET_OUTPUT_META \
	_IOR(AMDV_IOC_MAGIC, 0x01, struct amdv_output_meta_snapshot)
#define AMDV_IOC_SET_HDR_POLICY \
	_IOW(AMDV_IOC_MAGIC, 0x02, struct amdv_hdr_policy_config)
#define AMDV_IOC_GET_HDR_STATE \
	_IOR(AMDV_IOC_MAGIC, 0x03, struct amdv_hdr_state_snapshot)
#define AMDV_IOC_GET_HDR_WIRE \
	_IOR(AMDV_IOC_MAGIC, 0x04, struct amdv_hdr_wire_request)
#define AMDV_IOC_ACK_HDR_WIRE \
	_IOW(AMDV_IOC_MAGIC, 0x05, struct amdv_hdr_wire_request)
#define AMDV_IOC_GET_L5_STATE \
	_IOR(AMDV_IOC_MAGIC, 0x06, struct amdv_l5_state_snapshot)

#endif /* _UAPI_AMLOGIC_AMDOLBY_VISION_UAPI_H */
