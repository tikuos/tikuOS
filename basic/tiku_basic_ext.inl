/*
 * Tiku Operating System v0.06
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_basic_ext.inl - native builtin registry implementation.
 *
 * Included from tiku_basic.c after the expression parser, whose entry points
 * the service shims wrap.  The table lives in tiku_basic_state.inl; the
 * dispatch hooks sit at each chain's fallthrough.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#if TIKU_BASIC_EXT_MAX > 0

/* Builtins the chains match by spelling (match_kw()) and not by keyword
 * token, listed whether or not this build compiles them in.  A TikuBench
 * test checks this list against the match_kw() names in the sources. */
static const char *const basic_ext_builtin_names[] = {
    "APPEND", "ATAN", "AUTO", "BASE64$", "BETWEEN$", "BLEADV", "BLEAVAIL",
    "BLEBEACON", "BLEGET$", "BLEOBSERVE", "BLEOFF", "BLESCAN$", "BLESEEN",
    "BLESEEN$", "BLESEND", "BLEUP", "BROWSE", "BYE", "COUNT", "DEBUG", "DIR",
    "EXP", "FETCH", "FREAD$", "FWRITE", "HELP", "HMAC$", "HTTPGET$",
    "HTTPHEADER", "HTTPPOST$", "HTTPSTATUS", "I2CREAD", "I2CWRITE", "IMPORT",
    "IPADDR$", "JSON$", "LCASE$", "LINE$", "LIST", "LOAD", "LOG", "LTRIM$",
    "MODACT", "MODLOAD", "MQTTPUB", "MQTTWAIT$", "NETUP", "NEW", "NOW",
    "OPEN$", "POW", "QUIT", "RANDOM$", "REBOOT", "RENUM", "REPLACE$",
    "RTRIM$", "RUN", "SAVE", "SEAL$", "SETTIME", "SHA256$", "SPACE$", "SPC", "STRING$", "STRIP$", "TAB", "UCASE$",
    "UDPSEND", "VFSREAD$", "VFSWRITE$", "WORD$",
};

/**
 * @brief Validate a registration name.
 *
 * An upper-case identifier that fits the slot and is no builtin's name: a
 * builtin matches first, so a colliding name could never dispatch.
 *
 * @return 1 if @p name may be registered, else 0.
 */
static int
basic_ext_name_ok(const char *name, int allow_dollar)
{
    size_t i, n;
    if (name == NULL || !(name[0] >= 'A' && name[0] <= 'Z')) return 0;
    n = strlen(name);
    if (n >= TIKU_BASIC_EXT_NAME_MAX) return 0;
    /* A string-fn name is an identifier followed by exactly one trailing '$';
     * a numeric/statement name has no '$' at all. */
    if (allow_dollar) {
        if (n < 2u || name[n - 1u] != '$') return 0;
        n--;                                      /* validate the prefix only */
    }
    for (i = 0; i < n; i++) {
        char c = name[i];
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            return 0;
        }
    }
    if (basic_tok_find(name) >= 0) return 0;      /* crunched-keyword clash */
    for (i = 0; i < sizeof basic_ext_builtin_names /
                    sizeof basic_ext_builtin_names[0]; i++) {
        if (strcmp(basic_ext_builtin_names[i], name) == 0) return 0;
    }
    return 1;
}

/**
 * @brief Slot holding @p name, else the first free slot, else -1.
 *
 * Re-registering a name reuses its slot, so registration is idempotent.
 */
static int
basic_ext_slot(const char *name)
{
    int i, free_slot = -1;
    for (i = 0; i < TIKU_BASIC_EXT_MAX; i++) {
        if (basic_ext_tab[i].name[0] == '\0') {
            if (free_slot < 0) free_slot = i;
        } else if (strcmp(basic_ext_tab[i].name, name) == 0) {
            return i;
        }
    }
    return free_slot;
}

/** @brief Enter a word whose handler is not NULL.  @return 0, or -1 as
 *         tiku_basic_register_stmt() */
static int
basic_ext_add(const char *name, uint8_t kind, uint8_t arity, uint8_t module,
              basic_ext_handler_t handler)
{
    int s;
    if (arity > 2u || !basic_ext_name_ok(name, kind == 2u)) return -1;
    s = basic_ext_slot(name);
    if (s < 0) return -1;
    strncpy(basic_ext_tab[s].name, name, TIKU_BASIC_EXT_NAME_MAX - 1u);
    basic_ext_tab[s].name[TIKU_BASIC_EXT_NAME_MAX - 1u] = '\0';
    basic_ext_tab[s].kind   = kind;
    basic_ext_tab[s].arity  = arity;
    basic_ext_tab[s].module = module;
    basic_ext_tab[s].u      = handler;
    return 0;
}

int
tiku_basic_register_stmt(const char *name, tiku_basic_ext_stmt_fn fn)
{
    return fn == NULL ? -1
        : basic_ext_add(name, 0u, 0u, 0u, (basic_ext_handler_t){ .stmt = fn });
}

int
tiku_basic_register_fn(const char *name, uint8_t arity, tiku_basic_ext_nfn fn)
{
    return fn == NULL ? -1
        : basic_ext_add(name, 1u, arity, 0u,
                        (basic_ext_handler_t){ .nfn = fn });
}

int
tiku_basic_register_strfn(const char *name, tiku_basic_ext_strfn fn)
{
#if TIKU_BASIC_STRVARS_ENABLE
    return fn == NULL ? -1
        : basic_ext_add(name, 2u, 0u, 0u,
                        (basic_ext_handler_t){ .strfn = fn });
#else
    (void)name; (void)fn;
    return -1;                                    /* no strings in this build */
#endif
}

#if TIKU_BASIC_MODULE_ENABLE
int
tiku_basic_module_add_stmt(const char *name, tiku_module_stmt_fn fn)
{
    return fn == NULL ? -1
        : basic_ext_add(name, 0u, 0u, 1u,
                        (basic_ext_handler_t){ .mod_stmt = fn });
}

int
tiku_basic_module_add_fn(const char *name, uint8_t arity, tiku_module_nfn fn)
{
    return fn == NULL ? -1
        : basic_ext_add(name, 1u, arity, 1u,
                        (basic_ext_handler_t){ .mod_nfn = fn });
}

int
tiku_basic_module_add_strfn(const char *name, tiku_module_strfn fn)
{
#if TIKU_BASIC_STRVARS_ENABLE
    return fn == NULL ? -1
        : basic_ext_add(name, 2u, 0u, 1u,
                        (basic_ext_handler_t){ .mod_strfn = fn });
#else
    (void)name; (void)fn;
    return -1;
#endif
}
#endif

#else  /* registry compiled out: every registration returns -1 */

int
tiku_basic_register_stmt(const char *name, tiku_basic_ext_stmt_fn fn)
{
    (void)name; (void)fn;
    return -1;
}

int
tiku_basic_register_fn(const char *name, uint8_t arity, tiku_basic_ext_nfn fn)
{
    (void)name; (void)arity; (void)fn;
    return -1;
}

int
tiku_basic_register_strfn(const char *name, tiku_basic_ext_strfn fn)
{
    (void)name; (void)fn;
    return -1;
}

#if TIKU_BASIC_MODULE_ENABLE
#error "TIKU_BASIC_MODULE_ENABLE needs TIKU_BASIC_EXT_MAX above 0"
#endif

#endif /* TIKU_BASIC_EXT_MAX > 0 */

/*---------------------------------------------------------------------------*/
/* PARSER / ERROR SERVICES (the extension ABI seam)                          */
/*---------------------------------------------------------------------------*/

int
tiku_basic_ext_parse_expr(const char **p, long *out)
{
    long v = parse_expr(p);
    if (basic_error) return -1;
    *out = v;
    return 0;
}

int
tiku_basic_ext_parse_strexpr(const char **p, char *buf, size_t cap)
{
#if TIKU_BASIC_STRVARS_ENABLE
    return (parse_strexpr(p, buf, cap) == 0) ? 0 : -1;
#else
    (void)p;
    if (cap > 0u) buf[0] = '\0';
    basic_throw(TIKU_BASIC_ERR_TYPE, "strings disabled in this build");
    return -1;
#endif
}

void
tiku_basic_ext_error(int cat, const char *msg)
{
    basic_throw(cat, msg);
}

void
tiku_basic_ext_print(const char *s)
{
    if (s != NULL) {
        SHELL_PRINTF("%s", s);            /* same stream PRINT writes to */
    }
}

static int basic_wait_can_yield(void);   /* tiku_basic_stmt.inl */

int
tiku_basic_ext_wait(int (*ready)(void *ctx), void *ctx, unsigned long seconds)
{
    unsigned long chunk;

    if (ready == NULL || !basic_wait_can_yield()) {
        return -1;
    }
    if (seconds > 86400ul) {
        seconds = 86400ul;               /* the 24 h bound SLEEP keeps */
    }
    chunk = (seconds > 10ul) ? 10ul : seconds;
    basic_wait_ready     = ready;
    basic_wait_ready_ctx = ctx;
    basic_wait_unbounded = (seconds == 0ul) ? 1u : 0u;
    basic_wait_rerun     = 1u;
    basic_wait_start     = tiku_clock_time();
    basic_wait_ticks     =
        (tiku_clock_time_t)((tiku_clock_time_t)chunk * TIKU_CLOCK_SECOND);
    basic_wait_sleep_s   = (long)(seconds - chunk);
    basic_wait_pending   = 1u;
    return 0;
}

int
tiku_basic_ext_waited(void)
{
    return basic_wait_outcome;
}

int
tiku_basic_ext_let_str(const char **p, const char *s)
{
    int  idx;
    int  is_string = 0;
    long v;
    const char *q;

    if (!parse_var_full(p, &idx, &is_string)) {
        if (!basic_error) {
            basic_throw(TIKU_BASIC_ERR_SYNTAX, "variable expected");
        }
        return -1;
    }
#if TIKU_BASIC_STRVARS_ENABLE
    if (is_string) {
        basic_strvars[idx] = basic_str_alloc(s, strlen(s));
        if (basic_strvars[idx] == NULL) {
            basic_throw(TIKU_BASIC_ERR_NOMEM, "out of string heap");
            return -1;
        }
        return 0;
    }
#endif
    (void)is_string;
    q = s;
    v = (*q != '\0') ? parse_expr(&q) : 0;
    if (basic_error) return -1;
    basic_vars[idx] = v;
    return 0;
}

int
tiku_basic_ext_expect(const char **p, char ch)
{
    skip_ws(p);
    if (cur_peek(p) != ch) {
        char msg[16];
        msg[0] = '\''; msg[1] = ch; msg[2] = '\'';
        msg[3] = ' '; msg[4] = 'e'; msg[5] = 'x'; msg[6] = 'p';
        msg[7] = 'e'; msg[8] = 'c'; msg[9] = 't'; msg[10] = 'e';
        msg[11] = 'd'; msg[12] = '\0';
        basic_throw(TIKU_BASIC_ERR_SYNTAX, msg);
        return -1;
    }
    cur_advance(p);
    return 0;
}
