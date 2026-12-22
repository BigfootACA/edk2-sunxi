/** @file
  Interface between a SoC DWC3 glue driver and the generic core
  (Drivers/DwUsb3Dxe). The glue brings the controller up and reports its
  role; the core does the IP initialisation and runs host or device.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef DW_USB3_DEVICE_H_
#define DW_USB3_DEVICE_H_

#define DW_USB3_DEVICE_PROTOCOL_GUID \
  { 0x250108de, 0x6371, 0x450f, { 0xb9, 0x80, 0xfe, 0x85, 0x12, 0xc9, 0xd7, 0x3c } }

typedef struct _DW_USB3_DEVICE_PROTOCOL DW_USB3_DEVICE_PROTOCOL;

typedef enum {
  DwUsb3ModeHost,
  DwUsb3ModeDevice,
  DwUsb3ModeOtg                   // dual role: GetRole decides
} DW_USB3_MODE;

typedef enum {
  DwUsb3RoleNone,                 // nothing attached (or not known)
  DwUsb3RoleHost,
  DwUsb3RoleDevice
} DW_USB3_ROLE;

//
// Integration quirks the core driver must honour (mirrors the Linux
// "snps,*" device tree properties).
//
#define DW_USB3_QUIRK_DIS_U2_SUSPHY       BIT0
#define DW_USB3_QUIRK_DIS_U3_SUSPHY       BIT1
#define DW_USB3_QUIRK_DIS_ENBLSLPM        BIT2
#define DW_USB3_QUIRK_DIS_U2_FREECLK      BIT3
#define DW_USB3_QUIRK_USB2_ONLY           BIT4
#define DW_USB3_QUIRK_UTMI_WIDE           BIT5    // 16-bit UTMI+ ("phy_type" = "utmi_wide")
#define DW_USB3_QUIRK_NO_PIPE_CLOCK       BIT6    // USB 3 PHY did not come up: no PIPE clock
#define DW_USB3_QUIRK_NO_USB_DEVICE       BIT7    // not the USB_DEVICE_PROTOCOL port of the platform (EFI_USBFN_IO_PROTOCOL still is)

/**
  Optional SoC hook invoked by the core driver around the core soft reset,
  e.g. to re-initialise a PHY that loses state or to set link registers
  the reset clears.

  @param[in] This    Protocol instance.
  @param[in] Phase   0 = before core soft reset, 1 = after.
**/
typedef
EFI_STATUS
(EFIAPI *DW_USB3_PLATFORM_HOOK)(
  IN DW_USB3_DEVICE_PROTOCOL  *This,
  IN UINTN                    Phase
  );

/**
  Current data role of a dual-role port (Mode == DwUsb3ModeOtg), e.g. from
  a Type-C port controller. Polled by the core driver, which restarts the
  controller (PlatformHook phase 0 included) whenever Generation changes,
  e.g. on a new attach with another plug orientation.
**/
typedef
EFI_STATUS
(EFIAPI *DW_USB3_GET_ROLE)(
  IN  DW_USB3_DEVICE_PROTOCOL  *This,
  OUT DW_USB3_ROLE             *Role,
  OUT UINT32                   *Generation
  );

struct _DW_USB3_DEVICE_PROTOCOL {
  UINT32                   Revision;      // DW_USB3_DEVICE_PROTOCOL_REVISION
  EFI_PHYSICAL_ADDRESS     BaseAddress;   // start of the xHCI/DWC3 window
  UINTN                    Size;
  DW_USB3_MODE             Mode;
  UINT64                   Quirks;        // DW_USB3_QUIRK_*
  DW_USB3_PLATFORM_HOOK    PlatformHook;  // optional
  DW_USB3_GET_ROLE         GetRole;       // required for DwUsb3ModeOtg
  DW_USB3_ROLE             DefaultRole;   // OTG: role while GetRole says none
};

#define DW_USB3_DEVICE_PROTOCOL_REVISION  0x00020000

extern EFI_GUID  gDwUsb3DeviceProtocolGuid;

#endif // DW_USB3_DEVICE_H_
