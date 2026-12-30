#include "gm_plc.h"

#include <math.h>
#include <string.h>

#define PEAK 96u /* frames */
#define RAMP 32u /* frames over which the step at the splice is removed; < GM_PLC_LAG_MIN */

void gm_plc_init(gm_plc_t *p)
{
    memset(p, 0, sizeof(*p));
    p->k = GM_PLC_END;
    p->lag = GM_PLC_LAG_MIN;
}

void gm_plc_push(gm_plc_t *p, const float o[2])
{
    const uint32_t i = p->n++ % GM_PLC_HIST;
    p->hist[i][0] = o[0];
    p->hist[i][1] = o[1];
    const float m = o[0] + o[1];
    p->mono[i] = p->mono[i + GM_PLC_HIST] = m;
    p->acc += m;
    if (p->n % GM_PLC_DEC == 0) {
        const uint32_t j = i / GM_PLC_DEC; /* 2048 / 8 = 256 */
        p->dec[j] = p->dec[j + GM_PLC_DEC_HIST] = p->acc;
        p->acc = 0;
    }
}
_Static_assert(GM_PLC_HIST / GM_PLC_DEC == GM_PLC_DEC_HIST, "index of dec");

/* n: multiple of 4. Four sums, because an addition has to wait for the previous one of the same sum. */
static float dot(const float *a, const float *b, int n)
{
    float s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    for (int i = 0; i < n; i += 4) {
        s0 += a[i] * b[i];
        s1 += a[i + 1] * b[i + 1];
        s2 += a[i + 2] * b[i + 2];
        s3 += a[i + 3] * b[i + 3];
    }
    return s0 + s1 + s2 + s3;
}

/* Similarity with what was l samples earlier = squared correlation / energy, 0 if the correlation is negative. */
static int find_lag(gm_plc_t *p)
{
    enum { D = GM_PLC_DEC, T = GM_PLC_COARSE, F = GM_PLC_FINE, L0 = GM_PLC_LAG_MIN / D, L1 = GM_PLC_LAG_MAX / D };
    /* templates: the newest T decimated and the newest F full-rate values */
    const float *z = p->dec + (p->n / D - 1u) % GM_PLC_DEC_HIST + GM_PLC_DEC_HIST + 1 - T;
    const float *m = p->mono + (p->n - 1u) % GM_PLC_HIST + GM_PLC_HIST + 1 - F;
    float *sc = p->score;
    float e = 1 + dot(z - L0, z - L0, T);
    for (int l = L0; l <= L1; l++) {
        const float c = dot(z, z - l, T);
        sc[l] = c > 0 ? c * c / e : 0;
        if (l < L1) {
            e += z[-l - 1] * z[-l - 1] - z[T - 1 - l] * z[T - 1 - l];
            e = e < 1 ? 1 : e; /* rounding */
        }
    }
    int best = GM_PLC_LAG_MIN;
    float best_s = 0;
    for (int pass = 0; pass < 2; pass++) {
        int b = L0;
        for (int l = L0; l <= L1; l++) {
            b = sc[l] > sc[b] ? l : b;
        }
        int l = b * D - D, end = b * D + D;
        l = l < GM_PLC_LAG_MIN ? GM_PLC_LAG_MIN : l;
        end = end > GM_PLC_LAG_MAX ? GM_PLC_LAG_MAX : end;
        e = 1 + dot(m - l, m - l, F);
        for (; l <= end; l++) {
            const float c = dot(m, m - l, F);
            const float s = c > 0 ? c * c / e : 0;
            if (s > best_s) {
                best_s = s;
                best = l;
            }
            e += m[-l - 1] * m[-l - 1] - m[F - 1 - l] * m[F - 1 - l];
            e = e < 1 ? 1 : e;
        }
        for (l = b - 2; l <= b + 2; l++) {
            if (l >= L0 && l <= L1) {
                sc[l] = 0;
            }
        }
    }
    return best;
}

void gm_plc_begin(gm_plc_t *p)
{
    p->lag = (uint32_t)find_lag(p);
    p->start = p->n;
    p->k = 0;
    const float *a = p->hist[(p->n - 1u) % GM_PLC_HIST], *b = p->hist[(p->n - 1u - p->lag) % GM_PLC_HIST];
    p->step[0] = a[0] - b[0];
    p->step[1] = a[1] - b[1];
    p->peak[0] = p->peak[1] = 0;
    for (uint32_t i = 1; i <= PEAK; i++) {
        const float *h = p->hist[(p->n - i) % GM_PLC_HIST];
        p->peak[0] = fmaxf(p->peak[0], fabsf(h[0]));
        p->peak[1] = fmaxf(p->peak[1], fabsf(h[1]));
    }
}

void gm_plc_next(gm_plc_t *p, float o[2])
{
    if (p->k >= GM_PLC_END) {
        o[0] = o[1] = 0.0f;
        return;
    }
    const uint32_t ph = p->k % p->lag;
    const float g = p->k < GM_PLC_HOLD ? 1.0f : (float)(GM_PLC_END - p->k) / (float)(GM_PLC_END - GM_PLC_HOLD);
    const float r = ph < RAMP ? 1.0f - (float)ph / RAMP : 0.0f;
    const float *h = p->hist[(p->start - p->lag + ph) % GM_PLC_HIST];
    for (int c = 0; c < 2; c++) {
        /* the correction must not make it louder than the recent signal or the repeated one */
        const float top = fmaxf(p->peak[c], fabsf(h[c]));
        o[c] = fminf(fmaxf(h[c] + r * p->step[c], -top), top) * g;
    }
    p->k++;
}

bool gm_plc_silent(const gm_plc_t *p)
{
    return p->k >= GM_PLC_END;
}
