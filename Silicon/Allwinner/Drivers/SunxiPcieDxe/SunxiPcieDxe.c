/** @file
  Allwinner PCIe root complex ("allwinner,sunxi-pcie-v300-rc", A733): power,
  clocks, PHY, PERST#, DesignWare root port set-up, outbound iATU windows
  and link training. Hands the started controllers to the PCI host bridge
  (SUNXI_PCIE_HOST_PROTOCOL); config space goes through SunxiPciSegmentLib.

  Sequence from the vendor BSP (radxa/allwinner-bsp drivers/pcie:
  sunxi_pcie_plat_probe, sunxi_pcie_plat_hw_init, __sunxi_pcie_host_init,
  sunxi_pcie_host_setup_rc, sunxi_pcie_host_establish_link,
  sunxi_pcie_host_speed_change).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <IndustryStandard/Pci.h>
#include <IndustryStandard/SunxiPcie.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/SunxiPcieHost.h>

#define SUNXI_PCIE_MAX_HOSTS      4
#define SUNXI_PCIE_SLV_CLK_HZ     400000000ULL   // pcie_slv_clk_400m (v300)

#define PERST_ASSERT_US           100000         // vendor: PERST# low for 100 ms
#define LINK_WAIT_US              2000000        // vendor: 20 x 100 ms
#define LINK_POLL_US              1000
#define POST_LINK_US              100000         // PCIe CEM: 100 ms before config requests
#define SPEED_CHANGE_WAIT_US      20000

STATIC CONST CHAR8 *CONST  mCompatible[] = {
  "allwinner,sunxi-pcie-v300-rc",
  NULL
};

STATIC SUNXI_PCIE_HOST           mHosts[SUNXI_PCIE_MAX_HOSTS];
STATIC UINTN                     mHostCount;
STATIC UINTN                     mPending;
STATIC SUNXI_PCIE_HOST_PROTOCOL  mHostProtocol;

STATIC
VOID
DbiRoWrite (
  IN UINT64   Dbi,
  IN BOOLEAN  Enable
  )
{
  if (Enable) {
    MmioOr32 (Dbi + SUNXI_PCIE_MISC_CONTROL_1, SUNXI_PCIE_DBI_RO_WR_EN);
  } else {
    MmioAnd32 (Dbi + SUNXI_PCIE_MISC_CONTROL_1, ~(UINT32)SUNXI_PCIE_DBI_RO_WR_EN);
  }
}

/**
  Offset of the PCI Express capability of the root port, 0 if none.
**/
STATIC
UINT8
FindExpCap (
  IN UINT64  Dbi
  )
{
  UINT8  Ptr;
  UINTN  Guard;

  Ptr = MmioRead8 (Dbi + PCI_CAPBILITY_POINTER_OFFSET) & ~0x3;
  for (Guard = 0; (Ptr != 0) && (Guard < 48); Guard++) {
    if (MmioRead8 (Dbi + Ptr) == EFI_PCI_CAPABILITY_ID_PCIEXP) {
      return Ptr;
    }

    Ptr = MmioRead8 (Dbi + Ptr + 1) & ~0x3;
  }

  return 0;
}

STATIC
VOID
ProgramOutboundEx (
  IN UINT64  Dbi,
  IN UINTN   Index,
  IN UINT32  Type,
  IN UINT64  Cpu,
  IN UINT64  Pci,
  IN UINT64  Size,
  IN UINT32  Ctrl2
  )
{
  UINT64  Atu;
  UINTN   Retry;

  Atu = Dbi + SUNXI_PCIE_ATU_OB (Index);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_LOWER_BASE, (UINT32)Cpu);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_UPPER_BASE, (UINT32)RShiftU64 (Cpu, 32));
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_LIMIT, (UINT32)(Cpu + Size - 1));
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_LOWER_TARGET, (UINT32)Pci);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_UPPER_TARGET, (UINT32)RShiftU64 (Pci, 32));
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_CR1, Type);
  MmioWrite32 (Atu + SUNXI_PCIE_ATU_CR2, SUNXI_PCIE_ATU_ENABLE | Ctrl2);
  for (Retry = 0; Retry < 20; Retry++) {
    if ((MmioRead32 (Atu + SUNXI_PCIE_ATU_CR2) & SUNXI_PCIE_ATU_ENABLE) != 0) {
      return;
    }

    MicroSecondDelay (1000);
  }

  DEBUG ((DEBUG_WARN, "%a: outbound region %u not enabled\n", __func__, (UINT32)Index));
}

STATIC
VOID
ProgramOutbound (
  IN UINT64  Dbi,
  IN UINTN   Index,
  IN UINT32  Type,
  IN UINT64  Cpu,
  IN UINT64  Pci,
  IN UINT64  Size
  )
{
  ProgramOutboundEx (Dbi, Index, Type, Cpu, Pci, Size, 0);
}

/**
  Static ECAM over the config window (DWC iATU "CFG shift", the scheme of
  Linux pcie-designware-host.c dw_pcie_config_ecam_iatu): bus BusMin + 1
  type 0, the rest type 1, BDF taken from the address. Only device 0 of the
  root port's secondary bus is mapped (32 KiB): a type 0 request carries the
  device number to a link partner that does not check it, and an OS that
  sees bus BusMin + 1 as a root bus scans all 32 slots. The unmapped rest of
  that bus reads all ones (AMBA error response OKAY, PORT_LOGIC 0x8D0 bit 0
  clear). Needs the window 256 MiB aligned and the root port on bus 0.
**/
STATIC
BOOLEAN
SetupEcam (
  IN OUT SUNXI_PCIE_HOST  *Host,
  IN     UINT32           ObWindows
  )
{
  UINT64  Buses;

  if ((Host->BusMin != 0) || ((Host->Cfg.Cpu & (SUNXI_PCIE_ECAM_ALIGN - 1)) != 0) ||
      (Host->Cfg.Size < 3 * SUNXI_PCIE_ECAM_BUS_SIZE) || (ObWindows <= SUNXI_PCIE_ATU_REGION_FIRST_MEM))
  {
    return FALSE;
  }

  Buses = MIN (DivU64x32 (Host->Cfg.Size, SUNXI_PCIE_ECAM_BUS_SIZE), 256);
  if (Host->BusMax > Buses - 1) {
    Host->BusMax = (UINT8)(Buses - 1);
  }

  ProgramOutboundEx (
    Host->Dbi,
    SUNXI_PCIE_ATU_REGION_CFG,
    SUNXI_PCIE_ATU_TYPE_CFG0,
    Host->Cfg.Cpu + SUNXI_PCIE_ECAM_BUS_SIZE,
    0,
    SUNXI_PCIE_ECAM_DEVICE_SIZE,
    SUNXI_PCIE_ATU_CFG_SHIFT
    );
  ProgramOutboundEx (
    Host->Dbi,
    SUNXI_PCIE_ATU_REGION_CFG1,
    SUNXI_PCIE_ATU_TYPE_CFG1,
    Host->Cfg.Cpu + 2 * SUNXI_PCIE_ECAM_BUS_SIZE,
    0,
    ((UINT64)Host->BusMax - 1) * SUNXI_PCIE_ECAM_BUS_SIZE,
    SUNXI_PCIE_ATU_CFG_SHIFT
    );
  Host->Ecam = TRUE;
  DEBUG ((
    DEBUG_INFO,
    "SunxiPcie: segment %u ECAM @ 0x%lx, buses %u-%u (root port %u on DBI)\n",
    Host->Segment,
    Host->Cfg.Cpu,
    Host->BusMin + 1,
    Host->BusMax,
    Host->BusMin
    ));
  return TRUE;
}

/**
  Parse "ranges" (3 PCI address cells, parent address cells, 2 size cells)
  into the host's config / I/O / memory windows.
**/
STATIC
EFI_STATUS
ParseRanges (
  IN     CONST VOID       *Fdt,
  IN     INT32            Node,
  IN OUT SUNXI_PCIE_HOST  *Host
  )
{
  CONST UINT32       *Prop;
  INT32              Len;
  INT32              Parent;
  INT32              ParentCells;
  INT32              SizeCells;
  INT32              EntryCells;
  INT32              Index;
  UINT32             Flags;
  UINT64             Pci;
  UINT64             Cpu;
  UINT64             Size;
  INT32              Cell;
  SUNXI_PCIE_WINDOW  *Window;

  Parent      = FdtParentOffset (Fdt, Node);
  ParentCells = FdtAddressCells (Fdt, Parent);
  SizeCells   = FdtSizeCells (Fdt, Node);
  Prop        = FdtGetProp (Fdt, Node, "ranges", &Len);
  if ((Prop == NULL) || (ParentCells < 1) || (ParentCells > 2) || (SizeCells < 1) || (SizeCells > 2)) {
    return EFI_NOT_FOUND;
  }

  EntryCells = 3 + ParentCells + SizeCells;
  for (Index = 0; (Index + 1) * EntryCells * (INT32)sizeof (UINT32) <= Len; Index++) {
    CONST UINT32  *Entry;

    Entry = Prop + Index * EntryCells;
    Flags = Fdt32ToCpu (Entry[0]);
    Pci   = LShiftU64 (Fdt32ToCpu (Entry[1]), 32) | Fdt32ToCpu (Entry[2]);
    Cpu   = 0;
    for (Cell = 0; Cell < ParentCells; Cell++) {
      Cpu = LShiftU64 (Cpu, 32) | Fdt32ToCpu (Entry[3 + Cell]);
    }

    Size = 0;
    for (Cell = 0; Cell < SizeCells; Cell++) {
      Size = LShiftU64 (Size, 32) | Fdt32ToCpu (Entry[3 + ParentCells + Cell]);
    }

    FdtHelperTranslateAddress (Fdt, Parent, &Cpu);

    switch ((Flags >> 24) & 0x3) {
      case 0:
        Window = &Host->Cfg;
        break;
      case 1:
        Window = &Host->Io;
        break;
      default:
        if ((Cpu + Size > SIZE_4GB) || (Pci + Size > SIZE_4GB)) {
          Window = &Host->Mem64;
        } else if ((Flags & BIT30) != 0) {
          Window = &Host->PMem;
        } else {
          Window = &Host->Mem;
        }

        break;
    }

    if (Window->Size != 0) {
      DEBUG ((DEBUG_WARN, "%a: extra range 0x%x ignored\n", __func__, Flags));
      continue;
    }

    Window->Cpu  = Cpu;
    Window->Pci  = Pci;
    Window->Size = Size;
  }

  //
  // I/O: the vendor tree maps it 1:1 (PCI I/O address 0x21000000, Linux
  // style). Firmware and ACPI use ports 0..0xFFFF at the window start.
  //
  if (Host->Io.Size != 0) {
    Host->Io.Pci  = 0;
    Host->Io.Size = MIN (Host->Io.Size, SIZE_64KB);
  }

  return (Host->Cfg.Size != 0) && (Host->Mem.Size != 0) ? EFI_SUCCESS : EFI_NOT_FOUND;
}

STATIC
UINT32
GetU32 (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name,
  IN UINT32       Default
  )
{
  CONST UINT32  *Prop;
  INT32         Len;

  Prop = FdtGetProp (Fdt, Node, Name, &Len);
  return ((Prop != NULL) && (Len == sizeof (UINT32))) ? Fdt32ToCpu (*Prop) : Default;
}

/**
  sunxi_pcie_host_setup_rc: lanes / speed, root port header, outbound
  windows (MEM from region 1, then I/O).
**/
STATIC
VOID
SetupRootPort (
  IN SUNXI_PCIE_HOST  *Host,
  IN UINT32           Lanes,
  IN UINT32           Gen,
  IN UINT32           ObWindows
  )
{
  UINT64  Dbi;
  UINT8   Exp;
  UINT32  Val;
  UINTN   Atu;

  Dbi = Host->Dbi;
  DbiRoWrite (Dbi, TRUE);

  //
  // Config space: static ECAM where the window allows it (regions 0 and 1),
  // else region 0 re-targeted per access (SunxiPciSegmentLib). Done first:
  // it may lower BusMax, which the bus numbers below use.
  //
  SetupEcam (Host, ObWindows);

  //
  // Target / supported link speed (LNKCTL2.TLS, LNKCAP.SLS)
  //
  Exp = FindExpCap (Dbi);
  if ((Exp != 0) && (Gen >= 1) && (Gen <= 4)) {
    Val = MmioRead32 (Dbi + Exp + 0x30);    // Link Control 2
    MmioWrite32 (Dbi + Exp + 0x30, (Val & ~0xFU) | Gen);
    Val = MmioRead32 (Dbi + Exp + 0x0C);    // Link Capabilities
    MmioWrite32 (Dbi + Exp + 0x0C, (Val & ~0xFU) | Gen);
  }

  MmioAndThenOr32 (Dbi + SUNXI_PCIE_PORT_LINK_CONTROL, ~SUNXI_PCIE_LINK_MODE_MASK, SUNXI_PCIE_LINK_MODE_LANES (Lanes));
  MmioAndThenOr32 (Dbi + SUNXI_PCIE_LINK_WIDTH_SPEED_CTRL, ~SUNXI_PCIE_LINK_WIDTH_MASK, SUNXI_PCIE_LINK_WIDTH (Lanes));

  //
  // Root port: no BAR of its own in use, INTA, bus numbers, command
  //
  MmioWrite32 (Dbi + PCI_BASE_ADDRESSREG_OFFSET, 0x4);
  MmioWrite32 (Dbi + PCI_BASE_ADDRESSREG_OFFSET + 4, 0);
  MmioAndThenOr32 (Dbi + PCI_INT_LINE_OFFSET, 0xFFFF00FF, 0x00000100);
  MmioAndThenOr32 (
    Dbi + PCI_BRIDGE_PRIMARY_BUS_REGISTER_OFFSET,
    0xFF000000,
    ((UINT32)Host->BusMax << 16) | ((UINT32)(Host->BusMin + 1) << 8) | Host->BusMin
    );
  MmioAndThenOr32 (
    Dbi + PCI_COMMAND_OFFSET,
    0xFFFF0000,
    EFI_PCI_COMMAND_IO_SPACE | EFI_PCI_COMMAND_MEMORY_SPACE | EFI_PCI_COMMAND_BUS_MASTER | EFI_PCI_COMMAND_SERR
    );

  //
  // Outbound windows. Region 0 is the config window (SunxiPciSegmentLib).
  //
  Atu = SUNXI_PCIE_ATU_REGION_FIRST_MEM;
  if (Host->Mem.Size != 0) {
    ProgramOutbound (Dbi, Atu++, SUNXI_PCIE_ATU_TYPE_MEM, Host->Mem.Cpu, Host->Mem.Pci, Host->Mem.Size);
  }

  if ((Host->PMem.Size != 0) && (Atu < ObWindows)) {
    ProgramOutbound (Dbi, Atu++, SUNXI_PCIE_ATU_TYPE_MEM, Host->PMem.Cpu, Host->PMem.Pci, Host->PMem.Size);
  }

  if ((Host->Mem64.Size != 0) && (Atu < ObWindows)) {
    ProgramOutbound (Dbi, Atu++, SUNXI_PCIE_ATU_TYPE_MEM, Host->Mem64.Cpu, Host->Mem64.Pci, Host->Mem64.Size);
  }

  if ((Host->Io.Size != 0) && (Atu < ObWindows)) {
    ProgramOutbound (Dbi, Atu++, SUNXI_PCIE_ATU_TYPE_IO, Host->Io.Cpu, Host->Io.Pci, Host->Io.Size);
  }

  MmioWrite32 (Dbi + PCI_BASE_ADDRESSREG_OFFSET, 0);

  //
  // Class code: PCI-to-PCI bridge
  //
  MmioWrite16 (Dbi + PCI_CLASSCODE_OFFSET + 1, (PCI_CLASS_BRIDGE << 8) | PCI_CLASS_BRIDGE_P2P);
  DbiRoWrite (Dbi, FALSE);

  MmioOr32 (Dbi + SUNXI_PCIE_LINK_WIDTH_SPEED_CTRL, SUNXI_PCIE_SPEED_CHANGE);
}

STATIC
BOOLEAN
LinkIsUp (
  IN UINT64  Dbi
  )
{
  return (MmioRead32 (Dbi + SUNXI_PCIE_APP_LINK_STAT) & SUNXI_PCIE_LINK_UP) == SUNXI_PCIE_LINK_UP;
}

/**
  sunxi_pcie_host_speed_change: retrain towards Gen, report the result.
**/
STATIC
VOID
SpeedChange (
  IN SUNXI_PCIE_HOST  *Host,
  IN UINT32           Gen
  )
{
  UINT64  Dbi;
  UINT8   Exp;
  UINT16  Status;
  UINTN   Waited;

  Dbi = Host->Dbi;
  Exp = FindExpCap (Dbi);
  if (Exp == 0) {
    return;
  }

  DbiRoWrite (Dbi, TRUE);
  MmioAndThenOr32 (Dbi + Exp + 0x30, ~0xFU, Gen);
  MmioAnd32 (Dbi + SUNXI_PCIE_LINK_WIDTH_SPEED_CTRL, ~(UINT32)SUNXI_PCIE_SPEED_CHANGE);
  MmioOr32 (Dbi + SUNXI_PCIE_LINK_WIDTH_SPEED_CTRL, SUNXI_PCIE_SPEED_CHANGE);
  for (Waited = 0; Waited < SPEED_CHANGE_WAIT_US; Waited += 100) {
    if ((MmioRead32 (Dbi + SUNXI_PCIE_LINK_WIDTH_SPEED_CTRL) & SUNXI_PCIE_SPEED_CHANGE) == 0) {
      break;
    }

    MicroSecondDelay (100);
  }

  DbiRoWrite (Dbi, FALSE);

  //
  // Let the retrain settle before reporting (LNKSTA.LT clear).
  //
  for (Waited = 0; Waited < LINK_WAIT_US; Waited += LINK_POLL_US) {
    Status = MmioRead16 (Dbi + Exp + 0x12);
    if (((Status & BIT11) == 0) && LinkIsUp (Dbi)) {
      break;
    }

    MicroSecondDelay (LINK_POLL_US);
  }

  Status = MmioRead16 (Dbi + Exp + 0x12);
  DEBUG ((
    DEBUG_INFO,
    "SunxiPcie: segment %u link Gen%u x%u (target Gen%u)\n",
    Host->Segment,
    Status & 0xF,
    (Status >> 4) & 0x3F,
    Gen
    ));
}

STATIC
VOID
SetGpio (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name,
  IN BOOLEAN      Value
  )
{
  FDT_DEVICE_GPIO  Gpio;

  if (!EFI_ERROR (FdtDeviceGetGpio (Fdt, Node, Name, 0, &Gpio))) {
    Gpio.Provider->SetDirection (Gpio.Provider, Gpio.Cells, Gpio.CellCount, FdtGpioOutput, Value);
  }
}

/**
  The OS sees an ECAM host from the root port's secondary bus down (ACPI
  _BBN BusMin + 1, MCFG); the root port itself is not in the ECAM and is
  left as the firmware sets it here: forwarding every bus and the whole
  32-bit memory window, whatever PciBusDxe narrowed them to.
**/
STATIC
VOID
EFIAPI
OpenRootPorts (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINTN            Index;
  SUNXI_PCIE_HOST  *Host;
  UINT32           Base;
  UINT32           Limit;

  for (Index = 0; Index < mHostCount; Index++) {
    Host = &mHosts[Index];
    if (!Host->Ecam || !Host->LinkUp) {
      continue;
    }

    MmioWrite8 (Host->Dbi + PCI_BRIDGE_SUBORDINATE_BUS_REGISTER_OFFSET, Host->BusMax);
    Base  = (UINT32)RShiftU64 (Host->Mem.Pci, 16) & 0xFFF0;
    Limit = (UINT32)RShiftU64 (Host->Mem.Pci + Host->Mem.Size - 1, 16) & 0xFFF0;
    MmioWrite32 (Host->Dbi + OFFSET_OF (PCI_TYPE01, Bridge.MemoryBase), (Limit << 16) | Base);
  }
}

STATIC
VOID
PublishHosts (
  VOID
  )
{
  EFI_EVENT   Event;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;
  UINTN       Index;

  if (mHostCount == 0) {
    return;
  }

  //
  // ArmPciCpuIo2Dxe: I/O port n is CPU address PcdPciIoTranslation + n.
  // One I/O window can be served (the first host's).
  //
  for (Index = 0; Index < mHostCount; Index++) {
    if (mHosts[Index].Io.Size != 0) {
      PcdSet64S (PcdPciIoTranslation, mHosts[Index].Io.Cpu - mHosts[Index].Io.Pci);
      break;
    }
  }

  mHostProtocol.Count = mHostCount;
  mHostProtocol.Hosts = mHosts;
  Handle              = NULL;
  Status              = gBS->InstallMultipleProtocolInterfaces (&Handle, &gSunxiPcieHostProtocolGuid, &mHostProtocol, NULL);
  DEBUG ((DEBUG_INFO, "SunxiPcie: %u host(s) published: %r\n", (UINT32)mHostCount, Status));
  gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_NOTIFY, OpenRootPorts, NULL, &Event);
}

STATIC
VOID
EFIAPI
PcieReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  SUNXI_PCIE_HOST  *Host;
  CHAR8            Path[64];
  UINT64           Base;
  UINT32           Lanes;
  UINT32           Gen;
  UINT32           ObWindows;
  CONST UINT32     *Prop;
  INT32            Len;
  UINTN            Waited;
  EFI_STATUS       Status;

  FdtGetPath ((VOID *)Fdt, Node, Path, sizeof (Path));
  if (mHostCount >= SUNXI_PCIE_MAX_HOSTS) {
    goto Done;
  }

  Host = &mHosts[mHostCount];
  ZeroMem (Host, sizeof (*Host));
  Status = FdtHelperGetReg (Fdt, Node, 0, &Base, NULL);
  if (!EFI_ERROR (Status)) {
    Host->Dbi = Base;
    Status    = ParseRanges (Fdt, Node, Host);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: bad \"reg\" / \"ranges\"\n", __func__, Path));
    goto Done;
  }

  Host->Segment = GetU32 (Fdt, Node, "linux,pci-domain", (UINT32)mHostCount);
  Host->BusMin  = 0;
  Host->BusMax  = 0xFF;
  Prop          = FdtGetProp (Fdt, Node, "bus-range", &Len);
  if ((Prop != NULL) && (Len == 2 * sizeof (UINT32))) {
    Host->BusMin = (UINT8)Fdt32ToCpu (Prop[0]);
    Host->BusMax = (UINT8)Fdt32ToCpu (Prop[1]);
  }

  Lanes     = GetU32 (Fdt, Node, "num-lanes", 1);
  Gen       = GetU32 (Fdt, Node, "max-link-speed", 1);
  ObWindows = GetU32 (Fdt, Node, "num-ob-windows", 8);
  if ((Lanes != 1) && (Lanes != 2) && (Lanes != 4)) {
    Lanes = 1;
  }

  //
  // sunxi_pcie_plat_hw_init: supplies, resets, clocks (slave AXI at 400 MHz),
  // then the combo PHY. PERST# asserted while all that settles.
  //
  SetGpio (Fdt, Node, "reset", FALSE);
  FdtDeviceSetClockRate (Fdt, Node, "pclk_slv", SUNXI_PCIE_SLV_CLK_HZ);
  Status = FdtDeviceEnable (Fdt, Node);
  if (!EFI_ERROR (Status)) {
    Status = FdtDevicePhyPower (Fdt, Node, NULL, TRUE);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: %a: power-up: %r\n", __func__, Path, Status));
    goto Done;
  }

  SetGpio (Fdt, Node, "wake", TRUE);

  //
  // __sunxi_pcie_host_init: LTSSM off, root port set-up, PERST# pulse,
  // LTSSM on, wait for the link, retrain to max-link-speed.
  //
  MmioAnd32 (Host->Dbi + SUNXI_PCIE_APP_LTSSM_CTRL, ~(UINT32)SUNXI_PCIE_LTSSM_ENABLE);
  DEBUG ((
    DEBUG_INFO,
    "%a: %a: DesignWare %08x, LTSSM_CTRL 0x%x, lanes %u, Gen%u\n",
    __func__,
    Path,
    MmioRead32 (Host->Dbi + PCI_VENDOR_ID_OFFSET),
    MmioRead32 (Host->Dbi + SUNXI_PCIE_APP_LTSSM_CTRL),
    Lanes,
    Gen
    ));
  SetupRootPort (Host, Lanes, Gen, ObWindows);
  MicroSecondDelay (PERST_ASSERT_US);
  SetGpio (Fdt, Node, "reset", TRUE);

  MmioOr32 (Host->Dbi + SUNXI_PCIE_APP_LTSSM_CTRL, SUNXI_PCIE_LTSSM_ENABLE);
  for (Waited = 0; Waited < LINK_WAIT_US; Waited += LINK_POLL_US) {
    if (LinkIsUp (Host->Dbi)) {
      Host->LinkUp = TRUE;
      break;
    }

    MicroSecondDelay (LINK_POLL_US);
  }

  if (Host->LinkUp) {
    DEBUG ((DEBUG_INFO, "%a: %a: link up after %u ms\n", __func__, Path, (UINT32)(Waited / 1000)));
    if (Gen > 1) {
      SpeedChange (Host, Gen);
    }

    MicroSecondDelay (POST_LINK_US);
  } else {
    DEBUG ((
      DEBUG_WARN,
      "%a: %a: no link (LINK_STAT 0x%x)\n",
      __func__,
      Path,
      MmioRead32 (Host->Dbi + SUNXI_PCIE_APP_LINK_STAT)
      ));
  }

  mHostCount++;

Done:
  if (--mPending == 0) {
    PublishHosts ();
  }
}

EFI_STATUS
EFIAPI
SunxiPcieDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID   *Fdt;
  INT32  Node;
  INT32  Nodes[SUNXI_PCIE_MAX_HOSTS];
  UINTN  Count;
  UINTN  Index;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  Count = 0;
  for (Node = FdtHelperFindCompatible (Fdt, -1, mCompatible, NULL);
       (Node >= 0) && (Count < SUNXI_PCIE_MAX_HOSTS);
       Node = FdtHelperFindCompatible (Fdt, Node, mCompatible, NULL))
  {
    if (FdtHelperIsAvailable (Fdt, Node)) {
      Nodes[Count++] = Node;
    }
  }

  if (Count == 0) {
    return EFI_NOT_FOUND;
  }

  //
  // Every callback counts down; the last one publishes the hosts.
  //
  mPending = Count;
  for (Index = 0; Index < Count; Index++) {
    FdtDeviceWhenReady (Fdt, Nodes[Index], PcieReady, NULL);
  }

  return EFI_SUCCESS;
}
