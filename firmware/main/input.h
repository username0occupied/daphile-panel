#pragma once

typedef enum {
    KEY_NONE, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_OK, KEY_MENU, KEY_BACK,
    KEY_PLAY, KEY_MUTE, KEY_SHUFFLE, KEY_REPEAT, KEY_PLAYER,
} panel_key_t;

void input_start(void);
panel_key_t input_read(void);
