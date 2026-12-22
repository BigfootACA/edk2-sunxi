/** @file
  rtc-v201 as an ACPI Time and Alarm Device (\_SB.RTC0, ACPI000E).

  Windows on ARM64 never calls the UEFI GetTime / SetTime runtime services
  (HalpEfiTimeCalls stays 0): HalSetRealTimeClock writes the time through
  the ACPI time device (HalpSetAcpiRealTimeClock, an IOCTL to acpitime.sys)
  and the hypervisor's virtual RTC. Without ACPI000E a time change never
  reaches the hardware. _GRT / _SRT here read and write the counter
  directly: DAY (days since 1970-01-01, 16 bits) and HH-MM-SS, the same
  layout SunxiRtcLib uses for the runtime services. The date conversion is
  the era-based civil-from-days / days-from-civil algorithm, which needs
  no loops. Time is kept as given: the zone is reported as unspecified,
  like GetTime does.

  Checked with ACPICA acpiexec on the equivalent ASL: every DAY value
  0..65535 converts to a date and back to the same DAY and HH-MM-SS;
  day 0 = 1970-01-01, 11016 = 2000-02-29, 65535 = 2149-06-06.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include "Sunxi.h"
#include "AmlCode.h"

#define RTC_HID   "ACPI000E"
#define RTC_NAME  "RTC0"

#define RTC_REGION_SIZE     0x18
#define RTC_LOSC_CTRL       0x00
#define RTC_DAY             0x10
#define RTC_HH_MM_SS        0x14
#define RTC_ACCESS_BUSY     0x180   // LOSC_CTRL DAY_ACCE | HMS_ACCE: a write is being taken over
#define RTC_ACCESS_WAIT_MS  2000    // UM: a write is taken over within 1 s

#define TAD_CAP_REAL_TIME   BIT2    // _GCP: get / set real time
#define TAD_TZ_UNSPECIFIED  0x7FF
#define TAD_FAILED          0xFFFFFFFF

//
// Days from 0000-03-01 to 1970-01-01, days per 400-year era.
//
#define DAYS_TO_EPOCH  719468
#define DAYS_PER_ERA   146097

//
// AML is prefix notation, so a nested expression is emitted operator first,
// operands after, in reading order. These helpers keep the method bodies
// below readable as the ASL they encode.
//
STATIC
VOID
Op (
  IN OUT AML_BUFFER  *B,
  IN     UINT8       Opcode
  )
{
  AmlBufferAppendByte (B, Opcode);
}

STATIC
VOID
Int (
  IN OUT AML_BUFFER  *B,
  IN     UINT64      Value
  )
{
  AmlGenInteger (B, Value);
}

STATIC
VOID
Loc (
  IN OUT AML_BUFFER  *B,
  IN     UINT8       Index
  )
{
  AmlGenLocal (B, Index);
}

STATIC
VOID
Ref (
  IN OUT AML_BUFFER   *B,
  IN     CONST CHAR8  *Name
  )
{
  AmlGenNameString (B, Name);
}

//
// Target "none": the result is only the operator's value.
//
STATIC
VOID
None (
  IN OUT AML_BUFFER  *B
  )
{
  AmlBufferAppendByte (B, AML_ZERO_OP);
}

//
// Divide (x, Divisor) as a value: Divide (x, Divisor, , ) with the
// dividend emitted by the caller right after.
//
STATIC
VOID
DivBy (
  IN OUT AML_BUFFER  *B,
  IN     UINT8       DividendLocal,
  IN     UINT64      Divisor
  )
{
  Op (B, AML_DIVIDE_OP);
  Loc (B, DividendLocal);
  Int (B, Divisor);
  None (B);
  None (B);
}

STATIC
VOID
CreateField (
  IN OUT AML_BUFFER   *B,
  IN     UINT8        Opcode,
  IN     CONST CHAR8  *Source,   // NULL: Arg0
  IN     UINT32       ByteIndex,
  IN     CONST CHAR8  *Name
  )
{
  Op (B, Opcode);
  if (Source == NULL) {
    AmlGenArg (B, 0);
  } else {
    Ref (B, Source);
  }

  Int (B, ByteIndex);
  Ref (B, Name);
}

//
// The EFI_TIME-shaped buffer _GRT returns and _SRT takes (ACPI 6.5
// 9.17.3): Year (word), Month, Day, Hour, Minute, Second, Valid, ms (word),
// TimeZone (word), Daylight, 3 pad.
//
STATIC
VOID
CreateTimeFields (
  IN OUT AML_BUFFER   *B,
  IN     CONST CHAR8  *Source
  )
{
  CreateField (B, AML_CREATE_WORD_FIELD_OP, Source, 0, "YEAR");
  CreateField (B, AML_CREATE_BYTE_FIELD_OP, Source, 2, "MNTH");
  CreateField (B, AML_CREATE_BYTE_FIELD_OP, Source, 3, "DAYS");
  CreateField (B, AML_CREATE_BYTE_FIELD_OP, Source, 4, "HOUR");
  CreateField (B, AML_CREATE_BYTE_FIELD_OP, Source, 5, "MINU");
  CreateField (B, AML_CREATE_BYTE_FIELD_OP, Source, 6, "SECS");
}

//
// Method (WACC) { Local0 = 0
//   While (LAnd (And (LCTL, BUSY), LLess (Local0, WAIT))) { Sleep (1)  Local0++ }
//   Return (LLess (Local0, WAIT)) }
//
STATIC
VOID
GenWaitAccess (
  IN OUT AML_BUFFER  *Device
  )
{
  AML_BUFFER  Body, Predicate, Loop;

  AmlBufferInit (&Body);
  Op (&Body, AML_STORE_OP); Int (&Body, 0); Loc (&Body, 0);

  AmlBufferInit (&Predicate);
  Op (&Predicate, AML_LAND_OP);
  Op (&Predicate, AML_AND_OP); Ref (&Predicate, "LCTL"); Int (&Predicate, RTC_ACCESS_BUSY); None (&Predicate);
  Op (&Predicate, AML_LLESS_OP); Loc (&Predicate, 0); Int (&Predicate, RTC_ACCESS_WAIT_MS);
  AmlBufferInit (&Loop);
  AmlGenSleep (&Loop, 1);
  Op (&Loop, AML_INCREMENT_OP); Loc (&Loop, 0);
  AmlGenWhile (&Body, &Predicate, &Loop);
  AmlBufferFree (&Loop);
  AmlBufferFree (&Predicate);

  Op (&Body, AML_RETURN_OP);
  Op (&Body, AML_LLESS_OP); Loc (&Body, 0); Int (&Body, RTC_ACCESS_WAIT_MS);

  AmlGenMethod (Device, "WACC", 0, TRUE, &Body);
  AmlBufferFree (&Body);
}

STATIC
VOID
GenGetRealTime (
  IN OUT AML_BUFFER  *Device
  )
{
  AML_BUFFER  Body, Size, Predicate, Then, Else;

  AmlBufferInit (&Body);
  AmlBufferInit (&Size);
  AmlGenSizedBuffer (&Size, 16);
  AmlGenNameBuffer (&Body, "BUFF", &Size);
  AmlBufferFree (&Size);
  CreateTimeFields (&Body, "BUFF");
  CreateField (&Body, AML_CREATE_BYTE_FIELD_OP, "BUFF", 7, "VALD");
  CreateField (&Body, AML_CREATE_WORD_FIELD_OP, "BUFF", 10, "TZON");

  //
  // Local0 = DAY, Local1 = HH-MM-SS; the day may roll over between the
  // reads: if DAY changed, read HH-MM-SS again and take the new day.
  //
  Op (&Body, AML_STORE_OP); Op (&Body, AML_AND_OP); Ref (&Body, "RDAY"); Int (&Body, 0xFFFF); None (&Body); Loc (&Body, 0);
  Op (&Body, AML_STORE_OP); Ref (&Body, "RHMS"); Loc (&Body, 1);
  Op (&Body, AML_STORE_OP); Op (&Body, AML_AND_OP); Ref (&Body, "RDAY"); Int (&Body, 0xFFFF); None (&Body); Loc (&Body, 2);
  AmlBufferInit (&Predicate);
  Op (&Predicate, AML_LNOT_OP); Op (&Predicate, AML_LEQUAL_OP); Loc (&Predicate, 0); Loc (&Predicate, 2);
  AmlBufferInit (&Then);
  Op (&Then, AML_STORE_OP); Ref (&Then, "RHMS"); Loc (&Then, 1);
  Op (&Then, AML_STORE_OP); Loc (&Then, 2); Loc (&Then, 0);
  AmlGenIfElse (&Body, &Predicate, &Then, NULL);
  AmlBufferFree (&Then);
  AmlBufferFree (&Predicate);

  // HOUR = (Local1 >> 16) & 0x1F, MINU = (Local1 >> 8) & 0x3F, SECS = Local1 & 0x3F
  Op (&Body, AML_AND_OP); Op (&Body, AML_SHIFT_RIGHT_OP); Loc (&Body, 1); Int (&Body, 16); None (&Body); Int (&Body, 0x1F); Ref (&Body, "HOUR");
  Op (&Body, AML_AND_OP); Op (&Body, AML_SHIFT_RIGHT_OP); Loc (&Body, 1); Int (&Body, 8); None (&Body); Int (&Body, 0x3F); Ref (&Body, "MINU");
  Op (&Body, AML_AND_OP); Loc (&Body, 1); Int (&Body, 0x3F); Ref (&Body, "SECS");

  // Divide (Local0 + DAYS_TO_EPOCH, DAYS_PER_ERA, Local4 (day of era), Local3 (era))
  Op (&Body, AML_DIVIDE_OP);
  Op (&Body, AML_ADD_OP); Loc (&Body, 0); Int (&Body, DAYS_TO_EPOCH); None (&Body);
  Int (&Body, DAYS_PER_ERA); Loc (&Body, 4); Loc (&Body, 3);

  // Local5 (year of era) = (doe - doe/1460 + doe/36524 - doe/146096) / 365
  Op (&Body, AML_DIVIDE_OP);
  Op (&Body, AML_SUBTRACT_OP);
  Op (&Body, AML_ADD_OP);
  Op (&Body, AML_SUBTRACT_OP); Loc (&Body, 4); DivBy (&Body, 4, 1460); None (&Body);
  DivBy (&Body, 4, 36524); None (&Body);
  DivBy (&Body, 4, 146096); None (&Body);
  Int (&Body, 365); None (&Body); Loc (&Body, 5);

  // Local3 (year from March) = yoe + era * 400
  Op (&Body, AML_ADD_OP); Loc (&Body, 5); Op (&Body, AML_MULTIPLY_OP); Loc (&Body, 3); Int (&Body, 400); None (&Body); Loc (&Body, 3);

  // Local4 (day of year from March) = doe - (365 * yoe + yoe/4 - yoe/100)
  Op (&Body, AML_SUBTRACT_OP); Loc (&Body, 4);
  Op (&Body, AML_SUBTRACT_OP);
  Op (&Body, AML_ADD_OP); Op (&Body, AML_MULTIPLY_OP); Loc (&Body, 5); Int (&Body, 365); None (&Body); DivBy (&Body, 5, 4); None (&Body);
  DivBy (&Body, 5, 100); None (&Body);
  Loc (&Body, 4);

  // Local5 (month from March, 0..11) = (5 * doy + 2) / 153
  Op (&Body, AML_DIVIDE_OP);
  Op (&Body, AML_ADD_OP); Op (&Body, AML_MULTIPLY_OP); Loc (&Body, 4); Int (&Body, 5); None (&Body); Int (&Body, 2); None (&Body);
  Int (&Body, 153); None (&Body); Loc (&Body, 5);

  // DAYS = doy - (153 * mp + 2) / 5 + 1
  Op (&Body, AML_ADD_OP);
  Op (&Body, AML_SUBTRACT_OP); Loc (&Body, 4);
  Op (&Body, AML_DIVIDE_OP);
  Op (&Body, AML_ADD_OP); Op (&Body, AML_MULTIPLY_OP); Loc (&Body, 5); Int (&Body, 153); None (&Body); Int (&Body, 2); None (&Body);
  Int (&Body, 5); None (&Body); None (&Body);
  None (&Body);
  Int (&Body, 1); Ref (&Body, "DAYS");

  // March..December: MNTH = mp + 3; January, February: MNTH = mp - 9, next year
  AmlBufferInit (&Predicate);
  Op (&Predicate, AML_LLESS_OP); Loc (&Predicate, 5); Int (&Predicate, 10);
  AmlBufferInit (&Then);
  Op (&Then, AML_ADD_OP); Loc (&Then, 5); Int (&Then, 3); Ref (&Then, "MNTH");
  AmlBufferInit (&Else);
  Op (&Else, AML_SUBTRACT_OP); Loc (&Else, 5); Int (&Else, 9); Ref (&Else, "MNTH");
  Op (&Else, AML_INCREMENT_OP); Loc (&Else, 3);
  AmlGenIfElse (&Body, &Predicate, &Then, &Else);
  AmlBufferFree (&Else);
  AmlBufferFree (&Then);
  AmlBufferFree (&Predicate);

  Op (&Body, AML_STORE_OP); Loc (&Body, 3); Ref (&Body, "YEAR");
  Op (&Body, AML_STORE_OP); Int (&Body, 1); Ref (&Body, "VALD");
  Op (&Body, AML_STORE_OP); Int (&Body, TAD_TZ_UNSPECIFIED); Ref (&Body, "TZON");
  Op (&Body, AML_RETURN_OP); Ref (&Body, "BUFF");

  AmlGenMethod (Device, "_GRT", 0, TRUE, &Body);
  AmlBufferFree (&Body);
}

//
// If (Predicate) { Return (0xFFFFFFFF) }; Predicate is consumed.
//
STATIC
VOID
FailIf (
  IN OUT AML_BUFFER  *Body,
  IN OUT AML_BUFFER  *Predicate
  )
{
  AML_BUFFER  Then;

  AmlBufferInit (&Then);
  Op (&Then, AML_RETURN_OP); Int (&Then, TAD_FAILED);
  AmlGenIfElse (Body, Predicate, &Then, NULL);
  AmlBufferFree (&Then);
  AmlBufferFree (Predicate);
}

STATIC
VOID
FailIfNoAccess (
  IN OUT AML_BUFFER  *Body
  )
{
  AML_BUFFER  Predicate;

  AmlBufferInit (&Predicate);
  Op (&Predicate, AML_LNOT_OP); Ref (&Predicate, "WACC");
  FailIf (Body, &Predicate);
}

STATIC
VOID
GenSetRealTime (
  IN OUT AML_BUFFER  *Device
  )
{
  AML_BUFFER  Body, Predicate, Then, Else;

  AmlBufferInit (&Body);
  CreateTimeFields (&Body, NULL);

  // Local0 = YEAR, Local1 = MNTH; count from March: Jan / Feb belong to the year before
  Op (&Body, AML_STORE_OP); Ref (&Body, "YEAR"); Loc (&Body, 0);
  Op (&Body, AML_STORE_OP); Ref (&Body, "MNTH"); Loc (&Body, 1);
  AmlBufferInit (&Predicate);
  Op (&Predicate, AML_LLESS_OP); Loc (&Predicate, 1); Int (&Predicate, 3);
  AmlBufferInit (&Then);
  Op (&Then, AML_DECREMENT_OP); Loc (&Then, 0);
  Op (&Then, AML_ADD_OP); Loc (&Then, 1); Int (&Then, 9); Loc (&Then, 1);
  AmlBufferInit (&Else);
  Op (&Else, AML_SUBTRACT_OP); Loc (&Else, 1); Int (&Else, 3); Loc (&Else, 1);
  AmlGenIfElse (&Body, &Predicate, &Then, &Else);
  AmlBufferFree (&Else);
  AmlBufferFree (&Then);
  AmlBufferFree (&Predicate);

  // Divide (Local0, 400, Local3 (year of era), Local2 (era))
  Op (&Body, AML_DIVIDE_OP); Loc (&Body, 0); Int (&Body, 400); Loc (&Body, 3); Loc (&Body, 2);

  // Local4 (day of year from March) = (153 * mp + 2) / 5 + DAYS - 1
  Op (&Body, AML_SUBTRACT_OP);
  Op (&Body, AML_ADD_OP);
  Op (&Body, AML_DIVIDE_OP);
  Op (&Body, AML_ADD_OP); Op (&Body, AML_MULTIPLY_OP); Loc (&Body, 1); Int (&Body, 153); None (&Body); Int (&Body, 2); None (&Body);
  Int (&Body, 5); None (&Body); None (&Body);
  Ref (&Body, "DAYS"); None (&Body);
  Int (&Body, 1); Loc (&Body, 4);

  // Local5 (day of era) = 365 * yoe + yoe/4 - yoe/100 + doy
  Op (&Body, AML_ADD_OP);
  Op (&Body, AML_SUBTRACT_OP);
  Op (&Body, AML_ADD_OP); Op (&Body, AML_MULTIPLY_OP); Loc (&Body, 3); Int (&Body, 365); None (&Body); DivBy (&Body, 3, 4); None (&Body);
  DivBy (&Body, 3, 100); None (&Body);
  Loc (&Body, 4); Loc (&Body, 5);

  // Local5 (days since 1970) = era * DAYS_PER_ERA + doe - DAYS_TO_EPOCH
  Op (&Body, AML_SUBTRACT_OP);
  Op (&Body, AML_ADD_OP); Op (&Body, AML_MULTIPLY_OP); Loc (&Body, 2); Int (&Body, DAYS_PER_ERA); None (&Body); Loc (&Body, 5); None (&Body);
  Int (&Body, DAYS_TO_EPOCH); Loc (&Body, 5);

  // The counter starts at 1970 and holds 16 bits of days.
  AmlBufferInit (&Predicate);
  Op (&Predicate, AML_LOR_OP);
  Op (&Predicate, AML_LLESS_OP); Ref (&Predicate, "YEAR"); Int (&Predicate, 1970);
  Op (&Predicate, AML_LGREATER_OP); Loc (&Predicate, 5); Int (&Predicate, 0xFFFF);
  FailIf (&Body, &Predicate);

  // UM 9.1.5.2: write DAY, then HH-MM-SS, each once the last write is taken over.
  FailIfNoAccess (&Body);
  Op (&Body, AML_STORE_OP); Loc (&Body, 5); Ref (&Body, "RDAY");
  FailIfNoAccess (&Body);
  Op (&Body, AML_STORE_OP);
  Op (&Body, AML_OR_OP);
  Op (&Body, AML_OR_OP);
  Op (&Body, AML_SHIFT_LEFT_OP); Ref (&Body, "HOUR"); Int (&Body, 16); None (&Body);
  Op (&Body, AML_SHIFT_LEFT_OP); Ref (&Body, "MINU"); Int (&Body, 8); None (&Body);
  None (&Body);
  Ref (&Body, "SECS"); None (&Body);
  Ref (&Body, "RHMS");
  FailIfNoAccess (&Body);

  Op (&Body, AML_RETURN_OP); Int (&Body, 0);

  AmlGenMethod (Device, "_SRT", 1, TRUE, &Body);
  AmlBufferFree (&Body);
}

STATIC
VOID
RtcAdd (
  IN OUT AML_BUFFER          *Scope,
  IN     CONST ACPI_CONTEXT  *Context,
  IN     INT32               Node,
  IN     UINTN               Index
  )
{
  STATIC CONST AML_FIELD_ENTRY  Fields[] = {
    { "LCTL", RTC_LOSC_CTRL },
    { "RDAY", RTC_DAY       },
    { "RHMS", RTC_HH_MM_SS  },
  };
  AML_BUFFER  Device, Body;
  CONST VOID  *Fdt = Context->Fdt;
  UINT64      Base, Size;

  if (Index != 0) {
    DEBUG ((DEBUG_WARN, "%a: only one RTC is described; %a skipped\n", __func__, fdt_get_name (Fdt, Node, NULL)));
    return;
  }

  if (EFI_ERROR (AcpiDtGetReg (Fdt, Node, 0, &Base, &Size)) || (Size < RTC_REGION_SIZE)) {
    DEBUG ((DEBUG_ERROR, "%a: RTC reg unusable; %a not published\n", __func__, RTC_NAME));
    return;
  }

  AmlBufferInit (&Device);
  AmlGenNameString8 (&Device, "_HID", RTC_HID);
  AmlGenNameInteger (&Device, "_UID", 0);

  AmlBufferInit (&Body);
  Op (&Body, AML_RETURN_OP); Int (&Body, TAD_CAP_REAL_TIME);
  AmlGenMethod (&Device, "_GCP", 0, FALSE, &Body);
  AmlBufferFree (&Body);

  AmlGenOperationRegion (&Device, "RTCR", Base, RTC_REGION_SIZE);
  AmlGenField (&Device, "RTCR", Fields, ARRAY_SIZE (Fields));
  GenWaitAccess (&Device);
  GenGetRealTime (&Device);
  GenSetRealTime (&Device);

  AmlGenDevice (Scope, RTC_NAME, &Device);
  AcpiNamespaceRecord (Context->Namespace, Node, DSDT_SYSTEM_BUS, RTC_NAME);
  DEBUG ((DEBUG_INFO, "%a: %a is %a (%a) at 0x%lx\n", __func__, RTC_NAME, RTC_HID,
    fdt_get_name (Fdt, Node, NULL), Base));

  AmlBufferFree (&Device);
}

STATIC CONST CHAR8 *CONST  mRtcCompatible[] = {
  "allwinner,rtc-v201",
  NULL
};

CONST ACPI_DRIVER  gAcpiDriverSunxiRtc = {
  .Name       = "sunxi rtc",
  .Compatible = mRtcCompatible,
  .Add        = RtcAdd
};
