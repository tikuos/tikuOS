/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_basic_state.inl - core types and module-level state.
 *
 * Defines the line, frame, function and array structs, the arena-backed
 * pointers, the durable buffers, and every interpreter status flag: the
 * program counter, error state, reactive registries, trace and DATA cursor.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

/*---------------------------------------------------------------------------*/
/* PROGRAM LINE                                                              */
/*---------------------------------------------------------------------------*/

/** One program line. */
typedef struct {
    uint16_t number;                            /**< 0 == empty slot */
    char     text[TIKU_BASIC_LINE_MAX];         /**< stored (tokenized) text */
} basic_line_t;

/*---------------------------------------------------------------------------*/
/* CONTROL-FLOW FRAMES                                                       */
/*---------------------------------------------------------------------------*/

/** FOR-loop frame.  The body starts at loop_line, the line after the FOR;
 *  NEXT steps the index variable, compares it with target, and either jumps
 *  back to loop_line or pops the frame. */
typedef struct {
    uint16_t var_idx;       /**< index into basic_vars[] */
    long     target;        /**< TO value */
    long     step;          /**< STEP value (default 1) */
    uint16_t loop_line;     /**< line to jump back to on continuation */
} basic_for_frame_t;

/*---------------------------------------------------------------------------*/
/* ARENA-BACKED STATE                                                        */
/*---------------------------------------------------------------------------*/

/* The interpreter's working set lives in a kernel arena, created from the
 * AUTO tier at the first `basic` session and reset at each later one; until
 * the first session the tier's bytes are free for other users.
 * basic_alloc_state() (tiku_basic_arena.inl) binds the pointers below; the
 * arrays declared with a size (basic_scope[], the SUB and label registries,
 * the builtin table) are static. */
static tiku_arena_t  basic_arena;
static int           basic_arena_ready;
/* Arena offset just past the fixed working set.  Only DIMmed element storage
 * is allocated after it, so basic_clear_vars() rewinds the arena here to
 * reclaim every array at once; set at the end of basic_alloc_state(). */
static tiku_mem_arch_size_t basic_arena_mark;
static basic_line_t *prog;

/* Line-number index: prog[] indices sorted by line number, which
 * prog_find_exact() and prog_next_index() binary-search.  prog[] itself is
 * unsorted; an edit invalidates the index and the next lookup rebuilds it. */
static uint16_t     *basic_line_order;    /* basic_line_count valid entries */
static uint16_t      basic_line_count;    /* number of active lines         */
static int           basic_line_index_ok; /* 1 = index matches prog[]       */

/* SUB and label registries: prog[] indices and name offsets, built in one
 * walk at the first lookup and invalidated with the line index on any edit
 * (PROG_INDEX_INVALIDATE).  CALL and labelled GOTO/GOSUB search them; when a
 * registry overflows, its lookups scan the line table. */
#ifndef BASIC_SYMREG_MAX
#define BASIC_SYMREG_MAX 32     /**< entries per registry */
#endif
/** Registry entry: a prog[] index and the name's offset in its text. */
typedef struct { uint16_t idx; uint8_t off; } basic_symref_t;
static basic_symref_t basic_label_reg[BASIC_SYMREG_MAX];
static uint8_t        basic_label_reg_n;
static uint8_t        basic_label_reg_ovf;
#if TIKU_BASIC_SUBS_ENABLE
static basic_symref_t basic_sub_reg[BASIC_SYMREG_MAX];
static uint8_t        basic_sub_reg_n;
static uint8_t        basic_sub_reg_ovf;
#endif
static int            basic_symreg_ok;

/* Most-recently-used named-variable slot per table (0 = numeric,
 * 1 = string), or -1; a lookup checks it before scanning the name table. */
static int8_t         basic_named_mru[2];

static long         *basic_vars;
static uint16_t     *gosub_stack;
static uint8_t       gosub_sp;
static basic_for_frame_t *for_stack;
static uint8_t       for_sp;

/** WHILE / REPEAT loop frame: the line to jump back to, the WHILE line itself
 *  (so WHILE re-evaluates its condition) or the line after REPEAT (so the
 *  body re-runs). */
typedef struct {
    uint16_t back_line;
} basic_loop_frame_t;
static basic_loop_frame_t *loop_stack;
static uint8_t       loop_sp;

#if TIKU_BASIC_STRVARS_ENABLE
/* String variables A$..Z$ and the bump-allocated heap they point
 * into. basic_strvars[i] is either NULL (unbound) or points into
 * basic_str_heap. The heap and the var table both live inside the
 * BASIC arena -- see basic_alloc_state(). */
static char        **basic_strvars;
static char         *basic_str_heap;
static uint16_t      basic_str_heap_pos;
#if TIKU_BASIC_BIGBUF_COUNT > 0
/* Big response buffers (#0..): arena-backed, filled by FETCH, read in place by
 * the extractors. basic_biglen[n] is the current byte length (0 = empty). */
static char         *basic_bigbuf[TIKU_BASIC_BIGBUF_COUNT];
static size_t        basic_biglen[TIKU_BASIC_BIGBUF_COUNT];
#endif
#endif

/* Multi-letter variable names: index space [26, 26+N) backed by
 * the same basic_vars / basic_strvars arrays as A..Z, with parallel
 * name tables that hold the identifier text per slot.  An empty
 * name[0] == '\0' marks an unallocated slot.  Names are stored
 * upper-case (case is normalised at parse time). */
static char (*basic_namedvar_names)[TIKU_BASIC_NAMEDVAR_LEN];
#if TIKU_BASIC_STRVARS_ENABLE
static char (*basic_namedstrvar_names)[TIKU_BASIC_NAMEDVAR_LEN];
#endif

/* CONST NAME = expr: 1 marks the numeric named-var slot (index = slot - 26)
 * as read-only.  Reset each RUN by basic_clear_vars and serialized by the
 * checkpoint, so RESUME restores enforcement. */
static uint8_t basic_namedvar_const[TIKU_BASIC_NAMEDVAR_MAX];

#if TIKU_BASIC_DEFN_ENABLE
#ifndef TIKU_BASIC_DEFN_ARGS
#define TIKU_BASIC_DEFN_ARGS 4  /**< most arguments a DEF FN takes */
#endif
/** One DEF FN definition. */
typedef struct {
    char    name[8];                       /**< "" = empty */
    uint8_t arg_count;                     /**< 0..TIKU_BASIC_DEFN_ARGS */
    uint8_t arg_idx[TIKU_BASIC_DEFN_ARGS]; /**< var indices (0..25) */
    char    body[TIKU_BASIC_DEFN_BODY];    /**< expression text */
} basic_defn_t;
static basic_defn_t *basic_defns;
#endif

/* SUB call frames and the LOCAL restore stack.  Declared here, ahead of
 * tiku_basic_ckpt.inl, so the checkpoint can serialize them; the SUB/CALL
 * logic that drives them lives in tiku_basic_subs.inl (included later). */
#if TIKU_BASIC_SUBS_ENABLE
#ifndef TIKU_BASIC_CALL_DEPTH
#define TIKU_BASIC_CALL_DEPTH  8       /**< SUB call nesting depth */
#endif
#ifndef TIKU_BASIC_SCOPE_MAX
#define TIKU_BASIC_SCOPE_MAX   32      /**< saved params+locals, all frames */
#endif
/**
 * One saved variable for a SUB parameter or LOCAL: numeric slots restore old
 * into basic_vars, string slots restore old_str into basic_strvars.
 *
 * @note old_str points into basic_str_heap, so it is a compaction root (a
 *       caller's shadowed string is reachable only through it) and the
 *       checkpoint stores it as a heap offset.
 */
typedef struct {
    uint16_t idx;         /**< variable index */
    uint8_t  is_str;      /**< 1 for a string variable */
    long     old;         /**< numeric saved value   (is_str == 0) */
    char    *old_str;     /**< string saved pointer  (is_str == 1), else NULL */
} basic_scope_t;
/** SUB call frame: the return line and the scope-stack base. */
typedef struct { uint16_t ret_line; uint8_t scope_base; } basic_frame_t;
static basic_scope_t basic_scope[TIKU_BASIC_SCOPE_MAX];
static uint8_t       basic_scope_sp;
static basic_frame_t basic_frames[TIKU_BASIC_CALL_DEPTH];
static uint8_t       basic_call_sp;

/* SUB return value: a SUB sets it with the `RESULT expr` statement and the
 * caller reads it as the bare `RESULT` numeric function after CALL.  Reset
 * each RUN. */
static long          basic_sub_result;
#endif

#if TIKU_BASIC_EXT_MAX > 0
/* Native builtin registry (tiku_basic_ext.h).  It lives outside the arena
 * and the checkpoint, so registrations outlive a session.  Names are
 * uppercase and absent from the token table: stored (crunched) lines reach
 * them through match_kw()'s raw-text path at the dispatch fallthroughs. */
/** A word's handler, by its kind and by who added it. */
typedef union {
    tiku_basic_ext_stmt_fn stmt;
    tiku_basic_ext_nfn     nfn;
    tiku_basic_ext_strfn   strfn;
#if TIKU_BASIC_MODULE_ENABLE
    tiku_module_stmt_fn    mod_stmt;
    tiku_module_nfn        mod_nfn;
    tiku_module_strfn      mod_strfn;
#endif
} basic_ext_handler_t;

/** One registered native word. */
typedef struct {
    char    name[TIKU_BASIC_EXT_NAME_MAX];   /**< "" = free slot */
    uint8_t kind;                            /**< 0 stmt, 1 num fn, 2 str fn */
    uint8_t arity;                           /**< numeric fns: 0..2 */
    uint8_t module;                          /**< takes the service table */
    basic_ext_handler_t u;
} basic_ext_entry_t;
static basic_ext_entry_t basic_ext_tab[TIKU_BASIC_EXT_MAX];

/** @brief Run the handler of a statement word. */
static void
basic_ext_run_stmt(const basic_ext_entry_t *e, const char **p)
{
#if TIKU_BASIC_MODULE_ENABLE
    if (e->module) {
        e->u.mod_stmt(tiku_basic_module_services(), p);
        return;
    }
#endif
    e->u.stmt(p);
}

/** @brief Run the handler of a numeric word. */
static int
basic_ext_run_fn(const basic_ext_entry_t *e, const long *args, long *out)
{
#if TIKU_BASIC_MODULE_ENABLE
    if (e->module) {
        return e->u.mod_nfn(tiku_basic_module_services(), args,
                            (int)e->arity, out);
    }
#endif
    return e->u.nfn(args, (int)e->arity, out);
}

#if TIKU_BASIC_STRVARS_ENABLE
/** @brief Run the handler of a string word. */
static void
basic_ext_run_strfn(const basic_ext_entry_t *e, const char **p, char *out,
                    size_t cap)
{
#if TIKU_BASIC_MODULE_ENABLE
    if (e->module) {
        e->u.mod_strfn(tiku_basic_module_services(), p, out, cap);
        return;
    }
#endif
    e->u.strfn(p, out, cap);
}
#endif
#endif

#if TIKU_BASIC_ARRAYS_ENABLE
/**
 * A 1-D or 2-D numeric or string array, stored row-major as a flat buffer:
 * (i) is element [i], and (i, j) is element [i * dim2 + j].  The numeric and
 * string tables are separate, so A and A$ can both be DIMmed.
 */
typedef struct basic_array_s {
    void    *data;          /**< NULL until DIMmed; long[] or char*[] */
    uint16_t dim1;          /**< outer dimension (always set) */
    uint16_t dim2;          /**< 0 for 1-D, inner dimension for 2-D */
    uint8_t  is_string;     /**< 1 -> data is char*[] */
} basic_array_t;
static basic_array_t *basic_arrays;       /* numeric: A..Z */
#if TIKU_BASIC_STRVARS_ENABLE
static basic_array_t *basic_str_arrays;   /* string : A$..Z$ */
#endif

/* Forward declaration: parse_strprim(), defined before parse_array_index(),
 * calls it. */
static long parse_array_index(const char **p,
                              basic_array_t *slot, char letter);
#endif

/*---------------------------------------------------------------------------*/
/* SAVED-PROGRAM BUFFER (MSP430 / HOST)                                      */
/*---------------------------------------------------------------------------*/

/* The save buffer and the persist-store metadata carry BASIC_NVM_PERSISTENT:
 * durable FRAM on MSP430, plain .bss (session-only) on host.
 * tiku_persist_init() validates entries by their magic on every boot.  Region
 * parts do not build them: their saved program is prog.bas in /data
 * (tiku_basic_persist.inl). */
#if !BASIC_NVM_ON_REGION
static BASIC_NVM_PERSISTENT uint8_t basic_save_buf[TIKU_BASIC_SAVE_BUF_BYTES];
static BASIC_NVM_PERSISTENT tiku_persist_store_t basic_store;
static uint8_t       basic_persist_ready;
#endif

/*---------------------------------------------------------------------------*/
/* INTERPRETER STATUS FLAGS                                                  */
/*---------------------------------------------------------------------------*/

/* RND() generator state (tiku_basic_prng.inl); basic_prng_seeded is 0 until
 * the first RND call seeds it. */
static uint32_t      basic_prng_state;
static uint8_t       basic_prng_seeded;

static int          basic_running;     /* 1 while RUN loop active */
static uint16_t     basic_pc;
static int          basic_pc_set;      /* 1 if exec_stmt explicitly set PC */
static int          basic_error;
static int          basic_quit;        /* 1 when BYE is typed */

/* Shell-mode state (tiku_basic_mode.inl): basic_mode_on is 1 while the shell
 * is in BASIC mode; basic_mode_interactive is 1 for the REPL (`basic`, with a
 * prompt) and 0 for a headless run (`basic run`).  Declared here because
 * process_line()'s RUN handler, earlier than the mode code, tests
 * basic_mode_on. */
static uint8_t      basic_mode_on;
static uint8_t      basic_mode_interactive;

/* 1 while the mode runs a job (tiku_basic_job_start()): INPUT, REBOOT and
 * POKE refuse; tiku_basic_job_state() reads basic_job_state. */
static uint8_t      basic_mode_job;
static uint8_t      basic_job_state;

/* Checkpoint arming (tiku_basic_ckpt.inl).  1 while PERSIST is on: the run
 * loop checkpoints the execution state at yield boundaries, and RUN RESUME
 * continues from the checkpoint after a reset or power cut.  The dispatcher,
 * the run loop and the mode driver read it.  A RAM flag, 0 at power-up: RUN
 * RESUME restores it from the checkpoint, and PERSIST ON sets it. */
static uint8_t      basic_ckpt_armed;

/* AUTO line-numbering at the REPL: when active, the REPL prompt
 * prepends `next` and increments by `step` after each line. Disable
 * with `AUTO OFF` or by typing a blank line. */
static uint16_t     basic_auto_next;
static uint16_t     basic_auto_step;
static int          basic_auto_active;

/* 1 while the RUN loop is driven as a non-blocking shell mode
 * (tiku_basic_mode_*), 0 for the synchronous exec_run path.  When set,
 * basic_run_step() skips its inline Ctrl-C poll (the shell loop routes
 * keystrokes) and DELAY/SLEEP park instead of spinning. */
static uint8_t           basic_run_shell_mode;

/* Yielding wait (DELAY / SLEEP in shell mode).  exec_delay() and exec_sleep()
 * record a deadline here and park the step machine: basic_run_step() returns
 * RUNNING without executing until the deadline passes, then resumes the
 * interrupted line at basic_wait_off.  A spinning wait in shell mode would
 * stall the shell event loop: rules, watch and BASIC's event-armed ON CHANGE.
 * As with the blocking wait, the line's remaining statements run after the
 * pause and reactive polls stay suppressed during it; queued events dispatch
 * meanwhile, and pending ON CHANGE marks fire at the first statement boundary
 * after it.  basic_wait_sleep_s chunks long SLEEPs below the tick counter's
 * wrap.  Only the main line walker yields (basic_stmt_depth == 1): DELAY
 * inside an IF-THEN scratch or an EVERY body blocks, because those transient
 * buffers do not survive across ticks. */
static uint8_t           basic_wait_pending;
static tiku_clock_time_t basic_wait_start;
static tiku_clock_time_t basic_wait_ticks;
static uint16_t          basic_wait_line;    /* line to resume             */
static uint16_t          basic_wait_off;     /* byte offset into its text  */
static long              basic_wait_sleep_s; /* SLEEP: remaining seconds   */

/* An extension statement's wait (tiku_basic_ext_wait()): the park also ends
 * when basic_wait_ready returns nonzero, has no deadline when
 * basic_wait_unbounded is set, and resumes at the parked statement's own
 * start, so the statement runs again and reads basic_wait_outcome through
 * tiku_basic_ext_waited(). */
static int             (*basic_wait_ready)(void *ctx);
static void              *basic_wait_ready_ctx;
static uint8_t           basic_wait_unbounded;
static uint8_t           basic_wait_rerun;
static uint8_t           basic_wait_outcome; /* BASIC_WAITED_*             */
#define BASIC_WAITED_READY 1                 /* the wait's ready returned 1 */
#define BASIC_WAITED_LATE  2                 /* its deadline passed first  */
static uint8_t           basic_stmt_depth;   /* exec_stmts nesting         */
static uint8_t           basic_in_reactive;  /* inside basic_poll_reactive */

/* ON ERROR GOTO N: basic_err_handler is N, where an error during RUN jumps;
 * 0 disables the handler, and an error then stops the program.
 * basic_err_pc holds the line that errored, where RESUME and RESUME NEXT
 * continue; RESUME sets it back to 0, and an error while it is non-zero is
 * fatal. */
static uint16_t     basic_err_handler;
static uint16_t     basic_err_pc;

/* ERR / ERL introspection for ON ERROR handlers.  `basic_errcat` is a
 * transient category hint: throw sites that can classify (range,
 * divide-by-zero, net, I/O, ...) set it, and it is cleared before each
 * program line and each reactive statement.  When an error is trapped it
 * is frozen into the sticky `basic_err` (returned by ERR) together with
 * the erroring line in `basic_erl` (returned by ERL), so both survive into
 * the handler.  Uncategorised errors surface as TIKU_BASIC_ERR_GENERAL. */
static int          basic_errcat;
static int          basic_err;
static uint16_t     basic_erl;

/*---------------------------------------------------------------------------*/
/* CENTRALIZED ERROR THROW                                                   */
/*---------------------------------------------------------------------------*/

/* Every interpreter error goes through basic_throw() or basic_throwf(): they
 * set basic_error and basic_errcat, then pass the message to the error sink.
 * The default sink prints a red "? msg" on the shell console;
 * tiku_basic_set_error_sink() installs another, for a build with no shell or
 * UART. */

/* Sink (tiku_basic_error_sink_t, declared in tiku_basic.h) receives the
 * category + the bare message (no color, no "? " prefix, no newline).
 * NULL => the default console sink below. */
static tiku_basic_error_sink_t basic_error_sink;

void
tiku_basic_set_error_sink(tiku_basic_error_sink_t sink)
{
    basic_error_sink = sink;
}

/** @brief Hand an error to the sink, or print it in red on the console. */
static void
basic_emit_error(int cat, const char *msg)
{
    if (basic_error_sink != NULL) {
        basic_error_sink(cat, msg);
    } else {
        SHELL_PRINTF(SH_RED "? %s\n" SH_RST, msg);
    }
    (void)cat;
}

/** @brief Raise a runtime error of category @p cat with a fixed message. */
static void
basic_throw(int cat, const char *msg)
{
    basic_error  = 1;
    basic_errcat = cat;
    basic_emit_error(cat, msg);
}

/**
 * @brief Raise a runtime error with a printf-style message.
 *
 * Formats into a 96-byte stack buffer, truncating a longer message, and
 * raises it through basic_throw().
 */
#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void
basic_throwf(int cat, const char *fmt, ...)
{
    char    buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    basic_throw(cat, buf);
}

/**
 * @brief Report through the error sink without raising a runtime error.
 *
 * Carries REPL and command-level notices: a bad line number, a failed save,
 * no program.
 */
static void
basic_report(int cat, const char *msg)
{
    basic_emit_error(cat, msg);
}

/** @brief basic_report() with a printf-style message (96-byte buffer). */
#if defined(__GNUC__)
__attribute__((format(printf, 2, 3)))
#endif
static void
basic_reportf(int cat, const char *fmt, ...)
{
    char    buf[96];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    basic_emit_error(cat, buf);
}

/* EVERY ms : stmt -- a recurring statement, polled by the RUN loop between
 * program lines.  Every RUN starts with an empty table. */
#ifndef TIKU_BASIC_EVERY_MAX
#define TIKU_BASIC_EVERY_MAX        4   /**< active EVERY registrations */
#endif
#ifndef TIKU_BASIC_EVERY_STMT_LEN
#define TIKU_BASIC_EVERY_STMT_LEN   32  /**< statement buffer, incl. NUL */
#endif
/** One EVERY registration. */
typedef struct {
    long          interval_ms;               /**< period, as written */
    unsigned long interval_ticks;            /**< period in clock ticks */
    unsigned long start;                     /**< basic_ticks() at last fire */
    char  stmt[TIKU_BASIC_EVERY_STMT_LEN];   /**< statement text */
    uint8_t active;                          /**< 1 = registered */
} basic_every_t;
static basic_every_t *basic_everys;

/* A tick count accumulated from short differences of tiku_clock_time(), so
 * an EVERY period continues across the tick counter's wrap (every 512 s with
 * MSP430's 16-bit tick at 128 Hz).  The count is correct while it is read at
 * least once per wrap: the RUN loop reads it between lines, and SLEEP between
 * its 10 s chunks. */
static unsigned long     basic_ticks_count;
static tiku_clock_time_t basic_ticks_seen;

/** @brief Add the ticks since the last call to the count; return it. */
static unsigned long
basic_ticks(void)
{
    tiku_clock_time_t t = tiku_clock_time();

    basic_ticks_count += (tiku_clock_time_t)(t - basic_ticks_seen);
    basic_ticks_seen   = t;
    return basic_ticks_count;
}

/**
 * @brief Convert @p ms to clock ticks; whole seconds and the remainder scale
 *        separately, so no product overflows.
 *
 * @param up  Non-zero rounds a part tick up, 0 rounds it down
 */
static unsigned long
basic_ms_to_ticks(unsigned long ms, int up)
{
    return (ms / 1000u) * (unsigned long)TIKU_CLOCK_SECOND +
           ((ms % 1000u) * (unsigned long)TIKU_CLOCK_SECOND +
            (up ? 999u : 0u)) / 1000u;
}

/* ON CHANGE "/path" GOTO|GOSUB line: a handler that fires when a VFS node's
 * value changes.  Between program lines the RUN loop re-reads each polled or
 * event-marked registration and fires the handler when the value differs
 * from last_value. */
#ifndef TIKU_BASIC_ONCHG_MAX
#define TIKU_BASIC_ONCHG_MAX        4   /**< ON CHANGE registrations */
#endif

/** Event-driven ON CHANGE: in shell mode a registration on a writable node
 *  subscribes through tiku_vfs_watch() and is re-read only when an event
 *  marks it.  On by default only for MSP430, RP2350, Ambiq and Nordic. */
#ifndef TIKU_BASIC_ONCHG_EVENT
#  if TIKU_BASIC_ONCHG_MAX > 0 && (defined(PLATFORM_MSP430) ||                 \
       defined(PLATFORM_RP2350) || defined(PLATFORM_AMBIQ) ||                  \
       defined(PLATFORM_NORDIC))
#    define TIKU_BASIC_ONCHG_EVENT   1
#  else
#    define TIKU_BASIC_ONCHG_EVENT   0
#  endif
#endif

/** One ON CHANGE registration. */
typedef struct {
    char     path[40];          /**< watched VFS path */
    long     last_value;        /**< value at the last check */
    uint16_t handler_line;      /**< GOTO or GOSUB target */
    uint8_t  is_gosub;          /**< 1 = GOSUB, 0 = GOTO */
    uint8_t  active;            /**< 1 = registered */
#if TIKU_BASIC_ONCHG_EVENT
    /** Cached resolved node.  Non-NULL with a write handler: event-armed, and
     *  the poll tick re-checks it only when an event marks it pending.  NULL
     *  or read-only: polled every tick. */
    const tiku_vfs_node_t *node;
    uint8_t                armed;      /**< 1 = subscribed via tiku_vfs_watch */
    uint8_t                pending;    /**< 1 = an event arrived, re-check */
#endif
} basic_onchg_t;
static basic_onchg_t *basic_onchgs;

/* TRACE ON/OFF -- when set, RUN prints each line before executing it.  The
 * flag holds until TRACE OFF, across RUNs and across BASIC sessions. */
static int          basic_trace;

/* READ / DATA / RESTORE state. The DATA pointer is (line-index,
 * byte-offset within prog[idx].text). -1 line index means "find the
 * first DATA line". RESTORE resets to -1. */
static int          basic_data_idx;    /* prog[] index of the DATA line */
static int          basic_data_off;    /* byte offset within its text   */
