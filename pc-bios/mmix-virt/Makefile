# MMIX virt firmware maintainer build
#
# SPDX-License-Identifier: GPL-2.0-or-later

BUILD_DIR ?= build
CLANG ?= clang
LD_LLD ?= ld.lld
LLVM_OBJCOPY ?= llvm-objcopy
HOST_CC ?= cc
QEMU ?= qemu-system-mmix

TARGET = $(BUILD_DIR)/mmix-virt.bin
ELF = $(BUILD_DIR)/mmix-virt.elf
OBJECTS = $(BUILD_DIR)/start.o $(BUILD_DIR)/main.o \
	$(BUILD_DIR)/fw-cfg.o $(BUILD_DIR)/fdt.o $(BUILD_DIR)/elf.o \
	$(BUILD_DIR)/boot.o $(BUILD_DIR)/boot-disk.o $(BUILD_DIR)/virtio-disk.o \
	$(BUILD_DIR)/gpt.o $(BUILD_DIR)/fat32.o $(BUILD_DIR)/runtime.o
CHECKED_IN_IMAGE = ../mmix-virt.bin
DISCOVERY_TEST = $(BUILD_DIR)/test-discovery
ELF_TEST = $(BUILD_DIR)/test-elf
DISK_TEST = $(BUILD_DIR)/test-disk
BLOCK_TEST = $(BUILD_DIR)/test-virtio-disk
GPT_TEST = $(BUILD_DIR)/test-gpt
FAT_TEST = $(BUILD_DIR)/test-fat32

COMMON_FLAGS = --target=mmix-unknown-elf -ffreestanding -fno-builtin \
	-fno-stack-protector -fno-pic
CFLAGS = $(COMMON_FLAGS) -I../.. -O2 -Wall -Wextra -Werror
ASFLAGS = $(COMMON_FLAGS)
HOST_CFLAGS = -std=c11 -O2 -Wall -Wextra -Werror -DMMIX_FIRMWARE_TEST -I. -I../..

.PHONY: all check check-block-guest clean update

all: $(TARGET)

$(BUILD_DIR):
	mkdir -p $@

$(BUILD_DIR)/start.o: start.S | $(BUILD_DIR)
	$(CLANG) $(ASFLAGS) -c -o $@ $<

$(BUILD_DIR)/%.o: %.c firmware.h | $(BUILD_DIR)
	$(CLANG) $(CFLAGS) -c -o $@ $<

$(ELF): $(OBJECTS) mmix-virt.ld
	$(LD_LLD) -nostdlib -static -T mmix-virt.ld -Map=$(BUILD_DIR)/mmix-virt.map -o $@ $(OBJECTS)

$(BUILD_DIR)/boot.o: ../../hw/mmix/virt.h
$(BUILD_DIR)/virtio-disk.o: ../../hw/mmix/virt.h virtio-disk.h watchdog.h disk.h
$(BUILD_DIR)/test-virtio-guest.o: tests/test-virtio-guest.c firmware.h virtio-disk.h watchdog.h disk.h | $(BUILD_DIR)
	$(CLANG) $(CFLAGS) -I. -c -o $@ $<
$(BUILD_DIR)/gpt.o: gpt.h disk.h
$(BUILD_DIR)/main.o: gpt.h fat32.h virtio-disk.h watchdog.h disk.h
$(BUILD_DIR)/fat32.o: fat32.h disk.h

$(BUILD_DIR)/test-virtio-guest.elf: $(filter-out $(BUILD_DIR)/main.o,$(OBJECTS)) $(BUILD_DIR)/test-virtio-guest.o mmix-virt.ld
	$(LD_LLD) -nostdlib -static -T mmix-virt.ld -o $@ $(filter %.o,$^)

$(BUILD_DIR)/test-virtio-guest.bin: $(BUILD_DIR)/test-virtio-guest.elf
	$(LLVM_OBJCOPY) -O binary $< $@

check-block-guest: $(BUILD_DIR)/test-virtio-guest.bin
	python3 tests/test-block-probe.py $(QEMU) $<

$(TARGET): $(ELF)
	$(LLVM_OBJCOPY) -O binary $< $@

$(DISCOVERY_TEST): tests/test-discovery.c fw-cfg.c fdt.c boot-disk.c firmware.h | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(filter %.c,$^)

$(ELF_TEST): tests/test-elf.c elf.c fat32.c firmware.h fat32.h disk.h | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(filter %.c,$^)

$(DISK_TEST): tests/test-disk.c disk.h firmware.h | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $<

$(BLOCK_TEST): ../../hw/mmix/virt.h tests/test-virtio-disk.c virtio-disk.c virtio-disk.h watchdog.h disk.h firmware.h | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(filter %.c,$^)

$(GPT_TEST): tests/test-gpt.c gpt.c gpt.h disk.h firmware.h | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(filter %.c,$^)

$(FAT_TEST): tests/test-fat32.c fat32.c fat32.h disk.h firmware.h | $(BUILD_DIR)
	$(HOST_CC) $(HOST_CFLAGS) -o $@ $(filter %.c,$^)

check: $(TARGET) $(DISCOVERY_TEST) $(ELF_TEST) $(DISK_TEST) $(BLOCK_TEST) $(GPT_TEST) $(FAT_TEST)
	cmp $(TARGET) $(CHECKED_IN_IMAGE)
	$(DISCOVERY_TEST)
	$(ELF_TEST)
	$(DISK_TEST)
	$(BLOCK_TEST)
	python3 tests/test-gpt.py $(GPT_TEST)
	$(FAT_TEST)

update: $(TARGET)
	install -m 0644 $(TARGET) $(CHECKED_IN_IMAGE)

clean:
	rm -rf $(BUILD_DIR)
