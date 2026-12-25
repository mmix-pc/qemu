/*
 * MMIX guest probe for read-only block DMA and reset
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "virtio-disk.h"

void mmix_firmware_main(void)
{
    FirmwareBootInputs in;
    FirmwareWatchdog watchdog = { .progress = true };
    FirmwareBlock blk;
    FirmwareDisk disk;
    uint8_t data[512];
    const FirmwareTransport *transport;
    const char *message = "block probe failed\n";
    const char *error;

    if (firmware_discover_boot_inputs(&in, &error) &&
        (transport = firmware_select_boot_disk(&in, &error)) &&
        firmware_block_open(&blk, transport->base, &disk, &watchdog) &&
        disk.sectors == 8) {
        for (unsigned int i = 0; i < 8; i++) {
            if (!firmware_disk_read(&disk, i, data) ||
                data[0] != i || data[511] != i) {
                goto done;
            }
        }
        if (firmware_block_reset(&blk) &&
            firmware_block_open(&blk, transport->base, &disk, &watchdog) &&
            firmware_disk_read(&disk, 7, data) && data[0] == 7 &&
            firmware_block_reset(&blk)) {
            message = "block probe passed\n";
        }
    }
done:
    while (*message) {
        *(volatile uint8_t *)MMIX_DIRECT_ALIAS(0x1000010000000ULL) = *message++;
    }
    *(volatile uint32_t *)MMIX_DIRECT_ALIAS(0x1000010040004ULL) = 1;
    for (;;) {
    }
}
