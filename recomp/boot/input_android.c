/* Wii Remote 0 on Android, for hle_wpad.c, as input_win32.c on Windows:
 * from a controller (Android's gamepad buttons and axes, bound in the
 * settings as on Windows), or from controls on the touch screen. There is
 * no keyboard or mouse.
 *
 * Touch controls are drawn over the picture (menu_draw) while the touch
 * screen was used last, and hidden once a controller is used (or always,
 * with the Touch controls setting off):
 *   left             a stick: the d-pad's directions, and the stick's
 *                    own for moving in any direction (hle_stick.c)
 *   right, bottom    2 (jump), 1 (dash), A (Thunderbolt), B (camera),
 *                    Shake and Shake 2 (in minigames, by turns)
 *   top left         -, + and View (first person, as a controller's right
 *                    stick click)
 *   anywhere else    dragging turns the camera, as the mouse does
 * A touch on the Options tab of the PokéPark Pad, or the save file
 * screen's Options button, opens it; while it is open, touches work it
 * (options.c) and the controls are hidden.
 *
 * Events come in on the activity's thread (window_android.c); the game's
 * thread reads them at each poll. */
#include <android/input.h>
#include <android/keycodes.h>
#include <android/looper.h>
#include <android/sensor.h>
#include <sys/system_properties.h>
#include <android_native_app_glue.h>
#include <jni.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host_input.h"
#include "host_settings.h"
#include "gyro_sh5001.h"
#include "motion.h"
#include "translate.h"

int hle_font_metrics(int* cellW, int* cellH, int* baseline); /* hle_prompts.c */
int hle_font_glyph(uint16_t code, uint8_t* cov, int* left, int* advance);
void game_screen_size(int* w, int* h); /* second_screen_android.c */
int second_screens_swapped(void);
void second_touch_push(int action, int id, float x, float y);

static pthread_mutex_t sLock = PTHREAD_MUTEX_INITIALIZER;

/* ------------------------------------------------------------------------ */
/* The controller (the activity's thread writes, the game's reads) */

static uint32_t sPadButtons, sPadHat;
static float sAxis[6]; /* left x, y (down positive, as Android has them), right x, y, triggers */

static uint32_t key_bit(int32_t code) {
    switch (code) {
    case AKEYCODE_BUTTON_A: return XPAD_A;
    case AKEYCODE_BUTTON_B: return XPAD_B;
    case AKEYCODE_BUTTON_X: return XPAD_X;
    case AKEYCODE_BUTTON_Y: return XPAD_Y;
    case AKEYCODE_BUTTON_L1: return XPAD_LB;
    case AKEYCODE_BUTTON_R1: return XPAD_RB;
    case AKEYCODE_BUTTON_L2: return XPAD_LT;
    case AKEYCODE_BUTTON_R2: return XPAD_RT;
    case AKEYCODE_BUTTON_START: return XPAD_START;
    case AKEYCODE_BUTTON_SELECT: return XPAD_BACK;
    case AKEYCODE_BUTTON_THUMBL: return XPAD_LTHUMB;
    case AKEYCODE_BUTTON_THUMBR: return XPAD_RTHUMB;
    case AKEYCODE_DPAD_UP: return XPAD_UP;
    case AKEYCODE_DPAD_DOWN: return XPAD_DOWN;
    case AKEYCODE_DPAD_LEFT: return XPAD_LEFT;
    case AKEYCODE_DPAD_RIGHT: return XPAD_RIGHT;
    case AKEYCODE_BACK: return XPAD_B; /* some controllers' B */
    }
    return 0;
}

/* ------------------------------------------------------------------------ */
/* Touches */

/* ROLE_BOOK: on the open Options book, a tap or a drag (its rows scrolled). */
enum { ROLE_FREE, ROLE_NEW, ROLE_STICK, ROLE_BUTTON, ROLE_CAMERA, ROLE_USED, ROLE_BOOK };
#define MAX_TOUCHES 10

typedef struct {
    int id, role, gone; /* gone: lifted, still to be seen by the game */
    float x0, y0, x, y, lastX, lastY;
    float vy; /* ROLE_BOOK's: how fast it's dragged, pixels a read */
    uint32_t bit; /* ROLE_BUTTON's */
    int64_t down; /* when it touched, in ms */
} Touch;

/* A tap holds its button at least this long, so the game sees a tap
 * lifted between two of its polls. */
#define TAP_MS 50

static int64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static Touch sTouch[MAX_TOUCHES];

static Touch* touch_of(int id) {
    int i;
    for (i = 0; i < MAX_TOUCHES; i++) {
        if (sTouch[i].role != ROLE_FREE && !sTouch[i].gone && sTouch[i].id == id) return &sTouch[i];
    }
    return NULL;
}

static void touch_down(int id, float x, float y) {
    int k;
    for (k = 0; k < MAX_TOUCHES && sTouch[k].role != ROLE_FREE; k++) {}
    if (k < MAX_TOUCHES) {
        Touch* t = &sTouch[k];
        memset(t, 0, sizeof(*t));
        t->id = id;
        t->role = ROLE_NEW;
        t->down = now_ms();
        t->x0 = t->x = t->lastX = x;
        t->y0 = t->y = t->lastY = y;
    }
}

static void touch_move(int id, float x, float y) {
    Touch* t = touch_of(id);
    if (!t) return;
    t->x = x;
    t->y = y;
}

static void touch_up(int id) {
    Touch* t = touch_of(id);
    if (t) t->gone = 1;
}

/* A touch on the screen the game is on: the second one, swapped
 * (second_screen_android.c): 0 down, 1 up, 2 moved. */
void input_android_touch(int action, int id, float x, float y) {
    pthread_mutex_lock(&sLock);
    if (action == 0) touch_down(id, x, y);
    else touch_move(id, x, y);
    if (action == 1) touch_up(id);
    pthread_mutex_unlock(&sLock);
}

static void touch_event(AInputEvent* e) {
    int32_t action = AMotionEvent_getAction(e), kind = action & AMOTION_EVENT_ACTION_MASK;
    size_t p = (size_t)((action & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT);
    size_t i, n = AMotionEvent_getPointerCount(e);
    /* Swapped, this screen has the Pad's pages: its touches are theirs. */
    if (second_screens_swapped()) {
        int down = kind == AMOTION_EVENT_ACTION_DOWN || kind == AMOTION_EVENT_ACTION_POINTER_DOWN;
        int up = kind == AMOTION_EVENT_ACTION_UP || kind == AMOTION_EVENT_ACTION_POINTER_UP;
        if (down || up) {
            second_touch_push(down ? 0 : 1, AMotionEvent_getPointerId(e, p), AMotionEvent_getX(e, p), AMotionEvent_getY(e, p));
        } else {
            for (i = 0; i < n; i++)
                second_touch_push(kind == AMOTION_EVENT_ACTION_CANCEL ? 1 : 2, AMotionEvent_getPointerId(e, i),
                                  AMotionEvent_getX(e, i), AMotionEvent_getY(e, i));
        }
        return;
    }
    if (kind == AMOTION_EVENT_ACTION_DOWN || kind == AMOTION_EVENT_ACTION_POINTER_DOWN)
        touch_down(AMotionEvent_getPointerId(e, p), AMotionEvent_getX(e, p), AMotionEvent_getY(e, p));
    for (i = 0; i < n; i++) touch_move(AMotionEvent_getPointerId(e, i), AMotionEvent_getX(e, i), AMotionEvent_getY(e, i));
    if (kind == AMOTION_EVENT_ACTION_UP || kind == AMOTION_EVENT_ACTION_POINTER_UP) touch_up(AMotionEvent_getPointerId(e, p));
    if (kind == AMOTION_EVENT_ACTION_CANCEL) {
        for (i = 0; i < MAX_TOUCHES; i++) {
            if (sTouch[i].role != ROLE_FREE) sTouch[i].gone = 1;
        }
    }
}

static int32_t sPadDevice = -1; /* the controller a button was pressed on last */

int input_android_event(AInputEvent* e) {
    int32_t source = AInputEvent_getSource(e);
    int used = 0;
    pthread_mutex_lock(&sLock);
    if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_KEY) {
        int32_t code = AKeyEvent_getKeyCode(e);
        uint32_t bit = key_bit(code);
        if (code == AKEYCODE_BACK && !(source & (AINPUT_SOURCE_GAMEPAD | AINPUT_SOURCE_JOYSTICK))) bit = 0;
        if (bit) {
            if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN) sPadDevice = AInputEvent_getDeviceId(e);
            if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_DOWN) sPadButtons |= bit;
            else if (AKeyEvent_getAction(e) == AKEY_EVENT_ACTION_UP) sPadButtons &= ~bit;
        }
        /* Back doesn't leave the game (the home gesture does). */
        used = bit != 0 || code == AKEYCODE_BACK;
    } else if (AInputEvent_getType(e) == AINPUT_EVENT_TYPE_MOTION) {
        if ((source & AINPUT_SOURCE_JOYSTICK) == AINPUT_SOURCE_JOYSTICK) {
            float hx = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_X, 0);
            float hy = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_HAT_Y, 0);
            float lt = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_LTRIGGER, 0);
            float rt = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RTRIGGER, 0);
            /* The right stick is Z and RZ on some controllers, RX and RY on
             * others, where Z and RZ are the triggers (the AYN Thor's).
             * The NDK can't ask which, so it's told by what they do: a
             * trigger never goes below 0, and RX/RY moving is a stick. */
            static int zIsStick, rIsStick;
            float z = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Z, 0);
            float rz = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RZ, 0);
            float rx = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RX, 0);
            float ry = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_RY, 0);
            if (z < -0.25f || rz < -0.25f) zIsStick = 1;
            if (!zIsStick && (fabsf(rx) > 0.25f || fabsf(ry) > 0.25f)) rIsStick = 1;
            sAxis[0] = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_X, 0);
            sAxis[1] = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_Y, 0);
            if (rIsStick) {
                sAxis[2] = rx;
                sAxis[3] = ry;
                if (lt == 0) lt = z;
                if (rt == 0) rt = rz;
            } else {
                sAxis[2] = z;
                sAxis[3] = rz;
                if (sAxis[2] == 0 && sAxis[3] == 0) {
                    sAxis[2] = rx;
                    sAxis[3] = ry;
                }
            }
            if (lt == 0) lt = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_BRAKE, 0);
            if (rt == 0) rt = AMotionEvent_getAxisValue(e, AMOTION_EVENT_AXIS_GAS, 0);
            sPadHat = (hx < -0.5f ? XPAD_LEFT : 0) | (hx > 0.5f ? XPAD_RIGHT : 0) | (hy < -0.5f ? XPAD_UP : 0) |
                      (hy > 0.5f ? XPAD_DOWN : 0) | (lt > 0.5f ? XPAD_LT : 0) | (rt > 0.5f ? XPAD_RT : 0);
            used = 1;
        } else if (source & AINPUT_SOURCE_TOUCHSCREEN) {
            touch_event(e);
            used = 1;
        }
    }
    pthread_mutex_unlock(&sLock);
    return used;
}

/* ------------------------------------------------------------------------ */
/* Where the touch controls are: in units of a ninth of the screen's
 * height, from its corners. */

typedef struct {
    float x, y, r; /* x < 0: from the right; y < 0: from the bottom */
    uint32_t bit;
    const char* label;
} Control;

static const Control kStick = {2.4f, -2.4f, 1.5f, 0, NULL};
static const Control kButtons[] = {
    {-1.7f, -1.9f, 0.85f, HOST_PAD_2, "2"},        {-3.7f, -1.3f, 0.75f, HOST_PAD_1, "1"},
    {-1.5f, -4.0f, 0.75f, HOST_PAD_A, "A"},        {-3.5f, -3.3f, 0.65f, HOST_PAD_B, "B"},
    {-5.5f, -1.0f, 0.55f, HOST_PAD_SHAKE, "Shake"}, {-5.4f, -2.4f, 0.55f, HOST_PAD_SHAKE2, "Shake 2"},
    {0.9f, 0.8f, 0.45f, HOST_PAD_MINUS, "-"},      {2.1f, 0.8f, 0.45f, HOST_PAD_PLUS, "+"},
    {3.3f, 0.8f, 0.45f, HOST_PAD_HOME, "View"},
};
#define BUTTONS ((int)(sizeof(kButtons) / sizeof(kButtons[0])))
/* The start menu has no Shake (whose button sat on its bar's Back). */
#define SHOWN(b) (!sNoShake || !(kButtons[b].bit & (HOST_PAD_SHAKE | HOST_PAD_SHAKE2)))
/* A movie's Skip, where 2 is. */
static const Control kSkip = {-1.7f, -1.9f, 0.85f, 0, "Skip"};

static void place(const Control* c, int w, int h, float* x, float* y, float* r) {
    float u = h / 9.0f;
    *x = c->x < 0 ? w + c->x * u : c->x * u;
    *y = c->y < 0 ? h + c->y * u : c->y * u;
    *r = c->r * u;
}

/* ------------------------------------------------------------------------ */
/* Reading, on the game's thread */

static int sControllerLast;
static volatile int sMode; /* hle_touch_mode(), at the last read */
static volatile int sNoShake; /* the start menu's up, where nothing's shaken */
static float sGlide;       /* the Options rows still gliding, pixels a read */
static uint32_t sTouchHeld;            /* buttons held by touches */
static float sStickX, sStickY;         /* the touch stick, -1 to 1, y up */
static float sCamX, sCamY, sPtrX, sPtrY; /* dragged since the last read, in mouse pixels */

/* A screen's drag as so many mouse pixels: about as the mouse turns the
 * camera across a window. */
static float drag_scale(int w) { return w > 0 ? 1600.0f / w : 1.0f; }

/* The start menu's screens by touch (hle_start_menu_cursor): what's
 * touched is gone to, the d-pad pressed and let go until the game's cursor
 * is on it, and then 2 pressed. */
static int sMenu, sGoalRow = -1, sGoalColumn; /* the column -1: any */
static int64_t sGoalStart, sGoalPhase;
static uint32_t sGoalBit; /* held in this phase; none while let go */

/* (x, y) on the screen's 16:9 picture, from 0 to 1. */
static void on_picture(float x, float y, int w, int h, float* u, float* v) {
    float pw = w < h * 16.0f / 9.0f ? (float)w : h * 16.0f / 9.0f, ph = pw * 9.0f / 16.0f;
    *u = (x - (w - pw) / 2) / pw;
    *v = (y - (h - ph) / 2) / ph;
}

/* What's at (x, y) on the start menu's screen: its row and column (-1:
 * any); 0 if nothing, or no such screen is up. */
static int menu_at(float x, float y, int w, int h, int* row, int* column) {
    static const float kPictureEdges[5] = {0.29f, 0.399f, 0.5f, 0.603f, 0.705f};
    float u, v;
    int r, c, menu = hle_start_menu_cursor(&r, &c);
    on_picture(x, y, w, h, &u, &v);
    *column = -1;
    if (menu == HLE_MENU_FILES) {
        /* Four files, two by two, over Arcade's plank. */
        if (u >= 0.19f && u <= 0.81f && v >= 0.71f && v <= 0.81f) *row = 2;
        else if (u < 0.18f || u > 0.82f || v < 0.08f || v > 0.69f) return 0;
        else *row = v < 0.386f ? 0 : 1, *column = u < 0.5f ? 0 : 1;
    } else if (menu == HLE_MENU_PICTURE) {
        /* Two rows of four. */
        if (v < 0.29f || v > 0.66f || u < kPictureEdges[0] || u > kPictureEdges[4]) return 0;
        *row = v < 0.477f ? 0 : 1;
        for (*column = 0; u > kPictureEdges[*column + 1]; ++*column) {}
    } else if (menu == HLE_MENU_FILE) {
        /* Three signs, one under another. */
        if (u < 0.23f || u > 0.76f || v < 0.27f || v > 0.83f) return 0;
        *row = v < 0.505f ? 0 : v < 0.675f ? 1 : 2;
        *column = 0;
    } else if (menu == HLE_MENU_YES_NO) {
        /* Yes and No side by side, under the question. */
        if (v < 0.6f || v > 0.82f || u < 0.22f || u > 0.8f || (u > 0.48f && u < 0.52f)) return 0;
        *row = 0;
        *column = u < 0.5f ? 0 : 1;
    } else if (menu == HLE_MENU_OK) {
        /* Its panel, anywhere. */
        if (u < 0.18f || u > 0.82f || v < 0.18f || v > 0.81f) return 0;
        *row = *column = 0;
    }
    return menu;
}

/* The menus' bar along the bottom: its Back (1) and Select (2); 0 if
 * neither. */
static uint32_t bar_at(float x, float y, int w, int h) {
    float u, v;
    on_picture(x, y, w, h, &u, &v);
    if (v < 0.84f || v > 0.96f) return 0;
    if (u >= 0.53f && u < 0.675f) return HOST_PAD_1;
    if (u >= 0.675f && u <= 0.84f) return HOST_PAD_2;
    return 0;
}

/* A Yes/No in the park (HLE_TOUCH_YES_NO): Yes (1) or No (0) at (x, y),
 * or -1. They're side by side under the message window, a little room
 * around each (the one highlighted is drawn larger). */
#define YES_NO_TOP 0.48f
#define YES_NO_BOTTOM 0.69f
#define YES_LEFT 0.22f
#define YES_RIGHT 0.44f
#define NO_LEFT 0.55f
#define NO_RIGHT 0.80f
static int sYesGoal = -1; /* the one touched (1 Yes, 0 No); -1 if none is being answered */
static int64_t sYesStart, sYesPhase;
static uint32_t sYesBit;
static int yes_no_at(float x, float y, int w, int h) {
    float u, v;
    on_picture(x, y, w, h, &u, &v);
    if (v < YES_NO_TOP || v > YES_NO_BOTTOM) return -1;
    if (u >= YES_LEFT && u <= YES_RIGHT) return 1;
    if (u >= NO_LEFT && u <= NO_RIGHT) return 0;
    return -1;
}

/* Each read: what's pressed, going to what was touched. */
static uint32_t menu_step(void) {
    int64_t now = now_ms();
    int row, column;
    if (sGoalRow < 0) return 0;
    if (hle_start_menu_cursor(&row, &column) != sMenu || now - sGoalStart > 4000) {
        sGoalRow = -1;
        return 0;
    }
    if (now - sGoalPhase < 100) return sGoalBit;
    sGoalPhase = now;
    if (sGoalBit) {
        if (sGoalBit == HOST_PAD_2) sGoalRow = -1;
        return sGoalBit = 0;
    }
    if (row < 0) return 0; /* busy: waited for */
    if (row < sGoalRow) sGoalBit = HOST_PAD_SCREEN_DOWN;
    else if (row > sGoalRow) sGoalBit = HOST_PAD_SCREEN_UP;
    else if (sGoalColumn >= 0 && column < sGoalColumn) sGoalBit = HOST_PAD_SCREEN_RIGHT;
    else if (sGoalColumn >= 0 && column > sGoalColumn) sGoalBit = HOST_PAD_SCREEN_LEFT;
    else sGoalBit = HOST_PAD_2;
    return sGoalBit;
}

/* Each read, a Yes/No touched: left or right till that one's highlighted
 * (a tenth of a second pressed, a tenth let go), then 2. */
static uint32_t yes_no_step(void) {
    int64_t now = now_ms();
    int on;
    if (sYesGoal < 0) return 0;
    if (sMode != HLE_TOUCH_YES_NO || now - sYesStart > 3000) {
        sYesGoal = -1;
        return sYesBit = 0;
    }
    if (now - sYesPhase < 100) return sYesBit;
    sYesPhase = now;
    if (sYesBit) {
        if (sYesBit == HOST_PAD_2) sYesGoal = -1;
        return sYesBit = 0;
    }
    if ((on = hle_yes_no_highlighted()) < 0) return 0; /* moving over: waited for */
    sYesBit = on == sYesGoal ? HOST_PAD_2 : sYesGoal ? HOST_PAD_SCREEN_LEFT : HOST_PAD_SCREEN_RIGHT;
    return sYesBit;
}

/* Gives each new touch its role, and works out what the touches hold. */
static void touches(int w, int h) {
    int i, b;
    float sx = 0, sy = 0;
    uint32_t held = 0;
    for (i = 0; i < MAX_TOUCHES; i++) {
        Touch* t = &sTouch[i];
        float cx, cy, r;
        if (t->role == ROLE_FREE) continue;
        if (t->role == ROLE_NEW) {
            int open = menu_is_open();
            t->role = ROLE_CAMERA;
            if (g_settings.touch_controls) sControllerLast = 0;
            if (!open && (sMode == HLE_TOUCH_TITLE || sMode == HLE_TOUCH_MESSAGE || sMode == HLE_TOUCH_CUTSCENE)) {
                /* The controls are hidden: a touch anywhere is 2, to start
                 * or read on (the save file screen's Options button aside),
                 * with the controls on or off. */
                if (options_touch((int)t->x0, (int)t->y0)) t->role = ROLE_USED;
                else {
                    t->role = ROLE_BUTTON;
                    t->bit = HOST_PAD_2;
                }
            } else if (!open && sMode == HLE_TOUCH_MENU) {
                /* A start menu screen (the save files, Choose Your Picture,
                 * a file's menu), touched as it is, the controls hidden:
                 * what's touched gone to and chosen, the bar's Back and
                 * Select as 1 and 2, and the Options button. */
                int menu = 0, row, column;
                uint32_t bar = 0;
                if (!options_touch((int)t->x0, (int)t->y0) && !(menu = menu_at(t->x0, t->y0, w, h, &row, &column)))
                    bar = bar_at(t->x0, t->y0, w, h);
                if (menu) {
                    sMenu = menu;
                    sGoalRow = row;
                    sGoalColumn = column;
                    sGoalStart = sGoalPhase = now_ms();
                    sGoalBit = 0;
                }
                t->role = bar ? ROLE_BUTTON : ROLE_USED;
                t->bit = bar;
            } else if (!open && sMode == HLE_TOUCH_YES_NO) {
                /* A Yes/No in the park, the controls hidden: Yes or No
                 * touched is highlighted, then 2 pressed. */
                int yes = yes_no_at(t->x0, t->y0, w, h);
                if (yes >= 0 && sYesGoal < 0) {
                    hle_yes_no_answer(yes);
                    sYesGoal = yes;
                    sYesStart = sYesPhase = now_ms();
                    sYesBit = 0;
                }
                t->role = ROLE_USED;
            } else if (!open && sMode == HLE_TOUCH_MOVIE) {
                place(&kSkip, w, h, &cx, &cy, &r);
                if (hypotf(t->x0 - cx, t->y0 - cy) < r * 1.25f) hle_movie_skip();
                t->role = ROLE_USED;
            } else if (open) {
                t->role = ROLE_BOOK; /* a tap once it's lifted, unless it's dragged */
                t->bit = 0;
            } else if (!g_settings.touch_controls) {
                /* With the controls off, touches still work the Options
                 * tab and buttons (so they can be turned on again). */
                options_touch((int)t->x0, (int)t->y0);
                t->role = ROLE_USED;
            } else {
                /* The controls first: 2 sits over the save file screen's
                 * Options button, whose uncovered part still opens it. */
                place(&kStick, w, h, &cx, &cy, &r);
                if (hypotf(t->x0 - cx, t->y0 - cy) < r * 1.4f) t->role = ROLE_STICK;
                for (b = 0; b < BUTTONS; b++) {
                    place(&kButtons[b], w, h, &cx, &cy, &r);
                    if (SHOWN(b) && hypotf(t->x0 - cx, t->y0 - cy) < r * 1.25f) {
                        t->role = ROLE_BUTTON;
                        t->bit = kButtons[b].bit;
                    }
                }
                /* The start menu's screens with the controls (the
                 * password's): its bar's Back and Select where no control
                 * is. */
                if (t->role == ROLE_CAMERA && sNoShake && (t->bit = bar_at(t->x0, t->y0, w, h)) != 0)
                    t->role = ROLE_BUTTON;
                if (t->role == ROLE_CAMERA && options_touch((int)t->x0, (int)t->y0)) t->role = ROLE_USED;
            }
        }
        if (t->role == ROLE_STICK && !t->gone) {
            float dx, dy, d;
            place(&kStick, w, h, &cx, &cy, &r);
            dx = (t->x - cx) / r;
            dy = (cy - t->y) / r;
            d = hypotf(dx, dy);
            if (d > 1) dx /= d, dy /= d, d = 1;
            sx = dx;
            sy = dy;
            if (d > 0.35f) {
                /* Eight directions, as the d-pad's. */
                if (dx > 0.38f * d) held |= HOST_PAD_SCREEN_RIGHT;
                if (dx < -0.38f * d) held |= HOST_PAD_SCREEN_LEFT;
                if (dy > 0.38f * d) held |= HOST_PAD_SCREEN_UP;
                if (dy < -0.38f * d) held |= HOST_PAD_SCREEN_DOWN;
            }
        } else if (t->role == ROLE_BUTTON && (!t->gone || now_ms() - t->down < TAP_MS)) {
            held |= t->bit;
            if (t->gone) continue; /* held on, freed once TAP_MS is up */
        } else if (t->role == ROLE_BOOK) {
            /* Dragged a fiftieth of the screen's height, it scrolls with the
             * finger, and is no tap; let go, the rows glide on and slow. */
            sGlide = 0;
            if (!t->bit && fabsf(t->y - t->y0) > h / 50.0f) {
                t->bit = 1;
                options_drag(t->y - t->y0);
            } else if (t->bit) {
                options_drag(t->y - t->lastY);
                t->vy = t->vy * 0.5f + (t->y - t->lastY) * 0.5f;
            }
            if (t->gone && !t->bit) options_touch((int)t->x0, (int)t->y0);
            if (t->gone && t->bit && fabsf(t->vy) > h / 400.0f) sGlide = t->vy;
        } else if (t->role == ROLE_CAMERA) {
            float k = drag_scale(w);
            sCamX += (t->x - t->lastX) * k;
            sCamY += (t->y - t->lastY) * k;
            sPtrX += (t->x - t->lastX) * k;
            sPtrY += (t->y - t->lastY) * k;
        }
        t->lastX = t->x;
        t->lastY = t->y;
        if (t->gone) t->role = ROLE_FREE;
    }
    if (sGlide != 0) {
        options_drag(sGlide);
        sGlide *= 0.92f;
        if (fabsf(sGlide) < 0.5f || !menu_is_open()) sGlide = 0;
    }
    held |= menu_step();
    held |= yes_no_step();
    sTouchHeld = held;
    sStickX = sx;
    sStickY = sy;
}

static float stick_axis(float v) {
    float kDead = g_settings.stick_dead_zone / 100.0f;
    if (v > kDead) return (v - kDead) / (1 - kDead);
    if (v < -kDead) return (v + kDead) / (1 - kDead);
    return 0;
}

#define STICK_THRESHOLD 0.5f

/* The controller's buttons (XPAD_*), and the left stick's directions as
 * d-pad bits. Under the lock. */
static void controller_state(uint32_t* buttons, uint32_t* stick) {
    *buttons = settings_face_swap(sPadButtons) | sPadHat;
    *stick = (sAxis[1] < -STICK_THRESHOLD ? XPAD_UP : 0) | (sAxis[1] > STICK_THRESHOLD ? XPAD_DOWN : 0) |
             (sAxis[0] < -STICK_THRESHOLD ? XPAD_LEFT : 0) | (sAxis[0] > STICK_THRESHOLD ? XPAD_RIGHT : 0);
}

static const uint32_t kActionBit[BIND_COUNT] = {
    HOST_PAD_SCREEN_UP, HOST_PAD_SCREEN_DOWN, HOST_PAD_SCREEN_LEFT, HOST_PAD_SCREEN_RIGHT,
    HOST_PAD_2, HOST_PAD_1, HOST_PAD_A, HOST_PAD_B, HOST_PAD_PLUS, HOST_PAD_MINUS, HOST_PAD_HOME, HOST_PAD_SHAKE, HOST_PAD_SHAKE2,
    HOST_PAD_2, HOST_PAD_1, HOST_PAD_A, HOST_PAD_B, /* the menus' */
    HOST_PAD_2, HOST_PAD_1, HOST_PAD_A, HOST_PAD_B, /* the minigames' */
};
/* What the menus and minigames have bound apart; the park's don't count there. */
#define LAYER_OWN (HOST_PAD_2 | HOST_PAD_1 | HOST_PAD_A | HOST_PAD_B)

/* Action i, bound to something held, as each layer (LAYER_*) takes it. */
static void action_held(int i, uint32_t held[LAYERS]) {
    int l;
    if (i >= ACT_COUNT) held[ACT_LAYER(i)] |= kActionBit[i];
    else {
        for (l = 0; l < LAYERS; l++)
            if (l == LAYER_PARK || !(kActionBit[i] & LAYER_OWN)) held[l] |= kActionBit[i];
    }
}

/* The buttons held in each layer (LAYER_*), from the controller. */
static void controller(uint32_t b, uint32_t stick, uint32_t held[LAYERS]) {
    uint32_t dirs = 0;
    int i, k;
    for (i = 0; i < LAYERS; i++) held[i] = 0;
    for (i = 0; i < BIND_COUNT; i++) {
        for (k = 0; k < BIND_SLOTS; k++) {
            if (b & g_settings.pad[i][k]) {
                action_held(i, held);
                break;
            }
        }
    }
    if (stick & XPAD_UP) dirs |= HOST_PAD_SCREEN_UP;
    if (stick & XPAD_DOWN) dirs |= HOST_PAD_SCREEN_DOWN;
    if (stick & XPAD_LEFT) dirs |= HOST_PAD_SCREEN_LEFT;
    if (stick & XPAD_RIGHT) dirs |= HOST_PAD_SCREEN_RIGHT;
    for (i = 0; i < LAYERS; i++) held[i] |= dirs;
}

int input_controller_last(void) {
    static int forced = -1;
    if (forced < 0) {
        const char* e = getenv("RECOMP_PROMPTS");
        forced = e && !strcmp(e, "controller");
    }
    return forced || sControllerLast;
}

/* The buttons held at the last read, as the menus and the minigames have
 * them bound. */
static uint32_t sMenuHeld, sGameHeld;

static int read_menu(int chan, uint32_t* held) {
    *held = sMenuHeld;
    return chan == 0;
}

static int read_game(int chan, uint32_t* held) {
    *held = sGameHeld;
    return chan == 0;
}

static void sensors_poll(void);
static void rumble_tick(void);

static int read_pad(int chan, uint32_t* held) {
    static int menuHeld;
    uint32_t buttons, stick, pad[LAYERS], touch;
    int w, h;
    if (chan != 0) return 0;
    game_screen_size(&w, &h);
    pthread_mutex_lock(&sLock);
    controller_state(&buttons, &stick);
    sMode = hle_touch_mode();
    sNoShake = hle_touch_in_start_menu();
    touches(w, h);
    pthread_mutex_unlock(&sLock);
    options_controller(buttons, buttons | stick);
    sensors_poll();
    rumble_tick();
    controller(buttons, stick, pad);
    if (pad[0] | pad[1] | pad[2] || stick_axis(sAxis[2]) != 0 || stick_axis(sAxis[3]) != 0) sControllerLast = 1;
    /* The touch controls work the tab as a remote's buttons would: - on
     * the save file screen opens it. They're the remote's buttons, in the
     * menus too. */
    touch = options_touch_buttons(sTouchHeld) ? 0 : sTouchHeld;
    *held = pad[LAYER_PARK] | touch;
    sMenuHeld = pad[LAYER_MENUS] | touch;
    sGameHeld = pad[LAYER_GAMES] | touch;
    if (menu_is_open()) menuHeld = 1;
    else if (menuHeld && !*held && !sMenuHeld && !sGameHeld) menuHeld = 0;
    if (menuHeld) *held = sMenuHeld = sGameHeld = 0;
    return 1;
}

static int sSensorsOn; /* the motion sensors, below */
static void motion_note(char kind, float x, float y, float z);

static void read_sticks(float* lx, float* ly, float* rx, float* ry) {
    *lx = *ly = *rx = *ry = 0;
    if (menu_is_open()) return;
    *lx = stick_axis(sAxis[0]);
    *ly = -stick_axis(sAxis[1]);
    *rx = stick_axis(sAxis[2]);
    *ry = -stick_axis(sAxis[3]);
    if (sSensorsOn && (*rx != 0 || *ry != 0)) motion_note('s', *rx, *ry, 0);
    if (*lx == 0 && *ly == 0) {
        *lx = sStickX;
        *ly = sStickY;
    }
}

#define LOOK_STICK_PIXELS_PER_SECOND 600.0f

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void read_mouse(float* dx, float* dy) {
    static double last;
    double now = now_seconds();
    float lx, ly, rx, ry, dt = last ? (float)(now - last) : 0;
    if (dt > 0.1f) dt = 0.1f;
    last = now;
    read_sticks(&lx, &ly, &rx, &ry);
    *dx = (sCamX * g_settings.mouse_sensitivity + rx * LOOK_STICK_PIXELS_PER_SECOND * g_settings.stick_speed * dt) *
          (g_settings.invert_turn ? -1 : 1);
    *dy = (sCamY * g_settings.mouse_sensitivity - ry * LOOK_STICK_PIXELS_PER_SECOND * g_settings.stick_speed * dt) *
          (g_settings.invert_tilt ? -1 : 1);
    sCamX = sCamY = 0;
}

static void read_pointer(float* dx, float* dy) {
    *dx = sPtrX * g_settings.mouse_sensitivity;
    *dy = sPtrY * g_settings.mouse_sensitivity;
    sPtrX = sPtrY = 0;
    if (sSensorsOn && (*dx != 0 || *dy != 0)) motion_note('t', *dx, *dy, 0);
}

/* Rumble: the vibrator of the controller pressed last (InputDevice's),
 * or else the handheld's own, through Java (java_call). Each buzz
 * lasts RUMBLE_MS unless sent again, which it is every RESEND_MS while the
 * game keeps the motor on (at each pad read), so a lost "off" can't leave
 * it going. */
extern struct android_app* g_android_app; /* window_android.c */

#define RUMBLE_MS 1000
#define RESEND_MS 400
#define PREVIEW_MS 150

static jobject sGameAudio; /* AudioAttributes for a game's vibration (a global reference) */
static jobject sVibrator;        /* a global reference */
static int32_t sVibratorDevice = -2; /* the device it is for (-1: the handheld's) */
static int sRumbleOn;
static double sRumbleSent, sPreviewEnd;

/* Java, for the game thread. The game runs on fiber stacks (hle_thread.c),
 * which the Java VM takes for an overflowed stack: about half of the calls
 * made from there failed with a StackOverflowError (logged 2026-12-27).
 * So they are made on a thread of their own, and waited for. */
static struct {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    int started;
    int (*fn)(JNIEnv* env, int arg); /* the call to make, or NULL: none */
    int arg, result;
} sJava = {PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, 0, NULL, 0, 0};

static void* java_thread(void* vm) {
    JNIEnv* env;
    int ok = (*(JavaVM*)vm)->AttachCurrentThreadAsDaemon((JavaVM*)vm, &env, NULL) == JNI_OK;
    pthread_mutex_lock(&sJava.lock);
    for (;;) {
        while (!sJava.fn) pthread_cond_wait(&sJava.cond, &sJava.lock);
        sJava.result = -1;
        if (ok && !(*env)->PushLocalFrame(env, 32)) {
            sJava.result = sJava.fn(env, sJava.arg);
            if ((*env)->ExceptionCheck(env)) {
                (*env)->ExceptionClear(env);
                sJava.result = -1;
            }
            (*env)->PopLocalFrame(env, NULL);
        }
        sJava.fn = NULL;
        pthread_cond_broadcast(&sJava.cond);
    }
    return NULL;
}

/* fn(env, arg) on that thread: its result, or -1 if it couldn't be done.
 * Only the game thread asks. */
static int java_call(int (*fn)(JNIEnv* env, int arg), int arg) {
    int r;
    if (!g_android_app) return -1;
    pthread_mutex_lock(&sJava.lock);
    if (!sJava.started) {
        pthread_t t;
        if (pthread_create(&t, NULL, java_thread, g_android_app->activity->vm)) {
            pthread_mutex_unlock(&sJava.lock);
            return -1;
        }
        pthread_detach(t);
        sJava.started = 1;
    }
    sJava.arg = arg;
    sJava.fn = fn;
    pthread_cond_broadcast(&sJava.cond);
    while (sJava.fn) pthread_cond_wait(&sJava.cond, &sJava.lock);
    r = sJava.result;
    pthread_mutex_unlock(&sJava.lock);
    return r;
}

static int jni_failed(JNIEnv* env) {
    if (!(*env)->ExceptionCheck(env)) return 0;
    (*env)->ExceptionClear(env);
    return 1;
}

/* The vibrator to use: the controller's if it has one, else the device's. */
static jobject vibrator(JNIEnv* env) {
    int32_t id = sPadDevice;
    jobject v = NULL;
    jclass vc = (*env)->FindClass(env, "android/os/Vibrator");
    if (id == sVibratorDevice) return sVibrator;
    if (sVibrator) (*env)->DeleteGlobalRef(env, sVibrator);
    sVibrator = NULL;
    sVibratorDevice = id;
    if (!vc) return jni_failed(env), NULL;
    if (id >= 0) {
        jclass ic = (*env)->FindClass(env, "android/view/InputDevice");
        jobject dev = ic ? (*env)->CallStaticObjectMethod(env, ic, (*env)->GetStaticMethodID(env, ic, "getDevice", "(I)Landroid/view/InputDevice;"), id) : NULL;
        if (dev) v = (*env)->CallObjectMethod(env, dev, (*env)->GetMethodID(env, ic, "getVibrator", "()Landroid/os/Vibrator;"));
        if (jni_failed(env)) v = NULL;
        if (v && !(*env)->CallBooleanMethod(env, v, (*env)->GetMethodID(env, vc, "hasVibrator", "()Z"))) v = NULL;
    }
    if (!v) {
        jobject act = g_android_app->activity->clazz;
        jclass cc = (*env)->GetObjectClass(env, act);
        jstring name = (*env)->NewStringUTF(env, "vibrator");
        v = (*env)->CallObjectMethod(env, act, (*env)->GetMethodID(env, cc, "getSystemService", "(Ljava/lang/String;)Ljava/lang/Object;"), name);
        if (jni_failed(env)) v = NULL;
        if (v && !(*env)->CallBooleanMethod(env, v, (*env)->GetMethodID(env, vc, "hasVibrator", "()Z"))) v = NULL;
    }
    if (v) sVibrator = (*env)->NewGlobalRef(env, v);
    jni_failed(env);
    return sVibrator;
}

/* A buzz of ms at the rumble setting's strength, or 0: stopped. */
static int vibrate_java(JNIEnv* env, int ms) {
    static const int kAmplitude[4] = {0, 80, 160, 255};
    jobject v = vibrator(env);
    jclass vc, ec;
    if (!v) return -1;
    vc = (*env)->FindClass(env, "android/os/Vibrator");
    if (ms <= 0 || !g_settings.rumble) {
        (*env)->CallVoidMethod(env, v, (*env)->GetMethodID(env, vc, "cancel", "()V"));
    } else {
        int amp = kAmplitude[g_settings.rumble & 3];
        jobject effect;
        ec = (*env)->FindClass(env, "android/os/VibrationEffect");
        if (!(*env)->CallBooleanMethod(env, v, (*env)->GetMethodID(env, vc, "hasAmplitudeControl", "()Z")))
            amp = -1; /* DEFAULT_AMPLITUDE */
        effect = (*env)->CallStaticObjectMethod(env, ec, (*env)->GetStaticMethodID(env, ec, "createOneShot", "(JI)Landroid/os/VibrationEffect;"),
                                                (jlong)ms, (jint)amp);
        if (effect && !sGameAudio) {
            /* As a game's (AudioAttributes.USAGE_GAME), not a touch's:
             * turning touch feedback off doesn't stop it. */
            jclass bc = (*env)->FindClass(env, "android/media/AudioAttributes$Builder");
            jobject b = bc ? (*env)->NewObject(env, bc, (*env)->GetMethodID(env, bc, "<init>", "()V")) : NULL;
            if (b) {
                (*env)->CallObjectMethod(env, b, (*env)->GetMethodID(env, bc, "setUsage", "(I)Landroid/media/AudioAttributes$Builder;"), 14);
                b = (*env)->CallObjectMethod(env, b, (*env)->GetMethodID(env, bc, "build", "()Landroid/media/AudioAttributes;"));
                if (b && !jni_failed(env)) sGameAudio = (*env)->NewGlobalRef(env, b);
            }
            jni_failed(env);
        }
        if (effect && sGameAudio)
            (*env)->CallVoidMethod(env, v,
                                   (*env)->GetMethodID(env, vc, "vibrate", "(Landroid/os/VibrationEffect;Landroid/media/AudioAttributes;)V"),
                                   effect, sGameAudio);
        else if (effect)
            (*env)->CallVoidMethod(env, v, (*env)->GetMethodID(env, vc, "vibrate", "(Landroid/os/VibrationEffect;)V"), effect);
    }
    return jni_failed(env) ? -1 : 0;
}

static void vibrate(int ms) { java_call(vibrate_java, ms); }

static void rumble(int chan, int on) {
    if (chan != 0 || on == sRumbleOn) return;
    sRumbleOn = on;
    sRumbleSent = now_seconds();
    vibrate(on ? RUMBLE_MS : 0);
}

/* At each pad read: the buzz kept going while it should be, and the
 * preview's ended. */
static void rumble_tick(void) {
    double now = now_seconds();
    if (sPreviewEnd && now >= sPreviewEnd) {
        sPreviewEnd = 0;
        if (!sRumbleOn) vibrate(0);
    }
    if (sRumbleOn && now - sRumbleSent >= RESEND_MS / 1000.0) {
        sRumbleSent = now;
        vibrate(RUMBLE_MS);
    }
}

/* A short buzz at the new strength, when the setting is changed. */
void input_rumble_preview(void) {
    if (sRumbleOn) return;
    vibrate(PREVIEW_MS);
    sPreviewEnd = now_seconds() + PREVIEW_MS / 1000.0;
}

/* ------------------------------------------------------------------------ */
/* The handheld's own motion sensors, for the minigames (motion.h): on
 * while they want them, read on the game thread at each pad read. */

extern struct android_app* g_android_app; /* window_android.c */

static ASensorManager* sSensorManager;
static const ASensor *sAccel, *sGyro;
static ASensorEventQueue* sSensorQueue;
static int sRotation;

static void sensors_find(void) {
    static int tried;
    if (tried) return;
    tried = 1;
    sSensorManager = ASensorManager_getInstanceForPackage("io.github.pokeparkrecomp");
    if (!sSensorManager) return;
    sAccel = ASensorManager_getDefaultSensor(sSensorManager, ASENSOR_TYPE_ACCELEROMETER);
    sGyro = ASensorManager_getDefaultSensor(sSensorManager, ASENSOR_TYPE_GYROSCOPE);
}

/* A device's USB vendor (InputDevice.getVendorId), or 0. */
static int device_vendor(JNIEnv* env, int id) {
    jclass cls = (*env)->FindClass(env, "android/view/InputDevice");
    jobject dev;
    if (!cls) return 0;
    dev = (*env)->CallStaticObjectMethod(env, cls, (*env)->GetStaticMethodID(env, cls, "getDevice", "(I)Landroid/view/InputDevice;"), id);
    if (!dev || (*env)->ExceptionCheck(env)) return 0;
    return (*env)->CallIntMethod(env, dev, (*env)->GetMethodID(env, cls, "getVendorId", "()I"));
}

int input_pad_family(void) {
    static int32_t known = -2;
    static int family = PAD_ICONS_XBOX;
    int32_t id = sPadDevice;
    if (id != known) {
        int v = id >= 0 ? java_call(device_vendor, id) : 0;
        family = v == 0x054C ? PAD_ICONS_PLAYSTATION : v == 0x057E ? PAD_ICONS_NINTENDO : PAD_ICONS_XBOX;
        known = id;
    }
    return family;
}

int input_has_gyro(void) {
    sensors_find();
    return sAccel && sGyro;
}

/* The screen's turn from the device's own way up (Surface.ROTATION_*):
 * the sensors' axes are the device's. By java_call: -1 if it can't be told. */
static int display_rotation(JNIEnv* env, int unused) {
    jobject act = g_android_app->activity->clazz;
    jclass cls = (*env)->GetObjectClass(env, act);
    jobject wm = (*env)->CallObjectMethod(env, act, (*env)->GetMethodID(env, cls, "getWindowManager", "()Landroid/view/WindowManager;"));
    jobject display;
    (void)unused;
    if (!wm || (*env)->ExceptionCheck(env)) return -1;
    cls = (*env)->GetObjectClass(env, wm);
    display = (*env)->CallObjectMethod(env, wm, (*env)->GetMethodID(env, cls, "getDefaultDisplay", "()Landroid/view/Display;"));
    if (!display || (*env)->ExceptionCheck(env)) return -1;
    cls = (*env)->GetObjectClass(env, display);
    return (*env)->CallIntMethod(env, display, (*env)->GetMethodID(env, cls, "getRotation", "()I")) & 3;
}

/* A sensor's reading, in the device's axes, in the controller's (motion.h):
 * x across the screen to the right, y out of it, z down it. */
static void device_to_pad(const float d[3], float out[3]) {
    float sx, sy;
    switch (sRotation) {
    case 1: sx = -d[1]; sy = d[0]; break;
    case 2: sx = -d[0]; sy = -d[1]; break;
    case 3: sx = d[1]; sy = -d[0]; break;
    default: sx = d[0]; sy = d[1];
    }
    out[0] = sx;
    out[1] = d[2];
    out[2] = -sy;
}

/* RECOMP_MOTION_LOG=1: the sensors' readings in the device's axes, and as
 * the controller's, four times a second, for finding how a handheld's
 * sensors sit. */
static void motion_log(int type, const float d[3], const float v[3], double now) {
    static int on = -1;
    static double next[2];
    static float turned[2][3];
    int k = type == ASENSOR_TYPE_GYROSCOPE;
    if (on < 0) {
        const char* e = getenv("RECOMP_MOTION_LOG");
        on = e && *e == '1';
    }
    if (!on) return;
    if (k) {
        int i;
        for (i = 0; i < 3; i++) turned[1][i] += fabsf(d[i]) * 0.005f;
    }
    if (now < next[k]) return;
    next[k] = now + 0.25;
    if (k) {
        fprintf(stderr, "motion: gyro device %+.2f %+.2f %+.2f pad %+.2f %+.2f %+.2f, turned %.2f %.2f %.2f (rotation %d)\n",
                d[0], d[1], d[2], v[0], v[1], v[2], turned[1][0], turned[1][1], turned[1][2], sRotation);
        turned[1][0] = turned[1][1] = turned[1][2] = 0;
    } else {
        fprintf(stderr, "motion: accel device %+.2f %+.2f %+.2f pad %+.2f %+.2f %+.2f\n", d[0], d[1], d[2], v[0],
                v[1], v[2]);
    }
}

/* RECOMP_MOTION_RECORD=<file>: every reading, for playing a hand's own
 * movements back through motion.h: a or g, the time in ns, and the reading
 * as the sensor gave it, in the device's axes. At most about 20 minutes. */
static void motion_record(char kind, int64_t at, const float v[3]) {
    static FILE* f;
    static int tried, left = 400000;
    if (!tried) {
        const char* e = getenv("RECOMP_MOTION_RECORD");
        tried = 1;
        if (e && *e) f = fopen(e, "w");
    }
    if (!f || left <= 0) return;
    fprintf(f, "%c %lld %.4f %.4f %.4f\n", kind, (long long)at, v[0], v[1], v[2]);
    if (--left % 300 == 0) fflush(f);
}

/* And what else the pointer goes by: r, a display turn other than the one
 * gone by (or -1: not told), and that one; y, the turning as the game took
 * it, and whether there was any; s, the right stick; t, the touch or mouse. */
static void motion_note(char kind, float x, float y, float z) {
    float v[3] = {x, y, z};
    motion_record(kind, (int64_t)(now_seconds() * 1e9), v);
}

/* Whether it is the gyroscope whose driver spoils it (gyro_sh5001.h): known
 * on the AYN Thor. RECOMP_GYRO_FIX=0 leaves it as it is, 1 has it so on any. */
static int gyro_spoiled(void) {
    char model[PROP_VALUE_MAX] = "";
    const char *name = ASensor_getName(sGyro), *e = getenv("RECOMP_GYRO_FIX");
    if (e && *e) return *e == '1';
    __system_property_get("ro.product.model", model);
    return name && !strncmp(name, "sh5001", 6) && strstr(model, "Thor");
}

static void sensors_poll(void) {
    static int64_t lastAccel, lastGyro;
    static int spoiled;
    static double nextTurn;
    double now = now_seconds();
    int want = motion_wanted(now) && input_has_gyro();
    ASensorEvent ev[16];
    ssize_t n, i;
    if (want && !sSensorQueue) {
        ALooper* looper = ALooper_forThread();
        if (!looper) looper = ALooper_prepare(ALOOPER_PREPARE_ALLOW_NON_CALLBACKS);
        sSensorQueue = ASensorManager_createEventQueue(sSensorManager, looper, 0x5E45, NULL, NULL);
        if (!sSensorQueue) return;
    }
    if (want != sSensorsOn && sSensorQueue) {
        if (want) {
            /* The display's turn alone. The AYN Thor's sensors sit as its
             * screen does: logged 2026-11-23, tipping it forward turned it
             * round the device's y and its rest read upright with the
             * display's turn, but a quarter turn more had that read as
             * rolling, and tilt steering lean hard to one side. */
            int turn = java_call(display_rotation, 0);
            if (turn >= 0) sRotation = turn;
            nextTurn = now + 0.5;
            motion_note('r', (float)turn, 0, 0);
            spoiled = gyro_spoiled();
            sh5001_start();
            ASensorEventQueue_registerSensor(sSensorQueue, sAccel, 10000, 0);
            ASensorEventQueue_registerSensor(sSensorQueue, sGyro, 5000, 0);
            lastAccel = lastGyro = 0;
        } else {
            ASensorEventQueue_disableSensor(sSensorQueue, sAccel);
            ASensorEventQueue_disableSensor(sSensorQueue, sGyro);
            motion_off();
        }
        sSensorsOn = want;
    }
    if (!sSensorsOn) return;
    if (now >= nextTurn) {
        /* Asked again while on: just as the game comes up, the display can
         * still be the other way (a round recorded 2026-12-26 began so). */
        int turn = java_call(display_rotation, 0);
        nextTurn = now + 0.5;
        if (turn != sRotation) motion_note('r', (float)turn, (float)sRotation, 0);
        if (turn >= 0 && turn != sRotation) {
            sRotation = turn;
            motion_off();
        }
    }
    while ((n = ASensorEventQueue_getEvents(sSensorQueue, ev, 16)) > 0) {
        for (i = 0; i < n; i++) {
            float v[3];
            float d[3] = {ev[i].data[0], ev[i].data[1], ev[i].data[2]};
            if (ev[i].type == ASENSOR_TYPE_GYROSCOPE && spoiled) {
                if (lastGyro && ev[i].timestamp - lastGyro > 25000000) sh5001_start();
                sh5001_fix(d);
            }
            device_to_pad(d, v);
            motion_log(ev[i].type, ev[i].data, v, now);
            motion_record(ev[i].type == ASENSOR_TYPE_GYROSCOPE ? 'g' : 'a', ev[i].timestamp, ev[i].data);
            if (ev[i].type == ASENSOR_TYPE_ACCELEROMETER) {
                motion_accel(v, lastAccel ? (ev[i].timestamp - lastAccel) * 1e-9f : 0, now);
                lastAccel = ev[i].timestamp;
            } else if (ev[i].type == ASENSOR_TYPE_GYROSCOPE) {
                motion_gyro(v, lastGyro ? (ev[i].timestamp - lastGyro) * 1e-9f : 0, now);
                lastGyro = ev[i].timestamp;
            }
        }
    }
}

static int read_gyro(float* yaw, float* pitch) {
    int on = motion_gyro_read(yaw, pitch, now_seconds());
    if (sSensorsOn) motion_note('y', *yaw, *pitch, (float)on);
    return on;
}
static int read_tilt(float* roll, float* pitch) { return motion_tilt_read(roll, pitch, now_seconds()); }

static int script_input(uint32_t held) { return options_script(held) || menu_is_open(); }

void input_init(void) {
    g_host_pad_read = read_pad;
    g_host_menu_read = read_menu;
    g_host_game_read = read_game;
    g_host_script_input = script_input;
    g_host_pad_rumble = rumble;
    g_host_mouse_read = read_mouse;
    prompts_init();
    g_host_pointer_read = read_pointer;
    g_host_sticks_read = read_sticks;
    g_host_gyro_read = read_gyro;
    g_host_tilt_read = read_tilt;
}

/* ------------------------------------------------------------------------ */
/* The menus and the touch controls, drawn over the picture */

int menu_is_open(void) { return options_is_open(); }
void menu_controller(uint32_t raw, uint32_t nav) { options_controller(raw, nav); }

static uint32_t* sPx;
static int sW, sH;
static unsigned sGeneration;

unsigned menu_generation(void) { return sGeneration; }

/* Lays color c (0xAARRGGBB) over pixel d with coverage a (0-1). */
static void blend(uint32_t* d, uint32_t c, float a) {
    float sa = (c >> 24) / 255.0f * a, da = (*d >> 24) / 255.0f, oa = sa + da * (1 - sa);
    uint32_t out;
    int k;
    if (sa <= 0) return;
    out = (uint32_t)(oa * 255 + 0.5f) << 24;
    for (k = 0; k < 24; k += 8) {
        float sc = (float)(c >> k & 255), dc = (float)(*d >> k & 255);
        out |= (uint32_t)((sc * sa + dc * da * (1 - sa)) / oa + 0.5f) << k;
    }
    *d = out;
}

/* A disc, its edge smoothed, or a ring of width `ring` if that's > 0. */
static void disc(float cx, float cy, float r, float ring, uint32_t c) {
    int x, y, x0 = (int)(cx - r - 1), x1 = (int)(cx + r + 1), y0 = (int)(cy - r - 1), y1 = (int)(cy + r + 1);
    for (y = y0 < 0 ? 0 : y0; y <= y1 && y < sH; y++) {
        for (x = x0 < 0 ? 0 : x0; x <= x1 && x < sW; x++) {
            float d = hypotf(x + 0.5f - cx, y + 0.5f - cy), a = r - d + 0.5f;
            if (ring > 0 && d < r - ring) a = d - (r - ring) + 0.5f;
            if (a <= 0) continue;
            blend(&sPx[(size_t)y * sW + x], c, a > 1 ? 1 : a);
        }
    }
}

/* The next character of UTF-8 text (a byte that begins none: Latin-1). */
static uint16_t text_char(const char** s) {
    const uint8_t* p = (const uint8_t*)*s;
    uint32_t c = p[0];
    if (c >= 0xE0 && c < 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
        *s += 3;
        return (uint16_t)((c & 15) << 12 | (p[1] & 63u) << 6 | (p[2] & 63u));
    }
    if (c >= 0xC2 && c < 0xE0 && (p[1] & 0xC0) == 0x80) {
        *s += 2;
        return (uint16_t)((c & 31) << 6 | (p[1] & 63u));
    }
    *s += 1;
    return (uint16_t)c;
}

/* Text in the game's font and the game's language (translate.h), centred
 * on (cx, cy), size pixels tall, and narrowed to at most maxWidth. */
static void text(const char* s, float cx, float cy, float size, float maxWidth, uint32_t c) {
    static uint8_t cov[64 * 64];
    int cw, ch, base, left, advance, total = 0, x, y;
    const char* p;
    float k, pen;
    if (!hle_font_metrics(&cw, &ch, &base) || cw * ch > (int)sizeof(cov)) return;
    s = tr(s);
    k = size / ch;
    for (p = s; *p;) {
        if (hle_font_glyph(text_char(&p), cov, &left, &advance)) total += advance;
    }
    if (total * k > maxWidth && total > 0) k = maxWidth / total;
    pen = cx - total * k / 2;
    for (p = s; *p;) {
        int bx, by, gw = (int)(cw * k), gh = (int)(ch * k);
        if (!hle_font_glyph(text_char(&p), cov, &left, &advance)) continue;
        bx = (int)(pen + left * k);
        by = (int)(cy - gh / 2.0f);
        for (y = 0; y < gh; y++) {
            for (x = 0; x < gw; x++) {
                int u = (int)(x / k), v = (int)(y / k), px = bx + x, py = by + y;
                if (u >= cw || v >= ch || px < 0 || py < 0 || px >= sW || py >= sH || !cov[v * cw + u]) continue;
                blend(&sPx[(size_t)py * sW + px], c, cov[v * cw + u] / 255.0f);
            }
        }
        pen += advance * k;
    }
}

/* The stick, at (sx, sy), and button b, held or not. Each stays inside
 * its circle's box (control_box), and no two boxes overlap. */
static void draw_stick_base(void) {
    float x, y, r;
    place(&kStick, sW, sH, &x, &y, &r);
    disc(x, y, r, 0, 0x40000000u);
    disc(x, y, r, r * 0.06f, 0x90FFFFFFu);
}

static void draw_knob(float sx, float sy) {
    float x, y, r;
    place(&kStick, sW, sH, &x, &y, &r);
    disc(x + sx * r * 0.6f, y - sy * r * 0.6f, r * 0.42f, 0, 0xA0FFFFFFu);
}

static void draw_control(const Control* c, int held) {
    float x, y, r;
    size_t len = strlen(c->label);
    place(c, sW, sH, &x, &y, &r);
    disc(x, y, r, 0, held ? 0x90FFFFFFu : 0x50000000u);
    disc(x, y, r, r * 0.08f, 0xA0FFFFFFu);
    text(c->label, x, y, len > 2 ? r * 0.55f : r * 1.1f, r * 1.7f, held ? 0xFF303030u : 0xFFFFFFFFu);
}

static void draw_button(int b, int held) { draw_control(&kButtons[b], held); }

/* The title's "Touch the screen", where its "Please Press 2" was (taken
 * off while the screen's touched: hle_prompts.c), with a dark edge to read
 * on the moving picture. */
static void draw_title_hint(void) {
    static const int kEdge[8][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    float size = sH * 0.05f, cx = sW / 2.0f, cy = sH * 0.77f, e = size * 0.06f + 1;
    int i;
    for (i = 0; i < 8; i++) text("Touch the screen", cx + kEdge[i][0] * e, cy + kEdge[i][1] * e, size, sW * 0.6f, 0xC0000000u);
    text("Touch the screen", cx, cy, size, sW * 0.6f, 0xFFFFFFFFu);
}

/* A control's box (x, y, w, h), on the screen. */
static void control_box(const Control* c, int* box) {
    float x, y, r;
    int x0, y0, x1, y1;
    place(c, sW, sH, &x, &y, &r);
    x0 = (int)(x - r) - 2, y0 = (int)(y - r) - 2, x1 = (int)(x + r) + 3, y1 = (int)(y + r) + 3;
    x0 = x0 < 0 ? 0 : x0, y0 = y0 < 0 ? 0 : y0, x1 = x1 > sW ? sW : x1, y1 = y1 > sH ? sH : y1;
    box[0] = x0, box[1] = y0, box[2] = x1 > x0 ? x1 - x0 : 0, box[3] = y1 > y0 ? y1 - y0 : 0;
}

/* Box back to what's under the controls: the Options tab's picture, or
 * nothing. */
static void clear_box(const uint32_t* under, const int* box) {
    int y;
    for (y = box[1]; y < box[1] + box[3]; y++) {
        uint32_t* d = sPx + (size_t)y * sW + box[0];
        if (under) memcpy(d, under + (size_t)y * sW + box[0], (size_t)box[2] * 4);
        else memset(d, 0, (size_t)box[2] * 4);
    }
}

/* The stick's box without its knob (what's under it, the base and the
 * ring), kept from the last whole redraw: a move of the stick copies it
 * back and draws just the knob, a fifth of the smoothed pixels. */
static uint32_t* sStickBase;
static int sStickBox[4];

static void keep_stick_base(void) {
    int y;
    control_box(&kStick, sStickBox);
    free(sStickBase);
    sStickBase = (uint32_t*)malloc((size_t)sStickBox[2] * sStickBox[3] * 4 + 4);
    if (!sStickBase) return;
    for (y = 0; y < sStickBox[3]; y++)
        memcpy(sStickBase + (size_t)y * sStickBox[2], sPx + (size_t)(sStickBox[1] + y) * sW + sStickBox[0],
               (size_t)sStickBox[2] * 4);
}

/* The stick redrawn at (sx, sy), from its kept base. */
static void redraw_stick(const uint32_t* under, float sx, float sy) {
    int y;
    if (!sStickBase) {
        clear_box(under, sStickBox);
        draw_stick_base();
    } else {
        for (y = 0; y < sStickBox[3]; y++)
            memcpy(sPx + (size_t)(sStickBox[1] + y) * sW + sStickBox[0], sStickBase + (size_t)y * sStickBox[2],
                   (size_t)sStickBox[2] * 4);
    }
    draw_knob(sx, sy);
}

static void grow(int* part, const int* box) {
    int x1, y1;
    if (!box[2] || !box[3]) return;
    if (!part[2]) {
        memcpy(part, box, 4 * sizeof(int));
        return;
    }
    x1 = part[0] + part[2] > box[0] + box[2] ? part[0] + part[2] : box[0] + box[2];
    y1 = part[1] + part[3] > box[1] + box[3] ? part[1] + part[3] : box[1] + box[3];
    part[0] = part[0] < box[0] ? part[0] : box[0];
    part[1] = part[1] < box[1] ? part[1] : box[1];
    part[2] = x1 - part[0];
    part[3] = y1 - part[1];
}

/* What menu_draw's image last changed by: only part sPart (x, y, w, h), if
 * sPartOnly, for the device to copy just that. */
static int sPart[4], sPartOnly;

int menu_changed_part(int* r) {
    if (!sPartOnly) return 0;
    memcpy(r, sPart, sizeof(sPart));
    return 1;
}

/* sPx made w x h; 0 if it can't be. */
static int sized(int w, int h) {
    if (w != sW || h != sH || !sPx) {
        free(sPx);
        sPx = (uint32_t*)malloc((size_t)w * h * 4);
        if (!sPx) return 0;
        sW = w;
        sH = h;
    }
    return 1;
}

const uint32_t* menu_draw(int w, int h) {
    static unsigned lastBase;
    static uint32_t drawnHeld;
    static int drawnX, drawnY, drawn, special;
    const uint32_t* opt = options_draw(w, h);
    int touching = !menu_is_open() && !input_controller_last(), mode = sMode;
    /* The controls while the game can be played; hidden on the title, in
     * the story's scenes, while a message waits to be read (a touch
     * anywhere goes on) or a Yes/No to be answered (Yes or No touched),
     * and a Skip in their place in a movie. A message closes for a
     * quarter of a second before its Yes/No opens: the controls stay
     * hidden half a second after one, not to flicker. */
    static int64_t talked;
    int64_t now = now_ms();
    int show;
    if (mode == HLE_TOUCH_MESSAGE || mode == HLE_TOUCH_YES_NO) talked = now;
    show = touching && g_settings.touch_controls && mode == HLE_TOUCH_PLAY && now - talked > 500;
    int skip = touching && mode == HLE_TOUCH_MOVIE, hint = touching && mode == HLE_TOUCH_TITLE;
    unsigned base = 2166136261u;
    /* What's under the controls, and where: all of it redrawn only when
     * that changes. Held buttons and the stick (in eighths) redraw only
     * their own boxes, which the device then copies alone: the whole of a
     * phone's screen, drawn and uploaded on every move of the stick, made
     * the frame rate stutter. */
    unsigned parts[5] = {(unsigned)(show | skip << 1 | hint << 2 | sNoShake << 3),opt ? options_draws() : ~0u, (unsigned)w, (unsigned)h,
                         (unsigned)hle_font_metrics(&(int){0}, &(int){0}, &(int){0})};
    int i, sx = (int)(sStickX * 8), sy = (int)(sStickY * 8);
    uint32_t held = sTouchHeld;
    for (i = 0; i < 5; i++) base = (base ^ parts[i]) * 16777619u;
    if (skip || hint) {
        /* Drawn whole, once each time it changes. */
        if (base != lastBase || !special) {
            if (!sized(w, h)) return opt;
            if (opt) memcpy(sPx, opt, (size_t)w * h * 4);
            else memset(sPx, 0, (size_t)w * h * 4);
            if (skip) draw_control(&kSkip, 0);
            else draw_title_hint();
            sPartOnly = 0;
            sGeneration++;
        }
        lastBase = base;
        drawn = 0; /* (the controls, next, drawn whole) */
        special = 1;
        return sPx;
    }
    special = 0;
    if (!show) {
        static unsigned lastDraws, lastRest;
        /* All but the Options image's drawing. */
        unsigned rest = (unsigned)w * 31u + (unsigned)h * 7u + parts[0] * 3u + parts[4];
        if (base != lastBase || drawn) {
            /* The Options rows scrolled, nothing else: only their part
             * copied. */
            sPartOnly = !drawn && opt && rest == lastRest && options_draws() == lastDraws + 1 &&
                        options_changed_part(sPart);
            sGeneration++;
        }
        lastDraws = opt ? options_draws() : ~0u;
        lastRest = rest;
        lastBase = base;
        drawn = 0;
        return opt;
    }
    if (base != lastBase || !sPx || !drawn) {
        if (!sized(w, h)) return opt;
        if (opt) memcpy(sPx, opt, (size_t)w * h * 4);
        else memset(sPx, 0, (size_t)w * h * 4);
        draw_stick_base();
        keep_stick_base();
        draw_knob(sStickX, sStickY);
        for (i = 0; i < BUTTONS; i++)
            if (SHOWN(i)) draw_button(i, (held & kButtons[i].bit) != 0);
        sPartOnly = 0;
        sGeneration++;
    } else if (held != drawnHeld || sx != drawnX || sy != drawnY) {
        int box[4];
        memset(sPart, 0, sizeof(sPart));
        if (sx != drawnX || sy != drawnY) {
            redraw_stick(opt, sStickX, sStickY);
            grow(sPart, sStickBox);
        }
        for (i = 0; i < BUTTONS; i++) {
            if (((held ^ drawnHeld) & kButtons[i].bit) == 0 || !SHOWN(i)) continue;
            control_box(&kButtons[i], box);
            clear_box(opt, box);
            draw_button(i, (held & kButtons[i].bit) != 0);
            grow(sPart, box);
        }
        /* (A held bit with no button of its own, the stick's directions,
         * changes nothing drawn.) */
        if (sPart[2] && sPart[3]) {
            sPartOnly = 1;
            sGeneration++;
        }
    }
    lastBase = base;
    drawnHeld = held;
    drawnX = sx;
    drawnY = sy;
    drawn = 1;
    return sPx;
}
