/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_basic_ext_kits.inl - bundled native BASIC extensions.
 *
 * GCD, ISQRT, BITCNT, HEXPR, REV$ and ROMAN$, registered through the public
 * registry API (tiku_basic_ext.h) as any service registers its words.  A word
 * is a handler plus one register call.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#if (TIKU_BASIC_EXT_MAX > 0) && TIKU_BASIC_EXT_KITS

/** @brief GCD(a, b): greatest common divisor of |a| and |b|; GCD(0,0)=0. */
static int
bext_gcd(const long *args, int argc, long *out)
{
    long a = args[0], b = args[1];
    (void)argc;
    if (a < 0) { a = -a; }
    if (b < 0) { b = -b; }
    while (b != 0) {
        long t = a % b;
        a = b;
        b = t;
    }
    *out = a;
    return 0;
}

/** @brief ISQRT(n): floor(sqrt(n)) for n >= 0, in integer arithmetic. */
static int
bext_isqrt(const long *args, int argc, long *out)
{
    unsigned long n, x, bit;
    (void)argc;
    if (args[0] < 0) {
        tiku_basic_ext_error(TIKU_BASIC_ERR_RANGE, "ISQRT of negative");
        return 1;
    }
    n = (unsigned long)args[0];
    x = 0u;
    /* Highest power of 4 <= n, then digit-by-digit (Newton-free, exact). */
    bit = 1uL << ((sizeof(unsigned long) * 8u) - 2u);
    while (bit > n) { bit >>= 2; }
    while (bit != 0u) {
        if (n >= x + bit) {
            n -= x + bit;
            x = (x >> 1) + bit;
        } else {
            x >>= 1;
        }
        bit >>= 2;
    }
    *out = (long)x;
    return 0;
}

/** @brief BITCNT(n): number of set bits in n (population count). */
static int
bext_bitcnt(const long *args, int argc, long *out)
{
    unsigned long v = (unsigned long)args[0];
    long c = 0;
    (void)argc;
    while (v != 0u) {
        v &= v - 1u;             /* clear lowest set bit */
        c++;
    }
    *out = c;
    return 0;
}

/**
 * @brief HEXPR n[, width]: print n as upper-case hex, with no newline; width
 *        (1..8) pads with leading zeros.
 *
 * A statement word, built on the parse, print and error services.
 */
static void
bext_hexpr(const char **p)
{
    long v, width = 1;
    unsigned long u;
    char buf[9];
    int i = 8;
    static const char HX[] = "0123456789ABCDEF";

    if (tiku_basic_ext_parse_expr(p, &v) != 0) {
        return;                  /* error already raised */
    }
    skip_ws(p);
    if (cur_peek(p) == ',') {
        cur_advance(p);
        if (tiku_basic_ext_parse_expr(p, &width) != 0) {
            return;
        }
        if (width < 1 || width > 8) {
            tiku_basic_ext_error(TIKU_BASIC_ERR_RANGE, "HEXPR width 1..8");
            return;
        }
    }
    u = (unsigned long)v;
    buf[i] = '\0';
    do {
        buf[--i] = HX[u & 0xFu];
        u >>= 4;
    } while ((u != 0u || 8 - i < width) && i > 0);
    tiku_basic_ext_print(&buf[i]);
}

#if TIKU_BASIC_STRVARS_ENABLE

/**
 * @brief REV$(s): the reverse of string s.
 *
 * A string-argument string function: the handler parses its own arguments.
 */
static void
bext_rev(const char **p, char *out, size_t cap)
{
    char src[TIKU_BASIC_STR_BUF_CAP];
    size_t n, i;

    if (tiku_basic_ext_expect(p, '(') != 0) { return; }
    if (tiku_basic_ext_parse_strexpr(p, src, sizeof(src)) != 0) { return; }
    if (tiku_basic_ext_expect(p, ')') != 0) { return; }
    n = strlen(src);
    if (n + 1u > cap) {
        tiku_basic_ext_error(TIKU_BASIC_ERR_GENERAL, "string too long");
        return;
    }
    for (i = 0; i < n; i++) {
        out[i] = src[n - 1u - i];
    }
    out[n] = '\0';
}

/**
 * @brief ROMAN$(n): n (1..3999) as a Roman numeral.
 *
 * A numeric-argument string function.
 */
static void
bext_roman(const char **p, char *out, size_t cap)
{
    static const struct { int v; const char *s; } R[13] = {
        {1000,"M"},{900,"CM"},{500,"D"},{400,"CD"},{100,"C"},{90,"XC"},
        {50,"L"},{40,"XL"},{10,"X"},{9,"IX"},{5,"V"},{4,"IV"},{1,"I"}
    };
    long   v;
    size_t o = 0;
    int    i;

    if (tiku_basic_ext_expect(p, '(') != 0) { return; }
    if (tiku_basic_ext_parse_expr(p, &v) != 0) { return; }
    if (tiku_basic_ext_expect(p, ')') != 0) { return; }
    if (v < 1 || v > 3999) {
        tiku_basic_ext_error(TIKU_BASIC_ERR_RANGE, "ROMAN$ range 1..3999");
        return;
    }
    for (i = 0; i < 13; i++) {
        size_t sl = strlen(R[i].s);
        while (v >= R[i].v) {
            if (o + sl + 1u > cap) {
                tiku_basic_ext_error(TIKU_BASIC_ERR_GENERAL, "string too long");
                return;
            }
            memcpy(out + o, R[i].s, sl);
            o += sl;
            v -= R[i].v;
        }
    }
    out[o] = '\0';
}

#endif /* TIKU_BASIC_STRVARS_ENABLE */

/**
 * @brief Register the bundled words; idempotent.
 *
 * A registration that fails, as on a full table, is skipped.
 *
 * @note Called once, guarded, at the first BASIC session.
 */
static void
basic_ext_register_kits(void)
{
    (void)tiku_basic_register_fn("GCD",    2u, bext_gcd);
    (void)tiku_basic_register_fn("ISQRT",  1u, bext_isqrt);
    (void)tiku_basic_register_fn("BITCNT", 1u, bext_bitcnt);
    (void)tiku_basic_register_stmt("HEXPR", bext_hexpr);
#if TIKU_BASIC_STRVARS_ENABLE
    (void)tiku_basic_register_strfn("REV$",   bext_rev);
    (void)tiku_basic_register_strfn("ROMAN$", bext_roman);
#endif
}

#else  /* no registry, or bundle disabled: nothing to register */

/** @brief No registry, or the bundle is disabled: no words to register. */
static void basic_ext_register_kits(void) { }

#endif
