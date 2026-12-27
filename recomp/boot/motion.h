/* Motion sensors, for the minigames (hle_motion.c): gyro aiming (the
 * pointer moved by turning the controller) and gyro steering (the
 * controller tilted like a wheel). Shared by input_win32.c (a controller's
 * sensors, through SDL3) and input_android.c (the handheld's own), which
 * give it readings in the controller's axes: x to the right, y out of its
 * face, z toward the player (along it, toward the near edge) - SDL's. For
 * a handheld held up, the screen is the face.
 *
 * Accelerometer readings are of gravity's push, any unit: at rest they
 * point up. Aiming goes by where the controller points, not by adding up
 * turns: its frame is followed with the gyroscope (radians a second, about
 * each axis by the right hand), and the pointer moves with the heading of
 * its x axis (about the way up) and its turn about x. Both depend on how it
 * is held alone, so however it got there, held as before it points as
 * before. (Turning speeds added up instead keep a little of every tilt and
 * roll on the way: up to 3 degrees after seven simulated targets.) The
 * accelerometer only says roughly, as it turns, where up is, its
 * lean to one side taken as how the controller is held: the AYN Thor's
 * reads 2 m/s2 too much to the right, as if held 12 degrees crooked.
 *
 * Tilt goes by a way up of its own, turned with the gyroscope and led by
 * the accelerometer: steering is how far the right side is down, climbing how far the controller is turned about its x axis,
 * from how it was held (the minigame takes the start as level). */
#pragma once
#include <math.h>

#include "host_settings.h"

#define MOTION_STALE 0.25    /* seconds without readings: none */
#define MOTION_WANTED 1.0    /* seconds the sensors stay on after the game last asked */
#define MOTION_STILL 0.01f   /* rad/s, about all axes together: slower is taken as none */
#define MOTION_REST 0.02f    /* rad/s: within this for a second, it lies still, and what the gyro says is its drift */
#define MOTION_DRIFT 0.1f    /* rad/s: the most taken as drift */
#define MOTION_AIM_SETTLE 1.0f   /* radians turned: how slowly aiming's way up follows the accelerometer */
#define MOTION_AIM_SMOOTH 0.3f   /* seconds the accelerometer is averaged over for that */
#define MOTION_LEAN_SETTLE 10.0f /* seconds: how slowly its usual lean to one side is learned */
/* Seconds: how quickly the way up follows the accelerometer. With a gyro
 * the way up turns with it and only slowly goes by the accelerometer, which
 * also feels every push (a car's turns and bumps, a hand's shake); without
 * one, quickly. */
#define MOTION_SETTLE 0.06f
#define MOTION_SETTLE_GYRO 0.5f

static struct {
    float up[3];               /* the way up, in the controller's axes (unit) */
    int haveUp;
    double lastGyro;           /* when the last gyro reading came */
    float aimUp[3], aimNorth[3]; /* up and a level direction, followed by the gyroscope, in its axes */
    float aimTo[3];            /* up as the accelerometer has it, averaged */
    float lean, aimAge;        /* the accelerometer's usual lean to the right; seconds followed */
    float drift[3], lo[3], hi[3], sum[3], restFor; /* the gyroscope's drift, and the second being judged */
    int restCount;
    float yaw, pitch;          /* turning since the pointer was last read, right and up */
    double lastReading;        /* when the last gyro or accelerometer reading came */
    double aimAsked, steerAsked; /* when the game last asked */
} sMotion;

/* Whether the sensors should be on: the game asked for them lately, with
 * the setting on. */
static int motion_wanted(double now) {
    return (g_settings.gyro_aim && now - sMotion.aimAsked < MOTION_WANTED) ||
           (g_settings.gyro_steer && now - sMotion.steerAsked < MOTION_WANTED);
}

/* The sensors turned off: what they said is forgotten. */
static void motion_off(void) {
    sMotion.haveUp = 0;
    sMotion.aimAge = 0;
    sMotion.restFor = 0;
    sMotion.yaw = sMotion.pitch = 0;
    sMotion.lastReading = sMotion.lastGyro = 0;
}

static float motion_unit(float v[3]) {
    float len = sqrtf(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len > 0) v[0] /= len, v[1] /= len, v[2] /= len;
    return len;
}

/* Up as the accelerometer has it (a, unit), for motion_gyro to ease
 * aiming's way up to. */
static void motion_aim_up(const float a[3], float dt) {
    float *up = sMotion.aimUp, *n = sMotion.aimNorth, to[3], k, d;
    int i, first = sMotion.aimAge <= 0;
    if (dt <= 0 || dt > 0.1f) dt = 0.005f;
    sMotion.aimAge += dt;
    /* An average at first, so one shaken reading at the start counts little. */
    k = dt / (sMotion.aimAge < MOTION_LEAN_SETTLE ? sMotion.aimAge : MOTION_LEAN_SETTLE);
    sMotion.lean = first ? a[0] : sMotion.lean + (a[0] - sMotion.lean) * k;
    to[0] = a[0] - sMotion.lean;
    to[1] = a[1];
    to[2] = a[2];
    if (motion_unit(to) <= 0) return;
    k = first ? 1 : 1.0f - expf(-dt / MOTION_AIM_SMOOTH);
    for (i = 0; i < 3; i++) sMotion.aimTo[i] += (to[i] - sMotion.aimTo[i]) * k;
    if (!first) return;
    for (i = 0; i < 3; i++) up[i] = to[i], n[i] = i == 0;
    d = n[0] * up[0] + n[1] * up[1] + n[2] * up[2];
    for (i = 0; i < 3; i++) n[i] -= up[i] * d;
    if (motion_unit(n) <= 0) sMotion.aimAge = 0;
}

static void motion_accel(const float a[3], float dt, double now) {
    float u[3] = {a[0], a[1], a[2]}, k;
    int i;
    if (motion_unit(u) <= 0) return;
    k = sMotion.haveUp ? 1.0f - expf(-(dt > 0 ? dt : 0) /
                                     (now - sMotion.lastGyro < MOTION_STALE ? MOTION_SETTLE_GYRO : MOTION_SETTLE))
                       : 1.0f;
    for (i = 0; i < 3; i++) sMotion.up[i] += (u[i] - sMotion.up[i]) * k;
    motion_unit(sMotion.up);
    motion_aim_up(u, dt);
    sMotion.haveUp = 1;
    sMotion.lastReading = now;
}

/* The gyroscope's drift, learned whenever it lies still for a second: no
 * hand holds it as steady. */
static void motion_drift(const float g[3], float dt) {
    int i, still = 1;
    if (sMotion.restFor <= 0) {
        for (i = 0; i < 3; i++) sMotion.lo[i] = sMotion.hi[i] = g[i], sMotion.sum[i] = 0;
        sMotion.restCount = 0;
    }
    for (i = 0; i < 3; i++) {
        if (g[i] < sMotion.lo[i]) sMotion.lo[i] = g[i];
        if (g[i] > sMotion.hi[i]) sMotion.hi[i] = g[i];
        if (sMotion.hi[i] - sMotion.lo[i] > MOTION_REST || fabsf(g[i]) > MOTION_DRIFT) still = 0;
        sMotion.sum[i] += g[i];
    }
    sMotion.restCount++;
    sMotion.restFor += dt;
    if (still && sMotion.restFor < 1) return;
    if (still)
        for (i = 0; i < 3; i++) sMotion.drift[i] = sMotion.sum[i] / sMotion.restCount;
    sMotion.restFor = 0;
}

/* v, fixed in the room, in the axes of a controller turned by t (radians):
 * it turns the other way. */
static void motion_turn(float v[3], const float t[3]) {
    float a[3], b[3];
    int i;
    a[0] = v[1] * t[2] - v[2] * t[1];
    a[1] = v[2] * t[0] - v[0] * t[2];
    a[2] = v[0] * t[1] - v[1] * t[0];
    b[0] = a[1] * t[2] - a[2] * t[1];
    b[1] = a[2] * t[0] - a[0] * t[2];
    b[2] = a[0] * t[1] - a[1] * t[0];
    for (i = 0; i < 3; i++) v[i] += a[i] + b[i] * 0.5f;
    motion_unit(v);
}

/* Where it points: the heading of its x axis, left positive, and its turn
 * about x, the far edge up positive. 0 stood on its side (no heading). */
static int motion_aim(float* heading, float* tilt) {
    const float *up = sMotion.aimUp, *n = sMotion.aimNorth;
    if (fabsf(up[0]) > 0.95f) return 0;
    *heading = atan2f(up[1] * n[2] - up[2] * n[1], n[0]);
    *tilt = atan2f(-up[2], up[1]);
    return 1;
}

static float motion_wrap(float a) {
    const float pi = 3.14159265f;
    return a > pi ? a - 2 * pi : a < -pi ? a + 2 * pi : a;
}

static void motion_gyro(const float g[3], float dt, double now) {
    float t[3], e[3], h0, p0, h1, p1, k;
    const float *up = sMotion.aimUp, *to = sMotion.aimTo;
    int i, had;
    if (!sMotion.haveUp || sMotion.aimAge <= 0 || dt <= 0 || dt > 0.1f) return;
    sMotion.lastReading = sMotion.lastGyro = now;
    motion_drift(g, dt);
    for (i = 0; i < 3; i++) t[i] = (g[i] - sMotion.drift[i]) * dt;
    motion_turn(sMotion.up, t); /* tilt's */
    for (i = 0; i < 3; i++) t[i] = g[i] - sMotion.drift[i];
    if (t[0] * t[0] + t[1] * t[1] + t[2] * t[2] < MOTION_STILL * MOTION_STILL) return;
    for (i = 0; i < 3; i++) t[i] *= dt;
    had = motion_aim(&h0, &p0);
    motion_turn(sMotion.aimUp, t);
    motion_turn(sMotion.aimNorth, t);
    /* The accelerometer's average turns along: left as it was before the
     * turn, it pulled a quick flick up back down (10 of 56 degrees, in a
     * round recorded 2026-12-27). */
    motion_turn(sMotion.aimTo, t);
    /* And toward the accelerometer's up, by how far it turned: that's when
     * the gyroscope goes wrong, and held still, the pointer stays put. */
    k = sqrtf(t[0] * t[0] + t[1] * t[1] + t[2] * t[2]) / MOTION_AIM_SETTLE;
    e[0] = (up[2] * to[1] - up[1] * to[2]) * k;
    e[1] = (up[0] * to[2] - up[2] * to[0]) * k;
    e[2] = (up[1] * to[0] - up[0] * to[1]) * k;
    motion_turn(sMotion.aimUp, e);
    motion_turn(sMotion.aimNorth, e);
    if (!had || !motion_aim(&h1, &p1)) return;
    sMotion.yaw -= motion_wrap(h1 - h0);
    sMotion.pitch += motion_wrap(p1 - p0);
}

/* g_host_gyro_read: the turning since the last call, in radians, right and
 * up, times the gyro speed setting; 0 with gyro aiming off or no sensor. */
static int motion_gyro_read(float* yaw, float* pitch, double now) {
    *yaw = *pitch = 0;
    sMotion.aimAsked = now;
    if (!g_settings.gyro_aim || !sMotion.lastReading || now - sMotion.lastReading > MOTION_STALE) {
        sMotion.yaw = sMotion.pitch = 0;
        return 0;
    }
    *yaw = sMotion.yaw * g_settings.gyro_speed;
    *pitch = sMotion.pitch * g_settings.gyro_speed;
    if (g_settings.invert_tilt) *pitch = -*pitch;
    sMotion.yaw = sMotion.pitch = 0;
    return 1;
}

/* g_host_tilt_read: the tilt now, in radians: the right side down
 * (positive) or up, and the turn about x (the far edge up: more positive),
 * level or not; 0 with gyro steering off or no sensor. */
static int motion_tilt_read(float* roll, float* pitch, double now) {
    float x;
    *roll = *pitch = 0;
    sMotion.steerAsked = now;
    if (!g_settings.gyro_steer || !sMotion.haveUp || now - sMotion.lastReading > MOTION_STALE) return 0;
    x = sMotion.up[0] > 1 ? 1 : sMotion.up[0] < -1 ? -1 : sMotion.up[0];
    *roll = asinf(-x);
    *pitch = atan2f(-sMotion.up[2], sMotion.up[1]);
    return 1;
}
