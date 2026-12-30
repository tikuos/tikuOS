#!/usr/bin/env python3
#
# Tiku Operating System v0.06
# Simple. Persistent. Intelligent.
# http://tiku-os.org
#
# Authors: Ambuj Varshney <ambuj@tiku-os.org>
#
# check_msp430_carry.py - 32-bit sums whose carry the compiler lost.
#
# SPDX-License-Identifier: Apache-2.0
"""Find an ADDC or SUBC in an MSP430 image that takes a wrong carry.

A 32-bit sum is two instructions, ADD and ADDC, with the carry between them.
msp430-elf-gcc 9.3.1 can put a step of a spilled pointer there, such as
`ADDA #2, R15`, and ADDA sets the carry too: the high half is then wrong, with
no diagnostic.  Seen at -O1 and -Os where a sum read a term through a pointer
that had no register left.  A smaller function, or an index in place of the
pointer, makes the compiler give other code.

objdump shows the 128 bytes below each 64 KB as interrupt vectors, whatever
is there.  Those, and what follows them up to the next label, go unexamined.
"""
import re
import subprocess
import sys

# Instructions that take the carry, that leave it alone, and whose carry a
# sum or a shift of several words means to pass on.
TAKES = re.compile(r'(addc|subc|dadd|rlc|rrc|adc|sbc|dadc)x?(\.[wba])?$')
KEEPS = re.compile(r'(mov|bis|bic|clr|push|pop)[xma]?(\.[wba])?$|swpbx?(\.w)?$|'
                   r'nop$|dint$|eint$|j(c|nc|z|nz|n|ge|l|eq|ne|hs|lo)$')
GIVES = re.compile(r'(add|addc|sub|subc|dadd|dadc|adc|sbc|rla|rlc|rra|rrc|rru|'
                   r'cmp|bit|inc|incd|dec|decd)x?(\.[wb])?$|'
                   r'(rlam|rram|rrum|rrcm)(\.w)?$|(clrc|setc)$')
# After these the next instruction is reached from somewhere else.
LEAVES = re.compile(r'(jmp|br|bra|ret|reta|reti)$')

LABEL = re.compile(r'^[0-9a-f]+ <(.*)>:$')
CODE = re.compile(r'^\s*([0-9a-f]+):\t(?:[0-9a-f]{2} )+\s*\t'
                  r'(?:rpt [^{]*\{\s*)?([a-z.]+)\s*([^;]*)')


def lost_carries(listing):
    """Yield (function, address, instruction, the one that set its carry)."""
    function = carry = None
    vectors = False
    for line in listing.splitlines():
        label = LABEL.match(line)
        if label:
            carry = None
            vectors = False
            if not label.group(1).startswith('.L'):
                function = label.group(1)
            continue
        code = CODE.match(line)
        if not code:
            continue
        address, name = code.group(1), code.group(2)
        vectors = vectors or name == 'interrupt'
        if vectors:
            continue
        text = ' '.join((name + ' ' + code.group(3)).split())
        if TAKES.match(name) and carry and not GIVES.match(carry.split()[0]):
            yield function, address, text, carry
        if LEAVES.match(name) or name.startswith('call'):
            carry = None
        elif not KEEPS.match(name):
            carry = text


def main():
    if len(sys.argv) != 3:
        sys.exit('usage: check_msp430_carry.py <objdump> <image>')
    listing = subprocess.run([sys.argv[1], '-d', sys.argv[2]], check=True,
                             capture_output=True, text=True).stdout
    found = list(lost_carries(listing))
    for function, address, text, carry in found:
        print('%s: %s at 0x%s: `%s` takes the carry of `%s`: a compiler error,'
              ' see tools/check_msp430_carry.py' %
              (sys.argv[2], function, address, text, carry), file=sys.stderr)
    return 1 if found else 0


if __name__ == '__main__':
    sys.exit(main())
