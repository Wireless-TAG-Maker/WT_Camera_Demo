/**
 * @file portal_dns.h
 * @brief IPv4 DNS responder for the factory provisioning hotspot.
 */
#pragma once

#include "esp_err.h"
#include "esp_netif_ip_addr.h"

/** Start answering on the AP address, in network byte order. Requires esp_netif_init(). */
esp_err_t portal_dns_start(esp_ip4_addr_t ip);

/** Synchronously release the DNS port. Calling this again is harmless. */
void portal_dns_stop(void);
