/** @file
  Allwinner "sunxi-plat-phy": the UTMI USB 2.0 PHY of the DWC3 controller
  (A523 / A733 family), as a device tree PHY provider.

  Power on: clock and reset of the node, the 200 ohm resistance calibration
  in the SYSCFG block ("res_base", "aw,rext_mode"), PHY out of SIDDQ with
  the external VBUS-valid override (v1), VBUS valid forced in ISCR (the
  controller may run as a device), and the "aw,phy_tune_param" tuning word.
  Sequence from the vendor BSP (radxa/allwinner-bsp
  drivers/usb/dwc3/phy-sunxi-plat.c).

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

#define U2_ISCR                0x00
#define   ISCR_CHANGE_DETECT     (BIT6 | BIT5 | BIT4)      // write 1 to clear
#define   ISCR_FORCE_ID_MASK     (BIT15 | BIT14)
#define   ISCR_FORCE_ID_HIGH     (BIT15 | BIT14)           // B-device
#define   ISCR_FORCE_ID_LOW      BIT15                     // A-device
#define   ISCR_DPDM_PULLUP_EN    BIT16
#define   ISCR_ID_PULLUP_EN      BIT17
#define   ISCR_FORCE_VBUS_VALID  (BIT13 | BIT12)
#define U2_PHYCTL              0x10
#define   PHYCTL_OTGDISABLE      BIT10
#define   PHYCTL_LOOPBACKENB     BIT7
#define   PHYCTL_VBUSVLDEXT      BIT5
#define   PHYCTL_SIDDQ           BIT3
#define U2_PHYTUNE             0x18
#define U2_OTG_ROUTE           0x20      // OTG PHY shared by the MUSB and EHCI/OHCI 0
#define   OTG_ROUTE_MUSB         BIT0

// SYSCFG resistance calibration
#define RESCAL_CTRL            0x160
#define   RESCAL_PHY2_RES200_SEL BIT6
#define   RESCAL_RES200_TRIM_SEL BIT10      // v2: PCIe/USB 200 ohm trim select
#define   RESCAL_CAL_EN          BIT0
#define RES200_CTRL            0x164
#define   RES200_PHY2_MASK       (0x3FU << 16)
#define   RES0_PORT_TRIM(n)      (0xFFU << (8 * (n)))   // sun60i: per-port 200 ohm trim
#define   RES0_PORT_TRIM_DEF(n)  (0xC8U << (8 * (n)))
#define RES1_CTRL              0x168
#define   RES1_RES200_TRIM_MASK  (0xFFU << 8)

#define REXT_MODE_V1  1
#define REXT_MODE_V2  2
#define REXT_MODE_PORT 3                    // per-port select and trim (OTG PHY of sun60i)

typedef struct {
  FDT_PHY_PROTOCOL    Phy;
  CONST VOID          *Fdt;
  CHAR8               Path[96];
  UINTN               U2;
  UINTN               Res;              // 0: no calibration block
  UINT32              RextMode;
  UINT32              RextPort;         // REXT_MODE_PORT
  UINT32              Tune;
  BOOLEAN             HasTune;
  UINT32              PhyRange;         // "phy_range" (vendor tuning word), ~0: none
  UINT32              PhyCtlSet;        // PHYCTL bits held while on
  BOOLEAN             Otg;              // OTG PHY: routing and ID (SetMode)
  UINT32              Mode;             // FDT_PHY_MODE_*
  BOOLEAN             On;
} SUNXI_USB2_PHY;

#define PHY_FROM_PROTOCOL(a)  BASE_CR (a, SUNXI_USB2_PHY, Phy)

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,sunxi-plat-phy",
  "allwinner,sunxi-plat-phy-v2",
  "allwinner,sunxi-otg-phy",           // firmware-only: the OTG port PHY (MUSB / EHCI 0)
  NULL
};

STATIC
VOID
SetCalibration (
  IN SUNXI_USB2_PHY  *Phy,
  IN BOOLEAN         On
  )
{
  UINT32  Ctrl;
  BOOLEAN OtherUsers;

  if (Phy->Res == 0) {
    return;
  }

  Ctrl = MmioRead32 (Phy->Res + RESCAL_CTRL);
  if (Phy->RextMode == REXT_MODE_V1) {
    OtherUsers = (Ctrl & (BIT5 | BIT4)) != 0;
    if (On) {
      Ctrl = (Ctrl & ~RESCAL_CAL_EN) | RESCAL_PHY2_RES200_SEL;
    } else {
      Ctrl = (Ctrl & ~RESCAL_PHY2_RES200_SEL) | (OtherUsers ? 0 : RESCAL_CAL_EN);
    }

    MmioWrite32 (Phy->Res + RESCAL_CTRL, Ctrl);
    if (On) {
      MmioAnd32 (Phy->Res + RES200_CTRL, ~RES200_PHY2_MASK);
    } else {
      MmioOr32 (Phy->Res + RES200_CTRL, 0x33U << 16);
    }
  } else if (Phy->RextMode == REXT_MODE_V2) {
    OtherUsers = (Ctrl & (BIT5 | BIT4)) != 0;
    if (On) {
      Ctrl = (Ctrl & ~RESCAL_CAL_EN) | RESCAL_RES200_TRIM_SEL;
    } else {
      Ctrl = (Ctrl & ~RESCAL_RES200_TRIM_SEL) | (OtherUsers ? 0 : RESCAL_CAL_EN);
    }

    MmioWrite32 (Phy->Res + RESCAL_CTRL, Ctrl);
    if (On) {
      MmioAnd32 (Phy->Res + RES1_CTRL, ~RES1_RES200_TRIM_MASK);
    } else {
      MmioOr32 (Phy->Res + RES1_CTRL, 0xC8U << 8);
    }
  } else if (Phy->RextMode == REXT_MODE_PORT) {
    OtherUsers = (Ctrl & (BIT6 | BIT5 | BIT4 | RESCAL_RES200_TRIM_SEL) & ~(BIT4 << Phy->RextPort)) != 0;
    if (On) {
      Ctrl = (Ctrl & ~RESCAL_CAL_EN) | (BIT4 << Phy->RextPort);
    } else {
      Ctrl = (Ctrl & ~(BIT4 << Phy->RextPort)) | (OtherUsers ? 0 : RESCAL_CAL_EN);
    }

    MmioWrite32 (Phy->Res + RESCAL_CTRL, Ctrl);
    if (On) {
      MmioAnd32 (Phy->Res + RES200_CTRL, ~RES0_PORT_TRIM (Phy->RextPort));
    } else {
      MmioOr32 (Phy->Res + RES200_CTRL, RES0_PORT_TRIM_DEF (Phy->RextPort));
    }
  }
}

/**
  Vendor "phy_range" word into PHYTUNE (TXVREFTUNE, TXRISETUNE,
  TXPREEMPAMPTUNE, TXRESTUNE), as the BSP's USBC_Phyx_Write().
**/
STATIC
VOID
ApplyPhyRange (
  IN SUNXI_USB2_PHY  *Phy
  )
{
  UINT32  Tune;
  UINT32  Data;

  Data = Phy->PhyRange;
  Tune = MmioRead32 (Phy->U2 + U2_PHYTUNE) & ~((0xFU << 8) | (0x3U << 4) | 0xFU);
  Tune |= (Data & ~((0xFU << 4) | (0x3U << 8) | BIT10)) << 8;
  Tune |= Data & ~((0xFU << 6) | 0xFU | BIT10);
  Tune |= (Data & ~((0x3U << 4) | 0xFU | BIT10)) >> 6;
  MmioWrite32 (Phy->U2 + U2_PHYTUNE, Tune);
}

/**
  OTG PHY: route it to the peripheral (MUSB) or host (EHCI/OHCI)
  controller, force ID accordingly (no ID pin used by the firmware).
**/
STATIC
VOID
ApplyOtgMode (
  IN SUNXI_USB2_PHY  *Phy
  )
{
  UINT32   Iscr;
  BOOLEAN  Device;

  if (!Phy->Otg || ((Phy->Mode & (FDT_PHY_MODE_USB_HOST | FDT_PHY_MODE_USB_DEVICE)) == 0)) {
    return;
  }

  Device = (Phy->Mode & FDT_PHY_MODE_USB_DEVICE) != 0;
  Iscr   = MmioRead32 (Phy->U2 + U2_ISCR) & ~(ISCR_CHANGE_DETECT | ISCR_FORCE_ID_MASK);
  Iscr  |= ISCR_DPDM_PULLUP_EN | ISCR_ID_PULLUP_EN | (Device ? ISCR_FORCE_ID_HIGH : ISCR_FORCE_ID_LOW);
  MmioWrite32 (Phy->U2 + U2_ISCR, Iscr);
  if (Device) {
    MmioOr32 (Phy->U2 + U2_OTG_ROUTE, OTG_ROUTE_MUSB);
  } else {
    MmioAnd32 (Phy->U2 + U2_OTG_ROUTE, ~OTG_ROUTE_MUSB);
  }

  DEBUG ((DEBUG_INFO, "%a: %a: %a (ISCR 0x%x)\n", __func__, Phy->Path, Device ? "device" : "host",
    MmioRead32 (Phy->U2 + U2_ISCR)));
}

STATIC
EFI_STATUS
EFIAPI
Usb2PhySetMode (
  IN FDT_PHY_PROTOCOL  *This,
  IN UINT32            PhyPhandle,
  IN CONST UINT32      *Cells,
  IN UINT32            CellCount,
  IN UINT32            Mode
  )
{
  SUNXI_USB2_PHY  *Phy;

  Phy = PHY_FROM_PROTOCOL (This);
  if (!Phy->Otg) {
    return EFI_UNSUPPORTED;
  }

  Phy->Mode = Mode;
  if (Phy->On) {
    ApplyOtgMode (Phy);
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
Usb2PhyPower (
  IN FDT_PHY_PROTOCOL  *This,
  IN UINT32            PhyPhandle,
  IN CONST UINT32      *Cells,
  IN UINT32            CellCount,
  IN BOOLEAN           On
  )
{
  SUNXI_USB2_PHY  *Phy;
  INT32           Node;
  UINT32          Ext;
  EFI_STATUS      Status;

  Phy = PHY_FROM_PROTOCOL (This);
  if (Phy->On == On) {
    return EFI_SUCCESS;
  }

  Node = FdtPathOffset (Phy->Fdt, Phy->Path);
  if (On) {
    Status = FdtDeviceEnable (Phy->Fdt, Node);
    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  SetCalibration (Phy, On);
  Ext = Phy->PhyCtlSet;
  if (On) {
    MmioOr32 (Phy->U2 + U2_ISCR, ISCR_FORCE_VBUS_VALID);
    MmioWrite32 (Phy->U2 + U2_PHYCTL, (MmioRead32 (Phy->U2 + U2_PHYCTL) | Ext) & ~(PHYCTL_SIDDQ | (Phy->Otg ? PHYCTL_LOOPBACKENB : 0)));
    if (Phy->HasTune) {
      MmioWrite32 (Phy->U2 + U2_PHYTUNE, Phy->Tune);
    }

    if (Phy->PhyRange != MAX_UINT32) {
      ApplyPhyRange (Phy);
    }

    Phy->On = TRUE;
    ApplyOtgMode (Phy);
  } else {
    MmioAnd32 (Phy->U2 + U2_ISCR, ~ISCR_FORCE_VBUS_VALID);
    MmioWrite32 (Phy->U2 + U2_PHYCTL, (MmioRead32 (Phy->U2 + U2_PHYCTL) & ~Ext) | PHYCTL_SIDDQ);
    FdtDeviceEnableClocks (Phy->Fdt, Node, FALSE);
  }

  Phy->On = On;
  DEBUG ((DEBUG_INFO, "%a: %a %a (PHYCTL 0x%x)\n", __func__, Phy->Path, On ? "on" : "off",
    MmioRead32 (Phy->U2 + U2_PHYCTL)));
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
Usb2PhyReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUNXI_USB2_PHY  *Phy;
  UINT64          Base;
  UINT32          Phandle;
  EFI_HANDLE      Handle;
  EFI_STATUS      Status;

  Phandle = FdtDeviceGetPhandle (Fdt, Node);
  if ((Phandle == 0) || EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, NULL))) {
    return;
  }

  Phy = AllocateZeroPool (sizeof (*Phy));
  if (Phy == NULL) {
    return;
  }

  Phy->Fdt = Fdt;
  Phy->U2  = (UINTN)Base;
  FdtGetPath ((VOID *)Fdt, Node, Phy->Path, sizeof (Phy->Path));
  if ((FdtGetProp (Fdt, Node, "aw,rext_cal_bypass", NULL) == NULL) &&
      !EFI_ERROR (FdtHelperGetReg (Fdt, Node, 1, &Base, NULL)))
  {
    Phy->Res = (UINTN)Base;
    if (EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "aw,rext_mode", &Phy->RextMode))) {
      Phy->RextMode = 0;
    }

    if (!EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "allwinner,rescal-port", &Phy->RextPort)) && (Phy->RextPort <= 2)) {
      Phy->RextMode = REXT_MODE_PORT;
    }
  }

  Phy->HasTune      = !EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "aw,phy_tune_param", &Phy->Tune));
  if (EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "phy_range", &Phy->PhyRange))) {
    Phy->PhyRange = MAX_UINT32;
  }

  Phy->Otg = (UINTN)Context == 2;                     // "allwinner,sunxi-otg-phy"
  if ((UINTN)Context == 0) {                          // "allwinner,sunxi-plat-phy" (v1)
    Phy->PhyCtlSet = PHYCTL_OTGDISABLE | PHYCTL_VBUSVLDEXT;
  } else if (Phy->Otg) {
    Phy->PhyCtlSet = PHYCTL_VBUSVLDEXT;
  }

  Phy->Phy.Header.Revision = FDT_PROVIDER_REVISION;
  Phy->Phy.Header.Phandle  = Phandle;
  Phy->Phy.Power           = Usb2PhyPower;
  Phy->Phy.SetMode         = Usb2PhySetMode;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (&Handle, &gFdtPhyProtocolGuid, &Phy->Phy, NULL);
  DEBUG ((DEBUG_INFO, "%a: %a @ 0x%lx (rext mode %u%a): %r\n", __func__, Phy->Path, (UINT64)Phy->U2,
    Phy->RextMode, Phy->HasTune ? ", tuned" : "", Status));
}

EFI_STATUS
EFIAPI
SunxiUsb2PhyDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID   *Fdt;
  INT32  Node;
  UINTN  Match;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  for (Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, &Match);
       Node >= 0;
       Node = FdtHelperFindCompatible (Fdt, Node, mCompatibles, &Match))
  {
    if (FdtHelperIsAvailable (Fdt, Node)) {
      FdtDeviceWhenReady (Fdt, Node, Usb2PhyReady, (VOID *)Match);
    }
  }

  return EFI_SUCCESS;
}
