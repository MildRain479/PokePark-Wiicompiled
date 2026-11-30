/* What the game is showing, for the touch controls (input_android.c,
 * hle_touch_mode): a movie, the title screen, a message waiting to be
 * read, a Yes/No to answer, or the game itself.
 *
 * The game's menu parts (MenuParts*) are objects with +0x8 set while
 * they're up and +0xC their state. Each, as it comes up, is put on the
 * list of those updated each frame by fn_80116210(this, name, ...), the
 * name its Update's: "MenuPartsMessageWindow::Update" for the windows
 * people talk in and the game's notices (states 1 opening, 2 showing, 3
 * waiting at its last page, 5 closing), "MenuPartsYesNo::Update" for a
 * Yes/No (3 while waiting for an answer; +0x18 the one highlighted). The
 * title is the start menu's scene with its looping background movie. In
 * the park, the story's scenes are shot by cameras of their own (the
 * camera manager's in use, hle_camera_kind: UnkCamera3 and UnkCamera4 in
 * the symbols), where playing is CameraPlayer's, or first person's.
 *
 * RECOMP_TOUCH_LOG=1 logs the parts and what's read, as they change. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hle.h"
#include "host_input.h"

#define PARTS 32
typedef struct {
    uint32_t at;
    char name[40];
    uint32_t seen[3];
} Part;
static Part sParts[PARTS];
static int sFrame, sMode = HLE_TOUCH_PLAY, sCandidate, sHeld;

enum { SCENE_PARK = 0, SCENE_START_MENU = 2 }; /* hle_game.c's */
#define CAMERA3_VTABLE 0x80315ED0u /* nsDelhi::nsCamera::UnkCamera3::__vt */
#define CAMERA4_VTABLE 0x80315F90u /* UnkCamera4 */

static int log_on(void) {
    static int on = -1;
    if (on < 0) {
        const char* e = getenv("RECOMP_TOUCH_LOG");
        on = e && *e && *e != '0';
    }
    return on;
}

static void note(uint32_t at, uint32_t name) {
    int i, free = -1;
    for (i = 0; i < PARTS; i++) {
        if (sParts[i].at == at) return;
        if (!sParts[i].at && free < 0) free = i;
    }
    if (free < 0) return;
    sParts[free].at = at;
    snprintf(sParts[free].name, sizeof(sParts[free].name), "%s", name ? (const char*)MA(name) : "?");
    sParts[free].seen[0] = ~0u;
    if (log_on()) fprintf(stderr, "touch state: %d new %s at %08X\n", sFrame, sParts[free].name, at);
}

/* A menu part put on the list updated each frame, with its Update's name. */
void f_80116210(ppc_t* c) {
    note(c->r[3], c->r[4]);
    f_80116210_orig(c);
}

int hle_file_select_shown(void); /* hle_pause.c */

static int is(const Part* p, const char* name) { return !strcmp(p->name, name); }

static void log_parts(void) {
    int i;
    for (i = 0; i < PARTS; i++) {
        Part* p = &sParts[i];
        uint32_t v[3];
        if (!p->at) continue;
        v[0] = LD32(p->at + 0x8) != 0;
        v[1] = LD32(p->at + 0xC);
        v[2] = LD8(p->at + 0x18);
        if (memcmp(v, p->seen, sizeof(v))) {
            fprintf(stderr, "touch state: %d %s %08X up %u state %u +18 %u\n", sFrame, p->name, p->at, v[0], v[1], v[2]);
            memcpy(p->seen, v, sizeof(v));
        }
    }
}

/* Each frame (KPADiRead, hle_menu_input.c): what's shown, for
 * hle_touch_mode. */
void hle_touch_state_frame(void) {
    static int logged = -1;
    int i, message = 0, yesNo = 0, mode;
    sFrame++;
    for (i = 0; i < PARTS; i++) {
        const Part* p = &sParts[i];
        uint32_t state;
        if (!p->at || !LD32(p->at + 0x8)) continue;
        state = LD32(p->at + 0xC);
        if (is(p, "MenuPartsMessageWindow::Update") && state >= 1 && state <= 3) message = 1;
        if (is(p, "MenuPartsYesNo::Update") && state == 3) yesNo = 1;
    }
    if (hle_movie_playing() && !hle_movie_loops()) mode = HLE_TOUCH_MOVIE;
    else if (hle_scene() == SCENE_START_MENU && hle_movie_playing() && !hle_file_select_shown()) mode = HLE_TOUCH_TITLE;
    else if (yesNo) mode = HLE_TOUCH_YES_NO;
    else if (message) mode = HLE_TOUCH_MESSAGE;
    else if (hle_scene() == SCENE_PARK && (hle_camera_kind() == CAMERA3_VTABLE || hle_camera_kind() == CAMERA4_VTABLE))
        mode = HLE_TOUCH_CUTSCENE;
    else mode = HLE_TOUCH_PLAY;
    /* Taken once it has held a tenth of a second: a movie's frames can be
     * a few apart, and the controls shouldn't flash between. */
    if (mode != sCandidate) sCandidate = mode, sHeld = 0;
    if (++sHeld >= 6) sMode = mode;
    mode = sMode;
    if (log_on()) {
        static uint32_t kind;
        if (hle_camera_kind() != kind) fprintf(stderr, "touch state: %d camera %08X\n", sFrame, kind = hle_camera_kind());
        if (mode != logged) fprintf(stderr, "touch state: %d mode %d\n", sFrame, mode);
        logged = mode;
        log_parts();
    }
}

int hle_touch_mode(void) { return sMode; }
