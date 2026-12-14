/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "x86_target.h"
static const X86RegisterInfo registers[X86_REGISTER_COUNT] = {
    {X86_RAX, "rax", X86_CLASS_GP, 64, 0, 1, 0, 0, -1},
    {X86_RCX, "rcx", X86_CLASS_GP, 64, 1, 1, 0, 0, 3},
    {X86_RDX, "rdx", X86_CLASS_GP, 64, 2, 1, 0, 0, 2},
    {X86_RBX, "rbx", X86_CLASS_GP, 64, 3, 0, 1, 0, -1},
    {X86_RSP, "rsp", X86_CLASS_GP, 64, 4, 0, 0, 1, -1},
    {X86_RBP, "rbp", X86_CLASS_GP, 64, 5, 0, 1, 1, -1},
    {X86_RSI, "rsi", X86_CLASS_GP, 64, 6, 1, 0, 0, 1},
    {X86_RDI, "rdi", X86_CLASS_GP, 64, 7, 1, 0, 0, 0},
    {X86_R8, "r8", X86_CLASS_GP, 64, 8, 1, 0, 0, 4},
    {X86_R9, "r9", X86_CLASS_GP, 64, 9, 1, 0, 0, 5},
    {X86_R10, "r10", X86_CLASS_GP, 64, 10, 1, 0, 0, -1},
    {X86_R11, "r11", X86_CLASS_GP, 64, 11, 1, 0, 0, -1},
    {X86_R12, "r12", X86_CLASS_GP, 64, 12, 0, 1, 0, -1},
    {X86_R13, "r13", X86_CLASS_GP, 64, 13, 0, 1, 0, -1},
    {X86_R14, "r14", X86_CLASS_GP, 64, 14, 0, 1, 0, -1},
    {X86_R15, "r15", X86_CLASS_GP, 64, 15, 0, 1, 0, -1},
    {X86_XMM0, "xmm0", X86_CLASS_XMM, 128, 0, 1, 0, 0, 0},
    {X86_XMM1, "xmm1", X86_CLASS_XMM, 128, 1, 1, 0, 0, 1},
    {X86_XMM2, "xmm2", X86_CLASS_XMM, 128, 2, 1, 0, 0, 2},
    {X86_XMM3, "xmm3", X86_CLASS_XMM, 128, 3, 1, 0, 0, 3},
    {X86_XMM4, "xmm4", X86_CLASS_XMM, 128, 4, 1, 0, 0, 4},
    {X86_XMM5, "xmm5", X86_CLASS_XMM, 128, 5, 1, 0, 0, 5},
    {X86_XMM6, "xmm6", X86_CLASS_XMM, 128, 6, 1, 0, 0, 6},
    {X86_XMM7, "xmm7", X86_CLASS_XMM, 128, 7, 1, 0, 0, 7},
    {X86_XMM8, "xmm8", X86_CLASS_XMM, 128, 8, 1, 0, 0, -1},
    {X86_XMM9, "xmm9", X86_CLASS_XMM, 128, 9, 1, 0, 0, -1},
    {X86_XMM10, "xmm10", X86_CLASS_XMM, 128, 10, 1, 0, 0, -1},
    {X86_XMM11, "xmm11", X86_CLASS_XMM, 128, 11, 1, 0, 0, -1},
    {X86_XMM12, "xmm12", X86_CLASS_XMM, 128, 12, 1, 0, 0, -1},
    {X86_XMM13, "xmm13", X86_CLASS_XMM, 128, 13, 1, 0, 0, -1},
    {X86_XMM14, "xmm14", X86_CLASS_XMM, 128, 14, 1, 0, 0, -1},
    {X86_XMM15, "xmm15", X86_CLASS_XMM, 128, 15, 1, 0, 0, -1}
};
static const char *const gp32[X86_R8] = {"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi"};
static const char *const gp16[X86_R8] = {"ax", "cx", "dx", "bx", "sp", "bp", "si", "di"};
static const char *const gp8_low[X86_R8] = {"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil"};
static const char *const xmm_names[16] = {
    "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5", "xmm6", "xmm7",
    "xmm8", "xmm9", "xmm10", "xmm11", "xmm12", "xmm13", "xmm14", "xmm15"
};
const X86RegisterInfo *x86_register_info(X86Reg reg){
    if (reg < 0 || reg >= X86_REGISTER_COUNT)
        return NULL;
    return &registers[reg];
}
int x86_register_is_valid(X86Reg reg){
    return reg >= 0 && reg < X86_REGISTER_COUNT;
}
int x86_class_for_kind(MirValueKind kind){
    if (kind == MIR_VALUE_INT || kind == MIR_VALUE_BOOL)
        return X86_CLASS_GP;
    if (kind == MIR_VALUE_FLOAT)
        return X86_CLASS_XMM;
    return -1;
}
const char *x86_register_name(X86Reg reg, int width_bits){
    const X86RegisterInfo *info = x86_register_info(reg);
    if (!info)
        return "?";
    if (info->reg_class == X86_CLASS_XMM)
        return xmm_names[info->encoding];
    if (width_bits == 32){
        if (info->encoding < 8)
            return gp32[info->encoding];
        int index = info->encoding - 8;
        static const char *const names32[8] = {"r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"};
        return names32[index];
    }
    if (width_bits == 16){
        if (info->encoding < 8)
            return gp16[info->encoding];
        int index = info->encoding - 8;
        static const char *const names16[8] = {"r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"};
        return names16[index];
    }
    if (width_bits == 8){
        if (info->encoding < 8)
            return gp8_low[info->encoding];
        int index = info->encoding - 8;
        static const char *const names8[8] = {"r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"};
        return names8[index];
    }
    return info->name;
}
static int width_matches(const X86RegisterInfo *info, int width_bits){
    if (info->reg_class == X86_CLASS_GP)
        return width_bits == 64;
    return width_bits == 128;
}
X86TargetStatus x86_physical_for_abstract(const X86RegisterMap *map, int abstract_id, X86Reg *out_register){
    if (!map || !out_register)
        return X86_TARGET_INVALID_MAP;
    for (size_t i = 0; i < map->mapping_count; i++){
        if (map->mappings[i].abstract_id == abstract_id){
            *out_register = map->mappings[i].physical;
            return X86_TARGET_OK;
        }
    }
    return X86_TARGET_MISSING_MAPPING;
}
X86TargetStatus x86_resolve_pool(const MirRegisterPool *pool, const X86RegisterMap *map, MirPhysicalRegister *out_registers, MirRegisterPool *out_pool){
    if (!pool || !map || !out_registers || !out_pool)
        return X86_TARGET_INVALID_MAP;
    if (pool->register_count && !pool->registers)
        return X86_TARGET_INVALID_MAP;
    if (map->mapping_count && !map->mappings)
        return X86_TARGET_INVALID_MAP;
    for (size_t i = 0; i < map->mapping_count; i++){
        const X86RegisterMapping *mapping = &map->mappings[i];
        const X86RegisterInfo *info = x86_register_info(mapping->physical);
        if (!info)
            return X86_TARGET_INVALID_REGISTER;
        if (info->reserved)
            return X86_TARGET_RESERVED_REGISTER;
        int found = 0;
        for (size_t p = 0; p < pool->register_count; p++){
            if (pool->registers[p].id == mapping->abstract_id){
                found = 1;
                if (x86_class_for_kind(pool->registers[p].kind) != (int)info->reg_class)
                    return X86_TARGET_CLASS_MISMATCH;
                if (!width_matches(info, mapping->width_bits))
                    return X86_TARGET_CLASS_MISMATCH;
            }
        }
        if (!found)
            return X86_TARGET_INVALID_MAP;
        for (size_t j = 0; j < i; j++){
            if (map->mappings[j].abstract_id == mapping->abstract_id || map->mappings[j].physical == mapping->physical)
                return X86_TARGET_DUPLICATE_MAPPING;
        }
    }
    for (size_t p = 0; p < pool->register_count; p++){
        X86Reg physical;
        X86TargetStatus status = x86_physical_for_abstract(map, pool->registers[p].id, &physical);
        if (status != X86_TARGET_OK)
            return status;
        out_registers[p].id = (int)physical;
        out_registers[p].kind = pool->registers[p].kind;
        out_registers[p].callee_saved = x86_register_info(physical)->callee_saved;
    }
    out_pool->registers = out_registers;
    out_pool->register_count = pool->register_count;
    return X86_TARGET_OK;
}
X86TargetStatus x86_default_mapping(const MirRegisterPool *pool, X86RegisterMapping *out_mappings, X86RegisterMap *out_map){
    if (!pool || !out_mappings || !out_map)
        return X86_TARGET_INVALID_MAP;
    if (pool->register_count && !pool->registers)
        return X86_TARGET_INVALID_MAP;
    /* R10 is omitted: ABI lowering uses it as the static-link
     * register for nested functions. */
    /* R11 is intentionally absent: the selector reserves it as
     * a scratch register for two-address operand staging. */
    static const X86Reg gp_order[] = {
        X86_RCX, X86_RSI, X86_RDI, X86_R8, X86_R9,
        X86_RBX, X86_R12, X86_R13, X86_R14, X86_R15
    };
    /* XMM15 is reserved as the selector's float scratch. */
    static const X86Reg xmm_order[] = {
        X86_XMM1, X86_XMM2, X86_XMM3, X86_XMM4, X86_XMM5, X86_XMM6, X86_XMM7,
        X86_XMM8, X86_XMM9, X86_XMM10, X86_XMM11, X86_XMM12, X86_XMM13, X86_XMM14
    };
    size_t gp_next = 0;
    size_t xmm_next = 0;
    for (size_t i = 0; i < pool->register_count; i++){
        int reg_class = x86_class_for_kind(pool->registers[i].kind);
        if (reg_class < 0)
            return X86_TARGET_CLASS_MISMATCH;
        X86RegisterMapping *mapping = &out_mappings[i];
        mapping->abstract_id = pool->registers[i].id;
        if (reg_class == X86_CLASS_GP){
            if (gp_next >= sizeof(gp_order) / sizeof(gp_order[0]))
                return X86_TARGET_INVALID_MAP;
            mapping->physical = gp_order[gp_next++];
            mapping->width_bits = 64;
        } else {
            if (xmm_next >= sizeof(xmm_order) / sizeof(xmm_order[0]))
                return X86_TARGET_INVALID_MAP;
            mapping->physical = xmm_order[xmm_next++];
            mapping->width_bits = 128;
        }
    }
    out_map->mappings = out_mappings;
    out_map->mapping_count = pool->register_count;
    return X86_TARGET_OK;
}
const char *x86_target_status_string(X86TargetStatus status){
    switch (status){
    case X86_TARGET_OK: return "ok";
    case X86_TARGET_INVALID_MAP: return "invalid register map";
    case X86_TARGET_INVALID_REGISTER: return "invalid register";
    case X86_TARGET_RESERVED_REGISTER: return "reserved register";
    case X86_TARGET_CLASS_MISMATCH: return "register class mismatch";
    case X86_TARGET_DUPLICATE_MAPPING: return "duplicate register mapping";
    case X86_TARGET_MISSING_MAPPING: return "missing register mapping";
    case X86_TARGET_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid register map";
}
