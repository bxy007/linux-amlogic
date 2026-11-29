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
	AMDV_META_SRC_NATIVE_DV         = 1, /* Reserved for Phase 2 */
	AMDV_META_SRC_HDR10_SYNTH       = 2,
	AMDV_META_SRC_HDR10_LEGACY_VS10 = 3,
	AMDV_META_SRC_HDR10PLUS_VS10    = 4, /* Reserved for Phase 2 */
	AMDV_META_SRC_VIVID_VS10        = 5, /* Reserved for Phase 2 */
	AMDV_META_SRC_SDR_VS10          = 6, /* Reserved for Phase 2 */
	AMDV_META_SRC_HLG_VS10          = 7, /* Reserved for Phase 2 */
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

#define AMDV_IOC_GET_OUTPUT_META \
	_IOR(AMDV_IOC_MAGIC, 0x01, struct amdv_output_meta_snapshot)

#endif /* _UAPI_AMLOGIC_AMDOLBY_VISION_UAPI_H */
