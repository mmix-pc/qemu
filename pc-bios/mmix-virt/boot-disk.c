/*
 * MMIX virt firmware boot disk selection
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "firmware.h"

#define VIRTIO_MMIO_MAGIC 0x74726976
#define VIRTIO_MMIO_VERSION_MODERN 2
#define VIRTIO_DEVICE_BLOCK 2

#ifndef MMIX_FIRMWARE_TEST
uint32_t firmware_virtio_read32(uint64_t address)
{
    return __builtin_bswap32(*(volatile uint32_t *)MMIX_DIRECT_ALIAS(address));
}
#endif

/* sysbus supplies the MMIO unit address; virtio-blk adds /disk@0,0. */
static bool disk_address(const char *line, uint64_t *address)
{
    const char *prefix = "/virtio-mmio@";
    const char *suffix = "/disk@0,0";
    uint64_t value = 0;
    unsigned int digits = 0;

    while (*prefix) {
        if (*line++ != *prefix++) {
            return false;
        }
    }
    while (*line != '/') {
        char c = *line++;

        if (++digits > 16) {
            return false;
        }
        if (c >= '0' && c <= '9') {
            value = (value << 4) + (c - '0');
        } else if (c >= 'a' && c <= 'f') {
            value = (value << 4) + (c - 'a' + 10);
        } else {
            return false;
        }
    }
    while (*suffix) {
        if (*line++ != *suffix++) {
            return false;
        }
    }
    *address = value;
    return digits && !*line;
}

const FirmwareTransport *firmware_select_boot_disk(const FirmwareBootInputs *in,
                                                   const char **error)
{
    const FirmwareTransport *disks[MMIX_MAX_VIRTIO_TRANSPORTS];
    const FirmwareTransport *selected = 0;
    uint32_t count = 0;
    uint32_t i;

    for (i = 0; i < in->transport_count; i++) {
        uint64_t base = in->transports[i].base;

        if (firmware_virtio_read32(base) == VIRTIO_MMIO_MAGIC &&
            firmware_virtio_read32(base + 4) == VIRTIO_MMIO_VERSION_MODERN &&
            firmware_virtio_read32(base + 8) == VIRTIO_DEVICE_BLOCK) {
            disks[count++] = &in->transports[i];
        }
    }
    if (in->bootorder.size) {
        char line[128];
        uint32_t length = 0;

        if (in->bootorder.size > 65536) {
            *error = "bootorder too large";
            return 0;
        }
        firmware_fw_cfg_select(in->bootorder.selector);
        for (i = 0; i < in->bootorder.size; i++) {
            char c = firmware_fw_cfg_read8();
            uint64_t address;
            uint32_t j;

            if ((!c) != (i + 1 == in->bootorder.size)) {
                *error = "invalid bootorder terminator";
                return 0;
            }
            if (c && c != '\n') {
                if (length < sizeof(line)) {
                    line[length++] = c;
                }
                continue;
            }
            if (!selected && length < sizeof(line)) {
                line[length] = 0;
                if (disk_address(line, &address)) {
                    for (j = 0; j < count; j++) {
                        if (disks[j]->base == address) {
                            selected = disks[j];
                            break;
                        }
                    }
                }
            }
            length = 0;
        }
        if (selected) {
            return selected;
        }
    }
    if (count == 1) {
        return disks[0];
    }
    *error = count ? "ambiguous boot disk" : "no eligible boot disk";
    return 0;
}
