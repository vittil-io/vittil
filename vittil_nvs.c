/*
 * vittil_nvs.c: the coredump in the NVS partition, for a device whose
 * partition table has no coredump partition (CONFIG_VITTIL_COREDUMP_NVS).
 * An OTA update never changes the table, so such a device could only send a
 * crash summary. With the option it sends a dump, fitted to the NVS
 * partition's size, and nothing of the application changes.
 *
 * Three steps:
 *   1. the lookup. ESP-IDF and the SDK ask the table for the coredump
 *      partition in one way, esp_partition_find_first(data, coredump, NULL).
 *      The linker sends that call here (-Wl,--wrap): when the table has no
 *      coredump partition, the answer is the partition named "nvs". A table
 *      that has one is answered as before and nothing below runs.
 *   2. the crash. The stock coredump erases what it needs of the partition
 *      and writes the dump there (the SDK's writer fits it). What NVS held
 *      is lost: the application starts with an empty NVS, as on a new device.
 *   3. the next boot. vittil_nvs_boot() runs behind the stock
 *      esp_core_dump_init(), before app_main and so before nvs_flash_init():
 *      a whole dump is copied to the heap and the partition erased, so NVS
 *      starts on a blank partition. The upload sends the copy and frees it.
 *
 * The copy does not outlive a reboot; the crash summary (RTC memory) does,
 * so the upload keeps the summary until the dump is delivered.
 *
 * No crash: every pointer is checked before use, the dump's place and
 * length are checked against the partition before the read, the copy is
 * bounded (VITTIL_NVS_DUMP_MAX) and freed on every failure path. The state
 * below is written at startup (one thread, before the scheduler) and then
 * read and freed by the SDK's task alone.
 */
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_partition.h"
#include "vittil_idf.h" /* first: it gives the coredump's options their names on every release */
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#include "esp_core_dump.h"
#endif

#include "vittil_priv.h"

#if CONFIG_VITTIL_COREDUMP_NVS && CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH

static const char *TAG = "vittil";

static struct {
    bool borrowed;  /* the table has no coredump partition: the dump goes to NVS's */
    uint8_t *dump;  /* the dump taken out at startup, on the heap; NULL: none */
    size_t len;
} vittil_nvs;

extern const esp_partition_t *__real_esp_partition_find_first(esp_partition_type_t type,
                                                              esp_partition_subtype_t subtype, const char *label);

/* Step 1. Every other lookup passes through unchanged. */
const esp_partition_t *__wrap_esp_partition_find_first(esp_partition_type_t type, esp_partition_subtype_t subtype,
                                                       const char *label)
{
    const esp_partition_t *p = __real_esp_partition_find_first(type, subtype, label);
    if (!p && type == ESP_PARTITION_TYPE_DATA && subtype == ESP_PARTITION_SUBTYPE_DATA_COREDUMP && !label) {
        p = __real_esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_NVS, "nvs");
    }
    return p;
}

/* Step 3. True when the dump's place is the NVS partition. */
bool vittil_nvs_boot(void)
{
    const esp_partition_t *p =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    if (!p || p->subtype != ESP_PARTITION_SUBTYPE_DATA_NVS) {
        return false; /* a coredump partition of its own, or no NVS partition either */
    }
    vittil_nvs.borrowed = true;
    size_t addr = 0, len = 0;
    if (esp_core_dump_image_get(&addr, &len) != ESP_OK) {
        return true; /* no whole dump: the partition is NVS's own, left as it is */
    }
    if (len < 4 || len > VITTIL_NVS_DUMP_MAX || addr < p->address || len > p->size ||
        addr - p->address > p->size - len) {
        ESP_LOGE(TAG, "coredump in the NVS partition not usable (0x%x, %u bytes): dropped", (unsigned)addr,
                 (unsigned)len);
    } else {
        uint8_t *copy = heap_caps_malloc(len, MALLOC_CAP_SPIRAM);
        if (!copy) {
            copy = malloc(len);
        }
        if (!copy) {
            ESP_LOGE(TAG, "no memory for the coredump (%u bytes): dropped", (unsigned)len);
        } else if (esp_partition_read(p, addr - p->address, copy, len) != ESP_OK) {
            ESP_LOGE(TAG, "coredump read failed: dropped");
            free(copy);
        } else {
            vittil_nvs.dump = copy;
            vittil_nvs.len = len;
        }
    }
    /* a dump was here, taken or not: NVS gets a blank partition */
    esp_err_t e = esp_partition_erase_range(p, 0, p->size);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "NVS partition erase failed (%s)", esp_err_to_name(e));
    }
    return true;
}

bool vittil_nvs_borrowed(void)
{
    return vittil_nvs.borrowed;
}

size_t vittil_nvs_dump(const uint8_t **dump)
{
    if (dump) {
        *dump = vittil_nvs.dump;
    }
    return vittil_nvs.dump ? vittil_nvs.len : 0;
}

void vittil_nvs_drop(void)
{
    free(vittil_nvs.dump);
    vittil_nvs.dump = NULL;
    vittil_nvs.len = 0;
}

#endif /* CONFIG_VITTIL_COREDUMP_NVS && CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH */
