/*
 * QEMU MMIX register helpers
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "mmix-helper.h"
#include "accel/tcg/cpu-loop.h"
#include "accel/tcg/cpu-ldst.h"
#include "exec/cputlb.h"
#include "exec/helper-proto.h"

#define MMIX_STACK_NO_RING_INDEX UINT32_MAX

static bool mmix_cpu_stack_access_matches(const MMIXStackAccessState *a,
                                          const MMIXStackAccessState *b)
{
    return a->kind == b->kind && a->address == b->address &&
           a->ring_index == b->ring_index && a->value == b->value;
}

static bool mmix_cpu_stack_access_begin(CPUMMIXState *env,
                                        MMIXStackAccessKind kind,
                                        uint64_t address,
                                        uint32_t ring_index,
                                        uint64_t value)
{
    MMIXStackAccessState *access = &env->stack_access;
    MMIXStackAccessState requested = {
        .kind = kind,
        .ring_index = ring_index,
        .address = address,
        .value = value,
    };

    if (access->kind != MMIX_STACK_ACCESS_NONE) {
        g_assert(env->insn_replay.masked_memory_access);
        g_assert(access->completed);
        g_assert(mmix_cpu_stack_access_matches(access, &requested));
        return true;
    }

    *access = requested;
    return false;
}

static void mmix_cpu_stack_access_commit(CPUMMIXState *env,
                                         MMIXStackAccessState *access)
{
    if (access == &env->stack_access) {
        GArray *stack = env_archcpu(env)->trap_restart_stack;
        unsigned int i;

        mmix_trap_restart_lock();
        for (i = 0; i < stack->len; i++) {
            MMIXTrapRestartState *restart =
                &g_array_index(stack, MMIXTrapRestartState, i);

            /* SAVE/UNSAVE retries restore their own register-ring snapshot. */
            if (restart->save_unsave == NULL &&
                mmix_cpu_stack_access_matches(&restart->stack_access,
                                              access)) {
                restart->stack_access.completed = true;
            }
        }
        mmix_trap_restart_unlock();
    }
    memset(access, 0, sizeof(*access));
}

bool mmix_cpu_prepare_stack_store_retry(CPUMMIXState *env,
                                        MMIXStackAccessState *access)
{
    unsigned idx;

    if (access->completed) {
        g_assert(access->address + 8 == env->sregs[MMIX_SREG_RS]);
        mmix_cpu_stack_access_commit(env, access);
        return true;
    }
    if (access->kind == MMIX_STACK_ACCESS_SAVE) {
        g_assert(access->address == env->sregs[MMIX_SREG_RS]);
        g_assert(access->ring_index == MMIX_STACK_NO_RING_INDEX);
        mmix_cpu_stack_access_commit(env, access);
        return true;
    }
    if (access->kind != MMIX_STACK_ACCESS_SPILL) {
        return false;
    }

    idx = (access->address >> 3) & env->lring_mask;
    g_assert(access->address == env->sregs[MMIX_SREG_RS]);
    g_assert(access->ring_index == idx);
    g_assert(access->value == env->local_regs[idx]);
    mmix_cpu_stack_access_commit(env, access);
    return true;
}

bool mmix_cpu_prepare_stack_load_retry(CPUMMIXState *env,
                                       MMIXStackAccessState *access)
{
    unsigned idx;

    if (access->completed) {
        g_assert(access->address == env->sregs[MMIX_SREG_RS]);
        mmix_cpu_stack_access_commit(env, access);
        return true;
    }
    switch (access->kind) {
    case MMIX_STACK_ACCESS_FILL:
        idx = (access->address >> 3) & env->lring_mask;
        g_assert(access->address == env->sregs[MMIX_SREG_RS] - 8);
        g_assert(access->ring_index == idx);
        break;
    case MMIX_STACK_ACCESS_UNSAVE:
        g_assert(access->address == env->sregs[MMIX_SREG_RS] - 8);
        g_assert(access->ring_index == MMIX_STACK_NO_RING_INDEX);
        break;
    default:
        return false;
    }

    g_assert(access->value == 0);
    mmix_cpu_stack_access_commit(env, access);
    return true;
}

static unsigned mmix_cpu_get_rg(CPUMMIXState *env)
{
    uint64_t rg = env->sregs[MMIX_SREG_RG];

    if (rg < 32) {
        return 32;
    }
    if (rg > 255) {
        return 255;
    }
    return (unsigned)rg;
}

static unsigned mmix_cpu_get_rl(CPUMMIXState *env)
{
    uint64_t rl = env->sregs[MMIX_SREG_RL];
    unsigned rg = mmix_cpu_get_rg(env);

    if (rl > rg) {
        return rg;
    }
    return (unsigned)rl;
}

static unsigned mmix_cpu_local_index(CPUMMIXState *env, unsigned reg)
{
    unsigned base = env->sregs[MMIX_SREG_RO] >> 3;

    return (base + reg) & env->lring_mask;
}

static unsigned mmix_cpu_local_distance(CPUMMIXState *env)
{
    unsigned base = env->sregs[MMIX_SREG_RO] >> 3;
    unsigned stack = env->sregs[MMIX_SREG_RS] >> 3;
    unsigned distance = (stack - base) & env->lring_mask;

    if (distance == 0 && env->sregs[MMIX_SREG_RO] == env->sregs[MMIX_SREG_RS]) {
        distance = env->lring_size;
    }

    return distance;
}

static bool mmix_cpu_local_room(CPUMMIXState *env, unsigned new_rl)
{
    return new_rl < mmix_cpu_local_distance(env);
}

static unsigned mmix_cpu_stack_depth(CPUMMIXState *env)
{
    unsigned base = env->sregs[MMIX_SREG_RO] >> 3;
    unsigned stack = env->sregs[MMIX_SREG_RS] >> 3;

    return (base - stack) & env->lring_mask;
}

static void mmix_cpu_stack_store(CPUMMIXState *env, uintptr_t ra)
{
    uint64_t addr = env->sregs[MMIX_SREG_RS];
    unsigned idx = (addr >> 3) & env->lring_mask;
    uint64_t value = env->local_regs[idx];

    if (!mmix_cpu_stack_access_begin(env, MMIX_STACK_ACCESS_SPILL, addr, idx,
                                     value)) {
        if (mmix_cpu_hosted_memory_enabled(env)) {
            mmix_cpu_hosted_store_octa(env, addr, value);
        } else if (mmix_cpu_store_stack_continuation(env, addr, value)) {
            env->stack_overflow_pending = true;
        } else {
            cpu_stq_be_data_ra(env, addr, value, ra);
        }
    }
    env->sregs[MMIX_SREG_RS] = addr + 8;
    mmix_cpu_stack_access_commit(env, &env->stack_access);
}

static void mmix_cpu_stack_load(CPUMMIXState *env, uintptr_t ra)
{
    uint64_t addr = env->sregs[MMIX_SREG_RS] - 8;
    unsigned idx = (addr >> 3) & env->lring_mask;
    uint64_t value;

    if (mmix_cpu_stack_access_begin(env, MMIX_STACK_ACCESS_FILL, addr, idx,
                                    0)) {
        value = env->stack_access.value;
    } else if (mmix_cpu_hosted_memory_enabled(env)) {
        value = mmix_cpu_hosted_load_octa(env, addr);
    } else {
        value = cpu_ldq_be_data_ra(env, addr, ra);
    }
    env->local_regs[idx] = value;
    env->sregs[MMIX_SREG_RS] = addr;
    mmix_cpu_stack_access_commit(env, &env->stack_access);
}

static void mmix_cpu_pop_stack_load(CPUMMIXState *env, uintptr_t ra)
{
    unsigned rl = mmix_cpu_get_rl(env);

    mmix_cpu_stack_load(env, ra);
    if (rl > mmix_cpu_local_distance(env)) {
        /* mmix-pipe section 114: Do not let gamma pass beta. */
        g_assert(rl > 0);
        env->sregs[MMIX_SREG_RL] = rl - 1;
    }
}

static void mmix_cpu_stack_write_octa(CPUMMIXState *env, uint64_t val,
                                      uintptr_t ra)
{
    uint64_t addr = env->sregs[MMIX_SREG_RS];

    if (!mmix_cpu_stack_access_begin(env, MMIX_STACK_ACCESS_SAVE, addr,
                                     MMIX_STACK_NO_RING_INDEX, val)) {
        if (mmix_cpu_hosted_memory_enabled(env)) {
            mmix_cpu_hosted_store_octa(env, addr, val);
        } else {
            cpu_stq_be_data_ra(env, addr, val, ra);
        }
    }
    env->sregs[MMIX_SREG_RS] = addr + 8;
    mmix_cpu_stack_access_commit(env, &env->stack_access);
}

static uint64_t mmix_cpu_stack_read_octa(CPUMMIXState *env, uintptr_t ra)
{
    uint64_t addr = env->sregs[MMIX_SREG_RS] - 8;
    uint64_t value;

    if (mmix_cpu_stack_access_begin(env, MMIX_STACK_ACCESS_UNSAVE, addr,
                                    MMIX_STACK_NO_RING_INDEX, 0)) {
        value = env->stack_access.value;
    } else if (mmix_cpu_hosted_memory_enabled(env)) {
        value = mmix_cpu_hosted_load_octa(env, addr);
    } else {
        value = cpu_ldq_be_data_ra(env, addr, ra);
    }
    env->sregs[MMIX_SREG_RS] = addr;
    mmix_cpu_stack_access_commit(env, &env->stack_access);
    return value;
}

static void mmix_cpu_ensure_local_room(CPUMMIXState *env, unsigned new_rl,
                                       uintptr_t ra)
{
    while (!mmix_cpu_local_room(env, new_rl)) {
        mmix_cpu_stack_store(env, ra);
    }
}

static void mmix_cpu_grow_rl(CPUMMIXState *env, unsigned new_rl, uintptr_t ra)
{
    unsigned old_rl = mmix_cpu_get_rl(env);
    unsigned rg = mmix_cpu_get_rg(env);
    unsigned i;

    new_rl = MIN(new_rl, rg);
    if (new_rl <= old_rl) {
        return;
    }
    mmix_cpu_ensure_local_room(env, new_rl, ra);
    for (i = old_rl; i < new_rl; i++) {
        env->local_regs[mmix_cpu_local_index(env, i)] = 0;
    }
    env->sregs[MMIX_SREG_RL] = new_rl;
}

uint64_t mmix_cpu_read_reg(CPUMMIXState *env, unsigned reg)
{
    unsigned rg = mmix_cpu_get_rg(env);
    unsigned rl = mmix_cpu_get_rl(env);

    if (reg >= MMIX_REGS) {
        return 0;
    }
    if (reg >= rg) {
        return env->regs[reg];
    }
    if (reg < rl) {
        return env->local_regs[mmix_cpu_local_index(env, reg)];
    }
    return 0;
}

static void mmix_cpu_write_reg_ra(CPUMMIXState *env, unsigned reg,
                                  uint64_t val, uintptr_t ra)
{
    unsigned rg = mmix_cpu_get_rg(env);

    if (reg >= MMIX_REGS) {
        return;
    }
    if (reg >= rg) {
        env->regs[reg] = val;
        return;
    }

    mmix_cpu_grow_rl(env, reg + 1, ra);
    env->local_regs[mmix_cpu_local_index(env, reg)] = val;
}

void mmix_cpu_write_reg(CPUMMIXState *env, unsigned reg, uint64_t val)
{
    mmix_cpu_write_reg_ra(env, reg, val, 0);
}

void mmix_cpu_put_rl(CPUMMIXState *env, uint64_t val)
{
    unsigned rl = mmix_cpu_get_rl(env);
    unsigned new_rl = rl;

    if (val < rl) {
        new_rl = val;
    }

    env->sregs[MMIX_SREG_RL] = new_rl;
}

bool mmix_cpu_kernel_operations_enabled(CPUMMIXState *env)
{
    return (env->sregs[MMIX_SREG_RK] & MMIX_RQ_PROGRAM_K) == 0;
}

bool mmix_cpu_in_privileged_location(CPUMMIXState *env)
{
    return (int64_t)env->pc < 0;
}

void mmix_cpu_set_rq_bits(CPUMMIXState *env, uint64_t bits)
{
    uint64_t new_bits = bits & ~env->sregs[MMIX_SREG_RQ];

    env->sregs[MMIX_SREG_RQ] |= bits;
    env->rq_new_bits |= new_bits;
}

#define MMIX_RU_PATTERN_SHIFT 56
#define MMIX_RU_MASK_SHIFT 48
#define MMIX_RU_COUNT_NEGATIVE (1ULL << 47)
#define MMIX_RU_COUNT_MASK (MMIX_RU_COUNT_NEGATIVE - 1)

static void mmix_cpu_count_usage(CPUMMIXState *env, uint32_t insn,
                                 uint64_t location)
{
    uint64_t usage = env->sregs[MMIX_SREG_RU];
    uint8_t pattern = usage >> MMIX_RU_PATTERN_SHIFT;
    uint8_t mask = usage >> MMIX_RU_MASK_SHIFT;
    uint8_t opcode = insn >> 24;

    if (((int64_t)location < 0 && !(usage & MMIX_RU_COUNT_NEGATIVE)) ||
        (opcode & mask) != pattern) {
        return;
    }

    env->sregs[MMIX_SREG_RU] =
        (usage & ~MMIX_RU_COUNT_MASK) |
        ((usage + 1) & MMIX_RU_COUNT_MASK);
}

bool mmix_cpu_retire_instruction(CPUMMIXState *env, uint32_t insn,
                                 uint64_t location)
{
    uint64_t interval = env->sregs[MMIX_SREG_RI];

    mmix_cpu_count_usage(env, insn, location);
    /* Use one deterministic virtual clock pulse per retired instruction. */
    env->sregs[MMIX_SREG_RI] = interval - 1;
    if (interval != 1) {
        return false;
    }

    mmix_cpu_set_rq_bits(env, MMIX_RQ_INTERVAL);
    mmix_cpu_update_interrupt(env);
    return env->sregs[MMIX_SREG_RK] & MMIX_RQ_INTERVAL;
}

void mmix_cpu_record_program_exception(CPUMMIXState *env, uint64_t causes)
{
    env->program_exception_causes |= causes & MMIX_RQ_PROGRAM_MASK;
    mmix_cpu_set_rq_bits(env, causes & MMIX_RQ_PROGRAM_MASK);
}

void mmix_cpu_raise_dynamic_trap(CPUMMIXState *env, uint64_t causes,
                                 uint32_t insn)
{
    CPUState *cs = env_cpu(env);

    env->program_exception_insn = insn;
    mmix_cpu_record_program_exception(env, causes);
    cs->exception_index = EXCP_MMIX_DYNAMIC_TRAP;
    cpu_loop_exit(cs);
}

uint64_t helper_mmix_check_instruction_security(CPUMMIXState *env,
                                                uint32_t insn)
{
    CPUState *cs = env_cpu(env);
    uint8_t opcode = insn >> 24;
    uint64_t cause = 0;

    if (env->stack_overflow_pending) {
        /* The spilling instruction has reached a safe interruption point. */
        env->stack_overflow_pending = false;
        mmix_cpu_set_rq_bits(env, MMIX_RQ_STACK_OVERFLOW);
        mmix_cpu_update_interrupt(env);
        /* A pending spill request must not interrupt a RESUME handoff. */
        if (!env->insn_replay.active && mmix_cpu_interrupt_enabled(env)) {
            cs->exception_index = EXCP_MMIX_INTERRUPT;
            cpu_loop_exit(cs);
        }
    }

    /* Enforce the program-bit security rule from mmix-doc section 37. */
    if (!env_archcpu(env)->security_checks) {
        return 0;
    }
    if (mmix_cpu_in_privileged_location(env)) {
        if (env->sregs[MMIX_SREG_RK] & MMIX_RQ_PROGRAM_P) {
            cause = MMIX_RQ_PROGRAM_P;
        }
    } else if ((env->sregs[MMIX_SREG_RK] & MMIX_RQ_PROGRAM_MASK) !=
               MMIX_RQ_PROGRAM_MASK) {
        cause = MMIX_RQ_PROGRAM_S;
        env->sregs[MMIX_SREG_RK] |= MMIX_RQ_PROGRAM_S;
    }
    if (cause == 0) {
        return 0;
    }

    mmix_cpu_set_rq_bits(env, cause);

    /* MMIXware permits these instructions to establish or leave a context. */
    if (opcode == MMIX_TRAP_OPCODE || opcode == MMIX_PUT_OPCODE ||
        opcode == MMIX_PUTI_OPCODE || opcode == MMIX_RESUME_OPCODE) {
        return 0;
    }
    return cause;
}

void helper_mmix_complete_instruction(CPUMMIXState *env, uint64_t cause,
                                      uint32_t insn, uint64_t continuation)
{
    CPUState *cs = env_cpu(env);
    bool interval_interrupt =
        mmix_cpu_retire_instruction(env, insn, env->pc);

    if (cause != 0) {
        env->npc = continuation;
        mmix_cpu_raise_dynamic_trap(env, cause, insn);
    }
    if (interval_interrupt) {
        env->pc = continuation;
        env->npc = continuation + 4;
        cs->exception_index = EXCP_MMIX_INTERRUPT;
        cpu_loop_exit(cs);
    }
}

void mmix_cpu_check_control_transfer(CPUMMIXState *env, uint32_t insn,
                                     uint64_t destination)
{
    /* MMIXware mmix-doc section 37 and mmix-pipe sections 81 and 331. */
    if ((int64_t)env->pc >= 0 && (int64_t)destination < 0) {
        if (env->sregs[MMIX_SREG_RK] & MMIX_RQ_PROGRAM_P) {
            env->npc = destination;
            mmix_cpu_raise_dynamic_trap(env, MMIX_RQ_PROGRAM_P, insn);
        }
        mmix_cpu_set_rq_bits(env, MMIX_RQ_PROGRAM_P);
    }
}

void helper_mmix_check_control_transfer(CPUMMIXState *env, uint32_t insn,
                                        uint64_t destination)
{
    mmix_cpu_check_control_transfer(env, insn, destination);
}

static void mmix_cpu_update_translation_state(CPUMMIXState *env)
{
    tlb_flush(env_cpu(env));
}

static bool mmix_rk_translation_changed(uint64_t old, uint64_t val)
{
    /* Only rK.k affects cached translations: it gates negative addresses. */
    return (old ^ val) & MMIX_RQ_PROGRAM_K;
}

void mmix_cpu_put_rk(CPUMMIXState *env, uint64_t val)
{
    uint64_t old = env->sregs[MMIX_SREG_RK];

    env->sregs[MMIX_SREG_RK] = val;
    if (mmix_rk_translation_changed(old, val)) {
        mmix_cpu_update_translation_state(env);
    }
    mmix_cpu_update_interrupt(env);
}

static void mmix_cpu_put_rv(CPUMMIXState *env, uint64_t val)
{
    env->sregs[MMIX_SREG_RV] = val;
    env->flat_translation = false;
    mmix_cpu_update_translation_state(env);
}

uint64_t helper_mmix_read_reg(CPUMMIXState *env, uint32_t reg)
{
    return mmix_cpu_read_reg(env, reg);
}

void helper_mmix_prepare_reg_write(CPUMMIXState *env, uint32_t reg)
{
    if (reg < mmix_cpu_get_rg(env)) {
        mmix_cpu_grow_rl(env, reg + 1, GETPC());
    }
}

void helper_mmix_write_reg(CPUMMIXState *env, uint32_t reg, uint64_t val)
{
    mmix_cpu_write_reg_ra(env, reg, val, GETPC());
}

uint64_t helper_mmix_read_sreg(CPUMMIXState *env, uint32_t reg)
{
    uint64_t val;

    if (reg >= MMIX_SREGS) {
        mmix_cpu_raise_emulator_failure(env);
    }
    val = env->sregs[reg];
    if (reg == MMIX_SREG_RQ) {
        /* MMIXware sections 43 and MMIX-PIPE 148 define GET/PUT handoff. */
        env->rq_new_bits = 0;
    }
    return val;
}

static void mmix_cpu_put_rq(CPUMMIXState *env, uint64_t val)
{
    uint64_t latched = env->sregs[MMIX_SREG_RQ] & MMIX_RQ_HARDWARE_MASK;

    /* Software may retain a latched request, but cannot manufacture one. */
    val &= ~MMIX_RQ_HARDWARE_MASK | latched;
    val |= env->rq_new_bits;
    if (env->interrupt_controller_level) {
        val |= MMIX_RQ_INTERRUPT_CONTROLLER;
    }
    if (env->ipi_level) {
        val |= MMIX_RQ_IPI;
    }
    env->sregs[MMIX_SREG_RQ] = val;
    mmix_cpu_update_interrupt(env);
}

static void mmix_cpu_put_rg(CPUMMIXState *env, unsigned new_rg)
{
    unsigned old_rg = mmix_cpu_get_rg(env);
    unsigned i;

    for (i = new_rg; i < old_rg; i++) {
        env->regs[i] = 0;
    }
    env->sregs[MMIX_SREG_RG] = new_rg;
}

static bool mmix_cpu_debug_write_idle(CPUMMIXState *env)
{
    /* These continuations contain operands or ring state tied to the CPU. */
    return env->stack_access.kind == MMIX_STACK_ACCESS_NONE &&
           env->save_restart.phase == MMIX_SAVE_RESTART_NONE &&
           !env->pop_restart.active && !env->unsave_restart_active &&
           !env->insn_replay.active;
}

static bool mmix_cpu_debug_stack_valid(CPUMMIXState *env, uint64_t ro,
                                       uint64_t rs, uint64_t rg,
                                       uint64_t rl)
{
    uint64_t depth;

    if ((ro | rs) & (MMIX_OCTA_SIZE - 1) || ro < rs ||
        rg < MMIX_GLOBAL_REG_MIN || rg >= MMIX_REGS || rl > rg) {
        return false;
    }

    /* The circular register stack needs one empty slot to distinguish wrap. */
    depth = (ro - rs) / MMIX_OCTA_SIZE;
    return depth < env->lring_size && rl < env->lring_size - depth;
}

static void mmix_cpu_debug_put_ro(CPUMMIXState *env, uint64_t val)
{
    uint64_t locals[MMIX_LOCAL_REGS];
    unsigned rl = mmix_cpu_get_rl(env);
    unsigned i;

    for (i = 0; i < rl; i++) {
        locals[i] = env->local_regs[mmix_cpu_local_index(env, i)];
    }
    /* Changing rO must not silently change the visible logical registers. */
    env->sregs[MMIX_SREG_RO] = val;
    for (i = 0; i < rl; i++) {
        env->local_regs[mmix_cpu_local_index(env, i)] = locals[i];
    }
    mmix_trap_restart_note_register_stack_rebase(env);
}

static uint64_t mmix_cpu_debug_hardware_requests(CPUMMIXState *env)
{
    uint64_t requests = 0;

    if (env->interrupt_controller_level) {
        requests |= MMIX_RQ_INTERRUPT_CONTROLLER;
    }
    if (env->ipi_level) {
        requests |= MMIX_RQ_IPI;
    }
    return requests;
}

bool mmix_cpu_debug_write_sreg(CPUMMIXState *env, unsigned reg, uint64_t val)
{
    uint64_t ro = env->sregs[MMIX_SREG_RO];
    uint64_t rs = env->sregs[MMIX_SREG_RS];
    uint64_t rg = env->sregs[MMIX_SREG_RG];
    uint64_t rl = env->sregs[MMIX_SREG_RL];

    if (reg >= MMIX_SREGS) {
        return false;
    }
    if (env->sregs[reg] == val) {
        return true;
    }
    if (!mmix_cpu_debug_write_idle(env)) {
        return false;
    }
    if (reg == MMIX_SREG_RN) {
        return false;
    }

    switch (reg) {
    case MMIX_SREG_RO:
        ro = val;
        break;
    case MMIX_SREG_RS:
        rs = val;
        break;
    case MMIX_SREG_RG:
        rg = val;
        break;
    case MMIX_SREG_RL:
        rl = val;
        break;
    default:
        break;
    }
    if (!mmix_cpu_debug_stack_valid(env, ro, rs, rg, rl)) {
        return false;
    }

    switch (reg) {
    case MMIX_SREG_RO:
        mmix_cpu_debug_put_ro(env, val);
        break;
    case MMIX_SREG_RS:
        env->sregs[reg] = val;
        mmix_trap_restart_note_register_stack_rebase(env);
        break;
    case MMIX_SREG_RG:
        mmix_cpu_put_rg(env, val);
        break;
    case MMIX_SREG_RL:
        mmix_cpu_grow_rl(env, val, 0);
        mmix_cpu_put_rl(env, val);
        break;
    case MMIX_SREG_RA:
        if (val & ~MMIX_RA_VALID_MASK) {
            return false;
        }
        env->sregs[reg] = val;
        break;
    case MMIX_SREG_RK:
        mmix_cpu_put_rk(env, val);
        break;
    case MMIX_SREG_RQ:
        /* Hardware request bits are derived from the target's input lines. */
        if ((val & MMIX_RQ_HARDWARE_MASK) !=
            mmix_cpu_debug_hardware_requests(env)) {
            return false;
        }
        env->sregs[reg] = val;
        env->rq_new_bits = 0;
        mmix_cpu_update_interrupt(env);
        break;
    case MMIX_SREG_RV:
        mmix_cpu_put_rv(env, val);
        break;
    default:
        env->sregs[reg] = val;
        break;
    }
    return true;
}

bool mmix_cpu_debug_write_pc(CPUMMIXState *env, uint64_t val)
{
    if (env->pc == val) {
        return true;
    }
    if (!mmix_cpu_debug_write_idle(env)) {
        return false;
    }
    cpu_set_pc(env_cpu(env), val);
    return true;
}

bool mmix_cpu_debug_write_registers(CPUMMIXState *env,
                                    const uint64_t *regs,
                                    const uint64_t *sregs, uint64_t pc)
{
    uint64_t old_ro = env->sregs[MMIX_SREG_RO];
    uint64_t old_rs = env->sregs[MMIX_SREG_RS];
    uint64_t ro = sregs[MMIX_SREG_RO];
    uint64_t rs = sregs[MMIX_SREG_RS];
    uint64_t rg = sregs[MMIX_SREG_RG];
    uint64_t rl = sregs[MMIX_SREG_RL];
    bool stack_rebased = ro != old_ro || rs != old_rs;
    bool rq_changed;
    bool rv_changed;
    bool translation_changed;
    bool interrupt_changed;
    unsigned int i;

    if (!mmix_cpu_debug_write_idle(env) ||
        !mmix_cpu_debug_stack_valid(env, ro, rs, rg, rl) ||
        sregs[MMIX_SREG_RN] != env->sregs[MMIX_SREG_RN] ||
        (sregs[MMIX_SREG_RA] & ~MMIX_RA_VALID_MASK) ||
        (sregs[MMIX_SREG_RQ] & MMIX_RQ_HARDWARE_MASK) !=
        mmix_cpu_debug_hardware_requests(env)) {
        return false;
    }

    /* A G packet cannot describe older unspilled register-stack frames. */
    if (stack_rebased && (old_ro != old_rs || ro != rs)) {
        return false;
    }
    for (i = rl; i < rg; i++) {
        if (regs[i] != 0) {
            return false;
        }
    }

    rq_changed = env->sregs[MMIX_SREG_RQ] != sregs[MMIX_SREG_RQ];
    rv_changed = env->sregs[MMIX_SREG_RV] != sregs[MMIX_SREG_RV];
    translation_changed = rv_changed ||
        mmix_rk_translation_changed(env->sregs[MMIX_SREG_RK],
                                    sregs[MMIX_SREG_RK]);
    interrupt_changed =
        env->sregs[MMIX_SREG_RK] != sregs[MMIX_SREG_RK] ||
        rq_changed;

    env->sregs[MMIX_SREG_RO] = ro;
    env->sregs[MMIX_SREG_RS] = rs;
    env->sregs[MMIX_SREG_RG] = rg;
    env->sregs[MMIX_SREG_RL] = rl;
    for (i = 0; i < rl; i++) {
        env->local_regs[mmix_cpu_local_index(env, i)] = regs[i];
    }
    for (i = rg; i < MMIX_REGS; i++) {
        env->regs[i] = regs[i];
    }
    for (i = 0; i < MMIX_SREGS; i++) {
        switch (i) {
        case MMIX_SREG_RO:
        case MMIX_SREG_RS:
        case MMIX_SREG_RG:
        case MMIX_SREG_RL:
        case MMIX_SREG_RN:
            break;
        default:
            env->sregs[i] = sregs[i];
            break;
        }
    }
    env->pc = pc;
    env->npc = pc + 4;

    if (rq_changed) {
        env->rq_new_bits = 0;
    }
    if (rv_changed) {
        env->flat_translation = false;
    }
    if (stack_rebased) {
        mmix_trap_restart_note_register_stack_rebase(env);
    }
    if (translation_changed) {
        mmix_cpu_update_translation_state(env);
    }
    if (interrupt_changed) {
        mmix_cpu_update_interrupt(env);
    }
    return true;
}

static bool mmix_sreg_read_only(uint32_t reg)
{
    switch (reg) {
    case MMIX_SREG_RN:
    case MMIX_SREG_RO:
    case MMIX_SREG_RS:
        return true;
    default:
        return false;
    }
}

static bool mmix_sreg_privileged(uint32_t reg)
{
    switch (reg) {
    case MMIX_SREG_RC:
    case MMIX_SREG_RI:
    case MMIX_SREG_RT:
    case MMIX_SREG_RTT:
    case MMIX_SREG_RK:
    case MMIX_SREG_RQ:
    case MMIX_SREG_RU:
    case MMIX_SREG_RV:
        return true;
    default:
        return false;
    }
}

void helper_mmix_put_sreg(CPUMMIXState *env, uint32_t insn, uint32_t reg,
                          uint64_t val)
{
    if (reg >= MMIX_SREGS || mmix_sreg_read_only(reg)) {
        helper_mmix_break_rules(env, insn, 0, val);
        return;
    }
    if (mmix_sreg_privileged(reg) &&
        !mmix_cpu_kernel_operations_enabled(env)) {
        mmix_cpu_raise_dynamic_trap(env, MMIX_RQ_PROGRAM_K, insn);
    }

    switch (reg) {
    case MMIX_SREG_RA:
        if (val & ~MMIX_RA_VALID_MASK) {
            helper_mmix_break_rules(env, insn, 0, val);
            return;
        }
        env->sregs[reg] = val;
        break;
    case MMIX_SREG_RG:
        if (val < 32 || val > 255 || val < mmix_cpu_get_rl(env)) {
            helper_mmix_break_rules(env, insn, 0, val);
            return;
        }
        mmix_cpu_put_rg(env, val);
        break;
    case MMIX_SREG_RL:
        if (val > 255) {
            helper_mmix_break_rules(env, insn, 0, val);
            return;
        }
        mmix_cpu_put_rl(env, val);
        break;
    case MMIX_SREG_RQ:
        mmix_cpu_put_rq(env, val);
        break;
    case MMIX_SREG_RK:
        mmix_cpu_put_rk(env, val);
        break;
    case MMIX_SREG_RV:
        mmix_cpu_put_rv(env, val);
        break;
    default:
        env->sregs[reg] = val;
        break;
    }
}

void helper_mmix_sync(CPUMMIXState *env, uint32_t insn, uint32_t mode)
{
    if (mode >= 4 && mode <= 7 &&
        !mmix_cpu_kernel_operations_enabled(env)) {
        mmix_cpu_raise_dynamic_trap(env, MMIX_RQ_PROGRAM_K, insn);
    }
    if (mode == 6) {
        mmix_cpu_flush_translation_caches(env);
    }
}

G_NORETURN void helper_mmix_power_save(CPUMMIXState *env)
{
    CPUState *cs = env_cpu(env);

    /* Delivery uses rK, but a masked asynchronous request still wakes. */
    if (!mmix_cpu_wakeup_pending(env) &&
        !mmix_cpu_interrupt_enabled(env)) {
        cs->exception_index = EXCP_HLT;
        cs->halted = 1;
        cpu_loop_exit(cs);
    }

    cpu_loop_exit_noexc(cs);
}

uint64_t helper_mmix_ldvts(CPUMMIXState *env, uint32_t insn, uint64_t key)
{
    if (!mmix_cpu_kernel_operations_enabled(env)) {
        mmix_cpu_raise_dynamic_trap(env, MMIX_RQ_PROGRAM_K, insn);
    }

    return mmix_cpu_ldvts(env, key);
}

void helper_mmix_push(CPUMMIXState *env, uint32_t x, uint64_t next_pc)
{
    uintptr_t ra = GETPC();
    unsigned rg = mmix_cpu_get_rg(env);
    unsigned old_rl = mmix_cpu_get_rl(env);
    unsigned hole = x;
    unsigned pushed;
    unsigned new_rl;

    if (x >= rg) {
        hole = old_rl;
        mmix_cpu_ensure_local_room(env, old_rl + 1, ra);
        env->local_regs[mmix_cpu_local_index(env, hole)] = old_rl;
        pushed = old_rl + 1;
        new_rl = 0;
    } else {
        if (x >= old_rl) {
            mmix_cpu_grow_rl(env, x + 1, ra);
            old_rl = x + 1;
        }
        env->local_regs[mmix_cpu_local_index(env, x)] = x;
        pushed = x + 1;
        new_rl = old_rl - pushed;
    }

    env->sregs[MMIX_SREG_RJ] = next_pc;
    env->sregs[MMIX_SREG_RO] += (uint64_t)pushed * 8;
    env->sregs[MMIX_SREG_RL] = new_rl;
}

uint64_t helper_mmix_pop(CPUMMIXState *env, uint32_t x, uint32_t yz)
{
    MMIXPopRestartState *restart = &env->pop_restart;
    uintptr_t ra = GETPC();
    unsigned preserved;
    uint64_t dest;

    if (!restart->active) {
        *restart = (MMIXPopRestartState) {
            .x = x,
            .yz = yz,
            .old_rl = mmix_cpu_get_rl(env),
            .base = env->sregs[MMIX_SREG_RO] >> 3,
            .active = true,
        };
    } else {
        g_assert(restart->x == x);
        g_assert(restart->yz == yz);
    }

    if (!restart->frame_ready) {
        if (mmix_cpu_stack_depth(env) == 0) {
            mmix_cpu_pop_stack_load(env, ra);
        }

        if (x != 0 && x <= restart->old_rl) {
            restart->output =
                env->local_regs[mmix_cpu_local_index(env, x - 1)];
        }

        restart->saved =
            env->local_regs[(restart->base - 1) & env->lring_mask] & 0xff;
        restart->frame_ready = true;
    }

    while (mmix_cpu_stack_depth(env) <= restart->saved) {
        mmix_cpu_pop_stack_load(env, ra);
    }

    if (x != 0) {
        env->local_regs[(restart->base - 1) & env->lring_mask] =
            restart->output;
    }

    preserved = x <= restart->old_rl ? x : restart->old_rl + 1;
    env->sregs[MMIX_SREG_RO] -= (uint64_t)(restart->saved + 1) * 8;
    env->sregs[MMIX_SREG_RL] =
        MIN(restart->saved + preserved, mmix_cpu_get_rg(env));

    dest = env->sregs[MMIX_SREG_RJ] + ((uint64_t)yz << 2);
    memset(restart, 0, sizeof(*restart));
    return dest;
}

static const uint32_t mmix_save_sregs[] = {
    MMIX_SREG_RB,
    MMIX_SREG_RD,
    MMIX_SREG_RE,
    MMIX_SREG_RH,
    MMIX_SREG_RJ,
    MMIX_SREG_RM,
    MMIX_SREG_RR,
    MMIX_SREG_RP,
    MMIX_SREG_RW,
    MMIX_SREG_RX,
    MMIX_SREG_RY,
    MMIX_SREG_RZ,
};

void helper_mmix_save(CPUMMIXState *env, uint32_t insn, uint32_t x)
{
    MMIXSaveRestartState *restart = &env->save_restart;
    uintptr_t ra = GETPC();
    unsigned rg;

    if (restart->phase == MMIX_SAVE_RESTART_NONE) {
        rg = mmix_cpu_get_rg(env);
        if (x < rg) {
            helper_mmix_break_rules(env, insn, 0, 0);
            return;
        }

        restart->phase = MMIX_SAVE_RESTART_PREPARE;
        restart->x = x;
        restart->rg = rg;
        restart->old_rl = mmix_cpu_get_rl(env);
        memcpy(restart->regs, env->regs, sizeof(restart->regs));
        memcpy(restart->sregs, env->sregs, sizeof(restart->sregs));
        restart->packed = ((uint64_t)rg << 56) |
                          (env->sregs[MMIX_SREG_RA] & MMIX_RA_VALID_MASK);
    } else {
        g_assert(restart->x == x);
        rg = restart->rg;
    }

    if (restart->phase == MMIX_SAVE_RESTART_PREPARE) {
        mmix_cpu_ensure_local_room(env, restart->old_rl, ra);
        env->local_regs[mmix_cpu_local_index(env, restart->old_rl)] =
            restart->old_rl;
        env->sregs[MMIX_SREG_RO] += (uint64_t)(restart->old_rl + 1) * 8;
        env->sregs[MMIX_SREG_RL] = 0;
        restart->phase = MMIX_SAVE_RESTART_SPILL;
    }

    if (restart->phase == MMIX_SAVE_RESTART_SPILL) {
        while (env->sregs[MMIX_SREG_RS] != env->sregs[MMIX_SREG_RO]) {
            mmix_cpu_stack_store(env, ra);
        }
        restart->phase = MMIX_SAVE_RESTART_GLOBALS;
        restart->index = rg;
    }

    if (restart->phase == MMIX_SAVE_RESTART_GLOBALS) {
        while (restart->index < MMIX_REGS) {
            mmix_cpu_stack_write_octa(env, restart->regs[restart->index], ra);
            restart->index++;
        }
        restart->phase = MMIX_SAVE_RESTART_SPECIALS;
        restart->index = 0;
    }

    if (restart->phase == MMIX_SAVE_RESTART_SPECIALS) {
        while (restart->index < ARRAY_SIZE(mmix_save_sregs)) {
            mmix_cpu_stack_write_octa(
                env, restart->sregs[mmix_save_sregs[restart->index]], ra);
            restart->index++;
        }
        restart->phase = MMIX_SAVE_RESTART_PACKED;
    }

    mmix_cpu_stack_write_octa(env, restart->packed, ra);

    env->sregs[MMIX_SREG_RO] = env->sregs[MMIX_SREG_RS];
    env->regs[x] = env->sregs[MMIX_SREG_RO] - 8;
    mmix_trap_restart_save_context(env, env->regs[x]);
    memset(restart, 0, sizeof(*restart));
}

void helper_mmix_unsave(CPUMMIXState *env, uint32_t z)
{
    uintptr_t ra = GETPC();
    uint64_t addr;
    uint64_t packed;
    unsigned rg;
    unsigned saved_rl;
    unsigned i;

    if (env->unsave_restart_active) {
        addr = env->unsave_restart_address;
    } else {
        addr = mmix_cpu_read_reg(env, z) & ~7ULL;
        env->unsave_restart_address = addr;
        env->unsave_restart_active = true;
    }
    /* The first lookup can miss before RESUME installs the translation. */
    mmix_trap_restart_restore_context(env, addr);
    env->sregs[MMIX_SREG_RS] = addr + 8;

    packed = mmix_cpu_stack_read_octa(env, ra);
    rg = packed >> 56;
    if (rg < 32) {
        rg = 32;
    }
    env->sregs[MMIX_SREG_RG] = rg;
    env->sregs[MMIX_SREG_RA] = packed & MMIX_RA_VALID_MASK;

    for (i = ARRAY_SIZE(mmix_save_sregs); i > 0; i--) {
        env->sregs[mmix_save_sregs[i - 1]] =
            mmix_cpu_stack_read_octa(env, ra);
    }
    for (i = MMIX_REGS; i > rg; i--) {
        env->regs[i - 1] = mmix_cpu_stack_read_octa(env, ra);
    }

    mmix_cpu_stack_load(env, ra);
    saved_rl = env->local_regs[(env->sregs[MMIX_SREG_RS] >> 3) &
                               env->lring_mask] & 0xff;
    for (i = 0; i < saved_rl; i++) {
        mmix_cpu_stack_load(env, ra);
    }

    env->sregs[MMIX_SREG_RO] = env->sregs[MMIX_SREG_RS];
    env->sregs[MMIX_SREG_RL] = MIN(saved_rl, rg);
    env->unsave_restart_active = false;
    mmix_trap_restart_note_register_stack_rebase(env);
}
