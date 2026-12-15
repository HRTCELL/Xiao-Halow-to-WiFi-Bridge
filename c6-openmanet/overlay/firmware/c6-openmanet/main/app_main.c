/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <inttypes.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "driver/gpio.h"
#include "driver/usb_serial_jtag.h"
#include "driver/usb_serial_jtag_vfs.h"
#include "mmhal.h"
#include "mmregdb.h"
#include "mmhalow.h"
#include "umac/mesh/umac_mesh.h"
#include "mesh_credentials.h"
#include "node_bridge.h"
#include "bridge_settings.h"

static const char *TAG = "c6-mesh";
static bool s_isolated_probe;
static bool s_peer_only;
static bool s_crypto_only;
static unsigned s_diagnostic_rx;
extern int esp_mesh_ccm_selftest(void);
_Static_assert(sizeof(C6_MESH_PASSWORD) > 1 && sizeof(C6_MESH_PASSWORD) <= 64,
               "A mesh passphrase of 1..63 bytes is required");

static bool boot_paused(void)
{
#if !CONFIG_C6_MESH_AUTO_START
    return true;
#else
    nvs_handle_t h;
    esp_err_t err = nvs_open("c6_mesh", NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return false;
    if (err != ESP_OK) return true;
    uint8_t paused = 0;
    err = nvs_get_u8(h, "paused", &paused);
    nvs_close(h);
    return (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND) || paused != 0;
#endif
}

static esp_err_t save_pause(bool paused)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("c6_mesh", NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(h, "paused", paused ? 1 : 0);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

static void reboot_paused(void)
{
    gpio_set_level(CONFIG_MM_RESET_N, 0);
    (void)esp_wifi_stop(); /* Native Wi-Fi may not be initialized in diagnostic modes. */
    if (save_pause(true) != ESP_OK) {
        ESP_LOGE(TAG, "Cannot save pause state; radio held in reset");
        for (;;) vTaskDelay(pdMS_TO_TICKS(1000));
    }
    esp_restart();
}

static bool command_is(const char *expected)
{
    static char line[48];
    static size_t used;
    int ch;
    while ((ch = getchar()) != EOF) {
        if (ch == '\r' || ch == '\n') {
            line[used] = 0;
            bool matches = strcmp(line, expected) == 0;
            if (strcmp(expected, "start") == 0 && strcmp(line, "probe") == 0) {
                s_isolated_probe = true;
                matches = true;
            }
            if (strcmp(expected, "start") == 0 && strcmp(line, "peer") == 0) {
                s_peer_only = true;
                matches = true;
            }
            if (strcmp(expected, "start") == 0 && strcmp(line, "crypto") == 0) {
                s_crypto_only = true;
                matches = true;
            }
            used = 0;
            if (matches) return true;
        } else if (used + 1 < sizeof(line)) {
            line[used++] = (char)ch;
        } else {
            used = 0;
        }
    }
    clearerr(stdin);
    return false;
}

static void diagnostic_rx(uint8_t *header, unsigned header_len, uint8_t *payload,
                          unsigned payload_len, void *arg)
{
    (void)header; (void)header_len; (void)payload; (void)payload_len; (void)arg;
    s_diagnostic_rx++;
}

void __wrap_mmhal_wlan_hard_reset(void)
{
#ifdef C6_SPI_RUNTIME_CLOCK_HZ
    extern void c6_spi_reset_runtime_clock(void);
    c6_spi_reset_runtime_clock();
    ESP_LOGW(TAG, "SPI diagnostic: native clock restored for radio reset");
#endif
    gpio_set_level(CONFIG_MM_RESET_N, 0);
    vTaskDelay(pdMS_TO_TICKS(8000));
    gpio_set_level(CONFIG_MM_RESET_N, 1);
    vTaskDelay(pdMS_TO_TICKS(250));
}

void app_main(void)
{
    mmhal_init(); /* Hold Wio in reset until startup policy and self-test pass. */
    ESP_LOGI(TAG, "C6 OpenMANET bring-up; reset_reason=%d%s", (int)esp_reset_reason(),
             esp_reset_reason() == ESP_RST_BROWNOUT ? " (brownout)" : "");
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(bridge_settings_load());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(esp_netif_init());
    if (esp_mesh_ccm_selftest() != 0) {
        ESP_LOGE(TAG, "AES-CCM known-answer self-test FAILED; radio disabled");
        return;
    }
    ESP_LOGI(TAG, "AES-CCM RFC3610 known-answer self-test PASS (no radio)");
    usb_serial_jtag_driver_config_t usb_cfg = {
        .tx_buffer_size = 2048, .rx_buffer_size = 256,
    };
    ESP_ERROR_CHECK(usb_serial_jtag_driver_install(&usb_cfg));
    usb_serial_jtag_vfs_use_driver();
    setvbuf(stdin, NULL, _IONBF, 0);
    fcntl(STDIN_FILENO, F_SETFL, fcntl(STDIN_FILENO, F_GETFL) | O_NONBLOCK);
    if (boot_paused()) {
        ESP_LOGI(TAG, "Radio paused; crypto=selftest, probe=isolated ch10, peer=R-Mesh, start=bridge.");
        unsigned idle_ticks = 0;
        while (!command_is("start")) {
            vTaskDelay(pdMS_TO_TICKS(100));
            if (++idle_ticks % 100 == 0) ESP_LOGI(TAG, "Radio remains paused; reset_reason=%d", (int)esp_reset_reason());
        }
        /* Diagnostic modes must stay paused after an interrupted USB test. */
        ESP_ERROR_CHECK(save_pause(s_isolated_probe || s_peer_only || s_crypto_only));
    } else {
        ESP_LOGI(TAG, "Automatic mesh startup; USB stop saves radio-paused mode");
    }
    mmwlan_init();
    if (s_crypto_only) {
        int legacy = mmwlan_mesh_sae_selftest(false);
        int h2e = mmwlan_mesh_sae_selftest(true);
        ESP_LOGI(TAG, "SAE two-party test: legacy=%s H2E=%s (radio not booted)",
                 legacy == 0 ? "PASS" : "FAIL", h2e == 0 ? "PASS" : "FAIL");
        vTaskDelay(pdMS_TO_TICKS(1500));
        reboot_paused();
    }
    if (!s_isolated_probe && !s_peer_only) node_bridge_start_ap();
    const struct mmwlan_s1g_channel_list *channels =
        mmwlan_lookup_regulatory_domain(get_regulatory_db(), bridge_settings.country);
    if (!channels || mmwlan_set_channel_list(channels) != MMWLAN_SUCCESS) {
        ESP_LOGE(TAG, "Regulatory setup failed; radio remains paused");
        return;
    }
    mmwlan_set_power_save_mode(MMWLAN_PS_DISABLED);
    mmwlan_override_max_tx_power(CONFIG_C6_MESH_TX_DBM);
    /* BATMAN_V handles routing; 802.11s provides direct encrypted peer links. */
    mmwlan_mesh_set_multihop(false);
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_WIFI_STA));
    mac[0] = (mac[0] | 2) & 0xfe;
    struct mmwlan_mesh_args args = { 0 };
    memcpy(args.if_addr, mac, sizeof(mac));
    const char *mesh_id = s_isolated_probe ? "C6-DIAGNOSTIC" : bridge_settings.mesh;
    memcpy(args.mesh_id, mesh_id, strlen(mesh_id));
    args.mesh_id_len = strlen(mesh_id);
    strlcpy(args.passphrase, bridge_settings.mesh_pass, sizeof(args.passphrase));
    args.s1g_chan_num = bridge_channel(channels, s_isolated_probe ? 10 : bridge_settings.channel);
    args.primary_bw_mhz = 1;
    args.primary_1mhz_chan_idx = 0;
    /* The observed gateway mesh Commits use status 0. Its native mesh SAE
     * path uses hunting-and-pecking independently of global sae_pwe. */
    args.sae_h2e = false;
    if (!s_isolated_probe) {
        static const uint8_t gateway[6] = { 0x9c, 0x04, 0xb6, 0x46, 0x07, 0x67 };
        memcpy(args.bootstrap_peer, gateway, sizeof(gateway));
    }
    args.beacon_interval_tu = 1000;
    args.max_plinks = 4;
    ESP_LOGI(TAG, "Starting SAE %s on %s channel %u, TX cap %d dBm",
             mesh_id, bridge_settings.country, (unsigned)args.s1g_chan_num, CONFIG_C6_MESH_TX_DBM);
    ESP_LOGI(TAG, "SAE PWE=%s", args.sae_h2e ? "H2E" : "hunting-and-pecking");
    enum mmwlan_status st = mmwlan_mesh_start(&args);
    memset(args.passphrase, 0, sizeof(args.passphrase));
    if (st != MMWLAN_SUCCESS) {
        ESP_LOGE(TAG, "mesh start failed: %d", (int)st);
        if (!s_isolated_probe && !s_peer_only) return;
        vTaskDelay(pdMS_TO_TICKS(1000));
        reboot_paused();
    }
#ifdef C6_SPI_RUNTIME_CLOCK_HZ
    extern void c6_spi_enable_runtime_clock(void);
    c6_spi_enable_runtime_clock();
    ESP_LOGW(TAG, "SPI clock diagnostic: request %u Hz after native initialization",
             (unsigned)C6_SPI_RUNTIME_CLOCK_HZ);
#endif
    mmhalow_print_version_info();
    struct mmwlan_vif_channel_info channel;
    if (mmwlan_get_vif_channel_info(MMWLAN_VIF_STA, &channel) == MMWLAN_SUCCESS) {
        ESP_LOGI(TAG, "Radio channel=%u primary=%u MHz index=%u",
                 (unsigned)channel.s1g_chan_num, (unsigned)channel.pri_bw_mhz,
                 (unsigned)channel.pri_1mhz_chan_idx);
    }
    bool bridge_enabled = !s_isolated_probe && !s_peer_only;
    if (bridge_enabled) ESP_ERROR_CHECK(node_bridge_start(mac));
    else if (mmwlan_register_rx_cb(diagnostic_rx, NULL) != MMWLAN_SUCCESS) {
        reboot_paused();
    }
    ESP_LOGI(TAG, "Type stop to reboot into the radio-paused state");
    unsigned ticks = 0;
    for (;;) {
        if (command_is("stop")) {
            mmwlan_mesh_stop();
            reboot_paused();
        }
        uint8_t peers[UMAC_MESH_MAX_PEERS][6];
        uint8_t count = mmwlan_mesh_peer_count(peers);
        if (bridge_enabled) node_bridge_set_link(count > 0);
        if (++ticks % 10 == 0) {
            ESP_LOGI(TAG, "ESTAB peers=%u heap=%" PRIu32 " minimum=%" PRIu32,
                     (unsigned)count, esp_get_free_heap_size(), esp_get_minimum_free_heap_size());
            for (unsigned i=0; i<count; ++i) {
                ESP_LOGI(TAG, "peer %02x:%02x:%02x:%02x:%02x:%02x", peers[i][0], peers[i][1],
                         peers[i][2], peers[i][3], peers[i][4], peers[i][5]);
            }
            if (bridge_enabled) node_bridge_log_status();
            else ESP_LOGI(TAG, "Diagnostic Ethernet RX=%u", s_diagnostic_rx);
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}
