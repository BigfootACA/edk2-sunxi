/** @file
  sun60i DWC3 glue: powers the controller from its device tree resources
  and installs DW_USB3_DEVICE_PROTOCOL. The role comes from the Type-C
  port at the end of its OF graph; "aw,inv-sync-hdr-quirk" is reapplied
  after each core soft reset. From the vendor dwc3-sunxi-plat.c.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/DwUsb3Device.h>
#include <Protocol/TypeCPort.h>

#define DWC3_LLUCTL               0xD024        // from the xHCI base
#define   LLUCTL_FORCE_GEN1       BIT10
#define   LLUCTL_INV_SYNC_HDR     BIT30

typedef struct {
  DW_USB3_DEVICE_PROTOCOL    Usb3;
  CONST VOID                 *Fdt;
  CHAR8                      Path[96];
  UINT32                     RoleEndpoint;      // TYPEC_PORT_PROTOCOL key, 0: none
  BOOLEAN                    InvSyncHdr;
  BOOLEAN                    ForceGen1;
  TYPEC_ORIENTATION          Orientation;       // last reported by the Type-C port
} SUN60I_USB3;

#define USB3_FROM_PROTOCOL(a)  BASE_CR (a, SUN60I_USB3, Usb3)

STATIC
EFI_STATUS
EFIAPI
GluePlatformHook (
  IN DW_USB3_DEVICE_PROTOCOL  *This,
  IN UINTN                    Phase
  )
{
  SUN60I_USB3  *Usb3;

  Usb3 = USB3_FROM_PROTOCOL (This);
  if (Phase == 0) {
    //
    // USB 3 lanes follow the plug: the PHY is reconfigured (and restarted)
    // before the core reset.
    //
    FdtDevicePhySetMode (
      Usb3->Fdt,
      FdtPathOffset (Usb3->Fdt, Usb3->Path),
      "usb3-phy",
      (Usb3->Orientation == TypeCOrientationReverse) ? FDT_PHY_MODE_TYPEC_REVERSE : 0
      );
  }

  if (Phase == 1) {
    MmioOr32 (
      (UINTN)This->BaseAddress + DWC3_LLUCTL,
      (Usb3->InvSyncHdr ? LLUCTL_INV_SYNC_HDR : 0) | (Usb3->ForceGen1 ? LLUCTL_FORCE_GEN1 : 0)
      );
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
GlueGetRole (
  IN  DW_USB3_DEVICE_PROTOCOL  *This,
  OUT DW_USB3_ROLE             *Role,
  OUT UINT32                   *Generation
  )
{
  SUN60I_USB3          *Usb3;
  TYPEC_PORT_PROTOCOL  *Port;
  TYPEC_PORT_STATE     State;

  Usb3        = USB3_FROM_PROTOCOL (This);
  *Role       = DwUsb3RoleNone;
  *Generation = 0;
  if (Usb3->RoleEndpoint == 0) {
    return EFI_UNSUPPORTED;
  }

  Port = FdtDeviceFindProvider (Usb3->Fdt, &gTypeCPortProtocolGuid, Usb3->RoleEndpoint);
  if ((Port == NULL) || EFI_ERROR (Port->GetState (Port, &State))) {
    return EFI_NOT_READY;
  }

  *Role = (State.Role == TypeCRoleHost) ? DwUsb3RoleHost :
          (State.Role == TypeCRoleDevice) ? DwUsb3RoleDevice : DwUsb3RoleNone;
  *Generation       = State.Generation;
  Usb3->Orientation = State.Orientation;
  return EFI_SUCCESS;
}

/**
  "remote-endpoint" of the first endpoint of the node's "port" (or
  ports/port@0).
**/
STATIC
UINT32
RemoteEndpoint (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  INT32       Port;
  INT32       Endpoint;
  CONST VOID  *Prop;
  INT32       Len;

  Port = FdtSubnodeOffset (Fdt, Node, "port");
  if (Port < 0) {
    Port = FdtSubnodeOffset (Fdt, Node, "ports");
    Port = (Port >= 0) ? FdtFirstSubnode (Fdt, Port) : Port;
  }

  for (Endpoint = (Port >= 0) ? FdtFirstSubnode (Fdt, Port) : -1; Endpoint >= 0; Endpoint = FdtNextSubnode (Fdt, Endpoint)) {
    Prop = FdtGetProp (Fdt, Endpoint, "remote-endpoint", &Len);
    if ((Prop != NULL) && (Len == sizeof (UINT32))) {
      return Fdt32ToCpu (*(CONST UINT32 *)Prop);
    }
  }

  return 0;
}

STATIC
BOOLEAN
StringIs (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Property,
  IN CONST CHAR8  *Value
  )
{
  CONST CHAR8  *Prop;

  Prop = FdtGetProp (Fdt, Node, Property, NULL);
  return (Prop != NULL) && (AsciiStrCmp (Prop, Value) == 0);
}

STATIC
VOID
EFIAPI
Usb3Ready (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUN60I_USB3  *Usb3;
  INT32        Glue;
  UINT64       Base;
  UINT64       Size;
  EFI_HANDLE   Handle;
  EFI_STATUS   Status;

  Glue = FdtParentOffset (Fdt, Node);
  if (EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, &Size))) {
    return;
  }

  Usb3 = AllocateZeroPool (sizeof (*Usb3));
  if (Usb3 == NULL) {
    return;
  }

  Usb3->Fdt = Fdt;
  FdtGetPath ((VOID *)Fdt, Node, Usb3->Path, sizeof (Usb3->Path));

  Status = FdtDeviceEnable (Fdt, Node);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: power up: %r\n", __func__, Usb3->Path, Status));
    FreePool (Usb3);
    return;
  }

  //
  // USB 2.0 PHY first, then the USB 3 one (Linux dwc3_phy_init order): the
  // SerDes sub-system releases the USB 2.0 PHY's power-on reset
  // (USB3P1_USB2P0_PHY_RSTN) when the USB 3 PHY starts, and the USB 2.0 PHY
  // needs its configuration (SIDDQ, ...) in place before that.
  //
  Status = FdtDevicePhyPower (Fdt, Node, "usb2-phy", TRUE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: USB 2.0 PHY: %r\n", __func__, Usb3->Path, Status));
    FreePool (Usb3);
    return;
  }

  //
  // Without the USB 3 PHY the SerDes driver feeds the controller a PIPE
  // clock from the CCU: USB 2.0 only.
  //
  if (EFI_ERROR (FdtDevicePhyPower (Fdt, Node, "usb3-phy", TRUE))) {
    DEBUG ((DEBUG_WARN, "%a: %a: USB 3 PHY not running: USB 2.0 only\n", __func__, Usb3->Path));
    Usb3->Usb3.Quirks |= DW_USB3_QUIRK_USB2_ONLY;
  }

  Usb3->InvSyncHdr = FdtGetProp (Fdt, Glue, "aw,inv-sync-hdr-quirk", NULL) != NULL;
  Usb3->ForceGen1  = FdtGetProp (Fdt, Glue, "aw,hcgen2-phygen1-quirk", NULL) != NULL;

  Usb3->Usb3.Revision     = DW_USB3_DEVICE_PROTOCOL_REVISION;
  Usb3->Usb3.BaseAddress  = Base;
  Usb3->Usb3.Size         = (UINTN)Size;
  Usb3->Usb3.PlatformHook = GluePlatformHook;
  Usb3->Usb3.GetRole      = GlueGetRole;
  if (StringIs (Fdt, Node, "dr_mode", "host")) {
    Usb3->Usb3.Mode = DwUsb3ModeHost;
  } else if (StringIs (Fdt, Node, "dr_mode", "peripheral")) {
    Usb3->Usb3.Mode = DwUsb3ModeDevice;
  } else {
    Usb3->Usb3.Mode = DwUsb3ModeOtg;
  }

  Usb3->Usb3.DefaultRole = StringIs (Fdt, Node, "role-switch-default-mode", "peripheral") ? DwUsb3RoleDevice : DwUsb3RoleHost;
  if (FdtGetProp (Fdt, Node, "snps,dis_u2_susphy_quirk", NULL) != NULL) {
    Usb3->Usb3.Quirks |= DW_USB3_QUIRK_DIS_U2_SUSPHY;
  }

  if (FdtGetProp (Fdt, Node, "snps,dis_u3_susphy_quirk", NULL) != NULL) {
    Usb3->Usb3.Quirks |= DW_USB3_QUIRK_DIS_U3_SUSPHY;
  }

  if (FdtGetProp (Fdt, Node, "snps,dis_enblslpm_quirk", NULL) != NULL) {
    Usb3->Usb3.Quirks |= DW_USB3_QUIRK_DIS_ENBLSLPM;
  }

  if (FdtGetProp (Fdt, Node, "snps,dis-u2-freeclk-exists-quirk", NULL) != NULL) {
    Usb3->Usb3.Quirks |= DW_USB3_QUIRK_DIS_U2_FREECLK;
  }

  if (StringIs (Fdt, Node, "phy_type", "utmi_wide")) {
    Usb3->Usb3.Quirks |= DW_USB3_QUIRK_UTMI_WIDE;
  }

  if (StringIs (Fdt, Node, "maximum-speed", "high-speed") || StringIs (Fdt, Node, "maximum-speed", "full-speed")) {
    Usb3->Usb3.Quirks |= DW_USB3_QUIRK_USB2_ONLY;
  }

  if (FdtGetProp (Fdt, Node, "usb-role-switch", NULL) != NULL) {
    Usb3->RoleEndpoint = RemoteEndpoint (Fdt, Node);
  }

  //
  // A fixed (non Type-C) port wired to the PHY's second lane pair: the
  // orientation is a board fact, not reported by a port controller.
  //
  if ((Usb3->RoleEndpoint == 0) && (FdtGetProp (Fdt, Node, "allwinner,usb3-lanes-reversed", NULL) != NULL)) {
    Usb3->Orientation = TypeCOrientationReverse;
    DEBUG ((DEBUG_INFO, "%a: %a: USB 3 on the reversed lane pair\n", __func__, Usb3->Path));
  }

  if (!FdtHelperIsChosenDevice (Fdt, Glue, "allwinner,usb-device") && !FdtHelperIsChosenDevice (Fdt, Node, "allwinner,usb-device")) {
    Usb3->Usb3.Quirks |= DW_USB3_QUIRK_NO_USB_DEVICE;
  }

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gDwUsb3DeviceProtocolGuid, &Usb3->Usb3, NULL);
  DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx (mode %u, default role %u, quirks 0x%lx, Type-C endpoint 0x%x%a): %r\n",
    __func__, Usb3->Path, Base, Usb3->Usb3.Mode, Usb3->Usb3.DefaultRole, Usb3->Usb3.Quirks, Usb3->RoleEndpoint,
    Usb3->InvSyncHdr ? ", inv-sync-hdr" : "", Status));
}

EFI_STATUS
EFIAPI
Sun60iUsb3GlueDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID   *Fdt;
  INT32  Glue;
  INT32  Node;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  for (Glue = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,sunxi-plat-dwc3");
       Glue >= 0;
       Glue = FdtNodeOffsetByCompatible (Fdt, Glue, "allwinner,sunxi-plat-dwc3"))
  {
    if (!FdtHelperIsAvailable (Fdt, Glue)) {
      continue;
    }

    for (Node = FdtFirstSubnode (Fdt, Glue); Node >= 0; Node = FdtNextSubnode (Fdt, Node)) {
      if (StringIs (Fdt, Node, "compatible", "snps,dwc3") && FdtHelperIsAvailable (Fdt, Node)) {
        FdtDeviceWhenReady (Fdt, Node, Usb3Ready, NULL);
      }
    }
  }

  return EFI_SUCCESS;
}
