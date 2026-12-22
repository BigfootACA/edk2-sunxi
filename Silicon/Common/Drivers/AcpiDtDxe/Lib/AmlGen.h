/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef AML_GEN_H_
#define AML_GEN_H_

typedef struct _AML_BUFFER {
  UINT8         *Data;
  UINTN         Size;
  UINTN         Capacity;
  EFI_STATUS    Status;
} AML_BUFFER;

VOID
AmlBufferInit (
  OUT AML_BUFFER  *Buffer
  );

VOID
AmlBufferFree (
  IN OUT AML_BUFFER  *Buffer
  );

VOID
AmlBufferAppend (
  IN OUT AML_BUFFER  *Buffer,
  IN     CONST VOID  *Data,
  IN     UINTN       Size
  );

VOID
AmlBufferAppendBuffer (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Source
  );

VOID
AmlBufferAppendByte (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       Byte
  );

VOID
AmlGenWritePkgLength (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINTN       Payload
  );

VOID
AmlGenWriteFieldLength (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINTN       Bits
  );

VOID
AmlGenRdGpioIo (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     BOOLEAN      ActiveLow,
  IN     CONST CHAR8  *Controller
  );

VOID
AmlGenRdGpioInput (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     UINT8        Pull,
  IN     CONST CHAR8  *Controller
  );

//
// Shared input GpioIo with controller-specific vendor data, for a pin that
// is also a GpioInt of the same consumer (card detect: GpioClx refuses an
// IO connection to a pin another Exclusive connection holds).
//
VOID
AmlGenRdGpioInputVendor (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     UINT8        Pull,
  IN     CONST CHAR8  *Controller,
  IN     CONST UINT8  *VendorData,
  IN     UINT16       VendorLength
  );

//
// RADXA100 GpioIo vendor data byte 0, bit 0: the controller reports this
// input inverted.  A consumer that only understands active-low (sdport's
// card detect) then reads an active-high signal correctly.
//
#define AML_RD_SUNXI_GPIO_VENDOR_INVERT  BIT0

//
// Exclusive single-pin GpioIo, OutputOnly, no pull.
//
VOID
AmlGenRdGpioOutput (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     CONST CHAR8  *Controller
  );

#define AML_RD_GPIO_INT_EDGE        BIT0
#define AML_RD_GPIO_INT_ACTIVE_LOW  BIT1
#define AML_RD_GPIO_INT_ACTIVE_BOTH BIT2
#define AML_RD_GPIO_INT_SHARED      BIT3
#define AML_RD_GPIO_INT_WAKE        BIT4
#define AML_RD_GPIO_PULL_UP         0x01
#define AML_RD_GPIO_PULL_DOWN       0x02

VOID
AmlGenRdGpioInt (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       Pin,
  IN     UINT16       IntFlags,
  IN     UINT8        Pull,
  IN     CONST CHAR8  *Controller,
  IN     CONST UINT8  *VendorData,
  IN     UINT16       VendorLength
  );

VOID
AmlGenBufferValue (
  IN OUT AML_BUFFER  *Buffer,
  IN     CONST VOID  *Bytes,
  IN     UINTN       Size
  );

VOID
AmlGenPackage (
  IN OUT AML_BUFFER        *Buffer,
  IN     UINTN             Count,
  IN     CONST AML_BUFFER  *Elements
  );

VOID
AmlGenInteger (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT64      Value
  );

VOID
AmlGenNameString (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path
  );

VOID
AmlGenNameInteger (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path,
  IN     UINT64       Value
  );

VOID
AmlGenNameQWord (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path,
  IN     UINT64       Value
  );

VOID
AmlGenNameString8 (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path,
  IN     CONST CHAR8  *Value
  );

VOID
AmlGenNameUnicode (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Path,
  IN     CONST CHAR8  *Value
  );

VOID
AmlGenString (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Value
  );

VOID
AmlGenResourceTemplateValue (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST AML_BUFFER  *Resources
  );

VOID
AmlGenNameBuffer (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Value
  );

VOID
AmlGenNameResourceTemplate (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Resources
  );

VOID
AmlGenAlias (
  IN OUT AML_BUFFER   *Buffer,
  IN     CONST CHAR8  *Source,
  IN     CONST CHAR8  *Alias
  );

VOID
AmlGenDevice (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Body
  );

VOID
AmlGenThermalZone (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Body
  );

VOID
AmlGenPowerResource (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     UINT8             SystemLevel,
  IN     UINT16            ResourceOrder,
  IN     CONST AML_BUFFER  *Body
  );

VOID
AmlGenScope (
  IN OUT AML_BUFFER        *Buffer,
  IN     CONST CHAR8       *Path,
  IN     CONST AML_BUFFER  *Body
  );

VOID
AmlGenRdMemory32Fixed (
  IN OUT AML_BUFFER  *Buffer,
  IN     BOOLEAN     IsReadWrite,
  IN     UINT32      BaseAddress,
  IN     UINT32      Length
  );

#define AML_RD_SPACE_MEMORY  0
#define AML_RD_SPACE_IO      1
#define AML_RD_SPACE_BUS     2

#define AML_RD_SPACE_PRODUCER    0
#define AML_RD_SPACE_CONSUMER    BIT0
#define AML_RD_SPACE_SUB_DECODE  BIT1
#define AML_RD_SPACE_MIN_FIXED   BIT2
#define AML_RD_SPACE_MAX_FIXED   BIT3

#define AML_RD_MEMORY_READ_WRITE    BIT0
#define AML_RD_MEMORY_CACHEABLE     BIT1
#define AML_RD_MEMORY_PREFETCHABLE  (BIT1 | BIT2)

#define AML_RD_REGISTER_SYSTEM_MEMORY  0x00
#define AML_RD_REGISTER_FUNCTIONAL     0x7F

VOID
AmlGenRdRegister (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       SpaceId,
  IN     UINT8       BitWidth,
  IN     UINT8       BitOffset,
  IN     UINT64      Address,
  IN     UINT8       AccessSize
  );

VOID
AmlGenRdQWordSpace (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       SpaceType,
  IN     UINT8       GeneralFlags,
  IN     UINT8       TypeFlags,
  IN     UINT64      Minimum,
  IN     UINT64      Maximum,
  IN     UINT64      Translation,
  IN     UINT64      Length
  );

VOID
AmlGenRdWordSpace (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINT8       SpaceType,
  IN     UINT8       GeneralFlags,
  IN     UINT8       TypeFlags,
  IN     UINT16      Minimum,
  IN     UINT16      Maximum,
  IN     UINT16      Translation,
  IN     UINT16      Length
  );

VOID
AmlGenRdI2cSerialBus (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       SlaveAddress,
  IN     UINT32       ConnectionSpeed,
  IN     CONST CHAR8  *Controller
  );

VOID
AmlGenRdSpiSerialBus (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT16       DeviceSelection,
  IN     UINT32       ConnectionSpeed,
  IN     UINT8        DataBitLength,
  IN     UINT8        Phase,
  IN     UINT8        Polarity,
  IN     CONST CHAR8  *Controller
  );

#define AML_RD_UART_FLOW_HARDWARE  0x01
#define AML_RD_UART_STOP_ONE       0x04
#define AML_RD_UART_DATA_EIGHT     0x30
#define AML_RD_UART_LINE_RTS       BIT7
#define AML_RD_UART_LINE_CTS       BIT6

VOID
AmlGenRdUartSerialBus (
  IN OUT AML_BUFFER   *Buffer,
  IN     UINT32       BaudRate,
  IN     UINT16       Flags,
  IN     UINT8        LinesInUse,
  IN     UINT16       FifoSize,
  IN     CONST CHAR8  *Controller
  );

VOID
AmlGenSizedBuffer (
  IN OUT AML_BUFFER  *Buffer,
  IN     UINTN       Size
  );

#define AML_RD_INT_CONSUMER      BIT0
#define AML_RD_INT_EDGE          BIT1
#define AML_RD_INT_ACTIVE_LOW    BIT2
#define AML_RD_INT_SHARED        BIT3
#define AML_RD_INT_WAKE_CAPABLE  BIT4

VOID
AmlGenRdInterrupt (
  IN OUT AML_BUFFER    *Buffer,
  IN     UINT8         Flags,
  IN     CONST UINT32  *Interrupts,
  IN     UINTN         Count
  );

#endif // AML_GEN_H_
