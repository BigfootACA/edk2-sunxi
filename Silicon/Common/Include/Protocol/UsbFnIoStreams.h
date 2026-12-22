/** @file
  USB function I/O bulk streams, an extension of EFI_USBFN_IO_PROTOCOL on
  the same handle. A SuperSpeed bulk endpoint uses streams when its
  companion descriptor announces them and its alternate setting is
  current; completions come through EventHandler as usual.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef USBFN_IO_STREAMS_H_
#define USBFN_IO_STREAMS_H_

#include <Protocol/UsbFunctionIo.h>

#define USBFN_IO_STREAMS_PROTOCOL_GUID \
  { 0xe8d68d6a, 0xc319, 0x4a9e, { 0xbc, 0xac, 0x6e, 0x18, 0x25, 0x0e, 0xac, 0x7b } }

#define USBFN_IO_STREAMS_PROTOCOL_REVISION  0x00010000

typedef struct _USBFN_IO_STREAMS_PROTOCOL USBFN_IO_STREAMS_PROTOCOL;

/**
  Streams of an endpoint as configured now.

  @param[in]  This           Protocol instance.
  @param[in]  EndpointIndex  Endpoint number (1-15).
  @param[in]  Direction      EfiUsbEndpointDirectionDeviceTx / DeviceRx.
  @param[out] Streams        Highest usable stream ID (streams 1..Streams),
                             0 when the endpoint does not use streams.

  @retval EFI_SUCCESS            Streams is valid.
  @retval EFI_INVALID_PARAMETER  Bad endpoint.
**/
typedef
EFI_STATUS
(EFIAPI *USBFN_IO_STREAMS_GET)(
  IN  USBFN_IO_STREAMS_PROTOCOL     *This,
  IN  UINT8                         EndpointIndex,
  IN  EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  OUT UINT16                        *Streams
  );

/**
  EFI_USBFN_IO_PROTOCOL.Transfer on one stream of a bulk endpoint that
  uses streams (one transfer per endpoint at a time, as there).

  @param[in]      StreamId  1..Streams (see GetStreams).

  @retval EFI_INVALID_PARAMETER  The endpoint does not use streams, or a
                                 bad stream ID.
  @retval others                 As EFI_USBFN_IO_PROTOCOL.Transfer.
**/
typedef
EFI_STATUS
(EFIAPI *USBFN_IO_STREAMS_TRANSFER)(
  IN     USBFN_IO_STREAMS_PROTOCOL     *This,
  IN     UINT8                         EndpointIndex,
  IN     EFI_USBFN_ENDPOINT_DIRECTION  Direction,
  IN     UINT16                        StreamId,
  IN OUT UINTN                         *BufferSize,
  IN OUT VOID                          *Buffer
  );

struct _USBFN_IO_STREAMS_PROTOCOL {
  UINT32                        Revision;
  EFI_USBFN_IO_PROTOCOL         *UsbFnIo;      // the protocol extended
  USBFN_IO_STREAMS_GET          GetStreams;
  USBFN_IO_STREAMS_TRANSFER     Transfer;
};

extern EFI_GUID  gUsbFnIoStreamsProtocolGuid;

#endif // USBFN_IO_STREAMS_H_
