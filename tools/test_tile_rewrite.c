/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
   test_tile_rewrite.c - the plugin's tile rewrite (plugin/nvmtl_tile_rewrite.h, round 19) against the translator's
   (nvmtl_tile_rewrite, translator/src/native/tile_imageblock.rs), byte for byte: the text, or the error message, of
   every tile function given and of the translator's own test shapes (and what it refuses in them), at tile sizes
   16x16, 32x32, 8x4, 1x1, 1024x1024 and out of range, and at 1, 2, 4 and 8 samples and a count Metal has not.
   Build and run (no GPU, no Metal):
     cc -std=c11 -Wall -Wextra -I plugin tools/test_tile_rewrite.c -o /tmp/test_tile_rewrite
     /tmp/test_tile_rewrite TRANSLATOR.dylib [FILE.ll ... | @LIST]
   Prints one line per arm and "compared N, different 0" at the end; exits 1 on any difference. */
#include <dlfcn.h>
#include "nvmtl_tile_rewrite.h"

typedef int (*tr_fn)(const char *, uint32_t, uint32_t, uint32_t, uint8_t **, size_t *, char *, size_t);
static tr_fn xl;
static unsigned compared, different, ok_text, errors;

static void one(const char *what, const char *ll, uint32_t tw, uint32_t th, uint32_t s)
{
    uint8_t *a = NULL; size_t an = 0; char ae[2048] = { 0 };
    const int ar = xl(ll, tw, th, s, &a, &an, ae, sizeof ae);
    char *b = NULL; char be[2048] = { 0 };
    const int br = nvmtl_tile_rewrite_text(ll, tw, th, s, &b, be, sizeof be);
    compared++;
    int same = (ar != 0) == (br != 0);
    if (same && !ar) same = an == strlen(b) && !memcmp(a, b, an);
    if (same && ar) same = !strcmp(ae, be);
    if (!same) {
        different++;
        printf("DIFFERENT %s %ux%u %u: translator %s%s / plugin %s%s\n", what, tw, th, s, ar ? "error: " : "text", ar ? ae : "",
               br ? "error: " : "text", br ? be : "");
        if (!ar && !br) {
            size_t i = 0; while (i < an && a[i] == (uint8_t)b[i]) i++;
            printf("  first difference at byte %zu: translator \"%.60s\" plugin \"%.60s\"\n", i, (const char *)a + i, b + i);
        }
    } else if (ar) errors++; else ok_text++;
    free(b);   /* the translator's buffer is its allocator's (Box<[u8]>), left as the plugin leaves it */
}

static void sizes(const char *what, const char *ll)
{
    static const uint32_t T[][2] = { { 16, 16 }, { 32, 32 }, { 8, 4 }, { 1, 1 }, { 1024, 1024 }, { 0, 16 }, { 16, 1025 } };
    static const uint32_t S[] = { 1, 2, 4, 8, 3 };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++)
        for (size_t j = 0; j < sizeof S / sizeof S[0]; j++)
            one(what, ll, T[i][0], T[i][1], S[j]);
}

static char *slurp(const char *p)
{
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long k = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)k + 1); if (!b) { fclose(f); return NULL; }
    size_t r = fread(b, 1, (size_t)k, f); fclose(f); b[r] = 0; return b;
}
static char *replace(const char *s, const char *from, const char *to)
{
    const char *at = strstr(s, from); if (!at) return NULL;
    size_t n = strlen(s) - strlen(from) + strlen(to);
    char *o = malloc(n + 1);
    memcpy(o, s, (size_t)(at - s)); strcpy(o + (at - s), to); strcat(o, at + strlen(from)); return o;
}

/* the translator's test shapes (tile_imageblock.rs tests, the wrapper's tile_function_constant_tests) */
static const char TILE[] =
"\n%\"struct.metal::_imageblock_base\" = type { ptr addrspace(4) }\n"
"define void @tile_k(%\"struct.metal::_imageblock_base\" %0, <2 x i16> noundef %1, ptr addrspace(2) nocapture noundef readonly align 4 dereferenceable(4) \"air-buffer-no-alias\" %2) local_unnamed_addr #0 {\n"
"  %4 = tail call fast <4 x half> @air.load.implicit_imageblock.v4f16(i32 0, <2 x i16> %1, i32 0, i16 0) #3\n"
"  %5 = tail call fast float @air.load.implicit_imageblock.f32(i32 1, <2 x i16> %1, i32 0, i16 0) #3\n"
"  %6 = load float, ptr addrspace(2) %2, align 4\n"
"  %7 = fadd float %5, %6\n"
"  tail call void @air.store.implicit_imageblock.v4f16(<4 x half> %4, i32 0, <2 x i16> %1, i32 0, i16 0) #4\n"
"  tail call void @air.store.implicit_imageblock.f32(float %7, i32 1, <2 x i16> %1, i32 0, i16 0) #4\n"
"  ret void\n"
"}\n"
"declare <4 x half> @air.load.implicit_imageblock.v4f16(i32, <2 x i16>, i32, i16) local_unnamed_addr #1\n"
"declare float @air.load.implicit_imageblock.f32(i32, <2 x i16>, i32, i16) local_unnamed_addr #1\n"
"declare void @air.store.implicit_imageblock.v4f16(<4 x half>, i32, <2 x i16>, i32, i16) local_unnamed_addr #2\n"
"declare void @air.store.implicit_imageblock.f32(float, i32, <2 x i16>, i32, i16) local_unnamed_addr #2\n"
"!air.kernel = !{!9}\n"
"!9 = !{ptr @tile_k, !10, !11}\n"
"!10 = !{}\n"
"!11 = !{!12, !14, !15}\n"
"!12 = !{i32 0, !\"air.imageblock\", !\"implicit\", !\"air.struct_type_info\", !13, !\"air.arg_type_align_size\", i32 8, !\"air.arg_type_name\", !\"imageblock<Px, layout_implicit>\", !\"air.arg_name\", !\"ib\"}\n"
"!13 = !{i32 0, i32 8, i32 0, !\"half4\", !\"c\", !\"air.render_target\", i32 0, i32 8, i32 4, i32 0, !\"float\", !\"d\", !\"air.render_target\", i32 1}\n"
"!14 = !{i32 1, !\"air.thread_position_in_threadgroup\", !\"air.arg_type_name\", !\"ushort2\", !\"air.arg_name\", !\"tid\"}\n"
"!15 = !{i32 2, !\"air.buffer\", !\"air.buffer_size\", i32 4, !\"air.location_index\", i32 0, i32 1, !\"air.read\", !\"air.address_space\", i32 2, !\"air.arg_type_size\", i32 4, !\"air.arg_type_align_size\", i32 4, !\"air.arg_type_name\", !\"float\", !\"air.arg_name\", !\"g\"}\n";
static const char TILE_MS[] =
"\n%\"struct.metal::_imageblock_base\" = type { ptr addrspace(4) }\n"
"define void @tile_ms(%\"struct.metal::_imageblock_base\" %0, <2 x i16> noundef %1) local_unnamed_addr #0 {\n"
"entry:\n"
"  %n = tail call i16 @air.get_imageblock_samples() #4\n"
"  br label %loop\n"
"loop:\n"
"  %s = phi i16 [ 0, %entry ], [ %s2, %loop ]\n"
"  %v = tail call fast <4 x half> @air.load.implicit_imageblock.v4f16(i32 0, <2 x i16> %1, i32 2, i16 %s) #5\n"
"  %x = extractelement <4 x half> %v, i64 0\n"
"  %f = uitofp i16 %s to half\n"
"  %m = fmul half %f, 0xH3000\n"
"  %y = fadd half %x, %m\n"
"  %w = insertelement <4 x half> %v, half %y, i64 0\n"
"  tail call void @air.store.implicit_imageblock.v4f16(<4 x half> %w, i32 0, <2 x i16> %1, i32 2, i16 %s) #6\n"
"  %s2 = add i16 %s, 1\n"
"  %c = icmp ult i16 %s2, %n\n"
"  br i1 %c, label %loop, label %done\n"
"done:\n"
"  ret void\n"
"}\n"
"declare i16 @air.get_imageblock_samples() local_unnamed_addr #1\n"
"declare <4 x half> @air.load.implicit_imageblock.v4f16(i32, <2 x i16>, i32, i16) local_unnamed_addr #2\n"
"declare void @air.store.implicit_imageblock.v4f16(<4 x half>, i32, <2 x i16>, i32, i16) local_unnamed_addr #3\n"
"!air.kernel = !{!9}\n"
"!9 = !{ptr @tile_ms, !10, !11}\n"
"!10 = !{}\n"
"!11 = !{!12, !14}\n"
"!12 = !{i32 0, !\"air.imageblock\", !\"implicit\", !\"air.struct_type_info\", !13, !\"air.arg_type_align_size\", i32 8, !\"air.arg_type_name\", !\"imageblock<Pm, layout_implicit>\", !\"air.arg_name\", !\"ib\"}\n"
"!13 = !{i32 0, i32 8, i32 0, !\"half4\", !\"c\", !\"air.render_target\", i32 0}\n"
"!14 = !{i32 1, !\"air.thread_position_in_threadgroup\", !\"air.arg_type_name\", !\"ushort2\", !\"air.arg_name\", !\"tid\"}\n";

int main(int argc, char **argv)
{
    if (argc < 2) { fprintf(stderr, "usage: test_tile_rewrite TRANSLATOR.dylib [FILE.ll ... | @LIST]\n"); return 2; }
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h || !(xl = (tr_fn)dlsym(h, "nvmtl_tile_rewrite"))) { fprintf(stderr, "no nvmtl_tile_rewrite in %s\n", argv[1]); return 2; }
    sizes("TILE", TILE);
    sizes("TILE_MS", TILE_MS);
    /* what the translator refuses in them, and shapes around each rule */
    const struct { const char *what, *base, *from, *to; } v[] = {
        { "explicit", TILE, "\"implicit\"", "\"explicit\"" },
        { "computed attachment", TILE, "i32 1, <2 x i16> %1, i32 0, i16 0) #3", "i32 %6, <2 x i16> %1, i32 0, i16 0) #3" },
        { "imageblock width", TILE, "!air.kernel", "declare i32 @air.get_imageblock_width()\n!air.kernel" },
        { "pixel rate", TILE_MS, "i32 2, i16 %s) #5", "i32 0, i16 %s) #5" },
        { "pixel rate store", TILE_MS, "i32 2, i16 %s) #6", "i32 0, i16 %s) #6" },
        { "attachment 8", TILE, "f32(i32 1, <2 x i16> %1, i32 0, i16 0) #3", "f32(i32 8, <2 x i16> %1, i32 0, i16 0) #3" },
        { "two types", TILE, "f32(i32 1, <2 x i16> %1, i32 0, i16 0) #3", "f32(i32 0, <2 x i16> %1, i32 0, i16 0) #3" },
        { "int attachment", TILE, "@air.load.implicit_imageblock.f32(", "@air.load.implicit_imageblock.i32(" },
        { "v3 lanes", TILE, "store.implicit_imageblock.v4f16(<4 x half> %4", "store.implicit_imageblock.v3f16(<3 x half> %4" },
        { "v2 load", TILE, "%4 = tail call fast <4 x half> @air.load.implicit_imageblock.v4f16", "%4 = tail call fast <2 x half> @air.load.implicit_imageblock.v2f16" },
        { "v5 lanes", TILE, "@air.load.implicit_imageblock.v4f16(i32 0", "@air.load.implicit_imageblock.v5f16(i32 0" },
        { "no kernel", TILE, "!air.kernel = !{!9}", "!air.vertex = !{!9}" },
        { "no argument list", TILE, "!9 = !{ptr @tile_k, !10, !11}", "!9 = !{ptr @tile_k}" },
        { "no imageblock argument", TILE, "!\"air.imageblock\"", "!\"air.imageblockx\"" },
        { "imageblock last", TILE, "!11 = !{!12, !14, !15}", "!11 = !{!14, !15, !12}" },
        { "crlf", TILE, "  ret void\n", "  ret void\r\n" },
        { "indented node", TILE, "!14 = !{i32 1,", "  !14 = !{i32 1," },
        { "no implicit", TILE, "implicit_imageblock", "nothing_here" },
    };
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        char *s = replace(v[i].base, v[i].from, v[i].to);
        if (!s) { printf("FAIL shape %s: its pattern is not in the base\n", v[i].what); different++; continue; }
        if (!strcmp(v[i].what, "no implicit")) { char *t; while ((t = strstr(s, "implicit_imageblock"))) memcpy(t, "nothing_here_______", 19); }
        sizes(v[i].what, s);
        free(s);
    }
    unsigned files = 0;
    for (int a = 2; a < argc; a++) {
        if (argv[a][0] == '@') {
            FILE *f = fopen(argv[a] + 1, "r"); char line[4096];
            while (f && fgets(line, sizeof line, f)) {
                line[strcspn(line, "\t\r\n")] = 0;
                if (!line[0]) continue;
                char *ll = slurp(line); if (!ll) { printf("FAIL cannot read %s\n", line); different++; continue; }
                sizes(line, ll); free(ll); files++;
            }
            if (f) fclose(f);
        } else {
            char *ll = slurp(argv[a]); if (!ll) { printf("FAIL cannot read %s\n", argv[a]); different++; continue; }
            sizes(argv[a], ll); free(ll); files++;
        }
    }
    printf("files %u; compared %u (text %u, errors %u), different %u\n", files, compared, ok_text, errors, different);
    return different ? 1 : 0;
}
