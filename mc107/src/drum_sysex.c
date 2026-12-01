/*
 * Copyright 2026 MC-107 Contributors
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 *
 * MC-101 v1.82 Drum Pad Layer (DrumInst / PCMRInst) SysEx Read/Write Support
 *
 * Stock MC-101/MC-707 firmware already contains full ParamEngine GroupDesc
 * getters, dirty-flag setters, and Core 1 live DSP notifiers for all 8 tracks'
 * DrumInst layers (grp 0x0CE..0x0ED) and User/Storage DrumInst (grp 0x10F..0x112),
 * but omitted them from the ROM SysExMapEntry table (0x600B58A4).
 *
 * This module hooks ParamEngine's 4 SysExMapEntry lookup functions in ITCM and
 * synthesizes DrumInst SysExMapEntry descriptors on the fly in O(1), aligned
 * with the Roland MV-1 concrete base addresses (38 00 00 00 for Tracks 1..8
 * Clip Rhythm Inst Set, 54 00 00 00 for User Rhythm Inst Set) with clean,
 * non-overlapping sub-block spacing:
 *
 *   Per-pad (PCMRInst, 8 pages = 00 00 08 00 = 0x400 in 28-bit):
 *     +00 00 (0x000) : INST_CMN (blk 31, 187 B = 0xBB, spans 00 00..01 3A)
 *     +02 00 (0x100) : PTL_PENV (blk 23,  45 B = 0x2D, spans 02 00..02 2C)
 *     +03 00 (0x180) : PTL_FENV (blk 24,  44 B = 0x2C, spans 03 00..03 2B)
 *     +04 00 (0x200) : PTL_AENV (blk 25,  32 B = 0x20, spans 04 00..04 1F)
 *
 *   Per-clip (88 pads * 00 00 08 00 = 00 05 40 00 -> stride 00 06 00 00 = 0x18000):
 *     Track 1..8 (clip 0..16, pad 0..87):
 *       addr28 = ((0x38 + track) << 21) + (clip * 0x18000) + (pad << 10) + sub_off[sub]
 *       (Track 1 = 38 00 00 00 .. Track 8 = 3F 00 00 00)
 *
 *     User/Temp Rhythm Inst (kit 0..63, pad 0..87):
 *       addr28 = (0x54 << 21) + (kit * 0x18000) + (pad << 10) + sub_off[sub]
 *       (54 00 00 00 .. 56 7D 3C 1F)
 */

#include <stdint.h>

typedef struct {
    uint32_t addr;   /* 28-bit 7-bit-packed Roland SysEx address */
    uint16_t size;   /* SysEx byte length of this block */
    uint16_t grp;    /* ParamEngine GroupDesc index */
    uint16_t s1;     /* Clip index (0..16) or User Kit index (0..63) */
    uint8_t  s2;     /* Pad index (0..87) */
    uint8_t  flags;  /* 0 */
} SysExMapEntry;

typedef struct {
    const uint8_t  *param_desc;   /* +0x00: stride 16, byte[+0x0E]>>4 = sysex byte size */
    const uint16_t *block_range;  /* +0x04: stride 6 (3 x u16; [0] = start_pid) */
    const uint32_t *group_desc;   /* +0x08: stride 16 (4 x u32; low u16 of [3] = blk) */
    const SysExMapEntry *map;     /* +0x0C */
    uint32_t map_count;           /* +0x10 */
} ParamEngine;

#define TRK_INST_BASE       0x07000000u /* 38 00 00 00 (28-bit packed) */
#define TRK_INST_LIMIT      0x08000000u /* 40 00 00 00 (T1ClipLoop start) */
#define TRK_BANK_STRIDE     0x00200000u /* 01 00 00 00 per track */
#define CLIP_STRIDE         0x00018000u /* 00 06 00 00 per clip/kit (768 pages >= 88*8) */
#define PAD_STRIDE          0x00000400u /* 00 00 08 00 per pad (8 pages) */

#define USR_INST_BASE       0x0A800000u /* 54 00 00 00 (28-bit packed) */
#define USR_INST_LIMIT      0x0B000000u /* 58 00 00 00 */

#define NUM_TRACKS          8u
#define NUM_CLIPS           17u
#define NUM_USER_KITS       64u
#define NUM_PADS            88u

#define GRP_TRK_INST_FIRST  0x0CEu
#define GRP_TRK_INST_LAST   0x0EDu      /* 8 tracks * 4 sub-blocks */
#define GRP_USR_INST_FIRST  0x10Fu
#define GRP_USR_INST_LAST   0x112u      /* 4 sub-blocks */

#define SYNTH_IDX_FLAG      0x80000000u

static const uint16_t k_sub_off[4]  = { 0x0000u, 0x0100u, 0x0180u, 0x0200u };
static const uint16_t k_sub_size[4] = { 0x00BBu, 0x002Du, 0x002Cu, 0x0020u };

/* Single synthesized entry returned by LookupAddr (Core 0 MIDI task only, non-ISR) */
static SysExMapEntry g_synth_entry __attribute__((section(".sysex_state")));

/* Compute 28-bit base SysEx address from a synthetic map_idx:
 *   bits [31]    = 1 (SYNTH_IDX_FLAG)
 *   bits [25:24] = sub (0..3)
 *   bits [23:16] = grp_low (grp & 0xFF; distinguish Track vs User via bit 26)
 *   bits [26]    = is_user (0 = Track 0x0CE..0x0ED, 1 = User 0x10F..0x112)
 *   bits [19:16] = track (0..7 when is_user==0)
 *   bits [15:8]  = s1 (clip 0..16 or kit 0..63)
 *   bits [7:0]   = s2 (pad 0..87)
 */
uint32_t drum_sysex_addr_from_idx(uint32_t map_idx) {
    uint32_t sub     = (map_idx >> 24) & 3u;
    uint32_t is_user = (map_idx >> 26) & 1u;
    uint32_t track   = (map_idx >> 16) & 7u;
    uint32_t s1      = (map_idx >> 8) & 0xFFu;
    uint32_t s2      = map_idx & 0xFFu;
    uint32_t base    = is_user ? USR_INST_BASE : (TRK_INST_BASE + (track << 21));
    return base + (s1 * CLIP_STRIDE) + (s2 << 10) + k_sub_off[sub];
}

/* Hook for ParamEngine::LookupGroup (0x01015884).
 * Returns 1 and writes synthetic map_idx if (grp, s1, s2) is a DrumInst group;
 * returns 0 to fall through to stock ROM SysExMap scan.
 */
int drum_sysex_lookup_group(uint32_t grp, uint32_t s1, uint32_t s2, uint32_t *out_idx) {
    if (s2 >= NUM_PADS) {
        return 0;
    }
    if (grp >= GRP_TRK_INST_FIRST && grp <= GRP_TRK_INST_LAST) {
        if (s1 >= NUM_CLIPS) {
            return 0;
        }
        uint32_t rel   = grp - GRP_TRK_INST_FIRST;
        uint32_t track = rel >> 2;
        uint32_t sub   = rel & 3u;
        *out_idx = SYNTH_IDX_FLAG | (sub << 24) | (track << 16) | (s1 << 8) | s2;
        return 1;
    }
    if (grp >= GRP_USR_INST_FIRST && grp <= GRP_USR_INST_LAST) {
        if (s1 >= NUM_USER_KITS) {
            return 0;
        }
        uint32_t sub = grp - GRP_USR_INST_FIRST;
        *out_idx = SYNTH_IDX_FLAG | (1u << 26) | (sub << 24) | (s1 << 8) | s2;
        return 1;
    }
    return 0;
}

/* Locate the lowest-address DrumInst block overlapping [addr, req_end) within
 * Track range [38..3F] or User range [54..57]. Returns 1 if matched, else 0.
 */
static int find_druminst_entry(uint32_t addr, uint32_t req_end, SysExMapEntry *out) {
    if (addr >= TRK_INST_BASE && addr < TRK_INST_LIMIT) {
        uint32_t rel   = addr - TRK_INST_BASE;
        uint32_t track = rel >> 21;
        uint32_t t_off = rel & (TRK_BANK_STRIDE - 1u);
        uint32_t clip  = t_off / CLIP_STRIDE;
        uint32_t pad   = 0u;
        uint32_t sub   = 0u;

        if (clip >= NUM_CLIPS) {
            track++;
            clip = 0u;
        } else {
            uint32_t c_off = t_off - (clip * CLIP_STRIDE);
            pad = c_off >> 10;
            if (pad >= NUM_PADS) {
                pad = 0u;
                clip++;
                if (clip >= NUM_CLIPS) {
                    clip = 0u;
                    track++;
                }
            } else {
                uint32_t p_off = c_off & (PAD_STRIDE - 1u);
                sub = 4u;
                for (uint32_t i = 0u; i < 4u; i++) {
                    if (p_off < (uint32_t)k_sub_off[i] + (uint32_t)k_sub_size[i]) {
                        sub = i;
                        break;
                    }
                }
                if (sub >= 4u) {
                    sub = 0u;
                    pad++;
                    if (pad >= NUM_PADS) {
                        pad = 0u;
                        clip++;
                        if (clip >= NUM_CLIPS) {
                            clip = 0u;
                            track++;
                        }
                    }
                }
            }
        }

        if (track >= NUM_TRACKS) {
            return 0;
        }
        uint32_t blk_start = TRK_INST_BASE + (track << 21) + (clip * CLIP_STRIDE)
                           + (pad << 10) + k_sub_off[sub];
        if (blk_start >= req_end) {
            return 0;
        }
        out->addr  = blk_start;
        out->size  = k_sub_size[sub];
        out->grp   = (uint16_t)(GRP_TRK_INST_FIRST + (track << 2) + sub);
        out->s1    = (uint16_t)clip;
        out->s2    = (uint8_t)pad;
        out->flags = 0u;
        return 1;
    }

    if (addr >= USR_INST_BASE && addr < USR_INST_LIMIT) {
        uint32_t rel = addr - USR_INST_BASE;
        uint32_t kit = rel / CLIP_STRIDE;
        uint32_t pad = 0u;
        uint32_t sub = 0u;

        if (kit >= NUM_USER_KITS) {
            return 0;
        }
        uint32_t c_off = rel - (kit * CLIP_STRIDE);
        pad = c_off >> 10;
        if (pad >= NUM_PADS) {
            pad = 0u;
            kit++;
        } else {
            uint32_t p_off = c_off & (PAD_STRIDE - 1u);
            sub = 4u;
            for (uint32_t i = 0u; i < 4u; i++) {
                if (p_off < (uint32_t)k_sub_off[i] + (uint32_t)k_sub_size[i]) {
                    sub = i;
                    break;
                }
            }
            if (sub >= 4u) {
                sub = 0u;
                pad++;
                if (pad >= NUM_PADS) {
                    pad = 0u;
                    kit++;
                }
            }
        }

        if (kit >= NUM_USER_KITS) {
            return 0;
        }
        uint32_t blk_start = USR_INST_BASE + (kit * CLIP_STRIDE)
                           + (pad << 10) + k_sub_off[sub];
        if (blk_start >= req_end) {
            return 0;
        }
        out->addr  = blk_start;
        out->size  = k_sub_size[sub];
        out->grp   = (uint16_t)(GRP_USR_INST_FIRST + sub);
        out->s1    = (uint16_t)kit;
        out->s2    = (uint8_t)pad;
        out->flags = 0u;
        return 1;
    }

    return 0;
}

/* Hook for ParamEngine::LookupAddr (0x01015F14).
 * Return values:
 *    1 : Matched DrumInst entry; outputs populated identically to stock 0x01015F14.
 *    0 : Address was in DrumInst range but no whole parameter fit in remaining length.
 *   -1 : Address not in DrumInst range; trampoline falls through to stock 0x01015F20.
 */
int drum_sysex_lookup_addr(
    const ParamEngine *eng,
    uint32_t *p_addr,
    uint32_t *p_len,
    uint8_t **p_data,
    const SysExMapEntry **p_out_entry,
    uint16_t *p_out_pid
) {
    uint32_t addr = *p_addr;
    uint32_t len  = *p_len;

    if (!((addr >= TRK_INST_BASE && addr < TRK_INST_LIMIT) ||
          (addr >= USR_INST_BASE && addr < USR_INST_LIMIT))) {
        return -1;
    }
    if (len == 0u) {
        return 0;
    }

    uint32_t req_end = addr + len;
    if (req_end < addr) {
        req_end = 0xFFFFFFFFu;
    }
    if (!find_druminst_entry(addr, req_end, &g_synth_entry)) {
        /* If request extends beyond DrumInst bank into stock space (e.g., 40 00 00 00),
         * let stock scan handle it. */
        if (req_end > TRK_INST_LIMIT && addr < TRK_INST_LIMIT) {
            return -1;
        }
        return 0;
    }

    *p_out_entry = &g_synth_entry;

    /* Skip leading gap before block start */
    if (addr < g_synth_entry.addr) {
        uint32_t skip = g_synth_entry.addr - addr;
        addr += skip;
        len  -= skip;
        *p_addr = addr;
        *p_len  = len;
        if (*p_data != (uint8_t *)0) {
            *p_data += skip;
        }
    }

    /* Resolve starting parameter ID from BlockRange[GroupDesc[grp].blk] */
    uint32_t blk_idx = eng->group_desc[(uint32_t)g_synth_entry.grp * 4u + 3u] & 0xFFFFu;
    uint16_t pid     = eng->block_range[blk_idx * 3u];
    uint32_t cur     = g_synth_entry.addr;

    while (cur < addr) {
        uint32_t psz = (uint32_t)(eng->param_desc[(uint32_t)pid * 16u + 14u] >> 4);
        cur += psz;
        pid++;
    }
    *p_out_pid = pid;

    /* If request landed mid-parameter, advance to next parameter boundary (matches 0x01015FBE) */
    if (cur > addr) {
        uint32_t align = cur - addr;
        addr += align;
        *p_addr = addr;
        if (len <= align) {
            return 0;
        }
        len -= align;
        *p_len = len;
        if (*p_data != (uint8_t *)0) {
            *p_data += align;
        }
    }

    /* Clamp remaining length to end of this block */
    uint32_t blk_end = g_synth_entry.addr + (uint32_t)g_synth_entry.size;
    if (addr + len > blk_end) {
        *p_len = blk_end - addr;
    }
    return 1;
}
