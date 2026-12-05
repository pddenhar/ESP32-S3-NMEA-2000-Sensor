
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"
#include "n2k/n2k_bridge.h"

#if CONFIG_APP_DISPLAY
#include "bsp/lvgl_port.h"
#include "bsp/board.h"
#include "ui/ui_main.h"
#endif

#if CONFIG_SCREEN_CAPTURE
#include "diag/screen_capture.h"
#endif

#if CONFIG_N2K_RUDDER_LOCAL
#include "sensors/rudder_sensor.h"
#endif

/* A device with no display shows nothing, so it is only useful if it measures
 * something to put on the bus. */
#if !CONFIG_APP_DISPLAY && !CONFIG_N2K_RUDDER_LOCAL
#error "Headless build with no local sensors: enable CONFIG_APP_DISPLAY or a local sensor"
#endif

static const char *TAG = "main";

/* Holds the chosen gauges across power cycles. A failure here is not fatal:
 * the panel falls back to its default selection and simply forgets changes.
 * Initialised on headless builds too, which have nothing of their own to keep
 * yet but should not have to remember to do it when they do. */
static void nvs_init(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* A partition written by another build, or one that filled up. Neither
         * holds anything this device cannot recreate. */
        ESP_LOGW(TAG, "Reformatting NVS: %s", esp_err_to_name(ret));
        if (nvs_flash_erase() == ESP_OK) {
            ret = nvs_flash_init();
        }
    }
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NVS init failed: %s", esp_err_to_name(ret));
    }
}

#if CONFIG_APP_DISPLAY
/* Brings up the panel. False when there is no usable display, in which case
 * the caller carries on without a UI rather than giving up on the bus. */
static bool display_init(void)
{
    esp_lcd_panel_handle_t panel_handle = NULL;
    esp_lcd_touch_handle_t touch_handle = NULL;

    /* Initialize LCD and touch hardware. A touch controller that fails to come
     * up is reported by the driver and leaves touch_handle NULL; only a panel
     * or bus failure lands here, and without a panel there is nothing to show. */
    esp_err_t ret = waveshare_esp32_s3_rgb_lcd_init(&panel_handle, &touch_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Hardware driver initialization failed: %s", esp_err_to_name(ret));
        return false;
    }

    // Initialize LVGL porting layer
    ret = lvgl_port_init(panel_handle, touch_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "LVGL port layer initialization failed: %s", esp_err_to_name(ret));
        return false;
    }

    // Turn on screen backlight
    ret = waveshare_rgb_lcd_bl_on();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Backlight enabling failed: %s", esp_err_to_name(ret));
        // Proceed anyway as the display/touch driver is still running
    }
    return true;
}
#endif

void app_main(void)
{
    nvs_init();

#if CONFIG_APP_DISPLAY
    const bool have_display = display_init();
#endif

    esp_err_t ret;
#if CONFIG_N2K_RUDDER_LOCAL
    /* Start the rudder feedback capture before the UI so the first poll has a
     * chance of finding a reading. A failure here is not fatal: the gauge shows
     * its no-data state and the rest of the panel stays usable. */
    rudder_sensor_config_t rudder_cfg = RUDDER_SENSOR_DEFAULT_CONFIG();
    rudder_cfg.gpio_num = CONFIG_N2K_RUDDER_CAPTURE_GPIO;
    rudder_cfg.rs485_tx_idle_gpio = CONFIG_N2K_RUDDER_RS485_TX_GPIO;
    rudder_cfg.rs485_de_gpio = CONFIG_N2K_RUDDER_RS485_DE_GPIO;
    ret = rudder_sensor_init(&rudder_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Rudder sensor init failed: %s", esp_err_to_name(ret));
    }
#endif

    /* Start NMEA 2000 after any local sensors exist, so the first transmitted
     * value can be a real one. Also non-fatal: without the bus, locally
     * measured gauges still work and the rest simply show no data. */
    ret = n2k_bridge_start();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "NMEA 2000 bridge start failed: %s", esp_err_to_name(ret));
    }

#if CONFIG_APP_DISPLAY
    if (have_display) {
        ESP_LOGI(TAG, "Building application UI");
        if (lvgl_port_lock(-1)) {
            ui_main_create();
            lvgl_port_unlock();
        } else {
            ESP_LOGE(TAG, "Failed to acquire LVGL lock, UI not created");
        }

#if CONFIG_SCREEN_CAPTURE
        /* A development aid; the panel works the same without it. */
        ret = screen_capture_start();
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Screen capture unavailable: %s", esp_err_to_name(ret));
        }
#endif
    }
#endif

    ESP_LOGI(TAG, "Running in background tasks. Deleting main task.");

    vTaskDelete(NULL);
}