/*
 * Copyright 2026, Kirill Rodriguez
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * Sleeping a vCPU that executes WFI.
 *
 * By default a trapped WFI is skipped and the vCPU resumes at once, so an
 * idle guest spins between WFI and the VMM. Once vcpu_idle_init() is called,
 * a vCPU that executes WFI with no interrupt pending for it is suspended until
 * the vGIC injects an interrupt into it or its virtual timer is due.
 *
 * seL4 does not run a suspended vCPU's virtual timer, so the VMM provides the
 * wake-up: `set_wakeup(counter)` asks it to call vcpu_idle_poll() once the
 * physical counter (CNTPCT_EL0) reaches `counter`. A later call replaces the
 * earlier deadline, and a poll that comes early does no harm.
 *
 * Needs seL4 to export the physical counter to user level
 * (KernelArmExportPCNTUser), otherwise vcpu_idle_init() fails.
 */
typedef void (*vcpu_idle_set_wakeup_fn)(uint64_t counter);

bool vcpu_idle_init(vcpu_idle_set_wakeup_fn set_wakeup);
void vcpu_idle_poll(void);

/* Used within libvmm. */
bool vcpu_idle_wfi(size_t vcpu_id);
void vcpu_idle_wake(size_t vcpu_id);
void vcpu_idle_forget(size_t vcpu_id);
