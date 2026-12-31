/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The maker, the model and the revision of a disk.
 *
 * An NVM Express disk is asked with Identify Controller through the
 * pass-through of its controller, the handle whose device path is the disk's
 * without its namespace node.  Every other disk is asked through DiskInfo on
 * its own handle: Identify for ATA, Inquiry for the others.  Both only read.
 */

#include "disk-model.h"
#include "volume-discovery.h"

/* The device path nodes: the end of the whole path, and an NVM Express namespace. */
#define DEVICE_PATH_END			0x7fU
#define DEVICE_PATH_END_ENTIRE		0xffU
#define DEVICE_PATH_MESSAGING		3U
#define MESSAGING_NVME			0x17U
#define DEVICE_PATH_NODE_HEADER		4U

/*
 * Identify Controller, and the fields of its data.
 *
 * Values referenced: NVM Express Base Specification 2.0, Identify command,
 * and UEFI Specification 2.10, EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL (the
 * namespace 0 names the controller, the timeout is in units of 100 ns).
 */
#define NVME_OPCODE_IDENTIFY		0x06U
#define NVME_CDW10_VALID		0x04U
#define NVME_IDENTIFY_CONTROLLER	0x01U
#define NVME_QUEUE_ADMIN		0U
#define NVME_CONTROLLER			0U
#define NVME_TIMEOUT			10000000U
#define NVME_DATA_SIZE			4096U
#define NVME_MODEL_OFFSET		24U
#define NVME_MODEL_SIZE			40U
#define NVME_REVISION_OFFSET		64U
#define NVME_REVISION_SIZE		8U

/* The room for DiskInfo's answer, and the fields of ATA Identify and of SCSI Inquiry. */
#define INFO_SIZE			512U
#define ATA_REVISION_OFFSET		46U
#define ATA_REVISION_SIZE		8U
#define ATA_MODEL_OFFSET		54U
#define ATA_MODEL_SIZE			40U
#define INQUIRY_VENDOR_OFFSET		8U
#define INQUIRY_VENDOR_SIZE		8U
#define INQUIRY_PRODUCT_OFFSET		16U
#define INQUIRY_PRODUCT_SIZE		16U
#define INQUIRY_REVISION_OFFSET		32U
#define INQUIRY_REVISION_SIZE		4U
#define INQUIRY_SIZE			36U

static int model_path(EFI_BOOT_SERVICES *boot, EFI_HANDLE handle, const uint8_t **bytes, size_t *length, size_t *last);
static void model_nvme(EFI_BOOT_SERVICES *boot, const uint8_t *path, size_t controller_length, char *model);
static EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL *model_nvme_controller(EFI_BOOT_SERVICES *boot, const uint8_t *path, size_t controller_length);
static int model_nvme_identify(EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL *nvme, uint8_t *data);
static void model_disk_info(EFI_BOOT_SERVICES *boot, EFI_HANDLE disk, char *model);
static void model_ata(EFI_DISK_INFO_PROTOCOL *info, char *model);
static void model_inquiry(EFI_DISK_INFO_PROTOCOL *info, char *model);
static void model_append(char *model, const uint8_t *field, size_t size);
static int model_same(const uint8_t *left, const uint8_t *right, size_t size);

/*
 * Writes the maker, the model and the revision of a disk; the text is empty
 * when the firmware does not tell them.
 */
void
zbl_uefi_disk_model(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE disk,
	char model[ZBL_OK_MODEL_SIZE])
{
	const uint8_t *path;
	size_t length;
	size_t last;
	int readable;

	/* Says nothing until the disk tells. */
	model[0] = '\0';

	/* The path's last node says whether the disk is an NVM Express one. */
	readable = model_path(boot, disk, &path, &length, &last);
	if (readable && length != 0U && path[last] == DEVICE_PATH_MESSAGING && path[last + 1U] == MESSAGING_NVME) {
		model_nvme(boot, path, last, model);
		return;
	}

	/* Every other disk is asked through DiskInfo. */
	model_disk_info(boot, disk, model);
}

/*
 * Reads a handle's device path: its length without the end node and where its
 * last node starts.  Returns 0 when it has none or it is broken.
 */
static int
model_path(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE handle,
	const uint8_t **bytes,
	size_t *length,
	size_t *last)
{
	const uint8_t *path;
	EFI_DEVICE_PATH_PROTOCOL *found;
	EFI_STATUS status;
	size_t offset;
	size_t node;

	/* Asks for the path. */
	found = 0;
	status = boot->HandleProtocol(handle, &EFI_DEVICE_PATH_PROTOCOL_GUID, (void **)&found);
	if (EFI_ERROR(status) || found == 0)
		return 0;

	/* Walks the nodes up to the first end node. */
	path = (const uint8_t *)found;
	offset = 0U;
	*last = 0U;
	while (offset + DEVICE_PATH_NODE_HEADER <= ZBL_UEFI_DEVICE_PATH_MAX_BYTES) {
		if (path[offset] == DEVICE_PATH_END)
			break;

		/* A node shorter than its header, or past the bound, breaks the path. */
		node = (size_t)path[offset + 2U] | ((size_t)path[offset + 3U] << 8);
		if (node < DEVICE_PATH_NODE_HEADER || node > ZBL_UEFI_DEVICE_PATH_MAX_BYTES - offset)
			return 0;
		*last = offset;
		offset += node;
	}

	/* A path with no end within the bound, or of several instances, is no disk's. */
	if (offset + DEVICE_PATH_NODE_HEADER > ZBL_UEFI_DEVICE_PATH_MAX_BYTES)
		return 0;
	if (path[offset + 1U] != DEVICE_PATH_END_ENTIRE)
		return 0;

	/* Succeeded: the path ends here. */
	*bytes = path;
	*length = offset;
	return 1;
}

/* Asks the controller of an NVM Express disk what it is. */
static void
model_nvme(
	EFI_BOOT_SERVICES *boot,
	const uint8_t *path,
	size_t controller_length,
	char *model)
{
	EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL *nvme;
	EFI_PHYSICAL_ADDRESS address;
	EFI_STATUS status;
	uint8_t *data;
	int answered;

	/* Without the controller there is nothing to ask. */
	nvme = model_nvme_controller(boot, path, controller_length);
	if (nvme == 0)
		return;

	/* The data goes to a page of its own. */
	address = 0U;
	status = boot->AllocatePages(AllocateAnyPages, EfiLoaderData, 1U, &address);
	if (EFI_ERROR(status))
		return;
	data = (uint8_t *)(uintptr_t)address;

	/* Takes the model and the firmware revision. */
	answered = model_nvme_identify(nvme, data);
	if (answered) {
		model_append(model, data + NVME_MODEL_OFFSET, NVME_MODEL_SIZE);
		model_append(model, data + NVME_REVISION_OFFSET, NVME_REVISION_SIZE);
	}

	/* Gives the page back. */
	(void)boot->FreePages(address, 1U);
}

/* Finds the pass-through of the controller at the start of a disk's path, or NULL. */
static EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL *
model_nvme_controller(
	EFI_BOOT_SERVICES *boot,
	const uint8_t *path,
	size_t controller_length)
{
	EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL *nvme;
	EFI_HANDLE *handles;
	const uint8_t *other;
	EFI_STATUS status;
	UINTN count;
	UINTN index;
	size_t length;
	size_t last;
	int readable;
	int same;

	/* Asks for every controller. */
	handles = 0;
	count = 0U;
	status = boot->LocateHandleBuffer(ByProtocol, &EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL_GUID, 0, &count, &handles);
	if (EFI_ERROR(status) || handles == 0)
		return 0;

	/* Takes the one whose path is the disk's up to its namespace. */
	nvme = 0;
	for (index = 0U; index < count; index++) {
		readable = model_path(boot, handles[index], &other, &length, &last);
		if (!readable || length != controller_length)
			continue;
		same = model_same(path, other, length);
		if (!same)
			continue;

		/* A handle that no longer answers leaves no controller. */
		status = boot->HandleProtocol(handles[index], &EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL_GUID, (void **)&nvme);
		if (EFI_ERROR(status))
			nvme = 0;
		break;
	}

	/* Releases the list of controllers. */
	(void)boot->FreePool(handles);
	return nvme;
}

/* Sends Identify Controller; returns whether the data holds the model and the revision. */
static int
model_nvme_identify(
	EFI_NVM_EXPRESS_PASS_THRU_PROTOCOL *nvme,
	uint8_t *data)
{
	EFI_NVM_EXPRESS_PASS_THRU_COMMAND_PACKET packet;
	EFI_NVM_EXPRESS_COMMAND command;
	EFI_NVM_EXPRESS_COMPLETION completion;
	EFI_STATUS status;
	unsigned index;

	/* Starts from an empty page. */
	for (index = 0U; index < NVME_DATA_SIZE; index++)
		data[index] = 0U;

	/* The command reads the controller's data; no other word of it is used. */
	command.Cdw0 = NVME_OPCODE_IDENTIFY;
	command.Flags = NVME_CDW10_VALID;
	command.Nsid = 0U;
	command.Cdw2 = 0U;
	command.Cdw3 = 0U;
	command.Cdw10 = NVME_IDENTIFY_CONTROLLER;
	command.Cdw11 = 0U;
	command.Cdw12 = 0U;
	command.Cdw13 = 0U;
	command.Cdw14 = 0U;
	command.Cdw15 = 0U;
	completion.DW0 = 0U;
	completion.DW1 = 0U;
	completion.DW2 = 0U;
	completion.DW3 = 0U;

	/* The packet waits for the answer on the admin queue. */
	packet.CommandTimeout = NVME_TIMEOUT;
	packet.TransferBuffer = data;
	packet.TransferLength = NVME_DATA_SIZE;
	packet.MetadataBuffer = 0;
	packet.MetadataLength = 0U;
	packet.QueueType = NVME_QUEUE_ADMIN;
	packet.NvmeCmd = &command;
	packet.NvmeCompletion = &completion;

	/* An error or an answer that stops before the revision tells nothing. */
	status = nvme->PassThru(nvme, NVME_CONTROLLER, &packet, 0);
	if (EFI_ERROR(status))
		return 0;
	if (packet.TransferLength < NVME_REVISION_OFFSET + NVME_REVISION_SIZE)
		return 0;

	/* Succeeded: the data holds the answer. */
	return 1;
}

/* Asks a disk through DiskInfo, in the words of the interface it is on. */
static void
model_disk_info(
	EFI_BOOT_SERVICES *boot,
	EFI_HANDLE disk,
	char *model)
{
	EFI_DISK_INFO_PROTOCOL *info;
	const uint8_t *interface;
	EFI_STATUS status;
	int ata;
	int scsi;
	int usb;
	int ufs;

	/* A disk without DiskInfo tells nothing. */
	info = 0;
	status = boot->HandleProtocol(disk, &EFI_DISK_INFO_PROTOCOL_GUID, (void **)&info);
	if (EFI_ERROR(status) || info == 0)
		return;

	/* IDE and AHCI answer ATA Identify. */
	interface = (const uint8_t *)&info->Interface;
	ata = model_same(interface, (const uint8_t *)&EFI_DISK_INFO_IDE_INTERFACE_GUID, sizeof(EFI_GUID));
	if (!ata)
		ata = model_same(interface, (const uint8_t *)&EFI_DISK_INFO_AHCI_INTERFACE_GUID, sizeof(EFI_GUID));
	if (ata) {
		model_ata(info, model);
		return;
	}

	/* USB, SCSI and UFS answer SCSI Inquiry. */
	usb = model_same(interface, (const uint8_t *)&EFI_DISK_INFO_USB_INTERFACE_GUID, sizeof(EFI_GUID));
	scsi = model_same(interface, (const uint8_t *)&EFI_DISK_INFO_SCSI_INTERFACE_GUID, sizeof(EFI_GUID));
	ufs = model_same(interface, (const uint8_t *)&EFI_DISK_INFO_UFS_INTERFACE_GUID, sizeof(EFI_GUID));
	if (usb || scsi || ufs)
		model_inquiry(info, model);
}

/* Takes the model and the revision of ATA Identify, whose letters are swapped in pairs. */
static void
model_ata(
	EFI_DISK_INFO_PROTOCOL *info,
	char *model)
{
	uint8_t data[INFO_SIZE];
	uint8_t model_field[ATA_MODEL_SIZE];
	uint8_t revision_field[ATA_REVISION_SIZE];
	EFI_STATUS status;
	UINT32 size;
	unsigned index;

	/* Starts from an empty answer. */
	for (index = 0U; index < INFO_SIZE; index++)
		data[index] = 0U;

	/* An answer that stops before the end of the model tells nothing. */
	size = INFO_SIZE;
	status = info->Identify(info, data, &size);
	if (EFI_ERROR(status) || size < ATA_MODEL_OFFSET + ATA_MODEL_SIZE)
		return;

	/* Puts the letters of each word back in order. */
	for (index = 0U; index < ATA_MODEL_SIZE; index++)
		model_field[index] = data[ATA_MODEL_OFFSET + (index ^ 1U)];

	/* The revision's letters too. */
	for (index = 0U; index < ATA_REVISION_SIZE; index++)
		revision_field[index] = data[ATA_REVISION_OFFSET + (index ^ 1U)];

	/* The model comes before the revision. */
	model_append(model, model_field, ATA_MODEL_SIZE);
	model_append(model, revision_field, ATA_REVISION_SIZE);
}

/* Takes the maker, the model and the revision of SCSI Inquiry. */
static void
model_inquiry(
	EFI_DISK_INFO_PROTOCOL *info,
	char *model)
{
	uint8_t data[INFO_SIZE];
	EFI_STATUS status;
	UINT32 size;
	unsigned index;

	/* Starts from an empty answer. */
	for (index = 0U; index < INFO_SIZE; index++)
		data[index] = 0U;

	/* An answer that stops before the end of the revision tells nothing. */
	size = INFO_SIZE;
	status = info->Inquiry(info, data, &size);
	if (EFI_ERROR(status) || size < INQUIRY_SIZE)
		return;

	/* The maker, the model and the revision follow each other. */
	model_append(model, data + INQUIRY_VENDOR_OFFSET, INQUIRY_VENDOR_SIZE);
	model_append(model, data + INQUIRY_PRODUCT_OFFSET, INQUIRY_PRODUCT_SIZE);
	model_append(model, data + INQUIRY_REVISION_OFFSET, INQUIRY_REVISION_SIZE);
}

/*
 * Appends one field to a model: without the spaces and zeros around it, other
 * unprintable bytes as question marks and runs of spaces as one, after a space
 * when the model holds a field already.
 */
static void
model_append(
	char *model,
	const uint8_t *field,
	size_t size)
{
	size_t first;
	size_t end;
	size_t length;
	size_t index;
	char byte;

	/* Drops the spaces and zeros before and after. */
	first = 0U;
	while (first < size && (field[first] == ' ' || field[first] == 0U))
		first++;
	end = size;
	while (end > first && (field[end - 1U] == ' ' || field[end - 1U] == 0U))
		end--;

	/* An empty field adds nothing. */
	if (first == end)
		return;

	/* Finds the end of the model and parts the field from the one before. */
	length = 0U;
	while (model[length] != '\0')
		length++;
	if (length != 0U && length < ZBL_OK_MODEL_SIZE - 1U) {
		model[length] = ' ';
		length++;
	}

	/* Copies the letters as far as the room goes. */
	for (index = first; index < end && length < ZBL_OK_MODEL_SIZE - 1U; index++) {
		byte = (char)field[index];
		if (field[index] < 0x20U || field[index] > 0x7eU)
			byte = '?';

		/* Runs of spaces are one space. */
		if (byte == ' ' && length != 0U && model[length - 1U] == ' ')
			continue;
		model[length] = byte;
		length++;
	}

	/* Ends the text. */
	model[length] = '\0';
}

/* Reports whether two runs of bytes are the same. */
static int
model_same(
	const uint8_t *left,
	const uint8_t *right,
	size_t size)
{
	size_t index;

	/* One byte that differs tells them apart. */
	for (index = 0U; index < size; index++) {
		if (left[index] != right[index])
			return 0;
	}

	/* They are the same. */
	return 1;
}
