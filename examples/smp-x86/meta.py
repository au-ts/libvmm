# Copyright 2026, UNSW
# SPDX-License-Identifier: BSD-2-Clause
import argparse
import sys
from pathlib import Path

from acacia import (
    Arch,
    DeviceTreeBlob,
    IrqIoapic,
    Map,
    MemoryRegion,
    ProtectionDomain,
    SchedulingProperties,
    System,
    VirtualMachine,
)
from acacia_sddf import BOARDS, Board, sDDFTimer

from acacia_libvmm import LibvmmVirtMachine

X86_GUEST_RAM_SIZE = 0x1000_0000


def generate(
    sdf: System,
    board: Board,
    partition: int,
    output_dir: str,
    sdf_file: str,
):
    # We build the VMM with LLVM UBSAN to detect UB which can use more than the default amount of
    # stack space.
    vmm_io = ProtectionDomain(
        sdf,
        name="vmm_io",
        prog_image="vmm_io.elf",
        stack_size=0x4000,
        priority=1,
    )

    vmm_local = ProtectionDomain(
        sdf,
        name="vmm_local",
        prog_image="vmm_local.elf",
        stack_size=0x4000,
        priority=0,
    )
    vm_local = VirtualMachine(name="linux-vcpu1", vcpus=[VirtualMachine.VCPU(id=0)])
    vmm_local.add_vm(vm_local)

    libvmm_vm = LibvmmVirtMachine(sdf, vmm_io, vmm_local=[vmm_local], ch_base=2)
    libvmm_vm.add_x86_ram(X86_GUEST_RAM_SIZE)

    # Timer subsystem
    timer = sDDFTimer(sdf, board.timer.compatible, board.timer.node_path)
    timer.add_client(vmm_io)

    # Passthrough COM1
    serial_irq = IrqIoapic(
        ioapic_id=0, pin=4, vector=41, trigger=IrqIoapic.Trigger.EDGE
    )
    libvmm_vm.add_passthrough_irq(serial_irq)
    libvmm_vm.add_passthrough_ioport(addr=0x3F8, size=8)

    # Allocate a shared struct for handoff data
    mr = MemoryRegion(sdf, "bsp_handoff", 0x1000)
    vmm_io.create_automap(mr, "rw").setvar_vaddr = "bsp_handoff_vaddr"
    vmm_local.create_automap(mr, "rw").setvar_vaddr = "bsp_handoff_vaddr"

    out_file = f"{output_dir}/{sdf_file}"
    sdf.make_config_structs(Path(output_dir))
    print(f"Saving to {out_file}")
    sdf.write_xml_file(out_file)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--sddf", required=True)
    parser.add_argument("--board", required=True, choices=[b.name for b in BOARDS])
    parser.add_argument("--output", required=True)
    parser.add_argument("--sdf", required=True)
    parser.add_argument("--partition")

    args = parser.parse_args()

    board = next(filter(lambda b: b.name == args.board, BOARDS))

    sdf = System(board.arch, board.paddr_top)
    partition = int(args.partition) if args.partition else board.partition

    generate(sdf, board, partition, args.output, args.sdf)
