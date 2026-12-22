/** @file
  USB storage device: exposes BlockIo media and SCSI units as the LUNs of
  one target over BOT or UAS on an EFI_USBFN_IO_PROTOCOL controller. The
  caller picks controller and media, then calls Poll in a loop at
  TPL_APPLICATION.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef USB_STORAGE_DEVICE_H_
#define USB_STORAGE_DEVICE_H_

#include <Protocol/BlockIo.h>
#include <Protocol/UsbFunctionIo.h>

#define USB_STORAGE_DEVICE_PROTOCOL_GUID \
  { 0xa6668fd2, 0x94ce, 0x4d87, { 0x9b, 0x93, 0x01, 0x1d, 0x82, 0x8e, 0xfe, 0xc7 } }

#define USB_STORAGE_DEVICE_PROTOCOL_REVISION  0x00030000

typedef struct _USB_STORAGE_DEVICE_PROTOCOL USB_STORAGE_DEVICE_PROTOCOL;

//
// Flags. Per medium: READ_ONLY, SCSI_PASS_THRU, WHOLE_DEVICE. For Start:
// NO_UAS.
//
#define USB_STORAGE_DEVICE_READ_ONLY       BIT0  // report the medium write protected, refuse what changes it
#define USB_STORAGE_DEVICE_NO_UAS          BIT1  // offer Bulk-Only Transport only
#define USB_STORAGE_DEVICE_SCSI_PASS_THRU  BIT2  // pass the SCSI commands the device need not emulate to the unit (UFS)
#define USB_STORAGE_DEVICE_WHOLE_DEVICE    BIT3  // Handle has EFI_EXT_SCSI_PASS_THRU_PROTOCOL: each of its logical
                                                 // units (well-known ones too) is a LUN, SCSI commands pass through

#define USB_STORAGE_DEVICE_MAX_LUNS  16          // Bulk-Only Transport: 4-bit LUN

//
// What to expose: one medium (BlockIo) as one LUN, or with
// USB_STORAGE_DEVICE_WHOLE_DEVICE every unit of the controller, media
// read / written through BlockIo and everything else passed to the unit.
//
typedef struct {
  EFI_HANDLE    Handle;
  UINT32        Flags;                    // USB_STORAGE_DEVICE_READ_ONLY | _SCSI_PASS_THRU | _WHOLE_DEVICE
} USB_STORAGE_DEVICE_MEDIUM;

typedef enum {
  UsbStorageTransportNone,                      // not configured
  UsbStorageTransportBot,                       // Bulk-Only Transport
  UsbStorageTransportUas                        // USB Attached SCSI
} USB_STORAGE_TRANSPORT;

typedef struct {
  BOOLEAN                  Attached;      // bus reset seen since the last detach
  BOOLEAN                  Ejected;       // host sent START STOP UNIT (eject) to a LUN
  USB_STORAGE_TRANSPORT    Transport;     // a command arrived over it since the last reset
  EFI_USB_BUS_SPEED        Speed;
  UINT64                   BytesRead;     // medium -> host
  UINT64                   BytesWritten;  // host -> medium
  UINT32                   Commands;
  UINT32                   Errors;        // commands that failed (CHECK CONDITION / phase error)
} USB_STORAGE_DEVICE_STATUS;

/**
  Start the device: take the media, claim the controller, connect to the
  host.

  The media's EFI_BLOCK_IO_PROTOCOL is opened BY_DRIVER | EXCLUSIVE: its
  consumers (DiskIo, partitions, file systems: the host may rewrite the
  media under them) are stopped, its producer stays. Stop closes it and
  reconnects the handles.

  @param[in] This          Protocol instance.
  @param[in] UsbFnIo       Controller to run on (StartController is called).
  @param[in] MediumCount   Entries in Media.
  @param[in] Media         What to expose, in LUN order.
  @param[in] Flags         USB_STORAGE_DEVICE_NO_UAS.
  @param[in] SerialNumber  USB serial number string (12+ hex digits per the
                           BOT spec), NULL for a fixed one.

  @retval EFI_SUCCESS            Connected (the host may not be there yet).
  @retval EFI_ALREADY_STARTED    Already running.
  @retval EFI_NO_MEDIA           A medium is not present.
  @retval EFI_ACCESS_DENIED      A medium is held by another exclusive user.
  @retval EFI_BUFFER_TOO_SMALL   More than USB_STORAGE_DEVICE_MAX_LUNS LUNs.
  @retval others                 From the controller.
**/
typedef
EFI_STATUS
(EFIAPI *USB_STORAGE_DEVICE_START)(
  IN USB_STORAGE_DEVICE_PROTOCOL  *This,
  IN EFI_USBFN_IO_PROTOCOL            *UsbFnIo,
  IN UINTN                            MediumCount,
  IN CONST USB_STORAGE_DEVICE_MEDIUM  *Media,
  IN UINT32                           Flags,
  IN CONST CHAR16                     *SerialNumber OPTIONAL
  );

/**
  Serve the host: USB events, then at most one SCSI command (which may
  move many megabytes). Returns quickly when the host is idle.

  @param[in]  This    Protocol instance.
  @param[out] Status  Counters and link state, optional.

  @retval EFI_SUCCESS      Done for now, call again.
  @retval EFI_NOT_STARTED  Start was not called.
**/
typedef
EFI_STATUS
(EFIAPI *USB_STORAGE_DEVICE_POLL)(
  IN  USB_STORAGE_DEVICE_PROTOCOL  *This,
  OUT USB_STORAGE_DEVICE_STATUS    *Status OPTIONAL
  );

/**
  Disconnect from the host, flush the media, release the controller and
  the media (their consumers are reconnected).
**/
typedef
EFI_STATUS
(EFIAPI *USB_STORAGE_DEVICE_STOP)(
  IN USB_STORAGE_DEVICE_PROTOCOL  *This
  );

struct _USB_STORAGE_DEVICE_PROTOCOL {
  UINT32                      Revision;
  USB_STORAGE_DEVICE_START    Start;
  USB_STORAGE_DEVICE_POLL     Poll;
  USB_STORAGE_DEVICE_STOP     Stop;
};

extern EFI_GUID  gUsbStorageDeviceProtocolGuid;

#endif // USB_STORAGE_DEVICE_H_
