/* The PokéPark Pad (the pause menu in the park) and the save file screen,
 * for the Options tab drawn over them (options.c): whether the Pad
 * is open on its main page or the save file screen is up, and their
 * pictures, to draw the tab in.
 *
 * The Pad is a menu script (MenuScriptPauseMenu); its object's state is 5
 * while it's open, and the script sets a flag while its buttons can be
 * chosen, which it clears on going into one of them (Pikachu's Stats, the
 * Friend List, saving). Left and right do nothing there.
 *
 * The save file screen (four files, Arcade) is a menu script too, its
 * cursor in the script's object (hle_start_menu_cursor, for touches); it
 * is up while its Arcade plank is drawn (its texture, MaAtMenu, loaded for
 * drawing: GXLoadTexObj).
 *
 * The pictures are textures of Pause.brres, which stays loaded, and of the
 * start menu's Main.brres: found as each file is set up (ResTex::Init,
 * hle_prompts.c), and decoded when the menu first asks for them. */
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "host_input.h"

static uint32_t sPause;

/* MenuScriptPauseMenu::MenuScriptPauseMenu() */
void f_80122C60(ppc_t* c) {
    uint32_t self = c->r[3];
    f_80122C60_orig(c);
    sPause = self;
}

int hle_pause_main_page(void) {
    return sPause && LD32(sPause + 0x328) == 5 && (LD32(sPause + 0x32C) & 1);
}

static uint32_t sArcadeImage;
static uint64_t sArcadeDrawn; /* when, on the time base */

/* void GXLoadTexObjPreLoaded(GXTexObj* obj, GXTexRegion* region, GXTexMapID id):
 * each time a texture is drawn. The object (often a copy) holds the
 * image's physical address over 32 in its fourth word. */
void f_80222E00(ppc_t* c) {
    if (sArcadeImage && (LD32(c->r[3] + 0xC) & 0xFFFFFFu) == (sArcadeImage & 0x3FFFFFFFu) >> 5)
        sArcadeDrawn = ppc_timebase();
    f_80222E00_orig(c);
}

int hle_file_select_shown(void) { return sArcadeDrawn && ppc_timebase() - sArcadeDrawn < PPC_TB_HZ / 8; }

/* The start menu's screens worked by touch (input_android.c), and their
 * cursors, kept in the start menu script's (fscript) object: found by what
 * changed there as each was moved. Each screen is the script waiting at
 * its own place (+0 in the object, from its code), and the save file
 * screen while its Arcade plank is drawn, too.
 *   save files: row (0 and 1 the four files, 2 Arcade) and column
 *   Choose Your Picture: row (2) and column (4) of the pictures
 *   a file's menu: Play in PokePark, Password, Options
 *   Choose Your Picture's Yes/No ("Would you like to choose this
 *   Picture?"): +0x194 set with Yes highlighted, clear with No
 *   "New game created!" and its OK */
#define FILES_AT 0x2A38
#define PICTURE_AT 0x3070
#define PICTURE_YES_NO_AT 0x3854
#define FILE_MENU_AT 0x40E0
#define YES_NO_YES 0x194
#define CREATED_AT 0x3D4C
#define CURSOR_ROW 0x1CC
#define CURSOR_COLUMN 0x1D0
#define FILE_MENU_CURSOR 0x1E8
static uint32_t sStartScript;
static uint64_t sStartRun; /* when it last ran, on the time base */

/* The script between screens (+0x10 not 0 while it moves on: saving, or
 * one screen giving way to the next). */
int hle_start_menu_busy(void) {
    return sStartScript && ppc_timebase() - sStartRun <= PPC_TB_HZ / 8 && LD32(sStartScript + 0x10) != 0;
}

int hle_start_menu_cursor(int* row, int* column) {
    uint32_t at, r, c, n = 0, rows = 0, columns = 0;
    if (!sStartScript || ppc_timebase() - sStartRun > PPC_TB_HZ / 8) return 0;
    at = LD32(sStartScript) - LD32(sStartScript + 0x14);
    r =LD32(sStartScript + CURSOR_ROW);
    c = LD32(sStartScript + CURSOR_COLUMN);
    if (at == FILES_AT && hle_file_select_shown()) n = HLE_MENU_FILES, rows = 3, columns = 2;
    else if (at == PICTURE_AT) n = HLE_MENU_PICTURE, rows = 2, columns = 4;
    else if (at == FILE_MENU_AT) n = HLE_MENU_FILE, r = LD32(sStartScript + FILE_MENU_CURSOR), c = 0, rows = 3, columns = 1;
    else if (at == PICTURE_YES_NO_AT) n = HLE_MENU_YES_NO, r = 0, c = !LD32(sStartScript + YES_NO_YES), rows = 1, columns = 2;
    else if (at == CREATED_AT) n = HLE_MENU_OK, r = c = 0, rows = columns = 1;
    if (!n || r >= rows || c >= columns) return 0;
    *row = (int)r;
    *column = (int)c;
    /* The cursor still sliding over (+0x10 -1 meanwhile): no 2 taken yet. */
    if (LD32(sStartScript + 0x10) == ~0u) *row = *column = -1;
    return (int)n;
}

/* The Pad's Yes/Nos ("Would you like to save a record of your
 * adventure?", "Would you like to quit the game?"), its script's own: the
 * script waiting at its place, in a routine whose call returns to
 * PAD_YES_NO_RETURN in its code. The script keeps its calls at +0x34 on,
 * 12 bytes each: where it goes back to, the caller's frame (a place in the
 * script's object, its variables below it), and its code. The one
 * highlighted is the caller's variable at -0x10: 1 No, 0 Yes, something
 * else while the highlight slides over (found by what changed as it was
 * moved, on both). */
#define PAD_SCRIPT_NAME0 0x9024ADB5u
#define PAD_SCRIPT_NAME1 0x5F1F30D8u
#define PAD_YES_NO_AT 0x3CD0
#define PAD_YES_NO_RETURN 0x440C
#define SCRIPT_CALLS 0x34
static uint32_t sPadScript;
static uint64_t sPadRun; /* when it last ran, on the time base */

int hle_pad_yes_no(int* yes) {
    uint32_t code, at, v;
    if (!sPadScript || ppc_timebase() - sPadRun > PPC_TB_HZ / 8) return 0;
    code = LD32(sPadScript + 0x14);
    if (LD32(sPadScript) - code != PAD_YES_NO_AT) return 0;
    for (at = sPadScript + SCRIPT_CALLS; at < sPadScript + SCRIPT_CALLS + 16 * 12; at += 12) {
        if (LD32(at) != code + PAD_YES_NO_RETURN) continue;
        v = LD32(LD32(at + 4) - 0x10);
        *yes = v > 1 ? -1 : !v;
        return 1;
    }
    return 0;
}

/* The password screen is mnStartMenu's script waiting at one place, and the
 * Unlock all button drawn on it (options.c) goes the way a password does, so
 * the game checks it, says so and saves: the eight wheels are set to the
 * first password and its button pressed. When the script asks whether that
 * one was used, the file it asks about has the other six set, with the same
 * calls the script uses, and the first cleared, for it to go through. The
 * game has only one reward's message, with its picture: once that one's
 * given, its kind in the script is changed for the wait for the message,
 * for the one with no picture, "incorrect", and hle_text.c words that. */
#define PASSWORD_CODES 0x348 /* in the script; the seven, disguised */
#define PASSWORD_KINDS 0x380
#define PASSWORD_WHEELS 0x4510
#define PASSWORD_WAITING 0x47FC
#define FIRST_PASSWORD_CODE 76753
#define SET_FLAG 17
#define IS_ITEM_SET 18
#define SET_ITEM 19
#define GLOBAL_SET_ITEM 181

static const uint32_t kPasswordItems[] = {2, 3}; /* the first password gives item 0 */
static const uint32_t kPasswordFlags[] = {159, 164, 165, 166};
static uint64_t sPasswordShown; /* when, on the time base */
static int sUnlockAsked, sUnlockPress, sUnlocking;
static uint32_t sScriptCode;
static int sUnlockedNext, sUnlockedSaying;

int hle_password_screen_shown(void) { return sPasswordShown && ppc_timebase() - sPasswordShown < PPC_TB_HZ / 8; }

void hle_password_unlock_all(void) {
    if (hle_password_screen_shown()) sUnlockAsked = 1;
}

int hle_password_unlock_saying(void) { return sUnlockedSaying; }

int hle_password_press(void) {
    if (!sUnlockPress) return 0;
    sUnlockPress--;
    return 1;
}

/* void fscript::Run(fscript*): a script, up to where it waits for the next
 * frame. Where it's got to is at +0, and its code at +0x14. */
void f_802EE5D0(ppc_t* c) {
    uint32_t script = c->r[3], code;
    int i;
    f_802EE5D0_orig(c);
    code = LD32(script + 0x14);
    /* The Pad's script, by the name in its header. */
    if (code && LD32(code + 0x14) == PAD_SCRIPT_NAME0 && LD32(code + 0x18) == PAD_SCRIPT_NAME1) {
        sPadScript = script;
        sPadRun = ppc_timebase();
    }
    /* The start menu's script (mnStartMenu's: the password screen's too):
     * which screen, and where its cursor is. */
    if (code && LD32(code + PASSWORD_CODES) == FIRST_PASSWORD_CODE) {
        sStartScript = script;
        sStartRun = ppc_timebase();
    }
    if (!code || LD32(script) != code + PASSWORD_WAITING || LD32(code + PASSWORD_CODES) != FIRST_PASSWORD_CODE)
        return;
    sPasswordShown = ppc_timebase();
    if (sUnlockedSaying) {
        sUnlockedSaying = 0;
        ST32(code + PASSWORD_KINDS, 1);
    }
    if (!sUnlockAsked) return;
    sUnlockAsked = 0;
    for (i = 0; i < 8; i++) ST32(code + PASSWORD_WHEELS + 4 * i, "02970626"[i] - '0');
    sScriptCode = code;
    sUnlocking = 1;
    sUnlockPress = 6;
}

/* Calls a script call, its arguments on the guest's stack. */
static void script_call(ppc_t* c, ppc_func fn, uint32_t self, uint32_t id, uint32_t a0, uint32_t a1, uint32_t a2) {
    uint32_t sp = c->r[1];
    c->r[1] = (sp - 0x40) & ~7u;
    ST32(c->r[1] + 0x10, a0);
    ST32(c->r[1] + 0x14, a1);
    ST32(c->r[1] + 0x18, a2);
    c->r[3] = self;
    c->r[4] = id;
    c->r[5] = c->r[1] + 0x10;
    fn(c);
    c->r[1] = sp;
}

/* int MenuScriptStartMenu::syscall0x15(u32 id, Value* args) */
void f_80125F70(ppc_t* c) {
    uint32_t id = c->r[4];
    if (sUnlocking && id == IS_ITEM_SET) {
        uint32_t menu = c->r[3], args = c->r[5], lr = c->lr, file = LD32(args), global;
        int i;
        sUnlocking = 0;
        f_8002E840(c);
        global = c->r[3];
        for (i = 0; i < 4; i++) script_call(c, f_80125F70_orig, menu, SET_FLAG, file, kPasswordFlags[i], 1);
        for (i = 0; i < 2; i++) {
            script_call(c, f_80125F70_orig, menu, SET_ITEM, file, kPasswordItems[i], 1);
            script_call(c, f_801827C0, global, GLOBAL_SET_ITEM, kPasswordItems[i], 1, 0);
        }
        script_call(c, f_80125F70_orig, menu, SET_ITEM, file, 0, 0);
        HLE_LOG("passwords: file %u unlocked", file);
        c->r[3] = menu;
        c->r[4] = IS_ITEM_SET;
        c->r[5] = args;
        c->lr = lr;
        sUnlockedNext = 1;
    }
    f_80125F70_orig(c);
    if (sUnlockedNext && id == SET_ITEM) {
        sUnlockedNext = 0;
        sUnlockedSaying = 1;
        ST32(sScriptCode + PASSWORD_KINDS, 2);
    }
}

/* ------------------------------------------------------------------------ */
/* Pictures */

static const char* const kWanted[] = {
    "PmPocketbookL01", "PmPocketbookL01A", "PmPocketbookR", "PmPocketbookRA", "PmMenuButton", "PmButtonPocket",
    "PmReaf01",        "PmReaf01A",        "PmArrowheadMat", "PmArrowheadMatAlp", "MaAtMenu",
};
#define WANTED ((int)(sizeof(kWanted) / sizeof(kWanted[0])))

static struct {
    uint32_t tex;
    int w, h;
    uint32_t* argb; /* decoded, once asked for */
} sTex[WANTED];

static int name_is(uint32_t at, const char* s) {
    for (; *s; s++, at++) {
        if (LD8(at) != (uint8_t)*s) return 0;
    }
    return LD8(at) == 0;
}

void hle_pause_texture(uint32_t tex) {
    int i;
    if (LD32(tex) != 0x54455830) return; /* TEX0 */
    for (i = 0; i < WANTED; i++) {
        if (!name_is(tex + LD32(tex + 0x14), kWanted[i])) continue;
        if (sTex[i].tex != tex) {
            free(sTex[i].argb);
            sTex[i].argb = NULL;
            sTex[i].tex = tex;
        }
        if (!strcmp(kWanted[i], "MaAtMenu")) sArcadeImage = tex + LD32(tex + 0x10);
        return;
    }
}

static uint32_t rgb5a3(uint16_t v) {
    if (v & 0x8000)
        return 0xFF000000u | (uint32_t)((v >> 10 & 31) * 255 / 31) << 16 | (uint32_t)((v >> 5 & 31) * 255 / 31) << 8 |
               (uint32_t)((v & 31) * 255 / 31);
    return (uint32_t)((v >> 12 & 7) * 255 / 7) << 24 | (uint32_t)((v >> 8 & 15) * 17) << 16 |
           (uint32_t)((v >> 4 & 15) * 17) << 8 | (uint32_t)((v & 15) * 17);
}

static uint32_t rgb565(uint16_t v) {
    return 0xFF000000u | (uint32_t)((v >> 11) * 255 / 31) << 16 | (uint32_t)((v >> 5 & 63) * 255 / 63) << 8 |
           (uint32_t)((v & 31) * 255 / 31);
}

/* The PLT0 of a texture's name, in its file; 0 if none. */
static uint32_t palette_of(uint32_t tex) {
    uint32_t file = tex + LD32(tex + 0xC), name = tex + LD32(tex + 0x14), pos, size;
    if (LD32(file) != 0x62726573) return 0; /* bres */
    size = LD32(file + 8);
    for (pos = file; pos + 0x20 <= file + size; pos += 4) {
        if (LD32(pos) != 0x504C5430) continue; /* PLT0 */
        uint32_t n = pos + LD32(pos + 0x14), k;
        for (k = 0; LD8(n + k) == LD8(name + k) && LD8(n + k); k++) {}
        if (LD8(n + k) == LD8(name + k)) return pos;
    }
    return 0;
}

/* Decodes I4, I8, CI4, CI8 and CMPR, the formats the Pad uses (and the
 * friends list, hle_friends.c). */
uint32_t* hle_pause_decode(uint32_t tex, int* pw, int* ph) {
    int w = LD16(tex + 0x1C), h = LD16(tex + 0x1E), fmt = (int)LD32(tex + 0x20), bw, bh, tx, ty, x, y;
    uint32_t data = tex + LD32(tex + 0x10), plt = 0, pal = 0, *out;
    uint32_t colours[256];
    if (fmt == 8 || fmt == 9) {
        int n, i;
        if (!(plt = palette_of(tex))) return NULL;
        pal = plt + LD32(plt + 0x10);
        n = LD16(plt + 0x1C);
        for (i = 0; i < 256; i++) {
            uint16_t v = i < n ? LD16(pal + 2 * i) : 0;
            colours[i] = LD32(plt + 0x18) == 2 ? rgb5a3(v) : LD32(plt + 0x18) == 1 ? rgb565(v) : 0;
        }
    } else if (fmt != 0 && fmt != 1 && fmt != 14) {
        return NULL;
    }
    out = (uint32_t*)calloc((size_t)w * h, 4);
    if (!out) return NULL;
    bw = 8;
    bh = fmt == 1 || fmt == 9 ? 4 : 8;
    for (ty = 0; ty < h; ty += bh) {
        for (tx = 0; tx < w; tx += bw) {
            if (fmt == 14) { /* four 4x4 blocks */
                int sb, i;
                for (sb = 0; sb < 4; sb++, data += 8) {
                    uint16_t c0 = LD16(data), c1 = LD16(data + 2);
                    uint32_t bits = LD32(data + 4), c[4], a = rgb565(c0), b = rgb565(c1);
                    int k;
                    c[0] = a;
                    c[1] = b;
                    c[2] = c[3] = 0xFF000000u;
                    for (k = 0; k < 24; k += 8) {
                        int ca = (int)(a >> k & 255), cb = (int)(b >> k & 255);
                        c[2] |= (uint32_t)(c0 > c1 ? (2 * ca + cb) / 3 : (ca + cb) / 2) << k;
                        c[3] |= (uint32_t)((ca + 2 * cb) / 3) << k;
                    }
                    if (c0 <= c1) c[3] = 0;
                    for (i = 0; i < 16; i++) {
                        x = tx + (sb % 2) * 4 + i % 4;
                        y = ty + (sb / 2) * 4 + i / 4;
                        if (x < w && y < h) out[y * w + x] = c[bits >> (30 - 2 * i) & 3];
                    }
                }
                continue;
            }
            for (y = 0; y < bh; y++) {
                for (x = 0; x < bw; x++) {
                    int v;
                    if (fmt == 0 || fmt == 8) {
                        v = LD8(data + (uint32_t)(y * 8 + x) / 2);
                        v = x % 2 ? v & 15 : v >> 4;
                    } else {
                        v = LD8(data + (uint32_t)(y * 8 + x));
                    }
                    if (tx + x >= w || ty + y >= h) continue;
                    out[(ty + y) * w + tx + x] = fmt == 0   ? 0xFF000000u | (uint32_t)(v * 17) * 0x010101u
                                                 : fmt == 1 ? 0xFF000000u | (uint32_t)v * 0x010101u
                                                            : colours[v];
                }
            }
            data += 32;
        }
    }
    *pw = w;
    *ph = h;
    return out;
}

/* The Pad's model is set up only as the park starts, but its file is
 * loaded from the start (PrepareResidentRes): before that, its textures
 * are found in memory, in a file (bres) of their own. */
static void find_loaded(void) {
    static const uint32_t kRange[2][2] = {{0x80000000u, 0x81800000u}, {0x90000000u, 0x94000000u}};
    static uint64_t last;
    int r, i;
    if (last && ppc_timebase() - last < 2 * PPC_TB_HZ) return;
    last = ppc_timebase();
    for (r = 0; r < 2; r++) {
        uint32_t a;
        for (a = kRange[r][0]; a + 0x40 < kRange[r][1]; a += 4) {
            uint32_t file, name;
            if (LD32(a) != 0x54455830) continue; /* TEX0 */
            file = a + LD32(a + 0xC);
            name = a + LD32(a + 0x14);
            if (file < kRange[r][0] || file >= a || name <= a || name >= kRange[r][1] - 32 || LD32(file) != 0x62726573)
                continue;
            for (i = 0; i < WANTED; i++) {
                if (!sTex[i].tex && name_is(name, kWanted[i])) {
                    sTex[i].tex = a;
                    break;
                }
            }
        }
    }
}

static const uint32_t* image(const char* name, int* w, int* h) {
    int i;
    for (i = 0; i < WANTED && strcmp(kWanted[i], name); i++) {}
    if (i == WANTED) return NULL;
    if (!sTex[i].tex) find_loaded();
    if (!sTex[i].tex || LD32(sTex[i].tex) != 0x54455830) return NULL;
    if (!sTex[i].argb) sTex[i].argb = hle_pause_decode(sTex[i].tex, &sTex[i].w, &sTex[i].h);
    *w = sTex[i].w;
    *h = sTex[i].h;
    return sTex[i].argb;
}

const uint32_t* hle_pause_image(const char* name, const char* alpha, int* w, int* h) {
    static uint32_t* sMerged[WANTED];
    const uint32_t *c = image(name, w, h), *a;
    int aw, ah, i, k;
    if (!c || !alpha) return c;
    if (!(a = image(alpha, &aw, &ah)) || aw != *w || ah != *h) return c;
    /* The colour with the alpha texture's grey as its alpha, kept with the colour's slot. */
    for (i = 0; i < WANTED && strcmp(kWanted[i], name); i++) {}
    if (!sMerged[i]) {
        sMerged[i] = (uint32_t*)malloc((size_t)aw * ah * 4);
        if (!sMerged[i]) return c;
        for (k = 0; k < aw * ah; k++) sMerged[i][k] = (c[k] & 0xFFFFFFu) | (a[k] & 0xFFu) << 24;
    }
    return sMerged[i];
}
