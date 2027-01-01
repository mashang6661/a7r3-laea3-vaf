/* Pure-RAM LA-EA3 + SSM/SAM Video AF unlock kernel module for Sony ILCE-7RM3 v3.10.
 *
 * Build variants:
 *   -DA7R3_LAEA3_ENABLE_L2=0  Stage 1 (Layer 1 only: 8 sites / 32 B, NID_LENS_INFORMATION + AF_POSSIBLE + FPPD)
 *   -DA7R3_LAEA3_ENABLE_L2=1  Stage 2 (Layer 1 + Layer 2: 23 sites / 80 B, full unlock)
 *
 * Safety invariants:
 *   - Zero Flash writes; pure RAM patches applied under stop_machine().
 *   - Fail-Closed: verifies every active site matches orig before writing any byte.
 *   - Read-back verification after apply; automatic rollback to orig on mismatch.
 *   - Full SMP I-cache invalidation via on_each_cpu().
 *   - Pure in-place Thumb-2 edits (no code trampoline in module memory), so
 *     rmmod restores stock firmware bytes cleanly.
 *
 * Usage: insmod, then re-seat/hot-attach LA-EA3 once so NID_LENS_INFORMATION
 * and mount capability negotiation re-run with the patched code.
 */
#include <stdint.h>
#include "a7r3_laea3_patches.h"

#ifndef A7R3_LAEA3_ENABLE_L2
#define A7R3_LAEA3_ENABLE_L2 1
#endif

#ifndef A7R3_LAEA3_ENABLE_PACER
#define A7R3_LAEA3_ENABLE_PACER 0
#endif

#if A7R3_LAEA3_ENABLE_L2
#define A7R3_ACTIVE_COUNT  A7R3_LAEA3_TOTAL_COUNT
#define A7R3_MOD_TAG       "a7r3_laea3_vaf"
#else
#define A7R3_ACTIVE_COUNT  A7R3_LAEA3_L1_COUNT
#define A7R3_MOD_TAG       "a7r3_laea3_vaf_l1"
#endif

extern int printk(const char *fmt, ...);
extern int stop_machine(int (*fn)(void *), void *data, const void *cpus);
extern void on_each_cpu(void (*func)(void *), void *info, int wait);

static int g_applied;
#if A7R3_LAEA3_ENABLE_PACER
struct task_struct;
extern struct task_struct *kthread_create_on_node(int (*threadfn)(void *),
                                                  void *data, int node,
                                                  const char namefmt[], ...);
extern int wake_up_process(struct task_struct *task);
extern int kthread_should_stop(void);
extern int kthread_stop(struct task_struct *task);
struct af_timeval {
    long tv_sec;
    long tv_usec;
};
extern void do_gettimeofday(struct af_timeval *tv);
extern void msleep(unsigned int msecs);

#define VA_AF_PACER_MODE 0x642137d0u  /* AF_OBJ(0x64213620) + 0x1b0 */
#define VA_AF_READY_206F4 0x6421df38u
#define VA_AF_READY_1A8 0x642137c8u
#define VA_GLOBAL_AF_CMD 0x6460a44cu
#define VA_UPSTREAM_AF_CMD 0x640e6334u
#define VA_PACED_AF_SITE 0x637e392au
static struct task_struct *g_pacer_task;
static int g_pacer_patch_suspended;

static void af_pacer_patch_write(int use_repl)
{
    static const unsigned char orig[16] = {
        0xeb, 0x58, 0x1b, 0x78, 0x23, 0xb1, 0x23, 0x68,
        0x40, 0xf2, 0x43, 0x22, 0xa3, 0xf8, 0xb2, 0x21
    };
    static const unsigned char repl[16] = {
        0x96, 0xf8, 0xb0, 0x31, 0x02, 0x2b, 0x03, 0xd1,
        0x40, 0xf2, 0x4d, 0x22, 0xa6, 0xf8, 0xb2, 0x21
    };
    volatile unsigned char *live = (volatile unsigned char *)(uintptr_t)VA_PACED_AF_SITE;
    const unsigned char *src = use_repl ? repl : orig;
    unsigned int i;

    for (i = 0u; i < 16u; i++)
        live[i] = src[i];
    a7r3_sync_cache_range(VA_PACED_AF_SITE, 16u);
}

static void af_pacer_suspend_patch(void)
{
    if (g_pacer_patch_suspended)
        return;
    af_pacer_patch_write(0);
    g_pacer_patch_suspended = 1;
    printk(A7R3_MOD_TAG ": pacer patch suspended for power transition\n");
}

static void af_pacer_resume_patch(void)
{
    if (!g_pacer_patch_suspended)
        return;
    af_pacer_patch_write(1);
    g_pacer_patch_suspended = 0;
    printk(A7R3_MOD_TAG ": pacer patch resumed after readiness\n");
}

static void ram_dsb(void)
{
    __asm__ volatile(".inst 0xf57ff04f" ::: "memory");
}

static void af_pacer_publish(volatile unsigned char *addr)
{
    unsigned long line = (unsigned long)(uintptr_t)addr & ~31UL;
    __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(line) : "memory");
    ram_dsb();
}

static int af_pacer_physical_idle(void)
{
    volatile uint16_t *cmd = (volatile uint16_t *)(uintptr_t)VA_GLOBAL_AF_CMD;
    uint16_t value = *cmd;
    return value == 0x0201u || value == 0x0207u;
}

static int af_pacer_power_transition(void)
{
    volatile uint16_t *up = (volatile uint16_t *)(uintptr_t)VA_UPSTREAM_AF_CMD;
    /* Observed power-switch sequence starts with upstream command 0x021f
     * (then 0x0286, 0x0283, 0x0201).  Brief zeroes also occur during normal
     * AF state recycling, so only the distinct 0x021f edge may suspend the
     * pacing patch. */
    return *up == 0x021fu;
}

static void af_pacer_quiet_window(void)
{
    unsigned int i;

    /* Code is back to stock here: no AF writes are needed during teardown. */
    for (i = 0u; i < 100u && !kthread_should_stop(); i++)
        msleep(10u);
}

static void af_pacer_hold(volatile unsigned char *mode,
                          volatile uint32_t *ready,
                          unsigned char value, unsigned int duration_us)
{
    struct af_timeval start, now;
    long elapsed_sec, elapsed_usec;
    unsigned int spin = 0u;

    do_gettimeofday(&start);
    for (;;) {
        /* Hard power/readiness gate.  If power drops during a drive phase,
         * switch once to the safe release phase before yielding. */
        if (*ready != 2u) {
            if (value == 2u) {
                *mode = 5u;
                af_pacer_publish(mode);
            }
            return;
        }
        /* Real S1 / any non-idle AF command always has priority. */
        if (!af_pacer_physical_idle())
            return;
        *mode = value;
        af_pacer_publish(mode);
        if (kthread_should_stop())
            return;
        if ((++spin & 0xffu) != 0u)
            continue;
        do_gettimeofday(&now);
        elapsed_sec = now.tv_sec - start.tv_sec;
        elapsed_usec = now.tv_usec - start.tv_usec;
        if (elapsed_usec < 0L) {
            elapsed_sec--;
            elapsed_usec += 1000000L;
        }
        if (elapsed_sec > 0L ||
            (elapsed_sec == 0L && (unsigned long)elapsed_usec >= duration_us))
            return;
    }
}

static int af_pacer_thread(void *arg)
{
    volatile unsigned char *mode = (volatile unsigned char *)(uintptr_t)VA_AF_PACER_MODE;
    volatile uint32_t *ready = (volatile uint32_t *)(uintptr_t)VA_AF_READY_206F4;
    (void)arg;

    while (!kthread_should_stop()) {
        if (af_pacer_power_transition()) {
            af_pacer_suspend_patch();
            af_pacer_quiet_window();
            continue;
        }
        if (*ready != 2u) {
            af_pacer_suspend_patch();
            msleep(10u);
            continue;
        }
        af_pacer_resume_patch();
        if (!af_pacer_physical_idle()) {
            msleep(10u);
            continue;
        }
        /* Validated stable starting duty: 300 ms drive / 1500 ms release. */
        af_pacer_hold(mode, ready, 2u, 300000u);
        if (*ready != 2u || !af_pacer_physical_idle())
            continue;
        af_pacer_hold(mode, ready, 5u, 1500000u);
    }
    return 0;
}
#endif

static void write_site(const struct a7r3_patch_rec *p, int use_repl)
{
    volatile unsigned char *live = (volatile unsigned char *)(uintptr_t)p->va;
    const unsigned char *src = use_repl ? p->repl : p->orig;
    uint32_t j;

    for (j = 0u; j < p->len; j++)
        live[j] = src[j];
    a7r3_sync_cache_range(p->va, p->len);
}

static int do_apply(void *arg)
{
    uint32_t i;
    uint32_t already = 0u;
    (void)arg;

    for (i = 0u; i < A7R3_ACTIVE_COUNT; i++) {
        const unsigned char *live = (const unsigned char *)(uintptr_t)g_laea3_patches[i].va;
        if (a7r3_mem_eq(live, g_laea3_patches[i].repl, g_laea3_patches[i].len))
            already++;
    }
    if (already == A7R3_ACTIVE_COUNT) {
        g_applied = 0;
        return 0;
    }

    /* Fail-Closed pre-image check across all active sites before writing anything. */
    for (i = 0u; i < A7R3_ACTIVE_COUNT; i++) {
        const unsigned char *live = (const unsigned char *)(uintptr_t)g_laea3_patches[i].va;
        if (!a7r3_mem_eq(live, g_laea3_patches[i].orig, g_laea3_patches[i].len)) {
            printk(A7R3_MOD_TAG ": sig mismatch #%u @ %08x (%02x %02x %02x %02x)\n",
                   i, g_laea3_patches[i].va,
                   (unsigned)live[0], (unsigned)live[1],
                   (unsigned)live[2], (unsigned)live[3]);
            return -(int)(i + 1u);
        }
    }

    for (i = 0u; i < A7R3_ACTIVE_COUNT; i++)
        write_site(&g_laea3_patches[i], 1);

    /* Read-back verify; rollback all sites to orig on any discrepancy. */
    for (i = 0u; i < A7R3_ACTIVE_COUNT; i++) {
        const unsigned char *live = (const unsigned char *)(uintptr_t)g_laea3_patches[i].va;
        if (!a7r3_mem_eq(live, g_laea3_patches[i].repl, g_laea3_patches[i].len)) {
            uint32_t k;
            for (k = 0u; k < A7R3_ACTIVE_COUNT; k++)
                write_site(&g_laea3_patches[k], 0);
            printk(A7R3_MOD_TAG ": read-back failed #%u @ %08x, rolled back\n",
                   i, g_laea3_patches[i].va);
            return -5;
        }
    }

    g_applied = 1;
    return 0;
}

static int do_restore(void *arg)
{
    uint32_t i;
    int mismatch = 0;
    (void)arg;

    if (!g_applied)
        return 0;

    for (i = 0u; i < A7R3_ACTIVE_COUNT; i++) {
        const unsigned char *live = (const unsigned char *)(uintptr_t)g_laea3_patches[i].va;
        if (!a7r3_mem_eq(live, g_laea3_patches[i].repl, g_laea3_patches[i].len) &&
            !a7r3_mem_eq(live, g_laea3_patches[i].orig, g_laea3_patches[i].len)) {
            printk(A7R3_MOD_TAG ": restore mismatch #%u @ %08x (%02x %02x)\n",
                   i, g_laea3_patches[i].va, (unsigned)live[0], (unsigned)live[1]);
            mismatch = -22;
        }
    }
    if (mismatch != 0)
        return mismatch;

    for (i = 0u; i < A7R3_ACTIVE_COUNT; i++)
        write_site(&g_laea3_patches[i], 0);

    for (i = 0u; i < A7R3_ACTIVE_COUNT; i++) {
        const unsigned char *live = (const unsigned char *)(uintptr_t)g_laea3_patches[i].va;
        if (!a7r3_mem_eq(live, g_laea3_patches[i].orig, g_laea3_patches[i].len))
            return -5;
    }

    g_applied = 0;
    return 0;
}

int init_module(void)
{
    int ret;
#if A7R3_LAEA3_ENABLE_PACER
    {
        volatile uint32_t *ready = (volatile uint32_t *)(uintptr_t)VA_AF_READY_206F4;
        volatile unsigned char *a8 = (volatile unsigned char *)(uintptr_t)VA_AF_READY_1A8;
        if (*ready != 2u || *a8 != 1u) {
            printk(A7R3_MOD_TAG ": refuse load: g206f4=%u a8=%u (wait for phase-ready)\n",
                   (unsigned)*ready, (unsigned)*a8);
            return -11;
        }
    }
#endif
    ret = stop_machine(do_apply, 0, 0);
    if (ret != 0) {
        printk(A7R3_MOD_TAG ": apply failed (%u sites, ret=%d)\n",
               (unsigned)A7R3_ACTIVE_COUNT, ret);
        return ret;
    }
    if (g_applied) {
        on_each_cpu(a7r3_invalidate_icache_all, 0, 1);
#if A7R3_LAEA3_ENABLE_PACER
        {
            volatile uint32_t *ready = (volatile uint32_t *)(uintptr_t)VA_AF_READY_206F4;
            volatile unsigned char *a8 = (volatile unsigned char *)(uintptr_t)VA_AF_READY_1A8;
            if (*ready != 2u || *a8 != 1u) {
                (void)stop_machine(do_restore, 0, 0);
                on_each_cpu(a7r3_invalidate_icache_all, 0, 1);
                printk(A7R3_MOD_TAG ": readiness lost during load, rolled back\n");
                return -11;
            }
        }
        g_pacer_task = kthread_create_on_node(af_pacer_thread, 0, -1, "laea3_pace");
        if ((long)(uintptr_t)g_pacer_task < 0 &&
            (long)(uintptr_t)g_pacer_task >= -4095L) {
            long err = (long)(uintptr_t)g_pacer_task;
            g_pacer_task = 0;
            (void)stop_machine(do_restore, 0, 0);
            on_each_cpu(a7r3_invalidate_icache_all, 0, 1);
            printk(A7R3_MOD_TAG ": pacer create failed (%ld), patches rolled back\n", err);
            return (int)err;
        }
        wake_up_process(g_pacer_task);
        printk(A7R3_MOD_TAG ": guarded pacer active (300 ms drive / 1500 ms release)\n");
#endif
        printk(A7R3_MOD_TAG ": applied %u sites (re-seat LA-EA3 once to renegotiate)\n",
               (unsigned)A7R3_ACTIVE_COUNT);
    } else {
        printk(A7R3_MOD_TAG ": already active (%u sites, no-op)\n",
               (unsigned)A7R3_ACTIVE_COUNT);
    }
    return 0;
}

void cleanup_module(void)
{
    int ret;
#if A7R3_LAEA3_ENABLE_PACER
    if (g_pacer_task) {
        (void)kthread_stop(g_pacer_task);
        g_pacer_task = 0;
        printk(A7R3_MOD_TAG ": RAM pacer stopped\n");
    }
#endif
    if (!g_applied) {
        printk(A7R3_MOD_TAG ": unloaded (no restore needed)\n");
        return;
    }
    ret = stop_machine(do_restore, 0, 0);
    on_each_cpu(a7r3_invalidate_icache_all, 0, 1);
    printk(A7R3_MOD_TAG ": restore %u sites ret=%d\n",
           (unsigned)A7R3_ACTIVE_COUNT, ret);
}
