/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef NOLL_DRIVER_H
#define NOLL_DRIVER_H
/*
 * Native compiler driver: a thin orchestration layer over the
 * existing frontend, IR, MIR, allocation, selection, ABI, emitter,
 * ELF writer and runtime stages. Each stage reports structured
 * errors through NollDriverDiagnostic; nothing is printed by the
 * library. The CLI entry point is noll_driver_main.
 */
typedef enum {
    NOLL_STAGE_NONE,
    NOLL_STAGE_LOAD,
    NOLL_STAGE_PARSE,
    NOLL_STAGE_SEMANTIC,
    NOLL_STAGE_TYPECHECK,
    NOLL_STAGE_IR_LOWER,
    NOLL_STAGE_IR_VALIDATE,
    NOLL_STAGE_IR_OPTIMIZE,
    NOLL_STAGE_MIR_LOWER,
    NOLL_STAGE_MIR_VALIDATE,
    NOLL_STAGE_ALLOCATE,
    NOLL_STAGE_REWRITE,
    NOLL_STAGE_SELECT,
    NOLL_STAGE_FRAME,
    NOLL_STAGE_ABI,
    NOLL_STAGE_MACHINE_VALIDATE,
    NOLL_STAGE_EMIT,
    NOLL_STAGE_ELF,
    NOLL_STAGE_LINK,
    NOLL_STAGE_USAGE
} NollStage;
typedef enum {
    NOLL_DRIVER_OK,
    NOLL_DRIVER_INVALID_OPTIONS,
    NOLL_DRIVER_IO_ERROR,
    NOLL_DRIVER_PARSE_ERROR,
    NOLL_DRIVER_SEMANTIC_ERROR,
    NOLL_DRIVER_TYPECHECK_ERROR,
    NOLL_DRIVER_IR_LOWER_FAILED,
    NOLL_DRIVER_IR_VALIDATE_FAILED,
    NOLL_DRIVER_IR_OPTIMIZE_FAILED,
    NOLL_DRIVER_MIR_LOWER_FAILED,
    NOLL_DRIVER_MIR_VALIDATE_FAILED,
    NOLL_DRIVER_ALLOCATE_FAILED,
    NOLL_DRIVER_REWRITE_FAILED,
    NOLL_DRIVER_SELECT_FAILED,
    NOLL_DRIVER_FRAME_FAILED,
    NOLL_DRIVER_ABI_FAILED,
    NOLL_DRIVER_MACHINE_VALIDATE_FAILED,
    NOLL_DRIVER_EMIT_FAILED,
    NOLL_DRIVER_ELF_FAILED,
    NOLL_DRIVER_LINK_FAILED,
    NOLL_DRIVER_OUT_OF_MEMORY
} NollDriverStatus;
typedef struct {
    int optimize;
    /* 0=none, 1=IR opt only, 2=full pipeline (default when
     * optimize is set), 3=full with a larger inline budget.
     * Zero means "derive from optimize" for API compatibility. */
    int opt_level;
    int object_only;
    int freestanding;
    const char *input_path;
    const char *output_path;
    const char *executable_path;
    const char *runtime_lib;
    const char *dump_mir_path;
    const char *dump_machine_path;
    const char *dump_code_path;
    const char *extern_args;
    /* Assembly-text backend: when asm_path is set, write the
     * assembly listing there (NASM syntax, or FASM syntax when
     * use_fasm is also set) instead of running emit/elf. When
     * use_fasm is set without asm_path, assembly is written to a
     * sibling .noll.s temp file and assembled to an ELF object by
     * the external assembler ($NOLL_FASM or "fasm"; a tool whose
     * name contains "nasm" is invoked with NASM arguments and
     * NASM syntax), then linked as usual. */
    const char *asm_path;
    int use_fasm;
} NollDriverOptions;
typedef struct {
    NollStage stage;
    NollDriverStatus status;
    const char *message;
    size_t line;
    size_t column;
} NollDriverDiagnostic;
NollDriverStatus noll_driver_compile(const NollDriverOptions *options, NollDriverDiagnostic *diagnostic);
int noll_driver_should_handle(int argc, char **argv);
int noll_driver_main(int argc, char **argv);
const char *noll_driver_stage_string(NollStage stage);
const char *noll_driver_status_string(NollDriverStatus status);
#endif
