/*
 * Copyright 2019, Data61, CSIRO (ABN 41 687 119 230)
 * Copyright 2022, UNSW (ABN 57 195 873 179)
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <stdint.h>
#include <stdbool.h>
#include <libvmm/guest.h>
#include <libvmm/util/util.h>
#include <libvmm/arch/aarch64/idle.h>

/* The ARM GIC architecture defines 16 SGIs (0 - 7 is recommended for non-secure
 * state, 8 - 15 for secure state), 16 PPIs (interrupt 16 - 31) and 988 SPIs
 * (32 - 1019). The interrupt IDs 1020 - 1023 are used for special purposes.
 * GICv3.1 is not implemented here, it supports 64 additional PPIs (interrupt
 * 1056 - 1119) and 1024 SPIs (interrupt 4096 – 5119). LPIs starting at
 * interrupt 8192 are also not implemented here.
 */
#define NUM_SGI_VIRQS           16   // vCPU local SGI interrupts
#define NUM_PPI_VIRQS           16   // vCPU local PPI interrupts
#define NUM_VCPU_LOCAL_VIRQS    (NUM_SGI_VIRQS + NUM_PPI_VIRQS)

/* Usually, VMs do not use all SPIs. To reduce the memory footprint, our vGIC
 * implementation manages the SPIs in a fixed size slot list. 128 entries has
 * been a good trade-off that is sufficient for most systems.
 * For the encoding of ITLinesNumber, it is optimal for this to be a power of two.
 */
#define NUM_SLOTS_SPI_VIRQ      128

#define NUM_VIRQS               (NUM_VCPU_LOCAL_VIRQS + NUM_SLOTS_SPI_VIRQ)
/*
 * The GIC specification describes ITLinesNumber=N where the maximum number
 * of interrupts is 32(N+1).
 * Arm IHI 0069H.b  ID041224  12-621
 */
#define ITLINES                 ((NUM_VIRQS / 32) - 1)

_Static_assert(ITLINES < 32, "Maximum ITLinesNumber value is 32 (0b11111)");

#define VIRQ_INVALID -1

struct virq_handle {
    int virq;
    virq_ack_fn_t ack_fn;
    void *ack_data;
};

static inline void virq_ack(size_t vcpu_id, struct virq_handle *irq)
{
    if (irq->ack_fn) {
        /* Need to recreate the generic route structure from the ARM GIC specific stuff for the ACK func */
        irq->ack_fn(ARM_GIC_IRQ_ROUTE(vcpu_id, irq->virq), irq->ack_data);
    }
}

/* TODO: A typical number of list registers supported by GIC is four, but not
 * always. One particular way to probe the number of registers is to inject a
 * dummy IRQ with seL4_ARM_VCPU_InjectIRQ(), using LR index high enough to be
 * not supported by any target; the kernel will reply with the supported range
 * of LR indexes.
 */
#define NUM_LIST_REGS 4
/* This is a rather arbitrary number, increase if needed. */
#define MAX_IRQ_QUEUE_LEN 64
#define IRQ_QUEUE_NEXT(_i) (((_i) + 1) & (MAX_IRQ_QUEUE_LEN - 1))

static_assert((MAX_IRQ_QUEUE_LEN & (MAX_IRQ_QUEUE_LEN - 1)) == 0,
              "IRQ ring buffer size must be power of two");

// @ivanv: make a note of all datastructure invariants
struct irq_queue {
    struct virq_handle *irqs[MAX_IRQ_QUEUE_LEN]; /* circular buffer */
    uint64_t head;
    uint64_t tail;
};

/* vCPU specific interrupt context */
typedef struct vgic_vcpu {
    /* Mirrors the GIC's vCPU list registers */
    struct virq_handle lr_shadow[NUM_LIST_REGS];
    /* Queue for IRQs that don't fit in the GIC's vCPU list registers */
    struct irq_queue irq_queue;
    /*  vCPU local interrupts (SGI, PPI) */
    struct virq_handle local_virqs[NUM_VCPU_LOCAL_VIRQS];
} vgic_vcpu_t;

/* GIC global interrupt context */
typedef struct vgic {
    uint64_t gic_dist_gpa;
#if defined(GIC_V3)
    uint64_t gic_redist_gpa;
#endif
    /* virtual registers */
    void *registers;
    /* registered global interrupts (SPI) */
    struct virq_handle vspis[NUM_SLOTS_SPI_VIRQ];
    /* vCPU specific interrupt context */
    vgic_vcpu_t vgic_vcpu[GUEST_MAX_NUM_VCPUS];
} vgic_t;

static inline vgic_vcpu_t *get_vgic_vcpu(vgic_t *vgic, int vcpu_id)
{
    assert(vgic);
    assert((vcpu_id >= 0) && (vcpu_id < ARRAY_SIZE(vgic->vgic_vcpu)));
    return &(vgic->vgic_vcpu[vcpu_id]);
}

static inline struct virq_handle *virq_get_sgi_ppi(vgic_t *vgic, size_t vcpu_id, int virq)
{
    vgic_vcpu_t *vgic_vcpu = get_vgic_vcpu(vgic, vcpu_id);
    assert(vgic_vcpu);
    assert((virq >= 0) && (virq < ARRAY_SIZE(vgic_vcpu->local_virqs)));
    return &vgic_vcpu->local_virqs[virq];
}

static inline struct virq_handle *virq_find_spi_irq_data(struct vgic *vgic, int virq)
{
    for (int i = 0; i < ARRAY_SIZE(vgic->vspis); i++) {
        if (vgic->vspis[i].virq != VIRQ_INVALID && vgic->vspis[i].virq == virq) {
            return &vgic->vspis[i];
        }
    }
    return NULL;
}

static inline struct virq_handle *virq_find_irq_data(struct vgic *vgic, size_t vcpu_id, int virq)
{
    if (virq < NUM_VCPU_LOCAL_VIRQS)  {
        return virq_get_sgi_ppi(vgic, vcpu_id, virq);
    }
    return virq_find_spi_irq_data(vgic, virq);
}

static inline bool virq_spi_add(vgic_t *vgic, struct virq_handle *virq_data)
{
    for (int i = 0; i < ARRAY_SIZE(vgic->vspis); i++) {
        if (vgic->vspis[i].virq == VIRQ_INVALID) {
            vgic->vspis[i] = *virq_data;
            return true;
        }
    }

    LOG_VMM_ERR("Could not add SPI IRQ (0x%x), ran out of slots.\n", virq_data->virq);
    return false;
}

static inline bool virq_sgi_ppi_add(size_t vcpu_id, vgic_t *vgic, struct virq_handle *virq_data)
{
    // @ivanv: revisit
    vgic_vcpu_t *vgic_vcpu = get_vgic_vcpu(vgic, vcpu_id);
    assert(vgic_vcpu);
    int irq = virq_data->virq;
    assert((irq >= 0) && (irq < ARRAY_SIZE(vgic_vcpu->local_virqs)));
    struct virq_handle *slot = &vgic_vcpu->local_virqs[irq];
    if (slot->virq != VIRQ_INVALID) {
        LOG_VMM_ERR("IRQ 0x%x already registered on VCPU %lu", virq_data->virq, vcpu_id);
        return false;
    }
    *slot = *virq_data;
    return true;
}

static inline bool virq_add(size_t vcpu_id, vgic_t *vgic, struct virq_handle *virq_handle)
{
    if (virq_handle->virq < NUM_VCPU_LOCAL_VIRQS) {
        return virq_sgi_ppi_add(vcpu_id, vgic, virq_handle);
    }
    return virq_spi_add(vgic, virq_handle);
}

static inline bool vgic_irq_enqueue(vgic_t *vgic, size_t vcpu_id, struct virq_handle *irq)
{
    vgic_vcpu_t *vgic_vcpu = get_vgic_vcpu(vgic, vcpu_id);
    assert(vgic_vcpu);
    struct irq_queue *q = &vgic_vcpu->irq_queue;

    // @ivanv: add "unlikely" call
    if (IRQ_QUEUE_NEXT(q->tail) == q->head) {
        return false;
    }

    q->irqs[q->tail] = irq;
    q->tail = IRQ_QUEUE_NEXT(q->tail);

    return true;
}

static inline struct virq_handle *vgic_irq_dequeue(vgic_t *vgic, size_t vcpu_id)
{
    vgic_vcpu_t *vgic_vcpu = get_vgic_vcpu(vgic, vcpu_id);
    assert(vgic_vcpu);
    struct irq_queue *q = &vgic_vcpu->irq_queue;
    struct virq_handle *virq = NULL;

    if (q->head != q->tail) {
        virq = q->irqs[q->head];
        q->head = IRQ_QUEUE_NEXT(q->head);
    }

    return virq;
}

static inline int vgic_find_empty_list_reg(vgic_t *vgic, size_t vcpu_id)
{
    vgic_vcpu_t *vgic_vcpu = get_vgic_vcpu(vgic, vcpu_id);
    assert(vgic_vcpu);
    for (int i = 0; i < ARRAY_SIZE(vgic_vcpu->lr_shadow); i++) {
        if (vgic_vcpu->lr_shadow[i].virq == VIRQ_INVALID) {
            return i;
        }
    }

    return -1;
}

static inline bool vgic_vcpu_load_list_reg(vgic_t *vgic, size_t vcpu_id, int idx, int group, struct virq_handle *virq)
{
    vgic_vcpu_t *vgic_vcpu = get_vgic_vcpu(vgic, vcpu_id);
    assert(vgic_vcpu);
    assert((idx >= 0) && (idx < ARRAY_SIZE(vgic_vcpu->lr_shadow)));
    // TODO: we always set the priority to zero, but the guest tells us the priority so we should be
    // respecting that instead.

#if defined(GIC_V3)
    assert(group == 1);
#endif

    microkit_vcpu_arm_inject_irq(vcpu_id, virq->virq, 0, group, idx);
    vgic_vcpu->lr_shadow[idx] = *virq;
    vcpu_idle_wake(vcpu_id);

    return true;
}
