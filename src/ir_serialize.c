/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "ir_serialize.h"
#include "ir_validate.h"
#define IR_FORMAT_VERSION 10u
#define IR_FORMAT_NULL_STRING UINT32_MAX
typedef struct {
    unsigned char *data;
    size_t length;
    size_t capacity;
    IrSerializeStatus status;
} Writer;
static void writer_bytes(Writer *writer, const void *bytes, size_t count){
    if (writer->status != IR_SER_OK)
        return;
    if (count > SIZE_MAX - writer->length - 1){
        writer->status = IR_SER_OUT_OF_MEMORY;
        return;
    }
    if (writer->length + count + 1 > writer->capacity){
        size_t capacity = writer->capacity ? writer->capacity : 256;
        while (capacity < writer->length + count + 1){
            if (capacity > SIZE_MAX / 2){
                capacity = writer->length + count + 1;
                break;
            }
            capacity *= 2;
        }
        unsigned char *next = realloc(writer->data, capacity);
        if (!next){
            writer->status = IR_SER_OUT_OF_MEMORY;
            return;
        }
        writer->data = next;
        writer->capacity = capacity;
    }
    memcpy(writer->data + writer->length, bytes, count);
    writer->length += count;
}
static void writer_u8(Writer *writer, unsigned char value){
    writer_bytes(writer, &value, 1);
}
static void writer_u32(Writer *writer, uint32_t value){
    unsigned char bytes[4];
    bytes[0] = (unsigned char)(value & 0xFFu);
    bytes[1] = (unsigned char)((value >> 8) & 0xFFu);
    bytes[2] = (unsigned char)((value >> 16) & 0xFFu);
    bytes[3] = (unsigned char)((value >> 24) & 0xFFu);
    writer_bytes(writer, bytes, sizeof(bytes));
}
static void writer_i32(Writer *writer, int32_t value){
    writer_u32(writer, (uint32_t)value);
}
static void writer_u64(Writer *writer, uint64_t value){
    unsigned char bytes[8];
    for (int i = 0; i < 8; i++)
        bytes[i] = (unsigned char)((value >> (8 * i)) & 0xFFu);
    writer_bytes(writer, bytes, sizeof(bytes));
}
static void writer_double(Writer *writer, double value){
    uint64_t bits = 0;
    memcpy(&bits, &value, sizeof(bits));
    writer_u64(writer, bits);
}
static void writer_count(Writer *writer, size_t count){
    if (count > UINT32_MAX){
        writer->status = IR_SER_INVALID_MODULE;
        return;
    }
    writer_u32(writer, (uint32_t)count);
}
static void writer_location(Writer *writer, size_t value){
    if (value > UINT32_MAX){
        writer->status = IR_SER_INVALID_MODULE;
        return;
    }
    writer_u32(writer, (uint32_t)value);
}
static void writer_string(Writer *writer, const char *text){
    if (!text){
        writer_u32(writer, IR_FORMAT_NULL_STRING);
        return;
    }
    size_t length = strlen(text);
    if (length >= IR_FORMAT_NULL_STRING){
        writer->status = IR_SER_INVALID_MODULE;
        return;
    }
    writer_u32(writer, (uint32_t)length);
    writer_bytes(writer, text, length);
}
static void writer_instruction(Writer *writer, const IrInstruction *instruction){
    writer_u8(writer, (unsigned char)instruction->op);
    writer_location(writer, instruction->line);
    writer_location(writer, instruction->column);
    writer_i32(writer, instruction->destination);
    writer_i32(writer, instruction->source1);
    writer_i32(writer, instruction->source2);
    writer_i32(writer, instruction->label);
    writer_i32(writer, instruction->variable_id);
    writer_i32(writer, instruction->function_id);
    writer_double(writer, instruction->constant_value);
    writer_i32(writer, instruction->unary_op);
    writer_i32(writer, instruction->binary_op);
    writer_u8(writer, instruction->is_bool ? 2 : instruction->is_int ? 1 : 0);
    writer_u8(writer, instruction->source_is_bool ? 2 : instruction->source_is_int ? 1 : 0);
    writer_u64(writer, (uint64_t)instruction->int_value);
    writer_u32(writer, (uint32_t)instruction->array_length);
    if (writer->status != IR_SER_OK)
        return;
    writer_string(writer, instruction->name);
    writer_count(writer, instruction->argument_count);
    if (writer->status != IR_SER_OK)
        return;
    for (size_t i = 0; i < instruction->argument_count; i++)
        writer_i32(writer, instruction->arguments[i]);
    for (size_t i = 0; i < instruction->argument_count; i++)
        writer_u32(writer, (uint32_t)(instruction->argument_sizes ? instruction->argument_sizes[i] : 0));
    for (size_t i = 0; i < instruction->argument_count * 2; i++)
        writer_i32(writer, instruction->argument_classes ? instruction->argument_classes[i] : 0);
    writer_u32(writer, (uint32_t)instruction->return_size);
    writer_i32(writer, instruction->return_classes[0]);
    writer_i32(writer, instruction->return_classes[1]);
    writer_u8(writer, instruction->return_memory ? 1 : 0);
    writer_u8(writer, instruction->const_int_exact ? 1 : 0);
}
static void writer_function(Writer *writer, const IrFunction *function){
    writer_i32(writer, function->id);
    writer_i32(writer, function->lexical_parent_id);
    writer_string(writer, function->name);
    writer_count(writer, function->parameter_count);
    if (writer->status != IR_SER_OK)
        return;
    for (size_t i = 0; i < function->parameter_count; i++){
        writer_string(writer, function->parameters[i]);
        writer_i32(writer, function->parameter_ids[i]);
    }
    writer_count(writer, function->capture_count);
    if (writer->status != IR_SER_OK)
        return;
    for (size_t i = 0; i < function->capture_count; i++){
        writer_i32(writer, function->captures[i].local_id);
        writer_i32(writer, function->captures[i].function_id);
        writer_i32(writer, function->captures[i].variable_id);
        writer_i32(writer, function->captures[i].is_int);
        writer_i32(writer, function->captures[i].is_bool);
    }
    writer_count(writer, function->instruction_count);
    if (writer->status != IR_SER_OK)
        return;
    for (size_t i = 0; i < function->instruction_count; i++)
        writer_instruction(writer, &function->instructions[i]);
    writer_u32(writer, (uint32_t)function->return_size);
    writer_u8(writer, function->return_is_aggregate ? 1 : 0);
    for (size_t i = 0; i < function->parameter_count; i++)
        writer_u32(writer, (uint32_t)(function->parameter_sizes ? function->parameter_sizes[i] : 0));
    for (size_t i = 0; i < function->parameter_count; i++)
        writer_i32(writer, function->parameter_kinds ? function->parameter_kinds[i] : 0);
}
IrSerializeStatus ir_serialize(const IrModule *module, unsigned char **out_data, size_t *out_size){
    if (out_data)
        *out_data = NULL;
    if (out_size)
        *out_size = 0;
    if (!module || !out_data || !out_size)
        return IR_SER_INVALID_MODULE;
    IrValidateStatus validated = ir_validate(module);
    if (validated == IR_VALID_OUT_OF_MEMORY)
        return IR_SER_OUT_OF_MEMORY;
    if (validated != IR_VALID_OK)
        return IR_SER_INVALID_MODULE;
    Writer writer;
    memset(&writer, 0, sizeof(writer));
    writer.status = IR_SER_OK;
    writer_bytes(&writer, "NOLL", 4);
    writer_u32(&writer, IR_FORMAT_VERSION);
    writer_count(&writer, module->function_count);
    for (size_t i = 0; writer.status == IR_SER_OK && i < module->function_count; i++)
        writer_function(&writer, &module->functions[i]);
    writer_count(&writer, module->string_count);
    for (size_t i = 0; writer.status == IR_SER_OK && i < module->string_count; i++){
        writer_u32(&writer, (uint32_t)module->string_lengths[i]);
        writer_bytes(&writer, module->strings[i], module->string_lengths[i]);
    }
    if (writer.status != IR_SER_OK){
        free(writer.data);
        return writer.status;
    }
    *out_data = writer.data;
    *out_size = writer.length;
    return IR_SER_OK;
}
void ir_serialize_free(unsigned char *data){
    free(data);
}
typedef struct {
    const unsigned char *data;
    size_t size;
    size_t pos;
    IrSerializeStatus status;
} Reader;
static int reader_bytes(Reader *reader, void *out, size_t count){
    if (reader->status != IR_SER_OK)
        return 0;
    if (count > reader->size - reader->pos){
        reader->status = IR_SER_INVALID_DATA;
        return 0;
    }
    memcpy(out, reader->data + reader->pos, count);
    reader->pos += count;
    return 1;
}
static uint32_t reader_u32(Reader *reader){
    unsigned char bytes[4];
    if (!reader_bytes(reader, bytes, sizeof(bytes)))
        return 0;
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}
static int32_t reader_i32(Reader *reader){
    return (int32_t)reader_u32(reader);
}
static uint64_t reader_u64(Reader *reader){
    unsigned char bytes[8];
    uint64_t value = 0;
    if (!reader_bytes(reader, bytes, sizeof(bytes)))
        return 0;
    for (int i = 0; i < 8; i++)
        value |= (uint64_t)bytes[i] << (8 * i);
    return value;
}
static uint32_t reader_count(Reader *reader, uint32_t limit, size_t minimum_bytes){
    uint32_t value = reader_u32(reader);
    if (reader->status != IR_SER_OK)
        return 0;
    if (value > limit || (minimum_bytes && value > (reader->size - reader->pos) / minimum_bytes)){
        reader->status = IR_SER_INVALID_DATA;
        return 0;
    }
    return value;
}
static char *reader_string(Reader *reader){
    uint32_t length = reader_u32(reader);
    if (reader->status != IR_SER_OK)
        return NULL;
    if (length == IR_FORMAT_NULL_STRING)
        return NULL;
    if (length > 1048576u){
        reader->status = IR_SER_INVALID_DATA;
        return NULL;
    }
    char *text = malloc((size_t)length + 1);
    if (!text){
        reader->status = IR_SER_OUT_OF_MEMORY;
        return NULL;
    }
    if (!reader_bytes(reader, text, length)){
        free(text);
        return NULL;
    }
    text[length] = '\0';
    return text;
}
static void reader_instruction(Reader *reader, IrInstruction *instruction){
    unsigned char opcode = 0;
    if (!reader_bytes(reader, &opcode, 1) || opcode > IR_STR_ADDR){
        if (reader->status == IR_SER_OK)
            reader->status = IR_SER_INVALID_DATA;
        return;
    }
    instruction->op = (IrOp)opcode;
    instruction->line = reader_u32(reader);
    instruction->column = reader_u32(reader);
    instruction->destination = reader_i32(reader);
    instruction->source1 = reader_i32(reader);
    instruction->source2 = reader_i32(reader);
    instruction->label = reader_i32(reader);
    instruction->variable_id = reader_i32(reader);
    instruction->function_id = reader_i32(reader);
    uint64_t bits = reader_u64(reader);
    memcpy(&instruction->constant_value, &bits, sizeof(bits));
    instruction->unary_op = (UnaryOp)reader_i32(reader);
    instruction->binary_op = (BinaryOp)reader_i32(reader);
    {
        unsigned char kind_flags[2];
        if (!reader_bytes(reader, kind_flags, sizeof(kind_flags)))
            return;
        if (kind_flags[0] > 2 || kind_flags[1] > 2){
            reader->status = IR_SER_INVALID_DATA;
            return;
        }
        instruction->is_int = kind_flags[0] == 1;
        instruction->is_bool = kind_flags[0] == 2;
        instruction->source_is_int = kind_flags[1] == 1;
        instruction->source_is_bool = kind_flags[1] == 2;
    }
    instruction->int_value = (int64_t)reader_u64(reader);
    instruction->array_length = reader_u32(reader);
    if (reader->status == IR_SER_OK && instruction->array_length > 1000000u)
        reader->status = IR_SER_INVALID_DATA;
    instruction->name = reader_string(reader);
    if (reader->status != IR_SER_OK)
        return;
    instruction->argument_count = reader_count(reader, 100000u, 4);
    if (reader->status != IR_SER_OK)
        return;
    if (instruction->argument_count > SIZE_MAX / sizeof(*instruction->arguments)){
        reader->status = IR_SER_OUT_OF_MEMORY;
        return;
    }
    if (instruction->argument_count){
        instruction->arguments = malloc(instruction->argument_count * sizeof(*instruction->arguments));
        if (!instruction->arguments){
            reader->status = IR_SER_OUT_OF_MEMORY;
            return;
        }
    }
    for (size_t i = 0; i < instruction->argument_count; i++)
        instruction->arguments[i] = reader_i32(reader);
    if (reader->status == IR_SER_OK && instruction->argument_count){
        instruction->argument_sizes = calloc(instruction->argument_count, sizeof(*instruction->argument_sizes));
        instruction->argument_classes = calloc(instruction->argument_count * 2, sizeof(*instruction->argument_classes));
        if (!instruction->argument_sizes || !instruction->argument_classes){
            reader->status = IR_SER_OUT_OF_MEMORY;
            return;
        }
        for (size_t i = 0; i < instruction->argument_count; i++){
            instruction->argument_sizes[i] = reader_u32(reader);
            if (instruction->argument_sizes[i] > 1000000u){
                reader->status = IR_SER_INVALID_DATA;
                return;
            }
        }
        for (size_t i = 0; i < instruction->argument_count * 2; i++){
            instruction->argument_classes[i] = reader_i32(reader);
            if (instruction->argument_classes[i] < 0 || instruction->argument_classes[i] > 4){
                reader->status = IR_SER_INVALID_DATA;
                return;
            }
        }
    }
    instruction->return_size = reader_u32(reader);
    instruction->return_classes[0] = reader_i32(reader);
    instruction->return_classes[1] = reader_i32(reader);
    {
        unsigned char memory_flag = 0;
        if (!reader_bytes(reader, &memory_flag, 1))
            return;
        if (memory_flag > 1){
            reader->status = IR_SER_INVALID_DATA;
            return;
        }
        instruction->return_memory = memory_flag;
    }
    {
        unsigned char exact_flag = 0;
        if (!reader_bytes(reader, &exact_flag, 1))
            return;
        if (exact_flag > 1){
            reader->status = IR_SER_INVALID_DATA;
            return;
        }
        instruction->const_int_exact = exact_flag;
    }
    if (reader->status == IR_SER_OK && instruction->return_size > 1000000u)
        reader->status = IR_SER_INVALID_DATA;
}
static void reader_function(Reader *reader, IrFunction *function){
    function->id = reader_i32(reader);
    function->lexical_parent_id = reader_i32(reader);
    function->name = reader_string(reader);
    function->parameter_count = reader_count(reader, 100000u, 8);
    if (!function->parameter_count && reader->status == IR_SER_OK){
        /* zero parameters needs no arrays */
    } else if (reader->status == IR_SER_OK){
        function->parameters = calloc(function->parameter_count, sizeof(*function->parameters));
        function->parameter_ids = malloc(function->parameter_count * sizeof(*function->parameter_ids));
        if (!function->parameters || !function->parameter_ids){
            reader->status = IR_SER_OUT_OF_MEMORY;
            return;
        }
        for (size_t i = 0; i < function->parameter_count; i++){
            function->parameters[i] = reader_string(reader);
            function->parameter_ids[i] = reader_i32(reader);
            if (reader->status != IR_SER_OK)
                return;
        }
    }
    function->capture_count = reader_count(reader, 100000u, 20);
    if (function->capture_count && reader->status == IR_SER_OK){
        function->captures = malloc(function->capture_count * sizeof(*function->captures));
        if (!function->captures){
            reader->status = IR_SER_OUT_OF_MEMORY;
            return;
        }
        for (size_t i = 0; i < function->capture_count; i++){
            function->captures[i].local_id = reader_i32(reader);
            function->captures[i].function_id = reader_i32(reader);
            function->captures[i].variable_id = reader_i32(reader);
            function->captures[i].is_int = reader_i32(reader);
            function->captures[i].is_bool = reader_i32(reader);
            if ((function->captures[i].is_int != 0 && function->captures[i].is_int != 1) ||
                (function->captures[i].is_bool != 0 && function->captures[i].is_bool != 1) ||
                (function->captures[i].is_int && function->captures[i].is_bool))
                reader->status = IR_SER_INVALID_DATA;
        }
    }
    function->instruction_count = reader_count(reader, 1000000u, 84);
    if (!function->instruction_count || reader->status != IR_SER_OK)
        return;
    function->instructions = calloc(function->instruction_count, sizeof(*function->instructions));
    if (!function->instructions){
        reader->status = IR_SER_OUT_OF_MEMORY;
        return;
    }
    for (size_t i = 0; i < function->instruction_count; i++)
        reader_instruction(reader, &function->instructions[i]);
    if (reader->status != IR_SER_OK)
        return;
    function->return_size = reader_u32(reader);
    {
        unsigned char agg_flag = 0;
        if (!reader_bytes(reader, &agg_flag, 1))
            return;
        if (agg_flag > 1){
            reader->status = IR_SER_INVALID_DATA;
            return;
        }
        function->return_is_aggregate = agg_flag;
    }
    if (function->parameter_count){
        function->parameter_sizes = calloc(function->parameter_count, sizeof(*function->parameter_sizes));
        if (!function->parameter_sizes){
            reader->status = IR_SER_OUT_OF_MEMORY;
            return;
        }
        for (size_t i = 0; i < function->parameter_count; i++){
            function->parameter_sizes[i] = reader_u32(reader);
            if (function->parameter_sizes[i] > 1000000u)
                reader->status = IR_SER_INVALID_DATA;
        }
        function->parameter_kinds = calloc(function->parameter_count, sizeof(*function->parameter_kinds));
        if (!function->parameter_kinds){
            reader->status = IR_SER_OUT_OF_MEMORY;
            return;
        }
        for (size_t i = 0; i < function->parameter_count; i++){
            function->parameter_kinds[i] = reader_i32(reader);
            if (function->parameter_kinds[i] < 0 || function->parameter_kinds[i] > 2)
                reader->status = IR_SER_INVALID_DATA;
        }
    }
}
IrSerializeStatus ir_deserialize(const unsigned char *data, size_t size, IrModule **out_module){
    if (out_module)
        *out_module = NULL;
    if (!data || !out_module)
        return IR_SER_INVALID_BUFFER;
    if (size < 4)
        return IR_SER_INVALID_DATA;
    if (memcmp(data, "NOLL", 4) != 0)
        return IR_SER_INVALID_DATA;
    if (size < 8)
        return IR_SER_INVALID_DATA;
    uint32_t version = (uint32_t)data[4] | ((uint32_t)data[5] << 8) | ((uint32_t)data[6] << 16) | ((uint32_t)data[7] << 24);
    if (version != IR_FORMAT_VERSION)
        return IR_SER_UNSUPPORTED_VERSION;
    Reader reader;
    memset(&reader, 0, sizeof(reader));
    reader.data = data;
    reader.size = size;
    reader.pos = 8;
    reader.status = IR_SER_OK;
    uint32_t function_count = reader_count(&reader, 100000u, 24);
    if (reader.status != IR_SER_OK)
        return reader.status;
    IrModule *module = ir_module_new();
    if (!module)
        return IR_SER_OUT_OF_MEMORY;
    if (function_count){
        module->functions = calloc(function_count, sizeof(*module->functions));
        if (!module->functions){
            ir_module_free(module);
            return IR_SER_OUT_OF_MEMORY;
        }
        module->function_count = function_count;
    }
    for (size_t i = 0; i < function_count; i++){
        reader_function(&reader, &module->functions[i]);
        if (reader.status != IR_SER_OK){
            ir_module_free(module);
            return reader.status;
        }
    }
    {
        uint32_t string_count = reader_count(&reader, 100000u, 4);
        if (reader.status != IR_SER_OK){
            ir_module_free(module);
            return reader.status;
        }
        if (string_count){
            module->strings = calloc(string_count, sizeof(*module->strings));
            module->string_lengths = calloc(string_count, sizeof(*module->string_lengths));
            if (!module->strings || !module->string_lengths){
                ir_module_free(module);
                return IR_SER_OUT_OF_MEMORY;
            }
            module->string_count = string_count;
            for (size_t i = 0; i < string_count; i++){
                uint32_t length = reader_u32(&reader);
                if (reader.status != IR_SER_OK || length > 1048576u){
                    ir_module_free(module);
                    return reader.status != IR_SER_OK ? reader.status : IR_SER_INVALID_DATA;
                }
                module->strings[i] = malloc((size_t)length + 1);
                if (!module->strings[i]){
                    ir_module_free(module);
                    return IR_SER_OUT_OF_MEMORY;
                }
                if (!reader_bytes(&reader, module->strings[i], length)){
                    ir_module_free(module);
                    return reader.status;
                }
                module->strings[i][length] = '\0';
                module->string_lengths[i] = length;
            }
        }
    }
    if (reader.pos != reader.size){
        ir_module_free(module);
        return IR_SER_INVALID_DATA;
    }
    IrValidateStatus validated = ir_validate(module);
    if (validated == IR_VALID_OUT_OF_MEMORY){
        ir_module_free(module);
        return IR_SER_OUT_OF_MEMORY;
    }
    if (validated != IR_VALID_OK){
        ir_module_free(module);
        return IR_SER_INVALID_DATA;
    }
    *out_module = module;
    return IR_SER_OK;
}
const char *ir_serialize_status_string(IrSerializeStatus status){
    switch (status){
    case IR_SER_OK: return "ok";
    case IR_SER_INVALID_MODULE: return "invalid module";
    case IR_SER_INVALID_BUFFER: return "invalid buffer";
    case IR_SER_UNSUPPORTED_VERSION: return "unsupported version";
    case IR_SER_INVALID_DATA: return "invalid data";
    case IR_SER_OUT_OF_MEMORY: return "out of memory";
    }
    return "invalid module";
}
