#pragma once
#include "esp_err.h"
#include "mmwlan.h"

typedef struct {
    char mesh[33], mesh_pass[64], ap[33], ap_pass[64], country[3], lang[3];
    uint8_t channel;
} bridge_settings_t;

extern bridge_settings_t bridge_settings;
esp_err_t bridge_settings_load(void);
void bridge_web_start(void);
int bridge_channel(const struct mmwlan_s1g_channel_list *list, int preferred);
