#include "gm_proto.h"

#include <math.h>
#include <string.h>

static uint16_t rd16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

void gm_proto_header(uint8_t *p, uint8_t type)
{
    p[0] = 'G';
    p[1] = 'M';
    p[2] = 'O';
    p[3] = 'N';
    p[4] = GM_VERSION;
    p[5] = type;
    p[6] = 0;
    p[7] = 0;
}

void gm_radio_header(uint8_t *p, uint8_t type)
{
    gm_proto_header(p, type);
    p[4] = GM_VERSION_RADIO;
}

int gm_proto_type(const uint8_t *p, size_t len)
{
    if (len < GM_HDR_LEN || len > GM_MAX_PAYLOAD || rd32(p) != GM_MAGIC || (p[4] != GM_VERSION && p[4] != GM_VERSION_RADIO) ||
        rd16(p + 6) != 0) {
        return 0;
    }
    return (p[5] == GM_TYPE_AUDIO || p[5] == GM_TYPE_PING || p[5] == GM_TYPE_CONTROL) ? p[5] : 0;
}

bool gm_proto_audio(const uint8_t *p, size_t len, gm_audio_t *out)
{
    if (gm_proto_type(p, len) != GM_TYPE_AUDIO || len < GM_AUDIO_HDR_LEN) {
        return false;
    }
    out->seq = rd32(p + 8);
    out->stream_id = rd32(p + 12);
    out->frames = rd16(p + 16);
    out->channels = p[18];
    out->blocks = p[19];
    out->pcm = p + GM_AUDIO_HDR_LEN;
    return (out->channels == 2 || (out->channels == 1 && p[4] == GM_VERSION_RADIO)) && out->frames >= GM_MIN_FRAMES && out->frames <= GM_MAX_FRAMES && out->blocks >= 1 &&
           out->blocks <= GM_MAX_BLOCKS && len == GM_AUDIO_HDR_LEN + (size_t)out->blocks * out->frames * 2u * out->channels;
}

bool gm_proto_pong(const uint8_t *ping, size_t len, uint8_t *pong)
{
    if (gm_proto_type(ping, len) != GM_TYPE_PING || len != GM_PING_LEN) {
        return false;
    }
    gm_proto_header(pong, GM_TYPE_PONG);
    memcpy(pong + GM_HDR_LEN, ping + GM_HDR_LEN, GM_PING_LEN - GM_HDR_LEN);
    return true;
}

/* ------------------------------------------------------------------ minimal JSON */

typedef struct {
    const char *p, *end;
} cur_t;

static void ws(cur_t *c)
{
    while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\r' || *c->p == '\n')) {
        c->p++;
    }
}

static bool lit(cur_t *c, const char *s)
{
    const size_t n = strlen(s);
    if ((size_t)(c->end - c->p) < n || memcmp(c->p, s, n) != 0) {
        return false;
    }
    c->p += n;
    return true;
}

static bool string(cur_t *c, const char **s, size_t *n)
{
    if (!lit(c, "\"")) {
        return false;
    }
    *s = c->p;
    while (c->p < c->end && *c->p != '"') {
        if ((unsigned char)*c->p < 0x20) {
            return false;
        }
        c->p += (*c->p == '\\' && c->end - c->p > 1) ? 2 : 1;
    }
    *n = (size_t)(c->p - *s);
    return lit(c, "\"");
}

static bool digits(cur_t *c, double *v, int *count)
{
    const char *start = c->p;
    while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
        *v = *v * 10.0 + (*c->p++ - '0');
    }
    *count = (int)(c->p - start);
    return *count > 0;
}

static bool number(cur_t *c, float *out)
{
    const bool neg = lit(c, "-");
    double v = 0, frac = 0, ex = 0;
    int n;
    if (!digits(c, &v, &n)) {
        return false;
    }
    if (lit(c, ".")) {
        if (!digits(c, &frac, &n) || n > 100) {
            return false;
        }
        v += frac * pow(10.0, -n);
    }
    if (lit(c, "e") || lit(c, "E")) {
        const bool eneg = lit(c, "-");
        if (!eneg) {
            (void)lit(c, "+");
        }
        if (!digits(c, &ex, &n)) {
            return false;
        }
        v *= pow(10.0, eneg ? -ex : ex);
    }
    if (!isfinite(v) || v > 1e30) {
        return false;
    }
    *out = (float)(neg ? -v : v);
    return true;
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static bool key_is(const char *s, size_t n, const char *key)
{
    return n == strlen(key) && memcmp(s, key, n) == 0;
}

static bool member(cur_t *c, gm_control_t *o)
{
    const char *k, *sv;
    size_t kn, svn;
    ws(c);
    if (!string(c, &k, &kn)) {
        return false;
    }
    ws(c);
    if (!lit(c, ":")) {
        return false;
    }
    ws(c);
    float f;
    if (key_is(k, kn, "buffer_ms")) {
        if (!number(c, &f)) {
            return false;
        }
        o->has_buffer_ms = true;
        o->buffer_ms = clampf(f, GM_BUFFER_MS_MIN, GM_BUFFER_MS_MAX);
    } else if (key_is(k, kn, "volume_db")) {
        if (!number(c, &f)) {
            return false;
        }
        o->has_volume_db = true;
        o->volume_db = clampf(f, GM_VOLUME_DB_MIN, GM_VOLUME_DB_MAX);
    } else if (key_is(k, kn, "tx_channel")) {
        if (!number(c, &f) || f < 1 || f > 13 || f != floorf(f)) {
            return false;
        }
        o->has_tx_channel = true;
        o->tx_channel = (uint8_t)f;
    } else if (key_is(k, kn, "power_dbm")) {
        if (!number(c, &f)) {
            return false;
        }
        o->has_power_dbm = true;
        o->power_dbm = f < 2 ? 2 : f > 20 ? 20 : f;
    } else if (key_is(k, kn, "ext_antenna")) {
        if (!number(c, &f) || (f != 0 && f != 1)) {
            return false;
        }
        o->has_ext_antenna = true;
        o->ext_antenna = (uint8_t)f;
    } else if (key_is(k, kn, "tx_mode")) {
        if (!number(c, &f) || f < 0 || f > 7 || f != floorf(f)) {
            return false;
        }
        o->has_tx_mode = true;
        o->tx_mode = (uint8_t)f;
    } else if (key_is(k, kn, "rate_mbps")) {
        if (!number(c, &f) || (f != 0 && f != 6 && f != 12 && f != 18 && f != 24 && f != 36 && f != 48 && f != 54)) {
            return false;
        }
        o->has_rate_mbps = true;
        o->rate_mbps = (uint8_t)f;
    } else if (key_is(k, kn, "ota")) {
        o->ota = lit(c, "true");
        if (!o->ota && !lit(c, "false")) {
            return false;
        }
    } else if (key_is(k, kn, "mute")) {
        if (lit(c, "true")) {
            o->mute = true;
        } else if (lit(c, "false")) {
            o->mute = false;
        } else {
            return false;
        }
        o->has_mute = true;
    } else if (!lit(c, "true") && !lit(c, "false") && !lit(c, "null") && !number(c, &f) && !string(c, &sv, &svn)) {
        return false;
    }
    ws(c);
    return true;
}

bool gm_proto_control(const uint8_t *p, size_t len, gm_control_t *out)
{
    if (gm_proto_type(p, len) != GM_TYPE_CONTROL) {
        return false;
    }
    gm_control_t o = {0};
    cur_t c = {(const char *)p + GM_HDR_LEN, (const char *)p + len};
    ws(&c);
    if (!lit(&c, "{")) {
        return false;
    }
    ws(&c);
    if (!lit(&c, "}")) {
        do {
            if (!member(&c, &o)) {
                return false;
            }
        } while (lit(&c, ","));
        if (!lit(&c, "}")) {
            return false;
        }
    }
    ws(&c);
    if (c.p != c.end) {
        return false;
    }
    *out = o;
    return true;
}
