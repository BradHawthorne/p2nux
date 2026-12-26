# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 Brad Hawthorne
# The product image: the link to the host and the Wi-Fi station.
idf_component_register(SRCS "main.c" "nic_core.c" "wifi.c" INCLUDE_DIRS "."
                       PRIV_REQUIRES esp_driver_spi esp_driver_gpio esp_timer esp_wifi esp_event)
if(DEFINED ENV{NIC_BUILD})
  target_compile_definitions(${COMPONENT_LIB} PRIVATE NIC_BUILD="$ENV{NIC_BUILD}")
endif()
