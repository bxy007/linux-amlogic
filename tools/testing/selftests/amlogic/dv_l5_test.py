#!/usr/bin/env python3
"""Compile the production L5 helpers with a recording Core 3 and fake locks."""

import os
from pathlib import Path
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[4]
DRIVER = ROOT / "drivers/amlogic/media/enhancement/amdolby_vision/amdolby_vision.c"


def function(source, name):
    match = re.search(
        rf"^(?:static [^\n]*\b|void |int ){name}\s*\([^;{{}}]*?\)\n\{{", source, re.M
    )
    assert match, name
    return source[match.start():source.index("\n}", match.end()) + 2]


def structure(source, name):
    start = source.index(f"struct {name} {{")
    return source[start:source.index("\n};", start) + 3]


STUBS = r"""
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "amdolby_vision_uapi.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

#define READ_ONCE(v) (v)
#define U16_MAX UINT16_MAX
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define __user
#define BUILD_BUG_ON(expr) _Static_assert(!(expr), #expr)
#define EXPORT_SYMBOL(name)
#define VIDTYPE_COMPRESS 1U
#define VFRAME_FLAG_DROP_FRAME 2U
#define VFRAME_FLAG_FAKE_FRAME 4U
#define DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL 1
#define DOLBY_VISION_OUTPUT_MODE_BYPASS 5
#define DOLBY_CORE3_OUT_MODE_YCC_TUNNEL 5
#define DOLBY_CORE3_REG_START 0x3000
#define DOLBY_CORE3_SWAP_CTRL0 0x3200
#define FLAG_DISABE_CORE_SETTING 1U
#define FLAG_CERTIFICAION 2U
#define MD_BUF_SIZE 1024

struct vframe_s {
    bool frame_dirty;
    u32 flag, type, width, height, compWidth, compHeight;
    u32 hdr_session_cookie, hdr_session_epoch;
    u64 hdr_frame_id;
};
struct dv_color_profile_req { int unused; };
struct dv5_vsif_parameter_s { int unused; };
struct dv5_content_info_s { int unused; };
enum signal_format_enum { FORMAT_SDR };
struct dv_hdr10_l1_rpu_params { u16 active_left, active_right, active_top, active_bottom; };

static bool xbmc_meta_level_5, xbmc_meta_level_5_osd_st, xbmc_meta_level_5_subs_st;
static bool dolby_vision_xbmc_osd, dolby_vision_subtitles;
static bool dolby_vision_enable, dolby_vision_core1_on, dolby_vision_on;
static bool dovi_setting_video_flag, low_latency, video_enabled;
static bool dv_core3_md_dedup = true;
static int dolby_vision_mode, dv_core_output_mode;
static u32 dv_core_output_register_mode, dolby_vision_flags;
static u32 dv_output_generation, dv_core_output_generation, dv_packet_output_generation;
static u32 dv_hdr_invalid_cookie, dv_hdr_min_frame_epoch;
static const struct { bool dovi_ll_enable, diagnostic_enable; } new_dovi_setting;
static int dv_output_lock, dv_l1_cache_lock, dv_hdr_lock;
static unsigned int debug_dolby, dump_enable;
static u32 last_md3[256];
static unsigned int invalid_metadata;
#define pr_dolby_error(...) (++invalid_metadata)
#define pr_err(...) (++invalid_metadata)

static void dump_buffer(const char *label, const void *buf, size_t size)
{
    (void)label;
    (void)buf;
    (void)size;
}

static void lock(int *value)
{
    assert(!*value);
    if (value == &dv_l1_cache_lock)
        assert(dv_output_lock && !dv_hdr_lock);
    if (value == &dv_output_lock)
        assert(!dv_l1_cache_lock && !dv_hdr_lock);
    *value = 1;
}
static void unlock(int *value)
{
    assert(*value);
    if (value == &dv_output_lock)
        assert(!dv_l1_cache_lock && !dv_hdr_lock);
    *value = 0;
}
#define spin_lock_irqsave(l, f) ((f) = 1UL, lock(l))
#define spin_unlock_irqrestore(l, f) (assert((f) == 1UL), unlock(l))
#define spin_lock(l) lock(l)
#define spin_unlock(l) unlock(l)

static int copy_to_user(void *dest, const void *src, size_t size)
{
    assert(!dv_output_lock && !dv_l1_cache_lock && !dv_hdr_lock);
    if (!dest)
        return 1;
    memcpy(dest, src, size);
    return 0;
}

static u16 get_unaligned_be16(const u8 *p) { return ((u16)p[0] << 8) | p[1]; }
static u32 get_unaligned_be32(const u8 *p)
{
    return ((u32)get_unaligned_be16(p) << 16) | get_unaligned_be16(p + 2);
}
static void put_unaligned_be16(u16 v, u8 *p) { p[0] = v >> 8; p[1] = v; }

static bool is_dv_ll(void) { return low_latency; }
static bool get_video_enabled(void) { return video_enabled; }

struct write { u32 reg, value; };
static struct write writes[512];
static size_t nwrites;
static void write_reg(u32 reg, u32 value)
{
    assert(dv_output_lock && dv_l1_cache_lock && !dv_hdr_lock);
    assert(nwrites < ARRAY_SIZE(writes));
    writes[nwrites++] = (struct write){reg, value};
}
#define VSYNC_WR_DV_REG(reg, value) write_reg(reg, value)
"""

GLOBALS = r"""
static struct dv_hdr_policy dv_hdr_staged, dv_hdr_displayed;
static struct dv_hdr_route dv_hdr_packet_route, dv_hdr_applied_route;
static struct dv_cp_frame new_cp_frame, cur_cp_frame;
static bool wire_pending;
static bool dv_hdr_wire_needs_commit(const struct dv_hdr_route *route)
{
    return route->wire_token && wire_pending;
}
"""

CASES = r"""
static struct vframe_s frame;
static const u16 source_edges[] = {40, 100, 160, 240};
static const u16 output_edges[] = {22, 52, 110, 150};

static size_t ets_payload(u8 *payload, u8 colour, bool with_l5)
{
    size_t off = ETSI_META_OFFSET;
    memset(payload, 0, CORE_META_LENGTH);
    payload[1] = 1;
    payload[3] = colour;
    payload[70] = with_l5 ? 3 : 2;
    const u8 l1[] = {0, 0, 0, 6, 1, 0, 17, 0, 64, 0, 32};
    const u8 l6[] = {0, 0, 0, 8, 6, 1, 2, 3, 4, 5, 6, 7, 8};
    memcpy(payload + off, l1, sizeof(l1));
    off += sizeof(l1);
    if (with_l5) {
        memcpy(payload + off, LEVEL_5_DATA, LEVEL_5_LENGTH);
        for (size_t i = 0; i < 4; i++)
            put_unaligned_be16(output_edges[i], payload + off + 5 + i * 2);
        off += LEVEL_5_LENGTH;
    }
    memcpy(payload + off, l6, sizeof(l6));
    return off + sizeof(l6);
}

static void init(u8 origin, bool managed)
{
    frame = (struct vframe_s){
        .type = VIDTYPE_COMPRESS, .width = 1920, .height = 1080,
        .compWidth = 3840, .compHeight = 2160,
        .hdr_session_cookie = 7, .hdr_session_epoch = 2, .hdr_frame_id = 121,
    };
    const struct dv_hdr10_l1_rpu_params rpu = {40, 100, 160, 240};
    u8 payload[CORE_META_LENGTH];
    const size_t size = ets_payload(payload, 10, true);
    for (size_t i = 0; i < 4; i++)
        put_unaligned_be16(source_edges[i], payload + ETSI_META_OFFSET + 16 + i * 2);
    dv_output_generation = dv_core_output_generation = dv_packet_output_generation = 14;
    dv_core_output_mode = dolby_vision_mode = DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL;
    dv_core_output_register_mode = DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL;
    dolby_vision_enable = dolby_vision_core1_on = dolby_vision_on = true;
    video_enabled = dovi_setting_video_flag = true;
    low_latency = wire_pending = dolby_vision_xbmc_osd = dolby_vision_subtitles = false;
    xbmc_meta_level_5 = xbmc_meta_level_5_osd_st = xbmc_meta_level_5_subs_st = true;
    dolby_vision_flags = dv_hdr_invalid_cookie = dv_hdr_min_frame_epoch = 0;
    dv_hdr_staged = dv_hdr_displayed = (struct dv_hdr_policy){0};
    dv_hdr_applied_route = (struct dv_hdr_route){0};
    dv_l5_displayed = (struct dv_l5_picture){0};
    dv_l5_bypass_fallback = (struct dv_l5_picture){0};
    new_cp_frame = (struct dv_cp_frame){ .output_generation = dv_output_generation };
    if (managed) {
        new_cp_frame.hdr_route = (struct dv_hdr_route){
            .mode = AMDV_TARGET_DV, .action = AMDV_VS10_OVERRIDE_DV,
            .generation = 3, .wire_token = 5, .output_generation = dv_output_generation,
            .cookie = frame.hdr_session_cookie, .epoch = frame.hdr_session_epoch,
            .frame_id = frame.hdr_frame_id,
        };
        dv_hdr_displayed.config.session_cookie = frame.hdr_session_cookie;
    }
    dv_l5_set_source(&new_cp_frame, &frame, origin,
                     origin == AMDV_L5_ORIGIN_NATIVE_DV ? NULL : &rpu, payload, size);
    cur_cp_frame = new_cp_frame;
    dv_hdr_packet_route = new_cp_frame.hdr_route;
    memset(last_md3, 0, sizeof(last_md3));
    nwrites = 0;
}

static void full_write(const u8 *payload, size_t size, bool scramble)
{
    struct md_reg_ipcore3 packed;
    prepare_dv_meta(&packed, payload, size);
    nwrites = 0;
    spin_lock(&dv_output_lock);
    spin_lock(&dv_l1_cache_lock);
    dv_core3_submit_metadata(packed.raw_metadata, packed.size, 1920, 1080, scramble, true);
    spin_unlock(&dv_l1_cache_lock);
    spin_unlock(&dv_output_lock);
}

static struct amdv_l5_state_snapshot state(void)
{
    struct amdv_l5_state_snapshot snap;
    memset(&snap, 0xff, sizeof(snap));
    assert(amdv_get_l5_state(&snap) == 0);
    assert(snap.version == 1 && snap.struct_size == 56);
    assert(snap.output_generation == dv_output_generation);
    assert(snap.reserved[0] == 0 && snap.reserved[1] == 0 && snap.reserved[2] == 0);
    return snap;
}

static void check_reapply(const u8 *payload, size_t size, bool allowed)
{
    struct md_reg_ipcore3 expected;
    u32 before[256];
    u8 bytes[DV_CORE3_META_BYTES];
    const size_t off = dv_l5_offset(payload, size);
    const struct amdv_l5_state_snapshot snap = state();
    memcpy(before, last_md3, sizeof(before));
    memcpy(bytes, payload, size);
    bytes[1] = 0;
    if (!allowed)
        memset(bytes + off, 0, DV_L5_BYTES);
    prepare_dv_meta(&expected, bytes, size);
    nwrites = 0;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(nwrites > 6);
    const struct write begin[] = {
        {DOLBY_CORE3_REG_START + 5, 7}, {DOLBY_CORE3_REG_START + 4, 4},
        {DOLBY_CORE3_REG_START + 4, 2}, {DOLBY_CORE3_REG_START + 2, 1},
    };
    assert(!memcmp(writes, begin, sizeof(begin)));
    size_t n = ARRAY_SIZE(begin);
    for (u32 i = 0; i < expected.size; i++) {
        if (before[i] != expected.raw_metadata[i]) {
            assert(writes[n].reg == DOLBY_CORE3_REG_START + 0x24 + i);
            assert(writes[n++].value == expected.raw_metadata[i]);
        }
        assert(last_md3[i] == expected.raw_metadata[i]);
    }
    assert(writes[n].reg == DOLBY_CORE3_REG_START + 3 && writes[n++].value == 1);
    assert(writes[n].reg == DOLBY_CORE3_SWAP_CTRL0 && writes[n++].value == 1);
    assert(n == nwrites);
    assert(!memcmp(dv_l5_core3.payload, bytes, size));
    const struct amdv_l5_state_snapshot after = state();
    assert(!memcmp(&snap, &after, sizeof(snap)));
    assert(dv_l5_core3.picture.frame_id == frame.hdr_frame_id);
}

static void origins_and_ll(void)
{
    const u8 dyn[] = {AMDV_META_SRC_HDR10PLUS_VS10, AMDV_META_SRC_VIVID_PQ_VS10,
                     AMDV_META_SRC_VIVID_HLG_VS10};
    for (size_t i = 0; i < ARRAY_SIZE(dyn); i++)
        assert(dv_l5_origin(true, true, false, dyn[i], false) ==
               AMDV_L5_ORIGIN_SYNTH_HDR10PLUS + i);
    assert(dv_l5_origin(true, true, false, AMDV_META_SRC_NONE, false) == AMDV_L5_ORIGIN_NATIVE_DV);
    assert(dv_l5_origin(true, true, true, AMDV_META_SRC_NONE, false) == AMDV_L5_ORIGIN_SYNTH_HDR10);
    assert(dv_l5_origin(true, false, false, AMDV_META_SRC_NONE, false) == AMDV_L5_ORIGIN_LEGACY_VS10);
    assert(dv_l5_origin(true, true, true, AMDV_META_SRC_NONE, true) == AMDV_L5_ORIGIN_FALLBACK);
    u8 payload[CORE_META_LENGTH];
    const size_t size = ets_payload(payload, 31, true);
    for (u8 origin = AMDV_L5_ORIGIN_NATIVE_DV; origin <= AMDV_L5_ORIGIN_FALLBACK; origin++) {
        for (unsigned int managed = 0; managed < 2; managed++) {
            init(origin, managed);
            full_write(payload, size, true);
            assert(state().origin == AMDV_L5_ORIGIN_NONE); /* Before the VSYNC display handoff. */
            dolby_vision_reapply_l5_on_vs(&frame);
            const struct amdv_l5_state_snapshot snap = state();
            assert(snap.flags & AMDV_L5_F_COMMITTED);
            assert(snap.origin == origin && snap.sample_seq);
            assert(snap.session_cookie == 7 && snap.session_epoch == 2);
            assert(snap.src_width == 3840 && snap.src_height == 2160);
            assert(snap.out_width == 1920 && snap.out_height == 1080);
            if (dv_l5_eligible(origin)) {
                assert(snap.flags & AMDV_L5_F_TUNNEL_L5);
                assert(snap.flags & AMDV_L5_F_HAS_SRC_L5);
                assert(!memcmp(snap.out_l5, output_edges, sizeof(output_edges)));
                assert(!memcmp(snap.src_l5, source_edges, sizeof(source_edges)));
            } else {
                assert(!(snap.flags & AMDV_L5_F_TUNNEL_L5));
                assert(!(snap.flags & AMDV_L5_F_HAS_SRC_L5));
                assert(!memcmp(snap.out_l5, (const u16[4]){0}, sizeof(snap.out_l5)));
            }
        }
    }
    init(AMDV_L5_ORIGIN_SYNTH_VIVID_HLG, true);
    low_latency = true;
    full_write(payload, size, false);
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(state().flags == (AMDV_L5_F_COMMITTED | AMDV_L5_F_HAS_SRC_L5));
    assert(!dv_l5_core3.size);
}

static void reapply_and_full_refresh(void)
{
    u8 payload[CORE_META_LENGTH];
    const size_t size = ets_payload(payload, 44, true);
    init(AMDV_L5_ORIGIN_SYNTH_HDR10, false);
    full_write(payload, size, true);
    dolby_vision_xbmc_osd = true;
    nwrites = 0;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites && dv_l5_core3.payload[1] == 1); /* The full RDMA batch still owes this scene flag. */
    check_reapply(payload, size, false);
    dolby_vision_subtitles = true;
    dolby_vision_xbmc_osd = false;
    nwrites = 0;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites); /* The subtitle still owns the mask. */
    dolby_vision_subtitles = false;
    check_reapply(payload, size, true);

    /* A full YCC submission changes the actual bytes even without a new CP publication. */
    const u32 seq = state().sample_seq;
    const size_t off = dv_l5_offset(payload, size);
    dv_core_output_register_mode = DOLBY_CORE3_OUT_MODE_YCC_TUNNEL;
    payload[3] = 77;
    put_unaligned_be16(199, payload + off + 6);
    dolby_vision_subtitles = true; /* Mask a full write too. */
    full_write(payload, size, true);
    assert(state().sample_seq != seq && state().out_l5[3] == 199);
    assert(dv_l5_core3.payload[3] == 77 && dv_l5_core3.payload[1] == 1);
    assert(!get_unaligned_be16(dv_l5_core3.payload + off + 6));
    dolby_vision_reapply_l5_on_vs(&frame);
    dolby_vision_subtitles = false;
    check_reapply(payload, size, true);

    /* The native refresh carries a new scene flag and different final colour bytes. */
    payload[3] = 55;
    dv_core_output_register_mode = DOLBY_VISION_OUTPUT_MODE_IPT_TUNNEL;
    full_write(payload, size, true);
    assert(dv_l5_core3.payload[3] == 55 && dv_l5_core3.payload[1] == 1);
    dolby_vision_reapply_l5_on_vs(&frame);
    dolby_vision_xbmc_osd = true;
    check_reapply(payload, size, false);
}

static void blocked_reapply_and_transient(void)
{
    u8 payload[CORE_META_LENGTH];
    const size_t size = ets_payload(payload, 82, true);
    init(AMDV_L5_ORIGIN_NATIVE_DV, true);
    full_write(payload, size, true);
    dolby_vision_xbmc_osd = true;
    nwrites = 0;
    struct vframe_s other = frame;
    dolby_vision_reapply_l5_on_vs(&other);
    assert(!nwrites && !state().flags);
    frame.hdr_frame_id++;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites && !state().flags);
    frame.hdr_frame_id--;
    for (u32 flag = 1; flag <= 2; flag++) {
        dolby_vision_flags = flag;
        dolby_vision_reapply_l5_on_vs(&frame);
        assert(!nwrites);
    }
    dolby_vision_flags = 0;
    low_latency = true;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites);
    low_latency = false;
    dv_core_output_generation--;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites && !state().flags);
    dv_core_output_generation++;
    dv_packet_output_generation--;
    dolby_vision_reapply_l5_on_vs(&frame);
    const struct amdv_l5_state_snapshot transient = state();
    assert(!nwrites && (transient.flags & AMDV_L5_F_TRANSIENT));
    assert(transient.flags & AMDV_L5_F_TUNNEL_L5);
    assert(!(transient.flags & AMDV_L5_F_HAS_SRC_L5));
    assert(!(transient.flags & AMDV_L5_F_COMMITTED) && transient.origin == AMDV_L5_ORIGIN_NATIVE_DV);
    assert(transient.session_cookie == 7 && transient.session_epoch == 2);
    assert(!transient.src_width && !transient.src_height);
    assert(!memcmp(transient.src_l5, (const u16[4]){0}, sizeof(transient.src_l5)));
    assert(!transient.out_width && !transient.sample_seq);
    dv_packet_output_generation++;
    wire_pending = true;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites && (state().flags & AMDV_L5_F_TRANSIENT));
    wire_pending = false;
    dv_hdr_packet_route.frame_id++;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites && (state().flags & AMDV_L5_F_TRANSIENT));
    dv_hdr_packet_route.frame_id--;
    dv_hdr_invalid_cookie = 7;
    dv_hdr_min_frame_epoch = 3;
    assert(!state().flags); /* Session reset between VSYNCs invalidates the ioctl immediately. */
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites);
    dv_hdr_invalid_cookie = 0;
    video_enabled = false;
    assert(!state().flags);
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites && !state().flags);
    video_enabled = true;
    dolby_vision_xbmc_osd = false;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites && (state().flags & AMDV_L5_F_COMMITTED));
    dv_output_generation++;
    assert(!state().flags);
}

static void bypass_origin(void)
{
    init(AMDV_L5_ORIGIN_NATIVE_DV, false);
    dolby_vision_core1_on = dolby_vision_on = false;
    dolby_vision_mode = DOLBY_VISION_OUTPUT_MODE_BYPASS;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(state().flags == AMDV_L5_F_COMMITTED && state().origin == AMDV_L5_ORIGIN_PASSTHROUGH);
    assert(state().src_width == 3840 && state().src_height == 2160);
    dv_l5_bypass_fallback = dv_l5_displayed;
    assert(state().origin == AMDV_L5_ORIGIN_FALLBACK);
    dv_hdr_displayed.config.session_cookie = frame.hdr_session_cookie;
    assert(!state().flags);
    dv_hdr_applied_route = (struct dv_hdr_route){
        .cookie = 7, .epoch = 2, .generation = 1, .frame_id = 121,
        .mode = AMDV_TARGET_ORIGINAL, .output_generation = dv_output_generation,
        .fallback = AMDV_FB_STATIC_HDR10_NO_RX,
    };
    assert(state().origin == AMDV_L5_ORIGIN_FALLBACK);
    dolby_vision_reapply_l5_on_vs(NULL);
    assert(state().origin == AMDV_L5_ORIGIN_NONE);
}

static void metadata_validation_and_transform(void)
{
    u8 payload[CORE_META_LENGTH], out[CORE_META_LENGTH];
    const size_t size = ets_payload(payload, 5, true);
    const size_t off = dv_l5_offset(payload, size);
    assert(off);
    for (size_t n = 0; n < size; n++)
        assert(!dv_l5_offset(payload, n));
    payload[off - 2] = 9;
    assert(!dv_l5_offset(payload, size));
    payload[off - 2] = 8;
    payload[70]++;
    memcpy(payload + size, payload + off - 5, LEVEL_5_LENGTH);
    assert(!dv_l5_offset(payload, size + LEVEL_5_LENGTH));

    init(AMDV_L5_ORIGIN_NATIVE_DV, false);
    full_write(payload, size + LEVEL_5_LENGTH, true);
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!(state().flags & AMDV_L5_F_TUNNEL_L5));
    dolby_vision_xbmc_osd = true;
    nwrites = 0;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites);

    payload[70]--;
    struct md_reg_ipcore3 packed;
    prepare_dv_meta(&packed, payload, size);
    source_meta_copy(payload, size, &packed, 50, 2160, 1080, 20, 3840, 1920);
    const size_t transformed = reverse_dv_meta(out, &packed);
    assert(dv_l5_offset(out, transformed) == off);
    for (size_t i = 0; i < 4; i++)
        assert(get_unaligned_be16(out + off + i * 2) == output_edges[i] / 2 + (i < 2 ? 20 : 50));
    full_write(out, transformed, true);
    assert(state().out_l5[3] == 125 && state().src_l5[3] == 240);
    assert(get_unaligned_be16(dv_l5_core3.payload + off + 6) == 0);

    full_write(payload, ets_payload(payload, 5, false), true);
    assert(!(state().flags & AMDV_L5_F_TUNNEL_L5));
    assert(!dv_l5_core3.offset);
    dolby_vision_xbmc_osd = false;
    nwrites = 0;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(!nwrites);
}

static void maximum_payload_and_padding(void)
{
    u8 payload[DV_CORE3_META_BYTES + 1] = {0};
    const size_t size = ets_payload(payload, 5, true);
    const size_t extra = DV_CORE3_META_BYTES - size - 5;
    payload[70]++;
    put_unaligned_be16(extra, payload + size + 2);
    payload[size + 4] = 9;
    memset(payload + size + 5, 0x55, extra);

    init(AMDV_L5_ORIGIN_NATIVE_DV, false);
    full_write(payload, DV_CORE3_META_BYTES, true);
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(dv_l5_core3.size == DV_CORE3_META_BYTES);
    dolby_vision_xbmc_osd = true;
    check_reapply(payload, DV_CORE3_META_BYTES, false);
    unsigned int errors = invalid_metadata;
    full_write(payload, sizeof(payload), true);
    assert(invalid_metadata == errors + 1);
    assert(!dv_l5_core3.size && !(state().flags & AMDV_L5_F_TUNNEL_L5));

    struct md_reg_ipcore3 packed;
    put_unaligned_be16(extra - 1, payload + size + 2);
    prepare_dv_meta(&packed, payload, DV_CORE3_META_BYTES - 1);
    packed.raw_metadata[0] |= 0xaa000000;
    packed.raw_metadata[packed.size - 1] |= 0x66000000;
    spin_lock(&dv_output_lock);
    spin_lock(&dv_l1_cache_lock);
    dv_core3_submit_metadata(packed.raw_metadata, packed.size, 1920, 1080, true, true);
    spin_unlock(&dv_l1_cache_lock);
    spin_unlock(&dv_output_lock);
    assert(dv_l5_core3.size == DV_CORE3_META_BYTES - 1 && !dv_l5_core3.allow_l5);
    dolby_vision_reapply_l5_on_vs(&frame);
    dolby_vision_xbmc_osd = false;
    nwrites = 0;
    dolby_vision_reapply_l5_on_vs(&frame);
    assert(nwrites && last_md3[0] == packed.raw_metadata[0]);
    assert(last_md3[packed.size - 1] == packed.raw_metadata[packed.size - 1]);
}

int main(void)
{
    assert(AMDV_IOC_GET_L5_STATE == 0x80384406);
    assert(amdv_get_l5_state(NULL) == -EFAULT);
    origins_and_ll();
    reapply_and_full_refresh();
    blocked_reapply_and_transient();
    bypass_origin();
    metadata_validation_and_transform();
    maximum_payload_and_padding();
    puts("DV L5 production helpers: 6 test groups passed");
    return 0;
}
"""


def main():
    source = DRIVER.read_text()
    apply = function(source, "apply_stb_core_settings")
    assert "if (ycc.active)" in apply and "else if (ycc.native_refresh)" in apply
    assert apply.count("md3 = &dv_std_ycc_private_md;") == 2
    assert apply.index("md3->raw_metadata") < apply.index("if (publish)")
    assert "dv_core3_submit_metadata(p_core3_md_regs" in function(source, "dolby_core3_set")
    assert "case AMDV_IOC_GET_L5_STATE:" in function(source, "amdolby_vision_do_ioctl")
    assert "amdolby_vision_do_ioctl(cmd, compat_ptr(arg))" in function(
        source, "amdolby_vision_compat_ioctl"
    )
    assert "xbmc_osd_reapply_pending" not in source

    register_struct = (DRIVER.parent / "amdolby_vision.h").read_text()
    defines = [re.search(rf"^#define {name} .+", source, re.M)[0] for name in (
        "MAX_CORE3_MD_SIZE", "DV_CORE3_MD_MAX_WORDS", "DV_CORE3_META_BYTES", "CORE_META_LENGTH",
        "ETSI_META_OFFSET", "DV_L5_BYTES",
    )]
    copy_defs = source[source.index("#define LEVEL_5_LENGTH"):
                       source.index("static void dv_l5_transform_edge")]
    parts = [
        STUBS,
        *defines,
        structure(register_struct, "md_reg_ipcore3"),
        *(structure(source, name) for name in (
            "dv_hdr_policy", "dv_hdr_route", "dv_l5_picture", "dv_cp_frame",
        )),
        GLOBALS,
        *(function(source, name) for name in (
            "dv_hdr_policy_for_session", "dv_hdr_picture_stale_locked", "dv_hdr_frame_stale",
            "dv_hdr_uses_hdr10_over_ipt", "dv_hdr_route_same_wire", "dv_hdr_route_equal",
            "dv_core3_metadata_begin", "dv_core3_write_metadata",
            "prepare_dv_meta", "dv_unpack_core3_meta", "reverse_dv_meta",
        )),
        source[source.index("struct dv_l5_core3_cache {"):
               source.index("/* Owned by the video sink's primary vsync path")],
        function(source, "amdv_get_l5_state"),
        copy_defs,
        *(function(source, name) for name in (
            "dv_l5_transform_edge", "dv_l5_transform", "source_meta_copy",
        )),
        CASES,
    ]
    with tempfile.TemporaryDirectory(prefix="r10-dv-l5-") as work:
        code = Path(work) / "dv_l5.c"
        binary = Path(work) / "dv_l5"
        code.write_text("\n".join(parts))
        subprocess.run([
            os.environ.get("CC", "cc"), "-std=gnu11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-no-pie", "-I",
            ROOT / "include/uapi/linux/amlogic", code, "-o", binary,
        ], check=True)
        subprocess.run([binary], check=True, env={
            **os.environ,
            "ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1",
            "UBSAN_OPTIONS": "halt_on_error=1",
        })


if __name__ == "__main__":
    main()
