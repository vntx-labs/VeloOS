#ifndef _VELO_BOOTINFO_H
#define _VELO_BOOTINFO_H

#include <stdint.h>

#define BOOT_MAGIC 0x56454C4F544F5321ULL // "VELO_OS!"
#define BOOT_MAX_XHCI_CONTROLLERS 8
#define BOOT_MAX_USB_DEVICES 32

// Klassifizierungs-Flags fuer USB-Geraete
#define USB_DEV_TYPE_UNKNOWN       0x00
#define USB_DEV_TYPE_STORAGE       0x01 // Mass Storage (USB-Stick, USB-HDD/SSD)
#define USB_DEV_TYPE_KEYBOARD      0x02 // USB HID Tastatur
#define USB_DEV_TYPE_MOUSE         0x04 // USB HID Maus
#define USB_DEV_TYPE_HUB           0x08 // USB Hub
#define USB_DEV_TYPE_HID_OTHER     0x10 // Sonstiges HID-Geraet
#define USB_DEV_TYPE_BOOT_MEDIUM   0x80 // Installationsmedium / Bootmedium (geschuetzt)

typedef struct __attribute__((packed)) {
    uint16_t segment;
    uint8_t bus;
    uint8_t device;
    uint8_t function;
    uint8_t reserved[3];
    uint16_t vendor_id;
    uint16_t device_id;
    uint64_t bar0;
} BootXhciController;

typedef struct __attribute__((packed)) {
    uint8_t  controller_index;      // Index in xhci_controllers Array (0..BOOT_MAX_XHCI_CONTROLLERS-1)
    uint8_t  root_port;             // 1-basierter Root-Port am Controller
    uint8_t  hub_depth;             // 0 = direkter Root-Port, 1+ = hinter externem Hub
    uint8_t  device_type;           // Bitmaske aus USB_DEV_TYPE_*
    uint8_t  is_boot_medium;        // 1 = Installationsmedium / Boot-Medium (NIEMALS RESETTEN!)
    uint8_t  is_storage;            // 1 = Mass Storage Geraet
    uint8_t  is_keyboard;           // 1 = HID Boot Tastatur
    uint8_t  is_mouse;              // 1 = HID Boot Maus
    uint16_t vendor_id;             // USB Vendor ID
    uint16_t product_id;            // USB Product ID
    uint8_t  device_class;          // USB Device Class
    uint8_t  device_subclass;       // USB Device SubClass
    uint8_t  device_protocol;       // USB Device Protocol
    uint8_t  interface_class;       // USB Interface Class (0x03=HID, 0x08=Storage, 0x09=Hub)
    uint8_t  interface_subclass;    // USB Interface SubClass (0x01=Boot fuer HID, 0x06=SCSI)
    uint8_t  interface_protocol;    // USB Interface Protocol (0x01=Kbd, 0x02=Mouse, 0x50=BOT)
    uint8_t  interface_number;      // bInterfaceNumber
    uint8_t  endpoint_addr;         // z.B. 0x81 (Interrupt IN)
    uint16_t endpoint_packet_size;  // Max Packet Size
    uint8_t  endpoint_interval;     // bInterval
    uint8_t  speed;                 // USB-Geschwindigkeit (1=Full, 2=Low, 3=High, 4=Super)
    uint8_t  port_status;           // Firmware/Port-Status
    uint8_t  reserved[5];
} BootUsbDevice;

typedef struct __attribute__((packed)) {
    uint64_t magic;
    
    // Framebuffer-Informationen (GOP)
    uint64_t framebuffer_base;
    uint64_t framebuffer_size;
    uint32_t width;
    uint32_t height;
    uint32_t pixels_per_scanline;

    // Speicher-Informationen (UEFI Memory Map)
    uint64_t mmap_addr;
    uint64_t mmap_size;
    uint64_t mmap_desc_size;
    uint32_t mmap_desc_version;
    uint64_t total_ram_mb;

    // --- NEU: RAM-Disk (Initrd) Handoff ---
    uint64_t initrd_addr;
    uint64_t initrd_size;

    // ACPI / System
    uint64_t rsdp_addr;

    // PCI xHCI-Controller, vor ExitBootServices ermittelt
    uint32_t xhci_controller_count;
    BootXhciController xhci_controllers[BOOT_MAX_XHCI_CONTROLLERS];

    // Vor ExitBootServices ermittelte USB-Geraete & Port-Klassifizierung
    uint32_t usb_device_count;
    BootUsbDevice usb_devices[BOOT_MAX_USB_DEVICES];

    // Boot-Medium Identifikation (aus UEFI LoadedImage & DevicePath)
    uint8_t boot_on_usb;            // 1 wenn vom USB-Installationsmedium gebootet
    uint8_t boot_usb_controller;    // Controller-Index des Bootmediums
    uint8_t boot_usb_root_port;     // Root-Port des Bootmediums (1-basiert)
    uint8_t reserved_boot[5];
} BootInfo;

#endif