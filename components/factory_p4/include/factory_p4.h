/**
 * @file factory_p4.h
 * @brief Entry point and optional radio controls for the P4 factory dashboard.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef enum {
    FACTORY_WIFI_OFFLINE,
    FACTORY_WIFI_CONNECTING,
    FACTORY_WIFI_CONNECTED,
    FACTORY_WIFI_PROVISIONING,
    FACTORY_WIFI_FAILED,
} factory_wifi_state_t;

/** @brief Snapshot owned by the caller. AP fields are populated while provisioning. */
typedef struct {
    factory_wifi_state_t state;
    char detail[92];
    char utc[24];
    char ap_ssid[33];
    char ap_password[13];
    uint8_t ap_channel;
    char ap_url[sizeof("http://255.255.255.255")];
} factory_wifi_status_t;

typedef struct {
    /** Start the radio worker after the local peripherals have been tested. */
    void (*start)(void);
    /** Request a configuration AP from the button polling task. */
    void (*provision)(void);
    /** Copy the radio state and the corresponding connection details. */
    void (*status)(factory_wifi_status_t *out);
} factory_radio_t;

/** @brief Run peripheral diagnostics and service the dashboard in the calling task.
 * @param radio Static optional radio interface, or NULL for a standalone P4.
 */
void factory_p4_run(const factory_radio_t *radio);
