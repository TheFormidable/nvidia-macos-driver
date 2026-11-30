/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
   test_link_tables.c - the plugin's link of a function that reads a visible function table (plugin/nvmtl_link_tables.h,
   round 20) against the translator's (nvmtl_link_runtime: lib.rs specialize_runtime_table_module), byte for byte: each
   module of ENTRIES linked with table candidates from its candidate list (every candidate, the first one, the first
   half, the list reversed, none), without direct references. A candidate is a module and the first function it
   defines.
   Build and run (no GPU, no Metal):
     cc -std=c11 -Wall -Wextra -I plugin tools/test_link_tables.c -o /tmp/test_link_tables
     /tmp/test_link_tables TRANSLATOR.dylib @ENTRIES
   ENTRIES: lines "path<TAB>stage<TAB>candidate-list-file" (the list: one module path per line). Prints the differences
   and "compared N, different 0, ..." at the end; exits 1 on any difference. A link the plugin declines
   (NVMTL_LINK_TABLES_DECLINE: the translator then links it) is counted with what the translator gave, not compared. */
#include <dlfcn.h>
#include "nvmtl_link_tables.h"

typedef int (*rt_fn)(const char *, const char *, const char *const *, const char *const *, size_t, const char *const *,
                     const char *const *, size_t, uint8_t **, size_t *, char *, size_t);
static rt_fn xr;
static unsigned compared, different, declined, declined_ok, declined_err;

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
static char **readlist(const char *path, size_t *n)
{
    char *t = slurp(path[0] == '@' ? path + 1 : path);
    if (!t) { fprintf(stderr, "cannot read %s\n", path); exit(2); }
    size_t cap = 64; char **v = malloc(cap * sizeof *v); *n = 0;
    for (char *l = strtok(t, "\n"); l; l = strtok(NULL, "\n")) {
        if (*n == cap) v = realloc(v, (cap *= 2) * sizeof *v);
        v[(*n)++] = strdup(l);
    }
    free(t);
    return v;
}
/* the first defined function's name (unquoted), or NULL */
static char *first_define(const char *m)
{
    const char *d = strncmp(m, "define ", 7) ? strstr(m, "\ndefine ") : m - 1;
    if (!d) return NULL;
    const char *at = strchr(d + 1, '@'), *paren = at ? strchr(at, '(') : NULL;
    if (!at || !paren || at[1] == '"' || memchr(at, '\n', (size_t)(paren - at))) return NULL;
    char *s = malloc((size_t)(paren - at));
    memcpy(s, at + 1, (size_t)(paren - at - 1)); s[paren - at - 1] = 0;
    return s;
}

static void link_once(const char *what, const char *ll, const char *stage, const char *const *cs, const char *const *cm, size_t n)
{
    uint8_t *a = NULL; size_t an = 0; char ae[4096] = { 0 };
    const int ar = xr(ll, stage, NULL, NULL, 0, cs, cm, n, &a, &an, ae, sizeof ae);
    char *b = NULL;
    const int br = nvmtl_link_tables_text(ll, stage, NULL, NULL, 0, cs, cm, n, &b);
    if (br == NVMTL_LINK_TABLES_DECLINE) {
        declined++;
        if (ar) declined_err++; else declined_ok++;
        if (getenv("SHOW_DECLINE")) printf("DECLINED %s (translator: %s%s)\n", what, ar ? "error: " : "text", ar ? ae : "");
        return;
    }
    compared++;
    const int same = !ar && an == strlen(b) + 1 && !memcmp(a, b, an - 1);
    if (!same) {
        different++;
        printf("DIFFERENT %s (%zu candidates): translator %s%s / plugin text\n", what, n, ar ? "error: " : "text", ar ? ae : "");
        if (!ar) {
            size_t i = 0; while (i < an && a[i] == (uint8_t)b[i]) i++;
            printf("  first difference at byte %zu of %zu/%zu: translator \"%.120s\" plugin \"%.120s\"\n", i, an - 1, strlen(b),
                   (const char *)a + i, b + i);
        }
        if (getenv("DUMP_DIFF")) {
            FILE *f = fopen("/tmp/tlt.translator.ll", "w"); if (f && !ar) { fwrite(a, 1, an - 1, f); } if (f) fclose(f);
            f = fopen("/tmp/tlt.plugin.ll", "w"); if (f) { fputs(b, f); fclose(f); }
        }
    }
    free(b);
}

int main(int argc, char **argv)
{
    (void)nvmtl_link_vrefs; (void)nvmtl_link_refs_text;   /* nvmtl_link_refs.h's, which this tool does not call */
    if (argc != 3) { fprintf(stderr, "usage: test_link_tables TRANSLATOR.dylib @ENTRIES\n"); return 2; }
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    xr = (rt_fn)dlsym(h, "nvmtl_link_runtime");
    if (!xr) { fprintf(stderr, "no nvmtl_link_runtime\n"); return 2; }
    size_t ne;
    char **entries = readlist(argv[2], &ne);
    for (size_t e = 0; e < ne; e++) {
        char *t1 = strchr(entries[e], '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
        if (!t1 || !t2) continue;
        *t1 = 0; *t2 = 0;
        const char *stage = t1 + 1, *clist = t2 + 1;
        char *ll = slurp(entries[e]);
        if (!ll) continue;
        size_t nc = 0;
        char **cpaths = readlist(clist, &nc);
        const char **cs = calloc(nc ? nc : 1, sizeof *cs), **cm = calloc(nc ? nc : 1, sizeof *cm);
        size_t k = 0;
        for (size_t i = 0; i < nc; i++) {
            char *m = slurp(cpaths[i]);
            char *s = m ? first_define(m) : NULL;
            if (!s) { free(m); continue; }
            cs[k] = s; cm[k] = m; k++;
        }
        for (unsigned variant = 0; variant < 5; variant++) {
            const size_t n = variant == 0 ? k : variant == 1 ? (k ? 1 : 0) : variant == 2 ? k / 2 : variant == 3 ? k : 0;
            if ((variant == 1 && k < 2) || (variant == 2 && (k / 2 == k || k / 2 == 1)) || (variant == 3 && k < 2)) continue;
            const char **vs = calloc(n ? n : 1, sizeof *vs), **vm = calloc(n ? n : 1, sizeof *vm);
            for (size_t i = 0; i < n; i++) { const size_t j = variant == 3 ? k - 1 - i : i; vs[i] = cs[j]; vm[i] = cm[j]; }
            char what[4300];
            snprintf(what, sizeof what, "%s variant %u", entries[e], variant);
            link_once(what, ll, stage, vs, vm, n);
            free(vs); free(vm);
        }
        for (size_t i = 0; i < k; i++) { free((char *)cs[i]); free((char *)cm[i]); }
        free(cs); free(cm);
        for (size_t i = 0; i < nc; i++) free(cpaths[i]);
        free(cpaths); free(ll);
    }
    printf("compared %u, different %u; declined %u (the translator linked %u of them, refused %u)\n", compared, different,
           declined, declined_ok, declined_err);
    return different ? 1 : 0;
}
