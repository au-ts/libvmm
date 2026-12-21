/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <microkit.h>
#include <libvmm/libvmm.h>
#include <libvmm/guest.h>
#include <libvmm/arch/x86_64/apic.h>
#include <libvmm/arch/x86_64/fault.h>
#include <libvmm/arch/x86_64/guest_local.h>
#include <libvmm/arch/x86_64/guest_shared.h>

extern guest_t *guest;

void guest_io_init()
{
}

void guest_io_notified_handle(microkit_channel ch)
{
    size_t vcpu_id = ch - guest->shared.ch_base - 1;

    io_fault_handle_notify(vcpu_id);
    ioapic_eoi_handle(vcpu_id);
}
