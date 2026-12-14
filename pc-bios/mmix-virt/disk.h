/*
 * MMIX virt firmware read-only sector views
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef MMIX_VIRT_DISK_H
#define MMIX_VIRT_DISK_H

#include "firmware.h"

#define MMIX_DISK_SECTOR_SIZE 512

typedef struct FirmwareDisk {
    bool (*read_sector)(void *opaque, uint64_t lba, uint8_t *data);
    void *opaque;
    uint64_t first;
    uint64_t sectors;
} FirmwareDisk;

/* A whole-device view starts at zero and spans the device capacity. */
static inline bool firmware_disk_slice(const FirmwareDisk *parent,
                                       uint64_t first, uint64_t sectors,
                                       FirmwareDisk *slice)
{
    if (!sectors || first >= parent->sectors ||
        sectors > parent->sectors - first) {
        return false;
    }
    *slice = *parent;
    slice->first += first;
    slice->sectors = sectors;
    return true;
}

static inline bool firmware_disk_read(const FirmwareDisk *disk, uint64_t lba,
                                      uint8_t data[MMIX_DISK_SECTOR_SIZE])
{
    return lba < disk->sectors &&
           disk->read_sector(disk->opaque, disk->first + lba, data);
}

#endif
