// Copyright (c) 2026 Steven Moran · Warp Works Lab. SPDX-License-Identifier: MIT
// Overrides the Arduino libraries' generic application descriptor.
#include "sdkconfig.h"
#include "esp_app_desc.h"
#include "esp_idf_version.h"
#include "firmware_project.h"

#define BRIDGE_STR_(x) #x
#define BRIDGE_STR(x) BRIDGE_STR_(x)

const __attribute__((section(".rodata_desc"), used)) esp_app_desc_t esp_app_desc = {
  .magic_word = ESP_APP_DESC_MAGIC_WORD,
  .secure_version = 0,
  .version = BRIDGE_APP_VERSION,
  .project_name = BRIDGE_PROJECT_NAME,
  .time = __TIME__,
  .date = __DATE__,
  .idf_ver = "v" BRIDGE_STR(ESP_IDF_VERSION_MAJOR) "." BRIDGE_STR(ESP_IDF_VERSION_MINOR) "." BRIDGE_STR(ESP_IDF_VERSION_PATCH),
  .min_efuse_blk_rev_full = CONFIG_ESP_EFUSE_BLOCK_REV_MIN_FULL,
  .max_efuse_blk_rev_full = CONFIG_ESP_EFUSE_BLOCK_REV_MAX_FULL,
  .mmu_page_size = (CONFIG_MMU_PAGE_SIZE == 0x10000) ? 16 : 0,
  .spi_flash_mode = CONFIG_ESPTOOLPY_FLASHMODE_VAL,
};
_Static_assert(CONFIG_MMU_PAGE_SIZE == 0x10000, "Update the application descriptor for this MMU page size");
_Static_assert(sizeof(BRIDGE_PROJECT_NAME) <= sizeof(esp_app_desc.project_name), "Project name is too long");
