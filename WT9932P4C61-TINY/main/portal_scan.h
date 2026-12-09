/**
 * @file portal_scan.h
 * @brief On-demand C61 Wi-Fi scan for the setup portal.
 */
#pragma once

#include "esp_event.h"
#include "esp_http_server.h"

/** HTTP GET /scan. An explicit refresh uses /scan?refresh=1. */
esp_err_t portal_scan_get(httpd_req_t *req);

/** Register once for WIFI_EVENT_SCAN_DONE on the default event loop. */
void portal_scan_done(void *arg, esp_event_base_t base, int32_t id, void *event_data);

/** Clear cached results while the HTTP server is stopped and before leaving APSTA. */
void portal_scan_reset(void);
