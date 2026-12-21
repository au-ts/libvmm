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

#include "vmm.h"

/* Data from Acacia. */
__attribute__((__section__(".vmm_config"))) vmm_config_t vmm_config;
__attribute__((__section__(".vmm_local_config"))) vmm_local_config_t vmm_local_config;

uintptr_t bsp_handoff_vaddr;

bool started;

void init(void)
{
    LOG_VMM("starting \"%s\"\n", microkit_name);

    started = false;
}

static void init_local()
{
    /* Initialise the VMM, the VCPU(s), and start the guest */
    LOG_VMM("booting \"%s\"\n", microkit_name);

    arch_guest_local_init_t args = { 0 };
    if (!vmm_config_fill_guest_local_init(&vmm_local_config, &args)) {
        LOG_VMM_ERR("Invalid VMM config\n");
        return;
    }

    if (!guest_local_init(args)) {
        LOG_VMM_ERR("Failed to initialise guest VCPU\n");
        return;
    }

    /* Pass through COM1 serial port */
    vmm_config_ioport_t serial = vmm_local_config.ioports[0];
    microkit_vcpu_x86_enable_ioport(GUEST_BOOT_VCPU_ID, serial.id, serial.addr, serial.size);

    bsp_handoff_t *bsp_handoff = (bsp_handoff_t *)bsp_handoff_vaddr;
    guest_local_start_long_mode(bsp_handoff->linux_setup.kernel_entry_gpa, bsp_handoff->linux_setup.pml4_gpa,
                                bsp_handoff->linux_setup.gdt_gpa, bsp_handoff->linux_setup.gdt_limit,
                                &bsp_handoff->initial_regs);
}

void notified(microkit_channel ch)
{
    if (ch >= vmm_config.ch_base && ch <= vmm_config.ch_base + vmm_config.num_vcpus) {
        if (!started) {
            init_local();
            started = true;
            return;
        }

        guest_local_notified_handle(ch);
        return;
    }

    switch (ch) {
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
