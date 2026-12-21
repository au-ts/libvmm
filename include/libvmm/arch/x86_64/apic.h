/*
 * Copyright 2025, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <sel4/sel4.h>
#include <libvmm/libvmm.h>

/* Virtual Local APIC and I/O APIC facility. */

/* Set the level of local APIC virtualisation, currently either full software emulation or hardware accelerated
 * with Intel APICv.
 * This is useful when you don't have APICv for whatever reasons, e.g. triple nested virtualisation under WSL2,
 * or using an older CPU. */
#define APIC_VIRT_LEVEL_SOFTWARE 1
#define APIC_VIRT_LEVEL_APICV    2

#ifndef APIC_VIRT_LEVEL
#define APIC_VIRT_LEVEL APIC_VIRT_LEVEL_SOFTWARE
#endif

// Without x2APIC, the maximum we can support is 256 APICs.
// @chino revisit for x2APIC
#define MAX_APIC 256

/* Documents referenced:
 * 1. Intel® 64 and IA-32 Architectures Software Developer’s Manual
 *    Combined Volumes: 1, 2A, 2B, 2C, 2D, 3A, 3B, 3C, 3D, and 4
 *    Order Number: 325462-080US June 2023
 * 2. Intel 82093AA I/O ADVANCED PROGRAMMABLE INTERRUPT CONTROLLER (IOAPIC)
 *    Order Number: 290566-001 May 1996
 */

/* [1] "Table 12-1. Local APIC Register Address Map" */
#define REG_LAPIC_ID 0x20
#define REG_LAPIC_REV 0x30
#define REG_LAPIC_TPR 0x80
#define REG_LAPIC_APR 0x90
#define REG_LAPIC_PPR 0xa0
#define REG_LAPIC_EOI 0xb0
#define REG_LAPIC_LDR 0xd0
#define REG_LAPIC_DFR 0xe0
#define REG_LAPIC_SVR 0xf0
#define REG_LAPIC_ISR_0 0x100
#define REG_LAPIC_ISR_1 0x110
#define REG_LAPIC_ISR_2 0x120
#define REG_LAPIC_ISR_3 0x130
#define REG_LAPIC_ISR_4 0x140
#define REG_LAPIC_ISR_5 0x150
#define REG_LAPIC_ISR_6 0x160
#define REG_LAPIC_ISR_7 0x170
#define REG_LAPIC_TMR_0 0x180
#define REG_LAPIC_TMR_1 0x190
#define REG_LAPIC_TMR_2 0x1A0
#define REG_LAPIC_TMR_3 0x1B0
#define REG_LAPIC_TMR_4 0x1C0
#define REG_LAPIC_TMR_5 0x1D0
#define REG_LAPIC_TMR_6 0x1E0
#define REG_LAPIC_TMR_7 0x1F0
#define REG_LAPIC_IRR_0 0x200
#define REG_LAPIC_IRR_1 0x210
#define REG_LAPIC_IRR_2 0x220
#define REG_LAPIC_IRR_3 0x230
#define REG_LAPIC_IRR_4 0x240
#define REG_LAPIC_IRR_5 0x250
#define REG_LAPIC_IRR_6 0x260
#define REG_LAPIC_IRR_7 0x270
#define REG_LAPIC_ESR 0x280
#define REG_LAPIC_CMCI 0x2f0
#define REG_LAPIC_ICR_LOW 0x300
#define REG_LAPIC_ICR_HIGH 0x310
#define REG_LAPIC_TIMER 0x320
#define REG_LAPIC_THERMAL 0x330
#define REG_LAPIC_PERF_MON_CNTER 0x340
#define REG_LAPIC_LVT_LINT0 0x350
#define REG_LAPIC_LVT_LINT1 0x360
#define REG_LAPIC_LVT_ERR 0x370
#define REG_LAPIC_INIT_CNT 0x380
#define REG_LAPIC_CURR_CNT 0x390
#define REG_LAPIC_DCR 0x3e0

/* [2] "3.0. REGISTER DESCRIPTION"  */
#define REG_IOAPIC_IOREGSEL_MMIO_OFF 0x0
#define REG_IOAPIC_IOWIN_MMIO_OFF 0x10
#define REG_IOAPIC_IOAPICID_REG_OFF 0x0
#define REG_IOAPIC_IOAPICVER_REG_OFF 0x1
#define REG_IOAPIC_IOAPICARB_REG_OFF 0x2
#define REG_IOAPIC_IOREDTBL_FIRST_OFF 0x10
#define REG_IOAPIC_IOREDTBL_LAST_OFF 0x40

#define IOAPIC_LAST_INDIRECT_INDEX 0x17
#define IOAPIC_NUM_PINS (IOAPIC_LAST_INDIRECT_INDEX + 1)

#define IOAPIC_IRQ_HANDLE_NO_CH (-1)
struct ioapic_virq_handle {
    bool valid;
    int ch;
    virq_ack_fn_t ack_fn;
    void *ack_data;
};

struct ioapic_regs {
    uint32_t selected_reg;

    uint32_t ioapicid;
    uint32_t ioapicver;
    uint32_t ioapicarb;
    uint64_t ioredtbl[IOAPIC_NUM_PINS];

    /* is the pin "electrically" asserted. */
    bool pin_asserted[IOAPIC_NUM_PINS];

    struct ioapic_virq_handle virq_handle_map[IOAPIC_NUM_PINS];
};

uint32_t lapic_read_reg(int offset);
void lapic_write_reg(int offset, uint32_t value);

#if APIC_VIRT_LEVEL < APIC_VIRT_LEVEL_APICV
/* Inject a highest priority interrupt that is eligible to be delivered.
 * Assumes that the vCPU's architectural state allow injection! */
void lapic_maintenance(void);
/* Handle an EPT fault on the virtual local APIC. */
bool lapic_fault_handle(seL4_VCPUContext *vctx, uint64_t offset, seL4_Word qualification,
                        decoded_instruction_ret_t decoded_ins);
#endif

/* Read and write the virtual local APIC registers directly */
bool lapic_read_fault_handle(uint64_t offset, uint32_t *result);
bool lapic_write_fault_handle(uint64_t offset, uint32_t data);

bool lapic_inject_irq(uint8_t vector);

bool ioapic_assert_pin(int ioapic, int pin, bool assert);

bool ioapic_fault_handle(size_t vcpu_id, size_t offset, size_t qualification, decoded_instruction_ret_t decoded_ins,
                         seL4_VCPUContext *vctx, void *cookie);
void ioapic_eoi_handle(size_t vcpu_id);

bool ioapic_ack_passthrough_irq(uint8_t vector);
