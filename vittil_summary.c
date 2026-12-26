/*
 * vittil_summary.c: the crash summary. A field device updated by OTA keeps the partition table it shipped
 * with, so it may have no coredump partition and no dump is ever written.
 * The summary is what such a crash still leaves: the cause and the fault
 * address, the registers at the fault, the backtrace (walked here on Xtensa;
 * the top of the stack on RISC-V for the server to unwind), the task, the
 * abort or assert line, and the crashed build's ELF SHA and version, so the
 * server decodes it against the right ELF even after an OTA, and the log
 * tail: the newest CONFIG_VITTIL_SUMMARY_LOG_BYTES of the SDK's log ring
 * (vittil_record.c), the lines before the crash.
 *
 * Where it lives: memory the crash reboot does not clear. RTC_NOINIT_ATTR on
 * the chips with RTC memory (RTC slow on esp32, s2, s3; RTC fast on c3, c5,
 * c6, h2, p4); __NOINIT_ATTR in normal RAM on the two without it (c2, c61),
 * where RTC_NOINIT_ATTR is empty (esp_attr.h) and would put it in .bss,
 * zeroed at every boot. The linker places it beside the app's own variables
 * of that kind, so it cannot land on a ULP program; a full region is a link
 * error.
 *
 * The hook: __wrap_esp_panic_handler, linked in front of IDF's handler with
 * -Wl,--wrap=esp_panic_handler (CMakeLists.txt, component.mk), so it runs
 * before anything the handler prints or writes. ESP-IDF has that function
 * from 4.2; before it the hook is in front of the two entries the vectors
 * call with the raw exception frame, panicHandler and
 * xt_unhandled_exception, and reads from the frame what panic_info_t says
 * later ("the entries" below). Its rules, since it runs inside the panic:
 *   - IRAM and DRAM only: no flash, no allocation, no lock, no log; every
 *     IDF call it makes is inline, in ROM (the CRC), or checked at run time
 *     to sit in IRAM; the one exception is the task's name where FreeRTOS
 *     is in flash, taken after the summary is whole (fill);
 *   - no call that masks interrupts: its restore runs at the masking
 *     level, under a high-level interrupt's panic (the interrupt watchdog's
 *     is level 4), and the watchdog's pending interrupt would enter the
 *     panic again before the summary is whole;
 *   - every pointer range-checked before it is read (the frame, each stack
 *     word the walk reads, the abort line, the task's control block, the
 *     log ring);
 *   - once per panic: the first core to enter takes it (compare-and-set),
 *     a second entry (a fault inside the hook, the other core) skips it;
 *   - the magic cleared first and written last, after the CRC32, so a
 *     summary cut off by a second fault is never taken as valid.
 * The boot side trusts nothing: magic, version, size and CRC32 must all
 * match or the area is zeroed. A valid summary stays through normal reboots
 * until it is sent; a newer crash overwrites it.
 */
#include <string.h>
#include <stddef.h>

#include "sdkconfig.h"

/* What the hook itself needs, with the hook: a build without the summary
 * compiles none of it, but for the panic entries of a release before 4.2
 * when the build writes a dump (SUM_RAW: they note the panic's facts for the
 * dump's record). The names a release moved come from vittil_idf.h. */
#define VITTIL_IDF_PANIC_SIDE
#include "vittil.h"
#include "vittil_idf.h"
#include "vittil_summary.h"

#define SUM_RAW (!VITTIL_IDF_PANIC_INFO && (CONFIG_VITTIL_SUMMARY || CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH))

#if CONFIG_VITTIL_SUMMARY || SUM_RAW
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#if VITTIL_IDF_PANIC_INFO
_Static_assert(PANIC_EXCEPTION_DEBUG == VITTIL_EXC_DEBUG && PANIC_EXCEPTION_IWDT == VITTIL_EXC_IWDT &&
               PANIC_EXCEPTION_TWDT == VITTIL_EXC_TWDT && PANIC_EXCEPTION_ABORT == VITTIL_EXC_ABORT &&
               PANIC_EXCEPTION_FAULT == VITTIL_EXC_FAULT, "the summary's exception values are panic_exception_t's");
#endif
#endif

#if __XTENSA__
_Static_assert(offsetof(vittil_summary_t, log_cap) == 568, "the Xtensa log tail at 568");
_Static_assert(sizeof(vittil_summary_t) == 576 + VITTIL_SUMMARY_LOG, "the Xtensa summary is 576 bytes and its log");
#else
_Static_assert(offsetof(vittil_summary_t, log_cap) == 1640, "the RISC-V log tail at 1640");
_Static_assert(sizeof(vittil_summary_t) == 1648 + VITTIL_SUMMARY_LOG, "the RISC-V summary is 1648 bytes and its log");
#if CONFIG_VITTIL_SUMMARY
_Static_assert(sizeof(RvExcFrame) >= VITTIL_SUMMARY_REGS * 4, "RvExcFrame holds the 37 words");
#endif
#endif
_Static_assert(offsetof(vittil_summary_t, regs) == 204, "the registers at 204");
_Static_assert(VITTIL_SUMMARY_LOG <= 0xFFFF, "log_cap and log_len are 16-bit");
_Static_assert(sizeof(vittil_summary_t) <= 4096, "the server takes a summary of at most 4096 bytes");

/* ---- what the hook and the entries share (IRAM) ------------------------- */
#if CONFIG_VITTIL_SUMMARY || SUM_RAW

/* 0 until a panic takes the hook; the first core's compare-and-set wins. */
static volatile uint32_t s_taken;

/* n bytes from a lie in internal data RAM, with no wrap. */
static IRAM_ATTR bool dram_range(uint32_t a, uint32_t n)
{
    return n && a + n > a && esp_ptr_in_dram((const void *)a) && esp_ptr_in_dram((const void *)(a + n - 1));
}

/* The task watchdog set to panic stops the starved task as an abort. From
 * the release where it marks itself (the one that named its option
 * ESP_TASK_WDT_EN) the mark is read; before it the watchdog left its reset
 * hint and called abort(), and the hint is read, when the build placed its
 * reader in IRAM. */
extern esp_reset_reason_t esp_reset_reason_get_hint(void); /* ESP-IDF's, in a private header that moved */

static IRAM_ATTR bool by_task_wdt(void)
{
#if CONFIG_ESP_TASK_WDT_EN
    extern bool g_twdt_isr;
    return g_twdt_isr;
#else
    return esp_ptr_in_iram((const void *)esp_reset_reason_get_hint) && esp_reset_reason_get_hint() == ESP_RST_TASK_WDT;
#endif
}
#endif

#if CONFIG_VITTIL_SUMMARY

static const char *TAG = "vittil";

#if VITTIL_IDF_RTC_MEM
static RTC_NOINIT_ATTR vittil_summary_t s_sum;
#define SUM_WHERE "RTC"
#else
static __NOINIT_ATTR vittil_summary_t s_sum;
#define SUM_WHERE "noinit RAM"
#endif

/* Copied before app_main (a constructor): the hook never reads flash, and a
 * crash before vittil_start still names its build. */
static uint8_t s_build[32];
static char s_fw[32];

__attribute__((constructor)) static void summary_ident(void)
{
    const esp_app_desc_t *d = esp_app_get_description();
    if (d) {
        memcpy(s_build, d->app_elf_sha256, sizeof(s_build));
        strlcpy(s_fw, d->version, sizeof(s_fw));
    }
}

void vittil_summary_set_fw(const char *fw)
{
    if (fw) {
        strlcpy(s_fw, fw, sizeof(s_fw));
    }
}

/* ---- the panic side (IRAM) --------------------------------------------- */

static IRAM_ATTR uint32_t sum_crc(const vittil_summary_t *s)
{
    const uint8_t *from = (const uint8_t *)&s->version;
    return esp_rom_crc32_le(0, from, (uint32_t)(offsetof(vittil_summary_t, crc) - offsetof(vittil_summary_t, version)));
}

/* Copy a string of at most n-1 bytes from DRAM, each byte's address checked
 * before it is read; stops at the first byte outside DRAM. Always ends in a
 * NUL. */
static IRAM_ATTR void copy_dram_str(char *dst, size_t n, const char *src)
{
    size_t i = 0;
    if (src) {
        for (; i + 1 < n && esp_ptr_in_dram(src + i) && src[i]; i++) {
            dst[i] = src[i];
        }
    }
    dst[i] = 0;
}

/* The crashed core's current task, read without masking interrupts (the
 * scheduler-state and current-task calls both mask them); before the
 * scheduler starts it is the task being created, or NULL. */
static IRAM_ATTR void task_name(char *dst, size_t n, int core)
{
    if (core < 0 || core >= portNUM_PROCESSORS) {
        return;
    }
    TaskHandle_t h = xTaskGetCurrentTaskHandleForCore(core);
    if (!h || !dram_range((uint32_t)h, sizeof(void *) * 4)) {
        return; /* a wild handle is never followed */
    }
    copy_dram_str(dst, n, pcTaskGetName(h));
}

#if __XTENSA__
/* A return address as the address of its call: the top two bits are the
 * window's size, not address bits, and the call is the instruction before.
 * ESP-IDF's esp_cpu_process_stack_pc, which a release before 3.3.6 does not
 * have. */
static IRAM_ATTR uint32_t call_pc(uint32_t pc)
{
    if (pc & 0x80000000) {
        pc = (pc & 0x3fffffff) | 0x40000000;
    }
    return pc - 3;
}
#endif

static IRAM_ATTR void fill_regs(vittil_summary_t *s, uint32_t f)
{
#if __XTENSA__
    if (!dram_range(f, sizeof(XtExcFrame))) {
        return;
    }
    const XtExcFrame *x = (const XtExcFrame *)f;
    const uint32_t *a = (const uint32_t *)&x->a0;
    s->regs[0] = x->pc;
    s->regs[1] = x->ps;
    for (int i = 0; i < 16; i++) {
        s->regs[2 + i] = a[i];
    }
    s->regs[18] = x->sar;
    s->regs[19] = x->exccause;
    s->regs[20] = x->excvaddr;
#if XCHAL_HAVE_LOOPS /* the esp32s2 has no loop registers; theirs stay 0 */
    s->regs[21] = x->lbeg;
    s->regs[22] = x->lend;
    s->regs[23] = x->lcount;
#endif
    s->cause = x->exccause;
    s->fault_addr = x->excvaddr;

    /* IDF's own walk (esp_system/port/arch/xtensa/debug_helpers.c), each
     * read checked before it is made: a frame's base save area is the 16
     * bytes under its sp, the return address at sp-16, the caller's sp at
     * sp-12. The frames are call addresses (call_pc), the first one too,
     * each beside its sp, as IDF prints them. */
    uint32_t pc = x->pc, sp = x->a1, next = x->a0;
    s->sps[s->n_frames] = sp;
    s->frames[s->n_frames++] = call_pc(pc);
    s->stack_sp = sp;
    while (s->n_frames < VITTIL_SUMMARY_FRAMES && next != 0) {
        if (!esp_stack_ptr_is_sane(sp) || !dram_range(sp - 16, 8)) {
            break;
        }
        pc = next;
        next = *(const uint32_t *)(sp - 16);
        sp = *(const uint32_t *)(sp - 12);
        pc = call_pc(pc);
        if (!esp_ptr_executable((const void *)pc)) {
            break;
        }
        s->sps[s->n_frames] = sp;
        s->frames[s->n_frames++] = pc;
    }
#else
    if (!dram_range(f, sizeof(RvExcFrame))) {
        return;
    }
    const RvExcFrame *r = (const RvExcFrame *)f;
    const uint32_t *w = (const uint32_t *)r;
    for (int i = 0; i < VITTIL_SUMMARY_REGS; i++) {
        s->regs[i] = w[i];
    }
    s->cause = r->mcause;
    s->fault_addr = r->mtval;
    s->sps[s->n_frames] = r->sp; /* the caller's sp is not known without the unwind tables: 0 */
    s->frames[s->n_frames++] = r->mepc;
    s->frames[s->n_frames++] = r->ra;

    /* no frame walk without the ELF's unwind tables: the top of the stack,
     * shortened by 64 bytes until all of it is DRAM */
    uint32_t sp = r->sp, n = VITTIL_SUMMARY_STACK;
    while (n && !dram_range(sp, n)) {
        n = n > 64 ? n - 64 : 0;
    }
    for (uint32_t i = 0; i < n; i++) {
        s->stack[i] = ((const uint8_t *)sp)[i];
    }
    s->stack_sp = sp;
    s->stack_len = (uint16_t)n;
#endif
}

/* The log tail: the newest bytes of the ring, oldest first, unwrapped. No
 * lock (the panic takes none, as the dump's copy of the ring): a line being
 * copied on the other core may come out torn, and is still text. The
 * accessor must be in IRAM and the whole ring in DRAM; every index stays
 * under the ring's size and every write under sizeof(log). */
static IRAM_ATTR void fill_log(vittil_summary_t *s)
{
    s->log_cap = (uint16_t)sizeof(s->log);
#if VITTIL_SUMMARY_LOG_SET
    const char *ring = NULL;
    uint32_t size = 0, head = 0;
    if (!esp_ptr_in_iram((const void *)vittil_record_ring) || !vittil_record_ring(&ring, &size, &head) || !ring || !size ||
        !dram_range((uint32_t)ring, size)) {
        return;
    }
    uint32_t n = head < size ? head : size;
    if (n > VITTIL_SUMMARY_LOG_SET) {
        n = VITTIL_SUMMARY_LOG_SET;
    }
    if (n > sizeof(s->log)) {
        n = sizeof(s->log);
    }
    uint32_t at = (head - n) % size;
    for (uint32_t i = 0; i < n; i++) {
        s->log[i] = ring[at];
        if (++at == size) {
            at = 0;
        }
    }
    s->log_len = (uint16_t)n;
    if (head > n) {
        s->flags |= VITTIL_SUMMARY_F_LOG_CUT;
    }
#endif
}

/* The summary, from what the entry read of the crash: the core, the
 * exception (VITTIL_EXC_*), whether the frame's cause is ESP-IDF's pseudo
 * cause, the exception frame, and the abort or assert line when the entry
 * has one (checked byte by byte: DRAM only). */
static IRAM_ATTR void fill(int core, uint32_t exception, bool pseudo, uint32_t frame, const char *detail)
{
    vittil_summary_t *s = &s_sum;
    s->magic = 0;
    __asm__ volatile("" ::: "memory");

    uint8_t *p = (uint8_t *)s + sizeof(s->magic);
    for (size_t i = sizeof(s->magic); i < sizeof(*s); i++) {
        *p++ = 0;
    }
    s->version = VITTIL_SUMMARY_VERSION;
    s->size = sizeof(*s);
    s->arch = VITTIL_SUMMARY_ARCH;
    s->core = (uint8_t)core;
    s->exception = (uint8_t)exception;
    s->flags = pseudo ? VITTIL_SUMMARY_F_PSEUDO : 0;
    for (int i = 0; i < 32; i++) {
        s->build[i] = s_build[i];
        s->fw[i] = s_fw[i];
    }
    s->fw[sizeof(s->fw) - 1] = 0;
    copy_dram_str(s->detail, sizeof(s->detail), detail);
    /* the uptime from the timer only when the build placed it in IRAM
     * (CONFIG_ESP_TIMER_IN_IRAM, the default); kept as two words, no
     * 64-bit division in the panic */
    if (esp_ptr_in_iram((const void *)esp_timer_get_time)) {
        uint64_t us = (uint64_t)esp_timer_get_time();
        s->uptime_us[0] = (uint32_t)us;
        s->uptime_us[1] = (uint32_t)(us >> 32);
    }
    /* the task's name now when its two FreeRTOS calls sit in IRAM (the
     * kernel is there by default before ESP-IDF 6, and in flash from it) */
    bool name_now = esp_ptr_in_iram((const void *)xTaskGetCurrentTaskHandleForCore) &&
                    esp_ptr_in_iram((const void *)pcTaskGetName);
    if (name_now) {
        task_name(s->task, sizeof(s->task), core);
    }
    fill_regs(s, frame);
    fill_log(s);

    s->crc = sum_crc(s);
    __asm__ volatile("" ::: "memory");
    s->magic = VITTIL_SUMMARY_MAGIC;

#if VITTIL_IDF_PANIC_FLASH
    /* The two calls are in flash (ESP-IDF 6's default) and flash may be
     * called here (vittil_idf.h). The summary is whole first: a fault in
     * them enters the hook a second time, which skips it, and leaves the
     * summary whole without the name. */
    if (!name_now) {
        char name[sizeof(s->task)];
        name[0] = 0;
        task_name(name, sizeof(name), core);
        s->magic = 0;
        __asm__ volatile("" ::: "memory");
        copy_dram_str(s->task, sizeof(s->task), name);
        s->crc = sum_crc(s);
        __asm__ volatile("" ::: "memory");
        s->magic = VITTIL_SUMMARY_MAGIC;
    }
#endif
}

/* ---- the entries -------------------------------------------------------- */

#if VITTIL_IDF_PANIC_INFO

extern void __real_esp_panic_handler(panic_info_t *info);

void IRAM_ATTR __wrap_esp_panic_handler(panic_info_t *info)
{
    if (info && vittil_idf_cas(&s_taken, 0, 1)) {
        uint32_t exception = (uint32_t)info->exception;
        const char *detail = NULL;
        /* abort() and assert() reach the handler as a debug exception; IDF's
         * handler marks them ABORT after this hook, from the same global */
        if (g_panic_abort) {
            exception = by_task_wdt() ? VITTIL_EXC_TWDT : VITTIL_EXC_ABORT;
            detail = vittil_abort_line;
        }
        fill(info->core, exception, info->pseudo_excause, (uint32_t)info->frame, detail);
    }
    __real_esp_panic_handler(info);
}

#endif /* the entry */

/* ---- the boot side ----------------------------------------------------- */

void vittil_summary_clear(void)
{
    memset(&s_sum, 0, sizeof(s_sum));
}

bool vittil_summary_boot(void)
{
    const char *why = NULL;
    if (s_sum.magic != VITTIL_SUMMARY_MAGIC) {
        const uint8_t *b = (const uint8_t *)&s_sum;
        size_t i = 0;
        while (i < sizeof(s_sum) && b[i] == 0) {
            i++;
        }
        if (i == sizeof(s_sum)) {
            return false; /* nothing: cleared after a send, or never written */
        }
        why = "no marker"; /* a power-on's random contents, or a write cut off */
    } else if (s_sum.version != VITTIL_SUMMARY_VERSION) {
        why = "another version";
    } else if (s_sum.size != sizeof(s_sum)) {
        why = "another size";
    } else if (s_sum.crc != sum_crc(&s_sum)) {
        why = "bad checksum";
    }
    if (why) {
        vittil_summary_clear();
        ESP_LOGD(TAG, "crash summary area (%s, %u bytes at %p): %s, cleared", SUM_WHERE, (unsigned)sizeof(s_sum),
                 (void *)&s_sum, why);
        return false;
    }
    ESP_LOGD(TAG, "crash summary area (%s): %u bytes at %p, log tail %u of %u bytes%s", SUM_WHERE,
             (unsigned)sizeof(s_sum), (void *)&s_sum, (unsigned)s_sum.log_len, (unsigned)s_sum.log_cap,
             (s_sum.flags & VITTIL_SUMMARY_F_LOG_CUT) ? ", older lines before it" : "");
    return true;
}

void vittil_summary_log(void)
{
    /* the name bounded by its field: valid means the hook wrote it, terminated, but the
     * print never relies on that */
    ESP_LOGI(TAG, "crash summary waiting: %u frames, task %.*s, %u log bytes", (unsigned)s_sum.n_frames,
             s_sum.task[0] ? (int)sizeof(s_sum.task) : 1, s_sum.task[0] ? s_sum.task : "-", (unsigned)s_sum.log_len);
}

const vittil_summary_t *vittil_summary_get(void)
{
    if (s_sum.magic != VITTIL_SUMMARY_MAGIC || s_sum.version != VITTIL_SUMMARY_VERSION ||
        s_sum.size != sizeof(s_sum) || s_sum.crc != sum_crc(&s_sum)) {
        return NULL;
    }
    return &s_sum;
}

#else /* CONFIG_VITTIL_SUMMARY off: no hook, no memory, nothing waits */

bool vittil_summary_boot(void)
{
    return false;
}

void vittil_summary_set_fw(const char *fw)
{
    (void)fw;
}

void vittil_summary_log(void)
{
}

const vittil_summary_t *vittil_summary_get(void)
{
    return NULL;
}

void vittil_summary_clear(void)
{
}

#endif

/* ---- the entries before 4.2 (SUM_RAW) ----------------------------------- */

/* The panic handler of these releases has no one entry and no panic_info_t:
 * the hook is in front of the two functions the vectors call with the raw
 * exception frame, and of newlib's assert for its line. What they read of
 * the crash is noted for the dump's record, whose entry is handed the frame
 * alone (vittil_panic_facts), and kept as the summary when the build has
 * one. */
#if SUM_RAW

/* Bounded text, for the assert's line on a release before 4.2 (the entries
 * below): each returns the next free index and leaves the text terminated. */
static IRAM_ATTR size_t put_str(char *dst, size_t n, size_t at, const char *src)
{
    for (size_t i = 0; src[i] && at + 1 < n; i++) {
        dst[at++] = src[i];
    }
    dst[at] = 0;
    return at;
}

static IRAM_ATTR size_t put_dec(char *dst, size_t n, size_t at, uint32_t v)
{
    char d[10];
    int k = 0;
    do {
        d[k++] = (char)('0' + v % 10);
        v /= 10;
    } while (v && k < (int)sizeof(d));
    while (k > 0 && at + 1 < n) {
        dst[at++] = d[--k];
    }
    dst[at] = 0;
    return at;
}

static panic_info_t s_noted;

static IRAM_ATTR void note(int core, uint32_t exception, bool pseudo, const XtExcFrame *frame, const char *detail)
{
    s_noted.frame = frame;
    s_noted.core = core;
    s_noted.exception = exception;
    s_noted.pseudo_excause = pseudo;
    s_noted.description = detail;
#if CONFIG_VITTIL_SUMMARY
    fill(core, exception, pseudo, (uint32_t)frame, detail);
#endif
}

/* The noted facts as a panic_info_t, for the frame the dump's entry was
 * handed; a frame no entry noted (it cannot happen: every panic comes
 * through one of the two) reads as a plain fault on this core. */
IRAM_ATTR void vittil_panic_facts(panic_info_t *info, const void *frame)
{
    if (frame && frame == s_noted.frame) {
        *info = s_noted;
    } else {
        *info = (panic_info_t){.core = xPortGetCoreID(), .exception = VITTIL_EXC_FAULT, .frame = frame};
    }
    /* no reason: the server names the cause from its number */
    info->addr = dram_range((uint32_t)frame, sizeof(XtExcFrame)) ? (const void *)((const XtExcFrame *)frame)->pc : NULL;
}

/* assert(): newlib's __assert_func prints the file, the line, the function
 * and the expression and calls abort(), and nothing keeps the text. The
 * linker sends the call here first (-Wl,--wrap=__assert_func): the line is
 * built as later releases word it, "assert failed: <function> <file>:<line>
 * (<expression>)", the file without its directories, and the stock function
 * runs. Not with the flash cache off: the four strings are in flash, and
 * the summary then carries abort()'s own line. */
static char s_assert_line[sizeof(((vittil_summary_t *)0)->detail)];
extern void __real___assert_func(const char *file, int line, const char *func, const char *expr)
    __attribute__((noreturn));

void IRAM_ATTR __attribute__((noreturn)) __wrap___assert_func(const char *file, int line, const char *func,
                                                              const char *expr)
{
    static const DRAM_ATTR char failed[] = "assert failed: ";
    static const DRAM_ATTR char sp[] = " ", colon[] = ":", open[] = " (", close[] = ")", none[] = "?";
    if (spi_flash_cache_enabled() && !s_assert_line[0]) {
        const char *base = file ? file : none;
        for (const char *c = base; *c; c++) {
            if (*c == '/') {
                base = c + 1;
            }
        }
        char *d = s_assert_line;
        size_t n = sizeof(s_assert_line);
        size_t at = put_str(d, n, 0, failed);
        at = put_str(d, n, at, func ? func : none);
        at = put_str(d, n, at, sp);
        at = put_str(d, n, at, base);
        at = put_str(d, n, at, colon);
        at = put_dec(d, n, at, line > 0 ? (uint32_t)line : 0);
        at = put_str(d, n, at, open);
        at = put_str(d, n, at, expr ? expr : none);
        put_str(d, n, at, close);
    }
    __real___assert_func(file, line, func, expr);
}

extern void __real_panicHandler(XtExcFrame *frame);
extern void __real_xt_unhandled_exception(XtExcFrame *frame);

/* panicHandler: what the vectors cannot hand to a task's handler (a debug
 * exception, a double or kernel exception, the interrupt watchdog, a cache
 * error), the frame's cause being ESP-IDF's own number for it (PANIC_RSN_*).
 * The interrupt watchdog and the cache error stop both cores; the summary
 * is the core's whose stop it is, as the stock handler prints that one. */
void IRAM_ATTR __wrap_panicHandler(XtExcFrame *frame)
{
    if (dram_range((uint32_t)frame, sizeof(*frame))) {
        int core = xPortGetCoreID();
        uint32_t c = frame->exccause;
        bool other = (c == PANIC_RSN_INTWDT_CPU0 && core != 0) || (c == PANIC_RSN_INTWDT_CPU1 && core != 1) ||
                     (c == PANIC_RSN_CACHEERR && esp_ptr_in_iram((const void *)esp_cache_err_get_cpuid) &&
                      esp_cache_err_get_cpuid() != core);
        if (!other && vittil_idf_cas(&s_taken, 0, 1)) {
            uint32_t exception = (c == PANIC_RSN_INTWDT_CPU0 || c == PANIC_RSN_INTWDT_CPU1) ? VITTIL_EXC_IWDT
                                 : c == PANIC_RSN_DEBUGEXCEPTION ? VITTIL_EXC_DEBUG : VITTIL_EXC_FAULT;
            note(core, exception, true, frame, NULL);
        }
    }
    __real_panicHandler(frame);
}

/* xt_unhandled_exception: every CPU fault, and abort(), which on these
 * releases prints its line and then stores to address 0 on purpose. What
 * tells the two apart outside panic.c is the reset hint abort() leaves
 * before that store (PANIC, or the task watchdog's own, left before it
 * calls abort()): a fault arrives here with no hint yet. Read when the
 * build placed its reader in IRAM. abort()'s line ("abort() was called at
 * PC ...") is printed and kept nowhere, so the summary has none: the
 * address in it is the backtrace's frame after abort's own. A failed
 * assert's line is the one kept above. */
void IRAM_ATTR __wrap_xt_unhandled_exception(XtExcFrame *frame)
{
    if (dram_range((uint32_t)frame, sizeof(*frame)) && vittil_idf_cas(&s_taken, 0, 1)) {
        uint32_t exception = VITTIL_EXC_FAULT;
        const char *detail = NULL;
        if (by_task_wdt()) {
            exception = VITTIL_EXC_TWDT;
        } else if (esp_ptr_in_iram((const void *)esp_reset_reason_get_hint) && esp_reset_reason_get_hint() == ESP_RST_PANIC) {
            exception = VITTIL_EXC_ABORT;
            detail = s_assert_line;
        }
        note(xPortGetCoreID(), exception, false, frame, detail);
    }
    __real_xt_unhandled_exception(frame);
}

#endif /* SUM_RAW */

/* ---- the abort line, where the release keeps it out of reach ------------ */

/* The linker sends panic_abort's call here first (-Wl,--wrap=panic_abort,
 * set by the build with VITTIL_ABORT_LINE_WRAP: vittil_idf.h): the pointer
 * is kept, nothing else, and the stock function runs. For the summary and
 * for the record in a dump, so outside the summary's switch. */
#ifdef VITTIL_ABORT_LINE_WRAP
#include "esp_attr.h"
const char *volatile vittil_abort_line;
extern void __real_panic_abort(const char *details) __attribute__((noreturn));

void IRAM_ATTR __attribute__((noreturn)) __wrap_panic_abort(const char *details)
{
    vittil_abort_line = details;
    __real_panic_abort(details);
}
#endif

/* ---- for a runtime that sends the reports itself (vittil.h) ------------- */

bool vittil_crash_summary(vittil_crash_summary_t *out)
{
    if (!out || !vittil_summary_boot()) {
        return false;
    }
    const vittil_summary_t *sum = vittil_summary_get();
    if (!sum) {
        return false;
    }
    out->bytes = sum;
    out->size = sizeof(*sum);
    static const char hex[] = "0123456789abcdef";
    size_t n = CONFIG_APP_RETRIEVE_LEN_ELF_SHA; /* the running build's id length */
    if (n == 0 || n > sizeof(out->build_id) - 1) {
        n = sizeof(out->build_id) - 1;
    }
    for (size_t i = 0; i < n; i++) {
        uint8_t b = sum->build[i / 2];
        out->build_id[i] = hex[(i % 2) ? (b & 0xf) : (b >> 4)];
    }
    out->build_id[n] = 0;
    out->uptime_us = ((uint64_t)sum->uptime_us[1] << 32) | sum->uptime_us[0];
    out->crc = sum->crc;
    return true;
}

void vittil_crash_summary_clear(void)
{
    vittil_summary_clear();
}
