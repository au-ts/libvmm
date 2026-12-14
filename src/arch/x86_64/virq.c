
/*
 * Copyright 2025, UNSW
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <string.h>
#include <libvmm/util/util.h>
#include <sddf/util/util.h>
#include <libvmm/virq.h>
#include <libvmm/arch/x86_64/apic.h>
#include <libvmm/arch/x86_64/linux.h>

/* Documents referenced:
 * 1. Intel® 64 and IA-32 Architectures Software Developer’s Manual
 *    Combined Volumes: 1, 2A, 2B, 2C, 2D, 3A, 3B, 3C, 3D, and 4
 *    Order Number: 325462-080US June 2023
 * 2. Intel 82093AA I/O ADVANCED PROGRAMMABLE INTERRUPT CONTROLLER (IOAPIC)
 *    Order Number: 290566-001 May 1996
 */

uintptr_t guest_apicv_hva;
struct ioapic_regs ioapic_regs;

bool virq_local_init(uintptr_t apicv_hva)
{
    LOG_VMM("initialising LAPIC\n");

#if APIC_VIRT_LEVEL == APIC_VIRT_LEVEL_APICV
    if (!apicv_hva) {
        LOG_VMM_ERR("apicv_hva can't be NULL");
        return false;
    }

    guest_apicv_hva = apicv_hva;
#endif

    // [1] "12.4.8 Local APIC Version Register"
    // "For processors based on the Nehalem microarchitecture (which has 7 LVT entries) and onward, the value returned is 6."
    lapic_write_reg(REG_LAPIC_REV, (uint32_t)0x10 | (uint32_t)6 << 16);
    // [1] "Figure 12-23. Spurious-Interrupt Vector Register (SVR)"
    lapic_write_reg(REG_LAPIC_SVR, (uint32_t)0xff); // reset value
    // [1] "Figure 12-8. Local Vector Table (LVT)"
    // LVT Timer Register
    lapic_write_reg(REG_LAPIC_TIMER, 0x10000); // reset value, masked.
    // [1] "Figure 12-8. Local Vector Table (LVT)"
    // "Specifies interrupt delivery when an interrupt is signaled at the LINT0 pin"
    lapic_write_reg(REG_LAPIC_LVT_LINT0, 0x10000); // reset value
    lapic_write_reg(REG_LAPIC_LVT_LINT1, 0x10000); // reset value
    // [1] "Figure 12-14. Destination Format Register (DFR)"
    lapic_write_reg(REG_LAPIC_DFR, 0xffffffff); // reset value

    return true;
}

bool virq_io_init()
{
    LOG_VMM("initialising IRQ book-keeping structures\n");
    memset(&ioapic_regs, 0, sizeof(struct ioapic_regs));

    LOG_VMM("initialising I/O APIC\n");
    // [2] default value for the Intel 82093AA IOAPIC.
    // supports 0x17 indirection entries.
    ioapic_regs.ioapicver = 0x11 | (IOAPIC_LAST_INDIRECT_INDEX << 16);
    // Wire up all the IRQs
    for (int i = 0; i <= IOAPIC_LAST_INDIRECT_INDEX; i++) {
        // fixed intr deivery, all zero
        // destination mode, physical mode to apic 0, all zero
        // delivery status, all zero
        // Interrupt Input Pin Polarity, high active, all zero
        // edge triggered, all zero
        // interrupt mask bit 16, mask all irq:
        ioapic_regs.ioredtbl[i] |= BIT(16);

        ioapic_regs.virq_handle_map[i].valid = false;
        ioapic_regs.virq_handle_map[i].ch = IOAPIC_IRQ_HANDLE_NO_CH;
    }

    return true;
}

static bool irq_type_check(irq_routing_info_t irq_routing_info)
{
    if (irq_routing_info.type != IRQ_TYPE_X86_IOAPIC) {
        LOG_VMM_ERR("expected irq type %d for x86, but got %d", IRQ_TYPE_X86_IOAPIC, irq_routing_info.type);
        return false;
    }
    return true;
}

static bool irq_range_check(irq_routing_info_t irq_routing_info)
{
    uint8_t chip = IRQ_ROUTE_TO_X86_IOAPIC_CHIP(irq_routing_info);
    uint8_t pin = IRQ_ROUTE_TO_X86_IOAPIC_PIN(irq_routing_info);

    if (chip != 0) {
        LOG_VMM_ERR("Invalid I/O APIC chip number given '0x%x' for virtual I/O APIC #%d IRQ pin 0x%x\n", chip, chip,
                    pin);
        return false;
    }

    if (pin >= IOAPIC_NUM_PINS) {
        LOG_VMM_ERR("Invalid I/O APIC pin number given '0x%x' for virtual I/O APIC #%d IRQ pin 0x%x\n", pin, chip, pin);
        return false;
    }

    return true;
}

bool virq_inject(irq_routing_info_t irq_routing_info)
{
    if (!irq_type_check(irq_routing_info)) {
        return false;
    }

    int ioapic = IRQ_ROUTE_TO_X86_IOAPIC_CHIP(irq_routing_info);
    int pin = IRQ_ROUTE_TO_X86_IOAPIC_PIN(irq_routing_info);

    bool success = ioapic_assert_pin(ioapic, pin, true);
    ioapic_assert_pin(ioapic, pin, false); // simulate edge triggered.
    return success;
}

bool virq_set_level(irq_routing_info_t irq_routing_info, bool level)
{
    if (!irq_type_check(irq_routing_info)) {
        return false;
    }

    int ioapic = IRQ_ROUTE_TO_X86_IOAPIC_CHIP(irq_routing_info);
    int pin = IRQ_ROUTE_TO_X86_IOAPIC_PIN(irq_routing_info);
    return ioapic_assert_pin(ioapic, pin, level);
}

bool virq_register(irq_routing_info_t irq_routing_info, virq_ack_fn_t ack_fn, void *ack_data)
{
    if (!irq_type_check(irq_routing_info) || !irq_range_check(irq_routing_info)) {
        return false;
    }

    uint8_t chip = IRQ_ROUTE_TO_X86_IOAPIC_CHIP(irq_routing_info);
    uint8_t pin = IRQ_ROUTE_TO_X86_IOAPIC_PIN(irq_routing_info);
    if (ioapic_regs.virq_handle_map[pin].valid) {
        LOG_VMM_ERR("Pin %d is already registered on virtual I/O APIC %d\n", pin, chip);
        return false;
    }

    ioapic_regs.virq_handle_map[pin].valid = true;
    ioapic_regs.virq_handle_map[pin].ack_fn = ack_fn;
    ioapic_regs.virq_handle_map[pin].ack_data = ack_data;

    return true;
}

bool virq_deregister(irq_routing_info_t irq_routing_info)
{
    if (!irq_type_check(irq_routing_info) || !irq_range_check(irq_routing_info)) {
        return false;
    }

    uint8_t chip = IRQ_ROUTE_TO_X86_IOAPIC_CHIP(irq_routing_info);
    uint8_t pin = IRQ_ROUTE_TO_X86_IOAPIC_PIN(irq_routing_info);
    if (!ioapic_regs.virq_handle_map[pin].valid) {
        LOG_VMM_ERR("Pin %d is already deregistered on virtual I/O APIC %d\n", pin, chip);
        return false;
    }

    ioapic_regs.virq_handle_map[pin].valid = false;
    ioapic_regs.virq_handle_map[pin].ack_fn = NULL;
    ioapic_regs.virq_handle_map[pin].ack_data = NULL;

    return true;
}

void virq_ioapic_passthrough_ack(irq_routing_info_t irq_routing_info, void *cookie)
{
    /* We are down-casting to microkit_channel so must first cast to size_t */
    microkit_irq_ack((microkit_channel)(size_t)cookie);
}

bool virq_register_passthrough(irq_routing_info_t irq_routing_info, microkit_channel irq_ch)
{
    if (!irq_type_check(irq_routing_info)) {
        return false;
    }

    uint8_t chip = IRQ_ROUTE_TO_X86_IOAPIC_CHIP(irq_routing_info);
    uint8_t pin = IRQ_ROUTE_TO_X86_IOAPIC_PIN(irq_routing_info);
    if (irq_ch >= MICROKIT_MAX_CHANNELS) {
        LOG_VMM_ERR("Invalid channel number given '0x%x' for passthrough virtual I/O APIC #%d IRQ pin 0x%x\n", irq_ch,
                    chip, pin);
        return false;
    }

    bool success = virq_register(irq_routing_info, &virq_ioapic_passthrough_ack, (void *)(size_t)irq_ch);
    if (success) {
        LOG_VMM("Register passthrough I/O APIC IRQ chip %u, pin %u (IRQ channel: 0x%x)\n", chip, pin, irq_ch);
        ioapic_regs.virq_handle_map[pin].ch = irq_ch;
    }

    return success;
}

bool virq_handle_passthrough(microkit_channel irq_ch)
{
    if (irq_ch >= MICROKIT_MAX_CHANNELS) {
        LOG_VMM_ERR("attempted to handle invalid passthrough IRQ channel 0x%x\n", irq_ch);
        return false;
    }

    for (int i = 0; i < IOAPIC_NUM_PINS; i++) {
        if (ioapic_regs.virq_handle_map[i].valid) {
            if (ioapic_regs.virq_handle_map[i].ch == irq_ch) {
                return virq_inject(X86_IOAPIC_IRQ_ROUTE(0, i));
            }
        }
    }

    LOG_VMM_ERR("attempted to handle unregistered passthrough IRQ channel 0x%x\n", irq_ch);
    return false;
}
