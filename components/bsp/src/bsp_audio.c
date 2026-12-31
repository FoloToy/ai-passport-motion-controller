// components/bsp/src/bsp_audio.c
// 移植自 trae_card/components/platform/platform_esp32/src/audio_es8311.c
#include "bsp_audio.h"
#include "bsp_i2c.h"
#include "bsp_pins.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "es8311_codec.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "bsp_audio";

static esp_codec_dev_handle_t s_dev;
static const audio_codec_ctrl_if_t *s_ctrl;
static i2s_chan_handle_t      s_tx, s_rx;
// 记录当前已打开的格式,用于判断"要不要 close 重开"(见头文件里的坑说明)。
static uint32_t s_hz;
static uint8_t  s_bits, s_ch;
static bool     s_opened;
// esp_codec_dev_open can enable data and retain its own opened flags before
// returning an error. Keep that partial stream owned until close succeeds.
static bool     s_close_pending;
static bool     s_needs_pre_enable;
static bool     s_pins_held;

static const i2s_std_gpio_config_t s_i2s_gpio_cfg = {
    .mclk = BSP_I2S_MCLK, .bclk = BSP_I2S_BCLK, .ws = BSP_I2S_WS,
    .dout = BSP_I2S_DOUT, .din = BSP_I2S_DIN,
    .invert_flags = { .mclk_inv = false, .bclk_inv = false, .ws_inv = false },
};

typedef struct {
    uint8_t reg;
    uint8_t value;
} es_reg_value_t;

// Everest ES8311 power-down 序列，对齐标准版 P-10 实测低功耗配置：
// REG45 bit0=1 关闭 BCLK/LRCK 内部上拉，避免深睡期间板级下拉漏电。
static const es_reg_value_t ES8311_SUSPEND_SEQ[] = {
    {0x32, 0x00}, {0x17, 0x00}, {0x0E, 0xFF}, {0x12, 0x02},
    {0x14, 0x00}, {0x0D, 0xFA}, {0x15, 0x00}, {0x02, 0x10},
    {0x00, 0x00}, {0x00, 0x1F}, {0x01, 0x30}, {0x01, 0x00},
    {0x45, 0x01}, {0x0D, 0xFC}, {0x02, 0x00},
};

static const es_reg_value_t ES8311_SUSPEND_CHECK[] = {
    {0x00, 0x1F}, {0x01, 0x00}, {0x0D, 0xFC},
    {0x0E, 0xFF}, {0x12, 0x02}, {0x45, 0x01},
};

static int es_reg_write(const audio_codec_ctrl_if_t *ctrl, i2c_master_dev_handle_t raw,
                        uint8_t reg, uint8_t value) {
    if (ctrl && ctrl->write_reg) {
        return ctrl->write_reg(ctrl, reg, 1, &value, 1);
    }
    if (!raw) return -1;
    uint8_t buf[2] = { reg, value };
    return i2c_master_transmit(raw, buf, sizeof(buf), 100) == ESP_OK ? 0 : -1;
}

static int es_reg_read(const audio_codec_ctrl_if_t *ctrl, i2c_master_dev_handle_t raw,
                       uint8_t reg, uint8_t *value) {
    *value = 0;
    if (ctrl && ctrl->read_reg) {
        return ctrl->read_reg(ctrl, reg, 1, value, 1);
    }
    if (!raw) return -1;
    return i2c_master_transmit_receive(raw, &reg, 1, value, 1, 100) == ESP_OK ? 0 : -1;
}

static bool es_force_suspend_once(const audio_codec_ctrl_if_t *ctrl, i2c_master_dev_handle_t raw) {
    for (size_t i = 0; i < sizeof(ES8311_SUSPEND_SEQ) / sizeof(ES8311_SUSPEND_SEQ[0]); i++) {
        const es_reg_value_t *rv = &ES8311_SUSPEND_SEQ[i];
        int r = es_reg_write(ctrl, raw, rv->reg, rv->value);
        if (r != 0) {
            ESP_LOGE(TAG, "ES8311 休眠写失败 reg=0x%02X val=0x%02X ret=%d",
                     rv->reg, rv->value, r);
            return false;
        }
    }

    for (size_t i = 0; i < sizeof(ES8311_SUSPEND_CHECK) / sizeof(ES8311_SUSPEND_CHECK[0]); i++) {
        const es_reg_value_t *rv = &ES8311_SUSPEND_CHECK[i];
        uint8_t actual = 0;
        int r = es_reg_read(ctrl, raw, rv->reg, &actual);
        // ES8311 datasheet rev10 p18 仅定义 REG0E bit6:2，写 0xFF 实机回读 0x7F。
        uint8_t mask = rv->reg == 0x0E ? 0x7C : 0xFF;
        if (r != 0 || (actual & mask) != (rv->value & mask)) {
            ESP_LOGE(TAG, "ES8311 休眠校验失败 reg=0x%02X expect=0x%02X actual=0x%02X ret=%d",
                     rv->reg, rv->value, actual, r);
            return false;
        }
    }
    return true;
}

// Only RUNNING channels may be disabled. REGISTERED/READY channels can be
// deleted directly, including when initialization failed halfway through.
static void i2s_init_cleanup(bool tx_running, bool rx_running) {
    if (s_rx) {
        if (rx_running) i2s_channel_disable(s_rx);
        i2s_del_channel(s_rx);
        s_rx = NULL;
    }
    if (s_tx) {
        if (tx_running) i2s_channel_disable(s_tx);
        i2s_del_channel(s_tx);
        s_tx = NULL;
    }
}

static esp_err_t i2s_full_duplex_init(void) {
    bool tx_running = false, rx_running = false;
    i2s_chan_config_t chan = {
        .id = BSP_I2S_PORT,
        .role = I2S_ROLE_MASTER,
        .dma_desc_num = 6,
        .dma_frame_num = 240,
        .auto_clear_after_cb = true,
        .auto_clear_before_cb = false,
        .intr_priority = 0,
    };
    esp_err_t e = i2s_new_channel(&chan, &s_tx, &s_rx);
    if (e != ESP_OK) { ESP_LOGE(TAG, "i2s_new_channel 失败: %s", esp_err_to_name(e)); goto fail; }

    // 这里的采样率只用于建通道;实际速率由 esp_codec_dev_open() 按需重配。
    i2s_std_config_t std = {
        .clk_cfg = {
            .sample_rate_hz = 16000,
            .clk_src = I2S_CLK_SRC_DEFAULT,
            .ext_clk_freq_hz = 0,
            .mclk_multiple = I2S_MCLK_MULTIPLE_256,
        },
        .slot_cfg = {
            .data_bit_width = I2S_DATA_BIT_WIDTH_16BIT,
            .slot_bit_width = I2S_SLOT_BIT_WIDTH_AUTO,
            .slot_mode = I2S_SLOT_MODE_STEREO,
            .slot_mask = I2S_STD_SLOT_BOTH,
            .ws_width = I2S_DATA_BIT_WIDTH_16BIT,
            .ws_pol = false,
            .bit_shift = true,
            .left_align = true,
            .big_endian = false,
            .bit_order_lsb = false,
        },
        .gpio_cfg = s_i2s_gpio_cfg,
    };
    if ((e = i2s_channel_init_std_mode(s_tx, &std)) != ESP_OK) {
        ESP_LOGE(TAG, "i2s tx 初始化失败: %s", esp_err_to_name(e)); goto fail;
    }
    if ((e = i2s_channel_init_std_mode(s_rx, &std)) != ESP_OK) {
        ESP_LOGE(TAG, "i2s rx 初始化失败: %s", esp_err_to_name(e)); goto fail;
    }
    // esp_codec_dev_open 内部重配前会先 i2s_channel_disable,而 disable 要求通道处于
    // RUNNING;刚 init 的通道是 READY,会打一条 "channel has not been enabled yet" 错误日志。
    // 这里先 enable 一次让那次 disable 合法(此时 codec 未配,不出声)。
    if ((e = i2s_channel_enable(s_tx)) != ESP_OK) goto fail;
    tx_running = true;
    if ((e = i2s_channel_enable(s_rx)) != ESP_OK) goto fail;
    rx_running = true;
    return ESP_OK;

fail:
    i2s_init_cleanup(tx_running, rx_running);
    return e;
}

esp_err_t bsp_audio_init(void) {
    if (s_dev) return ESP_OK;

    esp_err_t e = bsp_i2c_init();
    if (e != ESP_OK) return e;

    const audio_codec_ctrl_if_t *ctrl = NULL;
    const audio_codec_data_if_t *data = NULL;
    const audio_codec_gpio_if_t *gpio = NULL;
    const audio_codec_if_t *codec = NULL;
    bool i2s_ready = false;

    ctrl = audio_codec_new_i2c_ctrl(&(audio_codec_i2c_cfg_t){
        .port = BSP_I2C_PORT,
        .addr = BSP_I2C_ES8311_ADDR << 1,   // 该接口要 8 位地址形式
        .bus_handle = bsp_i2c_bus(),
    });
    if (!ctrl) {
        ESP_LOGE(TAG, "ES8311 控制口创建失败 —— 用 bsp_i2c_scan() 确认 0x%02X 是否应答;"
                      "检查 SDA=GPIO%d / SCL=GPIO%d 接线与 codec 供电",
                 BSP_I2C_ES8311_ADDR, BSP_I2C_SDA, BSP_I2C_SCL);
        e = ESP_FAIL;
        goto fail;
    }

    if ((e = i2s_full_duplex_init()) != ESP_OK) goto fail;
    i2s_ready = true;

    data = audio_codec_new_i2s_data(&(audio_codec_i2s_cfg_t){
        .port = BSP_I2S_PORT, .tx_handle = s_tx, .rx_handle = s_rx,
    });
    if (!data) { ESP_LOGE(TAG, "I2S 数据口创建失败"); e = ESP_FAIL; goto fail; }

    gpio = audio_codec_new_gpio();
    if (!gpio) { ESP_LOGE(TAG, "codec GPIO 创建失败"); e = ESP_FAIL; goto fail; }

    codec = es8311_codec_new(&(es8311_codec_cfg_t){
        .ctrl_if     = ctrl,
        .gpio_if     = gpio,
        .codec_mode  = ESP_CODEC_DEV_WORK_MODE_BOTH,
        .pa_pin      = BSP_I2S_PA_CTRL,
        .pa_reverted = false,
        .master_mode = false,          // MCU I2S 为 master,codec 为 slave
        .use_mclk    = true,
        .hw_gain     = { .pa_voltage = 5.0f, .codec_dac_voltage = 3.3f },
        // ⚠ 单声道纯麦克风录音必须为 true。false 会让驱动写 REG44=0x58 进入
        //   ADCL+DACR 参考模式,单声道读到的那一路是 DAC 参考 → 【录音恒为 0】。
        .no_dac_ref  = true,
    });
    if (!codec) { ESP_LOGE(TAG, "es8311_codec_new 失败"); e = ESP_FAIL; goto fail; }

    s_dev = esp_codec_dev_new(&(esp_codec_dev_cfg_t){
        .dev_type = ESP_CODEC_DEV_TYPE_IN_OUT,
        .codec_if = codec,
        .data_if  = data,
    });
    if (!s_dev) { ESP_LOGE(TAG, "esp_codec_dev_new 失败"); e = ESP_FAIL; goto fail; }

    s_ctrl = ctrl;
    ESP_LOGI(TAG, "ES8311 就绪");
    return ESP_OK;

fail:
    s_ctrl = NULL;
    // These interfaces are borrowed, not owned, by codec/dev. Release the
    // codec before its GPIO/control dependencies, and data before I2S handles.
    if (codec) audio_codec_delete_codec_if(codec);
    if (gpio) audio_codec_delete_gpio_if(gpio);
    if (data) audio_codec_delete_data_if(data);
    i2s_init_cleanup(i2s_ready, i2s_ready);
    if (ctrl) audio_codec_delete_ctrl_if(ctrl);
    return e;
}

esp_err_t bsp_audio_set_format(uint32_t hz, uint8_t bits, uint8_t ch) {
    if (!s_dev) return ESP_ERR_INVALID_STATE;
    if (s_opened && !s_close_pending && s_hz == hz && s_bits == bits && s_ch == ch)
        return ESP_OK;

    if ((s_opened || s_close_pending) && bsp_audio_close() != ESP_OK)
        return ESP_FAIL;
    if (s_needs_pre_enable) {
        // close leaves channels READY; open's reconfiguration first disables
        // them, so preserve the existing pre-enable workaround.
        if (s_tx) i2s_channel_enable(s_tx);
        if (s_rx) i2s_channel_enable(s_rx);
        s_needs_pre_enable = false;
    }

    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = bits,
        .channel = ch,
        .channel_mask = ESP_CODEC_DEV_MAKE_CHANNEL_MASK(0),
        .sample_rate = hz,
        .mclk_multiple = 0,          // 0 → 驱动按默认 256xfs 取 MCLK
    };
    int r = esp_codec_dev_open(s_dev, &fs);
    if (r != 0) {
        s_opened = false;
        s_close_pending = true;
        // The library has already set its input/output-opened flags before
        // codec set_fs/enable may fail. Without this rollback, its next open
        // returns success immediately and never configures the new format.
        (void)bsp_audio_close();
        ESP_LOGE(TAG, "esp_codec_dev_open 失败: %d", r);
        return ESP_FAIL;
    }

    // ⚠ open 之后【不要】手动覆写 ES8311 的时钟分频寄存器(REG01~06):
    //   驱动已按采样率与 MCLK 精确算好,覆写会导致 ADC/DAC 时序错乱、录音回放全是杂音。
    //   这里只设麦克风模拟 PGA 增益。
    esp_codec_dev_set_in_gain(s_dev, 30.0f);

    s_opened = true; s_hz = hz; s_bits = bits; s_ch = ch;
    ESP_LOGI(TAG, "codec 打开 %luHz/%ubit/%uch", (unsigned long)hz, bits, ch);
    return ESP_OK;
}

esp_err_t bsp_audio_write(const void *pcm, size_t bytes) {
    if (!s_dev || !s_opened || s_close_pending) return ESP_ERR_INVALID_STATE;
    return esp_codec_dev_write(s_dev, (void *)pcm, bytes) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t bsp_audio_read(void *pcm, size_t bytes) {
    if (!s_dev || !s_opened || s_close_pending) return ESP_ERR_INVALID_STATE;
    return esp_codec_dev_read(s_dev, pcm, bytes) == 0 ? ESP_OK : ESP_FAIL;
}

esp_err_t bsp_audio_close(void) {
    int r;

    if (!s_dev || (!s_opened && !s_close_pending)) return ESP_OK;
    s_close_pending = true;
    r = esp_codec_dev_close(s_dev);
    if (r != 0) {
        ESP_LOGE(TAG, "esp_codec_dev_close 失败: %d", r);
        return ESP_FAIL;
    }
    s_opened = false;
    s_close_pending = false;
    s_needs_pre_enable = true;
    // esp_codec_dev 内部 es8311_suspend() 写 REG45=0x00；补写 0x01 关闭 BCLK/LRCK 内部上拉。
    if (s_ctrl && s_ctrl->write_reg) {
        uint8_t gp = 0x01;
        (void)s_ctrl->write_reg(s_ctrl, 0x45, 1, &gp, 1);
    }
    return ESP_OK;
}

esp_err_t bsp_audio_set_volume(uint8_t percent) {
    if (!s_dev || !s_opened || s_close_pending) return ESP_ERR_INVALID_STATE;
    if (percent > 100U) return ESP_ERR_INVALID_ARG;
    if (esp_codec_dev_set_out_vol(s_dev, percent) != 0) return ESP_FAIL;
    // esp_codec_dev1.6.x discards codec->set_vol's I2C error. Verify the DAC
    // register so an unwritten volume is never acknowledged as audible output.
    // Bound to the ES8311 config above:3.3V DAC/5V PA,0dB PA gain; default
    // curve0=-96dB,1..100=-49.5..0dB; REG32=-95.5..32dB in0.5dB steps.
    // Driver truncation yields reg=98+percent(nonzero), reg6(mute).
    int actual = -1;
    int expected = percent ? 98 + percent : 6;
    if (esp_codec_dev_read_reg(s_dev, 0x32, &actual) != 0 || actual != expected) {
        ESP_LOGE(TAG, "DAC volume verify failed: %u%% expected=0x%02x actual=0x%02x",
                 percent, expected, actual);
        return ESP_FAIL;
    }
    return ESP_OK;
}

esp_err_t bsp_audio_set_dac_vol_raw(uint8_t reg32) {
    if (!s_dev || !s_opened || s_close_pending || !s_ctrl || !s_ctrl->write_reg)
        return ESP_ERR_INVALID_STATE;
    uint8_t v = reg32;
    if (s_ctrl->write_reg(s_ctrl, 0x32, 1, &v, 1) != 0) return ESP_FAIL;
    return ESP_OK;
}

esp_err_t bsp_audio_sleep(void) {
    if (s_dev && (s_opened || s_close_pending)) {
        (void)bsp_audio_close();
    }

    const audio_codec_ctrl_if_t *ctrl = (s_ctrl && s_ctrl->write_reg && s_ctrl->read_reg) ? s_ctrl : NULL;
    i2c_master_dev_handle_t raw_dev = NULL;
    if (!ctrl) {
        if (bsp_i2c_init() != ESP_OK || !bsp_i2c_bus()) {
            ESP_LOGE(TAG, "ES8311 休眠跳过: I2C 未就绪");
            return ESP_FAIL;
        }
        i2c_device_config_t dc = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address  = BSP_I2C_ES8311_ADDR,
            .scl_speed_hz    = 100000,
        };
        if (i2c_master_bus_add_device(bsp_i2c_bus(), &dc, &raw_dev) != ESP_OK) {
            ESP_LOGE(TAG, "ES8311 临时 I2C 句柄创建失败");
            return ESP_FAIL;
        }
    }

    bool suspended = false;
    for (int attempt = 1; attempt <= 2 && !suspended; attempt++) {
        suspended = es_force_suspend_once(ctrl, raw_dev);
        if (!suspended && attempt == 1) {
            ESP_LOGW(TAG, "ES8311 休眠未确认，5ms 后重试");
            vTaskDelay(pdMS_TO_TICKS(5));
        }
    }
    if (raw_dev) {
        (void)i2c_master_bus_rm_device(raw_dev);
    }

    // 若音频初始化过但从未打开过流，预启用的 I2S 时钟仍在运行；完成寄存器 power-down 后再停时钟。
    if (s_dev && !s_opened && !s_needs_pre_enable) {
        if (s_tx) (void)i2s_channel_disable(s_tx);
        if (s_rx) (void)i2s_channel_disable(s_rx);
        s_needs_pre_enable = true;
    }

    if (suspended) {
        ESP_LOGI(TAG, "ES8311 已强制休眠并通过寄存器校验");
        return ESP_OK;
    }
    ESP_LOGE(TAG, "ES8311 强制休眠失败");
    return ESP_FAIL;
}

void bsp_audio_sleep_hold(void) {
    static const int i2s_pins[] = {
        BSP_I2S_MCLK, BSP_I2S_BCLK, BSP_I2S_WS, BSP_I2S_DOUT, BSP_I2S_DIN
    };
    uint64_t mask = 0;
    for (size_t i = 0; i < sizeof(i2s_pins) / sizeof(i2s_pins[0]); i++) {
        if (GPIO_IS_VALID_GPIO(i2s_pins[i])) mask |= 1ULL << i2s_pins[i];
    }
    if (!mask) return;
    const gpio_config_t io = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t r = gpio_config(&io);
    if (r != ESP_OK) ESP_LOGW(TAG, "I2S 引脚切高阻失败: %s", esp_err_to_name(r));
    s_pins_held = true;
}

void bsp_audio_sleep_unhold(void) {
    if (!s_pins_held) return;
    s_pins_held = false;
    if (s_dev && !s_opened) {
        if (s_tx) (void)i2s_channel_reconfig_std_gpio(s_tx, &s_i2s_gpio_cfg);
        if (s_rx) (void)i2s_channel_reconfig_std_gpio(s_rx, &s_i2s_gpio_cfg);
    }
}
