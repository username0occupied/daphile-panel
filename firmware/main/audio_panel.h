#pragma once

#include <stdbool.h>

#include "input.h"

void audio_panel_open(void);
bool audio_panel_key(panel_key_t key);
void audio_panel_draw(bool connected);
