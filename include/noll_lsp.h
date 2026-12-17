/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */
#ifndef NOLL_LSP_H
#define NOLL_LSP_H
/* Language server over stdio (Content-Length framed JSON-RPC).
 * Documents are tracked in memory; diagnostics come from the
 * driver check pipeline on a temp file. Hover/definition/
 * references/completion/documentSymbol/format are answered from
 * an index built by scanning the document text for
 * declarations (fn/struct/enum/union/let/pub). */
int noll_lsp_run(const char *executable_path);
#endif
