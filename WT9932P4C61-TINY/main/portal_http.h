/**
 * @file portal_http.h
 * @brief HTTP service accessible on the factory setup AP.
 */
#pragma once

#include "esp_http_server.h"
#include "esp_netif.h"

typedef struct {
    char ssid[33];
    char password[64];
} portal_credentials_t;

typedef void (*portal_submit_t)(const portal_credentials_t *credentials);

/** Start serving local provisioning and OS connectivity checks on the AP interface. */
esp_err_t portal_http_start(esp_netif_t *netif, esp_ip4_addr_t ip, portal_submit_t submit, httpd_handle_t *server);
