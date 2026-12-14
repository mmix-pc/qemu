/*
 * MMIX firmware GPT boot partition
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef MMIX_VIRT_GPT_H
#define MMIX_VIRT_GPT_H

#include "disk.h"

typedef struct FirmwareESP {
    FirmwareDisk disk;
    uint32_t number;
    uint8_t guid[16]; /* GPT on-disk byte order */
    const char *warning;
} FirmwareESP;

bool firmware_find_esp(const FirmwareDisk *disk, FirmwareESP *esp,
                       const char **error);
#endif
