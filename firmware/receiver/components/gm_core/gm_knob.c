#include "gm_knob.h"

#include <math.h>

#include "gm_proto.h"

float gm_knob_db(float mv, bool reversed)
{
    float p = (mv - GM_KNOB_LOW_MV) / (GM_KNOB_HIGH_MV - GM_KNOB_LOW_MV);
    p = p < 0 ? 0 : p > 1 ? 1 : p;
    p = reversed ? 1 - p : p;
    if (p <= 0) {
        return GM_VOLUME_DB_MIN;
    }
    const float q = 1 - p;
    return 0.0f - 50.0f * q * sqrtf(q);
}

bool gm_knob_moved(float sent_db, float db)
{
    return db != sent_db && (fabsf(db - sent_db) >= 0.4f || db == GM_VOLUME_DB_MAX || db == GM_VOLUME_DB_MIN);
}
