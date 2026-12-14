/*
 * MMIX virt firmware internal interfaces
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#ifndef MMIX_VIRT_FIRMWARE_H
#define MMIX_VIRT_FIRMWARE_H

typedef _Bool bool;
typedef unsigned char uint8_t;
typedef unsigned short uint16_t;
typedef unsigned int uint32_t;
typedef unsigned long long uint64_t;

#define false 0
#define true 1

#define UINT64_C(value) value##ULL
#define MMIX_DIRECT_ALIAS(address) (UINT64_C(0x8000000000000000) | (address))

#define MMIX_MAX_CPUS 64
#define MMIX_MAX_RESERVED_RANGES 128
#define MMIX_RAM_ALIGNMENT UINT64_C(0x2000)
#define MMIX_FIRMWARE_SHARED_BASE UINT64_C(0x8000)
#define MMIX_FIRMWARE_SHARED_SIZE UINT64_C(0x2000)

typedef struct FirmwareFile {
    uint32_t size;
    uint16_t selector;
    bool present;
    /* NULL for a fw_cfg selector. */
    bool (*read)(void *opaque, uint32_t offset, uint8_t *buf, uint32_t size,
                 const char **error);
    void *opaque;
} FirmwareFile;

#define MMIX_MAX_LOAD_SEGMENTS 64
typedef struct ELFSegment {
    uint64_t offset;
    uint64_t virtual_address;
    uint64_t physical_address;
    uint64_t file_size;
    uint64_t memory_size;
} ELFSegment;

typedef struct FirmwareRange {
    uint64_t base;
    uint64_t size;
} FirmwareRange;

#define MMIX_MAX_VIRTIO_TRANSPORTS 32

typedef struct FirmwareTransport {
    uint64_t base;
    char path[sizeof("/soc/") + 63];
} FirmwareTransport;

typedef struct FirmwareBootInputs {
    FirmwareFile fdt;
    FirmwareFile bootorder;
    FirmwareTransport transports[MMIX_MAX_VIRTIO_TRANSPORTS];
    uint32_t transport_count;
    FirmwareFile kernel;
    const char *bootpath; /* Selected FDT transport path, for disk boot only. */
    FirmwareFile initrd;
    FirmwareFile command_line;
    FirmwareRange ram;
    FirmwareRange reserved[MMIX_MAX_RESERVED_RANGES];
    uint64_t kernel_entry;
    ELFSegment segments[MMIX_MAX_LOAD_SEGMENTS];
    unsigned int segment_count;
    uint32_t fdt_struct;
    uint32_t fdt_struct_size;
    uint32_t fdt_strings;
    uint32_t fdt_strings_size;
    uint32_t fdt_reservations;
    uint32_t fdt_reservation_count;
    uint32_t fdt_bootargs_property;
    uint32_t fdt_bootargs_property_size;
    uint32_t fdt_bootargs_name;
    uint32_t fdt_chosen_end;
    uint32_t reserved_count;
    uint16_t cpu_count;
} FirmwareBootInputs;

typedef struct FirmwareBootPlan {
    FirmwareRange shared;
    FirmwareRange initrd;
    FirmwareRange fdt;
    uint64_t entry;
} FirmwareBootPlan;

_Static_assert(sizeof(uint8_t) == 1, "unexpected MMIX byte size");
_Static_assert(sizeof(uint16_t) == 2, "unexpected MMIX wyde size");
_Static_assert(sizeof(uint32_t) == 4, "unexpected MMIX tetra size");
_Static_assert(sizeof(uint64_t) == 8, "unexpected MMIX octa size");

bool firmware_discover_boot_inputs(FirmwareBootInputs *inputs,
                                   const char **error);
bool firmware_validate_fdt(FirmwareBootInputs *inputs, const char **error);
const FirmwareTransport *firmware_select_boot_disk(const FirmwareBootInputs *in,
                                                   const char **error);
uint32_t firmware_virtio_read32(uint64_t address);
bool firmware_preflight_elf(FirmwareBootInputs *inputs, const char **error);
bool firmware_elf_ownership_overlap(const FirmwareBootInputs *inputs,
                                    uint64_t base, uint64_t size,
                                    uint64_t *collision_base);
bool firmware_commit_elf(const FirmwareBootInputs *inputs, const char **error);
bool firmware_load_elf(FirmwareBootInputs *inputs, const char **error);
bool firmware_prepare_boot(FirmwareBootInputs *inputs,
                           FirmwareBootPlan *plan, const char **error);
bool firmware_commit_boot_data(const FirmwareBootInputs *inputs,
                               const FirmwareBootPlan *plan, const char **error);
void firmware_release_cpus(const FirmwareBootInputs *inputs,
                           const FirmwareBootPlan *plan) __attribute__((noreturn));
void firmware_enter_kernel(uint64_t cpu_id, uint64_t fdt,
                           uint64_t entry) __attribute__((noreturn));
void firmware_fw_cfg_select(uint16_t selector);
uint8_t firmware_fw_cfg_read8(void);
void firmware_physical_write8(uint64_t address, uint8_t value);
uint8_t firmware_physical_read8(uint64_t address);
void *memset(void *destination, int value, unsigned long size);

#endif
