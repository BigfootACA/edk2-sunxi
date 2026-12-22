/** @file
  EFI_RNG_PROTOCOL from the Allwinner CE v5 TRNG: a HASH/RBG task (TRNG,
  SHA256 post-processing, multiples of 32 bytes) on the non-secure
  interface, completion polled. Follows the vendor ce_trng_get_random().

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtDeviceLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/Rng.h>

//
// Non-secure CE registers (UM 19.1.7).
//
#define CE_TDA0             0x0000      // task descriptor address 31:0
#define CE_TDA1             0x0004      // task descriptor address 39:32
#define CE_ICR              0x0008      // per-channel interrupt enable
#define CE_ISR              0x000C      // 2 bits per channel: 1 done, 2 failed; write 3 to clear
#define   CE_ISR_DONE       1
#define   CE_ISR_FAILED     2
#define   CE_ISR_ALL        0xFF
#define CE_TLR              0x0010
#define   CE_TLR_HASH_RBG   BIT10       // TASK_LOAD_HASH
#define CE_ESR              0x0018      // 8-bit error code per channel
#define CE_LPC              0x00D0
#define   CE_LPC_DBL_ENT    BIT1        // TRNG double entropy source (BSP CE_DBL_ENT_SRC_EN, sun60iw2)

//
// HASH/RBG task descriptor (UM 19.1.4.14, BSP ce_new_task_desc_t with byte
// addressing): addresses are 40-bit little-endian byte fields.
//
#define CE_CTL_CHANNEL(c)   ((UINT32)(c))
#define CE_CTL_LPKG         BIT12       // last package
#define CE_CTL_IE           BIT16       // interrupt (status) for this task
#define CE_CMD_HASH(h)      ((UINT32)(h))
#define CE_CMD_RBG(r)       ((UINT32)(r) << 8)
#define CE_HASH_SHA256      3
#define CE_RBG_TRNG         2

#define CE_CHANNEL          0
#define CE_TRNG_BLOCK       32          // output granule (SHA256 post-processing)
#define CE_TRNG_CHUNK       2048        // bytes per task
#define CE_TIMEOUT_US       100000

#pragma pack(1)
typedef struct {
  UINT8     SrcAddr[5];
  UINT8     DstAddr[5];
  UINT8     Pad[2];
  UINT32    SrcLen;                     // bytes
  UINT32    DstLen;                     // bytes
} CE_SG;

typedef struct {
  UINT32    CommCtl;
  UINT32    MainCmd;
  UINT8     DataLen[5];
  UINT8     KeyAddr[5];
  UINT8     IvAddr[5];
  UINT8     Pad;
  CE_SG     Sg[8];
  UINT8     NextSgAddr[5];
  UINT8     NextTaskAddr[5];
  UINT8     Pad2[2];
  UINT32    Reserved[3];                // total data length (hash only)
} CE_HASH_TASK;
#pragma pack()

STATIC_ASSERT (sizeof (CE_SG) == 20, "CE scatter entry is 5 words");
STATIC_ASSERT (sizeof (CE_HASH_TASK) == 208, "CE HASH/RBG descriptor is 52 words");

//
// One page, mapped write-back: the descriptor at the start, the output
// buffer at an offset of its own cache lines.
//
#define CE_DMA_OUTPUT_OFFSET  256

STATIC UINTN            mCeBase;
STATIC CE_HASH_TASK     *mTask;
STATIC UINT8            *mOutput;
STATIC UINT8            mLastBlock[CE_TRNG_BLOCK];
STATIC EFI_RNG_PROTOCOL mRng;

STATIC
VOID
CeSetAddr (
  OUT UINT8  *Field,
  IN  UINT64 Address
  )
{
  UINTN  Index;

  for (Index = 0; Index < 5; Index++) {
    Field[Index] = (UINT8)RShiftU64 (Address, 8 * Index);
  }
}

/**
  Run one TRNG task producing Length bytes (a multiple of 32, at most
  CE_TRNG_CHUNK) into mOutput.
**/
STATIC
EFI_STATUS
CeTrngRun (
  IN UINTN  Length
  )
{
  UINT32  Isr;
  UINTN   Waited;

  ZeroMem (mTask, sizeof (*mTask));
  mTask->CommCtl = CE_CTL_CHANNEL (CE_CHANNEL) | CE_CTL_LPKG | CE_CTL_IE;
  mTask->MainCmd = CE_CMD_RBG (CE_RBG_TRNG) | CE_CMD_HASH (CE_HASH_SHA256);
  CeSetAddr (mTask->Sg[0].DstAddr, (UINTN)mOutput);
  mTask->Sg[0].DstLen = (UINT32)Length;

  //
  // The descriptor goes out to memory; the output lines are invalidated so
  // no dirty line can be evicted over the CE's data.
  //
  WriteBackDataCacheRange (mTask, sizeof (*mTask));
  InvalidateDataCacheRange (mOutput, Length);

  MmioWrite32 (mCeBase + CE_ISR, CE_ISR_ALL);
  MmioOr32 (mCeBase + CE_ICR, BIT0 << CE_CHANNEL);
  MmioWrite32 (mCeBase + CE_TDA0, (UINT32)(UINTN)mTask);
  MmioWrite32 (mCeBase + CE_TDA1, (UINT32)RShiftU64 ((UINTN)mTask, 32));
  MmioWrite32 (mCeBase + CE_TLR, CE_TLR_HASH_RBG);

  for (Waited = 0; ; Waited += 10) {
    Isr = MmioRead32 (mCeBase + CE_ISR) & CE_ISR_ALL;
    if (Isr != 0) {
      break;
    }

    if (Waited >= CE_TIMEOUT_US) {
      break;
    }

    MicroSecondDelay (10);
  }

  MmioWrite32 (mCeBase + CE_ISR, CE_ISR_ALL);
  MmioAnd32 (mCeBase + CE_ICR, ~(UINT32)(BIT0 << CE_CHANNEL));

  if (((Isr >> (2 * CE_CHANNEL)) & 3) != CE_ISR_DONE) {
    DEBUG ((
      DEBUG_ERROR,
      "%a: TRNG task %a (ISR 0x%x, ESR 0x%x)\n",
      __func__,
      (Isr == 0) ? "timed out" : "failed",
      Isr,
      MmioRead32 (mCeBase + CE_ESR)
      ));
    return EFI_DEVICE_ERROR;
  }

  InvalidateDataCacheRange (mOutput, Length);
  return EFI_SUCCESS;
}

/**
  Fill Buffer with Length TRNG bytes. Every 32-byte block is compared with
  the previous one (continuous test): a repeat means a stuck source.
**/
STATIC
EFI_STATUS
CeTrngRead (
  OUT UINT8  *Buffer,
  IN  UINTN  Length
  )
{
  EFI_TPL     OldTpl;
  UINTN       Chunk;
  UINTN       Offset;
  EFI_STATUS  Status;

  Status = EFI_SUCCESS;
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  while (Length > 0) {
    Chunk  = MIN (Length, CE_TRNG_CHUNK);
    Status = CeTrngRun (ALIGN_VALUE (Chunk, CE_TRNG_BLOCK));
    if (EFI_ERROR (Status)) {
      break;
    }

    for (Offset = 0; Offset < ALIGN_VALUE (Chunk, CE_TRNG_BLOCK); Offset += CE_TRNG_BLOCK) {
      if (CompareMem (mOutput + Offset, mLastBlock, CE_TRNG_BLOCK) == 0) {
        DEBUG ((DEBUG_ERROR, "%a: repeated TRNG output\n", __func__));
        Status = EFI_DEVICE_ERROR;
        break;
      }

      CopyMem (mLastBlock, mOutput + Offset, CE_TRNG_BLOCK);
    }

    if (EFI_ERROR (Status)) {
      break;
    }

    CopyMem (Buffer, mOutput, Chunk);
    Buffer += Chunk;
    Length -= Chunk;
  }

  ZeroMem (mOutput, CE_TRNG_CHUNK);
  gBS->RestoreTPL (OldTpl);
  return Status;
}

STATIC
EFI_STATUS
EFIAPI
CeRngGetInfo (
  IN     EFI_RNG_PROTOCOL   *This,
  IN OUT UINTN              *RNGAlgorithmListSize,
  OUT    EFI_RNG_ALGORITHM  *RNGAlgorithmList
  )
{
  if ((This == NULL) || (RNGAlgorithmListSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (*RNGAlgorithmListSize < sizeof (EFI_RNG_ALGORITHM)) {
    *RNGAlgorithmListSize = sizeof (EFI_RNG_ALGORITHM);
    return EFI_BUFFER_TOO_SMALL;
  }

  if (RNGAlgorithmList == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  *RNGAlgorithmListSize = sizeof (EFI_RNG_ALGORITHM);
  CopyGuid (RNGAlgorithmList, &gEfiRngAlgorithmRaw);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
CeRngGetRng (
  IN  EFI_RNG_PROTOCOL   *This,
  IN  EFI_RNG_ALGORITHM  *RNGAlgorithm  OPTIONAL,
  IN  UINTN              RNGValueLength,
  OUT UINT8              *RNGValue
  )
{
  if ((This == NULL) || (RNGValueLength == 0) || (RNGValue == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((RNGAlgorithm != NULL) && !CompareGuid (RNGAlgorithm, &gEfiRngAlgorithmRaw)) {
    return EFI_UNSUPPORTED;
  }

  return CeTrngRead (RNGValue, RNGValueLength);
}

STATIC
VOID
EFIAPI
CeReady (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN VOID        *Context
  )
{
  UINT64      Base;
  UINT32      Rate;
  UINT8       Sample[2][CE_TRNG_BLOCK];
  VOID        *Dma;
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;

  if (EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, NULL))) {
    return;
  }

  Status = FdtDeviceEnable (Fdt, Node);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: enable: %r\n", __func__, Status));
    return;
  }

  //
  // The vendor DT gives the CE clock rate in "clock-frequency"; the CCU
  // picks the parent (PLL_PERI0 400M) for it.
  //
  if (!EFI_ERROR (FdtHelperGetU32 (Fdt, Node, "clock-frequency", &Rate))) {
    FdtDeviceSetClockRate (Fdt, Node, "ce_clk", Rate);
  }

  Dma = AllocatePages (1);
  if (Dma == NULL) {
    return;
  }

  mCeBase = (UINTN)Base;
  mTask   = Dma;
  mOutput = (UINT8 *)Dma + CE_DMA_OUTPUT_OFFSET;
  ASSERT (CE_DMA_OUTPUT_OFFSET + CE_TRNG_CHUNK <= EFI_PAGE_SIZE);

  // BSP: the double entropy source is to be enabled with the CE.
  MmioOr32 (mCeBase + CE_LPC, CE_LPC_DBL_ENT);

  //
  // Start-up test: two blocks that are neither all-zero nor equal.
  //
  SetMem (mLastBlock, sizeof (mLastBlock), 0);
  Status = CeTrngRead (Sample[0], sizeof (Sample));
  if (!EFI_ERROR (Status) && IsZeroBuffer (Sample[0], CE_TRNG_BLOCK)) {
    Status = EFI_DEVICE_ERROR;
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: CE @ 0x%lx: TRNG start-up test failed: %r\n", __func__, Base, Status));
    FreePages (Dma, 1);
    return;
  }

  mRng.GetInfo = CeRngGetInfo;
  mRng.GetRNG  = CeRngGetRng;
  Handle       = NULL;
  Status       = gBS->InstallMultipleProtocolInterfaces (&Handle, &gEfiRngProtocolGuid, &mRng, NULL);
  DEBUG ((
    DEBUG_INFO,
    "%a: CE @ 0x%lx TRNG, sample %02x%02x%02x%02x...: %r\n",
    __func__,
    Base,
    Sample[1][0],
    Sample[1][1],
    Sample[1][2],
    Sample[1][3],
    Status
    ));
  ZeroMem (Sample, sizeof (Sample));
}

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,sunxi-ce",               // vendor DT (BSP drivers/ce)
  NULL
};

EFI_STATUS
EFIAPI
SunxiCeRngDxeEntryPoint (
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

  Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, &Match);
  if ((Node < 0) || !FdtHelperIsAvailable (Fdt, Node)) {
    return EFI_NOT_FOUND;
  }

  return FdtDeviceWhenReady (Fdt, Node, CeReady, NULL);
}
