/** @file
  RealTimeClockLib for Allwinner SoCs: the RTC block of the SoC (VCC_RTC
  domain, keeps counting while the system is off).

  The counter is a 16-bit day count plus hour / minute / second; the day
  count is taken as days since 1970-01-01, as Linux sun6i-rtc does for
  RTCs that count days, so the firmware and the OS agree. The time is
  stored as given (the caller's local time, as VirtualRealTimeClockLib
  does; RealTimeClockRuntimeDxe keeps the time zone). The RTC is located
  through the device tree; its MMIO page is a runtime region so the OS can
  use GetTime() / SetTime() after SetVirtualAddressMap().

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FdtHelperLib.h>
#include <Library/FdtLib.h>
#include <Library/IoLib.h>
#include <Library/RealTimeClockLib.h>
#include <Library/TimeBaseLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeLib.h>

//
// A733 UM 9.1.6 / 9.1.7 (RTC v201).
//
#define RTC_LOSC_CTRL            0x0000
#define   LOSC_CTRL_KEY          0x16AA0000 // KEY_FIELD, needed to change bits 1:0
#define   LOSC_CTRL_SRC_SEL      BIT0       // LOSC source: 1 external crystal, 0 RC16M / 500
#define   RTC_SRC_DIV24M         BIT1
#define   LOSC_CTRL_EXT_EN       BIT4       // external 32.768 kHz crystal enable
#define   LOSC_CTRL_DAY_ACCE     BIT7       // a DAY write is still being taken over
#define   LOSC_CTRL_HMS_ACCE     BIT8       // an HH-MM-SS write is still being taken over
#define   LOSC_CTRL_AUTO_SEL_EN  BIT14      // fall back to the RC when the crystal stops
#define   LOSC_CTRL_AUTO_DIS     BIT15      // auto switch function disable
#define RTC_LOSC_AUTO_SWT_STA    0x0004
#define   LOSC_SRC_SEL_STA       BIT0       // 1: external 32.768 kHz crystal, 0: internal RC
#define   EXT_LOSC_STA           BIT2       // 1: crystal abnormal (valid with auto switch on)
#define RTC_INTOSC_AUTO_CALI     0x000C
#define   RC_CALI_SELECT         BIT0
#define   RC_CALI_ENABLE         BIT1
#define   RC_CALI_WINDOW         (BIT2 | BIT3)
#define   RC_CALI_128MS          BIT3
#define RTC_XO_CTRL0             0x0160
#define   DCXO_READY             (BIT1 | BIT28)
#define RTC_DAY                  0x0010     // 15:0 day counter
#define RTC_HH_MM_SS             0x0014     // 20:16 hour, 13:8 minute, 5:0 second

#define RTC_MAX_DAYS             0xFFFF
#define RTC_ACCESS_TIMEOUT_US    (2 * 1000 * 1000)   // a write is taken over within 1 s (UM)

STATIC CONST CHAR8 *CONST  mCompatibles[] = {
  "allwinner,rtc-v201",
  NULL
};

STATIC UINTN      mRtcBase;
STATIC EFI_EVENT  mVirtualAddressChangeEvent;

STATIC
VOID
EFIAPI
RtcVirtualAddressChange (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (0, (VOID **)&mRtcBase);
}

/**
  Wait until the RTC has taken over the previous time write (only then may
  the time be written again).
**/
STATIC
EFI_STATUS
RtcWaitAccess (
  VOID
  )
{
  UINTN  Waited;

  for (Waited = 0; Waited < RTC_ACCESS_TIMEOUT_US; Waited += 100) {
    if ((MmioRead32 (mRtcBase + RTC_LOSC_CTRL) & (LOSC_CTRL_DAY_ACCE | LOSC_CTRL_HMS_ACCE)) == 0) {
      return EFI_SUCCESS;
    }

    MicroSecondDelay (100);
  }

  return EFI_DEVICE_ERROR;
}

/**
  Count from the external 32.768 kHz crystal instead of the internal RC
  (whose frequency is off by up to several percent). Out of reset, and
  until an OS driver such as the vendor Linux RTC CCU switches it, the RTC
  counts from the RC. UM 9.1.5.1 (c): with the auto switch on (the RTC
  falls back to the RC if the crystal stops), enable the crystal, check it
  runs (EXT_LOSC_STA clear three times), then select it.
**/
STATIC
VOID
RtcSelectCrystal (
  VOID
  )
{
  UINT32  Ctrl;
  UINTN   Good;
  UINTN   Tries;

  if ((MmioRead32 (mRtcBase + RTC_LOSC_AUTO_SWT_STA) & LOSC_SRC_SEL_STA) != 0) {
    return;
  }

  Ctrl = MmioRead32 (mRtcBase + RTC_LOSC_CTRL) & 0xFFFF & ~(LOSC_CTRL_DAY_ACCE | LOSC_CTRL_HMS_ACCE);
  Ctrl = (Ctrl & ~LOSC_CTRL_AUTO_DIS) | LOSC_CTRL_AUTO_SEL_EN | LOSC_CTRL_EXT_EN;
  MmioWrite32 (mRtcBase + RTC_LOSC_CTRL, LOSC_CTRL_KEY | Ctrl);

  for (Good = 0, Tries = 0; (Good < 3) && (Tries < 1000); Tries++) {
    MicroSecondDelay (10);
    Good = ((MmioRead32 (mRtcBase + RTC_LOSC_AUTO_SWT_STA) & EXT_LOSC_STA) == 0) ? Good + 1 : 0;
  }

  if (Good < 3) {
    DEBUG ((DEBUG_WARN, "%a: 32.768 kHz crystal not running; RTC stays on the RC\n", __func__));
    return;
  }

  MmioWrite32 (mRtcBase + RTC_LOSC_CTRL, LOSC_CTRL_KEY | Ctrl | LOSC_CTRL_SRC_SEL);
  MicroSecondDelay (100);
  if ((MmioRead32 (mRtcBase + RTC_LOSC_AUTO_SWT_STA) & LOSC_SRC_SEL_STA) == 0) {
    DEBUG ((DEBUG_WARN, "%a: RTC did not switch to the crystal\n", __func__));
  }
}

/**
  On boards without a fitted LOSC crystal, measure the internal oscillator
  against the running DCXO. A733 V0.91 pp. 407, 415. The factor has ten
  integer and seventeen fractional bits. Only the low five bits are writable.
**/
STATIC
VOID
RtcCalibrateInternalClock (
  VOID
  )
{
  UINT32  Saved, Measure, Sample, OldFactor, Factor;
  UINTN   Attempt;

  if (((MmioRead32 (mRtcBase + RTC_LOSC_CTRL) & RTC_SRC_DIV24M) != 0) ||
      ((MmioRead32 (mRtcBase + RTC_LOSC_AUTO_SWT_STA) & LOSC_SRC_SEL_STA) != 0) ||
      ((MmioRead32 (mRtcBase + RTC_XO_CTRL0) & DCXO_READY) != DCXO_READY)) {
    return;
  }

  Saved = MmioRead32 (mRtcBase + RTC_INTOSC_AUTO_CALI);
  if ((Saved & (RC_CALI_SELECT | RC_CALI_ENABLE)) == (RC_CALI_SELECT | RC_CALI_ENABLE)) {
    return;
  }

  // The reset factor (488) looks plausible even without a measurement.
  // Require a fresh result from a full 128 ms window before switching.
  OldFactor = Saved >> 5;
  Measure   = (Saved & BIT4) | RC_CALI_ENABLE | RC_CALI_128MS;
  MmioWrite32 (mRtcBase + RTC_INTOSC_AUTO_CALI, Measure);
  for (Attempt = 0; Attempt < 3; Attempt++) {
    MicroSecondDelay (130000);
    Sample = MmioRead32 (mRtcBase + RTC_INTOSC_AUTO_CALI);
    Factor = Sample >> 22;
    // Exclude zero, saturated and implausible divisors. A nominal
    // 16 MHz source gives 488. CM-A7 measured around 450.
    if (((Sample >> 5) != OldFactor) && (Factor >= 350) && (Factor <= 650) &&
        ((Sample & (RC_CALI_WINDOW | RC_CALI_ENABLE)) == (RC_CALI_128MS | RC_CALI_ENABLE)) &&
        ((MmioRead32 (mRtcBase + RTC_XO_CTRL0) & DCXO_READY) == DCXO_READY)) {
      MmioWrite32 (mRtcBase + RTC_INTOSC_AUTO_CALI, Measure | RC_CALI_SELECT);
      if ((MmioRead32 (mRtcBase + RTC_INTOSC_AUTO_CALI) & RC_CALI_SELECT) != 0) {
        DEBUG ((DEBUG_INFO, "%a: RC divider %u, calibrated against DCXO\n", __func__, Factor));
        return;
      }
    }
  }

  MmioWrite32 (mRtcBase + RTC_INTOSC_AUTO_CALI, Saved & 0x1F);
  DEBUG ((DEBUG_WARN, "%a: no valid calibration, previous clock retained\n", __func__));
}

/**
  Returns the current time and date information, and the time-keeping
  capabilities of the hardware platform.

  @param  Time          Current time.
  @param  Capabilities  Real time clock capabilities, optional.

  @retval EFI_SUCCESS            The operation completed successfully.
  @retval EFI_INVALID_PARAMETER  Time is NULL.
  @retval EFI_DEVICE_ERROR       No RTC.
**/
EFI_STATUS
EFIAPI
LibGetTime (
  OUT EFI_TIME               *Time,
  OUT EFI_TIME_CAPABILITIES  *Capabilities
  )
{
  UINT32  Day;
  UINT32  Hms;
  UINTN   Epoch;

  if (Time == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (mRtcBase == 0) {
    return EFI_DEVICE_ERROR;
  }

  //
  // The day may roll over between the two reads: read it again after the
  // time and retry if it changed.
  //
  do {
    Day = MmioRead32 (mRtcBase + RTC_DAY) & 0xFFFF;
    Hms = MmioRead32 (mRtcBase + RTC_HH_MM_SS);
  } while (Day != (MmioRead32 (mRtcBase + RTC_DAY) & 0xFFFF));

  Epoch = (UINTN)Day * SEC_PER_DAY + ((Hms >> 16) & 0x1F) * SEC_PER_HOUR + ((Hms >> 8) & 0x3F) * SEC_PER_MIN + (Hms & 0x3F);
  EpochToEfiTime (Epoch, Time);

  if (Capabilities != NULL) {
    Capabilities->Resolution = 1;           // 1 Hz
    Capabilities->Accuracy   = 50000000;    // 50 ppm (32.768 kHz crystal), in ppm * 1e6
    Capabilities->SetsToZero = FALSE;
  }

  return EFI_SUCCESS;
}

/**
  Sets the current local time and date information.

  @param  Time  The current time.

  @retval EFI_SUCCESS            The operation completed successfully.
  @retval EFI_INVALID_PARAMETER  Time is out of the counter's range (1970 .. 2149).
  @retval EFI_DEVICE_ERROR       No RTC, or it did not take the time.
**/
EFI_STATUS
EFIAPI
LibSetTime (
  IN EFI_TIME  *Time
  )
{
  UINTN       Epoch;
  UINTN       Day;
  UINTN       Seconds;
  EFI_STATUS  Status;

  if (mRtcBase == 0) {
    return EFI_DEVICE_ERROR;
  }

  if ((Time == NULL) || (Time->Year < 1970)) {
    return EFI_INVALID_PARAMETER;
  }

  Epoch   = EfiTimeToEpoch (Time);
  Day     = Epoch / SEC_PER_DAY;
  Seconds = Epoch % SEC_PER_DAY;
  if (Day > RTC_MAX_DAYS) {
    return EFI_INVALID_PARAMETER;
  }

  //
  // UM 9.1.5.2: write DAY and HH-MM-SS, each only once the previous write
  // has been taken over.
  //
  Status = RtcWaitAccess ();
  if (!EFI_ERROR (Status)) {
    MmioWrite32 (mRtcBase + RTC_DAY, (UINT32)Day);
    Status = RtcWaitAccess ();
  }

  if (!EFI_ERROR (Status)) {
    MmioWrite32 (
      mRtcBase + RTC_HH_MM_SS,
      (UINT32)(((Seconds / SEC_PER_HOUR) << 16) | (((Seconds % SEC_PER_HOUR) / SEC_PER_MIN) << 8) | (Seconds % SEC_PER_MIN))
      );
    Status = RtcWaitAccess ();
  }

  return Status;
}

/**
  Returns the current wakeup alarm clock setting.

  @retval EFI_UNSUPPORTED  The wakeup alarm is not supported.
**/
EFI_STATUS
EFIAPI
LibGetWakeupTime (
  OUT BOOLEAN   *Enabled,
  OUT BOOLEAN   *Pending,
  OUT EFI_TIME  *Time
  )
{
  return EFI_UNSUPPORTED;
}

/**
  Sets the system wakeup alarm clock time.

  @retval EFI_UNSUPPORTED  The wakeup alarm is not supported.
**/
EFI_STATUS
EFIAPI
LibSetWakeupTime (
  IN  BOOLEAN   Enabled,
  OUT EFI_TIME  *Time
  )
{
  return EFI_UNSUPPORTED;
}

/**
  Check once after RealTimeClockRuntimeDxe has loaded its time zone.
  The hardware stores local time. Treat an unspecified offset as UTC.
**/
STATIC
VOID
EFIAPI
RtcCheckBootTime (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_RUNTIME_SERVICES  *Runtime;
  EFI_TIME              Time    = { 0 };
  EFI_TIME              Minimum = { 2026, 12, 1 };
  EFI_STATUS            Status;
  INT64                 Epoch;

  gBS->CloseEvent (Event);
  Runtime = Context;
  Status  = Runtime->GetTime (&Time, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "%a: GetTime failed: %r\n", __func__, Status));
    return;
  }

  Epoch = (INT64)EfiTimeToEpoch (&Time);
  if (Time.TimeZone != EFI_UNSPECIFIED_TIMEZONE) {
    Epoch += (INT64)Time.TimeZone * SEC_PER_MIN;
  }

  //
  // SetTime () keeps the time zone in a variable. The OS writes local time
  // through the ACPI time device (_SRT) and does not update that variable:
  // with UTC stored there, the next boot takes the local time for UTC.
  //
  Minimum.TimeZone = EFI_UNSPECIFIED_TIMEZONE;
  if (Epoch < (INT64)EfiTimeToEpoch (&Minimum)) {
    Status = Runtime->SetTime (&Minimum);
    DEBUG ((DEBUG_WARN, "%a: RTC too early, setting 2026-12-01 00:00: %r\n", __func__, Status));
  } else if (Time.TimeZone == 0) {
    //
    // Earlier firmware stored UTC with the time above.
    //
    Time.TimeZone = EFI_UNSPECIFIED_TIMEZONE;
    Status        = Runtime->SetTime (&Time);
    DEBUG ((DEBUG_WARN, "%a: the RTC holds local time, clearing the UTC time zone: %r\n", __func__, Status));
  }
}

/**
  Find the RTC in the device tree and register its MMIO page for runtime
  use.

  @retval EFI_SUCCESS  Always (without an RTC, GetTime / SetTime fail).
**/
EFI_STATUS
EFIAPI
LibRtcInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  VOID        *Fdt;
  INT32       Node;
  UINTN       Index;
  UINT64      Base;
  UINT64      Size;
  UINT64      PageBase;
  EFI_STATUS  Status;
  EFI_EVENT   BootTimeEvent;

  Fdt = FdtHelperGetHobFdt ();
  if (Fdt == NULL) {
    DEBUG ((DEBUG_ERROR, "%a: no device tree\n", __func__));
    return EFI_SUCCESS;
  }

  Node = FdtHelperFindCompatible (Fdt, -1, mCompatibles, &Index);
  if ((Node < 0) || !FdtHelperIsAvailable (Fdt, Node)) {
    DEBUG ((DEBUG_ERROR, "%a: no supported RTC\n", __func__));
    return EFI_SUCCESS;
  }

  Status = FdtHelperGetReg (Fdt, Node, 0, &Base, &Size);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: RTC has no usable reg: %r\n", __func__, Status));
    return EFI_SUCCESS;
  }

  PageBase = Base & ~(UINT64)EFI_PAGE_MASK;
  Status   = gDS->AddMemorySpace (
                    EfiGcdMemoryTypeMemoryMappedIo,
                    PageBase,
                    EFI_PAGE_SIZE,
                    EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                    );
  if (EFI_ERROR (Status) && (Status != EFI_ACCESS_DENIED)) {
    DEBUG ((DEBUG_ERROR, "%a: AddMemorySpace (0x%lx): %r\n", __func__, PageBase, Status));
    return EFI_SUCCESS;
  }

  Status = gDS->SetMemorySpaceAttributes (PageBase, EFI_PAGE_SIZE, EFI_MEMORY_UC | EFI_MEMORY_RUNTIME);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: SetMemorySpaceAttributes (0x%lx): %r\n", __func__, PageBase, Status));
    return EFI_SUCCESS;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  RtcVirtualAddressChange,
                  NULL,
                  &gEfiEventVirtualAddressChangeGuid,
                  &mVirtualAddressChangeEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "%a: CreateEventEx: %r\n", __func__, Status));
    return EFI_SUCCESS;
  }

  mRtcBase = (UINTN)Base;
  RtcSelectCrystal ();
  if ((Size >= RTC_XO_CTRL0 + sizeof (UINT32)) &&
      (FdtGetProp (Fdt, Node, "allwinner,calibrate-internal-oscillator", NULL) != NULL)) {
    RtcCalibrateInternalClock ();
  }
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  RtcCheckBootTime,
                  SystemTable->RuntimeServices,
                  &gEfiEndOfDxeEventGroupGuid,
                  &BootTimeEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "%a: cannot schedule RTC check: %r\n", __func__, Status));
  }

  DEBUG ((
    DEBUG_INFO,
    "%a: %a @ 0x%lx, day %u, clock from the %a\n",
    __func__,
    mCompatibles[Index],
    Base,
    MmioRead32 (mRtcBase + RTC_DAY) & 0xFFFF,
    ((MmioRead32 (mRtcBase + RTC_LOSC_AUTO_SWT_STA) & LOSC_SRC_SEL_STA) != 0) ? "32.768 kHz crystal" :
    ((MmioRead32 (mRtcBase + RTC_INTOSC_AUTO_CALI) & RC_CALI_SELECT) != 0) ?
    "calibrated internal RC" : "internal RC (inaccurate)"
    ));
  return EFI_SUCCESS;
}
