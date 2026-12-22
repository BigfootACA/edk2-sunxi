/** @file
  "USB Storage Device": HII identifiers shared by the VFR and the code.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#ifndef USB_STORAGE_DEVICE_APP_HII_H_
#define USB_STORAGE_DEVICE_APP_HII_H_

#define USB_STORAGE_APP_FORMSET_GUID \
  { 0xddf5f4c6, 0xcc6d, 0x421e, { 0xae, 0x29, 0x94, 0x6c, 0x6e, 0xd2, 0x88, 0x0f } }

#define FORM_MAIN           1                     // controller, medium, options, start
#define FORM_SERVE          2                     // serving: status, stop

#define LABEL_MAIN_START    0x1000
#define LABEL_MAIN_END      0x1001
#define LABEL_SERVE_START   0x2000
#define LABEL_SERVE_END     0x2001

//
// Questions: no storage, values kept by the application (Callback).
//
#define QID_CONTROLLER      0x0100
#define QID_READ_ONLY       0x0102
#define QID_UAS             0x0103
#define QID_PASS_THRU       0x0104
#define QID_START           0x0105
#define QID_STOP            0x0200
#define QID_MEDIUM_BASE     0x0300                // + medium index: its check box
#define QID_WHOLE_BASE      0x0400                // + SCSI controller index: whole device check box

#endif // USB_STORAGE_DEVICE_APP_HII_H_
