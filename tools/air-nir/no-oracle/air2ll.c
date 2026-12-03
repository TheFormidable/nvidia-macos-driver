/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * air2ll LLVM.dylib IN.air OUT.ll (round 26): an AIR file (the bitcode `xcrun metal -c` writes) as text IR, printed by
 * the LLVM library named (the plugin's air-runtime), in the form the plugin's AIR cache keeps and the translator reads
 * (nvmtl_translate takes text). For the synthetic tests of tools/air-nir/no-oracle, which ask the translator whether
 * it makes a module of a function at all (whether there is an oracle).
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct o *Ctx, *Mod, *Buf;
int
main(int argc, char **argv)
{
   if (argc != 4) {
      fprintf(stderr, "usage: air2ll LLVM.dylib IN.air OUT.ll\n");
      return 2;
   }
   void *l = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
   Ctx (*ctx)(void) = l ? (Ctx (*)(void))dlsym(l, "LLVMContextCreate") : NULL;
   int (*from_file)(const char *, Buf *, char **) = l ? (int (*)(const char *, Buf *, char **))dlsym(l, "LLVMCreateMemoryBufferWithContentsOfFile") : NULL;
   int (*parse)(Ctx, Buf, Mod *) = l ? (int (*)(Ctx, Buf, Mod *))dlsym(l, "LLVMParseBitcodeInContext2") : NULL;
   int (*print)(Mod, const char *, char **) = l ? (int (*)(Mod, const char *, char **))dlsym(l, "LLVMPrintModuleToFile") : NULL;
   if (!ctx || !from_file || !parse || !print) {
      fprintf(stderr, "air2ll: %s: %s\n", argv[1], dlerror());
      return 2;
   }
   Buf b;
   Mod m;
   char *e = NULL;
   if (from_file(argv[2], &b, &e) || parse(ctx(), b, &m)) {
      fprintf(stderr, "air2ll: %s does not read as bitcode%s%s\n", argv[2], e ? ": " : "", e ? e : "");
      return 1;
   }
   if (print(m, argv[3], &e)) {
      fprintf(stderr, "air2ll: %s not written: %s\n", argv[3], e ? e : "?");
      return 1;
   }
   return 0;
}
