// components/bsp/include/bsp_display.h
// ST7789P3 240x320 显示:SPI 面板初始化 + 厂商专属寄存器 + LEDC 背光调光。
#pragma once

#include "esp_err.h"
#include "esp_lcd_types.h"
#include <stdbool.h>
#include <stdint.h>

// 初始化 SPI 总线、面板、厂商寄存器、背光 LEDC。成功后屏幕已上电但内容未定。
esp_err_t bsp_display_init(void);

// 取底层面板句柄。想直接 esp_lcd_panel_draw_bitmap 画,或接 LVGL 以外的 GUI 时用。
// 未初始化返回 NULL。
esp_lcd_panel_handle_t bsp_display_panel(void);

// 取底层 panel io 句柄(LVGL 接入需要)。未初始化返回 NULL。
esp_lcd_panel_io_handle_t bsp_display_io(void);

// 背光亮度 0..100(%)。LEDC PWM,0=全灭。
void bsp_display_backlight(uint8_t percent);

// ---------------------------------------------------------------------------
// 跨重启热交接(主程序 <-> 安装器)。面板有独立供电,重启时保留显存与点亮状态;
// 黑屏来自背光随 LEDC 复位熄灭,以及新程序初始化时的 SWRESET。
// handoff: 在 esp_restart() 前调用,且画面已完整送出、不会再有新的 SPI 刷屏。
//   排空 SPI 后把背光固定为常亮,并锁住背光/CS/SCLK/MOSI/DC 引脚电平(复位不清除)。
// adopt: 在 bsp_display_init() 前调用。仅当背光引脚确实处于锁定状态时生效:
//   释放总线引脚(CS 先置高),背光保持锁定,init 跳过 SWRESET,沿用面板上的旧画面。
//   之后第一次 bsp_display_backlight(>0) 设好占空比后才释放背光锁。
// 交接期间背光为 100%,直到新程序画完第一帧。
// ---------------------------------------------------------------------------
void bsp_display_handoff(void);
bool bsp_display_adopt(void);

// ---------------------------------------------------------------------------
esp_err_t bsp_display_sleep(void);
esp_err_t bsp_display_wake(void);
void bsp_display_sleep_hold(void);
void bsp_display_sleep_unhold(void);
