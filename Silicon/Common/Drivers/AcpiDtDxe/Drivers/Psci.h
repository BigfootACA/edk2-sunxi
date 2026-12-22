/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef PSCI_H_
#define PSCI_H_

#include "AcpiDt.h"

typedef struct _ACPI_PSCI {
  BOOLEAN    Found;
  BOOLEAN    UseHvc;
} ACPI_PSCI;

#endif // PSCI_H_
