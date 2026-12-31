/* One low-priority renderer. Only a single pending frame can be replaced.
 * The input task never waits for a paint except at the reboot/sleep barrier. */
#include "pad_screen.h"
#include "bsp_display.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_system.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include <stdatomic.h>

typedef struct {
    pad_ui_state_t scene;
    uint64_t now;
    uint32_t serial;
    uint8_t brightness;
} display_frame_t;
static QueueHandle_t frames;
static SemaphoreHandle_t done;
static uint32_t serial;
static atomic_uint presented;
static DMA_ATTR uint16_t buffers[2][240*16];

static bool IRAM_ATTR transferred(esp_lcd_panel_io_handle_t io,esp_lcd_panel_io_event_data_t *event,void *unused) {
    (void)io; (void)event; (void)unused;
    BaseType_t wake=pdFALSE;
    xSemaphoreGiveFromISR(done,&wake);
    return wake==pdTRUE;
}
static void barrier(void) {
    if (xSemaphoreTake(done,pdMS_TO_TICKS(350))!=pdTRUE) {
        ESP_LOGE("screen","SPI timeout, aborting before DMA buffer reuse");
        esp_restart();
    }
}
static void draw(uint32_t bands) {
    unsigned turn=0;
    for (int band=0;band<20;band++) {
        if (!(bands&(1u<<band))) continue;
        uint16_t *px=buffers[turn&1];
        pad_ui_draw_strip(px,band*16,16);
        for (unsigned i=0;i<240*16;i++) px[i]=__builtin_bswap16(px[i]);
        if (turn) barrier();
        ESP_ERROR_CHECK(esp_lcd_panel_draw_bitmap(bsp_display_panel(),0,band*16,240,band*16+16,px));
        turn++;
    }
    if (turn) barrier();
}
static void render(void *unused) {
    (void)unused;
    static display_frame_t f;
    uint8_t previous=0;
    pad_ui_init();
    for (;;) {
        xQueueReceive(frames,&f,portMAX_DELAY);
        if (f.brightness) {
            pad_ui_render(&f.scene,f.now);
            draw(previous?pad_ui_dirty_bands():((1u<<20)-1));
        }
        if (f.brightness!=previous) bsp_display_backlight(f.brightness);
        previous=f.brightness;
        atomic_store(&presented,f.serial);
    }
}
esp_err_t pad_screen_init(void) {
    done=xSemaphoreCreateBinary();
    frames=xQueueCreate(1,sizeof(display_frame_t));
    if (!done || !frames) return ESP_ERR_NO_MEM;
    const esp_lcd_panel_io_callbacks_t cb={.on_color_trans_done=transferred};
    esp_err_t e=esp_lcd_panel_io_register_event_callbacks(bsp_display_io(),&cb,NULL);
    if (e!=ESP_OK) return e;
    return xTaskCreate(render,"pad_display",6144,NULL,2,NULL)==pdPASS?ESP_OK:ESP_ERR_NO_MEM;
}
void pad_screen_send(const pad_ui_state_t *m,uint64_t now,uint8_t brightness) {
    display_frame_t f={.scene=*m,.now=now,.serial=++serial,.brightness=brightness};
    xQueueOverwrite(frames,&f);
}
bool pad_screen_flush(const pad_ui_state_t *m,uint64_t now,uint8_t brightness) {
    pad_screen_send(m,now,brightness);
    for (int i=0;i<250;i++) {
        if (atomic_load(&presented)==serial) return true;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    return false;
}
