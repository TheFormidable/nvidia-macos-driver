/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
   test_link_refs.c - the plugin's visible-function link (plugin/nvmtl_link_refs.h, round 20) against the translator's
   (nvmtl_visible_refs and nvmtl_link_visible: linked_functions.rs specialize_visible_function_references), byte for
   byte: the symbols each module references, and the linked text, or the error message, of each module linked with
   dependency modules that define its symbols (all of them, the first half, none, and a module that defines none of
   them). A dependency is a module of DEPS with its first definition renamed to the symbol (so the appends meet the
   named types, local globals and constexpr samplers real modules carry).
   Build and run (no GPU, no Metal):
     cc -std=c11 -Wall -Wextra -I plugin tools/test_link_refs.c -o /tmp/test_link_refs
     /tmp/test_link_refs TRANSLATOR.dylib @ENTRIES @DEPS
   ENTRIES: lines "path<TAB>stage"; DEPS: module paths. Prints the differences and "compared N, different 0, ..." at the
   end; exits 1 on any difference. A link the plugin leaves to the translator's inliner (NVMTL_LINK_REFS_INLINE) is
   counted, not compared. */
#include <dlfcn.h>
#include "nvmtl_link_refs.h"

typedef int (*vrefs_fn)(const char *, uint8_t **, size_t *, char *, size_t);
typedef int (*link_fn)(const char *, const char *, const char *const *, const char *const *, size_t, uint8_t **, size_t *,
                       char *, size_t);
static vrefs_fn xv;
static link_fn xk;
static unsigned compared, different, texts, errors, inlined, inline_unchanged, sym_lists;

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

/* serde_json's string escape */
static void json_str(struct nvtr_buf *b, const char *s)
{
    nvtr_puts(b, "\"");
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"') nvtr_puts(b, "\\\"");
        else if (*p == '\\') nvtr_puts(b, "\\\\");
        else if (*p == '\n') nvtr_puts(b, "\\n");
        else if (*p == '\r') nvtr_puts(b, "\\r");
        else if (*p == '\t') nvtr_puts(b, "\\t");
        else if (*p == '\b') nvtr_puts(b, "\\b");
        else if (*p == '\f') nvtr_puts(b, "\\f");
        else if (*p < 0x20) nvtr_printf(b, "\\u%04x", *p);
        else nvtr_put(b, (const char *)p, 1);
    }
    nvtr_puts(b, "\"");
}

/* a dependency: the module with its first defined function renamed to the symbol */
static char *dependency(const char *module, const char *sym)
{
    const char *d = strstr(module, "\ndefine ");
    if (!d) return NULL;
    const char *at = strchr(d + 1, '@'), *paren = at ? strchr(at, '(') : NULL;
    if (!at || !paren || memchr(at, '\n', (size_t)(paren - at))) return NULL;
    char old[2048];
    if ((size_t)(paren - at) + 1 >= sizeof old) return NULL;
    memcpy(old, at, (size_t)(paren - at)); old[paren - at] = 0;
    struct nvtr_buf m = { 0 };
    char *g = nvlr_llvm_global(nvlr_cs(sym), &m);
    free(m.p);
    if (!g) return NULL;
    char *r = nvlr_replace_token(module, old, g, 1);
    free(g);
    return r;
}

static const char *what_global;
static void link_once(const char *what, const char *ll, const char *stage, const char *const *syms, const char *const *mods, size_t n)
{
    uint8_t *a = NULL; size_t an = 0; char ae[4096] = { 0 };
    what_global = what;
    const int ar = xk(ll, stage, syms, mods, n, &a, &an, ae, sizeof ae);
    char *b = NULL; char be[4096] = { 0 };
    const int br = nvmtl_link_refs_text(ll, stage, syms, mods, n, &b, be, sizeof be);
    if (br == NVMTL_LINK_REFS_INLINE) {
        inlined++;
        /* what the inliner changed: the text without it against the translator's */
        nvlr_skip_inline_check = 1;
        char *c = NULL; char ce[256];
        if (!ar && nvmtl_link_refs_text(ll, stage, syms, mods, n, &c, ce, sizeof ce) == NVMTL_LINK_REFS_OK && c &&
            an == strlen(c) + 1 && !memcmp(a, c, an - 1))
            inline_unchanged++;
        else if (getenv("SHOW_INLINE")) printf("INLINED %s\n", what_global);
        free(c);
        nvlr_skip_inline_check = 0;
        return;
    }
    compared++;
    int same = (ar != 0) == (br != 0);
    if (same && !ar) same = an == strlen(b) + 1 && !memcmp(a, b, an - 1);
    if (same && ar) same = !strcmp(ae, be);
    if (!same) {
        different++;
        printf("DIFFERENT %s (%zu symbols): translator %s%s / plugin %s%s\n", what, n, ar ? "error: " : "text", ar ? ae : "",
               br ? "error: " : "text", br ? be : "");
        if (!ar && !br) {
            size_t i = 0; while (i < an && a[i] == (uint8_t)b[i]) i++;
            printf("  first difference at byte %zu of %zu/%zu: translator \"%.80s\" plugin \"%.80s\"\n", i, an - 1, strlen(b),
                   (const char *)a + i, b + i);
        }
    } else if (ar) errors++; else texts++;
    free(b);
}

static char **readlist(const char *arg, size_t *n)
{
    char *t = slurp(arg[0] == '@' ? arg + 1 : arg);
    if (!t) { fprintf(stderr, "cannot read %s\n", arg); exit(2); }
    size_t cap = 64; char **v = malloc(cap * sizeof *v); *n = 0;
    for (char *l = strtok(t, "\n"); l; l = strtok(NULL, "\n")) {
        if (*n == cap) v = realloc(v, (cap *= 2) * sizeof *v);
        v[(*n)++] = strdup(l);
    }
    free(t);
    return v;
}

int main(int argc, char **argv)
{
    if (argc != 4) { fprintf(stderr, "usage: test_link_refs TRANSLATOR.dylib @ENTRIES @DEPS\n"); return 2; }
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!h) { fprintf(stderr, "%s\n", dlerror()); return 2; }
    xv = (vrefs_fn)dlsym(h, "nvmtl_visible_refs");
    xk = (link_fn)dlsym(h, "nvmtl_link_visible");
    if (!xv || !xk) { fprintf(stderr, "no nvmtl_visible_refs / nvmtl_link_visible\n"); return 2; }
    size_t ne, nd;
    char **entries = readlist(argv[2], &ne), **deps = readlist(argv[3], &nd);
    char **dtext = calloc(nd, sizeof *dtext);
    for (size_t i = 0; i < nd; i++) dtext[i] = slurp(deps[i]);
    size_t di = 0;
    for (size_t e = 0; e < ne; e++) {
        char *tab = strchr(entries[e], '\t');
        const char *stage = tab ? tab + 1 : "kernel";
        if (tab) *tab = 0;
        char *ll = slurp(entries[e]);
        if (!ll) continue;
        /* the symbols */
        uint8_t *js = NULL; size_t jn = 0; char je[2048] = { 0 };
        const int jr = xv(ll, &js, &jn, je, sizeof je);
        struct nvlr_list syms = { 0 }; char me[2048] = { 0 };
        const int mr = nvmtl_link_vrefs(ll, &syms, me, sizeof me);
        struct nvtr_buf mine = { 0 };
        nvtr_puts(&mine, "[");
        for (size_t i = 0; i < syms.n; i++) { if (i) nvtr_puts(&mine, ","); json_str(&mine, syms.v[i]); }
        nvtr_puts(&mine, "]");
        compared++; sym_lists++;
        if ((jr != 0) != (mr != 0) || (!jr && (jn != mine.n || memcmp(js, mine.p, jn))) || (jr && strcmp(je, me))) {
            different++;
            printf("DIFFERENT symbols of %s: translator %.*s%s / plugin %s%s\n", entries[e], jr ? 0 : (int)jn, (const char *)js, je,
                   mine.p, me);
        }
        free(mine.p);
        /* the links: every symbol, the first half, none, and a module that defines none of them */
        for (unsigned variant = 0; variant < 4 && !mr; variant++) {
            const size_t n = variant == 0 ? syms.n : variant == 1 ? syms.n / 2 : variant == 2 ? 0 : 1;
            if (variant == 1 && n == syms.n) continue;
            const char **sv = calloc(n ? n : 1, sizeof *sv), **mv = calloc(n ? n : 1, sizeof *mv);
            char **own = calloc(n ? n : 1, sizeof *own);
            size_t k = 0;
            for (size_t i = 0; i < n && nd; i++) {
                const char *sym = variant == 3 ? "nvmtl_test_symbol_nobody_defines" : syms.v[i];
                char *m = NULL;
                for (size_t tries = 0; !m && tries < nd; tries++, di++)
                    if (dtext[di % nd]) m = dependency(dtext[di % nd], variant == 3 ? "nvmtl_test_other_symbol" : sym);
                if (!m) continue;
                sv[k] = sym; mv[k] = m; own[k] = m; k++;
            }
            char what[4200];
            snprintf(what, sizeof what, "%s variant %u", entries[e], variant);
            link_once(what, ll, stage, sv, mv, k);
            for (size_t i = 0; i < k; i++) free(own[i]);
            free(sv); free(mv); free(own);
        }
        nvlr_free(&syms);
        free(ll);
    }
    printf("compared %u (%u symbol lists), different %u: %u linked texts, %u errors the same; %u left to the translator's "
           "inliner (%u of them the text without it)\n", compared, sym_lists, different, texts, errors, inlined, inline_unchanged);
    return different ? 1 : 0;
}
