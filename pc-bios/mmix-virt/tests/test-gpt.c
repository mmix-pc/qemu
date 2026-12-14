/*
 * Host runner for generated GPT fixtures
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>
#include "gpt.h"

static uint8_t image[256][MMIX_DISK_SECTOR_SIZE];

static bool read_sector(void *opaque, uint64_t lba, uint8_t *data)
{
    if (lba >= 256) {
        return false;
    }
    memcpy(data, (uint8_t *)opaque + lba * MMIX_DISK_SECTOR_SIZE,
           MMIX_DISK_SECTOR_SIZE);
    return true;
}

int main(void)
{
    FirmwareDisk disk = { read_sector, image, 0, 256 };
    FirmwareESP esp;
    const char *error;

    if (fread(image, sizeof(image), 1, stdin) != 1) {
        return 1;
    }
    if (!firmware_find_esp(&disk, &esp, &error)) {
        puts(error);
        return 0;
    }
    printf("%u %llu %llu ", esp.number, esp.disk.first, esp.disk.sectors);
    for (unsigned int i = 0; i < sizeof(esp.guid); i++) {
        printf("%02x", esp.guid[i]);
    }
    printf(" %s\n", esp.warning ? esp.warning : "OK");
    return 0;
}
