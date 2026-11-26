/*
 * lwIP network interface for IPv6 over AWDL; see netif.hpp.
 */
#include "netif.hpp"

#include <atomic>
#include <cstring>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "lwip/ip6_addr.h"
#include "lwip/netif.h"
#include "lwip/pbuf.h"
#include "lwip/tcpip.h"

namespace c5::netif {

namespace {

const char *TAG = "netif";

constexpr size_t kTxDepth = 32;     // entries reference pbufs, so depth costs no copies
constexpr size_t kMapSize = 8;

struct MapEntry {
    uint8_t ip[16];
    Mac mac;
    bool used;
};

struct netif s_netif;
Mac s_mac;
QueueHandle_t s_txq;
uint16_t s_seq;                     // written only by the sending task, in build()
std::atomic<uint32_t> s_dropped{0}, s_rx_lost{0};
std::atomic<bool> s_up{false};                  // input() before start() is dropped
MapEntry s_map[kMapSize];
size_t s_map_next;
portMUX_TYPE s_map_lock = portMUX_INITIALIZER_UNLOCKED;
SemaphoreHandle_t s_started;

void learn(const uint8_t *ip, const Mac &mac)
{
    portENTER_CRITICAL(&s_map_lock);
    size_t slot = kMapSize;
    for (size_t i = 0; i < kMapSize; i++) {
        if (s_map[i].used && std::memcmp(s_map[i].ip, ip, 16) == 0) {
            slot = i;
            break;
        }
    }
    if (slot == kMapSize) {
        slot = s_map_next;
        s_map_next = (s_map_next + 1) % kMapSize;
    }
    std::memcpy(s_map[slot].ip, ip, 16);
    s_map[slot].mac = mac;
    s_map[slot].used = true;
    portEXIT_CRITICAL(&s_map_lock);
}

bool lookup(const uint8_t *ip, Mac &mac)
{
    bool found = false;
    portENTER_CRITICAL(&s_map_lock);
    for (const auto &e : s_map) {
        if (e.used && std::memcmp(e.ip, ip, 16) == 0) {
            mac = e.mac;
            found = true;
            break;
        }
    }
    portEXIT_CRITICAL(&s_map_lock);
    if (found) {
        return true;
    }
    // fe80::xxxx:xxff:fexx:xxxx -> MAC with the universal/local bit flipped back
    if (ip[0] == 0xfe && (ip[1] & 0xc0) == 0x80 && ip[11] == 0xff && ip[12] == 0xfe) {
        mac = {static_cast<uint8_t>(ip[8] ^ 0x02), ip[9], ip[10], ip[13], ip[14], ip[15]};
        return true;
    }
    return false;
}

err_t output_ip6(struct netif *, struct pbuf *p, const ip6_addr_t *dst)
{
    uint8_t ip[16];
    std::memcpy(ip, dst->addr, 16);
    Tx t;
    // The driver refuses group-addressed data frames, so multicast cannot be sent.
    if (ip[0] == 0xff || p->tot_len > kMtu || !lookup(ip, t.dst)) {
        s_dropped.fetch_add(1, std::memory_order_relaxed);
        return ERR_OK;
    }
    t.queued_us = esp_timer_get_time();
    t.p = p;
    pbuf_ref(p);
    if (xQueueSend(s_txq, &t, 0) != pdTRUE) {
        pbuf_free(p);
        s_dropped.fetch_add(1, std::memory_order_relaxed);
    }
    return ERR_OK;
}

err_t linkoutput(struct netif *, struct pbuf *)
{
    return ERR_IF;                  // only IPv6 via output_ip6
}

err_t init_cb(struct netif *n)
{
    n->name[0] = 'a';
    n->name[1] = 'w';
    n->mtu = kMtu;
#if LWIP_ND6_ALLOW_RA_UPDATES
    n->mtu6 = kMtu;
#endif
    n->hwaddr_len = 6;
    std::memcpy(n->hwaddr, s_mac.data(), 6);
    n->output_ip6 = output_ip6;
    n->linkoutput = linkoutput;
    return ERR_OK;
}

// Runs in the tcpip thread, where lwIP's netif functions must be called.
void start_in_tcpip(void *)
{
    netif_add_noaddr(&s_netif, nullptr, init_cb, tcpip_input);
    netif_create_ip6_linklocal_address(&s_netif, 1);
    netif_ip6_addr_set_state(&s_netif, 0, IP6_ADDR_PREFERRED);   // no DAD on AWDL
    netif_set_up(&s_netif);
    netif_set_link_up(&s_netif);
    s_up.store(true);
    xSemaphoreGive(s_started);
}

// Runs in the tcpip thread: replace the hardware address and the link-local address.
void set_address_in_tcpip(void *)
{
    std::memcpy(s_netif.hwaddr, s_mac.data(), 6);
    netif_ip6_addr_set_state(&s_netif, 0, IP6_ADDR_INVALID);
    netif_create_ip6_linklocal_address(&s_netif, 1);
    netif_ip6_addr_set_state(&s_netif, 0, IP6_ADDR_PREFERRED);   // no DAD on AWDL
    xSemaphoreGive(s_started);
}

}  // namespace

void set_address(const Mac &mac)
{
    s_mac = mac;
    tcpip_callback(set_address_in_tcpip, nullptr);
    xSemaphoreTake(s_started, portMAX_DELAY);
    ESP_LOGI(TAG, "now %s", ip6addr_ntoa(netif_ip6_addr(&s_netif, 0)));
}

void start(const Mac &mac)
{
    s_mac = mac;
    s_txq = xQueueCreate(kTxDepth, sizeof(Tx));
    s_started = xSemaphoreCreateBinary();
    tcpip_callback(start_in_tcpip, nullptr);
    xSemaphoreTake(s_started, portMAX_DELAY);
    ESP_LOGI(TAG, "up, %s", ip6addr_ntoa(netif_ip6_addr(&s_netif, 0)));
}

bool mac_for(const uint8_t *ip, Mac &mac)
{
    return lookup(ip, mac);
}

uint8_t index()
{
    return netif_get_index(&s_netif);
}

void input(const uint8_t *ip6, size_t len, const Mac &src)
{
    if (len < 40 || !s_up.load(std::memory_order_relaxed)) {
        return;
    }
    // Trust the IPv6 payload length; the captured frame may carry the FCS behind it.
    const size_t pkt_len = 40 + (static_cast<size_t>(ip6[4]) << 8 | ip6[5]);
    if (pkt_len > len) {
        return;
    }
    learn(&ip6[8], src);
    struct pbuf *p = pbuf_alloc(PBUF_RAW, static_cast<u16_t>(pkt_len), PBUF_RAM);
    if (!p) {
        s_rx_lost.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    pbuf_take(p, ip6, static_cast<u16_t>(pkt_len));
    if (s_netif.input(p, &s_netif) != ERR_OK) {
        s_rx_lost.fetch_add(1, std::memory_order_relaxed);
        pbuf_free(p);
    }
}

void send_ip6(const Mac &dst, const uint8_t *ip6, size_t len)
{
    struct pbuf *p = len <= kMtu ? pbuf_alloc(PBUF_RAW, static_cast<u16_t>(len), PBUF_RAM) : nullptr;
    if (!p) {
        s_dropped.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    pbuf_take(p, ip6, static_cast<u16_t>(len));
    Tx t;
    t.queued_us = esp_timer_get_time();
    t.dst = dst;
    t.p = p;
    if (xQueueSend(s_txq, &t, 0) != pdTRUE) {
        pbuf_free(p);
        s_dropped.fetch_add(1, std::memory_order_relaxed);
    }
}

bool next_tx(Tx &out)
{
    return xQueueReceive(s_txq, &out, 0) == pdTRUE;
}

size_t build(const Tx &t, uint8_t *buf)
{
    awdl::build_data_hdr(buf, t.dst, s_mac, s_seq++);
    pbuf_copy_partial(t.p, &buf[awdl::kDataHdrLen], t.p->tot_len, 0);
    return awdl::kDataHdrLen + t.p->tot_len;
}

void release(Tx &t)
{
    pbuf_free(t.p);
    t.p = nullptr;
}

uint32_t dropped()
{
    return s_dropped.load(std::memory_order_relaxed);
}

uint32_t rx_lost()
{
    return s_rx_lost.load(std::memory_order_relaxed);
}

}  // namespace c5::netif
