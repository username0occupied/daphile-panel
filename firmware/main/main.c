#include "lms.h"
#include "panel_ui.h"
#include "usb_network.h"

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define LED2_GPIO GPIO_NUM_4

enum led_mode {
    LED_FAST_BLINK,
    LED_SLOW_BLINK,
    LED_SOLID,
};

void app_main(void)
{
    const gpio_config_t status_led = {
        .pin_bit_mask = 1ULL << LED2_GPIO,
        .mode = GPIO_MODE_OUTPUT,
    };
    const gpio_config_t vbus_sense = {
        .pin_bit_mask = 1ULL << USB_VBUS_GPIO,
        .mode = GPIO_MODE_INPUT,
    };
    ESP_ERROR_CHECK(gpio_config(&status_led));
    ESP_ERROR_CHECK(gpio_config(&vbus_sense));
    usb_network_start();
    lms_start();
    panel_start();

    const char *messages[] = {
        [LED_FAST_BLINK] = "USBC1 unplugged: LED2 fast blink",
        [LED_SLOW_BLINK] = "USBC1 powered, waiting for LMS: LED2 slow blink",
        [LED_SOLID] = "LMS online: LED2 solid",
    };
    enum led_mode previous = LED_SOLID;
    int64_t mode_start = 0;
    for (;;) {
        enum led_mode mode = LED_FAST_BLINK;
        bool online = lms_is_online();
        if (gpio_get_level(USB_VBUS_GPIO)) {
            mode = online ? LED_SOLID : LED_SLOW_BLINK;
        }
        usb_network_recover(online);
        int64_t now = esp_timer_get_time();
        if (mode != previous) {
            previous = mode;
            mode_start = now;
            ESP_LOGI("status", "%s", messages[mode]);
        }
        int half_period_us = mode == LED_FAST_BLINK ? 125000 : 500000;
        bool on = mode == LED_SOLID || ((now - mode_start) / half_period_us) % 2 == 0;
        ESP_ERROR_CHECK(gpio_set_level(LED2_GPIO, on));
        panel_update();
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}
