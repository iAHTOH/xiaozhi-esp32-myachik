#!/usr/bin/env bash
# Сборка прошивки Мячика (Spotpear ESP32-S3 1.28 Box) из этого форка.
# Запускать в контейнере espressif/idf:release-v5.4 (ESP-IDF >= 5.4):
#   docker run --rm -v "$PWD":/project -w /project espressif/idf:release-v5.4 \
#       bash -lc 'git config --global --add safe.directory /project; ./myachik/build.sh'
set -euo pipefail
cd "$(dirname "$0")/.."
if ! command -v idf.py >/dev/null 2>&1; then
  echo "idf.py не найден: запускай внутри контейнера espressif/idf:release-v5.4" >&2
  exit 1
fi
idf.py set-target esp32s3
# Выбор платы Spotpear ESP32-S3-1.28-BOX
sed -i '/^CONFIG_BOARD_TYPE_/d' sdkconfig
echo 'CONFIG_BOARD_TYPE_ESP32_S3_1_28_BOX=y' >> sdkconfig
# Локальный wake-word отключаем: «Люся» распознаётся серверным фильтром (как в стоковой прошивке Spotpear)
sed -i 's/^CONFIG_USE_AFE_WAKE_WORD=y/# CONFIG_USE_AFE_WAKE_WORD is not set/' sdkconfig
sed -i 's/^# CONFIG_WAKE_WORD_DISABLED is not set/CONFIG_WAKE_WORD_DISABLED=y/' sdkconfig
sed -i 's/^CONFIG_SEND_WAKE_WORD_DATA=y/# CONFIG_SEND_WAKE_WORD_DATA is not set/' sdkconfig
# Русский интерфейс
sed -i '/^CONFIG_LANGUAGE_/d' sdkconfig
echo 'CONFIG_LANGUAGE_RU_RU=y' >> sdkconfig
# Консоль отладки по USB-Serial/JTAG (порт /dev/ttyACM0, 115200)
sed -i 's/^CONFIG_ESP_CONSOLE_UART_DEFAULT=y/# CONFIG_ESP_CONSOLE_UART_DEFAULT is not set/' sdkconfig
sed -i 's/^# CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG is not set/CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y/' sdkconfig
idf.py build
