/** @file
  Keep alive a watchdog that an earlier stage left running.

  If the SoC watchdog (DT "allwinner,wdt-v103") is already enabled when
  this driver loads -- the USB (FEL) loader does that with --keep-watchdog,
  so that a hang during bring-up resets the board back into FEL -- feed it
  from a periodic timer and stop it at ExitBootServices. A hang at raised
  TPL, an ASSERT (breakpoint) or a crash stops the feeding and the board
  resets. If the watchdog is off, nothing is done.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>

// A733 UM 8.3.6 (WDT v103)
#define WDT_CTRL      0x0C
#define   WDT_RESTART   ((0xA57U << 1) | 1)
#define WDT_MODE      0x14
#define   WDT_KEY       0x16AA0000
#define   WDT_ENABLE    BIT0

#define FEED_PERIOD_100NS  (4ULL * 10 * 1000 * 1000)    // 4 s

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,wdt-v103",
  NULL
};

STATIC UINTN      mBase;
STATIC EFI_EVENT  mFeedEvent;
STATIC EFI_EVENT  mExitBootServicesEvent;

STATIC
VOID
EFIAPI
Feed (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  MmioWrite32 (mBase + WDT_CTRL, WDT_RESTART);
}

STATIC
VOID
EFIAPI
Stop (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  MmioWrite32 (mBase + WDT_MODE, WDT_KEY);
}

EFI_STATUS
EFIAPI
SunxiWatchdogDxeEntryPoint (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Fdt;
  INT32       Node;
  UINT64      Base;
  EFI_STATUS  Status;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    return EFI_NOT_FOUND;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, NULL);
  if ((Node < 0) || EFI_ERROR (FdtHelperGetReg (Fdt, Node, 0, &Base, NULL))) {
    return EFI_NOT_FOUND;
  }

  mBase = (UINTN)Base;
  if ((MmioRead32 (mBase + WDT_MODE) & WDT_ENABLE) == 0) {
    return EFI_SUCCESS;
  }

  Feed (NULL, NULL);
  //
  // TPL_NOTIFY: device bring-up often runs in protocol notify functions at
  // TPL_CALLBACK (FdtDeviceWhenReady), which would hold off a callback-level
  // feed for as long as it takes. Feeding is one register write.
  //
  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_NOTIFY, Feed, NULL, &mFeedEvent);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (mFeedEvent, TimerPeriodic, FEED_PERIOD_100NS);
  }

  if (!EFI_ERROR (Status)) {
    Status = gBS->CreateEventEx (
                    EVT_NOTIFY_SIGNAL,
                    TPL_NOTIFY,
                    Stop,
                    NULL,
                    &gEfiEventExitBootServicesGuid,
                    &mExitBootServicesEvent
                    );
  }

  DEBUG ((DEBUG_INFO, "%a: watchdog @ 0x%lx left running by the loader: feeding it (%r)\n", __func__, Base, Status));
  return EFI_SUCCESS;
}
