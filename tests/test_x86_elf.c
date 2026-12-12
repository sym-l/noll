#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) && defined(__linux__)
#include <dlfcn.h>
#include <unistd.h>
#endif
#include "parser.h"
#include "tokenizer.h"
#include "ast.h"
#include "ir.h"
#include "ir_lower.h"
#include "mir.h"
#include "mir_alloc.h"
#include "mir_lower.h"
#include "mir_rewrite.h"
#include "x86_target.h"
#include "x86_mir.h"
#include "x86_select.h"
#include "x86_frame.h"
#include "x86_abi.h"
#include "x86_emit.h"
#include "x86_elf.h"
static MirModule *lower_mir(const char *source){
    Lexer lexer;
    Parser parser;
    lexer_init(&lexer, source);
    parser_init(&parser, &lexer);
    Stmt *stmt = parser_parse_statement(&parser);
    assert(stmt != NULL);
    assert(parser.current.kind == TOKEN_EOF);
    IrModule *module = NULL;
    assert(ir_lower_statement(stmt, &module) == IR_LOWER_OK);
    stmt_free(stmt);
    MirModule *mir = NULL;
    assert(mir_lower(module, &mir) == MIR_LOWER_OK);
    ir_module_free(module);
    return mir;
}
typedef struct {
    MirModule *mir;
    X86MachineModule *machine;
    X86EmittedModule *emitted;
    uint8_t *elf;
    size_t elf_size;
} Pipeline;
static Pipeline run_pipeline(const char *source){
    Pipeline out;
    memset(&out, 0, sizeof(out));
    out.mir = lower_mir(source);
    MirPhysicalRegister pool_regs[] = {{X86_RCX, MIR_VALUE_INT}, {X86_RSI, MIR_VALUE_INT}, {X86_XMM1, MIR_VALUE_FLOAT}, {X86_XMM2, MIR_VALUE_FLOAT}, {X86_XMM3, MIR_VALUE_FLOAT}};
    MirRegisterPool pool = {pool_regs, 5};
    MirAllocation *allocation = NULL;
    assert(mir_allocate(out.mir, &pool, &allocation) == MIR_ALLOC_OK);
    MirAllocatedModule *allocated = NULL;
    assert(mir_rewrite_allocate(out.mir, &pool, allocation, &allocated) == MIR_REWRITE_OK);
    assert(x86_select_module(allocated, &pool, &out.machine) == X86_SELECT_OK);
    mir_allocated_free(allocated);
    mir_allocation_free(allocation);
    assert(x86_frame_apply(out.machine) == X86_FRAME_OK);
    assert(x86_abi_apply(out.machine) == X86_ABI_OK);
    assert(x86_emit_module(out.machine, &out.emitted) == X86_EMIT_OK);
    assert(x86_elf_write(out.emitted, out.machine, &out.elf, &out.elf_size) == X86_ELF_OK);
    assert(x86_elf_validate(out.elf, out.elf_size) == X86_ELF_OK);
    return out;
}
static void pipeline_free(Pipeline *pipeline){
    x86_elf_free(pipeline->elf);
    x86_emitted_free(pipeline->emitted);
    x86_machine_free(pipeline->machine);
    mir_module_free(pipeline->mir);
}
static void tmp_path(char *buffer, size_t capacity, const char *name){
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0])
        dir = "/tmp";
    snprintf(buffer, capacity, "%s/%s", dir, name);
}
static int write_file(const char *path, const uint8_t *data, size_t size){
    FILE *file = fopen(path, "wb");
    if (!file)
        return 0;
    size_t written = fwrite(data, 1, size, file);
    fclose(file);
    return written == size;
}
static int file_contains(const char *path, const char *needle){
    FILE *file = fopen(path, "rb");
    if (!file)
        return 0;
    char buffer[65536];
    size_t length = fread(buffer, 1, sizeof(buffer) - 1, file);
    buffer[length] = '\0';
    fclose(file);
    return strstr(buffer, needle) != NULL;
}
static void test_minimal_object(void){
    X86EmittedModule *emitted = calloc(1, sizeof(*emitted));
    assert(emitted != NULL);
    X86MachineModule *machine = calloc(1, sizeof(*machine));
    assert(machine != NULL);
    uint8_t *data = NULL;
    size_t size = 0;
    assert(x86_elf_write(emitted, machine, &data, &size) == X86_ELF_OK);
    assert(x86_elf_validate(data, size) == X86_ELF_OK);
    assert(size >= 64);
    assert(data[0] == 0x7F && data[1] == 'E' && data[4] == 2 && data[5] == 1);
    char path[512];
    char out_path[512];
    tmp_path(path, sizeof(path), "noll_elf_empty.o");
    tmp_path(out_path, sizeof(out_path), "noll_elf_empty.txt");
    assert(write_file(path, data, size));
    char cmd[4096];
    snprintf(cmd, sizeof(cmd), "readelf -h -S %s > %s 2>&1", path, out_path);
    assert(system(cmd) == 0);
    assert(file_contains(out_path, "ELF64"));
    assert(file_contains(out_path, "X86-64"));
    assert(file_contains(out_path, ".note.GNU-stack"));
    assert(file_contains(out_path, ".symtab"));
    assert(file_contains(out_path, ".rela.text"));
    x86_elf_free(data);
    x86_emitted_free(emitted);
    x86_machine_free(machine);
}
static void test_single_and_multiple_functions(void){
    Pipeline pipeline = run_pipeline("{ let x = 10; let y = 20; x + y * 2 }");
    char path[512];
    char out_path[512];
    char cmd[4096];
    tmp_path(path, sizeof(path), "noll_elf_single.o");
    tmp_path(out_path, sizeof(out_path), "noll_elf_single.txt");
    assert(write_file(path, pipeline.elf, pipeline.elf_size));
    snprintf(cmd, sizeof(cmd), "readelf -h -S %s > %s 2>&1", path, out_path);
    assert(system(cmd) == 0);
    assert(file_contains(out_path, ".text"));
    assert(file_contains(out_path, ".rodata"));
    snprintf(cmd, sizeof(cmd), "readelf -s %s >> %s 2>&1", path, out_path);
    assert(system(cmd) == 0);
    assert(file_contains(out_path, "main"));
    assert(file_contains(out_path, "GLOBAL"));
    pipeline_free(&pipeline);
    pipeline = run_pipeline("{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(6) }");
    tmp_path(path, sizeof(path), "noll_elf_fact.o");
    tmp_path(out_path, sizeof(out_path), "noll_elf_fact.txt");
    assert(write_file(path, pipeline.elf, pipeline.elf_size));
    snprintf(cmd, sizeof(cmd), "readelf -r %s > %s 2>&1", path, out_path);
    assert(system(cmd) == 0);
    assert(file_contains(out_path, "R_X86_64"));
    assert(file_contains(out_path, "fact"));
    pipeline_free(&pipeline);
}
static void test_external_helper_and_constants(void){
    Pipeline pipeline = run_pipeline("{ pow(2, 10) + sqrt(49) }");
    char path[512];
    char out_path[512];
    char cmd[4096];
    tmp_path(path, sizeof(path), "noll_elf_pow.o");
    tmp_path(out_path, sizeof(out_path), "noll_elf_pow.txt");
    assert(write_file(path, pipeline.elf, pipeline.elf_size));
    snprintf(cmd, sizeof(cmd), "readelf -s -r %s > %s 2>&1", path, out_path);
    assert(system(cmd) == 0);
    assert(file_contains(out_path, "noll_pow"));
    assert(file_contains(out_path, "UND"));
    assert(file_contains(out_path, "R_X86_64_PLT32"));
    pipeline_free(&pipeline);
    pipeline = run_pipeline("{ let a = 1.5; let b = 2.25; a + b }");
    tmp_path(path, sizeof(path), "noll_elf_const.o");
    tmp_path(out_path, sizeof(out_path), "noll_elf_const.txt");
    assert(write_file(path, pipeline.elf, pipeline.elf_size));
    snprintf(cmd, sizeof(cmd), "readelf -r -x .rodata %s > %s 2>&1", path, out_path);
    assert(system(cmd) == 0);
    assert(file_contains(out_path, "R_X86_64_PC32"));
    assert(file_contains(out_path, ".rodata"));
    pipeline_free(&pipeline);
}
static void test_invalid_and_determinism(void){
    Pipeline pipeline = run_pipeline("{ let x = 10; x + 1 }");
    uint8_t *copy = malloc(pipeline.elf_size);
    assert(copy != NULL);
    assert(x86_elf_validate(pipeline.elf, pipeline.elf_size - 10) == X86_ELF_INVALID_OBJECT);
    memcpy(copy, pipeline.elf, pipeline.elf_size);
    copy[0] = 0;
    assert(x86_elf_validate(copy, pipeline.elf_size) == X86_ELF_INVALID_OBJECT);
    free(copy);
    uint8_t *again = NULL;
    size_t again_size = 0;
    assert(x86_elf_write(pipeline.emitted, pipeline.machine, &again, &again_size) == X86_ELF_OK);
    assert(again_size == pipeline.elf_size);
    assert(memcmp(again, pipeline.elf, pipeline.elf_size) == 0);
    x86_elf_free(again);
    pipeline.emitted->relocations[0].offset = 999999;
    uint8_t *bad = (uint8_t *)1;
    size_t bad_size = 0;
    assert(x86_elf_write(pipeline.emitted, pipeline.machine, &bad, &bad_size) == X86_ELF_INVALID_RELOCATION);
    assert(bad == NULL);
    pipeline_free(&pipeline);
    pipeline = run_pipeline("{ pow(2, 10) }");
    pipeline.emitted->relocations[0].type = 99;
    bad = (uint8_t *)1;
    assert(x86_elf_write(pipeline.emitted, pipeline.machine, &bad, &bad_size) == X86_ELF_INVALID_RELOCATION);
    assert(bad == NULL);
    pipeline.emitted->functions[0].offset = 16;
    pipeline.emitted->functions[0].size = SIZE_MAX;
    bad = (uint8_t *)1;
    assert(x86_elf_write(pipeline.emitted, pipeline.machine, &bad, &bad_size) == X86_ELF_OVERFLOW);
    assert(bad == NULL);
    pipeline_free(&pipeline);
    assert(x86_elf_write(NULL, NULL, &bad, &bad_size) == X86_ELF_INVALID_MODULE);
    assert(strcmp(x86_elf_status_string(X86_ELF_INVALID_RELOCATION), "invalid relocation") == 0);
}
#if defined(__x86_64__) && defined(__linux__)
static const char *runtime_source_path(void){
    if (access("runtime/noll_runtime.c", F_OK) == 0)
        return "runtime/noll_runtime.c";
    return "../runtime/noll_runtime.c";
}
typedef double (*DoubleFn)(void);
static void test_link_and_execute(void){
    char dir[512];
    const char *tmp = getenv("TMPDIR");
    snprintf(dir, sizeof(dir), "%s", tmp && tmp[0] ? tmp : "/tmp");
    char obj_path[512];
    char lib_path[512];
    char rt_obj[512];
    char rt_lib[512];
    char cmd[2048];
    const char *rt_src = runtime_source_path();
    snprintf(rt_obj, sizeof(rt_obj), "%.400s/noll_elf_runtime.o", dir);
    snprintf(rt_lib, sizeof(rt_lib), "%.400s/libnollruntime_test.a", dir);
    snprintf(cmd, sizeof(cmd), "cc -O2 -fPIC -std=c11 -c %s -o %s && ar rcs %s %s", rt_src, rt_obj, rt_lib, rt_obj);
    assert(system(cmd) == 0);
    Pipeline pipeline = run_pipeline("{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(6) }");
    snprintf(obj_path, sizeof(obj_path), "%.400s/noll_elf_fact_link.o", dir);
    snprintf(lib_path, sizeof(lib_path), "%.400s/noll_elf_fact.so", dir);
    assert(write_file(obj_path, pipeline.elf, pipeline.elf_size));
    snprintf(cmd, sizeof(cmd), "cc -shared %s %s -lm -o %s", obj_path, rt_lib, lib_path);
    assert(system(cmd) == 0);
    void *handle = dlopen(lib_path, RTLD_NOW);
    assert(handle != NULL);
    DoubleFn main_fn = NULL;
    { void *noll = dlsym(handle, "main"); memcpy(&main_fn, &noll, sizeof(main_fn)); }
    assert(main_fn != NULL);
    assert(main_fn() == 720.0);
    dlclose(handle);
    pipeline_free(&pipeline);
    pipeline = run_pipeline("{ pow(2, 10) }");
    snprintf(obj_path, sizeof(obj_path), "%.400s/noll_elf_pow_link.o", dir);
    assert(write_file(obj_path, pipeline.elf, pipeline.elf_size));
    snprintf(cmd, sizeof(cmd), "cc -shared %s %s -lm -o %s", obj_path, rt_lib, lib_path);
    assert(system(cmd) == 0);
    handle = dlopen(lib_path, RTLD_NOW);
    assert(handle != NULL);
    main_fn = NULL;
    { void *noll = dlsym(handle, "main"); memcpy(&main_fn, &noll, sizeof(main_fn)); }
    assert(main_fn != NULL);
    assert(main_fn() == 1024.0);
    dlclose(handle);
    snprintf(cmd, sizeof(cmd), "cc -shared %s -lm -o %s", obj_path, lib_path);
    assert(system(cmd) == 0);
    handle = dlopen(lib_path, RTLD_NOW);
    assert(handle == NULL);
    dlerror();
    pipeline_free(&pipeline);
}
#endif
int main(void){
    test_minimal_object();
    test_single_and_multiple_functions();
    test_external_helper_and_constants();
    test_invalid_and_determinism();
#if defined(__x86_64__) && defined(__linux__)
    test_link_and_execute();
#endif
    puts("x86 elf tests passed");
    return 0;
}
