/*
 * Tiku Operating System v0.07
 * Simple. Persistent. Intelligent.
 * http://tiku-os.org
 *
 * Authors: Ambuj Varshney <ambuj@tiku-os.org>
 *
 * tiku_shell_cmd_freq.c - "freq" command: show or set the CPU core frequency.
 *
 * Setting a rate uses the MCLK divider on MSP430, the performance mode on
 * Ambiq and the clock tree elsewhere.  A rate the platform cannot honour is
 * clamped or ignored; the command prints the rate it reads back.
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include "tiku_shell_cmd_freq.h"
#include <shell/tiku_shell.h>   /* SHELL_PRINTF */
#include <hal/tiku_cpu.h>              /* tiku_cpu_freq_init, _mclk_hz */
#include <string.h>                    /* strcmp ("probe" subcommand) */

/* Round to the nearest MHz: a measured clock reads slightly under its
 * nominal rate. */
#define TIKU_HZ_TO_MHZ(hz)  (((hz) + 500000UL) / 1000000UL)

#if defined(PLATFORM_MSP430)
#include <arch/msp430/tiku_cpu_freq_boot_arch.h>  /* MCLK divider */
#endif

#if defined(PLATFORM_STM32N6)
#include <arch/stm32n6/tiku_cpu_freq_boot_arch.h> /* clock-tree read-back */
#endif

#if defined(PLATFORM_RA8P1)
#include <arch/ra8p1/tiku_cpu_freq_boot_arch.h>   /* clock getters + CAC */
#include <arch/ra8p1/tiku_ra8p1_regs.h>           /* CAC clock selectors */
#endif

#if defined(PLATFORM_ESP32S31)
#include <arch/esp32s31/tiku_clock_arch.h>   /* live rate, APB, measurement */
#endif
#if defined(PLATFORM_ESP32C61)
#include <arch/esp32c61/tiku_cpu_freq_boot_arch.h> /* clock-tree read-back */
#endif
#if defined(PLATFORM_ESP32C3)
#include <arch/esp32c3/tiku_cpu_freq_boot_arch.h>  /* clock-tree read-back */
#endif

#if defined(PLATFORM_AMBIQ) && defined(AM_PART_APOLLO510)
#include <arch/ambiq/tiku_cpu_freq_boot_arch.h>   /* HP identity probe */

/**
 * @brief "freq probe": print the silicon, trim and power identity.
 *
 * High-Performance mode depends on these values.  The probe changes no
 * clock, voltage or performance mode; when INFO1 is in OTP it powers OTP on
 * for the read and restores its power state after.
 */
static void
freq_cmd_probe(void)
{
    static const char *const buck[4] = { "OFF", "init", "LP", "ACT" };
    tiku_ambiq_hp_probe_t p;
    unsigned maj, min, st;
    unsigned i;

    tiku_cpu_freq_ambiq_hp_probe(&p);

    maj = (unsigned)((p.chiprev >> 4) & 0xFu);   /* 1='A' 2='B' */
    min = (unsigned)(p.chiprev & 0xFu);          /* 1=rev0 2=rev1 3=rev2 */
    SHELL_PRINTF("Apollo510 HP identity probe (clock settings unchanged):\n");
    SHELL_PRINTF("  CHIPREV     0x%08lx  rev %c%u\n",
                 (unsigned long)p.chiprev,
                 (maj == 2u) ? 'B' : ((maj == 1u) ? 'A' : '?'),
                 (min > 0u) ? (min - 1u) : 9u);
    SHELL_PRINTF("  INFO1       %s (SHADOWVALID=0x%08lx)%s\n",
                 p.info1_in_otp ? "OTP" : "MRAM shadow",
                 (unsigned long)p.shadowvalid,
                 p.info1_ok ? "" : "  [READ FAILED]");
    SHELL_PRINTF("  TRIM_REV    0x%08lx  (B2: 0=PCM2.0 1=PCM2.1 2=PCM2.2)\n",
                 (unsigned long)p.trim_rev);
    SHELL_PRINTF("  PGM_INFO    0x%08lx  (TrimSubRev=%lu)\n",
                 (unsigned long)p.pgm_info,
                 (unsigned long)(p.pgm_info & 0xFFu));
    SHELL_PRINTF("  PATCH_TRK0  0x%08lx  (bit0=UCRG patch)\n",
                 (unsigned long)p.patch_tracker0);
    st = (unsigned)((p.vrstatus >> 4) & 3u);
    SHELL_PRINTF("  SIMOBUCK    %s (VRSTATUS=0x%08lx; HP needs ACT)\n",
                 buck[st], (unsigned long)p.vrstatus);
    SHELL_PRINTF("  MCUPERFREQ  0x%08lx  (mode: %s)\n",
                 (unsigned long)p.mcuperfreq,
                 (((p.mcuperfreq >> 3) & 3u) == 2u) ? "HP" : "LP");
    SHELL_PRINTF("  MEASURED    %lu Hz core clock (SysTick vs 32 kHz XT)\n",
                 tiku_cpu_freq_ambiq_measured_hz());
    /* VDDF: the boost this port computes for HP and the trim the silicon
     * runs.  The boost plan exists only after the first HP request
     * (`freq 250`); before that the plan line says it is not computed. */
    SHELL_PRINTF("  VDDF trim   applied=0x%02x (live MCUCTRL.VREFGEN4"
                 ".TVRGFVREFTRIM)\n", (unsigned)p.vddf_applied);
    if (p.vddf_plan_ok) {
        SHELL_PRINTF("    plan      ps5=0x%02x ps13=0x%02x (raw) -> lp=0x%02x "
                     "hp=0x%02x (boosted%s)\n",
                     (unsigned)p.vddf_ps5_raw, (unsigned)p.vddf_ps13_raw,
                     (unsigned)p.vddf_lp, (unsigned)p.vddf_hp,
                     p.vddf_clamped ? ", CLAMPED at 0x7F" : "");
        SHELL_PRINTF("    boost     %lu.%lu mV -> %u codes  (L=0x%08lx "
                     "E=0x%08lx)\n",
                     (unsigned long)(p.vddf_mv_x10 / 10u),
                     (unsigned long)(p.vddf_mv_x10 % 10u),
                     (unsigned)p.vddf_boost_codes,
                     (unsigned long)p.vddf_ltrim,
                     (unsigned long)p.vddf_etrim);
        /* Plain %u only: the shell formatter has no '+' flag. */
        if (p.vddf_hp == p.vddf_ps13_raw) {
            SHELL_PRINTF("    -> HP runs the FACTORY state-13 trim exactly "
                         "(no boost applied)\n");
        } else {
            SHELL_PRINTF("    -> HP runs 0x%02x vs factory 0x%02x = %u codes "
                         "above\n", (unsigned)p.vddf_hp,
                         (unsigned)p.vddf_ps13_raw,
                         (unsigned)(p.vddf_hp - p.vddf_ps13_raw));
        }
    } else {
        SHELL_PRINTF("    plan      not computed yet -- run `freq 250` first\n");
    }
    /* Raw regulator and buck register values; reads only. */
    SHELL_PRINTF("  REGS vrefgen2=%08lx vrefgen3=%08lx vrefgen4=%08lx\n",
                 (unsigned long)p.r_vrefgen2,
                 (unsigned long)p.r_vrefgen3,
                 (unsigned long)p.r_vrefgen4);
    SHELL_PRINTF("       ldoreg1=%08lx ldoreg2=%08lx vrctrl=%08lx d2a=%08lx\n",
                 (unsigned long)p.r_ldoreg1,
                 (unsigned long)p.r_ldoreg2,
                 (unsigned long)p.r_vrctrl,
                 (unsigned long)p.r_d2aspare);
    SHELL_PRINTF("       sb0=%08lx sb2=%08lx sb4=%08lx sb6=%08lx sb7=%08lx "
                 "sb15=%08lx\n",
                 (unsigned long)p.r_sb[0], (unsigned long)p.r_sb[1],
                 (unsigned long)p.r_sb[2], (unsigned long)p.r_sb[3],
                 (unsigned long)p.r_sb[4], (unsigned long)p.r_sb[5]);
    SHELL_PRINTF("  POWERSTATE  trim table (INFO1 0x970..):\n");
    for (i = 0u; i < 20u; i += 4u) {
        SHELL_PRINTF("    [%2u] %08lx %08lx %08lx %08lx\n", i,
                     (unsigned long)p.powerstate[i],
                     (unsigned long)p.powerstate[i + 1u],
                     (unsigned long)p.powerstate[i + 2u],
                     (unsigned long)p.powerstate[i + 3u]);
    }
}
#endif /* PLATFORM_AMBIQ && AM_PART_APOLLO510 */

#if defined(PLATFORM_STM32N6)
/** @brief Names for the CPUSWS/SYSSWS source encoding. */
static const char *freq_n6_src(uint8_t s)
{
    switch (s) {
    case 0:  return "HSI";
    case 1:  return "MSI";
    case 2:  return "HSE";
    default: return "IC";
    }
}

/**
 * @brief Print the live STM32N6 clock tree.
 *
 * The tree is read back from RCC and PWR, so a setting that did not take
 * prints as the hardware holds it.  The last line adds tiku_cpu_mclk_hz(),
 * the core clock measured against LPTIM1.
 */
static void freq_cmd_probe_n6(void)
{
    tiku_stm32n6_clock_t c;

    tiku_cpu_stm32n6_clock_probe(&c);

    SHELL_PRINTF("  CPU src   %s", freq_n6_src(c.cpu_src));
    if (c.cpu_src == 3u) {
        SHELL_PRINTF(" (IC1 = PLL%u / %u)", (unsigned)(c.ic1_sel + 1u),
                     (unsigned)c.ic1_div);
    }
    SHELL_PRINTF("\n");
    SHELL_PRINTF("  BUS src   %s (IC2 / %u), AHB / %lu\n",
                 freq_n6_src(c.sys_src), (unsigned)c.ic2_div,
                 (unsigned long)c.ahb_div);
    SHELL_PRINTF("  PLL1      %s%s src %s  M %u  N %u  frac %lu  P %u/%u\n",
                 c.pll1_on ? "on" : "off", c.pll1_ready ? ", locked" : "",
                 freq_n6_src(c.pll1_src), (unsigned)c.pll1_m,
                 (unsigned)c.pll1_n, (unsigned long)c.pll1_frac,
                 (unsigned)c.pll1_p1, (unsigned)c.pll1_p2);
    SHELL_PRINTF("  PLL1 out  %lu Hz\n", (unsigned long)c.pll1_hz);
    SHELL_PRINTF("  VOS       range %u (%s)\n", c.vos_high ? 0u : 1u,
                 c.vos_high ? "overdrive rail" : "nominal");
    SHELL_PRINTF("  CPU       %lu Hz from the tree, %lu Hz measured\n",
                 (unsigned long)c.cpu_hz, tiku_cpu_mclk_hz());
}
#endif /* PLATFORM_STM32N6 */

#if defined(PLATFORM_ESP32C61)
/** @brief The PCR tree read back: root, each divider, and the measured core. */
static void freq_cmd_probe_c61(void)
{
    static const char *const root[4] = {"XTAL", "RC_FAST", "PLL 160 MHz", "?"};
    tiku_esp32c61_clock_t c;

    tiku_cpu_esp32c61_clock_probe(&c);
    SHELL_PRINTF("  root      %s\n", root[c.root & 3u]);
    SHELL_PRINTF("  CPU       %lu Hz (/%u), %lu Hz measured\n",
                 c.cpu_hz, (unsigned)c.cpu_div, tiku_cpu_mclk_hz());
    SHELL_PRINTF("  AHB       %lu Hz (/%u)\n", c.ahb_hz, (unsigned)c.ahb_div);
    SHELL_PRINTF("  APB       %lu Hz (/%u of AHB)\n", c.apb_hz,
                 (unsigned)c.apb_div);
}
#endif /* PLATFORM_ESP32C61 */

#if defined(PLATFORM_ESP32C3)
/** @brief The clock registers read back: the source, and the measured core. */
static void freq_cmd_probe_c3(void)
{
    static const char *const root[4] = {"XTAL", "PLL", "RC_FAST", "?"};
    tiku_esp32c3_clock_t c;

    tiku_cpu_esp32c3_clock_probe(&c);
    SHELL_PRINTF("  root      %s\n", root[c.root & 3u]);
    SHELL_PRINTF("  CPU       %lu Hz, %lu Hz measured\n", c.cpu_hz,
                 tiku_cpu_mclk_hz());
    SHELL_PRINTF("  APB       %lu Hz\n", c.apb_hz);
}
#endif /* PLATFORM_ESP32C3 */

#if defined(PLATFORM_ESP32S31)
/** @brief The rate in force, the APB clock, and the CPU counted against the
 *  16 MHz system timer, which runs from the crystal at every rate. */
static void freq_cmd_probe_s31(void)
{
    SHELL_PRINTF("  CPU       %lu Hz, %lu Hz measured\n", tiku_cpu_mclk_hz(),
                 tiku_s31_clock_measure_hz());
    SHELL_PRINTF("  APB       %lu Hz\n", tiku_s31_clock_apb_hz());
    SHELL_PRINTF("  fault     %d\n", tiku_s31_clock_fault());
}
#endif /* PLATFORM_ESP32S31 */

#if defined(PLATFORM_RA8P1)
/*
 * PCLKB is the measurable proxy for the core: the CAC cannot count CPUCLK0
 * directly, and PCLKB divides the same PLL1P by a fixed ratio at each core
 * rate `freq` accepts.
 */

/**
 * @brief Measure the live tree against the crystal, on-chip.
 *
 * Counts PCLKB against the crystal with the CAC, so a clock setting that is
 * not running at its reported rate shows up as a large error.
 */
static void freq_cmd_probe_ra8p1(void)
{
    unsigned long cpu = tiku_cpu_ra8p1_clock_get_hz();
    unsigned long pclkb = tiku_cpu_ra8p1_pclkb_get_hz();
    uint16_t count;
    unsigned long measured;

    SHELL_PRINTF("  CPUCLK0   %lu Hz (as configured)\n", cpu);
    SHELL_PRINTF("  PCLKB     %lu Hz, SCICLK %lu Hz, BCLK %lu Hz\n", pclkb,
                 tiku_cpu_ra8p1_sciclk_get_hz(),
                 tiku_cpu_ra8p1_bclk_get_hz());

    /*
     * Reference divider /8192 (RCDS code 3): one count is about 2.9 kHz of
     * PCLKB at a 24 MHz crystal, and PCLKB at 62.5 MHz stays inside the
     * 16-bit counter.  count x TIKU_BOARD_MOSC_HZ overflows 32 bits, so the
     * product is 64-bit.
     */
    count = tiku_cpu_ra8p1_cac_measure(RA8P1_CAC_CLK_PCLKB,
                                       RA8P1_CAC_CLK_MAIN, 3U);
    if (count == 0U) {
        SHELL_PRINTF("  CAC       measurement did not complete\n");
        return;
    }
    measured = (unsigned long)(((unsigned long long)count *
                                (unsigned long long)TIKU_BOARD_MOSC_HZ) /
                               8192ULL);
    {
        long err = (long)measured - (long)pclkb;
        long ppt = (pclkb != 0UL) ? ((err * 1000L) / (long)pclkb) : 0L;

        SHELL_PRINTF("  CAC       PCLKB measured %lu Hz vs %lu expected"
                     " (%ld ppt)\n", measured, pclkb, ppt);
    }
}
#endif /* PLATFORM_RA8P1 */

void
tiku_shell_cmd_freq(uint8_t argc, const char *argv[])
{
    const char   *p;
    unsigned long req;
    unsigned long now;

    if (argc < 2) {
        SHELL_PRINTF("CPU: %lu MHz\n", TIKU_HZ_TO_MHZ(tiku_cpu_mclk_hz()));
        return;
    }

#if defined(PLATFORM_AMBIQ) && defined(AM_PART_APOLLO510)
    if (strcmp(argv[1], "probe") == 0) {
        freq_cmd_probe();
        return;
    }
#endif
#if defined(PLATFORM_STM32N6)
    if (strcmp(argv[1], "probe") == 0) {
        freq_cmd_probe_n6();
        return;
    }
#endif
#if defined(PLATFORM_RA8P1)
    if (strcmp(argv[1], "probe") == 0) {
        freq_cmd_probe_ra8p1();
        return;
    }
#endif
#if defined(PLATFORM_ESP32C61)
    if (strcmp(argv[1], "probe") == 0) {
        freq_cmd_probe_c61();
        return;
    }
#endif
#if defined(PLATFORM_ESP32C3)
    if (strcmp(argv[1], "probe") == 0) {
        freq_cmd_probe_c3();
        return;
    }
#endif
#if defined(PLATFORM_ESP32S31)
    if (strcmp(argv[1], "probe") == 0) {
        freq_cmd_probe_s31();
        return;
    }
#endif

    /* Parse the requested core frequency in MHz (decimal). */
    p   = argv[1];
    req = 0u;
    while (*p >= '0' && *p <= '9') {
        req = req * 10u + (unsigned long)(*p - '0');
        p++;
    }
    if (*p != '\0' || req == 0u) {
        SHELL_PRINTF("Usage: freq [<mhz>|probe]\n");
#if defined(PLATFORM_STM32N6)
        SHELL_PRINTF("  no arg: show the core clock; probe: the clock tree;\n");
        SHELL_PRINTF("  <mhz>: 100, 120, 150, 200, 240, 300, 400 or 600, "
                     "divided from the 1200 MHz PLL1,\n");
        SHELL_PRINTF("  which stays locked while the XSPI flash is up; with "
                     "the flash down: 64 (HSI),\n");
        SHELL_PRINTF("  any exact divisor of 1200 up to 600, or 800 "
                     "(overdrive).\n");
#elif defined(PLATFORM_RA8P1)
        SHELL_PRINTF("  no arg: show the core clock;\n");
        SHELL_PRINTF("  <mhz>: 240 (boot default), 480 or 1000.\n");
#elif defined(PLATFORM_ESP32C61)
        SHELL_PRINTF("  no arg: show the core clock; probe: the clock tree;\n");
#if TIKU_ESP32C61_OFFER_MIN_MHZ > 40U
        SHELL_PRINTF("  <mhz>: 80 or 160 (PLL; the radios hang on the "
                     "crystal).\n");
#else
        SHELL_PRINTF("  <mhz>: 10, 20 or 40 (crystal), 80 or 160 (PLL).\n");
#endif
#elif defined(PLATFORM_ESP32C3)
        SHELL_PRINTF("  no arg: show the core clock; probe: the clock tree;\n");
        SHELL_PRINTF("  <mhz>: 10, 20 or 40 (crystal), 80 or 160 (PLL).\n");
#elif defined(PLATFORM_ESP32P4)
        SHELL_PRINTF("  no arg: show the core clock; <mhz>: 40, 90, 180 or 360.\n");
#elif defined(PLATFORM_ESP32C5)
        SHELL_PRINTF("  no arg: show the core clock; <mhz>: 40, 80 or 240.\n");
#elif defined(PLATFORM_ESP32S31)
        SHELL_PRINTF("  no arg: show the core clock; probe: measure it;\n");
        SHELL_PRINTF("  <mhz>: 80, 160 or 320 (the 320 MHz CPLL), or 40 (crystal) "
                     "with PSRAM at 40 MHz or less.\n");
#elif defined(PLATFORM_MSP430)
        SHELL_PRINTF("  no arg: show the core clock; <mhz>: 1, 4, 8 or 16 "
                     "(the DCO; SMCLK follows, at most 8 MHz).\n");
#else
        SHELL_PRINTF("  no arg: show the core clock; <mhz>: request a frequency "
                     "(96, or turbo: 192 on Apollo4, 250 on Apollo510).\n");
#endif
        return;
    }

#if defined(PLATFORM_MSP430)
    /* The DCO moves, SMCLK with it; the console, the link UART and the
     * htimer are set again for the new SMCLK, or the change is refused. */
    if (req <= 16u) {
        (void)tiku_cpu_msp430_clock_set(req * 1000000UL);
    }
#else
    tiku_cpu_freq_init((unsigned int)req);
#endif
    now = TIKU_HZ_TO_MHZ(tiku_cpu_mclk_hz());
    if (now == req) {
        SHELL_PRINTF("CPU: %lu MHz\n", now);
    } else {
        SHELL_PRINTF("CPU: %lu MHz (requested %lu not applied)\n", now, req);
    }
}
