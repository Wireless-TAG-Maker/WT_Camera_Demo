/**
 * @file portal_http.c
 * @brief Serve the mobile provisioning page and redirect captive-network probes to it.
 */
#include "portal_http.h"

#include <stdio.h>
#include <string.h>
#include "esp_check.h"
#include "lwip/sockets.h"
#include "portal_scan.h"

extern const char portal_html[] asm("_binary_portal_html_start");
static const char *TAG = "setup_http";
static char s_ip[16], s_url[sizeof("http://255.255.255.255/")];
static struct ifreq s_interface;
static portal_submit_t s_submit;

/* Browsers that discover us under a probe hostname must submit at the AP origin. */
static bool matches_authority(const char *authority)
{
    size_t len = strlen(s_ip);
    return strncmp(authority, s_ip, len) == 0 &&
           (authority[len] == 0 || strcmp(authority + len, ":80") == 0);
}

static bool is_ap_host(httpd_req_t *req)
{
    char host[32];
    return httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) == ESP_OK && matches_authority(host);
}

static bool is_local_origin(httpd_req_t *req)
{
    char origin[40];
    if (httpd_req_get_hdr_value_len(req, "Origin") == 0) {
        return true;
    }
    return httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) == ESP_OK &&
           strncmp(origin, "http://", 7) == 0 && matches_authority(origin + 7);
}

static esp_err_t redirect(httpd_req_t *req)
{
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", s_url);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, NULL, 0);
}

static esp_err_t home(httpd_req_t *req)
{
    if (!is_ap_host(req)) {
        return redirect(req);
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, req->method == HTTP_HEAD ? NULL : portal_html, strlen(portal_html));
}

static esp_err_t scan(httpd_req_t *req)
{
    return is_ap_host(req) ? portal_scan_get(req) : redirect(req);
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

static bool decode_value(const char *src, char *out, size_t capacity)
{
    size_t len = 0;
    while (*src && len + 1 < capacity) {
        char c = *src++;
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            if (!src[0] || !src[1]) {
                return false;
            }
            int a = hex_digit(src[0]), b = hex_digit(src[1]);
            if (a < 0 || b < 0 || !(a | b)) {
                return false;
            }
            c = (char)((a << 4) | b);
            src += 2;
        }
        out[len++] = c;
    }
    out[len] = 0;
    return *src == 0;
}

static esp_err_t join_form(httpd_req_t *req)
{
    if (!is_ap_host(req) || !is_local_origin(req)) {
        return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Open setup on the device address");
    }
    char body[320], encoded[192];
    portal_credentials_t credentials = {0};
    if (!req->content_len || req->content_len >= sizeof(body)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid form length");
    }
    size_t used = 0;
    while (used < req->content_len) {
        int n = httpd_req_recv(req, body + used, req->content_len - used);
        if (n <= 0) {
            return ESP_FAIL;
        }
        used += n;
    }
    body[used] = 0;
    if (memchr(body, 0, used) || httpd_query_key_value(body, "ssid", encoded, sizeof(encoded)) != ESP_OK ||
        !decode_value(encoded, credentials.ssid, sizeof(credentials.ssid)) || !credentials.ssid[0] ||
        httpd_query_key_value(body, "password", encoded, sizeof(encoded)) != ESP_OK ||
        !decode_value(encoded, credentials.password, sizeof(credentials.password)) ||
        (credentials.password[0] && strlen(credentials.password) < 8)) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Check network name and password");
    }
    /* Stop the AP only after the client receives its response. No credentials enter logs. */
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_sendstr(req, "配置已提交，请查看开发板屏幕上的连接结果。");
    if (err == ESP_OK) {
        s_submit(&credentials);
    }
    return err;
}

esp_err_t portal_http_start(esp_netif_t *netif, esp_ip4_addr_t ip, portal_submit_t submit, httpd_handle_t *server)
{
    snprintf(s_ip, sizeof(s_ip), IPSTR, IP2STR(&ip));
    snprintf(s_url, sizeof(s_url), "http://%s/", s_ip);
    s_submit = submit;
    ESP_RETURN_ON_ERROR(esp_netif_get_netif_impl_name(netif, s_interface.ifr_name), TAG, "Read AP interface");
    ESP_RETURN_ON_FALSE(s_interface.ifr_name[0] != 0, ESP_ERR_INVALID_STATE, TAG, "AP interface missing");
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.if_name = &s_interface;
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.lru_purge_enable = true;
    config.max_open_sockets = 4;
    config.max_req_hdr_len = 2048;

    httpd_handle_t http;
    ESP_RETURN_ON_ERROR(httpd_start(&http, &config), TAG, "Start local setup HTTP server");
    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = home},
        {.uri = "/", .method = HTTP_HEAD, .handler = home},
        {.uri = "/scan", .method = HTTP_GET, .handler = scan},
        {.uri = "/join", .method = HTTP_POST, .handler = join_form},
        /* Include Android generate_204, Apple hotspot-detect.html and Windows connecttest.txt. */
        {.uri = "/*", .method = HTTP_GET, .handler = redirect},
        {.uri = "/*", .method = HTTP_HEAD, .handler = redirect},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(http, &routes[i]);
        if (err != ESP_OK) {
            httpd_stop(http);
            return err;
        }
    }
    *server = http;
    return ESP_OK;
}
