/* A single NimBLE host for the gamepad. The public service, name and address
 * remain stable when switching between default firmware and the standalone app. */
#include "passport_ble_host.h"
#include "passport_pad_gatt.h"
#include "esp_bt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_att.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include <stdatomic.h>
#include <string.h>

static char label[24];
static uint8_t addr_type;
static atomic_uint peer=BLE_HS_CONN_HANDLE_NONE;
static atomic_bool ready, fault, stopping;
static bool initialized;
static bool reduced;
static int64_t retry_us, refresh_us;
static int advertised_soc;
static bool advertised_charging;

static void closed(void) {
    atomic_store(&peer,BLE_HS_CONN_HANDLE_NONE);
    p_pad_gatt_close();
}

static int gap_event(struct ble_gap_event *event,void *unused) {
    (void)unused;
    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status==0) {
            atomic_store(&peer,event->connect.conn_handle);
            if (atomic_load(&stopping)) {pad_radio_disconnect(); break;}
            esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_CONN_HDL0, ESP_PWR_LVL_P20);
            ble_att_set_preferred_mtu(256);
            p_pad_gatt_open(event->connect.conn_handle);
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        if (event->disconnect.conn.conn_handle==atomic_load(&peer)) closed();
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        p_pad_gatt_subscribe(event->subscribe.conn_handle,event->subscribe.attr_handle,
                             event->subscribe.cur_notify!=0);
        break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        return p_pad_gatt_repair(event->repeat_pairing.conn_handle);
    default: break;
    }
    return 0;
}

static void sync_ready(void) {
    esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT,ESP_PWR_LVL_P20);
    esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV,ESP_PWR_LVL_P20);
    esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_SCAN,ESP_PWR_LVL_P20);
    bool ok=p_pad_gatt_address(&addr_type)==0;
    atomic_store(&fault,!ok);
    atomic_store(&ready,ok);
}
static void reset(int reason) {
    (void)reason;
    atomic_store(&ready,false);
    atomic_store(&fault,true);
    closed();
}
static void host(void *arg) {
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

bool p_ble_start_pad(const char *name) {
    if (initialized) return !atomic_load(&stopping);
    if (strlen(name)>=sizeof label) return false;
    strcpy(label,name);
    atomic_store(&stopping,false);
    atomic_store(&fault,false);
    atomic_store(&ready,false);
    if (nimble_port_init()!=0) return false;
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_hs_cfg.sync_cb=sync_ready;
    ble_hs_cfg.reset_cb=reset;
    p_pad_gatt_security();
    const struct ble_gatt_svc_def *services=p_pad_gatt_services();
    if (ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services) ||
        ble_svc_gap_device_name_set(label)) {
        nimble_port_deinit();
        return false;
    }
    initialized=true;
    nimble_port_freertos_init(host);
    return true;
}

bool pad_radio_disconnect(void) {
    unsigned conn=atomic_load(&peer);
    return conn==BLE_HS_CONN_HANDLE_NONE || ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM)==0;
}

/* Restart advertising from the application task, never recursively from a
 * GAP callback. A transient start failure is retried with bounded backoff. */
void pad_radio_tick(bool slow,int soc,bool charging) {
    if (!atomic_load(&ready) || atomic_load(&stopping)) return;
    int64_t time=esp_timer_get_time();
    uint16_t conn=atomic_load(&peer);
    if (conn!=BLE_HS_CONN_HANDLE_NONE) {
        if (p_pad_gatt_stale(conn,(uint32_t)(time/1000)))
            ble_gap_terminate(conn,BLE_ERR_REM_USER_CONN_TERM);
        return;
    }
    if (time<retry_us) return;
    if (ble_gap_adv_active()) {
        bool unchanged=advertised_soc==soc && advertised_charging==charging;
        if (slow==reduced && (time<refresh_us || unchanged)) return;
        if (ble_gap_adv_stop()!=0) return;
    }
    reduced=slow;
    struct ble_gap_adv_params params={
        .conn_mode=BLE_GAP_CONN_MODE_UND, .disc_mode=BLE_GAP_DISC_MODE_GEN,
        .itvl_min=slow?480:48,.itvl_max=slow?800:96
    };
    bool bad=p_pad_gatt_advertisement(label,soc,charging)!=0 ||
        ble_gap_adv_start(addr_type,NULL,BLE_HS_FOREVER,&params,gap_event,NULL)!=0;
    if (!bad) {
        advertised_soc=soc;
        advertised_charging=charging;
        refresh_us=time+(soc<0?1000000:30000000);
    }
    atomic_store(&fault,bad);
    retry_us=time+(bad?500000:30000);
}
bool p_ble_host_ready(void) {return atomic_load(&ready) && !atomic_load(&fault);}
bool p_ble_host_failed(void) {return atomic_load(&fault);}
bool p_ble_stop_pad(void) {
    if (!initialized) return true;
    atomic_store(&stopping,true);
    ble_gap_adv_stop();
    pad_radio_disconnect();
    if (nimble_port_stop()!=0 || nimble_port_deinit()!=0) return false;
    initialized=false;
    atomic_store(&ready,false);
    closed();
    return true;
}
