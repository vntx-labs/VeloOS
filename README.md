# VeloOS

**VeloOS: Fast, minimal, and resilient. An independent 64-bit bare-metal operating system built from the ground up—not Linux, not a Linux distribution, and not derived from any existing OS kernel. Part of the 'Velo' ecosystem, engineered by Vantix (vntx-labs).**

---

## 🌌 Project Overview & Identity

VeloOS is an **independent, self-contained 64-bit operating system and brand** written from scratch for the x86_64 architecture.

* **Not Linux:** VeloOS contains **zero Linux kernel code**, does not run the Linux kernel, and is **not** a Linux distribution or UNIX derivative. Any similarity in directory names (`/bin`, `/etc`, `/dev`, `/proc`, `/sys`, `/tmp`) or familiar command names (`ls`, `cat`, `ps`) is purely for ergonomic developer/user familiarity inside VeloOS's own VFS—all underlying syscalls, drivers, memory management, ELF dynamic linking, and GUI protocols are 100% custom VeloOS implementations.
* **Vertical Integration:** From the custom UEFI bootloader (`BOOTX64.EFI`) to Ring-0 storage/USB/network drivers and the Ring-3 desktop compositor, every layer is designed specifically for VeloOS with zero external runtime dependencies.

---

## 🔥 Core Architecture & Implemented Features

* **Preemptive Multitasking & Ring-3 Isolation (**`sched.c`**,** `pmm_vmm.c`**):** Hardware-driven preemptive scheduler using the 100 Hz Local APIC timer, custom GDT/TSS/IDT, per-task `PML4` virtual address spaces with 1 GiB / 2 MiB huge-page splitting, and `FXSAVE`/`FXRSTOR` FPU/SSE context switching.
* **Custom Dynamic ELF Loader & Shared Runtime (**`loader.c`**,** `libvelo.so`**):** Dynamically loads `/usr/lib/libvelo.so` and resolves relocations and symbols at runtime for Ring-3 applications (`WM.BIN`, `DESKTOP.BIN`, `EXPLORER.BIN`, `NOTEPAD.BIN`, `BROWSER.BIN`, `SETUP.BIN`, `SH.BIN`, and `/bin/*.BIN` utilities).
* **Triple-Buffered Compositor & TrueType GUI (**`gfx.c`**,** `font_render.c`**):** Hardware-accelerated GOP framebuffer rendering with PAT Write-Combining, rounded window frames, drop shadows, dynamic viewport scaling, an `8x16` PSF2 console font, and embedded TrueType UI typography (`stb_truetype`).
* **UEFI Initrd &** `switch_root` **Bootflow (**`bootloader.c` **→** `kernel.c`**):** The custom UEFI bootloader loads `KERNEL.ELF` and the 64 MB `ROOTFS.IMG` initrd into RAM and passes RSDP, GOP, memory map, and boot-device signatures (MBR signature / GPT Disk & Partition GUID) to the kernel. The kernel boots from RAM (`ramdisk.c`), initializes all native hardware drivers, and executes `switch_root` onto the verified `ext4` root partition of the boot medium.
* **Native Storage & Filesystems (**`ahci.c`**,** `nvme.c`**,** `ext4.c`**,** `vfs.c`**):**
  * **AHCI (**`ahci.c`**):** Native SATA controller driver with BIOS/OS handoff, spec-compliant `PxCMD` stop/start sequencing, multi-PRDT DMA, unaligned bounce buffering, and `ATA FLUSH CACHE EXT` on shutdown.
  * **NVMe (**`nvme.c`**):** Native PCIe NVMe driver supporting `MDTS` discovery, multi-page `PRP1`/`PRP2`/PRP-List bursts (up to 256 KB per command), `512B` and `4Kn` native sectors, and `FLUSH` + `CC.SHN` shutdown notification.
  * **VFS &** `ext4` **(**`vfs.c`**,** `ext4.c`**,** `devfs.c`**,** `procfs.c`**,** `sysfs.c`**):** Extent-based `ext4` driver (MBR & GPT), custom virtual `/dev`, `/proc`, `/sys`, and `/tmp` nodes from second 1, plus a 256 KiB persistent overlay store (`/etc/velo-overlay.db`).
* **Native USB 2.0 & 3.0 Stacks (**`xhci.c`**,** `ehci.c`**):**
  * `xHCI` **(**`xhci.c`**):** Full USB 3.x host controller driver with `USBLEGSUP` BIOS/OS handoff, scratchpad buffers (`HCSPARAMS2` → `DCBAA[0]`), 32/64-byte context sizing (`HCCPARAMS1.CSZ`), 8/18-byte `GET_DESCRIPTOR` + `Evaluate Context`, SuperSpeed Endpoint Companion (`bMaxBurst`), nested hubs (up to depth 3 with TT routing), Boot-HID keyboard/mouse, and multi-TRB scatter-gather USB Mass Storage (`512B` & `4Kn`).
  * `EHCI` **(**`ehci.c`**):** Full USB 2.0 host controller driver with `EECP` BIOS/OS handoff, Intel Rate Matching Hub & external hub support, split transactions (`S-Mask`/`C-Mask` + `TT Hub/Port`) for Low/Full-Speed HID devices, and multi-qTD bursts + `REQUEST SENSE`/Bulk-Only reset recovery for USB Mass Storage.
* **ACPI Power Management (**`kernel.c`**):** FADT/DSDT `_S5_` AML parser for clean `poweroff` and `reboot` (FADT `RESET_REG`, `0xCF9`, and 8042 fallbacks) with storage cache flushes prior to poweroff/reboot.
* **Networking & CMOS RTC (**`net.c`**,** `rtc.c`**):** Native Intel `e1000` Gigabit Ethernet driver with DHCP, ARP, UDP, DNS caching, TCP sockets, and async HTTP; real-time CMOS RTC clock with timezone and automatic DST support.

### Virtual Consoles, Shell & Installer

* TTY 1 hosts the graphical desktop session; TTY 2 through TTY 8 provide direct text consoles without a window manager or compositor.
* `Alt`+`1` through `Alt`+`8` switch between sessions. `run desktop` returns from a text console to TTY 1. Pressing `Ctrl`+`Alt`+`Backspace` restarts the desktop session, resets kernel graphics state, and requires fresh authentication.
* `Alt`+`SysRq`+`T`, `Alt`+`SysRq`+`W`, and `Alt`+`SysRq`+`M` dump task states, sleeping tasks, and free physical memory diagnostics to the serial log.
* `Super` or clicking **VeloOS** opens the centered tile-based start menu; the bottom dock provides quick access to File Manager, Browser, Terminal, and Setup.
* Authentication uses salted PBKDF2-SHA-256 hashes stored in `/etc/velo.conf` (plaintext password fields are scrubbed before writing). Existing `/etc/hostname` configurations persist across boots.
* **Ring-3 Installer (**`apps/setup/setup.c`**):** Validates language, timezone, password confirmation, and target drives (`>=` source size). Clicking **Installieren** invokes `SYS_CLONE_DISK` (64 KB DMA bursts, partition-end boundary detection, and sparse zero-block skipping above LBA 8192) followed by `SYS_FINALIZE_SETUP` to write `/etc/velo.conf` and `/etc/hostname` directly onto the installed target drive.

---

## 📜 Legal Notice & Copyright Protection

### ⚠️ STRICT COPYRIGHT NOTICE

**Copyright © 2026 by Vantix (vntx-labs). All rights reserved.**

This operating system repository—including all source code (`.c`, `.h`), linker scripts, Makefiles, binary assets, and visual artwork (Vantix logo curves, custom icons)—is protected under **strict international copyright law**.

* **No Unauthorized Reproduction (No Derivatives / No Cloning):** Copying, cloning, forking into separate repositories (except for the purpose of submitting Pull Requests to this upstream repository), rebranding, or reusing portions of this codebase in other projects is strictly prohibited.
* **No Commercial Use:** Any commercial exploitation, integration into proprietary systems, or distribution/sale of binary images (`.efi`, `.img`) based on this codebase is illegal and will be pursued legally.
* **Privacy & Identity Protection:** The identity of the core developer (**Vantix / vntx-labs**) is strictly protected; any attempt to dox or link this identity to real-world individuals is prohibited.

### 🤝 Contribution Policy

As defined in the accompanying `LICENSE`, **contributions and collaboration are welcome** under the following conditions:

1. **Pull Requests:** Improvements, bugfixes, and feature additions must be submitted via official Pull Requests.
2. **Rights Assignment:** By submitting a Pull Request or contribution, you agree that your submitted code becomes part of the protected VeloOS ecosystem under the same copyright terms held by Vantix.
3. **Open-Source Integrity:** The project remains visible as a collaborative low-level OS while being protected against unauthorized forks and rebranding.

---

## 🛠️ Build & Execution (Host Setup)

### Prerequisites

```bash
sudo apt update
sudo apt install gcc binutils make mtools dosfstools e2fsprogs gdisk qemu-system-x86 ovmf
```



Emulation in QEMU (Development & Testing)

```bash
make clean && make run
```



make run updates the UEFI bootloader, kernel, ROOTFS.IMG (initrd), and system binaries inside os.img without overwriting user data, then launches QEMU with KVM (-cpu host), AHCI (os.img), NVMe (nvmedisk.img), e1000 networking, and xHCI USB.
make reset-disk deletes the disk images (os.img, nvmedisk.img) so they are recreated cleanly on the next run.
Building & Flashing a Bare-Metal GPT Image



```bash
make baremetal
sudo dd if=velo-baremetal.img of=/dev/sdX bs=4M status=progress conv=fsync
sync
```



make baremetal generates a standards-compliant GPT disk image (velo-baremetal.img) containing a 512 MB FAT32 EFI System Partition (BOOTX64.EFI, KERNEL.ELF, ROOTFS.IMG) and a 500 MB ext4 root partition.
(Warning: Always use a dedicated test USB stick / test drive for bare-metal testing and disconnect or disable productive drives in BIOS/UEFI beforehand.)