/*
 * MMIX firmware read-only GPT selection
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "gpt.h"

#define ENTRY_SIZE 128
#define MAX_ENTRIES 128
#define SECTOR MMIX_DISK_SECTOR_SIZE

typedef struct GPTCopy {
    uint64_t first, last, table;
    uint32_t count, table_crc, esp_count, esp_number;
    uint64_t esp_start, esp_size;
    uint8_t disk_guid[16], esp_guid[16];
} GPTCopy;

static const uint8_t esp_type[16] = {
    0x28, 0x73, 0x2a, 0xc1, 0x1f, 0xf8, 0xd2, 0x11,
    0xba, 0x4b, 0x00, 0xa0, 0xc9, 0x3e, 0xc9, 0x3b,
};
static const uint8_t zero[16];

static void copy_guid(uint8_t *dst, const uint8_t *src)
{
    for (unsigned int i = 0; i < 16; i++) {
        dst[i] = src[i];
    }
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static uint64_t get64(const uint8_t *p)
{
    return get32(p) | (uint64_t)get32(p + 4) << 32;
}

static bool equal(const uint8_t *p, const uint8_t *q, uint32_t n)
{
    while (n--) {
        if (*p++ != *q++) {
            return false;
        }
    }
    return true;
}

static uint32_t crc32(uint32_t crc, const uint8_t *data, uint32_t n)
{
    while (n--) {
        crc ^= *data++;
        for (unsigned int i = 0; i < 8; i++) {
            crc = (crc >> 1) ^ ((0U - (crc & 1)) & 0xedb88320U);
        }
    }
    return crc;
}

static bool protective_mbr(const uint8_t *s, uint64_t last)
{
    bool found = false;

    for (unsigned int i = 0; i < 4; i++) {
        const uint8_t *p = s + 446 + i * 16;

        if (equal(p, zero, 16)) {
            continue;
        }
        if (found || p[0] || p[4] != 0xee || get32(p + 8) != 1 ||
            get32(p + 12) != (last > 0xffffffffU ? 0xffffffffU : last)) {
            return false;
        }
        found = true;
    }
    return found && s[510] == 0x55 && s[511] == 0xaa;
}

/* Format damage permits recovery; a transport error aborts the boot. */
static bool read_copy(const FirmwareDisk *disk, bool backup, GPTCopy *c,
                      const char **error)
{
    struct {
        uint64_t start, end;
        uint8_t guid[16];
    } used[MAX_ENTRIES];
    uint8_t s[SECTOR];
    uint64_t last = disk->sectors - 1;
    uint32_t crc, blocks, nused = 0;
    uint64_t limit;

    if (!firmware_disk_read(disk, backup ? last : 1, s)) {
        *error = "GPT header read failed";
        return false;
    }
    if (!equal(s, (const uint8_t *)"EFI PART", 8) ||
        get32(s + 8) != 0x10000 || get32(s + 12) != 92 ||
        get32(s + 20) || get64(s + 24) != (backup ? last : 1) ||
        get64(s + 32) != (backup ? 1 : last)) {
        return false;
    }
    crc = get32(s + 16);
    memset(s + 16, 0, 4);
    if (~crc32(~0U, s, 92) != crc || equal(s + 56, zero, 16)) {
        return false;
    }
    c->first = get64(s + 40);
    c->last = get64(s + 48);
    copy_guid(c->disk_guid, s + 56);
    c->table = get64(s + 72);
    c->count = get32(s + 80);
    c->table_crc = get32(s + 88);
    if (!c->count || c->count > MAX_ENTRIES || get32(s + 84) != ENTRY_SIZE ||
        c->first < 34 || c->first > c->last || c->last >= last - 32) {
        return false;
    }
    blocks = (c->count * ENTRY_SIZE + SECTOR - 1) / SECTOR;
    limit = backup ? last : c->first;

    if (c->table < (backup ? c->last + 1 : 2) ||
        c->table >= limit || blocks > limit - c->table) {
        return false;
    }
    crc = ~0U;
    for (uint32_t i = 0; i < c->count; i++) {
        uint32_t offset = i * ENTRY_SIZE % SECTOR;
        const uint8_t *p = s + offset;
        uint64_t start, end;

        if (!offset &&
            !firmware_disk_read(disk, c->table + i * ENTRY_SIZE / SECTOR, s)) {
            *error = "GPT table read failed";
            return false;
        }
        crc = crc32(crc, p, ENTRY_SIZE);
        if (equal(p, zero, 16)) {
            continue;
        }
        start = get64(p + 32);
        end = get64(p + 40);
        if (start < c->first || start > end || end > c->last ||
            equal(p + 16, zero, 16)) {
            return false;
        }
        for (uint32_t j = 0; j < nused; j++) {
            if ((start <= used[j].end && used[j].start <= end) ||
                equal(p + 16, used[j].guid, 16)) {
                return false;
            }
        }
        used[nused].start = start;
        used[nused].end = end;
        copy_guid(used[nused++].guid, p + 16);
        if (equal(p, esp_type, 16)) {
            c->esp_count++;
            c->esp_number = i + 1;
            c->esp_start = start;
            c->esp_size = end - start + 1;
            copy_guid(c->esp_guid, p + 16);
        }
    }
    return ~crc == c->table_crc;
}

bool firmware_find_esp(const FirmwareDisk *disk, FirmwareESP *esp,
                       const char **error)
{
    GPTCopy primary = { 0 }, backup = { 0 };
    GPTCopy *selected;
    uint8_t a[SECTOR], b[SECTOR];
    bool p, q;

    *error = 0;
    if (!firmware_disk_read(disk, 0, a)) {
        *error = "protective MBR read failed";
        return false;
    }
    if (disk->sectors < 68 || !protective_mbr(a, disk->sectors - 1)) {
        *error = "missing or invalid protective MBR";
        return false;
    }
    p = read_copy(disk, false, &primary, error);
    if (*error) {
        return false;
    }
    q = read_copy(disk, true, &backup, error);
    if (*error) {
        return false;
    }
    if (!p && !q) {
        *error = "no valid GPT copy";
        return false;
    }
    if (p && q) {
        if (primary.first != backup.first || primary.last != backup.last ||
            primary.count != backup.count ||
            primary.table_crc != backup.table_crc ||
            !equal(primary.disk_guid, backup.disk_guid, 16)) {
            *error = "conflicting GPT copies";
            return false;
        }
        /* A matching checksum is not proof of byte-for-byte agreement. */
        uint32_t bytes = primary.count * ENTRY_SIZE;

        for (uint32_t off = 0; off < bytes; off += SECTOR) {
            uint32_t n = bytes - off;

            if (!firmware_disk_read(disk, primary.table + off / SECTOR, a) ||
                !firmware_disk_read(disk, backup.table + off / SECTOR, b)) {
                *error = "GPT table comparison read failed";
                return false;
            }
            if (!equal(a, b, n < SECTOR ? n : SECTOR)) {
                *error = "conflicting GPT copies";
                return false;
            }
        }
    }
    selected = p ? &primary : &backup;
    if (selected->esp_count != 1) {
        *error = selected->esp_count ? "multiple ESPs" : "missing ESP";
        return false;
    }
    esp->warning = !p ? "using backup GPT" : !q ? "invalid backup GPT" : 0;
    esp->number = selected->esp_number;
    copy_guid(esp->guid, selected->esp_guid);
    return firmware_disk_slice(disk, selected->esp_start, selected->esp_size,
                               &esp->disk);
}
