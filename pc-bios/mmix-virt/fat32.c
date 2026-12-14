/*
 * MMIX firmware FAT32 short-name reader
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "fat32.h"

#define SECTOR MMIX_DISK_SECTOR_SIZE
#define EOC 0x0ffffff8U

static bool read_payload(void *opaque, uint32_t offset, uint8_t *out,
                         uint32_t size, const char **error)
{
    return firmware_fat_read(opaque, offset, out, size, error);
}

void firmware_fat_payload(FirmwareFatFile *f, FirmwareFile *payload)
{
    *payload = (FirmwareFile) {
        .size = f->size, .present = true, .opaque = f, .read = read_payload,
    };
}

static uint32_t le16(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8;
}

static uint32_t le32(const uint8_t *p)
{
    return le16(p) | le16(p + 2) << 16;
}

static bool valid(const FirmwareFatFile *f, uint32_t cluster)
{
    return cluster >= 2 && cluster - 2 < f->clusters;
}

static uint32_t sector_of(const FirmwareFatFile *f, uint32_t cluster)
{
    return f->data + (cluster - 2) * f->sectors_per_cluster;
}

static bool next_cluster(FirmwareFatFile *f, uint32_t *cluster,
                         const char **error)
{
    uint32_t sector = f->fat + *cluster / (SECTOR / 4);

    if (sector != f->cached_sector) {
        if (!firmware_disk_read(f->partition, sector, f->cache)) {
            f->cached_sector = 0;
            *error = "FAT read failed";
            return false;
        }
        f->cached_sector = sector;
    }
    *cluster = le32(f->cache + (*cluster % (SECTOR / 4)) * 4) & 0x0fffffff;
    if (*cluster < EOC && !valid(f, *cluster)) {
        *error = "invalid FAT32 cluster link";
        return false;
    }
    return true;
}

/* Brent's cycle check needs no bitmap proportional to the partition size. */
static bool chain_length(FirmwareFatFile *f, uint32_t cluster, uint32_t limit,
                         uint32_t *length, const char **error)
{
    uint32_t anchor = cluster, power = 1, distance = 0;

    *length = 0;
    while (valid(f, cluster) && *length < limit) {
        (*length)++;
        if (!next_cluster(f, &cluster, error)) {
            return false;
        }
        if (cluster >= EOC) {
            return true;
        }
        if (cluster == anchor) {
            break;
        }
        if (++distance == power) {
            anchor = cluster;
            power *= 2;
            distance = 0;
        }
    }
    *error = "invalid or overlong FAT32 chain";
    return false;
}

static bool lookup(FirmwareFatFile *f, uint32_t dir, const char *name,
                   bool directory, const char **error)
{
    uint8_t buf[SECTOR];
    uint32_t length;

    /* FAT directories are limited to 65536 32-byte entries. */
    if (!chain_length(f, dir, 4096 / f->sectors_per_cluster, &length, error)) {
        return false;
    }
    for (uint32_t i = 0; i < length; i++) {
        for (uint32_t s = 0; s < f->sectors_per_cluster; s++) {
            if (!firmware_disk_read(f->partition, sector_of(f, dir) + s, buf)) {
                *error = "FAT32 directory read failed";
                return false;
            }
            for (uint32_t j = 0; j < SECTOR; j += 32) {
                uint8_t *p = buf + j;
                unsigned int k = 0;

                if (!p[0]) {
                    *error = "boot file not found";
                    return false;
                }
                if (p[0] == 0xe5 || (p[11] & 8)) {
                    continue; /* Deleted, volume label or long name. */
                }
                while (k < 11 && p[k] == name[k]) {
                    k++;
                }
                if (k == 11) {
                    f->start = le16(p + 20) << 16 | le16(p + 26);
                    f->size = le32(p + 28);
                    if (!!(p[11] & 16) != directory ||
                        !valid(f, f->start) || (directory && f->size)) {
                        *error = "invalid FAT32 boot path entry";
                        return false;
                    }
                    return true;
                }
            }
        }
        if (!next_cluster(f, &dir, error)) {
            return false;
        }
    }
    *error = "boot file not found";
    return false;
}

bool firmware_fat_open(FirmwareFatFile *f, const FirmwareDisk *partition,
                       const char **error)
{
    uint8_t b[SECTOR];
    uint32_t total, reserved, fats, fat_size, flags, expected, length;
    uint64_t data;

    if (!firmware_disk_read(partition, 0, b)) {
        *error = "FAT32 boot sector read failed";
        return false;
    }
    total = le32(b + 32);
    reserved = le16(b + 14);
    fats = b[16];
    fat_size = le32(b + 36);
    flags = le16(b + 40);
    data = reserved + (uint64_t)fats * fat_size;
    f->sectors_per_cluster = b[13];
    if (le16(b + 510) != 0xaa55 || le16(b + 11) != SECTOR ||
        !b[13] || b[13] > 128 || (b[13] & (b[13] - 1)) ||
        le16(b + 17) || le16(b + 19) || le16(b + 22) || le16(b + 42) ||
        !reserved || !fats || !fat_size || data >= total ||
        total > partition->sectors ||
        ((flags & 0x80) && (flags & 15) >= fats)) {
        *error = "invalid or unsupported FAT32 geometry";
        return false;
    }
    f->data = data;
    f->clusters = (total - f->data) / b[13];
    if (f->clusters < 65525 || f->clusters > 0x0fffffee ||
        (uint64_t)fat_size * (SECTOR / 4) < f->clusters + 2) {
        *error = "invalid FAT32 cluster count";
        return false;
    }
    f->partition = partition;
    f->fat = reserved + ((flags & 0x80) ? (flags & 15) * fat_size : 0);
    f->cached_sector = 0;
    if (!lookup(f, le32(b + 44), "MMIX       ", true, error) ||
        !lookup(f, f->start, "GRUB       ", true, error) ||
        !lookup(f, f->start, "CORE    ELF", false, error)) {
        return false;
    }
    expected = ((uint64_t)f->size + SECTOR * b[13] - 1) / (SECTOR * b[13]);
    if (!chain_length(f, f->start, expected, &length, error)) {
        return false;
    }
    if (length != expected) {
        *error = "truncated FAT32 boot file";
        return false;
    }
    f->cursor = f->start;
    f->cursor_index = 0;
    return true;
}

bool firmware_fat_read(FirmwareFatFile *f, uint32_t offset, uint8_t *out,
                       uint32_t size, const char **error)
{
    uint8_t buf[SECTOR];
    uint32_t cluster_size = SECTOR * f->sectors_per_cluster;

    if (offset > f->size || size > f->size - offset) {
        *error = "read outside FAT32 boot file";
        return false;
    }
    if (offset / cluster_size < f->cursor_index) {
        f->cursor = f->start;
        f->cursor_index = 0;
    }
    while (size) {
        uint32_t pos = offset % SECTOR;
        uint32_t n = size < SECTOR - pos ? size : SECTOR - pos;

        while (f->cursor_index < offset / cluster_size) {
            uint32_t next = f->cursor;

            if (!next_cluster(f, &next, error)) {
                return false;
            }
            if (!valid(f, next)) {
                *error = "truncated FAT32 boot file";
                return false;
            }
            f->cursor = next;
            f->cursor_index++;
        }
        if (!firmware_disk_read(f->partition, sector_of(f, f->cursor) +
                                offset % cluster_size / SECTOR, buf)) {
            *error = "FAT32 file read failed";
            return false;
        }
        for (uint32_t i = 0; i < n; i++) {
            *out++ = buf[pos + i];
        }
        offset += n;
        size -= n;
    }
    return true;
}
