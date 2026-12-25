/*
 * Cooperative MMIX firmware boot progress watchdog
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef MMIX_FIRMWARE_WATCHDOG_H
#define MMIX_FIRMWARE_WATCHDOG_H

#include "firmware.h"

typedef struct FirmwareWatchdog {
    uint64_t progress_ns, last_ns;
    unsigned int stalled;
    bool progress;
} FirmwareWatchdog;

#ifdef MMIX_FIRMWARE_TEST
uint64_t firmware_time_ns(void);
#else
static inline uint64_t firmware_time_ns(void)
{
    /* Sample the big-endian virt timer with a fresh 64-bit MMIO read. */
    return *(volatile uint64_t *)MMIX_DIRECT_ALIAS(0x0001000020000000ULL);
}
#endif

static inline void firmware_watchdog_progress(FirmwareWatchdog *w)
{
    /* Coalesce successful work between samples without extra MMIO. */
    w->progress = true;
}

static inline bool firmware_watchdog_expired(FirmwareWatchdog *w)
{
    uint64_t now = firmware_time_ns();

    if (w->progress) {
        w->progress = false;
        w->progress_ns = now;
        w->stalled = 0;
    } else if (now == w->last_ns) {
        /* A stopped timer must not leave the firmware spinning forever. */
        if (++w->stalled >= 1024) {
            return true;
        }
    } else {
        w->stalled = 0;
    }
    w->last_ns = now;
    return now - w->progress_ns >= UINT64_C(30000000000);
}
#endif
