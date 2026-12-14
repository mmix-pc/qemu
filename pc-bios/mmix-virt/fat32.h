/*
 * Read-only MMIX firmware FAT32 boot file
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef MMIX_VIRT_FAT32_H
#define MMIX_VIRT_FAT32_H

#include "disk.h"

typedef struct FirmwareFatFile {
    const FirmwareDisk *partition;
    uint32_t fat, data, clusters, sectors_per_cluster;
    uint32_t start, size, cursor, cursor_index;
    uint32_t cached_sector;
    uint8_t cache[MMIX_DISK_SECTOR_SIZE];
} FirmwareFatFile;

bool firmware_fat_open(FirmwareFatFile *f, const FirmwareDisk *partition,
                       const char **error);
bool firmware_fat_read(FirmwareFatFile *f, uint32_t offset, uint8_t *out,
                       uint32_t size, const char **error);
void firmware_fat_payload(FirmwareFatFile *f, FirmwareFile *payload);
#endif
