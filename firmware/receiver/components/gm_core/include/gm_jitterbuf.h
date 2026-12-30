/* Block store of the jitter buffer: fixed memory, indexed by the unwrapped block number. No ESP dependencies. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "gm_proto.h"

#define GM_JB_FRAMES 12288u /* 48 KiB; at least half of it (128 ms) is usable for every block size */
#define GM_JB_MAX_SLOTS 512u /* largest power of two <= GM_JB_FRAMES / GM_MIN_FRAMES */
_Static_assert((GM_JB_MAX_SLOTS & (GM_JB_MAX_SLOTS - 1)) == 0, "slot index is a bit mask");

enum {
    GM_F_VALID = 1,     /* audio is stored */
    GM_F_DIRECT = 2,    /* arrived as the first block of its own packet */
    GM_F_CONCEALED = 4, /* was due before it arrived */
};

typedef struct {
    uint32_t nslots; /* power of two, so that the slot index is continuous over a sequence wrap */
    uint16_t frames;
    int64_t newest;
    int64_t slot[GM_JB_MAX_SLOTS]; /* block number * 8 + flags, -1 = empty */
    int16_t pcm[GM_JB_FRAMES * 2];
} gm_jb_t;

typedef enum {
    GM_PUT_NEW,       /* stored in time */
    GM_PUT_DUPLICATE, /* already there */
    GM_PUT_LATE,      /* first copy, but the block was already (partly) concealed */
    GM_PUT_OLD,       /* the slot already belongs to a newer block */
} gm_put_t;

void gm_jb_reset(gm_jb_t *jb, uint16_t frames, uint32_t first_seq);
/* 32-bit sequence number to 64-bit block number, relative to the newest block. */
int64_t gm_jb_unwrap(const gm_jb_t *jb, uint32_t seq);
/* channels: 2, or 1 = the same samples on both sides */
gm_put_t gm_jb_put(gm_jb_t *jb, int64_t u, const uint8_t *pcm_le, uint8_t channels, bool direct);
/* Audio of block u, or NULL. */
const int16_t *gm_jb_get(const gm_jb_t *jb, int64_t u);
void gm_jb_mark_concealed(gm_jb_t *jb, int64_t u);
uint8_t gm_jb_flags(const gm_jb_t *jb, int64_t u);
