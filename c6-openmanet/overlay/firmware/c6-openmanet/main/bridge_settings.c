/* SPDX-License-Identifier: Apache-2.0 */
#include <string.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>
#include "bridge_settings.h"
#include "mesh_credentials.h"
#include "mmregdb.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "nvs.h"
#include "lwip/sockets.h"
#include "cJSON.h"

bridge_settings_t bridge_settings = {
    .mesh = "R-Mesh", .mesh_pass = C6_MESH_PASSWORD,
    .ap = "XIAO_C6_RMESH", .country = CONFIG_HALOW_COUNTRY_CODE, .lang = "en", .channel = 26
};

esp_err_t bridge_settings_load(void)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("bridge", NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    size_t n = sizeof(bridge_settings);
    err = nvs_get_blob(h, "web_cfg_v2", &bridge_settings, &n);
    if (err == ESP_OK && n != sizeof(bridge_settings)) err = ESP_ERR_INVALID_SIZE;
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        const size_t legacy_size = offsetof(bridge_settings_t, channel);
        n = legacy_size;
        err = nvs_get_blob(h, "web_cfg_v1", &bridge_settings, &n);
        if (err == ESP_OK && n != legacy_size) err = ESP_ERR_INVALID_SIZE;
    }
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        n = sizeof(bridge_settings.ap);
        err = nvs_get_str(h, "ap_ssid", bridge_settings.ap, &n);
        if (err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND) {
            n = sizeof(bridge_settings.ap_pass);
            err = nvs_get_str(h, "ap_pass", bridge_settings.ap_pass, &n);
            if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK;
        }
    }
    nvs_close(h);
    return err;
}

int bridge_channel(const struct mmwlan_s1g_channel_list *list, int preferred)
{
    if (!list) return -1;
    int fallback = -1;
    for (unsigned i = 0; i < list->num_channels; ++i) {
        const struct mmwlan_s1g_channel *ch = &list->channels[i];
        if (ch->s1g_chan_num == preferred) return preferred;
        if (fallback < 0 && ch->bw_mhz == 1) fallback = ch->s1g_chan_num;
    }
    return fallback;
}

static bool ap_request(httpd_req_t *req)
{
    struct sockaddr_storage addr;
    socklen_t len = sizeof(addr);
    char host[32];
    if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&addr, &len)) return false;
    uint32_t ip;
    if (addr.ss_family == AF_INET) {
        ip = ((struct sockaddr_in *)&addr)->sin_addr.s_addr;
#if CONFIG_LWIP_IPV6
    } else if (addr.ss_family == AF_INET6) {
        struct in6_addr *v6 = &((struct sockaddr_in6 *)&addr)->sin6_addr;
        if (!IN6_IS_ADDR_V4MAPPED(v6)) return false;
        memcpy(&ip, &v6->s6_addr[12], sizeof(ip));
#endif
    } else return false;
    return ip == inet_addr("192.168.4.1") &&
        httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) == ESP_OK &&
        (!strcmp(host,"192.168.4.1") || !strcmp(host,"192.168.4.1:80"));
}

static esp_err_t channel_options(httpd_req_t *req)
{
    char query[32], country[4];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK ||
        httpd_query_key_value(query, "country", country, sizeof(country)) != ESP_OK ||
        strlen(country) != 2)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid country");
    const struct mmwlan_s1g_channel_list *list =
        mmwlan_lookup_regulatory_domain(get_regulatory_db(), country);
    if (!list) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Unknown country");
    httpd_resp_set_type(req, "application/json");
    esp_err_t err = httpd_resp_sendstr_chunk(req, "[");
    for (unsigned i = 0; err == ESP_OK && i < list->num_channels; ++i) {
        const struct mmwlan_s1g_channel *ch = &list->channels[i];
        char row[96];
        snprintf(row, sizeof(row), "%s{\"channel\":%u,\"width\":%u,\"hz\":%lu}",
                 i ? "," : "", ch->s1g_chan_num, ch->bw_mhz, (unsigned long)ch->centre_freq_hz);
        err = httpd_resp_sendstr_chunk(req, row);
    }
    if (err == ESP_OK) err = httpd_resp_sendstr_chunk(req, "]");
    if (err == ESP_OK) err = httpd_resp_sendstr_chunk(req, NULL);
    return err;
}

static esp_err_t handle(httpd_req_t *req)
{
    if (!ap_request(req)) return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "AP only");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (req->user_ctx) return channel_options(req);
    if (!strcmp(req->uri, "/")) {
        extern const char html[] asm("_binary_settings_html_start");
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        return httpd_resp_sendstr(req, html);
    }
    if (req->method == HTTP_GET) {
        cJSON *obj = cJSON_CreateObject();
        char *json = NULL;
        int active = bridge_channel(mmwlan_lookup_regulatory_domain(get_regulatory_db(),
                                   bridge_settings.country), bridge_settings.channel);
        if (obj && cJSON_AddNumberToObject(obj,"channel",active) && cJSON_AddStringToObject(obj,"mesh",bridge_settings.mesh) &&
            cJSON_AddStringToObject(obj,"ap",bridge_settings.ap) &&
            cJSON_AddStringToObject(obj,"country",bridge_settings.country) &&
            cJSON_AddStringToObject(obj,"lang",bridge_settings.lang)) json = cJSON_PrintUnformatted(obj);
        cJSON_Delete(obj);
        if (!json) return httpd_resp_send_500(req);
        httpd_resp_set_type(req,"application/json");
        esp_err_t err = httpd_resp_sendstr(req,json);
        cJSON_free(json);
        return err;
    }
    char marker[4], body[1024];
    if (httpd_req_get_hdr_value_str(req,"X-C6-Settings",marker,sizeof(marker)) != ESP_OK ||
        strcmp(marker,"1") || !req->content_len || req->content_len >= sizeof(body))
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid request");
    size_t used = 0;
    while (used < req->content_len) {
        int n = httpd_req_recv(req, body + used, req->content_len - used);
        if (n <= 0) return ESP_FAIL;
        used += n;
    }
    body[used] = 0;
    cJSON *obj = cJSON_ParseWithOpts(body,NULL,true);
    bridge_settings_t next = bridge_settings;
    struct field { const char *key; char *out; size_t cap; bool password; } fields[] = {
        {"mesh",next.mesh,sizeof(next.mesh),false},{"mesh_pass",next.mesh_pass,sizeof(next.mesh_pass),true},
        {"ap",next.ap,sizeof(next.ap),false},{"ap_pass",next.ap_pass,sizeof(next.ap_pass),true},
        {"country",next.country,sizeof(next.country),false},{"lang",next.lang,sizeof(next.lang),false}
    };
    bool valid = cJSON_IsObject(obj);
    for (size_t i = 0; valid && i < sizeof(fields)/sizeof(fields[0]); ++i) {
        const char *value = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj,fields[i].key));
        valid = value && strlen(value) < fields[i].cap && (*value || fields[i].password);
        if (valid && *value) strcpy(fields[i].out,value);
    }
    const struct mmwlan_s1g_channel_list *list =
        mmwlan_lookup_regulatory_domain(get_regulatory_db(), next.country);
    const cJSON *number = cJSON_GetObjectItemCaseSensitive(obj, "channel");
    const cJSON *width = cJSON_GetObjectItemCaseSensitive(obj, "width");
    if (number || width) {
        bool matched = false;
        if (list && cJSON_IsNumber(number) && cJSON_IsNumber(width)) {
            for (unsigned i = 0; i < list->num_channels; ++i) {
                const struct mmwlan_s1g_channel *ch = &list->channels[i];
                if (number->valuedouble == ch->s1g_chan_num && width->valuedouble == ch->bw_mhz) {
                    next.channel = ch->s1g_chan_num;
                    matched = true;
                    break;
                }
            }
        }
        valid = valid && matched;
    } else if (list) {
        next.channel = bridge_channel(list, next.channel);
    }
    cJSON_Delete(obj);
    valid = valid && strlen(next.ap_pass) >= 8 && strlen(next.country) == 2 &&
        (!strcmp(next.lang,"en") || !strcmp(next.lang,"es") || !strcmp(next.lang,"zh")) &&
        bridge_channel(list, next.channel) >= 0;
    if (!valid) return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid settings");
    nvs_handle_t h;
    esp_err_t err = nvs_open("bridge", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h,"web_cfg_v2",&next,sizeof(next));
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) return httpd_resp_send_500(req);
    httpd_resp_sendstr(req,"OK");
    vTaskDelay(pdMS_TO_TICKS(500));
    // Restart from timer wake so the C6 peripherals are reinitialized as well.
    esp_deep_sleep(250000);
    return ESP_OK;
}

void bridge_web_start(void)
{
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    httpd_handle_t server;
    esp_err_t err = httpd_start(&server,&cfg);
    if (err == ESP_OK) {
        const httpd_uri_t routes[] = {
            {.uri="/",.method=HTTP_GET,.handler=handle},
            {.uri="/channels",.method=HTTP_GET,.handler=handle,.user_ctx=(void *)"channels"},
            {.uri="/settings",.method=HTTP_GET,.handler=handle},
            {.uri="/settings",.method=HTTP_POST,.handler=handle}
        };
        for (unsigned i=0; i<sizeof(routes)/sizeof(routes[0]); ++i) {
            err = httpd_register_uri_handler(server,&routes[i]);
            if (err != ESP_OK) { httpd_stop(server); break; }
        }
    }
    ESP_LOGI("c6-web","Configuration server: %s",esp_err_to_name(err));
}
