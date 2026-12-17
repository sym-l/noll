/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
/* LSP server: stdio JSON-RPC with a small self-contained JSON
 * reader/writer. No external JSON library (keep the core
 * dependency-free). Document features are served from a simple
 * declaration index rebuilt on each didOpen/didChange. */
#define _POSIX_C_SOURCE 200809L
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "noll_lsp.h"
#include "driver.h"
#include "parser.h"
#include "ast_print.h"

/* ---------- JSON helpers ---------- */
static const char *json_find_key(const char *body, const char *key){
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *at = strstr(body, pat);
    if (!at)
        return NULL;
    const char *colon = strchr(at + strlen(pat), ':');
    return colon ? colon + 1 : NULL;
}
static int json_parse_string(const char *at, char **out, size_t *out_len){
    while (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n')
        at++;
    if (*at != '"')
        return 0;
    at++;
    size_t cap = 64, len = 0;
    char *buf = malloc(cap);
    if (!buf)
        return 0;
    while (*at && *at != '"'){
        char c = *at++;
        if (c == '\\' && *at){
            char e = *at++;
            if (e == 'n') c = '\n';
            else if (e == 't') c = '\t';
            else if (e == 'r') c = '\r';
            else if (e == 'u'){
                /* \uXXXX: accept only ASCII range, else '?'. */
                int code = 0;
                for (int i = 0; i < 4 && *at; i++, at++){
                    code *= 16;
                    if (*at >= '0' && *at <= '9') code += *at - '0';
                    else if (*at >= 'a' && *at <= 'f') code += *at - 'a' + 10;
                    else if (*at >= 'A' && *at <= 'F') code += *at - 'A' + 10;
                }
                c = (code >= 32 && code < 127) ? (char)code : '?';
            }
            else c = e;
        }
        if (len + 2 > cap){
            cap *= 2;
            char *grown = realloc(buf, cap);
            if (!grown){ free(buf); return 0; }
            buf = grown;
        }
        buf[len++] = c;
    }
    buf[len] = '\0';
    *out = buf;
    if (out_len) *out_len = len;
    return 1;
}
static long json_parse_long_after(const char *body, const char *key){
    const char *at = json_find_key(body, key);
    return at ? atol(at) : -1;
}
static void json_escape_into(char *dst, size_t cap, const char *src){
    size_t o = 0;
    for (size_t i = 0; src[i] && o + 2 < cap; i++){
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\'){ dst[o++] = '\\'; dst[o++] = (char)c; }
        else if (c == '\n'){ dst[o++] = '\\'; dst[o++] = 'n'; }
        else if (c == '\r'){ dst[o++] = '\\'; dst[o++] = 'r'; }
        else if (c == '\t'){ dst[o++] = '\\'; dst[o++] = 't'; }
        else if (c < 32) o += (size_t)snprintf(dst + o, cap - o, "\\u%04x", c);
        else dst[o++] = (char)c;
    }
    if (cap) dst[o] = '\0';
}

/* ---------- document index ---------- */
typedef struct {
    char *name;
    char *kind;      /* fn | struct | enum | union | let | pub fn ... */
    char *signature; /* declaration line, whitespace collapsed */
    long line;       /* 0-based */
    long col_start;  /* byte column of the name on its line */
    long col_end;
} Decl;
typedef struct {
    Decl *items;
    size_t count;
    size_t capacity;
} DeclIndex;

static int is_ident_start(unsigned char c){ return isalpha(c) || c == '_'; }
static int is_ident_char(unsigned char c){ return isalnum(c) || c == '_'; }

static void index_push(DeclIndex *idx, const char *name, size_t name_len,
                       const char *kind, const char *sig_start, const char *doc, const char *name_ptr){
    if (idx->count == idx->capacity){
        size_t next = idx->capacity ? idx->capacity * 2 : 32;
        Decl *grown = realloc(idx->items, next * sizeof(*grown));
        if (!grown) return;
        idx->items = grown;
        idx->capacity = next;
    }
    Decl *d = &idx->items[idx->count];
    d->name = malloc(name_len + 1);
    if (!d->name) return;
    memcpy(d->name, name, name_len);
    d->name[name_len] = '\0';
    d->kind = malloc(strlen(kind) + 1);
    strcpy(d->kind, kind);
    /* signature: from decl start to '{' or newline */
    const char *sig_end = sig_start;
    while (*sig_end && *sig_end != '{' && *sig_end != '\n')
        sig_end++;
    size_t slen = (size_t)(sig_end - sig_start);
    if (slen > 200) slen = 200;
    d->signature = malloc(slen + 1);
    if (!d->signature){ free(d->name); free(d->kind); return; }
    /* collapse whitespace */
    size_t o = 0;
    int prev_space = 0;
    for (size_t i = 0; i < slen; i++){
        char c = sig_start[i];
        if (c == '\t' || c == '\r') c = ' ';
        if (c == ' '){
            if (prev_space) continue;
            prev_space = 1;
        } else prev_space = 0;
        d->signature[o++] = c;
    }
    d->signature[o] = '\0';
    long line = 0;
    const char *ls = doc;
    for (const char *p = doc; p < sig_start; p++)
        if (*p == '\n'){ line++; ls = p + 1; }
    d->line = line;
    d->col_start = (long)(name_ptr - ls);
    d->col_end = d->col_start + (long)name_len;
    idx->count++;
}
static void index_free(DeclIndex *idx){
    for (size_t i = 0; i < idx->count; i++){
        free(idx->items[i].name);
        free(idx->items[i].kind);
        free(idx->items[i].signature);
    }
    free(idx->items);
    idx->items = NULL;
    idx->count = idx->capacity = 0;
}
static void build_index(const char *doc, DeclIndex *idx){
    memset(idx, 0, sizeof(*idx));
    const char *p = doc;
    while (*p){
        /* skip strings and line comments crudely */
        if (*p == '"'){
            p++;
            while (*p && *p != '"'){ if (*p == '\\') p++; if (*p) p++; }
            if (*p) p++;
            continue;
        }
        if (p[0] == '/' && p[1] == '/'){
            while (*p && *p != '\n') p++;
            continue;
        }
        if (!is_ident_start((unsigned char)*p)){ p++; continue; }
        const char *word_start = p;
        while (is_ident_char((unsigned char)*p)) p++;
        size_t wlen = (size_t)(p - word_start);
        const char *after = p;
        while (*after == ' ' || *after == '\t') after++;
        int is_pub = 0;
        const char *decl_start = word_start;
        const char *kw = word_start;
        size_t kwlen = wlen;
        if (wlen == 3 && memcmp(word_start, "pub", 3) == 0){
            is_pub = 1;
            const char *q = after;
            if (!is_ident_start((unsigned char)*q)) continue;
            kw = q;
            while (is_ident_char((unsigned char)*q)) q++;
            kwlen = (size_t)(q - kw);
            after = q;
            while (*after == ' ' || *after == '\t') after++;
        }
        const char *kind = NULL;
        if (kwlen == 2 && memcmp(kw, "fn", 2) == 0) kind = is_pub ? "pub fn" : "fn";
        else if (kwlen == 6 && memcmp(kw, "struct", 6) == 0) kind = is_pub ? "pub struct" : "struct";
        else if (kwlen == 5 && memcmp(kw, "union", 5) == 0) kind = is_pub ? "pub union" : "union";
        else if (kwlen == 4 && memcmp(kw, "enum", 4) == 0) kind = is_pub ? "pub enum" : "enum";
        else if (kwlen == 3 && memcmp(kw, "let", 3) == 0) kind = "let";
        if (!kind) continue;
        if (!is_ident_start((unsigned char)*after)) continue;
        const char *name_start = after;
        const char *name_end = after;
        while (is_ident_char((unsigned char)*name_end)) name_end++;
        index_push(idx, name_start, (size_t)(name_end - name_start), kind, decl_start, doc, name_start);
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
/* Position -> word at (line, character). Returns malloc'd word or NULL. */
static char *word_at(const char *doc, long want_line, long want_char, long *col_start_out, long *col_end_out){
    const char *cursor = doc;
    long cur_line = 0;
    while (cur_line < want_line && *cursor){
        if (*cursor == '\n') cur_line++;
        cursor++;
    }
    if (cur_line != want_line) return NULL;
    const char *line_start = cursor;
    long col = 0;
    while (col < want_char && cursor[0] && cursor[0] != '\n'){ cursor++; col++; }
    const char *ws = cursor;
    while (ws > line_start && is_ident_char((unsigned char)ws[-1])) ws--;
    const char *we = cursor;
    while (is_ident_char((unsigned char)*we)) we++;
    if (we == ws) return NULL;
    size_t len = (size_t)(we - ws);
    char *word = malloc(len + 1);
    if (!word) return NULL;
    memcpy(word, ws, len);
    word[len] = '\0';
    if (col_start_out) *col_start_out = (long)(ws - line_start);
    if (col_end_out) *col_end_out = (long)(we - line_start);
    return word;
}

/* ---------- framing ---------- */
static int lsp_write_msg(const char *body){
    fprintf(stdout, "Content-Length: %zu\r\n\r\n%s", strlen(body), body);
    fflush(stdout);
    return 0;
}
static char *lsp_read_body(long *length_out){
    char header[256];
    long length = -1;
    while (fgets(header, sizeof(header), stdin)){
        if (header[0] == '\r' || header[0] == '\n' || header[0] == '\0')
            continue;
        if (strncmp(header, "Content-Length:", 15) == 0){ length = atol(header + 15); break; }
    }
    if (length < 0) return NULL;
    {
        char sep[256];
        if (!fgets(sep, sizeof(sep), stdin)) return NULL;
    }
    char *body = malloc((size_t)length + 1);
    if (!body) return NULL;
    size_t got = fread(body, 1, (size_t)length, stdin);
    body[got] = '\0';
    *length_out = length;
    return body;
}
static void lsp_respond(long id, const char *result_json){
    size_t cap = strlen(result_json) + 128;
    char *resp = malloc(cap);
    if (!resp) return;
    int rlen = snprintf(resp, cap, "{\"jsonrpc\":\"2.0\",\"id\":%ld,\"result\":%s}", id, result_json);
    (void)rlen;
    lsp_write_msg(resp);
    free(resp);
}
static void lsp_notify(const char *method, const char *params_json){
    size_t cap = strlen(method) + strlen(params_json) + 128;
    char *msg = malloc(cap);
    if (!msg) return;
    snprintf(msg, cap, "{\"jsonrpc\":\"2.0\",\"method\":\"%s\",\"params\":%s}", method, params_json);
    lsp_write_msg(msg);
    free(msg);
}

/* Diagnostics via temp file through the driver (check mode). */
static void publish_diagnostics(const char *doc_text, const char *doc_uri, const char *exe_path){
    const char *uri = doc_uri ? doc_uri : "";
    char tmp_path[512];
    snprintf(tmp_path, sizeof(tmp_path), "/tmp/noll_lsp_doc.noll");
    FILE *tf = fopen(tmp_path, "wb");
    if (!tf) return;
    fwrite(doc_text, 1, strlen(doc_text), tf);
    fclose(tf);
    NollDriverOptions opts;
    NollDriverDiagnostic diag;
    memset(&opts, 0, sizeof(opts));
    memset(&diag, 0, sizeof(diag));
    opts.input_path = tmp_path;
    opts.output_path = "/tmp/noll_lsp_doc.o";
    opts.object_only = 1;
    opts.opt_level = 0;
    opts.optimize = 0;
    opts.executable_path = exe_path;
    NollDriverStatus st = noll_driver_compile(&opts, &diag);
    char *params = NULL;
    if (st == NOLL_DRIVER_OK){
        size_t cap = strlen(uri) + 64;
        params = malloc(cap);
        snprintf(params, cap, "{\"uri\":\"%s\",\"diagnostics\":[]}", uri);
    } else {
        const char *msg = diag.message ? diag.message : "error";
        char esc[1024];
        json_escape_into(esc, sizeof(esc), msg);
        size_t cap = strlen(uri) + strlen(esc) + 512;
        params = malloc(cap);
        long sl = diag.line ? (long)diag.line - 1 : 0;
        long sc = diag.column ? (long)diag.column - 1 : 0;
        snprintf(params, cap,
            "{\"uri\":\"%s\",\"diagnostics\":[{\"range\":{\"start\":{\"line\":%ld,\"character\":%ld},\"end\":{\"line\":%ld,\"character\":%ld}},\"severity\":1,\"message\":\"%s\"}]}",
            uri, sl, sc, sl, sc + 1, esc);
    }
    if (params){
        lsp_notify("textDocument/publishDiagnostics", params);
        free(params);
    }
}

static const char *lsp_keywords[] = {
    "fn", "let", "pub", "struct", "union", "enum", "extern", "if", "else",
    "while", "for", "break", "continue", "return", "true", "false", "null",
    "import", "match", "defer", "panic", "print", "input", "alloc", "free",
    "ptr_add", "pow", "sin", "cos", "tan", "asin", "acos", "atan", "sqrt",
    "abs", "log", "log10", "log2", "exp", "floor", "ceil", "round",
    "to_i64", "to_f64", "to_i32", "to_i8", "to_i16", "to_u8", "to_u16",
    "to_u32", "to_u64", "to_char",
    "i8", "i16", "i32", "i64", "u8", "u16", "u32", "u64", "f64", "bool", "char", "void",
    NULL
};

int noll_lsp_run(const char *executable_path){
    char *doc_text = NULL;
    char *doc_uri = NULL;
    DeclIndex index;
    memset(&index, 0, sizeof(index));
    for (;;){
        long length = -1;
        char *body = lsp_read_body(&length);
        if (!body)
            break;
        char *method = NULL;
        const char *mat = json_find_key(body, "method");
        if (mat) json_parse_string(mat, &method, NULL);
        const char *iat = json_find_key(body, "id");
        long msg_id = iat ? atol(iat) : -1;
        int is_request = msg_id >= 0;
        if (method && strcmp(method, "exit") == 0){
            free(method);
            free(body);
            break;
        }
        /* didOpen/didChange/didSave: refresh document text. */
        if (method && (strstr(method, "didOpen") || strstr(method, "didChange"))){
            char *text = NULL;
            const char *tat = json_find_key(body, "text");
            if (tat && json_parse_string(tat, &text, NULL)){
                free(doc_text);
                doc_text = text;
                index_free(&index);
                build_index(doc_text, &index);
                publish_diagnostics(doc_text, doc_uri, executable_path);
            }
            const char *uat = json_find_key(body, "uri");
            if (uat){
                char *uri = NULL;
                if (json_parse_string(uat, &uri, NULL)){
                    free(doc_uri);
                    doc_uri = uri;
                }
            }
            free(method);
            free(body);
            continue;
        }
        if (method && strstr(method, "didClose")){
            free(doc_text); doc_text = NULL;
            index_free(&index);
            /* Publish empty diagnostics for the closed uri. */
            if (doc_uri){
                size_t cap = strlen(doc_uri) + 64;
                char *params = malloc(cap);
                snprintf(params, cap, "{\"uri\":\"%s\",\"diagnostics\":[]}", doc_uri);
                lsp_notify("textDocument/publishDiagnostics", params);
                free(params);
            }
            free(method);
            free(body);
            continue;
        }
        if (!is_request){
            free(method);
            free(body);
            continue;
        }
        char *result = NULL;
        if (method && strcmp(method, "initialize") == 0){
            result = strdup(
                "{\"capabilities\":{"
                "\"hoverProvider\":true,"
                "\"definitionProvider\":true,"
                "\"referencesProvider\":true,"
                "\"documentSymbolProvider\":true,"
                "\"completionProvider\":{\"triggerCharacters\":[\".\"]},"
                "\"documentFormattingProvider\":true,"
                "\"textDocumentSync\":1},"
                "\"serverInfo\":{\"name\":\"noll-lsp\",\"version\":\"1.1.0\"}}");
        } else if (method && strcmp(method, "shutdown") == 0){
            result = strdup("null");
        } else if (method && (strstr(method, "hover") || strstr(method, "definition") || strstr(method, "references") || strstr(method, "completion"))){
            long want_line = json_parse_long_after(body, "line");
            long want_char = json_parse_long_after(body, "character");
            char *word = NULL;
            long cs = 0, ce = 0;
            if (doc_text && want_line >= 0)
                word = word_at(doc_text, want_line, want_char < 0 ? 0 : want_char, &cs, &ce);
            if (strstr(method, "completion")){
                /* Items: keywords + declarations (filtered by prefix). */
                size_t cap = 8192;
                result = calloc(1, cap);
                size_t off = 0;
                off += (size_t)snprintf(result + off, cap - off, "{\"isIncomplete\":false,\"items\":[");
                int first = 1;
                const char *prefix = word ? word : "";
                size_t plen = word ? strlen(word) : 0;
                for (int ki = 0; lsp_keywords[ki]; ki++){
                    if (plen && strncmp(lsp_keywords[ki], prefix, plen) != 0)
                        continue;
                    off += (size_t)snprintf(result + off, cap - off, "%s{\"label\":\"%s\",\"kind\":14}", first ? "" : ",", lsp_keywords[ki]);
                    first = 0;
                }
                for (size_t di = 0; di < index.count; di++){
                    Decl *d = &index.items[di];
                    if (plen && strncmp(d->name, prefix, plen) != 0)
                        continue;
                    char esc[512];
                    json_escape_into(esc, sizeof(esc), d->signature);
                    off += (size_t)snprintf(result + off, cap - off, "%s{\"label\":\"%s\",\"kind\":3,\"detail\":\"%s\"}", first ? "" : ",", d->name, esc);
                    first = 0;
                    if (off > cap - 600) break;
                }
                snprintf(result + off, cap - off, "]}");
            } else if (strstr(method, "references")){
                result = calloc(1, 8192);
                size_t off = 0;
                off += (size_t)snprintf(result, 8192, "[");
                int first = 1;
                if (word && doc_text){
                    /* Every whole-word occurrence becomes a location. */
                    size_t wlen = strlen(word);
                    const char *cursor = doc_text;
                    long line = 0, line_start_col = 0;
                    const char *line_start = doc_text;
                    while (*cursor){
                        if (*cursor == '\n'){ line++; line_start = cursor + 1; line_start_col = 0; cursor++; continue; }
                        if (is_ident_start((unsigned char)*cursor)){
                            const char *ws = cursor;
                            while (is_ident_char((unsigned char)*cursor)) cursor++;
                            size_t olen = (size_t)(cursor - ws);
                            long ocol = (long)(ws - line_start);
                            if (olen == wlen && memcmp(ws, word, wlen) == 0){
                                off += (size_t)snprintf(result + off, 8192 - off,
                                    "%s{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":%ld,\"character\":%ld},\"end\":{\"line\":%ld,\"character\":%ld}}}",
                                    first ? "" : ",", doc_uri ? doc_uri : "", line, ocol, line, ocol + (long)wlen);
                                first = 0;
                                if (off > 7900) break;
                            }
                            line_start_col = ocol;
                            (void)line_start_col;
                            continue;
                        }
                        cursor++;
                    }
                }
                snprintf(result + off, 8192 - off, "]");
            } else if (word){
                const Decl *d = find_decl(&index, word, strlen(word));
                if (!d){
                    /* Built-in hover text. */
                    const char *builtin_doc = NULL;
                    if (strcmp(word, "panic") == 0) builtin_doc = "panic(cond: bool) -> bool: aborts when cond is false";
                    else if (strcmp(word, "print") == 0) builtin_doc = "print(x: f64) -> f64";
                    else if (strcmp(word, "input") == 0) builtin_doc = "input() -> f64";
                    else if (strcmp(word, "alloc") == 0) builtin_doc = "alloc(size: i64) -> *u8";
                    else if (strcmp(word, "free") == 0) builtin_doc = "free(p: *u8) -> void";
                    if (builtin_doc && strstr(method, "hover")){
                        result = calloc(1, 1024);
                        char esc[512];
                        json_escape_into(esc, sizeof(esc), builtin_doc);
                        snprintf(result, 1024, "{\"contents\":{\"kind\":\"plaintext\",\"value\":\"%s\"}}", esc);
                    } else {
                        result = strdup("null");
                    }
                } else if (strstr(method, "hover")){
                    result = calloc(1, 2048);
                    char esc[1024];
                    json_escape_into(esc, sizeof(esc), d->signature);
                    snprintf(result, 2048, "{\"contents\":{\"kind\":\"plaintext\",\"value\":\"%s %s: %s\"}}", d->kind, d->name, esc);
                } else {
                    result = calloc(1, 2048);
                    char esc_uri[1024];
                    json_escape_into(esc_uri, sizeof(esc_uri), doc_uri ? doc_uri : "");
                    snprintf(result, 2048,
                        "{\"uri\":\"%s\",\"range\":{\"start\":{\"line\":%ld,\"character\":%ld},\"end\":{\"line\":%ld,\"character\":%ld}}}",
                        esc_uri, d->line, d->col_start, d->line, d->col_end);
                }
            } else {
                result = strdup("null");
            }
            free(word);
        } else if (method && strstr(method, "documentSymbol")){
            result = calloc(1, 8192);
            size_t off = 0;
            off += (size_t)snprintf(result, 8192, "[");
            int first = 1;
            for (size_t i = 0; i < index.count; i++){
                Decl *d = &index.items[i];
                if (strcmp(d->kind, "let") == 0)
                    continue;
                int kind_code = 12; /* String-ish default */
                if (strstr(d->kind, "fn")) kind_code = 12;
                else if (strstr(d->kind, "struct") || strstr(d->kind, "union")) kind_code = 23;
                else if (strstr(d->kind, "enum")) kind_code = 10;
                char esc[512];
                json_escape_into(esc, sizeof(esc), d->name);
                off += (size_t)snprintf(result + off, 8192 - off,
                    "%s{\"name\":\"%s\",\"kind\":%d,\"range\":{\"start\":{\"line\":%ld,\"character\":%ld},\"end\":{\"line\":%ld,\"character\":%ld}},\"selectionRange\":{\"start\":{\"line\":%ld,\"character\":%ld},\"end\":{\"line\":%ld,\"character\":%ld}}}",
                    first ? "" : ",", esc, kind_code, d->line, 0, d->line, d->col_end,
                    d->line, d->col_start, d->line, d->col_end);
                first = 0;
                if (off > 7900) break;
            }
            snprintf(result + off, 8192 - off, "]");
        } else if (method && strstr(method, "formatting")){
            result = calloc(1, 65536);
            if (doc_text){
                /* Format via the same AST printer used by `noll
                 * fmt`, in-process: write temp, parse, print. */
                char tmp_path[512];
                snprintf(tmp_path, sizeof(tmp_path), "/tmp/noll_lsp_fmt.noll");
                FILE *tf = fopen(tmp_path, "wb");
                if (tf){
                    fwrite(doc_text, 1, strlen(doc_text), tf);
                    fclose(tf);
                    char *src = NULL;
                    {
                        FILE *rf = fopen(tmp_path, "rb");
                        if (rf){
                            fseek(rf, 0, SEEK_END);
                            long sz = ftell(rf);
                            fseek(rf, 0, SEEK_SET);
                            src = malloc((size_t)sz + 1);
                            size_t got = fread(src, 1, (size_t)sz, rf);
                            src[got] = '\0';
                            fclose(rf);
                        }
                    }
                    if (src){
                        /* Use driver fmt logic indirectly: parse
                         * and print with stmt_print into a memory
                         * stream via a temp file. */
                        Lexer lx;
                        Parser pr;
                        lexer_init(&lx, src);
                        parser_init(&pr, &lx);
                        parser_use_base_dir(&pr, tmp_path);
                        Stmt **items = NULL;
                        size_t count = 0;
                        int rc = parser_parse_statement_into_keep_imports(&pr, &items, &count);
                        if (rc >= 0){
                            char tmp_out[512];
                            snprintf(tmp_out, sizeof(tmp_out), "/tmp/noll_lsp_fmt_out.noll");
                            FILE *of = fopen(tmp_out, "wb");
                            if (of){
                                for (size_t fi = 0; fi < count; fi++){
                                    stmt_print(of, items[fi]);
                                    fputc('\n', of);
                                }
                                fclose(of);
                                FILE *rf2 = fopen(tmp_out, "rb");
                                if (rf2){
                                    fseek(rf2, 0, SEEK_END);
                                    long sz2 = ftell(rf2);
                                    fseek(rf2, 0, SEEK_SET);
                                    char *formatted = malloc((size_t)sz2 + 1);
                                    size_t got2 = fread(formatted, 1, (size_t)sz2, rf2);
                                    formatted[got2] = '\0';
                                    fclose(rf2);
                                    /* Full-document replacement edit. */
                                    long line_count = 0;
                                    for (size_t li = 0; doc_text[li]; li++)
                                        if (doc_text[li] == '\n') line_count++;
                                    char esc[32768];
                                    json_escape_into(esc, sizeof(esc), formatted);
                                    snprintf(result, 65536,
                                        "[{\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":%ld,\"character\":0}},\"newText\":\"%s\"}]",
                                        line_count, esc);
                                    free(formatted);
                                }
                            }
                        }
                        for (size_t fi = 0; fi < count; fi++)
                            stmt_free(items[fi]);
                        free(items);
                        free(src);
                    }
                }
                if (!result[0])
                    snprintf(result, 65536, "[]");
            } else {
                snprintf(result, 65536, "[]");
            }
        } else {
            result = strdup("{}");
        }
        if (result){
            lsp_respond(msg_id, result);
            free(result);
        }
        free(method);
        free(body);
    }
    index_free(&index);
    free(doc_text);
    free(doc_uri);
    return 0;
}
