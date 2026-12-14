/*
 * MMIX virt firmware disk view tests
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include <assert.h>
#include "disk.h"

static bool read_sector(void *opaque, uint64_t lba, uint8_t *data)
{
    uint64_t *last = opaque;

    *last = lba;
    data[0] = 42;
    return lba != 0;
}

int main(void)
{
    uint64_t max = ~(uint64_t)0;
    uint64_t last = 0;
    FirmwareDisk disk = { read_sector, &last, 0, max };
    FirmwareDisk part, nested;
    uint8_t data[MMIX_DISK_SECTOR_SIZE] = { 0 };

    assert(!firmware_disk_read(&disk, 0, data));
    assert(!firmware_disk_slice(&disk, max - 1, 2, &part));
    assert(!firmware_disk_slice(&disk, 0, 0, &part));
    assert(firmware_disk_slice(&disk, max - 3, 3, &part));
    assert(firmware_disk_slice(&part, 1, 2, &nested));
    assert(firmware_disk_read(&nested, 0, data));
    assert(last == max - 2 && data[0] == 42);
    assert(firmware_disk_read(&nested, 1, data));
    assert(last == max - 1);
    assert(!firmware_disk_read(&nested, 2, data));
    assert(!firmware_disk_read(&nested, max, data));
    assert(last == max - 1);
    return 0;
}
