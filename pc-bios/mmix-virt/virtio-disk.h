/*
 * MMIX firmware single-request VirtIO block queue
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef MMIX_VIRTIO_DISK_H
#define MMIX_VIRTIO_DISK_H

#include "disk.h"
#include "watchdog.h"

#define MMIX_DISK_QUEUE_SIZE 4

typedef struct FirmwareDescriptor {
    uint64_t addr;
    uint32_t len;
    uint16_t flags, next;
} FirmwareDescriptor;

/* Keep this workspace in RAM until device reset completes. */
typedef struct FirmwareBlock {
    FirmwareDescriptor desc[MMIX_DISK_QUEUE_SIZE] __attribute__((aligned(16)));
    struct {
        uint16_t flags, idx, ring[MMIX_DISK_QUEUE_SIZE];
    } avail;
    volatile struct {
        uint16_t flags, idx;
        struct {
            uint32_t id, len;
        } ring[MMIX_DISK_QUEUE_SIZE];
    } used;
    struct {
        uint32_t type, reserved;
        uint64_t sector;
    } request;
    uint8_t data[MMIX_DISK_SECTOR_SIZE];
    volatile uint8_t status;
    FirmwareWatchdog *watchdog;
    uint64_t base;
    const char *error;
    uint64_t last_lba;
    bool active;
} FirmwareBlock;

bool firmware_block_open(FirmwareBlock *blk, uint64_t base, FirmwareDisk *disk,
                         FirmwareWatchdog *watchdog);
bool firmware_block_reset(FirmwareBlock *blk);

#ifdef MMIX_FIRMWARE_TEST
void firmware_virtio_write32(uint64_t addr, uint32_t value);
#endif
#endif
