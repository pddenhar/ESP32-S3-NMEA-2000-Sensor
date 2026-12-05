#include "n2k_bridge.h"

#include <cmath>

#include "NMEA2000_esp32.h"
#include "N2kMessages.h"

#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "n2k_module.h"

extern "C" {
#include "n2k_channels.h"
}

#if CONFIG_APP_AUTOPILOT
#include "ap_bus.h"
#endif

static const char *TAG = "n2k";

/* CAN pins, per board (menuconfig, "NMEA 2000 Device"). */
#define N2K_CAN_TX_GPIO ((gpio_num_t)CONFIG_N2K_CAN_TX_GPIO)
#define N2K_CAN_RX_GPIO ((gpio_num_t)CONFIG_N2K_CAN_RX_GPIO)

/* What this build listens for. Received values exist to be displayed, so a
 * headless build decodes nothing; and a channel measured here is never taken
 * from the bus. */
#define N2K_RX_DISPLAY_DATA CONFIG_APP_DISPLAY
#define N2K_RX_RUDDER (CONFIG_APP_DISPLAY && !CONFIG_N2K_RUDDER_LOCAL)

/* Instance transmitted when the rudder is local, listened for otherwise. */
#define N2K_RUDDER_INSTANCE CONFIG_N2K_RUDDER_INSTANCE

#if CONFIG_N2K_RUDDER_LOCAL
#define N2K_RUDDER_SOURCE_STR "measured locally"
#else
#define N2K_RUDDER_SOURCE_STR "received from bus"
#endif

/* Which engine's parameters to display. 0 is a single or port engine. */
#define N2K_ENGINE_INSTANCE 0

/* PGN 127245 is normally transmitted at 10 Hz. */
#define N2K_RUDDER_PERIOD_MS 100

/* How often the controller is polled for its error state. The state changes
 * over several frame times, so there is nothing to gain from polling faster,
 * and each poll takes the driver's mutex. */
#define N2K_STATUS_PERIOD_MS 200

/* How long a bad bus state is held before a better one is believed. Long
 * enough to cover a bus-off recovery cycle, short enough that plugging the
 * drop cable back in shows up while the hand is still on the connector. */
#define N2K_STATUS_HOLD_MS 3000

/* The stack has to be serviced far more often than the transmit period so
 * address claims and ISO requests are answered promptly. */
#define N2K_SERVICE_PERIOD_MS 5

/* A bus module's work (string handling for the autopilot's configuration
 * commands, a few tN2kMsg on the stack) runs in this task too. */
#if CONFIG_APP_AUTOPILOT
#define N2K_TASK_STACK_SIZE 6144
#else
#define N2K_TASK_STACK_SIZE 4096
#endif
#define N2K_TASK_PRIORITY 4
/* Core 0: the LVGL port task is pinned to core 1 (CONFIG_LVGL_PORT_TASK_CORE). */
#define N2K_TASK_CORE 0

/* NMEA 2000 device identity, chosen per build in menuconfig ("NMEA 2000
 * Device"): a display that shows bus data, or a rudder sensor that publishes
 * PGN 127245.
 *
 * TODO: verify the class/function pairs against the NMEA 2000 "class & function
 * codes" document. 120/130 (Display/Display) and 40/155 (Steering and Control
 * Surfaces/Rudder) are the widely used pairings, but the library ships only a
 * link to the PDF, not the table itself.
 *
 * The manufacturer code is the one the library's own examples use for devices
 * without a registered code. A shipping product needs a real code issued by the
 * NMEA -- this value is fine on a test bench and not fine on a customer's boat. */
#define N2K_DEVICE_CLASS CONFIG_N2K_DEVICE_CLASS
#define N2K_DEVICE_FUNCTION CONFIG_N2K_DEVICE_FUNCTION
#define N2K_MODEL_ID CONFIG_N2K_MODEL_ID
#define N2K_MANUFACTURER_CODE 2046
#define N2K_PRODUCT_CODE 100
#define N2K_PREFERRED_ADDRESS 25

/* Declaring what we transmit and receive lets other devices discover this
 * node's interface without having to observe traffic. A PGN is in one list or
 * the other depending on whether this build measures it or reads it from the
 * bus; each list ends in 0. */
static const unsigned long kTransmitMessages[] = {
#if CONFIG_N2K_RUDDER_LOCAL
    127245UL,
#endif
    0,
};
static const unsigned long kReceiveMessages[] = {
#if N2K_RX_RUDDER
    127245UL,
#endif
#if N2K_RX_DISPLAY_DATA
    127250UL,
    127488UL,
    127489UL,
#endif
    0,
};

/* Optional features that talk to other devices (see n2k_module.h). Each is
 * one line here and nothing else in this file; ends in NULL. */
static const n2k_module_t *const kModules[] = {
#if CONFIG_APP_AUTOPILOT
    &ap_bus_module,
#endif
    nullptr,
};

/* The library keeps one extra transmit and one extra receive list per device,
 * so the bridge's own lists and every module's are merged into these at
 * start. Sized generously: overflowing only drops a PGN from the advertised
 * list, which is logged, and does not stop it being sent or received. */
#define N2K_MAX_LISTED_PGNS 24
static unsigned long s_tx_pgns[N2K_MAX_LISTED_PGNS + 1];
static unsigned long s_rx_pgns[N2K_MAX_LISTED_PGNS + 1];

/* The library keeps the address-claim state protected, since it is only
 * meaningful to the code servicing the stack. This node does service the stack,
 * so it exposes the one query it needs rather than guessing from the source
 * address (which has a valid-looking value throughout the claim). */
class tN2kBridgeDevice : public tNMEA2000_esp32 {
public:
    using tNMEA2000_esp32::tNMEA2000_esp32;

    /* Mutates claim state on timeout, so it must only be called from the task
     * that calls ParseMessages(). */
    bool AddressClaimInProgress() { return IsAddressClaimStarted(0); }
};

static tN2kBridgeDevice s_nmea2000(N2K_CAN_TX_GPIO, N2K_CAN_RX_GPIO);
static volatile bool s_running = false;
static char s_serial[16];

/* Shared with the UI task. Written only by the N2K task; the spinlock keeps a
 * reader from seeing half of an update. Decoded values go to n2k_channels
 * instead; what is left here is the bus's own state. */
static portMUX_TYPE s_state_lock = portMUX_INITIALIZER_UNLOCKED;
static n2k_bridge_status_t s_status;

/* A NAME that collides with another node's breaks address claiming, so the
 * unique number is derived from the factory MAC rather than hardcoded. */
static unsigned long unique_number_from_mac(void)
{
    uint8_t mac[6] = {0};
    if (esp_efuse_mac_get_default(mac) != ESP_OK) {
        return 1;
    }
    /* The NAME field is 21 bits wide. */
    unsigned long id = ((unsigned long)mac[3] << 16) | ((unsigned long)mac[4] << 8) | mac[5];
    return id & 0x1FFFFFUL;
}

/* The handlers below are called from ParseMessages(), in the N2K task. */

#if N2K_RX_RUDDER
static void handle_rudder(const tN2kMsg &msg)
{
    double position_rad = N2kDoubleNA;
    unsigned char instance = 0;
    tN2kRudderDirectionOrder order = N2kRDO_NoDirectionOrder;
    double angle_order_rad = N2kDoubleNA;

    if (!ParseN2kRudder(msg, position_rad, instance, order, angle_order_rad)) {
        return;
    }

    /* An autopilot can send its commanded angle in the same PGN with the
     * position marked not available; only a measured position is shown. A
     * not-available position from a sensor is likewise normal traffic -- the
     * reading goes stale and the gauge blanks. */
    if (instance != N2K_RUDDER_INSTANCE || N2kIsNA(position_rad)) {
        return;
    }

    /* Converted with no change of sign, matching what this firmware sends when
     * it is the sensor: negative is port. A sensor that disagrees shows here
     * as a gauge that moves the wrong way. */
    n2k_reading_t reading = {};
    reading.valid = true;
    reading.value = (float)RadToDeg(position_rad);
    reading.source_address = msg.Source;
    reading.timestamp_us = esp_timer_get_time();
    n2k_channels_publish(N2K_CH_RUDDER, &reading);
}
#endif

#if N2K_RX_DISPLAY_DATA
static void handle_heading(const tN2kMsg &msg)
{
    unsigned char sid = 0;
    double heading_rad = N2kDoubleNA;
    double deviation_rad = N2kDoubleNA;
    double variation_rad = N2kDoubleNA;
    tN2kHeadingReference ref = N2khr_Unavailable;

    if (!ParseN2kHeading(msg, sid, heading_rad, deviation_rad, variation_rad, ref)) {
        return;
    }

    /* A compass that is powered but not yet settled sends the PGN with the
     * heading marked not available, and some send it with the reference field
     * unset. Neither is something to display, but both are normal traffic --
     * the reading simply goes stale and the gauge blanks. */
    if (N2kIsNA(heading_rad) || (ref != N2khr_true && ref != N2khr_magnetic)) {
        return;
    }

    double heading_deg = RadToDeg(heading_rad);
    /* Wrapped rather than clamped: a sender is free to use a full-circle value
     * just outside 0..2pi, and a heading is modular anyway. */
    heading_deg = std::fmod(heading_deg, 360.0);
    if (heading_deg < 0.0) {
        heading_deg += 360.0;
    }

    /* Publishing, rather than storing, is what applies the shared rules: which
     * sender owns the channel when several send the same PGN, and how long the
     * value stays good. */
    n2k_reading_t reading = {};
    reading.valid = true;
    reading.value = (float)heading_deg;
    reading.qualifier = (ref == N2khr_magnetic) ? N2K_HEADING_REF_MAGNETIC : N2K_HEADING_REF_TRUE;
    reading.source_address = msg.Source;
    reading.timestamp_us = esp_timer_get_time();
    n2k_channels_publish(N2K_CH_HEADING, &reading);
}

/* PGN 127488 also carries boost pressure and tilt/trim; only what the panel
 * draws is decoded, and the rest can be added a channel at a time. */
static void handle_engine_rapid(const tN2kMsg &msg)
{
    unsigned char instance = 0;
    double speed_rpm = N2kDoubleNA;
    double boost_pressure_pa = N2kDoubleNA;
    int8_t tilt_trim = 0;

    if (!ParseN2kEngineParamRapid(msg, instance, speed_rpm, boost_pressure_pa, tilt_trim)) {
        return;
    }
    if (instance != N2K_ENGINE_INSTANCE || N2kIsNA(speed_rpm)) {
        return;
    }

    n2k_reading_t reading = {};
    reading.valid = true;
    reading.value = (float)speed_rpm;
    reading.source_address = msg.Source;
    reading.timestamp_us = esp_timer_get_time();
    n2k_channels_publish(N2K_CH_ENGINE_SPEED, &reading);
}

/* One message, several channels: PGN 127489 carries a dozen engine readings and
 * each one the panel can draw is published separately, so a gauge blanks on its
 * own if its field is absent while the others keep updating. */
static void handle_engine_dynamic(const tN2kMsg &msg)
{
    unsigned char instance = 0;
    double oil_pressure_pa = N2kDoubleNA;
    double oil_temp_k = N2kDoubleNA;
    double coolant_temp_k = N2kDoubleNA;
    double alternator_v = N2kDoubleNA;
    double fuel_rate = N2kDoubleNA;
    double engine_hours = N2kDoubleNA;
    double coolant_pressure_pa = N2kDoubleNA;
    double fuel_pressure_pa = N2kDoubleNA;
    int8_t load_pct = 0;
    int8_t torque_pct = 0;

    if (!ParseN2kEngineDynamicParam(msg, instance, oil_pressure_pa, oil_temp_k,
                                    coolant_temp_k, alternator_v, fuel_rate, engine_hours,
                                    coolant_pressure_pa, fuel_pressure_pa, load_pct,
                                    torque_pct)) {
        return;
    }

    /* A twin-screw boat sends this PGN once per engine, and both can come from
     * the same ECU -- so the source address does not separate them and the
     * channel would show whichever arrived last. Only the configured engine is
     * decoded until there is a gauge that says which engine it is showing. */
    if (instance != N2K_ENGINE_INSTANCE) {
        return;
    }

    const int64_t now_us = esp_timer_get_time();

    n2k_reading_t reading = {};
    reading.valid = true;
    reading.source_address = msg.Source;
    reading.timestamp_us = now_us;

    if (!N2kIsNA(coolant_temp_k)) {
        reading.value = n2k_temp_from_kelvin(coolant_temp_k);
        n2k_channels_publish(N2K_CH_ENGINE_TEMP, &reading);
    }

    if (!N2kIsNA(oil_pressure_pa)) {
        reading.value = n2k_pressure_from_pascal(oil_pressure_pa);
        n2k_channels_publish(N2K_CH_ENGINE_OIL_PRESSURE, &reading);
    }
}
#endif /* N2K_RX_DISPLAY_DATA */

static void n2k_msg_handler(const tN2kMsg &msg)
{
    /* Every decoded message counts as proof of life on the bus, including the
     * address claims and heartbeats of devices whose data we ignore. */
    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_state_lock);
    s_status.rx_msg_count++;
    s_status.last_rx_us = now_us;
    portEXIT_CRITICAL(&s_state_lock);

    bool consumed = false;
    for (size_t i = 0; kModules[i] != nullptr; i++) {
        if (kModules[i]->on_msg != nullptr && kModules[i]->on_msg(s_nmea2000, msg)) {
            consumed = true;
        }
    }
    if (consumed) {
        return;
    }

    switch (msg.PGN) {
#if N2K_RX_RUDDER
    case 127245UL:
        handle_rudder(msg);
        break;
#endif
#if N2K_RX_DISPLAY_DATA
    case 127250UL:
        handle_heading(msg);
        break;
    case 127488UL:
        handle_engine_rapid(msg);
        break;
    case 127489UL:
        handle_engine_dynamic(msg);
        break;
#endif
    default:
        break;
    }
}

/* Runs in the N2K task: AddressClaimInProgress() touches stack state. */
static void status_update(void)
{
    tN2kBridgeDevice::BusHealth health;
    const bool have_health = s_nmea2000.GetBusHealth(health);
    /* Asked before the state is decided so the claim timer keeps being
     * serviced even while the bus is faulty. */
    const bool claiming = s_nmea2000.AddressClaimInProgress();

    n2k_bus_state_t state;
    if (!s_running || !have_health) {
        state = N2K_BUS_STOPPED;
    } else if (health.bus_off || health.error_state == TWAI_ERROR_BUS_OFF) {
        state = N2K_BUS_OFF;
    } else if (health.error_state == TWAI_ERROR_PASSIVE) {
        /* Error-passive with a transmitting node almost always means nothing is
         * acknowledging our frames: no other device, or a wiring/termination
         * fault. Error-warning is left alone, since a busy bus touches it
         * transiently. */
        state = N2K_BUS_ERROR;
    } else if (claiming) {
        state = N2K_BUS_CLAIMING;
    } else {
        state = N2K_BUS_ONLINE;
    }

    /* A disconnected bus does not settle on one state: the controller reaches
     * bus-off, recovers, comes back error-active with the counters cleared, and
     * climbs out again within a second or two. Reporting each step verbatim
     * makes the indicator flicker between three readings while the fault is
     * unchanged, so a fault is held briefly and a recovery has to outlast it.
     * The enum is ordered worst-first, which is what makes the comparison work.
     *
     * Only faults are held. Claiming an address is a one-off startup step that
     * finishes in about a quarter of a second and never oscillates, so holding
     * it would just mean the panel reported "claiming" for three seconds after
     * the device was already online. */
    static n2k_bus_state_t held_state = N2K_BUS_ONLINE;
    static int64_t hold_until_us = 0;

    const int64_t now_us = esp_timer_get_time();
    if (state <= held_state || now_us >= hold_until_us) {
        held_state = state;
        hold_until_us = (state <= N2K_BUS_ERROR)
                            ? now_us + (int64_t)N2K_STATUS_HOLD_MS * 1000
                            : 0;
    } else {
        state = held_state;
    }

    const uint8_t address = s_nmea2000.GetN2kSource();

    n2k_bridge_status_t published;
    portENTER_CRITICAL(&s_state_lock);
    s_status.state = state;
    s_status.address = address;
    s_status.tx_error_count = health.tx_error_count;
    s_status.rx_error_count = health.rx_error_count;
    published = s_status;
    portEXIT_CRITICAL(&s_state_lock);

    static n2k_bus_state_t logged_state = N2K_BUS_STOPPED;
    static bool logged_once = false;
    if (!logged_once || published.state != logged_state) {
        logged_once = true;
        logged_state = published.state;
        ESP_LOGI(TAG, "Bus %s: address %u, TEC %u, REC %u, %lu messages received",
                 n2k_bus_state_str(published.state), (unsigned)published.address,
                 (unsigned)published.tx_error_count, (unsigned)published.rx_error_count,
                 (unsigned long)published.rx_msg_count);
    }
}

/* --------------------------------------------------------------------------
 * Transmitted PGNs: one per locally measured channel in this build
 * ------------------------------------------------------------------------ */

#if CONFIG_N2K_RUDDER_LOCAL
static void send_rudder(void)
{
    /* Read through the channel rather than the sensor directly, so what goes
     * on the wire and what appears on the gauge are the same value from the
     * same conversion. */
    n2k_reading_t reading;
    /* N2kDoubleNA is NMEA 2000's "not available". Sending it keeps the PGN
     * cadence steady while telling listeners the reading is absent, which is
     * what makes a display blank the field instead of showing a rudder that
     * looks centred. */
    double position_rad = N2kDoubleNA;
    if (n2k_channels_read(N2K_CH_RUDDER, &reading) == ESP_OK && reading.valid) {
        position_rad = DegToRad(reading.value);
    }

    tN2kMsg msg;
    SetN2kRudder(msg, position_rad, N2K_RUDDER_INSTANCE);
    s_nmea2000.SendMsg(msg);
}
#endif

typedef struct {
    void (*send)(void);
    uint32_t period_ms;
} n2k_transmitter_t;

/* Ends with a NULL entry, which also keeps the array non-empty in a build
 * that measures nothing locally. Loops stop at it rather than at a count, so
 * an empty table needs no special case. */
static const n2k_transmitter_t kTransmitters[] = {
#if CONFIG_N2K_RUDDER_LOCAL
    {send_rudder, N2K_RUDDER_PERIOD_MS},
#endif
    {nullptr, 0},
};

static void n2k_task(void *arg)
{
    (void)arg;

    TickType_t last_status = xTaskGetTickCount();
    TickType_t last_send[sizeof(kTransmitters) / sizeof(kTransmitters[0])];
    for (size_t i = 0; kTransmitters[i].send != nullptr; i++) {
        last_send[i] = last_status;
    }

    for (;;) {
        /* Runs address claiming and answers ISO requests. Must be called often. */
        s_nmea2000.ParseMessages();

        if ((xTaskGetTickCount() - last_status) >= pdMS_TO_TICKS(N2K_STATUS_PERIOD_MS)) {
            last_status = xTaskGetTickCount();
            status_update();
        }

        for (size_t i = 0; kTransmitters[i].send != nullptr; i++) {
            const TickType_t period = pdMS_TO_TICKS(kTransmitters[i].period_ms);
            if ((xTaskGetTickCount() - last_send[i]) < period) {
                continue;
            }
            /* Advance by exactly one period so the cadence does not drift with
             * the service loop. If the task was starved for longer than that,
             * resynchronise instead of catching up: the missed messages carry
             * values that are already stale, and sending them back to back at
             * the service rate would put a burst on the bus in place of a
             * steady rate. */
            const TickType_t now = xTaskGetTickCount();
            last_send[i] += period;
            if ((now - last_send[i]) >= period) {
                last_send[i] = now;
            }
            kTransmitters[i].send();
        }

        const int64_t now_us = esp_timer_get_time();
        for (size_t i = 0; kModules[i] != nullptr; i++) {
            if (kModules[i]->on_tick != nullptr) {
                kModules[i]->on_tick(s_nmea2000, now_us);
            }
        }

        vTaskDelay(pdMS_TO_TICKS(N2K_SERVICE_PERIOD_MS));
    }
}

/* Appends one 0-terminated list to another, skipping duplicates. */
static size_t pgn_list_append(unsigned long *dst, size_t count, const unsigned long *src)
{
    for (size_t i = 0; src != nullptr && src[i] != 0; i++) {
        bool seen = false;
        for (size_t j = 0; j < count; j++) {
            if (dst[j] == src[i]) {
                seen = true;
                break;
            }
        }
        if (seen) {
            continue;
        }
        if (count >= N2K_MAX_LISTED_PGNS) {
            ESP_LOGW(TAG, "PGN list full; %lu not advertised", src[i]);
            continue;
        }
        dst[count++] = src[i];
    }
    dst[count] = 0;
    return count;
}

/* The bridge's own list followed by every module's, into @p dst. */
static const unsigned long *merge_pgn_lists(unsigned long *dst, const unsigned long *own, bool tx)
{
    size_t count = pgn_list_append(dst, 0, own);
    for (size_t i = 0; kModules[i] != nullptr; i++) {
        count = pgn_list_append(dst, count, tx ? kModules[i]->tx_pgns : kModules[i]->rx_pgns);
    }
    return dst;
}

extern "C" esp_err_t n2k_bridge_start(void)
{
    if (s_running) {
        return ESP_ERR_INVALID_STATE;
    }

    const unsigned long unique_number = unique_number_from_mac();
    snprintf(s_serial, sizeof(s_serial), "%lu", unique_number);

    s_nmea2000.SetProductInformation(s_serial,
                                     N2K_PRODUCT_CODE,
                                     N2K_MODEL_ID,
                                     "1.0.0",
                                     "1.0.0");
    s_nmea2000.SetDeviceInformation(unique_number,
                                    N2K_DEVICE_FUNCTION,
                                    N2K_DEVICE_CLASS,
                                    N2K_MANUFACTURER_CODE);

    /* N2km_NodeOnly: this device claims an address and transmits, but does not
     * forward received traffic anywhere. Forwarding is disabled explicitly
     * because the library defaults to echoing to a stream we do not set up. */
    s_nmea2000.SetMode(tNMEA2000::N2km_NodeOnly, N2K_PREFERRED_ADDRESS);
    s_nmea2000.EnableForward(false);
    s_nmea2000.ExtendTransmitMessages(merge_pgn_lists(s_tx_pgns, kTransmitMessages, true));
    s_nmea2000.ExtendReceiveMessages(merge_pgn_lists(s_rx_pgns, kReceiveMessages, false));

    /* Node-only mode does not forward traffic anywhere, but received messages
     * still reach this handler -- that is how the bus data shown on screen and
     * the proof-of-life for the status indicator arrive. */
    s_nmea2000.SetMsgHandler(n2k_msg_handler);

    if (!s_nmea2000.Open()) {
        ESP_LOGE(TAG, "Failed to open CAN port on TX=GPIO%d RX=GPIO%d",
                 (int)N2K_CAN_TX_GPIO, (int)N2K_CAN_RX_GPIO);
        return ESP_FAIL;
    }

    /* Set before the task exists: its first status_update() reads this, and a
     * task that started promptly would otherwise report the bus as stopped. */
    s_running = true;

    if (xTaskCreatePinnedToCore(n2k_task, "n2k", N2K_TASK_STACK_SIZE, nullptr,
                                N2K_TASK_PRIORITY, nullptr, N2K_TASK_CORE) != pdPASS) {
        /* The CAN port stays open: the library exposes no way to close it, and
         * a controller that is up but unserviced is harmless -- it acknowledges
         * frames and nothing else. Failing here means the system is out of
         * memory, so there is nothing useful to retry with either. */
        ESP_LOGE(TAG, "Failed to create NMEA 2000 task; CAN port left open and unserviced");
        s_running = false;
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "NMEA 2000 started: TX=GPIO%d RX=GPIO%d, unique number %lu, \"%s\" (class %d, function %d), rudder %s",
             (int)N2K_CAN_TX_GPIO, (int)N2K_CAN_RX_GPIO, unique_number, N2K_MODEL_ID,
             N2K_DEVICE_CLASS, N2K_DEVICE_FUNCTION,
             N2K_RUDDER_SOURCE_STR);
    return ESP_OK;
}

extern "C" bool n2k_bridge_is_running(void)
{
    return s_running;
}

extern "C" void n2k_bridge_get_status(n2k_bridge_status_t *out)
{
    if (out == nullptr) {
        return;
    }

    portENTER_CRITICAL(&s_state_lock);
    *out = s_status;
    portEXIT_CRITICAL(&s_state_lock);
}

extern "C" const char *n2k_bus_state_str(n2k_bus_state_t state)
{
    switch (state) {
    case N2K_BUS_STOPPED:  return "stopped";
    case N2K_BUS_OFF:      return "bus off";
    case N2K_BUS_ERROR:    return "no response";
    case N2K_BUS_CLAIMING: return "claiming";
    case N2K_BUS_ONLINE:   return "online";
    }
    return "unknown";
}
