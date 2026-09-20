/* Shared bare-metal console for the benchmark programs.
 *
 * Same two backends as the ptest runner (ptest/runner/src/ptest_runner.c),
 * selected at compile time by the build (sw/common/app.mk, CONSOLE=):
 *   CONSOLE_SIM   the Vexii sim's fake putchar at 0x10000000 (Verilator runs)
 *   CONSOLE_UART  MicroSoc's TilelinkUartFiber at 0x10001000 (board runs;
 *                 115200 8N1 fixed in hardware, driver just polls TX-free)
 * Only putc_ knows the backend; everything else routes through it.
 *
 * All printing is division-free on purpose: the core is Zmmul with NO divider,
 * and while gcc would fall back to libgcc soft-division, the console must not
 * smuggle surprise cost (or a mul/div dependency) into any program that uses
 * it. Decimal conversion subtracts powers of ten, exactly like the runner.
 */
#ifndef RVP_CONSOLE_H
#define RVP_CONSOLE_H

#include <stdint.h>

void putc_(char c);
void puts_(const char *s);
void puthex32_(uint32_t v);   /* 8 hex digits, MSB first, no prefix  */
void puthex64_(uint64_t v);   /* 16 hex digits, MSB first, no prefix */
void putdec_(uint64_t v);     /* unsigned decimal, no padding        */

#endif /* RVP_CONSOLE_H */
