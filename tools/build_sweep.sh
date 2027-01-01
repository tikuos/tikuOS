#!/bin/sh
#
# Tiku Operating System v0.06
# Simple. Persistent. Intelligent.
# http://tiku-os.org
#
# Authors: Ambuj Varshney <ambuj@tiku-os.org>
#
# build_sweep.sh - build each MCU in TARGETS, then run make lint.
#
# Prints every target's text, data and bss sizes, or the first error lines of
# a failed build, and exits 1 when any build or the lint fails.  The ESP32-P4
# is not in TARGETS: its build needs a P4_PROFILE.
#
# SPDX-License-Identifier: Apache-2.0

# main.elf is one file at the repository root, shared by every target, and a
# build that fails to link leaves the previous target's ELF there for `size` to
# report.  Each target removes it before building.
#
# Usage:
#   tools/build_sweep.sh                 # every target + lint
#   tools/build_sweep.sh --no-lint       # builds only
#   tools/build_sweep.sh -j4             # pass jobs through to make

set -u

JOBS="-j8"
RUN_LINT=1
for arg in "$@"; do
    case "$arg" in
        --no-lint) RUN_LINT=0 ;;
        -j*)       JOBS="$arg" ;;
        *) echo "usage: $0 [--no-lint] [-jN]" >&2; exit 2 ;;
    esac
done

SHELL_FLAGS="TIKU_SHELL_ENABLE=1 TIKU_SHELL_BASIC_ENABLE=1"

# "<mcu>|<extra make flags>".  The MSP430 takes no BASIC: the Makefile
# refuses it there.
TARGETS="
nrf54lm20a|$SHELL_FLAGS
nrf54lm20b|$SHELL_FLAGS
nrf54l15|$SHELL_FLAGS
nrf54l10|$SHELL_FLAGS
nrf54l10|$SHELL_FLAGS TIKU_CONSOLE=rtt
nrf54lv10a|$SHELL_FLAGS
apollo4l|$SHELL_FLAGS
apollo4p|$SHELL_FLAGS
apollo510|$SHELL_FLAGS
apollo510b|$SHELL_FLAGS
apollo510|$SHELL_FLAGS BOARD=tikucomputer_apollo
apollo510|$SHELL_FLAGS BOARD=tikucomputer_apollo TIKU_CONSOLE=uart
rp2350|$SHELL_FLAGS
stm32n6|$SHELL_FLAGS
ra8p1|$SHELL_FLAGS
esp32c61|$SHELL_FLAGS
esp32c3|$SHELL_FLAGS
esp32c5|$SHELL_FLAGS
msp430fr5994|TIKU_SHELL_ENABLE=1
msp430fr5994|TIKU_SHELL_ENABLE=1 BOARD=tikucomputer_msp
msp430fr5994|TIKU_SHELL_ENABLE=1 BOARD=tikucomputer_msp EXTRA_CFLAGS=-DTIKU_BOARD_CONSOLE_SEL=1
msp430fr5994|TIKU_SHELL_ENABLE=1 BOARD=tikucomputer_apollo_msp
msp430fr5994|TIKU_SHELL_ENABLE=1 BOARD=tikucomputer_apollo_msp EXTRA_CFLAGS=-DTIKU_BOARD_CONSOLE_SEL=1
"

# The `... | while read` loop below runs in a subshell, where a counter does
# not survive the pipe, so failures are appended to a file instead.
FAILFILE=$(mktemp) || exit 2
trap 'rm -f "$FAILFILE"' EXIT
: > "$FAILFILE"

printf '%-14s %-6s %9s %7s %9s  %s\n' TARGET STATUS TEXT DATA BSS FLAGS
printf '%s\n' '---------------------------------------------------------------------'

# One target per line: the flag lists contain spaces, and splitting on words
# would make each flag a target of its own.
printf '%s\n' "$TARGETS" | while IFS= read -r entry; do
    [ -n "$entry" ] || continue
    mcu=$(printf '%s' "$entry" | cut -d'|' -f1)
    flags=$(printf '%s' "$entry" | cut -d'|' -f2-)
    [ -n "$mcu" ] || continue

    rm -f main.elf "build/$mcu/main.elf"  # never measure a stale ELF
    log=$(make MCU="$mcu" $flags $JOBS 2>&1)
    if [ ! -f main.elf ] && [ ! -f "build/$mcu/main.elf" ]; then
        printf '%-14s %-6s %9s %7s %9s  %s\n' "$mcu" FAIL - - - "$flags"
        printf '%s\n' "$log" | grep -E 'error:|Error [0-9]|overflowed|ERROR' \
            | head -4 | sed 's/^/      /'
        echo "$mcu" >> "$FAILFILE"
        continue
    fi
    set -- $(printf '%s\n' "$log" | awk '/^ *text/ {getline; print $1, $2, $3}')
    printf '%-14s %-6s %9s %7s %9s  %s\n' "$mcu" OK "${1:--}" "${2:--}" \
        "${3:--}" "$flags"
done

if [ "$RUN_LINT" -eq 1 ]; then
    printf '%s\n' '---------------------------------------------------------------------'
    if make lint >/dev/null 2>&1; then
        echo "lint           OK"
    else
        echo "lint           FAIL"
        make lint 2>&1 | grep -v '^make' | head -6 | sed 's/^/      /'
        echo lint >> "$FAILFILE"
    fi
fi

fails=$(wc -l < "$FAILFILE" | tr -d ' ')
printf '%s\n' '---------------------------------------------------------------------'
if [ "$fails" -eq 0 ]; then
    echo "sweep: all green"
    exit 0
fi
echo "sweep: $fails failure(s): $(tr '\n' ' ' < "$FAILFILE")"
exit 1
