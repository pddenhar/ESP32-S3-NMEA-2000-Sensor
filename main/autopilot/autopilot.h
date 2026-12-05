#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Autopilot remote control: what the autopilot reports, and commands to it.
 *
 * The protocol side of the autopilot page, with no UI in it. The backend
 * (ap_ydap04.cpp for the Yacht Devices YDAP-04) runs inside the NMEA 2000
 * task as a bus module; everything here may be called from any task. Calls
 * never block on the bus: commands are queued and sent from the bus task, and
 * results are read back by polling.
 *
 * Nothing shown should come from what was asked for. The mode, targets and
 * alarms in ap_state_t are only ever what the autopilot itself last said, so
 * a command that was lost or refused is visible as the display not changing.
 */

/* Operating mode, as reported by the autopilot. */
typedef enum {
    AP_MODE_UNKNOWN = 0,   /* Not heard from yet */
    AP_MODE_STANDBY,
    AP_MODE_AUTO,          /* Steering a course, leeway compensated (no-drift) */
    AP_MODE_HEADING_HOLD,  /* Steering a heading, no leeway compensation */
    AP_MODE_WIND,
    AP_MODE_TRACK,
    AP_MODE_MANUAL,        /* Reported only: this panel offers no way in */
    AP_MODE_HOME,          /* Centring the rudder, then STANDBY */
    AP_MODE_DRIVE_TEST,    /* Drive/clutch test (YDAP "factory test 2") */
    AP_MODE_OTHER,         /* Reporting, but none of the above: calibrating */
} ap_mode_t;

typedef enum {
    AP_CMD_STANDBY = 0,
    AP_CMD_AUTO,           /* Whichever of AUTO / HEADING HOLD the autopilot's
                              own AUTO button selects */
    AP_CMD_WIND,
    AP_CMD_TRACK,
    AP_CMD_PORT_1,         /* Target 1 degree to port */
    AP_CMD_STBD_1,
    AP_CMD_PORT_10,        /* Target 10 degrees (the autopilot's X10 step) */
    AP_CMD_STBD_10,
    AP_CMD_TACK,           /* Opposite tack, WIND mode */
    AP_CMD_DISMISS_ALARM,
    AP_CMD_HOME,           /* Centre the rudder */
    AP_CMD_COUNT
} ap_cmd_t;

/* What became of the last command, from the autopilot's own reply. */
typedef enum {
    AP_ACK_NONE = 0,       /* No command sent yet */
    AP_ACK_QUEUED,         /* Waiting for the bus task */
    AP_ACK_SENT,           /* On the bus, no reply yet */
    AP_ACK_ACCEPTED,       /* Autopilot took it and is working on it */
    AP_ACK_DONE,           /* Executed, or the mode asked for is now the mode */
    AP_ACK_REJECTED,       /* Autopilot refused it */
    AP_ACK_NO_REPLY,       /* Nothing came back */
} ap_ack_t;

typedef struct {
    bool present;          /* Autopilot found on the bus (address known) */
    bool fresh;            /* Heard from recently enough to command */
    uint8_t address;

    ap_mode_t mode;
    bool auto_is_heading_hold; /* Its AUTO button selects HEADING HOLD */

    bool alarm_active;
    uint8_t alarm_id;      /* Alarm code, 0 when not known */
    char alarm_text[48];   /* The autopilot's own error text, when the code is
                              not known; empty otherwise */
    bool tack_in_progress;

    /* From the autopilot's steering telemetry; NAN when not sent. Degrees,
     * headings 0..360, angles signed with starboard positive. */
    float heading_deg;
    float heading_to_steer_deg;
    float track_deg;       /* Course target, or with heading the wind target */
    float target_wind_deg; /* WIND mode only */
    float commanded_rudder_deg;
    bool heading_magnetic;

    ap_cmd_t last_cmd;
    ap_ack_t last_ack;
    uint32_t cmd_seq;      /* Changes with every command, to spot a new ack */
} ap_state_t;

/** Snapshot of the autopilot's state. Safe from any task. */
void ap_get_state(ap_state_t *out);

/**
 * Queue a command. Sent once, from the bus task; the outcome appears in
 * last_ack. ESP_ERR_INVALID_STATE when the autopilot has not been found, or
 * (for anything but STANDBY) has not been heard from recently; ESP_ERR_NO_MEM
 * when commands are arriving faster than the bus task sends them.
 */
esp_err_t ap_command(ap_cmd_t cmd);

/** Short display name: "STANDBY", "AUTO", ... Never NULL. */
const char *ap_mode_str(ap_mode_t mode);

/** Name of an alarm code, e.g. "Rudder lost"; NULL for an unknown code. */
const char *ap_alarm_str(uint8_t id);

/* --------------------------------------------------------------------------
 * Configuration commands
 *
 * Text commands in the autopilot's own syntax ("YD:RESPONSE 5"), sent one at
 * a time in the order submitted. A command with an argument sets a value and
 * is answered DONE or FAIL; the same command without one reads the value.
 * ------------------------------------------------------------------------ */

typedef enum {
    AP_CFG_UNKNOWN = 0,    /* No such ticket, or it is too old to remember */
    AP_CFG_PENDING,        /* Queued or in progress */
    AP_CFG_DONE,           /* Setting accepted */
    AP_CFG_FAIL,           /* Setting refused */
    AP_CFG_VALUE,          /* Read: value holds the answer */
    AP_CFG_NO_REPLY,       /* Nothing came back in time */
    AP_CFG_NOT_SENT,       /* Autopilot went away before it could be sent */
} ap_cfg_status_t;

#define AP_CFG_TEXT_LEN 72

typedef struct {
    ap_cfg_status_t status;
    char reply[AP_CFG_TEXT_LEN]; /* Whole answer, as the autopilot wrote it */
    char value[AP_CFG_TEXT_LEN]; /* Answer with the command and DONE/FAIL removed */
} ap_cfg_result_t;

/**
 * Queue a configuration command. Returns a ticket for ap_config_result(), or
 * 0 when the command is too long, the queue is full, or there is no autopilot.
 */
uint32_t ap_config_submit(const char *command);

/** Outcome of a ticket. Returns false (status UNKNOWN) for an unknown one. */
bool ap_config_result(uint32_t ticket, ap_cfg_result_t *out);

/** Commands queued or in progress. */
int ap_config_pending(void);

/* --------------------------------------------------------------------------
 * What the UI offers, per backend (ap_ydap04_tables.c)
 * ------------------------------------------------------------------------ */

typedef enum {
    AP_SET_ENUM,           /* One of a list of words */
    AP_SET_NUMBER,         /* A number in a range, optionally OFF */
} ap_setting_kind_t;

typedef struct {
    const char *group;     /* Section heading, on the first entry of each */
    const char *key;       /* Command name, e.g. "RESPONSE" */
    const char *label;
    const char *help;      /* One line under the label */
    ap_setting_kind_t kind;
    const char *options;   /* ENUM: choices separated by '\n' */
    float min, max, step;  /* NUMBER */
    uint8_t decimals;
    bool allow_off;        /* NUMBER: also accepts OFF */
    const char *unit;      /* NUMBER: shown after the value; may be "" */
} ap_setting_desc_t;

/** The curated settings list, in display order. */
const ap_setting_desc_t *ap_settings_table(int *count);

/** Builds the command that reads @p desc into @p buf. */
void ap_setting_read_cmd(const ap_setting_desc_t *desc, char *buf, int len);

/** Builds the command that sets @p desc to @p value ("OFF", a word or a
 *  number already formatted) into @p buf. */
void ap_setting_write_cmd(const ap_setting_desc_t *desc, const char *value, char *buf, int len);

typedef struct {
    const char *title;     /* "CAL 1  Rudder limits" */
    const char *before;    /* What has to be true first */
    const char *steps;     /* What the operator does once it starts */
    const char *command;   /* Starts it */
    uint8_t fail_alarm_id; /* Raised when it fails */
    ap_mode_t done_mode;   /* Mode the autopilot ends in on success */
    const char *const *readback; /* Setting keys it produces, NULL-terminated */
} ap_cal_desc_t;

/** Calibration steps, in the order they must be done. */
const ap_cal_desc_t *ap_calibrations(int *count);

/** Starts the drive/clutch test; ended with STANDBY. */
extern const char *const ap_drive_test_command;

#ifdef __cplusplus
}
#endif
