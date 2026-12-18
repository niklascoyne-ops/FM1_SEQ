/* SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception */
/* STEP ARP for the FM-1: a standalone MIDI step arpeggiator.
 * This file replaces the FM1 Open panel UI (original kept as screen.c.original).
 * Hold notes on the keys (or send MIDI notes in); the arp plays them through
 * a 16-step pattern and sends the result out over USB/BLE MIDI.
 *
 * 8 tracks: each has its own pattern, settings, MIDI channel and mute.
 * MIDI notes on channel 1-8 go to track 1-8; the keys play the selected track.
 *
 * Controls
 *   ALGORITHM encoder  page: STEPS / ARP / CLOCK / MIDI / CC / KEYS
 *   K1..K4             the four values shown at the bottom of the screen
 *   SELECT encoder     select track 1-8
 *   PRESETS encoder    move the step cursor
 *   SAVE               mute/unmute the selected track
 *   PLAY               start/stop (internal clock); playing a key also starts it
 *   ARP                latch on/off
 *   SEQ                keys mode: NOTES (play chords) / STEPS (white keys = steps 1-16)
 *   OCT- / OCT+        move the keyboard an octave (NOTES mode) or previous/next lane (STEPS mode)
 *   HOME               back to the STEPS page
 *   REC                randomize the current lane     FX   reset the current lane
 *   EDIT / GLO / SCL / LFO / ENV   jump to ARP / CLOCK / MIDI / CC / KEYS page
 *   Note names follow Ableton Live: MIDI note 60 = C3.
 */
#include "instrument.h"
#include "fm1_engine_control.h"
#include <string.h>

struct steparp;
static void sa_out(struct steparp *a, uint8_t status, uint8_t d1, uint8_t d2, unsigned bytes);
#include "steparp_core.h"

enum { OCT_DOWN, OCT_UP, FX, SCL, ENV, LFO, EDIT, GLO, HOME, SAVE, ARP, SEQ, PLAY, REC };
#define BUTTON(b) (1U << (b))
enum { PAGE_STEPS, PAGE_ARP, PAGE_CLOCK, PAGE_MIDI, PAGE_CC, PAGE_KEYS, PAGES };
enum { BACK = 0x0000, PANEL = 0x18e3, TEXT = 0xef5d, ACCENT = 0x07ff, DIM = 0x738e,
       GREEN = 0x07e0, AMBER = 0xfd20, FAINT = 0x2945 };
static const uint16_t lane_color[SA_LANES] = {0x07e0, 0x3c9f, 0x07bf, 0xfd20, 0xac9f, 0xed18, 0xfba5, 0xffe0};
static const char *const lane_short[SA_LANES] = {"ON", "VEL", "GATE", "PROB", "TRNS", "OCT", "RTCH", "CC"};
static const char *const lane_long[SA_LANES] = {"ON/OFF", "VELOCITY", "GATE", "CHANCE", "TRANSPOSE", "OCTAVE", "RATCHET", "CC VALUE"};
static const char *const rate_names[SA_RATES] = {"1/4", "1/8", "1/8T", "1/16", "16T", "1/32"};
static const char *const dir_names[SA_DIRS] = {"UP", "DOWN", "UPDN", "DNUP", "RAND", "PLAY", "CHRD"};
static const char *const clock_names[3] = {"AUTO", "INT", "EXT"};
static const char *const page_names[PAGES] = {"1/6 STEPS", "2/6 ARP", "3/6 CLOCK", "4/6 MIDI", "5/6 CC", "6/6 KEYS"};
static const uint8_t white_keys[16] = {0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26};

enum { TRACKS = 8 };
static struct steparp tracks[TRACKS];
static unsigned cur; /* selected track */
#define arp (tracks[cur])
static unsigned clock_out_setting;
static uint8_t key_track[27];
static unsigned page, lane = SA_VEL, cursor, step_keys, sound, out_ports;
enum { KEY_LOW_DEFAULT = 48, KEY_COUNT = 27 }; /* 48 = C2 in Ableton's naming */
static int key_low = KEY_LOW_DEFAULT;
static uint8_t key_note[27];
static uint32_t previous_buttons, previous_keys, led_cache, button_led_cache;
static const char *notice;
static uint32_t notice_until;

static void note_in(unsigned t, unsigned on, unsigned note, uint32_t now);
/* ---- MIDI input: routing task -> control task ---------------------------- */
enum { IN_QUEUE = 128 };
static struct { volatile unsigned read, write; uint32_t data[IN_QUEUE], time[IN_QUEUE]; } input;
static void barrier(void)
{
#ifndef FM1_HOST_TEST
    __asm__ volatile("csync" ::: "memory");
#endif
}
/* Called from fm1_app_midi_received (routing task). Never blocks. */
void steparp_midi_in(unsigned source, const uint8_t *m, size_t n)
{
    (void)source;
    if (!m || !n || n > 3) return;
    unsigned w = input.write;
    if (w - input.read >= IN_QUEUE) return;
    input.data[w % IN_QUEUE] = m[0] | ((n > 1 ? m[1] : 0U) << 8) | ((n > 2 ? m[2] : 0U) << 16);
    input.time[w % IN_QUEUE] = fm1_millis();
    barrier();
    input.write = w + 1U;
}
static void input_drain(uint32_t now)
{
    for (unsigned work = 0; work < IN_QUEUE && input.read != input.write; ++work) {
        unsigned r = input.read;
        barrier();
        uint32_t d = input.data[r % IN_QUEUE], t = input.time[r % IN_QUEUE];
        barrier();
        input.read = r + 1U;
        uint8_t status = (uint8_t)d, d1 = (uint8_t)(d >> 8), d2 = (uint8_t)(d >> 16);
        if (status >= 0xf8 || status == 0xf2) {
            for (unsigned i = 0; i < TRACKS; ++i) {
                if (status == 0xff) sa_panic(&tracks[i]);
                else sa_realtime(&tracks[i], status, t);
            }
            continue;
        }
        unsigned type = status & 0xf0U, channel = status & 15U;
        /* Channel 1-8 -> track 1-8; other channels play the selected track. */
        unsigned track = channel < TRACKS ? channel : cur;
        if (type == 0x90 && d2) note_in(track, 1, d1, now);
        else if (type == 0x80 || type == 0x90) note_in(track, 0, d1, now);
        else if (type == 0xb0 && (d1 == 120 || d1 == 123)) {
            tracks[track].held_n = tracks[track].latched_n = 0;
            sa_all_off(&tracks[track]);
        }
    }
}

/* ---- MIDI output: buffered so a busy port never loses a note-off ---------- */
enum { OUT_QUEUE = 256 };
static struct { uint8_t m[3], bytes, ports; } out_queue[OUT_QUEUE];
static unsigned out_read, out_write;
static void sa_out(struct steparp *a, uint8_t status, uint8_t d1, uint8_t d2, unsigned bytes)
{
    (void)a;
    /* Optional: also play the FM-1's own sound (track 1, MIDI channel 1). */
    unsigned kind = status & 0xf0U;
    if (sound && (kind == 0x80 || kind == 0x90 || (kind == 0xb0 && d1 == 123))) {
        uint8_t local[3] = {status, d1, d2}; /* channel N plays FM-1 track N */
        (void)fm1_midi_post(local, bytes);
    }
    unsigned ports = out_ports & fm1_midi_output_ports();
    if (!ports) return;
    if (out_write - out_read >= OUT_QUEUE) {
        if ((status & 0xf0U) == 0x90 || status == 0xf8) return; /* drop new notes, keep note-offs */
        ++out_read; /* overflow: sacrifice the oldest entry */
    }
    unsigned i = out_write++ % OUT_QUEUE;
    out_queue[i].m[0] = status; out_queue[i].m[1] = d1; out_queue[i].m[2] = d2;
    out_queue[i].bytes = (uint8_t)bytes; out_queue[i].ports = (uint8_t)ports;
}
static void output_drain(void)
{
    unsigned ready = fm1_midi_ready_ports();
    for (unsigned work = 0; work < 64 && out_read != out_write; ++work) {
        unsigned i = out_read % OUT_QUEUE;
        for (unsigned p = 0; p < 3; ++p) {
            unsigned bit = 1U << p;
            if (!(out_queue[i].ports & bit)) continue;
            if (!(ready & bit)) { out_queue[i].ports &= (uint8_t)~bit; continue; }
            int r = fm1_midi_send_port(p, out_queue[i].m, out_queue[i].bytes);
            if (r == -2) return; /* port busy: retry this entry next time */
            out_queue[i].ports &= (uint8_t)~bit;
        }
        ++out_read;
    }
}
/* ---- Shared transport for all tracks ------------------------------------ */
static unsigned transport_running(void) { return tracks[0].running; }
static unsigned transport_external(void) { return tracks[0].external; }
static void all_start(uint32_t now, unsigned automatic)
{
    for (unsigned t = 0; t < TRACKS; ++t) {
        tracks[t].clock_out = (uint8_t)(t == 0 && clock_out_setting);
        sa_start(&tracks[t], now, automatic);
    }
}
static void all_stop(void) { for (unsigned t = 0; t < TRACKS; ++t) sa_stop(&tracks[t]); }
static unsigned track_has_notes(const struct steparp *a) { unsigned n; (void)sa_notes(a, &n); return n != 0; }
/* Notes in for one track. With the internal clock the first note starts all
 * tracks; when no track has notes left, an automatic start stops again. */
static void note_in(unsigned t, unsigned on, unsigned note, uint32_t now)
{
    sa_note_in(&tracks[t], on, note, now);
    if (on && !transport_running() && !sa_use_external(&tracks[0])) all_start(now, 1);
    if (!on && transport_running() && tracks[0].auto_started) {
        for (unsigned i = 0; i < TRACKS; ++i) if (track_has_notes(&tracks[i])) return;
        all_stop();
    }
}
static void set_ports(unsigned ports)
{
    for (unsigned t = 0; t < TRACKS; ++t) sa_all_off(&tracks[t]);
    output_drain();
    out_ports = ports;
}

/* ---- Drawing: rendered in 16-row bands, only changed bands are sent ------- */
enum { ROWS = 16, BANDS = FM1_SCREEN_HEIGHT / ROWS };
static uint16_t band_pixels[FM1_SCREEN_WIDTH * ROWS];
static unsigned band_top;
static uint32_t band_hash[BANDS], view_hash;
static unsigned dirty;
static const uint8_t font[36][5] = {
    {0x3e, 0x51, 0x49, 0x45, 0x3e}, {0, 0x42, 0x7f, 0x40, 0},       {0x42, 0x61, 0x51, 0x49, 0x46},
    {0x21, 0x41, 0x45, 0x4b, 0x31}, {0x18, 0x14, 0x12, 0x7f, 0x10}, {0x27, 0x45, 0x45, 0x45, 0x39},
    {0x3c, 0x4a, 0x49, 0x49, 0x30}, {0x01, 0x71, 0x09, 0x05, 0x03}, {0x36, 0x49, 0x49, 0x49, 0x36},
    {0x06, 0x49, 0x49, 0x29, 0x1e}, {0x7e, 0x11, 0x11, 0x11, 0x7e}, {0x7f, 0x49, 0x49, 0x49, 0x36},
    {0x3e, 0x41, 0x41, 0x41, 0x22}, {0x7f, 0x41, 0x41, 0x22, 0x1c}, {0x7f, 0x49, 0x49, 0x49, 0x41},
    {0x7f, 0x09, 0x09, 0x09, 0x01}, {0x3e, 0x41, 0x49, 0x49, 0x7a}, {0x7f, 0x08, 0x08, 0x08, 0x7f},
    {0, 0x41, 0x7f, 0x41, 0},       {0x20, 0x40, 0x41, 0x3f, 0x01}, {0x7f, 0x08, 0x14, 0x22, 0x41},
    {0x7f, 0x40, 0x40, 0x40, 0x40}, {0x7f, 0x02, 0x0c, 0x02, 0x7f}, {0x7f, 0x04, 0x08, 0x10, 0x7f},
    {0x3e, 0x41, 0x41, 0x41, 0x3e}, {0x7f, 0x09, 0x09, 0x09, 0x06}, {0x3e, 0x41, 0x51, 0x21, 0x5e},
    {0x7f, 0x09, 0x19, 0x29, 0x46}, {0x46, 0x49, 0x49, 0x49, 0x31}, {0x01, 0x01, 0x7f, 0x01, 0x01},
    {0x3f, 0x40, 0x40, 0x40, 0x3f}, {0x1f, 0x20, 0x40, 0x20, 0x1f}, {0x3f, 0x40, 0x38, 0x40, 0x3f},
    {0x63, 0x14, 0x08, 0x14, 0x63}, {0x07, 0x08, 0x70, 0x08, 0x07}, {0x61, 0x51, 0x49, 0x45, 0x43}};
static void glyph(char c, uint8_t out[5])
{
    memset(out, 0, 5);
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    if (c >= '0' && c <= '9') memcpy(out, font[c - '0'], 5);
    else if (c >= 'A' && c <= 'Z') memcpy(out, font[10 + c - 'A'], 5);
    else if (c == '-' || c == '+') { memset(out, 8, 5); if (c == '+') out[2] = 0x3e; }
    else if (c == '/') { out[0] = 0x60; out[1] = 0x18; out[2] = 0x06; out[3] = 1; }
    else if (c == '#') { out[0] = out[4] = 0x14; out[1] = out[3] = 0x7f; out[2] = 0x14; }
    else if (c == '%') { out[0] = 0x63; out[1] = 0x13; out[2] = 8; out[3] = 0x64; out[4] = 0x63; }
    else if (c == '>') { out[0] = 0x41; out[1] = 0x22; out[2] = 0x14; out[3] = 8; }
    else if (c == ':') { out[1] = 0x36; out[2] = 0x36; }
    else if (c == '.') { out[1] = 0x60; out[2] = 0x60; }
}
static void fill(unsigned x, unsigned y, unsigned w, unsigned h, uint16_t color)
{
    if (x >= FM1_SCREEN_WIDTH || y >= band_top + ROWS || y + h <= band_top) return;
    if (w > FM1_SCREEN_WIDTH - x) w = FM1_SCREEN_WIDTH - x;
    unsigned first = y < band_top ? band_top : y, end = y + h < band_top + ROWS ? y + h : band_top + ROWS;
    for (unsigned row = first; row < end; ++row) {
        uint16_t *p = &band_pixels[(row - band_top) * FM1_SCREEN_WIDTH + x];
        for (unsigned i = 0; i < w; ++i) p[i] = color;
    }
}
static void text(unsigned x, unsigned y, const char *s, unsigned scale, uint16_t color)
{
    unsigned h = 7U * scale;
    if (!s || y >= band_top + ROWS || y + h <= band_top) return;
    for (; *s && x + 6U * scale <= FM1_SCREEN_WIDTH; ++s, x += 6U * scale) {
        uint8_t shape[5];
        glyph(*s, shape);
        for (unsigned col = 0; col < 5; ++col)
            for (unsigned row = 0; row < 7; ++row)
                if (shape[col] & (1U << row)) fill(x + col * scale, y + row * scale, scale, scale, color);
    }
}
static unsigned text_width(const char *s, unsigned scale) { return (unsigned)strlen(s) * 6U * scale; }
static void decimal(char *out, int value)
{
    char tmp[12]; unsigned n = value < 0 ? (unsigned)-value : (unsigned)value, len = 0;
    do { tmp[len++] = (char)('0' + n % 10); n /= 10; } while (n);
    unsigned o = 0;
    if (value < 0) out[o++] = '-';
    while (len) out[o++] = tmp[--len];
    out[o] = 0;
}
static void lane_value(unsigned l, int v, char *out)
{
    switch (l) {
    case SA_ON: strcpy(out, v ? "ON" : "OFF"); break;
    case SA_GATE: case SA_CHANCE: decimal(out, v); strcat(out, "%"); break;
    case SA_TRANS: case SA_OCT: if (v > 0) { out[0] = '+'; decimal(out + 1, v); } else decimal(out, v); break;
    case SA_RATCH: out[0] = 'X'; decimal(out + 1, v); break;
    default: decimal(out, v); break;
    }
}
static const char *ports_name(unsigned p)
{
    static const char *const names[8] = {"NONE", "DIN", "USB", "D+U", "BLE", "D+B", "U+B", "ALL"};
    return names[p & 7U];
}
static void note_name(unsigned note, char *out)
{
    static const char names[] = "C C#D D#E F F#G G#A A#B ";
    unsigned pitch = note % 12, n = 0;
    out[n++] = names[pitch * 2];
    if (names[pitch * 2 + 1] == '#') out[n++] = '#';
    decimal(out + n, (int)(note / 12) - 2); /* Ableton: 60 = C3 */
}
static void knob(unsigned col, const char *label, const char *value, uint16_t color)
{
    unsigned x = 6 + 59 * col;
    fill(x, 195, 54, 2, color);
    text(x, 200, label, 1, TEXT);
    text(x, 212, value, strlen(value) <= 4 ? 2 : 1, color);
}
static void footer(void)
{
    char v[4][12];
    switch (page) {
    case PAGE_STEPS:
        strcpy(v[0], lane_short[lane]); decimal(v[1], (int)cursor + 1);
        lane_value(lane, arp.lane[lane][cursor], v[2]); decimal(v[3], arp.length);
        knob(0, "LANE", v[0], lane_color[lane]); knob(1, "STEP", v[1], ACCENT);
        knob(2, "VALUE", v[2], lane_color[lane]); knob(3, "LENGTH", v[3], AMBER);
        break;
    case PAGE_ARP:
        decimal(v[2], arp.range);
        decimal(v[3], arp.swing); strcat(v[3], "%");
        knob(0, "RATE", rate_names[arp.rate], lane_color[1]); knob(1, "DIRECTN", dir_names[arp.dir], lane_color[2]);
        knob(2, "OCTAVES", v[2], lane_color[4]); knob(3, "SWING", v[3], AMBER);
        break;
    case PAGE_CLOCK:
        decimal(v[0], arp.bpm);
        knob(0, "BPM", v[0], ACCENT); knob(1, "SOURCE", clock_names[arp.clock_source], lane_color[2]);
        knob(2, "CLK OUT", clock_out_setting ? "ON" : "OFF", lane_color[4]); knob(3, "LATCH", arp.latch ? "ON" : "OFF", AMBER);
        break;
    case PAGE_KEYS:
        note_name((unsigned)key_low, v[0]); decimal(v[1], key_low);
        note_name((unsigned)(key_low + KEY_COUNT - 1), v[2]);
        knob(0, "LOW KEY", v[0], ACCENT); knob(1, "NOTE NR", v[1], lane_color[2]);
        knob(2, "HIGH KEY", v[2], DIM); knob(3, "KEYS", step_keys ? "STEP" : "NOTE", AMBER);
        break;
    case PAGE_CC:
        decimal(v[0], arp.cc_number);
        lane_value(SA_CC, arp.lane[SA_CC][cursor], v[2]);
        knob(0, "CC NUM", v[0], lane_color[SA_CC]); knob(1, "SEND", arp.cc_enabled ? "ON" : "OFF", ACCENT);
        knob(2, "VALUE", v[2], lane_color[SA_CC]); knob(3, "", "", BACK);
        break;
    default:
        decimal(v[0], arp.out_channel + 1);
        knob(0, "OUT CH", v[0], ACCENT); knob(1, "MUTE", arp.muted ? "ON" : "OFF", lane_color[2]);
        knob(2, "PORTS", ports_name(out_ports), lane_color[4]); knob(3, "SOUND", sound ? "ON" : "OFF", AMBER);
        break;
    }
}
static unsigned shown_lane(void) { return page == PAGE_CC ? (unsigned)SA_CC : lane; }
static void grid(void)
{
    unsigned shown = shown_lane();
    int lo = sa_lane_min[shown], hi = sa_lane_max[shown];
    unsigned bipolar = lo < 0, top = 46, height = 120, mid = top + height / 2;
    for (unsigned s = 0; s < SA_STEPS; ++s) {
        unsigned x = 8 + s * 14;
        if (s >= arp.length) { fill(x + 4, mid - 2, 4, 4, FAINT); continue; }
        int v = arp.lane[shown][s];
        unsigned enabled = arp.lane[SA_ON][s] != 0;
        uint16_t color = (shown == SA_ON || shown == SA_CC || enabled) ? lane_color[shown] : DIM;
        fill(x, top, 12, height, PANEL);
        if (bipolar) {
            int span = hi; /* symmetric lanes */
            unsigned h = (unsigned)((v < 0 ? -v : v) * (int)(height / 2) / span);
            fill(x, mid, 12, 1, DIM);
            if (v > 0) fill(x, mid - h, 12, h, color);
            else if (v < 0) fill(x, mid + 1, 12, h, color);
        } else {
            unsigned h = (unsigned)((v - lo) * (int)height / (hi - lo));
            if (shown != SA_ON && h < 2) h = 2;
            if (h) fill(x, top + height - h, 12, h, color);
        }
        if (arp.running && s == arp.play_step) fill(x, 40, 12, 4, GREEN);
        if (s == cursor) fill(x, 169, 12, 3, AMBER);
    }
}
static void render_band(void)
{
    char line[40], tmp[12];
    for (unsigned i = 0; i < FM1_SCREEN_WIDTH * ROWS; ++i) band_pixels[i] = BACK;
    /* Header */
    text(6, 4, "STEP ARP", 2, ACCENT);
    decimal(tmp, (int)sa_tempo(&arp));
    unsigned w = text_width(tmp, 2);
    text(234 - w - 24, 4, tmp, 2, TEXT);
    text(234 - 18, 11, arp.external ? "EXT" : "BPM", 1, arp.external ? GREEN : DIM);
    /* Track strip: selected track highlighted, muted tracks dim, a green
     * dot when a track has notes to play. */
    for (unsigned t = 0; t < TRACKS; ++t) {
        unsigned x = 6 + t * 12;
        char name[2] = {(char)('1' + t), 0};
        uint16_t bg = t == cur ? ACCENT : PANEL;
        fill(x, 24, 10, 11, bg);
        text(x + 2, 26, name, 1, t == cur ? BACK : (tracks[t].muted ? DIM : TEXT));
        if (track_has_notes(&tracks[t]) && !tracks[t].muted) fill(x + 3, 36, 4, 2, GREEN);
    }
    text(106, 26, page_names[page] + 4, 1, TEXT);
    text(154, 26, arp.muted ? "MUTE" : arp.running ? "PLAY" : "STOP", 1, arp.muted ? AMBER : arp.running ? GREEN : DIM);
    text(184, 26, arp.latch ? "L" : "", 1, AMBER);
    text(196, 26, step_keys ? "K:STP" : "K:NTE", 1, step_keys ? AMBER : DIM);
    grid();
    /* Info line: current lane/step and the notes being arpeggiated. */
    unsigned shown = shown_lane();
    strcpy(line, lane_long[shown]); strcat(line, " ");
    lane_value(shown, arp.lane[shown][cursor], tmp); strcat(line, tmp);
    text(6, 178, line, 1, lane_color[shown]);
    unsigned n; const uint8_t *notes = sa_notes(&arp, &n);
    line[0] = 0;
    for (unsigned i = 0; i < n && i < 3; ++i) { note_name(notes[i], tmp); strcat(line, tmp); strcat(line, " "); }
    if (n > 3) strcat(line, "+");
    if (!n) strcpy(line, "PLAY KEYS");
    text(234 - text_width(line, 1), 178, line, 1, n ? TEXT : DIM);
    footer();
    if (notice) text(6, 230, notice, 1, AMBER);
}
static uint32_t hash(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    while (n--) h = (h ^ *b++) * 16777619U;
    return h;
}
static void screen_update(uint32_t now)
{
    if (notice && (int32_t)(now - notice_until) >= 0) notice = NULL;
    /* Everything shown on screen, so a change marks the screen dirty. */
    struct { unsigned page, lane, cursor, step_keys, sound, ports, tempo, play, notes_n, cur, strip; int key_low;
             uint8_t notes[SA_HELD]; const char *notice; uint8_t settings[14]; int16_t lanes[SA_LANES][SA_STEPS]; } v;
    memset(&v, 0, sizeof v);
    v.cur = cur; v.strip = clock_out_setting << 16;
    for (unsigned t = 0; t < TRACKS; ++t) v.strip |= (tracks[t].muted | (track_has_notes(&tracks[t]) << 1)) << (2 * t);
    v.key_low = key_low; v.page = page; v.lane = lane; v.cursor = cursor; v.step_keys = step_keys; v.sound = sound;
    v.ports = out_ports; v.tempo = sa_tempo(&arp) | (arp.external << 16);
    v.play = arp.running | (arp.running ? (unsigned)arp.play_step << 1 : 0);
    unsigned n; const uint8_t *notes = sa_notes(&arp, &n);
    v.notes_n = n; memcpy(v.notes, notes, n); v.notice = notice;
    uint8_t s[14] = {arp.length, arp.rate, arp.dir, arp.range, arp.swing, arp.latch, arp.out_channel,
                     arp.in_channel, arp.clock_source, arp.clock_out, (uint8_t)arp.bpm, (uint8_t)(arp.bpm >> 8),
                     arp.cc_number, arp.cc_enabled};
    memcpy(v.settings, s, sizeof s); memcpy(v.lanes, arp.lane, sizeof v.lanes);
    uint32_t h = hash(2166136261U, &v, sizeof v);
    if (h != view_hash) { view_hash = h; dirty = (1U << BANDS) - 1U; }
    /* At most one band per call keeps the arp timing tight. */
    if (!dirty || fm1_screen_pending()) return;
    unsigned band = (unsigned)__builtin_ctz(dirty);
    dirty &= ~(1U << band);
    band_top = band * ROWS;
    render_band();
    uint32_t bh = hash(2166136261U, band_pixels, sizeof band_pixels);
    if (bh == band_hash[band]) return;
    if (fm1_screen_submit(0, band_top, FM1_SCREEN_WIDTH, ROWS, band_pixels, FM1_SCREEN_WIDTH * ROWS) == 0)
        band_hash[band] = bh;
    else dirty |= 1U << band; /* busy or error: try again */
}

/* ---- LEDs ------------------------------------------------------------- */
static void leds(uint32_t now)
{
    uint32_t bits = 0;
    if (step_keys) {
        for (unsigned i = 0; i < 16 && i < arp.length; ++i)
            if (arp.lane[SA_ON][i]) bits |= 1U << white_keys[i];
        if (arp.running && arp.play_step < 16) bits ^= 1U << white_keys[arp.play_step];
        if ((now / 200U) & 1U) bits ^= 1U << white_keys[cursor];
    } else {
        unsigned n; const uint8_t *notes = sa_notes(&arp, &n);
        for (unsigned key = 0; key < 27; ++key) {
            int note = key_low + (int)key;
            for (unsigned i = 0; i < n; ++i) if (notes[i] == note) bits |= 1U << key;
        }
    }
    uint32_t changed = bits ^ led_cache;
    for (unsigned key = 0; key < 27; ++key)
        if (changed & (1U << key)) fm1_led_set(key + 14, (bits >> key) & 1U);
    led_cache = bits;
    bits = (arp.running << PLAY) | (arp.latch << ARP) | (step_keys << SEQ) | ((page == PAGE_STEPS) << HOME)
         | ((page == PAGE_ARP) << EDIT) | ((page == PAGE_CLOCK) << GLO) | ((page == PAGE_MIDI) << SCL) | ((page == PAGE_CC) << LFO)
         | ((page == PAGE_KEYS) << ENV)
         | ((!step_keys && key_low < KEY_LOW_DEFAULT) << OCT_DOWN) | ((!step_keys && key_low > KEY_LOW_DEFAULT) << OCT_UP);
    changed = bits ^ button_led_cache;
    for (unsigned b = 0; b < 14; ++b)
        if (changed & (1U << b)) fm1_led_set(b, (bits >> b) & 1U);
    button_led_cache = bits;
}

/* ---- Controls ------------------------------------------------------------ */
static int bump(int value, int delta, int step, int lo, int hi)
{
    int magnitude = delta < 0 ? -delta : delta;
    int accel = magnitude >= 3 ? 4 : magnitude == 2 ? 2 : 1;
    return sa_clamp(value + delta * step * accel, lo, hi);
}
static void say(const char *message, uint32_t now) { notice = message; notice_until = now + 1500U; }
static unsigned next_ports(unsigned current, int delta)
{
    unsigned available = fm1_midi_output_ports(), p = current;
    for (unsigned tries = 0; tries < 8; ++tries) {
        p = (p + (delta > 0 ? 1U : 7U)) & 7U;
        if (p && (p & available) == p) return p;
    }
    return current;
}
static void edit_value(const int16_t *k, uint32_t now)
{
    switch (page) {
    case PAGE_STEPS:
        if (k[0]) lane = (unsigned)sa_clamp((int)lane + k[0], 0, SA_LANES - 1);
        if (k[1]) cursor = (unsigned)sa_clamp((int)cursor + k[1], 0, SA_STEPS - 1);
        if (k[2]) {
            int16_t *v = &arp.lane[lane][cursor];
            *v = (int16_t)(lane == SA_ON ? (k[2] > 0) : bump(*v, k[2], sa_lane_inc[lane], sa_lane_min[lane], sa_lane_max[lane]));
        }
        if (k[3]) arp.length = (uint8_t)sa_clamp(arp.length + k[3], 1, SA_STEPS);
        break;
    case PAGE_ARP:
        if (k[0]) arp.rate = (uint8_t)sa_clamp(arp.rate + k[0], 0, SA_RATES - 1);
        if (k[1]) arp.dir = (uint8_t)sa_clamp(arp.dir + k[1], 0, SA_DIRS - 1);
        if (k[2]) arp.range = (uint8_t)sa_clamp(arp.range + k[2], 1, 4);
        if (k[3]) arp.swing = (uint8_t)sa_clamp(arp.swing + k[3], 50, 75);
        break;
    case PAGE_CLOCK:
        if (k[0]) { /* tempo and clock source are shared by all tracks */
            uint16_t bpm = (uint16_t)bump(arp.bpm, k[0], 1, 30, 300);
            for (unsigned t = 0; t < TRACKS; ++t) tracks[t].bpm = bpm;
            if (transport_external()) say("EXTERNAL CLOCK - SET TEMPO IN DAW", now);
        }
        if (k[1]) {
            uint8_t source = (uint8_t)sa_clamp(arp.clock_source + k[1], 0, 2);
            for (unsigned t = 0; t < TRACKS; ++t) tracks[t].clock_source = source;
        }
        if (k[2]) {
            if (transport_running() && tracks[0].clock_out && k[2] < 0) sa_out(&tracks[0], 0xfc, 0, 0, 1);
            clock_out_setting = k[2] > 0;
            tracks[0].clock_out = (uint8_t)clock_out_setting;
        }
        if (k[3]) sa_set_latch(&arp, k[3] > 0);
        break;
    case PAGE_KEYS:
        /* K1 moves in semitones, K2 in octaves. */
        if (k[0] || k[1]) key_low = sa_clamp(key_low + k[0] + 12 * k[1], 0, 127 - (KEY_COUNT - 1));
        if (k[3]) step_keys = k[3] > 0;
        break;
    case PAGE_CC:
        if (k[0]) arp.cc_number = (uint8_t)bump(arp.cc_number, k[0], 1, 0, 127);
        if (k[1]) { arp.cc_enabled = k[1] > 0; arp.cc_last = 0xff; }
        if (k[2]) arp.lane[SA_CC][cursor] = (int16_t)bump(arp.lane[SA_CC][cursor], k[2], 1, 0, 127);
        break;
    default:
        if (k[0]) { sa_all_off(&arp); arp.out_channel = (uint8_t)sa_clamp(arp.out_channel + k[0], 0, 15); }
        if (k[1]) sa_set_mute(&arp, k[1] > 0);
        if (k[2]) set_ports(next_ports(out_ports, k[2]));
        if (k[3]) { for (unsigned t = 0; t < TRACKS; ++t) sa_all_off(&tracks[t]); sound = k[3] > 0; }
        break;
    }
}
static void apply_controls(const struct fm1_controls *c, uint32_t now)
{
    uint32_t pressed = c->buttons & ~previous_buttons;
    uint32_t down = c->keys & ~previous_keys, up = previous_keys & ~c->keys;
    previous_buttons = c->buttons; previous_keys = c->keys;

    if (pressed & BUTTON(PLAY)) {
        if (transport_external()) say("EXTERNAL CLOCK - START FROM DAW", now);
        else if (transport_running()) all_stop();
        else all_start(now, 0);
    }
    if (pressed & BUTTON(ARP)) { sa_set_latch(&arp, !arp.latch); say(arp.latch ? "LATCH ON" : "LATCH OFF", now); }
    if (pressed & BUTTON(SEQ)) { step_keys = !step_keys; say(step_keys ? "KEYS: STEPS 1-16" : "KEYS: PLAY NOTES", now); }
    if (pressed & BUTTON(HOME)) page = PAGE_STEPS;
    if (pressed & BUTTON(EDIT)) page = PAGE_ARP;
    if (pressed & BUTTON(GLO)) page = PAGE_CLOCK;
    if (pressed & BUTTON(SCL)) page = PAGE_MIDI;
    if (pressed & BUTTON(LFO)) { page = PAGE_CC; lane = SA_CC; }
    if (pressed & BUTTON(ENV)) page = PAGE_KEYS;
    if (pressed & BUTTON(REC)) { sa_lane_randomize(&arp, lane); page = PAGE_STEPS; say("LANE RANDOMIZED", now); }
    if (pressed & BUTTON(FX)) { sa_lane_reset(&arp, lane); page = PAGE_STEPS; say("LANE RESET", now); }
    if (pressed & BUTTON(SAVE)) { sa_set_mute(&arp, !arp.muted); say(arp.muted ? "TRACK MUTED" : "TRACK UNMUTED", now); }
    int oct = (int)((pressed >> OCT_UP) & 1U) - (int)((pressed >> OCT_DOWN) & 1U);
    if (oct) {
        if (step_keys) { lane = (unsigned)sa_clamp((int)lane + oct, 0, SA_LANES - 1); page = PAGE_STEPS; }
        else key_low = sa_clamp(key_low + 12 * oct, 0, 127 - (KEY_COUNT - 1));
    }

    /* Keys. Releases always use the note that was pressed. */
    for (unsigned key = 0; key < 27; ++key) {
        uint32_t bit = 1U << key;
        if ((up & bit) && key_note[key] != 0xff) { note_in(key_track[key], 0, key_note[key], now); key_note[key] = 0xff; }
        if (!(down & bit)) continue;
        if (step_keys) {
            for (unsigned i = 0; i < 16; ++i) if (white_keys[i] == key) {
                cursor = i;
                arp.lane[SA_ON][i] = !arp.lane[SA_ON][i];
                if (i >= arp.length) arp.length = (uint8_t)(i + 1);
            }
        } else {
            int note = sa_clamp(key_low + (int)key, 0, 127);
            key_note[key] = (uint8_t)note;
            key_track[key] = (uint8_t)cur;
            note_in(cur, 1, (unsigned)note, now);
        }
    }

    /* Encoders: [0] = SELECT (track), [1] = ALGORITHM (page), [2..5] = K1..K4, [6] = PRESETS (step). */
    const int16_t *e = c->encoders;
    if (e[1]) page = (unsigned)sa_clamp((int)page + e[1], 0, PAGES - 1);
    if (e[0]) cur = (unsigned)sa_clamp((int)cur + e[0], 0, TRACKS - 1);
    if (e[6]) cursor = (unsigned)sa_clamp((int)cursor + e[6], 0, SA_STEPS - 1);
    edit_value(e + 2, now);
}

/* The firmware checks require the full BLE MIDI host API to stay linked
 * (the original panel used it for pairing). STEP ARP keeps these references
 * so the linker does not drop them; they are never called from here. */
static void *volatile ble_keep[] = {
    (void *)fm1_ble_scan, (void *)fm1_ble_connect, (void *)fm1_ble_disconnect,
    (void *)fm1_ble_forget_bonds, (void *)fm1_ble_get_device, (void *)fm1_ble_get_status,
    (void *)fm1_ble_set_role, (void *)fm1_bluetooth_configure, (void *)fm1_bluetooth_get_status};
static void *volatile ble_sink;

/* ---- Entry points called by the FM1 runtime ----------------------------- */
void groove_screen_init(void)
{
    ble_sink = ble_keep[(fm1_millis() & 0x7fffffffU) % (sizeof ble_keep / sizeof ble_keep[0])];
    for (unsigned t = 0; t < TRACKS; ++t) {
        sa_init(&tracks[t]);
        tracks[t].out_channel = (uint8_t)t; /* track N sends on MIDI channel N */
        tracks[t].rng ^= (fm1_millis() + t * 7919U) * 2654435761U;
    }
    cur = 0; clock_out_setting = 0;
    page = PAGE_STEPS; lane = SA_VEL; cursor = 0; step_keys = 0; sound = 0; key_low = KEY_LOW_DEFAULT;
    unsigned available = fm1_midi_output_ports();
    out_ports = (available & (1U << FM1_MIDI_USB)) ? (1U << FM1_MIDI_USB) : available;
    memset(key_note, 0xff, sizeof key_note);
    previous_buttons = previous_keys = 0;
    led_cache = button_led_cache = 0;
    notice = "HOLD KEYS TO ARPEGGIATE"; notice_until = fm1_millis() + 4000U;
    fm1_controls_init();
    for (unsigned key = 0; key < 41; ++key) fm1_led_set(key, 0);
    fm1_screen_init();
    fm1_screen_fill(0, 0, FM1_SCREEN_WIDTH, FM1_SCREEN_HEIGHT, BACK);
    /* The panel was just cleared, so every band starts as known-black. */
    for (unsigned i = 0; i < FM1_SCREEN_WIDTH * ROWS; ++i) band_pixels[i] = BACK;
    for (unsigned b = 0; b < BANDS; ++b) band_hash[b] = hash(2166136261U, band_pixels, sizeof band_pixels);
    view_hash = 0; dirty = (1U << BANDS) - 1U;
}
void groove_screen_control(void)
{
    struct fm1_controls controls;
    fm1_controls_read(&controls);
    uint32_t now = fm1_millis();
    (void)groove_master_update(controls.knob); /* MASTER still sets the FM-1's own volume */
    input_drain(now);
    apply_controls(&controls, now);
    for (unsigned t = 0; t < TRACKS; ++t) sa_poll(&tracks[t], now);
    output_drain();
    leds(now);
    screen_update(now);
    /* Timing work again after drawing, so a band render never delays a step much. */
    now = fm1_millis();
    for (unsigned t = 0; t < TRACKS; ++t) sa_poll(&tracks[t], now);
    output_drain();
}
/* Start/stop from the workbench (MIDI Machine Control). */
void groove_screen_mmc(unsigned command)
{
    uint32_t now = fm1_millis();
    if ((command == 1 || command == 9) && transport_running() && !transport_external()) all_stop();
    else if ((command == 2 || command == 3 || command == 6) && !transport_running() && !transport_external()) all_start(now, 0);
}
void groove_screen_tap(uint32_t now) { (void)now; }

#ifdef FM1_HOST_TEST
/* The browser simulator expects these; STEP ARP has no web editor yet. */
void groove_screen_snapshot(uint8_t state[8]) { memset(state, 0, 8); }
int groove_screen_open(unsigned target) { (void)target; return -1; }
int groove_screen_preset(unsigned slot) { (void)slot; return -1; }
unsigned groove_screen_preset_position(void) { return 0; }
const char *groove_screen_web_knobs(void) { static const char none[4][2][16]; return &none[0][0][0]; }
unsigned groove_screen_web_first(void) { return 0; }
int groove_screen_web_step(unsigned step, unsigned toggle) { (void)step; (void)toggle; return -1; }
const void *groove_screen_web_targets(void) { return NULL; }
unsigned groove_screen_web_target_count(void) { return 0; }
unsigned groove_screen_web_context(void) { return 0; }
unsigned groove_screen_web_mask(void) { return 0; }
int groove_screen_web_adjust(unsigned context, unsigned action, unsigned index, unsigned owner, int delta)
{ (void)context; (void)action; (void)index; (void)owner; (void)delta; return -1; }
void groove_screen_web_fine(unsigned fine) { (void)fine; }
#endif
