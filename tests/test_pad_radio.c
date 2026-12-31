/* Host regression tests for pad_radio.c, covering the single-connection NimBLE
 * LL handshake window, fault clearing on connect, event-driven adv restarts,
 * battery refresh races, manual pause/resume, and permanent error handling. */
#include "passport_ble_host.h"
#include "passport_pad_gatt.h"
#include "esp_bt.h"
#include "esp_timer.h"
#include "host/ble_att.h"
#include "host/ble_hs.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct ble_hs_cfg_s ble_hs_cfg;

static int64_t fake_now_us;
static int adv_active;
static int adv_start_rc;
static int adv_start_calls;
static int adv_stop_calls;
static int terminate_calls;
static int gatt_open_calls;
static int gatt_close_calls;
static bool gatt_stale_flag;
static ble_gap_event_fn *saved_gap_cb;
static void *saved_gap_arg;

int64_t esp_timer_get_time(void) { return fake_now_us; }
int esp_ble_tx_power_set(esp_ble_power_type_t t, esp_power_level_t l) { (void)t; (void)l; return 0; }
int ble_att_set_preferred_mtu(uint16_t mtu) { (void)mtu; return 0; }
int ble_gatts_count_cfg(const struct ble_gatt_svc_def *defs) { (void)defs; return 0; }
int ble_gatts_add_svcs(const struct ble_gatt_svc_def *defs) { (void)defs; return 0; }
void ble_svc_gap_init(void) {}
void ble_svc_gatt_init(void) {}
int ble_svc_gap_device_name_set(const char *name) { (void)name; return 0; }
int nimble_port_init(void) { return 0; }
int nimble_port_stop(void) { return 0; }
int nimble_port_deinit(void) { return 0; }
void nimble_port_run(void) {}
void nimble_port_freertos_init(void (*host_task)(void *)) { (void)host_task; }
void nimble_port_freertos_deinit(void) {}

int ble_gap_adv_active(void) { return adv_active; }
int ble_gap_adv_stop(void) {
    adv_stop_calls++;
    adv_active = 0;
    return 0;
}
int ble_gap_adv_start(uint8_t own_addr_type, const void *direct_addr, int32_t duration_ms,
                      const struct ble_gap_adv_params *adv_params, ble_gap_event_fn *cb, void *cb_arg) {
    (void)own_addr_type; (void)direct_addr; (void)duration_ms; (void)adv_params;
    adv_start_calls++;
    saved_gap_cb = cb;
    saved_gap_arg = cb_arg;
    if (adv_start_rc == 0) adv_active = 1;
    return adv_start_rc;
}
int ble_gap_terminate(uint16_t conn_handle, uint8_t hci_reason) {
    (void)conn_handle; (void)hci_reason;
    terminate_calls++;
    return 0;
}

static const struct ble_gatt_svc_def dummy_svcs[1] = {{0}};
const struct ble_gatt_svc_def *p_pad_gatt_services(void) { return dummy_svcs; }
void p_pad_gatt_security(void) {}
int p_pad_gatt_address(uint8_t *type) { *type = 1; return 0; }
int p_pad_gatt_advertisement(const char *name, int soc, bool charging) {
    (void)name; (void)soc; (void)charging;
    return 0;
}
void p_pad_gatt_open(uint16_t conn) { (void)conn; gatt_open_calls++; }
bool p_pad_gatt_stale(uint16_t conn, uint32_t now) { (void)conn; (void)now; return gatt_stale_flag; }
void p_pad_gatt_subscribe(uint16_t conn, uint16_t attr, bool notify) { (void)conn; (void)attr; (void)notify; }
void p_pad_gatt_close(void) { gatt_close_calls++; }
int p_pad_gatt_repair(uint16_t conn) { (void)conn; return 0; }

static void fire_connect(int status, uint16_t handle) {
    struct ble_gap_event ev = {.type = BLE_GAP_EVENT_CONNECT, .connect = {.status = status, .conn_handle = handle}};
    assert(saved_gap_cb);
    saved_gap_cb(&ev, saved_gap_arg);
}
static void fire_disconnect(uint16_t handle) {
    struct ble_gap_event ev = {.type = BLE_GAP_EVENT_DISCONNECT, .disconnect = {.reason = 0x13, .conn = {.conn_handle = handle}}};
    assert(saved_gap_cb);
    saved_gap_cb(&ev, saved_gap_arg);
}
static void fire_adv_complete(void) {
    struct ble_gap_event ev = {.type = BLE_GAP_EVENT_ADV_COMPLETE};
    assert(saved_gap_cb);
    saved_gap_cb(&ev, saved_gap_arg);
}

int main(void) {
    fake_now_us = 1000000;
    assert(p_ble_start_pad("Passport-A7F2"));
    assert(!p_ble_host_ready() && !p_ble_host_failed() && !p_ble_host_connected());
    ble_hs_cfg.sync_cb();
    assert(p_ble_host_ready() && !p_ble_host_failed());

    /* Initial tick starts advertising once. */
    pad_radio_tick(false, 84, false);
    assert(adv_active && adv_start_calls == 1 && p_ble_host_ready() && !p_ble_host_failed());

    /* Regression 1: NimBLE ble_gap_rx_conn_complete() clears adv_active and
     * occupies the sole connection slot (making ble_gap_adv_start return
     * BLE_HS_ENOMEM) for 100-300 ms before BLE_GAP_EVENT_CONNECT fires. */
    adv_active = 0;
    adv_start_rc = BLE_HS_ENOMEM;
    for (int i = 0; i < 20; i++) {
        fake_now_us += 15000;
        pad_radio_tick(false, 84, false);
        assert(adv_start_calls == 1);
        assert(p_ble_host_ready() && !p_ble_host_failed());
    }
    fire_connect(0, 1);
    assert(p_ble_host_connected() && p_ble_host_ready() && !p_ble_host_failed() && gatt_open_calls == 1);

    /* Staying connected past the 6-second watchdog window never faults. */
    for (int i = 0; i < 20; i++) {
        fake_now_us += 500000;
        pad_radio_tick(false, 84, false);
        assert(p_ble_host_connected() && p_ble_host_ready() && !p_ble_host_failed());
    }

    /* Unexpected disconnect restarts advertising on the next tick. */
    adv_start_rc = 0;
    fire_disconnect(1);
    assert(!p_ble_host_connected() && gatt_close_calls == 1 && !adv_active);
    fake_now_us += 50000;
    pad_radio_tick(false, 84, false);
    assert(adv_active && adv_start_calls == 2 && p_ble_host_ready());

    /* Failed connect (status != 0) restarts advertising on the next tick. */
    adv_active = 0;
    fire_connect(13, 0);
    fake_now_us += 50000;
    pad_radio_tick(false, 84, false);
    assert(adv_active && adv_start_calls == 3 && p_ble_host_ready());

    /* ADV_COMPLETE restarts advertising on the next tick. */
    adv_active = 0;
    fire_adv_complete();
    fake_now_us += 50000;
    pad_radio_tick(false, 84, false);
    assert(adv_active && adv_start_calls == 4 && p_ble_host_ready());

    /* Regression 2: Battery refresh stops adv at the exact instant a peer
     * starts connecting (ble_gap_adv_start returns BLE_HS_ENOMEM). Transient
     * ENOMEM must not set fault immediately; CONNECT clears any retry state. */
    fake_now_us += 31000000;
    adv_start_rc = BLE_HS_ENOMEM;
    pad_radio_tick(false, 83, false);
    assert(adv_stop_calls == 1 && adv_start_calls == 5);
    assert(!p_ble_host_failed() && p_ble_host_ready());
    fake_now_us += 200000;
    fire_connect(0, 2);
    assert(p_ble_host_connected() && !p_ble_host_failed() && p_ble_host_ready());

    /* Manual disconnect while paused: DISCONNECT does not start adv until
     * application resumes calling pad_radio_tick(). */
    adv_start_rc = 0;
    assert(pad_radio_disconnect() && terminate_calls == 1);
    fire_disconnect(2);
    assert(!adv_active && adv_start_calls == 5);
    fake_now_us += 600000;
    pad_radio_tick(false, 83, false);
    assert(adv_active && adv_start_calls == 6 && p_ble_host_ready());

    /* Persistent ENOMEM (>2s without a peer) eventually marks fault, and a
     * subsequent successful CONNECT still clears fault cleanly. */
    adv_active = 0;
    adv_start_rc = BLE_HS_ENOMEM;
    fire_adv_complete();
    for (int i = 0; i < 6; i++) {
        fake_now_us += 500000;
        pad_radio_tick(false, 83, false);
    }
    assert(p_ble_host_failed() && !p_ble_host_ready());
    fire_connect(0, 3);
    assert(p_ble_host_connected() && !p_ble_host_failed() && p_ble_host_ready());

    assert(p_ble_stop_pad());
    assert(!p_ble_host_connected() && !p_ble_host_ready());
    puts("pad_radio: handshake window, 6s stability, event-driven adv, pause/resume, fault recovery PASS");
    return 0;
}
