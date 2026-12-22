/** @file
  Synopsys DesignWare USB3 DRD core driver, for every DW_USB3_DEVICE_PROTOCOL
  a glue driver installs. Host role registers the xHCI window for XhciDxe;
  device role serves DwUsb3Gadget.c and DwUsb3UsbFn.c. A dual-role
  controller follows the glue's GetRole. Initialisation after Linux dwc3
  core.c.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/UefiLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/NonDiscoverableDevice.h>

#include "DwUsb3Dxe.h"

#define POLL_PERIOD       EFI_TIMER_PERIOD_MILLISECONDS (5)
#define GADGET_POLL_PERIOD  EFI_TIMER_PERIOD_MILLISECONDS (1)
#define ROLE_POLL_TICKS   40                  // 200 ms

STATIC CONST CHAR8 *CONST  mRoleNames[] = { "none", "host", "device" };

STATIC
BOOLEAN
WaitClear (
  IN UINTN   Reg,
  IN UINT32  Mask,
  IN UINTN   TimeoutUs
  )
{
  while ((MmioRead32 (Reg) & Mask) != 0) {
    if (TimeoutUs-- == 0) {
      return FALSE;
    }

    MicroSecondDelay (1);
  }

  return TRUE;
}

/**
  Core soft reset, PHY interface set-up and port capability for Role.
**/
EFI_STATUS
DwUsb3CoreInit (
  IN DW_USB3       *Dwc,
  IN DW_USB3_ROLE  Role
  )
{
  UINTN   Base;
  UINT32  Id;
  UINT32  Reg;
  UINT64  Quirks;

  Base   = Dwc->Base;
  Quirks = Dwc->Usb3->Quirks;
  if ((Quirks & DW_USB3_QUIRK_NO_PIPE_CLOCK) != 0) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: 0x%lx: no USB 3 PHY clock, the core cannot leave reset\n", (UINT64)Base));
    return EFI_NOT_READY;
  }

  Id     = MmioRead32 (Base + DWC3_GSNPSID);
  if (((Id & 0xFFFF0000) != 0x55330000) && ((Id & 0xFFFF0000) != 0x33310000) && ((Id & 0xFFFF0000) != 0x33320000)) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: 0x%lx: not a DWC3 (GSNPSID 0x%08x)\n", (UINT64)Base, Id));
    return EFI_DEVICE_ERROR;
  }

  if (Dwc->Usb3->PlatformHook != NULL) {
    Dwc->Usb3->PlatformHook (Dwc->Usb3, 0);
  }

  //
  // Core soft reset (Linux dwc3_core_soft_reset, which runs it on the first
  // init whatever the role). DCTL.CSFTRST only clears with the PHY clocks
  // running: skipped without a USB 3 PHY.
  //
  if ((Quirks & DW_USB3_QUIRK_USB2_ONLY) == 0) {
    MmioOr32 (Base + DWC3_DCTL, DCTL_CSFTRST);
    if (!WaitClear (Base + DWC3_DCTL, DCTL_CSFTRST, 100 * 1000)) {
      DEBUG ((DEBUG_ERROR, "DwUsb3: 0x%lx: core soft reset timeout\n", (UINT64)Base));
      return EFI_TIMEOUT;
    }

    MicroSecondDelay (20 * 1000);
  }

  if (Dwc->Usb3->PlatformHook != NULL) {
    Dwc->Usb3->PlatformHook (Dwc->Usb3, 1);
  }

  //
  // dwc3_phy_setup: PHY suspend allowed unless the quirks say otherwise,
  // UTMI+ width and turnaround.
  //
  Reg = MmioRead32 (Base + DWC3_GUSB3PIPECTL) | USB3PIPECTL_SUSPHY;
  if ((Quirks & DW_USB3_QUIRK_DIS_U3_SUSPHY) != 0) {
    Reg &= ~USB3PIPECTL_SUSPHY;
  }

  MmioWrite32 (Base + DWC3_GUSB3PIPECTL, Reg);

  Reg  = MmioRead32 (Base + DWC3_GUSB2PHYCFG) | USB2PHYCFG_SUSPHY;
  Reg &= ~(USB2PHYCFG_PHYIF | USB2PHYCFG_TRDTIM_MASK);
  Reg |= ((Quirks & DW_USB3_QUIRK_UTMI_WIDE) != 0) ? (USB2PHYCFG_PHYIF | USB2PHYCFG_TRDTIM_16BIT) : USB2PHYCFG_TRDTIM_8BIT;
  if ((Quirks & DW_USB3_QUIRK_DIS_U2_SUSPHY) != 0) {
    Reg &= ~USB2PHYCFG_SUSPHY;
  }

  if ((Quirks & DW_USB3_QUIRK_DIS_ENBLSLPM) != 0) {
    Reg &= ~USB2PHYCFG_ENBLSLPM;
  }

  if ((Quirks & DW_USB3_QUIRK_DIS_U2_FREECLK) != 0) {
    Reg &= ~USB2PHYCFG_U2_FREECLK;
  }

  MmioWrite32 (Base + DWC3_GUSB2PHYCFG, Reg);

  Reg  = MmioRead32 (Base + DWC3_GCTL) & ~(GCTL_SCALEDOWN_MASK | GCTL_DISSCRAMBLE | GCTL_PRTCAPDIR_MASK);
  Reg |= (Role == DwUsb3RoleDevice) ? GCTL_PRTCAP_DEVICE : GCTL_PRTCAP_HOST;
  MmioWrite32 (Base + DWC3_GCTL, Reg);
  return EFI_SUCCESS;
}

//
// Host role: the xHCI window as a non-discoverable XHCI device.
//
STATIC
EFI_STATUS
HostStart (
  IN DW_USB3  *Dwc
  )
{
  EFI_STATUS  Status;
  UINTN       UsbCmd;

  //
  // Probe the host reset first: it completes only with the PHY clocks
  // running, and a failed start leaves XhciDxe asserting in its error path.
  // A core stuck in HCRST reads all zero afterwards.
  //
  UsbCmd = Dwc->Base + MmioRead8 (Dwc->Base) + XHCI_USBCMD_OFFSET;   // CAPLENGTH + USBCMD
  MmioWrite32 (UsbCmd, XHCI_USBCMD_HCRST);
  if (!WaitClear (UsbCmd, XHCI_USBCMD_HCRST, 1000 * 1000)) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: 0x%lx: xHCI reset does not complete (PHY clocks?)\n", (UINT64)Dwc->Base));
    return EFI_DEVICE_ERROR;
  }

  Status = RegisterNonDiscoverableMmioDevice (
             NonDiscoverableDeviceTypeXhci,
             NonDiscoverableDeviceDmaTypeNonCoherent,
             NULL,
             &Dwc->XhciHandle,
             1,
             Dwc->Base,
             (UINTN)SIZE_32KB                      // xHCI registers; DWC3 globals stay ours
             );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: 0x%lx: xHCI registration: %r\n", (UINT64)Dwc->Base, Status));
  }

  return Status;
}

STATIC
VOID
HostStop (
  IN DW_USB3  *Dwc
  )
{
  NON_DISCOVERABLE_DEVICE   *Device;
  EFI_DEVICE_PATH_PROTOCOL  *DevicePath;
  EFI_STATUS                Status;

  if (Dwc->XhciHandle == NULL) {
    return;
  }

  gBS->DisconnectController (Dwc->XhciHandle, NULL, NULL);
  Status = gBS->HandleProtocol (Dwc->XhciHandle, &gEdkiiNonDiscoverableDeviceProtocolGuid, (VOID **)&Device);
  if (!EFI_ERROR (Status)) {
    Status = gBS->HandleProtocol (Dwc->XhciHandle, &gEfiDevicePathProtocolGuid, (VOID **)&DevicePath);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->UninstallMultipleProtocolInterfaces (
                    Dwc->XhciHandle,
                    &gEdkiiNonDiscoverableDeviceProtocolGuid,
                    Device,
                    &gEfiDevicePathProtocolGuid,
                    DevicePath,
                    NULL
                    );
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: 0x%lx: xHCI removal: %r\n", (UINT64)Dwc->Base, Status));
    return;
  }

  Dwc->XhciHandle = NULL;
}

/**
  Leave the current role and run Role.
**/
STATIC
VOID
SwitchRole (
  IN DW_USB3       *Dwc,
  IN DW_USB3_ROLE  Role,
  IN BOOLEAN       Connect
  )
{
  EFI_STATUS  Status;

  if (Dwc->Role == DwUsb3RoleHost) {
    HostStop (Dwc);
  } else if (Dwc->Role == DwUsb3RoleDevice) {
    DwUsb3GadgetStop (Dwc);
  }

  Dwc->Role = DwUsb3RoleNone;
  Status    = DwUsb3CoreInit (Dwc, Role);
  if (!EFI_ERROR (Status)) {
    if (Role == DwUsb3RoleHost) {
      Status = HostStart (Dwc);
      if (!EFI_ERROR (Status) && Connect) {
        gBS->ConnectController (Dwc->XhciHandle, NULL, NULL, TRUE);
      }
    } else {
      Status = DwUsb3GadgetInit (Dwc);
      if (!EFI_ERROR (Status) && Dwc->GadgetStarted) {
        Status = DwUsb3GadgetStart (Dwc);
      }
    }
  }

  if (!EFI_ERROR (Status)) {
    Dwc->Role       = Role;
    Dwc->FailedRole = DwUsb3RoleNone;
  } else {
    Dwc->FailedRole = Role;               // not retried until the wanted role changes
  }

  DEBUG ((DEBUG_INFO, "DwUsb3: 0x%lx: %a: %r\n", (UINT64)Dwc->Base, mRoleNames[Role], Status));
}

EFI_STATUS
DwUsb3RestartDevice (
  IN DW_USB3  *Dwc
  )
{
  SwitchRole (Dwc, DwUsb3RoleDevice, TRUE);
  return (Dwc->Role == DwUsb3RoleDevice) ? EFI_SUCCESS : EFI_DEVICE_ERROR;
}

/**
  Role the controller should be in now.
**/
STATIC
DW_USB3_ROLE
WantedRole (
  IN DW_USB3  *Dwc
  )
{
  DW_USB3_ROLE  Role;
  UINT32        Generation;

  switch (Dwc->Usb3->Mode) {
    case DwUsb3ModeHost:
      return DwUsb3RoleHost;
    case DwUsb3ModeDevice:
      return DwUsb3RoleDevice;
    default:
      break;
  }

  if ((Dwc->Usb3->GetRole == NULL) || EFI_ERROR (Dwc->Usb3->GetRole (Dwc->Usb3, &Role, &Generation))) {
    Role       = DwUsb3RoleNone;
    Generation = Dwc->Generation;
  }

  Dwc->NewGeneration = Generation;
  if (Role == DwUsb3RoleNone) {
    //
    // Nothing attached: stay where we are once running, else the default.
    //
    return (Dwc->Role != DwUsb3RoleNone) ? Dwc->Role : Dwc->Usb3->DefaultRole;
  }

  return Role;
}

STATIC
VOID
EFIAPI
Poll (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  DW_USB3       *Dwc;
  DW_USB3_ROLE  Role;

  Dwc = Context;
  if (Dwc->InPoll) {
    return;
  }

  Dwc->InPoll = TRUE;
  if ((Dwc->Role == DwUsb3RoleDevice) && Dwc->Overflow) {
    DEBUG ((DEBUG_ERROR, "DwUsb3: 0x%lx: event buffer overflow, restarting the device role\n", (UINT64)Dwc->Base));
    SwitchRole (Dwc, DwUsb3RoleDevice, TRUE);
  }

  if (++Dwc->PollTicks >= ROLE_POLL_TICKS) {
    Dwc->PollTicks = 0;
    Role           = WantedRole (Dwc);
    if (Dwc->NewGeneration != Dwc->Generation) {
      //
      // New attach / detach (e.g. plug orientation): restart, failed role
      // included.
      //
      Dwc->Generation = Dwc->NewGeneration;
      SwitchRole (Dwc, Role, TRUE);
    } else if ((Role != Dwc->Role) && (Role != Dwc->FailedRole)) {
      SwitchRole (Dwc, Role, TRUE);
    } else if (Role == Dwc->Role) {
      Dwc->FailedRole = DwUsb3RoleNone;
    }
  }

  Dwc->InPoll = FALSE;

  //
  // Not under InPoll: GadgetTimer must keep draining the event buffer while
  // the client takes the data.
  //
  if (Dwc->Role == DwUsb3RoleDevice) {
    DwUsb3GadgetPoll (Dwc);
  }
}

/**
  Device role event buffer, drained at TPL_NOTIFY: a client (Fastboot)
  handles received data in TPL_CALLBACK notify functions that can run for
  long, the event buffer must not wait for them (the data does: Poll hands
  it over at TPL_CALLBACK, the OUT ring NAKs meanwhile). Not while the role poll runs (it may be
  tearing the role down).
**/
STATIC
VOID
EFIAPI
GadgetTimer (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  DW_USB3  *Dwc;

  Dwc = Context;
  if (!Dwc->InPoll && (Dwc->Role == DwUsb3RoleDevice)) {
    DwUsb3GadgetDrain (Dwc);
  }
}

STATIC
VOID
StartController (
  IN DW_USB3_DEVICE_PROTOCOL  *Usb3
  )
{
  DW_USB3     *Dwc;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  Dwc = AllocateZeroPool (sizeof (*Dwc));
  if (Dwc == NULL) {
    return;
  }

  Dwc->Signature = DW_USB3_SIGNATURE;
  Dwc->Usb3      = Usb3;
  Dwc->Base      = (UINTN)Usb3->BaseAddress;
  DEBUG ((DEBUG_INFO, "DwUsb3: 0x%lx: GSNPSID 0x%08x, mode %u\n", (UINT64)Dwc->Base,
    MmioRead32 (Dwc->Base + DWC3_GSNPSID), Usb3->Mode));

  //
  // First role without waiting: the Type-C port controller may not have
  // seen a partner yet, then the default applies until it has.
  //
  SwitchRole (Dwc, WantedRole (Dwc), FALSE);
  Dwc->Generation = Dwc->NewGeneration;

  //
  // The first peripheral-capable controller serves USB_DEVICE_PROTOCOL
  // (one instance: the protocol has no "This"). Every peripheral-capable
  // controller serves EFI_USBFN_IO_PROTOCOL, on the same handle as
  // USB_DEVICE_PROTOCOL where there is one; the first client to start
  // owns the controller.
  //
  Handle = NULL;
  if ((Usb3->Mode != DwUsb3ModeHost) && ((Usb3->Quirks & DW_USB3_QUIRK_NO_USB_DEVICE) == 0) && (mDwUsb3Gadget == NULL)) {
    mDwUsb3Gadget = Dwc;
    Status        = gBS->InstallMultipleProtocolInterfaces (&Handle, &gUsbDeviceProtocolGuid, &mDwUsb3UsbDevice, NULL);
    ASSERT_EFI_ERROR (Status);
  }

  if (Usb3->Mode != DwUsb3ModeHost) {
    Status = DwUsb3FnInstall (Dwc, &Handle);
    DEBUG ((DEBUG_INFO, "DwUsb3: 0x%lx: EFI_USBFN_IO_PROTOCOL: %r\n", (UINT64)Dwc->Base, Status));
  }

  if ((Usb3->Mode == DwUsb3ModeOtg) || (Usb3->Mode == DwUsb3ModeDevice)) {
    Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, Poll, Dwc, &Dwc->PollEvent);
    if (!EFI_ERROR (Status)) {
      gBS->SetTimer (Dwc->PollEvent, TimerPeriodic, POLL_PERIOD);
    }

    Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_NOTIFY, GadgetTimer, Dwc, &Dwc->GadgetEvent);
    if (!EFI_ERROR (Status)) {
      gBS->SetTimer (Dwc->GadgetEvent, TimerPeriodic, GADGET_POLL_PERIOD);
    }
  }
}

STATIC
VOID
EFIAPI
OnDwUsb3Device (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_HANDLE               Handle;
  UINTN                    Size;
  DW_USB3_DEVICE_PROTOCOL  *Usb3;

  for ( ; ;) {
    Size = sizeof (Handle);
    if (EFI_ERROR (gBS->LocateHandle (ByRegisterNotify, NULL, *(VOID **)Context, &Size, &Handle))) {
      return;
    }

    if (!EFI_ERROR (gBS->HandleProtocol (Handle, &gDwUsb3DeviceProtocolGuid, (VOID **)&Usb3)) &&
        (Usb3->Revision >= DW_USB3_DEVICE_PROTOCOL_REVISION))
    {
      StartController (Usb3);
    }
  }
}

STATIC VOID  *mRegistration;

EFI_STATUS
EFIAPI
DwUsb3DxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_EVENT  Event;

  //
  // A plain DXE driver (no driver binding): USB_DEVICE_PROTOCOL must exist
  // during dispatch for the Fastboot transport driver.
  //
  Event = EfiCreateProtocolNotifyEvent (&gDwUsb3DeviceProtocolGuid, TPL_CALLBACK, OnDwUsb3Device, &mRegistration, &mRegistration);
  return (Event != NULL) ? EFI_SUCCESS : EFI_OUT_OF_RESOURCES;
}
