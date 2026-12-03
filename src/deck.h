/* SPDX-License-Identifier: GPL-3.0-only */
/* a deck: a track streamed from fm1buddy a block at a time (its lib/fm1core/src/deck.h says the messages, deckfmt.h the
 * blocks), kept around the playhead, and played at any speed, either way */
#ifndef DECK_H
#define DECK_H
#include "fm1.h"

#define DECKS 2
#define BLOCK_BYTES 512u
#define BLOCK_FRAMES 504u
#define CACHE 176u /* blocks a deck: 2 s */

typedef struct {
  uint32_t frames, blocks; /* 0: no track */
  char name[32];
  uint16_t serial;
  volatile int32_t at;     /* the frame playing */
  uint32_t frac;           /* and its fraction, Q16 (audio()) */
  volatile uint8_t playing, loop, held;
  volatile int32_t rate;   /* Q16: 65536 as recorded */
  volatile int32_t bend;   /* added to it, for a moment */
  volatile int32_t push;   /* frames to scrub by */
  volatile int32_t jump;   /* a frame to go to, -1: none */
  volatile uint32_t dry;   /* times it had nothing to play */
  uint32_t env;            /* 0..256: fades at stops */
} deck_t;

extern deck_t deck[DECKS];
extern volatile uint32_t deck_bad; /* bytes of the stream skipped: not a message */
void deck_poll(void);                         /* loop(): what came, what to ask for */
void deck_render(int32_t *out, uint32_t n);   /* audio() */
uint32_t deck_filled(int d);                  /* blocks ahead that are here */
#endif
