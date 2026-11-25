#include "opal_tf.h"

#include <stddef.h>
#include <string.h>
#include "driver/sdmmc_host.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "ff.h"
#include "diskio_impl.h"
#include "pin_map.h"
#include "sdmmc_cmd.h"

enum {
    TF_MAX_FREQUENCY_KHZ = 10000,
    TF_COMMAND_TIMEOUT_MS = 180,
    TF_HEALTH_PERIOD_US = 1000000,
    TF_HEALTH_FAILURES = 2,
    TF_ROOT_LIMIT = 96
};

static const char *TAG = "opal_tf";
static const gpio_num_t shared_pins[] = {SDIO_D0, SDIO_CLK, SDIO_CMD};
static sdmmc_card_t card;
static FATFS filesystem;
static opal_tf_status_t status;
static BYTE fat_drive = FF_DRV_NOT_USED;
static bool host_started;
static int64_t next_health;
static unsigned health_failures;

static DSTATUS tf_disk_status(BYTE pdrv)
{
    return pdrv == fat_drive && status.card_online ? STA_PROTECT : STA_NOINIT | STA_NODISK;
}

static DRESULT read_disk(BYTE pdrv, BYTE *buffer, uint32_t sector, UINT count)
{
    if (tf_disk_status(pdrv) & STA_NOINIT) return RES_NOTRDY;
    const uint32_t capacity = (uint32_t)card.csd.capacity;
    if (!buffer || !count || sector >= capacity || count > capacity - sector) return RES_PARERR;
    return sdmmc_read_sectors(&card, buffer, sector, count) == ESP_OK ? RES_OK : RES_ERROR;
}

static DRESULT deny_disk_write(BYTE pdrv, const BYTE *buffer, uint32_t sector, UINT count)
{
    (void)pdrv;
    (void)buffer;
    (void)sector;
    (void)count;
    return RES_WRPRT;
}

static DRESULT disk_control(BYTE pdrv, BYTE command, void *buffer)
{
    if (tf_disk_status(pdrv) & STA_NOINIT) return RES_NOTRDY;
    if (command == CTRL_SYNC) return RES_OK;
    if (!buffer) return RES_PARERR;
    switch (command) {
    case GET_SECTOR_COUNT:
        *(DWORD *)buffer = card.csd.capacity;
        return RES_OK;
    case GET_SECTOR_SIZE:
        *(WORD *)buffer = card.csd.sector_size;
        return RES_OK;
    default:
        /* No formatting, writes, erase, or trim. */
        return RES_PARERR;
    }
}

static const ff_diskio_impl_t read_only_disk = {
    .init = tf_disk_status,
    .status = tf_disk_status,
    .read = read_disk,
    .write = deny_disk_write,
    .ioctl = disk_control
};

static void detach_volume(void)
{
    if (fat_drive == FF_DRV_NOT_USED) return;
    const char volume[] = {(char)('0' + fat_drive), ':', 0};
    f_mount(NULL, volume, 0);
    ff_diskio_unregister(fat_drive);
    fat_drive = FF_DRV_NOT_USED;
    status.mounted = false;
    status.root_count_complete = false;
    status.root_entries = 0;
}

static esp_err_t fat_result(FRESULT result)
{
    switch (result) {
    case FR_OK: return ESP_OK;
    case FR_NO_FILESYSTEM: return ESP_ERR_NOT_SUPPORTED;
    case FR_NOT_READY: return ESP_ERR_INVALID_STATE;
    case FR_NOT_ENOUGH_CORE: return ESP_ERR_NO_MEM;
    default: return ESP_ERR_INVALID_RESPONSE;
    }
}

static esp_err_t mount_and_summarize(void)
{
    esp_err_t err = ff_diskio_get_drive(&fat_drive);
    if (err != ESP_OK) return err;
    ff_diskio_register(fat_drive, &read_only_disk);
    const char volume[] = {(char)('0' + fat_drive), ':', 0};
    FRESULT result = f_mount(&filesystem, volume, 1);
    if (result != FR_OK) {
        detach_volume();
        return fat_result(result);
    }
    status.mounted = true;

    const char directory[] = {volume[0], ':', '/', 0};
    FF_DIR dir;
    result = f_opendir(&dir, directory);
    if (result != FR_OK) return fat_result(result);
    FILINFO info;
    for (;;) {
        result = f_readdir(&dir, &info);
        if (result != FR_OK) break;
        if (!info.fname[0]) {
            status.root_count_complete = true;
            break;
        }
        if (status.root_entries >= TF_ROOT_LIMIT) break;
        ++status.root_entries;
    }
    f_closedir(&dir);
    return fat_result(result);
}

static esp_err_t stop_host(void)
{
    if (!host_started) return ESP_OK;
    const esp_err_t err = sdmmc_host_deinit_slot(SDMMC_HOST_SLOT_1);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) return err;
    host_started = false;
    for (size_t i = 0; i < sizeof(shared_pins) / sizeof(shared_pins[0]); ++i) {
        gpio_reset_pin(shared_pins[i]);
        gpio_set_pull_mode(shared_pins[i], GPIO_FLOATING);
    }
    return ESP_OK;
}

esp_err_t opal_tf_enable(void)
{
    if (host_started) {
        if (status.card_online) return ESP_OK;
        return ESP_ERR_INVALID_STATE;
    }
    status = (opal_tf_status_t){0};
    sdmmc_host_t host = SDMMC_HOST_DEFAULT();
    host.flags = SDMMC_HOST_FLAG_1BIT | SDMMC_HOST_FLAG_DEINIT_ARG;
    host.max_freq_khz = TF_MAX_FREQUENCY_KHZ;
    host.command_timeout_ms = TF_COMMAND_TIMEOUT_MS;
    const sdmmc_slot_config_t slot = {
        .clk = SDIO_CLK,
        .cmd = SDIO_CMD,
        .d0 = SDIO_D0,
        .d1 = GPIO_NUM_NC,
        .d2 = GPIO_NUM_NC,
        .d3 = GPIO_NUM_NC,
        .d4 = GPIO_NUM_NC,
        .d5 = GPIO_NUM_NC,
        .d6 = GPIO_NUM_NC,
        .d7 = GPIO_NUM_NC,
        .cd = SDMMC_SLOT_NO_CD,
        .wp = SDMMC_SLOT_NO_WP,
        .width = 1,
        .flags = SDMMC_SLOT_FLAG_INTERNAL_PULLUP,
    };

    esp_err_t err = sdmmc_host_init();
    if (err == ESP_OK) {
        host_started = true;
        err = sdmmc_host_init_slot(host.slot, &slot);
    }
    if (err == ESP_OK) err = sdmmc_card_init(&host, &card);
    if (err == ESP_OK && (!card.is_mem || !card.csd.capacity || card.csd.sector_size <= 0))
        err = ESP_ERR_NOT_SUPPORTED;
    if (err != ESP_OK) {
        const esp_err_t cleanup = stop_host();
        status.enabled = host_started;
        status.last_error = cleanup == ESP_OK ? err : cleanup;
        ESP_LOGW(TAG, "TF probe: %s (host released=%d)", esp_err_to_name(err), !host_started);
        return status.last_error;
    }

    status.enabled = true;
    status.card_online = true;
    status.capacity_bytes = (uint64_t)(uint32_t)card.csd.capacity * card.csd.sector_size;
    for (size_t i = 0; i + 1 < sizeof(status.name) && i < sizeof(card.cid.name); ++i) {
        const unsigned char ch = (unsigned char)card.cid.name[i];
        if (!ch) break;
        status.name[i] = ch >= 32 && ch < 127 ? (char)ch : '?';
    }
    status.last_error = mount_and_summarize();
    next_health = esp_timer_get_time() + TF_HEALTH_PERIOD_US;
    health_failures = 0;
    ESP_LOGI(TAG, "TF %s: %llu MiB, FAT read-only=%d, root entries=%lu, status=%s",
             status.name, (unsigned long long)(status.capacity_bytes >> 20), status.mounted,
             (unsigned long)status.root_entries, esp_err_to_name(status.last_error));
    return ESP_OK;
}

esp_err_t opal_tf_disable(void)
{
    detach_volume();
    status.card_online = false;
    const esp_err_t err = stop_host();
    if (err == ESP_OK) status = (opal_tf_status_t){0};
    else status.last_error = err;
    return err;
}

bool opal_tf_poll(int64_t now)
{
    if (!status.card_online || now < next_health) return false;
    next_health = now + TF_HEALTH_PERIOD_US;
    const esp_err_t err = sdmmc_get_status(&card);
    if (err == ESP_OK) {
        health_failures = 0;
        return false;
    }
    if (++health_failures < TF_HEALTH_FAILURES) return false;
    detach_volume();
    status.card_online = false;
    status.last_error = err;
    ESP_LOGW(TAG, "TF stopped responding: %s; turn TF mode off before retrying", esp_err_to_name(err));
    return true;
}

void opal_tf_get_status(opal_tf_status_t *out)
{
    if (out) *out = status;
}
