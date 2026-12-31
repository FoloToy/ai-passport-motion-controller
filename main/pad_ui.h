#pragma once
#include "passport_pad.h"

/* Caller owns this snapshot. Render every dirty 16-line band before the next scene. */
typedef struct {
    p_pad_view_t pad;
    float pad_roll, pad_pitch;
    bool pad_axes_valid, pad_calibrated, pad_exit_hint;
    uint64_t pad_hold_since;
    int battery;
    bool charging;
    p_sensor_status_t sensor;
    uint8_t pressed; /* top, middle, bottom = bits 0, 1, 2 */
    bool installing, install_error, paused, standard_hw;
} pad_ui_state_t;

void pad_ui_init(void);
void pad_ui_render(const pad_ui_state_t *m, uint64_t now);
/* Bits 0..19 map to 16 physical scanlines apiece. Bit 0 starts at y=0.
 * RGB565 is in CPU byte order. The LCD transport performs the SPI byte swap. */
uint32_t pad_ui_dirty_bands(void);
void pad_ui_draw_strip(uint16_t *rgb565, int y, int h);
