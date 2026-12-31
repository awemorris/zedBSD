/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The minimal UEFI declarations used by the zedBSD loaders (x64 and
 * riscv64).
 *
 * Only the services and fields the loader uses are typed; every other table
 * slot keeps its place as an untyped pointer.
 */

#ifndef KERN_BOOTLOADER_UEFI_H
#define KERN_BOOTLOADER_UEFI_H

#include <stddef.h>
#include <stdint.h>

/*
 * The firmware's calling convention: the Microsoft one on x64, and the
 * processor's own on RISC-V, where UEFI uses the standard calling
 * convention unchanged.
 */
#if defined(__x86_64__)
#define EFIAPI __attribute__((ms_abi))
#else
#define EFIAPI
#endif

/* KeyShiftState: the other bits are meaningful only with this one. */
#define EFI_SHIFT_STATE_VALID 0x80000000U
#define EFI_RIGHT_SHIFT_PRESSED 0x00000001U
#define EFI_LEFT_SHIFT_PRESSED 0x00000002U
#define EFI_RIGHT_CONTROL_PRESSED 0x00000004U
#define EFI_LEFT_CONTROL_PRESSED 0x00000008U
#define EFI_RIGHT_ALT_PRESSED 0x00000010U
#define EFI_LEFT_ALT_PRESSED 0x00000020U

/* Variable attributes (UEFI Specification, SetVariable). */
#define EFI_VARIABLE_NON_VOLATILE 0x00000001U
#define EFI_VARIABLE_BOOTSERVICE_ACCESS 0x00000002U
#define EFI_VARIABLE_RUNTIME_ACCESS 0x00000004U

/* KeyToggleState: valid, and modifier keys alone reported as events. */
#define EFI_TOGGLE_STATE_VALID 0x80U
#define EFI_KEY_STATE_EXPOSED 0x40U

/* The status codes the loader tells apart; an error has the top bit set. */
#define EFI_SUCCESS ((EFI_STATUS)0)
#define EFI_LOAD_ERROR (0x8000000000000001ULL)
#define EFI_INVALID_PARAMETER (0x8000000000000002ULL)
#define EFI_UNSUPPORTED (0x8000000000000003ULL)
#define EFI_BAD_BUFFER_SIZE (0x8000000000000004ULL)
#define EFI_BUFFER_TOO_SMALL (0x8000000000000005ULL)
#define EFI_NOT_READY (0x8000000000000006ULL)
#define EFI_DEVICE_ERROR (0x8000000000000007ULL)
#define EFI_OUT_OF_RESOURCES (0x8000000000000009ULL)
#define EFI_NO_MEDIA (0x800000000000000cULL)
#define EFI_MEDIA_CHANGED (0x800000000000000dULL)
#define EFI_NOT_FOUND (0x800000000000000eULL)
#define EFI_ACCESS_DENIED (0x800000000000000fULL)
#define EFI_WRITE_PROTECTED (0x8000000000000008ULL)
#define EFI_VOLUME_FULL (0x800000000000000bULL)
#define EFI_ERROR(status) (((status) & 0x8000000000000000ULL) != 0)

/* The file open mode and attribute the loader uses. */
#define EFI_FILE_MODE_READ 0x0000000000000001ULL
#define EFI_FILE_MODE_WRITE 0x0000000000000002ULL
#define EFI_FILE_MODE_CREATE 0x8000000000000000ULL
#define EFI_FILE_DIRECTORY 0x0000000000000010ULL

/*
 * The bit of OsIndications that asks the firmware to stop in its settings
 * at the next start, and of OsIndicationsSupported that says it can.
 *
 * Value referenced: UEFI Specification 2.10, Boot Manager, Exchanging
 * Information Between the OS and Firmware.
 */
#define EFI_OS_INDICATIONS_BOOT_TO_FW_UI 0x0000000000000001ULL

/*
 * How ResetSystem resets the machine.
 *
 * Values referenced: UEFI Specification 2.10, Services - Runtime Services,
 * Reset System (EFI_RESET_TYPE).
 */
enum efi_reset_type {
	EfiResetCold,
	EfiResetWarm,
	EfiResetShutdown
};

/* How AllocatePages chooses the pages. */
enum efi_allocate_type {
	AllocateAnyPages,
	AllocateMaxAddress,
	AllocateAddress,
	MaxAllocateType
};

/* The memory types of the firmware's memory map and allocations. */
enum efi_memory_type {
	EfiReservedMemoryType,
	EfiLoaderCode,
	EfiLoaderData,
	EfiBootServicesCode,
	EfiBootServicesData,
	EfiRuntimeServicesCode,
	EfiRuntimeServicesData,
	EfiConventionalMemory,
	EfiUnusableMemory,
	EfiACPIReclaimMemory,
	EfiACPIMemoryNVS,
	EfiMemoryMappedIO,
	EfiMemoryMappedIOPortSpace,
	EfiPalCode,
	EfiPersistentMemory,
	EfiUnacceptedMemoryType,
	EfiMaxMemoryType
};

/* How LocateHandleBuffer chooses the handles. */
enum efi_locate_search_type {
	AllHandles,
	ByRegisterNotify,
	ByProtocol
};

/* The UEFI specification's scalar types. */
typedef uint8_t BOOLEAN;
typedef uint16_t CHAR16;
typedef int16_t INT16;
typedef uint64_t EFI_STATUS;
typedef void *EFI_HANDLE;
typedef void *EFI_EVENT;
typedef uint64_t EFI_PHYSICAL_ADDRESS;
typedef uint64_t EFI_VIRTUAL_ADDRESS;
typedef uintptr_t UINTN;
typedef uint32_t UINT32;
typedef uint64_t UINT64;

/* A protocol or table identifier. */
typedef struct {
	uint32_t Data1;
	uint16_t Data2;
	uint16_t Data3;
	uint8_t Data4[8];
} EFI_GUID;

/* The header every UEFI table starts with. */
typedef struct {
	UINT64 Signature;
	UINT32 Revision;
	UINT32 HeaderSize;
	UINT32 CRC32;
	UINT32 Reserved;
} EFI_TABLE_HEADER;

/* One entry of the system table's configuration tables, such as ACPI's. */
typedef struct {
	EFI_GUID VendorGuid;
	void *VendorTable;
} EFI_CONFIGURATION_TABLE;

/* The attribute of a range the firmware keeps using at runtime. */
#define EFI_MEMORY_RUNTIME 0x8000000000000000ULL

/* One range of the firmware's memory map. */
typedef struct {
	UINT32 Type;
	UINT32 Pad;
	EFI_PHYSICAL_ADDRESS PhysicalStart;
	EFI_VIRTUAL_ADDRESS VirtualStart;
	UINT64 NumberOfPages;
	UINT64 Attribute;
} EFI_MEMORY_DESCRIPTOR;

/* A time stamp of a file. */
typedef struct {
	uint16_t Year;
	uint8_t Month;
	uint8_t Day;
	uint8_t Hour;
	uint8_t Minute;
	uint8_t Second;
	uint8_t Pad1;
	UINT32 Nanosecond;
	INT16 TimeZone;
	uint8_t Daylight;
	uint8_t Pad2;
} EFI_TIME;

/* The information GetInfo reports for a file. */
typedef struct {
	UINT64 Size;
	UINT64 FileSize;
	UINT64 PhysicalSize;
	EFI_TIME CreateTime;
	EFI_TIME LastAccessTime;
	EFI_TIME ModificationTime;
	UINT64 Attribute;
	CHAR16 FileName[1];
} EFI_FILE_INFO;

/*
 * The information GetInfo reports for a file system, asked of its root.
 *
 * Value referenced: UEFI Specification 2.10, Protocols - Media Access,
 * EFI_FILE_SYSTEM_INFO.
 */
typedef struct {
	UINT64 Size;
	BOOLEAN ReadOnly;
	UINT64 VolumeSize;
	UINT64 FreeSpace;
	UINT32 BlockSize;
	CHAR16 VolumeLabel[1];
} EFI_FILE_SYSTEM_INFO;

/* The protocol structures the function types below refer to. */
struct efi_simple_text_output_protocol;
struct efi_boot_services;
struct efi_system_table;
struct efi_file_protocol;
struct efi_graphics_output_protocol;
struct efi_block_io_protocol;

/* The header of one device path node. */
typedef struct {
	uint8_t Type;
	uint8_t SubType;
	uint8_t Length[2];
} EFI_DEVICE_PATH_PROTOCOL;

/* Writes a string to a text console. */
typedef EFI_STATUS(EFIAPI *EFI_TEXT_STRING)(
    struct efi_simple_text_output_protocol *, const CHAR16 *);

/* Clears a text console and moves its cursor to the top left. */
typedef EFI_STATUS(EFIAPI *EFI_TEXT_CLEAR_SCREEN)(
    struct efi_simple_text_output_protocol *);

/* The text console the loader writes its messages to. */
typedef struct efi_simple_text_output_protocol {
	void *Reset;
	EFI_TEXT_STRING OutputString;
	void *TestString;
	void *QueryMode;
	void *SetMode;
	void *SetAttribute;
	EFI_TEXT_CLEAR_SCREEN ClearScreen;
	void *SetCursorPosition;
	void *EnableCursor;
	void *Mode;
} EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL;

/* One key event as the console input reports it: a scan code or a character. */
typedef struct {
	uint16_t ScanCode;
	CHAR16 UnicodeChar;
} EFI_INPUT_KEY;

/* The console input, which its own function pointers refer to. */
struct efi_simple_text_input_protocol;

/*
 * The console input: key events without the modifier keys' state.
 *
 * Value referenced: UEFI Specification 2.10, Protocols - Console Support,
 * EFI_SIMPLE_TEXT_INPUT_PROTOCOL.
 */
typedef struct efi_simple_text_input_protocol {
	EFI_STATUS (EFIAPI *Reset)(struct efi_simple_text_input_protocol *,
	    BOOLEAN);
	EFI_STATUS (EFIAPI *ReadKeyStroke)(
	    struct efi_simple_text_input_protocol *, EFI_INPUT_KEY *);
	EFI_EVENT WaitForKey;
} EFI_SIMPLE_TEXT_INPUT_PROTOCOL;

/* The modifier and toggle keys' state that came with one key event. */
typedef struct {
	UINT32 KeyShiftState;
	uint8_t KeyToggleState;
} EFI_KEY_STATE;

/* One key event with the modifier state (the extended console input). */
typedef struct {
	EFI_INPUT_KEY Key;
	EFI_KEY_STATE KeyState;
} EFI_KEY_DATA;

/* The extended console input, which its own function pointers refer to. */
struct efi_simple_text_input_ex_protocol;

/* The extended console input: key events with the modifier keys' state. */
typedef struct efi_simple_text_input_ex_protocol {
	EFI_STATUS (EFIAPI *Reset)(struct efi_simple_text_input_ex_protocol *,
	    BOOLEAN);
	EFI_STATUS (EFIAPI *ReadKeyStrokeEx)(
	    struct efi_simple_text_input_ex_protocol *, EFI_KEY_DATA *);
	EFI_EVENT WaitForKeyEx;
	EFI_STATUS (EFIAPI *SetState)(struct efi_simple_text_input_ex_protocol *,
	    uint8_t *);
	void *RegisterKeyNotify;
	void *UnregisterKeyNotify;
} EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL;

/* The boot services the loader calls. */
typedef EFI_STATUS(EFIAPI *EFI_ALLOCATE_PAGES)(int, int, UINTN,
					       EFI_PHYSICAL_ADDRESS *);
typedef EFI_STATUS(EFIAPI *EFI_FREE_PAGES)(EFI_PHYSICAL_ADDRESS, UINTN);
typedef EFI_STATUS(EFIAPI *EFI_GET_MEMORY_MAP)(UINTN *, EFI_MEMORY_DESCRIPTOR *,
					       UINTN *, UINTN *, UINT32 *);
typedef EFI_STATUS(EFIAPI *EFI_ALLOCATE_POOL)(int, UINTN, void **);
typedef EFI_STATUS(EFIAPI *EFI_FREE_POOL)(void *);
typedef EFI_STATUS(EFIAPI *EFI_HANDLE_PROTOCOL)(EFI_HANDLE, const EFI_GUID *,
						void **);
typedef EFI_STATUS(EFIAPI *EFI_EXIT_BOOT_SERVICES)(EFI_HANDLE, UINTN);
typedef EFI_STATUS(EFIAPI *EFI_STALL)(UINTN);
typedef EFI_STATUS(EFIAPI *EFI_LOCATE_PROTOCOL)(const EFI_GUID *, void *,
						void **);
typedef EFI_STATUS(EFIAPI *EFI_LOCATE_HANDLE_BUFFER)(
	int, const EFI_GUID *, void *, UINTN *, EFI_HANDLE **);
typedef EFI_STATUS(EFIAPI *EFI_CONNECT_CONTROLLER)(EFI_HANDLE, EFI_HANDLE *,
						   void *, BOOLEAN);
typedef EFI_STATUS(EFIAPI *EFI_SET_WATCHDOG_TIMER)(UINTN, UINT64, UINTN,
						   CHAR16 *);

/*
 * The runtime service that moves the firmware's runtime services to the
 * virtual addresses its memory descriptors name.
 */
typedef EFI_STATUS(EFIAPI *EFI_SET_VIRTUAL_ADDRESS_MAP)(
	UINTN, UINTN, UINT32, EFI_MEMORY_DESCRIPTOR *);

/*
 * Variable services (Value referenced: UEFI Specification (EFI_RUNTIME_SERVICES)).
 */
typedef EFI_STATUS(EFIAPI *EFI_GET_VARIABLE)(
	CHAR16 *, const EFI_GUID *, UINT32 *, UINTN *, void *);
typedef EFI_STATUS(EFIAPI *EFI_GET_NEXT_VARIABLE_NAME)(
	UINTN *, CHAR16 *, EFI_GUID *);
typedef EFI_STATUS(EFIAPI *EFI_SET_VARIABLE)(
	CHAR16 *, const EFI_GUID *, UINT32, UINTN, const void *);

/* Resets or turns off the machine; it does not return when it works. */
typedef void(EFIAPI *EFI_RESET_SYSTEM)(int, EFI_STATUS, UINTN, void *);

/*
 * The runtime services table, up to the services the loader calls.
 *
 * It stays valid after ExitBootServices, at its physical address until
 * SetVirtualAddressMap has been called.
 */
typedef struct efi_runtime_services {
	EFI_TABLE_HEADER Hdr;
	void *GetTime;
	void *SetTime;
	void *GetWakeupTime;
	void *SetWakeupTime;
	EFI_SET_VIRTUAL_ADDRESS_MAP SetVirtualAddressMap;
	void *ConvertPointer;
	EFI_GET_VARIABLE GetVariable;
	EFI_GET_NEXT_VARIABLE_NAME GetNextVariableName;
	EFI_SET_VARIABLE SetVariable;
	void *GetNextHighMonotonicCount;
	EFI_RESET_SYSTEM ResetSystem;
} EFI_RUNTIME_SERVICES;

/* The boot services table, valid until ExitBootServices. */
typedef struct efi_boot_services {
	EFI_TABLE_HEADER Hdr;
	void *RaiseTPL;
	void *RestoreTPL;
	EFI_ALLOCATE_PAGES AllocatePages;
	EFI_FREE_PAGES FreePages;
	EFI_GET_MEMORY_MAP GetMemoryMap;
	EFI_ALLOCATE_POOL AllocatePool;
	EFI_FREE_POOL FreePool;
	void *CreateEvent;
	void *SetTimer;
	void *WaitForEvent;
	void *SignalEvent;
	void *CloseEvent;
	void *CheckEvent;
	void *InstallProtocolInterface;
	void *ReinstallProtocolInterface;
	void *UninstallProtocolInterface;
	EFI_HANDLE_PROTOCOL HandleProtocol;
	void *Reserved;
	void *RegisterProtocolNotify;
	void *LocateHandle;
	void *LocateDevicePath;
	void *InstallConfigurationTable;
	void *LoadImage;
	void *StartImage;
	void *Exit;
	void *UnloadImage;
	EFI_EXIT_BOOT_SERVICES ExitBootServices;
	void *GetNextMonotonicCount;
	EFI_STALL Stall;
	EFI_SET_WATCHDOG_TIMER SetWatchdogTimer;
	EFI_CONNECT_CONTROLLER ConnectController;
	void *DisconnectController;
	void *OpenProtocol;
	void *CloseProtocol;
	void *OpenProtocolInformation;
	void *ProtocolsPerHandle;
	EFI_LOCATE_HANDLE_BUFFER LocateHandleBuffer;
	EFI_LOCATE_PROTOCOL LocateProtocol;
	void *InstallMultipleProtocolInterfaces;
	void *UninstallMultipleProtocolInterfaces;
	void *CalculateCrc32;
	void *CopyMem;
	void *SetMem;
	void *CreateEventEx;
} EFI_BOOT_SERVICES;

/* The system table the firmware passes to the loader. */
typedef struct efi_system_table {
	EFI_TABLE_HEADER Hdr;
	CHAR16 *FirmwareVendor;
	UINT32 FirmwareRevision;
	EFI_HANDLE ConsoleInHandle;
	EFI_SIMPLE_TEXT_INPUT_PROTOCOL *ConIn;
	EFI_HANDLE ConsoleOutHandle;
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *ConOut;
	EFI_HANDLE StandardErrorHandle;
	EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL *StdErr;
	EFI_RUNTIME_SERVICES *RuntimeServices;
	EFI_BOOT_SERVICES *BootServices;
	UINTN NumberOfTableEntries;
	EFI_CONFIGURATION_TABLE *ConfigurationTable;
} EFI_SYSTEM_TABLE;

/* The loader's own image: where it was loaded from. */
typedef struct {
	UINT32 Revision;
	EFI_HANDLE ParentHandle;
	EFI_SYSTEM_TABLE *SystemTable;
	EFI_HANDLE DeviceHandle;
	void *FilePath;
	void *Reserved;
	UINT32 LoadOptionsSize;
	void *LoadOptions;
	void *ImageBase;
	UINT64 ImageSize;
	int ImageCodeType;
	int ImageDataType;
	void *Unload;
} EFI_LOADED_IMAGE_PROTOCOL;

/* The file services the loader calls. */
typedef EFI_STATUS(EFIAPI *EFI_FILE_OPEN)(struct efi_file_protocol *,
					  struct efi_file_protocol **,
					  const CHAR16 *, UINT64, UINT64);
typedef EFI_STATUS(EFIAPI *EFI_FILE_CLOSE)(struct efi_file_protocol *);
typedef EFI_STATUS(EFIAPI *EFI_FILE_READ)(struct efi_file_protocol *, UINTN *,
					  void *);
typedef EFI_STATUS(EFIAPI *EFI_FILE_SET_POSITION)(struct efi_file_protocol *,
						  UINT64);
typedef EFI_STATUS(EFIAPI *EFI_FILE_GET_INFO)(struct efi_file_protocol *,
					      const EFI_GUID *, UINTN *, void *);
typedef EFI_STATUS(EFIAPI *EFI_FILE_DELETE)(struct efi_file_protocol *);
typedef EFI_STATUS(EFIAPI *EFI_FILE_FLUSH)(struct efi_file_protocol *);
typedef EFI_STATUS(EFIAPI *EFI_FILE_WRITE)(struct efi_file_protocol *, UINTN *,
					   void *);

/* An open file or directory of a volume. */
typedef struct efi_file_protocol {
	UINT64 Revision;
	EFI_FILE_OPEN Open;
	EFI_FILE_CLOSE Close;
	EFI_FILE_DELETE Delete;
	EFI_FILE_READ Read;
	EFI_FILE_WRITE Write;
	void *GetPosition;
	EFI_FILE_SET_POSITION SetPosition;
	EFI_FILE_GET_INFO GetInfo;
	void *SetInfo;
	EFI_FILE_FLUSH Flush;
	void *OpenEx;
	void *ReadEx;
	void *WriteEx;
	void *FlushEx;
} EFI_FILE_PROTOCOL;

/* Opens a volume's root directory. */
typedef EFI_STATUS(EFIAPI *EFI_OPEN_VOLUME)(void *, EFI_FILE_PROTOCOL **);

/* A volume with a file system the firmware reads. */
typedef struct {
	UINT64 Revision;
	EFI_OPEN_VOLUME OpenVolume;
} EFI_SIMPLE_FILE_SYSTEM_PROTOCOL;

/* The medium behind a block device. */
typedef struct {
	UINT32 MediaId;
	BOOLEAN RemovableMedia;
	BOOLEAN MediaPresent;
	BOOLEAN LogicalPartition;
	BOOLEAN ReadOnly;
	BOOLEAN WriteCaching;
	UINT32 BlockSize;
	UINT32 IoAlign;
	UINT64 LastBlock;
} EFI_BLOCK_IO_MEDIA;

/* Reads blocks of a block device. */
typedef EFI_STATUS(EFIAPI *EFI_BLOCK_READ)(struct efi_block_io_protocol *,
					   UINT32, UINT64, UINTN, void *);

/* A block device the loader reads a volume's boot sector from. */
typedef struct efi_block_io_protocol {
	UINT64 Revision;
	EFI_BLOCK_IO_MEDIA *Media;
	void *Reset;
	EFI_BLOCK_READ ReadBlocks;
	void *WriteBlocks;
	void *FlushBlocks;
} EFI_BLOCK_IO_PROTOCOL;

/* The layout of a graphics mode's pixels. */
enum efi_graphics_pixel_format {
	PixelRedGreenBlueReserved8BitPerColor,
	PixelBlueGreenRedReserved8BitPerColor,
	PixelBitMask,
	PixelBltOnly,
	PixelFormatMax
};

/* The channel masks of a PixelBitMask mode. */
typedef struct {
	UINT32 RedMask;
	UINT32 GreenMask;
	UINT32 BlueMask;
	UINT32 ReservedMask;
} EFI_PIXEL_BITMASK;

/* The description of one graphics mode. */
typedef struct {
	UINT32 Version;
	UINT32 HorizontalResolution;
	UINT32 VerticalResolution;
	UINT32 PixelFormat;
	EFI_PIXEL_BITMASK PixelInformation;
	UINT32 PixelsPerScanLine;
} EFI_GRAPHICS_OUTPUT_MODE_INFORMATION;

/* The active graphics mode and its framebuffer. */
typedef struct {
	UINT32 MaxMode;
	UINT32 Mode;
	EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *Info;
	UINTN SizeOfInfo;
	EFI_PHYSICAL_ADDRESS FrameBufferBase;
	UINTN FrameBufferSize;
} EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE;

/*
 * The operations of Blt and one pixel of its buffer, blue first.
 *
 * Referenced: UEFI Specification 2.10, 12.9, Graphics Output Protocol, Blt().
 */
enum efi_graphics_output_blt_operation {
	EfiBltVideoFill,
	EfiBltVideoToBltBuffer,
	EfiBltBufferToVideo,
	EfiBltVideoToVideo,
	EfiGraphicsOutputBltOperationMax
};

typedef struct {
	uint8_t Blue;
	uint8_t Green;
	uint8_t Red;
	uint8_t Reserved;
} EFI_GRAPHICS_OUTPUT_BLT_PIXEL;

/*
 * Copies or fills a rectangle of the screen; Delta is the bytes of a row of
 * the buffer.
 */
typedef EFI_STATUS(EFIAPI *EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT)(struct efi_graphics_output_protocol *,
							     EFI_GRAPHICS_OUTPUT_BLT_PIXEL *, int,
							     UINTN, UINTN, UINTN, UINTN,
							     UINTN, UINTN, UINTN);

/* The graphics output the loader picks a mode and a framebuffer from. */
typedef struct efi_graphics_output_protocol {
	EFI_STATUS (EFIAPI *QueryMode)(struct efi_graphics_output_protocol *,
	    UINT32, UINTN *, EFI_GRAPHICS_OUTPUT_MODE_INFORMATION **);
	EFI_STATUS (EFIAPI *SetMode)(struct efi_graphics_output_protocol *, UINT32);
	EFI_GRAPHICS_OUTPUT_PROTOCOL_BLT Blt;
	EFI_GRAPHICS_OUTPUT_PROTOCOL_MODE *Mode;
} EFI_GRAPHICS_OUTPUT_PROTOCOL;

/*
 * The EDID of the monitor a graphics output drives: the one the monitor
 * sent (discovered) or the one in force after a platform override
 * (active).  Both protocols have this layout; a size of 0 means no EDID.
 */
typedef struct {
	UINT32 SizeOfEdid;
	uint8_t *Edid;
} EFI_EDID_PROTOCOL;

/*
 * A network interface the firmware offers, up to its permanent address and
 * type; the loader calls none of its functions.
 *
 * Value referenced: UEFI Specification 2.10, Protocols - Network,
 * EFI_SIMPLE_NETWORK_PROTOCOL and EFI_SIMPLE_NETWORK_MODE.
 */
typedef struct {
	uint8_t Addr[32];
} EFI_MAC_ADDRESS;

/* What an interface says of itself; the fields after the type are not declared. */
typedef struct {
	UINT32 State;
	UINT32 HwAddressSize;
	UINT32 MediaHeaderSize;
	UINT32 MaxPacketSize;
	UINT32 NvRamSize;
	UINT32 NvRamAccessSize;
	UINT32 ReceiveFilterMask;
	UINT32 ReceiveFilterSetting;
	UINT32 MaxMCastFilterCount;
	UINT32 MCastFilterCount;
	EFI_MAC_ADDRESS MCastFilter[16];
	EFI_MAC_ADDRESS CurrentAddress;
	EFI_MAC_ADDRESS BroadcastAddress;
	EFI_MAC_ADDRESS PermanentAddress;
	uint8_t IfType;
} EFI_SIMPLE_NETWORK_MODE;

_Static_assert(offsetof(EFI_SIMPLE_NETWORK_MODE, PermanentAddress) == 616U, "EFI_SIMPLE_NETWORK_MODE permanent address");
_Static_assert(offsetof(EFI_SIMPLE_NETWORK_MODE, IfType) == 648U, "EFI_SIMPLE_NETWORK_MODE interface type");

/* The interface's services, none of which is called, and its mode. */
typedef struct {
	UINT64 Revision;
	void *Start;
	void *Stop;
	void *Initialize;
	void *Reset;
	void *Shutdown;
	void *ReceiveFilters;
	void *StationAddress;
	void *Statistics;
	void *MCastIpToMac;
	void *NvData;
	void *GetStatus;
	void *Transmit;
	void *Receive;
	EFI_EVENT WaitForPacket;
	EFI_SIMPLE_NETWORK_MODE *Mode;
} EFI_SIMPLE_NETWORK_PROTOCOL;

/*
 * What the firmware says of a disk: the answers the disk gave to Inquiry or
 * Identify, in the words of the interface the disk is on.
 *
 * Value referenced: UEFI Specification 2.10, Protocols - Media Access,
 * EFI_DISK_INFO_PROTOCOL.
 */
typedef struct efi_disk_info_protocol {
	EFI_GUID Interface;
	EFI_STATUS (EFIAPI *Inquiry)(struct efi_disk_info_protocol *, void *, UINT32 *);
	EFI_STATUS (EFIAPI *Identify)(struct efi_disk_info_protocol *, void *, UINT32 *);
	void *SenseData;
	void *WhichIde;
} EFI_DISK_INFO_PROTOCOL;

/*
 * A command to an NVM Express controller, its completion, and the packet that
 * carries both to the firmware.
 *
 * Values referenced: UEFI Specification 2.10, Protocols - Media Access,
 * EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL.
 */
typedef struct {
	UINT32 Cdw0;
	uint8_t Flags;
	UINT32 Nsid;
	UINT32 Cdw2;
	UINT32 Cdw3;
	UINT32 Cdw10;
	UINT32 Cdw11;
	UINT32 Cdw12;
	UINT32 Cdw13;
	UINT32 Cdw14;
	UINT32 Cdw15;
} EFI_NVM_EXPRESS_COMMAND;

typedef struct {
	UINT32 DW0;
	UINT32 DW1;
	UINT32 DW2;
	UINT32 DW3;
} EFI_NVM_EXPRESS_COMPLETION;

typedef struct {
	UINT64 CommandTimeout;
	void *TransferBuffer;
	UINT32 TransferLength;
	void *MetadataBuffer;
	UINT32 MetadataLength;
	uint8_t QueueType;
	EFI_NVM_EXPRESS_COMMAND *NvmeCmd;
	EFI_NVM_EXPRESS_COMPLETION *NvmeCompletion;
} EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET;

_Static_assert(sizeof(EFI_NVM_EXPRESS_COMMAND) == 44U, "EFI_NVM_EXPRESS_COMMAND size");
_Static_assert(sizeof(EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET) == 56U, "EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET size");

/* The pass-through service of a controller; the loader calls only PassThru. */
typedef struct efi_nvm_express_pass_thru_protocol {
	void *Mode;
	EFI_STATUS (EFIAPI *PassThru)(struct efi_nvm_express_pass_thru_protocol *, UINT32,
	    EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET *, EFI_EVENT);
	void *GetNextNamespace;
	void *BuildDevicePath;
	void *GetNamespace;
} EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL;

/*
 * The identifiers of the protocols and tables the loader asks the firmware
 * for.  Each translation unit that includes this header has its own copy;
 * they are constants and never change.
 */

static const EFI_GUID EFI_LOADED_IMAGE_PROTOCOL_GUID = {
    0x5b1b31a1,
    0x9562,
    0x11d2,
    {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

static const EFI_GUID EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID = {
    0x964e5b22,
    0x6459,
    0x11d2,
    {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

static const EFI_GUID EFI_BLOCK_IO_PROTOCOL_GUID = {
    0x964e5b21,
    0x6459,
    0x11d2,
    {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

static const EFI_GUID EFI_DEVICE_PATH_PROTOCOL_GUID = {
    0x09576e91,
    0x6d3f,
    0x11d2,
    {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

static const EFI_GUID EFI_SIMPLE_TEXT_OUTPUT_PROTOCOL_GUID = {
    0x387477c2,
    0x69c7,
    0x11d2,
    {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

/* The mark the firmware puts on a device that its combined console writes to. */
static const EFI_GUID EFI_CONSOLE_OUT_DEVICE_GUID = {
    0xd3b36f2c,
    0xd551,
    0x11d4,
    {0x9a, 0x46, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

static const EFI_GUID EFI_FILE_INFO_ID = {
    0x09576e92,
    0x6d3f,
    0x11d2,
    {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

static const EFI_GUID EFI_FILE_SYSTEM_INFO_ID = {
    0x09576e93,
    0x6d3f,
    0x11d2,
    {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}};

/* The vendor of the variables the UEFI specification itself names. */
static const EFI_GUID EFI_GLOBAL_VARIABLE_GUID = {
    0x8be4df61,
    0x93ca,
    0x11d2,
    {0xaa, 0x0d, 0x00, 0xe0, 0x98, 0x03, 0x2b, 0x8c}};

static const EFI_GUID EFI_ACPI_TABLE_GUID = {
    0xeb9d2d30,
    0x2d88,
    0x11d3,
    {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

static const EFI_GUID EFI_ACPI_20_TABLE_GUID = {
    0x8868e871,
    0xe4f1,
    0x11d3,
    {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}};

/*
 * The configuration tables that hold the SMBIOS entry points, 3.0 and 2.x,
 * and the protocol of a network interface.
 *
 * Values referenced: UEFI Specification 2.10, EFI Configuration Table and
 * Protocols - Network.
 */
static const EFI_GUID EFI_SMBIOS3_TABLE_GUID = {
    0xf2fd1544,
    0x9794,
    0x4a2c,
    {0x99, 0x2e, 0xe5, 0xbb, 0xcf, 0x20, 0xe3, 0x94}};

static const EFI_GUID EFI_SMBIOS_TABLE_GUID = {
    0xeb9d2d31,
    0x2d88,
    0x11d3,
    {0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

static const EFI_GUID EFI_SIMPLE_NETWORK_PROTOCOL_GUID = {
    0xa19832b9,
    0xac25,
    0x11d3,
    {0x9a, 0x2d, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d}};

static const EFI_GUID EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID = {
    0x9042a9de,
    0x23dc,
    0x4a38,
    {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}};

/*
 * The EDID protocols, installed on the handle of the graphics output whose
 * monitor they describe.
 *
 * Values referenced: UEFI Specification 2.10, Protocols - Console Support,
 * EFI_EDID_ACTIVE_PROTOCOL and EFI_EDID_DISCOVERED_PROTOCOL (GUIDs).
 */
static const EFI_GUID EFI_EDID_ACTIVE_PROTOCOL_GUID = {
    0xbd8c1056,
    0x9f36,
    0x44ec,
    {0x92, 0xa8, 0xa6, 0x33, 0x7f, 0x81, 0x79, 0x86}};

static const EFI_GUID EFI_EDID_DISCOVERED_PROTOCOL_GUID = {
    0x1c0c34f6,
    0xd380,
    0x41fa,
    {0xa0, 0x49, 0x8a, 0xd0, 0x6c, 0x1a, 0x66, 0xaa}};

/*
 * The protocol a RISC-V firmware reports the boot hart's id through: the
 * application's entry has no register for it.
 */
struct riscv_efi_boot_protocol;
typedef EFI_STATUS(EFIAPI *RISCV_EFI_GET_BOOT_HARTID)(
    struct riscv_efi_boot_protocol *, UINTN *);
typedef struct riscv_efi_boot_protocol {
	UINT64 Revision;
	RISCV_EFI_GET_BOOT_HARTID GetBootHartId;
} RISCV_EFI_BOOT_PROTOCOL;

/*
 * The RISC-V boot protocol, and the configuration table that holds the
 * flattened device tree a firmware passes on a board without ACPI.
 *
 * Values referenced: riscv-non-isa/riscv-uefi boot_protocol.adoc
 * (RISCV_EFI_BOOT_PROTOCOL_GUID), Linux 6.8.12 include/linux/efi.h
 * (RISCV_EFI_BOOT_PROTOCOL_GUID, DEVICE_TREE_GUID).
 */
static const EFI_GUID RISCV_EFI_BOOT_PROTOCOL_GUID = {
    0xccd15fec,
    0x6f73,
    0x4eec,
    {0x83, 0x95, 0x3e, 0x69, 0xe4, 0xb9, 0x40, 0xbf}};

static const EFI_GUID EFI_DEVICE_TREE_GUID = {
    0xb1b621d5,
    0xf19c,
    0x41a5,
    {0x83, 0x0b, 0xd9, 0x15, 0x2c, 0x69, 0xaa, 0xe0}};

static const EFI_GUID EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL_GUID = {
    0xdd9e7534,
    0x7762,
    0x4698,
    {0x8c, 0x14, 0xf5, 0x85, 0x17, 0xa6, 0x25, 0xaa}};

/*
 * The disk information protocol, the interfaces its Interface names, and the
 * NVM Express pass-through protocol.
 *
 * Values referenced: UEFI Specification 2.10, Protocols - Media Access.
 */
static const EFI_GUID EFI_DISK_INFO_PROTOCOL_GUID = {
    0xd432a67f,
    0x14dc,
    0x484b,
    {0xb3, 0xbb, 0x3f, 0x02, 0x91, 0x84, 0x93, 0x27}};

static const EFI_GUID EFI_DISK_INFO_IDE_INTERFACE_GUID = {
    0x5e948fe3,
    0x26d3,
    0x42b5,
    {0xaf, 0x17, 0x61, 0x02, 0x87, 0x18, 0x8d, 0xec}};

static const EFI_GUID EFI_DISK_INFO_AHCI_INTERFACE_GUID = {
    0x9e498932,
    0x4abc,
    0x45af,
    {0xa3, 0x4d, 0x02, 0x47, 0x78, 0x7b, 0xe7, 0xc6}};

static const EFI_GUID EFI_DISK_INFO_USB_INTERFACE_GUID = {
    0xcb871572,
    0xc11a,
    0x47b5,
    {0xb4, 0x92, 0x67, 0x5e, 0xaf, 0xa7, 0x77, 0x27}};

static const EFI_GUID EFI_DISK_INFO_SCSI_INTERFACE_GUID = {
    0x08f74baa,
    0xea36,
    0x41d9,
    {0x95, 0x21, 0x21, 0xa7, 0x0f, 0x87, 0x80, 0xbc}};

static const EFI_GUID EFI_DISK_INFO_UFS_INTERFACE_GUID = {
    0x4b3029cc,
    0x6b98,
    0x47fb,
    {0xbc, 0x96, 0x76, 0xdc, 0xb8, 0x04, 0x41, 0xf0}};

static const EFI_GUID EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL_GUID = {
    0x52c78312,
    0x8edc,
    0x4233,
    {0x98, 0xf2, 0x1a, 0x1a, 0xa5, 0xe3, 0x88, 0xa5}};

#endif
