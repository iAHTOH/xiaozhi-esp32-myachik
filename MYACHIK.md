# Мячик — приватный форк xiaozhi-esp32

Форк `xiaozhi-esp32` **v2.0.3** для устройства **Spotpear ESP32-S3 1.28 Box** (Мячик, MAC `90:70:69:32:a4:d8`).
Используется с self-hosted сервером xiaozhi на hnas (`http://10.16.88.3:8003/xiaozhi/ota/`).

## Отличия от upstream v2.0.3

1. **SD-карта (microSD/TF, SDMMC 1-bit)** — `main/boards/sp-esp32-s3-1.28-box/config.h` и `sp-esp32-s3-1.28-box.cc`:
   - пины: `CLK=GPIO17`, `CMD=GPIO18`, `D0=GPIO21`, `D3=GPIO13` (по wiki/demo Spotpear);
   - `InitializeSdCard()`: D3 удерживается высоким, `esp_vfs_fat_sdmmc_mount("/sdcard", ...)`, 8 МГц, 1-bit, `format_if_mount_failed=false`;
   - при успешном монтировании пишет тестовый файл `/sdcard/xiaozhi_sd_test.txt` и логирует размер/свободное место; ошибка монтирования не блокирует загрузку.
2. **Локальный wake-word отключён** (`CONFIG_WAKE_WORD_DISABLED=y`, `CONFIG_USE_AFE_WAKE_WORD`/`CONFIG_SEND_WAKE_WORD_DATA` выключены): прошивка, как и стоковая, постоянно шлёт звук на сервер, а кодовое слово «Люся» фильтрует сервер. Иначе встроенный WakeNet требует «Нихао Сяожи».
3. **Убрана зависимость `espressif2022/image_player`** из `main/idf_component.yml` — версии `1.1.0~1` нет в реестре, компонент для этой платы не используется (иначе сборка падает на version solving).

## Сборка

ESP-IDF 5.4 или новее (проверено на `espressif/idf:release-v5.4`, IDF 5.4.5):

```bash
docker run --rm -v "$PWD":/project -w /project espressif/idf:release-v5.4 \
  bash -lc 'git config --global --add safe.directory /project; ./myachik/build.sh'
```

Скрипт `myachik/build.sh` ставит target `esp32s3`, выбирает плату `CONFIG_BOARD_TYPE_ESP32_S3_1_28_BOX=y`, отключает локальный wake-word и запускает `idf.py build`.

## Прошивка (NVS с Wi-Fi/OTA сохраняется!)

**Не прошивать merged-образом с 0x0 на всю флеш** — перезапишется NVS (`0x9000`). Прошивать по частям:

```bash
esptool --chip esp32s3 --port /dev/ttyACM0 --baud 460800 \
  --before default_reset --after hard_reset write-flash \
  --flash_mode dio --flash_size 16MB --flash_freq 80m \
  0x0 build/bootloader/bootloader.bin \
  0x8000 build/partition_table/partition-table.bin \
  0xd000 build/ota_data_initial.bin \
  0x20000 build/xiaozhi.bin \
  0x800000 build/generated_assets.bin
```

NVS (`0x9000`) не затрагивается: Wi-Fi `iahtoh.ru`, OTA URL и Client-ID сохраняются.
После прошивки при необходимости коротко нажать кнопку на устройстве.

## Откат

Полный дамп стоковой прошивки и NVS хранятся в основном проекте HOMENET:
`bak/xiaozhi/20261229-1400_firmware_dump/` (`xiaozhi_full_20261229.bin`, `xz_nvs_current_20261229.bin`).
