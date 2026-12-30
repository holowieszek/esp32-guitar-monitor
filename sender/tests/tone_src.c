/* tone_src - test helper: JACK client with two output ports (sine 1000 Hz left, 1500 Hz right).
 * Only used by the automatic test against a private dummy JACK server. */
#define _GNU_SOURCE
#include <jack/jack.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static jack_port_t *out[2];
static double ph[2], inc[2];
static volatile sig_atomic_t run = 1;
static double amp = 0.5;

static int process(jack_nframes_t n, void *a)
{
    (void)a;
    for (int c = 0; c < 2; c++) {
        float *o = jack_port_get_buffer(out[c], n);
        for (jack_nframes_t i = 0; i < n; i++) {
            o[i] = (float)(amp * sin(ph[c]));
            ph[c] += inc[c];
            if (ph[c] > 2 * M_PI) ph[c] -= 2 * M_PI;
        }
    }
    return 0;
}
static void on_sig(int s) { (void)s; run = 0; }

int main(int argc, char **argv)
{
    double fl = 1000, fr = 1500;
    if (argc > 1) amp = atof(argv[1]);
    jack_status_t st;
    jack_client_t *c = jack_client_open("tone_src", JackNoStartServer, &st);
    if (!c) { fprintf(stderr, "tone_src: no JACK server\n"); return 1; }
    double sr = jack_get_sample_rate(c);
    inc[0] = 2 * M_PI * fl / sr;
    inc[1] = 2 * M_PI * fr / sr;
    out[0] = jack_port_register(c, "out_L", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
    out[1] = jack_port_register(c, "out_R", JACK_DEFAULT_AUDIO_TYPE, JackPortIsOutput, 0);
    jack_set_process_callback(c, process, NULL);
    signal(SIGINT, on_sig); signal(SIGTERM, on_sig);
    jack_activate(c);
    while (run) usleep(50000);
    jack_client_close(c);
    return 0;
}
