/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <microkit.h>
#include <libvmm/guest.h>
#include <libvmm/arch/x86_64/guest_local.h>

void guest_io_init();
void guest_io_notified_handle(microkit_channel ch);
