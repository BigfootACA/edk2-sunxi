/** @file
  Allwinner sun60i GMAC ("allwinner,sunxi-gmac-210", DWC Ethernet QoS 5.20):
  power-up and wrapper set-up as the BSP's dwmac-sunxi glue does it, PHY
  reset, a stable MAC address, and a Simple Network Protocol per port.

  At ExitBootServices DMA is stopped; the MAC address stays in
  MAC_Address0 for the OS driver.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include "DwcEqos.h"

//
// Wrapper (second "reg"), GMAC-210 layout
//
#define SUNXI_GMAC_CFG_REG           0x00
#define   SUNXI_GMAC_CFG_ETXDC_H       (0x3U << 16)
#define   SUNXI_GMAC_CFG_RMII_EN       BIT13
#define   SUNXI_GMAC_CFG_ETXDC_L       (0x7U << 10)
#define   SUNXI_GMAC_CFG_ERXDC         (0x1FU << 5)
#define   SUNXI_GMAC_CFG_EPIT          BIT2
#define   SUNXI_GMAC_CFG_ETCS_MII      0x0
#define   SUNXI_GMAC_CFG_ETCS_EXT      0x1
#define   SUNXI_GMAC_CFG_ETCS_INT      0x2
#define SUNXI_GMAC_DELAY_MAX         31

//
// MDC = CSR clock / 102 (CR 4: 150-250 MHz), the BSP's clk_csr.
//
#define SUNXI_GMAC_CSR_CLOCK_RANGE   4

#define PHY_RESET_ASSERT_US_DEFAULT    10000
#define PHY_RESET_DEASSERT_US_DEFAULT  150000

STATIC CONST CHAR8 *CONST  mCompatible[]    = { "allwinner,sunxi-gmac-210", NULL };
STATIC CONST CHAR8 *CONST  mSidCompatible[] = { "allwinner,sunxi-sid", NULL };

STATIC UINT32  mPortIndex;

STATIC
UINT32
GetU32 (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name,
  IN UINT32       Default
  )
{
  UINT32  Value;

  if (EFI_ERROR (FdtHelperGetU32 (Fdt, Node, Name, &Value))) {
    return Default;
  }

  return Value;
}

/**
  Interface mode (RGMII internal / external TX clock, RMII, MII) and the
  RGMII delay chains, as sunxi_dwmac200_set_syscon + 210_set_delaychain.
**/
STATIC
EFI_STATUS
SetupGlue (
  IN SUNXI_GMAC   *Gmac,
  IN CONST VOID   *Fdt,
  IN INT32        Node
  )
{
  CONST CHAR8  *Mode;
  UINT32       Cfg;
  UINT32       TxDelay;
  UINT32       RxDelay;

  Mode = FdtGetProp (Fdt, Node, "phy-mode", NULL);
  if (Mode == NULL) {
    Mode = FdtGetProp (Fdt, Node, "phy-connection-type", NULL);
  }

  if (Mode == NULL) {
    Mode = "rgmii";
  }

  Cfg = 0;
  if (AsciiStrnCmp (Mode, "rgmii", 5) == 0) {
    Cfg |= SUNXI_GMAC_CFG_EPIT;
    Cfg |= (FdtGetProp (Fdt, Node, "aw,rgmii-clk-ext", NULL) != NULL) ? SUNXI_GMAC_CFG_ETCS_EXT : SUNXI_GMAC_CFG_ETCS_INT;
  } else if (AsciiStrCmp (Mode, "rmii") == 0) {
    Cfg |= SUNXI_GMAC_CFG_RMII_EN;
  } else if (AsciiStrCmp (Mode, "mii") != 0) {
    DEBUG ((DEBUG_ERROR, "%a: %a: unsupported phy-mode \"%a\"\n", __func__, Gmac->Path, Mode));
    return EFI_UNSUPPORTED;
  }

  TxDelay = GetU32 (Fdt, Node, "tx-delay", 0);
  RxDelay = GetU32 (Fdt, Node, "rx-delay", 0);
  if ((TxDelay > SUNXI_GMAC_DELAY_MAX) || (RxDelay > SUNXI_GMAC_DELAY_MAX)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: bad delay chain tx %u rx %u\n", __func__, Gmac->Path, TxDelay, RxDelay));
    return EFI_INVALID_PARAMETER;
  }

  Cfg |= ((TxDelay >> 3) << 16) & SUNXI_GMAC_CFG_ETXDC_H;
  Cfg |= ((TxDelay & 0x7) << 10) & SUNXI_GMAC_CFG_ETXDC_L;
  Cfg |= (RxDelay << 5) & SUNXI_GMAC_CFG_ERXDC;
  MmioWrite32 (Gmac->Glue + SUNXI_GMAC_CFG_REG, Cfg);
  DEBUG ((DEBUG_INFO, "%a: %a: %a, wrapper cfg 0x%08x\n", __func__, Gmac->Path, Mode, Cfg));
  return EFI_SUCCESS;
}

/**
  phy-handle → PHY node: MDIO address, and pulse its reset-gpios.
**/
STATIC
VOID
SetupPhy (
  IN SUNXI_GMAC   *Gmac,
  IN CONST VOID   *Fdt,
  IN INT32        Node
  )
{
  UINT32           Phandle;
  INT32            Phy;
  FDT_DEVICE_GPIO  Gpio;

  Gmac->PhyAddr = 1;
  Phy           = -1;
  if (!EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "phy-handle", &Phandle))) {
    Phy = FdtNodeOffsetByPhandle (Fdt, Phandle);
  }

  if (Phy < 0) {
    return;
  }

  Gmac->PhyAddr = GetU32 (Fdt, Phy, "reg", 1);
  if (!EFI_ERROR (FdtDeviceGetGpio (Fdt, Phy, "reset", 0, &Gpio))) {
    Gpio.Provider->SetDirection (Gpio.Provider, Gpio.Cells, Gpio.CellCount, FdtGpioOutput, TRUE);
    MicroSecondDelay (GetU32 (Fdt, Phy, "reset-assert-us", PHY_RESET_ASSERT_US_DEFAULT));
    Gpio.Provider->Set (Gpio.Provider, Gpio.Cells, Gpio.CellCount, FALSE);
    MicroSecondDelay (GetU32 (Fdt, Phy, "reset-deassert-us", PHY_RESET_DEASSERT_US_DEFAULT));
  }
}

/**
  "mac-address" / "local-mac-address" from the device tree, else a locally
  administered unicast address hashed from the SID chip ID and the port.
**/
STATIC
VOID
GetMacAddress (
  IN  CONST VOID       *Fdt,
  IN  INT32            Node,
  IN  UINT32           Port,
  OUT EFI_MAC_ADDRESS  *Mac
  )
{
  CONST UINT8           *Prop;
  INT32                 Len;
  INT32                 Sid;
  INT32                 Child;
  EFI_PHYSICAL_ADDRESS  Base;
  UINT32                Offset;
  UINT32                Id[5];
  UINT32                Index;
  UINT32                Crc;

  ZeroMem (Mac, sizeof (*Mac));
  Prop = FdtGetProp (Fdt, Node, "mac-address", &Len);
  if ((Prop == NULL) || (Len != 6)) {
    Prop = FdtGetProp (Fdt, Node, "local-mac-address", &Len);
  }

  if ((Prop != NULL) && (Len == 6) && ((Prop[0] & 1) == 0) &&
      ((Prop[0] | Prop[1] | Prop[2] | Prop[3] | Prop[4] | Prop[5]) != 0))
  {
    CopyMem (Mac->Addr, Prop, 6);
    return;
  }

  ZeroMem (Id, sizeof (Id));
  Sid = FdtHelperFindCompatible (Fdt, -1, mSidCompatible, NULL);
  if ((Sid >= 0) && !EFI_ERROR (FdtHelperGetReg (Fdt, Sid, 0, &Base, NULL))) {
    Child  = FdtSubnodeOffset (Fdt, Sid, "chipid");
    Offset = (Child >= 0) ? GetU32 (Fdt, Child, "offset", 0x200) : 0x200;
    for (Index = 0; Index < 4; Index++) {
      Id[Index] = MmioRead32 ((UINTN)Base + Offset + Index * 4);
    }
  }

  Id[4] = Port;
  Crc   = CalculateCrc32 (Id, sizeof (Id));
  Mac->Addr[0] = 0x02;                       // locally administered, unicast
  Mac->Addr[1] = (UINT8)(Id[0] ^ Id[3]);
  Mac->Addr[2] = (UINT8)(Crc >> 24);
  Mac->Addr[3] = (UINT8)(Crc >> 16);
  Mac->Addr[4] = (UINT8)(Crc >> 8);
  Mac->Addr[5] = (UINT8)Crc;
}

STATIC
VOID
EFIAPI
OnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  SUNXI_GMAC  *Gmac;

  Gmac = Context;
  EqosHwStop (Gmac);
}

STATIC
VOID
EFIAPI
GmacReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUNXI_GMAC            *Gmac;
  EFI_PHYSICAL_ADDRESS  Base;
  EFI_PHYSICAL_ADDRESS  Glue;
  UINT64                Rate;
  EFI_STATUS            Status;

  Gmac = AllocateZeroPool (sizeof (*Gmac));
  if (Gmac == NULL) {
    return;
  }

  Gmac->Signature = SUNXI_GMAC_SIGNATURE;
  FdtGetPath ((VOID *)Fdt, Node, Gmac->Path, sizeof (Gmac->Path));
  Status = FdtHelperGetReg (Fdt, Node, 0, &Base, NULL);
  if (!EFI_ERROR (Status)) {
    Status = FdtHelperGetReg (Fdt, Node, 1, &Glue, NULL);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: bad \"reg\"\n", __func__, Gmac->Path));
    goto Fail;
  }

  Gmac->Base          = (UINTN)Base;
  Gmac->Glue          = (UINTN)Glue;
  Gmac->CsrClockRange = SUNXI_GMAC_CSR_CLOCK_RANGE;

  //
  // sunxi_dwmac_power_on + clk_init: supplies, pinctrl, the 25 MHz PHY
  // clock ("aw,soc-phy-clk-en"), bus clocks, resets.
  //
  Status = FdtDeviceEnable (Fdt, Node);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: power-up: %r\n", __func__, Gmac->Path, Status));
    goto Fail;
  }

  if (!EFI_ERROR (FdtDeviceGetClockRate (Fdt, Node, "stmmaceth", &Rate))) {
    DEBUG ((DEBUG_INFO, "%a: %a: stmmaceth %lu Hz\n", __func__, Gmac->Path, Rate));
  }

  Status = SetupGlue (Gmac, Fdt, Node);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  SetupPhy (Gmac, Fdt, Node);
  GetMacAddress (Fdt, Node, mPortIndex++, &Gmac->Mode.CurrentAddress);

  Status = EqosAllocateRings (Gmac);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: rings: %r\n", __func__, Gmac->Path, Status));
    goto Fail;
  }

  //
  // MAC address in MAC_Address0 now, for an OS driver that never sees SNP
  // started.
  //
  EqosSetMacAddress (Gmac, &Gmac->Mode.CurrentAddress);
  Status = EqosPhyInit (Gmac);
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  SunxiGmacInitSnp (Gmac);

  Gmac->DevicePath.Mac.Header.Type    = MESSAGING_DEVICE_PATH;
  Gmac->DevicePath.Mac.Header.SubType = MSG_MAC_ADDR_DP;
  SetDevicePathNodeLength (&Gmac->DevicePath.Mac, sizeof (Gmac->DevicePath.Mac));
  CopyMem (&Gmac->DevicePath.Mac.MacAddress, &Gmac->Mode.CurrentAddress, NET_ETHER_ADDR_LEN);
  Gmac->DevicePath.Mac.IfType = NET_IFTYPE_ETHERNET;
  SetDevicePathEndNode (&Gmac->DevicePath.End);

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Gmac->Handle,
                  &gEfiSimpleNetworkProtocolGuid,
                  &Gmac->Snp,
                  &gEfiDevicePathProtocolGuid,
                  &Gmac->DevicePath,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    goto Fail;
  }

  gBS->CreateEvent (
         EVT_SIGNAL_EXIT_BOOT_SERVICES,
         TPL_NOTIFY,
         OnExitBootServices,
         Gmac,
         &Gmac->ExitBootServicesEvent
         );

  DEBUG ((
    DEBUG_INFO,
    "%a: %a: MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
    __func__,
    Gmac->Path,
    Gmac->Mode.CurrentAddress.Addr[0],
    Gmac->Mode.CurrentAddress.Addr[1],
    Gmac->Mode.CurrentAddress.Addr[2],
    Gmac->Mode.CurrentAddress.Addr[3],
    Gmac->Mode.CurrentAddress.Addr[4],
    Gmac->Mode.CurrentAddress.Addr[5]
    ));
  return;

Fail:
  if (Gmac->DmaPages != 0) {
    gBS->FreePages (Gmac->DmaBase, Gmac->DmaPages);
  }

  FreePool (Gmac);
}

EFI_STATUS
EFIAPI
SunxiGmacDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID   *Fdt;
  INT32  Node;
  UINTN  Count;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  Count = 0;
  for (Node = FdtHelperFindCompatible (Fdt, -1, mCompatible, NULL);
       Node >= 0;
       Node = FdtHelperFindCompatible (Fdt, Node, mCompatible, NULL))
  {
    if (FdtHelperIsAvailable (Fdt, Node)) {
      FdtDeviceWhenReady (Fdt, Node, GmacReady, NULL);
      Count++;
    }
  }

  return (Count != 0) ? EFI_SUCCESS : EFI_NOT_FOUND;
}
