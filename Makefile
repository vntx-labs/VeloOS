CC      = gcc
LD      = ld
OBJCOPY = objcopy
STRIP   = strip
AR      = ar
ARCH    = x86_64

# ==========================================
# VERZEICHNISSE & HEADER
# ==========================================
EFI_INCLUDE  = /usr/include/efi
EFI_INC_ARCH = /usr/include/efi/$(ARCH)

USER_INCLUDE = -I. -I./include -I./include/libc -I./include/velo

# ==========================================
# BOOTLOADER COMPILER-FLAGS (UEFI APPLICATION)
# ==========================================
BOOT_CFLAGS = -I$(EFI_INCLUDE) \
              -I$(EFI_INC_ARCH) \
              -I./include \
              -fno-stack-protector \
              -fpic \
              -fshort-wchar \
              -mno-red-zone \
              -march=x86-64 \
              -fno-builtin \
              -Wall \
              -Wextra \
              -O2

# ==========================================
# FREESTANDING KERNEL COMPILER-FLAGS
# ==========================================
KERN_CFLAGS = -I./include \
              -fno-stack-protector \
              -fno-builtin \
              -fno-asynchronous-unwind-tables \
              -fno-unwind-tables \
              -mno-red-zone \
              -march=x86-64 \
              -mno-sse3 \
              -mno-ssse3 \
              -mno-sse4.1 \
              -mno-sse4.2 \
              -fno-tree-loop-distribute-patterns \
              -Wall \
              -Wextra \
              -O2

# ==========================================
# USERLAND APP COMPILER-FLAGS (RING 3 APPS)
# ==========================================
USER_CFLAGS = $(USER_INCLUDE) \
              -fno-stack-protector \
              -fPIE \
              -mcmodel=small \
              -fno-builtin \
              -mno-red-zone \
              -march=x86-64 \
              -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 \
              -Wall \
              -Wextra \
              -O2

USER_LDFLAGS = -nostartfiles -pie -Wl,-Bsymbolic -Wl,-z,max-page-size=4096 -Wl,-z,common-page-size=4096 -Wl,-e,_start

# ==========================================
# OBJEKTDATEIEN KERNEL
# ==========================================
KERNEL_OBJS = kernel.o \
              klib.o \
              gfx.o \
              font.o \
              font_render.o \
              ahci.o \
              nvme.o \
              password.o \
              rtc.o \
              vfs.o \
              ext4.o \
              devfs.o \
              procfs.o \
              sysfs.o \
              keyboard.o \
              mouse.o \
              xhci.o \
			  ehci.o \
              net.o \
              syscall.o \
              sched.o \
              pmm_vmm.o \
              loader.o \
			  rescue.o \
              fonts/console_font.o \
              fonts/ui_font.o \
			  ramdisk.o

# ==========================================
# SHARED LIBRARY COMPILER-FLAGS
# ==========================================
SHARED_CFLAGS = $(USER_INCLUDE) \
                -fno-stack-protector \
                -fPIC \
                -mcmodel=small \
                -fno-builtin \
                -mno-red-zone \
                -march=x86-64 \
                -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 \
                -Wall \
                -Wextra \
                -O2 \
                -DSHARED_LIB

SHARED_LDFLAGS = -shared -fPIC -Wl,-Bsymbolic -Wl,-z,max-page-size=4096 -Wl,-z,common-page-size=4096 -Wl,-soname,libvelo.so

.PHONY: all clean run reset-disk disk-reset apps bin_tools libc sync-disk update-disk prepare-rootfs sync-rootfs-files libvelo.so

all: run

# ==========================================
# 2. CUSTOM UEFI BOOTLOADER (BOOTX64.EFI)
# ==========================================
bootloader.o: bootloader.c
	$(CC) $(BOOT_CFLAGS) -c bootloader.c -o bootloader.o

bootloader.efi: bootloader.o
	$(LD) -nostdlib -znocombreloc -shared -Bsymbolic \
	  -T /usr/lib/elf_x86_64_efi.lds \
	  /usr/lib/crt0-efi-$(ARCH).o \
	  bootloader.o \
	  -L/usr/lib -lefi -lgnuefi \
	  -o bootloader.so
	$(OBJCOPY) \
	  -j .text \
	  -j .sdata \
	  -j .data \
	  -j .rodata \
	  -j .dynamic \
	  -j .dynsym \
	  -j .rel \
	  -j .rela \
	  -j .reloc \
	  --target=efi-app-$(ARCH) \
	  bootloader.so \
	  bootloader.efi

# ==========================================
# 3. FREESTANDING KERNEL (KERNEL.ELF)
# ==========================================
%.o: %.c
	$(CC) $(KERN_CFLAGS) -c $< -o $@

font_render.o: font_render.c
	$(CC) $(KERN_CFLAGS) -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -c $< -o $@

KERNEL.ELF: $(KERNEL_OBJS)
	$(LD) -nostdlib -T kernel.lds $(KERNEL_OBJS) -o KERNEL.ELF

fonts/console.psf: fonts/console-source.ttf tools/mkpsf2.py
	python3 tools/mkpsf2.py $< $@

fonts/console_font.o: fonts/console.psf
	$(OBJCOPY) -I binary -O elf64-x86-64 -B i386:x86-64 \
	  --add-section .note.GNU-stack=/dev/null \
	  --set-section-flags .note.GNU-stack=readonly \
	  --redefine-sym _binary_fonts_console_psf_start=g_console_psf_start \
	  --redefine-sym _binary_fonts_console_psf_end=g_console_psf_end \
	  --redefine-sym _binary_fonts_console_psf_size=g_console_psf_size \
	  $< $@

fonts/ui_font.o: fonts/ui.ttf
	$(OBJCOPY) -I binary -O elf64-x86-64 -B i386:x86-64 \
	  --add-section .note.GNU-stack=/dev/null \
	  --set-section-flags .note.GNU-stack=readonly \
	  --redefine-sym _binary_fonts_ui_ttf_start=g_ui_ttf_start \
	  --redefine-sym _binary_fonts_ui_ttf_end=g_ui_ttf_end \
	  --redefine-sym _binary_fonts_ui_ttf_size=g_ui_ttf_size \
	  $< $@

# ==========================================
# 4. VELOLIBC & CRT0 BAUEN (SHARED LIBRARY)
# ==========================================
libc/crt0.o:
	@mkdir -p libc
	@if [ ! -f libc/crt0.c ]; then \
		printf '__attribute__((section(".text.entry"), used))\nvoid _start(void) {\n    extern int main(int, char**);\n    extern void exit(int);\n    exit(main(0, (void*)0));\n}\n' > libc/crt0.c; \
	fi
	$(CC) $(USER_CFLAGS) -c libc/crt0.c -o libc/crt0.o

libc/velolibc.o: libc/velolibc.c
	@mkdir -p libc
	$(CC) $(SHARED_CFLAGS) -c libc/velolibc.c -o libc/velolibc.o

libvelo.so: libc/velolibc.o
	@mkdir -p lib
	$(CC) $(SHARED_LDFLAGS) -o libvelo.so libc/velolibc.o
	$(STRIP) --strip-debug libvelo.so

# ==========================================
# 5. USERLAND APPS (apps/*) DYNAMISCH LINKEN
# ==========================================
apps: libvelo.so libc/crt0.o
	@set -e; \
	if [ -d apps ]; then \
		for dir in apps/*; do \
			if [ -d "$$dir" ]; then \
				name=$$(basename "$$dir" | tr 'a-z' 'A-Z'); \
				c_srcs=$$(find "$$dir" -type f -name "*.c" | tr '\n' ' '); \
				if [ -n "$$c_srcs" ]; then \
					echo "[+] Kompiliere GUI App (dynamisch): $$dir -> $$name.BIN"; \
					obj_files=""; \
					for cs in $$c_srcs; do \
						obj=$${cs%.c}.o; \
						$(CC) $(USER_CFLAGS) -c "$$cs" -o "$$obj"; \
						obj_files="$$obj_files $$obj"; \
					done; \
					$(CC) $(USER_CFLAGS) $(USER_LDFLAGS) libc/crt0.o $$obj_files ./libvelo.so -o "$$name.BIN"; \
					$(STRIP) --strip-debug "$$name.BIN"; \
					rm -f $$obj_files; \
				fi; \
			fi; \
		done; \
	fi

# ==========================================
# 6. UNIX COREUTILS (bin/*.c) DYNAMISCH LINKEN
# ==========================================
bin_tools: libvelo.so libc/crt0.o
	@set -e; \
	if [ -d bin ]; then \
		mkdir -p bin_out; \
		for f in bin/*.c; do \
			if [ -f "$$f" ]; then \
				cmd=$$(basename "$$f" .c | tr 'a-z' 'A-Z'); \
				echo "[+] Kompiliere Unix Binary (dynamisch): $$f -> bin_out/$$cmd.BIN"; \
				$(CC) $(USER_CFLAGS) $(USER_LDFLAGS) libc/crt0.o "$$f" ./libvelo.so -o "bin_out/$$cmd.BIN"; \
				$(STRIP) --strip-debug "bin_out/$$cmd.BIN"; \
			fi; \
		done; \
	fi

# ==========================================
# 7. VeloOS FHS ROOT-VERZEICHNISSTRUKTUR BAUEN
# ==========================================
DEFAULT_USER ?= admin

prepare-rootfs: apps bin_tools
	@echo "[+] Erstelle VeloOS FHS-Verzeichnisbaum in build_rootfs (Live-Medium ohne feste Config)..."
	@rm -rf build_rootfs
	@mkdir -p build_rootfs/bin \
	          build_rootfs/sbin \
	          build_rootfs/etc \
	          build_rootfs/dev \
	          build_rootfs/proc \
	          build_rootfs/sys \
	          build_rootfs/tmp \
	          build_rootfs/lib \
	          build_rootfs/usr/lib \
	          build_rootfs/usr/bin \
	          build_rootfs/usr/share \
	          build_rootfs/var/log \
	          build_rootfs/var/run \
	          build_rootfs/home \
	          build_rootfs/home/$(DEFAULT_USER)/Desktop \
	          build_rootfs/home/$(DEFAULT_USER)/Documents \
	          build_rootfs/home/$(DEFAULT_USER)/Downloads \
	          build_rootfs/home/$(DEFAULT_USER)/Pictures \
	          build_rootfs/root/Desktop \
	          build_rootfs/root/Documents \
	          build_rootfs/boot
	@rm -rf build_rootfs/home/user
	@# Nichtleere Signatur erzwingt beim ext4-Imagebau einen echten Datenblock statt einer Sparse-Datei.
	@printf 'VELO_CFG' > build_rootfs/etc/velo.conf
	@dd if=/dev/zero of=build_rootfs/etc/velo.conf bs=1 seek=8 count=212 conv=notrunc status=none
	@dd if=/dev/zero of=build_rootfs/etc/velo-overlay.db bs=4096 count=64 status=none
	@block=0; while [ $$block -lt 64 ]; do \
		printf 'X' | dd of=build_rootfs/etc/velo-overlay.db bs=1 seek=$$((block * 4096)) conv=notrunc status=none; \
		block=$$((block + 1)); \
	done
	@printf 'VLOV\001\000\000\000\000\000\000\000\000\000\000\000\305\235\034\201' | \
		dd of=build_rootfs/etc/velo-overlay.db bs=1 conv=notrunc status=none
	@printf 'velo-workstation\n' > build_rootfs/etc/hostname
	@printf 'NAME="VeloOS"\nVERSION="1.0"\nID=velo\nPRETTY_NAME="VeloOS 1.0 (x86_64)"\n' > build_rootfs/etc/os-release
	@printf 'Willkommen bei VeloOS!\nLive-Betrieb aktiv. Starten Sie das Setup ueber das Desktop-Icon oder den Assistenten.\n' > build_rootfs/home/$(DEFAULT_USER)/Desktop/Willkommen.txt
	@touch build_rootfs/dev/.keep build_rootfs/proc/.keep build_rootfs/sys/.keep build_rootfs/tmp/.keep
	@if [ -d bin_out ]; then \
		cp -f bin_out/*.BIN build_rootfs/bin/ 2>/dev/null || true; \
	fi
	@for app in *.BIN; do \
		if [ -f "$$app" ] && [ "$$app" != "WALL.BIN" ]; then \
			cp -f "$$app" build_rootfs/bin/ 2>/dev/null || true; \
		fi; \
	done
	@if [ -f libvelo.so ]; then \
		cp -f libvelo.so build_rootfs/usr/lib/ 2>/dev/null || true; \
		cp -f libvelo.so build_rootfs/lib/ 2>/dev/null || true; \
		cp -f libvelo.so build_rootfs/bin/ 2>/dev/null || true; \
	fi

# ==========================================
# 8. DISK-IMAGE INITIALISIERUNG
# ==========================================
os.img: bootloader.efi KERNEL.ELF prepare-rootfs
	@if [ -f os.img ]; then \
		echo "[+] Bestehendes os.img bleibt erhalten; Root-Dateisystem wird nicht ueberschrieben."; \
	else \
		echo "[+] Initialisiere 2048 MB Festplatten-Image (os.img)..."; \
		dd if=/dev/zero of=esp.img bs=1M count=1024 status=none; \
		mkfs.vfat -F 32 -n "VELO_BOOT" esp.img > /dev/null; \
		mmd -i esp.img ::/EFI ::/EFI/BOOT 2>/dev/null; \
		echo "[+] Erstelle Initrd-Image (rootfs.ext4)..."; \
		dd if=/dev/zero of=rootfs.ext4 bs=1M count=64 status=none; \
		mke2fs -t ext4 -F -O ^metadata_csum,^dir_index,extents -d build_rootfs rootfs.ext4 > /dev/null 2>&1; \
		mcopy -i esp.img bootloader.efi ::/EFI/BOOT/BOOTX64.EFI; \
		mcopy -i esp.img KERNEL.ELF ::/KERNEL.ELF; \
		mcopy -i esp.img KERNEL.ELF ::/EFI/BOOT/KERNEL.ELF; \
		mcopy -i esp.img rootfs.ext4 ::/ROOTFS.IMG; \
		dd if=/dev/zero of=os.img bs=1M count=2048 status=none; \
		printf "label: dos\nstart=2048, size=2097152, type=ef, bootable\nstart=2099200, size=1048576, type=83\n" | sfdisk os.img > /dev/null 2>&1; \
		dd if=esp.img of=os.img bs=512 seek=2048 conv=notrunc status=none; \
		dd if=rootfs.ext4 of=os.img bs=512 seek=2099200 conv=notrunc status=none; \
		rm -f esp.img; \
		echo "[+] os.img und Initrd (ROOTFS.IMG) erfolgreich erstellt."; \
	fi

# ==========================================
# 9. LIVE-SYNCHRONISATION
# ==========================================
update-disk: sync-disk
sync-disk: bootloader.efi KERNEL.ELF sync-rootfs-files
	@echo "[+] Synchronisiere Bootloader, Kernel und Systemprogramme; Nutzerdaten bleiben erhalten..."
	@mcopy -o -i os.img@@1M bootloader.efi ::/EFI/BOOT/BOOTX64.EFI
	@mcopy -o -i os.img@@1M KERNEL.ELF ::/KERNEL.ELF
	@mcopy -o -i os.img@@1M KERNEL.ELF ::/EFI/BOOT/KERNEL.ELF

sync-rootfs-files: os.img prepare-rootfs
	@set -e; \
	trap 'rm -f rootfs.ext4' EXIT; \
	dd if=os.img of=rootfs.ext4 bs=512 skip=1050624 count=1048576 status=none; \
	for source in build_rootfs/bin/* build_rootfs/lib/* build_rootfs/usr/lib/*; do \
		[ -f "$$source" ] || continue; \
		path="/$${source#build_rootfs/}"; \
		if debugfs -R "stat $$path" rootfs.ext4 2>&1 | grep -q "Inode:"; then \
			debugfs -w -R "rm $$path" rootfs.ext4 > /dev/null 2>&1; \
		fi; \
		debugfs -w -R "write $$source $$path" rootfs.ext4 > /dev/null 2>&1; \
	done; \
	if ! debugfs -R "stat /etc/velo-overlay.db" rootfs.ext4 2>&1 | grep -q "Inode:"; then \
		echo "[+] Fuege den persistenten VFS-Speicher hinzu, ohne vorhandene Rootfs-Daten zu ersetzen..."; \
		debugfs -w -R "write build_rootfs/etc/velo-overlay.db /etc/velo-overlay.db" rootfs.ext4 > /dev/null 2>&1; \
	fi; \
	dd if=rootfs.ext4 of=os.img bs=512 seek=1050624 conv=notrunc status=none

# ==========================================
# 10. QEMU STARTEN
# ==========================================
run: clean os.img sync-disk
	@if [ ! -f nvmedisk.img ]; then \
		echo "[+] Erstelle 2 GB PCIe NVMe SSD (nvmedisk.img)..."; \
		dd if=/dev/zero of=nvmedisk.img bs=1M count=2048 status=none; \
		mke2fs -t ext4 -F -O ^metadata_csum,^dir_index,extents nvmedisk.img > /dev/null 2>&1; \
	fi
	qemu-system-x86_64 \
	  -cpu host \
	  -m 4096M \
	  -drive if=pflash,format=raw,readonly=on,file=/usr/share/OVMF/OVMF_CODE_4M.fd \
	  -machine q35 \
	  -drive file=os.img,format=raw,if=none,id=bootdisk \
	  -device ide-hd,drive=bootdisk,bus=ide.0 \
	  -drive file=nvmedisk.img,format=raw,if=none,id=nvme0 \
	  -device nvme,drive=nvme0,serial=nvme-1 \
	  -netdev user,id=net0 \
	  -device e1000,netdev=net0 \
	  -enable-kvm \
	  -serial stdio \
	  -vga none \
	  -device virtio-vga,edid=on,xres=3440,yres=1440 \
	  -device usb-ehci,id=ehci \
	  -device usb-kbd,bus=ehci.0 \
	  -device usb-mouse,bus=ehci.0

# ==========================================
# 11. CLEANUP & RESET
# ==========================================
disk-reset: reset-disk
reset-disk:
	rm -f os.img velo.img esp.img rootfs.ext4 nvmedisk.img wallpaper.bin wallpaper.o
	rm -rf build_rootfs
	@echo "[+] Alle Festplattenabbilder wurden vollstaendig zurueckgesetzt."

# ==========================================
# 12. CLEAN BARE METAL HARD DISK IMAGE (GPT)
# ==========================================
baremetal: clean bootloader.efi KERNEL.ELF prepare-rootfs
	@echo "[+] Erstelle standardkonformes GPT-Festplatten-Image..."
	@rm -f velo-baremetal.img

	@# 1. Leeres 1028 MB Image erstellen
	@dd if=/dev/zero of=velo-baremetal.img bs=1M count=1028 status=none

	@# 2. Echte GPT-Partitionstabelle anlegen
	@sgdisk -n 1:2048:+512M -t 1:ef00 velo-baremetal.img > /dev/null
	@sgdisk -n 2:0:0 -t 2:8300 velo-baremetal.img > /dev/null

	@# 3. Initrd (64 MB ROOTFS.IMG) erstellen
	@rm -f rootfs.ext4
	@dd if=/dev/zero of=rootfs.ext4 bs=1M count=64 status=none
	@mke2fs -t ext4 -F -O ^metadata_csum,^dir_index,extents -d build_rootfs rootfs.ext4 > /dev/null 2>&1

	@# 4. EFI-Partition formatieren und Dateien inkl. ROOTFS.IMG kopieren
	@rm -f efi_part.img
	@dd if=/dev/zero of=efi_part.img bs=1M count=512 status=none
	@mkfs.vfat -F 32 -n "VELO_BOOT" efi_part.img > /dev/null
	@mmd -i efi_part.img ::/EFI ::/EFI/BOOT 2>/dev/null
	@mcopy -i efi_part.img bootloader.efi ::/EFI/BOOT/BOOTX64.EFI
	@mcopy -i efi_part.img KERNEL.ELF ::/KERNEL.ELF
	@mcopy -i efi_part.img KERNEL.ELF ::/EFI/BOOT/KERNEL.ELF
	@mcopy -i efi_part.img rootfs.ext4 ::/ROOTFS.IMG

	@# 5. Rootfs-Partition (ext4, 500 MB) erstellen
	@rm -f rootfs_part.img
	@dd if=/dev/zero of=rootfs_part.img bs=1M count=500 status=none
	@mke2fs -t ext4 -F -O ^metadata_csum,^dir_index,extents -d build_rootfs rootfs_part.img > /dev/null 2>&1

	@# 6. Partitionen bitgenau in das Haupt-Image schreiben
	@dd if=efi_part.img of=velo-baremetal.img bs=512 seek=2048 conv=notrunc status=none
	@PART2_START=$$(sgdisk -p velo-baremetal.img | grep -E "^ +2" | awk '{print $$2}'); \
	dd if=rootfs_part.img of=velo-baremetal.img bs=512 seek=$$PART2_START conv=notrunc status=none

	@rm -f efi_part.img rootfs_part.img rootfs.ext4
	@echo "[✓] FERTIG! Sauberes GPT-Image erstellt: velo-baremetal.img"


clean:
	rm -f *.o fonts/*.o *.so *.efi *.BIN *.bin KERNEL.ELF bootloader.efi bootloader.so libc/*.o lib/*.a esp.img rootfs.ext4 wallpaper.bin wallpaper.o libc/crt0.c
	rm -rf dist iso_root bin_out build_rootfs
	@echo "[+] Build-Dateien aufgeraeumt."