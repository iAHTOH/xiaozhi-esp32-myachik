#include "wifi_board.h"
#include "codecs/es8311_audio_codec.h"
#include "display/lcd_display.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "led/single_led.h"
#include "assets/lang_config.h"
#include <wifi_station.h>
#include <esp_log.h>
#include <esp_efuse_table.h>
#include <driver/i2c_master.h>

#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_gc9a01.h>
#include "system_reset.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include <esp_timer.h>
#include "i2c_device.h"
#include <esp_lcd_panel_vendor.h>
#include <driver/spi_common.h>
#include "power_save_timer.h"
#include <esp_sleep.h>
#include <driver/rtc_io.h>
#include "esp_vfs_fat.h"
#include "driver/sdmmc_host.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"
#include "sdmmc_cmd.h"
#include <errno.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <cstring>
#include "jpeg_decoder.h"

#define TAG "Spotpear_ESP32_S3_1_28_BOX"

// Фото на экране в режиме ожидания (HOMENET-70)
#define PHOTO_URL "http://10.16.88.3:8092/photo.jpg"
#define PHOTO_JPEG_MAX 64 * 1024
#define PHOTO_REFRESH_MS 60000
#define PHOTO_RETRY_MS 15000

class Cst816d : public I2cDevice {
public:
    struct TouchPoint_t {
        int num = 0;
        int x = -1;
        int y = -1;
    };
    Cst816d(i2c_master_bus_handle_t i2c_bus, uint8_t addr) : I2cDevice(i2c_bus, addr) {
        uint8_t chip_id = ReadReg(0xA3);
        ESP_LOGI(TAG, "Get chip ID: 0x%02X", chip_id);
        read_buffer_ = new uint8_t[6];
    }

    ~Cst816d() {
        delete[] read_buffer_;
    }

    void UpdateTouchPoint() {
        ReadRegs(0x02, read_buffer_, 6);
        if (read_buffer_[0] == 0xFF)
        {
            read_buffer_[0] = 0x00;
        }
        tp_.num = read_buffer_[0] & 0x01;
        tp_.x = ((read_buffer_[1] & 0x0F) << 8) | read_buffer_[2];
        tp_.y = ((read_buffer_[3] & 0x0F) << 8) | read_buffer_[4];
    }

    const TouchPoint_t& GetTouchPoint() {
        return tp_;
    }

private:
    uint8_t* read_buffer_ = nullptr;
    TouchPoint_t tp_;
};

class CustomLcdDisplay : public SpiLcdDisplay {
public:
    CustomLcdDisplay(esp_lcd_panel_io_handle_t io_handle,
                    esp_lcd_panel_handle_t panel_handle,
                    int width,
                    int height,
                    int offset_x,
                    int offset_y,
                    bool mirror_x,
                    bool mirror_y,
                    bool swap_xy)
        : SpiLcdDisplay(io_handle, panel_handle, width, height, offset_x, offset_y, mirror_x, mirror_y, swap_xy) {

        DisplayLockGuard lock(this);
        // 由于屏幕是圆的，所以状态栏需要增加左右内边距
        lv_obj_set_style_pad_left(status_bar_, LV_HOR_RES * 0.33, 0);
        lv_obj_set_style_pad_right(status_bar_, LV_HOR_RES * 0.33, 0);

        // Полноэкранный слой для фото (скрыт по умолчанию)
        photo_overlay_ = lv_obj_create(lv_screen_active());
        lv_obj_set_size(photo_overlay_, width_, height_);
        lv_obj_set_pos(photo_overlay_, 0, 0);
        lv_obj_set_style_radius(photo_overlay_, width_ / 2, 0);
        lv_obj_set_style_clip_corner(photo_overlay_, true, 0);
        lv_obj_set_style_border_width(photo_overlay_, 0, 0);
        lv_obj_set_style_pad_all(photo_overlay_, 0, 0);
        lv_obj_set_style_bg_color(photo_overlay_, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(photo_overlay_, LV_OPA_COVER, 0);
        lv_obj_set_scrollbar_mode(photo_overlay_, LV_SCROLLBAR_MODE_OFF);
        lv_obj_clear_flag(photo_overlay_, LV_OBJ_FLAG_SCROLLABLE);
        photo_img_ = lv_image_create(photo_overlay_);
        lv_obj_center(photo_img_);
        lv_obj_add_flag(photo_overlay_, LV_OBJ_FLAG_HIDDEN);
    }

    uint8_t* GetPhotoBuffer(int slot) {
        if (slot < 0 || slot > 1) {
            return nullptr;
        }
        if (photo_buf_[slot] != nullptr) {
            return photo_buf_[slot];
        }
        size_t bytes = static_cast<size_t>(width_) * height_ * 2;
        photo_buf_[slot] = static_cast<uint8_t*>(heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (photo_buf_[slot] == nullptr) {
            ESP_LOGE(TAG, "Failed to allocate photo buffer (%u bytes)", (unsigned)bytes);
            return nullptr;
        }
        memset(&photo_dsc_[slot], 0, sizeof(lv_image_dsc_t));
        photo_dsc_[slot].header.magic = LV_IMAGE_HEADER_MAGIC;
        photo_dsc_[slot].header.cf = LV_COLOR_FORMAT_RGB565;
        photo_dsc_[slot].header.w = width_;
        photo_dsc_[slot].header.h = height_;
        photo_dsc_[slot].header.stride = width_ * 2;
        photo_dsc_[slot].data_size = bytes;
        photo_dsc_[slot].data = photo_buf_[slot];
        return photo_buf_[slot];
    }

    void ShowPhoto(int slot) {
        if (slot < 0 || slot > 1 || photo_buf_[slot] == nullptr) {
            return;
        }
        DisplayLockGuard lock(this);
        if (photo_overlay_ == nullptr) {
            return;
        }
        lv_image_set_src(photo_img_, &photo_dsc_[slot]);
        lv_obj_remove_flag(photo_overlay_, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(photo_overlay_);
    }

    void HidePhoto() {
        DisplayLockGuard lock(this);
        if (photo_overlay_ != nullptr) {
            lv_obj_add_flag(photo_overlay_, LV_OBJ_FLAG_HIDDEN);
        }
    }

private:
    lv_obj_t* photo_overlay_ = nullptr;
    lv_obj_t* photo_img_ = nullptr;
    lv_image_dsc_t photo_dsc_[2] = {};
    uint8_t* photo_buf_[2] = {nullptr, nullptr};
};

class Spotpear_ESP32_S3_1_28_BOX : public WifiBoard {
private:
    i2c_master_bus_handle_t codec_i2c_bus_;
    i2c_master_bus_handle_t i2c_bus_;
    Button boot_button_;
    Display* display_;
    esp_timer_handle_t touchpad_timer_;
    Cst816d* cst816d_;
    PowerSaveTimer* power_save_timer_;
    esp_lcd_panel_handle_t panel_ = nullptr;

    void InitializePowerSaveTimer() {
        rtc_gpio_init(GPIO_NUM_3);
        rtc_gpio_set_direction(GPIO_NUM_3, RTC_GPIO_MODE_OUTPUT_ONLY);
        rtc_gpio_set_level(GPIO_NUM_3, 1);

        // Фото-режим: не гасим экран и не уходим в deep sleep по таймеру простоя
        // (устройство работает как фоторамка/ассистент; при простое без сети остаётся на связи).
        power_save_timer_ = new PowerSaveTimer(-1, -1, -1);
        power_save_timer_->OnEnterSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(true);
            GetBacklight()->SetBrightness(1);
        });
        power_save_timer_->OnExitSleepMode([this]() {
            GetDisplay()->SetPowerSaveMode(false);
            GetBacklight()->RestoreBrightness();
        });
        power_save_timer_->OnShutdownRequest([this]() {
            ESP_LOGI(TAG, "Shutting down");
            rtc_gpio_set_level(GPIO_NUM_3, 0);
            // 启用保持功能，确保睡眠期间电平不变
            rtc_gpio_hold_en(GPIO_NUM_3);
            esp_lcd_panel_disp_on_off(panel_, false); //关闭显示
            esp_deep_sleep_start();
        });
        power_save_timer_->SetEnabled(true);
    }

    void InitializeCodecI2c() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_0,
            .sda_io_num = AUDIO_CODEC_I2C_SDA_PIN,
            .scl_io_num = AUDIO_CODEC_I2C_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &codec_i2c_bus_));
    }

    void InitializeCodecI2c_Touch() {
        // Initialize I2C peripheral
        i2c_master_bus_config_t i2c_bus_cfg = {
            .i2c_port = I2C_NUM_1,
            .sda_io_num = TP_PIN_NUM_TP_SDA,
            .scl_io_num = TP_PIN_NUM_TP_SCL,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&i2c_bus_cfg, &i2c_bus_));
    }

    static void touchpad_timer_callback(void* arg) {
        auto& board = (Spotpear_ESP32_S3_1_28_BOX&)Board::GetInstance();
        auto touchpad = board.GetTouchpad();
        static bool was_touched = false;
        static int64_t touch_start_time = 0;
        const int64_t TOUCH_THRESHOLD_MS = 500;  // 触摸时长阈值，超过500ms视为长按

        touchpad->UpdateTouchPoint();
        auto touch_point = touchpad->GetTouchPoint();

        // 检测触摸开始
        if (touch_point.num > 0 && !was_touched) {
            was_touched = true;
            touch_start_time = esp_timer_get_time() / 1000; // 转换为毫秒
        }
        // 检测触摸释放
        else if (touch_point.num == 0 && was_touched) {
            was_touched = false;
            int64_t touch_duration = (esp_timer_get_time() / 1000) - touch_start_time;

            // 只有短触才触发
            if (touch_duration < TOUCH_THRESHOLD_MS) {
                auto& app = Application::GetInstance();
                if (app.GetDeviceState() == kDeviceStateStarting &&
                    !WifiStation::GetInstance().IsConnected()) {
                    board.ResetWifiConfiguration();
                }
                app.ToggleChatState();
            }
        }
    }

    void InitializeCst816DTouchPad() {
        ESP_LOGI(TAG, "Init Cst816D");
        cst816d_ = new Cst816d(i2c_bus_, 0x15);

        // 创建定时器，10ms 间隔
        esp_timer_create_args_t timer_args = {
            .callback = touchpad_timer_callback,
            .arg = NULL,
            .dispatch_method = ESP_TIMER_TASK,
            .name = "touchpad_timer",
            .skip_unhandled_events = true,
        };

        ESP_ERROR_CHECK(esp_timer_create(&timer_args, &touchpad_timer_));
        ESP_ERROR_CHECK(esp_timer_start_periodic(touchpad_timer_, 10 * 1000)); // 10ms = 10000us
    }

    // SPI初始化
    void InitializeSpi() {
        ESP_LOGI(TAG, "Initialize SPI bus");
        spi_bus_config_t buscfg = GC9A01_PANEL_BUS_SPI_CONFIG(DISPLAY_SPI_SCLK_PIN, DISPLAY_SPI_MOSI_PIN,
                                    DISPLAY_WIDTH * DISPLAY_HEIGHT * sizeof(uint16_t));
        ESP_ERROR_CHECK(spi_bus_initialize(SPI3_HOST, &buscfg, SPI_DMA_CH_AUTO));
    }

    // GC9A01初始化
    void InitializeGc9a01Display() {
        ESP_LOGI(TAG, "Init GC9A01 display");
        ESP_LOGI(TAG, "Install panel IO");
        esp_lcd_panel_io_handle_t io_handle = NULL;
        esp_lcd_panel_io_spi_config_t io_config = GC9A01_PANEL_IO_SPI_CONFIG(DISPLAY_SPI_CS_PIN, DISPLAY_SPI_DC_PIN, 0, NULL);
        io_config.pclk_hz = DISPLAY_SPI_SCLK_HZ;
        ESP_ERROR_CHECK(esp_lcd_new_panel_io_spi(SPI3_HOST, &io_config, &io_handle));

        ESP_LOGI(TAG, "Install GC9A01 panel driver");
        esp_lcd_panel_handle_t panel_handle = NULL;
        esp_lcd_panel_dev_config_t panel_config = {};
        panel_config.reset_gpio_num = DISPLAY_SPI_RESET_PIN;    // Set to -1 if not use
        panel_config.rgb_endian = LCD_RGB_ENDIAN_BGR;           //LCD_RGB_ENDIAN_RGB;
        panel_config.bits_per_pixel = 16;

        ESP_ERROR_CHECK(esp_lcd_new_panel_gc9a01(io_handle, &panel_config, &panel_handle));
        ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_handle));
        ESP_ERROR_CHECK(esp_lcd_panel_init(panel_handle));
        ESP_ERROR_CHECK(esp_lcd_panel_invert_color(panel_handle, true));
        ESP_ERROR_CHECK(esp_lcd_panel_mirror(panel_handle, true, false));
        ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_handle, true));

        uint8_t data_0x62[] = { 0x18, 0x0D, 0x71, 0xED, 0x70, 0x70, 0x18, 0x0F, 0x71, 0xEF, 0x70, 0x70 };
        esp_lcd_panel_io_tx_param(io_handle, 0x62, data_0x62, sizeof(data_0x62));

        uint8_t data_0x63[] = { 0x18, 0x11, 0x71, 0xF1, 0x70, 0x70, 0x18, 0x13, 0x71, 0xF3, 0x70, 0x70 };
        esp_lcd_panel_io_tx_param(io_handle, 0x63, data_0x63, sizeof(data_0x63));

        display_ = new CustomLcdDisplay(io_handle, panel_handle,
                                    DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_OFFSET_X, DISPLAY_OFFSET_Y, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y, DISPLAY_SWAP_XY);

    }

    bool TryMountSdmmc(sdmmc_card_t** out_card, int freq_khz, uint32_t slot_flags) {
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        host.max_freq_khz = freq_khz;
        sdmmc_slot_config_t slot_config = SDMMC_SLOT_CONFIG_DEFAULT();
        slot_config.width = 1;
        slot_config.clk = SD_SDMMC_CLK;
        slot_config.cmd = SD_SDMMC_CMD;
        slot_config.d0 = SD_SDMMC_D0;
        slot_config.flags = slot_flags;

        esp_vfs_fat_sdmmc_mount_config_t mount_config = {};
        mount_config.format_if_mount_failed = false;
        mount_config.max_files = 5;
        mount_config.allocation_unit_size = 16 * 1024;

        esp_err_t ret = esp_vfs_fat_sdmmc_mount("/sdcard", &host, &slot_config, &mount_config, out_card);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SDMMC mount failed (freq=%d flags=0x%x): %s", freq_khz, (unsigned)slot_flags, esp_err_to_name(ret));
            return false;
        }
        ESP_LOGI(TAG, "SD mounted via SDMMC (freq=%d flags=0x%x)", freq_khz, (unsigned)slot_flags);
        return true;
    }

    bool TryMountSdspi(sdmmc_card_t** out_card, int freq_khz) {
        spi_bus_config_t buscfg = {};
        buscfg.mosi_io_num = SD_SDMMC_CMD;
        buscfg.miso_io_num = SD_SDMMC_D0;
        buscfg.sclk_io_num = SD_SDMMC_CLK;
        buscfg.quadwp_io_num = -1;
        buscfg.quadhd_io_num = -1;
        buscfg.max_transfer_sz = 4000;
        esp_err_t ret = spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO);
        if (ret != ESP_OK && ret != ESP_ERR_INVALID_STATE) {
            ESP_LOGW(TAG, "SDSPI bus init failed: %s", esp_err_to_name(ret));
            return false;
        }

        sdmmc_host_t host = SDSPI_HOST_DEFAULT();
        host.slot = SPI2_HOST;
        host.max_freq_khz = freq_khz;
        sdspi_device_config_t slot_config = SDSPI_DEVICE_CONFIG_DEFAULT();
        slot_config.host_id = SPI2_HOST;
        slot_config.gpio_cs = SD_SDMMC_D3;

        esp_vfs_fat_sdmmc_mount_config_t mount_config = {};
        mount_config.format_if_mount_failed = false;
        mount_config.max_files = 5;
        mount_config.allocation_unit_size = 16 * 1024;

        ret = esp_vfs_fat_sdspi_mount("/sdcard", &host, &slot_config, &mount_config, out_card);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "SDSPI mount failed (freq=%d): %s", freq_khz, esp_err_to_name(ret));
            return false;
        }
        ESP_LOGI(TAG, "SD mounted via SDSPI (freq=%d)", freq_khz);
        return true;
    }

    void InitializeSdCard() {
        ESP_LOGI(TAG, "Init SD card (SDMMC 1-bit CLK=17 CMD=18 D0=21, fallback SDSPI CS=13)");
        // Как в демо Spotpear: D3 (CS) держим высоким, данные только по D0
        gpio_config_t d3_conf = {};
        d3_conf.pin_bit_mask = 1ULL << SD_SDMMC_D3;
        d3_conf.mode = GPIO_MODE_OUTPUT;
        d3_conf.pull_up_en = GPIO_PULLUP_ENABLE;
        d3_conf.pull_down_en = GPIO_PULLDOWN_DISABLE;
        d3_conf.intr_type = GPIO_INTR_DISABLE;
        gpio_config(&d3_conf);
        gpio_set_level(SD_SDMMC_D3, 1);

        sdmmc_card_t* card = nullptr;
        bool mounted = TryMountSdmmc(&card, 8000, 0);
        if (!mounted) {
            mounted = TryMountSdmmc(&card, 1000, SDMMC_SLOT_FLAG_INTERNAL_PULLUP);
        }
        if (!mounted) {
            gpio_reset_pin(SD_SDMMC_D3);
            mounted = TryMountSdspi(&card, 4000);
        }
        if (!mounted) {
            ESP_LOGE(TAG, "SD mount failed: all attempts exhausted");
            GetDisplay()->ShowNotification("SD FAIL", 3000);
            return;
        }
        sdmmc_card_print_info(stdout, card);
        uint64_t total_bytes = 0, free_bytes = 0;
        if (esp_vfs_fat_info("/sdcard", &total_bytes, &free_bytes) == ESP_OK) {
            ESP_LOGI(TAG, "SD mounted: total=%u MB free=%u MB", (unsigned)(total_bytes >> 20), (unsigned)(free_bytes >> 20));
        }
        // 8.3 имя: в некоторых сборках FATFS LFN отключён
        FILE* f = fopen("/sdcard/sdtest.txt", "w");
        if (f) {
            fprintf(f, "SD OK: custom xiaozhi v2.0.3 board=sp-esp32-s3-1.28-box\n");
            fclose(f);
            // Проверяем, что файл реально читается
            FILE* rf = fopen("/sdcard/sdtest.txt", "r");
            if (rf) {
                char line[128] = {0};
                if (fgets(line, sizeof(line), rf)) {
                    ESP_LOGI(TAG, "SD readback: %s", line);
                }
                fclose(rf);
            }
            ESP_LOGI(TAG, "SD test file written: /sdcard/sdtest.txt");
        } else {
            ESP_LOGE(TAG, "SD test file write failed: errno=%d", errno);
        }
        GetDisplay()->ShowNotification("SD OK", 5000);
    }

    void InitializeButtons() {
        boot_button_.OnClick([this]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateStarting && !WifiStation::GetInstance().IsConnected()) {
                ResetWifiConfiguration();
            }
            app.ToggleChatState();
        });
    }

    static bool FetchPhotoInto(uint8_t* out_rgb565, uint8_t* jpeg_buf, size_t jpeg_cap) {
        auto http = Board::GetInstance().GetNetwork()->CreateHttp(3);
        if (!http) {
            return false;
        }
        http->SetTimeout(5000);
        if (!http->Open("GET", PHOTO_URL)) {
            ESP_LOGW(TAG, "Photo: HTTP open failed");
            return false;
        }
        int status = http->GetStatusCode();
        if (status != 200) {
            ESP_LOGW(TAG, "Photo: HTTP status %d", status);
            http->Close();
            return false;
        }
        size_t total = 0;
        bool ok = true;
        while (total < jpeg_cap) {
            int ret = http->Read(reinterpret_cast<char*>(jpeg_buf) + total, jpeg_cap - total);
            if (ret < 0) {
                ok = false;
                break;
            }
            if (ret == 0) {
                break;
            }
            total += static_cast<size_t>(ret);
        }
        http->Close();
        if (!ok || total < 100 || total >= jpeg_cap) {
            ESP_LOGW(TAG, "Photo: download failed (%u bytes)", (unsigned)total);
            return false;
        }

        esp_jpeg_image_cfg_t cfg = {};
        cfg.indata = jpeg_buf;
        cfg.indata_size = total;
        cfg.outbuf = out_rgb565;
        cfg.outbuf_size = static_cast<uint32_t>(DISPLAY_WIDTH * DISPLAY_HEIGHT * 2);
        cfg.out_format = JPEG_IMAGE_FORMAT_RGB565;
        cfg.out_scale = JPEG_IMAGE_SCALE_0;
        cfg.flags.swap_color_bytes = 0;  // LVGL RGB565 = little-endian
        esp_jpeg_image_output_t out = {};
        esp_err_t err = esp_jpeg_decode(&cfg, &out);
        if (err != ESP_OK || out.width != DISPLAY_WIDTH || out.height != DISPLAY_HEIGHT) {
            ESP_LOGW(TAG, "Photo: decode failed %s (%ux%u)", esp_err_to_name(err), out.width, out.height);
            return false;
        }
        ESP_LOGI(TAG, "Photo: decoded %u bytes JPEG -> %ux%u", (unsigned)total, out.width, out.height);
        return true;
    }

    void PhotoSlideshowLoop() {
        auto* display = static_cast<CustomLcdDisplay*>(display_);
        uint8_t* jpeg_buf = static_cast<uint8_t*>(heap_caps_malloc(PHOTO_JPEG_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (jpeg_buf == nullptr) {
            ESP_LOGE(TAG, "Photo: failed to allocate JPEG buffer");
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(3000));

        int active_slot = -1;
        int next_slot = 0;
        bool has_photo = false;
        bool photo_shown = false;
        int64_t idle_since_ms = 0;
        int64_t hold_until_ms = 0;
        int64_t next_fetch_ms = 0;
        int64_t last_autostart_ms = 0;
        int64_t voice_start_ms = 0;
        DeviceState last_state = kDeviceStateUnknown;
        bool voice_holding = false;

        while (true) {
            vTaskDelay(pdMS_TO_TICKS(200));
            auto& app = Application::GetInstance();
            DeviceState state = app.GetDeviceState();
            int64_t now_ms = esp_timer_get_time() / 1000;
            bool voice = app.IsVoiceDetected();

            if (state != last_state) {
                ESP_LOGI(TAG, "Photo: state %d -> %d", (int)last_state, (int)state);
                last_state = state;
            }

            // Локальный wake-word отключён: после загрузки/обрыва сами открываем
            // аудиоканал и остаёмся в режиме прослушивания (сервер фильтрует «Люся»).
            if (state == kDeviceStateIdle && WifiStation::GetInstance().IsConnected() &&
                now_ms - last_autostart_ms >= 5000) {
                last_autostart_ms = now_ms;
                ESP_LOGI(TAG, "Photo: auto-start listening");
                app.ToggleChatState();
            }

            // Короткие шорохи (< 0.9 с) не прячут фото; устойчивая речь — прячет.
            bool persistent_voice = false;
            if (state == kDeviceStateListening) {
                if (voice) {
                    if (voice_start_ms == 0) {
                        voice_start_ms = now_ms;
                    }
                    persistent_voice = (now_ms - voice_start_ms >= 900);
                } else {
                    voice_start_ms = 0;
                }
            } else {
                voice_start_ms = 0;
            }
            if (persistent_voice) {
                hold_until_ms = now_ms + 2000;
                if (!voice_holding) {
                    voice_holding = true;
                    ESP_LOGI(TAG, "Photo: hiding for speech");
                }
            } else if (voice_holding && state != kDeviceStateListening) {
                voice_holding = false;
            }

            bool active_state = (state == kDeviceStateIdle || state == kDeviceStateListening);
            if (!active_state) {
                if (photo_shown) {
                    display->HidePhoto();
                    photo_shown = false;
                    ESP_LOGI(TAG, "Photo: hidden (state=%d)", (int)state);
                }
                if (hold_until_ms < now_ms + 1500) {
                    hold_until_ms = now_ms + 1500;
                }
                idle_since_ms = 0;
                voice_holding = false;
                continue;
            }

            if (now_ms < hold_until_ms) {
                if (photo_shown) {
                    display->HidePhoto();
                    photo_shown = false;
                }
                idle_since_ms = 0;
                continue;
            }
            voice_holding = false;

            if (idle_since_ms == 0) {
                idle_since_ms = now_ms;
            }

            // Сначала показываем закэшированное фото, затем обновляем раз в минуту.
            if (has_photo && !photo_shown && now_ms - idle_since_ms >= 800) {
                display->ShowPhoto(active_slot);
                photo_shown = true;
                ESP_LOGI(TAG, "Photo: shown cached");
            }

            if (now_ms >= next_fetch_ms && now_ms - idle_since_ms >= 1500) {
                if (!WifiStation::GetInstance().IsConnected()) {
                    next_fetch_ms = now_ms + 5000;
                    continue;
                }
                uint8_t* buf = display->GetPhotoBuffer(next_slot);
                if (buf == nullptr) {
                    next_fetch_ms = now_ms + 30000;
                    continue;
                }
                if (FetchPhotoInto(buf, jpeg_buf, PHOTO_JPEG_MAX)) {
                    active_slot = next_slot;
                    next_slot = 1 - next_slot;
                    has_photo = true;
                    display->ShowPhoto(active_slot);
                    photo_shown = true;
                    next_fetch_ms = now_ms + PHOTO_REFRESH_MS;
                } else {
                    next_fetch_ms = now_ms + PHOTO_RETRY_MS;
                }
            }
        }
    }

    void StartPhotoSlideshow() {
        xTaskCreate([](void* arg) {
            static_cast<Spotpear_ESP32_S3_1_28_BOX*>(arg)->PhotoSlideshowLoop();
            vTaskDelete(nullptr);
        }, "photo_slideshow", 8192, this, 2, nullptr);
    }

public:
    Spotpear_ESP32_S3_1_28_BOX() : boot_button_(BOOT_BUTTON_GPIO) {

        gpio_set_direction(TP_PIN_NUM_TP_INT, GPIO_MODE_INPUT);
        int level = gpio_get_level(TP_PIN_NUM_TP_INT);
        if (level == 1) {
            InitializeCodecI2c_Touch();
            InitializeCst816DTouchPad();
        }
        InitializePowerSaveTimer();
        InitializeCodecI2c();
        InitializeSpi();
        InitializeGc9a01Display();
        InitializeSdCard();
        InitializeButtons();
        GetBacklight()->RestoreBrightness();
        StartPhotoSlideshow();
    }

    virtual Led* GetLed() override {
        static SingleLed led(BUILTIN_LED_GPIO);
        return &led;
    }

    virtual Display* GetDisplay() override {
        return display_;
    }

    virtual Backlight* GetBacklight() override {
        static PwmBacklight backlight(DISPLAY_BACKLIGHT_PIN, DISPLAY_BACKLIGHT_OUTPUT_INVERT);
        return &backlight;
    }

    virtual AudioCodec* GetAudioCodec() override {
        static Es8311AudioCodec audio_codec(codec_i2c_bus_, I2C_NUM_0, AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
            AUDIO_I2S_GPIO_MCLK, AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN,
            AUDIO_CODEC_PA_PIN, AUDIO_CODEC_ES8311_ADDR);
        return &audio_codec;
    }

    Cst816d* GetTouchpad() {
        return cst816d_;
    }

    virtual void SetPowerSaveMode(bool enabled) override {
        if (!enabled) {
            power_save_timer_->WakeUp();
        }
        WifiBoard::SetPowerSaveMode(enabled);
    }
};

DECLARE_BOARD(Spotpear_ESP32_S3_1_28_BOX);
