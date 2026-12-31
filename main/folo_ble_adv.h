#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * FoloToy AI Passport v2.0 Unified BLE Advertising & MSD Identity Specification.
 *
 * Primary ADV_IND packet (21 bytes used out of 31-byte BLE 4.x limit, 10 bytes spare):
 *   [0..2]   Flags (0x02, 0x01, 0x06)
 *   [3..6]   Complete 16-bit Service UUID (0x03, 0x03, uuid_lo, uuid_hi)
 *   [7..20]  14-byte FoloToy Manufacturer Specific Data (0x0D, 0xFF, ...)
 *
 * The 6-byte SN field MUST carry chip eFuse ESP_MAC_WIFI_STA (base MAC +0),
 * so wireless clients can discover device identity without connecting or reading cardid.
 */

#define FOLO_BLE_UUID16_APP          0xFFE0u
#define FOLO_BLE_UUID16_RECOVERY     0xFFF0u
#define FOLO_BLE_VENDOR_MAGIC        0xF010u
#define FOLO_BLE_MSD_PROTO_V2        0x02u

typedef enum {
    FOLO_HW_MODEL_P10_STANDARD = 0x01,
    FOLO_HW_MODEL_P20_MOTION   = 0x02,
    FOLO_HW_MODEL_B2B_CUSTOM   = 0x10,
} folo_hw_model_t;

typedef enum {
    FOLO_RUN_MODE_IDLE      = 0x00,
    FOLO_RUN_MODE_EXCHANGE  = 0x01,
    FOLO_RUN_MODE_RECOVERY  = 0x02,
    FOLO_RUN_MODE_SELFTEST  = 0x03,
} folo_run_mode_t;

/* 12-byte MSD payload following AD header (len=0x0D, type=0xFF) */
typedef struct __attribute__((packed)) {
    uint16_t vendor_magic;  /* Little-endian 0xF010 (bytes: 0x10, 0xF0) */
    uint8_t  proto_ver;     /* FOLO_BLE_MSD_PROTO_V2 (0x02) */
    uint8_t  hw_model;      /* folo_hw_model_t */
    uint8_t  run_mode;      /* folo_run_mode_t */
    uint8_t  sn_wifi_mac[6];/* esp_read_mac(ESP_MAC_WIFI_STA) raw 6 bytes */
    uint8_t  batt_flags;    /* bits[6:0]=SOC 0..100 (127=unknown), bit[7]=charging */
} folo_ble_msd_payload_t;

/* Full 14-byte AD structure (len + type + 12-byte payload) */
typedef struct __attribute__((packed)) {
    uint8_t ad_len;         /* Always 0x0D (13) */
    uint8_t ad_type;        /* Always 0xFF (Manufacturer Specific Data) */
    folo_ble_msd_payload_t payload;
} folo_ble_msd_ad_t;

/* Standard 21-byte primary ADV_IND frame (leaves 10 bytes spare inside 31-byte limit) */
typedef struct __attribute__((packed)) {
    uint8_t flags[3];       /* {0x02, 0x01, 0x06} */
    uint8_t uuid16_ad[4];   /* {0x03, 0x03, uuid_lo, uuid_hi} */
    folo_ble_msd_ad_t msd;  /* 14 bytes */
} folo_ble_adv_frame_t;

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(folo_ble_msd_payload_t) == 12, "FoloToy MSD payload must be 12 bytes");
_Static_assert(sizeof(folo_ble_msd_ad_t) == 14, "FoloToy MSD AD element must be 14 bytes");
_Static_assert(sizeof(folo_ble_adv_frame_t) == 21, "FoloToy primary ADV frame must be 21 bytes");
#endif

static inline uint8_t folo_ble_pack_batt_flags(int soc_percent, bool charging) {
    uint8_t soc = (soc_percent < 0 || soc_percent > 100) ? 127u : (uint8_t)soc_percent;
    return (uint8_t)(soc | (charging ? 0x80u : 0x00u));
}

static inline void folo_ble_build_adv_frame(
    folo_ble_adv_frame_t *out,
    uint16_t service_uuid16,
    folo_hw_model_t hw_model,
    folo_run_mode_t run_mode,
    const uint8_t wifi_sta_mac[6],
    int soc_percent,
    bool charging
) {
    if (!out || !wifi_sta_mac) {
        return;
    }
    out->flags[0] = 0x02u;
    out->flags[1] = 0x01u;
    out->flags[2] = 0x06u;

    out->uuid16_ad[0] = 0x03u;
    out->uuid16_ad[1] = 0x03u;
    out->uuid16_ad[2] = (uint8_t)(service_uuid16 & 0xFFu);
    out->uuid16_ad[3] = (uint8_t)((service_uuid16 >> 8) & 0xFFu);

    out->msd.ad_len = (uint8_t)(1u + sizeof(folo_ble_msd_payload_t)); /* 0x0D */
    out->msd.ad_type = 0xFFu;
    out->msd.payload.vendor_magic = FOLO_BLE_VENDOR_MAGIC;
    out->msd.payload.proto_ver = FOLO_BLE_MSD_PROTO_V2;
    out->msd.payload.hw_model = (uint8_t)hw_model;
    out->msd.payload.run_mode = (uint8_t)run_mode;
    memcpy(out->msd.payload.sn_wifi_mac, wifi_sta_mac, 6);
    out->msd.payload.batt_flags = folo_ble_pack_batt_flags(soc_percent, charging);
}

#ifdef __cplusplus
}
#endif
