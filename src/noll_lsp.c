/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
/* LSP server: stdio JSON-RPC with a small self-contained JSON
 * reader/writer (no external dependency). Documents are tracked
 * per URI with incremental sync; diagnostics come from the driver
 * check pipeline on a temp file next to the document. Hover shows
 * signatures plus how each construct works, its rules and an
 * example (knowledge base below); completion offers documented
 * keywords, types, builtins, stdlib symbols and document
 * declarations; signature help, rename, references, definition,
 * document/workspace symbols, folding ranges, semantic tokens
 * and formatting are served from a declaration index rebuilt on
 * each edit. Positions follow the negotiated encoding (UTF-16 by
 * default, UTF-8 when the client offers it). */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <sys/stat.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "noll_lsp.h"
#include "driver.h"
#include "parser.h"
#include "ast_print.h"

static int g_use_utf8 = 0;
static int g_snippets = 0;

/* ---------- dynamic string buffer ---------- */
typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} SB;
static void sb_init(SB *sb){ sb->buf = NULL; sb->len = 0; sb->cap = 0; }
static void sb_free(SB *sb){ free(sb->buf); sb->buf = NULL; sb->len = sb->cap = 0; }
static int sb_ensure(SB *sb, size_t extra){
    if (sb->len + extra + 1 <= sb->cap)
        return 1;
    size_t next = sb->cap ? sb->cap : 128;
    while (next < sb->len + extra + 1)
        next *= 2;
    char *grown = realloc(sb->buf, next);
    if (!grown)
        return 0;
    sb->buf = grown;
    sb->cap = next;
    return 1;
}
static void sb_addn(SB *sb, const char *s, size_t n){
    if (!sb_ensure(sb, n))
        return;
    memcpy(sb->buf + sb->len, s, n);
    sb->len += n;
    sb->buf[sb->len] = '\0';
}
static void sb_adds(SB *sb, const char *s){ if (s) sb_addn(sb, s, strlen(s)); }
static void sb_addc(SB *sb, char c){ sb_addn(sb, &c, 1); }
static void sb_printf(SB *sb, const char *fmt, ...){
    va_list ap;
    va_start(ap, fmt);
    va_list copy;
    va_copy(copy, ap);
    int need = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (need < 0){ va_end(ap); return; }
    if (!sb_ensure(sb, (size_t)need)){ va_end(ap); return; }
    vsnprintf(sb->buf + sb->len, (size_t)need + 1, fmt, ap);
    va_end(ap);
    sb->len += (size_t)need;
}
static void sb_json_escape(SB *sb, const char *src){
    for (size_t i = 0; src && src[i]; i++){
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\'){ sb_addc(sb, '\\'); sb_addc(sb, (char)c); }
        else if (c == '\n') sb_adds(sb, "\\n");
        else if (c == '\r') sb_adds(sb, "\\r");
        else if (c == '\t') sb_adds(sb, "\\t");
        else if (c == '\b') sb_adds(sb, "\\b");
        else if (c == '\f') sb_adds(sb, "\\f");
        else if (c < 32) sb_printf(sb, "\\u%04x", c);
        else sb_addc(sb, (char)c);
    }
}
static void sb_quoted(SB *sb, const char *src){
    sb_addc(sb, '"');
    sb_json_escape(sb, src);
    sb_addc(sb, '"');
}
static char *xstrdup_range(const char *start, const char *end){
    size_t n = (size_t)(end - start);
    char *out = malloc(n + 1);
    if (!out) return NULL;
    memcpy(out, start, n);
    out[n] = '\0';
    return out;
}
static char *xstrdup_trim_range(const char *start, const char *end){
    while (start < end && (*start == ' ' || *start == '\t' || *start == '\r' || *start == '\n'))
        start++;
    while (end > start && (end[-1] == ' ' || end[-1] == '\t' || end[-1] == '\r' || end[-1] == '\n'))
        end--;
    return xstrdup_range(start, end);
}

/* ---------- JSON helpers ---------- */
static const char *json_find_key_from(const char *body, const char *key){
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *at = strstr(body, pat);
    if (!at)
        return NULL;
    const char *colon = strchr(at + strlen(pat), ':');
    return colon ? colon + 1 : NULL;
}
static const char *json_find_key(const char *body, const char *key){
    return json_find_key_from(body, key);
}
static int hex_val(char c){
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static void sb_add_utf8(SB *sb, unsigned cp){
    char bytes[4];
    int n = 0;
    if (cp < 0x80){ bytes[n++] = (char)cp; }
    else if (cp < 0x800){ bytes[n++] = (char)(0xC0 | (cp >> 6)); bytes[n++] = (char)(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000){ bytes[n++] = (char)(0xE0 | (cp >> 12)); bytes[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); bytes[n++] = (char)(0x80 | (cp & 0x3F)); }
    else { bytes[n++] = (char)(0xF0 | (cp >> 18)); bytes[n++] = (char)(0x80 | ((cp >> 12) & 0x3F)); bytes[n++] = (char)(0x80 | ((cp >> 6) & 0x3F)); bytes[n++] = (char)(0x80 | (cp & 0x3F)); }
    sb_addn(sb, bytes, (size_t)n);
}
static int json_parse_string_span(const char *at, char **out, const char **end_out){
    while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n')
        at++;
    if (*at != '"')
        return 0;
    at++;
    SB sb;
    sb_init(&sb);
    while (*at && *at != '"'){
        unsigned char c = (unsigned char)*at++;
        if (c == '\\' && *at){
            char e = *at++;
            if (e == 'n') sb_addc(&sb, '\n');
            else if (e == 't') sb_addc(&sb, '\t');
            else if (e == 'r') sb_addc(&sb, '\r');
            else if (e == 'b') sb_addc(&sb, '\b');
            else if (e == 'f') sb_addc(&sb, '\f');
            else if (e == 'u'){
                unsigned cp = 0;
                int ok = 1;
                for (int i = 0; i < 4; i++){
                    int h = (*at) ? hex_val(*at) : -1;
                    if (h < 0){ ok = 0; break; }
                    cp = cp * 16u + (unsigned)h;
                    at++;
                }
                if (ok && cp >= 0xD800u && cp <= 0xDBFFu && at[0] == '\\' && at[1] == 'u'){
                    unsigned lo = 0;
                    int ok2 = 1;
                    for (int i = 0; i < 4; i++){
                        int h = hex_val(at[2 + i]);
                        if (h < 0){ ok2 = 0; break; }
                        lo = lo * 16u + (unsigned)h;
                    }
                    if (ok2 && lo >= 0xDC00u && lo <= 0xDFFFu){
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                        at += 6;
                    }
                }
                sb_add_utf8(&sb, ok ? cp : '?');
            }
            else sb_addc(&sb, e);
        } else {
            sb_addc(&sb, (char)c);
        }
    }
    if (*at == '"')
        at++;
    if (!sb.buf){
        sb.buf = malloc(1);
        if (sb.buf) sb.buf[0] = '\0';
    }
    *out = sb.buf;
    if (end_out) *end_out = at;
    return sb.buf != NULL;
}
static int json_parse_string(const char *at, char **out, size_t *out_len){
    const char *endp = NULL;
    if (!json_parse_string_span(at, out, &endp))
        return 0;
    if (out_len) *out_len = strlen(*out);
    return 1;
}
static long json_parse_long_from(const char *at){
    return at ? atol(at) : -1;
}
static long json_parse_long_after(const char *body, const char *key){
    return json_parse_long_from(json_find_key(body, key));
}
static int json_bool_key(const char *body, const char *key){
    const char *at = json_find_key(body, key);
    if (!at) return 0;
    while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n') at++;
    return strncmp(at, "true", 4) == 0;
}
/* Raw id token (number or quoted string), echoed back verbatim. */
static char *json_capture_id(const char *body){
    const char *limit = body + strlen(body);
    const char *meth = strstr(body, "\"method\"");
    if (meth) limit = meth;
    char pat[] = "\"id\"";
    const char *at = NULL;
    for (const char *p = body; p && p < limit; p++){
        if (strncmp(p, pat, 4) == 0){ at = p; break; }
        if (p[0] == '"'){ p++; while (p < limit && *p && *p != '"'){ if (*p == '\\' && p + 1 < limit) p++; p++; } }
    }
    if (!at) return NULL;
    const char *colon = NULL;
    for (const char *p = at + 4; p < limit; p++){ if (*p == ':'){ colon = p; break; } }
    if (!colon) return NULL;
    const char *v = colon + 1;
    while (v < limit && (*v == ' ' || *v == '\t')) v++;
    if (*v == '"'){
        const char *e = v + 1;
        while (e < limit && *e){
            if (*e == '\\' && e + 1 < limit){ e += 2; continue; }
            if (*e == '"'){ e++; break; }
            e++;
        }
        return xstrdup_range(v, e);
    }
    const char *e = v;
    while (e < limit && (isdigit((unsigned char)*e) || *e == '-' || *e == '+' || *e == '.' || *e == 'e' || *e == 'E'))
        e++;
    return e > v ? xstrdup_range(v, e) : NULL;
}

/* ---------- position conversion (UTF-16 / UTF-8) ---------- */
static long utf16_units(const char *p, size_t bytes){
    long units = 0;
    size_t i = 0;
    while (i < bytes){
        unsigned char c = (unsigned char)p[i];
        size_t adv = 1;
        unsigned cp = c;
        if ((c & 0xE0) == 0xC0){ adv = 2; cp = c & 0x1Fu; }
        else if ((c & 0xF0) == 0xE0){ adv = 3; cp = c & 0x0Fu; }
        else if ((c & 0xF8) == 0xF0){ adv = 4; cp = c & 0x07u; }
        if (adv > 1){
            for (size_t k = 1; k < adv; k++){
                if (i + k >= bytes){ adv = 1; cp = c; break; }
                unsigned char cc = (unsigned char)p[i + k];
                if ((cc & 0xC0) != 0x80){ adv = 1; cp = c; break; }
                cp = (cp << 6) | (cc & 0x3Fu);
            }
        }
        units += (cp >= 0x10000) ? 2 : 1;
        i += adv;
    }
    return units;
}
static long utf16_to_byte(const char *line, long target){
    if (g_use_utf8){
        long i = 0;
        while (target > 0 && line[i] && line[i] != '\n'){ i++; target--; }
        return i;
    }
    long units = 0;
    long i = 0;
    if (target <= 0) return 0;
    while (line[i] && line[i] != '\n'){
        unsigned char c = (unsigned char)line[i];
        size_t adv = 1;
        unsigned cp = c;
        if ((c & 0xE0) == 0xC0){ adv = 2; cp = c & 0x1Fu; }
        else if ((c & 0xF0) == 0xE0){ adv = 3; cp = c & 0x0Fu; }
        else if ((c & 0xF8) == 0xF0){ adv = 4; cp = c & 0x07u; }
        if (adv > 1){
            for (size_t k = 1; k < adv; k++){
                unsigned char cc = (unsigned char)line[i + k];
                if ((cc & 0xC0) != 0x80 || !line[i + k]){ adv = 1; cp = c; break; }
                cp = (cp << 6) | (cc & 0x3Fu);
            }
        }
        long u = (cp >= 0x10000) ? 2 : 1;
        if (units + u > target) return i;
        units += u;
        i += (long)adv;
        if (units == target) return i;
    }
    return i;
}
static const char *line_start_at(const char *doc, long line){
    const char *p = doc;
    long cur = 0;
    while (cur < line && *p){
        if (*p == '\n') cur++;
        p++;
    }
    return (cur == line) ? p : NULL;
}
static void line_col_of(const char *doc, const char *ptr, long *line_out, long *col_out){
    long line = 0;
    const char *ls = doc;
    for (const char *p = doc; p < ptr; p++)
        if (*p == '\n'){ line++; ls = p + 1; }
    *line_out = line;
    *col_out = (long)(ptr - ls);
}
static long lsp_char_of(const char *doc, long line, long byte_col){
    if (byte_col <= 0) return 0;
    if (g_use_utf8) return byte_col;
    const char *ls = line_start_at(doc, line);
    if (!ls) return byte_col;
    long n = 0;
    while (n < byte_col && ls[n] && ls[n] != '\n') n++;
    return utf16_units(ls, (size_t)n);
}
static long offset_of_line_char(const char *doc, long line, long ch){
    const char *ls = line_start_at(doc, line);
    if (!ls) return (long)strlen(doc);
    return (long)(ls - doc) + utf16_to_byte(ls, ch);
}
static void sb_range_json(SB *sb, const char *doc, long line, long byte_col_start, long byte_col_end){
    sb_printf(sb, "{\"start\":{\"line\":%ld,\"character\":%ld},\"end\":{\"line\":%ld,\"character\":%ld}}",
              line, lsp_char_of(doc, line, byte_col_start),
              line, lsp_char_of(doc, line, byte_col_end));
}

/* ---------- lexical skipping helpers ---------- */
static int is_ident_start(unsigned char c){ return isalpha(c) || c == '_'; }
static int is_ident_char(unsigned char c){ return isalnum(c) || c == '_'; }
static const char *skip_string(const char *p){
    if (*p != '"') return p;
    p++;
    while (*p && *p != '"'){ if (*p == '\\' && p[1]) p++; if (*p) p++; }
    if (*p == '"') p++;
    return p;
}
static const char *skip_char_literal(const char *p){
    if (*p != '\'') return p;
    p++;
    while (*p && *p != '\''){ if (*p == '\\' && p[1]) p++; if (*p) p++; }
    if (*p == '\'') p++;
    return p;
}
static const char *skip_line_comment(const char *p){
    while (*p && *p != '\n') p++;
    return p;
}
static const char *skip_ws(const char *p){
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}
/* Matching close brace/paren for the opener at p (depth aware). */
static const char *find_matching(const char *p){
    char open = *p;
    char close = (open == '{') ? '}' : (open == '(') ? ')' : ']';
    int depth = 0;
    while (*p){
        if (*p == '"'){ p = skip_string(p); continue; }
        if (*p == '\'') { p = skip_char_literal(p); continue; }
        if (p[0] == '/' && p[1] == '/'){ p = skip_line_comment(p); continue; }
        if (*p == open) depth++;
        else if (*p == close){ depth--; if (depth == 0) return p; }
        p++;
    }
    return NULL;
}
static int in_string_or_comment(const char *doc, const char *target){
    const char *p = doc;
    while (p < target && *p){
        if (*p == '"'){ const char *e = skip_string(p); if (target < e) return 1; p = e; continue; }
        if (*p == '\''){ const char *e = skip_char_literal(p); if (target < e) return 1; p = e; continue; }
        if (p[0] == '/' && p[1] == '/'){ const char *e = skip_line_comment(p); if (target < e) return 1; p = e; continue; }
        p++;
    }
    return 0;
}

/* ---------- document index ---------- */
typedef struct {
    char *name;
    char *type;          /* field/param type text, may be "" */
    long line, col_start, col_end;
    long offset;         /* byte offset of the name in the document */
} Named;
typedef struct {
    char *name;
    char *kind;          /* fn | pub fn | struct | enum | union | let | extern fn ... */
    char *signature;
    char *doc_comment;   /* preceding // block, joined; may be "" */
    char *type_name;     /* for let: annotated type identifier, may be "" */
    long line, col_start, col_end;
    long end_line, end_col;
    long offset;
    Named *params;
    size_t param_count, param_cap;
    Named *members;
    size_t member_count, member_cap;
} Decl;
typedef struct {
    Decl *items;
    size_t count;
    size_t capacity;
} DeclIndex;

static void named_push(Named **arr, size_t *count, size_t *cap, const char *name, size_t name_len,
                       char *type_owned, long line, long cs, long ce, long offset){
    if (*count == *cap){
        size_t next = *cap ? *cap * 2 : 8;
        Named *grown = realloc(*arr, next * sizeof(*grown));
        if (!grown){ free(type_owned); return; }
        *arr = grown;
        *cap = next;
    }
    Named *n = &(*arr)[*count];
    n->name = xstrdup_range(name, name + name_len);
    n->type = type_owned ? type_owned : xstrdup_range("", "");
    n->line = line;
    n->col_start = cs;
    n->col_end = ce;
    n->offset = offset;
    (*count)++;
}
static void named_array_free(Named *arr, size_t count){
    for (size_t i = 0; i < count; i++){ free(arr[i].name); free(arr[i].type); }
    free(arr);
}
static char *first_type_ident(const char *type_text){
    const char *p = type_text;
    while (p && *p){
        while (*p && !is_ident_start((unsigned char)*p)) p++;
        if (!*p) break;
        const char *s = p;
        while (is_ident_char((unsigned char)*p)) p++;
        if ((size_t)(p - s) == 5 && memcmp(s, "const", 5) == 0)
            continue;
        return xstrdup_range(s, p);
    }
    return xstrdup_range("", "");
}
static char *decl_type_name_of(const char *signature, const char *name_start_off){
    /* For `let x: Type = ...`: full type text after the first ':'
     * following the name, up to '=' or ';' (e.g. `mx.Vec2`, `*i64`). */
    const char *colon = strchr(signature, ':');
    const char *name_at = NULL;
    if (name_start_off) name_at = strstr(signature, name_start_off);
    const char *type_start = NULL;
    if (name_at && colon && colon > name_at)
        type_start = colon + 1;
    else if (colon)
        type_start = colon + 1;
    if (!type_start)
        return xstrdup_range("", "");
    const char *end = type_start;
    int depth = 0;
    while (*end && !(depth == 0 && (*end == '=' || *end == ';'))){
        if (*end == '(' || *end == '[' || *end == '{') depth++;
        else if (*end == ')' || *end == ']' || *end == '}') depth--;
        end++;
    }
    return xstrdup_trim_range(type_start, end);
}
/* Split [start,end) at top-level commas (and ';' when semi!=0). */
typedef struct { const char *start, *end; } Range;
static size_t split_ranges(const char *start, const char *end, int semi, Range **out){
    Range *arr = NULL;
    size_t count = 0, cap = 0;
    int depth = 0;
    const char *seg = start;
    const char *p = start;
    while (p < end){
        if (*p == '"'){ p = skip_string(p); continue; }
        if (*p == '\''){ p = skip_char_literal(p); continue; }
        if (p[0] == '/' && p[1] == '/'){ p = skip_line_comment(p); continue; }
        if (*p == '(' || *p == '[' || *p == '{') depth++;
        else if (*p == ')' || *p == ']' || *p == '}') depth--;
        else if (depth == 0 && (*p == ',' || (semi && *p == ';'))){
            if (count == cap){ cap = cap ? cap * 2 : 8; arr = realloc(arr, cap * sizeof(*arr)); if (!arr) return 0; }
            arr[count].start = seg; arr[count].end = p; count++;
            seg = p + 1;
        }
        p++;
    }
    if (seg < end){
        if (count == cap){ cap = cap ? cap * 2 : 8; arr = realloc(arr, cap * sizeof(*arr)); if (!arr) return 0; }
        arr[count].start = seg; arr[count].end = end; count++;
    }
    *out = arr;
    return count;
}
static const char *find_ident_in(const char *start, const char *end, const char **ident_end){
    const char *p = start;
    while (p < end && !is_ident_start((unsigned char)*p)) p++;
    if (p >= end){ if (ident_end) *ident_end = p; return NULL; }
    const char *e = p;
    while (e < end && is_ident_char((unsigned char)*e)) e++;
    if (ident_end) *ident_end = e;
    return p;
}
static void parse_params_into(Decl *d, const char *doc, const char *name_end){
    const char *p = name_end;
    while (*p && *p != '(' && *p != '{' && *p != '\n' && *p != ';') p++;
    if (*p != '(') return;
    const char *close = find_matching(p);
    if (!close) return;
    Range *ranges = NULL;
    size_t nr = split_ranges(p + 1, close, 0, &ranges);
    for (size_t i = 0; i < nr; i++){
        const char *ie = NULL;
        const char *is = find_ident_in(ranges[i].start, ranges[i].end, &ie);
        if (!is) continue;
        const char *colon = NULL;
        int depth = 0;
        for (const char *q = ranges[i].start; q < ranges[i].end; q++){
            if (*q == '(' || *q == '[') depth++;
            else if (*q == ')' || *q == ']') depth--;
            else if (*q == ':' && depth == 0){ colon = q; break; }
        }
        char *type = colon ? xstrdup_trim_range(colon + 1, ranges[i].end) : xstrdup_range("", "");
        long line, cs;
        line_col_of(doc, is, &line, &cs);
        named_push(&d->params, &d->param_count, &d->param_cap, is, (size_t)(ie - is), type, line, cs, cs + (ie - is), (long)(is - doc));
    }
    free(ranges);
}
static void parse_members_into(Decl *d, const char *doc, const char *name_end, int is_enum){
    const char *p = name_end;
    while (*p && *p != '{' && *p != ';' && *p != '\n') p++;
    if (*p != '{') return;
    const char *close = find_matching(p);
    if (!close) return;
    {
        long line, cs;
        line_col_of(doc, close, &line, &cs);
        d->end_line = line;
        d->end_col = cs + 1;
    }
    Range *ranges = NULL;
    size_t nr = split_ranges(p + 1, close, 1, &ranges);
    for (size_t i = 0; i < nr; i++){
        const char *ie = NULL;
        const char *is = find_ident_in(ranges[i].start, ranges[i].end, &ie);
        if (!is) continue;
        char *type = xstrdup_range("", "");
        if (!is_enum){
            const char *colon = NULL;
            for (const char *q = ie; q < ranges[i].end; q++) if (*q == ':'){ colon = q; break; }
            free(type);
            type = colon ? xstrdup_trim_range(colon + 1, ranges[i].end) : xstrdup_range("", "");
        } else {
            const char *q = ie;
            while (q < ranges[i].end && (*q == ' ' || *q == '\t')) q++;
            if (q < ranges[i].end && *q == '('){
                const char *cl = find_matching(q);
                if (cl && cl <= ranges[i].end){
                    free(type);
                    type = xstrdup_trim_range(q + 1, cl);
                }
            }
        }
        long line, cs;
        line_col_of(doc, is, &line, &cs);
        named_push(&d->members, &d->member_count, &d->member_cap, is, (size_t)(ie - is), type, line, cs, cs + (ie - is), (long)(is - doc));
    }
    free(ranges);
}
static char *doc_comment_of(const char *doc, const char *decl_ptr){
    /* Collect the contiguous // block immediately above decl_ptr. */
    const char *ls = doc;
    for (const char *p = doc; p < decl_ptr; p++) if (*p == '\n') ls = p + 1;
    const char *lines[64];
    size_t lens[64];
    int n = 0;
    const char *cursor = ls;
    while (cursor > doc){
        const char *line_end = cursor - 1;
        if (line_end > doc && line_end[-1] == '\n') line_end--;
        const char *line_start = line_end;
        while (line_start > doc && line_start[-1] != '\n') line_start--;
        const char *p = line_start;
        while (p < line_end && (*p == ' ' || *p == '\t')) p++;
        if (!(p + 1 < line_end && p[0] == '/' && p[1] == '/'))
            break;
        p += 2;
        while (p < line_end && *p == ' ') p++;
        if (n < 64){ lines[n] = p; lens[n] = (size_t)(line_end - p); n++; }
        cursor = line_start;
    }
    SB sb;
    sb_init(&sb);
    for (int i = n - 1; i >= 0; i--){
        if (sb.len) sb_addc(&sb, ' ');
        sb_addn(&sb, lines[i], lens[i]);
    }
    if (!sb.buf){ sb.buf = malloc(1); if (sb.buf) sb.buf[0] = '\0'; }
    return sb.buf;
}
static Decl *index_push(DeclIndex *idx, const char *name, size_t name_len,
                        const char *kind, const char *sig_start, const char *doc, const char *name_ptr){
    if (idx->count == idx->capacity){
        size_t next = idx->capacity ? idx->capacity * 2 : 32;
        Decl *grown = realloc(idx->items, next * sizeof(*grown));
        if (!grown) return NULL;
        idx->items = grown;
        idx->capacity = next;
    }
    Decl *d = &idx->items[idx->count];
    memset(d, 0, sizeof(*d));
    d->name = xstrdup_range(name, name + name_len);
    d->kind = malloc(strlen(kind) + 1);
    if (d->kind) strcpy(d->kind, kind);
    const char *sig_end = sig_start;
    int stop_at_brace = !(kind && strstr(kind, "let") != NULL);
    while (*sig_end && *sig_end != '\n' && *sig_end != ';' && !(stop_at_brace && *sig_end == '{'))
        sig_end++;
    if (*sig_end == ';') sig_end++;
    size_t slen = (size_t)(sig_end - sig_start);
    if (slen > 200) slen = 200;
    d->signature = malloc(slen + 1);
    if (d->signature){
        size_t o = 0;
        int prev_space = 0;
        for (size_t i = 0; i < slen; i++){
            char c = sig_start[i];
            if (c == '\t' || c == '\r') c = ' ';
            if (c == ' '){ if (prev_space) continue; prev_space = 1; }
            else prev_space = 0;
            d->signature[o++] = c;
        }
        d->signature[o] = '\0';
    }
    long line = 0;
    const char *ls = doc;
    for (const char *p = doc; p < sig_start; p++)
        if (*p == '\n'){ line++; ls = p + 1; }
    d->line = line;
    long nline, ncs;
    line_col_of(doc, name_ptr, &nline, &ncs);
    d->col_start = ncs;
    d->col_end = ncs + (long)name_len;
    d->end_line = nline;
    /* end_col defaults to end of the (possibly truncated) signature line */
    d->end_col = (long)(sig_end - ls);
    if (d->end_col < d->col_end) d->end_col = d->col_end;
    d->offset = (long)(name_ptr - doc);
    d->doc_comment = doc_comment_of(doc, sig_start);
    d->type_name = NULL;
    idx->count++;
    return d;
}
static void index_free(DeclIndex *idx){
    for (size_t i = 0; i < idx->count; i++){
        free(idx->items[i].name);
        free(idx->items[i].kind);
        free(idx->items[i].signature);
        free(idx->items[i].doc_comment);
        free(idx->items[i].type_name);
        named_array_free(idx->items[i].params, idx->items[i].param_count);
        named_array_free(idx->items[i].members, idx->items[i].member_count);
    }
    free(idx->items);
    idx->items = NULL;
    idx->count = idx->capacity = 0;
}
static int word_eq(const char *start, size_t len, const char *word){
    return strlen(word) == len && memcmp(start, word, len) == 0;
}
static void build_index(const char *doc, DeclIndex *idx){
    memset(idx, 0, sizeof(*idx));
    const char *p = doc;
    while (*p){
        if (*p == '"'){ p = skip_string(p); continue; }
        if (*p == '\''){ p = skip_char_literal(p); continue; }
        if (p[0] == '/' && p[1] == '/'){ p = skip_line_comment(p); continue; }
        if (!is_ident_start((unsigned char)*p)){ p++; continue; }
        const char *word_start = p;
        while (is_ident_char((unsigned char)*p)) p++;
        size_t wlen = (size_t)(p - word_start);
        const char *after = p;
        while (*after == ' ' || *after == '\t') after++;
        int is_pub = 0, is_extern = 0;
        const char *decl_start = word_start;
        const char *kw = word_start;
        size_t kwlen = wlen;
        if (word_eq(word_start, wlen, "pub") || word_eq(word_start, wlen, "extern")){
            is_extern = word_eq(word_start, wlen, "extern");
            is_pub = !is_extern;
            const char *q = after;
            if (is_extern){
                q = skip_ws(q);
                if (*q == '"') q = skip_string(q);
                q = skip_ws(q);
            }
            if (!is_ident_start((unsigned char)*q)) continue;
            kw = q;
            while (is_ident_char((unsigned char)*q)) q++;
            kwlen = (size_t)(q - kw);
            after = q;
            while (*after == ' ' || *after == '\t' || *after == '\n' || *after == '\r') after++;
        }
        const char *kind = NULL;
        int is_fn = 0, is_enum = 0, is_agg = 0;
        if (kwlen == 2 && memcmp(kw, "fn", 2) == 0){ kind = is_pub ? "pub fn" : is_extern ? "extern fn" : "fn"; is_fn = 1; }
        else if (kwlen == 6 && memcmp(kw, "struct", 6) == 0){ kind = is_pub ? "pub struct" : "struct"; is_agg = 1; }
        else if (kwlen == 5 && memcmp(kw, "union", 5) == 0){ kind = is_pub ? "pub union" : "union"; is_agg = 1; }
        else if (kwlen == 4 && memcmp(kw, "enum", 4) == 0){ kind = is_pub ? "pub enum" : "enum"; is_enum = 1; is_agg = 1; }
        else if (kwlen == 3 && memcmp(kw, "let", 3) == 0) kind = "let";
        if (!kind) continue;
        if (!is_ident_start((unsigned char)*after)) continue;
        const char *name_start = after;
        const char *name_end = after;
        while (is_ident_char((unsigned char)*name_end)) name_end++;
        Decl *d = index_push(idx, name_start, (size_t)(name_end - name_start), kind, decl_start, doc, name_start);
        if (d){
            if (!d->name || !d->signature){ /* index_push degraded; leave as-is */ }
            if (is_fn){
                parse_params_into(d, doc, name_end);
                /* function body end: matching '}' when present */
                const char *q = name_end;
                while (*q && *q != '{' && *q != ';' && *q != '\n') q++;
                if (*q == '{'){
                    const char *close = find_matching(q);
                    if (close){
                        long el, ec;
                        line_col_of(doc, close, &el, &ec);
                        d->end_line = el;
                        d->end_col = ec + 1;
                        if (d->signature){
                            /* extend signature bound already fine */
                        }
                    }
                }
            }
            if (is_agg)
                parse_members_into(d, doc, name_end, is_enum);
            if (!d->type_name && d->signature){
                char namebuf[128];
                size_t nl = (size_t)(name_end - name_start);
                if (nl >= sizeof(namebuf)) nl = sizeof(namebuf) - 1;
                memcpy(namebuf, name_start, nl);
                namebuf[nl] = '\0';
                d->type_name = decl_type_name_of(d->signature, namebuf);
            }
        }
        p = name_end;
    }
}
static const Decl *find_decl(const DeclIndex *idx, const char *word, size_t wlen){
    for (size_t i = 0; i < idx->count; i++){
        if (strlen(idx->items[i].name) == wlen && memcmp(idx->items[i].name, word, wlen) == 0)
            return &idx->items[i];
    }
    return NULL;
}
static const Decl *find_type_decl(const DeclIndex *idx, const char *word){
    for (size_t i = 0; i < idx->count; i++){
        Decl *d = &idx->items[i];
        if (strcmp(d->name, word) != 0) continue;
        if (strstr(d->kind, "struct") || strstr(d->kind, "union") || strstr(d->kind, "enum"))
            return d;
    }
    return NULL;
}
/* Word at (line, utf16/8 char). Returns malloc'd word or NULL.
 * Only identifier tokens count; a cursor on a number or punctuation
 * yields NULL (full completion list, null hover). */
static char *word_at(const char *doc, long want_line, long want_char, long *col_start_out, long *col_end_out){
    const char *ls = line_start_at(doc, want_line);
    if (!ls) return NULL;
    long target = utf16_to_byte(ls, want_char);
    const char *cursor = ls + target;
    const char *ws = cursor;
    while (ws > ls && is_ident_char((unsigned char)ws[-1])) ws--;
    const char *we = cursor;
    while (is_ident_char((unsigned char)*we)) we++;
    if (we == ws || !is_ident_start((unsigned char)*ws)) return NULL;
    size_t len = (size_t)(we - ws);
    char *word = xstrdup_range(ws, we);
    if (col_start_out) *col_start_out = (long)(ws - ls);
    if (col_end_out) *col_end_out = (long)(we - ls);
    (void)len;
    return word;
}
typedef void (*OccurrenceFn)(void *ctx, const char *start, const char *end);
static void for_each_occurrence(const char *doc, const char *word, size_t wlen, OccurrenceFn fn, void *ctx){
    const char *p = doc;
    while (*p){
        if (*p == '"'){ p = skip_string(p); continue; }
        if (*p == '\''){ p = skip_char_literal(p); continue; }
        if (p[0] == '/' && p[1] == '/'){ p = skip_line_comment(p); continue; }
        if (is_ident_start((unsigned char)*p)){
            const char *ws = p;
            while (is_ident_char((unsigned char)*p)) p++;
            if ((size_t)(p - ws) == wlen && memcmp(ws, word, wlen) == 0)
                fn(ctx, ws, p);
            continue;
        }
        p++;
    }
}

/* ---------- knowledge base ---------- */
/* cat: keyword | type | builtin | stdlib | operator */
typedef struct {
    const char *name;
    const char *cat;
    const char *signature;
    const char *summary;
    const char *rules;
    const char *example;
} DocEntry;
static const DocEntry lsp_kb[] = {
    /* keywords */
    {"fn","keyword","fn name(x: i64) -> i64 { ... }",
     "Funksiya elan edir: ad, parametrlər və dönüş növü imzası; gövdə `{ }` blokudur.",
     "- Parametrlər `ad: Tip` şəklində, vergüllə ayrılır; şərh yoxdur, parametr sayı sabitdir.\n- `-> Tip` dönüş növüdür; yazılmazsa köhnə rejimdə f64 sayılır.\n- Funksiya adları blok daxilində hər yerdə görünür (qarşılıqlı rekursiya işləyir), dəyişənlər yalnız elandan sonra.",
     "fn add(a: i64, b: i64) -> i64 {\n    return a + b;\n}"},
    {"let","keyword","let x: i64 = expr;",
     "Cari blokda dəyişən elan edir; növü annotasiyadan və ya initializer-dən çıxarılır.",
     "- Annotasiya: `let x: i64 = 5;` Annotasiyasız növ initializer-in növüdür (köhnə kontekstdə f64).\n- Daxili blokda kölgələmə (shadowing) mümkündür; xarici dəyişənə təsir etmir.\n- Dəyişənlər hoisted deyil: ad yalnız elandan sonra görünür.",
     "let total: i64 = 0;\ntotal = total + 1;"},
    {"pub","keyword","pub fn name(...) -> T { ... }",
     "Elanı moduldan kənara açıq edir; pub olmayan ad import edən fayldan əlçatan deyil.",
     "- Yalnız top-level elanlara yazılır: `pub fn`, `pub struct`, `pub enum`, `pub union`.\n- Import edən tərəf alias ilə istifadə edir: `import \"x.noll\" as x; x.f();`",
     "pub fn answer() -> i64 {\n    return 42;\n}"},
    {"struct","keyword","struct Name { field: Type, ... }",
     "Adlandırılmış sahələri olan yığma növ (aggregate) elan edir; layout C ilə eynidir.",
     "- Sahələr elan sırası ilə düzülür, hər biri öz alignment-inə hizalanır.\n- Qiymət yaratma: `Point { x: 0, y: 0 }`; sahə oxuyub yazmaq `p.x` ilədir.\n- `sizeof(Name)`, `alignof(Name)`, `offsetof(Name, x)` ilə ölçülər soruşulur.",
     "struct Point {\n    x: i64,\n    y: i64,\n}\nlet p: Point = Point { x: 3, y: 4 };\nreturn p.x;"},
    {"union","keyword","union Name { field: Type, ... }",
     "Bütün sahələri eyni yaddaşı paylaşan növ; yalnız bir sahə aktiv sayılır.",
     "- Layout ən böyük sahəyə görədir; səhv sahəni oxumaq proqramçının məsuliyyətidir.\n- Yaratma: `Value { integer: 42 }` — digər sahələr təyin olunmamış sayılır.",
     "union Value {\n    integer: i64,\n    floating: f64,\n}\nlet u: Value = Value { integer: 42 };\nreturn u.integer;"},
    {"enum","keyword","enum Name: i32 { A = 0, B, C(i64) }",
     "Növün variantlarını (tag) elan edir; payload-lu variantlar `match` ilə açılır.",
     "- Payload-suz enum: sadə diskriminant; `Color.Blue` kimi yazılır, `to_i64` ilə ədədə çevrilir.\n- Payload-lu variant: `Res.Ok(v)`; bərabərlik və ədədə çevirmə yoxdur — `match` istifadə et.\n- Altında yatan növ `: i32` kimi yazılır; variantlara avtomatik artan qiymət verilir.",
     "enum Color: i32 {\n    Red = 0,\n    Green = 5,\n    Blue,\n}\nlet c: Color = Color.Blue;"},
    {"extern","keyword","extern \"C\" fn name(x: i64) -> bool;",
     "C funksiyasını NOLL içindən çağırmaq üçün elan: ad System V ABI ilə birbaşa link olunur.",
     "- Növlər tam açıq yazılmalıdır; `f32` və variadic imzalar rədd olunur.\n- Aqreqatlar (struct/union) və funksiya göstəriciləri hər iki istiqamətdə işləyir.\n- Sonda gövdə yox, `;` olur.",
     "extern \"C\" fn puts(s: *const char) -> i32;\nputs(\"hello\");"},
    {"import","keyword","import \"path/to/file.noll\";",
     "Faylı parse-time-da bu proqrama birləşdirir (splice); dövrlər xətadır.",
     "- Yol import edən fayla görə, sonra işçi qovluğa görə həll olunur.\n- `import \"x.noll\" as x;` alias: adlar `x.ad` kimi görünür və yalnız `pub` elanlar açıqdır.\n- Alias-sız importda bütün top-level adlar bir scope-a düşür (prefiks qaydası: `ivec_new`).",
     "import \"std/vec.noll\";\nlet v: IntVec = ivec_new();"},
    {"as","keyword","import \"path.noll\" as ns;",
     "Import alias-ı: idxal olunan faylın adlarını `ns.ad` prefiksi ilə açır.",
     "- Alias rejimində yalnız `pub` elanlar əlçatandır; özəl ada müraciət typecheck xətasıdır.\n- Alias olmadan eyni adlar birbaşa (prefikssiz) işləyir.",
     "import \"std/vec.noll\" as vec;\nlet v: vec.IntVec = vec.ivec_new();"},
    {"return","keyword","return expr;",
     "Funksiyadan dərhal çıxır və dəyər qaytarır.",
     "- Dəyər elan olunmuş dönüş növünə uyğun olmalıdır; mismatched növ typecheck xətasıdır.\n- Çılpaq `return;` yalnız annotasiyasız (legacy) funksiyada və ya `void`-da keçərlidir.\n- Sonuncu ifadə də dönüş dəyəri sayılır (blok-un son expression-i).",
     "if (x == 0) { return 0; }\nreturn x + 1;"},
    {"if","keyword","if (cond) { ... } else if (cond) { ... } else { ... }",
     "Şərtli budaqlanma: cond bool olmalıdır, uyğun blok icra olunur.",
     "- Tipli funksiyada şərt `bool` olmalıdır (comparisons, `true`/`false`, bool dəyişən, `&&`/`||`/`!`).\n- Mötərizələr optional: `if x > 0 { ... }` də olar.\n- `else if` zənciri ardıcıl şərtlərdir.",
     "if (x > 10) {\n    return 1;\n} else if (x > 0) {\n    return 0;\n}\nreturn -1;"},
    {"else","keyword","else { ... }",
     "`if` şərt tutmazsa icra olunan blok.",
     "- Təkbaşına işlənmir; həmişə `if` cütlüyünün arxasınca gəlir.",
     "if (ok) {\n    go();\n} else {\n    stop();\n}"},
    {"while","keyword","while (cond) { ... }",
     "Şərt doğru olduqca bloku təkrarlayır.",
     "- Şərt hər iterasiyadan əvvəl yoxlanılır; tipli kodda `bool` olmalıdır.\n- `break` dövrəni, `continue` növbəti iterasiyanı (step/şərtə qayıtma) icra edir.",
     "let i: i64 = 0;\nwhile (i < 10) {\n    i = i + 1;\n}"},
    {"for","keyword","for i in lo..hi { ... }  |  for (init; cond; step) { ... }",
     "İki form var: aralıq dövrü (`for i in a..b`) və C-tipi dövr (`for (init; cond; step)`).",
     "- `a..b` a-dan başlayır, b istisna; `a..=b` b-ni daxil edir; sərhədlər bir dəfə qiymətləndirilir.\n- C-formunda boş şərt `true` deməkdir; `step` hər iterasiyada (continue-dan sonra da) işləyir.\n- `let` ilə başlayan init dəyişəni dövrə məxsus scope-dadır.",
     "for i in 0..5 {\n    print(to_f64(i));\n}\nfor (let j: i64 = 0; j < 3; j = j + 1) {\n    total = total + j;\n}"},
    {"in","keyword","for i in 0..10 { ... }",
     "`for` aralığındakı ikinci sərhədi başladan açar söz.",
     "- Kolleksiya iterasiyası sintaksisi yoxdur: kolleksiyalar üçün cursor nümunəsi (`ivec_next`, `utf8_next`) istifadə olunur.\n- Aralıq formunda dəyişən implicit i64-dır.",
     "for i in 1..=10 {\n    sum = sum + i;\n}"},
    {"match","keyword","match expr { Type.Variant(x) => x, _ => 0 }",
     "Enum variantına görə budaqlanma; payload-ları yeni dəyişənlərə bağlayır.",
     "- Qollar tükənməz olmalıdır: bütün variantlar və ya `_` wildcard.\n- Bağlayıcı dəyişənlər yalnız öz qolunda görünür.\n- Payload-suz enum-da da variant adı ilə müqayisə mümkündür.",
     "let v: i64 = match r {\n    Res.Ok(x) => x,\n    Res.Err(e) => -1,\n};"},
    {"defer","keyword","defer stmt;",
     "Əmr blok çıxanda (və ya funksiya qayıdanda) icra olunur — adətən təmizlik üçündür.",
     "- LIFO sırası ilə, funksiyanın return yolunda da işləyir.\n- Resource buraxılışında (`free`, `fclose`) ən təhlükəsiz həlldir.",
     "let buf: *u8 = alloc(64);\ndefer free(buf);"},
    {"break","keyword","break;",
     "Ən iç dövrünü dərhal bitirir.",
     "- Yalnız dövrənin içində keçərlidir; iç-içə funksiya dövr kontekstini sıfırlayır.",
     "while (true) {\n    if (done) { break; }\n}"},
    {"continue","keyword","continue;",
     "Cari iterasiyanı yarımçıq qoyub növbətisinə keçir (step işləyir).",
     "- Yalnız dövrənin içində keçərlidir.",
     "for i in 0..10 {\n    if (i == 3) { continue; }\n    total = total + i;\n}"},
    {"true","keyword","true : bool",
     "Bool `true` sabiti (1).",
     "- Tipli kodda bool dəyərinin yeganə yazılışı `true`/`false`-dur.",
     "let ok: bool = true;"},
    {"false","keyword","false : bool",
     "Bool `false` sabiti (0).",
     "- `panic(false)` tipli kodda abort-un tətiyi kimi istifadə olunur.",
     "let ok: bool = false;"},
    {"null","keyword","null : *T",
     "İstənilən pointer növünün boş dəyəri.",
     "- Yalnız pointer tiplərindədir; müqayisə: `p == null`.\n- `alloc` uğursuzluqda, `file_read_all` səhvdə null qaytarır — həmişə yoxla.",
     "if (buf == null) { return 1; }"},
    {"main","keyword","fn main() -> i32",
     "Proqramın giriş nöqtəsi: proses çıxış statusu bu funksiyanın i32 dəyərindən gəlir.",
     "- Parametrsiz olmalıdır; OS 0..255 aralığını saxlayır (300 → 44, -1 → 255).\n- `fn main() -> i32` yoxdursa proqram legacy rejimdə icra olunur.",
     "fn main() -> i32 {\n    return 0;\n}"},
    /* types */
    {"i8","type","i8  (1 byte, signed)",
     "8-bit işarəli tam ədəd (-128..127); C `int8_t`/`signed char` ölçüsü.",
     "- Dəyişənlərdə word slot-da saxlanılır; pointer vasitəsilə byte-əks olunmuşdur.\n- Çevirmə açıqdır: `to_i8(x)` — kəsmə (truncation) ilə 8 bit-ə sarıyır.",
     "let b: i8 = to_i8(300);"},
    {"i16","type","i16  (2 bytes, signed)",
     "16-bit işarəli tam ədəd (-32768..32767).",
     "- Çevirmə: `to_i16(x)`.",
     "let s: i16 = to_i16(70000);"},
    {"i32","type","i32  (4 bytes, signed)",
     "32-bit işarəli tam ədəd; C `int32_t` ilə eyni ABI forması.",
     "- Ən məşhur rolu: `fn main() -> i32` dönüş növü (çıxış statusu).\n- Çevirmə: `to_i32(x)`.",
     "fn main() -> i32 {\n    return 0;\n}"},
    {"i64","type","i64  (8 bytes, signed)",
     "Əsas tam ədəd növü (-2^63..2^63-1); overflow sarıyır (wrap).",
     "- Tam ədəd literal-ları i64 sayılır və f64 kontekstinə uyğunlaşa bilir.\n- Çevirmələr: `to_i64(x)` (f64-dən trunc), `to_f64(x)`.",
     "let n: i64 = 42;"},
    {"u8","type","u8  (1 byte, unsigned)",
     "8-bit işarəsiz tam ədəd (0..255); bayt buffer-ların element növü.",
     "- `*u8` alloc-ın dönüş növüdür; string baytları da u8 kimi oxunur.\n- Çevirmə: `to_u8(x)`.",
     "let byte: u8 = to_u8(65);"},
    {"u16","type","u16  (2 bytes, unsigned)",
     "16-bit işarəsiz tam ədəd (0..65535).",
     "- Çevirmə: `to_u16(x)`.",
     "let w: u16 = to_u16(-1);"},
    {"u32","type","u32  (4 bytes, unsigned)",
     "32-bit işarəsiz tam ədəd (0..2^32-1).",
     "- Çevirmə: `to_u32(x)`.",
     "let w: u32 = to_u32(-1);"},
    {"u64","type","u64  (8 bytes, unsigned)",
     "64-bit işarəsiz tam ədəd (0..2^64-1).",
     "- Çevirmə: `to_u64(x)`; bit pattern ilə sarıyır.",
     "let big: u64 = to_u64(-1);"},
    {"f64","type","f64  (8 bytes, IEEE 754 double)",
     "64-bit floating-point; riyazi builtin-lərin (sin, sqrt, ...) növüdür.",
     "- Tam ədəd literal-ları f64 uyğunlaşa bilir; i64 dəyişəni yox — `to_f64` lazımdır.\n- `print` f64 qəbul edir, `%` fərqi: f64-də `%` yoxdur (tam `%`-ı i64-dədir).",
     "let pi: f64 = 3.14159;"},
    {"f32","type","f32  (4 bytes, IEEE single)",
     "32-bit floating-point növü kimi tanınır.",
     "- `extern \"C\"` imzalarında f32 rədd olunur; hesablama üçün f64 istifadə et.",
     "let x: f64 = to_f64(to_i64(c));"},
    {"bool","type","bool  (1 byte in C, 0/1)",
     "Doğru/yanlış növü; müqayisələr bool qaytarır.",
     "- Tipli funksiyada şərtlər bool olmalıdır; `!`, `&&`, `||` bool əməliyyatlarıdır.\n- Bool sahəsi C-ə ötürülməyəndə word ölçüsündə saxlanıla bilər (sənədli fərq).",
     "let ok: bool = count > 0;"},
    {"char","type","char  (1 byte, signed)",
     "Tək simvol: C `char` ilə eyni, işarəli 8-bit.",
     "- Literal: `'a'`, `'\\0'`. String baytı: `s[i]` char qaytarır.\n- Çevirmə: `to_char(x)`; unicode kod nöqtəsi üçün `utf8_next` istifadə et.",
     "let c: char = 'A';\nif (c == 'A') { return 0; }"},
    {"void","type","void",
     "Dəyər daşımayan dönüş növü.",
     "- Yalnız dönüş növü kimi; `return;` çılpaq yazıla bilər.\n- `free` və `*_free` funksiyaları void qaytarır.",
     "fn cleanup() -> void {\n    free(buf);\n}"},
    /* builtins */
    {"print","builtin","f64 print(x: f64)",
     "Dəyəri konsola çap edir (`%.17g` + newline) və dəyəri özünü qaytarır (zəncir üçün).",
     "- Arqument f64-uyumlu olmalıdır: f64 və ya tam ədəd literal; i64 üçün `to_f64` lazımdır.\n- İnterpretasiya ilə native eyni formatı verir.",
     "print(1.5);\nprint(to_f64(total));"},
    {"input","builtin","f64 input()",
     "Stdin-dən bir sətir oxuyub f64 kimi parse edir.",
     "- EOF və ya parse uğursuzluğu 0.0 qaytarır (xəta siqnalı yoxdur).\n- İstifadəçi girişi üçün; sətir bazalı oxu lazımdırsa std.io fayl API-sinə bax.",
     "let x: f64 = input();\nprint(x * 2.0);"},
    {"panic","builtin","bool panic(cond: bool)",
     "Cond `false` olarsa stderr-ə mesaj yazıb abort edir; `true` olarsa cond-u qaytarır.",
     "- Tipik istifadə: `if (panic(ok)) { ... }` və ya mühafizə: `panic(p != null);`\n- Freestanding rejimdə abort əvəzinə `noll: panic` + exit(1).",
     "panic(buf != null);\nuse(buf);"},
    {"alloc","builtin","*u8 alloc(size: i64)",
     "Heap-dən size bayt ayırır (C malloc üzərində); uğursuzluqda null.",
     "- Qaytarılan pointer *u8-dir; istənilən *T-yə sərbəst çevrilir.\n- Sahiblik proqramçıdadır: mütləq `free` et, yoxsa sızıntı.\n- size <= 0 olduqda null qaytarır.",
     "let buf: *u8 = alloc(64);\nif (buf == null) { return 1; }"},
    {"free","builtin","void free(p: *u8)",
     "alloc ilə alınmış bloku azad edir.",
     "- Yalnız alloc/blok mənbəli pointer ver; iki dəfə free UB-dir.\n- `defer free(p);` ilə gec təmizlik ən etibarlısıdır.",
     "free(buf);\nbuf = null;"},
    {"ptr_add","builtin","*T ptr_add(p: *T, byte_offset: i64)",
     "Pointer-ə bayt offset əlavə edir (element deyil — BAYT).",
     "- Növü saxlayır: *i64-dən *i64 qaytarır.\n- Arena/StrBuf kimi aşağı səviyyəli kod üçündür; adi indeksləmə `p[i]` element addımı edir.",
     "let q: *u8 = ptr_add(buf, 16);"},
    {"pow","builtin","f64 pow(base: f64, exp: f64)",
     "Üs hesablayır: base^exp.",
     "- Hər iki arqument f64-uyumlu (literal olar, i64 dəyişən yox).",
     "let r: f64 = pow(2.0, 10.0);"},
    {"sin","builtin","f64 sin(x: f64)",
     "Radianla sinus (libm).",
     "- dərəcə lazımdırsa özün çevir: `sin(x * 3.14159 / 180.0)`.",
     "let s: f64 = sin(1.57);"},
    {"cos","builtin","f64 cos(x: f64)",
     "Radianla kosinus (libm).",
     "- `cos(0.0)` = 1.0.",
     "let c: f64 = cos(0.0);"},
    {"tan","builtin","f64 tan(x: f64)",
     "Radianla tangens (libm).",
     "- pi/2 yaxınlığında böyük qiymətlər verir (UB yox, libm davranışı).",
     "let t: f64 = tan(0.785);"},
    {"asin","builtin","f64 asin(x: f64)",
     "Arc-sinus, radianla; domen [-1, 1].",
     "- Domen xaricində NaN (libm).",
     "let a: f64 = asin(0.5);"},
    {"acos","builtin","f64 acos(x: f64)",
     "Arc-kosinus, radianla; domen [-1, 1].",
     "- Domen xaricində NaN.",
     "let a: f64 = acos(0.5);"},
    {"atan","builtin","f64 atan(x: f64)",
     "Arc-tangens, radianla (-pi/2..pi/2).",
     "- Hər real üçün təyinlidir.",
     "let a: f64 = atan(1.0);"},
    {"sqrt","builtin","f64 sqrt(x: f64)",
     "Kvadrat kök (libm).",
     "- Mənfi x üçün NaN.",
     "let r: f64 = sqrt(144.0);"},
    {"abs","builtin","f64 abs(x: f64)",
     "Mütləq qiymət (fabs).",
     "- Tam ədəd literal-lara da tətbiq olunur (adaptasiya).",
     "let a: f64 = abs(0.0 - 5.0);"},
    {"log","builtin","f64 log(x: f64)",
     "Təbii loqaritm (ln), x > 0.",
     "- x <= 0 üçün NaN/-inf (libm).",
     "let l: f64 = log(2.718);"},
    {"log10","builtin","f64 log10(x: f64)",
     "10 əsaslı loqaritm.",
     "- x <= 0 üçün NaN/-inf.",
     "let l: f64 = log10(1000.0);"},
    {"log2","builtin","f64 log2(x: f64)",
     "2 əsaslı loqaritm.",
     "- x <= 0 üçün NaN/-inf.",
     "let l: f64 = log2(1024.0);"},
    {"exp","builtin","f64 exp(x: f64)",
     "e^x (libm).",
     "- Böyük x üçün +inf.",
     "let e: f64 = exp(1.0);"},
    {"floor","builtin","f64 floor(x: f64)",
     "Ən yaxın aşağı tam ədədə yuvarlaqlaşdırır.",
     "- -1.5 üçün -2.0.",
     "let f: f64 = floor(9.7);"},
    {"ceil","builtin","f64 ceil(x: f64)",
     "Ən yaxın yuxarı tam ədədə yuvarlaqlaşdırır.",
     "- -1.5 üçün -1.0.",
     "let c: f64 = ceil(9.1);"},
    {"round","builtin","f64 round(x: f64)",
     "Yarımlarda uzağa yuvarlaqlaşdırır (round-half-away-from-zero).",
     "- 2.5 → 3.0, -2.5 → -3.0.",
     "let r: f64 = round(2.5);"},
    {"to_i64","builtin","i64 to_i64(x: f64)",
     "Açıq çevirmə: f64-i i64-ə kəsir (trunc toward zero).",
     "- Heç vaxt implicit deyil — `to_i64`/`to_f64` həmişə əl ilə yazılır.\n- Tam ədəd dəyişənindən i64-ə də keçərlidir.",
     "let n: i64 = to_i64(3.99);"},
    {"to_f64","builtin","f64 to_f64(x)",
     "Ədədi f64-ə çevirir (i64-dən double-a).",
     "- `print` üçün ən çox işlədilən keçid budur: `print(to_f64(n))`.",
     "print(to_f64(total));"},
    {"to_i32","builtin","i32 to_i32(x)",
     "32-bit-ə kəsib sarıyır; ən məşhur yeri `fn main() -> i32` dönüşü.",
     "- 300 → main-dən 44 kimi görünür (OS yalnız aşağı 8 bit-i saxlayır).",
     "return to_i32(n);"},
    {"to_i8","builtin","i8 to_i8(x)",
     "8-bit-ə kəsib sarıyır (mod 256, işarə şərhi ilə).",
     "- 300 → 44.",
     "let b: i8 = to_i8(300);"},
    {"to_i16","builtin","i16 to_i16(x)",
     "16-bit-ə kəsib sarıyır (mod 65536).",
     "- 70000 → 4464.",
     "let s: i16 = to_i16(70000);"},
    {"to_u8","builtin","u8 to_u8(x)",
     "8-bit işarəsizə sarıyır (0..255).",
     "- Bayt yazarkən: `buf[i] = to_u8(to_i64(c))`.",
     "buf[i] = to_u8(65);"},
    {"to_u16","builtin","u16 to_u16(x)",
     "16-bit işarəsizə sarıyır.",
     "- -1 → 65535.",
     "let w: u16 = to_u16(-1);"},
    {"to_u32","builtin","u32 to_u32(x)",
     "32-bit işarəsizə sarıyır.",
     "- -1 → 4294967295.",
     "let w: u32 = to_u32(-1);"},
    {"to_u64","builtin","u64 to_u64(x)",
     "64-bit işarəsizə bit-pattern ilə sarıyır.",
     "- -1 → 2^64-1.",
     "let w: u64 = to_u64(-1);"},
    {"to_char","builtin","char to_char(x)",
     "Simvola çevirir (1 bayt, C char).",
     "- Kod nöqtəsindən ilk baytı verir — tam unicode üçün `utf8_next`.",
     "let c: char = to_char(65);"},
    {"sizeof","builtin","i64 sizeof(Type)",
     "Compile-time ölçü sorğusu: növün bayt ölçüsü.",
     "- Runtime dəyər deyil — kompilyator bilir; aqreqatları da ölçür.",
     "let n: i64 = sizeof(Point);"},
    {"alignof","builtin","i64 alignof(Type)",
     "Növün alignment tələbini (bayt) verir.",
     "- Layout hesablamasında istifadə olunur.",
     "let a: i64 = alignof(i64);"},
    {"offsetof","builtin","i64 offsetof(Type, field)",
     "Sahənin struct başlanğıcından ofsetini verir.",
     "- C layout uyğunluğunun yoxlanılması üçündür.",
     "let o: i64 = offsetof(Point, y);"},
    /* operators */
    {"->","operator","x: T -> Type",
     "Funksiya imzasında dönüş növünü ayırır.",
     "- `fn f() -> i64 { ... }` — oxdan əvvəl parametrlər, sonra dönüş növü.",
     "fn f() -> i64 { return 1; }"},
    {"=>","operator","pattern => expr",
     "`match` qolunda pattern-i nəticə ifadəsindən ayırır.",
     "- Hər qol vergüllə bitir; pattern dəyişən bağlaya bilər.",
     "Res.Ok(v) => v + 1,"},
    {"..","operator","lo..hi",
     "Yarım-açıq aralıq: lo daxil, hi xaric.",
     "- `for i in 0..5` 0,1,2,3,4 verir. Sərhədlər bir dəfə hesablanır.",
     "for i in 0..5 { total = total + i; }"},
    {"..=","operator","lo..=hi",
     "Qapalı aralıq: hər iki sərhəd daxil.",
     "- `for i in 1..=10` 1..10 verir.",
     "for i in 1..=10 { sum = sum + i; }"},
    {"?","operator","expr?",
     "Result idiomu: Ok payload-ı açır, Err-i çağıran funksiyadan yayır.",
     "- Enum `Ok(T)`/`Err(E)` cütü olmalıdır; çağıran funksiya eyni enum-u qaytarmalıdır.\n- Err halında cari funksiya dərhal Err ilə çıxır.",
     "let v: i64 = compute(a)?;\nreturn Res.Ok(v + 1);"},
    {"&&","operator","a && b : bool",
     "Məntiqi VƏ: sol false olarsa sağ qiymətləndirilmir (short-circuit).",
     "- Hər iki tərəf bool olmalıdır (tipli kontekstdə).",
     "while (a[i] != 0 && b[i] != 0) { i = i + 1; }"},
    {"||","operator","a || b : bool",
     "Məntiqi VƏ-YA: sol true olarsa sağ qiymətləndirilmir.",
     "- Hər iki tərəf bool olmalıdır.",
     "if (x == 0 || y == 0) { return 1; }"},
    {"&","operator","&x : *T",
     "Ünvan götürür: dəyişənin yaddaş ünvanını verir.",
     "- `*T` pointer funksiyalara ötürmək üçün (`&v`, `&cursor`).\n- Funksiya ünvanı üçün `&` yoxdur — funksiya adı özü dəyərdir.",
     "let p: *i64 = &x;\nivec_push(&v, 42);"},
    {"*","operator","*p : T",
     "Dərəf: pointer-in işarə etdiyi dəyəri oxuyur/yazır.",
     "- `*p = *p + 1;` panicsiz — null dərəf UB-dir, yoxlama sənin işindir.",
     "fn bump(p: *i64) -> i64 {\n    *p = *p + 1;\n    return *p;\n}"},
    {"!","operator","!cond : bool",
     "Məntiqi inkar.",
     "- Əməl olunan bool olmalıdır.",
     "if (!done) { wait(); }"},
    {"%","operator","a % b",
     "Tam ədəd qalığı (qısa bölmənin işarəsi ilə: truncating remainder).",
     "- İki tərəf də i64-uyumlu; f64-də keçərli deyil.\n- b == 0: interpreter xətası, native-də hardware trap.",
     "let r: i64 = n % 10;"},
    {"^","operator","a ^ b : f64",
     "Funksiya üssü: f64 üs əməliyyatı.",
     "- Hər iki tərəf f64-uyumlu olmalıdır (i64 dəyişən uyğun deyil).",
     "let r: f64 = 2.0 ^ 10.0;"},
    {"==","operator","a == b : bool",
     "Bərabərlik müqayisəsi; nəticə həmişə bool.",
     "- Tərəflər eyni növ olmalıdır (literal uyğunlaşması istisna).\n- Pointer-lar da `== null` ilə müqayisə olunur.",
     "if (buf == null) { return 1; }"},
    {"!=","operator","a != b : bool",
     "Bərabərsizlik müqayisəsi; nəticə bool.",
     "- Müqayisə nəticəsi yalnız bool kimi istifadə oluna bilər (tipli kodda).",
     "while (s[i] != '\\0') { i = i + 1; }"},
    /* stdlib: std/io.noll */
    {"fopen","stdlib","extern \"C\" fn fopen(path: *const char, mode: *const char) -> *u8",
     "Faylı açır (C fopen); səhvdə null. std.io-nun özü bunu sarıyır.",
     "- Mode-lar C kimidir: \"rb\", \"wb\" və s.\n- Həmişə fclose ilə cütlə.",
     "let f: *u8 = fopen(\"x.txt\", \"rb\");\nif (f == null) { return 1; }"},
    {"fclose","stdlib","extern \"C\" fn fclose(f: *u8) -> i32",
     "Açıq faylı bağlayır; 0 uğur deməkdir.",
     "- Bağlanmış faylı bir dəfə bağla.",
     "fclose(f);"},
    {"fread","stdlib","extern \"C\" fn fread(ptr: *u8, size: i64, nmemb: i64, f: *u8) -> i64",
     "Fayldan oxuyur; oxunmuş element sayını qaytarır.",
     "- `fread(buf, 1, size, f)` bayt-bayt oxu idiomudur.",
     "let got: i64 = fread(buf, 1, size, f);"},
    {"fwrite","stdlib","extern \"C\" fn fwrite(ptr: *u8, size: i64, nmemb: i64, f: *u8) -> i64",
     "Faylə yazır; yazılmış element sayını qaytarır.",
     "- Yazıdan sonra fflush faylı boşaldır.",
     "let wrote: i64 = fwrite(data, 1, size, f);"},
    {"fseek","stdlib","extern \"C\" fn fseek(f: *u8, offset: i64, whence: i32) -> i32",
     "Oxu/yazı mövqeyini hərəkət etdirir; 2 = sona (SEEK_END).",
     "- Fayl ölçüsü üçün `fseek(f, 0, 2)` + `ftell` idiomu işlədilir.",
     "if (fseek(f, 0, 2) != 0) { return -1; }"},
    {"ftell","stdlib","extern \"C\" fn ftell(f: *u8) -> i64",
     "Cari fayl mövqeyini (bayt) verir.",
     "- fseek(0,2)-dən sonra = fayl ölçüsü.",
     "let size: i64 = ftell(f);"},
    {"fflush","stdlib","extern \"C\" fn fflush(f: *u8) -> i32",
     "Buffer-lənmiş yazını fayl disk-ə boşaldır.",
     "- `file_write_all` bunu avtomatik edir.",
     "if (fflush(f) != 0) { fclose(f); return false; }"},
    {"remove","stdlib","extern \"C\" fn remove(path: *const char) -> i32",
     "Faylı silir (C remove); 0 uğur deməkdir.",
     "- `file_delete` bunu sarıyır.",
     "remove(\"tmp.txt\");"},
    {"rename","stdlib","extern \"C\" fn rename(oldpath: *const char, newpath: *const char) -> i32",
     "Faylın adını dəyişir; 0 uğur deməkdir.",
     "- `file_rename` bunu sarıyır.",
     "rename(\"a.txt\", \"b.txt\");"},
    {"getenv","stdlib","extern \"C\" fn getenv(name: *const char) -> *const char",
     "Mühit dəyişəninin dəyərini verir; yoxdursa null ola bilər.",
     "- `env_get` bunu sarıyır.",
     "let home: *const char = env_get(\"HOME\");"},
    {"puts","stdlib","extern \"C\" fn puts(s: *const char) -> i32",
     "Sətri konsola çap edir + newline (C puts); `print_line` bunu sarıyır.",
     "- Sətir NUL ilə bitməlidir (string literal-lar avtomatik).",
     "puts(\"hello\");"},
    {"file_exists","stdlib","fn file_exists(path: *const char) -> bool",
     "std.io: yol mövcuddurmu (access(path,0) == 0).",
     "- Import: `import \"std/io.noll\";`",
     "if (file_exists(\"data.txt\") == false) { return 1; }"},
    {"file_size","stdlib","fn file_size(path: *const char) -> i64",
     "std.io: fayl ölçüsü (bayt); səhvdə -1.",
     "- fopen+fseek(END)+ftell+fclose ilə hesablayır; faylı açıq qoymur.",
     "let n: i64 = file_size(\"data.txt\");"},
    {"file_read_all","stdlib","fn file_read_all(path: *const char) -> *u8",
     "std.io: bütün faylı yeni allocation-a oxuyur; səhvdə null.",
     "- Buffer null-terminated-dir; ölçüsü `file_size` ilə yenidən soruşulmalıdır.\n- Allocation sahibi çağırandır: bitirəndə `free` et.",
     "let data: *u8 = file_read_all(\"data.txt\");\nif (data == null) { return 1; }"},
    {"file_write_all","stdlib","fn file_write_all(path: *const char, data: *u8, size: i64) -> bool",
     "std.io: buffer-i faylə tam yazır; uğurda true.",
     "- fflush+fclose avtomatikdir; qismən yazı false qaytarır.",
     "file_write_all(\"out.txt\", data, len);"},
    {"file_delete","stdlib","fn file_delete(path: *const char) -> bool",
     "std.io: faylı silir; uğurda true.",
     "- remove() uğurunu bool-ə sarıyır.",
     "file_delete(\"tmp.txt\");"},
    {"file_rename","stdlib","fn file_rename(oldpath: *const char, newpath: *const char) -> bool",
     "std.io: fayl adı dəyişir; uğurda true.",
     "- rename() uğurunu bool-ə sarıyır.",
     "file_rename(\"a.txt\", \"b.txt\");"},
    {"env_get","stdlib","fn env_get(name: *const char) -> *const char",
     "std.io: mühit dəyişəni dəyəri.",
     "- getenv()-i birbaşa sarıyır.",
     "let p: *const char = env_get(\"PATH\");"},
    {"dir_make","stdlib","fn dir_make(path: *const char) -> bool",
     "std.io: qovluq yaradır (mkdir, 0755); uğurda true.",
     "- Qtəvəqqi qovluqlara (parent) əmin ol.",
     "dir_make(\"build\");"},
    /* stdlib: std/string.noll */
    {"str_len","stdlib","fn str_len(s: *const char) -> i64",
     "std.string: NUL-a qədər bayt sayı.",
     "- Array-lərdən fərqli olaraq `-1` hesab etmə — NUL yoxdur.",
     "let n: i64 = str_len(msg);"},
    {"str_eq","stdlib","fn str_eq(a: *const char, b: *const char) -> bool",
     "std.string: iki C-sətirinin bayt bərabərliyi.",
     "- Uzunluğu fərqli sətirlər dərhal false-dir.",
     "if (str_eq(mode, \"run\")) { go(); }"},
    {"str_copy","stdlib","fn str_copy(dst: *u8, src: *const char) -> i64",
     "std.string: src-i dst-ə kopyalayır (NUL daxil); yazılmış bayt sayını qaytarır.",
     "- dst sahəsi çağıranın ölçüsündən əmin ol (overflow yoxlanmır).",
     "let n: i64 = str_copy(buf, msg);"},
    {"print_line","stdlib","fn print_line(s: *const char) -> i32",
     "std.string: puts() sarıyıcısı — sətri + newline çap edir.",
     "- `print(s)`-dən fərqli olaraq *const char qəbul edir (f64 deyil).",
     "print_line(\"done\");"},
    {"String","stdlib","struct String { data: *u8, len: i64 }",
     "std.string: sahib olunan sətir (heap buffer + uzunluq).",
     "- `string_from_cstr` ilə yaradılır, `string_free` ilə azad olunur.\n- Daxili NUL-lar ola bilər (len ilə gəzilir).",
     "let s: String = string_from_cstr(\"hi\");\nstring_free(&s);"},
    {"StrSlice","stdlib","struct StrSlice { data: *u8, len: i64 }",
     "std.string: mövcud baytlara kopyasız görünüş.",
     "- `string_slice(&s, start, len)` ilə kəsilir; sahiblik yoxdur, free lazım deyil.",
     "let sl: StrSlice = string_slice(&s, 2, 3);"},
    {"string_from_cstr","stdlib","fn string_from_cstr(s: *const char) -> String",
     "std.string: C-sətirindən sahib olunan String düzəldir.",
     "- alloc uğursuz olarsa data=null, len=0 qaytarır — yoxla.",
     "let s: String = string_from_cstr(msg);"},
    {"string_free","stdlib","fn string_free(s: *String) -> void",
     "std.string: String-in buffer-ini azad edir və sahələri sıfırlayır.",
     "- Pointer ilə qəbul edir: `string_free(&s)`.",
     "string_free(&s);"},
    {"string_slice","stdlib","fn string_slice(s: *String, start: i64, len: i64) -> StrSlice",
     "std.string: String-dən təhlükəsiz kəsmə (clamp-lı) dilim qaytarır.",
     "- start/len hədlənir: mənfi -> 0, daşan -> sığdırılır.\n- Kopya yoxdur; orijinal String ömrü boyu etibarlıdır.",
     "let head: StrSlice = string_slice(&s, 0, 4);"},
    {"slice_eq_cstr","stdlib","fn slice_eq_cstr(sl: StrSlice, s: *const char) -> bool",
     "std.string: dilimi C-sətiri ilə müqayisə edir.",
     "- Əvvəlcə len yoxlanılır, sonra baytlar.",
     "if (slice_eq_cstr(sl, \"true\")) { go(); }"},
    {"utf8_next","stdlib","fn utf8_next(s: *const char, i: *i64) -> i64",
     "std.string: i bayt mövqeyindən UTF-8 kod nöqtəsini oxuyur, i-ni irəli çəkir.",
     "- Cursor *i64-dır; sətri gəzmək üçün while dövründə işlədirlər.\n- Geçərli olmayan bayt -1 qaytarır, i 1 artır (təhlükəsiz bərpa).\n- `s[i]` tək bayt verir; tam simvol üçün bunu işlət.",
     "let i: i64 = 0;\nwhile (s[i] != '\\0') {\n    let cp: i64 = utf8_next(s, &i);\n}"},
    {"str_codepoint_count","stdlib","fn str_codepoint_count(s: *const char) -> i64",
     "std.string: sətirdəki unicode simvol sayı.",
     "- utf8_next üzərində dövr edir; səhv baytlar da 1 sayılır.",
     "let n: i64 = str_codepoint_count(msg);"},
    /* stdlib: std/vec.noll */
    {"IntVec","stdlib","struct IntVec { data: *i64, len: i64, cap: i64 }",
     "std.vec: i64 elementli dinamik massiv.",
     "- `ivec_new()` ilə yaradılır; `ivec_push` avtomatik böyüdür.\n- Bitirəndə `ivec_free(&v)` çağır.",
     "let v: IntVec = ivec_new();\nivec_push(&v, 42);"},
    {"StrBuf","stdlib","struct StrBuf { buf: *u8, len: i64, cap: i64 }",
     "std.vec: NUL-terminated bayt sətir qurucusu.",
     "- `strbuf_str(&b)` buffer-ə *const char verir; `strbuf_free` azad edir.",
     "let b: StrBuf = strbuf_new();\nstrbuf_append(&b, \"hi\");"},
    {"ivec_new","stdlib","fn ivec_new() -> IntVec",
     "std.vec: boş IntVec (data=null, len=0, cap=0).",
     "- İlk push allocation edir.",
     "let v: IntVec = ivec_new();"},
    {"ivec_reserve","stdlib","fn ivec_reserve(v: *IntVec, need: i64) -> bool",
     "std.vec: ən az `need` tutum təmin edir; uğurda true, allocation xətası ilə false.",
     "- Geometrik böyümə: 8-dən başlayıb ikiqat artır.\n- Push-un özü bunu çağırır — adətən birbaşa lazım deyil.",
     "if (ivec_reserve(&v, 100) == false) { return 1; }"},
    {"ivec_push","stdlib","fn ivec_push(v: *IntVec, x: i64) -> bool",
     "std.vec: element əlavə edir; uğurda true.",
     "- Kapasite bitəndə avtomatik böyüdür; allocation xətası false qaytarır — ignored etmə!",
     "if (ivec_push(&v, 42) == false) { return 1; }"},
    {"ivec_get","stdlib","fn ivec_get(v: *IntVec, i: i64) -> i64",
     "std.vec: i-ci elementi qaytarır.",
     "- Hədd yoxlanışı yoxdur (UB sənin məsuliyyətindir — `i < v.len` yoxla).",
     "let x: i64 = ivec_get(&v, 0);"},
    {"ivec_free","stdlib","fn ivec_free(v: *IntVec) -> void",
     "std.vec: buffer-i azad edir, IntVec-i boş vəziyyətə salır.",
     "- Bir dəfə çağır; sonra v yenidən işlədilə bilər (boş sayılır).",
     "ivec_free(&v);"},
    {"ivec_sum","stdlib","fn ivec_sum(v: *IntVec) -> i64",
     "std.vec: bütün elementlərin cəmi.",
     "- Boş vec-də 0.0 yox — integer 0.",
     "let s: i64 = ivec_sum(&v);"},
    {"ivec_contains","stdlib","fn ivec_contains(v: *IntVec, x: i64) -> bool",
     "std.vec: x dəyəri vec-də varmı.",
     "- `ivec_get` ilə xətti axtarış.",
     "if (ivec_contains(&v, 7)) { found = true; }"},
    {"ivec_next","stdlib","fn ivec_next(v: *IntVec, cursor: *i64) -> i64",
     "std.vec: cursor indisindəki elementi qaytarır və cursor-u irəli çəkir.",
     "- Cursor *i64-dır (`&cursor` ötür); bitməni `ivec_next_done` ilə yoxla — son dəyəri -1 ilə çaşdırma.\n- Kursordan «for-in» kolleksiya nümunəsi kimi istifadə olunur (sintaksis yoxdur).",
     "let cur: i64 = 0;\nwhile (ivec_next_done(&v, &cur) == false) {\n    sum = sum + ivec_next(&v, &cur);\n}"},
    {"ivec_next_done","stdlib","fn ivec_next_done(v: *IntVec, cursor: *i64) -> bool",
     "std.vec: cursor == len olduqda true (iterasiya bitdi).",
     "- `ivec_next`-in cütü; həmişə dövr şərtində işlət.",
     "while (ivec_next_done(&v, &cur) == false) { ... }"},
    {"strbuf_new","stdlib","fn strbuf_new() -> StrBuf",
     "std.vec: boş StrBuf.",
     "- İlk push_char/append allocation edir.",
     "let b: StrBuf = strbuf_new();"},
    {"strbuf_push_char","stdlib","fn strbuf_push_char(b: *StrBuf, c: char) -> bool",
     "std.vec: tək char əlavə edir (buffer NUL-əsaslı saxlanılır).",
     "- Hər əlavədə terminator yazıldığı üçün `strbuf_str` həmişə açıq sətir verir.",
     "strbuf_push_char(&b, 'x');"},
    {"strbuf_append","stdlib","fn strbuf_append(b: *StrBuf, s: *const char) -> bool",
     "std.vec: C-sətirini sona əlavə edir.",
     "- Əsas C-sətiri əllə gəzilir; uğurda true.",
     "strbuf_append(&b, \"hello\");"},
    {"strbuf_str","stdlib","fn strbuf_str(b: *StrBuf) -> *const char",
     "std.vec: yığılan sətiri *const char kimi verir.",
     "- Buffer StrBuf-a məxsusdur — free-dən sonra pointer etibarsızdır.\n- Boş StrBuf-da \"\" qaytarır.",
     "print_line(strbuf_str(&b));"},
    {"strbuf_free","stdlib","fn strbuf_free(b: *StrBuf) -> void",
     "std.vec: StrBuf buffer-ini azad edir.",
     "- Bir dəfə çağır.",
     "strbuf_free(&b);"},
    /* stdlib: std/memory.noll */
    {"Arena","stdlib","struct Arena { buf: *u8, cap: i64, used: i64 }",
     "std.memory: tək bloklu bump arena.",
     "- `arena_new(cap)` ilə yaradılır; `arena_alloc` 8-ə hizalı irəli yerləşdirir.\n- `arena_reset` blokı yenidən istifadə edir, `arena_free` azad edir.",
     "let a: Arena = arena_new(4096);\nlet p: *u8 = arena_alloc(&a, 32);"},
    {"arena_new","stdlib","fn arena_new(cap: i64) -> Arena",
     "std.memory: cap baytlıq arena bloku ayırır.",
     "- alloc uğursuzluğunu yoxla (buf == null).",
     "let a: Arena = arena_new(8192);"},
    {"arena_alloc","stdlib","fn arena_alloc(a: *Arena, size: i64) -> *u8",
     "std.memory: arenadan növbəti boş yeri verir; dolu/səhv ölçüdə null.",
     "- Alınan bloklar heç vaxt köçürülmür; ayrıca free lazım deyil (`arena_free` bəsdir).\n- 8 bayta hizalanır.",
     "let p: *u8 = arena_alloc(&a, 24);\nif (p == null) { return 1; }"},
    {"arena_reset","stdlib","fn arena_reset(a: *Arena) -> void",
     "std.memory: used=0 — bütün blok yenidən istifadə oluna bilər.",
     "- Əvvəlki pointer-lər reset-dən sonra etibarsız sayılmalıdır.",
     "arena_reset(&a);"},
    {"arena_free","stdlib","fn arena_free(a: *Arena) -> void",
     "std.memory: arena blokunu azad edir.",
     "- Ən sonda bir dəfə çağır.",
     "arena_free(&a);"},
    /* stdlib: std/result.noll */
    {"ResI64","stdlib","enum ResI64: i32 { Ok(i64), Err(i64) }",
     "std.result: i64 dəyər/xəta cütü (tagged enum).",
     "- `?` operatoru və `res_ok_i64`/`res_err_i64` ilə işləyir.",
     "let r: ResI64 = res_ok_i64(42);"},
    {"ResPtr","stdlib","enum ResPtr: u64 { Ok(*u8), Err(i64) }",
     "std.result: pointer dəyər/xəta cütü.",
     "- `?`-ya uyğundur (Ok/Err birpayload konvensiyası).",
     "let r: ResPtr = res_err_ptr(1);"},
    {"res_ok_i64","stdlib","fn res_ok_i64(v: i64) -> ResI64",
     "std.result: Ok variantı yaradır.",
     "- `?` ilə yayılma zamanı istifadə olunur.",
     "return res_ok_i64(v + 1);"},
    {"res_err_i64","stdlib","fn res_err_i64(code: i64) -> ResI64",
     "std.result: Err variantı yaradır.",
     "- Xəta kodu i64-dədir.",
     "return res_err_i64(1);"},
    {"res_ok_ptr","stdlib","fn res_ok_ptr(v: *u8) -> ResPtr",
     "std.result: Ok(pointer) yaradır.",
     "- Pointer Ok payload-u: `?` ilə açılışdan sonra sərbəst istifadə oluna bilər.",
     "return res_ok_ptr(buf);"},
    {"res_err_ptr","stdlib","fn res_err_ptr(code: i64) -> ResPtr",
     "std.result: Err(code) yaradır.",
     "- Oxşar şəkildə xəta yolu.",
     "return res_err_ptr(2);"},
    {"res_unwrap_i64","stdlib","fn res_unwrap_i64(r: ResI64) -> i64",
     "std.result: Ok dəyərini açır; Err olduqda -1000000-e kod əlavə olunur.",
     "- Real kodda `match` və ya `?` üstün tutulur (bu yalnız rahatlıq üçündür).",
     "let v: i64 = res_unwrap_i64(r);"},
    {NULL,NULL,NULL,NULL,NULL,NULL}
};
static const DocEntry *kb_find(const char *name){
    for (int i = 0; lsp_kb[i].name; i++)
        if (strcmp(lsp_kb[i].name, name) == 0)
            return &lsp_kb[i];
    return NULL;
}
static const DocEntry *kb_find_op(const char *op){
    for (int i = 0; lsp_kb[i].name; i++)
        if (strcmp(lsp_kb[i].cat, "operator") == 0 && strcmp(lsp_kb[i].name, op) == 0)
            return &lsp_kb[i];
    return NULL;
}
/* Short hover body (markdown) for a KB entry. */
static void hover_md_kb(const DocEntry *e, SB *out){
    sb_printf(out, "```noll\n%s\n```\n\n**%s** — %s\n\n", e->signature, e->name, e->summary);
    if (e->rules && e->rules[0])
        sb_printf(out, "**Qaydalar:**\n%s\n\n", e->rules);
    if (e->example && e->example[0])
        sb_printf(out, "**Nümunə:**\n```noll\n%s\n```", e->example);
}
static void hover_md_decl(const Decl *d, SB *out){
    sb_printf(out, "```noll\n%s\n```\n\n**%s %s**", d->signature ? d->signature : d->name, d->kind, d->name);
    if (d->doc_comment && d->doc_comment[0])
        sb_printf(out, "\n\n> %s", d->doc_comment);
    sb_printf(out, "\n\n");
    if (strstr(d->kind, "fn") && d->param_count){
        sb_adds(out, "**Parametrlər:**\n");
        for (size_t i = 0; i < d->param_count; i++)
            sb_printf(out, "- `%s%s%s`\n", d->params[i].name,
                      d->params[i].type && d->params[i].type[0] ? ": " : "",
                      d->params[i].type ? d->params[i].type : "");
        sb_addc(out, '\n');
    }
    if ((strstr(d->kind, "struct") || strstr(d->kind, "union")) && d->member_count){
        sb_adds(out, "**Sahələr:**\n");
        for (size_t i = 0; i < d->member_count; i++)
            sb_printf(out, "- `%s: %s`\n", d->members[i].name, d->members[i].type ? d->members[i].type : "");
        sb_printf(out, "\nÖlçü: `sizeof(%s)`. Sahə: `x.%s`.", d->name, d->member_count ? d->members[0].name : "field");
    } else if (strstr(d->kind, "enum") && d->member_count){
        sb_adds(out, "**Variantlar:**\n");
        for (size_t i = 0; i < d->member_count; i++)
            sb_printf(out, "- `%s.%s%s%s`\n", d->name, d->members[i].name,
                      d->members[i].type && d->members[i].type[0] ? "(" : "",
                      d->members[i].type ? d->members[i].type : "");
        sb_printf(out, "\nPayload-suz variantlar ədədə çevrilə bilər; payload-lular `match` ilə açılır.");
    }
    if (strstr(d->kind, "let")){
        sb_printf(out, "**Növ:** `%s`", d->type_name && d->type_name[0] ? d->type_name : "(annotasiyadan çıxarılır)");
        if (d->signature && strchr(d->signature, '='))
            sb_printf(out, "\n\n```noll\n%s\n```", d->signature);
    }
    if (strstr(d->kind, "fn"))
        sb_printf(out, "\nSətir %ld. Gövdə %ld-ci sətirdə bitir.", d->line + 1, d->end_line + 1);
}
static void hover_md_decl_src(const Decl *d, SB *out, const char *src){
    hover_md_decl(d, out);
    if (src && src[0])
        sb_printf(out, "\n\n**Fayl:** `%s`", src);
}
/* Operator/symbol at position (for hover when no identifier). */
static const char *symbol_at(const char *doc, long line, long ch, long *start_byte){
    static const char *ops[] = {"..=","->","=>","==","!=","<=",">=","&&","||","..",NULL};
    const char *ls = line_start_at(doc, line);
    if (!ls) return NULL;
    long target = utf16_to_byte(ls, ch);
    for (int i = 0; ops[i]; i++){
        size_t len = strlen(ops[i]);
        for (long s = target - (long)len + 1; s <= target; s++){
            if (s < 0) continue;
            if (strncmp(ls + s, ops[i], len) == 0){ if (start_byte) *start_byte = s; return ops[i]; }
        }
    }
    if (target < (long)strlen(ls)){
        char c = ls[target];
        if (strchr("+-*/%&|^!<>?=.", c)){
            char buf[2]; buf[0] = c; buf[1] = '\0';
            static char single[2];
            single[0] = c; single[1] = '\0';
            (void)buf;
            if (start_byte) *start_byte = target;
            return single;
        }
    }
    return NULL;
}
static int preceded_by_dot(const char *doc, long line, long byte_col, char **receiver_out){
    const char *ls = line_start_at(doc, line);
    *receiver_out = NULL;
    if (!ls || byte_col < 2) return 0;
    long i = byte_col - 1;
    while (i > 0 && (ls[i] == ' ' || ls[i] == '\t')) i--;
    /* i indexes the char before optional spaces of the word position;
       step back over the word, then expect '.' */
    long j = i;
    while (j >= 0 && is_ident_char((unsigned char)ls[j])) j--;
    /* j is just before the word; the dot is before that */
    if (j < 0 || ls[j] != '.') return 0;
    long k = j - 1;
    while (k >= 0 && (ls[k] == ' ' || ls[k] == '\t')) k--;
    long e = k;
    while (k >= 0 && is_ident_char((unsigned char)ls[k])) k--;
    if (receiver_out && e >= 0 && k < e)
        *receiver_out = xstrdup_range(ls + k + 1, ls + e + 1);
    return 1;
}

/* ---------- completion ---------- */
static int completion_label_seen(const SB *sb, const char *label){
    /* naive: search for "\"label\":\"<label>\"" presence */
    SB needle;
    sb_init(&needle);
    sb_adds(&needle, "\"label\":");
    sb_quoted(&needle, label);
    int found = needle.buf && strstr(sb->buf ? sb->buf : "", needle.buf) != NULL;
    sb_free(&needle);
    return found;
}
static void append_completion(SB *sb, int *first, int rank, int kind, const char *label,
                              const char *detail, const char *doc_md,
                              const char *insert_text, int is_snippet){
    if (!label || !label[0]) return;
    if (completion_label_seen(sb, label)) return;
    sb_printf(sb, "%s{\"label\":", *first ? "" : ",");
    sb_quoted(sb, label);
    sb_printf(sb, ",\"kind\":%d,\"sortText\":\"%03d-%s\"", kind, rank, label);
    if (detail && detail[0]){
        sb_adds(sb, ",\"detail\":");
        /* detail can be long (decl signature): keep first line-ish 120 chars */
        char buf[256];
        size_t n = strlen(detail);
        if (n >= sizeof(buf)) n = sizeof(buf) - 1;
        memcpy(buf, detail, n);
        buf[n] = '\0';
        sb_quoted(sb, buf);
    }
    if (doc_md && doc_md[0]){
        sb_adds(sb, ",\"documentation\":{\"kind\":\"markdown\",\"value\":");
        sb_quoted(sb, doc_md);
        sb_addc(sb, '}');
    }
    if (insert_text && insert_text[0]){
        sb_adds(sb, ",\"insertText\":");
        sb_quoted(sb, insert_text);
        if (is_snippet) sb_adds(sb, ",\"insertTextFormat\":2");
    }
    sb_addc(sb, '}');
    *first = 0;
}
typedef struct {
    const char *label;
    const char *snippet;
    const char *detail;
    const char *doc;
} SnippetEntry;
static const SnippetEntry lsp_snippets[] = {
    {"fn",    "fn ${1:name}(${2:x: i64}) -> ${3:i64} {\n\t$0\n}", "fn name(...) -> T { ... }", "Funksiya elanı. Parametrlər: `ad: Tip`, dönüş: `-> Tip`."},
    {"let",   "let ${1:x}: ${2:i64} = ${3:0};", "let x: Tip = expr;", "Dəyişən elanı (annotasiya ilə)."},
    {"if",    "if (${1:cond}) {\n\t$0\n}", "if (cond) { ... }", "Şərtli blok; şərt bool olmalıdır."},
    {"else",  "} else {\n\t$0\n}", "else { ... }", "`if`-in əksi bloku."},
    {"while", "while (${1:cond}) {\n\t$0\n}", "while (cond) { ... }", "Şərt doğru olduqca dövr."},
    {"for",   "for ${1:i} in ${2:0}..${3:10} {\n\t$0\n}", "for i in lo..hi { ... }", "Aralıq dövrü: lo daxil, hi xaric (`..=` qapalıdır)."},
    {"struct","struct ${1:Name} {\n\t${2:field}: ${3:i64},\n}", "struct Name { field: Tip }", "Yığma növ elanı."},
    {"enum",  "enum ${1:Name}: ${2:i32} {\n\t${3:A},\n\t${4:B},\n}", "enum Name: i32 { ... }", "Variantlı (tag) növ."},
    {"union", "union ${1:Name} {\n\t${2:field}: ${3:i64},\n}", "union Name { field: Tip }", "Paylaşılan yaddaşlı növ."},
    {"match", "match ${1:expr} {\n\t${2:Variant}(${3:x}) => ${4:x},\n\t_ => ${5:0},\n}", "match expr { ... }", "Variantlara görə budaqlanma (tükənməz ol)."},
    {"extern","extern \"C\" fn ${1:name}(${2:x: i64}) -> ${3:i32};", "extern \"C\" fn ...;", "C funksiyası elanı (System V)."},
    {"import","import \"${1:path.noll}\";", "import \"yol\";", "Faylı birləşdir (splice); alias: `import \"yol\" as ns;`"},
    {"pub fn","pub fn ${1:name}(${2:x: i64}) -> ${3:i64} {\n\t$0\n}", "pub fn ...", "Moduldan açıq funksiya."},
    {"main",  "fn main() -> i32 {\n\t$0\n}", "fn main() -> i32", "Proqram giriş nöqtəsi; dönüş = çıxış statusu."},
    {"defer", "defer ${1:free(buf)};", "defer stmt;", "Blok çıxanda icra olunur (təmizlik)."},
    {"return","return ${1:expr};", "return expr;", "Funksiyadan dəyər ilə çıx."},
    {"panic", "panic(${1:cond});", "panic(cond: bool)", "false olarsa abort."},
    {NULL,NULL,NULL,NULL}
};
static int decl_completion_kind(const Decl *d){
    if (strstr(d->kind, "fn")) return 3;
    if (strstr(d->kind, "struct") || strstr(d->kind, "union")) return 22;
    if (strstr(d->kind, "enum")) return 20;
    return 6;
}
static void append_kb_doc_md(const DocEntry *e, SB *md){
    /* compact documentation for completion items */
    sb_printf(md, "`%s`\n\n%s", e->signature, e->summary);
    if (e->rules && e->rules[0])
        sb_printf(md, "\n\n%s", e->rules);
}
static void append_member_completions(SB *result, int *first, const Decl *owner, const char *prefix, size_t plen){
    for (size_t i = 0; i < owner->member_count; i++){
        const Named *m = &owner->members[i];
        if (plen && strncmp(m->name, prefix, plen) != 0) continue;
        SB md;
        sb_init(&md);
        if (strstr(owner->kind, "enum"))
            sb_printf(&md, "```noll\n%s.%s%s%s\n```\n\n**%s.%s** — %s-in variantı.\n\nPayload: `%s`. `match` ilə açılır.",
                      owner->name, m->name,
                      m->type && m->type[0] ? "(" : "", m->type ? m->type : "",
                      owner->name, m->name, owner->name, m->type && m->type[0] ? m->type : "(yoxdur)");
        else
            sb_printf(&md, "```noll\n%s.%s: %s\n```\n\n**%s** sahəsi (%s).", owner->name, m->name, m->type ? m->type : "", m->name, owner->name);
        append_completion(result, first, 5, strstr(owner->kind, "enum") ? 20 : 5,
                          m->name, NULL, md.buf, m->name, 0);
        sb_free(&md);
    }
}
static const char *resolve_var_type(const DeclIndex *idx, const char *var){
    for (size_t i = 0; i < idx->count; i++){
        Decl *d = &idx->items[i];
        if (strcmp(d->name, var) == 0 && d->type_name && d->type_name[0])
            return d->type_name;
        for (size_t pi = 0; pi < d->param_count; pi++){
            if (strcmp(d->params[pi].name, var) == 0){
                /* params store the full type text (may be `mx.Vec2`) */
                static char buf[256];
                snprintf(buf, sizeof(buf), "%s", d->params[pi].type ? d->params[pi].type : "");
                return buf;
            }
        }
    }
    return NULL;
}

/* ---------- signature help ---------- */
typedef struct { char kind; const char *name; size_t nlen; int commas; } CallFrame;
static int find_call_context(const char *doc, long cursor_off, char **name_out, size_t *nlen_out, long *active_out){
    CallFrame stack[128];
    int sp = 0;
    const char *last_start = NULL;
    long last_end = -1;
    const char *p = doc;
    const char *limit = doc + cursor_off;
    while (p < limit && *p){
        if (*p == '"'){ p = skip_string(p); continue; }
        if (*p == '\''){ p = skip_char_literal(p); continue; }
        if (p[0] == '/' && p[1] == '/'){ p = skip_line_comment(p); continue; }
        if (is_ident_start((unsigned char)*p)){
            last_start = p;
            while (is_ident_char((unsigned char)*p) && p < limit) p++;
            last_end = (long)(p - doc);
            continue;
        }
        if (*p == '(' || *p == '[' || *p == '{'){
            CallFrame *f = &stack[sp < 128 ? sp : 127];
            if (sp < 128){
                f->kind = *p;
                f->name = NULL;
                f->nlen = 0;
                f->commas = 0;
                if (*p == '('){
                    /* Qualified names allowed: `mx.double_it(` — scan
                     * back over the identifier and an optional
                     * `receiver.` prefix. */
                    const char *q = p;
                    while (q > doc && (q[-1] == ' ' || q[-1] == '\t')) q--;
                    const char *id_end = q;
                    while (q > doc && is_ident_char((unsigned char)q[-1])) q--;
                    if (q < id_end){
                        const char *name_start = q;
                        const char *r = q;
                        while (r > doc && (r[-1] == ' ' || r[-1] == '\t')) r--;
                        if (r > doc && r[-1] == '.'){
                            const char *r2 = r - 1;
                            const char *recv_end = r2;
                            while (r2 > doc && is_ident_char((unsigned char)r2[-1])) r2--;
                            if (r2 < recv_end)
                                name_start = r2;
                        }
                        f->name = name_start;
                        f->nlen = (size_t)(id_end - name_start);
                    }
                }
                sp++;
            }
            p++;
            continue;
        }
        if (*p == ')' || *p == ']' || *p == '}'){
            if (sp > 0) sp--;
            p++;
            continue;
        }
        if (*p == ',' && sp > 0 && stack[sp - 1].kind == '(')
            stack[sp - 1].commas++;
        if (*p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
            last_start = NULL;
        p++;
    }
    (void)last_start;
    (void)last_end;
    for (int i = sp - 1; i >= 0; i--){
        if (stack[i].kind == '(' && stack[i].name){
            *name_out = xstrdup_range(stack[i].name, stack[i].name + stack[i].nlen);
            *nlen_out = stack[i].nlen;
            *active_out = stack[i].commas;
            return 1;
        }
    }
    return 0;
}
static size_t split_signature_params(const char *signature, Range **out){
    const char *open = strchr(signature, '(');
    if (!open){ *out = NULL; return 0; }
    const char *close = find_matching(open);
    if (!close){ *out = NULL; return 0; }
    if (close - open <= 1){ *out = NULL; return 0; }
    return split_ranges(open + 1, close, 0, out);
}

/* ---------- semantic tokens / folding ---------- */
enum { ST_KEYWORD=0, ST_TYPE, ST_STRUCT, ST_ENUM, ST_FUNCTION, ST_PARAMETER,
       ST_VARIABLE, ST_PROPERTY, ST_ENUMMEMBER, ST_NUMBER, ST_STRING,
       ST_COMMENT, ST_OPERATOR };
static void semtok_classify_ident(const DeclIndex *idx, const char *doc, const char *start, const char *end,
                                  const char *receiver, int after_dot, int *type_out, int *mods_out){
    size_t len = (size_t)(end - start);
    char *word = xstrdup_range(start, end);
    long off = (long)(start - doc);
    *type_out = ST_VARIABLE;
    *mods_out = 0;
    for (size_t i = 0; i < idx->count; i++){
        const Decl *d = &idx->items[i];
        if (d->offset == off){
            *mods_out = 1;
            if (strstr(d->kind, "struct") || strstr(d->kind, "union")) *type_out = ST_STRUCT;
            else if (strstr(d->kind, "enum")) *type_out = ST_ENUM;
            else if (strstr(d->kind, "fn")) *type_out = ST_FUNCTION;
            else *type_out = ST_VARIABLE;
            free(word);
            return;
        }
        for (size_t pi = 0; pi < d->param_count; pi++)
            if (d->params[pi].offset == off){ *type_out = ST_PARAMETER; *mods_out = 1; free(word); return; }
        for (size_t mi = 0; mi < d->member_count; mi++)
            if (d->members[mi].offset == off){
                *type_out = strstr(d->kind, "enum") ? ST_ENUMMEMBER : ST_PROPERTY;
                *mods_out = 1;
                free(word);
                return;
            }
    }
    if (after_dot){
        const Decl *owner = receiver ? find_type_decl(idx, receiver) : NULL;
        if (!owner && receiver){
            const char *tn = resolve_var_type(idx, receiver);
            if (tn && tn[0]) owner = find_type_decl(idx, tn);
        }
        *type_out = (owner && strstr(owner->kind, "enum")) ? ST_ENUMMEMBER : ST_PROPERTY;
        free(word);
        return;
    }
    const DocEntry *e = kb_find(word);
    if (e){
        if (strcmp(e->cat, "keyword") == 0) *type_out = ST_KEYWORD;
        else if (strcmp(e->cat, "type") == 0) *type_out = ST_TYPE;
        else { *type_out = ST_FUNCTION; if (strcmp(e->cat, "builtin") == 0) *mods_out = 2; }
        free(word);
        return;
    }
    const Decl *d = find_decl(idx, word, len);
    if (d){
        if (strstr(d->kind, "struct") || strstr(d->kind, "union")) *type_out = ST_STRUCT;
        else if (strstr(d->kind, "enum")) *type_out = ST_ENUM;
        else if (strstr(d->kind, "fn")) *type_out = ST_FUNCTION;
        else *type_out = ST_VARIABLE;
        free(word);
        return;
    }
    for (size_t i = 0; i < idx->count; i++){
        const Decl *dd = &idx->items[i];
        for (size_t pi = 0; pi < dd->param_count; pi++)
            if (strcmp(dd->params[pi].name, word) == 0){ *type_out = ST_PARAMETER; free(word); return; }
    }
    /* call position: next non-space char is '(' */
    const char *q = end;
    while (*q == ' ' || *q == '\t') q++;
    if (*q == '(') *type_out = ST_FUNCTION;
    free(word);
}
static char *build_semantic_tokens(const char *doc, const DeclIndex *idx, long range_line0, long range_line1){
    SB nums;
    sb_init(&nums);
    sb_addc(&nums, '[');
    long prev_line = 0, prev_col = 0;
    int first = 1;
    char *receiver = NULL;
    int pending_dot = 0;
    const char *p = doc;
    static const char *ops3[] = {"..=", NULL};
    static const char *ops2[] = {"->","=>","==","!=","<=",">=","&&","||","..",NULL};
    while (*p){
        const char *tok_start = p;
        int type = -1, mods = 0;
        const char *tok_end = NULL;
        int is_dot_op = 0;
        if (p[0] == '/' && p[1] == '/'){
            tok_end = skip_line_comment(p);
            type = ST_COMMENT;
        } else if (*p == '"'){
            tok_end = skip_string(p);
            type = ST_STRING;
        } else if (*p == '\''){
            tok_end = skip_char_literal(p);
            type = ST_STRING;
        } else if (isdigit((unsigned char)*p)){
            tok_end = p;
            while (isalnum((unsigned char)*tok_end) || *tok_end == '.' || *tok_end == '_') tok_end++;
            type = ST_NUMBER;
        } else if (is_ident_start((unsigned char)*p)){
            tok_end = p;
            while (is_ident_char((unsigned char)*tok_end)) tok_end++;
            semtok_classify_ident(idx, doc, p, tok_end, receiver, pending_dot, &type, &mods);
            free(receiver);
            receiver = xstrdup_range(p, tok_end);
            pending_dot = 0;
        } else {
            int matched = 0;
            for (int i = 0; ops3[i]; i++)
                if (strncmp(p, ops3[i], 3) == 0){ tok_end = p + 3; matched = 1; break; }
            if (!matched)
                for (int i = 0; ops2[i]; i++)
                    if (strncmp(p, ops2[i], 2) == 0){ tok_end = p + 2; matched = 1; break; }
            if (!matched && strchr("+-*/%&|^!<>?=.", *p)){
                tok_end = p + 1;
                matched = 1;
                if (*p == '.') is_dot_op = 1;
            }
            if (matched){
                type = ST_OPERATOR;
                if (is_dot_op) pending_dot = 1;
            } else {
                /* punctuation / whitespace: skip single char */
                if (*p != ' ' && *p != '\t' && *p != '\r' && *p != '\n'){
                    /* any other token char clears a pending dot */
                    if (!is_dot_op) pending_dot = 0;
                }
                p++;
                if (*p == '\0') break;
                continue;
            }
        }
        if (type >= 0 && tok_end && tok_end > tok_start){
            long line, colb;
            line_col_of(doc, tok_start, &line, &colb);
            if (line >= range_line0 && line <= range_line1){
                long col16 = lsp_char_of(doc, line, colb);
                long len16 = utf16_units(tok_start, (size_t)(tok_end - tok_start));
                if (!g_use_utf8) len16 = utf16_units(tok_start, (size_t)(tok_end - tok_start));
                else len16 = (long)(tok_end - tok_start);
                long dl = line - prev_line;
                long dc = (dl == 0) ? (col16 - prev_col) : col16;
                sb_printf(&nums, "%s%ld,%ld,%ld,%d,%d", first ? "" : ",", dl, dc, len16, type, mods);
                first = 0;
                prev_line = line;
                prev_col = col16;
            }
        }
        p = tok_end ? tok_end : p + 1;
        if (type != ST_OPERATOR) pending_dot = 0;
        if (is_dot_op) pending_dot = 1;
    }
    free(receiver);
    sb_addc(&nums, ']');
    SB out;
    sb_init(&out);
    sb_printf(&out, "{\"data\":%s}", nums.buf ? nums.buf : "[]");
    sb_free(&nums);
    return out.buf;
}
static char *build_folding_ranges(const char *doc){
    SB out;
    sb_init(&out);
    sb_addc(&out, '[');
    long *stack = NULL;
    size_t sp = 0, cap = 0;
    int first = 1;
    const char *p = doc;
    while (*p){
        if (*p == '"'){ p = skip_string(p); continue; }
        if (*p == '\''){ p = skip_char_literal(p); continue; }
        if (p[0] == '/' && p[1] == '/'){ p = skip_line_comment(p); continue; }
        if (*p == '{'){
            if (sp == cap){ cap = cap ? cap * 2 : 32; stack = realloc(stack, cap * sizeof(*stack)); if (!stack) break; }
            stack[sp++] = (long)(p - doc);
        } else if (*p == '}' && sp > 0){
            long open = stack[--sp];
            long sl, sc, el, ec;
            line_col_of(doc, doc + open, &sl, &sc);
            line_col_of(doc, p, &el, &ec);
            if (el > sl){
                sb_printf(&out, "%s{\"startLine\":%ld,\"startCharacter\":%ld,\"endLine\":%ld,\"endCharacter\":%ld}",
                          first ? "" : ",", sl, lsp_char_of(doc, sl, sc + 1), el, lsp_char_of(doc, el, ec));
                first = 0;
            }
        }
        p++;
    }
    free(stack);
    sb_addc(&out, ']');
    return out.buf;
}

/* ---------- multi-document store ---------- */
/* One imported file: parsed lazily from disk (or from the open
 * editor buffer when that file is open), refreshed on mtime /
 * version change so library intelligence stays current. */
typedef struct ImportedFile {
    char *imp;            /* path as written in the import */
    char *alias;          /* NULL for spliced imports */
    char *path;           /* resolved normalized filesystem path, NULL if unresolved */
    char *uri;            /* file:// uri of path */
    char *text;
    DeclIndex index;
    long mtime;           /* disk mtime when last read (0 when from_open) */
    long source_version;  /* open-doc version when from_open */
    int from_open;
} ImportedFile;
typedef struct {
    char *uri;
    char *text;
    DeclIndex index;
    long version;         /* bumped on each edit */
    ImportedFile *imports;
    size_t import_count, import_cap;
} LspDoc;
/* Server-wide document store (the server is single-threaded). */
static LspDoc *g_docs = NULL;
static size_t g_doc_count = 0, g_doc_cap = 0;
static const char *g_exe_path = NULL;
static int find_doc(LspDoc *docs, size_t count, const char *uri){
    if (!uri) return -1;
    for (size_t i = 0; i < count; i++)
        if (docs[i].uri && strcmp(docs[i].uri, uri) == 0)
            return (int)i;
    return -1;
}
static void rebuild_doc_imports(LspDoc *doc);
static void doc_rebuild(LspDoc *doc){
    index_free(&doc->index);
    build_index(doc->text ? doc->text : "", &doc->index);
    rebuild_doc_imports(doc);
}
/* ---------- import resolution & library intelligence ---------- */
static char *uri_to_path(const char *uri);
static char *normalize_path(const char *path){
    if (!path || !path[0]) return xstrdup_range("", "");
    int absolute = (path[0] == '/');
    char **comps = NULL;
    size_t count = 0, cap = 0;
    const char *p = path;
    while (*p){
        while (*p == '/') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - s);
        if (len == 1 && s[0] == '.')
            continue;
        if (len == 2 && s[0] == '.' && s[1] == '.'){
            if (count > 0 && strcmp(comps[count - 1], "..") != 0){
                free(comps[--count]);
                continue;
            }
            if (absolute)
                continue;
        }
        if (count == cap){ cap = cap ? cap * 2 : 16; comps = realloc(comps, cap * sizeof(*comps)); if (!comps) return xstrdup_range(path, path + strlen(path)); }
        comps[count++] = xstrdup_range(s, s + len);
    }
    SB sb;
    sb_init(&sb);
    if (absolute) sb_addc(&sb, '/');
    for (size_t i = 0; i < count; i++){
        if (i) sb_addc(&sb, '/');
        sb_adds(&sb, comps[i]);
        free(comps[i]);
    }
    free(comps);
    if (!sb.buf){ sb.buf = malloc(1); if (sb.buf) sb.buf[0] = '\0'; }
    if (absolute && sb.len == 0) sb_adds(&sb, "/");
    return sb.buf;
}
static char *path_dirname(const char *path){
    const char *slash = strrchr(path, '/');
    if (!slash) return xstrdup_range(".", ".");
    if (slash == path) return xstrdup_range("/", "/");
    char *out = xstrdup_range(path, slash);
    if (out && !out[0]){ free(out); return xstrdup_range("/", "/"); }
    return out;
}
static char *path_join(const char *dir, const char *name){
    if (!name || !name[0]) return xstrdup_range(dir ? dir : "", dir ? dir + strlen(dir) : dir);
    if (name[0] == '/') return xstrdup_range(name, name + strlen(name));
    SB sb;
    sb_init(&sb);
    sb_adds(&sb, dir ? dir : ".");
    if (sb.len == 0 || sb.buf[sb.len - 1] != '/') sb_addc(&sb, '/');
    sb_adds(&sb, name);
    return sb.buf;
}
static int is_regular_file(const char *path){
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}
static long file_mtime_of(const char *path){
    struct stat st;
    return (path && stat(path, &st) == 0) ? (long)st.st_mtime : 0;
}
static char *read_whole_file(const char *path){
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    SB sb;
    sb_init(&sb);
    char chunk[4096];
    size_t r;
    while ((r = fread(chunk, 1, sizeof(chunk), f)) > 0)
        sb_addn(&sb, chunk, r);
    fclose(f);
    if (!sb.buf){ sb.buf = malloc(1); if (sb.buf) sb.buf[0] = '\0'; }
    return sb.buf;
}
static char *uri_from_path(const char *path){
    if (!path) return NULL;
    SB sb;
    sb_init(&sb);
    sb_adds(&sb, "file://");
    sb_adds(&sb, path);
    return sb.buf;
}
/* First existing candidate wins: importer dir, cwd, each ancestor,
 * then next to the executable (../std/... when exe is in build/). */
static char *resolve_import_path(const char *importer_path, const char *imp){
    if (!imp || !imp[0]) return NULL;
    char *imp_dir = importer_path ? path_dirname(importer_path) : xstrdup_range(".", ".");
    char *cwd_buf = getcwd(NULL, 0);
    char *exe_dir = g_exe_path ? path_dirname(g_exe_path) : NULL;
    char *found = NULL;
    char *cand = path_join(imp_dir, imp);
    char *norm = normalize_path(cand);
    if (is_regular_file(norm)) found = norm;
    else free(norm);
    free(cand);
    if (!found && cwd_buf){
        cand = path_join(cwd_buf, imp);
        norm = normalize_path(cand);
        if (is_regular_file(norm)) found = norm; else free(norm);
        free(cand);
    }
    if (!found){
        char *ancestor = xstrdup_range(imp_dir, imp_dir + strlen(imp_dir));
        for (;;){
            cand = path_join(ancestor, imp);
            norm = normalize_path(cand);
            if (is_regular_file(norm)){ found = norm; free(cand); break; }
            free(norm);
            free(cand);
            char *parent = path_dirname(ancestor);
            int same = strcmp(parent, ancestor) == 0;
            free(ancestor);
            ancestor = parent;
            if (same) break;
        }
        free(ancestor);
    }
    if (!found && exe_dir){
        const char *suffixes[] = {"%s/%s", "%s/../%s", "%s/../../%s", NULL};
        for (int i = 0; suffixes[i] && !found; i++){
            char buf[4096];
            snprintf(buf, sizeof(buf), suffixes[i], exe_dir, imp);
            norm = normalize_path(buf);
            if (is_regular_file(norm)) found = norm; else free(norm);
        }
    }
    free(imp_dir);
    free(cwd_buf);
    free(exe_dir);
    return found;
}
static void imported_free_entry(ImportedFile *e){
    free(e->imp);
    free(e->alias);
    free(e->path);
    free(e->uri);
    free(e->text);
    index_free(&e->index);
    memset(e, 0, sizeof(*e));
}
static void free_doc_imports(LspDoc *doc){
    if (!doc) return;
    for (size_t i = 0; i < doc->import_count; i++)
        imported_free_entry(&doc->imports[i]);
    free(doc->imports);
    doc->imports = NULL;
    doc->import_count = doc->import_cap = 0;
}
/* Parse import statements from text into a fresh entry array. */
static size_t parse_import_list(const char *text, ImportedFile **out){
    ImportedFile *arr = NULL;
    size_t count = 0, cap = 0;
    const char *p = text ? text : "";
    while (*p){
        if (*p == '"'){ p = skip_string(p); continue; }
        if (*p == '\''){ p = skip_char_literal(p); continue; }
        if (p[0] == '/' && p[1] == '/'){ p = skip_line_comment(p); continue; }
        if (!is_ident_start((unsigned char)*p)){ p++; continue; }
        const char *ws = p;
        while (is_ident_char((unsigned char)*p)) p++;
        if (!word_eq(ws, (size_t)(p - ws), "import"))
            continue;
        const char *q = skip_ws(p);
        if (*q != '"') continue;
        const char *close = skip_string(q);
        const char *content_end = close;
        if (content_end > q + 1 && content_end[-1] == '"') content_end--;
        char *imp = xstrdup_range(q + 1, content_end);
        char *alias = NULL;
        const char *r = skip_ws(close);
        if (is_ident_start((unsigned char)*r)){
            const char *as_end = r;
            while (is_ident_char((unsigned char)*as_end)) as_end++;
            if (word_eq(r, (size_t)(as_end - r), "as")){
                const char *a = skip_ws(as_end);
                if (is_ident_start((unsigned char)*a)){
                    const char *a_end = a;
                    while (is_ident_char((unsigned char)*a_end)) a_end++;
                    alias = xstrdup_range(a, a_end);
                }
            }
        }
        if (count == cap){
            size_t next = cap ? cap * 2 : 4;
            ImportedFile *grown = realloc(arr, next * sizeof(*grown));
            if (!grown){ free(imp); free(alias); break; }
            arr = grown;
            cap = next;
        }
        ImportedFile *e = &arr[count];
        memset(e, 0, sizeof(*e));
        e->imp = imp;
        e->alias = alias;
        count++;
        p = close;
    }
    *out = arr;
    return count;
}
static void imported_reload(ImportedFile *e){
    index_free(&e->index);
    free(e->text);
    e->text = NULL;
    e->from_open = 0;
    e->mtime = 0;
    e->source_version = -1;
    if (!e->path)
        return;
    int oi = e->uri ? find_doc(g_docs, g_doc_count, e->uri) : -1;
    if (oi >= 0){
        e->text = xstrdup_range(g_docs[oi].text ? g_docs[oi].text : "", (g_docs[oi].text ? g_docs[oi].text : "") + strlen(g_docs[oi].text ? g_docs[oi].text : ""));
        e->from_open = 1;
        e->source_version = g_docs[oi].version;
    } else {
        e->text = read_whole_file(e->path);
        e->mtime = file_mtime_of(e->path);
    }
    build_index(e->text ? e->text : "", &e->index);
}
static void rebuild_doc_imports(LspDoc *doc){
    free_doc_imports(doc);
    if (!doc || !doc->text)
        return;
    char *doc_path = uri_to_path(doc->uri);
    ImportedFile *arr = NULL;
    size_t count = parse_import_list(doc->text, &arr);
    doc->imports = arr;
    doc->import_count = count;
    doc->import_cap = count;
    /* BFS: resolve each entry, then append its own imports (transitive). */
    for (size_t i = 0; i < doc->import_count; i++){
        ImportedFile *e = &doc->imports[i];
        const char *base = (i == 0 || e->path) ? NULL : NULL;
        (void)base;
        /* importer path: the doc itself for direct imports; for
         * appended (transitive) entries path was resolved when queued */
        if (!e->path){
            const char *importer = doc_path;
            char *resolved = resolve_import_path(importer, e->imp);
            e->path = resolved;
        }
        if (e->path){
            e->uri = uri_from_path(e->path);
            imported_reload(e);
        }
        if (e->text && e->path){
            ImportedFile *subs = NULL;
            size_t nsubs = parse_import_list(e->text, &subs);
            for (size_t si = 0; si < nsubs; si++){
                char *resolved = resolve_import_path(e->path, subs[si].imp);
                int duplicate = 0;
                if (resolved){
                    for (size_t k = 0; k < doc->import_count; k++)
                        if (doc->imports[k].path && strcmp(doc->imports[k].path, resolved) == 0){ duplicate = 1; break; }
                }
                if (duplicate){
                    free(resolved);
                    imported_free_entry(&subs[si]);
                    continue;
                }
                subs[si].path = resolved;
                if (doc->import_count == doc->import_cap){
                    size_t next = doc->import_cap ? doc->import_cap * 2 : 8;
                    ImportedFile *grown = realloc(doc->imports, next * sizeof(*grown));
                    if (!grown){ imported_free_entry(&subs[si]); continue; }
                    doc->imports = grown;
                    doc->import_cap = next;
                    e = &doc->imports[i];
                }
                doc->imports[doc->import_count++] = subs[si];
            }
            free(subs);
        }
    }
    free(doc_path);
}
static void refresh_doc_imports(LspDoc *doc){
    if (!doc) return;
    for (size_t i = 0; i < doc->import_count; i++){
        ImportedFile *e = &doc->imports[i];
        if (!e->path)
            continue;
        int oi = e->uri ? find_doc(g_docs, g_doc_count, e->uri) : -1;
        if (oi >= 0){
            if (!e->from_open || e->source_version != g_docs[oi].version)
                imported_reload(e);
        } else if (e->from_open) {
            imported_reload(e);
        } else {
            long mt = file_mtime_of(e->path);
            if (mt != e->mtime && mt != 0)
                imported_reload(e);
        }
    }
}
static ImportedFile *find_import_by_alias(LspDoc *doc, const char *alias){
    if (!doc || !alias) return NULL;
    for (size_t i = 0; i < doc->import_count; i++)
        if (doc->imports[i].alias && strcmp(doc->imports[i].alias, alias) == 0)
            return &doc->imports[i];
    return NULL;
}
typedef struct {
    const Decl *decl;
    const char *uri;    /* document uri (or file uri for imports) */
    const char *path;   /* display path for hover footers */
    const char *text;   /* text the decl's columns refer to */
} DeclHit;
static int decl_hit_in_index(const DeclIndex *idx, const char *word, size_t len,
                             const char *uri, const char *path, const char *text, DeclHit *hit){
    const Decl *d = idx ? find_decl(idx, word, len) : NULL;
    if (!d) return 0;
    hit->decl = d;
    hit->uri = uri;
    hit->path = path;
    hit->text = text;
    return 1;
}
/* Plain (unqualified) name lookup: own declarations first, then
 * spliced (non-alias) imports in order. */
static int resolve_plain_decl(LspDoc *doc, const char *word, DeclHit *hit){
    if (!doc || !word) return 0;
    if (decl_hit_in_index(&doc->index, word, strlen(word), doc->uri, doc->uri, doc->text ? doc->text : "", hit))
        return 1;
    for (size_t i = 0; i < doc->import_count; i++){
        ImportedFile *e = &doc->imports[i];
        if (e->alias) continue;
        if (decl_hit_in_index(&e->index, word, strlen(word), e->uri, e->path, e->text ? e->text : "", hit))
            return 1;
    }
    return 0;
}
static int resolve_type_hit(LspDoc *doc, const char *type_name, DeclHit *hit){
    if (!doc || !type_name || !type_name[0]) return 0;
    while (*type_name == '*' || *type_name == ' ') type_name++;
    if (strncmp(type_name, "const", 5) == 0){
        type_name += 5;
        while (*type_name == '*' || *type_name == ' ') type_name++;
    }
    {
        char *bare = first_type_ident(type_name);
        int found = 0;
        if (bare && bare[0] && strcmp(bare, type_name) != 0)
            found = resolve_type_hit(doc, bare, hit);
        free(bare);
        if (found) return 1;
    }
    const Decl *d = find_type_decl(&doc->index, type_name);
    if (d){
        hit->decl = d; hit->uri = doc->uri; hit->path = doc->uri; hit->text = doc->text ? doc->text : "";
        return 1;
    }
    for (size_t i = 0; i < doc->import_count; i++){
        ImportedFile *e = &doc->imports[i];
        d = find_type_decl(&e->index, type_name);
        if (d){
            hit->decl = d; hit->uri = e->uri; hit->path = e->path; hit->text = e->text ? e->text : "";
            return 1;
        }
    }
    return 0;
}
/* Owner type decl for `receiver.member`: receiver may be a type
 * name, a variable (its annotated type is used), or an alias.Type. */
static const Decl *owner_type_for_receiver(LspDoc *doc, const char *receiver, DeclHit *hit){
    if (hit) memset(hit, 0, sizeof(*hit));
    if (!doc || !receiver || !receiver[0]) return NULL;
    DeclHit h;
    if (resolve_type_hit(doc, receiver, &h)){
        if (hit) *hit = h;
        return h.decl;
    }
    /* variable of some annotated type (own file, then imports) */
    const DeclIndex *indexes[64];
    size_t ni = 0;
    indexes[ni++] = &doc->index;
    for (size_t i = 0; i < doc->import_count && ni < 64; i++)
        indexes[ni++] = &doc->imports[i].index;
    for (size_t i = 0; i < ni; i++){
        const char *rt = resolve_var_type(indexes[i], receiver);
        if (!rt || !rt[0]) continue;
        char *tn = xstrdup_range(rt, rt + strlen(rt));
        const Decl *owner = NULL;
        DeclHit hh;
        char *dot = strchr(tn, '.');
        if (dot){
            *dot = '\0';
            ImportedFile *imp = find_import_by_alias(doc, tn);
            if (imp){
                owner = find_type_decl(&imp->index, dot + 1);
                if (owner && hit){ hit->decl = owner; hit->uri = imp->uri; hit->path = imp->path; hit->text = imp->text ? imp->text : ""; }
            }
        } else if (resolve_type_hit(doc, tn, &hh)) {
            owner = hh.decl;
            if (hit) *hit = hh;
        }
        free(tn);
        if (owner) return owner;
    }
    return NULL;
}
/* Cursor inside an import "..." string? Returns the full string
 * content and its byte column span on the line. */
static int import_string_at(const char *doc_text, long want_line, long want_char,
                            char **content_out, long *cs_out, long *ce_out){
    const char *ls = line_start_at(doc_text, want_line);
    if (!ls) return 0;
    long target = utf16_to_byte(ls, want_char);
    long len = 0;
    while (ls[len] && ls[len] != '\n') len++;
    int in_str = 0;
    long str_start = -1;
    for (long i = 0; i <= len; i++){
        char c = ls[i];
        if (in_str){
            if (c == '\\'){ i++; continue; }
            if (c == '"' || c == '\0'){
                long content_end = i;
                if (target > str_start + 1 - 1 && target > str_start && target <= content_end){
                    /* text before the opening quote must end with `import` */
                    long j = str_start - 1;
                    while (j >= 0 && (ls[j] == ' ' || ls[j] == '\t')) j--;
                    long word_end = j;
                    while (j >= 0 && is_ident_char((unsigned char)ls[j])) j--;
                    if (word_end > j && word_eq(ls + j + 1, (size_t)(word_end - j), "import")){
                        if (content_out) *content_out = xstrdup_range(ls + str_start + 1, ls + content_end);
                        if (cs_out) *cs_out = str_start + 1;
                        if (ce_out) *ce_out = content_end;
                        return 1;
                    }
                }
                in_str = 0;
                if (i >= len) break;
                continue;
            }
            continue;
        }
        if (c == '/' && i + 1 < len && ls[i + 1] == '/')
            break;
        if (c == '\'') { /* char literal: skip crude */
            i++;
            while (i < len && ls[i] != '\''){ if (ls[i] == '\\') i++; i++; }
            continue;
        }
        if (c == '"'){ in_str = 1; str_start = i; }
        if (i >= len) break;
    }
    return 0;
}
/* ---------- .noll file discovery for import completion ---------- */
typedef struct { char **items; size_t count, cap; } StrList;
static void strlist_push(StrList *list, char *owned){
    if (!owned) return;
    for (size_t i = 0; i < list->count; i++)
        if (strcmp(list->items[i], owned) == 0){ free(owned); return; }
    if (list->count == list->cap){
        size_t next = list->cap ? list->cap * 2 : 32;
        char **grown = realloc(list->items, next * sizeof(*grown));
        if (!grown){ free(owned); return; }
        list->items = grown;
        list->cap = next;
    }
    list->items[list->count++] = owned;
}
static void strlist_free(StrList *list){
    for (size_t i = 0; i < list->count; i++) free(list->items[i]);
    free(list->items);
    list->items = NULL;
    list->count = list->cap = 0;
}
static int dir_skipped(const char *name){
    static const char *skip[] = {".git", "build", "node_modules", ".cache", "benchmarks", NULL};
    for (int i = 0; skip[i]; i++)
        if (strcmp(name, skip[i]) == 0) return 1;
    return 0;
}
static void walk_noll_files(const char *dir, int depth, StrList *out){
    if (!dir || depth < 0) return;
    DIR *handle = opendir(dir);
    if (!handle) return;
    struct dirent *ent;
    while ((ent = readdir(handle)) != NULL){
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        char *full = path_join(dir, name);
        struct stat st;
        if (stat(full, &st) != 0){ free(full); continue; }
        if (S_ISDIR(st.st_mode)){
            if (name[0] != '.' && !dir_skipped(name) && depth > 0)
                walk_noll_files(full, depth - 1, out);
        } else if (S_ISREG(st.st_mode)){
            size_t nl = strlen(name);
            if (nl > 5 && strcmp(name + nl - 5, ".noll") == 0){
                char *norm = normalize_path(full);
                strlist_push(out, norm);
            }
        }
        free(full);
    }
    closedir(handle);
}
static char *project_root_of(const char *dir){
    if (!dir) return NULL;
    char *cur = xstrdup_range(dir, dir + strlen(dir));
    for (;;){
        char *git = path_join(cur, ".git");
        int has_git = access(git, F_OK) == 0;
        free(git);
        char *toml = path_join(cur, "noll.toml");
        int has_toml = access(toml, F_OK) == 0;
        free(toml);
        char *std = path_join(cur, "std");
        int has_std = access(std, F_OK) == 0;
        free(std);
        if (has_git || has_toml || has_std)
            return cur;
        char *parent = path_dirname(cur);
        int same = strcmp(parent, cur) == 0;
        free(cur);
        cur = parent;
        if (same) break;
    }
    return cur;
}
static char *relative_path(const char *from_dir, const char *to_path){
    if (!from_dir || !to_path || from_dir[0] != '/' || to_path[0] != '/')
        return xstrdup_range(to_path, to_path + strlen(to_path));
    char *from_copy = xstrdup_range(from_dir, from_dir + strlen(from_dir));
    char *to_copy = xstrdup_range(to_path, to_path + strlen(to_path));
    char **fc = NULL, **tc = NULL;
    size_t fn = 0, tn = 0;
    char *save = NULL;
    for (char *tok = strtok_r(from_copy, "/", &save); tok; tok = strtok_r(NULL, "/", &save)){
        if (strcmp(tok, ".") != 0){ fc = realloc(fc, (fn + 1) * sizeof(*fc)); fc[fn++] = tok; }
    }
    save = NULL;
    for (char *tok = strtok_r(to_copy, "/", &save); tok; tok = strtok_r(NULL, "/", &save)){
        if (strcmp(tok, ".") != 0){ tc = realloc(tc, (tn + 1) * sizeof(*tc)); tc[tn++] = tok; }
    }
    size_t common = 0;
    while (common < fn && common < tn && strcmp(fc[common], tc[common]) == 0) common++;
    SB sb;
    sb_init(&sb);
    for (size_t i = common; i < fn; i++) sb_adds(&sb, "../");
    for (size_t i = common; i < tn; i++){
        if (i > common) sb_addc(&sb, '/');
        sb_adds(&sb, tc[i]);
    }
    free(fc);
    free(tc);
    free(from_copy);
    free(to_copy);
    if (!sb.buf){ sb.buf = malloc(1); if (sb.buf) sb.buf[0] = '\0'; }
    return sb.buf;
}
static void peek_file_doc(const char *path, SB *out){
    char *text = read_whole_file(path);
    if (!text){
        sb_printf(out, "Fayl oxunmadı: `%s`", path);
        return;
    }
    DeclIndex tmp;
    build_index(text, &tmp);
    sb_printf(out, "**Fayl:** `%s`\n\n**Elanlar (%zu):**\n", path, tmp.count);
    size_t shown = tmp.count < 10 ? tmp.count : 10;
    for (size_t i = 0; i < shown; i++)
        sb_printf(out, "- `%s %s`\n", tmp.items[i].kind, tmp.items[i].name);
    if (tmp.count > shown)
        sb_printf(out, "- … və daha %zu elan\n", tmp.count - shown);
    index_free(&tmp);
    free(text);
}
static char *build_import_path_completions(LspDoc *doc, long want_line, long want_char){
    if (!doc || !doc->text) return NULL;
    char *content = NULL;
    long cs = 0, ce = 0;
    if (!import_string_at(doc->text, want_line, want_char, &content, &cs, &ce))
        return NULL;
    const char *ls = line_start_at(doc->text, want_line);
    long target = utf16_to_byte(ls, want_char);
    char *partial = xstrdup_range(ls + cs, ls + target);
    char *doc_path = uri_to_path(doc->uri);
    char *doc_dir = doc_path ? path_dirname(doc_path) : xstrdup_range(".", ".");
    StrList files;
    memset(&files, 0, sizeof(files));
    if (g_exe_path){
        char *exe_dir = path_dirname(g_exe_path);
        char *std_dir = path_join(exe_dir, "../std");
        walk_noll_files(std_dir, 3, &files);
        free(std_dir);
        free(exe_dir);
    }
    walk_noll_files(doc_dir, 6, &files);
    char *root = project_root_of(doc_dir);
    if (root && strcmp(root, doc_dir) != 0)
        walk_noll_files(root, 7, &files);
    free(root);
    /* last path component of the partial, for basename matching */
    char *partial_base = xstrdup_range(partial, partial + strlen(partial));
    {
        char *slash = strrchr(partial_base, '/');
        if (slash) memmove(partial_base, slash + 1, strlen(slash + 1) + 1);
    }
    SB r;
    sb_init(&r);
    sb_adds(&r, "{\"isIncomplete\":false,\"items\":[");
    int first = 1;
    size_t emitted = 0;
    for (size_t i = 0; i < files.count && emitted < 200; i++){
        const char *abs_path = files.items[i];
        if (doc_path){
            char *norm_doc = normalize_path(doc_path);
            int is_self = strcmp(norm_doc, abs_path) == 0;
            free(norm_doc);
            if (is_self) continue;
        }
        char *rel = relative_path(doc_dir, abs_path);
        const char *check_rel = rel;
        while (strncmp(check_rel, "../", 3) == 0) check_rel += 3;
        const char *base = strrchr(rel, '/');
        base = base ? base + 1 : rel;
        int matches = partial[0] == '\0' ||
                      strncmp(rel, partial, strlen(partial)) == 0 ||
                      strncmp(check_rel, partial, strlen(partial)) == 0 ||
                      (partial_base[0] && strncmp(base, partial_base, strlen(partial_base)) == 0);
        if (!matches){ free(rel); continue; }
        if (completion_label_seen(&r, rel)){ free(rel); continue; }
        SB md;
        sb_init(&md);
        if (emitted < 60)
            peek_file_doc(abs_path, &md);
        else
            sb_printf(&md, "**Fayl:** `%s`", abs_path);
        sb_printf(&r, "%s{\"label\":", first ? "" : ",");
        sb_quoted(&r, rel);
        sb_adds(&r, ",\"kind\":17,\"filterText\":");
        sb_quoted(&r, rel);
        sb_adds(&r, ",\"detail\":");
        sb_quoted(&r, abs_path);
        sb_adds(&r, ",\"documentation\":{\"kind\":\"markdown\",\"value\":");
        sb_quoted(&r, md.buf ? md.buf : "");
        sb_adds(&r, "},\"textEdit\":{\"range\":");
        sb_range_json(&r, doc->text, want_line, cs, ce);
        sb_adds(&r, ",\"newText\":");
        sb_quoted(&r, rel);
        sb_adds(&r, "}");
        sb_printf(&r, ",\"sortText\":\"030-%s\"}", rel);
        /* sortText contains raw rel; relpath chars are path-safe except quotes/backslash which cannot occur */
        sb_free(&md);
        free(rel);
        first = 0;
        emitted++;
    }
    sb_adds(&r, "]}");
    free(partial);
    free(partial_base);
    free(content);
    free(doc_path);
    free(doc_dir);
    strlist_free(&files);
    return r.buf;
}
static char *replace_range_text(const char *text, long start, long end, const char *new_text){
    size_t tlen = strlen(text);
    size_t nlen = strlen(new_text);
    if (start < 0) start = 0;
    if (end < start) end = start;
    if ((size_t)end > tlen) end = (long)tlen;
    char *out = malloc(tlen - (size_t)(end - start) + nlen + 1);
    if (!out) return NULL;
    memcpy(out, text, (size_t)start);
    memcpy(out + start, new_text, nlen);
    memcpy(out + start + nlen, text + end, tlen - (size_t)end);
    out[tlen - (size_t)(end - start) + nlen] = '\0';
    return out;
}
static void apply_content_changes(LspDoc *doc, const char *body){
    const char *changes_at = json_find_key(body, "contentChanges");
    if (!changes_at) return;
    const char *p = changes_at;
    for (;;){
        const char *q = strstr(p, "\"text\"");
        if (!q) break;
        long sl = -1, sc = -1, el = -1, ec = -1;
        const char *r = NULL;
        for (const char *s = p; s < q; s++){
            if (strncmp(s, "\"range\"", 7) == 0){ r = s; break; }
        }
        if (r){
            const char *sp = json_find_key_from(r, "start");
            const char *ep = json_find_key_from(r, "end");
            if (sp && ep && sp < ep){
                sl = json_parse_long_after(sp, "line");
                sc = json_parse_long_after(sp, "character");
                el = json_parse_long_after(ep, "line");
                ec = json_parse_long_after(ep, "character");
            }
        }
        const char *colon = strchr(q, ':');
        if (!colon) break;
        char *new_text = NULL;
        const char *endptr = NULL;
        if (!json_parse_string_span(colon + 1, &new_text, &endptr))
            break;
        if (sl >= 0 && el >= sl){
            long so = offset_of_line_char(doc->text, sl, sc < 0 ? 0 : sc);
            long eo = offset_of_line_char(doc->text, el, ec < 0 ? 0 : ec);
            char *next = replace_range_text(doc->text, so, eo, new_text);
            free(new_text);
            if (next){ free(doc->text); doc->text = next; }
        } else {
            free(doc->text);
            doc->text = new_text;
            new_text = NULL;
        }
        p = endptr && endptr > q ? endptr : q + 6;
    }
}
static char *uri_to_path(const char *uri){
    if (!uri) return NULL;
    const char *p = uri;
    if (strncmp(p, "file://", 7) == 0){
        p += 7;
        if (*p != '/'){
            const char *slash = strchr(p, '/');
            if (!slash) return NULL;
            p = slash;
        }
    }
    SB sb;
    sb_init(&sb);
    for (; *p; p++){
        if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])){
            sb_addc(&sb, (char)(hex_val(p[1]) * 16 + hex_val(p[2])));
            p += 2;
        } else sb_addc(&sb, *p);
    }
    if (!sb.buf){ sb.buf = malloc(1); if (sb.buf) sb.buf[0] = '\0'; }
    return sb.buf;
}
static unsigned long uri_hash(const char *s){
    unsigned long h = 5381;
    if (!s) return h;
    for (; *s; s++) h = h * 33 + (unsigned char)*s;
    return h;
}

/* ---------- framing ---------- */
static int header_name_eq(const char *line, const char *name){
    size_t i = 0;
    while (name[i] && line[i]){
        if (tolower((unsigned char)line[i]) != tolower((unsigned char)name[i])) return 0;
        i++;
    }
    return name[i] == '\0';
}
static int lsp_write_msg(const char *body){
    fprintf(stdout, "Content-Length: %zu\r\n\r\n%s", strlen(body), body);
    fflush(stdout);
    return 0;
}
static char *lsp_read_body(long *length_out){
    char header[512];
    long length = -1;
    for (;;){
        if (!fgets(header, sizeof(header), stdin))
            return NULL;
        if (header[0] == '\r' || header[0] == '\n' || header[0] == '\0'){
            if (length >= 0) break;
            continue;
        }
        if (header_name_eq(header, "Content-Length:"))
            length = atol(header + 15);
    }
    if (length < 0) return NULL;
    char *body = malloc((size_t)length + 1);
    if (!body) return NULL;
    size_t got = 0;
    while (got < (size_t)length){
        size_t r = fread(body + got, 1, (size_t)length - got, stdin);
        if (r == 0) break;
        got += r;
    }
    body[got] = '\0';
    *length_out = (long)got;
    return body;
}
static void lsp_respond_raw(const char *id_raw, const char *result_json){
    SB resp;
    sb_init(&resp);
    sb_printf(&resp, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":%s}", id_raw ? id_raw : "null", result_json);
    lsp_write_msg(resp.buf ? resp.buf : "{}");
    sb_free(&resp);
}
static void lsp_error_raw(const char *id_raw, int code, const char *message){
    SB resp;
    sb_init(&resp);
    sb_printf(&resp, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"error\":{\"code\":%d,\"message\":",
              id_raw ? id_raw : "null", code);
    sb_quoted(&resp, message ? message : "error");
    sb_adds(&resp, "}}");
    lsp_write_msg(resp.buf ? resp.buf : "{}");
    sb_free(&resp);
}
static void lsp_notify_sb(const char *method, SB *params){
    SB msg;
    sb_init(&msg);
    sb_adds(&msg, "{\"jsonrpc\":\"2.0\",\"method\":");
    sb_quoted(&msg, method);
    sb_adds(&msg, ",\"params\":");
    sb_adds(&msg, params && params->buf ? params->buf : "null");
    sb_addc(&msg, '}');
    lsp_write_msg(msg.buf ? msg.buf : "{}");
    sb_free(&msg);
}

/* Diagnostics via temp file through the driver (check mode).
 * The temp file sits next to the document when possible so that
 * relative imports resolve against the real project layout. */
static void publish_diagnostics(LspDoc *doc, const char *exe_path){
    if (!doc || !doc->uri) return;
    char tmp_path[1024];
    char out_path[1100];
    char *path = uri_to_path(doc->uri);
    unsigned long h = uri_hash(doc->uri);
    int have_tmp = 0;
    if (path){
        char *slash = strrchr(path, '/');
        if (slash && slash != path){
            snprintf(tmp_path, sizeof(tmp_path), "%.*s/.noll-lsp-%lx.noll", (int)(slash - path), path, h);
            have_tmp = 1;
        }
    }
    if (!have_tmp)
        snprintf(tmp_path, sizeof(tmp_path), "/tmp/noll_lsp_doc_%lx.noll", h);
    snprintf(out_path, sizeof(out_path), "%s.o", tmp_path);
    FILE *tf = fopen(tmp_path, "wb");
    NollDriverStatus st = NOLL_DRIVER_IO_ERROR;
    NollDriverDiagnostic diag;
    memset(&diag, 0, sizeof(diag));
    if (tf){
        const char *text = doc->text ? doc->text : "";
        fwrite(text, 1, strlen(text), tf);
        fclose(tf);
        NollDriverOptions opts;
        memset(&opts, 0, sizeof(opts));
        opts.input_path = tmp_path;
        opts.output_path = out_path;
        opts.object_only = 1;
        opts.opt_level = 0;
        opts.optimize = 0;
        opts.executable_path = exe_path;
        st = noll_driver_compile(&opts, &diag);
    }
    SB params;
    sb_init(&params);
    sb_adds(&params, "{\"uri\":");
    sb_quoted(&params, doc->uri);
    sb_adds(&params, ",\"diagnostics\":[");
    if (st != NOLL_DRIVER_OK && tf){
        const char *msg = diag.message ? diag.message : "error";
        long sl = diag.line ? (long)diag.line - 1 : 0;
        long sc = diag.column ? (long)diag.column - 1 : 0;
        if (sl < 0) sl = 0;
        if (sc < 0) sc = 0;
        long sc16 = lsp_char_of(doc->text ? doc->text : "", sl, sc);
        sb_adds(&params, "{\"range\":");
        sb_range_json(&params, doc->text ? doc->text : "", sl, sc, sc + 1);
        /* sb_range_json recomputes chars from byte cols; adjust end: it used sc+1 bytes - correct delta for ASCII; keep */
        sb_printf(&params, ",\"severity\":1,\"source\":\"noll\",\"code\":");
        sb_quoted(&params, noll_driver_stage_string(diag.stage));
        sb_adds(&params, ",\"message\":");
        sb_quoted(&params, msg);
        sb_addc(&params, '}');
        (void)sc16;
    }
    sb_adds(&params, "]}");
    lsp_notify_sb("textDocument/publishDiagnostics", &params);
    sb_free(&params);
    if (tf){
        remove(tmp_path);
        remove(out_path);
    }
    free(path);
}
static void publish_empty_diagnostics(const char *uri){
    if (!uri) return;
    SB params;
    sb_init(&params);
    sb_adds(&params, "{\"uri\":");
    sb_quoted(&params, uri);
    sb_adds(&params, ",\"diagnostics\":[]}");
    lsp_notify_sb("textDocument/publishDiagnostics", &params);
    sb_free(&params);
}

/* Formatting through the same AST printer as `noll fmt`. */
static char *build_format_edits(LspDoc *doc){
    SB out;
    sb_init(&out);
    sb_adds(&out, "[]");
    if (!doc || !doc->text)
        return out.buf;
    char *base_path = uri_to_path(doc->uri);
    Lexer lx;
    Parser pr;
    lexer_init(&lx, doc->text);
    parser_init(&pr, &lx);
    parser_use_base_dir(&pr, base_path ? base_path : "/tmp/noll_lsp_fmt.noll");
    Stmt **items = NULL;
    size_t count = 0;
    int rc = parser_parse_statement_into_keep_imports(&pr, &items, &count);
    if (rc >= 0 && items){
        char *formatted = NULL;
        size_t fsize = 0;
        FILE *ms = open_memstream(&formatted, &fsize);
        if (ms){
            for (size_t i = 0; i < count; i++){
                stmt_print(ms, items[i]);
                fputc('\n', ms);
            }
            fclose(ms);
            long line_count = 0;
            for (size_t i = 0; doc->text[i]; i++)
                if (doc->text[i] == '\n') line_count++;
            sb_free(&out);
            sb_init(&out);
            sb_adds(&out, "[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":");
            sb_printf(&out, "%ld", line_count);
            sb_adds(&out, ",\"character\":0}},\"newText\":");
            sb_quoted(&out, formatted ? formatted : "");
            sb_adds(&out, "}]");
            free(formatted);
        }
    }
    for (size_t i = 0; i < count; i++)
        stmt_free(items[i]);
    free(items);
    free(base_path);
    return out.buf;
}

/* ---------- occurrence consumers ---------- */
typedef struct {
    SB *sb;
    const char *doc;
    const char *uri;
    int first;
    int mode;            /* 0 references, 1 highlight, 2 rename edits */
    long decl_offset;    /* offset of declaration name, -1 if none */
    int include_decl;
    const char *new_name;
} OccCtx;
static void occ_cb(void *vctx, const char *start, const char *end){
    OccCtx *ctx = (OccCtx *)vctx;
    long off = (long)(start - ctx->doc);
    long line, cs;
    line_col_of(ctx->doc, start, &line, &cs);
    long ce = cs + (long)(end - start);
    int is_decl = (ctx->decl_offset >= 0 && off == ctx->decl_offset);
    if (ctx->mode == 0){
        if (is_decl && !ctx->include_decl) return;
        sb_printf(ctx->sb, "%s{\"uri\":", ctx->first ? "" : ",");
        sb_quoted(ctx->sb, ctx->uri ? ctx->uri : "");
        sb_adds(ctx->sb, ",\"range\":");
        sb_range_json(ctx->sb, ctx->doc, line, cs, ce);
        sb_addc(ctx->sb, '}');
        ctx->first = 0;
    } else if (ctx->mode == 1){
        sb_printf(ctx->sb, "%s{\"range\":", ctx->first ? "" : ",");
        sb_range_json(ctx->sb, ctx->doc, line, cs, ce);
        sb_printf(ctx->sb, ",\"kind\":%d}", is_decl ? 3 : 2);
        ctx->first = 0;
    } else {
        sb_printf(ctx->sb, "%s{\"range\":", ctx->first ? "" : ",");
        sb_range_json(ctx->sb, ctx->doc, line, cs, ce);
        sb_adds(ctx->sb, ",\"newText\":");
        sb_quoted(ctx->sb, ctx->new_name ? ctx->new_name : "");
        sb_addc(ctx->sb, '}');
        ctx->first = 0;
    }
}
static int symbol_kind_of(const Decl *d){
    if (strstr(d->kind, "fn")) return 12;
    if (strstr(d->kind, "struct") || strstr(d->kind, "union")) return 23;
    if (strstr(d->kind, "enum")) return 10;
    return 13;
}
static void sb_location(SB *sb, const LspDoc *doc, long line, long cs, long ce){
    sb_adds(sb, "{\"uri\":");
    sb_quoted(sb, doc && doc->uri ? doc->uri : "");
    sb_adds(sb, ",\"range\":");
    sb_range_json(sb, doc ? doc->text : "", line, cs, ce);
    sb_addc(sb, '}');
}
static void sb_location_ex(SB *sb, const char *uri, const char *text, long line, long cs, long ce){
    sb_adds(sb, "{\"uri\":");
    sb_quoted(sb, uri ? uri : "");
    sb_adds(sb, ",\"range\":");
    sb_range_json(sb, text ? text : "", line, cs, ce);
    sb_addc(sb, '}');
}
static int parse_position(const char *body, long *line_out, long *char_out){
    const char *p = json_find_key(body, "position");
    const char *src = p ? p : body;
    *line_out = json_parse_long_after(src, "line");
    *char_out = json_parse_long_after(src, "character");
    return *line_out >= 0;
}
static char *parse_uri_of(const char *body){
    const char *at = json_find_key(body, "uri");
    char *uri = NULL;
    if (at) json_parse_string(at, &uri, NULL);
    return uri;
}
static int method_is(const char *method, const char *target){
    return method && strcmp(method, target) == 0;
}

int noll_lsp_run(const char *executable_path){
    g_docs = NULL;
    g_doc_count = 0;
    g_doc_cap = 0;
    g_exe_path = executable_path;
    int last_idx = -1;
    for (;;){
        long length = -1;
        char *body = lsp_read_body(&length);
        if (!body)
            break;
        char *method = NULL;
        const char *mat = json_find_key(body, "method");
        if (mat) json_parse_string(mat, &method, NULL);
        char *id_raw = json_capture_id(body);
        int is_request = id_raw != NULL;
        if (method && strcmp(method, "exit") == 0){
            free(method);
            free(id_raw);
            free(body);
            break;
        }
        /* ---- document lifecycle ---- */
        if (method && (method_is(method, "textDocument/didOpen") ||
                       method_is(method, "textDocument/didChange") ||
                       method_is(method, "textDocument/didSave"))){
            char *uri = parse_uri_of(body);
            if (uri){
                int di = find_doc(g_docs, g_doc_count, uri);
                if (di < 0){
                    if (g_doc_count == g_doc_cap){
                        size_t next = g_doc_cap ? g_doc_cap * 2 : 4;
                        LspDoc *grown = realloc(g_docs, next * sizeof(*grown));
                        if (!grown){ free(uri); free(method); free(id_raw); free(body); continue; }
                        g_docs = grown;
                        g_doc_cap = next;
                    }
                    di = (int)g_doc_count++;
                    g_docs[di].uri = uri;
                    uri = NULL;
                    g_docs[di].text = xstrdup_range("", "");
                    memset(&g_docs[di].index, 0, sizeof(g_docs[di].index));
                    g_docs[di].version = 0;
                    g_docs[di].imports = NULL;
                    g_docs[di].import_count = 0;
                    g_docs[di].import_cap = 0;
                }
                LspDoc *doc = &g_docs[di];
                int changed = 0;
                if (method_is(method, "textDocument/didChange") && json_find_key(body, "contentChanges")){
                    apply_content_changes(doc, body);
                    changed = 1;
                } else {
                    char *text = NULL;
                    const char *tat = json_find_key(body, "text");
                    if (tat && json_parse_string(tat, &text, NULL)){
                        free(doc->text);
                        doc->text = text;
                        changed = 1;
                    }
                }
                free(uri);
                if (changed){
                    doc->version++;
                    doc_rebuild(doc);
                    last_idx = di;
                    publish_diagnostics(doc, executable_path);
                }
            }
            free(method);
            free(id_raw);
            free(body);
            continue;
        }
        if (method && method_is(method, "textDocument/didClose")){
            char *uri = parse_uri_of(body);
            if (uri){
                int di = find_doc(g_docs, g_doc_count, uri);
                publish_empty_diagnostics(uri);
                if (di >= 0){
                    index_free(&g_docs[di].index);
                    free_doc_imports(&g_docs[di]);
                    free(g_docs[di].uri);
                    free(g_docs[di].text);
                    for (size_t i = (size_t)di + 1; i < g_doc_count; i++)
                        g_docs[i - 1] = g_docs[i];
                    g_doc_count--;
                    if (last_idx >= (int)g_doc_count) last_idx = (int)g_doc_count - 1;
                }
                free(uri);
            }
            free(method);
            free(id_raw);
            free(body);
            continue;
        }
        if (!is_request){
            free(method);
            free(id_raw);
            free(body);
            continue;
        }
        /* ---- select document for this request ---- */
        char *req_uri = parse_uri_of(body);
        int didx = req_uri ? find_doc(g_docs, g_doc_count, req_uri) : -1;
        free(req_uri);
        if (didx < 0 && g_doc_count > 0){
            didx = (last_idx >= 0 && (size_t)last_idx < g_doc_count) ? last_idx : (int)g_doc_count - 1;
        }
        LspDoc *doc = (didx >= 0 && g_doc_count > 0) ? &g_docs[didx] : NULL;
        if (doc) refresh_doc_imports(doc);
        const char *doc_text = doc && doc->text ? doc->text : "";
        const DeclIndex *index = doc ? &doc->index : NULL;
        long want_line = -1, want_char = -1;
        int have_pos = parse_position(body, &want_line, &want_char);
        char *word = NULL;
        long word_cs = 0, word_ce = 0;
        long cursor_off = 0;
        int suppressed = 0;
        if (doc && have_pos){
            cursor_off = offset_of_line_char(doc_text, want_line, want_char < 0 ? 0 : want_char);
            word = word_at(doc_text, want_line, want_char < 0 ? 0 : want_char, &word_cs, &word_ce);
            const char *ls = line_start_at(doc_text, want_line);
            const char *probe = word && ls ? (ls + word_cs) : (doc_text + cursor_off);
            suppressed = (probe >= doc_text && probe <= doc_text + (long)strlen(doc_text)) &&
                         in_string_or_comment(doc_text, probe);
        }
        char *result = NULL;
        int error_responded = 0;
        if (method_is(method, "initialize")){
            if (strstr(body, "\"utf-8\""))
                g_use_utf8 = 1;
            g_snippets = json_bool_key(body, "snippetSupport");
            SB r;
            sb_init(&r);
            sb_adds(&r, "{\"capabilities\":{");
            if (g_use_utf8) sb_adds(&r, "\"positionEncoding\":\"utf-8\",");
            sb_adds(&r,
                "\"textDocumentSync\":{\"openClose\":true,\"change\":2,\"save\":{\"includeText\":true}},"
                "\"hoverProvider\":true,"
                "\"completionProvider\":{\"triggerCharacters\":[\".\",\":\",\"\\\"\"],\"resolveProvider\":true},"
                "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"],\"retriggerCharacters\":[\",\"]},"
                "\"definitionProvider\":true,"
                "\"declarationProvider\":true,"
                "\"typeDefinitionProvider\":true,"
                "\"referencesProvider\":true,"
                "\"documentHighlightProvider\":true,"
                "\"documentSymbolProvider\":true,"
                "\"workspaceSymbolProvider\":true,"
                "\"documentFormattingProvider\":true,"
                "\"renameProvider\":{\"prepareSupport\":true},"
                "\"foldingRangeProvider\":true,"
                "\"semanticTokensProvider\":{\"legend\":{\"tokenTypes\":["
                "\"keyword\",\"type\",\"struct\",\"enum\",\"function\",\"parameter\",\"variable\",\"property\",\"enumMember\",\"number\",\"string\",\"comment\",\"operator\""
                "],\"tokenModifiers\":[\"declaration\",\"defaultLibrary\"]},\"full\":true,\"range\":false}"
                "},\"serverInfo\":{\"name\":\"noll-lsp\",\"version\":\"1.1.0\"}}");
            result = r.buf;
        } else if (method_is(method, "shutdown")){
            result = strdup("null");
        } else if (method_is(method, "textDocument/hover")){
            SB md;
            sb_init(&md);
            int have_md = 0;
            if (doc && have_pos){
                char *imp_content = NULL;
                long ics = 0, ice = 0;
                if (import_string_at(doc_text, want_line, want_char < 0 ? 0 : want_char, &imp_content, &ics, &ice)){
                    (void)ics; (void)ice;
                    char *doc_path = uri_to_path(doc->uri);
                    char *resolved = resolve_import_path(doc_path, imp_content);
                    free(doc_path);
                    if (resolved){
                        char *rtext = read_whole_file(resolved);
                        long fsize = rtext ? (long)strlen(rtext) : 0;
                        free(rtext);
                        sb_printf(&md, "```noll\nimport \"%s\";\n```\n\n**Kitabxana faylı** — `%s`\n\nÖlçü: %ld bayt.\n\n", imp_content, resolved, fsize);
                        peek_file_doc(resolved, &md);
                        have_md = 1;
                    } else {
                        sb_printf(&md, "```noll\nimport \"%s\";\n```\n\n**Fayl tapılmadı** — `%s` həll olunmadı.\n\nAxtarış yerləri: faylın qovluğu, işçi qovluq, layihə kökü (`std/`, `noll.toml`, `.git` olan ən yaxın ata qovluq) və `../std/` (exe yanı).", imp_content, imp_content);
                        have_md = 1;
                    }
                    free(resolved);
                    free(imp_content);
                }
            }
            if (doc && !have_md && !suppressed && word){
                char *receiver = NULL;
                int after_dot = preceded_by_dot(doc_text, want_line, word_cs, &receiver);
                if (after_dot){
                    ImportedFile *imp = receiver ? find_import_by_alias(doc, receiver) : NULL;
                    if (imp){
                        const Decl *dd = find_decl(&imp->index, word, strlen(word));
                        if (dd){
                            hover_md_decl_src(dd, &md, imp->path);
                            have_md = 1;
                        }
                    }
                    if (!have_md){
                        DeclHit ohit;
                        const Decl *owner = owner_type_for_receiver(doc, receiver, &ohit);
                        const char *owner_path = ohit.path;
                        const Named *mem = NULL;
                        if (owner)
                            for (size_t i = 0; i < owner->member_count; i++)
                                if (strcmp(owner->members[i].name, word) == 0){ mem = &owner->members[i]; break; }
                        if (!mem){
                            for (size_t i = 0; i < index->count && !mem; i++){
                                const Decl *cand = &index->items[i];
                                if (!cand->member_count) continue;
                                if (!strstr(cand->kind, "struct") && !strstr(cand->kind, "union") && !strstr(cand->kind, "enum")) continue;
                                for (size_t mi = 0; mi < cand->member_count; mi++)
                                    if (strcmp(cand->members[mi].name, word) == 0){ owner = cand; mem = &cand->members[mi]; owner_path = NULL; break; }
                            }
                        }
                        if (!mem){
                            for (size_t ii = 0; ii < doc->import_count && !mem; ii++){
                                ImportedFile *e = &doc->imports[ii];
                                for (size_t ci = 0; ci < e->index.count && !mem; ci++){
                                    const Decl *cand = &e->index.items[ci];
                                    if (!cand->member_count) continue;
                                    if (!strstr(cand->kind, "struct") && !strstr(cand->kind, "union") && !strstr(cand->kind, "enum")) continue;
                                    for (size_t mi = 0; mi < cand->member_count; mi++)
                                        if (strcmp(cand->members[mi].name, word) == 0){ owner = cand; mem = &cand->members[mi]; owner_path = e->path; break; }
                                }
                            }
                        }
                        if (mem && owner){
                            sb_printf(&md, "```noll\n%s.%s: %s\n```\n\n**%s** — %s-in %s.\n\nSətir %ld-də elan olunub.",
                                      owner->name, mem->name, mem->type ? mem->type : "",
                                      mem->name, owner->name,
                                      strstr(owner->kind, "enum") ? "variantı" : "sahəsi", mem->line + 1);
                            if (owner_path)
                                sb_printf(&md, "\n\n**Fayl:** `%s`", owner_path);
                            have_md = 1;
                        }
                    }
                }
                free(receiver);
                if (!have_md){
                    const Decl *d = find_decl(index, word, strlen(word));
                    if (d){
                        hover_md_decl(d, &md);
                        have_md = 1;
                    }
                }
                if (!have_md){
                    DeclHit hit;
                    if (resolve_plain_decl(doc, word, &hit)){
                        hover_md_decl_src(hit.decl, &md, (hit.path && doc->uri && strcmp(hit.path, doc->uri) != 0) ? hit.path : NULL);
                        have_md = 1;
                    }
                }
                if (!have_md){
                    /* parameter of some function (own file, then imports) */
                    for (size_t i = 0; i < index->count && !have_md; i++){
                        const Decl *fd = &index->items[i];
                        for (size_t pi = 0; pi < fd->param_count; pi++){
                            if (strcmp(fd->params[pi].name, word) == 0){
                                sb_printf(&md, "```noll\n%s: %s\n```\n\n**parametr** — `%s` funksiyasının parametri.\n\n```noll\n%s\n```",
                                          word, fd->params[pi].type && fd->params[pi].type[0] ? fd->params[pi].type : "f64",
                                          fd->name, fd->signature ? fd->signature : fd->name);
                                have_md = 1;
                                break;
                            }
                        }
                    }
                    for (size_t ii = 0; ii < doc->import_count && !have_md; ii++){
                        ImportedFile *e = &doc->imports[ii];
                        for (size_t i = 0; i < e->index.count && !have_md; i++){
                            const Decl *fd = &e->index.items[i];
                            for (size_t pi = 0; pi < fd->param_count; pi++){
                                if (strcmp(fd->params[pi].name, word) == 0){
                                    sb_printf(&md, "```noll\n%s: %s\n```\n\n**parametr** — `%s` funksiyasının parametri.\n\n```noll\n%s\n```\n\n**Fayl:** `%s`",
                                              word, fd->params[pi].type && fd->params[pi].type[0] ? fd->params[pi].type : "f64",
                                              fd->name, fd->signature ? fd->signature : fd->name,
                                              e->path ? e->path : "");
                                    have_md = 1;
                                    break;
                                }
                            }
                        }
                    }
                }
                if (!have_md){
                    const DocEntry *e = kb_find(word);
                    if (e){ hover_md_kb(e, &md); have_md = 1; }
                }
            }
            if (doc && !have_md && !word && !suppressed && have_pos){
                long op_start = 0;
                const char *op = symbol_at(doc_text, want_line, want_char < 0 ? 0 : want_char, &op_start);
                if (op){
                    const DocEntry *e = kb_find_op(op);
                    if (e){ hover_md_kb(e, &md); have_md = 1; }
                }
            }
            if (have_md){
                SB r;
                sb_init(&r);
                sb_adds(&r, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
                sb_quoted(&r, md.buf ? md.buf : "");
                sb_adds(&r, "}}");
                result = r.buf;
            } else {
                result = strdup("null");
            }
            sb_free(&md);
        } else if (doc && (method_is(method, "textDocument/definition") ||
                           method_is(method, "textDocument/declaration") ||
                           method_is(method, "textDocument/typeDefinition"))){
            SB r;
            sb_init(&r);
            int done = 0;
            if (have_pos){
                char *imp_content = NULL;
                long ics = 0, ice = 0;
                if (import_string_at(doc_text, want_line, want_char < 0 ? 0 : want_char, &imp_content, &ics, &ice)){
                    (void)ics; (void)ice;
                    char *doc_path = uri_to_path(doc->uri);
                    char *resolved = resolve_import_path(doc_path, imp_content);
                    free(doc_path);
                    if (resolved){
                        char *furi = uri_from_path(resolved);
                        sb_location_ex(&r, furi, "", 0, 0, 0);
                        free(furi);
                        done = 1;
                    }
                    free(resolved);
                    free(imp_content);
                }
            }
            if (!done && word && !suppressed){
                if (method_is(method, "textDocument/typeDefinition")){
                    DeclHit hit;
                    if (resolve_type_hit(doc, word, &hit)){
                        sb_location_ex(&r, hit.uri, hit.text, hit.decl->line, hit.decl->col_start, hit.decl->col_end);
                        done = 1;
                    } else {
                        /* variable -> its annotated type */
                        DeclHit ohit;
                        const Decl *owner = owner_type_for_receiver(doc, word, &ohit);
                        if (owner && ohit.decl){
                            sb_location_ex(&r, ohit.uri, ohit.text, ohit.decl->line, ohit.decl->col_start, ohit.decl->col_end);
                            done = 1;
                        } else {
                            char *tn = NULL;
                            const char *rt = resolve_var_type(index, word);
                            if (rt && rt[0]) tn = xstrdup_range(rt, rt + strlen(rt));
                            const Decl *ld = find_decl(index, word, strlen(word));
                            if (!tn && ld && ld->type_name && ld->type_name[0])
                                tn = xstrdup_range(ld->type_name, ld->type_name + strlen(ld->type_name));
                            if (tn && resolve_type_hit(doc, tn, &hit)){
                                sb_location_ex(&r, hit.uri, hit.text, hit.decl->line, hit.decl->col_start, hit.decl->col_end);
                                done = 1;
                            }
                            free(tn);
                        }
                    }
                } else {
                    char *receiver = NULL;
                    int after_dot = preceded_by_dot(doc_text, want_line, word_cs, &receiver);
                    const Named *mem = NULL;
                    const Decl *owner = NULL;
                    DeclHit ohit;
                    memset(&ohit, 0, sizeof(ohit));
                    if (after_dot){
                        ImportedFile *imp = receiver ? find_import_by_alias(doc, receiver) : NULL;
                        if (imp){
                            const Decl *dd = find_decl(&imp->index, word, strlen(word));
                            if (dd){
                                sb_location_ex(&r, imp->uri, imp->text ? imp->text : "", dd->line, dd->col_start, dd->col_end);
                                done = 1;
                            }
                        }
                        if (!done){
                            owner = owner_type_for_receiver(doc, receiver, &ohit);
                            if (owner)
                                for (size_t i = 0; i < owner->member_count; i++)
                                    if (strcmp(owner->members[i].name, word) == 0){ mem = &owner->members[i]; break; }
                            if (!mem){
                                for (size_t i = 0; i < index->count && !mem; i++){
                                    const Decl *cand = &index->items[i];
                                    if (!cand->member_count) continue;
                                    for (size_t mi = 0; mi < cand->member_count; mi++)
                                        if (strcmp(cand->members[mi].name, word) == 0){ owner = cand; mem = &cand->members[mi]; break; }
                                }
                                if (mem && owner){
                                    sb_location(&r, doc, mem->line, mem->col_start, mem->col_end);
                                    done = 1;
                                    mem = NULL;
                                    owner = NULL;
                                }
                            }
                            if (!mem && !done){
                                for (size_t ii = 0; ii < doc->import_count && !mem; ii++){
                                    ImportedFile *e = &doc->imports[ii];
                                    for (size_t ci = 0; ci < e->index.count && !mem; ci++){
                                        const Decl *cand = &e->index.items[ci];
                                        if (!cand->member_count) continue;
                                        for (size_t mi = 0; mi < cand->member_count; mi++)
                                            if (strcmp(cand->members[mi].name, word) == 0){ owner = cand; mem = &cand->members[mi]; ohit.uri = e->uri; ohit.text = e->text ? e->text : ""; break; }
                                    }
                                }
                            }
                            if (mem && owner){
                                sb_location_ex(&r, ohit.uri, ohit.text, mem->line, mem->col_start, mem->col_end);
                                done = 1;
                            }
                        }
                    }
                    free(receiver);
                    if (!done){
                        const Decl *d = find_decl(index, word, strlen(word));
                        if (d){
                            sb_location(&r, doc, d->line, d->col_start, d->col_end);
                            done = 1;
                        }
                    }
                    if (!done){
                        DeclHit hit;
                        if (resolve_plain_decl(doc, word, &hit)){
                            sb_location_ex(&r, hit.uri, hit.text, hit.decl->line, hit.decl->col_start, hit.decl->col_end);
                            done = 1;
                        }
                    }
                    if (!done){
                        for (size_t i = 0; i < index->count && !done; i++){
                            const Decl *fd = &index->items[i];
                            for (size_t pi = 0; pi < fd->param_count; pi++)
                                if (strcmp(fd->params[pi].name, word) == 0){
                                    sb_location(&r, doc, fd->params[pi].line, fd->params[pi].col_start, fd->params[pi].col_end);
                                    done = 1;
                                    break;
                                }
                        }
                    }
                }
            }
            result = done ? r.buf : strdup("null");
            if (!done) sb_free(&r);
        } else if (doc && method_is(method, "textDocument/completion")){
            char *file_result = (doc && have_pos) ? build_import_path_completions(doc, want_line, want_char < 0 ? 0 : want_char) : NULL;
            if (file_result){
                result = file_result;
            } else {
            SB r;
            sb_init(&r);
            sb_adds(&r, "{\"isIncomplete\":false,\"items\":[");
            int first = 1;
            if (!suppressed){
                const char *prefix = word ? word : "";
                size_t plen = word ? strlen(word) : 0;
                long cursor_byte = 0;
                {
                    const char *ls = line_start_at(doc_text, want_line);
                    cursor_byte = ls ? ((doc_text + cursor_off) - ls) : 0;
                }
                long probe_col = word ? word_cs : cursor_byte;
                if (word && have_pos){
                    long before = cursor_byte - word_cs;
                    if (before < 0) before = 0;
                    if (before < (long)plen) plen = (size_t)before;
                }
                char *receiver = NULL;
                int after_dot = have_pos ? preceded_by_dot(doc_text, want_line, probe_col, &receiver) : 0;
                if (after_dot){
                    int alias_done = 0;
                    if (receiver){
                        ImportedFile *imp = find_import_by_alias(doc, receiver);
                        if (imp){
                            size_t pub_count = 0;
                            for (size_t i = 0; i < imp->index.count; i++)
                                if (strstr(imp->index.items[i].kind, "pub")) pub_count++;
                            for (size_t i = 0; i < imp->index.count; i++){
                                const Decl *d = &imp->index.items[i];
                                if (pub_count > 0 && !strstr(d->kind, "pub")) continue;
                                if (plen && strncmp(d->name, prefix, plen) != 0) continue;
                                SB md;
                                sb_init(&md);
                                hover_md_decl_src(d, &md, imp->path);
                                append_completion(&r, &first, 5, decl_completion_kind(d), d->name, d->signature, md.buf, d->name, 0);
                                sb_free(&md);
                            }
                            alias_done = 1;
                        }
                    }
                    if (!alias_done){
                        DeclHit ohit;
                        const Decl *owner = owner_type_for_receiver(doc, receiver, &ohit);
                        if (owner){
                            append_member_completions(&r, &first, owner, prefix, plen);
                        } else {
                            for (size_t i = 0; i < index->count; i++){
                                const Decl *cand = &index->items[i];
                                if (strstr(cand->kind, "struct") || strstr(cand->kind, "union") || strstr(cand->kind, "enum"))
                                    append_member_completions(&r, &first, cand, prefix, plen);
                            }
                            for (size_t ii = 0; ii < doc->import_count; ii++){
                                ImportedFile *e = &doc->imports[ii];
                                for (size_t i = 0; i < e->index.count; i++){
                                    const Decl *cand = &e->index.items[i];
                                    if (strstr(cand->kind, "struct") || strstr(cand->kind, "union") || strstr(cand->kind, "enum"))
                                        append_member_completions(&r, &first, cand, prefix, plen);
                                }
                            }
                        }
                    }
                } else {
                    /* after ':' -> types only */
                    int type_only = 0;
                    {
                        const char *ls = line_start_at(doc_text, want_line);
                        if (ls){
                            long i = probe_col - 1;
                            while (i >= 0 && (ls[i] == ' ' || ls[i] == '\t')) i--;
                            if (i >= 0 && ls[i] == ':') type_only = 1;
                        }
                    }
                    if (!type_only && g_snippets){
                        for (int si = 0; lsp_snippets[si].label; si++){
                            const SnippetEntry *sn = &lsp_snippets[si];
                            if (plen && strncmp(sn->label, prefix, plen) != 0) continue;
                            append_completion(&r, &first, 1, 15, sn->label, sn->detail, sn->doc, sn->snippet, 1);
                        }
                    }
                    for (int ki = 0; lsp_kb[ki].name; ki++){
                        const DocEntry *e = &lsp_kb[ki];
                        if (strcmp(e->cat, "operator") == 0) continue;
                        if (type_only && strcmp(e->cat, "type") != 0) continue;
                        if (plen && strncmp(e->name, prefix, plen) != 0) continue;
                        SB md;
                        sb_init(&md);
                        append_kb_doc_md(e, &md);
                        int kind = strcmp(e->cat, "keyword") == 0 ? 14 :
                                   strcmp(e->cat, "type") == 0 ? 25 : 3;
                        int rank = strcmp(e->cat, "keyword") == 0 ? 10 :
                                   strcmp(e->cat, "type") == 0 ? 11 : 12;
                        append_completion(&r, &first, rank, kind, e->name, e->signature, md.buf, e->name, 0);
                        sb_free(&md);
                    }
                    if (!type_only){
                        for (size_t di = 0; di < index->count; di++){
                            const Decl *d = &index->items[di];
                            if (plen && strncmp(d->name, prefix, plen) != 0) continue;
                            SB md;
                            sb_init(&md);
                            hover_md_decl(d, &md);
                            append_completion(&r, &first, 20, decl_completion_kind(d), d->name, d->signature, md.buf, d->name, 0);
                            sb_free(&md);
                        }
                        for (size_t ii = 0; ii < doc->import_count; ii++){
                            ImportedFile *e = &doc->imports[ii];
                            if (e->alias) continue;
                            for (size_t di = 0; di < e->index.count; di++){
                                const Decl *d = &e->index.items[di];
                                if (plen && strncmp(d->name, prefix, plen) != 0) continue;
                                SB md;
                                sb_init(&md);
                                hover_md_decl_src(d, &md, e->path);
                                append_completion(&r, &first, 21, decl_completion_kind(d), d->name, d->signature, md.buf, d->name, 0);
                                sb_free(&md);
                            }
                        }
                        for (size_t di = 0; di < index->count; di++){
                            const Decl *d = &index->items[di];
                            for (size_t pi = 0; pi < d->param_count; pi++){
                                const Named *pm = &d->params[pi];
                                if (plen && strncmp(pm->name, prefix, plen) != 0) continue;
                                SB md;
                                sb_init(&md);
                                sb_printf(&md, "`%s: %s` — `%s` parametri.", pm->name, pm->type && pm->type[0] ? pm->type : "f64", d->name);
                                append_completion(&r, &first, 25, 6, pm->name, pm->type, md.buf, pm->name, 0);
                                sb_free(&md);
                            }
                        }
                    } else {
                        for (size_t di = 0; di < index->count; di++){
                            const Decl *d = &index->items[di];
                            if (!strstr(d->kind, "struct") && !strstr(d->kind, "union") && !strstr(d->kind, "enum")) continue;
                            if (plen && strncmp(d->name, prefix, plen) != 0) continue;
                            SB md;
                            sb_init(&md);
                            hover_md_decl(d, &md);
                            append_completion(&r, &first, 11, 25, d->name, d->signature, md.buf, d->name, 0);
                            sb_free(&md);
                        }
                        for (size_t ii = 0; ii < doc->import_count; ii++){
                            ImportedFile *e = &doc->imports[ii];
                            if (e->alias) continue;
                            for (size_t di = 0; di < e->index.count; di++){
                                const Decl *d = &e->index.items[di];
                                if (!strstr(d->kind, "struct") && !strstr(d->kind, "union") && !strstr(d->kind, "enum")) continue;
                                if (plen && strncmp(d->name, prefix, plen) != 0) continue;
                                SB md;
                                sb_init(&md);
                                hover_md_decl_src(d, &md, e->path);
                                append_completion(&r, &first, 11, 25, d->name, d->signature, md.buf, d->name, 0);
                                sb_free(&md);
                            }
                        }
                    }
                }
                free(receiver);
            }
            sb_adds(&r, "]}");
            result = r.buf;
            }
        } else if (method_is(method, "textDocument/completionItem/resolve")){
            char *label = NULL;
            const char *lat = json_find_key(body, "label");
            if (lat) json_parse_string(lat, &label, NULL);
            SB r;
            sb_init(&r);
            sb_adds(&r, "{\"label\":");
            sb_quoted(&r, label ? label : "");
            int kind = 6;
            const DocEntry *e = label ? kb_find(label) : NULL;
            if (e){
                kind = strcmp(e->cat, "keyword") == 0 ? 14 : strcmp(e->cat, "type") == 0 ? 25 : 3;
                sb_printf(&r, ",\"kind\":%d,\"detail\":", kind);
                sb_quoted(&r, e->signature);
                SB md;
                sb_init(&md);
                hover_md_kb(e, &md);
                sb_adds(&r, ",\"documentation\":{\"kind\":\"markdown\",\"value\":");
                sb_quoted(&r, md.buf ? md.buf : "");
                sb_adds(&r, "}}");
                sb_free(&md);
            } else {
                const Decl *d = NULL;
                DeclHit rhit;
                memset(&rhit, 0, sizeof(rhit));
                if (doc && label) d = find_decl(index, label, strlen(label));
                if (!d && doc && label && resolve_plain_decl(doc, label, &rhit)) d = rhit.decl;
                if (!d && label){
                    for (size_t di3 = 0; di3 < g_doc_count && !d; di3++)
                        if (resolve_plain_decl(&g_docs[di3], label, &rhit)) d = rhit.decl;
                }
                if (d){
                    kind = decl_completion_kind(d);
                    sb_printf(&r, ",\"kind\":%d,\"detail\":", kind);
                    sb_quoted(&r, d->signature ? d->signature : "");
                    SB md;
                    sb_init(&md);
                    hover_md_decl_src(d, &md, (rhit.decl == d && rhit.path && doc && doc->uri && strcmp(rhit.path, doc->uri) != 0) ? rhit.path : NULL);
                    sb_adds(&r, ",\"documentation\":{\"kind\":\"markdown\",\"value\":");
                    sb_quoted(&r, md.buf ? md.buf : "");
                    sb_adds(&r, "}}");
                    sb_free(&md);
                } else {
                    sb_printf(&r, ",\"kind\":%d}", kind);
                }
            }
            free(label);
            result = r.buf;
        } else if (doc && method_is(method, "textDocument/signatureHelp") && have_pos && !suppressed){
            char *call_name = NULL;
            size_t call_nlen = 0;
            long active = 0;
            SB r;
            sb_init(&r);
            int done = 0;
            if (find_call_context(doc_text, cursor_off, &call_name, &call_nlen, &active)){
                const char *sig = NULL;
                const Decl *fd = find_decl(index, call_name, call_nlen);
                const DocEntry *e = fd ? NULL : kb_find(call_name);
                DeclHit shit;
                memset(&shit, 0, sizeof(shit));
                if (!fd && !e){
                    char *dot = strchr(call_name, '.');
                    if (dot){
                        *dot = '\0';
                        ImportedFile *imp = find_import_by_alias(doc, call_name);
                        if (imp) fd = find_decl(&imp->index, dot + 1, strlen(dot + 1));
                        if (!fd){
                            DeclHit ohit;
                            const Decl *owner = owner_type_for_receiver(doc, call_name, &ohit);
                            if (owner){
                                for (size_t mi = 0; mi < owner->member_count; mi++){
                                    if (strcmp(owner->members[mi].name, dot + 1) == 0){
                                        static char sigbuf[512];
                                        snprintf(sigbuf, sizeof(sigbuf), "%s.%s(%s)", owner->name, owner->members[mi].name,
                                                 owner->members[mi].type ? owner->members[mi].type : "");
                                        sig = sigbuf;
                                        break;
                                    }
                                }
                            }
                        }
                        *dot = '.';
                    } else if (resolve_plain_decl(doc, call_name, &shit)) {
                        fd = shit.decl;
                    }
                }
                const Named *params = NULL;
                size_t param_count = 0;
                Range *ranges = NULL;
                size_t nr = 0;
                if (!fd && !e && sig){
                    nr = split_signature_params(sig, &ranges);
                } else if (fd){
                    sig = fd->signature;
                    params = fd->params;
                    param_count = fd->param_count;
                } else if (e){
                    sig = e->signature;
                    nr = split_signature_params(sig, &ranges);
                }
                if (sig){
                    sb_adds(&r, "{\"signatures\":[{\"label\":");
                    sb_quoted(&r, sig);
                    sb_adds(&r, ",\"parameters\":[");
                    size_t total = fd ? param_count : nr;
                    long act = active;
                    if (total > 0 && act >= (long)total) act = (long)total - 1;
                    if (act < 0) act = 0;
                    for (size_t pi = 0; pi < total; pi++){
                        char *plabel = NULL;
                        const char *pdoc = "";
                        static char pdocbuf[256];
                        if (fd){
                            snprintf(pdocbuf, sizeof(pdocbuf), "%s", params[pi].type ? params[pi].type : "");
                            pdoc = pdocbuf;
                            SB lb;
                            sb_init(&lb);
                            sb_adds(&lb, params[pi].name);
                            if (params[pi].type && params[pi].type[0]){ sb_adds(&lb, ": "); sb_adds(&lb, params[pi].type); }
                            plabel = lb.buf;
                        } else {
                            plabel = xstrdup_trim_range(ranges[pi].start, ranges[pi].end);
                        }
                        sb_printf(&r, "%s{\"label\":", pi ? "," : "");
                        sb_quoted(&r, plabel ? plabel : "");
                        if (pdoc[0]){
                            sb_adds(&r, ",\"documentation\":");
                            sb_quoted(&r, pdoc);
                        }
                        sb_addc(&r, '}');
                        free(plabel);
                    }
                    sb_printf(&r, "]}],\"activeSignature\":0,\"activeParameter\":%ld}", act);
                    done = 1;
                }
                free(ranges);
                free(call_name);
            }
            result = done ? r.buf : strdup("null");
            if (!done) sb_free(&r);
        } else if (doc && (method_is(method, "textDocument/references") ||
                           method_is(method, "textDocument/documentHighlight"))){
            SB r;
            sb_init(&r);
            sb_addc(&r, '[');
            if (word && !suppressed){
                long decl_off = -1;
                const Decl *d = find_decl(index, word, strlen(word));
                if (d) decl_off = d->offset;
                if (decl_off < 0){
                    for (size_t i = 0; i < index->count && decl_off < 0; i++){
                        const Decl *fd = &index->items[i];
                        for (size_t pi = 0; pi < fd->param_count; pi++)
                            if (strcmp(fd->params[pi].name, word) == 0){ decl_off = fd->params[pi].offset; break; }
                        for (size_t mi = 0; mi < fd->member_count; mi++)
                            if (strcmp(fd->members[mi].name, word) == 0){ decl_off = fd->members[mi].offset; break; }
                    }
                }
                OccCtx ctx;
                ctx.sb = &r;
                ctx.doc = doc_text;
                ctx.uri = doc->uri;
                ctx.first = 1;
                ctx.mode = method_is(method, "textDocument/documentHighlight") ? 1 : 0;
                ctx.decl_offset = decl_off;
                ctx.include_decl = json_find_key(body, "includeDeclaration") ? json_bool_key(body, "includeDeclaration") : 1;
                ctx.new_name = NULL;
                for_each_occurrence(doc_text, word, strlen(word), occ_cb, &ctx);
            }
            sb_addc(&r, ']');
            result = r.buf;
        } else if (doc && method_is(method, "textDocument/prepareRename")){
            if (word && !suppressed){
                SB r;
                sb_init(&r);
                sb_adds(&r, "{\"range\":");
                sb_range_json(&r, doc_text, want_line, word_cs, word_ce);
                sb_adds(&r, ",\"placeholder\":");
                sb_quoted(&r, word);
                sb_addc(&r, '}');
                result = r.buf;
            } else {
                result = strdup("null");
            }
        } else if (doc && method_is(method, "textDocument/rename")){
            char *new_name = NULL;
            const char *nat = json_find_key(body, "newName");
            if (nat) json_parse_string(nat, &new_name, NULL);
            int valid = new_name && new_name[0] && is_ident_start((unsigned char)new_name[0]);
            if (valid)
                for (const char *p = new_name; *p; p++)
                    if (!is_ident_char((unsigned char)*p)) valid = 0;
            if (word && !suppressed && valid){
                long decl_off = -1;
                const Decl *d = find_decl(index, word, strlen(word));
                if (d) decl_off = d->offset;
                SB r;
                sb_init(&r);
                sb_adds(&r, "{\"changes\":{");
                sb_quoted(&r, doc->uri ? doc->uri : "");
                sb_adds(&r, ":[");
                OccCtx ctx;
                ctx.sb = &r;
                ctx.doc = doc_text;
                ctx.uri = doc->uri;
                ctx.first = 1;
                ctx.mode = 2;
                ctx.decl_offset = decl_off;
                ctx.include_decl = 1;
                ctx.new_name = new_name;
                for_each_occurrence(doc_text, word, strlen(word), occ_cb, &ctx);
                sb_adds(&r, "]}}");
                result = r.buf;
            } else {
                result = strdup("null");
            }
            free(new_name);
        } else if (method_is(method, "textDocument/documentSymbol")){
            SB r;
            sb_init(&r);
            sb_addc(&r, '[');
            int first = 1;
            if (doc){
                for (size_t i = 0; i < index->count; i++){
                    const Decl *d = &index->items[i];
                    sb_printf(&r, "%s{\"name\":", first ? "" : ",");
                    sb_quoted(&r, d->name);
                    sb_printf(&r, ",\"kind\":%d,\"range\":{\"start\":{\"line\":%ld,\"character\":0},\"end\":{\"line\":%ld,\"character\":%ld}},\"selectionRange\":",
                              symbol_kind_of(d), d->line, d->end_line, lsp_char_of(doc_text, d->end_line, d->end_col));
                    sb_range_json(&r, doc_text, d->line, d->col_start, d->col_end);
                    if (d->doc_comment && d->doc_comment[0]){
                        sb_adds(&r, ",\"detail\":");
                        sb_quoted(&r, d->doc_comment);
                    }
                    sb_addc(&r, '}');
                    first = 0;
                }
            }
            sb_addc(&r, ']');
            result = r.buf;
        } else if (method_is(method, "workspace/symbol")){
            char *query = NULL;
            const char *qat = json_find_key(body, "query");
            if (qat) json_parse_string(qat, &query, NULL);
            SB r;
            sb_init(&r);
            sb_addc(&r, '[');
            int first = 1;
            for (size_t di2 = 0; di2 < g_doc_count; di2++){
                const LspDoc *anydoc = &g_docs[di2];
                const char *anytext = anydoc->text ? anydoc->text : "";
                for (size_t i = 0; i < anydoc->index.count; i++){
                    const Decl *d = &anydoc->index.items[i];
                    if (query && query[0] && !strstr(d->name, query)) continue;
                    sb_printf(&r, "%s{\"name\":", first ? "" : ",");
                    sb_quoted(&r, d->name);
                    sb_printf(&r, ",\"kind\":%d,\"location\":", symbol_kind_of(d));
                    sb_location(&r, anydoc, d->line, d->col_start, d->col_end);
                    (void)anytext;
                    sb_addc(&r, '}');
                    first = 0;
                }
            }
            for (size_t di2 = 0; di2 < g_doc_count; di2++){
                const LspDoc *anydoc = &g_docs[di2];
                for (size_t ii = 0; ii < anydoc->import_count; ii++){
                    const ImportedFile *e = &anydoc->imports[ii];
                    if (!e->path) continue;
                    if (find_doc(g_docs, g_doc_count, e->uri) >= 0) continue;
                    for (size_t i = 0; i < e->index.count; i++){
                        const Decl *d = &e->index.items[i];
                        if (query && query[0] && !strstr(d->name, query)) continue;
                        sb_printf(&r, "%s{\"name\":", first ? "" : ",");
                        sb_quoted(&r, d->name);
                        sb_printf(&r, ",\"kind\":%d,\"location\":", symbol_kind_of(d));
                        sb_location_ex(&r, e->uri, e->text ? e->text : "", d->line, d->col_start, d->col_end);
                        sb_addc(&r, '}');
                        first = 0;
                    }
                }
            }
            sb_addc(&r, ']');
            free(query);
            result = r.buf;
        } else if (doc && method_is(method, "textDocument/foldingRange")){
            result = build_folding_ranges(doc_text);
        } else if (doc && method_is(method, "textDocument/semanticTokens/full")){
            result = build_semantic_tokens(doc_text, index, 0, 1000000000L);
        } else if (doc && method_is(method, "textDocument/formatting")){
            result = build_format_edits(doc);
        } else {
            char msgbuf[256];
            snprintf(msgbuf, sizeof(msgbuf), "method not found: %s", method ? method : "?");
            lsp_error_raw(id_raw, -32601, msgbuf);
            error_responded = 1;
        }
        free(word);
        if (!error_responded && result){
            lsp_respond_raw(id_raw, result);
            free(result);
        }
        free(method);
        free(id_raw);
        free(body);
    }
    for (size_t i = 0; i < g_doc_count; i++){
        index_free(&g_docs[i].index);
        free_doc_imports(&g_docs[i]);
        free(g_docs[i].uri);
        free(g_docs[i].text);
    }
    free(g_docs);
    return 0;
}
