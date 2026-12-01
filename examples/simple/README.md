<!--
     Copyright 2024, UNSW
     SPDX-License-Identifier: CC-BY-SA-4.0
-->

# A simple VMM for running Linux guests

This example is a minimal VMM that supports Linux guests and a basic
buildroot/BusyBox root file system. This gives a basic command-line with some
common Linux utilities.

The example currently works on the following platforms:

* QEMU virt AArch64
* HardKernel Odroid-C4
* Avnet MaaXBoard
* Raspberry Pi 4B
* x86_64
* Zynq UltraScale MPSoC ZCU102 Eval Kit

## Building

```sh
make MICROKIT_BOARD=<BOARD> MICROKIT_SDK=/path/to/sdk
```

Where `<MICROKIT_BOARD>` is one of:

* `qemu_virt_aarch64`
* `odroidc4`
* `maaxboard`
* `rpi4b_1gb` (you can run the produced image on the higher RAM variants)
* `x86_64_generic_vtx`
* `zcu102`

Other configuration options can be passed to the Makefile such as `MICROKIT_CONFIG`
and `BUILD_DIR`, see the Makefile for details.

If you would like to simulate the QEMU board you can run the following command:
```sh
make MICROKIT_BOARD=qemu_virt_aarch64 MICROKIT_SDK=/path/to/sdk qemu
```

This will build the example code as well as run the QEMU command to simulate a
system running the whole system.

By default the build system fetches the Linux kernel and initrd images from
Trustworthy Systems' website on-demand. To override this and use your own images,
specify `LINUX` and/or `INITRD`. For example:

```sh
make MICROKIT_BOARD=qemu_virt_aarch64 MICROKIT_SDK=/path/to/sdk LINUX=/path/to/linux INITRD=/path/to/initrd qemu
```

## Running

The username to login is `root`. There is no password required.

### ARM

For instructions on how to load the image, please refer to the Microkit manual section for your board:
https://github.com/seL4/microkit/blob/main/docs/manual.md#board-support-packages-bsps.

### x86_64

#### QEMU

QEMU's Tiny Code Generator (TCG) emulates ARM's virtualisation extensions, but
not x86's. To run this example you therefore need:

- an x86_64 Intel CPU with virtualisation (VT-x) enabled in your BIOS,
- a Linux host, and
- KVM enabled.

#### Hardware

To run this example on hardware, you need an x86_64 Intel CPU with virtualisation (VT-x)
enabled in your BIOS.

On the software side, you will need to bring your own Multiboot 2-compliant bootloader
such as GRUB. Please see the seL4 docs website for an example:
https://docs.sel4.systems/Hardware/X64.html.
