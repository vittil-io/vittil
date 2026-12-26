/*
 * vittil_port.c: what the writer (vittil_writer.c) asks of espcoredump's
 * port, for a release that has none.
 *
 * ESP-IDF 3.3 and 4.0 store a dump in Espressif's binary format only: there
 * is no ELF writer to stand in front of and no port that turns a task's
 * saved frame into the registers an ELF dump carries. The writer is the same
 * file on every release and calls the port by the names later releases gave
 * it (vittil_idf.h maps them here); this file is that port for the ESP32,
 * the one chip these releases run on. Compiled to nothing on a release that
 * has its own.
 *
 * Read against ESP-IDF v4.4.8 components/espcoredump/src/port/xtensa/
 * core_dump_port.c and src/core_dump_common.c, whose dump the server reads:
 * the register note's layout, the crashed frame's mark, the pseudo cause
 * moved past the CPU's own, the extra info's pairs, the interrupt stack in
 * the crashed task's place after a panic in an ISR, a stand-in stack for a
 * task whose own cannot be read. One thing is not carried over: the stock
 * port writes two words into every other task's saved frame while it reads
 * it; this one writes only into the crashed frame.
 *
 * Runs inside the panic handler: no allocation, no lock, no log through
 * esp_log; every address is range-checked before it is read.
 */
#include "sdkconfig.h"

#if CONFIG_VITTIL_WRITER
#define VITTIL_IDF_DUMP_SIDE
#include "vittil_idf.h"
#endif

#if CONFIG_VITTIL_WRITER && VITTIL_IDF_DUMP_OWN_PORT

#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/xtensa_context.h"
#include "soc/cpu.h"
#include "soc/soc_memory_layout.h"
#include "xtensa/specreg.h"
#include "esp_partition.h"

#define PORT_CURR_TASK_MARKER   0xDEADBEEFu     /* the crashed frame's exit word */
#define PORT_INVALID_CAUSE      0xFFFFu
#define PORT_FAKE_STACK_START   0x20000000u     /* no memory there: a stand-in stack's address */
#define PORT_FAKE_STACK_LIMIT   0x30000000u
#define PORT_STACK_MAX          (64u * 1024u)
#define PORT_EXTRA_REGS         16

/* The register note's body, as the reader expects it (129 words of
 * registers after 72 bytes of status). */
typedef struct {
    uint32_t pc, ps, lbeg, lend, lcount, sar, windowstart, windowbase;
    uint32_t reserved[8 + 48];
    uint32_t ar[XCHAL_NUM_AREGS];
} __attribute__((packed)) port_gregset_t;

typedef struct {
    uint32_t si_signo, si_code, si_errno;
    uint16_t pr_cursig, pr_pad0;
    uint32_t pr_sigpend, pr_sighold, pr_pid, pr_ppid, pr_pgrp, pr_sid;
    uint64_t pr_utime, pr_stime, pr_cutime, pr_cstime;
} __attribute__((packed)) port_prstatus_t;

typedef struct {
    port_prstatus_t status;
    port_gregset_t  regs;
    uint32_t        reserved;
} __attribute__((packed)) port_reg_dump_t;

typedef struct {
    uint32_t index, value;
} port_reg_pair_t;

/* ESP_EXTRA_INFO's body: the crashed task, the cause, the fault address,
 * the exception PCs and statuses of the interrupt levels. */
_Static_assert(XCHAL_NMILEVEL == 7, "the extra info reads the ESP32's interrupt levels, 2 to the NMI's 7");
typedef struct {
    uint32_t        crashed_tcb;
    port_reg_pair_t exccause, excvaddr;
    port_reg_pair_t extra[PORT_EXTRA_REGS];
} port_extra_t;

_Static_assert(sizeof(port_reg_dump_t) == 72 + 129 * 4, "the register note's body is 588 bytes");
_Static_assert(sizeof(port_extra_t) == 4 + 18 * 8, "the extra info's body is 148 bytes");

/* A stand-in for a stack that cannot be read: one frame that ends the
 * debugger's walk at once. */
static const XtExcFrame port_fake_frame = {
    .pc = PORT_FAKE_STACK_START,
    .a1 = PORT_FAKE_STACK_START + sizeof(XtExcFrame),
    .ps = PS_UM | PS_EXCM,
    .exccause = PORT_INVALID_CAUSE,
};

static struct {
    void           *frame;      /* the crashed frame, checked by vittil_port_init */
    TaskSnapshot_t  task[CONFIG_ESP_COREDUMP_MAX_TASKS_NUM];
    uint32_t        n_task, tcb_len, n_fake;
    port_extra_t    extra;
    port_reg_dump_t regs;
} vittil_port;

static bool dram_range(uint32_t a, uint32_t n)
{
    return n && a + n > a && esp_ptr_in_dram((const void *)a) && esp_ptr_in_dram((const void *)(a + n - 1));
}

/* The crash, before the census: the frame kept and marked as the crashed
 * one, a pseudo cause moved past the CPU's own causes, the extra info
 * cleared. False for a frame outside data RAM: nothing is written of it. */
bool vittil_port_init(void *frame, bool pseudo)
{
    memset(&vittil_port.extra, 0, sizeof(vittil_port.extra));
    vittil_port.extra.crashed_tcb = PORT_CURR_TASK_MARKER;
    vittil_port.extra.exccause.index = EXCCAUSE;
    vittil_port.extra.exccause.value = PORT_INVALID_CAUSE;
    vittil_port.frame = NULL;
    if (!dram_range((uint32_t)frame, sizeof(XtExcFrame))) {
        return false;
    }
    XtExcFrame *f = frame;
    f->exit = PORT_CURR_TASK_MARKER;
    if (pseudo) {
        f->exccause += XCHAL_EXCCAUSE_NUM;
    }
    vittil_port.frame = frame;
    return true;
}

/* Every task's control block and stack bounds, taken once; the writer's
 * walk reads this table. */
void vittil_port_tasks_reset(void)
{
    UBaseType_t tcb_len = 0;
    vittil_port.n_task = uxTaskGetSnapshotAll(vittil_port.task, CONFIG_ESP_COREDUMP_MAX_TASKS_NUM, &tcb_len);
    if (vittil_port.n_task > CONFIG_ESP_COREDUMP_MAX_TASKS_NUM) {
        vittil_port.n_task = CONFIG_ESP_COREDUMP_MAX_TASKS_NUM;
    }
    vittil_port.tcb_len = (tcb_len + 3u) & ~3u;
    vittil_port.n_fake = 0;
}

/* A control block's length: the kernel's own word from the snapshot, and
 * before any snapshot (the boot's estimate of the floor) the static form's. */
uint32_t vittil_port_tcb_len(void)
{
    return vittil_port.tcb_len ? vittil_port.tcb_len : ((sizeof(StaticTask_t) + 3u) & ~3u);
}

void *vittil_port_current_task(void)
{
    return xTaskGetCurrentTaskHandleForCPU(xPortGetCoreID());
}

/* The task after prev in the table (NULL: the first); NULL after the last
 * or for a handle the table does not hold. */
void *vittil_port_task_next(void *prev)
{
    uint32_t i = 0;
    if (prev) {
        while (i < vittil_port.n_task && vittil_port.task[i].pxTCB != prev) {
            i++;
        }
        i++;
    }
    return i < vittil_port.n_task ? vittil_port.task[i].pxTCB : NULL;
}

static bool stack_sane(const core_dump_task_header_t *t)
{
    return esp_stack_ptr_is_sane(t->stack_start) && esp_ptr_in_dram((const void *)t->stack_end) &&
           t->stack_start < t->stack_end && t->stack_end - t->stack_start <= PORT_STACK_MAX;
}

/* A task of the table as the writer wants it: the control block and the
 * stack from the saved top to its end. The crashed task's stack starts at
 * its exception frame; after a panic in an ISR that frame is on the
 * interrupt stack, which then stands in the task's place, and the
 * interrupted task's own stack is handed back. A stack that fails its
 * checks is replaced by the stand-in. False for a task not in the table or
 * a control block outside data RAM. */
bool vittil_port_task_snapshot(void *handle, core_dump_task_header_t *task, core_dump_mem_seg_header_t *interrupted)
{
    extern uint8_t port_IntStack;
    uint32_t i = 0;

    if (interrupted) {
        interrupted->start = interrupted->size = 0;
    }
    while (i < vittil_port.n_task && vittil_port.task[i].pxTCB != handle) {
        i++;
    }
    if (!handle || !task || i == vittil_port.n_task || !vittil_port.tcb_len ||
        !dram_range((uint32_t)handle, vittil_port.tcb_len)) {
        return false;
    }
    bool crashed = vittil_port.frame && handle == vittil_port_current_task();
    bool isr = crashed && xPortInterruptedFromISRContext();
    task->tcb_addr = handle;
    task->stack_start = (uint32_t)vittil_port.task[i].pxTopOfStack;
    task->stack_end = (uint32_t)vittil_port.task[i].pxEndOfStack;
    if (crashed && !isr) {
        task->stack_start = (uint32_t)vittil_port.frame;
    }
    if (!stack_sane(task)) {
        task->stack_start = PORT_FAKE_STACK_START + sizeof(port_fake_frame) * vittil_port.n_fake++;
        task->stack_end = task->stack_start + sizeof(port_fake_frame);
    }
    if (crashed) {
        vittil_port.extra.crashed_tcb = (uint32_t)handle;
    }
    if (isr) {
        if (interrupted && task->stack_start < PORT_FAKE_STACK_START) {
            interrupted->start = task->stack_start;
            interrupted->size = (task->stack_end - task->stack_start + 3u) & ~3u;
        }
        task->stack_start = (uint32_t)vittil_port.frame;
        task->stack_end = (uint32_t)&port_IntStack + (xPortGetCoreID() + 1) * configISR_STACK_SIZE;
    }
    return true;
}

/* Where a task's stack is read from: its own address, or the stand-in's
 * frame for a stand-in stack. Returns the length. */
uint32_t vittil_port_stack(core_dump_task_header_t *task, uint32_t *vaddr, uint32_t *paddr)
{
    if (!task || !vaddr || !paddr) {
        return 0;
    }
    uint32_t lo = task->stack_start < task->stack_end ? task->stack_start : task->stack_end;
    uint32_t hi = task->stack_start < task->stack_end ? task->stack_end : task->stack_start;
    *vaddr = lo;
    *paddr = (lo >= PORT_FAKE_STACK_START && lo < PORT_FAKE_STACK_LIMIT) ? (uint32_t)&port_fake_frame : lo;
    return hi - lo;
}

#define PORT_PAIR(reg, p) do { (p)->index = (reg); RSR(reg, (p)->value); (p)++; } while (0)

/* A task's registers from the frame at the top of its stack: an exception
 * or interrupt frame (every register), or the short frame a task leaves when
 * it gives the CPU up itself (the PC, the status and a0 to a3). The crashed
 * frame also gives the extra info its cause and fault address. */
uint32_t vittil_port_task_regs(core_dump_task_header_t *task, void **reg_dump)
{
    uint32_t vaddr = 0, paddr = 0;
    port_gregset_t *r = &vittil_port.regs.regs;

    if (!task || !reg_dump) {
        return 0;
    }
    uint32_t len = vittil_port_stack(task, &vaddr, &paddr);
    memset(&vittil_port.regs, 0, sizeof(vittil_port.regs));
    vittil_port.regs.status.pr_pid = (uint32_t)task->tcb_addr;
    *reg_dump = &vittil_port.regs;
    if (len < sizeof(XtExcFrame)) {
        return sizeof(vittil_port.regs);    /* too short to hold a frame: the registers stay zero */
    }
    const XtExcFrame *x = (const XtExcFrame *)paddr;
    if ((uint32_t)x->exit == PORT_CURR_TASK_MARKER) {
        port_reg_pair_t *p = vittil_port.extra.extra;
        vittil_port.extra.exccause.value = x->exccause;
        vittil_port.extra.excvaddr.index = EXCVADDR;
        vittil_port.extra.excvaddr.value = x->excvaddr;
        /* the ESP32's interrupt levels up to the NMI's, in the stock port's order: 13 of the 16 pairs */
        PORT_PAIR(EPS_2, p); PORT_PAIR(EPS_3, p); PORT_PAIR(EPS_4, p);
        PORT_PAIR(EPS_5, p); PORT_PAIR(EPS_6, p); PORT_PAIR(EPS_7, p);
        PORT_PAIR(EPC_1, p); PORT_PAIR(EPC_2, p); PORT_PAIR(EPC_3, p); PORT_PAIR(EPC_4, p);
        PORT_PAIR(EPC_5, p); PORT_PAIR(EPC_6, p); PORT_PAIR(EPC_7, p);
    }
    if (x->exit != 0) {
        const uint32_t *a = (const uint32_t *)&x->a0;
        r->pc = x->pc;
        r->ps = x->ps;
        for (int i = 0; i < 16; i++) {
            r->ar[i] = a[i];
        }
        r->sar = x->sar;
        r->lbeg = x->lbeg;
        r->lend = x->lend;
        r->lcount = x->lcount;
        if (r->ps & PS_UM) {
            r->ps &= ~PS_EXCM;
        }
    } else {
        const XtSolFrame *s = (const XtSolFrame *)paddr;
        const uint32_t *a = (const uint32_t *)&s->a0;
        r->pc = s->pc & 0x3fffffff;
        r->ps = s->ps;
        for (int i = 0; i < 4; i++) {
            r->ar[i] = a[i];
        }
        if (r->ar[0] & 0x80000000) {
            r->ar[0] &= 0x3fffffff;
        }
    }
    return sizeof(vittil_port.regs);
}

uint32_t vittil_port_extra_info(void **info)
{
    if (info) {
        *info = &vittil_port.extra;
    }
    return sizeof(vittil_port.extra);
}

/* The boot side: the stored dump erased, as later releases' own call does
 * it (the whole partition, so its first word reads blank). Task context. */
esp_err_t vittil_port_image_erase(void)
{
    const esp_partition_t *p =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_COREDUMP, NULL);
    return p ? esp_partition_erase_range(p, 0, p->size) : ESP_ERR_NOT_FOUND;
}

#endif /* CONFIG_VITTIL_WRITER && VITTIL_IDF_DUMP_OWN_PORT */
