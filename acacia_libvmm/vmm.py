# Copyright 2026, UNSW
# SPDX-License-Identifier: BSD-2-Clause
"""
Acacia subsystem for a libvmm VMM and its guest.

`LibvmmVirtMachine` creates the Microkit resources a guest needs (memory
regions, maps, IRQs, I/O ports, sDDF connections) and records what the VMM
needs to know about them in a `VmmConfig` (see config.py), which becomes the
VMM's `vmm_config_t`.

It is an Acacia Subsystem only so that Acacia collects that config struct.

One class covers both kinds of guest:

* DTB guests (ARM, and in the future RISC-V): the guest DTB is the source of
  truth. Guest RAM, the GIC vCPU interface (ARM), initrd and DTB placement
  are all created from it in __init__. You then add passthrough
  and virtIO MMIO devices on top. virtIO PCI devices are sets up in C,
  so no device node is taken.
* x86 guests: there is no DTB, so the user describes the guest with
  add_x86_ram, add_x86_flash and the add_passthrough_* methods.
"""

from dataclasses import dataclass
from itertools import combinations
from typing import TYPE_CHECKING

from acacia import (
    IRQ,
    Arch,
    ConfigStruct,
    DeviceTreeBlob,
    IOPort,
    IrqIoapic,
    Map,
    MemoryRegion,
    ProtectionDomain,
    Subsystem,
    SubsystemBuildError,
    System,
    VirtualMachine,
    build_hook,
    Channel,
)
from acacia.dtb import Arm_GIC
from acacia.util import require_positive

from .config import (
    VMM_MAX_DT_DEVICES,
    VMM_MAX_IOPORTS,
    VMM_MAX_IRQS,
    VMM_MAX_RAM_REGIONS,
    VMM_MAX_VCPUS,
    GuestDtDevice,
    GuestMemoryKind,
    GuestMemoryRegion,
    PassthroughIrq,
    VmmConfig,
    VmmLocalConfig,
)

if TYPE_CHECKING:
    from acacia_sddf import sDDFBlk, sDDFEthernet, sDDFSerial, sDDFTimer

GUEST_T_SIZE = 0x1000

# x86 guest physical memory map. Must match include/libvmm/arch/x86_64/memory_space.h.
X86_LOW_RAM_START_GPA = 0x0
X86_LAPIC_GPA = 0xFEE0_0000
X86_LAPIC_SIZE = 0x1000
X86_HIGH_RAM_START_GPA = 0x1_0000_0000
# Firmware flash ends at 4GiB, where the CPU's reset vector is.
X86_FLASH_END_GPA = X86_HIGH_RAM_START_GPA
# How much RAM add_x86_ram() puts below 4GiB by default. It must stay below the
# PCI MMIO window that the guest's DSDT advertises, amongst other things like the LAPIC,
# IOAPIC, HPET, etc.
X86_DEFAULT_LOW_RAM_LIMIT = 0x8000_0000

# One MR for the physical GIC vCPU interface, shared by every VMM in the system.
GIC_VCPU_MR_NAME = "gic_vcpu"
# Same idea for the x86 TSC frequency MR to be filled from kernel bootinfo
X86_TSC_FREQ_BOOTINFO_MR_NAME = "tsc_freq_bootinfo"


class LibvmmVirtMachine(Subsystem):
    def __init__(
        self,
        sdf: System,
        vmm: ProtectionDomain,
        guest_dtb: DeviceTreeBlob | None = None,
        *,
        one_to_one_ram: bool = False,
        vmm_local: list[ProtectionDomain] | None = None,
        ch_base: int = 0,
    ) -> None:
        """
        :param vmm: VMM PD. Must already own the guest via `vmm.add_vm()`.
        :param guest_dtb: Guest DTB. Required on ARM/RISC-V, must be None on x86.
        :param one_to_one_ram: Back guest RAM with the physical memory at the
            same address as its GPA. Non-x86 guests only.
        """
        if sdf.arch.is_x86():
            if vmm.vm is not None:
                raise ValueError(
                    f"x86 IO VMM PD '{vmm.name}' has a virtual machine. Virtual Machines can only be added to local VMMs."
                )
            if guest_dtb is not None:
                raise ValueError("x86 guests are described by ACPI, not a DTB")
            if one_to_one_ram:
                raise ValueError(
                    "one_to_one_ram is not supported on x86, use the VT-d IOMMU instead"
                )

            if vmm_local is None or len(vmm_local) == 0:
                raise ValueError("x86 guests must have at least one local VMM")
            num_vcpus = len(vmm_local)
            if num_vcpus > VMM_MAX_VCPUS:
                raise ValueError(
                    f"libvmm supports at most {VMM_MAX_VCPUS} vCPUs per cluster"
                )
            for v in vmm_local:
                self._check_x86_local_vmm(sdf, v)
        else:
            if vmm.vm is None:
                raise ValueError(
                    f"VMM PD '{vmm.name}' has no virtual machine, call vmm.add_vm() first"
                )
            if guest_dtb is None:
                raise ValueError("ARM and RISC-V guests need a guest DTB")

            # libvmm uses vCPU IDs as indices on ARM.
            ids = sorted(v.id for v in vmm.vm.vcpus)
            if not ids:
                raise ValueError(f"VM '{vmm.vm.name}' has no vCPUs")
            if len(ids) > VMM_MAX_VCPUS:
                raise ValueError(
                    f"libvmm supports at most {VMM_MAX_VCPUS} vCPUs per VM"
                )
            if ids != list(range(len(ids))):
                raise ValueError(
                    f"VM '{vmm.vm.name}' needs vCPU IDs 0 to {len(ids) - 1}, not {ids}"
                )

            num_vcpus = len(vmm.vm.vcpus or [])

        super().__init__(sdf, f"libvmm_{vmm.name}", clients_allowed=False)

        self._vmm: ProtectionDomain = vmm
        self.vmm_local: list[ProtectionDomain] = vmm_local or []
        self.guest_dtb: DeviceTreeBlob | None = guest_dtb
        self.ch_base: int = ch_base
        self.config: VmmConfig = VmmConfig(vmm, num_vcpus, ch_base=ch_base)
        self.config_local: list[VmmLocalConfig] = [
            VmmLocalConfig(v, bsp=i == 0, index=i) for i, v in enumerate(self.vmm_local)
        ]
        self.gic_vcpu_mr: MemoryRegion | None = None

        self._map_guest_struct()

        # @chino revisit for arm refactor
        if sdf.arch.is_x86():
            self._setup_channels(ch_base)

        if guest_dtb is not None:
            self._configure_from_guest_dtb(one_to_one_ram)

        if sdf.arch.is_x86():
            self._map_x86_tsc_boot_info_mr()

    @property
    def vmm(self) -> ProtectionDomain:
        """The VMM PD. Read-only, as everything this subsystem creates belongs to it."""
        return self._vmm

    @property
    def vms(self) -> list[VirtualMachine]:
        """The list of Microkit virtual machines."""
        if self.sdf.arch.is_x86():
            return [vmm.vm for vmm in self.vmm_local if vmm.vm]
        else:
            assert self._vmm.vm is not None
            return [self._vmm.vm]

    # ------------------------------------------------------------------
    # Guest vCPU
    # ------------------------------------------------------------------

    @staticmethod
    def _check_x86_local_vmm(sdf: System, vmm: ProtectionDomain):
        """Add a local VMM to the vmm cluster."""
        if not sdf.arch.is_x86():
            raise ValueError("add_x86_flash() is x86 only")

        if vmm.vm is None:
            raise ValueError(
                f"VMM PD '{vmm.name}' has no virtual machine, call vmm.add_vm() first"
            )

        vcpus = len(vmm.vm.vcpus)
        if vcpus != 1:
            raise ValueError(
                f"An x86 local VMM drives exactly one vCPU. '{vmm.vm.name}' has {vcpus}"
            )

    # ------------------------------------------------------------------
    # Guest memory
    # ------------------------------------------------------------------

    def _add_ram(
        self,
        gpa: int,
        size: int,
        *,
        kind: GuestMemoryKind = GuestMemoryKind.RAM,
        name: str | None = None,
        paddr: int | None = None,
        vmm_vaddr: int | None = None,
    ):
        """
        Add guest memory at `gpa`, automatically mapped rwx into the guest and rw into the VMM.

        :param kind: RAM, or FLASH for firmware.
        :param name: MR name. Defaults to guest_<vm>_<kind>_<sequence>.
        :param paddr: Back the region with this physical memory. It is not recommended to
                      use this option on x86 due to its dynamic memory nature.
        :param vmm_vaddr: Where the VMM sees the region. Automatically allocated by default.
        """
        assert size > 0

        arch = self.sdf.arch
        if not (arch.addr_is_page_aligned(gpa) and arch.addr_is_page_aligned(size)):
            raise ValueError(f"Guest memory [{gpa:#x}, +{size:#x}) is not page aligned")
        if len(self.config.ram_regions) >= VMM_MAX_RAM_REGIONS:
            raise ValueError(
                f"libvmm supports at most {VMM_MAX_RAM_REGIONS} guest memory regions"
            )

        if name is None:
            n = sum(1 for r in self.config.ram_regions if r.kind == kind)
            name = f"guest_{self.vmm.name}_{kind.name.lower()}_{n}"

        mr = MemoryRegion(self.sdf, name, size, paddr=paddr)
        self._check_gpa_range_free(gpa, mr.size, f"Guest memory '{mr.name}'")

        for vm in self.vms:
            vm.add_map(Map(mr, gpa, "rwx"))

        if vmm_vaddr is None:
            vmm_map = self.vmm.create_automap(mr, "rw")
        else:
            vmm_map = Map(mr, vmm_vaddr, "rw")
            self.vmm.add_map(vmm_map)

        for v in self.vmm_local:
            v.add_map(Map(mr, vmm_map.vaddr, "rw"))

        region = GuestMemoryRegion(kind, gpa, size, vmm_map)
        self.config.ram_regions.append(region)

    def _ram_region_containing(
        self, gpa: int, size: int = 1
    ) -> GuestMemoryRegion | None:
        """
        Returns a guest memory range containing the requested GPA and size.
        """
        return next(
            (
                r
                for r in self.config.ram_regions
                if r.gpa <= gpa and gpa + size <= r.end
            ),
            None,
        )

    def add_x86_ram(self, size: int, low_ram_limit: int = X86_DEFAULT_LOW_RAM_LIMIT):
        """
        Add `size` bytes of guest RAM using the classical PC layout: up to `low_ram_limit`
        bytes from GPA 0, and the rest from 4GiB onwards. This implies that any RAM above
        `low_ram_limit` will be created as a high RAM region.

        `low_ram_limit` must stay below the PCI MMIO window that your DSDT
        advertises, amongst other things like the APIC and HPET.
        """
        require_positive(size, "size arg for add_x86_ram()")
        if not self.sdf.arch.is_x86():
            raise ValueError("add_x86_ram() is x86 only")

        low_size = min(size, low_ram_limit)
        high_size = size - low_size
        self._add_ram(
            X86_LOW_RAM_START_GPA,
            low_size,
            name=f"guest_{self.vmm.name}_ram_low",
        )
        if high_size > 0:
            self._add_ram(
                X86_HIGH_RAM_START_GPA,
                high_size,
                name=f"guest_{self.vmm.name}_ram_high",
            )

    def add_x86_flash(self, size: int):
        """Add firmware flash (e.g. OVMF) that ends at 4GiB."""
        require_positive(size, "size arg for add_x86_flash()")
        if not self.sdf.arch.is_x86():
            raise ValueError("add_x86_flash() is x86 only")

        gpa = X86_FLASH_END_GPA - size
        lapic_end = X86_LAPIC_GPA + X86_LAPIC_SIZE
        if gpa < lapic_end:
            raise ValueError(
                f"{size:#x} bytes of flash would run into the "
                f"LAPIC, which end at {lapic_end:#x}"
            )
        self._add_ram(gpa, size, kind=GuestMemoryKind.FLASH)

    # ------------------------------------------------------------------
    # Passthrough
    # ------------------------------------------------------------------

    def add_passthrough_mmio(
        self,
        paddr: int,
        size: int,
        *,
        gpa: int | None = None,
        name: str | None = None,
    ):
        """
        Map device MMIO at host physical `paddr` into the guest, uncached, at
        `gpa` (by default the same address). The range is widened to whole
        pages.

        Devices can share a page, so an MR that already covers exactly this
        range is reused rather than duplicated.
        """
        require_positive(size, "size arg for add_passthrough_mmio()")
        arch = self.sdf.arch
        base = arch.rounddown_to_page(paddr)
        size = arch.roundup_to_page(paddr + size) - base
        if gpa is None:
            gpa = base
        if not arch.addr_is_page_aligned(gpa):
            raise ValueError(f"Passthrough GPA {gpa:#x} is not page aligned")

        mr = self._device_mr(base, size, name)
        for v in self.vms:
            for m in v.maps:
                if m.mr is mr and m.vaddr == gpa:
                    # Another device on the same page already mapped it.
                    return

        self._check_gpa_range_free(gpa, mr.size, f"Passthrough MMIO '{mr.name}'")
        guest_map = Map(mr, gpa, "rw")
        for v in self.vms:
            v.add_map(guest_map)

    def add_passthrough_irq(self, irq: IRQ, guest_irq: int | None = None):
        """
        Route a host IRQ to the VMM for injection into the guest.

        `guest_irq` is what the guest sees: a GIC INTID on ARM, an I/O APIC pin
        on x86. It defaults to the host IRQ number (ARM) or I/O APIC pin (x86).
        """
        if guest_irq is None:
            if isinstance(irq, IrqIoapic):
                guest_irq = irq.pin
            else:
                guest_irq = irq.number
        if len(self.config.irqs) >= VMM_MAX_IRQS:
            raise ValueError(f"libvmm supports at most {VMM_MAX_IRQS} passthrough IRQs")

        self.vmm.add_irq(irq)
        self.config.irqs.append(PassthroughIrq(irq, guest_irq))

    def add_passthrough_ioport(self, addr: int, size: int):
        """Give the guest access to the x86 I/O ports [addr, addr + size)."""
        require_positive(size, "size arg for add_passthrough_ioport()")
        if not self.sdf.arch.is_x86():
            raise ValueError("add_passthrough_ioport() is x86 only")

        for v, config in zip(self.vmm_local, self.config_local):
            if len(config.ioports) >= VMM_MAX_IOPORTS:
                raise ValueError(
                    f"libvmm supports at most {VMM_MAX_IOPORTS} passthrough I/O port ranges"
                )

            ioport = IOPort(addr, size)

            # @chino we can't actually pass through an I/O Port twice
            v.add_ioport(ioport)

            config.ioports.append(ioport)

    def add_passthrough_dt_device(self, node_path: str) -> None:
        """Pass through every MMIO region and IRQ of the device at `node_path` in the host DTB."""
        dtb = self.sdf.dtb
        if dtb is None:
            raise ValueError(
                "add_passthrough_dt_device needs the host DTB, pass it to System"
            )
        arch = self.sdf.arch
        node = dtb.get_node_by_path(node_path)
        if dtb.get_node_prop(node, "reg") is not None:
            regs = dtb.get_node_regs(node)
            for i, (addr, size) in enumerate(regs):
                paddr = dtb.get_reg_paddr(arch, node, addr, align_to_page=False)
                name = node.name if len(regs) == 1 else f"{node.name}/{i}"
                self.add_passthrough_mmio(paddr, size, name=name)
        for irq in dtb.get_parsed_irqs(node, arch):
            self.add_passthrough_irq(irq)

    def add_virtio_mmio_device(self, node_path: str):
        """
        Record the virtIO MMIO device at `node_path` in the guest DTB. Its region
        stays unmapped, so guest accesses fault into the VMM, which emulates it.
        Caller must add the VMM as a client to the appropriate sDDF subsystem.
        """
        if self.sdf.arch.is_x86():
            raise ValueError(
                "x86 guests use virtIO PCI and is not DT-based. So just add the VMM as a client of the appropriate sDDF subsystem and set it up in C"
            )

        assert self.guest_dtb is not None
        node = self.guest_dtb.get_node_by_path(node_path)
        regs, irqs = self.guest_dtb.get_node_regs(node), self.guest_dtb.get_parsed_irqs(
            node, self.sdf.arch
        )
        if len(regs) != 1:
            raise ValueError(
                f"virtIO device '{node.path}': expected 1 region, found {len(regs)}"
            )
        if len(irqs) != 1:
            raise ValueError(
                f"virtIO device '{node.path}': expected 1 interrupt, found {len(irqs)}"
            )
        if len(self.config.guest_dt_devices) >= VMM_MAX_DT_DEVICES:
            raise ValueError(
                f"libvmm supports at most {VMM_MAX_DT_DEVICES} guest DT-based devices"
            )

        paddr, size = regs[0]
        self._check_gpa_range_free(paddr, size, f"virtIO device '{node.path}'")

        device = GuestDtDevice(node.name, paddr, size, 0, irqs[0].number)
        self.config.guest_dt_devices.append(device)

    # ------------------------------------------------------------------
    # Build
    # ------------------------------------------------------------------

    @build_hook
    def check_guest(self) -> None:
        if not any(r.kind == GuestMemoryKind.RAM for r in self.config.ram_regions):
            raise SubsystemBuildError(f"{self}: guest '{self.vmm.name}' has no RAM")

    def generate_config_structs(self) -> list[ConfigStruct]:
        return [
            self.config.to_config_struct(target_file=self.vmm.prog_image),
            *[
                struct
                for v, config in zip(self.vmm_local, self.config_local)
                for struct in [
                    self.config.to_config_struct(target_file=v.prog_image),
                    config.to_config_struct(target_file=v.prog_image),
                ]
            ],
        ]

    # ------------------------------------------------------------------
    # Setting shared structures
    # ------------------------------------------------------------------

    def _map_guest_struct(self) -> None:
        name = f"guest_{self.vmm.name}_guest_t"
        mr = MemoryRegion(self.sdf, name, GUEST_T_SIZE)

        vmm_map = self.vmm.create_automap(mr, "rw")
        self.config.guest_vaddr = vmm_map.vaddr

        for i, v in enumerate(self.vmm_local):
            vmm_local_map = v.create_automap(mr, "rw")
            self.config_local[i].guest_vaddr = vmm_local_map.vaddr

    def _setup_channels(self, ch_base: int) -> None:
        pds = [self.vmm, *self.vmm_local]
        for (i, pd_i), (j, pd_j) in combinations(enumerate(pds), 2):
            Channel(
                self.sdf,
                Channel.End(pd_i, can_notify=True, ch_id=self.ch_base + j),
                Channel.End(pd_j, can_notify=True, ch_id=self.ch_base + i),
            )

    # ------------------------------------------------------------------
    # Setting up a x86 guest
    # ------------------------------------------------------------------

    def _map_x86_tsc_boot_info_mr(self) -> None:
        mr = next(
            (m for m in self.sdf.mrs if m.name == X86_TSC_FREQ_BOOTINFO_MR_NAME), None
        )
        if mr is None:
            mr = MemoryRegion(
                self.sdf,
                X86_TSC_FREQ_BOOTINFO_MR_NAME,
                self.sdf.arch.default_page_size_bytes(),
                prefill_bootinfo="x86_tsc_freq",
            )

        map = self.vmm.create_automap(mr, "r")
        self.config.tsc_bootinfo_mr_hva = map.vaddr

    # ------------------------------------------------------------------
    # Setting up a DTB guest
    # ------------------------------------------------------------------

    def _initrd_from_guest_dtb(self) -> tuple[int, int]:
        """The initrd that /chosen points Linux at."""
        assert self.guest_dtb is not None
        chosen = next(
            (n for n in self.guest_dtb.nodes.values() if n.path == "/chosen"), None
        )
        if chosen is None:
            raise ValueError("/chosen node does not exist")

        initrd_start_prop = self.guest_dtb.get_node_prop(chosen, "linux,initrd-start")
        start = (
            int.from_bytes(initrd_start_prop, byteorder="big")
            if initrd_start_prop is not None
            else None
        )

        initrd_end_prop = self.guest_dtb.get_node_prop(chosen, "linux,initrd-end")
        end = (
            int.from_bytes(initrd_end_prop, byteorder="big")
            if initrd_end_prop is not None
            else None
        )

        if start is None and end is None:
            raise ValueError("/chosen does not describe initrd placement")
        if start is None or end is None:
            raise ValueError(
                "/chosen has only one of linux,initrd-start and linux,initrd-end"
            )
        if end <= start:
            raise ValueError(f"initrd end {end:#x} is not after its start {start:#x}")
        return (start, end - start)

    def _configure_from_guest_dtb(self, one_to_one_ram: bool) -> None:
        if self.sdf.arch.is_arm():
            self._configure_gic()

        assert self.guest_dtb is not None
        memory = self.guest_dtb.get_memory()
        if not memory:
            raise ValueError(f"Guest DTB for '{self.vmm.name}' has no memory node")
        for gpa, size in memory:
            # The VMM sees guest RAM at vaddr == GPA, as the hand-written ARM VMMs did.
            self._add_ram(
                gpa, size, paddr=gpa if one_to_one_ram else None, vmm_vaddr=gpa
            )

        dtb_size = len(self.guest_dtb.fdt.as_bytearray())
        self._place_initrd_and_dtb(self._initrd_from_guest_dtb(), dtb_size)

    def _configure_gic(self) -> None:
        """Show the guest the host GIC's vCPU interface where it expects the CPU interface."""
        assert self.guest_dtb
        arch = self.sdf.arch
        assert arch.is_arm()
        guest_gic = Arm_GIC.create(arch, self.guest_dtb)
        if len(guest_gic.redists) > 1:
            raise ValueError(
                f"Guest DTB for '{self.vmm.name}': libvmm supports only one GICR region"
            )
        if guest_gic.redist_stride is not None and guest_gic.redist_stride != 0:
            raise ValueError(
                f"Guest DTB for '{self.vmm.name}': libvmm assume that GICR stride is zero for GICv3!"
            )

        self.config.gic_dist_gpa = guest_gic.dist.paddr
        self.config.gic_redist_gpa = (
            guest_gic.redists[0].paddr if len(guest_gic.redists) > 0 else 0
        )

        if not guest_gic.has_mmio_cpu_interface():
            return  # GICv3 with a system register CPU interface.

        # We have a GICv2.
        if self.sdf.dtb is None:
            raise ValueError("Mapping the GIC vCPU interface needs the host's DTB")

        host_gic = Arm_GIC.create(arch, self.sdf.dtb)
        if host_gic.vcpu is None:
            # Should be impossible since Microkit assume all ARM platforms support VHE
            raise ValueError("Host DTB has no GIC vCPU interface (GICV) 'reg' entry.")

        mr = next((m for m in self.sdf.mrs if m.name == GIC_VCPU_MR_NAME), None)
        if mr is None:
            mr = MemoryRegion(
                self.sdf,
                GIC_VCPU_MR_NAME,
                arch.roundup_to_page(host_gic.vcpu.size),
                paddr=host_gic.vcpu.paddr,
                cached=False,
            )
        self.gic_vcpu_mr = mr
        assert guest_gic.cpu is not None
        self._check_gpa_range_free(guest_gic.cpu.paddr, mr.size, "GIC CPU interface")
        # @chino revisit for arm refactor
        self.vmm.add_map(Map(mr, guest_gic.cpu.paddr, "rw"))

    def _place_initrd_and_dtb(self, initrd: tuple[int, int], dtb_size: int) -> None:
        """
        The initrd stays where /chosen says. The DTB goes in the same RAM
        region, page aligned: straight after the initrd, else before it.
        """
        start, size = initrd
        region = self._ram_region_containing(start, size)
        if region is None:
            raise ValueError(
                f"initrd [{start:#x}, +{size:#x}) is not inside guest RAM of '{self.vmm.name}'"
            )
        self.config.initrd = start

        dtb_gpa = _find_dtb_gpa(self.sdf.arch, region, dtb_size, initrd)
        if dtb_gpa is None:
            raise ValueError(
                f"No room for a {dtb_size:#x} byte DTB in guest RAM of '{self.vmm.name}'"
            )
        self.config.dtb = dtb_gpa

    # ------------------------------------------------------------------
    # Helpers
    # ------------------------------------------------------------------

    def _check_gpa_range_free(self, gpa: int, size: int, what: str) -> None:
        """Raise if anything already claims part of [gpa, gpa + size) in the guest."""
        end = gpa + size
        for v in self.vms:
            for m in v.maps:
                if _overlaps(gpa, end, m.vaddr, m.end_vaddr):
                    raise ValueError(
                        f"{what} at [{gpa:#x}, {end:#x}) overlaps '{m.mr.name}' "
                        f"at [{m.vaddr:#x}, {m.end_vaddr:#x})"
                    )
        for d in self.config.guest_dt_devices:
            if _overlaps(gpa, end, d.gpa_base, d.gpa_end):
                raise ValueError(
                    f"{what} at [{gpa:#x}, {end:#x}) overlaps the DT device "
                    f"at [{d.gpa_base:#x}, {d.gpa_end:#x})"
                )

    def _device_mr(self, paddr: int, size: int, name: str | None) -> MemoryRegion:
        """The uncached MR for [paddr, paddr + size), created if it doesn't exist yet."""
        for v in self.vms:
            for existing_map in v.maps:
                mr = existing_map.mr
                if mr.paddr is None or not _overlaps(
                    paddr, paddr + size, mr.paddr, mr.paddr + mr.size
                ):
                    continue
                if mr.paddr == paddr and mr.size >= size and not mr.cached:
                    return mr
            raise ValueError(f"Device MMIO [{paddr:#x}, +{size:#x}) overlaps {mr}")
        return MemoryRegion(
            self.sdf,
            name or f"{self.vmm.name}_mmio_{paddr:x}",
            size,
            paddr=paddr,
            cached=False,
        )


def _find_dtb_gpa(
    arch: Arch, region: GuestMemoryRegion, dtb_size: int, initrd: tuple[int, int]
) -> int | None:
    """See LibvmmVirtMachine._place_initrd_and_dtb()."""
    size = arch.roundup_to_page(dtb_size)
    start, initrd_size = initrd
    candidates = [
        arch.roundup_to_page(start + initrd_size),
        arch.rounddown_to_page(start) - size,
    ]
    return next(
        (gpa for gpa in candidates if region.gpa <= gpa and gpa + size <= region.end),
        None,
    )


def _overlaps(a_start: int, a_end: int, b_start: int, b_end: int) -> bool:
    return a_start < b_end and b_start < a_end
