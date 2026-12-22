/** @file
  _LPI (low-power idle) objects for processors and their containers, from
  the PSCI idle states of the tree: hierarchical (power-domains with
  domain-idle-states, OS initiated) or flat (cpu-idle-states, platform
  coordinated).

  Ported from the QcomPkg AcpiTablesDxe DT-to-ACPI generator; the flat
  model is an edk2-sunxi addition.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "AcpiTablesDxe.h"
#include "AcpiDt.h"
#include "Dsdt.h"
#include <Library/PrintLib.h>

#define LPI_REVISION              0
#define LPI_MAX_STATES            8
#define LPI_FLAG_ENABLED          1
#define LPI_ARCH_FLAG_DEBUGGER    0x20
#define LPI_ENTRY_BIT_WIDTH       32
#define LPI_ENTRY_ACCESS_SIZE     3
#define LPI_WFI_PARAMETER         0xFFFFFFFF
#define LPI_LEVEL_FIELD_BITS      4
#define LPI_LEVEL_FIELD_MASK      0xF
#define LPI_PSCI_EXTENDED_FORMAT  BIT30
#define LPI_PSCI_POWER_LEVEL_MASK 0x03000000
#define LPI_NAME_MAX              32
#define LPI_PROCESSOR_LPR         "Cluster%uCore%u"
#define LPI_CLUSTER_LPR           "Cluster%u"
#define LPI_PSCI_LEVEL_SHIFT      24
#define LPI_SYSTEM_LPR            "platform"
#define LPI_WFI_MODE              "C1"
#define LPI_PROCESSOR_MODE        "%a.C%u"
#define LPI_CONTAINER_MODE        "%a.D%u"
#define LPI_PLATFORM_DEEPEST_MODE "%a.DRIPS"

STATIC
VOID
LpiAddState (
  IN OUT AML_BUFFER   *States,
  IN     UINT64       MinResidencyUs,
  IN     UINT64       WakeLatencyUs,
  IN     UINT32       ArchFlags,
  IN     BOOLEAN      EnablesParent,
  IN     BOOLEAN      IsProcessor,
  IN     UINT64       Parameter,
  IN     CONST CHAR8  *Name
  )
{
  AML_BUFFER Elements, Resources;
  AmlBufferInit (&Elements);
  AmlGenInteger (&Elements, MinResidencyUs);
  AmlGenInteger (&Elements, WakeLatencyUs);
  AmlGenInteger (&Elements, LPI_FLAG_ENABLED);
  AmlGenInteger (&Elements, ArchFlags);
  AmlGenInteger (&Elements, 0);
  AmlGenInteger (&Elements, EnablesParent ? 1 : 0);
  if (IsProcessor) {
    AmlBufferInit (&Resources);
    AmlGenRdRegister (&Resources, AML_RD_REGISTER_FUNCTIONAL, LPI_ENTRY_BIT_WIDTH, 0, Parameter, LPI_ENTRY_ACCESS_SIZE);
    AmlGenResourceTemplateValue (&Elements, &Resources);
    AmlBufferFree (&Resources);
  } else {
    AmlGenInteger (&Elements, Parameter);
  }
  AmlBufferInit (&Resources);
  AmlGenRdRegister (&Resources, AML_RD_REGISTER_SYSTEM_MEMORY, 0, 0, 0, 0);
  AmlGenResourceTemplateValue (&Elements, &Resources);
  AmlGenResourceTemplateValue (&Elements, &Resources);
  AmlBufferFree (&Resources);
  AmlGenString (&Elements, Name);
  AmlGenPackage (States, 10, &Elements);
  AmlBufferFree (&Elements);
}

STATIC
INT32
LpiPowerDomain (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Which
  )
{
  CONST CHAR8 *Names;
  INT32 Length, NamesLength, Offset = 0, Index = 0;
  CONST UINT32 *Domains = fdt_getprop (Fdt, Node, "power-domains", &Length);
  if (!Domains) return -FDT_ERR_NOTFOUND;
  Length /= (INT32)sizeof (UINT32);
  if (!Which) return AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Domains[0]));
  Names = fdt_getprop (Fdt, Node, "power-domain-names", &NamesLength);
  if (!Names) return -FDT_ERR_NOTFOUND;
  while ((Offset < NamesLength) && (Index < Length)) {
    if (AsciiStrCmp (&Names[Offset], Which) == 0)
      return AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (Domains[Index]));
    Offset += (INT32)AsciiStrSize (&Names[Offset]);
    Index++;
  }
  return -FDT_ERR_NOTFOUND;
}

STATIC
UINT64
LpiLevelId (
  IN UINT64  Parameter
  )
{
  if ((Parameter & LPI_PSCI_EXTENDED_FORMAT) != 0) return 0;
  return Parameter & LPI_PSCI_POWER_LEVEL_MASK;
}

STATIC
BOOLEAN
LpiDeepestParameter (
  IN  CONST VOID  *Fdt,
  IN  INT32       Domain,
  OUT UINT64      *Parameter
  )
{
  CONST UINT32 *States;
  INT32 Length, Index, State;
  if (Domain < 0) return FALSE;
  States = fdt_getprop (Fdt, Domain, "domain-idle-states", &Length);
  if (!States) return FALSE;
  Length /= (INT32)sizeof (UINT32);
  if (Length > LPI_MAX_STATES) Length = LPI_MAX_STATES;
  for (Index = Length - 1; Index >= 0; Index--) {
    State = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (States[Index]));
    if (State < 0) continue;
    if (!EFI_ERROR (AcpiDtGetInteger (Fdt, State, "arm,psci-suspend-param", Parameter))) return TRUE;
  }
  return FALSE;
}

STATIC
BOOLEAN
LpiAddObject (
  IN OUT AML_BUFFER          *Body,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Domain,
  IN     INT32               Child,
  IN     UINT32              Level,
  IN     CONST CHAR8         *Lpr
  )
{
  CONST UINT32 *States;
  AML_BUFFER StateList, Object;
  UINT64 Parameter, ChildParameter = 0, MinResidency, WakeLatency;
  INT32 Length, State;
  UINTN Count = 0, Index;
  BOOLEAN Deepest, IsProcessor = (BOOLEAN)(Level == DSDT_LPI_LEVEL_PROCESSOR);
  CHAR8 Name[LPI_NAME_MAX];
  if (Domain < 0) return FALSE;
  States = fdt_getprop (Context->Fdt, Domain, "domain-idle-states", &Length);
  if (!States) return FALSE;
  Length /= (INT32)sizeof (UINT32);
  if (Length > LPI_MAX_STATES) Length = LPI_MAX_STATES;
  if (!IsProcessor && !LpiDeepestParameter (Context->Fdt, Child, &ChildParameter)) {
    DEBUG ((
      DEBUG_WARN,
      "%a: %a has no child state to extend; no _LPI\n",
      __func__, fdt_get_name (Context->Fdt, Domain, NULL)
    ));
    return FALSE;
  }
  AmlBufferInit (&StateList);
  if (IsProcessor) {
    AsciiSPrint (Name, sizeof (Name), "%a.%a", Lpr, LPI_WFI_MODE);
    LpiAddState (&StateList, 0, 0, 0, FALSE, TRUE, LPI_WFI_PARAMETER, Name);
    Count++;
  }
  for (Index = 0; Index < (UINTN)Length; Index++) {
    State = AcpiDtNodeByPhandle (Context->Fdt, fdt32_to_cpu (States[Index]));
    if (State < 0) continue;
    if (EFI_ERROR (AcpiDtGetInteger (Context->Fdt, State, "arm,psci-suspend-param", &Parameter))) {
      DEBUG ((
        DEBUG_WARN,
        "%a: %a states no PSCI suspend parameter; skipped\n",
        __func__, fdt_get_name (Context->Fdt, State, NULL)
      ));
      continue;
    }
    if (!IsProcessor && (Parameter <= ChildParameter)) {
      DEBUG ((
        DEBUG_WARN,
        "%a: %a parameter 0x%lx does not extend its child 0x%lx; skipped\n",
        __func__, fdt_get_name (Context->Fdt, State, NULL), Parameter, ChildParameter
      ));
      continue;
    }
    Deepest = (BOOLEAN)(Index == (UINTN)(Length - 1));
    if (IsProcessor)
      AsciiSPrint (Name, sizeof (Name), LPI_PROCESSOR_MODE, Lpr, (UINT32)(Parameter & LPI_LEVEL_FIELD_MASK));
    else if ((Level == DSDT_LPI_LEVEL_SYSTEM) && Deepest)
      AsciiSPrint (Name, sizeof (Name), LPI_PLATFORM_DEEPEST_MODE, Lpr);
    else
      AsciiSPrint (Name, sizeof (Name), LPI_CONTAINER_MODE, Lpr, (UINT32)((Parameter >> (Level * LPI_LEVEL_FIELD_BITS)) & LPI_LEVEL_FIELD_MASK));
    MinResidency = 0;
    WakeLatency = 0;
    AcpiDtGetInteger (Context->Fdt, State, "min-residency-us", &MinResidency);
    AcpiDtGetInteger (Context->Fdt, State, "exit-latency-us", &WakeLatency);
    LpiAddState (
      &StateList, MinResidency, WakeLatency,
      ((Level == DSDT_LPI_LEVEL_SYSTEM) && Deepest) ? LPI_ARCH_FLAG_DEBUGGER : 0,
      (BOOLEAN)(Deepest && (Level != DSDT_LPI_LEVEL_SYSTEM)), IsProcessor,
      IsProcessor ? Parameter : ((Parameter - LpiLevelId (Parameter)) - (ChildParameter - LpiLevelId (ChildParameter))),
      Name
    );
    Count++;
  }
  if (Count == 0) {
    AmlBufferFree (&StateList);
    return FALSE;
  }
  if (IsProcessor || !LpiDeepestParameter (Context->Fdt, Domain, &Parameter)) Parameter = 0;
  AmlBufferInit (&Object);
  AmlGenInteger (&Object, LPI_REVISION);
  AmlGenInteger (&Object, LpiLevelId (Parameter));
  AmlGenInteger (&Object, Count);
  AmlBufferAppendBuffer (&Object, &StateList);
  AmlBufferInit (&StateList);
  AmlGenPackage (&StateList, 3 + Count, &Object);
  AmlGenNameBuffer (Body, "_LPI", &StateList);
  AmlBufferFree (&Object);
  AmlBufferFree (&StateList);
  return TRUE;
}

//
// Flat idle states: the cpu node's cpu-idle-states, each a PSCI parameter in
// the original format, whose bits 25:24 give the power level it reaches
// (0 core, 1 cluster, 2 system). A level's _LPI lists the states of that
// level. In platform-coordinated mode the OS adds the entry integers up the
// hierarchy, so a container state's integer is its parameter less the
// deepest one of the level below.
//
STATIC
BOOLEAN
LpiFlatState (
  IN  CONST VOID  *Fdt,
  IN  INT32       State,
  OUT UINT64      *Parameter,
  OUT UINT32      *Level
  )
{
  if (EFI_ERROR (AcpiDtGetInteger (Fdt, State, "arm,psci-suspend-param", Parameter))) return FALSE;
  if ((*Parameter & LPI_PSCI_EXTENDED_FORMAT) != 0) return FALSE;
  *Level = (UINT32)((*Parameter & LPI_PSCI_POWER_LEVEL_MASK) >> LPI_PSCI_LEVEL_SHIFT);
  return TRUE;
}

STATIC
BOOLEAN
LpiFlatDeepest (
  IN  CONST VOID  *Fdt,
  IN  INT32       CpuNode,
  IN  UINT32      Level,
  OUT UINT64      *Deepest
  )
{
  CONST UINT32 *States;
  UINT64 Parameter;
  UINT32 StateLevel;
  INT32 Length, Index, State;
  BOOLEAN Found = FALSE;

  States = fdt_getprop (Fdt, CpuNode, "cpu-idle-states", &Length);
  if (!States) return FALSE;
  for (Index = 0; Index < Length / (INT32)sizeof (UINT32); Index++) {
    State = AcpiDtNodeByPhandle (Fdt, fdt32_to_cpu (States[Index]));
    if ((State < 0) || !LpiFlatState (Fdt, State, &Parameter, &StateLevel) || (StateLevel != Level)) continue;
    if (!Found || (Parameter > *Deepest)) *Deepest = Parameter;
    Found = TRUE;
  }

  return Found;
}

STATIC
BOOLEAN
LpiAddFlat (
  IN OUT AML_BUFFER          *Body,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               CpuNode,
  IN     UINT32              Level,
  IN     CONST CHAR8         *Lpr
  )
{
  CONST UINT32 *States;
  AML_BUFFER StateList, Object;
  UINT64 Parameter, Child = 0, Deepest = 0, MinResidency, WakeLatency;
  UINT32 StateLevel;
  INT32 Length, Index, State;
  UINTN Count = 0, Seen = 0;
  BOOLEAN IsDeepest, HasParent, IsProcessor = (BOOLEAN)(Level == DSDT_LPI_LEVEL_PROCESSOR);
  CHAR8 Name[LPI_NAME_MAX];

  States = fdt_getprop (Context->Fdt, CpuNode, "cpu-idle-states", &Length);
  if (!States || !LpiFlatDeepest (Context->Fdt, CpuNode, Level, &Deepest)) return FALSE;
  if (!IsProcessor && !LpiFlatDeepest (Context->Fdt, CpuNode, Level - 1, &Child)) return FALSE;
  HasParent = LpiFlatDeepest (Context->Fdt, CpuNode, Level + 1, &Parameter);
  AmlBufferInit (&StateList);
  if (IsProcessor) {
    AsciiSPrint (Name, sizeof (Name), "%a.%a", Lpr, LPI_WFI_MODE);
    LpiAddState (&StateList, 0, 0, 0, FALSE, TRUE, LPI_WFI_PARAMETER, Name);
    Count++;
  }

  for (Index = 0; (Index < Length / (INT32)sizeof (UINT32)) && (Count < LPI_MAX_STATES); Index++) {
    State = AcpiDtNodeByPhandle (Context->Fdt, fdt32_to_cpu (States[Index]));
    if ((State < 0) || !LpiFlatState (Context->Fdt, State, &Parameter, &StateLevel) || (StateLevel != Level)) continue;
    IsDeepest = (BOOLEAN)(Parameter == Deepest);
    if (IsProcessor)
      AsciiSPrint (Name, sizeof (Name), LPI_PROCESSOR_MODE, Lpr, (UINT32)(Seen + 2));
    else if ((Level == DSDT_LPI_LEVEL_SYSTEM) && IsDeepest)
      AsciiSPrint (Name, sizeof (Name), LPI_PLATFORM_DEEPEST_MODE, Lpr);
    else
      AsciiSPrint (Name, sizeof (Name), LPI_CONTAINER_MODE, Lpr, (UINT32)(Seen + 1));
    MinResidency = 0;
    WakeLatency = 0;
    AcpiDtGetInteger (Context->Fdt, State, "min-residency-us", &MinResidency);
    AcpiDtGetInteger (Context->Fdt, State, "exit-latency-us", &WakeLatency);
    LpiAddState (
      &StateList, MinResidency, WakeLatency,
      ((Level == DSDT_LPI_LEVEL_SYSTEM) && IsDeepest) ? LPI_ARCH_FLAG_DEBUGGER : 0,
      (BOOLEAN)(IsDeepest && HasParent), IsProcessor,
      IsProcessor ? Parameter : (Parameter - Child),
      Name
    );
    Count++;
    Seen++;
  }

  if (Seen == 0) {
    AmlBufferFree (&StateList);
    return FALSE;
  }

  AmlBufferInit (&Object);
  AmlGenInteger (&Object, LPI_REVISION);
  AmlGenInteger (&Object, 0);
  AmlGenInteger (&Object, Count);
  AmlBufferAppendBuffer (&Object, &StateList);
  AmlBufferInit (&StateList);
  AmlGenPackage (&StateList, 3 + Count, &Object);
  AmlGenNameBuffer (Body, "_LPI", &StateList);
  AmlBufferFree (&Object);
  AmlBufferFree (&StateList);
  return TRUE;
}

BOOLEAN
DsdtAddProcessorLpi (
  IN OUT AML_BUFFER          *Body,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               CpuNode,
  IN     UINTN               Cluster,
  IN     UINTN               Seat
  )
{
  CHAR8 Lpr[LPI_NAME_MAX];
  AsciiSPrint (Lpr, sizeof (Lpr), LPI_PROCESSOR_LPR, (UINT32)Cluster, (UINT32)Seat);
  if (LpiPowerDomain (Context->Fdt, CpuNode, "psci") < 0)
    return LpiAddFlat (Body, Context, CpuNode, DSDT_LPI_LEVEL_PROCESSOR, Lpr);
  return LpiAddObject (
    Body, Context,
    LpiPowerDomain (Context->Fdt, CpuNode, "psci"), -FDT_ERR_NOTFOUND,
    DSDT_LPI_LEVEL_PROCESSOR, Lpr
  );
}

BOOLEAN
DsdtAddContainerLpi (
  IN OUT AML_BUFFER          *Body,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               CpuNode,
  IN     UINT32              Level,
  IN     UINTN               Cluster
  )
{
  CHAR8 Lpr[LPI_NAME_MAX];
  UINT32 Depth;
  INT32 Child = -FDT_ERR_NOTFOUND;
  INT32 Domain = LpiPowerDomain (Context->Fdt, CpuNode, "psci");
  BOOLEAN Flat = (BOOLEAN)(Domain < 0);
  for (Depth = 0; (Depth < Level) && (Domain >= 0); Depth++) {
    Child = Domain;
    Domain = LpiPowerDomain (Context->Fdt, Domain, NULL);
  }
  if (Level == DSDT_LPI_LEVEL_SYSTEM)
    AsciiStrCpyS (Lpr, sizeof (Lpr), LPI_SYSTEM_LPR);
  else
    AsciiSPrint (Lpr, sizeof (Lpr), LPI_CLUSTER_LPR, (UINT32)Cluster);
  if (Flat) return LpiAddFlat (Body, Context, CpuNode, Level, Lpr);
  return LpiAddObject (Body, Context, Domain, Child, Level, Lpr);
}
