// components/bsp/include/bsp_audio.h
// ES8311 音频 codec:I2C 走控制口(复用 bsp_i2c 的共享总线),I2S 走全双工数据口。
#pragma once

#include "esp_err.h"
#include <stddef.h>
#include <stdint.h>

// 初始化 codec 与 I2S。内部会调 bsp_i2c_init()(幂等),无需外部先调。
esp_err_t bsp_audio_init(void);

// 设置采样格式。同格式重复调用是廉价的(直接复用已打开的 codec)。
//
// ⚠ 这里有个必须绕开的坑:esp_codec_dev_open() 在 codec【已打开】时会直接返回 OK 且
//   【不重新配置采样率】。若不先 close,16kHz 播完再播 8kHz 会以 16k 时钟送出 ——
//   音调和速度都快一倍。故本函数在格式变化时先 close 再 open。
esp_err_t bsp_audio_set_format(uint32_t hz, uint8_t bits, uint8_t ch);

// 播放 / 录音。bytes 为字节数(16bit 单声道时 = 采样数 x 2)。
esp_err_t bsp_audio_write(const void *pcm, size_t bytes);
esp_err_t bsp_audio_read(void *pcm, size_t bytes);

// 关闭当前音频流并让 codec 回到低功耗状态。之后仍可再次 set_format() 播放。
// 失败时保留待关闭状态，必须重试；失败的 open 也会显式回滚，回滚失败仍保留所有权。
// esp_codec_dev 1.6.0 本身不传播底层 enable(false) 的错误；这里保证重试其可见错误。
esp_err_t bsp_audio_close(void);

// 输出音量 0..100(%)。
esp_err_t bsp_audio_set_volume(uint8_t percent);

// 直接设置 ES8311 DAC 数字增益寄存器 REG32（0xBF=0dB, 0xC6=+3.5dB, 0xFF=+32dB），
// 供产线自检以最大音量/增益播报提示音；流必须已打开。
esp_err_t bsp_audio_set_dac_vol_raw(uint8_t reg32);

// 深睡前强制下发 ES8311 power-down 序列（含 REG45=0x01 关 BCLK/LRCK 内部上拉）并回读校验，
// 同时停掉未打开音频流时可能残留的 I2S 时钟。即便开机从未播过音也能生效。
esp_err_t bsp_audio_sleep(void);

// 深睡边界将 5 根 I2S 引脚（含 RTC 域 GPIO2~5）切为无上下拉高阻输入；
// 休眠取消时由 bsp_audio_sleep_unhold() 恢复 I2S GPIO 矩阵映射。
void bsp_audio_sleep_hold(void);
void bsp_audio_sleep_unhold(void);
