/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Host test for OpteeRawFs:
 *   cc -std=c11 -Wall -Wextra -Werror OpteeRawFs.c TestOpteeRawFs.c -o t && ./t
 * Random operations against an in-memory model, then power loss at every
 * write position (whole and torn) with a remount after each.
 */
#include "OpteeRawFs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define AREA_BLOCKS  128u
#define MODEL_FILES  12
#define MODEL_MAX    (40u * 1024u)

static uint8_t disk[AREA_BLOCKS * RAWFS_BLOCK];
static long writes_left = -1;     /* < 0: no power loss */
static int torn;                  /* the failing write lands half a block */

static int read_errors[2];        /* table copies: reads left to fail, < 0: all */

static int dev_read(void *ctx, uint32_t lba, uint32_t count, void *buf)
{
  (void)ctx;
  if (lba + count > AREA_BLOCKS) return -1;
  if (lba < 2 && read_errors[lba] != 0) {
    if (read_errors[lba] > 0) read_errors[lba]--;
    return -1;
  }
  memcpy(buf, disk + (size_t)lba * RAWFS_BLOCK, (size_t)count * RAWFS_BLOCK);
  return 0;
}

static int dev_write(void *ctx, uint32_t lba, uint32_t count, const void *buf)
{
  (void)ctx;
  if (lba + count > AREA_BLOCKS) return -1;
  if (writes_left == 0) return -1;
  if (writes_left > 0 && --writes_left == 0) {
    if (torn) memcpy(disk + (size_t)lba * RAWFS_BLOCK, buf, RAWFS_BLOCK / 2);
    return -1;
  }
  memcpy(disk + (size_t)lba * RAWFS_BLOCK, buf, (size_t)count * RAWFS_BLOCK);
  return 0;
}

static const RAWFS_DEV dev = { NULL, dev_read, dev_write };

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

typedef struct { int used; char name[16]; uint32_t size; uint8_t data[MODEL_MAX]; } MODEL;
static MODEL model[MODEL_FILES];

static void name_of(int i, char *out) { snprintf(out, 16, i == 0 ? "dirf.db" : "%x", i); }

static void compare(RAWFS *fs)
{
  static uint8_t buf[MODEL_MAX];
  for (int i = 0; i < MODEL_FILES; i++) {
    char n[16];
    name_of(i, n);
    int fd = rawfs_open(fs, n, 0);
    if (!model[i].used) { CHECK(fd == RAWFS_ENOENT); continue; }
    CHECK(fd >= 0);
    uint32_t size = 0, got = 0;
    CHECK(rawfs_size(fs, fd, &size) == RAWFS_OK && size == model[i].size);
    CHECK(rawfs_read(fs, fd, 0, buf, MODEL_MAX, &got) == RAWFS_OK && got == size);
    CHECK(memcmp(buf, model[i].data, size) == 0);
  }
}

static uint32_t rnd(uint32_t n) { return (uint32_t)rand() % n; }

/* One random operation on fs and model; returns 0 if it ran. */
static int random_op(RAWFS *fs)
{
  static uint8_t buf[MODEL_MAX];
  const int i = (int)rnd(MODEL_FILES);
  char n[16];
  name_of(i, n);
  switch (rnd(5)) {
  case 0: {                                 /* create */
    int fd = rawfs_open(fs, n, 1);
    if (fd < 0) return fd;
    model[i].used = 1; model[i].size = 0;
    strcpy(model[i].name, n);
    return 0;
  }
  case 1: {                                 /* write */
    if (!model[i].used) return 0;
    const uint32_t off = rnd(MODEL_MAX / 2), len = 1 + rnd(MODEL_MAX / 2 - 1);
    for (uint32_t k = 0; k < len; k++) buf[k] = (uint8_t)rand();
    int r = rawfs_write(fs, rawfs_open(fs, n, 0), off, buf, len);
    if (r != RAWFS_OK) return r;
    if (off > model[i].size) memset(model[i].data + model[i].size, 0, off - model[i].size);
    memcpy(model[i].data + off, buf, len);
    if (off + len > model[i].size) model[i].size = off + len;
    return 0;
  }
  case 2: {                                 /* truncate */
    if (!model[i].used) return 0;
    const uint32_t len = rnd(MODEL_MAX);
    int r = rawfs_truncate(fs, rawfs_open(fs, n, 0), len);
    if (r != RAWFS_OK) return r;
    if (len > model[i].size) memset(model[i].data + model[i].size, 0, len - model[i].size);
    model[i].size = len;
    return 0;
  }
  case 3: {                                 /* remove */
    if (!model[i].used) return 0;
    int r = rawfs_remove(fs, n);
    if (r != RAWFS_OK) return r;
    model[i].used = 0;
    return 0;
  }
  default: {                                /* rename over another */
    const int j = (int)rnd(MODEL_FILES);
    if (!model[i].used || i == j) return 0;
    char m[16];
    name_of(j, m);
    int r = rawfs_rename(fs, n, m, 1);
    if (r != RAWFS_OK) return r;
    model[j] = model[i];
    strcpy(model[j].name, m);
    model[i].used = 0;
    return 0;
  }
  }
}

int main(void)
{
  static RAWFS fs, fs2;
  static MODEL saved[MODEL_FILES];
  srand(7);

  /* blank area: no table without format, then format */
  CHECK(rawfs_mount(&fs, &dev, AREA_BLOCKS, 0) == RAWFS_ENOENT);
  CHECK(rawfs_mount(&fs, &dev, AREA_BLOCKS, 1) == RAWFS_OK);
  CHECK(rawfs_mount(&fs2, &dev, AREA_BLOCKS, 0) == RAWFS_OK);
  CHECK(rawfs_mount(&fs2, &dev, AREA_BLOCKS - 1, 0) == RAWFS_ENOENT);   /* size is part of the table */

  /* basic semantics */
  CHECK(rawfs_open(&fs, "", 1) == RAWFS_EINVAL);
  CHECK(rawfs_open(&fs, "0123456789012345678901234567890123456789012345678", 1) == RAWFS_ENAMETOOLONG);
  int fd = rawfs_open(&fs, "dirf.db", 1);
  CHECK(fd >= 0);
  CHECK(rawfs_write(&fs, fd, 5000, "abc", 3) == RAWFS_OK);
  uint8_t b[8192];
  uint32_t got = 0;
  CHECK(rawfs_read(&fs, fd, 0, b, sizeof(b), &got) == RAWFS_OK && got == 5003);
  CHECK(b[0] == 0 && b[4999] == 0 && memcmp(b + 5000, "abc", 3) == 0);
  CHECK(rawfs_rename(&fs, "dirf.db", "x", 0) == RAWFS_OK);
  CHECK(rawfs_open(&fs, "dirf.db", 0) == RAWFS_ENOENT);
  char name[RAWFS_NAME_MAX + 1];
  CHECK(rawfs_readdir(&fs, 0, name, sizeof(name)) == RAWFS_OK && strcmp(name, "x") == 0);
  CHECK(rawfs_readdir(&fs, 1, name, sizeof(name)) == RAWFS_ENOENT);
  CHECK(rawfs_open(&fs, "y", 1) >= 0);
  CHECK(rawfs_rename(&fs, "x", "y", 0) == RAWFS_EEXIST);
  CHECK(rawfs_remove(&fs, "x") == RAWFS_OK && rawfs_remove(&fs, "y") == RAWFS_OK);
  /* filling the area fails cleanly and leaves nothing behind */
  fd = rawfs_open(&fs, "big", 1);
  static uint8_t huge[AREA_BLOCKS * RAWFS_BLOCK];
  CHECK(rawfs_write(&fs, fd, 0, huge, (AREA_BLOCKS - 2) * RAWFS_BLOCK + 1) == RAWFS_ENOSPC);
  CHECK(rawfs_size(&fs, fd, &got) == RAWFS_OK && got == 0);
  CHECK(rawfs_write(&fs, fd, 0, huge, (AREA_BLOCKS - 2) * RAWFS_BLOCK) == RAWFS_OK);
  CHECK(rawfs_remove(&fs, "big") == RAWFS_OK);

  /* random operations against the model, remounting now and then */
  int ops = 0;
  for (int k = 0; k < 4000; k++) {
    int r = random_op(&fs);
    CHECK(r == RAWFS_OK || r == RAWFS_ENOSPC);
    ops++;
    if (k % 97 == 0) {
      CHECK(rawfs_mount(&fs, &dev, AREA_BLOCKS, 0) == RAWFS_OK);
      compare(&fs);
    }
  }
  compare(&fs);

  /*
   * Power loss: from a known state run one operation that fails at its
   * n-th write; after remounting, the store must hold either the state
   * before or the state after that operation, and stay usable.
   */
  int cuts = 0;
  for (int trial = 0; trial < 300; trial++) {
    memcpy(saved, model, sizeof(model));
    static uint8_t before[sizeof(disk)];
    memcpy(before, disk, sizeof(disk));
    const unsigned seed = (unsigned)rand();
    /* how many writes does the operation make? */
    srand(seed);
    writes_left = 1L << 30;
    (void)random_op(&fs);
    const long used = (1L << 30) - writes_left;
    MODEL after[MODEL_FILES];
    memcpy(after, model, sizeof(model));
    for (long n = 1; n <= used; n++) {
      for (torn = 0; torn < 2; torn++) {
        memcpy(disk, before, sizeof(disk));
        memcpy(model, saved, sizeof(model));
        CHECK(rawfs_mount(&fs, &dev, AREA_BLOCKS, 0) == RAWFS_OK);
        srand(seed);
        writes_left = n;
        (void)random_op(&fs);
        writes_left = -1;
        CHECK(rawfs_mount(&fs, &dev, AREA_BLOCKS, 0) == RAWFS_OK);
        /* metadata is old or new; file bytes of a cut in-place write may be mixed, so compare sizes/names */
        int isOld = 1, isNew = 1;
        for (int i = 0; i < MODEL_FILES; i++) {
          char nm[16];
          name_of(i, nm);
          int f = rawfs_open(&fs, nm, 0);
          uint32_t sz = 0;
          if (f >= 0) CHECK(rawfs_size(&fs, f, &sz) == RAWFS_OK);
          if ((f >= 0) != (saved[i].used != 0) || (f >= 0 && sz != saved[i].size)) isOld = 0;
          if ((f >= 0) != (after[i].used != 0) || (f >= 0 && sz != after[i].size)) isNew = 0;
        }
        CHECK(isOld || isNew);
        cuts++;
      }
    }
    /* continue from the completed operation */
    memcpy(disk, before, sizeof(disk));
    memcpy(model, saved, sizeof(model));
    CHECK(rawfs_mount(&fs, &dev, AREA_BLOCKS, 0) == RAWFS_OK);
    srand(seed);
    (void)random_op(&fs);
    compare(&fs);
    srand(seed + 1u);
  }

  /* read errors: a passing one loses nothing, a lasting one falls back */
  CHECK(rawfs_mount(&fs, &dev, AREA_BLOCKS, 0) == RAWFS_OK);
  const uint32_t live = fs.slot;
  read_errors[live] = 1;
  CHECK(rawfs_mount(&fs2, &dev, AREA_BLOCKS, 0) == RAWFS_OK && fs2.slot == live);
  CHECK(read_errors[live] == 0);
  read_errors[live] = -1;
  CHECK(rawfs_mount(&fs2, &dev, AREA_BLOCKS, 0) == RAWFS_OK && fs2.slot == (live ^ 1u));
  /* no readable table is an error, not a blank area, and is never formatted */
  static uint8_t image[sizeof(disk)];
  memcpy(image, disk, sizeof(disk));
  read_errors[live ^ 1u] = -1;
  CHECK(rawfs_mount(&fs2, &dev, AREA_BLOCKS, 0) == RAWFS_EIO);
  CHECK(rawfs_mount(&fs2, &dev, AREA_BLOCKS, 1) == RAWFS_EIO);
  CHECK(memcmp(image, disk, sizeof(disk)) == 0);
  read_errors[0] = read_errors[1] = 0;

  /* a corrupted newest copy falls back to the other one */
  CHECK(rawfs_mount(&fs, &dev, AREA_BLOCKS, 0) == RAWFS_OK && fs.slot == live);
  memcpy(saved, model, sizeof(model));
  disk[(size_t)live * RAWFS_BLOCK + 100] ^= 0xFF;
  CHECK(rawfs_mount(&fs2, &dev, AREA_BLOCKS, 0) == RAWFS_OK && fs2.slot == (live ^ 1u));
  CHECK(fs2.t.generation + 1u == fs.t.generation);

  printf("OpteeRawFs: all tests passed (%d random ops, %d power cuts)\n", ops, cuts);
  return 0;
}
