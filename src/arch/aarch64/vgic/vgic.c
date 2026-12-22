/*
 * Copyright 2019, Data61, CSIRO (ABN 41 687 119 230)
 * Copyright 2022, UNSW (ABN 57 195 873 179)
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <microkit.h>
#include <libvmm/vcpu.h>
#include <libvmm/util/util.h>
#include <libvmm/arch/aarch64/fault.h>
#include <libvmm/arch/aarch64/vgic/vgic.h>
#include <libvmm/arch/aarch64/vgic/virq.h>

#if defined(GIC_V2)
#include <libvmm/arch/aarch64/vgic/vgic_v2.h>
#elif defined(GIC_V3)
#include <libvmm/arch/aarch64/vgic/vgic_v3.h>
#else
#error "Unknown GIC version"
#endif

#include <libvmm/arch/aarch64/vgic/vdist.h>

/* Lowest list register priority seL4 accepts */
#define VGIC_LOWEST_PRIORITY 31

/* The driver expects the VGIC state to be initialised before calling any of the driver functionality. */
extern vgic_t vgic;

bool vgic_handle_fault_maintenance(size_t vcpu_id)
{
    // @ivanv: reivist, also inconsistency between int and bool
    bool success = true;
    int idx = microkit_mr_get(seL4_VGICMaintenance_IDX);
    /* Currently not handling spurious IRQs */
    // @ivanv: this comment seems irrelevant to the code.
    assert(idx >= 0);

    // @ivanv: Revisit and make sure it's still correct.
    vgic_vcpu_t *vgic_vcpu = get_vgic_vcpu(&vgic, vcpu_id);
    assert(vgic_vcpu);
    assert((idx >= 0) && (idx < ARRAY_SIZE(vgic_vcpu->lr_shadow)));
    struct virq_handle *slot = &vgic_vcpu->lr_shadow[idx];
    assert(slot->virq != VIRQ_INVALID);
    struct virq_handle lr_virq = *slot;
    slot->virq = VIRQ_INVALID;
    slot->ack_fn = NULL;
    slot->ack_data = NULL;
    /* Clear pending */
    LOG_IRQ("Maintenance IRQ %d\n", lr_virq.virq);
    set_pending(&vgic, lr_virq.virq, false, vcpu_id);
    virq_ack(vcpu_id, &lr_virq);
    /* Check the overflow list for pending IRQs */
    struct virq_handle *virq = vgic_irq_dequeue(&vgic, vcpu_id);

#if defined(GIC_V2)
    int group = 0;
#elif defined(GIC_V3)
    int group = 1;
#else
#error "Unknown GIC version"
#endif

    if (virq) {
        success = vgic_vcpu_load_list_reg(&vgic, vcpu_id, idx, group, virq);
    }

    if (!success) {
        LOG_VMM_ERR("vGIC maintenance handler failed\n");
    }

    return success;
}

/*
 * Reset the guest's view of the vGIC, keeping every registered vIRQ. Each is
 * acknowledged, so that its source can interrupt again even if its last IRQ
 * was in flight or its VPPI event was cancelled when the vCPU was stopped.
 *
 * A list register's maintenance fault may have been cancelled too, so its
 * shadow cannot be trusted. seL4 cannot empty a list register, so each one in
 * use is overwritten with an IRQ in the group the guest does not use and at
 * the lowest priority, so that it is never delivered, and freed. A guest that
 * enables both groups may still take it: on GICv3 seL4 writes the priority
 * unscaled, so the group is the only guard there.
 */
void vgic_reset(void)
{
#if defined(GIC_V2)
    int unused_group = 1;
#elif defined(GIC_V3)
    int unused_group = 0;
#else
#error "Unknown GIC version"
#endif

    for (size_t vcpu_id = 0; vcpu_id < guest.num_vcpus; vcpu_id++) {
        vgic_vcpu_t *vgic_vcpu = get_vgic_vcpu(&vgic, vcpu_id);
        for (int i = 0; i < ARRAY_SIZE(vgic_vcpu->lr_shadow); i++) {
            struct virq_handle *slot = &vgic_vcpu->lr_shadow[i];
            if (slot->virq != VIRQ_INVALID) {
                microkit_vcpu_arm_inject_irq(vcpu_id, slot->virq, VGIC_LOWEST_PRIORITY, unused_group, i);
                slot->virq = VIRQ_INVALID;
                slot->ack_fn = NULL;
                slot->ack_data = NULL;
            }
        }
        while (vgic_irq_dequeue(&vgic, vcpu_id)) {}
        for (int i = 0; i < ARRAY_SIZE(vgic_vcpu->local_virqs); i++) {
            if (vgic_vcpu->local_virqs[i].virq != VIRQ_INVALID) {
                virq_ack(vcpu_id, &vgic_vcpu->local_virqs[i]);
            }
        }
    }
    for (int i = 0; i < ARRAY_SIZE(vgic.vspis); i++) {
        if (vgic.vspis[i].virq != VIRQ_INVALID) {
            virq_ack(GUEST_BOOT_VCPU_ID, &vgic.vspis[i]);
        }
    }
    vgic_reset_registers();
}

bool vgic_handle_fault_dist(size_t vcpu_id, size_t offset, size_t fsr, seL4_UserContext *regs, void *data)
{
    bool success = false;
    if (fault_is_read(fsr)) {
        success = vgic_handle_fault_dist_read(vcpu_id, &vgic, offset, fsr, regs);
    } else {
        success = vgic_handle_fault_dist_write(vcpu_id, &vgic, offset, fsr, regs);
    }

    return success;
}

bool vgic_register_irq(size_t vcpu_id, int virq_num, virq_ack_fn_t ack_fn, void *ack_data)
{
    if (virq_num < 0) {
        LOG_VMM_ERR("virq_num can't be negative\n");
        return false;
    }
    struct virq_handle virq = {
        .virq = virq_num,
        .ack_fn = ack_fn,
        .ack_data = ack_data,
    };

    return virq_add(vcpu_id, &vgic, &virq);
}

bool vgic_inject_irq(size_t vcpu_id, int irq)
{
    LOG_IRQ("(vCPU %zu) injecting IRQ %d\n", vcpu_id, irq);

    return vgic_dist_set_pending_irq(&vgic, vcpu_id, irq);
}
