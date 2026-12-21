/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <stdint.h>
#include <microkit.h>
#include <sddf/util/fence.h>
#include <libvmm/util/util.h>
#include <libvmm/arch/x86_64/fault.h>

#ifndef GUEST_MAX_NUM_VCPUS
#define GUEST_MAX_NUM_VCPUS 4UL
#endif

#define SHARED_QUEUES (GUEST_MAX_NUM_VCPUS + 1)

/* Best to be a power of 2 */
#define SHARED_QUEUE_CAPACITY 4

typedef enum {
    SHARED_FAULT_NONE = 0,
    SHARED_FAULT_EPT = 1,
    SHARED_FAULT_PIO = 2,
} shared_fault_type_t;

typedef enum {
    SHARED_FAULT_STATUS_NONE = 0,
    SHARED_FAULT_STATUS_PENDING = 1,
    SHARED_FAULT_STATUS_COMPLETE = 2,
} shared_fault_status_t;

// @chino make this thing thread safe
typedef struct shared_fault {
    shared_fault_status_t status;
    shared_fault_type_t type;

    // @chino we could probably get away with only sending one register?
    seL4_VCPUContext vctx;
    uint64_t addr;
    seL4_Word qualification;
    decoded_instruction_ret_t decoded_ins;

    bool success;
} shared_fault_t;

// @chino consider padding cache lines

typedef struct shared_io {
} shared_io_t;

typedef struct shared_local {
    uint64_t irr[4];

    uint64_t ioapic_eoi[4];

    shared_fault_t fault;
} shared_local_t;

typedef struct guest_shared {
    microkit_channel ch_base;

    shared_io_t io;
    shared_local_t local[GUEST_MAX_NUM_VCPUS];
} guest_shared_t;

void guest_shared_init(microkit_channel ch_base);
shared_io_t *guest_shared_get_io();
shared_local_t *guest_shared_get_local(size_t vcpu_id);
shared_local_t *guest_shared_get_current_local();
void guest_shared_notify_io();
void guest_shared_notify_local(size_t vcpu_id);
