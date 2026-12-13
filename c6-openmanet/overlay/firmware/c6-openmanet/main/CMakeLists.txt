idf_component_register(
    SRCS "app_main.c" "batadv.c" "node_bridge.c" "bridge_settings.c"
    EMBED_TXTFILES "settings.html"
    INCLUDE_DIRS "."
    REQUIRES esp_http_server json halow nvs_flash esp_wifi esp_netif esp_event esp_timer esp_driver_gpio esp_driver_usb_serial_jtag esp_driver_spi lwip
)
if(NOT DEFINED C6_MESH_CREDENTIALS OR NOT EXISTS "${C6_MESH_CREDENTIALS}/mesh_credentials.h")
    message(FATAL_ERROR "Set C6_MESH_CREDENTIALS to the private directory containing mesh_credentials.h")
endif()
target_include_directories(${COMPONENT_LIB} PRIVATE "${C6_MESH_CREDENTIALS}")
# Round-trip test: TEST_PEER_MAC=<off-mesh peer MAC> pins a static ARP (10.9.9.50 -> that MAC) so
# this node can reply to an AP client behind a mesh gate without a broadcast ARP into the mesh.
if(DEFINED TEST_PEER_MAC)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "TEST_PEER_MAC=\"${TEST_PEER_MAC}\"")
endif()
# B2 test: TEST_PING_IP=<off-mesh AP client IP> makes this mesh node originate a ping to that client,
# so its broadcast ARP request must be bridged to the AP by the gate (mesh->AP broadcast bridging).
if(DEFINED TEST_PING_IP)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE "TEST_PING_IP=\"${TEST_PING_IP}\"")
endif()

target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=mmhal_wlan_hard_reset")

# Explicit, temporary transport comparison; normal builds keep interrupt completion.
option(C6_SPI_POLLING_DIAGNOSTIC "Use polling completion for C6 SPI payloads" OFF)
if(C6_SPI_POLLING_DIAGNOSTIC)
    target_sources(${COMPONENT_LIB} PRIVATE "c6_spi_polling_diagnostic.c")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=spi_device_transmit" "-Wl,--undefined=__wrap_spi_device_transmit")
    message(STATUS "C6 SPI diagnostic: polling completion; clock and DMA unchanged")
endif()

set(C6_SPI_RUNTIME_CLOCK_MHZ "0" CACHE STRING "Post-initialization SPI clock diagnostic; 0 disables")
if(NOT C6_SPI_RUNTIME_CLOCK_MHZ MATCHES "^(0|[1-9]|[1-3][0-9]|40)$")
    message(FATAL_ERROR "C6_SPI_RUNTIME_CLOCK_MHZ must be 0 through 40")
endif()
if(C6_SPI_RUNTIME_CLOCK_MHZ GREATER 0)
    if(C6_SPI_POLLING_DIAGNOSTIC)
        message(FATAL_ERROR "Run only one C6 SPI diagnostic at a time")
    endif()
    math(EXPR C6_SPI_RUNTIME_CLOCK_HZ "${C6_SPI_RUNTIME_CLOCK_MHZ} * 1000000")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE C6_SPI_RUNTIME_CLOCK_HZ=${C6_SPI_RUNTIME_CLOCK_HZ})
    target_sources(${COMPONENT_LIB} PRIVATE "c6_spi_runtime_clock.c")
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=spi_device_transmit" "-Wl,--wrap=spi_device_polling_transmit" "-Wl,--undefined=__wrap_spi_device_transmit" "-Wl,--undefined=__wrap_spi_device_polling_transmit")
endif()
