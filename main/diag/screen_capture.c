/*
 * Screen capture over the USB console. See screen_capture.h for the interface
 * and notes/screen-capture.md for the wire format.
 *
 * A capture runs in three steps:
 *
 *   1. lvgl_port_snapshot() copies the panel's frame buffer into PSRAM, holding
 *      the LVGL mutex only for that copy;
 *   2. the copy is compressed with the deflate encoder in the ESP32-S3's ROM
 *      (miniz tdefl), so it costs no flash;
 *   3. the compressed stream goes out as base64 text lines, each with its own
 *      sequence number and CRC, interleaved with the compression rather than
 *      after it, so the compressed image is never held whole.
 *
 * Text, not binary, because the channel is the console: idf.py monitor and any
 * terminal stay usable, and nothing the host does with control characters can
 * mangle the data.
 */
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "miniz.h"

#include "bsp/lvgl_port.h"
#include "screen_capture.h"

static const char *TAG = "fbcap";

#define CAPTURE_COMMAND      "fbcap"
#define PROTOCOL_VERSION     1

/* Default deflate level, when the command names none. The screens are mostly
 * flat colour, so even level 1 shrinks a frame by more than an order of
 * magnitude; higher levels mostly cost time. */
#define DEFAULT_LEVEL        1

/* TX ring for the console. Every line written must fit in it whole -- that is
 * what keeps a line from being split by other console output -- so it has to
 * exceed DATA_LINE_MAX with room to spare. */
#define CONSOLE_TX_BUF_SIZE  4096
#define CONSOLE_RX_BUF_SIZE  256

/* Compressed bytes per data line: 768 is 1024 base64 characters. */
#define CHUNK_BYTES          768
#define DATA_LINE_MAX             (48 + (CHUNK_BYTES / 3) * 4)

/* How long a line may wait for room in the TX ring. The host drains the port
 * continuously while it captures, so running out means it has gone away. */
#define LINE_WRITE_TIMEOUT_MS 1000

#define SNAPSHOT_LOCK_TIMEOUT_MS 2000

/* Compression is CPU-bound and this task's priority is low, but a long run
 * would still starve the idle task and trip the task watchdog, so it yields
 * every few rows. */
#define ROWS_PER_YIELD       16

#define TASK_STACK_SIZE      8192
#define TASK_PRIORITY        1

#define FRAME_W              LVGL_PORT_H_RES
#define FRAME_H              LVGL_PORT_V_RES
#define FRAME_ROW_BYTES      (FRAME_W * sizeof(uint16_t))
#define FRAME_BYTES          (FRAME_ROW_BYTES * FRAME_H)

_Static_assert(DATA_LINE_MAX * 2 < CONSOLE_TX_BUF_SIZE, "a data line must fit in the console TX ring");

/* Collects compressor output into fixed-size chunks and sends each as a line. */
typedef struct {
    uint8_t chunk[CHUNK_BYTES];
    size_t chunk_len;
    uint32_t seq;           /* next chunk's sequence number */
    size_t total;           /* compressed bytes sent so far */
    uint32_t crc;           /* CRC-32 of the whole compressed stream */
    bool failed;            /* a line could not be written; stop */
    char line[DATA_LINE_MAX];
} sender_t;

static sender_t s_sender;   /* one capture at a time, and kept off the task stack */

/* ---- Output ---------------------------------------------------------------- */

static bool write_line(const char *line, size_t len)
{
    return usb_serial_jtag_write_bytes(line, len, pdMS_TO_TICKS(LINE_WRITE_TIMEOUT_MS)) == (int)len;
}

static bool send_text(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static bool send_text(const char *fmt, ...)
{
    char line[160];
    va_list ap;
    va_start(ap, fmt);
    int len = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (len < 0) {
        return false;
    }
    if ((size_t)len >= sizeof(line)) {
        len = sizeof(line) - 1;
        line[len - 1] = '\n';
    }
    return write_line(line, len);
}

static size_t base64_encode(char *out, const uint8_t *in, size_t len)
{
    static const char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char *p = out;
    size_t i = 0;

    for (; i + 3 <= len; i += 3) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        *p++ = alphabet[(v >> 18) & 0x3F];
        *p++ = alphabet[(v >> 12) & 0x3F];
        *p++ = alphabet[(v >> 6) & 0x3F];
        *p++ = alphabet[v & 0x3F];
    }
    if (i < len) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len) {
            v |= (uint32_t)in[i + 1] << 8;
        }
        *p++ = alphabet[(v >> 18) & 0x3F];
        *p++ = alphabet[(v >> 12) & 0x3F];
        *p++ = (i + 1 < len) ? alphabet[(v >> 6) & 0x3F] : '=';
        *p++ = '=';
    }
    return p - out;
}

/* Sends the chunk collected so far as one data line:
 *   @FBCAP D <seq> <crc32 of this chunk, hex> <base64>
 */
static void flush_chunk(sender_t *s)
{
    if (s->chunk_len == 0 || s->failed) {
        return;
    }
    uint32_t chunk_crc = esp_rom_crc32_le(0, s->chunk, s->chunk_len);
    int len = snprintf(s->line, sizeof(s->line), "@FBCAP D %lu %08lx ",
                       (unsigned long)s->seq, (unsigned long)chunk_crc);
    len += base64_encode(s->line + len, s->chunk, s->chunk_len);
    s->line[len++] = '\n';

    if (!write_line(s->line, len)) {
        s->failed = true;
        return;
    }
    s->crc = esp_rom_crc32_le(s->crc, s->chunk, s->chunk_len);
    s->total += s->chunk_len;
    s->seq++;
    s->chunk_len = 0;
}

/* tdefl output callback. Returning false makes tdefl give up with
 * TDEFL_STATUS_PUT_BUF_FAILED. */
static mz_bool on_compressed(const void *buf, int len, void *user)
{
    sender_t *s = user;
    const uint8_t *p = buf;

    while (len > 0 && !s->failed) {
        size_t n = CHUNK_BYTES - s->chunk_len;
        if (n > (size_t)len) {
            n = len;
        }
        memcpy(s->chunk + s->chunk_len, p, n);
        s->chunk_len += n;
        p += n;
        len -= n;
        if (s->chunk_len == CHUNK_BYTES) {
            flush_chunk(s);
        }
    }
    return !s->failed;
}

/* ---- Log suppression --------------------------------------------------------
 *
 * A log line in the middle of the transfer would not corrupt it -- each data
 * line goes into the TX ring whole, and the host picks lines out by their
 * prefix -- but the logs would be lost to the capture tool anyway, and they
 * compete with it for the TX ring. So logging is muted while a capture runs,
 * and the number of writes dropped is reported afterwards. */

static volatile uint32_t s_logs_dropped;

static int drop_log(const char *fmt, va_list ap)
{
    (void)fmt;
    (void)ap;
    s_logs_dropped++;
    return 0;
}

/* ---- Capture --------------------------------------------------------------- */

/* Maps a 1-9 level onto tdefl flags the way miniz's own
 * tdefl_create_comp_flags_from_zip_params() does (absent from the ROM build). */
static int deflate_flags(int level)
{
    static const uint16_t probes[10] = { 0, 1, 6, 32, 16, 32, 128, 256, 512, 768 };
    int flags = TDEFL_WRITE_ZLIB_HEADER | probes[level];
    if (level <= 3) {
        flags |= TDEFL_GREEDY_PARSING_FLAG;
    }
    return flags;
}

static void capture(int level)
{
    const int64_t t_start = esp_timer_get_time();
    uint16_t *frame = heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM);
    tdefl_compressor *comp = heap_caps_malloc(sizeof(*comp), MALLOC_CAP_SPIRAM);

    if (frame == NULL || comp == NULL) {
        send_text("@FBCAP ERR out of memory: need %u KB of PSRAM\n",
                  (unsigned)((FRAME_BYTES + sizeof(*comp)) / 1024));
        goto out;
    }

    esp_err_t err = lvgl_port_snapshot(frame, FRAME_BYTES, SNAPSHOT_LOCK_TIMEOUT_MS);
    if (err != ESP_OK) {
        send_text("@FBCAP ERR snapshot failed: %s\n", esp_err_to_name(err));
        goto out;
    }
    const int64_t t_snapshot = esp_timer_get_time();

    s_logs_dropped = 0;
    vprintf_like_t saved_log = esp_log_set_vprintf(drop_log);
    fflush(stdout);

    sender_t *s = &s_sender;
    memset(s, 0, offsetof(sender_t, line));

    bool ok = send_text("@FBCAP BEGIN v=%d w=%d h=%d fmt=rgb565le enc=zlib level=%d\n",
                        PROTOCOL_VERSION, FRAME_W, FRAME_H, level);

    tdefl_status st = ok ? tdefl_init(comp, on_compressed, s, deflate_flags(level))
                         : TDEFL_STATUS_BAD_PARAM;
    const uint8_t *row = (const uint8_t *)frame;
    for (int y = 0; y < FRAME_H && st == TDEFL_STATUS_OKAY; y++, row += FRAME_ROW_BYTES) {
        const bool last = (y == FRAME_H - 1);
        st = tdefl_compress_buffer(comp, row, FRAME_ROW_BYTES, last ? TDEFL_FINISH : TDEFL_NO_FLUSH);
        if ((y % ROWS_PER_YIELD) == ROWS_PER_YIELD - 1) {
            vTaskDelay(1);
        }
    }
    flush_chunk(s);
    const int64_t t_end = esp_timer_get_time();

    const int snapshot_ms = (int)((t_snapshot - t_start) / 1000);
    const int send_ms = (int)((t_end - t_snapshot) / 1000);
    const bool console_failed = !ok || s->failed;
    const bool done = !console_failed && st == TDEFL_STATUS_DONE;
    if (done) {
        send_text("@FBCAP END raw=%u comp=%u chunks=%lu crc=%08lx snap_ms=%d send_ms=%d\n",
                  (unsigned)FRAME_BYTES, (unsigned)s->total, (unsigned long)s->seq,
                  (unsigned long)s->crc, snapshot_ms, send_ms);
    } else if (!console_failed) {
        /* Not reported if the console itself failed: nothing would arrive. */
        send_text("@FBCAP ERR compression failed: tdefl status %d\n", (int)st);
    }

    esp_log_set_vprintf(saved_log);

    if (done) {
        ESP_LOGI(TAG, "Captured %u -> %u bytes (level %d) in %d + %d ms; %lu log writes dropped meanwhile",
                 (unsigned)FRAME_BYTES, (unsigned)s->total, level, snapshot_ms, send_ms,
                 (unsigned long)s_logs_dropped);
    } else {
        ESP_LOGW(TAG, "Capture abandoned (%s, tdefl status %d)",
                 console_failed ? "console write timed out" : "compression failed", (int)st);
    }

out:
    heap_caps_free(comp);
    heap_caps_free(frame);
}

/* ---- Command input --------------------------------------------------------- */

static screen_capture_command_cb_t s_command_handler;

void screen_capture_set_command_handler(screen_capture_command_cb_t handler)
{
    s_command_handler = handler;
}

/* Anything that is not a capture command: offered to the installed handler,
 * otherwise ignored as someone typing into the monitor. */
static void handle_other(const char *line)
{
    if (s_command_handler == NULL || *line == '\0') {
        return;
    }
    char reply[112] = "";
    const int result = s_command_handler(line, reply, sizeof(reply));
    if (result > 0) {
        send_text("@FBCAP OK %s\n", reply);
    } else if (result < 0) {
        send_text("@FBCAP ERR %s\n", reply[0] ? reply : "command failed");
    } else {
        send_text("@FBCAP ERR unknown command: %s\n", line);
    }
}

static void handle_line(char *line)
{
    /* Trim surrounding blanks: terminals differ in what they send. */
    while (*line == ' ' || *line == '\t') {
        line++;
    }
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }

    const size_t cmd_len = strlen(CAPTURE_COMMAND);

    /* "fbcap?": a cheap way for the host to find which port is a board that
     * can capture, when several are plugged in. */
    if (strncmp(line, CAPTURE_COMMAND, cmd_len) == 0 && strcmp(line + cmd_len, "?") == 0) {
        send_text("@FBCAP READY v=%d w=%d h=%d\n", PROTOCOL_VERSION, FRAME_W, FRAME_H);
        return;
    }

    if (strncmp(line, CAPTURE_COMMAND, cmd_len) != 0 ||
        (line[cmd_len] != '\0' && line[cmd_len] != ' ')) {
        handle_other(line);
        return;
    }

    int level = DEFAULT_LEVEL;
    const char *arg = line + cmd_len;
    while (*arg == ' ') {
        arg++;
    }
    if (*arg != '\0') {
        char *end;
        long v = strtol(arg, &end, 10);
        if (*end != '\0' || v < 1 || v > 9) {
            send_text("@FBCAP ERR bad level '%s': expected 1-9\n", arg);
            return;
        }
        level = (int)v;
    }

    capture(level);
}

static void capture_task(void *arg)
{
    (void)arg;
    char line[96];
    size_t len = 0;
    bool overflow = false;

    for (;;) {
        uint8_t buf[16];
        int n = usb_serial_jtag_read_bytes(buf, sizeof(buf), portMAX_DELAY);
        for (int i = 0; i < n; i++) {
            const char c = (char)buf[i];
            if (c == '\r' || c == '\n') {
                if (len > 0 && !overflow) {
                    line[len] = '\0';
                    handle_line(line);
                }
                len = 0;
                overflow = false;
            } else if (len < sizeof(line) - 1) {
                line[len++] = c;
            } else {
                overflow = true;    /* too long to be a command; drop it whole */
            }
        }
    }
}

esp_err_t screen_capture_start(void)
{
    if (usb_serial_jtag_is_driver_installed()) {
        /* Its TX ring may be too small for a data line, and there is no way to
         * ask; refusing is better than captures that fail every time. */
        ESP_LOGE(TAG, "USB Serial/JTAG driver already installed elsewhere; screen capture disabled");
        return ESP_ERR_INVALID_STATE;
    }

    usb_serial_jtag_driver_config_t cfg = {
        .tx_buffer_size = CONSOLE_TX_BUF_SIZE,
        .rx_buffer_size = CONSOLE_RX_BUF_SIZE,
    };
    esp_err_t err = usb_serial_jtag_driver_install(&cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Cannot install the USB Serial/JTAG driver: %s", esp_err_to_name(err));
        return err;
    }
    /* Console output now goes through the driver too, so it and the capture
     * share one TX ring instead of racing for the hardware FIFO. */
    usb_serial_jtag_vfs_use_driver();

    if (xTaskCreate(capture_task, "fbcap", TASK_STACK_SIZE, NULL, TASK_PRIORITY, NULL) != pdPASS) {
        ESP_LOGE(TAG, "Cannot create the screen capture task");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "Screen capture ready: send \"%s\" on the console", CAPTURE_COMMAND);
    return ESP_OK;
}
