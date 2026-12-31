#pragma once
#include "passport_pad.h"
typedef enum { CTRL_NONE, CTRL_INSTALL, CTRL_DISCONNECT } ctrl_action_t;
typedef enum { POWER_ACTIVE, POWER_DIM, POWER_DARK, POWER_SLEEP } ctrl_power_t;
typedef struct {
    uint64_t held_since, active_at, next_frame;
    uint32_t generation;
    uint8_t pressed, last_sent;
    bool linked, menu, hint, paused;
} controller_t;
void controller_sync(controller_t *, const p_pad_view_t *, uint64_t now);
void controller_cancel(controller_t *);
p_pad_packet_t controller_key(controller_t *, unsigned key, bool down, uint64_t now);
ctrl_action_t controller_tick(controller_t *, uint64_t now);
ctrl_power_t controller_power(const controller_t *, uint64_t now);
p_pad_packet_t controller_sample(controller_t *, const p_pad_view_t *, const p_pad_drive_t *, uint64_t now);
