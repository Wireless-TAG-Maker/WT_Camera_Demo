/**
 * @file portal_dns.c
 * @brief Answer IPv4 lookups on the setup AP and leave other networks alone.
 */
#include "portal_dns.h"

#include <string.h>
#include "esp_netif.h"
#include "lwip/ip.h"
#include "lwip/pbuf.h"
#include "lwip/udp.h"

enum {
    DNS_PORT = 53,
    DNS_HEADER_SIZE = 12,
    DNS_NAME_MAX = 255,
    DNS_QUESTION_MAX = DNS_HEADER_SIZE + DNS_NAME_MAX + 4,
    DNS_A_RECORD_SIZE = 16,
};

/* Accessed exclusively in lwIP's TCP/IP context, including start and stop. */
static struct udp_pcb *s_pcb;

static size_t make_response(uint8_t *wire, size_t length, uint32_t ap_ip)
{
    /* Accept one standard, complete question. RD is the only flag echoed. */
    if (length < DNS_HEADER_SIZE || (wire[2] & 0xFA) || wire[4] != 0 || wire[5] != 1) {
        return 0;
    }

    size_t pos = DNS_HEADER_SIZE;
    while (pos < length) {
        const uint8_t label = wire[pos++];
        if (label == 0) {
            break;
        }
        /* The first QNAME cannot refer to an earlier name in this message. */
        if (label > 63 || label > length - pos) {
            return 0;
        }
        pos += label;
    }
    if (pos - DNS_HEADER_SIZE > DNS_NAME_MAX || length - pos < 4) {
        return 0;
    }
    static const uint8_t ipv4_question[] = {0, 1, 0, 1}; /* QTYPE=A, QCLASS=IN */
    const bool answer_a = memcmp(wire + pos, ipv4_question, sizeof(ipv4_question)) == 0;
    pos += 4;

    wire[2] = 0x84 | (wire[2] & 1); /* QR, AA, original RD */
    wire[3] = 0;
    memset(wire + 6, 0, 6); /* Do not echo additional records such as EDNS OPT. */
    if (answer_a) {
        /* Name pointer to the question, A, IN, TTL=0, RDLENGTH=4. */
        static const uint8_t answer_header[] = {0xC0, 0x0C, 0, 1, 0, 1, 0, 0, 0, 0, 0, 4};
        wire[7] = 1;
        memcpy(wire + pos, answer_header, sizeof(answer_header));
        memcpy(wire + pos + sizeof(answer_header), &ap_ip, sizeof(ap_ip));
        pos += DNS_A_RECORD_SIZE;
    }
    return pos;
}

static void receive_query(void *arg, struct udp_pcb *pcb, struct pbuf *query,
                          const ip_addr_t *client, u16_t port)
{
    (void)arg;
    const ip_addr_t *local = &pcb->local_ip;
    /* lwIP may also deliver a subnet broadcast to a PCB bound to a specific IP. */
    if (ip_addr_eq(ip_current_dest_addr(), local) &&
        ip4_addr_eq(netif_ip4_addr(ip_current_input_netif()), ip_2_ip4(local))) {
        uint8_t wire[DNS_QUESTION_MAX + DNS_A_RECORD_SIZE];
        const size_t copied = pbuf_copy_partial(query, wire, DNS_QUESTION_MAX, 0);
        const size_t size = make_response(wire, copied, ip4_addr_get_u32(ip_2_ip4(local)));
        if (size) {
            struct pbuf *reply = pbuf_alloc(PBUF_TRANSPORT, size, PBUF_RAM);
            if (reply) {
                if (pbuf_take(reply, wire, size) == ERR_OK) {
                    udp_sendto_if(pcb, reply, client, port, ip_current_input_netif());
                }
                pbuf_free(reply);
            }
        }
    }
    pbuf_free(query);
}

static esp_err_t start_dns(void *ctx)
{
    const esp_ip4_addr_t *ap_ip = ctx;
    ip_addr_t local;
    ip_addr_set_ip4_u32_val(local, ap_ip->addr);
    if (s_pcb && ip_addr_eq(&s_pcb->local_ip, &local)) {
        return ESP_OK;
    }

    struct udp_pcb *next = udp_new_ip_type(IPADDR_TYPE_V4);
    if (!next) {
        return ESP_ERR_NO_MEM;
    }
    if (udp_bind(next, &local, DNS_PORT) != ERR_OK) {
        udp_remove(next);
        return ESP_FAIL;
    }
    udp_recv(next, receive_query, NULL);
    if (s_pcb) {
        udp_remove(s_pcb);
    }
    s_pcb = next;
    return ESP_OK;
}

esp_err_t portal_dns_start(esp_ip4_addr_t ip)
{
    if (ip.addr == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    return esp_netif_tcpip_exec(start_dns, &ip);
}

static esp_err_t stop_dns(void *ctx)
{
    (void)ctx;
    if (s_pcb) {
        udp_remove(s_pcb);
        s_pcb = NULL;
    }
    return ESP_OK;
}

void portal_dns_stop(void)
{
    ESP_ERROR_CHECK_WITHOUT_ABORT(esp_netif_tcpip_exec(stop_dns, NULL));
}
