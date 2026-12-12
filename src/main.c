/*
 * Copyright (c) 2026, Voctl
 * SPDX-License-Identifier: BSD-2-Clause
 */

/* main file of noll programming language */

#include "tokenizer.h"
#include "repl.h"
#include "driver.h"


int main(int argc, char **argv) {
    if (noll_driver_should_handle(argc, argv))
        return noll_driver_main(argc, argv);
    repl();
    return 0;
}
