/* Measures the delay of the wireless headphone monitor with real sound.
 *
 *   pw-jack -p 256 ./latency_probe hw:1,0 20 OUT [amplitude] [target]
 *
 * A JACK client plays a 4 ms chirp every 0.5 s into the inputs of guitar-monitor-tx only. The analogue output of the receiver is
 * plugged into a sound card input, recorded here directly through ALSA. Both sides carry CLOCK_MONOTONIC time stamps, so the
 * buffers of the recording side do not count. Writes OUT.raw (S16 stereo 48 kHz), OUT.chirps.csv, OUT.stamps.csv, OUT.json.
 * gcc -O2 -Wall -o latency_probe latency_probe.c -ljack -lasound -lm */
#include <alsa/asoundlib.h>
#include <jack/jack.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FS 48000
#define CL 192                          /* 4 ms */
#define MAXC 4096
static float chirp[CL];
static jack_port_t *out;
static jack_client_t *jc;
static struct { double t; unsigned off, period; } ev[MAXC];
static atomic_int nev, on;
static int pos = -1;
static long wait_n = FS / 4;
static unsigned seed = 12345;

static int process(jack_nframes_t n, void *a)
{
    (void)a;
    float *o = jack_port_get_buffer(out, n);
    memset(o, 0, n * sizeof *o);
    jack_nframes_t cf; jack_time_t cu, nu; float per;
    if (!atomic_load(&on) || jack_get_cycle_times(jc, &cf, &cu, &nu, &per)) return 0;
    for (jack_nframes_t i = 0; i < n; i++) {
        if (pos < 0 && --wait_n <= 0) {
            int k = atomic_load(&nev);
            if (k >= MAXC) return 0;
            ev[k].t = cu * 1e-6; ev[k].off = i; ev[k].period = n;
            atomic_store(&nev, k + 1);
            pos = 0;
            seed = seed * 1103515245u + 12345u;     /* 0.45 to 0.55 s: every position in the period and in the block */
            wait_n = (long)(FS * 0.45) + (seed >> 16) % (FS / 10);
        }
        if (pos >= 0) { o[i] = chirp[pos++]; if (pos == CL) pos = -1; }
    }
    return 0;
}

int main(int c, char **v)
{
    if (c < 4) { fprintf(stderr, "latency_probe DEVICE SECONDS OUT [amplitude] [target client]\n"); return 2; }
    double amp = c > 4 ? atof(v[4]) : 0.2; int sec = atoi(v[2]); const char *tg = c > 5 ? v[5] : "guitar-monitor-tx";
    for (int i = 0; i < CL; i++) {
        double t = (double)i / FS, T = (double)CL / FS;
        chirp[i] = amp * (0.5 - 0.5 * cos(2 * M_PI * i / (CL - 1))) * sin(2 * M_PI * (1000 * t + (8000 - 1000) * t * t / (2 * T)));
    }
    snd_pcm_t *p; int e;
    if ((e = snd_pcm_open(&p, v[1], SND_PCM_STREAM_CAPTURE, 0)) < 0) { fprintf(stderr, "capture: %s\n", snd_strerror(e)); return 1; }
    snd_pcm_hw_params_t *h; snd_pcm_hw_params_alloca(&h); snd_pcm_hw_params_any(p, h);
    unsigned r = FS; snd_pcm_uframes_t per = 128, buf = 8192; int dir = 0;
    snd_pcm_hw_params_set_access(p, h, SND_PCM_ACCESS_RW_INTERLEAVED);
    snd_pcm_hw_params_set_format(p, h, SND_PCM_FORMAT_S16_LE);
    snd_pcm_hw_params_set_channels(p, h, 2);
    snd_pcm_hw_params_set_rate_near(p, h, &r, &dir);
    snd_pcm_hw_params_set_period_size_near(p, h, &per, &dir);
    snd_pcm_hw_params_set_buffer_size_near(p, h, &buf);
    if ((e = snd_pcm_hw_params(p, h)) < 0) { fprintf(stderr, "hw: %s\n", snd_strerror(e)); return 1; }
    snd_pcm_sw_params_t *s; snd_pcm_sw_params_alloca(&s); snd_pcm_sw_params_current(p, s);
    snd_pcm_sw_params_set_tstamp_mode(p, s, SND_PCM_TSTAMP_ENABLE);
    snd_pcm_sw_params_set_tstamp_type(p, s, SND_PCM_TSTAMP_TYPE_MONOTONIC);
    if ((e = snd_pcm_sw_params(p, s)) < 0) { fprintf(stderr, "sw: %s\n", snd_strerror(e)); return 1; }
    jc = jack_client_open("latency-probe", JackNoStartServer, NULL);
    if (!jc) { fprintf(stderr, "no JACK\n"); return 1; }
    jack_set_process_callback(jc, process, NULL);
    out = jack_port_register(jc, "out", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
    if (jack_activate(jc)) return 1;
    int links = 0;
    for (int i = 0; i < 2; i++) {
        char d[200]; snprintf(d, sizeof d, "%s:in_%c", tg, "LR"[i]);
        e = jack_connect(jc, jack_port_name(out), d);
        fprintf(stderr, "-> %s: %s\n", d, e ? "failed" : "ok"); links += !e;
    }
    if (!links) { jack_client_close(jc); return 1; }
    char fn[400]; snprintf(fn, sizeof fn, "%s.raw", v[3]); FILE *fr = fopen(fn, "wb");
    snprintf(fn, sizeof fn, "%s.stamps.csv", v[3]); FILE *fs = fopen(fn, "w");
    if (!fr || !fs) { perror(fn); return 1; }
    fprintf(fs, "hw_frames,monotonic_s\n");
    short b[2 * 256]; long total = 0; int xr = 0; snd_pcm_status_t *st; snd_pcm_status_alloca(&st);
    snd_pcm_start(p); atomic_store(&on, 1);
    while (total < (long)sec * FS) {
        snd_pcm_sframes_t n = snd_pcm_readi(p, b, 128);
        if (n < 0) { xr++; break; }
        fwrite(b, 4, n, fr); total += n;
        if (!snd_pcm_status(p, st)) {
            snd_htimestamp_t t; snd_pcm_status_get_htstamp(st, &t);
            fprintf(fs, "%ld,%.7f\n", total + (long)snd_pcm_status_get_avail(st), t.tv_sec + t.tv_nsec * 1e-9);
        }
        if (total > (long)(sec - 1) * FS) atomic_store(&on, 0);
    }
    unsigned q = jack_get_buffer_size(jc);
    jack_client_close(jc); snd_pcm_close(p); fclose(fr); fclose(fs);
    snprintf(fn, sizeof fn, "%s.chirps.csv", v[3]); FILE *fc = fopen(fn, "w");
    fprintf(fc, "cycle_monotonic_s,offset_frames,period\n");
    for (int i = 0; i < atomic_load(&nev); i++) fprintf(fc, "%.6f,%u,%u\n", ev[i].t, ev[i].off, ev[i].period);
    fclose(fc);
    snprintf(fn, sizeof fn, "%s.json", v[3]); fc = fopen(fn, "w");
    fprintf(fc, "{\"device\":\"%s\",\"rate\":%u,\"capture_period\":%lu,\"jack_period\":%u,\"amplitude\":%.3f,\"seconds\":%d,\"overruns\":%d,\"target\":\"%s\"}\n", v[1], r, (unsigned long)per, q, amp, sec, xr, tg);
    fclose(fc);
    fprintf(stderr, "recorded %ld frames at %u Hz, %d chirps, overruns %d, JACK period %u\n", total, r, atomic_load(&nev), xr, q);
    return 0;
}
