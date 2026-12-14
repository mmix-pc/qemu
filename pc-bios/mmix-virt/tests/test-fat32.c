/*
 * Sparse FAT32 boot partition fixture
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <assert.h>
#include <string.h>
#include "fat32.h"

enum {
    FAT_SIZE = 520,
    DATA = 32 + FAT_SIZE * 2,
    TOTAL = DATA + 65525,
    BASE = 2048,
};

static uint8_t boot[512], fat[512], dirs[4][512];
static unsigned int reads;
static uint64_t fail_sector;

static void word(uint8_t *p, uint32_t value)
{
    for (unsigned int i = 0; i < 4; i++) {
        p[i] = value >> (8 * i);
    }
}

static bool read_sector(void *opaque, uint64_t lba, uint8_t *buf)
{
    const uint8_t *bpb = opaque;

    assert(lba >= BASE && lba - BASE < TOTAL);
    lba -= BASE;
    assert(++reads < 128);
    if (lba == fail_sector) {
        return false;
    }
    if (!lba) {
        memcpy(buf, bpb, 512);
    } else if (lba == 32 + FAT_SIZE) {
        memcpy(buf, fat, 512);
    } else if (lba == DATA + 8) {
        memcpy(buf, dirs[3], 512);
    } else if (lba >= DATA && lba < DATA + 3) {
        memcpy(buf, dirs[lba - DATA], 512);
    } else if (lba == DATA + 7 || lba == DATA + 4) {
        memset(buf, lba == DATA + 7 ? 0xa5 : 0x5a, 512);
    } else {
        assert(0);
    }
    return true;
}

static void entry(uint8_t *p, const char *name, uint8_t attr, uint8_t cluster)
{
    memcpy(p, name, 11);
    p[11] = attr;
    p[26] = cluster;
}

static void fixture(void)
{
    reads = 0;
    fail_sector = ~(uint64_t)0;
    memset(boot, 0, sizeof(boot));
    boot[12] = 2;
    boot[13] = 1;
    boot[14] = 32;
    boot[16] = 2;
    word(boot + 32, TOTAL);
    word(boot + 36, FAT_SIZE);
    boot[40] = 0x81; /* Active second FAT. */
    boot[44] = 2;
    boot[510] = 0x55;
    boot[511] = 0xaa;
    memset(fat, 0xff, sizeof(fat));
    word(fat + 2 * 4, 10);
    word(fat + 9 * 4, 6);
    memset(dirs, 0, sizeof(dirs));
    memset(dirs[0], 0xe5, 512);
    entry(dirs[3], "MMIX       ", 0x0f, 0);
    entry(dirs[3] + 32, "MMIX       ", 0x10, 3);
    entry(dirs[1], "GRUB       ", 0x10, 4);
    entry(dirs[2], "CORE    ELF", 0x20, 9);
    word(dirs[2] + 28, 517);
}

int main(void)
{
    FirmwareDisk disk = { read_sector, boot, BASE, TOTAL };
    FirmwareFatFile file;
    const char *error;
    uint8_t buf[8];

    fixture();
    assert(firmware_fat_open(&file, &disk, &error));
    assert(file.size == 517);
    assert(firmware_fat_read(&file, 509, buf, 8, &error));
    assert(!memcmp(buf, "\xa5\xa5\xa5\x5a\x5a\x5a\x5a\x5a", 8));
    assert(firmware_fat_read(&file, 0, buf, 1, &error) && buf[0] == 0xa5);
    assert(firmware_fat_read(&file, 517, buf, 0, &error));
    assert(!firmware_fat_read(&file, 517, buf, 1, &error));
    fail_sector = DATA + 4;
    assert(!firmware_fat_read(&file, 512, buf, 1, &error));

    const uint32_t bad_links[] = { 0, 1, 9, 0xffffff7, 0xfffffff, TOTAL };
    for (unsigned int i = 0; i < sizeof(bad_links) / sizeof(*bad_links); i++) {
        fixture();
        word(fat + 9 * 4, bad_links[i]);
        assert(!firmware_fat_open(&file, &disk, &error));
    }
    fixture();
    word(fat + 10 * 4, 2);
    assert(!firmware_fat_open(&file, &disk, &error));
    fixture();
    dirs[2][0] = 0;
    assert(!firmware_fat_open(&file, &disk, &error));
    fixture();
    word(boot + 32, TOTAL + 1);
    assert(!firmware_fat_open(&file, &disk, &error));
    fixture();
    word(boot + 32, TOTAL - 1);
    assert(!firmware_fat_open(&file, &disk, &error));
    return 0;
}
