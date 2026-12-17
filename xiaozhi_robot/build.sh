#!/usr/bin/env bash
set -e
source /root/esp/esp-idf-v6.0.3/export.sh >/dev/null 2>&1
cd /root/xiaozhi-esp32cam
cp /mnt/c/Users/User/.gemini/antigravity/scratch/esp32cam/xiaozhi_robot/config.h main/boards/bread-compact-wifi-s3cam/config.h
cp /mnt/c/Users/User/.gemini/antigravity/scratch/esp32cam/xiaozhi_robot/compact_wifi_board_s3cam.cc main/boards/bread-compact-wifi-s3cam/compact_wifi_board_s3cam.cc
cp /mnt/c/Users/User/.gemini/antigravity/scratch/esp32cam/xiaozhi_robot/sdkconfig.esp32cam sdkconfig.esp32cam
rm -rf build sdkconfig
export SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.defaults.esp32s3;sdkconfig.esp32cam"
idf.py set-target esp32s3
idf.py build
