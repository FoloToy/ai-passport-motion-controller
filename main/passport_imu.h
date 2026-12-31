#pragma once
#include "passport_pad.h"
#include "passport_imu_cal.h"
typedef enum { IMU_OFF, IMU_PAD } p_imu_mode_t;
typedef struct {
    p_sensor_status_t status;
    uint32_t stroke_ms;
    bool calibrated;
    p_pad_packet_t stroke;
    p_pad_drive_t drive;
} p_imu_report_t;
void p_imu_set_calibration(const p_imu_cal_t *cal);
p_imu_report_t p_imu_poll(p_imu_mode_t mode);
bool p_imu_latest_pad(p_pad_drive_t *out);
bool p_imu_stop(void);
