#pragma once
#include <stdint.h>
#include <stddef.h>

#define BLE_HS_CONN_HANDLE_NONE 0xffff
#define BLE_HS_FOREVER INT32_MAX
#define BLE_HS_EALREADY 2
#define BLE_HS_ENOMEM 6
#define BLE_HS_EBUSY 10
#define BLE_HS_EUNKNOWN 8
#define BLE_ERR_REM_USER_CONN_TERM 0x13
#define BLE_GAP_CONN_MODE_UND 2
#define BLE_GAP_DISC_MODE_GEN 2

#define BLE_GAP_EVENT_CONNECT 0
#define BLE_GAP_EVENT_DISCONNECT 1
#define BLE_GAP_EVENT_ADV_COMPLETE 9
#define BLE_GAP_EVENT_SUBSCRIBE 12
#define BLE_GAP_EVENT_REPEAT_PAIRING 17

struct ble_gap_adv_params {
    uint8_t conn_mode;
    uint8_t disc_mode;
    uint16_t itvl_min;
    uint16_t itvl_max;
};
struct ble_gap_conn_desc {
    uint16_t conn_handle;
};
struct ble_gap_event {
    uint8_t type;
    union {
        struct { int status; uint16_t conn_handle; } connect;
        struct { int reason; struct ble_gap_conn_desc conn; } disconnect;
        struct { uint16_t conn_handle; uint16_t attr_handle; uint8_t cur_notify; } subscribe;
        struct { uint16_t conn_handle; } repeat_pairing;
    };
};
typedef int ble_gap_event_fn(struct ble_gap_event *event, void *arg);
struct ble_hs_cfg_s {
    void (*sync_cb)(void);
    void (*reset_cb)(int reason);
};
extern struct ble_hs_cfg_s ble_hs_cfg;

int ble_gap_adv_active(void);
int ble_gap_adv_stop(void);
int ble_gap_adv_start(uint8_t own_addr_type, const void *direct_addr, int32_t duration_ms,
                      const struct ble_gap_adv_params *adv_params, ble_gap_event_fn *cb, void *cb_arg);
int ble_gap_terminate(uint16_t conn_handle, uint8_t hci_reason);
