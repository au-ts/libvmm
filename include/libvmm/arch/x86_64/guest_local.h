/*
 * Copyright 2026, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <microkit.h>

void guest_local_notified_handle(microkit_channel ch);

bool guest_local_paging_on(void);
bool guest_local_in_64_bits(void);
