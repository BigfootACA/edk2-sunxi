/** @file
  Mentor MUSB core driver: registers and private data.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef INVENTRA_USB_DXE_H_
#define INVENTRA_USB_DXE_H_

#include <Uefi.h>
#include <IndustryStandard/Usb.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/InventraUsbDevice.h>
#include <Protocol/UsbDevice.h>
#include <Protocol/UsbFunctionIo.h>

//
// Register bits (Mentor MUSB, peripheral side).
//
#define POWER_SUSPENDM          BIT0
#define POWER_RESET             BIT3
#define POWER_HSMODE            BIT4
#define POWER_HSENAB            BIT5
#define POWER_SOFTCONN          BIT6

#define INTRUSB_SUSPEND         BIT0
#define INTRUSB_RESUME          BIT1
#define INTRUSB_RESET           BIT2
#define INTRUSB_SOF             BIT3
#define INTRUSB_DISCONNECT      BIT5

#define CSR0_RXPKTRDY           BIT0
#define CSR0_TXPKTRDY           BIT1
#define CSR0_SENTSTALL          BIT2
#define CSR0_DATAEND            BIT3
#define CSR0_SETUPEND           BIT4
#define CSR0_SENDSTALL          BIT5
#define CSR0_SVDRXPKTRDY        BIT6
#define CSR0_SVDSETUPEND        BIT7

#define TXCSR_TXPKTRDY          BIT0
#define TXCSR_FIFONOTEMPTY      BIT1
#define TXCSR_UNDERRUN          BIT2
#define TXCSR_FLUSHFIFO         BIT3
#define TXCSR_SENDSTALL         BIT4
#define TXCSR_SENTSTALL         BIT5
#define TXCSR_CLRDATATOG        BIT6
#define TXCSR_INCOMPTX          BIT7
#define TXCSR_DMAREQMODE        BIT10
#define TXCSR_DMAREQENAB        BIT12
#define TXCSR_MODE              BIT13
#define TXCSR_AUTOSET           BIT15
// Written as 1 to keep (0 clears them)
#define TXCSR_WZC_BITS          (TXCSR_INCOMPTX | TXCSR_SENTSTALL | TXCSR_UNDERRUN | TXCSR_FIFONOTEMPTY)

#define RXCSR_RXPKTRDY          BIT0
#define RXCSR_OVERRUN           BIT2
#define RXCSR_FLUSHFIFO         BIT4
#define RXCSR_SENDSTALL         BIT5
#define RXCSR_SENTSTALL         BIT6
#define RXCSR_CLRDATATOG        BIT7
#define RXCSR_WZC_BITS          (RXCSR_SENTSTALL | RXCSR_OVERRUN | RXCSR_RXPKTRDY)
#define RXCSR_DMAREQMODE        BIT11
#define RXCSR_DMAREQENAB        BIT13
#define RXCSR_AUTOCLEAR         BIT15

//
// Allwinner inner DMA (MUSB_QUIRK_SUNXI_INNER_DMA), from the vendor BSP
// (drivers/usb/sunxi_usb: sunxi_udc_dma.c, usbc_dev.c, sunxi_usb_bsp.h).
// One channel per bulk endpoint; it moves whole max packets between memory
// and the endpoint FIFO, the endpoint in DMA request mode 1 with AutoSet
// (IN) / AutoClear (OUT).
//
#define SUNXI_DMA_INTE          0x0500              // 16 bit, bit n: channel n
#define SUNXI_DMA_INTS          0x0504              // 16 bit, write 1 to clear: channel n done
#define SUNXI_DMA_CFG(n)        (0x0540 + 0x10 * (n))
#define   SUNXI_DMA_CFG_START     BIT31             // set to start, clears when done
#define   SUNXI_DMA_CFG_BURST(x)  (((UINT32)(x) & 0x7FF) << 16)   // the max packet size
#define   SUNXI_DMA_CFG_RX        BIT4              // FIFO to memory
#define   SUNXI_DMA_CFG_EP(x)     ((UINT32)(x) & 0xF)
#define SUNXI_DMA_ADDR(n)       (0x0544 + 0x10 * (n))  // address bits 31:0
#define SUNXI_DMA_BC(n)         (0x0548 + 0x10 * (n))  // bytes
#define SUNXI_DMA_RESIDUAL(n)   (0x054C + 0x10 * (n))  // bytes not moved yet
#define SUNXI_DMA_ADDR_EXT0     0x0640              // address bits 34:32, 3 bits per channel 0 .. 9
#define SUNXI_DMA_ADDR_EXT1     0x0644              // ... channels 10 .. 15
#define SUNXI_DMA_CHANNELS      16
#define SUNXI_DMA_MAX_ADDRESS   0x7FFFFFFFFULL      // 35 bits
#define SUNXI_DMA_ALIGN         64                  // OUT: whole cache lines (the buffer is invalidated)
#define SUNXI_DMA_MAX_BYTES     SIZE_16MB

#define FIFOSZ_DPB              BIT4
#define FIFOSZ(Bytes)           (HighBitSet32 (Bytes) - 3)        // 8 << n bytes

//
// Endpoint use: 0 control, 1 bulk IN + bulk OUT (EmbeddedPkg's
// USB_DEVICE_PROTOCOL has a single pair).
//
#define EP0_MAX_PACKET          64
#define EP0_BUFFER_SIZE         512
#define BULK_EP                 1
#define BULK_FIFO_SIZE          512
#define FIFO_EP0_BYTES          64
#define FIFO_TX_ADDR            FIFO_EP0_BYTES
#define FIFO_RX_ADDR            (FIFO_TX_ADDR + BULK_FIFO_SIZE)
#define FIFO_BYTES_NEEDED       (FIFO_RX_ADDR + 2 * BULK_FIFO_SIZE)   // RX double buffered

#define RX_QUEUE_SIZE           8192                // OUT packets waiting for the client (4 MiB)
#define RX_PACKETS_PER_DRAIN    32                  // PIO: about 0.5 ms
#define RX_SPIN_US              20                  // wait for the next back-to-back packet
#define TX_BUFFER_SIZE          SIZE_1MB

#define DISCONNECT_US           (20 * 1000)
#define DRAIN_PERIOD            EFI_TIMER_PERIOD_MILLISECONDS (1)
#define DELIVER_PERIOD          EFI_TIMER_PERIOD_MILLISECONDS (5)

//
// EFI_USBFN_IO_PROTOCOL (InventraUsbFn.c)
//
#define FN_EP_COUNT             32                  // indexed (number << 1) | IN
#define FN_MSG_QUEUE_SIZE       64
#define FN_CONFIG_SIZE          EP0_BUFFER_SIZE     // configuration descriptor set
#define FN_MAX_INTERFACES       8
#define FN_MAX_ALT_SETTINGS     8
#define FN_MAX_TRANSFER         SIZE_16MB           // PIO from / to the client's buffer: any size
#define FN_PACKETS_PER_SERVICE  64                  // PIO: about 1 ms per endpoint at most
#define FN_SPIN_US              20                  // wait for the FIFO / the next packet

typedef enum {
  Ep0Idle,
  Ep0Tx,          // IN data stage
  Ep0Status,      // waiting for the status stage to complete
  Ep0Rx,          // UsbFnIo: OUT data stage
  Ep0WaitClient   // UsbFnIo: setup handed to the client (SETUP not serviced: the controller NAKs)
} EP0_STATE;

typedef enum {
  InventraUsbOwnerNone,
  InventraUsbOwnerUsbDevice,                // USB_DEVICE_PROTOCOL (Fastboot); never released
  InventraUsbOwnerUsbFn                     // EFI_USBFN_IO_PROTOCOL, StartController .. StopController
} MUSB_OWNER;

typedef struct {
  VOID      *Data;              // pool, handed to the client
  UINT32    Length;
} MUSB_RX_PACKET;

typedef struct {
  BOOLEAN    Defined;                       // in the client's descriptors
  BOOLEAN    Enabled;                       // configured, in the current alternate setting
  BOOLEAN    Stalled;
  BOOLEAN    Queued;                        // client transfer accepted, not completed
  BOOLEAN    ZeroLength;                    // IN: end whole max packet transfers with a ZLP (policy)
  BOOLEAN    ZlpPending;                    // IN: the ZLP is still to be loaded
  UINT8      Interface;
  UINT8      AltSettings;                   // bit n: used by alternate setting n
  UINT16     MaxPacket;
  UINT16     FifoAddress;                   // bytes
  BOOLEAN    DoubleBuffered;
  UINT8      *Buffer;                       // the client's
  UINTN      Length;
  UINTN      Offset;                        // bytes loaded (IN) / received (OUT)
  BOOLEAN    DmaActive;                     // inner DMA channel running for [Offset, Offset + DmaLength)
  UINTN      DmaLength;
  UINT32     DmaPolls;                      // service calls that found it still running
} MUSB_FN_EP;

typedef struct {
  EFI_USBFN_MESSAGE            Message;
  EFI_USBFN_MESSAGE_PAYLOAD    Payload;
} MUSB_FN_MSG;

#define MUSB_SIGNATURE  SIGNATURE_32 ('M', 'U', 'S', 'B')

typedef struct {
  UINT32                    Signature;
  MUSB_DEVICE_PROTOCOL      *InventraUsb;
  UINTN                     Base;
  MUSB_REGISTER_MAP         Regs;
  MUSB_OWNER                Owner;

  EFI_EVENT                 DrainEvent;     // TPL_NOTIFY: controller events
  EFI_EVENT                 DeliverEvent;   // TPL_CALLBACK: client callbacks
  BOOLEAN                   Running;
  BOOLEAN                   InDrain;
  BOOLEAN                   InDeliver;
  BOOLEAN                   Configured;
  BOOLEAN                   HighSpeed;
  BOOLEAN                   SeenReset;      // since the last soft connect
  UINT16                    BulkMaxPacket;

  EP0_STATE                 Ep0State;
  UINT8                     Ep0Buffer[EP0_BUFFER_SIZE];
  UINTN                     Ep0Length;
  UINTN                     Ep0Offset;
  BOOLEAN                   Ep0Zlp;
  BOOLEAN                   AddressPending;
  UINT8                     Address;

  MUSB_RX_PACKET            *RxQueue;       // RxHead == RxTail: empty
  UINTN                     RxHead;
  UINTN                     RxTail;

  UINT8                     *TxBuffer;
  UINTN                     TxLength;
  UINTN                     TxOffset;
  BOOLEAN                   TxZlp;          // whole max packets: end with a zero-length packet
  BOOLEAN                   TxBusy;
  BOOLEAN                   TxDone;         // sent, TxCallback not called yet

  BOOLEAN                   Started;        // UsbDeviceStart called
  USB_DEVICE_DESCRIPTOR     *DeviceDescriptor;
  VOID                      **Descriptors;
  USB_DEVICE_RX_CALLBACK    RxCallback;
  USB_DEVICE_TX_CALLBACK    TxCallback;

  //
  // EFI_USBFN_IO_PROTOCOL client state (InventraUsbFn.c).
  //
  EFI_USBFN_IO_PROTOCOL     UsbFnIo;
  MUSB_FN_EP                *FnEp;          // FN_EP_COUNT
  MUSB_FN_MSG               *FnMsg;         // FnMsgHead == FnMsgTail: empty
  UINTN                     FnMsgHead;
  UINTN                     FnMsgTail;
  USB_DEVICE_DESCRIPTOR     FnDeviceDescriptor;
  UINT8                     *FnConfig;      // configuration descriptor set
  VOID                      *FnConfigs[1];  // -> FnConfig, for Descriptors
  UINT8                     FnAltSettings[FN_MAX_INTERFACES];  // bit n: interface has alternate setting n
  UINT8                     FnAltSetting[FN_MAX_INTERFACES];   // current alternate setting
  BOOLEAN                   FnDoubleBuffered;
  BOOLEAN                   FnInnerDma;     // MUSB_QUIRK_SUNXI_INNER_DMA
  BOOLEAN                   FnAttached;     // bus reset seen since start / detach
  BOOLEAN                   FnSuspended;
  USB_DEVICE_REQUEST        Ep0Request;     // last setup handed to the client
  UINTN                     Ep0MsgSlot;     // ... its FnMsg entry
  BOOLEAN                   Ep0Delivered;   // ... taken by EventHandler
  BOOLEAN                   Ep0ClientData;  // data stage is the client's (completion message)
  BOOLEAN                   Ep0DataIn;
  VOID                      *Ep0ClientBuffer;
  UINTN                     Ep0ClientLength;
} MUSB;

#define MUSB_FROM_USBFN(a)  (CR (a, MUSB, UsbFnIo, MUSB_SIGNATURE))

//
// Register access
//
#define R8(M, R)      MmioRead8 ((M)->Base + (M)->Regs.R)
#define R16(M, R)     MmioRead16 ((M)->Base + (M)->Regs.R)
#define W8(M, R, V)   MmioWrite8 ((M)->Base + (M)->Regs.R, (UINT8)(V))
#define W16(M, R, V)  MmioWrite16 ((M)->Base + (M)->Regs.R, (UINT16)(V))

//
// InventraUsbDxe.c: core, shared with InventraUsbFn.c
//
VOID
ReadFifo (
  IN  MUSB   *M,
  IN  UINTN  Ep,
  OUT UINT8  *Buffer,
  IN  UINTN  Length
  );

VOID
WriteFifo (
  IN MUSB         *M,
  IN UINTN        Ep,
  IN CONST UINT8  *Buffer,
  IN UINTN        Length
  );

BOOLEAN
IsPeripheral (
  IN MUSB  *M
  );

/**
  Next packet of the endpoint 0 IN data stage (Ep0Buffer, Ep0Length,
  Ep0Offset, Ep0Zlp). TPL_NOTIFY, Index 0.
**/
VOID
Ep0SendChunk (
  IN MUSB  *M
  );

/**
  Soft connect with the FIFOs set up for the owner. TPL_NOTIFY.
**/
VOID
ControllerStart (
  IN MUSB  *M
  );

/**
  Soft disconnect. TPL_NOTIFY.
**/
VOID
ControllerStop (
  IN MUSB  *M
  );

/**
  Process the controller's events now. TPL_NOTIFY at most.
**/
VOID
Drain (
  IN MUSB  *M
  );

VOID
StartTimers (
  IN MUSB  *M
  );

//
// InventraUsbFn.c: EFI_USBFN_IO_PROTOCOL. The hooks run at TPL_NOTIFY, from
// the event drain.
//
/**
  Install EFI_USBFN_IO_PROTOCOL (and a device path) on *Handle (a new
  handle if NULL).
**/
EFI_STATUS
InventraUsbFnInstall (
  IN     MUSB        *M,
  IN OUT EFI_HANDLE  *Handle
  );

/**
  @retval TRUE   The setup is the client's (or answered here): the core does
                 nothing more with it.
**/
BOOLEAN
InventraUsbFnForwardSetup (
  IN MUSB                *M,
  IN USB_DEVICE_REQUEST  *Request
  );

/**
  The endpoint 0 interrupt while the client owns the control transfer
  (Ep0Rx, end of an IN data stage / status stage).
**/
VOID
InventraUsbFnEp0Interrupt (
  IN MUSB    *M,
  IN UINT16  Csr
  );

EFI_STATUS
InventraUsbFnConfigure (
  IN MUSB  *M
  );

VOID
InventraUsbFnUnconfigure (
  IN MUSB  *M
  );

VOID
InventraUsbFnHostHalt (
  IN MUSB     *M,
  IN UINTN    Ep,
  IN BOOLEAN  Halt
  );

BOOLEAN
InventraUsbFnHalted (
  IN MUSB   *M,
  IN UINTN  Ep
  );

INTN
InventraUsbFnGetInterface (
  IN  MUSB    *M,
  IN  UINT16  Interface,
  OUT UINT8   *Buffer
  );

/**
  Bus events: INTRUSB_* bits.
**/
VOID
InventraUsbFnBusEvent (
  IN MUSB   *M,
  IN UINT8  Usb
  );

/**
  DEBUG builds: log what each queued transfer is waiting for (the host
  resets a device that stopped answering).
**/
VOID
InventraUsbFnDumpQueued (
  IN MUSB  *M
  );

/**
  Move bulk data between the FIFOs and the client's buffers.
**/
VOID
InventraUsbFnService (
  IN MUSB  *M
  );

/**
  FIFO RAM layout of the client's endpoints. TPL_NOTIFY.
**/
VOID
InventraUsbFnSetupFifos (
  IN MUSB  *M
  );

/**
  The controller stops (soft disconnect): transfers aborted, detach
  reported.
**/
VOID
InventraUsbFnDetach (
  IN MUSB  *M
  );

#endif // INVENTRA_USB_DXE_H_
