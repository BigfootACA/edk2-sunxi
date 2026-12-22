/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MADT_H_
#define MADT_H_

#include "AcpiTablesDxe.h"

#pragma pack(1)

typedef struct {
  UINT8     Type;
  UINT8     Length;
  UINT16    Reserved;
  UINT32    CPUInterfaceNumber;
  UINT32    AcpiProcessorUid;
  UINT32    Flags;
  UINT32    ParkingProtocolVersion;
  UINT32    PerformanceInterruptGsiv;
  UINT64    ParkedAddress;
  UINT64    PhysicalBaseAddress;
  UINT64    GICV;
  UINT64    GICH;
  UINT32    VGICMaintenanceInterrupt;
  UINT64    GICRBaseAddress;
  UINT64    MPIDR;
  UINT8     ProcessorPowerEfficiencyClass;
  UINT8     Reserved2;
  UINT16    SpeOverflowInterrupt;
} MADT_GICC;

#pragma pack()

ACPI_VERIFY (sizeof (MADT_GICC) == 80, mMadtGiccIs80Bytes);

#endif // MADT_H_
