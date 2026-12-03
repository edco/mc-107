/*
 * MC-107 Drum Pad Bank / Octave Shifting (All 88 Zen-Core DrumInst Slots)
 *
 * Linked into SDRAM0_FREE (0x60FC_5000..0x60FC_5FFF), leaving 0x60FC_3400..0x60FC_4FFF
 * reserved for drum_sysex.c:
 *   DRUM-BANK-BSS   (BSS)  : 0x60FC_5000 (256 B)   — DrumBankState (g_dbank)
 *   DRUM-BANK-CODE  (CODE) : 0x60FC_5100 (3,584 B) — bank resolver, event & LCD hooks
 *   DRUM-BANK-TRAMPS(CODE) : 0x60FC_5F00 (256 B)   — Thumb-2 trampolines
 *
 * Behavior (Drum tracks only; Tone and Looper tracks are untouched):
 *   - Hold NOTE + '<' (MEAS_L) : Bank down (-1..+5, per track)
 *   - Hold NOTE + '>' (MEAS_R) : Bank up   (-1..+5, per track)
 *   - Hold NOTE + '<' + '>'    : Reset active Drum track to Bank 0 (STD GM Kit)
 *
 * Banks (every bank maps all 16 pads to valid Zen-Core DrumInst slots 21..108 / A0..C8):
 *   -1 (B-1) : Chromatic A0..C2  (MIDI 21..36, bottom Pads 9-16 = 21..28, top Pads 1-8 = 29..36)
 *    0 (STD) : Exact stock Roland GM 16-pad layout (default, 100% backwards-compatible)
 *   +1 (B+1) : Chromatic C2..D#3 (MIDI 36..51, bottom Pads 9-16 = 36..43, top Pads 1-8 = 44..51)
 *   +2 (B+2) : Chromatic E3..G4  (MIDI 52..67)
 *   +3 (B+3) : Chromatic G#4..B5 (MIDI 68..83)
 *   +4 (B+4) : Chromatic C6..D#7 (MIDI 84..99)
 *   +5 (B+5) : Chromatic A6..C8  (MIDI 93..108, reaches top slot C8)
 *
 * Visual cues:
 *   - 750 ms LCD popup on bank change ("DRUM: STD KIT" / "DRUM B+2: E3-G4")
 *   - Persistent 3-char badge ("B-1", "B+1".."B+5") in columns 7..9 of Home & Pad/Note LCD
 *   - KIT EDIT MENU stays 18/19 items (PAD 1..16 of active bank + SETTING + MULTI FX),
 *     displaying "KIT EDIT [B+2]:" when shifted and exact MIDI note name "(E3)" on each PAD item.
 */

#include <stdint.h>

typedef struct {
    int16_t type;
    int16_t arg1;
    int16_t arg2;
    int16_t arg3;
} UiEvent;

#define FW_FN(type, addr) ((type)((addr) | 1u))

#define fw_is_btn_pressed       FW_FN(int  (*)(int),                            0x6001CBD8u)
#define fw_get_active_screen    FW_FN(int  (*)(void),                           0x6001CC44u)
#define fw_ui_request_redraw    FW_FN(void (*)(void),                           0x6001D884u)
#define fw_ui_dispatch_event    FW_FN(void (*)(UiEvent *),                      0x6001DA18u)
#define fw_seq_set_active_note  FW_FN(void (*)(void *, uint8_t),                0x60031B18u)
#define fw_lcd_draw_str         FW_FN(void (*)(void *, int, int, const char *), 0x6003CB9Eu)
#define fw_lcd_set_title        FW_FN(void (*)(void *, const char *),           0x6003CDE8u)
#define fw_get_trk_type         FW_FN(int  (*)(int),                            0x60050D70u)
#define fw_show_popup           FW_FN(void (*)(void *, const char *, int, int), 0x600961A8u)
#define fw_led_refresh_all      FW_FN(void (*)(void *),                         0x60097A02u)
#define fw_get_ui_state         FW_FN(int  (*)(int),                            0x6009BFCCu)
#define fw_set_ui_state         FW_FN(void (*)(int, int),                       0x6009BFDCu)

#define FW_SEQ_MGR              ((void *)0x602F22ECu)
#define FW_POPUP_MGR            ((void *)0x602CBB58u)
#define FW_LED_MGR              ((void *)0x605C4E10u)
#define FW_KITEDIT_IDX          (*(const volatile uint32_t *)0x602D1110u)
#define CUR_TRACK_VAR           (*(const volatile uint32_t *)0x60FC03FCu)

/* Event types */
#define EV_BTN_DOWN             5
#define EV_BTN_UP               6

/* Physical key IDs */
#define KEY_SHIFT               0x00
#define KEY_MEAS_L              0x03
#define KEY_MEAS_R              0x04
#define KEY_NOTE                0x14

/* UI state IDs */
#define UI_CUR_DRUM_PAD         0x63
#define UI_NOTE_TAP_ARMED       0xB9

/* Bank range: -1 (B-1), 0 (STD), +1..+5 (B+1..B+5) */
#define DRUM_BANK_MIN           (-1)
#define DRUM_BANK_MAX           (5)

typedef struct {
    int8_t  bank[8];        /* +0x00: active drum bank per track (-1..+5, 0 = STD) */
    uint8_t suppress_l_up;  /* +0x08: '<' currently held from NOTE+'<' combo */
    uint8_t suppress_r_up;  /* +0x09: '>' currently held from NOTE+'>' combo */
    uint8_t note_deferred;  /* +0x0A: NOTE down deferred inside Drum submenu */
    uint8_t note_combo_used;/* +0x0B: 1 = NOTE+'<'/'>' fired while note_deferred */
    uint8_t pad[4];
} DrumBankState;

__attribute__((section(".drum_bank_state"))) DrumBankState g_dbank;

/* Exact stock Roland MC-101 GM 16-pad note layout (0x602277C0):
 *   Top row    (Pads 1..8,  idx 0..7)  : C#2, D#2, F#2, A#2, C#3, D#3, F#3, G#3
 *   Bottom row (Pads 9..16, idx 8..15) : C2,  D2,  F2,  A2,  C3,  D4,  D#4, E4
 */
static const uint8_t k_stock_drum_notes[16] = {
    37u, 39u, 42u, 46u, 49u, 51u, 54u, 56u,
    36u, 38u, 41u, 45u, 48u, 62u, 63u, 64u,
};

/* Base MIDI note for each bank index (bank + 1 => 0..6); index 1 (STD) unused */
static const uint8_t k_bank_base_note[7] = {
    21u, /* -1 (B-1): 21..36  (A0..C2)  */
     0u, /*  0 (STD): stock GM layout    */
    36u, /* +1 (B+1): 36..51  (C2..D#3) */
    52u, /* +2 (B+2): 52..67  (E3..G4)  */
    68u, /* +3 (B+3): 68..83  (G#4..B5) */
    84u, /* +4 (B+4): 84..99  (C6..D#7) */
    93u, /* +5 (B+5): 93..108 (A6..C8)  */
};

static const char k_bank_badge[7][4] = {
    "B-1", "STD", "B+1", "B+2", "B+3", "B+4", "B+5",
};

static const char *const k_bank_popup[7] = {
    "DRUM B-1: A0-C2",
    "DRUM: STD KIT",
    "DRUM B+1: C2-D#3",
    "DRUM B+2: E3-G4",
    "DRUM B+3: G#4-B5",
    "DRUM B+4: C6-D#7",
    "DRUM B+5: A6-C8",
};

static const char *const k_kit_hdr[7] = {
    "KIT EDIT [B-1]: ",
    "KIT EDIT MENU:",
    "KIT EDIT [B+1]: ",
    "KIT EDIT [B+2]: ",
    "KIT EDIT [B+3]: ",
    "KIT EDIT [B+4]: ",
    "KIT EDIT [B+5]: ",
};

static const char k_note_names[12][3] = {
    "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B",
};

static uint32_t get_cur_track(void) {
    uint32_t t = CUR_TRACK_VAR;
    return (t < 8u) ? t : 0u;
}

static int get_track_bank(uint32_t trk) {
    if (trk >= 8u) return 0;
    int b = (int)g_dbank.bank[trk];
    if (b < DRUM_BANK_MIN || b > DRUM_BANK_MAX) return 0;
    return b;
}

/*
 * Hooked at 0x6003744C (replaces stock fw_pad_to_note(void *ui_mgr, int pad)).
 * Also called by our trampolines for SEQ step toggle, CLEAR+PAD, and NOTE+PAD Mute.
 */
__attribute__((noinline))
int drum_bank_pad_to_note(void *ui_mgr, int pad) {
    (void)ui_mgr;
    if (pad < 0 || pad > 15) {
        pad &= 15;
    }
    uint32_t trk = get_cur_track();
    int bank = get_track_bank(trk);
    if (bank == 0) {
        return (int)k_stock_drum_notes[pad];
    }
    /* Match MC-101 standard pad layout: bottom row (Pads 9-16, idx 8..15) = lower 8,
     * top row (Pads 1-8, idx 0..7) = upper 8. */
    int slot = (pad >= 8) ? (pad - 8) : (pad + 8);
    int note = (int)k_bank_base_note[bank + 1] + slot;
    if (note < 21) note = 21;
    if (note > 108) note = 108;
    return note;
}

static int is_main_play_screen(int scr) {
    /* Main play screens where NOTE Down arms NOTE+PAD Mute / NOTE+VALUE Velocity
     * without closing a menu: CLIP(0x1C), SEQ(0x1E), NOTE(0x20), SCAT(0x21),
     * HOME(0x32), and Track/Clip select(0x36). Every other screen (KIT EDIT 0x33,
     * PAD EDIT 0x34, SHIFT+PAD 0x47, WAVE 0x4A, SMPL EDIT 0x5D, SMPL CHOP 0x68, ...)
     * defers NOTE Down so NOTE+'<'/'>' updates the bank live without exiting. */
    return (scr == 0x1C || scr == 0x1E || scr == 0x20 ||
            scr == 0x21 || scr == 0x32 || scr == 0x36);
}

static void dispatch_btn(int16_t type, int16_t key) {
    UiEvent e;
    e.type = type;
    e.arg1 = key;
    e.arg2 = 0;
    e.arg3 = 0;
    fw_ui_dispatch_event(&e);
}

/*
 * Called by tramp_drum_dispatch before nav_dispatch_event at 0x6001DE66.
 * Returns 1 if the event was consumed, 0 to pass through to nav_dispatch_event.
 */
__attribute__((noinline))
int drum_bank_handle_event(UiEvent *ev) {
    if (!ev) return 0;

    int16_t type = ev->type;
    int16_t key  = ev->arg1;

    /* 1. Defer NOTE Down inside Drum submenus (KIT EDIT, BROWSER, PAD EDIT, etc.)
     *    so holding NOTE + '<'/'>' updates the bank live without exiting the menu.
     *    Standalone NOTE tap replays NOTE Down on release to preserve stock exit. */
    if (type == EV_BTN_DOWN && key == KEY_NOTE) {
        if (!fw_is_btn_pressed(KEY_SHIFT)) {
            uint32_t trk = get_cur_track();
            if (fw_get_trk_type((int)trk) == 1 &&
                !is_main_play_screen(fw_get_active_screen())) {
                g_dbank.note_deferred   = 1u;
                g_dbank.note_combo_used = 0u;
                return 1;
            }
        }
        return 0;
    }

    if (type == EV_BTN_UP && key == KEY_NOTE && g_dbank.note_deferred) {
        uint8_t used = g_dbank.note_combo_used;
        g_dbank.note_deferred   = 0u;
        g_dbank.note_combo_used = 0u;
        if (used) {
            return 1; /* Stay inside submenu */
        }
        /* Plain NOTE tap: replay deferred NOTE Down, then let NOTE Up pass through */
        dispatch_btn(EV_BTN_DOWN, KEY_NOTE);
        return 0;
    }

    /* 2. Swallow matching '<'/'>' releases from NOTE+'<'/'>' combos */
    if (type == EV_BTN_UP) {
        if (key == KEY_MEAS_L && g_dbank.suppress_l_up) {
            g_dbank.suppress_l_up = 0u;
            return 1;
        }
        if (key == KEY_MEAS_R && g_dbank.suppress_r_up) {
            g_dbank.suppress_r_up = 0u;
            return 1;
        }
        return 0;
    }

    /* 3. If another button is pressed while NOTE is deferred (not '<'/'>'), flush NOTE Down */
    if (type == EV_BTN_DOWN && g_dbank.note_deferred &&
        key != KEY_MEAS_L && key != KEY_MEAS_R) {
        if (!g_dbank.note_combo_used) {
            g_dbank.note_deferred = 0u;
            dispatch_btn(EV_BTN_DOWN, KEY_NOTE);
        }
        return 0;
    }

    if (type != EV_BTN_DOWN || (key != KEY_MEAS_L && key != KEY_MEAS_R)) {
        return 0;
    }

    int note_held = g_dbank.note_deferred || fw_is_btn_pressed(KEY_NOTE);
    if (!note_held || fw_is_btn_pressed(KEY_SHIFT)) {
        return 0;
    }

    uint32_t trk = get_cur_track();
    if (fw_get_trk_type((int)trk) != 1) {
        /* Only active on Drum tracks */
        return 0;
    }

    /* Disarm NOTE release mode-switch (same as stock NOTE+PAD Mute & NOTE+VALUE) */
    if (g_dbank.note_deferred) {
        g_dbank.note_combo_used = 1u;
    } else {
        fw_set_ui_state(UI_NOTE_TAP_ARMED, 0);
    }

    /* Check if the opposite arrow key is already held BEFORE setting our own suppress flag
     * (note: consumed arrow keys are not set in FW_BTN_BITMAP, so check suppress_*_up too!). */
    int other_held = (key == KEY_MEAS_L)
        ? (g_dbank.suppress_r_up || fw_is_btn_pressed(KEY_MEAS_R))
        : (g_dbank.suppress_l_up || fw_is_btn_pressed(KEY_MEAS_L));

    if (key == KEY_MEAS_L) {
        g_dbank.suppress_l_up = 1u;
    } else {
        g_dbank.suppress_r_up = 1u;
    }

    int cur = get_track_bank(trk);
    if (other_held) {
        /* NOTE + '<' + '>' resets to Bank 0 (STD GM Kit) */
        cur = 0;
    } else if (key == KEY_MEAS_L) {
        if (cur > DRUM_BANK_MIN) cur--;
    } else {
        if (cur < DRUM_BANK_MAX) cur++;
    }
    g_dbank.bank[trk] = (int8_t)cur;

    /* Immediately resync active SEQ drum lane note, Pad LEDs, and LCD */
    int cur_pad = fw_get_ui_state(UI_CUR_DRUM_PAD);
    int note = drum_bank_pad_to_note((void *)0, cur_pad);
    fw_seq_set_active_note(FW_SEQ_MGR, (uint8_t)note);
    fw_led_refresh_all(FW_LED_MGR);
    fw_ui_request_redraw();
    fw_show_popup(FW_POPUP_MGR, k_bank_popup[cur + 1], 750, 0);
    return 1;
}

/*
 * Hooked at 0x6006A344 (SHIFT+PAD Sound/Browser screen Line 1:
 *   "BROWSER:  %cPAD%02d" or "EDIT   :  %cPAD%02d").
 * Replaces prefix with "BRWS B+2: " / "EDIT B+2: " (16 chars) when Drum bank != 0.
 */
__attribute__((noinline))
void drum_bank_browser_lcd_hook(void *widget, int x, int y, char *buf) {
    if (widget && buf) {
        uint32_t mode = *(const volatile uint32_t *)((const uint8_t *)widget + 0x9F0u);
        if (mode == 3u) {
            uint32_t trk = get_cur_track();
            int bank = get_track_bank(trk);
            if (bank != 0) {
                const char *b = k_bank_badge[bank + 1];
                if (buf[0] == 'E') {
                    /* "EDIT   :  \x01PAD09" -> "EDIT B+2: \x01PAD09" */
                    buf[4] = ' ';
                    buf[5] = b[0];
                    buf[6] = b[1];
                    buf[7] = b[2];
                    buf[8] = ':';
                    buf[9] = ' ';
                } else if (buf[0] == 'B') {
                    /* "BROWSER:  \x01PAD09" -> "BRWS B+2: \x01PAD09" */
                    buf[0] = 'B';
                    buf[1] = 'R';
                    buf[2] = 'W';
                    buf[3] = 'S';
                    buf[4] = ' ';
                    buf[5] = b[0];
                    buf[6] = b[1];
                    buf[7] = b[2];
                    buf[8] = ':';
                    buf[9] = ' ';
                }
            }
        }
    }
    fw_lcd_draw_str(widget, x, y, buf);
}

/*
 * Hooked at 0x6009E758 (Home Screen top line: "%cT%d-%02d:    %s")
 * and 0x60047354 (Drum Pad/Note/Seq top line: "%cT%d-%02d:   %cPAD%2d").
 * Stamps the 3-char bank badge ("B-1", "B+1".."B+5") into columns 7..9 when shifted.
 */
__attribute__((noinline))
void drum_bank_lcd_badge_hook(void *widget, int x, int y, char *buf) {
    if (widget && buf && buf[6] == ':') {
        uint32_t trk = *(const volatile uint32_t *)((const uint8_t *)widget + 0x9F0u);
        if (trk < 8u && fw_get_trk_type((int)trk) == 1) {
            int bank = get_track_bank(trk);
            if (bank != 0) {
                const char *b = k_bank_badge[bank + 1];
                buf[7] = b[0];
                buf[8] = b[1];
                buf[9] = b[2];
            }
        }
    }
    fw_lcd_draw_str(widget, x, y, buf);
}

/*
 * Hooked at 0x60064FA2 (KIT EDIT MENU Line 1 title: "KIT EDIT MENU:").
 */
__attribute__((noinline))
void drum_bank_kitedit_hdr_hook(void *widget, const char *title) {
    uint32_t trk = get_cur_track();
    int bank = get_track_bank(trk);
    if (bank != 0) {
        title = k_kit_hdr[bank + 1];
    }
    fw_lcd_set_title(widget, title);
}

/*
 * Hooked at 0x6006502E (KIT EDIT MENU Line 2 item: "<icon>PAD 1          ").
 * For PAD 1..16 (idx 0..15), appends the resolved MIDI note name e.g. "(C2)" / "(D#3)".
 */
__attribute__((noinline))
void drum_bank_kitedit_item_hook(void *widget, int x, int y, char *buf) {
    uint32_t idx = FW_KITEDIT_IDX;
    if (idx < 16u && buf) {
        int note = drum_bank_pad_to_note((void *)0, (int)idx);
        int oct = (note / 12) - 1; /* Roland convention: MIDI 36 = C2, MIDI 60 = C4, MIDI 21 = A0, MIDI 108 = C8 */
        const char *nm = k_note_names[note % 12];
        char out[17];
        int p = 0;

        out[p++] = buf[0]; /* preserve stock icon byte (0x02) */
        out[p++] = 'P';
        out[p++] = 'A';
        out[p++] = 'D';
        out[p++] = ' ';
        uint32_t pad_num = idx + 1u;
        if (pad_num >= 10u) {
            out[p++] = '1';
            out[p++] = (char)('0' + (pad_num - 10u));
        } else {
            out[p++] = (char)('0' + pad_num);
        }
        while (p < 9) {
            out[p++] = ' ';
        }
        out[p++] = '(';
        out[p++] = nm[0];
        if (nm[1] != '\0') {
            out[p++] = nm[1];
        }
        out[p++] = (char)('0' + oct);
        out[p++] = ')';
        while (p < 16) {
            out[p++] = ' ';
        }
        out[16] = '\0';
        fw_lcd_draw_str(widget, x, y, out);
        return;
    }
    fw_lcd_draw_str(widget, x, y, buf);
}
