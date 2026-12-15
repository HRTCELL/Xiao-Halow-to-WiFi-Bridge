/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

void node_bridge_start_ap(void);
esp_err_t node_bridge_start(const uint8_t mesh_mac[6]);
void node_bridge_set_link(bool connected);
void node_bridge_log_status(void);
