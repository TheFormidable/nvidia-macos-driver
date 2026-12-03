/* test_no_translator.c - the measure's rules (plugin/nvmtl_no_translator.h, round 29): which values turn the switch on,
   that each function and entry is said once, and that a line is always five tab-separated fields.
   Build and run anywhere (no GPU, no Metal):
     cc -std=c11 -Wall -Wextra -I plugin tools/test_no_translator.c -o /tmp/test_no_translator && /tmp/test_no_translator
   SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include <stdio.h>
#include <string.h>
#include "nvmtl_no_translator.h"

static int fails;
static void arm(const char *what, int ok) { printf("%s  %s\n", ok ? "ok  " : "FAIL", what); if (!ok) fails++; }

static unsigned fields(const char *s)
{
    unsigned n = 1;
    for (; *s; s++) n += *s == '\t';
    return n;
}

static struct nvmtl_ntx_seen seen;   /* 64 KiB: static */

int main(void)
{
    arm("the switch is on for 1", nvmtl_ntx_env_on("1"));
    arm("the switch is off unset", !nvmtl_ntx_env_on(NULL));
    arm("the switch is off for 0 and for an empty value", !nvmtl_ntx_env_on("0") && !nvmtl_ntx_env_on(""));
    arm("a function's entry is said the first time", nvmtl_ntx_first(&seen, NVMTL_NTX_SPIRV, "kernel", "k"));
    arm("and not the second", !nvmtl_ntx_first(&seen, NVMTL_NTX_SPIRV, "kernel", "k"));
    arm("another entry of the same function is said", nvmtl_ntx_first(&seen, NVMTL_NTX_DESCRIPTORS, "kernel", "k"));
    arm("the same name at another stage is another function", nvmtl_ntx_first(&seen, NVMTL_NTX_SPIRV, "vertex", "k"));
    arm("the fields do not run together (a|bc against ab|c)",
        nvmtl_ntx_first(&seen, "a", "", "bc") && nvmtl_ntx_first(&seen, "ab", "", "c"));
    /* past the set's bound every call says its line again: one too many, never one missing */
    struct nvmtl_ntx_seen *full = &seen;
    char name[32];
    unsigned said = 0;
    for (unsigned i = 0; i < NVMTL_NTX_SEEN_MAX; i++) {
        snprintf(name, sizeof name, "f%u", i);
        said += nvmtl_ntx_first(full, NVMTL_NTX_SPIRV, "kernel", name);
    }
    arm("every new function of a full set is said", said == NVMTL_NTX_SEEN_MAX);
    arm("and a repeat once it is full is said again", nvmtl_ntx_first(full, NVMTL_NTX_SPIRV, "kernel", "k"));
    char line[256];
    nvmtl_ntx_line(line, sizeof line, NVMTL_NTX_REFLECT, "fragment", "f", "a\treason\nwith tabs");
    arm("a line is five tab-separated fields whatever the reason holds", fields(line) == 5 && !strchr(line, '\n'));
    arm("a line starts with its marker and the entry", !strncmp(line, "NO-TRANSLATOR\treflection\tfragment\tf\t", 36));
    nvmtl_ntx_line(line, sizeof line, NVMTL_NTX_LOAD, NULL, NULL, NULL);
    arm("missing fields are written as -, ? and a stated absence", !strcmp(line, "NO-TRANSLATOR\tload\t-\t?\tno reason given"));
    nvmtl_ntx_line(line, 12, NVMTL_NTX_SPIRV, "kernel", "k", "why");
    arm("a short buffer is cut and ended", strlen(line) == 11);
    printf("%s: %d failure(s)\n", fails ? "FAIL" : "ok", fails);
    return fails != 0;
}
