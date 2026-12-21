#
# Copyright 2024, UNSW
#
# SPDX-License-Identifier: BSD-2-Clause
#

MICROKIT_TOOL ?= $(MICROKIT_SDK)/bin/microkit

TOOLCHAIN ?= clang
PYTHON ?= python3

BOARD_DIR := $(MICROKIT_SDK)/board/$(MICROKIT_BOARD)/$(MICROKIT_CONFIG)
ARCH := ${shell grep 'CONFIG_SEL4_ARCH  ' $(BOARD_DIR)/include/kernel/gen_config.h | cut -d' ' -f4}
SYSTEM_DIR := $(EXAMPLE_DIR)/board/$(MICROKIT_BOARD)

METAPROGRAM := $(EXAMPLE_DIR)/meta.py

SDDF_CUSTOM_LIBC := 1

SUPPORTED_BOARDS := x86_64_generic_vtx

SYSTEM_FILE := smp.system
IMAGE_FILE := loader.img
REPORT_FILE := report.txt

vpath %.c $(LIBVMM) $(EXAMPLE_DIR)

IMAGES := vmm_local.elf vmm_io.elf

ifeq ($(ARCH),aarch64)
	LINUX ?= 8b1d3a8587c60428c79d3e1981e7b6a7c653e1f8-linux
	INITRD ?= e800d52939b73281670df8598cb9c616dfd44f10-rootfs.cpio.gz
	ARCH_FLAGS := -target aarch64-none-elf -mstrict-align

	QEMU := qemu-system-aarch64
	QEMU_ARCH_ARGS := -machine virt,virtualization=on -cpu cortex-a53 -device loader,file=$(IMAGE_FILE),addr=0x70000000,cpu-num=0
else ifeq ($(ARCH),x86_64)
	LINUX ?= ad68a1c839149465454d059b32fb2a3593404268-linux
	INITRD ?= a0b53ecb5c7d68a1c89b843d3ad07508ba9af9a3-rootfs.cpio.gz

# -march=x86-64-v2 so that we get extra optimisations without AVX, since seL4 doesnt't enable it by default
	ARCH_FLAGS := -target x86_64-unknown-elf -march=x86-64-v2
	IMAGES += timer_driver.elf

	QEMU := qemu-system-x86_64
	QEMU_ARCH_ARGS := -accel kvm -cpu host,+fsgsbase,+pdpe1gb,+xsaveopt,+xsave,+vmx,+vme -kernel sel4_32.elf -initrd $(IMAGE_FILE)
else
$(error Unsupported ARCH given)
endif

CFLAGS := \
	  -ffreestanding \
	  -g3 -O3 -Wall \
	  -Wno-unused-function \
	  -DBOARD_$(MICROKIT_BOARD) \
	  -I$(BOARD_DIR)/include \
	  -I$(LIBVMM)/include \
	  -I$(SDDF)/include \
	  -I$(SDDF)/include/sddf/util/custom_libc \
	  -I$(SDDF)/include/microkit \
	  -MD \
	  -MP \
	  $(ARCH_FLAGS)

LIBS := libsddf_util_debug.a

CHECK_FLAGS_BOARD_MD5 := .libvmm_board_cflags-$(shell echo -- $(CFLAGS) $(BOARD) $(MICROKIT_CONFIG) | shasum | sed 's/ *-//')

$(CHECK_FLAGS_BOARD_MD5):
	-rm -f .libvmm_board_cflags-*
	touch $@

vmm_local.elf: vmm_local.o images.o libvmm.a
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

vmm_io.elf: vmm_io.o images.o libvmm.a
	$(LD) $(LDFLAGS) $^ $(LIBS) -o $@

all: loader.img

-include vmm.d

$(IMAGES): libvmm.a libsddf_util_debug.a

$(SYSTEM_FILE): $(METAPROGRAM) $(IMAGES)
	PYTHONPATH=$(SDDF):$(LIBVMM):$$PYTHONPATH $(PYTHON) $(METAPROGRAM) --sddf $(SDDF) --board $(MICROKIT_BOARD) --output . --sdf $(SYSTEM_FILE)
	$(OBJCOPY) --update-section .device_resources=timer_driver_device_resources.data timer_driver.elf
	$(OBJCOPY) --update-section .vmm_config=vmm_io_vmm_config.data vmm_io.elf
	$(OBJCOPY) --update-section .timer_client_config=vmm_io_timer_client_config.data vmm_io.elf
	$(OBJCOPY) --update-section .vmm_config=vmm_local_vmm_config.data vmm_local.elf
	$(OBJCOPY) --update-section .vmm_local_config=vmm_local_vmm_local_config.data vmm_local.elf

$(IMAGE_FILE) $(REPORT_FILE): $(IMAGES) $(SYSTEM_FILE)
	$(MICROKIT_TOOL) $(SYSTEM_FILE) --search-path $(BUILD_DIR) --board $(MICROKIT_BOARD) \
		--config $(MICROKIT_CONFIG) -o $(IMAGE_FILE) -r $(REPORT_FILE)

${LINUX}:
	curl -L https://trustworthy.systems/Downloads/libvmm/images/${LINUX}.tar.gz -o $@.tar.gz
	mkdir -p linux_download_dir
	tar -xf $@.tar.gz -C linux_download_dir
ifeq ($(ARCH),aarch64)
	cp linux_download_dir/${LINUX}/Image ${LINUX}
else ifeq ($(ARCH),x86_64)
	cp linux_download_dir/${LINUX}/bzImage ${LINUX}
endif

${INITRD}:
	curl -L https://trustworthy.systems/Downloads/libvmm/images/${INITRD}.tar.gz -o $@.tar.gz
	mkdir -p initrd_download_dir
	tar xf $@.tar.gz -C initrd_download_dir
	cp initrd_download_dir/${INITRD}/rootfs.cpio.gz ${INITRD}

vm.dts: $(SYSTEM_DIR)/linux.dts $(SYSTEM_DIR)/overlay.dts
	$(LIBVMM)/tools/dtscat $^ > $@

vm.dtb: vm.dts
	$(DTC) -q -I dts -O dtb $< > $@

vm_dsdt.aml: $(SYSTEM_DIR)/smp_dsdt.dsl
	$(IASL) -p $@ $^

vmm_local.o: $(EXAMPLE_DIR)/vmm_local.c $(CHECK_FLAGS_BOARD_MD5)
	$(CC) $(CFLAGS) -c -o $@ $<

vmm_io.o: $(EXAMPLE_DIR)/vmm_io.c $(CHECK_FLAGS_BOARD_MD5)
	$(CC) $(CFLAGS) -c -o $@ $<

ifeq ($(ARCH),x86_64)
images.o: $(LIBVMM)/tools/package_guest_images.S $(LINUX) $(INITRD) vm_dsdt.aml
	$(CC) -c -g3 -x assembler-with-cpp \
					-DGUEST_KERNEL_IMAGE_PATH=\"${LINUX}\" \
					-DGUEST_INITRD_IMAGE_PATH=\"${INITRD}\" \
					-DGUEST_DSDT_AML_PATH=\"vm_dsdt.aml\" \
					$(ARCH_FLAGS) \
					$(LIBVMM)/tools/package_guest_images.S -o $@
else
images.o: $(LIBVMM)/tools/package_guest_images.S $(LINUX) $(INITRD) vm.dtb
	$(CC) -c -g3 -x assembler-with-cpp \
					-DGUEST_KERNEL_IMAGE_PATH=\"${LINUX}\" \
					-DGUEST_DTB_IMAGE_PATH=\"vm.dtb\" \
					-DGUEST_INITRD_IMAGE_PATH=\"${INITRD}\" \
					$(ARCH_FLAGS) \
					$(LIBVMM)/tools/package_guest_images.S -o $@
endif

include $(LIBVMM)/vmm.mk

qemu: $(IMAGE_FILE)
	if ! command -v $(QEMU) > /dev/null 2>&1; then echo "Could not find dependency: $(QEMU)"; exit 1; fi
	$(QEMU) $(QEMU_ARCH_ARGS) \
			-nographic

clean::
	$(RM) -f *.elf .depend* $
	find . -name \*.[do] |xargs --no-run-if-empty rm

clobber:: clean
	rm -f *.a
	rm -f $(IMAGE_FILE) $(REPORT_FILE)
