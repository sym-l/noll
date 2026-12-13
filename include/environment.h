/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef ENVIRONMENT_H
#define ENVIRONMENT_H
#include <stddef.h>
#include "ast.h"
#include <stdint.h>
typedef struct Environment Environment;
typedef struct EnvMemory {
    unsigned char *bytes;
    size_t size;
    size_t used;
} EnvMemory;
typedef struct {
    char *name;
    double value;
    int64_t ivalue;
    int is_int;
    int is_bool;
    size_t address;
    int has_address;
    int ptr_kind;
    int is_ptr;
    size_t array_length;
    int elem_kind;
    int nominal_id;
} EnvEntry;
typedef struct {
    char *name;
    char **parameters;
    size_t parameter_count;
    NollTypeRef *parameter_types;
    NollTypeRef return_type;
    Stmt *body;
    const Environment *closure;
    int serial_id;
    int is_extern;
} FunctionEntry;
struct Environment {
    EnvEntry *entries;
    size_t count;
    size_t capacity;
    FunctionEntry *functions;
    size_t function_count;
    size_t function_capacity;
    const Environment *parent;
    EnvMemory *memory;
    int next_function_serial;
};
void environment_init(Environment *env);
void environment_init_scope(Environment *env, const Environment *parent);
void environment_free(Environment *env);
int environment_set(Environment *env, const char *name, double value);
int environment_assign(Environment *env, const char *name, double value);
int environment_get(const Environment *env, const char *name, double *value);
int environment_set_function(Environment *env, const char *name, char *const *parameters, size_t parameter_count, const Stmt *body);
int environment_set_function_typed(Environment *env, const char *name, char *const *parameters, const NollTypeRef *parameter_types, size_t parameter_count, NollTypeRef return_type, const Stmt *body);
int environment_set_ptr(Environment *env, const char *name, size_t address, int pointee_kind);
int environment_assign_ptr(Environment *env, const char *name, size_t address);
int environment_set_array(Environment *env, const char *name, int elem_kind, size_t length);
int environment_mem_write(Environment *env, size_t address, const void *source, size_t size);
int environment_mem_read(Environment *env, size_t address, void *dest, size_t size);
size_t environment_alloc_bytes(Environment *env, size_t size);
int environment_entry_info(const Environment *env, const char *name, int *kind, int *ptr_kind, size_t *array_length, size_t *address, int *elem_kind);
int environment_set_object(Environment *env, const char *name, int nominal_id, size_t units);
int environment_entry_nominal(const Environment *env, const char *name);
int environment_set_ptr_nominal(Environment *env, const char *name, size_t address, int pointee_kind, int pointee_nominal);
int environment_set_int(Environment *env, const char *name, int64_t value);
int environment_assign_int(Environment *env, const char *name, int64_t value);
int environment_is_int_var(const Environment *env, const char *name);
int environment_get_int_value(const Environment *env, const char *name, int64_t *out);
int environment_set_bool(Environment *env, const char *name, int value);
int environment_assign_bool(Environment *env, const char *name, int value);
int environment_is_bool_var(const Environment *env, const char *name);
const FunctionEntry *environment_get_function(const Environment *env, const char *name);
const FunctionEntry *environment_get_function_by_serial(const Environment *env, int serial_id);
int environment_function_value(const Environment *env, const char *name, double *value_out);
int environment_set_extern_function(Environment *env, const char *name, char *const *parameters, const NollTypeRef *parameter_types, size_t parameter_count, NollTypeRef return_type);
#endif
