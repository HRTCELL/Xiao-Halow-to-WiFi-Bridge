/* SPDX-License-Identifier: Apache-2.0 */
#include "driver/spi_master.h"

/* Diagnostic only: keep the same transfer buffers, clock and DMA setup, but
 * wait for completion by polling instead of the SPI interrupt task path. */
esp_err_t __wrap_spi_device_transmit(spi_device_handle_t handle,
                                     spi_transaction_t *transaction)
{
    return spi_device_polling_transmit(handle, transaction);
}
