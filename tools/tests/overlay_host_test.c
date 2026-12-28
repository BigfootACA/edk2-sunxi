/** @file
  Host unit tests for FdtOverlayLib (atomic overlay apply & rollback) and
  FdtOverlayLogic (pattern match, string-list intersection, exclusive-resource
  conflict tracking, and TWI CCR calculation).

  Compiled against host libfdt (-lfdt) with -fsanitize=address,undefined by
  tools/tests/test_overlays.py.

  Copyright (c) 2026, edk2-sunxi contributors. All rights reserved.<BR>
  SPDX-License-Identifier: GPL-2.0-or-later
**/

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/FdtLib.h>
#include <Library/FdtOverlayLib.h>
#include <Library/MemoryAllocationLib.h>

#include "FdtOverlayProbe.h"

static void *
read_file_alloc (
  const char  *path,
  size_t      *size_out
  )
{
  FILE    *fp;
  long    len;
  void    *buf;
  size_t  nread;

  fp = fopen (path, "rb");
  assert (fp != NULL);
  assert (fseek (fp, 0, SEEK_END) == 0);
  len = ftell (fp);
  assert (len > 0);
  rewind (fp);
  buf = malloc ((size_t)len);
  assert (buf != NULL);
  nread = fread (buf, 1, (size_t)len, fp);
  assert (nread == (size_t)len);
  fclose (fp);
  *size_out = (size_t)len;
  return buf;
}

static void
test_string_lists (
  void
  )
{
  static const char  list_a[] = "radxa,cubie-a7a\0radxa,cubie-a7z\0";
  static const char  list_b[] = "radxa,cubie-a7z\0allwinner,sun60i-a733\0";
  static const char  list_c[] = "radxa,cm-a7\0allwinner,sun60i-a733\0";
  static const char  unterm[] = { 'r', 'a', 'd', 'x', 'a', ',', 'c', 'm' };

  assert (OverlayStringListsIntersect (list_a, sizeof (list_a) - 1, list_b, sizeof (list_b) - 1));
  assert (!OverlayStringListsIntersect (list_a, sizeof (list_a) - 1, list_c, sizeof (list_c) - 1));
  assert (!OverlayStringListsIntersect (NULL, 10, list_b, sizeof (list_b) - 1));
  assert (!OverlayStringListsIntersect (list_a, 0, list_b, sizeof (list_b) - 1));
  /* Unterminated buffer must not over-read under ASan. */
  assert (!OverlayStringListsIntersect (unterm, sizeof (unterm), list_c, sizeof (list_c) - 1));

  static const char  axp_ok[]   = "vendor,other\0x-powers,axp8191\0";
  static const char  axp_pek[]  = "x-powers,axp8191-pek\0";
  assert (OverlayStringListHasPrefix (axp_ok, sizeof (axp_ok) - 1, "x-powers,axp", "-pek"));
  assert (!OverlayStringListHasPrefix (axp_pek, sizeof (axp_pek) - 1, "x-powers,axp", "-pek"));
  assert (!OverlayStringListHasPrefix (unterm, sizeof (unterm), "radxa", NULL));
}

static void
test_i2c_pattern_matching (
  void
  )
{
  const UINT8  imx214[2]   = { 0x02, 0x14 };
  const UINT8  imx415[2]   = { 0x14, 0xF5 };
  const UINT8  imx415_p[2] = { 0x14, 0x05 };
  const UINT8  imx415_m[2] = { 0xFF, 0x0F };
  const UINT8  rpi_v1_p[2] = { 0xDE, 0xC3 };
  const UINT8  rpi_v1_a[1] = { 0xC3 };
  const UINT8  rpi_v1_b[1] = { 0x42 };
  const UINT8  rpi_v2_p[2] = { 0x01, 0x04 };
  const UINT8  rpi_v2_m[1] = { 0x0F };
  const UINT8  rpi_v2_7[1] = { 0x84 };
  const UINT8  rpi_v2_5[1] = { 0x09 };

  /* Empty match accepts any ACKed read. */
  assert (OverlayMatchI2cPattern (rpi_v1_b, 1, NULL, 0, NULL, 0));
  /* Exact 2-byte match. */
  assert (OverlayMatchI2cPattern (imx214, 2, imx214, 2, NULL, 0));
  assert (!OverlayMatchI2cPattern (imx214, 2, imx415_p, 2, NULL, 0));
  /* Masked 2-byte match (IMX415). */
  assert (OverlayMatchI2cPattern (imx415, 2, imx415_p, 2, imx415_m, 2));
  assert (!OverlayMatchI2cPattern (imx415, 2, imx415_p, 2, NULL, 0));
  /* Multi-pattern 1-byte match (RPi Display 1 ATTINY88 0xDE / 0xC3). */
  assert (OverlayMatchI2cPattern (rpi_v1_a, 1, rpi_v1_p, 2, NULL, 0));
  assert (!OverlayMatchI2cPattern (rpi_v1_b, 1, rpi_v1_p, 2, NULL, 0));
  /* Masked multi-pattern 1-byte match (RPi Display 2 7-inch 0x01 / 0x04). */
  assert (OverlayMatchI2cPattern (rpi_v2_7, 1, rpi_v2_p, 2, rpi_v2_m, 1));
  assert (!OverlayMatchI2cPattern (rpi_v2_5, 1, rpi_v2_p, 2, rpi_v2_m, 1));
  /* Misaligned pattern length or NULL data must fail safely. */
  assert (!OverlayMatchI2cPattern (imx214, 2, rpi_v2_m, 1, NULL, 0));
  assert (!OverlayMatchI2cPattern (NULL, 2, imx214, 2, NULL, 0));
}

static void
test_exclusive_conflicts (
  void
  )
{
  CONST CHAR8        *claimed[4];
  UINTN              count    = 0;
  CONST CHAR8        *conflict = NULL;
  static const char  cam1_ex[] = "vind0\0csi1\0PE8\0PE9\0";
  static const char  cam2_ex[] = "vind0\0csi0\0PE12\0PE13\0";
  static const char  dsi_ex[]  = "dlcd0\0dsi0\0";

  assert (!OverlayHasExclusiveConflict (claimed, count, cam1_ex, sizeof (cam1_ex) - 1, &conflict));
  assert (conflict == NULL);
  assert (OverlayRecordExclusiveTokens (claimed, &count, 4, cam1_ex, sizeof (cam1_ex) - 1));
  assert (count == 4);

  /* CAM2 conflicts on "vind0" even when slot differs. */
  assert (OverlayHasExclusiveConflict (claimed, count, cam2_ex, sizeof (cam2_ex) - 1, &conflict));
  assert (conflict != NULL && strcmp (conflict, "vind0") == 0);

  /* Unrelated DSI0 does not conflict. */
  assert (!OverlayHasExclusiveConflict (claimed, count, dsi_ex, sizeof (dsi_ex) - 1, &conflict));
  assert (conflict == NULL);

  /* Recording beyond capacity reports FALSE without buffer overflow. */
  assert (!OverlayRecordExclusiveTokens (claimed, &count, 4, dsi_ex, sizeof (dsi_ex) - 1));
  assert (count == 4);

  /* Deduplication does not consume extra slots. */
  assert (OverlayRecordExclusiveTokens (claimed, &count, 4, cam1_ex, sizeof (cam1_ex) - 1));
  assert (count == 4);
}

static void
test_twi_ccr (
  void
  )
{
  /* 24 MHz -> 100 kHz: M=11, N=1 -> 24e6 / (10 * 12 * 2) = 100000 Hz (0x59). */
  assert (OverlayCalcTwiCcr (24000000ULL, 100000U) == ((11U << 3) | 1U));
  /* 24 MHz -> 400 kHz: M=5, N=0 -> 24e6 / (10 * 6 * 1) = 400000 Hz (0x28). */
  assert (OverlayCalcTwiCcr (24000000ULL, 400000U) == ((5U << 3) | 0U));
  /* Unreachably low target rate falls back to slowest divider (M=15, N=7 = 0x7F). */
  assert (OverlayCalcTwiCcr (24000000ULL, 100U) == ((15U << 3) | 7U));
  /* Zero inputs fall back to defaults (24 MHz / 100 kHz). */
  assert (OverlayCalcTwiCcr (0, 0) == ((11U << 3) | 1U));
}

static void
test_overlay_apply_and_rollback (
  const char  *base_dtb_path,
  const char  *cam_dtbo_path,
  const char  *dsi_dtbo_path,
  const char  *bad_sym_dtbo_path
  )
{
  size_t      base_raw_len, cam_len, dsi_len, bad_len;
  void        *base_raw = read_file_alloc (base_dtb_path, &base_raw_len);
  void        *cam_dtbo = read_file_alloc (cam_dtbo_path, &cam_len);
  void        *dsi_dtbo = read_file_alloc (dsi_dtbo_path, &dsi_len);
  void        *bad_dtbo = read_file_alloc (bad_sym_dtbo_path, &bad_len);
  size_t      padded_size = base_raw_len + 256 * 1024;
  void        *fdt        = malloc (padded_size);
  void        *snapshot   = malloc (padded_size);
  void        *cam_orig   = malloc (cam_len);
  EFI_STATUS  st;

  assert (fdt != NULL && snapshot != NULL && cam_orig != NULL);
  memcpy (cam_orig, cam_dtbo, cam_len);

  assert (fdt_open_into (base_raw, fdt, (int)padded_size) == 0);
  memcpy (snapshot, fdt, padded_size);

  /* 1. Invalid / truncated input checks leave base FDT untouched. */
  assert (FdtOverlayApply (NULL, cam_dtbo, cam_len) == EFI_INVALID_PARAMETER);
  assert (FdtOverlayApply (fdt, NULL, cam_len) == EFI_INVALID_PARAMETER);
  assert (FdtOverlayApply (fdt, cam_dtbo, 16) == EFI_INVALID_PARAMETER);
  assert (FdtOverlayApply (fdt, cam_dtbo, cam_len - 4) == EFI_INVALID_PARAMETER);
  assert (memcmp (fdt, snapshot, padded_size) == 0);

  /* 2. Missing symbol failure MUST roll back atomically (base FDT intact). */
  st = FdtOverlayApply (fdt, bad_dtbo, bad_len);
  assert (st == EFI_NOT_FOUND);
  assert (fdt_check_header (fdt) == 0);
  assert (memcmp (fdt, snapshot, padded_size) == 0);

  /* 3. Out-of-space failure MUST roll back atomically (base FDT intact). */
  {
    size_t  tight_size = base_raw_len + 64;
    void    *tight_fdt  = malloc (tight_size);
    void    *tight_snap = malloc (tight_size);
    assert (tight_fdt != NULL && tight_snap != NULL);
    assert (fdt_open_into (base_raw, tight_fdt, (int)tight_size) == 0);
    memcpy (tight_snap, tight_fdt, tight_size);

    st = FdtOverlayApply (tight_fdt, dsi_dtbo, dsi_len);
    assert (st == EFI_OUT_OF_RESOURCES);
    assert (fdt_check_header (tight_fdt) == 0);
    assert (memcmp (tight_fdt, tight_snap, tight_size) == 0);
    free (tight_fdt);
    free (tight_snap);
  }

  /* 4. Valid sequential multi-overlay apply (camera + display). */
  st = FdtOverlayApply (fdt, cam_dtbo, cam_len);
  assert (st == EFI_SUCCESS);
  assert (fdt_check_header (fdt) == 0);
  /* Caller's DTBO buffer must not be modified. */
  assert (memcmp (cam_dtbo, cam_orig, cam_len) == 0);

  st = FdtOverlayApply (fdt, dsi_dtbo, dsi_len);
  assert (st == EFI_SUCCESS);
  assert (fdt_check_header (fdt) == 0);

  /* Verify /edk2-probe and /metadata were NOT leaked into the base FDT. */
  assert (fdt_path_offset (fdt, "/edk2-probe") < 0);
  assert (fdt_path_offset (fdt, "/metadata") < 0);

  /* Verify both overlaid devices exist and are enabled, with valid phandles. */
  {
    int          sym_off = fdt_path_offset (fdt, "/__symbols__");
    const char   *twi3_path;
    const char   *panel_path;
    int          twi3_off, panel_off, bl_off;
    const void   *status_prop;
    const fdt32_t *bl_ph;
    int          len = 0;

    assert (sym_off >= 0);
    twi3_path = OverlayGetPropString (fdt, sym_off, "twi3");
    assert (twi3_path != NULL);
    twi3_off = fdt_path_offset (fdt, twi3_path);
    assert (twi3_off >= 0);
    status_prop = OverlayGetPropString (fdt, twi3_off, "status");
    assert (status_prop != NULL && strcmp (status_prop, "okay") == 0);

    panel_path = OverlayGetPropString (fdt, sym_off, "dsi_panel");
    assert (panel_path != NULL);
    panel_off = fdt_path_offset (fdt, panel_path);
    assert (panel_off >= 0);
    bl_ph = fdt_getprop (fdt, panel_off, "backlight", &len);
    assert (bl_ph != NULL && len == 4);
    bl_off = fdt_node_offset_by_phandle (fdt, fdt32_to_cpu (*bl_ph));
    assert (bl_off >= 0);
  }

  /* 5. A failing overlay AFTER valid overlays still preserves prior overlays. */
  memcpy (snapshot, fdt, padded_size);
  st = FdtOverlayApply (fdt, bad_dtbo, bad_len);
  assert (st == EFI_NOT_FOUND);
  assert (fdt_check_header (fdt) == 0);
  assert (memcmp (fdt, snapshot, padded_size) == 0);

  free (cam_orig);
  free (snapshot);
  free (fdt);
  free (bad_dtbo);
  free (dsi_dtbo);
  free (cam_dtbo);
  free (base_raw);
}

int
main (
  int   argc,
  char  **argv
  )
{
  assert (argc == 5);
  test_string_lists ();
  test_i2c_pattern_matching ();
  test_exclusive_conflicts ();
  test_twi_ccr ();
  test_overlay_apply_and_rollback (argv[1], argv[2], argv[3], argv[4]);
  printf ("overlay_host_test: all assertions passed\n");
  return 0;
}
