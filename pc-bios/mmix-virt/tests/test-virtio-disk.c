/*
 * MMIX firmware block transport failure tests
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "virtio-disk.h"
#include "hw/mmix/virt.h"

static FirmwareBlock blk;
static uint32_t status, page, sector_size = 512;
static bool stuck;
static uint64_t now, step = UINT64_C(7500000000);
static unsigned int samples;
static enum { GOOD, SHORT, ERROR, TIMEOUT } completion;
static bool finish_reset, unstable;
static uint32_t generation, fault;

/* Exercise a nonzero transport slot on CPU 0. */
#define DISK_BASE (MMIX_VIRT_VIRTIO_MMIO_BASE + \
                   3 * MMIX_VIRT_VIRTIO_MMIO_STRIDE)
#define TIMER MMIX_VIRT_TIMER_CONTEXT_BASE
#define INTC MMIX_VIRT_INTC_CONTEXT_BASE

static uint64_t compare, control, timer_pending, timer_mask, disk_mask;
static unsigned int sleeps, clears, isr;
static bool race;

static void complete_read(void)
{
    uint16_t idx;
    uint32_t len;

    memcpy(&idx, "\x01\x00", sizeof(idx));
    /* Little-endian length includes the status byte on a full read. */
    memcpy(&len, completion == SHORT ? "\x00\x02\x00\x00" :
           "\x01\x02\x00\x00", sizeof(len));
    blk.status = 0;
    blk.used.ring[0].len = len;
    blk.used.idx = idx;
}

uint64_t firmware_wait_read64(uint64_t addr)
{
    switch (addr) {
    case TIMER:
        return compare;
    case TIMER + 8:
        return control;
    case TIMER + 16:
        return timer_pending;
    case INTC:
        return timer_mask;
    case INTC + 256:
        return disk_mask;
    default:
        abort();
    }
}

void firmware_wait_write64(uint64_t addr, uint64_t value)
{
    switch (addr) {
    case TIMER:
        compare = value;
        break;
    case TIMER + 8:
        control = value;
        break;
    case TIMER + 16:
        timer_pending &= ~value;
        break;
    case INTC:
        timer_mask = value;
        break;
    case INTC + 256:
        disk_mask = value;
        if (value && race) {
            complete_read();
        }
        break;
    default:
        abort();
    }
}

void firmware_wait_sleep(void)
{
    assert(!blk.avail.flags);
    assert(control == 3 && compare > now);
    assert(timer_mask == (1 << 16) && disk_mask == (1 << 3));
    if (++sleeps == 1) {
        timer_pending = 1;
    } else {
        assert(sleeps == 2);
        isr = 1;
        complete_read();
    }
}

void firmware_wait_clear_rq(void)
{
    assert(!timer_mask && !disk_mask && !compare && !control);
    assert(!timer_pending && !isr && blk.avail.flags);
    clears++;
}

uint64_t firmware_time_ns(void)
{
    samples++;
    assert(samples < 4096);
    if (finish_reset && samples == 5) {
        stuck = false;
    }
    now += step;
    return now;
}

uint32_t firmware_virtio_read32(uint64_t reg)
{
    switch (reg - blk.base) {
    case 0x60:
        return isr;
    case 0x10:
        return page ? 1 : 0x60;
    case 0x70:
        return stuck ? 1 : status;
    case 0x34:
        return 256;
    case 0xfc:
        return unstable ? generation++ : 0;
    case 0x100:
        return 8;
    case 0x114:
        return sector_size;
    default:
        return 0;
    }
}

void firmware_virtio_write32(uint64_t reg, uint32_t value)
{
    reg -= blk.base;
    if (reg == 0x64) {
        assert(value == isr);
        isr &= ~value;
    } else if (reg == 0x70) {
        status = value;
    } else if (reg == 0x14) {
        page = value;
    } else if (reg == 0x50 && fault) {
        status = fault;
    } else if (reg == 0x50 && completion != TIMEOUT) {
        complete_read();
        blk.status = completion == ERROR;
    }
}

int main(void)
{
    FirmwareWatchdog watchdog = { .progress = true };
    FirmwareDisk disk;
    uint8_t buf[512];
    const char *errors[] = {
        NULL, "short block read", "block read error",
        "boot watchdog expired during block read",
    };

    /* Continued progress can span many inactivity windows. */
    for (unsigned int i = 0; i < 8; i++) {
        assert(!firmware_watchdog_expired(&watchdog));
        assert(!firmware_watchdog_expired(&watchdog));
        firmware_watchdog_progress(&watchdog);
    }

    for (completion = GOOD; completion <= TIMEOUT; completion++) {
        assert(firmware_block_open(&blk, 0, &disk, &watchdog));
        assert(!firmware_disk_read(&disk, 8, buf));
        samples = 0;
        assert(firmware_disk_read(&disk, 7, buf) == (completion == GOOD));
        assert(samples == (completion == TIMEOUT ? 5 : 0));
        assert(blk.last_lba == 7);
        if (completion != GOOD) {
            assert(!strcmp(blk.error, errors[completion]));
            assert(!firmware_disk_read(&disk, 1, buf));
        }
        assert(firmware_block_reset(&blk));
        assert(!firmware_disk_read(&disk, 1, buf));
    }
    /* A failed request and cleanup share a single progress window. */
    assert(firmware_block_open(&blk, 0, &disk, &watchdog));
    completion = TIMEOUT;
    samples = 0;
    assert(!firmware_disk_read(&disk, 0, buf));
    assert(samples == 5);
    stuck = true;
    assert(!firmware_block_reset(&blk));
    assert(samples == 6);
    stuck = false;
    assert(firmware_block_reset(&blk));

    static const struct {
        uint32_t status;
        const char *error;
    } faults[] = {
        { 0x4f, "block device needs reset" },
        { 0x8f, "block device failed" },
        { 0x0b, "block device lost ready status" },
    };

    for (unsigned int i = 0; i < sizeof(faults) / sizeof(*faults); i++) {
        fault = faults[i].status;
        assert(firmware_block_open(&blk, 0, &disk, &watchdog));
        samples = 0;
        assert(!firmware_disk_read(&disk, 0, buf));
        assert(!strcmp(blk.error, faults[i].error));
        assert(!samples);
        assert(firmware_block_reset(&blk));
    }
    fault = 0;
    unstable = true;
    assert(!firmware_block_open(&blk, 0, &disk, &watchdog));
    assert(!strcmp(blk.error,
                   "boot watchdog expired during block configuration"));
    unstable = false;

    sector_size = 4096;
    assert(!firmware_block_open(&blk, 0, &disk, &watchdog));
    stuck = true;
    /* Start just before the counter wraps. */
    now = UINT64_C(0xffffffffffffffff) - UINT64_C(10000000000);
    samples = 0;
    assert(!firmware_block_reset(&blk));
    assert(samples == 5);
    assert(!strcmp(blk.error, "boot watchdog expired during block reset"));

    /* A reset completing during the last timer read must still succeed. */
    samples = 0;
    stuck = false;
    assert(firmware_block_reset(&blk));
    stuck = true;
    finish_reset = true;
    assert(firmware_block_reset(&blk));
    assert(samples == 5);

    finish_reset = false;
    stuck = true;
    step = 0;
    samples = 0;
    assert(!firmware_block_reset(&blk));
    assert(samples > 1);
    assert(!strcmp(blk.error, "boot watchdog expired during block reset"));
    sector_size = 512;
    now = 0;
    step = 1000;
    stuck = false;
    completion = TIMEOUT;
    assert(firmware_block_open(&blk, DISK_BASE, &disk, &watchdog));
    assert(firmware_disk_read(&disk, 0, buf));
    assert(sleeps == 2 && clears == 2);
    assert(firmware_block_reset(&blk));

    race = true;
    assert(firmware_block_open(&blk, DISK_BASE, &disk, &watchdog));
    assert(firmware_disk_read(&disk, 0, buf));
    assert(sleeps == 2 && clears == 3);
    assert(firmware_block_reset(&blk));

    /* An occupied timer must be left alone while polling continues. */
    race = false;
    control = 1;
    step = UINT64_C(7500000000);
    assert(firmware_block_open(&blk, DISK_BASE, &disk, &watchdog));
    assert(!firmware_disk_read(&disk, 0, buf));
    assert(!strcmp(blk.error, "boot watchdog expired during block read"));
    assert(control == 1 && sleeps == 2 && clears == 3);
    assert(firmware_block_reset(&blk));
    return 0;
}
