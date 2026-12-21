/*
 * Copyright 2025, UNSW
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <stdint.h>
#include <string.h>
#include <sddf/util/util.h>
#include <libvmm/util/util.h>
#include <libvmm/arch/x86_64/fault.h>
#include <libvmm/arch/x86_64/ioports.h>
#include <libvmm/arch/x86_64/vmcs.h>
#include <libvmm/arch/x86_64/acpi.h>
#include <libvmm/arch/x86_64/vcpu.h>
#include <libvmm/arch/x86_64/cpuid.h>
#include <libvmm/arch/x86_64/msr.h>
#include <libvmm/arch/x86_64/apic.h>
#include <libvmm/arch/x86_64/hpet.h>
#include <libvmm/arch/x86_64/fpu.h>
#include <libvmm/arch/x86_64/vcpu.h>
#include <libvmm/arch/x86_64/instruction.h>
#include <libvmm/arch/x86_64/memory_space.h>
#include <libvmm/arch/x86_64/guest_time.h>
#include <libvmm/arch/x86_64/cr_access.h>
#include <libvmm/arch/x86_64/guest_shared.h>
#include <libvmm/arch/x86_64/guest_local.h>
#include <libvmm/arch/x86_64/guest_io.h>
#include <libvmm/guest.h>
#include <sel4/arch/vmenter.h>

/* Uncomment to print out summary of VM Exit reasons every 100000 exit */
// #define VM_EXIT_TRACKING
#define VM_EXIT_PRINT_MULTIPLE 100000

/* Uncomment to print every time the VMM injects a General Protection
 * fault into the guest. Useful to debug Triple Faults. */
// #define LOG_GP

/* Documents referenced:
 * [1] seL4: include/arch/x86/arch/object/vcpu.h
 * [2] Title: Intel® 64 and IA-32 Architectures Software Developer’s Manual Combined Volumes: 1, 2A, 2B, 2C, 2D, 3A, 3B, 3C, 3D, and 4 Order Number: 325462-080US June 2023
 * [3] https://wiki.osdev.org/Interrupt_Vector_Table
 */

/* [2] "Table 6-1. Exceptions and Interrupts" */
#define GP_VECTOR 13

/* [2] Table 29-7. "Exit Qualification for EPT Violations" */
#define EPT_VIOLATION_READ_BIT BIT(0)
#define EPT_VIOLATION_WRITE_BIT BIT(1)

/* Exit reasons.
 * From [1]
 */
enum exit_reasons {
    EXCEPTION_OR_NMI = 0x00,
    EXTERNAL_INTERRUPT = 0x01,
    TRIPLE_FAULT = 0x02,
    INIT_SIGNAL = 0x03,
    SIPI = 0x04,
    /*IO_SMI = 0x05,
     *   OTHER_SMI = 0x06,*/
    INTERRUPT_WINDOW = 0x07,
    NMI_WINDOW = 0x08,
    TASK_SWITCH = 0x09,
    CPUID = 0x0A,
    GETSEC = 0x0B,
    HLT = 0x0C,
    INVD = 0x0D,
    INVLPG = 0x0E,
    RDPMC = 0x0F,
    RDTSC = 0x10,
    RSM = 0x11,
    VMCALL = 0x12,
    VMCLEAR = 0x13,
    VMLAUNCH = 0x14,
    VMPTRLD = 0x15,
    VMPTRST = 0x16,
    VMREAD = 0x17,
    VMRESUME = 0x18,
    VMWRITE = 0x19,
    VMXOFF = 0x1A,
    VMXON = 0x1B,
    CONTROL_REGISTER = 0x1C,
    MOV_DR = 0x1D,
    IO = 0x1E,
    RDMSR = 0x1F,
    WRMSR = 0x20,
    INVALID_GUEST_STATE = 0x21,
    MSR_LOAD_FAIL = 0x22,
    /* 0x23 */
    MWAIT = 0x24,
    MONITOR_TRAP_FLAG = 0x25,
    /* 0x26 */
    MONITOR = 0x27,
    PAUSE = 0x28,
    MACHINE_CHECK = 0x29,
    /* 0x2A */
    TPR_BELOW_THRESHOLD = 0x2B,
    APIC_ACCESS = 0x2C,
    VIRTUALIZED_EOI = 0x2D,
    GDTR_OR_IDTR = 0x2E,
    LDTR_OR_TR = 0x2F,
    EPT_VIOLATION = 0x30,
    EPT_MISCONFIGURATION = 0x31,
    INVEPT = 0x32,
    RDTSCP = 0x33,
    VMX_PREEMPTION_TIMER = 0x34,
    INVVPID = 0x35,
    WBINVD = 0x36,
    XSETBV = 0x37,
    APIC_WRITE = 0x38,
    NUM_EXIT_REASONS = 0x39,
};

/* [2] "Table C-1. Basic Exit Reasons" */
static char *exit_reason_strs[] = { "Exception or non-maskable interrupt (NMI)",
                                    "External interrupt",
                                    "Triple Fault",
                                    "INIT signal",
                                    "Start-up IPI (SIPI)",
                                    "I/O system-management interrupt (SMI)",
                                    "Other SMI",
                                    "Interrupt window",
                                    "NMI window",
                                    "Task switch",
                                    "CPUID",
                                    "GETSEC",
                                    "HLT",
                                    "INVD",
                                    "INVLPG",
                                    "RDPMC",
                                    "RDTSC",
                                    "RSM",
                                    "VMCALL",
                                    "VMCLEAR",
                                    "VMLAUNCH",
                                    "VMPTRLD",
                                    "VMPTRST",
                                    "VMREAD",
                                    "VMRESUME",
                                    "VMWRITE",
                                    "VMXOFF",
                                    "VMXON",
                                    "Control-register accesses",
                                    "MOV DR",
                                    "I/O instruction",
                                    "RDMSR",
                                    "WRMSR",
                                    "VM-entry failure due to invalid guest state",
                                    "VM-entry failure due to MSR loading",
                                    "",
                                    "MWAIT",
                                    "Monitor trap flag",
                                    "",
                                    "MONITOR",
                                    "PAUSE",
                                    "VM-entry failure due to machine-check event",
                                    "",
                                    "TPR below threshold",
                                    "APIC access",
                                    "Virtualized EOI",
                                    "Access to GDTR or IDTR",
                                    "Access to LDTR or TR",
                                    "EPT violation",
                                    "EPT misconfiguration",
                                    "INVEPT",
                                    "RDTSCP",
                                    "VMX-preemption timer expired",
                                    "INVVPID",
                                    "WBINVD or WBNOINVD",
                                    "XSETBV",
                                    "APIC Write" };

_Static_assert(sizeof(exit_reason_strs) / sizeof(char *) == NUM_EXIT_REASONS,
               "Exit reason strings table is not correct length");

#ifdef VM_EXIT_TRACKING
uint64_t vm_exit_count[NUM_EXIT_REASONS] = { 0 };
uint64_t vm_exit_total = 0;
#endif

char *fault_to_string(int exit_reason)
{
    if (exit_reason >= NUM_EXIT_REASONS) {
        LOG_VMM_ERR("exit_reason %d is out of bound\n", exit_reason);
        return NULL;
    }
    assert(exit_reason_strs[exit_reason] != NULL);
    return exit_reason_strs[exit_reason];
}

static bool fault_is_trap_like(int exit_reason)
{
    switch (exit_reason) {
    case APIC_WRITE:
    case VIRTUALIZED_EOI:
    case VMX_PREEMPTION_TIMER:
    case INTERRUPT_WINDOW:
        return true;
    default:
        return false;
    }
}

bool ept_fault_is_read(seL4_Word qualification)
{
    return !!(qualification & EPT_VIOLATION_READ_BIT);
}

bool ept_fault_is_write(seL4_Word qualification)
{
    return !!(qualification & EPT_VIOLATION_WRITE_BIT);
}

struct ept_exception_handler {
    uintptr_t base;
    uintptr_t end;
    ept_exception_callback_t callback;
    void *cookie;
};
#define MAX_EPT_EXCEPTION_HANDLERS 16
static struct ept_exception_handler registered_ept_exception_handlers[MAX_EPT_EXCEPTION_HANDLERS];
static size_t ept_exception_handler_index = 0;

bool fault_update_ept_exception_handler(uintptr_t base, uintptr_t new_base)
{
    for (int i = 0; i < ept_exception_handler_index; i++) {
        struct ept_exception_handler *curr = &registered_ept_exception_handlers[i];
        if (curr->base == base) {
            curr->base = new_base;
            return true;
        }
    }

    LOG_VMM("failed to update EPT exception handler, none exists for base 0x%lx\n", base);

    return false;
}

bool fault_register_ept_exception_handler(uintptr_t base, size_t size, ept_exception_callback_t callback, void *cookie)
{
    if (ept_exception_handler_index == MAX_EPT_EXCEPTION_HANDLERS - 1) {
        LOG_VMM_ERR("maximum number of EPT exception handlers registered");
        return false;
    }

    if (size == 0) {
        LOG_VMM_ERR("registered EPT exception handler with size 0\n");
        return false;
    }

    for (int i = 0; i < ept_exception_handler_index; i++) {
        struct ept_exception_handler *curr = &registered_ept_exception_handlers[i];
        if (!(base >= curr->end || base + size <= curr->base)) {
            LOG_VMM_ERR("EPT exception handler [0x%lx..0x%lx), overlaps with another handler [0x%lx..0x%lx)\n", base,
                        base + size, curr->base, curr->end);
            return false;
        }
    }

    registered_ept_exception_handlers[ept_exception_handler_index] = (struct ept_exception_handler) {
        .base = base,
        .end = base + size,
        .callback = callback,
        .cookie = cookie,
    };
    ept_exception_handler_index += 1;

    return true;
}

static bool handle_ept_fault(seL4_VCPUContext *vctx, seL4_Word qualification, decoded_instruction_ret_t decoded_ins,
                             int *async)
{
    uint64_t addr = vcpu_exit_get_gpa();

#if APIC_VIRT_LEVEL < APIC_VIRT_LEVEL_APICV
    if (addr >= LAPIC_GPA && addr < LAPIC_GPA + LAPIC_SIZE) {
        return lapic_fault_handle(vctx, addr - LAPIC_GPA, qualification, decoded_ins);
    }
#endif

    guest_shared_get_current_local()->fault = (struct shared_fault) {
        .status = SHARED_FAULT_STATUS_PENDING,
        .type = SHARED_FAULT_EPT,
        .vctx = *vctx,
        .addr = addr,
        .qualification = qualification,
        .decoded_ins = decoded_ins,
    };
    guest_shared_notify_io();

    *async = true;
    return true;
}

bool io_handle_ept_fault(size_t vcpu_id, shared_fault_t *f)
{
    for (int i = 0; i < MAX_EPT_EXCEPTION_HANDLERS; i++) {
        uintptr_t base = registered_ept_exception_handlers[i].base;
        uintptr_t end = registered_ept_exception_handlers[i].end;
        ept_exception_callback_t callback = registered_ept_exception_handlers[i].callback;
        void *cookie = registered_ept_exception_handlers[i].cookie;
        if (f->addr >= base && f->addr < end) {
            bool success = callback(0, f->addr - base, f->qualification, f->decoded_ins, &f->vctx, cookie);
            if (!success) {
                LOG_VMM_ERR("registered EPT exception handler for vCPU %lu"
                            "region [0x%lx..0x%lx) at address 0x%lx failed\n",
                            vcpu_id, base, end, f->addr);
            }

            return success;
        }
    }

    LOG_VMM_ERR("failed to find EPT handler for address 0x%lx\n", f->addr);

    return false;
}

struct pio_exception_handler {
    uint16_t base;
    uint16_t end;
    pio_exception_callback_t callback;
    void *cookie;
};
#define MAX_PIO_EXCEPTION_HANDLERS 16
static struct pio_exception_handler registered_pio_exception_handlers[MAX_PIO_EXCEPTION_HANDLERS];
static size_t pio_exception_handler_index = 0;

bool fault_register_pio_exception_handler(uint16_t base, uint16_t size, pio_exception_callback_t callback, void *cookie)
{
    if (pio_exception_handler_index == MAX_PIO_EXCEPTION_HANDLERS - 1) {
        LOG_VMM_ERR("maximum number of PIO exception handlers registered");
        return false;
    }

    if (size == 0) {
        LOG_VMM_ERR("registered PIO exception handler with size 0\n");
        return false;
    }

    uint64_t size_64 = (uint64_t)base + (uint64_t)size;
    if (size_64 > 0xffff) {
        LOG_VMM_ERR("base + size = 0x%lx exceed uint16_t max\n", size_64);
        return false;
    }

    for (int i = 0; i < pio_exception_handler_index; i++) {
        struct pio_exception_handler *curr = &registered_pio_exception_handlers[i];
        if (!(base >= curr->end || base + size <= curr->base)) {
            LOG_VMM_ERR("PIO exception handler [0x%hx..0x%hx), overlaps with another handler [0x%hx..0x%hx)\n", base,
                        base + size, curr->base, curr->end);
            return false;
        }
    }

    registered_pio_exception_handlers[pio_exception_handler_index] = (struct pio_exception_handler) {
        .base = base,
        .end = base + size,
        .callback = callback,
        .cookie = cookie,
    };
    pio_exception_handler_index += 1;

    return true;
}

static bool handle_pio_fault(seL4_VCPUContext *vctx, seL4_Word qualification, int *async)
{
    guest_shared_get_current_local()->fault = (struct shared_fault) {
        .status = SHARED_FAULT_STATUS_PENDING,
        .type = SHARED_FAULT_PIO,
        .vctx = *vctx,
        .qualification = qualification,
    };
    guest_shared_notify_io();

    *async = true;
    return true;
}

static bool io_handle_pio_fault(size_t vcpu_id, shared_fault_t *f)
{
    uint16_t port_addr = pio_fault_addr(f->qualification);

    for (int i = 0; i < MAX_PIO_EXCEPTION_HANDLERS; i++) {
        uint16_t base = registered_pio_exception_handlers[i].base;
        uint16_t end = registered_pio_exception_handlers[i].end;
        pio_exception_callback_t callback = registered_pio_exception_handlers[i].callback;
        void *cookie = registered_pio_exception_handlers[i].cookie;
        if (port_addr >= base && port_addr < end) {
            bool success = callback(0, port_addr - base, f->qualification, &f->vctx, cookie);
            if (!success) {
                LOG_VMM_ERR("registered PIO exception handler for region [0x%hx..0x%hx) at address "
                            "0x%hx failed\n",
                            base, end, port_addr);
            }

            return success;
        }
    }

    emulate_ioport_noop_access(f->qualification, &f->vctx);
    return true;
}

decoded_instruction_ret_t decoded_ins;

static bool fault_handle_finalize(bool success)
{
    seL4_Word f_reason = vcpu_exit_get_reason();

    /* The VMX preemption timer doesn't count down while the VMM is running.
     * So we must correct for the time that the VMM stole away from the VM. */
    guest_time_maintenance();

    if (success) {
        unsigned rip_additive = 0;
        if (!fault_is_trap_like(f_reason)) {
            if (f_reason == EPT_VIOLATION) {
                /* Note that for EPT faults the instruction length won't be valid.
                * See "30.2.5 Information for VM Exits Due to Instruction Execution"
                */
                rip_additive = decoded_ins.len;
            } else {
                rip_additive = vcpu_exit_get_instruction_len();
            }
        }
        vcpu_exit_prepare_resume(rip_additive);
    } else if (!success && (f_reason == RDMSR || f_reason == WRMSR || f_reason == XSETBV)) {
#ifdef LOG_GP
        LOG_VMM("injecting GP due to failure in handling %s\n", fault_to_string(f_reason));
#endif

        /* [2] "RDMSR—Read From Model Specific Register":
         * "Specifying a reserved or unimplemented MSR address in ECX will also cause a general protection exception." */
        microkit_vcpu_x86_write_vmcs(GUEST_BOOT_VCPU_ID, VMX_CONTROL_ENTRY_EXCEPTION_ERROR_CODE, 0);

        /* [2] "Table 26-17. Format of the VM-Entry Interruption-Information Field" and [3] */
        uint64_t interruption = GP_VECTOR; // General protection fault vector
        interruption |= 3ull << 8; // Hardware exception
        interruption |= BIT(11); // deliver error code
        interruption |= BIT(31); // valid

        vcpu_exit_inject_irq(interruption);
        /* Don't advance rip */
        vcpu_exit_prepare_resume(0);
        /* We still want to resume the VCPU though! */
        success = true;
    } else if (!success) {
        LOG_VMM_ERR("failed handling fault: '%s' (0x%lx)\n", fault_to_string(f_reason), f_reason);
        vcpu_print_regs();
        vcpu_print_instruction();
        LOG_VMM_ERR("VCPU will not be resumed.\n");
    }

    return success;
}

bool fault_handle(microkit_msginfo msginfo)
{
    bool success = false;
    int async = false;

    vcpu_cache_exit_state(msginfo);

    seL4_Word f_reason = vcpu_exit_get_reason();
    seL4_Word qualification = vcpu_exit_get_qualification();
    seL4_Word rip = vcpu_exit_get_rip();
    seL4_VCPUContext *vctx = vcpu_exit_get_context();

    switch (f_reason) {
    case CPUID:
        success = emulate_cpuid(vctx);
        break;
    case RDMSR:
        success = emulate_rdmsr(vctx);
        break;
    case WRMSR:
        success = emulate_wrmsr(vctx);
        break;
    case EPT_VIOLATION:
        decoded_ins = decode_instruction(rip);
        if (decoded_ins.type == INSTRUCTION_DECODE_FAIL) {
            success = false;
        } else {
            success = handle_ept_fault(vctx, qualification, decoded_ins, &async);
        }
        break;
    case IO:
        success = handle_pio_fault(vctx, qualification, &async);
        break;
    case XSETBV:
        success = emulate_xsetbv(vctx);
        break;
    case VMX_PREEMPTION_TIMER:
        guest_time_handle_timer_ntfn();
        success = true;
        break;
    case CONTROL_REGISTER:
        success = handle_cr_access(vctx, qualification);
        break;
#if APIC_VIRT_LEVEL == APIC_VIRT_LEVEL_APICV
    case VIRTUALIZED_EOI: {
        uint8_t eoi_vector = qualification;
        /* If we get here then the guest has ack'ed a passed through I/O APIC irq,
         * find and run the ack function, the clear the vector from the bitmap
         */
        // @billn the whole clearing vector from bitmap thing could be done more efficiently, e.g.
        // only do it when the guest reprogram the vector

        success = ioapic_ack_passthrough_irq(eoi_vector);
        break;
    }
    case APIC_WRITE: {
        /* [2] "31.4.3.3 APIC-Write VM Exits"
         * "The exit qualification is the page offset of the write access that led to the VM exit."
         */
        uint64_t lapic_reg_offset = qualification;
        success = lapic_write_fault_handle(lapic_reg_offset, lapic_read_reg(lapic_reg_offset));
        break;
    }
    case APIC_ACCESS: {
        /* [2] "Table 29-6. Exit Qualification for APIC-Access VM Exits from Linear Accesses and Guest-Physical Accesses" */
        uint16_t offset = qualification & 0x7ff;
        uint8_t access_type = (qualification >> 12) & 0xf;

        // only handle reads and writes due to instruction execution
        if (access_type == 0) {
            uint32_t data;
            success = lapic_read_fault_handle(offset, &data);
            decoded_ins = decode_instruction(rip);
            if (decoded_ins.type != INSTRUCTION_MEMORY) {
                LOG_VMM_ERR("expected memory instruction type, got type %d\n", decoded_ins.type);
                success = false;
                break;
            }
            uint64_t *vctx_raw = (uint64_t *)vctx;
            vctx_raw[decoded_ins.decoded.memory_instruction.target_reg] = data;
        } else if (access_type == 1) {
            decoded_ins = decode_instruction(rip);
            if (decoded_ins.type != INSTRUCTION_MEMORY) {
                LOG_VMM_ERR("expected memory instruction type, got type %d\n", decoded_ins.type);
                success = false;
                break;
            }

            int access_width = mem_access_width_to_bytes(decoded_ins);
            if (access_width != 4) {
                LOG_VMM_ERR("expected access width 4, got %d\n", access_width);
                success = false;
                break;
            }
            uint64_t *vctx_raw = (uint64_t *)vctx;
            // TODO: probably use wrapper for getting write value.
            success = lapic_write_fault_handle(offset, vctx_raw[decoded_ins.decoded.memory_instruction.target_reg]);
        } else {
            LOG_VMM_ERR("unsupported access type %d for apic access vm exit\n", access_type);
            success = false;
        }
        break;
    }
#else
    case INTERRUPT_WINDOW:
        lapic_maintenance();
        success = true;
        break;
#endif
    default:
        LOG_VMM_ERR("unhandled fault: 0x%lx\n", f_reason);
    };

#ifdef VM_EXIT_TRACKING
    vm_exit_count[f_reason] += 1;
    vm_exit_total += 1;
    if (vm_exit_total % VM_EXIT_PRINT_MULTIPLE == 0) {
        LOG_VMM("VM Exit total %lu, count by type:\n", vm_exit_total);
        for (int i = 0; i < NUM_EXIT_REASONS; i++) {
            if (vm_exit_count[i]) {
                LOG_VMM("%s: %lu\n", fault_to_string(i), vm_exit_count[i]);
            }
        }
    }
#endif

    if (async) {
        /* We don't resume the vCPU here, but instead wait for notifications */
        return false;
    } else {
        return fault_handle_finalize(success);
    }
}

void io_fault_handle_notify(size_t vcpu_id)
{
    shared_fault_t *f = &guest_shared_get_local(vcpu_id)->fault;
    if (f->status != SHARED_FAULT_STATUS_PENDING) {
        return;
    }

    bool success = false;

    switch (f->type) {
    case SHARED_FAULT_NONE:
        break;
    case SHARED_FAULT_EPT:
        success = io_handle_ept_fault(vcpu_id, f);
        break;
    case SHARED_FAULT_PIO:
        success = io_handle_pio_fault(vcpu_id, f);
        break;
    default:
        LOG_VMM_ERR("invalid fault message: %d from vCPU %lu\n", f->type, vcpu_id);
    }

    f->success = success;
    f->status = SHARED_FAULT_STATUS_COMPLETE;
    guest_shared_notify_local(vcpu_id);
}

bool fault_handle_notify()
{
    shared_fault_t *f = &guest_shared_get_current_local()->fault;
    if (f->status != SHARED_FAULT_STATUS_COMPLETE) {
        return true;
    }
    f->status = SHARED_FAULT_STATUS_NONE;

    bool success = false;

    seL4_VCPUContext *vctx = vcpu_exit_get_context();

    switch (f->type) {
    case SHARED_FAULT_NONE:
        break;
    case SHARED_FAULT_EPT:
    case SHARED_FAULT_PIO:
        *vctx = f->vctx;
        success = f->success;
        break;
    default:
        LOG_VMM_ERR("invalid fault resume message: %d\n", f->type);
    }

    success = fault_handle_finalize(success);

    if (success) {
        microkit_vcpu_x86_on();
    }

    return success;
}
