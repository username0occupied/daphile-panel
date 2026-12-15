#include "lcd.h"

#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "esp_heap_caps.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "sdkconfig.h"

enum { LCD_STRIP_ROWS = 20, GLYPH_HEIGHT = 20, GLYPH_BYTES = 41 };

static const uint32_t palette[] = {
    [C_BG] = 0x10181d, [C_CARD] = 0x1c282e, [C_RULE] = 0x34454d,
    [C_TEXT] = 0xf3f7f5, [C_DIM] = 0xa6b8bb, [C_SUB] = 0x83999d,
    [C_ACCENT] = 0x77e1bb, [C_SELECTED] = 0x264940, [C_WARN] = 0xf0c283,
};

static uint8_t *frame;
static uint16_t *strip;
static uint16_t colors[sizeof(palette) / sizeof(palette[0])];
static SemaphoreHandle_t transferred;
static esp_lcd_panel_handle_t panel;
static uint64_t last_hash;

extern const uint8_t panel_font[] asm("_binary_panel_font_bin_start");

static bool color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *arg)
{
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR(transferred, &wake);
    return wake == pdTRUE;
}

void lcd_brightness(unsigned percent)
{
    ESP_ERROR_CHECK(ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 1023 * percent / 100));
    ESP_ERROR_CHECK(ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0));
}

void lcd_start(void)
{
    const ledc_timer_config_t pwm = {
        .speed_mode = LEDC_LOW_SPEED_MODE, .timer_num = LEDC_TIMER_0,
        .duty_resolution = LEDC_TIMER_10_BIT, .freq_hz = 5000, .clk_cfg = LEDC_AUTO_CLK,
    };
    const ledc_channel_config_t backlight = {
        .gpio_num = GPIO_NUM_21, .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = LEDC_CHANNEL_0, .timer_sel = LEDC_TIMER_0,
    };
    ESP_ERROR_CHECK(ledc_timer_config(&pwm));
    ESP_ERROR_CHECK(ledc_channel_config(&backlight));

    frame = malloc(LCD_WIDTH * LCD_HEIGHT);
    strip = heap_caps_malloc(LCD_WIDTH * LCD_STRIP_ROWS * sizeof(*strip), MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    transferred = xSemaphoreCreateBinary();
    ESP_ERROR_CHECK(frame && strip && transferred ? ESP_OK : ESP_ERR_NO_MEM);
    for (unsigned i = 0; i < sizeof(palette) / sizeof(palette[0]); ++i) {
        uint32_t rgb = palette[i];
        uint16_t rgb565 = ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 0x001f);
        colors[i] = __builtin_bswap16(rgb565);
    }

    const spi_bus_config_t bus = {
        .sclk_io_num = GPIO_NUM_12, .mosi_io_num = GPIO_NUM_11, .miso_io_num = -1,
        .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = LCD_WIDTH * LCD_STRIP_ROWS * sizeof(*strip),
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_CH_AUTO));
    const esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = GPIO_NUM_14, .cs_gpio_num = GPIO_NUM_13,
        .pclk_hz = 20000000, .trans_queue_depth = 1,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8, .on_color_trans_done = color_done,
    };
    esp_lcd_panel_io_handle_t io;
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI2_HOST, &io_config, &io));
    const esp_lcd_panel_dev_config_t device = {
        .reset_gpio_num = GPIO_NUM_10, .bits_per_pixel = 16,
#ifdef CONFIG_DAPHILE_LCD_BGR
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
#else
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_RGB,
#endif
        .data_endian = LCD_RGB_DATA_ENDIAN_BIG,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_st7789(io, &device, &panel));
    ESP_ERROR_CHECK(esp_lcd_panel_reset(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_init(panel));
    ESP_ERROR_CHECK(esp_lcd_panel_swap_xy(panel, true));
#ifdef CONFIG_DAPHILE_LCD_ROTATE_180
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, true, false));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, 40 - CONFIG_DAPHILE_LCD_Y_GAP, 0));
#else
    ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel, false, true));
    ESP_ERROR_CHECK(esp_lcd_panel_set_gap(panel, CONFIG_DAPHILE_LCD_Y_GAP, 0));
#endif
#ifdef CONFIG_DAPHILE_LCD_INVERT
    ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel, true));
#endif
    ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel, true));
    ESP_LOGI("lcd", "ST7789 %dx%d interface initialized", LCD_WIDTH, LCD_HEIGHT);
}

void lcd_fill(int x, int y, int width, int height, lcd_color_t color)
{
    int right = x + width;
    int bottom = y + height;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (right > LCD_WIDTH) right = LCD_WIDTH;
    if (bottom > LCD_HEIGHT) bottom = LCD_HEIGHT;
    if (right <= x) return;
    for (; y < bottom; ++y) memset(frame + y * LCD_WIDTH + x, color, right - x);
}

static uint32_t read_char(const char **text)
{
    const unsigned char *p = (const unsigned char *)*text;
    uint32_t code = *p++;
    if (code >= 0x80) {
        int remaining = code >= 0xf0 && code <= 0xf4 ? 3 : code >= 0xe0 ? 2 : code >= 0xc2 ? 1 : 0;
        code = remaining ? code & (0x7f >> (remaining + 1)) : '?';
        while (remaining--) {
            if ((*p & 0xc0) != 0x80) {
                code = '?';
                break;
            }
            code = code << 6 | (*p++ & 0x3f);
        }
    }
    *text = (const char *)p;
    return code;
}

static const uint8_t *glyph(uint32_t code)
{
    static const struct { uint16_t first, last; } ranges[] = {
        {0x20, 0xff}, {0x2000, 0x206f}, {0x3000, 0x30ff}, {0x4e00, 0x9fff}, {0xff00, 0xffef},
    };
    unsigned index = 0;
    for (unsigned i = 0; i < sizeof(ranges) / sizeof(ranges[0]); ++i) {
        if (code >= ranges[i].first && code <= ranges[i].last) {
            return panel_font + (index + code - ranges[i].first) * GLYPH_BYTES;
        }
        index += ranges[i].last - ranges[i].first + 1;
    }
    return panel_font + ('?' - 0x20) * GLYPH_BYTES;
}

static void draw_char(int x, int y, const uint8_t *g, lcd_color_t color, int scale, int right)
{
    for (int row = 0; row < GLYPH_HEIGHT; ++row) {
        uint16_t bits = (g[1 + row * 2] << 8) | g[2 + row * 2];
        if (!bits) continue;
        for (int col = 0; col < 16 && x + col * scale < right; ++col) {
            if (bits & (0x8000 >> col)) {
                int left = x + col * scale;
                lcd_fill(left, y + row * scale, left + scale <= right ? scale : right - left, scale, color);
            }
        }
    }
}

void lcd_text(int x, int y, int width, const char *text, lcd_color_t color, int scale)
{
    int right = x + width;
    const uint8_t *ellipsis = glyph(0x2026);
    while (*text) {
        const uint8_t *g = glyph(read_char(&text));
        int next = x + g[0] * scale;
        if (next > right || (*text && next + ellipsis[0] * scale > right)) {
            if (x + ellipsis[0] * scale <= right) draw_char(x, y, ellipsis, color, scale, right);
            break;
        }
        draw_char(x, y, g, color, scale, right);
        x = next;
    }
}

void lcd_title(int x, int y, int width, const char *text, lcd_color_t color)
{
    const char *end = text;
    int measured = 0;
    while (*end) {
        const char *next = end;
        int advance = glyph(read_char(&next))[0] * 2;
        if (measured + advance > width) break;
        measured += advance;
        end = next;
    }
    if (!*end) {
        lcd_text(x, y + 22, width, text, color, 2);
        return;
    }
    const char *split = end;
    while (split > text && split[-1] != ' ') --split;
    if (split <= text + (end - text) / 2) split = end;
    char line[64];
    size_t length = split - text;
    if (length >= sizeof(line)) length = sizeof(line) - 1;
    memcpy(line, text, length);
    line[length] = '\0';
    lcd_text(x, y, width, line, color, 2);
    while (*split == ' ') ++split;
    lcd_text(x, y + 39, width, split, color, 2);
}

void lcd_present(void)
{
    uint64_t hash = 14695981039346656037ull;
    for (size_t i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) hash = (hash ^ frame[i]) * 1099511628211ull;
    if (hash == last_hash) return;
    for (int y = 0; y < LCD_HEIGHT; y += LCD_STRIP_ROWS) {
        for (int i = 0; i < LCD_WIDTH * LCD_STRIP_ROWS; ++i) strip[i] = colors[frame[y * LCD_WIDTH + i]];
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(panel, 0, y, LCD_WIDTH, y + LCD_STRIP_ROWS, strip));
        ESP_ERROR_CHECK(xSemaphoreTake(transferred, pdMS_TO_TICKS(200)) == pdTRUE ? ESP_OK : ESP_ERR_TIMEOUT);
    }
    last_hash = hash;
}
