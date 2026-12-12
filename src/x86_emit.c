/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "x86_emit.h"
#include "x86_frame.h"
typedef struct {
    const X86MachineModule *module;
    X86EmittedModule *out;
    size_t *instr_sizes;
    size_t *instr_offsets;
    size_t *block_offsets;
    size_t *function_offsets;
    uint64_t *pool_bits;
    size_t *pool_offsets;
    size_t pool_count;
    size_t pool_end;
    size_t pool_base;
    size_t *string_offsets;
    size_t string_base;
    size_t pos;
    int count_only;
    X86EmitStatus status;
} EmitCtx;
static char *copy_string(const char *text){
    if (!text)
        return NULL;
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, text, length + 1);
    return copy;
}
static int reg_encoding(X86Reg reg){
    const X86RegisterInfo *info = x86_register_info(reg);
    return info ? info->encoding : -1;
}
static X86EmitStatus emit_byte(EmitCtx *ctx, uint8_t byte){
    if (ctx->status != X86_EMIT_OK)
        return ctx->status;
    if (ctx->count_only){
        if (ctx->pos == SIZE_MAX)
            ctx->status = X86_EMIT_OVERFLOW;
        else
            ctx->pos++;
        return ctx->status;
    }
    if (ctx->pos == ctx->out->length){
        if (ctx->out->length == ctx->out->capacity){
            size_t next_capacity = ctx->out->capacity ? ctx->out->capacity * 2 : 256;
            if (next_capacity < ctx->out->capacity || next_capacity > SIZE_MAX / sizeof(uint8_t)){
                ctx->status = X86_EMIT_OVERFLOW;
                return ctx->status;
            }
            uint8_t *next = realloc(ctx->out->data, next_capacity);
            if (!next){
                ctx->status = X86_EMIT_OUT_OF_MEMORY;
                return ctx->status;
            }
            ctx->out->data = next;
            ctx->out->capacity = next_capacity;
        }
        ctx->out->data[ctx->pos] = byte;
        ctx->out->length++;
    }
    ctx->pos++;
    return ctx->status;
}
static X86EmitStatus emit_bytes(EmitCtx *ctx, const uint8_t *bytes, size_t count){
    for (size_t i = 0; i < count; i++){
        X86EmitStatus status = emit_byte(ctx, bytes[i]);
        if (status != X86_EMIT_OK)
            return status;
    }
    return X86_EMIT_OK;
}
static X86EmitStatus emit_u32(EmitCtx *ctx, uint32_t value){
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    return emit_bytes(ctx, bytes, sizeof(bytes));
}
static X86EmitStatus emit_u64(EmitCtx *ctx, uint64_t value){
    uint8_t bytes[8];
    for (int i = 0; i < 8; i++)
        bytes[i] = (uint8_t)(value >> (8 * i));
    return emit_bytes(ctx, bytes, sizeof(bytes));
}
static X86EmitStatus emit_rex(EmitCtx *ctx, int w, X86Reg reg_field, const X86Operand *rm, int force){
    int r = reg_field >= 0 && reg_encoding(reg_field) >= 8;
    int x = 0;
    int b = 0;
    if (rm){
        if (rm->kind == X86_OPERAND_REGISTER && reg_encoding(rm->reg) >= 8)
            b = 1;
        if (rm->kind == X86_OPERAND_MEMORY){
            if (reg_encoding(rm->base) >= 8)
                b = 1;
            if (rm->index >= 0 && reg_encoding(rm->index) >= 8)
                x = 1;
        }
    }
    if (!w && !r && !x && !b && !force)
        return X86_EMIT_OK;
    uint8_t rex = 0x40 | (w ? 8 : 0) | (r ? 4 : 0) | (x ? 2 : 0) | (b ? 1 : 0);
    return emit_byte(ctx, rex);
}
static X86EmitStatus emit_modrm(EmitCtx *ctx, int mod, int reg, int rm){
    return emit_byte(ctx, (uint8_t)((mod << 6) | ((reg & 7) << 3) | (rm & 7)));
}
static X86EmitStatus emit_rm(EmitCtx *ctx, int reg_field, const X86Operand *operand, int32_t rip_disp, int is_rip){
    if (operand->kind == X86_OPERAND_REGISTER){
        int enc = reg_encoding(operand->reg);
        if (enc < 0)
            return X86_EMIT_INVALID_OPERAND;
        return emit_modrm(ctx, 3, reg_encoding(reg_field), enc);
    }
    if (operand->kind != X86_OPERAND_MEMORY)
        return X86_EMIT_INVALID_OPERAND;
    if (is_rip){
        X86EmitStatus status = emit_modrm(ctx, 0, reg_encoding(reg_field), 5);
        if (status == X86_EMIT_OK)
            status = emit_u32(ctx, (uint32_t)rip_disp);
        return status;
    }
    int base_enc = reg_encoding(operand->base);
    if (base_enc < 0){
        return X86_EMIT_INVALID_OPERAND;
    }
    int has_index = operand->index >= 0;
    int need_sib = has_index || (base_enc & 7) == 4;
    int64_t disp = operand->displacement;
    int mod;
    int disp_bytes;
    if (disp == 0 && (base_enc & 7) != 5 && !need_sib){
        mod = 0;
        disp_bytes = 0;
    } else if (disp >= -128 && disp <= 127){
        mod = 1;
        disp_bytes = 1;
    } else {
        if (disp < INT32_MIN || disp > INT32_MAX)
            return X86_EMIT_OVERFLOW;
        mod = 2;
        disp_bytes = 4;
    }
    int rm_field = need_sib ? 4 : base_enc;
    X86EmitStatus status = emit_modrm(ctx, mod, reg_encoding(reg_field), rm_field);
    if (status != X86_EMIT_OK)
        return status;
    if (need_sib){
        int scale_bits = operand->scale == 1 ? 0 : operand->scale == 2 ? 1 : operand->scale == 4 ? 2 : operand->scale == 8 ? 3 : -1;
        if (scale_bits < 0){
            return X86_EMIT_INVALID_OPERAND;
        }
        int index_enc = has_index ? reg_encoding(operand->index) : 4;
        if (index_enc < 0)
            return X86_EMIT_INVALID_OPERAND;
        status = emit_byte(ctx, (uint8_t)((scale_bits << 6) | ((index_enc & 7) << 3) | (base_enc & 7)));
        if (status != X86_EMIT_OK)
            return status;
    }
    if (disp_bytes == 1){
        status = emit_byte(ctx, (uint8_t)(int8_t)disp);
    } else if (disp_bytes == 4){
        status = emit_u32(ctx, (uint32_t)(int32_t)disp);
    }
    return status;
}
static int fits_i8(int64_t value){
    return value >= -128 && value <= 127;
}
static int fits_i32(int64_t value){
    return value >= INT32_MIN && value <= INT32_MAX;
}
static X86EmitStatus record_reloc(EmitCtx *ctx, int type, size_t offset, int function_id, const char *symbol, size_t constant_index){
    if (ctx->count_only)
        return X86_EMIT_OK;
    X86EmittedModule *out = ctx->out;
    X86Relocation *next = realloc(out->relocations, (out->relocation_count + 1) * sizeof(*next));
    if (!next)
        return X86_EMIT_OUT_OF_MEMORY;
    out->relocations = next;
    X86Relocation *reloc = &out->relocations[out->relocation_count];
    memset(reloc, 0, sizeof(*reloc));
    reloc->type = type;
    reloc->offset = offset;
    reloc->function_id = function_id;
    reloc->symbol = copy_string(symbol);
    reloc->constant_index = constant_index;
    if (symbol && !reloc->symbol)
        return X86_EMIT_OUT_OF_MEMORY;
    out->relocation_count++;
    return X86_EMIT_OK;
}
static int pool_index_for_bits(const EmitCtx *ctx, uint64_t bits){
    for (size_t i = 0; i < ctx->pool_count; i++){
        if (ctx->pool_bits[i] == bits)
            return (int)i;
    }
    return -1;
}
static X86EmitStatus encode_instruction(EmitCtx *ctx, const X86MachineFunction *function, size_t block_index, size_t block_base, const X86Instruction *instruction, size_t global_index){
    (void)function;
    (void)block_index;
    const X86Operand *op0 = instruction->operand_count > 0 ? &instruction->operands[0] : NULL;
    const X86Operand *op1 = instruction->operand_count > 1 ? &instruction->operands[1] : NULL;
    size_t instr_offset = ctx->instr_offsets[global_index];
    size_t instr_size = ctx->instr_sizes[global_index];
    switch (instruction->op){
    case X86_MOV: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        if (op1->kind == X86_OPERAND_IMMEDIATE){
            if (op0->kind != X86_OPERAND_REGISTER)
                return X86_EMIT_INVALID_OPERAND;
            int enc = reg_encoding(op0->reg);
            if (enc < 0)
                return X86_EMIT_INVALID_OPERAND;
            if (op0->width_bits == 64 && !fits_i32(op1->immediate)){
                X86EmitStatus status = emit_rex(ctx, 1, (X86Reg)-1, op0, 0);
                if (status == X86_EMIT_OK)
                    status = emit_byte(ctx, (uint8_t)(0xB8 + (enc & 7)));
                if (status == X86_EMIT_OK)
                    status = emit_u64(ctx, (uint64_t)op1->immediate);
                return status;
            }
            if (op0->width_bits == 64 && fits_i32(op1->immediate)){
                X86EmitStatus status = emit_rex(ctx, 1, (X86Reg)-1, op0, 0);
                uint8_t prefix[2] = {0xC7, (uint8_t)(0xC0 | (enc & 7))};
                if (status == X86_EMIT_OK)
                    status = emit_bytes(ctx, prefix, sizeof(prefix));
                if (status == X86_EMIT_OK)
                    status = emit_u32(ctx, (uint32_t)(int32_t)op1->immediate);
                return status;
            }
            X86EmitStatus status = emit_rex(ctx, 0, (X86Reg)-1, op0, op0->reg >= X86_R8);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, (uint8_t)(0xB8 + (enc & 7)));
            if (status == X86_EMIT_OK)
                status = emit_u32(ctx, (uint32_t)(int32_t)op1->immediate);
            return status;
        }
        if (op0->kind == X86_OPERAND_REGISTER && op1->kind == X86_OPERAND_REGISTER){
            X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op1->reg, op0, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, 0x89);
            if (status == X86_EMIT_OK)
                status = emit_rm(ctx, op1->reg, op0, 0, 0);
            return status;
        }
        if (op0->kind == X86_OPERAND_REGISTER){
            X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op0->reg, op1, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, 0x8B);
            if (status == X86_EMIT_OK)
                status = emit_rm(ctx, op0->reg, op1, 0, 0);
            return status;
        }
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op1->reg, op0, 0);
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, 0x89);
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op1->reg, op0, 0, 0);
        return status;
    }
    case X86_MOVSD: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        if (op1->kind == X86_OPERAND_IMMEDIATE){
            if (op0->kind != X86_OPERAND_REGISTER)
                return X86_EMIT_INVALID_OPERAND;
            uint64_t bits;
            memcpy(&bits, &op1->float_value, sizeof(bits));
            int pool_index = pool_index_for_bits(ctx, bits);
            if (pool_index < 0)
                return X86_EMIT_INVALID_OPERAND;
            X86EmitStatus status = emit_byte(ctx, 0xF2);
            if (status == X86_EMIT_OK)
                status = emit_rex(ctx, 0, op0->reg, NULL, 0);
            if (status == X86_EMIT_OK){
                uint8_t opcode[2] = {0x0F, 0x10};
                status = emit_bytes(ctx, opcode, sizeof(opcode));
            }
            if (status == X86_EMIT_OK)
                status = emit_modrm(ctx, 0, reg_encoding(op0->reg), 5);
            size_t disp_offset = ctx->pos;
            int32_t disp = (int32_t)((ctx->pool_base + ctx->pool_offsets[pool_index]) - (instr_offset + instr_size));
            if (status == X86_EMIT_OK)
                status = emit_u32(ctx, (uint32_t)disp);
            if (status == X86_EMIT_OK)
                status = record_reloc(ctx, X86_RELOC_CONST_PC32, disp_offset, -1, NULL, (size_t)pool_index);
            return status;
        }
        if (op0->kind == X86_OPERAND_REGISTER){
            X86EmitStatus status = emit_byte(ctx, 0xF2);
            if (status == X86_EMIT_OK)
                status = emit_rex(ctx, 0, op0->reg, op1, 0);
            if (status == X86_EMIT_OK){
                uint8_t opcode[2] = {0x0F, 0x10};
                status = emit_bytes(ctx, opcode, sizeof(opcode));
            }
            if (status == X86_EMIT_OK){
                if (op1->kind == X86_OPERAND_MEMORY && op1->symbol){
                    uint64_t bits = 0x8000000000000000ULL;
                    int pool_index = pool_index_for_bits(ctx, bits);
                    if (pool_index < 0)
                        return X86_EMIT_INVALID_OPERAND;
                    if (status == X86_EMIT_OK)
                        status = emit_modrm(ctx, 0, reg_encoding(op0->reg), 5);
                    size_t disp_offset = ctx->pos;
                    int32_t disp = (int32_t)((ctx->pool_base + ctx->pool_offsets[pool_index]) - (instr_offset + instr_size));
                    if (status == X86_EMIT_OK)
                        status = emit_u32(ctx, (uint32_t)disp);
                    if (status == X86_EMIT_OK)
                        status = record_reloc(ctx, X86_RELOC_CONST_PC32, disp_offset, -1, op1->symbol, (size_t)pool_index);
                    return status;
                }
            }
            if (status == X86_EMIT_OK)
                status = emit_rm(ctx, op0->reg, op1, 0, 0);
            return status;
        }
        {
            X86EmitStatus status = emit_byte(ctx, 0xF2);
            if (status == X86_EMIT_OK)
                status = emit_rex(ctx, 0, op1->reg, op0, 0);
            if (status == X86_EMIT_OK){
                uint8_t opcode[2] = {0x0F, 0x11};
                status = emit_bytes(ctx, opcode, sizeof(opcode));
            }
            if (status == X86_EMIT_OK)
                status = emit_rm(ctx, op1->reg, op0, 0, 0);
            return status;
        }
    }
    case X86_MOVD: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        int to_xmm = op0->reg >= X86_XMM0;
        uint8_t prefix = 0x66;
        X86EmitStatus status = emit_byte(ctx, prefix);
        if (status == X86_EMIT_OK)
            status = emit_rex(ctx, to_xmm ? op1->width_bits == 64 : op0->width_bits == 64, to_xmm ? op0->reg : op1->reg, to_xmm ? op1 : op0, 0);
        if (status == X86_EMIT_OK){
            uint8_t opcode[2] = {0x0F, (uint8_t)(to_xmm ? 0x6E : 0x7E)};
            status = emit_bytes(ctx, opcode, sizeof(opcode));
        }
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, to_xmm ? op0->reg : op1->reg, to_xmm ? op1 : op0, 0, 0);
        return status;
    }
    case X86_MOVZX: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        if (op1->width_bits == 32 && op0->width_bits == 64){
            X86EmitStatus status = emit_rex(ctx, 1, op1->reg, op0, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, 0x89);
            if (status == X86_EMIT_OK)
                status = emit_rm(ctx, op1->reg, op0, 0, 0);
            return status;
        }
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op0->reg, op1, 0);
        if (status == X86_EMIT_OK){
            uint8_t opcode[2] = {0x0F, (uint8_t)(op1->width_bits == 8 ? 0xB6 : 0xB7)};
            status = emit_bytes(ctx, opcode, sizeof(opcode));
        }
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op0->reg, op1, 0, 0);
        return status;
    }
    case X86_MOVSXD: {
        if (instruction->operand_count != 2 || op0->kind != X86_OPERAND_REGISTER ||
            op0->width_bits != 64 || op1->width_bits != 32)
            return X86_EMIT_INVALID_OPERAND;
        /* MOVSXD is REX.W 63 /r (no 0F escape). */
        X86EmitStatus status = emit_rex(ctx, 1, op0->reg, op1, 0);
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, 0x63);
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op0->reg, op1, 0, 0);
        return status;
    }
    case X86_MOVSX: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op0->reg, op1, 0);
        if (status == X86_EMIT_OK){
            uint8_t opcode[2] = {0x0F, (uint8_t)(op1->width_bits == 8 ? 0xBE : 0xBF)};
            status = emit_bytes(ctx, opcode, sizeof(opcode));
        }
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op0->reg, op1, 0, 0);
        return status;
    }
    case X86_LEA: {
        if (instruction->operand_count != 2 || op0->kind != X86_OPERAND_REGISTER || op1->kind != X86_OPERAND_MEMORY)
            return X86_EMIT_INVALID_OPERAND;
        if (op1->has_string){
            if (op1->string_index < 0 || (size_t)op1->string_index >= ctx->module->string_count)
                return X86_EMIT_INVALID_OPERAND;
            X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op0->reg, NULL, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, 0x8D);
            if (status == X86_EMIT_OK)
                status = emit_modrm(ctx, 0, reg_encoding(op0->reg), 5);
            size_t disp_offset = ctx->pos;
            int32_t disp = 0;
            if (!ctx->count_only)
                disp = (int32_t)((int64_t)(ctx->pool_base + ctx->string_base + ctx->string_offsets[op1->string_index]) - (int64_t)(instr_offset + instr_size));
            if (status == X86_EMIT_OK)
                status = emit_u32(ctx, (uint32_t)disp);
            if (status == X86_EMIT_OK)
                status = record_reloc(ctx, X86_RELOC_STR_PC32, disp_offset, -1, NULL, ctx->string_base + ctx->string_offsets[op1->string_index]);
            return status;
        }
        if (op1->function_address){
            X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op0->reg, NULL, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, 0x8D);
            if (status == X86_EMIT_OK)
                status = emit_modrm(ctx, 0, reg_encoding(op0->reg), 5);
            size_t disp_offset = ctx->pos;
            int32_t disp = 0;
            if (!ctx->count_only && op1->label_id >= 0){
                for (size_t f = 0; f < ctx->module->function_count; f++){
                    if (ctx->module->functions[f].id == op1->label_id){
                        disp = (int32_t)((int64_t)ctx->function_offsets[f] - (int64_t)(instr_offset + instr_size));
                        break;
                    }
                }
            }
            if (status == X86_EMIT_OK)
                status = emit_u32(ctx, (uint32_t)disp);
            if (status == X86_EMIT_OK)
                status = record_reloc(ctx, X86_RELOC_FUNC_PC32, disp_offset, op1->label_id, op1->label_id >= 0 ? NULL : op1->symbol, 0);
            return status;
        }
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op0->reg, op1, 0);
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, 0x8D);
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op0->reg, op1, 0, 0);
        return status;
    }
    case X86_XCHG: {
        if (instruction->operand_count != 2 || op0->kind != X86_OPERAND_REGISTER || op1->kind != X86_OPERAND_REGISTER)
            return X86_EMIT_INVALID_OPERAND;
        if (op0->reg >= X86_XMM0 || op1->reg >= X86_XMM0)
            return X86_EMIT_INVALID_OPERAND;
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op1->reg, op0, 0);
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, 0x87);
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op1->reg, op0, 0, 0);
        return status;
    }
    case X86_PUSH:
        if (instruction->operand_count != 1)
            return X86_EMIT_INVALID_INSTRUCTION;
        if (op0->kind == X86_OPERAND_REGISTER){
            if (op0->reg >= X86_XMM0)
                return X86_EMIT_INVALID_OPERAND;
            X86EmitStatus status = emit_rex(ctx, 0, (X86Reg)-1, op0, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, (uint8_t)(0x50 + (reg_encoding(op0->reg) & 7)));
            return status;
        }
        if (op0->kind == X86_OPERAND_IMMEDIATE){
            if (!fits_i32(op0->immediate))
                return X86_EMIT_OVERFLOW;
            X86EmitStatus status = emit_byte(ctx, 0x68);
            if (status == X86_EMIT_OK)
                status = emit_u32(ctx, (uint32_t)(int32_t)op0->immediate);
            return status;
        }
        return X86_EMIT_INVALID_OPERAND;
    case X86_POP:
        if (instruction->operand_count != 1 || op0->kind != X86_OPERAND_REGISTER || op0->reg >= X86_XMM0)
            return X86_EMIT_INVALID_OPERAND;
        {
            X86EmitStatus status = emit_rex(ctx, 0, (X86Reg)-1, op0, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, (uint8_t)(0x58 + (reg_encoding(op0->reg) & 7)));
            return status;
        }
    case X86_ADD:
    case X86_SUB:
    case X86_AND:
    case X86_OR:
    case X86_XOR:
    case X86_CMP: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        int digit = instruction->op == X86_ADD ? 0 : instruction->op == X86_SUB ? 5 : instruction->op == X86_AND ? 4 :
                     instruction->op == X86_OR ? 1 : instruction->op == X86_XOR ? 6 : 7;
        int w = op0->width_bits == 64;
        if (op1->kind == X86_OPERAND_IMMEDIATE){
            if (!fits_i32(op1->immediate))
                return X86_EMIT_OVERFLOW;
            X86EmitStatus status = emit_rex(ctx, w, (X86Reg)-1, op0, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, fits_i8(op1->immediate) ? 0x83 : 0x81);
            if (status == X86_EMIT_OK)
                status = emit_modrm(ctx, op0->kind == X86_OPERAND_REGISTER ? 3 : 0, digit, op0->kind == X86_OPERAND_REGISTER ? reg_encoding(op0->reg) : 0);
            if (op0->kind == X86_OPERAND_MEMORY){
                /* re-encode memory rm properly (modrm above was a placeholder for reg form) */
                return X86_EMIT_INVALID_OPERAND;
            }
            if (status == X86_EMIT_OK)
                status = fits_i8(op1->immediate) ? emit_byte(ctx, (uint8_t)(int8_t)op1->immediate) : emit_u32(ctx, (uint32_t)(int32_t)op1->immediate);
            return status;
        }
        uint8_t opcode;
        const X86Operand *rm_operand;
        X86Reg reg_field;
        if (op1->kind == X86_OPERAND_MEMORY){
            opcode = instruction->op == X86_ADD ? 0x03 : instruction->op == X86_SUB ? 0x2B : instruction->op == X86_AND ? 0x23 :
                     instruction->op == X86_OR ? 0x0B : instruction->op == X86_XOR ? 0x33 : 0x3B;
            rm_operand = op1;
            reg_field = op0->reg;
        } else {
            opcode = instruction->op == X86_ADD ? 0x01 : instruction->op == X86_SUB ? 0x29 : instruction->op == X86_AND ? 0x21 :
                     instruction->op == X86_OR ? 0x09 : instruction->op == X86_XOR ? 0x31 : 0x39;
            rm_operand = op0;
            reg_field = op1->reg;
        }
        X86EmitStatus status = emit_rex(ctx, w, reg_field, rm_operand, 0);
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, opcode);
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, reg_field, rm_operand, 0, 0);
        return status;
    }
    case X86_IMUL: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op0->reg, op1, 0);
        if (status == X86_EMIT_OK){
            uint8_t opcode[2] = {0x0F, 0xAF};
            status = emit_bytes(ctx, opcode, sizeof(opcode));
        }
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op0->reg, op1, 0, 0);
        return status;
    }
    case X86_MUL:
    case X86_IDIV:
    case X86_NEG:
    case X86_NOT: {
        if (instruction->operand_count != 1)
            return X86_EMIT_INVALID_INSTRUCTION;
        if (op0->kind == X86_OPERAND_IMMEDIATE || op0->kind == X86_OPERAND_LABEL)
            return X86_EMIT_INVALID_OPERAND;
        int digit = instruction->op == X86_MUL ? 4 : instruction->op == X86_IDIV ? 7 : instruction->op == X86_NEG ? 3 : 2;
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, (X86Reg)-1, op0, 0);
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, 0xF7);
        if (status == X86_EMIT_OK){
            if (op0->kind == X86_OPERAND_REGISTER)
                status = emit_modrm(ctx, 3, digit, reg_encoding(op0->reg));
            else {
                /* memory rm with /digit in reg field */
                status = emit_rex(ctx, 0, (X86Reg)-1, NULL, 0);
                /* encode via emit_rm with a fake reg encoding: reuse by temporary reg value digit<<3 is not a reg; handled below */
                status = X86_EMIT_INVALID_OPERAND;
            }
        }
        return status;
    }
    case X86_SHL:
    case X86_SHR:
    case X86_SAR: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        if (op0->kind == X86_OPERAND_IMMEDIATE || op0->kind == X86_OPERAND_LABEL ||
            op1->kind != X86_OPERAND_IMMEDIATE)
            return X86_EMIT_INVALID_OPERAND;
        int digit = instruction->op == X86_SHL ? 4 : instruction->op == X86_SHR ? 5 : 7;
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, (X86Reg)-1, op0, 0);
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, 0xC1);
        if (status == X86_EMIT_OK && op0->kind == X86_OPERAND_REGISTER)
            status = emit_modrm(ctx, 3, digit, reg_encoding(op0->reg));
        else if (status == X86_EMIT_OK)
            status = X86_EMIT_INVALID_OPERAND;
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, (uint8_t)(op1->immediate & 0xFF));
        return status;
    }
    case X86_CQO:
        return emit_bytes(ctx, (uint8_t[]){0x48, 0x99}, 2);
    case X86_TEST: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        X86EmitStatus status = emit_rex(ctx, op0->width_bits == 64, op1->reg, op0, 0);
        if (status == X86_EMIT_OK)
            status = emit_byte(ctx, 0x85);
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op1->reg, op0, 0, 0);
        return status;
    }
    case X86_UCOMISD:
    case X86_XORPS:
    case X86_XORPD:
    case X86_ANDPD:
    case X86_ORPD:
    case X86_ADDSD:
    case X86_SUBSD:
    case X86_MULSD:
    case X86_DIVSD: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        uint8_t legacy = 0;
        uint8_t opcode2 = 0;
        switch (instruction->op){
        case X86_UCOMISD: legacy = 0x66; opcode2 = 0x2E; break;
        case X86_XORPS: legacy = 0; opcode2 = 0x57; break;
        case X86_XORPD: legacy = 0x66; opcode2 = 0x57; break;
        case X86_ANDPD: legacy = 0x66; opcode2 = 0x54; break;
        case X86_ORPD: legacy = 0x66; opcode2 = 0x56; break;
        case X86_ADDSD: legacy = 0xF2; opcode2 = 0x58; break;
        case X86_SUBSD: legacy = 0xF2; opcode2 = 0x5C; break;
        case X86_MULSD: legacy = 0xF2; opcode2 = 0x59; break;
        default: legacy = 0xF2; opcode2 = 0x5E; break;
        }
        X86EmitStatus status = X86_EMIT_OK;
        if (legacy)
            status = emit_byte(ctx, legacy);
        if (status == X86_EMIT_OK)
            status = emit_rex(ctx, 0, op0->reg, op1, 0);
        if (status == X86_EMIT_OK){
            uint8_t opcode[2] = {0x0F, opcode2};
            status = emit_bytes(ctx, opcode, sizeof(opcode));
        }
        if (status == X86_EMIT_OK && op1->kind == X86_OPERAND_MEMORY && op1->symbol){
            if (strcmp(op1->symbol, "__noll_sign_mask") != 0)
                return X86_EMIT_INVALID_OPERAND;
            int pool_index = pool_index_for_bits(ctx, 0x8000000000000000ULL);
            if (pool_index < 0)
                return X86_EMIT_INVALID_OPERAND;
            status = emit_modrm(ctx, 0, reg_encoding(op0->reg), 5);
            size_t disp_offset = ctx->pos;
            int32_t disp = (int32_t)((ctx->pool_base + ctx->pool_offsets[pool_index]) - (instr_offset + instr_size));
            if (status == X86_EMIT_OK)
                status = emit_u32(ctx, (uint32_t)disp);
            if (status == X86_EMIT_OK)
                status = record_reloc(ctx, X86_RELOC_CONST_PC32, disp_offset, -1, op1->symbol, (size_t)pool_index);
            return status;
        }
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op0->reg, op1, 0, 0);
        return status;
    }
    case X86_CVTTSD2SI: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        X86EmitStatus status = emit_byte(ctx, 0xF2);
        if (status == X86_EMIT_OK)
            status = emit_rex(ctx, op0->width_bits == 64, op0->reg, op1, 0);
        if (status == X86_EMIT_OK){
            uint8_t opcode[2] = {0x0F, 0x2C};
            status = emit_bytes(ctx, opcode, sizeof(opcode));
        }
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op0->reg, op1, 0, 0);
        return status;
    }
    case X86_CVTSI2SD: {
        if (instruction->operand_count != 2)
            return X86_EMIT_INVALID_INSTRUCTION;
        X86EmitStatus status = emit_byte(ctx, 0xF2);
        if (status == X86_EMIT_OK)
            status = emit_rex(ctx, op1->width_bits == 64, op0->reg, op1, 0);
        if (status == X86_EMIT_OK){
            uint8_t opcode[2] = {0x0F, 0x2A};
            status = emit_bytes(ctx, opcode, sizeof(opcode));
        }
        if (status == X86_EMIT_OK)
            status = emit_rm(ctx, op0->reg, op1, 0, 0);
        return status;
    }
    case X86_SETE:
    case X86_SETNE:
    case X86_SETL:
    case X86_SETLE:
    case X86_SETG:
    case X86_SETGE:
    case X86_SETB:
    case X86_SETBE:
    case X86_SETA:
    case X86_SETAE: {
        if (instruction->operand_count != 1 || op0->kind != X86_OPERAND_REGISTER)
            return X86_EMIT_INVALID_OPERAND;
        uint8_t cc = instruction->op == X86_SETE ? 0x4 : instruction->op == X86_SETNE ? 0x5 :
                     instruction->op == X86_SETL ? 0xC : instruction->op == X86_SETLE ? 0xE :
                     instruction->op == X86_SETG ? 0xF : instruction->op == X86_SETGE ? 0xD :
                     instruction->op == X86_SETB ? 0x2 : instruction->op == X86_SETBE ? 0x6 :
                     instruction->op == X86_SETA ? 0x7 : 0x3;
        X86EmitStatus status = emit_rex(ctx, 0, (X86Reg)-1, op0, 1);
        if (status == X86_EMIT_OK){
            uint8_t opcode[2] = {0x0F, (uint8_t)(0x90 + cc)};
            status = emit_bytes(ctx, opcode, sizeof(opcode));
        }
        if (status == X86_EMIT_OK)
            status = emit_modrm(ctx, 3, 0, reg_encoding(op0->reg));
        return status;
    }
    case X86_JMP: {
        if (instruction->operand_count != 1 || op0->kind != X86_OPERAND_LABEL)
            return X86_EMIT_INVALID_INSTRUCTION;
        if (op0->label_id < 0 || (size_t)op0->label_id >= function->block_count)
            return X86_EMIT_INVALID_OPERAND;
        X86EmitStatus status = emit_byte(ctx, 0xE9);
        if (status == X86_EMIT_OK){
            int64_t disp = 0;
            if (!ctx->count_only){
                disp = (int64_t)ctx->block_offsets[block_base + (size_t)op0->label_id] - (int64_t)(instr_offset + instr_size);
                if (disp < INT32_MIN || disp > INT32_MAX)
                    return X86_EMIT_OVERFLOW;
            }
            status = emit_u32(ctx, (uint32_t)(int32_t)disp);
        }
        return status;
    }
    case X86_JE:
    case X86_JNE:
    case X86_JL:
    case X86_JLE:
    case X86_JG:
    case X86_JGE:
    case X86_JB:
    case X86_JBE:
    case X86_JA:
    case X86_JAE: {
        if (instruction->operand_count != 1 || op0->kind != X86_OPERAND_LABEL)
            return X86_EMIT_INVALID_INSTRUCTION;
        if (op0->label_id < 0 || (size_t)op0->label_id >= function->block_count)
            return X86_EMIT_INVALID_OPERAND;
        uint8_t cc = instruction->op == X86_JE ? 0x4 : instruction->op == X86_JNE ? 0x5 :
                     instruction->op == X86_JL ? 0xC : instruction->op == X86_JLE ? 0xE :
                     instruction->op == X86_JG ? 0xF : instruction->op == X86_JGE ? 0xD :
                     instruction->op == X86_JB ? 0x2 : instruction->op == X86_JBE ? 0x6 :
                     instruction->op == X86_JA ? 0x7 : 0x3;
        uint8_t opcode[2] = {0x0F, (uint8_t)(0x80 + cc)};
        X86EmitStatus status = emit_bytes(ctx, opcode, sizeof(opcode));
        if (status == X86_EMIT_OK){
            int64_t disp = 0;
            if (!ctx->count_only)
                disp = (int64_t)ctx->block_offsets[block_base + (size_t)op0->label_id] - (int64_t)(instr_offset + instr_size);
            if (disp < INT32_MIN || disp > INT32_MAX)
                status = X86_EMIT_OVERFLOW;
            else
                status = emit_u32(ctx, (uint32_t)(int32_t)disp);
        }
        return status;
    }
    case X86_CALL: {
        if (instruction->operand_count == 2){
            if (!op1 || op1->kind != X86_OPERAND_REGISTER || op1->reg < 0 || op1->reg >= X86_XMM0)
                return X86_EMIT_INVALID_OPERAND;
            X86Operand r11_op = *op1;
            if (instruction->function_id == -3 || instruction->function_id == -4)
                r11_op.reg = X86_R11;
            X86EmitStatus status = emit_rex(ctx, 1, (X86Reg)-1, &r11_op, 0);
            if (status == X86_EMIT_OK)
                status = emit_byte(ctx, 0xFF);
            if (status == X86_EMIT_OK){
                /* The ABI builder parks the function pointer in R11
                 * (operands[1] names the original register it was
                 * saved from). */
                X86Reg target_reg = instruction->function_id == -3 || instruction->function_id == -4 ? X86_R11 : op1->reg;
                status = emit_modrm(ctx, 3, 2, reg_encoding(target_reg) & 7);
            }
            return status;
        }
        X86EmitStatus status = emit_byte(ctx, 0xE8);
        size_t disp_offset = ctx->pos;
        int32_t disp = 0;
        int is_internal = instruction->function_id >= 0;
        if (!ctx->count_only && is_internal){
            for (size_t f = 0; f < ctx->module->function_count; f++){
                if (ctx->module->functions[f].id == instruction->function_id){
                    disp = (int32_t)((int64_t)ctx->function_offsets[f] - (int64_t)(instr_offset + instr_size));
                    break;
                }
            }
        }
        if (status == X86_EMIT_OK)
            status = emit_u32(ctx, (uint32_t)disp);
        if (status == X86_EMIT_OK){
            status = record_reloc(ctx, X86_RELOC_CALL_PC32, disp_offset, instruction->function_id,
                                   is_internal ? NULL : instruction->symbol, 0);
        }
        return status;
    }
    case X86_RET:
        return instruction->operand_count == 0 ? emit_byte(ctx, 0xC3) : X86_EMIT_INVALID_INSTRUCTION;
    case X86_NOP:
        return instruction->operand_count == 0 ? emit_byte(ctx, 0x90) : X86_EMIT_INVALID_INSTRUCTION;
    default:
        return X86_EMIT_INVALID_INSTRUCTION;
    }
}
static X86EmitStatus pool_add(EmitCtx *ctx, uint64_t bits){
    for (size_t i = 0; i < ctx->pool_count; i++){
        if (ctx->pool_bits[i] == bits)
            return X86_EMIT_OK;
    }
    uint64_t *next = realloc(ctx->pool_bits, (ctx->pool_count + 1) * sizeof(*next));
    size_t *next_offsets = realloc(ctx->pool_offsets, (ctx->pool_count + 1) * sizeof(*next_offsets));
    if (!next || !next_offsets){
        free(next);
        free(next_offsets);
        return X86_EMIT_OUT_OF_MEMORY;
    }
    ctx->pool_bits = next;
    ctx->pool_offsets = next_offsets;
    size_t alignment = bits == 0x8000000000000000ULL ? 16 : 8;
    size_t mask = alignment - 1;
    if (ctx->pool_end > SIZE_MAX - mask)
        return X86_EMIT_OVERFLOW;
    size_t offset = (ctx->pool_end + mask) & ~mask;
    ctx->pool_offsets[ctx->pool_count] = offset;
    ctx->pool_bits[ctx->pool_count] = bits;
    ctx->pool_count++;
    if (offset > SIZE_MAX - 8)
        return X86_EMIT_OVERFLOW;
    ctx->pool_end = offset + 8;
    return X86_EMIT_OK;
}
X86EmitStatus x86_emit_module(const X86MachineModule *module, X86EmittedModule **out_module){
    if (out_module)
        *out_module = NULL;
    if (!module || !out_module)
        return X86_EMIT_INVALID_MODULE;
    X86MachineStatus validated = x86_machine_validate(module, NULL);
    if (validated == X86_MACHINE_OUT_OF_MEMORY)
        return X86_EMIT_OUT_OF_MEMORY;
    if (validated == X86_MACHINE_INVALID_OPERAND || validated == X86_MACHINE_INVALID_REGISTER || validated == X86_MACHINE_INVALID_LABEL)
        return X86_EMIT_INVALID_OPERAND;
    if (validated != X86_MACHINE_OK)
        return X86_EMIT_INVALID_INSTRUCTION;
    for (size_t f = 0; f < module->function_count; f++){
        if (module->functions[f].frame){
            X86FrameStatus frame_status = x86_frame_validate(module);
            if (frame_status == X86_FRAME_OUT_OF_MEMORY)
                return X86_EMIT_OUT_OF_MEMORY;
            if (frame_status != X86_FRAME_OK)
                return X86_EMIT_INVALID_INSTRUCTION;
            break;
        }
    }
    X86EmittedModule *out = calloc(1, sizeof(*out));
    if (!out)
        return X86_EMIT_OUT_OF_MEMORY;
    EmitCtx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.module = module;
    ctx.out = out;
    ctx.status = X86_EMIT_OK;
    size_t total_instrs = 0;
    size_t total_blocks = 0;
    for (size_t f = 0; f < module->function_count; f++){
        total_blocks += module->functions[f].block_count;
        for (size_t b = 0; b < module->functions[f].block_count; b++)
            total_instrs += module->functions[f].blocks[b].instruction_count;
    }
    ctx.instr_sizes = total_instrs ? calloc(total_instrs, sizeof(*ctx.instr_sizes)) : NULL;
    ctx.instr_offsets = total_instrs ? calloc(total_instrs, sizeof(*ctx.instr_offsets)) : NULL;
    ctx.block_offsets = total_blocks ? calloc(total_blocks, sizeof(*ctx.block_offsets)) : NULL;
    ctx.function_offsets = module->function_count ? calloc(module->function_count, sizeof(*ctx.function_offsets)) : NULL;
    X86EmitStatus status = X86_EMIT_OK;
    if ((total_instrs && (!ctx.instr_sizes || !ctx.instr_offsets)) ||
        (total_blocks && !ctx.block_offsets) ||
        (module->function_count && !ctx.function_offsets))
        status = X86_EMIT_OUT_OF_MEMORY;
    if (module->string_count){
        ctx.string_offsets = calloc(module->string_count, sizeof(*ctx.string_offsets));
        if (!ctx.string_offsets)
            status = X86_EMIT_OUT_OF_MEMORY;
        size_t cumulative = 0;
        for (size_t i = 0; i < module->string_count && status == X86_EMIT_OK; i++){
            ctx.string_offsets[i] = cumulative;
            cumulative += module->string_lengths[i] + 1;
        }
    }
    for (size_t f = 0; f < module->function_count && status == X86_EMIT_OK; f++){
        const X86MachineFunction *function = &module->functions[f];
        for (size_t b = 0; b < function->block_count && status == X86_EMIT_OK; b++){
            for (size_t i = 0; i < function->blocks[b].instruction_count && status == X86_EMIT_OK; i++){
                const X86Instruction *instruction = &function->blocks[b].instructions[i];
                if (1){
                    for (size_t o = 0; o < instruction->operand_count && o < 3; o++){
                        const X86Operand *operand = &instruction->operands[o];
                        if (operand->kind == X86_OPERAND_IMMEDIATE && operand->width_bits == 128){
                            uint64_t bits;
                            memcpy(&bits, &operand->float_value, sizeof(bits));
                            status = pool_add(&ctx, bits);
                        } else if (operand->kind == X86_OPERAND_MEMORY && operand->symbol && strcmp(operand->symbol, "__noll_sign_mask") == 0){
                            status = pool_add(&ctx, 0x8000000000000000ULL);
                        }
                        if (status != X86_EMIT_OK)
                            break;
                    }
                }
            }
        }
    }
    size_t global_block_base = 0;
    if (status == X86_EMIT_OK){
        ctx.count_only = 1;
        ctx.pos = 0;
        size_t global_index = 0;
        for (size_t f = 0; f < module->function_count && status == X86_EMIT_OK; f++){
            const X86MachineFunction *function = &module->functions[f];
            ctx.function_offsets[f] = ctx.pos;
            for (size_t b = 0; b < function->block_count && status == X86_EMIT_OK; b++){
                ctx.block_offsets[global_block_base + b] = ctx.pos;
                for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                    size_t before = ctx.pos;
                    ctx.instr_offsets[global_index] = before;
                    status = encode_instruction(&ctx, function, b, global_block_base, &function->blocks[b].instructions[i], global_index);
                    ctx.instr_sizes[global_index] = ctx.pos - before;
                    global_index++;
                    if (status != X86_EMIT_OK)
                        break;
                }
            }
            global_block_base += function->block_count;
        }
        ctx.pool_base = ctx.pos;
        ctx.string_base = ctx.pool_end;
    }
    if (status == X86_EMIT_OK){
        ctx.count_only = 0;
        ctx.pos = 0;
        size_t global_index = 0;
        size_t block_base = 0;
        ctx.out->functions = module->function_count ? calloc(module->function_count, sizeof(*ctx.out->functions)) : NULL;
        if (module->function_count && !ctx.out->functions)
            status = X86_EMIT_OUT_OF_MEMORY;
        ctx.out->function_count = module->function_count;
        for (size_t f = 0; f < module->function_count && status == X86_EMIT_OK; f++){
            const X86MachineFunction *function = &module->functions[f];
            ctx.out->functions[f].function_id = function->id;
            ctx.out->functions[f].offset = ctx.function_offsets[f];
            ctx.out->functions[f].size = (f + 1 < module->function_count ? ctx.function_offsets[f + 1] : ctx.pool_base) - ctx.function_offsets[f];
            for (size_t b = 0; b < function->block_count && status == X86_EMIT_OK; b++){
                for (size_t i = 0; i < function->blocks[b].instruction_count; i++){
                    if (ctx.pos != ctx.instr_offsets[global_index]){
                        status = X86_EMIT_OVERFLOW;
                        break;
                    }
                    status = encode_instruction(&ctx, function, b, block_base, &function->blocks[b].instructions[i], global_index);
                    global_index++;
                    if (status != X86_EMIT_OK)
                        break;
                }
            }
            block_base += function->block_count;
        }
        for (size_t i = 0; i < ctx.pool_count && status == X86_EMIT_OK; i++){
            while (ctx.pos < ctx.pool_base + ctx.pool_offsets[i])
                status = emit_byte(&ctx, 0);
            if (status == X86_EMIT_OK)
                status = emit_u64(&ctx, ctx.pool_bits[i]);
        }
        while (status == X86_EMIT_OK && ctx.pos < ctx.pool_base + ctx.pool_end)
            status = emit_byte(&ctx, 0);
        for (size_t i = 0; i < module->string_count && status == X86_EMIT_OK; i++){
            for (size_t j = 0; j < module->string_lengths[i] && status == X86_EMIT_OK; j++)
                status = emit_byte(&ctx, (uint8_t)module->strings[i][j]);
            if (status == X86_EMIT_OK)
                status = emit_byte(&ctx, 0);
        }
    }
    if (status == X86_EMIT_OK){
        if (ctx.pool_count){
            out->constants = malloc(ctx.pool_count * sizeof(*out->constants));
            if (!out->constants)
                status = X86_EMIT_OUT_OF_MEMORY;
            else {
                memcpy(out->constants, ctx.pool_bits, ctx.pool_count * sizeof(*out->constants));
                out->constant_offsets = malloc(ctx.pool_count * sizeof(*out->constant_offsets));
                if (!out->constant_offsets)
                    status = X86_EMIT_OUT_OF_MEMORY;
                else {
                    memcpy(out->constant_offsets, ctx.pool_offsets, ctx.pool_count * sizeof(*out->constant_offsets));
                    out->constant_count = ctx.pool_count;
                    out->constant_pool_size = ctx.pool_end;
                }
            }
        }
        if (module->string_count){
            out->string_offsets = malloc(module->string_count * sizeof(*out->string_offsets));
            size_t total = 0;
            for (size_t i = 0; i < module->string_count; i++)
                total += module->string_lengths[i] + 1;
            out->string_bytes = malloc(total ? total : 1);
            if (!out->string_offsets || !out->string_bytes){
                status = X86_EMIT_OUT_OF_MEMORY;
            } else {
                size_t at = 0;
                for (size_t i = 0; i < module->string_count; i++){
                    out->string_offsets[i] = ctx.string_base + ctx.string_offsets[i];
                    memcpy(out->string_bytes + at, module->strings[i], module->string_lengths[i]);
                    out->string_bytes[at + module->string_lengths[i]] = 0;
                    at += module->string_lengths[i] + 1;
                }
                out->string_bytes_size = total;
                out->string_count = module->string_count;
                out->constant_pool_size = ctx.pool_end + total;
            }
        }
        for (size_t i = 0; i < out->relocation_count && status == X86_EMIT_OK; i++){
            if (out->relocations[i].offset + 4 > out->length)
                status = X86_EMIT_INVALID_INSTRUCTION;
        }
    }
    free(ctx.instr_sizes);
    free(ctx.instr_offsets);
    free(ctx.block_offsets);
    free(ctx.function_offsets);
    free(ctx.pool_bits);
    free(ctx.pool_offsets);
    free(ctx.string_offsets);
    if (status != X86_EMIT_OK){
        x86_emitted_free(out);
        return status;
    }
    *out_module = out;
    return X86_EMIT_OK;
}
void x86_emitted_free(X86EmittedModule *module){
    if (!module)
        return;
    free(module->data);
    if (module->relocations){
        for (size_t i = 0; i < module->relocation_count; i++)
            free(module->relocations[i].symbol);
        free(module->relocations);
    }
    free(module->constants);
    free(module->constant_offsets);
    free(module->string_bytes);
    free(module->string_offsets);
    free(module->functions);
    free(module);
}
const char *x86_emit_status_string(X86EmitStatus status){
    switch (status){
    case X86_EMIT_OK: return "ok";
    case X86_EMIT_INVALID_MODULE: return "invalid module";
    case X86_EMIT_INVALID_INSTRUCTION: return "invalid instruction";
    case X86_EMIT_INVALID_OPERAND: return "invalid operand";
    case X86_EMIT_OVERFLOW: return "emission overflow";
    case X86_EMIT_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
