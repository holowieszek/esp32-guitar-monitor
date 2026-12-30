/*
 * Concealment of missing audio by waveform extrapolation. No ESP dependencies.
 * The last output is compared with itself up to 25 ms back; the best matching place is where the signal is continued
 * from. The search runs once per gap: at 1/8 of the rate first, then the best two places at the full rate.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define GM_PLC_HIST 2048u  /* power of two, >= lag max + GM_PLC_END */
#define GM_PLC_LAG_MIN 48  /* 1 kHz; higher notes match at a multiple of their period */
#define GM_PLC_LAG_MAX 1200 /* 25 ms: several periods of most notes, also a common period of a chord */
#define GM_PLC_HOLD 192u   /* 4 ms at full level, */
#define GM_PLC_END 768u    /* then a fade to silence at 16 ms */
#define GM_PLC_DEC 8
#define GM_PLC_COARSE 48   /* template of the coarse search: 48 * 8 frames = 8 ms */
#define GM_PLC_FINE 128    /* template of the fine search */
#define GM_PLC_DEC_HIST 256u /* power of two, >= lag max / DEC + COARSE + 1 */
_Static_assert(GM_PLC_LAG_MAX / GM_PLC_DEC + GM_PLC_COARSE < GM_PLC_DEC_HIST, "coarse history");
_Static_assert(GM_PLC_LAG_MAX + GM_PLC_END < GM_PLC_HIST, "history");

typedef struct {
    float hist[GM_PLC_HIST][2]; /* what was played, including the concealment */
    /* left + right, and its sum over 8 frames. Written twice, so that the latest values are always contiguous. */
    float mono[2 * GM_PLC_HIST], dec[2 * GM_PLC_DEC_HIST];
    float acc;
    uint32_t n; /* frames written so far */
    uint32_t start, k, lag;
    float step[2], peak[2];
    float score[GM_PLC_LAG_MAX / GM_PLC_DEC + 1];
} gm_plc_t;

void gm_plc_init(gm_plc_t *p);
void gm_plc_push(gm_plc_t *p, const float o[2]);
/* A gap starts after the last pushed frame. */
void gm_plc_begin(gm_plc_t *p);
/* Next extrapolated frame; push what is played (this frame, or a mix of it with real audio) before the next call. */
void gm_plc_next(gm_plc_t *p, float o[2]);
/* The concealment has faded out completely. */
bool gm_plc_silent(const gm_plc_t *p);
