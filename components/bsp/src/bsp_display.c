// components/bsp/src/bsp_display.c
// 移植自 trae_card/components/platform/platform_esp32/src/disp_st7789.c
#include "bsp_display.h"
#include "bsp_pins.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_vendor.h"
#include "esp_log.h"
#include "hal/gpio_ll.h"
#include "soc/gpio_struct.h"
#include "soc/rtc_cntl_reg.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_heap_caps.h"
#include <string.h>

static const char *TAG = "bsp_disp";

static esp_lcd_panel_handle_t    s_panel;
static esp_lcd_panel_io_handle_t s_io;
static bool                      s_bl_ready;
static bool                      s_adopted, s_bl_held;

// ---------------------------------------------------------------------------
// ST7789P3 厂商专属初始化序列(porch / power / gamma)。
// 这些是【面板厂给的参考例程 TFT_init() 里的值】,不是 ST7789 通用默认值 ——
// 换面板必须找对应厂商要新的一份,照抄这份大概率显示异常。
//
// 以下四条由 esp_lcd 内置驱动完成,故此处不重复:
//   0x11 SLPOUT / 0x3A COLMOD → esp_lcd_panel_init()
//   0x21 INVON                → esp_lcd_panel_invert_color()
//   0x29 DISPON               → esp_lcd_panel_disp_on_off()
//   0x36 MADCTL               → esp_lcd_panel_mirror()(⚠ 别再手动写 0x36,会被它覆盖)
// ---------------------------------------------------------------------------
typedef struct {
    uint8_t  cmd;
    uint8_t  data[16];
    uint8_t  len;
    uint16_t delay_ms;
} st_init_cmd_t;

static const st_init_cmd_t ST7789P3_CMDS[] = {
    {0xB2, {0x05, 0x05, 0x00, 0x33, 0x33}, 5, 0},   // PORCTRL 帧率 porch
    {0xB7, {0x35}, 1, 0},                            // GCTRL 栅极
    {0xBB, {0x21}, 1, 0},                            // VCOMS
    {0xC0, {0x2C}, 1, 0},                            // LCMCTRL
    {0xC2, {0x01}, 1, 0},                            // VDVVRHEN
    {0xC3, {0x0B}, 1, 0},                            // VRHS
    {0xC4, {0x20}, 1, 0},                            // VDVSET
    {0xC6, {0x0F}, 1, 0},                            // FRCTRL2 60Hz 点反转
    {0xD0, {0xA7, 0xA1}, 2, 0},                      // PWCTRL1
    {0xD0, {0xA4, 0xA1}, 2, 0},                      // PWCTRL1(参考例程重发,覆盖上一条)
    {0xD6, {0xA1}, 1, 0},
    {0xE0, {0xD0, 0x04, 0x08, 0x0A, 0x09, 0x05, 0x2D, 0x43,
            0x49, 0x09, 0x16, 0x15, 0x26, 0x2B}, 14, 0},   // PVGAMCTRL 正伽马
    {0xE1, {0xD0, 0x03, 0x09, 0x0A, 0x0A, 0x06, 0x2E, 0x44,
            0x40, 0x3A, 0x15, 0x15, 0x26, 0x2A}, 14, 10},  // NVGAMCTRL 负伽马
};

static void backlight_init(void) {
    if (BSP_LCD_BL < 0) { ESP_LOGW(TAG, "背光引脚未接 MCU,亮度不可调"); return; }
    ledc_timer_config_t t = {
        .speed_mode      = BSP_BL_LEDC_MODE,
        .timer_num       = BSP_BL_LEDC_TIMER,
        .duty_resolution = BSP_BL_LEDC_RES,
        .freq_hz         = BSP_BL_LEDC_FREQ_HZ,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    esp_err_t e = ledc_timer_config(&t);
    if (e != ESP_OK) { ESP_LOGE(TAG, "ledc_timer_config 失败: %s", esp_err_to_name(e)); return; }

    ledc_channel_config_t ch = {
        .gpio_num   = BSP_LCD_BL,
        .speed_mode = BSP_BL_LEDC_MODE,
        .channel    = BSP_BL_LEDC_CHANNEL,
        .timer_sel  = BSP_BL_LEDC_TIMER,
        .duty       = 0,
        .hpoint     = 0,
    };
    e = ledc_channel_config(&ch);
    if (e != ESP_OK) { ESP_LOGE(TAG, "ledc_channel_config 失败: %s", esp_err_to_name(e)); return; }

    s_bl_ready = true;
    ESP_LOGI(TAG, "背光 LEDC 就绪 gpio=%d", BSP_LCD_BL);
}

esp_err_t bsp_display_init(void) {
    if (s_panel) return ESP_OK;
    if (s_adopted) gpio_deep_sleep_hold_dis();   // 背光继续锁定,直到首次设置亮度
    else bsp_display_sleep_unhold();

    spi_bus_config_t bus = {
        .mosi_io_num = BSP_LCD_MOSI,
        .sclk_io_num = BSP_LCD_SCLK,
        .miso_io_num = -1, .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = BSP_LCD_W * 16 * 2,
    };
    esp_err_t e = spi_bus_initialize(BSP_LCD_SPI_HOST, &bus, SPI_DMA_CH_AUTO);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "SPI 总线初始化失败 (%s) —— 检查 MOSI=GPIO%d / SCLK=GPIO%d 是否冲突",
                 esp_err_to_name(e), BSP_LCD_MOSI, BSP_LCD_SCLK);
        return e;
    }

    esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = BSP_LCD_CS,
        .dc_gpio_num = BSP_LCD_DC,
        .pclk_hz = BSP_LCD_PCLK_HZ,
        .spi_mode = BSP_LCD_SPI_MODE,
        .lcd_cmd_bits = 8, .lcd_param_bits = 8,
        .trans_queue_depth = 3,
    };
    e = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)BSP_LCD_SPI_HOST, &io_cfg, &s_io);
    if (e != ESP_OK) { ESP_LOGE(TAG, "panel_io 创建失败: %s", esp_err_to_name(e)); return e; }

    esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = BSP_LCD_RST,          // -1 → SWRESET 软复位
        .rgb_ele_order  = LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    e = esp_lcd_new_panel_st7789(s_io, &dev, &s_panel);
    if (e != ESP_OK) { ESP_LOGE(TAG, "面板创建失败: %s", esp_err_to_name(e)); return e; }

    // 热交接时面板已点亮且配置完好,跳过 SWRESET/SLPOUT/厂商重初始化以避免闪黑和 100ms 停顿。
    if (!s_adopted) {
        esp_lcd_panel_reset(s_panel);
        esp_lcd_panel_init(s_panel);    // SLPOUT / COLMOD / RAMCTRL

        for (size_t i = 0; i < sizeof(ST7789P3_CMDS) / sizeof(ST7789P3_CMDS[0]); i++) {
            const st_init_cmd_t *c = &ST7789P3_CMDS[i];
            esp_err_t r = esp_lcd_panel_io_tx_param(s_io, c->cmd, c->data, c->len);
            if (r != ESP_OK) ESP_LOGE(TAG, "厂商初始化命令 0x%02X 失败: %s", c->cmd, esp_err_to_name(r));
            if (c->delay_ms) vTaskDelay(pdMS_TO_TICKS(c->delay_ms));
        }
    }

    esp_lcd_panel_invert_color(s_panel, BSP_LCD_INVERT_COLOR);   // 0x21 / 0x20
    esp_lcd_panel_mirror(s_panel, false, false);                 // 0x36 MADCTL:本板不需镜像(XY 双镜像 = 画面 180°)
    esp_lcd_panel_set_gap(s_panel, 0, 0);

    // 冷启动先将整屏 GRAM 填黑再开启 DISPON,避免未初始化显存或底部残影在首帧亮背光时闪白。
    if (!s_adopted) {
        const int strip_h = 16;
        uint16_t *blk = heap_caps_calloc((size_t)BSP_LCD_W * strip_h, sizeof(uint16_t), MALLOC_CAP_DMA);
        if (blk) {
            for (int y = 0; y < BSP_LCD_H; y += strip_h) {
                int y2 = (y + strip_h < BSP_LCD_H) ? (y + strip_h) : BSP_LCD_H;
                (void)esp_lcd_panel_draw_bitmap(s_panel, 0, y, BSP_LCD_W, y2, blk);
            }
            // 参数命令 0x29 (DISPON) 会等待前面所有颜色 DMA 排空后再释放缓冲。
            esp_lcd_panel_disp_on_off(s_panel, true);
            heap_caps_free(blk);
        } else {
            esp_lcd_panel_disp_on_off(s_panel, true);
        }
    } else {
        esp_lcd_panel_disp_on_off(s_panel, true);                // 0x29 DISPON
    }

    backlight_init();
    ESP_LOGI(TAG, "显示就绪 %dx%d%s", BSP_LCD_W, BSP_LCD_H, s_adopted ? "(热交接)" : "");
    return ESP_OK;
}

esp_lcd_panel_handle_t bsp_display_panel(void) { return s_panel; }

esp_lcd_panel_io_handle_t bsp_display_io(void) { return s_io; }

void bsp_display_backlight(uint8_t percent) {
    if (!s_bl_ready) return;
    if (percent > 100) percent = 100;
    uint32_t max_duty = (1u << BSP_BL_LEDC_RES) - 1u;
    uint32_t duty = (max_duty * percent) / 100u;
    ledc_set_duty(BSP_BL_LEDC_MODE, BSP_BL_LEDC_CHANNEL, duty);
    ledc_update_duty(BSP_BL_LEDC_MODE, BSP_BL_LEDC_CHANNEL);
    // 热交接的背光锁在 PWM 已就位后才释放,中间不会出现熄灭。
    if (s_bl_held && percent > 0) { gpio_hold_dis(BSP_LCD_BL); s_bl_held = false; }
}

static const int handoff_bus[] = { BSP_LCD_CS, BSP_LCD_SCLK, BSP_LCD_MOSI, BSP_LCD_DC };
void bsp_display_handoff(void) {
    if (!s_panel || !s_io || !s_bl_ready || BSP_LCD_BL < 0) return;
    // 参数命令会先等所有排队的刷屏 DMA 完成;DISPON 对已点亮的面板无副作用。
    (void)esp_lcd_panel_io_tx_param(s_io, 0x29, NULL, 0);
    // 低速 LEDC 的空闲电平要到下一个 PWM 周期才生效,立刻锁存会随机锁在 PWM 低电平,
    // 整个重启期间背光熄灭。先把引脚切成普通 GPIO 输出高电平,再锁存确定的电平。
    gpio_set_level(BSP_LCD_BL, 1);
    gpio_config_t bl = { .pin_bit_mask = 1ULL << BSP_LCD_BL, .mode = GPIO_MODE_OUTPUT };
    (void)gpio_config(&bl);
    gpio_set_level(BSP_LCD_BL, 1);
    gpio_hold_en(BSP_LCD_BL);
    for (unsigned i = 0; i < sizeof handoff_bus / sizeof handoff_bus[0]; i++)
        if (GPIO_IS_VALID_OUTPUT_GPIO(handoff_bus[i])) gpio_hold_en(handoff_bus[i]);
    ESP_LOGI(TAG, "画面交接:背光与总线已锁定");
}
bool bsp_display_adopt(void) {
    if (s_panel || BSP_LCD_BL < 0 || BSP_LCD_BL <= GPIO_NUM_5) return false;
    ESP_LOGI(TAG, "画面交接检查 reset=%d dig_hold=0x%08lx pad_hold=0x%08lx iso=0x%08lx", (int)esp_reset_reason(),
             (unsigned long)REG_READ(RTC_CNTL_DIG_PAD_HOLD_REG), (unsigned long)REG_READ(RTC_CNTL_PAD_HOLD_REG),
             (unsigned long)REG_READ(RTC_CNTL_DIG_ISO_REG));
    bool bl_held = gpio_ll_is_digital_io_hold(&GPIO, BSP_LCD_BL);
    bool bus_held = gpio_ll_is_digital_io_hold(&GPIO, BSP_LCD_SCLK) &&
                    gpio_ll_is_digital_io_hold(&GPIO, BSP_LCD_MOSI);
    if (!bl_held && !bus_held) { ESP_LOGW(TAG, "未检测到画面交接锁定,按冷启动初始化"); return false; }
    if (!bl_held) {
        gpio_set_level(BSP_LCD_BL, 1);
        gpio_config_t bl = { .pin_bit_mask = 1ULL << BSP_LCD_BL, .mode = GPIO_MODE_OUTPUT };
        (void)gpio_config(&bl);
        gpio_set_level(BSP_LCD_BL, 1);
        gpio_hold_en(BSP_LCD_BL);
    }
    // CS 先以普通 GPIO 输出高电平,再释放总线引脚,面板不会把悬空电平当成命令。
    gpio_set_level(BSP_LCD_CS, 1);
    gpio_config_t cs = { .pin_bit_mask = 1ULL << BSP_LCD_CS, .mode = GPIO_MODE_OUTPUT };
    (void)gpio_config(&cs);
    gpio_set_level(BSP_LCD_CS, 1);
    for (unsigned i = 0; i < sizeof handoff_bus / sizeof handoff_bus[0]; i++)
        if (GPIO_IS_VALID_OUTPUT_GPIO(handoff_bus[i])) gpio_hold_dis(handoff_bus[i]);
    s_adopted = s_bl_held = true;
    ESP_LOGI(TAG, "接管上一程序的画面");
    return true;
}

// LVGL must be suspended with its mutex held. Parameter commands drain
// outstanding SPI color transactions. No panel/DMA resource is freed.
esp_err_t bsp_display_sleep(void) {
    if (!s_panel || !s_io) return ESP_ERR_INVALID_STATE;
    bsp_display_backlight(0);
    if (s_bl_held) { gpio_hold_dis(BSP_LCD_BL); s_bl_held = false; }
    esp_err_t e = esp_lcd_panel_disp_on_off(s_panel, false);
    if (e != ESP_OK) return e;
    vTaskDelay(pdMS_TO_TICKS(20));
    e = esp_lcd_panel_io_tx_param(s_io, 0x10, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_LOGI(TAG, "panel SLPIN result=%s", esp_err_to_name(e));
    return e;
}
esp_err_t bsp_display_wake(void) {
    if (!s_panel || !s_io) return ESP_ERR_INVALID_STATE;
    bsp_display_sleep_unhold();
    esp_err_t e = esp_lcd_panel_io_tx_param(s_io, 0x11, NULL, 0);
    if (e != ESP_OK) return e;
    vTaskDelay(pdMS_TO_TICKS(120));
    return esp_lcd_panel_disp_on_off(s_panel, true);
}
static const int sleep_pins[] = {
    BSP_LCD_BL, BSP_LCD_CS, BSP_LCD_SCLK, BSP_LCD_MOSI, BSP_LCD_DC
};
static const int sleep_high_pins[] = {
    BSP_LCD_CS, BSP_LCD_SCLK, BSP_LCD_MOSI
};
static uint32_t s_saved_func_out[3];
static bool s_spi_mux_saved;

void bsp_display_sleep_hold(void) {
    // Stop LEDC at deterministic idle low (still resumable via ledc_set_duty/update_duty
    // if deep sleep is rejected) and pull DC low before latching all display lines.
    if (s_bl_ready && BSP_LCD_BL >= 0) {
        (void)ledc_stop(BSP_BL_LEDC_MODE, BSP_BL_LEDC_CHANNEL, 0);
    }
    if (GPIO_IS_VALID_OUTPUT_GPIO(BSP_LCD_DC)) {
        (void)gpio_set_level(BSP_LCD_DC, 0);
    }
    // ESP32-C3 Strapping Redline: LCD_SCLK (GPIO8) and LCD_MOSI (GPIO9) are boot
    // strapping pins. Never hold them LOW (SPI Mode 0 idle / SLPIN LSB = 0), or
    // ROM sampling GPIO9=0 on an unexpected reset locks the chip in download mode.
    // Explicitly drive CS/SCLK/MOSI HIGH (equipotential with ST7789 3.3V VDDIO,
    // zero leakage) and preserve SPI output mux in case deep sleep is cancelled.
    for (unsigned i = 0; i < sizeof sleep_high_pins / sizeof sleep_high_pins[0]; i++) {
        int pin = sleep_high_pins[i];
        if (!GPIO_IS_VALID_OUTPUT_GPIO(pin)) continue;
        s_saved_func_out[i] = GPIO.func_out_sel_cfg[pin].val;
        (void)gpio_hold_dis(pin);
        (void)gpio_reset_pin(pin);
        (void)gpio_set_direction(pin, GPIO_MODE_OUTPUT);
        (void)gpio_set_level(pin, 1);
    }
    s_spi_mux_saved = true;
    for (unsigned i = 0; i < sizeof sleep_pins / sizeof sleep_pins[0]; i++)
        if (GPIO_IS_VALID_OUTPUT_GPIO(sleep_pins[i]))
            gpio_hold_en(sleep_pins[i]);
    gpio_deep_sleep_hold_en();
}
void bsp_display_sleep_unhold(void) {
    gpio_deep_sleep_hold_dis();
    for (unsigned i = 0; i < sizeof sleep_pins / sizeof sleep_pins[0]; i++)
        if (GPIO_IS_VALID_OUTPUT_GPIO(sleep_pins[i]))
            gpio_hold_dis(sleep_pins[i]);
    if (s_spi_mux_saved) {
        for (unsigned i = 0; i < sizeof sleep_high_pins / sizeof sleep_high_pins[0]; i++) {
            int pin = sleep_high_pins[i];
            if (GPIO_IS_VALID_OUTPUT_GPIO(pin)) {
                GPIO.func_out_sel_cfg[pin].val = s_saved_func_out[i];
            }
        }
        s_spi_mux_saved = false;
    }
}
