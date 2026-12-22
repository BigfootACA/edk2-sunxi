/** @file
  Allwinner USB0 OTG port: Inventra USB as peripheral, EHCI 0 as host, one
  PHY switched between them. The role comes from usbc0 "usb_port_type"
  (OTG follows "usb_id_gpio"); /chosen "allwinner,usb-device" picks the
  USB_DEVICE_PROTOCOL port. No OHCI: full / low speed devices need a hub.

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
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/DevicePath.h>
#include <Protocol/InventraUsbDevice.h>
#include <Protocol/NonDiscoverableDevice.h>

//
// Allwinner MUSB integration registers
//
#define SUNXI_MUSB_VEND0        0x43          // bit 0 FIFO bus select: 1 as the vendor BSP leaves it (CPU and inner DMA both reach the FIFOs), DRQ select 0
#define SUNXI_MUSB_EPINFO       0x78
#define SUNXI_MUSB_RAMINFO      0x79
#define SUNXI_MUSB_DEFAULT_RAM  SIZE_8KB      // EPINFO / RAMINFO read 0: 2^11 words
#define SUNXI_MUSB_DEFAULT_EPS  5             // endpoint 0 + 4

//
// HCI interface control, EHCI base + 0x800 ("passby")
//
#define HCI_CTRL                0x800
#define   HCI_CTRL_ULPI_BYPASS    BIT0        // UTMI PHY
#define   HCI_CTRL_INCRX_ALIGN    BIT8
#define   HCI_CTRL_INCR4          BIT9
#define   HCI_CTRL_INCR16         BIT11
#define   HCI_CTRL_OHCI_BULK_OUT  BIT15
#define HCI_CTRL_PASSBY         (HCI_CTRL_ULPI_BYPASS | HCI_CTRL_INCRX_ALIGN | HCI_CTRL_INCR4 | HCI_CTRL_INCR16 | HCI_CTRL_OHCI_BULK_OUT)
#define EHCI_WINDOW             SIZE_1KB

#define PORT_PERIPHERAL         0
#define PORT_HOST               1
#define PORT_OTG                2

#define ROLE_POLL_PERIOD        EFI_TIMER_PERIOD_MILLISECONDS (100)

STATIC CONST MUSB_REGISTER_MAP  mSunxiMusbRegisters = {
  .FAddr      = 0x98,
  .Power      = 0x40,
  .IntrTx     = 0x44,
  .IntrRx     = 0x46,
  .IntrTxE    = 0x48,
  .IntrRxE    = 0x4A,
  .IntrUsb    = 0x4C,
  .IntrUsbE   = 0x50,
  .Frame      = 0x54,
  .Index      = 0x42,
  .TestMode   = 0x7C,
  .DevCtl     = 0x41,
  .TxMaxP     = 0x80,
  .TxCsr      = 0x82,
  .RxMaxP     = 0x84,
  .RxCsr      = 0x86,
  .RxCount    = 0x88,
  .TxFifoSz   = 0x90,
  .RxFifoSz   = 0x94,
  .TxFifoAdd  = 0x92,
  .RxFifoAdd  = 0x96,
  .Fifo0      = 0x00,
  .FifoStride = 4
};

typedef struct {
  MUSB_DEVICE_PROTOCOL    InventraUsb;
  CONST VOID              *Fdt;
  CHAR8                   Path[96];
  CHAR8                   EhciPath[96];   // "": no host side
  UINTN                   EhciBase;
  UINT32                  PortType;
  FDT_DEVICE_GPIO         Id;
  BOOLEAN                 HasId;
  BOOLEAN                 Host;           // current role
  EFI_HANDLE              EhciHandle;
  EFI_EVENT               RoleEvent;
} SUNXI_USB_OTG;

#define OTG_FROM_MUSB(a)  BASE_CR (a, SUNXI_USB_OTG, InventraUsb)
#define SUNXI_OTG_INNER_DMA  0          // MUSB_QUIRK_SUNXI_INNER_DMA, see UdcReady ()

STATIC
BOOLEAN
EFIAPI
OtgIsPeripheral (
  IN MUSB_DEVICE_PROTOCOL  *This
  )
{
  return !OTG_FROM_MUSB (This)->Host;
}

STATIC
BOOLEAN
WantHost (
  IN SUNXI_USB_OTG  *Otg
  )
{
  BOOLEAN  Level;

  if (Otg->PortType == PORT_HOST) {
    return TRUE;
  }

  if ((Otg->PortType != PORT_OTG) || !Otg->HasId ||
      EFI_ERROR (Otg->Id.Provider->Get (Otg->Id.Provider, Otg->Id.Cells, Otg->Id.CellCount, &Level)))
  {
    return FALSE;
  }

  return !Level;                            // ID grounded: A-device
}

STATIC
EFI_STATUS
EhciStart (
  IN SUNXI_USB_OTG  *Otg,
  IN BOOLEAN        Connect
  )
{
  INT32       Node;
  EFI_STATUS  Status;

  if (Otg->EhciPath[0] == '\0') {
    return EFI_UNSUPPORTED;
  }

  Node   = FdtPathOffset (Otg->Fdt, Otg->EhciPath);
  Status = FdtDeviceEnable (Otg->Fdt, Node);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  MmioOr32 (Otg->EhciBase + HCI_CTRL, HCI_CTRL_PASSBY);
  Status = RegisterNonDiscoverableMmioDevice (
             NonDiscoverableDeviceTypeEhci,
             NonDiscoverableDeviceDmaTypeNonCoherent,
             NULL,
             &Otg->EhciHandle,
             1,
             Otg->EhciBase,
             (UINTN)EHCI_WINDOW
             );
  if (!EFI_ERROR (Status) && Connect) {
    gBS->ConnectController (Otg->EhciHandle, NULL, NULL, TRUE);
  }

  return Status;
}

STATIC
VOID
EhciStop (
  IN SUNXI_USB_OTG  *Otg
  )
{
  NON_DISCOVERABLE_DEVICE   *Device;
  EFI_DEVICE_PATH_PROTOCOL  *DevicePath;
  EFI_STATUS                Status;

  if (Otg->EhciHandle == NULL) {
    return;
  }

  gBS->DisconnectController (Otg->EhciHandle, NULL, NULL);
  Status = gBS->HandleProtocol (Otg->EhciHandle, &gEdkiiNonDiscoverableDeviceProtocolGuid, (VOID **)&Device);
  if (!EFI_ERROR (Status)) {
    Status = gBS->HandleProtocol (Otg->EhciHandle, &gEfiDevicePathProtocolGuid, (VOID **)&DevicePath);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->UninstallMultipleProtocolInterfaces (
                    Otg->EhciHandle,
                    &gEdkiiNonDiscoverableDeviceProtocolGuid,
                    Device,
                    &gEfiDevicePathProtocolGuid,
                    DevicePath,
                    NULL
                    );
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: EHCI removal: %r\n", __func__, Otg->Path, Status));
    return;
  }

  MmioAnd32 (Otg->EhciBase + HCI_CTRL, ~(UINT32)HCI_CTRL_PASSBY);
  Otg->EhciHandle = NULL;
}

/**
  Switch the port. The MUSB core follows through OtgIsPeripheral().
**/
STATIC
VOID
SetRole (
  IN SUNXI_USB_OTG  *Otg,
  IN BOOLEAN        Host,
  IN BOOLEAN        Connect
  )
{
  INT32       Node;
  EFI_STATUS  Status;

  Node = FdtPathOffset (Otg->Fdt, Otg->Path);
  if (Host) {
    Otg->Host = TRUE;
    FdtDevicePhySetMode (Otg->Fdt, Node, "usb2-phy", FDT_PHY_MODE_USB_HOST);
    Status = EhciStart (Otg, Connect);
  } else {
    EhciStop (Otg);
    FdtDevicePhySetMode (Otg->Fdt, Node, "usb2-phy", FDT_PHY_MODE_USB_DEVICE);
    Otg->Host = FALSE;
    Status    = EFI_SUCCESS;
  }

  DEBUG ((DEBUG_INFO, "%a: %a: %a: %r\n", __func__, Otg->Path, Host ? "host (EHCI)" : "peripheral (MUSB)", Status));
}

STATIC
VOID
EFIAPI
RolePoll (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  SUNXI_USB_OTG  *Otg;
  BOOLEAN        Host;

  Otg  = Context;
  Host = WantHost (Otg);
  if (Host != Otg->Host) {
    SetRole (Otg, Host, TRUE);
  }
}

/**
  The vendor's port configuration node, and the EHCI behind the same PHY.
**/
STATIC
VOID
FindCompanions (
  IN SUNXI_USB_OTG  *Otg
  )
{
  STATIC CONST CHAR8 *CONST  Usbc[] = { "allwinner,sunxi-otg-manager", NULL };
  STATIC CONST CHAR8 *CONST  Ehci[] = { "allwinner,sunxi-ehci0", NULL };
  INT32                      Node;
  UINT64                     Base;

  Otg->PortType = PORT_PERIPHERAL;
  Node          = FdtHelperFindCompatible (Otg->Fdt, -1, Usbc, NULL);
  if ((Node >= 0) && FdtHelperIsAvailable (Otg->Fdt, Node)) {
    FdtHelperGetU32 (Otg->Fdt, Node, "usb_port_type", &Otg->PortType);
    Otg->HasId = !EFI_ERROR (FdtDeviceGetGpio (Otg->Fdt, Node, "usb_id_gpio", 0, &Otg->Id));
    if (Otg->HasId) {
      Otg->Id.Provider->SetDirection (Otg->Id.Provider, Otg->Id.Cells, Otg->Id.CellCount, FdtGpioInput, FALSE);
    }
  }

  Node = FdtHelperFindCompatible (Otg->Fdt, -1, Ehci, NULL);
  if ((Node >= 0) && FdtHelperIsAvailable (Otg->Fdt, Node) &&
      !EFI_ERROR (FdtHelperGetReg (Otg->Fdt, Node, 0, &Base, NULL)))
  {
    Otg->EhciBase = (UINTN)Base;
    FdtGetPath ((VOID *)Otg->Fdt, Node, Otg->EhciPath, sizeof (Otg->EhciPath));
  }
}

STATIC
VOID
EFIAPI
UdcReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUNXI_USB_OTG  *Otg;
  UINT64         Base;
  UINT8          Info;
  EFI_HANDLE     Handle;
  EFI_STATUS     Status;

  if (EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, NULL))) {
    return;
  }

  Otg = AllocateZeroPool (sizeof (*Otg));
  if (Otg == NULL) {
    return;
  }

  Otg->Fdt = Fdt;
  FdtGetPath ((VOID *)Fdt, Node, Otg->Path, sizeof (Otg->Path));

  //
  // Vendor order: bus clocks, controller out of reset, PHY powered (out of
  // SIDDQ, calibrated, tuned), then the PHY reset released.
  //
  Status = FdtDeviceEnableClocks (Fdt, Node, TRUE);
  if (!EFI_ERROR (Status)) {
    FdtDeviceSetReset (Fdt, Node, "otg", TRUE);   // drop what the boot ROM (FEL) left
    MicroSecondDelay (10);
    Status = FdtDeviceSetReset (Fdt, Node, "otg", FALSE);
  }

  if (!EFI_ERROR (Status)) {
    Status = FdtDevicePhyPower (Fdt, Node, "usb2-phy", TRUE);
  }

  if (!EFI_ERROR (Status)) {
    Status = FdtDeviceSetReset (Fdt, Node, "phy", FALSE);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: power up: %r\n", __func__, Otg->Path, Status));
    FreePool (Otg);
    return;
  }

  MmioWrite8 ((UINTN)Base + SUNXI_MUSB_VEND0, BIT0);
  FindCompanions (Otg);

  Info                         = MmioRead8 ((UINTN)Base + SUNXI_MUSB_RAMINFO) & 0xF;
  Otg->InventraUsb.Revision    = MUSB_DEVICE_PROTOCOL_REVISION;
  Otg->InventraUsb.BaseAddress = Base;
  Otg->InventraUsb.Registers   = &mSunxiMusbRegisters;
  Otg->InventraUsb.FifoRamSize = (Info != 0) ? (4U << Info) : 0;     // 2^RamBits words
  Info                         = MmioRead8 ((UINTN)Base + SUNXI_MUSB_EPINFO);
  Otg->InventraUsb.Endpoints   = MAX (Info & 0xF, Info >> 4);
  //
  // Integrations that read these as 0 (sun60i): the smallest Allwinner
  // configuration (Linux musb sunxi.c uses fixed values, too).
  //
  if (Otg->InventraUsb.FifoRamSize == 0) {
    Otg->InventraUsb.FifoRamSize = SUNXI_MUSB_DEFAULT_RAM;
  }

  if (Otg->InventraUsb.Endpoints == 0) {
    Otg->InventraUsb.Endpoints = SUNXI_MUSB_DEFAULT_EPS;
  }
  Otg->InventraUsb.IsPeripheral = OtgIsPeripheral;
  Otg->InventraUsb.Quirks       = MUSB_QUIRK_W1C_INTERRUPTS;
  //
  // Inner DMA with 35-bit addresses and 16 channels (sun60i and later:
  // vendor DT "aw,dma_addr_extend"): bulk transfers by DMA. Off for now:
  // on A733 a channel stops short of its last burst when the host polls
  // other pipes meanwhile (UAS) and on long bulk OUT transfers, and PIO
  // reaches the same throughput on the test host.
  //
  if (SUNXI_OTG_INNER_DMA && (FdtGetProp (Fdt, Node, "aw,dma_addr_extend", NULL) != NULL)) {
    Otg->InventraUsb.Quirks |= MUSB_QUIRK_SUNXI_INNER_DMA;
  }
  if ((Otg->PortType == PORT_HOST) || !FdtHelperIsChosenDevice (Fdt, Node, "allwinner,usb-device")) {
    Otg->InventraUsb.Quirks |= MUSB_QUIRK_NO_USB_DEVICE;
  }

  SetRole (Otg, WantHost (Otg), FALSE);    // BDS connects the EHCI if any
  if ((Otg->PortType == PORT_OTG) && Otg->HasId) {
    if (!EFI_ERROR (gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, RolePoll, Otg, &Otg->RoleEvent))) {
      gBS->SetTimer (Otg->RoleEvent, TimerPeriodic, ROLE_POLL_PERIOD);
    }
  }

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gInventraUsbDeviceProtocolGuid, &Otg->InventraUsb, NULL);
  DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx (port type %u%a, EHCI %a, FIFO RAM %u, %u endpoints%a): %r\n", __func__,
    Otg->Path, Base, Otg->PortType, Otg->HasId ? ", ID pin" : "", (Otg->EhciPath[0] != '\0') ? Otg->EhciPath : "none",
    Otg->InventraUsb.FifoRamSize, Otg->InventraUsb.Endpoints,
    ((Otg->InventraUsb.Quirks & MUSB_QUIRK_NO_USB_DEVICE) != 0) ? "" : ", USB device port", Status));
}

EFI_STATUS
EFIAPI
SunxiUsbOtgDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  STATIC CONST CHAR8 *CONST  Compatibles[] = { "allwinner,sunxi-udc", NULL };
  VOID                       *Fdt;
  INT32                      Node;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  for (Node = FdtHelperFindCompatible (Fdt, -1, Compatibles, NULL);
       Node >= 0;
       Node = FdtHelperFindCompatible (Fdt, Node, Compatibles, NULL))
  {
    if (FdtHelperIsAvailable (Fdt, Node)) {
      FdtDeviceWhenReady (Fdt, Node, UdcReady, NULL);
    }
  }

  return EFI_SUCCESS;
}
