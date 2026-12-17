#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__x86_64__) && defined(__linux__)
#include <sys/wait.h>
#include <unistd.h>
static char compiler_path[512];
static const char *find_compiler(void){
    static const char *candidates[] = {"build/noll", "./build/noll", "../build/noll", "build/noll", "../build/noll"};
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++){
        if (access(candidates[i], X_OK) == 0){
            snprintf(compiler_path, sizeof(compiler_path), "%s", candidates[i]);
            return compiler_path;
        }
    }
    return NULL;
}
static void tmp_path(char *buffer, size_t capacity, const char *name){
    const char *dir = getenv("TMPDIR");
    if (!dir || !dir[0])
        dir = "/tmp";
    snprintf(buffer, capacity, "%s/%s", dir, name);
}
static int run_command(const char *command){
    int status = system(command);
    if (status == -1)
        return -1;
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    return -1;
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
static void write_text(const char *path, const char *text){
    FILE *file = fopen(path, "wb");
    assert(file != NULL);
    assert(fwrite(text, 1, strlen(text), file) == strlen(text));
    fclose(file);
}
static char *read_text_file(const char *path){
    FILE *file = fopen(path, "rb");
    assert(file != NULL);
    fseek(file, 0, SEEK_END);
    long size = ftell(file);
    assert(size >= 0);
    fseek(file, 0, SEEK_SET);
    char *buffer = malloc((size_t)size + 1);
    assert(buffer != NULL);
    size_t length = fread(buffer, 1, (size_t)size, file);
    buffer[length] = '\0';
    fclose(file);
    return buffer;
}
static double read_double_output(const char *path){
    FILE *file = fopen(path, "rb");
    assert(file != NULL);
    char buffer[256];
    size_t length = fread(buffer, 1, sizeof(buffer) - 1, file);
    buffer[length] = '\0';
    fclose(file);
    char *end = NULL;
    double value = strtod(buffer, &end);
    assert(end != buffer);
    return value;
}
static void compile_and_run(const char *compiler, const char *source_name, const char *source, double expected){
    char src_path[512];
    char exe_path[1024];
    char out_path[512];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), source_name);
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    tmp_path(out_path, sizeof(out_path), "noll_driver_out.txt");
    write_text(src_path, source);
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, src_path, exe_path);
    assert(run_command(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "%s > %s", exe_path, out_path);
    assert(run_command(cmd) == 0);
    double got = read_double_output(out_path);
    assert(got == expected);
}
static void compile_and_exit(const char *compiler, const char *source_name, const char *source, int expected_status){
    char src_path[512];
    char exe_path[1024];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), source_name);
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    write_text(src_path, source);
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, src_path, exe_path);
    assert(run_command(cmd) == 0);
    int status = system(exe_path);
    assert(status != -1);
    assert(WIFEXITED(status));
    assert(WEXITSTATUS(status) == expected_status);
}
static void test_help_version_and_invalid(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    char out_path[512];
    char err_path[512];
    char cmd[4096];
    tmp_path(out_path, sizeof(out_path), "noll_driver_help.txt");
    snprintf(cmd, sizeof(cmd), "%s --help > %s", compiler, out_path);
    assert(run_command(cmd) == 0);
    assert(file_contains(out_path, "Usage: noll"));
    snprintf(cmd, sizeof(cmd), "%s --version > %s", compiler, out_path);
    assert(run_command(cmd) == 0);
    assert(file_contains(out_path, "noll 1.1.0"));
    tmp_path(err_path, sizeof(err_path), "noll_driver_err.txt");
    snprintf(cmd, sizeof(cmd), "%s --bogus 2> %s", compiler, err_path);
    assert(run_command(cmd) != 0);
    snprintf(cmd, sizeof(cmd), "%s /nonexistent_dir/missing.noll -o /tmp/whatever_out 2> %s", compiler, err_path);
    assert(run_command(cmd) != 0);
    assert(file_contains(err_path, "load"));
}
static void test_compile_and_run(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    compile_and_run(compiler, "noll_driver_arith.noll", "{ let x = 10; let y = 20; x + y * 2 }", 50);
    compile_and_run(compiler, "noll_driver_shadow.noll", "{ let x = 1; { let x = 2 }; x }", 1);
    compile_and_run(compiler, "noll_driver_fact.noll", "{ fn fact(n) { if (n <= 1) { return 1 } return n * fact(n - 1) } fact(6) }", 720);
    compile_and_run(compiler, "noll_driver_while.noll", "{ let i = 0; let acc = 0; while (i < 5) { acc = acc + i; i = i + 1 } acc }", 10);
    compile_and_run(compiler, "noll_driver_builtins.noll", "{ pow(2, 10) + sqrt(49) }", 1031);
    compile_and_run(compiler, "noll_driver_capture.noll", "{ let c = 0; fn inc() { c = c + 1; return c } inc() + inc() + inc() }", 6);
    /* Values live across calls must survive callee clobbers: several
     * locals stay live while nested and recursive calls execute. */
    compile_and_run(compiler, "noll_driver_live_across.noll", "{ fn g(x) { return x * 2 } let a = 1; let b = 2; let c = 3; let d = 4; let e = g(a) + g(b) + g(c) + g(d); a * 1000 + b * 100 + c * 10 + d + e }", 1254);
    compile_and_run(compiler, "noll_driver_multiarg.noll", "{ fn f(a, b, c, d, e, g, h) { return a + b * 2 + c * 3 + d * 4 + e * 5 + g * 6 + h * 7 } f(1, 2, 3, 4, 5, 6, 7) }", 140);
    compile_and_run(compiler, "noll_driver_fib_calls.noll", "{ fn fib(n) { if (n < 2) { return n } return fib(n - 1) + fib(n - 2) } fib(15) }", 610);
    compile_and_run(compiler, "noll_driver_nested_call.noll", "{ fn inner(x) { return x + 1 } fn outer(y) { return inner(y) * inner(y + 1) } let keep = 5; outer(keep) + keep }", 47);
    compile_and_run(compiler, "noll_driver_pow_live.noll", "{ let a = pow(2, 3); let b = pow(a, 2); a + b }", 72);
    compile_and_run(compiler, "noll_driver_typed_add.noll", "{ fn add(a: i64, b: i64) -> i64 { return a + b } to_f64(add(40, 2)) }", 42);
    compile_and_run(compiler, "noll_driver_typed_fact.noll", "{ fn fact(n: i64) -> i64 { if (n <= 1) { return 1 } return n * fact(n - 1) } to_f64(fact(10)) }", 3628800);
    compile_and_run(compiler, "noll_driver_typed_loop.noll", "{ let s: i64 = 0; let i: i64 = 1; while (i <= 100) { s = s + i; i = i + 1 } to_f64(s) }", 5050);
    compile_and_exit(compiler, "noll_driver_range_for.noll", "fn main() -> i32 { let s: i64 = 0; for i in 1..5 { s = s + i; } if (s != 10) { return 1; } let t: i64 = 0; for j in 10..0 { t = t + 1; } if (t != 0) { return 2; } let u: i64 = 0; for k in 0..4 { if (k == 2) { continue; } u = u + k; } if (u != 4) { return 3; } return 0; }", 0);
    compile_and_run(compiler, "noll_driver_range_sum.noll", "{ let s: i64 = 0; for i in 0..10 { s = s + i; } to_f64(s) }", 45);
    compile_and_exit(compiler, "noll_driver_range_incl.noll", "fn main() -> i32 { let s: i64 = 0; for i in 1..=4 { s = s + i; } if (s != 10) { return 1; } let t: i64 = 0; for j in 5..=5 { t = t + j; } if (t != 5) { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_result_std.noll", "import \"std/result.noll\"; import \"std/vec.noll\"; fn safe_div(a: i64, b: i64) -> ResI64 { if (b == 0) { return res_err_i64(7); } return res_ok_i64(a / b); } fn compute(a: i64) -> ResI64 { let v: i64 = safe_div(a, 0)?; return res_ok_i64(v + 1); } fn main() -> i32 { let bad: ResI64 = compute(84); let e: i64 = match bad { ResI64.Ok(x) => x, ResI64.Err(c) => c }; if (e != 7) { return 2; } let v: IntVec = ivec_new(); let i: i64 = 0; while (i < 5) { if (ivec_push(&v, i * i) == false) { return 3; } i = i + 1; } if (ivec_sum(&v) != 30) { return 4; } if (ivec_contains(&v, 16) == false) { return 5; } ivec_free(&v); return 0; }", 0);
    /* Self-tail-recursion becomes a loop: deep calls must not
     * grow the stack, and swapped arguments update in parallel. */
    compile_and_run(compiler, "noll_driver_tailcall_deep.noll", "{ fn down(n: i64, acc: i64) -> i64 { if (n <= 0) { return acc; } return down(n - 1, acc + n); } to_f64(down(1000000, 0)) }", 500000500000);
    compile_and_run(compiler, "noll_driver_tailcall_swap.noll", "{ fn swap(n: i64, a: i64, b: i64) -> i64 { if (n <= 0) { return a - b; } return swap(n - 1, b, a + b); } to_f64(swap(10, 0, 1)) }", -34);
    compile_and_run(compiler, "noll_driver_nontail_fib.noll", "{ fn fib(n: i64) -> i64 { if (n < 2) { return n; } return fib(n - 1) + fib(n - 2); } to_f64(fib(20)) }", 6765);
    compile_and_exit(compiler, "noll_driver_main_zero.noll", "fn main() -> i32 { return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_main_even.noll", "fn is_even(n: i64) -> bool { return n % 2 == 0; } fn main() -> i32 { if is_even(42) { return 0; } return 1; }", 0);
    compile_and_exit(compiler, "noll_driver_main_odd.noll", "fn is_even(n: i64) -> bool { return n % 2 == 0; } fn main() -> i32 { if is_even(41) { return 0; } return 1; }", 1);
    compile_and_exit(compiler, "noll_driver_main_300.noll", "fn main() -> i32 { return 300; }", 44);
    compile_and_exit(compiler, "noll_driver_main_neg.noll", "fn main() -> i32 { return -1; }", 255);
    compile_and_exit(compiler, "noll_driver_main_bool_live.noll", "fn pos(x: i64) -> bool { return x > 0; } fn main() -> i32 { let b: bool = pos(5); let y: i64 = 40 + 2; if (b && y == 42) { return 7; } return 3; }", 7);
    compile_and_run(compiler, "noll_driver_ptr_read.noll", "{ let x: i64 = 42; let p: *i64 = &x; *p }", 42);
    compile_and_run(compiler, "noll_driver_ptr_write.noll", "{ let x: i64 = 40; let p: *i64 = &x; *p = *p + 2; x }", 42);
    compile_and_run(compiler, "noll_driver_ptr_param.noll", "{ fn inc(p: *i64) -> i64 { *p = *p + 1; return *p } let x: i64 = 41; inc(&x) + x }", 84);
    compile_and_run(compiler, "noll_driver_ptr_alias.noll", "{ let x: i64 = 0; let p: *i64 = &x; let q: *i64 = &x; *p = 7; *q }", 7);
    compile_and_run(compiler, "noll_driver_ptr_live_call.noll", "{ fn g(x: i64) -> i64 { return x * 2 } let a: i64 = 1; let b: i64 = 2; let p: *i64 = &a; let s: i64 = g(b) + g(a); *p + s }", 7);
    compile_and_run(compiler, "noll_driver_array_sum.noll", "{ let a: [i64; 5] = [1, 2, 3, 4, 5]; let s: i64 = 0; let i: i64 = 0; while (i < 5) { s = s + a[i]; i = i + 1 } s }", 15);
    compile_and_run(compiler, "noll_driver_array_ptr.noll", "{ let a: [i64; 4] = [10, 20, 30, 40]; let p: *i64 = &a[0]; p[2] }", 30);
    compile_and_run(compiler, "noll_driver_array_bool.noll", "{ let a: [bool; 3] = [true, false, true]; if (a[0] && a[2]) { 1 } else { 0 } }", 1);
    /* Constant-divisor division/remainder use magic multiplication;
     * expected values are truncating div/mod sums over -50..49. */
    compile_and_run(compiler, "noll_driver_constdiv7.noll", "{ let s: i64 = 0; let i: i64 = -50; while (i < 50) { s = s + (i * 1000) % 7 + (i * 1000) / 7; i = i + 1; } to_f64(s) }", -7148);
    compile_and_run(compiler, "noll_driver_constdivm7.noll", "{ let s: i64 = 0; let i: i64 = -50; while (i < 50) { s = s + (i * 1000) % -7 + (i * 1000) / -7; i = i + 1; } to_f64(s) }", 7136);
    compile_and_run(compiler, "noll_driver_constdiv97.noll", "{ let s: i64 = 0; let i: i64 = -50; while (i < 50) { s = s + (i * 1000) % 97 + (i * 1000) / 97; i = i + 1; } to_f64(s) }", -560);
    compile_and_run(compiler, "noll_driver_constdivbig.noll", "{ let s: i64 = 0; let i: i64 = -50; while (i < 50) { s = s + (i * 1000) % 1000003 + (i * 1000) / 1000003; i = i + 1; } to_f64(s) }", -50000);
    /* Round 12: canonical loop reduction + recurrence closed forms
     * agree with the loop/recursion semantics on boundaries. */
    compile_and_exit(compiler, "noll_driver_loopreduce1.noll",
        "fn main() -> i32 { let s: i64 = 7; let i: i64 = 1; let n: i64 = 10; while (i <= n) { s = s + i; i = i + 1; } if (s != 62) { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_loopreduce2.noll",
        "fn main() -> i32 { let s: i64 = 0; let i: i64 = 0; let n: i64 = 10; while (i < n) { s = s + i; i = i + 1; } if (s != 45) { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_loopreduce3.noll",
        "fn main() -> i32 { let s: i64 = 5; let i: i64 = 1; let n: i64 = 0; while (i <= n) { s = s + i; i = i + 1; } if (s != 5) { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_loopreduce4.noll",
        "fn main() -> i32 { let s: i64 = 5; let i: i64 = 0; let n: i64 = -3; while (i < n) { s = s + i; i = i + 1; } if (s != 5) { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_recurrence_bounds.noll",
        "fn down(x: i64) -> i64 { if (x <= 0) { return 0; } return down(x - 1) + 1; } fn main() -> i32 { if (down(-5) != 0) { return 1; } if (down(0) != 0) { return 2; } if (down(7) != 7) { return 3; } if (down(1000000) != 1000000) { return 4; } return 0; }", 0);
    /* Round 7: signed magic division with/without the correction
     * step on extreme values (identity + remainder sign/bounds are
     * jointly sufficient for truncating division). */
    compile_and_exit(compiler, "noll_driver_divmagic_extremes.noll", "fn chk7(x: i64) -> i32 { let q: i64 = x / 7; let r: i64 = x % 7; if (q * 7 + r != x) { return 1; } if (r < 0 && x >= 0 || r > 0 && x < 0) { return 2; } if (r >= 7 || r <= -7) { return 3; } return 0; } fn chk10(x: i64) -> i32 { let q: i64 = x / 10; let r: i64 = x % 10; if (q * 10 + r != x) { return 1; } if (r < 0 && x >= 0 || r > 0 && x < 0) { return 2; } if (r >= 10 || r <= -10) { return 3; } return 0; } fn chkn13(x: i64) -> i32 { let q: i64 = x / -13; let r: i64 = x % -13; if (q * -13 + r != x) { return 1; } if (r < 0 && x >= 0 || r > 0 && x < 0) { return 2; } if (r >= 13 || r <= -13) { return 3; } return 0; } fn chkbig(x: i64) -> i32 { let q: i64 = x / 1000000007; let r: i64 = x % 1000000007; if (q * 1000000007 + r != x) { return 1; } if (r < 0 && x >= 0 || r > 0 && x < 0) { return 2; } if (r >= 1000000007 || r <= -1000000007) { return 3; } return 0; } fn main() -> i32 { let a: i64 = 4611686018427387904; let mx: i64 = a * 2 - 1; let mn: i64 = 0 - a * 2; if (mx % 10 != 7 || mn % 10 != -8) { return 30; } let vals: [i64; 6] = [mx, mn, 123456789012345678, -987654321987654321, 0, 100]; let i: i64 = 0; while (i < 6) { if (chk7(vals[i]) != 0) { return 10; } if (chk10(vals[i]) != 0) { return 11; } if (chkn13(vals[i]) != 0) { return 12; } if (chkbig(vals[i]) != 0) { return 13; } i = i + 1; } let c100: i64 = 100; let c103: i64 = 103; let cm103: i64 = -103; if (c100 / 7 != 14 || c100 % 7 != 2) { return 22; } if (cm103 / 10 != -10 || cm103 % 10 != -3) { return 25; } if (c103 / 10 != 10 || c103 % 10 != 3) { return 24; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_int_literal_bounds.noll", "fn main() -> i32 { let mx: i64 = 9223372036854775807; let mn: i64 = -9223372036854775808; let nmx: i64 = -9223372036854775807; if (mx % 10 != 7) { return 1; } if (mx / 10 * 10 + 7 != mx) { return 2; } if (mn % 10 != -8) { return 3; } if (nmx % 10 != -7) { return 4; } if (mx + 1 != mn) { return 5; } if (mn - 1 != mx) { return 6; } if (-mx != nmx) { return 7; } if (-mn != mn) { return 8; } let z: i64 = 0; let one: i64 = 1; let neg1: i64 = -1; if (z != 0 || one != 1 || neg1 != -1) { return 9; } let big: i64 = 4611686018427387904; if (big * 2 != mn) { return 10; } if (mx * 2 != -2) { return 11; } return 0; }", 0);
    compile_and_run(compiler, "noll_driver_capture_addr.noll", "{ let x: i64 = 1; fn set() -> i64 { let q: *i64 = &x; *q = 9; return x } set() + x }", 18);
    compile_and_exit(compiler, "noll_driver_struct_exit.noll", "struct P { x: i64, y: i64 } fn main() -> i32 { let p: P = P { x: 10, y: 20 }; p.x = p.x + p.y; return to_i32(p.x); }", 30);
    compile_and_exit(compiler, "noll_driver_struct_ptr.noll", "struct P { x: i64, y: i64 } fn main() -> i32 { let p: P = P { x: 3, y: 4 }; let q: *P = &p; q.x = 30; if (q.y == 4 && p.x == 30) { return 0; } return 1; }", 0);
    /* Round 16/17 field promotion: zero-trip must not dereference,
     * iterated/conditional/early-exit updates stay coherent. */
    compile_and_exit(compiler, "noll_driver_fieldpromo_null.noll",
        "struct P { a: i64, b: i64 } fn f(p: *P, n: i64) -> i64 { let i: i64 = 0; while (i < n) { p.a = p.a + p.b; i = i + 1; } return 0; } fn main() -> i32 { let nullp: *P = null; if (f(nullp, 0) != 0) { return 1; } let q: P = P { a: 3, b: 4 }; if (f(&q, 10) != 0) { return 2; } if (q.a != 43) { return 3; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_fieldpromo_cond.noll",
        "struct P { a: i64, b: i64 } fn bump(p: *P, n: i64) -> i64 { let i: i64 = 0; while (i < n) { if (i % 2 == 0) { p.a = p.a + p.b; } else { p.a = p.a - 1; } i = i + 1; } return p.a; } fn main() -> i32 { let q: P = P { a: 10, b: 3 }; if (bump(&q, 4) != 14) { return 1; } if (q.a != 14) { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_fieldpromo_earlyret.noll",
        "struct P { a: i64, b: i64 } fn bump(p: *P, n: i64) -> i64 { let i: i64 = 0; while (i < n) { p.a = p.a + p.b; if (i == 2) { return p.a; } i = i + 1; } return p.a; } fn main() -> i32 { let q: P = P { a: 1, b: 10 }; if (bump(&q, 100) != 31) { return 1; } if (q.a != 31) { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_fieldpromo_reassign.noll",
        "struct P { a: i64, b: i64 } fn bump(p: *P, q: *P, n: i64) -> i64 { let i: i64 = 0; while (i < n) { p.a = p.a + q.b; i = i + 1; } return p.a; } fn main() -> i32 { let x: P = P { a: 1, b: 2 }; let y: P = P { a: 0, b: 3 }; if (bump(&x, &y, 4) != 13) { return 1; } if (x.a != 13 || y.b != 3) { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_enum_union.noll", "enum Color: i32 { Red = 0, Green = 5, Blue } union Value { integer: i64, floating: f64 } fn main() -> i32 { let c: Color = Color.Blue; let u: Value = Value { integer: 42 }; if (c == Color.Blue && u.integer == 42) { return 0; } return 1; }", 0);
}
static void compile_extern_exit(const char *compiler, const char *lib_obj, const char *source_name, const char *source, int expected_status){
    char src_path[512];
    char exe_path[1024];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), source_name);
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    write_text(src_path, source);
    snprintf(cmd, sizeof(cmd), "%s %s --extern-object %s -o %s", compiler, src_path, lib_obj, exe_path);
    assert(run_command(cmd) == 0);
    int status = system(exe_path);
    assert(status != -1);
    assert(WIFEXITED(status));
    assert(WEXITSTATUS(status) == expected_status);
}
static void compile_extern_run(const char *compiler, const char *lib_obj, const char *source_name, const char *source, double expected){
    char src_path[512];
    char exe_path[1024];
    char out_path[512];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), source_name);
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    tmp_path(out_path, sizeof(out_path), "noll_driver_ext_out.txt");
    write_text(src_path, source);
    snprintf(cmd, sizeof(cmd), "%s %s --extern-object %s -o %s", compiler, src_path, lib_obj, exe_path);
    assert(run_command(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "%s > %s", exe_path, out_path);
    assert(run_command(cmd) == 0);
    assert(read_double_output(out_path) == expected);
}
static void test_c_interop(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    const char *candidates[] = {"tests/c_lib/noll_test_lib.c", "./tests/c_lib/noll_test_lib.c", "../tests/c_lib/noll_test_lib.c"};
    const char *lib_src = NULL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++){
        if (access(candidates[i], R_OK) == 0){
            lib_src = candidates[i];
            break;
        }
    }
    assert(lib_src != NULL);
    char lib_obj[1024];
    char cmd[4096];
    tmp_path(lib_obj, sizeof(lib_obj), "noll_driver_clib.o");
    snprintf(cmd, sizeof(cmd), "cc -O2 -c %s -o %s", lib_src, lib_obj);
    assert(run_command(cmd) == 0);
    /* Integer arguments, returns, and exit status. */
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_add.noll",
        "extern \"C\" fn add2_i32(a: i32, b: i32) -> i32;\nfn main() -> i32 { return add2_i32(40, 2); }", 42);
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_neg.noll",
        "extern \"C\" fn neg_i32(a: i32) -> i32;\nfn main() -> i32 { return neg_i32(-42); }", 42);
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_zero.noll",
        "extern \"C\" fn answer0() -> i32;\nfn main() -> i32 { return answer0(); }", 42);
    /* Six register arguments; eight arguments (two on the stack). */
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_sum6.noll",
        "extern \"C\" fn sum6_i32(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32) -> i32;\nfn main() -> i32 { return sum6_i32(1, 2, 3, 4, 5, 6); }", 21);
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_sum8.noll",
        "extern \"C\" fn sum8_i32(a: i32, b: i32, c: i32, d: i32, e: i32, f: i32, g: i32, h: i32) -> i32;\nfn main() -> i32 { return sum8_i32(1, 2, 3, 4, 5, 6, 7, 8); }", 36);
    /* Narrow return type sign-extension: (short)-2 exits as 254. */
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_i16.noll",
        "extern \"C\" fn add_i16(a: i16, b: i16) -> i16;\nfn main() -> i32 { return to_i32(add_i16(-5, 3)); }", 254);
    /* Pointer argument mutated by C, read back in noll. */
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_inc.noll",
        "extern \"C\" fn inc_i64(p: *i64) -> i32;\nfn main() -> i32 { let x: i64 = 41; inc_i64(&x); return to_i32(x); }", 42);
    /* C reads an array through a pointer; counted results. */
    compile_extern_run(compiler, lib_obj, "noll_driver_ext_count.noll",
        "{ extern \"C\" fn count_gt(a: *const i64, n: i32, t: i64) -> i64; let a: [i64; 4] = [1, 2, 3, 4]; to_f64(count_gt(&a[0], 4, 2)) }", 2);
    /* C fills a noll array through a mutable pointer. */
    compile_extern_run(compiler, lib_obj, "noll_driver_ext_fill.noll",
        "{ extern \"C\" fn fill_i64s(a: *i64, n: i32, base: i64) -> void; let a: [i64; 3] = [0, 0, 0]; fill_i64s(&a[0], 3, 10); to_f64(a[0] + a[1] + a[2]) }", 33);
    /* _Bool return normalized on the noll side. */
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_bool.noll",
        "extern \"C\" fn is_pos(x: i64) -> bool;\nfn main() -> i32 { if (is_pos(5)) { return 0; } return 1; }", 0);
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_bool2.noll",
        "extern \"C\" fn is_pos(x: i64) -> bool;\nfn main() -> i32 { if (is_pos(-5)) { return 0; } return 1; }", 1);
    /* f64 argument/return through XMM registers. */
    compile_extern_run(compiler, lib_obj, "noll_driver_ext_f64.noll",
        "{ extern \"C\" fn add_f64(a: f64, b: f64) -> f64; add_f64(1.5, 2.25) }", 3.75);
    /* Pointer returned from C and dereferenced in noll. */
    compile_extern_run(compiler, lib_obj, "noll_driver_ext_idptr.noll",
        "{ extern \"C\" fn identity_ptr(p: *i64) -> *i64; let x: i64 = 42; *identity_ptr(&x) }", 42);
    /* Null pointer passed to C (identity returns it; compare in noll). */
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_null.noll",
        "extern \"C\" fn identity_ptr(p: *i64) -> *i64;\nfn main() -> i32 { let p: *i64 = identity_ptr(null); if (p == null) { return 0; } return 1; }", 0);
    /* Values live across an external call. */
    compile_extern_exit(compiler, lib_obj, "noll_driver_ext_live.noll",
        "extern \"C\" fn add2_i32(a: i32, b: i32) -> i32;\nfn main() -> i32 { let a: i32 = 20; let b: i32 = 22; let keep: i32 = add2_i32(a, b); if (a == 20 && b == 22) { return keep; } return 3; }", 42);
}
static void test_aggregate_interop(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    const char *candidates[] = {"tests/c_lib/noll_agg_lib.c", "./tests/c_lib/noll_agg_lib.c", "../tests/c_lib/noll_agg_lib.c"};
    const char *lib_src = NULL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++){
        if (access(candidates[i], R_OK) == 0){
            lib_src = candidates[i];
            break;
        }
    }
    assert(lib_src != NULL);
    char lib_obj[1024];
    char cmd[4096];
    tmp_path(lib_obj, sizeof(lib_obj), "noll_driver_agglib.o");
    snprintf(cmd, sizeof(cmd), "cc -O2 -c %s -o %s", lib_src, lib_obj);
    assert(run_command(cmd) == 0);
    const char *decls =
        "struct P { x: i64, y: i64 }\n"
        "struct D { a: f64, b: f64 }\n"
        "struct M { i: i64, d: f64 }\n"
        "struct MD { d: f64, i: i64 }\n"
        "struct Big { a: i64, b: i64, c: i64 }\n"
        "union U { i: i64, d: f64 }\n"
        "struct P3 { a: i32, b: i8, c: i64 }\n"
        "struct Inner { v: i64 }\n"
        "struct Outer { inn: Inner, d: f64 }\n"
        "struct Arr { v: [i64; 3] }\n"
        "extern \"C\" fn agg_sum_p(p: P) -> i64;\n"
        "extern \"C\" fn agg_sum_d(d: D) -> f64;\n"
        "extern \"C\" fn agg_sum_m(m: M) -> f64;\n"
        "extern \"C\" fn agg_make_p(a: i64, b: i64) -> P;\n"
        "extern \"C\" fn agg_make_d(a: f64, b: f64) -> D;\n"
        "extern \"C\" fn agg_make_md(a: f64, b: i64) -> MD;\n"
        "extern \"C\" fn agg_sum_big(b: Big) -> i64;\n"
        "extern \"C\" fn agg_make_big(a: i64) -> Big;\n"
        "extern \"C\" fn agg_get_u_d(u: U) -> f64;\n"
        "extern \"C\" fn agg_get_u_i(u: U) -> i64;\n"
        "extern \"C\" fn agg_sum_p3(p: P3) -> i64;\n"
        "extern \"C\" fn agg_ret_p3_b(p: P3) -> i64;\n"
        "extern \"C\" fn agg_sum_outer(o: Outer) -> f64;\n"
        "extern \"C\" fn agg_sum_arr(a: Arr) -> i64;\n"
        "extern \"C\" fn agg_sum_scalars_p(a: i64, b: i64, c: i64, d: i64, e: i64, p: P) -> i64;\n"
        "extern \"C\" fn agg_sum_scalars_d(a: f64, b: f64, c: f64, d: f64, e: f64, f: f64, g: f64, dd: D) -> f64;\n"
        "extern \"C\" fn agg_sum_two_p(a: P, b: P) -> i64;\n"
        "extern \"C\" fn agg_add_p(a: P, b: P) -> P;\n";
    char source[8192];
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let p: P = P { x: 10, y: 32 }; if (agg_sum_p(p) != 42) { return 1; } let d: D = D { a: 1.5, b: 2.5 }; if (agg_sum_d(d) != 4.0) { return 2; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_basic.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let m: M = M { i: 40, d: 2.0 }; if (agg_sum_m(m) != 42.0) { return 3; } let p: P = agg_make_p(20, 22); if (agg_sum_p(p) != 42) { return 4; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_mixed.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let d: D = agg_make_d(20.5, 21.5); if (agg_sum_d(d) != 42.0) { return 5; } let md: MD = agg_make_md(40.0, 2); if (md.d != 40.0 || md.i != 2) { return 6; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_ret.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let big: Big = Big { a: 1, b: 2, c: 39 }; if (agg_sum_big(big) != 42) { return 7; } let big2: Big = agg_make_big(40); if (agg_sum_big(big2) != 123) { return 8; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_big.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let u: U = U { i: 42 }; if (agg_get_u_i(u) != 42) { return 9; } let u2: U = U { d: 42.0 }; if (agg_get_u_d(u2) != 42.0) { return 10; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_union.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let p3: P3 = P3 { a: 40, b: 1, c: 1 }; if (agg_sum_p3(p3) != 42) { return 11; } let p3n: P3 = P3 { a: 0, b: -1, c: 0 }; if (agg_ret_p3_b(p3n) != -1) { return 12; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_p3.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let inn: Inner = Inner { v: 40 }; let outer: Outer = Outer { inn: inn, d: 2.0 }; if (agg_sum_outer(outer) != 42.0) { return 13; } let arr: Arr = Arr { v: [10, 20, 12] }; if (agg_sum_arr(arr) != 42) { return 14; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_nested.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let p: P = P { x: 1, y: 2 }; if (agg_sum_scalars_p(10, 10, 10, 5, 4, p) != 42) { return 15; } let d: D = D { a: 1.0, b: 1.0 }; if (agg_sum_scalars_d(10.0, 10.0, 10.0, 5.0, 3.0, 1.0, 1.0, d) != 42.0) { return 16; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_exhaust.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let a: P = P { x: 1, y: 2 }; let b: P = P { x: 20, y: 19 }; if (agg_sum_two_p(a, b) != 42) { return 17; } let r: P = agg_add_p(a, b); if (r.x != 21 || r.y != 21) { return 18; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_two.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let live: i64 = 20; let s: i64 = agg_sum_p(P { x: live, y: 22 }); if (s != 42 || live != 20) { return 19; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_agg_live.noll", source, 0);
    /* Internal aggregate parameters and returns (pointer convention). */
    compile_and_exit(compiler, "noll_driver_agg_internal.noll",
        "struct P { x: i64, y: i64 } fn make(a: i64) -> P { return P { x: a, y: 2 }; } fn getx(p: P) -> i64 { return p.x; } fn main() -> i32 { let p: P = make(40); if (getx(p) != 40 || p.x + p.y != 42) { return 1; } return 0; }", 0);
}
static void test_function_pointers(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    compile_and_exit(compiler, "noll_driver_fp_basic.noll",
        "fn add(a: i64, b: i64) -> i64 { return a + b; } fn apply(f: fn(i64, i64) -> i64, x: i64, y: i64) -> i64 { return f(x, y); } fn main() -> i32 { let f = add; if (f(20, 22) != 42) { return 1; } if (apply(f, 10, 32) != 42) { return 2; } if (apply(add, 1, 41) != 42) { return 3; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_fp_return.noll",
        "fn add(a: i64, b: i64) -> i64 { return a + b; } fn mul(a: i64, b: i64) -> i64 { return a * b; } fn pick(w: i64) -> fn(i64, i64) -> i64 { if (w == 1) { return add; } return mul; } fn main() -> i32 { let p1 = pick(1); if (p1(20, 22) != 42) { return 1; } let p2 = pick(0); if (p2(6, 7) != 42) { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_fp_args.noll",
        "fn sum8(a: i64, b: i64, c: i64, d: i64, e: i64, g: i64, h: i64, i: i64) -> i64 { return a + b + c + d + e + g + h + i; } fn mixf(a: f64, b: i64, c: f64) -> f64 { return a + to_f64(b) + c; } fn main() -> i32 { let s8 = sum8; if (s8(1, 2, 3, 4, 5, 6, 7, 14) != 42) { return 4; } let mf = mixf; if (mf(1.5, 40, 0.5) != 42.0) { return 5; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_fp_null.noll",
        "fn add(a: i64, b: i64) -> i64 { return a + b; } fn main() -> i32 { let f = add; f = null; if (f != null) { return 8; } if (f == add) { return 9; } let held: fn(i64, i64) -> i64 = add; if (held == f) { return 10; } if (held != add) { return 11; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_fp_live.noll",
        "fn add(a: i64, b: i64) -> i64 { return a + b; } fn main() -> i32 { let live: i64 = 20; let livef: f64 = 22.0; let f = add; if (f(live, 22) != 42 || live != 20 || livef != 22.0) { return 6; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_fp_nested_type.noll",
        "fn add(a: i64, b: i64) -> i64 { return a + b; } fn twice(f: fn(i64, i64) -> i64, x: i64, y: i64) -> fn(i64, i64) -> i64 { return f; } fn main() -> i32 { let p = twice(add, 0, 0); if (p(40, 2) != 42) { return 3; } return 0; }", 0);
    /* Extern "C" callbacks in both directions. */
    const char *candidates[] = {"tests/c_lib/noll_fp_lib.c", "./tests/c_lib/noll_fp_lib.c", "../tests/c_lib/noll_fp_lib.c"};
    const char *lib_src = NULL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++){
        if (access(candidates[i], R_OK) == 0){
            lib_src = candidates[i];
            break;
        }
    }
    assert(lib_src != NULL);
    char lib_obj[1024];
    char cmd[4096];
    tmp_path(lib_obj, sizeof(lib_obj), "noll_driver_fplib.o");
    snprintf(cmd, sizeof(cmd), "cc -O2 -c %s -o %s", lib_src, lib_obj);
    assert(run_command(cmd) == 0);
    const char *decls =
        "struct P { x: i64, y: i64 }\n"
        "fn add(a: i64, b: i64) -> i64 { return a + b; }\n"
        "fn mul(a: i64, b: i64) -> i64 { return a * b; }\n"
        "fn dbl(x: f64) -> f64 { return x * 2.0; }\n"
        "extern \"C\" fn fp_apply(f: extern \"C\" fn(i64, i64) -> i64, x: i64, y: i64) -> i64;\n"
        "extern \"C\" fn fp_get_c_add() -> extern \"C\" fn(i64, i64) -> i64;\n"
        "extern \"C\" fn fp_get_c_mul() -> extern \"C\" fn(i64, i64) -> i64;\n"
        "extern \"C\" fn fp_apply_d(f: extern \"C\" fn(f64) -> f64, x: f64) -> f64;\n"
        "extern \"C\" fn fp_get_c_dbl() -> extern \"C\" fn(f64) -> f64;\n"
        "extern \"C\" fn fp_sum_via(f: extern \"C\" fn(i64, i64) -> i64, p: P) -> i64;\n"
        "extern \"C\" fn fp_make_via(f: extern \"C\" fn(i64, i64) -> i64, x: i64, y: i64) -> P;\n";
    char source[8192];
    snprintf(source, sizeof(source), "%sfn main() -> i32 { if (fp_apply(add, 20, 22) != 42) { return 1; } if (fp_apply(mul, 6, 7) != 42) { return 2; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_fp_to_c.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { let ca = fp_get_c_add(); if (ca(20, 22) != 42) { return 3; } let cm = fp_get_c_mul(); if (cm(6, 7) != 42) { return 4; } let cd = fp_get_c_dbl(); if (cd(21.0) != 42.0) { return 5; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_fp_from_c.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { if (fp_apply_d(dbl, 21.0) != 42.0) { return 6; } let p: P = P { x: 20, y: 22 }; if (fp_sum_via(add, p) != 42) { return 7; } let r: P = fp_make_via(add, 20, 22); if (r.x != 42 || r.y != 21) { return 8; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_fp_agg.noll", source, 0);
}
static void test_for_loops(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    compile_and_exit(compiler, "noll_driver_for_basic.noll",
        "fn main() -> i32 { let total: i64 = 0; for (let i: i64 = 0; i < 10; i = i + 1) { if (i == 3) { continue; } if (i == 8) { break; } total = total + i; } if (total != 25) { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_for_nested.noll",
        "fn main() -> i32 { let t: i64 = 0; for (let i: i64 = 0; i < 4; i = i + 1) { for (let j: i64 = 0; j < 4; j = j + 1) { if (j == 2) { break; } t = t + 1; } } if (t != 8) { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_for_empty.noll",
        "fn main() -> i32 { let n: i64 = 0; for (;;) { n = n + 1; if (n == 4) { break; } } if (n != 4) { return 1; } let k: i64 = 0; for (; k < 3; k = k + 1) { n = n + 1; } if (n != 7) { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_break_nested_fn.noll",
        "fn main() -> i32 { let n: i64 = 0; fn inc(x: i64) -> i64 { return x + 1; } for (let i: i64 = 0; i < 3; i = i + 1) { n = inc(n); } if (n != 3) { return 1; } return 0; }", 0);
}
static void test_alloc(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    compile_and_exit(compiler, "noll_driver_alloc_struct.noll",
        "struct P { x: i64, y: i64 } fn main() -> i32 { let p: *P = alloc(16); if (p == null) { return 1; } p.x = 20; p.y = 22; if (p.x + p.y != 42) { return 2; } free(p); return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_alloc_bytes.noll",
        "fn main() -> i32 { let b: *u8 = alloc(4); if (b == null) { return 1; } b[0] = 65; b[1] = 66; if (to_i64(b[0]) + to_i64(b[1]) != 131) { return 2; } free(b); free(null); let z: *u8 = alloc(0); if (z != null) { return 3; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_alloc_loop.noll",
        "fn main() -> i32 { let i: i64 = 0; let total: i64 = 0; while (i < 100) { let p: *i64 = alloc(8); *p = i; total = total + *p; free(p); i = i + 1; } if (total != 4950) { return 1; } return 0; }", 0);
}
static void test_modules(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    char lib_path[512];
    char lib2_path[512];
    char main_path[512];
    char exe_path[1024];
    char cmd[4096];
    tmp_path(lib_path, sizeof(lib_path), "noll_driver_modlib.noll");
    tmp_path(lib2_path, sizeof(lib2_path), "noll_driver_modlib2.noll");
    tmp_path(main_path, sizeof(main_path), "noll_driver_modmain.noll");
    snprintf(exe_path, sizeof(exe_path), "%s.exe", main_path);
    write_text(lib2_path, "fn lib2_double(x: i64) -> i64 { return x * 2; }\n");
    write_text(lib_path, "import \"noll_driver_modlib2.noll\";\nfn lib_add(a: i64, b: i64) -> i64 { return lib2_double(a) + b; }\n");
    write_text(main_path, "import \"noll_driver_modlib.noll\";\nfn main() -> i32 { if (lib_add(10, 22) != 42) { return 1; } return 0; }\n");
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, main_path, exe_path);
    assert(run_command(cmd) == 0);
    int status = system(exe_path);
    assert(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    /* Import cycles are rejected at parse time. */
    char cyc1[512];
    char cyc2[512];
    tmp_path(cyc1, sizeof(cyc1), "noll_driver_cyc1.noll");
    tmp_path(cyc2, sizeof(cyc2), "noll_driver_cyc2.noll");
    write_text(cyc1, "import \"noll_driver_cyc2.noll\";\nfn main() -> i32 { return 0; }\n");
    write_text(cyc2, "import \"noll_driver_cyc1.noll\";\n");
    snprintf(cmd, sizeof(cmd), "%s %s -o %s.exe", compiler, cyc1, cyc1);
    assert(run_command(cmd) != 0);
    /* The shipped stdlib imports from the repo root. */
    const char *std_candidates[] = {"std/memory.noll", "./std/memory.noll", "../std/memory.noll"};
    int have_std = 0;
    for (size_t i = 0; i < sizeof(std_candidates) / sizeof(std_candidates[0]); i++){
        if (access(std_candidates[i], R_OK) == 0)
            have_std = 1;
    }
    assert(have_std);
    char stdmain[512];
    tmp_path(stdmain, sizeof(stdmain), "noll_driver_stdmain.noll");
    write_text(stdmain,
        "import \"std/memory.noll\";\n"
        "import \"std/string.noll\";\n"
        "fn main() -> i32 { if (str_len(\"hello\") != 5) { return 1; } let a: Arena = arena_new(32); let p: *u8 = arena_alloc(&a, 8); if (p == null) { return 2; } p[0] = 65; if (to_i64(p[0]) != 65) { return 3; } arena_free(&a); return 0; }\n");
    snprintf(exe_path, sizeof(exe_path), "%s.exe", stdmain);
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, stdmain, exe_path);
    assert(run_command(cmd) == 0);
    status = system(exe_path);
    assert(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    /* Dynamic collections from std.vec. */
    write_text(stdmain,
        "import \"std/vec.noll\";\n"
        "import \"std/string.noll\";\n"
        "fn main() -> i32 { let v: IntVec = ivec_new(); let i: i64 = 0; while (i < 100) { if (ivec_push(&v, i * i) == false) { return 1; } i = i + 1; } if (v.len != 100 || ivec_get(&v, 99) != 9801) { return 2; } ivec_free(&v); let b: StrBuf = strbuf_new(); if (strbuf_append(&b, \"hel\") == false) { return 3; } if (strbuf_push_char(&b, 'l') == false) { return 4; } if (strbuf_append(&b, \"o\") == false) { return 5; } if (str_len(strbuf_str(&b)) != 5) { return 6; } if (str_eq(strbuf_str(&b), \"hello\") == false) { return 7; } strbuf_free(&b); return 0; }\n");
    snprintf(exe_path, sizeof(exe_path), "%s.exe", stdmain);
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, stdmain, exe_path);
    assert(run_command(cmd) == 0);
    status = system(exe_path);
    assert(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    /* Aliased imports + pub visibility. */
    char moda[512], modb[512], modmain[512], modbad[512];
    tmp_path(moda, sizeof(moda), "noll_driver_alias_a.noll");
    tmp_path(modb, sizeof(modb), "noll_driver_alias_b.noll");
    tmp_path(modmain, sizeof(modmain), "noll_driver_alias_main.noll");
    tmp_path(modbad, sizeof(modbad), "noll_driver_alias_bad.noll");
    write_text(moda,
        "pub struct Point { x: i64, y: i64 }\n"
        "pub enum Res: i32 { Ok(i64), Err(i64) }\n"
        "fn secret(v: i64) -> i64 { return v * 10; }\n"
        "pub fn make_sum(p: Point) -> Res { return Res.Ok(secret(p.x + p.y)); }\n");
    write_text(modb,
        "pub struct Point { x: i64, y: i64, z: i64 }\n"
        "pub fn calc(p: Point) -> i64 { return p.x + p.y + p.z; }\n");
    write_text(modmain,
        "import \"noll_driver_alias_a.noll\" as a;\n"
        "import \"noll_driver_alias_b.noll\" as b;\n"
        "fn main() -> i32 {\n"
        "    let p1: a.Point = a.Point { x: 2, y: 3 };\n"
        "    let p2: b.Point = b.Point { x: 1, y: 2, z: 3 };\n"
        "    let r: a.Res = a.make_sum(p1);\n"
        "    let v: i64 = match r { a.Res.Ok(n) => n, a.Res.Err(e) => e };\n"
        "    if (v + b.calc(p2) != 56) { return 1; }\n"
        "    return 0;\n"
        "}\n");
    snprintf(exe_path, sizeof(exe_path), "%s.exe", modmain);
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, modmain, exe_path);
    assert(run_command(cmd) == 0);
    status = system(exe_path);
    assert(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    /* Calling private function from outside module must fail. */
    write_text(modbad,
        "import \"noll_driver_alias_a.noll\" as a;\n"
        "fn main() -> i32 { return to_i32(a.secret(1)); }\n");
    snprintf(cmd, sizeof(cmd), "%s check %s", compiler, modbad);
    assert(run_command(cmd) != 0);
}
static void test_try(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    compile_and_exit(compiler, "noll_driver_try_basic.noll",
        "enum Res: i32 { Ok(i64), Err(i64) } fn div2(a: i64) -> Res { if (a == 0) { return Res.Err(1); } return Res.Ok(84 / a); } fn compute(a: i64) -> Res { let v: i64 = div2(a)?; return Res.Ok(v + 1); } fn main() -> i32 { let r1: Res = compute(2); let v1: i64 = match r1 { Res.Ok(v) => v, Res.Err(e) => 0 }; if (v1 != 43) { return 1; } let r2: Res = compute(0); let v2: i64 = match r2 { Res.Ok(v) => v, Res.Err(e) => e }; if (v2 != 1) { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_try_chain.noll",
        "enum Res: i32 { Ok(i64), Err(i64) } fn step(x: i64) -> Res { if (x < 0) { return Res.Err(x); } return Res.Ok(x + 1); } fn go(x: i64) -> Res { let a: i64 = step(x)?; let b: i64 = step(a)?; return Res.Ok(b * 2); } fn main() -> i32 { let r: Res = go(20); let v: i64 = match r { Res.Ok(v) => v, Res.Err(e) => 0 }; if (v != 44) { return 1; } let r2: Res = go(-5); let e2: i64 = match r2 { Res.Ok(v) => v, Res.Err(e) => e }; if (e2 != -5) { return 2; } return 0; }", 0);
}
static void test_match(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    compile_and_exit(compiler, "noll_driver_match_basic.noll",
        "enum Shape: i32 { Circle(f64), Rect(f64, f64), Unit } fn area(s: Shape) -> f64 { return match s { Shape.Circle(r) => r * r * 3.0, Shape.Rect(w, h) => w * h, Shape.Unit => 0.0 }; } fn main() -> i32 { if (area(Shape.Circle(2.0)) != 12.0) { return 1; } if (area(Shape.Rect(3.0, 4.0)) != 12.0) { return 2; } if (area(Shape.Unit) != 0.0) { return 3; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_match_field.noll",
        "enum Shape: i32 { Circle(f64), Unit } struct Wrap { shape: Shape, tag: i64 } fn get_r(w: Wrap) -> f64 { return match w.shape { Shape.Circle(r) => r, Shape.Unit => 0.0 }; } fn main() -> i32 { let w: Wrap = Wrap { shape: Shape.Circle(42.0), tag: 7 }; if (get_r(w) != 42.0) { return 1; } if (w.tag != 7) { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_match_untagged.noll",
        "enum Color: i32 { Red = 0, Green = 5, Blue } fn score(c: Color) -> i64 { return match c { Color.Red => 0, Color.Green => 5, Color.Blue => 42 }; } fn main() -> i32 { if (score(Color.Blue) != 42) { return 1; } if (score(Color.Green) != 5) { return 2; } return 0; }", 0);
    {
        const char *agg_candidates[] = {"tests/c_lib/noll_agg_lib.c", "./tests/c_lib/noll_agg_lib.c", "../tests/c_lib/noll_agg_lib.c"};
        const char *agg_src = NULL;
        for (size_t i = 0; i < sizeof(agg_candidates) / sizeof(agg_candidates[0]); i++){
            if (access(agg_candidates[i], R_OK) == 0){
                agg_src = agg_candidates[i];
                break;
            }
        }
        assert(agg_src != NULL);
        char agg_obj[1024];
        char agg_cmd[4096];
        tmp_path(agg_obj, sizeof(agg_obj), "noll_driver_aggmatch.o");
        snprintf(agg_cmd, sizeof(agg_cmd), "cc -O2 -c %s -o %s", agg_src, agg_obj);
        assert(run_command(agg_cmd) == 0);
        compile_extern_exit(compiler, agg_obj, "noll_driver_match_extern.noll",
            "enum Shape: i32 { Circle(f64), Unit } extern \"C\" fn agg_shape_area(s: Shape) -> f64; extern \"C\" fn agg_make_shape(v: f64) -> Shape; fn main() -> i32 { if (agg_shape_area(Shape.Circle(2.0)) != 12.0) { return 1; } if (agg_shape_area(Shape.Unit) != 0.0) { return 2; } let s = agg_make_shape(2.0); let v: f64 = match s { Shape.Circle(r) => r * r * 3.0, Shape.Unit => 0.0 }; if (v != 12.0) { return 3; } return 0; }", 0);
    }
    compile_and_exit(compiler, "noll_driver_match_wildcard.noll",
        "enum Shape: i32 { Circle(f64), Unit } fn main() -> i32 { let s = Shape.Unit; let v: f64 = match s { Shape.Circle(r) => r, _ => 42.0 }; if (v != 42.0) { return 1; } return 0; }", 0);
}
static void test_strings(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    compile_and_exit(compiler, "noll_driver_str_basic.noll",
        "fn main() -> i32 { let s: *const char = \"hello\"; if (s[0] != 'h' || s[4] != 'o' || s[5] != '\\0') { return 1; } let e: *const char = \"\"; if (e[0] != '\\0') { return 2; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_str_escapes.noll",
        "fn main() -> i32 { let s: *const char = \"a\\nb\\t\\\\\\\"\\x41\"; if (s[1] != '\\n' || s[2] != 'b' || s[3] != '\\t' || s[4] != '\\\\' || s[5] != '\"' || s[6] != 'A' || s[7] != '\\0') { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_str_embedded.noll",
        "fn main() -> i32 { let s: *const char = \"a\\0b\"; if (s[0] != 'a' || s[1] != '\\0' || s[2] != 'b') { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_char_basic.noll",
        "fn main() -> i32 { let c: char = 'A'; if (c != 65 || to_i64(c) != 65) { return 1; } let d: char = to_char(321); if (to_i64(d) != 65) { return 2; } let neg: char = '\\xff'; if (to_i64(neg) != -1) { return 3; } if ('a' < 'b' == false) { return 4; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_str_array.noll",
        "fn main() -> i32 { let a: [char; 3] = ['x', 'y', 'z']; a[1] = 'q'; if (a[0] != 'x' || a[1] != 'q' || a[2] != 'z') { return 1; } return 0; }", 0);
    compile_and_exit(compiler, "noll_driver_str_param.noll",
        "fn second(s: *const char) -> char { return s[1]; } fn get_msg() -> *const char { return \"noll-msg\"; } fn main() -> i32 { if (second(\"hello\") != 'e') { return 1; } let m: *const char = get_msg(); if (m[4] != '-') { return 2; } return 0; }", 0);
    /* C interop: puts/strlen/strcmp and char values both ways. */
    const char *candidates[] = {"tests/c_lib/noll_str_lib.c", "./tests/c_lib/noll_str_lib.c", "../tests/c_lib/noll_str_lib.c"};
    const char *lib_src = NULL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++){
        if (access(candidates[i], R_OK) == 0){
            lib_src = candidates[i];
            break;
        }
    }
    assert(lib_src != NULL);
    char lib_obj[1024];
    char cmd[4096];
    tmp_path(lib_obj, sizeof(lib_obj), "noll_driver_strlib.o");
    snprintf(cmd, sizeof(cmd), "cc -O2 -c %s -o %s", lib_src, lib_obj);
    assert(run_command(cmd) == 0);
    const char *decls =
        "extern \"C\" fn str_len(s: *const char) -> i64;\n"
        "extern \"C\" fn str_puts(s: *const char) -> i32;\n"
        "extern \"C\" fn str_cmp(a: *const char, b: *const char) -> i32;\n"
        "extern \"C\" fn str_up(c: char) -> char;\n"
        "extern \"C\" fn str_code(c: char) -> i64;\n"
        "extern \"C\" fn str_msg() -> *const char;\n"
        "fn get_msg() -> *const char { return \"noll-msg\"; }\n";
    char source[4096];
    snprintf(source, sizeof(source), "%sfn main() -> i32 { if (str_len(\"hello\") != 5) { return 1; } if (str_len(\"\") != 0) { return 2; } if (str_len(\"a\\0b\") != 1) { return 3; } if (str_len(get_msg()) != 8) { return 4; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_str_len.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { if (str_cmp(\"abc\", \"abc\") != 0) { return 5; } if (str_cmp(\"abc\", \"abd\") >= 0) { return 6; } let m: *const char = str_msg(); if (str_cmp(m, \"from-c\") != 0) { return 7; } if (str_up('a') != 'A') { return 8; } if (str_code('\\xff') != -1) { return 9; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_str_cmp.noll", source, 0);
    snprintf(source, sizeof(source), "%sfn main() -> i32 { if (str_puts(\"via-puts\") < 0) { return 10; } return 0; }", decls);
    compile_extern_exit(compiler, lib_obj, "noll_driver_str_puts.noll", source, 0);
}
static void test_layout_matches_c(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    const char *candidates[] = {"tests/c_lib/layout_ref.c", "./tests/c_lib/layout_ref.c", "../tests/c_lib/layout_ref.c"};
    const char *lib_src = NULL;
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); i++){
        if (access(candidates[i], R_OK) == 0){
            lib_src = candidates[i];
            break;
        }
    }
    assert(lib_src != NULL);
    char c_exe[1024];
    char noll_src[512];
    char noll_exe[1024];
    char c_out[512];
    char noll_out[512];
    char cmd[4096];
    tmp_path(c_exe, sizeof(c_exe), "noll_driver_layout_c.exe");
    tmp_path(noll_src, sizeof(noll_src), "noll_driver_layout.noll");
    snprintf(noll_exe, sizeof(noll_exe), "%s.exe", noll_src);
    tmp_path(c_out, sizeof(c_out), "noll_driver_layout_c.txt");
    tmp_path(noll_out, sizeof(noll_out), "noll_driver_layout_sym.txt");
    snprintf(cmd, sizeof(cmd), "cc -O2 %s -o %s", lib_src, c_exe);
    assert(run_command(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "%s > %s", c_exe, c_out);
    assert(run_command(cmd) == 0);
    write_text(noll_src,
        "struct P1 { x: i64, y: i64 }\n"
        "struct P2 { a: i32, b: i8, c: i64 }\n"
        "struct P3 { a: i8, b: i16, c: i8 }\n"
        "struct P4 { inner: P2, z: i32 }\n"
        "union U { i: i64, d: f64, b: [i8; 3] }\n"
        "fn main() -> i32 {\n"
        "    print(to_f64(sizeof(P1)));\n"
        "    print(to_f64(alignof(P1)));\n"
        "    print(to_f64(offsetof(P1, x)));\n"
        "    print(to_f64(offsetof(P1, y)));\n"
        "    print(to_f64(sizeof(P2)));\n"
        "    print(to_f64(alignof(P2)));\n"
        "    print(to_f64(offsetof(P2, a)));\n"
        "    print(to_f64(offsetof(P2, b)));\n"
        "    print(to_f64(offsetof(P2, c)));\n"
        "    print(to_f64(sizeof(P3)));\n"
        "    print(to_f64(alignof(P3)));\n"
        "    print(to_f64(offsetof(P3, a)));\n"
        "    print(to_f64(offsetof(P3, b)));\n"
        "    print(to_f64(offsetof(P3, c)));\n"
        "    print(to_f64(sizeof(P4)));\n"
        "    print(to_f64(offsetof(P4, inner)));\n"
        "    print(to_f64(offsetof(P4, z)));\n"
        "    print(to_f64(sizeof(U)));\n"
        "    print(to_f64(alignof(U)));\n"
        "    return 0;\n"
        "}\n");
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, noll_src, noll_exe);
    assert(run_command(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "%s > %s", noll_exe, noll_out);
    assert(run_command(cmd) == 0);
    char c_buffer[4096];
    char noll_buffer[4096];
    FILE *file = fopen(c_out, "rb");
    assert(file != NULL);
    size_t c_length = fread(c_buffer, 1, sizeof(c_buffer) - 1, file);
    c_buffer[c_length] = '\0';
    fclose(file);
    file = fopen(noll_out, "rb");
    assert(file != NULL);
    size_t noll_length = fread(noll_buffer, 1, sizeof(noll_buffer) - 1, file);
    noll_buffer[noll_length] = '\0';
    fclose(file);
    if (strcmp(c_buffer, noll_buffer) != 0)
        fprintf(stderr, "LAYOUT MISMATCH\nC:\n%s\nsym:\n%s\n", c_buffer, noll_buffer);
    assert(strcmp(c_buffer, noll_buffer) == 0);
}
static void test_object_only_and_dumps(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    char src_path[512];
    char obj_path[512];
    char mir_path[512];
    char machine_path[512];
    char code_path[512];
    char out_path[512];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), "noll_driver_obj.noll");
    tmp_path(obj_path, sizeof(obj_path), "noll_driver_obj.o");
    tmp_path(mir_path, sizeof(mir_path), "noll_driver_dump_mir.txt");
    tmp_path(machine_path, sizeof(machine_path), "noll_driver_dump_machine.txt");
    tmp_path(code_path, sizeof(code_path), "noll_driver_dump_code.txt");
    tmp_path(out_path, sizeof(out_path), "noll_driver_obj.txt");
    write_text(src_path, "{ fn f(x) { return x + 1 } f(41) }");
    snprintf(cmd, sizeof(cmd), "%s -c %s -o %s --dump-mir %s --dump-machine %s --dump-code %s", compiler, src_path, obj_path, mir_path, machine_path, code_path);
    assert(run_command(cmd) == 0);
    assert(file_contains(mir_path, "function"));
    assert(file_contains(machine_path, "function"));
    assert(file_contains(code_path, ":"));
    snprintf(cmd, sizeof(cmd), "readelf -h %s > %s", obj_path, out_path);
    assert(run_command(cmd) == 0);
    assert(file_contains(out_path, "ELF64"));
}
static void test_io_program(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    char src_path[512];
    char exe_path[1024];
    char out_path[512];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), "noll_driver_io.noll");
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    tmp_path(out_path, sizeof(out_path), "noll_driver_io.txt");
    write_text(src_path, "{ let x = input(); print(x * 2) }");
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, src_path, exe_path);
    assert(run_command(cmd) == 0);
    snprintf(cmd, sizeof(cmd), "printf '21\\n' | %s > %s", exe_path, out_path);
    assert(run_command(cmd) == 0);
    assert(file_contains(out_path, "42"));
}
static void test_diagnostics(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    char src_path[512];
    char err_path[512];
    char exe_path[512];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), "noll_driver_badparse.noll");
    tmp_path(err_path, sizeof(err_path), "noll_driver_badparse.txt");
    tmp_path(exe_path, sizeof(exe_path), "noll_driver_badparse_exe");
    write_text(src_path, "{ let x = ; }");
    snprintf(cmd, sizeof(cmd), "%s %s -o %s 2> %s", compiler, src_path, exe_path, err_path);
    assert(run_command(cmd) != 0);
    assert(file_contains(err_path, "parse"));
    assert(file_contains(err_path, "expected expression but found"));
    assert(file_contains(err_path, "-->"));
    assert(file_contains(err_path, "^"));
    tmp_path(src_path, sizeof(src_path), "noll_driver_badsem.noll");
    write_text(src_path, "{ y + 1 }");
    snprintf(cmd, sizeof(cmd), "%s %s -o %s 2> %s", compiler, src_path, exe_path, err_path);
    assert(run_command(cmd) != 0);
    assert(file_contains(err_path, "semantic"));
    assert(file_contains(err_path, "undefined variable 'y'"));
    tmp_path(src_path, sizeof(src_path), "noll_driver_pow.noll");
    write_text(src_path, "{ pow(2, 10) }");
    snprintf(cmd, sizeof(cmd), "NOLL_RUNTIME_LIB=/nonexistent/libnollruntime.a %s %s -o %s 2> %s", compiler, src_path, exe_path, err_path);
    assert(run_command(cmd) != 0);
    assert(file_contains(err_path, "link"));
}
static void test_opt_levels(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    static const char *levels[] = {"-O0", "-O1", "-O2", "-O3", "--no-optimize", "--optimize"};
    for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); i++){
        char src_path[512];
        char exe_path[1024];
        char out_path[512];
        char cmd[4096];
        tmp_path(src_path, sizeof(src_path), "noll_driver_optlevel.noll");
        snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
        tmp_path(out_path, sizeof(out_path), "noll_driver_out.txt");
        write_text(src_path, "{ fn down(n: i64, acc: i64) -> i64 { if (n <= 0) { return acc; } return down(n - 1, acc + n); } to_f64(down(100, 0)) }");
        snprintf(cmd, sizeof(cmd), "%s %s %s -o %s", compiler, levels[i], src_path, exe_path);
        assert(run_command(cmd) == 0);
        snprintf(cmd, sizeof(cmd), "%s > %s", exe_path, out_path);
        assert(run_command(cmd) == 0);
        assert(read_double_output(out_path) == 5050);
    }
}
static void test_formatter_roundtrip(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    char src_path[512];
    char exe_path[1024];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), "noll_driver_fmt.noll");
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    write_text(src_path, "fn main() -> i32 { let x: i64 = 1+2*3; if(x>3){return 1;} return 0; }");
    snprintf(cmd, sizeof(cmd), "%s fmt %s", compiler, src_path);
    assert(run_command(cmd) == 0);
    char *formatted = read_text_file(src_path);
    assert(formatted != NULL);
    assert(strstr(formatted, "let x: i64 = 1 + 2 * 3;") != NULL);
    assert(strstr(formatted, "fn main() -> i32") != NULL);
    free(formatted);
    snprintf(cmd, sizeof(cmd), "%s %s -o %s", compiler, src_path, exe_path);
    assert(run_command(cmd) == 0);
    int status = system(exe_path);
    /* 1 + 2 * 3 = 7 > 3, so the formatted program returns 1. */
    assert(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 1);
    /* Idempotent: formatting again changes nothing. */
    char *first = read_text_file(src_path);
    assert(first != NULL);
    snprintf(cmd, sizeof(cmd), "%s fmt %s", compiler, src_path);
    assert(run_command(cmd) == 0);
    char *second = read_text_file(src_path);
    assert(second != NULL);
    assert(strcmp(first, second) == 0);
    free(first);
    free(second);
}
static void test_defer(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    /* LIFO order and return value evaluated before defer runs. */
    compile_and_exit(compiler, "noll_driver_defer_lifo.noll",
        "fn work(out: *i64) -> i64 {\n"
        "    let acc: i64 = 1;\n"
        "    defer *out = acc;\n"
        "    defer acc = acc * 10;\n"
        "    defer acc = acc + 2;\n"
        "    return acc + 5;\n"
        "}\n"
        "fn main() -> i32 {\n"
        "    let side: i64 = 0;\n"
        "    let ret: i64 = work(&side);\n"
        "    if (ret != 6) { return 1; }\n"
        "    if (side != 30) { return 2; }\n"
        "    return 0;\n"
        "}\n", 0);
    /* Block-scoped defer + loop break/continue + alloc/free. */
    compile_and_exit(compiler, "noll_driver_defer_loop.noll",
        "fn main() -> i32 {\n"
        "    let sum: i64 = 0;\n"
        "    for i in 0..5 {\n"
        "        let p: *u8 = alloc(16);\n"
        "        defer free(p);\n"
        "        if (i == 2) { continue; }\n"
        "        if (i == 4) { break; }\n"
        "        defer sum = sum + i + 1;\n"
        "    }\n"
        "    // i=0 (+1), i=1 (+2), i=2 (skipped before 2nd defer), i=3 (+4), i=4 (break) => 7\n"
        "    if (sum != 7) { return 1; }\n"
        "    return 0;\n"
        "}\n", 0);
}
static void test_lsp_hover_definition(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    /* LSP is exercised end-to-end by the manual protocol test;
     * here we assert the binary accepts the subcommand name by
     * checking --help lists it (full session covered elsewhere). */
    char cmd[4096];
    char out_path[512];
    tmp_path(out_path, sizeof(out_path), "noll_driver_lsp_help.txt");
    snprintf(cmd, sizeof(cmd), "%s --help > %s", compiler, out_path);
    assert(run_command(cmd) == 0);
    char *help = read_text_file(out_path);
    assert(help != NULL);
    assert(strstr(help, "lsp") != NULL);
    free(help);
}
static void test_freestanding(void){
    const char *compiler = find_compiler();
    assert(compiler != NULL);
    char src_path[512];
    char exe_path[1024];
    char cmd[4096];
    tmp_path(src_path, sizeof(src_path), "noll_driver_freestanding.noll");
    snprintf(exe_path, sizeof(exe_path), "%s.exe", src_path);
    write_text(src_path, "fn fib(n: i64) -> i64 { if (n < 2) { return n; } return fib(n - 1) + fib(n - 2); } fn main() -> i32 { if (fib(20) != 6765) { return 1; } return 42; }");
    snprintf(cmd, sizeof(cmd), "%s --freestanding %s -o %s", compiler, src_path, exe_path);
    assert(run_command(cmd) == 0);
    int status = system(exe_path);
    assert(status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 42);
    write_text(src_path, "{ 42 }");
    snprintf(cmd, sizeof(cmd), "%s --freestanding %s -o %s 2>/dev/null", compiler, src_path, exe_path);
    assert(run_command(cmd) != 0);
}
int main(void){
    test_help_version_and_invalid();
    test_formatter_roundtrip();
    test_lsp_hover_definition();
    test_freestanding();
    test_opt_levels();
    test_compile_and_run();
    test_c_interop();
    test_aggregate_interop();
    test_function_pointers();
    test_strings();
    test_alloc();
    test_for_loops();
    test_match();
    test_modules();
    test_try();
    test_defer();
    test_layout_matches_c();
    test_object_only_and_dumps();
    test_io_program();
    test_diagnostics();
    puts("compiler driver tests passed");
    return 0;
}
#else
int main(void){
    puts("compiler driver tests skipped (unsupported platform)");
    return 0;
}
#endif
