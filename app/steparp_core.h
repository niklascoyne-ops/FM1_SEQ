/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* STEP ARP core: a 16-step arpeggiator with per-step lanes.
 * Pure logic with no SDK calls, so it can be tested on a computer.
 * Time is in milliseconds (unsigned, wrapping). Output goes through
 * sa_out(), which the firmware glue implements. */
#ifndef STEPARP_CORE_H
#define STEPARP_CORE_H
#include <stdint.h>
#include <string.h>

enum { SA_STEPS = 16, SA_HELD = 16, SA_QUEUE = 64 };
enum { SA_ON, SA_VEL, SA_GATE, SA_CHANCE, SA_TRANS, SA_OCT, SA_RATCH, SA_CC, SA_LANES };
enum { SA_UP, SA_DOWN, SA_UPDOWN, SA_DOWNUP, SA_RANDOM, SA_PLAYED, SA_CHORD, SA_DIRS };
enum { SA_RATE_4, SA_RATE_8, SA_RATE_8T, SA_RATE_16, SA_RATE_16T, SA_RATE_32, SA_RATES };
enum { SA_CLOCK_AUTO, SA_CLOCK_INT, SA_CLOCK_EXT };
enum { SA_EV_ON, SA_EV_OFF, SA_EV_STEP };

static const int16_t sa_lane_min[SA_LANES] = {0, 1, 5, 0, -24, -3, 1, 0};
static const int16_t sa_lane_max[SA_LANES] = {1, 127, 200, 100, 24, 3, 4, 127};
static const int16_t sa_lane_def[SA_LANES] = {1, 100, 50, 100, 0, 0, 1, 64};
static const int16_t sa_lane_inc[SA_LANES] = {1, 1, 5, 5, 1, 1, 1, 1};
static const uint8_t sa_rate_clocks[SA_RATES] = {24, 12, 8, 6, 4, 3};

struct sa_event { uint32_t due; uint16_t gate; uint8_t type, note, vel, gen; };

struct steparp {
    /* Pattern and settings (what you edit). */
    int16_t lane[SA_LANES][SA_STEPS];
    uint8_t length, rate, dir, range, swing, latch;
    uint8_t out_channel, in_channel; /* out 0..15; in 0 = omni, 1..16 */
    uint8_t clock_source, clock_out;
    uint8_t cc_number, cc_enabled, cc_last; /* CC lane: controller number, on/off, last value sent */
    uint16_t bpm;
    /* Notes coming in. */
    uint8_t held[SA_HELD], held_n;
    uint8_t latched[SA_HELD], latched_n;
    /* Transport. */
    uint8_t running, external, auto_started, play_step, flash, muted;
    uint32_t boundaries, pos, clocks;
    uint32_t next_ms, next_frac;      /* internal clock: next step boundary */
    uint32_t out_next_ms, out_frac;   /* MIDI clock output */
    uint32_t ext_last_ms, ext_period_us, ext_seen_ms;
    uint8_t ext_present, ext_running;
    /* Scheduler. */
    struct sa_event queue[SA_QUEUE];
    unsigned queued;
    uint8_t active[128], gen[128];
    uint32_t rng;
};

/* Implemented by the glue: one complete short MIDI message. */
static void sa_out(struct steparp *a, uint8_t status, uint8_t d1, uint8_t d2, unsigned bytes);

static uint32_t sa_random(struct steparp *a)
{
    uint32_t x = a->rng ? a->rng : 0x9e3779b9U;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return a->rng = x;
}
static int sa_clamp(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void sa_lane_reset(struct steparp *a, unsigned lane)
{
    for (unsigned s = 0; s < SA_STEPS; ++s) a->lane[lane][s] = sa_lane_def[lane];
}
static void sa_lane_randomize(struct steparp *a, unsigned lane)
{
    for (unsigned s = 0; s < SA_STEPS; ++s) {
        int lo = sa_lane_min[lane], hi = sa_lane_max[lane], v;
        uint32_t r = sa_random(a);
        switch (lane) {
        case SA_ON: v = (r % 100) < 80; break;                 /* mostly on */
        case SA_VEL: v = 60 + (int)(r % 68); break;
        case SA_GATE: v = 5 * (4 + (int)(r % 17)); break;      /* 20..100% */
        case SA_CHANCE: v = (r % 3) ? 100 : 5 * (8 + (int)(r % 11)); break;
        case SA_TRANS: { static const int8_t t[8] = {0, 0, 0, 12, -12, 7, 5, 3}; v = t[r % 8]; break; }
        case SA_OCT: v = (r % 4) ? 0 : ((r >> 8) & 1) ? 1 : -1; break;
        case SA_CC: v = (int)(r % 128); break;
        default: v = (r % 5) ? 1 : 2 + (int)((r >> 8) % 3); break;
        }
        a->lane[lane][s] = (int16_t)sa_clamp(v, lo, hi);
    }
}
static void sa_init(struct steparp *a)
{
    memset(a, 0, sizeof *a);
    for (unsigned l = 0; l < SA_LANES; ++l) sa_lane_reset(a, l);
    /* A musical starting point: an accent on the beat, a short rest. */
    a->lane[SA_VEL][0] = a->lane[SA_VEL][8] = 120;
    a->lane[SA_VEL][4] = a->lane[SA_VEL][12] = 110;
    a->lane[SA_ON][7] = a->lane[SA_ON][15] = 0;
    a->length = 16; a->rate = SA_RATE_16; a->dir = SA_UP; a->range = 1; a->swing = 50;
    a->bpm = 120; a->clock_source = SA_CLOCK_AUTO;
    a->cc_number = 74; a->cc_last = 0xff; /* CC 74 is often filter cutoff */
    a->rng = 0x1234567U;
}

/* ---- Notes in ---------------------------------------------------------- */
static int sa_find(const uint8_t *list, unsigned n, unsigned note)
{
    for (unsigned i = 0; i < n; ++i) if (list[i] == note) return (int)i;
    return -1;
}
static void sa_remove(uint8_t *list, uint8_t *n, unsigned note)
{
    int i = sa_find(list, *n, note);
    if (i < 0) return;
    memmove(list + i, list + i + 1, (size_t)(*n - (unsigned)i - 1));
    --*n;
}
static const uint8_t *sa_notes(const struct steparp *a, unsigned *n)
{
    if (a->latch) { *n = a->latched_n; return a->latched; }
    *n = a->held_n; return a->held;
}

/* ---- Output and scheduling --------------------------------------------- */
static void sa_push(struct steparp *a, uint32_t due, unsigned type, unsigned note, unsigned vel,
                    unsigned gate, unsigned gen)
{
    if (a->queued == SA_QUEUE) {
        /* Full: never lose a note-off. Drop the latest note-on instead. */
        if (type != SA_EV_OFF) return;
        for (unsigned i = a->queued; i--;)
            if (a->queue[i].type == SA_EV_ON) { a->queue[i] = a->queue[--a->queued]; break; }
        if (a->queued == SA_QUEUE) return;
    }
    struct sa_event *e = &a->queue[a->queued++];
    e->due = due; e->type = (uint8_t)type; e->note = (uint8_t)note;
    e->vel = (uint8_t)vel; e->gate = (uint16_t)gate; e->gen = (uint8_t)gen;
}
static void sa_note_off_now(struct steparp *a, unsigned note)
{
    if (!a->active[note]) return;
    a->active[note] = 0;
    sa_out(a, (uint8_t)(0x80 | a->out_channel), (uint8_t)note, 0, 3);
}
static void sa_all_off(struct steparp *a)
{
    a->queued = 0;
    for (unsigned n = 0; n < 128; ++n) sa_note_off_now(a, n);
}

/* Step length in microseconds at the current tempo. */
static uint32_t sa_step_us(const struct steparp *a)
{
    unsigned clocks = sa_rate_clocks[a->rate];
    if (a->external && a->ext_period_us) return a->ext_period_us * clocks;
    return (uint32_t)(2500000UL * clocks / a->bpm); /* 60e6 / 24 = 2.5e6 */
}
static unsigned sa_tempo(const struct steparp *a)
{
    if (a->external && a->ext_period_us) return (2500000U + a->ext_period_us / 2) / a->ext_period_us;
    return a->bpm;
}

/* Pick the notes for one step. Returns how many were written to out[]. */
static unsigned sa_pick(struct steparp *a, uint8_t out[SA_HELD])
{
    unsigned n;
    const uint8_t *src = sa_notes(a, &n);
    if (!n) return 0;
    uint8_t base[SA_HELD];
    memcpy(base, src, n);
    if (a->dir != SA_PLAYED)
        for (unsigned i = 1; i < n; ++i)
            for (unsigned j = i; j && base[j - 1] > base[j]; --j) {
                uint8_t t = base[j]; base[j] = base[j - 1]; base[j - 1] = t;
            }
    unsigned range = a->range ? a->range : 1;
    if (a->dir == SA_CHORD) {
        unsigned shift = 12U * (a->pos++ % range);
        for (unsigned i = 0; i < n; ++i) out[i] = (uint8_t)sa_clamp(base[i] + (int)shift, 0, 127);
        return n;
    }
    unsigned total = n * range, k = a->pos++, i;
    switch (a->dir) {
    case SA_DOWN: i = total - 1 - k % total; break;
    case SA_UPDOWN:
    case SA_DOWNUP: {
        if (total < 2) { i = 0; break; }
        unsigned period = 2 * total - 2, p = k % period;
        i = p < total ? p : period - p;
        if (a->dir == SA_DOWNUP) i = total - 1 - i;
        break;
    }
    case SA_RANDOM: i = sa_random(a) % total; break;
    default: i = k % total; break; /* UP and PLAYED */
    }
    out[0] = (uint8_t)sa_clamp(base[i % n] + 12 * (int)(i / n), 0, 127);
    return 1;
}

static void sa_play_step(struct steparp *a, unsigned index, uint32_t due)
{
    a->play_step = (uint8_t)index;
    a->flash = 1;
    /* The CC lane runs on every step, also rests, like a modulation lane. */
    if (a->cc_enabled && !a->muted) {
        uint8_t value = (uint8_t)a->lane[SA_CC][index];
        if (value != a->cc_last) {
            sa_out(a, (uint8_t)(0xb0 | a->out_channel), a->cc_number, value, 3);
            a->cc_last = value;
        }
    }
    if (!a->lane[SA_ON][index]) return;
    unsigned n;
    (void)sa_notes(a, &n);
    if (!n) return;
    int chance = a->lane[SA_CHANCE][index];
    if (chance < 100 && (int)(sa_random(a) % 100) >= chance) return;
    uint8_t notes[SA_HELD];
    unsigned count = sa_pick(a, notes);
    if (a->muted) return; /* muted: keep the pattern moving, play nothing */
    int offset = a->lane[SA_TRANS][index] + 12 * a->lane[SA_OCT][index];
    unsigned ratchets = (unsigned)a->lane[SA_RATCH][index];
    uint32_t step_ms = (sa_step_us(a) + 500U) / 1000U;
    uint32_t sub = step_ms / ratchets;
    if (!sub) sub = 1;
    uint32_t gate = sub * (uint32_t)a->lane[SA_GATE][index] / 100U;
    if (ratchets > 1 && gate >= sub) gate = sub > 2 ? sub - 2 : 1; /* repeats need a gap */
    if (gate < 3) gate = 3;
    if (gate > 60000U) gate = 60000U;
    for (unsigned r = 0; r < ratchets; ++r)
        for (unsigned i = 0; i < count; ++i) {
            int note = notes[i] + offset;
            if (note < 0 || note > 127) continue;
            sa_push(a, due + r * sub, SA_EV_ON, (unsigned)note,
                    (unsigned)a->lane[SA_VEL][index], gate, 0);
        }
}

/* One grid boundary (unswung). Odd steps move later by the swing amount. */
static void sa_boundary(struct steparp *a, uint32_t due)
{
    unsigned index = a->boundaries % a->length;
    unsigned odd = a->boundaries & 1U;
    ++a->boundaries;
    if (odd && a->swing > 50) {
        uint32_t delay = (uint32_t)((uint64_t)sa_step_us(a) * 2U * (a->swing - 50U) / 100U / 1000U);
        sa_push(a, due + delay, SA_EV_STEP, index, 0, 0, 0);
    } else sa_play_step(a, index, due);
}

/* ---- Transport --------------------------------------------------------- */
static void sa_start(struct steparp *a, uint32_t now, unsigned automatic)
{
    a->running = 1; a->auto_started = (uint8_t)automatic;
    a->boundaries = 0; a->pos = 0; a->clocks = 0; a->cc_last = 0xff;
    a->next_ms = now; a->next_frac = 0;
    a->out_next_ms = now; a->out_frac = 0;
    if (!a->external && a->clock_out) sa_out(a, 0xfa, 0, 0, 1);
}
static void sa_stop(struct steparp *a)
{
    if (a->running && !a->external && a->clock_out) sa_out(a, 0xfc, 0, 0, 1);
    a->running = 0; a->auto_started = 0;
    sa_all_off(a);
}

/* Which clock drives the arp right now. */
static unsigned sa_use_external(const struct steparp *a)
{
    return a->clock_source == SA_CLOCK_EXT || (a->clock_source == SA_CLOCK_AUTO && a->ext_present);
}

static void sa_note_in(struct steparp *a, unsigned on, unsigned note, uint32_t now)
{
    if (note > 127) return;
    if (on) {
        if (!a->held_n) a->latched_n = 0; /* a fresh chord replaces the latched one */
        if (sa_find(a->held, a->held_n, note) < 0 && a->held_n < SA_HELD) a->held[a->held_n++] = (uint8_t)note;
        if (sa_find(a->latched, a->latched_n, note) < 0 && a->latched_n < SA_HELD)
            a->latched[a->latched_n++] = (uint8_t)note;
    } else {
        sa_remove(a->held, &a->held_n, note);
    }
    (void)now; /* starting and stopping is done by the caller for all tracks */
}
static void sa_set_latch(struct steparp *a, unsigned on)
{
    a->latch = (uint8_t)on;
    if (on) { memcpy(a->latched, a->held, a->held_n); a->latched_n = a->held_n; }
}
static void sa_panic(struct steparp *a)
{
    a->held_n = a->latched_n = 0;
    sa_stop(a);
    sa_out(a, (uint8_t)(0xb0 | a->out_channel), 123, 0, 3);
}
static void sa_set_mute(struct steparp *a, unsigned on)
{
    a->muted = (uint8_t)on;
    if (on) { a->queued = 0; for (unsigned n = 0; n < 128; ++n) sa_note_off_now(a, n); }
}

/* Realtime MIDI input (clock, start, stop). */
static void sa_realtime(struct steparp *a, uint8_t status, uint32_t now)
{
    if (status == 0xf8) {
        if (a->ext_seen_ms && now - a->ext_last_ms < 250U) {
            uint32_t dt = (now - a->ext_last_ms) * 1000U;
            a->ext_period_us = a->ext_period_us ? (a->ext_period_us * 7U + dt) / 8U : dt;
        }
        a->ext_last_ms = now; a->ext_seen_ms = now; a->ext_present = 1;
        if (a->running && a->external) {
            if (a->clocks % sa_rate_clocks[a->rate] == 0) sa_boundary(a, now);
            ++a->clocks;
        }
    } else if (status == 0xfa || status == 0xfb) {
        a->ext_present = 1; a->ext_seen_ms = now;
        if (a->clock_source == SA_CLOCK_INT) return;
        if (a->running && !a->external) sa_stop(a);
        a->external = 1;
        if (status == 0xfa || !a->running) {
            a->running = 1; a->auto_started = 0;
            if (status == 0xfa) { a->boundaries = a->pos = a->clocks = 0; }
        }
    } else if (status == 0xfc) {
        if (a->external && a->running) sa_stop(a);
    }
}

/* Call often. Runs the internal clock, clock-loss check and the queue. */
static void sa_poll(struct steparp *a, uint32_t now)
{
    /* External clock lost: stop after a short silence. */
    if (a->ext_present && now - a->ext_seen_ms > 400U) {
        a->ext_present = 0;
        if (a->external && a->running) sa_stop(a);
    }
    unsigned want_external = sa_use_external(a);
    if (want_external != a->external) {
        if (a->running) sa_stop(a);
        a->external = (uint8_t)want_external;
    }
    if (a->running && !a->external) {
        /* Catch up at most a few steps; after a long stall, restart the grid. */
        if ((int32_t)(now - a->next_ms) > 250) { a->next_ms = now; a->next_frac = 0; }
        while ((int32_t)(now - a->next_ms) >= 0) {
            sa_boundary(a, a->next_ms);
            uint32_t us = sa_step_us(a) + a->next_frac;
            a->next_ms += us / 1000U; a->next_frac = us % 1000U;
        }
        if (a->clock_out) {
            if ((int32_t)(now - a->out_next_ms) > 250) { a->out_next_ms = now; a->out_frac = 0; }
            while ((int32_t)(now - a->out_next_ms) >= 0) {
                sa_out(a, 0xf8, 0, 0, 1);
                uint32_t us = 2500000U / a->bpm + a->out_frac;
                a->out_next_ms += us / 1000U; a->out_frac = us % 1000U;
            }
        }
    }
    /* Run due events, earliest first. */
    for (unsigned work = 0; work < 64; ++work) {
        int best = -1;
        for (unsigned i = 0; i < a->queued; ++i)
            if ((int32_t)(now - a->queue[i].due) >= 0 &&
                (best < 0 || (int32_t)(a->queue[i].due - a->queue[best].due) < 0 ||
                 (a->queue[i].due == a->queue[best].due && a->queue[i].type == SA_EV_OFF)))
                best = (int)i;
        if (best < 0) break;
        struct sa_event e = a->queue[best];
        a->queue[best] = a->queue[--a->queued];
        if (e.type == SA_EV_STEP) {
            if (a->running) sa_play_step(a, e.note, e.due);
        } else if (e.type == SA_EV_ON) {
            if (!a->running) continue;
            if (a->active[e.note]) sa_note_off_now(a, e.note);
            a->active[e.note] = 1;
            uint8_t gen = ++a->gen[e.note];
            sa_out(a, (uint8_t)(0x90 | a->out_channel), e.note, e.vel, 3);
            sa_push(a, e.due + e.gate, SA_EV_OFF, e.note, 0, 0, gen);
        } else if (a->active[e.note] && a->gen[e.note] == e.gen) {
            sa_note_off_now(a, e.note);
        }
    }
}
#endif
