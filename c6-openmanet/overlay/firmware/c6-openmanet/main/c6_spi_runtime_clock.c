/* SPDX-License-Identifier: Apache-2.0 */
#include <stdatomic.h>
#include <stdio.h>
#include "driver/spi_master.h"

static atomic_bool enabled;
static atomic_bool reported;

void c6_spi_reset_runtime_clock(void)
{
    atomic_store(&enabled, 0);
    atomic_store(&reported, 0);
}

void c6_spi_enable_runtime_clock(void)
{
    atomic_store(&enabled, 1);
}

static esp_err_t transfer(spi_device_handle_t handle, spi_transaction_t *transaction,
                          esp_err_t (*send)(spi_device_handle_t, spi_transaction_t *))
{
    if (transaction == NULL) return send(handle, transaction);
    const uint32_t saved = transaction->override_freq_hz;
    const int active = atomic_load(&enabled);
    if (active) transaction->override_freq_hz = C6_SPI_RUNTIME_CLOCK_HZ;
    const esp_err_t result = send(handle, transaction);
    transaction->override_freq_hz = saved;
    if (active && result == ESP_OK && !atomic_exchange(&reported, 1)) {
        int actual_khz = 0;
        if (spi_device_get_actual_freq(handle, &actual_khz) == ESP_OK)
            printf("C6 runtime SPI actual %d kHz after radio initialization\n", actual_khz);
    }
    return result;
}

esp_err_t __real_spi_device_transmit(spi_device_handle_t, spi_transaction_t *);
esp_err_t __real_spi_device_polling_transmit(spi_device_handle_t, spi_transaction_t *);

esp_err_t __wrap_spi_device_transmit(spi_device_handle_t handle, spi_transaction_t *transaction)
{
    return transfer(handle, transaction, __real_spi_device_transmit);
}

esp_err_t __wrap_spi_device_polling_transmit(spi_device_handle_t handle, spi_transaction_t *transaction)
{
    return transfer(handle, transaction, __real_spi_device_polling_transmit);
}
