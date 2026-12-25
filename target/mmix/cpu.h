/*
 * QEMU MMIX CPU
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 */

#ifndef MMIX_CPU_H
#define MMIX_CPU_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "qemu/typedefs.h"

#include "cpu-qom.h"
#include "exec/cpu-common.h"
#include "exec/cpu-interrupt.h"
#include "exec/mmu-access-type.h"
#include "hosted-memory.h"

#ifdef CONFIG_USER_ONLY
#error "MMIX does not support user mode emulation"
#endif

#define MMIX_REGS 256
#define MMIX_SREGS 32
#define MMIX_LOCAL_REGS 256
#define MMIX_SEMIHOSTING_HANDLES 256
#define MMIX_GLOBAL_REG_MIN 32
#define MMIX_OCTA_SIZE 8

#define MMIX_INITIAL_RK 0
#define MMIX_INITIAL_RT 0x8000000500000000ULL
#define MMIX_INITIAL_RTT 0x8000000600000000ULL
#define MMIX_INITIAL_RV 0x369c200400000000ULL
#define MMIX_INITIAL_RG MMIX_GLOBAL_REG_MIN
#define MMIX_INITIAL_RL 0
#define MMIX_INITIAL_STACK 0x0000000000010000ULL

/* mmix-doc section 41 assigns three version bytes and five time bytes. */
#define MMIX_RN_VERSION_1_0_0 UINT64_C(0x0100000000000000)
#define MMIX_RN_TIME_MASK     UINT64_C(0x000000ffffffffff)

typedef enum MMIXSpecialReg {
    MMIX_SREG_RB = 0,
    MMIX_SREG_RD = 1,
    MMIX_SREG_RE = 2,
    MMIX_SREG_RH = 3,
    MMIX_SREG_RJ = 4,
    MMIX_SREG_RM = 5,
    MMIX_SREG_RR = 6,
    MMIX_SREG_RBB = 7,
    MMIX_SREG_RC = 8,
    MMIX_SREG_RN = 9,
    MMIX_SREG_RO = 10,
    MMIX_SREG_RS = 11,
    MMIX_SREG_RI = 12,
    MMIX_SREG_RT = 13,
    MMIX_SREG_RTT = 14,
    MMIX_SREG_RK = 15,
    MMIX_SREG_RQ = 16,
    MMIX_SREG_RU = 17,
    MMIX_SREG_RV = 18,
    MMIX_SREG_RG = 19,
    MMIX_SREG_RL = 20,
    MMIX_SREG_RA = 21,
    MMIX_SREG_RF = 22,
    MMIX_SREG_RP = 23,
    MMIX_SREG_RW = 24,
    MMIX_SREG_RX = 25,
    MMIX_SREG_RY = 26,
    MMIX_SREG_RZ = 27,
    MMIX_SREG_RWW = 28,
    MMIX_SREG_RXX = 29,
    MMIX_SREG_RYY = 30,
    MMIX_SREG_RZZ = 31,
} MMIXSpecialReg;

enum {
    EXCP_MMIX_EMULATOR_FAILURE = 1,
    EXCP_MMIX_INTERRUPT = 2,
    EXCP_MMIX_ARITHMETIC_TRIP = 3,
    EXCP_MMIX_DYNAMIC_TRAP = 4,
    EXCP_MMIX_FORCED_TRANSLATION = 5,
};

#define MMIX_RQ_PROGRAM_SHIFT 32
#define MMIX_RQ_PROGRAM_R     (1ULL << 39)
#define MMIX_RQ_PROGRAM_W     (1ULL << 38)
#define MMIX_RQ_PROGRAM_X     (1ULL << 37)
#define MMIX_RQ_PROGRAM_N     (1ULL << 36)
#define MMIX_RQ_PROGRAM_K     (1ULL << 35)
#define MMIX_RQ_PROGRAM_B     (1ULL << 34)
#define MMIX_RQ_PROGRAM_S     (1ULL << 33)
#define MMIX_RQ_PROGRAM_P     (1ULL << 32)
#define MMIX_RQ_PROGRAM_MASK  (0xffULL << MMIX_RQ_PROGRAM_SHIFT)

/* mmix-doc section 40 assigns the interval request to bit 6. */
#define MMIX_RQ_INTERVAL             (1ULL << 6)

/* mmix-doc section 37 leaves high-priority I/O bits implementation-defined. */
#define MMIX_RQ_STACK_OVERFLOW       (1ULL << 7)
#define MMIX_RQ_INTERRUPT_CONTROLLER (1ULL << 8)
#define MMIX_RK_INTERRUPT_CONTROLLER MMIX_RQ_INTERRUPT_CONTROLLER
#define MMIX_RQ_IPI                  (1ULL << 9)
#define MMIX_RK_IPI                  MMIX_RQ_IPI
#define MMIX_RQ_HARDWARE_MASK \
    (MMIX_RQ_INTERRUPT_CONTROLLER | MMIX_RQ_IPI)
#define MMIX_RQ_ASYNC_MASK \
    (MMIX_RQ_INTERVAL | MMIX_RQ_STACK_OVERFLOW | MMIX_RQ_HARDWARE_MASK)
#define MMIX_DYNAMIC_TRAP_RESUME_NEXT (1ULL << 63)
#define MMIX_FORCED_TRANSLATION_EXEC_PREFIX 0x0300000000000000ULL
#define MMIX_TRAP_OPCODE 0x00U
#define MMIX_ORI_OPCODE 0xc1U
#define MMIX_SETH_OPCODE 0xe0U
#define MMIX_PUT_OPCODE 0xf6U
#define MMIX_PUTI_OPCODE 0xf7U
#define MMIX_SWYM_INSN 0xfd000000U
#define MMIX_RESUME_OPCODE 0xf9U
#define MMIX_TB_PC_LOW_MASK 3U
#define MMIX_TB_CHECK_SECURITY (1U << 2)
#define MMIX_TB_INLINE_RETIRE (1U << 3)
#define MMIX_TB_RESTRICTED (1U << 4)
#define MMIX_TB_CHECK_OVERFLOW (1U << 5)
#define MMIX_TB_REPLAY_FLAG (1ULL << 63)
#define MMIX_TB_REPLAY_SUBSTITUTE_FLAG (1ULL << 62)
#define MMIX_TB_REPLAY_MASKED_MEMORY_FLAG (1ULL << 61)
#define MMIX_RU_COUNT_BITS 47
#define MMIX_RU_COUNT_NEGATIVE (1ULL << MMIX_RU_COUNT_BITS)
#define MMIX_RU_COUNT_MASK (MMIX_RU_COUNT_NEGATIVE - 1)
#define MMIX_RA_EVENT_D    (1u << 7)
#define MMIX_RA_EVENT_V    (1u << 6)
#define MMIX_RA_EVENT_W    (1u << 5)
#define MMIX_RA_EVENT_I    (1u << 4)
#define MMIX_RA_EVENT_O    (1u << 3)
#define MMIX_RA_EVENT_U    (1u << 2)
#define MMIX_RA_EVENT_Z    (1u << 1)
#define MMIX_RA_EVENT_X    (1u << 0)
#define MMIX_RA_EVENT_MASK 0xffu
#define MMIX_RA_ENABLE_SHIFT 8
#define MMIX_RA_ROUND_SHIFT 16
#define MMIX_RA_VALID_MASK UINT64_C(0x3ffff)

typedef enum MMIXStackAccessKind {
    MMIX_STACK_ACCESS_NONE,
    MMIX_STACK_ACCESS_SPILL,
    MMIX_STACK_ACCESS_FILL,
    MMIX_STACK_ACCESS_SAVE,
    MMIX_STACK_ACCESS_UNSAVE,
} MMIXStackAccessKind;

typedef struct MMIXStackAccessState {
    MMIXStackAccessKind kind;
    uint32_t ring_index;
    uint64_t address;
    uint64_t value;
    bool completed;
} MMIXStackAccessState;

typedef struct MMIXInsnReplayState {
    uint64_t insn_pc;
    uint64_t continuation;
    uint64_t y;
    uint64_t z;
    uint64_t trap_restart_sequence;
    uint32_t insn;
    bool substitute_operands;
    bool masked_memory_access;
    bool active;
} MMIXInsnReplayState;

typedef struct MMIXDataAccessState {
    /* Reconstructed on an explicit access fault; STSF precomputes value. */
    uint64_t address;
    uint64_t value;
} MMIXDataAccessState;

typedef enum MMIXSaveRestartPhase {
    MMIX_SAVE_RESTART_NONE,
    MMIX_SAVE_RESTART_PREPARE,
    MMIX_SAVE_RESTART_SPILL,
    MMIX_SAVE_RESTART_GLOBALS,
    MMIX_SAVE_RESTART_SPECIALS,
    MMIX_SAVE_RESTART_PACKED,
} MMIXSaveRestartPhase;

typedef struct MMIXSaveRestartState {
    MMIXSaveRestartPhase phase;
    uint32_t x;
    uint32_t rg;
    uint32_t old_rl;
    uint32_t index;
    uint64_t regs[MMIX_REGS];
    uint64_t sregs[MMIX_SREGS];
    uint64_t packed;
} MMIXSaveRestartState;

typedef struct MMIXPopRestartState {
    uint64_t output;
    uint64_t base;
    uint32_t x;
    uint32_t yz;
    uint32_t old_rl;
    uint32_t saved;
    bool frame_ready;
    bool active;
} MMIXPopRestartState;

typedef struct MMIXSaveUnsaveTrapState {
    MMIXSaveRestartState save_restart;
    uint64_t local_regs[MMIX_LOCAL_REGS];
    uint64_t unsave_restart_address;
    uint64_t ro;
    uint64_t rs;
    uint64_t rl;
    bool unsave_restart_active;
} MMIXSaveUnsaveTrapState;

typedef struct MMIXTrapRestartState {
    MMIXStackAccessState stack_access;
    MMIXInsnReplayState interrupted_replay;
    MMIXPopRestartState pop_restart;
    MMIXSaveUnsaveTrapState *save_unsave;
    /* This identity follows a suspended helper through SAVE and UNSAVE. */
    uint64_t sequence;
    uint64_t interrupted_context_sequence;
    uint64_t saved_context_physical;
    uint64_t trap_where;
    uint64_t trap_exec;
    uint64_t trap_y;
    uint64_t trap_rv;
    uint8_t forced_translation_access;
    bool register_stack_rebased;
    /* A selected binding remains recognizable across UNSAVE retries. */
    bool saved_context_bound;
    bool saved_context_valid;
    bool forced_translation;
} MMIXTrapRestartState;

typedef struct CPUArchState {
    /*
     * Architectural registers are split by rG: global registers are backed
     * directly here, while local registers are addressed through the
     * local-register ring below.
     */
    uint64_t regs[MMIX_REGS];
    uint64_t sregs[MMIX_SREGS];

    uint64_t pc;
    uint64_t npc;
    bool test_exit_seen;

    uint64_t local_regs[MMIX_LOCAL_REGS];
    uint32_t lring_size;
    uint32_t lring_mask;
    MMIXStackAccessState stack_access;
    MMIXSaveRestartState save_restart;
    MMIXPopRestartState pop_restart;
    uint64_t unsave_restart_address;
    /*
     * Private restart identity of the currently loaded guest context.
     * Zero denotes an untagged architectural context.
     */
    uint64_t trap_context_sequence;
    bool unsave_restart_active;
    bool stack_overflow_pending;
    /* Owner-only hint, cleared on reset or after observing an empty stack. */
    bool trap_restart_possible;
    uint32_t arithmetic_trip_event;
    /* Recomputed on retry; committed only after result writeback succeeds. */
    uint32_t arithmetic_events;
    uint64_t arithmetic_y;
    uint64_t arithmetic_z;
    uint64_t program_exception_causes;
    uint32_t program_exception_insn;
    uint32_t rule_break_insn;
    uint64_t rule_break_y;
    uint64_t rule_break_z;
    uint32_t data_access_insn;
    MMIXDataAccessState data_access;
    bool program_exception_data_access;
    MMIXInsnReplayState insn_replay;
    uint32_t forced_translation_insn;
    uint64_t forced_translation_address;
    uint64_t forced_translation_where;
    uint8_t forced_translation_access;
    uint64_t rq_new_bits;
    bool interrupt_controller_level;
    bool ipi_level;
    bool flat_translation;
    uint32_t semihosting_file_guestfds[MMIX_SEMIHOSTING_HANDLES];
    uint8_t semihosting_file_modes[MMIX_SEMIHOSTING_HANDLES];
    uint8_t semihosting_pending_open_handle;
    uint8_t semihosting_pending_open_mode;
    uint64_t semihosting_pending_io_length;
    uint64_t semihosting_pending_io_address;
    bool semihosting_pending_io_to_guest;
    bool semihosting_bounce_active;

    struct {} end_reset_fields;
} CPUMMIXState;

typedef struct MMIXAddressTranslation {
    hwaddr physical;
    uint64_t page_size;
    int prot;
    uint64_t causes;
    bool forced_translation;
} MMIXAddressTranslation;

struct ArchCPU {
    CPUState parent_obj;

    CPUMMIXState env;
    /* Reset value for rO and rS before the guest establishes its stack. */
    uint64_t initial_stack;
    /* Immutable rN value restored by reset and incoming migration. */
    uint64_t serial_number;
    bool security_checks;
    /* Architectural I/D translation caches, separate from QEMU's TLB. */
    GArray *instruction_translation_cache;
    GArray *data_translation_cache;
    /* Internal restart state for nested architectural dynamic traps. */
    GArray *trap_restart_stack;
    const MMIXHostedMemoryOps *hosted_memory_ops;
    void *hosted_memory_opaque;
};

struct MMIXCPUClass {
    CPUClass parent_class;

    DeviceRealize parent_realize;
    ResettablePhases parent_phases;
};

#define CPU_RESOLVING_TYPE TYPE_MMIX_CPU

void mmix_cpu_do_interrupt(CPUState *cs);
bool mmix_cpu_exec_interrupt(CPUState *cs, int interrupt_request);
hwaddr mmix_cpu_get_phys_addr_debug(CPUState *cs, vaddr addr);
void mmix_cpu_dump_state(CPUState *cs, FILE *f, int flags);
int mmix_cpu_gdb_read_register(CPUState *cs, GByteArray *buf, int reg);
int mmix_cpu_gdb_write_register(CPUState *cs, uint8_t *buf, int reg);
bool mmix_cpu_gdb_write_registers(CPUState *cs, const uint8_t *buf,
                                  size_t len);
int mmix_cpu_gdb_memory_rw_debug(CPUState *cs, vaddr addr, uint8_t *buf,
                                 size_t len, bool is_write);
int mmix_cpu_memory_rw_debug(CPUState *cs, vaddr address, uint8_t *buffer,
                             size_t length, bool is_write);

uint64_t mmix_cpu_read_reg(CPUMMIXState *env, unsigned reg);
void mmix_cpu_write_reg(CPUMMIXState *env, unsigned reg, uint64_t val);
bool mmix_cpu_debug_write_sreg(CPUMMIXState *env, unsigned reg,
                               uint64_t val);
bool mmix_cpu_debug_write_pc(CPUMMIXState *env, uint64_t val);
bool mmix_cpu_debug_write_registers(CPUMMIXState *env,
                                    const uint64_t *regs,
                                    const uint64_t *sregs, uint64_t pc);
void mmix_cpu_put_rl(CPUMMIXState *env, uint64_t val);
static inline uint64_t mmix_instruction_security_cause(uint64_t pc,
                                                       uint64_t rk)
{
    if ((int64_t)pc < 0) {
        return rk & MMIX_RQ_PROGRAM_P;
    }
    return (rk & MMIX_RQ_PROGRAM_MASK) == MMIX_RQ_PROGRAM_MASK ?
           0 : MMIX_RQ_PROGRAM_S;
}

bool mmix_cpu_kernel_operations_enabled(CPUMMIXState *env);
bool mmix_cpu_in_privileged_location(CPUMMIXState *env);
bool mmix_cpu_interrupt_enabled(CPUMMIXState *env);
bool mmix_cpu_wakeup_pending(CPUMMIXState *env);
void mmix_cpu_update_interrupt(CPUMMIXState *env);
void mmix_cpu_set_interrupt_controller(CPUState *cs, int level);
void mmix_cpu_set_ipi(CPUState *cs, int level);
void mmix_cpu_flush_replay_code_tlb(CPUMMIXState *env);
void mmix_cpu_set_hosted_memory(CPUState *cs,
                                const MMIXHostedMemoryOps *ops,
                                void *opaque);
bool mmix_cpu_hosted_memory_enabled(CPUMMIXState *env);
bool mmix_cpu_hosted_memory_validate(CPUMMIXState *env, uint64_t address,
                                     size_t size, size_t alignment,
                                     Error **errp);
bool mmix_cpu_hosted_memory_read(CPUMMIXState *env, uint64_t address,
                                 void *buffer, size_t size, size_t alignment,
                                 Error **errp);
bool mmix_cpu_hosted_memory_write(CPUMMIXState *env, uint64_t address,
                                  const void *buffer, size_t size,
                                  size_t alignment, Error **errp);
uint32_t mmix_cpu_hosted_fetch(CPUMMIXState *env, vaddr address);
uint64_t mmix_cpu_hosted_load_octa(CPUMMIXState *env, uint64_t address);
void mmix_cpu_hosted_store_octa(CPUMMIXState *env, uint64_t address,
                                uint64_t value);
G_NORETURN void mmix_cpu_shutdown_with_log(CPUMMIXState *env,
                                           const char *reason, int exit_code);
bool mmix_cpu_prepare_stack_store_retry(CPUMMIXState *env,
                                        MMIXStackAccessState *access);
bool mmix_cpu_prepare_stack_load_retry(CPUMMIXState *env,
                                       MMIXStackAccessState *access);
void mmix_cpu_set_rq_bits(CPUMMIXState *env, uint64_t bits);
bool mmix_cpu_retire_instruction(CPUMMIXState *env, uint32_t insn,
                                 uint64_t location);
void mmix_cpu_record_program_exception(CPUMMIXState *env, uint64_t causes);
void mmix_cpu_raise_dynamic_trap(CPUMMIXState *env, uint64_t causes,
                                 uint32_t insn);
void mmix_cpu_check_control_transfer(CPUMMIXState *env, uint32_t insn,
                                     uint64_t destination);
bool mmix_translate_address(CPUMMIXState *env, vaddr address,
                            MMUAccessType access_type, bool debug,
                            bool allow_traps,
                            MMIXAddressTranslation *translation);
bool mmix_cpu_store_stack_continuation(CPUMMIXState *env, vaddr address,
                                       uint64_t value);
uint64_t mmix_cpu_ldvts(CPUMMIXState *env, uint64_t key);
void mmix_cpu_flush_translation_caches(CPUMMIXState *env);
bool mmix_cpu_install_translation(CPUMMIXState *env, vaddr address,
                                  uint64_t pte,
                                  MMUAccessType access_type);

void mmix_translate_init(void);
void mmix_translate_code(CPUState *cs, TranslationBlock *tb,
                         int *max_insns, vaddr pc, void *host_pc);

#endif
