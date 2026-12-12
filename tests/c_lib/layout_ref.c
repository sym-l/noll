/* Layout reference values from the system C compiler, printed for
 * comparison with noll's sizeof/alignof/offsetof in the driver test. */
#include <stddef.h>
#include <stdio.h>

struct P1 { long long x; long long y; };
struct P2 { int a; char b; long long c; };
struct P3 { char a; short b; char c; };
struct P2_inner { int a; char b; long long c; };
struct P4 { struct P2_inner inner; int z; };
union U { long long i; double d; char b[3]; };

int main(void) {
    printf("%zu\n", sizeof(struct P1));
    printf("%zu\n", _Alignof(struct P1));
    printf("%zu\n", offsetof(struct P1, x));
    printf("%zu\n", offsetof(struct P1, y));
    printf("%zu\n", sizeof(struct P2));
    printf("%zu\n", _Alignof(struct P2));
    printf("%zu\n", offsetof(struct P2, a));
    printf("%zu\n", offsetof(struct P2, b));
    printf("%zu\n", offsetof(struct P2, c));
    printf("%zu\n", sizeof(struct P3));
    printf("%zu\n", _Alignof(struct P3));
    printf("%zu\n", offsetof(struct P3, a));
    printf("%zu\n", offsetof(struct P3, b));
    printf("%zu\n", offsetof(struct P3, c));
    printf("%zu\n", sizeof(struct P4));
    printf("%zu\n", offsetof(struct P4, inner));
    printf("%zu\n", offsetof(struct P4, z));
    printf("%zu\n", sizeof(union U));
    printf("%zu\n", _Alignof(union U));
    return 0;
}
