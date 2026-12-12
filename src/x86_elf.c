/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "x86_elf.h"
#define ELFCLASS64 2
#define ELFDATA2LSB 1
#define EV_CURRENT 1
#define ET_REL 1
#define EM_X86_64 62
#define SHT_NULL 0
#define SHT_PROGBITS 1
#define SHT_SYMTAB 2
#define SHT_STRTAB 3
#define SHT_RELA 4
#define SHF_WRITE 1
#define SHF_ALLOC 2
#define SHF_EXECINSTR 4
#define STB_LOCAL 0
#define STB_GLOBAL 1
#define STT_NOTYPE 0
#define STT_OBJECT 1
#define STT_FUNC 2
#define STT_SECTION 3
#define SHN_UNDEF 0
#define R_X86_64_PC32 2
#define R_X86_64_PLT32 4
#define ELF_SECTION_COUNT 8
typedef struct {
    char *data;
    size_t length;
    size_t capacity;
} StrTab;
typedef struct {
    const char *name;
    unsigned char info;
    uint16_t shndx;
    uint64_t value;
    uint64_t size;
    size_t name_offset;
    int function_id;
} ElfSymbol;
static int checked_add_size(size_t a, size_t b, size_t *out){
    if (a > SIZE_MAX - b)
        return 0;
    *out = a + b;
    return 1;
}
static int checked_mul_size(size_t a, size_t b, size_t *out){
    if (a && b > SIZE_MAX / a)
        return 0;
    *out = a * b;
    return 1;
}
static int align_up_size(size_t value, size_t alignment, size_t *out){
    if (!alignment || (alignment & (alignment - 1)))
        return 0;
    size_t mask = alignment - 1;
    if (value > SIZE_MAX - mask)
        return 0;
    *out = (value + mask) & ~mask;
    return 1;
}
static X86ElfStatus strtab_add(StrTab *tab, const char *text, size_t *offset_out){
    size_t length = strlen(text) + 1;
    for (size_t i = 0; i < tab->length;){
        const char *existing = tab->data + i;
        size_t existing_len = strlen(existing) + 1;
        if (existing_len == length && strcmp(existing, text) == 0){
            *offset_out = i;
            return X86_ELF_OK;
        }
        i += existing_len;
    }
    if (tab->length + length < tab->length)
        return X86_ELF_OVERFLOW;
    if (tab->length + length > tab->capacity){
        size_t next_capacity = tab->capacity ? tab->capacity : 64;
        while (next_capacity < tab->length + length){
            if (next_capacity > SIZE_MAX / 2){
                next_capacity = tab->length + length;
                break;
            }
            next_capacity *= 2;
        }
        char *next = realloc(tab->data, next_capacity);
        if (!next)
            return X86_ELF_OUT_OF_MEMORY;
        tab->data = next;
        tab->capacity = next_capacity;
    }
    *offset_out = tab->length;
    memcpy(tab->data + tab->length, text, length);
    tab->length += length;
    return X86_ELF_OK;
}
static void put_u16(uint8_t *out, size_t offset, uint16_t value){
    out[offset] = (uint8_t)value;
    out[offset + 1] = (uint8_t)(value >> 8);
}
static void put_u32(uint8_t *out, size_t offset, uint32_t value){
    for (int i = 0; i < 4; i++)
        out[offset + (size_t)i] = (uint8_t)(value >> (8 * i));
}
static void put_u64(uint8_t *out, size_t offset, uint64_t value){
    for (int i = 0; i < 8; i++)
        out[offset + (size_t)i] = (uint8_t)(value >> (8 * i));
}
static uint16_t get_u16(const uint8_t *data, size_t offset){
    return (uint16_t)data[offset] | ((uint16_t)data[offset + 1] << 8);
}
static uint32_t get_u32(const uint8_t *data, size_t offset){
    return (uint32_t)data[offset] | ((uint32_t)data[offset + 1] << 8) |
           ((uint32_t)data[offset + 2] << 16) | ((uint32_t)data[offset + 3] << 24);
}
static uint64_t get_u64(const uint8_t *data, size_t offset){
    uint64_t value = 0;
    for (int i = 0; i < 8; i++)
        value |= (uint64_t)data[offset + (size_t)i] << (8 * i);
    return value;
}
static const X86EmittedFunction *find_emitted(const X86EmittedModule *emitted, int function_id){
    for (size_t i = 0; i < emitted->function_count; i++){
        if (emitted->functions[i].function_id == function_id)
            return &emitted->functions[i];
    }
    return NULL;
}
static int symbol_index_for_function(const ElfSymbol *symbols, size_t count, int function_id){
    for (size_t i = 0; i < count; i++){
        if (symbols[i].function_id == function_id)
            return (int)i;
    }
    return -1;
}
typedef struct {
    uint64_t offset;
    uint64_t info;
    int64_t addend;
    int noll_index;
} ElfReloc;
X86ElfStatus x86_elf_write_as(const X86EmittedModule *emitted, const X86MachineModule *machine, const char *entry_name, uint8_t **out_data, size_t *out_size){
    if (out_data)
        *out_data = NULL;
    if (out_size)
        *out_size = 0;
    if (!emitted || !machine || !out_data || !out_size)
        return X86_ELF_INVALID_MODULE;
    if (emitted->function_count != machine->function_count)
        return X86_ELF_INVALID_MODULE;
    size_t text_size = 0;
    for (size_t i = 0; i < emitted->function_count; i++){
        const X86EmittedFunction *function = &emitted->functions[i];
        size_t end = 0;
        if (!checked_add_size(function->offset, function->size, &end))
            return X86_ELF_OVERFLOW;
        if (end > text_size)
            text_size = end;
        if (machine->functions[i].id != function->function_id)
            return X86_ELF_INVALID_MODULE;
    }
    if (text_size > emitted->length)
        return X86_ELF_INVALID_MODULE;
    /* Symbols */
    ElfSymbol *symbols = NULL;
    size_t symbol_count = 0;
    size_t symbol_capacity = 0;
    StrTab strtab;
    memset(&strtab, 0, sizeof(strtab));
    X86ElfStatus status = strtab_add(&strtab, "", &(size_t){0});
    ElfReloc *relocs = emitted->relocation_count ? calloc(emitted->relocation_count, sizeof(*relocs)) : NULL;
    if (emitted->relocation_count && !relocs)
        status = X86_ELF_OUT_OF_MEMORY;
    /* section names string table built later */
    for (size_t i = 0; i < emitted->relocation_count && status == X86_ELF_OK; i++){
        const X86Relocation *reloc = &emitted->relocations[i];
        if (reloc->type != X86_RELOC_CALL_PC32 && reloc->type != X86_RELOC_CONST_PC32 && reloc->type != X86_RELOC_FUNC_PC32 && reloc->type != X86_RELOC_STR_PC32){
            status = X86_ELF_INVALID_RELOCATION;
            break;
        }
        if (reloc->offset > text_size || text_size - reloc->offset < 4){
            status = X86_ELF_INVALID_RELOCATION;
            break;
        }
        if (reloc->type == X86_RELOC_CONST_PC32 && reloc->constant_index >= emitted->constant_count){
            status = X86_ELF_INVALID_RELOCATION;
            break;
        }
    }
    /* Build symbol list: null, sections, locals, globals, undefined */
    #define PUSH_SYMBOL(noll_value) do { \
        if (symbol_count == symbol_capacity){ \
            size_t next_cap = symbol_capacity ? symbol_capacity * 2 : 16; \
            ElfSymbol *next_syms = realloc(symbols, next_cap * sizeof(*next_syms)); \
            if (!next_syms){ status = X86_ELF_OUT_OF_MEMORY; break; } \
            symbols = next_syms; symbol_capacity = next_cap; \
        } \
        symbols[symbol_count++] = (noll_value); \
    } while (0)
    if (status == X86_ELF_OK){
        ElfSymbol null_sym;
        memset(&null_sym, 0, sizeof(null_sym));
        null_sym.function_id = -1;
        PUSH_SYMBOL(null_sym);
    }
    if (status == X86_ELF_OK){
        ElfSymbol text_sym;
        memset(&text_sym, 0, sizeof(text_sym));
        text_sym.info = (unsigned char)((STB_LOCAL << 4) | STT_SECTION);
        text_sym.shndx = 1;
        text_sym.function_id = -1;
        PUSH_SYMBOL(text_sym);
        ElfSymbol rodata_sym = text_sym;
        rodata_sym.shndx = 2;
        PUSH_SYMBOL(rodata_sym);
    }
    for (size_t f = 0; f < machine->function_count && status == X86_ELF_OK; f++){
        const X86MachineFunction *function = &machine->functions[f];
        if (function->name && strcmp(function->name, "main") == 0)
            continue;
        const X86EmittedFunction *emitted_fn = find_emitted(emitted, function->id);
        if (!emitted_fn){
            status = X86_ELF_INVALID_MODULE;
            break;
        }
        ElfSymbol noll;
        memset(&noll, 0, sizeof(noll));
        noll.name = function->name;
        noll.info = (unsigned char)((STB_LOCAL << 4) | STT_FUNC);
        noll.shndx = 1;
        noll.value = emitted_fn->offset;
        noll.size = emitted_fn->size;
        noll.function_id = function->id;
        PUSH_SYMBOL(noll);
    }
    size_t first_global = symbol_count;
    for (size_t f = 0; f < machine->function_count && status == X86_ELF_OK; f++){
        const X86MachineFunction *function = &machine->functions[f];
        if (!function->name || strcmp(function->name, "main") != 0)
            continue;
        const X86EmittedFunction *emitted_fn = find_emitted(emitted, function->id);
        if (!emitted_fn){
            status = X86_ELF_INVALID_MODULE;
            break;
        }
        ElfSymbol noll;
        memset(&noll, 0, sizeof(noll));
        noll.name = entry_name ? entry_name : function->name;
        noll.info = (unsigned char)((STB_GLOBAL << 4) | STT_FUNC);
        noll.shndx = 1;
        noll.value = emitted_fn->offset;
        noll.size = emitted_fn->size;
        noll.function_id = function->id;
        PUSH_SYMBOL(noll);
    }
    if (status == X86_ELF_OK){
        for (size_t i = 0; i < emitted->relocation_count; i++){
            const X86Relocation *reloc = &emitted->relocations[i];
            if ((reloc->type == X86_RELOC_CALL_PC32 || reloc->type == X86_RELOC_FUNC_PC32) && reloc->function_id < 0){
                if (!reloc->symbol || !reloc->symbol[0]){
                    status = X86_ELF_INVALID_RELOCATION;
                    break;
                }
                int exists = 0;
                for (size_t s = 0; s < symbol_count; s++){
                    if (symbols[s].name == reloc->symbol)
                        exists = 1;
                }
                /* distinct undefined names by string compare */
                exists = 0;
                for (size_t s = 0; s < symbol_count; s++){
                    if (symbols[s].name && strcmp(symbols[s].name, reloc->symbol) == 0 && symbols[s].shndx == 0 && symbols[s].info == ((STB_GLOBAL << 4) | STT_FUNC))
                        exists = 1;
                }
                if (!exists){
                    ElfSymbol noll;
                    memset(&noll, 0, sizeof(noll));
                    noll.name = reloc->symbol;
                    noll.info = (unsigned char)((STB_GLOBAL << 4) | STT_FUNC);
                    noll.shndx = SHN_UNDEF;
                    noll.function_id = -1;
                    PUSH_SYMBOL(noll);
                    if (status != X86_ELF_OK)
                        break;
                }
            }
        }
    }
    #undef PUSH_SYMBOL
    if (status == X86_ELF_OK){
        for (size_t i = 0; i < symbol_count; i++){
            if (symbols[i].name){
                status = strtab_add(&strtab, symbols[i].name, &symbols[i].name_offset);
                if (status != X86_ELF_OK)
                    break;
            } else {
                symbols[i].name_offset = 0;
            }
        }
    }
    /* Relocation conversion */
    if (status == X86_ELF_OK){
        for (size_t i = 0; i < emitted->relocation_count; i++){
            const X86Relocation *reloc = &emitted->relocations[i];
            ElfReloc *out_reloc = &relocs[i];
            out_reloc->offset = reloc->offset;
            if (reloc->type == X86_RELOC_CONST_PC32){
                size_t entry_offset = 0;
                if (emitted->constant_offsets)
                    entry_offset = emitted->constant_offsets[reloc->constant_index];
                else if (!checked_mul_size(reloc->constant_index, 8, &entry_offset)){
                    status = X86_ELF_OVERFLOW;
                    break;
                }
                out_reloc->noll_index = 2;
                out_reloc->info = ((uint64_t)2 << 32) | R_X86_64_PC32;
                out_reloc->addend = (int64_t)entry_offset - 4;
            } else if (reloc->type == X86_RELOC_STR_PC32){
                /* constant_index holds the absolute .rodata offset. */
                out_reloc->noll_index = 2;
                out_reloc->info = ((uint64_t)2 << 32) | R_X86_64_PC32;
                out_reloc->addend = (int64_t)reloc->constant_index - 4;
            } else {
                int noll_index = -1;
                int elf_type = reloc->type == X86_RELOC_FUNC_PC32 ? R_X86_64_PC32 : R_X86_64_PLT32;
                if (reloc->function_id >= 0){
                    noll_index = symbol_index_for_function(symbols, symbol_count, reloc->function_id);
                    if (noll_index < 0){
                        status = X86_ELF_INVALID_RELOCATION;
                        break;
                    }
                    int is_global = (symbols[noll_index].info >> 4) == STB_GLOBAL;
                    if (reloc->type != X86_RELOC_FUNC_PC32)
                        elf_type = is_global ? R_X86_64_PLT32 : R_X86_64_PC32;
                } else {
                    for (size_t s = 0; s < symbol_count; s++){
                        if (symbols[s].name && reloc->symbol && strcmp(symbols[s].name, reloc->symbol) == 0 && symbols[s].shndx == SHN_UNDEF){
                            noll_index = (int)s;
                            break;
                        }
                    }
                    if (noll_index < 0){
                        status = X86_ELF_INVALID_RELOCATION;
                        break;
                    }
                }
                out_reloc->noll_index = noll_index;
                out_reloc->info = ((uint64_t)(uint32_t)noll_index << 32) | (uint32_t)elf_type;
                out_reloc->addend = -4;
            }
        }
    }
    /* String table for section names */
    StrTab shstrtab;
    memset(&shstrtab, 0, sizeof(shstrtab));
    const char *section_names[ELF_SECTION_COUNT] = {"", ".text", ".rodata", ".rela.text", ".symtab", ".strtab", ".shstrtab", ".note.GNU-stack"};
    size_t section_name_offsets[ELF_SECTION_COUNT];
    memset(section_name_offsets, 0, sizeof(section_name_offsets));
    if (status == X86_ELF_OK){
        for (size_t i = 0; i < ELF_SECTION_COUNT; i++)
            status = strtab_add(&shstrtab, section_names[i], &section_name_offsets[i]);
    }
    size_t rodata_size = emitted->constant_pool_size ? emitted->constant_pool_size : emitted->constant_count * 8;
    size_t rela_size = 0;
    size_t symtab_size = 0;
    if (status == X86_ELF_OK){
        if (!checked_mul_size(emitted->relocation_count, 24, &rela_size) ||
            !checked_mul_size(symbol_count, 24, &symtab_size))
            status = X86_ELF_OVERFLOW;
    }
    size_t text_offset = 0, rodata_offset = 0, rela_offset = 0, symtab_offset = 0, strtab_offset = 0, shstrtab_offset = 0, note_offset = 0, shoff = 0, total_size = 0;
    if (status == X86_ELF_OK){
        size_t cursor = 64;
        if (!align_up_size(cursor, 16, &text_offset) ||
            !checked_add_size(text_offset, text_size, &cursor) ||
            !align_up_size(cursor, 16, &rodata_offset) ||
            !checked_add_size(rodata_offset, rodata_size, &cursor) ||
            !align_up_size(cursor, 8, &rela_offset) ||
            !checked_add_size(rela_offset, rela_size, &cursor) ||
            !align_up_size(cursor, 8, &symtab_offset) ||
            !checked_add_size(symtab_offset, symtab_size, &cursor))
            status = X86_ELF_OVERFLOW;
        else {
            strtab_offset = cursor;
            if (!checked_add_size(strtab_offset, strtab.length, &cursor))
                status = X86_ELF_OVERFLOW;
            else {
                shstrtab_offset = cursor;
                if (!checked_add_size(shstrtab_offset, shstrtab.length, &cursor))
                    status = X86_ELF_OVERFLOW;
                else {
                    note_offset = cursor;
                    if (!align_up_size(cursor, 8, &shoff))
                        status = X86_ELF_OVERFLOW;
                    else if (!checked_add_size(shoff, ELF_SECTION_COUNT * 64, &total_size))
                        status = X86_ELF_OVERFLOW;
                }
            }
        }
    }
    uint8_t *buffer = NULL;
    if (status == X86_ELF_OK){
        buffer = calloc(1, total_size ? total_size : 1);
        if (!buffer)
            status = X86_ELF_OUT_OF_MEMORY;
    }
    if (status == X86_ELF_OK){
        buffer[0] = 0x7F;
        buffer[1] = 'E';
        buffer[2] = 'L';
        buffer[3] = 'F';
        buffer[4] = ELFCLASS64;
        buffer[5] = ELFDATA2LSB;
        buffer[6] = EV_CURRENT;
        put_u16(buffer, 16, ET_REL);
        put_u16(buffer, 18, EM_X86_64);
        put_u32(buffer, 20, EV_CURRENT);
        put_u64(buffer, 40, shoff);
        put_u16(buffer, 52, 64);
        put_u16(buffer, 58, 64);
        put_u16(buffer, 60, (uint16_t)ELF_SECTION_COUNT);
        put_u16(buffer, 62, 6);
        memcpy(buffer + text_offset, emitted->data, text_size);
        for (size_t i = 0; i < emitted->constant_count; i++){
            uint64_t bits_value = emitted->constants[i];
            size_t entry_offset = emitted->constant_offsets ? emitted->constant_offsets[i] : i * 8;
            for (int b = 0; b < 8; b++)
                buffer[rodata_offset + entry_offset + (size_t)b] = (uint8_t)(bits_value >> (8 * b));
        }
        if (emitted->string_bytes && emitted->string_bytes_size){
            size_t strings_at = emitted->constant_pool_size - emitted->string_bytes_size;
            memcpy(buffer + rodata_offset + strings_at, emitted->string_bytes, emitted->string_bytes_size);
        }
        for (size_t i = 0; i < emitted->relocation_count; i++){
            size_t base = rela_offset + i * 24;
            put_u64(buffer, base, relocs[i].offset);
            put_u64(buffer, base + 8, relocs[i].info);
            put_u64(buffer, base + 16, (uint64_t)relocs[i].addend);
        }
        for (size_t i = 0; i < symbol_count; i++){
            size_t base = symtab_offset + i * 24;
            put_u32(buffer, base, (uint32_t)symbols[i].name_offset);
            buffer[base + 4] = symbols[i].info;
            buffer[base + 5] = 0;
            put_u16(buffer, base + 6, symbols[i].shndx);
            put_u64(buffer, base + 8, symbols[i].value);
            put_u64(buffer, base + 16, symbols[i].size);
        }
        memcpy(buffer + strtab_offset, strtab.data, strtab.length);
        memcpy(buffer + shstrtab_offset, shstrtab.data, shstrtab.length);
        /* section headers */
        struct {
            const char *dummy;
            uint32_t type;
            uint64_t flags;
            uint64_t addr;
            uint64_t offset;
            uint64_t size;
            uint32_t link;
            uint32_t info;
            uint64_t align;
            uint64_t entsize;
        } sections[ELF_SECTION_COUNT];
        memset(sections, 0, sizeof(sections));
        sections[1].type = SHT_PROGBITS; sections[1].flags = SHF_ALLOC | SHF_EXECINSTR; sections[1].offset = text_offset; sections[1].size = text_size; sections[1].align = 16;
        sections[2].type = SHT_PROGBITS; sections[2].flags = SHF_ALLOC; sections[2].offset = rodata_offset; sections[2].size = rodata_size; sections[2].align = 16;
        sections[3].type = SHT_RELA; sections[3].offset = rela_offset; sections[3].size = rela_size; sections[3].link = 4; sections[3].info = 1; sections[3].align = 8; sections[3].entsize = 24;
        sections[4].type = SHT_SYMTAB; sections[4].offset = symtab_offset; sections[4].size = symtab_size; sections[4].link = 5; sections[4].info = (uint32_t)first_global; sections[4].align = 8; sections[4].entsize = 24;
        sections[5].type = SHT_STRTAB; sections[5].offset = strtab_offset; sections[5].size = strtab.length; sections[5].align = 1;
        sections[6].type = SHT_STRTAB; sections[6].offset = shstrtab_offset; sections[6].size = shstrtab.length; sections[6].align = 1;
        sections[7].type = SHT_PROGBITS; sections[7].offset = note_offset; sections[7].size = 0; sections[7].align = 0;
        sections[7].flags = 0;
        for (size_t i = 0; i < ELF_SECTION_COUNT; i++){
            size_t base = shoff + i * 64;
            put_u32(buffer, base, (uint32_t)section_name_offsets[i]);
            put_u32(buffer, base + 4, sections[i].type);
            put_u64(buffer, base + 8, sections[i].flags);
            put_u64(buffer, base + 16, 0);
            put_u64(buffer, base + 24, sections[i].offset);
            put_u64(buffer, base + 32, sections[i].size);
            put_u32(buffer, base + 40, sections[i].link);
            put_u32(buffer, base + 44, sections[i].info);
            put_u64(buffer, base + 48, sections[i].align);
            put_u64(buffer, base + 56, sections[i].entsize);
        }
    }
    free(symbols);
    free(relocs);
    free(strtab.data);
    free(shstrtab.data);
    if (status != X86_ELF_OK){
        free(buffer);
        return status;
    }
    X86ElfStatus validated = x86_elf_validate(buffer, total_size);
    if (validated != X86_ELF_OK){
        free(buffer);
        return validated;
    }
    *out_data = buffer;
    *out_size = total_size;
    return X86_ELF_OK;
}
X86ElfStatus x86_elf_validate(const uint8_t *data, size_t size){
    if (!data)
        return X86_ELF_INVALID_OBJECT;
    if (size < 64)
        return X86_ELF_INVALID_OBJECT;
    if (data[0] != 0x7F || data[1] != 'E' || data[2] != 'L' || data[3] != 'F')
        return X86_ELF_INVALID_OBJECT;
    if (data[4] != ELFCLASS64 || data[5] != ELFDATA2LSB || data[6] != EV_CURRENT)
        return X86_ELF_INVALID_OBJECT;
    if (get_u16(data, 16) != ET_REL || get_u16(data, 18) != EM_X86_64 || get_u32(data, 20) != EV_CURRENT)
        return X86_ELF_INVALID_OBJECT;
    if (get_u16(data, 52) != 64 || get_u16(data, 58) != 64)
        return X86_ELF_INVALID_OBJECT;
    uint64_t shoff = get_u64(data, 40);
    uint16_t shnum = get_u16(data, 60);
    uint16_t shstrndx = get_u16(data, 62);
    if (!shnum || shstrndx >= shnum)
        return X86_ELF_INVALID_OBJECT;
    if (shoff > size || (uint64_t)shnum * 64 > size - (size_t)shoff)
        return X86_ELF_INVALID_OBJECT;
    size_t shstr_offset = 0;
    size_t shstr_size = 0;
    size_t symtab_index = SIZE_MAX;
    size_t symtab_offset = 0;
    size_t symtab_size = 0;
    size_t text_index = SIZE_MAX;
    size_t text_size = 0;
    for (size_t i = 0; i < shnum; i++){
        size_t base = (size_t)shoff + i * 64;
        uint32_t type = get_u32(data, base + 4);
        uint64_t offset = get_u64(data, base + 24);
        uint64_t ssize = get_u64(data, base + 32);
        uint64_t align = get_u64(data, base + 48);
        if (type != SHT_NULL){
            if (offset > size || ssize > size - (size_t)offset)
                return X86_ELF_INVALID_OBJECT;
            if (align && (align & (align - 1)) == 0 && offset % align != 0)
                return X86_ELF_INVALID_OBJECT;
        }
        if (i == shstrndx){
            shstr_offset = (size_t)offset;
            shstr_size = (size_t)ssize;
        }
        if (type == SHT_SYMTAB && symtab_index == SIZE_MAX){
            symtab_index = i;
            symtab_offset = (size_t)offset;
            symtab_size = (size_t)ssize;
        }
    }
    if (symtab_index == SIZE_MAX || !shstr_size)
        return X86_ELF_INVALID_OBJECT;
    for (size_t i = 0; i < shnum; i++){
        size_t base = (size_t)shoff + i * 64;
        uint32_t name_off = get_u32(data, base);
        if (name_off >= shstr_size)
            return X86_ELF_INVALID_OBJECT;
        const char *name = (const char *)data + shstr_offset + name_off;
        size_t remaining = shstr_size - name_off;
        if (!memchr(name, '\0', remaining))
            return X86_ELF_INVALID_OBJECT;
        if (strcmp(name, ".text") == 0){
            text_index = i;
            text_size = (size_t)get_u64(data, base + 32);
        }
    }
    if (text_index == SIZE_MAX)
        return X86_ELF_INVALID_OBJECT;
    size_t symtab_base = (size_t)shoff + symtab_index * 64;
    if (get_u64(data, symtab_base + 56) != 24)
        return X86_ELF_INVALID_OBJECT;
    uint32_t symtab_link = get_u32(data, symtab_base + 40);
    if (symtab_link >= shnum)
        return X86_ELF_INVALID_OBJECT;
    size_t strtab_base = (size_t)shoff + symtab_link * 64;
    if (get_u32(data, strtab_base + 4) != SHT_STRTAB)
        return X86_ELF_INVALID_OBJECT;
    size_t strtab_offset = (size_t)get_u64(data, strtab_base + 24);
    size_t strtab_size = (size_t)get_u64(data, strtab_base + 32);
    if (symtab_size % 24 != 0)
        return X86_ELF_INVALID_OBJECT;
    size_t symbol_count = symtab_size / 24;
    uint32_t first_global = get_u32(data, symtab_base + 44);
    if (first_global > symbol_count)
        return X86_ELF_INVALID_OBJECT;
    for (size_t i = 0; i < symbol_count; i++){
        size_t base = symtab_offset + i * 24;
        uint32_t name_off = get_u32(data, base);
        uint16_t shndx = get_u16(data, base + 6);
        if (name_off >= strtab_size)
            return X86_ELF_INVALID_OBJECT;
        if (!memchr((const char *)data + strtab_offset + name_off, '\0', strtab_size - name_off))
            return X86_ELF_INVALID_OBJECT;
        if (shndx >= shnum && shndx < 0xff00)
            return X86_ELF_INVALID_OBJECT;
    }
    for (size_t i = 0; i < shnum; i++){
        size_t base = (size_t)shoff + i * 64;
        if (get_u32(data, base + 4) != SHT_RELA)
            continue;
        if (get_u64(data, base + 56) != 24)
            return X86_ELF_INVALID_OBJECT;
        if (get_u32(data, base + 40) != symtab_index || get_u32(data, base + 44) != text_index)
            return X86_ELF_INVALID_OBJECT;
        size_t rela_offset = (size_t)get_u64(data, base + 24);
        size_t rela_size = (size_t)get_u64(data, base + 32);
        if (rela_size % 24 != 0)
            return X86_ELF_INVALID_OBJECT;
        for (size_t off = rela_offset; off < rela_offset + rela_size; off += 24){
            uint64_t r_offset = get_u64(data, off);
            uint64_t r_info = get_u64(data, off + 8);
            uint32_t noll_index = (uint32_t)(r_info >> 32);
            uint32_t type = (uint32_t)r_info;
            if (noll_index >= symbol_count)
                return X86_ELF_INVALID_OBJECT;
            if (type != R_X86_64_PC32 && type != R_X86_64_PLT32)
                return X86_ELF_INVALID_OBJECT;
            if (r_offset > text_size || text_size - (size_t)r_offset < 4)
                return X86_ELF_INVALID_OBJECT;
        }
    }
    return X86_ELF_OK;
}
void x86_elf_free(uint8_t *data){
    free(data);
}
const char *x86_elf_status_string(X86ElfStatus status){
    switch (status){
    case X86_ELF_OK: return "ok";
    case X86_ELF_INVALID_MODULE: return "invalid module";
    case X86_ELF_INVALID_RELOCATION: return "invalid relocation";
    case X86_ELF_INVALID_OBJECT: return "invalid object";
    case X86_ELF_OVERFLOW: return "elf overflow";
    case X86_ELF_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}

X86ElfStatus x86_elf_write(const X86EmittedModule *emitted, const X86MachineModule *machine, uint8_t **out_data, size_t *out_size){
    return x86_elf_write_as(emitted, machine, NULL, out_data, out_size);
}
