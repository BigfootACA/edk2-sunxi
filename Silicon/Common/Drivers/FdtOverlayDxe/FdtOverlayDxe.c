/** @file
  Runtime Device Tree Overlay (.dtbo) auto-discovery and application driver.

  Scans all compiled .dtbo blobs packed as RAW sections in gFdtOverlayFileGuid
  inside the firmware volume, filters by root board compatible, orders by
  priority, enforces slot and /metadata/exclusive conflict resolution, runs
  each overlay's declarative /edk2-probe hardware check, and applies matching
  overlays atomically onto the HOB FDT before display and ACPI consumers run.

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

#define MAX_OVERLAYS           64
#define MAX_CLAIMED_SLOTS      32
#define MAX_CLAIMED_EXCLUSIVE  128
#define MAX_READ_BYTES         32

//
// Mode values for /edk2-probe gpio-pre-clock / gpio-seq / gpio-cleanup tuples:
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
  CONST CHAR8    *Exclusive;
  INT32          ExclusiveLen;
} OVERLAY_CANDIDATE;

typedef struct {
  OVERLAY_PROBE_I2C  I2c;
  BOOLEAN            I2cOpened;
  INT32              ClkOwnerNode;
  CONST CHAR8        *ClkName;
  CONST CHAR8        *ClkPinctrlSleep;
  BOOLEAN            ClkStarted;
} OVERLAY_PROBE_STATE;

STATIC EFI_GUID *CONST  mCoreProviderGuids[] = {
  &gFdtClockProtocolGuid,
  &gFdtResetProtocolGuid,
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

  Path = OverlayGetPropString (BaseFdt, SymbolsNode, Symbol);
  if (Path == NULL) {
    return -1;
  }

  return FdtPathOffset (BaseFdt, Path);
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
  INT32       CompatLen;
  UINT32      Phandle;

  if (EFI_ERROR (gBS->LocateProtocol (&gFdtClockProtocolGuid, NULL, &Proto)) ||
      EFI_ERROR (gBS->LocateProtocol (&gFdtResetProtocolGuid, NULL, &Proto)) ||
      EFI_ERROR (gBS->LocateProtocol (&gFdtPinctrlProtocolGuid, NULL, &Proto)) ||
      EFI_ERROR (gBS->LocateProtocol (&gFdtGpioProtocolGuid, NULL, &Proto)))
  {
    return FALSE;
  }

  //
  // If the board has an enabled AXP PMIC, wait until AxpRegulatorDxe has
  // registered its phandled regulators so the FDT is never mutated mid-setup.
  //
  for (Node = 0; Node >= 0; Node = FdtNextNode (BaseFdt, Node, NULL)) {
    BOOLEAN  HasPhandledRail;
    BOOLEAN  AnyRegistered;

    Compat = FdtGetProp (BaseFdt, Node, "compatible", &CompatLen);
    if (!OverlayStringListHasPrefix (Compat, CompatLen, "x-powers,axp", "-pek") ||
        !FdtHelperIsAvailable (BaseFdt, Node))
    {
      continue;
    }

    Regulators = FdtSubnodeOffset (BaseFdt, Node, "regulators");
    if (Regulators < 0) {
      continue;
    }

    //
    // AxpRegister installs all supported rails of a PMIC in a single
    // TPL_CALLBACK batch (skipping unsupported rails such as "rtcldo").
    // Scan all phandled rails so an unsupported first rail cannot stall boot.
    //
    HasPhandledRail = FALSE;
    AnyRegistered   = FALSE;
    for (Rail = FdtFirstSubnode (BaseFdt, Regulators); Rail >= 0; Rail = FdtNextSubnode (BaseFdt, Rail)) {
      Phandle = FdtDeviceGetPhandle (BaseFdt, Rail);
      if (Phandle != 0) {
        HasPhandledRail = TRUE;
        if (FdtDeviceFindProvider (BaseFdt, &gFdtRegulatorProtocolGuid, Phandle) != NULL) {
          AnyRegistered = TRUE;
          break;
        }
      }
    }

    if (HasPhandledRail && !AnyRegistered) {
      return FALSE;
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

  if ((Len % (INT32)(4 * sizeof (UINT32))) != 0) {
    DEBUG ((DEBUG_WARN, "FdtOverlay: %a length %d is not a multiple of 4 cells\n", PropName, Len));
  }

  PioSym  = OverlayGetPropString (Dtbo, ProbeNode, "pio-symbol");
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
        DEBUG ((DEBUG_WARN, "FdtOverlay: unknown GPIO mode %u in %a[%u]\n", Mode, PropName, (UINT32)Idx));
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
  EFI_STATUS              Status;

  Supplies = FdtGetProp (Dtbo, ProbeNode, "supplies", &SupLen);
  if ((Supplies == NULL) || (SupLen <= 0)) {
    return;
  }

  Volts = FdtGetProp (Dtbo, ProbeNode, "supply-microvolt", &VoltsLen);
  for (Pos = 0, Index = 0; Pos < SupLen; Index++) {
    UINTN  SegLen;

    SegLen = AsciiStrnLenS (&Supplies[Pos], (UINTN)(SupLen - Pos));
    if (Pos + (INT32)SegLen >= SupLen) {
      break;
    }

    if (SegLen > 0) {
      SupNode = OverlayResolveSymbol (BaseFdt, &Supplies[Pos]);
      Phandle = (SupNode >= 0) ? FdtDeviceGetPhandle (BaseFdt, SupNode) : 0;
      Reg     = (Phandle != 0) ? FdtDeviceFindProvider (BaseFdt, &gFdtRegulatorProtocolGuid, Phandle) : NULL;
      if (Reg == NULL) {
        DEBUG ((DEBUG_WARN, "FdtOverlay: supply \"%a\" not ready\n", &Supplies[Pos]));
      } else {
        if ((Volts != NULL) && ((INT32)((Index + 1) * sizeof (UINT32)) <= VoltsLen)) {
          UINT32  Uv = Fdt32ToCpu (Volts[Index]);
          if ((Uv != 0) && (Reg->SetVoltage != NULL)) {
            Status = Reg->SetVoltage (Reg, Uv);
            if (EFI_ERROR (Status)) {
              DEBUG ((DEBUG_WARN, "FdtOverlay: supply \"%a\" set %u uV failed: %r\n", &Supplies[Pos], Uv, Status));
            }
          }
        }

        Status = Reg->Enable (Reg, TRUE);
        if (EFI_ERROR (Status)) {
          DEBUG ((DEBUG_WARN, "FdtOverlay: supply \"%a\" enable failed: %r\n", &Supplies[Pos], Status));
        }
      }
    }

    Pos += (INT32)SegLen + 1;
  }

  PowerDelayMs = 0;
  if (!EFI_ERROR (FdtHelperGetU32 (Dtbo, ProbeNode, "power-delay-ms", &PowerDelayMs)) && (PowerDelayMs > 0)) {
    MicroSecondDelay ((UINTN)PowerDelayMs * 1000);
  }
}

/**
  Finalize probe hardware state after probing (and, on match, after overlay
  application). When KeepHardware is FALSE, closes temporary I2C clocks/pinctrl,
  runs gpio-cleanup, and stops any probe MCLK. Shared PMIC rails enabled by
  EnableProbeSupplies() are intentionally left enabled because AxpRegulatorDxe
  does not reference-count rails shared with PCIe, GMAC, or SDMMC.
**/
STATIC
VOID
CleanupProbeHardware (
  IN     CONST VOID           *BaseFdt,
  IN     OVERLAY_CANDIDATE    *Cand,
  IN OUT OVERLAY_PROBE_STATE  *State,
  IN     BOOLEAN              KeepHardware
  )
{
  if (State->I2cOpened) {
    OverlayProbeI2cClose (&State->I2c, KeepHardware);
    State->I2cOpened = FALSE;
  }

  if (!KeepHardware) {
    RunGpioSequence (BaseFdt, Cand->Dtbo, Cand->ProbeNode, "gpio-cleanup");
    if (State->ClkStarted && (State->ClkOwnerNode >= 0) && (State->ClkName != NULL)) {
      (VOID)FdtDeviceEnableClock (BaseFdt, State->ClkOwnerNode, State->ClkName, FALSE);
      State->ClkStarted = FALSE;
    }

    if ((State->ClkOwnerNode >= 0) && (State->ClkPinctrlSleep != NULL)) {
      (VOID)FdtDeviceSetPinctrlState (BaseFdt, State->ClkOwnerNode, State->ClkPinctrlSleep);
    }
  }
}

STATIC
BOOLEAN
ProbeOverlay (
  IN  CONST VOID           *BaseFdt,
  IN  OVERLAY_CANDIDATE    *Cand,
  OUT OVERLAY_PROBE_STATE  *State,
  OUT UINT16               *MatchedAddr,
  OUT UINT8                *ReadOut,
  OUT UINTN                *ReadOutLen
  )
{
  CONST VOID    *Dtbo      = Cand->Dtbo;
  INT32         ProbeNode  = Cand->ProbeNode;
  CONST CHAR8   *ClkOwnerSym;
  CONST CHAR8   *ClkPinctrl;
  UINT32        ClkRateHz    = 0;
  UINT32        ClkDelayMs   = 0;
  BOOLEAN       Matched      = FALSE;
  CONST UINT32  *AbsentAddrs;
  INT32         AbsentLen    = 0;
  CONST UINT32  *Addrs;
  INT32         AddrsLen     = 0;
  UINT32        RegAddr      = 0;
  UINT32        RegBytes     = 1;
  UINT32        ReadBytes    = 1;
  UINT32        ReadDelayMs  = 0;
  CONST UINT8   *MatchProp;
  INT32         MatchLen     = 0;
  CONST UINT8   *MaskProp;
  INT32         MaskLen      = 0;
  UINT8         RegBuf[2];
  UINT8         Data[MAX_READ_BYTES];
  UINTN         Idx;
  EFI_STATUS    Status;

  ZeroMem (State, sizeof (*State));
  State->ClkOwnerNode = -1;
  *MatchedAddr        = 0;
  *ReadOutLen         = 0;

  //
  // 1. Power rails + optional pre-clock GPIO assertion (e.g. sensor PWDN/RST).
  //
  EnableProbeSupplies (BaseFdt, Dtbo, ProbeNode);
  RunGpioSequence (BaseFdt, Dtbo, ProbeNode, "gpio-pre-clock");

  //
  // 2. Optional sensor MCLK / probe clock via FdtDeviceLib.
  //
  ClkOwnerSym            = OverlayGetPropString (Dtbo, ProbeNode, "clock-owner");
  State->ClkName         = OverlayGetPropString (Dtbo, ProbeNode, "clock-name");
  ClkPinctrl             = OverlayGetPropString (Dtbo, ProbeNode, "clock-pinctrl-state");
  State->ClkPinctrlSleep = OverlayGetPropString (Dtbo, ProbeNode, "clock-pinctrl-sleep");
  if (ClkOwnerSym != NULL) {
    State->ClkOwnerNode = OverlayResolveSymbol (BaseFdt, ClkOwnerSym);
    if (State->ClkOwnerNode >= 0) {
      if (ClkPinctrl != NULL) {
        (VOID)FdtDeviceSetPinctrlState (BaseFdt, State->ClkOwnerNode, ClkPinctrl);
      }

      if (State->ClkName != NULL) {
        if (!EFI_ERROR (FdtHelperGetU32 (Dtbo, ProbeNode, "clock-rate-hz", &ClkRateHz)) && (ClkRateHz > 0)) {
          (VOID)FdtDeviceSetClockRate (BaseFdt, State->ClkOwnerNode, State->ClkName, ClkRateHz);
        }

        if (!EFI_ERROR (FdtDeviceEnableClock (BaseFdt, State->ClkOwnerNode, State->ClkName, TRUE))) {
          State->ClkStarted = TRUE;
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
  Status = OverlayProbeI2cOpen (BaseFdt, Dtbo, ProbeNode, &State->I2c);
  if (EFI_ERROR (Status)) {
    goto Cleanup;
  }

  State->I2cOpened = TRUE;

  //
  // 5. Optional absent-address check (non-destructive 1-byte read, e.g. to
  //    distinguish Radxa 8HD from RPi Display 2 which has an MCU at 0x45).
  //
  AbsentAddrs = FdtGetProp (Dtbo, ProbeNode, "i2c-absent-addrs", &AbsentLen);
  if ((AbsentAddrs != NULL) && (AbsentLen >= (INT32)sizeof (UINT32))) {
    UINTN  AbsentCount = (UINTN)AbsentLen / sizeof (UINT32);
    for (Idx = 0; Idx < AbsentCount; Idx++) {
      UINT16  AbsAddr = (UINT16)Fdt32ToCpu (AbsentAddrs[Idx]);
      UINT8   Dummy   = 0;
      if (!EFI_ERROR (OverlayProbeI2cTransfer (&State->I2c, AbsAddr, NULL, 0, &Dummy, 1))) {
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
  (VOID)FdtHelperGetU32 (Dtbo, ProbeNode, "i2c-read-delay-ms", &ReadDelayMs);
  if (RegBytes > 2) {
    DEBUG ((DEBUG_WARN, "FdtOverlay: [%a] unsupported i2c-reg-bytes=%u\n", Cand->Title, RegBytes));
    goto Cleanup;
  }

  if ((ReadBytes == 0) || (ReadBytes > MAX_READ_BYTES)) {
    DEBUG ((DEBUG_WARN, "FdtOverlay: [%a] unsupported i2c-read-bytes=%u\n", Cand->Title, ReadBytes));
    goto Cleanup;
  }

  if (RegBytes == 1) {
    RegBuf[0] = (UINT8)(RegAddr & 0xFFU);
  } else if (RegBytes == 2) {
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
      if ((ReadDelayMs > 0) && (RegBytes > 0)) {
        //
        // Split write + STOP + delay + read for MCUs (e.g. RPi Display 2
        // regulator MCU) that do not support combined repeated-start reads.
        //
        Status = OverlayProbeI2cTransfer (&State->I2c, Addr7, RegBuf, RegBytes, NULL, 0);
        if (!EFI_ERROR (Status)) {
          MicroSecondDelay ((UINTN)ReadDelayMs * 1000);
          Status = OverlayProbeI2cTransfer (&State->I2c, Addr7, NULL, 0, Data, ReadBytes);
        }
      } else {
        Status = OverlayProbeI2cTransfer (
                   &State->I2c,
                   Addr7,
                   (RegBytes > 0) ? RegBuf : NULL,
                   RegBytes,
                   Data,
                   ReadBytes
                   );
      }

      if (EFI_ERROR (Status)) {
        continue;
      }

      if (OverlayMatchI2cPattern (
            Data,
            ReadBytes,
            MatchProp,
            (MatchLen > 0) ? (UINTN)MatchLen : 0,
            MaskProp,
            (MaskLen > 0) ? (UINTN)MaskLen : 0
            ))
      {
        Matched      = TRUE;
        *MatchedAddr = Addr7;
        CopyMem (ReadOut, Data, ReadBytes);
        *ReadOutLen  = ReadBytes;
        break;
      }
    }
  }

Cleanup:
  if (!Matched) {
    CleanupProbeHardware (BaseFdt, Cand, State, FALSE);
  }

  return Matched;
}

STATIC
VOID
LoadAndApplyOverlays (
  IN VOID  *BaseFdt
  )
{
  EFI_HANDLE         *FvHandles = NULL;
  UINTN              FvCount    = 0;
  UINTN              FvIdx;
  CONST CHAR8        *BoardCompat;
  INT32              BoardCompatLen;
  OVERLAY_CANDIDATE  Candidates[MAX_OVERLAYS];
  UINTN              CandCount = 0;
  CONST CHAR8        *ClaimedSlots[MAX_CLAIMED_SLOTS];
  UINTN              ClaimedSlotCount = 0;
  CONST CHAR8        *ClaimedExclusive[MAX_CLAIMED_EXCLUSIVE];
  UINTN              ClaimedExclusiveCount = 0;
  UINTN              AppliedCount          = 0;
  UINTN              I;
  UINTN              J;
  EFI_STATUS         Status;

  BoardCompat = FdtGetProp (BaseFdt, 0, "compatible", &BoardCompatLen);
  if ((BoardCompat == NULL) || (BoardCompatLen <= 1) || (BoardCompat[BoardCompatLen - 1] != '\0')) {
    DEBUG ((DEBUG_WARN, "FdtOverlay: base FDT has no valid root compatible\n"));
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
      VOID         *Buf = NULL;
      UINTN        Size = 0;
      UINT32       Auth = 0;
      INT32        ProbeNode;
      INT32        MetaNode;
      CONST CHAR8  *OvCompat;
      INT32        OvCompatLen;
      CONST CHAR8  *Title;
      CONST CHAR8  *Slot;
      CONST CHAR8  *Exclusive;
      INT32        ExclusiveLen;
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

      if ((Buf == NULL) ||
          (Size < sizeof (FDT_HEADER)) ||
          (FdtCheckHeader (Buf) != 0) ||
          (FdtTotalSize (Buf) > Size))
      {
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

      MetaNode    = FdtPathOffset (Buf, "/metadata");
      OvCompatLen = 0;
      OvCompat    = FdtGetProp (Buf, ProbeNode, "compatible", &OvCompatLen);
      if ((OvCompat == NULL) && (MetaNode >= 0)) {
        OvCompat = FdtGetProp (Buf, MetaNode, "compatible", &OvCompatLen);
      }

      if (!OverlayStringListsIntersect (OvCompat, OvCompatLen, BoardCompat, BoardCompatLen)) {
        FreePool (Buf);
        continue;
      }

      Title = (MetaNode >= 0) ? OverlayGetPropString (Buf, MetaNode, "title") : NULL;
      if (Title == NULL) {
        Title = OverlayGetPropString (Buf, ProbeNode, "title");
      }

      Slot         = OverlayGetPropString (Buf, ProbeNode, "slot");
      ExclusiveLen = 0;
      Exclusive    = (MetaNode >= 0) ? FdtGetProp (Buf, MetaNode, "exclusive", &ExclusiveLen) : NULL;
      if (Exclusive == NULL) {
        Exclusive = FdtGetProp (Buf, ProbeNode, "exclusive", &ExclusiveLen);
      }

      Priority = 100;
      (VOID)FdtHelperGetU32 (Buf, ProbeNode, "priority", &Priority);

      Candidates[CandCount].Dtbo         = Buf;
      Candidates[CandCount].DtboSize     = Size;
      Candidates[CandCount].ProbeNode    = ProbeNode;
      Candidates[CandCount].Priority     = Priority;
      Candidates[CandCount].Title        = (Title != NULL) ? Title : "(unnamed overlay)";
      Candidates[CandCount].Slot         = (Slot != NULL) ? Slot : "";
      Candidates[CandCount].Exclusive    = Exclusive;
      Candidates[CandCount].ExclusiveLen = (Exclusive != NULL) ? ExclusiveLen : 0;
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
    OVERLAY_PROBE_STATE  ProbeState;
    CONST CHAR8          *ConflictTok = NULL;
    UINT16               MatchedAddr  = 0;
    UINT8                ReadOut[MAX_READ_BYTES];
    UINTN                ReadOutLen   = 0;

    if (OverlayIsTokenClaimed (ClaimedSlots, ClaimedSlotCount, Candidates[I].Slot)) {
      continue;
    }

    if (OverlayHasExclusiveConflict (
          ClaimedExclusive,
          ClaimedExclusiveCount,
          Candidates[I].Exclusive,
          Candidates[I].ExclusiveLen,
          &ConflictTok
          ))
    {
      DEBUG ((DEBUG_INFO, "FdtOverlay: [%a] skipped (exclusive resource \"%a\" already claimed)\n",
        Candidates[I].Title, ConflictTok));
      continue;
    }

    if (!ProbeOverlay (BaseFdt, &Candidates[I], &ProbeState, &MatchedAddr, ReadOut, &ReadOutLen)) {
      continue;
    }

    Status = FdtOverlayApply (BaseFdt, Candidates[I].Dtbo, Candidates[I].DtboSize);
    CleanupProbeHardware (BaseFdt, &Candidates[I], &ProbeState, !EFI_ERROR (Status));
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
    if ((Candidates[I].Slot[0] != '\0') && (ClaimedSlotCount < MAX_CLAIMED_SLOTS)) {
      ClaimedSlots[ClaimedSlotCount++] = Candidates[I].Slot;
    }

    if (!OverlayRecordExclusiveTokens (
           ClaimedExclusive,
           &ClaimedExclusiveCount,
           MAX_CLAIMED_EXCLUSIVE,
           Candidates[I].Exclusive,
           Candidates[I].ExclusiveLen
           ))
    {
      DEBUG ((DEBUG_WARN, "FdtOverlay: claimed-exclusive table full (%u entries)\n", (UINT32)MAX_CLAIMED_EXCLUSIVE));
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
