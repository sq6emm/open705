/* Hardware counters for the standalone runner (perf_event_open, no perf tool needed): cycles,
 * instructions, branch misses, L1i misses, L1d misses, LLC (L3) misses, iTLB misses.
 * Needs a container with --cap-add PERFMON (the build host's perf_event_paranoid is 4). */
#ifndef SHARC_HWC_H
#define SHARC_HWC_H
#include <linux/perf_event.h>
#include <sys/syscall.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdint.h>

#define HWC_N 8
static int hwc_fd[HWC_N];
static const char *const hwc_name[HWC_N] = {
    "cycles", "instructions", "branch-misses", "L1i-misses", "L1d-misses", "LLC-misses",
    "iTLB-misses", "stalled-frontend"
};

static int hwc_open(uint32_t type, uint64_t config)
{
    struct perf_event_attr a;
    memset(&a, 0, sizeof(a));
    a.size = sizeof(a);
    a.type = type;
    a.config = config;
    a.disabled = 1;
    a.exclude_kernel = 1;
    a.exclude_hv = 1;
    return (int)syscall(SYS_perf_event_open, &a, 0, -1, -1, 0);
}

#define HWC_CACHE(id, op, res) ((id) | ((op) << 8) | ((res) << 16))

static void hwc_start(void)
{
    hwc_fd[0] = hwc_open(PERF_TYPE_HARDWARE, PERF_COUNT_HW_CPU_CYCLES);
    hwc_fd[1] = hwc_open(PERF_TYPE_HARDWARE, PERF_COUNT_HW_INSTRUCTIONS);
    hwc_fd[2] = hwc_open(PERF_TYPE_HARDWARE, PERF_COUNT_HW_BRANCH_MISSES);
    hwc_fd[3] = hwc_open(PERF_TYPE_HW_CACHE, HWC_CACHE(PERF_COUNT_HW_CACHE_L1I, PERF_COUNT_HW_CACHE_OP_READ,
                                                       PERF_COUNT_HW_CACHE_RESULT_MISS));
    hwc_fd[4] = hwc_open(PERF_TYPE_HW_CACHE, HWC_CACHE(PERF_COUNT_HW_CACHE_L1D, PERF_COUNT_HW_CACHE_OP_READ,
                                                       PERF_COUNT_HW_CACHE_RESULT_MISS));
    hwc_fd[5] = hwc_open(PERF_TYPE_HW_CACHE, HWC_CACHE(PERF_COUNT_HW_CACHE_LL, PERF_COUNT_HW_CACHE_OP_READ,
                                                       PERF_COUNT_HW_CACHE_RESULT_MISS));
    hwc_fd[6] = hwc_open(PERF_TYPE_HW_CACHE, HWC_CACHE(PERF_COUNT_HW_CACHE_ITLB, PERF_COUNT_HW_CACHE_OP_READ,
                                                       PERF_COUNT_HW_CACHE_RESULT_MISS));
    hwc_fd[7] = hwc_open(PERF_TYPE_HARDWARE, PERF_COUNT_HW_STALLED_CYCLES_FRONTEND);
    for (int i = 0; i < HWC_N; i++) {
        if (hwc_fd[i] >= 0) {
            ioctl(hwc_fd[i], PERF_EVENT_IOC_RESET, 0);
            ioctl(hwc_fd[i], PERF_EVENT_IOC_ENABLE, 0);
        }
    }
}

static void hwc_stop(uint64_t insns)
{
    uint64_t v[HWC_N] = { 0 };
    for (int i = 0; i < HWC_N; i++) {
        if (hwc_fd[i] >= 0) {
            ioctl(hwc_fd[i], PERF_EVENT_IOC_DISABLE, 0);
            if (read(hwc_fd[i], &v[i], 8) != 8) v[i] = 0;
            close(hwc_fd[i]);
        }
    }
    printf("HOST hwc:");
    for (int i = 0; i < HWC_N; i++) {
        if (hwc_fd[i] < 0) printf(" %s n/a", hwc_name[i]);
        else printf(" %s %.2f", hwc_name[i], insns ? (double)v[i] / insns : 0.0);
    }
    printf(" (per SHARC instruction)%s\n", v[0] ? "" : "");
    if (v[0]) printf("HOST hwc: IPC %.2f, GHz-equivalent cycles %llu\n", (double)v[1] / v[0], (unsigned long long)v[0]);
}
#endif
