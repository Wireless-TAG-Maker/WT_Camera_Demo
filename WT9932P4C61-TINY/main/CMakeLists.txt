idf_component_register(SRCS "main.c" "wifi.c" "portal_http.c" "portal_dns.c" "portal_scan.c"
                       EMBED_TXTFILES "portal.html" PRIV_REQUIRES factory_p4 esp_wifi esp_event
                       esp_netif esp_http_server nvs_flash esp_timer lwip)
