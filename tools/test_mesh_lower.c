/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
   test_mesh_lower.c - the plugin's mesh lowering (plugin/nvmtl_mesh_lower.h, round 20) against the translator's
   (nvmtl_lower_mesh2: mesh_lower.rs), byte for byte: the object kernel, the mesh kernel, the vertex function and the
   layout of each case of CASES, or that both refuse it (the port declines what the translator refuses).
   Build and run (no GPU, no Metal):
     cc -std=c11 -Wall -Wextra -I plugin tools/test_mesh_lower.c -o /tmp/test_mesh_lower
     /tmp/test_mesh_lower TRANSLATOR.dylib @CASES
   CASES: lines "mesh.ll<TAB>mesh entry<TAB>mode<TAB>cap[<TAB>object.ll<TAB>object entry][<TAB>fc:I=HEX,...]". Prints the
   differences and "compared N, different 0, ..." at the end; exits 1 on any difference. Round 21: a field "fc:" gives the
   mesh function's constants (index = payload bytes in hex, e.g. fc:0=01,1=00,5=00000040), which decide its gated outputs:
   the translator's nvmtl_lower_mesh3 against nvmtl_mesh_lower_text_fc. */
#include <ctype.h>
#include <dlfcn.h>
#include "nvmtl_mesh_lower.h"

typedef int (*m3_fn)(const char *, const char *, const char *, const char *, uint32_t, uint32_t, const uint32_t *, const uint32_t *,
                     const uint8_t *const *, size_t, uint8_t **, size_t *, uint8_t **, size_t *, uint8_t **, size_t *, uint32_t *, char *,
                     size_t);
/* "fc:I=HEX,..." into the arrays (at most 64 constants of at most 16 bytes); 0 when malformed */
static int parse_fc(const char *f, uint32_t *idx, uint32_t *sz, uint8_t (*bytes)[16], const uint8_t **pay, size_t *n)
{
    *n = 0;
    if (strncmp(f, "fc:", 3)) return 0;
    for (const char *p = f + 3; *p;) {
        char *e;
        const unsigned long i = strtoul(p, &e, 10);
        if (e == p || *e != '=' || *n == 64) return 0;
        p = e + 1;
        uint32_t k = 0;
        while (isxdigit((unsigned char)p[0]) && isxdigit((unsigned char)p[1]) && k < 16) {
            char h[3] = { p[0], p[1], 0 };
            bytes[*n][k++] = (uint8_t)strtoul(h, NULL, 16);
            p += 2;
        }
        if (!k) return 0;
        idx[*n] = (uint32_t)i; sz[*n] = k; pay[*n] = bytes[*n]; (*n)++;
        if (*p == ',') p++;
        else if (*p) return 0;
    }
    return 1;
}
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
    m3_fn f = h ? (m3_fn)dlsym(h, "nvmtl_lower_mesh3") : NULL;
    if (!f) { fprintf(stderr, "no nvmtl_lower_mesh3 in %s\n", argv[1]); return 2; }
    char *list = slurp(argv[2][0] == '@' ? argv[2] + 1 : argv[2]);
    if (!list) { fprintf(stderr, "cannot read %s\n", argv[2]); return 2; }
    unsigned compared = 0, different = 0, refused = 0, declined_text = 0;
    for (char *line = strtok(list, "\n"); line; line = strtok(NULL, "\n")) {
        char *fld[7] = { 0 }; int nf = 0;
        for (char *p = line; nf < 7 && p; nf++) { fld[nf] = p; p = strchr(p, '\t'); if (p) *p++ = 0; }
        if (nf < 4) continue;
        uint32_t fi[64], fs[64]; uint8_t fb[64][16]; const uint8_t *fp[64]; size_t nfc = 0;
        if (!strncmp(fld[nf - 1], "fc:", 3)) {
            if (!parse_fc(fld[nf - 1], fi, fs, fb, fp, &nfc)) { printf("bad constants %s\n", fld[nf - 1]); continue; }
            nf--;
        }
        char *ll = slurp(fld[0]), *ol = nf >= 6 ? slurp(fld[4]) : NULL;
        if (!ll) { printf("cannot read %s\n", fld[0]); continue; }
        const uint32_t mode = (uint32_t)atoi(fld[2]), cap = (uint32_t)atoi(fld[3]);
        uint8_t *o = NULL, *k = NULL, *v = NULL; size_t on = 0, kn = 0, vn = 0; uint32_t lay[9] = { 0 }; char e[1024] = { 0 };
        const int ar = f(ol, nf >= 6 ? fld[5] : NULL, ll, fld[1], mode, cap, fi, fs, fp, nfc, &o, &on, &k, &kn, &v, &vn, lay, e, sizeof e);
        char *mo = NULL, *mk = NULL, *mv = NULL; uint32_t ml[9] = { 0 };
        const int br = nvmtl_mesh_lower_text_fc(ol, nf >= 6 ? fld[5] : NULL, ll, fld[1], mode, cap, fi, fs, fp, nfc, &mo, &mk, &mv, ml);
        compared++;
        int ok;
        if (ar != 0) { ok = br == NVMTL_MESH_DECLINE; if (ok) refused++; }
        else if (br != NVMTL_MESH_OK) { ok = 0; declined_text++; }
        else ok = same(k, kn, mk) && same(v, vn, mv) && (mode != 1 || same(o, on, mo)) && !memcmp(lay, ml, sizeof lay);
        if (!ok) {
            different++;
            printf("DIFFERENT %s %s mode %u cap %u (%zu constants): translator %s%s / plugin %s\n", fld[0], fld[1], mode, cap, nfc,
                   ar ? "error: " : "text", ar ? e : "", br == NVMTL_MESH_OK ? "text" : "declined");
            if (!ar && br == NVMTL_MESH_OK) {
                if (!same(k, kn, mk)) first_diff("kernel", k, kn, mk);
                if (!same(v, vn, mv)) first_diff("vertex", v, vn, mv);
                if (mode == 1 && !same(o, on, mo)) first_diff("object", o, on, mo);
                if (memcmp(lay, ml, sizeof lay)) printf("  layout differs\n");
            }
        } else if (getenv("SHOW")) printf("SAME %s %s mode %u (%zu constants)%s%s\n", fld[0], fld[1], mode, nfc, ar ? " (both refuse): " : "", ar ? e : "");
        free(mo); free(mk); free(mv); free(ll); free(ol);
    }
    printf("compared %u, different %u: %u lowered the same, %u refused by both, %u declined where the translator lowers\n", compared,
           different, compared - different - refused, refused, declined_text);
    free(list);
    return different ? 1 : 0;
}
