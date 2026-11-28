#include <efi.h>
#include <efilib.h>
#include <efipciio.h>
#include <velo/bootinfo.h>

typedef struct {
    UINT8  e_ident[16];
    UINT16 e_type;
    UINT16 e_machine;
    UINT32 e_version;
    UINT64 e_entry;
    UINT64 e_phoff;
    UINT64 e_shoff;
    UINT32 e_flags;
    UINT16 e_ehsize;
    UINT16 e_phentsize;
    UINT16 e_phnum;
    UINT16 e_shentsize;
    UINT16 e_shnum;
    UINT16 e_shstrndx;
} __attribute__((packed)) Elf64_Ehdr;

typedef struct {
    UINT32 p_type;
    UINT32 p_flags;
    UINT64 p_offset;
    UINT64 p_vaddr;
    UINT64 p_paddr;
    UINT64 p_filesz;
    UINT64 p_memsz;
    UINT64 p_align;
} __attribute__((packed)) Elf64_Phdr;

#define VELO_BOOT_DEVICE_MAGIC 0x56424448U /* "VBDH" */

#define BOOT_MEDIA_UNKNOWN 0
#define BOOT_MEDIA_SATA    1
#define BOOT_MEDIA_NVME    2
#define BOOT_MEDIA_USB     3

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint8_t  media_type;
    uint8_t  pci_bus;
    uint8_t  pci_dev;
    uint8_t  pci_func;
    uint32_t port_or_nsid;
    uint32_t part_number;
    uint64_t part_start_lba;
    uint32_t mbr_signature;
    uint8_t  sig_type;       /* 0=none, 1=MBR-Sig, 2=GPT-DiskGUID, 3=GPT-PartGUID */
    uint8_t  pci_bus_valid;
    uint8_t  reserved[2];
    uint8_t  gpt_guid[16];
} BootDeviceHandoff;

typedef struct __attribute__((packed)) {
    BootInfo info;
    BootDeviceHandoff boot_dev;
} BootHandoffPacket;

typedef void (*KernelEntry)(BootInfo *info);

static BootHandoffPacket g_boot_packet;
#define g_boot_info (g_boot_packet.info)

static UINT8 g_boot_stack[65536] __attribute__((aligned(16)));

static int boot_memcmp(const void *a, const void *b, UINTN n) {
    const UINT8 *p1 = (const UINT8 *)a;
    const UINT8 *p2 = (const UINT8 *)b;
    for (UINTN i = 0; i < n; i++) {
        if (p1[i] != p2[i]) return (int)p1[i] - (int)p2[i];
    }
    return 0;
}

static void boot_memcpy(void *dst, const void *src, UINTN n) {
    UINT8 *d = (UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;
    for (UINTN i = 0; i < n; i++) d[i] = s[i];
}

static void boot_memset(void *dst, UINT8 val, UINTN n) {
    UINT8 *d = (UINT8 *)dst;
    for (UINTN i = 0; i < n; i++) d[i] = val;
}

// ==============================================================================
// UEFI USB IO PROTOCOL & DESKRIPTOR-DEFINITIONEN
// ==============================================================================
typedef struct {
    UINT8  Length;
    UINT8  DescriptorType;
    UINT16 BcdUSB;
    UINT8  DeviceClass;
    UINT8  DeviceSubClass;
    UINT8  DeviceProtocol;
    UINT8  MaxPacketSize0;
    UINT16 IdVendor;
    UINT16 IdProduct;
    UINT16 BcdDevice;
    UINT8  StrManufacturer;
    UINT8  StrProduct;
    UINT8  StrSerialNumber;
    UINT8  NumConfigurations;
} __attribute__((packed)) EFI_USB_DEVICE_DESCRIPTOR;

typedef struct {
    UINT8  Length;
    UINT8  DescriptorType;
    UINT16 TotalLength;
    UINT8  NumInterfaces;
    UINT8  ConfigurationValue;
    UINT8  Configuration;
    UINT8  Attributes;
    UINT8  MaxPower;
} __attribute__((packed)) EFI_USB_CONFIG_DESCRIPTOR;

typedef struct {
    UINT8 Length;
    UINT8 DescriptorType;
    UINT8 InterfaceNumber;
    UINT8 AlternateSetting;
    UINT8 NumEndpoints;
    UINT8 InterfaceClass;
    UINT8 InterfaceSubClass;
    UINT8 InterfaceProtocol;
    UINT8 Interface;
} __attribute__((packed)) EFI_USB_INTERFACE_DESCRIPTOR;

typedef struct {
    UINT8  Length;
    UINT8  DescriptorType;
    UINT8  EndpointAddress;
    UINT8  Attributes;
    UINT16 MaxPacketSize;
    UINT8  Interval;
} __attribute__((packed)) EFI_USB_ENDPOINT_DESCRIPTOR;

typedef struct _EFI_USB_IO_PROTOCOL EFI_USB_IO_PROTOCOL;

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_CONTROL_TRANSFER)(
    IN EFI_USB_IO_PROTOCOL *This,
    IN VOID *Request,
    IN UINT32 Direction,
    IN UINT32 Timeout,
    IN OUT VOID *Data OPTIONAL,
    IN UINTN DataLength,
    OUT UINT32 *Status
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_BULK_TRANSFER)(
    IN EFI_USB_IO_PROTOCOL *This,
    IN UINT8 DeviceEndpoint,
    IN OUT VOID *Data,
    IN OUT UINTN *DataLength,
    IN UINTN Timeout,
    OUT UINT32 *Status
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_ASYNC_INTERRUPT_TRANSFER)(
    IN EFI_USB_IO_PROTOCOL *This,
    IN UINT8 DeviceEndpoint,
    IN BOOLEAN IsNewTransfer,
    IN UINTN PollingInterval,
    IN UINTN DataLength,
    IN VOID *InterruptCallBack,
    IN VOID *Context OPTIONAL
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_SYNC_INTERRUPT_TRANSFER)(
    IN EFI_USB_IO_PROTOCOL *This,
    IN UINT8 DeviceEndpoint,
    IN OUT VOID *Data,
    IN OUT UINTN *DataLength,
    IN UINTN Timeout,
    OUT UINT32 *Status
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_ISOCHRONOUS_TRANSFER)(
    IN EFI_USB_IO_PROTOCOL *This,
    IN UINT8 DeviceEndpoint,
    IN OUT VOID *Data,
    IN UINTN DataLength,
    OUT UINT32 *Status
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_GET_DEVICE_DESCRIPTOR)(
    IN EFI_USB_IO_PROTOCOL *This,
    OUT EFI_USB_DEVICE_DESCRIPTOR *DeviceDescriptor
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_GET_CONFIG_DESCRIPTOR)(
    IN EFI_USB_IO_PROTOCOL *This,
    OUT EFI_USB_CONFIG_DESCRIPTOR *ConfigurationDescriptor
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_GET_INTERFACE_DESCRIPTOR)(
    IN EFI_USB_IO_PROTOCOL *This,
    OUT EFI_USB_INTERFACE_DESCRIPTOR *InterfaceDescriptor
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_GET_ENDPOINT_DESCRIPTOR)(
    IN EFI_USB_IO_PROTOCOL *This,
    IN UINT8 EndpointIndex,
    OUT EFI_USB_ENDPOINT_DESCRIPTOR *EndpointDescriptor
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_GET_STRING_DESCRIPTOR)(
    IN EFI_USB_IO_PROTOCOL *This,
    IN UINT16 LangID,
    IN UINT8 StringID,
    OUT CHAR16 **String
);

typedef EFI_STATUS (EFIAPI *EFI_USB_IO_GET_SUPPORTED_LANGUAGE)(
    IN EFI_USB_IO_PROTOCOL *This,
    OUT UINT16 **LangIDTable,
    OUT UINT16 *TableElementNum
);

typedef EFI_STATUS (EFIAPI *EFI_USB_PORT_RESET)(
    IN EFI_USB_IO_PROTOCOL *This
);

struct _EFI_USB_IO_PROTOCOL {
    EFI_USB_IO_CONTROL_TRANSFER UsbControlTransfer;
    EFI_USB_IO_BULK_TRANSFER UsbBulkTransfer;
    EFI_USB_IO_ASYNC_INTERRUPT_TRANSFER UsbAsyncInterruptTransfer;
    EFI_USB_IO_SYNC_INTERRUPT_TRANSFER UsbSyncInterruptTransfer;
    EFI_USB_IO_ISOCHRONOUS_TRANSFER UsbIsochronousTransfer;
    EFI_USB_IO_GET_DEVICE_DESCRIPTOR UsbGetDeviceDescriptor;
    EFI_USB_IO_GET_CONFIG_DESCRIPTOR UsbGetConfigDescriptor;
    EFI_USB_IO_GET_INTERFACE_DESCRIPTOR UsbGetInterfaceDescriptor;
    EFI_USB_IO_GET_ENDPOINT_DESCRIPTOR UsbGetEndpointDescriptor;
    EFI_USB_IO_GET_STRING_DESCRIPTOR UsbGetStringDescriptor;
    EFI_USB_IO_GET_SUPPORTED_LANGUAGE UsbGetSupportedLanguage;
    EFI_USB_PORT_RESET UsbPortReset;
};

static EFI_GUID g_usb_io_guid = { 0x2b2f68d6, 0x0cd2, 0x44cf, { 0x8e, 0x8b, 0xbb, 0xa2, 0x0b, 0x1b, 0x5b, 0x75 } };

static uint64_t find_acpi_rsdp(EFI_SYSTEM_TABLE *SystemTable) {
    if (!SystemTable || !SystemTable->ConfigurationTable) return 0;

    static const EFI_GUID acpi20_guid = {
        0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 }
    };
    static const EFI_GUID acpi10_guid = {
        0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d }
    };

    uint64_t fallback_10 = 0;
    for (UINTN i = 0; i < SystemTable->NumberOfTableEntries; i++) {
        EFI_CONFIGURATION_TABLE *ct = &SystemTable->ConfigurationTable[i];
        if (boot_memcmp(&ct->VendorGuid, &acpi20_guid, sizeof(EFI_GUID)) == 0) {
            return (uint64_t)(UINTN)ct->VendorTable;
        }
        if (!fallback_10 &&
            boot_memcmp(&ct->VendorGuid, &acpi10_guid, sizeof(EFI_GUID)) == 0) {
            fallback_10 = (uint64_t)(UINTN)ct->VendorTable;
        }
    }
    return fallback_10;
}

static UINT16 read_le16(const UINT8 *p) {
    return (UINT16)p[0] | ((UINT16)p[1] << 8);
}

static UINT32 read_le32(const UINT8 *p) {
    return (UINT32)p[0] | ((UINT32)p[1] << 8) |
           ((UINT32)p[2] << 16) | ((UINT32)p[3] << 24);
}

static UINT64 read_le64(const UINT8 *p) {
    return (UINT64)read_le32(p) | ((UINT64)read_le32(p + 4) << 32);
}

static UINTN device_path_prefix_bytes(EFI_DEVICE_PATH_PROTOCOL *dp) {
    if (!dp) return 0;
    EFI_DEVICE_PATH_PROTOCOL *node = dp;
    UINTN guard = 0;
    while (!IsDevicePathEnd(node) && guard++ < 64) {
        UINTN len = DevicePathNodeLength(node);
        if (len < 4) return 0;
        node = NextDevicePathNode(node);
    }
    return (UINTN)((UINT8 *)node - (UINT8 *)dp);
}

static void collect_boot_device_info(EFI_HANDLE image_handle) {
    EFI_GUID devpath_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    EFI_GUID loaded_image_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_GUID block_io_guid = EFI_BLOCK_IO_PROTOCOL_GUID;

    BootDeviceHandoff *bd = &g_boot_packet.boot_dev;
    boot_memset(bd, 0, sizeof(*bd));
    bd->magic = VELO_BOOT_DEVICE_MAGIC;
    bd->pci_dev = 0xFF;
    bd->pci_func = 0xFF;

    EFI_LOADED_IMAGE *loaded_image = NULL;
    EFI_STATUS status = uefi_call_wrapper(BS->HandleProtocol, 3, image_handle,
                                          &loaded_image_guid, (VOID **)&loaded_image);
    if (EFI_ERROR(status) || !loaded_image || !loaded_image->DeviceHandle) return;

    EFI_DEVICE_PATH_PROTOCOL *boot_dp = NULL;
    status = uefi_call_wrapper(BS->HandleProtocol, 3, loaded_image->DeviceHandle,
                               &devpath_guid, (VOID **)&boot_dp);
    if (EFI_ERROR(status) || !boot_dp) return;

    UINT8 last_pci_dev = 0xFF;
    UINT8 last_pci_func = 0xFF;
    UINT8 pci_depth = 0;

    EFI_DEVICE_PATH_PROTOCOL *node = boot_dp;
    UINTN guard = 0;
    while (!IsDevicePathEnd(node) && guard++ < 64) {
        UINT32 len = DevicePathNodeLength(node);
        if (len < 4) break;

        UINT8 type = DevicePathType(node);
        UINT8 subtype = DevicePathSubType(node);
        const UINT8 *raw = (const UINT8 *)node;

        if (type == 0x01 && subtype == 0x01 && len >= 6) {
            last_pci_func = raw[4];
            last_pci_dev  = raw[5];
            pci_depth++;
        } else if (type == 0x03 && subtype == 0x12 && len >= 10) {
            bd->media_type = BOOT_MEDIA_SATA;
            bd->pci_dev = last_pci_dev;
            bd->pci_func = last_pci_func;
            bd->pci_bus = 0;
            bd->pci_bus_valid = (pci_depth == 1) ? 1 : 0;
            bd->port_or_nsid = read_le16(raw + 4);
        } else if (type == 0x03 && subtype == 0x17 && len >= 16) {
            bd->media_type = BOOT_MEDIA_NVME;
            bd->pci_dev = last_pci_dev;
            bd->pci_func = last_pci_func;
            bd->pci_bus = 0;
            bd->pci_bus_valid = (pci_depth == 1) ? 1 : 0;
            bd->port_or_nsid = read_le32(raw + 4);
        } else if (type == 0x03 && subtype == 0x05 && len >= 6) {
            if (bd->media_type == BOOT_MEDIA_UNKNOWN) {
                bd->media_type = BOOT_MEDIA_USB;
                bd->pci_dev = last_pci_dev;
                bd->pci_func = last_pci_func;
                bd->pci_bus = 0;
                bd->pci_bus_valid = (pci_depth == 1) ? 1 : 0;
                bd->port_or_nsid = raw[4];
            }
        } else if (type == 0x04 && subtype == 0x01 && len >= 42) {
            bd->part_number = read_le32(raw + 4);
            bd->part_start_lba = read_le64(raw + 8);
            UINT8 hd_sig_type = raw[41];
            if (hd_sig_type == 1) {
                bd->sig_type = 1;
                bd->mbr_signature = read_le32(raw + 24);
            } else if (hd_sig_type == 2) {
                bd->sig_type = 3;
                boot_memcpy(bd->gpt_guid, raw + 24, 16);
            }
        }

        node = NextDevicePathNode(node);
    }

    UINTN boot_dp_bytes = device_path_prefix_bytes(boot_dp);
    EFI_HANDLE *handles = NULL;
    UINTN handle_count = 0;
    status = uefi_call_wrapper(BS->LocateHandleBuffer, 5, ByProtocol,
                               &block_io_guid, NULL, &handle_count, &handles);
    if (!EFI_ERROR(status) && handles) {
        UINTN best_len = 0;
        EFI_BLOCK_IO_PROTOCOL *best_bio = NULL;

        for (UINTN i = 0; i < handle_count; i++) {
            EFI_BLOCK_IO_PROTOCOL *bio = NULL;
            if (EFI_ERROR(uefi_call_wrapper(BS->HandleProtocol, 3, handles[i],
                                            &block_io_guid, (VOID **)&bio))) continue;
            if (!bio || !bio->Media || bio->Media->LogicalPartition || !bio->Media->MediaPresent) continue;

            EFI_DEVICE_PATH_PROTOCOL *disk_dp = NULL;
            if (EFI_ERROR(uefi_call_wrapper(BS->HandleProtocol, 3, handles[i],
                                            &devpath_guid, (VOID **)&disk_dp)) || !disk_dp) continue;

            UINTN dlen = device_path_prefix_bytes(disk_dp);
            if (dlen > 0 && dlen <= boot_dp_bytes && dlen > best_len) {
                if (boot_memcmp(disk_dp, boot_dp, dlen) == 0) {
                    best_len = dlen;
                    best_bio = bio;
                }
            }
        }

        if (best_bio && best_bio->Media->BlockSize >= 512 && best_bio->Media->BlockSize <= 4096) {
            UINTN bsz = best_bio->Media->BlockSize;
            EFI_PHYSICAL_ADDRESS sec_phys = 0;
            if (!EFI_ERROR(uefi_call_wrapper(BS->AllocatePages, 4,
                                             AllocateAnyPages, EfiLoaderData, 1, &sec_phys))) {
                UINT8 *sec = (UINT8 *)(UINTN)sec_phys;
                if (!EFI_ERROR(uefi_call_wrapper(best_bio->ReadBlocks, 5,
                                                 best_bio, best_bio->Media->MediaId,
                                                 (EFI_LBA)0, bsz, sec))) {
                    if (sec[510] == 0x55 && sec[511] == 0xAA) {
                        if (sec[450] == 0xEE) {
                            if (!EFI_ERROR(uefi_call_wrapper(best_bio->ReadBlocks, 5,
                                                             best_bio, best_bio->Media->MediaId,
                                                             (EFI_LBA)1, bsz, sec))) {
                                if (boot_memcmp(sec, "EFI PART", 8) == 0) {
                                    bd->sig_type = 2;
                                    boot_memcpy(bd->gpt_guid, sec + 56, 16);
                                }
                            }
                        } else {
                            UINT32 mbr_sig = read_le32(sec + 0x1B8);
                            if (mbr_sig != 0) {
                                bd->sig_type = 1;
                                bd->mbr_signature = mbr_sig;
                            }
                        }
                    }
                }
                uefi_call_wrapper(BS->FreePages, 2, sec_phys, 1);
            }
        }

        uefi_call_wrapper(BS->FreePool, 1, handles);
    }

    Print(L"[+] Boot-Medium erfasst: Typ=%d, PCI=%x.%x, Port/NSID=%d, SigTyp=%d\n",
          (UINTN)bd->media_type, (UINTN)bd->pci_dev, (UINTN)bd->pci_func,
          (UINTN)bd->port_or_nsid, (UINTN)bd->sig_type);
}

static void parse_usb_device_path(EFI_DEVICE_PATH_PROTOCOL *dp,
                                  UINT8 *pci_dev, UINT8 *pci_func,
                                  UINT8 *root_port, UINT8 *hub_depth) {
    if (!dp) return;
    EFI_DEVICE_PATH_PROTOCOL *node = dp;
    UINT8 dev = 0xFF;
    UINT8 func = 0xFF;
    UINT8 port = 0;
    UINT8 count = 0;

    while (!IsDevicePathEnd(node)) {
        UINT32 len = DevicePathNodeLength(node);
        if (len < 4) break;

        UINT8 type = DevicePathType(node);
        UINT8 subtype = DevicePathSubType(node);

        if (type == 0x01 && subtype == 0x01 && len >= sizeof(PCI_DEVICE_PATH)) {
            PCI_DEVICE_PATH *pci = (PCI_DEVICE_PATH *)node;
            dev = pci->Device;
            func = pci->Function;
        } else if (type == 0x03 && subtype == 0x05 && len >= sizeof(USB_DEVICE_PATH)) {
            USB_DEVICE_PATH *usb = (USB_DEVICE_PATH *)node;
            if (count == 0) {
                port = usb->Port;
            }
            count++;
        }

        node = NextDevicePathNode(node);
    }

    if (pci_dev) *pci_dev = dev;
    if (pci_func) *pci_func = func;
    if (root_port) *root_port = port;
    if (hub_depth) *hub_depth = (count > 1) ? (count - 1) : 0;
}

static UINT8 find_xhci_controller_index(UINT8 pci_dev, UINT8 pci_func) {
    for (UINT32 c = 0; c < g_boot_info.xhci_controller_count; c++) {
        if (g_boot_info.xhci_controllers[c].device == pci_dev &&
            g_boot_info.xhci_controllers[c].function == pci_func) {
            return (UINT8)c;
        }
    }
    return (g_boot_info.xhci_controller_count > 0) ? 0 : 0xFF;
}

static void collect_usb_devices(EFI_HANDLE image_handle) {
    EFI_GUID devpath_guid = EFI_DEVICE_PATH_PROTOCOL_GUID;
    EFI_GUID loaded_image_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_GUID block_io_guid = EFI_BLOCK_IO_PROTOCOL_GUID;

    EFI_LOADED_IMAGE *loaded_image = NULL;
    EFI_STATUS status = uefi_call_wrapper(BS->HandleProtocol, 3, image_handle,
                                          &loaded_image_guid, (VOID **)&loaded_image);
    if (!EFI_ERROR(status) && loaded_image && loaded_image->DeviceHandle) {
        EFI_DEVICE_PATH_PROTOCOL *boot_dp = NULL;
        status = uefi_call_wrapper(BS->HandleProtocol, 3, loaded_image->DeviceHandle,
                                   &devpath_guid, (VOID **)&boot_dp);
        if (!EFI_ERROR(status) && boot_dp) {
            UINT8 pdev = 0xFF, pfunc = 0xFF, rport = 0, hdepth = 0;
            parse_usb_device_path(boot_dp, &pdev, &pfunc, &rport, &hdepth);
            if (rport > 0) {
                g_boot_info.boot_on_usb = 1;
                g_boot_info.boot_usb_controller = find_xhci_controller_index(pdev, pfunc);
                g_boot_info.boot_usb_root_port = rport;
                Print(L"[+] Bootloader meldet: Installationsmedium auf USB (Strg %d, Port %d)\n",
                      g_boot_info.boot_usb_controller, g_boot_info.boot_usb_root_port);
            }
        }
    }

    EFI_HANDLE *handles = NULL;
    UINTN handle_count = 0;
    status = uefi_call_wrapper(BS->LocateHandleBuffer, 5, ByProtocol,
                               &g_usb_io_guid, NULL, &handle_count, &handles);
    if (!EFI_ERROR(status) && handles) {
        for (UINTN i = 0; i < handle_count &&
             g_boot_info.usb_device_count < BOOT_MAX_USB_DEVICES; i++) {
            EFI_USB_IO_PROTOCOL *usb_io = NULL;
            status = uefi_call_wrapper(BS->HandleProtocol, 3, handles[i],
                                       &g_usb_io_guid, (VOID **)&usb_io);
            if (EFI_ERROR(status) || !usb_io) continue;

            EFI_DEVICE_PATH_PROTOCOL *dp = NULL;
            status = uefi_call_wrapper(BS->HandleProtocol, 3, handles[i],
                                       &devpath_guid, (VOID **)&dp);

            UINT8 pdev = 0xFF, pfunc = 0xFF, rport = 0, hdepth = 0;
            if (!EFI_ERROR(status) && dp) {
                parse_usb_device_path(dp, &pdev, &pfunc, &rport, &hdepth);
            }

            EFI_USB_DEVICE_DESCRIPTOR dev_desc;
            boot_memset(&dev_desc, 0, sizeof(dev_desc));
            status = uefi_call_wrapper(usb_io->UsbGetDeviceDescriptor, 2,
                                       usb_io, &dev_desc);
            if (EFI_ERROR(status)) continue;

            EFI_USB_INTERFACE_DESCRIPTOR if_desc;
            boot_memset(&if_desc, 0, sizeof(if_desc));
            status = uefi_call_wrapper(usb_io->UsbGetInterfaceDescriptor, 2,
                                       usb_io, &if_desc);
            if (EFI_ERROR(status)) continue;

            BootUsbDevice *u = &g_boot_info.usb_devices[g_boot_info.usb_device_count];
            boot_memset(u, 0, sizeof(*u));

            u->controller_index = find_xhci_controller_index(pdev, pfunc);
            u->root_port = rport;
            u->hub_depth = hdepth;
            u->vendor_id = dev_desc.IdVendor;
            u->product_id = dev_desc.IdProduct;
            u->device_class = dev_desc.DeviceClass;
            u->device_subclass = dev_desc.DeviceSubClass;
            u->device_protocol = dev_desc.DeviceProtocol;
            u->interface_class = if_desc.InterfaceClass;
            u->interface_subclass = if_desc.InterfaceSubClass;
            u->interface_protocol = if_desc.InterfaceProtocol;
            u->interface_number = if_desc.InterfaceNumber;

            if (if_desc.NumEndpoints > 0) {
                for (UINT8 ep = 0; ep < if_desc.NumEndpoints; ep++) {
                    EFI_USB_ENDPOINT_DESCRIPTOR ep_desc;
                    boot_memset(&ep_desc, 0, sizeof(ep_desc));
                    if (!EFI_ERROR(uefi_call_wrapper(usb_io->UsbGetEndpointDescriptor, 3,
                                                     usb_io, ep, &ep_desc))) {
                        if ((ep_desc.EndpointAddress & 0x80) &&
                            (ep_desc.Attributes & 0x03) == 0x03) {
                            u->endpoint_addr = ep_desc.EndpointAddress;
                            u->endpoint_packet_size = ep_desc.MaxPacketSize;
                            u->endpoint_interval = ep_desc.Interval;
                            break;
                        }
                    }
                }
            }

            if (if_desc.InterfaceClass == 0x08 || dev_desc.DeviceClass == 0x08) {
                u->is_storage = 1;
                u->device_type |= USB_DEV_TYPE_STORAGE;
            }
            if (if_desc.InterfaceClass == 0x03) {
                if (if_desc.InterfaceSubClass == 0x01 && if_desc.InterfaceProtocol == 0x01) {
                    u->is_keyboard = 1;
                    u->device_type |= USB_DEV_TYPE_KEYBOARD;
                } else if (if_desc.InterfaceSubClass == 0x01 && if_desc.InterfaceProtocol == 0x02) {
                    u->is_mouse = 1;
                    u->device_type |= USB_DEV_TYPE_MOUSE;
                } else {
                    u->device_type |= USB_DEV_TYPE_HID_OTHER;
                }
            }
            if (if_desc.InterfaceClass == 0x09 || dev_desc.DeviceClass == 0x09) {
                u->device_type |= USB_DEV_TYPE_HUB;
            }

            if (g_boot_info.boot_on_usb &&
                u->controller_index == g_boot_info.boot_usb_controller &&
                u->root_port == g_boot_info.boot_usb_root_port) {
                u->is_boot_medium = 1;
                u->is_storage = 1;
                u->device_type |= USB_DEV_TYPE_BOOT_MEDIUM | USB_DEV_TYPE_STORAGE;
            }

            g_boot_info.usb_device_count++;
        }
        uefi_call_wrapper(BS->FreePool, 1, handles);
    }

    handles = NULL;
    handle_count = 0;
    status = uefi_call_wrapper(BS->LocateHandleBuffer, 5, ByProtocol,
                               &block_io_guid, NULL, &handle_count, &handles);
    if (!EFI_ERROR(status) && handles) {
        for (UINTN i = 0; i < handle_count; i++) {
            EFI_DEVICE_PATH_PROTOCOL *dp = NULL;
            status = uefi_call_wrapper(BS->HandleProtocol, 3, handles[i],
                                       &devpath_guid, (VOID **)&dp);
            if (EFI_ERROR(status) || !dp) continue;

            UINT8 pdev = 0xFF, pfunc = 0xFF, rport = 0, hdepth = 0;
            parse_usb_device_path(dp, &pdev, &pfunc, &rport, &hdepth);
            if (rport == 0) continue;

            UINT8 c_idx = find_xhci_controller_index(pdev, pfunc);
            int exists = 0;
            for (UINT32 d = 0; d < g_boot_info.usb_device_count; d++) {
                if (g_boot_info.usb_devices[d].controller_index == c_idx &&
                    g_boot_info.usb_devices[d].root_port == rport) {
                    g_boot_info.usb_devices[d].is_storage = 1;
                    g_boot_info.usb_devices[d].device_type |= USB_DEV_TYPE_STORAGE;
                    if (g_boot_info.boot_on_usb &&
                        c_idx == g_boot_info.boot_usb_controller &&
                        rport == g_boot_info.boot_usb_root_port) {
                        g_boot_info.usb_devices[d].is_boot_medium = 1;
                        g_boot_info.usb_devices[d].device_type |= USB_DEV_TYPE_BOOT_MEDIUM;
                    }
                    exists = 1;
                    break;
                }
            }

            if (!exists && g_boot_info.usb_device_count < BOOT_MAX_USB_DEVICES) {
                BootUsbDevice *u = &g_boot_info.usb_devices[g_boot_info.usb_device_count++];
                boot_memset(u, 0, sizeof(*u));
                u->controller_index = c_idx;
                u->root_port = rport;
                u->hub_depth = hdepth;
                u->is_storage = 1;
                u->device_type = USB_DEV_TYPE_STORAGE;
                if (g_boot_info.boot_on_usb &&
                    c_idx == g_boot_info.boot_usb_controller &&
                    rport == g_boot_info.boot_usb_root_port) {
                    u->is_boot_medium = 1;
                    u->device_type |= USB_DEV_TYPE_BOOT_MEDIUM;
                }
            }
        }
        uefi_call_wrapper(BS->FreePool, 1, handles);
    }

    if (g_boot_info.boot_on_usb) {
        int found = 0;
        for (UINT32 d = 0; d < g_boot_info.usb_device_count; d++) {
            if (g_boot_info.usb_devices[d].controller_index == g_boot_info.boot_usb_controller &&
                g_boot_info.usb_devices[d].root_port == g_boot_info.boot_usb_root_port) {
                g_boot_info.usb_devices[d].is_boot_medium = 1;
                g_boot_info.usb_devices[d].is_storage = 1;
                g_boot_info.usb_devices[d].device_type |= USB_DEV_TYPE_BOOT_MEDIUM | USB_DEV_TYPE_STORAGE;
                found = 1;
                break;
            }
        }
        if (!found && g_boot_info.usb_device_count < BOOT_MAX_USB_DEVICES) {
            BootUsbDevice *u = &g_boot_info.usb_devices[g_boot_info.usb_device_count++];
            boot_memset(u, 0, sizeof(*u));
            u->controller_index = g_boot_info.boot_usb_controller;
            u->root_port = g_boot_info.boot_usb_root_port;
            u->is_boot_medium = 1;
            u->is_storage = 1;
            u->device_type = USB_DEV_TYPE_BOOT_MEDIUM | USB_DEV_TYPE_STORAGE;
        }
    }

    Print(L"[+] UEFI USB-Klassifizierung: %d Geraete gesichert fuer Kernel-Handoff\n",
          g_boot_info.usb_device_count);
}

static void collect_xhci_controllers(void) {
    EFI_GUID pci_io_guid = EFI_PCI_IO_PROTOCOL_GUID;
    EFI_HANDLE *handles = NULL;
    UINTN handle_count = 0;
    EFI_STATUS status = uefi_call_wrapper(
        BS->LocateHandleBuffer, 5, ByProtocol, &pci_io_guid, NULL,
        &handle_count, &handles);
    if (EFI_ERROR(status) || !handles) return;

    for (UINTN i = 0; i < handle_count &&
         g_boot_info.xhci_controller_count < BOOT_MAX_XHCI_CONTROLLERS; i++) {

        EFI_PCI_IO_PROTOCOL *pci = NULL;
        status = uefi_call_wrapper(BS->HandleProtocol, 3, handles[i],
                                   &pci_io_guid, (VOID **)&pci);
        if (EFI_ERROR(status) || !pci) continue;

        UINT32 config[16] = {0};
        status = uefi_call_wrapper(pci->Pci.Read, 5, pci,
                                   EfiPciIoWidthUint32, 0, 16, config);
        if (EFI_ERROR(status)) continue;

        UINT32 class_reg = config[2];
        UINT8 class_code = (UINT8)(class_reg >> 24);
        UINT8 subclass = (UINT8)(class_reg >> 16);
        UINT8 prog_if = (UINT8)(class_reg >> 8);
        if (class_code != 0x0C || subclass != 0x03 || prog_if != 0x30)
            continue;

        uefi_call_wrapper(BS->ConnectController, 4, handles[i], NULL, NULL, TRUE);

        UINT32 bar_low = config[4];
        if (bar_low & 1U) continue;
        UINT64 bar0 = (UINT64)(bar_low & ~0x0FU);
        if (((bar_low >> 1) & 3U) == 2U)
            bar0 |= (UINT64)config[5] << 32;
        if (!bar0) continue;

        BootXhciController *controller =
            &g_boot_info.xhci_controllers[g_boot_info.xhci_controller_count];
        UINTN segment = 0, bus = 0, device = 0, function = 0;
        status = uefi_call_wrapper(pci->GetLocation, 5, pci, &segment,
                                   &bus, &device, &function);
        if (EFI_ERROR(status) || segment > 0xFFFF || bus > 0xFF ||
            device > 0x1F || function > 7) continue;

        controller->segment = (UINT16)segment;
        controller->bus = (UINT8)bus;
        controller->device = (UINT8)device;
        controller->function = (UINT8)function;
        controller->vendor_id = (UINT16)config[0];
        controller->device_id = (UINT16)(config[0] >> 16);
        controller->bar0 = bar0;
        g_boot_info.xhci_controller_count++;
    }

    uefi_call_wrapper(BS->FreePool, 1, handles);
}

static EFI_STATUS load_file(EFI_HANDLE image_handle, const CHAR16 *filename, VOID **buffer, UINTN *size) {
    EFI_STATUS status;
    EFI_LOADED_IMAGE *loaded_image = NULL;
    EFI_GUID loaded_image_guid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
    EFI_GUID sfsp_guid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *sfsp = NULL;
    EFI_FILE_PROTOCOL *root = NULL;
    EFI_FILE_PROTOCOL *file = NULL;

    status = uefi_call_wrapper(BS->HandleProtocol, 3, image_handle, &loaded_image_guid, (VOID**)&loaded_image);
    if (EFI_ERROR(status)) return status;

    status = uefi_call_wrapper(BS->HandleProtocol, 3, loaded_image->DeviceHandle, &sfsp_guid, (VOID**)&sfsp);
    if (EFI_ERROR(status)) return status;

    status = uefi_call_wrapper(sfsp->OpenVolume, 2, sfsp, &root);
    if (EFI_ERROR(status)) return status;

    status = uefi_call_wrapper(root->Open, 5, root, &file, (CHAR16*)filename, EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(status)) {
        uefi_call_wrapper(root->Close, 1, root);
        return status;
    }

    EFI_FILE_INFO *info = NULL;
    UINTN info_size = sizeof(EFI_FILE_INFO) + 1024;
    info = (EFI_FILE_INFO*)AllocatePool(info_size);
    if (!info) {
        uefi_call_wrapper(file->Close, 1, file);
        uefi_call_wrapper(root->Close, 1, root);
        return EFI_OUT_OF_RESOURCES;
    }

    EFI_GUID info_guid = EFI_FILE_INFO_ID;
    status = uefi_call_wrapper(file->GetInfo, 4, file, &info_guid, &info_size, info);
    if (EFI_ERROR(status)) {
        FreePool(info);
        uefi_call_wrapper(file->Close, 1, file);
        uefi_call_wrapper(root->Close, 1, root);
        return status;
    }

    *size = info->FileSize;
    FreePool(info);

    *buffer = AllocatePool(*size);
    if (!*buffer) {
        uefi_call_wrapper(file->Close, 1, file);
        uefi_call_wrapper(root->Close, 1, root);
        return EFI_OUT_OF_RESOURCES;
    }

    status = uefi_call_wrapper(file->Read, 3, file, size, *buffer);
    uefi_call_wrapper(file->Close, 1, file);
    uefi_call_wrapper(root->Close, 1, root);

    return status;
}

EFI_STATUS efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    InitializeLib(ImageHandle, SystemTable);

    if (BS && BS->SetWatchdogTimer) {
        uefi_call_wrapper(BS->SetWatchdogTimer, 4, 0, 0, 0, NULL);
    }

    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
    EFI_GUID gop_guid = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;

    EFI_STATUS st = uefi_call_wrapper(BS->LocateProtocol, 3, &gop_guid, NULL, (VOID**)&gop);
    if (EFI_ERROR(st)) {
        Print(L"[!] FEHLER: GOP nicht gefunden!\n");
        while(1);
    }

    UINT32 best_mode = gop->Mode->Mode;
    UINT32 max_width = 0;
    UINT32 best_height = 0;

    for (UINT32 m = 0; m < gop->Mode->MaxMode; m++) {
        UINTN size_info = 0;
        EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = NULL;

        st = uefi_call_wrapper(gop->QueryMode, 4, gop, m, &size_info, &info);
        if (st == EFI_SUCCESS && info && info->VerticalResolution > 0) {
            UINT32 w = info->HorizontalResolution;
            UINT32 h = info->VerticalResolution;

            if (w > max_width || (w == max_width && h <= best_height)) {
                max_width = w;
                best_height = h;
                best_mode = m;
            }
        }
    }

    uefi_call_wrapper(gop->SetMode, 2, gop, best_mode);

    boot_memset(&g_boot_packet, 0, sizeof(g_boot_packet));
    g_boot_info.magic = BOOT_MAGIC;
    g_boot_info.framebuffer_base = (uint64_t)gop->Mode->FrameBufferBase;
    g_boot_info.framebuffer_size = (uint64_t)gop->Mode->FrameBufferSize;
    g_boot_info.width = gop->Mode->Info->HorizontalResolution;
    g_boot_info.height = gop->Mode->Info->VerticalResolution;
    g_boot_info.pixels_per_scanline = gop->Mode->Info->PixelsPerScanLine ? gop->Mode->Info->PixelsPerScanLine : gop->Mode->Info->HorizontalResolution;
    g_boot_info.rsdp_addr = find_acpi_rsdp(SystemTable);

    collect_xhci_controllers();
    collect_usb_devices(ImageHandle);
    collect_boot_device_info(ImageHandle);

    // 1. KERNEL.ELF laden
    VOID *elf_file = NULL;
    UINTN elf_size = 0;
    st = load_file(ImageHandle, L"\\KERNEL.ELF", &elf_file, &elf_size);
    if (EFI_ERROR(st)) {
        st = load_file(ImageHandle, L"\\EFI\\BOOT\\KERNEL.ELF", &elf_file, &elf_size);
    }
    if (EFI_ERROR(st) || !elf_file) {
        Print(L"[!] FEHLER: KERNEL.ELF konnte nicht geladen werden!\n");
        while(1);
    }

    // 2. ROOTFS.IMG (Initrd) komplett in den RAM laden!
    VOID *initrd_file = NULL;
    UINTN initrd_size = 0;
    st = load_file(ImageHandle, L"\\ROOTFS.IMG", &initrd_file, &initrd_size);
    if (EFI_ERROR(st)) {
        st = load_file(ImageHandle, L"\\EFI\\BOOT\\ROOTFS.IMG", &initrd_file, &initrd_size);
    }
    if (EFI_ERROR(st) || !initrd_file) {
        Print(L"[!] FEHLER: ROOTFS.IMG konnte nicht in den RAM geladen werden!\n");
        while(1);
    }
    Print(L"[+] Initrd (RAM-Disk) erfolgreich geladen: %d Bytes\n", initrd_size);

    g_boot_info.initrd_addr = (uint64_t)(UINTN)initrd_file;
    g_boot_info.initrd_size = (uint64_t)initrd_size;

    // 3. ELF-Segmente laden (seiten-alignt mit Overlap-Erkennung)
    Elf64_Ehdr *ehdr = (Elf64_Ehdr*)elf_file;
    Elf64_Phdr *phdrs = (Elf64_Phdr*)((UINT8*)elf_file + ehdr->e_phoff);
    UINT64 alloc_starts[16];
    UINT64 alloc_ends[16];
    int alloc_count = 0;

    for (UINT16 i = 0; i < ehdr->e_phnum; i++) {
        if (phdrs[i].p_type != 1 || phdrs[i].p_memsz == 0) continue;

        UINT64 seg_start = phdrs[i].p_paddr & ~0xFFFULL;
        UINT64 seg_end   = (phdrs[i].p_paddr + phdrs[i].p_memsz + 0xFFFULL) & ~0xFFFULL;

        UINT64 req_start = seg_start;
        for (int k = 0; k < alloc_count; k++) {
            if (req_start >= alloc_starts[k] && req_start < alloc_ends[k]) {
                req_start = alloc_ends[k];
            }
        }

        if (req_start < seg_end) {
            UINTN pages = (UINTN)((seg_end - req_start) / 4096ULL);
            EFI_PHYSICAL_ADDRESS paddr = req_start;
            st = uefi_call_wrapper(BS->AllocatePages, 4, AllocateAddress, EfiLoaderData, pages, &paddr);
            if (EFI_ERROR(st)) {
                Print(L"[!] Warnung: Kernel-Segment 0x%lx (%d Seiten) nicht exklusiv allokiert (%r)\n",
                      (UINTN)req_start, pages, st);
            } else if (alloc_count < 16) {
                alloc_starts[alloc_count] = req_start;
                alloc_ends[alloc_count] = seg_end;
                alloc_count++;
            }
        }

        VOID *dest = (VOID*)(UINTN)phdrs[i].p_vaddr;
        VOID *src = (VOID*)((UINT8*)elf_file + phdrs[i].p_offset);
        boot_memcpy(dest, src, phdrs[i].p_filesz);

        if (phdrs[i].p_memsz > phdrs[i].p_filesz) {
            boot_memset((UINT8*)dest + phdrs[i].p_filesz, 0, phdrs[i].p_memsz - phdrs[i].p_filesz);
        }
    }

    UINT64 entry_point = ehdr->e_entry;

    UINTN mmap_size = 0, map_key = 0, desc_size = 0;
    UINT32 desc_ver = 0;
    uefi_call_wrapper(BS->GetMemoryMap, 5, &mmap_size, NULL, &map_key, &desc_size, &desc_ver);
    mmap_size += 8192;

    UINTN pages = EFI_SIZE_TO_PAGES(mmap_size);
    EFI_PHYSICAL_ADDRESS mmap_phys = 0;
    uefi_call_wrapper(BS->AllocatePages, 4, AllocateAnyPages, EfiLoaderData, pages, &mmap_phys);
    EFI_MEMORY_DESCRIPTOR *mmap = (EFI_MEMORY_DESCRIPTOR*)(UINTN)mmap_phys;

    uefi_call_wrapper(BS->GetMemoryMap, 5, &mmap_size, mmap, &map_key, &desc_size, &desc_ver);

    UINT64 total_bytes = 0;
    UINTN num_entries = mmap_size / desc_size;
    for (UINTN i = 0; i < num_entries; i++) {
        EFI_MEMORY_DESCRIPTOR *desc = (EFI_MEMORY_DESCRIPTOR*)((UINT8*)mmap + i * desc_size);
        if (desc->Type == EfiConventionalMemory || desc->Type == EfiLoaderCode || desc->Type == EfiLoaderData ||
            desc->Type == EfiBootServicesCode || desc->Type == EfiBootServicesData) {
            total_bytes += desc->NumberOfPages * 4096ULL;
        }
    }

    g_boot_info.mmap_addr = (uint64_t)(UINTN)mmap;
    g_boot_info.mmap_size = (uint64_t)mmap_size;
    g_boot_info.mmap_desc_size = (uint64_t)desc_size;
    g_boot_info.mmap_desc_version = desc_ver;
    g_boot_info.total_ram_mb = total_bytes / (1024 * 1024);

    while (1) {
        st = uefi_call_wrapper(BS->GetMemoryMap, 5, &mmap_size, mmap, &map_key, &desc_size, &desc_ver);
        if (EFI_ERROR(st)) continue;

        st = uefi_call_wrapper(BS->ExitBootServices, 2, ImageHandle, map_key);
        if (!EFI_ERROR(st)) break;
    }

    UINT64 stack_top = (UINT64)(UINTN)(g_boot_stack + sizeof(g_boot_stack));
    stack_top = (stack_top & ~0xFULL) - 8;

    __asm__ volatile(
        "movq %0, %%rsp\n\t"
        "jmp *%2\n\t"
        :
        : "r"(stack_top), "D"(&g_boot_info), "a"(entry_point)
        : "memory"
    );

    while (1) {
        __asm__ volatile("hlt");
    }
    return EFI_SUCCESS;
}