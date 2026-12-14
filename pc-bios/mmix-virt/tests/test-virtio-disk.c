/*
 * MMIX firmware block transport failure tests
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <assert.h>
#include <string.h>
#include "virtio-disk.h"

static FirmwareBlock blk;
static uint32_t status, page, sector_size = 512;
static bool stuck;
static enum { GOOD, SHORT, ERROR, TIMEOUT } completion;

uint32_t firmware_virtio_read32(uint64_t reg)
{
    switch (reg) {
    case 0x10:
        return page ? 1 : 0x60;
    case 0x70:
        return stuck ? 1 : status;
    case 0x34:
        return 256;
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
    if (reg == 0x70) {
        status = value;
    } else if (reg == 0x14) {
        page = value;
    } else if (reg == 0x50 && completion != TIMEOUT) {
        blk.status = completion == ERROR;
        blk.used.ring[0].len = completion == SHORT ? 512 : 513;
        blk.used.idx = 1;
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
        blk.used.ring[0].len = __builtin_bswap32(blk.used.ring[0].len);
        blk.used.idx = __builtin_bswap16(1);
#endif
    }
}

int main(void)
{
    FirmwareDisk disk;
    uint8_t buf[512];
    const char *errors[] = {
        NULL, "short block read", "block read error", "block read timeout",
    };

    for (completion = GOOD; completion <= TIMEOUT; completion++) {
        assert(firmware_block_open(&blk, 0, &disk));
        assert(!firmware_disk_read(&disk, 8, buf));
        assert(firmware_disk_read(&disk, 7, buf) == (completion == GOOD));
        assert(blk.last_lba == 7);
        if (completion != GOOD) {
            assert(!strcmp(blk.error, errors[completion]));
            assert(!firmware_disk_read(&disk, 1, buf));
        }
        assert(firmware_block_reset(&blk));
        assert(!firmware_disk_read(&disk, 1, buf));
    }
    sector_size = 4096;
    assert(!firmware_block_open(&blk, 0, &disk));
    stuck = true;
    assert(!firmware_block_reset(&blk));
    assert(!strcmp(blk.error, "block reset timeout"));
    return 0;
}
