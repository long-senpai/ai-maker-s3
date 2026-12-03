#pragma once
// The nho microSD (SDIO 4-bit) cua ES3C35P, mount o /sdcard. Khong bao gio tu format.

#include <dirent.h>
#include <driver/sdmmc_host.h>
#include <esp_log.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include <sys/stat.h>
#include <string>

#include "config.h"

class SdCard {
public:
    static constexpr const char* kMount = "/sdcard";

    bool Mount() {
        sdmmc_host_t host = SDMMC_HOST_DEFAULT();
        host.max_freq_khz = SDMMC_FREQ_HIGHSPEED;
        sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
        slot.width = 4;
        slot.clk = SD_CLK_PIN;
        slot.cmd = SD_CMD_PIN;
        slot.d0 = SD_D0_PIN;
        slot.d1 = SD_D1_PIN;
        slot.d2 = SD_D2_PIN;
        slot.d3 = SD_D3_PIN;
        slot.flags |= SDMMC_SLOT_FLAG_INTERNAL_PULLUP;

        esp_vfs_fat_sdmmc_mount_config_t mount = {};
        mount.format_if_mount_failed = false;
        mount.max_files = 4;
        mount.allocation_unit_size = 32 * 1024;

        esp_err_t err = esp_vfs_fat_sdmmc_mount(kMount, &host, &slot, &mount, &card_);
        if (err != ESP_OK) {
            ESP_LOGW(kTag, "SD mount failed: %s (khong co the, hoac the chua format FAT)", esp_err_to_name(err));
            card_ = nullptr;
            return false;
        }
        sdmmc_card_print_info(stdout, card_);
        uint64_t total = 0, free = 0;
        if (esp_vfs_fat_info(kMount, &total, &free) == ESP_OK) {
            ESP_LOGI(kTag, "SD FAT: total %llu MB, free %llu MB", total >> 20, free >> 20);
        }
        ListDir(kMount, 0);
        return true;
    }

    bool mounted() const { return card_ != nullptr; }

private:
    static constexpr const char* kTag = "SdCard";
    sdmmc_card_t* card_ = nullptr;

    void ListDir(const char* path, int depth) {
        DIR* d = opendir(path);
        if (d == nullptr) return;
        int n = 0;
        while (dirent* e = readdir(d)) {
            if (++n > 40) { ESP_LOGI(kTag, "%*s...", depth * 2, ""); break; }
            std::string full = std::string(path) + "/" + e->d_name;
            struct stat st = {};
            stat(full.c_str(), &st);
            bool dir = e->d_type == DT_DIR;
            ESP_LOGI(kTag, "%*s%s%s %ld", depth * 2, "", e->d_name, dir ? "/" : "", dir ? 0L : long(st.st_size));
            if (dir && depth < 1) ListDir(full.c_str(), depth + 1);
        }
        closedir(d);
    }
};
