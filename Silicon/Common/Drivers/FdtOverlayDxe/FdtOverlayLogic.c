/** @file
  Pure, platform-independent matching, conflict-resolution, string-list, and
  TWI divider helpers for FdtOverlayDxe (also unit-tested directly on host).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/FdtLib.h>

#include "FdtOverlayProbe.h"

CONST CHAR8 *
OverlayGetPropString (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Name
  )
{
  CONST CHAR8  *Val;
  INT32        Len;

  if ((Fdt == NULL) || (Node < 0) || (Name == NULL)) {
    return NULL;
  }

  Val = FdtGetProp (Fdt, Node, Name, &Len);
  if ((Val == NULL) || (Len <= 1) || (Val[Len - 1] != '\0')) {
    return NULL;
  }

  return Val;
}

BOOLEAN
OverlayStringListsIntersect (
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

  for (PosA = 0; PosA < LenA; ) {
    UINTN  SegLen;

    SegLen = AsciiStrnLenS (&ListA[PosA], (UINTN)(LenA - PosA));
    if (PosA + (INT32)SegLen >= LenA) {
      break;
    }

    if ((SegLen > 0) && (FdtStringListContains (ListB, LenB, &ListA[PosA]) == 1)) {
      return TRUE;
    }

    PosA += (INT32)SegLen + 1;
  }

  return FALSE;
}

BOOLEAN
OverlayStringListHasPrefix (
  IN CONST CHAR8  *List,
  IN INT32        Len,
  IN CONST CHAR8  *Prefix,
  IN CONST CHAR8  *ExcludeSubstring OPTIONAL
  )
{
  UINTN  PrefixLen;
  INT32  Pos;

  if ((List == NULL) || (Len <= 0) || (Prefix == NULL)) {
    return FALSE;
  }

  PrefixLen = AsciiStrLen (Prefix);
  for (Pos = 0; Pos < Len; ) {
    UINTN  SegLen;

    SegLen = AsciiStrnLenS (&List[Pos], (UINTN)(Len - Pos));
    if (Pos + (INT32)SegLen >= Len) {
      break;
    }

    if ((SegLen >= PrefixLen) &&
        (AsciiStrnCmp (&List[Pos], Prefix, PrefixLen) == 0) &&
        ((ExcludeSubstring == NULL) || (AsciiStrStr (&List[Pos], ExcludeSubstring) == NULL)))
    {
      return TRUE;
    }

    Pos += (INT32)SegLen + 1;
  }

  return FALSE;
}

BOOLEAN
OverlayMatchI2cPattern (
  IN CONST UINT8  *Data,
  IN UINTN        ReadBytes,
  IN CONST UINT8  *MatchProp OPTIONAL,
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

  if ((Data == NULL) || (ReadBytes == 0) || ((MatchLen % ReadBytes) != 0)) {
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

BOOLEAN
OverlayIsTokenClaimed (
  IN CONST CHAR8 *CONST  *Claimed,
  IN UINTN               ClaimedCount,
  IN CONST CHAR8         *Token
  )
{
  UINTN  Idx;

  if ((Claimed == NULL) || (Token == NULL) || (Token[0] == '\0')) {
    return FALSE;
  }

  for (Idx = 0; Idx < ClaimedCount; Idx++) {
    if ((Claimed[Idx] != NULL) && (AsciiStrCmp (Claimed[Idx], Token) == 0)) {
      return TRUE;
    }
  }

  return FALSE;
}

BOOLEAN
OverlayHasExclusiveConflict (
  IN  CONST CHAR8 *CONST  *Claimed,
  IN  UINTN               ClaimedCount,
  IN  CONST CHAR8         *ExclusiveList OPTIONAL,
  IN  INT32               ExclusiveLen,
  OUT CONST CHAR8         **ConflictOut OPTIONAL
  )
{
  INT32  Pos;

  if (ConflictOut != NULL) {
    *ConflictOut = NULL;
  }

  if ((Claimed == NULL) || (ClaimedCount == 0) || (ExclusiveList == NULL) || (ExclusiveLen <= 0)) {
    return FALSE;
  }

  for (Pos = 0; Pos < ExclusiveLen; ) {
    UINTN  SegLen;

    SegLen = AsciiStrnLenS (&ExclusiveList[Pos], (UINTN)(ExclusiveLen - Pos));
    if (Pos + (INT32)SegLen >= ExclusiveLen) {
      break;
    }

    if ((SegLen > 0) && OverlayIsTokenClaimed (Claimed, ClaimedCount, &ExclusiveList[Pos])) {
      if (ConflictOut != NULL) {
        *ConflictOut = &ExclusiveList[Pos];
      }

      return TRUE;
    }

    Pos += (INT32)SegLen + 1;
  }

  return FALSE;
}

BOOLEAN
OverlayRecordExclusiveTokens (
  IN OUT CONST CHAR8  **Claimed,
  IN OUT UINTN        *ClaimedCount,
  IN     UINTN        MaxClaimed,
  IN     CONST CHAR8  *ExclusiveList OPTIONAL,
  IN     INT32        ExclusiveLen
  )
{
  INT32    Pos;
  BOOLEAN  AllRecorded = TRUE;

  if ((Claimed == NULL) || (ClaimedCount == NULL) || (ExclusiveList == NULL) || (ExclusiveLen <= 0)) {
    return TRUE;
  }

  for (Pos = 0; Pos < ExclusiveLen; ) {
    UINTN  SegLen;

    SegLen = AsciiStrnLenS (&ExclusiveList[Pos], (UINTN)(ExclusiveLen - Pos));
    if (Pos + (INT32)SegLen >= ExclusiveLen) {
      break;
    }

    if ((SegLen > 0) && !OverlayIsTokenClaimed (Claimed, *ClaimedCount, &ExclusiveList[Pos])) {
      if (*ClaimedCount < MaxClaimed) {
        Claimed[(*ClaimedCount)++] = &ExclusiveList[Pos];
      } else {
        AllRecorded = FALSE;
      }
    }

    Pos += (INT32)SegLen + 1;
  }

  return AllRecorded;
}

UINT32
OverlayCalcTwiCcr (
  IN UINT64  InputHz,
  IN UINT32  TargetHz
  )
{
  UINT32  BestCcr;
  UINT64  BestRate;
  UINT32  N;
  UINT32  M;

  if (InputHz == 0) {
    InputHz = 24000000;
  }

  if (TargetHz == 0) {
    TargetHz = 100000;
  }

  //
  // Fallback to the slowest divider (M=15, N=7) so an unreachable low
  // TargetHz never overclocks the I2C bus.
  //
  BestCcr  = (15U << 3) | 7U;
  BestRate = 0;
  for (N = 0; N < 8; N++) {
    for (M = 0; M < 16; M++) {
      UINT64  Rate = DivU64x32 (InputHz, 10U * (M + 1U) * (1U << N));
      if ((Rate <= TargetHz) && (Rate > BestRate)) {
        BestRate = Rate;
        BestCcr  = (M << 3) | N;
      }
    }
  }

  return BestCcr;
}
