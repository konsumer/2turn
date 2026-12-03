/* SPDX-License-Identifier: GPL-3.0-only */
/* 2 TURN, spike 1: how fast can fm1buddy stream to the FM-1, with the sound running?
 *   PLAY  the counts start again
 *   REC   a quiet tone on / off (to hear drop-outs)
 *   SEQ   the work of two stereo ADPCM decks on / off (4 decoders, at any speed), not heard */
#include "fm1.h"

static volatile uint8_t tone_on, work_on;
static volatile uint32_t render_us; /* the longest audio() */
static uint32_t phase, buf[256];
static uint32_t seq, bad, total, since, at_second, best_low = 0xFFFFFFFFu, secs, idle;

static void row(int y, const char *what, int32_t v, const char *unit) {
  char b[12];
  rect(0, y, SCREEN_W, 16, BLACK);
  text(4, y, what, RGB(140, 140, 140), FONT_SMALL);
  format_int(b, v);
  text(text(110, y, b, WHITE, FONT_SMALL) + 8, y, unit, RGB(140, 140, 140), FONT_SMALL);
}

static void again(void) {
  bad = total = secs = idle = 0;
  render_us = 0;
  best_low = 0xFFFFFFFFu;
  since = millis();
  at_second = 0;
}

void setup(void) {
  clear(BLACK);
  text(4, 4, "2 TURN", WHITE, FONT_BIG);
  text(4, 40, "STREAM TEST", RGB(0, 255, 200), FONT_SMALL);
}

void loop(void) {
  uint32_t n;
  if (button_pressed(BTN_PLAY)) {
    again();
  }
  if (button_pressed(BTN_REC)) {
    tone_on = !tone_on;
    led_button(BTN_REC, tone_on);
  }
  if (button_pressed(BTN_SEQ)) {
    work_on = !work_on;
    led_button(BTN_SEQ, work_on);
  }
  /* each 64 bytes: a count from 0, then words made of it. Never more than 16 KiB a pass (loop() stays short) */
  for (int k = 0; k < 16 && stream_ready() >= sizeof buf && (n = stream_read(buf, sizeof buf)) != 0; k++) {
    for (uint32_t p = 0; p < n / 64u; p++) {
      uint32_t *w = buf + p * 16u, ok = 1;
      if (w[0] == 0 && w[1] == 0xFFFFFFFFu) {
        again(); /* a new test */
        seq = 0;
      }
      for (uint32_t i = 1; i < 16u; i++) {
        ok &= w[i] == (i == 1 ? ~w[0] : w[0] * 2654435761u + i);
      }
      if (!ok || w[0] != seq) {
        bad++;
      }
      seq = w[0] + 1u;
    }
    total += n;
  }
  if (millis() - since >= 1000u) {
    uint32_t ms = millis() - since, kib = (total - at_second) / ms * 1000u / 1024u;
    since += ms;
    at_second = total;
    if (kib) {
      if (secs++ > 1u && kib < best_low) { /* (not the first, part of a second) */
        best_low = kib;
      }
    } else if (secs) {
      idle++;
    }
    row(68, "speed", (int32_t)kib, "KiB/s");
    row(86, "slowest", best_low == 0xFFFFFFFFu ? 0 : (int32_t)best_low, "KiB/s");
    row(104, "needed", 86, "KiB/s");
    row(128, "seconds", (int32_t)secs, "");
    row(146, "MiB", (int32_t)(total >> 20), "");
    row(164, "bad", (int32_t)bad, "packets");
    row(182, "silent", (int32_t)idle, "s");
    row(206, "audio", (int32_t)render_us, "us of 5800");
  }
}

/* ---- the work: IMA ADPCM, as two decks would decode it (made-up data) */
static const int16_t STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int8_t MOVE[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
static uint8_t data[16384] POOL;
static struct {
  uint32_t at, frac;
  int32_t pred, idx, last;
} dec[4];
static volatile int32_t sink;

static void work(uint32_t frames) {
  for (uint32_t i = 0; i < frames; i++) {
    int32_t mix = 0;
    for (uint32_t c = 0; c < 4u; c++) {
      dec[c].frac += 70779u; /* 8% fast, as a pitch fader's end */
      while (dec[c].frac >= 65536u) {
        uint32_t a = dec[c].at++, n = data[(a >> 1) % sizeof data] >> (a & 1u ? 4 : 0) & 15u;
        int32_t s = STEP[dec[c].idx], d = s >> 3;
        dec[c].frac -= 65536u;
        dec[c].last = dec[c].pred;
        d += n & 4u ? s : 0;
        d += n & 2u ? s >> 1 : 0;
        d += n & 1u ? s >> 2 : 0;
        d = dec[c].pred + (n & 8u ? -d : d);
        dec[c].pred = d > 32767 ? 32767 : d < -32768 ? -32768
                                                     : d;
        d = dec[c].idx + MOVE[n & 7u];
        dec[c].idx = d < 0 ? 0 : d > 88 ? 88
                                        : d;
      }
      mix += dec[c].last + (((dec[c].pred - dec[c].last) * (int32_t)(dec[c].frac >> 2)) >> 14);
    }
    sink = mix;
  }
}

void audio(int32_t *out, uint32_t frames) {
  static uint32_t filled;
  uint32_t inc = note_inc(57), t = micros();
  if (filled < sizeof data) { /* a little a block */
    for (uint32_t k = 0; k < 256u && filled < sizeof data; k++) {
      data[filled++] = (uint8_t)random32();
    }
  }
  for (uint32_t i = 0; i < frames && tone_on; i++) {
    int32_t s = sine(phase += inc) / 8;
    out[2 * i] += s;
    out[2 * i + 1] += s;
  }
  if (work_on) {
    work(frames);
  }
  t = micros() - t;
  if (t > render_us) {
    render_us = t;
  }
}
