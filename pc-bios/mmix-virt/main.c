/*
 * MMIX virt firmware initial diagnostic path
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "fat32.h"
#include "gpt.h"
#include "virtio-disk.h"

#define MMIX_UART_BASE MMIX_DIRECT_ALIAS(UINT64_C(0x0001000010000000))
#define MMIX_UART_THR 0
#define MMIX_UART_LSR 5
#define MMIX_UART_LSR_THRE 0x20

#define MMIX_POWER_BASE MMIX_DIRECT_ALIAS(UINT64_C(0x0001000010040000))
#define MMIX_POWER_COMMAND 4
#define MMIX_POWER_COMMAND_PANIC 3

static const char firmware_version[]
    __attribute__((section(".rodata.version"), used)) =
    "QEMU MMIX virt firmware 0.1.0; compatible=mmix-virt";

static uint8_t mmio_read8(uint64_t address)
{
    /* Volatile preserves each guest MMIO transaction. */
    return *(volatile uint8_t *)address;
}

static void mmio_write8(uint64_t address, uint8_t value)
{
    /* Volatile preserves each guest MMIO transaction. */
    *(volatile uint8_t *)address = value;
}

static void mmio_write32(uint64_t address, uint32_t value)
{
    /* Volatile preserves each guest MMIO transaction. */
    *(volatile uint32_t *)address = value;
}

static void uart_putc(uint8_t value)
{
    while ((mmio_read8(MMIX_UART_BASE + MMIX_UART_LSR) &
            MMIX_UART_LSR_THRE) == 0) {
    }
    mmio_write8(MMIX_UART_BASE + MMIX_UART_THR, value);
}

static void uart_puts(const char *text)
{
    while (*text != '\0') {
        uart_putc(*text++);
    }
}

static __attribute__((noreturn)) void firmware_panic(void)
{
    mmio_write32(MMIX_POWER_BASE + MMIX_POWER_COMMAND,
                 MMIX_POWER_COMMAND_PANIC);
    for (;;) {
        __asm__ volatile("SYNC 4");
    }
}

static void uart_hex(uint64_t value, unsigned int digits)
{
    while (digits) {
        digits--;
        uart_putc("0123456789abcdef"[(value >> (digits * 4)) & 15]);
    }
}

static void report_esp(const FirmwareESP *esp)
{
    /* GPT encodes the first three UUID fields in little-endian order. */
    static const uint8_t order[] = {
        3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15,
    };

    uart_puts("MMIX firmware: ESP 0x");
    uart_hex(esp->number, 2);
    uart_puts(" GUID ");
    for (unsigned int i = 0; i < sizeof(order); i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10) {
            uart_putc('-');
        }
        uart_hex(esp->guid[order[i]], 2);
    }
    uart_putc('\n');
}

static void boot_disk(FirmwareBootInputs *inputs, const char **error)
{
    FirmwareWatchdog watchdog = { .progress = true };
    FirmwareBlock blk;
    FirmwareDisk disk;
    FirmwareESP esp;
    FirmwareFatFile file;
    FirmwareBootPlan plan = { 0 };
    const FirmwareTransport *transport = firmware_select_boot_disk(inputs, error);

    if (!transport) {
        return;
    }
    inputs->bootpath = transport->path;
    uart_puts("MMIX firmware: boot disk ");
    uart_puts(inputs->bootpath);
    uart_putc('\n');
    if (!firmware_block_open(&blk, transport->base, &disk, &watchdog)) {
        *error = blk.error;
        return;
    }
    if (!firmware_find_esp(&disk, &esp, error)) {
        goto failed;
    }
    if (esp.warning) {
        uart_puts("MMIX firmware: ");
        uart_puts(esp.warning);
        uart_putc('\n');
    }
    report_esp(&esp);
    if (!firmware_fat_open(&file, &esp.disk, error)) {
        goto failed;
    }
    firmware_fat_payload(&file, &inputs->kernel);
    if (!firmware_prepare_boot(inputs, &plan, error) ||
        !firmware_commit_boot_data(inputs, &plan, error)) {
        goto failed;
    }
    if (!firmware_block_reset(&blk)) {
        *error = blk.error;
        return;
    }
    firmware_release_cpus(inputs, &plan);

failed:
    if (blk.error) {
        uart_puts("MMIX firmware: ");
        uart_puts(blk.error);
        uart_puts(" at LBA 0x");
        uart_hex(blk.last_lba, 16);
        uart_putc('\n');
    }
    /* Do not return DMA workspace to the stack while a request is live. */
    if (!firmware_block_reset(&blk)) {
        uart_puts("MMIX firmware: ");
        uart_puts(blk.error);
        uart_putc('\n');
        firmware_panic();
    }
}

__attribute__((noreturn)) void mmix_firmware_main(void)
{
    FirmwareBootInputs inputs;
    FirmwareBootPlan plan = { 0 };
    const char *error;

    if (firmware_discover_boot_inputs(&inputs, &error)) {
        if (inputs.kernel.present) {
            uart_puts("MMIX firmware: fw_cfg payload\n");
            if (firmware_prepare_boot(&inputs, &plan, &error) &&
                firmware_commit_boot_data(&inputs, &plan, &error)) {
                firmware_release_cpus(&inputs, &plan);
            }
        } else {
            boot_disk(&inputs, &error);
        }
    }
    uart_puts("MMIX firmware: ");
    uart_puts(error);
    uart_putc('\n');
    firmware_panic();
}
