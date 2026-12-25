/** @file
  DWC3 controllers: a URS dual-role controller (RADXA301, _CID PNP0CA1) when
  the DT node has usb-role-switch, else a debug-only RADXA300; either way a
  KDNET debug port: DBG2 type 0x8003 subtype 0x5143
  (kd_8003_5143, USB EEM) plus the \_SB.USBn object the entry names
  (bootmgr fails with 0xc0000225 without it). Its _HID matches no inbox
  driver, so the debugger keeps the controller.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Dsdt.h"

#define DBG2_PORT_TYPE_VENDOR     0x8003
#define DBG2_PORT_SUBTYPE_VENDOR  0x5143
#define DBG2_VENDOR_BLOCK_SIZE    0x1000

#define USB_MAX  4

//
// No Windows inbox driver matches this ID: the device exists for the DBG2
// namespace reference and the debugger's reservation only. IDs:
// windows-sunxi docs/acpi-interface.md.
//
#define USB_DEBUG_HID  "RADXA300"

//
// ACPI_DEBUG_DEVICE_OEM_DATA_V3 (Qualcomm common/dbg2.aslc).
//
#define USB_DEBUG_CONTROLLER_SYNOPSYS  5
#define USB_DEBUG_SIGNATURE_FIX2       SIGNATURE_32 ('2', 'X', 'I', 'F')
#define USB_DEBUG_CORE_SIGNATURE       SIGNATURE_32 ('C', 'B', 'S', 'U')
#define USB_DEBUG_FIXUP_AFTER_INIT     2
#define USB_DEBUG_FIXUP_DELAY_BAR      0xFF

//
// DWC3 core registers, offsets from the controller's base.
//
#define DWC3_GUSB2PHYCFG       0xC200
#define   USB2PHYCFG_ENBLSLPM  BIT8
#define   USB2PHYCFG_SUSPHY    BIT6
#define DWC3_GUSB3PIPECTL      0xC2C0
#define   USB3PIPECTL_SUSPHY   BIT17
#define DWC3_DCFG              0xC700
#define   DCFG_SPEED_MASK      7U
#define DWC3_DCTL              0xC704
#define   DCTL_U1_U2_ENABLE    (0xFU << 9)    // ACCEPTU2ENA, INITU2ENA, ACCEPTU1ENA, INITU1ENA
#define DWC3_LLUCTL            0xD024
#define   LLUCTL_FORCE_GEN1    BIT10
#define   LLUCTL_INV_SYNC_HDR  BIT30

#pragma pack(1)
typedef struct {
  UINT8     BaseAddressRegister;
  UINT8     Phase;
  UINT16    Reserved;
  UINT32    Offset;
  UINT32    AndValue;
  UINT32    OrValue;
} USB_DEBUG_FIXUP;

typedef struct {
  UINT16             ControllerType;
  UINT16             Reserved;
  UINT32             Signature;
  UINT32             WriteCount;
  USB_DEBUG_FIXUP    Fixups[8];
  UINT8              UsbCore;
  UINT8              Reserved1;
  UINT16             Reserved2;
  UINT32             CoreSignature;
} USB_DEBUG_OEM_DATA;
#pragma pack()

ACPI_VERIFY (sizeof (USB_DEBUG_OEM_DATA) == 148, mUsbDebugOemSize);

typedef struct {
  INT32                 Node;
  USB_DEBUG_OEM_DATA    Oem;
} USB_DEBUG_PORT;

STATIC USB_DEBUG_PORT  mUsbPorts[USB_MAX];
STATIC UINTN           mUsbCount;
STATIC UINTN           mHostCount;

STATIC
VOID
UsbAddDelay (
  IN OUT USB_DEBUG_OEM_DATA  *Oem
  )
{
  USB_DEBUG_FIXUP *Fixup;

  if (Oem->WriteCount >= ARRAY_SIZE (Oem->Fixups)) return;
  Fixup = &Oem->Fixups[Oem->WriteCount++];
  Fixup->BaseAddressRegister = USB_DEBUG_FIXUP_DELAY_BAR;
  Fixup->Phase               = USB_DEBUG_FIXUP_AFTER_INIT;
}

STATIC
VOID
UsbAddFixup (
  IN OUT USB_DEBUG_OEM_DATA  *Oem,
  IN     UINT32              Offset,
  IN     UINT32              AndValue,
  IN     UINT32              OrValue
  )
{
  USB_DEBUG_FIXUP *Fixup;

  if (Oem->WriteCount >= ARRAY_SIZE (Oem->Fixups)) return;
  Fixup = &Oem->Fixups[Oem->WriteCount++];
  Fixup->Phase    = USB_DEBUG_FIXUP_AFTER_INIT;
  Fixup->Offset   = Offset;
  Fixup->AndValue = AndValue;
  Fixup->OrValue  = OrValue;
}

//
// High Speed device plus the tree's PHY-suspend quirks. With
// "edk2,kdnet-super-speed" (only the SS lanes reach a connector) the core
// keeps SuperSpeed and U1/U2 are off. Allwinner glue quirks on the parent
// (such as "aw,inv-sync-hdr-quirk") are applied in Phase 2 after clearing
// GUSB3PIPECTL.SUSPHY so the USB3 PIPE clock to LLU is active before RUN_STOP.
//
STATIC
VOID
UsbBuildOemData (
  IN  CONST VOID          *Fdt,
  IN  INT32               Node,
  IN  UINT8               Core,
  OUT USB_DEBUG_OEM_DATA  *Oem
  )
{
  INT32  Parent;
  UINT32 Usb2Clear = 0;
  UINT32 LluSet    = 0;

  ZeroMem (Oem, sizeof (*Oem));
  Oem->ControllerType = USB_DEBUG_CONTROLLER_SYNOPSYS;
  Oem->Signature      = USB_DEBUG_SIGNATURE_FIX2;
  Oem->UsbCore        = Core;
  Oem->CoreSignature  = USB_DEBUG_CORE_SIGNATURE;

  if (fdt_getprop (Fdt, Node, "edk2,kdnet-super-speed", NULL)) {
    UsbAddFixup (Oem, DWC3_DCTL, ~DCTL_U1_U2_ENABLE, 0);
  } else {
    UsbAddFixup (Oem, DWC3_DCFG, ~DCFG_SPEED_MASK, 0);
  }

  if (fdt_getprop (Fdt, Node, "snps,dis_u2_susphy_quirk", NULL)) Usb2Clear |= USB2PHYCFG_SUSPHY;
  if (fdt_getprop (Fdt, Node, "snps,dis_enblslpm_quirk", NULL)) Usb2Clear |= USB2PHYCFG_ENBLSLPM;
  if (Usb2Clear != 0) UsbAddFixup (Oem, DWC3_GUSB2PHYCFG, ~Usb2Clear, 0);
  if (fdt_getprop (Fdt, Node, "snps,dis_u3_susphy_quirk", NULL)) {
    UsbAddFixup (Oem, DWC3_GUSB3PIPECTL, ~(UINT32)USB3PIPECTL_SUSPHY, 0);
  }

  Parent = AcpiDtParent (Fdt, Node);
  if ((fdt_getprop (Fdt, Node, "aw,inv-sync-hdr-quirk", NULL) != NULL) ||
      ((Parent >= 0) && (fdt_getprop (Fdt, Parent, "aw,inv-sync-hdr-quirk", NULL) != NULL)))
  {
    LluSet |= LLUCTL_INV_SYNC_HDR;
  }

  if ((fdt_getprop (Fdt, Node, "aw,hcgen2-phygen1-quirk", NULL) != NULL) ||
      ((Parent >= 0) && (fdt_getprop (Fdt, Parent, "aw,hcgen2-phygen1-quirk", NULL) != NULL)))
  {
    LluSet |= LLUCTL_FORCE_GEN1;
  }

  if (LluSet != 0) {
    UsbAddDelay (Oem);
    UsbAddFixup (Oem, DWC3_LLUCTL, ~0U, LluSet);
  }
}

//
// A DWC3 with "usb-role-switch" is a URS dual-role controller for the inbox
// stack (urssynopsys.inf on _CID PNP0CA1; children ...&HOST -> usbxhci,
// ...&FUNCTION -> ufxsynopsys), as Qualcomm's firmware publishes its DWC3s.
// The parent owns the registers, each role child the controller interrupt
// (_ADR 0 host, 1 function). On a Type-C port the role comes from the UCM
// client (RADXA310), so there is no ID-pin GpioInt: UcmCx hands the
// connector's data role to the URS controller with the same _PLD. UrsCx reads
// that _PLD from the role children (\_SB.USBn.USB0._PLD / .UFN0._PLD), so the
// children get the connector's _PLD too (DsdtAddUsbCPld). DBG2 still names the
// parent: with kd on the debugger reserves it (Code 53) and URS does not
// load, with kd off DBG2 is unused. The firmware does not care which.
// _HID is not RADXA300: the INF-only debug-port package binds that ID and
// a _HID match outranks urssynopsys's _CID match.
//
#define USB_URS_HID  "RADXA301"
#define USB_URS_CID  "PNP0CA1"
#define USB_XHCI_HID "PNP0D10"

STATIC
VOID
UsbAddRoleChild (
  IN OUT AML_BUFFER          *Parent,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     CONST CHAR8         *ChildName,
  IN     UINT64              Address,
  IN     BOOLEAN             UsbC
  )
{
  AML_BUFFER Child, Resources;

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddInterrupts (&Resources, Context->Fdt, Node))) {
    AmlBufferFree (&Resources);
    return;
  }
  AmlBufferInit (&Child);
  AmlGenNameInteger (&Child, "_ADR", Address);
  AmlGenCurrentResources (&Child, &Resources);
  if (UsbC) DsdtAddUsbCPld (&Child);
  AmlGenDevice (Parent, ChildName, &Child);
  AmlBufferFree (&Child);
  AmlBufferFree (&Resources);
}

STATIC
VOID
UsbAddDualRole (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     CONST CHAR8         *Name
  )
{
  AML_BUFFER Device, Resources;
  BOOLEAN    UsbC;

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Context->Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: %a lacks reg; not published\n", __func__, fdt_get_name (Context->Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", USB_URS_HID);
  AmlGenNameString8 (&Device, "_CID", USB_URS_CID);
  AmlGenNameInteger (&Device, "_UID", mUsbCount);
  DsdtAddCoherency (&Device, Context->Fdt, Node);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddTreePath (&Device, Context->Fdt, Node);
  // Behind a USB-C port (OF graph to the TCPC's connector): the connector's
  // _PLD on the controller and on both role children, which is how UcmCx and
  // UrsCx tie this URS controller to the connector for the data role.
  UsbC = DsdtRoleSwitchHasUsbC (Context->Fdt, Node);
  if (UsbC) DsdtAddUsbCPld (&Device);
  UsbAddRoleChild (&Device, Context, Node, "USB0", 0, UsbC);
  UsbAddRoleChild (&Device, Context, Node, "UFN0", 1, UsbC);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a, URS dual role, also DBG2)\n", __func__, fdt_get_name (Context->Fdt, Node, NULL), Name, USB_URS_HID));
  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);
}

STATIC
VOID
UsbBegin (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context
  )
{
  mUsbCount = 0;
  mHostCount = 0;
}

STATIC
VOID
UsbAddHost (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node
  )
{
  AML_BUFFER  Device, Resources;
  CHAR8       Name[5];

  if (!DsdtDeviceName (Name, "XHC", "XH", mHostCount)) {
    DEBUG ((DEBUG_ERROR, "%a: host controller %u has no four-character name\n", __func__, (UINT32)mHostCount));
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Context->Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Context->Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a lacks reg or interrupts; not published\n", __func__, fdt_get_name (Context->Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", USB_XHCI_HID);
  AmlGenNameInteger (&Device, "_UID", mHostCount);
  DsdtAddCoherency (&Device, Context->Fdt, Node);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddTreePath (&Device, Context->Fdt, Node);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a, host-only)\n", __func__, fdt_get_name (Context->Fdt, Node, NULL), Name, USB_XHCI_HID));
  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);
  mHostCount++;
}

STATIC
VOID
UsbAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  CONST CHAR8 *Mode;
  AML_BUFFER  Device, Resources;
  CHAR8       Name[5];

  Mode = fdt_getprop (Context->Fdt, Node, "dr_mode", NULL);
  if ((Mode != NULL) && (AsciiStrCmp (Mode, "host") == 0)) {
    UsbAddHost (Scope, Context, Node);
    return;
  }

  if (mUsbCount >= USB_MAX) {
    DEBUG ((DEBUG_WARN, "%a: more than %u controllers; %a is not a debug port\n", __func__, (UINT32)USB_MAX, fdt_get_name (Context->Fdt, Node, NULL)));
    return;
  }

  if (!DsdtDeviceName (Name, "USB", "US", mUsbCount)) {
    DEBUG ((DEBUG_ERROR, "%a: controller %u has no four-character name\n", __func__, (UINT32)mUsbCount));
    return;
  }

  if (fdt_getprop (Context->Fdt, Node, "usb-role-switch", NULL) != NULL) {
    UsbAddDualRole (Scope, Context, Node, Name);
    mUsbPorts[mUsbCount].Node = Node;
    UsbBuildOemData (Context->Fdt, Node, (UINT8)mUsbCount, &mUsbPorts[mUsbCount].Oem);
    mUsbCount++;
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Context->Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Context->Fdt, Node)))
  {
    DEBUG ((DEBUG_ERROR, "%a: %a lacks reg or interrupts; not published\n", __func__, fdt_get_name (Context->Fdt, Node, NULL)));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", USB_DEBUG_HID);
  AmlGenNameInteger (&Device, "_UID", mUsbCount);
  DsdtAddCoherency (&Device, Context->Fdt, Node);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddTreePath (&Device, Context->Fdt, Node);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);

  mUsbPorts[mUsbCount].Node = Node;
  UsbBuildOemData (Context->Fdt, Node, (UINT8)mUsbCount, &mUsbPorts[mUsbCount].Oem);
  mUsbCount++;
}

STATIC
VOID
UsbEnd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     UINTN               Count
  )
{
  DBG2_PORT Port;
  UINT64 Base, Size;
  UINTN Index;

  if (!Context->Dbg2) return;
  for (Index = 0; Index < mUsbCount; Index++) {
    if (EFI_ERROR (AcpiDtGetReg (Context->Fdt, mUsbPorts[Index].Node, 0, &Base, &Size)) || (Size > MAX_UINT32)) {
      DEBUG ((DEBUG_WARN, "%a: %a has no usable reg\n", __func__, fdt_get_name (Context->Fdt, mUsbPorts[Index].Node, NULL)));
      continue;
    }

    ZeroMem (&Port, sizeof (Port));
    Port.Type        = DBG2_PORT_TYPE_VENDOR;
    Port.Subtype     = DBG2_PORT_SUBTYPE_VENDOR;
    Port.WindowCount = 2;
    Port.Base[0]     = Base;
    Port.Size[0]     = (UINT32)Size;
    Port.Base[1]     = Base;
    Port.Size[1]     = DBG2_VENDOR_BLOCK_SIZE;
    Port.Name        = AcpiNamespaceLookup (Context->Namespace, mUsbPorts[Index].Node);
    if (!Port.Name) Port.Name = DBG2_NO_NAMESPACE_OBJECT;
    Port.OemData     = &mUsbPorts[Index].Oem;
    Port.OemDataSize = sizeof (USB_DEBUG_OEM_DATA);
    AcpiDbg2Record (Context->Dbg2, &Port);
    DEBUG ((
      DEBUG_INFO,
      "%a: %a at 0x%lx is KDNET USB port %u (%u fixups)\n",
      __func__, fdt_get_name (Context->Fdt, mUsbPorts[Index].Node, NULL), Base,
      (UINT32)Index, mUsbPorts[Index].Oem.WriteCount
    ));
  }
}

STATIC CONST CHAR8 *CONST  mUsbCompatible[] = {
  "snps,dwc3",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverUsb = {
  .Name       = "USB debug",
  .Compatible = mUsbCompatible,
  .Begin      = UsbBegin,
  .Add        = UsbAdd,
  .End        = UsbEnd
};
