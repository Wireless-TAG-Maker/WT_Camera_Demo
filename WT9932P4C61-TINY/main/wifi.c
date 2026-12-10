/**
 * @file wifi.c
 * @brief Own the ESP-Hosted station and the button-activated configuration AP.
 */
#include "wifi.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "esp_check.h"
#include "esp_event.h"
#include "portal_http.h"
#include "portal_dns.h"
#include "portal_scan.h"
#include "dhcpserver/dhcpserver.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_random.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

#define AP_REQUEST BIT0
#define JOIN_REQUEST BIT1
#define LINK_LOST BIT2
#define GOT_ADDRESS BIT3

static const char *TAG = "c61_radio";
static TaskHandle_t s_worker;
static StaticTask_t s_task;
static StackType_t s_stack[7168 / sizeof(StackType_t)];
static StaticQueue_t s_queue;
static uint8_t s_queue_bytes[sizeof(portal_credentials_t)];
static QueueHandle_t s_submission;
static httpd_handle_t s_http;
static esp_netif_t *s_ap_netif;
static StaticEventGroup_t s_ap_events_storage;
static EventGroupHandle_t s_ap_events;
#define AP_NETIF_UP BIT0
static char s_ap_name[24];
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static factory_wifi_status_t s_status = {.state = FACTORY_WIFI_OFFLINE, .detail = FACTORY_WIFI_DETAIL_STARTING};
static void publish_status(const factory_wifi_status_t *status)
{
    portENTER_CRITICAL(&s_lock);
    s_status = *status;
    portEXIT_CRITICAL(&s_lock);
}

static void publish(factory_wifi_state_t state, factory_wifi_detail_t detail)
{
    factory_wifi_status_t update = {.state = state, .detail = detail};
    if (detail == FACTORY_WIFI_DETAIL_DISCONNECTED) {
        strlcpy(update.ap_ssid, s_ap_name, sizeof(update.ap_ssid));
    }
    publish_status(&update);
}

static void status(factory_wifi_status_t *out)
{
    portENTER_CRITICAL(&s_lock);
    *out = s_status;
    portEXIT_CRITICAL(&s_lock);
    time_t now = time(NULL);
    if (now > 1704067200) {
        struct tm utc;
        gmtime_r(&now, &utc);
        strftime(out->utc, sizeof(out->utc), "%F %T UTC", &utc);
    }
}

static esp_err_t read_credentials(portal_credentials_t *saved)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("factory_wifi", NVS_READONLY, &nvs);
    if (err == ESP_OK) {
        size_t len = sizeof(*saved);
        err = nvs_get_blob(nvs, "station", saved, &len);
        nvs_close(nvs);
        if (err == ESP_OK &&
            (len != sizeof(*saved) || !saved->ssid[0] || !memchr(saved->ssid, 0, sizeof(saved->ssid)) ||
             !memchr(saved->password, 0, sizeof(saved->password)))) {
            err = ESP_ERR_INVALID_SIZE;
        }
    }
    return err;
}

static esp_err_t save_credentials(const portal_credentials_t *saved)
{
    nvs_handle_t nvs;
    esp_err_t err = nvs_open("factory_wifi", NVS_READWRITE, &nvs);
    if (err == ESP_OK) {
        err = nvs_set_blob(nvs, "station", saved, sizeof(*saved));
        if (err == ESP_OK) {
            err = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    return err;
}

static void submit_network(const portal_credentials_t *credentials)
{
    xQueueOverwrite(s_submission, credentials);
    xTaskNotify(s_worker, JOIN_REQUEST, eSetBits);
}

static void close_portal(void)
{
    if (s_http) {
        httpd_stop(s_http);
        s_http = NULL;
    }
    portal_scan_reset();
    portal_dns_stop();
}

static esp_err_t open_portal(void)
{
    wifi_config_t ap = {0};
    size_t len = strlcpy((char *)ap.ap.ssid, s_ap_name, sizeof(ap.ap.ssid));
    ap.ap.ssid_len = len;
    ap.ap.authmode = WIFI_AUTH_WPA2_PSK;
    ap.ap.max_connection = 1;
    ap.ap.channel = 1;
    snprintf((char *)ap.ap.password, sizeof(ap.ap.password), "%08" PRIX32 "%04" PRIX32, esp_random(),
             esp_random() & UINT32_C(0xffff));
    /* Configure the hosted AP while stopped. Updating an already-running AP replaces its
     * lwIP interface, which would invalidate the interface bound by the portal listener. */
    ESP_RETURN_ON_ERROR(esp_wifi_stop(), TAG, "Stop station before setup");
    xEventGroupClearBits(s_ap_events, AP_NETIF_UP);
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_APSTA), TAG, "Enable setup AP and scanner");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap), TAG, "Configure AP");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Start configured setup AP");

    EventBits_t ready = xEventGroupWaitBits(s_ap_events, AP_NETIF_UP, pdFALSE, pdTRUE, pdMS_TO_TICKS(4000));
    ESP_RETURN_ON_FALSE(ready & AP_NETIF_UP, ESP_ERR_TIMEOUT, TAG, "Wait for AP interface");
    esp_netif_ip_info_t ip;
    ESP_RETURN_ON_ERROR(esp_netif_get_ip_info(s_ap_netif, &ip), TAG, "Read setup AP address");
    ESP_RETURN_ON_ERROR(portal_dns_start(ip.ip), TAG, "Start setup AP DNS");
    ESP_RETURN_ON_ERROR(portal_http_start(s_ap_netif, ip.ip, submit_network, &s_http), TAG, "Start setup portal");
    factory_wifi_status_t update = {.state = FACTORY_WIFI_PROVISIONING, .ap_channel = ap.ap.channel};
    strlcpy(update.ap_ssid, s_ap_name, sizeof(update.ap_ssid));
    strlcpy(update.ap_password, (const char *)ap.ap.password, sizeof(update.ap_password));
    snprintf(update.ap_url, sizeof(update.ap_url), "http://" IPSTR, IP2STR(&ip.ip));
    publish_status(&update);
    ESP_LOGI(TAG, "Setup AP %s ready; access key on display", s_ap_name);
    return ESP_OK;
}

static esp_err_t connect_station(const portal_credentials_t *cred)
{
    wifi_config_t cfg = {0};
    memcpy(cfg.sta.ssid, cred->ssid, strlen(cred->ssid));
    memcpy(cfg.sta.password, cred->password, strlen(cred->password));
    cfg.sta.threshold.authmode = cred->password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "Enable station");
    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_STA, &cfg), TAG, "Configure station");
    publish(FACTORY_WIFI_CONNECTING, FACTORY_WIFI_DETAIL_CONNECTING);
    return esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *event)
{
    (void)arg;
    (void)event;
    if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xTaskNotify(s_worker, GOT_ADDRESS, eSetBits);
    }
    if (base == WIFI_EVENT && id == WIFI_EVENT_AP_START) {
        xEventGroupSetBits(s_ap_events, AP_NETIF_UP);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_AP_STOP) {
        xEventGroupClearBits(s_ap_events, AP_NETIF_UP);
    }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xTaskNotify(s_worker, LINK_LOST, eSetBits);
    }
}

static esp_err_t init_radio(void)
{
    ESP_RETURN_ON_ERROR(nvs_flash_init(), TAG, "Open NVS");
    ESP_RETURN_ON_ERROR(esp_netif_init(), TAG, "Initialize networking");
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "Create event loop");
    ESP_RETURN_ON_FALSE(esp_netif_create_default_wifi_sta(), ESP_ERR_NO_MEM, TAG, "Create station interface");
    s_ap_netif = esp_netif_create_default_wifi_ap();
    ESP_RETURN_ON_FALSE(s_ap_netif, ESP_ERR_NO_MEM, TAG, "Create setup AP interface");
    /* Configure DHCP option 6 before the first AP_START sends any client a lease. */
    esp_netif_ip_info_t ap_ip;
    ESP_RETURN_ON_ERROR(esp_netif_get_ip_info(s_ap_netif, &ap_ip), TAG, "Read AP gateway");
    esp_netif_dns_info_t dns = {.ip = {.type = ESP_IPADDR_TYPE_V4, .u_addr.ip4 = ap_ip.ip}};
    uint8_t offer_dns = OFFER_DNS;
    ESP_RETURN_ON_ERROR(esp_netif_set_dns_info(s_ap_netif, ESP_NETIF_DNS_MAIN, &dns), TAG, "Set AP DNS");
    ESP_RETURN_ON_ERROR(esp_netif_dhcps_option(s_ap_netif, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                                               &offer_dns, sizeof(offer_dns)), TAG, "Advertise AP DNS via DHCP");
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "Start C61 link");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "Use volatile Wi-Fi config");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL),
                        TAG, "Register Wi-Fi state handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_SCAN_DONE, portal_scan_done, NULL),
                        TAG, "Register Wi-Fi scan handler");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL), TAG,
                        "Register IP handler");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "Select station mode");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Start Wi-Fi");
    uint8_t mac[6];
    ESP_RETURN_ON_ERROR(esp_wifi_get_mac(WIFI_IF_STA, mac), TAG, "Read radio MAC");
    snprintf(s_ap_name, sizeof(s_ap_name), "WT-Setup-%02X%02X%02X", mac[3], mac[4], mac[5]);
    esp_sntp_config_t time = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
    time.start = false;
    return esp_netif_sntp_init(&time);
}

static void radio_task(void *unused)
{
    (void)unused;
    /* The creator publishes the worker handle before enabling callbacks. */
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    portal_credentials_t credentials = {0};
    bool unsaved = false;
    unsigned retries = 0;
    esp_err_t err = init_radio();
    if (err != ESP_OK) {
        publish(FACTORY_WIFI_FAILED, FACTORY_WIFI_DETAIL_NO_C61);
        vTaskSuspend(NULL);
        return;
    }
    uint32_t events = read_credentials(&credentials) == ESP_OK ? JOIN_REQUEST : AP_REQUEST;
    for (;;) {
        if ((events & AP_REQUEST) && !s_http) {
            err = open_portal();
            if (err != ESP_OK) {
                close_portal();
                ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_set_mode(WIFI_MODE_STA));
                ESP_ERROR_CHECK_WITHOUT_ABORT(esp_wifi_start());
                /* Ignore the disconnect generated by switching into setup mode. */
                credentials.ssid[0] = 0;
            }
        } else if (events & JOIN_REQUEST) {
            if (s_http) {
                close_portal();
            }
            unsaved = xQueueReceive(s_submission, &credentials, 0) == pdTRUE;
            retries = 0;
            err = connect_station(&credentials);
        } else if (!s_http && (events & GOT_ADDRESS)) {
            publish(FACTORY_WIFI_CONNECTED, FACTORY_WIFI_DETAIL_CONNECTED);
            if (unsaved) {
                ESP_ERROR_CHECK_WITHOUT_ABORT(save_credentials(&credentials));
                unsaved = false;
            }
            ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_sntp_start());
            retries = 0;
        } else if (!s_http && credentials.ssid[0] && (events & LINK_LOST)) {
            if (++retries <= 3) {
                publish(FACTORY_WIFI_CONNECTING, FACTORY_WIFI_DETAIL_RECONNECTING);
                err = esp_wifi_connect();
            } else {
                publish(FACTORY_WIFI_FAILED, FACTORY_WIFI_DETAIL_DISCONNECTED);
            }
        }
        if (err != ESP_OK) {
            publish(FACTORY_WIFI_FAILED, FACTORY_WIFI_DETAIL_SETUP_REQUIRED);
            ESP_LOGW(TAG, "Radio: %s", esp_err_to_name(err));
            err = ESP_OK;
        }
        xTaskNotifyWait(0, UINT32_MAX, &events, portMAX_DELAY);
    }
}

static void start(void)
{
    s_ap_events = xEventGroupCreateStatic(&s_ap_events_storage);
    s_submission = xQueueCreateStatic(1, sizeof(portal_credentials_t), s_queue_bytes, &s_queue);
    s_worker = xTaskCreateStaticPinnedToCore(radio_task, "factory_wifi", sizeof(s_stack), NULL, 4, s_stack,
                                             &s_task, 1);
    if (s_worker) {
        xTaskNotifyGive(s_worker);
    } else {
        publish(FACTORY_WIFI_FAILED, FACTORY_WIFI_DETAIL_NO_TASK);
    }
}

static void provision(void)
{
    if (s_worker) {
        xTaskNotify(s_worker, AP_REQUEST, eSetBits);
    }
}

const factory_radio_t factory_c61_radio = {.start = start, .provision = provision, .status = status};
