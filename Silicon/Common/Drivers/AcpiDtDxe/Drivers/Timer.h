/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef TIMER_H_
#define TIMER_H_

#include "AcpiDt.h"

#define TIMER_SECURE_EL1      0
#define TIMER_NON_SECURE_EL1  1
#define TIMER_VIRTUAL         2
#define TIMER_NON_SECURE_EL2  3
#define TIMER_INTERRUPT_COUNT 4

typedef struct _ACPI_TIMER {
  BOOLEAN    Found;
  UINT32     Gsiv[TIMER_INTERRUPT_COUNT];
  UINT32     Flags[TIMER_INTERRUPT_COUNT];
} ACPI_TIMER;

#endif // TIMER_H_
