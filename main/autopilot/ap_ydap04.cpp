/*
 * Yacht Devices YDAP-04 backend for autopilot.h.
 *
 * Everything here comes from the YDAP-04 installation manual (firmware 1.06):
 *
 *  - Control and mode: NMEA 2000 digital switching on one switch bank
 *    (YD:BANK, default 5), Section XI / Table 3. We send PGN 127502 with one
 *    switch ON and the rest "no action"; the YDAP answers with PGN 127501
 *    showing that switch ON (accepted), then OFF when done -- or OFF straight
 *    away if it refused. 127501 also reports the current mode, every 10 s and
 *    on every change.
 *  - Telemetry: PGN 127237 Heading/Track Control (Appendix C, Table 7).
 *  - Alarms: Raymarine PGN 65288 "SeaTalk: Alarm" codes (Table 1), plus
 *    switch 10, plus YD:ERR when the code does not arrive.
 *  - Settings: "YD:" text commands written into installation description 2
 *    of its PGN 126998, with a PGN 126208 "Command" group function; the YDAP
 *    appends DONE or FAIL, or answers with the value. We read the answer back
 *    with an ISO request for 126998. Commands go one at a time, since the
 *    answer lives in that one shared field.
 *
 * Runs in the NMEA 2000 task (see n2k_module.h); the public functions at the
 * bottom are the only ones other tasks call, and they touch nothing but the
 * shared state under s_lock.
 */

#include "autopilot.h"
#include "ap_bus.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "NMEA2000.h"
#include "N2kMessages.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "sdkconfig.h"

extern "C" {
#include "n2k_bridge.h"
}

static const char *TAG = "ap";

/* How the YDAP-04 identifies itself in its address claim. Matching the
 * manufacturer as well as the device function is what keeps us off the
 * virtual Navico autopilot it creates with YD:SIMRAD ON. */
#define YD_MANUFACTURER_CODE 717
#define YD_DEVICE_CLASS 40      /* Steering and control surfaces */
#define YD_DEVICE_FUNCTION 150  /* Autopilot */

#define AP_BANK CONFIG_AUTOPILOT_DS_BANK

/* PGNs */
#define PGN_ISO_REQUEST 59904UL
#define PGN_ADDRESS_CLAIM 60928UL
#define PGN_SEATALK_ALARM 65288UL
#define PGN_GROUP_FUNCTION 126208UL
#define PGN_CONFIG_INFO 126998UL
#define PGN_HEADING_TRACK_CONTROL 127237UL
#define PGN_RUDDER 127245UL
#define PGN_BINARY_STATUS 127501UL
#define PGN_SWITCH_CONTROL 127502UL

/* Switch numbers, Table 3. */
#define CH_STANDBY 1
#define CH_AUTO 2
#define CH_WIND 3
#define CH_TRACK 4
#define CH_TACK 9          /* Command: opposite tack. Status: tack in progress */
#define CH_ALARM 10        /* Command: dismiss. Status: alarm active */
#define CH_HEADING_HOLD 13 /* Status shows CH_AUTO as well */
#define CH_MANUAL 14
#define CH_HOME 15

/* The two manuals disagree on 5-8; the installation manual's reading is the
 * default and CONFIG_AUTOPILOT_SWAP_ADJUST flips it (see Kconfig). "+" turns
 * the target clockwise, i.e. to starboard. */
#if CONFIG_AUTOPILOT_SWAP_ADJUST
#define CH_PLUS_1 6
#define CH_MINUS_1 5
#define CH_PLUS_10 8
#define CH_MINUS_10 7
#else
#define CH_PLUS_1 5
#define CH_MINUS_1 6
#define CH_PLUS_10 7
#define CH_MINUS_10 8
#endif

/* 127501 comes every 10 s even when nothing changes, so anything quieter
 * than this has gone. Fifteen rather than ten leaves room for one lost frame
 * without the controls greying out and back. */
#define AP_FRESH_MS 15000
/* Long enough silent that the address is not to be trusted any more; the
 * autopilot is looked for again from scratch. */
#define AP_LOST_MS 120000
/* How often an address claim is asked for while there is no autopilot. */
#define AP_DISCOVERY_PERIOD_MS 10000
#define AP_DIRECTED_DISCOVERY_MS 2000

/* A switch command is answered "immediately"; a mode change that was
 * accepted should be reported within a few seconds. */
#define AP_CMD_REPLY_MS 1500
#define AP_CMD_SETTLE_MS 5000

/* YD commands: first read-back shortly after the write, then repeated until
 * the answer appears or the command is given up on. */
#define AP_CFG_FIRST_POLL_MS 250
#define AP_CFG_POLL_MS 500
#define AP_CFG_TIMEOUT_MS 4000
#define AP_CFG_MAX_CMD 63
#define AP_CFG_QUEUE_LEN 32
#define AP_CFG_RESULTS 48

/* With an alarm raised but no code for it after this long, ask YD:ERR. */
#define AP_ALARM_ERR_DELAY_MS 1500

#define AP_CMD_QUEUE_LEN 4

/* ------------------------------------------------------------------------
 * Shared state: written by the bus task, read by anyone, under s_lock
 * ---------------------------------------------------------------------- */

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static ap_state_t s_state = {
    .present = false,
    .fresh = false,
    .address = 0xFF,
    .mode = AP_MODE_UNKNOWN,
    .auto_is_heading_hold = false,
    .alarm_active = false,
    .alarm_id = 0,
    .alarm_text = "",
    .tack_in_progress = false,
    .heading_deg = NAN,
    .heading_to_steer_deg = NAN,
    .track_deg = NAN,
    .target_wind_deg = NAN,
    .commanded_rudder_deg = NAN,
    .heading_magnetic = false,
    .last_cmd = AP_CMD_STANDBY,
    .last_ack = AP_ACK_NONE,
    .cmd_seq = 0,
};
static int64_t s_last_seen_us;

/* Commands from the UI, sent by the bus task. */
static ap_cmd_t s_cmd_queue[AP_CMD_QUEUE_LEN];
static int s_cmd_head;
static int s_cmd_count;

/* YD commands waiting to be sent. */
typedef struct {
    uint32_t ticket;
    char cmd[AP_CFG_MAX_CMD + 1];
} cfg_item_t;
static cfg_item_t s_cfg_queue[AP_CFG_QUEUE_LEN];
static int s_cfg_head;
static int s_cfg_count;

/* Outcomes, by ticket, oldest overwritten first. */
typedef struct {
    uint32_t ticket;
    ap_cfg_result_t result;
} cfg_slot_t;
static cfg_slot_t s_cfg_results[AP_CFG_RESULTS];
static uint32_t s_next_ticket = 1;

/* ------------------------------------------------------------------------
 * Bus-task-only state
 * ---------------------------------------------------------------------- */

/* Mode as each source last reported it; combined in update_mode(). */
static ap_mode_t s_ds_mode = AP_MODE_UNKNOWN; /* AP_MODE_OTHER: no mode switch on */
static int64_t s_ds_us;
static ap_mode_t s_steer_mode = AP_MODE_UNKNOWN;
static int64_t s_steer_us;

/* The command waiting for its acknowledgement. */
static struct {
    bool active;
    ap_cmd_t cmd;
    uint8_t channel;
    bool is_mode;          /* A mode switch: done when the mode is reached */
    bool accepted;
    int64_t sent_us;
} s_pending;

/* The YD command in flight. */
static struct {
    bool active;
    cfg_item_t item;
    int64_t deadline_us;
    int64_t next_poll_us;
} s_cfg_current;

static int64_t s_next_discovery_us;
static int64_t s_last_directed_discovery_us;

static int64_t s_alarm_since_us;
static bool s_alarm_err_asked;
static uint32_t s_alarm_err_ticket;

/* ------------------------------------------------------------------------ */

static bool elapsed_ms(int64_t now_us, int64_t since_us, int ms)
{
    return (now_us - since_us) >= (int64_t)ms * 1000;
}

static float rad_to_deg_or_nan(double rad)
{
    return N2kIsNA(rad) ? NAN : (float)RadToDeg(rad);
}

static float wrap_360(float deg)
{
    if (std::isnan(deg)) {
        return deg;
    }
    deg = std::fmod(deg, 360.0f);
    return (deg < 0.0f) ? deg + 360.0f : deg;
}

static float wrap_180(float deg)
{
    deg = wrap_360(deg);
    return (deg > 180.0f) ? deg - 360.0f : deg;
}

static bool bus_online(void)
{
    n2k_bridge_status_t status;
    n2k_bridge_get_status(&status);
    return status.state == N2K_BUS_ONLINE;
}

/* Lock held by caller. */
static cfg_slot_t *cfg_slot_find(uint32_t ticket)
{
    for (int i = 0; i < AP_CFG_RESULTS; i++) {
        if (s_cfg_results[i].ticket == ticket) {
            return &s_cfg_results[i];
        }
    }
    return nullptr;
}

static void set_ack(ap_ack_t ack)
{
    portENTER_CRITICAL(&s_lock);
    s_state.last_ack = ack;
    portEXIT_CRITICAL(&s_lock);
}

/* ------------------------------------------------------------------------
 * Configuration commands
 * ---------------------------------------------------------------------- */

static void trim(char *s)
{
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t')) {
        s[--len] = '\0';
    }
    size_t start = 0;
    while (s[start] == ' ' || s[start] == '\t') {
        start++;
    }
    if (start > 0) {
        memmove(s, s + start, len - start + 1);
    }
}

/* True if @p text ends in the word @p word, which is then cut off. */
static bool strip_suffix_word(char *text, const char *word)
{
    const size_t len = strlen(text);
    const size_t wlen = strlen(word);
    if (len < wlen || strcmp(text + len - wlen, word) != 0) {
        return false;
    }
    if (len > wlen && text[len - wlen - 1] != ' ') {
        return false;
    }
    text[len - wlen] = '\0';
    trim(text);
    return true;
}

/* The autopilot's own answers that the backend itself acts on. */
static void cfg_observe(const char *cmd, const ap_cfg_result_t *result)
{
    if (strncmp(cmd, "YD:AUTO", 7) == 0 && (cmd[7] == '\0' || cmd[7] == ' ')) {
        /* "YD:AUTO HEADING DONE" or the answer to "YD:AUTO". */
        const char *value = result->value;
        char sent[AP_CFG_TEXT_LEN] = "";
        if (result->status == AP_CFG_DONE && cmd[7] == ' ') {
            snprintf(sent, sizeof(sent), "%s", cmd + 8);
            value = sent;
        }
        if (result->status == AP_CFG_DONE || result->status == AP_CFG_VALUE) {
            const bool hold = (strncmp(value, "HEADING", 7) == 0);
            const bool nodrift = (strncmp(value, "NO_DRIFT", 8) == 0);
            if (hold || nodrift) {
                portENTER_CRITICAL(&s_lock);
                s_state.auto_is_heading_hold = hold;
                portEXIT_CRITICAL(&s_lock);
                ESP_LOGI(TAG, "AUTO button selects %s", hold ? "HEADING HOLD" : "AUTO (no drift)");
            }
        }
    }
}

static void cfg_complete(const cfg_item_t *item, ap_cfg_status_t status, const char *reply)
{
    ap_cfg_result_t result = {};
    result.status = status;
    snprintf(result.reply, sizeof(result.reply), "%s", reply != nullptr ? reply : "");

    if (reply != nullptr && (status == AP_CFG_VALUE || status == AP_CFG_DONE ||
                             status == AP_CFG_FAIL)) {
        const size_t cmd_len = strlen(item->cmd);
        const char *rest = (strncmp(reply, item->cmd, cmd_len) == 0) ? reply + cmd_len : reply;
        snprintf(result.value, sizeof(result.value), "%s", rest);
        trim(result.value);
        if (strip_suffix_word(result.value, "DONE")) {
            result.status = AP_CFG_DONE;
        } else if (strip_suffix_word(result.value, "FAIL")) {
            result.status = AP_CFG_FAIL;
        }
    }

    ESP_LOGI(TAG, "\"%s\" -> %d \"%s\"", item->cmd, (int)result.status, result.reply);

    portENTER_CRITICAL(&s_lock);
    cfg_slot_t *slot = cfg_slot_find(item->ticket);
    if (slot != nullptr) {
        slot->result = result;
    }
    portEXIT_CRITICAL(&s_lock);

    cfg_observe(item->cmd, &result);

    if (item->ticket == s_alarm_err_ticket) {
        portENTER_CRITICAL(&s_lock);
        if (s_state.alarm_active && (result.status == AP_CFG_VALUE)) {
            snprintf(s_state.alarm_text, sizeof(s_state.alarm_text), "%.*s",
                     (int)sizeof(s_state.alarm_text) - 1, result.value);
        }
        portEXIT_CRITICAL(&s_lock);
    }
}

/* Called from the bus task only, for the backend's own queries. */
static uint32_t cfg_submit_internal(const char *cmd)
{
    return ap_config_submit(cmd);
}

/* Drops everything queued, e.g. when the autopilot has gone. */
static void cfg_abandon_all(void)
{
    cfg_item_t dropped[AP_CFG_QUEUE_LEN + 1];
    int n = 0;

    portENTER_CRITICAL(&s_lock);
    while (s_cfg_count > 0) {
        dropped[n++] = s_cfg_queue[s_cfg_head];
        s_cfg_head = (s_cfg_head + 1) % AP_CFG_QUEUE_LEN;
        s_cfg_count--;
    }
    portEXIT_CRITICAL(&s_lock);

    if (s_cfg_current.active) {
        dropped[n++] = s_cfg_current.item;
        s_cfg_current.active = false;
    }
    for (int i = 0; i < n; i++) {
        cfg_complete(&dropped[i], AP_CFG_NOT_SENT, nullptr);
    }
}

/* PGN 126208, "Command" group function for PGN 126998, setting field 2
 * (installation description 2) to @p text. The library handles this message
 * when it is the target but has no builder for sending one. */
static bool send_installation_description(tNMEA2000 &bus, uint8_t dest, const char *text)
{
    tN2kMsg msg;
    msg.SetPGN(PGN_GROUP_FUNCTION);
    msg.Priority = 3;
    msg.Destination = dest;
    msg.AddByte(1);                       /* Function: Command */
    msg.Add3ByteInt(PGN_CONFIG_INFO);     /* Commanded PGN */
    msg.AddByte(0xF8);                    /* Priority: leave unchanged (8), reserved bits set */
    msg.AddByte(1);                       /* One parameter pair */
    msg.AddByte(2);                       /* Field 2: installation description 2 */
    msg.AddVarStr(text);                  /* STRING_LAU, ASCII */
    return bus.SendMsg(msg);
}

static bool send_iso_request(tNMEA2000 &bus, uint8_t dest, unsigned long pgn)
{
    tN2kMsg msg;
    SetN2kPGN59904(msg, dest, pgn);
    return bus.SendMsg(msg);
}

static void cfg_tick(tNMEA2000 &bus, int64_t now_us, uint8_t address)
{
    if (s_cfg_current.active) {
        if (now_us >= s_cfg_current.deadline_us) {
            s_cfg_current.active = false;
            cfg_complete(&s_cfg_current.item, AP_CFG_NO_REPLY, nullptr);
        } else if (now_us >= s_cfg_current.next_poll_us) {
            send_iso_request(bus, address, PGN_CONFIG_INFO);
            s_cfg_current.next_poll_us = now_us + (int64_t)AP_CFG_POLL_MS * 1000;
        }
        return;
    }

    cfg_item_t item;
    portENTER_CRITICAL(&s_lock);
    const bool have = (s_cfg_count > 0);
    if (have) {
        item = s_cfg_queue[s_cfg_head];
    }
    portEXIT_CRITICAL(&s_lock);
    if (!have) {
        return;
    }

    portENTER_CRITICAL(&s_lock);
    s_cfg_head = (s_cfg_head + 1) % AP_CFG_QUEUE_LEN;
    s_cfg_count--;
    portEXIT_CRITICAL(&s_lock);

    /* Not retried: a calibration start that went out late, after the
     * operator had given up on it, would be worse than one that never went. */
    if (!send_installation_description(bus, address, item.cmd)) {
        cfg_complete(&item, AP_CFG_NOT_SENT, nullptr);
        return;
    }

    ESP_LOGI(TAG, "Sent \"%s\"", item.cmd);
    s_cfg_current.active = true;
    s_cfg_current.item = item;
    s_cfg_current.deadline_us = now_us + (int64_t)AP_CFG_TIMEOUT_MS * 1000;
    s_cfg_current.next_poll_us = now_us + (int64_t)AP_CFG_FIRST_POLL_MS * 1000;
}

static void handle_config_info(const tN2kMsg &msg)
{
    char manufacturer[AP_CFG_TEXT_LEN];
    char desc1[AP_CFG_TEXT_LEN];
    char desc2[AP_CFG_TEXT_LEN];
    size_t manufacturer_size = sizeof(manufacturer);
    size_t desc1_size = sizeof(desc1);
    size_t desc2_size = sizeof(desc2);

    if (!ParseN2kPGN126998(msg, manufacturer_size, manufacturer, desc1_size, desc1,
                           desc2_size, desc2)) {
        return;
    }
    if (!s_cfg_current.active) {
        return;
    }

    /* Until the YDAP has run the command the field holds what we wrote, or
     * an older answer; only our command followed by something is ours. */
    const char *cmd = s_cfg_current.item.cmd;
    const size_t cmd_len = strlen(cmd);
    trim(desc2);
    if (strncmp(desc2, cmd, cmd_len) != 0 || strlen(desc2) <= cmd_len ||
        desc2[cmd_len] != ' ') {
        return;
    }

    s_cfg_current.active = false;
    cfg_complete(&s_cfg_current.item, AP_CFG_VALUE, desc2);
}

/* A group-function acknowledgement for our command: anything but a clean
 * acknowledge means the YDAP will not run it. */
static void handle_group_function(tNMEA2000 &bus, const tN2kMsg &msg)
{
    if (msg.Destination != bus.GetN2kSource() || msg.DataLen < 6 || msg.Data[0] != 2) {
        return;
    }
    const unsigned long pgn = (unsigned long)msg.Data[1] | ((unsigned long)msg.Data[2] << 8) |
                              ((unsigned long)msg.Data[3] << 16);
    if (pgn != PGN_CONFIG_INFO || !s_cfg_current.active) {
        return;
    }
    const uint8_t pgn_error = msg.Data[4] & 0x0F;
    const uint8_t param_error = (msg.DataLen > 6) ? (msg.Data[6] & 0x0F) : 0;
    if (pgn_error == 0 && param_error == 0) {
        return;
    }

    char reply[AP_CFG_TEXT_LEN];
    snprintf(reply, sizeof(reply), "Refused by autopilot (error %u/%u)",
             (unsigned)pgn_error, (unsigned)param_error);
    s_cfg_current.active = false;
    cfg_complete(&s_cfg_current.item, AP_CFG_FAIL, reply);
}

/* ------------------------------------------------------------------------
 * Discovery
 * ---------------------------------------------------------------------- */

static void forget_autopilot(const char *why)
{
    portENTER_CRITICAL(&s_lock);
    const bool was = s_state.present;
    s_state.present = false;
    s_state.fresh = false;
    s_state.mode = AP_MODE_UNKNOWN;
    s_state.alarm_active = false;
    s_state.alarm_id = 0;
    s_state.alarm_text[0] = '\0';
    s_state.tack_in_progress = false;
    portEXIT_CRITICAL(&s_lock);

    s_ds_mode = AP_MODE_UNKNOWN;
    s_steer_mode = AP_MODE_UNKNOWN;
    if (s_pending.active) {
        s_pending.active = false;
        set_ack(AP_ACK_NO_REPLY);
    }
    cfg_abandon_all();
    s_next_discovery_us = 0;

    if (was) {
        ESP_LOGW(TAG, "Autopilot lost: %s", why);
    }
}

static void handle_address_claim(const tN2kMsg &msg, int64_t now_us)
{
    if (msg.DataLen < 8) {
        return;
    }
    uint64_t name = 0;
    for (int i = 7; i >= 0; i--) {
        name = (name << 8) | msg.Data[i];
    }
    const unsigned manufacturer = (unsigned)((name >> 21) & 0x7FF);
    const unsigned function = (unsigned)((name >> 40) & 0xFF);
    const unsigned dev_class = (unsigned)((name >> 49) & 0x7F);
    const bool is_ydap = (manufacturer == YD_MANUFACTURER_CODE && dev_class == YD_DEVICE_CLASS &&
                          function == YD_DEVICE_FUNCTION);

    portENTER_CRITICAL(&s_lock);
    const bool present = s_state.present;
    const uint8_t address = s_state.address;
    portEXIT_CRITICAL(&s_lock);

    if (!is_ydap) {
        if (present && msg.Source == address) {
            forget_autopilot("another device claimed its address");
        }
        return;
    }
    if (msg.Source > 251) {
        forget_autopilot("it could not claim an address");
        return;
    }
    if (present && msg.Source == address) {
        return;
    }

    portENTER_CRITICAL(&s_lock);
    s_state.present = true;
    s_state.address = msg.Source;
    s_last_seen_us = now_us;
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "YDAP-04 found at address %u (switch bank %d)", (unsigned)msg.Source, AP_BANK);

    /* Which mode its AUTO button engages, so ours does the same. */
    cfg_submit_internal("YD:AUTO");
}

/* ------------------------------------------------------------------------
 * Status
 * ---------------------------------------------------------------------- */

/* Digital switching is the authority on the mode: it is sent the moment the
 * mode changes and has a switch for every mode, HOME included. The steering
 * telemetry fills in what it cannot say (the drive test) and stands in if the
 * switch reports stop. */
static void update_mode(int64_t now_us)
{
    const bool ds_fresh = s_ds_mode != AP_MODE_UNKNOWN && !elapsed_ms(now_us, s_ds_us, AP_FRESH_MS);
    const bool steer_fresh =
        s_steer_mode != AP_MODE_UNKNOWN && !elapsed_ms(now_us, s_steer_us, AP_FRESH_MS);

    ap_mode_t mode;
    if (ds_fresh) {
        mode = s_ds_mode;
        if ((mode == AP_MODE_OTHER || mode == AP_MODE_STANDBY) && steer_fresh &&
            s_steer_mode == AP_MODE_DRIVE_TEST) {
            mode = AP_MODE_DRIVE_TEST;
        }
    } else if (steer_fresh) {
        mode = s_steer_mode;
    } else {
        mode = AP_MODE_UNKNOWN;
    }

    portENTER_CRITICAL(&s_lock);
    const ap_mode_t old = s_state.mode;
    s_state.mode = mode;
    portEXIT_CRITICAL(&s_lock);

    if (mode != old) {
        ESP_LOGI(TAG, "Mode %s", ap_mode_str(mode));
    }
}

static bool cmd_mode_reached(ap_cmd_t cmd, ap_mode_t mode)
{
    switch (cmd) {
    case AP_CMD_STANDBY: return mode == AP_MODE_STANDBY;
    case AP_CMD_AUTO:    return mode == AP_MODE_AUTO || mode == AP_MODE_HEADING_HOLD;
    case AP_CMD_WIND:    return mode == AP_MODE_WIND;
    case AP_CMD_TRACK:   return mode == AP_MODE_TRACK;
    default:             return false;
    }
}

static void handle_binary_status(const tN2kMsg &msg, int64_t now_us)
{
    unsigned char bank = 0;
    tN2kBinaryStatus status = 0;
    if (!ParseN2kPGN127501(msg, bank, status) || bank != AP_BANK) {
        return;
    }

    auto on = [status](uint8_t ch) {
        return N2kGetStatusOnBinaryStatus(status, ch) == N2kOnOff_On;
    };

    ap_mode_t ds;
    if (on(CH_HOME)) {
        ds = AP_MODE_HOME;
    } else if (on(CH_MANUAL)) {
        ds = AP_MODE_MANUAL;
    } else if (on(CH_HEADING_HOLD)) {
        ds = AP_MODE_HEADING_HOLD;
    } else if (on(CH_TRACK)) {
        ds = AP_MODE_TRACK;
    } else if (on(CH_WIND)) {
        ds = AP_MODE_WIND;
    } else if (on(CH_AUTO)) {
        ds = AP_MODE_AUTO;
    } else if (on(CH_STANDBY)) {
        ds = AP_MODE_STANDBY;
    } else {
        ds = AP_MODE_OTHER;
    }
    s_ds_mode = ds;
    s_ds_us = now_us;

    const bool alarm = on(CH_ALARM);
    portENTER_CRITICAL(&s_lock);
    if (alarm && !s_state.alarm_active) {
        s_alarm_since_us = now_us;
        s_alarm_err_asked = false;
    }
    s_state.alarm_active = alarm;
    if (!alarm) {
        s_state.alarm_id = 0;
        s_state.alarm_text[0] = '\0';
    }
    s_state.tack_in_progress = on(CH_TACK);
    portEXIT_CRITICAL(&s_lock);

    update_mode(now_us);

    /* Acknowledgement of the command in flight. A periodic report that lands
     * between our send and the YDAP's reply would be read as the reply; at
     * one every ten seconds against a reply within milliseconds, rare enough
     * to accept. */
    if (!s_pending.active) {
        return;
    }
    const bool ch_on = on(s_pending.channel);
    ap_state_t snap;
    ap_get_state(&snap);

    if (!s_pending.accepted) {
        if (!ch_on) {
            s_pending.active = false;
            set_ack(AP_ACK_REJECTED);
            return;
        }
        s_pending.accepted = true;
        set_ack(AP_ACK_ACCEPTED);
    }
    if (s_pending.is_mode) {
        if (cmd_mode_reached(s_pending.cmd, snap.mode)) {
            s_pending.active = false;
            set_ack(AP_ACK_DONE);
        } else if (!ch_on) {
            s_pending.active = false;
            set_ack(AP_ACK_REJECTED);
        }
    } else if (!ch_on) {
        s_pending.active = false;
        set_ack(AP_ACK_DONE);
    }
}

static ap_mode_t steering_mode_from_raw(unsigned raw)
{
    /* Table 7, field 5. The library's enum stops at 5 and names them for a
     * different use, so the raw value is mapped here. */
    switch (raw) {
    case 0: return AP_MODE_STANDBY;
    case 1: return AP_MODE_DRIVE_TEST;
    case 2: return AP_MODE_MANUAL;
    case 3: return AP_MODE_AUTO;
    case 4: return AP_MODE_HEADING_HOLD;
    case 5: return AP_MODE_TRACK;
    case 6: return AP_MODE_WIND;
    default: return AP_MODE_UNKNOWN;
    }
}

static void handle_heading_track_control(const tN2kMsg &msg, int64_t now_us)
{
    tN2kOnOff rudder_limit_exceeded, off_heading_exceeded, off_track_exceeded, override_;
    tN2kSteeringMode steering_mode;
    tN2kTurnMode turn_mode;
    tN2kHeadingReference heading_ref;
    tN2kRudderDirectionOrder rudder_dir;
    double commanded_rudder, heading_to_steer, track, rudder_limit, off_heading_limit;
    double radius_of_turn, rate_of_turn, off_track_limit, vessel_heading;

    if (!ParseN2kPGN127237(msg, rudder_limit_exceeded, off_heading_exceeded, off_track_exceeded,
                           override_, steering_mode, turn_mode, heading_ref, rudder_dir,
                           commanded_rudder, heading_to_steer, track, rudder_limit,
                           off_heading_limit, radius_of_turn, rate_of_turn, off_track_limit,
                           vessel_heading)) {
        return;
    }

    s_steer_mode = steering_mode_from_raw((unsigned)steering_mode);
    s_steer_us = now_us;

    const float heading = wrap_360(rad_to_deg_or_nan(vessel_heading));
    const float hts = wrap_360(rad_to_deg_or_nan(heading_to_steer));
    const float trk = wrap_360(rad_to_deg_or_nan(track));

    portENTER_CRITICAL(&s_lock);
    s_state.heading_deg = heading;
    s_state.heading_to_steer_deg = hts;
    s_state.track_deg = trk;
    /* Table 7: in WIND mode, Track - Vessel Heading is the target wind
     * angle. */
    s_state.target_wind_deg = (std::isnan(trk) || std::isnan(heading)) ? NAN : wrap_180(trk - heading);
    s_state.commanded_rudder_deg = rad_to_deg_or_nan(commanded_rudder);
    s_state.heading_magnetic = (heading_ref == N2khr_magnetic);
    portEXIT_CRITICAL(&s_lock);

    update_mode(now_us);
}

/* Raymarine PGN 65288 "SeaTalk: Alarm": manufacturer/industry (2 bytes),
 * SID, alarm status, alarm ID, alarm group, priority (2 bytes). */
static void handle_seatalk_alarm(const tN2kMsg &msg, int64_t now_us)
{
    if (msg.DataLen < 5) {
        return;
    }
    const uint8_t status = msg.Data[3];
    const uint8_t id = msg.Data[4];

    portENTER_CRITICAL(&s_lock);
    if (status == 0) {
        if (s_state.alarm_id == id) {
            s_state.alarm_id = 0;
        }
    } else {
        if (!s_state.alarm_active) {
            s_alarm_since_us = now_us;
            s_alarm_err_asked = false;
        }
        s_state.alarm_active = true;
        s_state.alarm_id = id;
        s_state.alarm_text[0] = '\0';
    }
    portEXIT_CRITICAL(&s_lock);
}

/* ------------------------------------------------------------------------
 * Commands
 * ---------------------------------------------------------------------- */

static bool cmd_channel(ap_cmd_t cmd, bool heading_hold, uint8_t *channel, bool *is_mode)
{
    *is_mode = false;
    switch (cmd) {
    case AP_CMD_STANDBY: *channel = CH_STANDBY; *is_mode = true; return true;
    case AP_CMD_AUTO:
        *channel = heading_hold ? CH_HEADING_HOLD : CH_AUTO;
        *is_mode = true;
        return true;
    case AP_CMD_WIND:  *channel = CH_WIND; *is_mode = true; return true;
    case AP_CMD_TRACK: *channel = CH_TRACK; *is_mode = true; return true;
    case AP_CMD_PORT_1:   *channel = CH_MINUS_1; return true;
    case AP_CMD_STBD_1:   *channel = CH_PLUS_1; return true;
    case AP_CMD_PORT_10:  *channel = CH_MINUS_10; return true;
    case AP_CMD_STBD_10:  *channel = CH_PLUS_10; return true;
    case AP_CMD_TACK:     *channel = CH_TACK; return true;
    case AP_CMD_DISMISS_ALARM: *channel = CH_ALARM; return true;
    case AP_CMD_HOME:     *channel = CH_HOME; return true;
    default: return false;
    }
}

static void cmd_tick(tNMEA2000 &bus, int64_t now_us)
{
    /* Time out the command in flight. */
    if (s_pending.active) {
        if (!s_pending.accepted && elapsed_ms(now_us, s_pending.sent_us, AP_CMD_REPLY_MS)) {
            s_pending.active = false;
            set_ack(AP_ACK_NO_REPLY);
        } else if (s_pending.accepted && elapsed_ms(now_us, s_pending.sent_us, AP_CMD_SETTLE_MS)) {
            /* Accepted and never finished: left as accepted, which is all we
             * know. */
            s_pending.active = false;
        }
    }

    portENTER_CRITICAL(&s_lock);
    const bool have = (s_cmd_count > 0);
    ap_cmd_t cmd = AP_CMD_STANDBY;
    if (have) {
        cmd = s_cmd_queue[s_cmd_head];
    }
    const bool heading_hold = s_state.auto_is_heading_hold;
    portEXIT_CRITICAL(&s_lock);
    if (!have) {
        return;
    }

    uint8_t channel = 0;
    bool is_mode = false;
    if (!cmd_channel(cmd, heading_hold, &channel, &is_mode)) {
        portENTER_CRITICAL(&s_lock);
        s_cmd_head = (s_cmd_head + 1) % AP_CMD_QUEUE_LEN;
        s_cmd_count--;
        portEXIT_CRITICAL(&s_lock);
        return;
    }

    /* One switch ON, every other "no action" (3): Section XI. */
    tN2kBinaryStatus bank_status;
    N2kResetBinaryStatus(bank_status);
    N2kSetStatusBinaryOnStatus(bank_status, N2kOnOff_On, channel);
    tN2kMsg msg;
    SetN2kPGN127502(msg, AP_BANK, bank_status);
    const bool sent = bus.SendMsg(msg);

    portENTER_CRITICAL(&s_lock);
    s_cmd_head = (s_cmd_head + 1) % AP_CMD_QUEUE_LEN;
    s_cmd_count--;
    if (s_state.last_cmd == cmd && s_state.last_ack == AP_ACK_QUEUED) {
        s_state.last_ack = sent ? AP_ACK_SENT : AP_ACK_NO_REPLY;
    }
    portEXIT_CRITICAL(&s_lock);

    /* Dropped rather than retried: an engage that went out seconds after the
     * press would surprise whoever is at the helm. */
    if (!sent) {
        return;
    }

    ESP_LOGI(TAG, "Command %d: switch %u ON, bank %d", (int)cmd, (unsigned)channel, AP_BANK);
    s_pending.active = true;
    s_pending.cmd = cmd;
    s_pending.channel = channel;
    s_pending.is_mode = is_mode;
    s_pending.accepted = false;
    s_pending.sent_us = now_us;
}

/* ------------------------------------------------------------------------
 * Bus module
 * ---------------------------------------------------------------------- */

static bool ap_on_msg(tNMEA2000 &bus, const tN2kMsg &msg)
{
    const int64_t now_us = esp_timer_get_time();

    if (msg.PGN == PGN_ADDRESS_CLAIM) {
        handle_address_claim(msg, now_us);
        return false;
    }

    portENTER_CRITICAL(&s_lock);
    const bool present = s_state.present;
    const uint8_t address = s_state.address;
    portEXIT_CRITICAL(&s_lock);

    if (!present || msg.Source != address) {
        /* Something answering on our bank before we know who it is: ask it
         * directly rather than wait for the next broadcast request. */
        if (!present && (msg.PGN == PGN_BINARY_STATUS || msg.PGN == PGN_HEADING_TRACK_CONTROL) &&
            elapsed_ms(now_us, s_last_directed_discovery_us, AP_DIRECTED_DISCOVERY_MS)) {
            s_last_directed_discovery_us = now_us;
            send_iso_request(bus, msg.Source, PGN_ADDRESS_CLAIM);
        }
        return false;
    }

    portENTER_CRITICAL(&s_lock);
    s_last_seen_us = now_us;
    portEXIT_CRITICAL(&s_lock);

    switch (msg.PGN) {
    case PGN_BINARY_STATUS:
        handle_binary_status(msg, now_us);
        break;
    case PGN_HEADING_TRACK_CONTROL:
        handle_heading_track_control(msg, now_us);
        break;
    case PGN_SEATALK_ALARM:
        handle_seatalk_alarm(msg, now_us);
        break;
    case PGN_CONFIG_INFO:
        handle_config_info(msg);
        break;
    case PGN_GROUP_FUNCTION:
        handle_group_function(bus, msg);
        break;
    case PGN_RUDDER:
        /* With YD:PGN 127245 the YDAP repeats the rudder angle with its own
         * angle order. The rudder gauge shows the sensor, not the echo. */
        return true;
    default:
        break;
    }
    return false;
}

/* Off the bus nothing can be sent, and nothing queued may be kept to go out
 * when it comes back. */
static void drop_queued(void)
{
    portENTER_CRITICAL(&s_lock);
    const bool had_cmd = s_cmd_count > 0;
    s_cmd_count = 0;
    s_state.fresh = false;
    if (had_cmd && s_state.last_ack == AP_ACK_QUEUED) {
        s_state.last_ack = AP_ACK_NO_REPLY;
    }
    portEXIT_CRITICAL(&s_lock);
    cfg_abandon_all();
}

static void ap_on_tick(tNMEA2000 &bus, int64_t now_us)
{
    if (!bus_online()) {
        drop_queued();
        return;
    }

    portENTER_CRITICAL(&s_lock);
    const bool present = s_state.present;
    const uint8_t address = s_state.address;
    const int64_t last_seen = s_last_seen_us;
    const bool fresh = present && !elapsed_ms(now_us, last_seen, AP_FRESH_MS);
    s_state.fresh = fresh;
    const bool alarm = s_state.alarm_active;
    const bool alarm_known = s_state.alarm_id != 0 || s_state.alarm_text[0] != '\0';
    portEXIT_CRITICAL(&s_lock);

    if (!present) {
        if (now_us >= s_next_discovery_us) {
            /* Ask every device for its address claim: the YDAP may have
             * claimed long before we started listening. */
            if (send_iso_request(bus, 0xFF, PGN_ADDRESS_CLAIM)) {
                s_next_discovery_us = now_us + (int64_t)AP_DISCOVERY_PERIOD_MS * 1000;
            }
        }
        return;
    }

    if (elapsed_ms(now_us, last_seen, AP_LOST_MS)) {
        forget_autopilot("silent for two minutes");
        return;
    }

    /* Mode sources age out even when nothing new arrives. */
    update_mode(now_us);

    if (alarm && !alarm_known && !s_alarm_err_asked &&
        elapsed_ms(now_us, s_alarm_since_us, AP_ALARM_ERR_DELAY_MS)) {
        s_alarm_err_asked = true;
        s_alarm_err_ticket = cfg_submit_internal("YD:ERR");
    }

    cmd_tick(bus, now_us);
    cfg_tick(bus, now_us, address);
}

static const unsigned long kApTxPgns[] = {PGN_SWITCH_CONTROL, 0};
static const unsigned long kApRxPgns[] = {
    PGN_BINARY_STATUS, PGN_HEADING_TRACK_CONTROL, PGN_SEATALK_ALARM, PGN_CONFIG_INFO, 0,
};

extern const n2k_module_t ap_bus_module = {
    .name = "autopilot",
    .tx_pgns = kApTxPgns,
    .rx_pgns = kApRxPgns,
    .on_msg = ap_on_msg,
    .on_tick = ap_on_tick,
};

/* ------------------------------------------------------------------------
 * Public API (any task)
 * ---------------------------------------------------------------------- */

extern "C" void ap_get_state(ap_state_t *out)
{
    if (out == nullptr) {
        return;
    }
    portENTER_CRITICAL(&s_lock);
    *out = s_state;
    portEXIT_CRITICAL(&s_lock);
}

extern "C" esp_err_t ap_command(ap_cmd_t cmd)
{
    if ((int)cmd < 0 || (int)cmd >= (int)AP_CMD_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    portENTER_CRITICAL(&s_lock);
    if (!s_state.present || (cmd != AP_CMD_STANDBY && !s_state.fresh)) {
        err = ESP_ERR_INVALID_STATE;
    } else if (s_cmd_count >= AP_CMD_QUEUE_LEN) {
        err = ESP_ERR_NO_MEM;
    } else {
        s_cmd_queue[(s_cmd_head + s_cmd_count) % AP_CMD_QUEUE_LEN] = cmd;
        s_cmd_count++;
        s_state.last_cmd = cmd;
        s_state.last_ack = AP_ACK_QUEUED;
        s_state.cmd_seq++;
    }
    portEXIT_CRITICAL(&s_lock);
    return err;
}

extern "C" uint32_t ap_config_submit(const char *command)
{
    if (command == nullptr || command[0] == '\0' || strlen(command) > AP_CFG_MAX_CMD) {
        return 0;
    }
    uint32_t ticket = 0;
    portENTER_CRITICAL(&s_lock);
    if (s_state.present && s_cfg_count < AP_CFG_QUEUE_LEN) {
        ticket = s_next_ticket++;
        if (s_next_ticket == 0) {
            s_next_ticket = 1;
        }
        /* Commands that make the autopilot act go ahead of any settings
         * being read, so a calibration starts when it is asked for, not after
         * the Settings tab has finished loading. */
        const bool urgent = strncmp(command, "YD:AP ", 6) == 0 ||
                            strncmp(command, "YD:LEARN_", 9) == 0;
        cfg_item_t *item;
        if (urgent) {
            s_cfg_head = (s_cfg_head + AP_CFG_QUEUE_LEN - 1) % AP_CFG_QUEUE_LEN;
            item = &s_cfg_queue[s_cfg_head];
        } else {
            item = &s_cfg_queue[(s_cfg_head + s_cfg_count) % AP_CFG_QUEUE_LEN];
        }
        item->ticket = ticket;
        snprintf(item->cmd, sizeof(item->cmd), "%s", command);
        s_cfg_count++;

        cfg_slot_t *slot = &s_cfg_results[ticket % AP_CFG_RESULTS];
        slot->ticket = ticket;
        memset(&slot->result, 0, sizeof(slot->result));
        slot->result.status = AP_CFG_PENDING;
    }
    portEXIT_CRITICAL(&s_lock);
    return ticket;
}

extern "C" bool ap_config_result(uint32_t ticket, ap_cfg_result_t *out)
{
    if (out == nullptr) {
        return false;
    }
    bool found = false;
    portENTER_CRITICAL(&s_lock);
    const cfg_slot_t *slot = (ticket != 0) ? cfg_slot_find(ticket) : nullptr;
    if (slot != nullptr) {
        *out = slot->result;
        found = true;
    }
    portEXIT_CRITICAL(&s_lock);
    if (!found) {
        memset(out, 0, sizeof(*out));
        out->status = AP_CFG_UNKNOWN;
    }
    return found;
}

extern "C" int ap_config_pending(void)
{
    portENTER_CRITICAL(&s_lock);
    const int n = s_cfg_count;
    portEXIT_CRITICAL(&s_lock);
    return n + (s_cfg_current.active ? 1 : 0);
}

extern "C" const char *ap_mode_str(ap_mode_t mode)
{
    switch (mode) {
    case AP_MODE_STANDBY:      return "STANDBY";
    case AP_MODE_AUTO:         return "AUTO";
    case AP_MODE_HEADING_HOLD: return "HDG HOLD";
    case AP_MODE_WIND:         return "WIND";
    case AP_MODE_TRACK:        return "TRACK";
    case AP_MODE_MANUAL:       return "MANUAL";
    case AP_MODE_HOME:         return "HOME";
    case AP_MODE_DRIVE_TEST:   return "DRIVE TEST";
    case AP_MODE_OTHER:        return "BUSY";
    case AP_MODE_UNKNOWN:
    default:                   return "--";
    }
}

extern "C" const char *ap_alarm_str(uint8_t id)
{
    /* Table 1. */
    switch (id) {
    case 22:  return "Battery low";
    case 26:  return "Leeway data lost";
    case 30:  return "Rudder stall";
    case 32:  return "Not calibrated";
    case 40:  return "Rudder wrong direction";
    case 43:  return "COG/SOG lost";
    case 45:  return "Too slow";
    case 46:  return "Compass lost";
    case 51:  return "Wind lost";
    case 52:  return "Speed lost";
    case 58:  return "Track lost";
    case 60:  return "EEPROM failure";
    case 61:  return "Rudder lost";
    case 62:  return "Learn stops failed";
    case 63:  return "Learn rudder failed";
    case 64:  return "Learn vessel failed";
    case 65:  return "Learn compass failed";
    case 69:  return "Off heading";
    case 70:  return "Large XTE";
    case 71:  return "Wind shift";
    case 72:  return "Overcurrent";
    case 115: return "Shallow water";
    default:  return nullptr;
    }
}
