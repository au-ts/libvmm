/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <microkit.h>
#include <libvmm/libvmm.h>

typedef struct bsp_handoff {
    seL4_VCPUContext initial_regs;
    linux_x86_setup_ret_t linux_setup;
} bsp_handoff_t;
