/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Host test for OpteeSuppFs (OPTEE_RPC_CMD_FS on OpteeRawFs):
 *   cc -std=c11 -Wall -Wextra -Werror OpteeRawFs.c OpteeSuppFs.c TestOpteeSuppFs.c -o t && ./t
 */
#include "OpteeSuppFs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLOCKS 64u
static uint8_t disk[BLOCKS * RAWFS_BLOCK];

static int fail_io;
static int rd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; if (fail_io) return -1; memcpy(b, disk + (size_t)lba * RAWFS_BLOCK, (size_t)n * RAWFS_BLOCK); return 0; }
static int wr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; if (fail_io) return -1; memcpy(disk + (size_t)lba * RAWFS_BLOCK, b, (size_t)n * RAWFS_BLOCK); return 0; }

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static SUPP_FS s;

static uint32_t fs_name(uint32_t op, const char *n, uint64_t *fd)
{
  char buf[64];
  SUPP_PARAM p[3] = { { SUPP_ATTR_VALUE_INPUT, op, 0, 0, NULL, 0 },
                      { SUPP_ATTR_MEM_INPUT, 0, 0, 0, buf, strlen(n) + 1 },
                      { SUPP_ATTR_VALUE_OUTPUT, 0, 0, 0, NULL, 0 } };
  strcpy(buf, n);
  uint32_t r = supp_fs_handle(&s, p, op == 6 ? 2 : 3);
  if (fd) *fd = p[2].a;
  return r;
}

static uint32_t fs_io(uint32_t op, uint64_t fd, uint64_t off, void *buf, uint64_t *len)
{
  SUPP_PARAM p[2] = { { SUPP_ATTR_VALUE_INPUT, op, fd, off, NULL, 0 },
                      { op == 3 ? SUPP_ATTR_MEM_OUTPUT : SUPP_ATTR_MEM_INPUT, 0, 0, 0, buf, *len } };
  uint32_t r = supp_fs_handle(&s, p, 2);
  *len = p[1].size;
  return r;
}

int main(void)
{
  static RAWFS fs;
  const RAWFS_DEV dev = { NULL, rd, wr };
  CHECK(rawfs_mount(&fs, &dev, BLOCKS, 1) == RAWFS_OK);
  s.fs = &fs;

  uint64_t fd = 0, len;
  CHECK(fs_name(0, "/dirf.db", &fd) == SUPP_TEE_ERROR_ITEM_NOT_FOUND);   /* open missing */
  CHECK(fs_name(1, "/dirf.db", &fd) == SUPP_TEE_SUCCESS);               /* create */
  uint8_t data[9000], back[9000];
  for (size_t i = 0; i < sizeof(data); i++) data[i] = (uint8_t)(i * 7u);
  len = sizeof(data);
  CHECK(fs_io(4, fd, 100, data, &len) == SUPP_TEE_SUCCESS);             /* write at 100 */
  len = sizeof(back);
  CHECK(fs_io(3, fd, 200, back, &len) == SUPP_TEE_SUCCESS && len == sizeof(data) - 100);  /* short read at EOF */
  CHECK(memcmp(back, data + 100, (size_t)len) == 0);
  len = 16;
  CHECK(fs_io(3, fd, 1u << 20, back, &len) == SUPP_TEE_SUCCESS && len == 0);   /* past EOF */
  SUPP_PARAM t[1] = { { SUPP_ATTR_VALUE_INPUT, 5, fd, 50, NULL, 0 } };  /* truncate to 50 */
  CHECK(supp_fs_handle(&s, t, 1) == SUPP_TEE_SUCCESS);
  len = sizeof(back);
  CHECK(fs_io(3, fd, 0, back, &len) == SUPP_TEE_SUCCESS && len == 50);
  SUPP_PARAM c[1] = { { SUPP_ATTR_VALUE_INPUT, 2, fd, 0, NULL, 0 } };   /* close */
  CHECK(supp_fs_handle(&s, c, 1) == SUPP_TEE_SUCCESS);
  c[0].b = 99;
  CHECK(supp_fs_handle(&s, c, 1) == SUPP_TEE_ERROR_BAD_PARAMS);

  /* rename "/1" over "/dirf.db", the way OP-TEE commits a new dirf */
  uint64_t fd1;
  CHECK(fs_name(1, "/1", &fd1) == SUPP_TEE_SUCCESS);
  len = 5;
  CHECK(fs_io(4, fd1, 0, "hello", &len) == SUPP_TEE_SUCCESS);
  char from[8] = "/1", to[16] = "/dirf.db";
  SUPP_PARAM rn[3] = { { SUPP_ATTR_VALUE_INPUT, 7, 0, 0, NULL, 0 },
                       { SUPP_ATTR_MEM_INPUT, 0, 0, 0, from, 3 },
                       { SUPP_ATTR_MEM_INPUT, 0, 0, 0, to, 9 } };
  CHECK(supp_fs_handle(&s, rn, 3) == SUPP_TEE_ERROR_GENERIC);           /* exists, no overwrite */
  rn[0].b = 1;
  CHECK(supp_fs_handle(&s, rn, 3) == SUPP_TEE_SUCCESS);
  CHECK(fs_name(0, "/1", &fd1) == SUPP_TEE_ERROR_ITEM_NOT_FOUND);
  CHECK(fs_name(0, "/dirf.db", &fd) == SUPP_TEE_SUCCESS);
  len = 8;
  CHECK(fs_io(3, fd, 0, back, &len) == SUPP_TEE_SUCCESS && len == 5 && memcmp(back, "hello", 5) == 0);

  /* readdir: short buffer reports the size, then the names, then the end */
  CHECK(fs_name(1, "/2", &fd1) == SUPP_TEE_SUCCESS);
  SUPP_PARAM od[3] = { { SUPP_ATTR_VALUE_INPUT, 8, 0, 0, NULL, 0 },
                       { SUPP_ATTR_MEM_INPUT, 0, 0, 0, "/", 2 },
                       { SUPP_ATTR_VALUE_OUTPUT, 0, 0, 0, NULL, 0 } };
  CHECK(supp_fs_handle(&s, od, 3) == SUPP_TEE_SUCCESS);
  const uint64_t dh = od[2].a;
  char nb[32];
  SUPP_PARAM rdp[2] = { { SUPP_ATTR_VALUE_INPUT, 10, dh, 0, NULL, 0 },
                        { SUPP_ATTR_MEM_OUTPUT, 0, 0, 0, nb, 1 } };
  CHECK(supp_fs_handle(&s, rdp, 2) == SUPP_TEE_ERROR_SHORT_BUFFER && rdp[1].size >= 2);
  int seen = 0;
  for (;;) {
    rdp[1].size = sizeof(nb);
    uint32_t r = supp_fs_handle(&s, rdp, 2);
    if (r == SUPP_TEE_ERROR_ITEM_NOT_FOUND) break;
    CHECK(r == SUPP_TEE_SUCCESS);
    CHECK(!strcmp(nb, "dirf.db") || !strcmp(nb, "2"));
    seen++;
  }
  CHECK(seen == 2);
  SUPP_PARAM cd[1] = { { SUPP_ATTR_VALUE_INPUT, 9, dh, 0, NULL, 0 } };
  CHECK(supp_fs_handle(&s, cd, 1) == SUPP_TEE_SUCCESS);
  CHECK(supp_fs_handle(&s, cd, 1) == SUPP_TEE_ERROR_BAD_PARAMS);

  /* remove; malformed requests */
  CHECK(fs_name(6, "/2", NULL) == SUPP_TEE_SUCCESS);
  CHECK(fs_name(6, "/2", NULL) == SUPP_TEE_ERROR_ITEM_NOT_FOUND);
  char nonul[4] = { 'a', 'b', 'c', 'd' };
  SUPP_PARAM bad[3] = { { SUPP_ATTR_VALUE_INPUT, 0, 0, 0, NULL, 0 },
                        { SUPP_ATTR_MEM_INPUT, 0, 0, 0, nonul, 4 },
                        { SUPP_ATTR_VALUE_OUTPUT, 0, 0, 0, NULL, 0 } };
  CHECK(supp_fs_handle(&s, bad, 3) == SUPP_TEE_ERROR_BAD_PARAMS);       /* name without NUL */
  bad[0].a = 42;
  CHECK(supp_fs_handle(&s, bad, 3) == SUPP_TEE_ERROR_BAD_PARAMS);       /* unknown op */
  CHECK(supp_fs_handle(&s, bad, 0) == SUPP_TEE_ERROR_BAD_PARAMS);

  /* the state survives a remount */
  static RAWFS fs2;
  CHECK(rawfs_mount(&fs2, &dev, BLOCKS, 0) == RAWFS_OK);
  s.fs = &fs2;
  CHECK(fs_name(0, "/dirf.db", &fd) == SUPP_TEE_SUCCESS);
  len = 8;
  CHECK(fs_io(3, fd, 0, back, &len) == SUPP_TEE_SUCCESS && len == 5);

  /* block I/O errors map to STORAGE_NOT_AVAILABLE (non-panicking in libutee) */
  fail_io = 1;
  len = 8;
  CHECK(fs_io(3, fd, 0, back, &len) == SUPP_TEE_ERROR_STORAGE_NOT_AVAILABLE);
  fail_io = 0;

  printf("OpteeSuppFs: all tests passed\n");
  return 0;
}
