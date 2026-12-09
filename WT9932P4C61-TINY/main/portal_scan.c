/**
 * @file portal_scan.c
 * @brief Share one asynchronous Wi-Fi scan and a short-lived network list between portal clients.
 */
#include "portal_scan.h"

#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_timer.h"
#include "esp_wifi.h"

enum { MAX_RECORDS = 20, CACHE_US = 10000000, SCAN_TIMEOUT_US = 8000000 };
enum { SCAN_IDLE, SCAN_RUNNING, SCAN_READY, SCAN_FAILED };

/* Only the event flag crosses tasks. The HTTP server owns all records and timestamps. */
static atomic_int s_scan_state;
static int64_t s_started_at, s_expires_at;
static wifi_ap_record_t s_records[MAX_RECORDS];
static uint16_t s_count;

void portal_scan_done(void *arg, esp_event_base_t base, int32_t id, void *event_data)
{
    (void)arg;
    (void)base;
    (void)id;
    const wifi_event_sta_scan_done_t *done = event_data;
    int running = SCAN_RUNNING;
    atomic_compare_exchange_strong(&s_scan_state, &running, done && done->status == 0 ? SCAN_READY : SCAN_FAILED);
}

void portal_scan_reset(void)
{
    const int previous = atomic_exchange(&s_scan_state, SCAN_IDLE);
    if (previous == SCAN_RUNNING) {
        esp_wifi_scan_stop();
    }
    if (previous != SCAN_IDLE) {
        esp_wifi_clear_ap_list();
    }
    s_count = 0;
    s_expires_at = 0;
}

/* The web form submits UTF-8. Ignore SSIDs which cannot make a lossless round trip through it. */
static bool valid_utf8(const uint8_t *text)
{
    while (*text) {
        const uint8_t lead = *text++;
        if (lead < 0x80) {
            continue;
        }
        if (lead < 0xc2 || lead > 0xf4) {
            return false;
        }
        if ((lead == 0xe0 && *text < 0xa0) || (lead == 0xed && *text > 0x9f) ||
            (lead == 0xf0 && *text < 0x90) || (lead == 0xf4 && *text > 0x8f)) {
            return false;
        }
        const unsigned int extra = lead < 0xe0 ? 1 : (lead < 0xf0 ? 2 : 3);
        for (unsigned int i = 0; i < extra; ++i) {
            if ((*text++ & 0xc0) != 0x80) {
                return false;
            }
        }
    }
    return true;
}

static esp_err_t collect_records(void)
{
    uint16_t received = MAX_RECORDS;
    esp_err_t err = esp_wifi_scan_get_ap_records(&received, s_records);
    s_count = 0;
    if (err != ESP_OK) {
        return err;
    }
    /* The driver supplies records in descending RSSI order: retain the strongest BSSID for each name. */
    for (uint16_t i = 0; i < received; ++i) {
        wifi_ap_record_t *record = &s_records[i];
        record->ssid[sizeof(record->ssid) - 1] = 0;
        if (!record->ssid[0] || !valid_utf8(record->ssid)) {
            continue;
        }
        uint16_t j = 0;
        while (j < s_count && strcmp((const char *)record->ssid, (const char *)s_records[j].ssid) != 0) {
            ++j;
        }
        if (j == s_count) {
            s_records[s_count++] = *record;
        }
    }
    return ESP_OK;
}

static void escape_ssid(char *out, const uint8_t *ssid)
{
    static const char hex[] = "0123456789abcdef";
    for (; *ssid; ++ssid) {
        unsigned int ch = *ssid;
        if (ch < 32) {
            memcpy(out, "\\u00", 4);
            out[4] = hex[ch >> 4];
            out[5] = hex[ch & 15];
            out += 6;
        } else {
            if (ch == '"' || ch == '\\') {
                *out++ = '\\';
            }
            *out++ = (char)ch;
        }
    }
    *out = 0;
}

static esp_err_t send_list(httpd_req_t *req, bool scanning)
{
    esp_err_t err = httpd_resp_sendstr_chunk(req, scanning ? "{\"scanning\":true,\"networks\":["
                                                           : "{\"scanning\":false,\"networks\":[");
    for (uint16_t i = 0; i < s_count && err == ESP_OK; ++i) {
        char ssid[6 * (sizeof(s_records[i].ssid) - 1) + 1], entry[sizeof(ssid) + 50];
        escape_ssid(ssid, s_records[i].ssid);
        snprintf(entry, sizeof(entry), "%s{\"ssid\":\"%s\",\"rssi\":%d,\"secure\":%s}", i ? "," : "",
                 ssid, (int)s_records[i].rssi, s_records[i].authmode == WIFI_AUTH_OPEN ? "false" : "true");
        err = httpd_resp_sendstr_chunk(req, entry);
    }
    if (err == ESP_OK) {
        err = httpd_resp_sendstr_chunk(req, "]}");
    }
    return err == ESP_OK ? httpd_resp_sendstr_chunk(req, NULL) : err;
}

esp_err_t portal_scan_get(httpd_req_t *req)
{
    char query[32], refresh[2];
    bool force = httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK &&
                 httpd_query_key_value(query, "refresh", refresh, sizeof(refresh)) == ESP_OK &&
                 strcmp(refresh, "1") == 0;
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    const int64_t now = esp_timer_get_time();
    int state = atomic_load(&s_scan_state);
    esp_err_t err = ESP_OK;
    if (state == SCAN_RUNNING && now - s_started_at >= SCAN_TIMEOUT_US) {
        portal_scan_reset();
        err = ESP_ERR_TIMEOUT;
    } else if (state == SCAN_READY || state == SCAN_FAILED) {
        atomic_store(&s_scan_state, SCAN_IDLE);
        err = state == SCAN_READY ? collect_records() : ESP_FAIL;
        if (err != ESP_OK) {
            esp_wifi_clear_ap_list();
        }
        s_expires_at = now + CACHE_US;
        state = SCAN_IDLE;
    } else if (state == SCAN_IDLE && (force || now >= s_expires_at)) {
        s_started_at = now;
        state = SCAN_RUNNING;
        atomic_store(&s_scan_state, SCAN_RUNNING);
        err = esp_wifi_scan_start(NULL, false);
        if (err != ESP_OK) {
            atomic_store(&s_scan_state, SCAN_IDLE);
        }
    }
    if (err != ESP_OK) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        return httpd_resp_sendstr(req, "{\"scanning\":false,\"networks\":[],\"error\":\"scan_unavailable\"}");
    }
    return send_list(req, state == SCAN_RUNNING);
}
