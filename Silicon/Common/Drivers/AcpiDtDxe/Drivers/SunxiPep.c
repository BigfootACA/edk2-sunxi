/** @file
  Power engine plugin device (\_SB.PEP0, RADXA001) for sunxi_pep. The
  disable mask is also emitted as a high half: Windows returns nested
  _DSD QWORDs as 32 bits.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Library/PrintLib.h>
#include <Library/IoLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Protocol/CpuPerfHandoff.h>
#include "Sunxi.h"

#define PEP_HID  "RADXA001"
// sunxi,pep-disable-mask: nothing disabled (bit meanings: windows-sunxi
// docs/acpi-interface.md).
#define PEP_DISABLE_MASK  0ULL

//
// DEV2 = Package { 2, Package { entry... } }, entry = Package { path, _HID,
// _UID, component, resource tag, F-state count } (acpi-interface.md, "PWM2
// conditional first profile" / "PWM0 second profile"), plus each entry's
// CCU word as an exclusive PEP0 _CRS Memory32Fixed. One entry per PWM
// controller SunxiPwm.c hands over; DEVS itself stays empty.
//
#define PEP_PWM_HID        "RADXA130"
#define PEP_PWM_COMPONENT  0
#define PEP_PWM_FSTATES    2
#define PEP_UART_HID       "RADXA120"
#define PEP_TWI_HID        "RADXA110"
#define PEP_DSTATE_FSTATES 1          // D-state profile: F0 only, gate follows Dx
#define PEP_DEV2_REVISION  2
#define PEP_DEV2_MAX       8

//
// CPU PLL block for sunxi_pep PPM (PERF_SET retunes N in place). Only with
// the DVFS data published: sunxi_pep needs the OPP table to use it.
//
#define PEP_CPUPLL_COMPATIBLE  "allwinner,sun60iw2-cpupll"

STATIC
UINT32
DmcCell (CONST VOID *Fdt, INT32 Node, CONST CHAR8 *Name)
{
  INT32 Length;
  CONST UINT32 *Value = FdtGetProp (Fdt, Node, Name, &Length);
  return (Value && (Length == sizeof (*Value))) ? Fdt32ToCpu (*Value) : 0;
}

// A733 NSI-v2 target agents 32 and 33 carry peripheral traffic. CPU
// direct counters are separate. Publish only the two PMU windows, never
// the full NSI aperture or a master in a switchable power domain.
STATIC
VOID
PepDmcNsi (AML_BUFFER *Extra, UINTN *Count, AML_BUFFER *Resources, CONST VOID *Fdt, INT32 Dmc)
{
  INT32        Node, Length, Clock;
  UINT64       Base, Size, Measured;
  CONST UINT32 *Cells;
  UINT32       Unit, Up, Diff, Rate, Mask;
  AML_BUFFER   Values;

  Node = AcpiDtFindCompatible (Fdt, "allwinner,sunxi-nsi-v2");
  if ((Node < 0) || !AcpiDtIsEnabled (Fdt, Node) ||
      (DmcCell (Fdt, Node, "topology_type") != 2) ||
      (DmcCell (Fdt, Node, "channel_type") != 2) ||
      EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) ||
      (Base == 0) || (Base & 3) || (Base > MAX_UINT32 - 0x42DB) || (Size < 0x42DC)) {
    return;
  }
  Up   = DmcCell (Fdt, Dmc, "upthreshold");
  Diff = DmcCell (Fdt, Dmc, "downdifferential");
  Unit = DmcCell (Fdt, Node, "ta_pmu_data_unit");
  if (!Unit || (Unit > 256) || (Unit & (Unit - 1)) || !Diff || (Diff >= Up) || (Up > 100)) {
    return;
  }

  // The second clock-frequency cell describes "nsi". Both targets
  // must explicitly use it in the vendor (master, clock-index) map.
  Clock = FdtDeviceStringIndex (Fdt, Node, "clock-names", "nsi");
  Cells = FdtGetProp (Fdt, Node, "master_clks", &Length);
  if ((Clock < 0) || !Cells || (Length <= 0) || (Length % 8)) {
    return;
  }
  Mask = 0;
  for (INT32 I = 0; I < Length / 4; I += 2) {
    UINT32 Id = Fdt32ToCpu (Cells[I]);
    if ((Id == 32) || (Id == 33)) {
      UINT32 Bit = 1U << (Id - 32);
      if ((Mask & Bit) || (Fdt32ToCpu (Cells[I + 1]) != (UINT32)Clock)) {
        return;
      }
      Mask |= Bit;
    }
  }
  Cells = FdtGetProp (Fdt, Node, "clock-frequency", &Length);
  if ((Mask != 3) || !Cells || (Length != 8)) {
    return;
  }
  Rate = Fdt32ToCpu (Cells[1]);
  if (!EFI_ERROR (FdtDeviceGetClockRate (Fdt, Node, "nsi", &Measured)) &&
      (Measured > 0) && (Measured <= MAX_UINT32)) {
    Rate = (UINT32)Measured;
  }
  if (!Rate) {
    return;
  }

  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)Base + 0x40C0, 0x1C);
  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)Base + 0x42C0, 0x1C);
  AmlBufferInit (&Values);
  AmlGenInteger (&Values, Base + 0x40C0);
  AmlGenInteger (&Values, Base + 0x42C0);
  AmlGenInteger (&Values, Rate);
  AmlGenInteger (&Values, Unit);
  AmlGenInteger (&Values, Up);
  AmlGenInteger (&Values, Diff);
  SunxiDsdAddPackage (Extra, Count, "sunxi,dmc-nsi-ta", &Values, 6);
  AmlBufferFree (&Values);
  DEBUG ((DEBUG_INFO, "PEP0 NSI: TA0/1 %u Hz, %u bytes/count, up %u diff %u\n", Rate, Unit, Up, Diff));
}

// sun60iw2 ccu-ddr: only BOOT0's four trained P-states. The alternative
// eight-ID layout has implicit points without training data. Do not infer them.
STATIC
BOOLEAN
PepDmc (AML_BUFFER *Extra, UINTN *Count, AML_BUFFER *Resources, CONST VOID *Fdt)
{
  INT32 Dram = FdtPathOffset (Fdt, "/dram");
  INT32 Dmc = AcpiDtFindCompatible (Fdt, "allwinner,sun60iw2-dmc");
  INT32 Clock = AcpiDtFindCompatible (Fdt, "allwinner,sun60iw2_clock_ddr");
  UINT64 Base, Size;
  UINT32 Mhz, Packed, Reg, Div[4], Hz[4], Hold;
  AML_BUFFER Values;

  if ((Dram < 0) || (Dmc < 0) || (Clock < 0) || !AcpiDtIsEnabled (Fdt, Dmc) ||
      !AcpiDtIsEnabled (Fdt, Clock) || EFI_ERROR (AcpiDtGetReg (Fdt, Clock, 0, &Base, &Size)) ||
      (Base > MAX_UINT32 - 0xC04) || (Size < 0xC04)) return FALSE;
  Mhz = DmcCell (Fdt, Dram, "dram_para00");
  Packed = DmcCell (Fdt, Dram, "dram_para24");
  Hold = DmcCell (Fdt, Dmc, "holdtime");
  if (!Mhz || (Mhz > MAX_UINT32 / 1000000) || ((Packed & 31) != 3) ||
      !(DmcCell (Fdt, Dram, "dram_para30") & BIT2) ||
      !DmcCell (Fdt, Dram, "dram_para07") || !Hold || (Hold > 1000) ||
      !DmcCell (Fdt, Dmc, "normalvoltage") ||
      (DmcCell (Fdt, Dmc, "normalvoltage") != DmcCell (Fdt, Dmc, "boostvoltage"))) return FALSE;
  Reg = MmioRead32 ((UINTN)Base + 0xC00);
  DEBUG ((DEBUG_INFO, "PEP0 DMC: trained %u MHz, div %08x, DRAM0 %08x\n", Mhz, Packed, Reg));
  if ((Reg & 0x0700001F) != (Packed & 31)) return FALSE;
  for (UINTN I = 0; I < ARRAY_SIZE (Div); ++I) {
    Div[I] = (Packed >> (I * 8)) & 31;
    if (I && (Div[I] <= Div[I - 1])) return FALSE;
    Hz[I] = (UINT32)(((UINT64)Mhz * 1000000 * (Div[0] + 1)) / (Div[I] + 1));
  }
  // In SMC ID order, fastest first. No direct clock programming by Windows.
  AmlBufferInit (&Values);
  for (UINTN I = 0; I < ARRAY_SIZE (Div); ++I) {
    AmlGenInteger (&Values, Hz[I]);
    AmlGenInteger (&Values, Div[I]);
  }
  SunxiDsdAddPackage (Extra, Count, "sunxi,dmc-pstates", &Values, 2 * ARRAY_SIZE (Div));
  AmlBufferFree (&Values);
  SunxiDsdAddInteger (Extra, Count, "sunxi,dmc-hold-ms", Hold);
  SunxiDsdAddInteger (Extra, Count, "sunxi,dmc-clock", Base + 0xC00);
  AmlGenRdMemory32Fixed (Resources, FALSE, (UINT32)Base + 0xC00, sizeof (UINT32));
  PepDmcNsi (Extra, Count, Resources, Fdt, Dmc);
  DEBUG ((DEBUG_INFO, "PEP0 DMC: %u/%u/%u/%u Hz\n", Hz[0], Hz[1], Hz[2], Hz[3]));
  return TRUE;
}

STATIC
BOOLEAN
PepAddCpuPll (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt
  )
{
  UINT64 Base, Size;
  INT32 Node;

  Node = AcpiDtFindCompatible (Fdt, PEP_CPUPLL_COMPATIBLE);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size == 0) ||
      (Base > MAX_UINT32) || (Size > MAX_UINT32 - Base)) {
    DEBUG ((DEBUG_WARN, "%a: no usable %a reg; PEP0 has no CPU PLL _CRS\n", __func__, PEP_CPUPLL_COMPATIBLE));
    return FALSE;
  }
  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)Base, (UINT32)Size);
  return TRUE;
}

//
// GPU power lease apertures for sunxi_pep (GUID_SUNXI_GPU_POWER_INTERFACE,
// windows-sunxi drivers/power/sunxi_pep/gpu.c), in this exact shape:
// PLL_GPU0_CTRL (CCU +0x0E0, 4 bytes), GPU0_CLK + GPU0_BGR (CCU +0xB20,
// 8 bytes) and the PCK-600 PPUs of domains 5 and 6 (PCK + 0x5000, 0x2000
// bytes). Only on a SoC with an img,gpu node. Firmware itself never touches
// the GPU, its clocks or its domains.
//
#define PEP_GPU_CCU_COMPATIBLE  "allwinner,sun60iw2-ccu"
#define PEP_GPU_PCK_COMPATIBLE  "allwinner,sun60iw2-pck"
#define PEP_GPU_COMPATIBLE      "img,gpu"

STATIC
BOOLEAN
PepAddGpu (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt
  )
{
  UINT64 Ccu, CcuSize, Pck, PckSize;
  INT32  Node;

  if (AcpiDtFindCompatible (Fdt, PEP_GPU_COMPATIBLE) < 0) return FALSE;
  Node = AcpiDtFindCompatible (Fdt, PEP_GPU_CCU_COMPATIBLE);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Ccu, &CcuSize)) || (CcuSize < 0xB28) ||
      (Ccu + 0xB28 > MAX_UINT32)) {
    DEBUG ((DEBUG_WARN, "%a: no usable %a reg; PEP0 has no GPU lease _CRS\n", __func__, PEP_GPU_CCU_COMPATIBLE));
    return FALSE;
  }
  Node = AcpiDtFindCompatible (Fdt, PEP_GPU_PCK_COMPATIBLE);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Pck, &PckSize)) || (PckSize < 0x7000) ||
      (Pck + 0x7000 > MAX_UINT32)) {
    DEBUG ((DEBUG_WARN, "%a: no usable %a reg; PEP0 has no GPU lease _CRS\n", __func__, PEP_GPU_PCK_COMPATIBLE));
    return FALSE;
  }
  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)(Ccu + 0x0E0), sizeof (UINT32));
  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)(Ccu + 0xB20), 2 * sizeof (UINT32));
  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)(Pck + 0x5000), 0x2000);
  return TRUE;
}

//
// G2D clock for sunxi_pep (GUID_SUNXI_G2D_CLOCK_INTERFACE, windows-sunxi
// drivers/power/sunxi_pep/g2d_clock.c): G2D_CLK (CCU +0xA40, 4 bytes), so the
// PEP can move the engine between PERI0 150/300/400 MHz while it is idle.
// Firmware still sets the boot clock (SunxiG2d.c); the G2D device itself
// never owns this word.
//
STATIC
BOOLEAN
PepAddG2dClock (
  IN OUT AML_BUFFER  *Resources,
  IN     CONST VOID  *Fdt
  )
{
  UINT64 Ccu, CcuSize;
  INT32  Node;

  Node = AcpiDtFindCompatible (Fdt, PEP_GPU_CCU_COMPATIBLE);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Ccu, &CcuSize)) || (CcuSize < 0xA44) ||
      (Ccu + 0xA44 > MAX_UINT32)) {
    DEBUG ((DEBUG_WARN, "%a: no usable %a reg; PEP0 has no G2D clock _CRS\n", __func__, PEP_GPU_CCU_COMPATIBLE));
    return FALSE;
  }
  AmlGenRdMemory32Fixed (Resources, TRUE, (UINT32)(Ccu + 0xA40), sizeof (UINT32));
  return TRUE;
}

/* A733 module clocks. Firmware validates the complete ordered OPP list
 * before exposing rates or mux/divider fields to PEP0. */
#define MEDIA_OPP_MAX  8
typedef struct {
  UINT32 Hz[MEDIA_OPP_MAX];
  UINT32 Config[MEDIA_OPP_MAX];
  UINTN  Count;
  UINTN  Boot;
  UINT32 LimitHz;
  UINT32 LimitUv;
} MEDIA_OPPS;

STATIC
INT32
MediaPhandle (CONST VOID *Fdt, INT32 Node, CONST CHAR8 *Name)
{
  INT32 Length;
  CONST UINT32 *Ref = FdtGetProp (Fdt, Node, Name, &Length);
  if ((Ref == NULL) || (Length != sizeof (*Ref))) return -1;
  return FdtNodeOffsetByPhandle (Fdt, Fdt32ToCpu (*Ref));
}

STATIC
BOOLEAN
MediaReadOpp (CONST VOID *Fdt, INT32 Opp, UINT32 *Hz, UINT32 *Config, BOOLEAN NeedsClock)
{
  INT32 Length;
  CONST UINT32 *Cells;
  UINT32 Parent, Mux, Div;

  if ((Opp < 0) || !AcpiDtIsEnabled (Fdt, Opp)) return FALSE;
  Cells = FdtGetProp (Fdt, Opp, "opp-hz", &Length);
  if ((Cells == NULL) || (Length != 8) || (Fdt32ToCpu (Cells[0]) != 0)) return FALSE;
  *Hz = Fdt32ToCpu (Cells[1]);
  if (*Hz == 0) return FALSE;
  *Config = 0;
  if (!NeedsClock) return TRUE;
  Cells = FdtGetProp (Fdt, Opp, "edk2,clock-parent", &Length);
  if ((Cells == NULL) || (Length != 8)) return FALSE;
  Mux = Fdt32ToCpu (Cells[0]);
  Parent = Fdt32ToCpu (Cells[1]);
  Div = Parent / *Hz;
  if ((Mux > 7) || (Div < 1) || (Div > 32) || (Parent % *Hz != 0)) return FALSE;
  *Config = (Mux << 24) | (Div - 1);
  return TRUE;
}

/* The vendor VE table names children by VF bin (without the CPU's
 * reference prefix). Do not invent a bin when identification fails. */
STATIC
BOOLEAN
VeBinLimit (CONST VOID *Fdt, INT32 Node, MEDIA_OPPS *Data)
{
  CPU_PERF_HANDOFF_PROTOCOL *Handoff;
  INT32 Table, Opp, Length;
  CONST UINT32 *Cells;
  CONST CHAR8 *Bin;
  CHAR8 Name[48];

  Table = MediaPhandle (Fdt, Node, "operating-points-v2");
  if ((Table < 0) || !AcpiDtIsEnabled (Fdt, Table) ||
      !AcpiDtIsCompatible (Fdt, Table, "allwinner,ve-operating-points") ||
      EFI_ERROR (gBS->LocateProtocol (&gCpuPerfHandoffProtocolGuid, NULL, (VOID **)&Handoff)) ||
      (Handoff->Revision != CPU_PERF_HANDOFF_REVISION)) return FALSE;
  Bin = Handoff->VfBin;
  if (AsciiStrnCmp (Bin, "26m-", 4) == 0) Bin += 4;
  AsciiSPrint (Name, sizeof (Name), "opp-%a", Bin);
  for (Opp = FdtFirstSubnode (Fdt, Table); Opp >= 0; Opp = FdtNextSubnode (Fdt, Opp)) {
    if (!AcpiDtIsEnabled (Fdt, Opp) || (AsciiStrCmp (FdtGetName ((VOID *)Fdt, Opp, NULL), Name) != 0)) continue;
    Cells = FdtGetProp (Fdt, Opp, "opp-hz-0", &Length);
    if ((Cells == NULL) || (Length != 8) || (Fdt32ToCpu (*Cells) != 0)) return FALSE;
    Data->LimitHz = Fdt32ToCpu (Cells[1]);
    Cells = FdtGetProp (Fdt, Opp, "opp-microvolt-0", &Length);
    if ((Cells == NULL) || (Length != 4)) return FALSE;
    Data->LimitUv = Fdt32ToCpu (*Cells);
    return (Data->LimitHz != 0) && (Data->LimitUv != 0);
  }
  return FALSE;
}

STATIC
BOOLEAN
MediaReadTable (CONST VOID *Fdt, INT32 Node, MEDIA_OPPS *Data)
{
  INT32 Table, Opp, Boot;
  UINT64 Rate = 0;
  BOOLEAN Ve, G2d, De;
  UINTN I;
  if ((Node < 0) || !AcpiDtIsEnabled (Fdt, Node)) return FALSE;
  Ve  = AcpiDtIsCompatible (Fdt, Node, "allwinner,sunxi-cedar-ve2") ||
        AcpiDtIsCompatible (Fdt, Node, "allwinner,sunxi-cedar-ve");
  G2d = AcpiDtIsCompatible (Fdt, Node, "allwinner,sunxi-g2d");
  De  = AcpiDtIsCompatible (Fdt, Node, "allwinner,display-engine-v352");
  Table = MediaPhandle (Fdt, Node, Ve ? "edk2,divider-opps" : "operating-points-v2");
  if ((Table < 0) || !AcpiDtIsCompatible (Fdt, Table, "operating-points-v2") ||
      !AcpiDtIsEnabled (Fdt, Table)) return FALSE;
  Data->LimitHz = 0;
  Data->LimitUv = 0;
  if (Ve && !VeBinLimit (Fdt, Node, Data)) return FALSE;
  Boot = MediaPhandle (Fdt, Node, "edk2,boot-opp");
  if (!Ve && EFI_ERROR (AcpiDtGetInteger (Fdt, Node,
      (G2d || De) ? "assigned-clock-rates" : "clock-frequency", &Rate))) return FALSE;
  Data->Boot = MEDIA_OPP_MAX;
  Data->Count = 0;
  for (Opp = FdtFirstSubnode (Fdt, Table); Opp >= 0; Opp = FdtNextSubnode (Fdt, Opp)) {
    if (!AcpiDtIsEnabled (Fdt, Opp)) continue;
    I = Data->Count;
    if ((I >= MEDIA_OPP_MAX) || !MediaReadOpp (Fdt, Opp, &Data->Hz[I], &Data->Config[I], !De) ||
        ((I != 0) && (Data->Hz[I] <= Data->Hz[I - 1]))) return FALSE;
    if ((Ve && (Data->Config[I] >> 24 != 3)) || (G2d && (Data->Config[I] >> 24 > 1)) ||
        (AcpiDtIsCompatible (Fdt, Node, "allwinner,sunxi-deinterlace") && (Data->Config[I] >> 24 != 0)) ||
        (AcpiDtIsCompatible (Fdt, Node, "allwinner,sunxi-ce") && ((Data->Config[I] & ~15U) != BIT24))) return FALSE;
    if (Ve && (Data->Hz[I] > Data->LimitHz)) continue;
    if (Ve ? (Opp == Boot) : (Rate == Data->Hz[I])) Data->Boot = I;
    Data->Count++;
  }
  return Data->Boot < Data->Count;
}

BOOLEAN
SunxiMediaBootClock (CONST VOID *Fdt, INT32 Node, UINT32 *Clock)
{
  MEDIA_OPPS Data;
  UINT32 Hz, Config;
  if (AcpiDtIsCompatible (Fdt, Node, "allwinner,sunxi-cedar-ve") &&
      !AcpiDtIsCompatible (Fdt, Node, "allwinner,sunxi-cedar-ve2")) {
    if (!MediaReadOpp (Fdt, MediaPhandle (Fdt, Node, "edk2,boot-opp"), &Hz, &Config, TRUE) ||
        ((Config >> 24) != 3)) return FALSE;
  } else {
    if (!MediaReadTable (Fdt, Node, &Data)) return FALSE;
    Config = Data.Config[Data.Boot];
  }
  *Clock = BIT31 | Config;
  return TRUE;
}

STATIC
BOOLEAN
PepMediaOpps (AML_BUFFER *Extra, UINTN *Count, CONST VOID *Fdt, CONST CHAR8 *Compatible, CONST CHAR8 *Key)
{
  MEDIA_OPPS Data;
  CHAR8 Name[48];
  AML_BUFFER Values;
  INT32 Node = AcpiDtFindCompatible (Fdt, Compatible);
  if (!MediaReadTable (Fdt, Node, &Data)) return FALSE;
  if (Data.LimitHz != 0) {
    AsciiSPrint (Name, sizeof (Name), "sunxi,%a-vf-limit-hz", Key);
    SunxiDsdAddInteger (Extra, Count, Name, Data.LimitHz);
    AsciiSPrint (Name, sizeof (Name), "sunxi,%a-vf-uv", Key);
    SunxiDsdAddInteger (Extra, Count, Name, Data.LimitUv);
    DEBUG ((DEBUG_INFO, "PEP0 %a: VF ceiling %u Hz @ %u uV, highest divider rate %u Hz\n",
      Key, Data.LimitHz, Data.LimitUv, Data.Hz[Data.Count - 1]));
  }
  for (UINTN Field = 0; Field < 2; Field++) {
    if ((Field != 0) && AcpiDtIsCompatible (Fdt, Node, "allwinner,display-engine-v352")) break;
    AmlBufferInit (&Values);
    for (UINTN I = 0; I < Data.Count; I++)
      AmlGenInteger (&Values, Field == 0 ? Data.Hz[I] : Data.Config[I]);
    AsciiSPrint (Name, sizeof (Name), "sunxi,%a-opp-%a", Key, Field == 0 ? "hz" : "config");
    SunxiDsdAddPackage (Extra, Count, Name, &Values, Data.Count);
    AmlBufferFree (&Values);
  }
  AsciiSPrint (Name, sizeof (Name), "sunxi,%a-opp-boot", Key);
  SunxiDsdAddInteger (Extra, Count, Name, Data.Boot);
  DEBUG ((DEBUG_INFO, "PEP0 %a: %u OPPs %u..%u Hz, boot %u Hz\n",
    Key, (UINT32)Data.Count, Data.Hz[0], Data.Hz[Data.Count-1], Data.Hz[Data.Boot]));
  return TRUE;
}

// PEP0 owns the independent VE_DEC and VE_ENC0 dividers in Windows.
STATIC
UINT32
PepVeClockAddress (
  IN CONST VOID *Fdt,
  IN UINT32     Offset
  )
{
  UINT64 Ccu, Size;
  INT32 Node;
  Node = AcpiDtFindCompatible (Fdt, PEP_GPU_CCU_COMPATIBLE);
  if ((Node < 0) || EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Ccu, &Size)) ||
      (Size < Offset + sizeof (UINT32)) || (Ccu > MAX_UINT32 - Offset - sizeof (UINT32))) return 0;
  return (UINT32)Ccu + Offset;
}

//
// Returns the number of DEV2 entries emitted (0: no DEV2) and their paths
// in Summary for the boot log.
//
STATIC
UINTN
PepAddPwmProfiles (
  IN OUT AML_BUFFER          *Device,
  IN OUT AML_BUFFER          *Resources,
  IN     CONST ACPI_CONTEXT  *Context,
  OUT    CHAR8               *Summary,
  IN     UINTN               SummarySize
  )
{
  CONST VOID *Fdt = Context->Fdt;
  AML_BUFFER Fields, Entry, Entries, Top, Value;
  CHAR8 Path[16], Tag[24];
  UINT32 Alias, Gate, TwiWord = 0;
  UINTN Index, Count = 0;

  Summary[0] = '\0';
  AmlBufferInit (&Entries);
  for (Index = 0; (Count < PEP_DEV2_MAX) && SunxiPwmPepProfile (Fdt, Index, &Alias, &Gate); Index++) {
    if (Gate == 0) continue;
    AsciiSPrint (Path, sizeof (Path), "\\_SB.PWM%u", Alias);
    // Resource tags are fixed by the sunxi_pep allowlist: R_PWM keeps its
    // original "r-pwm2-bus-clock", the main-CCU controllers are "pwmN-bus-clock".
    AsciiSPrint (Tag, sizeof (Tag), (Alias == 2) ? "r-pwm%u-bus-clock" : "pwm%u-bus-clock", Alias);
    AmlBufferInit (&Fields);
    AmlGenString (&Fields, Path);
    AmlGenString (&Fields, PEP_PWM_HID);
    AmlGenInteger (&Fields, Alias);
    AmlGenInteger (&Fields, PEP_PWM_COMPONENT);
    AmlGenString (&Fields, Tag);
    AmlGenInteger (&Fields, PEP_PWM_FSTATES);
    AmlBufferInit (&Entry);
    AmlGenPackage (&Entry, 6, &Fields);
    AmlBufferAppendBuffer (&Entries, &Entry);
    AmlBufferFree (&Entry);
    AmlBufferFree (&Fields);
    AmlGenRdMemory32Fixed (Resources, TRUE, Gate, sizeof (UINT32));
    AsciiStrCatS (Summary, SummarySize, Count ? " " : "");
    AsciiStrCatS (Summary, SummarySize, Path);
    Count++;
  }
  //
  // D-state rows (F-state count 1): sunxi_pep gates the port's bus clock
  // while the port is in Dx; no driver contract.
  //
  for (Index = 0; (Count < PEP_DEV2_MAX) && SunxiUartPepProfile (Context, Index, &Alias, &Gate); Index++) {
    if (Gate == 0) continue;
    AsciiSPrint (Path, sizeof (Path), "\\_SB.UAR%u", Alias);
    AsciiSPrint (Tag, sizeof (Tag), "uart%u-bus-clock", Alias);
    AmlBufferInit (&Fields);
    AmlGenString (&Fields, Path);
    AmlGenString (&Fields, PEP_UART_HID);
    AmlGenInteger (&Fields, Alias);
    AmlGenInteger (&Fields, 0);
    AmlGenString (&Fields, Tag);
    AmlGenInteger (&Fields, PEP_DSTATE_FSTATES);
    AmlBufferInit (&Entry);
    AmlGenPackage (&Entry, 6, &Fields);
    AmlBufferAppendBuffer (&Entries, &Entry);
    AmlBufferFree (&Entry);
    AmlBufferFree (&Fields);
    AmlGenRdMemory32Fixed (Resources, TRUE, Gate, sizeof (UINT32));
    AsciiStrCatS (Summary, SummarySize, Count ? " " : "");
    AsciiStrCatS (Summary, SummarySize, Path);
    Count++;
  }
  //
  // R_TWI D-state rows: one bit of the shared R_TWI_BGR_REG each; the word
  // is claimed once even if several controllers share it.
  //
  for (Index = 0; (Count < PEP_DEV2_MAX) && SunxiTwiPepProfile (Context, Index, &Alias, &Gate); Index++) {
    if (Gate == 0) continue;
    AsciiSPrint (Path, sizeof (Path), "\\_SB.TWI%u", Alias);
    AsciiSPrint (Tag, sizeof (Tag), "r-twi%u-bus-clock", Alias);
    AmlBufferInit (&Fields);
    AmlGenString (&Fields, Path);
    AmlGenString (&Fields, PEP_TWI_HID);
    AmlGenInteger (&Fields, Alias);
    AmlGenInteger (&Fields, 0);
    AmlGenString (&Fields, Tag);
    AmlGenInteger (&Fields, PEP_DSTATE_FSTATES);
    AmlBufferInit (&Entry);
    AmlGenPackage (&Entry, 6, &Fields);
    AmlBufferAppendBuffer (&Entries, &Entry);
    AmlBufferFree (&Entry);
    AmlBufferFree (&Fields);
    if (Gate != TwiWord) AmlGenRdMemory32Fixed (Resources, TRUE, Gate, sizeof (UINT32));
    TwiWord = Gate;
    AsciiStrCatS (Summary, SummarySize, Count ? " " : "");
    AsciiStrCatS (Summary, SummarySize, Path);
    Count++;
  }
  if (Count != 0) {
    AmlBufferInit (&Top);
    AmlGenInteger (&Top, PEP_DEV2_REVISION);
    AmlBufferInit (&Value);
    AmlGenPackage (&Value, Count, &Entries);
    AmlBufferAppendBuffer (&Top, &Value);
    AmlBufferFree (&Value);
    AmlBufferInit (&Value);
    AmlGenPackage (&Value, 2, &Top);
    AmlGenNameBuffer (Device, "DEV2", &Value);
    AmlBufferFree (&Value);
    AmlBufferFree (&Top);
  }
  AmlBufferFree (&Entries);
  return Count;
}

STATIC
VOID
PepBegin (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context
  )
{
  AML_BUFFER Device, Extra, Devices, None, Resources;
  UINTN Count = 0, Before, Managed;
  BOOLEAN Dmc;
  BOOLEAN CpuPll = FALSE;
  BOOLEAN Gpu;
  BOOLEAN G2dClk;
  UINT32 VeClk, VeDecClk, NpuClk = 0;
  CHAR8 Dev2[64];

  if (!SunxiIsSoc (Context->Fdt)) return;

  AmlBufferInit (&Extra);
  AmlBufferInit (&Resources);
  SunxiDsdAddCommon (&Extra, &Count, Context->Fdt);
  Dmc = PepDmc (&Extra, &Count, &Resources, Context->Fdt);
  Before = Count;
  SunxiDvfsAddProperties (&Extra, &Count, Context);
  if (Count != Before) CpuPll = PepAddCpuPll (&Resources, Context->Fdt);
  SunxiGpuDvfsAddProperties (&Extra, &Count, Context);
  INT32 CcuNode = AcpiDtFindCompatible (Context->Fdt, PEP_GPU_CCU_COMPATIBLE);
  UINT64 Base, Size;
  if ((CcuNode >= 0) && !EFI_ERROR (AcpiDtGetReg (Context->Fdt, CcuNode, 0, &Base, &Size)) &&
      (Size >= 0xB04) && (Base <= MAX_UINT32 - 0xB04) &&
      SunxiNpuOppProperties (&Extra, &Count, Context->Fdt)) {
    NpuClk = (UINT32)Base + 0xB00;
    SunxiDsdAddInteger (&Extra, &Count, "sunxi,npu-clock", NpuClk);
  }
  G2dClk = PepMediaOpps (&Extra, &Count, Context->Fdt, "allwinner,sunxi-g2d", "g2d");
  PepMediaOpps (&Extra, &Count, Context->Fdt, "allwinner,sunxi-deinterlace", "di");
  PepMediaOpps (&Extra, &Count, Context->Fdt, "allwinner,sunxi-ce", "ce");
  PepMediaOpps (&Extra, &Count, Context->Fdt, "allwinner,display-engine-v352", "de");
  VeClk = PepMediaOpps (&Extra, &Count, Context->Fdt, "allwinner,sunxi-cedar-ve2", "ve-enc0") ?
          PepVeClockAddress (Context->Fdt, 0x0A80) : 0;
  if (VeClk != 0) SunxiDsdAddInteger (&Extra, &Count, "sunxi,ve-enc0-clock", VeClk);
  VeDecClk = PepMediaOpps (&Extra, &Count, Context->Fdt, "allwinner,sunxi-cedar-ve", "ve-dec") ?
             PepVeClockAddress (Context->Fdt, 0x0A88) : 0;
  if (VeDecClk != 0) SunxiDsdAddInteger (&Extra, &Count, "sunxi,ve-dec-clock", VeDecClk);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,pep-disable-mask",PEP_DISABLE_MASK);
  SunxiDsdAddInteger (&Extra, &Count, "sunxi,pep-disable-mask-high", RShiftU64 (PEP_DISABLE_MASK, 32));

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", PEP_HID);
  AmlGenNameInteger (&Device, "_UID", 0);
  SunxiAddDeviceProperties (&Device, NULL, &Extra, Count);
  AmlBufferInit (&None);
  AmlBufferInit (&Devices);
  AmlGenPackage (&Devices, 0, &None);
  AmlGenNameBuffer (&Device, "DEVS", &Devices);
  AmlBufferFree (&Devices);
  AmlBufferFree (&None);
  Managed = PepAddPwmProfiles (&Device, &Resources, Context, Dev2, sizeof (Dev2));
  Gpu     = PepAddGpu (&Resources, Context->Fdt);
  G2dClk  = G2dClk && PepAddG2dClock (&Resources, Context->Fdt);
  if (NpuClk != 0) AmlGenRdMemory32Fixed (&Resources, TRUE, NpuClk, sizeof (UINT32));
  if (VeClk != 0) AmlGenRdMemory32Fixed (&Resources, TRUE, VeClk, sizeof (UINT32));
  if (VeDecClk != 0) AmlGenRdMemory32Fixed (&Resources, TRUE, VeDecClk, sizeof (UINT32));
  if (Dmc || CpuPll || Managed || Gpu || G2dClk || (NpuClk != 0) || (VeClk != 0) || (VeDecClk != 0))
    AmlGenCurrentResources (&Device, &Resources);
  AmlGenDevice (Scope, "PEP0", &Device);
  DEBUG ((DEBUG_INFO, "%a: PEP0 is %a, DEVS empty, DEV2 %a, CPU PLL %a, GPU lease %a, G2D clock %a, disable mask 0x%lx\n", __func__, PEP_HID, Managed ? Dev2 : "omitted", CpuPll ? "in _CRS" : "omitted", Gpu ? "in _CRS" : "omitted", G2dClk ? "in _CRS" : "omitted", PEP_DISABLE_MASK));
  AmlBufferFree (&Resources);
  AmlBufferFree (&Device);
  AmlBufferFree (&Extra);
}

CONST ACPI_DRIVER  gAcpiDriverSunxiPep = {
  .Name  = "sunxi PEP",
  .Begin = PepBegin
};
