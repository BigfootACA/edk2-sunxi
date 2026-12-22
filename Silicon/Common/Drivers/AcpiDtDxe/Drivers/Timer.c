/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "AcpiTablesDxe.h"
#include "AcpiDriver.h"
#include "AcpiDt.h"
#include "Timer.h"

STATIC
VOID
TimerAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  UINTN Which;
  ACPI_TIMER *Timer = Context->Timer;
  if (!Timer || Timer->Found) return;
  for (Which = 0; Which < TIMER_INTERRUPT_COUNT; Which++) {
    if (EFI_ERROR (AcpiDtGetInterrupt (Context->Fdt, Node, Which, &Timer->Gsiv[Which], &Timer->Flags[Which]))) {
      DEBUG ((DEBUG_ERROR, "%a: the timer declares fewer than %u interrupts\n", __func__, TIMER_INTERRUPT_COUNT));
      return;
    }
  }
  Timer->Found = TRUE;
  DEBUG ((
    DEBUG_INFO,
    "%a: timers %u/%u/%u/%u\n",
    __func__,
    Timer->Gsiv[TIMER_SECURE_EL1], Timer->Gsiv[TIMER_NON_SECURE_EL1],
    Timer->Gsiv[TIMER_VIRTUAL], Timer->Gsiv[TIMER_NON_SECURE_EL2]
  ));
}

STATIC CONST CHAR8 *CONST  mTimerCompatible[] = {
  "arm,armv8-timer",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverTimer = {
  .Name       = "timer",
  .Compatible = mTimerCompatible,
  .Add        = TimerAdd
};
