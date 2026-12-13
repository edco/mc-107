/*
 * MC-107 Drum Pad Editor UX (Tone-Partial-Editor-Style 4-Knob Page Editor)
 *
 * Linked into SDRAM0_FREE (0x60FC_6000..0x60FC_7FFF), non-overlapping with
 * drum_sysex.c (0x60FC_3400..0x60FC_4FFF) and drum_bank.c (0x60FC_5000..0x60FC_5FFF):
 *   PEDIT-UX-BSS    (BSS)  : 0x60FC_6000 (256 B)   — PadEditState (g_pedit)
 *   PEDIT-UX-CODE   (CODE) : 0x60FC_6100 (7,424 B) — 36-page 4-knob Drum Pad editor
 *   KIT-EDIT-TBL    (DATA) : 0x60FC_7E00 (256 B)   — Relocated KIT EDIT MENU (+SMPL CHOP)
 *   PEDIT-UX-TRAMPS (CODE) : 0x60FC_7F00 (256 B)   — Thumb-2 hook trampolines
 *
 * Controls inside Screen 0x34 (PAD EDIT), matching stock Tone Partial Editor:
 *   - VALUE dial (or '<'/'>' in Nav Mode) : Scroll pages 01..36 (SHIFT+VALUE: +/-5 pages)
 *   - C1..C4 knobs                        : Direct absolute edit of page slots 1..4
 *                                           (500 ms 2-line popup: Param Name / Value)
 *   - Hold SOUND / FILTER / MOD / FX      : Maximize slot 1..4 on 16x2 LCD + VALUE dial
 *                                           for +/-1 precision (SHIFT+VALUE: +/-10)
 *   - SHIFT + SOUND / FILTER / MOD / FX   : Toggle WMT 1..4 EDIT Select ON/OFF
 *                                           (default all 4 ON; LEDs 11..14 stay lit)
 *   - CLEAR + SOUND / FILTER / MOD / FX   : Toggle WMT 1..4 Switch ON/OFF
 *                                           (holding CLEAR previews WMT Switch LEDs)
 *   - Pads 1..16 / NOTE+'<'/'>'           : Switch edited DrumInst across all 88 pads
 *                                           while preserving current page & WMT Edit mask
 */

#include <stdint.h>

typedef struct {
    int16_t grp;
    int16_t pid;
    int16_t inst;
    int16_t pad;
} PrmId;

typedef struct {
    int16_t type;
    int16_t arg1;
    int16_t arg2;
    int16_t arg3;
} UiEvent;

#define FW_FN(type, addr) ((type)((addr) | 1u))

#define fw_is_btn_pressed       FW_FN(int  (*)(int),                                          0x6001CBD8u)
#define fw_screen_redraw_now    FW_FN(void (*)(void),                                         0x6001D848u)
#define fw_ui_request_redraw    FW_FN(void (*)(void),                                         0x6001D884u)
#define fw_set_led              FW_FN(void (*)(int, int, int),                                0x6001E6B8u)
#define fw_pad_to_note          FW_FN(int  (*)(void *, int),                                  0x6003744Cu)
#define fw_prm_format_val       FW_FN(void (*)(void *, char *, const PrmId *, int),           0x600380D0u)
#define fw_prm_get              FW_FN(int  (*)(void *, const PrmId *),                        0x6003839Cu)
#define fw_prm_set              FW_FN(void (*)(void *, const PrmId *, int),                   0x600383C4u)
#define fw_prm_get_range        FW_FN(void (*)(void *, const PrmId *, int *, int *),          0x60038464u)
#define fw_list_redraw          FW_FN(void (*)(void *),                                       0x6003C6B6u)
#define fw_get_user_sample_id   FW_FN(int  (*)(int, int, int, int),                           0x60054AF0u)
#define fw_show_popup           FW_FN(void (*)(void *, const char *, int, int),               0x600961A8u)
#define fw_show_popup_2line     FW_FN(void (*)(void *, const char *, const char *, int, int), 0x60096298u)
#define fw_prm_id_init          FW_FN(void (*)(PrmId *, int, int, int),                       0x600996F8u)
#define fw_get_ui_state         FW_FN(int  (*)(int),                                          0x6009BFCCu)
#define fw_set_ui_state         FW_FN(void (*)(int, int),                                     0x6009BFDCu)
#define fw_get_param            FW_FN(int  (*)(int, int, int, int),                           0x6009CB2Cu)
#define fw_set_param            FW_FN(void (*)(int, int, int, int, int),                      0x6009CB9Cu)
#define fw_canvas_hide_cursor   FW_FN(void (*)(void *),                                       0x6009DC38u)
#define fw_canvas_draw          FW_FN(void (*)(void *, int, int, const char *),               0x6009DE0Eu)
#define fw_canvas_clear_row     FW_FN(void (*)(void *, int),                                  0x6009DE1Au)

#define FW_PRM_MGR              ((void *)0x602CADC4u)
#define FW_POPUP_MGR            ((void *)0x602CBB58u)
#define FW_UI_MGR               ((void *)0x60A94430u)
#define FW_LED_DIRTY_MASK       (*(volatile uint16_t *)0x605C4E10u)
#define FW_POPUP_ACTIVE_BYTE    (*(volatile uint8_t  *)0x602CBB4Cu)
#define FW_POPUP_MODE_WORD      (*(volatile uint32_t *)0x602CBB58u)

/* Physical key IDs */
#define KEY_SHIFT               0x00
#define KEY_PROJECT             0x01
#define KEY_SOUND               0x0B
#define KEY_FILTER              0x0C
#define KEY_MOD                 0x0D
#define KEY_FX                  0x0E
#define KEY_EXIT                0x10
#define KEY_ENTER               0x11
#define KEY_CLEAR               0x36

/* LED IDs for SOUND / FILTER / MOD / FX */
#define LED_SOUND               11

/* UI state IDs */
#define UI_CUR_DRUM_PAD         0x63
#define UI_KNOB_EDITOR_LOCK     0x8E  /* Suppresses ITCM track knob assign while C1..C4 are owned by editor */

/* Slot flags */
#define SF_NONE                 0x00u
#define SF_MULTI_WMT            0x01u  /* rel_pid is WMT field offset (0x00..0x16); applies to wmt_edit_mask */
#define SF_WMT_BANK             0x02u  /* hidden ('   ') when sibling WMT Type (rel_pid - 1) == 1 (SAMP) */
#define SF_WMT_TYPE             0x04u  /* triggers page redraw so BNK appears/hides immediately */
#define SF_ENV_MODE             0x08u  /* syncs TVA T4 (0x7F4) on User Sample pads (matches stock Scr 0x34) */
#define SF_ACTIVATE_PAD         0x10u  /* ensure KitPad.InstNum (+0xA0) != 0 when editing WMT on blank pads */

#define WMT_BASE_PID            0x1Au
#define WMT_STRIDE              0x17u
#define WMT_TYPE_SAMP           1

typedef struct {
    uint16_t    grp;        /* 0 = unused ('---') */
    uint8_t     rel_pid;    /* parameter ID (or WMT offset when SF_MULTI_WMT) */
    uint8_t     flags;      /* SF_* flags */
    char        abbr[4];    /* 3-char knob label + NUL (e.g. "LVL", "CUT") */
    const char *full_name;  /* full LCD name (<= 16 chars) for popup / maximized view */
} PadEditSlot;

typedef struct {
    const char  *title;     /* <= 9 chars (formatted as "%02d:%-9s %3s") */
    PadEditSlot  slots[4];
} PadEditPage;

typedef struct {
    uint8_t  active;        /* +0x00: 1 while Screen 0x34 is open (read by LED & event tramps) */
    uint8_t  led_mask;      /* +0x01: 4-bit LED mask for SOUND..FX (read by LED override tramp) */
    uint8_t  wmt_edit_mask; /* +0x02: 4-bit WMT 1..4 Edit Select mask (default 0x0F) */
    uint8_t  inited;        /* +0x03: 1 once wmt_edit_mask has been initialized to 0x0F */
    int8_t   max_slot;      /* +0x04: -1 = 4-knob page overview; 0..3 = holding SOUND..FX */
    uint8_t  page;          /* +0x05: active page index 0..35 */
    uint8_t  clear_held;    /* +0x06: 1 while CLEAR is held to preview WMT Switch LEDs */
    uint8_t  pad0;
    void    *scr_ptr;       /* +0x08: active Screen 0x34 instance */
    void    *list_ptr;      /* +0x0C: active ITEM_LIST_PRM* ([scr_ptr + 0xA08]) */
    char     pop_l1[20];    /* +0x10: static buffer for popup line 1 */
    char     pop_l2[20];    /* +0x24: static buffer for popup line 2 */
} PadEditState;

__attribute__((section(".pedit_state"))) PadEditState g_pedit;

#define EMPTY_SLOT  { 0u, 0u, SF_NONE, "   ", "" }
#define S(g,p,f,a,n) { (uint16_t)(g), (uint8_t)(p), (uint8_t)(f), a, n }

#define WMT_PAGES(n, base) \
    { "WMT" #n " 1/2", { \
        S(0xFA, (base) + 0x01, SF_WMT_TYPE | SF_ACTIVATE_PAD, "TYP", "WMT" #n " TYPE"), \
        S(0xFA, (base) + 0x02, SF_WMT_BANK | SF_ACTIVATE_PAD, "BNK", "WMT" #n " BANK"), \
        S(0xFA, (base) + 0x03, SF_ACTIVATE_PAD,               "WAV", "WMT" #n " WAVE"), \
        EMPTY_SLOT, \
    } }, \
    { "WMT" #n " 2/2", { \
        S(0xFA, (base) + 0x00, SF_ACTIVATE_PAD,               "SW ", "WMT" #n " SWITCH"), \
        S(0xFA, (base) + 0x09, SF_NONE,                       "CRS", "WMT" #n " COARSE"), \
        S(0xFA, (base) + 0x0A, SF_NONE,                       "FIN", "WMT" #n " FINE"), \
        S(0xFA, (base) + 0x0E, SF_NONE,                       "LVL", "WMT" #n " LEVEL"), \
    } }

static const PadEditPage k_pages[] = {
    /* 01..04: PAD EDIT (grp 0xF1) */
    { "PAD 1/4", {
        S(0xF1, 0x03, SF_NONE, "LVL", "PAD LEVEL"),
        S(0xF1, 0x04, SF_NONE, "PAN", "PAD PAN"),
        S(0xF1, 0x05, SF_NONE, "DLY", "DELAY SEND"),
        S(0xF1, 0x06, SF_NONE, "REV", "REVERB SEND"),
    } },
    { "PAD 2/4", {
        S(0xF1, 0x07, SF_NONE, "MUT", "MUTE GROUP"),
        S(0xF1, 0x08, SF_NONE, "OUT", "OUT ASSIGN"),
        S(0xF1, 0x09, SF_NONE, "KEY", "KEY OFFSET"),
        S(0xF1, 0x0A, SF_NONE, "FIN", "FINE OFFSET"),
    } },
    { "PAD 3/4", {
        S(0xF1, 0x0B, SF_NONE, "CUT", "CUTOFF OFFSET"),
        S(0xF1, 0x0C, SF_NONE, "RES", "RESO OFFSET"),
        EMPTY_SLOT,
        EMPTY_SLOT,
    } },
    { "PAD 4/4", {
        S(0xF1, 0x0D, SF_NONE, "ATK", "ATTACK OFFSET"),
        EMPTY_SLOT,
        S(0xF1, 0x0E, SF_NONE, "DEC", "DECAY OFFSET"),
        S(0xF1, 0x0F, SF_NONE, "REL", "RELEASE OFFSET"),
    } },

    /* 05..07: INST EDIT (grp 0xFA) */
    { "INST 1/3", {
        S(0xFA, 0x17, SF_NONE,     "VOC", "VOICE ASSIGN"),
        S(0xFA, 0x18, SF_ENV_MODE, "ENV", "ENV MODE"),
        S(0xFA, 0x19, SF_NONE,     "VEL", "WMT VELO CTRL"),
        S(0xFA, 0x11, SF_NONE,     "LVL", "INST LEVEL"),
    } },
    { "INST 2/3", {
        S(0xFA, 0x12, SF_NONE, "KEY", "SRC KEY"),
        S(0xFA, 0x13, SF_NONE, "FIN", "FINE TUNE"),
        S(0xFA, 0x14, SF_NONE, "RPT", "RANDOM PITCH"),
        EMPTY_SLOT,
    } },
    { "INST 3/3", {
        S(0xFA, 0x15, SF_NONE, "RPN", "RANDOM PAN"),
        S(0xFA, 0x16, SF_NONE, "APN", "ALT PAN DEPTH"),
        S(0xFA, 0x7E, SF_NONE, "SYN", "WAVE SYNC"),
        EMPTY_SLOT,
    } },

    /* 08..15: Per-Wave Core WMT1..4 (2 pages each, always individual per wave) */
    WMT_PAGES(1, 0x1A),
    WMT_PAGES(2, 0x31),
    WMT_PAGES(3, 0x48),
    WMT_PAGES(4, 0x5F),

    /* 16..19: Shared Multi-WMT pages (applies to all WMTs enabled in wmt_edit_mask) */
    { "WMT PAN", {
        S(0xFA, 0x05, SF_MULTI_WMT, "GAN", "WMT GAIN"),
        S(0xFA, 0x0B, SF_MULTI_WMT, "PAN", "WMT PAN"),
        S(0xFA, 0x0C, SF_MULTI_WMT, "RPN", "WMT RND PAN"),
        S(0xFA, 0x0D, SF_MULTI_WMT, "APN", "WMT ALT PAN"),
    } },
    { "WMT VELO", {
        S(0xFA, 0x13, SF_MULTI_WMT, "VLO", "WMT VELO LO"),
        S(0xFA, 0x14, SF_MULTI_WMT, "VHI", "WMT VELO HI"),
        S(0xFA, 0x15, SF_MULTI_WMT, "FLO", "WMT FADE LO"),
        S(0xFA, 0x16, SF_MULTI_WMT, "FHI", "WMT FADE HI"),
    } },
    { "WMT FXM", {
        S(0xFA, 0x06, SF_MULTI_WMT, "SW ", "WMT FXM SW"),
        S(0xFA, 0x07, SF_MULTI_WMT, "COL", "WMT FXM COLOR"),
        S(0xFA, 0x08, SF_MULTI_WMT, "DPT", "WMT FXM DEPTH"),
        EMPTY_SLOT,
    } },
    { "WMT DLY", {
        S(0xFA, 0x0F, SF_MULTI_WMT, "MOD", "WMT DLY MODE"),
        S(0xFA, 0x10, SF_MULTI_WMT, "SYN", "WMT DLY SYNC"),
        S(0xFA, 0x11, SF_MULTI_WMT, "NOT", "WMT DLY NOTE"),
        S(0xFA, 0x12, SF_MULTI_WMT, "TIM", "WMT DLY TIME"),
    } },

    /* 20..21: TVF / TVA (grp 0xFA) */
    { "TVF 1/2", {
        S(0xFA, 0x76, SF_NONE, "TYP", "FILTER TYPE"),
        S(0xFA, 0x77, SF_NONE, "CUT", "TVF CUTOFF"),
        S(0xFA, 0x7A, SF_NONE, "RES", "TVF RESONANCE"),
        S(0xFA, 0x79, SF_NONE, "VSN", "CUTOFF V-SENS"),
    } },
    { "TVF 2/2", {
        S(0xFA, 0x7C, SF_NONE, "LCV", "TVA LVL V-CRV"),
        S(0xFA, 0x78, SF_NONE, "CCV", "CUTOFF V-CRV"),
        S(0xFA, 0x7B, SF_NONE, "RVN", "RESO V-SENS"),
        S(0xFA, 0x7D, SF_NONE, "LVN", "TVA LVL V-SNS"),
    } },

    /* 22..26: PITCH ENV (grp 0x103) */
    { "P-ENV 1/5", {
        S(0x103, 0x00, SF_NONE, "DPT", "P-ENV DEPTH"),
        S(0x103, 0x01, SF_NONE, "VSN", "P-ENV V-SENS"),
        S(0x103, 0x0D, SF_NONE, "VCV", "P-ENV V-CURVE"),
        EMPTY_SLOT,
    } },
    { "P-ENV 2/5", {
        S(0x103, 0x02, SF_NONE, "T1V", "P-ENV T1 VELO"),
        EMPTY_SLOT,
        EMPTY_SLOT,
        S(0x103, 0x03, SF_NONE, "T4V", "P-ENV T4 VELO"),
    } },
    { "P-ENV 3/5", {
        S(0x103, 0x04, SF_NONE, "T1 ", "P-ENV TIME 1"),
        S(0x103, 0x05, SF_NONE, "T2 ", "P-ENV TIME 2"),
        S(0x103, 0x06, SF_NONE, "T3 ", "P-ENV TIME 3"),
        S(0x103, 0x07, SF_NONE, "T4 ", "P-ENV TIME 4"),
    } },
    { "P-ENV 4/5", {
        S(0x103, 0x09, SF_NONE, "L1 ", "P-ENV LEVEL 1"),
        S(0x103, 0x0A, SF_NONE, "L2 ", "P-ENV LEVEL 2"),
        S(0x103, 0x0B, SF_NONE, "L3 ", "P-ENV LEVEL 3"),
        S(0x103, 0x0C, SF_NONE, "L4 ", "P-ENV LEVEL 4"),
    } },
    { "P-ENV 5/5", {
        S(0x103, 0x08, SF_NONE, "L0 ", "P-ENV LEVEL 0"),
        EMPTY_SLOT,
        EMPTY_SLOT,
        EMPTY_SLOT,
    } },

    /* 27..31: TVF ENV (grp 0x10C) */
    { "F-ENV 1/5", {
        S(0x10C, 0x00, SF_NONE, "DPT", "F-ENV DEPTH"),
        S(0x10C, 0x02, SF_NONE, "VSN", "F-ENV V-SENS"),
        S(0x10C, 0x01, SF_NONE, "VCV", "F-ENV V-CURVE"),
        EMPTY_SLOT,
    } },
    { "F-ENV 2/5", {
        S(0x10C, 0x03, SF_NONE, "T1V", "F-ENV T1 VELO"),
        EMPTY_SLOT,
        EMPTY_SLOT,
        S(0x10C, 0x04, SF_NONE, "T4V", "F-ENV T4 VELO"),
    } },
    { "F-ENV 3/5", {
        S(0x10C, 0x05, SF_NONE, "T1 ", "F-ENV TIME 1"),
        S(0x10C, 0x06, SF_NONE, "T2 ", "F-ENV TIME 2"),
        S(0x10C, 0x07, SF_NONE, "T3 ", "F-ENV TIME 3"),
        S(0x10C, 0x08, SF_NONE, "T4 ", "F-ENV TIME 4"),
    } },
    { "F-ENV 4/5", {
        S(0x10C, 0x0A, SF_NONE, "L1 ", "F-ENV LEVEL 1"),
        S(0x10C, 0x0B, SF_NONE, "L2 ", "F-ENV LEVEL 2"),
        S(0x10C, 0x0C, SF_NONE, "L3 ", "F-ENV LEVEL 3"),
        S(0x10C, 0x0D, SF_NONE, "L4 ", "F-ENV LEVEL 4"),
    } },
    { "F-ENV 5/5", {
        S(0x10C, 0x09, SF_NONE, "L0 ", "F-ENV LEVEL 0"),
        EMPTY_SLOT,
        EMPTY_SLOT,
        EMPTY_SLOT,
    } },

    /* 32..34: TVA ENV (grp 0x115) */
    { "A-ENV 1/3", {
        S(0x115, 0x00, SF_NONE, "T1V", "A-ENV T1 VELO"),
        EMPTY_SLOT,
        EMPTY_SLOT,
        S(0x115, 0x01, SF_NONE, "T4V", "A-ENV T4 VELO"),
    } },
    { "A-ENV 2/3", {
        S(0x115, 0x02, SF_NONE, "T1 ", "A-ENV TIME 1"),
        S(0x115, 0x03, SF_NONE, "T2 ", "A-ENV TIME 2"),
        S(0x115, 0x04, SF_NONE, "T3 ", "A-ENV TIME 3"),
        S(0x115, 0x05, SF_NONE, "T4 ", "A-ENV TIME 4"),
    } },
    { "A-ENV 3/3", {
        S(0x115, 0x06, SF_NONE, "L1 ", "A-ENV LEVEL 1"),
        S(0x115, 0x07, SF_NONE, "L2 ", "A-ENV LEVEL 2"),
        S(0x115, 0x08, SF_NONE, "L3 ", "A-ENV LEVEL 3"),
        EMPTY_SLOT,
    } },

    /* 35..36: PAD EQ (grp 0xE8) */
    { "EQ GAIN", {
        S(0xE8, 0x07, SF_NONE, "SW ", "EQ SWITCH"),
        S(0xE8, 0x00, SF_NONE, "LOW", "EQ LOW GAIN"),
        S(0xE8, 0x01, SF_NONE, "MID", "EQ MID GAIN"),
        S(0xE8, 0x02, SF_NONE, "HI ", "EQ HIGH GAIN"),
    } },
    { "EQ FREQ", {
        S(0xE8, 0x06, SF_NONE, "MDQ", "EQ MID Q"),
        S(0xE8, 0x03, SF_NONE, "LOF", "EQ LOW FREQ"),
        S(0xE8, 0x04, SF_NONE, "MDF", "EQ MID FREQ"),
        S(0xE8, 0x05, SF_NONE, "HIF", "EQ HIGH FREQ"),
    } },
};

#define NUM_PAGES ((int)(sizeof(k_pages) / sizeof(k_pages[0])))

static const char k_note_names[12][3] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B",
};

static int get_live_note(void) {
    int pad = fw_get_ui_state(UI_CUR_DRUM_PAD);
    int note = fw_pad_to_note(FW_UI_MGR, pad);
    if (note < 21) note = 21;
    if (note > 108) note = 108;
    return note;
}

static int get_live_inst(void) {
    return get_live_note() - 21;
}

static int prm_get(int grp, int pid, int inst) {
    PrmId id;
    fw_prm_id_init(&id, grp, pid, inst);
    return fw_prm_get(FW_PRM_MGR, &id);
}

static void prm_set(int grp, int pid, int inst, int val) {
    PrmId id;
    fw_prm_id_init(&id, grp, pid, inst);
    fw_prm_set(FW_PRM_MGR, &id, val);
}

static void prm_range(int grp, int pid, int inst, int *lo, int *hi) {
    PrmId id;
    fw_prm_id_init(&id, grp, pid, inst);
    fw_prm_get_range(FW_PRM_MGR, &id, lo, hi);
}

static void prm_format_clean(int grp, int pid, int inst, int val, char *out, int out_max) {
    char raw[36];
    for (int i = 0; i < (int)sizeof(raw); i++) raw[i] = '\0';

    PrmId id;
    fw_prm_id_init(&id, grp, pid, inst);
    fw_prm_format_val(FW_PRM_MGR, raw, &id, val);
    raw[sizeof(raw) - 1] = '\0';

    /* Skip leading spaces */
    int s = 0;
    while (raw[s] == ' ') s++;

    /* Copy up to out_max - 1 chars */
    int d = 0;
    while (raw[s] != '\0' && d < out_max - 1) {
        out[d++] = raw[s++];
    }
    /* Trim trailing spaces */
    while (d > 0 && out[d - 1] == ' ') d--;
    out[d] = '\0';
}

static void copy_str_pad16(char *dst, const char *src) {
    int i = 0;
    if (src) {
        while (src[i] != '\0' && i < 16) {
            dst[i] = src[i];
            i++;
        }
    }
    while (i < 16) dst[i++] = ' ';
    dst[16] = '\0';
}

static void copy_str_z(char *dst, const char *src, int max_len) {
    int i = 0;
    if (src) {
        while (src[i] != '\0' && i < max_len - 1) {
            dst[i] = src[i];
            i++;
        }
    }
    dst[i] = '\0';
}

static void dismiss_popup(void) {
    if (FW_POPUP_MODE_WORD != 0u) {
        FW_POPUP_ACTIVE_BYTE = 0u;
        FW_POPUP_MODE_WORD = 0u;
    }
}

static int slot_is_active(const PadEditSlot *sl, int inst) {
    if (sl->grp == 0u) return 0;
    if ((sl->flags & SF_WMT_BANK) != 0u) {
        /* Hide Bank when this WMT layer's Type is SAMP (1) */
        if (prm_get(0xFA, (int)sl->rel_pid - 1, inst) == WMT_TYPE_SAMP) {
            return 0;
        }
    }
    return 1;
}

static int first_enabled_wmt(void) {
    uint8_t m = g_pedit.wmt_edit_mask;
    for (int w = 0; w < 4; w++) {
        if ((m & (1u << w)) != 0u) return w;
    }
    return -1;
}

static uint8_t read_wmt_switch_mask(int inst) {
    uint8_t mask = 0u;
    for (int w = 0; w < 4; w++) {
        int pid = (int)WMT_BASE_PID + w * (int)WMT_STRIDE;
        if (prm_get(0xFA, pid, inst) != 0) {
            mask |= (uint8_t)(1u << w);
        }
    }
    return mask;
}

static void pedit_sync_leds(int show_switch) {
    uint8_t mask = show_switch
        ? read_wmt_switch_mask(get_live_inst())
        : (uint8_t)(g_pedit.wmt_edit_mask & 0x0Fu);
    g_pedit.led_mask = mask;
    uint32_t bright = *(const volatile uint32_t *)0x602CDCBCu;
    uint32_t dim    = *(const volatile uint32_t *)0x602CDCC0u;
    for (int w = 0; w < 4; w++) {
        uint32_t col = ((mask & (1u << w)) != 0u) ? bright : dim;
        fw_set_led(LED_SOUND + w, 1, (int)col);
    }
}

static void ensure_kitpad_assigned(int inst) {
    if (inst < 0 || inst >= 88) return;
    if (prm_get(0xF1, 0x00, inst) == 0) {
        prm_set(0xF1, 0x00, inst, 1);
    }
}

static void sync_env_mode_tva_t4(int inst) {
    if (!g_pedit.scr_ptr) return;
    int trk  = *(const volatile int *)((const uint8_t *)g_pedit.scr_ptr + 0x9F8u);
    int clip = *(const volatile int *)((const uint8_t *)g_pedit.scr_ptr + 0x9FCu);
    if (fw_get_user_sample_id(clip, trk, 0, 0) <= 0) return;

    int env_mode = fw_get_param(trk + 0xFB,  0x8DF, inst, clip);
    int t4       = fw_get_param(trk + 0x116, 0x7F4, inst, clip);
    if (env_mode != 0) {
        if (t4 == 1023) {
            fw_set_param(trk + 0x116, 0x7F4, 0, inst, clip);
        }
    } else {
        if (t4 == 0) {
            fw_set_param(trk + 0x116, 0x7F4, 1023, inst, clip);
        }
    }
}

static void format_note3(int note, char out3[4]) {
    int oct = (note / 12) - 1;
    const char *nm = k_note_names[note % 12];
    if (nm[1] != '\0') {
        out3[0] = nm[0];
        out3[1] = nm[1];
        out3[2] = (char)('0' + oct);
    } else {
        out3[0] = ' ';
        out3[1] = nm[0];
        out3[2] = (char)('0' + oct);
    }
    out3[3] = '\0';
}

/*
 * Apply an absolute knob position (0..255) to slot `slot_idx` on the current page.
 * Returns 1 if a parameter was updated (and fills g_pedit.pop_l1 / pop_l2).
 */
static int apply_slot_knob(int slot_idx, int knob_val) {
    if (slot_idx < 0 || slot_idx > 3) return 0;
    const PadEditPage *pg = &k_pages[g_pedit.page];
    const PadEditSlot *sl = &pg->slots[slot_idx];
    int inst = get_live_inst();

    if (!slot_is_active(sl, inst)) {
        return 0;
    }

    if (knob_val < 0) knob_val = 0;
    if (knob_val > 255) knob_val = 255;

    if ((sl->flags & SF_MULTI_WMT) != 0u) {
        int ref_w = first_enabled_wmt();
        if (ref_w < 0) {
            copy_str_z(g_pedit.pop_l1, sl->full_name, (int)sizeof(g_pedit.pop_l1));
            copy_str_z(g_pedit.pop_l2, "NO WMT SELECTED", (int)sizeof(g_pedit.pop_l2));
            return 1;
        }
        int ref_pid = (int)WMT_BASE_PID + ref_w * (int)WMT_STRIDE + (int)sl->rel_pid;
        int lo = 0, hi = 0;
        prm_range(0xFA, ref_pid, inst, &lo, &hi);
        int nv = lo;
        if (hi > lo) {
            nv = lo + (knob_val * (hi - lo) + 127) / 255;
        }
        for (int w = 0; w < 4; w++) {
            if ((g_pedit.wmt_edit_mask & (1u << w)) != 0u) {
                int pid = (int)WMT_BASE_PID + w * (int)WMT_STRIDE + (int)sl->rel_pid;
                prm_set(0xFA, pid, inst, nv);
            }
        }
        int actual = prm_get(0xFA, ref_pid, inst);
        copy_str_z(g_pedit.pop_l1, sl->full_name, (int)sizeof(g_pedit.pop_l1));
        prm_format_clean(0xFA, ref_pid, inst, actual, g_pedit.pop_l2, (int)sizeof(g_pedit.pop_l2));
        return 1;
    }

    int lo = 0, hi = 0;
    prm_range((int)sl->grp, (int)sl->rel_pid, inst, &lo, &hi);
    int nv = lo;
    if (hi > lo) {
        nv = lo + (knob_val * (hi - lo) + 127) / 255;
    }
    prm_set((int)sl->grp, (int)sl->rel_pid, inst, nv);

    if ((sl->flags & SF_ACTIVATE_PAD) != 0u) {
        ensure_kitpad_assigned(inst);
    }
    if ((sl->flags & SF_ENV_MODE) != 0u) {
        sync_env_mode_tva_t4(inst);
    }
    if ((sl->flags & SF_WMT_TYPE) != 0u && g_pedit.list_ptr) {
        fw_list_redraw(g_pedit.list_ptr);
    }

    int actual = prm_get((int)sl->grp, (int)sl->rel_pid, inst);
    copy_str_z(g_pedit.pop_l1, sl->full_name, (int)sizeof(g_pedit.pop_l1));
    prm_format_clean((int)sl->grp, (int)sl->rel_pid, inst, actual, g_pedit.pop_l2, (int)sizeof(g_pedit.pop_l2));
    return 1;
}

/*
 * Step slot `slot_idx` relatively by `step` (used by VALUE dial while holding SOUND..FX).
 */
static void step_slot_rel(int slot_idx, int step) {
    if (slot_idx < 0 || slot_idx > 3 || step == 0) return;
    const PadEditPage *pg = &k_pages[g_pedit.page];
    const PadEditSlot *sl = &pg->slots[slot_idx];
    int inst = get_live_inst();

    if (!slot_is_active(sl, inst)) return;

    if ((sl->flags & SF_MULTI_WMT) != 0u) {
        for (int w = 0; w < 4; w++) {
            if ((g_pedit.wmt_edit_mask & (1u << w)) != 0u) {
                int pid = (int)WMT_BASE_PID + w * (int)WMT_STRIDE + (int)sl->rel_pid;
                int lo = 0, hi = 0;
                prm_range(0xFA, pid, inst, &lo, &hi);
                int cur = prm_get(0xFA, pid, inst);
                int nv = cur + step;
                if (nv < lo) nv = lo;
                if (nv > hi) nv = hi;
                if (nv != cur) {
                    prm_set(0xFA, pid, inst, nv);
                }
            }
        }
        return;
    }

    int lo = 0, hi = 0;
    prm_range((int)sl->grp, (int)sl->rel_pid, inst, &lo, &hi);
    int cur = prm_get((int)sl->grp, (int)sl->rel_pid, inst);
    int nv = cur + step;
    if (nv < lo) nv = lo;
    if (nv > hi) nv = hi;
    if (nv != cur) {
        prm_set((int)sl->grp, (int)sl->rel_pid, inst, nv);
        if ((sl->flags & SF_ACTIVATE_PAD) != 0u) {
            ensure_kitpad_assigned(inst);
        }
        if ((sl->flags & SF_ENV_MODE) != 0u) {
            sync_env_mode_tva_t4(inst);
        }
    }
}

/* =========================== Firmware Hooks =========================== */

/*
 * Hooked at 0x6004E15A (end of Screen 0x34 OnCreate, r4 = scr_ptr).
 */
__attribute__((noinline))
void pedit_on_create(void *scr) {
    if (!g_pedit.inited) {
        g_pedit.wmt_edit_mask = 0x0Fu; /* All 4 WMTs selected by default (Partial Editor parity) */
        g_pedit.page = 0u;
        g_pedit.inited = 1u;
    }
    if ((int)g_pedit.page >= NUM_PAGES) {
        g_pedit.page = 0u;
    }
    g_pedit.scr_ptr = scr;
    g_pedit.list_ptr = *(void *const *)((const uint8_t *)scr + 0xA08u);
    g_pedit.max_slot = -1;
    g_pedit.clear_held = (uint8_t)(fw_is_btn_pressed(KEY_CLEAR) ? 1u : 0u);
    g_pedit.active = 1u;
    fw_set_ui_state(UI_KNOB_EDITOR_LOCK, 1);

    pedit_sync_leds((int)g_pedit.clear_held);
    FW_LED_DIRTY_MASK |= 0xFFFFu;
    if (g_pedit.list_ptr) {
        fw_list_redraw(g_pedit.list_ptr);
    }
}

/*
 * Hooked at 0x6004E042 (tail of Screen 0x34 OnExit).
 */
__attribute__((noinline))
void pedit_on_exit(void) {
    g_pedit.active = 0u;
    g_pedit.max_slot = -1;
    g_pedit.clear_held = 0u;
    g_pedit.scr_ptr = (void *)0;
    g_pedit.list_ptr = (void *)0;
    fw_set_ui_state(UI_KNOB_EDITOR_LOCK, 0);
    FW_LED_DIRTY_MASK |= 0xFFFFu;
}

/*
 * Hooked at 0x6006D594 (ITEM_LIST_PRM::OnDraw).
 * Returns 1 if handled (skip stock OnDraw), 0 to run stock OnDraw.
 */
__attribute__((noinline))
int pedit_on_draw(void *list) {
    if (!g_pedit.active || list == (void *)0 || list != g_pedit.list_ptr) {
        return 0;
    }

    void *canvas = *(void *const *)((const uint8_t *)list + 0x60u);
    if (!canvas) return 1;

    fw_canvas_hide_cursor(canvas);
    fw_canvas_clear_row(canvas, 0);
    fw_canvas_clear_row(canvas, 1);

    int note = get_live_note();
    int inst = note - 21;
    const PadEditPage *pg = &k_pages[g_pedit.page];

    char line1[17];
    char line2[17];

    if (g_pedit.max_slot >= 0 && g_pedit.max_slot < 4) {
        const PadEditSlot *sl = &pg->slots[g_pedit.max_slot];
        if (!slot_is_active(sl, inst)) {
            copy_str_pad16(line1, "");
            copy_str_pad16(line2, "");
        } else {
            copy_str_pad16(line1, sl->full_name);
            if ((sl->flags & SF_MULTI_WMT) != 0u) {
                int ref_w = first_enabled_wmt();
                if (ref_w < 0) {
                    copy_str_pad16(line2, "NO WMT SELECTED");
                } else {
                    char vbuf[20];
                    int ref_pid = (int)WMT_BASE_PID + ref_w * (int)WMT_STRIDE + (int)sl->rel_pid;
                    int val = prm_get(0xFA, ref_pid, inst);
                    prm_format_clean(0xFA, ref_pid, inst, val, vbuf, (int)sizeof(vbuf));
                    copy_str_pad16(line2, vbuf);
                }
            } else {
                char vbuf[20];
                int val = prm_get((int)sl->grp, (int)sl->rel_pid, inst);
                prm_format_clean((int)sl->grp, (int)sl->rel_pid, inst, val, vbuf, (int)sizeof(vbuf));
                copy_str_pad16(line2, vbuf);
            }
        }
        fw_canvas_draw(canvas, 0, 0, line1);
        fw_canvas_draw(canvas, 0, 1, line2);
        return 1;
    }

    /* Normal 4-knob page overview:
     *   Row 1: "01:PAD 1/4    C2"  (2-digit page + ':' + 9-char title + ' ' + 3-char note)
     *   Row 2: "LVL PAN DLY REV "  (4 x 3-char knob labels at cols 0, 4, 8, 12)
     */
    int pnum = (int)g_pedit.page + 1;
    line1[0] = (char)('0' + (pnum / 10));
    line1[1] = (char)('0' + (pnum % 10));
    line1[2] = ':';

    const char *t = pg->title;
    int col = 3;
    while (*t != '\0' && col < 12) {
        line1[col++] = *t++;
    }
    while (col < 13) {
        line1[col++] = ' ';
    }
    char n3[4];
    format_note3(note, n3);
    line1[13] = n3[0];
    line1[14] = n3[1];
    line1[15] = n3[2];
    line1[16] = '\0';

    for (int s = 0; s < 4; s++) {
        const PadEditSlot *sl = &pg->slots[s];
        const char *ab = slot_is_active(sl, inst) ? sl->abbr : "   ";
        line2[s * 4 + 0] = ab[0];
        line2[s * 4 + 1] = ab[1];
        line2[s * 4 + 2] = ab[2];
        line2[s * 4 + 3] = ' ';
    }
    line2[16] = '\0';

    fw_canvas_draw(canvas, 0, 0, line1);
    fw_canvas_draw(canvas, 0, 1, line2);
    return 1;
}

/*
 * Hooked at 0x6004E1B6 (replaces Screen 0x34 OnDial).
 * Handles both physical VALUE dial and Button Nav Mode ('<'/'>' -> EV_DIAL).
 */
__attribute__((noinline))
int pedit_on_dial(void *scr, int dial_id, int delta) {
    (void)scr;
    if (dial_id != 0) return 0;

    int shift = fw_is_btn_pressed(KEY_SHIFT);

    if (g_pedit.max_slot >= 0 && g_pedit.max_slot < 4) {
        int step = delta * (shift ? 10 : 1);
        step_slot_rel((int)g_pedit.max_slot, step);
        dismiss_popup();
        if (g_pedit.list_ptr) {
            fw_list_redraw(g_pedit.list_ptr);
        }
        fw_screen_redraw_now();
        return 1;
    }

    int next = (int)g_pedit.page + delta * (shift ? 5 : 1);
    if (next < 0) next = 0;
    if (next >= NUM_PAGES) next = NUM_PAGES - 1;
    g_pedit.page = (uint8_t)next;

    dismiss_popup();
    if (g_pedit.list_ptr) {
        fw_list_redraw(g_pedit.list_ptr);
    }
    fw_screen_redraw_now();
    return 1;
}

/*
 * Hooked at 0x6004E2AE (Screen 0x34 OnKey).
 * Returns 1 if consumed, 0 to fall through to stock OnKey (EXIT, Pads 1..16).
 */
__attribute__((noinline))
int pedit_on_key_down(void *scr, int key) {
    (void)scr;

    if (key == KEY_CLEAR) {
        g_pedit.clear_held = 1u;
        pedit_sync_leds(1);
        return 1;
    }

    if (key >= KEY_SOUND && key <= KEY_FX) {
        int slot = key - KEY_SOUND;

        /* Check CLEAR (0x36 = SHIFT+PROJECT) BEFORE SHIFT (0x00), matching
         * stock Tone Partial Editor (0x60071538..0x600715C8), because SHIFT
         * is also held while pressing SHIFT+PROJECT+SOUND..FX. */
        if (fw_is_btn_pressed(KEY_CLEAR)) {
            /* CLEAR (SHIFT+PROJECT) + SOUND..FX: Toggle WMT 1..4 Switch ON/OFF */
            int inst = get_live_inst();
            int pid = (int)WMT_BASE_PID + slot * (int)WMT_STRIDE;
            int nv = (prm_get(0xFA, pid, inst) == 0) ? 1 : 0;
            prm_set(0xFA, pid, inst, nv);
            if (nv) ensure_kitpad_assigned(inst);
            pedit_sync_leds(1);

            /* "WMT 1 : ON" / "WMT 1 : OFF" */
            char *p = g_pedit.pop_l1;
            p[0] = 'W'; p[1] = 'M'; p[2] = 'T'; p[3] = ' ';
            p[4] = (char)('1' + slot);
            p[5] = ' '; p[6] = ':'; p[7] = ' ';
            if (nv) {
                p[8] = 'O'; p[9] = 'N'; p[10] = '\0';
            } else {
                p[8] = 'O'; p[9] = 'F'; p[10] = 'F'; p[11] = '\0';
            }
            fw_show_popup(FW_POPUP_MGR, p, 500, 0);
            if (g_pedit.list_ptr) {
                fw_list_redraw(g_pedit.list_ptr);
            }
            return 1;
        }

        if (fw_is_btn_pressed(KEY_SHIFT)) {
            /* SHIFT + SOUND..FX: Toggle WMT 1..4 Edit Select ON/OFF */
            g_pedit.wmt_edit_mask ^= (uint8_t)(1u << slot);
            int on = ((g_pedit.wmt_edit_mask & (1u << slot)) != 0u) ? 1 : 0;
            pedit_sync_leds(0);

            /* "WMT 1 EDIT: ON" / "WMT 1 EDIT: OFF" */
            char *p = g_pedit.pop_l1;
            p[0] = 'W'; p[1] = 'M'; p[2] = 'T'; p[3] = ' ';
            p[4] = (char)('1' + slot);
            p[5] = ' '; p[6] = 'E'; p[7] = 'D'; p[8] = 'I'; p[9] = 'T';
            p[10] = ':'; p[11] = ' ';
            if (on) {
                p[12] = 'O'; p[13] = 'N'; p[14] = '\0';
            } else {
                p[12] = 'O'; p[13] = 'F'; p[14] = 'F'; p[15] = '\0';
            }
            fw_show_popup(FW_POPUP_MGR, p, 500, 0);
            if (g_pedit.max_slot >= 0 && g_pedit.list_ptr) {
                fw_list_redraw(g_pedit.list_ptr);
            }
            return 1;
        }

        /* Plain hold SOUND..FX: Maximize slot 0..3 for precision VALUE dial edit */
        const PadEditSlot *sl = &k_pages[g_pedit.page].slots[slot];
        if (slot_is_active(sl, get_live_inst())) {
            g_pedit.max_slot = (int8_t)slot;
            dismiss_popup();
            if (g_pedit.list_ptr) {
                fw_list_redraw(g_pedit.list_ptr);
            }
            fw_screen_redraw_now();
        }
        return 1;
    }

    if (key == KEY_ENTER) {
        /* Swallow VALUE press so stock ITEM_LIST_PRM edit mode never activates */
        return 1;
    }

    return 0;
}

/*
 * Hooked at 0x6001D220 (physical EV_BTN_UP) and 0x6001E022 (virtual EV_BTN_UP, e.g. KEY_CLEAR 0x36).
 * Returns 1 if consumed (skips global EV_BTN_UP 0x6001E218), 0 to pass through.
 */
__attribute__((noinline))
int pedit_on_key_up(int key) {
    if (!g_pedit.active) return 0;

    if (key == KEY_CLEAR || key == KEY_PROJECT) {
        g_pedit.clear_held = (uint8_t)(fw_is_btn_pressed(KEY_CLEAR) ? 1u : 0u);
        pedit_sync_leds((int)g_pedit.clear_held);
        FW_LED_DIRTY_MASK |= 0xFFFFu;
        /* Return 0 (matching Tone Partial Editor 0x60071170) so global 0x6003470A
         * still runs virtual KEY_CLEAR (0x36) release when KEY_PROJECT (0x01) goes up! */
        return 0;
    }

    if (key >= KEY_SOUND && key <= KEY_FX) {
        int slot = key - KEY_SOUND;
        if (g_pedit.max_slot == (int8_t)slot) {
            g_pedit.max_slot = -1;
            dismiss_popup();
            if (g_pedit.list_ptr) {
                fw_list_redraw(g_pedit.list_ptr);
            }
            fw_screen_redraw_now();
        }
        /* Always swallow SOUND..FX release while in PAD EDIT so global handler won't fire */
        return 1;
    }

    return 0;
}

/*
 * Hooked at 0x6001CE08 (EV_KNOB screen dispatch, when g_pedit.active != 0).
 * Returns 1 if consumed (skips global track knob handler 0x6001E088), 0 to pass through.
 */
__attribute__((noinline))
int pedit_on_knob(const UiEvent *ev) {
    if (!g_pedit.active || !ev) return 0;

    int kid = (int)ev->arg1;
    if (kid < 7 || kid > 10) return 0;

    int slot = kid - 7;
    int kval = (int)ev->arg2;
    if (apply_slot_knob(slot, kval)) {
        if (g_pedit.max_slot >= 0) {
            if (g_pedit.list_ptr) {
                fw_list_redraw(g_pedit.list_ptr);
            }
            fw_screen_redraw_now();
        } else {
            fw_show_popup_2line(FW_POPUP_MGR, g_pedit.pop_l1, g_pedit.pop_l2, 500, 0);
        }
    }
    return 1;
}
