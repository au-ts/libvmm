/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <microkit.h>
#include <libvmm/libvmm.h>
#include <libvmm/util/atomic.h>
#include <libvmm/arch/x86_64/apic.h>
#include <libvmm/arch/x86_64/cpuid.h>
#include <libvmm/arch/x86_64/fault.h>
#include <libvmm/arch/x86_64/guest_local.h>
#include <libvmm/arch/x86_64/guest_shared.h>
#include <libvmm/arch/x86_64/msr.h>
#include <libvmm/arch/x86_64/vmcs.h>

#include <sel4/arch/vmenter.h>

extern guest_t *guest;
guest_local_t guest_local;

bool guest_local_init(arch_guest_local_init_t init_args)
{
    guest_local.index = init_args.index;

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

    /* Initialise guest time library */
    if (!initialise_guest_time()) {
        LOG_VMM_ERR("failed to initialise guest time keeper.\n");
        return false;
    }

    /* Initialise the virtual Local APIC */
    if (!virq_local_init(init_args.apicv_hva)) {
        LOG_VMM_ERR("Failed to initialise virtual local IRQ controller\n");
        return false;
    }

    return true;
}

void guest_local_notified_handle(microkit_channel ch)
{
    for (int i = 0; i < 4; i++) {
        uint64_t pending = ATOMIC_EXCHANGE_N(&guest_shared_get_current_local()->irr[i], 0, __ATOMIC_ACQ_REL);
        unsigned int idx = i * 64;
        do {
            if (pending & 1) {
                lapic_inject_irq(idx);
            }
            pending >>= 1;
            idx++;
        } while (pending != 0);
    }

    size_t client = ch - guest->shared.ch_base;
    if (client == 0) {
        fault_handle_notify();
    }
}

bool guest_local_paging_on(void)
{
    return microkit_vcpu_x86_read_vmcs(0, VMX_GUEST_CR0) & BIT(31);
}

bool guest_local_in_64_bits(void)
{
    return guest_local_paging_on() && (microkit_vcpu_x86_read_vmcs(0, VMX_GUEST_EFER) & BIT(10));
}

bool guest_local_start_long_mode(uint64_t kernel_rip, uint64_t cr3, uint64_t gdt_gpa, uint64_t gdt_limit,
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

bool guest_local_start_reset_state(void)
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
