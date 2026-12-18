/*
 * Copyright 2023, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <microkit.h>
#include <libvmm/libvmm.h>
#include <libvmm/arch/x86_64/guest_local.h>

#if defined(BOARD_x86_64_generic_vtx)
#define GUEST_CMDLINE_HW "earlyprintk=serial,0x3f8,115200 debug console=ttyS0,115200 earlycon=serial,0x3f8,115200 loglevel=8"
#define GUEST_CMDLINE_QEMU "earlyprintk=serial,0x3f8,115200 debug console=ttyS0,115200 earlycon=serial,0x3f8,115200 loglevel=8 tsc=nowatchdog"
#else
#error Need to define guest kernel image, DTB and GIC addresses
#endif

#if defined(BOARD_x86_64_generic_vtx)
#define COM1_IO_PORT_ID 0
#define COM1_IO_PORT_ADDR 0x3F8
#define COM1_IO_PORT_SIZE 8
#else
#error Need to define serial interrupt
#endif

#define IO_VMM_CH 2
#define LOCAL_VMM_CH 3

/* Data for the guest's kernel image. */
extern char _guest_kernel_image[];
extern char _guest_kernel_image_end[];
/* Data for the initial RAM disk to be passed to the kernel. */
extern char _guest_initrd_image[];
extern char _guest_initrd_image_end[];

/* Data for the guest's ACPI Differentiated System Description Table (DSDT). */
extern char _guest_dsdt_aml[];
extern char _guest_dsdt_aml_end[];

uintptr_t guest_vaddr;

bool started;

void init(void)
{
    LOG_VMM("init \"%s\"\n", microkit_name);

    guest_set((guest_t *)guest_vaddr);
    started = false;
}

static void init_local()
{
    /* Initialise the VMM, the VCPU(s), and start the guest */
    LOG_VMM("starting \"%s\"\n", microkit_name);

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

    arch_guest_local_init_t local_args = {
        .bsp = true,
        .index = 0,
    };

    if (!guest_local_init(local_args)) {
        LOG_VMM_ERR("Failed to initialise guest VCPU\n");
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

    /* Pass through COM1 serial port */
    microkit_vcpu_x86_enable_ioport(GUEST_BOOT_VCPU_ID, COM1_IO_PORT_ID, COM1_IO_PORT_ADDR, COM1_IO_PORT_SIZE);

    guest_local_start_long_mode(linux_setup.kernel_entry_gpa, linux_setup.pml4_gpa, linux_setup.gdt_gpa,
                                linux_setup.gdt_limit, &initial_regs);
}

void notified(microkit_channel ch)
{
    switch (ch) {
    case IO_VMM_CH: {
        if (!started) {
            init_local();
            started = true;
            break;
        }

        guest_local_notified_handle(ch);
        break;
    }
    default:
        printf("Unexpected channel, ch: 0x%x\n", ch);
    }
}

/*
 * The primary purpose of the VMM after initialisation is to act as a fault-handler.
 * Whenever our guest causes an exception, it gets delivered to this entry point for
 * the VMM to handle.
 */
seL4_Bool fault(microkit_child child, microkit_msginfo msginfo, microkit_msginfo *reply_msginfo)
{
    /* We only have 1 vCPU per VMM */
    assert(child == 0);

    bool success = fault_handle(msginfo);
    if (success) {
        /* Now that we have handled the fault successfully, we reply to it so
         * that the guest can resume execution. */
        *reply_msginfo = microkit_msginfo_new(0, 0);
        return seL4_True;
    }

    return seL4_False;
}
