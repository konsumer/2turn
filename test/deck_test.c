/* SPDX-License-Identifier: GPL-3.0-only */
/* src/deck.c on the computer: cc -I platform -o /tmp/t test/deck_test.c src/deck.c && /tmp/t TRACK.2t (tests it against
 * its own plain decoding of the track), with a stream as fm1buddy's, as fast as the FM-1's (420 KiB/s) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/deck.h"

static uint32_t now_us, frames, blocks, sent, asks, lost;
static uint8_t *file, *fifo;
static uint32_t w, r, limit;
static int16_t *ref;
uint32_t millis(void) { return now_us / 1000; }
void publish(void) {}
int stream_on(void) { return 1; }
uint32_t stream_ready(void) {
  uint32_t n = limit - r < w - r ? limit - r : w - r;
  return n > 16384 ? 16384 : n;
}
uint32_t stream_read(void *to, uint32_t n) {
  n = n < stream_ready() ? n : stream_ready();
  memcpy(to, fifo + r, n);
  r += n;
  return n;
}
static void put(const void *p, uint32_t n) {
  memcpy(fifo + w, p, n);
  w += n;
}
static uint32_t lose;
int stream_send(const void *p) {
  const uint32_t *q = p;
  uint32_t n = q[1] >> 8 & 255;
  asks++;
  for (uint32_t i = 0; i < n; i++) {
    uint32_t h[4] = {0x4B4C4254u, 2 | (q[1] & 255) << 8 | (q[1] & 0xFFFF0000u), q[2 + i], 512};
    if (q[2 + i] >= blocks) {
      printf("FAILED: asked for block %u of %u\n", q[2 + i], blocks);
      exit(1);
    }
    if (lose && rand() % 100 < (int)lose) {
      lost++;
      continue;
    }
    put(h, 16);
    put(file + 512 + q[2 + i] * 512, 512);
    sent++;
  }
  return 0;
}
static int bad;
static void check(int ok, const char *what) {
  if (!ok) {
    bad = 1;
  }
  printf("%s %s\n", ok ? "ok    " : "FAILED", what);
}
static int32_t out[512];
static void step(void) { /* 5.8 ms: loop() a few times, then audio() */
  for (int k = 0; k < 3; k++) {
    now_us += 1935;
    limit += 420 * 1024 / 1000 * 1935 / 1000; /* what USB brings */
    if (limit > w) {
      limit = w;
    }
    deck_poll();
  }
  memset(out, 0, sizeof out);
  deck_render(out, 256);
}
static void settle(int n) {
  while (n--) {
    step();
  }
}

int main(int argc, char **argv) {
  static const int16_t STEP[89] = {7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
  static const int MOVE[8] = {-1, -1, -1, -1, 2, 4, 6, 8};
  FILE *f = argc > 1 ? fopen(argv[1], "rb") : 0;
  if (!f) {
    return 1;
  }
  fseek(f, 0, SEEK_END);
  long size = ftell(f);
  rewind(f);
  file = malloc(size);
  fifo = malloc(400u << 20);
  if (fread(file, 1, size, f) != (size_t)size) {
    return 1;
  }
  memcpy(&frames, file + 8, 4);
  memcpy(&blocks, file + 12, 4);
  ref = malloc(blocks * 504u * 4u);
  for (uint32_t b = 0; b < blocks; b++) {
    const uint8_t *p = file + 512 + b * 512;
    for (int c = 0; c < 2; c++) {
      int pr = (int16_t)(p[c * 4] | p[c * 4 + 1] << 8), ix = p[c * 4 + 2];
      for (int i = 0; i < 504; i++) {
        int n = c ? p[8 + i] >> 4 : p[8 + i] & 15, s = STEP[ix], d = (s >> 3) + (n & 4 ? s : 0) + (n & 2 ? s >> 1 : 0) + (n & 1 ? s >> 2 : 0);
        pr += n & 8 ? -d : d;
        pr = pr > 32767 ? 32767 : pr < -32768 ? -32768 : pr;
        ix += MOVE[n & 7];
        ix = ix < 0 ? 0 : ix > 88 ? 88 : ix;
        ref[(b * 504 + i) * 2 + c] = pr;
      }
    }
  }
  deck_t *k = &deck[0];
  uint32_t junk[3] = {1, 2, 3};
  put(junk, 12); /* the parser finds its way past it */
  for (int d = 0; d < 2; d++) {
    uint32_t h[4] = {0x4B4C4254u, 1 | d << 8 | 7u << 16, 0, 40}, t[10] = {frames, blocks};
    memcpy(t + 2, "A TRACK", 8);
    put(h, 16);
    put(t, 40);
  }
  limit = w;
  settle(200);
  check(k->frames == frames && !strcmp(k->name, "A TRACK") && deck_bad == 12, "a track, past some junk");
  uint32_t a0 = asks;
  settle(50);
  check(asks == a0, "full: nothing more is asked for");
  check(deck_filled(0) >= 120, "the 1.4 s ahead is here");

  deck[0].playing = deck[1].playing = 1; /* both, in step: the sum is twice one */
  settle(2);                             /* (past the fade in) */
  int32_t at = k->at;
  int same = 1, runs = (int)((frames - 1000) / 256);
  runs = runs > 1200 ? 1200 : runs;
  for (int n = 2; n < runs; n++) {
    at = k->at;
    step();
    for (int i = 0; i < 512; i++) {
      int32_t e = ref[at * 2 + i];
      e = (e * 256) >> 8;
      if (out[i] != 2 * e) {
        same = 0;
      }
    }
  }
  check(same, "two decks at 1x: every sample as it should be");
  check(!k->dry && !deck[1].dry, "never dry");
  deck[1].playing = 0;

  k->playing = 1;
  k->loop = 1;
  k->rate = 70779;
  if (frames > 900000u) { /* (a long one: to where it goes round) */
    k->jump = (int32_t)frames - 400000;
    settle(60);
  }
  uint32_t dry = k->dry, rounds = 0;
  for (int n = 0, last = 0; n < (int)(frames / 256u) * 3 && n < 9000; n++) {
    step();
    rounds += k->at < last;
    last = k->at;
  }
  printf("       %u rounds, dry %u\n", rounds, k->dry - dry);
  check(rounds > (frames <= 900000u) && k->dry == dry, "looping at +8%: goes round, never dry");

  k->rate = 65536;
  int worst = 0;
  uint32_t seed = 5;
  for (int n = 0; n < 40; n++) { /* jumps all over, with both decks asking */
    seed = seed * 1103515245u + 12345u;
    k->jump = (int32_t)(seed % (frames - 60000));
    deck[1].jump = (int32_t)(seed / 7u % (frames - 60000));
    int t = 0;
    for (;; t++) {
      step();
      int heard = 0;
      for (int i = 0; i < 512; i++) {
        heard |= out[i] != 0;
      }
      if (heard || t > 300) {
        break;
      }
    }
    worst = t > worst ? t : worst;
    settle(40);
  }
  printf("       the longest to sound again: %d ms\n", worst * 58 / 10);
  check(worst < 35, "a jump sounds again in under 200 ms");

  k->playing = 0;
  k->jump = (int32_t)frames / 2;
  settle(150);
  dry = k->dry;
  for (int n = 0; n < 300; n++) { /* scrubbed back and forth */
    k->push += n / 20 % 2 ? 1100 : -1100;
    step();
  }
  check(k->dry == dry, "scratching 0.5 s either way: never dry");
  settle(50);

  lose = 5;
  k->playing = 1;
  k->jump = 0;
  settle(200);
  dry = k->dry;
  settle(600);
  printf("       lost %u blocks, dry %u\n", lost, k->dry - dry);
  check(k->dry == dry, "5% of blocks lost: asked again in time");
  lose = 0;

  k->loop = 0;
  k->jump = (int32_t)frames - 3000;
  settle(250);
  check(!k->playing && k->at == (int32_t)frames - 1, "stops at the end");
  return bad;
}
