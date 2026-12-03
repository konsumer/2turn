/* SPDX-License-Identifier: GPL-3.0-only */
/* 2 TURN: one deck for now (step 2), its track from fm1buddy (Manager > 2 TURN).
 *   PLAY    play / pause              HOME  cue: paused, sets it here; playing, back to it and paused
 *   REC     held: a hand on the record    SEQ  loop the track
 *   KNOB 1  jog (a nudge while it plays, scrubbing while it's paused or held)
 *   KNOB 2  pitch, +-8%               FX    pitch to 0 */
#include "deck.h"

#define ACCENT RGB(0, 255, 200)
#define DIM RGB(140, 140, 140)

static int32_t cue, pitch; /* pitch: 0.1% */
static volatile uint32_t render_us;

static void time_text(char *b, uint32_t frames) {
  uint32_t t = frames / (SAMPLE_RATE / 10u);
  b[0] = (char)('0' + t / 6000u % 10u);
  b[1] = (char)('0' + t / 600u % 10u);
  b[2] = ':';
  b[3] = (char)('0' + t / 100u % 6u);
  b[4] = (char)('0' + t / 10u % 10u);
  b[5] = '.';
  b[6] = (char)('0' + t % 10u);
  b[7] = 0;
}

static void row(int y, const char *what, int32_t v, const char *unit) {
  char b[12];
  rect(0, y, SCREEN_W, 16, BLACK);
  text(4, y, what, DIM, FONT_SMALL);
  format_int(b, v);
  text(text(110, y, b, WHITE, FONT_SMALL) + 8, y, unit, DIM, FONT_SMALL);
}

static void draw(void) {
  static uint32_t ms, slow, shown = 0xFFFFFFFFu;
  deck_t *k = &deck[0];
  char b[12];
  uint32_t sig = k->serial | (k->frames ? 1u << 16 : 0u) | (uint32_t)stream_on() << 17;
  if (sig != shown) {
    shown = sig;
    rect(0, 40, SCREEN_W, 200, BLACK);
    text(4, 44, k->frames ? k->name : stream_on() ? "PICK A TRACK ON FM1BUDDY"
                                                  : "NO FM1BUDDY",
         k->frames ? WHITE : DIM, FONT_SMALL);
    slow = 0;
  }
  if (!k->frames || millis() - ms < 60u) {
    return;
  }
  ms = millis();
  time_text(b, (uint32_t)k->at);
  rect(0, 70, SCREEN_W, 32, BLACK);
  text(4, 70, b, k->playing ? ACCENT : WHITE, FONT_BIG);
  {
    uint32_t w = (uint32_t)k->at / (k->frames / 232u + 1u);
    rect(4, 110, 232, 8, RGB(40, 40, 40));
    rect(4, 110, (int)(w > 232u ? 232u : w), 8, ACCENT);
    w = deck_filled(0) * 232u / 128u; /* what's here, ahead */
    rect(4, 122, 232, 3, RGB(40, 40, 40));
    rect(4, 122, (int)(w > 232u ? 232u : w), 3, RGB(255, 160, 0));
  }
  if (millis() - slow > 500u) {
    slow = millis();
    time_text(b, k->frames);
    rect(140, 70, 100, 32, BLACK);
    text(160, 80, b, DIM, FONT_SMALL);
    row(134, "pitch", pitch, "x 0.1%");
    row(152, "loop", k->loop, "");
    row(176, "dry", (int32_t)k->dry, "");
    row(194, "skipped", (int32_t)deck_bad, "bytes");
    row(212, "audio", (int32_t)render_us, "us of 5800");
  }
}

void setup(void) {
  clear(BLACK);
  text(4, 4, "2 TURN", WHITE, FONT_BIG);
}

void loop(void) {
  deck_t *k = &deck[0];
  int32_t e;
  static uint16_t serial;
  deck_poll();
  if (serial != k->serial) {
    serial = k->serial;
    cue = 0;
    render_us = 0;
  }
  if (button_pressed(BTN_PLAY) && k->frames) {
    if (!k->playing && k->at >= (int32_t)k->frames - 1) {
      k->jump = 0;
    }
    k->playing = !k->playing;
  }
  if (button_pressed(BTN_HOME) && k->frames) {
    if (k->playing) {
      k->playing = 0;
      k->jump = cue;
    } else {
      cue = k->at;
    }
  }
  if (button_pressed(BTN_SEQ)) {
    k->loop = !k->loop;
    led_button(BTN_SEQ, k->loop);
  }
  k->held = (uint8_t)button_held(BTN_REC);
  led_button(BTN_REC, k->held);
  led_button(BTN_PLAY, k->playing);
  if ((e = encoder(ENC_KNOB1)) != 0) {
    if (k->playing && !k->held) {
      int32_t to = k->bend + e * 1300; /* 2% a detent, for a moment */
      k->bend = to > 13000 ? 13000 : to < -13000 ? -13000
                                                 : to;
    } else {
      k->push += e * 1100; /* 25 ms a detent */
    }
  }
  if ((e = encoder(ENC_KNOB2)) != 0 || button_pressed(BTN_FX)) {
    pitch = button_held(BTN_FX) ? 0 : pitch + e;
    pitch = pitch > 80 ? 80 : pitch < -80 ? -80
                                          : pitch;
    k->rate = 65536 + pitch * 65536 / 1000;
  }
  draw();
}

void audio(int32_t *out, uint32_t frames) {
  uint32_t t = micros();
  deck_render(out, frames);
  t = micros() - t;
  if (t > render_us) {
    render_us = t;
  }
}
