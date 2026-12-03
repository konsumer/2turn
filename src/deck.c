/* SPDX-License-Identifier: GPL-3.0-only */
#include "deck.h"

#define BACK 48u      /* blocks kept behind the playhead (0.55 s), the rest ahead; the other way round backwards */
#define AGAIN_MS 400u /* a block asked for that didn't come is asked for again after this */
#define NONE 0xFFFFFFFFu
#define PCM_N 3u /* blocks decoded, a deck */

deck_t deck[DECKS];
volatile uint32_t deck_bad;
static uint32_t cache[DECKS][CACHE][BLOCK_BYTES / 4u] POOL;
static volatile uint32_t tag[DECKS][CACHE]; /* which block is there */
static uint32_t asked[DECKS][CACHE], asked_ms[DECKS][CACHE];
static int16_t pcm[DECKS][PCM_N][BLOCK_FRAMES * 2u];
static volatile uint32_t pcm_tag[DECKS][PCM_N];
static uint8_t pcm_next[DECKS];
static uint8_t up;

static const int16_t STEP[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
static const int8_t MOVE[8] = {-1, -1, -1, -1, 2, 4, 6, 8};

static void empty(int d) {
  for (uint32_t k = 0; k < CACHE; k++) {
    tag[d][k] = asked[d][k] = NONE;
  }
  for (uint32_t k = 0; k < PCM_N; k++) {
    pcm_tag[d][k] = NONE;
  }
}

/* ---- what comes */
static struct {
  uint32_t head[4], got, len, ms;
  uint32_t data[BLOCK_BYTES / 4u];
} in;

static void track(int d, uint16_t serial) {
  deck_t *k = &deck[d];
  k->frames = 0; /* (audio() leaves it alone from here) */
  publish();     /* (audio() sees what's before it first) */
  empty(d);
  k->playing = k->held = 0;
  k->at = k->bend = k->push = 0;
  k->jump = -1;
  k->frac = k->env = 0;
  k->dry = 0;
  k->serial = serial;
  if (in.len >= 40u && in.data[0] && in.data[0] < 100000000u && in.data[1] == (in.data[0] + BLOCK_FRAMES - 1u) / BLOCK_FRAMES) {
    for (uint32_t i = 0; i < 32u; i++) {
      k->name[i] = (char)(in.data[2u + i / 4u] >> (8u * (i & 3u)));
    }
    k->name[31] = 0;
    k->blocks = in.data[1];
    publish(); /* (audio() sees what's before it first) */
    k->frames = in.data[0];
  }
}

static void message(void) {
  uint32_t what = in.head[1] & 255u, d = in.head[1] >> 8 & 255u, b = in.head[2];
  uint16_t serial = (uint16_t)(in.head[1] >> 16);
  if (d >= DECKS) {
    return;
  }
  if (what == 1u) {
    track((int)d, serial);
  } else if (what == 2u && serial == deck[d].serial && deck[d].frames && b < deck[d].blocks && in.len == BLOCK_BYTES) {
    uint32_t s = b % CACHE;
    if (asked[d][s] != b) { /* (not wanted any more) */
      return;
    }
    tag[d][s] = NONE; /* audio() doesn't read it while it changes */
    publish();        /* (audio() sees what's before it first) */
    for (uint32_t i = 0; i < BLOCK_BYTES / 4u; i++) {
      cache[d][s][i] = in.data[i];
    }
    publish(); /* (audio() sees what's before it first) */
    tag[d][s] = b;
    asked[d][s] = NONE;
  }
}

static void receive(void) {
  uint32_t start = millis();
  while (millis() - start < 8u) {
    if (in.got < 4u) {
      if (stream_ready() < 4u) {
        break;
      }
      stream_read(&in.head[in.got], 4);
      in.ms = millis();
      if (in.got == 0 && in.head[0] != 0x4B4C4254u) {
        deck_bad = deck_bad + 4u;
        continue;
      }
      if (++in.got == 4u) {
        in.len = in.head[3];
        if (in.len > BLOCK_BYTES || (in.len & 3u)) {
          deck_bad = deck_bad + 16u;
          in.got = 0;
        }
      }
      continue;
    }
    if (stream_ready() < in.len) {
      break;
    }
    if (in.len) {
      stream_read(in.data, in.len);
    }
    in.got = 0;
    message();
  }
  if (in.got && millis() - in.ms > 300u) { /* cut short */
    in.got = 0;
  }
}

/* ---- what to ask for */
static uint32_t ahead_of(const deck_t *k) {
  uint32_t b = (uint32_t)k->at / BLOCK_FRAMES;
  return b < k->blocks ? b : k->blocks - 1u;
}

/* block i steps from the playhead's (- behind it), or NONE. Looping, the track goes round */
static uint32_t near_block(const deck_t *k, int32_t i) {
  int32_t b = (int32_t)ahead_of(k) + i, n = (int32_t)k->blocks;
  if (k->loop && n > (int32_t)CACHE) {
    b = b < 0 ? b + n : b >= n ? b - n
                               : b;
  }
  return b >= 0 && b < n ? (uint32_t)b : NONE;
}

static void ask(int d) {
  deck_t *k = &deck[d];
  uint8_t claimed[CACHE]; /* a slot is the nearest block's that goes there (looping, two of those near may) */
  uint32_t q[16] = {0x51455254u}, n = 0, out = 0, now = millis();
  int32_t way = k->rate < 0 || k->push < 0 ? -1 : 1, fore = (int32_t)(CACHE - BACK), i;
  if (!k->frames) {
    return;
  }
  for (uint32_t s = 0; s < CACHE; s++) {
    out += asked[d][s] != NONE && now - asked_ms[d][s] < AGAIN_MS;
  }
  if (out > 14u) {
    return; /* enough on their way */
  }
  for (uint32_t c = 0; c < CACHE; c++) {
    claimed[c] = 0;
  }
  for (i = 0; i < (int32_t)CACHE && n < 14u; i++) { /* ahead, nearest first; then behind */
    uint32_t b = near_block(k, i < fore ? i * way : -(i - fore + 1) * way), s;
    if (b == NONE) {
      continue;
    }
    s = b % CACHE;
    if (claimed[s]) {
      continue;
    }
    claimed[s] = 1;
    if (tag[d][s] == b || (asked[d][s] == b && now - asked_ms[d][s] < AGAIN_MS)) {
      continue;
    }
    q[2u + n++] = b;
  }
  if (!n) {
    return;
  }
  q[1] = (uint32_t)d | n << 8 | (uint32_t)k->serial << 16;
  if (stream_send(q)) {
    return;
  }
  for (uint32_t j = 0; j < n; j++) {
    asked[d][q[2u + j] % CACHE] = q[2u + j];
    asked_ms[d][q[2u + j] % CACHE] = now;
  }
}

uint32_t deck_filled(int d) {
  uint32_t n = 0;
  for (; deck[d].frames && n < CACHE - BACK; n++) {
    uint32_t b = near_block(&deck[d], (int32_t)n);
    if (b == NONE || tag[d][b % CACHE] != b) {
      break;
    }
  }
  return n;
}

void deck_poll(void) {
  static uint8_t was, turn;
  if (!up) {
    up = 1;
    for (int d = 0; d < DECKS; d++) {
      empty(d);
      deck[d].jump = -1;
      deck[d].rate = 65536;
    }
  }
  if (was && !stream_on()) { /* it went: what was asked for won't come */
    in.got = 0;
  }
  was = (uint8_t)stream_on();
  receive();
  turn ^= 1u; /* (they share the way back) */
  ask(turn);
  ask(turn ^ 1);
}

/* ---- playing */
static void decode(int d, uint32_t b, int16_t *o) {
  const uint8_t *p = (const uint8_t *)cache[d][b % CACHE];
  int32_t pred[2], idx[2];
  for (uint32_t c = 0; c < 2u; c++) {
    pred[c] = (int16_t)(p[c * 4u] | p[c * 4u + 1u] << 8);
    idx[c] = p[c * 4u + 2u] > 88u ? 88 : p[c * 4u + 2u];
  }
  for (uint32_t i = 0; i < BLOCK_FRAMES; i++) {
    for (uint32_t c = 0; c < 2u; c++) {
      uint32_t n = c ? p[8u + i] >> 4 : p[8u + i] & 15u;
      int32_t s = STEP[idx[c]], e = s >> 3;
      e += n & 4u ? s : 0;
      e += n & 2u ? s >> 1 : 0;
      e += n & 1u ? s >> 2 : 0;
      e = pred[c] + (n & 8u ? -e : e);
      pred[c] = e > 32767 ? 32767 : e < -32768 ? -32768
                                               : e;
      e = idx[c] + MOVE[n & 7u];
      idx[c] = e < 0 ? 0 : e > 88 ? 88
                                  : e;
      o[2u * i + c] = (int16_t)pred[c];
    }
  }
}

/* block b's frames, or 0: it isn't here */
static const int16_t *block(int d, uint32_t b) {
  uint32_t i;
  for (i = 0; i < PCM_N; i++) {
    if (pcm_tag[d][i] == b) {
      return pcm[d][i];
    }
  }
  if (tag[d][b % CACHE] != b) {
    return 0;
  }
  i = pcm_next[d];
  pcm_next[d] = (uint8_t)((i + 1u) % PCM_N);
  decode(d, b, pcm[d][i]);
  pcm_tag[d][i] = b;
  return pcm[d][i];
}

static void render(int d, int32_t *out, uint32_t n) {
  deck_t *k = &deck[d];
  int32_t rate, at, end = (int32_t)k->frames;
  uint32_t frac, b0 = NONE, b1 = NONE;
  const int16_t *p0 = 0, *p1 = 0;
  int dry = 0, moving;
  if (!end) {
    return;
  }
  if (k->jump >= 0) {
    k->at = k->jump < end ? k->jump : end - 1;
    k->frac = 0;
    k->jump = -1;
  }
  at = k->at;
  frac = k->frac;
  rate = k->playing && !k->held ? k->rate + k->bend : 0;
  k->bend -= k->bend / 16;
  k->bend = k->bend > -64 && k->bend < 64 ? 0 : k->bend;
  if (k->push) { /* scrubbed: a quarter of what's left, in this block */
    int32_t m = k->push / 4;
    m = m ? m : k->push;
    m = m > 1024 ? 1024 : m < -1024 ? -1024
                                    : m;
    k->push -= m;
    rate += m * 256; /* m frames over 256 */
  }
  rate = rate > 262144 ? 262144 : rate < -262144 ? -262144
                                                 : rate;
  moving = rate != 0;
  if (!moving && !k->env) {
    return;
  }
  for (uint32_t i = 0; i < n; i++) {
    uint32_t b, o;
    int32_t l0, r0, l1, r1, f;
    if (at >= end || at < 0) {
      if (k->loop && k->playing) {
        at = at < 0 ? end - 1 : 0;
        frac = 0;
      } else {
        at = at < 0 ? 0 : end - 1;
        frac = 0;
        k->playing = 0;
        k->push = 0;
        rate = 0;
        moving = 0;
      }
    }
    b = (uint32_t)at / BLOCK_FRAMES;
    o = ((uint32_t)at - b * BLOCK_FRAMES) * 2u;
    if (b != b0) {
      b0 = b;
      p0 = block(d, b);
    }
    if (!p0) {
      dry = 1;
      break;
    }
    l0 = l1 = p0[o];
    r0 = r1 = p0[o + 1u];
    if (o + 2u < BLOCK_FRAMES * 2u) {
      l1 = p0[o + 2u];
      r1 = p0[o + 3u];
    } else if (b + 1u < k->blocks) {
      if (b1 != b + 1u) {
        b1 = b + 1u;
        p1 = block(d, b1);
        b0 = NONE; /* (p0's place may have been taken) */
      }
      if (p1) {
        l1 = p1[0];
        r1 = p1[1];
      }
    }
    f = (int32_t)(frac >> 2);
    k->env += moving ? (k->env < 256u) : 0u - (k->env > 0u);
    out[2u * i] += (((l0 + (((l1 - l0) * f) >> 14)) * (int32_t)k->env) >> 8);
    out[2u * i + 1u] += (((r0 + (((r1 - r0) * f) >> 14)) * (int32_t)k->env) >> 8);
    {
      int32_t to = (int32_t)frac + rate; /* (|rate| <= 4 << 16) */
      at += to >> 16;
      frac = (uint32_t)to & 65535u;
    }
  }
  if (dry) {
    k->env = 0;
    if (moving) {
      k->dry = k->dry + 1u;
    }
  }
  k->at = at;
  k->frac = frac;
}

void deck_render(int32_t *out, uint32_t n) {
  for (int d = 0; d < DECKS; d++) {
    render(d, out, n);
  }
}
