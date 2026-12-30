/*
 * Transmit scheduler: which audio blocks go into the next radio packet. No ESP dependencies, no locking.
 *
 * Only one packet is in the radio at a time, so nothing can queue up behind a retransmission. While it is on its way,
 * new blocks collect here. Afterwards a packet carries up to three blocks (a head and the two before it), so a backlog
 * is worked off three blocks at a time, oldest first; blocks that would come too late to be heard are dropped.
 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "gm_frame.h"

#define GM_TXQ_SLOTS 32u /* power of two */
#define GM_TXQ_AGE_MIN 3
#define GM_TXQ_AGE_MAX 28
/* mode, bits */
#define GM_TXQ_LEAN 1u  /* unicast: only blocks that are not confirmed yet, no copies of confirmed ones */
#define GM_TXQ_BCAST 2u /* no ACK, no repetition by the hardware; used by the radio task only */
#define GM_TXQ_FAR 4u   /* every third block: one more copy of the blocks GM_TXQ_FAR_AGE .. +2 */
#define GM_TXQ_FAR_AGE 4u
#define GM_TXQ_PACKET_MAX (GM_AUDIO_HDR_LEN + GM_MAX_BLOCKS * GM_SER_FRAMES * 4u)

typedef struct {
    bool active, busy, hold;
    uint32_t stream_id, newest;
    uint8_t channels;
    int max_age; /* blocks */
    uint8_t mode;
    bool far_due;
    uint32_t far_head;
    uint32_t have, open; /* bit i: block newest - i is stored / was not yet delivered */
    uint32_t fl_head, fl_blocks, fl_stream; /* packet in the radio */
    uint8_t pcm[GM_TXQ_SLOTS][GM_SER_FRAMES * 4u];
    uint32_t blocks, gaps, duplicates, drops, packets, ack_fail; /* gaps, drops: blocks */
    uint32_t depth_max; /* most blocks that waited, since the last gm_txq_depth_max() */
} gm_txq_t;

void gm_txq_init(gm_txq_t *q);
/* Blocks older than the receiver can still use are dropped; depends on its jitter buffer. */
void gm_txq_set_buffer_ms(gm_txq_t *q, float ms);
void gm_txq_push(gm_txq_t *q, const gm_ser_audio_t *a);
/* Writes the next radio packet, 0 = nothing to send now. Then gm_txq_done must follow. */
size_t gm_txq_next(gm_txq_t *q, uint8_t *pkt);
/* acked = false: the blocks go out again, but not before there is a new block. */
void gm_txq_done(gm_txq_t *q, bool acked);
uint32_t gm_txq_depth_max(gm_txq_t *q);
