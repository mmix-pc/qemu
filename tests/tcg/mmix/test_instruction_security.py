#!/usr/bin/env python3
#
# SPDX-License-Identifier: GPL-2.0-or-later

import pytest

from cases.common import *
from lib.execution import run_elf_test


@pytest.mark.parametrize("rc", [0, 2])
def test_cached_negative_instruction_after_put_rk(qemu, workdir, rc):
    negative = 1 << 63
    handler = negative | 0x3000
    target = negative | 0x2004
    operation = insn(ADDUI, R240, R240, 1)
    setup = [
        insn(PUTI, SR_C, 0, rc),
        *set_octa(R230, handler), insn(PUT, SR_TT, 0, R230),
        *set_octa(R231, negative | 0x2000),
        wyde(SETL, R232, 0), wyde(SETL, R240, 0),
        insn(GOI, R233, R231, 0),
    ]
    loop = [
        insn(PUT, SR_K, 0, R232),
        operation,
        *set_octa(R232, RQ_PROGRAM_P),
        insn(GOI, R233, R231, 0),
    ]
    observe = [
        insn(GET, R224, 0, SR_Q), insn(GET, R225, 0, SR_WW),
        insn(GET, R226, 0, SR_XX), wyde(SETL, R255, 0), halt(),
    ]
    payload = program_with_regions((0x1000, setup), (0x2000, loop),
                                   (0x3000, observe))
    run_elf_test(qemu, workdir, MMIXELFTest(
        f"cached-negative-instruction-after-put-rk-{rc}",
        elf64_image(0, payload, entry=negative | 0x1000,
                    virtual_address=negative),
        pc=handler + (len(observe) - 1) * 4,
        regs={R240: 2, R224: RQ_PROGRAM_P, R225: target + 4,
              R226: negative | RQ_PROGRAM_P | int.from_bytes(operation, "big")},
        qemu_args=("-machine", "elf-startup=platform"),
    ))
