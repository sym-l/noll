/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
/* Real C string/char fixtures compiled with the system compiler.
 * noll passes string-literal pointers and char values across the
 * extern "C" boundary in both directions. */
int64_t str_len(const char *s){ return (int64_t)strlen(s); }
int32_t str_puts(const char *s){ return puts(s); }
int32_t str_cmp(const char *a, const char *b){ return strcmp(a, b); }
char str_up(char c){ return (char)(c - 32); }
int64_t str_code(char c){ return (int64_t)(signed char)c; }
const char *str_msg(void){ return "from-c"; }
