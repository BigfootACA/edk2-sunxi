/** @file
  Runtime Device Tree Overlay (.dtbo) auto-discovery and application driver.

  Scans all compiled .dtbo blobs packed as RAW sections in gFdtOverlayFileGuid
  inside the firmware volume, filters by root board compatible, orders by
  priority, runs each overlay's declarative /edk2-probe hardware check, and
  applies matching overlays in-place onto the HOB FDT before display and ACPI
  consumers consume it.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/FdtOverlayLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/FirmwareVolume2.h>
#include <Protocol/FdtProvider.h>

#include "FdtOverlayProbe.h"

#define MAX_OVERLAYS       64
#define MAX_CLAIMED_SLOTS  32
#define MAX_READ_BYTES     32

//
// Mode values for /edk2-probe gpio-pre-mclk / gpio-seq / gpio-cleanup tuples:
//   <bank pin mode delay_ms>
//
#define PROBE_GPIO_OUT_LOW     0
#define PROBE_GPIO_OUT_HIGH    1
#define PROBE_GPIO_IN_FLOAT    2
#define PROBE_GPIO_IN_PULLUP   3
#define PROBE_GPIO_IN_PULLDOWN 4

#define GPIO_FLAG_PULL_UP      0x10
#define GPIO_FLAG_PULL_DOWN    0x20

typedef struct {
  VOID           *Dtbo;
  UINTN          DtboSize;
  INT32          ProbeNode;
  UINT32         Priority;
  CONST CHAR8    *Title;
  CONST CHAR8    *Slot;
} OVERLAY_CANDIDATE;

STATIC EFI_GUID *CONST  mCoreProviderGuids[] = {
  &gFdtClockProtocolGuid,
  &gFdtPinctrlProtocolGuid,
  &gFdtGpioProtocolGuid,
  &gFdtRegulatorProtocolGuid,
};

STATIC EFI_EVENT  mWaitEvents[ARRAY_SIZE (mCoreProviderGuids)];
STATIC VOID       *mWaitRegs[ARRAY_SIZE (mCoreProviderGuids)];
STATIC EFI_EVENT  mEndOfDxeEvent;
STATIC BOOLEAN    mOverlaysDone;

INT32
OverlayResolveSymbol (
  IN CONST VOID   *BaseFdt,
  IN CONST CHAR8  *Symbol
  )
{
  INT32        SymbolsNode;
  CONST CHAR8  *Path;
  INT32        Len;

  if ((BaseFdt == NULL) || (Symbol == NULL) || (Symbol[0] == '\0')) {
    return -1;
  }

  if (Symbol[0] == '/') {
    return FdtPathOffset (BaseFdt, Symbol);
  }

  SymbolsNode = FdtPathOffset (BaseFdt, "/__symbols__");
  if (SymbolsNode < 0) {
    return -1;
  }

  Path = FdtGetProp (BaseFdt, SymbolsNode, Symbol, &Len);
  if ((Path == NULL) || (Len <= 1)) {
    return -1;
  }

  return FdtPathOffset (BaseFdt, Path);
}

/**
  Check whether any string in ListA (NUL-separated string list) matches any
  string in ListB.
**/
STATIC
BOOLEAN
StringListsIntersect (
  IN CONST CHAR8  *ListA,
  IN INT32        LenA,
  IN CONST CHAR8  *ListB,
  IN INT32        LenB
  )
{
  INT32  PosA;

  if ((ListA == NULL) || (LenA <= 0) || (ListB == NULL) || (LenB <= 0)) {
    return FALSE;
  }

  for (PosA = 0; PosA < LenA; PosA += (INT32)AsciiStrnLenS (&ListA[PosA], LenA - PosA) + 1) {
    if ((ListA[PosA] != '\0') && (FdtStringListContains (ListB, LenB, &ListA[PosA]) == 1)) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
BOOLEAN
CoreProvidersReady (
  IN CONST VOID  *BaseFdt
  )
{
  VOID        *Proto;
  INT32       Node;
  INT32       Regulators;
  INT32       Rail;
  CONST CHAR8 *Compat;
  UINT32      Phandle;

  if (EFI_ERROR (gBS->LocateProtocol (&gFdtClockProtocolGuid, NULL, &Proto)) ||
      EFI_ERROR (gBS->LocateProtocol (&gFdtPinctrlProtocolGuid, NULL, &Proto)) ||
      EFI_ERROR (gBS->LocateProtocol (&gFdtGpioProtocolGuid, NULL, &Proto)))
  {
    return FALSE;
  }

  //
  // If the board has an enabled AXP PMIC, wait until AxpRegulatorDxe has
  // registered all phandled regulators so the FDT is never mutated mid-setup.
  //
  for (Node = 0; Node >= 0; Node = FdtNextNode (BaseFdt, Node, NULL)) {
    Compat = FdtGetProp (BaseFdt, Node, "compatible", NULL);
    if ((Compat == NULL) || (AsciiStrnCmp (Compat, "x-powers,axp", 12) != 0) ||
        (AsciiStrStr (Compat, "-pek") != NULL) || !FdtHelperIsAvailable (BaseFdt, Node))
    {
      continue;
    }

    Regulators = FdtSubnodeOffset (BaseFdt, Node, "regulators");
    if (Regulators < 0) {
      continue;
    }

    //
    // AxpRegister installs all rails of a PMIC in a single TPL_CALLBACK batch
    // (skipping unsupported rails like "rtcldo"), so finding the first
    // registered phandled rail proves that PMIC's entire batch is installed.
    //
    for (Rail = FdtFirstSubnode (BaseFdt, Regulators); Rail >= 0; Rail = FdtNextSubnode (BaseFdt, Rail)) {
      Phandle = FdtDeviceGetPhandle (BaseFdt, Rail);
      if (Phandle != 0) {
        if (FdtDeviceFindProvider (BaseFdt, &gFdtRegulatorProtocolGuid, Phandle) == NULL) {
          return FALSE;
        }

        break;
      }
    }
  }

  return TRUE;
}

STATIC
VOID
RunGpioSequence (
  IN CONST VOID   *BaseFdt,
  IN CONST VOID   *Dtbo,
  IN INT32        ProbeNode,
  IN CONST CHAR8  *PropName
  )
{
  CONST UINT32       *Cells;
  INT32              Len;
  UINTN              Count;
  UINTN              Idx;
  CONST CHAR8        *PioSym;
  INT32              PioNode;
  UINT32             Phandle;
  FDT_GPIO_PROTOCOL  *Gpio;

  Cells = FdtGetProp (Dtbo, ProbeNode, PropName, &Len);
  if ((Cells == NULL) || (Len < (INT32)(4 * sizeof (UINT32)))) {
    return;
  }

  PioSym  = FdtGetProp (Dtbo, ProbeNode, "pio-symbol", NULL);
  PioNode = OverlayResolveSymbol (BaseFdt, (PioSym != NULL) ? PioSym : "pio");
  Phandle = (PioNode >= 0) ? FdtDeviceGetPhandle (BaseFdt, PioNode) : 0;
  Gpio    = (Phandle != 0) ? FdtDeviceFindProvider (BaseFdt, &gFdtGpioProtocolGuid, Phandle) : NULL;
  if (Gpio == NULL) {
    DEBUG ((DEBUG_WARN, "FdtOverlay: GPIO provider \"%a\" unavailable for %a\n",
      (PioSym != NULL) ? PioSym : "pio", PropName));
    return;
  }

  Count = (UINTN)Len / (4 * sizeof (UINT32));
  for (Idx = 0; Idx < Count; Idx++) {
    UINT32  Spec[3];
    UINT32  Mode;
    UINT32  DelayMs;

    Spec[0] = Fdt32ToCpu (Cells[Idx * 4 + 0]);
    Spec[1] = Fdt32ToCpu (Cells[Idx * 4 + 1]);
    Mode    = Fdt32ToCpu (Cells[Idx * 4 + 2]);
    DelayMs = Fdt32ToCpu (Cells[Idx * 4 + 3]);

    switch (Mode) {
      case PROBE_GPIO_OUT_LOW:
        Spec[2] = 0;
        (VOID)Gpio->SetDirection (Gpio, Spec, 3, FdtGpioOutput, FALSE);
        break;
      case PROBE_GPIO_OUT_HIGH:
        Spec[2] = 0;
        (VOID)Gpio->SetDirection (Gpio, Spec, 3, FdtGpioOutput, TRUE);
        break;
      case PROBE_GPIO_IN_FLOAT:
        Spec[2] = 0;
        (VOID)Gpio->SetDirection (Gpio, Spec, 3, FdtGpioInput, FALSE);
        break;
      case PROBE_GPIO_IN_PULLUP:
        Spec[2] = GPIO_FLAG_PULL_UP;
        (VOID)Gpio->SetDirection (Gpio, Spec, 3, FdtGpioInput, FALSE);
        break;
      case PROBE_GPIO_IN_PULLDOWN:
        Spec[2] = GPIO_FLAG_PULL_DOWN;
        (VOID)Gpio->SetDirection (Gpio, Spec, 3, FdtGpioInput, FALSE);
        break;
      default:
        break;
    }

    if (DelayMs > 0) {
      MicroSecondDelay ((UINTN)DelayMs * 1000);
    }
  }
}

STATIC
VOID
EnableProbeSupplies (
  IN CONST VOID  *BaseFdt,
  IN CONST VOID  *Dtbo,
  IN INT32       ProbeNode
  )
{
  CONST CHAR8             *Supplies;
  INT32                   SupLen;
  CONST UINT32            *Volts;
  INT32                   VoltsLen;
  UINT32                  PowerDelayMs;
  INT32                   Pos;
  UINTN                   Index;
  INT32                   SupNode;
  UINT32                  Phandle;
  FDT_REGULATOR_PROTOCOL  *Reg;

  Supplies = FdtGetProp (Dtbo, ProbeNode, "supplies", &SupLen);
  if ((Supplies == NULL) || (SupLen <= 0)) {
    return;
  }

  Volts = FdtGetProp (Dtbo, ProbeNode, "supply-microvolt", &VoltsLen);
  for (Pos = 0, Index = 0; Pos < SupLen;
       Pos += (INT32)AsciiStrnLenS (&Supplies[Pos], SupLen - Pos) + 1, Index++)
  {
    if (Supplies[Pos] == '\0') {
      continue;
    }

    SupNode = OverlayResolveSymbol (BaseFdt, &Supplies[Pos]);
    Phandle = (SupNode >= 0) ? FdtDeviceGetPhandle (BaseFdt, SupNode) : 0;
    Reg     = (Phandle != 0) ? FdtDeviceFindProvider (BaseFdt, &gFdtRegulatorProtocolGuid, Phandle) : NULL;
    if (Reg == NULL) {
      DEBUG ((DEBUG_WARN, "FdtOverlay: supply \"%a\" not ready\n", &Supplies[Pos]));
      continue;
    }

    if ((Volts != NULL) && ((INT32)((Index + 1) * sizeof (UINT32)) <= VoltsLen)) {
      UINT32  Uv = Fdt32ToCpu (Volts[Index]);
      if ((Uv != 0) && (Reg->SetVoltage != NULL)) {
        (VOID)Reg->SetVoltage (Reg, Uv);
      }
    }

    (VOID)Reg->Enable (Reg, TRUE);
  }

  PowerDelayMs = 0;
  if (!EFI_ERROR (FdtHelperGetU32 (Dtbo, ProbeNode, "power-delay-ms", &PowerDelayMs)) && (PowerDelayMs > 0)) {
    MicroSecondDelay ((UINTN)PowerDelayMs * 1000);
  }
}

STATIC
BOOLEAN
MatchI2cPattern (
  IN CONST UINT8  *Data,
  IN UINTN        ReadBytes,
  IN CONST UINT8  *MatchProp,
  IN UINTN        MatchLen,
  IN CONST UINT8  *MaskProp OPTIONAL,
  IN UINTN        MaskLen
  )
{
  UINTN  PatternCount;
  UINTN  Pat;
  UINTN  Byte;

  if ((MatchProp == NULL) || (MatchLen == 0)) {
    return TRUE;
  }

  if ((ReadBytes == 0) || ((MatchLen % ReadBytes) != 0)) {
    return FALSE;
  }

  PatternCount = MatchLen / ReadBytes;
  for (Pat = 0; Pat < PatternCount; Pat++) {
    BOOLEAN  Equal = TRUE;
    for (Byte = 0; Byte < ReadBytes; Byte++) {
      UINT8  Mask = ((MaskProp != NULL) && (Byte < MaskLen)) ? MaskProp[Byte] : 0xFFU;
      if ((Data[Byte] & Mask) != (MatchProp[Pat * ReadBytes + Byte] & Mask)) {
        Equal = FALSE;
        break;
      }
    }

    if (Equal) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
BOOLEAN
ProbeOverlay (
  IN  CONST VOID         *BaseFdt,
  IN  OVERLAY_CANDIDATE  *Cand,
  OUT UINT16             *MatchedAddr,
  OUT UINT8              *ReadOut,
  OUT UINTN              *ReadOutLen
  )
{
  CONST VOID         *Dtbo      = Cand->Dtbo;
  INT32              ProbeNode  = Cand->ProbeNode;
  CONST CHAR8        *ClkOwnerSym;
  CONST CHAR8        *ClkName;
  CONST CHAR8        *ClkPinctrl;
  CONST CHAR8        *ClkPinctrlSleep;
  INT32              ClkOwnerNode = -1;
  UINT32             ClkRateHz    = 0;
  UINT32             ClkDelayMs   = 0;
  BOOLEAN            ClkStarted   = FALSE;
  OVERLAY_PROBE_I2C  I2c;
  BOOLEAN            I2cOpened    = FALSE;
  BOOLEAN            Matched      = FALSE;
  CONST UINT32       *AbsentAddrs;
  INT32              AbsentLen    = 0;
  CONST UINT32       *Addrs;
  INT32              AddrsLen     = 0;
  UINT32             RegAddr      = 0;
  UINT32             RegBytes     = 1;
  UINT32             ReadBytes    = 1;
  CONST UINT8        *MatchProp;
  INT32              MatchLen     = 0;
  CONST UINT8        *MaskProp;
  INT32              MaskLen      = 0;
  UINT8              RegBuf[2];
  UINT8              Data[MAX_READ_BYTES];
  UINTN              Idx;
  EFI_STATUS         Status;

  *MatchedAddr = 0;
  *ReadOutLen  = 0;

  //
  // 1. Power rails + optional pre-clock GPIO assertion (e.g. sensor PWDN/RST).
  //
  EnableProbeSupplies (BaseFdt, Dtbo, ProbeNode);
  RunGpioSequence (BaseFdt, Dtbo, ProbeNode, "gpio-pre-clock");

  //
  // 2. Optional sensor MCLK / probe clock via FdtDeviceLib.
  //
  ClkOwnerSym     = FdtGetProp (Dtbo, ProbeNode, "clock-owner", NULL);
  ClkName         = FdtGetProp (Dtbo, ProbeNode, "clock-name", NULL);
  ClkPinctrl      = FdtGetProp (Dtbo, ProbeNode, "clock-pinctrl-state", NULL);
  ClkPinctrlSleep = FdtGetProp (Dtbo, ProbeNode, "clock-pinctrl-sleep", NULL);
  if (ClkOwnerSym != NULL) {
    ClkOwnerNode = OverlayResolveSymbol (BaseFdt, ClkOwnerSym);
    if (ClkOwnerNode >= 0) {
      if (ClkPinctrl != NULL) {
        (VOID)FdtDeviceSetPinctrlState (BaseFdt, ClkOwnerNode, ClkPinctrl);
      }

      if (ClkName != NULL) {
        if (!EFI_ERROR (FdtHelperGetU32 (Dtbo, ProbeNode, "clock-rate-hz", &ClkRateHz)) && (ClkRateHz > 0)) {
          (VOID)FdtDeviceSetClockRate (BaseFdt, ClkOwnerNode, ClkName, ClkRateHz);
        }

        if (!EFI_ERROR (FdtDeviceEnableClock (BaseFdt, ClkOwnerNode, ClkName, TRUE))) {
          ClkStarted = TRUE;
        }
      }

      if (!EFI_ERROR (FdtHelperGetU32 (Dtbo, ProbeNode, "clock-delay-ms", &ClkDelayMs)) && (ClkDelayMs > 0)) {
        MicroSecondDelay ((UINTN)ClkDelayMs * 1000);
      }
    }
  }

  //
  // 3. Main pre-probe GPIO sequence (camera release or touch reset/address strap).
  //
  RunGpioSequence (BaseFdt, Dtbo, ProbeNode, "gpio-seq");

  //
  // 4. Open probe I2C bus (reuses existing FDT_I2C_BUS_PROTOCOL or temporarily
  //    brings up a disabled sunxi-twi-v101).
  //
  Status = OverlayProbeI2cOpen (BaseFdt, Dtbo, ProbeNode, &I2c);
  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  I2cOpened = TRUE;

  //
  // 5. Optional absent-address check (e.g. distinguish Radxa 8HD from RPi Display 2
  //    which has an MCU at 0x45 alongside GT911 at 0x5D).
  //
  AbsentAddrs = FdtGetProp (Dtbo, ProbeNode, "i2c-absent-addrs", &AbsentLen);
  if ((AbsentAddrs != NULL) && (AbsentLen >= (INT32)sizeof (UINT32))) {
    UINTN  AbsentCount = (UINTN)AbsentLen / sizeof (UINT32);
    for (Idx = 0; Idx < AbsentCount; Idx++) {
      UINT16  AbsAddr = (UINT16)Fdt32ToCpu (AbsentAddrs[Idx]);
      UINT8   Dummy   = 0;
      if (!EFI_ERROR (OverlayProbeI2cTransfer (&I2c, AbsAddr, &Dummy, 1, NULL, 0))) {
        DEBUG ((DEBUG_INFO, "FdtOverlay: [%a] skipped (absent-addr 0x%02x ACKed)\n", Cand->Title, AbsAddr));
        goto Cleanup;
      }
    }
  }

  //
  // 6. Read register from each candidate I2C address and match against pattern.
  //
  Addrs = FdtGetProp (Dtbo, ProbeNode, "i2c-addrs", &AddrsLen);
  if ((Addrs == NULL) || (AddrsLen < (INT32)sizeof (UINT32))) {
    goto Cleanup;
  }

  (VOID)FdtHelperGetU32 (Dtbo, ProbeNode, "i2c-reg", &RegAddr);
  (VOID)FdtHelperGetU32 (Dtbo, ProbeNode, "i2c-reg-bytes", &RegBytes);
  (VOID)FdtHelperGetU32 (Dtbo, ProbeNode, "i2c-read-bytes", &ReadBytes);
  if ((RegBytes != 1) && (RegBytes != 2)) {
    RegBytes = 1;
  }

  if ((ReadBytes == 0) || (ReadBytes > MAX_READ_BYTES)) {
    ReadBytes = 1;
  }

  if (RegBytes == 1) {
    RegBuf[0] = (UINT8)(RegAddr & 0xFFU);
  } else {
    RegBuf[0] = (UINT8)((RegAddr >> 8) & 0xFFU);
    RegBuf[1] = (UINT8)(RegAddr & 0xFFU);
  }

  MatchProp = FdtGetProp (Dtbo, ProbeNode, "i2c-match", &MatchLen);
  MaskProp  = FdtGetProp (Dtbo, ProbeNode, "i2c-mask", &MaskLen);

  {
    UINTN  AddrCount = (UINTN)AddrsLen / sizeof (UINT32);
    for (Idx = 0; Idx < AddrCount; Idx++) {
      UINT16  Addr7 = (UINT16)Fdt32ToCpu (Addrs[Idx]);
      ZeroMem (Data, ReadBytes);
      Status = OverlayProbeI2cTransfer (&I2c, Addr7, RegBuf, RegBytes, Data, ReadBytes);
      if (EFI_ERROR (Status)) {
        continue;
      }

      if (MatchI2cPattern (Data, ReadBytes, MatchProp, (MatchLen > 0) ? (UINTN)MatchLen : 0, MaskProp, (MaskLen > 0) ? (UINTN)MaskLen : 0)) {
        Matched      = TRUE;
        *MatchedAddr = Addr7;
        CopyMem (ReadOut, Data, ReadBytes);
        *ReadOutLen  = ReadBytes;
        break;
      }
    }
  }

Cleanup:
  if (I2cOpened) {
    OverlayProbeI2cClose (&I2c, Matched);
  }

  if (!Matched) {
    RunGpioSequence (BaseFdt, Dtbo, ProbeNode, "gpio-cleanup");
    if (ClkStarted && (ClkOwnerNode >= 0) && (ClkName != NULL)) {
      (VOID)FdtDeviceEnableClock (BaseFdt, ClkOwnerNode, ClkName, FALSE);
    }

    if ((ClkOwnerNode >= 0) && (ClkPinctrlSleep != NULL)) {
      (VOID)FdtDeviceSetPinctrlState (BaseFdt, ClkOwnerNode, ClkPinctrlSleep);
    }
  }

  return Matched;
}

STATIC
BOOLEAN
IsSlotClaimed (
  IN CONST CHAR8 *CONST  *Claimed,
  IN UINTN               ClaimedCount,
  IN CONST CHAR8         *Slot
  )
{
  UINTN  Idx;

  if ((Slot == NULL) || (Slot[0] == '\0')) {
    return FALSE;
  }

  for (Idx = 0; Idx < ClaimedCount; Idx++) {
    if (AsciiStrCmp (Claimed[Idx], Slot) == 0) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
LoadAndApplyOverlays (
  IN VOID  *BaseFdt
  )
{
  EFI_HANDLE                     *FvHandles = NULL;
  UINTN                          FvCount    = 0;
  UINTN                          FvIdx;
  CONST CHAR8                    *BoardCompat;
  INT32                          BoardCompatLen;
  OVERLAY_CANDIDATE              Candidates[MAX_OVERLAYS];
  UINTN                          CandCount = 0;
  CONST CHAR8                    *ClaimedSlots[MAX_CLAIMED_SLOTS];
  UINTN                          ClaimedCount = 0;
  UINTN                          AppliedCount = 0;
  UINTN                          I;
  UINTN                          J;
  EFI_STATUS                     Status;

  BoardCompat = FdtGetProp (BaseFdt, 0, "compatible", &BoardCompatLen);
  if ((BoardCompat == NULL) || (BoardCompatLen <= 0)) {
    DEBUG ((DEBUG_WARN, "FdtOverlay: base FDT has no root compatible\n"));
    return;
  }

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiFirmwareVolume2ProtocolGuid, NULL, &FvCount, &FvHandles);
  if (EFI_ERROR (Status)) {
    return;
  }

  for (FvIdx = 0; FvIdx < FvCount && CandCount < MAX_OVERLAYS; FvIdx++) {
    EFI_FIRMWARE_VOLUME2_PROTOCOL  *Fv = NULL;
    UINTN                          Instance;

    if (EFI_ERROR (gBS->HandleProtocol (FvHandles[FvIdx], &gEfiFirmwareVolume2ProtocolGuid, (VOID **)&Fv)) || (Fv == NULL)) {
      continue;
    }

    for (Instance = 0; CandCount < MAX_OVERLAYS; Instance++) {
      VOID    *Buf = NULL;
      UINTN   Size = 0;
      UINT32  Auth = 0;
      INT32   ProbeNode;
      INT32   MetaNode;
      CONST CHAR8  *OvCompat;
      INT32        OvCompatLen;
      CONST CHAR8  *Title;
      CONST CHAR8  *Slot;
      UINT32       Priority;

      Status = Fv->ReadSection (
                     Fv,
                     &gFdtOverlayFileGuid,
                     EFI_SECTION_RAW,
                     Instance,
                     &Buf,
                     &Size,
                     &Auth
                     );
      if (EFI_ERROR (Status)) {
        break;
      }

      if ((Buf == NULL) || (Size < sizeof (FDT_HEADER)) || (FdtCheckHeader (Buf) != 0)) {
        if (Buf != NULL) {
          FreePool (Buf);
        }

        continue;
      }

      ProbeNode = FdtPathOffset (Buf, "/edk2-probe");
      if (ProbeNode < 0) {
        FreePool (Buf);
        continue;
      }

      MetaNode = FdtPathOffset (Buf, "/metadata");
      OvCompat = FdtGetProp (Buf, ProbeNode, "compatible", &OvCompatLen);
      if ((OvCompat == NULL) && (MetaNode >= 0)) {
        OvCompat = FdtGetProp (Buf, MetaNode, "compatible", &OvCompatLen);
      }

      if (!StringListsIntersect (OvCompat, OvCompatLen, BoardCompat, BoardCompatLen)) {
        FreePool (Buf);
        continue;
      }

      Title = (MetaNode >= 0) ? FdtGetProp (Buf, MetaNode, "title", NULL) : NULL;
      if (Title == NULL) {
        Title = FdtGetProp (Buf, ProbeNode, "title", NULL);
      }

      Slot     = FdtGetProp (Buf, ProbeNode, "slot", NULL);
      Priority = 100;
      (VOID)FdtHelperGetU32 (Buf, ProbeNode, "priority", &Priority);

      Candidates[CandCount].Dtbo      = Buf;
      Candidates[CandCount].DtboSize  = Size;
      Candidates[CandCount].ProbeNode = ProbeNode;
      Candidates[CandCount].Priority  = Priority;
      Candidates[CandCount].Title     = (Title != NULL) ? Title : "(unnamed overlay)";
      Candidates[CandCount].Slot      = (Slot != NULL) ? Slot : "";
      CandCount++;
    }
  }

  FreePool (FvHandles);

  //
  // Stable insertion sort by priority descending.
  //
  for (I = 1; I < CandCount; I++) {
    OVERLAY_CANDIDATE  Key = Candidates[I];
    J = I;
    while ((J > 0) && (Candidates[J - 1].Priority < Key.Priority)) {
      Candidates[J] = Candidates[J - 1];
      J--;
    }

    Candidates[J] = Key;
  }

  DEBUG ((DEBUG_INFO, "FdtOverlay: %u compatible overlay(s) loaded for \"%a\"\n", (UINT32)CandCount, BoardCompat));

  for (I = 0; I < CandCount; I++) {
    UINT16  MatchedAddr = 0;
    UINT8   ReadOut[MAX_READ_BYTES];
    UINTN   ReadOutLen  = 0;

    if (IsSlotClaimed (ClaimedSlots, ClaimedCount, Candidates[I].Slot)) {
      continue;
    }

    if (!ProbeOverlay (BaseFdt, &Candidates[I], &MatchedAddr, ReadOut, &ReadOutLen)) {
      continue;
    }

    Status = FdtOverlayApply (BaseFdt, Candidates[I].Dtbo, Candidates[I].DtboSize);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_ERROR, "FdtOverlay: matched \"%a\" (slot=%a addr=0x%02x) but apply failed: %r\n",
        Candidates[I].Title, Candidates[I].Slot, MatchedAddr, Status));
      continue;
    }

    DEBUG ((DEBUG_INFO, "FdtOverlay: APPLIED \"%a\" (slot=%a prio=%u addr=0x%02x id=%02x %02x %02x %02x)\n",
      Candidates[I].Title,
      Candidates[I].Slot,
      Candidates[I].Priority,
      MatchedAddr,
      (ReadOutLen > 0) ? ReadOut[0] : 0,
      (ReadOutLen > 1) ? ReadOut[1] : 0,
      (ReadOutLen > 2) ? ReadOut[2] : 0,
      (ReadOutLen > 3) ? ReadOut[3] : 0));

    AppliedCount++;
    if ((Candidates[I].Slot[0] != '\0') && (ClaimedCount < MAX_CLAIMED_SLOTS)) {
      ClaimedSlots[ClaimedCount++] = Candidates[I].Slot;
    }
  }

  for (I = 0; I < CandCount; I++) {
    FreePool (Candidates[I].Dtbo);
  }

  DEBUG ((DEBUG_INFO, "FdtOverlay: discovery complete (%u/%u overlay(s) applied, FDT total=%u bytes)\n",
    (UINT32)AppliedCount, (UINT32)CandCount, FdtTotalSize (BaseFdt)));
}

STATIC
VOID
CloseAllWaitEvents (
  VOID
  )
{
  UINTN  Idx;

  for (Idx = 0; Idx < ARRAY_SIZE (mWaitEvents); Idx++) {
    if (mWaitEvents[Idx] != NULL) {
      gBS->CloseEvent (mWaitEvents[Idx]);
      mWaitEvents[Idx] = NULL;
    }
  }

  if (mEndOfDxeEvent != NULL) {
    gBS->CloseEvent (mEndOfDxeEvent);
    mEndOfDxeEvent = NULL;
  }
}

STATIC
VOID
SignalOverlaysReady (
  VOID
  )
{
  EFI_HANDLE  Handle;

  Handle = NULL;
  gBS->InstallMultipleProtocolInterfaces (&Handle, &gFdtOverlaysReadyProtocolGuid, NULL, NULL);
}

STATIC
VOID
EFIAPI
OnProviderReady (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  VOID  *Fdt;

  if (mOverlaysDone) {
    return;
  }

  Fdt = FdtHelperGetHobFdt ();
  if ((Fdt == NULL) || !CoreProvidersReady (Fdt)) {
    return;
  }

  mOverlaysDone = TRUE;
  CloseAllWaitEvents ();

  LoadAndApplyOverlays (Fdt);
  SignalOverlaysReady ();
}

STATIC
VOID
EFIAPI
OnEndOfDxe (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mOverlaysDone) {
    return;
  }

  mOverlaysDone = TRUE;
  CloseAllWaitEvents ();

  DEBUG ((DEBUG_ERROR, "FdtOverlay: core providers still not ready at EndOfDxe; skipping overlays and signaling ready\n"));
  SignalOverlaysReady ();
}

EFI_STATUS
EFIAPI
FdtOverlayDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Fdt;
  UINTN       Idx;
  EFI_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  if (CoreProvidersReady (Fdt)) {
    OnProviderReady (NULL, NULL);
    return EFI_SUCCESS;
  }

  for (Idx = 0; Idx < ARRAY_SIZE (mCoreProviderGuids); Idx++) {
    Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnProviderReady, NULL, &mWaitEvents[Idx]);
    if (EFI_ERROR (Status)) {
      CloseAllWaitEvents ();
      return Status;
    }

    Status = gBS->RegisterProtocolNotify (mCoreProviderGuids[Idx], mWaitEvents[Idx], &mWaitRegs[Idx]);
    if (EFI_ERROR (Status)) {
      CloseAllWaitEvents ();
      return Status;
    }
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  OnEndOfDxe,
                  NULL,
                  &gEfiEndOfDxeEventGroupGuid,
                  &mEndOfDxeEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "FdtOverlay: failed to register EndOfDxe fallback: %r\n", Status));
  }

  return EFI_SUCCESS;
}
