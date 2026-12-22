/*
 * Copyright 2026, Kirill Rodriguez
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdint.h>
#include <microkit.h>
#include <libvmm/guest.h>
#include <libvmm/util/util.h>
#include <libvmm/arch/aarch64/idle.h>
#include <libvmm/arch/aarch64/vgic/vgic.h>

#define CNTV_CTL_ENABLE (1 << 0)
#define CNTV_CTL_IMASK  (1 << 1)

struct vcpu_idle {
    bool asleep;
    /* Whether the guest's virtual timer wakes it, and when, on the physical counter. */
    bool timed;
    uint64_t wake_at;
};

static vcpu_idle_set_wakeup_fn idle_set_wakeup;
static struct vcpu_idle idle[GUEST_MAX_NUM_VCPUS];

static uint64_t physical_counter(void)
{
    uint64_t counter;
    asm volatile("isb; mrs %0, cntpct_el0" : "=r"(counter));
    return counter;
}

static void idle_arm_wakeup(void)
{
    bool timed = false;
    uint64_t earliest = UINT64_MAX;
    for (size_t i = 0; i < GUEST_MAX_NUM_VCPUS; i++) {
        if (idle[i].asleep && idle[i].timed && idle[i].wake_at <= earliest) {
            timed = true;
            earliest = idle[i].wake_at;
        }
    }
    if (timed) {
        idle_set_wakeup(earliest);
    }
}

static void idle_wake(size_t vcpu_id)
{
    idle[vcpu_id].asleep = false;
    seL4_Error err = seL4_TCB_Resume(BASE_VM_TCB_CAP + vcpu_id);
    if (err != seL4_NoError) {
        LOG_VMM_ERR("failed to resume vCPU 0x%lx, error: %d\n", vcpu_id, err);
    }
}

bool vcpu_idle_init(vcpu_idle_set_wakeup_fn set_wakeup)
{
#if defined(CONFIG_EXPORT_PCNT_USER)
    if (!set_wakeup) {
        return false;
    }
    idle_set_wakeup = set_wakeup;
    return true;
#else
    LOG_VMM_ERR("sleeping on WFI needs seL4 to export the physical counter to user level\n");
    return false;
#endif
}

/*
 * Called with the vCPU blocked on its WFI fault, its PC already past the WFI.
 * The vCPU is suspended rather than resumed if nothing is pending for it and
 * its timer is not due. Replying to the fault afterwards has no effect, since
 * suspending it cancels the fault.
 */
bool vcpu_idle_wfi(size_t vcpu_id)
{
    if (!idle_set_wakeup || vcpu_id >= GUEST_MAX_NUM_VCPUS) {
        return false;
    }
    if (vgic_vcpu_has_pending_irq(vcpu_id)) {
        return false;
    }

    /* The virtual timer fires once the physical counter reaches CVAL + VOFF. */
    uint64_t ctl = microkit_vcpu_arm_read_reg(vcpu_id, seL4_VCPUReg_CNTV_CTL);
    uint64_t cval = microkit_vcpu_arm_read_reg(vcpu_id, seL4_VCPUReg_CNTV_CVAL);
    uint64_t voff = microkit_vcpu_arm_read_reg(vcpu_id, seL4_VCPUReg_CNTVOFF);
    bool timed = (ctl & CNTV_CTL_ENABLE) && !(ctl & CNTV_CTL_IMASK);
    uint64_t wake_at = cval + voff;
    if (timed && wake_at < cval) {
        /* Past the counter's range, so never. */
        timed = false;
    }
    if (timed && wake_at <= physical_counter()) {
        return false;
    }

    idle[vcpu_id] = (struct vcpu_idle) { .asleep = true, .timed = timed, .wake_at = wake_at };
    microkit_vcpu_stop(vcpu_id);
    idle_arm_wakeup();

    return true;
}

/* An interrupt is now pending for the vCPU. */
void vcpu_idle_wake(size_t vcpu_id)
{
    if (vcpu_id < GUEST_MAX_NUM_VCPUS && idle[vcpu_id].asleep) {
        idle_wake(vcpu_id);
    }
}

/* The vCPU was stopped for another reason, it must not be woken. */
void vcpu_idle_forget(size_t vcpu_id)
{
    if (vcpu_id < GUEST_MAX_NUM_VCPUS) {
        idle[vcpu_id].asleep = false;
    }
}

void vcpu_idle_poll(void)
{
    if (!idle_set_wakeup) {
        return;
    }
    uint64_t now = physical_counter();
    for (size_t i = 0; i < GUEST_MAX_NUM_VCPUS; i++) {
        if (idle[i].asleep && idle[i].timed && idle[i].wake_at <= now) {
            idle_wake(i);
        }
    }
    idle_arm_wakeup();
}
