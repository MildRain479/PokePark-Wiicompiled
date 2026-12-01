/* Controller input from the host, for the Wii Remote HLE (hle_wpad.c).
 * The platform layer (recomp/boot/input_win32.c) sets the hooks; without
 * them the remote is connected but nothing is pressed. */
#pragma once

#include <stdint.h>

/* The Wii Remote's buttons, as printed on it. The d-pad directions are the
 * remote's own (UP points toward the IR end); hle_wpad.c turns the
 * on-screen directions below into them for a remote held sideways. */
enum {
    HOST_PAD_SCREEN_UP = 1 << 0,
    HOST_PAD_SCREEN_DOWN = 1 << 1,
    HOST_PAD_SCREEN_LEFT = 1 << 2,
    HOST_PAD_SCREEN_RIGHT = 1 << 3,
    HOST_PAD_A = 1 << 4,
    HOST_PAD_B = 1 << 5,
    HOST_PAD_1 = 1 << 6,
    HOST_PAD_2 = 1 << 7,
    HOST_PAD_PLUS = 1 << 8,
    HOST_PAD_MINUS = 1 << 9,
    HOST_PAD_HOME = 1 << 10,
    HOST_PAD_SHAKE = 1 << 11,
    /* The second shake key: in minigames, a shake is a press of one
     * shake key after the other (hle_wpad.c). */
    HOST_PAD_SHAKE2 = 1 << 12,
};

/* Fills the HOST_PAD_* bits held on remote chan (0-3); returns 0 if that
 * remote is not connected. */
extern int (*g_host_pad_read)(int chan, uint32_t* held);
/* The same remote's buttons as the game's menus have them bound (the
 * title, the save files, the Pad, talking): 2, 1, A and B from their own
 * bindings, the rest as in the park. Read right after g_host_pad_read,
 * from the same reading; NULL: the park's. */
extern int (*g_host_menu_read)(int chan, uint32_t* held);
/* The same, as the minigames have them bound (in a minigame's scene). */
extern int (*g_host_game_read)(int chan, uint32_t* held);
/* Turns the rumble motor of remote chan on or off. */
extern void (*g_host_pad_rumble)(int chan, int on);
/* Mouse movement since the last call, in pixels (x right, y down), while
 * the mouse is captured for the camera; 0 otherwise. Set by the platform
 * layer, read by the camera patch (hle_camera.c). */
extern void (*g_host_mouse_read)(float* dx, float* dy);
/* The same movement, collected separately for the remote's pointer in
 * minigames that use it (hle_motion.c). */
extern void (*g_host_pointer_read)(float* dx, float* dy);
/* The controller's sticks, -1 to 1 each (x right, y up), dead zone taken
 * off; 0 without a controller. */
extern void (*g_host_sticks_read)(float* lx, float* ly, float* rx, float* ry);
/* Gyro aiming (boot/motion.h): the controller's turn since the last call,
 * in radians, right and up; returns 0 with it off or no gyroscope. */
extern int (*g_host_gyro_read)(float* yaw, float* pitch);
/* Gyro steering: the controller's tilt now, in radians: its right side
 * down (positive), and turned about its left-right axis, the far edge up
 * (positive), from no set level; returns 0 with it off or no sensor. */
extern int (*g_host_tilt_read)(float* roll, float* pitch);
/* Scripted input (RECOMP_PAD_SCRIPT, for test runs), the HOST_PAD_* bits
 * held, offered to the host's menus first; returns 1 if they took it, and
 * then the game doesn't get it. */
extern int (*g_host_script_input)(uint32_t held);
/* Button prompts (hle_prompts.c). The icon for a Wii Remote button (a
 * HOST_PAD_* bit; HOST_PAD_SCREEN_UP stands for the whole d-pad), as
 * coverage 0-255 in a w x h box, top row first: what the player has bound
 * to it in a layer (LAYER_*: the park, the menus, the minigames), on the
 * device used last. Returns 0 if there is none (the game's own glyph
 * stays). */
extern int (*g_host_prompt_icon)(uint32_t button, int layer, uint8_t* coverage, int w, int h);
/* Changes whenever those icons may have. */
extern uint32_t (*g_host_prompt_generation)(void);
/* Whether the screen was touched last (on a phone; NULL elsewhere): the
 * title's "Please Press 2" is taken off then. Changes only with the
 * generation. */
extern int (*g_host_touch_last)(void);
/* The name of what the player has bound to a button (a HOST_PAD_* bit) on
 * the device used last, as the settings menu shows it ("Q", "LB"); "" if
 * nothing is. For text that names it (hle_text.c). */
extern void (*g_host_button_name)(uint32_t button, char* out, int n);
/* Which of the minigames' motion is on, with a gyroscope to give it
 * (HOST_MOTION_*), and whether what the player holds that has it is the
 * handheld itself (else a controller): for text that says to tilt or turn
 * it (hle_text.c). */
enum { HOST_MOTION_AIM = 1, HOST_MOTION_STEER = 2 };
extern int (*g_host_motion_text)(int* handheld);
/* The language the game's text started in (host_settings.h's LANGUAGE_*,
 * in this order), for text written in it (hle_text.c). */
enum { HOST_TEXT_EN, HOST_TEXT_JP, HOST_TEXT_FR, HOST_TEXT_DE, HOST_TEXT_IT, HOST_TEXT_ES, HOST_TEXTS };
extern int (*g_host_text_language)(void);
/* What the game shows, for the touch controls (hle_touch_state.c's
 * hle_touch_mode): a movie that can be skipped (hle_movie_skip), the
 * title screen, a message waiting to be read, a Yes/No to answer, a
 * cutscene, a start menu screen worked by touch (hle_start_menu_cursor),
 * or the game itself. */
enum { HLE_TOUCH_PLAY, HLE_TOUCH_MOVIE, HLE_TOUCH_TITLE, HLE_TOUCH_MESSAGE, HLE_TOUCH_YES_NO, HLE_TOUCH_CUTSCENE,
       HLE_TOUCH_MENU };
int hle_touch_mode(void);
void hle_movie_skip(void);
/* With a Yes/No up (HLE_TOUCH_YES_NO), highlights Yes (1) or No (0) on it,
 * for a 2 pressed next to answer (the Pad's: for left or right first). */
void hle_yes_no_answer(int yes);
/* The one highlighted on it: Yes (1) or No (0); -1 while that's moving
 * over, or not known. */
int hle_yes_no_highlighted(void);
/* The start menu's screen worked by touch, and its cursor (hle_pause.c):
 * the save files (rows 0 and 1 the four files, 2 Arcade; two columns),
 * Choose Your Picture (two rows of four), or a file's menu (three rows:
 * Play in PokePark, Password, Options), Choose Your Picture's Yes/No (a
 * row of two: Yes, No), or "New game created!" (its OK); 0 if none is up.
 * The row and column are -1 while the cursor's still sliding over. */
enum { HLE_MENU_FILES = 1, HLE_MENU_PICTURE, HLE_MENU_FILE, HLE_MENU_YES_NO, HLE_MENU_OK };
int hle_start_menu_cursor(int* row, int* column);
/* The start menu's scene is up (the title, the save files and their
 * screens): no shaking there, for the touch controls. */
int hle_touch_in_start_menu(void);
