/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Host test for OpteeMsgClient against a scripted fake OP-TEE:
 *   cc -std=c11 -Wall -Wextra -Werror OpteeRawFs.c OpteeSuppFs.c OpteeMsgClient.c TestOpteeMsgClient.c -o t && ./t
 */
#include "OpteeMsgClient.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

/* "physical" window: 0x49000000 + 0x3000 (after the CRB), 64 KiB */
#define WIN_PA   0x49003000ull
#define WIN_SIZE 0x10000ull
static uint8_t win[WIN_SIZE];
static void *va(uint64_t pa) { CHECK(pa >= WIN_PA && pa < WIN_PA + WIN_SIZE); return win + (pa - WIN_PA); }

#define BLOCKS 32u
static uint8_t disk[BLOCKS * RAWFS_BLOCK];
static int rd(void *c, uint32_t lba, uint32_t n, void *b) { (void)c; memcpy(b, disk + (size_t)lba * RAWFS_BLOCK, (size_t)n * RAWFS_BLOCK); return 0; }
static int wr(void *c, uint32_t lba, uint32_t n, const void *b) { (void)c; memcpy(disk + (size_t)lba * RAWFS_BLOCK, b, (size_t)n * RAWFS_BLOCK); return 0; }

/* ---- fake TEE --------------------------------------------------------------- */

static int step;
static uint64_t call_arg_pa, rpc_pa, data_pa;

static OMC_ARG *rpc(void) { return (OMC_ARG *)va(rpc_pa); }

static void issue_cmd(uint64_t r[8], uint32_t cmd, uint32_t n)
{
  OMC_ARG *a = rpc();
  memset(a, 0, sizeof(*a) + 4 * sizeof(OMC_PARAM));
  a->cmd = cmd;
  a->num_params = n;
  r[0] = OMC_RPC_CMD;
  r[1] = rpc_pa >> 32;
  r[2] = rpc_pa & 0xFFFFFFFFu;
}

static void fake_smc(void *ctx, uint64_t r[8])
{
  (void)ctx;
  if (r[0] == OMC_SMC_CALL_WITH_ARG) {
    call_arg_pa = (r[1] << 32) | r[2];
    OMC_ARG *a = (OMC_ARG *)va(call_arg_pa);
    if (a->cmd == OMC_CMD_OPEN_SESSION) {
      CHECK(a->num_params >= 2 && a->params[0].attr == (OMC_ATTR_META | OMC_ATTR_VALUE_INPUT));
      CHECK(a->params[1].u.value.c == OMC_LOGIN_REE_KERNEL);
      CHECK(((uint8_t *)&a->params[0].u.value)[0] == 0xBC);   /* uuid octets in order */
      step = 1;
      r[0] = OMC_RPC_ALLOC;                    /* memory for RPC arguments */
      r[1] = 256;
      r[3] = 0x1234;                           /* resume info, must come back */
      return;
    }
    if (a->cmd == OMC_CMD_INVOKE_COMMAND) {
      if (a->func == 99) {                     /* an RPMB request */
        step = 20;
        r[0] = OMC_RPC_ALLOC; r[1] = 256; r[3] = 0x77;
        return;
      }
      /* echo TMEM inout as upper case, report a shorter size */
      OMC_PARAM *p = &a->params[0];
      CHECK((p->attr & 0xFF) == OMC_ATTR_TMEM_INOUT);
      char *s = (char *)va(p->u.tmem.buf_ptr);
      for (uint64_t i = 0; i < p->u.tmem.size; i++) s[i] = (char)toupper((unsigned char)s[i]);
      p->u.tmem.size = 3;
      a->params[1].u.value.a = a->params[1].u.value.a + 1;
      a->ret = 0;
      r[0] = OMC_SMC_RETURN_OK;
      return;
    }
    if (a->cmd == OMC_CMD_CLOSE_SESSION) { a->ret = 0; r[0] = OMC_SMC_RETURN_OK; return; }
    CHECK(0);
  }
  CHECK(r[0] == OMC_SMC_RETURN_FROM_RPC);
  switch (step) {
  case 1:                                      /* got the RPC arg buffer */
    CHECK(r[3] == 0x1234);
    rpc_pa = (r[1] << 32) | r[2];
    CHECK(rpc_pa && ((r[4] << 32) | r[5]) == rpc_pa);
    step = 2;
    issue_cmd(r, OMC_RPC_CMD_SHM_ALLOC, 1);
    rpc()->params[0].attr = OMC_ATTR_VALUE_INPUT;
    rpc()->params[0].u.value.a = 1;            /* kernel */
    rpc()->params[0].u.value.b = 64;
    return;
  case 2: {                                    /* got a data buffer; FS create */
    CHECK(rpc()->ret == 0 && (rpc()->params[0].attr & 0xFF) == OMC_ATTR_TMEM_OUTPUT);
    data_pa = rpc()->params[0].u.tmem.buf_ptr;
    strcpy((char *)va(data_pa), "/dirf.db");
    step = 3;
    issue_cmd(r, OMC_RPC_CMD_FS, 3);
    OMC_PARAM *p = rpc()->params;
    p[0].attr = OMC_ATTR_VALUE_INPUT; p[0].u.value.a = 1;   /* CREATE */
    p[1].attr = OMC_ATTR_TMEM_INPUT; p[1].u.tmem.buf_ptr = data_pa; p[1].u.tmem.size = 9;
    p[2].attr = OMC_ATTR_VALUE_OUTPUT;
    return;
  }
  case 3: {                                    /* FS write "abc" at 0 */
    CHECK(rpc()->ret == 0);
    const uint64_t fd = rpc()->params[2].u.value.a;
    memcpy(va(data_pa), "abc", 3);
    step = 4;
    issue_cmd(r, OMC_RPC_CMD_FS, 2);
    OMC_PARAM *p = rpc()->params;
    p[0].attr = OMC_ATTR_VALUE_INPUT; p[0].u.value.a = 4; p[0].u.value.b = fd; p[0].u.value.c = 0;
    p[1].attr = OMC_ATTR_TMEM_INPUT; p[1].u.tmem.buf_ptr = data_pa; p[1].u.tmem.size = 3;
    return;
  }
  case 4:                                      /* a bad memref is refused, not followed */
    CHECK(rpc()->ret == 0);
    step = 5;
    issue_cmd(r, OMC_RPC_CMD_FS, 2);
    rpc()->params[0].attr = OMC_ATTR_VALUE_INPUT; rpc()->params[0].u.value.a = 4;
    rpc()->params[1].attr = OMC_ATTR_TMEM_INPUT; rpc()->params[1].u.tmem.buf_ptr = 0x80000000ull;
    rpc()->params[1].u.tmem.size = 16;
    return;
  case 5:
    CHECK(rpc()->ret == SUPP_TEE_ERROR_BAD_PARAMS);
    step = 6;
    issue_cmd(r, OMC_RPC_CMD_SHM_FREE, 1);
    rpc()->params[0].attr = OMC_ATTR_VALUE_INPUT; rpc()->params[0].u.value.a = 1;
    rpc()->params[0].u.value.b = data_pa;
    return;
  case 6:                                      /* a foreign interrupt in between */
    CHECK(rpc()->ret == 0);
    step = 7;
    r[0] = OMC_RPC_FOREIGN_INTR;
    return;
  case 7:
    step = 8;
    r[0] = OMC_RPC_FREE; r[1] = rpc_pa >> 32; r[2] = rpc_pa & 0xFFFFFFFFu;
    return;
  case 8: {                                    /* done: session 7 */
    OMC_ARG *a = (OMC_ARG *)va(call_arg_pa);
    a->session = 7; a->ret = 0; a->ret_origin = 4;
    r[0] = OMC_SMC_RETURN_OK;
    return;
  }
  case 20: {                                   /* RPMB is refused: REE FS only */
    CHECK(r[3] == 0x77);
    rpc_pa = (r[1] << 32) | r[2];
    step = 21;
    issue_cmd(r, OMC_RPC_CMD_RPMB_PROBE_RESET, 1);
    rpc()->params[0].attr = OMC_ATTR_VALUE_OUTPUT;
    return;
  }
  case 21:
    CHECK(rpc()->ret == OMC_TEE_ERROR_NOT_SUPPORTED);
    step = 22;
    issue_cmd(r, OMC_RPC_CMD_RPMB, 2);
    rpc()->params[0].attr = OMC_ATTR_TMEM_INPUT; rpc()->params[0].u.tmem.buf_ptr = rpc_pa;
    rpc()->params[0].u.tmem.size = 16;
    rpc()->params[1].attr = OMC_ATTR_TMEM_OUTPUT; rpc()->params[1].u.tmem.buf_ptr = rpc_pa;
    rpc()->params[1].u.tmem.size = 16;
    return;
  case 22:
    CHECK(rpc()->ret == OMC_TEE_ERROR_NOT_SUPPORTED);
    step = 23;
    r[0] = OMC_RPC_FREE; r[1] = rpc_pa >> 32; r[2] = rpc_pa & 0xFFFFFFFFu;
    return;
  case 23: {
    OMC_ARG *a = (OMC_ARG *)va(call_arg_pa);
    a->ret = 0;
    r[0] = OMC_SMC_RETURN_OK;
    return;
  }
  default:
    CHECK(0);
  }
}

int main(void)
{
  static RAWFS fs;
  static OMC c;
  const RAWFS_DEV dev = { NULL, rd, wr };
  CHECK(rawfs_mount(&fs, &dev, BLOCKS, 1) == RAWFS_OK);
  const OMC_OPS ops = { NULL, fake_smc, NULL, NULL };
  omc_init(&c, &ops, WIN_PA, win, WIN_SIZE, &fs);

  /* allocator: page granular, first fit, frees coalesce by removal */
  uint64_t a1 = omc_shm_alloc(&c, 1), a2 = omc_shm_alloc(&c, 5000), a3 = omc_shm_alloc(&c, 1);
  CHECK(a1 == WIN_PA && a2 == WIN_PA + 0x1000 && a3 == WIN_PA + 0x3000);
  omc_shm_free(&c, a2);
  CHECK(omc_shm_alloc(&c, 0x2000) == a2);
  CHECK(omc_shm_alloc(&c, WIN_SIZE) == 0);
  CHECK(omc_shm_va(&c, WIN_PA + WIN_SIZE - 4, 8) == NULL && omc_shm_va(&c, WIN_PA - 1, 1) == NULL);
  omc_shm_free(&c, a1); omc_shm_free(&c, a2); omc_shm_free(&c, a3);

  /* open session: the fake TEE creates and writes /dirf.db through RPCs */
  const uint8_t uuid[16] = { 0xBC, 0x50, 0xD9, 0x71, 0xD4, 0xC9, 0x42, 0xC4,
                             0x82, 0xCB, 0x34, 0x3F, 0xB7, 0xF3, 0x78, 0x96 };
  uint32_t session = 0, origin = 0;
  CHECK(omc_open_session(&c, uuid, NULL, 0, &session, &origin) == 0 && session == 7 && origin == 4);
  int fd = rawfs_open(&fs, "dirf.db", 0);
  uint8_t b[8];
  uint32_t got = 0;
  CHECK(fd >= 0 && rawfs_read(&fs, fd, 0, b, sizeof(b), &got) == RAWFS_OK && got == 3 && !memcmp(b, "abc", 3));

  /* invoke: TMEM inout bounced through the window, value inout */
  char text[8] = "hello";
  OMC_USER_PARAM up[2] = { { OMC_ATTR_TMEM_INOUT, 0, 0, 0, text, 5 },
                           { OMC_ATTR_VALUE_INOUT, 41, 0, 0, NULL, 0 } };
  CHECK(omc_invoke(&c, session, 1, up, 2, &origin) == 0);
  CHECK(up[0].size == 3 && !memcmp(text, "HEL", 3) && up[1].a == 42);

  /* RPMB probe and legacy RPMB requests are refused (REE FS only) */
  CHECK(omc_invoke(&c, session, 99, NULL, 0, NULL) == 0);
  CHECK(omc_close_session(&c, session) == 0);

  /* everything the client and the fake TEE allocated has been freed */
  uint32_t live = 0;
  for (uint32_t i = 0; i < OMC_MAX_ALLOCS; i++) live += c.allocs[i].size != 0;
  CHECK(live == 0);

  printf("OpteeMsgClient: all tests passed\n");
  return 0;
}
