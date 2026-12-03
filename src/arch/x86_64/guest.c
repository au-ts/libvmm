/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <microkit.h>
#include <libvmm/libvmm.h>
#include <libvmm/guest.h>

#if defined(CONFIG_ARCH_X86_64)
#include <libvmm/arch/x86_64/apic.h>
#include <libvmm/arch/x86_64/cpuid.h>
#include <libvmm/arch/x86_64/fault.h>
#include <libvmm/arch/x86_64/msr.h>
#include <libvmm/arch/x86_64/vcpu.h>
#include <libvmm/arch/x86_64/vmcs.h>
#include <libvmm/arch/x86_64/linux.h>
#include <libvmm/arch/x86_64/fault.h>
#include <libvmm/arch/x86_64/i440fx.h>
#include <libvmm/arch/x86_64/cmos.h>
#include <sel4/arch/vmenter.h>
#endif

/* Global state for managing the guest. */
guest_t guest;

bool guest_init(arch_guest_init_t init_args)
{
    if (init_args.num_vcpus == 0) {
        LOG_VMM_ERR("Guest must have more than one VCPUs\n");
        return false;
    }
    size_t max_vcpus = MIN(GUEST_MAX_NUM_VCPUS, MAX_APIC);
    if (init_args.num_vcpus > max_vcpus) {
        LOG_VMM_ERR("number of guest VCPUs (%lu) is more than maximum (%lu)\n", init_args.num_vcpus, max_vcpus);
        return false;
    }
    guest.num_vcpus = init_args.num_vcpus;

    if (init_args.host_tsc_hz == 0) {
        LOG_VMM_ERR("Host TSC frequency must be given\n");
        return false;
    }
    guest.host_tsc_hz = init_args.host_tsc_hz;

    if (init_args.num_guest_ram_regions == 0) {
        LOG_VMM_ERR("number of guest RAM regions must be greater than zero\n");
        return false;
    }

    if (init_args.num_guest_ram_regions > GUEST_MAX_RAM_REGIONS) {
        LOG_VMM_ERR("number of guest RAM regions (%lu) is more than maximum (%d)\n", init_args.num_guest_ram_regions,
                    GUEST_MAX_RAM_REGIONS);
        return false;
    }

    for (int i = 0; i < init_args.num_guest_ram_regions; i++) {
        if (!guest_ram_add_region(init_args.guest_ram_regions[i])) {
            LOG_VMM_ERR("failed to bookkeep RAM region\n");
            return false;
        }
    }

    /* Initialise guest time library */
    if (!initialise_guest_time()) {
        LOG_VMM_ERR("failed to initialise guest time keeper.\n");
        return false;
    }

    /* Initialise CPUID */
    if (!initialise_cpuid()) {
        LOG_VMM_ERR("failed to initialise CPUID\n");
        return false;
    }

    /* Initialise MSRs */
    if (!initialise_msrs(init_args.bsp)) {
        LOG_VMM_ERR("failed to initialise MSRs\n");
        return false;
    }

    /* Initialise the virtual Local and I/O APICs */
    if (!virq_controller_init(init_args.apicv_hva)) {
        LOG_VMM_ERR("Failed to initialise virtual IRQ controllers\n");
        return false;
    }

    /* Initialise the CMOS */
    if (!initialise_cmos()) {
        LOG_VMM_ERR("Failed to register PIO handler for CMOS\n");
        return false;
    }

    /* Initialise PCI bus, x86 does not need ECAM for PCI. */
    if (init_args.pci_init.mmio_aperature_size) {
        if (!pci_bus_init(init_args.pci_init.ecam_gpa, init_args.pci_init.ecam_size,
                          init_args.pci_init.mmio_aperature_gpa, init_args.pci_init.mmio_aperature_size)) {
            LOG_VMM_ERR("Failed to initialise virtual PCI bus\n");
            return false;
        }

        if (!register_i440fx_on_pci_bus()) {
            LOG_VMM_ERR("Failed to register chipset on PCI bus\n");
            return false;
        }
    }

    return true;
}

bool guest_paging_on(void)
{
    return microkit_vcpu_x86_read_vmcs(0, VMX_GUEST_CR0) & BIT(31);
}

bool guest_in_64_bits(void)
{
    return guest_paging_on() && (microkit_vcpu_x86_read_vmcs(0, VMX_GUEST_EFER) & BIT(10));
}

bool guest_start_long_mode(uint64_t kernel_rip, uint64_t cr3, uint64_t gdt_gpa, uint64_t gdt_limit,
                           seL4_VCPUContext *initial_regs)
{
    if (!vcpu_set_up_long_mode(cr3, gdt_gpa, gdt_limit)) {
        LOG_VMM_ERR("Failed to set up virtual CPU\n");
        return false;
    }

    /* Write out the initial CPU registers. This is required when there is some sort
       of ABI between the guest software being booted and us acting as the "bootloader".
       For example, Linux expects the GPA of the "zero page" to be in RSI when the CPU
       is resumed. */
    microkit_vcpu_x86_write_regs(GUEST_BOOT_VCPU_ID, initial_regs);

    LOG_VMM("starting guest in long mode at 0x%lx\n", kernel_rip);
    microkit_vcpu_x86_write_vmcs(0, VMX_GUEST_RIP, kernel_rip);
    microkit_vcpu_x86_write_vmcs(0, VMX_CONTROL_PRIMARY_PROCESSOR_CONTROLS, VMCS_PPVC_DEFAULT);
    microkit_vcpu_x86_write_vmcs(0, VMX_CONTROL_ENTRY_INTERRUPTION_INFO, 0);
    microkit_vcpu_x86_on();
    return true;
}

bool guest_start_reset_state(void)
{
    if (!vcpu_set_up_reset_state()) {
        LOG_VMM_ERR("Failed to set up virtual CPU\n");
        return false;
    }

    LOG_VMM("starting guest in architecturally reset state at 0x%x\n", X86_RESET_IP);
    microkit_vcpu_x86_write_vmcs(0, VMX_GUEST_RIP, X86_RESET_IP);
    microkit_vcpu_x86_write_vmcs(0, VMX_CONTROL_PRIMARY_PROCESSOR_CONTROLS, VMCS_PPVC_DEFAULT);
    microkit_vcpu_x86_write_vmcs(0, VMX_CONTROL_ENTRY_INTERRUPTION_INFO, 0);
    microkit_vcpu_x86_on();
    return true;
}
