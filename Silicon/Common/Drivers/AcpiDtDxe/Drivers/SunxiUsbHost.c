/** @file
  USB1 host controllers (A733 "allwinner,sunxi-ehci1" / "-ohci1") for the
  windows-sunxi UCX drivers: \_SB.EHC1 (_HID RADXA321, sunxi_ehci; _CRS
  Memory32Fixed + interrupt) and its OHCI companion \_SB.OHC1 (_HID RADXA320,
  sunxi_ohci); windows-sunxi docs/acpi-interface.md. No inbox driver is used.

  The controllers are brought up here (clocks, resets, PHY,
  HCI passby); the OS needs no SoC setup. The DT windows are 0xFFF long, which
  would overlap the OHCI at +0x400, so each device gets its 0x400 window.
  The DWC3 debug port is Usb.c.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/PrintLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include "Sunxi.h"

#define USB_HOST_EHCI_HID    "RADXA321"
#define USB_HOST_OHCI_HID    "RADXA320"
#define USB_HOST_WINDOW      0x400

//
// Bring-up, from the vendor BSP (drivers/usb/host/sunxi-hci.c): resistance
// calibration select in SYSCFG, bus clocks, HCI reset, PHY out of SIDDQ, PHY
// reset, "phy_range" tuning, HCI passby. USB1 has no OTG routing. Done here (AcpiDtDxe runs from the boot
// volume after the CCU and reset providers) and only when the devices are
// published.
//
#define SYSCFG_BASE          0x03000000
#define RESCAL_CTRL          0x160
#define   RESCAL_CAL_EN        BIT0
#define RES200_CTRL          0x164
#define HCI_USB_CTRL         0x800
#define   HCI_CTRL_PASSBY      0x8B01     // ULPI bypass, INCRX align, INCR4, INCR16, OHCI bulk out
#define HCI_PHY_CTRL         0x810
#define   PHY_CTRL_SIDDQ       BIT3
#define HCI_PHY_TUNE         0x818
#define   PHY_TUNE_MASK        0xF3F

STATIC
VOID
UsbHostInitOhci (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  EFI_STATUS  Status;

  Status = FdtDeviceEnableClocks (Fdt, Node, TRUE);
  if (!EFI_ERROR (Status)) {
    Status = FdtDeviceSetReset (Fdt, Node, "hci", FALSE);
  }

  DEBUG ((DEBUG_INFO, "%a: OHCI clocks and reset: %r\n", __func__, Status));
}

STATIC
VOID
UsbHostInitEhci (
  IN CONST VOID  *Fdt,
  IN INT32       Node
  )
{
  UINT64      Base;
  UINT32      Port, Range;
  UINTN       Hci;
  EFI_STATUS  Status;

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, NULL)) || (Base > MAX_UINT32)) return;
  Hci = (UINTN)Base;
  if (EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "hci_ctrl_no", &Port)) || (Port > 2)) Port = 1;

  FdtDeviceEnableClock (Fdt, Node, "res_dcap", TRUE);
  MmioAndThenOr32 (SYSCFG_BASE + RESCAL_CTRL, ~(UINT32)RESCAL_CAL_EN, (UINT32)BIT4 << Port);
  MmioAnd32 (SYSCFG_BASE + RES200_CTRL, ~(0xFFU << (8 * Port)));

  Status = FdtDeviceEnableClocks (Fdt, Node, TRUE);
  if (!EFI_ERROR (Status)) Status = FdtDeviceSetReset (Fdt, Node, "hci", FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: USB%u clocks / HCI reset: %r\n", __func__, Port, Status));
    return;
  }

  MmioAnd32 (Hci + HCI_PHY_CTRL, ~(UINT32)PHY_CTRL_SIDDQ);
  FdtDeviceSetReset (Fdt, Node, "phy", FALSE);
  MicroSecondDelay (1000);
  if (!EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "phy_range", &Range))) {
    MmioAndThenOr32 (Hci + HCI_PHY_TUNE, ~(UINT32)PHY_TUNE_MASK, 0x806);   // phy_range 0x188
  }

  MmioOr32 (Hci + HCI_USB_CTRL, HCI_CTRL_PASSBY);
  DEBUG ((
    DEBUG_INFO,
    "%a: USB%u host @ 0x%lx: USB_CTRL 0x%x PHY_CTRL 0x%x PHY_TUNE 0x%x USBCMD 0x%x\n",
    __func__, Port, (UINT64)Hci, MmioRead32 (Hci + HCI_USB_CTRL), MmioRead32 (Hci + HCI_PHY_CTRL),
    MmioRead32 (Hci + HCI_PHY_TUNE), MmioRead32 (Hci + MmioRead8 (Hci))
    ));
}

STATIC
VOID
UsbHostAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  AML_BUFFER Device, Resources;
  CONST VOID *Fdt = Context->Fdt;
  CONST CHAR8 *Hid;
  CHAR8 Name[5];
  UINT64 Base, Size;
  UINT32 Port;
  BOOLEAN Ehci;

  if (!AcpiDtIsEnabled (Fdt, Node)) return;
  Ehci = AcpiDtIsCompatible (Fdt, Node, "allwinner,sunxi-ehci1");
  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || ((Base + USB_HOST_WINDOW) > MAX_UINT32)) return;
  Port = 1;
  if (Ehci) UsbHostInitEhci (Fdt, Node); else UsbHostInitOhci (Fdt, Node);
  Hid  = Ehci ? USB_HOST_EHCI_HID : USB_HOST_OHCI_HID;
  AsciiSPrint (Name, sizeof (Name), "%a%u", Ehci ? "EHC" : "OHC", Port);

  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)Base, USB_HOST_WINDOW);
  if (EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node))) {
    DEBUG ((DEBUG_ERROR, "%a: %a has no interrupt; not published\n", __func__, Name));
    AmlBufferFree (&Resources);
    return;
  }

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", Hid);
  AmlGenNameInteger (&Device, "_UID", Port);
  //
  //
  // Non-coherent bus masters (_CCA 0): their common buffers are uncached.
  // The inbox usbehci cannot run that way (InterlockedOr on its TD pool is a
  // synchronous external abort, WHEA 0x124; with _CCA 1 the controller misses
  // its cached writes), so the EHCI is RADXA321 for sunxi_ehci, which like
  // sunxi_ohci uses plain loads and stores on its schedules.
  //
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddTreePath (&Device, Fdt, Node);
  AmlGenDevice (Scope, Name, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, Name);
  DEBUG ((DEBUG_INFO, "%a: %a is %a @ 0x%lx\n", __func__, Name, Hid, Base));
  AmlBufferFree (&Device);
  AmlBufferFree (&Resources);
  (VOID)Index;
}

STATIC CONST CHAR8 *CONST  mUsbHostCompatible[] = {
  "allwinner,sunxi-ehci1",
  "allwinner,sunxi-ohci1",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiUsbHost = {
  .Name       = "sunxi USB1 host",
  .Compatible = mUsbHostCompatible,
  .Add        = UsbHostAdd
};
