/** @file
  USB storage device on EFI_USBFN_IO_PROTOCOL: private data. Alternate
  setting 0 is Bulk-Only Transport, 1 is UAS; both share the SCSI layer
  (Scsi.c).

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef USB_STORAGE_DEVICE_DXE_H_
#define USB_STORAGE_DEVICE_DXE_H_

#include <Uefi.h>
#include <IndustryStandard/Scsi.h>
#include <IndustryStandard/Usb.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/BlockIo2.h>
#include <Protocol/DevicePath.h>
#include <Protocol/ScsiPassThruExt.h>
#include <Protocol/UsbFnIoStreams.h>
#include <Protocol/UsbStorageDevice.h>

//
// Pipes: the data pipes are shared by both settings.
//
typedef enum {
  PipeDataIn,                                     // 0x81: BOT bulk IN, UAS data-in
  PipeDataOut,                                    // 0x01: BOT bulk OUT, UAS data-out
  PipeStatus,                                     // 0x82: UAS status
  PipeCommand,                                    // 0x02: UAS command
  PipeCount
} STORAGE_PIPE;

// Device identity: the Linux gadget mass-storage IDs (NetChip "File-backed
// Storage Gadget"); string descriptors 1 and 2, also the INQUIRY vendor (8)
// and product (16) fields truncated to ASCII.
#define STORAGE_VENDOR_ID       0x0525
#define STORAGE_PRODUCT_ID      0xA4A5
#define STORAGE_MANUFACTURER    L"EDK II"
#define STORAGE_PRODUCT         L"USB Storage Device"
// Size of each of the two data buffers: one bulk transfer and one BlockIo
// call each; reads and writes alternate between them.
#define STORAGE_BUFFER_SIZE     SIZE_1MB

#define STORAGE_DATA_EP         1
#define STORAGE_UAS_EP          2
#define STORAGE_ALT_BOT         0
#define STORAGE_ALT_UAS         1

//
// Bulk-Only Transport
//
#define BOT_CBW_SIGNATURE       0x43425355                // "USBC"
#define BOT_CSW_SIGNATURE       0x53425355                // "USBS"
#define BOT_CBW_LENGTH          31
#define BOT_CSW_LENGTH          13
#define BOT_CBW_FLAG_IN         BIT7
#define BOT_CSW_PASSED          0
#define BOT_CSW_FAILED          1
#define BOT_CSW_PHASE_ERROR     2
#define BOT_REQ_GET_MAX_LUN     0xFE
#define BOT_REQ_RESET           0xFF

//
// USB Attached SCSI
//
#define UAS_DESC_PIPE_USAGE     0x24
#define UAS_PIPE_ID_COMMAND     1
#define UAS_PIPE_ID_STATUS      2
#define UAS_PIPE_ID_DATA_IN     3
#define UAS_PIPE_ID_DATA_OUT    4

#define UAS_IU_COMMAND          0x01
#define UAS_IU_SENSE            0x03
#define UAS_IU_RESPONSE         0x04
#define UAS_IU_TASK_MANAGEMENT  0x05
#define UAS_IU_READ_READY       0x06
#define UAS_IU_WRITE_READY      0x07

#define UAS_TMF_ABORT_TASK      0x01
#define UAS_TMF_ABORT_TASK_SET  0x02
#define UAS_TMF_CLEAR_TASK_SET  0x04
#define UAS_TMF_LU_RESET        0x08
#define UAS_TMF_IT_NEXUS_RESET  0x10
#define UAS_TMF_QUERY_TASK      0x80
#define UAS_TMF_QUERY_TASK_SET  0x81
#define UAS_TMF_QUERY_ASYNC     0x82

#define UAS_RC_TMF_COMPLETE     0x00
#define UAS_RC_INVALID_IU       0x02
#define UAS_RC_TMF_NOT_SUPPORTED  0x04
#define UAS_RC_INCORRECT_LUN    0x09

//
// Buffers, timeouts
//
#define STORAGE_COMMAND_BUFFER  512                       // CBW / command IU: a whole high speed packet
#define STORAGE_STATUS_BUFFER   512                       // CSW / status pipe IUs
#define STORAGE_SMALL_BUFFER    SIZE_4KB                  // command responses
#define STORAGE_TIMEOUT         100000000                 // 10 s (100 ns units), per transfer
#define STORAGE_SERIAL_MAX      32
#define STORAGE_SENSE_LENGTH    18

//
// SCSI codes not in IndustryStandard/Scsi.h
//
#define SCSI_OP_PREVENT_ALLOW   0x1E
#define SCSI_OP_READ_FORMAT_CAP 0x23
#define SCSI_OP_SYNC_CACHE16    0x91
#define SCSI_OP_REPORT_LUNS     0xA0
#define SCSI_SA_READ_CAPACITY16 0x10
#define SCSI_ASC_WRITE_ERROR    0x0C
#define SCSI_ASC_READ_ERROR     0x11
#define SCSI_ASC_LUN_NOT_SUPPORTED  0x25
#define SCSI_STATUS_GOOD        0x00
#define SCSI_STATUS_CHECK       0x02

#pragma pack (1)
typedef struct {
  UINT32    Signature;
  UINT32    Tag;
  UINT32    DataTransferLength;
  UINT8     Flags;
  UINT8     Lun;
  UINT8     CbLength;
  UINT8     Cb[16];
} BOT_CBW;

typedef struct {
  UINT32    Signature;
  UINT32    Tag;
  UINT32    DataResidue;
  UINT8     Status;
} BOT_CSW;

typedef struct {
  UINT8     IuId;
  UINT8     Reserved1;
  UINT16    Tag;                                  // big endian
  UINT8     Attribute;                            // task attribute, priority
  UINT8     Reserved5;
  UINT8     AddCdbLength;                         // bits 7:2, dwords
  UINT8     Reserved7;
  UINT8     Lun[8];
  UINT8     Cdb[16];
} UAS_COMMAND_IU;

typedef struct {
  UINT8     IuId;
  UINT8     Reserved1;
  UINT16    Tag;
  UINT8     Function;
  UINT8     Reserved5;
  UINT16    TaskTag;
  UINT8     Lun[8];
} UAS_TASK_MANAGEMENT_IU;

typedef struct {
  UINT8     IuId;
  UINT8     Reserved1;
  UINT16    Tag;
  UINT16    StatusQualifier;
  UINT8     Status;
  UINT8     Reserved7[7];
  UINT16    Length;                               // sense data that follows
} UAS_SENSE_IU;

typedef struct {
  UINT8     IuId;
  UINT8     Reserved1;
  UINT16    Tag;
  UINT8     Info[3];
  UINT8     ResponseCode;
} UAS_RESPONSE_IU;

typedef struct {
  UINT8     Length;
  UINT8     DescriptorType;                       // UAS_DESC_PIPE_USAGE
  UINT8     PipeId;
  UINT8     Reserved;
} UAS_PIPE_USAGE_DESCRIPTOR;

//
// Endpoint descriptor with its class-specific descriptor: given to
// UsbFnIo with Length = 11 (see the controller drivers' convention).
//
typedef struct {
  USB_ENDPOINT_DESCRIPTOR      Endpoint;
  UAS_PIPE_USAGE_DESCRIPTOR    PipeUsage;
} UAS_ENDPOINT_DESCRIPTORS;
#pragma pack ()

typedef struct {
  BOOLEAN                      Pending;           // given to the controller
  BOOLEAN                      Done;              // completion not consumed yet
  EFI_USBFN_TRANSFER_STATUS    Status;
  UINTN                        Bytes;
} STORAGE_XFER;

//
// What a data buffer holds from the medium (read ahead): Length bytes from Lba.
//
typedef struct {
  BOOLEAN    Valid;
  BOOLEAN    Pending;                            // BlockIo2 read in progress (AheadToken)
  UINT64     Lba;
  UINTN      Length;
} STORAGE_WINDOW;

//
// A SCSI command as the transports hand it to Scsi.c, and its outcome.
//
typedef struct {
  UINT8      Cdb[16];
  UINT64     Lun;                                 // index in Dev->Luns; >= LunCount: no such LUN
  //
  // StorageResultDone
  //
  UINT8      Status;                              // SCSI_STATUS_*
  UINT64     Transferred;                         // bytes of the data phase
  BOOLEAN    DataBegun;                           // the transport accepted the data phase
  BOOLEAN    PhaseError;                          // BOT: the host's expectation could not be met
} STORAGE_COMMAND;

typedef enum {
  StorageResultPassed,                            // Small / DataLength: data for the host, if any
  StorageResultFailed,                            // sense set, no data
  StorageResultDone,                              // data phase done, Command->Status etc. set
  StorageResultAbandoned                          // bus / transport reset meanwhile: no status
} STORAGE_RESULT;

//
// A logical unit: a medium (BlockIo), possibly with the SCSI unit behind
// it, or a SCSI unit reached through pass-through only (BlockIo NULL:
// e.g. a UFS well-known LUN).
//
typedef struct {
  EFI_HANDLE                         MediaHandle;   // BlockIo opened BY_DRIVER | EXCLUSIVE on it; NULL if none
  EFI_BLOCK_IO_PROTOCOL              *BlockIo;
  EFI_BLOCK_IO2_PROTOCOL             *BlockIo2;
  EFI_EXT_SCSI_PASS_THRU_PROTOCOL    *PassThru;     // the SCSI unit, NULL if none / not passed through
  UINT8                              PassThruTarget[TARGET_MAX_BYTES];
  UINT64                             PassThruLun;
  BOOLEAN                            FullPassThru;  // all but READ / WRITE (BlockIo) and what must agree with the device go to the unit
  BOOLEAN                            ReadOnly;
  BOOLEAN                            Ejected;
  UINT32                             BlockSize;     // pass-through only units: from READ CAPACITY, 0 if none
  UINT8                              SenseKey;      // saved while another LUN is selected
  UINT8                              Asc;
  UINT8                              Ascq;
} STORAGE_LUN;

typedef struct {
  UINT32                          Signature;
  USB_STORAGE_DEVICE_PROTOCOL     Protocol;
  BOOLEAN                         Started;
  EFI_HANDLE                      ImageHandle;    // agent for the media's BlockIo
  EFI_USBFN_IO_PROTOCOL           *UsbFn;
  USBFN_IO_STREAMS_PROTOCOL       *Streams;       // of UsbFn, NULL if the controller has none
  UINT16                          StreamCount;    // UAS with streams (SuperSpeed): stream IDs 1..StreamCount, else 0
  STORAGE_LUN                     Luns[USB_STORAGE_DEVICE_MAX_LUNS];
  UINTN                           LunCount;
  UINTN                           CurrentLun;     // the fields below up to Ascq are its working copy (SelectLun)
  EFI_HANDLE                      MediaHandle;
  UINT64                          MediaTicks;     // performance counter ticks in BlockIo reads / writes
  UINT64                          UsbTicks;       // ticks waiting for USB transfers
  UINT64                          MediaCalls;
  UINT64                          UsbWaits;
  STORAGE_WINDOW                  Window[2];      // of Data[n]
  UINT64                          PrefetchHits;
  EFI_BLOCK_IO_PROTOCOL           *BlockIo;       // opened BY_DRIVER | EXCLUSIVE on MediaHandle, NULL: pass-through only unit
  EFI_BLOCK_IO2_PROTOCOL          *BlockIo2;      // of MediaHandle, NULL if none: read-ahead in the background
  EFI_BLOCK_IO2_TOKEN             AheadToken;
  EFI_EXT_SCSI_PASS_THRU_PROTOCOL *PassThru;      // the unit behind the medium, if passed through
  UINT8                           PassThruTarget[TARGET_MAX_BYTES];
  UINT64                          PassThruLun;
  BOOLEAN                         FullPassThru;
  UINT32                          UnitBlockSize;  // pass-through only unit
  BOOLEAN                         ReadOnly;
  BOOLEAN                         UasOffered;
  CHAR16                          Serial[STORAGE_SERIAL_MAX + 1];
  EFI_EVENT                       Timer;

  UINT8                           *Command;       // transfer buffers
  UINT8                           *StatusIu;
  UINT8                           *Small;
  UINT8                           *Data[2];
  UINTN                           DataSize;       // per buffer, whole blocks
  UINT8                           Ep0[256];       // control responses (copied by the controller driver)

  USB_STORAGE_TRANSPORT           Transport;      // alternate setting the host selected
  STORAGE_XFER                    Xfer[PipeCount];
  BOOLEAN                         CommandArmed;   // the receive on the command pipe is for a command
  UINT32                          ResetCount;     // bumped by every reset / abort / setting change
  BOOLEAN                         ResetRecovery;  // BOT: invalid CBW, wait for a BOT reset
  UINT8                           SenseKey;
  UINT8                           Asc;
  UINT8                           Ascq;
  BOT_CBW                         Cbw;            // BOT: the command being run
  UINT16                          UasTag;         // UAS: the command being run (big endian)
  BOOLEAN                         EarlyReady;     // UAS: READ READY already sent for EarlyTag
  UINT16                          EarlyTag;
  UINT32                          EarlyResetCount;
  BOOLEAN                         ReadyNext;      // UAS: StorageWait calls UasReadyNext once the next IU is in
  USB_STORAGE_DEVICE_STATUS       Status;

  USB_DEVICE_DESCRIPTOR           DeviceDescriptor;
  USB_CONFIG_DESCRIPTOR           ConfigDescriptor;
  USB_INTERFACE_DESCRIPTOR        BotInterface;
  USB_INTERFACE_DESCRIPTOR        UasInterface;
  USB_ENDPOINT_DESCRIPTOR         BotEndpoints[2];
  UAS_ENDPOINT_DESCRIPTORS        UasEndpoints[4];
  EFI_USB_ENDPOINT_DESCRIPTOR     *BotEndpointTable[2];
  EFI_USB_ENDPOINT_DESCRIPTOR     *UasEndpointTable[4];
  EFI_USB_INTERFACE_INFO          InterfaceInfo[2];
  EFI_USB_INTERFACE_INFO          *InterfaceTable[2];
  EFI_USB_CONFIG_INFO             ConfigInfo;
  EFI_USB_CONFIG_INFO             *ConfigTable[1];
  EFI_USB_DEVICE_INFO             DeviceInfo;
} USB_STORAGE_DEVICE;

#define USB_STORAGE_DEVICE_SIGNATURE  SIGNATURE_32 ('U', 'S', 'T', 'D')
#define USB_STORAGE_DEVICE_FROM_THIS(a)  CR (a, USB_STORAGE_DEVICE, Protocol, USB_STORAGE_DEVICE_SIGNATURE)

//
// UsbStorageDeviceDxe.c: pipes
//
EFI_STATUS
StorageSubmit (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_PIPE        Pipe,
  IN VOID                *Buffer,
  IN UINTN               Length
  );

/**
  Wait for the transfer on Pipe; USB events are served meanwhile.

  @retval EFI_SUCCESS   Completed, *Bytes moved.
  @retval EFI_ABORTED   Reset / abort / timeout: give up the command, no status.
**/
EFI_STATUS
StorageWait (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  STORAGE_PIPE        Pipe,
  IN  UINT32              ResetCount,
  OUT UINTN               *Bytes OPTIONAL
  );

/**
  Submit, then wait.
**/
EFI_STATUS
StorageSend (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  STORAGE_PIPE        Pipe,
  IN  VOID                *Buffer,
  IN  UINTN               Length,
  IN  UINT32              ResetCount
  );

VOID
StorageStall (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_PIPE        Pipe
  );

VOID
StorageAbort (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_PIPE        Pipe
  );

/**
  Give up whatever is in progress.
**/
VOID
StorageAbandon (
  IN USB_STORAGE_DEVICE  *Dev
  );

//
// Scsi.c: transport neutral
//

/**
  Make Luns[Index] the current LUN: its BlockIo, pass-through and sense
  in the working fields (the previous LUN's sense is saved, the
  read-ahead dropped).
**/
VOID
SelectLun (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Index
  );

VOID
ScsiSetSense (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINT8               Key,
  IN UINT8               Asc,
  IN UINT8               Ascq
  );

/**
  Fixed format sense data of the current sense (STORAGE_SENSE_LENGTH bytes).
**/
VOID
ScsiGetSense (
  IN  USB_STORAGE_DEVICE  *Dev,
  OUT UINT8               *Buffer
  );

/**
  Run Command. Small responses go to Dev->Small; READ / WRITE run their
  data phase through TransportDataBegin and the data pipes.
**/
STORAGE_RESULT
ScsiCommand (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  STORAGE_COMMAND     *Command,
  OUT UINTN               *DataLength
  );

//
// Bot.c, Uas.c
//

/**
  The data phase of a READ / WRITE is about to start: Total bytes, in the
  device-to-host direction if DataIn.

  @retval EFI_SUCCESS    Go ahead.
  @retval EFI_ABORTED    Reset meanwhile: no status.
  @retval EFI_PROTOCOL_ERROR  The host does not expect that (BOT phase
                         error, the pipes are stalled as needed).
**/
EFI_STATUS
TransportDataBegin (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN BOOLEAN             DataIn,
  IN UINT64              Total
  );

/**
  Queue the receive of the next CBW / command IU (behind any stall).
**/
VOID
BotArm (
  IN USB_STORAGE_DEVICE  *Dev
  );

VOID
BotCommand (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Bytes
  );

EFI_STATUS
BotDataBegin (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN BOOLEAN             DataIn,
  IN UINT64              Total
  );

VOID
UasArm (
  IN USB_STORAGE_DEVICE  *Dev
  );

VOID
UasCommand (
  IN USB_STORAGE_DEVICE  *Dev,
  IN UINTN               Bytes
  );

EFI_STATUS
UasDataBegin (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN BOOLEAN             DataIn,
  IN UINT64              Total
  );

/**
  Forget what the data buffers hold (writes, pass-through commands that
  may change the medium, aborted READs).
**/
VOID
PrefetchDrop (
  IN USB_STORAGE_DEVICE  *Dev
  );

/**
  @retval TRUE  Data[*Index] + *Offset holds Length bytes from Lba.
**/
BOOLEAN
PrefetchFind (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  UINT64              Lba,
  IN  UINTN               Length,
  OUT UINTN               *Index,
  OUT UINTN               *Offset
  );

/**
  While the data of a READ goes, announce the data of the next command
  if it is already here and is a READ the read-ahead buffer holds.
**/
VOID
UasReadyNext (
  IN USB_STORAGE_DEVICE  *Dev
  );

/**
  Start the data phase of Command through the transport.

  @retval StorageResultPassed     Go ahead (Command->DataBegun is set).
  @retval StorageResultDone       Refused (phase error): finish the command.
  @retval StorageResultAbandoned  Reset / transfer failure.
**/
STORAGE_RESULT
ScsiDataBegin (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN BOOLEAN             DataIn,
  IN UINT64              Total
  );

//
// PassThru.c
//

/**
  The SCSI unit behind Lun's medium (its controller's
  EFI_EXT_SCSI_PASS_THRU_PROTOCOL, target, LUN), if any.
**/
VOID
PassThruOpen (
  IN STORAGE_LUN  *Lun
  );

/**
  Block size of a pass-through only unit (READ CAPACITY (10)), 0 if it
  has none (e.g. UFS REPORT LUNS / UFS Device / RPMB well-known LUNs).
**/
UINT32
PassThruBlockSize (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_LUN         *Lun
  );

BOOLEAN
PassThruAccepts (
  IN  USB_STORAGE_DEVICE  *Dev,
  IN  CONST UINT8         *Cdb,
  OUT UINT8               *Direction,
  OUT UINT32              *Length
  );

/**
  @retval TRUE  Cdb is a command known to change the unit.
**/
BOOLEAN
PassThruModifies (
  IN CONST UINT8  *Cdb
  );

STORAGE_RESULT
PassThruCommand (
  IN USB_STORAGE_DEVICE  *Dev,
  IN STORAGE_COMMAND     *Command,
  IN UINT8               Direction,
  IN UINT32              Length
  );

#endif // USB_STORAGE_DEVICE_DXE_H_
