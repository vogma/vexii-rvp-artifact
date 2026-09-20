/* Shared benchmark harness for the benchmark programs.
 *
 * Counters: mcycle/minstret via Zicntr — benchmark RTL configs add
 * `--performance-counters 0` (ParamSimple), which the frozen area-matrix
 * builds do NOT carry; benchmark images are never cited for area.
 * On RV32 the 64-bit values are read with the standard hi/lo/hi loop.
 *
 * Report format (machine-parseable; ptest/fpga_capture.py grows a matching
 * capture mode in milestone M1 — keep the two in lockstep):
 *
 *   BENCH <app> rv<xlen> impl=<impl>                     one header line, first
 *   BENCH <name> cycles=<dec> instret=<dec> iters=<dec>  one per measured region
 *   CHECK <name> ok [crc=<8 hex>]                        acceptance, pass
 *   CHECK <name> FAIL got=<hex> exp=<hex>                acceptance, fail
 *   BENCH: DONE                                          sentinel, success
 *   BENCH: FAIL <n>                                      sentinel, n failed CHECKs
 *   TRAP mcause=<hex> mepc=<hex> mtval=<hex>             unexpected trap, then fail
 *
 * bench_banner() installs the TRAP reporter via mtvec (start.S leaves it 0,
 * which would otherwise storm on address-0 fetch faults and destroy mepc).
 *
 * The sentinel is last — nothing may be printed after it (same contract as
 * "PTEST: PASS/FAIL"). bench_finish() prints it and diverts to the `fail`
 * symbol (common/start.S) on any failed CHECK, so TestBench ends the sim as
 * simFailure; on success main returns 0 and falls into `pass`.
 *
 * CRCs are zlib-compatible CRC-32 (init 0xFFFFFFFF, reflected poly 0xEDB88320,
 * final XOR), so host goldens are plain `zlib.crc32(bytes)` in Python.
 */
#ifndef RVP_BENCH_H
#define RVP_BENCH_H

#include <stdint.h>
#include "console.h"

/* --- counter access -------------------------------------------------------- */

static inline uint64_t bench_cycles(void)
{
#if __riscv_xlen == 64
    uint64_t v;
    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
#else
    uint32_t hi1, lo, hi2;
    do {
        __asm__ volatile("csrr %0, mcycleh" : "=r"(hi1));
        __asm__ volatile("csrr %0, mcycle"  : "=r"(lo));
        __asm__ volatile("csrr %0, mcycleh" : "=r"(hi2));
    } while (hi1 != hi2);
    return ((uint64_t)hi1 << 32) | lo;
#endif
}

static inline uint64_t bench_instret(void)
{
#if __riscv_xlen == 64
    uint64_t v;
    __asm__ volatile("csrr %0, minstret" : "=r"(v));
    return v;
#else
    uint32_t hi1, lo, hi2;
    do {
        __asm__ volatile("csrr %0, minstreth" : "=r"(hi1));
        __asm__ volatile("csrr %0, minstret"  : "=r"(lo));
        __asm__ volatile("csrr %0, minstreth" : "=r"(hi2));
    } while (hi1 != hi2);
    return ((uint64_t)hi1 << 32) | lo;
#endif
}

/* --- measured region ------------------------------------------------------- */

typedef struct {
    uint64_t cycles;    /* start timestamp, then delta after bench_stop() */
    uint64_t instret;
} bench_t;

/* The ""::: "memory" barriers pin the measured region: without them -O3 may
 * hoist/sink the kernel across the CSR reads. Read order excludes the
 * harness's own CSR reads from the interval: cycles is captured last on
 * start and first on stop. */
static inline void bench_start(bench_t *b)
{
    __asm__ volatile("" ::: "memory");
    b->instret = bench_instret();
    b->cycles  = bench_cycles();
    __asm__ volatile("" ::: "memory");
}

static inline void bench_stop(bench_t *b)
{
    __asm__ volatile("" ::: "memory");
    b->cycles  = bench_cycles()  - b->cycles;
    b->instret = bench_instret() - b->instret;
    __asm__ volatile("" ::: "memory");
}

/* Streaming apps measure one region per block. Keep accumulation outside the
 * timed interval and report the total once, rather than printing per block. */
static inline void bench_reset(bench_t *total)
{
    total->cycles = 0;
    total->instret = 0;
}

static inline void bench_accumulate(bench_t *total, const bench_t *block)
{
    total->cycles += block->cycles;
    total->instret += block->instret;
}

/* --- reporting / acceptance (bench.c) -------------------------------------- */

void bench_banner(void);                       /* "BENCH <app> rv<xlen> impl=<impl>" */
void bench_report(const char *name, const bench_t *b, unsigned iters);
void bench_check_u32(const char *name, uint32_t got, uint32_t exp);
void bench_check_u64(const char *name, uint64_t got, uint64_t exp);
void bench_check_crc32(const char *name, uint32_t got, uint32_t exp);
void bench_check_crc(const char *name, const void *buf, unsigned len, uint32_t exp);
uint32_t crc32_(const void *buf, unsigned len);
int  bench_finish(void);                       /* sentinel; returns 0 or diverts to fail */

#endif /* RVP_BENCH_H */
