/* The gyroscope of the AYN Thor (a Senodia SH5001), its driver's own
 * corrections taken back (input_android.c).
 *
 * The chip at rest reads a few degrees a second (4 on this one), and the driver
 * takes that off before anyone sees it, Android's uncalibrated sensor
 * included. It does so badly (worked out from three rounds of aiming
 * recorded 2026-12-26):
 * - Over every 30 readings that vary little, their mean becomes the new
 *   zero, a slow steady turn's as well: some of the turn is lost, and
 *   afterwards it turns by itself.
 * - While any axis turns faster than about 12 degrees a second, nothing is
 *   taken off at all: every quick turn is 4 degrees a second off about z,
 *   always the same way, and the pointer crept to the left.
 *
 * Both can be seen in the readings. The chip counts in whole steps and the
 * zero is in eighths of one, so the part of a step left over says which
 * zero was taken off, none being whole steps on all axes. A new zero is the
 * mean of the last 30 readings, so what is added back is followed exactly.
 * What isn't known is where the zero stood at the start, and exactly what
 * the chip reads at rest: both are estimated as it goes, from the jumps as
 * the driver stops and starts taking it off, and from the hand being about
 * still while the driver finds a new zero. */
#pragma once
#include <math.h>
#include <string.h>

#define GYRO_STEP (2000.0 / 32768 * 3.14159265358979 / 180) /* rad/s, one step of the chip's */
#define GYRO_WINDOW 29      /* the readings before the present one that make a new zero */
#define GYRO_FAST 180       /* steps: with all axes whole and one above this, no zero was taken off */
#define GYRO_ZERO_OFF 100.0 /* steps: how far from none its reading at rest may be: each chip has its own */
#define GYRO_HAND_OFF 0.5   /* how far from still a hand is over 30 readings, as a share of how far they vary */
#define GYRO_HAND_LEAST 5.0 /* steps: and at least this */
#define GYRO_JUMP_OFF 3.0   /* steps: how far off a jump is measured, turning evenly */
#define GYRO_BEND_OFF 0.3   /* and for each step the turning changes by meanwhile */
#define GYRO_JUMP_MOST 200  /* steps: a bigger jump is the hand's, not the zero */
#define GYRO_ODD 5          /* new zeros too soon after another before the readings are left alone */

static struct {
    int known, plain;         /* a zero is being followed; none is taken off now */
    int part[3];              /* eighths of a step its readings end in */
    double taken[3];          /* the zero taken off, from an unknown start */
    double last[GYRO_WINDOW][3];
    int count, since;         /* readings so far, and since the last new zero */
    int odd;                  /* new zeros too soon after another, lately */
    int jumped;               /* the reading before was where it stopped (1) or started (-1) */
    double rest[3];           /* what the chip reads at rest, from that same start */
    double zero[3];           /* and from nothing */
    double rr, rz, zz;        /* how sure of the two (variances, and what they share) */
} sSh5001;

/* The sensor turned on, or readings missed: the zero taken off is anyone's guess. */
static void sh5001_start(void) {
    sSh5001.known = sSh5001.plain = sSh5001.count = sSh5001.jumped = sSh5001.since = sSh5001.odd = 0;
}

/* Something measured, off by about off: a * rest + b * zero is m[]. */
static void sh5001_learn(double a, double b, const double m[3], double off) {
    double pr = a * sSh5001.rr + b * sSh5001.rz, pz = a * sSh5001.rz + b * sSh5001.zz;
    double s = a * pr + b * pz + off * off, kr = pr / s, kz = pz / s;
    int i;
    for (i = 0; i < 3; i++) {
        double e = m[i] - a * sSh5001.rest[i] - b * sSh5001.zero[i];
        sSh5001.rest[i] += kr * e;
        sSh5001.zero[i] += kz * e;
    }
    sSh5001.rr -= kr * pr;
    sSh5001.rz -= kr * pz;
    sSh5001.zz -= kz * pz;
}

/* The driver stopped or started taking its zero off at the reading before s:
 * the jump there, less the turning's own change as before and after it, is
 * that zero. */
static void sh5001_jump(const double s[3]) {
    const double* at = sSh5001.last[(sSh5001.count + GYRO_WINDOW - 1) % GYRO_WINDOW];
    const double* a = sSh5001.last[(sSh5001.count + GYRO_WINDOW - 2) % GYRO_WINDOW];
    const double* b = sSh5001.last[(sSh5001.count + GYRO_WINDOW - 3) % GYRO_WINDOW];
    double m[3], bend = 0;
    int i;
    if (sSh5001.count < 3) return;
    for (i = 0; i < 3; i++) {
        double before = a[i] - b[i], after = s[i] - at[i];
        double jump = at[i] - a[i] - (before + after) / 2;
        if (fabs(jump) > GYRO_JUMP_MOST) return;
        m[i] = sSh5001.jumped * jump - sSh5001.taken[i];
        if (fabs(after - before) > bend) bend = fabs(after - before);
    }
    /* zero - rest: the start both are counted from */
    sh5001_learn(-1, 1, m, GYRO_JUMP_OFF + GYRO_BEND_OFF * bend);
}

/* A reading v (rad/s, in the device's axes), put right. */
static void sh5001_fix(float v[3]) {
    double s[3];
    int part[3], i, k, jumped = 0, same = 1, whole = 1, fast = 0;
    if (sSh5001.odd > GYRO_ODD) return;
    for (i = 0; i < 3; i++) {
        s[i] = v[i] / GYRO_STEP;
        part[i] = (int)floor((s[i] - floor(s[i])) * 8 + 0.5) & 7;
        if (part[i] != sSh5001.part[i]) same = 0;
        if (part[i]) whole = 0;
        if (fabs(s[i]) > GYRO_FAST) fast = 1;
    }
    if (!sSh5001.known) {
        /* As if what the driver takes off were right. */
        for (i = 0; i < 3; i++) {
            sSh5001.part[i] = part[i];
            sSh5001.rest[i] = sSh5001.taken[i] = -part[i] / 8.0;
        }
        sSh5001.rr = 60.0 * 60; /* it may just have taken a turn for the zero */
        sSh5001.rz = 0;
        if (sSh5001.zz <= 0) sSh5001.zz = GYRO_ZERO_OFF * GYRO_ZERO_OFF; /* else as learned before */
        sSh5001.known = 1;
        sSh5001.plain = whole && fast;
    } else if (same || (whole && (sSh5001.plain || fast))) {
        int plain = !same;
        if (plain != sSh5001.plain && sSh5001.count > 1) jumped = plain ? 1 : -1;
        sSh5001.plain = plain;
    } else {
        /* A new zero. Too soon after another, time after time, this isn't
         * the driver known here: its readings are left alone. */
        double vary = 0;
        for (i = 0; i < 3; i++) {
            double to = s[i], part8 = ((8 - part[i]) & 7) / 8.0;
            double lo = s[i], hi = s[i];
            for (k = 0; k < GYRO_WINDOW; k++) {
                double l = sSh5001.last[k][i];
                to += l;
                if (l < lo) lo = l;
                if (l > hi) hi = l;
            }
            if (hi - lo > vary) vary = hi - lo;
            to = sSh5001.count >= GYRO_WINDOW ? sSh5001.taken[i] + to / GYRO_WINDOW : sSh5001.taken[i];
            sSh5001.taken[i] = floor(to - part8 + 0.5) + part8;
            sSh5001.part[i] = part[i];
        }
        sSh5001.plain = 0;
        if (sSh5001.since < GYRO_WINDOW) sSh5001.odd++;
        else if (sSh5001.odd > 0) sSh5001.odd--;
        sSh5001.since = 0;
        if (sSh5001.count >= GYRO_WINDOW) sh5001_learn(1, 0, sSh5001.taken, GYRO_HAND_LEAST + GYRO_HAND_OFF * vary);
    }
    if (sSh5001.jumped && !jumped) sh5001_jump(s);
    sSh5001.jumped = jumped;
    sSh5001.since++;
    memcpy(sSh5001.last[sSh5001.count % GYRO_WINDOW], s, sizeof(s));
    if (++sSh5001.count >= GYRO_WINDOW * 1000) sSh5001.count -= GYRO_WINDOW * 900;
    for (i = 0; i < 3; i++)
        v[i] = (float)((sSh5001.plain ? s[i] - sSh5001.zero[i] : s[i] + sSh5001.taken[i] - sSh5001.rest[i]) * GYRO_STEP);
}
