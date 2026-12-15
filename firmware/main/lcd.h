#pragma once

#include <stdbool.h>
#include <stdint.h>

enum { LCD_WIDTH = 280, LCD_HEIGHT = 240 };

typedef enum {
    C_BG, C_CARD, C_RULE, C_TEXT, C_DIM, C_SUB, C_ACCENT, C_SELECTED, C_WARN,
} lcd_color_t;

void lcd_start(void);
void lcd_brightness(unsigned percent);
void lcd_fill(int x, int y, int width, int height, lcd_color_t color);
void lcd_text(int x, int y, int width, const char *text, lcd_color_t color, int scale);
void lcd_title(int x, int y, int width, const char *text, lcd_color_t color);
void lcd_present(void);
