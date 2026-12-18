/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <microkit.h>
#include <libvmm/libvmm.h>
#include <libvmm/guest.h>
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
#include <libvmm/arch/x86_64/hpet.h>
#include <libvmm/arch/x86_64/acpi.h>
#include <libvmm/arch/x86_64/guest_shared.h>
#include <libvmm/arch/x86_64/guest_io.h>
#include <sel4/arch/vmenter.h>

/* Global state for managing the guest. */
guest_t *guest;

bool guest_init(arch_guest_init_t init_args)
{
    guest = init_args.guest_vaddr;

    if (init_args.num_vcpus == 0) {
        LOG_VMM_ERR("Guest must have more than one VCPUs\n");
        return false;
    }
    size_t max_vcpus = MIN(GUEST_MAX_NUM_VCPUS, MAX_APIC);
    if (init_args.num_vcpus > max_vcpus) {
        LOG_VMM_ERR("number of guest VCPUs (%lu) is more than maximum (%lu)\n", init_args.num_vcpus, max_vcpus);
        return false;
    }
    guest->num_vcpus = init_args.num_vcpus;

    guest_shared_init(init_args.ch_base);
    guest_io_init();

    if (init_args.host_tsc_hz == 0) {
        LOG_VMM_ERR("Host TSC frequency must be given\n");
        return false;
    }
    guest->host_tsc_hz = init_args.host_tsc_hz;

    guest->timer_ch = init_args.timer_ch;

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

    /* Initialise the virtual I/O APIC */
    if (!virq_io_init()) {
        LOG_VMM_ERR("Failed to initialise virtual IO IRQ controller\n");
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

    // @chino handle error

    /* Register fault handlers */
    fault_register_ept_exception_handler(IOAPIC_GPA, IOAPIC_SIZE, ioapic_fault_handle, NULL);
    fault_register_ept_exception_handler(HPET_GPA, HPET_SIZE, hpet_fault_handle, NULL);

    /* Register I/O Port handlers */
    pm_register_pio_handler();

    return true;
}

void guest_set(guest_t *guest_vaddr)
{
    guest = guest_vaddr;
}
