#!/usr/bin/env python3
#
# SPDX-License-Identifier: GPL-2.0-or-later

from .common import *

RETAINED_ASN = 1
CURRENT_ASN = 2
RETAINED_OLD_VALUE = 0x1111111111111111
RETAINED_NEW_VALUE = 0x2222222222222222
RETAINED_PAGE_TABLE = 0x8000
RETAINED_OLD_PAGE = 0xa000
RETAINED_NEW_PAGE = 0xc000
RETAINED_RV = (VM_RV_ROOT2 - VM_PAGE_TABLE_ROOT2 +
               RETAINED_PAGE_TABLE)


def retained_asn_setup():
    retained_bits = RETAINED_ASN << 3

    return [
        *set_octa(R150, RETAINED_PAGE_TABLE),
        *set_octa(R151, retained_bits | 7),
        insn(STOU, R151, R150, R250),
        *set_octa(R151, RETAINED_OLD_PAGE | retained_bits | 7),
        insn(STOUI, R151, R150, 8),
        *set_octa(R152, RETAINED_OLD_PAGE),
        *set_octa(R153, RETAINED_OLD_VALUE),
        insn(STOU, R153, R152, R250),
        *set_octa(R154, RETAINED_NEW_PAGE),
        *set_octa(R155, RETAINED_NEW_VALUE),
        insn(STOU, R155, R154, R250),
        *set_octa(R156, RETAINED_RV | retained_bits),
        insn(PUT, SR_V, 0, R156),
        wyde(SETL, R157, 0x2000),
        insn(LDOU, R166, R157, R250),
        wyde(SETL, R158, 0x2000 | retained_bits),
        wyde(SETL, R159, 0x4000 | retained_bits),
        *set_octa(R149, (1 << 63) | RETAINED_PAGE_TABLE | 8),
        *set_octa(R148, RETAINED_NEW_PAGE | retained_bits | 7),
        insn(STOU, R148, R149, R250),
    ]


def retained_asn_results():
    return [
        insn(PUT, SR_V, 0, R156),
        insn(LDOU, R165, R157, R250),
    ]


def masked_interrupt_request_program():
    timer_compare = (
        privileged_mmio(MMIX_VIRT_TIMER) +
        MMIX_VIRT_TIMER_CONTEXT_BASE +
        MMIX_VIRT_TIMER_CONTEXT_COMPARE
    )
    timer_control = (
        privileged_mmio(MMIX_VIRT_TIMER) +
        MMIX_VIRT_TIMER_CONTEXT_BASE +
        MMIX_VIRT_TIMER_CONTEXT_CONTROL
    )
    intc_enable = (
        privileged_mmio(MMIX_VIRT_INTC) +
        MMIX_VIRT_INTC_CONTEXT_BASE +
        MMIX_VIRT_INTC_CONTEXT_ENABLE
    )
    intc_claim = (
        privileged_mmio(MMIX_VIRT_INTC) +
        MMIX_VIRT_INTC_CONTEXT_BASE +
        MMIX_VIRT_INTC_CONTEXT_CLAIM
    )

    program = [
        insn(PUTI, SR_K, 0, 0),
        *set_octa(R1, intc_enable),
        *set_octa(R2, 1 << MMIX_VIRT_TIMER_IRQ_BASE),
        insn(STOU, R2, R1, R0),
        *set_octa(R3, timer_compare),
        insn(STOU, R0, R3, R0),
        *set_octa(R4, timer_control),
        wyde(SETL, R5, MMIX_VIRT_TIMER_CONTROL_ENABLE |
             MMIX_VIRT_TIMER_CONTROL_IRQ_ENABLE),
        insn(STOU, R5, R4, R0),
        *set_octa(R6, RQ_INTERRUPT_CONTROLLER),
        insn(GET, R20, 0, SR_Q),
        insn(AND, R21, R20, R6),
        branch(BZB, R21, 0xfffe),

        # An active level cannot be cleared by software.
        insn(PUTI, SR_Q, 0, 0),
        insn(GET, R22, 0, SR_Q),

        # Claim and disable the timer to withdraw the device request.
        *set_octa(R7, intc_claim),
        insn(LDOU, R23, R7, R0),
        insn(STOU, R0, R4, R0),

        # Writing the value read from rQ must preserve its latched request.
        insn(GET, R24, 0, SR_Q),
        insn(PUT, SR_Q, 0, R24),
        insn(GET, R25, 0, SR_Q),
        insn(PUTI, SR_Q, 0, 0),
        insn(GET, R26, 0, SR_Q),
        insn(GET, R27, 0, SR_K),
        halt(),
    ]
    return b"".join(program), (len(program) - 1) * 4


MASKED_INTERRUPT_REQUEST = masked_interrupt_request_program()


def deferred_program_request_program():
    handler = 0x100
    prefix = [
        wyde(SETL, R1, handler),
        insn(PUT, SR_TT, 0, R1),
        wyde(SETL, R255, 0x55),
        insn(PUTI, SR_G, 0, 31),
        insn(GET, R30, 0, SR_Q),
        *set_octa(R32, RQ_PROGRAM_B),
        insn(PUT, SR_K, 0, R32),
    ]
    resume_pc = len(b"".join(prefix))
    prefix.extend([
        insn(ADDUI, R33, R33, 1),
        insn(ADDU, R34, R255, R0),
        insn(GET, R35, 0, SR_K),
        insn(GET, R36, 0, SR_Q),
        wyde(SETL, R255, 0),
        halt(),
    ])
    program = program_with_handler(
        prefix,
        handler,
        [
            insn(GET, R40, 0, SR_Q),
            insn(GET, R41, 0, SR_WW),
            insn(GET, R42, 0, SR_XX),
            insn(GET, R43, 0, SR_YY),
            insn(GET, R44, 0, SR_ZZ),
            insn(GET, R45, 0, SR_BB),
            insn(GET, R46, 0, SR_K),
            insn(ADDU, R47, R255, R0),
            insn(PUTI, SR_Q, 0, 0),
            insn(ADDU, R255, R32, R0),
            insn(RESUME, 0, 0, 1),
        ],
    )
    return program, len(b"".join(prefix)) - 4, resume_pc


DEFERRED_PROGRAM_REQUEST = deferred_program_request_program()


def external_dynamic_trap_program():
    handler = 0x100
    timer_compare = (
        privileged_mmio(MMIX_VIRT_TIMER) +
        MMIX_VIRT_TIMER_CONTEXT_BASE +
        MMIX_VIRT_TIMER_CONTEXT_COMPARE
    )
    timer_control = (
        privileged_mmio(MMIX_VIRT_TIMER) +
        MMIX_VIRT_TIMER_CONTEXT_BASE +
        MMIX_VIRT_TIMER_CONTEXT_CONTROL
    )
    intc_enable = (
        privileged_mmio(MMIX_VIRT_INTC) +
        MMIX_VIRT_INTC_CONTEXT_BASE +
        MMIX_VIRT_INTC_CONTEXT_ENABLE
    )
    prefix = [
        insn(PUTI, SR_K, 0, 0),
        *set_octa(R1, intc_enable),
        *set_octa(R2, 1 << MMIX_VIRT_TIMER_IRQ_BASE),
        insn(STOU, R2, R1, R0),
        *set_octa(R3, timer_compare),
        insn(STOU, R0, R3, R0),
        *set_octa(R4, timer_control),
        wyde(SETL, R5, MMIX_VIRT_TIMER_CONTROL_ENABLE |
             MMIX_VIRT_TIMER_CONTROL_IRQ_ENABLE),
        insn(STOU, R5, R4, R0),
        *set_octa(R6, RQ_INTERRUPT_CONTROLLER),
        insn(GET, R20, 0, SR_Q),
        insn(AND, R21, R20, R6),
        branch(BZB, R21, 0xfffe),
        wyde(SETL, R8, 0x55),
        insn(ADDU, R255, R8, R0),
        wyde(SETL, R9, 0x1122),
        insn(PUT, SR_J, 0, R9),
        wyde(SETL, R10, handler),
        insn(PUT, SR_TT, 0, R10),
        insn(PUT, SR_K, 0, R6),
    ]
    resume_pc = len(b"".join(prefix))
    prefix.extend([
        wyde(SETL, R30, 0xee),
        halt(),
    ])
    program = program_with_handler(
        prefix,
        handler,
        [
            insn(GET, R40, 0, SR_Q),
            insn(GET, R41, 0, SR_WW),
            insn(GET, R42, 0, SR_XX),
            insn(GET, R43, 0, SR_YY),
            insn(GET, R44, 0, SR_ZZ),
            insn(GET, R45, 0, SR_BB),
            insn(GET, R46, 0, SR_K),
            insn(ADDU, R47, R255, R0),
            insn(PUTI, SR_Q, 0, 0),
            insn(ADDU, R255, R0, R0),
            halt(),
        ],
    )
    return program, handler + 10 * 4, resume_pc


EXTERNAL_DYNAMIC_TRAP = external_dynamic_trap_program()


def external_dynamic_trap_resume_program():
    handler = 0x200
    timer_base = privileged_mmio(MMIX_VIRT_TIMER)
    intc_base = privileged_mmio(MMIX_VIRT_INTC)
    timer_compare = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                     MMIX_VIRT_TIMER_CONTEXT_COMPARE)
    timer_control = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                     MMIX_VIRT_TIMER_CONTEXT_CONTROL)
    timer_status = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                    MMIX_VIRT_TIMER_CONTEXT_STATUS)
    intc_enable = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                   MMIX_VIRT_INTC_CONTEXT_ENABLE)
    intc_claim = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                  MMIX_VIRT_INTC_CONTEXT_CLAIM)
    intc_complete = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                     MMIX_VIRT_INTC_CONTEXT_COMPLETE)

    prefix = [
        insn(PUTI, SR_K, 0, 0),
        *set_octa(R60, timer_compare),
        *set_octa(R61, timer_control),
        *set_octa(R62, timer_status),
        *set_octa(R63, intc_claim),
        *set_octa(R64, intc_complete),
        *set_octa(R65, intc_enable),
        *set_octa(R66, 1 << MMIX_VIRT_TIMER_IRQ_BASE),
        wyde(SETL, R67, MMIX_VIRT_TIMER_IRQ_BASE),
        wyde(SETL, R68, MMIX_VIRT_TIMER_STATUS_PENDING),
        wyde(SETL, R69, MMIX_VIRT_TIMER_CONTROL_ENABLE |
             MMIX_VIRT_TIMER_CONTROL_IRQ_ENABLE),
        *set_octa(R70, RK_INTERRUPT_CONTROLLER),
        insn(STOU, R66, R65, R0),
        insn(STOU, R0, R60, R0),
        insn(STOU, R69, R61, R0),
        insn(GET, R20, 0, SR_Q),
        insn(AND, R21, R20, R70),
        branch(BZB, R21, 0xfffe),
        wyde(SETL, R8, 0x55),
        insn(ADDU, R255, R8, R0),
        wyde(SETL, R9, 0x1122),
        insn(PUT, SR_J, 0, R9),
        wyde(SETL, R10, handler),
        insn(PUT, SR_TT, 0, R10),
        insn(PUT, SR_K, 0, R70),
    ]
    first_resume_pc = len(b"".join(prefix))
    prefix.extend([
        insn(ADDUI, R30, R30, 1),
        insn(ADDU, R31, R255, R0),
        insn(GET, R32, 0, SR_K),
        insn(STOU, R0, R60, R0),
        insn(STOU, R69, R61, R0),
    ])
    second_resume_pc = len(b"".join(prefix))
    prefix.extend([
        branch(BZ, R0, 2),
        wyde(SETL, R35, 0xdead),
    ])
    prefix.extend([
        insn(ADDUI, R30, R30, 1),
        insn(ADDU, R33, R255, R0),
        insn(GET, R34, 0, SR_K),
        insn(ADDU, R255, R0, R0),
        halt(),
    ])
    program = program_with_handler(
        prefix,
        handler,
        [
            insn(ADDUI, R50, R50, 1),
            insn(GET, R51, 0, SR_Q),
            insn(LDOU, R52, R63, R0),
            insn(STOU, R0, R61, R0),
            insn(STOU, R68, R62, R0),
            insn(STOU, R67, R64, R0),
            insn(PUTI, SR_Q, 0, 0),
            insn(GET, R53, 0, SR_Q),
            insn(GET, R54, 0, SR_WW),
            insn(GET, R55, 0, SR_XX),
            insn(ADDU, R255, R70, R0),
            insn(RESUME, 0, 0, 1),
        ],
    )
    return program, len(b"".join(prefix)) - 4, first_resume_pc, second_resume_pc


EXTERNAL_DYNAMIC_TRAP_RESUME = external_dynamic_trap_resume_program()


def ipi_dynamic_trap_resume_program():
    handler = 0x300
    timer_base = privileged_mmio(MMIX_VIRT_TIMER)
    intc_base = privileged_mmio(MMIX_VIRT_INTC)
    ipi_base = privileged_mmio(MMIX_VIRT_IPI)
    timer_compare = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                     MMIX_VIRT_TIMER_CONTEXT_COMPARE)
    timer_control = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                     MMIX_VIRT_TIMER_CONTEXT_CONTROL)
    timer_status = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                    MMIX_VIRT_TIMER_CONTEXT_STATUS)
    intc_enable = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                   MMIX_VIRT_INTC_CONTEXT_ENABLE)
    intc_claim = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                  MMIX_VIRT_INTC_CONTEXT_CLAIM)
    intc_complete = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                     MMIX_VIRT_INTC_CONTEXT_COMPLETE)
    ipi_send = ipi_base + MMIX_VIRT_IPI_SEND
    ipi_status = (ipi_base + MMIX_VIRT_IPI_CONTEXT_BASE +
                  MMIX_VIRT_IPI_CONTEXT_STATUS)
    ipi_clear = (ipi_base + MMIX_VIRT_IPI_CONTEXT_BASE +
                 MMIX_VIRT_IPI_CONTEXT_CLEAR)
    hardware_requests = RQ_INTERRUPT_CONTROLLER | RQ_IPI

    program = [
        insn(PUTI, SR_K, 0, 0),
        *set_octa(R1, timer_compare),
        *set_octa(R2, timer_control),
        *set_octa(R3, timer_status),
        *set_octa(R4, intc_enable),
        *set_octa(R5, intc_claim),
        *set_octa(R6, intc_complete),
        *set_octa(R7, ipi_send),
        *set_octa(R8, ipi_status),
        *set_octa(R9, ipi_clear),
        *set_octa(R10, 1 << MMIX_VIRT_TIMER_IRQ_BASE),
        wyde(SETL, R11, MMIX_VIRT_TIMER_IRQ_BASE),
        wyde(SETL, R12, MMIX_VIRT_TIMER_CONTROL_ENABLE |
             MMIX_VIRT_TIMER_CONTROL_IRQ_ENABLE),
        wyde(SETL, R13, MMIX_VIRT_TIMER_STATUS_PENDING),
        wyde(SETL, R14, 1),
        *set_octa(R15, hardware_requests),
        *set_octa(R16, RK_IPI),
        *set_octa(R17, handler),
        insn(STOU, R10, R4, R0),
        insn(STOU, R0, R1, R0),
        insn(STOU, R12, R2, R0),
        insn(STOU, R14, R7, R0),
        insn(GET, R20, 0, SR_Q),
        insn(AND, R21, R20, R15),
        insn(CMPU, R22, R21, R15),
        branch(BNZ, R22, 0xfffd),

        # With both requests latched, withdrawing INTC leaves IPI active.
        insn(LDOU, R27, R5, R0),
        insn(PUTI, SR_Q, 0, 0),
        insn(GET, R21, 0, SR_Q),
        insn(STOU, R0, R2, R0),
        insn(STOU, R13, R3, R0),
        insn(STOU, R11, R6, R0),
        insn(PUT, SR_TT, 0, R17),
        insn(PUT, SR_K, 0, R16),
        insn(ADDUI, R30, R30, 1),
        insn(GET, R23, 0, SR_Q),

        # Reassert both sources. The handler withdraws IPI while INTC stays.
        insn(STOU, R0, R1, R0),
        insn(STOU, R12, R2, R0),
        insn(STOU, R14, R7, R0),
        insn(ADDUI, R30, R30, 1),
        insn(GET, R24, 0, SR_Q),
        insn(LDOU, R28, R5, R0),
        insn(STOU, R0, R2, R0),
        insn(STOU, R13, R3, R0),
        insn(STOU, R11, R6, R0),
        insn(PUTI, SR_Q, 0, 0),
        insn(GET, R25, 0, SR_Q),
        insn(GET, R26, 0, SR_K),
        insn(LDOU, R29, R8, R0),
        halt(),
    ]
    halt_pc = (len(program) - 1) * 4
    handler_code = [
        insn(GET, R50, 0, SR_Q),
        insn(LDOU, R51, R8, R0),
        insn(ADDUI, R40, R40, 1),
        insn(STOU, R14, R9, R0),
        insn(PUTI, SR_Q, 0, 0),
        insn(GET, R52, 0, SR_Q),
        insn(ADDU, R255, R16, R0),
        insn(RESUME, 0, 0, 1),
    ]

    return program_with_handler(program, handler, handler_code), halt_pc


IPI_DYNAMIC_TRAP_RESUME = ipi_dynamic_trap_resume_program()


def dynamic_trap_register_stack_program(depth=10):
    interrupted_base = 0x200
    handler_entry = 0x1000
    handler_body = 0x1100
    handler_calls = 0x1200
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("dynamic-trap register-stack sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    def nested_calls(saved_rj_base, leaf):
        instructions = []

        for level in range(depth):
            instructions.extend([
                insn(GET, saved_rj_base + level, 0, SR_J),
                wyde(SETL, R31, level + 1),
                branch(PUSHJ, R31, 4),
                insn(ADDI, R0, R31, 1),
                insn(PUT, SR_J, 0, saved_rj_base + level),
                insn(POP, 1, 0, 0),
            ])
        instructions.extend(leaf)
        return instructions

    main = [
        *set_octa(R80, RQ_PROGRAM_B),
        wyde(SETL, R81, handler_entry),
        insn(PUT, SR_TT, 0, R81),
        wyde(SETL, R82, 0x55),
        insn(ADDU, R255, R82, R83),
        insn(PUT, SR_K, 0, R80),
    ]
    call_pc = len(b"".join(main))
    main.extend([
        branch(PUSHJ, R31, (interrupted_base - call_pc) // 4),
        insn(ADDU, R90, R31, R83),
        insn(GET, R91, 0, SR_O),
        insn(GET, R92, 0, SR_S),
        insn(GET, R93, 0, SR_L),
        insn(GET, R94, 0, SR_J),
        insn(ADDU, R95, R255, R83),
        insn(GET, R96, 0, SR_K),
        insn(ADDU, R255, R83, R83),
        halt(),
    ])
    place(0, main)

    place(interrupted_base, nested_calls(
        R100,
        [
            wyde(SETL, R0, 0x77),
            insn(GET, R211, 0, SR_O),
            insn(GET, R212, 0, SR_S),
            insn(GET, R213, 0, SR_L),
            insn(GET, R20, 3, SR_M),
            insn(GET, R233, 0, SR_O),
            insn(GET, R234, 0, SR_S),
            insn(GET, R235, 0, SR_L),
            insn(ADDU, R210, R0, R83),
            insn(POP, 1, 0, 0),
        ],
    ))

    place(handler_entry, [
        branch(PUSHJ, R255, (handler_body - handler_entry) // 4),
        insn(GET, R230, 0, SR_O),
        insn(GET, R231, 0, SR_S),
        insn(GET, R232, 0, SR_L),
        insn(PUT, SR_J, 0, R200),
        insn(GET, R209, 0, SR_Q),
        insn(PUTI, SR_Q, 0, 0),
        insn(ADDU, R255, R80, R83),
        insn(RESUME, 0, 0, 1),
    ])

    body = [
        insn(ADDU, R200, R255, R83),
        insn(GET, R201, 0, SR_J),
        insn(GET, R203, 0, SR_O),
        insn(GET, R204, 0, SR_S),
        insn(GET, R205, 0, SR_L),
    ]
    body_call_pc = handler_body + len(b"".join(body))
    body.extend([
        branch(PUSHJ, R31, (handler_calls - body_call_pc) // 4),
        insn(ADDU, R202, R31, R83),
        insn(GET, R206, 0, SR_O),
        insn(GET, R207, 0, SR_S),
        insn(GET, R208, 0, SR_L),
        insn(PUT, SR_J, 0, R201),
        insn(POP, 0, 0, 0),
    ])
    place(handler_body, body)

    place(handler_calls, nested_calls(
        R220,
        [
            wyde(SETL, R0, 1),
            insn(POP, 1, 0, 0),
        ],
    ))

    exit_pc = call_pc + 9 * 4
    interrupted_rj = interrupted_base + (depth - 1) * 6 * 4 + 3 * 4
    return bytes(image), exit_pc, call_pc + 4, interrupted_rj


DYNAMIC_TRAP_REGISTER_STACK = dynamic_trap_register_stack_program()


def spill_fault_resume_program(depth=10, protect_before_push=False,
                               nested_handler_stack=False,
                               retained_asn=False):
    sub_base = 0x200
    handler = 0x1000
    page_table = VM_PAGE_TABLE
    stack_pte = VM_STACK_PTE
    physical_stack_pte = (1 << 63) | stack_pte
    current_bits = (CURRENT_ASN << 3) if retained_asn else 0
    current_rv = VM_RV_STACK | current_bits
    stack_page_read_only = INITIAL_STACK | current_bits | 4
    stack_page_rwx = INITIAL_STACK | current_bits | 7
    image = bytearray()
    protect_level = 6

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("spill-fault resume sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    main = [
        *set_octa(R240, page_table),
        wyde(SETL, R241, current_bits | 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R238, VM_STACK_PTP_ADDRESS),
        *set_octa(R239, VM_STACK_PTP | current_bits),
        insn(STOU, R239, R238, R250),
        *set_octa(R242, stack_pte),
        *set_octa(R243, stack_page_read_only),
        *set_octa(R245, stack_page_rwx),
        insn(STOU, R245 if protect_before_push else R243, R242, R250),
        *set_octa(R244, physical_stack_pte),
        *set_octa(R235, INITIAL_STACK | current_bits),
        *set_octa(R246, current_rv),
        wyde(SETL, R247, handler),
        insn(PUT, SR_TT, 0, R247),
        *set_octa(R248, RQ_PROGRAM_W),
        insn(PUT, SR_K, 0, R248),
        *set_octa(R249, RQ_PROGRAM_B),
        insn(PUT, SR_Q, 0, R249),
        *(retained_asn_setup() if retained_asn else []),
        insn(PUT, SR_V, 0, R246),
    ]
    call_pc = len(b"".join(main))
    main.extend([
        branch(PUSHJ, R31, (sub_base - call_pc) // 4),
        insn(ADDI, R225, R31, 0),
        insn(GET, R226, 0, SR_O),
        insn(GET, R227, 0, SR_S),
        insn(GET, R228, 0, SR_L),
        insn(GET, R229, 0, SR_Q),
        insn(GET, R230, 0, SR_K),
        *(retained_asn_results() if retained_asn else []),
        halt(),
    ])
    place(0, main)

    nested = []
    for level in range(depth):
        nested.extend((
            insn(GET, R100 + level, 0, SR_J),
            wyde(SETL, R31, level + 1),
        ))
        if protect_before_push and level == protect_level:
            # Local growth leaves PUSHJ one additional spill slot short.
            nested.extend((
                insn(STOUI, R243, R244, 0),
                insn(LDVTS, R234, R235, R250),
            ))
        nested.extend((
            branch(PUSHJ,
                   R255 if protect_before_push and level == protect_level
                   else R31,
                   4),
            insn(ADDI, R0, R31, 1),
            insn(PUT, SR_J, 0, R100 + level),
            insn(POP, 1, 0, 0),
        ))
    nested.extend([
        wyde(SETL, R0, 1),
        insn(POP, 1, 0, 0),
    ])
    place(sub_base, nested)

    if nested_handler_stack:
        nested_handler = 0x1080
        handler_body = 0x1100
        outer = [
            insn(ADDUI, R220, R220, 1),
            insn(CMPUI, R219, R220, 1),
            branch(BNZ, R219, (nested_handler - handler - 8) // 4),
            *([
                insn(LDVTS, R160, R158, R250),
                insn(LDVTS, R162, R159, R250),
            ] if retained_asn else []),
            insn(GET, R180, 0, SR_WW),
            insn(GET, R181, 0, SR_XX),
            insn(GET, R182, 0, SR_YY),
            insn(GET, R183, 0, SR_ZZ),
            insn(GET, R184, 0, SR_BB),
            insn(ADDU, R185, R255, R250),
            insn(PUT, SR_K, 0, R248),
        ]
        handler_call_pc = handler + len(b"".join(outer))
        outer.extend([
            branch(PUSHJ, R255,
                   (handler_body - handler_call_pc) // 4),
            insn(PUT, SR_WW, 0, R180),
            insn(PUT, SR_XX, 0, R181),
            insn(PUT, SR_YY, 0, R182),
            insn(PUT, SR_ZZ, 0, R183),
            insn(PUT, SR_BB, 0, R184),
            insn(PUT, SR_J, 0, R185),
            insn(STOUI, R245, R244, 0),
            insn(LDVTS, R234, R235, R250),
            insn(GET, R186, 0, SR_Q),
            insn(PUTI, SR_Q, 0, 0),
            insn(ADDU, R255, R248, R250),
            insn(RESUME, 0, 0, 1),
        ])
        place(handler, outer)
        place(nested_handler, [
            insn(ADDUI, R220, R220, 1),
            *([
                insn(LDVTS, R161, R158, R250),
            ] if retained_asn else []),
            insn(STOUI, R245, R244, 0),
            insn(LDVTS, R234, R235, R250),
            insn(GET, R163, 0, SR_Q),
            insn(PUTI, SR_Q, 0, 0),
            insn(ADDU, R255, R248, R250),
            insn(RESUME, 0, 0, 1),
        ])
        place(handler_body, [insn(POP, 0, 0, 0)])
    else:
        place(handler, [
            insn(ADDUI, R220, R220, 1),
            insn(GET, R221, 0, SR_Q),
            insn(GET, R222, 0, SR_XX),
            insn(GET, R223, 0, SR_WW),
            insn(GET, R224, 0, SR_S),
            insn(STOUI, R245, R244, 0),
            insn(GET, R231, 0, SR_K),
            insn(LDVTS, R234, R235, R250),
            insn(PUTI, SR_Q, 0, 0),
            insn(ADDU, R255, R248, R250),
            insn(RESUME, 0, 0, 1),
        ])

    exit_pc = (len(main) - 1) * 4
    result = depth + 4 if protect_before_push else depth + 1
    return bytes(image), exit_pc, result


SPILL_FAULT_LOCAL_GROWTH = spill_fault_resume_program()
SPILL_FAULT_PUSHJ = spill_fault_resume_program(protect_before_push=True)
NESTED_HANDLER_SPILL_FAULT = spill_fault_resume_program(
    protect_before_push=True, nested_handler_stack=True)
RETAINED_ASN_SPILL_FAULT = spill_fault_resume_program(
    protect_before_push=True, nested_handler_stack=True, retained_asn=True)


def continuation_page_spill_program(*, masked=False, chained=False):
    sub_base = 0x200
    handler = 0x1000
    continuation_page = 0x12000
    physical_stack_pte = (1 << 63) | VM_STACK_PTE
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("continuation-page sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    main = [
        *set_octa(R240, VM_PAGE_TABLE),
        wyde(SETL, R241, 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R238, VM_STACK_PTP_ADDRESS),
        *set_octa(R239, VM_STACK_PTP),
        insn(STOU, R239, R238, R250),
        *set_octa(R242, VM_STACK_PTE),
        *set_octa(R243, INITIAL_STACK | 4),
        insn(STOU, R243, R242, R250),
        *set_octa(R244, physical_stack_pte),
        *set_octa(R245, continuation_page | 2),
        insn(PUT, SR_C, R0, R245),
        wyde(SETL, R247, handler),
        insn(PUT, SR_TT, R0, R247),
        *set_octa(R248, 0 if masked else RQ_STACK_OVERFLOW),
        insn(PUT, SR_K, R0, R248),
        *set_octa(R246, VM_RV_STACK),
        insn(PUT, SR_V, R0, R246),
    ]
    if masked:
        main.append(insn(PUTI, SR_U, 0, 0))
    main.append(wyde(SETL, R0, 0x55))
    main.append(branch(PUSHJ, R31,
                       (sub_base - len(b"".join(main))) // 4))
    main.append(halt())
    place(0, main)

    nested = []
    depth = 6 if masked else 10
    for level in range(depth):
        nested.extend((
            insn(GET, R100 + level, R0, SR_J),
            wyde(SETL, R31, level + 1),
            branch(PUSHJ, R31, 4),
            insn(ADDI, R0, R31, 1),
            insn(PUT, SR_J, R0, R100 + level),
            insn(POP, 1, 0, 0),
        ))
    if masked:
        # Growing rL spills into the continuation page. The following
        # GET must see the request within the same translated block.
        nested.extend((
            insn(GET, R100 + depth, R0, SR_J),
            wyde(SETL, R31, depth + 1),
            insn(GET, R250, R0, SR_Q),
            insn(GET, R251, R0, SR_U),
            halt(),
        ))
        place(sub_base, nested)
        exit_pc = sub_base + (len(nested) - 1) * 4
        return bytes(image), exit_pc, continuation_page | 2

    nested.extend((wyde(SETL, R0, 1), insn(POP, 1, 0, 0)))
    # A self-call warms the direct link before PUSHJ itself spills.
    place(sub_base, [branch(PUSHJ, R31, 0)] if chained else nested)

    place(handler, [
        insn(GET, R220, R0, SR_Q),
        insn(GET, R221, R0, SR_WW),
        insn(GET, R222, R0, SR_S),
        insn(GET, R223, R0, SR_C),
        *set_octa(R224, (1 << 63) | continuation_page),
        insn(LDOU, R225, R224, R0),
        wyde(SETL, R255, 0),
        halt(),
    ])

    return bytes(image), handler + 10 * 4, continuation_page | 2


CONTINUATION_PAGE_SPILL = continuation_page_spill_program()
MASKED_PAGE_SPILL = continuation_page_spill_program(masked=True)
CHAINED_PAGE_SPILL = continuation_page_spill_program(chained=True)


def fill_fault_resume_program(depth=10):
    sub_base = 0x200
    handler = 0x1000
    page_table = VM_PAGE_TABLE
    stack_pte = VM_STACK_PTE
    physical_stack_pte = (1 << 63) | stack_pte
    stack_page_write_only = INITIAL_STACK | 2
    stack_page_rwx = INITIAL_STACK | 7
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("fill-fault resume sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    main = [
        *set_octa(R240, page_table),
        wyde(SETL, R241, 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R238, VM_STACK_PTP_ADDRESS),
        *set_octa(R239, VM_STACK_PTP),
        insn(STOU, R239, R238, R250),
        *set_octa(R242, stack_pte),
        *set_octa(R243, stack_page_write_only),
        *set_octa(R245, stack_page_rwx),
        insn(STOU, R245, R242, R250),
        *set_octa(R244, physical_stack_pte),
        *set_octa(R235, INITIAL_STACK),
        *set_octa(R246, VM_RV_STACK),
        wyde(SETL, R247, handler),
        insn(PUT, SR_TT, 0, R247),
        *set_octa(R248, RQ_PROGRAM_R),
        insn(PUT, SR_K, 0, R248),
        *set_octa(R249, RQ_PROGRAM_B),
        insn(PUT, SR_Q, 0, R249),
        insn(PUT, SR_V, 0, R246),
    ]
    call_pc = len(b"".join(main))
    main.extend([
        branch(PUSHJ, R31, (sub_base - call_pc) // 4),
        insn(ADDI, R225, R31, 0),
        insn(GET, R226, 0, SR_O),
        insn(GET, R227, 0, SR_S),
        insn(GET, R228, 0, SR_L),
        insn(GET, R229, 0, SR_Q),
        insn(GET, R230, 0, SR_K),
        halt(),
    ])
    place(0, main)

    nested = []
    for level in range(depth):
        nested.extend([
            insn(GET, R100 + level, 0, SR_J),
            wyde(SETL, R31, level + 1),
            branch(PUSHJ, R31, 4),
            insn(ADDI, R0, R31, 1),
            insn(PUT, SR_J, 0, R100 + level),
            insn(POP, 1, 0, 0),
        ])
    nested.extend([
        wyde(SETL, R0, 1),
        insn(STOUI, R243, R244, 0),
        insn(LDVTS, R234, R235, R250),
        insn(POP, 1, 0, 0),
    ])
    place(sub_base, nested)

    place(handler, [
        insn(ADDUI, R220, R220, 1),
        insn(GET, R221, 0, SR_Q),
        insn(GET, R222, 0, SR_XX),
        insn(GET, R223, 0, SR_WW),
        insn(GET, R224, 0, SR_S),
        insn(GET, R231, 0, SR_K),
        insn(CMPUI, R219, R220, 1),
        branch(BNZ, R219, 2),
        insn(ADDU, R232, R221, R250),
        insn(CMPUI, R219, R220, 2),
        branch(BNZ, R219, 3),
        insn(STOUI, R245, R244, 0),
        insn(LDVTS, R234, R235, R250),
        insn(PUTI, SR_Q, 0, 0),
        insn(ADDU, R255, R248, R250),
        insn(RESUME, 0, 0, 1),
    ])

    exit_pc = call_pc + 7 * 4
    return bytes(image), exit_pc, depth + 1


FILL_FAULT_RESUME = fill_fault_resume_program()


def high_rl_partial_pop_fill_fault_program():
    handler = 0x1000
    sub_base = 0x400
    saved_rl = 200
    saved_rg = 240
    saved_globals = MMIX_REGS - saved_rg
    saved_specials = 12
    stack_base = INITIAL_STACK + 0x1f00
    context_top = stack_base + (saved_specials + saved_globals + 1 +
                                saved_rl) * 8
    marker = context_top - (saved_specials + saved_globals + 1) * 8
    upper_stack_page = INITIAL_STACK + 0x2000
    upper_stack_pte = VM_STACK_PTE + 8
    physical_lower_stack_pte = (1 << 63) | VM_STACK_PTE
    physical_upper_stack_pte = (1 << 63) | upper_stack_pte
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("high-rL POP fill-fault sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    main = [
        *set_octa(R32, context_top),
        *set_octa(R33, saved_rg << 56),
        insn(STOU, R33, R32, R250),
        *set_octa(R34, marker),
        wyde(SETL, R35, saved_rl),
        insn(STOU, R35, R34, R250),
        insn(UNSAVE, 0, 0, R32),
        *set_octa(R240, VM_PAGE_TABLE),
        wyde(SETL, R241, 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R240, VM_STACK_PTP_ADDRESS),
        *set_octa(R241, VM_STACK_PTP),
        insn(STOU, R241, R240, R250),
        *set_octa(R240, physical_lower_stack_pte),
        *set_octa(R241, INITIAL_STACK | 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R240, physical_upper_stack_pte),
        *set_octa(R241, upper_stack_page | 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R240, physical_lower_stack_pte),
        *set_octa(R241, INITIAL_STACK | 7),
        *set_octa(R242, INITIAL_STACK),
        *set_octa(R243, RQ_PROGRAM_R),
        wyde(SETL, R246, handler),
        insn(PUT, SR_TT, 0, R246),
        insn(PUT, SR_K, 0, R243),
        *set_octa(R246, VM_RV_STACK),
        insn(PUT, SR_V, 0, R246),
    ]
    call_pc = len(b"".join(main))
    main.extend([
        branch(PUSHJ, R150, (sub_base - call_pc) // 4),
        insn(ADDU, R247, R150, R250),
        insn(GET, R248, 0, SR_O),
        insn(GET, R249, 0, SR_S),
        insn(GET, R250, 0, SR_L),
        wyde(SETL, R255, 0),
        halt(),
    ])
    place(0, main)

    place(sub_base, [
        wyde(SETL, R199, 0x77),
        wyde(SETL, R136, 0x66),
        *set_octa(R246, INITIAL_STACK | 2),
        insn(STOU, R246, R240, R250),
        insn(LDVTS, R246, R242, R250),
        insn(POP, 200, 0, 0),
    ])

    place(handler, [
        insn(GET, R244, 0, SR_L),
        insn(GET, R245, 0, SR_S),
        insn(ADDU, R251, R136, R250),
        insn(STOU, R241, R240, R250),
        insn(LDVTS, R246, R242, R250),
        insn(GET, R246, 0, SR_Q),
        insn(PUTI, SR_Q, 0, 0),
        insn(ADDU, R255, R243, R250),
        insn(RESUME, 0, 0, 1),
    ])

    exit_pc = call_pc + 6 * 4
    return bytes(image), exit_pc, stack_base, upper_stack_page


HIGH_RL_PARTIAL_POP_FILL_FAULT = high_rl_partial_pop_fill_fault_program()


def unsave_fault_resume_program():
    handler = 0x1000
    snapshots = 0x1800
    page_table = VM_PAGE_TABLE
    stack_pte = VM_STACK_PTE
    physical_stack_pte = (1 << 63) | stack_pte
    stack_page_write_only = INITIAL_STACK | 2
    stack_page_rwx = INITIAL_STACK | 7
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("UNSAVE-fault resume sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    main = [
        *set_octa(R239, snapshots),
        *set_octa(R240, page_table),
        wyde(SETL, R241, 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R238, VM_STACK_PTP_ADDRESS),
        *set_octa(R239, VM_STACK_PTP),
        insn(STOU, R239, R238, R250),
        *set_octa(R242, stack_pte),
        *set_octa(R243, stack_page_write_only),
        *set_octa(R245, stack_page_rwx),
        insn(STOU, R245, R242, R250),
        *set_octa(R244, physical_stack_pte),
        *set_octa(R235, INITIAL_STACK),
        *set_octa(R246, VM_RV_STACK),
        wyde(SETL, R247, handler),
        insn(PUT, SR_TT, 0, R247),
        *set_octa(R248, RQ_PROGRAM_R),
        insn(PUT, SR_K, 0, R248),
        *set_octa(R249, RQ_PROGRAM_B),
        insn(PUT, SR_Q, 0, R249),
        insn(PUT, SR_V, 0, R246),
        wyde(SETL, R0, 0x11),
        wyde(SETL, R1, 0x22),
        wyde(SETL, R60, 0x3344),
        insn(SAVE, R32, 0, 0),
        insn(STOUI, R243, R244, 0),
        insn(LDVTS, R234, R235, R250),
    ]
    unsave_pc = len(b"".join(main))
    main.extend([
        insn(UNSAVE, 0, 0, R32),
        insn(LDOUI, R220, R239, 0),
        insn(LDOUI, R221, R239, 8),
        insn(LDOUI, R222, R239, 16),
        insn(LDOUI, R223, R239, 24),
        insn(LDOUI, R224, R239, 32),
        insn(LDOUI, R231, R239, 40),
        insn(GET, R226, 0, SR_O),
        insn(GET, R227, 0, SR_S),
        insn(GET, R228, 0, SR_L),
        insn(GET, R229, 0, SR_Q),
        insn(GET, R230, 0, SR_K),
        halt(),
    ])
    place(0, main)

    place(handler, [
        insn(LDOUI, R220, R239, 0),
        insn(ADDUI, R220, R220, 1),
        insn(STOUI, R220, R239, 0),
        insn(GET, R221, 0, SR_Q),
        insn(STOUI, R221, R239, 8),
        insn(GET, R222, 0, SR_XX),
        insn(STOUI, R222, R239, 16),
        insn(GET, R223, 0, SR_WW),
        insn(STOUI, R223, R239, 24),
        insn(GET, R224, 0, SR_S),
        insn(STOUI, R224, R239, 32),
        insn(GET, R231, 0, SR_K),
        insn(STOUI, R231, R239, 40),
        insn(GET, R238, 0, SR_WW),
        insn(SUBUI, R238, R238, 4),
        *set_octa(R237, 1 << 63),
        insn(OR, R238, R238, R237),
        *set_octa(R236, int.from_bytes(insn(SWYM, 0, 0, 0), "big")),
        insn(STTUI, R236, R238, 0),
        insn(STOUI, R245, R244, 0),
        insn(LDVTS, R234, R235, R250),
        insn(PUTI, SR_Q, 0, 0),
        insn(ADDU, R255, R248, R250),
        insn(RESUME, 0, 0, 1),
    ])

    exit_pc = unsave_pc + 12 * 4
    return bytes(image), exit_pc, unsave_pc + 4


UNSAVE_FAULT_RESUME = unsave_fault_resume_program()


def forced_translation_pte(address_reg=R186, mask_reg=R187):
    return [
        insn(GET, address_reg, R0, SR_YY),
        *set_octa(mask_reg, 0x1fff),
        insn(ANDN, address_reg, address_reg, mask_reg),
        insn(ORI, address_reg, address_reg, 7),
        insn(PUT, SR_ZZ, 0, address_reg),
    ]


def nested_save_unsave_handlers(handler, nested_handler):
    outer = [
        branch(BNZ, R190, (nested_handler - handler) // 4),
        wyde(SETL, R190, 1),
        insn(LDOUI, R220, R239, 0),
        insn(ADDUI, R220, R220, 1),
        insn(STOUI, R220, R239, 0),
        insn(GET, R180, 0, SR_WW),
        insn(GET, R181, 0, SR_XX),
        insn(GET, R182, 0, SR_YY),
        insn(GET, R183, 0, SR_ZZ),
        insn(GET, R184, 0, SR_BB),
        insn(ADDU, R185, R255, R250),
        insn(SAVE, R33, 0, 0),
        insn(ADDUI, R61, R33, 0),
        insn(UNSAVE, 0, 0, R61),
        insn(PUT, SR_WW, 0, R180),
        insn(PUT, SR_XX, 0, R181),
        insn(PUT, SR_YY, 0, R182),
        insn(PUT, SR_ZZ, 0, R183),
        insn(PUT, SR_BB, 0, R184),
        insn(PUT, SR_J, 0, R185),
        *forced_translation_pte(),
        wyde(SETL, R255, 0),
        insn(RESUME, 0, 0, 1),
    ]
    nested = [
        insn(LDOUI, R220, R239, 0),
        insn(ADDUI, R220, R220, 1),
        insn(STOUI, R220, R239, 0),
        *forced_translation_pte(),
        wyde(SETL, R255, 0),
        insn(RESUME, 0, 0, 1),
    ]
    return outer, nested


def nested_save_unsave_restart_program(outer_save_fault):
    main_address = 0x200
    handler = 0x1000
    nested_handler = 0x1100
    count_address = (1 << 63) | 0x1800
    page_table = VM_PAGE_TABLE
    stack_pte = VM_STACK_PTE
    physical_page_table = (1 << 63) | page_table
    physical_stack_pte = (1 << 63) | stack_pte
    stack_page_rwx = INITIAL_STACK | 7
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("nested SAVE/UNSAVE sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    bootstrap = [
        *set_octa(R20, (1 << 63) | main_address),
        insn(GO, R21, R20, R250),
    ]
    place(0, bootstrap)

    main = [
        *set_octa(R239, count_address),
        *set_octa(R240, physical_page_table),
        wyde(SETL, R241, 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R237, (1 << 63) | VM_STACK_PTP_ADDRESS),
        *set_octa(R238, VM_STACK_PTP),
        insn(STOU, R238, R237, R250),
        *set_octa(R242, physical_stack_pte),
        *set_octa(R243, stack_page_rwx),
        insn(STOU, R243, R242, R250),
        *set_octa(R235, INITIAL_STACK),
        *set_octa(R245, VM_RV_STACK),
        *set_octa(R246, VM_RV_STACK | 1),
        *set_octa(R247, (1 << 63) | handler),
        insn(PUT, SR_T, 0, R247),
        wyde(SETL, R0, 0x11),
        wyde(SETL, R1, 0x22),
        *set_octa(R40, 0x1122334455667788),
    ]
    if outer_save_fault:
        main.extend([
            insn(PUT, SR_V, 0, R246),
            insn(LDVTS, R234, R235, R250),
            insn(SAVE, R32, 0, 0),
            insn(ADDUI, R60, R32, 0),
        ])
    else:
        main.extend([
            insn(PUT, SR_V, 0, R245),
            insn(SAVE, R32, 0, 0),
            insn(ADDUI, R60, R32, 0),
            insn(PUT, SR_V, 0, R246),
            insn(LDVTS, R234, R235, R250),
        ])
    main.extend([
        insn(UNSAVE, 0, 0, R60),
        insn(CMPUI, R70, R0, 0x11),
        branch(BNZ, R70, 5),
        insn(CMPUI, R71, R1, 0x22),
        branch(BNZ, R71, 3),
        wyde(SETL, R200, 1),
        jump(JMP, 2),
        wyde(SETL, R200, 0xdead),
        insn(LDOUI, R201, R239, 0),
        halt(),
    ])
    place(main_address, main)

    outer, nested = nested_save_unsave_handlers(handler, nested_handler)
    place(handler, outer)
    place(nested_handler, nested)

    return bytes(image), (1 << 63) | (main_address + (len(main) - 1) * 4)


def nested_fill_save_unsave_program(depth=40):
    main_address = 0x200
    subroutine = 0x800
    handler = 0x8000
    nested_handler = 0x8100
    count_address = (1 << 63) | 0x9000
    page_table = VM_PAGE_TABLE
    stack_pte = VM_STACK_PTE
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("nested register-stack fill sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    place(0, [
        *set_octa(R20, (1 << 63) | main_address),
        insn(GO, R21, R20, R250),
    ])

    main = [
        *set_octa(R239, count_address),
        *set_octa(R240, (1 << 63) | page_table),
        wyde(SETL, R241, 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R237, (1 << 63) | VM_STACK_PTP_ADDRESS),
        *set_octa(R238, VM_STACK_PTP),
        insn(STOU, R238, R237, R250),
        *set_octa(R242, (1 << 63) | stack_pte),
        *set_octa(R243, INITIAL_STACK | 7),
        insn(STOU, R243, R242, R250),
        *set_octa(R243, (INITIAL_STACK + 0x2000) | 7),
        insn(STOUI, R243, R242, 8),
        *set_octa(R245, VM_RV_STACK),
        *set_octa(R246, VM_RV_STACK | 1),
        *set_octa(R247, (1 << 63) | handler),
        insn(PUT, SR_T, 0, R247),
        insn(PUT, SR_V, 0, R245),
        *set_octa(R236, INITIAL_STACK + 0x2000),
    ]
    call_pc = main_address + len(b"".join(main))
    main.extend([
        branch(PUSHJ, R31, (subroutine - call_pc) // 4),
        insn(ADDI, R225, R31, 0),
        insn(GET, R226, 0, SR_O),
        insn(GET, R227, 0, SR_S),
        insn(GET, R228, 0, SR_L),
        insn(CMPUI, R70, R225, depth + 1),
        branch(BNZ, R70, 3),
        wyde(SETL, R200, 1),
        jump(JMP, 2),
        wyde(SETL, R200, 0xdead),
        insn(LDOUI, R201, R239, 0),
        halt(),
    ])
    place(main_address, main)

    nested = []
    for level in range(depth):
        nested.extend([
            insn(GET, R100 + level, 0, SR_J),
            wyde(SETL, R31, level + 1),
            branch(PUSHJ, R31, 4),
            insn(ADDI, R0, R31, 1),
            insn(PUT, SR_J, 0, R100 + level),
            insn(POP, 1, 0, 0),
        ])
    nested.extend([
        wyde(SETL, R0, 1),
        insn(PUT, SR_V, 0, R246),
        insn(LDVTS, R237, R236, R250),
        insn(POP, 1, 0, 0),
    ])
    place(subroutine, nested)

    outer, nested_handler_code = nested_save_unsave_handlers(
        handler, nested_handler)
    place(handler, outer)
    place(nested_handler, nested_handler_code)

    return bytes(image), (1 << 63) | (main_address + (len(main) - 1) * 4)


NESTED_SAVE_RESTART = nested_save_unsave_restart_program(True)
NESTED_UNSAVE_RESTART = nested_save_unsave_restart_program(False)
NESTED_FILL_SAVE_UNSAVE = nested_fill_save_unsave_program()


def handler_pop_fill_fault_resume_program(depth=10, retained_asn=False):
    interrupted_base = 0x200
    handler_entry = 0x1000
    nested_handler = 0x1080
    handler_body = 0x1100
    handler_calls = 0x1200
    page_table = VM_PAGE_TABLE
    stack_pte = VM_STACK_PTE
    physical_stack_pte = (1 << 63) | stack_pte
    current_bits = (CURRENT_ASN << 3) if retained_asn else 0
    current_rv = VM_RV_STACK | current_bits
    stack_page_write_only = INITIAL_STACK | current_bits | 2
    stack_page_rwx = INITIAL_STACK | current_bits | 7
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("handler POP fill-fault sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    main = [
        *set_octa(R240, page_table),
        wyde(SETL, R241, current_bits | 7),
        insn(STOU, R241, R240, R250),
        *set_octa(R238, VM_STACK_PTP_ADDRESS),
        *set_octa(R239, VM_STACK_PTP | current_bits),
        insn(STOU, R239, R238, R250),
        *set_octa(R242, stack_pte),
        *set_octa(R243, stack_page_write_only),
        *set_octa(R245, stack_page_rwx),
        insn(STOU, R245, R242, R250),
        *set_octa(R244, physical_stack_pte),
        *set_octa(R235, INITIAL_STACK | current_bits),
        *set_octa(R246, current_rv),
        wyde(SETL, R247, handler_entry),
        insn(PUT, SR_TT, 0, R247),
        *set_octa(R248, RQ_PROGRAM_B),
        insn(PUT, SR_K, 0, R248),
        *set_octa(R249, RQ_PROGRAM_R),
        *(retained_asn_setup() if retained_asn else []),
        insn(PUT, SR_V, 0, R246),
    ]
    call_pc = len(b"".join(main))
    main.extend([
        branch(PUSHJ, R31, (interrupted_base - call_pc) // 4),
        insn(ADDI, R225, R31, 0),
        insn(GET, R226, 0, SR_O),
        insn(GET, R227, 0, SR_S),
        insn(GET, R228, 0, SR_L),
        insn(GET, R229, 0, SR_Q),
        insn(GET, R230, 0, SR_K),
        *(retained_asn_results() if retained_asn else []),
        halt(),
    ])
    place(0, main)

    nested = []
    for level in range(depth):
        nested.extend([
            insn(GET, R100 + level, 0, SR_J),
            wyde(SETL, R31, level + 1),
            branch(PUSHJ, R31, 4),
            insn(ADDI, R0, R31, 1),
            insn(PUT, SR_J, 0, R100 + level),
            insn(POP, 1, 0, 0),
        ])
    nested.extend([
        wyde(SETL, R31, 0x77),
        insn(GET, R20, 3, SR_M),
        wyde(SETL, R0, 0x77),
        insn(POP, 1, 0, 0),
    ])
    place(interrupted_base, nested)

    outer_handler = [
        branch(BNZ, R190, (nested_handler - handler_entry) // 4),
        wyde(SETL, R190, 1),
        *([
            insn(LDVTS, R160, R158, R250),
            insn(LDVTS, R162, R159, R250),
        ] if retained_asn else []),
        insn(GET, R180, 0, SR_WW),
        insn(GET, R181, 0, SR_XX),
        insn(GET, R182, 0, SR_YY),
        insn(GET, R183, 0, SR_ZZ),
        insn(GET, R184, 0, SR_BB),
        insn(ADDU, R185, R255, R250),
        insn(PUT, SR_K, 0, R249),
    ]
    handler_call_pc = handler_entry + len(b"".join(outer_handler))
    outer_handler.extend([
        branch(PUSHJ, R255, (handler_body - handler_call_pc) // 4),
        insn(PUT, SR_WW, 0, R180),
        insn(PUT, SR_XX, 0, R181),
        insn(PUT, SR_YY, 0, R182),
        insn(PUT, SR_ZZ, 0, R183),
        insn(PUT, SR_BB, 0, R184),
        insn(PUT, SR_J, 0, R185),
        insn(ADDU, R255, R248, R250),
        insn(RESUME, 0, 0, 1),
    ])
    place(handler_entry, outer_handler)

    place(nested_handler, [
        insn(ADDUI, R220, R220, 1),
        *([
            insn(LDVTS, R161, R158, R250),
        ] if retained_asn else []),
        insn(GET, R221, 0, SR_Q),
        insn(GET, R222, 0, SR_XX),
        insn(GET, R223, 0, SR_WW),
        insn(GET, R224, 0, SR_S),
        insn(GET, R231, 0, SR_K),
        insn(STOUI, R245, R244, 0),
        insn(LDVTS, R234, R235, R250),
        insn(PUTI, SR_Q, 0, 0),
        insn(ADDU, R255, R250, R250),
        insn(RESUME, 0, 0, 1),
    ])

    body = [insn(GET, R200, 0, SR_J)]
    body_call_pc = handler_body + len(b"".join(body))
    body.extend([
        branch(PUSHJ, R31, (handler_calls - body_call_pc) // 4),
        insn(PUT, SR_J, 0, R200),
        insn(STOUI, R243, R244, 0),
        insn(LDVTS, R234, R235, R250),
    ])
    pop_pc = handler_body + len(b"".join(body))
    body.append(insn(POP, 0, 0, 0))
    place(handler_body, body)

    nested_calls = []
    for level in range(depth):
        nested_calls.extend([
            insn(GET, R201 + level, 0, SR_J),
            wyde(SETL, R31, level + 1),
            branch(PUSHJ, R31, 4),
            insn(ADDI, R0, R31, 1),
            insn(PUT, SR_J, 0, R201 + level),
            insn(POP, 1, 0, 0),
        ])
    nested_calls.extend([
        wyde(SETL, R0, 1),
        insn(POP, 1, 0, 0),
    ])
    place(handler_calls, nested_calls)

    exit_pc = (len(main) - 1) * 4
    return bytes(image), exit_pc, pop_pc + 4, 0x77 + depth


HANDLER_POP_FILL_FAULT_RESUME = handler_pop_fill_fault_resume_program()
RETAINED_ASN_FILL_FAULT_RESUME = handler_pop_fill_fault_resume_program(
    retained_asn=True)


def pending_interrupt_spill_fill_program(depth=10):
    sub_base = 0x200
    handler = 0x1000
    timer_base = privileged_mmio(MMIX_VIRT_TIMER)
    intc_base = privileged_mmio(MMIX_VIRT_INTC)
    timer_compare = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                     MMIX_VIRT_TIMER_CONTEXT_COMPARE)
    timer_control = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                     MMIX_VIRT_TIMER_CONTEXT_CONTROL)
    timer_status = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                    MMIX_VIRT_TIMER_CONTEXT_STATUS)
    intc_enable = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                   MMIX_VIRT_INTC_CONTEXT_ENABLE)
    intc_claim = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                  MMIX_VIRT_INTC_CONTEXT_CLAIM)
    intc_complete = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                     MMIX_VIRT_INTC_CONTEXT_COMPLETE)
    image = bytearray()

    def place(addr, instructions):
        code = b"".join(instructions)

        if len(image) > addr:
            raise AssertionError("pending-interrupt stack sections overlap")
        image.extend(insn(SWYM, 0, 0, 0) * ((addr - len(image)) // 4))
        image.extend(code)

    main = [
        insn(PUTI, SR_K, 0, 0),
        *set_octa(R60, timer_compare),
        *set_octa(R61, timer_control),
        *set_octa(R62, timer_status),
        *set_octa(R63, intc_claim),
        *set_octa(R64, intc_complete),
        *set_octa(R65, intc_enable),
        *set_octa(R66, 1 << MMIX_VIRT_TIMER_IRQ_BASE),
        wyde(SETL, R67, MMIX_VIRT_TIMER_IRQ_BASE),
        wyde(SETL, R68, MMIX_VIRT_TIMER_STATUS_PENDING),
        wyde(SETL, R69, MMIX_VIRT_TIMER_CONTROL_ENABLE |
             MMIX_VIRT_TIMER_CONTROL_IRQ_ENABLE),
        *set_octa(R70, RK_INTERRUPT_CONTROLLER),
        wyde(SETL, R71, handler),
        insn(PUT, SR_TT, 0, R71),
        insn(STOU, R66, R65, R250),
        insn(STOU, R250, R60, R250),
        insn(STOU, R69, R61, R250),
        insn(GET, R72, 0, SR_Q),
        insn(AND, R72, R72, R70),
        branch(BZB, R72, 0xfffe),
    ]
    call_pc = len(b"".join(main))
    main.extend([
        branch(PUSHJ, R31, (sub_base - call_pc) // 4),
        insn(ADDI, R225, R31, 0),
        insn(GET, R226, 0, SR_O),
        insn(GET, R227, 0, SR_S),
        insn(GET, R228, 0, SR_L),
        insn(GET, R229, 0, SR_Q),
        insn(GET, R230, 0, SR_K),
        halt(),
    ])
    place(0, main)

    nested = []
    for level in range(depth):
        tail = [
            insn(ADDI, R0, R31, 1),
            insn(PUT, SR_J, 0, R100 + level),
        ]
        if level == 2:
            tail.extend([
                insn(GET, R181, 0, SR_S),
                insn(PUT, SR_K, 0, R70),
            ])
        tail.append(insn(POP, 1, 0, 0))
        nested.extend([
            insn(GET, R100 + level, 0, SR_J),
            wyde(SETL, R31, level + 1),
            branch(PUSHJ, R31, len(tail) + 1),
            *tail,
        ])

    nested.extend([
        insn(PUT, SR_K, 0, R70),
        insn(ADDUI, R182, R182, 1),
        insn(STOU, R250, R60, R250),
        insn(STOU, R69, R61, R250),
        insn(GET, R72, 0, SR_Q),
        insn(AND, R72, R72, R70),
        branch(BZB, R72, 0xfffe),
        wyde(SETL, R0, 1),
        insn(GET, R180, 0, SR_S),
        insn(POP, 1, 0, 0),
    ])
    place(sub_base, nested)

    place(handler, [
        insn(ADDUI, R190, R190, 1),
        insn(CMPUI, R191, R190, 1),
        branch(BNZ, R191, 5),
        insn(GET, R200, 0, SR_O),
        insn(GET, R201, 0, SR_S),
        insn(GET, R202, 0, SR_L),
        branch(BZ, R250, 4),
        insn(GET, R203, 0, SR_O),
        insn(GET, R204, 0, SR_S),
        insn(GET, R205, 0, SR_L),
        insn(GET, R206, 0, SR_WW),
        insn(GET, R207, 0, SR_Q),
        insn(LDOU, R208, R63, R250),
        insn(STOU, R250, R61, R250),
        insn(STOU, R68, R62, R250),
        insn(STOU, R67, R64, R250),
        insn(PUTI, SR_Q, 0, 0),
        insn(ADDU, R255, R250, R250),
        insn(RESUME, 0, 0, 1),
    ])

    exit_pc = call_pc + 7 * 4
    return bytes(image), exit_pc, depth + 1


PENDING_INTERRUPT_SPILL_FILL = pending_interrupt_spill_fill_program()


def nested_interrupt_replay_program(substitute_operands=False):
    handler_phys = 0x1800
    handler = (1 << 63) | handler_phys
    timer_base = privileged_mmio(MMIX_VIRT_TIMER)
    intc_base = privileged_mmio(MMIX_VIRT_INTC)
    timer_compare = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                     MMIX_VIRT_TIMER_CONTEXT_COMPARE)
    timer_control = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                     MMIX_VIRT_TIMER_CONTEXT_CONTROL)
    timer_status = (timer_base + MMIX_VIRT_TIMER_CONTEXT_BASE +
                    MMIX_VIRT_TIMER_CONTEXT_STATUS)
    intc_enable = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                   MMIX_VIRT_INTC_CONTEXT_ENABLE)
    intc_claim = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                  MMIX_VIRT_INTC_CONTEXT_CLAIM)
    intc_complete = (intc_base + MMIX_VIRT_INTC_CONTEXT_BASE +
                     MMIX_VIRT_INTC_CONTEXT_COMPLETE)
    saved_insn = int.from_bytes(insn(ADDI, R10, R10, 1), "big")
    saved_exec = saved_insn | ((1 << 56) if substitute_operands else 0)

    prefix = [
        *set_octa(R1, handler),
        insn(PUT, SR_TT, 0, R1),
        *set_octa(R60, timer_compare),
        *set_octa(R61, timer_control),
        *set_octa(R62, timer_status),
        *set_octa(R63, intc_claim),
        *set_octa(R64, intc_complete),
        *set_octa(R65, intc_enable),
        *set_octa(R66, 1 << MMIX_VIRT_TIMER_IRQ_BASE),
        wyde(SETL, R67, MMIX_VIRT_TIMER_IRQ_BASE),
        wyde(SETL, R68, MMIX_VIRT_TIMER_STATUS_PENDING),
        wyde(SETL, R69, MMIX_VIRT_TIMER_CONTROL_ENABLE |
             MMIX_VIRT_TIMER_CONTROL_IRQ_ENABLE),
        *set_octa(R70, RK_INTERRUPT_CONTROLLER),
        *set_octa(R71, RQ_PROGRAM_B),
        *set_octa(R72, saved_exec),
        wyde(SETL, R73, 0x30),
        wyde(SETL, R74, 2),
        insn(STOU, R66, R65, R0),
        insn(PUT, SR_K, 0, R71),
        wyde(SETL, R255, 0x55),
        wyde(SETL, R10, 0x20),
    ]
    replay_pc = len(b"".join(prefix))
    prefix.extend([
        jump(SYNC, 8),
        insn(GET, R40, 0, SR_K),
        insn(ADDU, R41, R255, R0),
        insn(ADDU, R255, R70, R0),
        halt(),
    ])

    handler_code = [
        insn(ADDUI, R50, R50, 1),
        insn(CMPI, R51, R50, 1),
        None,
        insn(STOU, R0, R60, R0),
        insn(STOU, R69, R61, R0),
        insn(PUT, SR_XX, 0, R72),
        *([
            insn(PUT, SR_YY, 0, R73),
            insn(PUT, SR_ZZ, 0, R74),
        ] if substitute_operands else []),
        insn(ADDU, R255, R70, R0),
        insn(RESUME, 0, 0, 1),
    ]
    nested_index = len(handler_code)
    handler_code[2] = branch(BNZ, R51, nested_index - 2)
    handler_code.extend([
        insn(ORI, R55, R10, 0),
        insn(LDOU, R52, R63, R0),
        insn(STOU, R0, R61, R0),
        insn(STOU, R68, R62, R0),
        insn(STOU, R67, R64, R0),
        insn(PUTI, SR_Q, 0, 0),
        insn(GET, R53, 0, SR_WW),
        insn(GET, R54, 0, SR_XX),
        wyde(SETL, R255, 0),
        insn(RESUME, 0, 0, 1),
    ])

    program = program_with_handler(prefix, handler_phys, handler_code)
    return program, replay_pc + 4 * 4, replay_pc


NESTED_INTERRUPT_REPLAY = nested_interrupt_replay_program()
NESTED_INTERRUPT_SUBSTITUTION = nested_interrupt_replay_program(True)


INTERRUPT_TESTS = [
    MMIXTest(
        "ipi-dynamic-trap-resume",
        IPI_DYNAMIC_TRAP_RESUME[0],
        pc=IPI_DYNAMIC_TRAP_RESUME[1],
        regs={
            R20: RQ_INTERRUPT_CONTROLLER | RQ_IPI,
            R21: RQ_IPI,
            R22: 0,
            R23: 0,
            R24: RQ_INTERRUPT_CONTROLLER,
            R25: 0,
            R26: RK_IPI,
            R27: MMIX_VIRT_TIMER_IRQ_BASE,
            R28: MMIX_VIRT_TIMER_IRQ_BASE,
            R29: 0,
            R30: 2,
            R40: 2,
            R50: RQ_INTERRUPT_CONTROLLER | RQ_IPI,
            R51: MMIX_VIRT_IPI_STATUS_PENDING,
            R52: RQ_INTERRUPT_CONTROLLER,
        },
    ),
    MMIXTest(
        "masked-interrupt-request",
        MASKED_INTERRUPT_REQUEST[0],
        pc=MASKED_INTERRUPT_REQUEST[1],
        regs={
            R20: RQ_INTERRUPT_CONTROLLER,
            R21: RQ_INTERRUPT_CONTROLLER,
            R22: RQ_INTERRUPT_CONTROLLER,
            R23: MMIX_VIRT_TIMER_IRQ_BASE,
            R24: RQ_INTERRUPT_CONTROLLER,
            R25: RQ_INTERRUPT_CONTROLLER,
            R26: 0,
            R27: 0,
        },
    ),
    MMIXTest(
        "deferred-program-request",
        DEFERRED_PROGRAM_REQUEST[0],
        pc=DEFERRED_PROGRAM_REQUEST[1],
        regs={
            R30: RQ_PROGRAM_B,
            R33: 1,
            R34: 0x55,
            R35: RQ_PROGRAM_B,
            R36: 0,
            R40: RQ_PROGRAM_B,
            R41: DEFERRED_PROGRAM_REQUEST[2],
            R42: DYNAMIC_TRAP_RESUME_NEXT,
            R43: 0,
            R44: 0,
            R45: 0x55,
            R46: 0,
            R47: 0,
        },
    ),
    MMIXTest(
        "external-dynamic-trap",
        EXTERNAL_DYNAMIC_TRAP[0],
        pc=EXTERNAL_DYNAMIC_TRAP[1],
        regs={
            R30: 0,
            R40: RQ_INTERRUPT_CONTROLLER,
            R41: EXTERNAL_DYNAMIC_TRAP[2],
            R42: DYNAMIC_TRAP_RESUME_NEXT,
            R43: 0,
            R44: 0,
            R45: 0x55,
            R46: 0,
            R47: 0x1122,
        },
    ),
    MMIXTest(
        "external-dynamic-trap-resume",
        EXTERNAL_DYNAMIC_TRAP_RESUME[0],
        pc=EXTERNAL_DYNAMIC_TRAP_RESUME[1],
        regs={
            R30: 2,
            R31: 0x55,
            R32: RK_INTERRUPT_CONTROLLER,
            R33: 0x55,
            R34: RK_INTERRUPT_CONTROLLER,
            R35: 0,
            R50: 2,
            R51: RQ_INTERRUPT_CONTROLLER,
            R52: MMIX_VIRT_TIMER_IRQ_BASE,
            R53: 0,
            R54: EXTERNAL_DYNAMIC_TRAP_RESUME[3],
            R55: DYNAMIC_TRAP_RESUME_NEXT,
        },
    ),
    MMIXTest(
        "resume1-ropcode0-nested-interrupt",
        NESTED_INTERRUPT_REPLAY[0],
        pc=NESTED_INTERRUPT_REPLAY[1],
        regs={
            R10: 0x21,
            R40: 0,
            R41: 0x55,
            R50: 2,
            R52: MMIX_VIRT_TIMER_IRQ_BASE,
            R53: NESTED_INTERRUPT_REPLAY[2] + 4,
            R54: DYNAMIC_TRAP_RESUME_NEXT,
            R55: 0x21,
        },
    ),
    MMIXTest(
        "resume1-ropcode1-nested-interrupt",
        NESTED_INTERRUPT_SUBSTITUTION[0],
        pc=NESTED_INTERRUPT_SUBSTITUTION[1],
        regs={
            R10: 0x32,
            R40: 0,
            R41: 0x55,
            R50: 2,
            R52: MMIX_VIRT_TIMER_IRQ_BASE,
            R53: NESTED_INTERRUPT_SUBSTITUTION[2] + 4,
            R54: DYNAMIC_TRAP_RESUME_NEXT,
            R55: 0x32,
        },
    ),
    MMIXTest(
        "dynamic-trap-register-stack-roundtrip",
        DYNAMIC_TRAP_REGISTER_STACK[0],
        pc=DYNAMIC_TRAP_REGISTER_STACK[1],
        regs={
            R90: 0x77 + 10,
            R91: INITIAL_STACK,
            R92: INITIAL_STACK,
            R93: 32,
            R94: DYNAMIC_TRAP_REGISTER_STACK[2],
            R95: 0x55,
            R96: RQ_PROGRAM_B,
            R200: DYNAMIC_TRAP_REGISTER_STACK[3],
            R202: 1 + 10,
            R203: INITIAL_STACK + 0xb10,
            R204: INITIAL_STACK + 0x318,
            R205: 0,
            R206: INITIAL_STACK + 0xb10,
            R207: INITIAL_STACK + 0xb10,
            R208: 32,
            R210: 0x77,
            R211: INITIAL_STACK + 0xb00,
            R212: INITIAL_STACK + 0x310,
            R213: 1,
            R230: INITIAL_STACK + 0xb00,
            R231: INITIAL_STACK + 0xb00,
            R232: 1,
            R233: INITIAL_STACK + 0xb00,
            R234: INITIAL_STACK + 0xb00,
            R235: 1,
        },
    ),
    MMIXTest(
        "register-stack-local-growth-spill-fault-resume",
        SPILL_FAULT_LOCAL_GROWTH[0],
        pc=SPILL_FAULT_LOCAL_GROWTH[1],
        regs={
            R220: 1,
            R221: RQ_PROGRAM_B | RQ_PROGRAM_W,
            R222: RQ_PROGRAM_W | int.from_bytes(
                SPILL_FAULT_LOCAL_GROWTH[0][0x294:0x298], "big"
            ),
            R223: 0x298,
            R224: INITIAL_STACK,
            R225: SPILL_FAULT_LOCAL_GROWTH[2],
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
            R229: 0,
            R230: RQ_PROGRAM_W,
            R231: 0,
        },
    ),
    MMIXTest(
        "register-stack-pushj-spill-fault-resume",
        SPILL_FAULT_PUSHJ[0],
        pc=SPILL_FAULT_PUSHJ[1],
        regs={
            R220: 1,
            R221: RQ_PROGRAM_B | RQ_PROGRAM_W,
            R222: RQ_PROGRAM_W | int.from_bytes(
                SPILL_FAULT_PUSHJ[0][0x2a0:0x2a4], "big"
            ),
            R223: 0x2a4,
            R224: INITIAL_STACK + 8,
            R225: SPILL_FAULT_PUSHJ[2],
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
            R229: 0,
            R230: RQ_PROGRAM_W,
            R231: 0,
        },
    ),
    MMIXTest(
        "register-stack-nested-handler-spill-fault-resume",
        NESTED_HANDLER_SPILL_FAULT[0],
        pc=NESTED_HANDLER_SPILL_FAULT[1],
        regs={
            R220: 3,
            R225: NESTED_HANDLER_SPILL_FAULT[2],
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
            R229: 0,
            R230: RQ_PROGRAM_W,
        },
    ),
    MMIXTest(
        "register-stack-retained-asn-spill-fault-resume",
        RETAINED_ASN_SPILL_FAULT[0],
        pc=RETAINED_ASN_SPILL_FAULT[1],
        regs={
            R160: 2,
            R161: 0,
            R162: 0,
            R165: RETAINED_NEW_VALUE,
            R166: RETAINED_OLD_VALUE,
            R220: 3,
            R225: RETAINED_ASN_SPILL_FAULT[2],
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
            R229: 0,
            R230: RQ_PROGRAM_W,
        },
    ),
    MMIXTest(
        "register-stack-masked-continuation-inline-retirement",
        MASKED_PAGE_SPILL[0],
        pc=MASKED_PAGE_SPILL[1],
        # PUT rU, SETL, PUSHJ, six nested calls, GET, SETL, GET.
        regs={R250: RQ_STACK_OVERFLOW, R251: 24},
    ),
    MMIXTest(
        "register-stack-chained-continuation-overflow",
        CHAINED_PAGE_SPILL[0],
        pc=CHAINED_PAGE_SPILL[1],
        regs={
            R220: RQ_STACK_OVERFLOW,
            R221: 0x200,
            R222: INITIAL_STACK + 8,
            R223: CHAINED_PAGE_SPILL[2],
            R225: 0x55,
        },
    ),
    MMIXTest(
        "register-stack-continuation-page-overflow",
        CONTINUATION_PAGE_SPILL[0],
        pc=CONTINUATION_PAGE_SPILL[1],
        regs={
            R220: RQ_STACK_OVERFLOW,
            R221: 0x298,
            R222: INITIAL_STACK + 8,
            R223: CONTINUATION_PAGE_SPILL[2],
            R225: 0x55,
        },
    ),
    MMIXTest(
        "register-stack-pop-fill-fault-resume",
        FILL_FAULT_RESUME[0],
        pc=FILL_FAULT_RESUME[1],
        regs={
            R220: 2,
            R221: RQ_PROGRAM_R,
            R222: RQ_PROGRAM_R | int.from_bytes(
                FILL_FAULT_RESUME[0][0x25c:0x260], "big"
            ),
            R223: 0x260,
            R224: INITIAL_STACK + 0x310,
            R225: FILL_FAULT_RESUME[2],
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
            R229: 0,
            R230: RQ_PROGRAM_R,
            R231: 0,
            R232: RQ_PROGRAM_B | RQ_PROGRAM_R,
        },
    ),
    MMIXTest(
        "register-stack-high-rl-partial-pop-fill-fault-resume",
        HIGH_RL_PARTIAL_POP_FILL_FAULT[0],
        pc=HIGH_RL_PARTIAL_POP_FILL_FAULT[1],
        regs={
            R244: 137,
            R245: HIGH_RL_PARTIAL_POP_FILL_FAULT[3],
            R247: 0x77,
            R248: HIGH_RL_PARTIAL_POP_FILL_FAULT[2],
            R249: HIGH_RL_PARTIAL_POP_FILL_FAULT[2],
            R250: 240,
            R251: 0x66,
        },
    ),
    MMIXTest(
        "register-stack-unsave-read-fault-resume",
        UNSAVE_FAULT_RESUME[0],
        pc=UNSAVE_FAULT_RESUME[1],
        regs={
            R0: 0x11,
            R1: 0x22,
            R60: 0x3344,
            R220: 1,
            R221: RQ_PROGRAM_B | RQ_PROGRAM_R,
            R222: RQ_PROGRAM_R | int.from_bytes(
                UNSAVE_FAULT_RESUME[0][UNSAVE_FAULT_RESUME[2] - 4:
                                      UNSAVE_FAULT_RESUME[2]], "big"
            ),
            R223: UNSAVE_FAULT_RESUME[2],
            R224: INITIAL_STACK + 0x780,
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 2,
            R229: 0,
            R230: RQ_PROGRAM_R,
            R231: 0,
        },
    ),
    MMIXTest(
        "register-stack-nested-save-fault-resume",
        NESTED_SAVE_RESTART[0],
        pc=NESTED_SAVE_RESTART[1],
        regs={
            R0: 0x11,
            R1: 0x22,
            R40: 0x1122334455667788,
            R200: 1,
            R201: 2,
        },
    ),
    MMIXTest(
        "register-stack-nested-unsave-fault-branch",
        NESTED_UNSAVE_RESTART[0],
        pc=NESTED_UNSAVE_RESTART[1],
        regs={
            R0: 0x11,
            R1: 0x22,
            R40: 0x1122334455667788,
            R200: 1,
            R201: 2,
        },
    ),
    MMIXTest(
        "register-stack-fill-nested-save-unsave-branch",
        NESTED_FILL_SAVE_UNSAVE[0],
        pc=NESTED_FILL_SAVE_UNSAVE[1],
        regs={
            R200: 1,
            R201: 2,
            R225: 41,
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
        },
    ),
    MMIXTest(
        "dynamic-trap-handler-pop-fill-fault-resume",
        HANDLER_POP_FILL_FAULT_RESUME[0],
        pc=HANDLER_POP_FILL_FAULT_RESUME[1],
        regs={
            R220: 1,
            R221: RQ_PROGRAM_B | RQ_PROGRAM_R,
            R222: RQ_PROGRAM_R | int.from_bytes(
                HANDLER_POP_FILL_FAULT_RESUME[0][
                    HANDLER_POP_FILL_FAULT_RESUME[2] - 4:
                    HANDLER_POP_FILL_FAULT_RESUME[2]
                ], "big"
            ),
            R223: HANDLER_POP_FILL_FAULT_RESUME[2],
            R224: INITIAL_STACK + 0xc08,
            R225: HANDLER_POP_FILL_FAULT_RESUME[3],
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
            R229: 0,
            R230: RQ_PROGRAM_B,
            R231: 0,
        },
    ),
    MMIXTest(
        "dynamic-trap-retained-asn-pop-fill-fault-resume",
        RETAINED_ASN_FILL_FAULT_RESUME[0],
        pc=RETAINED_ASN_FILL_FAULT_RESUME[1],
        regs={
            R160: 2,
            R161: 0,
            R162: 0,
            R165: RETAINED_NEW_VALUE,
            R166: RETAINED_OLD_VALUE,
            R220: 1,
            R221: RQ_PROGRAM_B | RQ_PROGRAM_R,
            R222: RQ_PROGRAM_R | int.from_bytes(
                RETAINED_ASN_FILL_FAULT_RESUME[0][
                    RETAINED_ASN_FILL_FAULT_RESUME[2] - 4:
                    RETAINED_ASN_FILL_FAULT_RESUME[2]
                ], "big"
            ),
            R223: RETAINED_ASN_FILL_FAULT_RESUME[2],
            R224: INITIAL_STACK + 0xc08,
            R225: RETAINED_ASN_FILL_FAULT_RESUME[3],
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
            R229: 0,
            R230: RQ_PROGRAM_B,
            R231: 0,
        },
    ),
    MMIXTest(
        "pending-external-interrupt-spill-fill",
        PENDING_INTERRUPT_SPILL_FILL[0],
        pc=PENDING_INTERRUPT_SPILL_FILL[1],
        regs={
            R180: INITIAL_STACK + 0x310,
            R181: INITIAL_STACK + 0x300,
            R182: 1,
            R190: 2,
            R200: INITIAL_STACK + 0xb00,
            R201: INITIAL_STACK + 0x308,
            R202: 0,
            R203: INITIAL_STACK + 0x300,
            R204: INITIAL_STACK + 0x300,
            R205: 32,
            R206: 0x24c,
            R207: RQ_INTERRUPT_CONTROLLER,
            R208: MMIX_VIRT_TIMER_IRQ_BASE,
            R225: PENDING_INTERRUPT_SPILL_FILL[2],
            R226: INITIAL_STACK,
            R227: INITIAL_STACK,
            R228: 32,
            R229: 0,
            R230: 0,
        },
    ),
]
