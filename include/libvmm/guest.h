/*
 * Copyright 2023, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */
#pragma once

#pragma once

#include <microkit.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <libvmm/guest_ram.h>

#define GUEST_BOOT_VCPU_ID 0UL

/*
 * This define controls the maximum possible amount of vCPUs libvmm
 * can manage. The number of vCPUs actually managed is configured at
 * run-time via the API.
 */
#ifndef GUEST_MAX_NUM_VCPUS
#define GUEST_MAX_NUM_VCPUS 4UL
#endif

struct guest_pci_init {
    uint64_t ecam_gpa;
    uint64_t ecam_size;
    uint64_t mmio_aperature_gpa;
    uint64_t mmio_aperature_size;
};

#if defined(CONFIG_ARCH_X86_64)
typedef struct guest {
    uint64_t host_tsc_hz;

    size_t guest_ram_regions_len;
    struct guest_ram_region guest_ram_regions[GUEST_MAX_RAM_REGIONS];
} guest_t;

typedef struct arch_guest_init {
    /* Is Boot Strap Processor? */
    bool bsp;

    uint64_t host_tsc_hz;

    /* HVA to the "virtual APIC" page for Intel APICv operation. */
    uintptr_t apicv_hva;

    size_t num_guest_ram_regions;
    struct guest_ram_region guest_ram_regions[GUEST_MAX_RAM_REGIONS];

    struct guest_pci_init pci_init;
} arch_guest_init_t;
#elif defined(CONFIG_ARCH_ARM)
typedef struct guest {
    size_t num_vcpus;
    bool vcpu_on_state[GUEST_MAX_NUM_VCPUS];

    size_t guest_ram_regions_len;
    struct guest_ram_region guest_ram_regions[GUEST_MAX_RAM_REGIONS];
} guest_t;

typedef struct arch_guest_init {
    size_t num_vcpus;

    uint64_t gic_dist_gpa, gic_redist_gpa;

    size_t num_guest_ram_regions;
    struct guest_ram_region guest_ram_regions[GUEST_MAX_RAM_REGIONS];

    struct guest_pci_init pci_init;
} arch_guest_init_t;
#endif

/* Initialise the architecture specific subsystems of the VMM library such as the
 * interrupt controller(s), etc. Note that the VCPU architectural state itself won't be
 * initialised, as that is handled by `guest_start`. */
bool guest_init(arch_guest_init_t init_args);

#if defined(CONFIG_ARCH_AARCH64)
bool guest_start(uintptr_t kernel_pc, uintptr_t dtb, uintptr_t initrd);
void guest_stop();

/*
 * Boots the guest again after a reset: loads its images and calls
 * guest_start(). Returns whether it succeeded.
 */
typedef bool (*guest_restart_fn_t)(void);

/*
 * Lets the guest restart, by itself (PSCI SYSTEM_RESET) or through
 * guest_restart(). Without a handler, the guest cannot restart.
 */
void guest_register_restart_handler(guest_restart_fn_t handler);

/*
 * Stops every vCPU, clears guest RAM, resets the vCPUs and the vGIC, keeping
 * registered vIRQs, and calls the restart handler.
 */
bool guest_restart(void);
#elif defined(CONFIG_ARCH_X86_64)
bool guest_paging_on(void);
bool guest_in_64_bits(void);

/* Starts the guest in 64-bit mode with paging on. */
bool guest_start_long_mode(uint64_t kernel_rip, uint64_t cr3, uint64_t gdt_gpa, uint64_t gdt_limit,
                           seL4_VCPUContext *initial_regs);

/* Starts the guest in architecturally reset state, i.e. real mode, paging + caching off, IP = 0xFFF0. */
bool guest_start_reset_state(void);
#else
#error "Unsupported guest architecture"
#endif
