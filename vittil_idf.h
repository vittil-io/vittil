/* vittil internals: the ESP-IDF release under the SDK. Not an API.
 *
 * The one place where releases differ. The SDK's files are written with the
 * current names and include this header for anything a release moved or
 * lacks. Each difference asks the build first (is the header there, is the
 * name defined) and the release number only where the build cannot say. */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "sdkconfig.h"
#include "esp_err.h"
#include "esp_idf_version.h"

/* The app descriptor: esp_app_desc.h from 5.0; before it the same functions
 * in app_update's esp_ota_ops.h, under esp_ota_ names. (Neither, in a file
 * of another component that reads vittil_priv.h without the SDK's own
 * requirements: the check's app.) */
#if __has_include("esp_app_desc.h")
#include "esp_app_desc.h"
#elif __has_include("esp_ota_ops.h")
#include "esp_ota_ops.h"
#define esp_app_get_description esp_ota_get_app_description
#define esp_app_get_elf_sha256  esp_ota_get_app_elf_sha256
#endif

/* esp_read_mac and esp_random: their own headers from 4.4, esp_system.h before. */
#if __has_include("esp_mac.h")
#include "esp_mac.h"
#else
#include "esp_system.h"
#endif
#if __has_include("esp_random.h")
#include "esp_random.h"
#endif

/* An error code later releases added (esp_err.h). The SDK hands it between
 * its own functions only. */
#ifndef ESP_ERR_NOT_ALLOWED
#define ESP_ERR_NOT_ALLOWED 0x10D
#endif

/* esp_reset_reason_t grew at its end: SDIO (10) is the last value every
 * release has, CPU_LOCKUP (15) the last one the SDK names. An enumerator
 * cannot be asked for, so the SDK reads the later ones by value
 * (vittil_upload.c). */
#define VITTIL_RST_CPU_LOCKUP 15

/* Two names 5.1 added that the build cannot be asked for, a function and an
 * enumerator. esp_netif_get_default_netif(): before it the network check
 * asks lwIP for its default interface (vittil_transport.c). ESP_MAC_BASE:
 * before it esp_read_mac names the base MAC by the Wi-Fi station, whose MAC
 * is the base MAC unchanged. */
#define VITTIL_IDF_DEFAULT_NETIF (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 1, 0))
#if !VITTIL_IDF_DEFAULT_NETIF
#define ESP_MAC_BASE ESP_MAC_WIFI_STA
#endif

/* The HTTP client's crt_bundle_attach field, a struct member the build
 * cannot be asked for: from 4.3. Before it an https send is verified against
 * the root the SDK carries (vittil_roots.h). */
#define VITTIL_IDF_CRT_BUNDLE_ATTACH (ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(4, 3, 0))

/* The emulator's Ethernet PHY (vittil_qemu_eth.c): the DP83848 driver left
 * ESP-IDF at 6.0, which has a generic one for any IEEE 802.3 PHY. */
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(6, 0, 0)
#define vittil_idf_eth_phy_new esp_eth_phy_new_generic
#else
#define vittil_idf_eth_phy_new esp_eth_phy_new_dp83848
#endif

/* The coredump before 4.3 has its options under the ESP32's own names
 * (later releases still define them beside their own). 3.3 and 4.0 store
 * Espressif's binary format only: there the SDK reads the options by their
 * later names, brings its own port for its writer (vittil_port.c) and the
 * two image calls the release lacks, and its writer must be on, because the
 * server reads ELF dumps. 4.1 and 4.2 have an ELF writer behind another
 * interface, which was never built here: a build there that asks for the
 * coredump stops and does not ship a device running what was never run. */
#if CONFIG_ESP32_ENABLE_COREDUMP_TO_FLASH && !CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
#if CONFIG_ESP32_COREDUMP_DATA_FORMAT_ELF || CONFIG_ESP32_COREDUMP_DATA_FORMAT_BIN
#error "vittil: the coredump upload is not carried to ESP-IDF 4.1 and 4.2 yet; turn the coredump to flash off"
#endif
#if !CONFIG_VITTIL_WRITER
#error "vittil: before ESP-IDF 4.1 the stock coredump is a binary format the server does not read; keep CONFIG_VITTIL_WRITER on"
#endif
#define VITTIL_IDF_DUMP_OWN_PORT 1
#define CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH 1
#define CONFIG_ESP_COREDUMP_MAX_TASKS_NUM CONFIG_ESP32_CORE_DUMP_MAX_TASKS_NUM
/* A stored dump is whole when the release's own read of it passes (it sums
 * the image). Declared here, not taken from esp_core_dump.h: on these
 * releases the public header and the private one the writer reads carry the
 * same include guard, so a file gets one of the two. */
esp_err_t esp_core_dump_image_get(size_t *out_addr, size_t *out_size);
static inline esp_err_t esp_core_dump_image_check(void)
{
    size_t addr = 0, len = 0;
    return esp_core_dump_image_get(&addr, &len);
}
esp_err_t vittil_port_image_erase(void);
#define esp_core_dump_image_erase vittil_port_image_erase
#else
#define VITTIL_IDF_DUMP_OWN_PORT 0
#endif

/* The panic handler's call for a dump to flash, which the record's fill
 * sits in front of (vittil_record.c): esp_core_dump_write from 5.1,
 * esp_core_dump_to_flash before. A function's name, which the build cannot
 * be asked for. CMakeLists.txt and component.mk name the same one to the
 * linker. */
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 1, 0)
#define vittil_idf_dump_entry      __wrap_esp_core_dump_write
#define vittil_idf_dump_entry_real __real_esp_core_dump_write
#else
#define vittil_idf_dump_entry      __wrap_esp_core_dump_to_flash
#define vittil_idf_dump_entry_real __real_esp_core_dump_to_flash
#endif

/* The panic handler's entry. esp_panic_handler(panic_info_t *) from 4.2,
 * which the crash summary's hook wraps (vittil_summary.c); before it the
 * two entries that take the raw exception frame. Asked of the build by the
 * header that declares it. */
#if __has_include("esp_private/panic_internal.h")
#define VITTIL_IDF_PANIC_INFO 1
#else
#define VITTIL_IDF_PANIC_INFO 0
#endif

/* Whether the summary's hook may call code in flash. From 4.2 the two
 * entries turn the flash cache back on before esp_panic_handler, and IDF's
 * own handler runs from flash after the hook, unless the build keeps the
 * handler in IRAM (the option is undefined, so off, where a release lacks it). */
#define VITTIL_IDF_PANIC_FLASH (VITTIL_IDF_PANIC_INFO && !CONFIG_ESP_PANIC_HANDLER_IRAM)

/* Where the crash summary is kept. The chip's capabilities are in the
 * build's settings from 5.0 (CONFIG_SOC_*), which is also when the first
 * chip without RTC memory arrived; a build that has no such settings is a
 * release where every chip has it. */
#if defined(CONFIG_SOC_CPU_CORES_NUM) && !CONFIG_SOC_RTC_FAST_MEM_SUPPORTED && !CONFIG_SOC_RTC_SLOW_MEM_SUPPORTED
#define VITTIL_IDF_RTC_MEM 0
#else
#define VITTIL_IDF_RTC_MEM 1
#endif

/* What the SDK calls inside the panic: asked for by the crash summary's
 * hook (vittil_summary.c) and the record's fill (vittil_record.c), which
 * define VITTIL_IDF_PANIC_SIDE first. */
#ifdef VITTIL_IDF_PANIC_SIDE
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* The pointer tests (is it internal RAM, is it code): their own header from
 * 5.0, soc_memory_layout.h before. */
#if __has_include("esp_memory_utils.h")
#include "esp_memory_utils.h"
#else
#include "soc/soc_memory_layout.h"
#endif

/* The ROM's printf, for a line inside the panic, and its CRC32: esp_rom's
 * two headers from 4.3; before it the same ROM functions under their own
 * names. */
#if __has_include("esp_rom_sys.h")
#include "esp_rom_sys.h"
#include "esp_rom_crc.h"
#else
#if __has_include("esp32/rom/ets_sys.h") /* 4.0 to 4.2: the chip's name in the path */
#include "esp32/rom/ets_sys.h"
#include "esp32/rom/crc.h"
#else
#include "rom/ets_sys.h"
#include "rom/crc.h"
#endif
#define esp_rom_printf   ets_printf
#define esp_rom_crc32_le crc32_le
#endif

/* The exception frame, whose header moved twice. */
#if __XTENSA__
#if __has_include("xtensa_context.h")
#include "xtensa_context.h"
#elif __has_include("xtensa/xtensa_context.h")
#include "xtensa/xtensa_context.h"
#else
#include "freertos/xtensa_context.h"
#endif
#else
#include "riscv/rvruntime-frames.h"
#endif

/* The task's name: pcTaskGetName from FreeRTOS 9 (ESP-IDF 4.3); the kernel
 * says its own version. */
#if tskKERNEL_VERSION_MAJOR < 9
#define pcTaskGetName pcTaskGetTaskName
#endif

/* Two functions the build cannot be asked for. The current task of a core:
 * xTaskGetCurrentTaskHandleForCore from 5.2, ...ForCPU before. The atomic
 * compare-and-set (one summary per crash): esp_cpu_compare_and_set from
 * 5.0; before it the FreeRTOS port's own, which hands back the old value. */
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 2, 0)
#define xTaskGetCurrentTaskHandleForCore xTaskGetCurrentTaskHandleForCPU
#endif
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 0, 0)
#include "esp_cpu.h"
#define vittil_idf_cas(addr, compare, set) esp_cpu_compare_and_set((addr), (compare), (set))
#else
static inline __attribute__((always_inline)) bool vittil_idf_cas(volatile uint32_t *addr, uint32_t compare,
                                                                 uint32_t set)
{
    uxPortCompareSet(addr, compare, &set);
    return set == compare;
}
#endif

/* The abort or assert line. abort() and assert() hand it to panic_abort(),
 * which keeps it in g_panic_abort_details. A release whose header does not
 * declare that keeps it where no other file can read it; the build then
 * sets VITTIL_ABORT_LINE_WRAP and the SDK's wrap of panic_abort keeps the
 * pointer (vittil_summary.c). */
#if VITTIL_IDF_PANIC_INFO
#include "esp_private/panic_internal.h"
#ifdef VITTIL_ABORT_LINE_WRAP
extern const char *volatile vittil_abort_line;
#else
#define vittil_abort_line g_panic_abort_details
#endif
#else
/* Before 4.2 the panic has no panic_info_t: the SDK's own, with the members
 * it reads, filled from what its panic entries noted of the raw frame
 * (vittil_summary.c, vittil_panic_facts). The abort or assert line comes
 * with it as the description. */
typedef struct {
    int core;
    uint32_t exception; /* VITTIL_EXC_* (vittil_summary.h) */
    bool pseudo_excause;
    const void *frame;
    const void *addr;
    const char *reason;
    const char *description;
} panic_info_t;
void vittil_panic_facts(panic_info_t *info, const void *frame);
/* What those entries read: the flash cache's state, the cause numbers the
 * raw frame carries (PANIC_RSN_*) and the core of a cache error, under the
 * header names 4.0 gave them where the release has those. */
#include "esp_spi_flash.h"
#if __has_include("esp_private/panic_reason.h")
#include "esp_private/panic_reason.h"
#include "esp32/cache_err_int.h"
#else
#include "esp_panic.h"
#include "esp_cache_err_int.h"
#endif
#define vittil_abort_line ((const char *)0)
#endif
#endif /* VITTIL_IDF_PANIC_SIDE */

/* What the SDK's writer calls of espcoredump: asked for by vittil_writer.c,
 * which defines VITTIL_IDF_DUMP_SIDE first. espcoredump's private headers
 * are on the include path only when the writer is on (the build files). */
#ifdef VITTIL_IDF_DUMP_SIDE
#include <string.h>
#if !VITTIL_IDF_DUMP_OWN_PORT
#include "core_dump_checksum.h"
#include "esp_core_dump_port.h"
#include "esp_core_dump_common.h"
#define ELF_CLASS ELFCLASS32
#include "elf.h"
typedef core_dump_header_t vittil_idf_dump_hdr_t;
#else
/* 3.3 and 4.0. The one private header has the flash layer's four functions,
 * a task's three words and the panic-time log; the rest of what the writer
 * names is here: the port's functions (vittil_port.c), no COREDUMP_*_ATTR
 * regions, the checksum the flash layer keeps itself (a CRC32, no padding
 * past a word), the ELF format's first version and the image's header as
 * the first release with the format has them, and the few ELF definitions. */
#include "esp_core_dump_priv.h"
/* The stack pointer's test (esp_stack_ptr_is_sane) is in esp_panic.h up to
 * 3.3.4 and in soc_memory_layout.h after; 4.0 has no esp_panic.h. */
#if __has_include("esp_panic.h")
#include "esp_panic.h"
#endif
#include "soc/soc_memory_layout.h"
typedef struct {
    uint32_t start, size;
} core_dump_mem_seg_header_t;
typedef struct {
    uint32_t data_len, version, tasks_num, tcb_sz, mem_segs_num;
} vittil_idf_dump_hdr_t;
typedef enum { COREDUMP_MEMORY_DRAM, COREDUMP_MEMORY_MAX = 0, COREDUMP_MEMORY_START = 0 } coredump_region_t;
static inline int esp_core_dump_get_user_ram_info(coredump_region_t region, uint32_t *start)
{
    (void)region;
    (void)start;
    return -1;
}
#define COREDUMP_CACHE_SIZE             4
#define esp_core_dump_checksum_size()   4u
#define esp_core_dump_elf_version()     0x0100u
#define esp_core_dump_get_arch_id()     EM_XTENSA

bool vittil_port_init(void *frame, bool pseudo);
void vittil_port_tasks_reset(void);
void *vittil_port_current_task(void);
void *vittil_port_task_next(void *prev);
bool vittil_port_task_snapshot(void *handle, core_dump_task_header_t *task, core_dump_mem_seg_header_t *interrupted);
uint32_t vittil_port_stack(core_dump_task_header_t *task, uint32_t *vaddr, uint32_t *paddr);
uint32_t vittil_port_task_regs(core_dump_task_header_t *task, void **reg_dump);
uint32_t vittil_port_extra_info(void **info);
uint32_t vittil_port_tcb_len(void);
#define esp_core_dump_reset_tasks_snapshots_iter vittil_port_tasks_reset
#define esp_core_dump_get_current_task_handle    vittil_port_current_task
#define esp_core_dump_get_next_task              vittil_port_task_next
#define esp_core_dump_get_task_snapshot          vittil_port_task_snapshot
#define esp_core_dump_get_stack                  vittil_port_stack
#define esp_core_dump_get_task_regs_dump         vittil_port_task_regs
#define esp_core_dump_get_extra_info             vittil_port_extra_info
#define esp_core_dump_get_tcb_len                vittil_port_tcb_len

#define EM_XTENSA       94
#define ET_CORE         4
#define PT_LOAD         1
#define PT_NOTE         4
#define PF_R            4
#define PF_W            2
#define EV_CURRENT      1
#define ELFMAG0         0x7f
#define ELFMAG1         'E'
#define ELFMAG2         'L'
#define ELFMAG3         'F'
#define ELFCLASS32      1
#define ELFDATA2LSB     1
#define ELFOSABI_NONE   0
#define SHN_UNDEF       0
typedef struct {
    uint8_t  e_ident[16];
    uint16_t e_type, e_machine;
    uint32_t e_version, e_entry, e_phoff, e_shoff, e_flags;
    uint16_t e_ehsize, e_phentsize, e_phnum, e_shentsize, e_shnum, e_shstrndx;
} elfhdr;
typedef struct {
    uint32_t p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, p_align;
} elf_phdr;
typedef struct {
    uint32_t n_namesz, n_descsz, n_type;
} elf_note;
typedef struct {
    uint32_t sh_name, sh_type, sh_flags, sh_addr, sh_offset, sh_size, sh_link, sh_info, sh_addralign, sh_entsize;
} elf_shdr;
_Static_assert(sizeof(elfhdr) == 52 && sizeof(elf_phdr) == 32 && sizeof(elf_note) == 12 && sizeof(elf_shdr) == 40,
               "the ELF32 structures");
#endif

/* Where a task's stack starts: xTaskGetStackStart from 6.0, which deprecates
 * pxTaskGetStackStart, the only name before it. */
#if ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(6, 0, 0)
#define xTaskGetStackStart pxTaskGetStackStart
#endif

/* Three things the build cannot be asked for, by the release that changed
 * them. 5.1: the flash layer became five functions of espcoredump; before
 * it the stock writer is handed four function pointers and their state
 * (core_dump_write_config_t), and so is the SDK's. 5.2: the tasks are
 * walked with an iterator (before it, the port's own next), and the image's
 * header has the chip revision. */
#define VITTIL_IDF_DUMP_CFG (ESP_IDF_VERSION < ESP_IDF_VERSION_VAL(5, 1, 0))
#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
#define VITTIL_IDF_DUMP_ITER 1
#include "hal/efuse_hal.h"
#else
#define VITTIL_IDF_DUMP_ITER 0
#endif

/* The flash layer, the same five calls on every release. Its state is the
 * stock's own where the stock hands it over, the SDK's elsewhere. */
#if VITTIL_IDF_DUMP_CFG
static core_dump_write_config_t *vittil_idf_flash_cfg;

/* The stock's four functions for this write; false, nothing kept, when one
 * is missing. */
static inline bool vittil_idf_flash_take(core_dump_write_config_t *cfg)
{
    bool whole = cfg && cfg->prepare && cfg->start && cfg->write && cfg->end;
    vittil_idf_flash_cfg = whole ? cfg : NULL;
    return whole;
}
#define vittil_idf_flash_init()         ESP_OK /* done by the stock entry before it hands the four over */
#define vittil_idf_flash_prepare(len)   vittil_idf_flash_cfg->prepare(vittil_idf_flash_cfg->priv, (len))
#define vittil_idf_flash_start()        vittil_idf_flash_cfg->start(vittil_idf_flash_cfg->priv)
#define vittil_idf_flash_end()          vittil_idf_flash_cfg->end(vittil_idf_flash_cfg->priv)

/* The stock's write sends whole blocks to the flash straight from memory
 * and sums them afterwards (from 5.1 it copies every byte through its own
 * block first). The variables the SDK writes hold memory that changes under
 * the write, the dump's own stack and state among it, and the sum would not
 * match the flash. So each block is copied here first and written from the
 * copy: one block of the stock's size, a multiple of every release's unit. */
static inline esp_err_t vittil_idf_flash_data(const void *d, uint32_t n)
{
    static uint8_t block[32];
    esp_err_t err = ESP_OK;
    for (uint32_t at = 0; err == ESP_OK && at < n; at += sizeof(block)) {
        uint32_t len = n - at < sizeof(block) ? n - at : sizeof(block);
        memcpy(block, (const uint8_t *)d + at, len);
        err = vittil_idf_flash_cfg->write(vittil_idf_flash_cfg->priv, block, len);
    }
    return err;
}
#else
/* The stock write's state, the writer's alone. */
static inline core_dump_write_data_t *vittil_idf_flash_state(void)
{
    static core_dump_write_data_t state;
    return &state;
}
#define vittil_idf_flash_init()         esp_core_dump_write_init()
#define vittil_idf_flash_prepare(len)   esp_core_dump_write_prepare(vittil_idf_flash_state(), (len))
#define vittil_idf_flash_start()        esp_core_dump_write_start(vittil_idf_flash_state())
#define vittil_idf_flash_data(d, n)     esp_core_dump_write_data(vittil_idf_flash_state(), (void *)(d), (n))
#define vittil_idf_flash_end()          esp_core_dump_write_end(vittil_idf_flash_state())
#endif

/* The task after prev (NULL: the first); NULL after the last. */
static inline void *vittil_idf_task_next(void *prev)
{
#if VITTIL_IDF_DUMP_ITER
    static TaskIterator_t it;
    if (!prev) {
        esp_core_dump_task_iterator_init(&it);
    }
    return esp_core_dump_task_iterator_next(&it) != -1 ? it.pxTaskHandle : NULL;
#else
    return esp_core_dump_get_next_task(prev);
#endif
}

/* The image's header, the release's own: the length, the format's version,
 * and the chip revision where the header has the word. */
static inline void vittil_idf_dump_header(vittil_idf_dump_hdr_t *h, uint32_t data_len)
{
    memset(h, 0, sizeof(*h));
    h->data_len = data_len;
    h->version = esp_core_dump_elf_version();
#if VITTIL_IDF_DUMP_ITER
    h->chip_rev = efuse_hal_chip_revision();
#endif
}
#endif /* VITTIL_IDF_DUMP_SIDE */
