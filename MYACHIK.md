# Мячик — приватный форк xiaozhi-esp32

Форк `xiaozhi-esp32` **v2.0.3** для устройства **Spotpear ESP32-S3 1.28 Box** (Мячик, MAC `90:70:69:32:a4:d8`).
Используется с self-hosted сервером xiaozhi на hnas (`http://10.16.88.3:8003/xiaozhi/ota/`).

## Отличия от upstream v2.0.3

1. **SD-карта (microSD/TF, SDMMC 1-bit)** — `main/boards/sp-esp32-s3-1.28-box/config.h` и `sp-esp32-s3-1.28-box.cc`:
   - пины: `CLK=GPIO17`, `CMD=GPIO18`, `D0=GPIO21`, `D3=GPIO13` (по wiki/demo Spotpear);
   - попытки по порядку: SDMMC 1-bit 8 МГц → SDMMC 1 МГц с внутренними pull-up → SDSPI (SPI2, CS=13, MOSI=18, SCK=17, MISO=21, 4 МГц);
   - при успехе монтирует `/sdcard` и пишет проверочный файл **`/sdcard/sdtest.txt`** (8.3-имя: `CONFIG_FATFS_LFN_NONE=y`, длинные имена не поддерживаются), читает его обратно и логирует размер/свободное место; ошибка не блокирует загрузку;
   - проверено на карте 2 ГБ FAT32 (SDSC, 1838 МБ): `SD mounted via SDMMC (freq=8000)`, файл `sdtest.txt` записан и прочитан.
2. **Локальный wake-word отключён** (`CONFIG_WAKE_WORD_DISABLED=y`, `CONFIG_USE_AFE_WAKE_WORD`/`CONFIG_SEND_WAKE_WORD_DATA` выключены): прошивка, как и стоковая, постоянно шлёт звук на сервер, а кодовое слово «Люся» фильтрует сервер. Иначе встроенный WakeNet требовал «Нихао Сяожи». После загрузки/обрыва прошивка сама открывает аудиоканал и переходит в режим прослушивания (`auto-start listening` в `photo_slideshow`), без нажатия на экран; при простое таймер PowerSave не гасит экран и не уходит в deep sleep.
3. **Русский интерфейс** (`CONFIG_LANGUAGE_RU_RU=y`) вместо китайского по умолчанию.
4. **Отладочная консоль по USB-Serial/JTAG** (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`, 115200) — логи видны на `/dev/ttyACM0` (при сбросе/загрузке).
5. **Убрана зависимость `espressif2022/image_player`** из `main/idf_component.yml` — версии `1.1.0~1` нет в реестре, компонент для этой платы не используется.
6. **Фото из Immich на экране в режиме ожидания** (`HOMENET-70`, `main/boards/sp-esp32-s3-1.28-box/sp-esp32-s3-1.28-box.cc`):
   - фоновая задача `photo_slideshow` (приоритет 2) раз в 60 с запрашивает `http://10.16.88.3:8092/photo.jpg` (сервис `myachik-photos` на hnas отдаёт случайное превью фото Евгении из Immich, обрезанное в 240×240 baseline JPEG);
   - JPEG скачивается в PSRAM (до 64 КБ) и декодируется `esp_jpeg` (`JPEG_IMAGE_FORMAT_RGB565`, `swap_color_bytes=0`) в двойной буфер 240×240 RGB565 в PSRAM;
   - полноэкранный слой `photo_overlay_` с круглой маской показывается в состоянии `idle`/`listening`, когда нет голоса и прошла пауза (8 с после голоса, 3 с после ответа); при `speaking`/подключении/голосе фото скрывается, после паузы возвращается (сначала кэшированное, затем обновляется);
   - если сервер недоступен — повтор через 15 с, экран продолжает показывать последнее фото.

## Сборка

ESP-IDF 5.4 или новее (проверено на `espressif/idf:release-v5.4`, IDF 5.4.5):

```bash
docker run --rm -v "$PWD":/project -w /project espressif/idf:release-v5.4 \
  bash -lc 'git config --global --add safe.directory /project; ./myachik/build.sh'
```

Скрипт `myachik/build.sh` ставит target `esp32s3`, выбирает плату `CONFIG_BOARD_TYPE_ESP32_S3_1_28_BOX=y`, отключает локальный wake-word, включает русский язык и USB-консоль, запускает `idf.py build`.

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

## Отладка

Логи загрузки: сбросить плату (`esptool --port /dev/ttyACM0 read-mac` или кнопка) и сразу читать `/dev/ttyACM0` на 115200.
Признаки: `SD mounted via SDMMC/SDSPI`, `SD mounted: total=... MB`, `SD test file written: /sdcard/sdtest.txt`.

## Откат

Полный дамп стоковой прошивки и NVS хранятся в основном проекте HOMENET:
`bak/xiaozhi/20261229-1400_firmware_dump/` (`xiaozhi_full_20261229.bin`, `xz_nvs_current_20261229.bin`).
