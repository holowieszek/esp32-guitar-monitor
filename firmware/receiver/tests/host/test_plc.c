/* Concealment before (mirrored last 5 ms with a fade, up to 0.1) and now (gm_plc): test_plc guitar_demo.wav
 * Error = concealed output minus original, from the start of the gap to the end of the 1 ms crossfade. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gm_plc.h"

#define FS 48000
#define XF 48

static void mirror(const float *x, float *o, int n)
{
    for (int i = 0; i < n; i++) {
        o[i] = i < 240 ? x[-1 - i] * (1 - i / 240.0f) : 0;
    }
}

static void plc(const float *x, float *o, int n)
{
    static gm_plc_t p;
    gm_plc_init(&p);
    for (int i = -4000; i < 0; i++) {
        gm_plc_push(&p, (float[2]){x[i], x[i]});
    }
    gm_plc_begin(&p);
    for (int i = 0; i < n; i++) {
        float v[2];
        gm_plc_next(&p, v);
        gm_plc_push(&p, v);
        o[i] = v[0];
    }
}

typedef struct {
    double snr, median, stream_snr;
} res_t;

static int cmp(const void *a, const void *b)
{
    return (*(const double *)a > *(const double *)b) - (*(const double *)a < *(const double *)b);
}

static res_t measure(const float *x, int n, int blocks, void (*f)(const float *, float *, int))
{
    static double each[4000];
    const int len = blocks * 64 + XF;
    double sig = 0, err = 0, all = 0;
    int c = 0;
    for (int p = 6000; p < n - 2000; p += 1933) {
        float o[1024];
        double s = 1, e = 1;
        f(x + p, o, len);
        for (int i = 0; i < len; i++) {
            const float w = i < blocks * 64 ? 0 : (float)(i - blocks * 64 + 1) / (XF + 1);
            const double d = (o[i] - x[p + i]) * (1 - w);
            s += x[p + i] * x[p + i];
            e += d * d;
        }
        sig += s;
        err += e;
        each[c++] = 10 * log10(s / e);
    }
    for (int i = 0; i < n; i++) {
        all += x[i] * x[i];
    }
    qsort(each, (size_t)c, sizeof(*each), cmp);
    /* whole stream with 0.2 % of the blocks in such gaps */
    const double gaps = n / 64.0 * 0.002 / blocks;
    return (res_t){10 * log10(sig / err), each[c / 2], 10 * log10(all / (err / c * gaps))};
}

static int s_fails;

static void compare(const char *name, const float *x, int n, double gain_min)
{
    static const int B[] = {1, 2, 3, 6};
    for (int i = 0; i < 4; i++) {
        const res_t a = measure(x, n, B[i], mirror), b = measure(x, n, B[i], plc);
        const int ok = b.snr - a.snr >= gain_min;
        printf("  %-22s gap %d x 1.33 ms | in the gap: %5.1f -> %5.1f dB, median %5.1f -> %5.1f dB | stream at 0.2 %% loss: "
               "%.1f -> %.1f dB%s\n", name, B[i], a.snr, b.snr, a.median, b.median, a.stream_snr, b.stream_snr, ok ? "" : "  FAIL");
        s_fails += !ok;
    }
}

int main(int argc, char **argv)
{
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    static int16_t pcm[2 * 800000];
    static float x[800000];
    if (f == NULL || fseek(f, 44, SEEK_SET) != 0) {
        printf("test_plc guitar_demo.wav\n");
        return 2;
    }
    const int n = (int)fread(pcm, 4, 800000, f);
    fclose(f);
    for (int i = 0; i < n; i++) {
        x[i] = pcm[2 * i];
    }
    printf("signal-to-error ratio, mirrored fade -> waveform extrapolation\n");
    compare("demo, clean part", x, 8 * FS, 5);
    compare("demo, distorted part", x + 8 * FS, n - 8 * FS, 7);
    /* The demo repeats itself almost exactly. Real strings are stiff: partial k lies at k f0 sqrt(1 + B k^2). */
    memset(x, 0, sizeof(x));
    static const double f0[6] = {82.41, 123.47, 164.81, 207.65, 246.94, 329.63}; /* open E major */
    for (int s = 0; s < 6; s++) {
        for (int k = 1; k <= 24; k++) {
            const double hz = k * f0[s] * sqrt(1 + 1.2e-4 * k * k), amp = 3000.0 / k * fabs(sin(k * 0.8));
            for (int i = s * 700; i < 3 * FS; i++) {
                const double t = (i - s * 700) / (double)FS;
                x[i] += (float)(amp * exp(-t * (0.8 + 0.25 * k)) * sin(2 * M_PI * hz * t));
            }
        }
    }
    compare("stiff strings, 6 notes", x, 3 * FS, 3);
    printf("%s\n", s_fails ? "FAILED" : "concealment test passed");
    return s_fails != 0;
}
