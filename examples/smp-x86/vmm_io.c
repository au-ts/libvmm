/*
 * Copyright 2023, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <microkit.h>
#include <sddf/util/fence.h>
#include <sddf/timer/config.h>
#include <libvmm/libvmm.h>
#include <libvmm/config.h>
#include <libvmm/arch/x86_64/guest_io.h>
#include <libvmm/arch/x86_64/hpet.h>

#include "vmm.h"

/*
 * As this is just an example, for simplicity we just make the size of the
 * guest's "RAM" the same for all platforms. For just booting Linux with a
 * simple user-space, 0x10000000 bytes (256MB) is plenty.
 */
#define GUEST_RAM_SIZE 0x10000000

#if defined(BOARD_x86_64_generic_vtx)
#define GUEST_RAM_START_GPA LOW_RAM_START_GPA
#define GUEST_CMDLINE_HW "earlyprintk=serial,0x3f8,115200 debug console=ttyS0,115200 earlycon=serial,0x3f8,115200 loglevel=8"
#define GUEST_CMDLINE_QEMU "earlyprintk=serial,0x3f8,115200 debug console=ttyS0,115200 earlycon=serial,0x3f8,115200 loglevel=8 tsc=nowatchdog"
#else
#error Need to define guest kernel image, DTB and GIC addresses
#endif

#if defined(BOARD_x86_64_generic_vtx)
#define COM1_IOAPIC_CHIP 0
#define COM1_IOAPIC_PIN 4
#else
#error Need to define serial interrupt
#endif

/* Data from Acacia. */
__attribute__((__section__(".vmm_config"))) vmm_config_t vmm_config;
__attribute__((__section__(".timer_client_config"))) timer_client_config_t timer_config;

/* Data for the guest's kernel image. */
extern char _guest_kernel_image[];
extern char _guest_kernel_image_end[];
/* Data for the initial RAM disk to be passed to the kernel. */
extern char _guest_initrd_image[];
extern char _guest_initrd_image_end[];

/* Data for the guest's ACPI Differentiated System Description Table (DSDT). */
extern char _guest_dsdt_aml[];
extern char _guest_dsdt_aml_end[];

uintptr_t bsp_handoff_vaddr;

void init(void)
{
    /* Initialise the VMM, the VCPU(s), and start the guest */
    LOG_VMM("starting \"%s\"\n", microkit_name);

    assert(vmm_config_check_magic(&vmm_config));
    assert(timer_config_check_magic(&timer_config));

    /* Place all the binaries in the right locations before starting the guest */
    size_t kernel_size = _guest_kernel_image_end - _guest_kernel_image;
    size_t initrd_size = _guest_initrd_image_end - _guest_initrd_image;

    if (!kernel_size) {
        LOG_VMM_ERR("Kernel image is empty\n");
        return;
    }
    if (!initrd_size) {
        LOG_VMM_ERR("Initial ramdisk image is empty\n");
        return;
    }

    size_t dsdt_aml_size = _guest_dsdt_aml_end - _guest_dsdt_aml;

    if (!dsdt_aml_size) {
        LOG_VMM_ERR("DSDT AML image is empty\n");
        return;
    }

    arch_guest_init_t args = { 0 };
    if (!vmm_config_fill_guest_init(&vmm_config, &args)) {
        LOG_VMM_ERR("Invalid VMM config\n");
        return;
    }

    args.timer_ch = timer_config.driver_id;

    if (!guest_init(args)) {
        LOG_VMM_ERR("Failed to initialise guest\n");
        return;
    }

    seL4_VCPUContext initial_regs;
    linux_x86_setup_ret_t linux_setup;
    char *cmdline;
    /* Reading a TSC does not cause a VM Exit, but the HPET does. On QEMU, the nested virtualisation overhead
     * is too high, leading to Linux's watchdog timer complaining:
     * [    3.568257] clocksource: Watchdog hpet read timed out. Readout sequence took: 57800ns
     * [    4.064535] clocksource: Watchdog hpet read timed out. Readout sequence took: 62000ns
     * [    9.064695] watchdog_print_freq_timeout: 7 callbacks suppressed
     * [    9.066802] clocksource: Watchdog hpet read timed out. Readout sequence took: 217500ns
     * [    9.568591] clocksource: Watchdog hpet read timed out. Readout sequence took: 72900ns
     *
     * So lets turn off the TSC watchdog if the VMM detects that it is running on QEMU. This is sound because
     * the virtual HPET time is derived from the TSC, and this problem doesn't manifest on hardware.
     */
    if (hypervisor_present()) {
        cmdline = GUEST_CMDLINE_QEMU;
    } else {
        cmdline = GUEST_CMDLINE_HW;
    }

    if (!linux_setup_images((uintptr_t)_guest_kernel_image, kernel_size, (uintptr_t)_guest_initrd_image, initrd_size,
                            _guest_dsdt_aml, dsdt_aml_size, cmdline, &initial_regs, &linux_setup)) {
        LOG_VMM_ERR("Failed to initialise guest images\n");
        return;
    }

    /* Pass through serial IRQs */
    vmm_config_irq_t serial = vmm_config.irqs[0];
    microkit_irq_ack(serial.id);
    if (!virq_register_passthrough(X86_IOAPIC_IRQ_ROUTE(COM1_IOAPIC_CHIP, COM1_IOAPIC_PIN), serial.id)) {
        LOG_VMM_ERR("Failed to passthrough COM1 IRQ\n");
        return;
    }

    *(bsp_handoff_t *)bsp_handoff_vaddr = (struct bsp_handoff) {
        .initial_regs = initial_regs,
        .linux_setup = linux_setup,
    };

    /* Start the bootstrap processor */
    microkit_notify(vmm_config.ch_base + 1);
}

void notified(microkit_channel ch)
{
    if (ch >= vmm_config.ch_base && ch <= vmm_config.ch_base + vmm_config.num_vcpus) {
        guest_io_notified_handle(ch);
        return;
    }
    if (ch == timer_config.driver_id) {
        hpet_handle_timer_ntfn();
        return;
    }
    if (ch == vmm_config.irqs[0].id) {
        bool success = virq_handle_passthrough(ch);
        if (!success) {
            LOG_VMM_ERR("Serial IRQ dropped\n");
        }
        return;
    }

    switch (ch) {
    default:
        printf("Unexpected channel, ch: 0x%x\n", ch);
    }
}
