/*
 * Copyright 2025, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdint.h>
#include <stdbool.h>
#include <libvmm/guest.h>
#include <libvmm/util/util.h>
#include <libvmm/arch/aarch64/vcpu.h>
#include <libvmm/arch/aarch64/fault.h>
#include <libvmm/arch/aarch64/vgic/vgic.h>
#include <libvmm/arch/aarch64/vgic/vgic_v3_cpuif.h>

#ifdef GIC_V3

#define ICC_SGI1R_EL1_IRM_BIT 40
#define ICC_SGI1R_EL1_INTID_SHIFT 24
#define ICC_SGI1R_EL1_INTID_MASK  0xf

extern guest_t *guest;

bool icc_sgi1r_el1_write(size_t vcpu_id, seL4_UserContext *regs, uint64_t data)
{
    uint8_t intid = (data >> ICC_SGI1R_EL1_INTID_SHIFT) & ICC_SGI1R_EL1_INTID_MASK;

    bool success = true;
    if ((data >> ICC_SGI1R_EL1_IRM_BIT) & 0x1) {
        /* Interrupt routed to all PEs in the system, excluding “self”. */
        for (int i = 0; i < guest->num_vcpus; i++) {
            if (vcpu_is_on(i) && i != vcpu_id) {
                if (!vgic_inject_irq(i, intid)) {
                    success = false;
                }
            }
        }
    } else {
        /* Interrupt routed to the PEs specified by Aff3.Aff2.Aff1.<target list>.
           Where the bit number in target specify vCPU ID. */
        uint8_t aff1 = (data >> 16) & 0xff;
        uint8_t aff2 = (data >> 32) & 0xff;
        uint8_t aff3 = (data >> 48) & 0xff;

        /* We only support a flat cluster. @billn revisit: affinity routing for > 16 vCPUs */
        if (!aff1 && !aff2 && !aff3) {
            uint16_t target_list = data & 0xffff;
            for (int i = 0; i < guest->num_vcpus && i < 16; i++) {
                if ((target_list >> i & 0x1) && vcpu_is_on(i)) {
                    success = vgic_inject_irq(i, intid);
                }
            }
        }
    }

    return success;
}

bool icc_sre_el1_read(size_t vcpu_id, seL4_UserContext *regs, uint64_t *data)
{
    uint64_t value = BIT(0) | /* "The System register interface for the current Security state is enabled." */
                     BIT(1) | /* "FIQ bypass disabled." */
                     BIT(2);  /* "IRQ bypass disabled." */
    *data = value;
    return true;
}

#endif
