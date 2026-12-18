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

/*
 * As this is just an example, for simplicity we just make the size of the
 * guest's "RAM" the same for all platforms. For just booting Linux with a
 * simple user-space, 0x10000000 bytes (256MB) is plenty.
 */
#define GUEST_RAM_SIZE 0x10000000

#if defined(BOARD_x86_64_generic_vtx)
#define GUEST_RAM_START_GPA LOW_RAM_START_GPA
#else
#error Need to define guest kernel image, DTB and GIC addresses
#endif

/* For simplicity we just enforce the serial IRQ channel number to be the same
 * across platforms. */
#define SERIAL_IRQ_CH 1

#define IO_VMM_CH 2
#define LOCAL_VMM_CH 3
#define TIMER_CH_BASE 4

#if defined(BOARD_x86_64_generic_vtx)
#define COM1_IOAPIC_CHIP 0
#define COM1_IOAPIC_PIN 4
#else
#error Need to define serial interrupt
#endif

/* Data from Acacia. */
__attribute__((__section__(".vmm_config"))) vmm_config_t vmm_config;
__attribute__((__section__(".timer_client_config"))) timer_client_config_t timer_config;

uintptr_t guest_vaddr;

void init(void)
{
    /* Initialise the VMM, the VCPU(s), and start the guest */
    LOG_VMM("starting \"%s\"\n", microkit_name);

    assert(vmm_config_check_magic(&vmm_config));
    assert(timer_config_check_magic(&timer_config));

    arch_guest_init_t args = { 0 };
    if (!vmm_config_fill_guest_init(&vmm_config, &args)) {
        LOG_VMM_ERR("Invalid VMM config\n");
        return;
    }

    args.guest_vaddr = (guest_t *)guest_vaddr;
    args.pci_init.mmio_aperature_size = 0; /* Disable the virtual PCI bus */
    args.num_vcpus = vmm_config.num_vcpus;
    args.ch_base = IO_VMM_CH;
    args.timer_ch = timer_config.driver_id;

    if (!guest_init(args)) {
        LOG_VMM_ERR("Failed to initialise guest\n");
        return;
    }

    /* Pass through serial IRQs */
    microkit_irq_ack(SERIAL_IRQ_CH);
    if (!virq_register_passthrough(X86_IOAPIC_IRQ_ROUTE(COM1_IOAPIC_CHIP, COM1_IOAPIC_PIN), SERIAL_IRQ_CH)) {
        LOG_VMM_ERR("Failed to passthrough COM1 IRQ\n");
        return;
    }

    /* Start the bootstrap processor */
    microkit_notify(LOCAL_VMM_CH);
}

void notified(microkit_channel ch)
{
    if (ch == timer_config.driver_id) {
        hpet_handle_timer_ntfn();
        return;
    }

    switch (ch) {
    case SERIAL_IRQ_CH: {
        bool success = virq_handle_passthrough(ch);
        if (!success) {
            LOG_VMM_ERR("Serial IRQ dropped\n");
        }
        break;
    }
    case LOCAL_VMM_CH: {
        guest_io_notified_handle(ch);
        break;
    }
    default:
        printf("Unexpected channel, ch: 0x%x\n", ch);
    }
}
