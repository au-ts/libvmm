<!--
     Copyright 2026, UNSW
     SPDX-License-Identifier: CC-BY-SA-4.0
-->

# Virtual Network Switch example

This example shows off four VMs on different cores communicating
with each other using a Virtual Network Switch (VSwitch) component
implemented in sDDF. See [this document](../../dep/sddf/docs/network/vswitch.md)
for more details on how the VSwitch works.

Traffic flows in and out of the VMs through the emulated virtIO PCI network
device. The ACL in the metaprogram controls which VM can and can't talk
to another.

This is a high level overview of the system and the ACL rules:

![Arch diagram](docs/arch_diagram.png)

In-guest networking is implemented in this example similarly
to the `virtio_pci` example.

The example currently works on the following platforms:

* QEMU virt AArch64
* HardKernel Odroid-C4
* Avnet MaaXBoard
* x86-64 (QEMU only)
* Zynq UltraScale MPSoC ZCU102 Eval Kit

### Metaprogram

Unlike the other examples, this one uses a metaprogram (`meta.py`) with
the [Acacia](https://github.com/au-ts/microkit_acacia) tooling to generate the
System Description File (SDF) and other necessary artefacts. Previously,
SDFs were written manually, along with C headers for sDDF-specific configurations,
but this approach was tedious and error-prone. With this tooling, we can describe
the system at a higher level, automating the generation of system-specific data.

## Dependencies

In addition to the dependencies outlined in the top-level README, the following
dependencies are needed:
* acacia (for generating the System Description File with a metaprogram).

### Linux

On apt based Linux distributions run the following commands:
```sh
sudo apt-get install dosfstools gdisk
pip3 install git+https://github.com/au-ts/microkit_acacia
```

If you get `error: externally-managed-environment` when installing via pip, please
create a virtual environment to use with libvmm.
```sh
python3 -m venv YOUR_VENV_NAME
source ./YOUR_VENV_NAME/bin/activate
pip3 install git+https://github.com/au-ts/microkit_acacia
```

### macOS

On macOS, you can install the dependencies via Homebrew:
```sh
brew install dosfstools
pip3 install git+https://github.com/au-ts/microkit_acacia
```

If you get `error: externally-managed-environment` when installing via pip, please
create a virtual environment to use with libvmm.
```sh
python3 -m venv YOUR_VENV_NAME
source ./YOUR_VENV_NAME/bin/activate
pip3 install git+https://github.com/au-ts/microkit_acacia
```

### Nix

There is a Nix flake available in the repository, so you can get a development shell via:
```sh
nix develop
```

Note that this will set the `MICROKIT_SDK` environment variable to the SDK path, you do not
need to download the Microkit SDK manually.

## Building

```sh
make MICROKIT_BOARD=<BOARD> MICROKIT_SDK=/path/to/sdk
```

Where `<BOARD>` is one of:

* `qemu_virt_aarch64`
* `maaxboard`

Other configuration options can be passed to the Makefile such as `MICROKIT_CONFIG`
and `BUILD_DIR`, see the Makefile for details.

By default the build system fetches the Linux kernel and initrd images from
Trustworthy Systems' website. To use your own images, specify `LINUX` and/or
`INITRD`. For example:

```sh
make MICROKIT_BOARD=qemu_virt_aarch64 MICROKIT_SDK=/path/to/sdk LINUX=/path/to/linux INITRD=/path/to/initrd
```

If you would like to simulate the QEMU board you can run the following command:
```sh
make MICROKIT_BOARD=qemu_virt_aarch64 MICROKIT_SDK=/path/to/sdk qemu
```

This will build the example code as well as run the QEMU command to simulate a
system running the whole system.

## Running

When the system boots, the 4 VMMs and their respective VM will start at the
same time, so their outputs will interweave, this is expected. The VMs need
a few seconds to complete their boot process, once you get this output the
system is ready:

![VSwitch ready](docs/bootup.png)

Each VM has its own text colour:
- VM 0 is red,
- VM 1 is green,
- VM 2 is yellow,
- VM 3 is blue.

Make a note of the VMs' IP addresses. All VMs can access the internet.

You can switch between them by pressing `Ctrl + \`, then press the number you
want to switch to, and press `Enter`.

The username to login is `root`. There is no password required.

You can now test the VSwitch functionality. For example, VM 0 can ping
VM 1:

![Example 1](docs/example_1.png)

But VM 1 can't ping VM 2:

![Example 2](docs/example_2.png)

### ARM

For instructions on how to load the image, please refer to the Microkit manual section for your board:
https://github.com/seL4/microkit/blob/main/docs/manual.md#board-support-packages-bsps.

### x86-64

This example only support QEMU target on x86-64.

QEMU's Tiny Code Generator (TCG) emulates ARM's virtualisation extensions, but
not x86's. To run this example you therefore need:

- an x86-64 Intel CPU with virtualisation (VT-x) enabled in your BIOS,
- a Linux host, and
- KVM enabled.

### QEMU troubleshooting

We use native sDDF VirtIO network driver for networking. It currently relies on
hardcoded physical addresses for the device registers, because sDDF does not yet
have merged ACPI and PCI drivers to handle dynamic mapping. As a result, the driver
will crash if your QEMU instance places the registers at addresses it does not expect.
This limitation will disappear once the ACPI and PCI drivers are merged into sDDF.

Unlike the `virtio_pci` example, the problem is harder to spot. As the 4 independent cores
will write to the serial console at the same time, garbling the output. Wait until the 4 VMs
have completed booting. If you see `udhcpc` infinitely retrying DHCP, this is a telltale sign
that this is the problem:
```
udhcpc: broadcasting discover
udhcpc: broadcasting discover
udhcpc: broadcasting discover
udhcpc: broadcasting discover
udhcpc: broadcasting discover
udhcpc: broadcasting discover
```

If you hit this problem, retrieve the correct physical addresses from QEMU and
update your configuration by hand, as follows.

### 1. Open the QEMU monitor

While QEMU is running, press <kbd>Ctrl</kbd> + <kbd>a</kbd>, in the terminal,
release both keys, then press <kbd>c</kbd>.
You will be dropped at the QEMU monitor prompt:

```
QEMU 11.0.2 monitor - type 'help' for more information
(qemu)
```

### 2. Retrieve the PCI information

At the prompt, type `info pci` to list the connected devices and their memory
allocations. The output will look something like this:

```
(qemu) info pci
  Bus  0, device   0, function 0:
    Host bridge: PCI device 8086:1237
      PCI subsystem 1af4:1100
      id ""
  Bus  0, device   1, function 0:
    ISA bridge: PCI device 8086:7000
      PCI subsystem 1af4:1100
      id ""
  Bus  0, device   1, function 1:
    IDE controller: PCI device 8086:7010
      PCI subsystem 1af4:1100
      BAR4: I/O at 0xc020 [0xc02f]
      id ""
  Bus  0, device   1, function 3:
    Bridge: PCI device 8086:7113
      PCI subsystem 1af4:1100
      IRQ 9, pin A
      id ""
  Bus  0, device   2, function 0:
    Ethernet controller: PCI device 1af4:1000
      PCI subsystem 1af4:0001
      IRQ 10, pin A
      BAR0: I/O at 0xc000 [0xc01f]
      BAR1: 32 bit memory at 0xfebc0000 [0xfebc0fff]
      BAR4: 64 bit prefetchable memory at 0xfebfc000 [0xfebfffff]
      BAR6: 32 bit memory (not mapped)
      id ""
(qemu)
```

### 3. Update `meta.py`

In the Ethernet controller controller entries, find the line reading
`BAR4: 64 bit prefetchable memory at ...`. Replace `VIRTIO_NET_PCI_BAR_PADDR`
with the addresses your QEMU instance allocated. Check
that `VIRTIO_NET_PCI_IRQ` match the output too.
