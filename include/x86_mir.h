/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef X86_MIR_H
#define X86_MIR_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "mir.h"
#include "mir_alloc.h"
#include "mir_rewrite.h"
#include "x86_target.h"
/*
 * x86-64 Machine IR for the System V AMD64 target on Linux ELF. This
 * is a separate representation from MIR and allocated MIR: operands
 * are physical registers, immediates, labels, or RBP-relative stack
 * memory. No machine-code bytes are produced at this stage.
 */
typedef enum {
    X86_OPERAND_REGISTER,
    X86_OPERAND_IMMEDIATE,
    X86_OPERAND_MEMORY,
    X86_OPERAND_LABEL
} X86OperandKind;
typedef enum {
    X86_SLOT_NONE,
    X86_SLOT_LOCAL,
    X86_SLOT_SPILL,
    X86_SLOT_TEMP
} X86SlotKind;
typedef struct {
    X86OperandKind kind;
    X86Reg reg;
    int width_bits;
    int64_t immediate;
    double float_value;
    uint64_t float_bits;
    X86Reg base;
    X86Reg index;
    int scale;
    int64_t displacement;
    X86SlotKind slot_kind;
    int slot_id;
    char *symbol;
    /* RIP-relative function-address operand (LEA of a function
     * symbol): label_id is the internal function id (>= 0) or -1
     * for an extern symbol in `symbol`; base is ignored. */
    int function_address;
    /* RIP-relative string-literal operand: string_index names a
     * machine-module string table entry; base is ignored. */
    int has_string;
    int string_index;
    int label_id;
    int virtual_register;
    MirValueKind value_kind;
} X86Operand;
typedef enum {
    X86_MOV,
    X86_MOVSD,
    X86_MOVD,
    X86_MOVZX,
    X86_MOVSXD,
    X86_MOVSX,
    X86_LEA,
    X86_XCHG,
    X86_PUSH,
    X86_POP,
    X86_ADD,
    X86_SUB,
    X86_IMUL,
    X86_MUL,
    X86_SHL,
    X86_SHR,
    X86_SAR,
    X86_IDIV,
    X86_CQO,
    X86_NEG,
    X86_NOT,
    X86_AND,
    X86_OR,
    X86_XOR,
    X86_CMP,
    X86_TEST,
    X86_UCOMISD,
    X86_XORPS,
    X86_XORPD,
    X86_ANDPD,
    X86_ORPD,
    X86_ADDSD,
    X86_SUBSD,
    X86_MULSD,
    X86_DIVSD,
    X86_CVTTSD2SI,
    X86_CVTSI2SD,
    X86_SETE,
    X86_SETNE,
    X86_SETL,
    X86_SETLE,
    X86_SETG,
    X86_SETGE,
    X86_SETB,
    X86_SETBE,
    X86_SETA,
    X86_SETAE,
    X86_JE,
    X86_JNE,
    X86_JL,
    X86_JLE,
    X86_JG,
    X86_JGE,
    X86_JB,
    X86_JBE,
    X86_JA,
    X86_JAE,
    X86_JMP,
    X86_CALL,
    X86_RET,
    X86_NOP
} X86Mnemonic;
typedef struct {
    X86Mnemonic op;
    size_t line;
    size_t column;
    X86Operand operands[3];
    size_t operand_count;
    int width_bits;
    X86Reg implicit_registers[32];
    size_t implicit_count;
    char *symbol;
    int function_id;
    int is_helper;
    int source_virtual_register;
    int source_alloc_op;
    X86Operand *arguments;
    size_t argument_count;
    size_t *argument_sizes;
    int *argument_classes;
    size_t return_size;
    int return_classes[2];
    int return_memory;
} X86Instruction;
typedef struct {
    int id;
    size_t start_index;
    size_t end_index;
    X86Instruction *instructions;
    size_t instruction_count;
    int *successor_ids;
    size_t successor_count;
    int *predecessor_ids;
    size_t predecessor_count;
    int immediate_dominator;
    int has_return;
    int reachable;
} X86BasicBlock;
typedef struct {
    int slot_kind;
    int slot_id;
    int64_t offset;
    int width_bytes;
    int alignment;
    MirValueKind value_kind;
} X86StackSlot;
typedef struct X86StackFrame {
    int function_id;
    X86StackSlot *slots;
    size_t slot_count;
    int64_t local_size;
    int64_t total_size;
    X86Reg *saved_registers;
    size_t saved_count;
    int stack_alignment;
    int64_t static_link_offset;
    /* Leaf functions with no slots, no calls and no RBP-relative
     * operands skip the frame-pointer setup entirely. */
    int omit_frame_pointer;
} X86StackFrame;
typedef struct {
    char *name;
    int vreg;
    int variable_id;
    MirValueKind kind;
    X86Operand location;
    size_t size_bytes;
    int is_aggregate;
} X86MachineParameter;
typedef struct {
    int id;
    int lexical_parent_id;
    char *name;
    X86MachineParameter *parameters;
    size_t parameter_count;
    MirCapture *captures;
    size_t capture_count;
    MirLocalSlot *slots;
    size_t slot_count;
    X86BasicBlock *blocks;
    size_t block_count;
    MirValueKind return_kind;
    size_t return_size;
    int return_is_aggregate;
    struct X86StackFrame *frame;
} X86MachineFunction;
typedef struct {
    X86MachineFunction *functions;
    size_t function_count;
    char **strings;
    size_t *string_lengths;
    size_t string_count;
} X86MachineModule;
typedef enum {
    X86_MACHINE_OK,
    X86_MACHINE_INVALID_MODULE,
    X86_MACHINE_INVALID_FUNCTION,
    X86_MACHINE_INVALID_BLOCK,
    X86_MACHINE_INVALID_INSTRUCTION,
    X86_MACHINE_INVALID_OPERAND,
    X86_MACHINE_INVALID_REGISTER,
    X86_MACHINE_INVALID_LABEL,
    X86_MACHINE_INVALID_CALL,
    X86_MACHINE_OUT_OF_MEMORY
} X86MachineStatus;
void x86_machine_free(X86MachineModule *module);
void x86_machine_print(FILE *stream, const X86MachineModule *module);
void x86_frame_free(X86StackFrame *frame);
X86MachineStatus x86_machine_validate(const X86MachineModule *module, const MirRegisterPool *pool);
const char *x86_machine_status_string(X86MachineStatus status);
const char *x86_mnemonic_name(X86Mnemonic op);
#endif
