/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_basic_string.inl - string heap and string-expression parser.
 *
 * A bump-allocated heap backs the string variables: it is reset at each RUN
 * start and compacted when an allocation does not fit.  The whole piece is
 * gated: with strings off none of it is emitted and PRINT is numeric only.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* FORWARD DECLARATIONS                                                      */
/*---------------------------------------------------------------------------*/

/* parse_expr is the top of the grammar:
 *   parse_expr -> expr_or (OR XOR) -> expr_and (AND)
 *   -> expr_rel (= < > <= >= <>) -> expr_sum (+ -)
 *   -> expr_term (* / MOD) -> expr_unary (- + NOT) -> expr_pow (^)
 *   -> expr_prim (literal, paren, call, var, const). */
static long parse_expr(const char **p);
#if TIKU_BASIC_STRVARS_ENABLE
static long parse_cond(const char **p);
#else
#define parse_cond parse_expr
#endif

#if TIKU_BASIC_VFS_ENABLE
/* Defined in tiku_basic_stmt.inl, after their users here and in
 * expr_call(). */
static int  parse_path_literal(const char **p, char *buf, size_t cap);
static long basic_vfsread(const char *path);
#endif
#if TIKU_BASIC_NET_ENABLE && (TIKU_KITS_NET_MQTT_ENABLE + 0)
/* MQTTWAIT$ is dispatched here and implemented in tiku_basic_net.inl,
 * which is included after this file. */
static int basic_net_mqtt_wait(const char *ipstr, const char *topic,
                               long secs, char *out, size_t cap);
#endif

/*---------------------------------------------------------------------------*/
/* STRING HEAP + STRING-EXPRESSION PARSER                                    */
/*---------------------------------------------------------------------------*/

#if TIKU_BASIC_STRVARS_ENABLE

/*---------------------------------------------------------------------------*/
/* STRING-HEAP COMPACTION                                                    */
/*---------------------------------------------------------------------------*/
/*
 * The heap bump-allocates and frees nothing mid-RUN, so a loop that reassigns
 * a string -- `10 A$ = STR$(N) : N = N+1 : GOTO 10` -- leaves a dead copy on
 * every pass.  When an allocation does not fit, the heap is compacted.
 *
 * The live roots are enumerable -- the string variables A$..Z$ and the named
 * slots (basic_strvars[]), every string-array element, and the caller strings
 * saved on the SUB/LOCAL scope stack -- and strings are leaf data, so no
 * tracing and no marks in the heap are needed.  Assignment always allocates a
 * fresh copy (the RHS is evaluated into a stack buffer first) and SWAP only
 * exchanges two root pointers, so each live heap string has one root.  Live
 * strings slide down in address order, each root is rewritten to the new
 * home, and the gaps between them are reclaimed.
 */

/**
 * @brief Lowest-addressed live-string root at or above @p from, or NULL.
 *
 * Scans every root: string variables, string-array elements and saved scope
 * strings.  Calls with @p from advanced past each moved string walk the live
 * strings in ascending address order without a temporary array.
 */
static char **
basic_str_lowest_root(char *from)
{
    char    *hi   = basic_str_heap + TIKU_BASIC_STR_HEAP_BYTES;
    char   **best = NULL;
    char    *best_addr = hi;
    uint16_t i;

    for (i = 0; i < BASIC_VAR_TABLE_LEN; i++) {
        char *v = basic_strvars[i];
        if (v != NULL && v >= from && v < best_addr) {
            best = &basic_strvars[i];
            best_addr = v;
        }
    }
#if TIKU_BASIC_ARRAYS_ENABLE
    for (i = 0; i < 26u; i++) {
        basic_array_t *a = &basic_str_arrays[i];
        char         **el;
        size_t         n, k;
        if (a->data == NULL) {
            continue;
        }
        el = (char **)a->data;
        n  = (size_t)a->dim1 * (size_t)(a->dim2 ? a->dim2 : 1u);
        for (k = 0; k < n; k++) {
            char *v = el[k];
            if (v != NULL && v >= from && v < best_addr) {
                best = &el[k];
                best_addr = v;
            }
        }
    }
#endif
#if TIKU_BASIC_SUBS_ENABLE
    /* SUB param / LOCAL saved strings: a caller's shadowed string is
     * reachable only through the scope stack, so it is a root the compactor
     * relocates too. */
    for (i = 0; i < basic_scope_sp; i++) {
        if (basic_scope[i].is_str) {
            char *v = basic_scope[i].old_str;
            if (v != NULL && v >= from && v < best_addr) {
                best = &basic_scope[i].old_str;
                best_addr = v;
            }
        }
    }
#endif
    return best;
}

/**
 * @brief Reclaim dead strings: slide every live string down to fill the gaps
 *        left by reassigned/overwritten allocations, rewriting the roots.
 *
 * Afterwards basic_str_heap_pos is the compacted high-water and [0, pos) holds
 * exactly the live strings, packed.  Strings move only down, in ascending
 * address order, so a live string never overlaps a not-yet-moved one.
 */
static void
basic_str_compact(void)
{
    uint16_t write_pos = 0;
    char   **root;

    while ((root = basic_str_lowest_root(basic_str_heap + write_pos)) != NULL) {
        char  *s   = *root;
        size_t len = strlen(s) + 1u;             /* incl. NUL */
        char  *dst = basic_str_heap + write_pos;
        if (dst != s) {
            memmove(dst, s, len);
            *root = dst;
        }
        write_pos = (uint16_t)(write_pos + len);
    }
    basic_str_heap_pos = write_pos;
}

/**
 * @brief Bump-allocate a NUL-terminated copy of @p src[0..len).
 *
 * A full heap is compacted once and the allocation retried.
 *
 * @return The copy, or NULL when the live strings leave no room.
 * @note @p src must not point into the heap (callers pass a stack buffer):
 *       a compaction moves heap strings and would invalidate it.
 */
static char *
basic_str_alloc(const char *src, size_t len)
{
    char *dst;
    if ((size_t)basic_str_heap_pos + len + 1u >
        (size_t)TIKU_BASIC_STR_HEAP_BYTES) {
        basic_str_compact();                     /* reclaim + retry once */
        if ((size_t)basic_str_heap_pos + len + 1u >
            (size_t)TIKU_BASIC_STR_HEAP_BYTES) {
            return NULL;                     /* live strings fill the heap */
        }
    }
    dst = basic_str_heap + basic_str_heap_pos;
    if (len > 0u) memcpy(dst, src, len);
    dst[len] = '\0';
    basic_str_heap_pos = (uint16_t)(basic_str_heap_pos + len + 1u);
    return dst;
}

/**
 * @brief 1 when the cursor sits on the start of a string expression.
 *
 * Matches a `"..."` literal, a string variable (A$, NAME$) or array element
 * (A$(...)), or a string function, spelled or crunched, whose name ends in
 * '$'.  Callers use it to choose between the string and numeric grammars.
 */
static int
peek_string_expr(const char *p)
{
    while (*p == ' ' || *p == '\t') p++;
    if (*p == '"') return 1;
    /* A crunched string-function token (spelling ends in '$'). */
    {
        uint8_t b = (uint8_t)*p;
        if (b >= BASIC_TOK_BASE && b < BASIC_TOK_BASE + BASIC_TOK_N) {
            const char *s = basic_tok_tab[b - BASIC_TOK_BASE];
            return s[strlen(s) - 1u] == '$';
        }
    }
    /* A$..Z$ -- single letter then `$`, then a non-word char. */
    if (is_alpha(*p) && *(p + 1) == '$' && !is_word_cont(*(p + 2))) {
        return 1;
    }
    /* A$(...) -- string array element access. */
    if (is_alpha(*p) && *(p + 1) == '$' && *(p + 2) == '(') {
        return 1;
    }
    /* String-returning function keywords end with `$`. Scan a leading
     * identifier and check the trailing char. */
    if (is_alpha(*p)) {
        const char *q = p;
        while (is_word_cont(*q)) q++;
        if (*q == '$') return 1;
    }
    return 0;
}

static int parse_strexpr(const char **p, char *out, size_t cap);

/**
 * @brief Resolve a reader's source argument to a (pointer, length) pair.
 *
 * `#n` (a FETCH target) yields big buffer n in place, so a reply longer than
 * STR_BUF_CAP stays readable; anything else is a string expression parsed
 * into @p stackbuf.  JSON$, LINE$, BETWEEN$ and LEN(#n) read their source so.
 *
 * @return 0 with @p op and @p olen set, -1 on error.
 */
static int
parse_str_ref(const char **p, const char **op, size_t *olen,
              char *stackbuf, size_t cap)
{
    skip_ws(p);
#if TIKU_BASIC_BIGBUF_COUNT > 0
    if (cur_peek(p) == '#') {
        long n;
        cur_advance(p);
        n = parse_expr(p);
        if (basic_error) return -1;
        if (n < 0 || n >= TIKU_BASIC_BIGBUF_COUNT || basic_bigbuf[n] == NULL) {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "bad #buffer");
            return -1;
        }
        *op = basic_bigbuf[n];
        *olen = basic_biglen[n];
        return 0;
    }
#endif
    if (parse_strexpr(p, stackbuf, cap) != 0) return -1;
    *op = stackbuf;
    *olen = strlen(stackbuf);
    return 0;
}

#if TIKU_BASIC_JSON_ENABLE
/**
 * @brief JSON$ core: follow dotted @p path through @p json, render the scalar.
 *
 * The path holds object keys and array indices ("choices.0.message.content").
 * Strings are un-escaped, numbers and booleans become text; null, a missing
 * path or a non-scalar target yield "".  Wraps the codec/json pull-parser.
 *
 * @return 0 when the path resolved, -1 when it did not or the JSON is bad.
 */
static int
basic_json_extract(const char *json, uint16_t jlen, const char *path,
                   char *out, size_t cap)
{
    tiku_kits_codec_json_reader_t r;
    tiku_kits_codec_json_tok_t t, vt = TIKU_KITS_CODEC_JSON_TOK_END;
    const char *seg = path;
    out[0] = '\0';
    tiku_kits_codec_json_reader_init(&r, (const uint8_t *)json, jlen);
    for (;;) {
        size_t sl = 0, k;
        int is_idx, last;
        while (seg[sl] && seg[sl] != '.') sl++;
        is_idx = (sl > 0);
        for (k = 0; k < sl; k++) if (seg[k] < '0' || seg[k] > '9') { is_idx = 0; break; }
        last = (seg[sl] == '\0');
        if (tiku_kits_codec_json_next_token(&r, &t) != TIKU_KITS_CODEC_OK) return -1;
        if (t == TIKU_KITS_CODEC_JSON_TOK_LBRACE) {
            for (;;) {                          /* object: find key == seg */
                const char *ks; uint16_t kl;
                if (tiku_kits_codec_json_next_token(&r, &t) != TIKU_KITS_CODEC_OK) return -1;
                /* Not a key: the object ended or is malformed. */
                if (t != TIKU_KITS_CODEC_JSON_TOK_STRING) return -1;
                tiku_kits_codec_json_token_string(&r, &ks, &kl);
                if (tiku_kits_codec_json_next_token(&r, &t) != TIKU_KITS_CODEC_OK ||
                    t != TIKU_KITS_CODEC_JSON_TOK_COLON) return -1;
                if ((size_t)kl == sl && memcmp(ks, seg, sl) == 0) break;
                if (tiku_kits_codec_json_skip_value(&r) != TIKU_KITS_CODEC_OK) return -1;
                if (tiku_kits_codec_json_next_token(&r, &t) != TIKU_KITS_CODEC_OK) return -1;
                /* No comma: the object ended without the key. */
                if (t != TIKU_KITS_CODEC_JSON_TOK_COMMA) return -1;
            }
        } else if (t == TIKU_KITS_CODEC_JSON_TOK_LBRACKET) {
            long idx = 0, i;                     /* array: index seg */
            if (!is_idx) return -1;
            for (k = 0; k < sl; k++) idx = idx * 10 + (seg[k] - '0');
            for (i = 0; i < idx; i++) {
                if (tiku_kits_codec_json_skip_value(&r) != TIKU_KITS_CODEC_OK) return -1;
                if (tiku_kits_codec_json_next_token(&r, &t) != TIKU_KITS_CODEC_OK) return -1;
                /* No comma: the index is past the end. */
                if (t != TIKU_KITS_CODEC_JSON_TOK_COMMA) return -1;
            }
        } else {
            return -1;                       /* path descends into a scalar */
        }
        if (last) {
            if (tiku_kits_codec_json_next_token(&r, &vt) != TIKU_KITS_CODEC_OK) return -1;
            break;
        }
        seg += sl + 1;
    }
    if (vt == TIKU_KITS_CODEC_JSON_TOK_STRING) {
        const char *s; uint16_t slen; size_t o = 0, i = 0;
        tiku_kits_codec_json_token_string(&r, &s, &slen);
        while (i < slen && o + 1u < cap) {       /* un-escape */
            char c = s[i++];
            if (c == '\\' && i < slen) {
                char e = s[i++];
                switch (e) {
                case 'n': c = '\n'; break;  case 'r': c = '\r'; break;
                case 't': c = '\t'; break;  case 'b': c = '\b'; break;
                case 'f': c = '\f'; break;  case '/': c = '/';  break;
                case '"': c = '"';  break;  case '\\': c = '\\'; break;
                case 'u': {
                    unsigned v = 0; int kk;
                    if (i + 4u <= slen) {
                        for (kk = 0; kk < 4; kk++) {
                            char h = s[i + kk];
                            unsigned d = (h <= '9') ? (unsigned)(h - '0')
                                                    : (unsigned)((h | 0x20) - 'a' + 10);
                            v = v * 16u + d;
                        }
                        i += 4;
                        c = (v < 128u) ? (char)v : '?';
                    } else c = '?';
                    break;
                }
                default: c = e; break;
                }
            }
            out[o++] = c;
        }
        out[o] = '\0';
        return 0;
    }
    if (vt == TIKU_KITS_CODEC_JSON_TOK_NUMBER) {
        int32_t iv; char tmp[16]; int ti = 0; size_t oo = 0; long v;
        tiku_kits_codec_json_token_int(&r, &iv);
        v = (long)iv;
        if (v < 0) { if (oo + 1u < cap) out[oo++] = '-'; v = -v; }
        do { tmp[ti++] = (char)('0' + (int)(v % 10)); v /= 10; } while (v && ti < 15);
        while (ti > 0 && oo + 1u < cap) out[oo++] = tmp[--ti];
        out[oo] = '\0';
        return 0;
    }
    if (vt == TIKU_KITS_CODEC_JSON_TOK_TRUE  && cap > 4u) { memcpy(out, "true", 5);  return 0; }
    if (vt == TIKU_KITS_CODEC_JSON_TOK_FALSE && cap > 5u) { memcpy(out, "false", 6); return 0; }
    out[0] = '\0';                           /* null / object / array -> "" */
    return 0;
}
#endif /* TIKU_BASIC_JSON_ENABLE */

#if TIKU_BASIC_CRYPTO_ENABLE
/**
 * @brief Encode @p n bytes as 2n lowercase hex digits and a NUL in @p out.
 *
 * SHA256$ and HMAC$ return their digests as hex text, since raw bytes cannot
 * survive a NUL-terminated string.
 *
 * @note @p out must hold 2n+1 bytes.
 */
static void
basic_hex_encode(const uint8_t *src, size_t n, char *out)
{
    static const char hexd[] = "0123456789abcdef";
    size_t i;
    for (i = 0; i < n; i++) {
        out[2 * i]     = hexd[(src[i] >> 4) & 0x0F];
        out[2 * i + 1] = hexd[src[i] & 0x0F];
    }
    out[2 * n] = '\0';
}
#endif

#if TIKU_BASIC_SEAL_ENABLE
#define SEAL_NONCE     12u
#define SEAL_TAG       16u

/**
 * @brief SEAL$ and OPEN$, from the "(" on.
 *
 * A sealed text is the Base64 of a random nonce, the text in AES-256-GCM and
 * the tag.  The AES key is HMAC-SHA256 of "TikuBASIC SEAL$" under key$, so
 * any computer that has key$ can read it.
 */
static int
basic_seal(const char **p, char *out, size_t cap, int open)
{
    uint8_t  raw[TIKU_BASIC_STR_BUF_CAP], aes[32];
    uint8_t *text = raw + SEAL_NONCE;
    tiku_crypto_key_t key = { aes, sizeof aes };
    tiku_crypto_msg_t m = { raw, SEAL_NONCE, NULL, 0u, text, text, 0u };
    uint16_t n = 0u;
    int rc;

    out[0] = '\0';
    skip_ws(p);
    if (cur_peek(p) != '(') goto paren;
    cur_advance(p);
    if (parse_strexpr(p, (char *)raw, sizeof raw) != 0) return -1;
    if (raw[0] == 0u) {
        basic_throw(TIKU_BASIC_ERR_GENERAL, "empty key");
        return -1;
    }
    (void)tiku_crypto_hmac(TIKU_CRYPTO_SHA256, raw, strlen((char *)raw),
                           "TikuBASIC SEAL$", 15u, aes);
    skip_ws(p);
    if (cur_peek(p) != ',') {
        basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected");
        return -1;
    }
    cur_advance(p);
    if (open) {
        if (parse_strexpr(p, out, cap) != 0) return -1;
    } else if (parse_strexpr(p, (char *)text,
                             sizeof raw - SEAL_NONCE - SEAL_TAG) != 0) {
        return -1;
    }
    skip_ws(p);
    if (cur_peek(p) != ')') goto paren;
    cur_advance(p);

    if (!open) {
        m.len = strlen((char *)text);
        rc = tiku_crypto_random(raw, SEAL_NONCE);
        if (rc == TIKU_CRYPTO_OK) {
            rc = tiku_crypto_aead_seal(TIKU_CRYPTO_AES_GCM, &key, &m,
                                       text + m.len, SEAL_TAG);
        }
        if (rc != TIKU_CRYPTO_OK) {
            basic_throw(TIKU_BASIC_ERR_IO, "no random numbers");
            return -1;
        }
        if (tiku_kits_crypto_base64_encode(raw,
                (uint16_t)(SEAL_NONCE + m.len + SEAL_TAG), out,
                (uint16_t)cap, NULL) != TIKU_KITS_CRYPTO_OK) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        return 0;
    }
    rc = tiku_kits_crypto_base64_decode(out, (uint16_t)strlen(out), raw,
                                        sizeof raw, &n);
    out[0] = '\0';
    m.len = (size_t)n - SEAL_NONCE - SEAL_TAG;
    if (rc != TIKU_KITS_CRYPTO_OK || n < SEAL_NONCE + SEAL_TAG ||
        m.len >= cap ||
        tiku_crypto_aead_open(TIKU_CRYPTO_AES_GCM, &key, &m, text + m.len,
                              SEAL_TAG) != TIKU_CRYPTO_OK) {
        basic_throw(TIKU_BASIC_ERR_GENERAL, "not sealed with this key");
        return -1;
    }
    memcpy(out, text, m.len);
    out[m.len] = '\0';
    return 0;

paren:
    basic_throw(TIKU_BASIC_ERR_SYNTAX, "'(' or ')' expected");
    return -1;
}
#endif /* TIKU_BASIC_SEAL_ENABLE */

/**
 * @brief Parse one string atom: a literal, a variable or a string function.
 *
 * The builtin string functions match before the bare variable lookup, so a
 * name that could be either is the function.
 *
 * @return 0 with the NUL-terminated result in @p out (@p cap bytes), -1 on
 *         error.
 */
static int
parse_strprim(const char **p, char *out, size_t cap)
{
    skip_ws(p);

    /* Literal "..." with backslash escapes (print_escape()). */
    if (cur_peek(p) == '"') {
        size_t n = 0;
        cur_advance(p);
        while (cur_peek(p) != '\0' && cur_peek(p) != '"') {
            char ch;
            if (cur_peek(p) == '\\' && cur_peek_at(p, 1) != '\0') {
                ch = print_escape(cur_peek_at(p, 1));
                cur_skip(p, 2);
            } else {
                ch = cur_peek(p);
                cur_advance(p);
            }
            if (n + 1u >= cap) {
                basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                return -1;
            }
            out[n++] = ch;
        }
        if (cur_peek(p) == '"') cur_advance(p);
        out[n] = '\0';
        return 0;
    }

#if TIKU_BASIC_ARRAYS_ENABLE
    /* String array element: A$(i) or A$(i, j). Check before scalar
     * A$ because both start with `letter $`; the array form has `(`
     * as the next char, which is not a word_cont, so the scalar
     * check would otherwise accept it. */
    if (is_alpha(cur_peek(p)) && cur_peek_at(p, 1) == '$' && cur_peek_at(p, 2) == '(') {
        char    c   = (char)to_upper(cur_peek(p));
        uint8_t idx = (uint8_t)(c - 'A');
        long    off;
        const char *v;
        cur_skip(p, 3);
        off = parse_array_index(p, &basic_str_arrays[idx], c);
        if (basic_error) return -1;
        v = ((char **)basic_str_arrays[idx].data)[off];
        if (v == NULL) v = "";
        if (strlen(v) + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        strcpy(out, v);
        return 0;
    }
#endif
    /* LEFT$(s, n), RIGHT$(s, n), MID$(s, i [, n]). */
    if (match_kw(p, "LEFT$")) {
        char src[TIKU_BASIC_STR_BUF_CAP];
        long n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') { basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1; }
        cur_advance(p);
        n = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (n < 0) n = 0;
        {
            size_t srclen = strlen(src);
            if ((size_t)n > srclen) n = (long)srclen;
            if ((size_t)n + 1u > cap) {
                basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                return -1;
            }
            memcpy(out, src, (size_t)n);
            out[n] = '\0';
        }
        return 0;
    }
    if (match_kw(p, "RIGHT$")) {
        char src[TIKU_BASIC_STR_BUF_CAP];
        long n;
        size_t srclen, start;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') { basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1; }
        cur_advance(p);
        n = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (n < 0) n = 0;
        srclen = strlen(src);
        if ((size_t)n > srclen) n = (long)srclen;
        start = srclen - (size_t)n;
        if ((size_t)n + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        memcpy(out, src + start, (size_t)n);
        out[n] = '\0';
        return 0;
    }
    if (match_kw(p, "MID$")) {
        char src[TIKU_BASIC_STR_BUF_CAP];
        long start_1, take = -1;          /* 1-based start, -1 = "rest" */
        size_t srclen, s0;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') { basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1; }
        cur_advance(p);
        start_1 = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) == ',') {
            cur_advance(p);
            take = parse_expr(p);
            if (basic_error) return -1;
            skip_ws(p);
        }
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        srclen = strlen(src);
        if (start_1 < 1) start_1 = 1;
        s0 = (size_t)(start_1 - 1);
        if (s0 > srclen) s0 = srclen;
        if (take < 0 || (size_t)take > srclen - s0) take = (long)(srclen - s0);
        if ((size_t)take + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        memcpy(out, src + s0, (size_t)take);
        out[take] = '\0';
        return 0;
    }
    /* UPPER$(s$) / LOWER$(s$) -- ASCII case fold (leaves non-letters, incl.
     * UTF-8 multibyte bytes, untouched). */
    {
        int case_up = 0;                    /* 1 = upper, 2 = lower */
        if (match_kw(p, "UPPER$")) case_up = 1;
        else if (match_kw(p, "LOWER$")) case_up = 2;
        if (case_up) {
            char src[TIKU_BASIC_STR_BUF_CAP];
            size_t i, n;
            skip_ws(p);
            if (cur_peek(p) != '(') goto fn_paren_err;
            cur_advance(p);
            if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
            skip_ws(p);
            if (cur_peek(p) != ')') goto fn_paren_err;
            cur_advance(p);
            n = strlen(src);
            if (n + 1u > cap) {
                basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                return -1;
            }
            for (i = 0; i < n; i++) {
                char c = src[i];
                if (case_up == 1 && c >= 'a' && c <= 'z') c = (char)(c - ('a' - 'A'));
                else if (case_up == 2 && c >= 'A' && c <= 'Z') c = (char)(c + ('a' - 'A'));
                out[i] = c;
            }
            out[n] = '\0';
            return 0;
        }
    }
    if (match_kw(p, "TRIM$")) {
        /* TRIM$(s$) -- strip leading + trailing ASCII whitespace. */
        char src[TIKU_BASIC_STR_BUF_CAP];
        size_t a, b, n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        n = strlen(src);
        a = 0;
        while (a < n && (src[a] == ' ' || src[a] == '\t' ||
                         src[a] == '\r' || src[a] == '\n')) a++;
        b = n;
        while (b > a && (src[b - 1] == ' ' || src[b - 1] == '\t' ||
                         src[b - 1] == '\r' || src[b - 1] == '\n')) b--;
        if ((b - a) + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        memcpy(out, src + a, b - a);
        out[b - a] = '\0';
        return 0;
    }
    if (match_kw(p, "WORD$")) {
        /* WORD$(s$, n [, delim$]) -- the nth field (1-based) of s$, split on
         * any char in delim$ (default: whitespace). Empty runs are skipped, so
         * "a,,b" split on "," has fields "a" and "b". Out of range -> "". */
        char src[TIKU_BASIC_STR_BUF_CAP], delim[TIKU_BASIC_STR_BUF_CAP];
        long idx;
        const char *dl;
        size_t i, srclen, tstart = 0, tlen = 0;
        long w = 0;
        int in_tok = 0, found = 0, dgiven = 0;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') { basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1; }
        cur_advance(p);
        idx = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) == ',') {
            cur_advance(p);
            if (parse_strexpr(p, delim, sizeof(delim)) != 0) return -1;
            dgiven = 1;
            skip_ws(p);
        }
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        dl = (dgiven && delim[0]) ? delim : " \t\r\n";
        srclen = strlen(src);
        for (i = 0; i <= srclen && !found; i++) {
            int is_delim = (i == srclen) ? 1 : (strchr(dl, src[i]) != NULL);
            if (!is_delim) {
                if (!in_tok) { in_tok = 1; tstart = i; tlen = 0; }
                tlen++;
            } else if (in_tok) {
                in_tok = 0;
                w++;
                if (w == idx) found = 1;
            }
        }
        if (found && idx >= 1) {
            if (tlen + 1u > cap) {
                basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                return -1;
            }
            memcpy(out, src + tstart, tlen);
            out[tlen] = '\0';
        } else {
            out[0] = '\0';
        }
        return 0;
    }
    if (match_kw(p, "REPLACE$")) {
        /* REPLACE$(s$, from$, to$) -- replace every occurrence of from$ with
         * to$.  An empty from$ returns s$ unchanged. */
        char src[TIKU_BASIC_STR_BUF_CAP];
        char from[TIKU_BASIC_STR_BUF_CAP], to[TIKU_BASIC_STR_BUF_CAP];
        size_t fl, tl, srclen, i = 0, o = 0;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') { basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1; }
        cur_advance(p);
        if (parse_strexpr(p, from, sizeof(from)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') { basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1; }
        cur_advance(p);
        if (parse_strexpr(p, to, sizeof(to)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        fl = strlen(from); tl = strlen(to); srclen = strlen(src);
        while (i < srclen) {
            if (fl > 0 && i + fl <= srclen && memcmp(src + i, from, fl) == 0) {
                if (o + tl + 1u > cap) {
                    basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                    return -1;
                }
                memcpy(out + o, to, tl); o += tl; i += fl;
            } else {
                if (o + 2u > cap) {
                    basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                    return -1;
                }
                out[o++] = src[i++];
            }
        }
        out[o] = '\0';
        return 0;
    }
    if (match_kw(p, "LINE$")) {
        /* LINE$(s$, n) -- the nth 1-based line (split on \n; a trailing \r is
         * dropped so CRLF text works). Empty lines are counted (unlike WORD$);
         * out of range -> "". */
        char src[TIKU_BASIC_STR_BUF_CAP];
        const char *S; size_t SL;
        long idx, ln = 1;
        size_t i, srclen, lstart = 0, llen = 0;
        int found = 0;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_str_ref(p, &S, &SL, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        idx = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        srclen = SL;
        for (i = 0; ; i++) {
            if (i == srclen || S[i] == '\n') {
                if (ln == idx) { found = 1; llen = i - lstart; break; }
                if (i == srclen) break;
                ln++;
                lstart = i + 1;
            }
        }
        if (!found) { out[0] = '\0'; return 0; }
        if (llen > 0 && S[lstart + llen - 1] == '\r') llen--;
        if (llen + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long"); return -1;
        }
        memcpy(out, S + lstart, llen);
        out[llen] = '\0';
        return 0;
    }
    if (match_kw(p, "BETWEEN$")) {
        /* BETWEEN$(s$, a$, b$) -- text between the first a$ and the next b$
         * after it (empty a$ = from start, empty b$ = to end). Either marker
         * absent -> "". */
        char src[TIKU_BASIC_STR_BUF_CAP], am[128], bm[128];
        const char *sa, *sb, *S;
        size_t alen, blen, rlen, SL;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_str_ref(p, &S, &SL, src, sizeof(src)) != 0) return -1;
        (void)SL;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        if (parse_strexpr(p, am, sizeof(am)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        if (parse_strexpr(p, bm, sizeof(bm)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        alen = strlen(am); blen = strlen(bm);
        if (alen == 0) {
            sa = S;
        } else {
            sa = strstr(S, am);
            if (sa == NULL) { out[0] = '\0'; return 0; }
            sa += alen;
        }
        if (blen == 0) {
            sb = sa + strlen(sa);
        } else {
            sb = strstr(sa, bm);
            if (sb == NULL) { out[0] = '\0'; return 0; }
        }
        rlen = (size_t)(sb - sa);
        if (rlen + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long"); return -1;
        }
        memcpy(out, sa, rlen);
        out[rlen] = '\0';
        return 0;
    }
#if TIKU_BASIC_JSON_ENABLE
    if (match_kw(p, "JSON$")) {
        /* JSON$(json$, path$) -- extract a scalar by dotted path (object keys +
         * array indices), e.g. JSON$(R$, "choices.0.message.content"). Missing
         * key / out-of-range index / non-scalar target -> "". */
        char src[TIKU_BASIC_STR_BUF_CAP], jpath[TIKU_BASIC_STR_BUF_CAP];
        const char *jsrc; size_t jslen;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_str_ref(p, &jsrc, &jslen, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') { basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1; }
        cur_advance(p);
        if (parse_strexpr(p, jpath, sizeof(jpath)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        (void)basic_json_extract(jsrc, (uint16_t)jslen, jpath, out, cap);
        return 0;
    }
#endif
    if (match_kw(p, "STRIP$")) {
        /* STRIP$(html$) -- render HTML to plain text (tags/scripts removed,
         * entities decoded). Bounded by the string scratch (STR_BUF_CAP). */
        char src[TIKU_BASIC_STR_BUF_CAP];
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        basic_html_render(src, out, cap);
        return 0;
    }
    if (match_kw(p, "CHR$")) {
        long v;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        v = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (cap < 2u) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        out[0] = (char)(v & 0xFF);
        out[1] = '\0';
        return 0;
    }
    /* INKEY$ -- non-blocking single-key read (no parens).  Returns the
     * pending input character as a 1-char string, or "" if none is waiting.
     * The non-blocking complement to INPUT. */
    if (match_kw(p, "INKEY$")) {
        if (cap < 2u) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        if (tiku_shell_io_rx_ready()) {
            out[0] = (char)tiku_shell_io_getc();
            out[1] = '\0';
        } else {
            out[0] = '\0';
        }
        return 0;
    }
    if (match_kw(p, "STR$")) {
        long v;
        int  n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        v = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        n = snprintf(out, cap, "%ld", v);
        if (n < 0 || (size_t)n >= cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        return 0;
    }
    /* HEX$(n) -- 32-bit two's-complement hex without leading zeros.
     * Examples: HEX$(255) = "FF", HEX$(-1) = "FFFFFFFF". */
    if (match_kw(p, "HEX$")) {
        long v;
        int  n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        v = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        n = snprintf(out, cap, "%lX", (unsigned long)v & 0xFFFFFFFFu);
        if (n < 0 || (size_t)n >= cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        return 0;
    }
#if TIKU_BASIC_RTC_ENABLE && (TIKU_KIT_TIME_ENABLE + 0)
    /* DATE$() -- "YYYY-MM-DD" (UTC) from the wall clock; 0-arg-with-parens.
     * Reads 1970-01-01 until the RTC is set (via SETTIME or NTP). */
    if (match_kw(p, "DATE$")) {
        tiku_kits_time_tm_t tm;
        int n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        (void)tiku_kits_time_to_tm(
            (tiku_kits_time_unix_t)tiku_rtc_get_seconds(), &tm);
        n = snprintf(out, cap, "%04u-%02u-%02u",
                     (unsigned)tm.year, (unsigned)tm.month, (unsigned)tm.day);
        if (n < 0 || (size_t)n >= cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        return 0;
    }
    /* TIME$() -- "HH:MM:SS" (UTC) from the wall clock. */
    if (match_kw(p, "TIME$")) {
        tiku_kits_time_tm_t tm;
        int n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        (void)tiku_kits_time_to_tm(
            (tiku_kits_time_unix_t)tiku_rtc_get_seconds(), &tm);
        n = snprintf(out, cap, "%02u:%02u:%02u",
                     (unsigned)tm.hour, (unsigned)tm.minute, (unsigned)tm.second);
        if (n < 0 || (size_t)n >= cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        return 0;
    }
#endif
    /* BIN$(n) -- 32-bit binary, leading zeros stripped (but at least
     * one digit). Examples: BIN$(10) = "1010", BIN$(0) = "0",
     * BIN$(-1) = "11111111111111111111111111111111". */
    if (match_kw(p, "BIN$")) {
        long v;
        unsigned long u;
        char buf[33];
        int  i, start = 0;
        size_t need;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        v = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        u = (unsigned long)v & 0xFFFFFFFFu;
        for (i = 0; i < 32; i++) {
            buf[i] = (char)('0' + (int)((u >> (31 - i)) & 1u));
        }
        buf[32] = '\0';
        while (buf[start] == '0' && buf[start + 1] != '\0') start++;
        need = (size_t)(32 - start) + 1u;
        if (need > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        memcpy(out, buf + start, need);
        return 0;
    }
#if TIKU_BASIC_FIXED_ENABLE
    /* FSTR$(x) -- format a Q.3 integer as decimal: 1500 -> "1.500".
     * Matches the scale of the literal parser and FMUL / FDIV. */
    if (match_kw(p, "FSTR$")) {
        long v, ipart, frac;
        int  neg = 0;
        int  n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        v = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (v < 0) { neg = 1; v = -v; }
        ipart = v / TIKU_BASIC_FIXED_SCALE;
        frac  = v % TIKU_BASIC_FIXED_SCALE;
        n = snprintf(out, cap, "%s%ld.%03ld",
                     neg ? "-" : "", ipart, frac);
        if (n < 0 || (size_t)n >= cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        return 0;
    }
#endif
#if TIKU_BASIC_VFS_ENABLE
    /* VFSREAD$("path") -- read a VFS node and return its raw text.
     * Trailing whitespace is stripped (most read callbacks emit
     * "value\n"). Pairs with VFSREAD() for nodes whose value is a
     * string (e.g. /sys/device/name, /sys/init/<n>/name,
     * /proc/<n>/name). */
    if (match_kw(p, "VFSREAD$")) {
        char path[48];
        int n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_path_literal(p, path, sizeof(path)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        n = tiku_vfs_read(path, out, cap - 1u);
        if (n < 0) {
            basic_throwf(TIKU_BASIC_ERR_IO, "VFS read failed: %s (%s)", path, tiku_vfs_strerror(n));
            return -1;
        }
        if ((size_t)n >= cap) n = (int)cap - 1;
        out[n] = '\0';
        while (n > 0 &&
               (out[n - 1] == '\n' || out[n - 1] == '\r' ||
                out[n - 1] == ' '  || out[n - 1] == '\t')) {
            out[--n] = '\0';
        }
        return 0;
    }
#endif
#if TIKU_BASIC_FILE_ENABLE
    /* FREAD$("path") -- a whole file or VFS node as a string, truncated to
     * cap - 1 bytes; a missing file reads as "".  The content stays verbatim,
     * newlines included (VFSREAD$ strips trailing whitespace). */
    if (match_kw(p, "FREAD$")) {
        char path[48];
        int  n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_path_literal(p, path, sizeof(path)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        n = tiku_vfs_read(path, out, cap - 1u);
        if (n < 0) n = 0;                       /* missing file -> "" */
        if ((size_t)n >= cap) n = (int)cap - 1;
        out[n] = '\0';
        return 0;
    }
#endif
#if TIKU_BASIC_BLE_ENABLE && TIKU_BLE_SERIAL_PRESENT
    /* BLEGET$() -- pop any bytes a connected central has written (up to
     * the string buffer), "" if none.  Polls the BLE stack, so a BLEGET$() poll
     * loop keeps the link serviced.  0-arg-with-parens. */
    if (match_kw(p, "BLEGET$")) {
        int n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p); skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        n = tiku_ble_serial_recv((uint8_t *)out, (uint16_t)(cap - 1u));
        if (n < 0) n = 0;
        out[n] = '\0';
        return 0;
    }
#endif
#if TIKU_BASIC_BLE_ENABLE && TIKU_BLE_ADV_PRESENT
    /* BLESEEN$(i) -- the observer table's i-th report (0-based) as
     * "AA:BB:CC:DD:EE:FF,rssi,name"; "" past the end.  Non-blocking:
     * reads the table BLEOBSERVE fills in the background (it persists
     * after the observer stops).  Pair with BLESEEN() to iterate. */
    if (match_kw(p, "BLESEEN$")) {
        tiku_ble_adv_report_t r;
        long idx;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        idx = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (idx < 0 || idx > 255 ||
            !tiku_ble_adv_observe_get((uint8_t)idx, &r)) {
            out[0] = '\0';
            return 0;
        }
        (void)snprintf(out, cap, "%02X:%02X:%02X:%02X:%02X:%02X,%d,%s",
                       r.addr[5], r.addr[4], r.addr[3],
                       r.addr[2], r.addr[1], r.addr[0],
                       (int)r.rssi, r.name);
        return 0;
    }
    /* BLESCAN$(secs) -- passive scan of the BLE advertising channels for
     * `secs` seconds (clamped 1..20); returns "AA:BB:CC:DD:EE:FF,rssi,name;"
     * per distinct device heard, in discovery order.  It blocks for the scan
     * and kicks the watchdog, as HTTPGET$ does. */
    if (match_kw(p, "BLESCAN$")) {
        tiku_ble_adv_report_t reps[8];
        long secs;
        int n, i;
        size_t o = 0u;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        secs = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (secs < 1) secs = 1;
        if (secs > 20) secs = 20;
        n = tiku_ble_adv_scan(reps, 8u, (uint16_t)(secs * 1000L));
        for (i = 0; i < n; i++) {
            int w = snprintf(&out[o], cap - o,
                             "%02X:%02X:%02X:%02X:%02X:%02X,%d,%s;",
                             reps[i].addr[5], reps[i].addr[4],
                             reps[i].addr[3], reps[i].addr[2],
                             reps[i].addr[1], reps[i].addr[0],
                             (int)reps[i].rssi, reps[i].name);
            if (w < 0 || (size_t)w >= cap - o) {
                break;                        /* buffer full -> truncate     */
            }
            o += (size_t)w;
        }
        out[o] = '\0';
        return 0;
    }
#endif
#if TIKU_BASIC_NET_ENABLE
    /* IPADDR$() -- the device's current IPv4 as "a.b.c.d" (empty if no
     * link/lease). 0-arg-with-parens. */
    if (match_kw(p, "IPADDR$")) {
        const uint8_t *a;
        int n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p); skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        a = tiku_kits_net_ipv4_get_addr();
        if (a == (const uint8_t *)0) { out[0] = '\0'; return 0; }
        n = snprintf(out, cap, "%u.%u.%u.%u",
                     (unsigned)a[0], (unsigned)a[1], (unsigned)a[2], (unsigned)a[3]);
        if (n < 0 || (size_t)n >= cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        return 0;
    }
#if (TIKU_KITS_NET_HTTP_ENABLE + 0)
    /* HTTPGET$("host", "path") -- HTTPS GET through basic_https_get(): DNS,
     * TCP and certificate-validated TLS to an https server, returning the raw
     * response (status line, headers and body) capped at the string buffer.
     * The call drives the net stack itself (WiFi RX drain + TCP timers) so the
     * console keeps running; HTTPSTATUS() returns the parsed status code. */
    if (match_kw(p, "HTTPGET$")) {
        char host[TIKU_BASIC_HTTP_HOST_MAX], path[TIKU_BASIC_HTTP_PATH_MAX];
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_path_literal(p, host, sizeof(host)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        if (parse_path_literal(p, path, sizeof(path)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        /* On failure out[], a shared string buffer, can hold an earlier
         * string operation's bytes or an unterminated partial reply, so a
         * failed fetch returns the empty string. */
        if (basic_https_get("GET", host, path, NULL, NULL, out, cap) < 0) {
            out[0] = '\0';
        }
        return 0;
    }
    /* HTTPPOST$("host","path", body$ [, ctype$]) -- HTTPS POST body$ (default
     * Content-Type application/json) through the same client, returning the
     * raw response like HTTPGET$.  Set Authorization or other headers first
     * with HTTPHEADER.  FETCH drops the header block, so JSON$ can parse #n. */
    if (match_kw(p, "HTTPPOST$")) {
        char host[TIKU_BASIC_HTTP_HOST_MAX], path[TIKU_BASIC_HTTP_PATH_MAX],
             ctype[TIKU_BASIC_HTTP_CTYPE_MAX];
        char body[TIKU_BASIC_STR_BUF_CAP];
        int have_ct = 0;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_path_literal(p, host, sizeof(host)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        if (parse_path_literal(p, path, sizeof(path)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        if (parse_strexpr(p, body, sizeof(body)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) == ',') {                   /* optional content-type */
            cur_advance(p);
            if (parse_strexpr(p, ctype, sizeof(ctype)) != 0) return -1;
            have_ct = 1;
            skip_ws(p);
        }
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (basic_https_get("POST", host, path, body,
                            have_ct ? ctype : NULL, out, cap) < 0) {
            out[0] = '\0';           /* same shared-buffer hazard as HTTPGET$ */
        }
        return 0;
    }
#endif
#if (TIKU_KITS_NET_MQTT_ENABLE + 0)
    /* MQTTWAIT$("broker_ip", "topic", secs) -- the inbound dual of
     * MQTTPUB: subscribe and block up to `secs` for one PUBLISH, then
     * return its payload ("" on timeout), e.g.
     * LET C$ = MQTTWAIT$(B$, "cmd/dev1", 30).  A link failure raises
     * ERR() = 6 (NET), which an ON ERROR handler can retry. */
    if (match_kw(p, "MQTTWAIT$")) {
        char host[20], topic[48];
        long secs;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_path_literal(p, host, sizeof(host)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        if (parse_path_literal(p, topic, sizeof(topic)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        secs = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        (void)basic_net_mqtt_wait(host, topic, secs, out, cap);
        return 0;
    }
#endif
#endif

    /* UCASE$(s) / LCASE$(s) -- ASCII case conversion. */
    {
        int  upper = 0;
        int  matched = 0;
        if (match_kw(p, "UCASE$"))      { upper = 1; matched = 1; }
        else if (match_kw(p, "LCASE$")) { upper = 0; matched = 1; }
        if (matched) {
            char tmp[TIKU_BASIC_STR_BUF_CAP];
            int  i;
            skip_ws(p);
            if (cur_peek(p) != '(') goto fn_paren_err;
            cur_advance(p);
            if (parse_strexpr(p, tmp, sizeof(tmp)) != 0) return -1;
            skip_ws(p);
            if (cur_peek(p) != ')') goto fn_paren_err;
            cur_advance(p);
            for (i = 0; tmp[i] != '\0' && (size_t)i + 1u < cap; i++) {
                char c = tmp[i];
                if (upper && c >= 'a' && c <= 'z') {
                    c = (char)(c - 32);
                } else if (!upper && c >= 'A' && c <= 'Z') {
                    c = (char)(c + 32);
                }
                out[i] = c;
            }
            if ((size_t)i >= cap) {
                basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                return -1;
            }
            out[i] = '\0';
            return 0;
        }
    }
    /* LTRIM$(s) / RTRIM$(s) -- strip leading / trailing whitespace
     * (space / tab / CR / LF).  Whitespace inside the string is
     * preserved. */
    {
        int  leading = 0;
        int  matched = 0;
        if (match_kw(p, "LTRIM$"))      { leading = 1; matched = 1; }
        else if (match_kw(p, "RTRIM$")) { leading = 0; matched = 1; }
        if (matched) {
            char tmp[TIKU_BASIC_STR_BUF_CAP];
            int  i, n;
            skip_ws(p);
            if (cur_peek(p) != '(') goto fn_paren_err;
            cur_advance(p);
            if (parse_strexpr(p, tmp, sizeof(tmp)) != 0) return -1;
            skip_ws(p);
            if (cur_peek(p) != ')') goto fn_paren_err;
            cur_advance(p);
            n = (int)strlen(tmp);
            if (leading) {
                int s = 0;
                while (tmp[s] == ' ' || tmp[s] == '\t' ||
                       tmp[s] == '\r' || tmp[s] == '\n') s++;
                if ((size_t)(n - s) + 1u > cap) {
                    basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                    return -1;
                }
                for (i = 0; i < n - s; i++) out[i] = tmp[s + i];
                out[i] = '\0';
            } else {
                int e = n;
                while (e > 0 &&
                       (tmp[e - 1] == ' '  || tmp[e - 1] == '\t' ||
                        tmp[e - 1] == '\r' || tmp[e - 1] == '\n')) {
                    e--;
                }
                if ((size_t)e + 1u > cap) {
                    basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                    return -1;
                }
                for (i = 0; i < e; i++) out[i] = tmp[i];
                out[i] = '\0';
            }
            return 0;
        }
    }
    /* SPACE$(n) -- a string of n space characters. */
    if (match_kw(p, "SPACE$")) {
        long n;
        long i;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        n = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (n < 0) n = 0;
        if ((size_t)n + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        for (i = 0; i < n; i++) out[i] = ' ';
        out[n] = '\0';
        return 0;
    }
    /* STRING$(n, ch)   -- repeat ch n times. ch may be a number
     *                     (ASCII code) or a single-character string. */
    if (match_kw(p, "STRING$")) {
        long n;
        char fill = ' ';
        long i;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        n = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected");
            return -1;
        }
        cur_advance(p);
        skip_ws(p);
        if (peek_string_expr(*p)) {
            char tmp[TIKU_BASIC_STR_BUF_CAP];
            if (parse_strexpr(p, tmp, sizeof(tmp)) != 0) return -1;
            fill = tmp[0];
        } else {
            long v = parse_expr(p);
            if (basic_error) return -1;
            fill = (char)(v & 0xFF);
        }
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (n < 0) n = 0;
        if ((size_t)n + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        for (i = 0; i < n; i++) out[i] = fill;
        out[n] = '\0';
        return 0;
    }

#if TIKU_BASIC_CRYPTO_ENABLE
    /* BASE64$(s$) -- RFC 4648 Base64 of the bytes of s$; encode only. */
    if (match_kw(p, "BASE64$")) {
        char src[TIKU_BASIC_STR_BUF_CAP];
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (tiku_kits_crypto_base64_encode((const uint8_t *)src,
                (uint16_t)strlen(src), out, (uint16_t)cap, NULL)
            != TIKU_KITS_CRYPTO_OK) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        return 0;
    }
    /* SHA256$(s$) -- SHA-256 of s$, returned as 64-char lowercase hex. */
    if (match_kw(p, "SHA256$")) {
        char    src[TIKU_BASIC_STR_BUF_CAP];
        uint8_t dig[TIKU_KITS_CRYPTO_SHA256_DIGEST_SIZE];
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, src, sizeof(src)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (cap < 2u * sizeof(dig) + 1u) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        (void)tiku_kits_crypto_sha256_hash((const uint8_t *)src,
                                           strlen(src), dig);
        basic_hex_encode(dig, sizeof(dig), out);
        return 0;
    }
    /* HMAC$(key$, msg$) -- HMAC-SHA256(key, msg), 64-char lowercase hex.
     * With HTTPHEADER it signs an API request (an Authorization header). */
    if (match_kw(p, "HMAC$")) {
        char    key[TIKU_BASIC_STR_BUF_CAP], msg[TIKU_BASIC_STR_BUF_CAP];
        uint8_t mac[TIKU_KITS_CRYPTO_HMAC_SHA256_SIZE];
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        if (parse_strexpr(p, key, sizeof(key)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ',') {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "',' expected"); return -1;
        }
        cur_advance(p);
        if (parse_strexpr(p, msg, sizeof(msg)) != 0) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (cap < 2u * sizeof(mac) + 1u) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        (void)tiku_kits_crypto_hmac_sha256(
                (const uint8_t *)key, (uint16_t)strlen(key),
                (const uint8_t *)msg, (uint16_t)strlen(msg), mac);
        basic_hex_encode(mac, sizeof(mac), out);
        return 0;
    }
#endif

#if TIKU_BASIC_SEAL_ENABLE
    /* RANDOM$(n) -- n random bytes fit for a key, as 2n hex digits. */
    if (match_kw(p, "RANDOM$")) {
        uint8_t rnd[(TIKU_BASIC_STR_BUF_CAP - 1u) / 2u];
        long n;
        skip_ws(p);
        if (cur_peek(p) != '(') goto fn_paren_err;
        cur_advance(p);
        n = parse_expr(p);
        if (basic_error) return -1;
        skip_ws(p);
        if (cur_peek(p) != ')') goto fn_paren_err;
        cur_advance(p);
        if (n < 1 || (size_t)n > sizeof rnd || 2u * (size_t)n >= cap) {
            basic_throw(TIKU_BASIC_ERR_RANGE, "bytes out of range");
            return -1;
        }
        if (tiku_crypto_random(rnd, (size_t)n) != TIKU_CRYPTO_OK) {
            basic_throw(TIKU_BASIC_ERR_IO, "no random numbers");
            return -1;
        }
        basic_hex_encode(rnd, (size_t)n, out);
        return 0;
    }
    /* SEAL$(key$, s$) encrypts s$; OPEN$(key$, sealed$) gives it back, or an
     * error for a text changed on the way or sealed with another key. */
    if (match_kw(p, "SEAL$")) return basic_seal(p, out, cap, 0);
    if (match_kw(p, "OPEN$")) return basic_seal(p, out, cap, 1);
#endif

#if TIKU_BASIC_EXT_MAX > 0
    /* Registered string-returning extensions (tiku_basic_ext.h, kind 2):
     * after every builtin string function, before the bare string variable --
     * so a registered NAME$ is a reserved word, not a variable.  The handler
     * parses its own args and writes the result into out. */
    {
        uint8_t i;
        for (i = 0; i < TIKU_BASIC_EXT_MAX; i++) {
            if (basic_ext_tab[i].name[0] != '\0' &&
                basic_ext_tab[i].kind == 2u &&
                match_kw(p, basic_ext_tab[i].name)) {
                if (cap > 0u) out[0] = '\0';
                BASIC_RECLAIM_EXTERNAL();
                basic_ext_run_strfn(&basic_ext_tab[i], p, out, cap);
                return basic_error ? -1 : 0;
            }
        }
    }
#endif

    /* Bare string variable: A$ / NAME$ / etc.  Must come after the
     * function-name matchers above so that LEFT$(...) and friends
     * aren't mis-tokenised as a variable named LEFT followed by a
     * stray `$` and `(`.  `NAME$(idx)` is not supported: string arrays
     * are single-letter (see DIM). */
    {
        const char *save = cur_mark(p);
        int idx;
        int is_str;
        if (parse_var_full(p, &idx, &is_str) && is_str) {
            const char *v = basic_strvars[idx];
            if (v == NULL) v = "";
            if (strlen(v) + 1u > cap) {
                basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
                return -1;
            }
            strcpy(out, v);
            return 0;
        }
        cur_rewind(p, save);
    }

    basic_throw(TIKU_BASIC_ERR_TYPE, "string expected");
    return -1;

fn_paren_err:
    basic_throw(TIKU_BASIC_ERR_SYNTAX, "'(' or ')' expected");
    return -1;
}

/**
 * @brief Parse a string expression: string atoms joined by `+`.
 * @return 0 with the NUL-terminated result in @p out, -1 on error.
 */
static int
parse_strexpr(const char **p, char *out, size_t cap)
{
    if (parse_strprim(p, out, cap) != 0) return -1;
    skip_ws(p);
    while (cur_peek(p) == '+') {
        char tmp[TIKU_BASIC_STR_BUF_CAP];
        size_t cur, add;
        cur_advance(p);
        if (parse_strprim(p, tmp, sizeof(tmp)) != 0) return -1;
        cur = strlen(out);
        add = strlen(tmp);
        if (cur + add + 1u > cap) {
            basic_throw(TIKU_BASIC_ERR_GENERAL, "string too long");
            return -1;
        }
        memcpy(out + cur, tmp, add + 1u);
        skip_ws(p);
    }
    return 0;
}

#endif /* TIKU_BASIC_STRVARS_ENABLE */
