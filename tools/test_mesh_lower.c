/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
   test_mesh_lower.c - the plugin's mesh lowering (plugin/nvmtl_mesh_lower.h, round 20) against the translator's
   (nvmtl_lower_mesh2: mesh_lower.rs), byte for byte: the object kernel, the mesh kernel, the vertex function and the
   layout of each case of CASES, or that both refuse it (the port declines what the translator refuses).
   Build and run (no GPU, no Metal):
     cc -std=c11 -Wall -Wextra -I plugin tools/test_mesh_lower.c -o /tmp/test_mesh_lower
     /tmp/test_mesh_lower TRANSLATOR.dylib @CASES
   CASES: lines "mesh.ll<TAB>mesh entry<TAB>mode<TAB>cap[<TAB>object.ll<TAB>object entry]". Prints the differences and
   "compared N, different 0, ..." at the end; exits 1 on any difference. */
#include <dlfcn.h>
#include "nvmtl_mesh_lower.h"

typedef int (*m2_fn)(const char *, const char *, const char *, const char *, uint32_t, uint32_t, uint8_t **, size_t *, uint8_t **,
                     size_t *, uint8_t **, size_t *, uint32_t *, char *, size_t);
static char *slurp(const char *p)
{
    FILE *f = fopen(p, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long k = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)k + 1);
    if (b && fread(b, 1, (size_t)k, f) != (size_t)k) { free(b); b = NULL; }
    if (b) b[k] = 0;
    fclose(f);
    return b;
}
static int same(const uint8_t *a, size_t an, const char *b) { return (!a && !b) || (a && b && an == strlen(b) + 1 && !memcmp(a, b, an - 1)); }
static void first_diff(const char *what, const uint8_t *a, size_t an, const char *b)
{
    size_t i = 0, bn = b ? strlen(b) : 0;
    while (a && b && i < an - 1 && i < bn && a[i] == (uint8_t)b[i]) i++;
    printf("  %s: first difference at byte %zu of %zu/%zu: translator \"%.100s\" plugin \"%.100s\"\n", what, i, a ? an - 1 : 0, bn,
           a ? (const char *)a + i : "(none)", b ? b + i : "(none)");
}
int main(int argc, char **argv)
{
    if (argc != 3) { fprintf(stderr, "usage: test_mesh_lower TRANSLATOR.dylib @CASES\n"); return 2; }
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    m2_fn f = h ? (m2_fn)dlsym(h, "nvmtl_lower_mesh2") : NULL;
    if (!f) { fprintf(stderr, "no nvmtl_lower_mesh2 in %s\n", argv[1]); return 2; }
    char *list = slurp(argv[2][0] == '@' ? argv[2] + 1 : argv[2]);
    if (!list) { fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }
    unsigned compared = 0, different = 0, refused = 0, declined_text = 0;
    for (char *line = strtok(list, "\n"); line; line = strtok(NULL, "\n")) {
        char *fld[6] = { 0 }; int nf = 0;
        for (char *p = line; nf < 6 && p; nf++) { fld[nf] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
        if (nf < 4) continue;
        char *ll = slurp(fld[0]), *ol = nf >= 6 ? slurp(fld[4]) : NULL;
        if (!ll) { printf("cannot read %s\n", fld[0]); continue; }
        const uint32_t mode = (uint32_t)atoi(fld[2]), cap = (uint32_t)atoi(fld[3]);
        uint8_t *o = NULL, *k = NULL, *v = NULL; size_t on = 0, kn = 0, vn = 0; uint32_t lay[9] = { 0 }; char e[1024] = { 0 };
        const int ar = f(ol, nf >= 6 ? fld[5] : NULL, ll, fld[1], mode, cap, &o, &on, &k, &kn, &v, &vn, lay, e, sizeof e);
        char *mo = NULL, *mk = NULL, *mv = NULL; uint32_t ml[9] = { 0 };
        const int br = nvmtl_mesh_lower_text(ol, nf >= 6 ? fld[5] : NULL, ll, fld[1], mode, cap, &mo, &mk, &mv, ml);
        compared++;
        int ok;
        if (ar != 0) { ok = br == NVMTL_MESH_DECLINE; if (ok) refused++; }
        else if (br != NVMTL_MESH_OK) { ok = 0; declined_text++; }
        else ok = same(k, kn, mk) && same(v, vn, mv) && (mode != 1 || same(o, on, mo)) && !memcmp(lay, ml, sizeof lay);
        if (!ok) {
            different++;
            printf("DIFFERENT %s %s mode %u cap %u: translator %s%s / plugin %s\n", fld[0], fld[1], mode, cap, ar ? "error: " : "text",
                   ar ? e : "", br == NVMTL_MESH_OK ? "text" : "declined");
            if (!ar && br == NVMTL_MESH_OK) {
                if (!same(k, kn, mk)) first_diff("kernel", k, kn, mk);
                if (!same(v, vn, mv)) first_diff("vertex", v, vn, mv);
                if (mode == 1 && !same(o, on, mo)) first_diff("object", o, on, mo);
                if (memcmp(lay, ml, sizeof lay)) printf("  layout differs\n");
            }
        } else if (getenv("SHOW")) printf("SAME %s %s mode %u%s%s\n", fld[0], fld[1], mode, ar ? " (both refuse): " : "", ar ? e : "");
        free(mo); free(mk); free(mv); free(ll); free(ol);
    }
    printf("compared %u, different %u: %u lowered the same, %u refused by both, %u declined where the translator lowers\n", compared,
           different, compared - different - refused, refused, declined_text);
    free(list);
    return different ? 1 : 0;
}
