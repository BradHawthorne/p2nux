# SPDX-License-Identifier: Apache-2.0
# Copyright (C) 2026 Brad Hawthorne
# c6-nic: the C6's own firmware, an ESP-IDF project; ESP-IDF pinned by esp-idf.pin.json, built by build.sh.
cmake_minimum_required(VERSION 3.16)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
# only what main needs (its dependency closure), not every ESP-IDF component
set(COMPONENTS main)
project(c6-nic)
