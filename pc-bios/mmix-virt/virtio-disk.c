/*
 * Read-only modern VirtIO MMIO block transport for MMIX firmware
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "virtio-disk.h"
#include "hw/mmix/virt.h"

enum {
    DEVICE_FEATURES = 0x10, DEVICE_SEL = 0x14,
    DRIVER_FEATURES = 0x20, DRIVER_SEL = 0x24,
    QUEUE_SEL = 0x30, QUEUE_MAX = 0x34, QUEUE_NUM = 0x38,
    QUEUE_READY = 0x44, NOTIFY = 0x50,
    INTERRUPT_STATUS = 0x60, INTERRUPT_ACK = 0x64, STATUS = 0x70,
    DESC = 0x80, AVAIL = 0x90, USED = 0xa0,
    GENERATION = 0xfc, CAPACITY = 0x100, BLOCK_SIZE = 0x114,
};

enum {
    ACK = 1, DRIVER = 2, DRIVER_OK = 4, FEATURES_OK = 8,
    F_RO = 1 << 5, F_BLK_SIZE = 1 << 6,
    DESC_NEXT = 1, DESC_WRITE = 2,
    NEEDS_RESET = 64, FAILED = 128,
    POLLS_PER_SAMPLE = 1024,
    READ_SPINS = 8192,
    WAKE_INTERVAL_NS = 10000000,
};

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define le16(x) __builtin_bswap16(x)
#define le32(x) __builtin_bswap32(x)
#define le64(x) __builtin_bswap64(x)
#else
#define le16(x) (x)
#define le32(x) (x)
#define le64(x) (x)
#endif

#ifndef MMIX_FIRMWARE_TEST
static void firmware_virtio_write32(uint64_t addr, uint32_t value)
{
    *(volatile uint32_t *)MMIX_DIRECT_ALIAS(addr) = le32(value);
}
#endif

static void full_barrier(void)
{
#ifdef MMIX_FIRMWARE_TEST
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
#else
    __asm__ volatile("SYNC 0" : : : "memory");
#endif
}

static uint64_t dma_address(const volatile void *p)
{
    return (uint64_t)p & UINT64_C(0x7fffffffffffffff);
}

static uint32_t rd(FirmwareBlock *b, unsigned int reg)
{
    return firmware_virtio_read32(b->base + reg);
}

static void wr(FirmwareBlock *b, unsigned int reg, uint32_t value)
{
    firmware_virtio_write32(b->base + reg, value);
}

#ifndef MMIX_FIRMWARE_TEST
static uint64_t firmware_wait_read64(uint64_t addr)
{
    /* The timer and interrupt controller require octa MMIO accesses. */
    return *(volatile uint64_t *)MMIX_DIRECT_ALIAS(addr);
}

static void firmware_wait_write64(uint64_t addr, uint64_t value)
{
    /* Preserve each MMIO transaction, including W1C writes. */
    *(volatile uint64_t *)MMIX_DIRECT_ALIAS(addr) = value;
}

static void firmware_wait_sleep(void)
{
    /* Masked asynchronous requests still wake SYNC 4. Leave rK alone. */
    __asm__ volatile("SYNC 4" : : : "memory");
}

static void firmware_wait_clear_rq(void)
{
    uint64_t q;

    /* Clear only the interrupt controller latch, preserving other requests. */
    __asm__ volatile("GET %0,rQ\n\tANDNL %0,256\n\tPUT rQ,%0"
                     : "=&r"(q) : : "memory");
}
#endif

/*
 * CPU 0 owns the reset-state timer and interrupt context until handoff.
 * Both sources are level-sensitive. Deassert them without taking a claim.
 */
static void wait_for_completion(FirmwareBlock *b, uint16_t idx)
{
    const uint64_t timer = MMIX_VIRT_TIMER_CONTEXT_BASE;
    const uint64_t intc = MMIX_VIRT_INTC_CONTEXT_BASE;
    const uint64_t disk_enable = intc + MMIX_VIRT_VIRTIO_MMIO_IRQ_BASE / 8;
    uint64_t offset = b->base - MMIX_VIRT_VIRTIO_MMIO_BASE;
    uint64_t slot = offset / MMIX_VIRT_VIRTIO_MMIO_STRIDE;
    uint64_t now;
    uint32_t pending;

    if (slot >= MMIX_VIRT_VIRTIO_MMIO_COUNT ||
        offset % MMIX_VIRT_VIRTIO_MMIO_STRIDE) {
        return;
    }
    now = firmware_time_ns();
    if (now == b->watchdog->last_ns ||
        now > UINT64_C(0x7fffffffffffffff) - WAKE_INTERVAL_NS ||
        firmware_wait_read64(timer + MMIX_VIRT_TIMER_CONTEXT_CONTROL) ||
        firmware_wait_read64(timer + MMIX_VIRT_TIMER_CONTEXT_STATUS) ||
        firmware_wait_read64(timer + MMIX_VIRT_TIMER_CONTEXT_COMPARE) ||
        firmware_wait_read64(intc) || firmware_wait_read64(disk_enable)) {
        return;
    }

    /* A timer wake also covers a suppressed or lost queue notification. */
    firmware_wait_write64(timer + MMIX_VIRT_TIMER_CONTEXT_COMPARE,
                          now + WAKE_INTERVAL_NS);
    firmware_wait_write64(timer + MMIX_VIRT_TIMER_CONTEXT_CONTROL,
                          MMIX_VIRT_TIMER_CONTROL_ENABLE |
                          MMIX_VIRT_TIMER_CONTROL_IRQ_ENABLE);
    firmware_wait_write64(intc, UINT64_C(1) << MMIX_VIRT_TIMER_IRQ_BASE);
    firmware_wait_write64(disk_enable, UINT64_C(1) << slot);
    b->avail.flags = 0;
    /* Publish notification enable before checking for a racing completion. */
    full_barrier();
    if (le16(b->used.idx) == idx) {
        firmware_wait_sleep();
    }

    b->avail.flags = le16(1);
    full_barrier();
    firmware_wait_write64(disk_enable, 0);
    firmware_wait_write64(intc, 0);
    firmware_wait_write64(timer + MMIX_VIRT_TIMER_CONTEXT_CONTROL, 0);
    firmware_wait_write64(timer + MMIX_VIRT_TIMER_CONTEXT_STATUS,
                          MMIX_VIRT_TIMER_STATUS_PENDING);
    firmware_wait_write64(timer + MMIX_VIRT_TIMER_CONTEXT_COMPARE, 0);
    pending = rd(b, INTERRUPT_STATUS);
    if (pending) {
        wr(b, INTERRUPT_ACK, pending);
    }
    firmware_wait_clear_rq();
}

static bool fail(FirmwareBlock *b, const char *message)
{
    b->error = message;
    b->active = false;
    return false;
}

static bool device_ready(FirmwareBlock *b, uint32_t required)
{
    uint32_t status = rd(b, STATUS);

    if (status & FAILED) {
        return fail(b, "block device failed");
    }
    if (status & NEEDS_RESET) {
        return fail(b, "block device needs reset");
    }
    if ((status & required) != required) {
        return fail(b, "block device lost ready status");
    }
    return true;
}

bool firmware_block_reset(FirmwareBlock *b)
{
    unsigned int polls = 0;
    bool expired = false;

    b->active = false;
    wr(b, STATUS, 0);
    while (rd(b, STATUS)) {
        if (expired) {
            return fail(b, "boot watchdog expired during block reset");
        }
        if (++polls == POLLS_PER_SAMPLE) {
            polls = 0;
            expired = firmware_watchdog_expired(b->watchdog);
        }
    }
    full_barrier();
    firmware_watchdog_progress(b->watchdog);
    return true;
}

static void queue_address(FirmwareBlock *b, unsigned int reg,
                          const volatile void *ptr)
{
    uint64_t addr = dma_address(ptr);

    wr(b, reg, addr);
    wr(b, reg + 4, addr >> 32);
}

static bool read_sector(void *opaque, uint64_t lba, uint8_t *out)
{
    FirmwareBlock *b = opaque;
    uint16_t idx = le16(b->avail.idx);
    unsigned int slot = idx % MMIX_DISK_QUEUE_SIZE;
    uint16_t next = idx + 1;
    unsigned int polls = 0;
    bool expired = false;

    if (!b->active) {
        return false;
    }
    b->last_lba = lba;
    b->request.sector = le64(lba);
    b->status = 0xff;
    b->avail.ring[slot] = 0;
    full_barrier();
    b->avail.idx = le16(next);
    full_barrier();
    wr(b, NOTIFY, 0);
    for (;;) {
        uint16_t used = le16(b->used.idx);

        if (used == idx) {
            if (expired) {
                return fail(b, "boot watchdog expired during block read");
            }
            if (++polls == READ_SPINS) {
                polls = 0;
                if (!device_ready(b, DRIVER_OK)) {
                    return false;
                }
                /* Recheck the queue after the last timer MMIO access. */
                expired = firmware_watchdog_expired(b->watchdog);
                if (!expired && le16(b->used.idx) == idx) {
                    wait_for_completion(b, idx);
                }
            }
            continue;
        }
        full_barrier();
        if (!device_ready(b, DRIVER_OK)) {
            return false;
        }
        if (used != next || b->used.ring[slot].id != 0) {
            return fail(b, "invalid block completion");
        }
        if (b->status != 0) {
            return fail(b, "block read error");
        }
        if (le32(b->used.ring[slot].len) != sizeof(b->data) + 1) {
            return fail(b, "short block read");
        }
        for (unsigned int j = 0; j < sizeof(b->data); j++) {
            out[j] = b->data[j];
        }
        firmware_watchdog_progress(b->watchdog);
        return true;
    }
}

bool firmware_block_open(FirmwareBlock *b, uint64_t base, FirmwareDisk *disk,
                         FirmwareWatchdog *watchdog)
{
    uint32_t features, gen, size;
    uint64_t sectors;

    b->base = base;
    b->watchdog = watchdog;
    if (!firmware_block_reset(b)) {
        return false;
    }
    memset(b, 0, sizeof(*b));
    b->base = base;
    b->watchdog = watchdog;
    wr(b, STATUS, ACK);
    wr(b, STATUS, ACK | DRIVER);
    wr(b, DEVICE_SEL, 1);
    if (!(rd(b, DEVICE_FEATURES) & 1)) {
        return fail(b, "missing VirtIO version 1 feature");
    }
    wr(b, DRIVER_SEL, 1);
    wr(b, DRIVER_FEATURES, 1);
    wr(b, DEVICE_SEL, 0);
    features = rd(b, DEVICE_FEATURES) & (F_RO | F_BLK_SIZE);
    wr(b, DRIVER_SEL, 0);
    wr(b, DRIVER_FEATURES, features);
    wr(b, STATUS, ACK | DRIVER | FEATURES_OK);
    if (!(rd(b, STATUS) & FEATURES_OK)) {
        return fail(b, "block features rejected");
    }
    for (;;) {
        gen = rd(b, GENERATION);
        sectors = rd(b, CAPACITY);
        sectors |= (uint64_t)rd(b, CAPACITY + 4) << 32;
        size = features & F_BLK_SIZE ? rd(b, BLOCK_SIZE) : 512;
        if (gen == rd(b, GENERATION)) {
            break;
        }
        if (!device_ready(b, FEATURES_OK)) {
            return false;
        }
        if (firmware_watchdog_expired(watchdog)) {
            return fail(b, "boot watchdog expired during block configuration");
        }
    }
    if (!sectors || size != MMIX_DISK_SECTOR_SIZE) {
        return fail(b, "unsupported block geometry");
    }
    wr(b, QUEUE_SEL, 0);
    if (rd(b, QUEUE_READY) || rd(b, QUEUE_MAX) < MMIX_DISK_QUEUE_SIZE) {
        return fail(b, "block queue unavailable");
    }
    wr(b, QUEUE_NUM, MMIX_DISK_QUEUE_SIZE);
    b->desc[0] = (FirmwareDescriptor) {
        le64(dma_address(&b->request)), le32(sizeof(b->request)),
        le16(DESC_NEXT), le16(1),
    };
    b->desc[1] = (FirmwareDescriptor) {
        le64(dma_address(b->data)), le32(sizeof(b->data)),
        le16(DESC_WRITE | DESC_NEXT), le16(2),
    };
    b->desc[2] = (FirmwareDescriptor) {
        le64(dma_address(&b->status)), le32(1), le16(DESC_WRITE), 0,
    };
    b->avail.flags = le16(1); /* Start each request with polling. */
    queue_address(b, DESC, b->desc);
    queue_address(b, AVAIL, &b->avail);
    queue_address(b, USED, &b->used);
    full_barrier();
    wr(b, QUEUE_READY, 1);
    wr(b, STATUS, ACK | DRIVER | FEATURES_OK | DRIVER_OK);
    if (!device_ready(b, DRIVER_OK)) {
        return false;
    }
    firmware_watchdog_progress(watchdog);
    b->active = true;
    *disk = (FirmwareDisk) { read_sector, b, 0, sectors };
    return true;
}
