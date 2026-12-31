/* Motion Controller: read-only production checks. No NVS, flash or provisioning API.
 * A requested test runs on a separate boot before the game owns the peripherals.
 * Audio routines follow FoloToy's selftest_rgb565_ref and passport_selftest. */
#include "diagnostics.h"
#include "bsp_audio.h"
#include "bsp_button.h"
#include "bsp_display.h"
#include "bsp_i2c.h"
#include "bsp_pins.h"
#include "bsp_qmi8658a.h"
#include "passport_selftest_audio.h"
#include "driver/usb_serial_jtag.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define FT_REQUEST 0x54535044u
#define FT_DONE    0x454E4450u
static RTC_NOINIT_ATTR volatile uint32_t request;

static bool get_mac(uint8_t mac[6], char sn[13]) {
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK || (mac[0] & 1)) return false;
    snprintf(sn, 13, "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return strcmp(sn, "000000000000") != 0;
}

static void command(const char *line) {
    uint8_t m[6];
    char sn[13], reply[216];
    bool enter = !strcasecmp(line, "at+factory_test");
    if (enter || !strcasecmp(line, "at")) {
        strcpy(reply, enter ? "+OK\r\n" : "OK\r\n");
    } else if (!get_mac(m, sn)) {
        strcpy(reply, "ERROR\r\n");
    } else if (!strcasecmp(line, "at+config=?")) {
        int imu = bsp_qmi8658a_probe_id(); // Read WHO_AM_I without resetting the live sampler.
        snprintf(reply, sizeof(reply),
                 "+CONFIG: sn=%s,key=-,hw=P-20,imu=%d\r\n"
                 "Config file contents: {\"sn\":\"%s\",\"hw\":\"P-20\",\"imu\":%d}\r\nOK\r\n",
                 sn, imu, sn, imu);
    } else if (!strcasecmp(line, "at+sn=?")) {
        snprintf(reply, sizeof(reply), "+SN: %s\r\nOK\r\n", sn);
    } else if (!strcasecmp(line, "at+mac=?")) {
        snprintf(reply, sizeof(reply), "+MAC: %02x:%02x:%02x:%02x:%02x:%02x\r\nOK\r\n",
                 m[0], m[1], m[2], m[3], m[4], m[5]);
    } else {
        strcpy(reply, "ERROR\r\n");
    }
    usb_serial_jtag_write_bytes(reply, strlen(reply), pdMS_TO_TICKS(80));
    if (enter) {
        vTaskDelay(pdMS_TO_TICKS(100));
        request = FT_REQUEST;
        esp_restart();
    }
}

static void at_task(void *arg) {
    (void)arg;
    char line[32];
    size_t len = 0;
    bool reject = false;
    for (;;) {
        uint8_t c;
        if (usb_serial_jtag_read_bytes(&c, 1, portMAX_DELAY) != 1) {
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }
        if (c == '\r' || c == '\n') {
            line[len] = 0;
            if (len && !reject) command(line);
            len = 0;
            reject = false;
        } else if (len == sizeof(line) - 1 || c < 32 || c > 126) {
            reject = true; // never execute a suffix of a malformed line
        } else if (!reject) {
            line[len++] = (char)c;
        }
    }
}

static int read_key(void) {
    static const int windows[3][2] = BSP_BTN_MV_TABLE;
    int mv = bsp_button_read_mv();
    for (int k = 0; k < 3; k++)
        if (mv >= windows[k][0] && mv < windows[k][1]) return k;
    return mv < 0 ? -2 : -1;
}

#define FT_TONE_MAG_MIN     300
#define FT_TEST_VOL         80
#define FT_VOICE_DAC_REG32  0xCC /* Tuned clean loud (+6.5 dB, zero clipping) */
#define FT_BEEP_DAC_REG32   0xC8 /* Clean crisp 2000 Hz key beep (+4.5 dB) */

static int64_t now_ms(void) { return esp_timer_get_time() / 1000LL; }
static void play_test_mode_voice(void) {
    if (bsp_audio_init() != ESP_OK) return;
    if (bsp_audio_set_format(P_SELFTEST_VOICE_SAMPLE_RATE, 16, 1) != ESP_OK) return;
    (void)bsp_audio_set_volume(100);
    (void)bsp_audio_set_dac_vol_raw(FT_VOICE_DAC_REG32);
    int16_t chunk[512];
    size_t off = 0;
    while (off < P_SELFTEST_VOICE_SAMPLES) {
        size_t n = P_SELFTEST_VOICE_SAMPLES - off;
        if (n > 512) n = 512;
        memcpy(chunk, &s_selftest_test_mode_pcm[off], n * sizeof(int16_t));
        if (bsp_audio_write(chunk, n * sizeof(int16_t)) != ESP_OK) break;
        off += n;
    }
    memset(chunk, 0, sizeof(chunk));
    (void)bsp_audio_write(chunk, sizeof(chunk));
    (void)bsp_audio_close();
}

static int run_audio_loopback(int *out_mag, int *out_peak) {
    *out_mag = 0;
    *out_peak = 0;

    if (bsp_audio_init() != ESP_OK) return -1;
    const uint32_t hz = 8000;
    if (bsp_audio_set_format(hz, 16, 1) != ESP_OK) return -2;
    (void)bsp_audio_set_volume(FT_TEST_VOL);

    const size_t CHUNK = 512;
    int16_t *tone = malloc(CHUNK * sizeof(int16_t));
    int16_t *mic  = malloc(CHUNK * sizeof(int16_t));
    if (!tone || !mic) {
        free(tone);
        free(mic);
        (void)bsp_audio_close();
        return -3;
    }

    const float dphase = 2.0f * (float)M_PI * 1000.0f / (float)hz;
    float phase = 0.0f;
    for (size_t i = 0; i < CHUNK; i++) {
        tone[i] = (int16_t)(2000.0 * sinf(phase));
        phase += dphase;
        if (phase >= 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
    }

    /* Flush ~0.25s stale RX buffer */
    for (size_t done = 0; done < hz / 4; done += CHUNK) {
        if (bsp_audio_read(mic, CHUNK * sizeof(int16_t)) != ESP_OK) break;
    }

    const float coeff = 2.0f * cosf(dphase);
    float g1 = 0.0f, g2 = 0.0f;
    int peak = 0;
    size_t nsamp = 0;
    const size_t total = hz * 300u / 1000u;

    for (size_t off = 0; off < total; off += CHUNK) {
        if (bsp_audio_write(tone, CHUNK * sizeof(int16_t)) != ESP_OK) {
            free(tone); free(mic); (void)bsp_audio_close();
            return -5;
        }
        if (bsp_audio_read(mic, CHUNK * sizeof(int16_t)) != ESP_OK) {
            free(tone); free(mic); (void)bsp_audio_close();
            return -4;
        }
        for (size_t i = 0; i < CHUNK; i++) {
            float x = (float)mic[i];
            float g0 = x + coeff * g1 - g2;
            g2 = g1;
            g1 = g0;
            int v = mic[i] < 0 ? -mic[i] : mic[i];
            if (v > peak) peak = v;
        }
        nsamp += CHUNK;
    }

    int mag = 0;
    if (nsamp > 0) {
        float power = g1 * g1 + g2 * g2 - coeff * g1 * g2;
        if (power < 0.0f) power = 0.0f;
        mag = (int)(2.0f * sqrtf(power) / (float)nsamp);
    }

    free(tone);
    free(mic);
    (void)bsp_audio_close();

    *out_mag = mag;
    *out_peak = peak;
    return 0;
}
static bool s_key_beep_ready = false;

static void key_beep_open(void) {
    s_key_beep_ready = false;
    if (bsp_audio_init() != ESP_OK) return;
    if (bsp_audio_set_format(16000, 16, 1) != ESP_OK) return;
    (void)bsp_audio_set_volume(100);
    (void)bsp_audio_set_dac_vol_raw(FT_BEEP_DAC_REG32);
    s_key_beep_ready = true;
}

static void key_beep_close(void) {
    if (!s_key_beep_ready) return;
    s_key_beep_ready = false;
    (void)bsp_audio_close();
}

/* Crisp 2000 Hz / 65 ms key-press "Di" beep with 4 ms fade-in/out. */
static void play_key_beep(void) {
    if (!s_key_beep_ready) return;
    const uint32_t hz = 16000;
    const size_t total = (size_t)(hz * 65u / 1000u);
    const size_t fade = (size_t)(hz * 4u / 1000u);
    const float dphase = 2.0f * (float)M_PI * 2000.0f / (float)hz;
    int16_t buf[256];
    float phase = 0.0f;
    size_t sent = 0;
    while (sent < total) {
        size_t n = total - sent;
        if (n > 256) n = 256;
        for (size_t i = 0; i < n; i++) {
            size_t idx = sent + i;
            float env = 1.0f;
            if (idx < fade) env = (float)idx / (float)fade;
            else if (idx >= total - fade) env = (float)(total - 1u - idx) / (float)fade;
            buf[i] = (int16_t)(22000.0f * env * sinf(phase));
            phase += dphase;
            if (phase >= 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
        }
        if (bsp_audio_write(buf, n * sizeof(int16_t)) != ESP_OK) break;
        sent += n;
    }
    int16_t pad[160] = {0};
    (void)bsp_audio_write(pad, sizeof(pad));
}

static void play_beep_note(float freq_hz, uint32_t ms, uint8_t volume) {
    const uint32_t hz = 8000;
    if (bsp_audio_set_format(hz, 16, 1) != ESP_OK) return;
    (void)bsp_audio_set_volume(volume);
    if (volume >= 100) (void)bsp_audio_set_dac_vol_raw(FT_BEEP_DAC_REG32);

    int16_t buf[256];
    size_t total = (size_t)hz * ms / 1000u;
    float dphase = freq_hz > 0.0f ? (2.0f * (float)M_PI * freq_hz / (float)hz) : 0.0f;
    float phase = 0.0f;
    size_t sent = 0;
    while (sent < total) {
        size_t n = total - sent;
        if (n > 256) n = 256;
        for (size_t i = 0; i < n; i++) {
            if (freq_hz <= 0.0f) {
                buf[i] = 0;
            } else {
                buf[i] = (int16_t)(18000.0f * sinf(phase));
                phase += dphase;
                if (phase >= 2.0f * (float)M_PI) phase -= 2.0f * (float)M_PI;
            }
        }
        if (bsp_audio_write(buf, n * sizeof(int16_t)) != ESP_OK) break;
        sent += n;
    }
}

static void play_pass_chime(void) {
    /* Ascending C6 -> E6 -> G6 (matches official TONE_PASS_OK) */
    play_beep_note(1046.5f, 80, 100);
    play_beep_note(1318.5f, 80, 100);
    play_beep_note(1568.0f, 120, 100);
    (void)bsp_audio_close();
}

static void play_fail_alarm(void) {
    /* Urgent double high beep C7 - pause - C7 (matches official TONE_FAIL_ALARM) */
    play_beep_note(2093.0f, 120, 100);
    play_beep_note(0.0f, 70, 100);
    play_beep_note(2093.0f, 120, 100);
    (void)bsp_audio_close();
}

/* Wait until boot-held key is released so it doesn't accidentally confirm DISP red screen. */
static int next_key(int64_t deadline) {
    unsigned samples = 0;
    int last = -2;
    bool released = false;
    while (now_ms() < deadline) {
        int k = read_key();
        samples = k == last ? samples + 1 : 1;
        last = k;
        if (samples >= 3 && k == -1) released = true;
        if (released && k >= 0 && samples >= 3) {
            play_key_beep();
            return k;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return -1;
}

/* Each glyph is five columns, bit zero at the top. */
static const uint8_t glyph[59][5] = {
    ['0'-32]={62,81,73,69,62}, ['1'-32]={0,66,127,64,0}, ['2'-32]={66,97,81,73,70},
    ['3'-32]={33,65,69,75,49}, ['4'-32]={24,20,18,127,16}, ['5'-32]={39,69,69,69,57},
    ['6'-32]={60,74,73,73,48}, ['7'-32]={1,113,9,5,3}, ['8'-32]={54,73,73,73,54},
    ['9'-32]={6,73,73,41,30}, ['.'-32]={0,96,96,0,0}, ['/'-32]={32,16,8,4,2},
    ['A'-32]={126,9,9,9,126}, ['B'-32]={127,73,73,73,54}, ['C'-32]={62,65,65,65,34},
    ['D'-32]={127,65,65,34,28}, ['E'-32]={127,73,73,73,65}, ['F'-32]={127,9,9,9,1},
    ['G'-32]={62,65,73,73,122}, ['H'-32]={127,8,8,8,127}, ['I'-32]={0,65,127,65,0},
    ['J'-32]={32,64,65,63,1}, ['K'-32]={127,8,20,34,65}, ['L'-32]={127,64,64,64,64},
    ['M'-32]={127,2,12,2,127}, ['N'-32]={127,4,8,16,127}, ['O'-32]={62,65,65,65,62},
    ['P'-32]={127,9,9,9,6}, ['Q'-32]={62,65,81,33,94}, ['R'-32]={127,9,25,41,70},
    ['S'-32]={38,73,73,73,50}, ['T'-32]={1,1,127,1,1}, ['U'-32]={63,64,64,64,63},
    ['V'-32]={31,32,64,32,31}, ['W'-32]={63,64,56,64,63}, ['X'-32]={99,20,8,20,99},
    ['Y'-32]={3,4,120,4,3}, ['Z'-32]={97,81,73,69,67}
};
static SemaphoreHandle_t dma;
static uint16_t *pixels;

static bool IRAM_ATTR completed(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *ev, void *ctx) {
    (void)io; (void)ev;
    BaseType_t wake = pdFALSE;
    xSemaphoreGiveFromISR((SemaphoreHandle_t)ctx, &wake);
    return wake == pdTRUE;
}

static bool paint(uint16_t color, const char *lines[20]) {
    if (!pixels) return false;
    for (int row = 0; row < 20; ++row) {
        for (int i = 0; i < 240 * 16; ++i) pixels[i] = __builtin_bswap16(color);
        if (lines && lines[row]) {
            const char *text = lines[row];
            int n = strlen(text);
            if (n > 20) n = 20;
            for (int i = 0; i < n; ++i) {
                int c = text[i];
                if (c >= 'a' && c <= 'z') c -= 32;
                if (c < 32 || c > 'Z') continue;
                int left = 120 - 6*n + 12*i;
                for (int y = 0; y < 14; ++y)
                    for (int x = 0; x < 10; ++x)
                        if (glyph[c - 32][x / 2] & (1 << (y / 2)))
                            pixels[(y + 1) * 240 + left + x] = row == 18 ? 0xCF7B : 0xFFFF;
            }
        }
        if (esp_lcd_panel_draw_bitmap(bsp_display_panel(), 0, row*16, 240, row*16+16, pixels) != ESP_OK ||
            xSemaphoreTake(dma, pdMS_TO_TICKS(500)) != pdTRUE) {
            pixels = NULL; // don't reuse a possibly outstanding DMA buffer before reset
            return false;
        }
    }
    bsp_display_backlight(90);
    return true;
}

/* CW2017 register read only. Avoid normal initialization, which may update its profile. */
static bool read_battery(int *soc, int *mv) {
    i2c_device_config_t cfg = {.device_address=BSP_I2C_CW2017_ADDR,
        .dev_addr_length=I2C_ADDR_BIT_LEN_7, .scl_speed_hz=100000};
    i2c_master_dev_handle_t dev = NULL;
    if (i2c_master_bus_add_device(bsp_i2c_bus(), &cfg, &dev) != ESP_OK) return false;
    uint8_t reg = 2, values[4];
    bool ok = i2c_master_transmit_receive(dev, &reg, 1, values, 4, 60) == ESP_OK;
    if (ok) {
        *soc = values[2];
        *mv = (((values[0] & 63) << 8) + values[1]) * 3125 / 10000;
    }
    i2c_master_bus_rm_device(dev);
    return ok;
}

static bool resource_ok(void) {
    uint32_t hash = 2166136261u;
    const uint8_t *pcm = (const uint8_t *)s_selftest_test_mode_pcm;
    for (size_t i = 0; i < sizeof(s_selftest_test_mode_pcm); i++)
        hash = (hash ^ pcm[i]) * 16777619u;
    return hash == 0x0a90bc5cu;
}

static const char *result(bool pass) { return pass ? "PASS" : "FAIL"; }

static void selftest(void) {
    const char *version = esp_app_get_description()->version;
    printf("\r\n+TEST:SELFTEST,begin,fw=%s\r\n", version);
    fflush(stdout);
    bool resource = resource_ok();
    if (resource) play_test_mode_voice();
    dma = xSemaphoreCreateBinary();
    esp_lcd_panel_io_callbacks_t callbacks = {.on_color_trans_done = completed};
    if (dma && esp_lcd_panel_io_register_event_callbacks(bsp_display_io(), &callbacks, dma) == ESP_OK)
        pixels = heap_caps_malloc(240 * 16 * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    const char *screen[20] = {[1]="MOTION TEST", [4]="AUDIO LOOPBACK", [18]=version};
    bool disp = paint(0x0863, screen);
    uint8_t mac[6];
    char sn[13];
    bool id = get_mac(mac, sn);
    esp_reset_reason_t rr = esp_reset_reason();
    bool info = esp_get_free_heap_size() >= 20000 && rr != ESP_RST_PANIC &&
                rr != ESP_RST_BROWNOUT && rr != ESP_RST_INT_WDT && rr != ESP_RST_TASK_WDT;
    int soc = -1, mv = -1, mag = 0, peak = 0;
    bool cw = read_battery(&soc, &mv);
    bool es = i2c_master_probe(bsp_i2c_bus(), BSP_I2C_ES8311_ADDR, 50) == ESP_OK;
    bool imu = bsp_qmi8658a_probe_id();
    bool i2c = es && cw && imu;
    bool batt = cw && soc >= 1 && soc <= 100 && mv >= 2800 && mv <= 4500;
    int ret = es ? run_audio_loopback(&mag, &peak) : -1;
    bool audio = ret == 0 && mag >= FT_TONE_MAG_MIN;
    printf("+TEST:INFO,ver=%s,%s\r\n", version, result(info));
    printf("+TEST:I2C,es8311=%d,cw2017=%d,qmi=%d,%s\r\n", es, cw, imu, result(i2c));
    printf("+TEST:AUDIO,ret=%d,tone_mag=%d,peak=%d,%s\r\n", ret, mag, peak, result(audio));
    printf("+TEST:BATT,soc=%d,mv=%d,%s\r\n", soc, mv, result(batt));
    printf("+TEST:IMU,present=%d,%s\r\n", imu, result(imu));
    printf("+TEST:ID,source=efuse,%s\r\n", result(id));
    printf("+TEST:ASSET,voice=%s,%s\r\n", result(resource), result(resource));
    fflush(stdout);
    if (es) key_beep_open();
    screen[4]="RED GREEN BLUE";
    screen[7]="OK TO ACCEPT";
    screen[9]="UP TO FAIL";
    disp = paint(0x0863, screen) && disp;
    vTaskDelay(pdMS_TO_TICKS(1800));
    static const uint16_t rgb[] = {0xF800, 0x07E0, 0x001F};
    for (int i=0; i < 3 && disp; ++i)
        disp = paint(rgb[i], NULL) && next_key(now_ms()+30000) == BSP_BTN_OK;
    printf("+TEST:DISP,%s\r\n", result(disp));
    fflush(stdout);
    screen[4]="PRESS EACH TWICE";
    screen[7]=screen[9]=NULL;
    char counts[20];
    screen[8]=counts;
    int keys[3]={0};
    int64_t deadline = now_ms()+20000;
    bool btn = false;
    while (now_ms() < deadline) {
        snprintf(counts, sizeof(counts), "UP %c  DN %c  OK %c", '0'+keys[0], '0'+keys[1], '0'+keys[2]);
        if (!paint(0x0863,screen)) disp=false;
        int k = next_key(deadline);
        if (k < 0) break;
        if (keys[k] < 2) keys[k]++;
        if (keys[0]+keys[1]+keys[2]==6) { btn=true; break; }
    }
    key_beep_close();
    bool passed[] = {info,i2c,audio,batt,imu,id,resource,disp,btn};
    const char *labels[] = {"INFO","I2C","AUDIO","BATT","IMU","EFUSE ID","VOICE DATA","DISP","BTN"};
    char rows[9][20];
    int fails=0;
    for (int i=0; i<9; i++) {
        fails += !passed[i];
        snprintf(rows[i], sizeof(rows[i]), "%-11s %s",labels[i], result(passed[i]));
        screen[i+4] = rows[i];
    }
    printf("+TEST:BTN,%s\r\n+TEST:RESULT,%s,fails=%d\r\n", result(btn),result(!fails),fails);
    fflush(stdout);
    screen[1]=result(!fails);
    screen[15]="RESTART IN 8 SEC";
    paint(fails ? 0x6002 : 0x02A7,screen);
    if (es && bsp_audio_init()==ESP_OK) {
        if (fails) play_fail_alarm(); else play_pass_chime();
    }
    vTaskDelay(pdMS_TO_TICKS(8000));
    request=FT_DONE;
    esp_restart();
}

void diagnostics_boot(bool allow_key) {
    uint32_t reason = esp_reset_reason() == ESP_RST_SW ? request : 0;
    request=0;
    int held=0;
    if (allow_key && reason != FT_REQUEST && reason != FT_DONE) {
        for (int i=0; i<5; i++) {
            held += read_key() == BSP_BTN_OK;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    if (reason==FT_REQUEST || held>=3) selftest();
    usb_serial_jtag_driver_config_t cfg = USB_SERIAL_JTAG_DRIVER_CONFIG_DEFAULT();
    cfg.rx_buffer_size=256;
    cfg.tx_buffer_size=512;
    if (!usb_serial_jtag_is_driver_installed() && usb_serial_jtag_driver_install(&cfg)!=ESP_OK) {
        puts("Factory USB unavailable");
        return;
    }
    if (xTaskCreate(at_task,"pad_at",3072,NULL,2,NULL)!=pdPASS)
        puts("Factory AT task unavailable");
}
