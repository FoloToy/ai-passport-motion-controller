#pragma once
typedef enum {
    ESP_BLE_PWR_TYPE_CONN_HDL0 = 0,
    ESP_BLE_PWR_TYPE_DEFAULT = 9,
    ESP_BLE_PWR_TYPE_ADV = 10,
    ESP_BLE_PWR_TYPE_SCAN = 11,
} esp_ble_power_type_t;
typedef enum { ESP_PWR_LVL_P20 = 15 } esp_power_level_t;
int esp_ble_tx_power_set(esp_ble_power_type_t power_type, esp_power_level_t power_level);
