/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef COOLING_H_
#define COOLING_H_

#define ACPI_COOLING_MAX  8

typedef struct _ACPI_COOLING {
  CONST CHAR8    *Paths[ACPI_COOLING_MAX];
  UINTN          Count;
} ACPI_COOLING;

#endif // COOLING_H_
