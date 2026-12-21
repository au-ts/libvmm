# Copyright 2026, UNSW
# SPDX-License-Identifier: BSD-2-Clause
"""
Mirror of ../include/libvmm/config.h.

See the config struct documentation of Acacia for the operation of this file.
"""

from dataclasses import dataclass, field
from enum import IntEnum

from acacia import IRQ, ConfigStruct, IOPort, Map, ProtectionDomain

VMM_MAGIC = "vmm" + chr(0x1)
VMM_LOCAL_MAGIC = "vmml" + chr(0x1)

VMM_MAX_RAM_REGIONS = 3  # matches GUEST_MAX_RAM_REGIONS in include/libvmm/guest_ram.h
VMM_MAX_IRQS = 32
VMM_MAX_VCPUS = 32
VMM_MAX_DT_DEVICES = 32
VMM_MAX_IOPORTS = 16


class GuestMemoryKind(IntEnum):
    """vmm_config_ram_kind_t"""

    RAM = 0
    FLASH = 1


@dataclass
class GuestMemoryRegion:
    """vmm_config_ram_region_t: guest memory, and where the VMM sees it."""

    kind: GuestMemoryKind
    gpa: int
    # The size the guest is told about. The MR, and so its mappings, can be
    # larger because Acacia rounds big MRs up to whole large pages.
    size: int
    vmm_map: Map

    @property
    def end(self) -> int:
        return self.gpa + self.size

    @property
    def vmm_vaddr(self) -> int:
        return self.vmm_map.vaddr

    def to_config(self) -> ConfigStruct:
        return ConfigStruct(
            {
                "gpa": self.gpa,
                "size": self.size,
                "vmm_vaddr": self.vmm_vaddr,
                "kind": int(self.kind),
            },
            "vmm_config_ram_region_t",
        )


@dataclass
class PassthroughIrq:
    """vmm_config_irq_t: a host IRQ the VMM receives and injects into the guest."""

    irq: IRQ
    # What the guest sees: a GIC INTID on ARM, an I/O APIC pin on x86.
    guest_irq: int

    def to_config(self) -> ConfigStruct:
        return ConfigStruct(
            {"id": self.irq.id, "irq": self.guest_irq}, "vmm_config_irq_t"
        )


@dataclass
class GuestDtDevice:
    """vmm_config_guest_dt_device_t: a device described in the guest's device tree
    that require handling from the VMM. For example, virtIO MMIO emulation or Linux UIO
    for guest<->VMM communication."""

    name: str
    gpa_base: int
    size: int
    vmm_vaddr: int
    irq: int

    @property
    def gpa_end(self) -> int:
        return self.gpa_base + self.size

    def to_config(self) -> ConfigStruct:
        return ConfigStruct(
            {
                "name": self.name,
                "gpa_base": self.gpa_base,
                "size": self.size,
                "vmm_vaddr": self.vmm_vaddr,
                "irq": self.irq,
            },
            "vmm_config_guest_dt_device_t",
        )


def _ioport_to_config(ioport: IOPort) -> ConfigStruct:
    return ConfigStruct(
        {"id": ioport.id, "addr": ioport.addr, "size": ioport.size},
        "vmm_config_ioport_t",
    )


@dataclass
class VmmConfig:
    vmm: ProtectionDomain
    num_vcpus: int
    ram_regions: list[GuestMemoryRegion] = field(default_factory=list)
    irqs: list[PassthroughIrq] = field(default_factory=list)

    guest_vaddr: int = 0
    ch_base: int = 0

    # DTB guests only.
    dtb: int = 0
    initrd: int = 0
    guest_dt_devices: list[GuestDtDevice] = field(default_factory=list)

    # ARM guests only.
    gic_dist_gpa: int = 0
    gic_redist_gpa: int = 0

    # x86 guests only.
    tsc_bootinfo_mr_hva: int = 0

    def to_config_struct(self, target_file: str) -> ConfigStruct:
        fields = {
            "magic": VMM_MAGIC,
            "guest_vaddr": self.guest_vaddr,
            "num_vcpus": self.num_vcpus,
            "ch_base": self.ch_base,
            "num_ram_regions": len(self.ram_regions),
            "ram_regions": [r.to_config() for r in self.ram_regions],
            "dtb_gpa": self.dtb,
            "initrd_gpa": self.initrd,
            "num_dt_devices": len(self.guest_dt_devices),
            "dt_devices": [dt_dev.to_config() for dt_dev in self.guest_dt_devices],
            "num_irqs": len(self.irqs),
            "irqs": [i.to_config() for i in self.irqs],
            "gic_dist_gpa": self.gic_dist_gpa,
            "gic_redist_gpa": self.gic_redist_gpa,
            "tsc_bootinfo_mr": self.tsc_bootinfo_mr_hva,
        }
        return ConfigStruct(
            fields,
            type_name="vmm_config_t",
            section_name="vmm_config",
            target_file=target_file,
        )


@dataclass
class VmmLocalConfig:
    vmm: ProtectionDomain
    bsp: int
    index: int

    guest_vaddr: int = 0

    ioports: list[IOPort] = field(default_factory=list)

    def to_config_struct(self, target_file: str) -> ConfigStruct:
        # Checked in __init__ of LibvmmVirtMachine
        assert self.vmm.vm is not None

        fields = {
            "magic": VMM_LOCAL_MAGIC,
            "guest_vaddr": self.guest_vaddr,
            "bsp": self.bsp,
            "index": self.index,
            "num_ioports": len(self.ioports),
            "ioports": [_ioport_to_config(io) for io in self.ioports],
        }
        return ConfigStruct(
            fields,
            type_name="vmm_local_config_t",
            section_name="vmm_local_config",
            target_file=target_file,
        )
