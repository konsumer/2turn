/* SPDX-License-Identifier: GPL-3.0-only */
/* 2 TURN, spike 1: how fast can the FM-1 read a USB stick, with the sound running?
 *   PLAY  read 2 places in turn, as two decks would, until PLAY again
 *   REC   the quiet tone on / off (to hear drop-outs) */
#include "fm1.h"

#define BLOCKS 16u /* 8 KiB a read */
static uint32_t buf[BLOCKS * 128u] POOL;
static volatile uint8_t tone_on;
static uint32_t phase;
static uint8_t running;
static uint32_t at[2], start_ms, kib, reads, errors, worst, drawn;

static void row(int y, const char *what, int32_t v, const char *unit) {
  char b[12];
  rect(0, y, SCREEN_W, 16, BLACK);
  text(4, y, what, RGB(140, 140, 140), FONT_SMALL);
  format_int(b, v);
  text(text(120, y, b, WHITE, FONT_SMALL) + 8, y, unit, RGB(140, 140, 140), FONT_SMALL);
}

void setup(void) {
  clear(BLACK);
  text(4, 4, "2 TURN", WHITE, FONT_BIG);
}

void loop(void) {
  static const char *const ROLE[] = {"NO COMPUTER", "COMPUTER", "LOOKING FOR A STICK", "STICK"};
  static int was = -1;
  int role = usb_role();
  if (role != was) {
    was = role;
    running = 0;
    led_button(BTN_PLAY, 0);
    rect(0, 44, SCREEN_W, 36, BLACK);
    text(4, 44, ROLE[role], RGB(0, 255, 200), FONT_SMALL);
    if (role == USB_STICK) {
      text(4, 62, stick_name(), WHITE, FONT_SMALL);
      row(84, "size", (int32_t)(stick_blocks() / 2048u), "MiB");
    }
    row(204, "error", stick_error(), "");
  }
  if (button_pressed(BTN_REC)) {
    tone_on = !tone_on;
    led_button(BTN_REC, tone_on);
  }
  if (button_pressed(BTN_PLAY) && role == USB_STICK) {
    running = !running;
    led_button(BTN_PLAY, running);
    at[0] = 8192;
    at[1] = stick_blocks() / 2u;
    start_ms = millis();
    kib = reads = errors = worst = 0;
  }
  if (running) {
    uint32_t d = reads & 1u, t = millis(), ms;
    if (stick_read(at[d], BLOCKS, buf)) {
      errors++;
      running = 0;
    } else {
      kib += BLOCKS / 2u;
    }
    t = millis() - t;
    worst = t > worst ? t : worst;
    reads++;
    at[d] += BLOCKS;
    if (at[d] + BLOCKS >= stick_blocks() || at[d] >= 8192u + stick_blocks() / 2u * (d + 1u)) {
      at[d] = d ? stick_blocks() / 2u : 8192u;
    }
    ms = millis() - start_ms;
    if (millis() - drawn > 1000u && ms) {
      drawn = millis();
      row(108, "speed", (int32_t)(ms < 1000u ? 0u : kib * 100u / (ms / 10u)), "KiB/s");
      row(124, "needed", 345, "KiB/s");
      row(148, "worst read", (int32_t)worst, "ms");
      row(164, "read", (int32_t)(kib / 1024u), "MiB");
      row(180, "errors", (int32_t)errors, "");
      row(204, "error", stick_error(), "");
    }
  }
}

void audio(int32_t *out, uint32_t frames) {
  uint32_t inc = note_inc(57);
  for (uint32_t i = 0; i < frames && tone_on; i++) {
    int32_t s = sine(phase += inc) / 8;
    out[2 * i] += s;
    out[2 * i + 1] += s;
  }
}
