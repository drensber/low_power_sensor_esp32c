# Copyright (c) 2025 Espressif Systems (Shanghai) Co., Ltd.
# SPDX-License-Identifier: Apache-2.0

cmake_minimum_required(VERSION 3.20.0)

list(APPEND EXTRA_CONF_FILE "${CMAKE_CURRENT_SOURCE_DIR}/../lp_hp_shared.conf")

# Tell Zephyr to look in this app's directory for snippets
list(APPEND SNIPPET_ROOT ${CMAKE_CURRENT_SOURCE_DIR})

find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})

message(STATUS "${BOARD} compiles as lpcore_image in this build")
project(low_power_sensor_lpcore)

zephyr_include_directories(include ../include)

target_sources(app PRIVATE src/main.c src/aht20.c)
