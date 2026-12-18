/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <microkit.h>
#include <libvmm/libvmm.h>
#include <libvmm/util/util.h>
#include <libvmm/guest.h>
#include <libvmm/arch/x86_64/guest_shared.h>

extern guest_t *guest;
extern guest_local_t guest_local;

void guest_shared_init(microkit_channel ch_base)
{
    guest->shared.ch_base = ch_base;

    size_t num_queues = guest->num_vcpus + 1;

    for (size_t i = 0; i < num_queues; i++) {
        shared_queue_init(&guest->shared.io.queues[i]);
    }

    for (size_t i = 0; i < guest->num_vcpus; i++) {
        for (size_t j = 0; j < num_queues; j++) {
            shared_queue_init(&guest->shared.local[i].queues[j]);
        }
    }
}

shared_io_t *guest_shared_get_io()
{
    return &guest->shared.io;
}

shared_local_t *guest_shared_get_local(size_t vcpu_id)
{
    return &guest->shared.local[vcpu_id];
}

shared_local_t *guest_shared_get_current_local()
{
    return &guest->shared.local[guest_local.index];
}

void guest_shared_notify_io()
{
    microkit_notify(guest->shared.ch_base);
}

void guest_shared_notify_local(size_t vcpu_id)
{
    microkit_notify(guest->shared.ch_base + 1 + vcpu_id);
}
