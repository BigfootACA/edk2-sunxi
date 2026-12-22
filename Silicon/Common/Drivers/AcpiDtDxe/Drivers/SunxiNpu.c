/** @file
  A733 VIP9000 handoff: exclusive, fixed-rate (boot OPP rounded down on PERI0,
  no PLL or voltage change), and only for a reset or idle accelerator.

  SPDX-License-Identifier: GPL-2.0-or-later
**/
#include <Library/FdtDeviceLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include "Sunxi.h"
#include "AmlCode.h"

#include <Library/PrintLib.h>
#include <Library/FdtHelperLib.h>
#include <Protocol/CpuPerfHandoff.h>

#define NPU_OPP_MAX 8
typedef struct {
  UINT32 Target, Uv, Hz, Config;
} NPU_OPP;
typedef struct {
  NPU_OPP Rows[NPU_OPP_MAX];
  UINT32 Count;
} NPU_TABLE;

/* Pick the lowest available boot OPP for this silicon bin. No voltage
 * changes here. The clock provider chooses the best realizable rate below
 * the requested ceiling and we publish its readback, never the ceiling. */
STATIC
EFI_STATUS
NpuReadOpps (
  IN CONST VOID *Fdt,
  IN INT32 Node,
  IN UINT32 RailUv,
  OUT NPU_TABLE *Data
  )
{
  CPU_PERF_HANDOFF_PROTOCOL *Handoff;
  CONST UINT32 *Cells;
  CHAR8 Name[64];
  INT32 Length, Table, Opp;
  UINT32 Hz, Uv;
  UINT64 MaxMhz;

  if (EFI_ERROR (gBS->LocateProtocol (&gCpuPerfHandoffProtocolGuid, NULL, (VOID **)&Handoff)) ||
      (Handoff->Revision != CPU_PERF_HANDOFF_REVISION) || (Handoff->VfBin[0] == '\0')) return EFI_NOT_READY;
  Cells = FdtGetProp (Fdt, Node, "operating-points-v2", &Length);
  if ((Cells == NULL) || (Length != 4)) return EFI_NOT_FOUND;
  Table = FdtNodeOffsetByPhandle (Fdt, Fdt32ToCpu (*Cells));
  if ((Table < 0) || !AcpiDtIsEnabled (Fdt, Table) ||
      !AcpiDtIsCompatible (Fdt, Table, "allwinner,npu-operating-points")) return EFI_UNSUPPORTED;

  MaxMhz = MAX_UINT32;
  if (FdtGetProp (Fdt, Node, "npu-vf", NULL) != NULL &&
      EFI_ERROR (AcpiDtGetInteger (Fdt, Node, "npu-vf", &MaxMhz))) return EFI_UNSUPPORTED;
  AsciiSPrint (Name, sizeof (Name), "opp-microvolt-%a", Handoff->VfBin);
  UINT64 Parent[3] = {0};
  for (UINT32 P = 0; P < ARRAY_SIZE (Parent); P++) {
    CHAR8 Source[16];
    AsciiSPrint (Source, sizeof (Source), "peri%u", P + 1);
    if (EFI_ERROR (FdtDeviceGetClockRate (Fdt, Table, Source, &Parent[P]))) Parent[P] = 0;
  }
  Data->Count = 0;
  for (Opp = FdtFirstSubnode (Fdt, Table); Opp >= 0; Opp = FdtNextSubnode (Fdt, Opp)) {
    if (!AcpiDtIsEnabled (Fdt, Opp)) continue;
    Cells = FdtGetProp (Fdt, Opp, Name, &Length);
    if ((Cells == NULL) || (Length != 4)) continue;
    Uv = Fdt32ToCpu (*Cells);
    if (!Uv || (Uv > RailUv)) continue;
    Cells = FdtGetProp (Fdt, Opp, "opp-hz", &Length);
    if ((Cells == NULL) || (Length != 8) || (Fdt32ToCpu (Cells[0]) != 0)) continue;
    Hz = Fdt32ToCpu (Cells[1]);
    if (!Hz || (MaxMhz > MAX_UINT32) || (Hz > MultU64x32 (MaxMhz, 1000000))) continue;
    NPU_OPP Row = { Hz, Uv, 0, 0 };
    for (UINT32 P = 0; P < ARRAY_SIZE (Parent); P++) {
      for (UINT32 Div = 1; Div <= 32; Div++) {
        UINT64 Candidate = DivU64x32 (Parent[P], Div);
        if ((Candidate <= Hz) && (Candidate > Row.Hz)) {
          Row.Hz = (UINT32)Candidate;
          Row.Config = ((P + 1) << 24) | (Div - 1);
        }
      }
    }
    // Older trees have no parent inventory. Preserve the boot handoff
    // through the CCU provider, but never expose guessed PEP settings.
    if (!Row.Hz) {
      if (Parent[0] || Parent[1] || Parent[2]) continue;
      Row.Hz = Hz;
    }
    UINT32 I = 0;
    while ((I < Data->Count) && (Data->Rows[I].Hz < Row.Hz)) I++;
    if ((I < Data->Count) && (Data->Rows[I].Hz == Row.Hz)) {
      if (Row.Target < Data->Rows[I].Target) Data->Rows[I] = Row;
      continue;
    }
    if (Data->Count == NPU_OPP_MAX) return EFI_UNSUPPORTED;
    for (UINT32 J = Data->Count; J > I; J--) Data->Rows[J] = Data->Rows[J-1];
    Data->Rows[I] = Row;
    Data->Count++;
  }
  return Data->Count ? EFI_SUCCESS : EFI_UNSUPPORTED;
}

// Advertise only rates covered by the current rail. The PEP never raises it.
BOOLEAN
SunxiNpuOppProperties (AML_BUFFER *Extra, UINTN *Count, CONST VOID *Fdt)
{
  FDT_REGULATOR_PROTOCOL *Supply;
  UINT32 RailUv;
  NPU_TABLE Data;
  INT32 Node = FdtNodeOffsetByCompatible (Fdt, -1, "allwinner,npu");
  if ((Node < 0) || !AcpiDtIsEnabled (Fdt, Node) ||
      EFI_ERROR (FdtDeviceGetSupply (Fdt, Node, "npu", &Supply)) ||
      EFI_ERROR (Supply->GetVoltage (Supply, &RailUv)) ||
      EFI_ERROR (NpuReadOpps (Fdt, Node, RailUv, &Data)) || (Data.Count < 2) ||
      !Data.Rows[0].Config) return FALSE;
  STATIC CONST CHAR8 *CONST Names[] = {
    "sunxi,npu-opp-hz", "sunxi,npu-opp-config", "sunxi,npu-opp-target-hz", "sunxi,npu-opp-uv"
  };
  for (UINTN Field = 0; Field < ARRAY_SIZE (Names); Field++) {
    AML_BUFFER Values;
    AmlBufferInit (&Values);
    for (UINT32 I = 0; I < Data.Count; I++) {
      CONST NPU_OPP *Row = &Data.Rows[I];
      AmlGenInteger (&Values, Field == 0 ? Row->Hz : Field == 1 ? Row->Config :
                     Field == 2 ? Row->Target : Row->Uv);
    }
    SunxiDsdAddPackage (Extra, Count, Names[Field], &Values, Data.Count);
    AmlBufferFree (&Values);
  }
  SunxiDsdAddInteger (Extra, Count, "sunxi,npu-opp-boot", 0);
  SunxiDsdAddInteger (Extra, Count, "sunxi,npu-rail-uv", RailUv);
  DEBUG ((DEBUG_INFO, "PEP0 NPU: %u OPPs %u..%u Hz at %u uV\n",
    Data.Count, Data.Rows[0].Hz, Data.Rows[Data.Count - 1].Hz, RailUv));
  return TRUE;
}

#define NPU_CLK       0xB00
#define NPU_BGR       0xB04
#define NPU_ON        (BIT18 | BIT17 | BIT16 | BIT0)
#define NPU_PWSR      0x4008

STATIC
EFI_STATUS
NpuPrepare (
  IN CONST VOID *Fdt,
  IN INT32      Node,
  IN UINTN      Ccu,
  IN UINTN      Pck,
  IN UINTN      Sys,
  OUT UINT32    *Target,
  OUT UINT32    *RequiredUv,
  OUT UINT32    *Rate
  )
{
  FDT_REGULATOR_PROTOCOL  *Supply;
  EFI_STATUS              Status;
  UINT32                  Uv, Bus, Clock, Sram;
  UINT64                  Actual;
  INT32                   Length;
  CONST UINT32            *Domain;

  Domain = fdt_getprop (Fdt, Node, "power-domains", &Length);
  if ((Domain == NULL) || (Length != 8) || (fdt32_to_cpu (Domain[1]) != 4)) return EFI_UNSUPPORTED;

  Status = FdtDeviceGetSupply (Fdt, Node, "npu", &Supply);
  if (EFI_ERROR (Status)) return Status;
  Status = Supply->GetVoltage (Supply, &Uv);
  if (EFI_ERROR (Status)) return Status;
  NPU_TABLE Data;
  Status = NpuReadOpps (Fdt, Node, Uv, &Data);
  if (EFI_ERROR (Status)) return Status;
  *Target = Data.Rows[0].Target;
  *RequiredUv = Data.Rows[0].Uv;

  Clock = MmioRead32 (Ccu + NPU_CLK);
  Bus   = MmioRead32 (Ccu + NPU_BGR);
  Sram  = MmioRead32 (Sys + 8);
  DEBUG ((DEBUG_INFO, "NPU0: %u uV, PWSR %x CLK %x BGR %x SRAM %x\n",
    Uv, MmioRead32 (Pck + NPU_PWSR), Clock, Bus, Sram));

  if (((Clock & BIT31) == 0) && ((Bus & NPU_ON) == 0)) {
    Status = FdtDeviceSetClockRate (Fdt, Node, "clk_npu", *Target);
    if (EFI_ERROR (Status)) return Status;
    Status = FdtDeviceGetClockRate (Fdt, Node, "clk_npu", &Actual);
    if (EFI_ERROR (Status) || (!Actual || (Actual > *Target) || (Data.Rows[0].Config && (Actual != Data.Rows[0].Hz)))) return EFI_UNSUPPORTED;
    Status = Supply->Enable (Supply, TRUE);
    if (EFI_ERROR (Status)) return Status;
    // VIP2 SRAM_CTRL_REG2 selects the VIP when bit 1 is clear.
    MmioAnd32 (Sys + 8, ~(UINT32)BIT1);
    Status = FdtDeviceSetPowerDomains (Fdt, Node, TRUE);
    if (EFI_ERROR (Status) || ((MmioRead32 (Pck + NPU_PWSR) & 15) != 8)) {
      if (Sram & BIT1) MmioOr32 (Sys + 8, BIT1);
      return EFI_NOT_READY;
    }
    // BSP npu_clk_init order: AHB, AXI, core reset, then bus and engine gates.
    Status = FdtDeviceSetReset (Fdt, Node, "npu_ahb_rst", FALSE);
    if (!EFI_ERROR (Status)) Status = FdtDeviceSetReset (Fdt, Node, "npu_axi_rst", FALSE);
    if (!EFI_ERROR (Status)) Status = FdtDeviceSetReset (Fdt, Node, "npu_rst", FALSE);
    if (!EFI_ERROR (Status) && !(MmioRead32 (Ccu + 0x5C0) & BIT6))
      Status = FdtDeviceEnableClock (Fdt, Node, "clk_ahb_gate", TRUE);
    if (!EFI_ERROR (Status) && !(MmioRead32 (Ccu + 0x5E0) & BIT18))
      Status = FdtDeviceEnableClock (Fdt, Node, "clk_mbus_gate", TRUE);
    if (!EFI_ERROR (Status)) Status = FdtDeviceEnableClock (Fdt, Node, "clk_bus", TRUE);
    if (!EFI_ERROR (Status)) Status = FdtDeviceEnableClock (Fdt, Node, "clk_npu", TRUE);
    if (EFI_ERROR (Status)) {
      FdtDeviceSetResets (Fdt, Node, TRUE);
      FdtDeviceEnableClock (Fdt, Node, "clk_bus", FALSE);
      if (Sram & BIT1) MmioOr32 (Sys + 8, BIT1);
      return Status;
    }
    MicroSecondDelay (100);
  }
  Status = FdtDeviceGetClockRate (Fdt, Node, "clk_npu", &Actual);
  if (EFI_ERROR (Status) || (!Actual || (Actual > *Target) || (Data.Rows[0].Config && (Actual != Data.Rows[0].Hz)))) return EFI_NOT_READY;
  *Rate = (UINT32)Actual;
  DEBUG ((DEBUG_INFO, "NPU0: OPP target %u Hz @ %u uV, actual %u Hz\n", *Target, *RequiredUv, *Rate));
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
NpuBlock (
  IN CONST VOID   *Fdt,
  IN CONST CHAR8  *Compatible,
  IN UINT64       Required,
  OUT UINTN       *Base
  )
{
  INT32   Node;
  UINT64  Address;
  UINT64  Bytes;

  Node = FdtNodeOffsetByCompatible (Fdt, -1, Compatible);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Address, &Bytes)) ||
      (Bytes < Required)) {
    DEBUG ((DEBUG_ERROR, "NPU0: no %a register block (node %d, need %lx)\n", Compatible, Node, Required));
    return FALSE;
  }

  *Base = (UINTN)Address;
  return TRUE;
}

STATIC
VOID
NpuAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  CONST VOID    *Fdt;
  UINT32        Irq = 0, Flags = 0;
  UINTN         Pck, Ccu, Sys, Count;
  UINT64        Base = 0, Size = 0;
  UINT32        Rate, Target, RequiredUv, Cid, Bus, Clock;
  EFI_STATUS    Status;
  AML_BUFFER    Resources, Extra, Device;

  // Dispatch also sees "allwinner,npu-operating-points". Its index is
  // not an engine number. Only the exact VIP node owns these resources.
  (VOID)Index;
  Fdt = Context->Fdt;
  if (!AcpiDtIsCompatible (Fdt, Node, "allwinner,npu")) {
    return;
  }

  Status = AcpiDtGetReg (Fdt, Node, 0, &Base, &Size);
  if (EFI_ERROR (Status) || (Base != 0x03600000) || (Size != 0x1000)) {
    DEBUG ((DEBUG_ERROR, "NPU0: %a reg %r %lx/%lx\n", fdt_get_name (Fdt, Node, NULL), Status, Base, Size));
    return;
  }
  Status = AcpiDtGetInterrupt (Fdt, Node, 0, &Irq, &Flags);
  if (EFI_ERROR (Status) || (Irq != 97) || (Flags != 4)) {
    DEBUG ((DEBUG_ERROR, "NPU0: IRQ %r GSIV %u flags %x\n", Status, Irq, Flags));
    return;
  }
  if (!NpuBlock (Fdt, "allwinner,sun60iw2-pck", 0x400C, &Pck) ||
      !NpuBlock (Fdt, "allwinner,sun60iw2-ccu", 0xB08, &Ccu) ||
      !NpuBlock (Fdt, "allwinner,sram_ctrl", 12, &Sys)) {
    return;
  }

  Status = NpuPrepare (Fdt, Node, Ccu, Pck, Sys, &Target, &RequiredUv, &Rate);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "NPU0: prepare %r\n", Status));
    return;
  }
  // Do not access the NPU register window before checking the fabric.
  Bus   = MmioRead32 (Ccu + NPU_BGR);
  Clock = MmioRead32 (Ccu + NPU_CLK);
  if (((MmioRead32 (Pck + NPU_PWSR) & 15) != 8) ||
      ((MmioRead32 (Ccu + 0x5C0) & BIT6) == 0) ||
      ((MmioRead32 (Ccu + 0x5E0) & BIT18) == 0) ||
      ((Bus & NPU_ON) != NPU_ON) ||
      ((Clock & BIT31) == 0) || ((Clock & (7U << 24)) == (7U << 24)) ||
      ((Clock & (7U << 24)) == 0) ||
      ((MmioRead32 (Sys + 8) & BIT1) != 0)) {
    DEBUG ((DEBUG_WARN, "NPU0: fabric not ready BGR %x CLK %x PWSR %x SRAM %x\n", Bus, Clock, MmioRead32 (Pck + NPU_PWSR), MmioRead32 (Sys + 8)));
    return;
  }

  Cid = MmioRead32 ((UINTN)Base + 0x30);
  if ((Cid != 0x1000003B) || (MmioRead32 ((UINTN)Base + 0x20) != 0x9000) ||
      (MmioRead32 ((UINTN)Base + 0x24) != 0x9202) ||
      ((MmioRead32 ((UINTN)Base + 4) & 0x7FFFFFFF) != 0x7FFFFFFF) ||
      (MmioRead32 ((UINTN)Base + 0x14) != 0) ||
      ((MmioRead32 ((UINTN)Base + 0x388) & BIT0) != 0)) {
    DEBUG ((DEBUG_WARN, "NPU0: unexpected chip or active accelerator\n"));
    return;
  }

  AmlBufferInit (&Resources);
  if (EFI_ERROR (DsdtAddRegisters (&Resources, Fdt, Node)) ||
      EFI_ERROR (DsdtAddInterrupts (&Resources, Fdt, Node))) {
    AmlBufferFree (&Resources);
    return;
  }

  Count = 0;
  AmlBufferInit (&Extra);
  SunxiDsdAddCommon (&Extra, &Count, Fdt);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,npu-owned", 1);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,npu-cid", Cid);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,npu-core-count", 1);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,input-clock-hz", Rate);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,boot-opp-target-hz", Target);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,boot-opp-uv", RequiredUv);
  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", "RADXA920");
  AmlGenNameInteger (&Device, "_UID", 0);
  AmlGenNameInteger (&Device, "_CCA", 0);
  AmlGenCurrentResources (&Device, &Resources);
  DsdtAddDevicePropertiesEx (&Device, Fdt, Node, &Extra, Count);
  AmlGenDevice (Scope, "NPU0", &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, "NPU0");
  DEBUG ((DEBUG_INFO, "NPU0: VIP9000 CID %08x, clock %u Hz\n", Cid, Rate));
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
  AmlBufferFree (&Resources);
}

STATIC CONST CHAR8 *CONST  mNpuCompatible[] = {
  "allwinner,npu",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiNpu = {
  .Name       = "sunxi VIP9000",
  .Compatible = mNpuCompatible,
  .Add        = NpuAdd
};
