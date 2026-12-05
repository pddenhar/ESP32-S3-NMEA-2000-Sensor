/*
 * What the YDAP-04 pages offer: the curated settings list and the calibration
 * steps. Ranges, defaults and procedures are from the installation manual
 * (firmware 1.06), Table 2 and Section VI.
 *
 * Left out on purpose, and still reachable through CAN Log Viewer: the
 * RESET commands, POLARITY, BANG, RUDDER_CHECK, TURN_SWAP, DRIVE_* writes,
 * source selection (SRC*), BANK (changing it would cut this panel off from
 * the autopilot), CZone, SIM and REMOTE.
 */

#include "autopilot.h"

#include <stdio.h>

/* The command table names the off-heading alarm ALARM_ANGLE; the alarm list
 * and integration sheet call it ALARM_HDG. The command table gives the syntax,
 * so it is used here -- if the autopilot answers FAIL to reading it, try the
 * other name. */
#define YD_OFF_HEADING_ALARM "ALARM_ANGLE"

static const ap_setting_desc_t s_settings[] = {
    /* ---- Steering ---- */
    {"Steering", "AUTO", "AUTO button engages",
     "NO_DRIFT corrects for leeway; HEADING holds the compass heading",
     AP_SET_ENUM, "NO_DRIFT\nHEADING", 0, 0, 0, 0, false, ""},
    {NULL, "RESPONSE", "Response",
     "How hard the rudder works; higher for calm water (1-6 usual)",
     AP_SET_NUMBER, NULL, 0.1f, 20.0f, 0.1f, 1, false, ""},
    {NULL, "X10", "Large step",
     "Course change for the 10 buttons",
     AP_SET_NUMBER, NULL, 0.1f, 25.5f, 0.5f, 1, false, "\xC2\xB0"},
    {NULL, "SHARP_TURN", "Sharp turn",
     "Angle of a sharp turn (hold +1/-1 for 5 s on the unit)",
     AP_SET_NUMBER, NULL, 20.0f, 180.0f, 5.0f, 0, false, "\xC2\xB0"},
    {NULL, "RUDDER_MAX", "Rudder limit",
     "Sets both sides the same; CAL 1 sets them separately",
     AP_SET_NUMBER, NULL, 10.0f, 45.0f, 1.0f, 0, false, "\xC2\xB0"},
    {NULL, "MAX_ROT", "Max rate of turn",
     "Degrees per minute",
     AP_SET_NUMBER, NULL, 180.0f, 1800.0f, 10.0f, 0, false, "\xC2\xB0/min"},
    {NULL, "AUTO_ADJUST", "Adjust for speed",
     "Adapts the steering model to boat speed (recommended ON)",
     AP_SET_ENUM, "OFF\nON", 0, 0, 0, 0, false, ""},

    /* ---- Speed and drift ---- */
    {"Speed and drift", "SPEED_REF", "Speed source",
     "AUTO: STW, else SOG, else the fixed speed below",
     AP_SET_ENUM, "AUTO\nSTW\nSOG\nFIXED", 0, 0, 0, 0, false, ""},
    {NULL, "SPEED_AVG", "Fixed speed",
     "Cruising speed used with no speed source",
     AP_SET_NUMBER, NULL, 1.0f, 50.0f, 0.5f, 1, false, "kn"},
    {NULL, "LEEWAY", "Leeway compensation",
     "CALC: own model, GET: from Set & Drift, AUTO: either",
     AP_SET_ENUM, "OFF\nCALC\nGET\nAUTO", 0, 0, 0, 0, false, ""},

    /* ---- Wind ---- */
    {"Wind", "WIND_TYPE", "Wind angle held",
     "Apparent or true wind angle in WIND mode",
     AP_SET_ENUM, "AWA\nTWA", 0, 0, 0, 0, false, ""},
    {NULL, "DAMP_WIND", "Wind damping",
     "Averaging window",
     AP_SET_NUMBER, NULL, 1.0f, 120.0f, 1.0f, 0, true, "s"},
    {NULL, "OVERSHOOT", "Tack overshoot",
     "Extra angle on a sharp turn in WIND mode",
     AP_SET_NUMBER, NULL, 0.0f, 45.0f, 1.0f, 0, false, "\xC2\xB0"},

    /* ---- Track ---- */
    {"Track", "TURN_RANGE", "Turn radius angle",
     "Higher gives gentler, wider turns at waypoints",
     AP_SET_NUMBER, NULL, 20.0f, 90.0f, 1.0f, 0, false, "\xC2\xB0"},
    {NULL, "XTE", "XTE dead band",
     "Cross-track error not corrected",
     AP_SET_NUMBER, NULL, 0.2f, 50.0f, 0.2f, 1, true, "m"},
    {NULL, "ARRIVAL", "Arrival distance",
     "Switch from TRACK to AUTO this close to the last waypoint",
     AP_SET_NUMBER, NULL, 1.0f, 255.0f, 1.0f, 0, true, "m"},

    /* ---- Alarms ---- */
    {"Alarms", "DURATION", "Alarm sound",
     "How long the buzzer sounds; OFF or 0 silences alarms",
     AP_SET_NUMBER, NULL, 0.0f, 60.0f, 1.0f, 0, true, "s"},
    {NULL, YD_OFF_HEADING_ALARM, "Off heading",
     "Target and actual differ by more than this for 20 s",
     AP_SET_NUMBER, NULL, 5.0f, 90.0f, 1.0f, 0, true, "\xC2\xB0"},
    {NULL, "ALARM_XTE", "Cross-track error",
     "XTE above this for 20 s",
     AP_SET_NUMBER, NULL, 20.0f, 500.0f, 10.0f, 0, true, "m"},
    {NULL, "ALARM_WIND", "Wind shift",
     "Apparent wind shifts by more than this for 5 s",
     AP_SET_NUMBER, NULL, 5.0f, 40.0f, 1.0f, 0, true, "\xC2\xB0"},
    {NULL, "ALARM_DEPTH", "Shallow water",
     "Depth below transducer under this for 3 s",
     AP_SET_NUMBER, NULL, 1.0f, 10.0f, 0.5f, 1, true, "m"},
    {NULL, "MIN_VOLTAGE", "Low battery",
     "Supply voltage alarm threshold",
     AP_SET_NUMBER, NULL, 9.0f, 14.0f, 0.25f, 2, false, "V"},

    /* ---- Safety ---- */
    {"Safety", "CAL_LOCK", "Lock calibration buttons",
     "ON stops calibration being started from the unit's buttons",
     AP_SET_ENUM, "OFF\nON", 0, 0, 0, 0, false, ""},
};

const ap_setting_desc_t *ap_settings_table(int *count)
{
    if (count != NULL) {
        *count = (int)(sizeof(s_settings) / sizeof(s_settings[0]));
    }
    return s_settings;
}

void ap_setting_read_cmd(const ap_setting_desc_t *desc, char *buf, int len)
{
    snprintf(buf, (size_t)len, "YD:%s", desc->key);
}

void ap_setting_write_cmd(const ap_setting_desc_t *desc, const char *value, char *buf, int len)
{
    snprintf(buf, (size_t)len, "YD:%s %s", desc->key, value);
}

/* ------------------------------------------------------------------------ */

static const char *const s_cal1_readback[] = {"RUDDER_MAX", NULL};
static const char *const s_cal2_readback[] = {
    "DRIVE_GAIN", "DRIVE_FRICTION", "DRIVE_OFFSET", "DRIVE_MIN", "DRIVE_SPEED", "DRIVE_COUNTER",
    NULL,
};
static const char *const s_cal3_readback[] = {
    "RUDDER_TRIM", "RUDDER_GAIN", "RUDDER_COUNTER", "RUDDER_DELAY", "MAX_ROT", NULL,
};
static const char *const s_cal4_readback[] = {"HEADING_TRIM", "ROT_BANK", NULL};

static const ap_cal_desc_t s_calibrations[] = {
    {
        "CAL 1  Rudder limits",
        "Rudder angle on the bus at 10 Hz and reading the right way: port negative, "
        "starboard positive. Rudder centred by hand.",
        "After two beeps: turn the wheel hard to PORT and hold until one beep, then hard "
        "to STARBOARD and hold until two beeps.",
        "YD:LEARN_STOPS", 62, AP_MODE_STANDBY, s_cal1_readback,
    },
    {
        "CAL 2  Drive unit",
        "Drive test passed. Rudder centred. Best done moving at 2-3 kn; works alongside.",
        "Hands off: the autopilot swings the rudder to each stop three times, centres it "
        "and beeps twice.",
        "YD:LEARN_RUDDER", 63, AP_MODE_STANDBY, s_cal2_readback,
    },
    {
        "CAL 3  Boat response",
        "On the water, clear of traffic, calm sea, little current. CAL 2 done. "
        "Heading on the bus at 10 Hz. Rudder centred, 4-5 kn ahead.",
        "The autopilot makes six 20\xC2\xB0 zig-zags, beeping after each, then two beeps "
        "and AUTO.",
        "YD:LEARN_VESSEL", 64, AP_MODE_AUTO, s_cal3_readback,
    },
    {
        "CAL 4  Compass",
        "On the water with room for two full circles. CAL 2 and 3 done. COG/SOG on the "
        "bus. Rudder centred, 3-4 kn ahead.",
        "The autopilot turns a full circle to starboard (one beep), then one to port "
        "(two beeps), then AUTO.",
        "YD:LEARN_COMPASS", 65, AP_MODE_AUTO, s_cal4_readback,
    },
};

const ap_cal_desc_t *ap_calibrations(int *count)
{
    if (count != NULL) {
        *count = (int)(sizeof(s_calibrations) / sizeof(s_calibrations[0]));
    }
    return s_calibrations;
}

const char *const ap_drive_test_command = "YD:AP FACTORY_TEST_2";
