#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "parser.h"
#include "tokenizer.h"
#include "ast.h"
#include "ir.h"
#include "ir_lower.h"
#include "ir_interpreter.h"
#include "ir_serialize.h"
static Stmt *parse_stmt(const char *source){
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Stmt *stmt = parser_parse_statement(&parser);
    assert(stmt != NULL);
    assert(parser.current.kind == TOKEN_EOF);
    return stmt;
}
static IrModule *lower_ok(const char *source){
    Stmt *stmt = parse_stmt(source);
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    stmt_free(stmt);
    return module;
}
static unsigned char *serialize_ok(const IrModule *module, size_t *size_out){
    unsigned char *data = NULL;
    size_t size = 0;
    assert(ir_serialize(module, &data, &size) == IR_SER_OK);
    if (size_out)
        *size_out = size;
    return data;
}
static IrModule *roundtrip(const IrModule *module){
    unsigned char *data = NULL;
    size_t size = 0;
    assert(ir_serialize(module, &data, &size) == IR_SER_OK);
    IrModule *copy = NULL;
    assert(ir_deserialize(data, size, &copy) == IR_SER_OK);
    assert(copy != NULL);
    ir_serialize_free(data);
    return copy;
}
static void assert_bytes_equal_roundtrip(const IrModule *module){
    unsigned char *first = NULL;
    size_t first_size = 0;
    assert(ir_serialize(module, &first, &first_size) == IR_SER_OK);
    unsigned char *second = NULL;
    size_t second_size = 0;
    assert(ir_serialize(module, &second, &second_size) == IR_SER_OK);
    assert(first_size == second_size && memcmp(first, second, first_size) == 0);
    IrModule *copy = NULL;
    assert(ir_deserialize(first, first_size, &copy) == IR_SER_OK);
    unsigned char *third = NULL;
    size_t third_size = 0;
    assert(ir_serialize(copy, &third, &third_size) == IR_SER_OK);
    assert(third_size == first_size && memcmp(first, third, first_size) == 0);
    ir_module_free(copy);
    ir_serialize_free(first);
    ir_serialize_free(second);
    ir_serialize_free(third);
}
static void test_empty_module(void){
    IrModule *module = ir_module_new();
    assert(module != NULL);
    assert_bytes_equal_roundtrip(module);
    IrModule *copy = roundtrip(module);
    assert(copy->function_count == 0);
    ir_module_free(copy);
    ir_module_free(module);
}
static void test_simple_roundtrip_execution(void){
    IrModule *module = lower_ok("{ let x = 10; let y = 20; let z = x + y * 2; z }");
    assert_bytes_equal_roundtrip(module);
    IrModule *copy = roundtrip(module);
    double before = 0.0;
    double after = 0.0;
    assert(ir_interpret(module, &before) == IR_INTERPRETER_OK);
    assert(ir_interpret(copy, &after) == IR_INTERPRETER_OK);
    assert(before == 50.0 && after == 50.0);
    ir_module_free(module);
    ir_module_free(copy);
}
static void test_every_opcode_roundtrip(void){
    IrModule *module = lower_ok("{ fn f(x) { if (x > 0) { return x + 1 } return -x } let a = f(10); let b = a; b = b + 1; let i = 0; while (i < 2) { i = i + 1 } let c = !false && true || false; c }");
    const IrOp opcodes[] = {
        IR_CONST, IR_LOAD, IR_STORE, IR_UNARY, IR_BINARY, IR_CALL,
        IR_LABEL, IR_JUMP, IR_BRANCH, IR_RETURN, IR_MOV, IR_DECLARE
    };
    for (size_t o = 0; o < sizeof(opcodes) / sizeof(opcodes[0]); o++){
        int found = 0;
        for (size_t f = 0; f < module->function_count; f++){
            for (size_t i = 0; i < module->functions[f].instruction_count; i++){
                if (module->functions[f].instructions[i].op == opcodes[o])
                    found = 1;
            }
        }
        assert(found);
    }
    assert_bytes_equal_roundtrip(module);
    IrModule *copy = roundtrip(module);
    double before = 0.0;
    double after = 0.0;
    assert(ir_interpret(module, &before) == IR_INTERPRETER_OK);
    assert(ir_interpret(copy, &after) == IR_INTERPRETER_OK);
    assert(before == after);
    ir_module_free(module);
    ir_module_free(copy);
}
static void test_recursive_and_capture_roundtrip(void){
    IrModule *module = lower_ok("{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } let c = 0; fn inc() { c = c + 1; return c } fact(5) * 10 + inc() + inc() }");
    assert_bytes_equal_roundtrip(module);
    IrModule *copy = roundtrip(module);
    double before = 0.0;
    double after = 0.0;
    assert(ir_interpret(module, &before) == IR_INTERPRETER_OK);
    assert(ir_interpret(copy, &after) == IR_INTERPRETER_OK);
    assert(before == 1203.0 && after == 1203.0);
    ir_module_free(module);
    ir_module_free(copy);
}
static void test_locations_preserved(void){
    IrModule *module = lower_ok("{ let x = 1\nx + 1 }");
    IrModule *copy = roundtrip(module);
    assert(copy->function_count == module->function_count);
    for (size_t f = 0; f < module->function_count; f++){
        assert(copy->functions[f].instruction_count == module->functions[f].instruction_count);
        for (size_t i = 0; i < module->functions[f].instruction_count; i++){
            assert(copy->functions[f].instructions[i].line == module->functions[f].instructions[i].line);
            assert(copy->functions[f].instructions[i].column == module->functions[f].instructions[i].column);
        }
    }
    int saw_second_line = 0;
    for (size_t i = 0; i < copy->functions[0].instruction_count; i++){
        if (copy->functions[0].instructions[i].line == 2)
            saw_second_line = 1;
    }
    assert(saw_second_line);
    ir_module_free(module);
    ir_module_free(copy);
}
static void test_truncated_buffers(void){
    IrModule *module = lower_ok("{ let x = 42; x }");
    size_t size = 0;
    unsigned char *data = serialize_ok(module, &size);
    for (size_t cut = 0; cut < size; cut++){
        IrModule *copy = (IrModule *)1;
        assert(ir_deserialize(data, cut, &copy) != IR_SER_OK);
        assert(copy == NULL);
    }
    ir_serialize_free(data);
    ir_module_free(module);
}
static void test_bad_magic_version_and_trailing(void){
    IrModule *module = lower_ok("42");
    size_t size = 0;
    unsigned char *data = serialize_ok(module, &size);
    IrModule *copy = (IrModule *)1;
    data[0] = 'X';
    assert(ir_deserialize(data, size, &copy) == IR_SER_INVALID_DATA);
    assert(copy == NULL);
    data[0] = 'N';
    data[4] = 99;
    copy = (IrModule *)1;
    assert(ir_deserialize(data, size, &copy) == IR_SER_UNSUPPORTED_VERSION);
    assert(copy == NULL);
    data[4] = 10;
    unsigned char *with_trailing = malloc(size + 1);
    assert(with_trailing != NULL);
    memcpy(with_trailing, data, size);
    with_trailing[size] = 0xFF;
    copy = (IrModule *)1;
    assert(ir_deserialize(with_trailing, size + 1, &copy) == IR_SER_INVALID_DATA);
    assert(copy == NULL);
    free(with_trailing);
    ir_serialize_free(data);
    ir_module_free(module);
}
static void test_invalid_counts_and_opcode(void){
    IrModule *module = lower_ok("42");
    size_t size = 0;
    unsigned char *good = serialize_ok(module, &size);
    unsigned char *bad = malloc(size);
    assert(bad != NULL);
    memcpy(bad, good, size);
    bad[8] = 0xFF; bad[9] = 0xFF; bad[10] = 0xFF; bad[11] = 0xFF;
    IrModule *copy = (IrModule *)1;
    assert(ir_deserialize(bad, size, &copy) == IR_SER_INVALID_DATA);
    assert(copy == NULL);
    memcpy(bad, good, size);
    bad[20] = 0xFF; bad[21] = 0xFF; bad[22] = 0x00; bad[23] = 0x00;
    copy = (IrModule *)1;
    assert(ir_deserialize(bad, size, &copy) == IR_SER_INVALID_DATA);
    assert(copy == NULL);
    memcpy(bad, good, size);
    bad[40] = 99;
    copy = (IrModule *)1;
    assert(ir_deserialize(bad, size, &copy) == IR_SER_INVALID_DATA);
    assert(copy == NULL);
    free(bad);
    ir_serialize_free(good);
    ir_module_free(module);
}
static void test_serialize_invalid_inputs(void){
    unsigned char *data = (unsigned char *)1;
    size_t size = 99;
    assert(ir_serialize(NULL, &data, &size) == IR_SER_INVALID_MODULE);
    assert(data == NULL && size == 0);
    IrModule *module = lower_ok("if (true) { 1 } else { 2 }");
    int first_label = -1;
    for (size_t i = 0; i < module->functions[0].instruction_count; i++){
        if (module->functions[0].instructions[i].op == IR_LABEL){
            if (first_label < 0)
                first_label = module->functions[0].instructions[i].label;
            else
                module->functions[0].instructions[i].label = first_label;
        }
    }
    data = (unsigned char *)1;
    size = 99;
    assert(ir_serialize(module, &data, &size) == IR_SER_INVALID_MODULE);
    assert(data == NULL && size == 0);
    ir_module_free(module);
    assert(strcmp(ir_serialize_status_string(IR_SER_UNSUPPORTED_VERSION), "unsupported version") == 0);
    assert(ir_serialize_status_string((IrSerializeStatus)999) != NULL);
}
static void test_fuzz_malformed_buffers(void){
    IrModule *module = lower_ok("{ let x = 40; let y = 2; x + y }");
    size_t size = 0;
    unsigned char *good = serialize_ok(module, &size);
    unsigned int state = 67890u;
    unsigned char *buffer = malloc(size);
    assert(buffer != NULL);
    for (int iter = 0; iter < 1000; iter++){
        memcpy(buffer, good, size);
        int mutations = 1 + (int)(state % 4);
        for (int m = 0; m < mutations; m++){
            state = state * 1664525u + 1013904223u;
            size_t at = (state >> 16) % size;
            buffer[at] = (unsigned char)(state >> 8);
        }
        IrModule *copy = NULL;
        IrSerializeStatus status = ir_deserialize(buffer, size, &copy);
        if (status == IR_SER_OK){
            assert(copy != NULL);
            ir_module_free(copy);
        } else {
            assert(copy == NULL);
        }
    }
    free(buffer);
    ir_serialize_free(good);
    ir_module_free(module);
}
static void test_large_module_roundtrip(void){
    char source[8192];
    strcpy(source, "{ ");
    for (int i = 0; i < 100; i++){
        char part[64];
        snprintf(part, sizeof(part), "fn f%d() { return %d } ", i, i);
        strcat(source, part);
    }
    for (int i = 0; i < 100; i++){
        char part[32];
        snprintf(part, sizeof(part), "%sf%d()", i ? " + " : "", i);
        strcat(source, part);
    }
    strcat(source, " }");
    IrModule *module = lower_ok(source);
    assert(module->function_count == 101);
    assert_bytes_equal_roundtrip(module);
    IrModule *copy = roundtrip(module);
    double before = 0.0;
    double after = 0.0;
    assert(ir_interpret(module, &before) == IR_INTERPRETER_OK);
    assert(ir_interpret(copy, &after) == IR_INTERPRETER_OK);
    assert(before == 4950.0 && after == 4950.0);
    ir_module_free(module);
    ir_module_free(copy);
}
static void test_inputs_unchanged(void){
    IrModule *module = lower_ok("{ let x = 40; x + 2 }");
    char before[8192];
    FILE *file = tmpfile();
    assert(file != NULL);
    ir_print(file, module);
    rewind(file);
    size_t length = fread(before, 1, sizeof(before) - 1, file);
    before[length] = '\0';
    fclose(file);
    size_t size = 0;
    unsigned char *data = serialize_ok(module, &size);
    unsigned char *snapshot = malloc(size);
    assert(snapshot != NULL);
    memcpy(snapshot, data, size);
    IrModule *copy = NULL;
    assert(ir_deserialize(data, size, &copy) == IR_SER_OK);
    assert(memcmp(snapshot, data, size) == 0);
    char after[8192];
    file = tmpfile();
    assert(file != NULL);
    ir_print(file, module);
    rewind(file);
    length = fread(after, 1, sizeof(after) - 1, file);
    after[length] = '\0';
    fclose(file);
    assert(strcmp(before, after) == 0);
    free(snapshot);
    ir_serialize_free(data);
    ir_module_free(copy);
    ir_module_free(module);
}
int main(void){
    test_empty_module();
    test_simple_roundtrip_execution();
    test_every_opcode_roundtrip();
    test_recursive_and_capture_roundtrip();
    test_locations_preserved();
    test_truncated_buffers();
    test_bad_magic_version_and_trailing();
    test_invalid_counts_and_opcode();
    test_serialize_invalid_inputs();
    test_fuzz_malformed_buffers();
    test_large_module_roundtrip();
    test_inputs_unchanged();
    puts("ir serialization tests passed");
    return 0;
}
