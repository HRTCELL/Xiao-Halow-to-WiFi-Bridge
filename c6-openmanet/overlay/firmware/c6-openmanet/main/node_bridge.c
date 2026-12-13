/* SPDX-License-Identifier: Apache-2.0 */
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "nvs.h"
#include "driver/gpio.h"
#include "mmwlan.h"
#include "mmwlan_stats.h"
#include "batadv.h"
#include "node_bridge.h"

#define RX_MAX 1600
#define RX_DEPTH 24
static const char *TAG = "node-bridge";
static esp_netif_t *s_bat;
static esp_netif_t *s_ap;
static QueueHandle_t s_rx_queue;
static bool s_connected;
static bool s_ap_running;
static uint32_t s_rx_dropped;

struct rx_frame { size_t len; uint8_t data[]; };
static void start_ap(void);

static esp_err_t link_send(const uint8_t *frame, size_t len)
{
    if (!s_connected) return ESP_ERR_INVALID_STATE;
    int64_t start = esp_timer_get_time();
    enum mmwlan_status result = mmwlan_tx(frame, len);
    int64_t elapsed = esp_timer_get_time() - start;
    if (elapsed >= 100000)
        ESP_LOGW(TAG, "radio send ms=%lld bytes=%u status=%d",
                 (long long)(elapsed / 1000), (unsigned)len, (int)result);
    return result == MMWLAN_SUCCESS ? ESP_OK : ESP_FAIL;
}

/* WLAN callbacks must never wait for a queue slot or invoke the TX API. */
static void mesh_rx(uint8_t *header, unsigned header_len, uint8_t *payload,
                    unsigned payload_len, void *arg)
{
    (void)arg;
    if (header_len < 14 || header[12] != 0x43 || header[13] != 0x05 ||
        header_len > RX_MAX || payload_len > RX_MAX - header_len) return;
    struct rx_frame *f = malloc(sizeof(*f) + header_len + payload_len);
    if (!f) { s_rx_dropped++; return; }
    f->len = header_len + payload_len;
    memcpy(f->data, header, header_len);
    if (payload_len) memcpy(f->data + header_len, payload, payload_len);
    if (xQueueSend(s_rx_queue, &f, 0) != pdPASS) {
        s_rx_dropped++;
        free(f);
    }
}

static void rx_worker(void *arg)
{
    (void)arg;
    struct rx_frame *f;
    for (;;) {
        if (xQueueReceive(s_rx_queue, &f, portMAX_DELAY) == pdPASS) {
            batadv_rx(f->data, f->len);
            free(f);
        }
    }
}

static void bat_deliver(const uint8_t *frame, size_t len)
{
    uint8_t *copy = malloc(len);
    if (!copy) return;
    memcpy(copy, frame, len);
    /* wlanif_input consumes the driver buffer on both success and failure. */
    (void)esp_netif_receive(s_bat, copy, len, copy);
}

static esp_err_t bat_transmit(void *h, void *buffer, size_t len)
{
    (void)h;
    return batadv_tx(buffer, len);
}

static esp_err_t bat_transmit_wrap(void *h, void *buffer, size_t len, void *stack_buf)
{
    (void)stack_buf;
    return bat_transmit(h, buffer, len);
}

static void bat_free_rx(void *h, void *buffer) { (void)h; free(buffer); }

static esp_err_t bat_attach(esp_netif_t *netif, void *h)
{
    esp_netif_driver_ifconfig_t cfg = {
        .handle = h, .transmit = bat_transmit, .transmit_wrap = bat_transmit_wrap,
        .driver_free_rx_buffer = bat_free_rx,
    };
    return esp_netif_set_driver_config(netif, &cfg);
}

static void got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id;
    ip_event_got_ip_t *event = data;
    if (event->esp_netif != s_bat) return;
    ESP_ERROR_CHECK(esp_netif_set_default_netif(s_bat));
    ESP_LOGI(TAG, "bat0 DHCP " IPSTR " gateway " IPSTR,
             IP2STR(&event->ip_info.ip), IP2STR(&event->ip_info.gw));
    /* Start client Wi-Fi only after the mesh has provided an upstream lease. */
    if (!s_ap) start_ap();
    esp_netif_dns_info_t dns;
    if (s_ap && esp_netif_get_dns_info(s_bat, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
        dns.ip.type == ESP_IPADDR_TYPE_V4 && dns.ip.u_addr.ip4.addr) {
        ESP_ERROR_CHECK(esp_netif_set_dns_info(s_ap, ESP_NETIF_DNS_MAIN, &dns));
    }
}

static void ap_started(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;
    s_ap_running = true;
    ESP_ERROR_CHECK(esp_netif_napt_enable(s_ap));
    if (s_connected) ESP_ERROR_CHECK(esp_netif_set_default_netif(s_bat));
}

static void ap_stopped(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base; (void)id; (void)data;
    s_ap_running = false;
    ESP_LOGW(TAG, "Client AP stopped");
}

static void ap_client_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (!data) return;
    if (id == WIFI_EVENT_AP_STACONNECTED) {
        const wifi_event_ap_staconnected_t *event = data;
        ESP_LOGI(TAG, "AP client connected aid=%u", (unsigned)event->aid);
    } else if (id == WIFI_EVENT_AP_STADISCONNECTED) {
        const wifi_event_ap_stadisconnected_t *event = data;
        ESP_LOGW(TAG, "AP client disconnected aid=%u reason=%u",
                 (unsigned)event->aid, (unsigned)event->reason);
    }
}

static void start_ap(void)
{
    char ssid[33] = "XIAO_C6_RMESH";
    char pass[65] = "";
    nvs_handle_t h;
    if (nvs_open("bridge", NVS_READONLY, &h) == ESP_OK) {
        size_t n = sizeof(ssid);
        nvs_get_str(h, "ap_ssid", ssid, &n);
        n = sizeof(pass);
        nvs_get_str(h, "ap_pass", pass, &n);
        nvs_close(h);
    }
    /* Require an existing valid AP key; never silently create an open AP. */
    if (!ssid[0] || strlen(pass) < 8 || strlen(pass) > 63) {
        ESP_LOGE(TAG, "Saved AP SSID/key missing or invalid; AP disabled");
        return;
    }
    /* XIAO C6 board RF switch: enable control and select the built-in antenna.
     * These internal pins are separate from the Wio MM6108 SPI/control pins. */
    ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_3, 0));
    ESP_ERROR_CHECK(gpio_set_direction(GPIO_NUM_3, GPIO_MODE_OUTPUT));
    vTaskDelay(pdMS_TO_TICKS(100));
    ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_14, 0));
    ESP_ERROR_CHECK(gpio_set_direction(GPIO_NUM_14, GPIO_MODE_OUTPUT));
    ESP_LOGI(TAG, "Wi-Fi antenna: built-in (RF enable=0 select=0)");
    s_ap = esp_netif_create_default_wifi_ap();
    assert(s_ap);
    uint8_t offer_dns = 1;
    ESP_ERROR_CHECK(esp_netif_dhcps_option(s_ap, ESP_NETIF_OP_SET,
                    ESP_NETIF_DOMAIN_NAME_SERVER, &offer_dns, sizeof(offer_dns)));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_START,
                                              ap_started, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STOP,
                                              ap_stopped, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STACONNECTED,
                                              ap_client_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED,
                                              ap_client_event, NULL));
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    wifi_config_t ap = { .ap = {
        .channel = 6, .max_connection = 4, .authmode = WIFI_AUTH_WPA2_PSK,
        .ssid_hidden = 0, .beacon_interval = 100,
    }};
    memcpy(ap.ap.ssid, ssid, strlen(ssid));
    ap.ap.ssid_len = strlen(ssid);
    memcpy(ap.ap.password, pass, strlen(pass));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    memset(pass, 0, sizeof(pass));
    ESP_ERROR_CHECK(esp_wifi_start());
    ESP_LOGI(TAG, "Client AP %s at 192.168.4.1; NAPT upstream is bat0", ssid);
}

esp_err_t node_bridge_start(const uint8_t mesh_mac[6])
{
    s_rx_queue = xQueueCreate(RX_DEPTH, sizeof(struct rx_frame *));
    if (!s_rx_queue) return ESP_ERR_NO_MEM;
    uint8_t bat_mac[6];
    memcpy(bat_mac, mesh_mac, 6);
    bat_mac[5] ^= 1;
    esp_netif_inherent_config_t base = ESP_NETIF_INHERENT_DEFAULT_WIFI_STA();
    base.if_key = "BAT0";
    base.if_desc = "bat0";
    base.route_prio = 100;
    esp_netif_config_t cfg = {
        .base = &base, .stack = ESP_NETIF_NETSTACK_DEFAULT_WIFI_STA,
    };
    s_bat = esp_netif_new(&cfg);
    if (!s_bat) return ESP_ERR_NO_MEM;
    static esp_netif_driver_base_t driver = { .post_attach = bat_attach };
    ESP_ERROR_CHECK(esp_netif_attach(s_bat, &driver));
    ESP_ERROR_CHECK(esp_netif_set_mac(s_bat, bat_mac));
    esp_netif_action_start(s_bat, NULL, 0, NULL);
    struct batadv_config bc = {
        .link_mtu = 1514, .link_throughput = 10, .orig_interval_ms = 1000,
        .elp_interval_ms = 500, .hop_penalty = 30,
        .link_send = link_send, .deliver = bat_deliver,
    };
    memcpy(bc.hardif_mac, mesh_mac, 6);
    memcpy(bc.bat_mac, bat_mac, 6);
    ESP_ERROR_CHECK(batadv_start(&bc));
    if (xTaskCreate(rx_worker, "mesh_rx", 6144, NULL, 5, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    if (mmwlan_register_rx_cb(mesh_rx, NULL) != MMWLAN_SUCCESS) return ESP_FAIL;
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, got_ip, NULL));
    return ESP_OK;
}

void node_bridge_set_link(bool connected)
{
    static int64_t peer_since_us;
    static bool netif_connected;
    if (!s_bat) return;
    if (connected && !s_connected) peer_since_us = esp_timer_get_time();
    s_connected = connected;  // BATMAN needs the radio link to discover routes.
    if (connected == netif_connected) return;
    if (connected) {
        // Give the first DHCP exchange a return path. Broadcast-only meshes
        // can still start DHCP after a bounded discovery window.
        if (esp_timer_get_time() - peer_since_us < 5000000) {
            struct batadv_originator routes[BATADV_MAX_ORIGINATORS];
            int count = batadv_get_originators(routes, BATADV_MAX_ORIGINATORS);
            int i = 0;
            while (i < count && routes[i].throughput == 0) ++i;
            if (i == count) return;
        }
        esp_netif_action_connected(s_bat, NULL, 0, NULL);
    } else {
        esp_netif_action_disconnected(s_bat, NULL, 0, NULL);
    }
    netif_connected = connected;
}

void node_bridge_log_status(void)
{
    struct batadv_neighbour n[BATADV_MAX_NEIGHBOURS];
    struct batadv_originator o[BATADV_MAX_ORIGINATORS];
    struct batadv_stats st;
    batadv_get_stats(&st);
    ESP_LOGI(TAG, "BATMAN neighbors=%d originators=%d ELP=%lu/%lu OGM=%lu/%lu RX-drops=%lu",
        batadv_get_neighbours(n, BATADV_MAX_NEIGHBOURS),
        batadv_get_originators(o, BATADV_MAX_ORIGINATORS),
        (unsigned long)st.elp_tx, (unsigned long)st.elp_rx,
        (unsigned long)st.ogm_tx, (unsigned long)st.ogm_rx,
        (unsigned long)s_rx_dropped);
    ESP_LOGI(TAG, "BATMAN data unicast=%lu/%lu broadcast=%lu/%lu delivered=%lu TX-failed=%lu unknown=%lu",
        (unsigned long)st.ucast_tx, (unsigned long)st.ucast_rx,
        (unsigned long)st.bcast_tx, (unsigned long)st.bcast_rx,
        (unsigned long)st.delivered, (unsigned long)st.link_tx_failed,
        (unsigned long)st.unknown_type);
    ESP_LOGI(TAG, "BATMAN fragments TX=%lu RX=%lu merged=%lu dropped=%lu",
        (unsigned long)st.frag_tx, (unsigned long)st.frag_rx,
        (unsigned long)st.frag_merged, (unsigned long)st.frag_dropped);
    esp_netif_ip_info_t ip;
    esp_netif_dns_info_t dns;
    if (esp_netif_get_ip_info(s_bat, &ip) == ESP_OK) {
        ESP_LOGI(TAG, "Upstream IP=" IPSTR " mask=" IPSTR " gateway=" IPSTR " default=%u",
                 IP2STR(&ip.ip), IP2STR(&ip.netmask), IP2STR(&ip.gw),
                 (unsigned)(esp_netif_get_default_netif() == s_bat));
    }
    if (esp_netif_get_dns_info(s_bat, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
        dns.ip.type == ESP_IPADDR_TYPE_V4) {
        ESP_LOGI(TAG, "Upstream DNS=" IPSTR, IP2STR(&dns.ip.u_addr.ip4));
    }
    if (s_ap && esp_netif_get_dns_info(s_ap, ESP_NETIF_DNS_MAIN, &dns) == ESP_OK &&
        dns.ip.type == ESP_IPADDR_TYPE_V4) {
        ESP_LOGI(TAG, "AP DHCP DNS=" IPSTR, IP2STR(&dns.ip.u_addr.ip4));
    }
    struct mmwlan_stats_umac_data radio;
    if (mmwlan_get_umac_stats(&radio) == MMWLAN_SUCCESS) {
        ESP_LOGI(TAG, "Mesh RX CCMP failures=%lu",
                 (unsigned long)radio.datapath_rx_ccmp_failures);
    }
    if (s_ap) {
        wifi_mode_t mode;
        wifi_config_t ap;
        wifi_sta_list_t clients;
        uint8_t channel;
        wifi_second_chan_t secondary;
        if (esp_wifi_get_mode(&mode) == ESP_OK &&
            esp_wifi_get_config(WIFI_IF_AP, &ap) == ESP_OK &&
            esp_wifi_ap_get_sta_list(&clients) == ESP_OK &&
            esp_wifi_get_channel(&channel, &secondary) == ESP_OK) {
            ESP_LOGI(TAG, "AP state running=%u mode=%u channel=%u hidden=%u clients=%u",
                     (unsigned)s_ap_running, (unsigned)mode, (unsigned)channel,
                     (unsigned)ap.ap.ssid_hidden, (unsigned)clients.num);
            memset(&ap, 0, sizeof(ap)); /* The queried config contains the saved AP key. */
        }
    }
}
