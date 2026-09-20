/* Freestanding memset/memcpy/memmove/memcmp.
 *
 * GCC may emit calls to these four even with -ffreestanding (block copies,
 * __builtin_mem*), and the benchmark images link no libc. They also run
 * inside measured regions (e.g. the KWS depthwise pad fill), so the
 * set/copy paths go word-wide when alignment allows.
 *
 * no-tree-loop-distribute-patterns keeps gcc from recognizing the loops
 * and turning them back into calls to themselves.
 */
#include <stddef.h>
#include <stdint.h>

typedef uintptr_t __attribute__((may_alias)) uword_a;

#define WORDSZ sizeof(uintptr_t)
#define NOPAT __attribute__((optimize("no-tree-loop-distribute-patterns")))

NOPAT void *memset(void *s, int c, size_t n)
{
    unsigned char *p = s;
    const uintptr_t w = ((uintptr_t)-1 / 0xff) * (unsigned char)c;

    while (n && ((uintptr_t)p & (WORDSZ - 1))) {
        *p++ = (unsigned char)c;
        n--;
    }
    uword_a *pw = (uword_a *)(void *)p;
    while (n >= WORDSZ) {
        *pw++ = w;
        n -= WORDSZ;
    }
    p = (unsigned char *)pw;
    while (n--)
        *p++ = (unsigned char)c;
    return s;
}

NOPAT void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;

    if ((((uintptr_t)d ^ (uintptr_t)s) & (WORDSZ - 1)) == 0) {
        while (n && ((uintptr_t)d & (WORDSZ - 1))) {
            *d++ = *s++;
            n--;
        }
        uword_a *dw = (uword_a *)(void *)d;
        const uword_a *sw = (const uword_a *)(const void *)s;
        while (n >= WORDSZ) {
            *dw++ = *sw++;
            n -= WORDSZ;
        }
        d = (unsigned char *)dw;
        s = (const unsigned char *)sw;
    }
    while (n--)
        *d++ = *s++;
    return dst;
}

NOPAT void *memmove(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    if (d <= s || d >= s + n)
        return memcpy(dst, src, n);
    while (n--)
        d[n] = s[n];
    return dst;
}

NOPAT int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *pa = a, *pb = b;
    for (; n; n--, pa++, pb++)
        if (*pa != *pb)
            return *pa - *pb;
    return 0;
}
