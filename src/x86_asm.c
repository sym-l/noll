/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x86_asm.h"

typedef struct {
    const X86MachineModule *module;
    FILE *out;
    int fasm;
    const char *entry_name;
    uint64_t *pool;
    size_t pool_count;
    size_t pool_capacity;
    char **externs;
    size_t extern_count;
    size_t extern_capacity;
    int entry_emitted;
} AsmCtx;

static char *xstrdup_local(const char *s){
    size_t n = strlen(s) + 1;
    char *copy = malloc(n);
    if (copy)
        memcpy(copy, s, n);
    return copy;
}
static int pool_index_for(AsmCtx *ctx, uint64_t bits){
    for (size_t i = 0; i < ctx->pool_count; i++)
        if (ctx->pool[i] == bits)
            return (int)i;
    if (ctx->pool_count == ctx->pool_capacity){
        size_t next = ctx->pool_capacity ? ctx->pool_capacity * 2 : 16;
        uint64_t *grown = realloc(ctx->pool, next * sizeof(*grown));
        if (!grown)
            return -1;
        ctx->pool = grown;
        ctx->pool_capacity = next;
    }
    ctx->pool[ctx->pool_count] = bits;
    return (int)ctx->pool_count++;
}
static int add_extern(AsmCtx *ctx, const char *name){
    if (!name || !name[0])
        return 1;
    for (size_t i = 0; i < ctx->extern_count; i++)
        if (strcmp(ctx->externs[i], name) == 0)
            return 1;
    if (ctx->extern_count == ctx->extern_capacity){
        size_t next = ctx->extern_capacity ? ctx->extern_capacity * 2 : 16;
        char **grown = realloc(ctx->externs, next * sizeof(*grown));
        if (!grown)
            return 0;
        ctx->externs = grown;
        ctx->extern_capacity = next;
    }
    ctx->externs[ctx->extern_count] = xstrdup_local(name);
    if (!ctx->externs[ctx->extern_count])
        return 0;
    ctx->extern_count++;
    return 1;
}
static const X86MachineFunction *find_by_id(const X86MachineModule *module, int id){
    for (size_t i = 0; i < module->function_count; i++)
        if (module->functions[i].id == id)
            return &module->functions[i];
    return NULL;
}
static int function_index_of(const X86MachineModule *module, int id){
    for (size_t i = 0; i < module->function_count; i++)
        if (module->functions[i].id == id)
            return (int)i;
    return -1;
}
/* Label for a function id: the entry alias for "main" when an
 * entry name was requested, else fn_<id>. */
static void function_label(const AsmCtx *ctx, int id, char *buffer, size_t size){
    const X86MachineFunction *function = find_by_id(ctx->module, id);
    if (ctx->entry_name && function && function->name && strcmp(function->name, "main") == 0)
        snprintf(buffer, size, "%s", ctx->entry_name);
    else
        snprintf(buffer, size, "fn_%d", id);
}
static int collect(AsmCtx *ctx){
    const X86MachineModule *module = ctx->module;
    for (size_t f = 0; f < module->function_count; f++){
        const X86MachineFunction *function = &module->functions[f];
        for (size_t b = 0; b < function->block_count; b++){
            for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                const X86Instruction *instruction = &function->blocks[b].instructions[i];
                if (instruction->op == X86_CALL && instruction->operand_count != 2 &&
                    instruction->function_id < 0 && instruction->symbol){
                    if (!add_extern(ctx, instruction->symbol))
                        return 0;
                }
                for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
                    const X86Operand *operand = &instruction->operands[o];
                    if (operand->kind == X86_OPERAND_IMMEDIATE && operand->width_bits == 128){
                        uint64_t bits;
                        memcpy(&bits, &operand->float_value, sizeof(bits));
                        if (pool_index_for(ctx, bits) < 0)
                            return 0;
                    } else if (operand->kind == X86_OPERAND_MEMORY && operand->symbol){
                        if (strcmp(operand->symbol, "__noll_sign_mask") == 0){
                            if (pool_index_for(ctx, 0x8000000000000000ULL) < 0)
                                return 0;
                        } else if (!operand->has_string && !operand->function_address){
                            if (!add_extern(ctx, operand->symbol))
                                return 0;
                        } else if (operand->function_address && operand->label_id < 0){
                            if (!add_extern(ctx, operand->symbol))
                                return 0;
                        }
                    }
                }
            }
        }
    }
    return 1;
}
static void print_signed_disp(FILE *out, int64_t disp, int first){
    if (disp > 0)
        fprintf(out, first ? "%lld" : "+%lld", (long long)disp);
    else if (disp < 0)
        fprintf(out, "%lld", (long long)disp);
}
static void print_operand(AsmCtx *ctx, const X86Instruction *instruction, size_t index, size_t fn_index){
    const X86Operand *operand = &instruction->operands[index];
    FILE *out = ctx->out;
    switch (operand->kind){
    case X86_OPERAND_REGISTER:
        fprintf(out, "%s", x86_register_name(operand->reg, operand->width_bits));
        break;
    case X86_OPERAND_IMMEDIATE:
        if (operand->width_bits == 128){
            uint64_t bits;
            memcpy(&bits, &operand->float_value, sizeof(bits));
            fprintf(out, "[rel LC%d]", pool_index_for(ctx, bits));
        } else {
            fprintf(out, "%lld", (long long)operand->immediate);
        }
        break;
    case X86_OPERAND_LABEL:
        fprintf(out, "L%zu_%d", fn_index, (int)operand->label_id);
        break;
    case X86_OPERAND_MEMORY: {
        int need_prefix = 0;
        if (instruction->op == X86_MOVSX || instruction->op == X86_MOVSXD || instruction->op == X86_MOVZX)
            need_prefix = 1;
        if (instruction->op != X86_LEA){
            for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
                if (o != index && instruction->operands[o].kind == X86_OPERAND_IMMEDIATE)
                    need_prefix = 1;
            }
        }
        if (need_prefix){
            const char *prefix = operand->width_bits == 8 ? "byte" :
                                 operand->width_bits == 16 ? "word" :
                                 operand->width_bits == 32 ? "dword" :
                                 operand->width_bits == 64 ? "qword" :
                                 ctx->fasm ? "xmmword" : "oword";
            fprintf(out, "%s ", prefix);
        }
        if (operand->has_string){
            fprintf(out, "[rel LS%d", operand->string_index);
            print_signed_disp(out, operand->displacement, 0);
            fprintf(out, "]");
        } else if (operand->function_address){
            char label[128];
            if (operand->label_id >= 0)
                function_label(ctx, operand->label_id, label, sizeof(label));
            else
                snprintf(label, sizeof(label), "%s", operand->symbol ? operand->symbol : "?");
            fprintf(out, "[rel %s", label);
            print_signed_disp(out, operand->displacement, 0);
            fprintf(out, "]");
        } else if (operand->symbol && strcmp(operand->symbol, "__noll_sign_mask") == 0){
            fprintf(out, "[rel LC%d]", pool_index_for(ctx, 0x8000000000000000ULL));
        } else if (operand->symbol){
            fprintf(out, "[rel %s", operand->symbol);
            print_signed_disp(out, operand->displacement, 0);
            fprintf(out, "]");
        } else {
            int first = 1;
            fprintf(out, "[");
            if (operand->base >= 0){
                fprintf(out, "%s", x86_register_name(operand->base, 64));
                first = 0;
            }
            if (operand->index >= 0){
                if (!first)
                    fprintf(out, "+");
                fprintf(out, "%s", x86_register_name(operand->index, 64));
                if (operand->scale != 1)
                    fprintf(out, "*%d", operand->scale);
                first = 0;
            }
            print_signed_disp(out, operand->displacement, first);
            fprintf(out, "]");
        }
        break;
    }
    }
}
static void print_instruction(AsmCtx *ctx, const X86Instruction *instruction, size_t fn_index){
    FILE *out = ctx->out;
    const char *mnemonic = x86_mnemonic_name(instruction->op);
    if (instruction->op == X86_CALL){
        if (instruction->operand_count == 2){
            X86Reg target = (instruction->function_id == -3 || instruction->function_id == -4)
                ? X86_R11 : instruction->operands[1].reg;
            fprintf(out, "    call %s\n", x86_register_name(target, 64));
            return;
        }
        if (instruction->function_id >= 0){
            char label[128];
            function_label(ctx, instruction->function_id, label, sizeof(label));
            fprintf(out, "    call %s\n", label);
        } else {
            if (!ctx->fasm && instruction->symbol)
                fprintf(out, "    call %s wrt ..plt\n", instruction->symbol);
            else
                fprintf(out, "    call %s\n", instruction->symbol ? instruction->symbol : "?");
        }
        return;
    }
    if (instruction->op == X86_MOVZX && instruction->operand_count == 2 &&
        instruction->operands[0].width_bits == 64 && instruction->operands[1].width_bits == 32){
        /* No movzx r64, r/m32 encoding exists; the ELF emitter
         * encodes this as a 32-bit mov (which zero-extends). */
        fprintf(out, "    mov %s, ", x86_register_name(instruction->operands[0].reg, 32));
        print_operand(ctx, instruction, 1, fn_index);
        fprintf(out, "\n");
        return;
    }
    fprintf(out, "    %s", mnemonic);
    for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
        fprintf(out, o ? ", " : " ");
        print_operand(ctx, instruction, o, fn_index);
    }
    fprintf(out, "\n");
}
X86AsmStatus x86_asm_write(const X86MachineModule *module, FILE *out, int fasm_syntax, const char *entry_name){
    if (!module || !out)
        return X86_ASM_INVALID_MODULE;
    AsmCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.module = module;
    ctx.out = out;
    ctx.fasm = fasm_syntax;
    ctx.entry_name = entry_name;
    X86AsmStatus status = X86_ASM_OK;
    if (!collect(&ctx))
        status = X86_ASM_OUT_OF_MEMORY;
    /* Entry function (first named "main") gets the entry label. */
    int entry_index = -1;
    if (status == X86_ASM_OK && entry_name){
        for (size_t f = 0; f < module->function_count; f++){
            if (module->functions[f].name && strcmp(module->functions[f].name, "main") == 0){
                entry_index = (int)f;
                break;
            }
        }
    }
    if (ctx.fasm){
        fprintf(out, "format ELF64\n");
        if (entry_index >= 0)
            fprintf(out, "public %s\n", entry_name);
        for (size_t i = 0; i < ctx.extern_count; i++)
            fprintf(out, "extrn %s, weak\n", ctx.externs[i]);
        fprintf(out, "section '.text' executable\n");
    } else {
        fprintf(out, "; generated by noll x86_asm backend (NASM syntax)\n");
        fprintf(out, "section .text\n");
        if (entry_index >= 0)
            fprintf(out, "global %s\n", entry_name);
        for (size_t i = 0; i < ctx.extern_count; i++)
            fprintf(out, "extern %s\n", ctx.externs[i]);
    }
    for (size_t f = 0; f < module->function_count && status == X86_ASM_OK; f++){
        const X86MachineFunction *function = &module->functions[f];
        char label[128];
        if ((int)f == entry_index)
            snprintf(label, sizeof(label), "%s", entry_name);
        else
            snprintf(label, sizeof(label), "fn_%d", function->id);
        fprintf(out, "%s:\n", label);
        for (size_t b = 0; b < function->block_count; b++){
            fprintf(out, "L%zu_%zu:\n", f, b);
            for (size_t i = 0; i < function->blocks[b].instruction_count; i++)
                print_instruction(&ctx, &function->blocks[b].instructions[i], f);
        }
    }
    if (status == X86_ASM_OK && (module->string_count || ctx.pool_count)){
        fprintf(out, "%s\n", ctx.fasm ? "section '.rodata' readable" : "section .rodata");
        for (size_t i = 0; i < module->string_count; i++){
            size_t length = module->string_lengths[i];
            fprintf(out, "LS%zu: db ", i);
            for (size_t k = 0; k < length; k++)
                fprintf(out, "%s%u", k ? "," : "", (unsigned char)module->strings[i][k]);
            if (length)
                fprintf(out, ",0\n");
            else
                fprintf(out, "0\n");
        }
        for (size_t i = 0; i < ctx.pool_count; i++)
            fprintf(out, "LC%zu: dq 0x%llx\n", i, (unsigned long long)ctx.pool[i]);
    }
    if (!ctx.fasm)
        fprintf(out, "section .note.GNU-stack noalloc noexec nowrite progbits\n");
    else
        fprintf(out, "section '.note.GNU-stack' readable\n");
    if (ferror(out))
        status = X86_ASM_IO_ERROR;
    for (size_t i = 0; i < ctx.extern_count; i++)
        free(ctx.externs[i]);
    free(ctx.externs);
    free(ctx.pool);
    return status;
}
const char *x86_asm_status_string(X86AsmStatus status){
    switch (status){
    case X86_ASM_OK: return "ok";
    case X86_ASM_INVALID_MODULE: return "invalid module";
    case X86_ASM_OUT_OF_MEMORY: return "out of memory";
    case X86_ASM_IO_ERROR: return "io error";
    }
    return "invalid module";
}
