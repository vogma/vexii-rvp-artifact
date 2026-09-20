/* See bench.h for the report format contract. */
#include "bench.h"

/* Filled in by the build (sw/common/app.mk). */
#ifndef BENCH_APP_NAME
#define BENCH_APP_NAME "app"
#endif
#ifndef BENCH_IMPL_NAME
#define BENCH_IMPL_NAME "scalar"
#endif

static unsigned bench_fails;

/* `fail` label from common/start.S; TestBench maps PC==fail -> simFailure. */
extern void fail(void);

/* Trap reporter: start.S leaves mtvec at its reset value (0), so any trap
 * becomes an instruction-access-fault storm at address 0 that also destroys
 * mepc/mcause. Instead, print one line and divert to `fail` so the sim (or a
 * UART capture) ends with the evidence intact. sp/gp are still valid on
 * entry; nothing is saved because the handler never returns. */
void bench_trap_report(void)
{
    unsigned long cause, epc, tval;
    __asm__ volatile("csrr %0, mcause" : "=r"(cause));
    __asm__ volatile("csrr %0, mepc"   : "=r"(epc));
    __asm__ volatile("csrr %0, mtval"  : "=r"(tval));
    puts_("TRAP mcause=");
#if __riscv_xlen == 64
    puthex64_(cause); puts_(" mepc=");  puthex64_(epc);
    puts_(" mtval="); puthex64_(tval);
#else
    puthex32_(cause); puts_(" mepc=");  puthex32_(epc);
    puts_(" mtval="); puthex32_(tval);
#endif
    putc_('\n');
    fail();
}

__attribute__((naked, aligned(4))) void bench_trap_entry(void)
{
    __asm__ volatile("j bench_trap_report");
}

void bench_banner(void)
{
    __asm__ volatile("csrw mtvec, %0" :: "r"(&bench_trap_entry));
    puts_("BENCH " BENCH_APP_NAME " rv");
    putdec_(__riscv_xlen);
    puts_(" impl=" BENCH_IMPL_NAME "\n");
}

void bench_report(const char *name, const bench_t *b, unsigned iters)
{
    puts_("BENCH ");    puts_(name);
    puts_(" cycles=");  putdec_(b->cycles);
    puts_(" instret="); putdec_(b->instret);
    puts_(" iters=");   putdec_(iters);
    putc_('\n');
}

static void check_(const char *name, uint64_t got, uint64_t exp, int hex64)
{
    puts_("CHECK "); puts_(name);
    if (got == exp) { puts_(" ok\n"); return; }
    bench_fails++;
    puts_(" FAIL got=");
    if (hex64) puthex64_(got); else puthex32_((uint32_t)got);
    puts_(" exp=");
    if (hex64) puthex64_(exp); else puthex32_((uint32_t)exp);
    putc_('\n');
}

void bench_check_u32(const char *name, uint32_t got, uint32_t exp)
{
    check_(name, got, exp, 0);
}

void bench_check_u64(const char *name, uint64_t got, uint64_t exp)
{
    check_(name, got, exp, 1);
}

void bench_check_crc32(const char *name, uint32_t got, uint32_t exp)
{
    puts_("CHECK "); puts_(name);
    if (got == exp) {
        puts_(" ok crc="); puthex32_(got); putc_('\n');
        return;
    }
    bench_fails++;
    puts_(" FAIL got="); puthex32_(got);
    puts_(" exp=");      puthex32_(exp);
    putc_('\n');
}

/* zlib-compatible CRC-32, nibble-table variant (64 B of rodata). Slow per
 * byte but only used for acceptance checks, never inside a measured region. */
uint32_t crc32_(const void *buf, unsigned len)
{
    static const uint32_t t[16] = {
        0x00000000u, 0x1db71064u, 0x3b6e20c8u, 0x26d930acu,
        0x76dc4190u, 0x6b6b51f4u, 0x4db26158u, 0x5005713cu,
        0xedb88320u, 0xf00f9344u, 0xd6d6a3e8u, 0xcb61b38cu,
        0x9b64c2b0u, 0x86d3d2d4u, 0xa00ae278u, 0xbdbdf21cu
    };
    const unsigned char *p = (const unsigned char *)buf;
    uint32_t c = 0xffffffffu;
    while (len--) {
        c ^= *p++;
        c = (c >> 4) ^ t[c & 15u];
        c = (c >> 4) ^ t[c & 15u];
    }
    return ~c;
}

void bench_check_crc(const char *name, const void *buf, unsigned len, uint32_t exp)
{
    bench_check_crc32(name, crc32_(buf, len), exp);
}

#if defined(CONSOLE_UART)
/* Warm return to the boot stub (board builds only): after the BENCH sentinel
 * the board build jumps back to 0x80000000, where the stub's start.S re-runs
 * and offers the next load -- one bitstream serves a whole app set without
 * reprogramming. Sim builds keep the pass/fail exits (TestBench maps them). */
static void warm_return(void)
{
    ((void (*)(void))0x80000000u)();
}
#endif

int bench_finish(void)
{
    if (bench_fails == 0) {
        puts_("BENCH: DONE\n");
#if defined(CONSOLE_UART)
        warm_return();
#endif
        return 0;                 /* main returns; start.S falls into `pass` */
    }
    puts_("BENCH: FAIL ");
    putdec_(bench_fails);
    putc_('\n');
#if defined(CONSOLE_UART)
    warm_return();
#endif
    fail();                       /* never returns */
    return 1;
}
