/*
 * QEMU MMIX exception helpers
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#include "qemu/osdep.h"
#include "cpu.h"
#include "mmix-helper.h"
#include "semihosting.h"
#include "accel/tcg/cpu-loop.h"
#include "accel/tcg/cpu-mmu-index.h"
#include "accel/tcg/probe.h"
#include "exec/helper-proto.h"
#include "exec/log.h"
#include "qemu/bswap.h"
#include "system/runstate.h"

static QemuMutex mmix_trap_restart_mutex;
static gsize mmix_trap_restart_mutex_initialized;
static uint64_t mmix_trap_restart_sequence;

void mmix_trap_restart_lock(void)
{
    if (g_once_init_enter(&mmix_trap_restart_mutex_initialized)) {
        qemu_mutex_init(&mmix_trap_restart_mutex);
        g_once_init_leave(&mmix_trap_restart_mutex_initialized, 1);
    }
    qemu_mutex_lock(&mmix_trap_restart_mutex);
}

void mmix_trap_restart_unlock(void)
{
    qemu_mutex_unlock(&mmix_trap_restart_mutex);
}

static uint32_t mmix_select_arithmetic_event(uint32_t events)
{
    static const uint32_t priority[] = {
        MMIX_RA_EVENT_D,
        MMIX_RA_EVENT_V,
        MMIX_RA_EVENT_W,
        MMIX_RA_EVENT_I,
        MMIX_RA_EVENT_O,
        MMIX_RA_EVENT_U,
        MMIX_RA_EVENT_Z,
        MMIX_RA_EVENT_X,
    };
    unsigned i;

    events &= MMIX_RA_EVENT_MASK;
    for (i = 0; i < ARRAY_SIZE(priority); i++) {
        if (events & priority[i]) {
            return priority[i];
        }
    }
    return 0;
}

static bool mmix_trip_handlers_available(CPUMMIXState *env)
{
    /* MMIXware mmix-doc section 35 reserves negative addresses for the OS. */
    return (int64_t)env->pc >= 0;
}

static hwaddr mmix_arithmetic_trip_handler(uint32_t event)
{
    switch (event) {
    case MMIX_RA_EVENT_D:
        return 16;
    case MMIX_RA_EVENT_V:
        return 32;
    case MMIX_RA_EVENT_W:
        return 48;
    case MMIX_RA_EVENT_I:
        return 64;
    case MMIX_RA_EVENT_O:
        return 80;
    case MMIX_RA_EVENT_U:
        return 96;
    case MMIX_RA_EVENT_Z:
        return 112;
    case MMIX_RA_EVENT_X:
        return 128;
    default:
        g_assert_not_reached();
    }
}

static void mmix_trap_restart_push(CPUMMIXState *env,
                                   bool forced_translation,
                                   uint64_t where, uint64_t exec,
                                   uint64_t y)
{
    MMIXCPU *cpu = env_archcpu(env);
    MMIXTrapRestartState restart = {
        .stack_access = env->stack_access,
        .interrupted_replay = env->insn_replay,
        .pop_restart = env->pop_restart,
        .interrupted_context_sequence = env->trap_context_sequence,
        .trap_where = where,
        .trap_exec = exec,
        .trap_y = y,
        .trap_rv = env->sregs[MMIX_SREG_RV],
        .forced_translation = forced_translation,
    };

    if (!env->insn_replay.active &&
        env->save_restart.phase == MMIX_SAVE_RESTART_NONE &&
        !env->pop_restart.active &&
        !env->unsave_restart_active &&
        env->stack_access.kind == MMIX_STACK_ACCESS_NONE) {
        return;
    }

    /* An interrupted SAVE/UNSAVE gives its handler a fresh register stack. */
    if (env->save_restart.phase != MMIX_SAVE_RESTART_NONE ||
        env->unsave_restart_active) {
        MMIXSaveUnsaveTrapState *save_unsave = g_new0(
            MMIXSaveUnsaveTrapState, 1);

        save_unsave->save_restart = env->save_restart;
        save_unsave->unsave_restart_address =
            env->unsave_restart_address;
        save_unsave->unsave_restart_active = env->unsave_restart_active;
        save_unsave->ro = env->sregs[MMIX_SREG_RO];
        save_unsave->rs = env->sregs[MMIX_SREG_RS];
        save_unsave->rl = env->sregs[MMIX_SREG_RL];
        memcpy(save_unsave->local_regs, env->local_regs,
               sizeof(save_unsave->local_regs));
        restart.save_unsave = save_unsave;
    }

    if (forced_translation) {
        restart.forced_translation_access = env->forced_translation_access;
    }
    /* A trap accepted before replay executes suspends it at this depth. */
    mmix_cpu_flush_replay_code_tlb(env);
    mmix_trap_restart_lock();
    g_assert(mmix_trap_restart_sequence != UINT64_MAX);
    restart.sequence = ++mmix_trap_restart_sequence;
    g_array_append_val(cpu->trap_restart_stack, restart);
    env->trap_restart_possible = true;
    mmix_trap_restart_unlock();
    env->trap_context_sequence = restart.sequence;
    memset(&env->stack_access, 0, sizeof(env->stack_access));
    memset(&env->insn_replay, 0, sizeof(env->insn_replay));
    memset(&env->save_restart, 0, sizeof(env->save_restart));
    memset(&env->pop_restart, 0, sizeof(env->pop_restart));
    env->unsave_restart_address = 0;
    env->unsave_restart_active = false;
    if (restart.save_unsave != NULL) {
        env->sregs[MMIX_SREG_RO] = env->sregs[MMIX_SREG_RS];
        env->sregs[MMIX_SREG_RL] = 0;
    }
}

static void mmix_trap_restart_restore_register_stack(
    CPUMMIXState *env, const MMIXTrapRestartState *restart)
{
    const MMIXSaveUnsaveTrapState *save_unsave = restart->save_unsave;

    if (save_unsave == NULL) {
        return;
    }

    env->sregs[MMIX_SREG_RO] = save_unsave->ro;
    env->sregs[MMIX_SREG_RS] = save_unsave->rs;
    env->sregs[MMIX_SREG_RL] = save_unsave->rl;
    memcpy(env->local_regs, save_unsave->local_regs,
           sizeof(env->local_regs));
}

static void mmix_trap_restart_restore_helper_state(
    CPUMMIXState *env, const MMIXTrapRestartState *restart)
{
    const MMIXSaveUnsaveTrapState *save_unsave = restart->save_unsave;

    env->pop_restart = restart->pop_restart;
    if (restart->register_stack_rebased && env->pop_restart.active) {
        /* Preserve partial POP progress in the UNSAVE-restored window. */
        env->pop_restart.base = env->sregs[MMIX_SREG_RO] >> 3;
    }

    if (save_unsave == NULL) {
        return;
    }

    env->save_restart = save_unsave->save_restart;
    env->unsave_restart_address = save_unsave->unsave_restart_address;
    env->unsave_restart_active = save_unsave->unsave_restart_active;
}

static void mmix_trap_restart_remove(CPUMMIXState *env, uint64_t sequence)
{
    MMIXTrapRestartState removed = { 0 };
    CPUState *cs;
    bool found = false;

    mmix_trap_restart_lock();
    CPU_FOREACH(cs) {
        MMIXCPU *cpu;
        GArray *stack;
        unsigned int i;

        if (!object_dynamic_cast(OBJECT(cs), TYPE_MMIX_CPU)) {
            continue;
        }
        cpu = MMIX_CPU(cs);
        stack = cpu->trap_restart_stack;
        for (i = 0; i < stack->len; i++) {
            MMIXTrapRestartState *restart = &g_array_index(
                stack, MMIXTrapRestartState, i);

            if (restart->sequence != sequence) {
                continue;
            }
            removed = *restart;
            restart->save_unsave = NULL;
            g_array_remove_index(stack, i);
            found = true;
            break;
        }
        if (found) {
            break;
        }
    }
    mmix_trap_restart_unlock();
    g_assert(found);
    env->insn_replay = removed.interrupted_replay;
    env->trap_context_sequence = removed.interrupted_context_sequence;
    g_free(removed.save_unsave);
}

void mmix_trap_restart_save_context(CPUMMIXState *env, uint64_t address)
{
    MMIXAddressTranslation translation;
    CPUState *cs;
    uint64_t sequence = env->trap_context_sequence;

    if (sequence == 0) {
        return;
    }
    if (!mmix_translate_address(env, address, MMU_DATA_STORE, true, false,
                                &translation)) {
        return;
    }

    mmix_trap_restart_lock();
    CPU_FOREACH(cs) {
        MMIXCPU *cpu;
        GArray *stack;
        unsigned int i;

        if (!object_dynamic_cast(OBJECT(cs), TYPE_MMIX_CPU)) {
            continue;
        }
        cpu = MMIX_CPU(cs);
        stack = cpu->trap_restart_stack;
        for (i = 0; i < stack->len; i++) {
            MMIXTrapRestartState *restart = &g_array_index(
                stack, MMIXTrapRestartState, i);

            if (restart->sequence != sequence) {
                continue;
            }
            restart->saved_context_physical = translation.physical;
            restart->saved_context_bound = true;
            restart->saved_context_valid = true;
            goto out;
        }
    }
out:
    mmix_trap_restart_unlock();
}

void mmix_trap_restart_restore_context(CPUMMIXState *env, uint64_t address)
{
    MMIXAddressTranslation translation;
    CPUState *cs;
    uint64_t current_sequence = env->trap_context_sequence;
    uint64_t selected_sequence = 0;
    MMIXTrapRestartState *selected = NULL;

    if (!mmix_translate_address(env, address, MMU_DATA_LOAD, true, false,
                                &translation)) {
        return;
    }

    /* Virtual SAVE addresses and rV values are not process identities. */
    mmix_trap_restart_lock();
    CPU_FOREACH(cs) {
        MMIXCPU *cpu;
        GArray *stack;
        unsigned int i;

        if (!object_dynamic_cast(OBJECT(cs), TYPE_MMIX_CPU)) {
            continue;
        }
        cpu = MMIX_CPU(cs);
        stack = cpu->trap_restart_stack;
        for (i = 0; i < stack->len; i++) {
            MMIXTrapRestartState *restart = &g_array_index(
                stack, MMIXTrapRestartState, i);

            if (!restart->saved_context_bound ||
                restart->saved_context_physical != translation.physical) {
                continue;
            }
            if (restart->sequence == current_sequence) {
                selected_sequence = restart->sequence;
                selected = restart;
                goto selected;
            }
            if (!restart->saved_context_valid ||
                restart->sequence <= selected_sequence) {
                continue;
            }
            selected_sequence = restart->sequence;
            selected = restart;
        }
    }
selected:
    if (selected != NULL) {
        selected->saved_context_valid = false;
    }
    env->trap_context_sequence = selected_sequence;
    mmix_trap_restart_unlock();
}

void mmix_trap_restart_note_register_stack_rebase(CPUMMIXState *env)
{
    CPUState *cs;
    uint64_t sequence = env->trap_context_sequence;

    mmix_trap_restart_lock();
    CPU_FOREACH(cs) {
        MMIXCPU *cpu;
        GArray *stack;
        unsigned int i;

        if (!object_dynamic_cast(OBJECT(cs), TYPE_MMIX_CPU)) {
            continue;
        }
        cpu = MMIX_CPU(cs);
        stack = cpu->trap_restart_stack;
        for (i = 0; i < stack->len; i++) {
            MMIXTrapRestartState *restart = &g_array_index(
                stack, MMIXTrapRestartState, i);

            if ((sequence != 0 && restart->sequence != sequence) ||
                (sequence == 0 && cpu != env_archcpu(env)) ||
                restart->save_unsave != NULL ||
                restart->stack_access.kind == MMIX_STACK_ACCESS_NONE) {
                continue;
            }
            restart->register_stack_rebased = true;
        }
    }
    mmix_trap_restart_unlock();
}

void helper_mmix_consume_insn_replay(CPUMMIXState *env)
{
    uint64_t sequence = env->insn_replay.trap_restart_sequence;

    g_assert(env->insn_replay.active);
    mmix_cpu_flush_replay_code_tlb(env);
    env->insn_replay.active = false;
    env->insn_replay.masked_memory_access = false;
    if (sequence != 0) {
        /* Restore any replay suspended by a nested trap at consumption. */
        mmix_trap_restart_remove(env, sequence);
    }
}

static void mmix_commit_replay_before_synchronous_trap(CPUMMIXState *env)
{
    /* Forced-translation traps instead suspend replay for an exact retry. */
    if (env->insn_replay.active) {
        helper_mmix_consume_insn_replay(env);
    }
}

static void mmix_cpu_enter_trap(CPUState *cs, hwaddr handler, uint64_t where,
                                uint64_t exec, uint64_t y, uint64_t z)
{
    CPUMMIXState *env = cpu_env(cs);

    mmix_trap_restart_push(env,
                           cs->exception_index == EXCP_MMIX_FORCED_TRANSLATION,
                           where, exec, y);
    env->sregs[MMIX_SREG_RBB] = mmix_cpu_read_reg(env, 255);
    env->sregs[MMIX_SREG_RWW] = where;
    env->sregs[MMIX_SREG_RXX] = exec;
    env->sregs[MMIX_SREG_RYY] = y;
    env->sregs[MMIX_SREG_RZZ] = z;
    mmix_cpu_put_rk(env, 0);
    mmix_cpu_write_reg(env, 255, env->sregs[MMIX_SREG_RJ]);
    env->pc = handler;
    env->npc = handler + 4;
    cs->exception_index = -1;
}

static MMUAccessType mmix_resume_translation_access(uint32_t insn)
{
    if (insn == MMIX_SWYM_INSN) {
        return MMU_INST_FETCH;
    }

    return MMU_DATA_LOAD;
}

static bool mmix_trap_restart_matches(
    const MMIXTrapRestartState *restart, uint64_t where, uint64_t exec,
    uint64_t y)
{
    return restart->trap_where == where && restart->trap_exec == exec &&
           restart->trap_y == y;
}

static bool mmix_trap_restart_select(CPUMMIXState *env, uint64_t sequence,
                                     uint64_t where,
                                     uint64_t exec, uint64_t y,
                                     bool forced_translation,
                                     MMUAccessType access_type, bool remove,
                                     MMIXTrapRestartState *result)
{
    CPUState *cs;
    uint64_t rv = env->sregs[MMIX_SREG_RV];
    uint64_t pop_base = env->sregs[MMIX_SREG_RO] >> 3;
    MMIXCPU *selected_cpu = NULL;
    unsigned int selected_index = 0;
    uint64_t selected_sequence = 0;

    /*
     * A nonzero sequence selects an exact SAVE/UNSAVE-restored context.
     * An untagged context uses architectural trap state and selects the
     * newest matching restart record.
     */
    mmix_trap_restart_lock();
    CPU_FOREACH(cs) {
        MMIXCPU *cpu;
        GArray *stack;
        unsigned int i;

        if (!object_dynamic_cast(OBJECT(cs), TYPE_MMIX_CPU)) {
            continue;
        }
        cpu = MMIX_CPU(cs);
        stack = cpu->trap_restart_stack;
        for (i = stack->len; i > 0; i--) {
            MMIXTrapRestartState *restart = &g_array_index(
                stack, MMIXTrapRestartState, i - 1);

            /* Untagged contexts still identify a suspended POP by rO. */
            if (!mmix_trap_restart_matches(restart, where, exec, y) ||
                restart->forced_translation != forced_translation ||
                (forced_translation && restart->trap_rv != rv) ||
                (forced_translation &&
                 (access_type == MMU_INST_FETCH) !=
                 (restart->forced_translation_access == MMU_INST_FETCH)) ||
                (sequence == 0 && restart->pop_restart.active &&
                 restart->pop_restart.base != pop_base) ||
                (sequence != 0 ? restart->sequence != sequence :
                 restart->sequence <= selected_sequence)) {
                continue;
            }
            selected_cpu = cpu;
            selected_index = i - 1;
            selected_sequence = restart->sequence;
        }
    }
    if (selected_cpu != NULL) {
        MMIXTrapRestartState *restart = &g_array_index(
            selected_cpu->trap_restart_stack, MMIXTrapRestartState,
            selected_index);

        *result = *restart;
        if (remove) {
            restart->save_unsave = NULL;
            g_array_remove_index(selected_cpu->trap_restart_stack,
                                 selected_index);
        }
    }
    mmix_trap_restart_unlock();
    return selected_cpu != NULL;
}

static bool mmix_trap_restart_find(CPUMMIXState *env, uint64_t where,
                                   uint64_t exec, uint64_t y,
                                   MMUAccessType access_type,
                                   MMIXTrapRestartState *result)
{
    return mmix_trap_restart_select(env, 0, where, exec, y, false,
                                    access_type, false, result);
}

static bool mmix_trap_restart_find_sequence(
    CPUMMIXState *env, uint64_t sequence, uint64_t where, uint64_t exec,
    uint64_t y, bool forced_translation, MMUAccessType access_type,
    MMIXTrapRestartState *result)
{
    return mmix_trap_restart_select(env, sequence, where, exec, y,
                                    forced_translation, access_type, false,
                                    result);
}

static bool mmix_trap_restart_find_current(CPUMMIXState *env,
                                           uint64_t where,
                                           MMIXTrapRestartState *result)
{
    GArray *stack = env_archcpu(env)->trap_restart_stack;
    unsigned int i;
    bool found = false;

    mmix_trap_restart_lock();
    for (i = stack->len; i > 0; i--) {
        MMIXTrapRestartState *restart = &g_array_index(
            stack, MMIXTrapRestartState, i - 1);

        if (restart->forced_translation || restart->trap_where != where) {
            continue;
        }
        *result = *restart;
        found = true;
        break;
    }
    mmix_trap_restart_unlock();
    return found;
}

static bool mmix_trap_restart_take(CPUMMIXState *env, uint64_t where,
                                   uint64_t exec, uint64_t y,
                                   bool forced_translation,
                                   MMUAccessType access_type,
                                   MMIXTrapRestartState *result)
{
    return mmix_trap_restart_select(env, 0, where, exec, y,
                                    forced_translation, access_type, true,
                                    result);
}

static bool mmix_trap_restart_take_sequence(
    CPUMMIXState *env, uint64_t sequence, uint64_t where, uint64_t exec,
    uint64_t y, bool forced_translation, MMUAccessType access_type,
    MMIXTrapRestartState *result)
{
    return mmix_trap_restart_select(env, sequence, where, exec, y,
                                    forced_translation, access_type, true,
                                    result);
}

static void mmix_trap_restart_finish(CPUMMIXState *env,
                                     MMIXTrapRestartState *restart,
                                     bool detached)
{
    if (!detached) {
        mmix_trap_restart_remove(env, restart->sequence);
        return;
    }

    env->insn_replay = restart->interrupted_replay;
    env->trap_context_sequence = restart->interrupted_context_sequence;
    g_free(restart->save_unsave);
    restart->save_unsave = NULL;
}

static void mmix_resume_interrupted_instruction(CPUMMIXState *env,
                                                MMIXTrapRestartState *restart,
                                                bool detached, uint64_t where,
                                                uint32_t insn)
{
    mmix_trap_restart_finish(env, restart, detached);
    /*
     * Keep an existing insertion's operands and ownership. An ordinary
     * instruction also needs insertion when its helper resumes: mmix-doc
     * section 38 supplies the instruction in rXX, not in code memory.
     */
    if (!env->insn_replay.active) {
        env->insn_replay = (MMIXInsnReplayState) {
            .insn_pc = where - 4,
            .continuation = where,
            .insn = insn,
            .active = true,
        };
    }
    env->pc = where - 4;
    env->npc = where;
}

static void mmix_raise_arithmetic_trip(CPUMMIXState *env, uint32_t event,
                                       uint32_t insn, uint64_t y, uint64_t z)
{
    CPUState *cs = env_cpu(env);

    env->arithmetic_trip_event = event;
    env->sregs[MMIX_SREG_RW] = env->npc;
    env->sregs[MMIX_SREG_RX] = 0x8000000000000000ULL | insn;
    env->sregs[MMIX_SREG_RY] = y;
    env->sregs[MMIX_SREG_RZ] = z;
    cs->exception_index = EXCP_MMIX_ARITHMETIC_TRIP;
    cpu_loop_exit(cs);
}

static void mmix_update_ra_events_internal(CPUMMIXState *env,
                                           uint32_t events, uint32_t insn,
                                           uint64_t y, uint64_t z,
                                           bool instruction_retired)
{
    uint32_t enables;
    uint32_t disabled_events;
    uint32_t enabled_events;
    uint32_t selected_event;

    events &= MMIX_RA_EVENT_MASK;
    if (events == 0) {
        return;
    }

    if (!mmix_trip_handlers_available(env)) {
        env->sregs[MMIX_SREG_RA] |= events;
        return;
    }

    enables = (env->sregs[MMIX_SREG_RA] >> MMIX_RA_ENABLE_SHIFT) &
              MMIX_RA_EVENT_MASK;
    disabled_events = events & ~enables;
    enabled_events = events & enables;

    env->sregs[MMIX_SREG_RA] |= disabled_events;

    selected_event = mmix_select_arithmetic_event(enabled_events);
    if (selected_event != 0) {
        if (!instruction_retired) {
            /* Arithmetic trips follow execution of the triggering command. */
            mmix_cpu_retire_instruction(env, insn, env->pc);
        }
        mmix_raise_arithmetic_trip(env, selected_event, insn, y, z);
    }
}

void mmix_record_arithmetic_events(CPUMMIXState *env, uint32_t events,
                                   uint64_t y, uint64_t z)
{
    /* Keep the original operands even if later stages quiet a NaN. */
    if (env->arithmetic_events == 0) {
        env->arithmetic_y = y;
        env->arithmetic_z = z;
    }
    env->arithmetic_events |= events;
}

void helper_mmix_commit_arithmetic(CPUMMIXState *env, uint32_t insn)
{
    uint32_t events = env->arithmetic_events;

    env->arithmetic_events = 0;
    mmix_update_ra_events_internal(env, events, insn,
                                   env->arithmetic_y, env->arithmetic_z,
                                   false);
}

void helper_mmix_store_arithmetic(CPUMMIXState *env, uint64_t address,
                                  uint64_t value, uint32_t size,
                                  uint32_t events)
{
    uint64_t octa = 0;
    unsigned shift = (8 - size - (address & (8 - size))) * 8;
    uint32_t enables = env->sregs[MMIX_SREG_RA] >> MMIX_RA_ENABLE_SHIFT;

    if (events == 0) {
        return;
    }
    if (mmix_trip_handlers_available(env) && (events & enables)) {
        if (mmix_cpu_hosted_memory_enabled(env)) {
            octa = mmix_cpu_hosted_load_octa(env, address & ~7ULL);
        } else {
            void *host;

            /*
             * The store has completed. Inspect RAM through its write mapping,
             * without guest read permission, watchpoints or plugin callbacks.
             * MMIO has no surrounding RAM octa: do not read device registers
             * merely to fill rZ; leave the untransferred byte lanes zero.
             */
            probe_access_full_mmu(env, address & ~7ULL, 8, MMU_DATA_STORE,
                                  cpu_mmu_index(env_cpu(env), false),
                                  &host, NULL);
            if (host) {
                octa = ldq_be_p(host);
            }
        }
    }
    /* mmix-doc section 34: store-trip operands describe the memory result. */
    env->arithmetic_events = events;
    env->arithmetic_y = address;
    env->arithmetic_z = deposit64(octa, shift, size * 8, value);
}

G_NORETURN void mmix_cpu_raise_emulator_failure(CPUMMIXState *env)
{
    CPUState *cs = env_cpu(env);

    cs->exception_index = EXCP_MMIX_EMULATOR_FAILURE;
    cpu_loop_exit(cs);
}

void helper_mmix_break_rules(CPUMMIXState *env, uint32_t insn, uint64_t y,
                             uint64_t z)
{
    CPUState *cs = env_cpu(env);

    mmix_cpu_set_rq_bits(env, MMIX_RQ_PROGRAM_B);
    if ((env->sregs[MMIX_SREG_RK] & MMIX_RQ_PROGRAM_B) == 0) {
        return;
    }

    mmix_cpu_record_program_exception(env, MMIX_RQ_PROGRAM_B);
    env->rule_break_insn = insn;
    env->rule_break_y = y;
    env->rule_break_z = z;
    cs->exception_index = EXCP_MMIX_DYNAMIC_TRAP;
    cpu_loop_exit(cs);
}

void helper_mmix_trip(CPUMMIXState *env, uint32_t insn, uint64_t y,
                      uint64_t z)
{
    CPUState *cs = env_cpu(env);

    mmix_commit_replay_before_synchronous_trap(env);
    if (!mmix_trip_handlers_available(env)) {
        mmix_cpu_retire_instruction(env, insn, env->pc);
        env->pc = env->npc;
        env->npc += 4;
        cpu_loop_exit_noexc(cs);
    }

    env->sregs[MMIX_SREG_RW] = env->npc;
    env->sregs[MMIX_SREG_RX] = 0x8000000000000000ULL | insn;
    env->sregs[MMIX_SREG_RY] = y;
    env->sregs[MMIX_SREG_RZ] = z;
    env->sregs[MMIX_SREG_RB] = mmix_cpu_read_reg(env, 255);
    mmix_cpu_write_reg(env, 255, env->sregs[MMIX_SREG_RJ]);
    mmix_cpu_retire_instruction(env, insn, env->pc);
    env->pc = 0;
    env->npc = 4;
    qemu_log_mask(CPU_LOG_INT,
                  "MMIX trip from 0x%016" PRIx64 " to 0x%016x\n",
                  env->sregs[MMIX_SREG_RW] - 4, 0);
    cpu_loop_exit_noexc(cs);
}

void helper_mmix_trap(CPUMMIXState *env, uint32_t insn, uint64_t y,
                      uint64_t z)
{
    CPUState *cs = env_cpu(env);
    uint64_t handler = env->sregs[MMIX_SREG_RT];

    mmix_commit_replay_before_synchronous_trap(env);
    mmix_trap_restart_push(env, false, env->npc,
                           0x8000000000000000ULL | insn, y);
    env->sregs[MMIX_SREG_RWW] = env->npc;
    env->sregs[MMIX_SREG_RXX] = 0x8000000000000000ULL | insn;
    env->sregs[MMIX_SREG_RYY] = y;
    env->sregs[MMIX_SREG_RZZ] = z;
    env->sregs[MMIX_SREG_RBB] = mmix_cpu_read_reg(env, 255);
    mmix_cpu_put_rk(env, 0);
    mmix_cpu_write_reg(env, 255, env->sregs[MMIX_SREG_RJ]);
    mmix_cpu_retire_instruction(env, insn, env->pc);
    env->pc = handler;
    env->npc = handler + 4;
    qemu_log_mask(CPU_LOG_INT,
                  "MMIX trap from 0x%016" PRIx64 " to 0x%016" PRIx64 "\n",
                  env->sregs[MMIX_SREG_RWW] - 4, handler);
    cpu_loop_exit_noexc(cs);
}

static void mmix_resume_unsupported(CPUMMIXState *env, const char *why,
                                    uint64_t exec)
{
    qemu_log_mask(LOG_UNIMP,
                  "MMIX unsupported RESUME %s exec=0x%016" PRIx64 "\n",
                  why, exec);
    mmix_cpu_raise_emulator_failure(env);
}

static bool mmix_resume_ropcode1_eligible(uint32_t insn)
{
    uint8_t op = insn >> 24;

    /*
     * MMIXware mmix-doc section 38 permits normal opcodes in groups 0-3,
     * 6-7, and C-E. Optional SYNCD[I] and SYNCID[I] substitution remains
     * deferred.
     */
    return op <= 0x3f ||
           (op >= 0x60 && op <= 0x7f) ||
           (op >= 0xc0 && op <= 0xef);
}

static bool mmix_resume_destination_marginal(CPUMMIXState *env,
                                             uint32_t insn)
{
    uint8_t x = insn >> 16;

    return x >= env->sregs[MMIX_SREG_RL] &&
           x < env->sregs[MMIX_SREG_RG];
}

G_NORETURN void mmix_cpu_break_rules_and_continue(CPUMMIXState *env,
                                                  uint32_t insn, uint64_t y,
                                                  uint64_t z)
{
    CPUState *cs = env_cpu(env);

    helper_mmix_break_rules(env, insn, y, z);
    env->pc = env->npc;
    env->npc += 4;
    cpu_loop_exit_noexc(cs);
}

static void mmix_resume_state(CPUMMIXState *env, bool trap_state,
                              uint32_t resume_insn, uint32_t resume_z)
{
    CPUState *cs = env_cpu(env);
    uint64_t where;
    uint64_t exec;
    uint64_t y;
    uint64_t z;
    uint8_t ropcode = 0;
    uint32_t insn;
    MMUAccessType translation_access = MMU_DATA_LOAD;
    MMIXTrapRestartState *restart;
    MMIXTrapRestartState untracked_restart = { 0 };
    MMIXTrapRestartState matched_restart = { 0 };
    MMIXTrapRestartState detached_restart = { 0 };
    bool tracked_restart = false;
    bool restart_detached = false;
    bool restart_found;

    restart = &untracked_restart;

    if (trap_state) {
        where = env->sregs[MMIX_SREG_RWW];
        exec = env->sregs[MMIX_SREG_RXX];
        y = env->sregs[MMIX_SREG_RYY];
        z = env->sregs[MMIX_SREG_RZZ];
    } else {
        where = env->sregs[MMIX_SREG_RW];
        exec = env->sregs[MMIX_SREG_RX];
        y = env->sregs[MMIX_SREG_RY];
        z = env->sregs[MMIX_SREG_RZ];
    }

    if (!trap_state && (int64_t)env->pc >= 0 && (int64_t)where < 0) {
        /*
         * MMIX-PIPE section 322 cancels RESUME before examining rX.
         * Unlike a normal jump, its continuation remains the next
         * instruction, even when the p request is masked.
         */
        mmix_cpu_set_rq_bits(env, MMIX_RQ_PROGRAM_P);
        if (env->sregs[MMIX_SREG_RK] & MMIX_RQ_PROGRAM_P) {
            mmix_cpu_raise_dynamic_trap(env, MMIX_RQ_PROGRAM_P, resume_insn);
        }
        mmix_cpu_retire_instruction(env, resume_insn, env->pc);
        env->pc = env->npc;
        env->npc += 4;
        cpu_loop_exit_noexc(cs);
    }

    if (trap_state && (int64_t)exec < 0) {
        if (env->trap_context_sequence != 0) {
            restart_found = mmix_trap_restart_take_sequence(
                env, env->trap_context_sequence, where, exec, y, false,
                MMU_DATA_LOAD, &detached_restart);
        } else {
            restart_found = mmix_trap_restart_take(
                env, where, exec, y, false, MMU_DATA_LOAD,
                &detached_restart);
        }
        if (restart_found) {
            restart = &detached_restart;
            tracked_restart = true;
            restart_detached = true;
        } else {
            restart = &untracked_restart;
            tracked_restart = false;
        }
    }

    if ((int64_t)exec >= 0) {
        ropcode = exec >> 56;
        if (ropcode > 3 || (ropcode == 3 && !trap_state)) {
            mmix_cpu_break_rules_and_continue(
                env, resume_insn, mmix_cpu_read_reg(env, 0),
                mmix_cpu_read_reg(env, resume_z));
        }
        /* Reject at the originating RESUME, before restoring any state. */
        if (ropcode == 0 && ((uint32_t)exec >> 24) == MMIX_RESUME_OPCODE) {
            mmix_cpu_break_rules_and_continue(
                env, resume_insn, mmix_cpu_read_reg(env, 0),
                mmix_cpu_read_reg(env, resume_z));
        }
        if (trap_state && ropcode != 3) {
            if (env->trap_context_sequence != 0) {
                restart_found = mmix_trap_restart_find_sequence(
                    env, env->trap_context_sequence, where, exec, y, false,
                    MMU_DATA_LOAD, &matched_restart);
            } else {
                restart_found =
                    mmix_trap_restart_find_current(env, where,
                                                   &matched_restart) ||
                    mmix_trap_restart_find(env, where, exec, y,
                                           MMU_DATA_LOAD, &matched_restart);
            }
            if (restart_found) {
                restart = &matched_restart;
                tracked_restart = true;
            }
        }
        if ((ropcode == 0 || ropcode == 1) && trap_state &&
            restart->stack_access.kind == MMIX_STACK_ACCESS_NONE &&
            (int64_t)env->pc >= 0) {
            mmix_cpu_break_rules_and_continue(
                env, resume_insn, mmix_cpu_read_reg(env, 0),
                mmix_cpu_read_reg(env, resume_z));
        }
        if ((ropcode == 1 &&
             !mmix_resume_ropcode1_eligible((uint32_t)exec)) ||
            ((ropcode == 1 || ropcode == 2) &&
             mmix_resume_destination_marginal(env, (uint32_t)exec))) {
            mmix_cpu_break_rules_and_continue(
                env, resume_insn, mmix_cpu_read_reg(env, 0),
                mmix_cpu_read_reg(env, resume_z));
        }
        if (ropcode == 3) {
            bool valid;

            translation_access = mmix_resume_translation_access(
                (uint32_t)exec);
            valid = (int64_t)env->pc < 0 &&
                    (exec & 0xffffffff00000000ULL) ==
                    MMIX_FORCED_TRANSLATION_EXEC_PREFIX &&
                    (int64_t)y >= 0 &&
                    ((uint32_t)exec >> 24) != MMIX_RESUME_OPCODE;

            if (!valid ||
                !mmix_cpu_install_translation(env, y, z,
                                              translation_access)) {
                mmix_cpu_break_rules_and_continue(
                    env, resume_insn, mmix_cpu_read_reg(env, 0),
                    mmix_cpu_read_reg(env, resume_z));
            }

            /*
             * SAVE/UNSAVE can move an interrupted context to another CPU.
             * Its private sequence distinguishes otherwise identical trap
             * identities restored in a non-LIFO order.
             */
            if (env->trap_context_sequence != 0) {
                restart_found = mmix_trap_restart_take_sequence(
                    env, env->trap_context_sequence, where, exec, y, true,
                    translation_access, &detached_restart);
            } else {
                restart_found = mmix_trap_restart_take(
                    env, where, exec, y, true, translation_access,
                    &detached_restart);
            }
            if (restart_found) {
                restart = &detached_restart;
                tracked_restart = true;
                restart_detached = true;
            } else {
                restart = &untracked_restart;
                tracked_restart = false;
            }
        }
    }

    if (trap_state) {
        mmix_cpu_put_rk(env, mmix_cpu_read_reg(env, 255));
        mmix_cpu_write_reg(env, 255, env->sregs[MMIX_SREG_RBB]);
    }

    if (trap_state) {
        bool pending_stack_access = true;
        uint64_t cause;

        mmix_trap_restart_restore_register_stack(env, restart);
        mmix_trap_restart_restore_helper_state(env, restart);

        switch (restart->stack_access.kind) {
        case MMIX_STACK_ACCESS_SPILL:
        case MMIX_STACK_ACCESS_SAVE:
            cause = MMIX_RQ_PROGRAM_W;
            break;
        case MMIX_STACK_ACCESS_FILL:
        case MMIX_STACK_ACCESS_UNSAVE:
            cause = MMIX_RQ_PROGRAM_R;
            break;
        default:
            pending_stack_access = false;
            cause = 0;
            break;
        }

        if (pending_stack_access) {
            if (ropcode != 3 && (exec & cause) == 0) {
                mmix_resume_unsupported(env, "invalid pending stack access",
                                        exec);
            }

            if (restart->register_stack_rebased) {
                /* Retry the instruction against the UNSAVE-rebuilt stack. */
                memset(&restart->stack_access, 0,
                       sizeof(restart->stack_access));
                mmix_cpu_retire_instruction(env, resume_insn, env->pc);
                mmix_resume_interrupted_instruction(env, restart,
                                                     restart_detached,
                                                     where, exec);
                cpu_loop_exit_noexc(cs);
            }

            if (cause == MMIX_RQ_PROGRAM_W) {
                g_assert(mmix_cpu_prepare_stack_store_retry(
                    env, &restart->stack_access));
            } else {
                g_assert(mmix_cpu_prepare_stack_load_retry(
                    env, &restart->stack_access));
            }

            if ((int64_t)exec < 0 || ropcode == 1 || ropcode == 2) {
                /*
                 * rWW points past the instruction whose helper faulted.
                 * Re-execution continues at the first access that did not
                 * commit.
                 */
                mmix_cpu_retire_instruction(env, resume_insn, env->pc);
                mmix_resume_interrupted_instruction(env, restart,
                                                     restart_detached,
                                                     where, exec);
                cpu_loop_exit_noexc(cs);
            }
        }
    }

    mmix_cpu_retire_instruction(env, resume_insn, env->pc);

    if ((int64_t)exec < 0) {
        env->pc = where;
        env->npc = where + 4;
        if (tracked_restart) {
            mmix_trap_restart_finish(env, restart, restart_detached);
        }
        cpu_loop_exit_noexc(cs);
    }

    ropcode = exec >> 56;
    insn = exec;
    switch (ropcode) {
    case 2:
    {
        uint32_t events = (exec >> 40) & MMIX_RA_EVENT_MASK;
        uint32_t reg = (insn >> 16) & 0xff;
        uint32_t set_insn = (MMIX_SETH_OPCODE << 24) | (reg << 16);
        uint64_t cause;

        /* MMIX-PIPE section 323 inserts a supplied SETH at rW[W] - 4. */
        env->pc = where - 4;
        env->npc = where;
        cause = helper_mmix_check_instruction_security(env, set_insn);
        mmix_cpu_write_reg(env, reg, z);
        /* Retain the ORI accounting used by MMIX-SIM section 126. */
        mmix_cpu_retire_instruction(env, MMIX_ORI_OPCODE << 24, where - 4);
        if (tracked_restart) {
            mmix_trap_restart_finish(env, restart, restart_detached);
        }
        mmix_update_ra_events_internal(env, events, set_insn, y, z, true);
        if (cause != 0) {
            uint64_t handler = env->sregs[MMIX_SREG_RTT];

            /* The result commits before s/p; retain the supplied operands. */
            qemu_log_mask(CPU_LOG_INT,
                          "MMIX dynamic trap causes=0x%016" PRIx64
                          " from 0x%016" PRIx64 " to 0x%016" PRIx64 "\n",
                          cause, env->pc, handler);
            mmix_commit_replay_before_synchronous_trap(env);
            mmix_cpu_enter_trap(cs, handler, where,
                                MMIX_DYNAMIC_TRAP_RESUME_NEXT | cause |
                                set_insn, y, z);
            cpu_loop_exit_noexc(cs);
        }
        env->pc = where;
        env->npc = where + 4;
        cpu_loop_exit_noexc(cs);
    }
    case 0:
        env->insn_replay = (MMIXInsnReplayState) {
            .insn_pc = where - 4,
            .continuation = where,
            .insn = insn,
            .trap_restart_sequence = tracked_restart ?
                                     restart->sequence : 0,
            .active = true,
        };
        env->pc = env->insn_replay.insn_pc;
        env->npc = env->insn_replay.continuation;
        cpu_loop_exit_noexc(cs);
    case 1:
        env->insn_replay = (MMIXInsnReplayState) {
            .insn_pc = where - 4,
            .continuation = where,
            .y = y,
            .z = z,
            .insn = insn,
            .trap_restart_sequence = tracked_restart ?
                                     restart->sequence : 0,
            .substitute_operands = true,
            .active = true,
        };
        env->pc = env->insn_replay.insn_pc;
        env->npc = env->insn_replay.continuation;
        cpu_loop_exit_noexc(cs);
    case 3:
        env->forced_translation_insn = 0;
        env->forced_translation_address = 0;
        env->forced_translation_where = 0;
        env->forced_translation_access = 0;
        if (translation_access == MMU_INST_FETCH) {
            env->pc = where;
            env->npc = where + 4;
            if (tracked_restart) {
                mmix_trap_restart_finish(env, restart, restart_detached);
            }
            cpu_loop_exit_noexc(cs);
        }

        if (tracked_restart) {
            mmix_resume_interrupted_instruction(env, restart,
                                                 restart_detached,
                                                 where, insn);
            cpu_loop_exit_noexc(cs);
        }

        env->insn_replay = (MMIXInsnReplayState) {
            .insn_pc = where - 4,
            .continuation = where,
            .insn = insn,
            .trap_restart_sequence = 0,
            .active = true,
        };
        env->pc = env->insn_replay.insn_pc;
        env->npc = env->insn_replay.continuation;
        cpu_loop_exit_noexc(cs);
    default:
        g_assert_not_reached();
    }
    g_assert_not_reached();
}

void helper_mmix_resume(CPUMMIXState *env, uint32_t insn, uint32_t z)
{
    switch (z) {
    case 0:
        mmix_resume_state(env, false, insn, z);
        break;
    case 1:
        mmix_resume_state(env, true, insn, z);
        break;
    default:
        g_assert_not_reached();
    }
    g_assert_not_reached();
}

G_NORETURN void mmix_cpu_shutdown_with_log(CPUMMIXState *env,
                                                  const char *reason,
                                                  int exit_code)
{
    CPUState *cs = env_cpu(env);

    if (!env->test_exit_seen) {
        env->test_exit_seen = true;
        if (g_strcmp0(reason, "MMIX test exit") != 0) {
            qemu_log_mask(CPU_LOG_INT, "%s at 0x%016" PRIx64 "\n", reason,
                          env->pc);
        }
        qemu_log_mask(CPU_LOG_INT, "MMIX test exit at 0x%016" PRIx64 "\n",
                      env->pc);
        log_cpu_state_mask(CPU_LOG_INT, cs, 0);
        qemu_system_shutdown_request_with_code(SHUTDOWN_CAUSE_GUEST_SHUTDOWN,
                                               exit_code);
    }
    cs->halted = 1;
    cpu_loop_exit_noexc(cs);
}

void helper_mmix_test_exit(CPUMMIXState *env)
{
    mmix_cpu_shutdown_with_log(env, "MMIX test exit", 0);
}


void mmix_cpu_do_interrupt(CPUState *cs)
{
    CPUMMIXState *env = cpu_env(cs);
    uint32_t event;
    uint64_t causes;
    uint64_t requests;
    uint64_t where;
    hwaddr handler;

    switch (cs->exception_index) {
    case EXCP_MMIX_EMULATOR_FAILURE:
        qemu_log_mask(CPU_LOG_INT,
                      "MMIX emulator failure at 0x%016" PRIx64 "\n",
                      env->pc);
        break;
    case EXCP_MMIX_ARITHMETIC_TRIP:
        event = env->arithmetic_trip_event;
        handler = mmix_arithmetic_trip_handler(event);
        qemu_log_mask(CPU_LOG_INT,
                      "MMIX arithmetic trip event=0x%02x from 0x%016" PRIx64
                      " to 0x%016" HWADDR_PRIx "\n",
                      event, env->pc, handler);
        mmix_commit_replay_before_synchronous_trap(env);
        env->sregs[MMIX_SREG_RB] = mmix_cpu_read_reg(env, 255);
        mmix_cpu_write_reg(env, 255, env->sregs[MMIX_SREG_RJ]);
        env->pc = handler;
        env->npc = handler + 4;
        env->arithmetic_trip_event = 0;
        cs->exception_index = -1;
        break;
    case EXCP_MMIX_DYNAMIC_TRAP: {
        uint64_t exec;
        uint64_t y;
        uint64_t z;

        causes = env->program_exception_causes & MMIX_RQ_PROGRAM_MASK;
        handler = env->sregs[MMIX_SREG_RTT];
        qemu_log_mask(CPU_LOG_INT,
                      "MMIX dynamic trap causes=0x%016" PRIx64
                      " from 0x%016" PRIx64 " to 0x%016" HWADDR_PRIx "\n",
                      causes, env->pc, handler);
        mmix_commit_replay_before_synchronous_trap(env);
        if (causes & MMIX_RQ_PROGRAM_B) {
            mmix_cpu_enter_trap(
                cs, handler, env->npc,
                MMIX_DYNAMIC_TRAP_RESUME_NEXT | causes |
                env->rule_break_insn,
                env->rule_break_y, env->rule_break_z);
            env->rule_break_insn = 0;
            env->rule_break_y = 0;
            env->rule_break_z = 0;
        } else {
            exec = causes | env->program_exception_insn;
            if (causes & (MMIX_RQ_PROGRAM_S | MMIX_RQ_PROGRAM_P)) {
                exec |= MMIX_DYNAMIC_TRAP_RESUME_NEXT;
            }
            y = 0;
            z = 0;
            if (env->program_exception_data_access) {
                y = env->data_access.address;
                z = env->data_access.value;
            }
            mmix_cpu_enter_trap(cs, handler, env->npc, exec, y, z);
        }
        env->program_exception_causes = 0;
        env->program_exception_insn = 0;
        env->program_exception_data_access = false;
        break;
    }
    case EXCP_MMIX_FORCED_TRANSLATION:
        handler = env->sregs[MMIX_SREG_RT];
        where = env->forced_translation_access == MMU_INST_FETCH ?
                env->forced_translation_address : env->npc;
        env->forced_translation_where = where;
        qemu_log_mask(CPU_LOG_INT,
                      "MMIX forced translation trap address=0x%016" PRIx64
                      " from 0x%016" PRIx64 " to 0x%016" HWADDR_PRIx "\n",
                      env->forced_translation_address, env->pc, handler);
        mmix_cpu_enter_trap(
            cs, handler, where,
            MMIX_FORCED_TRANSLATION_EXEC_PREFIX |
            env->forced_translation_insn,
            env->forced_translation_address, 0);
        break;
    case EXCP_MMIX_INTERRUPT:
        requests = env->sregs[MMIX_SREG_RQ] & env->sregs[MMIX_SREG_RK];
        handler = env->sregs[MMIX_SREG_RTT];
        qemu_log_mask(CPU_LOG_INT,
                      "MMIX external dynamic trap requests=0x%016" PRIx64
                      " from 0x%016" PRIx64 " to 0x%016" HWADDR_PRIx "\n",
                      requests, env->pc, handler);
        mmix_cpu_enter_trap(cs, handler, env->pc,
                            MMIX_DYNAMIC_TRAP_RESUME_NEXT, 0, 0);
        break;
    default:
        qemu_log_mask(CPU_LOG_INT, "MMIX exception %d at 0x%016" PRIx64 "\n",
                      cs->exception_index, env->pc);
        break;
    }
}

bool mmix_cpu_exec_interrupt(CPUState *cs, int interrupt_request)
{
    CPUMMIXState *env = cpu_env(cs);

    if (interrupt_request & CPU_INTERRUPT_HARD) {
        /*
         * MMIX-PIPE sections 314 and 323 exclude the RESUME handoff from
         * external interrupt boundaries. The supplied instruction must
         * execute before we can publish a no-replay rXX and continuation.
         * Leave requests pending; synchronous faults still suspend replay.
         */
        if (env->insn_replay.active) {
            return false;
        }
        if (!mmix_cpu_interrupt_enabled(env)) {
            return false;
        }
        cs->exception_index = EXCP_MMIX_INTERRUPT;
        mmix_cpu_do_interrupt(cs);
        return true;
    }

    return false;
}

hwaddr mmix_cpu_get_phys_addr_debug(CPUState *cs, vaddr addr)
{
    CPUMMIXState *env = cpu_env(cs);
    MMIXAddressTranslation translation;
    hwaddr physical;

    if (mmix_semihosting_get_phys_addr_debug(env, addr, &physical)) {
        return physical;
    }

    if (mmix_translate_address(env, addr, MMU_DATA_LOAD, true, false,
                               &translation)) {
        return translation.physical;
    }
    return -1;
}
