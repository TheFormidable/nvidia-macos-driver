/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * linkset.c - round 31: the linked texts of AIR functions the plugin defers to a pipeline's link (they name visible
 * functions or read a visible function table), made as the plugin's nvmtl_link_stage makes them (its own link in C:
 * plugin/nvmtl_link_refs.h, nvmtl_link_tables.h; then the linked modules' optimization hints dropped,
 * nvmtl_link_hints.h), with linked functions of the signature the entry calls written here, in the measure's own words:
 *   dead   returns zero: every argument it is handed is unread
 *   local  keeps a pointer to a local in a local slot (an alloca and a pointer store: the translator's text inliner
 *          runs on the linked text) and returns zero: every argument unread, as dead's (the shape whose reflection
 *          3.0.53 asked the translator for)
 * so a sweep (airsweep, independence.py) can measure the functions a sweep could not link before (its "deferred-link").
 *   linkset OUTDIR @ENTRIES
 * ENTRIES: lines "path<TAB>stage" (the plugin's AIR text). Writes OUTDIR/<n>-<entry>-<variant>.ll and OUTDIR/list.txt
 * (one path per linked text), and one line per link on stdout: "LINKSET<TAB>file<TAB>entry<TAB>variant<TAB>ok|declined|
 * error: why<TAB>hints dropped". "declined": the plugin's C link leaves it to the translator's.
 *   cc -std=c11 -Wall -Wextra -I plugin tools/air-nir/linkset.c -o /tmp/linkset
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvmtl_link_tables.h"
#include "nvmtl_link_hints.h"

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

/* the line of text that holds p */
static char *line_of(const char *text, const char *p)
{
   const char *b = p, *e = strchr(p, '\n');
   while (b > text && b[-1] != '\n') b--;
   if (!e) e = p + strlen(p);
   return strndup(b, (size_t)(e - b));
}

/* the module header a candidate needs: the entry's datalayout and triple lines */
static void header(const char *ll, struct nvtr_buf *o)
{
   nvtr_puts(o, "; ModuleID = 'linkset'\nsource_filename = \"linkset\"\n");
   const char *keys[2] = { "target datalayout", "target triple" };
   for (int k = 0; k < 2; k++) {
      const char *p = strstr(ll, keys[k]);
      if (!p) continue;
      char *l = line_of(ll, p);
      nvtr_puts(o, l); nvtr_puts(o, "\n");
      free(l);
   }
   nvtr_puts(o, "\n");
}

/* the zero of a return type */
static const char *zero_of(const char *ty)
{
   if (!strcmp(ty, "void")) return NULL;
   if (ty[0] == '<' || ty[0] == '{' || ty[0] == '[') return "zeroinitializer";
   if (!strncmp(ty, "ptr", 3)) return "null";
   if (!strcmp(ty, "float") || !strcmp(ty, "double") || !strcmp(ty, "half")) return "0.0";
   return "0";
}

/* split "a, b, c" at the commas outside brackets; each parameter's type is its text up to its first attribute */
static size_t params_of(const char *s, size_t n, char out[16][160])
{
   size_t k = 0, depth = 0, start = 0;
   for (size_t i = 0; i <= n && k < 16; i++) {
      const char c = i < n ? s[i] : ',';
      if (c == '(' || c == '<' || c == '{' || c == '[') depth++;
      else if (c == ')' || c == '>' || c == '}' || c == ']') depth--;
      else if (c == ',' && !depth) {
         size_t a = start, b = i;
         while (a < b && s[a] == ' ') a++;
         while (b > a && s[b - 1] == ' ') b--;
         if (b > a) {
            /* the type alone: "ptr addrspace(1)", "<2 x float>", "i32", ... (attributes and a value name dropped) */
            char t[160]; snprintf(t, sizeof t, "%.*s", (int)(b - a), s + a);
            char *sp = t;
            if (*sp == '<' || *sp == '{' || *sp == '[') {
               int d = 0; do { if (*sp == '<' || *sp == '{' || *sp == '[') d++; else if (*sp == '>' || *sp == '}' || *sp == ']') d--; sp++; } while (*sp && d);
            } else if (!strncmp(sp, "ptr addrspace(", 14)) sp = strchr(sp, ')') + 1;
            else while (*sp && *sp != ' ') sp++;
            *sp = 0;
            snprintf(out[k++], 160, "%s", t);
         }
         start = i + 1;
      }
   }
   return k;
}

/* a candidate module defining name with return type ret and parameters par[np] */
static char *candidate(const char *ll, const char *name, const char *ret, char par[16][160], size_t np, int local)
{
   struct nvtr_buf o = { 0 };
   header(ll, &o);
   nvtr_printf(&o, "define %s @%s(", ret, name);
   int first_ptr = -1;
   for (size_t i = 0; i < np; i++) {
      nvtr_printf(&o, "%s%s %%p%zu", i ? ", " : "", par[i], i);
      if (first_ptr < 0 && !strncmp(par[i], "ptr addrspace(1)", 16)) first_ptr = (int)i;
   }
   nvtr_puts(&o, ") {\n");
   (void)first_ptr;
   if (local)   /* a local pointer kept in a local slot: "alloca " and "store ptr" in the text, no argument read */
      nvtr_puts(&o, "  %cell = alloca i32, align 4\n  %slot = alloca ptr, align 8\n  store ptr %cell, ptr %slot, align 8\n");
   const char *z = zero_of(ret);
   if (z) nvtr_printf(&o, "  ret %s %s\n}\n", ret, z);
   else nvtr_puts(&o, "  ret void\n}\n");
   return o.p;
}

static int write_text(const char *path, const char *text)
{
   FILE *f = fopen(path, "wb");
   if (!f) return 0;
   fputs(text, f);
   fclose(f);
   return 1;
}

int main(int argc, char **argv)
{
   if (argc != 3 || argv[2][0] != '@') { fprintf(stderr, "usage: linkset OUTDIR @ENTRIES\n"); return 2; }
   FILE *lst = fopen(argv[2] + 1, "r");
   char listp[1200]; snprintf(listp, sizeof listp, "%s/list.txt", argv[1]);
   FILE *out = fopen(listp, "w");
   if (!lst || !out) { fprintf(stderr, "linkset: cannot open the lists\n"); return 2; }
   char line[2048]; unsigned n = 0, ok = 0, declined = 0, errors = 0;
   while (fgets(line, sizeof line, lst)) {
      line[strcspn(line, "\r\n")] = 0;
      char *tab = strchr(line, '\t');
      if (!line[0] || !tab) continue;
      *tab = 0;
      const char *stage = tab + 1;
      char *ll = slurp(line);
      if (!ll) { printf("LINKSET\t%s\t-\t-\terror: unreadable\t-\n", line); errors++; continue; }
      char *entry = nvlt_entry_name(ll, stage);
      const int table = strstr(ll, "@air.get_function_pointer_visible_function_table(") != NULL;
      /* the signature: a reference's stub declaration, or a table's call through its pointer */
      struct nvlr_list syms = { 0 }; char e[1024] = "";
      (void)nvmtl_link_vrefs(ll, &syms, e, sizeof e);
      char ret[160] = "", par[16][160]; size_t np = 0;
      const char *sym = syms.n ? syms.v[0] : NULL;
      if (sym) {
         char want[400]; snprintf(want, sizeof want, "@%s.MTL_VISIBLE_FN_REF(", sym);
         const char *d = strstr(ll, want);
         while (d && strncmp(line_of(ll, d), "declare ", 8)) d = strstr(d + 1, want);
         if (d) {
            char *l = line_of(ll, d);
            const char *r0 = l + 8, *at = strstr(l, want);
            snprintf(ret, sizeof ret, "%.*s", (int)(at - r0 - 1), r0);
            const char *pa = at + strlen(want), *pe = strrchr(l, ')');
            np = params_of(pa, (size_t)(pe - pa), par);
            free(l);
         }
      } else if (table) {
         /* "call [flags] <ret> %N(<args>)": the first call through a local value */
         for (const char *c = strstr(ll, "call "); c && !ret[0]; c = strstr(c + 5, "call ")) {
            char *l = line_of(ll, c);
            const char *pc = strstr(l, "call ") + 5, *v = strstr(pc, " %");
            const char *open = v ? strchr(v, '(') : NULL;
            if (v && open && !strchr(pc, '@') ) {
               /* the return type: the last word(s) before " %N(" past the call's flags */
               const char *rt = v;
               if (rt > pc && (rt[-1] == '>' || rt[-1] == '}' || rt[-1] == ']')) {   /* a vector or an aggregate */
                  int d = 0;
                  do { rt--; if (*rt == '>' || *rt == '}' || *rt == ']') d++; else if (*rt == '<' || *rt == '{' || *rt == '[') d--; } while (rt > pc && d);
               } else
                  while (rt > pc && rt[-1] != ' ') rt--;
               const char *vend = strchr(open, '\0');
               const char *close = vend; int d = 0;
               for (const char *q = open; *q; q++) { if (*q == '(') d++; else if (*q == ')' && !--d) { close = q; break; } }
               snprintf(ret, sizeof ret, "%.*s", (int)(v - rt), rt);
               np = params_of(open + 1, (size_t)(close - open - 1), par);
            }
            free(l);
         }
      }
      if (!entry || !ret[0]) {
         printf("LINKSET\t%s\t%s\t-\terror: no signature found (%s)\t-\n", line, entry ? entry : "-", sym ? "reference" : table ? "table" : "none");
         errors++; free(ll); nvlr_free(&syms); free(entry); continue;
      }
      for (int local = 0; local < 2; local++) {
         const char *variant = local ? "local" : "dead";
         char *mod[2] = { NULL, NULL }, *text = NULL; int rc;
         if (sym) {
            mod[0] = candidate(ll, sym, ret, par, np, local);
            const char *syms1[1] = { sym }; const char *mods1[1] = { mod[0] };
            rc = nvmtl_link_refs_text(ll, stage, syms1, mods1, 1, &text, e, sizeof e);
            rc = rc == NVMTL_LINK_REFS_OK ? 0 : rc == NVMTL_LINK_REFS_INLINE ? 2 : 1;
         } else {
            /* a table of two functions of the call's signature */
            mod[0] = candidate(ll, "linkset_t0", ret, par, np, local);
            mod[1] = candidate(ll, "linkset_t1", ret, par, np, 0);
            const char *cs[2] = { "linkset_t0", "linkset_t1" }, *cm[2] = { mod[0], mod[1] };
            rc = nvmtl_link_tables_text(ll, stage, NULL, NULL, 0, cs, cm, 2, &text) == NVMTL_LINK_TABLES_OK ? 0 : 2;
            if (rc) snprintf(e, sizeof e, "the C link declines this table");
         }
         char path[1400];
         snprintf(path, sizeof path, "%s/%u-%s-%s.ll", argv[1], n, entry, variant);
         unsigned dropped = 0;
         if (!rc && text) {
            char *clean = NULL; size_t cn = 0;
            if (nvmtl_link_hints_dropped(text, strlen(text), &clean, &cn, &dropped) > 0) { free(text); text = clean; }
            if (write_text(path, text)) { fprintf(out, "%s\n", path); ok++; }
            printf("LINKSET\t%s\t%s\t%s\tok\t%u\n", path, entry, variant, dropped);
         } else if (rc == 2) {
            declined++;
            printf("LINKSET\t%s\t%s\t%s\tdeclined: %s\t-\n", line, entry, variant, e[0] ? e : "the C link leaves it to the translator");
         } else {
            errors++;
            printf("LINKSET\t%s\t%s\t%s\terror: %s\t-\n", line, entry, variant, e);
         }
         free(text); free(mod[0]); free(mod[1]);
      }
      n++;
      free(ll); free(entry); nvlr_free(&syms);
   }
   fclose(lst); fclose(out);
   printf("linkset: %u entries, %u linked texts, %u declined, %u errors\n", n, ok, declined, errors);
   return errors ? 1 : 0;
}
