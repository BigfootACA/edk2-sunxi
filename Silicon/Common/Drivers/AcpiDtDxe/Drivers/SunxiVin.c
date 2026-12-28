/** @file
  Allwinner A733 CSIC / VIN MIPI CSI-2 camera (\_SB.CAM0, RADXA930) for
  sunxi_vin_camera.

  Probes the configured I2C camera sensor (for example a Sony IMX214,
  with its PWDN and RESET pins and a 24 MHz MCLK) before powering PCK_VI or
  publishing RADXA930. If no sensor responds on I2C, MCLK1 and the sensor GPIOs
  are shut back down and RADXA930 is omitted (zero impact on boards without a
  camera attached).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PrintLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/FdtProvider.h>
#include "Sunxi.h"
#include "AmlCode.h"

#define VIN_HID              "RADXA930"
#define VIN_NAME             "CAM0"

#define CCU_AHB_GATE         0x05C0    // bit 2: VID_IN AHB
#define CCU_MBUS_MAT_GATE    0x05E0    // bit 24: VID_IN MBUS
#define CCU_MBUS_GATE_EN     0x05E4    // bit 8: CSI_MBUS, bit 9: ISP_MBUS
#define CCU_AHB_MASTER_KEY   0x010000FFu
#define CCU_MBUS_MASTER_KEY  0x41055800u
#define CCU_MBUS_GATE_KEY    0x00040302u
#define CCU_CSI_MCLK0_REG    0x1800    // MCLK0..2 at 0x1800 + id*4; [31] gate, [26:24] 0=sys24M
#define CCU_CSI_MCLK_COUNT   3
#define CCU_CSI_CLK_REG      0x1840    // [31] gate, [26:24] 4=peri0-600m, M=0 -> 600 MHz
#define CCU_CSI_BGR_REG      0x1844    // [16] RST_BUS_CSI, [0] CLK_BUS_CSI
#define CCU_ISP_CLK_REG      0x1860    // [31] gate, [26:24] 3=peri0-600m, M=0 -> 600 MHz
#define CCU_VIDEO_IN_BGR_REG 0x1884    // [16] RST_BUS_VIDEO_IN

#define PCK_VI_OFFSET        0x0000    // PPU of power domain 0 (SUN60IW2_PCK_VI)
#define PPU_PWSR             0x0008
#define PPU_PWSR_ON          0x8
#define PCK_DOMAIN_VI        0

#define CSIC_CCU_MODE_REG          0x000
#define CSIC_CCU_PARSER_CLK_EN_REG 0x004
#define CSIC_CCU_ISP_CLK_EN_REG    0x008
#define CSIC_CCU_POST0_CLK_EN_REG  0x00C
#define CSIC_CCU_POST1_CLK_EN_REG  0x010

#define CSIC_TOP_EN_REG            0x000
#define CSIC_TOP_MBUS_REQ_MAX_REG  0x0F0
#define CSIC_TOP_FEATURE_REG       0x1F0
#define CSIC_TOP_VER_REG           0x1F4

#define ISP600_TOP_CFG0_REG        0x000
#define ISP600_VER_CFG_REG         0x010
#define ISP600_MAX_WIDTH_REG       0x014
#define ISP600_MODULE_FET_REG      0x018

#define VIPP200_TOP_EN_REG         0x000
#define VIPP200_VER_REG            0x008
#define VIPP200_FEATURE_REG        0x00C

#define IMX214_REG_MODEL_ID_HI     0x0016
#define IMX214_REG_MODEL_ID_LO     0x0017
#define IMX214_CHIP_ID             0x0214
#define IMX219_REG_MODEL_ID_HI     0x0000
#define IMX219_REG_MODEL_ID_LO     0x0001
#define IMX219_CHIP_ID             0x0219
#define IMX415_REG_SENSOR_INFO_LO  0x3F12
#define IMX415_REG_SENSOR_INFO_HI  0x3F13
#define IMX415_CHIP_ID             0x0514

STATIC
INT32
ResolveSensorTwiNode (
  IN CONST VOID  *Fdt,
  IN INT32       VinNode,
  IN INT32       SensorNode
  )
{
  UINT64       TwiPhandle;
  UINT64       CciId;
  INT32        SymbolsNode;
  CONST CHAR8  *Path;
  CHAR8        SymName[16];

  if (!EFI_ERROR (AcpiDtGetInteger (Fdt, VinNode, "edk2,sensor-twi", &TwiPhandle))) {
    return AcpiDtNodeByPhandle (Fdt, (UINT32)TwiPhandle);
  }

  if (!EFI_ERROR (AcpiDtGetInteger (Fdt, SensorNode, "sensor0_twi_cci_id", &CciId))) {
    AsciiSPrint (SymName, sizeof (SymName), "twi%lu", CciId);
    SymbolsNode = FdtPathOffset (Fdt, "/__symbols__");
    if (SymbolsNode >= 0) {
      Path = FdtGetProp (Fdt, SymbolsNode, SymName, NULL);
      if (Path != NULL) {
        return FdtPathOffset (Fdt, Path);
      }
    }

    return AcpiDtNodeByAlias (Fdt, SymName);
  }

  return -1;
}

STATIC
BOOLEAN
VinRegValid (
  IN UINT64  Base,
  IN UINT64  Size
  )
{
  return (Size != 0) && (Base <= MAX_UINT32) && (Size <= MAX_UINT32 - Base);
}

STATIC
EFI_STATUS
FindRegBase (
  IN  CONST VOID   *Fdt,
  IN  CONST CHAR8  *Compatible,
  IN  UINT64       MinSize,
  OUT UINTN        *Base
  )
{
  INT32   Node;
  UINT64  Reg, Size;

  Node = FdtNodeOffsetByCompatible (Fdt, -1, Compatible);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Reg, &Size)) || (Size < MinSize)) {
    return EFI_NOT_FOUND;
  }

  *Base = (UINTN)Reg;
  return EFI_SUCCESS;
}

STATIC
FDT_I2C_BUS_PROTOCOL *
FindI2cBus (
  IN CONST VOID  *Fdt,
  IN INT32       TwiNode
  )
{
  EFI_HANDLE            *Handles = NULL;
  UINTN                 Count = 0;
  UINTN                 Index;
  CHAR8                 TargetPath[128];
  FDT_I2C_BUS_PROTOCOL  *Found = NULL;

  if (FdtGetPath ((VOID *)Fdt, TwiNode, TargetPath, sizeof (TargetPath)) != 0) {
    return NULL;
  }

  if (EFI_ERROR (gBS->LocateHandleBuffer (ByProtocol, &gFdtI2cBusProtocolGuid, NULL, &Count, &Handles))) {
    return NULL;
  }

  for (Index = 0; Index < Count; Index++) {
    FDT_I2C_BUS_PROTOCOL  *Bus = NULL;
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gFdtI2cBusProtocolGuid, (VOID **)&Bus)) &&
        (Bus != NULL) && (Bus->Path != NULL) && (AsciiStrCmp (Bus->Path, TargetPath) == 0))
    {
      Found = Bus;
      break;
    }
  }

  FreePool (Handles);
  return Found;
}

STATIC
EFI_STATUS
SensorReadReg16 (
  IN  FDT_I2C_BUS_PROTOCOL  *Bus,
  IN  UINT16                Addr7,
  IN  UINT16                Reg,
  OUT UINT8                 *Val
  )
{
  UINT8  Buf[2];

  Buf[0] = (UINT8)(Reg >> 8);
  Buf[1] = (UINT8)(Reg & 0xFF);
  return Bus->Transfer (Bus, Addr7, Buf, sizeof (Buf), Val, 1);
}

STATIC
INT32
FindEnabledChildByPrefix (
  IN CONST VOID   *Fdt,
  IN INT32        Parent,
  IN CONST CHAR8  *Compatible,
  IN UINT32       WantDeviceId
  )
{
  INT32   Child;
  UINT64  DevId;

  fdt_for_each_subnode (Child, Fdt, Parent) {
    if (!AcpiDtIsEnabled (Fdt, Child) || !AcpiDtIsCompatible (Fdt, Child, Compatible)) {
      continue;
    }

    DevId = 0;
    (void)AcpiDtGetInteger (Fdt, Child, "device_id", &DevId);
    if ((UINT32)DevId == WantDeviceId) {
      return Child;
    }
  }

  return -1;
}

STATIC
VOID
VinAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  CONST VOID              *Fdt = Context->Fdt;
  INT32                   SensorNode, TwiNode, MipiNode, CsiNode, VincNode, IspNode, VippNode;
  UINT64                  TwiAddr8 = 0, MclkId = 1, MipiSel = 1, CsiSel = 1, BusHz = 100000;
  UINT64                  TopBase, TopSize, CcuWinBase, CcuWinSize, MipiTopBase, MipiTopSize;
  UINT64                  MipiPhyBase, MipiPhySize, MipiPortBase, MipiPortSize;
  UINT64                  CsiBase, CsiSize, DmaBase, DmaSize;
  UINT64                  IspBase = 0, IspSize = 0, VippBase = 0, VippSize = 0;
  BOOLEAN                 HaveIsp = FALSE, HaveVipp = FALSE;
  UINTN                   CcuBase = 0, PckBase = 0;
  FDT_REGULATOR_PROTOCOL  *Supply = NULL;
  FDT_DEVICE_GPIO         PwdnGpio, ResetGpio;
  BOOLEAN                 HavePwdn = FALSE, HaveReset = FALSE;
  BOOLEAN                 MclkPinctrlSet = FALSE, MclkEnabled = FALSE;
  BOOLEAN                 ClocksEnabled = FALSE, PckPoweredByUs = FALSE;
  FDT_I2C_BUS_PROTOCOL    *I2cBus;
  UINT8                   IdHi = 0, IdLo = 0;
  UINT16                  ChipId = 0, ExpectedChipId = IMX214_CHIP_ID, Addr7;
  CONST CHAR8             *Mname;
  CONST CHAR8             *SensorCompat = "sony,imx214";
  UINT32                  SensorLanes = 4;
  EFI_STATUS              Status;
  UINT32                  Pwsr;
  CONST CHAR8             *TwiAcpiPath, *GpioAcpiPath;
  CONST UINT32            *Cells;
  INT32                   Len, PioNode;
  UINT32                  PwdnPin = 0, ResetPin = 0;
  AML_BUFFER              Device, Resources, Extra;
  UINTN                   Count = 0;

  if (Index != 0) {
    return;
  }

  // Locate enabled sensor0 child and its TWI bus
  SensorNode = FindEnabledChildByPrefix (Fdt, Node, "allwinner,sunxi-sensor", 0);
  if (SensorNode < 0) {
    return;
  }

  TwiNode = ResolveSensorTwiNode (Fdt, Node, SensorNode);
  if ((TwiNode < 0) || !AcpiDtIsEnabled (Fdt, TwiNode)) {
    DEBUG ((DEBUG_WARN, "%a: sensor TWI node disabled/missing; CAM0 not published\n", __func__));
    return;
  }

  Mname = fdt_getprop (Fdt, SensorNode, "sensor0_mname", NULL);
  if ((Mname == NULL) || (AsciiStrStr (Mname, "imx214") != NULL)) {
    SensorCompat   = "sony,imx214";
    ExpectedChipId = IMX214_CHIP_ID;
    SensorLanes    = 4;
  } else if (AsciiStrStr (Mname, "imx219") != NULL) {
    SensorCompat   = "sony,imx219";
    ExpectedChipId = IMX219_CHIP_ID;
    SensorLanes    = 2;
  } else if (AsciiStrStr (Mname, "imx415") != NULL) {
    SensorCompat   = "sony,imx415";
    ExpectedChipId = IMX415_CHIP_ID;
    SensorLanes    = 4;
  } else {
    DEBUG ((DEBUG_INFO, "%a: unsupported sensor0_mname \"%a\"; CAM0 not published\n", __func__, Mname));
    return;
  }

  (void)AcpiDtGetInteger (Fdt, SensorNode, "sensor0_twi_addr", &TwiAddr8);
  (void)AcpiDtGetInteger (Fdt, SensorNode, "sensor0_mclk_id", &MclkId);
  if (MclkId >= CCU_CSI_MCLK_COUNT) {
    DEBUG ((DEBUG_ERROR, "%a: sensor0_mclk_id %llu out of range (max %u); CAM0 not published\n",
      __func__, MclkId, CCU_CSI_MCLK_COUNT - 1));
    return;
  }

  if (TwiAddr8 == 0) {
    TwiAddr8 = 0x20;
  }

  Addr7 = (UINT16)(TwiAddr8 >> 1);
  (void)AcpiDtGetInteger (Fdt, TwiNode, "clock-frequency", &BusHz);
  if (BusHz == 0) {
    BusHz = 100000;
  }

  if (EFI_ERROR (FindRegBase (Fdt, "allwinner,sun60iw2-ccu", CCU_VIDEO_IN_BGR_REG + 4, &CcuBase)) ||
      EFI_ERROR (FindRegBase (Fdt, "allwinner,sun60iw2-pck", PCK_VI_OFFSET + PPU_PWSR + 4, &PckBase)))
  {
    DEBUG ((DEBUG_ERROR, "%a: CCU/PCK not found; CAM0 not published\n", __func__));
    return;
  }

  // Enable the 1.8 V supply of the camera pins and bus. It stays on when no
  // sensor answers: the rail can feed other parts of the board (PCIe) as well.
  if (!EFI_ERROR (FdtDeviceGetSupply (Fdt, Node, "vind_mclkpin", &Supply)) && (Supply != NULL)) {
    (void)Supply->SetVoltage (Supply, 1800000);
    (void)Supply->Enable (Supply, TRUE);

    MicroSecondDelay (5000);
  }

  // Configure MCLK pin and sensor PWDN / RESET GPIOs
  if (!EFI_ERROR (FdtDeviceSetPinctrlState (
                    Fdt,
                    Node,
                    (MclkId == 0) ? "mclk0-default" : (MclkId == 2) ? "mclk2-default" : "mclk1-default"
                    )))
  {
    MclkPinctrlSet = TRUE;
  }

  if (!EFI_ERROR (FdtDeviceGetGpio (Fdt, SensorNode, "sensor0_pwdn", 0, &PwdnGpio))) {
    HavePwdn = TRUE;
    PwdnGpio.Provider->SetDirection (PwdnGpio.Provider, PwdnGpio.Cells, PwdnGpio.CellCount, FdtGpioOutput, FALSE);
  }

  if (!EFI_ERROR (FdtDeviceGetGpio (Fdt, SensorNode, "sensor0_reset", 0, &ResetGpio))) {
    HaveReset = TRUE;
    // RESET is GPIO_ACTIVE_LOW in DT, so logical TRUE = asserted (physical LOW)
    ResetGpio.Provider->SetDirection (ResetGpio.Provider, ResetGpio.Cells, ResetGpio.CellCount, FdtGpioOutput, TRUE);
  }

  MicroSecondDelay (2000);

  // Enable 24 MHz MCLK (sys24M, M=0, N=0)
  MmioWrite32 (CcuBase + CCU_CSI_MCLK0_REG + (UINTN)MclkId * 4, BIT31);
  MclkEnabled = TRUE;
  MicroSecondDelay (10000);

  // Release PWDN (physical HIGH) and RESET (logical FALSE = physical HIGH)
  if (HavePwdn) {
    PwdnGpio.Provider->Set (PwdnGpio.Provider, PwdnGpio.Cells, PwdnGpio.CellCount, TRUE);
  }

  if (HaveReset) {
    ResetGpio.Provider->Set (ResetGpio.Provider, ResetGpio.Cells, ResetGpio.CellCount, FALSE);
  }

  MicroSecondDelay (30000);

  // Probe sensor on I2C bus
  I2cBus = FindI2cBus (Fdt, TwiNode);
  if (I2cBus == NULL) {
    DEBUG ((DEBUG_WARN, "%a: I2C bus protocol for sensor not ready; CAM0 not published\n", __func__));
    goto FailOff;
  }

  if (ExpectedChipId == IMX219_CHIP_ID) {
    Status = SensorReadReg16 (I2cBus, Addr7, IMX219_REG_MODEL_ID_HI, &IdHi);
    if (!EFI_ERROR (Status)) {
      Status = SensorReadReg16 (I2cBus, Addr7, IMX219_REG_MODEL_ID_LO, &IdLo);
    }

    ChipId = ((UINT16)IdHi << 8) | IdLo;
  } else if (ExpectedChipId == IMX415_CHIP_ID) {
    Status = SensorReadReg16 (I2cBus, Addr7, IMX415_REG_SENSOR_INFO_LO, &IdLo);
    if (!EFI_ERROR (Status)) {
      Status = SensorReadReg16 (I2cBus, Addr7, IMX415_REG_SENSOR_INFO_HI, &IdHi);
    }

    ChipId = (((UINT16)IdHi << 8) | IdLo) & 0x0FFFU;
  } else {
    Status = SensorReadReg16 (I2cBus, Addr7, IMX214_REG_MODEL_ID_HI, &IdHi);
    if (!EFI_ERROR (Status)) {
      Status = SensorReadReg16 (I2cBus, Addr7, IMX214_REG_MODEL_ID_LO, &IdLo);
    }

    ChipId = ((UINT16)IdHi << 8) | IdLo;
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "%a: no camera sensor at I2C 0x%02x (%r); CAM0 not published\n", __func__, Addr7, Status));
    goto FailOff;
  }

  DEBUG ((DEBUG_INFO, "%a: camera sensor %a detected at I2C 0x%02x: chip_id=0x%04x\n",
    __func__, SensorCompat, Addr7, ChipId));
  if (ChipId != ExpectedChipId) {
    DEBUG ((DEBUG_WARN, "%a: unexpected sensor ID 0x%04x (expected 0x%04x); CAM0 not published\n",
      __func__, ChipId, ExpectedChipId));
    goto FailOff;
  }

  // Resolve VIN sub-nodes (vinc00, mipi1, csi1)
  VincNode = FindEnabledChildByPrefix (Fdt, Node, "allwinner,sunxi-vin-core", 0);
  if (VincNode < 0) {
    DEBUG ((DEBUG_ERROR, "%a: no enabled vinc00; CAM0 not published\n", __func__));
    goto FailOff;
  }

  (void)AcpiDtGetInteger (Fdt, VincNode, "vinc0_mipi_sel", &MipiSel);
  (void)AcpiDtGetInteger (Fdt, VincNode, "vinc0_csi_sel", &CsiSel);
  if ((MipiSel >= 4) || (CsiSel >= 4)) {
    DEBUG ((DEBUG_ERROR, "%a: mipi%llu or csi%llu out of range; CAM0 not published\n", __func__, MipiSel, CsiSel));
    goto FailOff;
  }

  MipiNode = FindEnabledChildByPrefix (Fdt, Node, "allwinner,sunxi-mipi", (UINT32)MipiSel);
  CsiNode  = FindEnabledChildByPrefix (Fdt, Node, "allwinner,sunxi-csi", (UINT32)CsiSel);
  if ((MipiNode < 0) || (CsiNode < 0)) {
    DEBUG ((DEBUG_ERROR, "%a: missing mipi%u or csi%u; CAM0 not published\n", __func__, (UINT32)MipiSel, (UINT32)CsiSel));
    goto FailOff;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &TopBase, &TopSize)) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, Node, 1, &CcuWinBase, &CcuWinSize)) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, Node, 2, &MipiTopBase, &MipiTopSize)) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, MipiNode, 0, &MipiPhyBase, &MipiPhySize)) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, MipiNode, 1, &MipiPortBase, &MipiPortSize)) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, CsiNode, 0, &CsiBase, &CsiSize)) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, VincNode, 0, &DmaBase, &DmaSize)) ||
      !VinRegValid (TopBase, TopSize) || !VinRegValid (CcuWinBase, CcuWinSize) ||
      !VinRegValid (MipiTopBase, MipiTopSize) || !VinRegValid (MipiPhyBase, MipiPhySize) ||
      !VinRegValid (MipiPortBase, MipiPortSize) || !VinRegValid (CsiBase, CsiSize) ||
      !VinRegValid (DmaBase, DmaSize))
  {
    DEBUG ((DEBUG_ERROR, "%a: VIN MMIO regs incomplete or out of 32-bit range; CAM0 not published\n", __func__));
    goto FailOff;
  }

  // Optional ISP0 (isp00, 0x05900000) and VIPP0 (scaler00, 0x05910000) sub-nodes
  IspNode  = FindEnabledChildByPrefix (Fdt, Node, "allwinner,sunxi-isp", 0);
  VippNode = FindEnabledChildByPrefix (Fdt, Node, "allwinner,sunxi-scaler", 0);
  if ((IspNode >= 0) && !EFI_ERROR (AcpiDtGetReg (Fdt, IspNode, 0, &IspBase, &IspSize)) &&
      (IspSize >= 0x100) && VinRegValid (IspBase, IspSize))
  {
    HaveIsp = TRUE;
  }

  if ((VippNode >= 0) && !EFI_ERROR (AcpiDtGetReg (Fdt, VippNode, 0, &VippBase, &VippSize)) &&
      (VippSize >= 0x100) && VinRegValid (VippBase, VippSize))
  {
    HaveVipp = TRUE;
  }

  // Power up PCK_VI domain and enable VIN/CSI/ISP clocks & resets
  // 1. Module clocks (CSI = PERI0_600M mux 4; ISP = PERI0_600M mux 3)
  MmioWrite32 (CcuBase + CCU_CSI_CLK_REG, (4u << 24));
  MmioWrite32 (CcuBase + CCU_CSI_CLK_REG, BIT31 | (4u << 24));
  MmioWrite32 (CcuBase + CCU_ISP_CLK_REG, (3u << 24));
  MmioWrite32 (CcuBase + CCU_ISP_CLK_REG, BIT31 | (3u << 24));
  // 2. AHB & MBUS master gates
  MmioWrite32 (CcuBase + CCU_AHB_GATE, MmioRead32 (CcuBase + CCU_AHB_GATE) | BIT2 | CCU_AHB_MASTER_KEY);
  MmioWrite32 (CcuBase + CCU_MBUS_MAT_GATE, MmioRead32 (CcuBase + CCU_MBUS_MAT_GATE) | BIT24 | CCU_MBUS_MASTER_KEY);
  MmioWrite32 (CcuBase + CCU_MBUS_GATE_EN, MmioRead32 (CcuBase + CCU_MBUS_GATE_EN) | BIT8 | BIT9 | CCU_MBUS_GATE_KEY);
  ClocksEnabled = TRUE;
  // 3. Power domain PCK_VI
  Pwsr = MmioRead32 (PckBase + PCK_VI_OFFSET + PPU_PWSR) & 0xF;
  if (Pwsr != PPU_PWSR_ON) {
    Status = FdtDeviceSetPowerDomains (Fdt, Node, TRUE);
    Pwsr   = MmioRead32 (PckBase + PCK_VI_OFFSET + PPU_PWSR) & 0xF;
    if (EFI_ERROR (Status) || (Pwsr != PPU_PWSR_ON)) {
      DEBUG ((DEBUG_ERROR, "%a: PCK_VI failed to power on (%r, PWSR 0x%x); CAM0 not published\n", __func__, Status, Pwsr));
      goto FailOff;
    }

    PckPoweredByUs = TRUE;
  }

  // 4. Release VIDEO_IN and CSI resets, then open CSI bus gate
  MmioOr32 (CcuBase + CCU_VIDEO_IN_BGR_REG, BIT16);
  MmioOr32 (CcuBase + CCU_CSI_BGR_REG, BIT16);
  MmioOr32 (CcuBase + CCU_CSI_BGR_REG, BIT0);
  MicroSecondDelay (20);

  // 5. Enable CSIC internal CCU sub-clocks and CSIC_TOP (matches BSP vin_md_set_power)
  MmioOr32 ((UINTN)CcuWinBase + CSIC_CCU_MODE_REG, BIT31 | BIT1 | BIT0);
  MmioOr32 ((UINTN)CcuWinBase + CSIC_CCU_PARSER_CLK_EN_REG,
    BIT8 | (1u << (UINT32)CsiSel) | (1u << (16u + (UINT32)MipiSel)));
  MmioAndThenOr32 ((UINTN)CcuWinBase + CSIC_CCU_ISP_CLK_EN_REG, ~(UINT32)BIT20, BIT4 | BIT0);
  MmioOr32 ((UINTN)CcuWinBase + CSIC_CCU_POST0_CLK_EN_REG, BIT16 | BIT8 | BIT0);
  MmioOr32 ((UINTN)CcuWinBase + CSIC_CCU_POST1_CLK_EN_REG, BIT16);
  MmioAndThenOr32 ((UINTN)TopBase + CSIC_TOP_EN_REG, ~(UINT32)BIT20, BIT3 | BIT0);
  MmioWrite32 ((UINTN)TopBase + CSIC_TOP_MBUS_REQ_MAX_REG, 0x000F0F0Fu);
  MicroSecondDelay (10);

  MmioOr32 ((UINTN)TopBase + CSIC_TOP_EN_REG, BIT31);
  DEBUG ((DEBUG_INFO, "%a: PCK_VI up (PWSR 0x%x), CSI_CLK=0x%08x BGR=0x%08x CSIC_FEAT=0x%08x VER=0x%08x\n",
    __func__, Pwsr, MmioRead32 (CcuBase + CCU_CSI_CLK_REG), MmioRead32 (CcuBase + CCU_CSI_BGR_REG),
    MmioRead32 ((UINTN)TopBase + CSIC_TOP_FEATURE_REG), MmioRead32 ((UINTN)TopBase + CSIC_TOP_VER_REG)));
  MmioAnd32 ((UINTN)TopBase + CSIC_TOP_EN_REG, ~(UINT32)BIT31);

  // PCK_VI, CLK_ISP, and CSIC_CCU_ISP/POST0 clocks are now confirmed ON: safe to probe ISP0/VIPP0 versions.
  if (HaveIsp) {
    MmioOr32 ((UINTN)IspBase + ISP600_TOP_CFG0_REG, BIT3);
    DEBUG ((DEBUG_INFO, "%a: ISP0@0x%lx VER=0x%08x MAX=0x%08x FET=0x%08x\n",
      __func__, IspBase, MmioRead32 ((UINTN)IspBase + ISP600_VER_CFG_REG),
      MmioRead32 ((UINTN)IspBase + ISP600_MAX_WIDTH_REG),
      MmioRead32 ((UINTN)IspBase + ISP600_MODULE_FET_REG)));
    MmioAnd32 ((UINTN)IspBase + ISP600_TOP_CFG0_REG, ~(UINT32)BIT3);
  }

  if (HaveVipp) {
    MmioOr32 ((UINTN)VippBase + VIPP200_TOP_EN_REG, BIT7);
    DEBUG ((DEBUG_INFO, "%a: VIPP0@0x%lx VER=0x%08x FEAT=0x%08x\n",
      __func__, VippBase, MmioRead32 ((UINTN)VippBase + VIPP200_VER_REG),
      MmioRead32 ((UINTN)VippBase + VIPP200_FEATURE_REG)));
    MmioAnd32 ((UINTN)VippBase + VIPP200_TOP_EN_REG, ~(UINT32)BIT7);
  }

  // Build ACPI resources for CAM0 (RADXA930)
  // Order: CSIC_TOP (0), CSIC_CCU (1), MIPI_TOP (2), MIPI_PHY (3), MIPI_PORT (4),
  //        CSI_PRS (5), CSIC_DMA0 (6), optional ISP0 (7), optional VIPP0 (8).
  AmlBufferInit (&Resources);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)TopBase, (UINT32)TopSize);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)CcuWinBase, (UINT32)CcuWinSize);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)MipiTopBase, (UINT32)MipiTopSize);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)MipiPhyBase, (UINT32)MipiPhySize);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)MipiPortBase, (UINT32)MipiPortSize);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)CsiBase, (UINT32)CsiSize);
  AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)DmaBase, (UINT32)DmaSize);
  if (HaveIsp) {
    AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)IspBase, (UINT32)IspSize);
  }

  if (HaveVipp) {
    AmlGenRdMemory32Fixed (&Resources, TRUE, (UINT32)VippBase, (UINT32)VippSize);
  }

  if (EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, VincNode))) {
    DEBUG ((DEBUG_ERROR, "%a: vinc00 interrupt missing; CAM0 not published\n", __func__));
    AmlBufferFree (&Resources);
    goto FailOff;
  }

  if (HaveIsp) {
    (void)DsdtAddInterrupts (&Resources, Fdt, IspNode);
  }

  if (HaveVipp) {
    (void)DsdtAddInterrupts (&Resources, Fdt, VippNode);
  }

  TwiAcpiPath = AcpiNamespaceLookup (Context->Namespace, TwiNode);
  if (TwiAcpiPath != NULL) {
    AmlGenRdI2cSerialBus (&Resources, Addr7, (UINT32)BusHz, TwiAcpiPath);
  }

  Cells = fdt_getprop (Fdt, SensorNode, "sensor0_pwdn", &Len);
  if ((Cells != NULL) && (Len >= (INT32)(4 * sizeof (UINT32)))) {
    PioNode      = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
    GpioAcpiPath = (PioNode >= 0) ? AcpiNamespaceLookup (Context->Namespace, PioNode) : NULL;
    PwdnPin      = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
    if ((GpioAcpiPath != NULL) && (PwdnPin <= MAX_UINT16)) {
      AmlGenRdGpioOutput (&Resources, (UINT16)PwdnPin, GpioAcpiPath);
    }
  }

  Cells = fdt_getprop (Fdt, SensorNode, "sensor0_reset", &Len);
  if ((Cells != NULL) && (Len >= (INT32)(4 * sizeof (UINT32)))) {
    PioNode      = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Cells[0]));
    GpioAcpiPath = (PioNode >= 0) ? AcpiNamespaceLookup (Context->Namespace, PioNode) : NULL;
    ResetPin     = fdt32_to_cpu (Cells[1]) * 32 + fdt32_to_cpu (Cells[2]);
    if ((GpioAcpiPath != NULL) && (ResetPin <= MAX_UINT16)) {
      AmlGenRdGpioOutput (&Resources, (UINT16)ResetPin, GpioAcpiPath);
    }
  }

  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddString (&Extra, &Count, "sunxi,camera-sensor", SensorCompat);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,camera-chip-id", ChipId);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,camera-mipi-id", MipiSel);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,camera-csi-id", CsiSel);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,camera-lanes", SensorLanes);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,camera-mclk-hz", 24000000);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,camera-i2c-addr", Addr7);

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", VIN_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenNameInteger (&Device, "_CCA", 0);
  DsdtAddDependency (&Device, "\\_SB.IOM0");
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, VIN_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, VIN_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a 0x%04x, I2C %a@0x%02x, mipi%u->csi%u->dma0)\n",
    __func__, VIN_NAME, VIN_HID, SensorCompat, ChipId, TwiAcpiPath ? TwiAcpiPath : "none", Addr7,
    (UINT32)MipiSel, (UINT32)CsiSel));

  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
  return;

FailOff:
  if (ClocksEnabled) {
    MmioAnd32 (CcuBase + CCU_CSI_BGR_REG, ~(UINT32)(BIT16 | BIT0));
    MmioAnd32 (CcuBase + CCU_VIDEO_IN_BGR_REG, ~(UINT32)BIT16);
    if (PckPoweredByUs) {
      (void)FdtDeviceSetPowerDomains (Fdt, Node, FALSE);
    }

    // The master keys contain these gate bits: do not write the keys here.
    MmioAnd32 (CcuBase + CCU_MBUS_GATE_EN, ~(UINT32)(BIT8 | BIT9));
    MmioAnd32 (CcuBase + CCU_MBUS_MAT_GATE, ~(UINT32)BIT24);
    MmioAnd32 (CcuBase + CCU_AHB_GATE, ~(UINT32)BIT2);
    MmioAnd32 (CcuBase + CCU_ISP_CLK_REG, ~(UINT32)BIT31);
    MmioAnd32 (CcuBase + CCU_CSI_CLK_REG, ~(UINT32)BIT31);
  }

  if (MclkEnabled) {
    MmioAnd32 (CcuBase + CCU_CSI_MCLK0_REG + (UINTN)MclkId * 4, ~(UINT32)BIT31);
  }

  if (MclkPinctrlSet) {
    (void)FdtDeviceSetPinctrlState (
            Fdt,
            Node,
            (MclkId == 0) ? "mclk0-sleep" : (MclkId == 2) ? "mclk2-sleep" : "mclk1-sleep"
            );
  }

  if (HaveReset) {
    ResetGpio.Provider->Set (ResetGpio.Provider, ResetGpio.Cells, ResetGpio.CellCount, TRUE);
  }

  if (HavePwdn) {
    PwdnGpio.Provider->Set (PwdnGpio.Provider, PwdnGpio.Cells, PwdnGpio.CellCount, FALSE);
  }
}

STATIC CONST CHAR8 *CONST  mVinCompatible[] = {
  "allwinner,sunxi-vin-media",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiVin = {
  .Name       = "sunxi VIN camera",
  .Compatible = mVinCompatible,
  .Add        = VinAdd
};
