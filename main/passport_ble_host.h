#pragma once
#include <stdbool.h>
bool p_ble_start_pad(const char *name);
bool p_ble_host_ready(void);
bool p_ble_host_failed(void);
bool p_ble_host_connected(void);
bool p_ble_stop_pad(void);
void pad_radio_tick(bool slow, int soc, bool charging);
bool pad_radio_disconnect(void);
