/* See console.h. Backend selection mirrors ptest/runner/src/ptest_runner.c. */
#include "console.h"

#if defined(CONSOLE_UART)
/* TilelinkUartCtrl register map (SpinalHDL UartCtrl.driveFrom32):
 *   +0x00  data   : write a byte to transmit
 *   +0x04  status : bits [21:16] = TX FIFO free count (0 => full)
 */
#define UART_BASE    0x10001000u
#define UART_DATA    (*(volatile unsigned *)(UART_BASE + 0x00u))
#define UART_STATUS  (*(volatile unsigned *)(UART_BASE + 0x04u))

void putc_(char c)
{
    while (((UART_STATUS >> 16) & 0xFFu) == 0u) { }   /* wait for TX FIFO space */
    UART_DATA = (unsigned char)c;
}
#elif defined(CONSOLE_SIM)
#define SIM_PUTC     ((volatile unsigned *)0x10000000u)
void putc_(char c)          { *SIM_PUTC = (unsigned char)c; }
#else
#error "define CONSOLE_SIM or CONSOLE_UART (sw/common/app.mk does this via CONSOLE=)"
#endif

void puts_(const char *s)   { while (*s) putc_(*s++); }

static void puthex_n_(uint64_t v, int bits)
{
    for (int i = bits - 4; i >= 0; i -= 4) {
        unsigned nib = (unsigned)((v >> i) & 0xFu);
        putc_((char)(nib < 10u ? '0' + nib : 'a' + (nib - 10u)));
    }
}

void puthex32_(uint32_t v)  { puthex_n_(v, 32); }
void puthex64_(uint64_t v)  { puthex_n_(v, 64); }

/* Division-free decimal print (see console.h): subtract successive powers of
 * ten with only compare/sub, so no div instruction and no libgcc call. */
void putdec_(uint64_t v)
{
    static const uint64_t pow10[20] = {
        10000000000000000000ULL, 1000000000000000000ULL, 100000000000000000ULL,
        10000000000000000ULL, 1000000000000000ULL, 100000000000000ULL,
        10000000000000ULL, 1000000000000ULL, 100000000000ULL, 10000000000ULL,
        1000000000ULL, 100000000ULL, 10000000ULL, 1000000ULL, 100000ULL,
        10000ULL, 1000ULL, 100ULL, 10ULL, 1ULL
    };
    int started = 0;
    for (int p = 0; p < 20; p++) {
        uint64_t e = pow10[p];
        unsigned d = 0;
        while (v >= e) { v -= e; d++; }
        if (d || started || p == 19) { putc_((char)('0' + d)); started = 1; }
    }
}
