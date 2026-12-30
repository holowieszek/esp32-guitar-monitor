#include "gm_jitterbuf.h"

#include <stddef.h>

static uint32_t idx(const gm_jb_t *jb, int64_t u)
{
    return (uint32_t)u & (jb->nslots - 1);
}

/* Slot for block u; an older block in it is dropped. NULL if it already holds a newer one. */
static int64_t *claim(gm_jb_t *jb, int64_t u)
{
    int64_t *s = &jb->slot[idx(jb, u)];
    if (*s >= (u + 1) * 8) {
        return NULL;
    }
    if (*s < u * 8) {
        *s = u * 8;
    }
    return s;
}

void gm_jb_reset(gm_jb_t *jb, uint16_t frames, uint32_t first_seq)
{
    jb->frames = frames;
    jb->nslots = GM_JB_MAX_SLOTS;
    while (jb->nslots * frames > GM_JB_FRAMES) {
        jb->nslots /= 2;
    }
    for (uint32_t i = 0; i < GM_JB_MAX_SLOTS; i++) {
        jb->slot[i] = -1;
    }
    /* one full turn above zero: block numbers stay positive when the reader starts before the first block */
    jb->newest = ((int64_t)1 << 32) + first_seq;
}

int64_t gm_jb_unwrap(const gm_jb_t *jb, uint32_t seq)
{
    return jb->newest + (int32_t)(seq - (uint32_t)jb->newest);
}

gm_put_t gm_jb_put(gm_jb_t *jb, int64_t u, const uint8_t *pcm_le, uint8_t channels, bool direct)
{
    int64_t *s = claim(jb, u);
    if (s == NULL) {
        return GM_PUT_OLD;
    }
    if (direct) {
        *s |= GM_F_DIRECT;
    }
    if (*s & GM_F_VALID) {
        return GM_PUT_DUPLICATE;
    }
    int16_t *d = &jb->pcm[idx(jb, u) * jb->frames * 2u];
    for (uint32_t i = 0; i < jb->frames * 2u; i++) {
        const uint8_t *s16 = pcm_le + 2 * (channels == 1 ? i / 2 : i);
        d[i] = (int16_t)(uint16_t)(s16[0] | (s16[1] << 8));
    }
    *s |= GM_F_VALID;
    if (u > jb->newest) {
        jb->newest = u;
    }
    return (*s & GM_F_CONCEALED) ? GM_PUT_LATE : GM_PUT_NEW;
}

const int16_t *gm_jb_get(const gm_jb_t *jb, int64_t u)
{
    return (gm_jb_flags(jb, u) & GM_F_VALID) ? &jb->pcm[idx(jb, u) * jb->frames * 2u] : NULL;
}

void gm_jb_mark_concealed(gm_jb_t *jb, int64_t u)
{
    int64_t *s = claim(jb, u);
    if (s != NULL) {
        *s |= GM_F_CONCEALED;
    }
}

uint8_t gm_jb_flags(const gm_jb_t *jb, int64_t u)
{
    const int64_t s = jb->slot[idx(jb, u)];
    return s >= u * 8 && s < (u + 1) * 8 ? (uint8_t)(s & 7) : 0;
}
