#include "input.h"

#include <stdbool.h>
#include <stdint.h>

#include "driver/gpio.h"
#include "driver/rmt_rx.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "sdkconfig.h"

static const char *TAG = "panel_input";
static QueueHandle_t ir_keys;
static QueueHandle_t ir_frames;
static rmt_channel_handle_t ir_channel;

typedef struct {
    gpio_num_t gpio;
    panel_key_t key;
    bool level;
    bool held;
    bool long_press;
    int64_t changed_at;
    int64_t next_repeat;
} button_t;

// The directional contacts follow the landscape display; IR uses its printed arrows.
static button_t buttons[] = {
#ifdef CONFIG_DAPHILE_LCD_ROTATE_180
    {.gpio = GPIO_NUM_1, .key = KEY_UP},
    {.gpio = GPIO_NUM_40, .key = KEY_DOWN},
    {.gpio = GPIO_NUM_2, .key = KEY_LEFT},
    {.gpio = GPIO_NUM_42, .key = KEY_RIGHT},
#else
    {.gpio = GPIO_NUM_40, .key = KEY_UP},
    {.gpio = GPIO_NUM_1, .key = KEY_DOWN},
    {.gpio = GPIO_NUM_42, .key = KEY_LEFT},
    {.gpio = GPIO_NUM_2, .key = KEY_RIGHT},
#endif
    {.gpio = GPIO_NUM_41, .key = KEY_OK},
};

static panel_key_t ir_key(uint8_t command)
{
    switch (command) {
    case 0x18: return KEY_UP;
    case 0x52: return KEY_DOWN;
    case 0x08: return KEY_LEFT;
    case 0x51:                     // HSY code table
    case 0x5a: return KEY_RIGHT;   // Measured on the supplied remote
    case 0x13:                    // HSY code table
    case 0x1c: return KEY_OK;      // Alternate OK code
    case 0x16: return KEY_MENU;     // *
    case 0x04: return KEY_BACK;     // #
    case 0x45: return KEY_PLAY;     // 1
    case 0x46: return KEY_MUTE;     // 2
    case 0x44: return KEY_SHUFFLE;  // 4
    case 0x40: return KEY_REPEAT;   // 5
    case 0x43: return KEY_PLAYER;   // 6
    default: return KEY_NONE;
    }
}

static bool in_range(unsigned duration, unsigned minimum, unsigned maximum)
{
    return duration >= minimum && duration <= maximum;
}

static bool low_high(rmt_symbol_word_t symbol)
{
    return symbol.level0 == 0 && symbol.level1 == 1;
}

static bool decode_ir(const rmt_symbol_word_t *symbols, size_t count, uint32_t *code)
{
    if (count < 33 || !low_high(symbols[0]) || !in_range(symbols[0].duration1, 3400, 5500)) return false;
    unsigned leader = symbols[0].duration0;
    if (!in_range(leader, 3400, 5500) && !in_range(leader, 7400, 10500)) return false;

    uint32_t bits = 0;
    for (unsigned i = 0; i < 32; ++i) {
        rmt_symbol_word_t symbol = symbols[i + 1];
        if (!low_high(symbol) || !in_range(symbol.duration0, 250, 950)) return false;
        if (in_range(symbol.duration1, 1150, 2200)) {
            bits |= UINT32_C(1) << i;
        } else if (!in_range(symbol.duration1, 250, 950)) {
            return false;
        }
    }
    if (((uint8_t)(bits >> 16) ^ (uint8_t)(bits >> 24)) != 0xff) return false;
    *code = bits;
    return true;
}

static bool is_repeat(const rmt_symbol_word_t *symbols, size_t count)
{
    if (count != 2 || !low_high(symbols[0]) || symbols[1].level0 != 0) return false;
    rmt_symbol_word_t head = symbols[0];
    unsigned tail = symbols[1].duration0;
    return (in_range(head.duration0, 7400, 10500) && in_range(head.duration1, 1700, 2900) &&
            in_range(tail, 250, 950)) ||
           (in_range(head.duration0, 3400, 5500) && in_range(head.duration1, 3400, 5500) &&
            in_range(tail, 1500, 3250));
}

static bool ir_received(rmt_channel_handle_t channel, const rmt_rx_done_event_data_t *event, void *arg)
{
    BaseType_t wake = pdFALSE;
    xQueueSendFromISR(ir_frames, event, &wake);
    return wake == pdTRUE;
}

static void ir_task(void *arg)
{
    static rmt_symbol_word_t buffer[64];
    const rmt_receive_config_t config = {.signal_range_min_ns = 2000, .signal_range_max_ns = 12000000};
    int64_t last_at = 0;
    int64_t emitted_at = 0;
    uint32_t last_code = 0;
    for (;;) {
        esp_err_t error = rmt_receive(ir_channel, buffer, sizeof(buffer), &config);
        if (error != ESP_OK) {
            ESP_LOGE(TAG, "IR receive failed: %s", esp_err_to_name(error));
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        rmt_rx_done_event_data_t event;
        xQueueReceive(ir_frames, &event, portMAX_DELAY);
        int64_t now = esp_timer_get_time();
        uint32_t code;
        bool repeat = false;
        if (decode_ir(event.received_symbols, event.num_symbols, &code)) {
            repeat = last_at && code == last_code && now - last_at < 180000;
        } else if (last_at && now - last_at < 180000 && is_repeat(event.received_symbols, event.num_symbols)) {
            code = last_code;
            repeat = true;
        } else {
            continue;
        }
        last_code = code;
        last_at = now;
        panel_key_t key = ir_key((code >> 16) & 0xff);
        if (!repeat) ESP_LOGI(TAG, "IR addr=%04x cmd=%02x", (unsigned)code & 0xffff, (unsigned)(code >> 16) & 0xff);
        bool can_repeat = key == KEY_UP || key == KEY_DOWN;
        if (key != KEY_NONE && (!repeat || (can_repeat && now - emitted_at >= 170000))) {
            xQueueSend(ir_keys, &key, 0);
            emitted_at = now;
        }
    }
}

void input_start(void)
{
    uint64_t mask = 0;
    for (size_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); ++i) mask |= 1ULL << buttons[i].gpio;
    const gpio_config_t config = {.pin_bit_mask = mask, .mode = GPIO_MODE_INPUT, .pull_up_en = GPIO_PULLUP_ENABLE};
    ESP_ERROR_CHECK(gpio_config(&config));

    ir_keys = xQueueCreate(8, sizeof(panel_key_t));
    ir_frames = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
    ESP_ERROR_CHECK(ir_keys && ir_frames ? ESP_OK : ESP_ERR_NO_MEM);
    const rmt_rx_channel_config_t receiver = {
        .gpio_num = GPIO_NUM_5,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 1000000,
        .mem_block_symbols = 64,
    };
    const rmt_rx_event_callbacks_t callbacks = {.on_recv_done = ir_received};
    ESP_ERROR_CHECK(rmt_new_rx_channel(&receiver, &ir_channel));
    ESP_ERROR_CHECK(rmt_rx_register_event_callbacks(ir_channel, &callbacks, NULL));
    ESP_ERROR_CHECK(rmt_enable(ir_channel));
    ESP_ERROR_CHECK(xTaskCreate(ir_task, "ir", 3072, NULL, 5, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM);
    ESP_LOGI(TAG, "SW4 and GPIO5 IR receiver ready");
}

panel_key_t input_read(void)
{
    int64_t now = esp_timer_get_time();
    for (size_t i = 0; i < sizeof(buttons) / sizeof(buttons[0]); ++i) {
        button_t *button = &buttons[i];
        bool pressed = gpio_get_level(button->gpio) == 0;
        if (pressed != button->level) {
            button->level = pressed;
            button->changed_at = now;
        }
        if (pressed != button->held && now - button->changed_at >= 30000) {
            button->held = pressed;
            if (pressed) {
                button->long_press = false;
                button->next_repeat = now + (button->key == KEY_OK ? 650000 : 450000);
                ESP_LOGI(TAG, "SW4 GPIO%d pressed", button->gpio);
                if (button->key != KEY_OK) return button->key;
            } else if (button->key == KEY_OK && !button->long_press) {
                return KEY_OK;
            }
        }
        if (pressed && button->held && now >= button->next_repeat) {
            if (button->key == KEY_OK && !button->long_press) {
                button->long_press = true;
                return KEY_MENU;
            }
            if (button->key == KEY_UP || button->key == KEY_DOWN) {
                button->next_repeat = now + 180000;
                return button->key;
            }
        }
    }
    panel_key_t key;
    return xQueueReceive(ir_keys, &key, 0) == pdTRUE ? key : KEY_NONE;
}
