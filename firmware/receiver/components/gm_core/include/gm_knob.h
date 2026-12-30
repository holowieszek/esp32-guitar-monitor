/* Volume knob: voltage of a linear potentiometer to a level. */
#pragma once
#include <stdbool.h>

#define GM_KNOB_LOW_MV 60.0f    /* below: silent end */
#define GM_KNOB_HIGH_MV 3000.0f /* the ADC ends at about 3.1 V, the potentiometer at 3.3 V */

/* -60 dB (GM_VOLUME_DB_MIN) at the silent end, then -50 dB rising to 0 dB; the middle is about -18 dB. */
float gm_knob_db(float mv, bool reversed);
/* Hysteresis: true if db differs enough from the level sent last, or has just reached an end. */
bool gm_knob_moved(float sent_db, float db);
