/** @file
  Synopsys DesignWare USB3 DRD controller (DWC_usb3 / DWC_usb31) core driver.

  Register offsets are from the start of the xHCI window (the DWC3 global
  registers start at 0xC100), names after the Linux dwc3 driver (core.h).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef DW_USB3_DXE_H_
#define DW_USB3_DXE_H_

#include <Uefi.h>
#include <IndustryStandard/Usb.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DmaLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/DwUsb3Device.h>
#include <Protocol/UsbDevice.h>
#include <Protocol/UsbFunctionIo.h>
#include <Protocol/UsbFnIoStreams.h>

//
// Global registers
//
// xHCI
#define XHCI_USBCMD_OFFSET      0x00      // from the operational base (CAPLENGTH)
#define   XHCI_USBCMD_HCRST       BIT1

#define DWC3_GSBUSCFG0          0xC100
#define DWC3_GCTL               0xC110
#define   GCTL_PRTCAPDIR_MASK     (3U << 12)
#define   GCTL_PRTCAP_HOST        (1U << 12)
#define   GCTL_PRTCAP_DEVICE      (2U << 12)
#define   GCTL_CORESOFTRESET      BIT11
#define   GCTL_SCALEDOWN_MASK     (3U << 4)
#define   GCTL_DISSCRAMBLE        BIT3
#define DWC3_GSTS               0xC118
#define DWC3_GSNPSID            0xC120
#define DWC3_GUID               0xC128
#define DWC3_GHWPARAMS0         0xC140
#define DWC3_GHWPARAMS3         0xC14C
#define DWC3_GUSB2PHYCFG        0xC200
#define   USB2PHYCFG_PHYSOFTRST   BIT31
#define   USB2PHYCFG_U2_FREECLK   BIT30
#define   USB2PHYCFG_TRDTIM_MASK  (0xFU << 10)
#define   USB2PHYCFG_TRDTIM_8BIT  (9U << 10)
#define   USB2PHYCFG_TRDTIM_16BIT (5U << 10)
#define   USB2PHYCFG_ENBLSLPM     BIT8
#define   USB2PHYCFG_SUSPHY       BIT6
#define   USB2PHYCFG_PHYIF        BIT3
#define DWC3_GUSB3PIPECTL       0xC2C0
#define   USB3PIPECTL_PHYSOFTRST  BIT31
#define   USB3PIPECTL_SUSPHY      BIT17
#define DWC3_GEVNTADRLO         0xC400
#define DWC3_GEVNTADRHI         0xC404
#define DWC3_GEVNTSIZ           0xC408
#define   GEVNTSIZ_INTMASK        BIT31
#define DWC3_GEVNTCOUNT         0xC40C
#define   GEVNTCOUNT_MASK         0xFFFCU

//
// Device registers
//
#define DWC3_DCFG               0xC700
#define   DCFG_SPEED_MASK         7U
#define   DCFG_SPEED_HS           0U
#define   DCFG_SPEED_SS           4U
#define   DCFG_NUMP_MASK          (0x1FU << 17)
#define   DCFG_NUMP(n)            ((UINT32)(n) << 17)
#define   DCFG_DEVADDR_MASK       (0x7FU << 3)
#define   DCFG_DEVADDR(a)         ((UINT32)(a) << 3)
#define DWC3_DCTL               0xC704
#define   DCTL_RUN_STOP           BIT31
#define   DCTL_CSFTRST            BIT30
#define DWC3_DEVTEN             0xC708
#define   DEVTEN_DISCONNEVTEN     BIT0
#define   DEVTEN_USBRSTEN         BIT1
#define   DEVTEN_CONNECTDONEEN    BIT2
#define   DEVTEN_ULSTCNGEN        BIT3
#define DWC3_DSTS               0xC70C
#define   DSTS_DEVCTRLHLT         BIT22
#define   DSTS_CONNECTSPD         7U
#define DWC3_DALEPENA           0xC720
#define DWC3_DEPCMDPAR2(n)      (0xC800 + (n) * 0x10)
#define DWC3_DEPCMDPAR1(n)      (0xC804 + (n) * 0x10)
#define DWC3_DEPCMDPAR0(n)      (0xC808 + (n) * 0x10)
#define DWC3_DEPCMD(n)          (0xC80C + (n) * 0x10)
#define   DEPCMD_SETEPCONFIG      1
#define   DEPCMD_SETTRANSFRESOURCE 2
#define   DEPCMD_SETSTALL         4
#define   DEPCMD_CLEARSTALL       5
#define   DEPCMD_STARTTRANSFER    6
#define   DEPCMD_UPDATETRANSFER   7
#define   DEPCMD_ENDTRANSFER      8
#define   DEPCMD_DEPSTARTCFG      9
#define   DEPCMD_CMDIOC           BIT8
#define   DEPCMD_CMDACT           BIT10
#define   DEPCMD_HIPRI_FORCERM    BIT11
#define   DEPCMD_PARAM(x)         ((UINT32)(x) << 16)
#define   DEPCMD_GET_RSC_IDX(x)   (((x) >> 16) & 0x7F)
#define   DEPCMD_STATUS(x)        (((x) >> 12) & 0xF)

// DEPCFG parameters
#define DEPCFG_EP_TYPE(t)         ((UINT32)(t) << 1)
#define DEPCFG_MAX_PACKET(n)      ((UINT32)(n) << 3)
#define DEPCFG_FIFO_NUMBER(n)     ((UINT32)(n) << 17)
#define DEPCFG_BURST(n)           ((UINT32)(n) << 22)   // SuperSpeed bMaxBurst
#define DEPCFG_STREAM_EVENT_EN    BIT13
#define DEPCFG_STREAM_CAPABLE     BIT24
#define DEPCFG_ACTION_INIT        (0U << 30)
#define DEPCFG_ACTION_MODIFY      (2U << 30)
#define DEPCFG_XFER_COMPLETE_EN   BIT8
#define DEPCFG_XFER_IN_PROGRESS_EN BIT9
#define DEPCFG_XFER_NOT_READY_EN  BIT10
#define DEPCFG_EP_NUMBER(n)       ((UINT32)(n) << 25)

//
// TRB (16 bytes, 16-byte aligned)
//
typedef struct {
  UINT32    BufferLo;
  UINT32    BufferHi;
  UINT32    Size;             // BUFSIZ 23:0 (remaining after completion), TRBSTS 31:28
  UINT32    Ctrl;
} DWC3_TRB;

#define TRB_SIZE_MASK           0x00FFFFFFU
#define TRB_CTRL_HWO            BIT0
#define TRB_CTRL_LST            BIT1
#define TRB_CTRL_CHN            BIT2
#define TRB_CTRL_CSP            BIT3
#define TRB_CTRL_TRBCTL(n)      ((UINT32)(n) << 4)
#define   TRBCTL_NORMAL           1
#define   TRBCTL_CONTROL_SETUP    2
#define   TRBCTL_CONTROL_STATUS2  3
#define   TRBCTL_CONTROL_STATUS3  4
#define   TRBCTL_CONTROL_DATA     5
#define   TRBCTL_LINK_TRB         8
#define TRB_CTRL_ISP_IMI        BIT10
#define TRB_CTRL_IOC            BIT11
#define TRB_CTRL_SID(n)         ((UINT32)(n) << 14)     // bulk streams: stream ID

//
// Events
//
#define EVENT_IS_DEVICE(e)      (((e) & 1) != 0)
#define DEPEVT_EP(e)            (((e) >> 1) & 0x1F)
#define DEPEVT_TYPE(e)          (((e) >> 6) & 0xF)
#define   DEPEVT_XFERCOMPLETE     1
#define   DEPEVT_XFERINPROGRESS   2
#define   DEPEVT_XFERNOTREADY     3
#define   DEPEVT_EPCMDCMPLT       7
#define DEPEVT_STATUS(e)        (((e) >> 12) & 0xF)
#define DEPEVT_PARAMETERS(e)    ((e) >> 16)
#define   DEPEVT_STREAMEVT        6
#define   DEPEVT_STREAM_FOUND     1
#define   DEPEVT_STREAM_NOSTREAM  0
#define   DEPEVT_STREAM_PRIME     0xFFFE
#define   DEPEVT_CONTROL_DATA     1
#define   DEPEVT_CONTROL_STATUS   2
#define DEVT_TYPE(e)            (((e) >> 8) & 0xF)
#define   DEVT_DISCONNECT         0
#define   DEVT_USBRST             1
#define   DEVT_CONNECTDONE        2
#define   DEVT_ULSTCHNG           3
#define   DEVT_EVNTOVERFLOW       11
#define DEVT_LINK_STATE(e)      (((e) >> 16) & 0xF)
#define   LINK_STATE_U0           0                       // HS: L0
#define   LINK_STATE_U3           3                       // HS: L2 (suspend)

#define EVENT_BUFFER_SIZE       16384                     // room for bursts (see RxHarvest)

//
// Physical endpoints: 2 * number + direction (1 = IN).
//
#define EP0_OUT                 0
#define EP0_IN                  1
#define EP1_OUT                 2
#define EP1_IN                  3
#define BULK_MAX_PACKET         512

#define RX_TRB_COUNT            256                       // OUT ring, one max packet each
#define RX_QUEUE_SIZE           8192                      // OUT packets waiting for the client (4 MiB)
#define TX_BUFFER_SIZE          SIZE_1MB

//
// EFI_USBFN_IO_PROTOCOL (DwUsb3UsbFn.c)
//
#define FN_EP_COUNT             32                        // physical endpoints
#define FN_MSG_QUEUE_SIZE       64
#define FN_MAX_TRANSFER         SIZE_8MB                  // one TRB (BUFSIZ is 24 bits)
#define FN_BOUNCE_SIZE          1024                      // OUT requests shorter than a max packet
#define FN_DMA_BUFFERS          8                         // uncached AllocateTransferBuffer allocations tracked
#define FN_CONFIG_SIZE          512                       // configuration descriptor set, = EP0 buffer
#define FN_SS_MAX_BURST         15                        // SuperSpeed bulk bMaxBurst (16 packets)
#define FN_SS_MAX_STREAMS       5                         // UAS pipes: 2^5 streams (companion MaxStreams)
#define FN_MAX_INTERFACES       8
#define FN_MAX_ALT_SETTINGS     8

typedef enum {
  Ep0Setup,
  Ep0Data,
  Ep0WaitStatus,
  Ep0Status,
  Ep0WaitClient                                   // UsbFnIo: setup handed to the client
} EP0_STATE;

typedef enum {
  DwUsb3OwnerNone,
  DwUsb3OwnerUsbDevice,                           // USB_DEVICE_PROTOCOL (Fastboot); never released
  DwUsb3OwnerUsbFn                                // EFI_USBFN_IO_PROTOCOL, StartController .. StopController
} DW_USB3_OWNER;

typedef struct {
  UINTN                   Host;                   // 0: free entry
  UINTN                   Size;
  EFI_PHYSICAL_ADDRESS    Device;
  VOID                    *Mapping;               // common buffer mapping
} DW_USB3_DMA_BUFFER;

typedef struct {
  VOID      *Data;                                // pool, handed to the client
  UINT32    Length;
} DW_USB3_RX_PACKET;

typedef struct {
  BOOLEAN                 Defined;                // in the client's descriptors
  BOOLEAN                 Enabled;                // configured (SET_CONFIGURATION), in the current alternate setting
  UINT8                   Interface;              // interface number using it
  UINT8                   AltSettings;            // bit n: used by alternate setting n
  UINT8                   StreamSettings;         // bit n: with streams in alternate setting n (SuperSpeed)
  BOOLEAN                 Streams;                // enabled with streams
  UINT16                  StreamId;               // of the queued transfer
  BOOLEAN                 ForceRestart;           // restart a stream the host rejects (until it is seen to prime)
  BOOLEAN                 FirstPrimed;
  BOOLEAN                 IgnoreNoStream;         // the next NoStream event comes from an END_TRANSFER
  BOOLEAN                 Stalled;
  BOOLEAN                 Queued;                 // client transfer accepted, not completed
  BOOLEAN                 Started;                // TRBs handed to the controller
  BOOLEAN                 Preparing;              // Transfer () mapping the buffer
  BOOLEAN                 ZeroLength;             // IN: end whole max packet transfers with a ZLP
  BOOLEAN                 UseBounce;
  UINT8                   Type;
  UINT16                  MaxPacket;
  UINT32                  Resource;
  VOID                    *Buffer;                // the client's
  UINTN                   Length;                 // the client's request
  UINT32                  TrbLength;              // of Trb[0]
  UINT32                  TailLength;             // OUT: bytes past TrbLength, received in Bounce by Trb[1]
  EFI_PHYSICAL_ADDRESS    Device;                 // bus address of the data
  VOID                    *Mapping;               // DmaMap of Buffer, NULL with the bounce buffer
  DWC3_TRB                *Trb;                   // 2: data, ZLP
  EFI_PHYSICAL_ADDRESS    TrbDevice;
  UINT8                   *Bounce;                // FN_BOUNCE_SIZE
  EFI_PHYSICAL_ADDRESS    BounceDevice;
} DW_USB3_FN_EP;

typedef struct {
  EFI_USBFN_MESSAGE            Message;
  EFI_USBFN_MESSAGE_PAYLOAD    Payload;
} DW_USB3_FN_MSG;

typedef struct {
  UINT32                     Signature;
  DW_USB3_DEVICE_PROTOCOL    *Usb3;
  UINTN                      Base;
  EFI_HANDLE                 XhciHandle;
  DW_USB3_ROLE               Role;            // role the controller runs in
  DW_USB3_ROLE               FailedRole;      // last role that failed to start (not retried)
  UINT32                     Generation;      // port state the controller was started for
  UINT32                     NewGeneration;   // as last polled
  EFI_EVENT                  PollEvent;
  UINTN                      PollTicks;
  BOOLEAN                    InPoll;
  EFI_EVENT                  GadgetEvent;     // device role events, TPL_NOTIFY
  BOOLEAN                    InGadgetPoll;

  //
  // Device (gadget) state, buffers in uncached DMA memory.
  //
  BOOLEAN                    GadgetStarted;   // USB_DEVICE_PROTOCOL.Start() called
  BOOLEAN                    Running;         // DCTL.RUN_STOP set
  BOOLEAN                    Overflow;        // event buffer overflowed: restart (Poll)
  UINT32                     *Events;
  EFI_PHYSICAL_ADDRESS       EventsDevice;
  UINT32                     EventOffset;
  DWC3_TRB                   *Ep0Trb;         // one TRB (a page: [1] for a data stage ZLP)
  EFI_PHYSICAL_ADDRESS       Ep0TrbDevice;
  UINT8                      *Ep0Buffer;      // 512 bytes: setup packet, then data stage
  EFI_PHYSICAL_ADDRESS       Ep0BufferDevice;
  EP0_STATE                  Ep0State;
  BOOLEAN                    Ep0DataIn;       // direction of the data stage
  BOOLEAN                    Ep0ThreeStage;
  UINT8                      PendingAddress;
  DWC3_TRB                   *RxTrbs;         // RX_TRB_COUNT + link
  EFI_PHYSICAL_ADDRESS       RxTrbsDevice;
  UINT8                      *RxBuffers;
  EFI_PHYSICAL_ADDRESS       RxBuffersDevice;
  DW_USB3_RX_PACKET          *RxQueue;        // RxQueueHead == RxQueueTail: empty
  UINTN                      RxQueueHead;
  UINTN                      RxQueueTail;
  UINTN                      RxNext;
  UINT32                     RxResource;
  UINT32                     TxResource;
  DWC3_TRB                   *TxTrb;
  EFI_PHYSICAL_ADDRESS       TxTrbDevice;
  UINT8                      *TxBuffer;
  EFI_PHYSICAL_ADDRESS       TxBufferDevice;
  BOOLEAN                    TxBusy;
  BOOLEAN                    TxDone;          // IN completed, TxCallback not called yet
  BOOLEAN                    RxPending;       // OUT completions not harvested yet
  BOOLEAN                    InDeliver;
  BOOLEAN                    Configured;
  USB_DEVICE_DESCRIPTOR      *DeviceDescriptor;
  VOID                       **Descriptors;
  USB_DEVICE_RX_CALLBACK     RxCallback;
  USB_DEVICE_TX_CALLBACK     TxCallback;
  DW_USB3_OWNER              Owner;

  //
  // EFI_USBFN_IO_PROTOCOL client state (DwUsb3UsbFn.c).
  //
  EFI_USBFN_IO_PROTOCOL      UsbFnIo;
  USBFN_IO_STREAMS_PROTOCOL  FnStreams;
  EFI_HANDLE                 UsbFnHandle;
  DW_USB3_FN_EP              *FnEp;           // FN_EP_COUNT, indexed by physical endpoint
  DW_USB3_FN_MSG             *FnMsg;          // FnMsgHead == FnMsgTail: empty
  UINTN                      FnMsgHead;
  UINTN                      FnMsgTail;
  USB_DEVICE_DESCRIPTOR      FnDeviceDescriptor;
  UINT8                      *FnConfig;       // configuration descriptor set
  VOID                       *FnConfigs[1];   // -> FnConfig, for Descriptors
  UINT8                      *FnConfigSs;     // the same at SuperSpeed: endpoint companions, 1024-byte bulk
  VOID                       *FnConfigsSs[1]; // -> FnConfigSs
  UINT8                      FnAltSettings[FN_MAX_INTERFACES];  // bit n: interface has alternate setting n
  DW_USB3_DMA_BUFFER         FnDmaBuffers[FN_DMA_BUFFERS];      // AllocateTransferBuffer: no cache maintenance per transfer
  UINT8                      FnAltSetting[FN_MAX_INTERFACES];   // current alternate setting
  BOOLEAN                    FnAttached;      // bus reset seen since start / detach
  BOOLEAN                    FnSuspended;
  EFI_USB_BUS_SPEED          FnSpeed;
  USB_DEVICE_REQUEST         Ep0Request;      // last setup handed to the client
  UINTN                      Ep0MsgSlot;      // ... its FnMsg entry
  BOOLEAN                    Ep0Delivered;    // ... taken by EventHandler
  BOOLEAN                    Ep0StatusReady;  // status stage requested while waiting for the client
  BOOLEAN                    Ep0ClientData;   // data stage is the client's (completion message)
  VOID                       *Ep0ClientBuffer;
  UINTN                      Ep0ClientLength;
  UINT32                     Ep0TrbLength;
} DW_USB3;

#define DW_USB3_SIGNATURE  SIGNATURE_32 ('D', 'W', 'C', '3')
#define DW_USB3_FROM_USBFN(a)  CR (a, DW_USB3, UsbFnIo, DW_USB3_SIGNATURE)
#define DW_USB3_FROM_STREAMS(a)  CR (a, DW_USB3, FnStreams, DW_USB3_SIGNATURE)

//
// DwUsb3Dxe.c
//
EFI_STATUS
DwUsb3CoreInit (
  IN DW_USB3       *Dwc,
  IN DW_USB3_ROLE  Role
  );

/**
  Run the device role again from a core soft reset (as a role switch
  does); connects if a client started the gadget. TPL_CALLBACK, with
  Dwc->InPoll set.
**/
EFI_STATUS
DwUsb3RestartDevice (
  IN DW_USB3  *Dwc
  );

//
// DwUsb3Gadget.c: controller primitives, shared with DwUsb3UsbFn.c
//
EFI_STATUS
EpCommand (
  IN  DW_USB3  *Dwc,
  IN  UINTN    Ep,
  IN  UINT32   Command,
  IN  UINT32   Par0,
  IN  UINT32   Par1,
  IN  UINT32   Par2,
  OUT UINT32   *Result OPTIONAL
  );

EFI_STATUS
StartTransfer (
  IN  DW_USB3               *Dwc,
  IN  UINTN                 Ep,
  IN  EFI_PHYSICAL_ADDRESS  Trb,
  OUT UINT32                *Resource OPTIONAL
  );

EFI_STATUS
StartStreamTransfer (
  IN  DW_USB3               *Dwc,
  IN  UINTN                 Ep,
  IN  EFI_PHYSICAL_ADDRESS  Trb,
  IN  UINT16                StreamId,
  OUT UINT32                *Resource OPTIONAL
  );

BOOLEAN
SuperSpeed (
  IN DW_USB3  *Dwc
  );

VOID
EndTransfer (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Resource
  );

VOID *
AllocateDma (
  IN  UINTN                 Size,
  OUT EFI_PHYSICAL_ADDRESS  *Device
  );

VOID
FillTrb (
  OUT DWC3_TRB              *Trb,
  IN  EFI_PHYSICAL_ADDRESS  Buffer,
  IN  UINT32                Length,
  IN  UINT32                Ctrl
  );

EFI_STATUS
ConfigureEndpoint (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Type,
  IN UINT32   MaxPacket,
  IN UINT32   Action,
  IN BOOLEAN  Streams
  );

VOID
Ep0StartTrb (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Length,
  IN UINT32   TrbControl
  );

VOID
Ep0Stall (
  IN DW_USB3  *Dwc
  );

//
// DwUsb3Gadget.c
//
EFI_STATUS
DwUsb3GadgetInit (
  IN DW_USB3  *Dwc
  );

EFI_STATUS
DwUsb3GadgetStart (
  IN DW_USB3  *Dwc
  );

VOID
DwUsb3GadgetStop (
  IN DW_USB3  *Dwc
  );

/**
  Drain the event buffer (EP0, bus events; OUT / IN completions are only
  noted). Any TPL up to TPL_NOTIFY.
**/
VOID
DwUsb3GadgetDrain (
  IN DW_USB3  *Dwc
  );

/**
  Drain, then hand OUT data and IN completions to the client. TPL_CALLBACK
  at most (the client callbacks expect it).
**/
VOID
DwUsb3GadgetPoll (
  IN DW_USB3  *Dwc
  );

extern DW_USB3              *mDwUsb3Gadget;
extern USB_DEVICE_PROTOCOL  mDwUsb3UsbDevice;

//
// DwUsb3UsbFn.c: EFI_USBFN_IO_PROTOCOL. The hooks run from the event drain
// (TPL_NOTIFY) unless noted.
//

/**
  Install EFI_USBFN_IO_PROTOCOL for a peripheral-capable controller, on
  *Handle (a new handle when NULL).
**/
EFI_STATUS
DwUsb3FnInstall (
  IN     DW_USB3     *Dwc,
  IN OUT EFI_HANDLE  *Handle
  );

/**
  @retval TRUE  The setup packet goes to the client (EP0 now waits for it).
**/
BOOLEAN
DwUsb3FnForwardSetup (
  IN DW_USB3             *Dwc,
  IN USB_DEVICE_REQUEST  *Request
  );

EFI_STATUS
DwUsb3FnConfigure (
  IN DW_USB3  *Dwc
  );

VOID
DwUsb3FnUnconfigure (
  IN DW_USB3  *Dwc
  );

/**
  SET_FEATURE / CLEAR_FEATURE (ENDPOINT_HALT) from the host.
**/
VOID
DwUsb3FnHostHalt (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN BOOLEAN  Halt
  );

BOOLEAN
DwUsb3FnHalted (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep
  );

/**
  GET_INTERFACE: the current alternate setting of Interface to Buffer[0].

  @return 1, or -1 to stall (no such interface, not configured).
**/
INTN
DwUsb3FnGetInterface (
  IN  DW_USB3  *Dwc,
  IN  UINT16   Interface,
  OUT UINT8    *Buffer
  );

/**
  The client's EP0 data stage completed; Remaining = TRB BUFSIZ left.
**/
VOID
DwUsb3FnEp0DataDone (
  IN DW_USB3  *Dwc,
  IN UINT32   Remaining
  );

VOID
DwUsb3FnEpEvent (
  IN DW_USB3  *Dwc,
  IN UINTN    Ep,
  IN UINT32   Event
  );

VOID
DwUsb3FnBusEvent (
  IN DW_USB3  *Dwc,
  IN UINT32   Event
  );

/**
  The device role stops (role switch, restart): transfers aborted, detach
  reported.
**/
VOID
DwUsb3FnDetach (
  IN DW_USB3  *Dwc
  );

#endif // DW_USB3_DXE_H_
