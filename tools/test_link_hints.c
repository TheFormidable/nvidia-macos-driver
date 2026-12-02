/* test_link_hints.c - round 31: a linked text's optimization hints dropped (plugin/nvmtl_link_hints.h).
     cc -std=c11 -Wall -Wextra -I plugin tools/test_link_hints.c -o /tmp/test_link_hints && /tmp/test_link_hints
   SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include "nvmtl_link_hints.h"

static int fails;
static void expect(const char *what, const char *in, int want_rc, const char *want, unsigned want_dropped)
{
    char *out = NULL; size_t n = 0; unsigned d = 0;
    const int rc = nvmtl_link_hints_dropped(in, strlen(in), &out, &n, &d);
    const char *got = rc == 1 ? out : in;
    const int ok = rc == want_rc && !strcmp(got, want) && d == want_dropped && (rc != 1 || n == strlen(out));
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) { printf("  rc %d (want %d), dropped %u (want %u)\n--- got\n%s--- want\n%s", rc, want_rc, d, want_dropped, got, want); fails++; }
    free(out);
}

int main(void)
{
    expect("nothing to drop: no copy",
           "define void @f() {\n  ret void\n}\n!0 = !{i32 1}\n", 0,
           "define void @f() {\n  ret void\n}\n!0 = !{i32 1}\n", 0);
    expect("a linked body's !tbaa (the effect of r_k31_linkmd)",
           "define float @e(ptr %p) {\n  %1 = load float, ptr %p, align 4, !tbaa !26\n  ret float %1\n}\n", 1,
           "define float @e(ptr %p) {\n  %1 = load float, ptr %p, align 4\n  ret float %1\n}\n", 1);
    expect("several on one line, the others kept in order",
           "define void @f(ptr %p) {\n  store i32 0, ptr %p, align 4, !tbaa !3, !alias.scope !7, !noalias !9\n"
           "  %v = load i32, ptr %p, align 4, !range !12, !dbg !4\n  br label %x, !llvm.loop !15\n"
           "x:\n  call void @llvm.memcpy(ptr %p, ptr %p, i64 8, i1 false), !tbaa.struct !20\n  ret void\n}\n", 1,
           "define void @f(ptr %p) {\n  store i32 0, ptr %p, align 4\n"
           "  %v = load i32, ptr %p, align 4, !dbg !4\n  br label %x\n"
           "x:\n  call void @llvm.memcpy(ptr %p, ptr %p, i64 8, i1 false)\n  ret void\n}\n", 6);
    expect("a scope declaration's call goes, its declaration stays",
           "define void @f() {\n  tail call void @llvm.experimental.noalias.scope.decl(metadata !89)\n  ret void\n}\n"
           "declare void @llvm.experimental.noalias.scope.decl(metadata)\n", 1,
           "define void @f() {\n  ret void\n}\ndeclare void @llvm.experimental.noalias.scope.decl(metadata)\n", 1);
    expect("outside bodies nothing is touched (globals, metadata, named nodes)",
           "@g = global i32 0, !tbaa !1\n!air.x = !{!2}\n!2 = !{!\"a\", !3}\n!3 = !{!\"tbaa\", !4}\n", 0,
           "@g = global i32 0, !tbaa !1\n!air.x = !{!2}\n!2 = !{!\"a\", !3}\n!3 = !{!\"tbaa\", !4}\n", 0);
    expect("a name that only begins like a kind, and an inline node, stay",
           "define void @f(ptr %p) {\n  %a = load i32, ptr %p, !tbaa2 !3\n  %b = load i32, ptr %p, !range !{i32 0, i32 4}\n  ret void\n}\n", 0,
           "define void @f(ptr %p) {\n  %a = load i32, ptr %p, !tbaa2 !3\n  %b = load i32, ptr %p, !range !{i32 0, i32 4}\n  ret void\n}\n", 0);
    expect("two bodies, the text's last line without a newline",
           "define void @a(ptr %p) {\n  %x = load i8, ptr %p, !tbaa !1\n  ret void\n}\n\ndefine void @b(ptr %p) {\n"
           "  %y = load i8, ptr %p, !noalias !2\n  ret void\n}", 1,
           "define void @a(ptr %p) {\n  %x = load i8, ptr %p\n  ret void\n}\n\ndefine void @b(ptr %p) {\n"
           "  %y = load i8, ptr %p\n  ret void\n}", 2);
    printf("%s\n", fails ? "test_link_hints: FAIL" : "test_link_hints: all ok");
    return fails != 0;
}
