/* One screen and one Bluetooth service. No user profile or device credentials. */
#include "controller.h"
#include "diagnostics.h"
#include "pad_screen.h"
#include "passport_battery.h"
#include "passport_ble_host.h"
#include "passport_imu.h"
#include "passport_installer.h"
#include "passport_pad_ble.h"
#include "bsp_audio.h"
#include "bsp_battery.h"
#include "bsp_button.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "bsp_qmi8658a.h"
#include "driver/usb_serial_jtag.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "nvs_flash.h"
#include "nvs.h"
#include <stdatomic.h>

typedef struct { uint8_t key; bool down; } edge_t;
static QueueHandle_t keys;
static atomic_bool lost_edge;
static controller_t ctl;
static pad_ui_state_t ui;
static p_battery_t gauge;
static SemaphoreHandle_t gauge_lock;
static uint64_t now_ms(void) { return (uint64_t)esp_timer_get_time()/1000; }

static void button(bsp_btn_t key,bsp_btn_ev_t ev,void *user) {
    (void)user;
    if (ev!=BSP_BTN_PRESS && ev!=BSP_BTN_RELEASE) return;
    edge_t edge={key,ev==BSP_BTN_PRESS};
    if (xQueueSend(keys,&edge,0)!=pdTRUE) atomic_store(&lost_edge,true);
}

static void load_calibration(void) {
    nvs_handle_t handle;
    // Existing offline firmware calibration is optional. Never erase a failed NVS.
    if (nvs_flash_init()!=ESP_OK || nvs_open("passport_off",NVS_READONLY,&handle)!=ESP_OK) return;
    p_imu_cal_t cal={0};
    uint8_t blob[P_IMU_CAL_SAVE_BYTES];
    size_t len=sizeof blob;
    if (nvs_get_blob(handle,"imu_cal_v1",blob,&len)==ESP_OK && p_imu_cal_decode(&cal,blob,len))
        p_imu_set_calibration(&cal);
    nvs_close(handle);
}

// The CW2017 can take several seconds to settle. Only this worker waits for it.
// The game task keeps the last displayed value if a reading is in flight.
static void battery_worker(void *args) {
    (void)args;
    for (;;) {
        xSemaphoreTake(gauge_lock,portMAX_DELAY);
        switch (p_battery_next(&gauge,now_ms())) {
        case P_BATTERY_INIT: {
            bool ok=bsp_battery_init()==ESP_OK;
            p_battery_init_result(&gauge,now_ms(),ok);
            break;
        }
        case P_BATTERY_READ: {
            int soc=bsp_battery_soc(), mv=bsp_battery_mv();
            p_battery_sample(&gauge,now_ms(),soc,mv,usb_serial_jtag_is_connected());
            break;
        }
        default: break;
        }
        uint64_t now=now_ms();
        uint32_t interval=gauge.next_at>now?(uint32_t)(gauge.next_at-now):10;
        xSemaphoreGive(gauge_lock);
        vTaskDelay(pdMS_TO_TICKS(interval));
    }
}

static void standby(void) {
    if (esp_deep_sleep_enable_gpio_wakeup(1ULL,ESP_GPIO_WAKEUP_GPIO_LOW)!=ESP_OK ||
        !bsp_button_prepare_sleep()) return;
    if (uxQueueMessagesWaiting(keys) || !pad_screen_flush(&ui,now_ms(),0)) {
        bsp_button_cancel_sleep();
        return;
    }
    if (!p_imu_stop() || !p_pad_ble_stop()) esp_restart();
    bsp_display_sleep();
    bsp_battery_sleep();
    bsp_qmi8658a_sleep();
    bsp_audio_sleep();
    bsp_display_sleep_hold();
    bsp_audio_sleep_hold();
    bsp_i2c_sleep_hold();
    (void)esp_deep_sleep_try_to_start();
    // A simultaneous wake press can veto sleep after peripherals shut down.
    bsp_i2c_sleep_unhold();
    bsp_audio_sleep_unhold();
    bsp_display_sleep_unhold();
    esp_restart();
}

static void send_packet(p_pad_packet_t p) {
    if (p.length) p_pad_ble_input(&p,ui.pad.generation);
}

static void read_keys(uint64_t now,bool changed_session) {
    static bool armed;
    static uint64_t released_since;
    if (changed_session || atomic_exchange(&lost_edge,false)) {
        controller_cancel(&ctl);
        armed=false;
        released_since=0;
    }
    // Suppress the button used for wake, the boot menu or a previous link.
    if (!armed) {
        xQueueReset(keys);
        if (bsp_button_read_mv()<1900) released_since=0;
        else if (!released_since) released_since=now;
        else if (now-released_since>=75) armed=true;
        return;
    }
    edge_t edge;
    while (xQueueReceive(keys,&edge,0)==pdTRUE)
        send_packet(controller_key(&ctl,edge.key,edge.down,now));
}

/* Only the Motion board carries a QMI8658A. Short retries keep a slow bus
 * power-up from misclassifying a Motion device as a standard Passport. */
static bool motion_board(void) {
    for (unsigned attempt=0; attempt<3; attempt++) {
        if (bsp_qmi8658a_present()) return true;
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    return false;
}

void app_main(void) {
    load_calibration();
    bool returning=p_installer_returned()!=0;
    keys=xQueueCreate(32,sizeof(edge_t));
    ESP_ERROR_CHECK(keys?ESP_OK:ESP_ERR_NO_MEM);
    ESP_ERROR_CHECK(bsp_i2c_init());
    ESP_ERROR_CHECK(bsp_display_init());
    bsp_display_backlight(0);
    ESP_ERROR_CHECK(bsp_button_init(button,NULL));
    diagnostics_boot(!returning && esp_sleep_get_wakeup_cause()==ESP_SLEEP_WAKEUP_UNDEFINED);
    bool motion_hw=motion_board();
    ui.standard_hw=!motion_hw;
    ui.sensor=motion_hw?P_SENSOR_STARTING:P_SENSOR_MISSING;
    ESP_ERROR_CHECK(pad_screen_init());
    p_battery_init(&gauge,now_ms());
    ui.battery=-1;
    gauge_lock=xSemaphoreCreateMutex();
    ESP_ERROR_CHECK(gauge_lock?ESP_OK:ESP_ERR_NO_MEM);
    if (xTaskCreate(battery_worker,"pad_batt",3072,NULL,2,NULL)!=pdPASS)
        ui.battery=-1; // Game input still works without a gauge.
    bool started=false;
    uint64_t try_at=0, radio_deadline=0;
    vTaskPrioritySet(NULL,4);
    ctl.active_at=now_ms();
    uint64_t next_paint=0, error_until=0;
    ctrl_power_t power=POWER_ACTIVE;
    for (;;) {
        if (xSemaphoreTake(gauge_lock,0)==pdTRUE) {
            ui.battery=p_battery_level(&gauge);
            ui.charging=p_battery_charging(&gauge);
            xSemaphoreGive(gauge_lock);
        }
        uint64_t tick=now_ms();
        if (!ui.standard_hw) {
            if (!started && tick>=try_at) {
                started=p_pad_ble_start();
                try_at=tick+2000;
                radio_deadline=tick+6000;
            }
            if (!ctl.paused) pad_radio_tick(power>=POWER_DARK,ui.battery,ui.charging);
        }
        p_imu_report_t imu=ui.standard_hw?(p_imu_report_t){.status=P_SENSOR_MISSING}
                                         :p_imu_poll(power>=POWER_DARK?IMU_OFF:IMU_PAD);
        uint64_t now=now_ms();
        ui.sensor=imu.status;
        ui.pad_calibrated=imu.calibrated;
        ui.pad_axes_valid=imu.drive.axes_valid;
        ui.pad_roll=imu.drive.roll;
        ui.pad_pitch=imu.drive.pitch;
        if (!ui.standard_hw) {
            bool radio_ok=p_ble_host_ready() || p_ble_host_connected();
            if (started && !radio_ok && now>=radio_deadline) {
                if (!p_pad_ble_stop()) esp_restart();
                started=false;
                try_at=now+1500;
            }
            if (radio_ok) radio_deadline=now+6000;
            p_pad_ble_poll((uint32_t)now,imu.status==P_SENSOR_READY,imu.calibrated,&ui.pad);
            ui.pad.failed|=!started;
        }
        bool changed=ctl.generation!=ui.pad.generation || ctl.linked!=ui.pad.linked;
        controller_sync(&ctl,&ui.pad,now);
        read_keys(now,changed);
        ctrl_action_t action=controller_tick(&ctl,now);
        ui.pressed=ctl.pressed;
        ui.pad_hold_since=ctl.held_since;
        ui.pad_exit_hint=ctl.hint;
        ui.install_error=now<error_until;
        if (action==CTRL_DISCONNECT && !pad_radio_disconnect()) ctl.paused=false;
        ui.paused=ctl.paused;
        if (action==CTRL_INSTALL) {
            ui.installing=true;
            if (pad_screen_flush(&ui,now,90)) {
                vTaskDelay(pdMS_TO_TICKS(180));
                p_installer_enter(0);
            }
            ui.installing=false;
            ui.install_error=true;
            error_until=now_ms()+3000;
        }
        if (!ui.standard_hw) {
            if (ui.pad.linked && ui.pad.slot && ui.pad.mode==PAD_COURT &&
                imu.calibrated && imu.stroke.length && (int32_t)(imu.stroke_ms-ui.pad.claimed_at)>=0 &&
                (uint32_t)now-imu.stroke_ms<250)
                send_packet(imu.stroke);
            send_packet(controller_sample(&ctl,&ui.pad,&imu.drive,now));
        }
        ctrl_power_t before=power;
        power=controller_power(&ctl,now);
        if (power==POWER_SLEEP) {
            if (xSemaphoreTake(gauge_lock,0)==pdTRUE) {
                standby();
                xSemaphoreGive(gauge_lock);
                ctl.active_at=now_ms();
                power=POWER_ACTIVE;
            } else power=POWER_DARK;
        }
        if (now>=next_paint || changed || before!=power || action!=CTRL_NONE) {
            pad_screen_send(&ui,now,power==POWER_ACTIVE?90:power==POWER_DIM?18:0);
            next_paint=now+(power>=POWER_DARK?1000:ui.pad.slot||ctl.pressed?40:100);
        }
        vTaskDelay(pdMS_TO_TICKS(ui.pad.linked?5:15));
    }
}
