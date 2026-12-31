#pragma once
#include "pad_ui.h"
#include "esp_err.h"
esp_err_t pad_screen_init(void);
void pad_screen_send(const pad_ui_state_t *,uint64_t now, uint8_t brightness);
bool pad_screen_flush(const pad_ui_state_t *,uint64_t now,uint8_t brightness);
