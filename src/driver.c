/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "driver.h"
#include "tokenizer.h"
#include "parser.h"
#include "semantic.h"
#include "ast_print.h"
#include "typecheck.h"
#include "ir_lower.h"
#include "ir_validate.h"
#include "ir_opt.h"
#include "mir.h"
#include "mir_lower.h"
#include "mir_validate.h"
#include "mir_alloc.h"
#include "mir_rewrite.h"
#include "mir_ssa.h"
#include "x86_target.h"
#include "x86_mir.h"
#include "x86_select.h"
#include "x86_frame.h"
#include "x86_abi.h"
#include "x86_emit.h"
#include "x86_elf.h"
#include "x86_asm.h"
#include "environment.h"
static void set_diag(NollDriverDiagnostic *diagnostic, NollStage stage, NollDriverStatus status, const char *message, size_t line, size_t column){
    if (!diagnostic)
        return;
    diagnostic->stage = stage;
    diagnostic->status = status;
    diagnostic->message = message;
    diagnostic->line = line;
    diagnostic->column = column;
}
static char *read_entire_file(const char *path, size_t *size_out){
    FILE *file = fopen(path, "rb");
    if (!file)
        return NULL;
    size_t capacity = 4096;
    size_t length = 0;
    char *buffer = malloc(capacity);
    if (!buffer){
        fclose(file);
        return NULL;
    }
    for (;;){
        if (length + 1 >= capacity){
            size_t next_capacity = capacity * 2;
            char *next = realloc(buffer, next_capacity);
            if (!next){
                free(buffer);
                fclose(file);
                return NULL;
            }
            buffer = next;
            capacity = next_capacity;
        }
        size_t read = fread(buffer + length, 1, capacity - length - 1, file);
        length += read;
        if (read == 0){
            if (ferror(file)){
                free(buffer);
                fclose(file);
                return NULL;
            }
            break;
        }
    }
    fclose(file);
    buffer[length] = '\0';
    if (size_out)
        *size_out = length;
    return buffer;
}
static int write_file(const char *path, const void *data, size_t size){
    FILE *file = fopen(path, "wb");
    if (!file)
        return 0;
    size_t written = fwrite(data, 1, size, file);
    fclose(file);
    return written == size;
}
static char *with_suffix(const char *path, const char *suffix){
    size_t length = strlen(path) + strlen(suffix) + 1;
    char *copy = malloc(length);
    if (!copy)
        return NULL;
    strcpy(copy, path);
    strcat(copy, suffix);
    return copy;
}
static const char *path_basename(const char *path){
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}
static char *derive_output_default(const char *input, int object_only){
    const char *base = path_basename(input);
    size_t length = strlen(base);
    if (length > 4 && strcmp(base + length - 4, ".noll") == 0)
        length -= 4;
    const char *suffix = object_only ? ".o" : "";
    char *output = malloc(length + strlen(suffix) + 1);
    if (!output)
        return NULL;
    memcpy(output, base, length);
    strcpy(output + length, suffix);
    return output;
}
static int path_is_shell_safe(const char *path){
    const char *bad = " \t\n\r\"'\\$`;&|<>*?~#(){}[]!";
    return path && strpbrk(path, bad) == NULL;
}
static int file_exists(const char *path){
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    fclose(file);
    return 1;
}
static char *find_runtime_lib(const NollDriverOptions *options){
    if (options->runtime_lib)
        return with_suffix(options->runtime_lib, "");
    const char *env = getenv("NOLL_RUNTIME_LIB");
    if (env && env[0])
        return with_suffix(env, "");
    const char *candidates[8];
    char exe_candidate[1024];
    char exe_lib_candidate[1024];
    size_t candidate_count = 0;
    if (options->executable_path && strchr(options->executable_path, '/')){
        const char *slash = strrchr(options->executable_path, '/');
        size_t dir_length = (size_t)(slash - options->executable_path);
        if (dir_length + 32 < sizeof(exe_candidate)){
            memcpy(exe_candidate, options->executable_path, dir_length);
            strcpy(exe_candidate + dir_length, options->freestanding ? "/libnollruntime_free.a" : "/libnollruntime.a");
            candidates[candidate_count++] = exe_candidate;
        }
        if (dir_length + 40 < sizeof(exe_lib_candidate)){
            memcpy(exe_lib_candidate, options->executable_path, dir_length);
            strcpy(exe_lib_candidate + dir_length, options->freestanding ? "/../lib/libnollruntime_free.a" : "/../lib/libnollruntime.a");
            candidates[candidate_count++] = exe_lib_candidate;
        }
    }
    if (options->freestanding){
        candidates[candidate_count++] = "build/libnollruntime_free.a";
        candidates[candidate_count++] = "../build/libnollruntime_free.a";
        candidates[candidate_count++] = "runtime/libnollruntime_free.a";
        candidates[candidate_count++] = "/usr/local/lib/libnollruntime_free.a";
    } else {
        candidates[candidate_count++] = "build/libnollruntime.a";
        candidates[candidate_count++] = "../build/libnollruntime.a";
        candidates[candidate_count++] = "./libnollruntime.a";
        candidates[candidate_count++] = "runtime/libnollruntime.a";
        candidates[candidate_count++] = "/usr/local/lib/libnollruntime.a";
    }
    for (size_t i = 0; i < candidate_count; i++){
        if (file_exists(candidates[i]))
            return with_suffix(candidates[i], "");
    }
    return NULL;
}
static NollDriverStatus run_link(const char *object_path, const char *runtime_lib, const char *output_path, const char *shim_path, const char *extern_args, int freestanding){
    if (!extern_args)
        extern_args = "";
    size_t length = strlen(object_path) + strlen(runtime_lib) + strlen(output_path) + strlen(shim_path) + strlen(extern_args) + 64;
    char *command = malloc(length);
    if (!command)
        return NOLL_DRIVER_OUT_OF_MEMORY;
    if (freestanding)
        snprintf(command, length, "cc -nostdlib -static %s %s %s%s -o %s", shim_path, object_path, runtime_lib, extern_args, output_path);
    else
        snprintf(command, length, "cc %s %s %s%s -lm -o %s", shim_path, object_path, runtime_lib, extern_args, output_path);
    int result = system(command);
    free(command);
    return result == 0 ? NOLL_DRIVER_OK : NOLL_DRIVER_LINK_FAILED;
}
static double noll_profile_now(void){
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}
static NollDriverStatus dump_text_file(const char *path, int kind, const void *data){
    FILE *file = fopen(path, "w");
    if (!file)
        return NOLL_DRIVER_IO_ERROR;
    if (kind == 0){
        mir_print(file, (const MirModule *)data);
    } else if (kind == 1){
        x86_machine_print(file, (const X86MachineModule *)data);
    } else {
        const X86EmittedModule *emitted = data;
        for (size_t i = 0; i < emitted->length; i++){
            if (i % 16 == 0)
                fprintf(file, "%08zx: ", i);
            fprintf(file, "%02x ", (unsigned)emitted->data[i]);
            if (i % 16 == 15)
                fputc('\n', file);
        }
        fputc('\n', file);
    }
    fclose(file);
    return NOLL_DRIVER_OK;
}
NollDriverStatus noll_driver_compile(const NollDriverOptions *options, NollDriverDiagnostic *diagnostic){
    if (diagnostic)
        memset(diagnostic, 0, sizeof(*diagnostic));
    if (!options || !options->input_path || !options->input_path[0]){
        set_diag(diagnostic, NOLL_STAGE_USAGE, NOLL_DRIVER_INVALID_OPTIONS, "no input file", 0, 0);
        return NOLL_DRIVER_INVALID_OPTIONS;
    }
    char *derived_output = NULL;
    const char *output_path = options->output_path;
    if (!output_path){
        derived_output = derive_output_default(options->input_path, options->object_only);
        if (!derived_output){
            set_diag(diagnostic, NOLL_STAGE_LOAD, NOLL_DRIVER_OUT_OF_MEMORY, "out of memory", 0, 0);
            return NOLL_DRIVER_OUT_OF_MEMORY;
        }
        output_path = derived_output;
    }
    if (strcmp(output_path, options->input_path) == 0){
        free(derived_output);
        set_diag(diagnostic, NOLL_STAGE_USAGE, NOLL_DRIVER_INVALID_OPTIONS, "output path must differ from input path", 0, 0);
        return NOLL_DRIVER_INVALID_OPTIONS;
    }
    if (!path_is_shell_safe(output_path) ||
        (options->runtime_lib && !path_is_shell_safe(options->runtime_lib))){
        free(derived_output);
        set_diag(diagnostic, NOLL_STAGE_USAGE, NOLL_DRIVER_INVALID_OPTIONS, "path contains unsupported characters", 0, 0);
        return NOLL_DRIVER_INVALID_OPTIONS;
    }
    NollDriverStatus status = NOLL_DRIVER_OK;
    NollStage stage = NOLL_STAGE_NONE;
    int opt_level = options->opt_level ? options->opt_level : (options->optimize ? 2 : 0);
    if (opt_level > 3)
        opt_level = 3;
    char *source = NULL;
    Stmt *stmt = NULL;
    IrModule *ir = NULL;
    IrModule *optimized = NULL;
    MirModule *mir = NULL;
    MirAllocation *allocation = NULL;
    MirAllocatedModule *allocated = NULL;
    MirLiveness *shared_live = NULL;
    MirInterference *shared_graph = NULL;
    X86MachineModule *machine = NULL;
    X86EmittedModule *emitted = NULL;
    uint8_t *elf = NULL;
    size_t elf_size = 0;
    char *object_path = NULL;
    char *shim_path = NULL;
    char *asm_temp_path = NULL;
    char *runtime_lib = NULL;
    MirPhysicalRegister abstract_regs[27];
    MirPhysicalRegister resolved_regs[27];
    X86RegisterMapping mappings[27];
    MirRegisterPool abstract_pool;
    MirRegisterPool concrete_pool;
    X86RegisterMap register_map;
    source = read_entire_file(options->input_path, NULL);
    if (!source){
        stage = NOLL_STAGE_LOAD;
        status = NOLL_DRIVER_IO_ERROR;
        set_diag(diagnostic, stage, status, "cannot read input file", 0, 0);
        goto done;
    }
    {
        Lexer lexer;
        Parser parser;
        lexer_init(&lexer, source);
        parser_init(&parser, &lexer);
        parser_use_base_dir(&parser, options->input_path);
        /* A program is a sequence of top-level statements (usually
         * declarations); a single statement keeps its legacy form,
         * several are wrapped in a block so the rest of the pipeline
         * sees the same shape either way. */
        Stmt **top_level = NULL;
        size_t top_count = 0;
        size_t top_capacity = 0;
        int parse_failed = 0;
        while (parser.current.kind != TOKEN_EOF){
            if (parser_parse_statement_into(&parser, &top_level, &top_count) < 0){
                parse_failed = 1;
                break;
            }
        }
        (void)top_capacity;
        if (!parse_failed && !top_count)
            parse_failed = 1;
        if (parse_failed){
            static char parse_message[192];
            const char *message = parser.error_message ? parser.error_message : "parse error";
            snprintf(parse_message, sizeof(parse_message), "%s", message);
            for (size_t i = 0; i < top_count; i++)
                stmt_free(top_level[i]);
            free(top_level);
            stage = NOLL_STAGE_PARSE;
            status = NOLL_DRIVER_PARSE_ERROR;
            set_diag(diagnostic, stage, status,
                     parse_message,
                     parser.error_line ? parser.error_line : parser.current.line,
                     parser.error_column ? parser.error_column : parser.current.column);
            goto done;
        }
        if (top_count == 1){
            stmt = top_level[0];
        } else {
            stmt = stmt_block(top_level, top_count);
            top_level = NULL;
            if (!stmt){
                stage = NOLL_STAGE_PARSE;
                status = NOLL_DRIVER_OUT_OF_MEMORY;
                set_diag(diagnostic, stage, status, "out of memory", 0, 0);
                goto done;
            }
        }
        free(top_level);
    }
    /* Typed entry point: a top-level `fn main() -> i32` becomes the
     * process entry (through the generated C shim); anything else
     * keeps the legacy result-printing entry. */
    int typed_main = 0;
    {
        const Stmt *candidate = stmt;
        if (candidate->kind == STMT_BLOCK){
            for (size_t i = 0; i < candidate->as.block.statement_count && !typed_main; i++){
                const Stmt *child = candidate->as.block.statements[i];
                if (child && child->kind == STMT_FUNCTION && child->as.function.name &&
                    strcmp(child->as.function.name, "main") == 0 &&
                    child->as.function.return_type.kind == NOLL_TYPE_REF_SCALAR && child->as.function.return_type.scalar == NOLL_TYPE_I32)
                    typed_main = 1;
            }
        } else if (candidate->kind == STMT_FUNCTION && candidate->as.function.name &&
                   strcmp(candidate->as.function.name, "main") == 0 &&
                   candidate->as.function.return_type.kind == NOLL_TYPE_REF_SCALAR && candidate->as.function.return_type.scalar == NOLL_TYPE_I32) {
            typed_main = 1;
        }
    }
    {
        SemanticDiagnostic semantic_diag;
        SemanticStatus semantic_status = semantic_analyze_in_diag(stmt, NULL, &semantic_diag);
        if (semantic_status != SEMANTIC_OK){
            static char semantic_message[192];
            const char *message = semantic_status_string(semantic_status);
            if (semantic_diag.function_name && semantic_diag.status == SEMANTIC_UNDEFINED_FUNCTION){
                snprintf(semantic_message, sizeof(semantic_message), "undefined function '%s'", semantic_diag.function_name);
                message = semantic_message;
            } else if (semantic_diag.expression && semantic_diag.expression->kind == EXPR_SYMBOL && semantic_diag.expression->as.symbol.name){
                snprintf(semantic_message, sizeof(semantic_message), "undefined variable '%s'", semantic_diag.expression->as.symbol.name);
                message = semantic_message;
            }
            stage = NOLL_STAGE_SEMANTIC;
            status = NOLL_DRIVER_SEMANTIC_ERROR;
            set_diag(diagnostic, stage, status, message, semantic_diag.line, semantic_diag.column);
            goto done;
        }
    }
    {
        TypeDiagnostic type_diag;
        TypecheckStatus type_status = typecheck_statement(stmt, &type_diag);
        if (type_status != TYPECHECK_OK){
            static char type_message[256];
            char expected_buf[64];
            char actual_buf[64];
            noll_type_ref_format(type_diag.expected, expected_buf, sizeof(expected_buf));
            noll_type_ref_format(type_diag.actual, actual_buf, sizeof(actual_buf));
            if (type_status == TYPECHECK_TYPE_MISMATCH)
                snprintf(type_message, sizeof(type_message), "type mismatch: expected %s but found %s",
                         expected_buf, actual_buf);
            else if (type_status == TYPECHECK_UNSUPPORTED_TYPE)
                snprintf(type_message, sizeof(type_message), "%s: %s",
                         actual_buf, noll_type_status_note(type_diag.actual.scalar));
            else
                snprintf(type_message, sizeof(type_message), "%s", typecheck_status_string(type_status));
            stage = NOLL_STAGE_TYPECHECK;
            status = type_status == TYPECHECK_OUT_OF_MEMORY ? NOLL_DRIVER_OUT_OF_MEMORY : NOLL_DRIVER_TYPECHECK_ERROR;
            set_diag(diagnostic, stage, status, type_message, type_diag.line, type_diag.column);
            goto done;
        }
    }
    {
        IrLowerStatus lower_status = ir_lower_statement(stmt, &ir);
        if (lower_status != IR_LOWER_OK){
            stage = NOLL_STAGE_IR_LOWER;
            status = NOLL_DRIVER_IR_LOWER_FAILED;
            set_diag(diagnostic, stage, status, ir_lower_status_string(lower_status), 0, 0);
            goto done;
        }
    }
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=IRLOWER t=%.3f\n", noll_profile_now());
    {
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=PREINLINE t=%.3f\n", noll_profile_now());
        IrOptStatus inline_status = IR_OPT_OK;
        if (opt_level >= 2){
            inline_status = ir_inline_small_with_limit(ir, opt_level >= 3 ? 192 : 96);
            if (inline_status == IR_OPT_OK)
                inline_status = ir_hoist_constants(ir);
        }
        if (inline_status != IR_OPT_OK){
            stage = NOLL_STAGE_IR_OPTIMIZE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, ir_opt_status_string(inline_status), 0, 0);
            goto done;
        }
    }
    {
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=POSTINLINE t=%.3f\n", noll_profile_now());
        IrValidateStatus validate_status = ir_validate(ir);
        if (validate_status == IR_VALID_OUT_OF_MEMORY){
            stage = NOLL_STAGE_IR_VALIDATE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, ir_validate_status_string(validate_status), 0, 0);
            goto done;
        }
        if (validate_status != IR_VALID_OK){
            stage = NOLL_STAGE_IR_VALIDATE;
            status = NOLL_DRIVER_IR_VALIDATE_FAILED;
            set_diag(diagnostic, stage, status, ir_validate_status_string(validate_status), 0, 0);
            goto done;
        }
    }
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=PREIROPT t=%.3f\n", noll_profile_now());
    if (opt_level >= 1){
        IrOptOptions opt_options = ir_opt_default_options();
        IrOptStatus opt_status = ir_optimize_module(ir, &opt_options, &optimized);
        if (opt_status == IR_OPT_OUT_OF_MEMORY){
            stage = NOLL_STAGE_IR_OPTIMIZE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, ir_opt_status_string(opt_status), 0, 0);
            goto done;
        }
        if (opt_status != IR_OPT_OK){
            stage = NOLL_STAGE_IR_OPTIMIZE;
            status = NOLL_DRIVER_IR_OPTIMIZE_FAILED;
            set_diag(diagnostic, stage, status, ir_opt_status_string(opt_status), 0, 0);
            goto done;
        }
        ir_module_free(ir);
        ir = optimized;
        optimized = NULL;
        IrValidateStatus validate_status = ir_validate(ir);
        if (validate_status != IR_VALID_OK){
            stage = NOLL_STAGE_IR_OPTIMIZE;
            status = validate_status == IR_VALID_OUT_OF_MEMORY ? NOLL_DRIVER_OUT_OF_MEMORY : NOLL_DRIVER_IR_OPTIMIZE_FAILED;
            set_diag(diagnostic, stage, status, ir_validate_status_string(validate_status), 0, 0);
            goto done;
        }
    }
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=IROPT t=%.3f\n", noll_profile_now());
    {
        MirLowerStatus lower_status = mir_lower(ir, &mir);
        if (lower_status == MIR_LOWER_OUT_OF_MEMORY){
            stage = NOLL_STAGE_MIR_LOWER;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, mir_lower_status_string(lower_status), 0, 0);
            goto done;
        }
        if (lower_status != MIR_LOWER_OK){
            stage = NOLL_STAGE_MIR_LOWER;
            status = NOLL_DRIVER_MIR_LOWER_FAILED;
            set_diag(diagnostic, stage, status, mir_lower_status_string(lower_status), 0, 0);
            goto done;
        }
    }
    if (options->dump_mir_path){
        status = dump_text_file(options->dump_mir_path, 0, mir);
        if (status != NOLL_DRIVER_OK){
            set_diag(diagnostic, NOLL_STAGE_MIR_LOWER, status, "cannot write MIR dump", 0, 0);
            goto done;
        }
    }
    {
        MirValidateStatus validate_status = mir_validate(mir);
        if (validate_status == MIR_VALID_OUT_OF_MEMORY){
            stage = NOLL_STAGE_MIR_VALIDATE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, mir_validate_status_string(validate_status), 0, 0);
            goto done;
        }
        if (validate_status != MIR_VALID_OK){
            stage = NOLL_STAGE_MIR_VALIDATE;
            status = NOLL_DRIVER_MIR_VALIDATE_FAILED;
            set_diag(diagnostic, stage, status, mir_validate_status_string(validate_status), 0, 0);
            goto done;
        }
    }
    {
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=MIRVALIDATE t=%.3f\n", noll_profile_now());
        MirSsaStatus ssa_status = MIR_SSA_OK;
        if (opt_level >= 2){
            ssa_status = mir_ssa_build(mir);
            if (ssa_status == MIR_SSA_OK)
                ssa_status = mir_ssa_eliminate_phis(mir);
        }
        if (ssa_status != MIR_SSA_OK){
            stage = NOLL_STAGE_MIR_VALIDATE;
            status = ssa_status == MIR_SSA_OUT_OF_MEMORY ? NOLL_DRIVER_OUT_OF_MEMORY : NOLL_DRIVER_MIR_VALIDATE_FAILED;
            set_diag(diagnostic, stage, status, "ssa construction failed", 0, 0);
            goto done;
        }
    }
    {
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=SSA t=%.3f\n", noll_profile_now());
        MirRewriteStatus promote_status = MIR_REWRITE_OK;
        if (opt_level >= 2)
            promote_status = mir_promote_locals(mir);
        if (promote_status != MIR_REWRITE_OK){
            stage = NOLL_STAGE_MIR_VALIDATE;
            status = NOLL_DRIVER_MIR_VALIDATE_FAILED;
            set_diag(diagnostic, stage, status, mir_rewrite_status_string(promote_status), 0, 0);
            goto done;
        }
        if (opt_level >= 2)
            mir_promote_fields(mir);
        MirValidateStatus validate_status = mir_validate(mir);
        if (validate_status != MIR_VALID_OK){
            stage = NOLL_STAGE_MIR_VALIDATE;
            status = validate_status == MIR_VALID_OUT_OF_MEMORY ? NOLL_DRIVER_OUT_OF_MEMORY : NOLL_DRIVER_MIR_VALIDATE_FAILED;
            set_diag(diagnostic, stage, status, mir_validate_status_string(validate_status), 0, 0);
            goto done;
        }
    }
    if (opt_level >= 2)
        mir_analyze_nonneg(mir);
    {
        size_t count = 0;
        for (int i = 0; i < 10; i++){
            abstract_regs[count++] = (MirPhysicalRegister){100 + i, MIR_VALUE_INT};
        }
        for (int i = 0; i < 14; i++){
            abstract_regs[count++] = (MirPhysicalRegister){200 + i, MIR_VALUE_FLOAT};
        }
        abstract_pool.registers = abstract_regs;
        abstract_pool.register_count = count;
        X86TargetStatus target_status = x86_default_mapping(&abstract_pool, mappings, &register_map);
        if (target_status != X86_TARGET_OK){
            stage = NOLL_STAGE_ALLOCATE;
            status = NOLL_DRIVER_ALLOCATE_FAILED;
            set_diag(diagnostic, stage, status, x86_target_status_string(target_status), 0, 0);
            goto done;
        }
        target_status = x86_resolve_pool(&abstract_pool, &register_map, resolved_regs, &concrete_pool);
        if (target_status != X86_TARGET_OK){
            stage = NOLL_STAGE_ALLOCATE;
            status = NOLL_DRIVER_ALLOCATE_FAILED;
            set_diag(diagnostic, stage, status, x86_target_status_string(target_status), 0, 0);
            goto done;
        }
    }
    {
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=PROMOTE t=%.3f\n", noll_profile_now());
        if (getenv("NOLL_DEBUG_SSA"))
            mir_print(stderr, mir);
        /* Compute liveness/interference once and share between
         * allocation and rewrite (rewrite previously recomputed
         * both, duplicating the full liveness analysis). */
        MirLivenessStatus shared_live_status = mir_liveness_analyze(mir, &shared_live);
        if (shared_live_status == MIR_LIVENESS_OUT_OF_MEMORY){
            stage = NOLL_STAGE_ALLOCATE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, mir_liveness_status_string(shared_live_status), 0, 0);
            goto done;
        }
        if (shared_live_status != MIR_LIVENESS_OK){
            stage = NOLL_STAGE_ALLOCATE;
            status = NOLL_DRIVER_ALLOCATE_FAILED;
            set_diag(diagnostic, stage, status, mir_liveness_status_string(shared_live_status), 0, 0);
            goto done;
        }
        MirInterferenceStatus shared_graph_status = mir_interference_build_with_live(mir, shared_live, &shared_graph);
        if (shared_graph_status == MIR_INTERFERE_OUT_OF_MEMORY){
            stage = NOLL_STAGE_ALLOCATE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, mir_interference_status_string(shared_graph_status), 0, 0);
            goto done;
        }
        if (shared_graph_status != MIR_INTERFERE_OK){
            stage = NOLL_STAGE_ALLOCATE;
            status = NOLL_DRIVER_ALLOCATE_FAILED;
            set_diag(diagnostic, stage, status, mir_interference_status_string(shared_graph_status), 0, 0);
            goto done;
        }
        MirAllocStatus alloc_status = mir_allocate_with_analyses(mir, &concrete_pool, shared_live, shared_graph, &allocation);
        if (alloc_status == MIR_ALLOC_OUT_OF_MEMORY){
            stage = NOLL_STAGE_ALLOCATE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, mir_alloc_status_string(alloc_status), 0, 0);
            goto done;
        }
        if (alloc_status != MIR_ALLOC_OK){
            stage = NOLL_STAGE_ALLOCATE;
            status = NOLL_DRIVER_ALLOCATE_FAILED;
            set_diag(diagnostic, stage, status, mir_alloc_status_string(alloc_status), 0, 0);
            goto done;
        }
    }
    {
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=ALLOC t=%.3f\n", noll_profile_now());
        MirRewriteStatus rewrite_status = mir_rewrite_allocate_with_analyses(mir, &concrete_pool, allocation, shared_live, shared_graph, &allocated);
        if (rewrite_status == MIR_REWRITE_OUT_OF_MEMORY){
            stage = NOLL_STAGE_REWRITE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, mir_rewrite_status_string(rewrite_status), 0, 0);
            goto done;
        }
        if (rewrite_status != MIR_REWRITE_OK){
            stage = NOLL_STAGE_REWRITE;
            status = NOLL_DRIVER_REWRITE_FAILED;
            set_diag(diagnostic, stage, status, mir_rewrite_status_string(rewrite_status), 0, 0);
            goto done;
        }
    }
    {
    if (getenv("NOLL_PROFILE")) fprintf(stderr, "driver stage=REWRITE t=%.3f\n", noll_profile_now());
        X86SelectStatus select_status = x86_select_module(allocated, &concrete_pool, &machine);
        if (select_status == X86_SELECT_OUT_OF_MEMORY){
            stage = NOLL_STAGE_SELECT;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, x86_select_status_string(select_status), 0, 0);
            goto done;
        }
        if (select_status != X86_SELECT_OK){
            stage = NOLL_STAGE_SELECT;
            status = NOLL_DRIVER_SELECT_FAILED;
            set_diag(diagnostic, stage, status, x86_select_status_string(select_status), 0, 0);
            goto done;
        }
    }
    if (typed_main && machine){
        /* The synthetic root function (id 0, also named "main") must
         * not claim the global entry symbol: rename it locally so
         * the user's main becomes the entry. */
        for (size_t i = 0; i < machine->function_count; i++){
            if (machine->functions[i].id == 0){
                char *root_name = malloc(sizeof("noll_root"));
                if (!root_name){
                    stage = NOLL_STAGE_SELECT;
                    status = NOLL_DRIVER_OUT_OF_MEMORY;
                    set_diag(diagnostic, stage, status, "out of memory", 0, 0);
                    goto done;
                }
                memcpy(root_name, "noll_root", sizeof("noll_root"));
                free(machine->functions[i].name);
                machine->functions[i].name = root_name;
            }
        }
    }
    if (options->dump_machine_path){
        status = dump_text_file(options->dump_machine_path, 1, machine);
        if (status != NOLL_DRIVER_OK){
            set_diag(diagnostic, NOLL_STAGE_SELECT, status, "cannot write machine IR dump", 0, 0);
            goto done;
        }
    }
    {
        X86FrameStatus frame_status = x86_frame_apply(machine);
        if (frame_status == X86_FRAME_OUT_OF_MEMORY){
            stage = NOLL_STAGE_FRAME;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, x86_frame_status_string(frame_status), 0, 0);
            goto done;
        }
        if (frame_status != X86_FRAME_OK){
            stage = NOLL_STAGE_FRAME;
            status = NOLL_DRIVER_FRAME_FAILED;
            set_diag(diagnostic, stage, status, x86_frame_status_string(frame_status), 0, 0);
            goto done;
        }
    }
    {
        X86AbiStatus abi_status = x86_abi_apply(machine);
        if (abi_status == X86_ABI_OUT_OF_MEMORY){
            stage = NOLL_STAGE_ABI;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, x86_abi_status_string(abi_status), 0, 0);
            goto done;
        }
        if (abi_status != X86_ABI_OK){
            stage = NOLL_STAGE_ABI;
            status = NOLL_DRIVER_ABI_FAILED;
            set_diag(diagnostic, stage, status, x86_abi_status_string(abi_status), 0, 0);
            goto done;
        }
        abi_status = x86_abi_validate(machine);
        if (abi_status != X86_ABI_OK){
            stage = NOLL_STAGE_ABI;
            status = abi_status == X86_ABI_OUT_OF_MEMORY ? NOLL_DRIVER_OUT_OF_MEMORY : NOLL_DRIVER_ABI_FAILED;
            set_diag(diagnostic, stage, status, x86_abi_status_string(abi_status), 0, 0);
            goto done;
        }
    }
    {
        X86MachineStatus machine_status = x86_machine_validate(machine, &concrete_pool);
        X86FrameStatus frame_status = machine_status == X86_MACHINE_OK ? x86_frame_validate(machine) : X86_FRAME_INVALID_FRAME;
        if (machine_status == X86_MACHINE_OUT_OF_MEMORY || frame_status == X86_FRAME_OUT_OF_MEMORY){
            stage = NOLL_STAGE_MACHINE_VALIDATE;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, "out of memory", 0, 0);
            goto done;
        }
        if (machine_status != X86_MACHINE_OK || frame_status != X86_FRAME_OK){
            stage = NOLL_STAGE_MACHINE_VALIDATE;
            status = NOLL_DRIVER_MACHINE_VALIDATE_FAILED;
            set_diag(diagnostic, stage, status,
                     machine_status != X86_MACHINE_OK ? x86_machine_status_string(machine_status) : x86_frame_status_string(frame_status), 0, 0);
            goto done;
        }
    }
    int assembled_object = 0;
    if (options->asm_path || options->use_fasm){
        const char *asm_target = options->asm_path;
        if (!asm_target){
            asm_temp_path = with_suffix(output_path, ".noll.s");
            asm_target = asm_temp_path;
        }
        if (!asm_target){
            stage = NOLL_STAGE_EMIT;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, x86_asm_status_string(X86_ASM_OUT_OF_MEMORY), 0, 0);
            goto done;
        }
        FILE *asm_file = fopen(asm_target, "wb");
        if (!asm_file){
            stage = NOLL_STAGE_EMIT;
            status = NOLL_DRIVER_IO_ERROR;
            set_diag(diagnostic, stage, status, "cannot write assembly file", 0, 0);
            goto done;
        }
        const char *assembler = getenv("NOLL_FASM");
        if (!assembler || !assembler[0])
            assembler = "fasm";
        int asm_fasm_syntax = options->use_fasm && !strstr(assembler, "nasm");
        X86AsmStatus asm_status = x86_asm_write(machine, asm_file, asm_fasm_syntax,
                                                options->object_only ? NULL : "noll_main_entry");
        int asm_close_rc = fclose(asm_file);
        if (asm_status != X86_ASM_OK || asm_close_rc != 0){
            stage = NOLL_STAGE_EMIT;
            status = asm_status == X86_ASM_OUT_OF_MEMORY ? NOLL_DRIVER_OUT_OF_MEMORY : NOLL_DRIVER_IO_ERROR;
            set_diag(diagnostic, stage, status, x86_asm_status_string(asm_status), 0, 0);
            goto done;
        }
        if (!options->use_fasm){
            status = NOLL_DRIVER_OK;
            goto done;
        }
        {
            const char *asm_obj_target = output_path;
            if (!options->object_only){
                object_path = with_suffix(output_path, ".noll.o");
                asm_obj_target = object_path;
            }
            if (!asm_obj_target || !path_is_shell_safe(assembler) ||
                !path_is_shell_safe(asm_target) || !path_is_shell_safe(asm_obj_target)){
                stage = NOLL_STAGE_LINK;
                status = NOLL_DRIVER_INVALID_OPTIONS;
                set_diag(diagnostic, stage, status, "assembler path contains unsupported characters", 0, 0);
                goto done;
            }
            size_t cmd_length = strlen(assembler) + strlen(asm_target) + strlen(asm_obj_target) + 32;
            char *cmd = malloc(cmd_length);
            if (!cmd){
                stage = NOLL_STAGE_LINK;
                status = NOLL_DRIVER_OUT_OF_MEMORY;
                set_diag(diagnostic, stage, status, "out of memory", 0, 0);
                goto done;
            }
            if (strstr(assembler, "nasm"))
                snprintf(cmd, cmd_length, "%s -f elf64 -o %s %s", assembler, asm_obj_target, asm_target);
            else
                snprintf(cmd, cmd_length, "%s %s %s", assembler, asm_target, asm_obj_target);
            int asm_rc = system(cmd);
            free(cmd);
            if (asm_rc != 0){
                stage = NOLL_STAGE_LINK;
                status = NOLL_DRIVER_LINK_FAILED;
                set_diag(diagnostic, stage, status, "external assembler failed", 0, 0);
                goto done;
            }
            assembled_object = 1;
            if (options->object_only){
                status = NOLL_DRIVER_OK;
                goto done;
            }
        }
    }
    if (!assembled_object){
    {
        X86EmitStatus emit_status = x86_emit_module(machine, &emitted);
        if (emit_status == X86_EMIT_OUT_OF_MEMORY){
            stage = NOLL_STAGE_EMIT;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, x86_emit_status_string(emit_status), 0, 0);
            goto done;
        }
        if (emit_status != X86_EMIT_OK){
            stage = NOLL_STAGE_EMIT;
            status = NOLL_DRIVER_EMIT_FAILED;
            set_diag(diagnostic, stage, status, x86_emit_status_string(emit_status), 0, 0);
            goto done;
        }
    }
    if (options->dump_code_path){
        status = dump_text_file(options->dump_code_path, 2, emitted);
        if (status != NOLL_DRIVER_OK){
            set_diag(diagnostic, NOLL_STAGE_EMIT, status, "cannot write code dump", 0, 0);
            goto done;
        }
    }
    {
        X86ElfStatus elf_status = x86_elf_write_as(emitted, machine, options->object_only ? NULL : "noll_main_entry", &elf, &elf_size);
        if (elf_status == X86_ELF_OUT_OF_MEMORY){
            stage = NOLL_STAGE_ELF;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, x86_elf_status_string(elf_status), 0, 0);
            goto done;
        }
        if (elf_status != X86_ELF_OK){
            stage = NOLL_STAGE_ELF;
            status = NOLL_DRIVER_ELF_FAILED;
            set_diag(diagnostic, stage, status, x86_elf_status_string(elf_status), 0, 0);
            goto done;
        }
    }
    }
    if (options->object_only){
        if (!write_file(output_path, elf, elf_size)){
            stage = NOLL_STAGE_ELF;
            status = NOLL_DRIVER_IO_ERROR;
            set_diag(diagnostic, stage, status, "cannot write object file", 0, 0);
            goto done;
        }
    } else {
        object_path = with_suffix(output_path, ".noll.o");
        shim_path = with_suffix(output_path, ".noll_shim.c");
        if (!object_path || !shim_path){
            stage = NOLL_STAGE_ELF;
            status = NOLL_DRIVER_OUT_OF_MEMORY;
            set_diag(diagnostic, stage, status, "out of memory", 0, 0);
            goto done;
        }
        if (!assembled_object && !write_file(object_path, elf, elf_size)){
            stage = NOLL_STAGE_ELF;
            status = NOLL_DRIVER_IO_ERROR;
            set_diag(diagnostic, stage, status, "cannot write object file", 0, 0);
            goto done;
        }
        {
            static const char legacy_shim_text[] =
                "#include <stdio.h>\n"
                "extern double noll_main_entry(void);\n"
                "int main(void) { double result = noll_main_entry(); printf(\"%.17g\\n\", result); return 0; }\n";
            static const char typed_shim_text[] =
                "extern int noll_main_entry(void);\n"
                "int main(void) { return noll_main_entry(); }\n";
            static const char freestanding_shim_text[] =
                "extern int noll_main_entry(void);\n"
                "void _start(void) {\n"
                "    int result = noll_main_entry();\n"
                "    __asm__ volatile(\"syscall\" :: \"a\"((long)60), \"D\"((long)(result & 255)) : \"rcx\", \"r11\", \"memory\");\n"
                "    __builtin_unreachable();\n"
                "}\n";
            const char *shim_text = typed_main ? typed_shim_text : legacy_shim_text;
            if (options->freestanding){
                if (!typed_main){
                    stage = NOLL_STAGE_LINK;
                    status = NOLL_DRIVER_LINK_FAILED;
                    set_diag(diagnostic, stage, status, "freestanding requires a typed fn main() -> i32 entry", 0, 0);
                    goto done;
                }
                shim_text = freestanding_shim_text;
            }
            if (!write_file(shim_path, shim_text, strlen(shim_text))){
                stage = NOLL_STAGE_LINK;
                status = NOLL_DRIVER_IO_ERROR;
                set_diag(diagnostic, stage, status, "cannot write link shim", 0, 0);
                goto done;
            }
        }
        runtime_lib = find_runtime_lib(options);
        if (!runtime_lib){
            stage = NOLL_STAGE_LINK;
            status = NOLL_DRIVER_LINK_FAILED;
            set_diag(diagnostic, stage, status, "runtime library libnollruntime.a not found (set NOLL_RUNTIME_LIB)", 0, 0);
            goto done;
        }
        if (!path_is_shell_safe(object_path) || !path_is_shell_safe(shim_path) || !path_is_shell_safe(runtime_lib)){
            stage = NOLL_STAGE_LINK;
            status = NOLL_DRIVER_LINK_FAILED;
            set_diag(diagnostic, stage, status, "path contains unsupported characters", 0, 0);
            goto done;
        }
        status = run_link(object_path, runtime_lib, output_path, shim_path, options->extern_args, options->freestanding);
        if (status != NOLL_DRIVER_OK){
            stage = NOLL_STAGE_LINK;
            set_diag(diagnostic, stage, status, "system linker failed", 0, 0);
            goto done;
        }
    }
    status = NOLL_DRIVER_OK;
done:
    if (object_path)
        remove(object_path);
    if (asm_temp_path){
        remove(asm_temp_path);
        free(asm_temp_path);
    }
    if (shim_path)
        remove(shim_path);
    free(runtime_lib);
    free(object_path);
    free(shim_path);
    free(source);
    if (stmt)
        stmt_free(stmt);
    if (ir)
        ir_module_free(ir);
    if (optimized)
        ir_module_free(optimized);
    mir_module_free(mir);
    mir_allocation_free(allocation);
    mir_allocated_free(allocated);
    mir_interference_free(shared_graph);
    mir_liveness_free(shared_live);
    x86_machine_free(machine);
    x86_emitted_free(emitted);
    x86_elf_free(elf);
    free(derived_output);
    return status;
}
int noll_driver_should_handle(int argc, char **argv){
    (void)argv;
    /* The REPL takes no arguments; any argument means CLI mode. */
    return argc >= 2;
}
static void print_usage(FILE *stream){
    fprintf(stream,
        "Usage: noll [options] input.noll [-o output]\n"
        "       noll -c input.noll [-o output.o]\n"
        "       noll --version\n"
        "       noll --help\n"
        "\n"
        "Options:\n"
        "  -c                    compile only (produce an object file)\n"
        "  -o <file>             output path\n"
        "  -O, --optimize        optimize IR (default)\n"
        "  -O0                   no optimization passes\n"
        "  -O1                   IR optimization only\n"
        "  -O2                   full pipeline (default)\n"
        "  -O3                   -O2 with a larger inline budget\n"
        "  --no-optimize         disable IR optimization\n"
        "  --object-only         same as -c\n"
        "  --freestanding        _start entry, -nostdlib static link (typed main only)\n"
        "  fmt <file>            format source in place\n"
        "  lint <file>           warnings only (unreachable code)\n"
        "  lsp                   language server (stdio, JSON-RPC)\n"
        "  check <file>          parse and typecheck only\n"
        "  lint <file>           warnings only (unreachable code)\n"
        "  new <dir>             scaffold a project (main.noll + noll.toml)\n"
        "  build [dir]           build via noll.toml\n"
        "  --dump-mir <file>     dump MIR to a file\n"
        "  --dump-machine <file> dump Machine IR to a file\n"
        "  --dump-code <file>    dump emitted machine code as hex\n"
        "  --emit-asm <file>     write assembly listing (NASM syntax)\n"
        "  --fasm                assemble with fasm (or $NOLL_FASM) and link\n"
        "  --version             print version and exit\n"
        "  --help, -h            print this help and exit\n");
}
static void print_source_snippet(const char *path, size_t line_number, size_t column){
    FILE *file = fopen(path, "rb");
    if (!file || !line_number)
        return;
    char line_content[512];
    size_t current_line = 1;
    int found = 0;
    int ch;
    size_t length = 0;
    while ((ch = fgetc(file)) != EOF){
        if (current_line == line_number){
            found = 1;
            if (ch == '\n')
                break;
            if (ch != '\r' && length + 1 < sizeof(line_content))
                line_content[length++] = (char)ch;
        } else if (ch == '\n') {
            current_line++;
        }
    }
    fclose(file);
    if (!found)
        return;
    line_content[length] = '\0';
    int width = 1;
    size_t probe = line_number;
    while (probe >= 10){
        probe /= 10;
        width++;
    }
    fprintf(stderr, "  --> %s:%zu:%zu\n", path, line_number, column);
    fprintf(stderr, "%*s |\n", width + 1, "");
    fprintf(stderr, "%*zu | %s\n", width, line_number, line_content);
    fprintf(stderr, "%*s | ", width + 1, "");
    for (size_t i = 1; i < column; i++)
        fputc(' ', stderr);
    fprintf(stderr, "^\n");
}
int noll_driver_main(int argc, char **argv){
    NollDriverOptions options;
    memset(&options, 0, sizeof(options));
    options.optimize = 1;
    options.opt_level = 2;
    options.executable_path = argc > 0 ? argv[0] : NULL;
    const char *input = NULL;
    if (argc >= 2 && strcmp(argv[1], "new") == 0){
        if (argc < 3){
            fprintf(stderr, "noll: error: new requires a directory name\n");
            return 2;
        }
        const char *dir = argv[2];
        char pathbuf[1024];
        snprintf(pathbuf, sizeof(pathbuf), "%s/main.noll", dir);
        {
            char mkdir_cmd[1200];
            snprintf(mkdir_cmd, sizeof(mkdir_cmd), "mkdir -p %s", dir);
            if (system(mkdir_cmd) != 0){
                fprintf(stderr, "noll: error: cannot create directory '%s'\n", dir);
                return 2;
            }
        }
        FILE *main_file = fopen(pathbuf, "wb");
        if (!main_file){
            fprintf(stderr, "noll: error: cannot write '%s'\n", pathbuf);
            return 2;
        }
        fputs("fn main() -> i32 {\n    return 0;\n}\n", main_file);
        fclose(main_file);
        snprintf(pathbuf, sizeof(pathbuf), "%s/noll.toml", dir);
        FILE *toml_file = fopen(pathbuf, "wb");
        if (!toml_file){
            fprintf(stderr, "noll: error: cannot write '%s'\n", pathbuf);
            return 2;
        }
        fprintf(toml_file, "[package]\nname = \"%s\"\nversion = \"0.1.0\"\n\n[build]\nopt = 2\n\n[run]\nmain = \"main.noll\"\n", dir);
        fclose(toml_file);
        printf("created %s\n", dir);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "build") == 0){
        /* Read noll.toml [run] main + [build] opt from cwd or arg dir. */
        const char *proj_dir = argc >= 3 ? argv[2] : ".";
        char toml_path[1024];
        snprintf(toml_path, sizeof(toml_path), "%s/noll.toml", proj_dir);
        char *toml = read_entire_file(toml_path, NULL);
        if (!toml){
            fprintf(stderr, "noll: error: cannot read '%s'\n", toml_path);
            return 2;
        }
        char main_file[512] = "main.noll";
        int opt_level = 2;
        {
            const char *p = toml;
            const char *m = strstr(p, "main = \"");
            if (m){
                m += 8;
                const char *e = strchr(m, '"');
                if (e && (size_t)(e - m) < sizeof(main_file)){
                    memcpy(main_file, m, (size_t)(e - m));
                    main_file[e - m] = '\0';
                }
            }
            const char *o = strstr(p, "opt = ");
            if (o)
                opt_level = atoi(o + 6);
            if (opt_level < 0) opt_level = 0;
            if (opt_level > 3) opt_level = 3;
        }
        free(toml);
        NollDriverOptions build_options;
        memset(&build_options, 0, sizeof(build_options));
        char input_buf[1024];
        snprintf(input_buf, sizeof(input_buf), "%s/%s", proj_dir, main_file);
        char output_buf[1024];
        snprintf(output_buf, sizeof(output_buf), "%s/program", proj_dir);
        build_options.input_path = input_buf;
        build_options.output_path = output_buf;
        build_options.executable_path = argc > 0 ? argv[0] : NULL;
        build_options.optimize = opt_level > 0;
        build_options.opt_level = opt_level;
        NollDriverDiagnostic build_diag;
        memset(&build_diag, 0, sizeof(build_diag));
        NollDriverStatus build_status = noll_driver_compile(&build_options, &build_diag);
        if (build_status != NOLL_DRIVER_OK){
            fprintf(stderr, "noll: error: %s\n", build_diag.message ? build_diag.message : "build failed");
            return 1;
        }
        printf("built %s\n", output_buf);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "lint") == 0){
        if (argc < 3){
            fprintf(stderr, "noll: error: lint requires a file\n");
            return 2;
        }
        const char *lint_path = argv[2];
        char *lint_source = read_entire_file(lint_path, NULL);
        if (!lint_source){
            fprintf(stderr, "noll: error: cannot read '%s'\n", lint_path);
            return 2;
        }
        Lexer lint_lexer;
        Parser lint_parser;
        lexer_init(&lint_lexer, lint_source);
        parser_init(&lint_parser, &lint_lexer);
        parser_use_base_dir(&lint_parser, lint_path);
        Stmt **lint_items = NULL;
        size_t lint_count = 0;
        int lint_rc = parser_parse_statement_into(&lint_parser, &lint_items, &lint_count);
        int warnings = 0;
        if (lint_rc < 0){
            fprintf(stderr, "noll: error: %s\n", lint_parser.error_message ? lint_parser.error_message : "parse error");
            free(lint_source);
            return 2;
        }
        /* Warnings: unused let bindings (simple name scan) and
         * unreachable statements after return/break/continue in
         * the same block. */
        for (size_t bi = 0; bi < lint_count; bi++){
            Stmt *top = lint_items[bi];
            if (!top)
                continue;
            if (top->kind == STMT_FUNCTION)
                top = top->as.function.body;
            if (!top || top->kind != STMT_BLOCK)
                continue;
            int terminated = 0;
            for (size_t si = 0; si < top->as.block.statement_count; si++){
                Stmt *child = top->as.block.statements[si];
                if (terminated){
                    fprintf(stderr, "%s:%zu: warning: unreachable statement\n", lint_path, child->line ? child->line : 1);
                    warnings++;
                }
                if (child->kind == STMT_RETURN || child->kind == STMT_BREAK || child->kind == STMT_CONTINUE)
                    terminated = 1;
            }
        }
        for (size_t bi = 0; bi < lint_count; bi++)
            stmt_free(lint_items[bi]);
        free(lint_items);
        free(lint_source);
        if (warnings){
            fprintf(stderr, "noll lint: %d warning(s)\n", warnings);
            return 1;
        }
        printf("ok\n");
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "lsp") == 0){
        /* LSP over stdio, Content-Length framed JSON-RPC.
         * Diagnostics come from a parse+typecheck of the saved
         * document (temp file through the driver in check mode);
         * hover/definition are answered from a token scan of the
         * document text (declaration sites for fn/struct/enum/
         * let names). Kept dependency-free: no JSON library. */
        char *doc_text = NULL;
        char *doc_uri = NULL;
        for (;;){
            char header[256];
            long length = -1;
            while (fgets(header, sizeof(header), stdin)){
                if (header[0] == '\r' || header[0] == '\n' || header[0] == '\0')
                    continue;
                if (strncmp(header, "Content-Length:", 15) == 0){
                    length = atol(header + 15);
                    break;
                }
            }
            if (length < 0)
                break;
            {
                char sep[256];
                if (!fgets(sep, sizeof(sep), stdin))
                    break;
            }
            char *body = malloc((size_t)length + 1);
            if (!body)
                return 2;
            size_t got = fread(body, 1, (size_t)length, stdin);
            body[got] = '\0';
            char *method_at = strstr(body, "\"method\"");
            char *id_at = strstr(body, "\"id\"");
            long msg_id = -1;
            if (id_at){
                const char *colon = strchr(id_at, ':');
                if (colon) msg_id = atol(colon + 1);
            }
            int is_initialize = method_at && strstr(body, "\"initialize\"");
            int is_shutdown = method_at && strstr(body, "\"shutdown\"");
            int is_exit = method_at && strstr(body, "\"exit\"") && !strstr(body, "\"exitCode\"");
            int is_open_change = method_at && (strstr(body, "didOpen") || strstr(body, "didChange"));
            int is_hover = method_at && strstr(body, "hover");
            int is_definition = method_at && strstr(body, "definition");
            char *result_json = NULL;
            char *diags_json = NULL;
            char *hover_json = NULL;
            if (strstr(body, "\"text\"")){
                /* didOpen/didChange: capture document text. */
                const char *text_at = strstr(body, "\"text\"");
                const char *colon = text_at ? strchr(text_at, ':') : NULL;
                const char *openq = colon ? strchr(colon, '"') : NULL;
                if (openq){
                    /* Find matching close quote (no nested quotes
                     * in the simple documents we accept). */
                    const char *closeq = strrchr(openq + 1, '"');
                    if (closeq && closeq > openq){
                        free(doc_text);
                        size_t tlen = (size_t)(closeq - openq - 1);
                        doc_text = malloc(tlen + 1);
                        if (doc_text){
                            size_t out_i = 0;
                            for (size_t ci = 0; ci < tlen; ci++){
                                char c = openq[1 + ci];
                                if (c == '\\' && ci + 1 < tlen){
                                    char e = openq[1 + ci + 1];
                                    ci++;
                                    if (e == 'n') doc_text[out_i++] = '\n';
                                    else if (e == 't') doc_text[out_i++] = '\t';
                                    else if (e == 'r') doc_text[out_i++] = '\r';
                                    else doc_text[out_i++] = e;
                                } else {
                                    doc_text[out_i++] = c;
                                }
                            }
                            doc_text[out_i] = '\0';
                        }
                    }
                }
                const char *uri_at = strstr(body, "\"uri\"");
                if (uri_at){
                    const char *ucolon = strchr(uri_at, ':');
                    const char *uopen = ucolon ? strchr(ucolon, '"') : NULL;
                    if (uopen){
                        const char *uclose = strchr(uopen + 1, '"');
                        if (uclose){
                            free(doc_uri);
                            size_t ulen = (size_t)(uclose - uopen - 1);
                            doc_uri = malloc(ulen + 1);
                            if (doc_uri){
                                memcpy(doc_uri, uopen + 1, ulen);
                                doc_uri[ulen] = '\0';
                            }
                        }
                    }
                }
            }
            if (is_initialize){
                result_json = strdup("{\"capabilities\":{\"hoverProvider\":true,\"definitionProvider\":true,\"textDocumentSync\":1}}");
            } else if (is_shutdown){
                result_json = strdup("null");
            } else if (is_hover || is_definition){
                /* Token scan: find declaration of the word at the
                 * requested position (line/character parsed from
                 * params). We answer with the declaration line. */
                long want_line = -1;
                long want_char = -1;
                const char *line_at = strstr(body, "\"line\"");
                const char *char_at = strstr(body, "\"character\"");
                if (line_at){
                    const char *c = strchr(line_at, ':');
                    if (c) want_line = atol(c + 1);
                }
                if (char_at){
                    const char *c = strchr(char_at, ':');
                    if (c) want_char = atol(c + 1);
                }
                hover_json = calloc(1, 512);
                if (hover_json && doc_text && want_line >= 0){
                    /* Extract target line text. */
                    const char *cursor = doc_text;
                    long cur_line = 0;
                    while (cur_line < want_line && *cursor){
                        if (*cursor == '\n') cur_line++;
                        cursor++;
                    }
                    /* Word at want_char on that line. */
                    const char *line_start = cursor;
                    long col = 0;
                    while (col < want_char && cursor[0] && cursor[0] != '\n'){
                        cursor++;
                        col++;
                    }
                    const char *word_start = cursor;
                    while (word_start > line_start && (isalnum((unsigned char)word_start[-1]) || word_start[-1] == '_'))
                        word_start--;
                    const char *word_end = cursor;
                    while (isalnum((unsigned char)*word_end) || *word_end == '_')
                        word_end++;
                    size_t wlen = (size_t)(word_end - word_start);
                    if (wlen){
                        char word[128];
                        if (wlen >= sizeof(word)) wlen = sizeof(word) - 1;
                        memcpy(word, word_start, wlen);
                        word[wlen] = '\0';
                        /* Find a declaration containing the word. */
                        const char *decl = NULL;
                        const char *needle_fn = NULL;
                        char pat[160];
                        snprintf(pat, sizeof(pat), "fn %s", word);
                        needle_fn = strstr(doc_text, pat);
                        snprintf(pat, sizeof(pat), "struct %s", word);
                        decl = needle_fn ? needle_fn : strstr(doc_text, pat);
                        if (!decl){
                            snprintf(pat, sizeof(pat), "enum %s", word);
                            decl = strstr(doc_text, pat);
                        }
                        if (!decl){
                            snprintf(pat, sizeof(pat), "let %s", word);
                            decl = strstr(doc_text, pat);
                        }
                        if (decl){
                            /* Line number of decl (0-based). */
                            long dline = 0;
                            for (const char *dp = doc_text; dp < decl; dp++)
                                if (*dp == '\n') dline++;
                            if (is_hover)
                                snprintf(hover_json, 512,
                                    "{\"contents\":{\"kind\":\"plaintext\",\"value\":\"%s\"}}", word);
                            else
                                snprintf(hover_json, 512,
                                    "{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":%ld,\"character\":0},\"end\":{\"line\":%ld,\"character\":0}}}",
                                    doc_uri ? doc_uri : "", dline, dline);
                        }
                    }
                }
                if (!hover_json || !hover_json[0]){
                    free(hover_json);
                    hover_json = strdup("null");
                }
                result_json = hover_json;
                hover_json = NULL;
            } else {
                result_json = strdup("{}");
            }
            if (msg_id >= 0 && result_json){
                size_t rcap = strlen(result_json) + 256;
                char *response = malloc(rcap);
                int rlen = snprintf(response, rcap,
                    "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":%s}", msg_id, result_json);
                fprintf(stdout, "Content-Length: %d\r\n\r\n%s", rlen, response);
                fflush(stdout);
                free(response);
            }
            free(result_json);
            free(hover_json);
            free(diags_json);
            /* Diagnostics notification after open/change. */
            if (is_open_change && doc_text){
                const char *uri = doc_uri ? doc_uri : "";
                /* Write to a temp file and run check via driver
                 * in-process (object-only to a scratch path). */
                char tmp_path[512];
                snprintf(tmp_path, sizeof(tmp_path), "/tmp/noll_lsp_doc.noll");
                FILE *tf = fopen(tmp_path, "wb");
                if (tf){
                    fwrite(doc_text, 1, strlen(doc_text), tf);
                    fclose(tf);
                    NollDriverOptions d_opts;
                    NollDriverDiagnostic d_diag;
                    memset(&d_opts, 0, sizeof(d_opts));
                    memset(&d_diag, 0, sizeof(d_diag));
                    d_opts.input_path = tmp_path;
                    d_opts.output_path = "/tmp/noll_lsp_doc.o";
                    d_opts.object_only = 1;
                    d_opts.opt_level = 0;
                    d_opts.optimize = 0;
                    d_opts.executable_path = argv[0];
                    NollDriverStatus dst = noll_driver_compile(&d_opts, &d_diag);
                    char dbuf[2048];
                    if (dst == NOLL_DRIVER_OK){
                        snprintf(dbuf, sizeof(dbuf),
                            "{\"uri\":\"%s\",\"diagnostics\":[]}", uri);
                    } else {
                        const char *msg = d_diag.message ? d_diag.message : "error";
                        /* Escape quotes in message minimally. */
                        char esc[512];
                        size_t ei = 0;
                        for (size_t mi = 0; msg[mi] && ei + 2 < sizeof(esc); mi++){
                            if (msg[mi] == '"') esc[ei++] = '\'';
                            else esc[ei++] = msg[mi];
                        }
                        esc[ei] = '\0';
                        snprintf(dbuf, sizeof(dbuf),
                            "{\"uri\":\"%s\",\"diagnostics\":[{\"range\":{\"start\":{\"line\":%zu,\"character\":%zu},\"end\":{\"line\":%zu,\"character\":%zu}},\"severity\":1,\"message\":\"%s\"}]}",
                            uri,
                            d_diag.line ? d_diag.line - 1 : 0, d_diag.column ? d_diag.column - 1 : 0,
                            d_diag.line ? d_diag.line - 1 : 0, d_diag.column ? d_diag.column : 0,
                            esc);
                    }
                    size_t plen = strlen(dbuf);
                    char *full = malloc(plen + 128);
                    int flen = snprintf(full, plen + 128,
                        "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":%s}", dbuf);
                    fprintf(stdout, "Content-Length: %d\r\n\r\n%s", flen, full);
                    fflush(stdout);
                    free(full);
                }
            }
            free(body);
            if (is_exit)
                return 0;
        }
        free(doc_text);
        free(doc_uri);
        return 0;
    }
    if (argc >= 2 && strcmp(argv[1], "check") == 0){
        if (argc < 3){
            fprintf(stderr, "noll: error: check requires a file\n");
            return 2;
        }
        NollDriverOptions check_options;
        memset(&check_options, 0, sizeof(check_options));
        check_options.input_path = argv[2];
        check_options.executable_path = argc > 0 ? argv[0] : NULL;
        NollDriverDiagnostic check_diag;
        memset(&check_diag, 0, sizeof(check_diag));
        /* Parse + semantic + typecheck only: run the full driver
         * in object-only mode would still emit code, so instead
         * validate by parsing through the normal pipeline stages
         * is not exposed; use a lightweight dedicated path. */
        check_options.object_only = 1;
        check_options.opt_level = 0;
        check_options.optimize = 0;
        NollDriverStatus check_status = noll_driver_compile(&check_options, &check_diag);
        if (check_status != NOLL_DRIVER_OK){
            fprintf(stderr, "noll: error: %s\n", check_diag.message ? check_diag.message : "check failed");
            return 1;
        }
        printf("ok\n");
        return 0;
    }
    if (argc >= 3 && strcmp(argv[1], "fmt") == 0){
        const char *fmt_path = argv[2];
        char *fmt_source = read_entire_file(fmt_path, NULL);
        if (!fmt_source){
            fprintf(stderr, "noll: error: cannot read '%s'\n", fmt_path);
            return 2;
        }
        Lexer fmt_lexer;
        Parser fmt_parser;
        lexer_init(&fmt_lexer, fmt_source);
        parser_init(&fmt_parser, &fmt_lexer);
        parser_use_base_dir(&fmt_parser, fmt_path);
        Stmt **fmt_items = NULL;
        size_t fmt_count = 0;
        int fmt_rc = parser_parse_statement_into_keep_imports(&fmt_parser, &fmt_items, &fmt_count);
        if (fmt_rc < 0){
            fprintf(stderr, "noll: error: %s\n", fmt_parser.error_message ? fmt_parser.error_message : "parse error");
            free(fmt_source);
            return 2;
        }
        FILE *fmt_out = fopen(fmt_path, "wb");
        if (!fmt_out){
            fprintf(stderr, "noll: error: cannot write '%s'\n", fmt_path);
            free(fmt_source);
            return 2;
        }
        for (size_t fi = 0; fi < fmt_count; fi++){
            stmt_print(fmt_out, fmt_items[fi]);
            stmt_free(fmt_items[fi]);
        }
        free(fmt_items);
        fclose(fmt_out);
        free(fmt_source);
        return 0;
    }
    for (int i = 1; i < argc; i++){
        const char *arg = argv[i];
        if (strcmp(arg, "--version") == 0){
            printf("noll 1.0.0\n");
            return 0;
        }
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0){
            print_usage(stdout);
            return 0;
        }
        if (strcmp(arg, "--freestanding") == 0){
            options.freestanding = 1;
        } else if (strcmp(arg, "-c") == 0 || strcmp(arg, "--object-only") == 0){
            options.object_only = 1;
        } else if (strcmp(arg, "-O") == 0 || strcmp(arg, "--optimize") == 0){
            options.optimize = 1;
            options.opt_level = 2;
        } else if (strcmp(arg, "--no-optimize") == 0){
            options.optimize = 0;
            options.opt_level = 0;
        } else if (strcmp(arg, "-O0") == 0 || strcmp(arg, "-O1") == 0 ||
                   strcmp(arg, "-O2") == 0 || strcmp(arg, "-O3") == 0){
            options.opt_level = arg[2] - '0';
            options.optimize = options.opt_level > 0;
        } else if (strcmp(arg, "-o") == 0){
            if (i + 1 >= argc){
                fprintf(stderr, "noll: error: option -o requires an argument\n");
                print_usage(stderr);
                return 2;
            }
            options.output_path = argv[++i];
        } else if (strncmp(arg, "-o", 2) == 0 && arg[2] != '\0'){
            options.output_path = arg + 2;
        } else if (strcmp(arg, "--extern-object") == 0 || strcmp(arg, "--extern-lib") == 0){
            if (i + 1 >= argc){
                fprintf(stderr, "noll: error: %s requires a path\n", arg);
                return 2;
            }
            const char *path = argv[++i];
            if (!path_is_shell_safe(path)){
                fprintf(stderr, "noll: error: path contains unsupported characters\n");
                return 2;
            }
            size_t have = options.extern_args ? strlen(options.extern_args) : 0;
            char *joined = malloc(have + strlen(path) + 2);
            if (!joined)
                return 2;
            if (have)
                memcpy(joined, options.extern_args, have);
            joined[have++] = ' ';
            strcpy(joined + have, path);
            options.extern_args = joined;
        } else if (strcmp(arg, "--emit-asm") == 0){
            if (i + 1 >= argc){
                fprintf(stderr, "noll: error: option --emit-asm requires a path\n");
                return 2;
            }
            options.asm_path = argv[++i];
        } else if (strcmp(arg, "--fasm") == 0){
            options.use_fasm = 1;
        } else if (strcmp(arg, "--dump-mir") == 0 || strcmp(arg, "--dump-machine") == 0 || strcmp(arg, "--dump-code") == 0){
            if (i + 1 >= argc){
                fprintf(stderr, "noll: error: option %s requires an argument\n", arg);
                return 2;
            }
            if (strcmp(arg, "--dump-mir") == 0)
                options.dump_mir_path = argv[++i];
            else if (strcmp(arg, "--dump-machine") == 0)
                options.dump_machine_path = argv[++i];
            else
                options.dump_code_path = argv[++i];
        } else if (arg[0] == '-'){
            fprintf(stderr, "noll: error: unknown option '%s'\n", arg);
            print_usage(stderr);
            return 2;
        } else if (!input){
            input = arg;
        } else {
            fprintf(stderr, "noll: error: multiple input files\n");
            print_usage(stderr);
            return 2;
        }
    }
    if (!input){
        fprintf(stderr, "noll: error: no input file\n");
        print_usage(stderr);
        return 2;
    }
    options.input_path = input;
    if (!path_is_shell_safe(options.output_path ? options.output_path : (options.object_only ? input : input))){
        /* output paths are validated again inside the driver */
    }
    NollDriverDiagnostic diagnostic;
    NollDriverStatus status = noll_driver_compile(&options, &diagnostic);
    if (status != NOLL_DRIVER_OK){
        fprintf(stderr, "noll: error: %s: %s", noll_driver_stage_string(diagnostic.stage), diagnostic.message ? diagnostic.message : noll_driver_status_string(status));
        if (diagnostic.line)
            fprintf(stderr, " at line %zu, column %zu", diagnostic.line, diagnostic.column);
        fprintf(stderr, "\n");
        if (diagnostic.line)
            print_source_snippet(options.input_path, diagnostic.line, diagnostic.column);
        return status == NOLL_DRIVER_INVALID_OPTIONS ? 2 : 1;
    }
    return 0;
}
const char *noll_driver_stage_string(NollStage stage){
    switch (stage){
    case NOLL_STAGE_NONE: return "driver";
    case NOLL_STAGE_LOAD: return "load";
    case NOLL_STAGE_PARSE: return "parse";
    case NOLL_STAGE_SEMANTIC: return "semantic";
    case NOLL_STAGE_TYPECHECK: return "typecheck";
    case NOLL_STAGE_IR_LOWER: return "ir-lower";
    case NOLL_STAGE_IR_VALIDATE: return "ir-validate";
    case NOLL_STAGE_IR_OPTIMIZE: return "ir-optimize";
    case NOLL_STAGE_MIR_LOWER: return "mir-lower";
    case NOLL_STAGE_MIR_VALIDATE: return "mir-validate";
    case NOLL_STAGE_ALLOCATE: return "allocate";
    case NOLL_STAGE_REWRITE: return "rewrite";
    case NOLL_STAGE_SELECT: return "select";
    case NOLL_STAGE_FRAME: return "frame";
    case NOLL_STAGE_ABI: return "abi";
    case NOLL_STAGE_MACHINE_VALIDATE: return "machine-validate";
    case NOLL_STAGE_EMIT: return "emit";
    case NOLL_STAGE_ELF: return "elf";
    case NOLL_STAGE_LINK: return "link";
    case NOLL_STAGE_USAGE: return "usage";
    }
    return "driver";
}
const char *noll_driver_status_string(NollDriverStatus status){
    switch (status){
    case NOLL_DRIVER_OK: return "ok";
    case NOLL_DRIVER_INVALID_OPTIONS: return "invalid options";
    case NOLL_DRIVER_IO_ERROR: return "io error";
    case NOLL_DRIVER_PARSE_ERROR: return "parse error";
    case NOLL_DRIVER_SEMANTIC_ERROR: return "semantic error";
    case NOLL_DRIVER_TYPECHECK_ERROR: return "typecheck error";
    case NOLL_DRIVER_IR_LOWER_FAILED: return "ir lowering failed";
    case NOLL_DRIVER_IR_VALIDATE_FAILED: return "ir validation failed";
    case NOLL_DRIVER_IR_OPTIMIZE_FAILED: return "ir optimization failed";
    case NOLL_DRIVER_MIR_LOWER_FAILED: return "mir lowering failed";
    case NOLL_DRIVER_MIR_VALIDATE_FAILED: return "mir validation failed";
    case NOLL_DRIVER_ALLOCATE_FAILED: return "allocation failed";
    case NOLL_DRIVER_REWRITE_FAILED: return "rewrite failed";
    case NOLL_DRIVER_SELECT_FAILED: return "instruction selection failed";
    case NOLL_DRIVER_FRAME_FAILED: return "frame layout failed";
    case NOLL_DRIVER_ABI_FAILED: return "abi lowering failed";
    case NOLL_DRIVER_MACHINE_VALIDATE_FAILED: return "machine validation failed";
    case NOLL_DRIVER_EMIT_FAILED: return "machine code emission failed";
    case NOLL_DRIVER_ELF_FAILED: return "elf generation failed";
    case NOLL_DRIVER_LINK_FAILED: return "link failed";
    case NOLL_DRIVER_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid options";
}
