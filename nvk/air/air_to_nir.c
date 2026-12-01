/*
 * NullMoth NVIDIA driver for macOS
 * SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 *
 * Metal AIR to NIR, for compute kernels and (since version 4 of the request) vertex and fragment functions, without
 * SPIR-V.
 *
 * AIR is LLVM bitcode with Apple's conventions: kernel arguments described by !air.kernel metadata (a vertex or fragment
 * function's by !air.vertex or !air.fragment, with its outputs), builtins named
 * air.<function>.<type>, address spaces 0 thread, 1 device, 2 constant, 3 threadgroup. This file reads it with LLVM's C
 * API (from the LLVM library the plugin already ships, opened at run time, so the driver links no LLVM) and builds NIR
 * with nir_builder, in the driver's own copy of the compiler, for the plugin to hand to vkCreateComputePipelines (or
 * vkCreateGraphicsPipelines) through VkPipelineShaderStageNirCreateInfoMESA. The interface, and the descriptor and push-constant contract the result
 * reads, are in nvmtl_air_nir_abi.h.
 *
 * The design follows the one Stela (an AIR-to-NIR compiler for NVK, GPL) showed works: walk LLVM's CFG into
 * unstructured NIR and let nir_lower_goto_ifs structure it, phis through local variables that nir_lower_vars_to_ssa
 * folds back, pointers as plain addresses. None of Stela's code is used.
 *
 * Memory model:
 *   device and constant pointers   64-bit GPU addresses: a buffer argument's from the address table, then
 *                                  load_global/store_global/global_atomic
 *   constant tables (globals)      offsets into the shader's constant data, load_constant
 *   threadgroup pointers           32-bit offsets into shared memory: static globals first, then the
 *                                  [[threadgroup(n)]] arguments at the lengths the request gives
 *   thread pointers                32-bit offsets into scratch memory, one fixed slot per alloca LLVM left
 *
 * Anything outside what this translates is refused with a message, never guessed: the caller keeps using the
 * SPIR-V translator for it.
 */
/*
 * Where it lives: src/compiler/air in Mesa's tree, beside the other frontends to NIR, and built into the Vulkan
 * runtime (src/vulkan/runtime), which a Vulkan driver links whole, so the driver's library carries the exports below
 * with no line of its own. It reaches the driver only through Mesa's common runtime: the device's shader ops give the
 * NIR options and the buffer address formats the driver's own SPIR-V road uses (get_nir_options, get_spirv_options),
 * and the device gives the robustness it was created with. No driver header is included.
 */
#include "vk_device.h"
#include "vk_physical_device.h"
#include "vk_shader.h"

#include "nir.h"
#include "nir_builder.h"
#include "nir_builtin_builder.h"
#include "nir_serialize.h"
#include "util/blob.h"
#include "util/half_float.h"
#include "util/hash_table.h"
#include "util/set.h"
#include "util/ralloc.h"
#include "util/simple_mtx.h"
#include "util/u_dynarray.h"
#include "vk_pipeline.h"

#include "nvmtl_air_nir_abi.h"

#include <dlfcn.h>
#include <math.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif
#ifndef M_LOG2E
#define M_LOG2E 1.4426950408889634074
#endif
#ifndef M_LN2
#define M_LN2 0.69314718055994530942
#endif

/* ---------------------------------------------------------------------------------------------------------------- */
/* LLVM's C API, found at run time                                                                                    */

typedef struct air_llvm_context *LLVMContextRef;
typedef struct air_llvm_module *LLVMModuleRef;
typedef struct air_llvm_value *LLVMValueRef;
typedef struct air_llvm_type *LLVMTypeRef;
typedef struct air_llvm_block *LLVMBasicBlockRef;
typedef struct air_llvm_buffer *LLVMMemoryBufferRef;
typedef struct air_llvm_target_data *LLVMTargetDataRef;
typedef struct air_llvm_error *LLVMErrorRef;
typedef struct air_llvm_pass_options *LLVMPassBuilderOptionsRef;
typedef struct air_llvm_diagnostic *LLVMDiagnosticInfoRef;
typedef struct air_llvm_attribute *LLVMAttributeRef;
typedef struct air_llvm_use *LLVMUseRef;
typedef void (*LLVMDiagnosticHandler)(LLVMDiagnosticInfoRef, void *);

/* llvm-c/Core.h: LLVMOpcode and LLVMTypeKind keep their values across LLVM releases */
enum {
   OP_RET = 1, OP_BR = 2, OP_SWITCH = 3, OP_UNREACHABLE = 7, OP_ADD = 8, OP_FADD = 9, OP_SUB = 10, OP_FSUB = 11,
   OP_MUL = 12, OP_FMUL = 13, OP_UDIV = 14, OP_SDIV = 15, OP_FDIV = 16, OP_UREM = 17, OP_SREM = 18, OP_FREM = 19,
   OP_SHL = 20, OP_LSHR = 21, OP_ASHR = 22, OP_AND = 23, OP_OR = 24, OP_XOR = 25, OP_ALLOCA = 26, OP_LOAD = 27,
   OP_STORE = 28, OP_GEP = 29, OP_TRUNC = 30, OP_ZEXT = 31, OP_SEXT = 32, OP_FPTOUI = 33, OP_FPTOSI = 34,
   OP_UITOFP = 35, OP_SITOFP = 36, OP_FPTRUNC = 37, OP_FPEXT = 38, OP_PTRTOINT = 39, OP_INTTOPTR = 40,
   OP_BITCAST = 41, OP_ICMP = 42, OP_FCMP = 43, OP_PHI = 44, OP_CALL = 45, OP_SELECT = 46, OP_EXTRACTELEMENT = 50,
   OP_INSERTELEMENT = 51, OP_SHUFFLEVECTOR = 52, OP_EXTRACTVALUE = 53, OP_INSERTVALUE = 54, OP_ADDRSPACECAST = 60,
   OP_FNEG = 66, OP_FREEZE = 68,
};
enum {
   TY_VOID = 0, TY_HALF = 1, TY_FLOAT = 2, TY_DOUBLE = 3, TY_INTEGER = 8, TY_STRUCT = 10, TY_ARRAY = 11,
   TY_POINTER = 12, TY_VECTOR = 13,
};
enum { ICMP_EQ = 32, ICMP_NE, ICMP_UGT, ICMP_UGE, ICMP_ULT, ICMP_ULE, ICMP_SGT, ICMP_SGE, ICMP_SLT, ICMP_SLE };
enum {
   FCMP_FALSE, FCMP_OEQ, FCMP_OGT, FCMP_OGE, FCMP_OLT, FCMP_OLE, FCMP_ONE, FCMP_ORD, FCMP_UNO, FCMP_UEQ, FCMP_UGT,
   FCMP_UGE, FCMP_ULT, FCMP_ULE, FCMP_UNE, FCMP_TRUE,
};

#define AIR_LLVM_FUNCTIONS(X)                                                                                   \
   X(LLVMContextRef, LLVMContextCreate, (void))                                                                  \
   X(void, LLVMContextDispose, (LLVMContextRef))                                                                 \
   X(void, LLVMContextSetDiagnosticHandler, (LLVMContextRef, LLVMDiagnosticHandler, void *))                     \
   X(char *, LLVMGetDiagInfoDescription, (LLVMDiagnosticInfoRef))                                                \
   X(int, LLVMGetDiagInfoSeverity, (LLVMDiagnosticInfoRef))                                                      \
   X(void, LLVMDisposeMessage, (char *))                                                                         \
   X(LLVMMemoryBufferRef, LLVMCreateMemoryBufferWithMemoryRangeCopy, (const char *, size_t, const char *))       \
   X(void, LLVMDisposeMemoryBuffer, (LLVMMemoryBufferRef))                                                       \
   X(int, LLVMParseBitcodeInContext2, (LLVMContextRef, LLVMMemoryBufferRef, LLVMModuleRef *))                    \
   X(int, LLVMParseIRInContext, (LLVMContextRef, LLVMMemoryBufferRef, LLVMModuleRef *, char **))                 \
   X(void, LLVMDisposeModule, (LLVMModuleRef))                                                                   \
   X(LLVMErrorRef, LLVMRunPasses, (LLVMModuleRef, const char *, void *, LLVMPassBuilderOptionsRef))              \
   X(LLVMPassBuilderOptionsRef, LLVMCreatePassBuilderOptions, (void))                                            \
   X(void, LLVMDisposePassBuilderOptions, (LLVMPassBuilderOptionsRef))                                           \
   X(char *, LLVMGetErrorMessage, (LLVMErrorRef))                                                                \
   X(void, LLVMDisposeErrorMessage, (char *))                                                                    \
   X(unsigned, LLVMGetNamedMetadataNumOperands, (LLVMModuleRef, const char *))                                   \
   X(void, LLVMGetNamedMetadataOperands, (LLVMModuleRef, const char *, LLVMValueRef *))                          \
   X(unsigned, LLVMGetMDNodeNumOperands, (LLVMValueRef))                                                         \
   X(void, LLVMGetMDNodeOperands, (LLVMValueRef, LLVMValueRef *))                                                \
   X(const char *, LLVMGetMDString, (LLVMValueRef, unsigned *))                                                  \
   X(LLVMTargetDataRef, LLVMGetModuleDataLayout, (LLVMModuleRef))                                                \
   X(unsigned long long, LLVMABISizeOfType, (LLVMTargetDataRef, LLVMTypeRef))                                    \
   X(unsigned long long, LLVMStoreSizeOfType, (LLVMTargetDataRef, LLVMTypeRef))                                  \
   X(unsigned, LLVMABIAlignmentOfType, (LLVMTargetDataRef, LLVMTypeRef))                                         \
   X(unsigned long long, LLVMOffsetOfElement, (LLVMTargetDataRef, LLVMTypeRef, unsigned))                        \
   X(unsigned, LLVMCountParams, (LLVMValueRef))                                                                  \
   X(LLVMValueRef, LLVMGetParam, (LLVMValueRef, unsigned))                                                       \
   X(LLVMBasicBlockRef, LLVMGetEntryBasicBlock, (LLVMValueRef))                                                  \
   X(LLVMValueRef, LLVMGetFirstInstruction, (LLVMBasicBlockRef))                                                 \
   X(LLVMValueRef, LLVMGetNextInstruction, (LLVMValueRef))                                                       \
   X(LLVMValueRef, LLVMGetBasicBlockTerminator, (LLVMBasicBlockRef))                                             \
   X(int, LLVMGetInstructionOpcode, (LLVMValueRef))                                                              \
   X(int, LLVMGetNumOperands, (LLVMValueRef))                                                                    \
   X(LLVMValueRef, LLVMGetOperand, (LLVMValueRef, unsigned))                                                     \
   X(LLVMTypeRef, LLVMTypeOf, (LLVMValueRef))                                                                    \
   X(int, LLVMGetTypeKind, (LLVMTypeRef))                                                                        \
   X(unsigned, LLVMGetIntTypeWidth, (LLVMTypeRef))                                                               \
   X(unsigned, LLVMGetVectorSize, (LLVMTypeRef))                                                                 \
   X(LLVMTypeRef, LLVMGetElementType, (LLVMTypeRef))                                                             \
   X(unsigned, LLVMCountStructElementTypes, (LLVMTypeRef))                                                       \
   X(LLVMTypeRef, LLVMStructGetTypeAtIndex, (LLVMTypeRef, unsigned))                                             \
   X(unsigned, LLVMGetPointerAddressSpace, (LLVMTypeRef))                                                        \
   X(LLVMValueRef, LLVMIsAConstantInt, (LLVMValueRef))                                                           \
   X(LLVMValueRef, LLVMIsAConstantFP, (LLVMValueRef))                                                            \
   X(LLVMValueRef, LLVMIsAConstantExpr, (LLVMValueRef))                                                          \
   X(LLVMValueRef, LLVMIsAConstantAggregateZero, (LLVMValueRef))                                                 \
   X(LLVMValueRef, LLVMIsAConstantDataSequential, (LLVMValueRef))                                                \
   X(LLVMValueRef, LLVMIsAConstantVector, (LLVMValueRef))                                                        \
   X(LLVMValueRef, LLVMIsAConstantDataVector, (LLVMValueRef))                                                    \
   X(LLVMValueRef, LLVMIsAInstruction, (LLVMValueRef))                                                           \
   X(LLVMValueRef, LLVMIsAArgument, (LLVMValueRef))                                                              \
   X(char *, LLVMPrintValueToString, (LLVMValueRef))                                                             \
   X(int, LLVMGetICmpSameSign, (LLVMValueRef))                                                                   \
   X(int, LLVMCanValueUseFastMathFlags, (LLVMValueRef))                                                          \
   X(unsigned, LLVMGetFastMathFlags, (LLVMValueRef))                                                             \
   X(LLVMValueRef, LLVMIsAConstantArray, (LLVMValueRef))                                                         \
   X(LLVMValueRef, LLVMIsAConstantStruct, (LLVMValueRef))                                                        \
   X(LLVMValueRef, LLVMIsAConstantPointerNull, (LLVMValueRef))                                                   \
   X(LLVMValueRef, LLVMIsAUndefValue, (LLVMValueRef))                                                            \
   X(LLVMValueRef, LLVMIsAGlobalVariable, (LLVMValueRef))                                                        \
   X(LLVMValueRef, LLVMIsAFunction, (LLVMValueRef))                                                              \
   X(LLVMValueRef, LLVMIsAMDString, (LLVMValueRef))                                                              \
   X(LLVMValueRef, LLVMIsAMDNode, (LLVMValueRef))                                                                \
   X(unsigned long long, LLVMConstIntGetZExtValue, (LLVMValueRef))                                               \
   X(long long, LLVMConstIntGetSExtValue, (LLVMValueRef))                                                        \
   X(double, LLVMConstRealGetDouble, (LLVMValueRef, int *))                                                      \
   X(LLVMValueRef, LLVMGetAggregateElement, (LLVMValueRef, unsigned))                                            \
   X(int, LLVMGetConstOpcode, (LLVMValueRef))                                                                    \
   X(LLVMValueRef, LLVMGetInitializer, (LLVMValueRef))                                                           \
   X(LLVMTypeRef, LLVMGlobalGetValueType, (LLVMValueRef))                                                        \
   X(LLVMTypeRef, LLVMGetReturnType, (LLVMTypeRef))                                                              \
   X(unsigned, LLVMGetAlignment, (LLVMValueRef))                                                                 \
   X(int, LLVMIsDeclaration, (LLVMValueRef))                                                                     \
   X(const char *, LLVMGetValueName2, (LLVMValueRef, size_t *))                                                  \
   X(const char *, LLVMGetBasicBlockName, (LLVMBasicBlockRef))                                                   \
   X(LLVMValueRef, LLVMGetBasicBlockParent, (LLVMBasicBlockRef))                                                 \
   X(int, LLVMGetICmpPredicate, (LLVMValueRef))                                                                  \
   X(int, LLVMGetFCmpPredicate, (LLVMValueRef))                                                                  \
   X(LLVMValueRef, LLVMGetCalledValue, (LLVMValueRef))                                                           \
   X(unsigned, LLVMGetNumArgOperands, (LLVMValueRef))                                                            \
   X(unsigned, LLVMCountIncoming, (LLVMValueRef))                                                                \
   X(LLVMValueRef, LLVMGetIncomingValue, (LLVMValueRef, unsigned))                                               \
   X(LLVMBasicBlockRef, LLVMGetIncomingBlock, (LLVMValueRef, unsigned))                                          \
   X(unsigned, LLVMGetNumSuccessors, (LLVMValueRef))                                                             \
   X(LLVMBasicBlockRef, LLVMGetSuccessor, (LLVMValueRef, unsigned))                                              \
   X(int, LLVMIsConditional, (LLVMValueRef))                                                                     \
   X(LLVMValueRef, LLVMGetCondition, (LLVMValueRef))                                                             \
   X(LLVMTypeRef, LLVMGetGEPSourceElementType, (LLVMValueRef))                                                   \
   X(unsigned, LLVMGetNumMaskElements, (LLVMValueRef))                                                           \
   X(int, LLVMGetMaskValue, (LLVMValueRef, unsigned))                                                            \
   X(LLVMTypeRef, LLVMGetAllocatedType, (LLVMValueRef))                                                          \
   X(LLVMValueRef, LLVMGetFirstFunction, (LLVMModuleRef))                                                        \
   X(LLVMValueRef, LLVMGetNextFunction, (LLVMValueRef))                                                          \
   X(unsigned, LLVMGetEnumAttributeKindForName, (const char *, size_t))                                          \
   X(LLVMAttributeRef, LLVMGetEnumAttributeAtIndex, (LLVMValueRef, unsigned, unsigned))                          \
   X(LLVMAttributeRef, LLVMCreateEnumAttribute, (LLVMContextRef, unsigned, uint64_t))                            \
   X(void, LLVMAddAttributeAtIndex, (LLVMValueRef, unsigned, LLVMAttributeRef))                                  \
   X(void, LLVMRemoveEnumAttributeAtIndex, (LLVMValueRef, unsigned, unsigned))                                   \
   X(uint64_t, LLVMGetArrayLength2, (LLVMTypeRef))                                                               \
   X(unsigned, LLVMGetNumIndices, (LLVMValueRef))                                                                \
   X(const unsigned *, LLVMGetIndices, (LLVMValueRef))                                                           \
   X(int, LLVMIsGlobalConstant, (LLVMValueRef))                                                                  \
   X(int, LLVMIsExternallyInitialized, (LLVMValueRef))                                                           \
   X(LLVMValueRef, LLVMGetFirstGlobal, (LLVMModuleRef))                                                          \
   X(LLVMValueRef, LLVMGetNextGlobal, (LLVMValueRef))                                                            \
   X(const char *, LLVMGetSection, (LLVMValueRef))                                                               \
   X(void, LLVMSetInitializer, (LLVMValueRef, LLVMValueRef))                                                     \
   X(void, LLVMSetGlobalConstant, (LLVMValueRef, int))                                                           \
   X(void, LLVMSetExternallyInitialized, (LLVMValueRef, int))                                                    \
   X(LLVMValueRef, LLVMConstInt, (LLVMTypeRef, unsigned long long, int))                                         \
   X(LLVMValueRef, LLVMConstReal, (LLVMTypeRef, double))                                                         \
   X(LLVMValueRef, LLVMConstNull, (LLVMTypeRef))                                                                 \
   X(LLVMValueRef, LLVMConstVector, (LLVMValueRef *, unsigned))                                                  \
   X(LLVMValueRef, LLVMConstArray2, (LLVMTypeRef, LLVMValueRef *, uint64_t))                                     \
   X(LLVMValueRef, LLVMConstNamedStruct, (LLVMTypeRef, LLVMValueRef *, unsigned))                                \
   X(LLVMValueRef, LLVMConstStructInContext, (LLVMContextRef, LLVMValueRef *, unsigned, int))                    \
   X(int, LLVMIsPackedStruct, (LLVMTypeRef))                                                                     \
   X(const char *, LLVMGetStructName, (LLVMTypeRef))                                                             \
   X(LLVMTypeRef, LLVMInt1TypeInContext, (LLVMContextRef))                                                       \
   X(LLVMValueRef, LLVMGetNamedFunction, (LLVMModuleRef, const char *))                                          \
   X(LLVMUseRef, LLVMGetFirstUse, (LLVMValueRef))                                                                \
   X(LLVMUseRef, LLVMGetNextUse, (LLVMUseRef))                                                                   \
   X(LLVMValueRef, LLVMGetUser, (LLVMUseRef))                                                                    \
   X(void, LLVMReplaceAllUsesWith, (LLVMValueRef, LLVMValueRef))                                                 \
   X(void, LLVMInstructionEraseFromParent, (LLVMValueRef))                                                       \
   X(LLVMBasicBlockRef, LLVMGetInstructionParent, (LLVMValueRef))                                                \
   X(LLVMBasicBlockRef, LLVMGetFirstBasicBlock, (LLVMValueRef))                                                  \
   X(LLVMBasicBlockRef, LLVMGetNextBasicBlock, (LLVMBasicBlockRef))                                              \
   X(char *, LLVMPrintModuleToString, (LLVMModuleRef))

static struct {
#define X(ret, name, args) ret(*name) args;
   AIR_LLVM_FUNCTIONS(X)
#undef X
   void *handle;
   char path[1024];
   char missing[96];
} L;
static simple_mtx_t air_llvm_lock = SIMPLE_MTX_INITIALIZER;

/* Opens the library once per process; a second request naming another library is refused rather than mixing two
 * LLVMs' objects. */
static bool
air_llvm_open(const char *path, char *why, size_t whylen)
{
   simple_mtx_lock(&air_llvm_lock);
   bool ok = false;
   if (L.handle) {
      ok = !strcmp(L.path, path);
      if (!ok)
         snprintf(why, whylen, "LLVM is already open from %s, not %s", L.path, path);
      goto out;
   }
   void *h = dlopen(path, RTLD_NOW | RTLD_LOCAL);
   if (!h) {
      snprintf(why, whylen, "cannot open %s: %s", path, dlerror());
      goto out;
   }
#define X(ret, name, args)                                                                                      \
   L.name = (ret(*) args)dlsym(h, #name);                                                                       \
   if (!L.name) {                                                                                               \
      snprintf(why, whylen, "%s has no %s", path, #name);                                                       \
      dlclose(h);                                                                                               \
      goto out;                                                                                                 \
   }
   AIR_LLVM_FUNCTIONS(X)
#undef X
   L.handle = h;
   snprintf(L.path, sizeof L.path, "%s", path);
   ok = true;
out:
   simple_mtx_unlock(&air_llvm_lock);
   return ok;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Translation state                                                                                                  */

enum air_kind {
   AIR_VALUE,     /* not a pointer */
   AIR_GLOBAL,    /* 64-bit GPU address */
   AIR_CONSTANT,  /* 32-bit offset into the shader's constant data */
   AIR_SHARED,    /* 32-bit offset into threadgroup memory */
   AIR_SCRATCH,   /* 32-bit offset into thread memory */
   AIR_AGGREGATE, /* a structure or array held as a value: its elements, no def */
   AIR_TEXTURE,   /* a [[texture(n)]] argument: res is its struct air_texture, no def */
   AIR_SAMPLER,   /* a sampler: res is its struct air_sampler, no def */
   AIR_TEXARRAY,  /* a pointer into an array<texture, N> argument: res is its struct air_texarray, def the element */
   AIR_SSBO,      /* 32-bit byte offset into a [[buffer(n)]] read through its storage-buffer descriptor (desc) */
   AIR_TEXCHOICE, /* round 12: a texture handle chosen at run time (a select or a phi of texture arguments and null
                   * placeholders): res is its struct air_texchoice, def the chosen arm's index (32 bits) */
};

/* The arms of a run-time choice of texture handles, as the translator lowers one (query_select.rs, selected_load.rs):
 * every call made on each arm, the results chosen by the arm's index */
#define AIR_CHOICE_ARMS 4
struct air_texchoice {
   unsigned n;
   struct air_texture *arm[AIR_CHOICE_ARMS];
};

struct air_val {
   nir_def *def;
   uint8_t kind;
   uint32_t align;    /* known alignment of a pointer, in bytes */
   unsigned num_elems;
   struct air_val **elems;   /* AIR_AGGREGATE */
   void *res;                /* AIR_TEXTURE, AIR_SAMPLER, AIR_TEXARRAY; a handle loaded from memory: its texture or
                              * sampler once a call reads it (struct air_texture or air_sampler) */
   /* A device or constant pointer the translator reads through a device address (one loaded from memory, made from an
    * integer, or chosen by a phi or select): the pointer as it was loaded, made or chosen. A load through it, or through
    * a pointer derived from it, reads 0 when it is 0 (the translator's null_bda_load_helper); a store or an atomic is not
    * guarded (nor is the translator's). NULL for a pointer an argument gives. */
   nir_def *nbase;
   /* A pointer loaded from memory: the 32 bits at the same address, loaded beside it and unguarded, as the translator
    * loads a texture or sampler handle in an argument buffer (its low word, the heap slot) */
   nir_def *hword;
   /* A device or constant pointer at an offset known here into an argument's buffer (an argument buffer bound
    * directly): the parameter + 1 and the offset; 0 for any other. A value loaded from such a place: from_param and
    * from_off say where (an embedded binding of the translator's is found by them). */
   uint16_t ab_param, from_param;
   uint32_t ab_off, from_off;
   /* AIR_SSBO: the buffer's index + 1, and whether the translator declares it NonWritable (air.read) */
   uint8_t desc;
   bool desc_ro;
   /* AIR_SSBO (round 11): the byte offset as the translator's raw form computes it, in 64 bits (each GEP index
    * sign-extended, times its stride, plus the constant offset: native RawBufferOffset), and whether a term of it is an
    * index wider than 32 bits (has_wide_term: such a store is guarded against offsets past 4 GiB). off64 NULL: a pointer
    * whose offset this does not follow (a phi), which a guarded store through it refuses. */
   nir_def *off64;
   bool wide;
};

#define AIR_MAX_ELEMS 256    /* of one structure or array held as a value */
#define AIR_MAX_DEPTH 8      /* aggregates nested in a phi */

struct air_block {
   LLVMBasicBlockRef llvm;
   nir_block *nir;
   nir_intrinsic_instr *end;   /* a nop before the jump: phi stores go after it */
   struct list_head link;
};

struct air_phi {
   LLVMValueRef phi;
   nir_variable *var;
   uint8_t kind;
   uint8_t desc;                   /* AIR_SSBO: the descriptor buffer's index + 1 */
   uint8_t depth;                  /* an element of an aggregate phi: the indices down to it */
   uint16_t path[AIR_MAX_DEPTH];
   struct air_texchoice *choice;   /* AIR_TEXCHOICE (round 12): the textures its incoming values name */
};

/* Argument buffers (version 7, NVMTL_AIR_NIR_ARGBUF): what the translator's meta::embedded finds in the arguments'
 * air.struct_type_info (detect_embedded_textures, _samplers, _arguments), for the embedded bindings, the reflection
 * and argument_buffer_fields. */
struct air_ab_tex {
   uint32_t param, buffer_index, field_offset, field_ordinal, argument_index, syn;
   const char *type_name;        /* its air.arg_type_name (texture_shape_from_name) */
   bool have_len;                /* array_length: the name's array<..., N>, or a C array's member count */
   uint32_t len;
   bool writable;                /* storage_format is Some: bound at 480 + syn */
   nir_variable *var;            /* its per-draw binding (a written field, not an array), made at its first use */
};
struct air_ab_samp {
   uint32_t param, buffer_index, field_offset, field_ordinal, argument_index, syn;
   bool per_draw;                /* a sample reads it at its embedded binding (air_handle_sampler) */
};
struct air_ab_field {
   uint32_t param, buffer_index, field_offset, field_ordinal, argument_index;
   bool is_buffer, have_space, have_size;
   uint32_t space, size;
   const char *access;           /* declared_buffer_access, a buffer's */
};
/* a variable of the bindless heap: binding, shape */
struct air_heap_var {
   unsigned binding;
   enum glsl_sampler_dim dim;
   bool array, shadow;
   enum glsl_base_type base;
   nir_variable *var;
};

struct air_tx;
struct air_k18;
/* round 20: a kernel's explicit imageblock (see air_ib_before_passes) */
struct air_ib {
   bool explicit_ib;            /* an explicit imageblock argument */
   bool shared;                 /* imageblock_shared_cells */
   bool dims_known;
   uint32_t dims[2];            /* !apv.imageblock_dimensions */
   int64_t scale;               /* infer_imageblock_cell_scale (-1: None) */
   int64_t sxy[2];              /* infer_imageblock_lane_scales (-1: None) */
   bool scale_static, sxy_static;   /* ... read a static-initializer global's value (meta's statics, not ported here) */
   LLVMValueRef tptg;           /* the [[threads_per_threadgroup]] parameter */
   bool cell_float;             /* the cell (imageblock_data_pointee): float, or an integer */
   unsigned cell_bits, cell_lanes;
   uint32_t cell_bytes;         /* imageblock_cell_allocation_size */
   const char *why;             /* what this frontend does not port of the kernel's imageblock */
   /* the translation: the cells, placed at the first air.imageblock_data */
   bool placed;
   uint32_t base, capacity;     /* the shared (or thread) offset of cell 0; the shared array's cells */
   LLVMValueRef entry;
   struct set *cells;           /* the air.imageblock_data calls (their results are cell pointers) */
};
/* round 18: a use of an air.is_function_constant_defined call air_fc_specialize replaced with its value */
struct air_k18_def {
   LLVMValueRef user;
   unsigned op;
   bool given;          /* the request gives the constant: the translator's text has `icmp eq i32 0, 0` there */
   LLVMValueRef fn;
   unsigned ord;        /* the call's place among its function's instructions */
};

struct air_tr {
   void *mem;
   jmp_buf fail;
   char *message;
   size_t message_len;
   int status;

   const struct nvmtl_air_nir_request *req;
   LLVMModuleRef module;
   LLVMTargetDataRef layout;
   LLVMValueRef function;

   nir_shader *nir;
   nir_function_impl *impl;
   nir_builder b;     /* the instruction being translated */
   bool math_fast;    /* the air.* math call being translated is a fast_ one (air_float_function) */
   nir_builder top;   /* the start of the shader: arguments, builtins, constants */

   struct hash_table *values;   /* LLVMValueRef -> struct air_val */
   struct hash_table *blocks;   /* LLVMBasicBlockRef -> struct air_block */
   struct hash_table *globals;  /* LLVMValueRef -> struct air_val (the global's address) */
   struct util_dynarray phis;   /* struct air_phi */
   struct util_dynarray constant_data;

   nir_variable *push;
   nir_def *push_word[12];
   nir_def *table;              /* the address table's descriptor */
   nir_variable_mode table_mode;
   nir_address_format table_format;
   const struct glsl_type *table_type;
   /* the buffers the translator keeps as storage-buffer descriptors (NVMTL_AIR_NIR_DESCRIPTORS): given, read, wanted */
   uint32_t desc_buffers, desc_mask, desc_wanted;
   bool desc_given;
   /* how the translator's module reads and writes each of them (version 8, request descriptor_elem_bits) */
   bool desc_forms;
   uint8_t desc_bits[32];
   uint32_t desc_guarded;
   struct set *dd_sources;      /* parameters that count as read from memory (air_data_dependent) */
   uint32_t pre_wanted;         /* the buffers air_dd_before_passes asks about */
   uint32_t pre_sure;           /* round 12: of those, the ones the translator's wrapper is sure to keep, as 32-bit words
                                 * its module only reads (air_dd_before_passes, NVMTL_AIR_NIR_KEPT_SELF) */
   uint32_t pre_sure_not;       /* ... and the ones it is sure not to keep */
   uint32_t pre_part1;          /* round 16: of those, the ones part 1 of the port decides (air_k16_part1) */
   uint32_t pre_part2;          /* ... and part 2 (air_k16_cfg's class) */
   uint32_t pre_part3;          /* ... and part 3 (a do-while loop of more than one block in it) */
   uint32_t pre_part4;          /* ... and part 4 (loops in loops, selections in loops, shared merges) */
   const char *k16_why;         /* ... or why the port did not decide them */
   struct set *k23_null;        /* round 23, piece 3: the image calls on a disabled texture (a zero result, no data) */
   const char *k18_why;         /* round 18: why air_k18_build gave no view */
   const char *k18_arg;         /* ... the first argument the port does not cover */
   struct util_dynarray *k18_defs; /* ... the uses of the air.is_function_constant_defined calls (struct air_k18_def) */
   struct set *k18_defs_fn;     /* ... the functions where a given constant's call was */
   struct air_k18 *k18;         /* round 18: the module as the translator folds its function constants (air_k18_view) */
   struct k16_graph *k16_graph; /* round 17: the entry's CFG as the planner reads it (air_k16_graph) */
   struct hash_table *k16_blocks; /* ... every planned function's source blocks -> struct k16_blk */
   uint32_t pre_part5;          /* ... and part 5 (switches, splits, loops inside selections) */
   uint32_t pre_kept5;          /* ... and the constant buffers part 5 decides kept */
   uint32_t pre_part6;          /* ... and the ones decided with a helper with branches (part 6) */
   uint32_t pre_part7;          /* round 21: ... and with a helper past the plan's budget (air_k21_build) */
   uint32_t pre_kept22;         /* round 22: ... and the ones part 1 decides kept (air_k22_kept) */
   const char *k21_why;         /* ... why a helper is none of those */
   bool kept_self;              /* the kept buffers are this frontend's own answer (NVMTL_AIR_NIR_RES_KEPT_SELF) */
   bool reflect_kept;           /* round 14: refused only for want of the kept buffers, reflected all the same
                                 * (NVMTL_AIR_NIR_REFLECT_ONLY): no pipeline may be made of the result */
   uint32_t desc_ro_mask;       /* the descriptor buffers the translator declares NonWritable */
   bool pre_done;
   nir_address_format ssbo_format;
   nir_def *ssbo_desc[NVMTL_AIR_NIR_MAX_BUFFERS];

   uint32_t shared_size, scratch_size, buffer_mask, instructions;
   uint32_t global_align;       /* the largest alignment a device or constant buffer access promises */
   uint32_t texture_mask[4], storage_mask[4], texbuf_mask[4], stexbuf_mask[4], sampler_mask;
   uint32_t sampler_args;       /* sampler slots [[sampler(n)]] arguments declare, used or not */
   struct util_dynarray statics; /* struct air_sampler *: the constexpr samplers, in their slot order */
   nir_def *num_workgroups;
   nir_shader *out;
   char llvm_error[160];

   /* a vertex or fragment function (since version 4) */
   unsigned stage;              /* NVMTL_AIR_NIR_STAGE_* */
   unsigned set;                /* the descriptor set of its resources: 0, NVMTL_AIR_NIR_FRAGMENT_SET for a fragment */
   LLVMValueRef outputs_node;   /* the entry's outputs: the members of what it returns */
   struct air_output *outputs;
   unsigned num_outputs;
   uint32_t vertex_inputs, varyings, color_outputs, fragment_flags;
   uint32_t color_inputs;       /* [[color(n)]] inputs declared (since version 6, NVMTL_AIR_NIR_COLOR_INPUTS) */
   bool heap_textures;          /* an array<texture, N> element is read through the bindless heap (version 6) */
   /* null textures (version 9, NVMTL_AIR_NIR_NULL_TEXTURES): the texture bindings the translator's module declares
    * before it lowers them (texture_buffer and texture-array arguments: null_occ, by texture index), and its
    * placeholders, one per shape in the order the calls come (default_null_image_of) */
   uint32_t null_occ[4];
   struct air_texture *nulls[8];
   unsigned nnulls;
   bool nulls_placed;
   /* argument buffers (version 7, NVMTL_AIR_NIR_ARGBUF) */
   struct util_dynarray ab_texs, ab_samps, ab_fields;   /* struct air_ab_tex, air_ab_samp, air_ab_field */
   bool ab_texcalls;            /* the module names an image intrinsic (meta::embedded::body_uses_texture_intrinsic) */
   bool ab_samplers_per_draw;   /* every sampler a call reads from memory is an embedded sampler field: bound per draw */
   struct util_dynarray heap_vars;   /* struct air_heap_var */
   uint8_t vertex_input_kind[32];
   unsigned next_varying;       /* the translator's own Locations: the next one in order */
   nir_variable *sysval[8];     /* the system values read, one variable each */
   /* a post-tessellation vertex function (since version 8, NVMTL_AIR_NIR_TESS): a tessellation evaluation shader whose
    * inputs are those of the translator's TessellationEvaluation module as the plugin patches it (nvmtl_tess_patch_tese) */
   bool tess;
   unsigned tess_domain, tess_cps;      /* 1 triangle, 2 quad (MTLPatchType); the control points */
   LLVMValueRef tess_cp_fn;             /* the control-point accessor the AIR calls with an index */
   unsigned tess_cp_fields;
   nir_variable *tess_cp_var[NVMTL_AIR_NIR_TESS_INPUTS];
   uint32_t tess_cp_loc[NVMTL_AIR_NIR_TESS_INPUTS];
   const char *tess_cp_type[NVMTL_AIR_NIR_TESS_INPUTS];
   uint32_t tess_inst_loc;              /* [[instance_id]]: after every patch input and control-point field named */
   struct { uint32_t location, patch, kind, components, array_length; } tess_in[NVMTL_AIR_NIR_TESS_INPUTS];
   unsigned tess_nin;
   nir_variable *tess_pid;              /* [[patch_id]]: a per-patch input after every other */
   uint32_t tess_pid_loc;

   /* the reflection (since version 5, NVMTL_AIR_NIR_REFLECT) */
   uint8_t *rf_param;           /* the entry's parameters before the passes: AIR_RF_* */
   unsigned rf_params;
   bool rf_rewrite;             /* the translator's specialization rewrites function-constant gates (values given) */
   bool rf_computed_gate;       /* a gate's value came from a global the static initializer computes ... */
   bool rf_init_inexact;        /* ... where the translator's straight-line text evaluation of it may differ (it takes
                                 * is_function_constant_defined as false, and every block in text order) */
   char *rf_json;
   const char *rf_why;
   struct air_tx *tx;           /* round 13: the translator's reflection-time evaluation of the static initializers */
   uint32_t a8_targets;         /* round 13: the A8Unorm colour attachments (NVMTL_AIR_NIR_A8_TARGETS) */
   /* round 13: a kernel's stage-input layout (NVMTL_AIR_NIR_STAGE_IN), as the translator's wrapper parses it */
   bool si_given, si_bad;
   bool si_zero;                /* a [[stage_in]] member read as 0 for the reflection only (NVMTL_AIR_NIR_REFLECT_ONLY) */
   bool sample_positions;       /* round 19: air.get_sample_position reads the draw's sample positions (push range 96) */
   bool ib_zero;                /* round 19: a tile function's implicit imageblock, read as 0 and written nowhere, for the
                                 * reflection only (NVMTL_AIR_NIR_REFLECT_ONLY) */
   nir_variable *vpidx_var;     /* round 13: a fragment's [[viewport_array_index]] input */
   uint32_t gl_extent;          /* round 13: the GL uniform buffer's bytes read through binding 641 (NVMTL_AIR_NIR_GL_UNIFORM) */
   unsigned si_na, si_nl;
   struct { uint32_t attribute, buffer, offset, format; } si_attr[16];
   struct { uint32_t buffer, stride, step, rate; } si_layout[31];
   bool tx_ok;
   bool tx_run;                 /* round 18: air_tx_run read the text (with or without the request's constants) */
   struct air_ib *ib;           /* round 20: a kernel's explicit imageblock as the translator stages it (air_ib_before_passes) */
};

/* One member of a vertex or fragment function's return value: where it goes. */
struct air_output {
   bool dropped;                   /* it exists only under a function constant that is false: nothing is written */
   bool stencil;                   /* round 13: [[stencil]], emulated (NVMTL_AIR_NIR_STENCIL_EMU): no variable */
   bool a8;                        /* round 13: a float4 output to an A8Unorm attachment: its alpha in all four lanes */
   nir_variable *var;
   unsigned array;                 /* clip distances: the length of the compact array, else 0 */
   enum glsl_base_type base;       /* of the variable's components (32-bit) */
   unsigned components;
};

static void
air_llvm_diagnostic(LLVMDiagnosticInfoRef info, void *data)
{
   struct air_tr *t = data;
   if (L.LLVMGetDiagInfoSeverity(info) != 0 /* LLVMDSError */ || t->llvm_error[0])
      return;
   char *d = L.LLVMGetDiagInfoDescription(info);
   if (d) {
      snprintf(t->llvm_error, sizeof t->llvm_error, "%s", d);
      L.LLVMDisposeMessage(d);
   }
}

static void PRINTFLIKE(3, 4) NORETURN
air_refuse(struct air_tr *t, int status, const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(t->message, t->message_len, fmt, ap);
   va_end(ap);
   t->status = status;
   longjmp(t->fail, 1);
}
#define unsupported(t, ...) air_refuse(t, NVMTL_AIR_NIR_UNSUPPORTED, __VA_ARGS__)

_Static_assert(offsetof(struct nvmtl_air_nir_request, fc_count) == NVMTL_AIR_NIR_REQUEST_V1_SIZE,
               "version 1 of the request ends at fc_count");
_Static_assert(offsetof(struct nvmtl_air_nir_request, varying_count) == NVMTL_AIR_NIR_REQUEST_V3_SIZE,
               "version 3 of the request ends at varying_count");
_Static_assert(offsetof(struct nvmtl_air_nir_result, stage) == NVMTL_AIR_NIR_RESULT_V3_SIZE,
               "version 3 of the result ends at stage");
_Static_assert(offsetof(struct nvmtl_air_nir_request, sampler_state_count) == NVMTL_AIR_NIR_REQUEST_V4_SIZE,
               "version 4 of the request ends at sampler_state_count");
_Static_assert(offsetof(struct nvmtl_air_nir_result, reflection) == NVMTL_AIR_NIR_RESULT_V4_SIZE,
               "version 4 of the result ends at reflection");
_Static_assert(offsetof(struct nvmtl_air_nir_result, color_inputs) == NVMTL_AIR_NIR_RESULT_V5_SIZE,
               "version 5 of the result ends at color_inputs");
_Static_assert(offsetof(struct nvmtl_air_nir_request, descriptor_buffers) == NVMTL_AIR_NIR_REQUEST_V5_SIZE,
               "the version-6 request ends where descriptor_buffers starts");
_Static_assert(offsetof(struct nvmtl_air_nir_result, descriptor_mask) == NVMTL_AIR_NIR_RESULT_V6_SIZE,
               "version 6 of the result ends at descriptor_mask");
_Static_assert(offsetof(struct nvmtl_air_nir_request, tess_spacing) == NVMTL_AIR_NIR_REQUEST_V7_SIZE,
               "the version-7 request ends where tess_spacing starts");
_Static_assert(offsetof(struct nvmtl_air_nir_result, tess_domain) == NVMTL_AIR_NIR_RESULT_V7_SIZE,
               "version 7 of the result ends at tess_domain");
_Static_assert(offsetof(struct nvmtl_air_nir_result, texture_mask) == NVMTL_AIR_NIR_RESULT_V1_SIZE,
               "version 1 of the result ends at its message");
_Static_assert(offsetof(struct nvmtl_air_nir_result, global_align) == NVMTL_AIR_NIR_RESULT_V2_SIZE,
               "version 2 of the result ends at its constexpr samplers");

static const char *
air_name(LLVMValueRef v, size_t *len)
{
   size_t n = 0;
   const char *s = L.LLVMGetValueName2(v, &n);
   if (len)
      *len = n;
   return s ? s : "";
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Types                                                                                                              */

struct air_type {
   unsigned bits;          /* of one component in NIR; 1 for a bool */
   unsigned width;         /* of the LLVM integer: an i24 is 24 bits held zero-extended in 32 */
   unsigned components;
   bool mat8;              /* round 20: a <64 x T> simdgroup_matrix_8x8, held as its lane's two elements (air_mat8_call) */
   bool is_float;
   bool is_pointer;
   unsigned address_space;
};

static struct air_type
air_type_of(struct air_tr *t, LLVMTypeRef ty)
{
   struct air_type r = { .components = 1 };
   if (L.LLVMGetTypeKind(ty) == TY_VECTOR) {
      r.components = L.LLVMGetVectorSize(ty);
      ty = L.LLVMGetElementType(ty);
      if (r.components == 64 && (L.LLVMGetTypeKind(ty) == TY_HALF || L.LLVMGetTypeKind(ty) == TY_FLOAT)) {
         r.components = 2;   /* round 20: a simdgroup_matrix_8x8, its lane's two elements (air_mat8_call) */
         r.mat8 = true;
      }
      if (r.components < 1 || (r.components > 4 && r.components != 8 && r.components != 16))
         unsupported(t, "a vector of %u components", r.components);
   }
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_INTEGER:
      /* SROA leaves odd widths (i24, i48) where it splits byte copies */
      r.width = L.LLVMGetIntTypeWidth(ty);
      if (r.width == 1)
         r.bits = 1;
      else if (r.width <= 64)
         r.bits = MAX2(8, util_next_power_of_two(r.width));
      else
         unsupported(t, "an i%u value", r.width);
      break;
   case TY_HALF: r.bits = 16; r.is_float = true; break;
   case TY_FLOAT: r.bits = 32; r.is_float = true; break;
   case TY_POINTER:
      r.is_pointer = true;
      r.address_space = L.LLVMGetPointerAddressSpace(ty);
      r.bits = (r.address_space == 1 || r.address_space == 2) ? 64 : 32;
      /* round 20: address space 4, a cell of an explicit imageblock (air_ib_data: a threadgroup or thread offset) */
      if (r.address_space > 4 || (r.address_space == 4 && !t->ib))
         unsupported(t, "a pointer in address space %u", r.address_space);
      break;
   case TY_DOUBLE: unsupported(t, "a double");
   default: unsupported(t, "a value of LLVM type kind %d", L.LLVMGetTypeKind(ty));
   }
   if (r.is_pointer && r.components != 1)
      unsupported(t, "a vector of pointers");
   if (!r.width)
      r.width = r.bits;
   return r;
}

static enum air_kind
air_kind_of_space(unsigned space)
{
   switch (space) {
   case 1: case 2: return AIR_GLOBAL;
   case 3: return AIR_SHARED;
   default: return AIR_SCRATCH;
   }
}

static const struct glsl_type *
air_glsl_type(const struct air_type *ty)
{
   enum glsl_base_type base;
   switch (ty->bits) {
   case 1: base = GLSL_TYPE_BOOL; break;
   case 8: base = GLSL_TYPE_UINT8; break;
   case 16: base = GLSL_TYPE_UINT16; break;
   case 64: base = GLSL_TYPE_UINT64; break;
   default: base = GLSL_TYPE_UINT; break;
   }
   return glsl_vector_type(base, ty->components);
}

static uint64_t
air_size(struct air_tr *t, LLVMTypeRef ty)
{
   return L.LLVMABISizeOfType(t->layout, ty);
}

/* An odd-width integer is kept zero-extended: clear what an operation carried above its width... */
static nir_def *
air_canon(nir_builder *b, nir_def *v, unsigned width)
{
   return width < v->bit_size && v->bit_size > 1 ? nir_iand_imm(b, v, BITFIELD64_MASK(width)) : v;
}

/* ...and sign-extend it within its container where the sign matters. */
static nir_def *
air_signed(nir_builder *b, nir_def *v, unsigned width)
{
   if (width >= v->bit_size || v->bit_size == 1)
      return v;
   unsigned shift = v->bit_size - width;
   return nir_ishr_imm(b, nir_ishl_imm(b, v, shift), shift);
}

static unsigned
air_width_of(struct air_tr *t, LLVMValueRef v)
{
   return air_type_of(t, L.LLVMTypeOf(v)).width;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Values                                                                                                             */

static struct air_val *air_get(struct air_tr *t, LLVMValueRef v);

static struct air_val *
air_make(struct air_tr *t, nir_def *def, enum air_kind kind, uint32_t align)
{
   struct air_val *r = rzalloc(t->mem, struct air_val);
   r->def = def;
   r->kind = kind;
   r->align = align ? align : 1;
   return r;
}

static struct air_val *
air_set_val(struct air_tr *t, LLVMValueRef v, struct air_val *r)
{
   _mesa_hash_table_insert(t->values, v, r);
   return r;
}

static struct air_val *
air_set(struct air_tr *t, LLVMValueRef v, nir_def *def, enum air_kind kind, uint32_t align)
{
   return air_set_val(t, v, air_make(t, def, kind, align));
}

/* A pointer derived from base by a GEP adding off (NULL: a cast) inherits its null guard, and the place in an argument's
 * buffer it is at while the offset stays known. */
static struct air_val *
air_derive(struct air_val *r, const struct air_val *base, nir_def *off)
{
   r->nbase = base->nbase;
   r->desc = base->desc;
   r->desc_ro = base->desc_ro;
   /* the raw form's 64-bit offset follows a cast (off NULL) as it is; a GEP or a constant step sets its own after */
   r->off64 = off ? NULL : base->off64;
   r->wide = base->wide;
   if (base->ab_param && (!off || nir_src_is_const(nir_src_for_ssa(off)))) {
      r->ab_param = base->ab_param;
      r->ab_off = base->ab_off + (off ? (uint32_t)nir_src_as_uint(nir_src_for_ssa(off)) : 0);
   }
   return r;
}

/* the pointer off bytes past ptr, of the same kind and guard */
static struct air_val *
air_ptr_at(struct air_tr *t, nir_builder *b, const struct air_val *ptr, uint64_t off, uint32_t align)
{
   nir_def *d = off ? nir_iadd_imm(b, ptr->def, off) : ptr->def;
   struct air_val *r = air_derive(air_make(t, d, ptr->kind, align), ptr, off ? nir_imm_intN_t(b, off, ptr->def->bit_size) : NULL);
   if (ptr->kind == AIR_SSBO && ptr->off64)
      r->off64 = off ? nir_iadd_imm(b, ptr->off64, (int64_t)off) : ptr->off64;
   return r;
}

/* A NIR block of its own after the others (the CFG is unstructured until nir_lower_goto_ifs) */
static nir_block *
air_new_block(struct air_tr *t)
{
   nir_block *nb = nir_block_create(t->impl);
   exec_list_push_tail(&t->impl->body, &nb->cf_node.node);
   nb->cf_node.parent = &t->impl->cf_node;
   return nb;
}

/* Structures and arrays held as values (insertvalue and extractvalue, loads, stores, phis and selects of them): a tree
 * of their elements, each a value of its own. */
static bool
air_is_aggregate(LLVMTypeRef ty)
{
   int k = L.LLVMGetTypeKind(ty);
   return k == TY_STRUCT || k == TY_ARRAY;
}

static unsigned
air_num_elems(struct air_tr *t, LLVMTypeRef ty)
{
   uint64_t n = L.LLVMGetTypeKind(ty) == TY_STRUCT ? L.LLVMCountStructElementTypes(ty) : L.LLVMGetArrayLength2(ty);
   if (n > AIR_MAX_ELEMS)
      unsupported(t, "an aggregate value of %llu elements", (unsigned long long)n);
   return (unsigned)n;
}

static LLVMTypeRef
air_elem_type(LLVMTypeRef ty, unsigned i)
{
   return L.LLVMGetTypeKind(ty) == TY_STRUCT ? L.LLVMStructGetTypeAtIndex(ty, i) : L.LLVMGetElementType(ty);
}

static uint64_t
air_elem_offset(struct air_tr *t, LLVMTypeRef ty, unsigned i)
{
   if (L.LLVMGetTypeKind(ty) == TY_STRUCT)
      return L.LLVMOffsetOfElement(t->layout, ty, i);
   return (uint64_t)i * L.LLVMABISizeOfType(t->layout, L.LLVMGetElementType(ty));
}

static struct air_val *
air_aggregate(struct air_tr *t, unsigned n)
{
   struct air_val *r = air_make(t, NULL, AIR_AGGREGATE, 1);
   r->num_elems = n;
   r->elems = rzalloc_array(t->mem, struct air_val *, n ? n : 1);
   return r;
}

/* Round 15: a pointer into a local object at a place known when the shader is made: the alloca itself, or GEPs of
 * constant indices (and casts) of one */
static bool
air_local_field_static(LLVMValueRef p)
{
   for (unsigned k = 0; p && k < 32; k++) {
      /* LLVMGetInstructionOpcode is 0 of a value that is not an instruction */
      const bool cexpr = L.LLVMIsAConstantExpr(p) != NULL;
      const int op = cexpr ? (int)L.LLVMGetConstOpcode(p) : (int)L.LLVMGetInstructionOpcode(p);
      if (op == OP_ALLOCA && !cexpr)
         return true;
      if (op == OP_BITCAST || op == OP_ADDRSPACECAST) {
         p = L.LLVMGetOperand(p, 0);
         continue;
      }
      if (op != OP_GEP)
         return false;
      const int n = L.LLVMGetNumOperands(p);
      for (int i = 1; i < n; i++)
         if (!L.LLVMIsAConstantInt(L.LLVMGetOperand(p, i)))
            return false;
      p = L.LLVMGetOperand(p, 0);
   }
   return false;
}

/* The value's NIR def, refusing a texture or sampler handle (and an aggregate) used as a plain value: they have no def,
 * and Apple's compiler writes is_null_texture of a handle as a ptrtoint and a compare (a SceneKit fragment did). */
static nir_def *
air_vdef(struct air_tr *t, const struct air_val *x)
{
   if (x->kind == AIR_SSBO)
      unsupported(t, "a pointer into buffer %u, which the SPIR-V road keeps a bounds-checked storage-buffer descriptor, "
                  "used as a value (a select, a phi, a compare, a store or a call of it)", x->desc - 1u);
   if (x->kind == AIR_TEXCHOICE)
      unsupported(t, "a run-time choice of texture handles used as a value (a compare, a store or a call of it)");
   if (!x->def)
      unsupported(t, "a %s used as a value (a null-texture test, a select or a phi of handles, ...)",
                  x->kind == AIR_TEXTURE ? "texture handle" : x->kind == AIR_SAMPLER ? "sampler handle" : "value without one");
   return x->def;
}

static nir_def *
air_def(struct air_tr *t, LLVMValueRef v)
{
   return air_vdef(t, air_get(t, v));
}

static uint32_t
air_gcd_align(uint32_t align, uint64_t offset)
{
   if (!offset)
      return align;
   uint32_t low = (uint32_t)(offset & (~offset + 1));
   if (!low || low > align)
      return align;
   return low;
}

/* A scalar constant of a type, at the top of the shader. */
static nir_def *
air_scalar_constant(struct air_tr *t, LLVMValueRef c, const struct air_type *ty)
{
   nir_builder *b = &t->top;
   if (L.LLVMIsAUndefValue(c))
      return nir_undef(b, 1, ty->bits);
   if (L.LLVMIsAConstantPointerNull(c) || L.LLVMIsAConstantAggregateZero(c))
      return ty->bits == 1 ? nir_imm_false(b) : nir_imm_intN_t(b, 0, ty->bits);
   if (L.LLVMIsAConstantInt(c)) {
      uint64_t u = L.LLVMConstIntGetZExtValue(c);
      return ty->bits == 1 ? nir_imm_bool(b, u & 1) : nir_imm_intN_t(b, u, ty->bits);
   }
   if (L.LLVMIsAConstantFP(c)) {
      int loses = 0;
      double d = L.LLVMConstRealGetDouble(c, &loses);
      if (ty->bits == 16)
         return nir_imm_intN_t(b, _mesa_float_to_half((float)d), 16);
      return nir_imm_float(b, (float)d);
   }
   unsupported(t, "a constant of an unknown kind");
}

static struct air_val *air_constant_expr(struct air_tr *t, LLVMValueRef c);
static struct air_val *air_global(struct air_tr *t, LLVMValueRef g);

static struct air_val *
air_constant(struct air_tr *t, LLVMValueRef c)
{
   LLVMTypeRef lty = L.LLVMTypeOf(c);
   struct air_type ty = air_type_of(t, lty);
   if (L.LLVMIsAGlobalVariable(c))
      return air_global(t, c);
   if (L.LLVMIsAConstantExpr(c))
      return air_constant_expr(t, c);
   if (ty.is_pointer) {
      if (L.LLVMIsAConstantPointerNull(c) || L.LLVMIsAUndefValue(c))
         return air_set(t, c, nir_imm_intN_t(&t->top, 0, ty.bits), air_kind_of_space(ty.address_space), 16);
      unsupported(t, "a constant pointer of an unknown kind");
   }
   if (ty.components == 1)
      return air_set(t, c, air_scalar_constant(t, c, &ty), AIR_VALUE, 0);

   nir_def *comps[NIR_MAX_VEC_COMPONENTS];
   struct air_type ety = ty;
   ety.components = 1;
   for (unsigned i = 0; i < ty.components; i++) {
      if (L.LLVMIsAUndefValue(c) || L.LLVMIsAConstantAggregateZero(c)) {
         comps[i] = air_scalar_constant(t, c, &ety);
      } else {
         LLVMValueRef e = L.LLVMGetAggregateElement(c, i);
         if (!e)
            unsupported(t, "a vector constant whose element %u LLVM will not give", i);
         comps[i] = air_scalar_constant(t, e, &ety);
      }
   }
   return air_set(t, c, nir_vec(&t->top, comps, ty.components), AIR_VALUE, 0);
}

static struct air_val *
air_get(struct air_tr *t, LLVMValueRef v)
{
   struct hash_entry *e = _mesa_hash_table_search(t->values, v);
   if (e)
      return e->data;
   if (L.LLVMIsAGlobalVariable(v))
      return air_global(t, v);
   if (air_is_aggregate(L.LLVMTypeOf(v))) {
      if (!L.LLVMIsAConstantAggregateZero(v) && !L.LLVMIsAUndefValue(v) && !L.LLVMIsAConstantStruct(v) &&
          !L.LLVMIsAConstantArray(v) && !L.LLVMIsAConstantDataSequential(v))
         unsupported(t, "an aggregate value used before it is defined (%s)", air_name(v, NULL));
      unsigned n = air_num_elems(t, L.LLVMTypeOf(v));
      struct air_val *r = air_aggregate(t, n);
      for (unsigned i = 0; i < n; i++) {
         LLVMValueRef c = L.LLVMGetAggregateElement(v, i);
         if (!c)
            unsupported(t, "an aggregate constant whose element %u LLVM will not give", i);
         r->elems[i] = air_get(t, c);
      }
      return air_set_val(t, v, r);
   }
   if (L.LLVMIsAConstantInt(v) || L.LLVMIsAConstantFP(v) || L.LLVMIsAConstantExpr(v) ||
       L.LLVMIsAConstantAggregateZero(v) || L.LLVMIsAConstantDataSequential(v) || L.LLVMIsAConstantVector(v) ||
       L.LLVMIsAConstantPointerNull(v) || L.LLVMIsAUndefValue(v))
      return air_constant(t, v);
   if (L.LLVMIsAFunction(v))
      unsupported(t, "the function %s used as a value (a function pointer)", air_name(v, NULL));
   unsupported(t, "a value used before it is defined (%s)", air_name(v, NULL));
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Globals: threadgroup memory and constant tables                                                                    */

static void
air_put_bytes(struct air_tr *t, uint8_t *out, uint64_t size, LLVMValueRef c, LLVMTypeRef ty)
{
   if (L.LLVMIsAUndefValue(c) || L.LLVMIsAConstantAggregateZero(c) || L.LLVMIsAConstantPointerNull(c)) {
      memset(out, 0, size);
      return;
   }
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_INTEGER: {
      uint64_t u = L.LLVMConstIntGetZExtValue(c);
      unsigned bytes = (L.LLVMGetIntTypeWidth(ty) + 7) / 8;
      for (unsigned i = 0; i < bytes && i < size; i++)
         out[i] = (uint8_t)(u >> (8 * i));
      return;
   }
   case TY_HALF: case TY_FLOAT: {
      int loses = 0;
      double d = L.LLVMConstRealGetDouble(c, &loses);
      if (L.LLVMGetTypeKind(ty) == TY_HALF) {
         uint16_t h = _mesa_float_to_half((float)d);
         memcpy(out, &h, 2);
      } else {
         float f = (float)d;
         memcpy(out, &f, 4);
      }
      return;
   }
   case TY_ARRAY: case TY_VECTOR: {
      LLVMTypeRef ety = L.LLVMGetElementType(ty);
      uint64_t stride = air_size(t, ety);
      uint64_t n = stride ? size / stride : 0;
      if (L.LLVMGetTypeKind(ty) == TY_VECTOR)
         n = L.LLVMGetVectorSize(ty);
      for (uint64_t i = 0; i < n; i++) {
         LLVMValueRef e = L.LLVMGetAggregateElement(c, (unsigned)i);
         if (!e)
            unsupported(t, "a constant table whose element %llu LLVM will not give", (unsigned long long)i);
         air_put_bytes(t, out + i * stride, stride, e, ety);
      }
      return;
   }
   case TY_STRUCT: {
      unsigned n = L.LLVMCountStructElementTypes(ty);
      for (unsigned i = 0; i < n; i++) {
         LLVMTypeRef fty = L.LLVMStructGetTypeAtIndex(ty, i);
         uint64_t off = L.LLVMOffsetOfElement(t->layout, ty, i);
         LLVMValueRef e = L.LLVMGetAggregateElement(c, i);
         if (!e)
            unsupported(t, "a constant structure whose field %u LLVM will not give", i);
         air_put_bytes(t, out + off, air_size(t, fty), e, fty);
      }
      return;
   }
   default:
      unsupported(t, "a constant table holding a value of LLVM type kind %d", L.LLVMGetTypeKind(ty));
   }
}

static bool air_has_fc_values(const struct air_tr *t);
static bool air_fc_index(LLVMValueRef g, uint32_t *index);

static struct air_val *
air_global(struct air_tr *t, LLVMValueRef g)
{
   struct hash_entry *e = _mesa_hash_table_search(t->globals, g);
   if (e)
      return e->data;
   unsigned space = L.LLVMGetPointerAddressSpace(L.LLVMTypeOf(g));
   LLVMTypeRef vty = L.LLVMGlobalGetValueType(g);
   uint64_t size = air_size(t, vty);
   uint32_t align = MAX2(L.LLVMGetAlignment(g), L.LLVMABIAlignmentOfType(t->layout, vty));
   align = MAX2(align, 4);
   struct air_val *r = ralloc(t->mem, struct air_val);
   r->align = align;
   if (space == 3) {
      if (size > 64 * 1024)
         unsupported(t, "a threadgroup variable of %llu bytes", (unsigned long long)size);
      t->shared_size = ALIGN_POT(t->shared_size, align);
      r->def = nir_imm_int(&t->top, t->shared_size);
      r->kind = AIR_SHARED;
      t->shared_size += (uint32_t)size;
   } else if (space == 2) {
      LLVMValueRef init = L.LLVMGetInitializer(g);
      if (!init || L.LLVMIsDeclaration(g))
         unsupported(t, "the constant %s has no value here (a function constant?)", air_name(g, NULL));
      /* Only a constant table's initializer is its value. A function constant (its MTL_FC_INIT_ global is externally
       * initialized) and what Apple's compiler derives from them (__metal_implicit_fc_pred_*, the "...Defined"
       * flags: addrspace(2) globals that are not constant, written by the module's initializer) get their values
       * when the pipeline is specialized, which this request cannot say. */
      if (!L.LLVMIsGlobalConstant(g) || L.LLVMIsExternallyInitialized(g)) {
         uint32_t index;
         if (!air_has_fc_values(t))
            unsupported(t, "the kernel reads %s, a function constant or a value derived from one, and the request "
                        "has no function-constant values", air_name(g, NULL));
         if (air_fc_index(g, &index))
            unsupported(t, "the kernel reads function constant %u (%s), which the request does not give", index,
                        air_name(g, NULL));
         unsupported(t, "the kernel reads %s, which depends on a function constant the request does not give",
                     air_name(g, NULL));
      }
      if (size > 64 * 1024)
         unsupported(t, "a constant table of %llu bytes", (unsigned long long)size);
      unsigned at = ALIGN_POT(util_dynarray_num_elements(&t->constant_data, uint8_t), align);
      while (util_dynarray_num_elements(&t->constant_data, uint8_t) < at + size)
         util_dynarray_append_typed(&t->constant_data, uint8_t, 0);
      air_put_bytes(t, util_dynarray_element(&t->constant_data, uint8_t, at), size, init, vty);
      r->def = nir_imm_int(&t->top, at);
      r->kind = AIR_CONSTANT;
   } else {
      unsupported(t, "the global %s in address space %u", air_name(g, NULL), space);
   }
   _mesa_hash_table_insert(t->globals, g, r);
   return r;
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Pointers                                                                                                           */

static nir_def *
air_resize(nir_builder *b, nir_def *v, unsigned bits, bool sign)
{
   if (v->bit_size == bits)
      return v;
   return sign ? nir_i2iN(b, v, bits) : nir_u2uN(b, v, bits);
}

/* The byte offset a GEP's indices add, in the pointer's width; *align is narrowed to what stays known. */
static nir_def *
air_gep_offset(struct air_tr *t, nir_builder *b, LLVMValueRef gep, LLVMTypeRef ty, unsigned first, unsigned count,
               unsigned bits, uint32_t *align)
{
   uint64_t constant = 0;
   nir_def *offset = NULL;
   for (unsigned i = first; i < count; i++) {
      LLVMValueRef index = L.LLVMGetOperand(gep, i);
      uint64_t stride;
      if (i == first) {
         stride = air_size(t, ty);
      } else if (L.LLVMGetTypeKind(ty) == TY_STRUCT) {
         if (!L.LLVMIsAConstantInt(index))
            unsupported(t, "a structure field chosen at run time");
         unsigned field = (unsigned)L.LLVMConstIntGetZExtValue(index);
         constant += L.LLVMOffsetOfElement(t->layout, ty, field);
         ty = L.LLVMStructGetTypeAtIndex(ty, field);
         continue;
      } else if (L.LLVMGetTypeKind(ty) == TY_ARRAY || L.LLVMGetTypeKind(ty) == TY_VECTOR) {
         ty = L.LLVMGetElementType(ty);
         stride = air_size(t, ty);
      } else {
         unsupported(t, "a GEP into LLVM type kind %d", L.LLVMGetTypeKind(ty));
      }
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(index)) == TY_VECTOR)
         unsupported(t, "a vector GEP");
      if (L.LLVMIsAConstantInt(index)) {
         constant += (uint64_t)L.LLVMConstIntGetSExtValue(index) * stride;
         continue;
      }
      nir_def *idx = air_resize(b, air_signed(b, air_def(t, index), air_width_of(t, index)), bits, true);
      nir_def *scaled = nir_imul_imm(b, idx, stride);
      offset = offset ? nir_iadd(b, offset, scaled) : scaled;
      *align = air_gcd_align(*align, stride);
   }
   *align = air_gcd_align(*align, constant);
   if (!offset)
      return constant ? nir_imm_intN_t(b, constant, bits) : NULL;
   return constant ? nir_iadd_imm(b, offset, constant) : offset;
}

static struct air_val *
air_gep(struct air_tr *t, nir_builder *b, LLVMValueRef gep, LLVMValueRef result_key)
{
   struct air_val *base = air_get(t, L.LLVMGetOperand(gep, 0));
   if (base->kind == AIR_VALUE)
      unsupported(t, "a GEP on a value that is not a pointer");
   if (base->kind == AIR_TEXARRAY) {
      /* into an array<texture, N> argument (its handles, 8 bytes each, each the one field of a metal::texture): the
       * element index */
      uint32_t align = 8;
      nir_def *off = air_gep_offset(t, b, gep, L.LLVMGetGEPSourceElementType(gep), 1, (unsigned)L.LLVMGetNumOperands(gep),
                                    32, &align);
      if (align % 8)
         unsupported(t, "a GEP into an array of textures that is not at one of its handles");
      nir_def *e = base->def;
      if (off && nir_src_is_const(nir_src_for_ssa(off)) && nir_src_is_const(nir_src_for_ssa(base->def)))
         /* a known element stays known: it is that texture's own binding */
         e = nir_imm_int(b, (int)(nir_src_as_uint(nir_src_for_ssa(base->def)) + (nir_src_as_uint(nir_src_for_ssa(off)) >> 3)));
      else if (off)
         e = nir_iadd(b, base->def, nir_ushr_imm(b, off, 3));
      struct air_val *r = air_set(t, result_key, e, AIR_TEXARRAY, 8);
      r->res = base->res;
      return r;
   }
   uint32_t align = base->align;
   unsigned bits = (base->kind == AIR_SSBO ? base->def : air_vdef(t, base))->bit_size;
   nir_def *off = air_gep_offset(t, b, gep, L.LLVMGetGEPSourceElementType(gep), 1,
                                 (unsigned)L.LLVMGetNumOperands(gep), bits, &align);
   nir_def *addr = off ? nir_iadd(b, base->def, off) : base->def;
   struct air_val *r = air_derive(air_set(t, result_key, addr, base->kind, align), base, off);
   if (base->kind == AIR_SSBO && base->off64) {
      /* the same offset in 64 bits, as the translator's raw form adds it up (each index sign-extended: SConvert) */
      uint32_t a64 = base->align;
      nir_def *o64 = air_gep_offset(t, b, gep, L.LLVMGetGEPSourceElementType(gep), 1, (unsigned)L.LLVMGetNumOperands(gep),
                                    64, &a64);
      r->off64 = o64 ? nir_iadd(b, base->off64, o64) : base->off64;
      for (unsigned i = 1; i < (unsigned)L.LLVMGetNumOperands(gep); i++) {
         LLVMValueRef index = L.LLVMGetOperand(gep, i);
         if (!L.LLVMIsAConstantInt(index) && air_width_of(t, index) > 32)
            r->wide = true;
      }
   }
   return r;
}

static struct air_val *
air_constant_expr(struct air_tr *t, LLVMValueRef c)
{
   switch (L.LLVMGetConstOpcode(c)) {
   case OP_GEP:
      return air_gep(t, &t->top, c, c);
   case OP_BITCAST: case OP_ADDRSPACECAST: {
      struct air_val *src = air_get(t, L.LLVMGetOperand(c, 0));
      struct air_val *r = air_set(t, c, src->def, src->kind, src->align);
      r->res = src->res;
      r->hword = src->hword;
      r->from_param = src->from_param;
      r->from_off = src->from_off;
      return air_derive(r, src, NULL);
   }
   default:
      unsupported(t, "a constant expression with LLVM opcode %d", L.LLVMGetConstOpcode(c));
   }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Memory access                                                                                                      */

/* The alignment a device or constant buffer access is emitted with: as LLVM gives it, or at most 4 bytes for the
 * plugin's align guard (NVMTL_AIR_NIR_ALIGN4), whose build runs when a buffer is bound at an address the kernel's
 * accesses are not aligned to; NAK turns a 16-byte promise into one 128-bit access, which faults on such an address.
 * The largest is reported, for the plugin to know whether to guard the kernel at all. */
static uint32_t
air_global_align(struct air_tr *t, uint32_t align)
{
   if ((t->req->flags & NVMTL_AIR_NIR_ALIGN4) && align > 4)
      align = 4;
   t->global_align = MAX2(t->global_align, align);
   return align;
}

/* A load through a pointer the translator reads as a device address: 0 when that address is 0, as its
 * null_bda_load_helper reads (passes/../native/emitter/memory/device_addr.rs) */
static nir_def *
air_guarded_load(struct air_tr *t, struct air_val *ptr, unsigned components, unsigned bits, uint32_t align)
{
   nir_builder *b = &t->b;
   const enum glsl_base_type base = bits == 64 ? GLSL_TYPE_UINT64 : bits == 16 ? GLSL_TYPE_UINT16 :
                                    bits == 8 ? GLSL_TYPE_UINT8 : GLSL_TYPE_UINT;
   nir_variable *v = nir_local_variable_create(t->impl, glsl_vector_type(base, components), "nullguard");
   nir_store_var(b, v, nir_imm_zero(b, components, bits), BITFIELD_MASK(components));
   nir_block *live = air_new_block(t), *join = air_new_block(t);
   nir_goto_if(b, live, nir_ine_imm(b, ptr->nbase, 0), join);
   b->cursor = nir_after_block(live);
   nir_store_var(b, v, nir_load_global(b, components, bits, ptr->def, .align_mul = align), BITFIELD_MASK(components));
   nir_goto(b, join);
   b->cursor = nir_after_block(join);
   return nir_load_var(b, v);
}

/* buffer n's storage-buffer descriptor, loaded once at the entry (the stage's set, binding n), as the translator's module
 * reads a buffer its lowering keeps (NVMTL_AIR_NIR_DESCRIPTORS) */
static nir_def *
air_ssbo_desc(struct air_tr *t, unsigned n)
{
   if (!t->ssbo_desc[n]) {
      nir_builder *b = &t->top;
      nir_def *index = nir_vulkan_resource_index(b, nir_address_format_num_components(t->ssbo_format),
                                                 nir_address_format_bit_size(t->ssbo_format), nir_imm_int(b, 0),
                                                 .desc_set = t->set, .binding = n,
                                                 .desc_type = nir_descriptor_type_storage_buffer);
      t->ssbo_desc[n] = nir_load_vulkan_descriptor(b, nir_address_format_num_components(t->ssbo_format),
                                                   nir_address_format_bit_size(t->ssbo_format), index,
                                                   .desc_type = nir_descriptor_type_storage_buffer);
   }
   return t->ssbo_desc[n];
}

/* A load through a descriptor buffer: components of 8, 16 or 32 bits at their natural alignment. NVK checks a
 * bounds-checked access component by component against the descriptor's range rounded up to 4 bytes
 * (nir_lower_explicit_io, NVK_SSBO_BOUNDS_CHECK_ALIGNMENT), so such a component is read, or reads 0, exactly as the
 * translator's module reads it, whether that reads it as itself or within the aligned 32-bit word that holds it. A
 * 64-bit component is not: the translator reads one as a 64-bit value from an array of 64-bit elements and as two
 * 32-bit words, low first, from a word array (round 10: the plugin says which, request descriptor_elem_bits), and the
 * two differ when the buffer ends between them; from any other it stays refused. */
static nir_deref_instr *
air_ssbo_deref(struct air_tr *t, const struct air_val *ptr, nir_def *off, unsigned components, unsigned bits, uint32_t align)
{
   nir_builder *b = &t->b;
   nir_deref_instr *d = nir_build_deref_cast(b, air_ssbo_desc(t, ptr->desc - 1u), nir_var_mem_ssbo, glsl_uint8_t_type(), 1);
   d = nir_build_deref_ptr_as_array(b, d, off);
   const enum glsl_base_type base = bits == 8 ? GLSL_TYPE_UINT8 : bits == 16 ? GLSL_TYPE_UINT16 :
                                    bits == 64 ? GLSL_TYPE_UINT64 : GLSL_TYPE_UINT;
   d = nir_build_deref_cast(b, &d->def, nir_var_mem_ssbo, glsl_vector_type(base, components), 0);
   d->cast.align_mul = align;
   d->cast.align_offset = 0;
   return d;
}

/* The alignment a descriptor buffer's access is emitted with (round 11): the plugin binds such a buffer where Metal binds
 * it, at a 4-byte offset (NVK's nvk_ssbo_align_4b), and the SPIR-V road's build without alignment promises (its align
 * guard's, every render module that promises one) lowers each access there to its scalar's alignment
 * (wrapper/src/align_guard.rs). So with NVMTL_AIR_NIR_ALIGN4 an access promises at most its components' size, and no less
 * than 4 bytes: NVK checks such an access component by component once it is split below that (a 64-bit value read in
 * two halves would read its low half where the module's reads 0). The largest is reported (result.global_align), for the
 * plugin's align guard to cover these buffers too. */
static uint32_t
air_ssbo_align(struct air_tr *t, uint32_t align, unsigned comp_bits)
{
   const uint32_t scalar = MAX2(comp_bits / 8u, 4u);
   if ((t->req->flags & NVMTL_AIR_NIR_ALIGN4) && align > scalar)
      align = scalar;
   t->global_align = MAX2(t->global_align, align);
   return align;
}

/* the width of buffer n's elements in the translator's module (0: not known, or mixed) */
static unsigned air_ssbo_elem_bits(const struct air_tr *t, unsigned n) { return t->desc_forms && n < 32 ? t->desc_bits[n] : 0; }

static nir_def *
air_ssbo_load(struct air_tr *t, struct air_val *ptr, unsigned components, unsigned bits, uint32_t align)
{
   const unsigned eb = air_ssbo_elem_bits(t, ptr->desc - 1u);
   /* a 64-bit value: one value from an array of 64-bit elements, or of elements of mixed widths (round 11: a struct
    * the translator types member by member, NVMTL_AIR_NIR_ELEM_MIXED, its 64-bit members read as such); two words
    * from a word array */
   if (bits > 32 && eb != 64 && eb != 32 && eb != NVMTL_AIR_NIR_ELEM_MIXED)
      unsupported(t, "a %u-bit load from buffer %u, which the SPIR-V road keeps a bounds-checked storage-buffer "
                  "descriptor: the translator reads a 64-bit value there as one value or as two 32-bit words, "
                  "depending on the module, and the two differ when the buffer ends between them", bits, ptr->desc - 1u);
   if (align < bits / 8)
      unsupported(t, "a %u-bit load from buffer %u (a bounds-checked storage-buffer descriptor on the SPIR-V road) "
                  "aligned to %u bytes", bits, ptr->desc - 1u, align);
   align = air_ssbo_align(t, align, bits == 64 && eb == 32 ? 32 : bits);
   nir_builder *b = &t->b;
   const enum gl_access_qualifier acc = ptr->desc_ro ? ACCESS_NON_WRITEABLE : 0;
   if (bits == 64 && eb == 32) {
      /* a word array: each 64-bit value as its two words, low first, each bounds-checked */
      nir_def *w = nir_load_deref_with_access(b, air_ssbo_deref(t, ptr, ptr->def, 2 * components, 32, MIN2(align, 8u)), acc);
      nir_def *c[4];
      for (unsigned i = 0; i < components; i++)
         c[i] = nir_pack_64_2x32_split(b, nir_channel(b, w, 2 * i), nir_channel(b, w, 2 * i + 1));
      return nir_vec(b, c, components);
   }
   return nir_load_deref_with_access(b, air_ssbo_deref(t, ptr, ptr->def, components, bits, align), acc);
}

/* A store through a descriptor buffer (round 10), as the translator's module stores to it: of components of the width
 * of the buffer's elements (64 bits to a word array as two words, low first; any width as itself to elements of mixed
 * widths, which the translator types member by member), each bounds-checked, at the offset it computes (32 bits, as
 * the typed access the translator makes there). Round 11: a buffer whose stores the module guards against a byte
 * offset past 4 GiB (its raw form, emit_raw_store: a word or byte array) guards them the same way: a store whose offset
 * has an index wider than 32 bits is made only when that offset, in 64 bits, is at most UINT32_MAX - (size - 1). */
static void
air_ssbo_store(struct air_tr *t, struct air_val *ptr, nir_def *value, uint32_t align)
{
   const unsigned n = ptr->desc - 1u, eb = air_ssbo_elem_bits(t, n), bits = value->bit_size;
   const bool mixed = eb == NVMTL_AIR_NIR_ELEM_MIXED, guarded = (t->desc_guarded >> n & 1) && !mixed;
   if (!eb || (!mixed && bits != eb && !(bits == 64 && eb == 32)))
      unsupported(t, "a store to buffer %u, which the SPIR-V road keeps a bounds-checked storage-buffer descriptor and "
                  "stores to %s", n, !eb ? "as elements it does not type (pointers, or of unknown widths)" :
                  "in elements of another width");
   if (guarded && ptr->wide && !ptr->off64)
      unsupported(t, "a store to buffer %u, which the SPIR-V road keeps a bounds-checked storage-buffer descriptor and "
                  "guards against offsets past 4 GiB (the translator's raw form), at an offset chosen by a phi", n);
   if (align < bits / 8)
      unsupported(t, "a %u-bit store to buffer %u (a bounds-checked storage-buffer descriptor on the SPIR-V road) "
                  "aligned to %u bytes", bits, n, align);
   if (ptr->desc_ro)
      unsupported(t, "a store to buffer %u, which its metadata says is read only", n);
   align = air_ssbo_align(t, align, bits == 64 && eb == 32 ? 32 : bits);   /* as a load's (air_ssbo_load) */
   nir_builder *b = &t->b;
   nir_block *join = NULL;
   if (guarded && ptr->wide) {
      /* the raw form's guard (emit_raw_u32_addressable): the whole store's bytes below 4 GiB */
      const uint64_t size = (uint64_t)value->num_components * (bits / 8u);
      nir_block *store = air_new_block(t);
      join = air_new_block(t);
      nir_goto_if(b, store, nir_ule_imm(b, ptr->off64, (uint64_t)UINT32_MAX - (size - 1)), join);
      b->cursor = nir_after_block(store);
   }
   if (bits == 64 && eb == 32) {
      nir_def *c[8];
      for (unsigned i = 0; i < value->num_components; i++) {
         nir_def *v = nir_channel(b, value, i);
         c[2 * i] = nir_unpack_64_2x32_split_x(b, v);
         c[2 * i + 1] = nir_unpack_64_2x32_split_y(b, v);
      }
      nir_store_deref(b, air_ssbo_deref(t, ptr, ptr->def, 2 * value->num_components, 32, MIN2(align, 8u)),
                      nir_vec(b, c, 2 * value->num_components), BITFIELD_MASK(2 * value->num_components));
   } else {
      nir_store_deref(b, air_ssbo_deref(t, ptr, ptr->def, value->num_components, bits, align), value,
                      BITFIELD_MASK(value->num_components));
   }
   if (join) {
      nir_goto(b, join);
      b->cursor = nir_after_block(join);
   }
}

static nir_def *
air_load_mem(struct air_tr *t, struct air_val *ptr, unsigned components, unsigned bits, uint32_t align)
{
   nir_builder *b = &t->b;
   align = MAX2(align, 1);
   if (!util_is_power_of_two_nonzero(align))
      align = 1u << (ffs(align) - 1);
   switch (ptr->kind) {
   case AIR_GLOBAL:
      align = air_global_align(t, align);
      if (ptr->nbase)
         return air_guarded_load(t, ptr, components, bits, align);
      return nir_load_global(b, components, bits, ptr->def, .align_mul = align);
   case AIR_CONSTANT:
      return nir_load_constant(b, components, bits, ptr->def, .base = 0, .range = ~0u, .align_mul = align);
   case AIR_SHARED:
      return nir_load_shared(b, components, bits, ptr->def, .base = 0, .align_mul = align);
   case AIR_SCRATCH:
      return nir_load_scratch(b, components, bits, ptr->def, .align_mul = align);
   case AIR_SSBO:
      return air_ssbo_load(t, ptr, components, bits, align);
   default:
      unsupported(t, "a load through a value that is not a pointer");
   }
}

static void
air_store_mem(struct air_tr *t, struct air_val *ptr, nir_def *value, uint32_t align)
{
   nir_builder *b = &t->b;
   align = MAX2(align, 1);
   if (!util_is_power_of_two_nonzero(align))
      align = 1u << (ffs(align) - 1);
   switch (ptr->kind) {
   case AIR_GLOBAL:
      align = air_global_align(t, align);
      nir_store_global(b, value, ptr->def, .align_mul = align);
      return;
   case AIR_SHARED:
      nir_store_shared(b, value, ptr->def, .base = 0, .align_mul = align);
      return;
   case AIR_SCRATCH:
      nir_store_scratch(b, value, ptr->def, .align_mul = align);
      return;
   case AIR_CONSTANT:
      unsupported(t, "a store to constant memory");
   case AIR_SSBO:
      air_ssbo_store(t, ptr, value, align);
      return;
   default:
      unsupported(t, "a store through a value that is not a pointer");
   }
}

/* A load of an LLVM type: bools are bytes in memory, thread and threadgroup pointers 64-bit words; a structure or an
 * array element by element, at the offsets of LLVM's data layout. */
static nir_variable *air_heap_var(struct air_tr *t, unsigned binding, enum glsl_sampler_dim dim, bool array,
                                  enum glsl_base_type base, bool shadow);
static struct air_val *air_texarray_load(struct air_tr *t, struct air_val *ptr);

static struct air_val *
air_load_val(struct air_tr *t, struct air_val *ptr, LLVMTypeRef lty, uint32_t align)
{
   if (L.LLVMGetTypeKind(lty) == TY_VECTOR && L.LLVMGetVectorSize(lty) == 64)
      unsupported(t, "a simdgroup matrix held in memory (round 20: the lane's two elements are its value here)");
   nir_builder *b = &t->b;
   if (ptr->kind == AIR_TEXARRAY) {
      if (L.LLVMGetTypeKind(lty) != TY_POINTER)
         unsupported(t, "a load from an array of textures that is not one of its handles");
      return air_texarray_load(t, ptr);
   }
   if (air_is_aggregate(lty)) {
      unsigned n = air_num_elems(t, lty);
      struct air_val *r = air_aggregate(t, n);
      for (unsigned i = 0; i < n; i++) {
         uint64_t off = air_elem_offset(t, lty, i);
         uint32_t a = air_gcd_align(align ? align : 1, off);
         struct air_val *at = air_ptr_at(t, b, ptr, off, a);
         r->elems[i] = air_load_val(t, at, air_elem_type(lty, i), a);
      }
      return r;
   }
   struct air_type ty = air_type_of(t, lty);
   if (ty.width != ty.bits)
      unsupported(t, "a load of an i%u", ty.width);
   if (ty.is_pointer) {
      nir_def *v = air_load_mem(t, ptr, 1, 64, align);
      enum air_kind k = air_kind_of_space(ty.address_space);
      struct air_val *r = air_make(t, k == AIR_GLOBAL ? v : nir_u2u32(b, v), k, 1);
      if (k == AIR_GLOBAL) {
         /* a device address the translator reads through (guarded), and, should a texture or sampler call take it, a
          * handle: its low word, loaded here unguarded as the translator loads it, and where it lies */
         r->nbase = v;
         struct air_val word = *ptr;
         word.nbase = NULL;
         r->hword = air_load_mem(t, &word, 1, 32, align);
         r->from_param = ptr->ab_param;
         r->from_off = ptr->ab_off;
      }
      return r;
   }
   if (ty.bits == 1) {
      nir_def *v = air_load_mem(t, ptr, ty.components, 8, align);
      return air_make(t, nir_ine_imm(b, v, 0), AIR_VALUE, 0);
   }
   return air_make(t, air_load_mem(t, ptr, ty.components, ty.bits, align), AIR_VALUE, 0);
}

static struct air_val *
air_load(struct air_tr *t, LLVMValueRef inst, struct air_val *ptr, LLVMTypeRef lty, uint32_t align)
{
   return air_set_val(t, inst, air_load_val(t, ptr, lty, align));
}

static void
air_store_val(struct air_tr *t, struct air_val *ptr, struct air_val *val, LLVMTypeRef lty, uint32_t align)
{
   if (L.LLVMGetTypeKind(lty) == TY_VECTOR && L.LLVMGetVectorSize(lty) == 64)
      unsupported(t, "a simdgroup matrix held in memory (round 20: the lane's two elements are its value here)");
   nir_builder *b = &t->b;
   if (air_is_aggregate(lty)) {
      unsigned n = air_num_elems(t, lty);
      if (val->kind != AIR_AGGREGATE || val->num_elems != n)
         unsupported(t, "a store of an aggregate whose value is not one");
      for (unsigned i = 0; i < n; i++) {
         uint64_t off = air_elem_offset(t, lty, i);
         uint32_t a = air_gcd_align(align ? align : 1, off);
         struct air_val *at = air_ptr_at(t, b, ptr, off, a);
         air_store_val(t, at, val->elems[i], air_elem_type(lty, i), a);
      }
      return;
   }
   struct air_type ty = air_type_of(t, lty);
   if (ty.width != ty.bits)
      unsupported(t, "a store of an i%u", ty.width);
   nir_def *v = air_vdef(t, val);
   if (ty.is_pointer)
      v = nir_u2u64(b, v);
   else if (ty.bits == 1)
      v = nir_b2iN(b, v, 8);
   air_store_mem(t, ptr, v, align);
}

static void
air_store(struct air_tr *t, struct air_val *ptr, LLVMValueRef value, uint32_t align)
{
   air_store_val(t, ptr, air_get(t, value), L.LLVMTypeOf(value), align);
}

/* llvm.memcpy / llvm.memmove / llvm.memset with a length known here, in the widest pieces both ends allow. */
static void
air_mem_copy(struct air_tr *t, LLVMValueRef call, bool set)
{
   nir_builder *b = &t->b;
   struct air_val *dst = air_get(t, L.LLVMGetOperand(call, 0));
   LLVMValueRef len = L.LLVMGetOperand(call, 2);
   if (!L.LLVMIsAConstantInt(len))
      unsupported(t, "a %s of a length known only at run time", set ? "memset" : "memcpy");
   uint64_t n = L.LLVMConstIntGetZExtValue(len);
   if (n > 4096)
      unsupported(t, "a %s of %llu bytes", set ? "memset" : "memcpy", (unsigned long long)n);
   struct air_val *src = NULL;
   nir_def *fill = NULL;
   uint32_t align = dst->align;
   if (set) {
      fill = air_def(t, L.LLVMGetOperand(call, 1));
      fill = nir_u2u32(b, fill);
      fill = nir_imul_imm(b, nir_iand_imm(b, fill, 0xff), 0x01010101);
   } else {
      src = air_get(t, L.LLVMGetOperand(call, 1));
      align = MIN2(align, src->align);
   }
   uint64_t at = 0;
   while (at < n) {
      unsigned piece = 16;
      while (piece > 1 && (piece > align || at + piece > n || (at % piece)))
         piece >>= 1;
      unsigned bits = piece >= 4 ? 32 : piece * 8;
      unsigned comps = piece >= 4 ? piece / 4 : 1;
      struct air_val d = { nir_iadd_imm(b, dst->def, at), dst->kind, piece };
      d.desc = dst->desc;
      d.desc_ro = dst->desc_ro;
      nir_def *v;
      if (set) {
         nir_def *word = bits == 32 ? fill : nir_u2uN(b, fill, bits);
         nir_def *c[4] = { word, word, word, word };
         v = nir_vec(b, c, comps);
      } else {
         struct air_val s = { nir_iadd_imm(b, src->def, at), src->kind, piece };
         s.nbase = src->nbase;
         s.desc = src->desc;
         s.desc_ro = src->desc_ro;
         v = air_load_mem(t, &s, comps, bits, piece);
      }
      air_store_mem(t, &d, v, piece);
      at += piece;
   }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Kernel arguments and the dispatch grid                                                                             */

static nir_def *
air_push_word(struct air_tr *t, unsigned i)
{
   if (!t->push_word[i])
      t->push_word[i] = nir_load_deref(&t->top, nir_build_deref_struct(&t->top, nir_build_deref_var(&t->top, t->push), i));
   return t->push_word[i];
}

/* the table's descriptor, loaded once at the entry */
static void
air_table_desc(struct air_tr *t)
{
   nir_builder *b = &t->top;
   if (!t->table) {
      nir_def *index = nir_vulkan_resource_index(b, nir_address_format_num_components(t->table_format),
                                                 nir_address_format_bit_size(t->table_format), nir_imm_int(b, 0),
                                                 .desc_set = t->set, .binding = NVMTL_AIR_NIR_TABLE_BINDING,
                                                 .desc_type = t->table_mode == nir_var_mem_ubo ?
                                                    nir_descriptor_type_uniform_buffer :
                                                    nir_descriptor_type_storage_buffer);
      t->table = nir_load_vulkan_descriptor(b, nir_address_format_num_components(t->table_format),
                                            nir_address_format_bit_size(t->table_format), index,
                                            .desc_type = t->table_mode == nir_var_mem_ubo ?
                                               nir_descriptor_type_uniform_buffer :
                                               nir_descriptor_type_storage_buffer);
   }
}

static nir_def *
air_table_entry(struct air_tr *t, unsigned slot)
{
   nir_builder *b = &t->top;
   air_table_desc(t);
   nir_deref_instr *d = nir_build_deref_cast(b, t->table, t->table_mode, t->table_type, 0);
   d->cast.align_mul = 16;
   d->cast.align_offset = 0;
   d = nir_build_deref_array_imm(b, d, slot);
   t->buffer_mask |= 1u << slot;
   return nir_load_deref_with_access(b, d, ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER);
}

static nir_def *
air_num_workgroups(struct air_tr *t)
{
   if (!t->num_workgroups)
      t->num_workgroups = nir_load_num_workgroups(&t->top);
   return t->num_workgroups;
}

/* threads_per_grid (first 0) or threadgroups_per_grid (first 9), with the indirect-dispatch convention. */
static nir_def *
air_grid_field(struct air_tr *t, unsigned first)
{
   nir_builder *b = &t->top;
   nir_def *c[3];
   for (unsigned i = 0; i < 3; i++) {
      nir_def *w = air_push_word(t, first + i);
      nir_def *indirect = nir_ine_imm(b, nir_iand_imm(b, w, 0x80000000u), 0);
      nir_def *groups = nir_channel(b, air_num_workgroups(t), i);
      nir_def *gpu = first == 0 ? nir_imul(b, groups, nir_iand_imm(b, w, 0x7fffffffu)) : groups;
      c[i] = nir_bcsel(b, indirect, gpu, w);
   }
   return nir_vec(b, c, 3);
}

static nir_def *
air_builtin(struct air_tr *t, const char *kind)
{
   nir_builder *b = &t->top;
   if (!strcmp(kind, "air.thread_position_in_grid")) {
      nir_def *base = nir_vec3(b, air_push_word(t, 3), air_push_word(t, 4), air_push_word(t, 5));
      return nir_iadd(b, nir_load_global_invocation_id(b, 32), base);
   }
   if (!strcmp(kind, "air.threadgroup_position_in_grid")) {
      nir_def *base = nir_vec3(b, air_push_word(t, 6), air_push_word(t, 7), air_push_word(t, 8));
      return nir_iadd(b, nir_load_workgroup_id(b), base);
   }
   if (!strcmp(kind, "air.thread_position_in_threadgroup"))
      return nir_load_local_invocation_id(b);
   if (!strcmp(kind, "air.thread_index_in_threadgroup"))
      return nir_load_local_invocation_index(b);
   if (!strcmp(kind, "air.threads_per_threadgroup"))
      return nir_load_workgroup_size(b);
   if (!strcmp(kind, "air.threads_per_grid"))
      return air_grid_field(t, 0);
   if (!strcmp(kind, "air.threadgroups_per_grid"))
      return air_grid_field(t, 9);
   if (!strcmp(kind, "air.thread_index_in_simdgroup"))
      return nir_load_subgroup_invocation(b);
   if (!strcmp(kind, "air.threads_per_simdgroup") || !strcmp(kind, "air.thread_execution_width"))
      return nir_imm_int(b, 32);
   if (!strcmp(kind, "air.simdgroup_index_in_threadgroup"))
      return nir_load_subgroup_id(b);
   /* the quad-group builtins, as the translator binds them (stage_input execution_group_role, quadgroup of 4 lanes):
    * the lane's index masked to the quad, the threadgroup index shifted, the groups rounded up, the width */
   if (!strcmp(kind, "air.thread_index_in_quadgroup"))
      return nir_iand_imm(b, nir_load_subgroup_invocation(b), 3);
   if (!strcmp(kind, "air.quadgroup_index_in_threadgroup"))
      return nir_ushr_imm(b, nir_load_local_invocation_index(b), 2);
   if (!strcmp(kind, "air.threads_per_quadgroup"))
      return nir_imm_int(b, 4);
   if (!strcmp(kind, "air.simdgroups_per_threadgroup"))
      return nir_load_num_subgroups(b);
   /* (threads per threadgroup + 3) / 4, as the translator counts the groups (collapse.rs LoadKernelGroupsPerThreadgroup) */
   if (!strcmp(kind, "air.quadgroups_per_threadgroup")) {
      nir_def *w = nir_load_workgroup_size(b);
      nir_def *n = nir_imul(b, nir_imul(b, nir_channel(b, w, 0), nir_channel(b, w, 1)), nir_channel(b, w, 2));
      return nir_ushr_imm(b, nir_iadd_imm(b, n, 3), 2);
   }
   return NULL;
}

static unsigned
air_md_operands(LLVMValueRef node, LLVMValueRef **out, void *mem)
{
   unsigned n = L.LLVMGetMDNodeNumOperands(node);
   *out = rzalloc_array(mem, LLVMValueRef, n + 1);
   L.LLVMGetMDNodeOperands(node, *out);
   return n;
}

static const char *
air_md_string(LLVMValueRef v)
{
   if (!v || !L.LLVMIsAMDString(v))
      return NULL;
   unsigned len = 0;
   return L.LLVMGetMDString(v, &len);
}

static bool
air_md_int(LLVMValueRef v, uint64_t *out)
{
   if (!v || !L.LLVMIsAConstantInt(v))
      return false;
   *out = L.LLVMConstIntGetZExtValue(v);
   return true;
}

/* The entry's node in !air.kernel, !air.vertex or !air.fragment: {function, outputs, arguments, ...}. A vertex or
 * fragment function's node may say more after its arguments: a fragment function's early_fragment_tests is read, and
 * anything else (a post-tessellation vertex function's patch, ...) is refused. Mesh and object functions are refused. */
static LLVMValueRef
air_find_kernel(struct air_tr *t, LLVMValueRef *args_node)
{
   static const struct { const char *md; unsigned stage; } lists[] = {
      { "air.kernel", NVMTL_AIR_NIR_STAGE_KERNEL }, { "air.vertex", NVMTL_AIR_NIR_STAGE_VERTEX },
      { "air.fragment", NVMTL_AIR_NIR_STAGE_FRAGMENT }, { "air.mesh", ~0u }, { "air.object", ~0u },
   };
   LLVMValueRef found = NULL, *found_ops = NULL;
   unsigned total = 0, found_count = 0;
   for (unsigned l = 0; l < ARRAY_SIZE(lists); l++) {
      unsigned n = L.LLVMGetNamedMetadataNumOperands(t->module, lists[l].md);
      if (!n)
         continue;
      total += n;
      LLVMValueRef *nodes = rzalloc_array(t->mem, LLVMValueRef, n);
      L.LLVMGetNamedMetadataOperands(t->module, lists[l].md, nodes);
      for (unsigned i = 0; i < n; i++) {
         LLVMValueRef *ops;
         unsigned count = air_md_operands(nodes[i], &ops, t->mem);
         if (count < 3 || !ops[0] || !L.LLVMIsAFunction(ops[0]))
            continue;
         if (t->req->entry && strcmp(air_name(ops[0], NULL), t->req->entry))
            continue;
         if (found)
            air_refuse(t, NVMTL_AIR_NIR_BAD_REQUEST, "the module has more than one function and the request names none");
         found = ops[0];
         found_ops = ops;
         found_count = count;
         t->stage = lists[l].stage;
      }
   }
   if (!total)
      air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "the module has no !air.kernel, !air.vertex or !air.fragment");
   if (!found)
      air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "no function named %s", t->req->entry ? t->req->entry : "(any)");
   if (t->stage == ~0u)
      unsupported(t, "a mesh or object function");
   *args_node = found_ops[2];
   t->outputs_node = found_ops[1];
   if (t->stage != NVMTL_AIR_NIR_STAGE_KERNEL) {
      for (unsigned k = 3; k < found_count; k++) {
         const char *what = air_md_string(found_ops[k]);
         LLVMValueRef *pops = NULL;
         const unsigned pn = !what && t->stage == NVMTL_AIR_NIR_STAGE_VERTEX && found_ops[k] && L.LLVMIsAMDNode(found_ops[k]) ?
                             air_md_operands(found_ops[k], &pops, t->mem) : 0;
         if (t->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT && what && !strcmp(what, "early_fragment_tests"))
            t->fragment_flags |= NVMTL_AIR_NIR_FS_EARLY_TESTS;
         else if (pn && air_md_string(pops[0]) && !strcmp(air_md_string(pops[0]), "air.patch") &&
                  (t->req->flags & NVMTL_AIR_NIR_TESS) &&
                  t->req->size >= offsetof(struct nvmtl_air_nir_request, tess_order) + sizeof t->req->tess_order) {
            /* {"air.patch", "triangle" | "quad", "air.patch_control_point", n}: a post-tessellation vertex function (version
             * 8), read as meta::parse_vertex_meta reads it; one whose shape it cannot read the translator refuses */
            bool have_n = false;
            uint64_t n = 0;
            for (unsigned j = 1; j < pn; j++) {
               const char *s = air_md_string(pops[j]);
               if (!s)
                  continue;
               if (!strcmp(s, "triangle"))
                  t->tess_domain = 1;
               else if (!strcmp(s, "quad"))
                  t->tess_domain = 2;
               else if (!strcmp(s, "isoline"))
                  unsupported(t, "an isoline patch (Metal draws triangle and quad patches)");
               else if (!strcmp(s, "air.patch_control_point") && j + 1 < pn)
                  have_n = air_md_int(pops[j + 1], &n);
            }
            if (!t->tess_domain)
               unsupported(t, "a tessellation patch this cannot read (air.patch names no tessellation domain)");
            if (!have_n)
               unsupported(t, "a tessellation patch this cannot read (air.patch states no air.patch_control_point count)");
            if (!n || n > 32)
               unsupported(t, "a patch of %llu control points (1 to 32 are drawn)", (unsigned long long)n);
            t->tess = true;
            t->tess_cps = (unsigned)n;
         } else
            unsupported(t, "a %s function with %s%s", t->stage == NVMTL_AIR_NIR_STAGE_VERTEX ? "vertex" : "fragment",
                        what ? what : "metadata this does not read (a post-tessellation vertex function's patch, ...)",
                        what ? " in its metadata" : "");
      }
   }
   return found;
}

/* What one !air.kernel argument node says. */
struct air_arg {
   LLVMValueRef node;      /* its node in the entry's arguments */
   LLVMValueRef param;
   unsigned index;         /* the parameter's index */
   const char *kind;
   uint64_t location, space, align, size;
   LLVMValueRef fc_node;   /* an argument that exists only under a function constant: its {global, type, name} */
   const char *type_name;  /* air.arg_type_name */
   const char *access;     /* air.read, air.write, air.read_write, air.sample */
   const char *location_unknown;   /* the index is a global no value is known for (a function constant's) */
   const char *semantic;   /* a varying's user semantic: user(x), or the compiler's generated(...) */
   const char *arg_name;   /* air.arg_name */
   bool flat, no_perspective, centroid, at_sample;   /* a fragment input's interpolation */
   bool raster_order_group;
   bool sized;             /* air.buffer_size: a block of a fixed size, not an array the data indexes */
   uint64_t rt_index;      /* a [[color(n)]] input: n */
   const char *rt_unknown; /* ... a global no value is known for (a function constant's) */
};

static struct air_arg
air_read_arg(struct air_tr *t, LLVMValueRef node, unsigned i, unsigned params)
{
   LLVMValueRef *ops;
   unsigned count = air_md_operands(node, &ops, t->mem);
   uint64_t index;
   struct air_arg a = { .location = ~0ull, .space = ~0ull };
   a.node = node;
   a.kind = count >= 2 ? air_md_string(ops[1]) : NULL;
   if (!a.kind || !air_md_int(ops[0], &index) || index >= params)
      air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "argument %u of the kernel has malformed metadata", i);
   a.param = L.LLVMGetParam(t->function, (unsigned)index);
   a.index = (unsigned)index;
   /* an argument that exists only when a function constant is true: {index, "air.function_constant", constant, kind,
    * ...}; it is bound as its kind says (a kernel that reads the constant itself is refused where it does) */
   unsigned first = 2;
   if (!strcmp(a.kind, "air.function_constant") && count >= 4 && air_md_string(ops[3])) {
      a.kind = air_md_string(ops[3]);
      a.fc_node = ops[2];
      first = 4;
   }
   /* a [[color(n)]] input's n follows its kind: {index, "air.render_target", n, ...}, n a literal or a global Apple's
    * compiler computes from function constants, which the static initializer filled (as for a colour output) */
   if (!strcmp(a.kind, "air.render_target") && first < count) {
      if (!air_md_int(ops[first], &a.rt_index)) {
         LLVMValueRef g = ops[first];
         while (g && L.LLVMIsAConstantExpr(g))
            g = L.LLVMGetOperand(g, 0);
         LLVMValueRef init = g && L.LLVMIsAGlobalVariable(g) && L.LLVMIsGlobalConstant(g) &&
                             !L.LLVMIsExternallyInitialized(g) ? L.LLVMGetInitializer(g) : NULL;
         if (init && L.LLVMIsAConstantInt(init))
            a.rt_index = L.LLVMConstIntGetZExtValue(init);
         else
            a.rt_unknown = g ? air_name(g, NULL) : "(?)";
      }
      first++;
   }
   /* a varying's semantic follows its kind: {index, "air.fragment_input", "user(x)", ...} */
   if ((!strcmp(a.kind, "air.fragment_input") || !strcmp(a.kind, "air.vertex_output")) && first < count &&
       air_md_string(ops[first]) && strncmp(air_md_string(ops[first]), "air.", 4))
      a.semantic = air_md_string(ops[first++]);
   for (unsigned k = first; k < count; k++) {
      const char *key = air_md_string(ops[k]);
      if (!key)
         continue;
      if (!strcmp(key, "air.read") || !strcmp(key, "air.write") || !strcmp(key, "air.read_write") ||
          !strcmp(key, "air.sample"))
         a.access = key;
      a.flat |= !strcmp(key, "air.flat");
      a.no_perspective |= !strcmp(key, "air.no_perspective");
      a.centroid |= !strcmp(key, "air.centroid");
      a.at_sample |= !strcmp(key, "air.sample");
      a.raster_order_group |= !strcmp(key, "air.raster_order_group");
      if (k + 1 < count && !strcmp(key, "air.arg_name"))
         a.arg_name = air_md_string(ops[k + 1]);
      if (k + 1 >= count)
         continue;
      if (!strcmp(key, "air.arg_type_name"))
         a.type_name = air_md_string(ops[k + 1]);
      if (!strcmp(key, "air.location_index") && !air_md_int(ops[k + 1], &a.location)) {
         /* an index Apple's compiler computes from function constants: a global the static initializer fills */
         LLVMValueRef g = ops[k + 1];
         while (g && L.LLVMIsAConstantExpr(g))
            g = L.LLVMGetOperand(g, 0);
         LLVMValueRef init = g && L.LLVMIsAGlobalVariable(g) && L.LLVMIsGlobalConstant(g) &&
                             !L.LLVMIsExternallyInitialized(g) ? L.LLVMGetInitializer(g) : NULL;
         if (!init || !L.LLVMIsAConstantInt(init))
            a.location_unknown = g ? air_name(g, NULL) : "(?)";   /* refused if the argument exists */
         else
            a.location = L.LLVMConstIntGetZExtValue(init);
      }
      else if (!strcmp(key, "air.address_space"))
         air_md_int(ops[k + 1], &a.space);
      else if (!strcmp(key, "air.arg_type_align_size"))
         air_md_int(ops[k + 1], &a.align);
      else if (!strcmp(key, "air.arg_type_size"))
         air_md_int(ops[k + 1], &a.size);
      else if (!strcmp(key, "air.buffer_size"))
         a.sized = true;
   }
   /* OpenCL's by-value constant arguments are constant buffers at their index */
   if (!strcmp(a.kind, "air.constant")) {
      a.kind = "air.buffer";
      a.space = 2;
   }
   /* a buffer whose node has no air.address_space (the GL-to-Metal compiler's): the parameter's pointer type says it,
    * as the translator reads addrspace(N) off the define line (an address space 0 pointer stays refused below) */
   if (!strcmp(a.kind, "air.buffer") && a.space == ~0ull && a.param &&
       L.LLVMGetTypeKind(L.LLVMTypeOf(a.param)) == TY_POINTER && L.LLVMGetPointerAddressSpace(L.LLVMTypeOf(a.param)))
      a.space = L.LLVMGetPointerAddressSpace(L.LLVMTypeOf(a.param));
   /* [[threadgroup(n)]] pointers are buffers in address space 3 */
   if (!strcmp(a.kind, "air.buffer") && a.space == 3)
      a.kind = "air.threadgroup";
   return a;
}

/* Whether an argument guarded by a function constant exists: 1 yes, 0 no, -1 not known (the request has no values,
 * or its predicate depends on one it does not give). */
static int
air_fc_arg_present(struct air_tr *t, const struct air_arg *a)
{
   if (!a->fc_node)
      return 1;
   if (!air_has_fc_values(t) || !L.LLVMIsAMDNode(a->fc_node))
      return -1;
   LLVMValueRef *ops;
   unsigned n = air_md_operands(a->fc_node, &ops, t->mem);
   LLVMValueRef g = n ? ops[0] : NULL;
   while (g && L.LLVMIsAConstantExpr(g))
      g = L.LLVMGetOperand(g, 0);
   if (!g || !L.LLVMIsAGlobalVariable(g) || !L.LLVMIsGlobalConstant(g) || L.LLVMIsExternallyInitialized(g))
      return -1;
   LLVMValueRef init = L.LLVMGetInitializer(g);
   if (!init || !L.LLVMIsAConstantInt(init))
      return -1;
   return L.LLVMConstIntGetZExtValue(init) != 0;
}

struct air_texture;
struct air_sampler;
struct air_texarray;
static struct air_texture *air_bind_texture(struct air_tr *t, const struct air_arg *a, unsigned i);
static void air_texture_mark_arg(void *x);
static bool air_texarray_type(struct air_tr *t, const char *name, char **elem, unsigned *count);
static struct air_texarray *air_bind_texarray(struct air_tr *t, const struct air_arg *a, unsigned i, const char *elem,
                                              unsigned count);
static struct air_sampler *air_bind_sampler(struct air_tr *t, const struct air_arg *a, unsigned i);
static void air_assign_static_samplers(struct air_tr *t);

/* ---------------------------------------------------------------------------------------------------------------- */
/* Vertex and fragment functions: stage inputs, builtins and outputs                                                  */
/*                                                                                                                    */
/* As the translator's stages read and write them: a vertex input [[attribute(n)]] at Location n (the vertex          */
/* descriptor's), the builtins as Vulkan's, and the varyings at the Locations the request gives by user semantic, or  */
/* the translator's own order without them. Every varying travels as 32-bit components (a half as a float, a narrow   */
/* integer or a bool as a 32-bit integer, flat), which both stages agree on because both come from here; a vertex     */
/* input is declared with 32-bit components too, as Vulkan delivers it. System values are variables, as               */
/* spirv_to_nir declares them, so NVK lowers them exactly as it lowers the SPIR-V road's.                             */

static bool
air_has_varyings(const struct air_tr *t)
{
   return (t->req->flags & NVMTL_AIR_NIR_VARYINGS) &&
          t->req->size >= offsetof(struct nvmtl_air_nir_request, varying_locations) + sizeof t->req->varying_locations;
}

/* The Location of the varying named key (own: its air.location_index, or ~0) */
static unsigned
air_varying_location(struct air_tr *t, const char *key, uint64_t own)
{
   uint64_t loc = ~0ull;
   if (air_has_varyings(t)) {
      for (uint32_t i = 0; i < t->req->varying_count; i++) {
         if (!key || !t->req->varying_keys || !t->req->varying_keys[i] || strcmp(t->req->varying_keys[i], key))
            continue;
         if (loc != ~0ull)
            unsupported(t, "the request names the varying %s twice", key);
         loc = t->req->varying_locations ? t->req->varying_locations[i] : ~0ull;
      }
      if (loc == ~0ull)
         unsupported(t, "the varying %s has no Location in the request", key ? key : "(unnamed)");
   } else {
      loc = own != ~0ull ? own : t->next_varying;
      t->next_varying++;
   }
   if (loc >= 32)
      unsupported(t, "the varying %s at Location %llu", key ? key : "(unnamed)", (unsigned long long)loc);
   if (t->varyings & (1u << loc))
      unsupported(t, "two varyings at Location %llu", (unsigned long long)loc);
   t->varyings |= 1u << loc;
   return (unsigned)loc;
}

/* The 32-bit components a stage input or output of AIR type ty travels in; the type's name tells a signed integer
 * from an unsigned one, which LLVM's types do not */
static enum glsl_base_type
air_io_base(const struct air_type *ty, const char *type_name)
{
   if (ty->is_float)
      return GLSL_TYPE_FLOAT;
   const char *n = type_name ? type_name : "";
   if (!strncmp(n, "packed_", 7))
      n += 7;
   return n[0] == 'u' || !strncmp(n, "bool", 4) ? GLSL_TYPE_UINT : GLSL_TYPE_INT;
}

static nir_def *
air_io_widen(nir_builder *b, nir_def *v, enum glsl_base_type base)
{
   if (base == GLSL_TYPE_FLOAT)
      return v->bit_size == 32 ? v : nir_f2f32(b, v);
   if (v->bit_size == 1)
      return nir_b2i32(b, v);
   if (v->bit_size == 32)
      return v;
   return base == GLSL_TYPE_INT ? nir_i2i32(b, v) : nir_u2u32(b, v);
}

static nir_def *
air_io_narrow(nir_builder *b, nir_def *v, const struct air_type *ty)
{
   if (ty->bits == 1)
      return v->bit_size == 1 ? v : nir_ine_imm(b, v, 0);
   if (v->bit_size == 1)
      return nir_b2iN(b, v, ty->bits);
   if (ty->bits == v->bit_size)
      return v;
   return ty->is_float ? nir_f2fN(b, v, ty->bits) : nir_u2uN(b, v, ty->bits);
}

static nir_def *
air_sysval(struct air_tr *t, gl_system_value sv, const struct glsl_type *type)
{
   nir_variable *var = NULL;
   unsigned i = 0;
   for (; i < ARRAY_SIZE(t->sysval) && t->sysval[i]; i++)
      if (t->sysval[i]->data.location == (int)sv)
         var = t->sysval[i];
   if (!var) {
      if (i == ARRAY_SIZE(t->sysval))
         unsupported(t, "more than %u system values", (unsigned)ARRAY_SIZE(t->sysval));
      var = t->sysval[i] = nir_variable_create(t->nir, nir_var_system_value, type, gl_system_value_name(sv));
      var->data.location = sv;
   }
   return nir_load_var(&t->top, var);
}

static nir_def *air_f2f16(nir_builder *b, nir_def *x);

/* ---- post-tessellation vertex functions (version 8, NVMTL_AIR_NIR_TESS) ----
 *
 * The translator makes a TessellationEvaluation module of one (passes/stage_input: patch_input, position_in_patch,
 * patch_id, a TES's instance_id, lower_patch_control_point_calls; passes/finalize: Triangles or Quads, SpacingEqual,
 * VertexOrderCcw). The plugin's tessellation path then sets its spacing and vertex order and moves its PrimitiveId to a
 * per-patch input at the Location after every other (nvmtl_tess_patch_tese), and makes a tessellation control stage that
 * writes each input the module declares, pulled from the vertex buffers, the patch id and the factors
 * (nvmtl_tess_make_tcs), and a pass-through vertex stage. This frontend makes the same evaluation stage: each control-point
 * field an input array of n at its Location, each patch input and [[instance_id]] a per-patch input at theirs (instance_id
 * after the others the metadata names, meta::tessellation_system_input_location), [[position_in_patch]] the tessellation
 * coordinate, [[patch_id]] the per-patch input the control stage writes, and lists them in result.tess_inputs for the
 * plugin's control stage, as it reads the translator's module. */

/* The kind of a tessellation input of AIR type lty: 1 float, 3 unsigned integer (a 32-bit integer is the translator's
 * OpTypeInt 32 0); the control stage writes 32-bit scalars and vectors only (nvmtl_tess_make_tcs refuses the pipeline
 * of any other), so any other is refused */
static unsigned
air_tess_kind(struct air_tr *t, LLVMTypeRef lty, uint32_t loc, const char *what)
{
   if (air_is_aggregate(lty))
      unsupported(t, "the %s at Location %u is an aggregate (the tessellation control stage writes 32-bit scalars and "
                  "vectors only)", what, loc);
   const struct air_type ty = air_type_of(t, lty);
   if (ty.is_pointer || ty.bits != 32 || ty.components > 4)
      unsupported(t, "the %s at Location %u is not a 32-bit scalar or vector (the tessellation control stage writes no "
                  "other: TESE input Location %u is not a 32-bit scalar/vector)", what, loc, loc);
   return ty.is_float ? 1u : 3u;
}

static void
air_tess_input(struct air_tr *t, uint32_t loc, bool patch, unsigned kind, unsigned components, unsigned array_length)
{
   if (t->tess_nin >= NVMTL_AIR_NIR_TESS_INPUTS)
      unsupported(t, "more than %u tessellation inputs", NVMTL_AIR_NIR_TESS_INPUTS);
   t->tess_in[t->tess_nin].location = loc;
   t->tess_in[t->tess_nin].patch = patch;
   t->tess_in[t->tess_nin].kind = kind;
   t->tess_in[t->tess_nin].components = components;
   t->tess_in[t->tess_nin++].array_length = array_length;
}

/* Before the arguments are bound: the control-point accessor and its fields' Locations, and [[instance_id]]'s Location
 * (after every patch input's and control-point field's the metadata names, used or not) */
static void
air_tess_scan(struct air_tr *t, LLVMValueRef *nodes, unsigned n, unsigned params)
{
   bool any = false;
   uint32_t max = 0;
   for (unsigned i = 0; i < n; i++) {
      const struct air_arg a = air_read_arg(t, nodes[i], i, params);
      if (!strcmp(a.kind, "air.patch_input")) {
         const uint32_t loc = a.location != ~0ull ? (uint32_t)a.location : a.index;
         max = any ? MAX2(max, loc) : loc;
         any = true;
         continue;
      }
      if (strcmp(a.kind, "air.patch_control_point_input"))
         continue;
      /* {index, "air.patch_control_point_input", {"air.patch_control_point_function", fn}, field...}, each field
       * {"air.location_index", L, 1, "air.arg_type_name", T, "air.arg_name", N} */
      LLVMValueRef *ops;
      const unsigned c = air_md_operands(a.node, &ops, t->mem);
      for (unsigned k = 2; k < c; k++) {
         if (!ops[k] || !L.LLVMIsAMDNode(ops[k]))
            continue;
         LLVMValueRef *f;
         const unsigned fc = air_md_operands(ops[k], &f, t->mem);
         const char *s0 = fc ? air_md_string(f[0]) : NULL;
         if (s0 && !strcmp(s0, "air.patch_control_point_function")) {
            LLVMValueRef fn = fc > 1 ? f[1] : NULL;
            while (fn && L.LLVMIsAConstantExpr(fn))
               fn = L.LLVMGetOperand(fn, 0);
            if (fn && L.LLVMIsAFunction(fn))
               t->tess_cp_fn = fn;
            continue;
         }
         uint64_t loc = 0;
         const char *type_name = NULL;
         for (unsigned j = 0; j + 1 < fc; j++) {
            const char *key = air_md_string(f[j]);
            if (key && !strcmp(key, "air.location_index") && !air_md_int(f[j + 1], &loc))
               unsupported(t, "a control-point field whose Location depends on a function constant");
            if (key && !strcmp(key, "air.arg_type_name"))
               type_name = air_md_string(f[j + 1]);
         }
         if (loc >= 32 || t->tess_cp_fields >= NVMTL_AIR_NIR_TESS_INPUTS)
            unsupported(t, "a control-point field at Location %llu", (unsigned long long)loc);
         t->tess_cp_type[t->tess_cp_fields] = type_name;
         t->tess_cp_loc[t->tess_cp_fields++] = (uint32_t)loc;
         max = any ? MAX2(max, (uint32_t)loc) : (uint32_t)loc;
         any = true;
      }
   }
   t->tess_inst_loc = any ? max + 1 : 0;
}

/* Whether the entry calls the accessor (the translator declares the control-point inputs only then) */
static bool
air_tess_cp_called(struct air_tr *t)
{
   if (!t->tess_cp_fn)
      return false;
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(t->function); bb; bb = L.LLVMGetNextBasicBlock(bb))
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i))
         if (L.LLVMGetInstructionOpcode(i) == OP_CALL && L.LLVMGetCalledValue(i) == t->tess_cp_fn)
            return true;
   return false;
}

/* A post-tessellation vertex function's argument that is a tessellation input: true when a is one */
static bool
air_bind_tess_input(struct air_tr *t, const struct air_arg *a)
{
   nir_builder *b = &t->top;
   const char *k = a->kind, *name = a->arg_name ? a->arg_name : "(unnamed)";
   LLVMTypeRef lty = L.LLVMTypeOf(a->param);
   if (!strcmp(k, "air.patch_control_point_input")) {
      air_set(t, a->param, nir_imm_int64(b, 0), AIR_VALUE, 0);   /* only the accessor reads it */
      if (!t->tess_cp_fn || !air_tess_cp_called(t))
         return true;
      LLVMTypeRef rty = L.LLVMGetReturnType(L.LLVMGlobalGetValueType(t->tess_cp_fn));
      if (L.LLVMGetTypeKind(rty) != TY_STRUCT)
         unsupported(t, "tessellation control-point accessor must return a struct");
      const unsigned members = L.LLVMCountStructElementTypes(rty);
      if (members != t->tess_cp_fields)
         unsupported(t, "tessellation control-point metadata has %u fields but accessor returns %u", t->tess_cp_fields, members);
      for (unsigned i = 0; i < members; i++) {
         LLVMTypeRef mty = L.LLVMStructGetTypeAtIndex(rty, i);
         (void)air_tess_kind(t, mty, t->tess_cp_loc[i], "control-point field");
         const struct air_type ty = air_type_of(t, mty);
         for (unsigned j = 0; j < i; j++)
            if (t->tess_cp_loc[j] == t->tess_cp_loc[i])
               unsupported(t, "two control-point fields at Location %u", t->tess_cp_loc[i]);
         nir_variable *var = nir_variable_create(t->nir, nir_var_shader_in,
                                                 glsl_array_type(glsl_vector_type(ty.is_float ? GLSL_TYPE_FLOAT : GLSL_TYPE_UINT,
                                                                                  ty.components), t->tess_cps, 0), "cp");
         var->data.location = VARYING_SLOT_VAR0 + t->tess_cp_loc[i];
         t->tess_cp_var[i] = var;
      }
      return true;
   }
   if (!strcmp(k, "air.patch_input")) {
      if (air_fc_arg_present(t, a) != 1)
         unsupported(t, "the patch input %s exists only under a function constant", name);
      const uint32_t loc = a->location != ~0ull ? (uint32_t)a->location : a->index;
      if (loc >= 32)
         unsupported(t, "the patch input %s at Location %u", name, loc);
      const unsigned kind = air_tess_kind(t, lty, loc, "patch input");
      const struct air_type ty = air_type_of(t, lty);
      nir_variable *var = nir_variable_create(t->nir, nir_var_shader_in,
                                              glsl_vector_type(kind == 1 ? GLSL_TYPE_FLOAT : GLSL_TYPE_UINT, ty.components), name);
      var->data.location = VARYING_SLOT_PATCH0 + loc;
      var->data.patch = true;
      air_tess_input(t, loc, true, kind, ty.components, 0);
      air_set(t, a->param, nir_load_var(b, var), AIR_VALUE, 0);
      return true;
   }
   if (!strcmp(k, "air.instance_id")) {
      /* a per-patch input the control stage writes the instance into (passes/stage_input: a TES's instance_id) */
      const uint32_t loc = t->tess_inst_loc;
      if (loc >= 32)
         unsupported(t, "[[instance_id]] at Location %u", loc);
      const unsigned kind = air_tess_kind(t, lty, loc, "[[instance_id]] input");
      const struct air_type ty = air_type_of(t, lty);
      if (kind != 3 || ty.components != 1)
         unsupported(t, "[[instance_id]] of type %s", a->type_name ? a->type_name : "?");
      nir_variable *var = nir_variable_create(t->nir, nir_var_shader_in, glsl_uint_type(), name);
      var->data.location = VARYING_SLOT_PATCH0 + loc;
      var->data.patch = true;
      air_tess_input(t, loc, true, kind, 1, 0);
      air_set(t, a->param, nir_load_var(b, var), AIR_VALUE, 0);
      return true;
   }
   if (!strcmp(k, "air.position_in_patch")) {
      const struct air_type ty = air_is_aggregate(lty) ? (struct air_type){ 0 } : air_type_of(t, lty);
      if (!ty.is_float || ty.bits != 32 || (ty.components != 2 && ty.components != 3))
         unsupported(t, "position_in_patch parameter must be float2 or float3");
      nir_def *v = air_sysval(t, SYSTEM_VALUE_TESS_COORD, glsl_vec_type(3));
      air_set(t, a->param, ty.components == 2 ? nir_trim_vector(b, v, 2) : v, AIR_VALUE, 0);
      return true;
   }
   if (!strcmp(k, "air.patch_id")) {
      /* the translator's PrimitiveId, which the plugin makes the per-patch input its control stage writes the patch
       * id into, at the Location after every other input (set once all are bound) */
      const struct air_type ty = air_is_aggregate(lty) ? (struct air_type){ 0 } : air_type_of(t, lty);
      if (ty.is_float || ty.is_pointer || ty.components != 1 || ty.bits > 32)
         unsupported(t, "[[patch_id]] of type %s", a->type_name ? a->type_name : "?");
      if (!t->tess_pid) {
         t->tess_pid = nir_variable_create(t->nir, nir_var_shader_in, glsl_uint_type(), "patch_id");
         t->tess_pid->data.patch = true;
      }
      air_set(t, a->param, air_io_narrow(b, nir_load_var(b, t->tess_pid), &ty), AIR_VALUE, 0);
      return true;
   }
   if (!strcmp(k, "air.vertex_input") || !strcmp(k, "air.vertex_id") || !strcmp(k, "air.base_vertex") ||
       !strcmp(k, "air.base_instance"))
      unsupported(t, "%s in a post-tessellation vertex function", k);
   return false;
}

/* Once every argument is bound: the control-point inputs after the others (the translator declares them last), and
 * the patch id at the Location after the highest (nvmtl_tess_patch_tese: 0 when there is none) */
static void
air_tess_finish(struct air_tr *t)
{
   for (unsigned i = 0; i < t->tess_cp_fields; i++) {
      if (!t->tess_cp_var[i])
         continue;
      const struct glsl_type *e = glsl_get_array_element(t->tess_cp_var[i]->type);
      air_tess_input(t, t->tess_cp_loc[i], false, glsl_get_base_type(e) == GLSL_TYPE_FLOAT ? 1u : 3u,
                     glsl_get_vector_elements(e), t->tess_cps);
   }
   t->tess_pid_loc = ~0u;
   if (t->tess_pid) {
      uint32_t max = 0;
      for (unsigned i = 0; i < t->tess_nin; i++)
         max = MAX2(max, t->tess_in[i].location + 1);
      if (max >= 32)
         unsupported(t, "[[patch_id]] at Location %u", max);
      t->tess_pid_loc = max;
      t->tess_pid->data.location = VARYING_SLOT_PATCH0 + max;
   }
}

/* The accessor's call: each field of control point index, from its input array */
static void
air_tess_cp_call(struct air_tr *t, LLVMValueRef call)
{
   nir_builder *b = &t->b;
   if (L.LLVMGetNumArgOperands(call) < 1)
      unsupported(t, "tessellation control-point call has no index");
   nir_def *idx = air_vdef(t, air_get(t, L.LLVMGetOperand(call, 0)));
   idx = air_resize(b, idx, 32, false);
   struct air_val *agg = air_aggregate(t, t->tess_cp_fields);
   for (unsigned i = 0; i < t->tess_cp_fields; i++) {
      if (!t->tess_cp_var[i])
         unsupported(t, "a control-point call the binding did not see");
      nir_def *v = nir_load_deref(b, nir_build_deref_array(b, nir_build_deref_var(b, t->tess_cp_var[i]), idx));
      agg->elems[i] = air_make(t, v, AIR_VALUE, 0);
   }
   air_set_val(t, call, agg);
}

/* Round 19: the pipeline's vertex amplification count (NVMTL_AIR_NIR_AMPLIFIED, version 13), 1 without it */
static uint32_t
air_amplification_count(struct air_tr *t)
{
   if (!(t->req->flags & NVMTL_AIR_NIR_AMPLIFIED) ||
       t->req->size < offsetof(struct nvmtl_air_nir_request, amplification_count) + sizeof(t->req->amplification_count))
      return 1;
   if (t->req->amplification_count < 2 || t->req->amplification_count > 32)
      air_refuse(t, NVMTL_AIR_NIR_BAD_REQUEST, "an amplification count of %u", t->req->amplification_count);
   if (t->tess)
      unsupported(t, "vertex amplification with tessellation is not carried");
   return t->req->amplification_count;
}

/* A vertex or fragment function's argument that is a stage input or a builtin: true when a is one */
static int air_k18_gate(struct air_tr *t, LLVMValueRef node);
static bool air_k23_sysval(const char *kind);

static bool
air_bind_stage_input(struct air_tr *t, const struct air_arg *a, unsigned i)
{
   nir_builder *b = &t->top;
   const bool vs = t->stage == NVMTL_AIR_NIR_STAGE_VERTEX, fs = t->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT;
   const char *k = a->kind;
   const char *name = a->arg_name ? a->arg_name : "(unnamed)";
   LLVMTypeRef lty = L.LLVMTypeOf(a->param);
   if (vs && t->tess && air_bind_tess_input(t, a))
      return true;
   /* Round 23, piece 5a: a system value under a function-constant gate is bound only where the translator binds it.
    * meta/mod.rs present_system_value_role (fragment and vertex parses) drops it unless metadata_enabled_by_default (its
    * gate global has a static value, not 0); specialize_function_constant_metadata disables one whose value is 0;
    * stage_input then gives the parameter no role: a ZeroValue, which is const_zero's OpUndef (stage_input/layout.rs).
    * So with a gate the translator keeps (air_k18_gate -1: a value the static initializer computes through a phi,
    * CoreAnimation's has_point_coord) or disables, the translator's module reads an undefined value whatever the gate's
    * value at run time (spirv_to_nir: an undef), and so does this one (it read the system value where the gate's own
    * value was 1: r_k23e's points, real coordinates on the road and NaN on the SPIR-V road). Where the translator's value
    * is not known here (-2), as before. The system values are meta's AIR_SYSTEM_VALUE_ROLES and execution-group roles
    * (air_k23_sysval). */
   if ((vs || fs) && !t->tess && a->fc_node && air_k23_sysval(k)) {
      const int tr = air_k18_gate(t, a->fc_node);
      const struct air_type zt = air_type_of(t, lty);
      if ((tr == 0 || tr == -1) && !air_is_aggregate(lty) && !zt.is_pointer && zt.components <= 4) {
         air_set(t, a->param, nir_undef(b, zt.components, zt.bits), AIR_VALUE, 0);
         return true;
      }
   }
   /* Round 13: [[amplification_id]] and [[amplification_count]] of a pipeline that is not amplified, as the translator
    * reads them with its vertex_amplification_count 1 (stage_input/mod.rs: the count the constant 1, the id the constant
    * 0): the plugin takes no amplified pipeline on the road (nvmtl_air_nir_render_wanted; the SPIR-V road's are the
    * translator's multiview variants). A post-tessellation function's are per-patch inputs there, kept refused here. */
   if ((vs || fs) && (!strcmp(k, "air.amplification_id") || !strcmp(k, "air.amplification_count"))) {
      if (t->tess)
         unsupported(t, "%s of a post-tessellation vertex function", k);
      struct air_type ty = air_type_of(t, lty);
      if (ty.is_pointer || ty.is_float || ty.components != 1 || air_is_aggregate(lty) || ty.bits < 8 || ty.bits > 64)
         unsupported(t, "%s of type %s", k, a->type_name ? a->type_name : "?");
      const uint32_t count = air_amplification_count(t);
      if (!strcmp(k, "air.amplification_count")) {
         air_set(t, a->param, nir_imm_intN_t(b, count, ty.bits), AIR_VALUE, 0);
         return true;
      }
      if (count == 1) {
         air_set(t, a->param, nir_imm_intN_t(b, 0, ty.bits), AIR_VALUE, 0);
         return true;
      }
      /* round 19 (version 13, NVMTL_AIR_NIR_AMPLIFIED): the translator's variant for the count reads a uint Input with
       * BuiltIn ViewIndex (Flat in a fragment function), converted to the argument's type (LoadVarConverted), which
       * spirv_to_nir makes the view index system value */
      nir_def *v = air_sysval(t, SYSTEM_VALUE_VIEW_INDEX, glsl_uint_type());
      air_set(t, a->param, ty.bits == 32 ? v : nir_u2uN(b, v, ty.bits), AIR_VALUE, 0);
      return true;
   }
   /* Round 13: a fragment's [[viewport_array_index]], as the translator reads it (stage_input/mod.rs: a flat uint Input
    * with BuiltIn ViewportIndex, converted to the argument's type), which spirv_to_nir makes a flat shader input at
    * VARYING_SLOT_VIEWPORT */
   if (fs && !strcmp(k, "air.viewport_array_index")) {
      struct air_type ty = air_type_of(t, lty);
      if (air_is_aggregate(lty) || ty.is_pointer || ty.is_float || ty.components != 1 || ty.bits > 32)
         unsupported(t, "%s of type %s", k, a->type_name ? a->type_name : "?");
      if (!t->vpidx_var) {
         t->vpidx_var = nir_variable_create(t->nir, nir_var_shader_in, glsl_uint_type(), "air.viewport_array_index");
         t->vpidx_var->data.location = VARYING_SLOT_VIEWPORT;
         t->vpidx_var->data.interpolation = INTERP_MODE_FLAT;
      }
      air_set(t, a->param, air_io_narrow(b, nir_load_var(b, t->vpidx_var), &ty), AIR_VALUE, 0);
      return true;
   }
   if ((vs && !strcmp(k, "air.vertex_input")) || (fs && !strcmp(k, "air.fragment_input"))) {
      /* one that exists only under a function constant: the request's values say whether it does, as they do for an
       * output (the translator's specialization drops one whose constant is false: no Location, no attribute) */
      const int present = air_fc_arg_present(t, a);
      if (present < 0)
         unsupported(t, "the stage input %s exists only under a function constant %s", name,
                     air_has_fc_values(t) ? "the request does not give" : "(the request has no function-constant values)");
      if (air_is_aggregate(lty))
         unsupported(t, "the stage input %s of type %s (more than one Location)", name, a->type_name ? a->type_name : "?");
      struct air_type ty = air_type_of(t, lty);
      if (ty.is_pointer || ty.components > 4 || ty.bits > 32)
         unsupported(t, "the stage input %s of type %s", name, a->type_name ? a->type_name : "?");
      const enum glsl_base_type base = air_io_base(&ty, a->type_name);
      if (!present) {
         /* what reads it is folded away under the same constant: zeros, nothing declared */
         air_set(t, a->param, nir_imm_zero(b, ty.components, ty.bits), AIR_VALUE, 0);
         return true;
      }
      nir_variable *var;
      if (vs) {
         if (a->location >= 32)
            unsupported(t, "the vertex input %s at attribute %llu", name, (unsigned long long)a->location);
         const unsigned loc = (unsigned)a->location;
         if (t->vertex_inputs & (1u << loc))
            unsupported(t, "two vertex inputs at attribute %u", loc);
         t->vertex_inputs |= 1u << loc;
         t->vertex_input_kind[loc] = base == GLSL_TYPE_FLOAT ? 1 : base == GLSL_TYPE_INT ? 2 : 3;
         var = nir_variable_create(t->nir, nir_var_shader_in, glsl_vector_type(base, ty.components), name);
         var->data.location = VERT_ATTRIB_GENERIC0 + loc;
      } else {
         const unsigned loc = air_varying_location(t, a->semantic ? a->semantic : a->arg_name, ~0ull);
         var = nir_variable_create(t->nir, nir_var_shader_in, glsl_vector_type(base, ty.components), name);
         var->data.location = VARYING_SLOT_VAR0 + loc;
         var->data.interpolation = base != GLSL_TYPE_FLOAT || a->flat ? INTERP_MODE_FLAT :
                                   a->no_perspective ? INTERP_MODE_NOPERSPECTIVE : INTERP_MODE_SMOOTH;
         var->data.centroid = a->centroid;
         var->data.sample = a->at_sample;
         if (a->at_sample) {
            t->fragment_flags |= NVMTL_AIR_NIR_FS_PER_SAMPLE;
            t->nir->info.fs.uses_sample_shading = true;   /* as spirv_to_nir marks a Sample input: shaded per sample */
         }
      }
      air_set(t, a->param, air_io_narrow(b, nir_load_var(b, var), &ty), AIR_VALUE, 0);
      return true;
   }
   if (fs && !strcmp(k, "air.render_target") && (t->req->flags & NVMTL_AIR_NIR_COLOR_INPUTS)) {
      /* [[color(n)]] read, framebuffer fetch (version 6), as the translator's stage-input pass reads it
       * (passes/stage_input/mod.rs, resources/collapse.rs adapt_input_attachment_read): an input attachment (SubpassData,
       * not multisampled) at set 3, binding 192 + n, InputAttachmentIndex n, read once at the entry with OpImageRead at
       * offset (0, 0) as a vec4 of 32-bit floats (for a float or a half input) or of unsigned 32-bit integers (LLVM's
       * integers are unsigned there), then cut to the argument's components and narrowed to a half exactly. The NIR is
       * what spirv_to_nir and vk_nir_lower_input_attachment_loads make of that, so NVK lowers it as it lowers the
       * SPIR-V road's. Every one declared is in result.color_inputs, used or not, as the module's decorations are. */
      const int present = air_fc_arg_present(t, a);
      if (present < 0)
         unsupported(t, "the [[color(n)]] input %s exists only under a function constant the request does not give", name);
      if (!present) {
         /* the translator's specialization drops it (function_constant_disabled: no input attachment, no binding), and
          * what reads it is folded away under the same constant: zeros, nothing declared, as for a stage input */
         if (air_is_aggregate(lty))
            unsupported(t, "the [[color(n)]] input %s of type %s", name, a->type_name ? a->type_name : "?");
         const struct air_type zt = air_type_of(t, lty);
         if (zt.is_pointer || zt.components > 4)
            unsupported(t, "the [[color(n)]] input %s of type %s", name, a->type_name ? a->type_name : "?");
         air_set(t, a->param, nir_imm_zero(b, zt.components, zt.bits), AIR_VALUE, 0);
         return true;
      }
      if (a->rt_unknown)
         unsupported(t, "the [[color(n)]] input %s's n is %s, which depends on a function constant %s", name, a->rt_unknown,
                     air_has_fc_values(t) ? "the request does not give" : "(the request has no function-constant values)");
      if (a->rt_index >= 8)
         unsupported(t, "a [[color(%llu)]] input", (unsigned long long)a->rt_index);
      if (t->a8_targets >> a->rt_index & 1)
         unsupported(t, "a [[color(%llu)]] read of an A8Unorm attachment (the SPIR-V road remaps it)", (unsigned long long)a->rt_index);
      if (air_is_aggregate(lty))
         unsupported(t, "the [[color(n)]] input %s of type %s", name, a->type_name ? a->type_name : "?");
      const struct air_type ty = air_type_of(t, lty);
      if (ty.is_pointer || ty.components > 4 || (ty.is_float ? ty.bits != 16 && ty.bits != 32 : ty.bits != 32))
         unsupported(t, "the [[color(n)]] input %s of type %s (the translator reads 32-bit floats or integers, and halves)",
                     name, a->type_name ? a->type_name : "?");
      const unsigned n = (unsigned)a->rt_index;
      const enum glsl_base_type base = ty.is_float ? GLSL_TYPE_FLOAT : GLSL_TYPE_UINT;
      if (t->req->flags & NVMTL_AIR_NIR_FETCH_COPY) {
         /* round 19 (version 13): fetch emulated by copies, as nvmtl_fetch_copy.h rewrites the SPIR-V road's read: the
          * subpass image becomes a sampled 2D image of the same component type at the same set and binding (no input
          * attachment index), and its read an OpImageFetch at OpConvertFToS of FragCoord.xy, Lod 0, which is what
          * spirv_to_nir makes a txf of */
         nir_variable *var = nir_variable_create(t->nir, nir_var_uniform, glsl_texture_type(GLSL_SAMPLER_DIM_2D, false, base), name);
         var->data.descriptor_set = NVMTL_AIR_NIR_FETCH_SET;
         var->data.binding = NVMTL_AIR_NIR_FETCH_BINDING + n;
         nir_def *fc = air_sysval(t, SYSTEM_VALUE_FRAG_COORD, glsl_vec_type(4));
         nir_def *coord = nir_f2i32(b, nir_channels(b, fc, 0x3));
         nir_def *v = nir_txf(b, coord, .lod = nir_imm_int(b, 0), .texture_deref = nir_build_deref_var(b, var),
                              .dim = GLSL_SAMPLER_DIM_2D, .dest_type = ty.is_float ? nir_type_float32 : nir_type_uint32);
         if (ty.components < 4)
            v = nir_trim_vector(b, v, ty.components);
         if (ty.is_float && ty.bits == 16)
            v = air_f2f16(b, v);
         t->color_inputs |= 1u << n;
         air_set(t, a->param, v, AIR_VALUE, 0);
         return true;
      }
      nir_variable *var = nir_variable_create(t->nir, nir_var_image, glsl_image_type(GLSL_SAMPLER_DIM_SUBPASS, false, base), name);
      var->data.descriptor_set = NVMTL_AIR_NIR_FETCH_SET;
      var->data.binding = NVMTL_AIR_NIR_FETCH_BINDING + n;
      var->data.index = n;
      var->data.image.format = PIPE_FORMAT_NONE;
      nir_def *v = nir_image_deref_input_attachment_load(b, 4, 32, &nir_build_deref_var(b, var)->def, nir_imm_ivec2(b, 0, 0),
                                                         nir_undef(b, 1, 32), nir_imm_int(b, 0),
                                                         .image_dim = GLSL_SAMPLER_DIM_SUBPASS, .image_array = false,
                                                         .dest_type = ty.is_float ? nir_type_float32 : nir_type_uint32,
                                                         .base = n, .range = 1);
      if (ty.components < 4)
         v = nir_trim_vector(b, v, ty.components);
      if (ty.is_float && ty.bits == 16)
         v = air_f2f16(b, v);
      t->color_inputs |= 1u << n;
      air_set(t, a->param, v, AIR_VALUE, 0);
      return true;
   }
   static const struct {
      unsigned stage;
      const char *kind;
      gl_system_value sv;
      unsigned components;
      bool is_bool, is_float;
   } builtins[] = {
      { NVMTL_AIR_NIR_STAGE_VERTEX, "air.vertex_id", SYSTEM_VALUE_VERTEX_ID, 1 },
      { NVMTL_AIR_NIR_STAGE_VERTEX, "air.instance_id", SYSTEM_VALUE_INSTANCE_INDEX, 1 },
      { NVMTL_AIR_NIR_STAGE_VERTEX, "air.base_vertex", SYSTEM_VALUE_FIRST_VERTEX, 1 },   /* Vulkan's BaseVertex */
      { NVMTL_AIR_NIR_STAGE_VERTEX, "air.base_instance", SYSTEM_VALUE_BASE_INSTANCE, 1 },
      { NVMTL_AIR_NIR_STAGE_FRAGMENT, "air.position", SYSTEM_VALUE_FRAG_COORD, 4, false, true },
      { NVMTL_AIR_NIR_STAGE_FRAGMENT, "air.front_facing", SYSTEM_VALUE_FRONT_FACE, 1, true },
      { NVMTL_AIR_NIR_STAGE_FRAGMENT, "air.point_coord", SYSTEM_VALUE_POINT_COORD, 2, false, true },
      { NVMTL_AIR_NIR_STAGE_FRAGMENT, "air.sample_id", SYSTEM_VALUE_SAMPLE_ID, 1 },
      { NVMTL_AIR_NIR_STAGE_FRAGMENT, "air.sample_mask_in", SYSTEM_VALUE_SAMPLE_MASK_IN, 1 },
      { NVMTL_AIR_NIR_STAGE_FRAGMENT, "air.render_target_array_index", SYSTEM_VALUE_LAYER_ID, 1 },
   };
   for (unsigned j = 0; j < ARRAY_SIZE(builtins); j++) {
      if (builtins[j].stage != t->stage || strcmp(builtins[j].kind, k))
         continue;
      if (air_is_aggregate(lty))
         unsupported(t, "%s as an aggregate", k);
      struct air_type ty = air_type_of(t, lty);
      if (ty.is_pointer || ty.is_float != builtins[j].is_float || ty.components > builtins[j].components ||
          (builtins[j].is_float && ty.components != builtins[j].components))
         unsupported(t, "%s of type %s", k, a->type_name ? a->type_name : "?");
      const struct glsl_type *gt = builtins[j].is_bool ? glsl_bool_type() :
                                   builtins[j].is_float ? glsl_vec_type(builtins[j].components) :
                                   builtins[j].sv == SYSTEM_VALUE_SAMPLE_MASK_IN ? glsl_int_type() : glsl_uint_type();
      nir_def *v = air_sysval(t, builtins[j].sv, gt);
      if (builtins[j].sv == SYSTEM_VALUE_SAMPLE_ID) {
         /* spirv_to_nir marks a module with a SampleId in its interface as shaded per sample (NVK then runs it once
          * per sample, minSampleShading 1); the road's NIR did not, and [[sample_id]] read 0 in one invocation per pixel */
         t->fragment_flags |= NVMTL_AIR_NIR_FS_PER_SAMPLE;
         t->nir->info.fs.uses_sample_shading = true;
      }
      if (ty.components < v->num_components)
         v = nir_trim_vector(b, v, ty.components);
      air_set(t, a->param, air_io_narrow(b, v, &ty), AIR_VALUE, 0);
      (void)i;
      return true;
   }
   return false;
}

/* A vertex or fragment function's return value: one output variable per member its outputs node describes */
static void
air_bind_outputs(struct air_tr *t)
{
   const bool vs = t->stage == NVMTL_AIR_NIR_STAGE_VERTEX;
   LLVMTypeRef rty = L.LLVMGetReturnType(L.LLVMGlobalGetValueType(t->function));
   LLVMValueRef *nodes = NULL;
   const unsigned n = t->outputs_node && L.LLVMIsAMDNode(t->outputs_node) ? air_md_operands(t->outputs_node, &nodes, t->mem) : 0;
   const bool is_struct = L.LLVMGetTypeKind(rty) == TY_STRUCT;
   const unsigned members = L.LLVMGetTypeKind(rty) == TY_VOID ? 0 : is_struct ? L.LLVMCountStructElementTypes(rty) : 1;
   if (members != n)
      unsupported(t, "a return value of %u members that its metadata describes as %u outputs", members, n);
   t->outputs = rzalloc_array(t->mem, struct air_output, n + 1);
   t->num_outputs = n;
   for (unsigned i = 0; i < n; i++) {
      LLVMValueRef *ops;
      unsigned count = air_md_operands(nodes[i], &ops, t->mem);
      const char *kind = count ? air_md_string(ops[0]) : NULL;
      if (!kind)
         air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "output %u of the function has malformed metadata", i);
      /* an output that exists only when a function constant is true: {"air.function_constant", {gate}, kind, ...}; the
       * request's values say whether it does (the translator drops one whose constant is false) */
      if (!strcmp(kind, "air.function_constant")) {
         const struct air_arg gate = { .fc_node = count > 1 ? ops[1] : NULL };
         const char *inner = count > 2 ? air_md_string(ops[2]) : NULL;
         if (!inner || !gate.fc_node)
            air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "output %u of the function has malformed metadata", i);
         const int present = air_fc_arg_present(t, &gate);
         if (present < 0)
            unsupported(t, "the %s output %s exists only under a function constant the request does not give",
                        vs ? "vertex" : "fragment", inner);
         if (!present) {
            t->outputs[i].dropped = true;
            continue;
         }
         ops += 2;
         count -= 2;
         kind = inner;
      }
      const char *semantic = NULL, *type_name = NULL, *name = NULL, *qualifier = NULL;
      uint64_t location = ~0ull, clip = 0, rt = ~0ull, rt_index = 0;
      unsigned first = 1;
      if (!strcmp(kind, "air.vertex_output") && count > 1 && air_md_string(ops[1]) && strncmp(air_md_string(ops[1]), "air.", 4))
         semantic = air_md_string(ops[first++]);
      if (!strcmp(kind, "air.render_target")) {
         /* {"air.render_target", n, [index,] ...}: n a literal, or a global Apple's compiler computes from function
          * constants ([[color(expr)]]), which the static initializer filled; the dual-source index is there or not */
         if (count < 2)
            air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "colour output %u has malformed metadata", i);
         if (!air_md_int(ops[1], &rt)) {
            LLVMValueRef g = ops[1];
            while (g && L.LLVMIsAConstantExpr(g))
               g = L.LLVMGetOperand(g, 0);
            LLVMValueRef init = g && L.LLVMIsAGlobalVariable(g) && L.LLVMIsGlobalConstant(g) && !L.LLVMIsExternallyInitialized(g)
                                ? L.LLVMGetInitializer(g) : NULL;
            if (!init || !L.LLVMIsAConstantInt(init))
               unsupported(t, "colour output %u's [[color(n)]] is %s, which depends on a function constant %s", i,
                           g ? air_name(g, NULL) : "(?)", air_has_fc_values(t) ? "the request does not give" :
                           "(the request has no function-constant values)");
            rt = L.LLVMConstIntGetZExtValue(init);
         }
         first = 2;
         if (count >= 3 && air_md_int(ops[2], &rt_index))
            first = 3;
      }
      for (unsigned k = first; k + 1 < count; k++) {
         const char *key = air_md_string(ops[k]);
         if (!key)
            continue;
         if (!strcmp(key, "air.arg_type_name"))
            type_name = air_md_string(ops[k + 1]);
         else if (!strcmp(key, "air.arg_name"))
            name = air_md_string(ops[k + 1]);
         else if (!strcmp(key, "air.depth_qualifier"))
            qualifier = air_md_string(ops[k + 1]);
         else if (!strcmp(key, "air.location_index"))
            air_md_int(ops[k + 1], &location);
         else if (!strcmp(key, "air.clip_distance_array_size"))
            air_md_int(ops[k + 1], &clip);
      }
      LLVMTypeRef ety = is_struct ? L.LLVMStructGetTypeAtIndex(rty, i) : rty;
      struct air_output *o = &t->outputs[i];
      const char *vname = name ? name : kind;
      if (vs && !strcmp(kind, "air.clip_distance")) {
         uint64_t len = L.LLVMGetTypeKind(ety) == TY_ARRAY ? L.LLVMGetArrayLength2(ety) : 1;
         LLVMTypeRef el = L.LLVMGetTypeKind(ety) == TY_ARRAY ? L.LLVMGetElementType(ety) : ety;
         if (L.LLVMGetTypeKind(el) != TY_FLOAT || !len || len > 8 || (clip && clip != len))
            unsupported(t, "clip distances of this type (%s)", type_name ? type_name : "?");
         o->array = L.LLVMGetTypeKind(ety) == TY_ARRAY ? (unsigned)len : 0;
         o->base = GLSL_TYPE_FLOAT;
         o->components = 1;
         o->var = nir_variable_create(t->nir, nir_var_shader_out, glsl_array_type(glsl_float_type(), (unsigned)len, 0), vname);
         o->var->data.location = VARYING_SLOT_CLIP_DIST0;
         o->var->data.compact = true;
         t->nir->info.clip_distance_array_size = (unsigned)len;
         if (!o->array)
            o->array = 1;   /* a single float: element 0 */
         continue;
      }
      if (air_is_aggregate(ety))
         unsupported(t, "the output %s of type %s (more than one Location)", vname, type_name ? type_name : "?");
      struct air_type ty = air_type_of(t, ety);
      if (ty.is_pointer || ty.components > 4 || ty.bits > 32)
         unsupported(t, "the output %s of type %s", vname, type_name ? type_name : "?");
      o->base = air_io_base(&ty, type_name);
      o->components = ty.components;
      int slot = -1;
      if (vs) {
         if (!strcmp(kind, "air.position") && ty.is_float && ty.components == 4)
            slot = VARYING_SLOT_POS;
         else if (!strcmp(kind, "air.point_size") && ty.is_float && ty.components == 1)
            slot = VARYING_SLOT_PSIZ;
         else if (!strcmp(kind, "air.render_target_array_index") && !ty.is_float && ty.components == 1)
            slot = VARYING_SLOT_LAYER;
         else if (!strcmp(kind, "air.viewport_array_index") && !ty.is_float && ty.components == 1)
            slot = VARYING_SLOT_VIEWPORT;
         else if (!strcmp(kind, "air.vertex_output"))
            slot = VARYING_SLOT_VAR0 + air_varying_location(t, semantic ? semantic : name, location);
         else
            unsupported(t, "the vertex output %s (%s)", kind, type_name ? type_name : "?");
         /* round 19: an amplified pipeline's vertex stage, as the plugin refuses the SPIR-V road's (nvmtl_multiview.h
          * nvmtl_mv_vertex_refusal of the module's BuiltIn Layer or ViewportIndex) */
         if (slot == VARYING_SLOT_LAYER && air_amplification_count(t) > 1)
            unsupported(t, "the vertex shader writes the render target array index, which Vulkan forbids under multiview");
         if (slot == VARYING_SLOT_VIEWPORT && air_amplification_count(t) > 1)
            unsupported(t, "the vertex shader writes the viewport array index, which Vulkan forbids under multiview");
      } else {
         if (!strcmp(kind, "air.render_target")) {
            if (rt >= 8)
               unsupported(t, "[[color(%llu)]]", (unsigned long long)rt);
            /* [[color(0), index(1)]]: the second source of a dual-source blend, Location 0 Index 1, as the translator
             * decorates it (meta: render_target_dual_members, an index operand of literal 1); version 8 */
            if (rt_index > 1 || (rt_index && rt))
               unsupported(t, "a dual-source colour output ([[color(%llu), index(%llu)]])", (unsigned long long)rt,
                           (unsigned long long)rt_index);
            if (rt_index) {
               if (t->fragment_flags & NVMTL_AIR_NIR_FS_DUAL_SOURCE)
                  unsupported(t, "two outputs of [[color(0), index(1)]]");
               t->fragment_flags |= NVMTL_AIR_NIR_FS_DUAL_SOURCE;
            } else {
               if (t->color_outputs & (1u << rt))
                  unsupported(t, "two outputs of [[color(%llu)]]", (unsigned long long)rt);
               t->color_outputs |= 1u << rt;
            }
            slot = FRAG_RESULT_DATA0 + (int)rt;
         } else if (!strcmp(kind, "air.depth") && ty.is_float && ty.components == 1) {
            slot = FRAG_RESULT_DEPTH;
            t->fragment_flags |= NVMTL_AIR_NIR_FS_DEPTH;
            t->nir->info.fs.depth_layout = !qualifier || !strcmp(qualifier, "air.any") ? FRAG_DEPTH_LAYOUT_ANY :
                                           !strcmp(qualifier, "air.greater") ? FRAG_DEPTH_LAYOUT_GREATER :
                                           !strcmp(qualifier, "air.less") ? FRAG_DEPTH_LAYOUT_LESS : FRAG_DEPTH_LAYOUT_ANY;
         } else if (!strcmp(kind, "air.sample_mask") && !ty.is_float && ty.components == 1) {
            slot = FRAG_RESULT_SAMPLE_MASK;
            t->fragment_flags |= NVMTL_AIR_NIR_FS_SAMPLE_MASK;
            t->nir->info.fs.sample_mask_out_declared = true;
            o->base = GLSL_TYPE_INT;
         } else if (!strcmp(kind, "air.stencil") && !ty.is_float && ty.components == 1 && ty.bits == 32 &&
                    (t->req->flags & NVMTL_AIR_NIR_STENCIL_EMU)) {
            /* Round 13: [[stencil]] as the translator lowers it for GPUs that cannot export stencil
             * (native/stencil_export.rs): the value is kept, and at each return the fragment is terminated when the
             * push constant at offset 160 is not 0 and the value has none of its bits; the plugin replays the draw once
             * with 0 and once per stencil write-mask bit (NVMTL_SEMU_DRAW). The translator lowers it only in a module
             * that has no push constants of its own: a fragment's are the sample positions, which this frontend does
             * not read. */
            if (t->fragment_flags & NVMTL_AIR_NIR_FS_STENCIL_EMU)
               unsupported(t, "two [[stencil]] outputs");
            t->fragment_flags |= NVMTL_AIR_NIR_FS_STENCIL_EMU;
            o->stencil = true;
            o->components = 1;
            continue;
         } else
            unsupported(t, "the fragment output %s (%s)", kind, type_name ? type_name : "?");
      }
      o->var = nir_variable_create(t->nir, nir_var_shader_out, glsl_vector_type(o->base, o->components), vname);
      o->var->data.location = slot;
      /* round 13: an output to an A8Unorm attachment (NVMTL_AIR_NIR_A8_TARGETS), not a dual source's second: a float4
       * (32-bit once widened, as the translator's output variable is) stores its alpha in every lane (a8_splat_alpha) */
      o->a8 = !vs && slot >= FRAG_RESULT_DATA0 && !rt_index && (t->a8_targets >> (slot - FRAG_RESULT_DATA0) & 1) &&
              o->base == GLSL_TYPE_FLOAT && o->components == 4;
      o->var->data.index = !vs && slot >= FRAG_RESULT_DATA0 && rt_index ? 1 : 0;
      if (!vs && o->base != GLSL_TYPE_FLOAT && slot >= FRAG_RESULT_DATA0)
         o->var->data.interpolation = INTERP_MODE_FLAT;
   }
}

/* At a return: each member of the value into its output */
static void
air_store_outputs(struct air_tr *t, LLVMValueRef value)
{
   nir_builder *b = &t->b;
   if (!t->num_outputs)
      return;
   struct air_val *v = air_get(t, value);
   const bool whole = L.LLVMGetTypeKind(L.LLVMTypeOf(value)) != TY_STRUCT;
   for (unsigned i = 0; i < t->num_outputs; i++) {
      struct air_output *o = &t->outputs[i];
      if (o->dropped)
         continue;
      struct air_val *e = whole ? v : (v->kind == AIR_AGGREGATE && i < v->num_elems) ? v->elems[i] : NULL;
      if (!e)
         unsupported(t, "a return value of another shape than the function's");
      if (o->array) {
         const bool single = o->array == 1 && e->kind != AIR_AGGREGATE;
         if (!single && (e->kind != AIR_AGGREGATE || e->num_elems != o->array))
            unsupported(t, "clip distances of another shape than declared");
         for (unsigned k = 0; k < o->array; k++) {
            struct air_val *c = single ? e : e->elems[k];
            if (c->kind != AIR_VALUE || !c->def)
               unsupported(t, "a clip distance that is not a value");
            nir_store_deref(b, nir_build_deref_array_imm(b, nir_build_deref_var(b, o->var), k),
                            air_io_widen(b, c->def, GLSL_TYPE_FLOAT), 1);
         }
         continue;
      }
      if (e->kind != AIR_VALUE || !e->def || e->def->num_components != o->components)
         unsupported(t, "an output that is not a value of its type");
      if (o->stencil) {
         /* round 13: terminated unless (value & bit) or no bit is pushed (stencil_export.rs, an OpKill at the return) */
         nir_def *bit = nir_load_push_constant(b, 1, 32, nir_imm_int(b, 0), .base = NVMTL_AIR_NIR_STENCIL_EMU_OFFSET,
                                               .range = 4);
         nir_def *missing = nir_ieq_imm(b, nir_iand(b, e->def, bit), 0);
         nir_terminate_if(b, nir_iand(b, missing, nir_ine_imm(b, bit, 0)));
         continue;
      }
      nir_def *w = air_io_widen(b, e->def, o->base);
      if (o->a8)
         w = nir_swizzle(b, w, (unsigned[]){ 3, 3, 3, 3 }, 4);
      nir_store_var(b, o->var, w, BITFIELD_MASK(o->components));
   }
}

/* Whether v depends on data read from memory or a texture (a load, a texture read, an atomic, a call that is not math),
 * as opposed to constants, arguments (built-ins, stage inputs, buffer pointers) and arithmetic on them: the
 * translator's test (translator/wrapper/src/buffer_addresses.rs data_dependent). insts holds the function's
 * instructions; out of budget is taken as data. */
static bool air_starts(const char *s, const char *prefix);

static bool
air_data_dependent(struct air_tr *t, struct set *insts, struct set *seen, LLVMValueRef v, unsigned *budget)
{
   if (v && t->dd_sources && _mesa_set_search(t->dd_sources, v))
      return true;   /* a kernel's grid position: the translator adds the dispatch's push constants to it */
   if (!v || !_mesa_set_search(insts, v) || _mesa_set_search(seen, v))
      return false;
   _mesa_set_add(seen, v);
   if (!*budget)
      return true;
   (*budget)--;
   switch (L.LLVMGetInstructionOpcode(v)) {
   case OP_LOAD:
      return true;
   case OP_CALL: {
      LLVMValueRef callee = L.LLVMGetCalledValue(v);
      const char *name = callee && L.LLVMIsAFunction(callee) ? air_name(callee, NULL) : "";
      if (strstr(name, "texture") || strstr(name, "atomic") || strstr(name, "sample") || strstr(name, "gather") ||
          (!air_starts(name, "air.") && !air_starts(name, "llvm.")))
         return true;
      for (unsigned i = 0; i < L.LLVMGetNumArgOperands(v); i++)
         if (air_data_dependent(t, insts, seen, L.LLVMGetOperand(v, i), budget))
            return true;
      return false;
   }
   default:
      for (int i = 0; i < L.LLVMGetNumOperands(v); i++)
         if (air_data_dependent(t, insts, seen, L.LLVMGetOperand(v, i), budget))
            return true;
      return false;
   }
}

/* round 18 (air_k18_*, after the translator's text reading they need): the module as the translator folds its
 * function constants */
static struct air_k18 *air_k18_build(struct air_tr *t, LLVMValueRef entry);
static bool air_k18_live_fn(const struct air_tr *t, LLVMValueRef fn);
static bool air_k18_live_block(const struct air_tr *t, LLVMBasicBlockRef bb);
static LLVMBasicBlockRef air_k18_one(const struct air_tr *t, LLVMValueRef term);
static bool air_k18_incoming(const struct air_tr *t, LLVMBasicBlockRef from, LLVMBasicBlockRef to);
static unsigned air_k18_succs(const struct air_tr *t, LLVMValueRef term, LLVMBasicBlockRef *out, unsigned max);
static bool air_k18_on_literal(const struct air_tr *t, LLVMValueRef term);
static LLVMValueRef air_k18_value(const struct air_tr *t, LLVMValueRef v, bool *literal);
static int air_k23_k18_int(const struct air_tr *t, LLVMValueRef v, uint64_t *out, LLVMValueRef *local);
static bool air_k18_one_block(const struct air_tr *t, LLVMValueRef fn);
static int air_k18_gate(struct air_tr *t, LLVMValueRef node);
static const struct air_k18_def *air_k18_defuse(const struct air_tr *t, LLVMValueRef user, unsigned op);
static void air_k18_add_zero(struct air_tr *t, LLVMValueRef param);
static bool air_k18_alias_masks(struct air_tr *t, struct hash_table *ptr);
struct k21_fn;
static struct k21_fn *air_k21_build(struct air_tr *t, LLVMValueRef fn);
static bool air_k21_folds_up(struct air_tr *t, const struct k21_fn *f, LLVMValueRef call, LLVMValueRef entry,
                             LLVMValueRef *up, unsigned nup, unsigned *budget);

/* ---- round 9: the buffers to ask the translator about, on the module as the request gives it ------------------------ */

/* The translator reads the module as the request gives it: without LLVM's inliner and SROA, a value a GL program keeps
 * in a local variable is a load in its module, an internal function's parameter the caller's value, and a pointer
 * stored in a local variable the one stored (inline_and_forward_object_fields). Its wrapper keeps a buffer a
 * storage-buffer descriptor when an access chain indexes it with a value that depends on a load from anything but an
 * Input variable, an image read or a call (buffer_addresses.rs data_dependent, 96 values deep). So the buffers asked
 * about (air_descriptor_candidates) are those a GEP anywhere in the module indexes with a value this counts as data, on
 * that module: a load, a call other than an llvm intrinsic, a phi (the translator may carry it in a variable), a
 * parameter of a function other than the entry, an entry argument the translator reads from memory (dd_sources), or
 * anything more than 24 values deep. This asks about every buffer the translator keeps, and about some it does not. */
struct air_pre {
   struct air_tr *t;
   struct set *insts;            /* every instruction of every function */
   struct hash_table *params;    /* a parameter of a function other than the entry -> (void *)1 */
   struct set *sources;          /* entry parameters the translator reads from memory */
   struct hash_table *ptr;       /* a pointer value -> the buffers (by index) it may point into, a uint32_t mask */
   struct hash_table *held;      /* an alloca -> the buffers of the pointers stored in it */
};

static uint32_t
air_pre_mask(struct hash_table *h, LLVMValueRef v)
{
   struct hash_entry *e = v ? _mesa_hash_table_search(h, v) : NULL;
   return e ? (uint32_t)(uintptr_t)e->data : 0;
}

static bool
air_pre_or(struct hash_table *h, LLVMValueRef v, uint32_t m)
{
   if (!v || !m)
      return false;
   const uint32_t old = air_pre_mask(h, v);
   if ((old | m) == old)
      return false;
   _mesa_hash_table_insert(h, v, (void *)(uintptr_t)(old | m));
   return true;
}

/* the alloca a pointer into thread memory is derived from, or NULL */
static LLVMValueRef
air_pre_alloca(struct air_pre *p, LLVMValueRef v)
{
   for (unsigned d = 0; d < 32 && v && _mesa_set_search(p->insts, v); d++) {
      const int op = L.LLVMGetInstructionOpcode(v);
      if (op == OP_ALLOCA)
         return v;
      if (op != OP_GEP && op != OP_BITCAST && op != OP_ADDRSPACECAST)
         return NULL;
      v = L.LLVMGetOperand(v, 0);
   }
   return NULL;
}

static bool
air_pre_data(struct air_pre *p, LLVMValueRef v, unsigned *budget)
{
   bool literal;
   v = v ? air_k18_value(p->t, v, &literal) : NULL;   /* round 18: a folded value as the translator substitutes it */
   if (!v)
      return false;
   if (!*budget)
      return true;
   (*budget)--;
   if (_mesa_set_search(p->sources, v) || _mesa_hash_table_search(p->params, v))
      return true;
   if (!_mesa_set_search(p->insts, v))
      return false;   /* a constant, or an entry argument */
   switch (L.LLVMGetInstructionOpcode(v)) {
   case OP_LOAD: case OP_PHI:
      return true;
   case OP_CALL: {
      LLVMValueRef callee = L.LLVMGetCalledValue(v);
      if (!callee || !L.LLVMIsAFunction(callee) || !air_starts(air_name(callee, NULL), "llvm."))
         return true;
      for (unsigned i = 0; i < L.LLVMGetNumArgOperands(v); i++)
         if (air_pre_data(p, L.LLVMGetOperand(v, i), budget))
            return true;
      return false;
   }
   default:
      for (int i = 0; i < L.LLVMGetNumOperands(v); i++)
         if (air_pre_data(p, L.LLVMGetOperand(v, i), budget))
            return true;
      return false;
   }
}

/* Round 12: a value the translator's wrapper surely counts as data (buffer_addresses.rs data_dependent): computed by
 * integer arithmetic and conversions from a load through a buffer argument's pointer (never a local variable's), at
 * most depth values deep. Its module keeps that load an OpLoad of a StorageBuffer or PhysicalStorageBuffer pointer, which
 * is data whatever else the index reads (data_dependent either finds it or runs out of its budget, and both say data). */
static bool
air_pre_sure_data(struct air_pre *p, LLVMValueRef v, unsigned depth)
{
   bool literal;
   v = v ? air_k18_value(p->t, v, &literal) : NULL;   /* round 18 */
   if (!v || !depth || !_mesa_set_search(p->insts, v))
      return false;
   switch (L.LLVMGetInstructionOpcode(v)) {
   case OP_LOAD:
      return air_pre_mask(p->ptr, L.LLVMGetOperand(v, 0)) && !air_pre_alloca(p, L.LLVMGetOperand(v, 0));
   case OP_ZEXT: case OP_SEXT: case OP_TRUNC: case OP_ADD: case OP_SUB: case OP_MUL: case OP_SHL: case OP_LSHR:
   case OP_ASHR: case OP_AND: case OP_OR: case OP_XOR: case OP_UDIV: case OP_SDIV: case OP_UREM: case OP_SREM:
   case OP_EXTRACTELEMENT: case OP_FPTOUI: case OP_FPTOSI:
   /* round 22 (piece 3, the mesh pipeline's m2v_mesh_vs): an integer comparison and a select (the emitter's OpIEqual ...
    * and OpSelect, data_dependent following every IdRef operand: the condition and both values) */
   case OP_ICMP: case OP_SELECT:
      for (int i = 0; i < L.LLVMGetNumOperands(v); i++)
         if (air_pre_sure_data(p, L.LLVMGetOperand(v, i), depth - 1))
            return true;
      return false;
   default:
      return false;
   }
}

/* a load the kept buffer's module reads in 32-bit components: a 32-bit integer or float, or a vector of them */
static bool
air_type_words(LLVMTypeRef ty)
{
   if (L.LLVMGetTypeKind(ty) == TY_VECTOR)
      ty = L.LLVMGetElementType(ty);
   return L.LLVMGetTypeKind(ty) == TY_FLOAT || (L.LLVMGetTypeKind(ty) == TY_INTEGER && L.LLVMGetIntTypeWidth(ty) == 32);
}

/* a type whose scalars are all 32-bit integers or floats (vectors, arrays and structures of them) */
static bool
air_type_all_words(LLVMTypeRef ty, unsigned depth)
{
   if (depth > 8)
      return false;
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_FLOAT: return true;
   case TY_INTEGER: return L.LLVMGetIntTypeWidth(ty) == 32;
   case TY_VECTOR: case TY_ARRAY: return air_type_all_words(L.LLVMGetElementType(ty), depth + 1);
   case TY_STRUCT:
      for (unsigned i = 0; i < L.LLVMCountStructElementTypes(ty); i++)
         if (!air_type_all_words(L.LLVMStructGetTypeAtIndex(ty, i), depth + 1))
            return false;
      return L.LLVMCountStructElementTypes(ty) > 0;
   default: return false;
   }
}

/* the buffer argument v is a cast of (or itself), or 0 */
static uint32_t
air_pre_direct(struct air_pre *p, LLVMValueRef v, uint32_t nbufs)
{
   for (unsigned d = 0; d < 32 && v && _mesa_set_search(p->insts, v); d++) {
      const int op = L.LLVMGetInstructionOpcode(v);
      if (op != OP_BITCAST && op != OP_ADDRSPACECAST)
         return 0;
      v = L.LLVMGetOperand(v, 0);
   }
   const uint32_t m = air_pre_mask(p->ptr, v) & nbufs;
   return m && !(m & (m - 1)) && !_mesa_set_search(p->insts, v) ? m : 0;
}

/* Round 22 (piece 3): a load the translator's raw form reads out of 32-bit words. infer_raw_buffer_params
 * (ir/raw_buffer.rs) makes a buffer argument raw (byte_reinterpret_roots) when a load of a type other than i8 reads
 * through a byte GEP of it (byte_gep_aliases: an i8 GEP of the argument, through identity pointer casts); the raw form
 * is the word array struct { uint[] } whatever its loads, and reads such a value from the words that hold it. The road
 * reads its 16- and 32-bit components from the descriptor itself, checked component by component against the range
 * rounded up to 4 bytes (air_ssbo_deref): the same bytes. Here: a load of 16- or 32-bit components (half, i16, float,
 * i32, vectors of them; never i8, never 64 bits) whose address is, through casts, an i8 GEP of the argument itself */
static bool
air_pre_byte_view_load(struct air_pre *p, LLVMValueRef load, uint32_t nbufs)
{
   LLVMTypeRef ty = L.LLVMTypeOf(load);
   if (L.LLVMGetTypeKind(ty) == TY_VECTOR)
      ty = L.LLVMGetElementType(ty);
   const unsigned k = L.LLVMGetTypeKind(ty);
   if (!(k == TY_HALF || k == TY_FLOAT || (k == TY_INTEGER && (L.LLVMGetIntTypeWidth(ty) == 16 ||
                                                                L.LLVMGetIntTypeWidth(ty) == 32))))
      return false;
   LLVMValueRef a = L.LLVMGetOperand(load, 0);
   for (unsigned d = 0; d < 32 && a && _mesa_set_search(p->insts, a); d++) {
      const int op = L.LLVMGetInstructionOpcode(a);
      if (op == OP_BITCAST || op == OP_ADDRSPACECAST) {
         a = L.LLVMGetOperand(a, 0);
         continue;
      }
      if (op != OP_GEP)
         return false;
      LLVMTypeRef et = L.LLVMGetGEPSourceElementType(a);
      return L.LLVMGetTypeKind(et) == TY_INTEGER && L.LLVMGetIntTypeWidth(et) == 8 &&
             air_pre_direct(p, L.LLVMGetOperand(a, 0), nbufs) != 0;
   }
   return false;
}


/* ---- round 16: the translator's kept-buffer decision, ported part by part ---------------------------------------------
 *
 * The translator's wrapper keeps a buffer a storage-buffer descriptor when an access chain rooted at its StorageBuffer
 * variable has an index data_dependent calls data (translator/wrapper/src/buffer_addresses.rs: an OpLoad of anything
 * but an Input variable, an image read, sample or gather, an atomic load, an OpFunctionCall, or more than 96 distinct ids
 * reached through the index's IdRef operands, OpPhi values followed, `seen` and the budget shared by one chain's
 * indices), the root's block holds a runtime array and its pointers have no other use. Such a buffer with no index that
 * reaches data is not kept, whatever its block and its other uses. A part decides a buffer only where every construct
 * its verdict depends on is one the part has ported; the function is decided only when every buffer it asks about is
 * (air_bind_arguments); anything else keeps the translator's module (descriptor_wanted), as before.
 *
 * Part 1 (w20/port-order.md): the index as the translator's emitter makes it, in a module the translator leaves in one
 * block. Its CFG side: a function of one block is never constructed (native/rewrites.rs construct_cfg_functions_module
 * drops every function_is_already_structured one from the selection, so no relooper or reloop_nest spills its values
 * into Function variables), and the control flow the emitter and the passes add for the constructs admitted here is
 * structured (OpSelectionMerge: emitter/memory/store.rs guarded stores, pointers/raw_select.rs, memory/device_addr.rs;
 * passes/air_calls/block_split.rs only for ray queries, imageblock copies and agx masks, which are refused below). Every
 * internal function is one block too, so inline_all_emitted_helpers' splice keeps one block. Its data side, the
 * values an index may be built of and what the emitter makes of each:
 * - a constant: an OpConstant or OpUndef, a global id (counted, not followed);
 * - [[vertex_id]], [[instance_id]] (passes/stage_input/mod.rs: an OpLoad of the VertexIndex or InstanceIndex Input
 *   variable, then an OpUConvert to the parameter's type: ParamBinding::LoadVar / LoadVarConverted,
 *   passes/resources/collapse.rs), a fragment's [[position]] (FragCoord, LoadVar) and its non-interpolant inputs
 *   (role "varying": LoadVar, LoadVarConverted, LoadVarBoolFromUint): an OpLoad of an Input variable, not data, and
 *   data_dependent does not follow its pointer;
 * - a helper's parameter: the caller's argument once inline_all_emitted_helpers splices the helper, an
 *   OpFunctionParameter (not an instruction of the body: not data) where it does not; then the buffer's pointer is an
 *   OpFunctionCall operand, a bad use, and the buffer is not kept either way;
 * - integer and floating-point arithmetic, conversions, extractelement of a constant lane, freeze, and the AIR math
 *   calls lowered to one GLSL.std.450 OpExtInst (passes/air_calls/mod.rs glsl_extinst: floor, fmin, fmax) or to an
 *   OpConvert* (passes/air_calls/conversions.rs lower_convert_narrow; passes/finalize.rs adds OpIsNan and an OpSelect
 *   of a constant for a float-to-integer one): instructions data_dependent follows, none a load or a call.
 * A load (of a buffer, a local or a global), a phi, a select, any other call or value is not ported: not decided.
 * The budget: every ported value is at most K16_INST_IDS ids besides its operands (the most any of their lowerings
 * adds: a float-to-integer conversion's OpConvertFToS, OpIsNan, OpSelect and its 0; a signed integer op's two
 * operand bitcasts, the op and its result's bitcast, emitter/ops/binary_ops.rs emit_signed_binary_int_op_resolved; a
 * narrow shift's mask; one instruction for the float ops of up to 4 lanes, emit_binary_float_op_resolved, the
 * extracts and the OpExtInst ones), a stage input K16_INPUT_IDS (the load, its conversion, a bool's 0), a constant
 * one, the extended-instruction-set import one, and every GEP of the chain K16_GEP_IDS + K16_INDEX_IDS per index (the
 * block's member index, the chain's constants, the linearized or raw-word index arithmetic:
 * pointers/gep_linearize.rs, memory/word_access.rs); a chain whose bound passes 96 is not decided. A value of more than
 * 4 lanes (lowered lane by lane), of bfloat or double, is not ported. */
#define K16_INST_IDS 4
#define K16_INPUT_IDS 5
#define K16_GEP_IDS 6
#define K16_INDEX_IDS 4
#define K16_BUDGET 96
#define K16_MAX_VALUES 64

struct air_k16 {
   struct air_pre *p;
   LLVMValueRef entry;
   bool phis;                   /* part 2: the entry's phis are OpPhi (its structured plan admitted), followed */
   struct set *inputs;          /* entry parameters the translator reads with an OpLoad of an Input variable */
   struct hash_table *calls;    /* a defined function other than the entry -> struct util_dynarray of its call sites */
   struct hash_table *param_of; /* a helper's parameter -> (its index + 1) */
   struct hash_table *param_fn; /* a helper's parameter -> its function */
   struct set *raw;             /* round 22, part 1c: the raw cursors' phis and selects ported (air_k22_cursor) */
   bool bottom;                 /* round 23, piece 4: air_k22_sure asked for forward_eval's Bottom alone (stage inputs too) */
   struct set *dead23;          /* round 23, piece 4: the blocks prune_constant_cfg surely drops (air_k23_dead) */
};

static unsigned air_k16_carry(const struct air_tr *t, LLVMValueRef phi);
static bool air_k23_dead(struct air_k16 *k, LLVMBasicBlockRef b);
static bool air_k16_boundary(const struct air_tr *t, LLVMValueRef phi);

/* the AIR math calls part 1 ports: one OpExtInst or one conversion (the narrow and bfloat float formats excepted) */
static bool
air_k16_call_ok(const char *name)
{
   if (strstr(name, "bf16") || strstr(name, "f8"))
      return false;
   return air_starts(name, "air.convert.") || air_starts(name, "air.fast_floor.") || air_starts(name, "air.floor.") ||
          air_starts(name, "air.fast_fmin.") || air_starts(name, "air.fast_fmax.") || air_starts(name, "air.fmin.") ||
          air_starts(name, "air.fmax.");
}

/* the types part 1 ports a value of: a scalar or a vector of up to 4 lanes of integers of up to 64 bits, half or float */
static bool
air_k16_type_ok(LLVMTypeRef ty)
{
   if (L.LLVMGetTypeKind(ty) == TY_VECTOR) {
      if (L.LLVMGetVectorSize(ty) > 4)
         return false;
      ty = L.LLVMGetElementType(ty);
   }
   const int kind = L.LLVMGetTypeKind(ty);
   return kind == TY_HALF || kind == TY_FLOAT || (kind == TY_INTEGER && L.LLVMGetIntTypeWidth(ty) <= 64);
}

/* round 22, part 1c: an aggregate an insertvalue makes that part 1 walks: a structure or an array of at most 16 members,
 * each of a type air_k16_type_ok takes or such an aggregate (no pointer, no bfloat or double) */
static bool
air_k22_agg_ok(LLVMTypeRef ty, unsigned depth)
{
   const int kind = L.LLVMGetTypeKind(ty);
   if (depth > 4 || (kind != TY_STRUCT && kind != TY_ARRAY))
      return false;
   const uint64_t n = kind == TY_STRUCT ? L.LLVMCountStructElementTypes(ty) : L.LLVMGetArrayLength2(ty);
   if (!n || n > 16)
      return false;
   for (unsigned i = 0; i < (kind == TY_STRUCT ? n : 1); i++) {
      LLVMTypeRef e = kind == TY_STRUCT ? L.LLVMStructGetTypeAtIndex(ty, i) : L.LLVMGetElementType(ty);
      if (!air_k16_type_ok(e) && !air_k22_agg_ok(e, depth + 1))
         return false;
   }
   return true;
}

/* v as an index value of part 1: true when every value it is built of is ported (above), adding the ids its emission
 * may add to *ids; `seen` is the chain's, as data_dependent's */
static bool
air_k16_index(struct air_k16 *k, LLVMValueRef v, struct set *seen, unsigned *ids, unsigned depth)
{
   if (!v || depth > 32)
      return false;
   /* round 18: a value the translator's function-constant folding substituted: its literal (one OpConstant), or the
    * value a folded select chose */
   bool literal;
   LLVMValueRef folded = air_k18_value(k->p->t, v, &literal);
   if (literal) {
      *ids += 1;
      return true;
   }
   if (folded != v)
      return air_k16_index(k, folded, seen, ids, depth + 1);
   if (_mesa_set_search(seen, v))
      return true;
   _mesa_set_add(seen, v);
   if (seen->entries > K16_MAX_VALUES)
      return false;
   if (L.LLVMIsAConstantInt(v) || L.LLVMIsAConstantFP(v) || L.LLVMIsAUndefValue(v)) {
      *ids += 1;
      return true;
   }
   if (_mesa_set_search(k->inputs, v)) {
      *ids += K16_INPUT_IDS;
      return true;
   }
   struct hash_entry *pe = _mesa_hash_table_search(k->param_of, v);
   if (pe) {
      struct hash_entry *fe = _mesa_hash_table_search(k->param_fn, v);
      struct hash_entry *ce = fe ? _mesa_hash_table_search(k->calls, fe->data) : NULL;
      if (!ce)
         return false;   /* a helper nothing calls */
      const unsigned index = (unsigned)(uintptr_t)pe->data - 1;
      *ids += 1;         /* the OpFunctionParameter, where the helper is not spliced */
      util_dynarray_foreach((struct util_dynarray *)ce->data, LLVMValueRef, call) {
         if (index >= L.LLVMGetNumArgOperands(*call) || !air_k16_index(k, L.LLVMGetOperand(*call, index), seen, ids, depth + 1))
            return false;
      }
      return true;
   }
   if (!_mesa_set_search(k->p->insts, v))
      return false;   /* another entry argument, a global, a function, an aggregate constant */
   const int op = L.LLVMGetInstructionOpcode(v);
   if (!air_k16_type_ok(L.LLVMTypeOf(v)) && !(op == OP_INSERTVALUE && air_k22_agg_ok(L.LLVMTypeOf(v), 0)))
      return false;
   switch (op) {
   /* round 22, part 1c (RenderBox's Gradient::color, its stops' stride select(state & bit, 16, 36) from a field of the
    * ShaderState aggregate its caller built): an integer comparison and a select of values (the emitter's OpIEqual ...
    * and OpSelect; data_dependent follows every IdRef operand, the condition among them), an extractvalue of a constant
    * place (OpCompositeExtract: its composite operand followed, the whole aggregate walked here, a superset of the field
    * inline_one_call's resolve_inserted_object leaves) and an insertvalue (OpCompositeInsert: the object and the
    * composite) */
   case OP_ICMP: case OP_EXTRACTVALUE: case OP_INSERTVALUE:
      break;
   case OP_SELECT:
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(v)) == TY_POINTER)
         return false;
      break;
   case OP_ADD: case OP_SUB: case OP_MUL: case OP_SHL: case OP_LSHR: case OP_ASHR: case OP_AND: case OP_OR: case OP_XOR:
   case OP_ZEXT: case OP_SEXT: case OP_TRUNC: case OP_FPTOUI: case OP_FPTOSI: case OP_UITOFP: case OP_SITOFP:
   case OP_FPTRUNC: case OP_FPEXT: case OP_FADD: case OP_FSUB: case OP_FMUL: case OP_FNEG: case OP_FREEZE:
      break;
   case OP_BITCAST:
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(v)) == TY_POINTER)
         return false;
      break;
   case OP_EXTRACTELEMENT:
      if (!L.LLVMIsAConstantInt(L.LLVMGetOperand(v, 1)))
         return false;
      break;
   case OP_PHI:
      /* part 2: an OpPhi (emitter/pointers/phi_compare.rs emit_phi_resolved: one OpPhi, its values by phi_value_id,
       * a constant a global id); data_dependent follows its values, not its labels */
      if (!k->phis)
         return false;
      *ids += K16_INST_IDS;
      *ids += air_k16_carry(k->p->t, v);   /* part 5 */
      if (air_k16_boundary(k->p->t, v))
         return false;   /* part 8: its value is a cloned region's too, the clones' ids not counted */
      for (unsigned i = 0; i < L.LLVMCountIncoming(v); i++)
         if (air_k18_incoming(k->p->t, L.LLVMGetIncomingBlock(v, i), L.LLVMGetInstructionParent(v)) &&
             !air_k23_dead(k, L.LLVMGetIncomingBlock(v, i)) &&
             !air_k16_index(k, L.LLVMGetIncomingValue(v, i), seen, ids, depth + 1))
            return false;   /* round 18: an incoming of an edge the folding dropped is gone (rebuild_phi_incomings) */
      return true;
   case OP_CALL: {
      LLVMValueRef callee = L.LLVMGetCalledValue(v);
      if (!callee || !L.LLVMIsAFunction(callee) || !L.LLVMIsDeclaration(callee) || !air_k16_call_ok(air_name(callee, NULL)))
         return false;
      *ids += K16_INST_IDS;
      for (unsigned i = 0; i < L.LLVMGetNumArgOperands(v); i++)
         if (!air_k16_index(k, L.LLVMGetOperand(v, i), seen, ids, depth + 1))
            return false;
      return true;
   }
   default:
      return false;
   }
   *ids += K16_INST_IDS;
   for (int i = 0; i < L.LLVMGetNumOperands(v); i++)
      if (!air_k16_index(k, L.LLVMGetOperand(v, i), seen, ids, depth + 1))
         return false;
   return true;
}

/* the GEPs one access chain of the GEP `gep` may combine (compose_chained_access_chains, the spliced helpers' chains
 * on the caller's), their indices checked as one chain's: true when every index is ported and the chain's bound is
 * within the budget */
static bool
air_k16_chain(struct air_k16 *k, LLVMValueRef gep, struct set *seen, unsigned *ids, unsigned depth)
{
   for (LLVMValueRef v = gep; v && depth < 32; depth++) {
      bool literal;
      LLVMValueRef folded = air_k18_value(k->p->t, v, &literal);
      if (!folded)
         return false;
      if (folded != v) {
         v = folded;   /* round 18: a pointer select the fold folded to an argument */
         continue;
      }
      if (_mesa_set_search(k->p->insts, v)) {
         const int op = L.LLVMGetInstructionOpcode(v);
         if (op == OP_BITCAST || op == OP_ADDRSPACECAST) {
            v = L.LLVMGetOperand(v, 0);
            continue;
         }
         if ((op == OP_PHI || op == OP_SELECT) && k->raw && _mesa_set_search(k->raw, v)) {
            /* round 22, part 1c: a raw cursor's phi or select (air_k22_cursor): emit_raw_pointer_phi's OpPhi of the
             * incoming offsets (each an OpCopyObject, or the arithmetic emit_raw_byte_index puts on its edge),
             * emit_raw_pointer_select_index's OpSelect of the arms' offsets (its condition among the IdRef operands
             * data_dependent follows); an access chain through it indexes the root with that offset, so its incomings'
             * (or arms') chains are this chain's, walked once each (`seen`, as data_dependent's) */
            if (_mesa_set_search(seen, v))
               return true;
            _mesa_set_add(seen, v);
            if (op == OP_SELECT) {
               *ids += K16_INST_IDS;
               return air_k16_index(k, L.LLVMGetOperand(v, 0), seen, ids, 0) &&
                      air_k16_chain(k, L.LLVMGetOperand(v, 1), seen, ids, depth + 1) &&
                      air_k16_chain(k, L.LLVMGetOperand(v, 2), seen, ids, depth + 1);
            }
            *ids += K16_INST_IDS + 2 * L.LLVMCountIncoming(v) + air_k16_carry(k->p->t, v);
            if (air_k16_boundary(k->p->t, v))
               return false;
            for (unsigned q = 0; q < L.LLVMCountIncoming(v); q++)
               if (air_k18_incoming(k->p->t, L.LLVMGetIncomingBlock(v, q), L.LLVMGetInstructionParent(v)) &&
                   !air_k16_chain(k, L.LLVMGetIncomingValue(v, q), seen, ids, depth + 1))
                  return false;
            return true;
         }
         if (op != OP_GEP)
            return false;
         *ids += K16_GEP_IDS;
         for (int i = 1; i < L.LLVMGetNumOperands(v); i++) {
            LLVMValueRef index = L.LLVMGetOperand(v, i);
            *ids += K16_INDEX_IDS;
            /* a scalar integer index (a vector GEP makes a vector of pointers, which is not ported) */
            if (L.LLVMGetTypeKind(L.LLVMTypeOf(index)) != TY_INTEGER || !air_k16_index(k, index, seen, ids, 0))
               return false;
         }
         v = L.LLVMGetOperand(v, 0);
         continue;
      }
      struct hash_entry *pe = _mesa_hash_table_search(k->param_of, v);
      if (!pe)
         return true;   /* the entry's buffer argument */
      struct hash_entry *fe = _mesa_hash_table_search(k->param_fn, v);
      struct hash_entry *ce = fe ? _mesa_hash_table_search(k->calls, fe->data) : NULL;
      if (!ce)
         return false;
      const unsigned index = (unsigned)(uintptr_t)pe->data - 1;
      util_dynarray_foreach((struct util_dynarray *)ce->data, LLVMValueRef, call) {
         if (index >= L.LLVMGetNumArgOperands(*call) || !air_k16_chain(k, L.LLVMGetOperand(*call, index), seen, ids, depth + 1))
            return false;
      }
      return true;
   }
   return false;
}

/* Part 2 (w20/port-order.md): the structured plan the translator's emitter admits for a CFG of self loops and nested
 * single-entry single-exit selections, so that every phi stays an OpPhi and no value is spilled. The class, and the
 * translator's code each condition stands for (cfg/structured_emit, emitter/functions.rs emit_function):
 * - at most 128 blocks, and blocks x branches at most 4096 (plan.rs exceeds_local_structured_plan_budget: past it the
 *   source CFG is not planned); every block reachable, one `ret`; every other terminator a `br`, a conditional one on a
 *   value (tir prune_literal_branch_dead_blocks prunes a literal one) between two different blocks; a switch as part 5
 *   reads it (air_k16_graph: lowered to a ladder of such branches, or kept a selection);
 * - the only loops are self loops (loopforest.rs analyze: a back edge is an edge to a dominator): a block L ending
 *   `br c, L, X` (either order) whose other predecessor P is one block ending `br L`, X's one predecessor L, X no self
 *   loop itself (structured_plan_ignoring_exits: one latch, one exit, the exit no latch: no Restructure; the
 *   forward-predecessor count of requires_shared_loop_entry_ownership is 1). forest_loop_merges then takes its do-while
 *   path: merge_collides_with_outer_selection_from is false (X, with one predecessor, is no selection's merge), and
 *   synth_dowhile_continue adds the continue block, the header's phis' back-edge predecessor renamed to it;
 * - every other conditional block h is a selection: its immediate post-dominator m (loopforest.rs selection_merges:
 *   post_idom) is dominated by h and is no other header's (unique_selection_merges_with_loop_exit_and_forced_inner: no
 *   collision, no synthesized merge), no self loop; each successor of h is m or dominated by h (reject.rs
 *   selection:cross-arm-shared, merge-not-dominated); every edge that leaves a block's dominator subtree goes to the merge
 *   of the innermost selection the block is in (ordinary_selection_enclosing_boundary_target finds no boundary;
 *   reject.rs nested-exit-bypass and cross-arm-edge do not fire; clone_crossarm find_deep_shared_continuations finds
 *   none, since every merge is dominated by its header); no self loop inside a selection (requires_loop_exit_sibling_dispatch
 *   is false, no straddle-loop-merge).
 * The plan is then admitted on the ordinary path's first attempt (structured_plan: privatize_shared_continuations_for_ladder
 * leaves the blocks, structured_plan_ladder's first structured_plan_inner4), the emitter emits OpLoopMerge and
 * OpSelectionMerge for every header, so construct_cfg_functions_module selects nothing (no plan rejection, no unowned
 * header or back edge), and no later tier is the one that makes the module (construction.rs needs_raw_construction:
 * no plan rejection; its raw tier, were it taken, keeps the plan and its phis). Part 5 (round 17): air_k16_graph's graph
 * (ladders, splits; a loop inside a selection, its exit in the selection's region). Returns 1 for one block, 2 for the class,
 * 3, 4 or 5 for the parts that add loops, nesting and part 5's constructs, 0 for anything else. */
#define K16_MAX_BLOCKS 128   /* the plan's blocks, switches lowered (plan.rs LOCAL_STRUCTURED_PLAN_MAX_BLOCKS) */
#define K16_MAX_NODES 192    /* and the pass-through blocks forest_loop_merges splits in (part 5) */
#define K16_W 3              /* the 64-bit words of a set of nodes */
#define K16_MAX_SUCC 16      /* a switch's distinct targets, ported */
#define K16_MAX_CASES 16     /* its cases */
/* a gate that does not cover the function: why, for NVMTL_AIR_NIR_DEBUG and the sweeps */
#define K16_NO(why) do { t->k16_why = (why); return 0; } while (0)
#define K16_HAS(set, b) ((((set)[(b) >> 6]) >> ((b) & 63)) & 1)
#define K16_ADD(set, b) ((set)[(b) >> 6] |= 1ull << ((b) & 63))

typedef uint64_t k16_set[K16_W];

static bool
air_k16_dominates(const k16_set *dom, unsigned a, unsigned b)
{
   return K16_HAS(dom[b], a);
}

/* Part 5: the CFG the planner reads, as a graph: the source blocks in layout order (the translator's names of them:
 * the label's number in the text, "%N"), the switches emit_function lowers to ladders lowered (native/cfg/blocks.rs
 * lower_switches), then the pass-through blocks forest_loop_merges splits in front of a loop's exit (split_phi_overlap,
 * split_no_phi_overlap). Successors in the translator's order (block_successors: a conditional branch's true target
 * first, a switch's distinct targets sorted by name). */
struct k16_graph {
   unsigned n, src, ret, branching;
   unsigned nsucc[K16_MAX_NODES], npred[K16_MAX_NODES];
   int succ[K16_MAX_NODES][K16_MAX_SUCC];
   bool phi[K16_MAX_NODES];        /* the block starts with a phi */
   bool sw[K16_MAX_NODES];         /* a switch the emitter keeps (OpSwitch) */
   bool split[K16_MAX_NODES];      /* a block split in front of a loop's exit */
   unsigned carry[K16_MAX_NODES];  /* the blocks the planner may put in front of it that carry its phis */
   char name[K16_MAX_NODES][40];
   struct hash_table *node_of;     /* a source block -> its node + 1 */
   unsigned order[K16_MAX_NODES];  /* the nodes in the translator's block order (part 8: rungs after their switch,
                                    * clones at the end) */
   int clone_of[K16_MAX_NODES];    /* part 8: the source node a node is a clone of (itself for a source block) */
   bool boundary[K16_MAX_NODES];   /* part 8: a block a cloned region branches into (its phis take the clones' values) */
   bool dead[K16_MAX_NODES];       /* round 22: a block of `unreachable` alone, a switch's default (air_k16_graph) */
   /* a source switch: its default and its cases' targets in order, -1 for no switch */
   int sw_default[K16_MAX_BLOCKS];
   unsigned sw_ncases[K16_MAX_BLOCKS];
   int sw_case[K16_MAX_BLOCKS][K16_MAX_CASES];
};

/* the phis the planner's splits and synthesized merges may put in front of the block of `phi`, carrying its value */
struct k16_blk {
   unsigned carry;   /* the phis the planner may put in front of it carrying its phis' values */
   bool header;      /* a loop header in the plan */
   bool boundary;    /* part 8: a cloned region branches into it: its phis take the clones' values too */
   bool sw;          /* round 22: a switch the emitter keeps an OpSwitch (no ladder) */
};

static unsigned
air_k16_carry(const struct air_tr *t, LLVMValueRef phi)
{
   struct hash_entry *ne = t->k16_blocks ? _mesa_hash_table_search(t->k16_blocks, L.LLVMGetInstructionParent(phi)) : NULL;
   return ne ? ((const struct k16_blk *)ne->data)->carry : 0;
}

static bool
air_k16_boundary(const struct air_tr *t, LLVMValueRef phi)
{
   struct hash_entry *ne = t->k16_blocks ? _mesa_hash_table_search(t->k16_blocks, L.LLVMGetInstructionParent(phi)) : NULL;
   return ne && ((const struct k16_blk *)ne->data)->boundary;
}

static int
air_k16_name_cmp(const struct k16_graph *g, unsigned a, unsigned b)
{
   return strcmp(g->name[a], g->name[b]);
}

/* graph.rs reachable_from: the blocks reachable from s, s with them */
static void
air_k16_reach(const struct k16_graph *g, unsigned s, uint64_t *out)
{
   unsigned stack[K16_MAX_NODES * K16_MAX_SUCC + 1], top = 0;
   memset(out, 0, sizeof(k16_set));
   stack[top++] = s;
   while (top) {
      const unsigned b = stack[--top];
      if (K16_HAS(out, b))
         continue;
      K16_ADD(out, b);
      for (unsigned k = 0; k < g->nsucc[b]; k++)
         stack[top++] = (unsigned)g->succ[b][k];
   }
}

/* blocks.rs all_paths_reach_target's walk, memo and all: every path from node reaches target (a cycle counts as
 * reaching it, a block without successors does not), successors in the translator's order */
static bool
air_k16_all_paths(const struct k16_graph *g, unsigned node, unsigned target, uint8_t *memo, bool *visiting)
{
   if (node == target)
      return true;
   if (memo[node])
      return memo[node] == 2;
   if (visiting[node])
      return true;
   visiting[node] = true;
   bool ok = g->nsucc[node] > 0;
   for (unsigned k = 0; ok && k < g->nsucc[node]; k++)
      ok = air_k16_all_paths(g, (unsigned)g->succ[node][k], target, memo, visiting);
   visiting[node] = false;
   memo[node] = ok ? 2 : 1;
   return ok;
}

static bool
air_k16_all_paths_reach(const struct k16_graph *g, unsigned start, unsigned target)
{
   uint8_t memo[K16_MAX_NODES] = { 0 };
   bool visiting[K16_MAX_NODES] = { false };
   return air_k16_all_paths(g, start, target, memo, visiting);
}

/* the distinct targets of source switch s, as switch_targets gives them (sorted by name) */
static unsigned
air_k16_switch_targets(const struct k16_graph *g, unsigned s, unsigned *out)
{
   unsigned n = 0;
   for (unsigned k = 0; k <= g->sw_ncases[s]; k++) {
      const unsigned v = (unsigned)(k ? g->sw_case[s][k - 1] : g->sw_default[s]);
      bool dup = false;
      for (unsigned j = 0; j < n; j++)
         dup |= out[j] == v;
      if (dup)
         continue;
      unsigned at = n++;
      while (at && air_k16_name_cmp(g, out[at - 1], v) > 0) {
         out[at] = out[at - 1];
         at--;
      }
      out[at] = v;
   }
   return n;
}

/* infer_switch_merges for source switch s (and normalize_one_switch_bypass_merge's scan): the first block after s in
 * layout that every target reaches on every path (-1 for none), and the first before it every target reaches */
static int
air_k16_switch_merge(const struct k16_graph *g, unsigned s, int *intermediate)
{
   unsigned all[K16_MAX_SUCC], targets[K16_MAX_SUCC], nt = 0;
   const unsigned na = air_k16_switch_targets(g, s, all);
   /* round 22: its live targets (a block ending in `unreachable` is none); none live, no merge */
   for (unsigned k = 0; k < na; k++)
      if (!g->dead[all[k]])
         targets[nt++] = all[k];
   *intermediate = -1;
   if (!nt)
      return -1;
   k16_set reach[K16_MAX_SUCC];
   for (unsigned k = 0; k < nt; k++)
      air_k16_reach(g, targets[k], reach[k]);
   for (unsigned c = s + 1; c < g->src; c++) {
      bool all = true;
      for (unsigned k = 0; all && k < nt; k++)
         all = K16_HAS(reach[k], c);
      if (!all)
         continue;
      bool paths = true;
      for (unsigned k = 0; paths && k < nt; k++)
         paths = air_k16_all_paths_reach(g, targets[k], c);
      if (paths)
         return (int)c;
      if (*intermediate < 0)
         *intermediate = (int)c;
   }
   return -1;
}

/* first_reachable_case_targets: the case targets of s reached from start before the merge (and stop), case targets
 * other than start not walked through */
static bool
air_k16_reaches_case(const struct k16_graph *g, unsigned s, unsigned start, int merge, int stop, int *reached, unsigned nr)
{
   bool seen[K16_MAX_NODES] = { false }, is_case[K16_MAX_NODES] = { false };
   unsigned stack[K16_MAX_NODES * K16_MAX_SUCC + 1], top = 0, found = 0;
   for (unsigned k = 0; k < g->sw_ncases[s]; k++)
      is_case[g->sw_case[s][k]] = true;
   for (unsigned k = 0; k < g->nsucc[start]; k++)
      stack[top++] = (unsigned)g->succ[start][k];
   while (top) {
      const unsigned v = stack[--top];
      if ((int)v == merge || (int)v == stop || seen[v])
         continue;
      seen[v] = true;
      if (v != start && is_case[v]) {
         if (found < nr)
            reached[found] = (int)v;
         found++;
         continue;
      }
      for (unsigned k = 0; k < g->nsucc[v]; k++)
         stack[top++] = (unsigned)g->succ[v][k];
   }
   for (unsigned k = found; k < nr; k++)
      reached[k] = -1;
   return found;
}

/* switch_case_order_requires_ladder for source switch s with merge m */
static bool
air_k16_case_order_ladder(const struct k16_graph *g, unsigned s, int m)
{
   int order[K16_MAX_SUCC];
   unsigned no = 0;
   for (unsigned k = 0; k < g->sw_ncases[s]; k++) {
      bool dup = false;
      for (unsigned j = 0; j < no; j++)
         dup |= order[j] == g->sw_case[s][k];
      if (!dup)
         order[no++] = g->sw_case[s][k];
   }
   int reached[K16_MAX_NODES];
   bool default_is_case = false;
   for (unsigned j = 0; j < no; j++)
      default_is_case |= order[j] == g->sw_default[s];
   if (!default_is_case && air_k16_reaches_case(g, s, (unsigned)g->sw_default[s], m, (int)s, reached, K16_MAX_NODES))
      return true;
   if (no < 2)
      return false;
   for (unsigned idx = 0; idx < no; idx++) {
      const unsigned found = air_k16_reaches_case(g, s, (unsigned)order[idx], m, -1, reached, K16_MAX_NODES);
      for (unsigned r = 0; r < found && r < K16_MAX_NODES; r++)
         for (unsigned j = 0; j < no; j++)
            if (order[j] == reached[r] && idx + 1 != j)
               return true;
   }
   return false;
}

static bool
air_k16_add_node(struct k16_graph *g, const char *name)
{
   if (g->n == K16_MAX_NODES)
      return false;
   const unsigned v = g->n++;
   g->nsucc[v] = 0;
   g->phi[v] = g->sw[v] = g->split[v] = g->boundary[v] = false;
   g->carry[v] = 0;
   g->clone_of[v] = (int)v;
   g->order[v] = v;
   snprintf(g->name[v], sizeof g->name[v], "%s", name);
   return true;
}

static void
air_k16_dom(const struct k16_graph *g, k16_set *dom)
{
   const unsigned n = g->n;
   for (unsigned i = 0; i < n; i++) {
      memset(dom[i], 0, sizeof(k16_set));
      if (i == 0)
         K16_ADD(dom[i], 0u);
      else
         for (unsigned b = 0; b < n; b++)
            K16_ADD(dom[i], b);
   }
   for (bool changed = true; changed; ) {
      changed = false;
      for (unsigned i = 1; i < n; i++) {
         k16_set d;
         memset(d, 0xff, sizeof d);
         for (unsigned p = 0; p < n; p++)
            for (unsigned k = 0; k < g->nsucc[p]; k++)
               if ((unsigned)g->succ[p][k] == i)
                  for (unsigned w = 0; w < K16_W; w++)
                     d[w] &= dom[p][w];
         for (unsigned w = 0; w < K16_W; w++)
            d[w] &= w * 64 + 64 <= n ? ~0ull : w * 64 >= n ? 0 : (1ull << (n - w * 64)) - 1;
         K16_ADD(d, i);
         if (memcmp(d, dom[i], sizeof d)) {
            memcpy(dom[i], d, sizeof d);
            changed = true;
         }
      }
   }
}

/* the immediate post-dominator of every block (post_idom: one exit, the ret), -1 for the ret. Round 22: a dead block
 * (`unreachable` alone, a switch's default) is cut off as selection_merges cuts a switch's edge to it (post_idom_cut:
 * its post-dominator set every block, so it constrains nothing); with `plain`, as post_idom without the cut reads it,
 * an exit of its own beside the ret (the virtual exit after both: a block reaching both has no post-dominator) */
static void
air_k16_pidom2(const struct k16_graph *g, int *pidom, bool plain)
{
   const unsigned n = g->n;
   k16_set pdom[K16_MAX_NODES];
   for (unsigned i = 0; i < n; i++) {
      memset(pdom[i], 0, sizeof(k16_set));
      if (i == g->ret || (plain && g->dead[i]))
         K16_ADD(pdom[i], i);
      else
         for (unsigned b = 0; b < n; b++)
            K16_ADD(pdom[i], b);
   }
   for (bool changed = true; changed; ) {
      changed = false;
      for (unsigned i = 0; i < n; i++) {
         if (i == g->ret || (plain && g->dead[i]))
            continue;
         k16_set d;
         memset(d, 0xff, sizeof d);
         for (unsigned k = 0; k < g->nsucc[i]; k++)
            for (unsigned w = 0; w < K16_W; w++)
               d[w] &= pdom[g->succ[i][k]][w];
         for (unsigned w = 0; w < K16_W; w++)
            d[w] &= w * 64 + 64 <= n ? ~0ull : w * 64 >= n ? 0 : (1ull << (n - w * 64)) - 1;
         K16_ADD(d, i);
         if (memcmp(d, pdom[i], sizeof d)) {
            memcpy(pdom[i], d, sizeof d);
            changed = true;
         }
      }
   }
   for (unsigned i = 0; i < n; i++) {
      pidom[i] = -1;
      for (unsigned d = 0; i != g->ret && !g->dead[i] && d < n; d++) {
         if (d == i || !K16_HAS(pdom[i], d))
            continue;
         bool imm = true;
         for (unsigned e = 0; imm && e < n; e++)
            if (e != i && e != d && K16_HAS(pdom[i], e) && !K16_HAS(pdom[d], e))
               imm = false;
         if (imm)
            pidom[i] = (int)d;
      }
   }
}

static void
air_k16_pidom(const struct k16_graph *g, int *pidom)
{
   air_k16_pidom2(g, pidom, false);
}

/* the natural loops of g: one per header (a target of an edge from a block it dominates), its latch, its body (the
 * header and every block reaching the latch without passing it), its size; false for a header of two latches */
static bool
air_k16_loops(const struct k16_graph *g, const k16_set *dom, unsigned *pnl, unsigned *lh, int *llatch, k16_set *lbody,
              unsigned *lsize, bool *latch_of_any)
{
   unsigned nl = 0;
   for (unsigned v = 0; v < g->n; v++)
      latch_of_any[v] = false;
   for (unsigned v = 0; v < g->n; v++) {
      int latch = -1;
      unsigned latches = 0;
      for (unsigned u = 0; u < g->n; u++)
         for (unsigned k = 0; k < g->nsucc[u]; k++)
            if ((unsigned)g->succ[u][k] == v && air_k16_dominates(dom, v, u)) {
               latch = (int)u;
               latches++;
               latch_of_any[u] = true;
            }
      if (!latches)
         continue;
      if (latches > 1 || nl == K16_MAX_BLOCKS)
         return false;
      memset(lbody[nl], 0, sizeof(k16_set));
      unsigned stack[K16_MAX_NODES], top = 0;
      K16_ADD(lbody[nl], v);
      if ((unsigned)latch != v) {
         K16_ADD(lbody[nl], (unsigned)latch);
         stack[top++] = (unsigned)latch;
      }
      while (top) {
         const unsigned b = stack[--top];
         for (unsigned q = 0; q < g->n; q++)
            for (unsigned k = 0; k < g->nsucc[q]; k++)
               if ((unsigned)g->succ[q][k] == b && !K16_HAS(lbody[nl], q)) {
                  K16_ADD(lbody[nl], q);
                  stack[top++] = q;
               }
      }
      lh[nl] = v;
      llatch[nl] = latch;
      lsize[nl] = 0;
      for (unsigned w = 0; w < K16_W; w++)
         lsize[nl] += (unsigned)__builtin_popcountll(lbody[nl][w]);
      nl++;
   }
   *pnl = nl;
   return true;
}

/* privatize_dominated_region(h, c) (clone_crossarm/privatize.rs privatize_dominated_region_with_renames): c's region
 * (the blocks c dominates reached from it) and its boundary; the predecessors of c that h dominates branch to the clone
 * (names %xa<base + made>_<name>, appended in block order); 1 cloned, 0 None, -1 not ported (t->k16_why). Round 22: out
 * of air_k16_privatize, for the switch-case half too */
static int
air_k16_clone_region(struct air_tr *t, struct k16_graph *g, const k16_set *dom, const bool *header_of_loop, unsigned h,
                     unsigned c, unsigned base, int *made)
{
   /* privatize_dominated_region(h, c): its region and boundary */
   bool region[K16_MAX_NODES] = { false }, bnd[K16_MAX_NODES] = { false };
   unsigned nreg = 0, nbnd = 0;
   unsigned stack[K16_MAX_NODES * K16_MAX_SUCC + 1], top = 0;
   stack[top++] = c;
   while (top) {
      const unsigned r = stack[--top];
      if (region[r])
         continue;
      region[r] = true;
      nreg++;
      for (unsigned j = 0; j < g->nsucc[r]; j++) {
         const unsigned x = (unsigned)g->succ[r][j];
         if (air_k16_dominates(dom, c, x)) {
            if (!region[x])
               stack[top++] = x;
         } else if (!bnd[x]) {
            bnd[x] = true;
            nbnd++;
         }
      }
   }
   if (!nbnd || nbnd > 4 || nreg > (nbnd == 1 ? 1152u : 96u))
      return 0;   /* None: the next pair */
   bool pred_in_region = false, redirect[K16_MAX_NODES] = { false }, any_redirect = false, keeps = false;
   for (unsigned q = 0; q < g->n; q++)
      for (unsigned j = 0; j < g->nsucc[q]; j++)
         if ((unsigned)g->succ[q][j] == c) {
            pred_in_region |= region[q];
            if (air_k16_dominates(dom, h, q))
               redirect[q] = any_redirect = true;
            else
               keeps = true;
         }
   if (pred_in_region || !any_redirect || !keeps)
      return 0;
   for (unsigned r = 0; r < g->n; r++)
      if (region[r] && (header_of_loop[r] || g->sw[r] || g->split[r]))
      {
         t->k16_why = "a shared continuation whose region holds a loop or a switch (privatize_dominated_region)";
         return -1;
      }
   if (g->n + nreg > K16_MAX_NODES) {
      t->k16_why = "more than 192 blocks with the clones";
      return -1;
   }
   /* the clones, in block order, at the end */
   int clone[K16_MAX_NODES];
   for (unsigned r = 0; r < g->n; r++)
      clone[r] = -1;
   const unsigned n0 = g->n;
   for (unsigned oo = 0; oo < n0; oo++) {
      const unsigned r = g->order[oo];
      if (!region[r])
         continue;
      char name[40];
      snprintf(name, sizeof name, "%%xa%u_%s", base + (unsigned)*made, g->name[r] + 1);
      air_k16_add_node(g, name);
      const unsigned cn = g->n - 1;
      clone[r] = (int)cn;
      g->phi[cn] = g->phi[r];
      g->clone_of[cn] = g->clone_of[r];
   }
   for (unsigned r = 0; r < n0; r++) {
      if (clone[r] < 0)
         continue;
      const unsigned cn = (unsigned)clone[r];
      g->nsucc[cn] = g->nsucc[r];
      for (unsigned j = 0; j < g->nsucc[r]; j++) {
         const unsigned x = (unsigned)g->succ[r][j];
         g->succ[cn][j] = region[x] ? clone[x] : (int)x;
      }
   }
   for (unsigned q = 0; q < n0; q++)
      for (unsigned j = 0; redirect[q] && j < g->nsucc[q]; j++)
         if ((unsigned)g->succ[q][j] == c)
            g->succ[q][j] = clone[c];
   for (unsigned x = 0; x < n0; x++)
      if (bnd[x])
         g->boundary[x] = true;
   (*made)++;
   return 1;
}

/* Part 8 (round 17): structured_plan's privatize_shared_continuations_for_ladder, its deep-shared half
 * (clone_crossarm privatize_deep_shared_continuations, find_deep_shared_continuations, privatize_dominated_region):
 * a selection header (a conditional branch, no loop header) that does not dominate its post-dominator, a block it
 * dominates branching to a block c it does not dominate, other than that post-dominator, from which the post-dominator
 * is reached: c's region (the blocks c dominates reached from it) is cloned for the header's side (the header's
 * dominated predecessors of c branch to the clone; c keeps its other predecessors), the blocks the region branches out
 * to (at most 4) take the clones as predecessors; headers by depth (deepest first, then block order), pairs in block and
 * successor order, the first that clones, again until none (64 rounds). The clone's region holds no loop header or
 * switch here. -1 when not ported (t->k16_why), else the clones made */
static int
air_k16_privatize(struct air_tr *t, struct k16_graph *g)
{
   int made = 0;
   for (unsigned round = 0; round < 64; round++) {
      k16_set dom[K16_MAX_NODES];
      int pidom[K16_MAX_NODES];
      air_k16_dom(g, dom);
      air_k16_pidom(g, pidom);
      bool header_of_loop[K16_MAX_NODES] = { false };
      for (unsigned u = 0; u < g->n; u++)
         for (unsigned k = 0; k < g->nsucc[u]; k++)
            if (air_k16_dominates(dom, (unsigned)g->succ[u][k], u))
               header_of_loop[g->succ[u][k]] = true;
      /* the headers in block order, stably by depth (deepest first) */
      unsigned hs[K16_MAX_NODES], nh = 0, depth[K16_MAX_NODES];
      for (unsigned v = 0; v < g->n; v++) {
         depth[v] = 0;
         for (unsigned w = 0; w < K16_W; w++)
            depth[v] += (unsigned)__builtin_popcountll(dom[v][w]);
      }
      for (unsigned o = 0; o < g->n; o++) {
         const unsigned b = g->order[o];
         if (header_of_loop[b] || g->sw[b] || g->nsucc[b] != 2 || pidom[b] < 0)
            continue;
         unsigned at = nh++;
         while (at && depth[hs[at - 1]] < depth[b]) {
            hs[at] = hs[at - 1];
            at--;
         }
         hs[at] = b;
      }
      bool cloned = false;
      for (unsigned hi = 0; hi < nh && !cloned; hi++) {
         const unsigned h = hs[hi], nat = (unsigned)pidom[h];
         if (air_k16_dominates(dom, h, nat))
            continue;
         /* the blocks that reach the post-dominator */
         bool reaches[K16_MAX_NODES] = { false };
         unsigned stack[K16_MAX_NODES * K16_MAX_SUCC + 1], top = 0;
         stack[top++] = nat;
         while (top) {
            const unsigned b = stack[--top];
            if (reaches[b])
               continue;
            reaches[b] = true;
            for (unsigned q = 0; q < g->n; q++)
               for (unsigned k = 0; k < g->nsucc[q]; k++)
                  if ((unsigned)g->succ[q][k] == b && !reaches[q])
                     stack[top++] = q;
         }
         for (unsigned o = 0; o < g->n && !cloned; o++) {
            const unsigned b = g->order[o];
            if (!air_k16_dominates(dom, h, b))
               continue;
            for (unsigned k = 0; k < g->nsucc[b] && !cloned; k++) {
               const unsigned c = (unsigned)g->succ[b][k];
               if (c == nat || air_k16_dominates(dom, h, c) || !reaches[c])
                  continue;
               const int cr = air_k16_clone_region(t, g, dom, header_of_loop, h, c, 4000000u, &made);
               if (cr < 0)
                  return -1;
               cloned = cr > 0;
            }
         }
      }
      if (!cloned)
         break;
   }
   return made;
}

/* Round 22: privatize_shared_continuations_for_ladder's switch-case half (clone_crossarm privatize_switch_case_continuations,
 * find_switch_case_shared_continuations, shared_clone_is_loop_local), before the deep-shared half (air_k16_privatize).
 * A kept switch (no loop header) with a merge (selection_merges: its cut post-dominator), deepest first: each of its
 * targets (sorted by name) it dominates, other than the merge, a case root; a block the root dominates (block order)
 * branching (successor order) to a block c the root does not dominate, other than the merge, that reaches the merge, not
 * the next case of the root in the case order reached by an unconditional branch, and loop-local (c, the blocks branching
 * to it that the root dominates and c's region in the root's loops, c's region holding no loop header, latch or exit and
 * leaving only to blocks of those loops that are neither): the pairs, deduplicated, in that order; the first one
 * privatize_dominated_region clones (names from 5000000), again until none (64 rounds). -1 when not ported */
static int
air_k16_privatize_switch(struct air_tr *t, struct k16_graph *g)
{
   int made = 0;
   for (unsigned round = 0; round < 64; round++) {
      k16_set dom[K16_MAX_NODES];
      int pidom[K16_MAX_NODES];
      air_k16_dom(g, dom);
      air_k16_pidom(g, pidom);
      bool header_of_loop[K16_MAX_NODES] = { false };
      for (unsigned u = 0; u < g->n; u++)
         for (unsigned k = 0; k < g->nsucc[u]; k++)
            if (air_k16_dominates(dom, (unsigned)g->succ[u][k], u))
               header_of_loop[g->succ[u][k]] = true;
      /* the loops (forest.loops): membership as a mask of loops, headers, latches, exits */
      unsigned nl = 0, lh[K16_MAX_BLOCKS], lsize[K16_MAX_BLOCKS];
      int llatch[K16_MAX_BLOCKS];
      k16_set lbody[K16_MAX_BLOCKS];
      bool latch_of_any[K16_MAX_NODES] = { false };
      if (!air_k16_loops(g, dom, &nl, lh, llatch, lbody, lsize, latch_of_any)) {
         t->k16_why = "a loop with two latches";
         return -1;
      }
      if (nl > 64) {
         t->k16_why = "more than 64 loops";
         return -1;
      }
      uint64_t mem[K16_MAX_NODES];
      bool lhead[K16_MAX_NODES] = { false }, llat[K16_MAX_NODES] = { false }, lexit[K16_MAX_NODES] = { false };
      for (unsigned v = 0; v < g->n; v++) {
         mem[v] = 0;
         for (unsigned l = 0; l < nl; l++)
            if (K16_HAS(lbody[l], v))
               mem[v] |= 1ull << l;
      }
      for (unsigned l = 0; l < nl; l++) {
         lhead[lh[l]] = true;
         if (llatch[l] >= 0)
            llat[llatch[l]] = true;
         for (unsigned b = 0; b < g->n; b++)
            for (unsigned k = 0; K16_HAS(lbody[l], b) && k < g->nsucc[b]; k++)
               if (!K16_HAS(lbody[l], (unsigned)g->succ[b][k]))
                  lexit[g->succ[b][k]] = true;
      }
      /* the switches, stably by depth (deepest first) */
      unsigned ss[K16_MAX_NODES], ns = 0, depth[K16_MAX_NODES];
      for (unsigned v = 0; v < g->n; v++) {
         depth[v] = 0;
         for (unsigned w = 0; w < K16_W; w++)
            depth[v] += (unsigned)__builtin_popcountll(dom[v][w]);
      }
      for (unsigned o = 0; o < g->n; o++) {
         const unsigned b = g->order[o];
         if (header_of_loop[b] || !g->sw[b] || g->nsucc[b] < 2 || pidom[b] < 0)
            continue;
         unsigned at = ns++;
         while (at && depth[ss[at - 1]] < depth[b]) {
            ss[at] = ss[at - 1];
            at--;
         }
         ss[at] = b;
      }
      unsigned pr[K16_MAX_NODES * 4][2], np = 0;
      for (unsigned si = 0; si < ns; si++) {
         const unsigned sw = ss[si], nat = (unsigned)pidom[sw];
         bool reaches[K16_MAX_NODES] = { false };
         unsigned stack[K16_MAX_NODES * K16_MAX_SUCC + 1], top = 0;
         stack[top++] = nat;
         while (top) {
            const unsigned b = stack[--top];
            if (reaches[b])
               continue;
            reaches[b] = true;
            for (unsigned q = 0; q < g->n; q++)
               for (unsigned k = 0; k < g->nsucc[q]; k++)
                  if ((unsigned)g->succ[q][k] == b && !reaches[q])
                     stack[top++] = q;
         }
         /* the case order's adjacent pairs: the cases' targets, first occurrences */
         int cord[K16_MAX_CASES];
         unsigned nc = 0;
         for (unsigned k = 0; sw < g->src && k < g->sw_ncases[sw]; k++) {
            bool dup = false;
            for (unsigned j = 0; j < nc; j++)
               dup |= cord[j] == g->sw_case[sw][k];
            if (!dup)
               cord[nc++] = g->sw_case[sw][k];
         }
         for (unsigned ri = 0; ri < g->nsucc[sw]; ri++) {
            const unsigned root = (unsigned)g->succ[sw][ri];
            if (root == nat || !air_k16_dominates(dom, sw, root))
               continue;
            for (unsigned o = 0; o < g->n; o++) {
               const unsigned b = g->order[o];
               if (!air_k16_dominates(dom, root, b))
                  continue;
               for (unsigned k = 0; k < g->nsucc[b]; k++) {
                  const unsigned c = (unsigned)g->succ[b][k];
                  bool adjacent = false;
                  for (unsigned j = 0; j + 1 < nc; j++)
                     adjacent |= cord[j] == (int)root && cord[j + 1] == (int)c;
                  adjacent &= g->nsucc[b] == 1 && !g->sw[b];
                  if (c == nat || adjacent || air_k16_dominates(dom, root, c) || !reaches[c])
                     continue;
                  /* shared_clone_is_loop_local(root, c) */
                  bool local = mem[c] == mem[root];
                  for (unsigned q = 0; local && q < g->n; q++)
                     for (unsigned j = 0; local && j < g->nsucc[q]; j++)
                        if ((unsigned)g->succ[q][j] == c && air_k16_dominates(dom, root, q) && mem[q] != mem[root])
                           local = false;
                  bool reg[K16_MAX_NODES] = { false };
                  top = 0;
                  stack[top++] = c;
                  while (local && top) {
                     const unsigned r = stack[--top];
                     if (reg[r])
                        continue;
                     reg[r] = true;
                     if (mem[r] != mem[root] || lhead[r] || llat[r] || lexit[r]) {
                        local = false;
                        break;
                     }
                     for (unsigned j = 0; j < g->nsucc[r]; j++) {
                        const unsigned x = (unsigned)g->succ[r][j];
                        if (air_k16_dominates(dom, c, x))
                           stack[top++] = x;
                        else if (mem[x] != mem[root] || lhead[x] || llat[x] || lexit[x])
                           local = false;
                     }
                  }
                  if (!local)
                     continue;
                  bool seen = false;
                  for (unsigned j = 0; j < np; j++)
                     seen |= pr[j][0] == root && pr[j][1] == c;
                  if (seen)
                     continue;
                  if (np == ARRAY_SIZE(pr)) {
                     t->k16_why = "too many shared switch-case continuations";
                     return -1;
                  }
                  pr[np][0] = root;
                  pr[np][1] = c;
                  np++;
               }
            }
         }
      }
      bool cloned = false;
      for (unsigned j = 0; j < np && !cloned; j++) {
         const int cr = air_k16_clone_region(t, g, dom, header_of_loop, pr[j][0], pr[j][1], 5000000u, &made);
         if (cr < 0)
            return -1;
         cloned = cr > 0;
      }
      if (!cloned)
         break;
   }
   return made;
}

/* The graph of fn's CFG as the planner reads it (above). Part 5, read in the translator:
 * - emit_function lowers the switches with lower_unstructured_switches when any switch's default is its inferred merge
 *   (switch_default_is_inferred_merge; construct_tree_enabled on the first emission), and keeps every switch otherwise.
 *   lower_switches: normalize_switch_bypass_merges first (a block every target reaches before the merge, ending in a
 *   branch to it, is rewritten: not ported), then every switch whose inferred merge (infer_switch_merges: the first
 *   block after it in layout every live target reaches on every path) is missing, is its default, or whose case order
 *   requires it (switch_case_order_requires_ladder) becomes a ladder: the switch block tests the first case, then one
 *   block per further case (SWITCH_BLOCK_PREFIX<i>_<k>), a middle one's false edge through a pass-through
 *   (<i>_<k>_merge), the last one's to the default; the targets' phis take the rungs as predecessors (the same values).
 *   A kept switch is a selection (selection_merges: its post-dominator; unique_selection_merges' switch map), outside
 *   every loop here (switch_gate_excludes, finalize_loop_role_switches and loop-header switches do not arise).
 * - forest_loop_merges, loops by (body size, header name): a loop whose one exit is a latch (MergeIsEnclosingContinue),
 *   or the merge of a selection whose header is outside its body (merge_collides_with_outer_selection_from), gets a
 *   pass-through block in front of that exit (split_phi_overlap when the exit has a phi, carrying the incoming values of
 *   the loop's edges in a new phi; split_no_phi_overlap otherwise), the loop's merge. A latch the exit is processed
 *   before the loop (a self loop of a smaller name, a do-while loop into a self loop) is not ported. */
static unsigned
air_k16_graph(struct air_tr *t, LLVMValueRef fn, struct k16_graph *g)
{
   LLVMBasicBlockRef bb[K16_MAX_BLOCKS];
   unsigned n = 0;
   struct hash_table *index = _mesa_pointer_hash_table_create(t->mem);
   g->n = 0;
   /* the text's numbering: unnamed arguments, then each unnamed block's label and each unnamed value in order */
   long slot = 0;
   for (unsigned i = 0; i < L.LLVMCountParams(fn); i++) {
      size_t len = 0;
      L.LLVMGetValueName2(L.LLVMGetParam(fn, i), &len);
      if (!len)
         slot++;
   }
   for (LLVMBasicBlockRef b = L.LLVMGetFirstBasicBlock(fn); b; b = L.LLVMGetNextBasicBlock(b)) {
      if (!air_k18_live_block(t, b)) {
         /* round 18: a block the function-constant folding dropped keeps its label's and its values' numbers */
         const char *dn = L.LLVMGetBasicBlockName(b);
         size_t len = 0;
         slot += !(dn && *dn);
         for (LLVMValueRef ins = L.LLVMGetFirstInstruction(b); ins; ins = L.LLVMGetNextInstruction(ins)) {
            L.LLVMGetValueName2(ins, &len);
            if (!len && L.LLVMGetTypeKind(L.LLVMTypeOf(ins)) != TY_VOID)
               slot++;
         }
         continue;
      }
      if (n == K16_MAX_BLOCKS)
         K16_NO("more than 128 blocks");
      const char *bn = L.LLVMGetBasicBlockName(b);
      if (bn && *bn)
         K16_NO("a named block");   /* the text's label (and the planner's order by it) is not ported */
      _mesa_hash_table_insert(index, b, (void *)(uintptr_t)(n + 1));
      bb[n] = b;
      char name[24];
      snprintf(name, sizeof name, "%%%ld", slot++);
      air_k16_add_node(g, name);
      for (LLVMValueRef ins = L.LLVMGetFirstInstruction(b); ins; ins = L.LLVMGetNextInstruction(ins)) {
         size_t len = 0;
         L.LLVMGetValueName2(ins, &len);
         if (!len && L.LLVMGetTypeKind(L.LLVMTypeOf(ins)) != TY_VOID)
            slot++;
         if (ins == L.LLVMGetFirstInstruction(b) && L.LLVMGetInstructionOpcode(ins) == OP_PHI)
            g->phi[n] = true;
      }
      g->sw_default[n] = -1;
      g->sw_ncases[n] = 0;
      n++;
   }
   g->src = n;
   g->node_of = index;
   unsigned rets = 0;
   bool any_switch = false;
   for (unsigned i = 0; i < n; i++) {
      LLVMValueRef term = L.LLVMGetBasicBlockTerminator(bb[i]);
      if (!term)
         K16_NO("a block without a terminator");
      /* round 18: a branch on true or false, or a switch on a literal, the function-constant folding made a branch to
       * one block (prune_constant_cfg_edges); one it left conditional on another literal is planned so (not ported) */
      LLVMBasicBlockRef one = air_k18_one(t, term);
      if (air_k18_on_literal(t, term))
         K16_NO("a branch the function-constant folding leaves on a literal");
      const int op = one ? OP_BR : L.LLVMGetInstructionOpcode(term);
      if (op == OP_RET) {
         rets++;
         g->ret = i;
         continue;
      }
      if (op == OP_UNREACHABLE) {
         /* round 22: a block of `unreachable` alone (TIR insts empty: loopforest selection_merges' unreachable target,
          * blocks.rs's block_is_unreachable), a switch's default (checked below): the emitter keeps it, an
          * OpUnreachable, as the OpSwitch's default; no successor */
         if (L.LLVMGetFirstInstruction(bb[i]) != term)
            K16_NO("a block ending in unreachable with instructions");
         g->dead[i] = true;
         g->nsucc[i] = 0;
         continue;
      }
      const unsigned ns = one ? 1 : L.LLVMGetNumSuccessors(term);
      int targets[K16_MAX_CASES + 1];
      if (op == OP_SWITCH) {
         /* a switch on a value (a literal one is pruned, tir prune_literal_branch_dead_blocks), constant cases */
         LLVMValueRef c = L.LLVMGetOperand(term, 0);
         bool lit = false;
         if (c)
            air_k18_value(t, c, &lit);
         if (!c || L.LLVMIsAConstantInt(c) || L.LLVMIsAUndefValue(c) || L.LLVMGetTypeKind(L.LLVMTypeOf(c)) != TY_INTEGER || lit)
            K16_NO("a switch on a constant");
         if (ns < 2 || ns > K16_MAX_CASES + 1)
            K16_NO("a switch of no case or of more than 16");
         for (unsigned k = 1; k < ns; k++)
            if (!L.LLVMIsAConstantInt(L.LLVMGetOperand(term, 2 * k)))
               K16_NO("a switch case that is not a constant");
         any_switch = true;
      } else if (op != OP_BR) {
         K16_NO("a terminator other than br, switch and ret");
      } else if (ns < 1 || ns > 2) {
         K16_NO("a br of another arity");
      } else if (ns == 2) {
         LLVMValueRef c = L.LLVMGetCondition(term);
         bool lit = false;
         if (c)
            air_k18_value(t, c, &lit);   /* round 18: a literal of the folds left (prune_literal_branch_dead_blocks) */
         /* round 18: a constant air_fc_specialize put where a call of air.is_function_constant_defined of a constant
          * the request does not give was: the translator's text keeps the call, a value */
         const struct air_k18_def *dd = air_k18_defuse(t, term, 0);
         const bool call = dd && !dd->given;
         if (!c || (L.LLVMIsAConstantInt(c) && !call) || L.LLVMIsAUndefValue(c) || lit)
            K16_NO("a branch on a constant");
      }
      for (unsigned k = 0; k < ns; k++) {
         struct hash_entry *e = _mesa_hash_table_search(index, one ? one : L.LLVMGetSuccessor(term, k));
         if (!e)
            K16_NO("a branch out of the function");
         targets[k] = (int)(uintptr_t)e->data - 1;
      }
      if (op == OP_SWITCH) {
         g->sw[i] = true;
         g->sw_default[i] = targets[0];
         g->sw_ncases[i] = ns - 1;
         for (unsigned k = 1; k < ns; k++)
            g->sw_case[i][k - 1] = targets[k];
         unsigned sorted[K16_MAX_SUCC + 1];
         const unsigned nt = air_k16_switch_targets(g, i, sorted);
         if (nt < 2 || nt > K16_MAX_SUCC)
            K16_NO("a switch of one target or of more than 16");
         for (unsigned k = 0; k < nt; k++)
            g->succ[i][k] = (int)sorted[k];
         g->nsucc[i] = nt;
      } else {
         if (ns == 2 && targets[0] == targets[1])
            K16_NO("a branch with two equal targets");
         for (unsigned k = 0; k < ns; k++)
            g->succ[i][k] = targets[k];
         g->nsucc[i] = ns;
      }
   }
   if (rets != 1)
      K16_NO("not one ret, or the plan budget");
   /* round 22: a dead block is the default of one source switch, the switch's one edge to it, no case of it, the switch
    * with a live target that it dominates (find_cross_arm reads the switch with post_idom, which gives it no merge: every
    * live target must be dominated by it) */
   for (unsigned u = 0; u < n; u++) {
      if (!g->dead[u])
         continue;
      unsigned edges = 0, from = n;
      for (unsigned q = 0; q < n; q++)
         for (unsigned k = 0; k < g->nsucc[q]; k++)
            if ((unsigned)g->succ[q][k] == u) {
               edges++;
               from = q;
            }
      if (edges != 1 || !g->sw[from] || g->sw_default[from] != (int)u)
         K16_NO("a block ending in unreachable other than one switch's default");
      for (unsigned k = 0; k < g->sw_ncases[from]; k++)
         if (g->sw_case[from][k] == (int)u)
            K16_NO("a block ending in unreachable other than one switch's default");
   }
   /* emit_function's switch lowering */
   int smerge[K16_MAX_BLOCKS];
   bool lower = false;
   for (unsigned s = 0; any_switch && s < n; s++) {
      smerge[s] = -1;
      if (!g->sw[s])
         continue;
      int inter;
      smerge[s] = air_k16_switch_merge(g, s, &inter);
      lower |= smerge[s] >= 0 && smerge[s] == g->sw_default[s];
   }
   for (unsigned s = 0; lower && s < n; s++) {
      if (!g->sw[s])
         continue;
      int inter;
      const int m = air_k16_switch_merge(g, s, &inter);
      if (inter >= 0 && m >= 0 && g->nsucc[inter] == 1 && g->succ[inter][0] == m)
         K16_NO("a switch bypass merge (normalize_switch_bypass_merges)");
   }
   /* which switches need a ladder, on the source successors (lower_switches reads them before it lowers any) */
   bool ladder[K16_MAX_BLOCKS] = { false };
   for (unsigned s = 0; lower && s < n; s++)
      ladder[s] = g->sw[s] && (smerge[s] < 0 || smerge[s] == g->sw_default[s] || air_k16_case_order_ladder(g, s, smerge[s]));
   for (unsigned s = 0; s < n; s++)
      if (ladder[s] && g->sw_default[s] >= 0 && g->dead[g->sw_default[s]])
         K16_NO("a switch whose default ends in unreachable lowered to a ladder");   /* round 22: not ported */
   unsigned ladders = 0, rung_first[K16_MAX_BLOCKS], rung_end[K16_MAX_BLOCKS];
   for (unsigned s = 0; s < n; s++)
      rung_first[s] = rung_end[s] = 0;
   for (unsigned s = 0; lower && s < n; s++) {
      if (!ladder[s])
         continue;
      rung_first[s] = g->n;
      /* the ladder: rung 0 is the switch block, rung k SWITCH_BLOCK_PREFIX<i>_<k> (a middle one's false edge through
       * <i>_<k>_merge), the last one's false edge the default */
      const unsigned nc = g->sw_ncases[s], i = ladders++;
      int rung[K16_MAX_CASES], pass[K16_MAX_CASES];
      for (unsigned k = 0; k < nc; k++) {
         rung[k] = pass[k] = -1;
         if (k == 0) {
            rung[k] = (int)s;
            continue;
         }
         char name[40];
         snprintf(name, sizeof name, "%%metal2vulkan_switch_%u_%u", i, k);
         if (!air_k16_add_node(g, name))
            K16_NO("more than 128 blocks");
         rung[k] = (int)g->n - 1;
         if (k + 1 < nc) {
            snprintf(name, sizeof name, "%%metal2vulkan_switch_%u_%u_merge", i, k);
            if (!air_k16_add_node(g, name))
               K16_NO("more than 128 blocks");
            pass[k] = (int)g->n - 1;
         }
      }
      for (unsigned k = 0; k < nc; k++) {
         const int next = k + 1 == nc ? g->sw_default[s] : rung[k + 1];
         const int no = pass[k] >= 0 ? pass[k] : next;
         if (g->sw_case[s][k] == no)
            K16_NO("a branch with two equal targets");
         g->succ[rung[k]][0] = g->sw_case[s][k];
         g->succ[rung[k]][1] = no;
         g->nsucc[rung[k]] = 2;
         if (pass[k] >= 0) {
            g->succ[pass[k]][0] = next;
            g->nsucc[pass[k]] = 1;
         }
      }
      g->sw[s] = false;
      rung_end[s] = g->n;
   }
   /* the block order: a ladder's blocks right after its switch block (lower_switches pushes them there) */
   {
      unsigned at = 0;
      for (unsigned s = 0; s < n; s++) {
         g->order[at++] = s;
         for (unsigned r = rung_first[s]; r < rung_end[s]; r++)
            g->order[at++] = r;
      }
   }
   if (g->n > K16_MAX_BLOCKS)
      K16_NO("more than 128 blocks");
   g->branching = 0;
   for (unsigned i = 0; i < g->n; i++)
      g->branching += g->nsucc[i] > 1;
   if (g->n * (g->branching ? g->branching : 1) > 4096)
      K16_NO("not one ret, or the plan budget");
   /* reachability */
   k16_set reach;
   air_k16_reach(g, 0, reach);
   for (unsigned i = 0; i < g->n; i++)
      if (!K16_HAS(reach, i))
         K16_NO("an unreachable block");
   /* forest_loop_merges' splits: the loops (back edges to a dominator), by (body size, header name) */
   k16_set dom[K16_MAX_NODES];
   air_k16_dom(g, dom);
   unsigned nl = 0, lh[K16_MAX_BLOCKS], lsize[K16_MAX_BLOCKS];
   int llatch[K16_MAX_BLOCKS];
   k16_set lbody[K16_MAX_BLOCKS];
   bool latch_of_any[K16_MAX_NODES] = { false };
   if (!air_k16_loops(g, dom, &nl, lh, llatch, lbody, lsize, latch_of_any))
      K16_NO("a loop with two latches");
   /* round 17, part 7: a loop entered from a conditional branch (its header an arm of a selection, a loop's guard).
    * requires_loop_exit_sibling_dispatch (construct_tree.rs, on the plan's blocks): a conditional branch one of whose
    * arms is in a loop the branch and the other arm are not in, the branch's post-dominator not that other arm, and an
    * exit of the loop reaching the other arm through blocks of one successor outside the loop, selects the regional
    * dispatch (renest_loop_exit_sibling): not ported */
   {
      int pidom0[K16_MAX_NODES];
      air_k16_pidom(g, pidom0);
      for (unsigned h = 0; h < g->n; h++) {
         if (g->sw[h] || g->nsucc[h] != 2)
            continue;
         for (unsigned side = 0; side < 2; side++) {
            const unsigned le = (unsigned)g->succ[h][side], sib = (unsigned)g->succ[h][!side];
            if (pidom0[h] == (int)sib)
               continue;
            for (unsigned l = 0; l < nl; l++) {
               if (!K16_HAS(lbody[l], le) || K16_HAS(lbody[l], h) || K16_HAS(lbody[l], sib))
                  continue;
               for (unsigned b = 0; b < g->n; b++)
                  for (unsigned k = 0; K16_HAS(lbody[l], b) && k < g->nsucc[b]; k++) {
                     unsigned cur = (unsigned)g->succ[b][k];
                     if (K16_HAS(lbody[l], cur))
                        continue;   /* not an exit */
                     bool seen[K16_MAX_NODES] = { false };
                     for (;;) {
                        if (cur == sib)
                           K16_NO("a loop exit's sibling dispatch (requires_loop_exit_sibling_dispatch)");
                        if (seen[cur] || K16_HAS(lbody[l], cur) || g->nsucc[cur] != 1)
                           break;
                        seen[cur] = true;
                        cur = (unsigned)g->succ[cur][0];
                     }
                  }
            }
         }
      }
   }
   /* part 8: structured_plan privatizes the deep shared continuations first (the switch-case half,
    * privatize_switch_case_continuations, finds none in the class the analysis below admits: a case's region leaves only
    * to the switch's merge) */
   {
      const int sw_made = air_k16_privatize_switch(t, g);   /* round 22: the switch-case half first */
      if (sw_made < 0)
         return 0;
      const int made = air_k16_privatize(t, g);
      if (made < 0)
         return 0;
      if (made || sw_made) {
         air_k16_dom(g, dom);
         if (!air_k16_loops(g, dom, &nl, lh, llatch, lbody, lsize, latch_of_any))
            K16_NO("a loop with two latches");
      }
   }
   /* a kept switch outside every loop */
   for (unsigned s = 0; s < g->src; s++)
      for (unsigned l = 0; g->sw[s] && l < nl; l++)
         if (K16_HAS(lbody[l], s))
            K16_NO("a switch in a loop");
   /* the order forest_loop_merges takes the loops in */
   unsigned ord[K16_MAX_BLOCKS];
   for (unsigned l = 0; l < nl; l++) {
      unsigned at = l;
      while (at && (lsize[ord[at - 1]] > lsize[l] ||
                    (lsize[ord[at - 1]] == lsize[l] && air_k16_name_cmp(g, lh[ord[at - 1]], lh[l]) > 0))) {
         ord[at] = ord[at - 1];
         at--;
      }
      ord[at] = l;
   }
   unsigned rank[K16_MAX_BLOCKS];
   for (unsigned r = 0; r < nl; r++)
      rank[ord[r]] = r;
   for (unsigned r = 0; r < nl; r++) {
      const unsigned l = ord[r];
      /* its exits (successors of the body outside it): one, else the analysis below says why */
      int x = -1;
      unsigned exits = 0;
      for (unsigned b = 0; b < g->n; b++)
         for (unsigned k = 0; K16_HAS(lbody[l], b) && k < g->nsucc[b]; k++)
            if (!K16_HAS(lbody[l], (unsigned)g->succ[b][k]) && g->succ[b][k] != x) {
               x = g->succ[b][k];
               exits++;
            }
      if (exits != 1)
         continue;
      bool split = false;
      if (latch_of_any[x]) {
         /* MergeIsEnclosingContinue, unless the loop of that latch was taken first (its latch then the continue
          * synth_dowhile_continue makes, the exit no latch any more: not ported) */
         for (unsigned o = 0; o < nl; o++)
            if (llatch[o] == x && rank[o] < r)
               K16_NO("a loop exiting into a latch whose loop is taken first");
         split = true;
      } else {
         /* a selection's merge whose header is outside the body (selection_merges: no loop header, two targets) */
         int pidom[K16_MAX_NODES];
         air_k16_pidom(g, pidom);
         for (unsigned h = 0; !split && h < g->n; h++) {
            bool header = false;
            for (unsigned o = 0; o < nl; o++)
               header |= lh[o] == h;
            split = !header && g->nsucc[h] >= 2 && pidom[h] == x && !K16_HAS(lbody[l], h);
         }
      }
      if (!split)
         continue;
      char name[40];
      snprintf(name, sizeof name, "%%metal2vulkan.lmerge.%u", r);
      if (!air_k16_add_node(g, name))
         K16_NO("more than 192 blocks with the splits");
      const unsigned sp = g->n - 1;
      g->split[sp] = true;
      g->phi[sp] = g->phi[x];
      g->succ[sp][0] = x;
      g->nsucc[sp] = 1;
      for (unsigned b = 0; b < g->n; b++)
         for (unsigned k = 0; K16_HAS(lbody[l], b) && k < g->nsucc[b]; k++)
            if (g->succ[b][k] == x)
               g->succ[b][k] = (int)sp;
      g->carry[x]++;
      /* the enclosing loops' bodies take the split block where they hold the exit */
      for (unsigned o = 0; o < nl; o++)
         if (K16_HAS(lbody[o], (unsigned)x))
            K16_ADD(lbody[o], sp);
   }
   /* round 22: with a dead block, post_idom (requires_loop_exit_sibling_dispatch, requires_shared_loop_entry_ownership,
    * the straddle witness's chains, the bounded merges, refunnel, find_cross_arm) and selection_merges' cut post_idom
    * must give every other block the same post-dominator, its switch none against its merge (dominated live targets:
    * above); no loop reaches the switch (a loop exit's chain would stop there) */
   {
      bool any_dead = false;
      for (unsigned i = 0; i < g->n; i++)
         any_dead |= g->dead[i];
      if (any_dead) {
         int cut[K16_MAX_NODES], plain[K16_MAX_NODES];
         air_k16_pidom2(g, cut, false);
         air_k16_pidom2(g, plain, true);
         air_k16_dom(g, dom);
         for (unsigned i = 0; i < g->n; i++) {
            bool sw_dead = false;
            for (unsigned k = 0; k < g->nsucc[i]; k++)
               sw_dead |= g->dead[g->succ[i][k]];
            if (g->dead[i])
               continue;
            if (!sw_dead) {
               /* a conditional branch: the readers above take its post_idom (requires_loop_exit_sibling_dispatch,
                * requires_shared_loop_entry_ownership, the bounded merges); a switch: find_cross_arm reads it only
                * against a target the switch does not dominate; a block of one successor: only a loop exit's chain,
                * and no loop reaches the switch (below) */
               bool doms = true;
               for (unsigned k = 0; k < g->nsucc[i]; k++)
                  doms &= air_k16_dominates(dom, i, (unsigned)g->succ[i][k]);
               if (cut[i] != plain[i] && g->nsucc[i] >= 2 && (!g->sw[i] || !doms))
                  K16_NO("a block whose post-dominator a block ending in unreachable changes");
               continue;
            }
            for (unsigned k = 0; k < g->nsucc[i]; k++)
               if (!g->dead[g->succ[i][k]] && !air_k16_dominates(dom, i, (unsigned)g->succ[i][k]))
                  K16_NO("a switch to a block ending in unreachable, a live target it does not dominate");
            for (unsigned l = 0; l < nl; l++) {
               k16_set r;
               air_k16_reach(g, lh[l], r);
               if (K16_HAS(r, i))
                  K16_NO("a loop that reaches a switch to a block ending in unreachable");
            }
         }
      }
   }
   for (unsigned i = 0; i < g->n; i++)
      g->npred[i] = 0;
   for (unsigned i = 0; i < g->n; i++)
      for (unsigned k = 0; k < g->nsucc[i]; k++)
         g->npred[g->succ[i][k]]++;
   return 1;
}

static unsigned
air_k16_cfg(struct air_tr *t, LLVMValueRef fn)
{
   LLVMBasicBlockRef first = L.LLVMGetFirstBasicBlock(fn);
   if (!first)
      K16_NO("no block");
   if (air_k18_one_block(t, fn))
      return 1;   /* one block (round 18: one the function-constant folding kept) */
   struct k16_graph *g = rzalloc(t->mem, struct k16_graph);
   if (!air_k16_graph(t, fn, g))
      return 0;   /* air_k16_graph said why */
   t->k16_graph = g;
   const unsigned n = g->n, ret = g->ret;
   unsigned *nsucc = g->nsucc, *npred = g->npred;
   int (*succ)[K16_MAX_SUCC] = g->succ;
   k16_set *dom = rzalloc_array(t->mem, k16_set, K16_MAX_NODES), *pdom = rzalloc_array(t->mem, k16_set, K16_MAX_NODES);
   air_k16_dom(g, dom);
   for (unsigned i = 0; i < n; i++) {
      memset(pdom[i], 0, sizeof(k16_set));
      if (i == ret)
         K16_ADD(pdom[i], i);
      else
         for (unsigned b = 0; b < n; b++)
            K16_ADD(pdom[i], b);
   }
   for (bool changed = true; changed; ) {
      changed = false;
      for (unsigned i = 0; i < n; i++) {
         if (i == ret)
            continue;
         k16_set d;
         memset(d, 0xff, sizeof d);
         for (unsigned k = 0; k < nsucc[i]; k++)
            for (unsigned w = 0; w < K16_W; w++)
               d[w] &= pdom[succ[i][k]][w];
         for (unsigned w = 0; w < K16_W; w++)
            d[w] &= w * 64 + 64 <= n ? ~0ull : w * 64 >= n ? 0 : (1ull << (n - w * 64)) - 1;
         K16_ADD(d, i);
         if (memcmp(d, pdom[i], sizeof d)) {
            memcpy(pdom[i], d, sizeof d);
            changed = true;
         }
      }
   }
   /* self loops, selections and their merges */
   int merge[K16_MAX_NODES], idom[K16_MAX_NODES], dw_latch[K16_MAX_NODES];
   bool self[K16_MAX_NODES] = { false }, is_latch[K16_MAX_NODES] = { false };
   unsigned loops = 0;
   bool part5 = g->n != g->src;   /* a ladder or a split */
   for (unsigned i = 0; i < n; i++)
      part5 |= g->sw[i];
   for (unsigned i = 0; i < n; i++) {
      merge[i] = -1;
      idom[i] = -1;
      dw_latch[i] = -1;
      /* the immediate dominator: the strict dominator every other strict dominator dominates */
      for (unsigned d = 0; i && d < n; d++) {
         if (d == i || !air_k16_dominates(dom, d, i))
            continue;
         bool imm = true;
         for (unsigned e = 0; imm && e < n; e++)
            if (e != i && e != d && air_k16_dominates(dom, e, i) && !air_k16_dominates(dom, e, d))
               imm = false;
         if (imm)
            idom[i] = (int)d;
      }
      for (unsigned k = 0; k < nsucc[i]; k++) {
         const unsigned s2 = (unsigned)succ[i][k];
         if (s2 != i && air_k16_dominates(dom, s2, i)) {
            /* part 3: a back edge to another block, the latch of a do-while loop (checked below) */
            if (dw_latch[s2] >= 0)
               K16_NO("a loop with two latches");
            dw_latch[s2] = (int)i;
            loops++;
         }
         if (s2 == i)
            self[i] = true;
      }
   }
   /* Part 3: do-while loops of more than one block. A header v whose other predecessor P ends `br v`; its latch u, the
    * loop's one exiting block, ending `br c, X, v` (either order), with no phi; X's one predecessor u, X no loop header.
    * In forest_loop_merges (loops by body size: inner ones first) a loop or self loop exiting into the latch of the loop
    * around it is Restructure::MergeIsEnclosingContinue: that latch without a phi, split_no_phi_overlap gives it a
    * pass-through merge, then synth_dowhile_continue its continue; any other has no Restructure (one latch, one exit
    * that is no latch) and takes the do-while path (merge_collides_with_outer_selection_from: no selection's merge is
    * an exit, whose one predecessor is a latch). In unique_selection_merges_with_loop_exit_and_forced_inner a latch is
    * a break-or-continue block (loop_break_continue_merge: its loop's merge X and continue), its merge the continue;
    * reject.rs's checks hold (is_enclosing_break for the edge to X).
    * Part 7 (round 17): the block before a loop (P) may end in a conditional branch, the loop's header one of its arms
    * (a loop's guard): the planner sees one selection of P whose arm holds the loop (its exit split in front of P's
    * merge when that is the exit, collides), the dispatch requires_loop_exit_sibling_dispatch would select excluded in
    * air_k16_graph.
    * Part 4: loops inside loops (bodies disjoint or nested, an inner loop's exit in the loop around it), a header ending
    * in a selection between two blocks of its body (split_loop_header_selection moves it into a block of its own: a
    * selection of the body), selections inside a body (their merge in the same body), and a merge several selections
    * share when each is in the region of the next (unique_selection_merges, deepest first: every one collides,
    * synth_unique_selection_merge or its _phi form gives it its own merge block, the merge's phis carried through new
    * OpPhi; the self-checks then hold as for unique merges). */
   k16_set *lb = rzalloc_array(t->mem, k16_set, K16_MAX_NODES);   /* a loop header's body, as a bit set */
   int lexit[K16_MAX_NODES], inner[K16_MAX_NODES];
   bool part4 = false;
#define K16_IN(set, b) K16_HAS(set, b)
   for (unsigned v = 0; v < n; v++) {
      lexit[v] = -1;
      inner[v] = -1;
      if (dw_latch[v] < 0)
         continue;
      const unsigned u = (unsigned)dw_latch[v];
      if (self[v] || npred[v] != 2 || nsucc[u] != 2)
         K16_NO("a loop header or latch not of the ported shape");
      unsigned pre = n;
      for (unsigned q = 0; q < n; q++)
         for (unsigned k = 0; k < nsucc[q]; k++)
            if ((unsigned)succ[q][k] == v && q != u)
               pre = q;
      const unsigned x = (unsigned)(succ[u][0] == (int)v ? succ[u][1] : succ[u][0]);
      if (pre == n || (nsucc[pre] != 1 && (nsucc[pre] != 2 || g->sw[pre])) || npred[x] != 1 || self[x] || dw_latch[x] >= 0)
         K16_NO("a loop entered or left not as the ported shape");
      /* the body: v and every block reaching u without passing v */
      bool body[K16_MAX_NODES] = { false };
      unsigned stack[K16_MAX_NODES], top = 0;
      body[v] = body[u] = true;
      stack[top++] = u;
      while (top) {
         const unsigned b = stack[--top];
         if (b == v)
            continue;
         for (unsigned q = 0; q < n; q++)
            for (unsigned k = 0; k < nsucc[q]; k++)
               if ((unsigned)succ[q][k] == b && !body[q]) {
                  body[q] = true;
                  stack[top++] = q;
               }
      }
      if (body[pre] || body[x])
         K16_NO("a loop entered or left not as the ported shape");
      memset(lb[v], 0, sizeof(k16_set));
      for (unsigned b = 0; b < n; b++) {
         if (!body[b])
            continue;
         K16_ADD(lb[v], b);
         for (unsigned k = 0; k < nsucc[b]; k++)
            if (!body[succ[b][k]] && !(b == u && (unsigned)succ[b][k] == x))
               K16_NO("a loop left other than by its latch");
      }
      if (nsucc[v] == 2)
         part4 = true;   /* the header's selection, split off by split_loop_header_selection */
      lexit[v] = (int)x;
      is_latch[u] = true;
   }
   /* nesting: bodies disjoint or one inside the other; each block's innermost loop */
   for (unsigned a = 0; a < n; a++) {
      if (lexit[a] < 0)
         continue;
      for (unsigned c = 0; c < n; c++) {
         if (c == a || lexit[c] < 0)
            continue;
         bool any = false, in_a = true, in_c = true;
         for (unsigned w = 0; w < K16_W; w++) {
            const uint64_t iw = lb[a][w] & lb[c][w];
            any |= iw != 0;
            in_a &= iw == lb[a][w];
            in_c &= iw == lb[c][w];
         }
         if (any && !in_a && !in_c)
            K16_NO("loops that overlap");
      }
   }
   for (unsigned b = 0; b < n; b++) {
      unsigned best = n + 1;
      for (unsigned a = 0; a < n; a++) {
         if (lexit[a] < 0 || !K16_IN(lb[a], b))
            continue;
         unsigned size = 0;
         for (unsigned w = 0; w < K16_W; w++)
            size += (unsigned)__builtin_popcountll(lb[a][w]);
         if (size < best) {
            best = size;
            inner[b] = (int)a;
         }
      }
   }
   for (unsigned a = 0; a < n; a++) {
      if (lexit[a] < 0)
         continue;
      /* the loop around a: the smallest other loop holding a's header */
      int par = -1;
      unsigned best = n + 1;
      for (unsigned c = 0; c < n; c++) {
         if (c == a || lexit[c] < 0 || !K16_IN(lb[c], a))
            continue;
         unsigned size = 0;
         for (unsigned w = 0; w < K16_W; w++)
            size += (unsigned)__builtin_popcountll(lb[c][w]);
         if (size < best) {
            best = size;
            par = (int)c;
         }
      }
      if (par >= 0) {
         part4 = true;
         if (!K16_IN(lb[par], (unsigned)lexit[a]))
            K16_NO("an inner loop left out of its outer loop");
      }
   }
   for (unsigned i = 0; i < n; i++) {
      if (is_latch[i])
         continue;   /* a latch is its loop's break-or-continue block, no selection */
      if (self[i]) {
         const unsigned x = (unsigned)(succ[i][0] == (int)i ? succ[i][1] : succ[i][0]);
         unsigned preds = 0, pre = 0;
         for (unsigned p = 0; p < n; p++)
            for (unsigned k = 0; k < nsucc[p]; k++)
               if ((unsigned)succ[p][k] == i && p != i) {
                  preds++;
                  pre = p;
               }
         if (preds != 1 || (nsucc[pre] != 1 && (nsucc[pre] != 2 || g->sw[pre])) || npred[x] != 1 || self[x] || dw_latch[x] >= 0 ||
             (inner[i] >= 0 && !K16_IN(lb[inner[i]], x)))
            K16_NO("a self loop not of the ported shape");
         continue;
      }
      if (nsucc[i] < 2)
         continue;
      /* a selection (a conditional branch, a ladder's rung or a kept switch): the immediate post-dominator, dominated by
       * its header, in the same loop */
      int m = -1;
      for (unsigned d = 0; d < n; d++) {
         if (d == i || !air_k16_dominates(pdom, d, i))
            continue;
         bool imm = true;
         for (unsigned e = 0; imm && e < n; e++)
            if (e != i && e != d && air_k16_dominates(pdom, e, i) && !air_k16_dominates(pdom, e, d))
               imm = false;
         if (imm)
            m = (int)d;
      }
      /* (a header that does not dominate its merge is checked below: one inside another selection with that merge) */
      if (m < 0 || self[m] || dw_latch[m] >= 0 || (inner[i] >= 0 && !K16_IN(lb[inner[i]], (unsigned)m)))
         K16_NO("a selection whose merge is not its own");
      for (unsigned k = 0; k < nsucc[i]; k++)
         if (succ[i][k] != m && !air_k16_dominates(dom, i, (unsigned)succ[i][k]))
            K16_NO("a selection arm its header does not dominate");
      if (inner[i] >= 0)
         part4 = true;
      merge[i] = m;
   }
   /* a latch a loop or a self loop exits into: MergeIsEnclosingContinue's split_no_phi_overlap, so no phi there (the
    * phi form, split_phi_overlap, is not ported) */
   for (unsigned w = 0; w < n; w++) {
      int into = -1;
      if (lexit[w] >= 0)
         into = lexit[w];
      else if (self[w])
         into = succ[w][0] == (int)w ? succ[w][1] : succ[w][0];
      if (into < 0 || !is_latch[into])
         continue;
      if (g->phi[into])
         K16_NO("a loop exiting into a latch with a phi");
   }
   /* the blocks of a selection's region: dominated by its header, neither its merge nor after it */
#define K16_IN_REGION(h, b) (merge[h] >= 0 && air_k16_dominates(dom, (h), (b)) && (int)(b) != merge[h] && \
                             !air_k16_dominates(dom, (unsigned)merge[h], (b)))
   /* a merge several selections share: each in the region of the next, the outermost dominating it (the inner ones
    * collide in unique_selection_merges: not dominating, claimed more than once). Round 22, part 1d (RenderBox's
    * accumulator_shape: a switch's ladder whose cases hold a branch and another switch's ladder, all to its merge):
    * sharers side by side, neither in the other's region, inside one sharer that holds them all and dominates the
    * merge. unique_selection_merges_with_loop_exit_and_forced_inner counts the claims once (sel's values) and takes
    * the headers deepest first: every sharer collides (claims > 1) and gets its merge synthesized
    * (synth_unique_selection_merge, or _phi where the merge has phis: the predecessors of the merge it dominates
    * redirected to a new block that branches to the merge, its phis' values carried by a new phi), or an enclosing
    * selection's boundary (ordinary_selection_enclosing_boundary_target) the same way; side by side, the predecessors
    * each one takes are its own region's (disjoint dominator subtrees), so each ends with a merge of its own nested in
    * the outermost one's, as nested sharers do. The carried phis are counted as for those (g->carry) */
   for (unsigned a = 0; a < n; a++) {
      if (merge[a] < 0)
         continue;
      bool outer = false, beside = false;
      for (unsigned c = 0; c < n; c++) {
         if (c == a || merge[c] != merge[a])
            continue;
         if (!K16_IN_REGION(a, c) && !K16_IN_REGION(c, a))
            beside = true;
         outer |= K16_IN_REGION(c, a);   /* a is inside c */
         part4 = true;
      }
      if (beside && !outer)
         K16_NO("a merge selections share that are not nested");   /* two sharers none holds */
      if (!outer && !air_k16_dominates(dom, a, (unsigned)merge[a]))
         K16_NO("a selection whose merge is not its own");
   }
   for (unsigned u = 0; u < n; u++) {
      /* part 5: a loop inside a selection, its exit (the split in front of the selection's merge, or a block of the
       * region) in the region too: selection:straddle-loop-merge does not fire (the merge does not dominate the
       * loop's merge) */
      const int lx = lexit[u] >= 0 ? lexit[u] : self[u] ? (succ[u][0] == (int)u ? succ[u][1] : succ[u][0]) : -1;
      for (unsigned h = 0; lx >= 0 && h < n; h++)
         if (h != u && K16_IN_REGION(h, u)) {
            if (!K16_IN_REGION(h, (unsigned)lx))
               K16_NO("a loop inside a selection, its exit out of the selection's region");
            part5 = true;
         }
      for (unsigned k = 0; k < nsucc[u]; k++) {
         const unsigned v = (unsigned)succ[u][k];
         if (v == u || air_k16_dominates(dom, u, v) || (is_latch[u] && dw_latch[v] == (int)u))
            continue;
         /* an edge out of u's subtree: the merge of the innermost selection u is in */
         int h = (int)u;
         while (h >= 0 && !K16_IN_REGION((unsigned)h, u))
            h = idom[h];
         if (h < 0 || merge[h] != (int)v)
            K16_NO("an edge out of a selection region");
      }
   }
#undef K16_IN_REGION
#undef K16_IN
   /* the merges unique_selection_merges may synthesize in front of a merge (synth_unique_selection_merge_phi: a new
    * phi for each of the merge's phis), at most one per selection whose post-dominator it is: the ids a phi's value may
    * pass on its way to the index (air_k16_index) */
   for (unsigned i = 0; i < n; i++)
      if (nsucc[i] >= 2 && i != ret) {
         int m = -1;
         for (unsigned d = 0; d < n; d++) {
            if (d == i || !air_k16_dominates(pdom, d, i))
               continue;
            bool imm = true;
            for (unsigned e = 0; imm && e < n; e++)
               if (e != i && e != d && air_k16_dominates(pdom, e, i) && !air_k16_dominates(pdom, e, d))
                  imm = false;
            if (imm)
               m = (int)d;
         }
         if (m >= 0)
            g->carry[m]++;
      }
   if (!t->k16_blocks)
      t->k16_blocks = _mesa_pointer_hash_table_create(t->mem);
   hash_table_foreach(g->node_of, he) {
      const unsigned v = (unsigned)(uintptr_t)he->data - 1;
      struct k16_blk *kb = rzalloc(t->mem, struct k16_blk);
      kb->carry = g->carry[v];
      for (unsigned c = 0; c < n; c++)
         if (g->clone_of[c] == (int)v)
            kb->carry = MAX2(kb->carry, g->carry[c]);
      kb->boundary = g->boundary[v];
      kb->sw = g->sw[v];
      kb->header = self[v] || dw_latch[v] >= 0;
      _mesa_hash_table_insert(t->k16_blocks, he->key, kb);
   }
   return part5 ? 5 : part4 ? 4 : loops ? 3 : 2;
}

/* Part 1: the buffers (of `asked`) that are surely not kept: every function one block, no construct that adds control
 * flow or another reading of the buffer, every use of a pointer into the buffer a GEP's base, a cast, a load's address
 * or a helper's argument, and every access chain's indices ported values within the budget. 0 when the module is not
 * one part 1 covers. */
/* ---- Round 22, part 1c: a raw buffer's cursors in phis and selects ---------------------------------------------------
 * RenderBox's gradients walk their stops with byte cursors: Gradient::color's GradientStopsSmall loop
 * (%61 = phi [gep %9 ...], [bitcast(gep i8 %61, stride)], the merge's %79), sample_stops_binary's binary search
 * (%14 = phi [%1], [%30], %30 = select %c, gep i8 %14 ..., %14, the exit's %35). The translator's emitter lowers such a
 * phi or select of one raw buffer's pointers to its offset (emitter/pointers/phi_merge.rs emit_raw_pointer_phi: an
 * OpPhi of the incomings' byte or word offsets; pointers/raw_select.rs emit_raw_pointer_select_index: an OpSelect of
 * the arms' offsets), and every load through it to access chains of the buffer's word array indexed with that offset
 * (memory/word_access.rs). This ports the class where that is the path the emitter takes, condition by condition:
 * - the root: every pointer the phi or select is made of (through identity bitcasts, GEPs, the class's phis and selects)
 *   is one pointer parameter of its function, in address space 1 or 2, that the emitter binds raw (is_raw_buffer_param:
 *   raw_offsets holds it from the function's start): air_k22_raw_params, ir/raw_buffer.rs infer_raw_buffer_params'
 *   byte_reinterpret_roots (a load or store of another type than i8 through a byte GEP of it) propagated over the call
 *   edges both ways (propagate_raw_buffer_params; raw_param_call_edges where the argument is the caller's parameter
 *   itself or an identity bitcast of it). The other rules that make a parameter raw are not read: a parameter only they
 *   make raw is not ported (asked as before). No GEP of the network indexes a structure with a value (apply_raw_gep's
 *   unmodelable offset);
 * - emit_phi_resolved's handlers before emit_raw_pointer_phi decline it: emit_selected_access_tree_phi (no incoming is a
 *   deferred selected pointer: every pointer select here is a raw one, emit_select_resolved's raw path), and
 *   emit_bda_address_phi (bda_device_pointers is set only for requires_device_address_model, which needs a load or an
 *   inttoptr making a pointer, or an atomic: none in the module, air_k22_no_addresses);
 * - emit_raw_pointer_phi lowers it: a forward edge's incoming is emitted before the phi (a structured order puts a block's
 *   dominators and its forward predecessors before it), raw with the root, so it is the template; a back edge's
 *   incoming (its block dominated by the phi's) is referred to by its byte offset's name (the phi is byte-indexed: that
 *   incoming is not raw yet), which a GEP and an identity bitcast of a raw pointer define when emitted
 *   (gep_provenance.rs, core_inst.rs emit_bitcast_resolved: materialize_raw_byte_index, the function having pointer
 *   phis), and a raw select only on its byte path: an arm derived from the phi by GEPs and bitcasts carries the phi's
 *   byte offset, whose alignment the emitter does not know (int_value_alignment 1), so the arm is not word aligned and
 *   the select takes emit_raw_pointer_select_byte. The phi is in no network network_pointees holds (seed_network_pointees:
 *   only a network of one access pointee other than i8, or a WholeVsPart network of null-rooted members; here the phi's
 *   component over pointer phis, selects, bitcasts and freezes has no access pointee, i8 alone, or two or more,
 *   analyze_networks_by_access);
 * - its uses: GEPs (as the base), identity bitcasts, loads (as the address), the class's phis and selects; nothing else
 *   (a cursor passed to a call, stored, compared or converted takes other paths: calls.rs refuses an unmodeled pointer
 *   argument). */

/* the parameter v is, through identity pointer bitcasts, or NULL */
static LLVMValueRef
air_k22_param_of(LLVMValueRef v)
{
   for (unsigned d = 0; d < 16 && v; d++) {
      if (L.LLVMIsAArgument(v))
         return v;
      if (!L.LLVMIsAInstruction(v) || L.LLVMGetInstructionOpcode(v) != OP_BITCAST ||
          L.LLVMGetTypeKind(L.LLVMTypeOf(v)) != TY_POINTER)
         return NULL;
      v = L.LLVMGetOperand(v, 0);
   }
   return NULL;
}

static bool
air_k22_ptr_as(LLVMValueRef v, unsigned *as)
{
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   if (L.LLVMGetTypeKind(ty) != TY_POINTER)
      return false;
   *as = L.LLVMGetPointerAddressSpace(ty);
   return true;
}

/* an identity pointer bitcast (the same address space) */
static bool
air_k22_identity_cast(LLVMValueRef i)
{
   unsigned a, b;
   return L.LLVMGetInstructionOpcode(i) == OP_BITCAST && air_k22_ptr_as(i, &a) &&
          air_k22_ptr_as(L.LLVMGetOperand(i, 0), &b) && a == b;
}

/* a type holding a pointer (raw_buffer.rs type_contains_pointer) */
static bool
air_k23_holds_pointer(LLVMTypeRef ty, unsigned depth)
{
   if (depth > 16)
      return true;
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_POINTER:
      return true;
   case TY_VECTOR: case TY_ARRAY:
      return air_k23_holds_pointer(L.LLVMGetElementType(ty), depth + 1);
   case TY_STRUCT:
      for (unsigned i = 0; i < L.LLVMCountStructElementTypes(ty); i++)
         if (air_k23_holds_pointer(L.LLVMStructGetTypeAtIndex(ty, i), depth + 1))
            return true;
      return false;
   default:
      return false;
   }
}

/* struct { T[0] } (raw_buffer.rs is_zero_wrapper_type) */
static bool
air_k23_zero_wrapper(LLVMTypeRef ty)
{
   return L.LLVMGetTypeKind(ty) == TY_STRUCT && L.LLVMCountStructElementTypes(ty) == 1 &&
          L.LLVMGetTypeKind(L.LLVMStructGetTypeAtIndex(ty, 0)) == TY_ARRAY &&
          L.LLVMGetArrayLength2(L.LLVMStructGetTypeAtIndex(ty, 0)) == 0;
}

/* Round 23, piece 4: a raw buffer with a layout. stage_input/mod.rs types an entry buffer whose pointee is the raw
 * block (is_raw_uint_buffer_block) and that has air.struct_type_info (meta's buffer layout) and access chains as the
 * raw block (BufWrap::Collapsed of it, flat_scalar_element / all_device_buffers_raw / flat_raw_buffer_params), else
 * as the layout's own structure where one of its access chains walks that structure's path (has_struct_chain:
 * buffer_access_chains_match_struct_path, buffer_has_struct_path_access_chain), else as the raw block (Direct). The raw
 * form's access chains are [0, word] of a uint (memory/word_access.rs): they walk the layout's path only where its
 * first member is an array or a vector of 32-bit unsigned integers. So where the first member of air.struct_type_info is
 * a scalar (no array count) or a structure, the block is the raw block, a runtime array, as without a layout (RenderBox's
 * Path::CubicSegment: int count, float recip_n, packed_float2 p1, p2, p3). */
static bool
air_k23_layout_raw_block(struct air_tr *t, LLVMValueRef node)
{
   LLVMValueRef *ops;
   if (!node || !L.LLVMIsAMDNode(node))
      return false;
   const unsigned n = air_md_operands(node, &ops, t->mem);
   const char *first = n ? air_md_string(ops[0]) : NULL;
   if (first && !strcmp(first, "air.struct_type_info"))
      return true;   /* a nested structure: an index of data into it walks no path */
   uint64_t count;
   const char *name = n >= 5 ? air_md_string(ops[3]) : NULL;
   if (!name || !air_md_int(ops[2], &count) || count != 0)
      return false;
   static const char *const scalars[] = { "float", "half", "int", "uint", "short", "ushort", "char", "uchar", "bool",
                                          "long", "ulong" };
   for (unsigned i = 0; i < ARRAY_SIZE(scalars); i++)
      if (!strcmp(name, scalars[i]))
         return true;
   return false;
}

/* the parameters of the module's live functions the emitter surely binds raw (above) */
static struct set *
air_k22_raw_params(struct air_tr *t, struct set *insts)
{
   struct set *raw = _mesa_pointer_set_create(t->mem);
   for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
      if (L.LLVMIsDeclaration(g) || !air_k18_live_fn(t, g))
         continue;
      struct hash_table *roots = _mesa_pointer_hash_table_create(t->mem), *bytes = _mesa_pointer_hash_table_create(t->mem);
      for (unsigned q = 0; q < L.LLVMCountParams(g); q++) {
         LLVMValueRef prm = L.LLVMGetParam(g, q);
         unsigned as;
         if (air_k22_ptr_as(prm, &as) && as >= 1 && as <= 3)
            _mesa_hash_table_insert(roots, prm, prm);
      }
      if (!roots->entries)
         continue;
      for (bool changed = true; changed; ) {
         changed = false;
         for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(g); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
            for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
               if (!_mesa_set_search(insts, i))
                  continue;
               const int op = L.LLVMGetInstructionOpcode(i);
               struct hash_entry *re = NULL, *be = NULL;
               if (op == OP_BITCAST && air_k22_identity_cast(i)) {
                  re = _mesa_hash_table_search(roots, L.LLVMGetOperand(i, 0));
                  be = _mesa_hash_table_search(bytes, L.LLVMGetOperand(i, 0));
                  if (be && !_mesa_hash_table_search(bytes, i))
                     _mesa_hash_table_insert(bytes, i, be->data), changed = true;
               } else if (op == OP_GEP) {
                  re = _mesa_hash_table_search(roots, L.LLVMGetOperand(i, 0));
                  LLVMTypeRef st = L.LLVMGetGEPSourceElementType(i);
                  if (re && L.LLVMGetTypeKind(st) == TY_INTEGER && L.LLVMGetIntTypeWidth(st) == 8 &&
                      !_mesa_hash_table_search(bytes, i))
                     _mesa_hash_table_insert(bytes, i, re->data), changed = true;
               } else if (op == OP_PHI) {
                  /* the incomings' common root (an incoming without one ignored, two roots none); a byte alias when
                   * every incoming is a local one of that root */
                  void *root = NULL;
                  bool conflict = false, all_bytes = true;
                  for (unsigned q = 0; q < L.LLVMCountIncoming(i); q++) {
                     LLVMValueRef in = L.LLVMGetIncomingValue(i, q);
                     struct hash_entry *ie = _mesa_hash_table_search(roots, in);
                     if (ie && root && ie->data != root)
                        conflict = true;
                     if (ie)
                        root = ie->data;
                  }
                  if (conflict)
                     root = NULL;
                  for (unsigned q = 0; q < L.LLVMCountIncoming(i) && root; q++) {
                     struct hash_entry *ie = _mesa_hash_table_search(bytes, L.LLVMGetIncomingValue(i, q));
                     all_bytes &= ie && ie->data == root;
                  }
                  if (root && all_bytes && !_mesa_hash_table_search(bytes, i))
                     _mesa_hash_table_insert(bytes, i, root), changed = true;
                  if (root && !_mesa_hash_table_search(roots, i))
                     _mesa_hash_table_insert(roots, i, root), changed = true;
                  continue;
               }
               if (re && !_mesa_hash_table_search(roots, i))
                  _mesa_hash_table_insert(roots, i, re->data), changed = true;
            }
         }
      }
      set_foreach(insts, e) {
         LLVMValueRef i = (LLVMValueRef)e->key;
         const int op = L.LLVMGetInstructionOpcode(i);
         if ((op != OP_LOAD && op != OP_STORE) || L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(i)) != g)
            continue;
         struct hash_entry *be = _mesa_hash_table_search(bytes, L.LLVMGetOperand(i, op == OP_LOAD ? 0 : 1));
         LLVMTypeRef ty = L.LLVMTypeOf(op == OP_LOAD ? i : L.LLVMGetOperand(i, 0));
         if (be && !(L.LLVMGetTypeKind(ty) == TY_INTEGER && L.LLVMGetIntTypeWidth(ty) == 8))
            _mesa_set_add(raw, be->data);
      }
      /* round 23, piece 4: the sources of each root (infer_raw_buffer_params' sources: the source type of every GEP of a
       * root, the type of every load through the parameter itself or an identity bitcast of it, the type of a stored
       * value holding a pointer): more than one of them that is no zero wrapper (struct { T[0] }), or one holding a
       * pointer, makes it raw (RenderBox's path vertex stages read their CubicSegment buffer both as segments and as
       * float2 pairs); and so does a vector load through a root whose element is one of them or theirs
       * (vector_load_roots, buffer_source_matches_vector_load_elem) */
      struct hash_table *srcs = _mesa_pointer_hash_table_create(t->mem);   /* root -> struct util_dynarray of types */
      struct util_dynarray vloads;
      util_dynarray_init(&vloads, t->mem);
      set_foreach(insts, e) {
         LLVMValueRef i = (LLVMValueRef)e->key;
         if (L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(i)) != g)
            continue;
         const int op = L.LLVMGetInstructionOpcode(i);
         LLVMValueRef root = NULL;
         LLVMTypeRef ty = NULL;
         if (op == OP_GEP) {
            struct hash_entry *re = _mesa_hash_table_search(roots, L.LLVMGetOperand(i, 0));
            root = re ? re->data : NULL;
            ty = L.LLVMGetGEPSourceElementType(i);
         } else if (op == OP_LOAD) {
            LLVMValueRef d = air_k22_param_of(L.LLVMGetOperand(i, 0));
            if (d && _mesa_hash_table_search(roots, d))
               root = d, ty = L.LLVMTypeOf(i);
            struct hash_entry *re = _mesa_hash_table_search(roots, L.LLVMGetOperand(i, 0));
            if (re && L.LLVMGetTypeKind(L.LLVMTypeOf(i)) == TY_VECTOR && L.LLVMGetVectorSize(L.LLVMTypeOf(i)) > 1) {
               util_dynarray_append(&vloads, (LLVMValueRef)re->data);
               util_dynarray_append(&vloads, i);
            }
         } else if (op == OP_STORE) {
            struct hash_entry *re = _mesa_hash_table_search(roots, L.LLVMGetOperand(i, 1));
            if (re && air_k23_holds_pointer(L.LLVMTypeOf(L.LLVMGetOperand(i, 0)), 0))
               root = re->data, ty = L.LLVMTypeOf(L.LLVMGetOperand(i, 0));
         }
         if (!root || !ty)
            continue;
         struct hash_entry *se = _mesa_hash_table_search(srcs, root);
         struct util_dynarray *d = se ? se->data : NULL;
         if (!d) {
            d = rzalloc(t->mem, struct util_dynarray);
            util_dynarray_init(d, t->mem);
            _mesa_hash_table_insert(srcs, root, d);
         }
         bool have = false;
         util_dynarray_foreach(d, LLVMTypeRef, x)
            have |= *x == ty;
         if (!have)
            util_dynarray_append(d, ty);
      }
      hash_table_foreach(srcs, se) {
         unsigned n = 0;
         bool ptr = false;
         util_dynarray_foreach((struct util_dynarray *)se->data, LLVMTypeRef, x) {
            n += !air_k23_zero_wrapper(*x);
            ptr |= air_k23_holds_pointer(*x, 0);
         }
         if (n > 1 || ptr)
            _mesa_set_add(raw, se->key);
      }
      for (unsigned q = 0; q + 1 < util_dynarray_num_elements(&vloads, LLVMValueRef); q += 2) {
         LLVMValueRef root = *util_dynarray_element(&vloads, LLVMValueRef, q);
         LLVMTypeRef elem = L.LLVMGetElementType(L.LLVMTypeOf(*util_dynarray_element(&vloads, LLVMValueRef, q + 1)));
         struct hash_entry *se = _mesa_hash_table_search(srcs, root);
         if (!se)
            continue;
         util_dynarray_foreach((struct util_dynarray *)se->data, LLVMTypeRef, x) {
            LLVMTypeRef sx = *x;
            if ((L.LLVMGetTypeKind(sx) == TY_VECTOR && L.LLVMGetVectorSize(sx) > 1 && L.LLVMGetElementType(sx) == elem) ||
                sx == elem)
               _mesa_set_add(raw, root);
         }
      }
   }
   /* propagate_raw_buffer_params over raw_param_call_edges (the argument the caller's parameter, through identity
    * bitcasts; the caller's parameter, the argument and the callee's parameter in one address space) */
   for (bool changed = true; changed; ) {
      changed = false;
      set_foreach(insts, e) {
         LLVMValueRef c = (LLVMValueRef)e->key;
         if (L.LLVMGetInstructionOpcode(c) != OP_CALL)
            continue;
         LLVMValueRef callee = L.LLVMGetCalledValue(c);
         if (!callee || !L.LLVMIsAFunction(callee) || L.LLVMIsDeclaration(callee))
            continue;
         for (unsigned a = 0; a < L.LLVMGetNumArgOperands(c) && a < L.LLVMCountParams(callee); a++) {
            LLVMValueRef arg = L.LLVMGetOperand(c, a), cp = air_k22_param_of(arg), ep = L.LLVMGetParam(callee, a);
            unsigned x, y, z;
            if (!cp || !air_k22_ptr_as(cp, &x) || !air_k22_ptr_as(arg, &y) || !air_k22_ptr_as(ep, &z) || x != y || y != z)
               continue;
            const bool rc = _mesa_set_search(raw, cp) != NULL, re = _mesa_set_search(raw, ep) != NULL;
            if (rc != re) {
               _mesa_set_add(raw, rc ? ep : cp);
               changed = true;
            }
         }
      }
   }
   return raw;
}

/* block h dominates block b in fn's live CFG (the view's successors): b is not reached from the entry without h */
static bool
air_k22_dominates(const struct air_tr *t, LLVMValueRef fn, LLVMBasicBlockRef h, LLVMBasicBlockRef b)
{
   if (h == b)
      return true;
   struct set *seen = _mesa_pointer_set_create(NULL);
   LLVMBasicBlockRef stack[K16_MAX_NODES * 2];
   unsigned top = 0;
   LLVMBasicBlockRef e0 = L.LLVMGetEntryBasicBlock(fn);
   bool reached = false;
   if (e0 != h) {
      stack[top++] = e0;
      _mesa_set_add(seen, e0);
   }
   while (top && !reached) {
      LLVMBasicBlockRef x = stack[--top];
      if (x == b) {
         reached = true;
         break;
      }
      LLVMValueRef term = L.LLVMGetBasicBlockTerminator(x);
      LLVMBasicBlockRef s[K16_MAX_CASES + 2];
      const unsigned n = term ? air_k18_succs(t, term, s, ARRAY_SIZE(s)) : 0;
      bool full = false;
      for (unsigned q = 0; q < n && q < ARRAY_SIZE(s); q++)
         if (s[q] != h && !_mesa_set_search(seen, s[q]) && air_k18_live_block(t, s[q])) {
            if (top == ARRAY_SIZE(stack)) {
               full = true;
               break;
            }
            _mesa_set_add(seen, s[q]);
            stack[top++] = s[q];
         }
      if (n > ARRAY_SIZE(s) || full) {
         _mesa_set_destroy(seen, NULL);
         return true;   /* not known: every caller reads "dominates" as the stricter answer */
      }
   }
   _mesa_set_destroy(seen, NULL);
   return !reached;
}

/* derived from `phi` through GEPs and identity bitcasts only */
static bool
air_k22_from(LLVMValueRef v, LLVMValueRef phi)
{
   for (unsigned d = 0; d < 32 && v; d++) {
      if (v == phi)
         return true;
      if (!L.LLVMIsAInstruction(v))
         return false;
      const int op = L.LLVMGetInstructionOpcode(v);
      if (op != OP_GEP && !(op == OP_BITCAST && air_k22_identity_cast(v)))
         return false;
      v = L.LLVMGetOperand(v, 0);
   }
   return false;
}

/* the type a GEP's result points to (gep_pointee): its source element type indexed by its indices after the first */
static LLVMTypeRef
air_k22_gep_pointee(LLVMValueRef gep)
{
   LLVMTypeRef ty = L.LLVMGetGEPSourceElementType(gep);
   for (int o = 2; o < L.LLVMGetNumOperands(gep) && ty; o++) {
      const int kind = L.LLVMGetTypeKind(ty);
      LLVMValueRef index = L.LLVMGetOperand(gep, o);
      if (kind == TY_STRUCT) {
         if (!L.LLVMIsAConstantInt(index))
            return NULL;
         ty = L.LLVMStructGetTypeAtIndex(ty, (unsigned)L.LLVMConstIntGetZExtValue(index));
      } else if (kind == TY_ARRAY || kind == TY_VECTOR) {
         ty = L.LLVMGetElementType(ty);
      } else {
         return NULL;
      }
   }
   return ty;
}

/* no GEP index of v's indices addresses a structure's member with a value (apply_raw_gep's unmodelable) */
static bool
air_k22_gep_modelable(LLVMValueRef gep)
{
   LLVMTypeRef ty = L.LLVMGetGEPSourceElementType(gep);
   for (int o = 2; o < L.LLVMGetNumOperands(gep); o++) {
      const int kind = L.LLVMGetTypeKind(ty);
      LLVMValueRef index = L.LLVMGetOperand(gep, o);
      if (kind == TY_STRUCT) {
         if (!L.LLVMIsAConstantInt(index))
            return false;
         ty = L.LLVMStructGetTypeAtIndex(ty, (unsigned)L.LLVMConstIntGetZExtValue(index));
      } else if (kind == TY_ARRAY || kind == TY_VECTOR) {
         ty = L.LLVMGetElementType(ty);
      } else {
         return false;
      }
   }
   return true;
}

/* the module makes no pointer by a load or an inttoptr (requires_device_address_model's addresses; its atomic rules are
 * part 1's refusal of every atomic call) */
static bool
air_k22_no_addresses(struct set *insts)
{
   set_foreach(insts, e) {
      LLVMValueRef i = (LLVMValueRef)e->key;
      const int op = L.LLVMGetInstructionOpcode(i);
      if ((op == OP_LOAD && L.LLVMGetTypeKind(L.LLVMTypeOf(i)) == TY_POINTER) || op == OP_INTTOPTR)
         return false;
      if (op == OP_LOAD && L.LLVMGetTypeKind(L.LLVMTypeOf(i)) == TY_VECTOR &&
          L.LLVMGetTypeKind(L.LLVMGetElementType(L.LLVMTypeOf(i))) == TY_POINTER)
         return false;
   }
   return true;
}

/* A select of two pointers into one structured buffer (RenderBox's Gradient::color_out picks one of its Tables' two
 * arrays: select %c, gep %tables 0 0, gep %tables 0 1): no raw cursor, but a path of the emitter that changes no other
 * buffer's access chains and no tier. Read for this shape: emit_select_resolved finds no deferred arm; raw, the
 * parameter's GEPs are raw and emit_raw_pointer_select_index makes it an offset select (as above); not raw,
 * record_cross_storage_pointer_select and record_incompatible_pointee_load_select decline (one storage, one pointee),
 * pointer_merge_meta merges the arms' equal metas (the parameter's StorageBuffer storage, the GEPs' pointee, or their
 * network's one pointee), no arm is null or of another actual storage, and record_selected_storage_pointer defers it
 * (selected_pointers: not a pointer phi's incoming). A GEP of it is emit_selected_pointer_gep's equal-storage path (no
 * null arm, no access tree, no raw arm): an access chain of each arm and a selected load pointer, and a load of that
 * is emit_selected_pointer_load: a load of each arm and an OpSelect of the values. inline_pointer_select_consumers
 * inlines only a callee a pointer select is passed to. The class: both arms GEPs of constant indices of one pointer
 * parameter (device address space; through identity bitcasts) with one pointee that is no pointer; the select used only
 * by GEPs (as the base) used only by loads (as the address). Its buffer is not covered by it (its uses are not ported:
 * asked as before) */
static bool
air_k22_storage_select(struct air_k16 *k, LLVMValueRef v)
{
   unsigned as;
   if (L.LLVMGetInstructionOpcode(v) != OP_SELECT || !air_k22_ptr_as(v, &as) || as != 1)
      return false;
   LLVMValueRef fn = L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(v)), prm = NULL;
   LLVMTypeRef pt = NULL;
   for (unsigned a = 1; a <= 2; a++) {
      LLVMValueRef arm = L.LLVMGetOperand(v, a);
      if (!L.LLVMIsAInstruction(arm) || L.LLVMGetInstructionOpcode(arm) != OP_GEP || !_mesa_set_search(k->p->insts, arm))
         return false;
      for (int o = 1; o < L.LLVMGetNumOperands(arm); o++)
         if (!L.LLVMIsAConstantInt(L.LLVMGetOperand(arm, o)))
            return false;
      LLVMValueRef base = air_k22_param_of(L.LLVMGetOperand(arm, 0));
      bool mine = false;
      for (unsigned q = 0; base && q < L.LLVMCountParams(fn); q++)
         mine |= L.LLVMGetParam(fn, q) == base;
      if (!mine || (prm && prm != base))
         return false;
      prm = base;
      LLVMTypeRef ty = air_k22_gep_pointee(arm);
      if (!ty || L.LLVMGetTypeKind(ty) == TY_POINTER || (pt && pt != ty) || !air_k22_gep_modelable(arm))
         return false;
      pt = ty;
   }
   for (LLVMUseRef us = L.LLVMGetFirstUse(v); us; us = L.LLVMGetNextUse(us)) {
      LLVMValueRef g = L.LLVMGetUser(us);
      if (!_mesa_set_search(k->p->insts, g))
         continue;
      if (L.LLVMGetInstructionOpcode(g) != OP_GEP || L.LLVMGetOperand(g, 0) != v)
         return false;
      for (LLVMUseRef u2 = L.LLVMGetFirstUse(g); u2; u2 = L.LLVMGetNextUse(u2)) {
         LLVMValueRef ld = L.LLVMGetUser(u2);
         if (_mesa_set_search(k->p->insts, ld) && (L.LLVMGetInstructionOpcode(ld) != OP_LOAD || L.LLVMGetOperand(ld, 0) != g))
            return false;
      }
   }
   return true;
}

/* The ids an access chain of a raw root reaches through a cursor of the class (data_dependent's budget counts each
 * distinct id once): the chain's own operands (the word array's member 0, the word index's UDiv by 4 or the byte offset
 * of a word access not aligned, the second word's IAdd of 1: memory/word_access.rs, at most 5) and the cursor's byte
 * offset as emit_raw_byte_index (or emit_raw_word_index) writes it: one OpConstant for the constant part (apply_raw_gep
 * folds a GEP's constant indices into it: no id of their own), and for each dynamic term its value, its conversion to
 * 32 bits, its stride's IMul and OpConstant and the IAdd (at most 4 besides the value); a phi's offset the OpPhi, its
 * term's 4 and for each incoming its OpCopyObject or edge arithmetic (2) besides the incoming's offset; a select's the
 * OpSelect and its term's 4, its condition and both arms' offsets. Values (indices, conditions) as part 1 counts them
 * (air_k16_index). Returns false when a value is not ported */
static bool
air_k22_raw_ids(struct air_k16 *k, LLVMValueRef v, struct set *seen, unsigned *ids, unsigned depth)
{
   for (; v && depth < 64; depth++) {
      if (!L.LLVMIsAInstruction(v)) {
         struct hash_entry *pe = _mesa_hash_table_search(k->param_of, v);
         *ids += 1;   /* the constant part */
         if (!pe)
            return true;   /* the entry's buffer argument */
         struct hash_entry *fe = _mesa_hash_table_search(k->param_fn, v);
         struct hash_entry *ce = fe ? _mesa_hash_table_search(k->calls, fe->data) : NULL;
         if (!ce)
            return false;
         const unsigned index = (unsigned)(uintptr_t)pe->data - 1;
         util_dynarray_foreach((struct util_dynarray *)ce->data, LLVMValueRef, call) {
            if (index >= L.LLVMGetNumArgOperands(*call) ||
                !air_k22_raw_ids(k, L.LLVMGetOperand(*call, index), seen, ids, depth + 1))
               return false;
         }
         return true;
      }
      if (!_mesa_set_search(k->p->insts, v))
         return false;
      const int op = L.LLVMGetInstructionOpcode(v);
      if (op == OP_BITCAST && air_k22_identity_cast(v)) {
         v = L.LLVMGetOperand(v, 0);
         continue;
      }
      if (op == OP_GEP) {
         *ids += 1;   /* this offset's constant part */
         for (int o = 1; o < L.LLVMGetNumOperands(v); o++) {
            LLVMValueRef index = L.LLVMGetOperand(v, o);
            bool literal;
            LLVMValueRef folded = air_k18_value(k->p->t, index, &literal);
            if (L.LLVMIsAConstantInt(index) || literal || (folded && L.LLVMIsAConstantInt(folded)))
               continue;
            *ids += 4;
            if (L.LLVMGetTypeKind(L.LLVMTypeOf(index)) != TY_INTEGER || !air_k16_index(k, index, seen, ids, 0))
               return false;
         }
         v = L.LLVMGetOperand(v, 0);
         continue;
      }
      if ((op == OP_PHI || op == OP_SELECT) && k->raw && _mesa_set_search(k->raw, v)) {
         if (_mesa_set_search(seen, v))
            return true;
         _mesa_set_add(seen, v);
         *ids += 5;
         if (op == OP_SELECT)
            return air_k16_index(k, L.LLVMGetOperand(v, 0), seen, ids, 0) &&
                   air_k22_raw_ids(k, L.LLVMGetOperand(v, 1), seen, ids, depth + 1) &&
                   air_k22_raw_ids(k, L.LLVMGetOperand(v, 2), seen, ids, depth + 1);
         *ids += air_k16_carry(k->p->t, v);
         if (air_k16_boundary(k->p->t, v))
            return false;
         for (unsigned q = 0; q < L.LLVMCountIncoming(v); q++) {
            if (!air_k18_incoming(k->p->t, L.LLVMGetIncomingBlock(v, q), L.LLVMGetInstructionParent(v)) ||
                air_k23_dead(k, L.LLVMGetIncomingBlock(v, q)))
               continue;
            *ids += 2;
            if (!air_k22_raw_ids(k, L.LLVMGetIncomingValue(v, q), seen, ids, depth + 1))
               return false;
         }
         return true;
      }
      return false;
   }
   return false;
}

/* an access through `ptr` reaches a cursor of the class (its chains counted as raw ones) */
static bool
air_k22_through_raw(struct air_k16 *k, LLVMValueRef v)
{
   for (unsigned d = 0; d < 64 && v && L.LLVMIsAInstruction(v); d++) {
      const int op = L.LLVMGetInstructionOpcode(v);
      if (k->raw && _mesa_set_search(k->raw, v))
         return true;
      if (op != OP_GEP && !(op == OP_BITCAST && air_k22_identity_cast(v)))
         return false;
      v = L.LLVMGetOperand(v, 0);
   }
   return false;
}

#define K22_NO(why) do { t->k16_why = (why); return false; } while (0)

/* v (a pointer phi or select of a live helper or the entry) as the class above */
/* Round 23, piece 4: emitter/pointers/phi_merge.rs raw_only_induction_phi, as it reads phi P's incomings when it emits P
 * (raw_induction_arm): an incoming already emitted raw of P's root holds (raw_offsets: the root parameter, a forward
 * edge's value, a value whose block strictly dominates P's: every pointer of the class's network derives from the raw
 * root, so the emitter made it raw); P itself, or a value being proved, holds; a GEP not yet emitted holds as its base
 * does (forward_geps); a select holds where one arm is P and the other a chain of GEPs down to P
 * (forward_select_recurrence_gep, forward_gep_chain_rooted_at); a phi as all its incomings do; anything else not. */
static bool
air_k23_induction_arm(struct air_k16 *k, LLVMValueRef phi, LLVMValueRef root, LLVMValueRef x, struct set *proving,
                      unsigned depth)
{
   struct air_tr *t = k->p->t;
   if (depth > 32)
      return false;
   if (x == phi || _mesa_set_search(proving, x))
      return true;
   if (L.LLVMIsAArgument(x))
      return x == root;
   if (L.LLVMIsAConstantPointerNull(x))
      return true;   /* LlValue::Zero */
   if (!L.LLVMIsAInstruction(x))
      return false;
   LLVMBasicBlockRef pb = L.LLVMGetInstructionParent(phi), xb = L.LLVMGetInstructionParent(x);
   LLVMValueRef fn = L.LLVMGetBasicBlockParent(pb);
   if (xb != pb && air_k22_dominates(t, fn, xb, pb))
      return true;   /* emitted before P, raw */
   _mesa_set_add(proving, x);
   switch (L.LLVMGetInstructionOpcode(x)) {
   case OP_GEP:
      return air_k23_induction_arm(k, phi, root, L.LLVMGetOperand(x, 0), proving, depth + 1);
   case OP_SELECT: {
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(x)) != TY_POINTER)
         return false;
      LLVMValueRef a = L.LLVMGetOperand(x, 1), b = L.LLVMGetOperand(x, 2);
      LLVMValueRef adv = a == phi ? b : b == phi ? a : NULL;
      for (unsigned d = 0; adv && d < 64; d++) {
         if (!L.LLVMIsAInstruction(adv) || L.LLVMGetInstructionOpcode(adv) != OP_GEP)
            return false;
         adv = L.LLVMGetOperand(adv, 0);
         if (adv == phi)
            return true;
      }
      return false;
   }
   case OP_PHI:
      for (unsigned q = 0; q < L.LLVMCountIncoming(x); q++)
         if (air_k18_incoming(t, L.LLVMGetIncomingBlock(x, q), xb) &&
             !air_k23_induction_arm(k, phi, root, L.LLVMGetIncomingValue(x, q), proving, depth + 1))
            return false;
      return true;
   default:
      return false;
   }
}

static bool
air_k23_raw_induction(struct air_k16 *k, LLVMValueRef phi, LLVMValueRef root)
{
   struct air_tr *t = k->p->t;
   LLVMBasicBlockRef pb = L.LLVMGetInstructionParent(phi);
   LLVMValueRef fn = L.LLVMGetBasicBlockParent(pb);
   struct set *proving = _mesa_pointer_set_create(t->mem);
   for (unsigned q = 0; q < L.LLVMCountIncoming(phi); q++) {
      LLVMBasicBlockRef from = L.LLVMGetIncomingBlock(phi, q);
      if (!air_k18_incoming(t, from, pb))
         continue;
      if (!air_k22_dominates(t, fn, pb, from))
         continue;   /* a forward edge: its value emitted before P, raw */
      if (!air_k23_induction_arm(k, phi, root, L.LLVMGetIncomingValue(phi, q), proving, 0))
         return false;
   }
   return true;
}

static bool
air_k22_cursor(struct air_k16 *k, struct set *multi, struct set *rawp, LLVMValueRef v)
{
   struct air_tr *t = k->p->t;
   const int vop = L.LLVMGetInstructionOpcode(v);
   LLVMBasicBlockRef vb = L.LLVMGetInstructionParent(v);
   LLVMValueRef fn = L.LLVMGetBasicBlockParent(vb);
   unsigned as;
   if (!air_k22_ptr_as(v, &as) || (as != 1 && as != 2))
      K22_NO("a pointer phi or select of another address space");
   if (fn != k->entry && !_mesa_set_search(multi, fn))
      K22_NO("a pointer phi or select in a function not planned");
   /* the root: one raw parameter of fn */
   LLVMValueRef root = NULL, stack[256];
   unsigned top = 0;
   struct set *net = _mesa_pointer_set_create(t->mem);
   stack[top++] = v;
   _mesa_set_add(net, v);
   while (top) {
      LLVMValueRef u = stack[--top];
      if (L.LLVMIsAArgument(u)) {
         bool mine = false;
         for (unsigned q = 0; q < L.LLVMCountParams(fn); q++)
            mine |= L.LLVMGetParam(fn, q) == u;
         if (!mine || (root && root != u))
            K22_NO("a pointer phi or select of more than one root");
         root = u;
         continue;
      }
      if (!L.LLVMIsAInstruction(u) || !_mesa_set_search(k->p->insts, u) ||
          L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(u)) != fn)
         K22_NO("a pointer phi or select of a value that is no cursor of a parameter");
      const int op = L.LLVMGetInstructionOpcode(u);
      LLVMValueRef next[2 * K16_MAX_SUCC];
      unsigned nn = 0;
      if (op == OP_BITCAST && air_k22_identity_cast(u))
         next[nn++] = L.LLVMGetOperand(u, 0);
      else if (op == OP_GEP) {
         if (!air_k22_gep_modelable(u))
            K22_NO("a cursor's GEP indexing a structure with a value");
         next[nn++] = L.LLVMGetOperand(u, 0);
      } else if (op == OP_SELECT && L.LLVMGetTypeKind(L.LLVMTypeOf(u)) == TY_POINTER) {
         next[nn++] = L.LLVMGetOperand(u, 1);
         next[nn++] = L.LLVMGetOperand(u, 2);
      } else if (op == OP_PHI && L.LLVMGetTypeKind(L.LLVMTypeOf(u)) == TY_POINTER) {
         if (L.LLVMCountIncoming(u) > ARRAY_SIZE(next))
            K22_NO("a pointer phi of too many incomings");
         for (unsigned q = 0; q < L.LLVMCountIncoming(u); q++)
            if (air_k18_incoming(t, L.LLVMGetIncomingBlock(u, q), L.LLVMGetInstructionParent(u)))
               next[nn++] = L.LLVMGetIncomingValue(u, q);
      } else {
         K22_NO("a pointer phi or select of a value that is no cursor of a parameter");
      }
      for (unsigned q = 0; q < nn; q++)
         if (!_mesa_set_search(net, next[q])) {
            if (top == ARRAY_SIZE(stack))
               K22_NO("a pointer phi or select of too many cursors");
            _mesa_set_add(net, next[q]);
            stack[top++] = next[q];
         }
   }
   unsigned ras;
   if (!root || !_mesa_set_search(rawp, root) || !air_k22_ptr_as(root, &ras) || ras != as)
      K22_NO("a pointer phi or select of a parameter not surely raw");
   /* a phi's back edges: an incoming the emitter names by its byte offset before it is emitted */
   if (vop == OP_PHI)
      for (unsigned q = 0; q < L.LLVMCountIncoming(v); q++) {
         LLVMBasicBlockRef from = L.LLVMGetIncomingBlock(v, q);
         LLVMValueRef in = L.LLVMGetIncomingValue(v, q);
         if (!air_k18_incoming(t, from, vb) || !air_k22_dominates(t, fn, vb, from) || in == v)
            continue;
         const int iop = L.LLVMIsAInstruction(in) ? L.LLVMGetInstructionOpcode(in) : -1;
         if (iop == OP_GEP || (iop == OP_BITCAST && air_k22_identity_cast(in)))
            continue;
         if (iop == OP_SELECT && (air_k22_from(L.LLVMGetOperand(in, 1), v) || air_k22_from(L.LLVMGetOperand(in, 2), v)))
            continue;
         K22_NO("a pointer phi's back edge of a value whose byte offset is not named");
      }
   /* network_pointees: the component over pointer phis, selects, bitcasts and freezes, its access pointees */
   if (vop == OP_PHI) {
      struct set *comp = _mesa_pointer_set_create(t->mem);
      LLVMTypeRef seen_ty[2] = { NULL, NULL };
      unsigned nty = 0;
      top = 0;
      stack[top++] = v;
      _mesa_set_add(comp, v);
      while (top) {
         LLVMValueRef m = stack[--top];
         LLVMValueRef adj[2 * K16_MAX_SUCC + 2];
         unsigned na = 0;
         if (L.LLVMIsAInstruction(m)) {
            const int op = L.LLVMGetInstructionOpcode(m);
            if (op == OP_PHI && L.LLVMGetTypeKind(L.LLVMTypeOf(m)) == TY_POINTER)
               for (unsigned q = 0; q < L.LLVMCountIncoming(m) && na < ARRAY_SIZE(adj); q++)
                  adj[na++] = L.LLVMGetIncomingValue(m, q);
            else if (op == OP_SELECT && L.LLVMGetTypeKind(L.LLVMTypeOf(m)) == TY_POINTER)
               adj[na++] = L.LLVMGetOperand(m, 1), adj[na++] = L.LLVMGetOperand(m, 2);
            else if ((op == OP_BITCAST && air_k22_identity_cast(m)) || op == OP_FREEZE)
               adj[na++] = L.LLVMGetOperand(m, 0);
         }
         for (LLVMUseRef us = L.LLVMGetFirstUse(m); us; us = L.LLVMGetNextUse(us)) {
            LLVMValueRef user = L.LLVMGetUser(us);
            if (!_mesa_set_search(k->p->insts, user))
               continue;
            const int op = L.LLVMGetInstructionOpcode(user);
            LLVMTypeRef ty = NULL;
            if (op == OP_LOAD)
               ty = L.LLVMTypeOf(user);
            else if (op == OP_STORE && L.LLVMGetOperand(user, 1) == m)
               ty = L.LLVMTypeOf(L.LLVMGetOperand(user, 0));
            else if (op == OP_GEP && L.LLVMGetOperand(user, 0) == m)
               ty = L.LLVMGetGEPSourceElementType(user);
            if (ty && nty < 2 && ty != seen_ty[0])
               seen_ty[nty++] = ty;
            if (L.LLVMGetTypeKind(L.LLVMTypeOf(user)) == TY_POINTER &&
                ((op == OP_PHI) || (op == OP_SELECT && L.LLVMGetOperand(user, 0) != m) ||
                 (op == OP_BITCAST && air_k22_identity_cast(user)) || op == OP_FREEZE) && na < ARRAY_SIZE(adj))
               adj[na++] = user;
         }
         if (L.LLVMIsAInstruction(m) && L.LLVMGetInstructionOpcode(m) == OP_GEP) {
            LLVMTypeRef ty = air_k22_gep_pointee(m);
            if (!ty)
               K22_NO("a cursor's GEP whose pointee is not read");
            if (nty < 2 && ty != seen_ty[0])
               seen_ty[nty++] = ty;
         }
         for (unsigned q = 0; q < na; q++)
            if ((L.LLVMIsAInstruction(adj[q]) || L.LLVMIsAArgument(adj[q])) && !_mesa_set_search(comp, adj[q])) {
               if (top == ARRAY_SIZE(stack))
                  K22_NO("a pointer network too large");
               _mesa_set_add(comp, adj[q]);
               stack[top++] = adj[q];
            }
      }
      /* Uniform (one pointee): seed_network_pointees passes over a network of no pointee or of i8 alone; any other
       * one may enter network_pointees (raw_only_induction_phi then decides: not ported) */
      const bool byte_only = nty == 1 && L.LLVMGetTypeKind(seen_ty[0]) == TY_INTEGER && L.LLVMGetIntTypeWidth(seen_ty[0]) == 8;
      /* round 23, piece 4: emit_raw_pointer_phi takes a phi of network_pointees too where raw_only_induction_phi holds
       * (RenderBox's path vertex stages: a binary search over their CubicSegment buffer, a phi of the segments' cursor
       * and its select recurrence); either way the phi is raw then (air_k23_raw_induction) */
      if (nty == 1 && !byte_only && !air_k23_raw_induction(k, v, root))
         K22_NO("a pointer phi whose network has one access pointee (network_pointees)");
   }
   /* its uses */
   for (LLVMUseRef us = L.LLVMGetFirstUse(v); us; us = L.LLVMGetNextUse(us)) {
      LLVMValueRef user = L.LLVMGetUser(us);
      if (!_mesa_set_search(k->p->insts, user))
         continue;
      const int op = L.LLVMGetInstructionOpcode(user);
      const bool ok = (op == OP_GEP && L.LLVMGetOperand(user, 0) == v) || (op == OP_BITCAST && air_k22_identity_cast(user)) ||
                      (op == OP_LOAD && L.LLVMGetOperand(user, 0) == v) ||
                      (op == OP_PHI && L.LLVMGetTypeKind(L.LLVMTypeOf(user)) == TY_POINTER) ||
                      (op == OP_SELECT && L.LLVMGetOperand(user, 0) != v && L.LLVMGetTypeKind(L.LLVMTypeOf(user)) == TY_POINTER);
      if (!ok)
         K22_NO("a raw cursor's phi or select used other than as an address");
   }
   return true;
}

/* ---- Round 22, part 1c (kept): a buffer part 1 decides kept ----------------------------------------------------------
 * kept_roots keeps a root whose block holds a runtime array, an access chain of which has an index data_dependent calls
 * data, and whose pointers reach only access chains, loads, stores and OpArrayLength. Part 1's gates (the CFGs planned
 * as the class, nothing constructed, every helper spliced, no pointer phi or select but air_k22_cursor's, no store
 * through a buffer) leave every pointer of an asked buffer whose uses part 1 follows an access chain or a load's
 * address in the final module. This decides such a buffer kept where, besides, (1) its block surely holds a runtime
 * array read as 32-bit words: an unsized device buffer without air.struct_type_info whose entry parameter the emitter
 * binds raw (air_k22_raw_params: the word array struct { uint[] }, stage_input/mod.rs BufWrap::Direct without a layout);
 * (2) one of its loads surely stays: its block surely survives the finish's prune_constant_cfg (constfold/prune.rs:
 * fold_branches folds an OpBranchConditional whose condition forward_eval makes a constant, prune_unreachable drops what
 * is no longer reached, an OpSwitch is never folded: air_k22_alive) and DCE (its value surely reaches the condition of
 * a branch of such a block through values forward_eval never makes constant: air_k22_live); (3) that load's access
 * chain surely has an index of data (air_k22_addr_sure: a GEP index, a cursor phi's incoming offset on an edge that
 * surely stays, a cursor select's condition). 'Surely data' (air_k22_sure): a load through a buffer, and what is
 * computed from one by values forward_eval (constfold/eval.rs) never makes a constant, its lattice's Bottom: an
 * instruction it does not evaluate (a load other than a global constant's, float arithmetic and comparisons, OpExtInst,
 * conversions between floats and integers, a left shift, a division), or one it evaluates with a Bottom operand (IAdd,
 * IMul, ISub, the bitwise and, or and xor, a right shift, the equality and signed comparisons, integer conversions; an
 * unsigned comparison only with no constant operand, as ucmp_fold folds x < 0 and its kin; a select by a Bottom
 * condition), a phi all of whose incomings are, a helper's parameter through its one call's argument (the splice puts
 * the argument there). data_dependent follows every one of those operands to the load. */

/* the one live call of helper fn, or NULL */
static LLVMValueRef
air_k22_one_call(struct air_k16 *k, LLVMValueRef fn)
{
   struct hash_entry *ce = _mesa_hash_table_search(k->calls, fn);
   const struct util_dynarray *sites = ce ? ce->data : NULL;
   return sites && util_dynarray_num_elements(sites, LLVMValueRef) == 1 ? *util_dynarray_element(sites, LLVMValueRef, 0)
                                                                        : NULL;
}

static bool
air_k22_sure(struct air_k16 *k, LLVMValueRef v, struct set *visiting, unsigned depth)
{
   bool literal;
   if (!v || depth > 48)
      return false;
   LLVMValueRef f = air_k18_value(k->p->t, v, &literal);
   if (literal || !f)
      return false;
   v = f;
   struct hash_entry *pe = _mesa_hash_table_search(k->param_of, v);
   if (pe) {
      struct hash_entry *fe = _mesa_hash_table_search(k->param_fn, v);
      LLVMValueRef call = fe ? air_k22_one_call(k, fe->data) : NULL;
      const unsigned index = (unsigned)(uintptr_t)pe->data - 1;
      return call && index < L.LLVMGetNumArgOperands(call) && air_k22_sure(k, L.LLVMGetOperand(call, index), visiting, depth + 1);
   }
   /* round 23, piece 4: for a branch's survival (air_k22_alive) what counts is forward_eval's Bottom alone: a stage
    * input is an OpLoad of an Input variable, which it never evaluates (no data to data_dependent, so not for a kept
    * buffer's index) */
   if (k->bottom && _mesa_set_search(k->inputs, v))
      return true;
   if (!L.LLVMIsAInstruction(v) || !_mesa_set_search(k->p->insts, v))
      return false;
   const int op = L.LLVMGetInstructionOpcode(v);
   switch (op) {
   case OP_LOAD:
      return air_pre_mask(k->p->ptr, L.LLVMGetOperand(v, 0)) && !air_pre_alloca(k->p, L.LLVMGetOperand(v, 0));
   case OP_ZEXT: case OP_SEXT: case OP_TRUNC: case OP_ADD: case OP_SUB: case OP_MUL: case OP_SHL: case OP_LSHR:
   case OP_ASHR: case OP_AND: case OP_OR: case OP_XOR: case OP_UDIV: case OP_SDIV: case OP_UREM: case OP_SREM:
   case OP_FADD: case OP_FSUB: case OP_FMUL: case OP_FDIV: case OP_FREM: case OP_FNEG: case OP_FPEXT: case OP_FPTRUNC:
   case OP_FPTOUI: case OP_FPTOSI: case OP_UITOFP: case OP_SITOFP: case OP_FCMP: case OP_FREEZE: case OP_EXTRACTELEMENT:
      break;
   case OP_ICMP: {
      const int pred = L.LLVMGetICmpPredicate(v);
      if (pred == ICMP_UGT || pred == ICMP_UGE || pred == ICMP_ULT || pred == ICMP_ULE)
         for (unsigned o = 0; o < 2; o++) {
            bool lit;
            LLVMValueRef x = air_k18_value(k->p->t, L.LLVMGetOperand(v, o), &lit);
            if (lit || !x || !L.LLVMIsAInstruction(x))
               return false;   /* a constant operand: ucmp_fold may fold it */
         }
      break;
   }
   case OP_SELECT:
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(v)) == TY_POINTER)
         return false;
      return air_k22_sure(k, L.LLVMGetOperand(v, 0), visiting, depth + 1) ||
             (air_k22_sure(k, L.LLVMGetOperand(v, 1), visiting, depth + 1) &&
              air_k22_sure(k, L.LLVMGetOperand(v, 2), visiting, depth + 1));
   case OP_PHI: {
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(v)) == TY_POINTER)
         return false;
      if (_mesa_set_search(visiting, v))
         return true;   /* the phi itself: its other incomings decide */
      _mesa_set_add(visiting, v);
      bool any = false, all = true;
      for (unsigned q = 0; q < L.LLVMCountIncoming(v) && all; q++) {
         if (!air_k18_incoming(k->p->t, L.LLVMGetIncomingBlock(v, q), L.LLVMGetInstructionParent(v)))
            continue;
         LLVMValueRef in = L.LLVMGetIncomingValue(v, q);
         if (in == v)
            continue;
         all = air_k22_sure(k, in, visiting, depth + 1);
         any |= all;
      }
      _mesa_set_remove_key(visiting, v);
      return any && all;
   }
   case OP_CALL: {
      LLVMValueRef callee = L.LLVMGetCalledValue(v);
      const char *name = callee && L.LLVMIsAFunction(callee) && L.LLVMIsDeclaration(callee) ? air_name(callee, NULL) : "";
      if (!air_starts(name, "air.") && !air_starts(name, "llvm."))
         return false;
      if (k->p->t->k23_null && _mesa_set_search(k->p->t->k23_null, v))
         return false;   /* round 23, piece 3: a disabled texture's sample, a constant (lower_null_texture_result) */
      for (unsigned i = 0; i < L.LLVMGetNumArgOperands(v); i++)
         if (air_k22_sure(k, L.LLVMGetOperand(v, i), visiting, depth + 1))
            return true;
      return false;
   }
   default:
      return false;
   }
   for (int i = 0; i < L.LLVMGetNumOperands(v); i++)
      if (air_k22_sure(k, L.LLVMGetOperand(v, i), visiting, depth + 1))
         return true;
   return false;
}

/* the live CFG of fn (the view's) has no cycle */
static bool
air_k22_acyclic(const struct air_tr *t, LLVMValueRef fn)
{
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(fn); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
      if (!air_k18_live_block(t, bb))
         continue;
      LLVMValueRef term = L.LLVMGetBasicBlockTerminator(bb);
      LLVMBasicBlockRef s[K16_MAX_CASES + 2];
      const unsigned n = term ? air_k18_succs(t, term, s, ARRAY_SIZE(s)) : 0;
      if (n > ARRAY_SIZE(s))
         return false;
      for (unsigned q = 0; q < n; q++)
         if (air_k22_dominates(t, fn, s[q], bb))
            return false;
   }
   return true;
}

/* b post-dominates a in fn's live CFG: no path from a reaches a return without b */
static bool
air_k22_postdom(const struct air_tr *t, LLVMBasicBlockRef b, LLVMBasicBlockRef a)
{
   if (a == b)
      return true;
   struct set *seen = _mesa_pointer_set_create(NULL);
   LLVMBasicBlockRef stack[K16_MAX_NODES * 2];
   unsigned top = 0;
   bool exits = false;
   stack[top++] = a;
   _mesa_set_add(seen, a);
   while (top && !exits) {
      LLVMBasicBlockRef x = stack[--top];
      LLVMValueRef term = L.LLVMGetBasicBlockTerminator(x);
      if (!term || L.LLVMGetInstructionOpcode(term) == OP_RET) {
         exits = true;
         break;
      }
      LLVMBasicBlockRef s[K16_MAX_CASES + 2];
      const unsigned n = air_k18_succs(t, term, s, ARRAY_SIZE(s));
      if (n > ARRAY_SIZE(s))
         exits = true;
      for (unsigned q = 0; q < n && q < ARRAY_SIZE(s); q++)
         if (s[q] != b && !_mesa_set_search(seen, s[q]) && air_k18_live_block(t, s[q])) {
            if (top == ARRAY_SIZE(stack)) {
               exits = true;   /* not known: no post-dominance claimed */
               break;
            }
            _mesa_set_add(seen, s[q]);
            stack[top++] = s[q];
         }
   }
   _mesa_set_destroy(seen, NULL);
   return !exits;
}

/* the blocks of fn's copy in the final module that surely survive (NULL: none known), memoized in `memo` */
/* Round 23, piece 4: the value an integer (or bool) v surely has, the function constants given: a literal of the
 * folding view (air_k18_sub), a helper's parameter through its one call's argument (the splice), and integer arithmetic,
 * comparisons, selects, extractvalue of an insertvalue chain over them. Where forward_eval folds the branch on it, it
 * folds it to this value; where it does not, both successors stay: either way the successor this value picks surely
 * survives prune_constant_cfg (RenderBox's path vertex stages branch on a bit of the shader state a function constant
 * gives, passed to the helper in a RenderState aggregate). */
static bool
air_k23_eval(struct air_k16 *k, LLVMValueRef v, uint64_t *out, bool strict, unsigned depth)
{
   struct air_tr *t = k->p->t;
   if (!v || depth > 32)
      return false;
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   if (L.LLVMGetTypeKind(ty) != TY_INTEGER || L.LLVMGetIntTypeWidth(ty) > 64)
      return false;
   const unsigned w = L.LLVMGetIntTypeWidth(ty);
   const uint64_t mask = w == 64 ? ~0ull : (1ull << w) - 1;
   if (L.LLVMIsAConstantInt(v)) {
      *out = L.LLVMConstIntGetZExtValue(v) & mask;
      return true;
   }
   LLVMValueRef local = NULL;
   switch (air_k23_k18_int(t, v, out, &local)) {
   case 1:
      *out &= mask;
      return true;
   case 2:
      return air_k23_eval(k, local, out, strict, depth + 1);
   case 3:
      return false;
   default:
      break;
   }
   struct hash_entry *pe = _mesa_hash_table_search(k->param_of, v);
   if (pe) {
      struct hash_entry *fe = _mesa_hash_table_search(k->param_fn, v);
      LLVMValueRef call = fe ? air_k22_one_call(k, fe->data) : NULL;
      const unsigned index = (unsigned)(uintptr_t)pe->data - 1;
      return call && index < L.LLVMGetNumArgOperands(call) && air_k23_eval(k, L.LLVMGetOperand(call, index), out, strict, depth + 1);
   }
   if (!L.LLVMIsAInstruction(v) || !_mesa_set_search(k->p->insts, v))
      return false;
   const int op = L.LLVMGetInstructionOpcode(v);
   uint64_t a = 0, b = 0;
   switch (op) {
   case OP_EXTRACTVALUE: {
      unsigned n = L.LLVMGetNumIndices(v);
      const unsigned *idx = L.LLVMGetIndices(v);
      LLVMValueRef agg = L.LLVMGetOperand(v, 0);
      /* strict: emitted_inline's resolve_inserted_object resolves an extract of a spliced parameter only */
      if (strict && !_mesa_hash_table_search(k->param_of, agg))
         return false;
      for (unsigned d = 0; d < 32; d++) {
         struct hash_entry *ae = _mesa_hash_table_search(k->param_of, agg);
         if (ae) {
            struct hash_entry *fe = _mesa_hash_table_search(k->param_fn, agg);
            LLVMValueRef call = fe ? air_k22_one_call(k, fe->data) : NULL;
            const unsigned index = (unsigned)(uintptr_t)ae->data - 1;
            if (!call || index >= L.LLVMGetNumArgOperands(call))
               return false;
            agg = L.LLVMGetOperand(call, index);
            continue;
         }
         if (!L.LLVMIsAInstruction(agg) || !_mesa_set_search(k->p->insts, agg) ||
             L.LLVMGetInstructionOpcode(agg) != OP_INSERTVALUE)
            return false;
         const unsigned m = L.LLVMGetNumIndices(agg);
         const unsigned *jdx = L.LLVMGetIndices(agg);
         unsigned common = 0;
         while (common < n && common < m && idx[common] == jdx[common])
            common++;
         if (common == n && common == m)
            return air_k23_eval(k, L.LLVMGetOperand(agg, 1), out, strict, depth + 1);
         if (common < n && common < m) {
            agg = L.LLVMGetOperand(agg, 0);   /* another place: the aggregate it was inserted into */
            continue;
         }
         return false;   /* a part of the inserted value, or the value of a part: not followed */
      }
      return false;
   }
   case OP_ZEXT: case OP_SEXT: case OP_TRUNC: case OP_FREEZE: {
      LLVMValueRef x = L.LLVMGetOperand(v, 0);
      if (!air_k23_eval(k, x, &a, strict, depth + 1))
         return false;
      /* strict: forward_eval folds an OpUConvert or OpSConvert of 0 alone (a freeze is a copy) */
      if (strict && op != OP_FREEZE && a != 0)
         return false;
      if (op == OP_SEXT) {
         const unsigned xw = L.LLVMGetIntTypeWidth(L.LLVMTypeOf(x));
         if (xw < 64 && (a >> (xw - 1) & 1))
            a |= ~((1ull << xw) - 1);
      }
      *out = a & mask;
      return true;
   }
   case OP_SELECT: {
      uint64_t c;
      if (!air_k23_eval(k, L.LLVMGetOperand(v, 0), &c, strict, depth + 1))
         return false;
      return air_k23_eval(k, L.LLVMGetOperand(v, c ? 1 : 2), out, strict, depth + 1);
   }
   case OP_ICMP: {
      LLVMValueRef x = L.LLVMGetOperand(v, 0);
      /* strict: forward_eval folds OpIEqual and OpINotEqual of integers (a bool compared, or an order: not here) */
      if (strict && ((L.LLVMGetICmpPredicate(v) != ICMP_EQ && L.LLVMGetICmpPredicate(v) != ICMP_NE) ||
                     L.LLVMGetTypeKind(L.LLVMTypeOf(x)) != TY_INTEGER || L.LLVMGetIntTypeWidth(L.LLVMTypeOf(x)) < 8))
         return false;
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(x)) != TY_INTEGER || !air_k23_eval(k, x, &a, strict, depth + 1) ||
          !air_k23_eval(k, L.LLVMGetOperand(v, 1), &b, strict, depth + 1))
         return false;
      const unsigned xw = L.LLVMGetIntTypeWidth(L.LLVMTypeOf(x));
      const int64_t sa = xw == 64 ? (int64_t)a : (a >> (xw - 1) & 1) ? (int64_t)(a | ~((1ull << xw) - 1)) : (int64_t)a;
      const int64_t sb = xw == 64 ? (int64_t)b : (b >> (xw - 1) & 1) ? (int64_t)(b | ~((1ull << xw) - 1)) : (int64_t)b;
      bool r;
      switch (L.LLVMGetICmpPredicate(v)) {
      case ICMP_EQ: r = a == b; break;
      case ICMP_NE: r = a != b; break;
      case ICMP_UGT: r = a > b; break;
      case ICMP_UGE: r = a >= b; break;
      case ICMP_ULT: r = a < b; break;
      case ICMP_ULE: r = a <= b; break;
      case ICMP_SGT: r = sa > sb; break;
      case ICMP_SGE: r = sa >= sb; break;
      case ICMP_SLT: r = sa < sb; break;
      case ICMP_SLE: r = sa <= sb; break;
      default: return false;
      }
      *out = r;
      return true;
   }
   case OP_AND: case OP_OR: case OP_XOR: case OP_ADD: case OP_SUB: case OP_MUL: case OP_SHL: case OP_LSHR:
      /* strict: no OpShiftLeftLogical in forward_eval, and an i1 xor is no bitwise one */
      if (strict && (op == OP_SHL || (op == OP_XOR && w == 1)))
         return false;
      if (!air_k23_eval(k, L.LLVMGetOperand(v, 0), &a, strict, depth + 1) || !air_k23_eval(k, L.LLVMGetOperand(v, 1), &b, strict, depth + 1))
         return false;
      switch (op) {
      case OP_AND: *out = a & b; break;
      case OP_OR: *out = a | b; break;
      case OP_XOR: *out = (a ^ b) & mask; break;
      case OP_ADD: *out = (a + b) & mask; break;
      case OP_SUB: *out = (a - b) & mask; break;
      case OP_MUL: *out = (a * b) & mask; break;
      case OP_SHL: if (b >= w) return false; *out = (a << b) & mask; break;
      default: if (b >= w) return false; *out = a >> b; break;
      }
      return true;
   default:
      return false;
   }
}

/* Round 23, piece 4: block b is one prune_constant_cfg surely drops (constfold/prune.rs: fold_branches folds an
 * OpBranchConditional whose condition forward_eval makes a constant, prune_unreachable drops the blocks no longer
 * reached from the function's entry; the helpers spliced into the entry, a helper's parameter its one call's argument):
 * a block of the view no path from its function's entry block reaches when every conditional branch whose condition
 * air_k23_eval's strict reading (forward_eval's own folds alone) makes a constant takes only the successor it picks. An
 * OpSwitch is never folded. Its instructions are not in the module the wrapper reads (RenderBox's path_exterior_vertex,
 * its shader state picking the float2 reading of its segments, the binary search over them dropped). */
static bool
air_k23_dead(struct air_k16 *k, LLVMBasicBlockRef b)
{
   struct air_tr *t = k->p->t;
   if (!k->dead23) {
      k->dead23 = _mesa_pointer_set_create(t->mem);
      for (LLVMValueRef fn = L.LLVMGetFirstFunction(t->module); fn; fn = L.LLVMGetNextFunction(fn)) {
         if (L.LLVMIsDeclaration(fn) || !air_k18_live_fn(t, fn))
            continue;
         struct set *reach = _mesa_pointer_set_create(t->mem);
         LLVMBasicBlockRef stack[1024];
         unsigned top = 0;
         stack[top++] = L.LLVMGetEntryBasicBlock(fn);
         _mesa_set_add(reach, stack[0]);
         bool full = false;
         while (top) {
            LLVMBasicBlockRef a = stack[--top];
            LLVMValueRef term = L.LLVMGetBasicBlockTerminator(a);
            if (!term)
               continue;
            LLVMBasicBlockRef s[K16_MAX_CASES + 2];
            unsigned n = air_k18_succs(t, term, s, ARRAY_SIZE(s));
            if (n > ARRAY_SIZE(s)) {
               full = true;   /* a switch of more targets than read here: nothing is claimed dead in fn */
               break;
            }
            uint64_t cv;
            if (!air_k18_one(t, term) && L.LLVMGetInstructionOpcode(term) == OP_BR && L.LLVMIsConditional(term) &&
                air_k23_eval(k, L.LLVMGetCondition(term), &cv, true, 0)) {
               s[0] = L.LLVMGetSuccessor(term, cv ? 0 : 1);
               n = 1;
            }
            for (unsigned q = 0; q < n; q++)
               if (air_k18_live_block(t, s[q]) && !_mesa_set_search(reach, s[q])) {
                  if (top == ARRAY_SIZE(stack)) {
                     full = true;
                     break;
                  }
                  _mesa_set_add(reach, s[q]);
                  stack[top++] = s[q];
               }
            if (full)
               break;
         }
         if (full)
            continue;
         for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(fn); bb; bb = L.LLVMGetNextBasicBlock(bb))
            if (air_k18_live_block(t, bb) && !_mesa_set_search(reach, bb))
               _mesa_set_add(k->dead23, bb);
      }
   }
   return b && _mesa_set_search(k->dead23, b);
}

static struct set *
air_k22_alive(struct air_k16 *k, struct hash_table *memo, LLVMValueRef fn, unsigned depth)
{
   struct air_tr *t = k->p->t;
   struct hash_entry *me = _mesa_hash_table_search(memo, fn);
   if (me)
      return me->data;
   _mesa_hash_table_insert(memo, fn, NULL);   /* a recursion stops here */
   if (depth > 16)
      return NULL;
   if (fn != k->entry) {
      LLVMValueRef call = air_k22_one_call(k, fn);
      LLVMValueRef caller = call ? L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(call)) : NULL;
      struct set *up = caller ? air_k22_alive(k, memo, caller, depth + 1) : NULL;
      if (!up || !_mesa_set_search(up, L.LLVMGetInstructionParent(call)))
         return NULL;
   }
   struct set *alive = _mesa_pointer_set_create(t->mem), *visiting = _mesa_pointer_set_create(t->mem);
   const bool acyclic = air_k22_acyclic(t, fn);
   _mesa_set_add(alive, L.LLVMGetEntryBasicBlock(fn));
   for (bool changed = true; changed; ) {
      changed = false;
      set_foreach(alive, e) {
         LLVMBasicBlockRef a = (LLVMBasicBlockRef)e->key;
         LLVMValueRef term = L.LLVMGetBasicBlockTerminator(a);
         if (!term)
            continue;
         const int top = L.LLVMGetInstructionOpcode(term);
         LLVMBasicBlockRef s[K16_MAX_CASES + 2];
         unsigned n = air_k18_succs(t, term, s, ARRAY_SIZE(s));
         bool all = false;
         if (n > ARRAY_SIZE(s))
            n = 0;
         const bool was = k->bottom;
         k->bottom = true;   /* round 23, piece 4: fold_branches folds a condition forward_eval makes a constant */
         if (air_k18_one(t, term) || (top == OP_BR && !L.LLVMIsConditional(term)))
            all = true;
         else if (top == OP_BR)
            all = air_k22_sure(k, L.LLVMGetCondition(term), visiting, 0);
         else if (top == OP_SWITCH) {
            struct hash_entry *be = t->k16_blocks ? _mesa_hash_table_search(t->k16_blocks, a) : NULL;
            all = (be && ((const struct k16_blk *)be->data)->sw) || air_k22_sure(k, L.LLVMGetOperand(term, 0), visiting, 0);
         }
         k->bottom = was;
         for (unsigned q = 0; all && q < n; q++)
            if (air_k18_live_block(t, s[q]) && !_mesa_set_search(alive, s[q])) {
               _mesa_set_add(alive, s[q]);
               changed = true;
            }
         /* round 23, piece 4: a conditional branch on a value of known constant: the successor it picks */
         uint64_t cv;
         if (!all && n == 2 && top == OP_BR && L.LLVMIsConditional(term) &&
             air_k23_eval(k, L.LLVMGetCondition(term), &cv, false, 0)) {
            LLVMBasicBlockRef pick = L.LLVMGetSuccessor(term, cv ? 0 : 1);
            if (air_k18_live_block(t, pick) && !_mesa_set_search(alive, pick)) {
               _mesa_set_add(alive, pick);
               changed = true;
            }
         }
         if (!acyclic)
            continue;
         for (LLVMBasicBlockRef b = L.LLVMGetFirstBasicBlock(fn); b; b = L.LLVMGetNextBasicBlock(b))
            if (air_k18_live_block(t, b) && !_mesa_set_search(alive, b) && air_k22_postdom(t, b, a)) {
               _mesa_set_add(alive, b);
               changed = true;
            }
      }
   }
   _mesa_hash_table_insert(memo, fn, alive);
   return alive;
}

/* the value v surely stays in the final module: it reaches the condition of a branch or a switch of a block that
 * surely survives through values forward_eval never makes constant */
static bool
air_k22_live(struct air_k16 *k, struct set *alive, LLVMValueRef v, unsigned depth)
{
   if (depth > 24)
      return false;
   for (LLVMUseRef us = L.LLVMGetFirstUse(v); us; us = L.LLVMGetNextUse(us)) {
      LLVMValueRef u = L.LLVMGetUser(us);
      if (!_mesa_set_search(k->p->insts, u) || !_mesa_set_search(alive, L.LLVMGetInstructionParent(u)))
         continue;
      const int op = L.LLVMGetInstructionOpcode(u);
      if ((op == OP_BR && L.LLVMIsConditional(u) && L.LLVMGetCondition(u) == v) ||
          (op == OP_SWITCH && L.LLVMGetOperand(u, 0) == v))
         return true;
      bool forces = false;
      switch (op) {
      case OP_ZEXT: case OP_SEXT: case OP_TRUNC: case OP_ADD: case OP_SUB: case OP_MUL: case OP_SHL: case OP_LSHR:
      case OP_ASHR: case OP_AND: case OP_OR: case OP_XOR: case OP_UDIV: case OP_SDIV: case OP_UREM: case OP_SREM:
      case OP_FADD: case OP_FSUB: case OP_FMUL: case OP_FDIV: case OP_FREM: case OP_FNEG: case OP_FPEXT: case OP_FPTRUNC:
      case OP_FPTOUI: case OP_FPTOSI: case OP_UITOFP: case OP_SITOFP: case OP_FCMP: case OP_FREEZE:
         forces = true;
         break;
      case OP_ICMP: {
         const int pred = L.LLVMGetICmpPredicate(u);
         forces = !(pred == ICMP_UGT || pred == ICMP_UGE || pred == ICMP_ULT || pred == ICMP_ULE) ||
                  (L.LLVMIsAInstruction(L.LLVMGetOperand(u, 0)) && L.LLVMIsAInstruction(L.LLVMGetOperand(u, 1)));
         break;
      }
      case OP_SELECT:
         forces = L.LLVMGetOperand(u, 0) == v;
         break;
      case OP_CALL: {
         LLVMValueRef callee = L.LLVMGetCalledValue(u);
         const char *name = callee && L.LLVMIsAFunction(callee) && L.LLVMIsDeclaration(callee) ? air_name(callee, NULL) : "";
         forces = (air_starts(name, "air.") || air_starts(name, "llvm.")) && L.LLVMGetTypeKind(L.LLVMTypeOf(u)) != TY_VOID;
         break;
      }
      default:
         break;
      }
      if (forces && air_k22_live(k, alive, u, depth + 1))
         return true;
   }
   return false;
}

/* the access chain of a load through ptr surely has an index of data (above) */
static bool
air_k22_addr_sure(struct air_k16 *k, struct hash_table *memo, LLVMValueRef ptr, struct set *seen, unsigned depth)
{
   for (; ptr && depth < 64; depth++) {
      struct hash_entry *pe = _mesa_hash_table_search(k->param_of, ptr);
      if (pe) {
         struct hash_entry *fe = _mesa_hash_table_search(k->param_fn, ptr);
         LLVMValueRef call = fe ? air_k22_one_call(k, fe->data) : NULL;
         const unsigned index = (unsigned)(uintptr_t)pe->data - 1;
         if (!call || index >= L.LLVMGetNumArgOperands(call))
            return false;
         ptr = L.LLVMGetOperand(call, index);
         continue;
      }
      if (!L.LLVMIsAInstruction(ptr) || !_mesa_set_search(k->p->insts, ptr))
         return false;
      const int op = L.LLVMGetInstructionOpcode(ptr);
      struct set *visiting = _mesa_pointer_set_create(k->p->t->mem);
      if (op == OP_BITCAST && air_k22_identity_cast(ptr)) {
         ptr = L.LLVMGetOperand(ptr, 0);
      } else if (op == OP_GEP) {
         for (int o = 1; o < L.LLVMGetNumOperands(ptr); o++)
            if (air_k22_sure(k, L.LLVMGetOperand(ptr, o), visiting, 0))
               return true;
         ptr = L.LLVMGetOperand(ptr, 0);
      } else if (op == OP_SELECT && k->raw && _mesa_set_search(k->raw, ptr)) {
         if (air_k22_sure(k, L.LLVMGetOperand(ptr, 0), visiting, 0))
            return true;
         if (_mesa_set_search(seen, ptr))
            return false;
         _mesa_set_add(seen, ptr);
         return air_k22_addr_sure(k, memo, L.LLVMGetOperand(ptr, 1), seen, depth + 1) &&
                air_k22_addr_sure(k, memo, L.LLVMGetOperand(ptr, 2), seen, depth + 1);
      } else if (op == OP_PHI && k->raw && _mesa_set_search(k->raw, ptr)) {
         if (_mesa_set_search(seen, ptr))
            return false;
         _mesa_set_add(seen, ptr);
         LLVMValueRef fn = L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(ptr));
         struct set *alive = air_k22_alive(k, memo, fn, 0);
         for (unsigned q = 0; alive && q < L.LLVMCountIncoming(ptr); q++) {
            LLVMBasicBlockRef from = L.LLVMGetIncomingBlock(ptr, q);
            if (air_k18_incoming(k->p->t, from, L.LLVMGetInstructionParent(ptr)) && _mesa_set_search(alive, from) &&
                air_k22_addr_sure(k, memo, L.LLVMGetIncomingValue(ptr, q), seen, depth + 1))
               return true;
         }
         return false;
      } else {
         return false;
      }
   }
   return false;
}

/* bit's buffer is surely kept (above): one of its loads stays, its chain indexed with data */
static bool
air_k22_kept(struct air_k16 *k, struct hash_table *memo, uint32_t bit)
{
   set_foreach(k->p->insts, e) {
      LLVMValueRef ld = (LLVMValueRef)e->key;
      if (L.LLVMGetInstructionOpcode(ld) != OP_LOAD || !(air_pre_mask(k->p->ptr, L.LLVMGetOperand(ld, 0)) & bit))
         continue;
      LLVMValueRef fn = L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(ld));
      struct set *alive = air_k22_alive(k, memo, fn, 0);
      const char *why = NULL;
      if (!alive || !_mesa_set_search(alive, L.LLVMGetInstructionParent(ld)))
         why = !alive ? (air_k22_one_call(k, fn) ? "its function's call not surely alive" : "its function not called once")
                      : ralloc_asprintf(k->p->t->mem, "its block not surely alive (%u alive)", alive->entries);
      else if (!air_k22_live(k, alive, ld, 0))
         why = "its value not surely live";
      if (!why) {
         struct set *seen = _mesa_pointer_set_create(k->p->t->mem);
         if (air_k22_addr_sure(k, memo, L.LLVMGetOperand(ld, 0), seen, 0))
            return true;
         why = "its address not surely indexed with data";
      }
      if (getenv("NVMTL_AIR_NIR_DEBUG")) {
         char *txt = L.LLVMPrintValueToString(ld);
         fprintf(stderr, "air-nir: k22 kept %#x: `%.80s` in %.60s: %s\n", bit, txt ? txt : "?", air_name(fn, NULL), why);
         if (txt)
            L.LLVMDisposeMessage(txt);
      }
   }
   return false;
}

/* ---- Round 23, piece 1: a buffer's block, as the translator types it, holding no runtime array -----------------------
 * kept_roots keeps only a root whose block holds a runtime array (wrapper buffer_addresses.rs holds_runtime_array: an
 * OpTypeRuntimeArray at any depth of the variable's pointee). The block of an entry buffer is stage_input/mod.rs's
 * (build_stage_input, the "buffer" role): the pointee of the entry's OpFunctionParameter as the emitter types it
 * (emitter/functions.rs param_type_id: raw_buffer_block_type, struct { uint[] }, for a parameter in raw_buffer_params;
 * else function_param_pointees, which names only a called function's parameters, never the entry's; else
 * ir.ptr_pointees); a raw block is the block itself (is_raw_uint_buffer_block: a runtime array); a structure is
 * BufWrap::RecordArray (a runtime array of it) where struct_buffer_needs_record_array finds an access chain of the
 * parameter that does not walk the structure's own path, else the structure itself (BufWrap::Direct). So a structure
 * pointee without a zero-length array (the emitter's OpTypeRuntimeArray, types.rs) on a parameter that is not raw, whose
 * chains walk its path, is a block of no runtime array: never kept, whatever indexes it (RenderBox's Tables, an array of
 * 4096 halves of each transfer function indexed with a colour's bits).
 * The rules, as the native IR reads the module's text (ir/parse.rs: every instruction of every defined function, before
 * the emitter prunes a function or a block), for a fragment or vertex stage (no KernMeta: metadata_pointees.rs, the
 * metadata byte and data buffers and the function-constant buffer locations are all empty):
 * - the pointee (ir/pointer_pointees.rs infer_pointer_pointees): a function's own vote, the source type of the first
 *   GEP of the parameter itself (a load or store of it would vote too: not ported), else the one type its GEPs read
 *   through it, else, over the call edges of a parameter passed as an argument itself (param_call_edges), the one
 *   pointee of the callees it is passed to, round by round;
 * - not raw (ir/raw_buffer.rs): infer_raw_buffer_params over each function the parameter reaches (a byte GEP and a
 *   load or store of another type through it, an acceleration-structure query, a memcpy, a vector load of a source's
 *   element, more than one GEP source type not a zero wrapper through its roots (the parameter, GEPs of roots: a select
 *   is no root there), a pointee holding a pointer); infer_call_connected_raw_buffer_params (an edge whose two
 *   pointees differ in layout); propagate_raw_buffer_params over raw_param_call_edges both ways (so the whole call
 *   component, through every caller's parameter); and the emitter's own two of the entry (functions.rs:
 *   reinterpret_mix_buffer_params, empty without function-constant buffer locations; cross_member_widening_load_roots,
 *   a load wider than a structure member's scalar a GEP points at: none where every load reads the type its GEP points
 *   at and every GEP walks its base's pointee);
 * - inline.rs inline_pointer_select_consumers, which would splice a helper into the entry before all this, takes only a
 *   pointer select the entry passes to a defined function: none in the entry.
 * The class decided (anything else is not decided, and the translator is asked as before): the parameter in device
 * memory; every function of its call component reaching it only as GEPs of first index 0 that read the type their base
 * points at (no byte GEP, through arrays and structures only), selects of two such GEPs that point at one type, loads of
 * a scalar of the type their pointer points at, and calls passing the parameter itself to a defined function (each
 * call of such a function passing a parameter of its caller there); one pointee, a structure (not packed) whose leaves
 * are scalars or vectors of half, float or integers of 8 to 64 bits through arrays of one or more elements, for every
 * function of the component that has one, the entry's among them. Its access chains in the entry once the emitter
 * inlined its helpers then walk the structure's path (first index 0 dropped, access_chain_matches_direct_struct_path),
 * so no record array; part 1's gates hold the primary tier (no raw construction). */
#define K23_MAX 32
#define K23_NO(why) do { *whyp = (why); return false; } while (0)

struct k23_member {
   LLVMValueRef fn, param;
   LLVMTypeRef vote;     /* the source type of its GEPs of the parameter itself, or NULL */
   LLVMTypeRef pointee;  /* as infer_pointer_pointees leaves it, or NULL */
   uint64_t callees;     /* the members it passes the parameter to */
};

/* a type of the class's blocks: scalars and vectors of half, float or integers of 8 to 64 bits, arrays of one or more
 * elements, structures (not packed, one member or more) of them; no pointer, no zero-length array */
static bool
air_k23_type_ok(LLVMTypeRef ty, unsigned depth)
{
   if (depth > 16)
      return false;
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_HALF: case TY_FLOAT:
      return true;
   case TY_INTEGER: {
      const unsigned w = L.LLVMGetIntTypeWidth(ty);
      return w == 8 || w == 16 || w == 32 || w == 64;
   }
   case TY_VECTOR: {
      const unsigned n = L.LLVMGetVectorSize(ty);
      LLVMTypeRef e = L.LLVMGetElementType(ty);
      return n >= 2 && n <= 4 && L.LLVMGetTypeKind(e) != TY_VECTOR && air_k23_type_ok(e, depth + 1);
   }
   case TY_ARRAY:
      return L.LLVMGetArrayLength2(ty) >= 1 && air_k23_type_ok(L.LLVMGetElementType(ty), depth + 1);
   case TY_STRUCT: {
      const unsigned n = L.LLVMCountStructElementTypes(ty);
      if (!n || L.LLVMIsPackedStruct(ty))
         return false;
      for (unsigned i = 0; i < n; i++)
         if (!air_k23_type_ok(L.LLVMStructGetTypeAtIndex(ty, i), depth + 1))
            return false;
      return true;
   }
   default:
      return false;
   }
}

/* a type all of whose leaves are i8 (alloca.rs is_pure_byte_image) */
static bool
air_k23_byte_image(LLVMTypeRef ty, unsigned depth)
{
   if (depth > 16)
      return false;
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_INTEGER:
      return L.LLVMGetIntTypeWidth(ty) == 8;
   case TY_ARRAY:
      return L.LLVMGetArrayLength2(ty) > 0 && air_k23_byte_image(L.LLVMGetElementType(ty), depth + 1);
   case TY_STRUCT: {
      const unsigned n = L.LLVMCountStructElementTypes(ty);
      for (unsigned i = 0; i < n; i++)
         if (!air_k23_byte_image(L.LLVMStructGetTypeAtIndex(ty, i), depth + 1))
            return false;
      return n > 0;
   }
   default:
      return false;
   }
}

/* the type a GEP of the class points at: its first index the constant 0, the others walking arrays (any index) and
 * structures (a constant member); NULL otherwise */
static LLVMTypeRef
air_k23_gep_result(LLVMValueRef gep)
{
   if (L.LLVMGetTypeKind(L.LLVMTypeOf(gep)) != TY_POINTER || L.LLVMGetNumOperands(gep) < 2)
      return NULL;
   LLVMValueRef first = L.LLVMGetOperand(gep, 1);
   if (!L.LLVMIsAConstantInt(first) || L.LLVMConstIntGetZExtValue(first) != 0)
      return NULL;   /* a record array's index (an OpPtrAccessChain) */
   LLVMTypeRef ty = L.LLVMGetGEPSourceElementType(gep);
   for (int o = 2; o < L.LLVMGetNumOperands(gep); o++) {
      LLVMValueRef ix = L.LLVMGetOperand(gep, o);
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(ix)) != TY_INTEGER)
         return NULL;
      if (L.LLVMGetTypeKind(ty) == TY_ARRAY) {
         ty = L.LLVMGetElementType(ty);
      } else if (L.LLVMGetTypeKind(ty) == TY_STRUCT) {
         if (!L.LLVMIsAConstantInt(ix) || L.LLVMConstIntGetZExtValue(ix) >= L.LLVMCountStructElementTypes(ty))
            return NULL;
         ty = L.LLVMStructGetTypeAtIndex(ty, (unsigned)L.LLVMConstIntGetZExtValue(ix));
      } else {
         return NULL;   /* into a vector or a scalar: not ported */
      }
   }
   return ty;
}

/* the type v points at, v derived from the parameter: a GEP of the class, or a select of two that point at one type */
static LLVMTypeRef
air_k23_points_at(LLVMValueRef v)
{
   if (!L.LLVMIsAInstruction(v))
      return NULL;
   if (L.LLVMGetInstructionOpcode(v) == OP_GEP)
      return air_k23_gep_result(v);
   if (L.LLVMGetInstructionOpcode(v) == OP_SELECT) {
      LLVMValueRef a = L.LLVMGetOperand(v, 1), b = L.LLVMGetOperand(v, 2);
      if (!L.LLVMIsAInstruction(a) || !L.LLVMIsAInstruction(b) || L.LLVMGetInstructionOpcode(a) != OP_GEP ||
          L.LLVMGetInstructionOpcode(b) != OP_GEP)
         return NULL;
      LLVMTypeRef ta = air_k23_gep_result(a), tb = air_k23_gep_result(b);
      return ta && ta == tb ? ta : NULL;
   }
   return NULL;
}

/* v derived from x through GEPs and selects of the class (raw: through GEPs only, infer_raw_buffer_params' roots) */
static bool
air_k23_from(LLVMValueRef v, LLVMValueRef x, bool raw, unsigned depth)
{
   if (v == x)
      return true;
   if (depth > 64 || !L.LLVMIsAInstruction(v))
      return false;
   if (L.LLVMGetInstructionOpcode(v) == OP_GEP)
      return air_k23_from(L.LLVMGetOperand(v, 0), x, raw, depth + 1);
   if (!raw && L.LLVMGetInstructionOpcode(v) == OP_SELECT)
      return air_k23_from(L.LLVMGetOperand(v, 1), x, raw, depth + 1) &&
             air_k23_from(L.LLVMGetOperand(v, 2), x, raw, depth + 1);
   return false;
}

static int
air_k23_member(struct k23_member *m, unsigned *n, LLVMValueRef fn, LLVMValueRef param)
{
   for (unsigned i = 0; i < *n; i++)
      if (m[i].fn == fn && m[i].param == param)
         return (int)i;
   if (*n >= K23_MAX)
      return -1;
   m[*n] = (struct k23_member){ fn, param, NULL, NULL, 0 };
   return (int)(*n)++;
}

/* the uses of member i's parameter in its function, as the class reads them; its vote, and its GEP source types through
 * infer_raw_buffer_params' roots (more than one: raw) */
static bool
air_k23_walk(struct air_tr *t, struct k23_member *m, unsigned *n, unsigned i, const char **whyp)
{
   LLVMValueRef x = m[i].param;
   struct util_dynarray work, raw_src;
   util_dynarray_init(&work, t->mem);
   util_dynarray_init(&raw_src, t->mem);
   struct set *seen = _mesa_pointer_set_create(t->mem);
   util_dynarray_append(&work, x);
   _mesa_set_add(seen, x);
   while (util_dynarray_num_elements(&work, LLVMValueRef)) {
      LLVMValueRef v = util_dynarray_pop(&work, LLVMValueRef);
      for (LLVMUseRef u = L.LLVMGetFirstUse(v); u; u = L.LLVMGetNextUse(u)) {
         LLVMValueRef user = L.LLVMGetUser(u);
         if (!L.LLVMIsAInstruction(user))
            K23_NO("a use that is no instruction");
         const int op = L.LLVMGetInstructionOpcode(user);
         int at = -1;
         for (int o = 0; o < L.LLVMGetNumOperands(user); o++)
            if (L.LLVMGetOperand(user, o) == v) {
               if (at >= 0 && op != OP_CALL)
                  K23_NO("a pointer used twice by one instruction");
               at = o;
            }
         switch (op) {
         case OP_GEP: {
            if (at != 0)
               K23_NO("a pointer as a GEP index");
            LLVMTypeRef src = L.LLVMGetGEPSourceElementType(user);
            if (!air_k23_gep_result(user))
               K23_NO("a GEP of a first index other than 0, or into a vector");
            if (L.LLVMGetTypeKind(src) == TY_INTEGER && L.LLVMGetIntTypeWidth(src) == 8)
               K23_NO("a byte GEP");
            if (!air_k23_type_ok(src, 0))
               K23_NO("a GEP of a type not ported");
            if (v == x) {
               if (m[i].vote && m[i].vote != src)
                  K23_NO("GEPs of the parameter of two source types");
               m[i].vote = src;
            } else if (air_k23_points_at(v) != src) {
               K23_NO("a GEP of another type than its base points at");
            }
            if (air_k23_from(v, x, true, 0)) {
               bool have = false;
               util_dynarray_foreach(&raw_src, LLVMTypeRef, s)
                  have |= *s == src;
               if (!have)
                  util_dynarray_append(&raw_src, src);
            }
            if (!_mesa_set_search(seen, user)) {
               _mesa_set_add(seen, user);
               util_dynarray_append(&work, user);
            }
            break;
         }
         case OP_SELECT:
            if (at == 0 || L.LLVMGetTypeKind(L.LLVMTypeOf(user)) != TY_POINTER || !air_k23_points_at(user) ||
                !air_k23_from(user, x, false, 0))
               K23_NO("a select of pointers not two GEPs of the parameter of one type");
            if (!_mesa_set_search(seen, user)) {
               _mesa_set_add(seen, user);
               util_dynarray_append(&work, user);
            }
            break;
         case OP_LOAD: {
            LLVMTypeRef lt = L.LLVMTypeOf(user);
            if (v == x)
               K23_NO("a load of the parameter itself");
            if (L.LLVMGetTypeKind(lt) == TY_VECTOR || L.LLVMGetTypeKind(lt) == TY_STRUCT ||
                L.LLVMGetTypeKind(lt) == TY_ARRAY || !air_k23_type_ok(lt, 0) || air_k23_points_at(v) != lt)
               K23_NO("a load of another type than a scalar its pointer points at");
            break;
         }
         case OP_CALL: {
            LLVMValueRef callee = L.LLVMGetCalledValue(user);
            if (v != x)
               K23_NO("a pointer derived from the parameter passed to a call");
            if (!callee || !L.LLVMIsAFunction(callee) || L.LLVMIsDeclaration(callee))
               K23_NO("the parameter passed to a declaration");
            for (unsigned a = 0; a < L.LLVMGetNumArgOperands(user); a++) {
               if (L.LLVMGetOperand(user, a) != x)
                  continue;
               if (a >= L.LLVMCountParams(callee))
                  K23_NO("the parameter passed past a callee's parameters");
               const int c = air_k23_member(m, n, callee, L.LLVMGetParam(callee, a));
               if (c < 0)
                  K23_NO("a call component of more than 32 parameters");
               m[i].callees |= 1ull << c;
            }
            if (callee == x)
               K23_NO("the parameter called");
            break;
         }
         default:
            K23_NO("a use not ported (a store, phi, cast, comparison or return)");
         }
      }
   }
   if (util_dynarray_num_elements(&raw_src, LLVMTypeRef) > 1)
      K23_NO("GEP source types of more than one (infer_raw_buffer_params: raw)");
   return true;
}

/* the block of bit b's entry parameter q holds no runtime array; *block its type */
static bool
air_k23_no_rta(struct air_tr *t, LLVMValueRef entry, LLVMValueRef q, LLVMTypeRef *block, const char **whyp)
{
   *block = NULL;
   if (L.LLVMGetTypeKind(L.LLVMTypeOf(q)) != TY_POINTER || L.LLVMGetPointerAddressSpace(L.LLVMTypeOf(q)) != 1)
      K23_NO("not a device buffer");
   struct k23_member m[K23_MAX];
   unsigned n = 0;
   air_k23_member(m, &n, entry, q);
   for (unsigned i = 0; i < n; i++) {
      if (m[i].fn != entry) {
         /* every call of a helper of the component passes a parameter of its caller there (the caller joins it) */
         unsigned idx = 0;
         while (idx < L.LLVMCountParams(m[i].fn) && L.LLVMGetParam(m[i].fn, idx) != m[i].param)
            idx++;
         for (LLVMUseRef u = L.LLVMGetFirstUse(m[i].fn); u; u = L.LLVMGetNextUse(u)) {
            LLVMValueRef c = L.LLVMGetUser(u);
            if (!L.LLVMIsAInstruction(c) || L.LLVMGetInstructionOpcode(c) != OP_CALL || L.LLVMGetCalledValue(c) != m[i].fn)
               K23_NO("a helper of the component used other than called");
            if (idx >= L.LLVMGetNumArgOperands(c))
               K23_NO("a call with fewer arguments");
            LLVMValueRef arg = L.LLVMGetOperand(c, idx);
            LLVMValueRef caller = L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(c));
            if (!L.LLVMIsAArgument(arg))
               K23_NO("a helper of the component called with a pointer that is no parameter of its caller");
            bool own = false;
            for (unsigned k = 0; k < L.LLVMCountParams(caller); k++)
               own |= L.LLVMGetParam(caller, k) == arg;
            if (!own)
               K23_NO("a helper of the component called with another function's parameter");
            const int ci = air_k23_member(m, &n, caller, arg);
            if (ci < 0)
               K23_NO("a call component of more than 32 parameters");
         }
      }
      if (!air_k23_walk(t, m, &n, i, whyp))
         return false;
   }
   /* inline_pointer_select_consumers: no pointer select of the entry passed to a defined function */
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(entry); bb; bb = L.LLVMGetNextBasicBlock(bb))
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
         if (L.LLVMGetInstructionOpcode(i) != OP_CALL)
            continue;
         LLVMValueRef callee = L.LLVMGetCalledValue(i);
         if (!callee || !L.LLVMIsAFunction(callee) || L.LLVMIsDeclaration(callee))
            continue;
         for (unsigned a = 0; a < L.LLVMGetNumArgOperands(i); a++) {
            LLVMValueRef arg = L.LLVMGetOperand(i, a);
            if (L.LLVMIsAInstruction(arg) && L.LLVMGetInstructionOpcode(arg) == OP_SELECT &&
                L.LLVMGetTypeKind(L.LLVMTypeOf(arg)) == TY_POINTER)
               K23_NO("the entry passes a pointer select to a helper (inline_pointer_select_consumers)");
         }
      }
   /* the pointees: each member's own vote, then over the call edges round by round (pointer_pointees.rs: a caller's
    * parameter without one takes the one pointee of the callees it is passed to that have one) */
   for (unsigned i = 0; i < n; i++)
      m[i].pointee = m[i].vote;
   for (bool changed = true; changed; ) {
      changed = false;
      LLVMTypeRef next[K23_MAX];
      for (unsigned i = 0; i < n; i++) {
         next[i] = m[i].pointee;
         if (m[i].pointee)
            continue;
         LLVMTypeRef one = NULL;
         bool many = false;
         u_foreach_bit64(c, m[i].callees) {
            if (!m[c].pointee)
               continue;
            many |= one && one != m[c].pointee;
            one = m[c].pointee;
         }
         if (one && !many)
            next[i] = one, changed = true;
      }
      for (unsigned i = 0; i < n; i++)
         m[i].pointee = next[i];
   }
   LLVMTypeRef s = m[0].pointee;
   if (!s)
      K23_NO("no pointee for the entry's parameter");
   for (unsigned i = 0; i < n; i++)
      if (m[i].pointee && m[i].pointee != s)
         K23_NO("pointees of two types in the call component (infer_call_connected_raw_buffer_params)");
   if (L.LLVMGetTypeKind(s) != TY_STRUCT || !air_k23_type_ok(s, 0) || air_k23_byte_image(s, 0))
      K23_NO("a pointee that is no structure of the class");
   *block = s;
   return true;
}

/* a type as the checker prints the translator's (tools/air-nir/k23_block_check.py): h f i8 i16 i32 i64, vN<e>,
 * [N x e], {a,b} */
static void
air_k23_type_str(struct air_tr *t, char **s, LLVMTypeRef ty, unsigned depth)
{
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_HALF: ralloc_strcat(s, "h"); break;
   case TY_FLOAT: ralloc_strcat(s, "f"); break;
   case TY_INTEGER: ralloc_asprintf_append(s, "i%u", L.LLVMGetIntTypeWidth(ty)); break;
   case TY_VECTOR:
      ralloc_asprintf_append(s, "v%u", L.LLVMGetVectorSize(ty));
      air_k23_type_str(t, s, L.LLVMGetElementType(ty), depth + 1);
      break;
   case TY_ARRAY:
      ralloc_asprintf_append(s, "[%llu x ", (unsigned long long)L.LLVMGetArrayLength2(ty));
      air_k23_type_str(t, s, L.LLVMGetElementType(ty), depth + 1);
      ralloc_strcat(s, "]");
      break;
   case TY_STRUCT:
      ralloc_strcat(s, "{");
      for (unsigned i = 0; i < L.LLVMCountStructElementTypes(ty); i++) {
         if (i)
            ralloc_strcat(s, ",");
         air_k23_type_str(t, s, L.LLVMStructGetTypeAtIndex(ty, i), depth + 1);
      }
      ralloc_strcat(s, "}");
      break;
   default:
      ralloc_strcat(s, "?");
   }
}

/* Round 17, part 5, the kept decision of a constant buffer (air_k17_kept_typing): kept_roots keeps a root whose block
 * holds a runtime array, that an access chain indexes with data, its pointers reaching only access chains, loads, stores
 * and OpArrayLength. The block's type (passes/stage_input/mod.rs, the buffer binding): a pointee that is no structure,
 * without air.struct_type_info (no layout), is struct { elem[] } (BufWrap::Collapsed, its element the body's,
 * body_buf_elem_types); a raw one (ir/raw_buffer.rs, the emitter's struct { uint[] }) is the block itself (no layout:
 * BufWrap::Direct), a runtime array either way. The emitter's pointee of the argument (ir/pointer_pointees.rs) is the
 * element its GEPs read: one 32-bit scalar type here (float or int); ir/metadata_pointees.rs gives one only with
 * air.struct_type_info, or for a primitive type name with a phi of GEPs (a pointer phi: not here). The data: a GEP of the
 * argument whose first index is computed from a load through a buffer (air_pre_sure_data: an OpLoad, data_dependent's
 * data, whatever the emitter does around it). The uses: GEPs of the argument itself, casts, loads of 32-bit
 * components, nothing stored through it, no phi, select, call or store of the pointer (bad_use), and the function's CFG
 * in the class the port covers (no construction spills a value). The road reads it as a descriptor of 32-bit words
 * (descriptor_elem_bits 32, no guarded store), as round 12's rule does an unsized device buffer. */
/* Round 23, piece 2: a helper's parameter that every live call passes one texture or sampler argument of the entry
 * (alpha_effect<AlphaEffectVertex>(..., texture2d<half> image_tex, sampler image_smp, ...)), or such a parameter of its
 * caller. The emitter passes the handle as it is (an argument of no pointee: no GEP, load or store of it, so neither
 * infer_pointer_pointees nor infer_raw_buffer_params gives it one, and an image call is no alias_call of theirs), and
 * inline_all_emitted_helpers splices the helper into the entry, where its image instructions read the entry's own
 * texture and sampler, as an image call of the argument in the entry does. Such a parameter is added to the handles (its
 * uses then checked as the entry's: sampled or read, or passed on to another such parameter of the same argument);
 * returns parameter -> the entry's argument. */
static struct hash_table *
air_k23_handle_aliases(struct air_pre *p, LLVMValueRef entry, struct set *handles)
{
   struct air_tr *t = p->t;
   struct hash_table *root = _mesa_pointer_hash_table_create(t->mem);
   set_foreach(handles, e)
      _mesa_hash_table_insert(root, e->key, (void *)e->key);
   for (bool changed = true; changed; ) {
      changed = false;
      for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
         if (L.LLVMIsDeclaration(g) || g == entry || !air_k18_live_fn(t, g))
            continue;
         for (unsigned q = 0; q < L.LLVMCountParams(g); q++) {
            LLVMValueRef param = L.LLVMGetParam(g, q);
            if (_mesa_hash_table_search(root, param) || L.LLVMGetTypeKind(L.LLVMTypeOf(param)) != TY_POINTER)
               continue;
            void *r = NULL;
            bool ok = true, any = false;
            set_foreach(p->insts, e) {
               LLVMValueRef c = (LLVMValueRef)e->key;
               if (L.LLVMGetInstructionOpcode(c) != OP_CALL || L.LLVMGetCalledValue(c) != g)
                  continue;
               any = true;
               LLVMValueRef arg = q < L.LLVMGetNumArgOperands(c) ? L.LLVMGetOperand(c, q) : NULL;
               struct hash_entry *he = arg ? _mesa_hash_table_search(root, arg) : NULL;
               if (!he || (r && he->data != r))
                  ok = false;
               else
                  r = he->data;
            }
            if (ok && any) {
               _mesa_hash_table_insert(root, param, r);
               _mesa_set_add(handles, param);
               changed = true;
            }
         }
      }
   }
   return root;
}

static uint32_t
air_k16_part1(struct air_pre *p, LLVMValueRef entry, unsigned stage, struct set *inputs, struct set *handles, bool args_ok,
              uint32_t asked, uint32_t nbufs, uint32_t kc, uint32_t rta, uint32_t *kept, unsigned *part)
{
   struct air_tr *t = p->t;
   *part = 0;
   *kept = 0;
   if (!(asked | kc) || !args_ok || stage == 0) {
      if ((asked | kc) && stage && t->k18_arg)
         K16_NO(ralloc_asprintf(t->mem, "an argument kind not ported (%s)", t->k18_arg));
      K16_NO("not asked, an argument kind not ported, or a kernel");
   }
   struct air_k16 k = { p, entry, false, inputs, _mesa_pointer_hash_table_create(t->mem),
                        _mesa_pointer_hash_table_create(t->mem), _mesa_pointer_hash_table_create(t->mem) };
   struct hash_table *halias = air_k23_handle_aliases(p, entry, handles);
   /* part 1: every function one block; part 2: the entry a CFG of the class air_k16_cfg ports, every helper one block;
    * part 6 (round 17): a helper with branches, its CFG of that class too (emit_function plans every function alike);
    * part 7 (round 21): a helper past the plan's budget, a straight line at each of its calls (air_k21_build) */
   unsigned shape = air_k16_cfg(t, entry);
   if (!shape)
      return 0;   /* air_k16_cfg said why */
   struct set *multi = _mesa_pointer_set_create(t->mem);
   struct hash_table *chain = _mesa_pointer_hash_table_create(t->mem);   /* round 21: a helper -> its struct k21_fn */
   bool helpers = false;
   for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
      if (L.LLVMIsDeclaration(g) || g == entry || !air_k18_live_fn(t, g))
         continue;   /* round 18: a function prune_unreachable_function_bodies drops is not planned */
      LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(g);
      if (!bb)
         K16_NO("a helper without a block");
      if (air_k18_one_block(t, g))
         continue;
      const char *why = t->k16_why;
      const unsigned hs = air_k16_cfg(t, g);
      if (!hs && getenv("NVMTL_AIR_NIR_DEBUG"))
         fprintf(stderr, "air-nir: k16 helper %s: %s\n", air_name(g, NULL), t->k16_why ? t->k16_why : "?");   /* round 22 */
      if (!hs) {
         /* round 21: a helper the planner does not plan at all (past its budget), read call by call below */
         struct k21_fn *cf = air_k21_build(t, g);
         if (!cf) {
            if (t->k21_why)
               t->k16_why = ralloc_asprintf(t->mem, "%s; as a helper past the plan's budget: %s", t->k16_why, t->k21_why);
            return 0;   /* air_k16_cfg said why, of the helper */
         }
         _mesa_hash_table_insert(chain, g, cf);
         t->k16_why = why;
         continue;
      }
      _mesa_set_add(multi, g);
      helpers = true;
      shape = MAX2(shape, hs);
   }
   /* with function constants the translator specializes the text first (fc_air_specialize.rs) and prunes the branches
    * that become literal (prune_literal_branch_dead_blocks): round 18 reads its CFG through the view of its folding
    * (air_k18_build); without the view its CFG is not the one air_k16_cfg read (not ported) */
   const bool branches = shape >= 2 || chain->entries;
   if (branches && L.LLVMGetNamedMetadataNumOperands(t->module, "air.function_constants") && !t->k18)
      K16_NO(t->k18_why ? t->k18_why : "function constants in a module with branches");
   k.phis = shape >= 2;
   struct set *rawp = NULL;
   bool no_addresses = false;
   for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
      if (L.LLVMIsDeclaration(g) || !air_k18_live_fn(t, g))
         continue;
      if (g != entry)
         for (unsigned i = 0; i < L.LLVMCountParams(g); i++) {
            _mesa_hash_table_insert(k.param_of, L.LLVMGetParam(g, i), (void *)(uintptr_t)(i + 1));
            _mesa_hash_table_insert(k.param_fn, L.LLVMGetParam(g, i), g);
         }
   }
   set_foreach(p->insts, e) {
      LLVMValueRef i = (LLVMValueRef)e->key;
      const int op = L.LLVMGetInstructionOpcode(i);
      /* pointers made or read in ways the translator rewrites before or while it emits (vec_scalar_merge, inline.rs
       * inline_pointer_select_consumers, ptr_phi_load.rs, ptr_table_offsets.rs, device addresses), stores through a
       * buffer (the raw form's guarded stores), atomics and fences */
      const bool in_chain = chain->entries &&
                            _mesa_hash_table_search(chain, L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(i)));
      /* round 22, part 1c: a raw buffer's cursor in a phi or select, lowered to its offset (air_k22_cursor) */
      if ((op == OP_PHI || op == OP_SELECT) && L.LLVMGetTypeKind(L.LLVMTypeOf(i)) == TY_POINTER && !in_chain) {
         if (!k.raw) {
            k.raw = _mesa_pointer_set_create(t->mem);
            rawp = air_k22_raw_params(t, p->insts);
            no_addresses = air_k22_no_addresses(p->insts);
         }
         if (!no_addresses)
            K16_NO("a pointer phi or select in a module that makes pointers by loads or casts");
         if (op == OP_SELECT && air_k22_storage_select(&k, i))
            continue;   /* not a raw cursor: its buffer's uses stay not covered */
         if (!air_k22_cursor(&k, multi, rawp, i)) {
            if (getenv("NVMTL_AIR_NIR_DEBUG")) {
               char *txt = L.LLVMPrintValueToString(i);
               fprintf(stderr, "air-nir: k22 cursor `%.100s` in %s: %s\n", txt ? txt : "?",
                       air_name(L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(i)), NULL), t->k16_why);
               if (txt)
                  L.LLVMDisposeMessage(txt);
            }
            return 0;   /* air_k22_cursor said why */
         }
         _mesa_set_add(k.raw, i);
         continue;
      }
      if ((op == OP_PHI && ((!k.phis && !in_chain) || L.LLVMGetTypeKind(L.LLVMTypeOf(i)) == TY_POINTER)) || op == OP_PTRTOINT ||
          op == OP_INTTOPTR || op == 61 /* fence */ || op == 62 /* cmpxchg */ || op == 63 /* atomicrmw */ ||
          (op == OP_SELECT && L.LLVMGetTypeKind(L.LLVMTypeOf(i)) == TY_POINTER) ||
          (op == OP_STORE && (air_pre_mask(p->ptr, L.LLVMGetOperand(i, 1)) ||
                              L.LLVMGetTypeKind(L.LLVMTypeOf(L.LLVMGetOperand(i, 0))) == TY_POINTER)))
         K16_NO("a pointer phi, select, store or cast, an atomic or a fence");
      /* a texture or a sampler argument only sampled or read by an AIR call (passes/air_calls: an image instruction, no
       * control flow); stored, chosen or passed on, the translator rewrites it (lower_resource_object_fields, handle
       * choices): not ported */
      for (int o = 0; o < L.LLVMGetNumOperands(i); o++) {
         if (!_mesa_set_search(handles, L.LLVMGetOperand(i, o)))
            continue;
         LLVMValueRef callee = op == OP_CALL ? L.LLVMGetCalledValue(i) : NULL;
         const char *name = callee && L.LLVMIsAFunction(callee) && L.LLVMIsDeclaration(callee) ? air_name(callee, NULL) : "";
         /* round 23, piece 2: passed to a helper's parameter that is the same argument (air_k23_handle_aliases) */
         struct hash_entry *pa = callee && L.LLVMIsAFunction(callee) && !L.LLVMIsDeclaration(callee) &&
                                 (unsigned)o < L.LLVMGetNumArgOperands(i) && (unsigned)o < L.LLVMCountParams(callee) ?
                                 _mesa_hash_table_search(halias, L.LLVMGetParam(callee, (unsigned)o)) : NULL;
         struct hash_entry *oa = _mesa_hash_table_search(halias, L.LLVMGetOperand(i, o));
         if (pa && oa && pa->data == oa->data)
            continue;
         if (!air_starts(name, "air.sample_texture_") && !air_starts(name, "air.read_texture_") &&
             !air_starts(name, "air.get_width_texture") && !air_starts(name, "air.get_height_texture"))
            K16_NO("a texture or sampler used other than sampled or read");
      }
      if (op != OP_CALL)
         continue;
      LLVMValueRef callee = L.LLVMGetCalledValue(i);
      if (!callee || !L.LLVMIsAFunction(callee))
         K16_NO("an indirect call");   /* an indirect call */
      if (L.LLVMIsDeclaration(callee)) {
         const char *name = air_name(callee, NULL);
         /* part 3: a memset or memcpy of a constant length between locals (emitter/body/memcpy_memset.rs: stores, no
          * control flow; a dynamic length is a loop, native/dynamic_memcpy.rs), no buffer's pointer among its operands */
         bool local_mem = (air_starts(name, "llvm.memset.") || air_starts(name, "llvm.memcpy.")) &&
                          L.LLVMGetNumArgOperands(i) >= 3 && L.LLVMIsAConstantInt(L.LLVMGetOperand(i, 2));
         for (unsigned a = 0; local_mem && a < L.LLVMGetNumArgOperands(i); a++)
            local_mem = !air_pre_mask(p->ptr, L.LLVMGetOperand(i, a));
         if (!local_mem &&
             (strstr(name, "atomic") || strstr(name, "imageblock") || strstr(name, "ray") || strstr(name, "intersection") ||
              strstr(name, "matrix") || strstr(name, "agx") || strstr(name, "simdgroup") || strstr(name, "memcpy") ||
              strstr(name, "memmove") || strstr(name, "memset")))
            K16_NO("a declaration call not ported (atomic, imageblock, ray, matrix, agx, simdgroup, mem*)");
         continue;
      }
      if (callee == entry)
         K16_NO("the entry called");
      /* part 6: inline_multiblock splices a helper with branches at its call: the call's block split at the call, the
       * head branching to the callee's entry (or its entry's instructions appended to the head), every return a branch
       * to the continuation, which takes the rest of the block and an OpPhi of the returned values; the caller's phis
       * that named the block name the continuation. A call in a loop header (its OpLoopMerge after the call:
       * lift_loop_merge_from_split_tail, split_inlined_selection_merge) is not ported: the call's block is no loop header;
       * and its function is the entry or a helper with branches (a one-block helper is spliced into its caller's block
       * first). Round 22, part 1c: a call in a selection header (RenderBox's Gradient::color calls fold_value in the block
       * of its switch, primitive_gradient_fragment calls primitive_shape in a diamond's head): the tail after the call
       * holds the header's OpSelectionMerge and its branch or switch, no OpLoopMerge, so lift_loop_merge_from_split_tail
       * returns nothing and the continuation takes them whole: it is the selection's header, the callee's blocks before
       * it. Not where a successor is a loop header the block branches back to (a latch) */
      struct hash_entry *che = chain->entries ? _mesa_hash_table_search(chain, callee) : NULL;
      if (_mesa_set_search(multi, callee) || che) {
         LLVMBasicBlockRef cb = L.LLVMGetInstructionParent(i);
         LLVMValueRef cf = L.LLVMGetBasicBlockParent(cb);
         LLVMValueRef term = L.LLVMGetBasicBlockTerminator(cb);
         const int top = term ? L.LLVMGetInstructionOpcode(term) : -1;
         struct hash_entry *be = t->k16_blocks ? _mesa_hash_table_search(t->k16_blocks, cb) : NULL;
         const bool one_block = L.LLVMGetFirstBasicBlock(cf) && air_k18_one_block(t, cf);
         bool sel_head = (top == OP_BR && L.LLVMGetNumSuccessors(term) == 2) || top == OP_SWITCH;
         for (unsigned q = 0; sel_head && q < L.LLVMGetNumSuccessors(term); q++)
            sel_head = !air_k22_dominates(t, cf, L.LLVMGetSuccessor(term, q), cb);
         if ((cf != entry && !_mesa_set_search(multi, cf)) ||
             !(top == OP_RET || (top == OP_BR && L.LLVMGetNumSuccessors(term) == 1) || (sel_head && !one_block)) ||
             (!one_block && (!be || ((const struct k16_blk *)be->data)->header)))
            K16_NO("a helper with branches called where its splice is not ported");
         /* round 21: a helper past the plan's budget, where this call's constants leave it a straight line */
         LLVMValueRef up[8];
         unsigned budget = 64;
         t->k21_why = NULL;
         if (che && air_k18_live_block(t, cb) && !air_k21_folds_up(t, che->data, i, entry, up, 0, &budget))
            K16_NO(t->k21_why ? ralloc_asprintf(t->mem, "a helper past the plan's budget that a call's constants do not "
                                                         "fold to a straight line (%s)", t->k21_why)
                              : "a helper past the plan's budget that a call's constants do not fold to a straight line");
      }
      /* part 2: a buffer's pointer passed to a helper may be a byte cursor the emitter refuses to pass, whose call it
       * splices and emits again with the relooper feed (emit_tiers.rs inline_cursor_call_sites): not ported. Round 18,
       * part 2: a pointer that is a function's parameter itself (the entry's buffer argument, or the parameter of a
       * helper it was passed to) is no cursor. emitter/body/calls.rs refuses an argument the emitter keeps in
       * unmodeled_pointers with a modelable raw offset, where the callee dereferences the parameter; a name enters
       * unmodeled_pointers only as the result of an instruction (index_ptr.rs define_unmodeled_pointer_value and
       * define_unmodeled_byte_pointer_value, emit_unmodeled_byte_pointer_copy; gep_provenance.rs's raw GEPs; the casts,
       * selects, phis, freezes and calls that carry one in core_inst.rs, select.rs, select_gep.rs, phi_merge.rs,
       * freeze_unary.rs, calls.rs, air_calls.rs), never a parameter, and raw_device_call_arg_id, which takes a raw
       * buffer's argument first, finds every such call's constant offset the parameter's own (0): the call is emitted
       * with the pointer, no splice, no relooper feed, and the spliced helper's access chains are the caller's buffer's
       * (air_k16_chain follows the parameter to its call sites) */
      for (unsigned a = 0; branches && a < L.LLVMGetNumArgOperands(i); a++) {
         LLVMValueRef arg = L.LLVMGetOperand(i, a);
         if (air_pre_mask(p->ptr, arg) && !L.LLVMIsAArgument(arg))
            K16_NO("a buffer pointer passed to a helper with branches present");
      }
      struct hash_entry *ce = _mesa_hash_table_search(k.calls, callee);
      struct util_dynarray *sites = ce ? ce->data : NULL;
      if (!sites) {
         sites = rzalloc(t->mem, struct util_dynarray);
         util_dynarray_init(sites, t->mem);
         _mesa_hash_table_insert(k.calls, callee, sites);
      }
      util_dynarray_append(sites, i);
   }
   uint32_t covered = 0, use_bad = 0;
   u_foreach_bit(b, asked & nbufs) {
      const uint32_t bit = 1u << b;
      bool ok = true;
      LLVMValueRef at = NULL;
      unsigned at_ids = 0;
      set_foreach(p->insts, e) {
         LLVMValueRef i = (LLVMValueRef)e->key;
         if (air_k23_dead(&k, L.LLVMGetInstructionParent(i)))
            continue;   /* round 23, piece 4: not in the module the wrapper reads */
         at = i;
         const int op = L.LLVMGetInstructionOpcode(i);
         for (int o = 0; ok && o < L.LLVMGetNumOperands(i); o++) {
            const uint32_t m = air_pre_mask(p->ptr, L.LLVMGetOperand(i, o));
            if (!(m & bit))
               continue;
            if (m != bit)
               ok = false;   /* a pointer into more than one buffer */
            else if (op == OP_GEP || op == OP_BITCAST || op == OP_ADDRSPACECAST || op == OP_LOAD)
               ok = o == 0;
            else if ((op == OP_PHI || op == OP_SELECT) && k.raw && _mesa_set_search(k.raw, i))
               ok = true;   /* round 22, part 1c: a raw cursor's phi or select (its chains walked through it) */
            else if (op == OP_CALL) {
               LLVMValueRef callee = L.LLVMGetCalledValue(i);
               ok = callee && L.LLVMIsAFunction(callee) && !L.LLVMIsDeclaration(callee) &&
                    (unsigned)o < L.LLVMGetNumArgOperands(i) && (unsigned)o < L.LLVMCountParams(callee);
            } else
               ok = false;
         }
         if (!ok) {
            use_bad |= bit;
            break;
         }
         if (op == OP_LOAD && k.raw && k.raw->entries && (air_pre_mask(p->ptr, L.LLVMGetOperand(i, 0)) & bit)) {
            /* round 22, part 1c: a load through a raw cursor's phi or select itself (no GEP of it): its access chain
             * indexes the root with the cursor's offset */
            struct set *seen = _mesa_pointer_set_create(t->mem);
            unsigned ids = 1;
            ids += 5;
            ok = air_k22_raw_ids(&k, L.LLVMGetOperand(i, 0), seen, &ids, 0) && ids <= K16_BUDGET;
            at_ids = ids;
            if (!ok)
               break;
         }
         if (op == OP_GEP && (air_pre_mask(p->ptr, L.LLVMGetOperand(i, 0)) & bit)) {
            struct set *seen = _mesa_pointer_set_create(t->mem);
            unsigned ids = 1;   /* the GLSL.std.450 import an OpExtInst names */
            if (k.raw && k.raw->entries && air_k22_through_raw(&k, i))
               ok = (ids += 5, air_k22_raw_ids(&k, i, seen, &ids, 0)) && ids <= K16_BUDGET;
            else
               ok = air_k16_chain(&k, i, seen, &ids, 0) && ids <= K16_BUDGET;
            at_ids = ids;
            if (!ok)
               break;
         }
      }
      if (ok)
         covered |= bit;
      else
         t->k16_why = "a buffer used, or indexed, in a way not ported";
      if (!ok && at && getenv("NVMTL_AIR_NIR_DEBUG")) {
         char *txt = L.LLVMPrintValueToString(at);
         fprintf(stderr, "air-nir: k16 buffer %u not covered at `%.120s` in %s (ids %u)\n", b, txt ? txt : "?",
                 air_name(L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(at)), NULL), at_ids);
         if (txt)
            L.LLVMDisposeMessage(txt);
      }
   }
   /* round 22, part 1c: the asked buffers part 1 decides kept (air_k22_kept): their uses followed (no other use of
    * their pointers), an unsized device buffer of no air.struct_type_info (rta) whose entry parameter is raw */
   uint32_t kept22 = 0;
   if (asked & nbufs & rta & ~covered & ~use_bad) {
      if (!rawp)
         rawp = air_k22_raw_params(t, p->insts);
      struct hash_table *memo = _mesa_pointer_hash_table_create(t->mem);
      u_foreach_bit(b, asked & nbufs & rta & ~covered & ~use_bad) {
         const uint32_t bit = 1u << b;
         bool raw = false;
         for (unsigned q = 0; q < L.LLVMCountParams(entry); q++)
            if (air_pre_mask(p->ptr, L.LLVMGetParam(entry, q)) == bit)
               raw = _mesa_set_search(rawp, L.LLVMGetParam(entry, q)) != NULL;
         if (raw && air_k22_kept(&k, memo, bit))
            kept22 |= bit;
      }
   }
   t->pre_kept22 = kept22;
   /* round 23, piece 1: an asked buffer whose block, as the translator types it, holds no runtime array
    * (air_k23_no_rta): kept_roots never keeps it, however it is used or indexed */
   uint32_t typed23 = 0;
   u_foreach_bit(b, asked & nbufs & ~covered & ~kept22) {
      const uint32_t bit = 1u << b;
      LLVMValueRef q = NULL;
      unsigned nq = 0;
      for (unsigned i = 0; i < L.LLVMCountParams(entry); i++)
         if (air_pre_mask(p->ptr, L.LLVMGetParam(entry, i)) == bit)
            q = L.LLVMGetParam(entry, i), nq++;
      const char *why = "more than one parameter of the buffer";
      LLVMTypeRef block = NULL;
      if (nq == 1 && air_k23_no_rta(t, entry, q, &block, &why))
         typed23 |= bit;
      if (getenv("NVMTL_AIR_NIR_DEBUG")) {
         char *ts = ralloc_strdup(t->mem, "");
         if (block)
            air_k23_type_str(t, &ts, block, 0);
         if (block)
            fprintf(stderr, "air-nir: k23 buffer %u block %s: no runtime array\n", b, ts);
         else
            fprintf(stderr, "air-nir: k23 buffer %u not typed: %s\n", b, why);
      }
   }
   covered |= typed23;
   if (typed23 && !(asked & nbufs & ~covered & ~kept22))
      t->k16_why = NULL;   /* every asked buffer decided */
   *kept = kc | kept22;
   *part = covered || kc || kept22 ? (chain->entries ? 7 : helpers ? 6 : shape) : 0;
   return covered;
}

/* Round 21: the uses of a disabled pointer argument the port follows. The translator binds such a parameter to
 * ZeroPointer (stage_input/mod.rs zero_private_var: an unnamed Private variable, null; collapse.rs splices its uses);
 * rewrite_private_zero_root_loads makes a load of it, or of a pure alias, a null constant, and
 * neutralize_private_placeholder_access_chains every access chain, select or phi rooted at it a copy of a zero
 * placeholder: in its final module no such variable is left and every load through the argument reads a constant. The
 * argument is no buffer here (air_fc_arg_present 0: no p.ptr bit, no candidate root), and a load through it is a value
 * the index walks do not port (air_k16_index, air_pre_sure_data, air_post_sure_data): whatever the translator makes of
 * it, the port never decides from it. Followed: GEPs of it, a select of two values both derived from it alone, loads
 * through those, and the value handed to a defined helper whose parameter is used the same way; anything else (a store,
 * an atomic or other call of a declaration, a phi, a pointer compared, converted, stored or returned) stays "used". */
static bool
air_k21_zero_derived(LLVMValueRef v, LLVMValueRef root, struct set *seen, unsigned depth)
{
   if (v == root)
      return true;
   if (depth > 32 || !L.LLVMIsAInstruction(v))
      return false;
   if (_mesa_set_search(seen, v))
      return true;   /* a cycle through a phi: its other values decide */
   _mesa_set_add(seen, v);
   switch (L.LLVMGetInstructionOpcode(v)) {
   case OP_GEP: case OP_BITCAST: case OP_ADDRSPACECAST:
      return air_k21_zero_derived(L.LLVMGetOperand(v, 0), root, seen, depth + 1);
   case OP_SELECT:
      return air_k21_zero_derived(L.LLVMGetOperand(v, 1), root, seen, depth + 1) &&
             air_k21_zero_derived(L.LLVMGetOperand(v, 2), root, seen, depth + 1);
   case OP_PHI:
      for (unsigned i = 0; i < L.LLVMCountIncoming(v); i++)
         if (!air_k21_zero_derived(L.LLVMGetIncomingValue(v, i), root, seen, depth + 1))
            return false;
      return true;
   default:
      return false;
   }
}

/* the entry argument a texture value stands for: itself, or a helper's parameter every live call passes one such
 * argument (round 23, piece 3); NULL otherwise */
static LLVMValueRef
air_k23_resolve_null(struct air_tr *t, struct set *insts, LLVMValueRef entry, LLVMValueRef v)
{
   for (unsigned depth = 0; depth < 16 && v && L.LLVMIsAArgument(v); depth++) {
      LLVMValueRef fn = NULL;
      unsigned index = 0;
      for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g && !fn; g = L.LLVMGetNextFunction(g))
         for (unsigned i = 0; i < L.LLVMCountParams(g) && !fn; i++)
            if (L.LLVMGetParam(g, i) == v)
               fn = g, index = i;
      if (!fn || fn == entry)
         return v;
      LLVMValueRef one = NULL;
      set_foreach(insts, e) {
         LLVMValueRef c = (LLVMValueRef)e->key;
         if (L.LLVMGetInstructionOpcode(c) != OP_CALL || L.LLVMGetCalledValue(c) != fn)
            continue;
         LLVMValueRef a = index < L.LLVMGetNumArgOperands(c) ? L.LLVMGetOperand(c, index) : NULL;
         if (!a || (one && a != one))
            return NULL;
         one = a;
      }
      v = one;
   }
   return v && L.LLVMIsAArgument(v) ? v : NULL;
}

/* an AIR system value as meta/mod.rs reads one (air_role_is_system_value: AIR_SYSTEM_VALUE_ROLES, or an execution-group
 * role: [dispatch_]thread_index_in_G, G_index_in_threadgroup, Gs_per_threadgroup, threads_per_G for G quadgroup or
 * simdgroup), its "air." kind */
static bool
air_k23_sysval(const char *kind)
{
   if (!kind || !air_starts(kind, "air."))
      return false;
   static const char *const sysval[] = {
      "amplification_count", "amplification_id", "barycentric_coord", "base_instance", "base_vertex",
      "dispatch_threads_per_threadgroup", "front_facing", "instance_id", "patch_id", "point_coord", "position",
      "position_in_patch", "primitive_id", "render_target_array_index", "sample_id", "sample_mask_in",
      "thread_index_in_threadgroup", "thread_position_in_grid", "thread_position_in_threadgroup",
      "threadgroup_position_in_grid", "threadgroups_per_grid", "threads_per_grid", "threads_per_threadgroup", "vertex_id",
      "viewport_array_index",
   };
   const char *role = kind + 4;
   for (unsigned i = 0; i < ARRAY_SIZE(sysval); i++)
      if (!strcmp(role, sysval[i]))
         return true;
   const char *m = air_starts(role, "dispatch_") ? role + 9 : role;
   static const char *const groups[] = { "quadgroup", "simdgroup" };
   for (unsigned g = 0; g < ARRAY_SIZE(groups); g++) {
      char a[64], b[64], d[64], e[64];
      snprintf(a, sizeof a, "thread_index_in_%s", groups[g]);
      snprintf(b, sizeof b, "%s_index_in_threadgroup", groups[g]);
      snprintf(d, sizeof d, "%ss_per_threadgroup", groups[g]);
      snprintf(e, sizeof e, "threads_per_%s", groups[g]);
      if (!strcmp(m, a) || !strcmp(m, b) || !strcmp(m, d) || !strcmp(m, e))
         return true;
   }
   return false;
}

/* Round 23, piece 5a: a fragment function's argument whose function-constant gate the translator keeps (air_tx_gate -1:
 * static_init_int_global_values gives its global no value, CoreAnimation's has_dest_2 and has_point_coord, which the
 * static initializer computes through a phi). specialize_function_constant_metadata then leaves the node as it is
 * ("air.function_constant" stays), and meta/mod.rs's fragment parse binds it by primary_role, which skips the
 * "function_constant" marker: the kind after the gate, bound whatever the gate's value at run time, except a system value
 * (present_system_value_role: AIR_SYSTEM_VALUE_ROLES or an execution-group role, dropped where
 * metadata_enabled_by_default is false, as it is for a gate global without a value), which no role binds: stage_input's
 * last arm, ZeroValue (const_zero: an OpUndef) for a value. Returns 1 (bound as its kind), 0 (ZeroValue) or -1 (not
 * ported: a kind whose binding reads a location this does not read: a texture, sampler or buffer whose location is not a
 * literal) */
static int
air_k23_kept_gate(LLVMValueRef *ops, unsigned c, unsigned first)
{
   const char *kind = first > 0 && first - 1 < c ? air_md_string(ops[first - 1]) : NULL;
   if (!kind || !air_starts(kind, "air."))
      return -1;
   if (air_k23_sysval(kind))
      return 0;
   if (!strcmp(kind, "air.fragment_input"))
      return 1;   /* FragRole::Varying */
   if (!strcmp(kind, "air.render_target") || !strcmp(kind, "air.texture") || !strcmp(kind, "air.sampler") ||
       !strcmp(kind, "air.buffer")) {
      /* ColorInput(render_target_location), Texture(variant_texture_slot), Sampler, Buffer(location_index_with_static):
       * ported where the location is a literal (a global's location is read through static values not followed here) */
      uint64_t n;
      if (!strcmp(kind, "air.render_target"))
         return first < c && air_md_int(ops[first], &n) ? 1 : -1;
      for (unsigned q = first; q + 1 < c; q++) {
         const char *key = air_md_string(ops[q]);
         if (key && !strcmp(key, "air.location_index"))
            return air_md_int(ops[q + 1], &n) ? 1 : -1;
      }
      return -1;
   }
   return -1;
}

/* Round 23, piece 3: the uses of a disabled texture argument the port follows (RenderBox's primitive_image passes its
 * noise texture, under image_dither, to Image::sample, which samples it in a block the shader state decides). The
 * translator binds it as meta's variant_absent_texture (meta/mod.rs: a texture whose function-constant gate
 * specialize_function_constant_metadata disabled) to ZeroPointer (stage_input/mod.rs zero_private_var, recorded in
 * variant_absent_texture_values); once the helpers are spliced into the entry, an air.sample_texture_* or
 * air.read_texture_* call on it is lower_null_texture_result (air_calls/images/sample.rs, write_read.rs:
 * recovered_image_for_private_operand finds no image for a variant-absent texture): an OpCompositeConstruct of a null
 * colour and an undef, no image instruction, so data_dependent never finds data in it. Followed: such a call with the
 * argument as its texture, and the argument passed to a defined helper whose every live call passes it there, its
 * parameter used the same way. The calls are recorded in t->k23_null: no data to the kept-buffer walks (air_k22_sure;
 * air_k16_index ports no image call), so no decision rests on their value either way. */
static bool
air_k23_null_texture(struct air_tr *t, struct set *insts, LLVMValueRef entry, LLVMValueRef v, LLVMValueRef root,
                     unsigned depth)
{
   if (depth > 16)
      return false;
   for (LLVMUseRef u = L.LLVMGetFirstUse(v); u; u = L.LLVMGetNextUse(u)) {
      LLVMValueRef user = L.LLVMGetUser(u);
      if (!L.LLVMIsAInstruction(user) || !_mesa_set_search(insts, user))
         continue;
      if (L.LLVMGetInstructionOpcode(user) != OP_CALL)
         return false;
      LLVMValueRef callee = L.LLVMGetCalledValue(user);
      if (!callee || !L.LLVMIsAFunction(callee))
         return false;
      if (L.LLVMIsDeclaration(callee)) {
         const char *name = air_name(callee, NULL);
         if (!(air_starts(name, "air.sample_texture_") || air_starts(name, "air.read_texture_")) ||
             L.LLVMGetNumArgOperands(user) < 2 || L.LLVMGetOperand(user, 0) != v)
            return false;
         for (unsigned i = 1; i < L.LLVMGetNumArgOperands(user); i++)
            if (L.LLVMGetOperand(user, i) == v)
               return false;
         if (!t->k23_null)
            t->k23_null = _mesa_pointer_set_create(t->mem);
         _mesa_set_add(t->k23_null, user);
         continue;
      }
      for (unsigned i = 0; i < L.LLVMGetNumArgOperands(user); i++) {
         if (L.LLVMGetOperand(user, i) != v)
            continue;
         if (i >= L.LLVMCountParams(callee))
            return false;
         /* every live call of the helper passes the argument itself there */
         set_foreach(insts, e) {
            LLVMValueRef c = (LLVMValueRef)e->key;
            if (L.LLVMGetInstructionOpcode(c) == OP_CALL && L.LLVMGetCalledValue(c) == callee &&
                (i >= L.LLVMGetNumArgOperands(c) || air_k23_resolve_null(t, insts, entry, L.LLVMGetOperand(c, i)) != root))
               return false;
         }
         if (!air_k23_null_texture(t, insts, entry, L.LLVMGetParam(callee, i), root, depth + 1))
            return false;
      }
   }
   return true;
}

static bool
air_k21_zero_uses(struct air_tr *t, struct set *insts, struct set *done, LLVMValueRef v, LLVMValueRef root, unsigned depth)
{
   if (depth > 48)
      return false;
   if (_mesa_set_search(done, v))
      return true;
   _mesa_set_add(done, v);
   for (LLVMUseRef u = L.LLVMGetFirstUse(v); u; u = L.LLVMGetNextUse(u)) {
      LLVMValueRef user = L.LLVMGetUser(u);
      if (!L.LLVMIsAInstruction(user) || !_mesa_set_search(insts, user))
         continue;
      switch (L.LLVMGetInstructionOpcode(user)) {
      case OP_GEP: case OP_BITCAST: case OP_ADDRSPACECAST:
         if (L.LLVMGetOperand(user, 0) != v || !air_k21_zero_uses(t, insts, done, user, root, depth + 1))
            return false;
         break;
      case OP_SELECT: case OP_PHI: {
         /* a select (not on its condition) or a phi all of whose values derive from this argument alone */
         if (L.LLVMGetInstructionOpcode(user) == OP_SELECT && L.LLVMGetOperand(user, 0) == v)
            return false;
         struct set *seen = _mesa_pointer_set_create(t->mem);
         const bool alone = air_k21_zero_derived(user, root, seen, 0);
         _mesa_set_destroy(seen, NULL);
         if (!alone || !air_k21_zero_uses(t, insts, done, user, root, depth + 1))
            return false;
         break;
      }
      case OP_LOAD:
         break;
      case OP_CALL: {
         LLVMValueRef callee = L.LLVMGetCalledValue(user);
         if (!callee || !L.LLVMIsAFunction(callee) || L.LLVMIsDeclaration(callee))
            return false;
         for (unsigned i = 0; i < L.LLVMGetNumArgOperands(user); i++) {
            if (L.LLVMGetOperand(user, i) != v)
               continue;
            if (i >= L.LLVMCountParams(callee))
               return false;
            LLVMValueRef param = L.LLVMGetParam(callee, i);
            if (!air_k21_zero_uses(t, insts, done, param, param, depth + 1))
               return false;
         }
         break;
      }
      default:
         return false;
      }
   }
   return true;
}

static void
air_dd_before_passes(struct air_tr *t)
{
   static const char *const lists[] = { "air.kernel", "air.vertex", "air.fragment" };
   LLVMValueRef f = NULL, args_node = NULL;
   unsigned stage = 0;
   for (unsigned l = 0; l < ARRAY_SIZE(lists) && !f; l++) {
      unsigned n = L.LLVMGetNamedMetadataNumOperands(t->module, lists[l]);
      LLVMValueRef *nodes = n ? rzalloc_array(t->mem, LLVMValueRef, n) : NULL;
      if (n)
         L.LLVMGetNamedMetadataOperands(t->module, lists[l], nodes);
      for (unsigned i = 0; i < n; i++) {
         LLVMValueRef *ops;
         unsigned c = air_md_operands(nodes[i], &ops, t->mem);
         if (c < 3 || !ops[0] || !L.LLVMIsAFunction(ops[0]))
            continue;
         if (t->req->entry && strcmp(air_name(ops[0], NULL), t->req->entry))
            continue;
         f = ops[0];
         args_node = ops[2];
         stage = l;
         break;
      }
   }
   t->pre_done = true;
   if (!f || !args_node || !L.LLVMIsAMDNode(args_node))
      return;
   /* round 18: with function constants, the module as the translator folds them (air_k18_build): its functions,
    * blocks and instructions kept, its substituted values; without the view every analysis reads the AIR as before */
   t->k18 = NULL;
   t->k18_why = NULL;
   if (L.LLVMGetNamedMetadataNumOperands(t->module, "air.function_constants"))
      t->k18 = air_k18_build(t, f);
   struct air_pre p = { t, _mesa_pointer_set_create(t->mem), _mesa_pointer_hash_table_create(t->mem),
                        _mesa_pointer_set_create(t->mem), _mesa_pointer_hash_table_create(t->mem),
                        _mesa_pointer_hash_table_create(t->mem) };
   for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
      if (L.LLVMIsDeclaration(g) || !air_k18_live_fn(t, g))
         continue;
      if (g != f)
         for (unsigned k = 0; k < L.LLVMCountParams(g); k++)
            _mesa_hash_table_insert(p.params, L.LLVMGetParam(g, k), (void *)1);
      for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(g); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
         if (!air_k18_live_block(t, bb))
            continue;
         for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
            bool literal;
            if (air_k18_value(t, i, &literal) == i)
               _mesa_set_add(p.insts, i);   /* a folded instruction is dropped (its uses read its substitution) */
         }
      }
   }
   /* the entry's buffers, and what it reads that the translator's module loads */
   LLVMValueRef *nodes;
   unsigned na = air_md_operands(args_node, &nodes, t->mem);
   const unsigned params = L.LLVMCountParams(f);
   uint32_t nunsure = 0, nbufs = 0;   /* buffers whose block the translator may not type a runtime array; every buffer */
   uint32_t cnst = 0;                 /* round 17: unsized constant buffers of no structure (air_k17_kept_typing) */
   uint32_t layout_bufs = 0;          /* round 22: buffers with air.struct_type_info */
   uint32_t layout_m0_not = 0;        /* round 23: ... of them, the ones whose first member is not air_k23_layout_raw_block's */
   /* round 16, part 1: the stage inputs the translator reads with an OpLoad of an Input variable, and whether every
    * argument is of a kind part 1 ports (a buffer or one of those inputs, none under a function constant) */
   struct set *k16_inputs = _mesa_pointer_set_create(t->mem), *k16_handles = _mesa_pointer_set_create(t->mem);
   unsigned k16_args = 0;
   bool k16_ok = na == params;
   for (unsigned i = 0; i < na; i++) {
      LLVMValueRef *ops;
      unsigned c = air_md_operands(nodes[i], &ops, t->mem);
      uint64_t index;
      const char *kind = c >= 2 ? air_md_string(ops[1]) : NULL;
      if (!kind || !air_md_int(ops[0], &index) || index >= params) {
         k16_ok = false, t->k18_arg = "an argument without a kind or an index";
         continue;
      }
      {
         LLVMValueRef kp = L.LLVMGetParam(f, (unsigned)index);
         const bool value = L.LLVMGetTypeKind(L.LLVMTypeOf(kp)) != TY_POINTER;
         /* round 18: an argument a function constant gates, as the translator's specialization leaves it
          * (specialize_function_constant_metadata: its gate's value in static_init_int_global_values, air_k18_gate):
          * enabled, the kind after the gate; disabled, not bound (ported when nothing the translator keeps uses its
          * parameter); a gate the translator keeps, or one the frontend's own value differs from, is not ported */
         const char *k16_kind = kind;
         unsigned k16_first = 2;
         int k16_present = 1;
         bool k23_undef = false;   /* round 23, piece 5a: a system value the translator binds to an OpUndef */
         if (!strcmp(kind, "air.function_constant")) {
            k16_present = -1;
            if (c >= 4 && air_md_string(ops[3]) && t->k18) {
               struct air_arg fa = { 0 };
               fa.fc_node = ops[2];
               const int tr = air_k18_gate(t, ops[2]);
               if (tr >= 0 && tr == air_fc_arg_present(t, &fa))
                  k16_present = tr;
               else if (tr == -1 && stage == 2) {
                  k16_present = air_k23_kept_gate(ops, c, 4);   /* round 23, piece 5a: a gate the translator keeps */
                  k23_undef = k16_present == 0;
               }
               k16_kind = air_md_string(ops[3]);
               k16_first = 4;
            }
         }
         /* a disabled argument's parameter is ZeroValue (a constant) or, a pointer, ZeroPointer (a Private zero
          * variable, stage_input/mod.rs): a value is read as its constant; a pointer is ported where nothing the
          * translator keeps uses it (a use is a kept instruction, a phi's only where its incoming edge is kept) */
         bool used = false;
         /* round 21: the uses the port follows (air_k21_zero_uses) are not "used" */
         struct set *k21_done = k16_present == 0 && !value ? _mesa_pointer_set_create(t->mem) : NULL;
         /* round 23, piece 3: a disabled texture sampled or read, here or in a helper (air_k23_null_texture) */
         const bool null_tex = k16_present == 0 && !value && !strcmp(k16_kind, "air.texture") &&
                               air_k23_null_texture(t, p.insts, f, kp, kp, 0);
         if (k16_present == 0 && !value && !null_tex && !air_k21_zero_uses(t, p.insts, k21_done, kp, kp, 0))
            for (LLVMUseRef u = L.LLVMGetFirstUse(kp); u && !used; u = L.LLVMGetNextUse(u)) {
               LLVMValueRef user = L.LLVMGetUser(u);
               if (!_mesa_set_search(p.insts, user))
                  continue;
               if (L.LLVMGetInstructionOpcode(user) != OP_PHI) {
                  used = true;
                  continue;
               }
               for (unsigned q = 0; q < L.LLVMCountIncoming(user) && !used; q++)
                  used = L.LLVMGetIncomingValue(user, q) == kp &&
                         air_k18_incoming(t, L.LLVMGetIncomingBlock(user, q), L.LLVMGetInstructionParent(user));
            }
         if (k16_present == 0 && value && !k23_undef)
            air_k18_add_zero(t, kp);
         if (k23_undef && value) {
            /* round 23, piece 5a: stage_input's ZeroValue is const_zero, an OpUndef (stage_input/layout.rs): a global id,
             * no data to data_dependent, and no constant to prune_constant_cfg's forward_eval (its constants are the
             * OpConstant* ones), so not the zero a disabled argument's reads fold with: read as a stage input is (not
             * data, folded nowhere, its ids counted over: K16_INPUT_IDS for the one id) */
            _mesa_set_add(k16_inputs, kp);
            k16_args++;
         } else if (k16_present < 0 || used) {
            k16_ok = false, t->k18_arg = ralloc_asprintf(t->mem, "%s %u", used ? "a disabled argument used" :
                                                         "a gated argument whose gate is not known", (unsigned)index);
         } else if (k16_present == 0) {
            k16_args++;
         } else if (value && (stage == 1 ? !strcmp(k16_kind, "air.vertex_id") || !strcmp(k16_kind, "air.instance_id") ||
                                           !strcmp(k16_kind, "air.patch_id") || !strcmp(k16_kind, "air.position_in_patch")
                                         : stage == 2 && (!strcmp(k16_kind, "air.fragment_input") ||
                                                          !strcmp(k16_kind, "air.position")))) {
            _mesa_set_add(k16_inputs, kp);
            k16_args++;
         } else if (value && stage == 2 && !strcmp(k16_kind, "air.point_coord") &&
                    L.LLVMGetTypeKind(L.LLVMTypeOf(kp)) == TY_VECTOR && L.LLVMGetVectorSize(L.LLVMTypeOf(kp)) == 2 &&
                    L.LLVMGetTypeKind(L.LLVMGetElementType(L.LLVMTypeOf(kp))) == TY_FLOAT) {
            /* round 23, piece 5a: [[point_coord]] as stage_input binds it, a float2 only (another type the translator
             * refuses): ParamBinding::LoadVar of the PointCoord Input variable, an OpLoad of an Input, not data */
            _mesa_set_add(k16_inputs, kp);
            k16_args++;
         } else if (value && stage == 2 && !strcmp(k16_kind, "air.render_target")) {
            /* round 18: a colour input (programmable blending: the translator reads the attachment, an image read,
             * data_dependent's data): an index of it is not ported (not one of k16_inputs) */
            k16_args++;
         } else if (!strcmp(k16_kind, "air.buffer") && !value) {
            k16_args++;
         } else if (!value && (!strcmp(k16_kind, "air.sampler") || !strcmp(k16_kind, "air.texture"))) {
            /* a texture or a sampler, its uses checked in air_k16_part1; an array of textures is not ported */
            bool array = false;
            for (unsigned q = k16_first; q < c; q++) {
               const char *key = air_md_string(ops[q]);
               array |= key && (strstr(key, "array") != NULL);
            }
            if (array)
               k16_ok = false, t->k18_arg = "an array of textures";
            else {
               _mesa_set_add(k16_handles, kp);
               k16_args++;
            }
         } else {
            k16_ok = false, t->k18_arg = k16_kind;
         }
      }
      /* round 14: an argument that exists only under a function constant ({index, "air.function_constant", constant,
       * kind, ...}, as air_read_arg reads it): its kind and keys after the constant; one the constant leaves out is not
       * bound. Before, such a buffer was never asked about: RenderBox's gradient fragments, whose [[buffer(3)]] is a
       * constant block or a device buffer of stops by a constant, read the device one through its address in two of
       * iconservicesagent's recorded sets where the translator keeps it a bounds-checked descriptor. */
      unsigned first = 2;
      if (!strcmp(kind, "air.function_constant") && c >= 4 && air_md_string(ops[3])) {
         struct air_arg fa = { 0 };
         fa.fc_node = ops[2];
         if (air_fc_arg_present(t, &fa) == 0) {
            /* round 23, piece 5a: a [[color(n)]] input whose gate the translator keeps is its ColorInput (an image
             * read: data) whatever this frontend's own value of the gate (air_k23_kept_gate) */
            if (stage == 2 && t->k18 && !strcmp(air_md_string(ops[3]), "air.render_target") && air_k18_gate(t, ops[2]) == -1)
               _mesa_set_add(p.sources, L.LLVMGetParam(f, (unsigned)index));
            continue;
         }
         kind = air_md_string(ops[3]);
         first = 4;
      }
      LLVMValueRef param = L.LLVMGetParam(f, (unsigned)index);
      if (stage == 0 ? (!strcmp(kind, "air.thread_position_in_grid") || !strcmp(kind, "air.threadgroup_position_in_grid") ||
                        !strcmp(kind, "air.threads_per_grid") || !strcmp(kind, "air.threadgroups_per_grid"))
                     : !strcmp(kind, "air.render_target"))
         _mesa_set_add(p.sources, param);
      if (strcmp(kind, "air.buffer"))
         continue;
      uint32_t bit = 0;
      bool sized = false, layout = false, layout_m0 = false;
      for (unsigned k = first; k < c; k++) {
         const char *key = air_md_string(ops[k]);
         uint64_t loc;
         if (key && !strcmp(key, "air.buffer_size"))
            sized = true;
         if (key && !strcmp(key, "air.struct_type_info")) {
            layout = true;
            /* round 23, piece 4: its first member a scalar or a structure (air_k23_layout_raw_block) */
            layout_m0 = k + 1 < c && air_k23_layout_raw_block(t, ops[k + 1]);
         }
         if (k + 1 < c && key && !strcmp(key, "air.location_index") && air_md_int(ops[k + 1], &loc) && loc < NVMTL_AIR_NIR_MAX_BUFFERS)
            bit = 1u << loc;
      }
      air_pre_or(p.ptr, param, bit);
      if (layout)
         layout_bufs |= bit;
      if (layout && !layout_m0)
         layout_m0_not |= bit;
      /* round 12: only an unsized device buffer is a block the translator surely gives a runtime array */
      if (bit && (sized || L.LLVMGetTypeKind(L.LLVMTypeOf(param)) != TY_POINTER ||
                  L.LLVMGetPointerAddressSpace(L.LLVMTypeOf(param)) != 1 || (nunsure & bit)))
         nunsure |= bit;
      /* round 17: an unsized constant buffer without air.struct_type_info, at a location no other argument has */
      if (bit && (nbufs & bit))
         cnst &= ~bit;
      else if (bit && !sized && !layout && L.LLVMGetTypeKind(L.LLVMTypeOf(param)) == TY_POINTER &&
               L.LLVMGetPointerAddressSpace(L.LLVMTypeOf(param)) == 2)
         cnst |= bit;
      nbufs |= bit;
   }
   /* where those pointers go: GEPs and casts, phis and selects, calls, and local variables they are stored in */
   for (bool changed = true; changed; ) {
      changed = false;
      set_foreach(p.insts, e) {
         LLVMValueRef i = (LLVMValueRef)e->key;
         switch (L.LLVMGetInstructionOpcode(i)) {
         case OP_GEP: case OP_BITCAST: case OP_ADDRSPACECAST: case OP_FREEZE:
            changed |= air_pre_or(p.ptr, i, air_pre_mask(p.ptr, L.LLVMGetOperand(i, 0)));
            break;
         case OP_PHI:
            for (unsigned k = 0; k < L.LLVMCountIncoming(i); k++)
               changed |= air_pre_or(p.ptr, i, air_pre_mask(p.ptr, L.LLVMGetIncomingValue(i, k)));
            break;
         case OP_SELECT:
            changed |= air_pre_or(p.ptr, i, air_pre_mask(p.ptr, L.LLVMGetOperand(i, 1)) | air_pre_mask(p.ptr, L.LLVMGetOperand(i, 2)));
            break;
         case OP_STORE: {
            LLVMValueRef a = air_pre_alloca(&p, L.LLVMGetOperand(i, 1));
            if (a)
               changed |= air_pre_or(p.held, a, air_pre_mask(p.ptr, L.LLVMGetOperand(i, 0)));
            break;
         }
         case OP_LOAD: {
            LLVMValueRef a = air_pre_alloca(&p, L.LLVMGetOperand(i, 0));
            if (a)
               changed |= air_pre_or(p.ptr, i, air_pre_mask(p.held, a));
            break;
         }
         case OP_CALL: {
            LLVMValueRef callee = L.LLVMGetCalledValue(i);
            if (!callee || !L.LLVMIsAFunction(callee) || L.LLVMIsDeclaration(callee))
               break;
            for (unsigned k = 0; k < L.LLVMGetNumArgOperands(i) && k < L.LLVMCountParams(callee); k++)
               changed |= air_pre_or(p.ptr, L.LLVMGetParam(callee, k), air_pre_mask(p.ptr, L.LLVMGetOperand(i, k)));
            break;
         }
         default:
            break;
         }
      }
      /* round 18: a pointer select the fold folded to one of the entry's arguments is that argument */
      changed |= air_k18_alias_masks(t, p.ptr);
   }
   set_foreach(p.insts, e) {
      LLVMValueRef gep = (LLVMValueRef)e->key;
      if (L.LLVMGetInstructionOpcode(gep) != OP_GEP)
         continue;
      const uint32_t m = air_pre_mask(p.ptr, L.LLVMGetOperand(gep, 0));
      if (!m || (t->pre_wanted & m) == m)
         continue;
      for (int k = 1; k < L.LLVMGetNumOperands(gep); k++) {
         unsigned budget = 24;
         if (air_pre_data(&p, L.LLVMGetOperand(gep, k), &budget)) {
            t->pre_wanted |= m;
            break;
         }
      }
   }
   /* Round 12 (NVMTL_AIR_NIR_KEPT_SELF): the buffers the translator's wrapper is sure to keep (kept_roots: a root whose
    * block holds a runtime array, an access chain of it indexed with data, and its pointers reaching only access
    * chains, loads and stores), and sure to be read as 32-bit words: an unsized device buffer whose pointers reach only
    * GEPs, casts, loads and stores as the address, never one of another buffer, nothing stored through them, every load
    * of 32-bit components, and a GEP of it indexed with a value from a load through a buffer (air_pre_sure_data). A
    * phi, a select, a call, a store of the pointer itself, a pointer compared or converted: not sure. */
   uint32_t bad = 0, sure = 0, first_var = 0, elem_i8 = 0, elem_words = 0, elem_other = 0, elem_s32 = 0, elem_nots32 = 0;
   LLVMTypeRef elem[32] = { NULL };
   /* Round 18, part 2: a helper's parameter that every call passes one buffer's argument itself (the entry's, or another
    * such parameter; no cast, no GEP): the emitter passes the descriptor's pointer (a parameter is never one of its
    * unmodeled pointers: no byte cursor, air_k16_part1), and inline_all_emitted_helpers splices every helper into the
    * entry, so the helper's access chains are the buffer's own and the call no use of its pointers: the parameter reads
    * as the argument (air_pre_direct's), a call passing it to such a parameter as an address */
   struct hash_table *alias = _mesa_pointer_hash_table_create(t->mem);
   for (bool changed = true; changed; ) {
      changed = false;
      for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
         if (L.LLVMIsDeclaration(g) || g == f || !air_k18_live_fn(t, g))
            continue;
         for (unsigned q = 0; q < L.LLVMCountParams(g); q++) {
            LLVMValueRef param = L.LLVMGetParam(g, q);
            if (_mesa_hash_table_search(alias, param) || L.LLVMGetTypeKind(L.LLVMTypeOf(param)) != TY_POINTER)
               continue;
            uint32_t m = 0;
            bool ok = true, any = false;
            set_foreach(p.insts, e) {
               LLVMValueRef c = (LLVMValueRef)e->key;
               if (L.LLVMGetInstructionOpcode(c) != OP_CALL || L.LLVMGetCalledValue(c) != g)
                  continue;
               any = true;
               LLVMValueRef arg = q < L.LLVMGetNumArgOperands(c) ? L.LLVMGetOperand(c, q) : NULL;
               struct hash_entry *ae = arg ? _mesa_hash_table_search(alias, arg) : NULL;
               const uint32_t am = !arg || !L.LLVMIsAArgument(arg) ? 0 :
                                   ae ? (uint32_t)(uintptr_t)ae->data :
                                   _mesa_hash_table_search(p.params, arg) ? 0 : air_pre_mask(p.ptr, arg) & nbufs;
               if (!am || (am & (am - 1)) || (m && am != m))
                  ok = false;
               m = am;
            }
            if (ok && any && m) {
               _mesa_hash_table_insert(alias, param, (void *)(uintptr_t)m);
               changed = true;
            }
         }
      }
   }
   set_foreach(p.insts, e) {
      LLVMValueRef i = (LLVMValueRef)e->key;
      const int op = L.LLVMGetInstructionOpcode(i);
      for (int k = 0; k < L.LLVMGetNumOperands(i); k++) {
         const uint32_t m = air_pre_mask(p.ptr, L.LLVMGetOperand(i, k)) & nbufs;
         if (!m)
            continue;
         LLVMValueRef callee = op == OP_CALL ? L.LLVMGetCalledValue(i) : NULL;
         struct hash_entry *pe = callee && L.LLVMIsAFunction(callee) && !L.LLVMIsDeclaration(callee) &&
                                 (unsigned)k < L.LLVMGetNumArgOperands(i) && (unsigned)k < L.LLVMCountParams(callee) ?
                                 _mesa_hash_table_search(alias, L.LLVMGetParam(callee, (unsigned)k)) : NULL;
         const bool addr = (k == 0 && (op == OP_GEP || op == OP_BITCAST || op == OP_ADDRSPACECAST || op == OP_LOAD)) ||
                           (k == 1 && op == OP_STORE) || (pe && (uint32_t)(uintptr_t)pe->data == m);
         if (!addr || (m & (m - 1)) || op == OP_STORE ||
             (op == OP_LOAD && !air_type_words(L.LLVMTypeOf(i)) && !air_pre_byte_view_load(&p, i, nbufs)))
            bad |= m;
      }
      if (op == OP_PHI || op == OP_SELECT || op == OP_CALL || op == OP_ALLOCA)
         bad |= air_pre_mask(p.ptr, i) & nbufs;   /* a pointer made by one of them (or a callee's parameter, below) */
      if (op != OP_GEP)
         continue;
      const uint32_t m = air_pre_mask(p.ptr, L.LLVMGetOperand(i, 0)) & nbufs;
      if (!m || (m & (m - 1)))
         continue;
      /* a GEP of the argument itself (through casts): its first index walks the block's runtime array, its source
       * element type is what the translator's module types an element as (bytes: a word array) */
      const uint32_t direct = air_pre_direct(&p, L.LLVMGetOperand(i, 0), nbufs);
      if (direct) {
         LLVMValueRef first = L.LLVMGetNumOperands(i) > 1 ? L.LLVMGetOperand(i, 1) : NULL;
         if (!first || !L.LLVMIsAConstantInt(first) || L.LLVMConstIntGetZExtValue(first))
            first_var |= m;
         LLVMTypeRef et = L.LLVMGetGEPSourceElementType(i);
         const unsigned bi = (unsigned)__builtin_ctz(m);
         if (L.LLVMGetTypeKind(et) == TY_FLOAT || (L.LLVMGetTypeKind(et) == TY_INTEGER && L.LLVMGetIntTypeWidth(et) == 32))
            elem_s32 |= m;
         else
            elem_nots32 |= m;
         if (L.LLVMGetTypeKind(et) == TY_INTEGER && L.LLVMGetIntTypeWidth(et) == 8)
            elem_i8 |= m;
         else if (air_type_all_words(et, 0) && (!elem[bi] || elem[bi] == et))
            elem_words |= m, elem[bi] = et;
         else
            elem_other |= m;
         /* the access chain the translator's wrapper sees indexed with data: the runtime array's index */
         if (first && air_pre_sure_data(&p, first, 8))
            sure |= m;
      } else {
         bad |= m;   /* a GEP of a GEP: which of its indices is the runtime array's is not followed here */
      }
   }
   /* the elements the translator surely types as 32-bit words: a byte array (a word array of it) or one type of them */
   const uint32_t words = (elem_i8 ^ elem_words) & ~elem_other & ~(elem_i8 & elem_words);
   hash_table_foreach(p.params, he)
      if (!_mesa_hash_table_search(alias, he->key))
         bad |= air_pre_mask(p.ptr, (LLVMValueRef)he->key) & nbufs;
   const uint32_t bad_use = bad;   /* the uses alone, without the block's type */
   bad |= nunsure;
   t->pre_sure = sure & words & ~bad;
   /* and the ones it surely does not keep: every access a field of the first element (no runtime array is walked:
    * lightfield_frag's calibration block, indexed only inside a member array), nothing that is not sure */
   t->pre_sure_not = nbufs & ~first_var & ~bad & ~sure;
   /* round 23, piece 1: that rule is the translator's only where the block holds no runtime array (an access chain
    * of a block that holds one, raw or wrapped, keeps the root when any of its indices is data, not only the runtime
    * array's: kept_roots, data_dependent over every index). A written module of a load wider than the member its GEP
    * points at (cross_member_widening_load_roots makes the buffer raw, struct { uint[] }) was decided not kept by it
    * where the translator keeps it. So each such buffer is decided only where air_k23_no_rta types its block, the
    * translator's own rule; a kernel's (KernMeta's pointees and byte buffers, not ported) is asked. */
   {
      const uint32_t r12 = t->pre_sure_not;
      t->pre_sure_not = 0;
      u_foreach_bit(b, r12) {
         LLVMValueRef q = NULL;
         unsigned nq = 0;
         for (unsigned i = 0; i < params; i++)
            if (air_pre_mask(p.ptr, L.LLVMGetParam(f, i)) == (1u << b))
               q = L.LLVMGetParam(f, i), nq++;
         const char *why = stage == 0 ? "a kernel" : "more than one parameter of the buffer";
         LLVMTypeRef block = NULL;
         if (stage != 0 && nq == 1 && air_k23_no_rta(t, f, q, &block, &why))
            t->pre_sure_not |= 1u << b;
         if (getenv("NVMTL_AIR_NIR_DEBUG") && (t->pre_wanted >> b & 1)) {
            char *ts = ralloc_strdup(t->mem, "");
            if (block)
               air_k23_type_str(t, &ts, block, 0);
            if (block)
               fprintf(stderr, "air-nir: k23 buffer %u block %s: no runtime array (every GEP at its first element)\n", b, ts);
            else
               fprintf(stderr, "air-nir: k23 buffer %u at its first element, not typed: %s\n", b, why);
         }
      }
   }
   /* round 16: the parts of the translator's decision ported (air_k16_*) */
   unsigned part = 0;
   /* round 17, part 5: the constant buffers the translator types as a runtime array and keeps, decided with the
    * function's CFG in the class the port covers (air_k17_kept_typing) */
   const uint32_t kc = t->pre_wanted & sure & words & cnst & elem_s32 & ~elem_nots32 & ~bad_use & ~t->pre_sure;
   uint32_t kept = 0;
   t->pre_kept22 = 0;
   const uint32_t ported = air_k16_part1(&p, f, stage, k16_inputs, k16_handles, k16_ok && k16_args == params,
                                         t->pre_wanted & ~t->pre_sure & ~kc, nbufs, kc, nbufs & ~nunsure & ~layout_m0_not,
                                         &kept, &part);
   t->pre_sure_not |= ported;
   t->pre_sure |= kept;
   t->pre_kept5 = kept;
   t->pre_part1 = part == 1 ? ported : 0;
   t->pre_part2 = part == 2 ? ported : 0;
   t->pre_part3 = part == 3 ? ported : 0;
   t->pre_part4 = part == 4 ? ported : 0;
   t->pre_part5 = part == 5 ? ported : 0;
   t->pre_part6 = part == 6 ? ported : 0;
   t->pre_part7 = part == 7 ? ported : 0;
   if (getenv("NVMTL_AIR_NIR_DEBUG"))
      fprintf(stderr, "air-nir: kept buffers: asked %#x, sure %#x, surely not %#x, not sure %#x (not an unsized device "
              "buffer %#x, words %#x, first index walked %#x; port part 1 %#x, part 2 %#x, part 3 %#x, part 4 %#x, part 5 "
              "%#x, kept by part 5 %#x, part 6 %#x, part 7 %#x%s%s)\n",
              t->pre_wanted, t->pre_sure, t->pre_sure_not, bad, nunsure, words, first_var, t->pre_part1, t->pre_part2,
              t->pre_part3, t->pre_part4, t->pre_part5, t->pre_kept5, t->pre_part6, t->pre_part7,
              t->k16_why ? ", not ported: " : "",
              t->k16_why ? t->k16_why : "");
}

/* The buffers the translator may keep as storage-buffer descriptors: a buffer argument that a GEP indexes with a value
 * read from memory or a texture, whether it has an air.buffer_size or not (the translator types a GL program's sized
 * byte buffer as an array of bytes): the translator's wrapper keeps a root whose block holds a runtime array that an
 * access chain indexes with a data-dependent value, when its pointers reach only access chains, loads, stores and
 * OpArrayLength (wrapper/src/buffer_addresses.rs kept_roots). The device
 * bounds-checks a descriptor in a render pipeline (robustBufferAccess), because the data may point past the buffer's end
 * (a light list, a froxel grid), and a read there through the buffer's address is an MMU fault that takes the device
 * away. Which of these the translator keeps is its module's (as the plugin lowers it) and only the plugin has that
 * module: without NVMTL_AIR_NIR_DESCRIPTORS such a function is refused and says which buffers it indexes so
 * (descriptor_wanted), and the plugin asks again with the translator's answer. A kernel of a pipeline without buffer
 * robustness (NVMTL_AIR_NIR_UNCHECKED) reads a kept buffer at the same address either way below 4 GiB, and is not asked
 * about. */
/* air_pre_sure_data after LLVM's passes: a load through a pointer derived from a buffer argument (roots) */
static bool
air_post_sure_data(struct set *insts, struct hash_table *roots, LLVMValueRef v, unsigned depth)
{
   if (!v || !depth || !_mesa_set_search(insts, v))
      return false;
   switch (L.LLVMGetInstructionOpcode(v)) {
   case OP_LOAD: {
      LLVMValueRef base = L.LLVMGetOperand(v, 0);
      for (unsigned d = 0; d < 32 && base && _mesa_set_search(insts, base); d++) {
         const int op = L.LLVMGetInstructionOpcode(base);
         if (op != OP_GEP && op != OP_BITCAST && op != OP_ADDRSPACECAST)
            return false;
         base = L.LLVMGetOperand(base, 0);
      }
      return base && _mesa_hash_table_search(roots, base);
   }
   case OP_ZEXT: case OP_SEXT: case OP_TRUNC: case OP_ADD: case OP_SUB: case OP_MUL: case OP_SHL: case OP_LSHR:
   case OP_ASHR: case OP_AND: case OP_OR: case OP_XOR: case OP_UDIV: case OP_SDIV: case OP_UREM: case OP_SREM:
   case OP_EXTRACTELEMENT: case OP_FPTOUI: case OP_FPTOSI:
   case OP_ICMP: case OP_SELECT:   /* round 22: as air_pre_sure_data */
      for (int i = 0; i < L.LLVMGetNumOperands(v); i++)
         if (air_post_sure_data(insts, roots, L.LLVMGetOperand(v, i), depth - 1))
            return true;
      return false;
   default:
      return false;
   }
}

static uint32_t
air_descriptor_candidates(struct air_tr *t, const struct air_arg *args, unsigned n, uint32_t *post_sure)
{
   *post_sure = 0;
   if (t->stage == NVMTL_AIR_NIR_STAGE_KERNEL && (t->req->flags & NVMTL_AIR_NIR_UNCHECKED))
      return 0;
   /* what the translator's module reads with an instruction it counts as data (buffer_addresses.rs data_dependent: a
    * load from anything but an Input variable, an image read) where the AIR has an argument: a kernel's positions and
    * sizes of the grid (the dispatch's push constants are added or read), a fragment's [[color(n)]] inputs (an
    * input-attachment read) */
   t->dd_sources = _mesa_pointer_set_create(t->mem);
   for (unsigned i = 0; i < n; i++)
      if (args[i].kind && args[i].param &&
          (t->stage == NVMTL_AIR_NIR_STAGE_KERNEL ?
           (!strcmp(args[i].kind, "air.thread_position_in_grid") || !strcmp(args[i].kind, "air.threadgroup_position_in_grid") ||
            !strcmp(args[i].kind, "air.threads_per_grid") || !strcmp(args[i].kind, "air.threadgroups_per_grid")) :
           !strcmp(args[i].kind, "air.render_target")))
         _mesa_set_add(t->dd_sources, args[i].param);
   struct hash_table *roots = _mesa_pointer_hash_table_create(t->mem);
   struct set *insts = _mesa_pointer_set_create(t->mem);
   for (unsigned i = 0; i < n; i++)
      if (args[i].kind && !strcmp(args[i].kind, "air.buffer") && args[i].param && args[i].location < NVMTL_AIR_NIR_MAX_BUFFERS)
         _mesa_hash_table_insert(roots, args[i].param, (void *)(uintptr_t)(args[i].location + 1));
   if (!roots->entries)
      return t->pre_done ? t->pre_wanted : 0;
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(t->function); bb; bb = L.LLVMGetNextBasicBlock(bb))
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i))
         _mesa_set_add(insts, i);
   uint32_t mask = t->pre_done ? t->pre_wanted : 0;
   set_foreach(insts, e) {
      LLVMValueRef gep = (LLVMValueRef)e->key;
      if (L.LLVMGetInstructionOpcode(gep) != OP_GEP)
         continue;
      /* the buffer the address is in: through GEPs and casts of pointers back to the argument */
      LLVMValueRef base = L.LLVMGetOperand(gep, 0);
      for (unsigned d = 0; d < 32 && base && _mesa_set_search(insts, base); d++) {
         const int op = L.LLVMGetInstructionOpcode(base);
         if (op != OP_GEP && op != OP_BITCAST && op != OP_ADDRSPACECAST)
            break;
         base = L.LLVMGetOperand(base, 0);
      }
      struct hash_entry *root = base ? _mesa_hash_table_search(roots, base) : NULL;
      if (!root)
         continue;
      for (int k = 1; k < L.LLVMGetNumOperands(gep); k++) {
         unsigned budget = 512;
         struct set *seen = _mesa_pointer_set_create(t->mem);
         if (air_data_dependent(t, insts, seen, L.LLVMGetOperand(gep, k), &budget))
            mask |= 1u << ((unsigned)(uintptr_t)root->data - 1);
         /* round 12: an access of it that LLVM's passes keep, indexed with data the translator surely sees */
         if (air_post_sure_data(insts, roots, L.LLVMGetOperand(gep, k), 8))
            *post_sure |= 1u << ((unsigned)(uintptr_t)root->data - 1);
      }
   }
   return mask;
}


/* Round 13: a kernel's [[stage_in]] member read as the pipeline's stage-input layout says, as the translator's
 * load_stage_in_attribute (passes/resources/collapse.rs) reads it with the layout nvmtl_translate_set_kernel_stage_in
 * parsed (wrapper/src/lib.rs): the attribute of the member's location, the layout of its buffer; the element 0 (step
 * constant) or the thread's grid position x or y (the dispatch base added) over the step rate; its words at
 * element * stride / 4 + offset / 4 (32-bit words), converted from the format to the member's type. A layout the
 * translator refuses, a member with no attribute, an offset or stride not a multiple of 4, a format of floats for an
 * integer member (or the other way) are refused. */
static void
air_si_parse(struct air_tr *t)
{
   if (t->si_given || t->si_bad)
      return;
   if (!(t->req->flags & NVMTL_AIR_NIR_STAGE_IN) ||
       t->req->size < offsetof(struct nvmtl_air_nir_request, stage_in_words) + sizeof t->req->stage_in_words ||
       !t->req->stage_in_words || !t->req->stage_in_count) {
      t->si_bad = true;
      return;
   }
   const uint32_t *w = t->req->stage_in_words, n = t->req->stage_in_count;
   uint32_t at = 0;
#define SI_TAKE(k) (at + (k) <= n ? (at += (k), &w[at - (k)]) : NULL)
   const uint32_t *na = SI_TAKE(1);
   if (!na || *na > 16) { t->si_bad = true; return; }
   for (uint32_t i = 0; i < *na; i++) {
      const uint32_t *a = SI_TAKE(4);
      if (!a) { t->si_bad = true; return; }
      const uint32_t f = a[3];
      if (!(f == 9 || f == 25 || f == 27 || (f >= 28 && f <= 39))) { t->si_bad = true; return; }
      t->si_attr[i].attribute = a[0]; t->si_attr[i].buffer = a[1]; t->si_attr[i].offset = a[2]; t->si_attr[i].format = f;
   }
   t->si_na = *na;
   const uint32_t *nl = SI_TAKE(1);
   if (!nl || *nl > 31) { t->si_bad = true; return; }
   for (uint32_t i = 0; i < *nl; i++) {
      const uint32_t *l = SI_TAKE(4);
      if (!l || (l[2] != 0 && l[2] != 5 && l[2] != 6)) { t->si_bad = true; return; }
      t->si_layout[i].buffer = l[0]; t->si_layout[i].stride = l[1]; t->si_layout[i].step = l[2];
      t->si_layout[i].rate = l[3] ? l[3] : 1;
   }
   t->si_nl = *nl;
#undef SI_TAKE
   t->si_given = true;
}

static void
air_bind_kernel_stage_in(struct air_tr *t, const struct air_arg *a)
{
   nir_builder *b = &t->top;
   /* the reflection only, without a layout (newFunctionWithName: makes the function before any pipeline gives one): the
    * member reads 0 and no pipeline is made of the result, which is reflected as the translator reflects the function
    * without a layout (air_rf_stage_input) */
   const bool zero = (t->req->flags & NVMTL_AIR_NIR_REFLECT_ONLY) && !(t->req->flags & NVMTL_AIR_NIR_STAGE_IN);
   if (!zero && !(t->req->flags & NVMTL_AIR_NIR_UNCHECKED))
      unsupported(t, "a [[stage_in]] member of a kernel with buffer robustness (the translator's module keeps its buffer a "
                     "storage-buffer descriptor)");
   if (!zero)
      air_si_parse(t);
   if (!zero && !t->si_given)
      unsupported(t, "the kernel argument kind air.stage_in (the request gives no stage-input layout the translator takes)");
   LLVMTypeRef lty = L.LLVMTypeOf(a->param);
   const struct air_type ty = air_type_of(t, lty);
   const int present = air_fc_arg_present(t, a);
   if (present < 0)
      unsupported(t, "the [[stage_in]] member %s exists only under a function constant the request does not give",
                  a->arg_name ? a->arg_name : "?");
   if (air_is_aggregate(lty) || ty.is_pointer || ty.components > 4 || ty.bits != 32)
      unsupported(t, "the [[stage_in]] member %s of type %s", a->arg_name ? a->arg_name : "?", a->type_name ? a->type_name : "?");
   if (zero) {
      t->si_zero = true;
      air_set(t, a->param, nir_imm_zero(b, ty.components, ty.bits), AIR_VALUE, 0);
      return;
   }
   if (!present) {
      air_set(t, a->param, nir_imm_zero(b, ty.components, ty.bits), AIR_VALUE, 0);
      return;
   }
   int ai = -1, li = -1;
   for (unsigned i = 0; i < t->si_na && ai < 0; i++)
      if (t->si_attr[i].attribute == a->location)
         ai = (int)i;
   for (unsigned i = 0; ai >= 0 && i < t->si_nl && li < 0; i++)
      if (t->si_layout[i].buffer == t->si_attr[ai].buffer)
         li = (int)i;
   if (ai < 0 || li < 0)
      unsupported(t, "the [[stage_in]] member at attribute %llu has no attribute and layout in the stage-input layout",
                  (unsigned long long)a->location);
   const uint32_t off = t->si_attr[ai].offset, stride = t->si_layout[li].stride, fmt = t->si_attr[ai].format;
   if (off % 4 || stride % 4 || !stride)
      unsupported(t, "kernel stage_in attribute %llu at offset %u with stride %u: only 4-byte aligned layouts are supported",
                  (unsigned long long)a->location, off, stride);
   if (t->si_attr[ai].buffer >= NVMTL_AIR_NIR_MAX_BUFFERS)
      unsupported(t, "kernel stage_in attribute %llu reads buffer %u", (unsigned long long)a->location, t->si_attr[ai].buffer);
   const bool int_class = fmt >= 32 && fmt <= 39, signed_fmt = fmt >= 32 && fmt <= 35;
   if (int_class == ty.is_float)
      unsupported(t, "kernel stage_in attribute %llu is format %u but the shader takes %s", (unsigned long long)a->location, fmt,
                  ty.is_float ? "floats" : "integers");
   nir_def *element;
   if (t->si_layout[li].step == 0) {
      element = nir_imm_int(b, 0);
   } else {
      nir_def *gid = air_builtin(t, "air.thread_position_in_grid");
      element = nir_channel(b, gid, t->si_layout[li].step == 6 ? 1 : 0);
      if (t->si_layout[li].rate > 1)
         element = nir_udiv_imm(b, element, t->si_layout[li].rate);
   }
   nir_def *first = nir_iadd_imm(b, nir_imul_imm(b, element, stride / 4), off / 4);
   const unsigned words = fmt == 9 || fmt == 25 || fmt == 28 || fmt == 32 || fmt == 36 ? 1 :
                          fmt == 27 || fmt == 29 || fmt == 33 || fmt == 37 ? 2 :
                          fmt == 30 || fmt == 34 || fmt == 38 ? 3 : 4;
   nir_def *base = air_table_entry(t, t->si_attr[ai].buffer);
   nir_def *c[8];
   unsigned nc = 0;
   for (unsigned k = 0; k < words; k++) {
      nir_def *index = k ? nir_iadd_imm(b, first, k) : first;
      nir_def *addr = nir_iadd(b, base, nir_u2u64(b, nir_imul_imm(b, index, 4)));
      nir_def *word = nir_load_global(b, 1, 32, addr, .align_mul = 4);
      if (fmt == 25 || fmt == 27) {
         nir_def *pair = nir_unpack_half_2x16(b, word);
         c[nc++] = nir_channel(b, pair, 0);
         c[nc++] = nir_channel(b, pair, 1);
      } else if (fmt == 9) {
         nir_def *quad = nir_unpack_unorm_4x8(b, word);
         for (unsigned q = 0; q < 4; q++)
            c[nc++] = nir_channel(b, quad, q);
      } else {
         c[nc++] = word;   /* a float's or an integer's bits (signed_fmt: the same 32 bits) */
      }
   }
   (void)signed_fmt;
   while (nc < ty.components) {
      c[nc] = ty.is_float ? nir_imm_float(b, nc == 3 ? 1.0f : 0.0f) : nir_imm_int(b, nc == 3 ? 1 : 0);
      nc++;
   }
   nir_def *v = ty.components == 1 ? c[0] : nir_vec(b, c, ty.components);
   air_set(t, a->param, v, AIR_VALUE, 0);
}

/* Buffers read their address from the table, builtins from the system values; threadgroup arguments take the
 * first bytes of threadgroup memory, in index order, at the lengths the request gives, and the kernel's static
 * threadgroup variables follow them as the instructions meet them. */
static void
air_bind_arguments(struct air_tr *t, LLVMValueRef args_node)
{
   LLVMValueRef *nodes;
   unsigned n = args_node && L.LLVMIsAMDNode(args_node) ? air_md_operands(args_node, &nodes, t->mem) : 0;
   unsigned params = L.LLVMCountParams(t->function);
   struct air_arg *args = rzalloc_array(t->mem, struct air_arg, n + 1);
   uint32_t tg_offsets[NVMTL_AIR_NIR_MAX_BUFFERS] = { 0 };
   uint32_t tg_len[NVMTL_AIR_NIR_MAX_BUFFERS] = { 0 };
   bool tg_used[NVMTL_AIR_NIR_MAX_BUFFERS] = { false };

   if (t->tess)
      air_tess_scan(t, nodes, n, params);
   for (unsigned i = 0; i < n; i++)
      args[i] = air_read_arg(t, nodes[i], i, params);
   /* Round 12 (NVMTL_AIR_NIR_KEPT_SELF): the buffers the translator would keep as descriptors, decided here when its
    * rule is sure to give the same answer (air_dd_before_passes' pre_sure, and an access LLVM's passes keep): every
    * buffer this would ask about is kept, as 32-bit words its module only reads (descriptor_elem_bits 32, no guarded
    * store), and the function is translated as with NVMTL_AIR_NIR_DESCRIPTORS and those buffers. Otherwise it is
    * refused with descriptor_wanted below, and the plugin asks the translator's module as before. */
   uint32_t post_sure = 0;
   const uint32_t want = air_descriptor_candidates(t, args, n, &post_sure);
   /* round 22: a buffer part 1 decides kept (air_k22_kept) needs no post-pass access of its own: its decision reads the
    * translator's module through the AIR the translator reads */
   const uint32_t keep = want & t->pre_sure & (post_sure | t->pre_kept22);
   if (want && !t->desc_given && (t->req->flags & NVMTL_AIR_NIR_KEPT_SELF) && !(want & ~keep & ~t->pre_sure_not)) {
      bool argbuf = false;
      for (unsigned i = 0; i < n; i++)
         argbuf |= args[i].kind && !strcmp(args[i].kind, "air.indirect_buffer") && args[i].location < 32 &&
                   (want >> args[i].location & 1);
      if (!argbuf) {
         t->desc_given = t->desc_forms = t->kept_self = true;
         t->desc_buffers = keep;
         memset(t->desc_bits, 0, sizeof t->desc_bits);
         u_foreach_bit(b, keep)
            t->desc_bits[b] = 32;
         t->desc_guarded = 0;
      }
   }
   for (unsigned i = 0; i < n; i++) {
      struct air_arg *a = &args[i];
      if (a->location_unknown && air_fc_arg_present(t, a) != 0)
         unsupported(t, "argument %u's index is %s, which depends on a function constant %s", i, a->location_unknown,
                     air_has_fc_values(t) ? "the request does not give" : "(the request has no function-constant values)");
      /* a raster order group on a [[color(n)]] input, a texture or a buffer: the translator binds the argument as one
       * without it (no fragment shader interlock: the group is read only of a fragment imageblock's members, which are
       * refused here), and so does this */
      if (a->raster_order_group && strcmp(a->kind, "air.render_target") && strcmp(a->kind, "air.texture") &&
          strcmp(a->kind, "air.buffer"))
         unsupported(t, "argument %u (%s) is in a raster order group", i, a->kind);
      if (t->stage != NVMTL_AIR_NIR_STAGE_KERNEL && air_bind_stage_input(t, a, i))
         continue;
      /* an argument buffer (version 7): a buffer whose fields the shader reads, handles among them */
      const bool argbuf = !strcmp(a->kind, "air.indirect_buffer") && (t->req->flags & NVMTL_AIR_NIR_ARGBUF);
      if (!strcmp(a->kind, "air.buffer") || argbuf) {
         if (!air_fc_arg_present(t, a)) {
            /* a function constant leaves it out: nothing is bound at its slot, and what read it was folded away */
            air_set(t, a->param, nir_imm_int64(&t->top, 0), AIR_GLOBAL, 16);
            continue;
         }
         if (a->location >= NVMTL_AIR_NIR_MAX_BUFFERS)
            unsupported(t, "buffer argument %u has no buffer index below %u", i, NVMTL_AIR_NIR_MAX_BUFFERS);
         if (a->space != 1 && a->space != 2)
            unsupported(t, "buffer argument %u in address space %llu", i, (unsigned long long)a->space);
         if (L.LLVMGetTypeKind(L.LLVMTypeOf(a->param)) != TY_POINTER)
            unsupported(t, "buffer argument %u is not a pointer", i);
         if (t->desc_given && (t->desc_buffers >> a->location & 1)) {
            /* a buffer the translator's module keeps a storage-buffer descriptor: read through it, at binding n; an
             * argument buffer so kept (round 10) is read the same way, its handles and pointers from it (64-bit ones
             * as the module reads them, air_ssbo_load), its fields at known offsets where they are */
            struct air_val *v = air_set(t, a->param, nir_imm_int(&t->top, 0), AIR_SSBO,
                                        a->align ? MIN2((uint32_t)a->align, 16) : 4);
            v->off64 = nir_imm_int64(&t->top, 0);
            v->ab_param = (uint16_t)(a->index + 1);
            v->desc = (uint8_t)(a->location + 1);
            v->desc_ro = a->space == 2 || (a->access && !strcmp(a->access, "air.read"));
            t->desc_mask |= 1u << a->location;
            if (v->desc_ro)
               t->desc_ro_mask |= 1u << a->location;
            continue;
         }
         struct air_val *v = air_set(t, a->param, air_table_entry(t, (unsigned)a->location), AIR_GLOBAL,
                                     a->align ? MIN2((uint32_t)a->align, 16) : 4);
         v->ab_param = (uint16_t)(a->index + 1);   /* its fields at known offsets: where embedded bindings are */
      } else if (!strcmp(a->kind, "air.texture")) {
         char *elem = NULL;
         unsigned count = 0;
         if ((t->req->flags & NVMTL_AIR_NIR_TEXTURE_ARRAYS) && air_texarray_type(t, a->type_name, &elem, &count)) {
            struct air_val *v = air_set(t, a->param, nir_imm_int(&t->top, 0), AIR_TEXARRAY, 8);
            v->res = air_bind_texarray(t, a, i, elem, count);
            continue;
         }
         struct air_val *v = air_set(t, a->param, NULL, AIR_TEXTURE, 1);
         v->res = air_bind_texture(t, a, i);
         air_texture_mark_arg(v->res);
      } else if (!strcmp(a->kind, "air.sampler")) {
         struct air_val *v = air_set(t, a->param, NULL, AIR_SAMPLER, 1);
         v->res = air_bind_sampler(t, a, i);
      } else if (!strcmp(a->kind, "air.imageblock")) {
         /* an imageblock (round 10, kept refused): an implicit one is a tile function's view of the colour attachments;
          * the function itself is never a pipeline: the plugin runs the translator's rewrite of its AIR for a tile size
          * (NVMTL_TILE_SHADING=1, tile_imageblock.rs: the attachments read_write textures at 120 + A), a compute kernel
          * that takes this road as any other (round 11); an explicit one (imageblock_data, write_imageblock_slice_to_texture)
          * the translator stages in a workgroup array whose width, capacity and cell scale its IR analysis infers
          * (native/ir: the cross-coordinate cells, the APV extent, threads_per_threadgroup, the lane scales) and copies
          * through its slice writer, none of which this frontend has */
         LLVMValueRef *ops;
         const unsigned c = air_md_operands(a->node, &ops, t->mem);
         const char *layout = c > 2 ? air_md_string(ops[2]) : NULL;
         /* round 19: a tile function as newFunctionWithName: makes it (NVMTL_AIR_NIR_REFLECT_ONLY): its reflection is the
          * translator's of the function as written, which binds nothing for the imageblock (its attachments are the tile
          * pipeline's); the imageblock reads 0 and its writes go nowhere, and no pipeline is made of the result
          * (NVMTL_AIR_NIR_RES_NO_PIPELINE). The tile pipeline's kernel is the tile rewrite of its text (plugin
          * nvmtl_tile_rewrite.h), which the road takes as any kernel */
         if (layout && !strcmp(layout, "implicit") && t->stage == NVMTL_AIR_NIR_STAGE_KERNEL &&
             (t->req->flags & NVMTL_AIR_NIR_REFLECT_ONLY)) {
            t->ib_zero = true;
            air_set(t, a->param, nir_imm_int64(&t->top, 0), AIR_VALUE, 0);   /* the imageblock's handle: read by nothing */
            continue;
         }
         /* round 20: an explicit one, as the translator stages it (air_ib_before_passes); its handle is read by nothing
          * (air.imageblock_data and the slice writes take the cells) */
         if (t->stage == NVMTL_AIR_NIR_STAGE_KERNEL && t->ib && t->ib->explicit_ib && !(layout && !strcmp(layout, "implicit"))) {
            if (t->ib->why)
               unsupported(t, "%s", t->ib->why);
            air_set(t, a->param, nir_imm_int64(&t->top, 0), AIR_VALUE, 0);
            continue;
         }
         unsupported(t, "an %s imageblock (%s)", layout && !strcmp(layout, "implicit") ? "implicit" : "explicit",
                     layout && !strcmp(layout, "implicit") ? "a tile function: the plugin runs the translator's rewrite of it, which takes the road" :
                     "the translator's cell staging and slice writer are not ported");
      } else if (!strcmp(a->kind, "air.stage_in") && t->stage == NVMTL_AIR_NIR_STAGE_KERNEL) {
         air_bind_kernel_stage_in(t, a);   /* round 13 */
      } else if (!strcmp(a->kind, "air.threadgroup")) {
         if (t->stage != NVMTL_AIR_NIR_STAGE_KERNEL)
            unsupported(t, "a threadgroup argument of a vertex or fragment function");
         if (a->location >= NVMTL_AIR_NIR_MAX_BUFFERS)
            unsupported(t, "threadgroup argument %u has no index below %u", i, NVMTL_AIR_NIR_MAX_BUFFERS);
         uint32_t len = t->req->threadgroup_lengths[a->location];
         /* without a length, the translator's default (stage_input workgroup_array_elements): 512 elements of the
          * argument's type, as many as fit in 32 KB, at least one */
         if (!len && (t->req->flags & NVMTL_AIR_NIR_TG_DEFAULT) && a->size && a->size <= 32768)
            len = (uint32_t)(MAX2(MIN2(512ull, 32768ull / a->size), 1ull) * a->size);
         if (!len)
            unsupported(t, "threadgroup argument %llu has no length in the request",
                        (unsigned long long)a->location);
         tg_len[a->location] = len;
         tg_used[a->location] = true;
      } else {
         /* a vertex or fragment function reads only the SIMD-group and quad-group lane builtins among the kernel's
          * (Metal allows no more; the translator's stage_execution_group_role takes the lane and the width there) */
         if (t->stage != NVMTL_AIR_NIR_STAGE_KERNEL && strcmp(a->kind, "air.thread_index_in_simdgroup") &&
             strcmp(a->kind, "air.threads_per_simdgroup") && strcmp(a->kind, "air.thread_execution_width") &&
             strcmp(a->kind, "air.thread_index_in_quadgroup") && strcmp(a->kind, "air.threads_per_quadgroup"))
            unsupported(t, "the %s argument kind %s", t->stage == NVMTL_AIR_NIR_STAGE_VERTEX ? "vertex" : "fragment", a->kind);
         nir_def *v = air_builtin(t, a->kind);
         if (!v)
            unsupported(t, "the kernel argument kind %s", a->kind);
         struct air_type ty = air_type_of(t, L.LLVMTypeOf(a->param));
         if (ty.is_float || ty.is_pointer || ty.bits < 16)
            unsupported(t, "%s as a %s", a->kind, ty.is_float ? "float" : "pointer or narrow integer");
         if (ty.components < v->num_components)
            v = nir_trim_vector(&t->top, v, ty.components);
         else if (ty.components > v->num_components)
            unsupported(t, "%s with %u components", a->kind, ty.components);
         air_set(t, a->param, air_resize(&t->top, v, ty.bits, false), AIR_VALUE, 0);
      }
   }

   if (t->tess)
      air_tess_finish(t);
   uint32_t at = 0;
   for (unsigned i = 0; i < NVMTL_AIR_NIR_MAX_BUFFERS; i++) {
      if (!tg_used[i])
         continue;
      at = ALIGN_POT(at, 16);
      tg_offsets[i] = at;
      at += tg_len[i];
   }
   t->shared_size = at;
   for (unsigned i = 0; i < n; i++) {
      if (!strcmp(args[i].kind, "air.threadgroup"))
         air_set(t, args[i].param, nir_imm_int(&t->top, tg_offsets[args[i].location]), AIR_SHARED, 16);
   }

   for (unsigned p = 0; p < params; p++) {
      if (!_mesa_hash_table_search(t->values, L.LLVMGetParam(t->function, p)))
         unsupported(t, "parameter %u of the function has no description in its metadata", p);
   }
   air_assign_static_samplers(t);
   if (want && !t->desc_given && (t->req->flags & NVMTL_AIR_NIR_REFLECT_ONLY)) {
      /* round 14: for its reflection only, which does not depend on the buffers kept as descriptors (the translator
       * reflects the module before its wrapper's lowering decides them): they are read through the table here, the
       * result says which it would ask about, and no pipeline may be made of it */
      t->reflect_kept = true;
      t->desc_wanted = want;
   } else if (want && !t->desc_given) {
      t->desc_wanted = want;
      unsupported(t, "buffer(s) %#x of the %s function are indexed with a value read from memory or a texture: the "
                  "SPIR-V road may keep them bounds-checked storage-buffer descriptors, and the request does not say "
                  "which it keeps (NVMTL_AIR_NIR_DESCRIPTORS)", want,
                  t->stage == NVMTL_AIR_NIR_STAGE_VERTEX ? "vertex" : t->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT ?
                  "fragment" : "kernel");
   }
   if (t->stage != NVMTL_AIR_NIR_STAGE_KERNEL)
      air_bind_outputs(t);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Arithmetic                                                                                                         */

static nir_def *
air_to_bits(nir_builder *b, nir_def *v, unsigned bits)
{
   return v->bit_size == bits ? v : nir_u2uN(b, v, bits);
}

static nir_def *
air_binop(struct air_tr *t, int op, nir_def *x, nir_def *y)
{
   nir_builder *b = &t->b;
   bool boolean = x->bit_size == 1;
   switch (op) {
   case OP_ADD: return nir_iadd(b, x, y);
   case OP_SUB: return nir_isub(b, x, y);
   case OP_MUL: return nir_imul(b, x, y);
   case OP_UDIV: return nir_udiv(b, x, y);
   case OP_SDIV: return nir_idiv(b, x, y);
   case OP_UREM: return nir_umod(b, x, y);
   case OP_SREM: return nir_irem(b, x, y);
   case OP_SHL: return nir_ishl(b, x, air_to_bits(b, y, 32));
   case OP_LSHR: return nir_ushr(b, x, air_to_bits(b, y, 32));
   case OP_ASHR: return nir_ishr(b, x, air_to_bits(b, y, 32));
   case OP_AND: return boolean ? nir_iand(b, x, y) : nir_iand(b, x, y);
   case OP_OR: return nir_ior(b, x, y);
   case OP_XOR: return nir_ixor(b, x, y);
   case OP_FADD: return nir_fadd(b, x, y);
   case OP_FSUB: return nir_fsub(b, x, y);
   case OP_FMUL: return nir_fmul(b, x, y);
   case OP_FDIV: return nir_fdiv(b, x, y);
   case OP_FREM: return nir_frem(b, x, y);
   default: unsupported(t, "LLVM binary opcode %d", op);
   }
}

static nir_def *
air_icmp(struct air_tr *t, int pred, nir_def *x, nir_def *y)
{
   nir_builder *b = &t->b;
   switch (pred) {
   case ICMP_EQ: return nir_ieq(b, x, y);
   case ICMP_NE: return nir_ine(b, x, y);
   case ICMP_UGT: return nir_ult(b, y, x);
   case ICMP_UGE: return nir_uge(b, x, y);
   case ICMP_ULT: return nir_ult(b, x, y);
   case ICMP_ULE: return nir_uge(b, y, x);
   case ICMP_SGT: return nir_ilt(b, y, x);
   case ICMP_SGE: return nir_ige(b, x, y);
   case ICMP_SLT: return nir_ilt(b, x, y);
   case ICMP_SLE: return nir_ige(b, y, x);
   default: unsupported(t, "integer comparison %d", pred);
   }
}

static nir_def *
air_fcmp(struct air_tr *t, int pred, nir_def *x, nir_def *y)
{
   nir_builder *b = &t->b;
   switch (pred) {
   case FCMP_FALSE: return nir_imm_boolN_t(b, false, 1);
   case FCMP_TRUE: return nir_imm_boolN_t(b, true, 1);
   case FCMP_OEQ: return nir_feq(b, x, y);
   case FCMP_OGT: return nir_flt(b, y, x);
   case FCMP_OGE: return nir_fge(b, x, y);
   case FCMP_OLT: return nir_flt(b, x, y);
   case FCMP_OLE: return nir_fge(b, y, x);
   case FCMP_ONE: return nir_fneo(b, x, y);
   case FCMP_ORD: return nir_ford(b, x, y);
   case FCMP_UNO: return nir_funord(b, x, y);
   case FCMP_UEQ: return nir_fequ(b, x, y);
   case FCMP_UGT: return nir_fltu(b, y, x);
   case FCMP_UGE: return nir_fgeu(b, x, y);
   case FCMP_ULT: return nir_fltu(b, x, y);
   case FCMP_ULE: return nir_fgeu(b, y, x);
   case FCMP_UNE: return nir_fneu(b, x, y);
   default: unsupported(t, "float comparison %d", pred);
   }
}


/* min and max as the translator makes them (passes/air_calls/bfloat_glsl.rs nan_aware_if_precise): air.fmin, air.min,
 * air.clamp ... and llvm.minnum/maxnum are GLSL's NMin/NMax/NClamp, NaN-aware (the operand that is a number), and
 * spirv_to_nir keeps NaN and infinities for them; the fast_ ones are FMin/FMax/FClamp, which keep infinities only. The
 * builder's fast math would otherwise let NIR take either operand for a number. */
static nir_def *
air_fminmax(nir_builder *b, bool fast, bool max, nir_def *x, nir_def *y)
{
   const uint32_t save = b->fp_math_ctrl;
   b->fp_math_ctrl |= nir_fp_preserve_inf | (fast ? 0 : nir_fp_preserve_nan);
   nir_def *r = max ? nir_fmax(b, x, y) : nir_fmin(b, x, y);
   b->fp_math_ctrl = save;
   return r;
}

/* Metal's round, half away from zero, as the translator makes it (float_imageblock.rs lower_metal_round): the
 * truncation plus one toward the sign when the remainder reaches a half; a half is rounded in float. sign(x) *
 * floor(|x| + 0.5) rounded 0.49999997 to 1 and 2^23 + 1 to 2^23 + 2, as the sum rounds. */
static nir_def *
air_metal_round(nir_builder *b, nir_def *x)
{
   nir_def *w = x->bit_size == 32 ? x : nir_f2f32(b, x);
   nir_def *tr = nir_ftrunc(b, w), *rem = nir_fsub(b, w, tr);
   nir_def *adj = nir_bcsel(b, nir_fge_imm(b, rem, 0.5), nir_imm_float(b, 1.0),
                            nir_bcsel(b, nir_fle_imm(b, rem, -0.5), nir_imm_float(b, -1.0), nir_imm_float(b, 0.0)));
   nir_def *r = nir_fadd(b, tr, adj);
   return x->bit_size == 32 ? r : nir_f2fN(b, r, x->bit_size);
}

/* Metal's pow (air.pow and air.fast_pow; not powr, which is for bases of at least 0) as the translator makes it
 * (rawbyte_unary.rs lower_metal_pow), in float: |x|^y, negated for a negative base (or -0) and an odd integer exponent;
 * 1 for a base of +-1 and an exponent that is not finite; NaN for a finite negative base and an exponent that is not an
 * integer; 1 for an exponent of 0. NIR's fpow alone is exp2(y * log2(x)), NaN for every negative base. */
static nir_def *
air_metal_pow(nir_builder *b, nir_def *x0, nir_def *y0)
{
   nir_def *x = x0->bit_size == 32 ? x0 : nir_f2f32(b, x0), *y = y0->bit_size == 32 ? y0 : nir_f2f32(b, y0);
   nir_def *ax = nir_fabs(b, x), *m = nir_fpow(b, ax, y);
   nir_def *integral = nir_feq(b, y, nir_ftrunc(b, y));
   nir_def *odd = nir_iand(b, integral, nir_fneu(b, nir_fmul_imm(b, nir_ftrunc(b, nir_fmul_imm(b, y, 0.5)), 2.0), y));
   nir_def *neg = nir_flt_imm(b, x, 0.0);
   nir_def *neg_zero = nir_iand(b, nir_feq_imm(b, ax, 0.0), nir_ilt_imm(b, x, 0));
   nir_def *r = nir_bcsel(b, nir_iand(b, nir_ior(b, neg, neg_zero), odd), nir_fneg(b, m), m);
   nir_def *inf = nir_imm_float(b, INFINITY);
   r = nir_bcsel(b, nir_iand(b, nir_feq_imm(b, ax, 1.0), nir_inot(b, nir_flt(b, nir_fabs(b, y), inf))), nir_imm_float(b, 1.0), r);
   r = nir_bcsel(b, nir_iand(b, nir_iand(b, neg, nir_fneu(b, ax, inf)), nir_inot(b, integral)), nir_imm_float(b, NAN), r);
   r = nir_bcsel(b, nir_feq_imm(b, y, 0.0), nir_imm_float(b, 1.0), r);
   return x0->bit_size == 32 ? r : nir_f2fN(b, r, x0->bit_size);
}

/* A float narrowed to a half, exact as the translator marks it (finalize.rs exact_narrowing_float_conversions,
 * NoContraction): NIR does not fold it into the arithmetic around it */
static nir_def *
air_f2f16(nir_builder *b, nir_def *x)
{
   const uint32_t save = b->fp_math_ctrl;
   b->fp_math_ctrl |= nir_fp_exact;
   nir_def *r = nir_f2f16_rtne(b, x);
   b->fp_math_ctrl = save;
   return r;
}

/* x != x, kept as a NaN test: the builder makes fast-math instructions (nir_fp_fast_math), and with NaN not preserved
 * NIR may take x for a number and the test for false (nir_search_helpers.h is_a_number), as spirv_to_nir keeps
 * OpIsNan with nir_fp_preserve_nan */
static nir_def *
air_fisnan(nir_builder *b, nir_def *x)
{
   const uint32_t save = b->fp_math_ctrl;
   b->fp_math_ctrl |= nir_fp_preserve_nan | nir_fp_preserve_inf;
   nir_def *r = nir_fneu(b, x, x);
   b->fp_math_ctrl = save;
   return r;
}

/* A float converted to an integer as Metal converts it and as the translator does (passes/finalize.rs
 * metal_nan_to_zero_conversions): a NaN gives 0. NAK's F2I gives the type's minimum (0x80000000) for a NaN, and as a
 * buffer index that is an address 2 GiB below the buffer: CoreAnimation's buffer_image_blit_frag_lpf reads one byte at
 * int(x + offset + y * bpr) and faulted the GPU (Xid 31) in Terminal on the first NaN. A value out of range clamps to
 * the type's limit as F2I clamps it, as on the SPIR-V road. */
static nir_def *
air_f2int(nir_builder *b, nir_def *x, unsigned bits, bool is_signed)
{
   nir_def *r = is_signed ? nir_f2iN(b, x, bits) : nir_f2uN(b, x, bits);
   return nir_bcsel(b, air_fisnan(b, x), nir_imm_zero(b, r->num_components, bits), r);
}

static nir_def *
air_cast(struct air_tr *t, int op, nir_def *x, const struct air_type *to)
{
   nir_builder *b = &t->b;
   unsigned bits = to->bits;
   switch (op) {
   case OP_TRUNC:
      if (bits == 1)
         return nir_ine_imm(b, nir_iand_imm(b, x, 1), 0);
      return nir_u2uN(b, x, bits);
   case OP_ZEXT:
      return x->bit_size == 1 ? nir_b2iN(b, x, bits) : nir_u2uN(b, x, bits);
   case OP_SEXT:
      return x->bit_size == 1 ? nir_ineg(b, nir_b2iN(b, x, bits)) : nir_i2iN(b, x, bits);
   case OP_FPTOUI: return air_f2int(b, x, bits, false);
   case OP_FPTOSI: return air_f2int(b, x, bits, true);
   case OP_UITOFP: return x->bit_size == 1 ? nir_b2fN(b, x, bits) : nir_u2fN(b, x, bits);
   case OP_SITOFP: return x->bit_size == 1 ? nir_fneg(b, nir_b2fN(b, x, bits)) : nir_i2fN(b, x, bits);
   case OP_FPTRUNC: return bits == 16 ? air_f2f16(b, x) : nir_f2fN(b, x, bits);
   case OP_FPEXT: return nir_f2fN(b, x, bits);
   default: unsupported(t, "LLVM cast opcode %d", op);
   }
}

static nir_def *
air_bitcast(struct air_tr *t, nir_def *x, const struct air_type *to)
{
   nir_builder *b = &t->b;
   if (x->bit_size == to->bits && x->num_components == to->components)
      return x;
   if (x->bit_size == 1 || to->bits == 1)
      unsupported(t, "a bitcast of bools");
   if (to->width != to->bits || x->bit_size * x->num_components != to->bits * to->components)
      unsupported(t, "a bitcast between types of different sizes here (i%u)", to->width);
   return nir_bitcast_vector(b, x, to->bits);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Calls: AIR's builtins and LLVM's intrinsics                                                                        */

static bool
air_starts(const char *s, const char *prefix)
{
   return !strncmp(s, prefix, strlen(prefix));
}

/* Transcendental functions of half operands run in single precision. */
static nir_def *
air_f32_unary(nir_builder *b, nir_op op, nir_def *x)
{
   if (x->bit_size == 32)
      return nir_build_alu1(b, op, x);
   return nir_f2fN(b, nir_build_alu1(b, op, nir_f2f32(b, x)), x->bit_size);
}

static nir_def *
air_widen(nir_builder *b, nir_def *x)
{
   return x->bit_size == 32 ? x : nir_f2f32(b, x);
}

static nir_def *
air_narrow(nir_builder *b, nir_def *x, unsigned bits)
{
   return bits == 32 ? x : nir_f2fN(b, x, bits);
}

static nir_def *
air_float_function(struct air_tr *t, const char *fn, nir_def **s, unsigned n, const struct air_type *rt)
{
   nir_builder *b = &t->b;
   nir_def *x = n > 0 ? s[0] : NULL;
#define IS(name) (!strcmp(fn, name))
#define NEED(k) do { if (n != (k)) unsupported(t, "air.%s with %u operands", fn, n); } while (0)
   if (IS("dfdx") || IS("dfdy") || IS("fwidth")) {
      NEED(1);
      if (t->stage != NVMTL_AIR_NIR_STAGE_FRAGMENT)
         unsupported(t, "air.%s outside a fragment function", fn);
      nir_def *w = air_widen(b, x);
      nir_def *r = IS("dfdx") ? nir_ddx(b, w) : IS("dfdy") ? nir_ddy(b, w)
                              : nir_fadd(b, nir_fabs(b, nir_ddx(b, w)), nir_fabs(b, nir_ddy(b, w)));
      return air_narrow(b, r, x->bit_size);
   }
   if (IS("fabs") || IS("abs")) { NEED(1); return nir_fabs(b, x); }
   if (IS("saturate")) { NEED(1); return nir_fsat(b, x); }
   if (IS("floor")) { NEED(1); return nir_ffloor(b, x); }
   if (IS("ceil")) { NEED(1); return nir_fceil(b, x); }
   if (IS("trunc")) { NEED(1); return nir_ftrunc(b, x); }
   if (IS("rint")) { NEED(1); return nir_fround_even(b, x); }
   if (IS("round")) { NEED(1); return air_metal_round(b, x); }
   if (IS("fract")) { NEED(1); return nir_ffract(b, x); }
   if (IS("sign")) { NEED(1); return nir_fsign(b, x); }
   if (IS("sqrt")) { NEED(1); return air_f32_unary(b, nir_op_fsqrt, x); }
   if (IS("rsqrt")) { NEED(1); return air_f32_unary(b, nir_op_frsq, x); }
   if (IS("exp2")) { NEED(1); return air_f32_unary(b, nir_op_fexp2, x); }
   if (IS("log2")) { NEED(1); return air_f32_unary(b, nir_op_flog2, x); }
   if (IS("sin")) { NEED(1); return air_f32_unary(b, nir_op_fsin, x); }
   if (IS("cos")) { NEED(1); return air_f32_unary(b, nir_op_fcos, x); }
   if (IS("exp") || IS("exp10") || IS("log") || IS("log10") || IS("tan") || IS("sinpi") || IS("cospi") ||
       IS("tanpi") || IS("sinh") || IS("cosh") || IS("tanh") || IS("asin") || IS("acos") || IS("atan")) {
      NEED(1);
      nir_def *w = air_widen(b, x), *r;
      if (IS("exp")) r = nir_fexp2(b, nir_fmul_imm(b, w, M_LOG2E));
      else if (IS("exp10")) r = nir_fexp2(b, nir_fmul_imm(b, w, 3.32192809488736234787));
      else if (IS("log")) r = nir_fmul_imm(b, nir_flog2(b, w), M_LN2);
      else if (IS("log10")) r = nir_fmul_imm(b, nir_flog2(b, w), 0.30102999566398119521);
      else if (IS("tan")) r = nir_fdiv(b, nir_fsin(b, w), nir_fcos(b, w));
      else if (IS("sinpi")) r = nir_fsin(b, nir_fmul_imm(b, w, M_PI));
      else if (IS("cospi")) r = nir_fcos(b, nir_fmul_imm(b, w, M_PI));
      else if (IS("tanpi")) { nir_def *a = nir_fmul_imm(b, w, M_PI); r = nir_fdiv(b, nir_fsin(b, a), nir_fcos(b, a)); }
      else if (IS("sinh") || IS("cosh") || IS("tanh")) {
         nir_def *ep = nir_fexp2(b, nir_fmul_imm(b, w, M_LOG2E));
         nir_def *en = nir_fexp2(b, nir_fmul_imm(b, w, -M_LOG2E));
         nir_def *sh = nir_fmul_imm(b, nir_fsub(b, ep, en), 0.5), *ch = nir_fmul_imm(b, nir_fadd(b, ep, en), 0.5);
         if (IS("tanh")) {
            /* exp overflows past |x| ~ 88: tanh is +-1 there */
            r = nir_bcsel(b, nir_flt_imm(b, nir_fabs(b, w), 20.0), nir_fdiv(b, sh, ch), nir_fsign(b, w));
         } else {
            r = IS("sinh") ? sh : ch;
         }
      }
      else if (IS("atan")) r = nir_atan(b, w);
      else {
         /* the translator's lower_metal_asin_acos: its GLSL FMax keeps infinities (vtn_glsl450) */
         nir_def *rest = nir_fsub(b, nir_imm_float(b, 1.0), nir_fmul(b, w, w));
         const uint32_t save = b->fp_math_ctrl;
         b->fp_math_ctrl |= nir_fp_preserve_inf;
         nir_def *m = nir_fmax(b, rest, nir_imm_float(b, 0.0));
         b->fp_math_ctrl = save;
         nir_def *c = nir_fsqrt(b, m);
         r = IS("asin") ? nir_atan2(b, w, c) : nir_atan2(b, c, w);
      }
      return air_narrow(b, r, x->bit_size);
   }
   if (IS("pow")) { NEED(2); return air_metal_pow(b, s[0], s[1]); }
   if (IS("powr")) { NEED(2); return air_narrow(b, nir_fpow(b, air_widen(b, s[0]), air_widen(b, s[1])), x->bit_size); }
   if (IS("atan2")) { NEED(2); return air_narrow(b, nir_atan2(b, air_widen(b, s[0]), air_widen(b, s[1])), x->bit_size); }
   if (IS("fmax") || IS("max")) { NEED(2); return air_fminmax(b, t->math_fast, true, s[0], s[1]); }
   if (IS("fmin") || IS("min")) { NEED(2); return air_fminmax(b, t->math_fast, false, s[0], s[1]); }
   if (IS("fmod")) { NEED(2); return nir_frem(b, s[0], s[1]); }
   if (IS("fdim")) { NEED(2); return nir_fmax(b, nir_fsub(b, s[0], s[1]), nir_imm_floatN_t(b, 0.0, x->bit_size)); }
   if (IS("copysign")) {
      NEED(2);
      uint64_t sign = 1ull << (x->bit_size - 1);
      return nir_ior(b, nir_iand_imm(b, s[0], ~sign & BITFIELD64_MASK(x->bit_size)), nir_iand_imm(b, s[1], sign));
   }
   if (IS("ldexp")) {
      /* air.[fast_]ldexp(x, int e): GLSL's Ldexp, f32 only as the translator lowers it (lower_fast_ldexp), a scalar
       * exponent of a vector splatted */
      NEED(2);
      nir_def *e = s[1];
      if (x->bit_size != 32 || e->bit_size != 32 || (e->num_components != 1 && e->num_components != x->num_components))
         unsupported(t, "air.%s of a %u-bit value with a %u-bit exponent", fn, x->bit_size, e->bit_size);
      return nir_ldexp(b, x, e->num_components == x->num_components ? e : nir_replicate(b, e, x->num_components));
   }
   if (IS("fma")) { NEED(3); return nir_ffma(b, s[0], s[1], s[2]); }
   if (IS("clamp") || IS("fclamp")) { NEED(3); return air_fminmax(b, t->math_fast, false, air_fminmax(b, t->math_fast, true, s[0], s[1]), s[2]); }
   if (IS("mix")) { NEED(3); return nir_flrp(b, s[0], s[1], s[2]); }
   if (IS("fmax3")) { NEED(3); return air_fminmax(b, t->math_fast, true, air_fminmax(b, t->math_fast, true, s[0], s[1]), s[2]); }
   if (IS("fmin3")) { NEED(3); return air_fminmax(b, t->math_fast, false, air_fminmax(b, t->math_fast, false, s[0], s[1]), s[2]); }
   if (IS("fmedian3")) {
      NEED(3);
      const bool f = t->math_fast;
      return air_fminmax(b, f, true, air_fminmax(b, f, false, s[0], s[1]), air_fminmax(b, f, false, air_fminmax(b, f, true, s[0], s[1]), s[2]));
   }
   if (IS("dot")) {
      NEED(2);
      switch (x->num_components) {
      case 2: return nir_fdot2(b, s[0], s[1]);
      case 3: return nir_fdot3(b, s[0], s[1]);
      case 4: return nir_fdot4(b, s[0], s[1]);
      default: return nir_fmul(b, s[0], s[1]);
      }
   }
   if (IS("length")) {
      NEED(1);
      nir_def *d = x->num_components == 1 ? nir_fabs(b, x) : air_narrow(b, nir_fsqrt(b, air_widen(b, nir_fdot(b, x, x))), x->bit_size);
      return d;
   }
   if (IS("distance")) {
      NEED(2);
      nir_def *v = nir_fsub(b, s[0], s[1]);
      return v->num_components == 1 ? nir_fabs(b, v) : air_narrow(b, nir_fsqrt(b, air_widen(b, nir_fdot(b, v, v))), x->bit_size);
   }
   if (IS("normalize")) { NEED(1); return air_narrow(b, nir_normalize(b, air_widen(b, x)), x->bit_size); }
   if (IS("cross")) { NEED(2); return nir_cross3(b, s[0], s[1]); }
   if (IS("isnan")) { NEED(1); return air_fisnan(b, x); }
   if (IS("isinf")) {
      NEED(1);
      const uint32_t save = b->fp_math_ctrl;
      b->fp_math_ctrl |= nir_fp_preserve_nan | nir_fp_preserve_inf;
      nir_def *r = nir_feq(b, nir_fabs(b, x), nir_imm_floatN_t(b, INFINITY, x->bit_size));
      b->fp_math_ctrl = save;
      return r;
   }
   if (IS("isfinite")) {
      NEED(1);
      const uint32_t save = b->fp_math_ctrl;
      b->fp_math_ctrl |= nir_fp_preserve_nan | nir_fp_preserve_inf;
      nir_def *r = nir_fisfinite(b, x);
      b->fp_math_ctrl = save;
      return r;
   }
   if (IS("isnormal")) {
      /* NAK does not ask NIR to lower fisnormal: the exponent is neither 0 nor all ones */
      NEED(1);
      if (x->bit_size == 16)
         return nir_ult(b, nir_imm_intN_t(b, 0xfff, 16), nir_iadd_imm(b, nir_ishl_imm(b, x, 1), 0x800));
      return nir_ult(b, nir_imm_int(b, 0x1ffffff), nir_iadd_imm(b, nir_ishl_imm(b, x, 1), 0x1000000));
   }
   if (IS("signbit")) { NEED(1); return nir_ilt_imm(b, x, 0); }
   (void)rt;
   return NULL;
#undef NEED
#undef IS
}

static nir_def *
air_integer_function(struct air_tr *t, const char *fn, bool is_signed, nir_def **s, unsigned n)
{
   nir_builder *b = &t->b;
   nir_def *x = n > 0 ? s[0] : NULL;
#define IS(name) (!strcmp(fn, name))
#define NEED(k) do { if (n != (k)) unsupported(t, "air.%s with %u operands", fn, n); } while (0)
   if (IS("abs")) { NEED(1); return is_signed ? nir_iabs(b, x) : x; }
   if (IS("min")) { NEED(2); return is_signed ? nir_imin(b, s[0], s[1]) : nir_umin(b, s[0], s[1]); }
   if (IS("max")) { NEED(2); return is_signed ? nir_imax(b, s[0], s[1]) : nir_umax(b, s[0], s[1]); }
   if (IS("clamp")) {
      NEED(3);
      return is_signed ? nir_imin(b, nir_imax(b, s[0], s[1]), s[2]) : nir_umin(b, nir_umax(b, s[0], s[1]), s[2]);
   }
   if (IS("mul_hi")) { NEED(2); return is_signed ? nir_imul_high(b, s[0], s[1]) : nir_umul_high(b, s[0], s[1]); }
   if (IS("add_sat")) { NEED(2); return is_signed ? nir_iadd_sat(b, s[0], s[1]) : nir_uadd_sat(b, s[0], s[1]); }
   if (IS("sub_sat")) { NEED(2); return is_signed ? nir_isub_sat(b, s[0], s[1]) : nir_usub_sat(b, s[0], s[1]); }
   /* NAK has no [u|i][r]hadd and does not ask NIR to lower them: (x & y) + ((x ^ y) >> 1), (x | y) - ((x ^ y) >> 1) */
   if (IS("hadd") || IS("rhadd")) {
      NEED(2);
      nir_def *half = nir_ixor(b, s[0], s[1]);
      half = is_signed ? nir_ishr_imm(b, half, 1) : nir_ushr_imm(b, half, 1);
      return IS("hadd") ? nir_iadd(b, nir_iand(b, s[0], s[1]), half) : nir_isub(b, nir_ior(b, s[0], s[1]), half);
   }
   if (IS("abs_diff") || IS("absdiff")) {
      NEED(2);
      nir_def *lt = is_signed ? nir_ilt(b, s[0], s[1]) : nir_ult(b, s[0], s[1]);
      return nir_bcsel(b, lt, nir_isub(b, s[1], s[0]), nir_isub(b, s[0], s[1]));
   }
   if (IS("popcount")) { NEED(1); return air_to_bits(b, nir_bit_count(b, x), x->bit_size); }
   /* air.clz and air.ctz carry LLVM's is-zero-poison flag as a second operand; Metal defines both at zero */
   if (IS("clz")) {
      if (n != 1 && n != 2)
         unsupported(t, "air.%s with %u operands", fn, n);
      nir_def *w = nir_u2u32(b, x);
      nir_def *z = nir_isub_imm(b, (int)x->bit_size - 32, nir_imm_int(b, 0));
      return air_to_bits(b, nir_iadd(b, nir_uclz(b, w), z), x->bit_size);
   }
   if (IS("ctz")) {
      if (n != 1 && n != 2)
         unsupported(t, "air.%s with %u operands", fn, n);
      nir_def *w = nir_u2u32(b, x);
      nir_def *l = nir_find_lsb(b, w);
      return air_to_bits(b, nir_bcsel(b, nir_ieq_imm(b, w, 0), nir_imm_int(b, x->bit_size), l), x->bit_size);
   }
   if (IS("reverse_bits")) {
      NEED(1);
      if (x->bit_size != 32)
         unsupported(t, "air.reverse_bits of %u bits", x->bit_size);
      return nir_bitfield_reverse(b, x);
   }
   if (IS("extract_bits")) {
      NEED(3);
      if (x->bit_size != 32)
         unsupported(t, "air.extract_bits of %u bits", x->bit_size);
      nir_def *o = nir_u2u32(b, s[1]), *c = nir_u2u32(b, s[2]);
      return is_signed ? nir_ibitfield_extract(b, x, o, c) : nir_ubitfield_extract(b, x, o, c);
   }
   if (IS("insert_bits")) {
      NEED(4);
      if (x->bit_size != 32)
         unsupported(t, "air.insert_bits of %u bits", x->bit_size);
      return nir_bitfield_insert(b, s[0], s[1], nir_u2u32(b, s[2]), nir_u2u32(b, s[3]));
   }
   if (IS("rotate")) {
      NEED(2);
      nir_def *r = nir_u2u32(b, nir_iand_imm(b, s[1], x->bit_size - 1));
      nir_def *l = nir_ishl(b, x, r);
      nir_def *h = nir_ushr(b, x, nir_iand_imm(b, nir_isub_imm(b, x->bit_size, r), x->bit_size - 1));
      return nir_bcsel(b, nir_ieq_imm(b, r, 0), x, nir_ior(b, l, h));
   }
   if (IS("mad24") || IS("mul24")) {
      nir_def *m = nir_imul(b, s[0], s[1]);
      return IS("mad24") && n == 3 ? nir_iadd(b, m, s[2]) : m;
   }
   if (IS("mad_hi")) {
      NEED(3);
      return nir_iadd(b, is_signed ? nir_imul_high(b, s[0], s[1]) : nir_umul_high(b, s[0], s[1]), s[2]);
   }
   /* a * b + c clamped to the type, as the translator's wide multiply lowers it (integer_simd.rs lower_wide_multiply):
    * the three widened to 64 bits (sign- or zero-extended), the product plus c clamped to [INT_MIN, INT_MAX] or
    * [0, UINT_MAX] there, then narrowed; a scalar 32-bit integer only, as there (a vector or another width the
    * translator refuses, and the SPIR-V road makes no function of it) */
   if (IS("mad_sat")) {
      NEED(3);
      if (x->bit_size != 32 || x->num_components != 1)
         unsupported(t, "air.mad_sat of %u x %u-bit integers (the translator's wide multiply takes a scalar 32-bit one)",
                     x->num_components, x->bit_size);
      nir_def *w[3];
      for (unsigned k = 0; k < 3; k++)
         w[k] = is_signed ? nir_i2i64(b, s[k]) : nir_u2u64(b, s[k]);
      nir_def *sum = nir_iadd(b, nir_imul(b, w[0], w[1]), w[2]);
      nir_def *c = is_signed ? nir_imin(b, nir_imax(b, sum, nir_imm_int64(b, INT32_MIN)), nir_imm_int64(b, INT32_MAX))
                             : nir_umin(b, nir_umax(b, sum, nir_imm_int64(b, 0)), nir_imm_int64(b, UINT32_MAX));
      return nir_u2u32(b, c);
   }
   return NULL;
#undef NEED
#undef IS
}

/* air.pack.<format>.<type> and air.unpack.<format>.<type>: the GLSL.std.450 family the translator lowers them to
 * (dispatch_texture.rs packed_format): unorm4x8, snorm4x8, unorm2x16, snorm2x16, half2x16, NIR's ops for what
 * spirv_to_nir makes of those; a half vector is packed from float and unpacked to float, then narrowed; and rgb565
 * both ways. The other formats (srgb, rgb10a2, rg11b10f, rgb9e5) stay refused. */
static nir_def *
air_pack(struct air_tr *t, const char *name, nir_def *x, const struct air_type *rt)
{
   nir_builder *b = &t->b;
   static const struct { const char *format; nir_op pack, unpack; unsigned n; } formats[] = {
      { "unorm4x8.", nir_op_pack_unorm_4x8, nir_op_unpack_unorm_4x8, 4 },
      { "snorm4x8.", nir_op_pack_snorm_4x8, nir_op_unpack_snorm_4x8, 4 },
      { "unorm2x16.", nir_op_pack_unorm_2x16, nir_op_unpack_unorm_2x16, 2 },
      { "snorm2x16.", nir_op_pack_snorm_2x16, nir_op_unpack_snorm_2x16, 2 },
      { "half2x16.", nir_op_pack_half_2x16, nir_op_unpack_half_2x16, 2 },
   };
   const bool pack = air_starts(name, "air.pack.");
   const char *f = name + (pack ? strlen("air.pack.") : strlen("air.unpack."));
   /* air.pack.unorm.rgb565.v3f32/v3f16 (after 3.0.28), as the translator packs it (dispatch_texture.rs
    * lower_pack_rgb565): the vector widened to float, each component NClamp(c, 0, 1) times 31, 63, 31, RoundEven, to
    * uint, at bits 0, 5, 11, ORed, the 16-bit result */
   if (pack && air_starts(f, "unorm.rgb565.")) {
      if (x->num_components != 3 || (x->bit_size != 32 && x->bit_size != 16) || rt->is_float || rt->bits != 16 ||
          rt->components != 1)
         unsupported(t, "the AIR function %s of this type", name);
      nir_def *v = x->bit_size == 32 ? x : nir_f2f32(b, x), *acc = NULL;
      static const struct { float max; unsigned shift; } fields[3] = { { 31.0f, 0 }, { 63.0f, 5 }, { 31.0f, 11 } };
      for (unsigned k = 0; k < 3; k++) {
         const uint32_t save = b->fp_math_ctrl;
         b->fp_math_ctrl |= nir_fp_preserve_nan | nir_fp_preserve_inf;   /* as spirv_to_nir makes NClamp */
         nir_def *c = nir_fclamp(b, nir_channel(b, v, k), nir_imm_float(b, 0.0f), nir_imm_float(b, 1.0f));
         b->fp_math_ctrl = save;
         nir_def *u = nir_f2u32(b, nir_fround_even(b, nir_fmul_imm(b, c, fields[k].max)));
         if (fields[k].shift)
            u = nir_ishl_imm(b, u, fields[k].shift);
         acc = acc ? nir_ior(b, acc, u) : u;
      }
      return nir_u2u16(b, acc);
   }
   /* air.unpack.unorm.rgb565.v3f32/v3f16 (round 21), as the translator unpacks it (dispatch_texture.rs
    * lower_unpack_rgb565): the operand widened to 32 bits, x in bits 0..4, y in 5..10, z in 11..15 (Apple's own AIR
    * runtimes of macOS 10.14 have this layout), each shifted, masked (31, 63, 31), to float and divided by its mask;
    * a half result narrowed */
   if (!pack && air_starts(f, "unorm.rgb565.")) {
      if (x->num_components != 1 || (x->bit_size != 16 && x->bit_size != 32) || !rt->is_float || rt->components != 3 ||
          (rt->bits != 32 && rt->bits != 16))
         unsupported(t, "the AIR function %s of this type", name);
      nir_def *w = x->bit_size == 32 ? x : nir_u2u32(b, x), *c[3];
      static const struct { unsigned shift, mask; } fields[3] = { { 0, 31 }, { 5, 63 }, { 11, 31 } };
      for (unsigned k = 0; k < 3; k++) {
         nir_def *v = fields[k].shift ? nir_ushr_imm(b, w, fields[k].shift) : w;
         c[k] = nir_fdiv(b, nir_u2f32(b, nir_iand_imm(b, v, fields[k].mask)), nir_imm_float(b, (float)fields[k].mask));
      }
      nir_def *r = nir_vec(b, c, 3);
      return rt->bits == 32 ? r : nir_f2f16(b, r);
   }
   for (unsigned i = 0; i < ARRAY_SIZE(formats); i++) {
      if (!air_starts(f, formats[i].format))
         continue;
      if (pack) {
         if (x->num_components != formats[i].n || x->bit_size == 64 || rt->is_float || rt->bits != 32 || rt->components != 1)
            break;
         return nir_build_alu1(b, formats[i].pack, x->bit_size == 32 ? x : nir_f2f32(b, x));
      }
      if (x->num_components != 1 || x->bit_size != 32 || !rt->is_float || rt->components != formats[i].n ||
          (rt->bits != 32 && rt->bits != 16))
         break;
      nir_def *r = nir_build_alu1(b, formats[i].unpack, x);
      return rt->bits == 32 ? r : nir_f2f16(b, r);
   }
   unsupported(t, "the AIR function %s", name);
}

/* air.convert.<to>.<from>: each "f.<type>", "s.<type>" or "u.<type>". */
static nir_def *
air_convert(struct air_tr *t, const char *rest, nir_def *x, const struct air_type *to)
{
   nir_builder *b = &t->b;
   char kto = rest[0];
   const char *from = strchr(rest, '.');
   from = from ? strchr(from + 1, '.') : NULL;
   if (!from || (kto != 'f' && kto != 's' && kto != 'u'))
      unsupported(t, "air.convert.%s", rest);
   char kfrom = from[1];
   unsigned bits = to->bits;
   if (bits == 1)
      return kfrom == 'f' ? nir_fneu_imm(b, x, 0.0) : nir_ine_imm(b, x, 0);
   if (x->bit_size == 1)
      return kto == 'f' ? nir_b2fN(b, x, bits) : nir_b2iN(b, x, bits);
   if (kto == 'f') {
      if (kfrom == 'f')
         return bits < x->bit_size && bits == 16 ? air_f2f16(b, x) : nir_f2fN(b, x, bits);
      return kfrom == 's' ? nir_i2fN(b, x, bits) : nir_u2fN(b, x, bits);
   }
   if (kfrom == 'f')
      return air_f2int(b, x, bits, kto == 's');
   return kfrom == 's' ? nir_i2iN(b, x, bits) : nir_u2uN(b, x, bits);
}

static void
air_barrier(struct air_tr *t, uint64_t flags, mesa_scope exec, mesa_scope scope)
{
   nir_variable_mode modes = 0;
   if (flags & 1)
      modes |= nir_var_mem_global;
   /* round 20: as the translator orders memory (native/emitter/ops/air_calls.rs air_barrier_memory_semantics):
    * threadgroup and threadgroup_imageblock memory (2 and 8) are workgroup memory, and so is a barrier that names none */
   if ((flags & (2 | 8)) || !(flags & (1 | 4)))
      modes |= nir_var_mem_shared;
   if (flags & 4)
      modes |= nir_var_image;
   nir_barrier(&t->b, .execution_scope = exec, .memory_scope = modes ? scope : SCOPE_NONE,
               .memory_semantics = modes ? NIR_MEMORY_ACQ_REL : 0, .memory_modes = modes);
}

static mesa_scope
air_scope(uint64_t s)
{
   switch (s) {
   case 2: return SCOPE_DEVICE;
   case 4: return SCOPE_SUBGROUP;
   default: return SCOPE_WORKGROUP;
   }
}

/* air.atomic.<global|local>.<op>[.<s|u>].<type>(pointer, ...) */
static nir_def *
air_atomic(struct air_tr *t, const char *rest, LLVMValueRef call, unsigned nargs, bool *void_result)
{
   nir_builder *b = &t->b;
   bool global = air_starts(rest, "global.");
   if (!global && !air_starts(rest, "local."))
      unsupported(t, "air.atomic.%s", rest);
   const char *op = strchr(rest, '.') + 1;
   struct air_val *ptr = air_get(t, L.LLVMGetOperand(call, 0));
   if ((global && ptr->kind != AIR_GLOBAL) || (!global && ptr->kind != AIR_SHARED))
      unsupported(t, "an atomic on %s memory through another kind of pointer", global ? "device" : "threadgroup");
   *void_result = false;

   bool is_signed = strstr(op, ".s.") != NULL;
   bool is_float = strstr(op, ".f32") != NULL || strstr(op, ".f16") != NULL;
   nir_atomic_op aop;
   if (air_starts(op, "load.")) {
      /* an atomic add of zero reads what every other atomic has written */
      LLVMTypeRef rty = L.LLVMTypeOf(call);
      struct air_type ty = air_type_of(t, rty);
      nir_def *zero = nir_imm_intN_t(b, 0, ty.bits);
      return global ? nir_global_atomic(b, ty.bits, ptr->def, zero, .atomic_op = nir_atomic_op_iadd)
                    : nir_shared_atomic(b, ty.bits, ptr->def, zero, .atomic_op = nir_atomic_op_iadd);
   }
   if (nargs < 2)
      unsupported(t, "air.atomic.%s with %u operands", rest, nargs);
   nir_def *value = air_def(t, L.LLVMGetOperand(call, 1));
   if (air_starts(op, "cmpxchg.")) {
      struct air_val *expected = air_get(t, L.LLVMGetOperand(call, 1));
      nir_def *desired = air_def(t, L.LLVMGetOperand(call, 2));
      nir_def *cmp = air_load_mem(t, expected, 1, desired->bit_size, desired->bit_size / 8);
      nir_def *old = global ? nir_global_atomic_swap(b, desired->bit_size, ptr->def, cmp, desired,
                                                     .atomic_op = is_float ? nir_atomic_op_fcmpxchg : nir_atomic_op_cmpxchg)
                            : nir_shared_atomic_swap(b, desired->bit_size, ptr->def, cmp, desired,
                                                     .atomic_op = is_float ? nir_atomic_op_fcmpxchg : nir_atomic_op_cmpxchg);
      air_store_mem(t, expected, old, desired->bit_size / 8);
      return old;
   }
   if (air_starts(op, "store.")) {
      aop = nir_atomic_op_xchg;
      *void_result = true;
   } else if (air_starts(op, "xchg.")) aop = nir_atomic_op_xchg;
   else if (air_starts(op, "add.")) aop = is_float ? nir_atomic_op_fadd : nir_atomic_op_iadd;
   else if (air_starts(op, "sub.")) {
      if (is_float)
         value = nir_fneg(b, value), aop = nir_atomic_op_fadd;
      else
         value = nir_ineg(b, value), aop = nir_atomic_op_iadd;
   }
   else if (air_starts(op, "min.")) aop = is_float ? nir_atomic_op_fmin : is_signed ? nir_atomic_op_imin : nir_atomic_op_umin;
   else if (air_starts(op, "max.")) aop = is_float ? nir_atomic_op_fmax : is_signed ? nir_atomic_op_imax : nir_atomic_op_umax;
   else if (air_starts(op, "and.")) aop = nir_atomic_op_iand;
   else if (air_starts(op, "or.")) aop = nir_atomic_op_ior;
   else if (air_starts(op, "xor.")) aop = nir_atomic_op_ixor;
   else unsupported(t, "air.atomic.%s", rest);
   return global ? nir_global_atomic(b, value->bit_size, ptr->def, value, .atomic_op = aop)
                 : nir_shared_atomic(b, value->bit_size, ptr->def, value, .atomic_op = aop);
}

static nir_def *
air_llvm_intrinsic(struct air_tr *t, const char *name, LLVMValueRef call, nir_def **s, unsigned n, bool *handled)
{
   nir_builder *b = &t->b;
   *handled = true;
#define NAMED(p) air_starts(name, "llvm." p)
   if (NAMED("lifetime.") || NAMED("dbg.") || NAMED("assume") || NAMED("experimental.noalias.scope.decl") ||
       NAMED("invariant.") || NAMED("donothing") || NAMED("sideeffect"))
      return NULL;
   if (NAMED("memcpy.") || NAMED("memmove.") || NAMED("memcpy.inline.")) {
      air_mem_copy(t, call, false);
      return NULL;
   }
   if (NAMED("memset.")) {
      air_mem_copy(t, call, true);
      return NULL;
   }
   if (NAMED("fabs.")) return nir_fabs(b, s[0]);
   if (NAMED("sqrt.")) return air_f32_unary(b, nir_op_fsqrt, s[0]);
   if (NAMED("exp2.")) return air_f32_unary(b, nir_op_fexp2, s[0]);
   if (NAMED("log2.")) return air_f32_unary(b, nir_op_flog2, s[0]);
   if (NAMED("sin.")) return air_f32_unary(b, nir_op_fsin, s[0]);
   if (NAMED("cos.")) return air_f32_unary(b, nir_op_fcos, s[0]);
   if (NAMED("floor.")) return nir_ffloor(b, s[0]);
   if (NAMED("ceil.")) return nir_fceil(b, s[0]);
   if (NAMED("trunc.")) return nir_ftrunc(b, s[0]);
   if (NAMED("rint.") || NAMED("nearbyint.") || NAMED("roundeven.")) return nir_fround_even(b, s[0]);
   if (NAMED("round.")) return nir_fmul(b, nir_fsign(b, s[0]), nir_ffloor(b, nir_fadd_imm(b, nir_fabs(b, s[0]), 0.5)));
   if (NAMED("fma.") || NAMED("fmuladd.")) return nir_ffma(b, s[0], s[1], s[2]);
   if (NAMED("minnum.") || NAMED("minimum.")) return air_fminmax(b, false, false, s[0], s[1]);
   if (NAMED("maxnum.") || NAMED("maximum.")) return air_fminmax(b, false, true, s[0], s[1]);
   if (NAMED("pow.")) return air_narrow(b, nir_fpow(b, air_widen(b, s[0]), air_widen(b, s[1])), s[0]->bit_size);
   if (NAMED("copysign.")) {
      uint64_t sign = 1ull << (s[0]->bit_size - 1);
      return nir_ior(b, nir_iand_imm(b, s[0], ~sign & BITFIELD64_MASK(s[0]->bit_size)), nir_iand_imm(b, s[1], sign));
   }
   if (NAMED("smin.")) return nir_imin(b, s[0], s[1]);
   if (NAMED("smax.")) return nir_imax(b, s[0], s[1]);
   if (NAMED("umin.")) return nir_umin(b, s[0], s[1]);
   if (NAMED("umax.")) return nir_umax(b, s[0], s[1]);
   if (NAMED("abs.")) return nir_iabs(b, s[0]);
   if (NAMED("ctpop.")) return air_to_bits(b, nir_bit_count(b, s[0]), s[0]->bit_size);
   if (NAMED("uadd.sat.")) return nir_uadd_sat(b, s[0], s[1]);
   if (NAMED("usub.sat.")) return nir_usub_sat(b, s[0], s[1]);
   if (NAMED("sadd.sat.")) return nir_iadd_sat(b, s[0], s[1]);
   if (NAMED("ssub.sat.")) return nir_isub_sat(b, s[0], s[1]);
   if (NAMED("bitreverse.") && s[0]->bit_size == 32) return nir_bitfield_reverse(b, s[0]);
   if (NAMED("ctlz.")) return air_integer_function(t, "clz", false, s, 1);
   if (NAMED("cttz.")) return air_integer_function(t, "ctz", false, s, 1);
   if (NAMED("fshl.") || NAMED("fshr.")) {
      unsigned w = s[0]->bit_size;
      nir_def *r = nir_u2u32(b, nir_iand_imm(b, s[2], w - 1));
      nir_def *inv = nir_u2u32(b, nir_iand_imm(b, nir_isub_imm(b, w, nir_u2uN(b, r, w)), w - 1));
      nir_def *v = NAMED("fshl.") ? nir_ior(b, nir_ishl(b, s[0], r), nir_ushr(b, s[1], inv))
                                  : nir_ior(b, nir_ushr(b, s[1], r), nir_ishl(b, s[0], inv));
      return nir_bcsel(b, nir_ieq_imm(b, r, 0), NAMED("fshl.") ? s[0] : s[1], v);
   }
#undef NAMED
   *handled = false;
   return NULL;
}

/* A SIMD-group (or quad) operation on one 32-bit or 64-bit scalar: narrower integers and halves are widened first. */
static nir_def *
air_simd_scalar(struct air_tr *t, const char *fn, bool quad, bool is_float, bool is_signed, nir_def *x, nir_def *arg)
{
   nir_builder *b = &t->b;
   const unsigned width = quad ? 4 : 32;
   const unsigned bits = x->bit_size;
   nir_def *w = x;
   if (bits == 1)
      w = nir_b2i32(b, x);
   else if (bits < 32)
      w = is_float ? nir_f2f32(b, x) : is_signed ? nir_i2i32(b, x) : nir_u2u32(b, x);
#define IS(name) (!strcmp(fn, name))
   nir_op op = nir_num_opcodes;
   const char *red = fn;
   bool inclusive = false, exclusive = false;
   if (air_starts(fn, "prefix_inclusive_")) {
      inclusive = true;
      red = fn + strlen("prefix_inclusive_");
   } else if (air_starts(fn, "prefix_exclusive_")) {
      exclusive = true;
      red = fn + strlen("prefix_exclusive_");
   }
   if (!strcmp(red, "sum")) op = is_float ? nir_op_fadd : nir_op_iadd;
   else if (!strcmp(red, "product")) op = is_float ? nir_op_fmul : nir_op_imul;
   else if (!strcmp(red, "min")) op = is_float ? nir_op_fmin : is_signed ? nir_op_imin : nir_op_umin;
   else if (!strcmp(red, "max")) op = is_float ? nir_op_fmax : is_signed ? nir_op_imax : nir_op_umax;
   else if (!strcmp(red, "and") && !is_float) op = nir_op_iand;
   else if (!strcmp(red, "or") && !is_float) op = nir_op_ior;
   else if (!strcmp(red, "xor") && !is_float) op = nir_op_ixor;

   nir_def *r = NULL;
   if (op != nir_num_opcodes) {
      if ((inclusive || exclusive) && quad)
         unsupported(t, "air.quad_%s", fn);
      if (inclusive)
         r = nir_inclusive_scan(b, w, .reduction_op = op);
      else if (exclusive)
         r = nir_exclusive_scan(b, w, .reduction_op = op);
      else
         r = nir_reduce(b, w, .reduction_op = op, .cluster_size = quad ? 4 : 0);
   } else {
      /* shuffles: the lane to read, and whether a lane that falls outside the group keeps its own value */
      nir_def *lane = nir_load_subgroup_invocation(b);
      nir_def *base = quad ? nir_iand_imm(b, lane, ~3u) : nir_imm_int(b, 0);
      nir_def *in_group = quad ? nir_iand_imm(b, lane, 3) : lane;
      nir_def *a = arg ? nir_u2u32(b, arg) : NULL;
      nir_def *src = NULL, *keep = NULL;
      if (IS("shuffle") || IS("broadcast")) {
         src = nir_iand_imm(b, a, width - 1);
      } else if (IS("shuffle_xor")) {
         src = nir_ixor(b, in_group, nir_iand_imm(b, a, width - 1));
      } else if (IS("shuffle_down")) {
         src = nir_iadd(b, in_group, a);
         keep = nir_uge_imm(b, src, width);
      } else if (IS("shuffle_up")) {
         src = nir_isub(b, in_group, a);
         keep = nir_ult(b, in_group, a);
      } else if (IS("shuffle_rotate_down")) {
         src = nir_iand_imm(b, nir_iadd(b, in_group, a), width - 1);
      } else if (IS("shuffle_rotate_up")) {
         src = nir_iand_imm(b, nir_isub(b, in_group, a), width - 1);
      } else if (IS("broadcast_first") && !quad) {
         r = nir_read_first_invocation(b, w);
      } else {
         unsupported(t, "air.%s_%s", quad ? "quad" : "simd", fn);
      }
      if (!r) {
         r = nir_shuffle(b, w, nir_iadd(b, base, nir_iand_imm(b, src, width - 1)));
         if (keep)
            r = nir_bcsel(b, keep, w, r);
      }
   }
#undef IS
   if (bits == 1)
      return nir_ine_imm(b, r, 0);
   if (bits < 32)
      return is_float ? nir_f2fN(b, r, bits) : nir_u2uN(b, r, bits);
   return r;
}

/* air.simd_shuffle_and_fill_down/up(data, fill, delta, modulo), as the translator lowers them (air_calls/shuffle.rs):
 * the lanes in clusters of modulo (0 taken as 1), a lane's source delta lanes away within its cluster; a source past the
 * cluster's end (down) or before its start (up) reads the fill value instead, at the wrapped lane (down: the data
 * lane is the source itself when in the cluster, the fill lane the wrapped one; up: both the lifted, wrapped lane, in
 * the cluster when the lane's index in it is at least delta). Each component shuffled on its own. */
static nir_def *
air_simd_shuffle_fill(struct air_tr *t, bool up, bool is_float, nir_def **s)
{
   nir_builder *b = &t->b;
   nir_def *delta = nir_u2u32(b, s[2]), *modulo = nir_u2u32(b, s[3]);
   nir_def *safe = nir_bcsel(b, nir_ieq_imm(b, modulo, 0), nir_imm_int(b, 1), modulo);
   nir_def *lane = nir_load_subgroup_invocation(b);
   nir_def *local = nir_umod(b, lane, safe), *base = nir_isub(b, lane, local);
   nir_def *in_bounds, *data_lane, *fill_lane;
   if (!up) {
      nir_def *src = nir_iadd(b, local, delta);
      in_bounds = nir_ult(b, src, safe);
      nir_def *wrapped = nir_umod(b, src, safe);
      data_lane = nir_iadd(b, base, nir_bcsel(b, in_bounds, src, wrapped));
      fill_lane = nir_iadd(b, base, wrapped);
   } else {
      nir_def *delta_mod = nir_umod(b, delta, safe);
      in_bounds = nir_uge(b, local, delta);
      nir_def *wrapped = nir_umod(b, nir_isub(b, nir_iadd(b, local, safe), delta_mod), safe);
      data_lane = fill_lane = nir_iadd(b, base, wrapped);
   }
   nir_def *x = s[0], *f = s[1];
   if (x->num_components != f->num_components || x->bit_size != f->bit_size)
      unsupported(t, "a shuffle and fill of two values of different types");
   const unsigned bits = x->bit_size;
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];
   for (unsigned i = 0; i < x->num_components; i++) {
      nir_def *xc = nir_channel(b, x, i), *fc = nir_channel(b, f, i);
      if (bits < 32) {
         xc = is_float ? nir_f2f32(b, xc) : nir_u2u32(b, xc);
         fc = is_float ? nir_f2f32(b, fc) : nir_u2u32(b, fc);
      } else if (bits > 32) {
         unsupported(t, "a shuffle and fill of %u-bit values", bits);
      }
      nir_def *r = nir_bcsel(b, in_bounds, nir_shuffle(b, xc, data_lane), nir_shuffle(b, fc, fill_lane));
      if (bits < 32)
         r = is_float ? nir_f2fN(b, r, bits) : nir_u2uN(b, r, bits);
      comps[i] = r;
   }
   return nir_vec(b, comps, x->num_components);
}

/* air.simd_<fn>[.<s|u>].<type>(value[, lane]) and air.quad_<fn>...: Metal's SIMD-group functions, on NVIDIA's warp of 32
 * (thread_execution_width). Vectors go component by component. */
static nir_def *
air_simd(struct air_tr *t, const char *name, LLVMValueRef call, nir_def **s, unsigned n, const struct air_type *rt)
{
   nir_builder *b = &t->b;
   bool quad = air_starts(name, "air.quad_");
   const char *p = name + strlen("air.simd_");
   char fn[48];
   const char *dot = strchr(p, '.');
   size_t len = dot ? (size_t)(dot - p) : strlen(p);
   if (len >= sizeof fn)
      unsupported(t, "the AIR function %s", name);
   memcpy(fn, p, len);
   fn[len] = 0;
   bool is_signed = dot && air_starts(dot, ".s.");
   bool is_float = n > 0 && L.LLVMGetTypeKind(L.LLVMTypeOf(L.LLVMGetOperand(call, 0))) != TY_POINTER &&
                   air_type_of(t, L.LLVMTypeOf(L.LLVMGetOperand(call, 0))).is_float;

   if (!strcmp(fn, "ballot") || !strcmp(fn, "active_threads_mask")) {
      if (quad)
         unsupported(t, "%s", name);
      nir_def *c = n ? s[0] : nir_imm_true(b);
      if (c->bit_size != 1 || c->num_components != 1)
         unsupported(t, "%s of a %u-bit value", name, c->bit_size);
      nir_def *m = nir_ballot(b, 1, 32, c);
      return rt->bits == 32 ? m : nir_u2uN(b, m, rt->bits);
   }
   if (!strcmp(fn, "all") || !strcmp(fn, "any")) {
      if (quad || n != 1 || s[0]->bit_size != 1 || s[0]->num_components != 1)
         unsupported(t, "%s", name);
      return fn[1] == 'l' ? nir_vote_all(b, 1, s[0]) : nir_vote_any(b, 1, s[0]);
   }
   if (!strcmp(fn, "is_first") && !quad)
      return nir_elect(b, 1);
   if ((!strcmp(fn, "shuffle_and_fill_down") || !strcmp(fn, "shuffle_and_fill_up")) && !quad && n == 4)
      return air_simd_shuffle_fill(t, !strcmp(fn, "shuffle_and_fill_up"), is_float, s);
   if (n < 1 || n > 2)
      unsupported(t, "%s with %u operands", name, n);
   nir_def *x = s[0];
   if (x->bit_size > 32 && !strcmp(fn, "sum") && is_float)
      unsupported(t, "%s of doubles", name);
   nir_def *comps[NIR_MAX_VEC_COMPONENTS];
   for (unsigned i = 0; i < x->num_components; i++)
      comps[i] = air_simd_scalar(t, fn, quad, is_float, is_signed, nir_channel(b, x, i), n > 1 ? s[1] : NULL);
   return nir_vec(b, comps, x->num_components);
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Textures and samplers                                                                                              */
/*                                                                                                                    */
/* The bindings are the translator's (nvmtl_air_nir_abi.h): a texture read or sampled is a sampled image at 32 + n    */
/* read with txf/txl/txd/tg4 (a texture_buffer a uniform texel buffer), a texture written or read-written a storage   */
/* image without a format at 480 + n, an argument sampler 160 + n, a constexpr sampler the slot the translator's      */
/* reflection gives it.                                                                                               */

struct air_texture {
   unsigned index;               /* [[texture(n)]] */
   enum glsl_sampler_dim dim;
   bool array, storage, depth, absent;
   bool null;                    /* the translator's placeholder of a null texture (version 9) */
   bool arg;                     /* a [[texture(n)]] argument itself, not an array's element nor an argument buffer's
                                  * (a write at a level other than 0 reads that level's view: air_level_texture) */
   enum glsl_base_type base;     /* float, int or uint: what a read gives before narrowing */
   enum gl_access_qualifier access;
   nir_variable *var;
   const char *type_name;
   nir_def *heap_slot;           /* an array<texture, N> element chosen at run time: its slot in the bindless heap
                                  * (var is the heap seen as an array of this shape), read non-uniform */
};

/* An array<texture, N> argument at [[texture(n)]] (version 6): element k is the texture at index n + k. One the index
 * of which is known is that texture's own binding, as a [[texture(n + k)]] is; one chosen at run time is read as the
 * translator reads every element (resources/texture_array.rs route_texture_array_elements_through_heap): the slot in
 * the per-draw table at entry 64 + n + min(i, N - 1), its low 32 bits masked to the heap's 131072 slots, into the
 * bindless heap (set 2, binding 0), non-uniform; with NVMTL_AIR_NIR_HEAP only, and only for sampled textures (the
 * translator's storage arrays are descriptor arrays the plugin's count-1 bindings do not hold). */
struct air_texarray {
   unsigned base, count;
   struct air_arg arg;           /* the argument, with the element's type name */
   unsigned param;               /* its parameter's index, for messages */
   struct air_texture proto;     /* an element's shape */
   struct air_texture **elems;   /* by known index, made when first read */
   nir_variable *heap;
   bool absent;
};

struct air_sampler {
   unsigned slot;                /* binding 160 + slot */
   nir_def *heap_slot;           /* a sampler handle read from memory (version 7): its slot in the heap's samplers */
   bool is_static, read_sampler, absent;
   bool given;                   /* an argument sampler whose state the request gives (version 5) */
   uint64_t words[2];            /* a constexpr sampler's AIR state, or the state the request gives */
   nir_variable *var, *shadow_var;
   LLVMValueRef global;
};

/* texture2d<float, read>, texture2d_array<half, sample>, depth2d<float>, texture_buffer<uint, read_write>, ... */
static void
air_texture_shape(struct air_tr *t, struct air_texture *x, const char *type_name)
{
   static const struct { const char *name; enum glsl_sampler_dim dim; bool array, depth; } shapes[] = {
      { "texture1d_array", GLSL_SAMPLER_DIM_1D, true, false },   { "texture1d", GLSL_SAMPLER_DIM_1D, false, false },
      { "texture2d_ms_array", GLSL_SAMPLER_DIM_MS, true, false }, { "texture2d_ms", GLSL_SAMPLER_DIM_MS, false, false },
      { "texture2d_array", GLSL_SAMPLER_DIM_2D, true, false },   { "texture2d", GLSL_SAMPLER_DIM_2D, false, false },
      { "texture3d", GLSL_SAMPLER_DIM_3D, false, false },
      { "texturecube_array", GLSL_SAMPLER_DIM_CUBE, true, false }, { "texturecube", GLSL_SAMPLER_DIM_CUBE, false, false },
      { "texture_buffer", GLSL_SAMPLER_DIM_BUF, false, false },
      { "depth2d_ms_array", GLSL_SAMPLER_DIM_MS, true, true },   { "depth2d_ms", GLSL_SAMPLER_DIM_MS, false, true },
      { "depth2d_array", GLSL_SAMPLER_DIM_2D, true, true },      { "depth2d", GLSL_SAMPLER_DIM_2D, false, true },
      { "depthcube_array", GLSL_SAMPLER_DIM_CUBE, true, true },  { "depthcube", GLSL_SAMPLER_DIM_CUBE, false, true },
   };
   if (!type_name)
      unsupported(t, "texture argument %u has no air.arg_type_name", x->index);
   for (unsigned i = 0; i < ARRAY_SIZE(shapes); i++) {
      size_t n = strlen(shapes[i].name);
      if (!strncmp(type_name, shapes[i].name, n) && (type_name[n] == '<' || type_name[n] == 0)) {
         x->dim = shapes[i].dim;
         x->array = shapes[i].array;
         x->depth = shapes[i].depth;
         const char *c = type_name[n] == '<' ? type_name + n + 1 : "float";
         if (!strncmp(c, "uint", 4) || !strncmp(c, "ushort", 6) || !strncmp(c, "uchar", 5))
            x->base = GLSL_TYPE_UINT;
         else if (!strncmp(c, "int", 3) || !strncmp(c, "short", 5) || !strncmp(c, "char", 4))
            x->base = GLSL_TYPE_INT;
         else if (!strncmp(c, "float", 5) || !strncmp(c, "half", 4))
            x->base = GLSL_TYPE_FLOAT;
         else
            unsupported(t, "a texture of %s", type_name);
         return;
      }
   }
   unsupported(t, "the texture type %s", type_name);
}

static void
air_mask_set(uint32_t *mask, unsigned bit)
{
   mask[bit / 32] |= 1u << (bit % 32);
}

static struct air_texture *
air_bind_texture(struct air_tr *t, const struct air_arg *a, unsigned i)
{
   struct air_texture *x = rzalloc(t->mem, struct air_texture);
   if (air_fc_arg_present(t, a) == 0) {
      /* a function constant leaves it out: nothing is bound, and a use is refused */
      x->absent = true;
      x->index = (unsigned)MIN2(a->location, 127);
      return x;
   }
   if (a->location >= 128)
      unsupported(t, "texture argument %u has no texture index below 128", i);
   if (L.LLVMGetTypeKind(L.LLVMTypeOf(a->param)) != TY_POINTER)
      unsupported(t, "texture argument %u is not a handle", i);
   x->index = (unsigned)a->location;
   x->type_name = a->type_name;
   air_texture_shape(t, x, a->type_name);
   const char *access = a->access ? a->access : "air.sample";
   x->storage = !strcmp(access, "air.write") || !strcmp(access, "air.read_write");
   if (!strcmp(access, "air.write"))
      x->access = ACCESS_NON_READABLE;
   /* a multisampled texture, a depth one too (round 11), is read by sample (txf_ms) and queried. Round 13: a
    * read_write texture2d_ms (the attachments of the translator's tile rewrite of a multisampled tile function,
    * tile_imageblock.rs) is a multisampled storage image read and written by sample, as the translator's OpImageRead
    * and OpImageWrite with Sample (the device's shaderStorageImageMultisample, which the plugin's tile shading checks);
    * a written array, a depth one or a write-only one stays refused */
   if (x->dim == GLSL_SAMPLER_DIM_MS && x->storage && (x->array || x->depth || strcmp(access, "air.read_write")))
      unsupported(t, "the multisampled texture %s", a->type_name);
   /* a written texturecube (round 11: write-only; round 12: read_write too): the translator makes a cube it does not
    * sample by direction a 2D-array image (discovery.rs: Dim2D arrayed; a storage image is never sampled) and reads and
    * writes it at (x, y, face) (fetch_coord.rs build_fetch_coord); so does this frontend, the face where an array's
    * layer is. A written texturecube_array (round 12) stays a cube-array storage image, read and written at
    * (x, y, slice * 6 + face) (combine_cube_array_layer). A written depth texture stays refused */
   if (x->storage && x->dim == GLSL_SAMPLER_DIM_CUBE && !x->array) {
      x->dim = GLSL_SAMPLER_DIM_2D;
      x->array = true;
   }
   if (x->storage && x->depth)
      unsupported(t, "a written %s (the translator writes it through a 2D-array view)", a->type_name);
   const struct glsl_type *type = x->storage ? glsl_image_type(x->dim, x->array, x->base)
                                             : glsl_texture_type(x->dim, x->array, x->base);
   x->var = nir_variable_create(t->nir, x->storage ? nir_var_image : nir_var_uniform, type, a->type_name);
   x->var->data.descriptor_set = t->set;
   x->var->data.binding = (x->storage ? 480 : 32) + x->index;
   /* a read texture_buffer is the one sampled texture argument the translator's module declares a binding for (the
    * others it reads through the heap): a null texture's placeholder does not land on it */
   if (!x->storage && x->dim == GLSL_SAMPLER_DIM_BUF)
      air_mask_set(t->null_occ, x->index);
   if (x->storage) {
      x->var->data.access = x->access;
      x->var->data.image.format = PIPE_FORMAT_NONE;
   }
   return x;
}

/* the element type and the length of "array<texture2d<float, sample>, 4>" (meta::texture_handle_array); false for
 * anything else, an array_ref<...> among them */
static bool
air_texarray_type(struct air_tr *t, const char *name, char **elem, unsigned *count)
{
   /* array_ref<texture...> (MPS): its length is a function constant's; the translator reaches the texture indices
    * left from its base, 128 at most (meta::textures TEXTURE_HANDLE_ARRAY_DESCRIPTOR_COUNT) */
   if (name && !strncmp(name, "array_ref<", 10) && (!strncmp(name + 10, "texture", 7) || !strncmp(name + 10, "depth", 5))) {
      const char *end = strrchr(name, '>');
      if (!end || end <= name + 10)
         return false;
      *elem = ralloc_strndup(t->mem, name + 10, end - (name + 10));
      *count = 128;
      return true;
   }
   if (!name || strncmp(name, "array<", 6) || (strncmp(name + 6, "texture", 7) && strncmp(name + 6, "depth", 5)))
      return false;
   const char *end = strrchr(name, '>'), *comma = NULL;
   for (const char *p = name; end && p < end; p++)
      if (*p == ',')
         comma = p;
   if (!end || !comma)
      return false;
   char *e = ralloc_strndup(t->mem, name + 6, comma - (name + 6));
   unsigned long n = strtoul(comma + 1, NULL, 10);
   if (!n || n > 128)
      return false;
   *elem = e;
   *count = (unsigned)n;
   return true;
}

static struct air_texarray *
air_bind_texarray(struct air_tr *t, const struct air_arg *a, unsigned i, const char *elem, unsigned count)
{
   struct air_texarray *x = rzalloc(t->mem, struct air_texarray);
   x->arg = *a;
   x->arg.type_name = elem;
   x->arg.fc_node = NULL;
   x->param = i;
   x->base = (unsigned)MIN2(a->location, 127);
   x->count = MIN2(count, 128 - x->base);   /* the per-draw table's texture slots end at 128 (the translator's min) */
   const int present = air_fc_arg_present(t, a);
   if (present < 0)
      unsupported(t, "texture argument %u exists only under a function constant %s", i,
                  air_has_fc_values(t) ? "the request does not give" : "(the request has no function-constant values)");
   x->absent = present == 0;
   if (x->absent)
      return x;
   if (a->location >= 128)
      unsupported(t, "texture argument %u, an array from index %llu, has no texture indices below 128", i,
                  (unsigned long long)a->location);
   (void)count;   /* x->count: the elements below 128, as the translator reaches them (an index past them, the last) */
   if (L.LLVMGetTypeKind(L.LLVMTypeOf(a->param)) != TY_POINTER)
      unsupported(t, "texture argument %u, an array of textures, is not passed by its address", i);
   x->proto.index = x->base;
   x->proto.type_name = elem;
   air_texture_shape(t, &x->proto, elem);
   const char *access = a->access ? a->access : "air.sample";
   x->proto.storage = !strcmp(access, "air.write") || !strcmp(access, "air.read_write");
   x->elems = rzalloc_array(t->mem, struct air_texture *, count);
   /* the translator declares a read array as one array binding at 32 + n (stage_input), before it lowers a null
    * texture: the placeholder does not land on its first index (the others it leaves free) */
   if (!x->proto.storage)
      air_mask_set(t->null_occ, x->base);
   return x;
}

static nir_def *air_heap_index(struct air_tr *t, nir_def *slot, enum glsl_sampler_dim dim, bool array);

/* a handle loaded from an array<texture, N> argument: element ptr->def */
static struct air_val *
air_texarray_load(struct air_tr *t, struct air_val *ptr)
{
   nir_builder *b = &t->b;
   struct air_texarray *x = ptr->res;
   struct air_val *v = air_make(t, NULL, AIR_TEXTURE, 1);
   if (x->absent) {
      struct air_texture *a = rzalloc(t->mem, struct air_texture);
      a->absent = true;
      a->index = x->base;
      v->res = a;
      return v;
   }
   if (nir_src_is_const(nir_src_for_ssa(ptr->def))) {
      /* the translator clamps an index past the array to its last element */
      const unsigned k = (unsigned)MIN2(nir_src_as_uint(nir_src_for_ssa(ptr->def)), (uint64_t)x->count - 1);
      if (!x->elems[k]) {
         struct air_arg e = x->arg;
         e.location = x->base + k;
         x->elems[k] = air_bind_texture(t, &e, x->param);
      }
      v->res = x->elems[k];
      return v;
   }
   if (!(t->req->flags & NVMTL_AIR_NIR_HEAP))
      unsupported(t, "an element of an array of textures chosen at run time, without the bindless heap (NVMTL_AIR_NIR_HEAP)");
   if ((x->proto.storage || x->proto.dim == GLSL_SAMPLER_DIM_BUF) && !(t->req->flags & NVMTL_AIR_NIR_ARGBUF))
      unsupported(t, "an element of %s chosen at run time, without the heap's storage images and texel buffers "
                  "(NVMTL_AIR_NIR_ARGBUF)", x->proto.dim == GLSL_SAMPLER_DIM_BUF ? "an array of texture_buffers" :
                  "a written array of textures");
   if (x->proto.dim == GLSL_SAMPLER_DIM_BUF && !x->heap) {
      /* round 11: a texture_buffer element through the heap's texel buffers at the slot the per-draw table holds for
       * it (the plugin gives a bound texture buffer one), uniform when read and storage when written, as the
       * translator's split_storage_texture_arrays now reads it */
      x->heap = air_heap_var(t, x->proto.storage ? NVMTL_AIR_NIR_HEAP_STEXEL : NVMTL_AIR_NIR_HEAP_UTEXEL, GLSL_SAMPLER_DIM_BUF,
                             false, x->proto.base, false);
      if (x->proto.storage)
         x->heap->data.access = x->proto.access;
   }
   if (x->proto.storage && !x->heap) {
      /* a written element: the storage heap at the same slot, as the translator's split_storage_texture_arrays reads it */
      x->heap = air_heap_var(t, NVMTL_AIR_NIR_HEAP_STORAGE, x->proto.dim, x->proto.array, x->proto.base, false);
      x->heap->data.access = x->proto.access;
   }
   if (!x->heap) {
      const struct glsl_type *et = glsl_texture_type(x->proto.dim, x->proto.array, x->proto.base);
      x->heap = nir_variable_create(t->nir, nir_var_uniform, glsl_array_type(et, 0, 0), "bindless_heap");
      x->heap->data.descriptor_set = NVMTL_AIR_NIR_HEAP_SET;
      x->heap->data.binding = NVMTL_AIR_NIR_HEAP_BINDING;
   }
   nir_def *i = nir_umin(b, nir_u2u32(b, ptr->def), nir_imm_int(b, (int)x->count - 1));
   nir_def *entry = nir_iadd_imm(b, i, NVMTL_AIR_NIR_TABLE_TEXTURE0 + x->base);
   air_table_desc(t);
   nir_deref_instr *d = nir_build_deref_cast(b, t->table, t->table_mode,
                                             glsl_array_type(glsl_uint64_t_type(), NVMTL_AIR_NIR_TABLE_ENTRIES, 8), 0);
   d->cast.align_mul = 16;
   d->cast.align_offset = 0;
   nir_def *word = nir_load_deref_with_access(b, nir_build_deref_array(b, d, entry), ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER);
   struct air_texture *e = rzalloc(t->mem, struct air_texture);
   *e = x->proto;
   e->var = x->heap;
   e->heap_slot = air_heap_index(t, nir_iand_imm(b, nir_u2u32(b, word), NVMTL_AIR_NIR_HEAP_SLOTS - 1), x->proto.dim,
                                 x->proto.array);
   t->heap_textures = true;
   v->res = e;
   return v;
}

static struct air_sampler *
air_bind_sampler(struct air_tr *t, const struct air_arg *a, unsigned i)
{
   struct air_sampler *s = rzalloc(t->mem, struct air_sampler);
   s->absent = air_fc_arg_present(t, a) == 0;
   if (s->absent)
      return s;
   if (a->location >= 16)
      unsupported(t, "sampler argument %u has no sampler index below 16", i);
   s->slot = (unsigned)a->location;
   t->sampler_args |= 1u << s->slot;
   /* the state the pipeline is bound with, when the request gives it (a pixel-coordinate sampler's variant) */
   if ((t->req->flags & NVMTL_AIR_NIR_SAMPLER_STATES) &&
       t->req->size >= offsetof(struct nvmtl_air_nir_request, sampler_state_words) + sizeof t->req->sampler_state_words) {
      for (uint32_t k = 0; k < t->req->sampler_state_count && t->req->sampler_state_slots && t->req->sampler_state_words; k++) {
         if (t->req->sampler_state_slots[k] != s->slot)
            continue;
         s->given = true;
         s->words[0] = t->req->sampler_state_words[2 * k];
         s->words[1] = t->req->sampler_state_words[2 * k + 1];
      }
   }
   return s;
}

/* a sampler whose state is known here (a constexpr one, or an argument one the request gives) has pixel coordinates */
static bool
air_sampler_pixel(const struct air_sampler *s)
{
   return (s->is_static || s->given) && ((s->words[0] >> 15) & 1);
}

/* The order of __air_sampler_state globals the translator's reflection takes (meta::static_sampler_name_order): the
 * numbers after the prefix, then the name. */
static int
air_sampler_name_cmp(const void *pa, const void *pb)
{
   const char *a = air_name(*(LLVMValueRef const *)pa, NULL), *b = air_name(*(LLVMValueRef const *)pb, NULL);
   const char *prefix = "__air_sampler_state";
   const char *x = strncmp(a, prefix, strlen(prefix)) ? "" : a + strlen(prefix);
   const char *y = strncmp(b, prefix, strlen(prefix)) ? "" : b + strlen(prefix);
   for (;;) {
      while (*x == '.')
         x++;
      while (*y == '.')
         y++;
      if (!*x || !*y)
         return *x ? 1 : *y ? -1 : strcmp(a, b);
      char *ex, *ey;
      unsigned long long u = strtoull(x, &ex, 10), v = strtoull(y, &ey, 10);
      if (ex == x)
         u = ~0ull;
      if (ey == y)
         v = ~0ull;
      if (u != v)
         return u < v ? -1 : 1;
      x = ex == x ? x + strcspn(x, ".") : ex;
      y = ey == y ? y + strcspn(y, ".") : ey;
   }
}

/* Every constexpr sampler of !air.sampler_states takes the first sampler slot no [[sampler(n)]] argument takes, in the
 * translator's order, used or not, as its reflection gives them to the plugin (reflect::add_static_samplers). */
static void
air_assign_static_samplers(struct air_tr *t)
{
   unsigned n = L.LLVMGetNamedMetadataNumOperands(t->module, "air.sampler_states");
   if (!n)
      return;
   LLVMValueRef *nodes = rzalloc_array(t->mem, LLVMValueRef, n);
   L.LLVMGetNamedMetadataOperands(t->module, "air.sampler_states", nodes);
   LLVMValueRef *globals = rzalloc_array(t->mem, LLVMValueRef, n);
   unsigned count = 0;
   for (unsigned i = 0; i < n; i++) {
      LLVMValueRef *ops;
      unsigned k = air_md_operands(nodes[i], &ops, t->mem);
      LLVMValueRef g = k >= 2 ? ops[1] : NULL;
      while (g && L.LLVMIsAConstantExpr(g))
         g = L.LLVMGetOperand(g, 0);
      if (!g || !L.LLVMIsAGlobalVariable(g))
         unsupported(t, "an air.sampler_state without its global");
      globals[count++] = g;
   }
   qsort(globals, count, sizeof *globals, air_sampler_name_cmp);
   uint32_t taken = t->sampler_args;
   /* round 19: and the argument buffers' embedded samplers (and a sampled embedded texture past 127, at 160), which the
    * translator's reflection binds before it places these (append_embedded_resources, then add_static_samplers) */
   util_dynarray_foreach(&t->ab_samps, struct air_ab_samp, e)
      if (e->syn < 32)
         taken |= 1u << e->syn;
   util_dynarray_foreach(&t->ab_texs, struct air_ab_tex, e)
      if (!e->writable && e->syn >= 128)
         taken |= 1u;
   for (unsigned i = 0; i < count; i++) {
      unsigned slot = 0;
      while (slot < 32 && (taken & (1u << slot)))
         slot++;
      if (slot >= 32)
         unsupported(t, "more constexpr samplers than the sampler band holds");
      taken |= 1u << slot;
      struct air_sampler *s = rzalloc(t->mem, struct air_sampler);
      s->slot = slot;
      s->is_static = true;
      s->global = globals[i];
      LLVMValueRef init = L.LLVMGetInitializer(globals[i]);
      /* an older module's state is one i64, not [2 x i64]: its second word is 0, as the translator reads it (LLVM's
       * aggregate element of a scalar is not 0) */
      if (init && L.LLVMIsAConstantInt(init)) {
         s->words[0] = L.LLVMConstIntGetZExtValue(init);
         init = NULL;
      }
      for (unsigned w = 0; w < 2 && init; w++) {
         LLVMValueRef e = L.LLVMGetAggregateElement(init, w);
         if (e && L.LLVMIsAConstantInt(e))
            s->words[w] = L.LLVMConstIntGetZExtValue(e);
      }
      util_dynarray_append(&t->statics, s);
      struct air_val *v = air_make(t, NULL, AIR_SAMPLER, 1);
      v->res = s;
      _mesa_hash_table_insert(t->globals, globals[i], v);
   }
}

static nir_variable *air_heap_var(struct air_tr *t, unsigned binding, enum glsl_sampler_dim dim, bool array,
                                  enum glsl_base_type base, bool shadow);

static nir_deref_instr *
air_sampler_deref(struct air_tr *t, struct air_sampler *s, bool shadow)
{
   nir_variable **var = shadow ? &s->shadow_var : &s->var;
   if (s->heap_slot)
      return nir_build_deref_array(&t->b, nir_build_deref_var(&t->b, air_heap_var(t, NVMTL_AIR_NIR_HEAP_SAMPLERS,
                                                                                    GLSL_SAMPLER_DIM_2D, false,
                                                                                    GLSL_TYPE_FLOAT, shadow)),
                                   s->heap_slot);
   if (s->read_sampler)
      unsupported(t, "a sample through the read sampler");
   if (s->absent)
      unsupported(t, "a sampler a function constant leaves out is used");
   if (s->is_static || s->given) {
      uint64_t w = s->words[0];
      if (((w >> 9) & 3) == 2 || ((w >> 11) & 3) == 2)
         unsupported(t, "a %s sampler with bicubic filtering", s->is_static ? "constexpr" : "bound");
      if (((w >> 58) & 3) != 0)
         unsupported(t, "a %s sampler with min/max reduction", s->is_static ? "constexpr" : "bound");
   }
   if (!*var) {
      *var = nir_variable_create(t->nir, nir_var_uniform, shadow ? glsl_bare_shadow_sampler_type() : glsl_bare_sampler_type(),
                                 s->is_static ? "constexpr_sampler" : "sampler");
      (*var)->data.descriptor_set = t->set;
      (*var)->data.binding = 160 + s->slot;
   }
   t->sampler_mask |= 1u << s->slot;
   return nir_build_deref_var(&t->b, *var);
}

static nir_deref_instr *
air_texture_deref(struct air_tr *t, struct air_texture *x)
{
   if (x->absent)
      unsupported(t, "texture %u, which a function constant leaves out, is used", x->index);
   if (x->heap_slot)
      return nir_build_deref_array(&t->b, nir_build_deref_var(&t->b, x->var), x->heap_slot);
   if (x->storage) {
      air_mask_set(t->storage_mask, x->index);
      if (x->dim == GLSL_SAMPLER_DIM_BUF)
         air_mask_set(t->stexbuf_mask, x->index);
   } else {
      air_mask_set(t->texture_mask, x->index);
      if (x->dim == GLSL_SAMPLER_DIM_BUF)
         air_mask_set(t->texbuf_mask, x->index);
   }
   return nir_build_deref_var(&t->b, x->var);
}

/* ---- handles in memory (version 7, NVMTL_AIR_NIR_ARGBUF): argument buffers ----
 *
 * A texture or sampler an argument buffer holds is its gpuResourceID (the plugin's NVMTLEmbedded.m): a texture's low
 * 17 bits its slot in the bindless heap, a sampler's low word its slot among the heap's samplers. The translator reads
 * it where the shader loads it (the low word, unguarded) and indexes the heap with it, non-uniform
 * (native/emitter/body/core_inst.rs, passes/stage_input register_embedded_textures), except for a written texture that
 * is one field (not an array) of an argument buffer bound directly, at an offset it knows, which is the embedded
 * binding 480 + its synthetic index the plugin binds per draw from the buffer's CPU copy, and a sampler such a field
 * when its first attempt translates the module (every sampler read from memory is one): 160 + its synthetic index.
 * The shape of a texture read so is its call's (air.<op>_<texture|depth>_<shape>[.<u|s>].<type>); it is written or
 * read-written when a read or write of it says so (its access operand 2 or 3), and then a storage image. */

/* the heap's variable of a binding and shape: one per distinct image type, as the translator's bindless_heap_var */
static nir_variable *
air_heap_var(struct air_tr *t, unsigned binding, enum glsl_sampler_dim dim, bool array, enum glsl_base_type base, bool shadow)
{
   if (binding == NVMTL_AIR_NIR_HEAP_SAMPLERS) {
      dim = GLSL_SAMPLER_DIM_2D;
      array = false;
      base = GLSL_TYPE_FLOAT;
   } else
      shadow = false;
   util_dynarray_foreach(&t->heap_vars, struct air_heap_var, h) {
      if (h->binding == binding && h->dim == dim && h->array == array && h->base == base && h->shadow == shadow)
         return h->var;
   }
   const bool image = binding == NVMTL_AIR_NIR_HEAP_STORAGE || binding == NVMTL_AIR_NIR_HEAP_STEXEL;
   const struct glsl_type *et = binding == NVMTL_AIR_NIR_HEAP_SAMPLERS ?
                                   (shadow ? glsl_bare_shadow_sampler_type() : glsl_bare_sampler_type()) :
                                image ? glsl_image_type(dim, array, base) : glsl_texture_type(dim, array, base);
   nir_variable *v = nir_variable_create(t->nir, image ? nir_var_image : nir_var_uniform, glsl_array_type(et, 0, 0),
                                         "bindless_heap");
   v->data.descriptor_set = NVMTL_AIR_NIR_HEAP_SET;
   v->data.binding = binding;
   if (image)
      v->data.image.format = PIPE_FORMAT_NONE;
   struct air_heap_var h = { binding, dim, array, shadow, base, v };
   util_dynarray_append(&t->heap_vars, h);
   t->heap_textures = true;
   return v;
}

/* A heap index as every heap access of the translator's takes it with the typed dummies (dummy_slots.rs
 * dummy_slot_for): 0 is the reserved dummy of the image's shape; a texel buffer keeps 0 */
static nir_def *
air_heap_index(struct air_tr *t, nir_def *slot, enum glsl_sampler_dim dim, bool array)
{
   if (!(t->req->flags & NVMTL_AIR_NIR_TYPED_DUMMIES))
      return slot;
   unsigned dummy;
   switch (dim) {
   case GLSL_SAMPLER_DIM_1D: dummy = 1; break;
   case GLSL_SAMPLER_DIM_2D: case GLSL_SAMPLER_DIM_MS: dummy = array ? 2 : 1; break;
   case GLSL_SAMPLER_DIM_3D: dummy = 3; break;
   case GLSL_SAMPLER_DIM_CUBE: dummy = array ? 5 : 4; break;
   default: return slot;
   }
   return nir_bcsel(&t->b, nir_ieq_imm(&t->b, slot, 0), nir_imm_int(&t->b, (int)dummy), slot);
}

/* Round 20 (NVMTL_AIR_NIR_LEVEL_VIEWS): a write at a level other than 0 (neither the constant 0 nor undefined, which is
 * Metal's default level) to a storage texture argument [[texture(n)]] writes the storage heap's element (set 2,
 * binding NVMTL_AIR_NIR_HEAP_STORAGE, of the texture's image type) that the per-draw table's entry
 * NVMTL_AIR_NIR_TABLE_TEXTURE0 + n names for that level, as the translator's images::storage_level_image: lo and hi
 * the entry's low and high 32 bits, level 0 at lo & (slots - 1) (that slot's storage descriptor is the bound storage
 * view, as a written texture array's element reads it), level L >= 1 at (hi & (slots - 1)) + L - 1 while L - 1 <
 * hi >> 24 (the levels after the first the plugin made views of), any other at 0 (the typed dummy: the write is
 * dropped), the level zero-extended to 32 bits, read non-uniform as every heap access here. NULL for a write at level
 * 0. Refused without the flag, and for another texture (an array's element, an argument buffer's), which the
 * translator writes at the bound view's first level whatever the level. */
static bool air_is_zero(LLVMValueRef v);
static nir_def *air_int32(struct air_tr *t, LLVMValueRef v);

/* a [[texture(n)]] argument's own texture (air_texture.arg) */
static void
air_texture_mark_arg(void *x)
{
   ((struct air_texture *)x)->arg = true;
}

static struct air_texture *
air_level_texture(struct air_tr *t, struct air_texture *x, LLVMValueRef lodv)
{
   if (!lodv || air_is_zero(lodv) || L.LLVMIsAUndefValue(lodv))
      return NULL;
   const uint32_t need = NVMTL_AIR_NIR_LEVEL_VIEWS | NVMTL_AIR_NIR_HEAP | NVMTL_AIR_NIR_ARGBUF;
   if ((t->req->flags & need) != need)
      unsupported(t, "a write to a level other than 0 of a storage texture (without the plugin's level views, "
                     "NVMTL_AIR_NIR_LEVEL_VIEWS)");
   if (!x->arg || x->heap_slot || x->absent || x->null || x->index >= 128)
      unsupported(t, "a write to a level other than 0 of a storage texture that is not a [[texture(n)]] argument (the "
                     "translator writes the bound view's first level)");
   nir_builder *b = &t->b;
   nir_def *level = air_int32(t, lodv);
   if (level->num_components != 1)
      unsupported(t, "a texture write whose level has %u components", level->num_components);
   air_table_desc(t);
   nir_deref_instr *d = nir_build_deref_cast(b, t->table, t->table_mode,
                                             glsl_array_type(glsl_uint64_t_type(), NVMTL_AIR_NIR_TABLE_ENTRIES, 8), 0);
   d->cast.align_mul = 16;
   d->cast.align_offset = 0;
   nir_def *word = nir_load_deref_with_access(b, nir_build_deref_array_imm(b, d, NVMTL_AIR_NIR_TABLE_TEXTURE0 + x->index),
                                              ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER);
   nir_def *lo = nir_u2u32(b, word), *hi = nir_u2u32(b, nir_ushr_imm(b, word, 32));
   nir_def *first = nir_iand_imm(b, lo, NVMTL_AIR_NIR_HEAP_SLOTS - 1);
   nir_def *after = nir_iand_imm(b, hi, NVMTL_AIR_NIR_HEAP_SLOTS - 1);
   nir_def *count = nir_ushr_imm(b, hi, 24);
   nir_def *above = nir_iadd_imm(b, level, -1);
   nir_def *later = nir_bcsel(b, nir_ult(b, above, count), nir_iadd(b, after, above), nir_imm_int(b, 0));
   nir_def *slot = nir_bcsel(b, nir_ieq_imm(b, level, 0), first, later);
   struct air_texture *e = rzalloc(t->mem, struct air_texture);
   *e = *x;
   e->var = air_heap_var(t, NVMTL_AIR_NIR_HEAP_STORAGE, x->dim, x->array, x->base, false);
   e->var->data.access = x->access;
   e->heap_slot = air_heap_index(t, slot, x->dim, x->array);
   /* the texture's own binding stays declared, as the translator's module keeps it */
   air_mask_set(t->storage_mask, x->index);
   return e;
}

/* the access operand (the last) of an air.read_texture_* / air.write_texture_* call: 2 write, 3 read_write */
static bool
air_call_writes(LLVMValueRef call, const char *name)
{
   if (air_starts(name, "air.write_texture_"))
      return true;
   if (!air_starts(name, "air.read_texture_"))
      return false;
   const unsigned n = L.LLVMGetNumArgOperands(call);
   LLVMValueRef a = n ? L.LLVMGetOperand(call, n - 1) : NULL;
   const uint64_t access = a && L.LLVMIsAConstantInt(a) ? L.LLVMConstIntGetZExtValue(a) : 0;
   return access == 2 || access == 3;
}

/* whether a texture handle the value v is read as storage: a read or write of it (through casts) says so */
static bool
air_handle_written(struct air_tr *t, LLVMValueRef v, unsigned depth)
{
   for (LLVMUseRef u = L.LLVMGetFirstUse(v); u && depth < 8; u = L.LLVMGetNextUse(u)) {
      LLVMValueRef user = L.LLVMGetUser(u);
      const int op = L.LLVMIsAConstantExpr(user) ? L.LLVMGetConstOpcode(user) : L.LLVMGetInstructionOpcode(user);
      if (op == OP_BITCAST || op == OP_ADDRSPACECAST) {
         if (air_handle_written(t, user, depth + 1))
            return true;
      } else if (op == OP_CALL) {
         LLVMValueRef callee = L.LLVMGetCalledValue(user);
         if (callee && L.LLVMIsAFunction(callee) && L.LLVMGetNumArgOperands(user) && L.LLVMGetOperand(user, 0) == v &&
             air_call_writes(user, air_name(callee, NULL)))
            return true;
      }
   }
   return false;
}

/* the embedded texture the translator gives the field param, offset off, or NULL */
static struct air_ab_tex *
air_ab_tex_at(struct air_tr *t, unsigned param1, uint32_t off)
{
   if (!param1)
      return NULL;
   util_dynarray_foreach(&t->ab_texs, struct air_ab_tex, e) {
      if (e->param + 1 == param1 && e->field_offset == off)
         return e;
   }
   return NULL;
}

static struct air_ab_samp *
air_ab_samp_at(struct air_tr *t, unsigned param1, uint32_t off)
{
   if (!param1)
      return NULL;
   util_dynarray_foreach(&t->ab_samps, struct air_ab_samp, e) {
      if (e->param + 1 == param1 && e->field_offset == off)
         return e;
   }
   return NULL;
}

/* A texture call's texture loaded from memory: its shape from the call, its slot from the handle's low word, or the
 * embedded binding of a written field */
static struct air_texture *
air_handle_texture(struct air_tr *t, LLVMValueRef lv, struct air_val *h, const char *name)
{
   static const struct { const char *name; enum glsl_sampler_dim dim; bool array; } shapes[] = {
      { "1d_array", GLSL_SAMPLER_DIM_1D, true }, { "1d", GLSL_SAMPLER_DIM_1D, false },
      { "2d_ms_array", GLSL_SAMPLER_DIM_MS, true }, { "2d_ms", GLSL_SAMPLER_DIM_MS, false },
      { "2d_array", GLSL_SAMPLER_DIM_2D, true }, { "2d", GLSL_SAMPLER_DIM_2D, false },
      { "3d", GLSL_SAMPLER_DIM_3D, false }, { "cube_array", GLSL_SAMPLER_DIM_CUBE, true },
      { "cube", GLSL_SAMPLER_DIM_CUBE, false }, { "buffer_1d", GLSL_SAMPLER_DIM_BUF, false },
   };
   const char *k = strstr(name, "_texture_");
   bool depth = false;
   if (!k) {
      k = strstr(name, "_depth_");
      depth = k != NULL;
   }
   if (!k)
      unsupported(t, "the texture call %s on a handle read from memory", name);
   k = strchr(k + 1, '_') + 1;
   struct air_texture x = { 0 };
   unsigned i;
   for (i = 0; i < ARRAY_SIZE(shapes); i++) {
      const size_t n = strlen(shapes[i].name);
      if (!strncmp(k, shapes[i].name, n) && (k[n] == '.' || k[n] == 0)) {
         x.dim = shapes[i].dim;
         x.array = shapes[i].array;
         break;
      }
   }
   if (i == ARRAY_SIZE(shapes))
      unsupported(t, "the texture call %s on a handle read from memory", name);
   x.depth = depth;
   x.base = strstr(k, ".u.") ? GLSL_TYPE_UINT : strstr(k, ".s.") ? GLSL_TYPE_INT : GLSL_TYPE_FLOAT;
   x.storage = air_handle_written(t, lv, 0);
   x.index = 0;
   x.type_name = name;
   if (x.dim == GLSL_SAMPLER_DIM_MS && (x.depth || x.storage))
      unsupported(t, "a multisampled texture read from memory that is a depth texture or written");
   if (x.storage && (x.dim == GLSL_SAMPLER_DIM_CUBE || x.depth))
      unsupported(t, "a written cube or depth texture read from memory (the translator writes it through a 2D-array view)");
   struct air_texture *r = rzalloc(t->mem, struct air_texture);
   *r = x;
   struct air_ab_tex *e = air_ab_tex_at(t, h->from_param, h->from_off);
   if (x.storage && e && e->writable && !e->have_len) {
      /* the translator's embedded binding: the plugin binds the field's texture there per draw */
      if (e->syn >= 128)
         unsupported(t, "an embedded texture with synthetic index %u", e->syn);
      if (!e->var) {
         e->var = nir_variable_create(t->nir, nir_var_image, glsl_image_type(x.dim, x.array, x.base), "embedded_texture");
         e->var->data.descriptor_set = t->set;
         e->var->data.binding = 480 + e->syn;
         e->var->data.image.format = PIPE_FORMAT_NONE;
      }
      r->var = e->var;
      r->index = e->syn;
      return r;
   }
   if (x.dim == GLSL_SAMPLER_DIM_BUF && e && e->have_len)
      unsupported(t, "an element of an array of texture_buffers in an argument buffer (the translator's is a descriptor "
                  "array the plugin's bindings do not hold)");
   const unsigned binding = x.storage ? (x.dim == GLSL_SAMPLER_DIM_BUF ? NVMTL_AIR_NIR_HEAP_STEXEL : NVMTL_AIR_NIR_HEAP_STORAGE)
                                      : (x.dim == GLSL_SAMPLER_DIM_BUF ? NVMTL_AIR_NIR_HEAP_UTEXEL : NVMTL_AIR_NIR_HEAP_BINDING);
   r->var = air_heap_var(t, binding, x.dim, x.array, x.base, false);
   r->heap_slot = air_heap_index(t, nir_iand_imm(&t->b, h->hword, NVMTL_AIR_NIR_HEAP_SLOTS - 1), x.dim, x.array);
   return r;
}

/* A sample's sampler loaded from memory: the heap's sampler at its low word, or the embedded binding of the field
 * the translator's first attempt binds per draw */
static struct air_sampler *
air_handle_sampler(struct air_tr *t, struct air_val *h)
{
   struct air_sampler *s = rzalloc(t->mem, struct air_sampler);
   struct air_ab_samp *e = t->ab_samplers_per_draw ? air_ab_samp_at(t, h->from_param, h->from_off) : NULL;
   if (e) {
      if (e->syn >= 32)
         unsupported(t, "an embedded sampler with synthetic index %u", e->syn);
      s->slot = e->syn;
      e->per_draw = true;   /* the reflection's air_nir_per_draw says so */
      return s;
   }
   s->heap_slot = nir_iand_imm(&t->b, h->hword, NVMTL_AIR_NIR_SAMPLER_SLOTS - 1);
   return s;
}

static unsigned
air_spatial(const struct air_texture *x)
{
   switch (x->dim) {
   case GLSL_SAMPLER_DIM_1D: case GLSL_SAMPLER_DIM_BUF: return 1;
   case GLSL_SAMPLER_DIM_3D: case GLSL_SAMPLER_DIM_CUBE: return 3;
   default: return 2;
   }
}

static nir_alu_type
air_tex_type(const struct air_texture *x)
{
   return x->base == GLSL_TYPE_UINT ? nir_type_uint32 : x->base == GLSL_TYPE_INT ? nir_type_int32 : nir_type_float32;
}

struct air_tex_srcs {
   nir_def *coord, *lod, *bias, *comparator, *ddx, *ddy, *offset, *ms_index, *min_lod;
   nir_deref_instr *texture, *sampler;
   bool sampler_heap;            /* the sampler is the heap's (non-uniform, as the translator's heap accesses) */
};

static nir_def *
air_build_tex(struct air_tr *t, nir_texop op, const struct air_texture *x, const struct air_tex_srcs *in, int component)
{
   nir_builder *b = &t->b;
   nir_tex_src srcs[8];
   unsigned n = 0;
   srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_texture_deref, &in->texture->def);
   if (in->sampler)
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_sampler_deref, &in->sampler->def);
   if (in->coord)
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_coord, in->coord);
   if (in->lod)
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_lod, in->lod);
   if (in->bias)
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_bias, in->bias);
   if (in->comparator)
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_comparator, in->comparator);
   if (in->ddx) {
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_ddx, in->ddx);
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_ddy, in->ddy);
   }
   if (in->offset)
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_offset, in->offset);
   if (in->ms_index)
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_ms_index, in->ms_index);
   if (in->min_lod)
      srcs[n++] = nir_tex_src_for_ssa(nir_tex_src_min_lod, in->min_lod);
   nir_tex_instr *tex = nir_tex_instr_create(b->shader, n);
   tex->op = op;
   tex->sampler_dim = x->dim;
   tex->is_array = x->array;
   tex->texture_non_uniform = x->heap_slot != NULL;   /* the translator's heap accesses are NonUniform */
   tex->sampler_non_uniform = in->sampler_heap;
   tex->is_shadow = in->comparator != NULL;
   tex->is_new_style_shadow = in->comparator != NULL;
   const bool int_query = op == nir_texop_txs || op == nir_texop_query_levels || op == nir_texop_texture_samples;
   tex->dest_type = int_query ? nir_type_int32 : air_tex_type(x);
   if (x->depth && !int_query)
      tex->dest_type = nir_type_float32;
   tex->component = component > 0 ? (unsigned)component : 0;
   tex->coord_components = in->coord ? in->coord->num_components : 0;
   memcpy(tex->src, srcs, n * sizeof *srcs);
   nir_def_init(&tex->instr, &tex->def, nir_tex_instr_dest_size(tex), 32);
   nir_builder_instr_insert(b, &tex->instr);
   return &tex->def;
}

static bool
air_is_int(LLVMValueRef v)
{
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   if (L.LLVMGetTypeKind(ty) == TY_VECTOR)
      ty = L.LLVMGetElementType(ty);
   return L.LLVMGetTypeKind(ty) == TY_INTEGER;
}

static bool
air_is_bool(LLVMValueRef v)
{
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   return L.LLVMGetTypeKind(ty) == TY_INTEGER && L.LLVMGetIntTypeWidth(ty) == 1;
}

static bool
air_is_float_scalar(LLVMValueRef v)
{
   int k = L.LLVMGetTypeKind(L.LLVMTypeOf(v));
   return k == TY_FLOAT || k == TY_HALF;
}

static bool
air_is_zero(LLVMValueRef v)
{
   if (L.LLVMIsAConstantAggregateZero(v))
      return true;
   if (L.LLVMIsAConstantInt(v))
      return L.LLVMConstIntGetZExtValue(v) == 0;
   if (L.LLVMIsAConstantFP(v)) {
      int loses;
      return L.LLVMConstRealGetDouble(v, &loses) == 0.0;
   }
   return false;
}

static nir_def *
air_int32(struct air_tr *t, LLVMValueRef v)
{
   nir_def *d = air_def(t, v);
   return d->bit_size == 32 ? d : nir_u2u32(&t->b, d);
}

static nir_def *
air_append(nir_builder *b, nir_def *v, nir_def *last)
{
   nir_def *c[NIR_MAX_VEC_COMPONENTS];
   for (unsigned i = 0; i < v->num_components; i++)
      c[i] = nir_channel(b, v, i);
   c[v->num_components] = last;
   return nir_vec(b, c, v->num_components + 1);
}

static nir_def *
air_pad4(nir_builder *b, nir_def *v)
{
   nir_def *c[4];
   for (unsigned i = 0; i < 4; i++)
      c[i] = i < v->num_components ? nir_channel(b, v, i) : nir_imm_int(b, 0);
   return nir_vec(b, c, 4);
}

/* What a texture call returns: {<4 x T>, i8} (the i8, residency, is 0 here) or the color itself; the color narrowed to
 * the call's component type (half, short) and its width (a depth sample is one float). */
static struct air_val *
air_texel_result(struct air_tr *t, LLVMValueRef call, nir_def *color)
{
   nir_builder *b = &t->b;
   LLVMTypeRef rty = L.LLVMTypeOf(call);
   LLVMTypeRef cty = L.LLVMGetTypeKind(rty) == TY_STRUCT ? L.LLVMStructGetTypeAtIndex(rty, 0) : rty;
   struct air_type ct = air_type_of(t, cty);
   if (ct.components < color->num_components)
      color = nir_trim_vector(b, color, ct.components);
   else if (ct.components > color->num_components)
      unsupported(t, "a texture call giving %u components", ct.components);
   if (ct.bits != color->bit_size)
      color = ct.is_float ? nir_f2fN(b, color, ct.bits) : nir_u2uN(b, color, ct.bits);
   struct air_val *c = air_make(t, color, AIR_VALUE, 0);
   if (L.LLVMGetTypeKind(rty) != TY_STRUCT)
      return c;
   unsigned n = L.LLVMCountStructElementTypes(rty);
   struct air_val *r = air_aggregate(t, n);
   r->elems[0] = c;
   for (unsigned i = 1; i < n; i++) {
      struct air_type et = air_type_of(t, L.LLVMStructGetTypeAtIndex(rty, i));
      r->elems[i] = air_make(t, nir_imm_intN_t(&t->top, 0, et.bits), AIR_VALUE, 0);
   }
   return r;
}

/* a handle loaded from memory, with argument buffers translated */
static bool
air_is_handle(struct air_tr *t, const struct air_val *x)
{
   return x->kind == AIR_GLOBAL && x->hword && (t->req->flags & NVMTL_AIR_NIR_ARGBUF);
}

static struct air_texture *
air_texture_of(struct air_tr *t, LLVMValueRef v, const char *name)
{
   struct air_val *x = air_get(t, v);
   if (air_is_handle(t, x)) {
      if (!x->res)
         x->res = air_handle_texture(t, v, x, name);
      return x->res;
   }
   if (x->kind != AIR_TEXTURE)
      unsupported(t, "a texture call on a value that is not a texture argument");
   return x->res;
}

static struct air_sampler *
air_sampler_of(struct air_tr *t, LLVMValueRef v)
{
   struct air_val *x = air_get(t, v);
   if (air_is_handle(t, x)) {
      if (!x->res)
         x->res = air_handle_sampler(t, x);
      return x->res;
   }
   if (x->kind != AIR_SAMPLER)
      unsupported(t, "a sample through a value that is not a sampler");
   return x->res;
}

/* The texture calls: true when name is one (and *out its result). */
/* ---- pixel-coordinate samples, as the translator lowers them (round 9) --------------------------------------------- */

/* reflect::StaticSamplerState::from_air_words and validate_lowering, for a pixel-coordinate sampler: the translator
 * refuses one it cannot emulate exactly */
static void
air_pixel_validate(struct air_tr *t, const struct air_sampler *s)
{
   const uint64_t w = s->words[0];
   const unsigned border = (w >> 56) & 3, reduction = (w >> 58) & 3, mip = (w >> 13) & 3;
   const unsigned min = (w >> 11) & 3, mag = (w >> 9) & 3;
   if (border == 3 || reduction == 3 || mip == 3 || min == 3 || mag == 3 || ((w >> 0) & 7) > 3 || ((w >> 3) & 7) > 3 ||
       ((w >> 6) & 7) > 3)
      unsupported(t, "a pixel-coordinate sampler with a state word the translator does not decode");
   if (min != mag)
      unsupported(t, "a pixel-coordinate sampler with mixed min and mag filters");
   if (mip == 2)
      unsupported(t, "a pixel-coordinate sampler with linear mip filtering");
   if (((w >> 20) & 0xf) != 0)
      unsupported(t, "a pixel-coordinate sampler with anisotropy");
   if (_mesa_half_to_float((uint16_t)(s->words[1] & 0xffff)) != 0.0f)
      unsupported(t, "a pixel-coordinate sampler with an LOD bias");
   if (_mesa_half_to_float((uint16_t)((w >> 24) & 0xffff)) != 0.0f)
      unsupported(t, "a pixel-coordinate sampler with a minimum LOD clamp");
   if (reduction != 0)
      unsupported(t, "a pixel-coordinate sampler with a min/max reduction");
   if (border != 0 && (((w >> 0) & 7) == 0 || ((w >> 3) & 7) == 0 || ((w >> 6) & 7) == 0))
      unsupported(t, "a pixel-coordinate sampler clamping to a border other than transparent black");
}

/* the address mode of an axis (0 clamp to zero or border, 1 clamp to edge, 2 repeat, 3 mirrored repeat) and whether
 * it reads zero outside (clamp to zero, a transparent-black border) */
static unsigned air_pixel_mode(const struct air_sampler *s, unsigned axis) { return (s->words[0] >> (3 * axis)) & 7; }
static bool air_pixel_zero(const struct air_sampler *s, unsigned axis)
{
   return air_pixel_mode(s, axis) == 0 && ((s->words[0] >> 56) & 3) == 0;
}

/* sample.rs clamp_pixel_coord_component_finite: a coordinate kept finite, NaN to the low end (NClamp), and for the
 * periodic modes wrapped into one period */
static nir_def *
air_pixel_finite(nir_builder *b, nir_def *c, nir_def *size_u, unsigned mode)
{
   nir_def *size_f = nir_u2f32(b, size_u);
   const uint32_t save = b->fp_math_ctrl;
   if (mode != 2 && mode != 3) {
      nir_def *hi = nir_fadd(b, size_f, nir_imm_float(b, 9.0f));
      b->fp_math_ctrl |= nir_fp_preserve_nan | nir_fp_preserve_inf;
      nir_def *r = nir_fclamp(b, c, nir_imm_float(b, -9.0f), hi);
      b->fp_math_ctrl = save;
      return r;
   }
   nir_def *period = mode == 2 ? size_f : nir_fmul(b, size_f, nir_imm_float(b, 2.0f));
   b->fp_math_ctrl |= nir_fp_preserve_nan | nir_fp_preserve_inf;
   nir_def *finite = nir_fclamp(b, c, nir_imm_float(b, -4194304.0f), nir_imm_float(b, 4194304.0f));
   b->fp_math_ctrl = save;
   nir_def *whole = nir_ffloor(b, nir_fdiv(b, finite, period));
   return nir_fsub(b, finite, nir_fmul(b, period, whole));
}

/* fetch_coord.rs build_pixel_fetch_coord_from_signed_components: integer texel coordinates addressed by the
 * sampler's modes, the layer clamped to the last; *in_bounds (or NULL) for the axes that read zero outside */
static nir_def *
air_pixel_address(nir_builder *b, const struct air_sampler *s, nir_def *const *ci, unsigned spatial, nir_def *size,
                  nir_def *layer_u, nir_def **in_bounds)
{
   nir_def *comps[4];
   *in_bounds = NULL;
   for (unsigned i = 0; i < spatial; i++) {
      nir_def *c = ci[i];
      nir_def *below = nir_ilt_imm(b, c, 0);
      nir_def *nonneg = nir_bcsel(b, below, nir_imm_int(b, 0), c);
      nir_def *sz = spatial == 1 && !layer_u ? size : nir_channel(b, size, i);
      nir_def *max = nir_iadd_imm(b, sz, -1);
      nir_def *above = nir_ilt(b, max, nonneg);
      nir_def *clamped = nir_bcsel(b, above, max, nonneg);
      const unsigned mode = air_pixel_mode(s, i);
      if (mode == 2) {
         comps[i] = nir_imod(b, c, sz);
      } else if (mode == 3) {
         nir_def *period = nir_imul(b, sz, nir_imm_int(b, 2));
         nir_def *phase = nir_imod(b, c, period);
         nir_def *mirrored = nir_isub(b, nir_isub(b, period, nir_imm_int(b, 1)), phase);
         comps[i] = nir_bcsel(b, nir_ige(b, phase, sz), mirrored, phase);
      } else {
         comps[i] = clamped;
      }
      if (air_pixel_zero(s, i)) {
         nir_def *inside = nir_iand(b, nir_inot(b, below), nir_inot(b, above));
         *in_bounds = *in_bounds ? nir_iand(b, *in_bounds, inside) : inside;
      }
   }
   unsigned n = spatial;
   if (layer_u) {
      nir_def *count = nir_channel(b, size, spatial);
      comps[n++] = nir_bcsel(b, nir_ult(b, layer_u, count), layer_u, nir_isub(b, count, nir_imm_int(b, 1)));
   }
   return n == 1 ? comps[0] : nir_vec(b, comps, n);
}

/* a texel fetch at coord and level, zero where the sampler reads zero outside */
static nir_def *
air_pixel_fetch(struct air_tr *t, const struct air_texture *x, nir_deref_instr *tex, nir_def *coord, nir_def *lod_u,
                nir_def *in_bounds)
{
   struct air_tex_srcs f = { .texture = tex, .coord = coord, .lod = lod_u };
   nir_def *color = air_build_tex(t, nir_texop_txf, x, &f, -1);
   if (in_bounds)
      color = nir_bcsel(&t->b, in_bounds, color, nir_imm_zero(&t->b, color->num_components, color->bit_size));
   return color;
}

/* sample.rs lower_pixel_bicubic_sample (round 10): the sixteen texels (four in 1D) around coord - 0.5, each weighted by
 * Catmull-Rom's weights of the fraction on each axis (catmull_rom_weights, the same operations in the same order) and
 * addressed by the sampler's modes, zero outside where it clamps to zero, at the level given (an explicit one truncated,
 * else 0); a normalized coordinate first scaled by the size at that level. A weight of 0 adds nothing (not 0 times the
 * texel, which a NaN or an infinity in it would make NaN). */
static struct air_val *
air_bicubic_sample(struct air_tr *t, LLVMValueRef call, const struct air_texture *x, const struct air_sampler *s,
                   nir_deref_instr *tex, nir_def *coord, nir_def *layer_u, unsigned spatial, nir_def *lod_u, nir_def *offset,
                   nir_def *dyn_offset, bool normalized)
{
   nir_builder *b = &t->b;
   struct air_tex_srcs q = { .texture = tex, .lod = lod_u };
   nir_def *size = air_build_tex(t, nir_texop_txs, x, &q, -1);
   nir_def *base[2], *w[2][4];
   for (unsigned i = 0; i < spatial; i++) {
      nir_def *sz = spatial == 1 && !layer_u ? size : nir_channel(b, size, i);
      nir_def *c = spatial == 1 && coord->num_components == 1 ? coord : nir_channel(b, coord, i);
      if (normalized)
         c = nir_fmul(b, c, nir_u2f32(b, sz));
      nir_def *f = air_pixel_finite(b, c, sz, air_pixel_mode(s, i));
      nir_def *biased = nir_fsub(b, f, nir_imm_float(b, 0.5f));
      nir_def *fl = nir_ffloor(b, biased);
      base[i] = nir_f2i32(b, fl);
      if (offset || dyn_offset)
         base[i] = nir_iadd(b, base[i], nir_channel(b, offset ? offset : dyn_offset, i));
      nir_def *u = nir_fsub(b, biased, fl), *u2 = nir_fmul(b, u, u), *u3 = nir_fmul(b, u2, u);
      w[i][0] = nir_fadd(b, nir_fadd(b, nir_fmul_imm(b, u, -0.5), u2), nir_fmul_imm(b, u3, -0.5));
      w[i][1] = nir_fadd(b, nir_fsub(b, nir_imm_float(b, 1.0f), nir_fmul_imm(b, u2, 2.5)), nir_fmul_imm(b, u3, 1.5));
      w[i][2] = nir_fsub(b, nir_fadd(b, nir_fmul_imm(b, u, 0.5), nir_fmul_imm(b, u2, 2.0)), nir_fmul_imm(b, u3, 1.5));
      w[i][3] = nir_fadd(b, nir_fmul_imm(b, u2, -0.5), nir_fmul_imm(b, u3, 0.5));
   }
   nir_def *acc = NULL;
   const unsigned taps = spatial == 1 ? 4 : 16;
   for (unsigned tap = 0; tap < taps; tap++) {
      const unsigned idx[2] = { tap % 4, (tap / 4) % 4 };
      nir_def *ci[2];
      for (unsigned i = 0; i < spatial; i++)
         ci[i] = nir_iadd_imm(b, base[i], (int)idx[i] - 1);
      nir_def *in = NULL;
      nir_def *fc = air_pixel_address(b, s, ci, spatial, size, layer_u, &in);
      nir_def *color = air_pixel_fetch(t, x, tex, fc, lod_u, in);
      if (!acc)
         acc = nir_imm_zero(b, color->num_components, 32);
      nir_def *weight = w[0][idx[0]];
      if (spatial == 2)
         weight = nir_fmul(b, weight, w[1][idx[1]]);
      nir_def *weighted = nir_fmul(b, color, weight);
      acc = nir_fadd(b, acc, nir_bcsel(b, nir_feq(b, weight, nir_imm_float(b, 0.0f)),
                                       nir_imm_zero(b, color->num_components, 32), weighted));
   }
   return air_texel_result(t, call, acc);
}

/* A sample through a pixel-coordinate sampler whose state is known here (constexpr, or given by the request), as the
 * translator lowers it (images/sample.rs, sample_depth.rs, gather.rs, fetch_coord.rs): a linear 2D sample with
 * clamp_to_edge on both axes, no mip filter, level 0 (none outside a fragment function) and no offset through the
 * hardware filter at coord / size; any other linear one of a float texture (1D, 2D, 3D, arrays, every address mode, a
 * level) the four or eight texels blended by their weights; a nearest one, an integer texture's or an array's, the
 * texel at floor(coord) addressed by the sampler's modes; a gather the four texels around coord - 0.5. coord holds
 * the spatial components; layer_u the layer of an array. Returns false for the hardware filter: the caller samples at
 * the coordinate it rewrote. */
static bool
air_pixel_sample(struct air_tr *t, LLVMValueRef call, const char *name, const struct air_texture *x,
                 const struct air_sampler *s, nir_deref_instr *tex, nir_def **coordp, nir_def *layer_u, unsigned spatial,
                 nir_def *lod, bool implicit, nir_def *bias, nir_def *offset, nir_def *dyn_offset, bool gather, int gcomp,
                 bool grad, nir_def *comparator, struct air_val **out)
{
   nir_builder *b = &t->b;
   air_pixel_validate(t, s);
   const uint64_t w = s->words[0];
   const unsigned filter = (w >> 11) & 3, mip = (w >> 13) & 3;
   const bool is_float = x->base == GLSL_TYPE_FLOAT;
   const bool dim123 = x->dim == GLSL_SAMPLER_DIM_1D || x->dim == GLSL_SAMPLER_DIM_2D || x->dim == GLSL_SAMPLER_DIM_3D;
   if (comparator)
      unsupported(t, "a comparison through a pixel-coordinate sampler");
   nir_def *coord = *coordp;
   if (gather) {
      /* gather.rs lower_pixel_gather_2d: level 0, the texels at (0,1), (1,1), (1,0), (0,0) from floor(coord - 0.5) */
      if (x->dim != GLSL_SAMPLER_DIM_2D || x->depth)
         unsupported(t, "a pixel-coordinate gather of a %s", x->type_name ? x->type_name : "texture");
      if (gcomp < 0 || gcomp > 3)
         unsupported(t, "a pixel-coordinate gather of a component not known here");
      nir_def *lod0 = nir_imm_int(b, 0);
      struct air_tex_srcs q = { .texture = tex, .lod = lod0 };
      nir_def *size = air_build_tex(t, nir_texop_txs, x, &q, -1);
      nir_def *c2 = nir_fsub(b, coord, nir_imm_vec2(b, 0.5f, 0.5f));
      static const int texel[4][2] = { { 0, 1 }, { 1, 1 }, { 1, 0 }, { 0, 0 } };
      nir_def *v[4];
      for (unsigned k = 0; k < 4; k++) {
         nir_def *ci[2];
         for (unsigned i = 0; i < 2; i++) {
            nir_def *f = air_pixel_finite(b, nir_channel(b, c2, i), nir_channel(b, size, i), air_pixel_mode(s, i));
            ci[i] = nir_f2i32(b, nir_ffloor(b, f));
            nir_def *d = dyn_offset ? dyn_offset : offset;
            if (d) {
               d = nir_channel(b, d, i);
               ci[i] = nir_iadd(b, ci[i], texel[k][i] ? nir_iadd_imm(b, d, texel[k][i]) : d);
            } else if (texel[k][i]) {
               ci[i] = nir_iadd_imm(b, ci[i], texel[k][i]);
            }
         }
         nir_def *in = NULL;
         nir_def *fc = air_pixel_address(b, s, ci, 2, size, layer_u, &in);
         struct air_tex_srcs f = { .texture = tex, .coord = fc, .lod = lod0 };
         nir_def *sel = nir_channel(b, air_build_tex(t, nir_texop_txf, x, &f, -1), (unsigned)gcomp);
         v[k] = in ? nir_bcsel(b, in, sel, nir_imm_zero(b, 1, sel->bit_size)) : sel;
      }
      *out = air_texel_result(t, call, nir_vec(b, v, 4));
      return true;
   }
   const bool linear = is_float && filter == 1 && dim123;
   const bool bicubic = is_float && filter == 2 && (x->dim == GLSL_SAMPLER_DIM_1D || x->dim == GLSL_SAMPLER_DIM_2D);
   const bool fetch = !is_float || filter == 0 || x->array;
   if (x->depth && !linear && filter != 0)
      unsupported(t, "a pixel-coordinate depth sample with this filter");
   if (!linear && !bicubic && !fetch)
      unsupported(t, "a pixel-coordinate sample of this %s with this filter", x->type_name ? x->type_name : "texture");
   if (grad)
      unsupported(t, "%s through a pixel-coordinate sampler (the translator's emulation has no place for the gradient)",
                  name);
   if (!dim123)
      unsupported(t, "a pixel-coordinate sample of a %s", x->type_name ? x->type_name : "texture");
   /* the hardware filter (sample.rs pixel_linear_hw_coord), never for a depth texture (sample_depth.rs) */
   const bool nohw = (t->req->flags & NVMTL_AIR_NIR_NO_PIXEL_HW) != 0;   /* NVMTL_NO_PIXEL_HW_FILTER, the plugin's */
   const bool lod_zero = !lod || (nir_src_is_const(nir_src_for_ssa(lod)) && nir_src_as_float(nir_src_for_ssa(lod)) == 0.0);
   if (linear && !x->depth && !x->array && x->dim == GLSL_SAMPLER_DIM_2D && !nohw && air_pixel_mode(s, 0) == 1 &&
       air_pixel_mode(s, 1) == 1 && mip == 0 && !implicit && !bias && lod_zero && !offset && !dyn_offset) {
      struct air_tex_srcs q = { .texture = tex, .lod = nir_imm_int(b, 0) };
      *coordp = nir_fdiv(b, coord, nir_i2f32(b, nir_trim_vector(b, air_build_tex(t, nir_texop_txs, x, &q, -1), 2)));
      return false;
   }
   /* the level an explicit one gives, truncated (sample_lod_to_fetch_lod); 0 for a bias or none */
   nir_def *lod_u = lod && !implicit ? nir_f2u32(b, lod) : nir_imm_int(b, 0);
   if (bicubic && !linear) {
      *out = air_bicubic_sample(t, call, x, s, tex, coord, layer_u, spatial, lod_u, offset, dyn_offset, false);
      return true;
   }
   struct air_tex_srcs q = { .texture = tex, .lod = lod_u };
   nir_def *size = air_build_tex(t, nir_texop_txs, x, &q, -1);
   if (!linear) {
      /* fetch_coord.rs build_pixel_fetch_coord */
      nir_def *ci[3];
      for (unsigned i = 0; i < spatial; i++) {
         nir_def *sz = spatial == 1 && !layer_u ? size : nir_channel(b, size, i);
         nir_def *f = air_pixel_finite(b, spatial == 1 && coord->num_components == 1 ? coord : nir_channel(b, coord, i),
                                       sz, air_pixel_mode(s, i));
         ci[i] = nir_f2i32(b, nir_ffloor(b, f));
         if (offset || dyn_offset)   /* a constant one too: each component added (nothing for a 0, as the translator) */
            ci[i] = nir_iadd(b, ci[i], nir_channel(b, offset ? offset : dyn_offset, i));
      }
      nir_def *in = NULL;
      nir_def *fc = air_pixel_address(b, s, ci, spatial, size, layer_u, &in);
      *out = air_texel_result(t, call, air_pixel_fetch(t, x, tex, fc, lod_u, in));
      return true;
   }
   /* sample.rs lower_pixel_linear_sample */
   nir_def *base[3], *frac[3], *wt[3][2];
   for (unsigned i = 0; i < spatial; i++) {
      nir_def *sz = spatial == 1 && !layer_u ? size : nir_channel(b, size, i);
      nir_def *f = air_pixel_finite(b, spatial == 1 && coord->num_components == 1 ? coord : nir_channel(b, coord, i), sz,
                                    air_pixel_mode(s, i));
      nir_def *biased = nir_fsub(b, f, nir_imm_float(b, 0.5f));
      nir_def *fl = nir_ffloor(b, biased);
      base[i] = nir_f2i32(b, fl);
      if (offset || dyn_offset)
         base[i] = nir_iadd(b, base[i], nir_channel(b, offset ? offset : dyn_offset, i));
      frac[i] = nir_fsub(b, biased, fl);
   }
   for (unsigned i = 0; i < spatial; i++) {
      wt[i][0] = nir_fsub(b, nir_imm_float(b, 1.0f), frac[i]);
      wt[i][1] = frac[i];
   }
   nir_def *acc = NULL;
   for (unsigned tap = 0; tap < (1u << spatial); tap++) {
      nir_def *ci[3];
      for (unsigned i = 0; i < spatial; i++)
         ci[i] = (tap >> i) & 1 ? nir_iadd_imm(b, base[i], 1) : base[i];
      nir_def *in = NULL;
      nir_def *fc = air_pixel_address(b, s, ci, spatial, size, layer_u, &in);
      nir_def *color = air_pixel_fetch(t, x, tex, fc, lod_u, in);
      if (!acc)
         acc = nir_imm_zero(b, color->num_components, 32);
      nir_def *weight = wt[0][tap & 1];
      for (unsigned i = 1; i < spatial; i++)
         weight = nir_fmul(b, weight, wt[i][(tap >> i) & 1]);
      nir_def *weighted = nir_fmul(b, color, weight);
      nir_def *contribution = nir_bcsel(b, nir_feq(b, weight, nir_imm_float(b, 0.0f)),
                                        nir_imm_zero(b, color->num_components, 32), weighted);
      acc = nir_fadd(b, acc, contribution);
   }
   *out = air_texel_result(t, call, acc);
   return true;
}


/* The shape a null texture's name gives, as the translator reads it (images/resolve.rs intrinsic_texture_shape): the
 * token after the last "_texture_" or "_depth_", 2D when none matches; false for a texture_buffer */
static bool
air_null_shape(const char *name, enum glsl_sampler_dim *dim, bool *array)
{
   static const struct { const char *tok; enum glsl_sampler_dim dim; bool array; } shapes[] = {
      { "cube_array", GLSL_SAMPLER_DIM_CUBE, true }, { "buffer_1d", GLSL_SAMPLER_DIM_BUF, false },
      { "1d_array", GLSL_SAMPLER_DIM_1D, true }, { "2d_ms_array", GLSL_SAMPLER_DIM_2D, true },
      { "2d_array", GLSL_SAMPLER_DIM_2D, true }, { "buffer", GLSL_SAMPLER_DIM_BUF, false },
      { "cube", GLSL_SAMPLER_DIM_CUBE, false }, { "1d", GLSL_SAMPLER_DIM_1D, false },
      { "2d", GLSL_SAMPLER_DIM_2D, false }, { "3d", GLSL_SAMPLER_DIM_3D, false },
   };
   *dim = GLSL_SAMPLER_DIM_2D;
   *array = false;
   const char *a = NULL;
   for (const char *m = name; (m = strstr(m, "_texture_")); m++) a = m + 9;
   for (const char *m = name; (m = strstr(m, "_depth_")); m++) if (!a || m + 7 > a) a = m + 7;
   if (a) {
      for (unsigned i = 0; i < ARRAY_SIZE(shapes); i++) {
         const size_t n = strlen(shapes[i].tok);
         if (!strncmp(a, shapes[i].tok, n) && (a[n] == 0 || a[n] == '.' || a[n] == '_')) {
            *dim = shapes[i].dim;
            *array = shapes[i].array;
            break;
         }
      }
   }
   /* round 12: a null texture_buffer too (its placeholder a uniform texel buffer, as the translator's) */
   return true;
}

/* A null texture (version 9, NVMTL_AIR_NIR_NULL_TEXTURES): the translator's placeholder (lower_get_null_texture,
 * default_null_image_of), a float sampled image of the call's shape at the first texture binding its module leaves
 * free when it lowers the call (allocate_default_texture_binding): in its bindless-all mode the only texture bindings
 * declared by then are its read texture_buffer arguments, the first binding of each read texture array (null_occ) and
 * the placeholders of shapes before it, made in the order the calls come. Reading it reads whatever is bound at that
 * texture index, as the translator's does. */
static struct air_texture *
air_null_texture(struct air_tr *t, const char *name)
{
   if (!(t->req->flags & NVMTL_AIR_NIR_NULL_TEXTURES))
      unsupported(t, "a null texture (%s; the request does not say the translator places its placeholder as "
                  "NVMTL_AIR_NIR_NULL_TEXTURES describes)", name);
   if (util_dynarray_num_elements(&t->ab_texs, struct air_ab_tex))
      unsupported(t, "a null texture in a function with argument buffers' textures (where the translator's placeholder "
                  "lands among their bindings is not followed here)");
   enum glsl_sampler_dim dim;
   bool array;
   air_null_shape(name, &dim, &array);
   if (!t->nulls_placed) {
      /* every null texture call of the entry, in the order the translator lowers them: one placeholder per shape */
      t->nulls_placed = true;
      unsigned next = 0;
      for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(t->function); bb; bb = L.LLVMGetNextBasicBlock(bb))
         for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
            if (L.LLVMGetInstructionOpcode(i) != OP_CALL)
               continue;
            const char *callee = air_name(L.LLVMGetCalledValue(i), NULL);
            enum glsl_sampler_dim d;
            bool ar;
            if (!callee || !air_starts(callee, "air.get_null_texture") || !air_null_shape(callee, &d, &ar))
               continue;
            bool have = false;
            for (unsigned k = 0; k < t->nnulls; k++)
               have |= t->nulls[k]->dim == d && t->nulls[k]->array == ar;
            if (have)
               continue;
            while (next < 128 && ((t->null_occ[next / 32] >> (next % 32)) & 1))
               next++;
            if (next >= 128 || t->nnulls >= ARRAY_SIZE(t->nulls))
               unsupported(t, "a null texture with no free texture binding left (the translator's would fail too)");
            struct air_texture *x = rzalloc(t->mem, struct air_texture);
            x->index = next++;
            x->dim = d;
            x->array = ar;
            x->base = GLSL_TYPE_FLOAT;
            x->null = true;
            x->type_name = "the null texture's placeholder";
            x->var = nir_variable_create(t->nir, nir_var_uniform, glsl_texture_type(d, ar, GLSL_TYPE_FLOAT), "null_texture");
            x->var->data.descriptor_set = t->set;
            x->var->data.binding = 32 + x->index;
            t->nulls[t->nnulls++] = x;
         }
   }
   for (unsigned k = 0; k < t->nnulls; k++)
      if (t->nulls[k]->dim == dim && t->nulls[k]->array == array)
         return t->nulls[k];
   unsupported(t, "a null texture (%s) that is not a call in the entry", name);
}

static struct air_val *air_select(struct air_tr *t, nir_def *c, struct air_val *x, struct air_val *y);

static bool
air_texture_call(struct air_tr *t, const char *name, LLVMValueRef call, unsigned nargs, struct air_val **out)
{
   nir_builder *b = &t->b;
   *out = NULL;
#define ARG(i) ((i) < nargs ? L.LLVMGetOperand(call, i) : NULL)
   if (air_starts(name, "air.get_read_sampler")) {
      struct air_sampler *s = rzalloc(t->mem, struct air_sampler);
      s->read_sampler = true;
      *out = air_make(t, NULL, AIR_SAMPLER, 1);
      (*out)->res = s;
      return true;
   }
   bool read_depth = air_starts(name, "air.read_depth_");
   bool read = air_starts(name, "air.read_texture_") || read_depth, write = air_starts(name, "air.write_texture_");
   bool sample = air_starts(name, "air.sample_texture_"), depth_sample = air_starts(name, "air.sample_depth_");
   bool compare = air_starts(name, "air.sample_compare_depth_"), gather = air_starts(name, "air.gather_texture_");
   /* air.gather_depth_2d[_array](texture, sampler, i32, coord, [layer,] bool, offset, i32): a depth texture's four
    * depths, as the translator gathers them (gather.rs lower_gather_depth: component 0, through lower_gather_2d) */
   const bool gather_depth = air_starts(name, "air.gather_depth_");
   gather = gather || gather_depth;
   bool fence = air_starts(name, "air.fence_texture_");
   const char *query = NULL;
   static const char *const queries[] = { "air.get_width_", "air.get_height_", "air.get_depth_",
                                          "air.get_array_size_", "air.get_num_mip_levels_", "air.get_num_samples_" };
   for (unsigned i = 0; i < ARRAY_SIZE(queries); i++) {
      if (air_starts(name, queries[i]) && (strstr(name, "_texture_") || strstr(name, "_depth_")))
         query = queries[i];
   }
   /* the translator has no array-size query of a depth texture (air_intrinsics.rs: get_array_size_texture only), and
    * makes no function of one */
   if (air_starts(name, "air.get_array_size_depth_"))
      unsupported(t, "the texture call %s (the translator has no array-size query of a depth texture)", name);
   if (air_starts(name, "air.get_null_texture")) {
      *out = air_make(t, NULL, AIR_TEXTURE, 1);
      (*out)->res = air_null_texture(t, name);
      return true;
   }
   if (air_starts(name, "air.is_null_texture") && ARG(0)) {
      /* the translator reads is_null_texture of its placeholder as true (null_image_values), of a handle, an
       * argument's or one in memory, as false (a null handle reads the heap's dummy) */
      struct air_val *h = air_get(t, ARG(0));
      if (h->kind == AIR_TEXTURE && h->res && ((struct air_texture *)h->res)->null) {
         *out = air_make(t, nir_imm_true(b), AIR_VALUE, 0);
         return true;
      }
      if ((h->kind == AIR_TEXTURE && h->res && !((struct air_texture *)h->res)->absent) || air_is_handle(t, h) ||
          h->kind == AIR_TEXCHOICE) {   /* round 12: of a choice of handles false, as the translator's (OpCopyObject false) */
         *out = air_make(t, nir_imm_false(b), AIR_VALUE, 0);
         return true;
      }
   }
   if (!read && !write && !sample && !depth_sample && !compare && !gather && !fence && !query) {
      if (air_starts(name, "air.gather_compare_") || air_starts(name, "air.sample_texture") ||
          air_starts(name, "air.get_num_samples_") || air_starts(name, "air.is_null_texture") ||
          air_starts(name, "air.get_null_texture") || strstr(name, "_texture_") || strstr(name, "texture_buffer"))
         unsupported(t, "the texture call %s", name);
      return false;
   }
   /* round 12: a call on a run-time choice of texture handles: made on each arm, the results chosen by the arm's index,
    * as the translator lowers it (selected_load.rs, query_select.rs); a write or an atomic through one stays refused */
   {
      struct hash_entry *he = ARG(0) ? _mesa_hash_table_search(t->values, ARG(0)) : NULL;
      struct air_val *h0 = he ? he->data : NULL;
      if (h0 && h0->kind == AIR_TEXCHOICE) {
         if (write || fence || strstr(name, "atomic"))
            unsupported(t, "%s through a run-time choice of texture handles", name);
         struct air_texchoice *ch = h0->res;
         struct air_val *res = NULL;
         for (unsigned k = 0; k < ch->n; k++) {
            struct air_val *arm = air_make(t, NULL, AIR_TEXTURE, 1);
            arm->res = ch->arm[k];
            air_set_val(t, ARG(0), arm);
            struct air_val *o = NULL;
            if (!air_texture_call(t, name, call, nargs, &o) || !o)
               unsupported(t, "%s through a run-time choice of texture handles", name);
            res = k ? air_select(t, nir_ieq_imm(b, h0->def, (int)k), o, res) : o;
         }
         air_set_val(t, ARG(0), h0);
         *out = res;
         return true;
      }
   }
   struct air_texture *x = air_texture_of(t, ARG(0), name);

   if (fence) {
      nir_barrier(b, .execution_scope = SCOPE_NONE, .memory_scope = SCOPE_WORKGROUP,
                  .memory_semantics = NIR_MEMORY_ACQ_REL, .memory_modes = nir_var_image);
      return true;
   }

   if (query) {
      nir_deref_instr *d = air_texture_deref(t, x);
      LLVMValueRef lodv = ARG(1);
      nir_def *lod = lodv ? air_int32(t, lodv) : nir_imm_int(b, 0);
      nir_def *r;
      unsigned comp = 0;
      if (!strcmp(query, "air.get_height_"))
         comp = 1;
      else if (!strcmp(query, "air.get_depth_"))
         comp = 2;
      else if (!strcmp(query, "air.get_array_size_"))
         comp = air_spatial(x) == 3 ? 3 : air_spatial(x);
      if (x->dim == GLSL_SAMPLER_DIM_CUBE && comp == 3)
         comp = 2;   /* txs of a cube array: width, height, cubes */
      if (!strcmp(query, "air.get_num_samples_")) {
         if (x->dim != GLSL_SAMPLER_DIM_MS)
            unsupported(t, "%s of a texture that is not multisampled", name);
         struct air_tex_srcs in = { .texture = d };
         r = air_build_tex(t, nir_texop_texture_samples, x, &in, -1);
      } else if (!strcmp(query, "air.get_num_mip_levels_")) {
         if (x->storage) {
            r = nir_imm_int(b, 1);
         } else {
            struct air_tex_srcs in = { .texture = d };
            r = air_build_tex(t, nir_texop_query_levels, x, &in, -1);
         }
      } else if (x->storage) {
         if (!air_is_zero(lodv ? lodv : NULL) && lodv)
            unsupported(t, "a size query of a storage texture at a level other than 0");
         /* a cube array's size is (width, height, cubes), as OpImageQuerySize gives it */
         unsigned nc = x->dim == GLSL_SAMPLER_DIM_CUBE ? 2 + (x->array ? 1 : 0) :
                       glsl_get_sampler_dim_coordinate_components(x->dim) + (x->array ? 1 : 0);
         r = nir_image_deref_size(b, nc, 32, &d->def, nir_imm_int(b, 0), .image_dim = x->dim, .image_array = x->array);
      } else {
         /* a buffer and a multisampled texture have one level: their size query takes no level */
         struct air_tex_srcs in = { .texture = d, .lod = x->dim == GLSL_SAMPLER_DIM_BUF || x->dim == GLSL_SAMPLER_DIM_MS ? NULL : lod };
         r = air_build_tex(t, nir_texop_txs, x, &in, -1);
      }
      if (r->num_components > 1) {
         if (comp >= r->num_components)
            unsupported(t, "%s of a texture without that dimension", name);
         r = nir_channel(b, r, comp);
      }
      *out = air_make(t, air_resize(b, r, air_type_of(t, L.LLVMTypeOf(call)).bits, false), AIR_VALUE, 0);
      return true;
   }

   if (write) {
      if (!x->storage)
         unsupported(t, "a write to a texture that is not access::write or read_write");
      LLVMValueRef coord = ARG(1), layer = NULL, texel, lodv, samplev = NULL;
      nir_def *cube_layer = NULL;
      if (x->dim == GLSL_SAMPLER_DIM_MS) {
         /* round 13: write_texture_2d_ms(texture, coord, sample, texel, lod, access) */
         samplev = ARG(2);
         texel = ARG(3);
         lodv = ARG(4);
         if (!samplev)
            unsupported(t, "%s without its sample", name);
      } else if (x->dim == GLSL_SAMPLER_DIM_CUBE && x->array) {
         /* a texturecube_array (texture, coord, face, slice, texel, lod): the layer slice * 6 + face, as the
          * translator combines it (combine_cube_array_layer) */
         if (!ARG(2) || !ARG(3))
            unsupported(t, "%s with %u operands", name, nargs);
         cube_layer = nir_iadd(b, nir_imul_imm(b, air_int32(t, ARG(3)), 6), air_int32(t, ARG(2)));
         texel = ARG(4);
         lodv = ARG(5);
      } else if (x->array) {   /* a written texturecube's face where an array's layer is (texture, coord, face, texel, lod) */
         layer = ARG(2);
         texel = ARG(3);
         lodv = ARG(4);
      } else {
         texel = ARG(2);
         lodv = x->dim == GLSL_SAMPLER_DIM_BUF ? NULL : ARG(3);
      }
      if (!coord || !texel)
         unsupported(t, "%s with %u operands", name, nargs);
      if (x->dim == GLSL_SAMPLER_DIM_MS) {
         if (lodv && !air_is_zero(lodv))
            unsupported(t, "a write to a level other than 0 of a storage texture");
      } else {
         struct air_texture *lx = air_level_texture(t, x, lodv);
         if (lx)
            x = lx;
      }
      nir_def *c = cube_layer ? air_append(b, nir_trim_vector(b, air_int32(t, coord), 2), cube_layer)
                              : nir_trim_vector(b, air_int32(t, coord), air_spatial(x));
      if (x->array && !cube_layer)
         c = air_append(b, c, air_int32(t, layer));
      nir_def *v = air_def(t, texel);
      if (v->num_components != 4)
         unsupported(t, "a texture write of %u components", v->num_components);
      if (x->base == GLSL_TYPE_FLOAT)
         v = v->bit_size == 32 ? v : nir_f2f32(b, v);
      else
         v = v->bit_size == 32 ? v : x->base == GLSL_TYPE_INT ? nir_i2i32(b, v) : nir_u2u32(b, v);
      nir_deref_instr *d = air_texture_deref(t, x);
      nir_image_deref_store(b, &d->def, air_pad4(b, c), samplev ? air_int32(t, samplev) : nir_undef(b, 1, 32), v, nir_imm_int(b, 0),
                            .image_dim = x->dim, .image_array = x->array, .format = PIPE_FORMAT_NONE,
                            .access = x->access | (x->heap_slot ? ACCESS_NON_UNIFORM : 0), .src_type = air_tex_type(x));
      return true;
   }

   if (read) {
      /* the translator's read_operands: (texture, [read sampler,] coord, [layer,] [offset,] lod, access) */
      LLVMValueRef coord, layer = NULL, lodv = NULL;
      if (read_depth) {
         /* (texture, read sampler, i32, coord, [layer,] [offset,] lod or sample, access): the level or sample where
          * the translator takes it (write_read.rs lower_read_depth), by the operand count: a multisampled read has
          * no offset */
         coord = ARG(3);
         layer = x->array ? ARG(4) : NULL;
         lodv = x->array ? ARG(nargs >= 8 ? 6 : 5) : ARG(nargs >= 7 ? 5 : 4);
      } else if (air_is_int(ARG(1))) {
         coord = ARG(1);
         if (x->array) {
            layer = ARG(2);
            lodv = ARG(3);
         } else {
            lodv = ARG(2);
         }
      } else if (x->array) {
         coord = ARG(2);
         layer = ARG(3);
         lodv = nargs >= 7 ? ARG(5) : ARG(4);
      } else {
         coord = ARG(2);
         lodv = nargs == 5 ? ARG(3) : ARG(4);
      }
      if (x->dim == GLSL_SAMPLER_DIM_BUF)
         lodv = NULL;
      nir_def *cube_layer = NULL;
      if (x->dim == GLSL_SAMPLER_DIM_CUBE && x->array && x->storage && !read_depth) {
         /* a read_write texturecube_array (round 12): (texture, [read sampler,] coord, face, slice, lod, access), the
          * layer slice * 6 + face (write_read.rs lower_read: cube_array) */
         const unsigned base = air_is_int(ARG(1)) ? 1 : 2;
         coord = ARG(base);
         if (!ARG(base + 1) || !ARG(base + 2))
            unsupported(t, "%s with %u operands", name, nargs);
         cube_layer = nir_iadd(b, nir_imul_imm(b, air_int32(t, ARG(base + 2)), 6), air_int32(t, ARG(base + 1)));
         lodv = ARG(base == 2 && nargs >= 8 ? base + 4 : base + 3);
      } else if (x->dim == GLSL_SAMPLER_DIM_CUBE && !x->storage) {
         /* Round 14 (NVMTL_AIR_NIR_CUBE_READ): a sampled cube read by texel (texture, read sampler, coord, face, lod,
          * access), as the translator reads it with its capability bit 5 (fetch_coord.rs cube_fetch_as_center_sample):
          * a sample at the texel's centre, by the direction of face's (s, t) = (2x + 1) / w - 1, (2y + 1) / h - 1 at
          * the read's level (its size at that level), with that level explicit, through the heap's nearest read
          * sampler (NVMTL_AIR_NIR_READ_SAMPLER_SLOT: nearest, nearest level, clamp to edge), which picks the texel
          * and the level a read picks, in every format (integers and sRGB too). Without the flag it stays refused. */
         if (!(t->req->flags & NVMTL_AIR_NIR_CUBE_READ) || read_depth)
            unsupported(t, "a read of a sampled texturecube (it needs the heap's read sampler, NVMTL_AIR_NIR_CUBE_READ)");
         const unsigned base = air_is_int(ARG(1)) ? 1 : 2;
         if (!ARG(base) || !ARG(base + 1))
            unsupported(t, "%s with %u operands", name, nargs);
         nir_def *xy = nir_trim_vector(b, air_int32(t, ARG(base)), 2);
         nir_def *face = air_int32(t, ARG(base + 1));
         /* the level where the translator's read_operands takes it: after the face, or, with a read sampler and seven
          * operands or more, one further */
         LLVMValueRef lv = base == 1 ? ARG(3) : nargs >= 7 ? ARG(5) : ARG(4);
         nir_def *lev = lv && air_is_int(lv) ? air_int32(t, lv) : nir_imm_int(b, 0);
         nir_deref_instr *d = air_texture_deref(t, x);
         struct air_tex_srcs q = { .texture = d, .lod = lev };
         nir_def *size = air_build_tex(t, nir_texop_txs, x, &q, -1);
         nir_def *one = nir_imm_float(b, 1.0f), *two = nir_imm_float(b, 2.0f);
         nir_def *sc = nir_fsub(b, nir_fdiv(b, nir_fadd(b, nir_fmul(b, nir_u2f32(b, nir_channel(b, xy, 0)), two), one),
                                            nir_u2f32(b, nir_channel(b, size, 0))), one);
         nir_def *tc = nir_fsub(b, nir_fdiv(b, nir_fadd(b, nir_fmul(b, nir_u2f32(b, nir_channel(b, xy, 1)), two), one),
                                            nir_u2f32(b, nir_channel(b, size, 1))), one);
         nir_def *m1 = nir_fneg(b, one), *ns = nir_fneg(b, sc), *nt = nir_fneg(b, tc);
         nir_def *dirs[6] = { nir_vec3(b, one, nt, ns), nir_vec3(b, m1, nt, sc), nir_vec3(b, sc, one, tc),
                              nir_vec3(b, sc, m1, nt), nir_vec3(b, sc, nt, one), nir_vec3(b, ns, nt, m1) };
         nir_def *dir = dirs[5];
         for (int f = 4; f >= 0; f--)
            dir = nir_bcsel(b, nir_ieq_imm(b, face, f), dirs[f], dir);
         nir_deref_instr *sd = nir_build_deref_array(b, nir_build_deref_var(b, air_heap_var(t, NVMTL_AIR_NIR_HEAP_SAMPLERS,
                                                                                         GLSL_SAMPLER_DIM_2D, false,
                                                                                         GLSL_TYPE_FLOAT, false)),
                                                     nir_imm_int(b, NVMTL_AIR_NIR_READ_SAMPLER_SLOT));
         struct air_tex_srcs in = { .texture = d, .sampler = sd, .coord = dir, .lod = nir_u2f32(b, lev) };
         *out = air_texel_result(t, call, air_build_tex(t, nir_texop_txl, x, &in, -1));
         return true;
      }
      if (!coord)
         unsupported(t, "%s with %u operands", name, nargs);
      nir_def *c = cube_layer ? air_append(b, nir_trim_vector(b, air_int32(t, coord), 2), cube_layer)
                              : nir_trim_vector(b, air_int32(t, coord), air_spatial(x));
      if (x->array && !cube_layer)
         c = air_append(b, c, air_int32(t, layer));
      nir_def *color;
      nir_deref_instr *d = air_texture_deref(t, x);
      if (x->storage) {
         /* round 13: a read_write texture2d_ms's read_texture_2d_ms(texture, read sampler, coord, sample, access): the
          * sample where a level would be */
         const bool ms = x->dim == GLSL_SAMPLER_DIM_MS;
         if (ms && !lodv)
            unsupported(t, "%s without its sample", name);
         if (!ms && lodv && !air_is_zero(lodv))
            unsupported(t, "a read of a level other than 0 of a storage texture");
         color = nir_image_deref_load(b, 4, 32, &d->def, air_pad4(b, c), ms ? air_int32(t, lodv) : nir_undef(b, 1, 32), nir_imm_int(b, 0),
                                      .image_dim = x->dim, .image_array = x->array, .format = PIPE_FORMAT_NONE,
                                      .access = x->access | (x->heap_slot ? ACCESS_NON_UNIFORM : 0),
                                      .dest_type = air_tex_type(x));
      } else if (x->dim == GLSL_SAMPLER_DIM_MS) {
         /* read_texture_2d_ms[_array](texture, read sampler, coord, [layer,] sample, access): the sample where a
          * level would be, a texel fetch of that sample (the translator's OpImageFetch with Sample) */
         if (!lodv)
            unsupported(t, "%s without its sample", name);
         struct air_tex_srcs in = { .texture = d, .coord = c, .ms_index = air_int32(t, lodv) };
         color = air_build_tex(t, nir_texop_txf_ms, x, &in, -1);
      } else {
         struct air_tex_srcs in = { .texture = d, .coord = c,
                                    .lod = x->dim == GLSL_SAMPLER_DIM_BUF ? NULL : lodv ? air_int32(t, lodv) : nir_imm_int(b, 0) };
         color = air_build_tex(t, nir_texop_txf, x, &in, -1);
      }
      *out = air_texel_result(t, call, color);
      return true;
   }

   /* sample, sample_depth, sample_compare_depth, gather: (texture, sampler, [i32,] coord, [layer,] [reference,] rest) */
   if (x->storage)
      unsupported(t, "a sample of a storage texture");
   if (x->dim == GLSL_SAMPLER_DIM_BUF)
      unsupported(t, "a sample of a texture_buffer");
   struct air_sampler *s = air_sampler_of(t, ARG(1));
   unsigned at = 2;
   if ((depth_sample || compare || gather_depth) && ARG(at) && air_is_int(ARG(at)) && !air_is_bool(ARG(at)) &&
       L.LLVMGetTypeKind(L.LLVMTypeOf(ARG(at))) == TY_INTEGER)
      at++;   /* sample_depth's and gather_depth's leading i32 */
   LLVMValueRef coordv = ARG(at);
   at++;
   if (!coordv || air_is_int(coordv))
      unsupported(t, "%s without a float coordinate", name);
   nir_def *coord = air_def(t, coordv);
   if (coord->bit_size != 32)
      coord = nir_f2f32(b, coord);
   unsigned spatial = air_spatial(x);
   if (coord->num_components < spatial)
      unsupported(t, "a %u-component coordinate for a %u-dimensional texture", coord->num_components, spatial);
   coord = nir_trim_vector(b, coord, spatial);
   nir_def *layer_i = NULL;   /* an integer layer, for a texel fetch */
   if (x->array) {
      LLVMValueRef layer = ARG(at);
      at++;
      if (!layer)
         unsupported(t, "an array sample without its layer");
      nir_def *l = air_def(t, layer);
      if (air_is_int(layer))
         layer_i = air_int32(t, layer);
      l = air_is_int(layer) ? nir_u2f32(b, air_int32(t, layer)) : l->bit_size == 32 ? l : nir_f2f32(b, l);
      coord = air_append(b, coord, l);
   }
   nir_def *comparator = NULL;
   if (compare) {
      LLVMValueRef ref = ARG(at);
      at++;
      if (!ref || !air_is_float_scalar(ref))
         unsupported(t, "%s without its reference", name);
      comparator = air_def(t, ref);
      if (comparator->bit_size != 32)
         comparator = nir_f2f32(b, comparator);
   }
   bool grad = strstr(name, "_grad") != NULL;
   nir_def *ddx = NULL, *ddy = NULL, *lod = NULL, *bias = NULL, *offset = NULL, *dyn_offset = NULL, *min_lod = NULL;
   bool seen_offset = false, implicit = false;
   if (grad) {
      ddx = air_def(t, ARG(at));
      ddy = air_def(t, ARG(at + 1));
      LLVMValueRef clamp = ARG(at + 2);
      if (!ddx || !ddy)
         unsupported(t, "%s without its gradients", name);
      /* a gradient sample's minimum-LOD clamp: the translator's MinLod operand (sample.rs sample_gradient_pair) */
      if (clamp && air_is_float_scalar(clamp) && !air_is_zero(clamp)) {
         min_lod = air_def(t, clamp);
         min_lod = min_lod->bit_size == 32 ? min_lod : nir_f2f32(b, min_lod);
      }
      at += 3;
   }
   for (unsigned i = at; i < nargs; i++) {
      LLVMValueRef v = ARG(i);
      LLVMTypeRef ty = L.LLVMTypeOf(v);
      /* the offset: the first integer vector with the texture's spatial width */
      if (!seen_offset && L.LLVMGetTypeKind(ty) == TY_VECTOR && air_is_int(v) && L.LLVMGetVectorSize(ty) == spatial &&
          x->dim != GLSL_SAMPLER_DIM_CUBE) {
         seen_offset = true;
         if (!air_is_zero(v)) {
            /* an offset known only at run time moves the coordinate by offset / size, as the translator does
             * (apply_dynamic_sample_offset, the size at level 0) */
            if (!L.LLVMIsAConstantVector(v) && !L.LLVMIsAConstantDataSequential(v))
               dyn_offset = air_int32(t, v);
            else
               offset = air_int32(t, v);
         }
         continue;
      }
      /* the level: the first float scalar, after the bool that says whether it is a level (true) or a bias */
      if (!grad && !lod && air_is_float_scalar(v) && i > at && air_is_bool(ARG(i - 1))) {
         LLVMValueRef flag = ARG(i - 1);
         bool level = !L.LLVMIsAConstantInt(flag) || (L.LLVMConstIntGetZExtValue(flag) & 1);
         if (!level && t->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT) {
            /* a fragment function samples at the level its derivatives give, moved by the bias */
            implicit = true;
            if (!air_is_zero(v)) {
               bias = air_def(t, v);
               bias = bias->bit_size == 32 ? bias : nir_f2f32(b, bias);
            }
         } else {
            /* a bias outside a fragment function (no derivatives there): level 0, the bias dropped, as the translator
             * samples it (sample_depth.rs push_image_sample_min_lod, push_image_sample_dref; after 3.0.28) */
            lod = air_def(t, v);
            lod = !level ? nir_imm_float(b, 0) : lod->bit_size == 32 ? lod : nir_f2f32(b, lod);
         }
         i++;   /* the float after the level: a minimum LOD clamp (sample_depth.rs sample_level_min_lod_clamp), taken
                 * with the device's clamp as the translator takes it with its bit 4, not applied without it */
         if (i < nargs && L.LLVMGetTypeKind(L.LLVMTypeOf(ARG(i))) == TY_FLOAT && !air_is_zero(ARG(i)) &&
             (t->req->flags & NVMTL_AIR_NIR_MIN_LOD))
            min_lod = air_def(t, ARG(i));
      }
   }
   nir_deref_instr *tex_deref = air_texture_deref(t, x);
   if (x->base != GLSL_TYPE_FLOAT && !gather && !air_sampler_pixel(s)) {
      /* an integer texture sampled: as the translator does (images/sample.rs, fetch_coord.rs
       * build_normalized_nearest_fetch_coord), a sampler whose state is known here (constexpr, or given by the request)
       * fetches the nearest texel at floor(coord * size) + offset, at the level truncated (0 for a bias), each axis by
       * its address mode, and zero outside where the mode clamps to zero; the layer clamped to the last one. An
       * argument sampler whose state is not known samples it in the hardware, as the translator's does. */
      if (grad)
         unsupported(t, "a gradient sample of an integer texture (the translator's nearest fetch has no place for it)");
      if (s->is_static || s->given) {
         const uint64_t w = s->words[0];
         const bool border_black = ((w >> 56) & 3) == 0;
         if (min_lod)
            unsupported(t, "a minimum LOD clamp on an integer texture's nearest fetch (the translator's has no place for it)");
         if (x->dim != GLSL_SAMPLER_DIM_1D && x->dim != GLSL_SAMPLER_DIM_2D && x->dim != GLSL_SAMPLER_DIM_3D)
            unsupported(t, "a sample of an integer %s through a sampler known here (the translator fetches only 1D, 2D "
                        "and 3D ones)", x->type_name ? x->type_name : "texture");
         if (x->array && !layer_i)
            unsupported(t, "an integer array texture sampled at a float layer");
         nir_def *lod_u = lod ? nir_f2u32(b, lod) : nir_imm_int(b, 0);
         struct air_tex_srcs q = { .texture = tex_deref, .lod = lod_u };
         nir_def *size = air_build_tex(t, nir_texop_txs, x, &q, -1);
         nir_def *comps[4], *in_bounds = NULL;
         for (unsigned i = 0; i < spatial; i++) {
            const unsigned mode = (w >> (3 * i)) & 7;
            if (mode > 3)
               unsupported(t, "a sampler address mode %u the translator does not decode", mode);
            nir_def *sz = nir_channel(b, size, i);
            nir_def *ci = nir_f2i32(b, nir_ffloor(b, nir_fmul(b, nir_channel(b, coord, i), nir_u2f32(b, sz))));
            if (offset)
               ci = nir_iadd(b, ci, nir_channel(b, offset, i));
            else if (dyn_offset)
               ci = nir_iadd(b, ci, nir_channel(b, dyn_offset, i));
            nir_def *below = nir_ilt_imm(b, ci, 0);
            nir_def *nonneg = nir_bcsel(b, below, nir_imm_int(b, 0), ci);
            nir_def *max = nir_iadd_imm(b, sz, -1);
            nir_def *above = nir_ilt(b, max, nonneg);
            nir_def *clamped = nir_bcsel(b, above, max, nonneg);
            if (mode == 2) {
               comps[i] = nir_imod(b, ci, sz);
            } else if (mode == 3) {
               nir_def *period = nir_imul_imm(b, sz, 2);
               nir_def *phase = nir_imod(b, ci, period);
               nir_def *mirrored = nir_isub(b, nir_iadd_imm(b, period, -1), phase);
               comps[i] = nir_bcsel(b, nir_ige(b, phase, sz), mirrored, phase);
            } else {
               comps[i] = clamped;
            }
            if (mode == 0 && border_black) {
               nir_def *inside = nir_iand(b, nir_inot(b, below), nir_inot(b, above));
               in_bounds = in_bounds ? nir_iand(b, in_bounds, inside) : inside;
            }
         }
         nir_def *fc = nir_vec(b, comps, spatial);
         if (x->array) {
            nir_def *count = nir_channel(b, size, spatial);
            fc = air_append(b, fc, nir_bcsel(b, nir_ult(b, layer_i, count), layer_i, nir_iadd_imm(b, count, -1)));
         }
         struct air_tex_srcs fin = { .texture = tex_deref, .coord = fc, .lod = lod_u };
         nir_def *color = air_build_tex(t, nir_texop_txf, x, &fin, -1);
         if (in_bounds)
            color = nir_bcsel(b, in_bounds, color, nir_imm_zero(b, color->num_components, 32));
         *out = air_texel_result(t, call, color);
         return true;
      }
   }
   if (min_lod && (gather || comparator || air_sampler_pixel(s)))
      unsupported(t, "a minimum LOD clamp on a %s (the translator's lowering of it has no place for one)",
                  gather ? "gather" : comparator ? "comparison" : "pixel-coordinate sample");
   if (air_sampler_pixel(s)) {
      /* a pixel-coordinate sampler whose state is known here: as the translator lowers it (air_pixel_sample) */
      int gcomp = -1;
      if (gather) {
         LLVMValueRef comp = ARG(x->array ? 6 : 5);
         gcomp = comp && L.LLVMIsAConstantInt(comp) ? (int)L.LLVMConstIntGetZExtValue(comp) : -1;
      }
      nir_def *pc = nir_trim_vector(b, coord, spatial);
      nir_def *layer_u = !x->array ? NULL : layer_i ? layer_i : nir_f2u32(b, nir_channel(b, coord, spatial));
      if (air_pixel_sample(t, call, name, x, s, tex_deref, &pc, layer_u, spatial, lod, implicit, bias, offset, dyn_offset,
                           gather, gcomp, grad, comparator, out))
         return true;
      coord = pc;   /* the hardware filter at coord / size, through the plugin's normalized sampler */
   }
   if (x->base == GLSL_TYPE_FLOAT && !x->depth && !gather && !comparator && (s->is_static || s->given) &&
       ((s->words[0] >> 9) & 3) == 2 && ((s->words[0] >> 11) & 3) == 2) {
      /* a bicubic sampler of normalized coordinates whose state is known here (sample.rs: uses_bicubic_filter): the
       * translator's emulation with the coordinate scaled by the size, only for 1D and 2D float textures */
      if (x->dim != GLSL_SAMPLER_DIM_1D && x->dim != GLSL_SAMPLER_DIM_2D)
         unsupported(t, "air.sample_texture bicubic filtering is supported only for 1D/2D float textures");
      if (min_lod)
         unsupported(t, "a minimum LOD clamp on a bicubic sample (the translator's emulation has no place for one)");
      nir_def *layer_u = !x->array ? NULL : layer_i ? layer_i : nir_f2u32(b, nir_channel(b, coord, spatial));
      nir_def *lod_u = lod && !implicit && !grad ? nir_f2u32(b, lod) : nir_imm_int(b, 0);
      *out = air_bicubic_sample(t, call, x, s, tex_deref, nir_trim_vector(b, coord, spatial), layer_u, spatial, lod_u,
                                offset, dyn_offset, true);
      return true;
   }
   nir_def *size0 = NULL;
   if (dyn_offset) {
      struct air_tex_srcs q = { .texture = tex_deref, .lod = nir_imm_int(b, 0) };
      size0 = nir_i2f32(b, nir_trim_vector(b, air_build_tex(t, nir_texop_txs, x, &q, -1), spatial));
   }
   if (dyn_offset) {
      nir_def *sp = nir_trim_vector(b, coord, spatial);
      sp = nir_fadd(b, sp, nir_fdiv(b, nir_i2f32(b, dyn_offset), size0));
      coord = x->array ? air_append(b, sp, nir_channel(b, coord, spatial)) : sp;
   }
   if (gather) {
      if (x->depth != gather_depth || grad)
         unsupported(t, "%s", name);
      if (gather_depth && x->dim != GLSL_SAMPLER_DIM_2D)
         unsupported(t, "%s (the translator gathers 2D depth textures only)", name);
      /* (texture, sampler, coord, [layer,] bool, offset, component, ...); a depth gather's component is 0 */
      LLVMValueRef comp = gather_depth ? NULL : ARG(x->array ? 6 : 5);
      if (!gather_depth && (!comp || !L.LLVMIsAConstantInt(comp) || L.LLVMConstIntGetZExtValue(comp) > 3))
         unsupported(t, "a gather of a component not known here");
      struct air_tex_srcs in = { .texture = tex_deref, .sampler = air_sampler_deref(t, s, false),
                                 .coord = coord, .offset = offset, .sampler_heap = s->heap_slot != NULL };
      *out = air_texel_result(t, call, air_build_tex(t, nir_texop_tg4, x, &in,
                                                     gather_depth ? 0 : (int)L.LLVMConstIntGetZExtValue(comp)));
      return true;
   }
   if (s->is_static && comparator && ((s->words[0] >> 16) & 0xf) == 0)
      unsupported(t, "a compare sample through a constexpr sampler without a compare function");
   /* the level as the translator gives it (sample_depth.rs push_image_sample_min_lod): an integer texture at level 0
    * in a fragment function too (force_lod0), its bias dropped */
   if (implicit && x->base != GLSL_TYPE_FLOAT && !grad) {
      implicit = false;
      bias = NULL;
      lod = nir_imm_float(b, 0);
   }
   /* a minimum LOD clamp without gradients (apply_sample_min_lod_clamp): an explicit level raised to it (GLSL FMax), an
    * implicit one's MinLod; a gradient sample's always its MinLod */
   if (min_lod && !grad && !implicit) {
      lod = nir_fmax(b, lod ? lod : nir_imm_float(b, 0), min_lod);
      min_lod = NULL;
   }
   struct air_tex_srcs in = { .texture = tex_deref, .sampler = air_sampler_deref(t, s, comparator != NULL),
                              .coord = coord, .lod = grad || implicit ? NULL : lod ? lod : nir_imm_float(b, 0),
                              .bias = bias, .comparator = comparator, .ddx = ddx, .ddy = ddy, .offset = offset,
                              .min_lod = min_lod, .sampler_heap = s->heap_slot != NULL };
   if (ddx && (ddx->num_components != spatial || ddy->num_components != spatial))
      unsupported(t, "gradients of %u components", ddx->num_components);
   if (ddx && ddx->bit_size != 32) {
      in.ddx = nir_f2f32(b, ddx);
      in.ddy = nir_f2f32(b, ddy);
   }
   nir_def *color = air_build_tex(t, grad ? nir_texop_txd : implicit ? (bias ? nir_texop_txb : nir_texop_tex) : nir_texop_txl,
                                  x, &in, -1);
   *out = air_texel_result(t, call, color);
   return true;
#undef ARG
}

/* ---- explicit imageblocks (round 20) ------------------------------------------------------------------------------ */

/* A kernel's explicit imageblock as the translator stages it. Its IR analysis (native/ir/parse.rs and mod.rs, over the
 * entry's own instructions as the text has them: here before the passes) decides where the cells live: in a workgroup
 * array when the cells are shared (imageblock_shared_cells: two coordinates, a slice write, or an imageblock aliased
 * onto the implicit one), or the APV extent is given; otherwise in a thread's own two-cell array, every
 * air.imageblock_data its first cell. The shared array holds min(1024 * scale^2, 16384 / cell bytes) cells (the APV
 * extent's w * h), indexed y * width * scale + x (width: [[threads_per_threadgroup]].x, or the threadgroup's own width;
 * the APV extent's w), with scale the most threadgroup widths a coordinate spans (infer_imageblock_cell_scale: None
 * refuses). A slice write (passes/air_calls/imageblock_block_copy.rs, float_imageblock.rs) copies its block of cells,
 * from cell 0 of the member's plane, to the texture at the coordinate, one texel at a time, each gated by the texture's
 * size; the whole imageblock (a slice whose size is left undef) is [[threads_per_threadgroup]] times the lane scales
 * (native/emitter/body/calls.rs whole_imageblock_extent) or, without that argument, the threadgroup's extent times the
 * cell scale (round 20's translator fix). */

/* ---- the IR analysis, as native/ir/mod.rs reads the entry's TIR ---- */

struct air_ibx {
   struct air_tr *t;
   struct air_ib *ib;
   LLVMValueRef f;
   bool *statics;               /* set when a value would come from a static-initializer global */
   bool overflow;
};

static bool
air_ib_local(LLVMValueRef v)
{
   return v && (L.LLVMIsAInstruction(v) || L.LLVMIsAArgument(v));
}

/* defs.get(name): an instruction of the entry with a result (an argument or a constant is not one) */
static bool
air_ib_def(const struct air_ibx *x, LLVMValueRef v)
{
   return v && L.LLVMIsAInstruction(v) && L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(v)) == x->f &&
          L.LLVMGetTypeKind(L.LLVMTypeOf(v)) != TY_VOID;
}

/* TirInst::visit_uses: the locals it reads (a phi's incoming values, any other's operands), once each, in order, not
 * itself */
static unsigned
air_ib_uses(struct air_ibx *x, LLVMValueRef v, LLVMValueRef *out, unsigned cap)
{
   const bool phi = L.LLVMGetInstructionOpcode(v) == OP_PHI;
   const unsigned c = phi ? L.LLVMCountIncoming(v) : (unsigned)L.LLVMGetNumOperands(v);
   unsigned n = 0;
   for (unsigned i = 0; i < c; i++) {
      LLVMValueRef u = phi ? L.LLVMGetIncomingValue(v, i) : L.LLVMGetOperand(v, i);
      if (!air_ib_local(u) || u == v)
         continue;
      bool seen = false;
      for (unsigned k = 0; k < n && !seen; k++)
         seen = out[k] == u;
      if (seen)
         continue;
      if (n == cap) {
         x->overflow = true;
         break;
      }
      out[n++] = u;
   }
   return n;
}

/* constant_uniform_int: a literal as the text spells it (an integer not below 0, zeroinitializer, a splat or a vector
 * of one value; not a bool, not undef) */
static bool
air_ib_cui(LLVMValueRef v, uint64_t *out)
{
   if (!v || air_ib_local(v) || L.LLVMIsAUndefValue(v))
      return false;
   if (L.LLVMIsAConstantAggregateZero(v)) {
      *out = 0;
      return true;
   }
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   if (L.LLVMGetTypeKind(ty) == TY_VECTOR) {
      if (!L.LLVMIsAConstantDataVector(v) && !L.LLVMIsAConstantVector(v) && !L.LLVMIsAConstantInt(v))
         return false;
      const unsigned n = L.LLVMGetVectorSize(ty);
      uint64_t first = 0;
      for (unsigned i = 0; i < n; i++) {
         uint64_t e;
         if (!air_ib_cui(L.LLVMGetAggregateElement(v, i), &e) || (i && e != first))
            return false;
         first = e;
      }
      *out = first;
      return n > 0;
   }
   if (!L.LLVMIsAConstantInt(v) || L.LLVMGetIntTypeWidth(ty) == 1)
      return false;
   const int64_t s = L.LLVMConstIntGetSExtValue(v);
   if (s < 0)
      return false;
   *out = (uint64_t)s;
   return true;
}

/* const_lanes_max: the largest lane of a literal (undef and zeroinitializer 0) */
static bool
air_ib_clmax(LLVMValueRef v, uint64_t *out)
{
   if (L.LLVMIsAUndefValue(v) || L.LLVMIsAConstantAggregateZero(v)) {
      *out = 0;
      return true;
   }
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   if (L.LLVMGetTypeKind(ty) == TY_VECTOR) {
      if (!L.LLVMIsAConstantDataVector(v) && !L.LLVMIsAConstantVector(v) && !L.LLVMIsAConstantInt(v))
         return false;
      uint64_t m = 0;
      for (unsigned i = 0; i < L.LLVMGetVectorSize(ty); i++) {
         uint64_t e;
         if (!air_ib_clmax(L.LLVMGetAggregateElement(v, i), &e))
            return false;
         m = MAX2(m, e);
      }
      *out = m;
      return true;
   }
   if (!L.LLVMIsAConstantInt(v) || L.LLVMGetIntTypeWidth(ty) == 1)
      return false;
   const int64_t s = L.LLVMConstIntGetSExtValue(v);
   if (s < 0)
      return false;
   *out = (uint64_t)s;
   return true;
}

/* reaches_thread_position (one visited set for the whole walk; a local that is not a definition, an argument, does) */
static bool
air_ib_reaches(struct air_ibx *x, LLVMValueRef v, struct set *visited)
{
   if (_mesa_set_search(visited, v))
      return false;
   _mesa_set_add(visited, v);
   if (!air_ib_def(x, v))
      return true;
   LLVMValueRef uses[64];
   const unsigned n = air_ib_uses(x, v, uses, ARRAY_SIZE(uses));
   bool reaches = false;
   for (unsigned i = 0; i < n; i++) {
      if (air_ib_def(x, uses[i]))
         reaches |= air_ib_reaches(x, uses[i], visited);
      else
         reaches = true;
   }
   return reaches;
}

static bool
air_ib_reaches_from(struct air_ibx *x, LLVMValueRef v)
{
   struct set *visited = _mesa_pointer_set_create(NULL);
   const bool r = air_ib_reaches(x, v, visited);
   _mesa_set_destroy(visited, NULL);
   return r;
}

static int64_t air_ib_scale(struct air_ibx *x, LLVMValueRef v, unsigned depth);
static bool air_ib_max_value(struct air_ibx *x, LLVMValueRef v, unsigned depth, uint64_t *out);

/* static_value: a load of a global is read from meta's static-initializer values, which are not ported: the walk is
 * marked, and what it gives is refused where it is used */
static bool
air_ib_static_value(struct air_ibx *x, LLVMValueRef load)
{
   LLVMValueRef p = L.LLVMGetOperand(load, 0);
   if (p && L.LLVMIsAGlobalVariable(p))
      *x->statics = true;
   return false;
}

/* bound_value */
static bool
air_ib_bound_value(struct air_ibx *x, LLVMValueRef v, unsigned depth, uint64_t *out)
{
   if (!air_ib_local(v))
      return air_ib_cui(v, out);
   if (!air_ib_def(x, v))
      return false;
   switch (L.LLVMGetInstructionOpcode(v)) {
   case OP_LOAD:
      return air_ib_static_value(x, v);
   case OP_ZEXT: case OP_TRUNC:
      return depth > 0 && air_ib_bound_value(x, L.LLVMGetOperand(v, 0), depth - 1, out);
   default:
      return false;
   }
}

/* loop_counter_max: a phi that starts at 0 and steps by 1, bounded by a constant it, or its zero extension, is compared
 * with (anywhere in the entry) */
static bool
air_ib_loop_counter_max(struct air_ibx *x, LLVMValueRef phi, uint64_t *out)
{
   bool start = false;
   LLVMValueRef step = NULL;
   for (unsigned i = 0; i < L.LLVMCountIncoming(phi); i++) {
      LLVMValueRef v = L.LLVMGetIncomingValue(phi, i);
      if (air_ib_local(v))
         step = v;
      else if (L.LLVMIsAConstantAggregateZero(v) ||
               (L.LLVMIsAConstantInt(v) && L.LLVMGetTypeKind(L.LLVMTypeOf(v)) == TY_INTEGER &&
                L.LLVMGetIntTypeWidth(L.LLVMTypeOf(v)) > 1 && L.LLVMConstIntGetSExtValue(v) == 0))
         start = true;
      else
         return false;
   }
   if (!start || !step || !air_ib_def(x, step) || L.LLVMGetInstructionOpcode(step) != OP_ADD ||
       L.LLVMGetNumOperands(step) != 2)
      return false;
   LLVMValueRef a = L.LLVMGetOperand(step, 0), c = L.LLVMGetOperand(step, 1);
   uint64_t one;
   bool by_one;
   if (air_ib_local(a))
      by_one = a == phi && air_ib_cui(c, &one) && one == 1;
   else if (air_ib_local(c))
      by_one = c == phi && air_ib_cui(a, &one) && one == 1;
   else
      by_one = false;
   if (!by_one)
      return false;
   LLVMValueRef forms[64];
   unsigned nforms = 0;
   forms[nforms++] = step;
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(x->f); bb; bb = L.LLVMGetNextBasicBlock(bb))
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i))
         if (L.LLVMGetInstructionOpcode(i) == OP_ZEXT && L.LLVMGetOperand(i, 0) == step) {
            if (nforms == ARRAY_SIZE(forms)) {
               x->overflow = true;
               return false;
            }
            forms[nforms++] = i;
         }
   bool have = false;
   uint64_t bound = 0;
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(x->f); bb; bb = L.LLVMGetNextBasicBlock(bb))
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
         if (L.LLVMGetInstructionOpcode(i) != OP_ICMP || L.LLVMGetNumOperands(i) != 2)
            continue;
         LLVMValueRef p = L.LLVMGetOperand(i, 0), q = L.LLVMGetOperand(i, 1);
         bool np = false, nq = false;
         for (unsigned k = 0; k < nforms; k++) {
            np |= air_ib_local(p) && p == forms[k];
            nq |= air_ib_local(q) && q == forms[k];
         }
         const int pred = L.LLVMGetICmpPredicate(i);
         uint64_t cand;
         bool got = false;
         if ((pred == ICMP_UGT || pred == ICMP_SGT) && nq)
            got = air_ib_bound_value(x, p, 4, &cand);
         else if ((pred == ICMP_ULT || pred == ICMP_SLT || pred == ICMP_EQ || pred == ICMP_NE) && np)
            got = air_ib_bound_value(x, q, 4, &cand);
         else if ((pred == ICMP_EQ || pred == ICMP_NE) && nq)
            got = air_ib_bound_value(x, p, 4, &cand);
         if (got) {
            bound = have ? MAX2(bound, cand) : cand;
            have = true;
         }
      }
   if (!have || bound < 1)
      return false;
   *out = bound - 1;
   return true;
}

static bool
air_ib_operand_max(struct air_ibx *x, LLVMValueRef v, unsigned depth, uint64_t *out)
{
   return air_ib_local(v) ? air_ib_max_value(x, v, depth - 1, out) : air_ib_clmax(v, out);
}

/* max_value */
static bool
air_ib_max_value(struct air_ibx *x, LLVMValueRef v, unsigned depth, uint64_t *out)
{
   if (depth == 0 || !air_ib_def(x, v))
      return false;
   switch (L.LLVMGetInstructionOpcode(v)) {
   case OP_INSERTELEMENT: {
      uint64_t a, e;
      if (L.LLVMGetNumOperands(v) < 2 || !air_ib_operand_max(x, L.LLVMGetOperand(v, 0), depth, &a) ||
          !air_ib_operand_max(x, L.LLVMGetOperand(v, 1), depth, &e))
         return false;
      *out = MAX2(a, e);
      return true;
   }
   case OP_ZEXT: case OP_TRUNC:
      return air_ib_operand_max(x, L.LLVMGetOperand(v, 0), depth, out);
   case OP_LOAD:
      return air_ib_static_value(x, v);
   case OP_PHI:
      return air_ib_loop_counter_max(x, v, out);
   default:
      return false;
   }
}

/* the counter of `k * threads_per_threadgroup` (both locals, one of them the argument) */
static LLVMValueRef
air_ib_strided_counter(struct air_ibx *x, LLVMValueRef a, LLVMValueRef b)
{
   if (!x->ib->tptg || !air_ib_local(a) || !air_ib_local(b))
      return NULL;
   return a == x->ib->tptg ? b : b == x->ib->tptg ? a : NULL;
}

static int64_t
air_ib_operand_scale(struct air_ibx *x, LLVMValueRef v, unsigned depth)
{
   return air_ib_local(v) ? air_ib_scale(x, v, depth - 1) : 0;
}

/* TileCoordinates::scale (-1: None) */
static int64_t
air_ib_scale(struct air_ibx *x, LLVMValueRef v, unsigned depth)
{
   if (depth == 0)
      return -1;
   if (!air_ib_def(x, v))
      return 1;
   if (!air_ib_reaches_from(x, v))
      return 0;
   const unsigned op = L.LLVMGetInstructionOpcode(v);
   if (op == OP_SHL || op == OP_MUL) {
      if (L.LLVMGetNumOperands(v) != 2)
         return -1;
      LLVMValueRef lhs = L.LLVMGetOperand(v, 0), rhs = L.LLVMGetOperand(v, 1), value;
      uint64_t fl, fr, factor;
      const bool cl = air_ib_cui(lhs, &fl), cr = air_ib_cui(rhs, &fr);
      if (!cl && cr) {
         value = lhs;
         factor = fr;
      } else if (cl && !cr && op == OP_MUL) {
         value = rhs;
         factor = fl;
      } else if (op == OP_MUL) {
         /* strided_term: k_max whole threadgroups */
         LLVMValueRef counter = air_ib_strided_counter(x, lhs, rhs);
         uint64_t max;
         if (!counter || !air_ib_max_value(x, counter, depth, &max) || max > UINT32_MAX)
            return -1;
         return (int64_t)max;
      } else {
         return -1;
      }
      if (factor > UINT32_MAX || (op == OP_SHL && factor >= 32))
         return -1;
      const uint64_t f = op == OP_SHL ? (1ull << factor) : factor;
      const int64_t s = air_ib_operand_scale(x, value, depth);
      if (s < 0 || (uint64_t)s * f > UINT32_MAX)
         return -1;
      return (int64_t)((uint64_t)s * f);
   }
   if (op == OP_ADD || op == OP_OR || op == OP_SUB) {
      if (L.LLVMGetNumOperands(v) != 2)
         return -1;
      const int64_t a = air_ib_operand_scale(x, L.LLVMGetOperand(v, 0), depth);
      if (a < 0)
         return -1;
      const int64_t c = air_ib_operand_scale(x, L.LLVMGetOperand(v, 1), depth);
      if (c < 0 || (uint64_t)a + (uint64_t)c > UINT32_MAX)
         return -1;
      return a + c;
   }
   /* round 20, as the translator's: an inserted lane, or one taken out, spans what its lanes span (the larger of the
    * inserted element's scale and the vector's; the vector's) */
   if (op == OP_INSERTELEMENT) {
      if (L.LLVMGetNumOperands(v) != 3)
         return -1;
      const int64_t a = air_ib_operand_scale(x, L.LLVMGetOperand(v, 0), depth);
      if (a < 0)
         return -1;
      const int64_t e = air_ib_operand_scale(x, L.LLVMGetOperand(v, 1), depth);
      if (e < 0)
         return -1;
      return a > e ? a : e;
   }
   if (op == OP_EXTRACTELEMENT) {
      if (L.LLVMGetNumOperands(v) != 2)
         return -1;
      return air_ib_operand_scale(x, L.LLVMGetOperand(v, 0), depth);
   }
   LLVMValueRef uses[64];
   const unsigned n = air_ib_uses(x, v, uses, ARRAY_SIZE(uses));
   int64_t scale = 0;
   for (unsigned i = 0; i < n; i++) {
      const int64_t s = air_ib_scale(x, uses[i], depth - 1);
      scale = ((scale == 0 || scale == 1) && s == 1) ? 1 : (scale == 0 && s == 0) ? 0 : -1;
   }
   return scale;
}

static int64_t air_ib_lane_scale(struct air_ibx *x, LLVMValueRef v, unsigned lane, unsigned depth);
static bool air_ib_lane_max_value(struct air_ibx *x, LLVMValueRef v, unsigned lane, unsigned depth, uint64_t *out);

static int64_t
air_ib_operand_lane(struct air_ibx *x, LLVMValueRef v, unsigned lane, unsigned depth)
{
   return air_ib_local(v) ? air_ib_lane_scale(x, v, lane, depth - 1) : 0;
}

/* TileCoordinates::lane_scale */
static int64_t
air_ib_lane_scale(struct air_ibx *x, LLVMValueRef v, unsigned lane, unsigned depth)
{
   if (depth == 0)
      return -1;
   if (!air_ib_def(x, v))
      return 1;
   if (!air_ib_reaches_from(x, v))
      return 0;
   const unsigned op = L.LLVMGetInstructionOpcode(v);
   if (op == OP_MUL) {
      if (L.LLVMGetNumOperands(v) != 2)
         return -1;
      LLVMValueRef lhs = L.LLVMGetOperand(v, 0), rhs = L.LLVMGetOperand(v, 1);
      uint64_t fl, fr;
      const bool cl = air_ib_cui(lhs, &fl), cr = air_ib_cui(rhs, &fr);
      if (!cl && cr) {
         const int64_t s = air_ib_operand_lane(x, lhs, lane, depth);
         if (s < 0 || fr > UINT32_MAX || (uint64_t)s * fr > UINT32_MAX)
            return -1;
         return (int64_t)((uint64_t)s * fr);
      }
      if (cl && !cr) {
         const int64_t s = air_ib_operand_lane(x, rhs, lane, depth);
         if (s < 0 || fl > UINT32_MAX || (uint64_t)s * fl > UINT32_MAX)
            return -1;
         return (int64_t)((uint64_t)s * fl);
      }
      if (!x->ib->tptg)
         return -1;
      LLVMValueRef counter = air_ib_strided_counter(x, lhs, rhs);
      uint64_t max;
      if (!counter || !air_ib_lane_max_value(x, counter, lane, depth - 1, &max) || max > UINT32_MAX)
         return -1;
      return (int64_t)max;
   }
   if (op == OP_ADD || op == OP_OR) {
      if (L.LLVMGetNumOperands(v) != 2)
         return -1;
      const int64_t a = air_ib_operand_lane(x, L.LLVMGetOperand(v, 0), lane, depth);
      if (a < 0)
         return -1;
      const int64_t c = air_ib_operand_lane(x, L.LLVMGetOperand(v, 1), lane, depth);
      if (c < 0 || (uint64_t)a + (uint64_t)c > UINT32_MAX)
         return -1;
      return a + c;
   }
   if (op == OP_INSERTELEMENT) {
      if (L.LLVMGetNumOperands(v) != 3)
         return -1;
      uint64_t index;
      if (!air_ib_cui(L.LLVMGetOperand(v, 2), &index))
         return -1;
      if (index == lane) {
         LLVMValueRef e = L.LLVMGetOperand(v, 1);
         return air_ib_local(e) ? air_ib_scale(x, e, depth - 1) : 0;
      }
      return air_ib_operand_lane(x, L.LLVMGetOperand(v, 0), lane, depth);
   }
   return air_ib_scale(x, v, depth);
}

/* lane_max_value */
static bool
air_ib_lane_max_value(struct air_ibx *x, LLVMValueRef v, unsigned lane, unsigned depth, uint64_t *out)
{
   if (depth == 0 || !air_ib_def(x, v))
      return false;
   if (L.LLVMGetInstructionOpcode(v) == OP_INSERTELEMENT) {
      if (L.LLVMGetNumOperands(v) != 3)
         return false;
      uint64_t index;
      if (!air_ib_cui(L.LLVMGetOperand(v, 2), &index))
         return false;
      const bool element = index == lane;
      LLVMValueRef chosen = L.LLVMGetOperand(v, element ? 1 : 0);
      if (!air_ib_local(chosen))
         return air_ib_clmax(chosen, out);
      return element ? air_ib_max_value(x, chosen, depth - 1, out) : air_ib_lane_max_value(x, chosen, lane, depth - 1, out);
   }
   return air_ib_max_value(x, v, depth, out);
}

/* the type of an imageblock member as meta reads air.struct_type_info's name (a scalar or a 1-, 2- or 4-lane vector of
 * one; ll_type_from_air_scalar: uint and int are both 32-bit integers, uchar and bool bytes) */
static bool
air_ib_member_type(const char *name, bool *fl, unsigned *bits, unsigned *lanes)
{
   static const struct { const char *n; bool fl; unsigned bits; } scalars[] = {
      { "float", true, 32 }, { "half", true, 16 }, { "uint", false, 32 }, { "int", false, 32 },
      { "ulong", false, 64 }, { "long", false, 64 }, { "ushort", false, 16 }, { "short", false, 16 },
      { "uchar", false, 8 }, { "char", false, 8 }, { "bool", false, 8 },
   };
   for (unsigned i = 0; i < ARRAY_SIZE(scalars); i++) {
      const size_t n = strlen(scalars[i].n);
      if (strncmp(name, scalars[i].n, n))
         continue;
      const char *rest = name + n;
      unsigned l = 1;
      if (*rest) {
         if (rest[1] || (rest[0] != '2' && rest[0] != '4'))
            continue;
         l = (unsigned)(rest[0] - '0');
      }
      *fl = scalars[i].fl;
      *bits = scalars[i].bits;
      *lanes = l;
      return true;
   }
   return false;
}

/* infer_imageblock_cell_scale and infer_imageblock_lane_scales over the entry's air.imageblock_data calls */
static void
air_ib_infer_scales(struct air_tr *t, struct air_ib *ib, LLVMValueRef f)
{
   struct air_ibx x = { .t = t, .ib = ib, .f = f, .statics = &ib->scale_static };
   int64_t scale = 0;
   bool none = false;
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(f); bb && !none; bb = L.LLVMGetNextBasicBlock(bb))
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i && !none; i = L.LLVMGetNextInstruction(i)) {
         if (L.LLVMGetInstructionOpcode(i) != OP_CALL || L.LLVMGetNumArgOperands(i) < 1)
            continue;
         LLVMValueRef callee = L.LLVMGetCalledValue(i);
         if (!callee || !L.LLVMIsAFunction(callee) || strcmp(air_name(callee, NULL), "air.imageblock_data"))
            continue;
         LLVMValueRef c = L.LLVMGetOperand(i, 0);
         const int64_t s = air_ib_local(c) ? air_ib_scale(&x, c, 16) : 0;
         if (s < 0)
            none = true;
         else
            scale = MAX2(scale, s);
      }
   ib->scale = none ? -1 : MAX2(scale, 1);
   x.statics = &ib->sxy_static;
   int64_t lanes[2] = { 0, 0 };
   none = false;
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(f); bb && !none; bb = L.LLVMGetNextBasicBlock(bb))
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i && !none; i = L.LLVMGetNextInstruction(i)) {
         if (L.LLVMGetInstructionOpcode(i) != OP_CALL || L.LLVMGetNumArgOperands(i) < 1)
            continue;
         LLVMValueRef callee = L.LLVMGetCalledValue(i);
         if (!callee || !L.LLVMIsAFunction(callee) || strcmp(air_name(callee, NULL), "air.imageblock_data"))
            continue;
         LLVMValueRef c = L.LLVMGetOperand(i, 0);
         for (unsigned lane = 0; lane < 2 && !none; lane++) {
            const int64_t s = air_ib_local(c) ? air_ib_lane_scale(&x, c, lane, 16) : 0;
            if (s < 0)
               none = true;
            else
               lanes[lane] = MAX2(lanes[lane], s);
         }
      }
   ib->sxy[0] = none ? -1 : MAX2(lanes[0], 1);
   ib->sxy[1] = none ? -1 : MAX2(lanes[1], 1);
   if (x.overflow)
      ib->why = "an imageblock coordinate whose definitions read more values than this frontend follows";
}

/* Before the passes (the entry's instructions as the translator's text has them): what native/ir/parse.rs infers of
 * the kernel's explicit imageblock. NULL when it has none. */
static void
air_ib_before_passes(struct air_tr *t)
{
   unsigned n = L.LLVMGetNamedMetadataNumOperands(t->module, "air.kernel");
   LLVMValueRef *nodes = n ? rzalloc_array(t->mem, LLVMValueRef, n) : NULL;
   if (n)
      L.LLVMGetNamedMetadataOperands(t->module, "air.kernel", nodes);
   LLVMValueRef f = NULL, args_node = NULL;
   for (unsigned i = 0; i < n && !f; i++) {
      LLVMValueRef *ops;
      unsigned c = air_md_operands(nodes[i], &ops, t->mem);
      if (c < 3 || !ops[0] || !L.LLVMIsAFunction(ops[0]))
         continue;
      if (t->req->entry && strcmp(air_name(ops[0], NULL), t->req->entry))
         continue;
      f = ops[0];
      args_node = ops[2];
   }
   if (!f || !args_node || !L.LLVMIsAMDNode(args_node))
      return;
   struct air_ib *ib = rzalloc(t->mem, struct air_ib);
   ib->entry = f;
   ib->cell_float = true;   /* infer_imageblock_data_pointee's default: half4 */
   ib->cell_bits = 16;
   ib->cell_lanes = 4;
   LLVMValueRef *args;
   const unsigned nargs = air_md_operands(args_node, &args, t->mem);
   unsigned layouts = 0, tptgs = 0;
   for (unsigned a = 0; a < nargs; a++) {
      LLVMValueRef *ops;
      const unsigned c = args[a] && L.LLVMIsAMDNode(args[a]) ? air_md_operands(args[a], &ops, t->mem) : 0;
      uint64_t index;
      if (c < 2 || !air_md_int(ops[0], &index))
         continue;
      int kind_at = -1;
      for (unsigned k = 1; k < c && kind_at < 0; k++) {
         const char *s = air_md_string(ops[k]);
         if (s && (!strcmp(s, "air.imageblock") || !strcmp(s, "air.threads_per_threadgroup")))
            kind_at = (int)k;
      }
      if (kind_at < 0)
         continue;
      if (!strcmp(air_md_string(ops[kind_at]), "air.threads_per_threadgroup")) {
         if (tptgs++ == 0 && index < L.LLVMCountParams(f))
            ib->tptg = L.LLVMGetParam(f, (unsigned)index);
         continue;
      }
      const char *layout = kind_at + 1 < (int)c ? air_md_string(ops[kind_at + 1]) : NULL;
      if (layout && !strcmp(layout, "explicit"))
         ib->explicit_ib = true;
      else
         ib->why = "an implicit imageblock beside the explicit one";
      for (unsigned k = 1; k < c; k++) {
         const char *s = air_md_string(ops[k]);
         if (s && !strcmp(s, "alias_implicit_imageblock"))
            ib->why = "an imageblock aliased onto the implicit one (the translator's attachment planes are not ported)";
         if (!s || strcmp(s, "air.struct_type_info") || k + 1 >= c || !L.LLVMIsAMDNode(ops[k + 1]))
            continue;
         /* meta's layout: {offset, size, ?, type name, name} per member; one member, the cell its type */
         LLVMValueRef *m;
         const unsigned mc = air_md_operands(ops[k + 1], &m, t->mem);
         const char *tn = mc == 5 ? air_md_string(m[3]) : NULL;
         uint64_t off;
         bool fl;
         unsigned bits, lanes;
         if (!tn || !air_md_int(m[0], &off) || off || !air_ib_member_type(tn, &fl, &bits, &lanes)) {
            ib->why = "an imageblock whose cell is not one scalar or 1-, 2- or 4-lane vector";
            continue;
         }
         if (layouts++ && (fl != ib->cell_float || bits != ib->cell_bits || lanes != ib->cell_lanes))
            ib->why = "imageblocks of different cells";
         ib->cell_float = fl;
         ib->cell_bits = bits;
         ib->cell_lanes = lanes;
      }
   }
   if (tptgs > 1)
      ib->why = "two [[threads_per_threadgroup]] arguments";
   if (!ib->explicit_ib) {
      t->ib = NULL;
      return;
   }
   ib->cell_bytes = ib->cell_bits / 8 * ib->cell_lanes;
   /* infer_apv_imageblock_dimensions */
   if (L.LLVMGetNamedMetadataNumOperands(t->module, "apv.imageblock_dimensions") == 1) {
      LLVMValueRef dn;
      L.LLVMGetNamedMetadataOperands(t->module, "apv.imageblock_dimensions", &dn);
      LLVMValueRef *d;
      uint64_t w, h;
      if (dn && L.LLVMIsAMDNode(dn) && air_md_operands(dn, &d, t->mem) == 2 && air_md_int(d[0], &w) && air_md_int(d[1], &h) &&
          w && h && w <= UINT32_MAX && h <= UINT32_MAX) {
         ib->dims_known = true;
         ib->dims[0] = (uint32_t)w;
         ib->dims[1] = (uint32_t)h;
      }
   }
   /* the cells' calls: all in the entry, one coordinate or more (infer_cross_coordinate_imageblock), a slice write */
   bool slice = false, cross = false;
   LLVMValueRef coord = NULL;
   bool have_coord = false;
   /* the entry and the functions it calls (other kernels of the module are not read) */
   struct set *reach = _mesa_pointer_set_create(t->mem);
   LLVMValueRef work[256];
   unsigned nwork = 0;
   _mesa_set_add(reach, f);
   work[nwork++] = f;
   while (nwork) {
      LLVMValueRef g = work[--nwork];
      for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(g); bb; bb = L.LLVMGetNextBasicBlock(bb))
         for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
            LLVMValueRef callee = L.LLVMGetInstructionOpcode(i) == OP_CALL ? L.LLVMGetCalledValue(i) : NULL;
            if (!callee || !L.LLVMIsAFunction(callee) || L.LLVMIsDeclaration(callee) || _mesa_set_search(reach, callee))
               continue;
            if (nwork == ARRAY_SIZE(work)) {
               ib->why = "an imageblock kernel calling more functions than this frontend follows";
               break;
            }
            _mesa_set_add(reach, callee);
            work[nwork++] = callee;
         }
   }
   for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
      if (L.LLVMIsDeclaration(g) || !_mesa_set_search(reach, g))
         continue;
      for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(g); bb; bb = L.LLVMGetNextBasicBlock(bb))
         for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
            if (L.LLVMGetInstructionOpcode(i) != OP_CALL)
               continue;
            LLVMValueRef callee = L.LLVMGetCalledValue(i);
            if (!callee || !L.LLVMIsAFunction(callee))
               continue;
            const char *cn = air_name(callee, NULL);
            const bool data = !strcmp(cn, "air.imageblock_data");
            const bool write = air_starts(cn, "air.write_imageblock_slice_to_texture");
            if (!data && !write && !air_starts(cn, "air.get_imageblock_"))
               continue;
            if (g != f) {
               ib->why = "an imageblock call in a helper function (the translator's analysis reads the entry's)";
               continue;
            }
            slice |= write;
            if (data && L.LLVMGetNumArgOperands(i) >= 1) {
               LLVMValueRef c = L.LLVMGetOperand(i, 0);
               if (have_coord && c != coord)
                  cross = true;
               coord = c;
               have_coord = true;
            }
         }
   }
   ib->shared = cross || slice;
   air_ib_infer_scales(t, ib, f);
   ib->cells = _mesa_pointer_set_create(t->mem);
   t->ib = ib;
}

/* ---- the translation ---- */

static nir_def *
air_ib_tg_width(struct air_tr *t)
{
   /* emit_imageblock_threadgroup_width: [[threads_per_threadgroup]]'s first lane (zero-extended), or the threadgroup's
    * width (air.get_imageblock_width: the local size's specialization constant) */
   nir_builder *b = &t->b;
   struct air_ib *ib = t->ib;
   if (!ib->tptg)
      return nir_channel(b, nir_load_workgroup_size(b), 0);
   nir_def *v = air_def(t, ib->tptg);
   if (v->bit_size > 32 || L.LLVMGetTypeKind(L.LLVMTypeOf(ib->tptg)) == TY_FLOAT)
      unsupported(t, "native emitter: threads_per_threadgroup has unsupported imageblock width type");
   return nir_u2u32(b, nir_channel(b, v, 0));
}

/* air.imageblock_data(coordinate, i32 0, i16 0): a pointer to its cell (emit_imageblock_data_call) */
static void
air_ib_data(struct air_tr *t, LLVMValueRef call)
{
   nir_builder *b = &t->b;
   struct air_ib *ib = t->ib;
   if (!ib)
      unsupported(t, "air.imageblock_data without an explicit imageblock");
   if (ib->why)
      unsupported(t, "%s", ib->why);
   LLVMTypeRef rty = L.LLVMTypeOf(call);
   if (L.LLVMGetTypeKind(rty) != TY_POINTER)
      unsupported(t, "native emitter: imageblock_data returned non-pointer");
   if (L.LLVMGetPointerAddressSpace(rty) != 4)
      unsupported(t, "native emitter: imageblock_data returned ptr addrspace(%u)", L.LLVMGetPointerAddressSpace(rty));
   const uint32_t align = MIN2(MAX2(ib->cell_bytes, 4), 16);
   if (!ib->dims_known && !ib->shared) {
      /* a thread's own cells: two, every call the first */
      if (!ib->placed) {
         t->scratch_size = ALIGN_POT(t->scratch_size, align);
         if (t->scratch_size + 2 * ib->cell_bytes > 64 * 1024)
            unsupported(t, "%u bytes of thread memory", t->scratch_size + 2 * ib->cell_bytes);
         ib->base = t->scratch_size;
         t->scratch_size += 2 * ib->cell_bytes;
         ib->placed = true;
      }
      air_set(t, call, nir_imm_int(&t->top, (int)ib->base), AIR_SCRATCH, align);
      return;
   }
   if (ib->scale < 0)
      unsupported(t, "native emitter: an imageblock cell coordinate is not a linear function of a thread position, so the "
                     "tile has no row stride that keeps every coordinate inside it and two of its cells would share one "
                     "linearised index");
   if (ib->scale_static)
      unsupported(t, "an imageblock cell scale that a static initializer's global bounds (meta's statics are not ported)");
   if (!ib->placed) {
      uint64_t count;
      if (ib->dims_known) {
         count = (uint64_t)ib->dims[0] * ib->dims[1];
         if (count > UINT32_MAX)
            unsupported(t, "native emitter: imageblock cell count overflows");
      } else {
         /* native::imageblock::cell_capacity */
         const uint64_t s2 = (uint64_t)ib->scale * (uint64_t)ib->scale;
         count = MIN2(MIN2(1024ull * s2, UINT32_MAX), 16384u / MAX2(ib->cell_bytes, 1));
         count = MAX2(count, 1);
      }
      if (count * ib->cell_bytes > 64 * 1024)
         unsupported(t, "an imageblock of %llu cells", (unsigned long long)count);
      t->shared_size = ALIGN_POT(t->shared_size, 16);
      ib->base = t->shared_size;
      ib->capacity = (uint32_t)count;
      t->shared_size += (uint32_t)(count * ib->cell_bytes);
      ib->placed = true;
   }
   nir_def *width = ib->dims_known ? nir_imm_int(b, (int)ib->dims[0])
                                   : ib->scale == 1 ? air_ib_tg_width(t) : nir_imul_imm(b, air_ib_tg_width(t), ib->scale);
   LLVMValueRef c = L.LLVMGetOperand(call, 0);
   LLVMTypeRef cty = L.LLVMTypeOf(c);
   if (L.LLVMGetTypeKind(cty) != TY_VECTOR)
      unsupported(t, "native emitter: imageblock_data coordinate is not a vector");
   if (L.LLVMGetTypeKind(L.LLVMGetElementType(cty)) != TY_INTEGER)
      unsupported(t, "native emitter: imageblock_data coordinate is not integer");
   if (L.LLVMGetVectorSize(cty) < 2)
      unsupported(t, "native emitter: imageblock_data coordinate has fewer than two lanes");
   nir_def *cv = air_def(t, c);
   nir_def *x = nir_u2u32(b, nir_channel(b, cv, 0)), *y = nir_u2u32(b, nir_channel(b, cv, 1));
   nir_def *index = nir_iadd(b, nir_imul(b, y, width), x);
   _mesa_set_add(ib->cells, call);
   air_set(t, call, nir_iadd_imm(b, nir_imul_imm(b, index, ib->cell_bytes), ib->base), AIR_SHARED, align);
}

/* the cell bytes at ptr as the slice write's texel (lower_imageblock_slice_write: the call's texel type, or the cell's
 * at the other float width converted), then as the texture takes it (lower_imageblock_slice_write_texel: four 32-bit
 * lanes, float lanes past the texel's 0, an integer texel of four lanes widened as the texture's signedness says) */
static nir_def *
air_ib_texel(struct air_tr *t, const char *name, const struct air_texture *x, nir_def *ptr)
{
   nir_builder *b = &t->b;
   struct air_ib *ib = t->ib;
   const char *suffix = strrchr(name, '.');
   suffix = suffix ? suffix + 1 : name;
   unsigned wl = 0, wbits = 0;   /* imageblock_slice_texel_type: none for an integer suffix */
   {
      const char *r = suffix;
      unsigned lanes = 1;
      if (*r == 'v') {
         char *end;
         lanes = (unsigned)strtoul(r + 1, &end, 10);
         r = end;
      }
      if (lanes >= 1 && lanes <= 4 && (!strcmp(r, "f16") || !strcmp(r, "f32"))) {
         wl = lanes;
         wbits = !strcmp(r, "f16") ? 16 : 32;
      }
   }
   nir_def *texel;
   bool tfloat = ib->cell_float;
   if (!wl || (ib->cell_float && wl == ib->cell_lanes && wbits == ib->cell_bits)) {
      texel = nir_load_shared(b, ib->cell_lanes, ib->cell_bits, ptr, .base = 0, .align_mul = MIN2(ib->cell_bytes, 16));
   } else if (ib->cell_float && wl == ib->cell_lanes && ib->cell_bits == (wbits == 32 ? 16 : 32)) {
      /* the cell at the other float width, converted (MPS Lanczos keeps half4 cells and writes a float texture) */
      texel = nir_load_shared(b, ib->cell_lanes, ib->cell_bits, ptr, .base = 0, .align_mul = MIN2(ib->cell_bytes, 16));
      texel = wbits == 32 ? nir_f2f32(b, texel) : nir_f2f16(b, texel);
   } else {
      unsupported(t, "air.write_imageblock_slice_to_texture cannot view the cell as the texel type of %s", name);
   }
   if (x->base != GLSL_TYPE_FLOAT) {
      if (texel->num_components != 4)
         unsupported(t, "air.write_imageblock_slice_to_texture: non-float imageblock write with non-v4 texel");
      if (tfloat)
         unsupported(t, "air.write_imageblock_slice_to_texture: a float texel to an integer texture");
      return texel->bit_size == 32 ? texel : x->base == GLSL_TYPE_INT ? nir_i2i32(b, texel) : nir_u2u32(b, texel);
   }
   if (!tfloat)
      unsupported(t, "air.write_imageblock_slice_to_texture: unsupported texel component");
   texel = nir_f2f32(b, texel);
   if (texel->num_components == 4)
      return texel;
   nir_def *c[4];
   for (unsigned i = 0; i < 4; i++)
      c[i] = i < texel->num_components ? nir_channel(b, texel, i) : nir_imm_float(b, 0.0f);
   return nir_vec(b, c, 4);
}

/* One texel of a slice write (lower_imageblock_slice_write_texel): the cell at ptr to coord, gated by the region
 * (gate_imageblock_region_in_bounds: past the texture's size in x or y, the coordinate is all ones; an empty region
 * writes the transparent zero) */
static void
air_ib_write_texel(struct air_tr *t, const char *name, struct air_texture *x, nir_def *ptr, nir_def *coord32,
                   nir_def *region_x, nir_def *region_y)
{
   nir_builder *b = &t->b;
   nir_deref_instr *d = air_texture_deref(t, x);
   const unsigned nc = 2 + (x->array ? 1 : 0);
   nir_def *dims = nir_image_deref_size(b, nc, 32, &d->def, nir_imm_int(b, 0), .image_dim = x->dim, .image_array = x->array);
   nir_def *rg[2] = { region_x, region_y };
   nir_def *fits = NULL, *empty = NULL;
   for (unsigned axis = 0; axis < 2; axis++) {
      nir_def *end = nir_iadd(b, nir_channel(b, coord32, axis), rg[axis]);
      nir_def *ax_empty = nir_ieq_imm(b, rg[axis], 0);
      nir_def *ax_fits = nir_uge(b, nir_channel(b, dims, axis), end);
      fits = fits ? nir_iand(b, fits, ax_fits) : ax_fits;
      empty = empty ? nir_ior(b, empty, ax_empty) : ax_empty;
   }
   nir_def *mask = nir_bcsel(b, fits, nir_imm_int(b, 0), nir_imm_int(b, -1));
   nir_def *gated = nir_ior(b, coord32, nir_replicate(b, mask, nc));
   nir_def *texel = air_ib_texel(t, name, x, ptr);
   texel = nir_bcsel(b, empty, nir_imm_zero(b, 4, 32), texel);
   nir_image_deref_store(b, &d->def, air_pad4(b, gated), nir_undef(b, 1, 32), texel, nir_imm_int(b, 0),
                         .image_dim = x->dim, .image_array = x->array, .format = PIPE_FORMAT_NONE,
                         .access = x->access | (x->heap_slot ? ACCESS_NON_UNIFORM : 0), .src_type = air_tex_type(x));
}

/* static_imageblock_region's constant_uvec2_components: a constant <2 x iN> size */
static bool
air_ib_const_uvec2(LLVMValueRef v, uint32_t out[2])
{
   if (L.LLVMIsAConstantAggregateZero(v)) {
      out[0] = out[1] = 0;
      return true;
   }
   if (!L.LLVMIsAConstantDataVector(v) && !L.LLVMIsAConstantVector(v))
      return false;
   for (unsigned i = 0; i < 2; i++) {
      LLVMValueRef e = L.LLVMGetAggregateElement(v, i);
      if (!e || !L.LLVMIsAConstantInt(e))
         return false;
      out[i] = (uint32_t)L.LLVMConstIntGetZExtValue(e);
   }
   return true;
}

/* air.write_imageblock_slice_to_texture_2d[_array](texture, cell, i1 sized, <2 x iN> 0, size, coordinate, [layer,] lod,
 * i1 implicit, i32 access) */
static void
air_ib_slice_write(struct air_tr *t, const char *name, LLVMValueRef call, unsigned nargs)
{
   nir_builder *b = &t->b;
   struct air_ib *ib = t->ib;
   if (!ib)
      unsupported(t, "%s without an explicit imageblock", name);
   if (ib->why)
      unsupported(t, "%s", ib->why);
   const bool array = air_starts(name, "air.write_imageblock_slice_to_texture_2d_array.");
   if (!array && !air_starts(name, "air.write_imageblock_slice_to_texture_2d."))
      unsupported(t, "%s", name);
   if (nargs < 6 + (array ? 2 : 1))
      unsupported(t, "air.write_imageblock_slice_to_texture missing operands");
   LLVMValueRef cell = L.LLVMGetOperand(call, 1), flag = L.LLVMGetOperand(call, 2), size = L.LLVMGetOperand(call, 4),
                coord = L.LLVMGetOperand(call, 5), layer = array ? L.LLVMGetOperand(call, 6) : NULL,
                lod = L.LLVMGetOperand(call, array ? 7 : 6);
   struct air_texture *x = air_texture_of(t, L.LLVMGetOperand(call, 0), name);
   if (!x->storage)
      unsupported(t, "air.write_imageblock_slice_to_texture on a texture that is not access::write or read_write");
   if (x->dim != GLSL_SAMPLER_DIM_2D || x->array != array)
      unsupported(t, "%s on a texture of another shape", name);
   /* round 20: the slice to that level's view, its region gated by that view's size */
   struct air_texture *lx = air_level_texture(t, x, lod);
   if (lx)
      x = lx;
   if (!L.LLVMIsAConstantInt(flag))
      unsupported(t, "an imageblock slice whose size is given or not at run time");
   if (!_mesa_set_search(ib->cells, cell))
      unsupported(t, "air.write_imageblock_slice_to_texture copies a block of cells, but its pointer does not index a "
                     "threadgroup imageblock cell array");
   LLVMTypeRef sty = L.LLVMTypeOf(size);
   if (L.LLVMGetTypeKind(sty) != TY_VECTOR || L.LLVMGetVectorSize(sty) != 2 ||
       L.LLVMGetTypeKind(L.LLVMGetElementType(sty)) != TY_INTEGER)
      unsupported(t, "air.write_imageblock_slice_to_texture size operand is not a 2-lane integer vector");
   bool sized = L.LLVMConstIntGetZExtValue(flag) != 0;
   nir_def *rsize = NULL;   /* the region given at run time */
   uint32_t rconst[2];
   bool rstatic = false;
   if (!sized && L.LLVMIsAUndefValue(size) && ib->sxy[0] >= 0 && ib->tptg && L.LLVMTypeOf(ib->tptg) == sty) {
      /* whole_imageblock_extent: threads_per_threadgroup times the lane scales, in the size's type */
      if (ib->sxy_static)
         unsupported(t, "an imageblock lane scale that a static initializer's global bounds (meta's statics are not ported)");
      nir_def *tp = air_def(t, ib->tptg);
      nir_def *sc = nir_vec2(b, nir_imm_intN_t(b, ib->sxy[0], tp->bit_size), nir_imm_intN_t(b, ib->sxy[1], tp->bit_size));
      rsize = nir_u2u32(b, nir_imul(b, tp, sc));
      sized = true;
   } else if (sized && !L.LLVMIsAUndefValue(size)) {
      /* imageblock_region_is_explicit: a constant region is static (static_imageblock_region) */
      rstatic = air_ib_const_uvec2(size, rconst);
      if (!rstatic)
         rsize = nir_u2u32(b, air_def(t, size));
   }
   /* else (no size flag, or an undef size): the whole imageblock at the threadgroup's extent (never a static region on
    * the road: the local size is the pipeline's) */
   nir_def *coord32 = air_int32(t, coord);
   if (coord32->num_components < 2)
      unsupported(t, "air.write_imageblock_slice_to_texture copies a block to a texture whose destination coordinate has "
                     "%u component(s)", coord32->num_components);
   coord32 = nir_trim_vector(b, coord32, 2);
   nir_def *layer32 = array ? air_int32(t, layer) : NULL;
   if (rstatic && (uint64_t)rconst[0] * rconst[1] <= 1) {
      /* one texel (imageblock_slice_region_is_one_texel): the cell at the coordinate, gated by the region */
      nir_def *c = layer32 ? air_append(b, coord32, layer32) : coord32;
      air_ib_write_texel(t, name, x, air_def(t, cell), c, nir_imm_int(b, (int)rconst[0]), nir_imm_int(b, (int)rconst[1]));
      return;
   }
   /* rewrite_block_copy: the block's cells from cell 0, a row of the block a row of cells, each to its texel */
   nir_def *width, *total;
   bool multi_row = true;
   if (rstatic) {
      if ((uint64_t)rconst[0] * rconst[1] > ib->capacity)
         unsupported(t, "air.write_imageblock_slice_to_texture copies a %ux%u block, but the imageblock holds %u cells, so "
                        "the block names cells that do not exist", rconst[0], rconst[1], ib->capacity);
      multi_row = rconst[1] > 1;
      width = nir_imm_int(b, (int)rconst[0]);
      total = nir_imm_int(b, (int)(rconst[0] * rconst[1]));
   } else if (rsize) {
      width = nir_channel(b, rsize, 0);
      total = nir_imul(b, width, nir_channel(b, rsize, 1));
   } else {
      /* the threadgroup's extent times the cell scale the row stride carries (emitted_tile_cell_scale) */
      const uint32_t s = ib->dims_known ? 1 : (uint32_t)ib->scale;
      nir_def *ls = nir_load_workgroup_size(b);
      nir_def *w = nir_channel(b, ls, 0), *h = nir_channel(b, ls, 1);
      if (s != 1) {
         w = nir_imul_imm(b, w, s);
         h = nir_imul_imm(b, h, s);
      }
      width = w;
      total = nir_imul(b, w, h);
   }
   nir_def *stride = ib->dims_known ? nir_imm_int(b, (int)ib->dims[0])
                                    : ib->scale == 1 ? air_ib_tg_width(t) : nir_imul_imm(b, air_ib_tg_width(t), ib->scale);
   /* the loop as unstructured blocks (nir_lower_goto_ifs structures them) */
   nir_variable *ctr = nir_local_variable_create(t->impl, glsl_uint_type(), "ib_copy");
   nir_store_var(b, ctr, nir_imm_int(b, 0), 1);
   nir_block *head = air_new_block(t), *body = air_new_block(t), *done = air_new_block(t);
   nir_goto(b, head);
   b->cursor = nir_after_block(head);
   nir_def *i = nir_load_var(b, ctr);
   nir_def *dx = multi_row ? nir_umod(b, i, width) : i;
   nir_def *dy = multi_row ? nir_udiv(b, i, width) : nir_imm_int(b, 0);
   nir_def *index = multi_row ? nir_iadd(b, nir_imul(b, dy, stride), dx) : dx;
   nir_def *in_range = nir_iand(b, nir_ult(b, i, total), nir_ult_imm(b, index, ib->capacity));
   nir_goto_if(b, body, in_range, done);
   b->cursor = nir_after_block(body);
   nir_def *ptr = nir_iadd_imm(b, nir_imul_imm(b, index, ib->cell_bytes), ib->base);
   nir_def *tc = nir_iadd(b, coord32, nir_vec2(b, dx, dy));
   if (layer32)
      tc = air_append(b, tc, layer32);
   air_ib_write_texel(t, name, x, ptr, tc, nir_imm_int(b, 1), nir_imm_int(b, 1));
   nir_store_var(b, ctr, nir_iadd_imm(b, i, 1), 1);
   nir_goto(b, head);
   b->cursor = nir_after_block(done);
}

/* ---- simdgroup_matrix_8x8 (round 20) ----------------------------------------------------------------------------
 * As the translator lowers it without its cooperative-matrix path (passes/air_calls/matrix.rs: _load, _store,
 * _init_diag, _init_filled and lower_simdgroup_matrix_8x8_mac's shuffles): a <64 x T> value holds the lane's own two
 * elements in its lanes 0 and 1 (the rest undef), here a 2-component value (air_type_of's mat8). The lane l of its
 * 32-wide SIMD group owns row ((l >> 1) & 3) | ((l >> 2) & 4) and columns col0 = ((l & 1) << 1) | ((l >> 1) & 4) and
 * col0 | 1. A multiply-accumulate whose A and B are half is the translator's cooperative-matrix path (mat8_mma_eligible):
 * refused. */
struct air_mat8_lane { nir_def *sl, *base, *row, *col0; };

static struct air_mat8_lane
air_mat8_lane(nir_builder *b)
{
   struct air_mat8_lane l;
   nir_def *sg = nir_load_subgroup_invocation(b);
   l.sl = nir_iand_imm(b, sg, 31);
   l.base = nir_isub(b, sg, l.sl);
   l.row = nir_ior(b, nir_iand_imm(b, nir_ushr_imm(b, l.sl, 1), 3), nir_iand_imm(b, nir_ushr_imm(b, l.sl, 2), 4));
   l.col0 = nir_ior(b, nir_ishl_imm(b, nir_iand_imm(b, l.sl, 1), 1), nir_iand_imm(b, nir_ushr_imm(b, l.sl, 1), 4));
   return l;
}

/* the element type of a <64 x T> operand (16 or 32-bit float) */
static unsigned
air_mat8_bits(struct air_tr *t, LLVMTypeRef ty, const char *what)
{
   if (L.LLVMGetTypeKind(ty) != TY_VECTOR || L.LLVMGetVectorSize(ty) != 64)
      unsupported(t, "air.simdgroup_matrix %s is not a 64-lane composite", what);
   const unsigned k = L.LLVMGetTypeKind(L.LLVMGetElementType(ty));
   if (k != TY_HALF && k != TY_FLOAT)
      unsupported(t, "air.simdgroup_matrix %s of an element other than half or float", what);
   return k == TY_HALF ? 16 : 32;
}

/* a block's addressing (MatrixBlockAddress): the element (row, col) is (row + row origin) * row stride + (col + col
 * origin) * col stride elements past the pointer, in the index type ib */
struct air_mat8_addr { nir_def *col_stride, *row_stride, *col_origin, *row_origin; unsigned ib; };

/* simdgroup_matrix_address_for_call: the descriptor ABI (dims, <2 x iN> strides, [<2 x iN> origin]) or the classic
 * one (iN elements_per_row, <2 x iN> origin, i1 transpose) */
static struct air_mat8_addr
air_mat8_address(struct air_tr *t, LLVMValueRef call, unsigned first, const char *what)
{
   nir_builder *b = &t->b;
   const unsigned nargs = L.LLVMGetNumArgOperands(call);
   struct air_mat8_addr a;
   if (nargs < first + 1)
      unsupported(t, "air.simdgroup_matrix_8x8_%s has no descriptor operands", what);
   LLVMValueRef d0 = L.LLVMGetOperand(call, first);
   if (L.LLVMGetTypeKind(L.LLVMTypeOf(d0)) == TY_VECTOR) {
      if (nargs < first + 2)
         unsupported(t, "air.simdgroup_matrix_8x8_%s descriptor ABI needs a stride vector", what);
      LLVMValueRef st = L.LLVMGetOperand(call, first + 1);
      LLVMTypeRef sty = L.LLVMTypeOf(st);
      if (L.LLVMGetTypeKind(sty) != TY_VECTOR || L.LLVMGetVectorSize(sty) < 2 || L.LLVMGetTypeKind(L.LLVMGetElementType(sty)) != TY_INTEGER)
         unsupported(t, "simdgroup_matrix stride descriptor is not two-component");
      a.ib = L.LLVMGetIntTypeWidth(L.LLVMGetElementType(sty));
      nir_def *sv = air_def(t, st);
      a.col_stride = nir_channel(b, sv, 0);
      a.row_stride = nir_channel(b, sv, 1);
      if (nargs >= first + 3) {
         LLVMValueRef org = L.LLVMGetOperand(call, first + 2);
         if (L.LLVMTypeOf(org) != sty)
            unsupported(t, "simdgroup_matrix origin is not the strides' type");
         nir_def *ov = air_def(t, org);
         a.col_origin = nir_channel(b, ov, 0);
         a.row_origin = nir_channel(b, ov, 1);
      } else {
         a.col_origin = a.row_origin = nir_imm_intN_t(b, 0, a.ib);
      }
   } else {
      if (nargs < first + 3)
         unsupported(t, "air.simdgroup_matrix_8x8_%s classic ABI expects (i64 elements_per_row, <2 x i64> origin, i1 transpose)", what);
      LLVMValueRef epr = d0, origin = L.LLVMGetOperand(call, first + 1), transpose = L.LLVMGetOperand(call, first + 2);
      LLVMTypeRef oty = L.LLVMTypeOf(origin);
      if (L.LLVMGetTypeKind(oty) != TY_VECTOR || L.LLVMGetVectorSize(oty) < 2 || L.LLVMGetTypeKind(L.LLVMGetElementType(oty)) != TY_INTEGER)
         unsupported(t, "simdgroup_matrix origin is not two-component");
      if (L.LLVMTypeOf(epr) != L.LLVMGetElementType(oty))
         unsupported(t, "simdgroup_matrix elements_per_row is not the origin's integer type");
      a.ib = L.LLVMGetIntTypeWidth(L.LLVMGetElementType(oty));
      nir_def *o = air_def(t, origin);
      a.col_origin = nir_channel(b, o, 0);
      a.row_origin = nir_channel(b, o, 1);
      a.row_stride = air_def(t, epr);
      a.col_stride = nir_imm_intN_t(b, 1, a.ib);
      if (!L.LLVMIsAConstantInt(transpose)) {
         nir_def *tr = air_def(t, transpose);
         nir_def *cs = nir_bcsel(b, tr, a.row_stride, a.col_stride), *rs = nir_bcsel(b, tr, a.col_stride, a.row_stride);
         nir_def *co = nir_bcsel(b, tr, a.row_origin, a.col_origin), *ro = nir_bcsel(b, tr, a.col_origin, a.row_origin);
         a.col_stride = cs; a.row_stride = rs; a.col_origin = co; a.row_origin = ro;
      } else if (L.LLVMConstIntGetZExtValue(transpose)) {
         nir_def *x = a.col_stride; a.col_stride = a.row_stride; a.row_stride = x;
         x = a.col_origin; a.col_origin = a.row_origin; a.row_origin = x;
      }
   }
   if (a.ib != 32 && a.ib != 64)
      unsupported(t, "a simdgroup_matrix index of %u bits", a.ib);
   return a;
}

/* simdgroup_matrix_elem_ptr: the element (row, col) (MatrixBlockAddress::axis: the coordinate widened, sign-extended to
 * 64 bits, the origin added, times the stride) */
static struct air_val *
air_mat8_elem(struct air_tr *t, LLVMValueRef ptrv, const struct air_mat8_addr *a, unsigned bits, nir_def *row, nir_def *col)
{
   nir_builder *b = &t->b;
   struct air_val *ptr = air_get(t, ptrv);
   if (ptr->kind != AIR_GLOBAL && ptr->kind != AIR_SHARED && ptr->kind != AIR_SSBO)
      unsupported(t, "an air.simdgroup_matrix block that is not in device, constant or threadgroup memory");
   nir_def *r = a->ib == 32 ? row : nir_i2i64(b, row), *c = a->ib == 32 ? col : nir_i2i64(b, col);
   nir_def *index = nir_iadd(b, nir_imul(b, nir_iadd(b, r, a->row_origin), a->row_stride),
                             nir_imul(b, nir_iadd(b, c, a->col_origin), a->col_stride));
   const unsigned pb = ptr->kind == AIR_SSBO ? ptr->def->bit_size : air_vdef(t, ptr)->bit_size;
   nir_def *off = nir_imul_imm(b, air_resize(b, index, pb, true), bits / 8);
   return air_derive(air_make(t, nir_iadd(b, ptr->def, off), ptr->kind, bits / 8), ptr, off);
}

static bool
air_mat8_call(struct air_tr *t, const char *name, LLVMValueRef call)
{
   if (!air_starts(name, "air.simdgroup_matrix_8x8_"))
      return false;
   nir_builder *b = &t->b;
   const unsigned nargs = L.LLVMGetNumArgOperands(call);
   if (air_starts(name, "air.simdgroup_matrix_8x8_load.")) {
      const unsigned bits = air_mat8_bits(t, L.LLVMTypeOf(call), "load result");
      const struct air_mat8_addr ad = air_mat8_address(t, call, 1, "load");
      struct air_mat8_lane l = air_mat8_lane(b);
      nir_def *v[2];
      for (unsigned slot = 0; slot < 2; slot++) {
         nir_def *col = slot ? nir_ior_imm(b, l.col0, 1) : l.col0;
         v[slot] = air_load_mem(t, air_mat8_elem(t, L.LLVMGetOperand(call, 0), &ad, bits, l.row, col), 1, bits, bits / 8);
      }
      air_set(t, call, nir_vec2(b, v[0], v[1]), AIR_VALUE, 0);
      return true;
   }
   if (air_starts(name, "air.simdgroup_matrix_8x8_store.")) {
      if (nargs < 4)
         unsupported(t, "air.simdgroup_matrix_8x8_store expects >=4 operands, got %u", nargs);
      LLVMValueRef m = L.LLVMGetOperand(call, 0);
      const unsigned bits = air_mat8_bits(t, L.LLVMTypeOf(m), "store value");
      const struct air_mat8_addr ad = air_mat8_address(t, call, 2, "store");
      nir_def *mv = air_def(t, m);
      struct air_mat8_lane l = air_mat8_lane(b);
      for (unsigned slot = 0; slot < 2; slot++) {
         nir_def *col = slot ? nir_ior_imm(b, l.col0, 1) : l.col0;
         air_store_mem(t, air_mat8_elem(t, L.LLVMGetOperand(call, 1), &ad, bits, l.row, col), nir_channel(b, mv, slot), bits / 8);
      }
      return true;
   }
   if (air_starts(name, "air.simdgroup_matrix_8x8_init_diag.") || air_starts(name, "air.simdgroup_matrix_8x8_init_filled.")) {
      if (nargs != 1)
         unsupported(t, "%s expects 1 operand, got %u", name, nargs);
      const unsigned bits = air_mat8_bits(t, L.LLVMTypeOf(call), "init result");
      nir_def *x = air_def(t, L.LLVMGetOperand(call, 0));
      if (x->bit_size != bits)
         unsupported(t, "%s of another element type", name);
      nir_def *v[2] = { x, x };
      if (air_starts(name, "air.simdgroup_matrix_8x8_init_diag.")) {
         struct air_mat8_lane l = air_mat8_lane(b);
         for (unsigned slot = 0; slot < 2; slot++) {
            nir_def *col = slot ? nir_ior_imm(b, l.col0, 1) : l.col0;
            v[slot] = nir_bcsel(b, nir_ieq(b, l.row, col), x, nir_imm_zero(b, 1, bits));
         }
      }
      air_set(t, call, nir_vec2(b, v[0], v[1]), AIR_VALUE, 0);
      return true;
   }
   if (air_starts(name, "air.simdgroup_matrix_8x8_multiply_accumulate.")) {
      /* air_intrinsics::matrix8_intrinsic: air.simdgroup_matrix_8x8_multiply_accumulate.<result>.<lhs>.<rhs>.<acc> */
      char f[6][48] = { { 0 } };
      unsigned nf = 0;
      for (const char *p = name; nf < 6;) {
         const char *dot = strchr(p, '.');
         const size_t k = dot ? (size_t)(dot - p) : strlen(p);
         if (k >= sizeof f[0])
            unsupported(t, "%s", name);
         memcpy(f[nf++], p, k);
         if (!dot)
            break;
         p = dot + 1;
      }
      unsigned kind[4];   /* result, lhs, rhs, acc: 16 or 32 */
      for (unsigned i = 0; i < 4; i++) {
         if (nf != 6 || (strcmp(f[2 + i], "v64f32") && strcmp(f[2 + i], "v64f16")))
            unsupported(t, "%s (a matrix of bfloat or 8-bit floats)", name);
         kind[i] = strcmp(f[2 + i], "v64f16") ? 32 : 16;
      }
      if (kind[1] == 16 && kind[2] == 16)
         unsupported(t, "an 8x8 multiply of half matrices (the translator's cooperative-matrix path is not ported; with "
                        "its NVMTL_MATRIX8_SHUFFLE the translator takes the shuffles there, on the SPIR-V road)");
      if (nargs != 3)
         unsupported(t, "air.simdgroup_matrix_8x8_multiply_accumulate expects 3 operands, got %u", nargs);
      if (air_mat8_bits(t, L.LLVMTypeOf(call), "result") != kind[0])
         unsupported(t, "air.simdgroup_matrix result is not v64f16 or v64f32");
      nir_def *op[3];
      for (unsigned i = 0; i < 3; i++) {
         LLVMValueRef a = L.LLVMGetOperand(call, i);
         if (air_mat8_bits(t, L.LLVMTypeOf(a), "operand") != kind[1 + i])
            unsupported(t, "%s operand %u does not match its ABI element type", name, i);
         op[i] = air_def(t, a);
      }
      const bool all16 = kind[0] == 16 && kind[1] == 16 && kind[2] == 16 && kind[3] == 16;
      const unsigned ab = all16 ? 16 : 32;   /* arithmetic_elem */
      struct air_mat8_lane l = air_mat8_lane(b);
      nir_def *a_key = nir_iand_imm(b, l.sl, 0x16), *b_key = nir_iand_imm(b, l.sl, 0x09);
      nir_def *own[3][2];
      for (unsigned i = 0; i < 3; i++)
         for (unsigned slot = 0; slot < 2; slot++) {
            nir_def *raw = nir_channel(b, op[i], slot);
            own[i][slot] = raw->bit_size == ab ? raw : ab == 32 ? nir_f2f32(b, raw) : nir_f2f16(b, raw);
         }
      nir_def *acc[2] = { own[2][0], own[2][1] };
      for (unsigned k = 0; k < 8; k++) {
         const unsigned abits = ((k & 4) << 1) | ((k >> 1) & 1), bbits = ((k & 3) << 1) | ((k & 4) << 2);
         nir_def *a_owner = nir_iadd(b, l.base, nir_ior_imm(b, a_key, abits));
         nir_def *b_owner = nir_iadd(b, l.base, nir_ior_imm(b, b_key, bbits));
         nir_def *av = nir_shuffle(b, own[0][k & 1], a_owner);
         for (unsigned slot = 0; slot < 2; slot++) {
            nir_def *bv = nir_shuffle(b, own[1][slot], b_owner);
            acc[slot] = nir_ffma(b, av, bv, acc[slot]);
         }
      }
      for (unsigned slot = 0; slot < 2; slot++)
         if (acc[slot]->bit_size != kind[0])
            acc[slot] = kind[0] == 16 ? nir_f2f16(b, acc[slot]) : nir_f2f32(b, acc[slot]);
      air_set(t, call, nir_vec2(b, acc[0], acc[1]), AIR_VALUE, 0);
      return true;
   }
   unsupported(t, "%s", name);
}

static void
air_call(struct air_tr *t, LLVMValueRef call)
{
   nir_builder *b = &t->b;
   LLVMValueRef callee = L.LLVMGetCalledValue(call);
   if (!callee || !L.LLVMIsAFunction(callee))
      unsupported(t, "an indirect call");
   const char *name = air_name(callee, NULL);
   unsigned nargs = L.LLVMGetNumArgOperands(call);
   LLVMTypeRef rlty = L.LLVMTypeOf(call);
   bool returns = L.LLVMGetTypeKind(rlty) != TY_VOID;

   if (!L.LLVMIsDeclaration(callee))
      unsupported(t, "a call to %s, which LLVM did not inline", name);
   if (t->tess && callee == t->tess_cp_fn) {
      air_tess_cp_call(t, call);
      return;
   }

   if (!strcmp(name, "air.discard_fragment")) {
      /* a demote, as the translator's (OpDemoteToHelperInvocation): derivatives after it stay defined */
      if (t->stage != NVMTL_AIR_NIR_STAGE_FRAGMENT)
         unsupported(t, "discard_fragment outside a fragment function");
      nir_demote(b);
      t->fragment_flags |= NVMTL_AIR_NIR_FS_DISCARD;
      return;
   }

   /* round 19: a coherent load or store (air.{load,store}.{device,system}_coherent.*, MPS's single-pass scan), as the
    * translator emits it (native/emitter/ops/air_calls.rs is_coherent_air_store/load): a plain OpLoad or OpStore through
    * the pointer, as an LLVM load or store of the type's alignment */
   if ((air_starts(name, "air.store.device_coherent.") || air_starts(name, "air.store.system_coherent.")) && !returns) {
      if (nargs != 2)
         unsupported(t, "native emitter: %s expects 2 operands", name);
      LLVMValueRef v = L.LLVMGetOperand(call, 0);
      air_store(t, air_get(t, L.LLVMGetOperand(call, 1)), v, L.LLVMABIAlignmentOfType(t->layout, L.LLVMTypeOf(v)));
      return;
   }
   if ((air_starts(name, "air.load.device_coherent.") || air_starts(name, "air.load.system_coherent.")) && returns) {
      if (nargs != 1)
         unsupported(t, "native emitter: %s expects 1 operand", name);
      air_load(t, call, air_get(t, L.LLVMGetOperand(call, 0)), rlty, L.LLVMABIAlignmentOfType(t->layout, rlty));
      return;
   }

   /* round 19: a programmable sample position, as the translator reads it (passes/air_calls/sample_positions.rs): the
    * fragment's push range at 96, eight float2s 8 bytes apart (the plugin pushes the draw's pattern there,
    * nvmtl_sample_positions.h), the index checked below 8 (0 read past it) */
   if (!strcmp(name, "air.get_sample_position.v2f32")) {
      if (t->stage != NVMTL_AIR_NIR_STAGE_FRAGMENT)
         unsupported(t, "air.get_sample_position requires a fragment render-pass payload");
      if (nargs != 2)
         unsupported(t, "air.get_sample_position expects index and constant flags");
      LLVMValueRef fl = L.LLVMGetOperand(call, 1), ix = L.LLVMGetOperand(call, 0);
      if (!L.LLVMIsAConstantInt(fl) || L.LLVMConstIntGetZExtValue(fl) != 0)
         unsupported(t, "air.get_sample_position supports only the authored flags=0 ABI");
      const struct air_type rty = air_type_of(t, rlty);
      if (!returns || air_is_aggregate(rlty) || !rty.is_float || rty.bits != 32 || rty.components != 2)
         unsupported(t, "air.get_sample_position result must be float2");
      if (L.LLVMGetTypeKind(L.LLVMTypeOf(ix)) != TY_INTEGER || L.LLVMGetIntTypeWidth(L.LLVMTypeOf(ix)) != 32 ||
          L.LLVMGetTypeKind(L.LLVMTypeOf(fl)) != TY_INTEGER || L.LLVMGetIntTypeWidth(L.LLVMTypeOf(fl)) != 32)
         unsupported(t, "air.get_sample_position index must be a 32-bit integer");
      if (L.LLVMIsAConstantInt(ix) && L.LLVMConstIntGetZExtValue(ix) >= 8)
         unsupported(t, "air.get_sample_position index exceeds the eight-position payload");
      nir_def *i = air_vdef(t, air_get(t, ix));
      nir_def *within = nir_ult_imm(b, i, 8);
      nir_def *safe = nir_bcsel(b, within, i, nir_imm_int(b, 0));
      nir_def *v = nir_load_push_constant(b, 2, 32, nir_imul_imm(b, safe, 8), .base = 96, .range = 64);
      t->sample_positions = true;
      air_set(t, call, nir_bcsel(b, within, v, nir_imm_zero(b, 2, 32)), AIR_VALUE, 0);
      return;
   }

   /* round 20: simdgroup_matrix_8x8 (air_mat8_call) */
   if (air_mat8_call(t, name, call))
      return;

   /* round 20: a kernel's explicit imageblock (air_ib_data, air_ib_slice_write); its extent as the translator gives it
    * (dispatch_texture.rs lower_get_imageblock_extent: the local size's specialization constant, at the result's width) */
   if (!strcmp(name, "air.imageblock_data")) {
      air_ib_data(t, call);
      return;
   }
   if (air_starts(name, "air.write_imageblock_slice_to_texture") && !returns) {
      air_ib_slice_write(t, name, call, nargs);
      return;
   }
   if ((!strcmp(name, "air.get_imageblock_width") || !strcmp(name, "air.get_imageblock_height")) && returns && !nargs &&
       t->stage == NVMTL_AIR_NIR_STAGE_KERNEL && !t->ib_zero) {
      const struct air_type et = air_type_of(t, rlty);
      if (et.is_float || et.is_pointer || et.components != 1)
         unsupported(t, "%s that does not give one integer", name);
      nir_def *e = nir_channel(b, nir_load_workgroup_size(b), name[strlen("air.get_imageblock_")] == 'h');
      air_set(t, call, air_resize(b, e, et.bits, false), AIR_VALUE, 0);
      return;
   }

   /* round 19: a tile function's implicit imageblock, for its reflection only (ib_zero above) */
   if (air_starts(name, "air.load.implicit_imageblock.") || air_starts(name, "air.store.implicit_imageblock.") ||
       !strcmp(name, "air.get_imageblock_samples")) {
      if (!t->ib_zero)
         unsupported(t, "%s outside a tile function's reflection", name);
      if (returns) {
         const struct air_type zt = air_type_of(t, rlty);
         if (air_is_aggregate(rlty) || zt.is_pointer || !zt.components)
            unsupported(t, "%s of this type", name);
         air_set(t, call, nir_imm_zero(b, zt.components, zt.bits), AIR_VALUE, 0);
      }
      return;
   }

   struct air_val *tex_result;
   if (air_texture_call(t, name, call, nargs, &tex_result)) {
      if (returns) {
         if (!tex_result)
            unsupported(t, "%s gives no value here", name);
         air_set_val(t, call, tex_result);
      }
      return;
   }
   struct air_type rt = { 0 };
   if (returns)
      rt = air_type_of(t, rlty);

   /* operands that are plain values; pointers stay with their kinds */
   nir_def *s[8] = { NULL };
   bool value_args = !air_starts(name, "llvm.mem") && !air_starts(name, "air.atomic.") &&
                     !air_starts(name, "llvm.lifetime") && !air_starts(name, "llvm.dbg") &&
                     !air_starts(name, "llvm.experimental") && !air_starts(name, "llvm.invariant") &&
                     !air_starts(name, "llvm.assume");
   if (value_args) {
      if (nargs > 8)
         unsupported(t, "a call to %s with %u operands", name, nargs);
      for (unsigned i = 0; i < nargs; i++) {
         struct air_val *v = air_get(t, L.LLVMGetOperand(call, i));
         s[i] = air_vdef(t, v);
      }
   }

   nir_def *r = NULL;
   if (air_starts(name, "llvm.")) {
      bool handled;
      r = air_llvm_intrinsic(t, name, call, s, nargs, &handled);
      if (!handled)
         unsupported(t, "the LLVM intrinsic %s", name);
   } else if (air_starts(name, "air.wg.barrier") || air_starts(name, "air.simdgroup.barrier")) {
      uint64_t flags = 0, scope = 1;
      if (nargs >= 1 && L.LLVMIsAConstantInt(L.LLVMGetOperand(call, 0)))
         flags = L.LLVMConstIntGetZExtValue(L.LLVMGetOperand(call, 0));
      if (nargs >= 2 && L.LLVMIsAConstantInt(L.LLVMGetOperand(call, 1)))
         scope = L.LLVMConstIntGetZExtValue(L.LLVMGetOperand(call, 1));
      bool simd = air_starts(name, "air.simdgroup.");
      air_barrier(t, flags, simd ? SCOPE_SUBGROUP : SCOPE_WORKGROUP, simd ? SCOPE_SUBGROUP : air_scope(scope));
   } else if (air_starts(name, "air.atomic.fence")) {
      uint64_t flags = 0, scope = 1;
      if (nargs >= 1 && L.LLVMIsAConstantInt(L.LLVMGetOperand(call, 0)))
         flags = L.LLVMConstIntGetZExtValue(L.LLVMGetOperand(call, 0));
      if (nargs >= 3 && L.LLVMIsAConstantInt(L.LLVMGetOperand(call, 2)))
         scope = L.LLVMConstIntGetZExtValue(L.LLVMGetOperand(call, 2));
      air_barrier(t, flags, SCOPE_NONE, air_scope(scope));
   } else if (air_starts(name, "air.atomic.")) {
      bool void_result;
      r = air_atomic(t, name + strlen("air.atomic."), call, nargs, &void_result);
      if (void_result)
         r = NULL;
   } else if (air_starts(name, "air.convert.")) {
      if (!returns || nargs != 1)
         unsupported(t, "%s", name);
      r = air_convert(t, name + strlen("air.convert."), s[0], &rt);
   } else if ((air_starts(name, "air.pack.") || air_starts(name, "air.unpack.")) && returns && nargs == 1) {
      r = air_pack(t, name, s[0], &rt);
   } else if (air_starts(name, "air.get_simdgroup_size.") && nargs == 0 && returns) {
      /* the SIMD-group's width, as the translator gives it (integer_simd.rs: the constant 32 of the result's width) */
      if (rt.is_float || rt.is_pointer || rt.components != 1)
         unsupported(t, "%s that does not give one integer", name);
      r = nir_imm_intN_t(b, 32, rt.bits);
   } else if (air_starts(name, "air.get_") && nargs == 1) {
      /* OpenCL's work-item functions, as Apple's OpenCL compiler writes them in AIR */
      static const struct { const char *cl, *metal; } map[] = {
         { "global_id.", "air.thread_position_in_grid" },
         { "local_id.", "air.thread_position_in_threadgroup" },
         { "group_id.", "air.threadgroup_position_in_grid" },
         { "local_size.", "air.threads_per_threadgroup" },
         { "global_size.", "air.threads_per_grid" },
         { "num_groups.", "air.threadgroups_per_grid" },
      };
      nir_def *v = NULL;
      for (unsigned i = 0; i < ARRAY_SIZE(map) && !v; i++) {
         if (air_starts(name + strlen("air.get_"), map[i].cl))
            v = air_builtin(t, map[i].metal);
      }
      if (!v)
         unsupported(t, "the AIR function %s", name);
      r = nir_vector_extract(b, v, nir_u2u32(b, s[0]));
   } else if (air_starts(name, "air.is_uniform.") && returns && nargs == 1) {
      /* whether the value is the same in every thread of the SIMD-group (Apple's compiler writes it for
       * metal::uniform<T>, mostly to feed llvm.assume) */
      nir_def *v = s[0];
      if (v->bit_size == 1)
         v = nir_b2i32(b, v);
      else if (v->bit_size < 32)
         v = nir_u2u32(b, v);
      nir_def *same = nir_imm_true(b);
      for (unsigned i = 0; i < v->num_components; i++)
         same = nir_iand(b, same, nir_vote_ieq(b, 1, nir_channel(b, v, i)));
      r = same;
   } else if (air_starts(name, "air.simd_") || air_starts(name, "air.quad_")) {
      if (!returns)
         unsupported(t, "%s gives no value", name);
      r = air_simd(t, name, call, s, nargs, &rt);
   } else if (air_starts(name, "air.any.") || air_starts(name, "air.all.")) {
      const bool any = air_starts(name, "air.any.");
      nir_def *v = s[0]->bit_size == 1 ? s[0] : nir_ine_imm(b, s[0], 0);
      r = nir_channel(b, v, 0);
      for (unsigned i = 1; i < v->num_components; i++)
         r = any ? nir_ior(b, r, nir_channel(b, v, i)) : nir_iand(b, r, nir_channel(b, v, i));
   } else if (air_starts(name, "air.")) {
      /* air.[fast_]<function>.<type> or air.<function>.<s|u>.<type> */
      char fn[48];
      const char *p = name + 4;
      t->math_fast = air_starts(p, "fast_");
      if (t->math_fast)
         p += 5;
      const char *dot = strchr(p, '.');
      if (!dot || (size_t)(dot - p) >= sizeof fn)
         unsupported(t, "the AIR function %s", name);
      memcpy(fn, p, dot - p);
      fn[dot - p] = 0;
      bool sign_s = air_starts(dot, ".s."), sign_u = air_starts(dot, ".u.");
      bool float_args = nargs > 0 && L.LLVMGetTypeKind(L.LLVMTypeOf(L.LLVMGetOperand(call, 0))) != TY_POINTER &&
                        air_type_of(t, L.LLVMTypeOf(L.LLVMGetOperand(call, 0))).is_float;
      if (!strcmp(fn, "sincos") && nargs == 2) {
         /* air.[fast_]sincos(x, ptr cos): sin returned, cos stored */
         struct air_val *p = air_get(t, L.LLVMGetOperand(call, 1));
         nir_def *x = s[0]->bit_size == 32 ? s[0] : nir_f2f32(b, s[0]);
         nir_def *c = nir_fcos(b, x);
         air_store_mem(t, p, s[0]->bit_size == 32 ? c : nir_f2fN(b, c, s[0]->bit_size), s[0]->bit_size / 8);
         r = air_narrow(b, nir_fsin(b, x), s[0]->bit_size);
      } else if (float_args && !sign_s && !sign_u)
         r = air_float_function(t, fn, s, nargs, &rt);
      else
         r = air_integer_function(t, fn, sign_s, s, nargs);
      if (!r)
         unsupported(t, "the AIR function %s", name);
   } else {
      unsupported(t, "a call to %s", name);
   }

   if (returns) {
      if (!r)
         unsupported(t, "%s gives no value here", name);
      if (rt.bits == 1 && r->bit_size != 1)
         r = nir_ine_imm(b, r, 0);
      else if (r->bit_size != rt.bits)
         r = rt.is_float ? nir_f2fN(b, r, rt.bits) : nir_u2uN(b, r, rt.bits);
      if (r->num_components != rt.components)
         unsupported(t, "%s gives %u components where LLVM expects %u", name, r->num_components, rt.components);
      air_set(t, call, r, AIR_VALUE, 0);
   }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Instructions and the CFG                                                                                           */

static struct air_block *
air_block(struct air_tr *t, LLVMBasicBlockRef bb, struct list_head *work)
{
   struct hash_entry *e = _mesa_hash_table_search(t->blocks, bb);
   if (e)
      return e->data;
   struct air_block *blk = rzalloc(t->mem, struct air_block);
   blk->llvm = bb;
   blk->nir = nir_block_create(t->impl);
   exec_list_push_tail(&t->impl->body, &blk->nir->cf_node.node);
   blk->nir->cf_node.parent = &t->impl->cf_node;
   _mesa_hash_table_insert(t->blocks, bb, blk);
   list_addtail(&blk->link, work);
   return blk;
}

/* round 12: a choice of texture handles made of a and b (each a texture or a choice), the arm index cb ? a's : b's */
static struct air_val *
air_texchoice_of(struct air_tr *t, nir_def *c, struct air_val *x, struct air_val *y)
{
   struct air_texchoice *ch = rzalloc(t->mem, struct air_texchoice);
   nir_def *ix[2];
   struct air_val *in[2] = { x, y };
   for (unsigned k = 0; k < 2; k++) {
      struct air_val *v = in[k];
      if (v->kind == AIR_TEXTURE) {
         unsigned j = 0;
         while (j < ch->n && ch->arm[j] != v->res)
            j++;
         if (j == ch->n) {
            if (ch->n >= AIR_CHOICE_ARMS)
               unsupported(t, "a choice among more than %u texture handles", AIR_CHOICE_ARMS);
            ch->arm[ch->n++] = v->res;
         }
         ix[k] = nir_imm_int(&t->b, (int)j);
      } else {
         unsupported(t, "a select of a choice of texture handles (a choice nested in a choice)");
      }
   }
   struct air_val *r = air_make(t, nir_bcsel(&t->b, c, ix[0], ix[1]), AIR_TEXCHOICE, 1);
   r->res = ch;
   return r;
}

static struct air_val *
air_select(struct air_tr *t, nir_def *c, struct air_val *x, struct air_val *y)
{
   if (x->kind == AIR_TEXTURE && y->kind == AIR_TEXTURE && x->res != y->res &&
       !((struct air_texture *)x->res)->absent && !((struct air_texture *)y->res)->absent)
      return air_texchoice_of(t, c, x, y);
   if (x->kind != y->kind)
      unsupported(t, "a select between pointers of two kinds");
   if (x->kind == AIR_SSBO && x->desc == y->desc) {
      /* two places in one descriptor buffer: the offset chosen (the translator's module chooses the element) */
      struct air_val *r = air_make(t, nir_bcsel(&t->b, c, x->def, y->def), AIR_SSBO, MIN2(x->align, y->align));
      r->desc = x->desc;
      r->desc_ro = x->desc_ro;
      /* the raw form stores through each arm under its own guard (emit_selected_raw_store): the same when both arms
       * are guarded alike; arms of which one is guarded and one not are not followed (a guarded store refuses) */
      if (x->off64 && y->off64 && x->wide == y->wide) {
         r->off64 = nir_bcsel(&t->b, c, x->off64, y->off64);
         r->wide = x->wide;
      }
      return r;
   }
   if ((x->kind == AIR_TEXTURE || x->kind == AIR_SAMPLER) && x->res == y->res)
      return x;   /* the same handle either way */
   if (x->kind != AIR_AGGREGATE) {
      struct air_val *r = air_make(t, nir_bcsel(&t->b, c, air_vdef(t, x), air_vdef(t, y)), x->kind, MIN2(x->align, y->align));
      if (r->kind == AIR_GLOBAL)
         r->nbase = r->def;   /* the translator reads a chosen pointer through its device address, guarded by it */
      return r;
   }
   if (x->num_elems != y->num_elems)
      unsupported(t, "a select between two shapes of aggregate");
   struct air_val *r = air_aggregate(t, x->num_elems);
   for (unsigned i = 0; i < x->num_elems; i++)
      r->elems[i] = air_select(t, c, x->elems[i], y->elems[i]);
   return r;
}

static void
air_instruction(struct air_tr *t, LLVMValueRef inst)
{
   nir_builder *b = &t->b;
   int op = L.LLVMGetInstructionOpcode(inst);
   LLVMTypeRef lty = L.LLVMTypeOf(inst);
   t->instructions++;

   switch (op) {
   case OP_ADD: case OP_SUB: case OP_MUL: case OP_UDIV: case OP_SDIV: case OP_UREM: case OP_SREM: case OP_SHL:
   case OP_LSHR: case OP_ASHR: case OP_AND: case OP_OR: case OP_XOR: case OP_FADD: case OP_FSUB: case OP_FMUL:
   case OP_FDIV: case OP_FREM: {
      struct air_val *x = air_get(t, L.LLVMGetOperand(inst, 0)), *y = air_get(t, L.LLVMGetOperand(inst, 1));
      struct air_type ty = air_type_of(t, lty);
      nir_def *xd = air_vdef(t, x), *yd = air_vdef(t, y);
      if (ty.width != ty.bits && !ty.is_float) {
         if (op == OP_SDIV || op == OP_SREM || op == OP_ASHR)
            xd = air_signed(b, xd, ty.width);
         if (op == OP_SDIV || op == OP_SREM)
            yd = air_signed(b, yd, ty.width);
      }
      air_set(t, inst, air_canon(b, air_binop(t, op, xd, yd), ty.width), AIR_VALUE, 0);
      return;
   }
   case OP_FNEG:
      air_set(t, inst, nir_fneg(b, air_def(t, L.LLVMGetOperand(inst, 0))), AIR_VALUE, 0);
      return;
   case OP_FREEZE:
      air_set_val(t, inst, air_get(t, L.LLVMGetOperand(inst, 0)));
      return;
   case OP_EXTRACTVALUE: {
      struct air_val *v = air_get(t, L.LLVMGetOperand(inst, 0));
      unsigned n = L.LLVMGetNumIndices(inst);
      const unsigned *idx = L.LLVMGetIndices(inst);
      for (unsigned i = 0; i < n; i++) {
         if (v->kind != AIR_AGGREGATE || idx[i] >= v->num_elems)
            unsupported(t, "an extractvalue outside its aggregate");
         v = v->elems[idx[i]];
      }
      air_set_val(t, inst, v);
      return;
   }
   case OP_INSERTVALUE: {
      /* a copy of the aggregate down the indices, the element at their end replaced */
      struct air_val *root = air_get(t, L.LLVMGetOperand(inst, 0)), *elem = air_get(t, L.LLVMGetOperand(inst, 1));
      unsigned n = L.LLVMGetNumIndices(inst);
      const unsigned *idx = L.LLVMGetIndices(inst);
      if (!n)
         unsupported(t, "an insertvalue without indices");
      struct air_val *copy = NULL, *parent = NULL;
      for (unsigned i = 0; i < n; i++) {
         if (root->kind != AIR_AGGREGATE || idx[i] >= root->num_elems)
            unsupported(t, "an insertvalue outside its aggregate");
         struct air_val *c = air_aggregate(t, root->num_elems);
         memcpy(c->elems, root->elems, root->num_elems * sizeof *c->elems);
         if (parent)
            parent->elems[idx[i - 1]] = c;
         else
            copy = c;
         parent = c;
         root = root->elems[idx[i]];
      }
      parent->elems[idx[n - 1]] = elem;
      air_set_val(t, inst, copy);
      return;
   }
   case OP_ICMP: {
      struct air_val *x = air_get(t, L.LLVMGetOperand(inst, 0)), *y = air_get(t, L.LLVMGetOperand(inst, 1));
      if (air_vdef(t, x)->bit_size != air_vdef(t, y)->bit_size)
         unsupported(t, "a comparison of pointers of two kinds");
      int pred = L.LLVMGetICmpPredicate(inst);
      unsigned width = air_width_of(t, L.LLVMGetOperand(inst, 0));
      nir_def *xd = air_vdef(t, x), *yd = air_vdef(t, y);
      if (pred >= ICMP_SGT) {
         xd = air_signed(b, xd, width);
         yd = air_signed(b, yd, width);
      }
      air_set(t, inst, air_icmp(t, pred, xd, yd), AIR_VALUE, 0);
      return;
   }
   case OP_FCMP:
      air_set(t, inst, air_fcmp(t, L.LLVMGetFCmpPredicate(inst), air_def(t, L.LLVMGetOperand(inst, 0)),
                                air_def(t, L.LLVMGetOperand(inst, 1))), AIR_VALUE, 0);
      return;
   case OP_SELECT: {
      nir_def *c = air_def(t, L.LLVMGetOperand(inst, 0));
      air_set_val(t, inst, air_select(t, c, air_get(t, L.LLVMGetOperand(inst, 1)), air_get(t, L.LLVMGetOperand(inst, 2))));
      return;
   }
   case OP_TRUNC: case OP_ZEXT: case OP_SEXT: case OP_FPTOUI: case OP_FPTOSI: case OP_UITOFP: case OP_SITOFP:
   case OP_FPTRUNC: case OP_FPEXT: {
      struct air_type to = air_type_of(t, lty);
      LLVMValueRef src = L.LLVMGetOperand(inst, 0);
      nir_def *x = air_def(t, src);
      if (op == OP_SEXT || op == OP_SITOFP)
         x = air_signed(b, x, air_width_of(t, src));
      air_set(t, inst, air_canon(b, air_cast(t, op, x, &to), to.width), AIR_VALUE, 0);
      return;
   }
   case OP_BITCAST: {
      struct air_type to = air_type_of(t, lty);
      struct air_val *x = air_get(t, L.LLVMGetOperand(inst, 0));
      if (to.is_pointer) {
         struct air_val *r = air_set(t, inst, x->def, x->kind, x->align);
         r->res = x->res;
         r->hword = x->hword;
         r->from_param = x->from_param;
         r->from_off = x->from_off;
         air_derive(r, x, NULL);
      } else
         air_set(t, inst, air_bitcast(t, air_vdef(t, x), &to), AIR_VALUE, 0);
      return;
   }
   case OP_ADDRSPACECAST: {
      struct air_type to = air_type_of(t, lty);
      struct air_val *x = air_get(t, L.LLVMGetOperand(inst, 0));
      if (air_kind_of_space(to.address_space) != (x->kind == AIR_SSBO ? AIR_GLOBAL : x->kind))
         unsupported(t, "a cast from one address space to another");
      struct air_val *r = air_set(t, inst, x->def, x->kind, x->align);
      r->res = x->res;
      r->hword = x->hword;
      r->from_param = x->from_param;
      r->from_off = x->from_off;
      air_derive(r, x, NULL);
      return;
   }
   case OP_PTRTOINT: {
      struct air_type to = air_type_of(t, lty);
      struct air_val *x = air_get(t, L.LLVMGetOperand(inst, 0));
      /* round 12: a handle stored into a structure as an integer and read back (SceneKit's lighting fragments), once
       * the structure is gone (SROA) the call reads the handle itself, as the translator resolves it to the argument's
       * heap entry, and the integer is left unused: nothing to make of it */
      if ((x->kind == AIR_TEXTURE || x->kind == AIR_SAMPLER || x->kind == AIR_TEXCHOICE) && !L.LLVMGetFirstUse(inst)) {
         air_set(t, inst, nir_undef(b, 1, to.bits), AIR_VALUE, 0);
         return;
      }
      air_set(t, inst, air_canon(b, air_resize(b, air_vdef(t, x), to.bits, false), to.width), AIR_VALUE, 0);
      return;
   }
   case OP_INTTOPTR: {
      struct air_type to = air_type_of(t, lty);
      nir_def *x = air_def(t, L.LLVMGetOperand(inst, 0));
      struct air_val *r = air_set(t, inst, air_resize(b, x, to.bits, false), air_kind_of_space(to.address_space), 1);
      if (r->kind == AIR_GLOBAL)
         r->nbase = r->def;   /* the translator reads it through that device address, guarded by it */
      return;
   }
   case OP_GEP:
      air_gep(t, b, inst, inst);
      return;
   case OP_ALLOCA: {
      LLVMTypeRef aty = L.LLVMGetAllocatedType(inst);
      if (L.LLVMGetNumOperands(inst) > 0 && !L.LLVMIsAConstantInt(L.LLVMGetOperand(inst, 0)))
         unsupported(t, "an alloca of a size known only at run time");
      uint64_t count = L.LLVMGetNumOperands(inst) > 0 ? L.LLVMConstIntGetZExtValue(L.LLVMGetOperand(inst, 0)) : 1;
      uint64_t size = air_size(t, aty) * count;
      uint32_t align = MAX2(MAX2(L.LLVMGetAlignment(inst), L.LLVMABIAlignmentOfType(t->layout, aty)), 4);
      align = MIN2(align, 16);
      t->scratch_size = ALIGN_POT(t->scratch_size, align);
      if (t->scratch_size + size > 64 * 1024)
         unsupported(t, "%llu bytes of thread memory", (unsigned long long)(t->scratch_size + size));
      air_set(t, inst, nir_imm_int(&t->top, t->scratch_size), AIR_SCRATCH, align);
      t->scratch_size += (uint32_t)size;
      return;
   }
   case OP_LOAD: {
      struct air_val *p = air_get(t, L.LLVMGetOperand(inst, 0));
      air_load(t, inst, p, lty, L.LLVMGetAlignment(inst));
      return;
   }
   case OP_STORE: {
      struct air_val *p = air_get(t, L.LLVMGetOperand(inst, 1));
      /* Round 15: a texture or sampler handle stored into a field of a local object, as the translator stores a pointer
       * into a local pointer field (native/emitter/body/reinterpret_pointer.rs emit_pointer_to_local_field_store, the
       * shader's own store): an OpConstantNull of a 64-bit integer, the handle kept aside for a load of that field.
       * RenderBox's displacementMap_v1 and distanceGradient_v1 store their textures into a local RB::Layer whose array
       * a loop fills and sample the arguments themselves. The field is at a place known when the shader is made (the
       * translator's local_pointer_field_key: an alloca, through GEPs of constant indices); a load of it as a handle
       * stays refused here (the translator forwards the object it kept aside). */
      if (p->kind == AIR_SCRATCH && air_local_field_static(L.LLVMGetOperand(inst, 1))) {
         struct air_val *v = air_get(t, L.LLVMGetOperand(inst, 0));
         if ((v->kind == AIR_TEXTURE || v->kind == AIR_SAMPLER) && !v->def) {
            air_store_mem(t, p, nir_imm_int64(&t->b, 0), MAX2(L.LLVMGetAlignment(inst), 1));
            return;
         }
      }
      air_store(t, p, L.LLVMGetOperand(inst, 0), L.LLVMGetAlignment(inst));
      return;
   }
   case OP_EXTRACTELEMENT: {
      nir_def *v = air_def(t, L.LLVMGetOperand(inst, 0));
      LLVMValueRef index = L.LLVMGetOperand(inst, 1);
      nir_def *r;
      if (air_type_of(t, L.LLVMTypeOf(L.LLVMGetOperand(inst, 0))).mat8 &&
          (!L.LLVMIsAConstantInt(index) || L.LLVMConstIntGetZExtValue(index) > 1))
         unsupported(t, "a simdgroup_matrix element other than the lane's own two");
      if (L.LLVMIsAConstantInt(index)) {
         uint64_t i = L.LLVMConstIntGetZExtValue(index);
         r = i < v->num_components ? nir_channel(b, v, (unsigned)i) : nir_undef(b, 1, v->bit_size);
      } else {
         r = nir_vector_extract(b, v, nir_u2u32(b, air_def(t, index)));
      }
      air_set(t, inst, r, AIR_VALUE, 0);
      return;
   }
   case OP_INSERTELEMENT: {
      nir_def *v = air_def(t, L.LLVMGetOperand(inst, 0)), *e = air_def(t, L.LLVMGetOperand(inst, 1));
      LLVMValueRef index = L.LLVMGetOperand(inst, 2);
      nir_def *r;
      if (air_type_of(t, L.LLVMTypeOf(inst)).mat8 && (!L.LLVMIsAConstantInt(index) || L.LLVMConstIntGetZExtValue(index) > 1))
         unsupported(t, "a simdgroup_matrix element other than the lane's own two");
      if (L.LLVMIsAConstantInt(index)) {
         uint64_t i = L.LLVMConstIntGetZExtValue(index);
         r = i < v->num_components ? nir_vector_insert_imm(b, v, e, (unsigned)i) : v;
      } else {
         r = nir_vector_insert(b, v, e, nir_u2u32(b, air_def(t, index)));
      }
      air_set(t, inst, r, AIR_VALUE, 0);
      return;
   }
   case OP_SHUFFLEVECTOR: {
      nir_def *x = air_def(t, L.LLVMGetOperand(inst, 0)), *y = air_def(t, L.LLVMGetOperand(inst, 1));
      unsigned n = L.LLVMGetNumMaskElements(inst);
      const bool m8in = air_type_of(t, L.LLVMTypeOf(L.LLVMGetOperand(inst, 0))).mat8;
      if (m8in || air_type_of(t, L.LLVMTypeOf(inst)).mat8) {
         /* round 20: a shuffle of simdgroup matrices: the result's lanes 0 and 1, each one of an input's lanes 0 and 1
          * (the translator's OpVectorShuffle over the 64 lanes, whose others are undef) */
         if (!m8in || n != 64)
            unsupported(t, "a shuffle between a simdgroup matrix and another vector");
         nir_def *c2[2];
         for (unsigned i = 0; i < 2; i++) {
            const int m = L.LLVMGetMaskValue(inst, i);
            if (m >= 0 && m < 2)
               c2[i] = nir_channel(b, x, m);
            else if (m >= 64 && m < 66)
               c2[i] = nir_channel(b, y, m - 64);
            else
               unsupported(t, "a shuffle of a simdgroup matrix's lanes past the lane's own two");
         }
         air_set(t, inst, nir_vec(b, c2, 2), AIR_VALUE, 0);
         return;
      }
      if (n < 1 || (n > 4 && n != 8 && n != 16))
         unsupported(t, "a shuffle into %u components", n);
      nir_def *c[NIR_MAX_VEC_COMPONENTS];
      for (unsigned i = 0; i < n; i++) {
         int m = L.LLVMGetMaskValue(inst, i);
         if (m < 0)
            c[i] = nir_undef(b, 1, x->bit_size);
         else if ((unsigned)m < x->num_components)
            c[i] = nir_channel(b, x, m);
         else if ((unsigned)m - x->num_components < y->num_components)
            c[i] = nir_channel(b, y, m - x->num_components);
         else
            c[i] = nir_undef(b, 1, x->bit_size);
      }
      air_set(t, inst, nir_vec(b, c, n), AIR_VALUE, 0);
      return;
   }
   case OP_CALL:
      air_call(t, inst);
      return;
   default:
      unsupported(t, "the LLVM instruction with opcode %d", op);
   }
}

static void
air_terminator(struct air_tr *t, struct air_block *blk, LLVMValueRef term, struct list_head *work)
{
   nir_builder *b = &t->b;
   blk->end = nir_nop(b);
   switch (L.LLVMGetInstructionOpcode(term)) {
   case OP_RET:
      if (t->stage != NVMTL_AIR_NIR_STAGE_KERNEL && L.LLVMGetNumOperands(term) > 0)
         air_store_outputs(t, L.LLVMGetOperand(term, 0));
      nir_goto(b, t->impl->end_block);
      return;
   case OP_UNREACHABLE:
      nir_goto(b, t->impl->end_block);
      return;
   case OP_BR:
      if (L.LLVMIsConditional(term)) {
         nir_def *c = air_def(t, L.LLVMGetCondition(term));
         struct air_block *yes = air_block(t, L.LLVMGetSuccessor(term, 0), work);
         struct air_block *no = air_block(t, L.LLVMGetSuccessor(term, 1), work);
         if (yes == no)
            nir_goto(b, yes->nir);
         else
            nir_goto_if(b, yes->nir, c, no->nir);
      } else {
         nir_goto(b, air_block(t, L.LLVMGetSuccessor(term, 0), work)->nir);
      }
      return;
   case OP_SWITCH: {
      nir_def *sel = air_def(t, L.LLVMGetOperand(term, 0));
      unsigned cases = L.LLVMGetNumSuccessors(term);
      for (unsigned i = 1; i < cases; i++) {
         LLVMValueRef value = L.LLVMGetOperand(term, 2 * i);
         if (!L.LLVMIsAConstantInt(value))
            unsupported(t, "a switch case that is not a constant");
         struct air_block *dest = air_block(t, L.LLVMGetSuccessor(term, i), work);
         nir_def *c = nir_ieq_imm(b, sel, L.LLVMConstIntGetZExtValue(value));
         nir_block *next = nir_block_create(t->impl);
         exec_list_push_tail(&t->impl->body, &next->cf_node.node);
         next->cf_node.parent = &t->impl->cf_node;
         nir_goto_if(b, dest->nir, c, next);
         b->cursor = nir_after_block(next);
      }
      nir_goto(b, air_block(t, L.LLVMGetSuccessor(term, 0), work)->nir);
      return;
   }
   default:
      unsupported(t, "the terminator with LLVM opcode %d", L.LLVMGetInstructionOpcode(term));
   }
}

/* A phi's variable, one per element of an aggregate phi (each with the indices down to it), read where the phi is. */
/* The descriptor buffer (its index + 1) every pointer v may hold points into, through GEPs, casts, selects and phis: 0
 * when nothing translated yet says, -1 when some may point elsewhere */
static int
air_ssbo_root(struct air_tr *t, LLVMValueRef v, struct set *seen, unsigned depth)
{
   if (!v || depth > 64)
      return -1;
   struct hash_entry *e = _mesa_hash_table_search(t->values, v);
   if (e) {
      const struct air_val *x = e->data;
      return x->kind == AIR_SSBO ? x->desc : -1;
   }
   if (_mesa_set_search(seen, v))
      return 0;
   _mesa_set_add(seen, v);
   if (!L.LLVMGetInstructionParent(v))
      return -1;
   int r = 0;
   LLVMValueRef from[64];
   unsigned n = 0;
   switch (L.LLVMGetInstructionOpcode(v)) {
   case OP_GEP: case OP_BITCAST: case OP_ADDRSPACECAST: case OP_FREEZE:
      from[n++] = L.LLVMGetOperand(v, 0);
      break;
   case OP_SELECT:
      from[n++] = L.LLVMGetOperand(v, 1);
      from[n++] = L.LLVMGetOperand(v, 2);
      break;
   case OP_PHI:
      if (L.LLVMCountIncoming(v) > ARRAY_SIZE(from))
         return -1;
      for (unsigned k = 0; k < L.LLVMCountIncoming(v); k++)
         from[n++] = L.LLVMGetIncomingValue(v, k);
      break;
   default:
      return -1;
   }
   for (unsigned k = 0; k < n; k++) {
      const int q = air_ssbo_root(t, from[k], seen, depth + 1);
      if (q < 0 || (q && r && q != r))
         return -1;
      if (q)
         r = q;
   }
   return r;
}

/* round 12: the texture an incoming value of a phi names: a texture argument, or a null texture's placeholder (the call
 * may be in a block not read yet); NULL for anything else */
static struct air_texture *
air_tex_arm(struct air_tr *t, LLVMValueRef v)
{
   if (!v)
      return NULL;
   if (L.LLVMGetInstructionOpcode(v) == OP_CALL) {   /* 0 for anything that is not an instruction */
      LLVMValueRef callee = L.LLVMGetCalledValue(v);
      const char *name = callee && L.LLVMIsAFunction(callee) ? air_name(callee, NULL) : NULL;
      return name && air_starts(name, "air.get_null_texture") ? air_null_texture(t, name) : NULL;
   }
   struct hash_entry *e = _mesa_hash_table_search(t->values, v);
   struct air_val *x = e ? e->data : NULL;
   return x && x->kind == AIR_TEXTURE && x->res && !((struct air_texture *)x->res)->absent ? x->res : NULL;
}

static struct air_val *
air_phi_value(struct air_tr *t, struct air_phi *phi, LLVMTypeRef lty)
{
   if (air_is_aggregate(lty)) {
      if (phi->depth >= AIR_MAX_DEPTH)
         unsupported(t, "a phi of aggregates nested %u deep", phi->depth);
      unsigned n = air_num_elems(t, lty);
      struct air_val *r = air_aggregate(t, n);
      for (unsigned i = 0; i < n; i++) {
         struct air_phi sub = *phi;
         sub.path[sub.depth++] = (uint16_t)i;
         r->elems[i] = air_phi_value(t, &sub, air_elem_type(lty, i));
      }
      return r;
   }
   struct air_type ty = air_type_of(t, lty);
   if (ty.is_pointer && !phi->depth) {
      /* round 12: a phi of texture arguments and null placeholders, as the translator lowers one: a phi of the arm's
       * index, every call made on each arm and its results chosen (selected_load.rs, query_select.rs) */
      struct air_texchoice *ch = NULL;
      const unsigned n = L.LLVMCountIncoming(phi->phi);
      bool all = n > 0;
      for (unsigned i = 0; i < n && all; i++) {
         struct air_texture *x = air_tex_arm(t, L.LLVMGetIncomingValue(phi->phi, i));
         all = x != NULL;
         if (!x)
            break;
         if (!ch)
            ch = rzalloc(t->mem, struct air_texchoice);
         unsigned j = 0;
         while (j < ch->n && ch->arm[j] != x)
            j++;
         if (j == ch->n) {
            if (ch->n >= AIR_CHOICE_ARMS)
               unsupported(t, "a choice among more than %u texture handles", AIR_CHOICE_ARMS);
            ch->arm[ch->n++] = x;
         }
      }
      if (all && ch) {
         phi->var = nir_local_variable_create(t->impl, glsl_uint_type(), "texture_choice");
         phi->kind = AIR_TEXCHOICE;
         phi->choice = ch;
         util_dynarray_append(&t->phis, *phi);
         if (ch->n == 1) {   /* the same texture either way */
            struct air_val *r1 = air_make(t, NULL, AIR_TEXTURE, 1);
            r1->res = ch->arm[0];
            return r1;
         }
         struct air_val *r = air_make(t, nir_load_var(&t->b, phi->var), AIR_TEXCHOICE, 1);
         r->res = ch;
         return r;
      }
   }
   const int root = ty.is_pointer && !phi->depth && t->desc_mask ? air_ssbo_root(t, phi->phi, _mesa_pointer_set_create(t->mem), 0) : 0;
   if (root > 0) {
      /* a pointer into one descriptor buffer whichever way it comes (a binary search's bounds): its offset */
      phi->var = nir_local_variable_create(t->impl, glsl_uint_type(), "phi");
      phi->kind = AIR_SSBO;
      phi->desc = (uint8_t)root;
      util_dynarray_append(&t->phis, *phi);
      struct air_val *r = air_make(t, nir_load_var(&t->b, phi->var), AIR_SSBO, 1);
      r->desc = (uint8_t)root;
      r->desc_ro = (t->desc_ro_mask >> (root - 1)) & 1;
      return r;
   }
   phi->var = nir_local_variable_create(t->impl, air_glsl_type(&ty), "phi");
   phi->kind = ty.is_pointer ? air_kind_of_space(ty.address_space) : AIR_VALUE;
   util_dynarray_append(&t->phis, *phi);
   struct air_val *r = air_make(t, nir_load_var(&t->b, phi->var), phi->kind, 1);
   if (r->kind == AIR_GLOBAL)
      r->nbase = r->def;   /* a pointer a phi chooses: read through its device address, guarded by it */
   return r;
}

static void
air_emit_function(struct air_tr *t)
{
   struct list_head work;
   list_inithead(&work);
   LLVMBasicBlockRef entry = L.LLVMGetEntryBasicBlock(t->function);
   struct air_block *first = rzalloc(t->mem, struct air_block);
   first->llvm = entry;
   first->nir = nir_start_block(t->impl);
   _mesa_hash_table_insert(t->blocks, entry, first);
   list_addtail(&first->link, &work);

   while (!list_is_empty(&work)) {
      struct air_block *blk = list_first_entry(&work, struct air_block, link);
      list_del(&blk->link);
      t->b.cursor = nir_after_block(blk->nir);
      LLVMValueRef term = L.LLVMGetBasicBlockTerminator(blk->llvm);
      for (LLVMValueRef inst = L.LLVMGetFirstInstruction(blk->llvm); inst && inst != term;
           inst = L.LLVMGetNextInstruction(inst)) {
         if (L.LLVMGetInstructionOpcode(inst) == OP_PHI) {
            struct air_phi phi = { .phi = inst };
            air_set_val(t, inst, air_phi_value(t, &phi, L.LLVMTypeOf(inst)));
            continue;
         }
         air_instruction(t, inst);
      }
      if (!term)
         air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "a block without a terminator");
      air_terminator(t, blk, term, &work);
   }

   util_dynarray_foreach(&t->phis, struct air_phi, phi) {
      unsigned n = L.LLVMCountIncoming(phi->phi);
      for (unsigned i = 0; i < n; i++) {
         struct hash_entry *e = _mesa_hash_table_search(t->blocks, L.LLVMGetIncomingBlock(phi->phi, i));
         struct air_block *pred = e ? e->data : NULL;
         if (!pred || !pred->end)
            continue;
         t->b.cursor = nir_after_instr(&pred->end->instr);
         struct air_val *v = air_get(t, L.LLVMGetIncomingValue(phi->phi, i));
         for (unsigned d = 0; d < phi->depth; d++) {
            if (v->kind != AIR_AGGREGATE || phi->path[d] >= v->num_elems)
               unsupported(t, "a phi of aggregates of two shapes");
            v = v->elems[phi->path[d]];
         }
         if (phi->kind == AIR_TEXCHOICE) {
            struct air_texture *x = air_tex_arm(t, L.LLVMGetIncomingValue(phi->phi, i));
            unsigned j = 0;
            while (x && j < phi->choice->n && phi->choice->arm[j] != x)
               j++;
            if (!x || j == phi->choice->n)
               unsupported(t, "a phi of texture handles whose arms changed");
            nir_store_var(&t->b, phi->var, nir_imm_int(&t->b, (int)j), 1);
            continue;
         }
         if (phi->kind == AIR_SSBO) {
            if (v->kind != AIR_SSBO || v->desc != phi->desc)
               unsupported(t, "a phi joining a pointer into descriptor buffer %u with another pointer", phi->desc - 1u);
            nir_store_var(&t->b, phi->var, v->def, 1);
            continue;
         }
         if (v->kind == AIR_SSBO)
            air_vdef(t, v);   /* refused: a descriptor buffer's pointer chosen by a phi with another pointer */
         if (v->kind != phi->kind)
            unsupported(t, "a phi joining pointers of two kinds");
         nir_store_var(&t->b, phi->var, air_vdef(t, v), BITFIELD_MASK(v->def->num_components));
      }
   }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Entry points                                                                                                       */

/* ---------------------------------------------------------------------------------------------------------------- */
/* Function constants                                                                                                 */
/*                                                                                                                    */
/* Apple's compiler writes [[function_constant(n)]] as an externally initialized global <name>.MTL_FC_INIT_<n>_<abi>   */
/* (section air.fc_initializer), and a static initializer (a function in section air.static_init) copies it, and what  */
/* is_function_constant_defined says of it, into addrspace(2) globals that are not constant (the "...Defined" flags,  */
/* __metal_implicit_fc_pred_*, the constant's own global). With the request's values each given constant becomes a    */
/* constant global, is_function_constant_defined a constant, and the static initializer is run here, so every global  */
/* it fills becomes a constant with the value it leaves; LLVM then folds the branches they decide. A global that      */
/* depends on a constant the request does not give stays unknown, and a kernel that still reads one is refused.      */

static bool
air_fc_index(LLVMValueRef g, uint32_t *index)
{
   const char *name = air_name(g, NULL);
   const char *m = strstr(name, ".MTL_FC_INIT_");
   if (!m)
      return false;
   m += strlen(".MTL_FC_INIT_");
   if (*m < '0' || *m > '9')
      return false;
   *index = (uint32_t)strtoul(m, NULL, 10);
   return true;
}

static bool
air_fc_bool_abi(LLVMValueRef g)
{
   const char *name = air_name(g, NULL);
   const char *m = strstr(name, ".MTL_FC_INIT_");
   if (!m)
      return false;
   m += strlen(".MTL_FC_INIT_");
   while (*m >= '0' && *m <= '9')
      m++;
   if (*m == '_')
      m++;
   const char *last = strrchr(m, '_');
   return !strcmp(m, "b") || (last && !strcmp(last + 1, "b"));
}

static bool
air_has_fc_values(const struct air_tr *t)
{
   return (t->req->flags & NVMTL_AIR_NIR_FC_VALUES) &&
          t->req->size >= offsetof(struct nvmtl_air_nir_request, fc_payloads) + sizeof(t->req->fc_payloads);
}

/* The payload the request gives for a constant, or NULL. */
static const uint8_t *
air_fc_given(const struct air_tr *t, uint32_t index, uint32_t *size)
{
   if (!air_has_fc_values(t))
      return NULL;
   for (uint32_t i = 0; i < t->req->fc_count; i++) {
      if (t->req->fc_indices[i] == index) {
         *size = t->req->fc_sizes[i];
         return t->req->fc_payloads[i];
      }
   }
   return NULL;
}

/* An LLVM constant of a type from bytes in memory (little endian, LLVM's data layout), or NULL where this cannot
 * say it. */
static LLVMValueRef
air_constant_from_bytes(struct air_tr *t, LLVMContextRef ctx, LLVMTypeRef ty, const uint8_t *bytes)
{
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_INTEGER: {
      unsigned w = L.LLVMGetIntTypeWidth(ty);
      if (w > 64)
         return NULL;
      uint64_t v = 0;
      memcpy(&v, bytes, (w + 7) / 8);
      if (w < 64)
         v &= BITFIELD64_MASK(w);
      return L.LLVMConstInt(ty, v, 0);
   }
   case TY_HALF: {
      uint16_t h;
      memcpy(&h, bytes, 2);
      return L.LLVMConstReal(ty, _mesa_half_to_float(h));
   }
   case TY_FLOAT: {
      float f;
      memcpy(&f, bytes, 4);
      return L.LLVMConstReal(ty, f);
   }
   case TY_DOUBLE: {
      double d;
      memcpy(&d, bytes, 8);
      return L.LLVMConstReal(ty, d);
   }
   case TY_POINTER: {
      uint64_t v = 0;
      memcpy(&v, bytes, (size_t)MIN2(8, air_size(t, ty)));
      return v ? NULL : L.LLVMConstNull(ty);
   }
   case TY_VECTOR: case TY_ARRAY: {
      LLVMTypeRef ety = L.LLVMGetElementType(ty);
      uint64_t n = L.LLVMGetTypeKind(ty) == TY_VECTOR ? L.LLVMGetVectorSize(ty) : L.LLVMGetArrayLength2(ty);
      uint64_t stride = air_size(t, ety);
      if (n > 4096)
         return NULL;
      LLVMValueRef *e = ralloc_array(t->mem, LLVMValueRef, n ? n : 1);
      for (uint64_t i = 0; i < n; i++) {
         if (!(e[i] = air_constant_from_bytes(t, ctx, ety, bytes + i * stride)))
            return NULL;
      }
      return L.LLVMGetTypeKind(ty) == TY_VECTOR ? L.LLVMConstVector(e, (unsigned)n) : L.LLVMConstArray2(ety, e, n);
   }
   case TY_STRUCT: {
      unsigned n = L.LLVMCountStructElementTypes(ty);
      LLVMValueRef *e = ralloc_array(t->mem, LLVMValueRef, n ? n : 1);
      for (unsigned i = 0; i < n; i++) {
         e[i] = air_constant_from_bytes(t, ctx, L.LLVMStructGetTypeAtIndex(ty, i),
                                        bytes + L.LLVMOffsetOfElement(t->layout, ty, i));
         if (!e[i])
            return NULL;
      }
      if (L.LLVMGetStructName(ty))
         return L.LLVMConstNamedStruct(ty, e, n);
      return L.LLVMConstStructInContext(ctx, e, n, L.LLVMIsPackedStruct(ty));
   }
   default:
      return NULL;
   }
}

/* The bytes of a constant; *known cleared where it is undef. False where this cannot read the constant. */
static bool
air_bytes_of_constant(struct air_tr *t, uint8_t *out, uint8_t *known, uint64_t size, LLVMValueRef c, LLVMTypeRef ty)
{
   if (L.LLVMIsAUndefValue(c)) {
      memset(out, 0, size);
      memset(known, 0, size);
      return true;
   }
   memset(known, 1, size);
   if (L.LLVMIsAConstantAggregateZero(c) || L.LLVMIsAConstantPointerNull(c)) {
      memset(out, 0, size);
      return true;
   }
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_INTEGER: {
      if (!L.LLVMIsAConstantInt(c))
         return false;
      uint64_t u = L.LLVMConstIntGetZExtValue(c);
      for (uint64_t i = 0; i < size && i < 8; i++)
         out[i] = (uint8_t)(u >> (8 * i));
      return true;
   }
   case TY_HALF: case TY_FLOAT: case TY_DOUBLE: {
      if (!L.LLVMIsAConstantFP(c))
         return false;
      int loses = 0;
      double d = L.LLVMConstRealGetDouble(c, &loses);
      if (L.LLVMGetTypeKind(ty) == TY_HALF) {
         uint16_t h = _mesa_float_to_half((float)d);
         memcpy(out, &h, 2);
      } else if (L.LLVMGetTypeKind(ty) == TY_FLOAT) {
         float f = (float)d;
         memcpy(out, &f, 4);
      } else {
         memcpy(out, &d, 8);
      }
      return true;
   }
   case TY_ARRAY: case TY_VECTOR: {
      LLVMTypeRef ety = L.LLVMGetElementType(ty);
      uint64_t stride = air_size(t, ety);
      uint64_t n = L.LLVMGetTypeKind(ty) == TY_VECTOR ? L.LLVMGetVectorSize(ty) : L.LLVMGetArrayLength2(ty);
      for (uint64_t i = 0; i < n; i++) {
         LLVMValueRef e = L.LLVMGetAggregateElement(c, (unsigned)i);
         if (!e || !air_bytes_of_constant(t, out + i * stride, known + i * stride, stride, e, ety))
            return false;
      }
      return true;
   }
   case TY_STRUCT: {
      unsigned n = L.LLVMCountStructElementTypes(ty);
      for (unsigned i = 0; i < n; i++) {
         LLVMTypeRef fty = L.LLVMStructGetTypeAtIndex(ty, i);
         uint64_t off = L.LLVMOffsetOfElement(t->layout, ty, i);
         LLVMValueRef e = L.LLVMGetAggregateElement(c, i);
         if (!e || !air_bytes_of_constant(t, out + off, known + off, air_size(t, fty), e, fty))
            return false;
      }
      return true;
   }
   default:
      return false;
   }
}

/* What the static initializer leaves in one global. */
struct air_mem {
   LLVMValueRef global;
   uint64_t size;
   uint8_t *bytes, *known;
   bool stored;
};

/* A value while the static initializer runs: up to 16 bytes, or a pointer into a global. */
struct air_ev {
   uint8_t b[16];
   unsigned size;
   bool known;
   struct air_mem *mem;   /* a pointer: the global it points into */
   uint64_t off;
};

struct air_eval {
   struct air_tr *t;
   struct hash_table *mems;     /* global -> struct air_mem */
   struct hash_table *vals;     /* instruction -> struct air_ev */
   unsigned steps;
};

static struct air_mem *
air_eval_mem(struct air_eval *e, LLVMValueRef g)
{
   struct hash_entry *he = _mesa_hash_table_search(e->mems, g);
   if (he)
      return he->data;
   struct air_tr *t = e->t;
   struct air_mem *m = rzalloc(t->mem, struct air_mem);
   LLVMTypeRef vty = L.LLVMGlobalGetValueType(g);
   m->global = g;
   m->size = air_size(t, vty);
   m->bytes = rzalloc_array(t->mem, uint8_t, m->size ? m->size : 1);
   m->known = rzalloc_array(t->mem, uint8_t, m->size ? m->size : 1);
   LLVMValueRef init = L.LLVMGetInitializer(g);
   if (init && !L.LLVMIsDeclaration(g) && !L.LLVMIsExternallyInitialized(g) && m->size <= 1u << 20 &&
       !air_bytes_of_constant(t, m->bytes, m->known, m->size, init, vty))
      memset(m->known, 0, m->size);
   _mesa_hash_table_insert(e->mems, g, m);
   return m;
}

static unsigned
air_eval_size(struct air_tr *t, LLVMTypeRef ty)
{
   if (L.LLVMGetTypeKind(ty) == TY_INTEGER && L.LLVMGetIntTypeWidth(ty) == 1)
      return 1;
   return (unsigned)L.LLVMStoreSizeOfType(t->layout, ty);
}

static uint64_t
air_ev_u64(const struct air_ev *v)
{
   uint64_t u = 0;
   memcpy(&u, v->b, MIN2(v->size, 8));
   return u;
}

static struct air_ev
air_ev_int(uint64_t u, LLVMTypeRef ty)
{
   struct air_ev r = { .known = true };
   unsigned w = L.LLVMGetIntTypeWidth(ty);
   r.size = w == 1 ? 1 : (w + 7) / 8;
   if (w < 64)
      u &= BITFIELD64_MASK(w);
   memcpy(r.b, &u, 8);
   return r;
}

/* The value of an operand: an instruction already run, a constant, or a pointer into a global. */
static struct air_ev
air_eval_value(struct air_eval *e, LLVMValueRef v)
{
   struct air_tr *t = e->t;
   struct air_ev r = { 0 };
   struct hash_entry *he = _mesa_hash_table_search(e->vals, v);
   if (he)
      return *(struct air_ev *)he->data;
   if (L.LLVMIsAGlobalVariable(v)) {
      r.mem = air_eval_mem(e, v);
      r.known = true;
      r.size = 8;
      return r;
   }
   if (L.LLVMIsAConstantExpr(v)) {
      int op = L.LLVMGetConstOpcode(v);
      if (op == OP_BITCAST || op == OP_ADDRSPACECAST)
         return air_eval_value(e, L.LLVMGetOperand(v, 0));
      if (op == OP_GEP) {
         r = air_eval_value(e, L.LLVMGetOperand(v, 0));
         if (!r.mem)
            return (struct air_ev) { 0 };
         LLVMTypeRef ty = L.LLVMGetGEPSourceElementType(v);
         unsigned n = (unsigned)L.LLVMGetNumOperands(v);
         for (unsigned i = 1; i < n; i++) {
            LLVMValueRef index = L.LLVMGetOperand(v, i);
            if (!L.LLVMIsAConstantInt(index))
               return (struct air_ev) { 0 };
            int64_t k = L.LLVMConstIntGetSExtValue(index);
            if (i == 1) {
               r.off += (uint64_t)k * air_size(t, ty);
            } else if (L.LLVMGetTypeKind(ty) == TY_STRUCT) {
               r.off += L.LLVMOffsetOfElement(t->layout, ty, (unsigned)k);
               ty = L.LLVMStructGetTypeAtIndex(ty, (unsigned)k);
            } else if (L.LLVMGetTypeKind(ty) == TY_ARRAY || L.LLVMGetTypeKind(ty) == TY_VECTOR) {
               ty = L.LLVMGetElementType(ty);
               r.off += (uint64_t)k * air_size(t, ty);
            } else {
               return (struct air_ev) { 0 };
            }
         }
         return r;
      }
      return r;
   }
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   if (L.LLVMIsAUndefValue(v) || L.LLVMGetTypeKind(ty) == TY_VOID)
      return r;
   unsigned size = air_eval_size(t, ty);
   if (size > sizeof r.b || L.LLVMGetTypeKind(ty) == TY_POINTER)
      return r;
   uint8_t known[16];
   r.size = size;
   if ((L.LLVMIsAConstantInt(v) || L.LLVMIsAConstantFP(v) || L.LLVMIsAConstantAggregateZero(v) ||
        L.LLVMIsAConstantDataSequential(v) || L.LLVMIsAConstantVector(v)) &&
       air_bytes_of_constant(t, r.b, known, size, v, ty)) {
      r.known = true;
      for (unsigned i = 0; i < size; i++)
         r.known &= known[i];
   }
   return r;
}

static void
air_eval_set(struct air_eval *e, LLVMValueRef inst, struct air_ev v)
{
   struct air_ev *p = ralloc(e->t->mem, struct air_ev);
   *p = v;
   _mesa_hash_table_insert(e->vals, inst, p);
}

static bool
air_eval_icmp(int pred, uint64_t x, uint64_t y, unsigned bits)
{
   int64_t sx = bits < 64 ? (int64_t)(x << (64 - bits)) >> (64 - bits) : (int64_t)x;
   int64_t sy = bits < 64 ? (int64_t)(y << (64 - bits)) >> (64 - bits) : (int64_t)y;
   switch (pred) {
   case ICMP_EQ: return x == y;
   case ICMP_NE: return x != y;
   case ICMP_UGT: return x > y;
   case ICMP_UGE: return x >= y;
   case ICMP_ULT: return x < y;
   case ICMP_ULE: return x <= y;
   case ICMP_SGT: return sx > sy;
   case ICMP_SGE: return sx >= sy;
   case ICMP_SLT: return sx < sy;
   default: return sx <= sy;
   }
}

/* Floats in the static initializer: half, float and double scalars, read and written as their bits. */
static bool
air_ev_float(const struct air_ev *v, LLVMTypeRef ty, double *d)
{
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_HALF: { uint16_t h; memcpy(&h, v->b, 2); *d = _mesa_half_to_float(h); return true; }
   case TY_FLOAT: { float f; memcpy(&f, v->b, 4); *d = f; return true; }
   case TY_DOUBLE: memcpy(d, v->b, 8); return true;
   default: return false;
   }
}

static bool
air_ev_set_float(struct air_ev *r, LLVMTypeRef ty, double d)
{
   memset(r->b, 0, sizeof r->b);
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_HALF: { uint16_t h = _mesa_float_to_half((float)d); memcpy(r->b, &h, 2); r->size = 2; return true; }
   case TY_FLOAT: { float f = (float)d; memcpy(r->b, &f, 4); r->size = 4; return true; }
   case TY_DOUBLE: memcpy(r->b, &d, 8); r->size = 8; return true;
   default: return false;
   }
}

/* a scalar conversion: to and from as LLVM types, signed for the integer side where it says so */
static bool
air_eval_convert(struct air_tr *t, const struct air_ev *x, LLVMTypeRef from, bool from_signed, LLVMTypeRef to, bool to_signed,
                 struct air_ev *r)
{
   double d;
   bool ffrom = air_ev_float(x, from, &d);
   int kto = L.LLVMGetTypeKind(to);
   if (!ffrom) {
      if (L.LLVMGetTypeKind(from) != TY_INTEGER || L.LLVMGetIntTypeWidth(from) > 64)
         return false;
      unsigned w = L.LLVMGetIntTypeWidth(from);
      uint64_t u = air_ev_u64(x) & BITFIELD64_MASK(w);
      int64_t sv = w < 64 ? (int64_t)(u << (64 - w)) >> (64 - w) : (int64_t)u;
      if (w == 1)
         sv = (int64_t)u;   /* a bool converts as 0 or 1 */
      if (kto == TY_INTEGER) {
         *r = air_ev_int(from_signed ? (uint64_t)sv : u, to);
         return true;
      }
      d = from_signed ? (double)sv : (double)u;
   } else if (kto == TY_INTEGER) {
      unsigned w = L.LLVMGetIntTypeWidth(to);
      if (w == 1) {
         *r = air_ev_int(d != 0.0, to);
         return true;
      }
      if (d != d || d >= 18446744073709551616.0 || d <= -9223372036854775808.0)
         return false;
      *r = air_ev_int(to_signed || d < 0 ? (uint64_t)(int64_t)d : (uint64_t)d, to);
      return true;
   }
   (void)t;
   return air_ev_set_float(r, to, d);
}

/* Runs one instruction of the static initializer. False: this cannot run it (the whole initializer then counts as
 * unknown). */
static bool
air_eval_instruction(struct air_eval *e, LLVMValueRef inst, LLVMBasicBlockRef prev)
{
   struct air_tr *t = e->t;
   int op = L.LLVMGetInstructionOpcode(inst);
   LLVMTypeRef ty = L.LLVMTypeOf(inst);
   struct air_ev r = { 0 };
   switch (op) {
   case OP_LOAD: {
      struct air_ev p = air_eval_value(e, L.LLVMGetOperand(inst, 0));
      unsigned size = air_eval_size(t, ty);
      if (!p.mem || size > sizeof r.b || L.LLVMGetTypeKind(ty) == TY_POINTER || p.off + size > p.mem->size)
         return false;
      r.size = size;
      r.known = true;
      memcpy(r.b, p.mem->bytes + p.off, size);
      for (unsigned i = 0; i < size; i++)
         r.known &= p.mem->known[p.off + i];
      break;
   }
   case OP_STORE: {
      struct air_ev v = air_eval_value(e, L.LLVMGetOperand(inst, 0));
      struct air_ev p = air_eval_value(e, L.LLVMGetOperand(inst, 1));
      unsigned size = air_eval_size(t, L.LLVMTypeOf(L.LLVMGetOperand(inst, 0)));
      if (!p.mem || v.mem || size > sizeof v.b || p.off + size > p.mem->size)
         return false;
      memcpy(p.mem->bytes + p.off, v.b, size);
      memset(p.mem->known + p.off, v.known, size);
      p.mem->stored = true;
      return true;
   }
   case OP_GEP: {
      r = air_eval_value(e, L.LLVMGetOperand(inst, 0));
      if (!r.mem)
         return false;
      LLVMTypeRef sty = L.LLVMGetGEPSourceElementType(inst);
      unsigned n = (unsigned)L.LLVMGetNumOperands(inst);
      for (unsigned i = 1; i < n; i++) {
         struct air_ev k = air_eval_value(e, L.LLVMGetOperand(inst, i));
         if (!k.known || k.mem)
            return false;
         int64_t idx = (int64_t)air_ev_u64(&k);
         unsigned bits = air_width_of(t, L.LLVMGetOperand(inst, i));
         if (bits < 64)
            idx = (idx << (64 - bits)) >> (64 - bits);
         if (i == 1) {
            r.off += (uint64_t)idx * air_size(t, sty);
         } else if (L.LLVMGetTypeKind(sty) == TY_STRUCT) {
            r.off += L.LLVMOffsetOfElement(t->layout, sty, (unsigned)idx);
            sty = L.LLVMStructGetTypeAtIndex(sty, (unsigned)idx);
         } else if (L.LLVMGetTypeKind(sty) == TY_ARRAY || L.LLVMGetTypeKind(sty) == TY_VECTOR) {
            sty = L.LLVMGetElementType(sty);
            r.off += (uint64_t)idx * air_size(t, sty);
         } else {
            return false;
         }
      }
      break;
   }
   case OP_BITCAST: case OP_ADDRSPACECAST: case OP_FREEZE:
      r = air_eval_value(e, L.LLVMGetOperand(inst, 0));
      break;
   case OP_TRUNC: case OP_ZEXT: case OP_SEXT: {
      struct air_ev x = air_eval_value(e, L.LLVMGetOperand(inst, 0));
      if (L.LLVMGetTypeKind(ty) != TY_INTEGER || L.LLVMGetIntTypeWidth(ty) > 64 || x.mem)
         return false;
      uint64_t u = air_ev_u64(&x);
      unsigned from = air_width_of(t, L.LLVMGetOperand(inst, 0));
      if (op == OP_SEXT && from < 64)
         u = (uint64_t)((int64_t)(u << (64 - from)) >> (64 - from));
      r = air_ev_int(u, ty);
      r.known = x.known;
      break;
   }
   case OP_FADD: case OP_FSUB: case OP_FMUL: case OP_FDIV: {
      struct air_ev x = air_eval_value(e, L.LLVMGetOperand(inst, 0)), y = air_eval_value(e, L.LLVMGetOperand(inst, 1));
      double a, c;
      if (!air_ev_float(&x, ty, &a) || !air_ev_float(&y, ty, &c))
         return false;
      double v = op == OP_FADD ? a + c : op == OP_FSUB ? a - c : op == OP_FMUL ? a * c : a / c;
      if (L.LLVMGetTypeKind(ty) == TY_FLOAT)
         v = (float)v;
      air_ev_set_float(&r, ty, v);
      r.known = x.known && y.known;
      break;
   }
   case OP_FNEG: {
      struct air_ev x = air_eval_value(e, L.LLVMGetOperand(inst, 0));
      double a;
      if (!air_ev_float(&x, ty, &a))
         return false;
      air_ev_set_float(&r, ty, -a);
      r.known = x.known;
      break;
   }
   case OP_FCMP: {
      LLVMTypeRef fty = L.LLVMTypeOf(L.LLVMGetOperand(inst, 0));
      struct air_ev x = air_eval_value(e, L.LLVMGetOperand(inst, 0)), y = air_eval_value(e, L.LLVMGetOperand(inst, 1));
      double a, c;
      if (!air_ev_float(&x, fty, &a) || !air_ev_float(&y, fty, &c))
         return false;
      bool uno = a != a || c != c, res;
      switch (L.LLVMGetFCmpPredicate(inst)) {
      case FCMP_FALSE: res = false; break;
      case FCMP_OEQ: res = !uno && a == c; break;
      case FCMP_OGT: res = !uno && a > c; break;
      case FCMP_OGE: res = !uno && a >= c; break;
      case FCMP_OLT: res = !uno && a < c; break;
      case FCMP_OLE: res = !uno && a <= c; break;
      case FCMP_ONE: res = !uno && a != c; break;
      case FCMP_ORD: res = !uno; break;
      case FCMP_UNO: res = uno; break;
      case FCMP_UEQ: res = uno || a == c; break;
      case FCMP_UGT: res = uno || a > c; break;
      case FCMP_UGE: res = uno || a >= c; break;
      case FCMP_ULT: res = uno || a < c; break;
      case FCMP_ULE: res = uno || a <= c; break;
      case FCMP_UNE: res = uno || a != c; break;
      default: res = true; break;
      }
      r = air_ev_int(res, ty);
      r.known = x.known && y.known;
      break;
   }
   case OP_UITOFP: case OP_SITOFP: case OP_FPTOUI: case OP_FPTOSI: case OP_FPEXT: case OP_FPTRUNC: {
      LLVMValueRef src = L.LLVMGetOperand(inst, 0);
      struct air_ev x = air_eval_value(e, src);
      if (x.mem || L.LLVMGetTypeKind(L.LLVMTypeOf(src)) == TY_VECTOR ||
          !air_eval_convert(t, &x, L.LLVMTypeOf(src), op == OP_SITOFP, ty, op == OP_FPTOSI, &r))
         return false;
      r.known = x.known;
      break;
   }
   case OP_ICMP: {
      struct air_ev x = air_eval_value(e, L.LLVMGetOperand(inst, 0)), y = air_eval_value(e, L.LLVMGetOperand(inst, 1));
      if (x.mem || y.mem || L.LLVMGetTypeKind(L.LLVMTypeOf(L.LLVMGetOperand(inst, 0))) != TY_INTEGER)
         return false;
      r = air_ev_int(air_eval_icmp(L.LLVMGetICmpPredicate(inst), air_ev_u64(&x), air_ev_u64(&y),
                                   air_width_of(t, L.LLVMGetOperand(inst, 0))), ty);
      r.known = x.known && y.known;
      break;
   }
   case OP_SELECT: {
      struct air_ev c = air_eval_value(e, L.LLVMGetOperand(inst, 0));
      if (!c.known || L.LLVMGetTypeKind(L.LLVMTypeOf(L.LLVMGetOperand(inst, 0))) == TY_VECTOR)
         return false;
      r = air_eval_value(e, L.LLVMGetOperand(inst, (c.b[0] & 1) ? 1 : 2));
      break;
   }
   case OP_AND: case OP_OR: case OP_XOR: case OP_ADD: case OP_SUB: case OP_MUL: case OP_SHL: case OP_LSHR: {
      struct air_ev x = air_eval_value(e, L.LLVMGetOperand(inst, 0)), y = air_eval_value(e, L.LLVMGetOperand(inst, 1));
      if (x.mem || y.mem || L.LLVMGetTypeKind(ty) != TY_INTEGER || L.LLVMGetIntTypeWidth(ty) > 64)
         return false;
      uint64_t a = air_ev_u64(&x), b = air_ev_u64(&y), u;
      switch (op) {
      case OP_AND: u = a & b; break;
      case OP_OR: u = a | b; break;
      case OP_XOR: u = a ^ b; break;
      case OP_ADD: u = a + b; break;
      case OP_SUB: u = a - b; break;
      case OP_MUL: u = a * b; break;
      case OP_SHL: u = b < 64 ? a << b : 0; break;
      default: u = b < 64 ? a >> b : 0; break;
      }
      r = air_ev_int(u, ty);
      r.known = x.known && y.known;
      break;
   }
   case OP_EXTRACTELEMENT: case OP_INSERTELEMENT: {
      LLVMTypeRef vty = L.LLVMTypeOf(L.LLVMGetOperand(inst, 0));
      LLVMValueRef index = L.LLVMGetOperand(inst, op == OP_EXTRACTELEMENT ? 1 : 2);
      if (L.LLVMGetTypeKind(vty) != TY_VECTOR || !L.LLVMIsAConstantInt(index))
         return false;
      unsigned es = air_eval_size(t, L.LLVMGetElementType(vty)), k = (unsigned)L.LLVMConstIntGetZExtValue(index);
      struct air_ev v = air_eval_value(e, L.LLVMGetOperand(inst, 0));
      if (v.mem || (k + 1) * es > sizeof v.b)
         return false;
      if (op == OP_EXTRACTELEMENT) {
         r.size = es;
         r.known = v.known;
         memcpy(r.b, v.b + k * es, es);
      } else {
         struct air_ev x = air_eval_value(e, L.LLVMGetOperand(inst, 1));
         r = v;
         r.size = air_eval_size(t, vty);
         memcpy(r.b + k * es, x.b, es);
         r.known = (v.known || L.LLVMIsAUndefValue(L.LLVMGetOperand(inst, 0))) && x.known;
      }
      break;
   }
   case OP_PHI: {
      unsigned n = L.LLVMCountIncoming(inst);
      bool found = false;
      for (unsigned i = 0; i < n && !found; i++) {
         if (L.LLVMGetIncomingBlock(inst, i) == prev) {
            r = air_eval_value(e, L.LLVMGetIncomingValue(inst, i));
            found = true;
         }
      }
      if (!found)
         return false;
      break;
   }
   case OP_CALL: {
      LLVMValueRef callee = L.LLVMGetCalledValue(inst);
      const char *name = callee && L.LLVMIsAFunction(callee) ? air_name(callee, NULL) : "";
      if (air_starts(name, "llvm.lifetime.") || air_starts(name, "llvm.dbg.") || air_starts(name, "llvm.assume"))
         return true;
      if (air_starts(name, "air.convert.") && L.LLVMGetTypeKind(ty) != TY_VECTOR && L.LLVMGetNumArgOperands(inst) == 1) {
         /* air.convert.<s|u|f>.<to>.<s|u|f>.<from> */
         const char *p = name + strlen("air.convert.");
         LLVMValueRef src = L.LLVMGetOperand(inst, 0);
         const char *from = strchr(p, '.');
         from = from ? strchr(from + 1, '.') : NULL;
         struct air_ev x = air_eval_value(e, src);
         if (!from || x.mem || L.LLVMGetTypeKind(L.LLVMTypeOf(src)) == TY_VECTOR ||
             !air_eval_convert(t, &x, L.LLVMTypeOf(src), from[1] == 's', ty, p[0] == 's', &r))
            return false;
         r.known = x.known;
         break;
      }
      if (air_starts(name, "air.normalize_function_constant_predicate.") && L.LLVMGetTypeKind(ty) == TY_INTEGER) {
         struct air_ev x = air_eval_value(e, L.LLVMGetOperand(inst, 0));
         r = air_ev_int(air_ev_u64(&x) != 0, ty);
         r.known = x.known;
         break;
      }
      if (air_starts(name, "llvm.memcpy.") || air_starts(name, "llvm.memmove.")) {
         struct air_ev d = air_eval_value(e, L.LLVMGetOperand(inst, 0)), s = air_eval_value(e, L.LLVMGetOperand(inst, 1));
         LLVMValueRef len = L.LLVMGetOperand(inst, 2);
         if (!d.mem || !s.mem || !L.LLVMIsAConstantInt(len))
            return false;
         uint64_t n = L.LLVMConstIntGetZExtValue(len);
         if (d.off + n > d.mem->size || s.off + n > s.mem->size)
            return false;
         memmove(d.mem->bytes + d.off, s.mem->bytes + s.off, n);
         memmove(d.mem->known + d.off, s.mem->known + s.off, n);
         d.mem->stored = true;
         return true;
      }
      return false;
   }
   default:
      return false;
   }
   air_eval_set(e, inst, r);
   return true;
}

/* The globals a static initializer stores to, found without running it. */
static void
air_eval_mark_stored(struct air_eval *e, LLVMValueRef fn)
{
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(fn); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
      for (LLVMValueRef inst = L.LLVMGetFirstInstruction(bb); inst; inst = L.LLVMGetNextInstruction(inst)) {
         int op = L.LLVMGetInstructionOpcode(inst);
         LLVMValueRef ptr = op == OP_STORE ? L.LLVMGetOperand(inst, 1) : NULL;
         if (op == OP_CALL) {
            LLVMValueRef callee = L.LLVMGetCalledValue(inst);
            const char *name = callee && L.LLVMIsAFunction(callee) ? air_name(callee, NULL) : "";
            if (air_starts(name, "llvm.memcpy.") || air_starts(name, "llvm.memmove.") || air_starts(name, "llvm.memset."))
               ptr = L.LLVMGetOperand(inst, 0);
         }
         /* down to the global: GEPs, casts */
         for (unsigned k = 0; ptr && k < 16 && !L.LLVMIsAGlobalVariable(ptr); k++) {
            if (L.LLVMIsAConstantExpr(ptr) || L.LLVMGetInstructionOpcode(ptr) == OP_GEP ||
                L.LLVMGetInstructionOpcode(ptr) == OP_BITCAST || L.LLVMGetInstructionOpcode(ptr) == OP_ADDRSPACECAST)
               ptr = L.LLVMGetOperand(ptr, 0);
            else
               ptr = NULL;
         }
         if (ptr && L.LLVMIsAGlobalVariable(ptr)) {
            struct air_mem *m = air_eval_mem(e, ptr);
            m->stored = true;
            memset(m->known, 0, m->size);
         }
      }
   }
}

static void
air_eval_static_init(struct air_eval *e, LLVMValueRef fn)
{
   LLVMBasicBlockRef bb = L.LLVMGetEntryBasicBlock(fn), prev = NULL;
   while (bb) {
      LLVMBasicBlockRef next = NULL;
      for (LLVMValueRef inst = L.LLVMGetFirstInstruction(bb); inst; inst = L.LLVMGetNextInstruction(inst)) {
         if (++e->steps > 200000)
            goto unknown;
         int op = L.LLVMGetInstructionOpcode(inst);
         if (op == OP_RET)
            return;
         if (op == OP_SWITCH) {
            e->t->rf_init_inexact = true;
            struct air_ev c = air_eval_value(e, L.LLVMGetOperand(inst, 0));
            if (!c.known || c.mem)
               goto unknown;
            next = L.LLVMGetSuccessor(inst, 0);
            unsigned cases = L.LLVMGetNumSuccessors(inst);
            for (unsigned k = 1; k < cases; k++) {
               LLVMValueRef v = L.LLVMGetOperand(inst, 2 * k);
               uint64_t mask = BITFIELD64_MASK(MIN2(64, air_width_of(e->t, v)));
               if (L.LLVMIsAConstantInt(v) && ((L.LLVMConstIntGetZExtValue(v) ^ air_ev_u64(&c)) & mask) == 0) {
                  next = L.LLVMGetSuccessor(inst, k);
                  break;
               }
            }
            break;
         }
         if (op == OP_BR) {
            if (L.LLVMIsConditional(inst)) {
               e->t->rf_init_inexact = true;
               struct air_ev c = air_eval_value(e, L.LLVMGetCondition(inst));
               if (!c.known)
                  goto unknown;
               next = L.LLVMGetSuccessor(inst, (c.b[0] & 1) ? 0 : 1);
            } else {
               next = L.LLVMGetSuccessor(inst, 0);
            }
            break;
         }
         if (!air_eval_instruction(e, inst, prev)) {
            if (getenv("NVMTL_AIR_NIR_DEBUG")) {
               LLVMValueRef callee = op == OP_CALL ? L.LLVMGetCalledValue(inst) : NULL;
               fprintf(stderr, "air-nir: static initializer %s stops at LLVM opcode %d %s\n", air_name(fn, NULL), op,
                       callee ? air_name(callee, NULL) : air_name(inst, NULL));
            }
            goto unknown;
         }
      }
      if (!next)
         goto unknown;
      prev = bb;
      bb = next;
   }
unknown:
   /* what this initializer would have left is not known: every global it stores to is unknown */
   air_eval_mark_stored(e, fn);
}

/* Applies the request's function-constant values to the module before LLVM's passes; true when the module has function
 * constants (and the passes that fold what they decide should run). */
static bool
air_fc_specialize(struct air_tr *t, LLVMContextRef ctx)
{
   if (!air_has_fc_values(t))
      return false;
   for (uint32_t i = 0; i < t->req->fc_count; i++) {
      for (uint32_t j = 0; j < i; j++) {
         if (t->req->fc_indices[j] == t->req->fc_indices[i])
            air_refuse(t, NVMTL_AIR_NIR_BAD_REQUEST, "function constant %u is given twice", t->req->fc_indices[i]);
      }
      if (!t->req->fc_payloads[i] && t->req->fc_sizes[i])
         air_refuse(t, NVMTL_AIR_NIR_BAD_REQUEST, "function constant %u has no payload", t->req->fc_indices[i]);
   }
   t->layout = L.LLVMGetModuleDataLayout(t->module);
   bool any = false;
   for (LLVMValueRef g = L.LLVMGetFirstGlobal(t->module); g; g = L.LLVMGetNextGlobal(g)) {
      uint32_t index, size = 0;
      if (!air_fc_index(g, &index))
         continue;
      any = true;
      const uint8_t *payload = air_fc_given(t, index, &size);
      LLVMTypeRef vty = L.LLVMGlobalGetValueType(g);
      if (!payload) {
         /* Round 12: a constant the request does not give reads 0, as the translator's: its specialization leaves the
          * global undef (fc_air_specialize.rs), the module declares it a Private variable initialized with
          * OpConstantNull, and the static initializer it runs at the entry reads that 0 (is_function_constant_defined
          * of it is false, integer_simd.rs). CoreAnimation leaves optional constants unset (fixed_vert_*_gen's
          * fc_texcoord_count0/1), which sent its pipelines to the SPIR-V road. */
         L.LLVMSetInitializer(g, L.LLVMConstNull(vty));
         L.LLVMSetExternallyInitialized(g, 0);
         L.LLVMSetGlobalConstant(g, 1);
         continue;
      }
      uint64_t want = L.LLVMStoreSizeOfType(t->layout, vty);
      if (size != want)
         air_refuse(t, NVMTL_AIR_NIR_BAD_REQUEST, "function constant %u has %u bytes, its type %llu", index, size,
                    (unsigned long long)want);
      if (air_fc_bool_abi(g) && payload[0] > 1)
         air_refuse(t, NVMTL_AIR_NIR_BAD_REQUEST, "function constant %u is a bool, given %u", index, payload[0]);
      uint8_t bytes[64] = { 0 };
      if (size > sizeof bytes)
         unsupported(t, "function constant %u of %u bytes", index, size);
      memcpy(bytes, payload, size);
      LLVMValueRef c = air_constant_from_bytes(t, ctx, vty, bytes);
      if (!c)
         unsupported(t, "function constant %u of a type this cannot build (%s)", index, air_name(g, NULL));
      L.LLVMSetInitializer(g, c);
      L.LLVMSetExternallyInitialized(g, 0);
      L.LLVMSetGlobalConstant(g, 1);
   }
   if (!any)
      return false;

   /* air.is_function_constant_defined(@x.MTL_FC_INIT_n): whether the request gives n */
   LLVMValueRef defined = L.LLVMGetNamedFunction(t->module, "air.is_function_constant_defined");
   if (defined) {
      struct util_dynarray calls;
      util_dynarray_init(&calls, t->mem);
      for (LLVMUseRef u = L.LLVMGetFirstUse(defined); u; u = L.LLVMGetNextUse(u)) {
         LLVMValueRef call = L.LLVMGetUser(u);
         if (L.LLVMGetInstructionOpcode(call) == OP_CALL && L.LLVMGetCalledValue(call) == defined)
            util_dynarray_append(&calls, call);
      }
      util_dynarray_foreach(&calls, LLVMValueRef, pc) {
         LLVMValueRef g = L.LLVMGetOperand(*pc, 0);
         while (L.LLVMIsAConstantExpr(g))
            g = L.LLVMGetOperand(g, 0);
         uint32_t index, size;
         if (!L.LLVMIsAGlobalVariable(g) || !air_fc_index(g, &index))
            unsupported(t, "air.is_function_constant_defined of something that is not a function constant");
         const bool given = air_fc_given(t, index, &size) != NULL;
         t->rf_init_inexact |= given;
         /* round 18: where the call's uses were, for the function-constant view (air_k18_build): the translator's
          * specialization makes a given constant's call `icmp eq i32 0, 0` and leaves another's a call */
         {
            LLVMBasicBlockRef cb = L.LLVMGetInstructionParent(*pc);
            LLVMValueRef cf = L.LLVMGetBasicBlockParent(cb);
            unsigned ord = 0;
            for (LLVMBasicBlockRef b = L.LLVMGetFirstBasicBlock(cf); b; b = L.LLVMGetNextBasicBlock(b))
               for (LLVMValueRef ins = L.LLVMGetFirstInstruction(b); ins && ins != *pc; ins = L.LLVMGetNextInstruction(ins))
                  ord++;
            if (!t->k18_defs) {
               t->k18_defs = rzalloc(t->mem, struct util_dynarray);
               util_dynarray_init(t->k18_defs, t->mem);
            }
            for (LLVMUseRef u = L.LLVMGetFirstUse(*pc); u; u = L.LLVMGetNextUse(u)) {
               LLVMValueRef user = L.LLVMGetUser(u);
               for (int op = 0; op < L.LLVMGetNumOperands(user); op++)
                  if (L.LLVMGetOperand(user, op) == *pc) {
                     struct air_k18_def d = { user, (unsigned)op, given, cf, ord };
                     util_dynarray_append(t->k18_defs, d);
                  }
            }
            t->k18_defs_fn = t->k18_defs_fn ? t->k18_defs_fn : _mesa_pointer_set_create(t->mem);
            if (given)
               _mesa_set_add(t->k18_defs_fn, cf);   /* a function whose fold substitutes the icmp */
         }
         L.LLVMReplaceAllUsesWith(*pc, L.LLVMConstInt(L.LLVMInt1TypeInContext(ctx), given, 0));
         L.LLVMInstructionEraseFromParent(*pc);
      }
   }

   /* run the static initializers; every global they fill with known bytes becomes that constant */
   struct air_eval e = { .t = t };
   e.mems = _mesa_pointer_hash_table_create(t->mem);
   e.vals = _mesa_pointer_hash_table_create(t->mem);
   /* Round 15: as the translator runs them (native/emitter/mod.rs: inject_static_initializer_calls at the entry, in the
    * order of the module's functions, after the suffix inline_simple_static_initializers moves into the entry keeps
    * that order; native/parse.rs: a function is one by the section its define line names, not by @llvm.global_ctors,
    * which it never reads): every function of the section air.static_init, in the order the text defines them.
    * Before round 15 this ran @llvm.global_ctors' order first (RenderBox's modules list shader_blend's before the
    * custom effect's, which the text defines first). The functions of a parsed text are in the order of their define
    * lines: nothing references a static initializer before its definition once those lines are left out. */
   for (LLVMValueRef f = L.LLVMGetFirstFunction(t->module); f; f = L.LLVMGetNextFunction(f)) {
      const char *section = L.LLVMGetSection(f);
      if (!L.LLVMIsDeclaration(f) && section && !strcmp(section, "air.static_init"))
         air_eval_static_init(&e, f);
   }
   hash_table_foreach(e.mems, he) {
      struct air_mem *m = he->data;
      if (!m->stored)
         continue;
      bool known = true;
      for (uint64_t i = 0; i < m->size && known; i++)
         known = m->known[i];
      if (!known)
         continue;
      LLVMValueRef c = air_constant_from_bytes(t, ctx, L.LLVMGlobalGetValueType(m->global), m->bytes);
      if (!c)
         continue;
      L.LLVMSetInitializer(m->global, c);
      L.LLVMSetExternallyInitialized(m->global, 0);
      L.LLVMSetGlobalConstant(m->global, 1);
   }
   return true;
}

/* Every function the kernel may call is inlined: Apple's compiler builds with optsize, and the inliner's threshold
 * for it leaves calls (Espresso's and MPS's helpers among them) that this frontend cannot translate. */
static void
air_mark_inline(struct air_tr *t, LLVMContextRef ctx)
{
   const unsigned always = L.LLVMGetEnumAttributeKindForName("alwaysinline", 12);
   const unsigned never = L.LLVMGetEnumAttributeKindForName("noinline", 8);
   const unsigned optnone = L.LLVMGetEnumAttributeKindForName("optnone", 7);
   if (!always)
      return;
   LLVMAttributeRef attr = L.LLVMCreateEnumAttribute(ctx, always, 0);
   for (LLVMValueRef f = L.LLVMGetFirstFunction(t->module); f; f = L.LLVMGetNextFunction(f)) {
      if (L.LLVMIsDeclaration(f))   /* a kernel is called by nothing: marking it changes nothing */
         continue;
      if (never)
         L.LLVMRemoveEnumAttributeAtIndex(f, ~0u /* the function */, never);
      if (optnone)
         L.LLVMRemoveEnumAttributeAtIndex(f, ~0u, optnone);
      L.LLVMAddAttributeAtIndex(f, ~0u, attr);
   }
}

/* whether v is one of f's parameters */
static bool
air_is_param(LLVMValueRef f, LLVMValueRef v)
{
   const unsigned n = L.LLVMCountParams(f);
   for (unsigned i = 0; i < n; i++)
      if (L.LLVMGetParam(f, i) == v)
         return true;
   return false;
}

/* A phi or a select of handles the function takes as arguments (textures, samplers: pointers in address spaces 1 and
 * 2): Apple's GL compiles a GLSL helper that takes a sampler2D by passing every texture and sampler the shader binds
 * and choosing one with a switch on a constant the caller stored, which the inliner and SROA leave as a switch on a
 * literal (Minecraft's __main). */
static bool
air_has_handle_choice(struct air_tr *t)
{
   for (LLVMValueRef f = L.LLVMGetFirstFunction(t->module); f; f = L.LLVMGetNextFunction(f))
   for (LLVMBasicBlockRef bb = L.LLVMIsDeclaration(f) ? NULL : L.LLVMGetFirstBasicBlock(f); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
         const int op = L.LLVMGetInstructionOpcode(i);
         if (op != OP_PHI && op != OP_SELECT)
            continue;
         LLVMTypeRef ty = L.LLVMTypeOf(i);
         if (L.LLVMGetTypeKind(ty) != TY_POINTER || (L.LLVMGetPointerAddressSpace(ty) != 1 && L.LLVMGetPointerAddressSpace(ty) != 2))
            continue;
         bool all = true;
         if (op == OP_PHI) {
            for (unsigned k = 0; all && k < L.LLVMCountIncoming(i); k++)
               all = air_is_param(f, L.LLVMGetIncomingValue(i, k));
         } else
            all = air_is_param(f, L.LLVMGetOperand(i, 1)) && air_is_param(f, L.LLVMGetOperand(i, 2));
         if (all)
            return true;
      }
   }
   return false;
}

static void
air_run_passes(struct air_tr *t, LLVMContextRef ctx, bool fold)
{
   air_mark_inline(t, ctx);
   LLVMPassBuilderOptionsRef opts = L.LLVMCreatePassBuilderOptions();
   /* with function constants fixed, the branches they decide are folded before the kernel is read, so a value the
    * request did not give is refused only where a live path still reads it */
   LLVMErrorRef err = L.LLVMRunPasses(t->module, fold ? "always-inline,inline,function(sroa,sccp,instsimplify,simplifycfg,adce)"
                                                      : "always-inline,inline,function(sroa)", NULL, opts);
   /* a choice of argument handles: the branches on known values are folded, as the translator folds such a phi to the
    * one incoming value its known branches leave (passes/resource_phi_fold.rs); one that is still a choice after
    * that stays refused where a texture call meets it */
   if (!err && !fold && air_has_handle_choice(t))
      err = L.LLVMRunPasses(t->module, "function(sccp,instsimplify,simplifycfg,adce)", NULL, opts);
   L.LLVMDisposePassBuilderOptions(opts);
   /* NVMTL_AIR_NIR_DUMP=<file>: the module as the kernel is read from it, for looking into a refusal */
   const char *dump = getenv("NVMTL_AIR_NIR_DUMP");
   if (dump && *dump && !err) {
      FILE *f = fopen(dump, "w");
      char *text = f ? L.LLVMPrintModuleToString(t->module) : NULL;
      if (text) {
         fputs(text, f);
         L.LLVMDisposeMessage(text);
      }
      if (f)
         fclose(f);
   }
   if (err) {
      char *m = L.LLVMGetErrorMessage(err);
      snprintf(t->llvm_error, sizeof t->llvm_error, "%s", m ? m : "?");
      L.LLVMDisposeErrorMessage(m);
      air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "LLVM's inliner refused the module: %s", t->llvm_error);
   }
}

/* ---------------------------------------------------------------------------------------------------------------- */
/* Reflection (version 5, docs/AIR-TO-NIR.md phase 4)                                                                 */
/*                                                                                                                    */
/* With NVMTL_AIR_NIR_REFLECT the result also carries, as JSON, what the plugin reads from the translator's           */
/* reflection (nvmtl_reflect / nvmtl_reflect_fc: translator/translator/src/reflect and meta), with the translator's   */
/* keys and values: the bindings (kind, metal_index, descriptor, param_index, address_space, declared_size, extent,  */
/* type_layout, type_name, texture_shape, access, static_sampler), the varyings, the vertex attributes, the kernel's  */
/* default threadgroup size (local_size) and its max_work_group_size, and the keys a function this frontend          */
/* translates never has (tessellation, fragment_sample_positions, argument_buffer_fields, null or empty). It is read */
/* from the module as the translator's function-constant specialization leaves it (an argument a constant that is    */
/* known to be true keeps, one it knows to be false drops, one it cannot decide stays gated), by the translator's     */
/* rules for each stage, from the same metadata: so the plugin can take it instead of the translator's for a function */
/* this frontend translates. The keys the plugin never reads (footprints, descriptor_layout, render_targets, the     */
/* function constants, ...) are not written. A module whose reflection would need what this does not model gives    */
/* none (reflection NULL and reflection_why), and the plugin asks the translator.                                     */

#define AIR_RF_USED      1u   /* the parameter has a use in the entry (the translator: its name occurs in the body) */
#define AIR_RF_READNONE  2u
#define AIR_RF_READONLY  4u
#define AIR_RF_WRITEONLY 8u

struct air_rf_node {
   LLVMValueRef *ops;
   unsigned n;
};

static struct air_rf_node
air_rf_node(struct air_tr *t, LLVMValueRef node)
{
   struct air_rf_node x = { NULL, 0 };
   if (node && L.LLVMIsAMDNode(node))
      x.n = air_md_operands(node, &x.ops, t->mem);
   return x;
}

/* the index of the first operand that is the string marker, or -1 */
static int
air_rf_find(const struct air_rf_node *x, const char *marker)
{
   for (unsigned i = 0; i < x->n; i++) {
      const char *s = air_md_string(x->ops[i]);
      if (s && !strcmp(s, marker))
         return (int)i;
   }
   return -1;
}

/* an operand the translator's text reads as "i32 N", N a u32 */
static bool
air_rf_i32(LLVMValueRef v, uint32_t *out)
{
   if (!v || !L.LLVMIsAConstantInt(v) || L.LLVMGetIntTypeWidth(L.LLVMTypeOf(v)) != 32)
      return false;
   long long s = L.LLVMConstIntGetSExtValue(v);
   if (s < 0)
      return false;
   *out = (uint32_t)s;
   return true;
}

/* meta::i32_after_marker: the first "i32 N" after the marker */
static bool
air_rf_i32_after(const struct air_rf_node *x, const char *marker, uint32_t *out)
{
   int k = air_rf_find(x, marker);
   for (unsigned i = k < 0 ? x->n : (unsigned)k + 1; i < x->n; i++) {
      if (air_rf_i32(x->ops[i], out))
         return true;
   }
   return false;
}

/* meta::string_after_marker: the next string after the marker */
static const char *
air_rf_string_after(const struct air_rf_node *x, const char *marker)
{
   int k = air_rf_find(x, marker);
   for (unsigned i = k < 0 ? x->n : (unsigned)k + 1; i < x->n; i++) {
      const char *s = air_md_string(x->ops[i]);
      if (s)
         return s;
   }
   return NULL;
}

/* meta::declared_buffer_access: the node's text holds air.read_write, air.write or air.read */
static const char *
air_rf_declared_access(const struct air_rf_node *x)
{
   bool rw = false, w = false, r = false;
   for (unsigned i = 0; i < x->n; i++) {
      const char *s = air_md_string(x->ops[i]);
      if (!s)
         continue;
      rw |= strstr(s, "air.read_write") != NULL;
      w |= strstr(s, "air.write") != NULL;
      r |= strstr(s, "air.read") != NULL;
   }
   return rw ? "ReadWrite" : w ? "WriteOnly" : r ? "ReadOnly" : NULL;
}

/* Round 13: the value the translator's reflection gives a function-constant gate, worked out as the translator works
 * it out, so the reflection of a function whose gate a static initializer computes is this frontend's too.
 *
 * The translator's reflection of a function with constants (nvmtl_reflect_fc) reads the text its specialization makes
 * (fc_air_specialize.rs specialize_air_function_constants_unfolded): every given constant the module declares gets its
 * value as its global's initializer, a call of air.is_function_constant_defined of one becomes "icmp eq i32 0, 0", and
 * the gates are then rewritten by the values meta/globals.rs static_init_int_global_values finds in that text
 * (specialize_function_constant_metadata): it reads the text line by line, each static initializer's blocks one after
 * another as one straight line (a branch, a switch and a phi are not followed; a phi's value is not known), with
 * is_function_constant_defined false of a constant that is not given, a value it cannot work out unknown, and a global
 * stored with an unknown value unknown at the end. That is not always the value the function computes (which this
 * frontend's own evaluation gives the shader, as the translator's module runs its static initializer): this is ported
 * line for line from those functions (air_tx_*), over the request's own text, and a gate is the translator's value
 * only where the two agree or the function's value is not known either. Where the translator's specialization would
 * fail, or this cannot read the text as the translator does, the gate is not known (no reflection given). */

struct air_tx_s {
   const char *p;
   size_t n;
};

static struct air_tx_s
air_tx_mk(const char *p, size_t n)
{
   return (struct air_tx_s){ p, n };
}

static bool
air_tx_ws(char c)
{
   return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

static struct air_tx_s
air_tx_trim_start(struct air_tx_s s)
{
   while (s.n && air_tx_ws(*s.p))
      s.p++, s.n--;
   return s;
}

static struct air_tx_s
air_tx_trim(struct air_tx_s s)
{
   s = air_tx_trim_start(s);
   while (s.n && air_tx_ws(s.p[s.n - 1]))
      s.n--;
   return s;
}

/* the offset of the first n bytes of needle in s, or -1 */
static ptrdiff_t
air_tx_find(struct air_tx_s s, const char *needle)
{
   const size_t k = strlen(needle);
   if (k > s.n)
      return -1;
   for (size_t i = 0; i + k <= s.n; i++)
      if (!memcmp(s.p + i, needle, k))
         return (ptrdiff_t)i;
   return -1;
}

static ptrdiff_t
air_tx_rfind_c(struct air_tx_s s, char c)
{
   for (size_t i = s.n; i > 0; i--)
      if (s.p[i - 1] == c)
         return (ptrdiff_t)(i - 1);
   return -1;
}

static ptrdiff_t
air_tx_find_c(struct air_tx_s s, char c)
{
   const char *q = s.n ? memchr(s.p, c, s.n) : NULL;
   return q ? q - s.p : -1;
}

static bool
air_tx_starts(struct air_tx_s s, const char *pre)
{
   const size_t k = strlen(pre);
   return s.n >= k && !memcmp(s.p, pre, k);
}

static bool
air_tx_strip(struct air_tx_s *s, const char *pre)
{
   if (!air_tx_starts(*s, pre))
      return false;
   const size_t k = strlen(pre);
   s->p += k;
   s->n -= k;
   return true;
}

static bool
air_tx_eq(struct air_tx_s s, const char *z)
{
   return s.n == strlen(z) && !memcmp(s.p, z, s.n);
}

/* str::split_once */
static bool
air_tx_split_once(struct air_tx_s s, const char *sep, struct air_tx_s *a, struct air_tx_s *b)
{
   const ptrdiff_t at = air_tx_find(s, sep);
   if (at < 0)
      return false;
   *a = air_tx_mk(s.p, (size_t)at);
   *b = air_tx_mk(s.p + at + strlen(sep), s.n - (size_t)at - strlen(sep));
   return true;
}

/* the k-th piece of s split at c (str::split(c).nth(k)), false when there are fewer */
static bool
air_tx_piece(struct air_tx_s s, char c, unsigned k, struct air_tx_s *out)
{
   for (;;) {
      const ptrdiff_t at = air_tx_find_c(s, c);
      const struct air_tx_s here = air_tx_mk(s.p, at < 0 ? s.n : (size_t)at);
      if (!k) {
         *out = here;
         return true;
      }
      if (at < 0)
         return false;
      s = air_tx_mk(s.p + at + 1, s.n - (size_t)at - 1);
      k--;
   }
}

/* str::split_whitespace().last(), or s trimmed when it has none */
static struct air_tx_s
air_tx_last_word(struct air_tx_s s)
{
   s = air_tx_trim(s);
   size_t i = s.n;
   while (i && !air_tx_ws(s.p[i - 1]))
      i--;
   return air_tx_mk(s.p + i, s.n - i);
}

/* the first whitespace-separated word (str::split_whitespace().next()) */
static bool
air_tx_first_word(struct air_tx_s s, struct air_tx_s *w)
{
   s = air_tx_trim_start(s);
   size_t i = 0;
   while (i < s.n && !air_tx_ws(s.p[i]))
      i++;
   *w = air_tx_mk(s.p, i);
   return i > 0;
}

static struct air_tx_s
air_tx_trim_end_commas(struct air_tx_s s)
{
   while (s.n && s.p[s.n - 1] == ',')
      s.n--;
   return s;
}

/* u64::from_str and i64::from_str: an optional sign ('+' for u64, '+' or '-' for i64), then only digits, no overflow */
static bool
air_tx_parse_u64(struct air_tx_s s, uint64_t *out)
{
   if (s.n && s.p[0] == '+')
      s.p++, s.n--;
   if (!s.n)
      return false;
   uint64_t v = 0;
   for (size_t i = 0; i < s.n; i++) {
      if (s.p[i] < '0' || s.p[i] > '9')
         return false;
      const uint64_t d = (uint64_t)(s.p[i] - '0');
      if (v > (UINT64_MAX - d) / 10)
         return false;
      v = v * 10 + d;
   }
   *out = v;
   return true;
}

static bool
air_tx_parse_i64(struct air_tx_s s, int64_t *out)
{
   bool neg = false;
   if (s.n && (s.p[0] == '+' || s.p[0] == '-'))
      neg = s.p[0] == '-', s.p++, s.n--;
   if (!s.n)
      return false;
   uint64_t v = 0;
   for (size_t i = 0; i < s.n; i++) {
      if (s.p[i] < '0' || s.p[i] > '9')
         return false;
      v = v * 10 + (uint64_t)(s.p[i] - '0');
      if (v > (uint64_t)INT64_MAX + (neg ? 1 : 0))
         return false;
   }
   *out = neg ? (int64_t)(0 - v) : (int64_t)v;
   return true;
}

/* value.parse::<u64>().or_else(|_| value.parse::<i64>().map(|v| v as u64)) */
static bool
air_tx_parse_int(struct air_tx_s s, uint64_t *out)
{
   int64_t i;
   if (air_tx_parse_u64(s, out))
      return true;
   if (!air_tx_parse_i64(s, &i))
      return false;
   *out = (uint64_t)i;
   return true;
}

static bool
air_tx_parse_u32(struct air_tx_s s, uint32_t *out)
{
   uint64_t v;
   if (!air_tx_parse_u64(s, &v) || v > UINT32_MAX)
      return false;
   *out = (uint32_t)v;
   return true;
}

enum air_tx_kind { AIR_TX_BOOL, AIR_TX_INT, AIR_TX_VEC };
struct air_tx_val {
   enum air_tx_kind k;
   uint64_t v;          /* the bool (0 or 1) or the integer */
   unsigned lanes;
   uint64_t *lane;
};

struct air_tx {
   struct air_tr *t;
   void *mem;
   struct air_tx_s text;
   struct hash_table *globals;    /* "@name" -> struct air_tx_val */
   struct set *unknown;           /* "@name" stored with a value not worked out */
   struct hash_table *env;        /* "%name" of the static initializer being read */
   /* the request's constants the module declares (fc_air_specialize.rs requested), with the line's replacement */
   unsigned nreq;
   struct {
      uint32_t index;
      char *type_name, *literal;
      bool replaced;
   } req[256];
};

static char *
air_tx_dup(struct air_tx *x, struct air_tx_s s)
{
   return ralloc_strndup(x->mem, s.p, s.n);
}

static struct air_tx_val *
air_tx_new(struct air_tx *x, enum air_tx_kind k, uint64_t v)
{
   struct air_tx_val *r = rzalloc(x->mem, struct air_tx_val);
   r->k = k;
   r->v = v;
   return r;
}

static struct air_tx_val *
air_tx_get(struct hash_table *h, struct air_tx *x, struct air_tx_s name)
{
   char *z = air_tx_dup(x, name);
   struct hash_entry *e = _mesa_hash_table_search(h, z);
   ralloc_free(z);
   return e ? e->data : NULL;
}

/* parse_global_name: from the first '@' to whitespace or one of ",)([]" */
static bool
air_tx_global_name(struct air_tx_s s, struct air_tx_s *name)
{
   const ptrdiff_t at = air_tx_find_c(s, '@');
   if (at < 0)
      return false;
   size_t i = (size_t)at;
   while (i < s.n && !air_tx_ws(s.p[i]) && !strchr(",)([]", s.p[i]))
      i++;
   *name = air_tx_mk(s.p + at, i - (size_t)at);
   return name->n > 1;
}

/* integer_result_width_and_mask: the first word (split at whitespace and commas) that is 'i' and a u32 */
static bool
air_tx_width_mask(struct air_tx_s s, uint32_t *width, uint64_t *mask)
{
   size_t i = 0;
   while (i <= s.n) {
      size_t j = i;
      while (j < s.n && !air_tx_ws(s.p[j]) && s.p[j] != ',')
         j++;
      struct air_tx_s w = air_tx_mk(s.p + i, j - i);
      uint32_t bits;
      if (air_tx_strip(&w, "i") && air_tx_parse_u32(w, &bits)) {
         if (bits >= 1 && bits <= 63) {
            *width = bits;
            *mask = (UINT64_C(1) << bits) - 1;
            return true;
         }
         if (bits == 64) {
            *width = 64;
            *mask = UINT64_MAX;
            return true;
         }
         return false;
      }
      i = j + 1;
   }
   return false;
}

/* integer_initializer: a global's integer or integer-vector initializer */
static struct air_tx_val *
air_tx_initializer(struct air_tx *x, struct air_tx_s rest)
{
   struct air_tx_s before, init;
   if (!air_tx_split_once(rest, " global ", &before, &init) && !air_tx_split_once(rest, " constant ", &before, &init))
      return NULL;
   const bool fc_section = air_tx_find(rest, "air.fc_initializer") >= 0;
   if (air_tx_starts(init, "<")) {
      const ptrdiff_t end = air_tx_find_c(init, '>');
      if (end < 0)
         return NULL;
      struct air_tx_s vty = air_tx_mk(init.p + 1, (size_t)end - 1), lanes_s, ety;
      if (!air_tx_split_once(vty, " x ", &lanes_s, &ety))
         return NULL;
      uint64_t lanes;
      uint32_t width;
      struct air_tx_s ew = ety;
      if (!air_tx_parse_u64(lanes_s, &lanes) || !air_tx_strip(&ew, "i") || !air_tx_parse_u32(ew, &width) || !width ||
          width > 32 || lanes > 4096)
         return NULL;
      struct air_tx_s vec = air_tx_trim_start(air_tx_mk(init.p + end + 1, init.n - (size_t)end - 1));
      if (air_tx_starts(vec, "<")) {
         const ptrdiff_t close = air_tx_find_c(vec, '>');
         if (close < 0)
            return NULL;
         vec.n = (size_t)close + 1;
      } else {
         struct air_tx_s first;
         air_tx_piece(vec, ',', 0, &first);
         vec = air_tx_trim(first);
      }
      struct air_tx_val *r = air_tx_new(x, AIR_TX_VEC, 0);
      r->lanes = (unsigned)lanes;
      r->lane = rzalloc_array(r, uint64_t, r->lanes + 1);
      if (air_tx_eq(vec, "undef") || air_tx_eq(vec, "zeroinitializer"))
         return fc_section ? r : NULL;
      if (!air_tx_strip(&vec, "<") || !vec.n || vec.p[vec.n - 1] != '>')
         return NULL;
      vec.n--;
      const uint64_t mask = width == 32 ? UINT32_MAX : (UINT64_C(1) << width) - 1;
      unsigned got = 0;
      for (unsigned k = 0;; k++) {
         struct air_tx_s lane, ty, val;
         if (!air_tx_piece(vec, ',', k, &lane))
            break;
         lane = air_tx_trim(lane);
         uint64_t v;
         if (!air_tx_split_once(lane, " ", &ty, &val) || ty.n != ety.n || memcmp(ty.p, ety.p, ty.n) ||
             !air_tx_parse_int(val, &v))
            return NULL;
         if (got < r->lanes)
            r->lane[got] = v & mask;
         got++;
      }
      return got == r->lanes ? r : NULL;
   }
   struct air_tx_s ty, val;
   uint32_t width;
   uint64_t mask;
   struct air_tx_s tw;
   if (!air_tx_first_word(init, &ty))
      return NULL;
   tw = ty;
   if (!air_tx_strip(&tw, "i") || !air_tx_parse_u32(tw, &width) || (width != 8 && width != 16 && width != 32 && width != 64) ||
       !air_tx_width_mask(ty, &width, &mask))
      return NULL;
   if (!air_tx_first_word(air_tx_mk(ty.p + ty.n, init.n - (size_t)(ty.p + ty.n - init.p)), &val))
      return NULL;
   val = air_tx_trim_end_commas(val);
   if (air_tx_eq(val, "undef") && fc_section)
      return air_tx_new(x, AIR_TX_INT, 0);
   uint64_t v;
   if (!air_tx_parse_int(val, &v))
      return NULL;
   return air_tx_new(x, AIR_TX_INT, v & mask);
}

/* eval_value_token */
static struct air_tx_val *
air_tx_token(struct air_tx *x, struct air_tx_s tok)
{
   tok = air_tx_trim_end_commas(air_tx_trim(tok));
   if (air_tx_eq(tok, "true"))
      return air_tx_new(x, AIR_TX_BOOL, 1);
   if (air_tx_eq(tok, "false"))
      return air_tx_new(x, AIR_TX_BOOL, 0);
   if (air_tx_starts(tok, "%"))
      return air_tx_get(x->env, x, tok);
   if (air_tx_starts(tok, "@"))
      return air_tx_get(x->globals, x, tok);
   uint64_t v;
   return air_tx_parse_int(tok, &v) ? air_tx_new(x, AIR_TX_INT, v) : NULL;
}

/* value_token */
static struct air_tx_s
air_tx_value_token(struct air_tx_s s)
{
   return air_tx_trim_end_commas(air_tx_last_word(s));
}

static bool
air_tx_int(struct air_tx *x, struct air_tx_s s, uint64_t *v)
{
   const struct air_tx_val *r = air_tx_token(x, air_tx_value_token(s));
   if (!r || r->k == AIR_TX_VEC)
      return false;
   *v = r->v;
   return true;
}

static bool
air_tx_two(struct air_tx *x, struct air_tx_s s, uint64_t *a, uint64_t *b)
{
   struct air_tx_s p0, p1;
   return air_tx_piece(s, ',', 0, &p0) && air_tx_piece(s, ',', 1, &p1) && air_tx_int(x, p0, a) && air_tx_int(x, p1, b);
}

static int64_t
air_tx_signed(uint64_t v, uint32_t width)
{
   const unsigned shift = 64 - MIN2(width, 64);
   return shift >= 64 ? 0 : (int64_t)(v << shift) >> shift;
}

/* the arguments of a call: between the first '(' and the last ')' */
static bool
air_tx_call_args(struct air_tx_s s, struct air_tx_s *args)
{
   const ptrdiff_t open = air_tx_find_c(s, '(');
   if (open < 0)
      return false;
   struct air_tx_s after = air_tx_mk(s.p + open + 1, s.n - (size_t)open - 1);
   const ptrdiff_t close = air_tx_rfind_c(after, ')');
   if (close < 0)
      return false;
   *args = air_tx_mk(after.p, (size_t)close);
   return true;
}

/* eval_static_rhs */
static struct air_tx_val *
air_tx_rhs(struct air_tx *x, struct air_tx_s rhs)
{
   static const char *const minmax[] = { "umax", "umin", "smax", "smin" };
   static const char *const binops[] = { "add", "sub", "mul", "and", "or", "xor", "udiv", "urem", "sdiv", "srem", "shl",
                                         "lshr", "ashr" };
   if (air_tx_find(rhs, "@air.is_function_constant_defined(") >= 0)
      return air_tx_new(x, AIR_TX_BOOL, 0);
   for (unsigned m = 0; m < ARRAY_SIZE(minmax); m++) {
      char pat[32];
      snprintf(pat, sizeof pat, "@llvm.%s.", minmax[m]);
      struct air_tx_s a, rest, args;
      if (!air_tx_split_once(rhs, pat, &a, &rest))
         continue;
      uint64_t l, r, mask;
      uint32_t width;
      if (!air_tx_call_args(rest, &args) || !air_tx_two(x, args, &l, &r) || !air_tx_width_mask(args, &width, &mask))
         return NULL;
      l &= mask, r &= mask;
      uint64_t v = m == 0 ? MAX2(l, r) : m == 1 ? MIN2(l, r) :
                   m == 2 ? (uint64_t)MAX2(air_tx_signed(l, width), air_tx_signed(r, width)) :
                            (uint64_t)MIN2(air_tx_signed(l, width), air_tx_signed(r, width));
      return air_tx_new(x, AIR_TX_INT, v & mask);
   }
   if (air_tx_find(rhs, "@air.normalize_function_constant_predicate.") >= 0) {
      struct air_tx_s args;
      uint64_t v;
      if (!air_tx_call_args(rhs, &args) || !air_tx_int(x, args, &v))
         return NULL;
      return air_tx_new(x, AIR_TX_INT, v != 0);
   }
   if (air_tx_starts(rhs, "load ")) {
      struct air_tx_s g;
      if (!air_tx_global_name(rhs, &g))
         return NULL;
      return air_tx_get(x->globals, x, g);
   }
   struct air_tx_s rest = rhs;
   if (air_tx_strip(&rest, "extractelement ")) {
      struct air_tx_s p0, p1;
      uint64_t idx;
      if (!air_tx_piece(rest, ',', 0, &p0) || !air_tx_piece(rest, ',', 1, &p1))
         return NULL;
      const struct air_tx_val *vec = air_tx_token(x, air_tx_last_word(p0));
      if (!vec || !air_tx_int(x, p1, &idx) || vec->k != AIR_TX_VEC || idx >= vec->lanes)
         return NULL;
      return air_tx_new(x, AIR_TX_INT, vec->lane[idx]);
   }
   for (unsigned o = 0; o < ARRAY_SIZE(binops); o++) {
      rest = rhs;
      if (!air_tx_strip(&rest, binops[o]) || !air_tx_strip(&rest, " "))
         continue;
      uint64_t l, r, mask, v;
      uint32_t width;
      if (!air_tx_two(x, rest, &l, &r) || !air_tx_width_mask(rest, &width, &mask))
         return NULL;
      l &= mask, r &= mask;
      const int64_t sl = air_tx_signed(l, width), sr = air_tx_signed(r, width);
      switch (o) {
      case 0: v = l + r; break;
      case 1: v = l - r; break;
      case 2: v = l * r; break;
      case 3: v = l & r; break;
      case 4: v = l | r; break;
      case 5: v = l ^ r; break;
      case 6: if (!r) return NULL; v = l / r; break;
      case 7: if (!r) return NULL; v = l % r; break;
      case 8: if (!sr || (sl == INT64_MIN && sr == -1)) return NULL; v = (uint64_t)(sl / sr); break;
      case 9: if (!sr || (sl == INT64_MIN && sr == -1)) return NULL; v = (uint64_t)(sl % sr); break;
      case 10: if (r >= width) return NULL; v = l << r; break;
      case 11: if (r >= width) return NULL; v = l >> r; break;
      default: if (r >= width) return NULL; v = (uint64_t)(sl >> MIN2(r, 63)); break;
      }
      return air_tx_new(x, AIR_TX_INT, v & mask);
   }
   rest = rhs;
   if (air_tx_strip(&rest, "icmp ")) {
      struct air_tx_s pred, ops;
      uint64_t l, r, mask;
      uint32_t width;
      if (!air_tx_split_once(rest, " ", &pred, &ops) || !air_tx_two(x, ops, &l, &r) || !air_tx_width_mask(ops, &width, &mask))
         return NULL;
      l &= mask, r &= mask;
      const int64_t sl = air_tx_signed(l, width), sr = air_tx_signed(r, width);
      bool b;
      if (air_tx_eq(pred, "eq")) b = l == r;
      else if (air_tx_eq(pred, "ne")) b = l != r;
      else if (air_tx_eq(pred, "ugt")) b = l > r;
      else if (air_tx_eq(pred, "uge")) b = l >= r;
      else if (air_tx_eq(pred, "ult")) b = l < r;
      else if (air_tx_eq(pred, "ule")) b = l <= r;
      else if (air_tx_eq(pred, "sgt")) b = sl > sr;
      else if (air_tx_eq(pred, "sge")) b = sl >= sr;
      else if (air_tx_eq(pred, "slt")) b = sl < sr;
      else if (air_tx_eq(pred, "sle")) b = sl <= sr;
      else return NULL;
      return air_tx_new(x, AIR_TX_BOOL, b);
   }
   rest = rhs;
   if (air_tx_strip(&rest, "select ")) {
      struct air_tx_s p0, pc;
      if (!air_tx_piece(rest, ',', 0, &p0))
         return NULL;
      const struct air_tx_val *c = air_tx_token(x, air_tx_value_token(p0));
      if (!c || c->k == AIR_TX_VEC)
         return NULL;
      if (!air_tx_piece(rest, ',', c->v ? 1 : 2, &pc))
         return NULL;
      return air_tx_token(x, air_tx_value_token(pc));
   }
   rest = rhs;
   if (air_tx_strip(&rest, "trunc ") || air_tx_strip(&rest, "zext ")) {
      struct air_tx_s val, to;
      uint64_t v, mask;
      uint32_t width;
      if (!air_tx_split_once(rest, " to ", &val, &to) || !air_tx_int(x, val, &v) || !air_tx_width_mask(to, &width, &mask))
         return NULL;
      return air_tx_new(x, AIR_TX_INT, v & mask);
   }
   if (air_tx_find(rhs, "function_constant_predicate") >= 0) {
      const ptrdiff_t open = air_tx_rfind_c(rhs, '('), close = air_tx_rfind_c(rhs, ')');
      uint64_t v;
      if (open < 0 || close < 0 || close < open + 1 ||
          !air_tx_int(x, air_tx_mk(rhs.p + open + 1, (size_t)(close - open - 1)), &v))
         return NULL;
      return air_tx_new(x, AIR_TX_INT, v);
   }
   return NULL;
}

/* air_static_init.rs define_line_declares_static_initializer: the attributes after the parameter list name the
 * section "air.static_init" */
static bool
air_tx_static_init_define(struct air_tx_s line)
{
   size_t depth = 0, i = 0;
   bool quoted = false, escaped = false, found = false;
   for (; i < line.n; i++) {
      const char c = line.p[i];
      if (quoted) {
         if (escaped)
            escaped = false;
         else if (c == '\\')
            escaped = true;
         else if (c == '"')
            quoted = false;
         continue;
      }
      if (c == '"')
         quoted = true;
      else if (c == '(')
         depth++;
      else if (c == ')') {
         if (!depth)
            return false;
         if (--depth == 0) {
            found = true;
            break;
         }
      }
   }
   if (!found)
      return false;
   struct air_tx_s rest = air_tx_mk(line.p + i + 1, line.n - i - 1);
   for (ptrdiff_t at; (at = air_tx_find(rest, "section ")) >= 0;) {
      struct air_tx_s after = air_tx_trim_start(air_tx_mk(rest.p + at + 8, rest.n - (size_t)at - 8));
      if (air_tx_strip(&after, "\"")) {
         const ptrdiff_t end = air_tx_find_c(after, '"');
         if (end >= 0 && air_tx_eq(air_tx_mk(after.p, (size_t)end), "air.static_init"))
            return true;
      }
      rest = air_tx_mk(rest.p + at + 8, rest.n - (size_t)at - 8);
   }
   return false;
}

/* fc_specialize.rs fc_init_index: the digits after the first "MTL_FC_INIT_" */
static bool
air_tx_fc_index(struct air_tx_s s, uint32_t *index)
{
   const ptrdiff_t at = air_tx_find(s, "MTL_FC_INIT_");
   if (at < 0)
      return false;
   size_t i = (size_t)at + 12, j = i;
   while (j < s.n && s.p[j] >= '0' && s.p[j] <= '9')
      j++;
   return air_tx_parse_u32(air_tx_mk(s.p + i, j - i), index);
}

/* One line of the specialized text (fc_air_specialize.rs specialize_air_function_constants_unfolded): *out is the
 * line as that text has it. false where the specialization fails. */
static bool
air_tx_special_line(struct air_tx *x, struct air_tx_s line, struct air_tx_s *out, char **owned)
{
   *out = line;
   *owned = NULL;
   if (air_tx_starts(air_tx_trim_start(line), "declare "))
      return true;
   if (air_tx_find(line, "@air.is_function_constant_defined(") >= 0) {
      uint32_t index;
      if (!air_tx_fc_index(line, &index))
         return false;
      for (unsigned r = 0; r < x->nreq; r++) {
         if (x->req[r].index != index)
            continue;
         struct air_tx_s res, b;
         if (!air_tx_split_once(line, " = ", &res, &b))
            return false;
         *owned = ralloc_asprintf(x->mem, "%.*s = icmp eq i32 0, 0", (int)res.n, res.p);
         *out = air_tx_mk(*owned, strlen(*owned));
         return true;
      }
   }
   struct air_tx_s decl = air_tx_trim_start(line);
   uint32_t index;
   if (!air_tx_starts(decl, "@") || air_tx_find(line, " = ") < 0 || !air_tx_fc_index(line, &index))
      return true;
   for (unsigned r = 0; r < x->nreq; r++) {
      if (x->req[r].index != index)
         continue;
      const bool in_section = air_tx_find(line, "air.fc_initializer") >= 0;
      char *cn = ralloc_asprintf(x->mem, " constant %s undef", x->req[r].type_name);
      char *gn = ralloc_asprintf(x->mem, " global %s undef", x->req[r].type_name);
      ptrdiff_t at = air_tx_find(line, cn);
      const char *needle = cn, *kw = " constant ";
      if (at < 0) {
         at = air_tx_find(line, gn);
         needle = gn, kw = " global ";
      }
      if (at < 0)
         return !in_section;
      *owned = ralloc_asprintf(x->mem, "%.*s%s%s%.*s", (int)at, line.p, kw, x->req[r].literal,
                               (int)(line.n - (size_t)at - strlen(needle)), line.p + at + strlen(needle));
      *out = air_tx_mk(*owned, strlen(*owned));
      x->req[r].replaced = true;
      return true;
   }
   return true;
}

/* str::lines: at '\n', a '\r' before it dropped */
static bool
air_tx_next_line(struct air_tx_s *rest, struct air_tx_s *line)
{
   if (!rest->n)
      return false;
   const ptrdiff_t nl = air_tx_find_c(*rest, '\n');
   const size_t k = nl < 0 ? rest->n : (size_t)nl;
   *line = air_tx_mk(rest->p, k);
   if (line->n && line->p[line->n - 1] == '\r')
      line->n--;
   rest->p += nl < 0 ? k : k + 1;
   rest->n -= nl < 0 ? k : k + 1;
   return true;
}

/* the text before the first ';', trimmed (raw.split(';').next().unwrap_or(raw).trim()) */
static struct air_tx_s
air_tx_code(struct air_tx_s line)
{
   struct air_tx_s c;
   air_tx_piece(line, ';', 0, &c);
   return air_tx_trim(c);
}

/* llvm_typed_literal's scalar_literal for an integer type (the only literals integer_initializer reads); a type it
 * does not read gets a literal it does not read either. false where the translator's specialization fails. */
static bool
air_tx_literal(struct air_tx *x, const char *type_name, const char *abi, const uint8_t *bytes, uint32_t size, char **out)
{
   const char *us = strrchr(abi, '_');
   const bool bool_abi = !strcmp(abi, "b") || (us && !strcmp(us + 1, "b"));
   if (type_name[0] == '<') {
      unsigned lanes = 0;
      char scalar[16];
      if (sscanf(type_name, "<%u x %15[a-z0-9]>", &lanes, scalar) != 2 || lanes < 1 || lanes > 4)
         return false;
      const uint32_t ss = !strcmp(scalar, "i1") || !strcmp(scalar, "i8") ? 1 :
                          !strcmp(scalar, "i16") || !strcmp(scalar, "half") || !strcmp(scalar, "bfloat") ? 2 :
                          !strcmp(scalar, "i32") || !strcmp(scalar, "float") ? 4 :
                          !strcmp(scalar, "i64") || !strcmp(scalar, "double") ? 8 : 0;
      if (!ss || size != ss * lanes)
         return false;
      char *s = ralloc_strdup(x->mem, "<");
      for (unsigned l = 0; l < lanes; l++) {
         char *lit;
         if (!air_tx_literal(x, scalar, bool_abi ? "b" : "", bytes + l * ss, ss, &lit))
            return false;
         ralloc_asprintf_append(&s, "%s%s %s", l ? ", " : "", scalar, lit);
      }
      ralloc_strcat(&s, ">");
      *out = s;
      return true;
   }
   const uint32_t need = !strcmp(type_name, "i1") || !strcmp(type_name, "i8") ? 1 :
                         !strcmp(type_name, "i16") || !strcmp(type_name, "half") || !strcmp(type_name, "bfloat") ? 2 :
                         !strcmp(type_name, "i32") || !strcmp(type_name, "float") ? 4 :
                         !strcmp(type_name, "i64") || !strcmp(type_name, "double") ? 8 : 0;
   if (!need || size != need)
      return false;
   uint64_t u = 0;
   memcpy(&u, bytes, size);
   if (!strcmp(type_name, "i1")) {
      if (bytes[0] > 1)
         return false;
      *out = ralloc_asprintf(x->mem, "%u", bytes[0]);
      return true;
   }
   if (type_name[0] == 'i') {
      if (bool_abi && u > 1)
         return false;
      *out = ralloc_asprintf(x->mem, "%llu", (unsigned long long)u);
      return true;
   }
   if (!strcmp(type_name, "float")) {
      float f;
      memcpy(&f, bytes, 4);
      const double d = f;
      const float back = (float)d;
      if (memcmp(&back, bytes, 4))
         return false;
   }
   /* half, bfloat, float, double: an LLVM hexadecimal literal, which integer_initializer does not read */
   *out = ralloc_strdup(x->mem, "0x0");
   return true;
}

/* The values static_init_int_global_values finds in the specialized text: true and x->globals filled, or false where
 * the specialization fails or the text cannot be read as the translator reads it */
static bool
air_tx_run(struct air_tx *x)
{
   struct air_tr *t = x->t;
   x->globals = _mesa_hash_table_create(x->mem, _mesa_hash_string, _mesa_key_string_equal);
   x->unknown = _mesa_set_create(x->mem, _mesa_hash_string, _mesa_key_string_equal);
   /* meta::parse_function_constants: the declared constants, the first of each index */
   struct air_tx_s rest = x->text, line;
   struct { uint32_t index; char *type_name, *abi; } decl[256];
   unsigned ndecl = 0;
   while (air_tx_next_line(&rest, &line)) {
      struct air_tx_s l = air_tx_trim_start(line), name, after, base, marker;
      const ptrdiff_t eq = air_tx_find(l, " = ");
      if (!air_tx_starts(l, "@") || air_tx_find(l, ".MTL_FC_INIT_") < 0 || eq < 0)
         continue;
      name = air_tx_trim(air_tx_mk(l.p + 1, (size_t)eq - 1));
      if (!air_tx_split_once(name, ".MTL_FC_INIT_", &base, &marker))
         continue;
      size_t d = 0;
      while (d < marker.n && marker.p[d] >= '0' && marker.p[d] <= '9')
         d++;
      uint32_t index;
      if (!air_tx_parse_u32(air_tx_mk(marker.p, d), &index))
         continue;
      bool dup = false;
      for (unsigned k = 0; k < ndecl; k++)
         dup |= decl[k].index == index;
      if (dup)
         continue;
      if (ndecl == ARRAY_SIZE(decl))
         return false;
      struct air_tx_s abi = air_tx_mk(marker.p + d, marker.n - d), tyw;
      if (!air_tx_strip(&abi, "_"))
         abi.n = 0;
      /* fc_global_decl_type_and_initializer: the type after the first " constant " (or " global "), in the piece up
       * to the next one (split(..).nth(1)) */
      after = air_tx_mk(l.p + eq + 3, l.n - (size_t)eq - 3);
      char *type_name = ralloc_strdup(x->mem, "");
      struct air_tx_s a, b, b2, b3;
      const char *kw = air_tx_find(after, " constant ") >= 0 ? " constant " : " global ";
      if (air_tx_split_once(after, kw, &a, &b)) {
         if (air_tx_split_once(b, kw, &b2, &b3))
            b = b2;
         b = air_tx_trim_start(b);
         if (air_tx_starts(b, "<")) {
            const ptrdiff_t end = air_tx_find_c(b, '>');
            if (end >= 0)
               type_name = ralloc_strndup(x->mem, b.p, (size_t)end + 1);
         } else if (air_tx_first_word(b, &tyw)) {
            type_name = air_tx_dup(x, tyw);
         }
      }
      decl[ndecl].index = index;
      decl[ndecl].type_name = type_name;
      decl[ndecl].abi = air_tx_dup(x, abi);
      ndecl++;
   }
   /* requested: the given constants the module declares, with their literals */
   x->nreq = 0;
   for (uint32_t i = 0; air_has_fc_values(t) && i < t->req->fc_count; i++) {
      for (unsigned k = 0; k < ndecl; k++) {
         if (decl[k].index != t->req->fc_indices[i])
            continue;
         if (x->nreq == ARRAY_SIZE(x->req) || !t->req->fc_payloads[i])
            return false;
         char *lit;
         if (!air_tx_literal(x, decl[k].type_name, decl[k].abi, t->req->fc_payloads[i], t->req->fc_sizes[i], &lit))
            return false;
         x->req[x->nreq].index = decl[k].index;
         x->req[x->nreq].type_name = decl[k].type_name;
         x->req[x->nreq].literal = ralloc_asprintf(x->mem, "%s %s", decl[k].type_name, lit);
         x->req[x->nreq].replaced = false;
         x->nreq++;
      }
   }
   /* parse_static_global_initializers, over the specialized lines */
   rest = x->text;
   while (air_tx_next_line(&rest, &line)) {
      struct air_tx_s sl, name, init;
      char *owned;
      if (!air_tx_special_line(x, line, &sl, &owned))
         return false;
      struct air_tx_s c = air_tx_code(sl);
      if (air_tx_starts(c, "@") && (air_tx_find(c, " global ") >= 0 || air_tx_find(c, " constant ") >= 0) &&
          air_tx_split_once(c, " = ", &name, &init)) {
         struct air_tx_val *v = air_tx_initializer(x, init);
         if (v)
            _mesa_hash_table_insert(x->globals, air_tx_dup(x, air_tx_trim(name)), v);
      }
      if (owned)
         ralloc_free(owned);
   }
   for (unsigned r = 0; r < x->nreq; r++)
      if (!x->req[r].replaced)
         return false;   /* "AIR function-constant specialization did not replace index(es)" */
   /* static_init_global_values: each static initializer's lines in text order */
   bool in_init = false;
   rest = x->text;
   while (air_tx_next_line(&rest, &line)) {
      struct air_tx_s sl;
      char *owned;
      if (!air_tx_special_line(x, line, &sl, &owned))
         return false;
      struct air_tx_s c = air_tx_code(sl), r = c, name, rhs;
      if (air_tx_starts(c, "define ")) {
         in_init = air_tx_static_init_define(c);
         if (x->env)
            _mesa_hash_table_destroy(x->env, NULL);
         x->env = _mesa_hash_table_create(x->mem, _mesa_hash_string, _mesa_key_string_equal);
      } else if (!in_init || !c.n || c.p[c.n - 1] == ':' || air_tx_starts(c, "switch ")) {
         /* nothing */
      } else if (air_tx_eq(c, "}")) {
         in_init = false;
      } else if (air_tx_strip(&r, "store ")) {
         struct air_tx_s value, ptr, g;
         if (air_tx_split_once(r, ",", &value, &ptr) && air_tx_global_name(ptr, &g)) {
            struct air_tx_val *v = air_tx_token(x, air_tx_value_token(value));
            char *gz = air_tx_dup(x, g);
            if (v) {
               struct set_entry *u = _mesa_set_search(x->unknown, gz);
               if (u)
                  _mesa_set_remove(x->unknown, u);
               uint32_t w;
               uint64_t mask = UINT32_MAX;
               air_tx_width_mask(value, &w, &mask);
               if (v->k == AIR_TX_INT)
                  v = air_tx_new(x, AIR_TX_INT, v->v & mask);
               _mesa_hash_table_insert(x->globals, gz, v);
            } else {
               struct hash_entry *e = _mesa_hash_table_search(x->globals, gz);
               if (e)
                  _mesa_hash_table_remove(x->globals, e);
               _mesa_set_add(x->unknown, gz);
            }
         }
      } else if (air_tx_split_once(c, " = ", &name, &rhs)) {
         name = air_tx_trim(name);
         if (air_tx_starts(name, "%")) {
            struct air_tx_val *v = air_tx_rhs(x, air_tx_trim(rhs));
            if (v)
               _mesa_hash_table_insert(x->env, air_tx_dup(x, name), v);
         }
      }
      if (owned)
         ralloc_free(owned);
   }
   return true;
}

/* The translator's reflection's value of a gate's global (static_init_int_global_values: a bool, or an integer's low
 * 32 bits): 1 (not 0), 0, -1 when it has none, -2 when that cannot be said here */
/* The request's text read as the translator reads it (air_tx_run), once: t->tx, t->tx_run whether it could be */
static struct air_tx *
air_tx_ensure(struct air_tr *t)
{
   if (!(t->req->flags & NVMTL_AIR_NIR_TEXT_IR))
      return NULL;   /* the plugin hands the translator text; a bitcode request is not that text */
   if (!t->tx) {
      struct air_tx *x = rzalloc(t->mem, struct air_tx);
      x->t = t;
      x->mem = x;
      x->text = air_tx_mk(t->req->bitcode, t->req->bitcode_size);
      /* a text without its 0 or with one inside is read to its first 0, as the translator's CStr is */
      const char *z = memchr(x->text.p, 0, x->text.n);
      if (z)
         x->text.n = (size_t)(z - x->text.p);
      t->tx_run = air_tx_run(x);
      t->tx_ok = t->tx_run && x->nreq > 0;
      t->tx = x;
   }
   return t->tx;
}

static int
air_tx_gate(struct air_tr *t, const char *global)
{
   if (!air_tx_ensure(t))
      return -2;
   if (!t->tx_ok)
      return -2;
   struct hash_entry *e = _mesa_hash_table_search(t->tx->globals, global);
   if (!e || _mesa_set_search(t->tx->unknown, global))
      return -1;
   const struct air_tx_val *v = e->data;
   if (v->k == AIR_TX_VEC)
      return -1;
   return (uint32_t)v->v != 0;
}

/* Round 19: the same value of the translator's text as it is when no constant is given (its meta parse reads
 * static_init_int_global_values of the AIR itself, no specialization): air_tx_run with nothing requested */
static int
air_tx_gate_unspecialized(struct air_tr *t, const char *global)
{
   if (!air_tx_ensure(t) || !t->tx_run || t->tx->nreq)
      return -2;
   struct hash_entry *e = _mesa_hash_table_search(t->tx->globals, global);
   if (!e || _mesa_set_search(t->tx->unknown, global))
      return -1;
   const struct air_tx_val *v = e->data;
   if (v->k == AIR_TX_VEC)
      return -1;
   return (uint32_t)v->v != 0;
}

/* ---- Round 18, part 1: the translator's function-constant folding, as the kept-buffer port reads the module ---------
 *
 * Before it plans a function the translator folds what its function constants decide, so the CFG and the values the
 * kept-buffer decision depends on (air_k16_*) are those of its folded module, not the AIR's. In order:
 * 1. the specialization (fc_air_specialize.rs specialize_air_function_constants_unfolded, air_tx_special_line: the
 *    given constants' globals take their literals), then meta/globals.rs fold_static_init_struct_fields, which leaves
 *    the text as it is when candidate_structs finds no structure (one with such a structure is not ported);
 * 2. native/ir/parse.rs: static_init_globals = static_init_foldable_global_values of that text (air_k18_foldable):
 *    the static initializers' values (static_init_global_values, air_tx_run) of the globals derived from an
 *    air.fc_initializer global through the initializers' stores and locals, that the shader's own functions read
 *    only with a load (a global named in any other way is dropped), the air.fc_initializer globals themselves left out;
 * 3. native/emitter/mod.rs Emitter::new: inline_simple_static_initializers (a one-block initializer spliced at the
 *    entry: no block changes), fold_static_initializer_constants (native/ir/static_init.rs, air_k18_fold_fn: every
 *    function in the module's order, its instructions in the text's order: a load of such a global, an extractelement
 *    of a folded vector at a constant lane, an icmp eq or ne of two integers, an icmp ult or uge against 0, a select on
 *    a folded condition become a substitution; then, where any did, the folded instructions dropped, their uses
 *    substituted, and prune_constant_cfg_edges: a branch on true or false and a switch on a literal go to their one
 *    target, the blocks the entry no longer reaches dropped, the phis' incomings of edges gone dropped), then
 *    prune_unreachable_function_bodies (the functions no call in a kept block reaches from the entry and the static
 *    initializers, dropped);
 * 4. emit_function's prune_literal_branch_dead_blocks then finds no branch on a literal it prunes (a branch whose
 *    condition the substitution made another literal stays conditional: not ported).
 * The kept-buffer port reads that view: the functions, blocks and instructions kept, a substituted value as its
 * literal (one OpConstant) or as the value a folded select chose. What the view does not cover (a vector literal
 * operand, a substitution chain, a folded pointer, a non-integer load folded, a structure fold_static_init_struct_fields
 * would fold) leaves the module not ported. */

enum air_k18_kind { K18_OTHER, K18_BOOL, K18_INT, K18_SINT, K18_ZERO, K18_UNDEF, K18_VEC, K18_LOCAL, K18_FLOAT, K18_CVEC,
                     K18_DEFINED /* an air.is_function_constant_defined value the module no longer has */ };

/* a TypedValue as the fold reads or makes it: LlValue::Bool, Int (unsigned), SignedInt (a literal of the text, LLVM
 * printing an integer signed), Zero, Undef, Vector (of Int lanes, a folded load's), Local (a value of the function),
 * a float literal, a constant vector of the text (`<...>` or `splat (...)`); other: a global, a constant expression */
struct air_k18_val {
   enum air_k18_kind k;
   uint64_t v;
   unsigned lanes;
   uint64_t lane[16];
   LLVMValueRef local;
};

struct air_k18 {
   struct hash_table *foldable;  /* "@name" -> const struct air_tx_val * (static_init_foldable_global_values) */
   struct hash_table *sub;       /* a folded instruction -> struct air_k18_val * (its substitution) */
   struct set *dead;             /* blocks prune_constant_cfg_edges drops */
   struct hash_table *to;        /* a terminator made a branch to one block -> that LLVMBasicBlockRef */
   struct set *literal;          /* a terminator left conditional on a literal the fold made (not pruned) */
   struct set *gone;             /* functions prune_unreachable_function_bodies drops */
   struct set *zero;             /* the entry's parameters of disabled value arguments (ParamBinding::ZeroValue) */
   struct hash_table *pre;       /* a load fold_static_init_struct_fields folds -> its literal (struct air_k18_val) */
   LLVMValueRef entry;           /* the request's entry */
   unsigned nsub, ndead, ngone;
};

/* meta/globals.rs symbol_byte */
static bool
air_k18_sym(char c)
{
   return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '$';
}

/* meta/globals.rs references_symbol: sym in text, neither side a symbol byte */
static bool
air_k18_refs(struct air_tx_s text, const char *sym)
{
   const size_t n = strlen(sym);
   for (size_t i = 0; n && i + n <= text.n; i++) {
      if (memcmp(text.p + i, sym, n))
         continue;
      if ((i == 0 || !air_k18_sym(text.p[i - 1])) && (i + n == text.n || !air_k18_sym(text.p[i + n])))
         return true;
   }
   return false;
}

static void
air_k18_set_del(struct set *s, const char *key)
{
   struct set_entry *e = _mesa_set_search(s, key);
   if (e)
      _mesa_set_remove(s, e);
}

/* meta/globals.rs static_init_foldable_global_values over the specialized text, into k->foldable; false where the
 * specialization fails or a name is one this does not match as the translator's module names it (not plain) */
static bool
air_k18_foldable(struct air_tx *x, struct air_k18 *k)
{
   void *mem = x->mem;
   struct set *derived = _mesa_set_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   struct set *initializer = _mesa_set_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   struct air_tx_s rest = x->text, line, sl, name, rhs;
   char *owned;
   /* the air.fc_initializer globals, by the name before " = " */
   while (air_tx_next_line(&rest, &line)) {
      if (!air_tx_special_line(x, line, &sl, &owned))
         return false;
      struct air_tx_s c = air_tx_code(sl);
      if (air_tx_starts(c, "@") && air_tx_find(c, "air.fc_initializer") >= 0 && air_tx_split_once(c, " = ", &name, &rhs)) {
         _mesa_set_add(derived, air_tx_dup(x, name));
         _mesa_set_add(initializer, air_tx_dup(x, name));
      }
      if (owned)
         ralloc_free(owned);
   }
   /* the constructors: a global stored from a derived value is derived, from another value not */
   struct set *locals = _mesa_set_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   bool in_ctor = false;
   rest = x->text;
   while (air_tx_next_line(&rest, &line)) {
      if (!air_tx_special_line(x, line, &sl, &owned))
         return false;
      struct air_tx_s c = air_tx_code(sl), r = c;
      if (air_tx_starts(c, "define ")) {
         in_ctor = air_tx_static_init_define(c);
         _mesa_set_clear(locals, NULL);
      } else if (air_tx_eq(c, "}")) {
         in_ctor = false;
      } else if (!in_ctor) {
         /* nothing */
      } else if (air_tx_strip(&r, "store ")) {
         struct air_tx_s value, ptr, target;
         if (!air_tx_split_once(r, ",", &value, &ptr))
            value = r, ptr.n = 0;
         if (ptr.n || air_tx_find_c(r, ',') >= 0) {
            if (air_tx_global_name(ptr, &target)) {
               char *v = air_tx_dup(x, air_tx_value_token(value)), *g = air_tx_dup(x, target);
               if (_mesa_set_search(locals, v) || _mesa_set_search(derived, v))
                  _mesa_set_add(derived, g);
               else
                  air_k18_set_del(derived, g);
            }
         }
      } else if (air_tx_split_once(c, " = ", &name, &rhs)) {
         const bool literal_predicate = air_tx_starts(rhs, "icmp ") && air_tx_find_c(rhs, '%') < 0 &&
                                        air_tx_find_c(rhs, '@') < 0;
         bool refs = literal_predicate;
         set_foreach(derived, e)
            refs = refs || air_k18_refs(rhs, e->key);
         set_foreach(locals, e)
            refs = refs || air_k18_refs(rhs, e->key);
         if (air_tx_starts(name, "%") && refs)
            _mesa_set_add(locals, air_tx_dup(x, name));
      }
      if (owned)
         ralloc_free(owned);
   }
   /* static_init_global_values' values (unknown stores left out) of the derived globals */
   k->foldable = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   hash_table_foreach(x->globals, he) {
      if (!_mesa_set_search(x->unknown, he->key) && _mesa_set_search(derived, he->key))
         _mesa_hash_table_insert(k->foldable, he->key, he->data);
   }
   /* a name with a byte that is not a symbol byte is matched by references_symbol below; the view names globals by
    * their plain name only: not ported */
   hash_table_foreach(k->foldable, he) {
      const char *n = he->key;
      for (size_t i = 1; n[i]; i++)
         if (!air_k18_sym(n[i]))
            return false;
   }
   /* the shader's own functions: a global named other than as a load's address is not folded */
   bool in_fn = false, in_init = false;
   rest = x->text;
   while (air_tx_next_line(&rest, &line)) {
      if (!air_tx_special_line(x, line, &sl, &owned))
         return false;
      struct air_tx_s c = air_tx_code(sl), before, load, loaded = { NULL, 0 };
      if (air_tx_starts(c, "define ")) {
         in_fn = true;
         in_init = air_tx_static_init_define(c);
      } else if (air_tx_eq(c, "}")) {
         in_fn = in_init = false;
      } else if (in_fn && !in_init && c.n && air_tx_find_c(c, '@') >= 0) {
         if (air_tx_split_once(c, " = load ", &before, &load) && !air_tx_global_name(load, &loaded))
            loaded.n = 0;
         for (size_t i = 0; i < c.n; i++) {
            if (c.p[i] != '@' || (i && air_k18_sym(c.p[i - 1])))
               continue;
            size_t e = i + 1;
            while (e < c.n && air_k18_sym(c.p[e]))
               e++;
            const struct air_tx_s g = air_tx_mk(c.p + i, e - i);
            if (loaded.n && loaded.n == g.n && !memcmp(loaded.p, g.p, g.n))
               continue;
            char *gz = air_tx_dup(x, g);
            struct hash_entry *fe = _mesa_hash_table_search(k->foldable, gz);
            if (fe)
               _mesa_hash_table_remove(k->foldable, fe);
            ralloc_free(gz);
         }
      }
      if (owned)
         ralloc_free(owned);
   }
   set_foreach(initializer, e) {
      struct hash_entry *fe = _mesa_hash_table_search(k->foldable, e->key);
      if (fe)
         _mesa_hash_table_remove(k->foldable, fe);
   }
   return true;
}

/* ---- Round 18: fold_static_init_struct_fields (meta/globals.rs), line for line -----------------------------------
 *
 * Fields of an internal constant-address-space structure the one static initializer fills from function constants
 * (CoreAnimation's FragmentShaderConfig), read through `select (has_config == 0), @config, %config_buffer`: the
 * translator runs the static initializer (run_static_init, following its branches and phis) on the specialized
 * constants and folds a load of a field whose address resolves to a stored field of the same type: the load becomes
 * `%n = or ty 0, literal` and every use in its function the literal. The structure is folded only where every other
 * use of it (or of a pointer selected or indexed from it) is a load, an index or a select. Here: the loads folded, by
 * function and name (air_k18_sfold), which the view then reads as the text's literals (air_k18_struct_view). */

struct air_sf_store {
   uint64_t offset, size;
   char *ty;
   const struct air_tx_val *value;   /* NULL: not known */
};

struct air_sf_body {
   bool init;
   unsigned lo, hi;
   char *fn;
};

struct air_sf_at {
   char *g;
   uint64_t off;
};

struct air_sf {
   struct air_tx *x;
   void *mem;
   unsigned nstructs;
   char *structs[16];
   struct hash_table *named;          /* "%name" of a type -> its body (char *) */
   struct hash_table *fields;         /* struct name -> struct util_dynarray of struct air_sf_store */
};

static bool
air_sf_is_struct(const struct air_sf *f, struct air_tx_s s)
{
   for (unsigned i = 0; i < f->nstructs; i++)
      if (air_tx_eq(s, f->structs[i]))
         return true;
   return false;
}

/* references_symbol of any candidate */
static bool
air_sf_refs_struct(const struct air_sf *f, struct air_tx_s s)
{
   for (unsigned i = 0; i < f->nstructs; i++)
      if (air_k18_refs(s, f->structs[i]))
         return true;
   return false;
}

/* split_top_level: at commas outside {[<( and quotes, each piece trimmed, an empty last one dropped */
static unsigned
air_sf_split_top(struct air_tx_s list, struct air_tx_s *out, unsigned max)
{
   int depth = 0;
   bool quoted = false;
   size_t start = 0;
   unsigned n = 0;
   for (size_t i = 0; i < list.n; i++) {
      const char c = list.p[i];
      if (c == '"')
         quoted = !quoted;
      else if (!quoted && (c == '{' || c == '[' || c == '<' || c == '('))
         depth++;
      else if (!quoted && (c == '}' || c == ']' || c == '>' || c == ')'))
         depth--;
      else if (!quoted && c == ',' && depth == 0) {
         if (n < max)
            out[n] = air_tx_trim(air_tx_mk(list.p + start, i - start));
         n++;
         start = i + 1;
      }
   }
   struct air_tx_s last = air_tx_trim(air_tx_mk(list.p + start, list.n - start));
   if (last.n) {
      if (n < max)
         out[n] = last;
      n++;
   }
   return n;
}

static bool
air_sf_u64(struct air_tx_s s, uint64_t *v)
{
   return air_tx_parse_u64(air_tx_trim(s), v);
}

/* vector_align */
static uint64_t
air_sf_vector_align(uint64_t bits)
{
   switch (bits) {
   case 16: return 2;
   case 24: case 32: return 4;
   case 48: case 64: return 8;
   case 96: case 128: return 16;
   case 192: case 256: return 32;
   case 512: return 64;
   case 1024: return 128;
   default: return 0;
   }
}

/* Layouts::size_align: (size, align) in bytes, false where the layout is not known */
static bool
air_sf_size_align(const struct air_sf *f, struct air_tx_s ty, unsigned depth, uint64_t *size, uint64_t *align)
{
   ty = air_tx_trim(ty);
   if (depth > 32)
      return false;
   char *key = ralloc_strndup(f->mem, ty.p, ty.n);
   struct hash_entry *e = _mesa_hash_table_search(f->named, key);
   ralloc_free(key);
   if (e)
      return air_sf_size_align(f, air_tx_mk(e->data, strlen(e->data)), depth + 1, size, align);
   if (air_tx_eq(ty, "half")) { *size = *align = 2; return true; }
   if (air_tx_eq(ty, "float")) { *size = *align = 4; return true; }
   if (air_tx_eq(ty, "double")) { *size = *align = 8; return true; }
   if (air_tx_eq(ty, "ptr")) { *size = *align = 8; return true; }
   if (air_tx_starts(ty, "ptr addrspace(")) { *size = *align = 8; return true; }
   struct air_tx_s r = ty;
   uint64_t bits;
   if (air_tx_strip(&r, "i") && air_sf_u64(r, &bits)) {
      switch (bits) {
      case 1: case 8: *size = *align = 1; return true;
      case 16: *size = *align = 2; return true;
      case 32: *size = *align = 4; return true;
      case 64: *size = *align = 8; return true;
      default: return false;
      }
   }
   struct air_tx_s fl[256];
   if (air_tx_starts(ty, "<{") && ty.n >= 4 && ty.p[ty.n - 2] == '}' && ty.p[ty.n - 1] == '>') {
      const unsigned nf = air_sf_split_top(air_tx_mk(ty.p + 2, ty.n - 4), fl, ARRAY_SIZE(fl));
      if (nf > ARRAY_SIZE(fl))
         return false;
      uint64_t s = 0;
      for (unsigned i = 0; i < nf; i++) {
         uint64_t fs, fa;
         if (!air_sf_size_align(f, fl[i], depth + 1, &fs, &fa))
            return false;
         s += fs;
      }
      *size = s, *align = 1;
      return true;
   }
   if (air_tx_starts(ty, "<") && ty.p[ty.n - 1] == '>') {
      struct air_tx_s inner = air_tx_mk(ty.p + 1, ty.n - 2), lanes, element;
      uint64_t nl, es, ea;
      if (!air_tx_split_once(inner, " x ", &lanes, &element) || !air_sf_u64(lanes, &nl) ||
          !air_sf_size_align(f, element, depth + 1, &es, &ea) || air_tx_eq(air_tx_trim(element), "i1"))
         return false;
      const uint64_t b = nl * es * 8, a = air_sf_vector_align(b);
      if (!a)
         return false;
      *size = b / 8 + (a - (b / 8) % a) % a, *align = a;
      return true;
   }
   if (air_tx_starts(ty, "[") && ty.p[ty.n - 1] == ']') {
      struct air_tx_s inner = air_tx_mk(ty.p + 1, ty.n - 2), count, element;
      uint64_t c, es, ea;
      if (!air_tx_split_once(inner, " x ", &count, &element) || !air_sf_u64(count, &c) ||
          !air_sf_size_align(f, element, depth + 1, &es, &ea) || (es && c > UINT64_MAX / es))
         return false;
      *size = c * es, *align = ea;
      return true;
   }
   if (air_tx_starts(ty, "{") && ty.p[ty.n - 1] == '}') {
      const unsigned nf = air_sf_split_top(air_tx_mk(ty.p + 1, ty.n - 2), fl, ARRAY_SIZE(fl));
      if (nf > ARRAY_SIZE(fl))
         return false;
      uint64_t s = 0, a = 1;
      for (unsigned i = 0; i < nf; i++) {
         uint64_t fs, fa;
         if (!air_sf_size_align(f, fl[i], depth + 1, &fs, &fa))
            return false;
         s = (s + fa - 1) / fa * fa + fs;
         a = MAX2(a, fa);
      }
      *size = (s + a - 1) / a * a, *align = a;
      return true;
   }
   return false;
}

/* Layouts::gep_offset: the byte offset of a constant-index getelementptr over src_ty */
static bool
air_sf_gep_offset(const struct air_sf *f, struct air_tx_s src_ty, const int64_t *path, unsigned np, uint64_t *out)
{
   if (!np || path[0] != 0)
      return false;
   uint64_t offset = 0;
   struct air_tx_s ty = air_tx_trim(src_ty);
   for (unsigned k = 1; k < np; k++) {
      if (path[k] < 0)
         return false;
      const uint64_t index = (uint64_t)path[k];
      char *key = ralloc_strndup(f->mem, ty.p, ty.n);
      struct hash_entry *e = _mesa_hash_table_search(f->named, key);
      ralloc_free(key);
      struct air_tx_s body = air_tx_trim(e ? air_tx_mk(e->data, strlen(e->data)) : ty), inner;
      bool packed = false, is_struct = false;
      if (air_tx_starts(body, "<{") && body.n >= 4 && body.p[body.n - 2] == '}' && body.p[body.n - 1] == '>')
         packed = is_struct = true, inner = air_tx_mk(body.p + 2, body.n - 4);
      else if (air_tx_starts(body, "{") && body.p[body.n - 1] == '}')
         is_struct = true, inner = air_tx_mk(body.p + 1, body.n - 2);
      if (is_struct) {
         struct air_tx_s fl[256];
         const unsigned nf = air_sf_split_top(inner, fl, ARRAY_SIZE(fl));
         if (nf > ARRAY_SIZE(fl))
            return false;
         uint64_t cursor = 0;
         bool found = false;
         for (unsigned j = 0; j < nf; j++) {
            uint64_t fs, fa;
            if (!air_sf_size_align(f, fl[j], 0, &fs, &fa))
               return false;
            if (!packed)
               cursor = (cursor + fa - 1) / fa * fa;
            if (j == index) {
               offset += cursor;
               ty = fl[j];
               found = true;
               break;
            }
            cursor += fs;
            if (j + 1 == nf)
               return false;
         }
         (void)found;   /* a structure of no fields leaves offset and type as they are */
      } else if (air_tx_starts(body, "[") && body.p[body.n - 1] == ']') {
         struct air_tx_s count, element;
         uint64_t c, es, ea;
         if (!air_tx_split_once(air_tx_mk(body.p + 1, body.n - 2), " x ", &count, &element) || !air_sf_u64(count, &c) ||
             index >= c || !air_sf_size_align(f, element, 0, &es, &ea))
            return false;
         offset += index * es;
         ty = air_tx_trim(element);
      } else {
         return false;
      }
   }
   *out = offset;
   return true;
}

/* gep_parts: (base, source type, constant indices) of `getelementptr [inbounds] [(]TY, ptr addrspace(2) BASE, ...` */
static bool
air_sf_gep_parts(struct air_tx_s text, struct air_tx_s *base, struct air_tx_s *src_ty, int64_t *path, unsigned *np,
                 unsigned max)
{
   struct air_tx_s body = air_tx_trim(text);
   if (!air_tx_strip(&body, "getelementptr"))
      return false;
   body = air_tx_trim_start(body);
   air_tx_strip(&body, "inbounds");
   body = air_tx_trim_start(body);
   air_tx_strip(&body, "(");
   const ptrdiff_t at = air_tx_find(body, ", ptr addrspace(2) ");
   if (at < 0)
      return false;
   *src_ty = air_tx_trim(air_tx_mk(body.p, (size_t)at));
   struct air_tx_s rest = air_tx_mk(body.p + at + 19, body.n - (size_t)at - 19);
   size_t be = 0;
   while (be < rest.n && rest.p[be] != ',' && rest.p[be] != ')' && !air_tx_ws(rest.p[be]))
      be++;
   *base = air_tx_mk(rest.p, be);
   struct air_tx_s tail = air_tx_trim_start(air_tx_mk(rest.p + be, rest.n - be));
   if (tail.n && tail.p[tail.n - 1] == ')')
      tail.n--;
   *np = 0;
   for (unsigned k = 0;; k++) {
      struct air_tx_s part;
      if (!air_tx_piece(tail, ',', k, &part))
         break;
      part = air_tx_trim(part);
      if (!part.n)
         continue;
      struct air_tx_s ty, value;
      int64_t v;
      if (!air_tx_split_once(part, " ", &ty, &value) || !air_tx_starts(ty, "i") ||
          !air_tx_parse_i64(air_tx_trim(value), &v) || *np == max)
         return false;
      path[(*np)++] = v;
   }
   return true;
}

/* struct_address: (structure, byte offset) of an address: the structure itself, or a constant GEP over it */
static bool
air_sf_struct_address(const struct air_sf *f, struct air_tx_s addr, char **global, uint64_t *offset)
{
   addr = air_tx_trim(addr);
   if (air_sf_is_struct(f, addr)) {
      *global = ralloc_strndup(f->mem, addr.p, addr.n);
      *offset = 0;
      return true;
   }
   struct air_tx_s base, src;
   int64_t path[64];
   unsigned np;
   if (!air_sf_gep_parts(addr, &base, &src, path, &np, ARRAY_SIZE(path)) || !air_sf_is_struct(f, base) ||
       !air_sf_gep_offset(f, src, path, np, offset))
      return false;
   *global = ralloc_strndup(f->mem, base.p, base.n);
   return true;
}

/* access_size: the bytes an access of ty reads or writes (a vector's lanes, not its padded allocation) */
static bool
air_sf_access_size(const struct air_sf *f, struct air_tx_s ty, uint64_t *size)
{
   ty = air_tx_trim(ty);
   uint64_t a;
   if (air_tx_starts(ty, "<") && ty.p[ty.n - 1] == '>' && !air_tx_starts(ty, "<{")) {
      struct air_tx_s lanes, element;
      uint64_t nl, es;
      if (!air_tx_split_once(air_tx_mk(ty.p + 1, ty.n - 2), " x ", &lanes, &element) || !air_sf_u64(lanes, &nl) ||
          !air_sf_size_align(f, element, 0, &es, &a))
         return false;
      *size = nl * es;
      return true;
   }
   return air_sf_size_align(f, ty, 0, size, &a);
}

/* zero_value */
static const struct air_tx_val *
air_sf_zero(struct air_tx *x, struct air_tx_s ty)
{
   ty = air_tx_trim(ty);
   uint32_t w;
   uint64_t m;
   if (air_tx_starts(ty, "<") && ty.p[ty.n - 1] == '>') {
      struct air_tx_s lanes, element;
      uint64_t nl;
      if (!air_tx_split_once(air_tx_mk(ty.p + 1, ty.n - 2), " x ", &lanes, &element) ||
          !air_tx_width_mask(air_tx_trim(element), &w, &m) || !air_sf_u64(lanes, &nl) || nl > 64)
         return NULL;
      struct air_tx_val *v = air_tx_new(x, AIR_TX_VEC, 0);
      v->lanes = (unsigned)nl;
      v->lane = rzalloc_array(x->mem, uint64_t, MAX2(nl, 1));
      return v;
   }
   return air_tx_width_mask(ty, &w, &m) ? air_tx_new(x, AIR_TX_INT, 0) : NULL;
}

/* field_value: the last store that touched those bytes, if it wrote exactly them with that type; zero if none did */
static const struct air_tx_val *
air_sf_field_value(struct air_sf *f, const char *global, uint64_t offset, uint64_t size, struct air_tx_s ty, bool *known)
{
   struct hash_entry *e = _mesa_hash_table_search(f->fields, global);
   struct util_dynarray *st = e ? e->data : NULL;
   *known = false;
   if (st) {
      for (int i = (int)util_dynarray_num_elements(st, struct air_sf_store) - 1; i >= 0; i--) {
         const struct air_sf_store *s = util_dynarray_element(st, struct air_sf_store, i);
         if (!(s->offset < offset + size && offset < s->offset + s->size))
            continue;
         if (s->offset == offset && s->size == size && air_tx_eq(ty, s->ty)) {
            *known = s->value != NULL;
            return s->value;
         }
         return NULL;
      }
   }
   const struct air_tx_val *z = air_sf_zero(f->x, ty);
   *known = z != NULL;
   return z;
}

/* split_store: `store TY V, ptr addrspace(2) ADDR` -> (TY, V, ADDR) */
static bool
air_sf_split_store(struct air_tx_s rest, struct air_tx_s *ty, struct air_tx_s *value, struct air_tx_s *addr)
{
   const ptrdiff_t at = air_tx_find(rest, ", ptr addrspace(2) ");
   if (at < 0)
      return false;
   struct air_tx_s v = air_tx_trim(air_tx_mk(rest.p, (size_t)at)), a = air_tx_mk(rest.p + at + 19, rest.n - (size_t)at - 19), a0, a1;
   if (air_tx_split_once(a, ", align", &a0, &a1))
      a = a0;
   *addr = air_tx_trim(a);
   ptrdiff_t space;
   if (air_tx_starts(v, "<")) {
      space = air_tx_find_c(v, '>');
      if (space < 0)
         return false;
      space++;
   } else {
      space = air_tx_find_c(v, ' ');
      if (space < 0)
         return false;
   }
   *ty = air_tx_trim(air_tx_mk(v.p, (size_t)space));
   *value = air_tx_trim(air_tx_mk(v.p + space, v.n - (size_t)space));
   return true;
}

/* a token evaluated with env and memory standing in for the evaluator's maps */
static const struct air_tx_val *
air_sf_eval_token(struct air_tx *x, struct hash_table *env, struct hash_table *mem, struct air_tx_s tok)
{
   struct hash_table *se = x->env, *sg = x->globals;
   x->env = env, x->globals = mem;
   const struct air_tx_val *v = air_tx_token(x, tok);
   x->env = se, x->globals = sg;
   return v;
}

static const struct air_tx_val *
air_sf_eval_rhs(struct air_tx *x, struct hash_table *env, struct hash_table *mem, struct air_tx_s rhs)
{
   struct hash_table *se = x->env, *sg = x->globals;
   x->env = env, x->globals = mem;
   const struct air_tx_val *v = air_tx_rhs(x, rhs);
   x->env = se, x->globals = sg;
   return v;
}

/* eval_bool_operand */
static int
air_sf_eval_bool(struct air_tx *x, struct hash_table *env, struct hash_table *mem, struct air_tx_s s)
{
   const struct air_tx_val *v = air_sf_eval_token(x, env, mem, air_tx_value_token(s));
   if (!v || v->k == AIR_TX_VEC)
      return -1;
   return v->v != 0;
}

static void
air_sf_put(struct hash_table *h, void *mem, struct air_tx_s name, const struct air_tx_val *v)
{
   char *z = ralloc_strndup(mem, name.p, name.n);
   if (v) {
      _mesa_hash_table_insert(h, z, (void *)v);
   } else {
      struct hash_entry *e = _mesa_hash_table_search(h, z);
      if (e)
         _mesa_hash_table_remove(h, e);
   }
}

#define AIR_SF_STEPS 200000
#define AIR_SF_MAX_LINES (1u << 20)

/* run_static_init over the initializer's lines [lo, hi) of `lines`: true and f->fields filled, false where it cannot
 * be run exactly */
static bool
air_sf_run(struct air_sf *f, struct air_tx_s *lines, unsigned lo, unsigned hi, struct hash_table *globals)
{
   struct air_tx *x = f->x;
   void *mem = f->mem;
   /* blocks: label -> instruction lines (a multi-line switch joined into one) */
   struct hash_table *blocks = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   char *first = NULL, *current = ralloc_strdup(mem, "%0");
   char *pending = NULL;
   for (unsigned li = lo; li < hi; li++) {
      struct air_tx_s line = air_tx_code(lines[li]);
      if (!line.n)
         continue;
      if (pending) {
         ralloc_asprintf_append(&pending, " %.*s", (int)line.n, line.p);
         if (air_tx_eq(line, "]")) {
            struct hash_entry *e = _mesa_hash_table_search(blocks, current);
            util_dynarray_append((struct util_dynarray *)e->data, pending);
            pending = NULL;
         }
         continue;
      }
      if (line.p[line.n - 1] == ':') {
         struct air_tx_s label = air_tx_mk(line.p, line.n - 1);
         while (label.n && label.p[0] == '"')
            label.p++, label.n--;
         while (label.n && label.p[label.n - 1] == '"')
            label.n--;
         current = ralloc_asprintf(mem, "%%%.*s", (int)label.n, label.p);
         continue;
      }
      struct hash_entry *e = _mesa_hash_table_search(blocks, current);
      if (!e) {
         struct util_dynarray *d = rzalloc(mem, struct util_dynarray);
         util_dynarray_init(d, mem);
         e = _mesa_hash_table_insert(blocks, current, d);
         if (!first)
            first = current;
      }
      char *l = ralloc_strndup(mem, line.p, line.n);
      if (air_tx_starts(line, "switch ") && line.p[line.n - 1] == '[') {
         pending = l;
         continue;
      }
      util_dynarray_append((struct util_dynarray *)e->data, l);
   }
   if (!first)
      return false;
   struct hash_table *env = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   struct hash_table *memory = _mesa_hash_table_clone(globals, mem);
   const char *block = first, *prev = "";
   unsigned steps = 0;
   for (;;) {
      struct hash_entry *be = _mesa_hash_table_search(blocks, block);
      if (!be)
         return false;
      const char *next = NULL;
      util_dynarray_foreach((struct util_dynarray *)be->data, char *, ip) {
         struct air_tx_s inst = air_tx_mk(*ip, strlen(*ip)), rest = inst, name, rhs;
         if (++steps > AIR_SF_STEPS)
            return false;
         if (air_tx_eq(inst, "ret void"))
            return true;
         if (air_tx_strip(&rest, "br ")) {
            struct air_tx_s r2 = rest, p0, p1, p2, tgt;
            if (air_tx_strip(&r2, "label ")) {
               next = ralloc_strndup(mem, air_tx_trim(r2).p, air_tx_trim(r2).n);
            } else {
               if (!air_tx_piece(rest, ',', 0, &p0))
                  return false;
               const int c = air_sf_eval_bool(x, env, memory, p0);
               if (c < 0 || !air_tx_piece(rest, ',', c ? 1 : 2, c ? &p1 : &p2))
                  return false;
               tgt = air_tx_trim(c ? p1 : p2);
               if (!air_tx_strip(&tgt, "label "))
                  return false;
               tgt = air_tx_trim(tgt);
               next = ralloc_strndup(mem, tgt.p, tgt.n);
            }
            break;
         }
         rest = inst;
         if (air_tx_strip(&rest, "switch ")) {
            struct air_tx_s head, cases, h0, h1;
            if (!air_tx_split_once(rest, "[", &head, &cases) || !air_tx_piece(head, ',', 0, &h0) ||
                !air_tx_piece(head, ',', 1, &h1))
               return false;
            uint64_t sel;
            const struct air_tx_val *sv = air_sf_eval_token(x, env, memory, air_tx_value_token(h0));
            if (!sv || sv->k == AIR_TX_VEC)
               return false;
            sel = sv->v;
            h1 = air_tx_trim(h1);
            if (!air_tx_strip(&h1, "label "))
               return false;
            h1 = air_tx_trim(h1);
            const char *chosen = ralloc_strndup(mem, h1.p, h1.n);
            cases = air_tx_trim(cases);
            while (cases.n && cases.p[cases.n - 1] == ']')
               cases.n--;
            struct air_tx_s tok[1024];
            unsigned nt = 0;
            for (struct air_tx_s r = cases;;) {
               r = air_tx_trim_start(r);
               if (!r.n)
                  break;
               size_t i = 0;
               while (i < r.n && !air_tx_ws(r.p[i]))
                  i++;
               if (nt == ARRAY_SIZE(tok))
                  return false;
               tok[nt++] = air_tx_mk(r.p, i);
               r = air_tx_mk(r.p + i, r.n - i);
            }
            if (nt % 4)
               return false;
            for (unsigned c = 0; c < nt; c += 4) {
               uint64_t v, mask;
               uint32_t w;
               if (!air_tx_parse_int(air_tx_trim_end_commas(tok[c + 1]), &v) || !air_tx_width_mask(tok[c], &w, &mask) ||
                   !air_tx_eq(tok[c + 2], "label"))
                  return false;
               if ((v & mask) == (sel & mask)) {
                  chosen = ralloc_strndup(mem, tok[c + 3].p, tok[c + 3].n);
                  break;
               }
            }
            next = chosen;
            break;
         }
         rest = inst;
         if (air_tx_strip(&rest, "store ")) {
            struct air_tx_s ty, value, addr;
            if (!air_sf_split_store(rest, &ty, &value, &addr))
               return false;
            const struct air_tx_val *ev = air_sf_eval_token(x, env, memory, value);
            char *g;
            uint64_t off, size;
            if (air_sf_struct_address(f, addr, &g, &off)) {
               if (!air_sf_access_size(f, ty, &size))
                  return false;
               struct hash_entry *fe = _mesa_hash_table_search(f->fields, g);
               if (!fe) {
                  struct util_dynarray *d = rzalloc(mem, struct util_dynarray);
                  util_dynarray_init(d, mem);
                  fe = _mesa_hash_table_insert(f->fields, g, d);
               }
               struct air_sf_store s = { off, size, ralloc_strndup(mem, ty.p, ty.n), ev };
               util_dynarray_append((struct util_dynarray *)fe->data, s);
               continue;
            }
            if (air_sf_refs_struct(f, addr))
               return false;   /* an address into a structure this cannot place */
            if (air_tx_starts(addr, "@") && air_tx_find_c(addr, ' ') < 0) {
               air_sf_put(memory, mem, addr, ev);
               continue;
            }
            return false;   /* a store through a computed pointer */
         }
         if (air_tx_starts(inst, "call ") || air_tx_find(inst, " = call ") >= 0) {
            if (air_tx_split_once(inst, " = ", &name, &rhs)) {
               const struct air_tx_val *v = air_sf_eval_rhs(x, env, memory, air_tx_trim(rhs));
               if (v) {
                  air_sf_put(env, mem, air_tx_trim(name), v);
                  continue;
               }
            }
            if (air_tx_find(inst, "ptr") >= 0)
               return false;
            continue;
         }
         if (!air_tx_split_once(inst, " = ", &name, &rhs))
            return false;
         name = air_tx_trim(name), rhs = air_tx_trim(rhs);
         struct air_tx_s r = rhs;
         if (air_tx_strip(&r, "phi ")) {
            struct air_tx_s chosen = { NULL, 0 };
            bool have = false;
            for (unsigned k = 1;; k++) {
               struct air_tx_s arm, a0, value, label;
               if (!air_tx_piece(r, '[', k, &arm))
                  break;
               if (!air_tx_piece(arm, ']', 0, &a0))
                  return false;
               const ptrdiff_t comma = air_tx_rfind_c(a0, ',');
               if (comma < 0)
                  return false;
               value = air_tx_mk(a0.p, (size_t)comma);
               label = air_tx_trim(air_tx_mk(a0.p + comma + 1, a0.n - (size_t)comma - 1));
               if (air_tx_eq(label, prev))
                  chosen = air_tx_trim(value), have = true;
            }
            air_sf_put(env, mem, name, have ? air_sf_eval_token(x, env, memory, chosen) : NULL);
            continue;
         }
         r = rhs;
         if (air_tx_strip(&r, "load ")) {
            const ptrdiff_t at = air_tx_find(r, ", ptr addrspace(2) ");
            if (at >= 0) {
               struct air_tx_s ty = air_tx_trim(air_tx_mk(r.p, (size_t)at)), addr = air_tx_mk(r.p + at + 19, r.n - (size_t)at - 19), a0, a1;
               if (air_tx_split_once(addr, ", align", &a0, &a1))
                  addr = a0;
               addr = air_tx_trim(addr);
               char *g;
               uint64_t off, size;
               if (air_sf_struct_address(f, addr, &g, &off)) {
                  if (!air_sf_access_size(f, ty, &size))
                     return false;
                  bool known;
                  const struct air_tx_val *v = air_sf_field_value(f, g, off, size, ty, &known);
                  air_sf_put(env, mem, name, known ? v : NULL);
                  continue;
               }
               if (air_sf_refs_struct(f, addr))
                  return false;
            }
         }
         air_sf_put(env, mem, name, air_sf_eval_rhs(x, env, memory, rhs));
      }
      if (!next)
         return false;
      prev = block;
      block = next;
   }
}

/* literal_for: the literal of a folded field's value, false where it has none (written into *lit) */
static bool
air_sf_literal(struct air_tx_s ty, const struct air_tx_val *v, struct air_k18_val *lit)
{
   ty = air_tx_trim(ty);
   uint32_t w;
   uint64_t mask;
   if (air_tx_starts(ty, "<") && ty.p[ty.n - 1] == '>') {
      struct air_tx_s lanes, element;
      uint64_t nl;
      if (!air_tx_split_once(air_tx_mk(ty.p + 1, ty.n - 2), " x ", &lanes, &element) || !air_sf_u64(lanes, &nl) ||
          !air_tx_width_mask(air_tx_trim(element), &w, &mask) || v->k != AIR_TX_VEC || v->lanes != nl ||
          nl > ARRAY_SIZE(lit->lane))
         return false;
      lit->k = K18_VEC;
      lit->lanes = (unsigned)nl;
      for (unsigned l = 0; l < nl; l++)
         lit->lane[l] = v->lane[l] & mask;   /* `<i32 v, ...>`: SignedInt lanes of the unsigned decimals */
      return true;
   }
   if (!air_tx_width_mask(ty, &w, &mask) || v->k == AIR_TX_VEC)
      return false;
   if (w == 1) {
      lit->k = K18_BOOL;
      lit->v = v->v & 1;
   } else {
      lit->k = K18_SINT;   /* "%u" of the masked value, which the TIR reads with parse_i64 first */
      lit->v = v->v & mask;
   }
   return true;
}

/* fold_static_init_struct_fields over the specialized text: *any the folded loads (function name -> value name ->
 * struct air_k18_val, in f_out); true where the translator's fold is followed (also when it folds nothing), false
 * where this cannot say */
static bool
air_k18_sfold(struct air_tx *x, struct hash_table **folds_out)
{
   void *mem = x->mem;
   *folds_out = NULL;
   struct air_sf f = { x, mem };
   /* candidate_structs */
   struct air_tx_s rest = x->text, line;
   while (air_tx_next_line(&rest, &line)) {
      struct air_tx_s l = air_tx_trim(line), name, r, g1, g2;
      if (!air_tx_starts(l, "@") || !air_tx_split_once(l, " = ", &name, &r))
         continue;
      if (!air_tx_starts(r, "internal ") || air_tx_find(r, " addrspace(2) global ") < 0 ||
          air_tx_find(r, " zeroinitializer") < 0 || air_tx_find(r, "externally_initialized") >= 0)
         continue;
      if (air_tx_split_once(r, " global ", &g1, &g2) && (air_tx_starts(g2, "%") || air_tx_starts(g2, "{"))) {
         if (f.nstructs == ARRAY_SIZE(f.structs))
            return false;
         f.structs[f.nstructs++] = ralloc_strndup(mem, air_tx_trim(name).p, air_tx_trim(name).n);
      }
   }
   if (!f.nstructs)
      return true;   /* nothing to fold: the text as it is */
   /* the specialized lines */
   unsigned nlines = 0, cap = 1024;
   struct air_tx_s *lines = ralloc_array(mem, struct air_tx_s, cap);
   rest = x->text;
   while (air_tx_next_line(&rest, &line)) {
      struct air_tx_s sl;
      char *owned;
      if (!air_tx_special_line(x, line, &sl, &owned))
         return false;
      if (nlines == cap) {
         if (cap >= AIR_SF_MAX_LINES)
            return false;
         cap *= 2;
         lines = reralloc(mem, lines, struct air_tx_s, cap);
      }
      lines[nlines++] = sl;   /* an owned line stays allocated in x->mem */
   }
   /* function_bodies: (static initializer, [start, end)) of every define */
   unsigned nb = 0, binit = 0, bcap = 64;
   struct air_sf_body *bodies = ralloc_array(mem, struct air_sf_body, bcap);
   for (unsigned i = 0; i < nlines;) {
      struct air_tx_s t = air_tx_trim_start(lines[i]);
      if (air_tx_starts(t, "define ")) {
         unsigned end = i + 1;
         while (end < nlines) {
            struct air_tx_s e = lines[end];
            while (e.n && air_tx_ws(e.p[e.n - 1]))
               e.n--;
            if (air_tx_eq(e, "}"))
               break;
            end++;
         }
         if (nb == bcap) {
            bcap *= 2;
            bodies = reralloc(mem, bodies, struct air_sf_body, bcap);
         }
         bodies[nb].init = air_tx_static_init_define(air_tx_trim(t));
         bodies[nb].lo = i + 1;
         bodies[nb].hi = end;
         /* the function's name: the first '@' to its '(' */
         const ptrdiff_t at = air_tx_find_c(t, '@');
         bodies[nb].fn = NULL;
         if (at >= 0) {
            size_t e2 = (size_t)at + 1;
            while (e2 < t.n && t.p[e2] != '(')
               e2++;
            bodies[nb].fn = ralloc_strndup(mem, t.p + at + 1, e2 - (size_t)at - 1);
         }
         binit += bodies[nb].init;
         nb++;
         i = end + 1;
         continue;
      }
      i++;
   }
   if (binit != 1) {
      if (getenv("NVMTL_AIR_NIR_DEBUG"))
         fprintf(stderr, "air-nir: structure fold: %u static initializers, none folded\n", binit);
      return true;   /* None: the text as it is */
   }
   /* parse_static_global_initializers over the specialized lines */
   struct hash_table *globals = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   for (unsigned i = 0; i < nlines; i++) {
      struct air_tx_s c = air_tx_code(lines[i]), name, init;
      if (air_tx_starts(c, "@") && (air_tx_find(c, " global ") >= 0 || air_tx_find(c, " constant ") >= 0) &&
          air_tx_split_once(c, " = ", &name, &init)) {
         struct air_tx_val *v = air_tx_initializer(x, init);
         if (v)
            _mesa_hash_table_insert(globals, air_tx_dup(x, air_tx_trim(name)), v);
      }
   }
   /* Layouts::new */
   f.named = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   for (unsigned i = 0; i < nlines; i++) {
      struct air_tx_s l = air_tx_trim(lines[i]), name, body;
      if (air_tx_starts(l, "%") && air_tx_split_once(l, " = type ", &name, &body))
         _mesa_hash_table_insert(f.named, air_tx_dup(x, air_tx_trim(name)), air_tx_dup(x, air_tx_trim(body)));
   }
   f.fields = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   unsigned initb = 0;
   for (unsigned b = 0; b < nb; b++)
      if (bodies[b].init)
         initb = b;
   if (!air_sf_run(&f, lines, bodies[initb].lo, bodies[initb].hi, globals)) {
      if (getenv("NVMTL_AIR_NIR_DEBUG"))
         fprintf(stderr, "air-nir: structure fold: the static initializer does not run exactly, none folded\n");
      return true;   /* `?`: None, the text as it is */
   }
   if (!_mesa_hash_table_num_entries(f.fields))
      return true;
   /* scalars: static_init_global_values' values of the foldable globals (air_k18_foldable's: the caller's) */
   struct hash_table *scalars = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   {
      struct air_k18 kk = { 0 };
      if (!air_k18_foldable(x, &kk))
         return false;
      hash_table_foreach(kk.foldable, he)
         _mesa_hash_table_insert(scalars, he->key, he->data);
   }
   /* safe: a candidate referenced outside the shader's functions only by its definition or a used-list */
   bool safe[16];
   for (unsigned s = 0; s < f.nstructs; s++)
      safe[s] = true;
   for (unsigned i = 0; i < nlines; i++) {
      struct air_tx_s l = air_tx_trim(lines[i]), defined, r;
      if (!air_tx_starts(l, "@"))
         continue;
      if (!air_tx_split_once(l, " = ", &defined, &r))
         defined = l;
      defined = air_tx_trim(defined);
      if (air_tx_eq(defined, "@llvm.used") || air_tx_eq(defined, "@llvm.compiler.used"))
         continue;
      for (unsigned s = 0; s < f.nstructs; s++)
         if (!air_tx_eq(defined, f.structs[s]) && air_k18_refs(l, f.structs[s]))
            safe[s] = false;
   }
   /* per function: the loads that resolve to a stored field */
   struct pend { unsigned li; char *name, *ty, *global; uint64_t off; unsigned body; };
   struct util_dynarray loads;
   util_dynarray_init(&loads, mem);
   for (unsigned b = 0; b < nb; b++) {
      if (bodies[b].init)
         continue;
      struct hash_table *derived = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
      struct hash_table *owner_of = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
      struct hash_table *env = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
      for (unsigned li = bodies[b].lo; li < bodies[b].hi; li++) {
         struct air_tx_s l = air_tx_code(lines[li]), name, rhs;
         int owners[16];
         unsigned no = 0;
         for (unsigned s = 0; s < f.nstructs; s++)
            if (air_k18_refs(l, f.structs[s]))
               owners[no++] = (int)s;
         hash_table_foreach(owner_of, he) {
            const int o = (int)(intptr_t)he->data - 1;
            bool have = false;
            for (unsigned k = 0; k < no; k++)
               have |= owners[k] == o;
            if (!have && air_k18_refs(l, he->key))
               owners[no++] = o;
         }
         if (!air_tx_split_once(l, " = ", &name, &rhs)) {
            for (unsigned k = 0; k < no; k++)
               safe[owners[k]] = false;
            continue;
         }
         name = air_tx_trim(name), rhs = air_tx_trim(rhs);
         char *nz = air_tx_dup(x, name);
         if (!no) {
            const struct air_tx_val *v = air_sf_eval_rhs(x, env, scalars, rhs);
            if (v)
               _mesa_hash_table_insert(env, nz, (void *)v);
            continue;
         }
         struct air_tx_s r = rhs;
         if (air_tx_strip(&r, "select ")) {
            struct air_tx_s p0, p1, p2, p3;
            const bool three = air_tx_piece(r, ',', 0, &p0) && air_tx_piece(r, ',', 1, &p1) &&
                               air_tx_piece(r, ',', 2, &p2) && !air_tx_piece(r, ',', 3, &p3);
            if (three && no == 1) {
               _mesa_hash_table_insert(owner_of, nz, (void *)(intptr_t)(owners[0] + 1));
               const int c = air_sf_eval_bool(x, env, scalars, p0);
               struct air_sf_at *at = NULL;
               if (c >= 0) {
                  struct air_tx_s tok = air_tx_value_token(c ? p1 : p2);
                  if (air_sf_is_struct(&f, tok)) {
                     at = ralloc_size(mem, sizeof(*at));
                     at->g = air_tx_dup(x, tok), at->off = 0;
                  } else {
                     char *tz = air_tx_dup(x, tok);
                     struct hash_entry *de = _mesa_hash_table_search(derived, tz);
                     at = de ? de->data : NULL;
                  }
               }
               _mesa_hash_table_insert(derived, nz, at);
               continue;
            }
         } else if (air_tx_starts(rhs, "getelementptr") && no == 1) {
            struct air_tx_s base, src;
            int64_t path[64];
            unsigned np;
            if (air_sf_gep_parts(rhs, &base, &src, path, &np, ARRAY_SIZE(path))) {
               struct air_sf_at *bat = NULL, *at = NULL;
               if (air_sf_is_struct(&f, base)) {
                  bat = ralloc_size(mem, sizeof(*bat));
                  bat->g = air_tx_dup(x, base), bat->off = 0;
               } else {
                  struct hash_entry *de = _mesa_hash_table_search(derived, air_tx_dup(x, base));
                  bat = de ? de->data : NULL;
               }
               uint64_t go;
               if (bat && air_sf_gep_offset(&f, src, path, np, &go)) {
                  at = ralloc_size(mem, sizeof(*at));
                  at->g = bat->g, at->off = bat->off + go;
               }
               _mesa_hash_table_insert(owner_of, nz, (void *)(intptr_t)(owners[0] + 1));
               _mesa_hash_table_insert(derived, nz, at);
               continue;
            }
         } else if (air_tx_strip(&r, "load ")) {
            const ptrdiff_t at = air_tx_find(r, ", ptr addrspace(2) ");
            if (at >= 0) {
               struct air_tx_s ty = air_tx_trim(air_tx_mk(r.p, (size_t)at)), addr = air_tx_mk(r.p + at + 19, r.n - (size_t)at - 19), a0, a1;
               if (air_tx_split_once(addr, ", align", &a0, &a1))
                  addr = a0;
               addr = air_tx_trim(addr);
               if (air_tx_find_c(ty, ' ') < 0 || air_tx_starts(ty, "<")) {
                  char *g = NULL;
                  uint64_t off = 0;
                  bool key = air_sf_struct_address(&f, addr, &g, &off);
                  if (!key) {
                     struct hash_entry *de = _mesa_hash_table_search(derived, air_tx_dup(x, addr));
                     const struct air_sf_at *d = de ? de->data : NULL;
                     if (d)
                        key = true, g = d->g, off = d->off;
                  }
                  if (key) {
                     struct pend p = { li, nz, air_tx_dup(x, ty), g, off, b };
                     util_dynarray_append(&loads, p);
                  }
                  continue;
               }
            }
         }
         for (unsigned k = 0; k < no; k++)
            safe[owners[k]] = false;
      }
   }
   /* the folds: function -> (value name -> literal) */
   struct hash_table *folds = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   unsigned nf = 0;
   util_dynarray_foreach(&loads, struct pend, p) {
      int si = -1;
      for (unsigned s = 0; s < f.nstructs; s++)
         if (!strcmp(f.structs[s], p->global))
            si = (int)s;
      if (si < 0 || !safe[si])
         continue;
      uint64_t size;
      struct air_tx_s ty = air_tx_mk(p->ty, strlen(p->ty));
      if (!air_sf_access_size(&f, ty, &size))
         continue;
      bool known;
      const struct air_tx_val *v = air_sf_field_value(&f, p->global, p->off, size, ty, &known);
      struct air_k18_val *lit = rzalloc(mem, struct air_k18_val);
      if (!known || !air_sf_literal(ty, v, lit))
         continue;
      if (!bodies[p->body].fn)
         return false;
      struct hash_entry *fe = _mesa_hash_table_search(folds, bodies[p->body].fn);
      if (!fe)
         fe = _mesa_hash_table_insert(folds, bodies[p->body].fn,
                                      _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal));
      _mesa_hash_table_insert(fe->data, p->name, lit);
      nf++;
   }
   if (getenv("NVMTL_AIR_NIR_DEBUG")) {
      unsigned ns = 0;
      for (unsigned s2 = 0; s2 < f.nstructs; s2++)
         ns += safe[s2];
      fprintf(stderr, "air-nir: structure fold: %u candidates, %u safe, %u fields' structures stored, %u loads found, "
              "%u folded\n", f.nstructs, ns, _mesa_hash_table_num_entries(f.fields),
              (unsigned)util_dynarray_num_elements(&loads, struct pend), nf);
   }
   *folds_out = nf ? folds : NULL;
   return true;
}

/* an operand as the fold reads it (resolved_value: a value of the function through the substitutions made so far) */
static struct air_k18_val
air_k18_operand(struct air_k18 *k, LLVMValueRef v, bool *unsure)
{
   struct air_k18_val r = { K18_OTHER };
   if (!v)
      return r;
   struct hash_entry *pe = k->pre ? _mesa_hash_table_search(k->pre, v) : NULL;
   if (pe)
      return *(const struct air_k18_val *)pe->data;   /* a literal of the text fold_static_init_struct_fields wrote */
   if (L.LLVMIsAInstruction(v) || L.LLVMIsAArgument(v)) {
      r.k = K18_LOCAL;
      r.local = v;
      for (unsigned n = _mesa_hash_table_num_entries(k->sub); n && r.k == K18_LOCAL; n--) {
         struct hash_entry *e = _mesa_hash_table_search(k->sub, r.local);
         if (!e)
            break;
         r = *(const struct air_k18_val *)e->data;
      }
      return r;
   }
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   if (L.LLVMIsAConstantInt(v) && L.LLVMGetTypeKind(ty) == TY_INTEGER) {
      const unsigned w = L.LLVMGetIntTypeWidth(ty);
      if (w == 1) {
         r.k = K18_BOOL;
         r.v = L.LLVMConstIntGetZExtValue(v) & 1;
      } else if (w <= 64) {
         r.k = K18_SINT;
         r.v = (uint64_t)L.LLVMConstIntGetSExtValue(v);
      } else {
         *unsure = true;
      }
   } else if (L.LLVMIsAConstantAggregateZero(v) || L.LLVMIsAConstantPointerNull(v)) {
      r.k = K18_ZERO;
   } else if (L.LLVMIsAUndefValue(v)) {
      r.k = K18_UNDEF;
   } else if (L.LLVMIsAConstantDataVector(v) || L.LLVMIsAConstantVector(v) ||
              ((L.LLVMIsAConstantInt(v) || L.LLVMIsAConstantFP(v)) && L.LLVMGetTypeKind(ty) == TY_VECTOR)) {
      r.k = K18_CVEC;   /* `<...>` or `splat (...)` as LLVM prints it: constant_int reads neither */
   } else if (L.LLVMIsAConstantFP(v)) {
      r.k = K18_FLOAT;
   }
   return r;
}

/* every use of the pointer v is in a block the fold dropped, a load the structure fold folded, or a GEP or cast whose
 * uses are such */
static bool
air_k18_dead_uses(const struct air_k18 *k, LLVMValueRef v, unsigned depth)
{
   if (depth > 16)
      return false;
   for (LLVMUseRef u = L.LLVMGetFirstUse(v); u; u = L.LLVMGetNextUse(u)) {
      LLVMValueRef user = L.LLVMGetUser(u);
      if (!L.LLVMIsAInstruction(user))
         return false;
      if (_mesa_set_search(k->dead, L.LLVMGetInstructionParent(user)))
         continue;
      const int op = L.LLVMGetInstructionOpcode(user);
      if (op == OP_LOAD && k->pre && _mesa_hash_table_search(k->pre, user))
         continue;
      if ((op == OP_GEP || op == OP_BITCAST || op == OP_ADDRSPACECAST) && L.LLVMGetOperand(user, 0) == v &&
          air_k18_dead_uses(k, user, depth + 1))
         continue;
      return false;
   }
   return true;
}

/* the use `op` of `user`, if it was an air.is_function_constant_defined call (t->k18_defs) */
static const struct air_k18_def *
air_k18_defuse(const struct air_tr *t, LLVMValueRef user, unsigned op)
{
   if (!t->k18_defs)
      return NULL;
   util_dynarray_foreach(t->k18_defs, struct air_k18_def, d)
      if (d->user == user && d->op == op)
         return d;
   return NULL;
}

/* the instruction's place among its function's instructions */
static unsigned
air_k18_ord(LLVMValueRef inst)
{
   LLVMValueRef fn = L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(inst));
   unsigned ord = 0;
   for (LLVMBasicBlockRef b = L.LLVMGetFirstBasicBlock(fn); b; b = L.LLVMGetNextBasicBlock(b))
      for (LLVMValueRef ins = L.LLVMGetFirstInstruction(b); ins; ins = L.LLVMGetNextInstruction(ins), ord++)
         if (ins == inst)
            return ord;
   return ord;
}

/* operand `op` of `user` as the fold reads it: an air.is_function_constant_defined use as the translator's text has
 * it (a given constant's `icmp eq i32 0, 0`, substituted with true once the fold has passed it in the text's order; a
 * call otherwise: a value of the function), anything else as air_k18_operand reads it. `late`: read after the pass
 * (the terminators prune_constant_cfg_edges reads, the uses substitute_values_in_blocks rewrote). */
static struct air_k18_val
air_k18_uop(const struct air_tr *t, struct air_k18 *k, LLVMValueRef user, unsigned op, bool late, bool *unsure)
{
   const struct air_k18_def *d = air_k18_defuse(t, user, op);
   if (d) {
      struct air_k18_val r = { K18_OTHER };
      if (d->given && (late || L.LLVMGetInstructionOpcode(user) == OP_PHI || air_k18_ord(user) > d->ord)) {
         r.k = K18_BOOL;
         r.v = 1;
      } else {
         r.k = K18_DEFINED;   /* the call's value (or the icmp's, before the fold reaches it) */
      }
      return r;
   }
   return air_k18_operand(k, L.LLVMGetOperand(user, op), unsure);
}

/* every use of the pointer v is a GEP or a cast whose uses are such, ending in loads the structure fold folded */
static bool
air_k18_dead_ptr(const struct air_k18 *k, LLVMValueRef v, unsigned depth)
{
   if (depth > 16 || !k->pre)
      return false;
   for (LLVMUseRef u = L.LLVMGetFirstUse(v); u; u = L.LLVMGetNextUse(u)) {
      LLVMValueRef user = L.LLVMGetUser(u);
      const int op = L.LLVMIsAInstruction(user) ? L.LLVMGetInstructionOpcode(user) : -1;
      if (op == OP_LOAD && _mesa_hash_table_search(k->pre, user))
         continue;
      if ((op == OP_GEP || op == OP_BITCAST || op == OP_ADDRSPACECAST) && L.LLVMGetOperand(user, 0) == v &&
          air_k18_dead_ptr(k, user, depth + 1))
         continue;
      return false;
   }
   return true;
}

/* static_init.rs constant_int */
static bool
air_k18_int(const struct air_k18_val *v, uint64_t *out)
{
   switch (v->k) {
   case K18_BOOL: case K18_INT: case K18_SINT: *out = v->v; return true;
   case K18_ZERO: *out = 0; return true;
   default: return false;
   }
}

/* a literal as substitute_values_in_blocks writes it into a terminator (replacement_token, render_value); false for
 * a value of the function */
static bool
air_k18_token(const struct air_k18_val *v, char *buf, size_t n)
{
   switch (v->k) {
   case K18_BOOL: snprintf(buf, n, "%s", v->v ? "true" : "false"); return true;
   case K18_INT: snprintf(buf, n, "%llu", (unsigned long long)v->v); return true;
   case K18_SINT: snprintf(buf, n, "%lld", (long long)v->v); return true;
   case K18_ZERO: snprintf(buf, n, "zeroinitializer"); return true;
   case K18_UNDEF: snprintf(buf, n, "undef"); return true;
   case K18_VEC: case K18_CVEC: snprintf(buf, n, "zeroinitializer"); return true;
   case K18_FLOAT: snprintf(buf, n, "float"); return true;   /* a float literal: not true, false or an integer */
   default: return false;
   }
}

/* str::parse::<i128> */
static bool
air_k18_i128(const char *s)
{
   if (*s == '+' || *s == '-')
      s++;
   size_t d = 0;
   while (s[d] >= '0' && s[d] <= '9')
      d++;
   return d && !s[d] && d <= 38;
}

/* fold_static_initializer_constants for one function, then prune_constant_cfg_edges where it substituted anything:
 * false where the view does not cover what the translator does */
static bool
air_k18_fold_fn(struct air_tr *t, struct air_k18 *k, LLVMValueRef fn)
{
   bool unsure = false;
   struct util_dynarray late;
   util_dynarray_init(&late, t->mem);
   unsigned before = _mesa_hash_table_num_entries(k->sub);
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(fn); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
      for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
         LLVMTypeRef ty = L.LLVMTypeOf(i);
         if (L.LLVMGetTypeKind(ty) == TY_VOID)
            continue;   /* no result */
         const int op = L.LLVMGetInstructionOpcode(i);
         struct air_k18_val r = { K18_OTHER };
         bool folded = false;
         if (op == OP_LOAD) {
            LLVMValueRef g = L.LLVMGetOperand(i, 0);
            size_t len = 0;
            const char *gn = g && L.LLVMIsAGlobalVariable(g) ? air_name(g, &len) : NULL;
            char *key = gn && len ? ralloc_asprintf(t->mem, "@%.*s", (int)len, gn) : NULL;
            struct hash_entry *e = key ? _mesa_hash_table_search(k->foldable, key) : NULL;
            if (e) {
               const struct air_tx_val *sv = e->data;
               const bool vec = L.LLVMGetTypeKind(ty) == TY_VECTOR;
               LLVMTypeRef et = vec ? L.LLVMGetElementType(ty) : ty;
               if (sv->k != AIR_TX_VEC) {
                  /* StaticIntValue::Scalar: Int of its low 32 bits, typed as the load (a vector load of it folds too) */
                  if (L.LLVMGetTypeKind(ty) != TY_INTEGER)
                     unsure = true;
                  r.k = K18_INT;
                  r.v = (uint32_t)sv->v;
                  folded = true;
               } else if (vec && L.LLVMGetVectorSize(ty) == sv->lanes) {
                  if (L.LLVMGetTypeKind(et) != TY_INTEGER || sv->lanes > ARRAY_SIZE(r.lane))
                     unsure = true;
                  r.k = K18_VEC;
                  r.lanes = MIN2(sv->lanes, ARRAY_SIZE(r.lane));
                  for (unsigned l = 0; l < r.lanes; l++)
                     r.lane[l] = (uint32_t)sv->lane[l];
                  folded = true;
               }
            }
         } else if (op == OP_EXTRACTELEMENT) {
            struct air_k18_val vec = air_k18_uop(t, k, i, 0, false, &unsure);
            struct air_k18_val idx = air_k18_uop(t, k, i, 1, false, &unsure);
            uint64_t n;
            if (vec.k == K18_CVEC && air_k18_int(&idx, &n))
               unsure = true;   /* a `<...>` vector folds, a `splat (...)` one does not: not followed */
            if (vec.k == K18_VEC && air_k18_int(&idx, &n) && n < vec.lanes) {
               r.k = K18_INT;
               r.v = vec.lane[n];
               folded = true;
            }
         } else if (op == OP_ICMP) {
            struct air_k18_val a = air_k18_uop(t, k, i, 0, false, &unsure);
            struct air_k18_val b = air_k18_uop(t, k, i, 1, false, &unsure);
            uint64_t x, y;
            const bool ha = air_k18_int(&a, &x), hb = air_k18_int(&b, &y);
            const int pred = L.LLVMGetICmpPredicate(i);
            r.k = K18_BOOL;
            if (pred == ICMP_EQ && ha && hb)
               r.v = x == y, folded = true;
            else if (pred == ICMP_NE && ha && hb)
               r.v = x != y, folded = true;
            else if (pred == ICMP_ULT && hb && y == 0)
               r.v = 0, folded = true;
            else if (pred == ICMP_UGE && hb && y == 0)
               r.v = 1, folded = true;
            /* `icmp samesign` reads a predicate "samesign" (resolve_cmp_predicate): no fold; a vector one is not
             * followed */
            if (folded && L.LLVMGetICmpSameSign(i))
               folded = false;
            if (folded && L.LLVMGetTypeKind(ty) != TY_INTEGER)
               unsure = true;
         } else if (op == OP_SELECT) {
            struct air_k18_val c = air_k18_uop(t, k, i, 0, false, &unsure);
            uint64_t cv;
            /* a select with fast-math flags prints them before its condition, which then does not parse */
            if (air_k18_int(&c, &cv) && !(L.LLVMCanValueUseFastMathFlags(i) && L.LLVMGetFastMathFlags(i))) {
               r = air_k18_uop(t, k, i, cv ? 1u : 2u, false, &unsure);
               if (r.k == K18_DEFINED)
                  unsure = true;   /* a select choosing a defined call's value: not followed */
               folded = true;
               /* a folded pointer, a global or a constant expression, a folded vector: not followed, but where every
                * use of the pointer is a GEP or cast whose uses end in loads fold_static_init_struct_fields folded
                * (CoreAnimation's `select (has_config == 0), @config, %config_buffer`): dead code once folded
                * (prune_unused_geps), nothing the port reads */
               LLVMValueRef chosen = L.LLVMGetOperand(i, cv ? 1 : 2);
               /* ... or a global's address chosen (no buffer: the port's buffer masks never pass the folded select,
                * as the translator's pointer is then the global's) */
               const bool ptr = L.LLVMGetTypeKind(ty) == TY_POINTER;
               const bool global = ptr && r.k == K18_OTHER && L.LLVMIsAGlobalVariable(chosen);
               /* ... or one of the entry's arguments chosen: its uses read the argument itself (the port's masks
                * pass the folded select to them, air_dd_before_passes) */
               bool entry_arg = false;
               for (unsigned q = 0; ptr && r.k == K18_LOCAL && L.LLVMIsAArgument(r.local) && q < L.LLVMCountParams(k->entry); q++)
                  entry_arg |= L.LLVMGetParam(k->entry, q) == r.local;
               if ((ptr || r.k == K18_OTHER || r.k == K18_VEC) && !global && !entry_arg && !air_k18_dead_ptr(k, i, 0)) {
                  /* ... or a pointer (null, undef, another value) none of whose uses the fold keeps: checked once
                   * the blocks prune_constant_cfg_edges drops are known */
                  if (ptr)
                     util_dynarray_append(&late, i);
                  else
                     unsure = true;
               }
            }
         }
         if (unsure) {
            t->k18_why = "a function-constant fold the port does not model (a vector literal, a folded pointer)";
            if (getenv("NVMTL_AIR_NIR_DEBUG"))
            {
               char *txt = L.LLVMPrintValueToString(i);
               fprintf(stderr, "air-nir: function-constant folding (round 18) not followed at %s's `%.160s` (opcode %d), %u "
                       "structure loads folded\n", air_name(fn, NULL), txt ? txt : "?", op,
                       k->pre ? _mesa_hash_table_num_entries(k->pre) : 0);
               if (txt)
                  L.LLVMDisposeMessage(txt);
            }
            return false;
         }
         if (folded) {
            struct air_k18_val *sv = ralloc(t->mem, struct air_k18_val);
            *sv = r;
            _mesa_hash_table_insert(k->sub, i, sv);
         }
      }
   }
   if (_mesa_hash_table_num_entries(k->sub) == before && !(t->k18_defs_fn && _mesa_set_search(t->k18_defs_fn, fn)))
      return true;   /* (a given constant's air.is_function_constant_defined is the icmp the fold substitutes) */
   /* substitute_values_in_blocks replaces a use once: a substitution naming a value substituted after it (in the
    * text's order) leaves a use of a dropped value */
   hash_table_foreach(k->sub, he) {
      const struct air_k18_val *sv = he->data;
      if (sv->k == K18_LOCAL && _mesa_hash_table_search(k->sub, sv->local)) {
         t->k18_why = "a function-constant fold the port does not model (a substitution chain)";
         return false;
      }
   }
   /* prune_constant_cfg_edges */
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(fn); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
      LLVMValueRef term = L.LLVMGetBasicBlockTerminator(bb);
      const int op = term ? L.LLVMGetInstructionOpcode(term) : -1;
      char tok[48];
      if (op == OP_BR && L.LLVMIsConditional(term)) {
         struct air_k18_val c = air_k18_uop(t, k, term, 0, true, &unsure);
         if (!air_k18_token(&c, tok, sizeof tok))
            continue;
         if (!strcmp(tok, "true") || !strcmp(tok, "false"))
            _mesa_hash_table_insert(k->to, term, L.LLVMGetSuccessor(term, strcmp(tok, "true") ? 1 : 0));
         else
            _mesa_set_add(k->literal, term);
      } else if (op == OP_SWITCH) {
         struct air_k18_val c = air_k18_uop(t, k, term, 0, true, &unsure);
         if (!air_k18_token(&c, tok, sizeof tok))
            continue;
         if (!air_k18_i128(tok)) {
            _mesa_set_add(k->literal, term);
            continue;
         }
         LLVMBasicBlockRef target = L.LLVMGetSuccessor(term, 0);   /* the default */
         for (unsigned s = 1; s < L.LLVMGetNumSuccessors(term); s++) {
            LLVMValueRef cv = L.LLVMGetOperand(term, 2 * s);
            char ct[48];
            struct air_k18_val cc = air_k18_operand(k, cv, &unsure);
            if (air_k18_token(&cc, ct, sizeof ct) && !strcmp(ct, tok)) {
               target = L.LLVMGetSuccessor(term, s);
               break;
            }
         }
         _mesa_hash_table_insert(k->to, term, target);
      }
   }
   if (unsure) {
      t->k18_why = "a function-constant fold the port does not model (a vector literal, a folded pointer)";
      return false;
   }
   /* the blocks the entry still reaches */
   struct set *reached = _mesa_pointer_set_create(t->mem);
   struct util_dynarray work;
   util_dynarray_init(&work, t->mem);
   util_dynarray_append(&work, L.LLVMGetFirstBasicBlock(fn));
   _mesa_set_add(reached, L.LLVMGetFirstBasicBlock(fn));
   while (work.size) {
      LLVMBasicBlockRef bb = util_dynarray_pop(&work, LLVMBasicBlockRef);
      LLVMValueRef term = L.LLVMGetBasicBlockTerminator(bb);
      if (!term)
         continue;
      struct hash_entry *te = _mesa_hash_table_search(k->to, term);
      const unsigned ns = te ? 1 : L.LLVMGetNumSuccessors(term);
      for (unsigned s = 0; s < ns; s++) {
         LLVMBasicBlockRef succ = te ? te->data : L.LLVMGetSuccessor(term, s);
         if (_mesa_set_search(reached, succ))
            continue;
         _mesa_set_add(reached, succ);
         util_dynarray_append(&work, succ);
      }
   }
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(fn); bb; bb = L.LLVMGetNextBasicBlock(bb))
      if (!_mesa_set_search(reached, bb)) {
         _mesa_set_add(k->dead, bb);
         k->ndead++;
      }
   util_dynarray_foreach(&late, LLVMValueRef, sel)
      if (!air_k18_dead_uses(k, *sel, 0)) {
         t->k18_why = "a function-constant fold the port does not model (a folded pointer the kept code uses)";
         return false;
      }
   return true;
}

/* the loads air_k18_sfold folds, as the module's instructions: a function by its name, a value by the text's name
 * ("%N" in the function's numbering, or its own name); NULL where one is not found */
static struct hash_table *
air_k18_sfold_view(struct air_tr *t, struct hash_table *folds)
{
   struct hash_table *pre = _mesa_pointer_hash_table_create(t->mem);
   hash_table_foreach(folds, fe) {
      LLVMValueRef fn = L.LLVMGetNamedFunction(t->module, fe->key);
      if (!fn || L.LLVMIsDeclaration(fn))
         return NULL;
      struct hash_table *names = _mesa_hash_table_create(t->mem, _mesa_hash_string, _mesa_key_string_equal);
      long slot = 0;
      for (unsigned i = 0; i < L.LLVMCountParams(fn); i++) {
         size_t len = 0;
         L.LLVMGetValueName2(L.LLVMGetParam(fn, i), &len);
         slot += !len;
      }
      for (LLVMBasicBlockRef b = L.LLVMGetFirstBasicBlock(fn); b; b = L.LLVMGetNextBasicBlock(b)) {
         const char *bn = L.LLVMGetBasicBlockName(b);
         slot += !(bn && *bn);
         for (LLVMValueRef ins = L.LLVMGetFirstInstruction(b); ins; ins = L.LLVMGetNextInstruction(ins)) {
            size_t len = 0;
            const char *n = L.LLVMGetValueName2(ins, &len);
            if (L.LLVMGetTypeKind(L.LLVMTypeOf(ins)) == TY_VOID)
               continue;
            char *key = len ? ralloc_asprintf(t->mem, "%%%.*s", (int)len, n) : ralloc_asprintf(t->mem, "%%%ld", slot++);
            _mesa_hash_table_insert(names, key, ins);
         }
      }
      hash_table_foreach((struct hash_table *)fe->data, ve) {
         struct hash_entry *ie = _mesa_hash_table_search(names, ve->key);
         if (!ie || L.LLVMGetInstructionOpcode(ie->data) != OP_LOAD)
            return NULL;
         _mesa_hash_table_insert(pre, ie->data, ve->data);
      }
   }
   return pre;
}

/* the view of the module the request's entry `entry` is in, or NULL (t->k16_why says why) */
static struct air_k18 *
air_k18_build(struct air_tr *t, LLVMValueRef entry)
{
   struct air_tx *x = air_tx_ensure(t);
   if (!x || !t->tx_run) {
      t->k18_why = "function constants in a text the port does not read as the translator does";
      return NULL;
   }
   /* the specialization makes a given constant's air.is_function_constant_defined an `icmp eq i32 0, 0` the fold
    * substitutes and leaves another's a call; air_fc_specialize has replaced both with their value, and the view
    * reads each use as the translator's text has it (t->k18_defs, air_k18_uop). Without the request's constants the
    * calls are still in the module, as in the translator's text. */
   /* fold_static_init_struct_fields first (air_k18_sfold): the loads it folds read as the text's literals */
   struct hash_table *sfolds = NULL;
   if (!air_k18_sfold(x, &sfolds)) {
      t->k18_why = "function constants with a static initializer's structure the port does not read as the translator";
      return NULL;
   }
   struct air_k18 *k = rzalloc(t->mem, struct air_k18);
   k->sub = _mesa_pointer_hash_table_create(t->mem);
   k->dead = _mesa_pointer_set_create(t->mem);
   k->to = _mesa_pointer_hash_table_create(t->mem);
   k->literal = _mesa_pointer_set_create(t->mem);
   k->gone = _mesa_pointer_set_create(t->mem);
   k->zero = _mesa_pointer_set_create(t->mem);
   k->pre = sfolds ? air_k18_sfold_view(t, sfolds) : NULL;
   k->entry = entry;
   if (sfolds && !k->pre) {
      t->k18_why = "a structure fold whose loads the port does not find in the module";
      return NULL;
   }
   if (!air_k18_foldable(x, k)) {
      t->k18_why = "function constants with a global the port does not name as the translator does";
      return NULL;
   }
   /* a given constant's `icmp eq i32 0, 0` the fold does not run on (no value to fold) stays an instruction, which
    * the module has as its value: not ported */
   if (!_mesa_hash_table_num_entries(k->foldable) && t->k18_defs_fn && t->k18_defs_fn->entries) {
      t->k18_why = "a given constant's air.is_function_constant_defined without a value to fold";
      return NULL;
   }
   /* fold_static_initializer_constants returns at once without a value to fold */
   if (_mesa_hash_table_num_entries(k->foldable)) {
      for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
         if (L.LLVMIsDeclaration(g) || !L.LLVMGetFirstBasicBlock(g))
            continue;
         struct hash_table *own = k->sub;
         k->sub = _mesa_pointer_hash_table_create(t->mem);   /* substitutions are the function's own */
         if (!air_k18_fold_fn(t, k, g))
            return NULL;
         hash_table_foreach(k->sub, he)
            _mesa_hash_table_insert(own, he->key, he->data);
         k->sub = own;
      }
   }
   k->nsub = _mesa_hash_table_num_entries(k->sub);
   /* prune_unreachable_function_bodies: from the entry and the static initializers, through the calls of kept blocks */
   struct set *reach = _mesa_pointer_set_create(t->mem);
   struct util_dynarray work;
   util_dynarray_init(&work, t->mem);
   for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
      const char *section = L.LLVMIsDeclaration(g) ? NULL : L.LLVMGetSection(g);
      if (!L.LLVMIsDeclaration(g) && (g == entry || (section && !strcmp(section, "air.static_init")))) {
         _mesa_set_add(reach, g);
         util_dynarray_append(&work, g);
      }
   }
   while (work.size) {
      LLVMValueRef g = util_dynarray_pop(&work, LLVMValueRef);
      for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(g); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
         if (_mesa_set_search(k->dead, bb))
            continue;
         for (LLVMValueRef i = L.LLVMGetFirstInstruction(bb); i; i = L.LLVMGetNextInstruction(i)) {
            if (L.LLVMGetInstructionOpcode(i) != OP_CALL)
               continue;
            LLVMValueRef callee = L.LLVMGetCalledValue(i);
            if (!callee || !L.LLVMIsAFunction(callee) || L.LLVMIsDeclaration(callee) || _mesa_set_search(reach, callee))
               continue;
            _mesa_set_add(reach, callee);
            util_dynarray_append(&work, callee);
         }
      }
   }
   for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g))
      if (!L.LLVMIsDeclaration(g) && !_mesa_set_search(reach, g)) {
         _mesa_set_add(k->gone, g);
         k->ngone++;
      }
   if (getenv("NVMTL_AIR_NIR_DEBUG")) {
      fprintf(stderr, "air-nir: function-constant folding (round 18): %u foldable globals, %u structure loads folded, %u "
              "values substituted, %u blocks dropped, %u branches made one, %u left on a literal, %u functions dropped\n",
              _mesa_hash_table_num_entries(k->foldable), k->pre ? _mesa_hash_table_num_entries(k->pre) : 0, k->nsub,
              k->ndead, _mesa_hash_table_num_entries(k->to), k->literal->entries, k->ngone);
      /* the blocks each kept function keeps, beside the translator's planner (METAL2VULKAN_RETRY_DEBUG=1 "blocks=",
       * counted after its switch ladders: compared where no switch is left) */
      for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
         if (L.LLVMIsDeclaration(g) || _mesa_set_search(k->gone, g))
            continue;
         unsigned nb = 0, nsw = 0;
         for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(g); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
            if (_mesa_set_search(k->dead, bb))
               continue;
            nb++;
            LLVMValueRef term = L.LLVMGetBasicBlockTerminator(bb);
            nsw += term && L.LLVMGetInstructionOpcode(term) == OP_SWITCH && !_mesa_hash_table_search(k->to, term);
         }
         fprintf(stderr, "air-nir: k18 blocks function=%s blocks=%u switches=%u\n", air_name(g, NULL), nb, nsw);
      }
   }
   return k;
}

/* ---- the view, as the kept-buffer port reads it */

static bool
air_k18_live_fn(const struct air_tr *t, LLVMValueRef fn)
{
   return !t->k18 || !_mesa_set_search(t->k18->gone, fn);
}

static bool
air_k18_live_block(const struct air_tr *t, LLVMBasicBlockRef bb)
{
   return !t->k18 || !_mesa_set_search(t->k18->dead, bb);
}

/* the substitution of v (a folded instruction), or NULL */
static const struct air_k18_val *
air_k18_sub(const struct air_tr *t, LLVMValueRef v)
{
   struct hash_entry *e = t->k18 && v ? _mesa_hash_table_search(t->k18->sub, v) : NULL;
   return e ? e->data : NULL;
}

/* the successors of a kept block's terminator in the view: n, written to out (at most max) */
static unsigned
air_k18_succs(const struct air_tr *t, LLVMValueRef term, LLVMBasicBlockRef *out, unsigned max)
{
   struct hash_entry *e = t->k18 ? _mesa_hash_table_search(t->k18->to, term) : NULL;
   if (e) {
      if (max)
         out[0] = e->data;
      return 1;
   }
   const unsigned n = L.LLVMGetNumSuccessors(term);
   for (unsigned s = 0; s < n && s < max; s++)
      out[s] = L.LLVMGetSuccessor(term, s);
   return n;
}

/* whether a phi of `to` keeps its incoming from `from` (rebuild_phi_incomings: from is kept and still branches to it) */
static bool
air_k18_incoming(const struct air_tr *t, LLVMBasicBlockRef from, LLVMBasicBlockRef to)
{
   if (!t->k18)
      return true;
   if (_mesa_set_search(t->k18->dead, from))
      return false;
   LLVMValueRef term = L.LLVMGetBasicBlockTerminator(from);
   LLVMBasicBlockRef s[K16_MAX_CASES + 2];
   const unsigned n = term ? air_k18_succs(t, term, s, ARRAY_SIZE(s)) : 0;
   for (unsigned i = 0; i < n && i < ARRAY_SIZE(s); i++)
      if (s[i] == to)
         return true;
   return n > ARRAY_SIZE(s);   /* a switch of more targets than read: kept (the port refuses such a switch) */
}

/* a terminator the fold left conditional on a literal */
static bool
air_k18_on_literal(const struct air_tr *t, LLVMValueRef term)
{
   return t->k18 && _mesa_set_search(t->k18->literal, term);
}

/* v as an index value reads it: NULL for a folded literal (an OpConstant) or a disabled argument's value (its
 * constant zero), the value a folded select chose, or v */
static LLVMValueRef
air_k18_value(const struct air_tr *t, LLVMValueRef v, bool *literal)
{
   if (t->k18 && v && _mesa_set_search(t->k18->zero, v)) {
      *literal = true;
      return NULL;
   }
   if (t->k18 && v && t->k18->pre && _mesa_hash_table_search(t->k18->pre, v)) {
      *literal = true;
      return NULL;
   }
   const struct air_k18_val *s = air_k18_sub(t, v);
   *literal = s && s->k != K18_LOCAL;
   return s ? (s->k == K18_LOCAL ? s->local : NULL) : v;
}

/* round 23, piece 4 (air_k23_eval): v in the folding view: 1, an integer or bool literal (*out); 2, another value it
 * stands for (*local); 3, a literal of another kind; 0, not folded */
static int
air_k23_k18_int(const struct air_tr *t, LLVMValueRef v, uint64_t *out, LLVMValueRef *local)
{
   if (t->k18 && v && _mesa_set_search(t->k18->zero, v)) {
      *out = 0;
      return 1;
   }
   if (t->k18 && v && t->k18->pre && _mesa_hash_table_search(t->k18->pre, v)) {
      const struct air_k18_val *pv = _mesa_hash_table_search(t->k18->pre, v)->data;
      if (pv && (pv->k == K18_BOOL || pv->k == K18_INT || pv->k == K18_SINT)) {
         *out = pv->v;
         return 1;
      }
      return 3;
   }
   const struct air_k18_val *sv = air_k18_sub(t, v);
   if (!sv)
      return 0;
   if (sv->k == K18_BOOL || sv->k == K18_INT || sv->k == K18_SINT) {
      *out = sv->v;
      return 1;
   }
   if (sv->k == K18_LOCAL) {
      *local = sv->local;
      return 2;
   }
   return 3;
}

/* the buffers of a pointer select the fold folded to one of the entry's arguments: the argument's */
static bool
air_k18_alias_masks(struct air_tr *t, struct hash_table *ptr)
{
   bool changed = false;
   if (!t->k18)
      return false;
   hash_table_foreach(t->k18->sub, he) {
      const struct air_k18_val *sv = he->data;
      if (sv->k == K18_LOCAL && L.LLVMIsAArgument(sv->local) &&
          L.LLVMGetTypeKind(L.LLVMTypeOf(sv->local)) == TY_POINTER)
         changed |= air_pre_or(ptr, (LLVMValueRef)he->key, air_pre_mask(ptr, sv->local));
   }
   return changed;
}

/* a disabled value argument's parameter: its constant zero */
static void
air_k18_add_zero(struct air_tr *t, LLVMValueRef param)
{
   if (t->k18)
      _mesa_set_add(t->k18->zero, param);
}

/* the one block a terminator the fold made unconditional branches to, or NULL */
static LLVMBasicBlockRef
air_k18_one(const struct air_tr *t, LLVMValueRef term)
{
   struct hash_entry *e = t->k18 && term ? _mesa_hash_table_search(t->k18->to, term) : NULL;
   return e ? e->data : NULL;
}

/* the function has one kept block */
static bool
air_k18_one_block(const struct air_tr *t, LLVMValueRef fn)
{
   unsigned n = 0;
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(fn); bb && n < 2; bb = L.LLVMGetNextBasicBlock(bb))
      n += air_k18_live_block(t, bb);
   return n == 1;
}

/* ---- Round 21, part C1b: a helper past the plan's budget, a straight line at each of its calls --------------------
 * emit_function plans no function past the local budget (plan.rs exceeds_local_structured_plan_budget: more than 128
 * blocks with its switches lowered, or blocks times branching blocks over 4096; skip_source_cfg_construction, no
 * air.wg.barrier or air.simdgroup.barrier call in the module): no plan is tried, the source blocks are emitted with
 * inferred merges and the function is named for the construction (ownership_plan_rejected_functions).
 * inline_all_emitted_helpers then splices it at its calls (passes/emitted_inline inline_multiblock, its parameters the
 * call's arguments; inline_one_call makes an OpCompositeExtract of a parameter the object the argument's
 * OpCompositeInsert chain put there, resolve_inserted_object), and finish's prune_constant_cfg folds what the call's
 * constants decide (constfold/prune.rs prune_constant_branches_impl: forward_eval, fold_branches, prune_unreachable
 * and collapse_trivial_phis, again until nothing changes). Where every block of the helper that is left ends in a
 * branch to one block, the spliced region is a straight line: construct_cfg_functions_module finds no header in it
 * (and no function of the helper's name), the caller keeps its plan and its phis, and for the kept decision the helper
 * is what a one-block helper is. This reads that, call by call, and nothing else of such a helper:
 * - the helper holds plain values only (no pointer in a parameter, a result or an operand; calls of AIR and LLVM
 *   declarations that add no control flow; a load only where the function-constant folding substituted it, which
 *   leaves none in the translator's function), one return, every branch forward in the text's block order (no loop;
 *   the order reorder_forward_local_def_blocks leaves), no branch or switch on a literal;
 * - its switches as emit_function lowers them (air_k16_graph's rule on a graph of any size: lowered only where some
 *   switch's inferred merge is its default, then a ladder where the merge is missing, is the default, or the case
 *   order requires it; normalize_switch_bypass_merges not ported), the block and branching counts those give past
 *   the budget;
 * - the fold, round by round as the translator runs it, over the values whose emitted form the fold reads and that
 *   were looked at in its modules: a 32-bit OpConstant (a literal, a literal of the function-constant folding), the
 *   32-bit comparisons, and, or, xor, lshr, add, sub and mul, and/or of booleans, a 32-bit select on a constant
 *   condition, zext and sext of a boolean (an OpSelect of two constants), a phi whose incomings left are one constant,
 *   an extractvalue the splice elides, and the caller's values of the same kinds an argument is made of. A value it
 *   does not read is no constant here: the translator then folds at least what this does, and the blocks it leaves
 *   are among these.
 * A switch left with a constant selector folds only as a ladder (fold_branches takes no OpSwitch). */
enum { K21_RET, K21_BR, K21_COND, K21_SWITCH };

struct k21_fn {
   LLVMValueRef fn;
   unsigned n;                 /* the kept blocks, in the text's order */
   LLVMBasicBlockRef *bb;
   LLVMValueRef *term;
   uint8_t *kind;
   unsigned *first, *nsucc;    /* a block's successors in succ: a conditional branch's true then false target, a
                                * switch's default then its cases' in order */
   unsigned *succ;
   bool *ladder;               /* a switch lower_switches makes a ladder */
   struct hash_table *index;   /* a kept block -> its place + 1 */
};

#define K21_NO(why) do { t->k21_why = (why); return NULL; } while (0)
#define K21_ENC(x) ((void *)(uintptr_t)((((uint64_t)(x)) << 1) | 1))
#define K21_DEC(p) ((uint32_t)(((uintptr_t)(p)) >> 1))

/* a type no pointer hides in: an integer, half or float, vectors of them, structures and arrays of those */
static bool
air_k21_value_type(LLVMTypeRef ty, unsigned depth)
{
   if (depth > 8)
      return false;
   switch (L.LLVMGetTypeKind(ty)) {
   case TY_HALF:
   case TY_FLOAT:
      return true;
   case TY_INTEGER:
      return L.LLVMGetIntTypeWidth(ty) <= 64;
   case TY_VECTOR: {
      LLVMTypeRef et = L.LLVMGetElementType(ty);
      const int kind = L.LLVMGetTypeKind(et);
      return L.LLVMGetVectorSize(ty) <= 16 &&
             (kind == TY_HALF || kind == TY_FLOAT || (kind == TY_INTEGER && L.LLVMGetIntTypeWidth(et) <= 64));
   }
   case TY_ARRAY:
      return air_k21_value_type(L.LLVMGetElementType(ty), depth + 1);
   case TY_STRUCT: {
      const unsigned n = L.LLVMCountStructElementTypes(ty);
      for (unsigned i = 0; i < n; i++)
         if (!air_k21_value_type(L.LLVMStructGetTypeAtIndex(ty, i), depth + 1))
            return false;
      return n > 0;
   }
   default:
      return false;
   }
}

/* a declaration such a helper may call: AIR's and LLVM's value functions (what air_k16_part1 refuses in any function,
 * and what ends, waits, stores or asks the module something, are not among them) */
static bool
air_k21_call_ok(const char *name)
{
   static const char *const no[] = { "discard", "barrier", "atomic", "write", "imageblock", "ray", "intersect", "matrix",
                                     "agx", "simdgroup", "mem", "texture", "sampler", "lifetime", "stack", "va_",
                                     "function_constant", "get_", "is_", "store", "load", "prefetch", "trap", "assume" };
   if (!air_starts(name, "air.") && !air_starts(name, "llvm."))
      return false;
   for (unsigned i = 0; i < ARRAY_SIZE(no); i++)
      if (strstr(name, no[i]))
         return false;
   return true;
}

/* first_reachable_case_targets on such a helper's graph (air_k16_reaches_case): the case targets of switch s reached
 * from start's successors before the merge (and stop), other case targets not walked through; `reached` set, the
 * count returned */
static unsigned
air_k21_reaches_case(const struct k21_fn *f, const bool *is_case, unsigned start, int merge, int stop, bool *reached,
                     bool *seen, unsigned *stack)
{
   unsigned top = 0, found = 0;
   memset(seen, 0, f->n * sizeof *seen);
   memset(reached, 0, f->n * sizeof *reached);
   for (unsigned k = 0; k < f->nsucc[start]; k++)
      stack[top++] = f->succ[f->first[start] + k];
   while (top) {
      const unsigned v = stack[--top];
      if ((int)v == merge || (int)v == stop || seen[v])
         continue;
      seen[v] = true;
      if (v != start && is_case[v]) {
         reached[v] = true;
         found++;
         continue;
      }
      for (unsigned k = 0; k < f->nsucc[v]; k++)
         if (!seen[f->succ[f->first[v] + k]])
            stack[top++] = f->succ[f->first[v] + k];
   }
   return found;
}

/* The helper `fn` as the rule above reads it, or NULL: t->k21_why says why it is no such helper, NULL where it is
 * within the plan's budget (the planner's to decide: air_k16_cfg's reason stands). */
static struct k21_fn *
air_k21_build(struct air_tr *t, LLVMValueRef fn)
{
   t->k21_why = NULL;
   LLVMTypeRef rt = L.LLVMGetReturnType(L.LLVMGlobalGetValueType(fn));
   if (L.LLVMGetTypeKind(rt) != TY_VOID && !air_k21_value_type(rt, 0))
      K21_NO("a result that is no plain value");
   for (unsigned i = 0; i < L.LLVMCountParams(fn); i++)
      if (!air_k21_value_type(L.LLVMTypeOf(L.LLVMGetParam(fn, i)), 0))
         K21_NO("a parameter that is no plain value");
   for (LLVMValueRef g = L.LLVMGetFirstFunction(t->module); g; g = L.LLVMGetNextFunction(g)) {
      const char *gn = L.LLVMIsDeclaration(g) ? air_name(g, NULL) : "";
      if (!strcmp(gn, "air.wg.barrier") || !strcmp(gn, "air.simdgroup.barrier"))
         K21_NO("a barrier in the module (bounded_barrier_plan)");
   }
   struct k21_fn *f = rzalloc(t->mem, struct k21_fn);
   unsigned n = 0, edges = 0;
   for (LLVMBasicBlockRef b = L.LLVMGetFirstBasicBlock(fn); b; b = L.LLVMGetNextBasicBlock(b)) {
      if (!air_k18_live_block(t, b))
         continue;
      LLVMValueRef term = L.LLVMGetBasicBlockTerminator(b);
      const char *bn = L.LLVMGetBasicBlockName(b);
      if (!term)
         K21_NO("a block without a terminator");
      if (bn && *bn)
         K21_NO("a named block");
      edges += L.LLVMGetNumSuccessors(term);
      n++;
   }
   if (n < 2)
      K21_NO(NULL);
   f->fn = fn;
   f->n = n;
   f->bb = rzalloc_array(t->mem, LLVMBasicBlockRef, n);
   f->term = rzalloc_array(t->mem, LLVMValueRef, n);
   f->kind = rzalloc_array(t->mem, uint8_t, n);
   f->first = rzalloc_array(t->mem, unsigned, n);
   f->nsucc = rzalloc_array(t->mem, unsigned, n);
   f->succ = rzalloc_array(t->mem, unsigned, edges + 1);
   f->ladder = rzalloc_array(t->mem, bool, n);
   f->index = _mesa_pointer_hash_table_create(t->mem);
   n = 0;
   for (LLVMBasicBlockRef b = L.LLVMGetFirstBasicBlock(fn); b; b = L.LLVMGetNextBasicBlock(b)) {
      if (!air_k18_live_block(t, b))
         continue;
      f->bb[n] = b;
      f->term[n] = L.LLVMGetBasicBlockTerminator(b);
      _mesa_hash_table_insert(f->index, b, (void *)(uintptr_t)(n + 1));
      n++;
   }
   /* plain values only */
   for (unsigned i = 0; i < n; i++) {
      for (LLVMValueRef ins = L.LLVMGetFirstInstruction(f->bb[i]); ins && ins != f->term[i]; ins = L.LLVMGetNextInstruction(ins)) {
         const int op = L.LLVMGetInstructionOpcode(ins);
         unsigned nops = (unsigned)L.LLVMGetNumOperands(ins);
         switch (op) {
         case OP_ADD: case OP_FADD: case OP_SUB: case OP_FSUB: case OP_MUL: case OP_FMUL: case OP_FDIV: case OP_SHL:
         case OP_LSHR: case OP_ASHR: case OP_AND: case OP_OR: case OP_XOR: case OP_TRUNC: case OP_ZEXT: case OP_SEXT:
         case OP_FPTOUI: case OP_FPTOSI: case OP_UITOFP: case OP_SITOFP: case OP_FPTRUNC: case OP_FPEXT: case OP_BITCAST:
         case OP_ICMP: case OP_FCMP: case OP_PHI: case OP_SELECT: case OP_EXTRACTELEMENT: case OP_INSERTELEMENT:
         case OP_SHUFFLEVECTOR: case OP_EXTRACTVALUE: case OP_INSERTVALUE: case OP_FNEG: case OP_FREEZE:
            break;
         case OP_CALL: {
            LLVMValueRef callee = L.LLVMGetCalledValue(ins);
            if (!callee || !L.LLVMIsAFunction(callee) || !L.LLVMIsDeclaration(callee) || !air_k21_call_ok(air_name(callee, NULL)))
               K21_NO("a call that is no AIR or LLVM value function's");
            nops = L.LLVMGetNumArgOperands(ins);
            break;
         }
         case OP_LOAD:
            /* a load the function-constant folding substituted (a constant's own global): the translator's function
             * has no such instruction, its uses read the literal */
            if (!air_k18_sub(t, ins))
               K21_NO("an instruction that is no plain value's (memory, a division, a pointer)");
            nops = 0;
            break;
         default:
            K21_NO("an instruction that is no plain value's (memory, a division, a pointer)");
         }
         if (!air_k21_value_type(L.LLVMTypeOf(ins), 0))
            K21_NO("a value that is no plain value");
         for (unsigned o = 0; o < nops; o++) {
            LLVMValueRef v = L.LLVMGetOperand(ins, o);
            if (!v || L.LLVMIsAConstantExpr(v) || !air_k21_value_type(L.LLVMTypeOf(v), 0))
               K21_NO("an operand that is no plain value");
         }
      }
   }
   /* the blocks' ends: forward edges only */
   unsigned *npred = rzalloc_array(t->mem, unsigned, n);
   unsigned ne = 0, rets = 0, nswitch = 0;
   for (unsigned i = 0; i < n; i++) {
      LLVMValueRef term = f->term[i];
      LLVMBasicBlockRef one = air_k18_one(t, term);
      if (air_k18_on_literal(t, term))
         K21_NO("a branch the function-constant folding leaves on a literal");
      const int op = one ? OP_BR : L.LLVMGetInstructionOpcode(term);
      f->first[i] = ne;
      if (op == OP_RET) {
         if (L.LLVMGetNumOperands(term) && (L.LLVMIsAConstantExpr(L.LLVMGetOperand(term, 0)) ||
                                             !air_k21_value_type(L.LLVMTypeOf(L.LLVMGetOperand(term, 0)), 0)))
            K21_NO("a result that is no plain value");
         f->kind[i] = K21_RET;
         rets++;
         continue;
      }
      const unsigned ns = one ? 1 : L.LLVMGetNumSuccessors(term);
      if (op == OP_SWITCH) {
         LLVMValueRef c = L.LLVMGetOperand(term, 0);
         bool lit = false;
         if (c)
            air_k18_value(t, c, &lit);
         if (!c || L.LLVMIsAConstantInt(c) || L.LLVMIsAUndefValue(c) || L.LLVMIsAConstantExpr(c) || lit ||
             air_k18_defuse(t, term, 0) || L.LLVMGetTypeKind(L.LLVMTypeOf(c)) != TY_INTEGER ||
             L.LLVMGetIntTypeWidth(L.LLVMTypeOf(c)) != 32)
            K21_NO("a switch on a constant, or on a value that is no 32-bit integer");
         if (ns < 2)
            K21_NO("a switch of no case");
         for (unsigned k = 1; k < ns; k++)
            if (!L.LLVMIsAConstantInt(L.LLVMGetOperand(term, 2 * k)))
               K21_NO("a switch case that is not a constant");
         f->kind[i] = K21_SWITCH;
         nswitch++;
      } else if (op != OP_BR || ns < 1 || ns > 2) {
         K21_NO("a terminator other than br, switch and ret");
      } else if (ns == 2) {
         LLVMValueRef c = L.LLVMGetCondition(term);
         bool lit = false;
         if (c)
            air_k18_value(t, c, &lit);
         const struct air_k18_def *dd = air_k18_defuse(t, term, 0);
         if (!c || (L.LLVMIsAConstantInt(c) && !(dd && !dd->given)) || L.LLVMIsAUndefValue(c) || L.LLVMIsAConstantExpr(c) || lit)
            K21_NO("a branch on a constant");
         if (L.LLVMGetSuccessor(term, 0) == L.LLVMGetSuccessor(term, 1))
            K21_NO("a branch with two equal targets");
         f->kind[i] = K21_COND;
      } else {
         f->kind[i] = K21_BR;
      }
      for (unsigned k = 0; k < ns; k++) {
         struct hash_entry *he = _mesa_hash_table_search(f->index, one ? one : L.LLVMGetSuccessor(term, k));
         if (!he)
            K21_NO("a branch out of the function");
         const unsigned to = (unsigned)(uintptr_t)he->data - 1;
         if (to <= i)
            K21_NO("a loop, or blocks not in a forward order");
         f->succ[ne++] = to;
         npred[to]++;
      }
      f->nsucc[i] = ns;
   }
   if (rets != 1)
      K21_NO("not one ret");
   for (unsigned i = 1; i < n; i++)
      if (!npred[i])
         K21_NO("a block nothing branches to");
   /* the merges below cost switches x blocks x edges: a function that large is left to the translator */
   if ((uint64_t)nswitch * n * (edges + 1) > 50000000ull)
      K21_NO("too many switches and blocks to read here");
   /* emit_function's switch lowering (air_k16_graph's, on this graph): infer_switch_merges per switch, the first block
    * after it in layout that every target reaches (itself counted) on every path; with forward edges only, a block
    * all of whose paths pass the candidate is one whose successors' all do */
   const unsigned words = (n + 63) / 64;
   uint64_t *reach = rzalloc_array(t->mem, uint64_t, (size_t)n * words);
   for (unsigned v = n; v-- > 0; ) {
      uint64_t *rv = reach + (size_t)v * words;
      rv[v >> 6] |= 1ull << (v & 63);
      for (unsigned k = 0; k < f->nsucc[v]; k++) {
         const uint64_t *rs = reach + (size_t)f->succ[f->first[v] + k] * words;
         for (unsigned w = 0; w < words; w++)
            rv[w] |= rs[w];
      }
   }
   int *smerge = rzalloc_array(t->mem, int, n), *sinter = rzalloc_array(t->mem, int, n);
   bool *ap = rzalloc_array(t->mem, bool, n), *is_case = rzalloc_array(t->mem, bool, n);
   bool lower = false;
   for (unsigned s = 0; nswitch && s < n; s++) {
      smerge[s] = sinter[s] = -1;
      if (f->kind[s] != K21_SWITCH)
         continue;
      const unsigned *tg = f->succ + f->first[s];
      for (unsigned c = s + 1; c < n && smerge[s] < 0; c++) {
         bool all = true;
         for (unsigned k = 0; all && k < f->nsucc[s]; k++)
            all = (reach[(size_t)tg[k] * words + (c >> 6)] >> (c & 63)) & 1;
         if (!all)
            continue;
         for (unsigned v = c + 1; v < n; v++)
            ap[v] = false;
         ap[c] = true;
         for (unsigned v = c; v-- > s + 1; ) {
            ap[v] = f->nsucc[v] > 0;
            for (unsigned k = 0; ap[v] && k < f->nsucc[v]; k++)
               ap[v] = ap[f->succ[f->first[v] + k]];
         }
         for (unsigned k = 0; all && k < f->nsucc[s]; k++)
            all = ap[tg[k]];
         if (all)
            smerge[s] = (int)c;
         else if (sinter[s] < 0)
            sinter[s] = (int)c;
      }
      lower |= smerge[s] >= 0 && (unsigned)smerge[s] == tg[0];
   }
   unsigned blocks = n, branching = 0;
   bool *reached = rzalloc_array(t->mem, bool, n), *seen = rzalloc_array(t->mem, bool, n);
   unsigned *stack = rzalloc_array(t->mem, unsigned, edges + 1), *order = rzalloc_array(t->mem, unsigned, edges + 1);
   for (unsigned s = 0; s < n; s++) {
      if (f->kind[s] == K21_COND)
         branching++;
      if (f->kind[s] != K21_SWITCH)
         continue;
      const unsigned *tg = f->succ + f->first[s];
      const unsigned nc = f->nsucc[s] - 1;
      const int m = smerge[s];
      if (lower && sinter[s] >= 0 && m >= 0 && f->kind[sinter[s]] == K21_BR && f->succ[f->first[sinter[s]]] == (unsigned)m)
         K21_NO("a switch bypass merge (normalize_switch_bypass_merges)");
      bool ladder = lower && (m < 0 || (unsigned)m == tg[0]);
      if (lower && !ladder) {
         /* switch_case_order_requires_ladder (air_k16_case_order_ladder): the distinct case targets in case order */
         unsigned no = 0;
         bool default_is_case = false;
         memset(is_case, 0, n * sizeof *is_case);
         for (unsigned k = 1; k <= nc; k++) {
            if (!is_case[tg[k]])
               order[no++] = tg[k];
            is_case[tg[k]] = true;
            default_is_case |= tg[k] == tg[0];
         }
         if (!default_is_case && air_k21_reaches_case(f, is_case, tg[0], m, (int)s, reached, seen, stack))
            ladder = true;
         for (unsigned idx = 0; !ladder && no >= 2 && idx < no; idx++) {
            if (!air_k21_reaches_case(f, is_case, order[idx], m, -1, reached, seen, stack))
               continue;
            for (unsigned j = 0; j < no; j++)
               if (reached[order[j]] && idx + 1 != j)
                  ladder = true;
         }
      }
      f->ladder[s] = ladder;
      if (ladder) {
         /* rung 0 is the switch's block, one block per further case, a pass-through behind each middle one */
         blocks += nc >= 2 ? 2 * nc - 3 : 0;
         branching += nc;
      } else {
         bool two = false;
         for (unsigned k = 1; k <= nc; k++)
            two |= tg[k] != tg[0];
         branching += two;
      }
   }
   /* plan.rs exceeds_local_structured_plan_budget (LOCAL_STRUCTURED_PLAN_MAX_BLOCKS, _WORK_BUDGET) */
   if (!(blocks > K16_MAX_BLOCKS || (uint64_t)blocks * MAX2(branching, 1) > 4096))
      K21_NO(NULL);
   return f;
}

struct k21_eval {
   struct air_tr *t;
   const struct k21_fn *f;
   LLVMValueRef call;
   /* the calls that splice call's function into the entry (inline_selected_helpers splices the entry's calls only: a
    * helper with branches first, then the calls its spliced body brought): up[0] calls the function `call` is in,
    * up[k] the function up[k - 1] is in, the last one is in the entry; none where `call` is in the entry */
   const LLVMValueRef *up;
   unsigned nup;
   LLVMValueRef entry;
   struct hash_table *vals;    /* a value of the helper the fold knows a constant -> K21_ENC of it */
   struct hash_table *outer;   /* a value of the caller -> K21_ENC of its constant, or (void *)2 for none */
};

static bool air_k21_transfer(struct k21_eval *e, LLVMValueRef ins, uint32_t *out, unsigned depth);
static LLVMValueRef air_k21_resolve(struct k21_eval *e, LLVMValueRef v, LLVMValueRef *user, unsigned *oi, unsigned depth);
static bool air_k21_operand(struct k21_eval *e, LLVMValueRef user, unsigned oi, uint32_t *out, unsigned depth);

static LLVMValueRef
air_k21_fn_of(LLVMValueRef ins)
{
   return L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(ins));
}

/* whether fn is the helper or a function e's chain splices (not the entry) */
static bool
air_k21_spliced(const struct k21_eval *e, LLVMValueRef fn)
{
   if (fn == e->f->fn)
      return true;
   LLVMValueRef in = air_k21_fn_of(e->call);
   for (unsigned k = 0; k < e->nup; k++) {
      if (fn == in)
         return true;
      in = air_k21_fn_of(e->up[k]);
   }
   return false;
}

/* an argument of the helper or of a function e's chain splices, as inline_one_call remaps it: the operand of the call
 * that splices that function (*user, *oi); NULL for any other argument */
static LLVMValueRef
air_k21_arg(const struct k21_eval *e, LLVMValueRef a, LLVMValueRef *user, unsigned *oi)
{
   LLVMValueRef fn = e->f->fn, call = e->call;
   for (unsigned k = 0;; k++) {
      for (unsigned i = 0; i < L.LLVMCountParams(fn) && i < L.LLVMGetNumArgOperands(call); i++)
         if (L.LLVMGetParam(fn, i) == a) {
            *user = call;
            *oi = i;
            return L.LLVMGetOperand(call, i);
         }
      if (k >= e->nup)
         return NULL;
      fn = air_k21_fn_of(call);
      call = e->up[k];
   }
}

/* v as forward_eval knows it: true and its value when the translator's module holds a constant there for sure (a
 * 32-bit OpConstant of one word, OpConstantTrue or OpConstantFalse: module_scalar_constants), or a value this round
 * computed one */
static bool
air_k21_const(struct k21_eval *e, LLVMValueRef v, uint32_t *out, unsigned depth)
{
   const struct air_tr *t = e->t;
   LLVMTypeRef ty = L.LLVMTypeOf(v);
   if (L.LLVMGetTypeKind(ty) != TY_INTEGER)
      return false;
   const unsigned w = L.LLVMGetIntTypeWidth(ty);
   if (w != 32 && w != 1)
      return false;
   /* a value the function-constant folding substituted: its literal as the text holds it, or the value chosen */
   const struct air_k18_val *s = air_k18_sub(t, v);
   if (s) {
      if (s->k == K18_LOCAL)
         return depth < 16 && s->local && s->local != v && air_k21_const(e, s->local, out, depth + 1);
      if (s->k == K18_BOOL && w == 1) {
         *out = (uint32_t)(s->v & 1);
         return true;
      }
      /* the literal's token (air_k18_token) as the emitter reads it: an unsigned one const_int's word, a signed one
       * const_signed_int's */
      if (w == 32 && ((s->k == K18_INT && s->v <= UINT32_MAX) ||
                      (s->k == K18_SINT && (int64_t)s->v <= INT32_MAX && (int64_t)s->v >= INT32_MIN))) {
         *out = (uint32_t)s->v;
         return true;
      }
      return false;
   }
   bool lit = false;
   air_k18_value(t, v, &lit);
   if (lit)
      return false;   /* a disabled argument's zero, a literal of the structure fold: not read here */
   if (L.LLVMIsAConstantInt(v)) {
      *out = w == 1 ? (uint32_t)(L.LLVMConstIntGetZExtValue(v) & 1) : (uint32_t)L.LLVMConstIntGetZExtValue(v);
      return true;
   }
   struct hash_entry *he = _mesa_hash_table_search(e->vals, v);
   if (he) {
      *out = K21_DEC(he->data);
      return true;
   }
   if (L.LLVMIsAArgument(v)) {
      /* a spliced caller's parameter: its call's argument (the helper's own are in vals where they are known) */
      LLVMValueRef u = NULL;
      unsigned ui = 0;
      return depth < 16 && air_k21_arg(e, v, &u, &ui) && air_k21_operand(e, u, ui, out, depth + 1);
   }
   if (!L.LLVMIsAInstruction(v) || L.LLVMGetBasicBlockParent(L.LLVMGetInstructionParent(v)) == e->f->fn ||
       !air_k18_live_block(t, L.LLVMGetInstructionParent(v)))
      return false;   /* a global, an undef; a value of the helper the fold does not know */
   if (L.LLVMGetInstructionOpcode(v) == OP_EXTRACTVALUE) {
      /* an extract a spliced caller's splice elided: the object it stands for */
      LLVMValueRef u = NULL;
      unsigned ui = 0;
      return depth < 16 && air_k21_resolve(e, v, &u, &ui, depth + 1) && air_k21_operand(e, u, ui, out, depth + 1);
   }
   /* a value of the caller: the same function as the spliced helper's blocks, the same forward_eval */
   he = _mesa_hash_table_search(e->outer, v);
   if (he) {
      *out = K21_DEC(he->data);
      return ((uintptr_t)he->data & 1) != 0;
   }
   const bool known = depth < 16 && air_k21_transfer(e, v, out, depth + 1);
   _mesa_hash_table_insert(e->outer, v, known ? K21_ENC(*out) : (void *)(uintptr_t)2);
   return known;
}

/* operand oi of `user` (a use air_fc_specialize rewrote is not the translator's: no constant) */
static bool
air_k21_operand(struct k21_eval *e, LLVMValueRef user, unsigned oi, uint32_t *out, unsigned depth)
{
   LLVMValueRef v = L.LLVMGetOperand(user, oi);
   if (!v || air_k18_defuse(e->t, user, oi))
      return false;
   return air_k21_const(e, v, out, depth);
}

/* forward_eval's rules (constfold/eval.rs) on the forms the emitter gives these instructions: OpIEqual, OpINotEqual,
 * OpU* (ucmp_fold: against a constant 0 on the side that decides it, the other operand does not matter), OpS* (scmp_fold
 * at the operands' 32 bits), OpBitwiseAnd/Or/Xor, OpLogicalAnd/Or, OpShiftRightLogical, OpIAdd/OpISub/OpIMul masked to
 * the result's 32 bits, OpSelect on a constant condition (of 32-bit values or of booleans). What has no rule there
 * (xor of booleans is OpLogicalNotEqual, shl, the other conversions) or was not looked at (other widths) is no
 * constant. A phi and an extractvalue are the caller of this's to read. */
static bool
air_k21_transfer(struct k21_eval *e, LLVMValueRef ins, uint32_t *out, unsigned depth)
{
   LLVMTypeRef ty = L.LLVMTypeOf(ins);
   if (L.LLVMGetTypeKind(ty) != TY_INTEGER)
      return false;
   const unsigned w = L.LLVMGetIntTypeWidth(ty);
   if (w != 32 && w != 1)
      return false;
   uint32_t x = 0, y = 0;
   const int op = L.LLVMGetInstructionOpcode(ins);
   switch (op) {
   case OP_ICMP: {
      LLVMTypeRef ot = L.LLVMTypeOf(L.LLVMGetOperand(ins, 0));
      if (L.LLVMGetTypeKind(ot) != TY_INTEGER || L.LLVMGetIntTypeWidth(ot) != 32)
         return false;
      const bool kx = air_k21_operand(e, ins, 0, &x, depth), ky = air_k21_operand(e, ins, 1, &y, depth);
      const bool both = kx && ky;
      switch (L.LLVMGetICmpPredicate(ins)) {
      case ICMP_EQ: *out = x == y; return both;
      case ICMP_NE: *out = x != y; return both;
      case ICMP_ULT: *out = both && x < y; return both || (ky && !y);
      case ICMP_UGT: *out = both && x > y; return both || (kx && !x);
      case ICMP_ULE: *out = !both || x <= y; return both || (kx && !x);
      case ICMP_UGE: *out = !both || x >= y; return both || (ky && !y);
      case ICMP_SLT: *out = (int32_t)x < (int32_t)y; return both;
      case ICMP_SGT: *out = (int32_t)x > (int32_t)y; return both;
      case ICMP_SLE: *out = (int32_t)x <= (int32_t)y; return both;
      case ICMP_SGE: *out = (int32_t)x >= (int32_t)y; return both;
      default: return false;
      }
   }
   case OP_AND:
   case OP_OR:
   case OP_XOR:
      if ((w == 1 && op == OP_XOR) || !air_k21_operand(e, ins, 0, &x, depth) || !air_k21_operand(e, ins, 1, &y, depth))
         return false;
      *out = op == OP_AND ? x & y : op == OP_OR ? x | y : x ^ y;
      return true;
   case OP_LSHR:
   case OP_ADD:
   case OP_SUB:
   case OP_MUL:
      if (w != 32 || !air_k21_operand(e, ins, 0, &x, depth) || !air_k21_operand(e, ins, 1, &y, depth))
         return false;
      *out = op == OP_LSHR ? (y < 32 ? x >> y : 0) : op == OP_ADD ? x + y : op == OP_SUB ? x - y : x * y;
      return true;
   case OP_SELECT: {
      /* a select of 32-bit values or of booleans (emit_select_resolved: an OpSelect either way, its condition a
       * scalar boolean): on a constant condition the arm's value, as forward_eval's OpSelect */
      LLVMTypeRef ct = L.LLVMTypeOf(L.LLVMGetOperand(ins, 0));
      if (L.LLVMGetTypeKind(ct) != TY_INTEGER || L.LLVMGetIntTypeWidth(ct) != 1 || !air_k21_operand(e, ins, 0, &x, depth))
         return false;
      return air_k21_operand(e, ins, x ? 1 : 2, out, depth);
   }
   case OP_ZEXT:
   case OP_SEXT: {
      LLVMTypeRef st = L.LLVMTypeOf(L.LLVMGetOperand(ins, 0));
      if (w != 32 || L.LLVMGetTypeKind(st) != TY_INTEGER || L.LLVMGetIntTypeWidth(st) != 1 ||
          !air_k21_operand(e, ins, 0, &x, depth))
         return false;
      *out = x ? (op == OP_ZEXT ? 1u : 0xffffffffu) : 0;
      return true;
   }
   default:
      return false;
   }
}

/* The caller's value a value of the helper is once it is spliced: a parameter's argument, or the object an
 * OpCompositeExtract of one is elided to (inline_one_call: resolve_inserted_object down the argument's
 * OpCompositeInsert chain, an insertvalue's inserted value where the paths are equal, into it where the insert's path
 * is a prefix, else on to the aggregate it was inserted into; anything else in the chain and the extract stays).
 * Round 21: the same for a function e's chain splices before the helper (the helper's call in it is spliced with
 * that function's parameters remapped to its call's arguments and its elided extracts to their objects): a parameter
 * of such a function, met as the helper's argument or in an insert chain, is its call's argument, an extract of it
 * the object it was elided to. An extract in the entry stays one. *user and *oi: where that value is an operand.
 * NULL where it stays a value of its function. */
static LLVMValueRef
air_k21_resolve(struct k21_eval *e, LLVMValueRef v, LLVMValueRef *user, unsigned *oi, unsigned depth)
{
   const struct air_tr *t = e->t;
   if (depth > 8 || air_k18_sub(t, v))
      return NULL;
   if (L.LLVMIsAArgument(v))
      return air_k21_arg(e, v, user, oi);
   if (!L.LLVMIsAInstruction(v) || L.LLVMGetInstructionOpcode(v) != OP_EXTRACTVALUE ||
       !air_k21_spliced(e, air_k21_fn_of(v)) || air_k18_defuse(t, v, 0))
      return NULL;
   LLVMValueRef u = NULL;
   unsigned ui = 0;
   LLVMValueRef agg = air_k21_resolve(e, L.LLVMGetOperand(v, 0), &u, &ui, depth + 1);
   const unsigned *path = L.LLVMGetIndices(v);
   unsigned np = L.LLVMGetNumIndices(v);
   for (unsigned guard = 0; agg && guard < 256; guard++) {
      if (air_k18_defuse(t, u, ui) || air_k18_sub(t, agg))
         return NULL;
      if (L.LLVMIsAArgument(agg) || (L.LLVMIsAInstruction(agg) && L.LLVMGetInstructionOpcode(agg) == OP_EXTRACTVALUE)) {
         /* a spliced function's parameter or elided extract in the chain: what the splice left there */
         agg = air_k21_resolve(e, agg, &u, &ui, depth + 1);
         continue;
      }
      if (!L.LLVMIsAInstruction(agg) || L.LLVMGetInstructionOpcode(agg) != OP_INSERTVALUE ||
          !air_k18_live_block(t, L.LLVMGetInstructionParent(agg)))
         return NULL;
      const unsigned *ip = L.LLVMGetIndices(agg);
      const unsigned ni = L.LLVMGetNumIndices(agg);
      const bool prefix = ni <= np && !memcmp(ip, path, ni * sizeof *ip);
      u = agg;
      if (prefix && ni == np) {
         *user = agg;
         *oi = 1;
         return L.LLVMGetOperand(agg, 1);
      }
      ui = prefix ? 1 : 0;
      if (prefix) {
         path += ni;
         np -= ni;
      }
      agg = L.LLVMGetOperand(agg, ui);
   }
   return NULL;
}

/* The helper spliced at `call`: whether the fold leaves its blocks a straight line. Rounds as
 * prune_constant_branches_impl's: the values over the blocks and the phi incomings left, the branches on a constant
 * folded (a ladder's rungs: the case the selector equals, else the default), the blocks no longer reached dropped.
 * Round 21 (on the Mac): or a line with selections left on values the fold does not know, each one a triangle or a
 * diamond of its own (air_k21_selection): its block's conditional branch keeps the merge infer_branch_merges gives
 * it on the helper's graph (the branch's two targets exit to one block, or one target exits to the other: the first
 * arms of that match, which read nothing else; no block outside the selection enters it or its merge, so
 * has_unrepairable_external_predecessor_to_branch_body and branch_merge_path_has_unrepairable_external_entry keep it,
 * and no other header of the helper can take that merge: every path to it passes the selection's block), emitted
 * before the branch (emit_branch), kept by the fold (fold_branches drops only a folded branch's merge,
 * prune_unreachable only one whose block is gone): an owned header, nested in the spliced line. The translator's
 * construction selects nothing for it (construct_cfg_functions_module: no unowned header, no back edge). */
/* block i of f a selection of its own on the helper's graph (the unfolded one infer_branch_merges reads): a
 * conditional branch whose targets are a block x that only i enters, which branches to the other target m, entered only
 * by i and x (a triangle), or two blocks that only i enters, which both branch to m, entered only by those two (a
 * diamond) */
static bool
air_k21_selection(const struct k21_fn *f, const unsigned *npred, unsigned i)
{
   if (f->kind[i] != K21_COND || f->nsucc[i] != 2)
      return false;
   const unsigned a = f->succ[f->first[i]], c = f->succ[f->first[i] + 1];
   if (a == c)
      return false;
   for (unsigned k = 0; k < 2; k++) {
      const unsigned x = k ? c : a, m = k ? a : c;
      if (f->kind[x] == K21_BR && npred[x] == 1 && f->succ[f->first[x]] == m && npred[m] == 2)
         return true;   /* a triangle: m's two entries are i and x */
   }
   return f->kind[a] == K21_BR && f->kind[c] == K21_BR && npred[a] == 1 && npred[c] == 1 &&
          f->succ[f->first[a]] == f->succ[f->first[c]] && npred[f->succ[f->first[a]]] == 2;
}

static bool
air_k21_folds(struct air_tr *t, const struct k21_fn *f, LLVMValueRef call, const LLVMValueRef *up, unsigned nup,
              LLVMValueRef entry)
{
   struct k21_eval e = { t, f, call, up, nup, entry, _mesa_pointer_hash_table_create(t->mem),
                         _mesa_pointer_hash_table_create(t->mem) };
   const unsigned n = f->n;
   int *to = rzalloc_array(t->mem, int, n);   /* the block a folded branch goes to, -1 while it is not folded */
   bool *alive = rzalloc_array(t->mem, bool, n);
   for (unsigned i = 0; i < n; i++)
      to[i] = -1;
   for (unsigned round = 0; round <= n; round++) {
      memset(alive, 0, n * sizeof *alive);
      alive[0] = true;
      for (unsigned i = 0; i < n; i++) {
         if (!alive[i])
            continue;
         if (to[i] >= 0)
            alive[to[i]] = true;
         else
            for (unsigned k = 0; k < f->nsucc[i]; k++)
               alive[f->succ[f->first[i] + k]] = true;
      }
      _mesa_hash_table_clear(e.vals, NULL);
      for (unsigned i = 0; i < L.LLVMCountParams(f->fn) && i < L.LLVMGetNumArgOperands(call); i++) {
         uint32_t x;
         if (air_k21_operand(&e, call, i, &x, 0))
            _mesa_hash_table_insert(e.vals, L.LLVMGetParam(f->fn, i), K21_ENC(x));
      }
      for (unsigned i = 0; i < n; i++) {
         if (!alive[i])
            continue;
         for (LLVMValueRef ins = L.LLVMGetFirstInstruction(f->bb[i]); ins && ins != f->term[i]; ins = L.LLVMGetNextInstruction(ins)) {
            LLVMTypeRef ty = L.LLVMTypeOf(ins);
            if (L.LLVMGetTypeKind(ty) != TY_INTEGER || (L.LLVMGetIntTypeWidth(ty) != 32 && L.LLVMGetIntTypeWidth(ty) != 1))
               continue;
            const int op = L.LLVMGetInstructionOpcode(ins);
            uint32_t x = 0;
            bool known = false;
            if (op == OP_PHI) {
               /* the incomings prune_unreachable leaves (the blocks that still branch here): one constant */
               bool any = false, same = true;
               for (unsigned k = 0; same && k < L.LLVMCountIncoming(ins); k++) {
                  LLVMBasicBlockRef from = L.LLVMGetIncomingBlock(ins, k);
                  struct hash_entry *he = _mesa_hash_table_search(f->index, from);
                  if (!he || !air_k18_incoming(t, from, f->bb[i]))
                     continue;   /* an edge the function-constant folding dropped */
                  const unsigned p = (unsigned)(uintptr_t)he->data - 1;
                  bool edge = false;
                  for (unsigned s = 0; s < f->nsucc[p]; s++)
                     edge |= f->succ[f->first[p] + s] == i;
                  if (!alive[p] || !edge || (to[p] >= 0 && (unsigned)to[p] != i))
                     continue;
                  uint32_t y;
                  same = air_k21_operand(&e, ins, k, &y, 0) && (!any || y == x);
                  x = y;
                  any = true;
               }
               known = any && same;
            } else if (op == OP_EXTRACTVALUE) {
               LLVMValueRef u = NULL;
               unsigned ui = 0;
               known = air_k21_resolve(&e, ins, &u, &ui, 0) && air_k21_operand(&e, u, ui, &x, 0);
            } else {
               known = air_k21_transfer(&e, ins, &x, 0);
            }
            if (known)
               _mesa_hash_table_insert(e.vals, ins, K21_ENC(x));
         }
      }
      bool changed = false;
      for (unsigned i = 0; i < n; i++) {
         uint32_t x;
         if (!alive[i] || to[i] >= 0 || (f->kind[i] != K21_COND && !(f->kind[i] == K21_SWITCH && f->ladder[i])) ||
             !air_k21_operand(&e, f->term[i], 0, &x, 0))
            continue;
         if (f->kind[i] == K21_COND) {
            to[i] = (int)f->succ[f->first[i] + (x ? 0 : 1)];
         } else {
            to[i] = (int)f->succ[f->first[i]];
            for (unsigned k = 1; k < f->nsucc[i]; k++)
               if ((uint32_t)L.LLVMConstIntGetZExtValue(L.LLVMGetOperand(f->term[i], 2 * k)) == x)
                  to[i] = (int)f->succ[f->first[i] + k];
         }
         changed = true;
      }
      if (!changed)
         break;
   }
   unsigned *npred = rzalloc_array(t->mem, unsigned, n);
   for (unsigned i = 0; i < n; i++)
      for (unsigned k = 0; k < f->nsucc[i]; k++)
         npred[f->succ[f->first[i] + k]]++;
   for (unsigned i = 0; i < n; i++) {
      if (!alive[i] || to[i] >= 0 || f->nsucc[i] < 2 || air_k21_selection(f, npred, i))
         continue;
      /* the debug line's why: the first block left branching (no selection of its own), and what its branch reads */
      LLVMValueRef c = L.LLVMGetOperand(f->term[i], 0);
      const char *what = !c ? "nothing" : L.LLVMIsAArgument(c) ? "a parameter" : L.LLVMIsAConstantInt(c) ? "a literal" :
                         !L.LLVMIsAInstruction(c) ? "another value" :
                         ralloc_asprintf(t->mem, "an instruction of opcode %u", (unsigned)L.LLVMGetInstructionOpcode(c));
      t->k21_why = ralloc_asprintf(t->mem, "block %u of %u, a %s on %s%s", i, n,
                                   f->kind[i] == K21_SWITCH ? "switch" : "branch", what, nup ? ", through a caller" : "");
      return false;
   }
   return true;
}

/* air_k21_folds at every chain of calls that splices `call` into the entry: `call` itself where its function is the
 * entry, else each call of its function (a helper with branches, spliced first) in a block the folding keeps, and so
 * on up. False where one does not fold, or the chains are not read here: a use of a function that is no call of it,
 * no live call, more than 8 deep or 64 chains in all. */
static bool
air_k21_folds_up(struct air_tr *t, const struct k21_fn *f, LLVMValueRef call, LLVMValueRef entry, LLVMValueRef *up,
                 unsigned nup, unsigned *budget)
{
   LLVMValueRef in = air_k21_fn_of(nup ? up[nup - 1] : call);
   if (in == entry)
      return air_k21_folds(t, f, call, up, nup, entry);
   if (nup >= 8 || !*budget)
      return false;
   bool any = false;
   for (LLVMUseRef u = L.LLVMGetFirstUse(in); u; u = L.LLVMGetNextUse(u)) {
      LLVMValueRef user = L.LLVMGetUser(u);
      if (!L.LLVMIsAInstruction(user) || L.LLVMGetInstructionOpcode(user) != OP_CALL || L.LLVMGetCalledValue(user) != in)
         return false;
      if (!air_k18_live_fn(t, air_k21_fn_of(user)) || !air_k18_live_block(t, L.LLVMGetInstructionParent(user)))
         continue;
      if (!--*budget)
         return false;
      up[nup] = user;
      if (!air_k21_folds_up(t, f, call, entry, up, nup + 1, budget))
         return false;
      any = true;
   }
   return any;
}

/* The translator's value of an argument's gate (the node after "air.function_constant"): its global's value in
 * static_init_int_global_values over the specialized text, which specialize_function_constant_metadata reads (0: the
 * argument disabled, otherwise unwrapped); -1 where it has none (the gate kept), -2 where that is not known here (no
 * constants given: the text is not specialized, or it cannot be read as the translator does) */
static int
air_k18_gate(struct air_tr *t, LLVMValueRef node)
{
   if (!node || !L.LLVMIsAMDNode(node))
      return -2;
   LLVMValueRef *ops;
   unsigned n = air_md_operands(node, &ops, t->mem);
   for (unsigned i = 0; i < n; i++) {
      LLVMValueRef v = ops[i];
      while (v && L.LLVMIsAConstantExpr(v))
         v = L.LLVMGetOperand(v, 0);
      if (!v || !L.LLVMIsAGlobalVariable(v))
         continue;
      size_t len = 0;
      const char *name = air_name(v, &len);
      for (size_t k = 0; k < len; k++)
         if (!air_k18_sym(name[k]))
            return -2;
      if (!len || (name[0] >= '0' && name[0] <= '9'))
         return -2;
      return air_tx_gate(t, ralloc_asprintf(t->mem, "@%.*s", (int)len, name));
   }
   return -2;
}

/* The value of the global a function-constant gate {global, ...} names, as the translator's reflection knows it: 1 or
 * 0, -1 when not known */
static int
air_rf_gate_value(struct air_tr *t, LLVMValueRef gate)
{
   struct air_rf_node g = air_rf_node(t, gate);
   for (unsigned i = 0; i < g.n; i++) {
      LLVMValueRef v = g.ops[i];
      while (v && L.LLVMIsAConstantExpr(v))
         v = L.LLVMGetOperand(v, 0);
      if (!v || !L.LLVMIsAGlobalVariable(v))
         continue;
      LLVMValueRef init = L.LLVMIsGlobalConstant(v) && !L.LLVMIsExternallyInitialized(v) ? L.LLVMGetInitializer(v) : NULL;
      /* the function's own value: LLVM ran its static initializers on the given constants (air_fc_specialize) */
      const int own = init && L.LLVMIsAConstantInt(init) ? L.LLVMConstIntGetZExtValue(init) != 0 : -1;
      /* Round 13: the translator's reflection's value (air_tx_gate). Where it knows the value and the function's is
       * another (or not known), the translator's reflection is asked for. Where it does not know it (a value through a
       * phi, a call it does not read), its reflection keeps the gate, as this one then does (-1), whatever the value
       * the function computes: the translator's module computes that value at its entry as this frontend's shader
       * does, so the two read the argument alike. */
      size_t len = 0;
      const char *name = air_name(v, &len);
      bool plain = len > 0 && !(name[0] >= '0' && name[0] <= '9');
      for (size_t k = 0; plain && k < len; k++)
         plain = (name[k] >= 'a' && name[k] <= 'z') || (name[k] >= 'A' && name[k] <= 'Z') ||
                 (name[k] >= '0' && name[k] <= '9') || name[k] == '-' || name[k] == '$' || name[k] == '.' || name[k] == '_';
      char *key = plain ? ralloc_asprintf(t->mem, "@%.*s", (int)len, name) : NULL;
      const int tr = key ? air_tx_gate(t, key) : -2;
      if (tr >= 0 && tr == own)
         return tr;
      if (tr == -1)
         return -1;
      if (tr == -2) {
         /* the text cannot be read as the translator reads it: as before round 13, the function's own value, and no
          * reflection where the translator's evaluation of it may differ */
         uint32_t index;
         if (own >= 0 && !air_fc_index(v, &index) && t->rf_init_inexact)
            t->rf_computed_gate = true;
         return own;
      }
      if (getenv("NVMTL_AIR_NIR_DEBUG"))
         fprintf(stderr, "air-nir: gate %s: the function's value %d, the translator's reflection's %d\n", key, own, tr);
      t->rf_computed_gate = true;
      return own;
   }
   return -1;
}

/* The node's role strings (the air.* strings, without "air.") as the translator's function-constant specialization
 * leaves them (meta::specialize_function_constant_metadata): a gate known true is taken out, one known false makes
 * the first "function_constant_disabled". *gated: the first is still "function_constant" (a gate not known). */
static unsigned
air_rf_roles(struct air_tr *t, const struct air_rf_node *x, const char **roles, unsigned max)
{
   unsigned n = 0;
   int first_at = -1;
   for (unsigned i = 0; i < x->n && n < max; i++) {
      const char *s = air_md_string(x->ops[i]);
      if (s && !strncmp(s, "air.", 4)) {
         if (!n)
            first_at = (int)i;
         roles[n++] = s + 4;
      }
   }
   if (n && !strcmp(roles[0], "function_constant") && t->rf_rewrite) {
      int v = first_at >= 0 && (unsigned)first_at + 1 < x->n ? air_rf_gate_value(t, x->ops[first_at + 1]) : -1;
      if (v == 1) {
         memmove(roles, roles + 1, (n - 1) * sizeof *roles);
         n--;
      } else if (v == 0) {
         roles[0] = "function_constant_disabled";
      }
   }
   return n;
}

/* meta::primary_role: the first role that is not "function_constant" */
static const char *
air_rf_primary(const char **roles, unsigned n)
{
   for (unsigned i = 0; i < n; i++) {
      if (strcmp(roles[i], "function_constant"))
         return roles[i];
   }
   return NULL;
}

/* the first operand after air.location_index (the slot) and the one after it (an array's count); a global is the
 * value the static initializer left in it. 1: a literal or a known global, 0: none, -1: a global not known */
static int
air_rf_location(struct air_tr *t, const struct air_rf_node *x, uint32_t *slot, uint32_t *count)
{
   int k = air_rf_find(x, "air.location_index");
   *count = 0;
   if (k < 0 || (unsigned)k + 1 >= x->n)
      return 0;
   if ((unsigned)k + 2 < x->n)
      air_rf_i32(x->ops[k + 2], count);
   if (air_rf_i32(x->ops[k + 1], slot))
      return 1;
   LLVMValueRef g = x->ops[k + 1];
   while (g && L.LLVMIsAConstantExpr(g))
      g = L.LLVMGetOperand(g, 0);
   if (!g || !L.LLVMIsAGlobalVariable(g))
      return 0;
   LLVMValueRef init = L.LLVMIsGlobalConstant(g) && !L.LLVMIsExternallyInitialized(g) ? L.LLVMGetInitializer(g) : NULL;
   if (!init || !L.LLVMIsAConstantInt(init))
      return -1;
   *slot = (uint32_t)L.LLVMConstIntGetZExtValue(init);
   return 1;
}

/* meta::declared_slot for air.location_index: the slot, or the fallback */
static uint32_t
air_rf_slot(struct air_tr *t, const struct air_rf_node *x, uint32_t fallback, bool *global)
{
   uint32_t slot = fallback, count;
   int k = air_rf_find(x, "air.location_index");
   *global = k >= 0 && (unsigned)k + 1 < x->n && !L.LLVMIsAConstantInt(x->ops[k + 1]);
   if (air_rf_location(t, x, &slot, &count) <= 0)
      slot = fallback;
   return slot;
}

/* ---- JSON ---- */

static void
air_rf_jstr(char **j, const char *s)
{
   if (!s) {
      ralloc_strcat(j, "null");
      return;
   }
   ralloc_strcat(j, "\"");
   for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
      if (*p == '"' || *p == '\\')
         ralloc_asprintf_append(j, "\\%c", *p);
      else if (*p < 0x20)
         ralloc_asprintf_append(j, "\\u%04x", *p);
      else
         ralloc_asprintf_append(j, "%c", *p);
   }
   ralloc_strcat(j, "\"");
}

static void
air_rf_jopt(char **j, bool have, uint32_t v)
{
   if (have)
      ralloc_asprintf_append(j, "%u", v);
   else
      ralloc_strcat(j, "null");
}

/* ---- types (meta::types): a buffer's type_layout from its air.struct_type_info ---- */

static const char *const air_rf_scalars[][2] = {
   { "ulong", "ULong" }, { "long", "SLong" }, { "ushort", "UShort" }, { "short", "SShort" }, { "uchar", "UChar" },
   { "char", "UChar" }, { "float", "Float" }, { "half", "Half" }, { "uint", "UInt" }, { "int", "SInt" },
   { "bool", "Bool" },
};

/* meta::primitive_air_type_from_name as JSON into *j; false when the name is no primitive */
static bool
air_rf_primitive(char **j, const char *name)
{
   while (*name == ' ' || *name == '\t' || *name == '\n')
      name++;
   size_t len = strlen(name);
   while (len && (name[len - 1] == ' ' || name[len - 1] == '\t' || name[len - 1] == '\n'))
      len--;
   char raw[128];
   if (len >= sizeof raw)
      return false;
   memcpy(raw, name, len);
   raw[len] = 0;
   const char *n = raw;
   bool packed = false;
   if (!strncmp(n, "packed_", 7)) {
      n += 7;
      packed = true;
   }
   for (unsigned i = 0; i < ARRAY_SIZE(air_rf_scalars); i++) {
      size_t b = strlen(air_rf_scalars[i][0]);
      if (strncmp(n, air_rf_scalars[i][0], b))
         continue;
      const char *rest = n + b, *scalar = air_rf_scalars[i][1];
      if (!*rest) {
         ralloc_asprintf_append(j, "{\"Scalar\":\"%s\"}", scalar);
         return true;
      }
      const char *x = strchr(rest, 'x');
      if (x) {
         /* "CxR": both parse as u32 after trimming */
         char a[32], c[32];
         size_t la = (size_t)(x - rest);
         if (la >= sizeof a || strlen(x + 1) >= sizeof c)
            return false;
         memcpy(a, rest, la);
         a[la] = 0;
         strcpy(c, x + 1);
         char *e1, *e2;
         unsigned long cols = strtoul(a, &e1, 10), rows = strtoul(c, &e2, 10);
         if (e1 == a || *e1 || e2 == c || *e2 || a[0] == '-' || a[0] == '+' || c[0] == '-' || c[0] == '+')
            return false;
         ralloc_asprintf_append(j, "{\"Matrix\":{\"scalar\":\"%s\",\"cols\":%lu,\"rows\":%lu}}", scalar, cols, rows);
         return true;
      }
      char *e;
      if (*rest < '0' || *rest > '9')
         return false;
      unsigned long lanes = strtoul(rest, &e, 10);
      if (*e)
         return false;
      if (lanes >= 1 && packed)
         ralloc_asprintf_append(j, "{\"PackedVec\":{\"scalar\":\"%s\",\"lanes\":%lu}}", scalar, lanes);
      else if (lanes >= 2)
         ralloc_asprintf_append(j, "{\"Vec\":{\"scalar\":\"%s\",\"lanes\":%lu}}", scalar, lanes);
      else
         return false;
      return true;
   }
   return false;
}

/* meta::storage_air_type_for_size */
static void
air_rf_storage(char **j, uint32_t size)
{
   switch (size) {
   case 0:
   case 4: ralloc_strcat(j, "{\"Scalar\":\"UInt\"}"); return;
   case 1: ralloc_strcat(j, "{\"Scalar\":\"UChar\"}"); return;
   case 2: ralloc_strcat(j, "{\"Scalar\":\"UShort\"}"); return;
   case 8: ralloc_strcat(j, "{\"Scalar\":\"ULong\"}"); return;
   default:
      if (size % 4 == 0)
         ralloc_asprintf_append(j, "{\"Array\":{\"elem\":{\"Scalar\":\"UInt\"},\"len\":%u}}", size / 4);
      else
         ralloc_asprintf_append(j, "{\"Array\":{\"elem\":{\"Scalar\":\"UChar\"},\"len\":%u}}", size);
   }
}

/* meta::types::tokenize: an i32 that is a u32 is an Int, a string a Str (as far as its first comma: the translator
 * splits the node's text at every comma), a node a Ref; anything else is no token */
enum air_rf_tok_kind { AIR_RF_INT, AIR_RF_STR, AIR_RF_REF };
struct air_rf_tok {
   enum air_rf_tok_kind kind;
   uint32_t i;
   const char *s;
   LLVMValueRef ref;
};

static unsigned
air_rf_tokens(struct air_tr *t, LLVMValueRef node, struct air_rf_tok **out)
{
   struct air_rf_node x = air_rf_node(t, node);
   struct air_rf_tok *tk = rzalloc_array(t->mem, struct air_rf_tok, x.n + 1);
   unsigned n = 0;
   for (unsigned i = 0; i < x.n; i++) {
      LLVMValueRef v = x.ops[i];
      const char *s = air_md_string(v);
      if (s) {
         const char *c = strchr(s, ',');
         tk[n].kind = AIR_RF_STR;
         tk[n].s = c ? ralloc_strndup(t->mem, s, (size_t)(c - s)) : s;
         n++;
      } else if (v && L.LLVMIsAMDNode(v)) {
         tk[n].kind = AIR_RF_REF;
         tk[n].ref = v;
         n++;
      } else if (air_rf_i32(v, &tk[n].i)) {
         tk[n].kind = AIR_RF_INT;
         n++;
      }
   }
   *out = tk;
   return n;
}

static bool
air_rf_tok_is(const struct air_rf_tok *tk, unsigned n, unsigned i, enum air_rf_tok_kind k)
{
   return i < n && tk[i].kind == k;
}

/* meta::types::struct_member_starts_at */
static bool
air_rf_member_starts(const struct air_rf_tok *tk, unsigned n, unsigned i)
{
   if (air_rf_tok_is(tk, n, i, AIR_RF_STR) && !strcmp(tk[i].s, "air.struct_type_info") && air_rf_tok_is(tk, n, i + 1, AIR_RF_REF))
      i += 2;
   return air_rf_tok_is(tk, n, i, AIR_RF_INT) && air_rf_tok_is(tk, n, i + 1, AIR_RF_INT) &&
          air_rf_tok_is(tk, n, i + 2, AIR_RF_INT) && air_rf_tok_is(tk, n, i + 3, AIR_RF_STR) &&
          air_rf_tok_is(tk, n, i + 4, AIR_RF_STR);
}

/* whether a node's role strings name a resource other than an indirect constant (meta::types::member_holds_resource_handle) */
static bool
air_rf_resource_handle(struct air_tr *t, LLVMValueRef node)
{
   if (!node)
      return false;
   struct air_rf_node x = air_rf_node(t, node);
   const char *roles[64];
   unsigned n = 0;
   for (unsigned i = 0; i < x.n && n < 64; i++) {
      const char *s = air_md_string(x.ops[i]);
      if (s && !strncmp(s, "air.", 4))
         roles[n++] = s + 4;
   }
   const char *p = air_rf_primary(roles, n);
   return p && strcmp(p, "indirect_constant");
}

/* meta::types::parse_struct_info as JSON into *j; false (nothing written) when the translator's gives None */
static bool
air_rf_struct(struct air_tr *t, char **j, LLVMValueRef node, unsigned depth)
{
   if (depth > 16 || !node || !L.LLVMIsAMDNode(node))
      return false;
   struct air_rf_tok *tk;
   const unsigned n = air_rf_tokens(t, node, &tk);
   struct air_rf_member { uint32_t offset, size, len; const char *name; LLVMValueRef nested, arg; } *m =
      rzalloc_array(t->mem, struct air_rf_member, n + 1);
   unsigned count = 0;
   for (unsigned i = 0; i < n;) {
      LLVMValueRef nested = NULL;
      if (air_rf_tok_is(tk, n, i, AIR_RF_STR) && !strcmp(tk[i].s, "air.struct_type_info") && air_rf_tok_is(tk, n, i + 1, AIR_RF_REF)) {
         nested = tk[i + 1].ref;
         i += 2;
      }
      if (!air_rf_tok_is(tk, n, i, AIR_RF_INT) || !air_rf_tok_is(tk, n, i + 1, AIR_RF_INT) ||
          !air_rf_tok_is(tk, n, i + 2, AIR_RF_INT) || !air_rf_tok_is(tk, n, i + 3, AIR_RF_STR))
         break;
      struct air_rf_member *e = &m[count++];
      e->offset = tk[i].i;
      e->size = tk[i + 1].i;
      e->len = tk[i + 2].i;
      e->name = tk[i + 3].s;
      e->nested = nested;
      i += 5;
      while (i < n && !air_rf_member_starts(tk, n, i)) {
         if (air_rf_tok_is(tk, n, i, AIR_RF_STR) && !strcmp(tk[i].s, "air.indirect_argument") && air_rf_tok_is(tk, n, i + 1, AIR_RF_REF))
            e->arg = tk[i + 1].ref;
         i++;
      }
   }
   if (!count)
      return false;
   for (unsigned k = 0; k + 1 < count; k++) {
      if ((uint64_t)m[k].offset + (uint64_t)m[k].size * MAX2(m[k].len, 1u) > m[k + 1].offset)
         return false;
   }
   ralloc_strcat(j, "{\"Struct\":[");
   for (unsigned k = 0; k < count; k++) {
      ralloc_asprintf_append(j, "%s{\"offset\":%u,\"ty\":", k ? "," : "", m[k].offset);
      if (m[k].len > 0)
         ralloc_strcat(j, "{\"Array\":{\"elem\":");
      char *sub = ralloc_strdup(t->mem, "");
      if (m[k].nested) {
         if (!air_rf_struct(t, &sub, m[k].nested, depth + 1)) {
            sub[0] = 0;
            air_rf_storage(&sub, m[k].size);
         }
      } else if (air_rf_resource_handle(t, m[k].arg) || !air_rf_primitive(&sub, m[k].name)) {
         if (air_rf_resource_handle(t, m[k].arg))
            air_rf_storage(&sub, m[k].size);
         else
            ralloc_asprintf_append(&sub, "{\"Opaque\":{\"size\":%u}}", m[k].size);
      }
      ralloc_strcat(j, sub);
      if (m[k].len > 0)
         ralloc_asprintf_append(j, ",\"len\":%u}}", m[k].len);
      ralloc_strcat(j, "}");
   }
   ralloc_strcat(j, "]}");
   return true;
}

/* ---- textures (meta::textures::texture_shape_from_name) ---- */

struct air_rf_shape {
   const char *dimension, *component, *format;
   bool arrayed, multisampled, writable, array_ref;
   unsigned array_length;        /* array<texture, N>: N (meta::texture_handle_array); 0 for none or an array_ref */
};

static struct air_rf_shape
air_rf_texture_shape(const char *name)
{
   struct air_rf_shape s = { "D2", "Float", NULL, false, false, false, false };
   /* texture_handle_array: array_ref<texture...> or array<texture...> */
   char compact[256];
   size_t c = 0;
   for (const char *p = name; *p && c + 1 < sizeof compact; p++) {
      if (*p != ' ' && *p != '\t' && *p != '\n')
         compact[c++] = *p;
   }
   compact[c] = 0;
   s.array_ref = !strncmp(compact, "array_ref<texture", 17) || !strncmp(compact, "array_ref<depth", 15) ||
                 !strncmp(compact, "array<texture", 13) || !strncmp(compact, "array<depth", 11);
   if (s.array_ref && compact[5] == '<') {
      /* the number after the last ',' before the last '>' */
      const char *gt = strrchr(compact, '>'), *comma = NULL;
      for (const char *p = compact; gt && p < gt; p++)
         if (*p == ',')
            comma = p;
      char *e = NULL;
      unsigned long n = comma ? strtoul(comma + 1, &e, 10) : 0;
      if (comma && e == gt && e > comma + 1 && n <= UINT32_MAX)
         s.array_length = (unsigned)n;
   }
   /* texture_access_from_name: the second field inside the first <...> is write or read_write */
   const char *lt = strchr(name, '<');
   if (lt) {
      const char *gt = strchr(lt + 1, '>');
      size_t inner = gt ? (size_t)(gt - lt - 1) : strlen(lt + 1);
      char buf[128];
      if (inner < sizeof buf) {
         memcpy(buf, lt + 1, inner);
         buf[inner] = 0;
         char *comma = strchr(buf, ',');
         if (comma) {
            char *f = comma + 1, *end = strchr(f, ',');
            if (end)
               *end = 0;
            while (*f == ' ' || *f == '\t')
               f++;
            size_t fl = strlen(f);
            while (fl && (f[fl - 1] == ' ' || f[fl - 1] == '\t'))
               f[--fl] = 0;
            s.writable = !strcmp(f, "write") || !strcmp(f, "read_write");
         }
      }
   }
   const char *shape = name;
   if (s.array_ref) {
      const char *a = strstr(name, "texture");
      if (!a)
         a = strstr(name, "depth");
      if (a)
         shape = a;
   }
   char head[128];
   const char *hl = strchr(shape, '<');
   size_t hn = hl ? (size_t)(hl - shape) : strlen(shape);
   if (hn >= sizeof head)
      hn = sizeof head - 1;
   memcpy(head, shape, hn);
   head[hn] = 0;
   if (strstr(head, "texture_buffer"))
      s.dimension = "Buffer";
   else if (strstr(head, "1d"))
      s.dimension = "D1";
   else if (strstr(head, "3d"))
      s.dimension = "D3";
   else if (strstr(head, "cube"))
      s.dimension = "Cube";
   s.arrayed = hn >= 6 && !strcmp(head + hn - 6, "_array");
   s.multisampled = strstr(head, "_ms") != NULL;
   /* texture_component_from_name: the first word after the first '<' (after a nested '<') */
   const char *r = strchr(shape, '<');
   if (r) {
      r++;
      while (*r == ',' || *r == '>' || *r == ' ' || *r == '\t' || *r == '\n')
         r++;
      char word[64];
      size_t w = 0;
      while (r[w] && r[w] != ',' && r[w] != '>' && r[w] != ' ' && r[w] != '\t' && r[w] != '\n' && w + 1 < sizeof word) {
         word[w] = r[w];
         w++;
      }
      word[w] = 0;
      const char *last = strrchr(word, '<');
      const char *scalar = last ? last + 1 : word;
      if (!strcmp(scalar, "uint") || !strcmp(scalar, "ushort") || !strcmp(scalar, "uchar"))
         s.component = "Uint";
      else if (!strcmp(scalar, "int") || !strcmp(scalar, "short") || !strcmp(scalar, "char"))
         s.component = "Sint";
   }
   if (s.writable) {
      if (!strcmp(s.component, "Float"))
         s.format = strstr(name, "<half") ? "Rgba16f" : strstr(name, "<float") ? "R32f" : "Rgba32f";
      else if (!strcmp(s.component, "Uint"))
         s.format = strstr(name, "<ushort") ? "Rgba16ui" : "Rgba8ui";
      else
         s.format = strstr(name, "<short") ? "Rgba16i" : "Rgba8i";
   }
   return s;
}

/* ---- static samplers (reflect::StaticSamplerState::from_air_words) ---- */

static float
air_rf_half(uint16_t h)
{
   return _mesa_half_to_float(h);
}

static bool
air_rf_sampler_state(char **j, const uint64_t words[2])
{
   const uint64_t w = words[0];
   static const char *const border[] = { "TransparentBlack", "OpaqueBlack", "OpaqueWhite" };
   static const char *const filter[] = { "Nearest", "Linear", "Bicubic" };
   static const char *const mip[] = { "None", "Nearest", "Linear" };
   static const char *const compare[] = { "None", "Less", "LessEqual", "Greater", "GreaterEqual", "Equal", "NotEqual",
                                          "Always", "Never" };
   static const char *const reduction[] = { "WeightedAverage", "Minimum", "Maximum" };
   const unsigned b = (unsigned)((w >> 56) & 3), mf = (unsigned)((w >> 13) & 3), cf = (unsigned)((w >> 16) & 0xf),
                  rd = (unsigned)((w >> 58) & 3), fmin = (unsigned)((w >> 11) & 3), fmag = (unsigned)((w >> 9) & 3);
   if (b > 2 || mf > 2 || cf > 8 || rd > 2 || fmin > 2 || fmag > 2)
      return false;
   const char *addr[3];
   for (unsigned k = 0; k < 3; k++) {
      unsigned a = (unsigned)((w >> (3 * k)) & 7);
      if (a > 3)
         return false;
      addr[k] = a == 0 ? (b ? "ClampToBorder" : "ClampToZero") : a == 1 ? "ClampToEdge" : a == 2 ? "Repeat" : "MirroredRepeat";
   }
   ralloc_asprintf_append(j, "{\"min_filter\":\"%s\",\"mag_filter\":\"%s\",\"mip_filter\":\"%s\",\"address_mode_s\":\"%s\","
                          "\"address_mode_t\":\"%s\",\"address_mode_r\":\"%s\",\"coordinates\":\"%s\",\"compare_function\":\"%s\","
                          "\"max_anisotropy\":%u,\"lod_min_clamp\":%.9g,\"lod_max_clamp\":%.9g,\"border_color\":\"%s\","
                          "\"reduction\":\"%s\",\"lod_bias\":%.9g,\"raw_words\":[%llu,%llu]}",
                          filter[fmin], filter[fmag], mip[mf], addr[0], addr[1], addr[2], ((w >> 15) & 1) ? "Pixel" : "Normalized",
                          compare[cf], (unsigned)((w >> 20) & 0xf) + 1, (double)air_rf_half((uint16_t)((w >> 24) & 0xffff)),
                          (double)air_rf_half((uint16_t)((w >> 40) & 0xffff)), border[b], reduction[rd],
                          (double)air_rf_half((uint16_t)(words[1] & 0xffff)), (unsigned long long)words[0],
                          (unsigned long long)words[1]);
   return true;
}

/* ---- the reflection ---- */

/* The entry's parameters as the module has them before the passes run (the translator reads the text it was given):
 * used, readnone, readonly, writeonly */
static LLVMValueRef
air_rf_entry(struct air_tr *t)
{
   static const char *const lists[] = { "air.kernel", "air.vertex", "air.fragment" };
   LLVMValueRef found = NULL;
   for (unsigned l = 0; l < ARRAY_SIZE(lists); l++) {
      unsigned n = L.LLVMGetNamedMetadataNumOperands(t->module, lists[l]);
      if (!n)
         continue;
      LLVMValueRef *nodes = rzalloc_array(t->mem, LLVMValueRef, n);
      L.LLVMGetNamedMetadataOperands(t->module, lists[l], nodes);
      for (unsigned i = 0; i < n; i++) {
         LLVMValueRef *ops;
         unsigned c = air_md_operands(nodes[i], &ops, t->mem);
         if (c < 3 || !ops[0] || !L.LLVMIsAFunction(ops[0]))
            continue;
         if (t->req->entry && strcmp(air_name(ops[0], NULL), t->req->entry))
            continue;
         if (found)
            return NULL;
         found = ops[0];
      }
   }
   return found;
}

/* meta::embedded::body_uses_texture_intrinsic: the module names an image intrinsic (air_intrinsics::air_image_intrinsic),
 * declared or called, as the text the translator reads does */
static bool
air_ab_texcalls(struct air_tr *t)
{
   static const char *const prefixes[] = {
      "air.fence_texture", "air.sample_texture", "air.sample_depth", "air.sample_compare_depth", "air.gather_texture",
      "air.gather_depth", "air.gather_compare_depth", "air.read_texture", "air.read_depth", "air.write_texture",
      "air.atomic_fetch_max_explicit_texture_", "air.write_imageblock_slice_to_texture", "air.get_width_texture",
      "air.get_height_texture", "air.get_depth_texture", "air.get_array_size_texture", "air.get_width_depth",
      "air.get_height_depth", "air.get_depth_depth", "air.get_num_mip_levels_texture", "air.get_num_mip_levels_depth",
      "air.get_num_samples_texture", "air.is_null_texture", "air.get_null_texture",
   };
   for (LLVMValueRef f = L.LLVMGetFirstFunction(t->module); f; f = L.LLVMGetNextFunction(f)) {
      const char *name = air_name(f, NULL);
      if (!strcmp(name, "air.get_num_samples_depth_2d_ms") || !strcmp(name, "air.get_num_samples_depth_2d_ms_array") ||
          !strcmp(name, "air.calculate_unclamped_lod_texture_2d") || !strcmp(name, "air.calculate_clamped_lod_texture_2d") ||
          (air_starts(name, "air.atomic_") && strstr(name, "_explicit_texture_")))
         return true;
      for (unsigned i = 0; i < ARRAY_SIZE(prefixes); i++) {
         if (air_starts(name, prefixes[i]))
            return true;
      }
   }
   return false;
}

static void
air_rf_before_passes(struct air_tr *t)
{
   LLVMValueRef f = air_rf_entry(t);
   t->rf_rewrite = false;
   if (air_has_fc_values(t)) {
      for (LLVMValueRef g = L.LLVMGetFirstGlobal(t->module); g && !t->rf_rewrite; g = L.LLVMGetNextGlobal(g)) {
         uint32_t index, size;
         t->rf_rewrite = air_fc_index(g, &index) && air_fc_given(t, index, &size);
      }
   }
   if (!f)
      return;
   const unsigned n = L.LLVMCountParams(f);
   const unsigned kn = L.LLVMGetEnumAttributeKindForName("readnone", 8),
                  ko = L.LLVMGetEnumAttributeKindForName("readonly", 8),
                  kw = L.LLVMGetEnumAttributeKindForName("writeonly", 9);
   t->rf_param = rzalloc_array(t->mem, uint8_t, n + 1);
   t->rf_params = n;
   for (unsigned p = 0; p < n; p++) {
      LLVMValueRef v = L.LLVMGetParam(f, p);
      uint8_t m = L.LLVMGetFirstUse(v) ? AIR_RF_USED : 0;
      if (kn && L.LLVMGetEnumAttributeAtIndex(f, p + 1, kn))
         m |= AIR_RF_READNONE;
      if (ko && L.LLVMGetEnumAttributeAtIndex(f, p + 1, ko))
         m |= AIR_RF_READONLY;
      if (kw && L.LLVMGetEnumAttributeAtIndex(f, p + 1, kw))
         m |= AIR_RF_WRITEONLY;
      t->rf_param[p] = m;
   }
}

/* reflect::ShaderReflection::refine_buffer_access_from_entry */
static const char *
air_rf_refined_access(struct air_tr *t, uint32_t param, const char *access)
{
   if (param >= t->rf_params)
      return access;
   const uint8_t m = t->rf_param[param];
   if (!(m & AIR_RF_USED) || (m & AIR_RF_READNONE))
      return "Unused";
   if (m & AIR_RF_READONLY)
      return "ReadOnly";
   if (m & AIR_RF_WRITEONLY)
      return "WriteOnly";
   return access;
}

struct air_rf_state {
   char *b;              /* the bindings, comma-separated */
   unsigned bindings;
   uint8_t occupied[704]; /* descriptor bindings taken (the band of the static samplers is 160 to 191) */
};

static void
air_rf_binding_head(struct air_rf_state *s, const char *kind, uint32_t metal, bool have_desc, uint32_t binding,
                    uint32_t count, bool have_param, uint32_t param)
{
   ralloc_asprintf_append(&s->b, "%s{\"kind\":\"%s\",\"metal_index\":%u,\"descriptor\":", s->bindings++ ? "," : "", kind, metal);
   if (have_desc) {
      ralloc_asprintf_append(&s->b, "{\"set\":0,\"binding\":%u,\"count\":%u}", binding, count);
      if (binding < ARRAY_SIZE(s->occupied))
         s->occupied[binding] = 1;
   } else
      ralloc_strcat(&s->b, "null");
   ralloc_strcat(&s->b, ",\"param_index\":");
   air_rf_jopt(&s->b, have_param, param);
   ralloc_strcat(&s->b, ",\"stage_input_location\":null");
}

/* a Buffer or ThreadgroupBuffer binding of the argument node x (parameter idx, slot n) */
static void
air_rf_buffer(struct air_tr *t, struct air_rf_state *s, const struct air_rf_node *x, uint32_t idx, uint32_t n,
              bool kernel, LLVMValueRef param)
{
   uint32_t space = 0, size = 0, object = 0;
   bool have_space = air_rf_i32_after(x, "air.address_space", &space);
   if (!have_space && param && L.LLVMGetTypeKind(L.LLVMTypeOf(param)) == TY_POINTER) {
      /* the parameter's pointer type: the translator reads addrspace(N) off the define line */
      space = L.LLVMGetPointerAddressSpace(L.LLVMTypeOf(param));
      have_space = space != 0;
   }
   if (!have_space && kernel) {
      space = 1;
      have_space = true;
   }
   const bool threadgroup = kernel && have_space && space == 3;
   const bool have_size = air_rf_i32_after(x, "air.arg_type_size", &size) || air_rf_i32_after(x, "air.buffer_size", &size);
   const bool have_object = air_rf_i32_after(x, "air.buffer_size", &object);
   const char *type_name = air_rf_string_after(x, "air.arg_type_name");
   air_rf_binding_head(s, threadgroup ? "ThreadgroupBuffer" : "Buffer", n, !threadgroup && n < 32, n, 1, true, idx);
   ralloc_strcat(&s->b, ",\"address_space\":");
   air_rf_jopt(&s->b, have_space, space);
   ralloc_strcat(&s->b, ",\"declared_size\":");
   air_rf_jopt(&s->b, have_size, size);
   if (have_object)
      ralloc_asprintf_append(&s->b, ",\"extent\":{\"Object\":{\"bytes\":%u}}", object);
   else
      ralloc_asprintf_append(&s->b, ",\"extent\":\"%s\"", have_size || type_name ? "Unbounded" : "Unknown");
   ralloc_strcat(&s->b, ",\"footprint\":null,\"type_layout\":");
   int k = air_rf_find(x, "air.struct_type_info");
   if (k < 0 || (unsigned)k + 1 >= x->n || !air_rf_struct(t, &s->b, x->ops[k + 1], 0))
      ralloc_strcat(&s->b, "null");
   ralloc_strcat(&s->b, ",\"type_name\":");
   air_rf_jstr(&s->b, type_name);
   ralloc_strcat(&s->b, ",\"texture_shape\":null,\"embedded_source\":null,\"access\":");
   const char *access = air_rf_declared_access(x);
   if (!access && have_space && space == 2)
      access = "ReadOnly";
   access = air_rf_refined_access(t, idx, access);
   air_rf_jstr(&s->b, access);
   ralloc_strcat(&s->b, ",\"static_sampler\":null}");
}

static void
air_rf_texture(struct air_tr *t, struct air_rf_state *s, const struct air_rf_node *x, uint32_t idx, uint32_t n)
{
   const char *type_name = air_rf_string_after(x, "air.arg_type_name");
   struct air_rf_shape sh = type_name ? air_rf_texture_shape(type_name) : (struct air_rf_shape){ 0 };
   const char *kind = !type_name ? "Texture" : sh.array_ref ? "TextureArray" : sh.writable ? "StorageImage" : "Texture";
   const char *access = type_name && sh.writable ? "Storage" : "Sampled";
   const bool storage = !strcmp(access, "Storage");
   const uint32_t binding = (storage ? 480 : 32) + n;
   /* TextureShape::descriptor_count: N, an array_ref's 128 (TEXTURE_HANDLE_ARRAY_DESCRIPTOR_COUNT), else 1 */
   air_rf_binding_head(s, kind, n, n < 128, binding, sh.array_ref ? (sh.array_length ? sh.array_length : 128) : 1, true, idx);
   ralloc_strcat(&s->b, ",\"address_space\":null,\"declared_size\":null,\"extent\":null,\"footprint\":null,"
                        "\"type_layout\":null,\"type_name\":");
   air_rf_jstr(&s->b, type_name);
   ralloc_strcat(&s->b, ",\"texture_shape\":");
   if (type_name) {
      ralloc_asprintf_append(&s->b, "{\"dimension\":\"%s\",\"arrayed\":%s,\"multisampled\":%s,\"component\":\"%s\","
                             "\"writable\":%s,\"array_ref\":%s,\"array_length\":",
                             sh.dimension, sh.arrayed ? "true" : "false", sh.multisampled ? "true" : "false", sh.component,
                             sh.writable ? "true" : "false", sh.array_ref ? "true" : "false");
      air_rf_jopt(&s->b, sh.array_length != 0, sh.array_length);
      ralloc_strcat(&s->b, ",\"storage_format\":");
      air_rf_jstr(&s->b, sh.format);
      ralloc_strcat(&s->b, "}");
   } else
      ralloc_strcat(&s->b, "null");
   ralloc_asprintf_append(&s->b, ",\"embedded_source\":null,\"access\":\"%s\",\"static_sampler\":null}", access);
}

static void
air_rf_sampler(struct air_tr *t, struct air_rf_state *s, const struct air_rf_node *x, uint32_t idx, uint32_t n)
{
   uint32_t slot, count = 0;
   if (air_rf_location(t, x, &slot, &count) <= 0 || count <= 1)
      count = 1;
   air_rf_binding_head(s, "Sampler", n, n < 32, 160 + n, count, true, idx);
   ralloc_strcat(&s->b, ",\"address_space\":null,\"declared_size\":null,\"extent\":null,\"footprint\":null,"
                        "\"type_layout\":null,\"type_name\":null,\"texture_shape\":null,\"embedded_source\":null,"
                        "\"access\":null,\"static_sampler\":null}");
}

static int
air_rf_loc_cmp(const void *a, const void *b)
{
   const uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
   return x < y ? -1 : x > y;
}

/* The role the translator's parse of the entry's stage gives the argument node x (NULL: none, or a texture a known-false
 * gate leaves out), its parameter index, its slot (meta::declared_slot of air.location_index) and its first role */
static const char *
air_rf_arg_role(struct air_tr *t, const struct air_rf_node *x, uint32_t *idx, uint32_t *slot, const char **first_out)
{
   const bool kernel = t->stage == NVMTL_AIR_NIR_STAGE_KERNEL, vertex = t->stage == NVMTL_AIR_NIR_STAGE_VERTEX;
   bool have_idx = false;
   for (unsigned k = 0; k < x->n && !have_idx; k++)
      have_idx = air_rf_i32(x->ops[k], idx);
   if (!have_idx)
      return NULL;
   const char *roles[64];
   const unsigned nr = air_rf_roles(t, x, roles, ARRAY_SIZE(roles));
   if (!nr)
      return NULL;
   const char *first = roles[0], *primary = air_rf_primary(roles, nr);
   *first_out = first;
   bool global_slot = false;
   *slot = air_rf_slot(t, x, *idx, &global_slot);
   /* the role each stage's parse takes: a kernel's and a vertex function's promote a gated resource (not a buffer),
    * a fragment function's take the primary role of every argument */
   const char *role;
   if (!kernel && !vertex)
      role = primary;
   else if (strcmp(first, "function_constant"))
      role = first;
   else if (primary && (!strcmp(primary, "texture") || !strcmp(primary, "sampler") || !strcmp(primary, "stage_in") ||
                        !strcmp(primary, "imageblock") || !strcmp(primary, "visible_function_table") ||
                        !strcmp(primary, "intersection_function_table") ||
                        (vertex && (!strcmp(primary, "vertex_input") || !strcmp(primary, "patch_input")))))
      role = primary;
   else
      role = first;   /* "function_constant": a gated buffer whose gate is not known is not bound */
   if (!role)
      return NULL;
   /* Round 19: meta::present_gated_buffer_role (a kernel's and a vertex function's parse): a gated buffer whose gate's
    * global the translator's static-initializer values (static_init_int_global_values, air_tx_gate) hold not 0 is a
    * buffer. With no constant given (the translator's text is the AIR's) the gate is the function's own; where the two
    * differ the translator's reflection is asked for (rf_computed_gate) */
   if ((kernel || vertex) && !t->rf_rewrite && !strcmp(role, "function_constant") && primary && !strcmp(primary, "buffer")) {
      LLVMValueRef gv = NULL;
      for (unsigned k = 0; k < x->n && !gv; k++) {
         if (!x->ops[k] || !L.LLVMIsAMDNode(x->ops[k]))
            continue;
         struct air_rf_node gn = air_rf_node(t, x->ops[k]);
         for (unsigned j = 0; j < gn.n && !gv; j++) {
            LLVMValueRef v = gn.ops[j];
            while (v && L.LLVMIsAConstantExpr(v))
               v = L.LLVMGetOperand(v, 0);
            if (v && L.LLVMIsAGlobalVariable(v))
               gv = v;
         }
      }
      if (gv) {
         LLVMValueRef init = L.LLVMIsGlobalConstant(gv) && !L.LLVMIsExternallyInitialized(gv) ? L.LLVMGetInitializer(gv) : NULL;
         const int own = init && L.LLVMIsAConstantInt(init) ? L.LLVMConstIntGetZExtValue(init) != 0 : -1;
         size_t len = 0;
         const char *nm = air_name(gv, &len);
         const int tr = len ? air_tx_gate_unspecialized(t, ralloc_asprintf(t->mem, "@%.*s", (int)len, nm)) : -2;
         if (getenv("NVMTL_AIR_NIR_DEBUG"))
            fprintf(stderr, "air-nir: gated buffer %u (%.*s): the function's value %d, the translator's reflection's %d\n",
                    *idx, (int)len, nm, own, tr);
         if (tr == 1 && own == 1)
            role = "buffer";
         else if (tr == 1 || own == 1)
            t->rf_computed_gate = true;
      }
   }
   /* a texture whose slot a function constant sums and whose gate is known false is absent */
   if (!strcmp(role, "texture") && global_slot && !strcmp(first, "function_constant") && x->n &&
       air_rf_find(x, "air.function_constant") >= 0) {
      int g = air_rf_find(x, "air.function_constant");
      if ((unsigned)g + 1 < x->n && air_rf_gate_value(t, x->ops[g + 1]) == 0)
         return NULL;
   }
   return role;
}

/* ---- argument buffers (meta::embedded) ---- */

/* collect_argument_members: every member of an argument buffer's struct node with its argument node, wrappers (a
 * nested struct with its [[id]]) flattened into their members */
struct air_ab_member {
   uint32_t field_ordinal, field_offset, argument_base, depth, array_len;
   bool in_array_wrapper;
   LLVMValueRef node;
};

static void
air_ab_members(struct air_tr *t, LLVMValueRef sref, uint32_t ordinal, uint32_t offset, uint32_t base, uint32_t depth,
               bool wrapper, struct util_dynarray *out)
{
   if (depth > 8 || !sref || !L.LLVMIsAMDNode(sref))
      return;
   struct air_rf_tok *tk;
   const unsigned n = air_rf_tokens(t, sref, &tk);
   uint32_t field = 0;
   for (unsigned i = 0; i < n;) {
      LLVMValueRef nested = NULL;
      if (air_rf_tok_is(tk, n, i, AIR_RF_STR) && !strcmp(tk[i].s, "air.struct_type_info") && air_rf_tok_is(tk, n, i + 1, AIR_RF_REF)) {
         nested = tk[i + 1].ref;
         i += 2;
      }
      if (!air_rf_tok_is(tk, n, i, AIR_RF_INT) || !air_rf_tok_is(tk, n, i + 1, AIR_RF_INT) ||
          !air_rf_tok_is(tk, n, i + 2, AIR_RF_INT) || !air_rf_tok_is(tk, n, i + 3, AIR_RF_STR))
         break;
      const uint32_t off = tk[i].i, alen = tk[i + 2].i;
      i += 5;
      LLVMValueRef arg = NULL;
      bool have_wid = false;
      uint32_t wid = 0;
      while (i < n && !air_rf_member_starts(tk, n, i)) {
         if (air_rf_tok_is(tk, n, i, AIR_RF_STR) && !strcmp(tk[i].s, "air.indirect_argument")) {
            if (air_rf_tok_is(tk, n, i + 1, AIR_RF_REF))
               arg = tk[i + 1].ref;
            else if (air_rf_tok_is(tk, n, i + 1, AIR_RF_INT)) {
               wid = tk[i + 1].i;
               have_wid = true;
            }
         }
         i++;
      }
      const uint32_t outer = depth == 0 ? field : ordinal;
      if (nested && have_wid) {
         air_ab_members(t, nested, outer, offset + off, base + wid, depth + 1, wrapper || alen != 0, out);
      } else if (arg) {
         struct air_ab_member m = { outer, offset + off, base, depth, alen, wrapper, arg };
         util_dynarray_append(out, m);
      }
      field++;
   }
}

/* role_strings contains role */
static bool
air_ab_role(struct air_tr *t, LLVMValueRef node, const char *role)
{
   struct air_rf_node x = air_rf_node(t, node);
   for (unsigned i = 0; i < x.n; i++) {
      const char *s = air_md_string(x.ops[i]);
      if (s && !strncmp(s, "air.", 4) && !strcmp(s + 4, role))
         return true;
   }
   return false;
}

/* meta::location_index: the literal after air.location_index, else the fallback; and declared_descriptor_count: the
 * literal after it when above 1 */
static uint32_t
air_ab_location(struct air_tr *t, LLVMValueRef node, uint32_t fallback, uint32_t *count)
{
   struct air_rf_node x = air_rf_node(t, node);
   const int k = air_rf_find(&x, "air.location_index");
   uint32_t v = fallback, c = 0;
   if (k >= 0 && (unsigned)k + 1 < x.n && !air_rf_i32(x.ops[k + 1], &v))
      v = fallback;
   if (count) {
      *count = 0;
      if (k >= 0 && (unsigned)k + 2 < x.n && air_rf_i32(x.ops[k + 2], &c) && c > 1)
         *count = c;
   }
   return v;
}

/* expressible_embedded_texture: the member's type name, and the array length a C array gives it */
static bool
air_ab_expressible_texture(struct air_tr *t, const struct air_ab_member *m, const char **type_name, bool *have_len,
                           uint32_t *len, bool *writable)
{
   if (m->in_array_wrapper || !air_ab_role(t, m->node, "texture") ||
       !(air_ab_role(t, m->node, "sample") || air_ab_role(t, m->node, "read") || air_ab_role(t, m->node, "write") ||
         air_ab_role(t, m->node, "read_write")))
      return false;
   struct air_rf_node x = air_rf_node(t, m->node);
   const char *name = air_rf_string_after(&x, "air.arg_type_name");
   if (!name || air_rf_find(&x, "air.arg_type_name") < 0)
      name = "";
   struct air_rf_shape sh = air_rf_texture_shape(name);
   *type_name = name;
   *have_len = sh.array_length != 0;
   *len = sh.array_length;
   if (!*have_len && m->array_len != 0) {
      *have_len = true;
      *len = m->array_len;
   }
   *writable = sh.format != NULL;
   return true;
}

static bool
air_ab_expressible_sampler(struct air_tr *t, const struct air_ab_member *m)
{
   if (m->in_array_wrapper || m->array_len != 0)
      return false;
   struct air_rf_node x = air_rf_node(t, m->node);
   if (air_rf_find(&x, "air.arg_type_name") >= 0) {
      const char *name = air_rf_string_after(&x, "air.arg_type_name");
      if (!name || strcmp(name, "sampler"))
         return false;
   }
   return air_ab_role(t, m->node, "sampler");
}

/* the parameter and the offset known here of a pointer GEPs with constant indices and casts make of a parameter */
static bool
air_ab_const_place(struct air_tr *t, LLVMValueRef p, unsigned *param, uint64_t *off)
{
   uint64_t total = 0;
   for (unsigned d = 0; d < 32 && p; d++) {
      const bool ce = L.LLVMIsAConstantExpr(p) != NULL;
      const int op = ce ? L.LLVMGetConstOpcode(p) : (L.LLVMIsAFunction(p) || L.LLVMIsAGlobalVariable(p)) ? 0 :
                     L.LLVMGetInstructionParent(p) ? L.LLVMGetInstructionOpcode(p) : 0;
      if (op == OP_BITCAST || op == OP_ADDRSPACECAST) {
         p = L.LLVMGetOperand(p, 0);
         continue;
      }
      if (op == OP_GEP) {
         LLVMTypeRef ty = L.LLVMGetGEPSourceElementType(p);
         const unsigned n = (unsigned)L.LLVMGetNumOperands(p);
         for (unsigned i = 1; i < n; i++) {
            LLVMValueRef index = L.LLVMGetOperand(p, i);
            if (!L.LLVMIsAConstantInt(index))
               return false;
            const int64_t v = L.LLVMConstIntGetSExtValue(index);
            if (i == 1) {
               total += (uint64_t)v * air_size(t, ty);
            } else if (L.LLVMGetTypeKind(ty) == TY_STRUCT) {
               total += L.LLVMOffsetOfElement(t->layout, ty, (unsigned)v);
               ty = L.LLVMStructGetTypeAtIndex(ty, (unsigned)v);
            } else if (L.LLVMGetTypeKind(ty) == TY_ARRAY || L.LLVMGetTypeKind(ty) == TY_VECTOR) {
               ty = L.LLVMGetElementType(ty);
               total += (uint64_t)v * air_size(t, ty);
            } else
               return false;
         }
         p = L.LLVMGetOperand(p, 0);
         continue;
      }
      for (unsigned k = 0; k < L.LLVMCountParams(t->function); k++) {
         if (L.LLVMGetParam(t->function, k) == p) {
            *param = k;
            *off = total;
            return true;
         }
      }
      return false;
   }
   return false;
}

/* What meta::embedded finds in the entry's argument buffers (detect_embedded_textures, _samplers, _arguments), with
 * the synthetic indices after the top-level textures' and samplers' slots; then whether every sampler a call reads
 * from memory is an embedded sampler field (the translator's first attempt binds those per draw; one that is not
 * makes it retry with every sampler read through the heap). */
static void
air_ab_detect(struct air_tr *t, LLVMValueRef args_node)
{
   LLVMValueRef *nodes = NULL;
   const unsigned n = args_node && L.LLVMIsAMDNode(args_node) ? air_md_operands(args_node, &nodes, t->mem) : 0;
   struct air_ab_root { uint32_t param, buffer_index; LLVMValueRef sref; } *roots = rzalloc_array(t->mem, struct air_ab_root, n + 1);
   unsigned nroots = 0;
   bool any_tex = false, any_samp = false;
   uint32_t max_tex = 0, max_samp = 0;
   for (unsigned i = 0; i < n; i++) {
      struct air_rf_node x = air_rf_node(t, nodes[i]);
      uint32_t idx, slot;
      const char *first;
      const char *role = air_rf_arg_role(t, &x, &idx, &slot, &first);
      if (!role)
         continue;
      if (!strcmp(role, "texture")) {
         max_tex = any_tex ? MAX2(max_tex, slot) : slot;
         any_tex = true;
      } else if (!strcmp(role, "sampler")) {
         max_samp = any_samp ? MAX2(max_samp, slot) : slot;
         any_samp = true;
      } else if (!strcmp(role, "indirect_buffer")) {
         const int k = air_rf_find(&x, "air.struct_type_info");
         if (k >= 0 && (unsigned)k + 1 < x.n && x.ops[k + 1] && L.LLVMIsAMDNode(x.ops[k + 1])) {
            /* ArgumentBuffers::new: by parameter index, stable */
            unsigned at = nroots;
            while (at > 0 && roots[at - 1].param > idx) {
               roots[at] = roots[at - 1];
               at--;
            }
            roots[at] = (struct air_ab_root){ idx, slot, x.ops[k + 1] };
            nroots++;
         }
      }
   }
   struct util_dynarray *members = rzalloc_array(t->mem, struct util_dynarray, nroots + 1);
   for (unsigned r = 0; r < nroots; r++) {
      util_dynarray_init(&members[r], t->mem);
      air_ab_members(t, roots[r].sref, 0, 0, 0, 0, false, &members[r]);
   }
   uint32_t syn = any_tex ? max_tex + 1 : 0;
   for (unsigned r = 0; r < nroots && t->ab_texcalls; r++) {
      util_dynarray_foreach(&members[r], struct air_ab_member, m) {
         struct air_ab_tex e = { .param = roots[r].param, .buffer_index = roots[r].buffer_index,
                                 .field_offset = m->field_offset, .field_ordinal = m->field_ordinal };
         if (!air_ab_expressible_texture(t, m, &e.type_name, &e.have_len, &e.len, &e.writable))
            continue;
         e.argument_index = m->argument_base + air_ab_location(t, m->node, m->field_ordinal, NULL);
         e.syn = syn++;
         util_dynarray_append(&t->ab_texs, e);
      }
   }
   syn = any_samp ? max_samp + 1 : 0;
   for (unsigned r = 0; r < nroots && t->ab_texcalls; r++) {
      util_dynarray_foreach(&members[r], struct air_ab_member, m) {
         if (!air_ab_expressible_sampler(t, m))
            continue;
         struct air_ab_samp e = { .param = roots[r].param, .buffer_index = roots[r].buffer_index,
                                  .field_offset = m->field_offset, .field_ordinal = m->field_ordinal,
                                  .argument_index = m->argument_base + air_ab_location(t, m->node, m->field_ordinal, NULL),
                                  .syn = syn++ };
         util_dynarray_append(&t->ab_samps, e);
      }
   }
   static const char *const resource_roles[] = { "buffer", "command_buffer", "compute_pipeline_state", "indirect_buffer",
                                                 "intersection_function_table", "primitive_acceleration_structure",
                                                 "render_pipeline_state", "sampler", "texture", "visible_function_table" };
   for (unsigned r = 0; r < nroots; r++) {
      util_dynarray_foreach(&members[r], struct air_ab_member, m) {
         if (m->depth != 0)
            continue;
         const char *tn;
         bool hl, wr;
         uint32_t ln, elements = 1, count;
         bool resource = false;
         for (unsigned k = 0; k < ARRAY_SIZE(resource_roles); k++)
            resource |= air_ab_role(t, m->node, resource_roles[k]);
         const uint32_t index0 = m->argument_base + air_ab_location(t, m->node, m->field_ordinal, &count);
         if (air_ab_expressible_texture(t, m, &tn, &hl, &ln, &wr))
            elements = 1;
         else if (m->array_len > 1 && resource)
            elements = m->array_len;
         else if (m->array_len == 0 && count && air_ab_role(t, m->node, "sampler"))
            elements = count;
         const bool is_buffer = air_ab_role(t, m->node, "buffer");
         struct air_rf_node x = air_rf_node(t, m->node);
         for (uint32_t e = 0; e < elements; e++) {
            struct air_ab_field f = { .param = roots[r].param, .buffer_index = roots[r].buffer_index,
                                      .field_offset = m->field_offset + e * 8, .field_ordinal = m->field_ordinal,
                                      .argument_index = index0 + e, .is_buffer = is_buffer };
            if (is_buffer) {
               f.have_space = air_rf_i32_after(&x, "air.address_space", &f.space);
               f.have_size = air_rf_i32_after(&x, "air.arg_type_size", &f.size);
               f.access = air_rf_declared_access(&x);
            }
            util_dynarray_append(&t->ab_fields, f);
         }
      }
   }

   /* the samplers calls read from memory */
   t->ab_samplers_per_draw = true;
   for (LLVMBasicBlockRef bb = L.LLVMGetFirstBasicBlock(t->function); bb; bb = L.LLVMGetNextBasicBlock(bb)) {
      for (LLVMValueRef inst = L.LLVMGetFirstInstruction(bb); inst; inst = L.LLVMGetNextInstruction(inst)) {
         if (L.LLVMGetInstructionOpcode(inst) != OP_CALL)
            continue;
         LLVMValueRef callee = L.LLVMGetCalledValue(inst);
         const char *name = callee && L.LLVMIsAFunction(callee) ? air_name(callee, NULL) : "";
         if ((!air_starts(name, "air.sample_") && !air_starts(name, "air.gather_")) || L.LLVMGetNumArgOperands(inst) < 2)
            continue;
         LLVMValueRef sv = L.LLVMGetOperand(inst, 1);
         while (sv && ((L.LLVMIsAConstantExpr(sv) && (L.LLVMGetConstOpcode(sv) == OP_BITCAST || L.LLVMGetConstOpcode(sv) == OP_ADDRSPACECAST)) ||
                       (!L.LLVMIsAConstantExpr(sv) && !L.LLVMIsAFunction(sv) && !L.LLVMIsAGlobalVariable(sv) &&
                        L.LLVMGetInstructionParent(sv) &&
                        (L.LLVMGetInstructionOpcode(sv) == OP_BITCAST || L.LLVMGetInstructionOpcode(sv) == OP_ADDRSPACECAST))))
            sv = L.LLVMGetOperand(sv, 0);
         if (!sv || L.LLVMIsAConstantExpr(sv) || L.LLVMIsAFunction(sv) || L.LLVMIsAGlobalVariable(sv) ||
             !L.LLVMGetInstructionParent(sv))
            continue;
         const int op = L.LLVMGetInstructionOpcode(sv);
         if (op == OP_PHI || op == OP_SELECT) {
            t->ab_samplers_per_draw = false;
            continue;
         }
         if (op != OP_LOAD)
            continue;
         unsigned param;
         uint64_t off;
         if (!air_ab_const_place(t, L.LLVMGetOperand(sv, 0), &param, &off) || off > UINT32_MAX ||
             !air_ab_samp_at(t, param + 1, (uint32_t)off))
            t->ab_samplers_per_draw = false;
      }
   }
}

/* Writes t->rf_json, or leaves it NULL with t->rf_why. Called once the function is translated (t->statics holds the
 * module's constexpr samplers in the translator's order). */
static void
air_reflect(struct air_tr *t, LLVMValueRef args_node)
{
   const bool kernel = t->stage == NVMTL_AIR_NIR_STAGE_KERNEL, vertex = t->stage == NVMTL_AIR_NIR_STAGE_VERTEX;
   struct air_rf_state *s = rzalloc(t->mem, struct air_rf_state);
   s->b = ralloc_strdup(t->mem, "");
   char *attrs = ralloc_strdup(t->mem, ""), *vary = ralloc_strdup(t->mem, "");
   unsigned nattrs = 0, nvary = 0;
   /* a fragment's varyings are listed by Location (a BTreeSet in the translator), a vertex's in their order */
   struct air_rf_item { uint32_t loc; char *json; } fvary[64], vattr[64];
   unsigned nfvary = 0;
   uint32_t vin_loc = 0, frag_loc = 0;
   /* a post-tessellation vertex function's patch inputs (by Location) and [[instance_id]] (reflect::from_vertex) */
   struct { uint32_t loc; const char *type_name; } pin[32];
   unsigned npin = 0;
   bool have_inst = false;
   const char *inst_type = NULL;
   LLVMValueRef *nodes = NULL;
   const unsigned n = args_node && L.LLVMIsAMDNode(args_node) ? air_md_operands(args_node, &nodes, t->mem) : 0;
   if (!t->rf_param) {
      t->rf_why = "the entry's parameters were not read before the passes";
      return;
   }
   /* round 13, meta::stage_input_bindings: a kernel's [[stage_in]] members, by parameter index, each take the first
    * buffer index no buffer argument's slot (KernRole::buffer_table_slot) and no earlier member takes */
   uint32_t si_param[64], si_index[64], taken[128];
   unsigned nsi = 0, ntaken = 0;
   if (kernel) {
      for (unsigned i = 0; i < n; i++) {
         struct air_rf_node x = air_rf_node(t, nodes[i]);
         uint32_t idx, slot;
         const char *first;
         const char *role = air_rf_arg_role(t, &x, &idx, &slot, &first);
         if (!role)
            continue;
         if (!strcmp(role, "buffer") || !strcmp(role, "indirect_buffer")) {
            if (ntaken >= ARRAY_SIZE(taken)) {
               t->rf_why = "more than 128 buffer arguments beside [[stage_in]] members";
               return;
            }
            taken[ntaken++] = slot;
         } else if (!strcmp(role, "stage_in")) {
            if (nsi >= ARRAY_SIZE(si_param)) {
               t->rf_why = "more than 64 [[stage_in]] members";
               return;
            }
            unsigned at = nsi++;
            while (at > 0 && si_param[at - 1] > idx) {
               si_param[at] = si_param[at - 1];
               at--;
            }
            si_param[at] = idx;
         }
      }
      uint32_t next = 0;
      for (unsigned k = 0; k < nsi; k++) {
         for (bool busy = true; busy;) {
            busy = false;
            for (unsigned q = 0; q < ntaken && !busy; q++)
               busy = taken[q] == next;
            if (busy)
               next++;
         }
         si_index[k] = next;
         if (ntaken < ARRAY_SIZE(taken))
            taken[ntaken++] = next;
         else {
            t->rf_why = "more than 128 buffer arguments beside [[stage_in]] members";
            return;
         }
      }
   }
   for (unsigned i = 0; i < n; i++) {
      struct air_rf_node x = air_rf_node(t, nodes[i]);
      uint32_t idx, slot;
      const char *first;
      const char *role = air_rf_arg_role(t, &x, &idx, &slot, &first);
      if (!role)
         continue;
      LLVMValueRef param = idx < L.LLVMCountParams(t->function) ? L.LLVMGetParam(t->function, idx) : NULL;
      if (kernel && !strcmp(role, "stage_in")) {
         /* reflect::from_kernel's KernRole::StageInput binding: its stage_input_bindings index, a storage-buffer
          * descriptor there, read only, unbounded, the member's location and type name */
         uint32_t m = 0;
         for (unsigned k = 0; k < nsi; k++)
            if (si_param[k] == idx)
               m = si_index[k];
         ralloc_asprintf_append(&s->b, "%s{\"kind\":\"KernelStageInput\",\"metal_index\":%u,\"descriptor\":", s->bindings++ ? "," : "", m);
         if (m < 32) {
            ralloc_asprintf_append(&s->b, "{\"set\":0,\"binding\":%u,\"count\":1}", m);
            s->occupied[m] = 1;
         } else
            ralloc_strcat(&s->b, "null");
         ralloc_asprintf_append(&s->b, ",\"param_index\":%u,\"stage_input_location\":%u,\"address_space\":null,"
                                "\"declared_size\":null,\"extent\":\"Unbounded\",\"footprint\":null,\"type_layout\":null,"
                                "\"type_name\":", idx, slot);
         air_rf_jstr(&s->b, air_rf_string_after(&x, "air.arg_type_name"));
         ralloc_strcat(&s->b, ",\"texture_shape\":null,\"embedded_source\":null,\"access\":\"ReadOnly\",\"static_sampler\":null}");
         continue;
      }
      if (!strcmp(role, "buffer") || (!strcmp(role, "indirect_buffer") && (t->req->flags & NVMTL_AIR_NIR_ARGBUF))) {
         air_rf_buffer(t, s, &x, idx, slot, kernel, param);
      } else if (!strcmp(role, "texture")) {
         air_rf_texture(t, s, &x, idx, slot);
      } else if (!strcmp(role, "sampler")) {
         air_rf_sampler(t, s, &x, idx, slot);
      } else if (vertex && !strcmp(role, "vertex_input")) {
         uint32_t loc = vin_loc++;
         bool g;
         loc = air_rf_slot(t, &x, loc, &g);
         /* by Location (a BTreeSet), a later argument at the same Location replacing what an earlier one said */
         unsigned at = 0;
         while (at < nattrs && vattr[at].loc != loc)
            at++;
         if (at == nattrs) {
            if (nattrs >= ARRAY_SIZE(vattr)) {
               t->rf_why = "more than 64 vertex attributes";
               return;
            }
            nattrs++;
         }
         char *v = ralloc_asprintf(t->mem, "{\"location\":%u,\"type_name\":", loc);
         air_rf_jstr(&v, air_rf_string_after(&x, "air.arg_type_name"));
         ralloc_strcat(&v, ",\"name\":");
         air_rf_jstr(&v, air_rf_string_after(&x, "air.arg_name"));
         ralloc_strcat(&v, "}");
         vattr[at].loc = loc;
         vattr[at].json = v;
      } else if (!kernel && !vertex && !strcmp(role, "fragment_input")) {
         if (nfvary >= ARRAY_SIZE(fvary)) {
            t->rf_why = "more than 64 fragment inputs";
            return;
         }
         char *v = ralloc_asprintf(t->mem, "{\"location\":%u,\"type_name\":", frag_loc);
         air_rf_jstr(&v, air_rf_string_after(&x, "air.arg_type_name"));
         ralloc_strcat(&v, ",\"name\":");
         air_rf_jstr(&v, air_rf_string_after(&x, "air.arg_name"));
         ralloc_strcat(&v, ",\"user_semantic\":");
         air_rf_jstr(&v, air_rf_string_after(&x, "air.fragment_input"));
         ralloc_strcat(&v, "}");
         fvary[nfvary].loc = frag_loc++;
         fvary[nfvary++].json = v;
      } else if (!kernel && !vertex && !strcmp(role, "render_target") && (t->req->flags & NVMTL_AIR_NIR_COLOR_INPUTS)) {
         /* a [[color(n)]] input (reflect FragRole::ColorInput): n is meta::declared_slot of air.render_target (a literal,
          * or a global's known value, else the parameter's index), its descriptor the colour-input band's 192 + n */
         uint32_t n = idx;
         const int k = air_rf_find(&x, "air.render_target");
         if (k >= 0 && (unsigned)k + 1 < x.n && !air_rf_i32(x.ops[k + 1], &n)) {
            LLVMValueRef g = x.ops[k + 1];
            while (g && L.LLVMIsAConstantExpr(g))
               g = L.LLVMGetOperand(g, 0);
            LLVMValueRef init = g && L.LLVMIsAGlobalVariable(g) && L.LLVMIsGlobalConstant(g) && !L.LLVMIsExternallyInitialized(g)
                                ? L.LLVMGetInitializer(g) : NULL;
            n = init && L.LLVMIsAConstantInt(init) ? (uint32_t)L.LLVMConstIntGetZExtValue(init) : idx;
         }
         air_rf_binding_head(s, "ColorInput", n, n < 8, NVMTL_AIR_NIR_FETCH_BINDING + n, 1, true, idx);
         ralloc_strcat(&s->b, ",\"address_space\":null,\"declared_size\":null,\"extent\":null,\"footprint\":null,"
                              "\"type_layout\":null,\"type_name\":");
         air_rf_jstr(&s->b, air_rf_string_after(&x, "air.arg_type_name"));
         ralloc_strcat(&s->b, ",\"texture_shape\":null,\"embedded_source\":null,\"access\":null,\"static_sampler\":null}");
      } else if (vertex && t->tess && !strcmp(role, "patch_input")) {
         bool g;
         const uint32_t loc = air_rf_slot(t, &x, idx, &g);
         unsigned at = 0;
         while (at < npin && pin[at].loc != loc)
            at++;
         if (at == npin) {
            if (npin >= ARRAY_SIZE(pin)) {
               t->rf_why = "more than 32 patch inputs";
               return;
            }
            npin++;
         }
         pin[at].loc = loc;
         pin[at].type_name = air_rf_string_after(&x, "air.arg_type_name");
      } else if (vertex && t->tess && !strcmp(role, "instance_id")) {
         if (!have_inst)
            inst_type = air_rf_string_after(&x, "air.arg_type_name");
         have_inst = true;
      } else if (kernel && (t->ib_zero || t->ib) && !strcmp(role, "imageblock")) {
         /* round 19: a tile function's implicit imageblock binds nothing (the translator reflects it in
          * imageblock_layouts and implicit_imageblock_attachments, which no reader of the plugin's takes) */
      } else if (!strcmp(role, "indirect_buffer") || !strcmp(role, "render_target") || !strcmp(role, "stage_in") ||
                 !strcmp(role, "imageblock") || !strcmp(role, "visible_function_table") ||
                 !strcmp(role, "intersection_function_table") || !strcmp(role, "instance_acceleration_structure") ||
                 !strcmp(role, "primitive_acceleration_structure") || !strcmp(role, "patch_input")) {
         /* refused by the translation; a reflection of it is not this frontend's to give */
         t->rf_why = ralloc_asprintf(t->mem, "an argument of the role %s", role);
         return;
      }
   }
   /* a vertex function's varyings: its outputs, in order (meta: the vertex output roles) */
   if (vertex) {
      LLVMValueRef *outs = NULL;
      const unsigned no = t->outputs_node && L.LLVMIsAMDNode(t->outputs_node) ? air_md_operands(t->outputs_node, &outs, t->mem) : 0;
      uint32_t out_loc = 0;
      for (unsigned i = 0; i < no; i++) {
         struct air_rf_node x = air_rf_node(t, outs[i]);
         const char *roles[64];
         const unsigned nr = air_rf_roles(t, &x, roles, ARRAY_SIZE(roles));
         if (!nr)
            continue;
         const char *first = roles[0];
         if (!strcmp(first, "function_constant")) {
            const char *p = air_rf_primary(roles, nr);
            if (p && (!strcmp(p, "vertex_output") || !strcmp(p, "position") || !strcmp(p, "point_size") ||
                      !strcmp(p, "clip_distance") || !strcmp(p, "viewport_array_index") ||
                      !strcmp(p, "render_target_array_index")))
               first = p;
         }
         if (strcmp(first, "vertex_output"))
            continue;
         bool g;
         const uint32_t loc = air_rf_slot(t, &x, out_loc, &g);
         out_loc++;
         ralloc_asprintf_append(&vary, "%s{\"location\":%u,\"type_name\":", nvary++ ? "," : "", loc);
         air_rf_jstr(&vary, air_rf_string_after(&x, "air.arg_type_name"));
         ralloc_strcat(&vary, ",\"name\":");
         air_rf_jstr(&vary, air_rf_string_after(&x, "air.arg_name"));
         ralloc_strcat(&vary, ",\"user_semantic\":");
         air_rf_jstr(&vary, air_rf_string_after(&x, "air.vertex_output"));
         ralloc_strcat(&vary, "}");
      }
   } else if (!kernel) {
      /* by Location: the inputs are numbered in order, so their order is the Locations' */
      for (unsigned i = 0; i < nfvary; i++)
         ralloc_asprintf_append(&vary, "%s%s", nvary++ ? "," : "", fvary[i].json);
   }
   qsort(vattr, nattrs, sizeof vattr[0], air_rf_loc_cmp);
   for (unsigned i = 0; i < nattrs; i++)
      ralloc_asprintf_append(&attrs, "%s%s", i ? "," : "", vattr[i].json);
   /* round 19: the argument buffers' embedded resources are the translator's bindings before its constexpr samplers
    * are placed (build_reflection's append_embedded_resources, then add_static_samplers): their bindings are taken */
   util_dynarray_foreach(&t->ab_texs, struct air_ab_tex, e) {
      const uint32_t binding = e->writable ? (e->syn < 128 ? 480 + e->syn : 608) : (e->syn < 128 ? 32 + e->syn : 160);
      if (binding < ARRAY_SIZE(s->occupied))
         s->occupied[binding] = 1;
   }
   util_dynarray_foreach(&t->ab_samps, struct air_ab_samp, e) {
      const uint32_t binding = e->syn < 32 ? 160 + e->syn : 192;
      if (binding < ARRAY_SIZE(s->occupied))
         s->occupied[binding] = 1;
   }
   /* the constexpr samplers: each the first free binding of the sampler band, in the translator's order */
   util_dynarray_foreach(&t->statics, struct air_sampler *, ps) {
      unsigned binding = 160;
      while (binding < 192 && s->occupied[binding])
         binding++;
      if (binding >= 192) {
         t->rf_why = "more constexpr samplers than the sampler band holds";
         return;
      }
      air_rf_binding_head(s, "StaticSampler", binding - 160, true, binding, 1, false, 0);
      ralloc_strcat(&s->b, ",\"address_space\":null,\"declared_size\":null,\"extent\":null,\"footprint\":null,"
                           "\"type_layout\":null,\"type_name\":null,\"texture_shape\":null,\"embedded_source\":null,"
                           "\"access\":null,\"static_sampler\":");
      if (!air_rf_sampler_state(&s->b, (*ps)->words)) {
         t->rf_why = "a constexpr sampler's state the translator does not decode";
         return;
      }
      ralloc_strcat(&s->b, "}");
   }
   /* the argument buffers' embedded resources (reflect::append_embedded_resources) */
   util_dynarray_foreach(&t->ab_texs, struct air_ab_tex, e) {
      const struct air_rf_shape sh = air_rf_texture_shape(e->type_name);
      const uint32_t binding = e->writable ? (e->syn < 128 ? 480 + e->syn : 608) : (e->syn < 128 ? 32 + e->syn : 160);
      air_rf_binding_head(s, "EmbeddedArgBufferTexture", e->syn, true, binding, e->have_len ? e->len : 1, false, 0);
      ralloc_asprintf_append(&s->b, ",\"address_space\":null,\"declared_size\":null,\"extent\":null,\"footprint\":null,"
                             "\"type_layout\":null,\"type_name\":null,\"texture_shape\":{\"dimension\":\"%s\",\"arrayed\":%s,"
                             "\"multisampled\":%s,\"component\":\"%s\",\"writable\":%s,\"array_ref\":%s,\"array_length\":",
                             sh.dimension, sh.arrayed ? "true" : "false", sh.multisampled ? "true" : "false", sh.component,
                             e->writable ? "true" : "false", e->have_len ? "true" : "false");
      air_rf_jopt(&s->b, e->have_len, e->len);
      ralloc_strcat(&s->b, ",\"storage_format\":");
      air_rf_jstr(&s->b, e->writable ? sh.format : NULL);
      ralloc_asprintf_append(&s->b, "},\"embedded_source\":{\"buffer_param_index\":%u,\"buffer_index\":%u,\"field_offset\":%u,"
                             "\"field_ordinal\":%u,\"argument_index\":%u,\"resource_buffer_index\":null},\"access\":\"%s\","
                             "\"static_sampler\":null}", e->param, e->buffer_index, e->field_offset, e->field_ordinal,
                             e->argument_index, e->writable ? "Storage" : "Sampled");
   }
   util_dynarray_foreach(&t->ab_samps, struct air_ab_samp, e) {
      air_rf_binding_head(s, "EmbeddedArgBufferSampler", e->syn, true, e->syn < 32 ? 160 + e->syn : 192, 1, false, 0);
      ralloc_asprintf_append(&s->b, ",\"address_space\":null,\"declared_size\":null,\"extent\":null,\"footprint\":null,"
                             "\"type_layout\":null,\"type_name\":null,\"texture_shape\":null,\"embedded_source\":{"
                             "\"buffer_param_index\":%u,\"buffer_index\":%u,\"field_offset\":%u,\"field_ordinal\":%u,"
                             "\"argument_index\":%u,\"resource_buffer_index\":null},\"access\":null,\"static_sampler\":null}",
                             e->param, e->buffer_index, e->field_offset, e->field_ordinal, e->argument_index);
   }
   char *fields = ralloc_strdup(t->mem, "");
   unsigned nfields = 0;
   util_dynarray_foreach(&t->ab_fields, struct air_ab_field, f) {
      ralloc_asprintf_append(&fields, "%s{\"buffer_param_index\":%u,\"buffer_index\":%u,\"field_offset\":%u,"
                             "\"field_ordinal\":%u,\"argument_index\":%u,\"resource_buffer_index\":", nfields++ ? "," : "",
                             f->param, f->buffer_index, f->field_offset, f->field_ordinal, f->argument_index);
      air_rf_jopt(&fields, f->is_buffer, f->argument_index);
      ralloc_strcat(&fields, "}");
      if (!f->is_buffer)
         continue;
      air_rf_binding_head(s, "EmbeddedArgBufferBuffer", f->argument_index, false, 0, 0, false, 0);
      ralloc_strcat(&s->b, ",\"address_space\":");
      air_rf_jopt(&s->b, f->have_space, f->space);
      ralloc_strcat(&s->b, ",\"declared_size\":");
      air_rf_jopt(&s->b, f->have_size, f->size);
      ralloc_asprintf_append(&s->b, ",\"extent\":\"%s\",\"footprint\":null,\"type_layout\":null,\"type_name\":null,"
                             "\"texture_shape\":null,\"embedded_source\":{\"buffer_param_index\":%u,\"buffer_index\":%u,"
                             "\"field_offset\":%u,\"field_ordinal\":%u,\"argument_index\":%u,\"resource_buffer_index\":%u},"
                             "\"access\":", f->have_size ? "Unbounded" : "Unknown", f->param, f->buffer_index, f->field_offset,
                             f->field_ordinal, f->argument_index, f->argument_index);
      /* reflect::buffer_access: the declared access, or ReadOnly in the constant address space */
      const char *access = f->access && !strcmp(f->access, "ReadWrite") ? "ReadWrite" :
                           f->access && !strcmp(f->access, "WriteOnly") ? "WriteOnly" :
                           f->access && !strcmp(f->access, "ReadOnly") ? "ReadOnly" :
                           f->have_space && f->space == 2 ? "ReadOnly" : NULL;
      air_rf_jstr(&s->b, access);
      ralloc_strcat(&s->b, ",\"static_sampler\":null}");
   }
   if (t->rf_computed_gate) {
      t->rf_why = "a function-constant gate the static initializer computes (the translator's evaluation may not know it)";
      return;
   }
   /* a post-tessellation vertex function's interface (reflect::TessellationInterface): the patch inputs by Location */
   char *tess = ralloc_strdup(t->mem, "null");
   if (t->tess) {
      for (unsigned a = 1; a < npin; a++)
         for (unsigned b = a; b && pin[b - 1].loc > pin[b].loc; b--) {
            const __typeof__(pin[0]) x = pin[b];
            pin[b] = pin[b - 1];
            pin[b - 1] = x;
         }
      tess = ralloc_asprintf(t->mem, "{\"domain\":\"%s\",\"control_point_count\":%u,\"control_point_locations\":[",
                             t->tess_domain == 2 ? "Quad" : "Triangle", t->tess_cps);
      for (unsigned i = 0; i < t->tess_cp_fields; i++)
         ralloc_asprintf_append(&tess, "%s%u", i ? "," : "", t->tess_cp_loc[i]);
      ralloc_strcat(&tess, "],\"patch_input_locations\":[");
      for (unsigned i = 0; i < npin; i++)
         ralloc_asprintf_append(&tess, "%s%u", i ? "," : "", pin[i].loc);
      ralloc_strcat(&tess, "],\"control_point_attributes\":[");
      for (unsigned i = 0; i < t->tess_cp_fields; i++) {
         ralloc_asprintf_append(&tess, "%s{\"location\":%u,\"type_name\":", i ? "," : "", t->tess_cp_loc[i]);
         air_rf_jstr(&tess, t->tess_cp_type[i]);
         ralloc_strcat(&tess, "}");
      }
      ralloc_strcat(&tess, "],\"patch_attributes\":[");
      for (unsigned i = 0; i < npin; i++) {
         ralloc_asprintf_append(&tess, "%s{\"location\":%u,\"type_name\":", i ? "," : "", pin[i].loc);
         air_rf_jstr(&tess, pin[i].type_name);
         ralloc_strcat(&tess, "}");
      }
      ralloc_strcat(&tess, "],\"instance_id\":");
      if (have_inst) {
         ralloc_asprintf_append(&tess, "{\"location\":%u,\"type_name\":", t->tess_inst_loc);
         air_rf_jstr(&tess, inst_type);
         ralloc_strcat(&tess, "}");
      } else
         ralloc_strcat(&tess, "null");
      ralloc_strcat(&tess, ",\"amplification_id\":null,\"amplification_count\":null}");
   }
   char *j = ralloc_asprintf(t->mem, "{\"reflection_source\":\"air-to-nir\",\"stage\":\"%s\",\"entry_point\":",
                             kernel ? "Kernel" : vertex ? (t->tess ? "TessellationEvaluation" : "Vertex") : "Fragment");
   air_rf_jstr(&j, air_name(t->function, NULL));
   /* round 19: the translator's SamplePositionPushConstantRange of a module that reads sample positions (lib.rs) */
   ralloc_asprintf_append(&j, ",\"bindings\":[%s],\"argument_buffer_fields\":[%s],\"vertex_attributes\":[%s],\"varyings\":[%s],"
                          "\"tessellation\":%s,\"fragment_sample_positions\":%s,\"local_size\":",
                          s->b, fields, attrs, vary, tess,
                          t->sample_positions ? "{\"offset\":96,\"size\":64,\"positions\":8,\"stride\":8}" : "null");
   /* a kernel's default size: the translator's (TransformOptions::default().kernel_local_size), its SpecIds' defaults */
   ralloc_strcat(&j, kernel ? "[64,1,1]}" : "null}");
   t->rf_json = j;
}

/* A fragment function whose invocations do not depend on their quad (no texture or image access, derivative, barrier,
 * atomic, subgroup or quad operation, demote, interpolation at an offset, or helper test) and that reads or writes memory
 * through an address: the plugin's SPIR-V road makes such a module's helper invocations return at the entry
 * (nvmtl_independent_helpers.h, every render module after the address lowering), so a helper lane, whose varyings are
 * extrapolated past the primitive, never reads where they point. CoreAnimation's buffer_image_blit_frag_lpf reads a
 * byte at offset + x + y * bpr: a helper above a glyph at the start of its buffer read bpr bytes before it, unmapped, on
 * the road (Terminal's GPU fault on 3.0.25), and returned on the SPIR-V road. The road's fragment does the same. */
static bool
air_helpers_independent(nir_shader *nir)
{
   bool global = false;
   nir_foreach_variable_in_shader(v, nir) {
      if (glsl_type_is_image(glsl_without_array(v->type)) || glsl_type_is_texture(glsl_without_array(v->type)) ||
          glsl_type_is_sampler(glsl_without_array(v->type)))
         return false;
   }
   nir_foreach_function_impl(impl, nir) {
      nir_foreach_block(block, impl) {
         nir_foreach_instr(instr, block) {
            if (instr->type == nir_instr_type_tex)
               return false;
            if (instr->type != nir_instr_type_intrinsic)   /* derivatives are intrinsics: refused below */
               continue;
            const nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
            switch (in->intrinsic) {
            case nir_intrinsic_load_global: case nir_intrinsic_load_global_constant: case nir_intrinsic_store_global:
               global = true;
               break;
            case nir_intrinsic_load_input: case nir_intrinsic_load_interpolated_input: case nir_intrinsic_load_deref:
            case nir_intrinsic_store_deref: case nir_intrinsic_copy_deref: case nir_intrinsic_load_ubo:
            case nir_intrinsic_load_ssbo: case nir_intrinsic_load_constant: case nir_intrinsic_load_scratch:
            case nir_intrinsic_store_scratch: case nir_intrinsic_load_frag_coord: case nir_intrinsic_load_front_face:
            case nir_intrinsic_load_sample_id: case nir_intrinsic_load_sample_mask_in: case nir_intrinsic_load_sample_pos:
            case nir_intrinsic_load_point_coord: case nir_intrinsic_load_layer_id: case nir_intrinsic_load_view_index:
            case nir_intrinsic_load_primitive_id: case nir_intrinsic_load_vulkan_descriptor:
            case nir_intrinsic_vulkan_resource_index: case nir_intrinsic_vulkan_resource_reindex:
            case nir_intrinsic_load_barycentric_pixel: case nir_intrinsic_load_barycentric_centroid:
            case nir_intrinsic_load_barycentric_sample: case nir_intrinsic_load_push_constant:
            case nir_intrinsic_load_subgroup_size: case nir_intrinsic_load_subgroup_invocation:
            case nir_intrinsic_nop:   /* the end of each block's instructions (air_terminator) */
               break;
            default:
               /* anything else may depend on the quad, or is not a plain access */
               return false;
            }
         }
      }
   }
   return global;
}

/* the whole entry under if (!helper invocation), as the SPIR-V road's early return makes it */
static void
air_guard_helpers(nir_shader *nir)
{
   nir_function_impl *impl = nir_shader_get_entrypoint(nir);
   nir_cf_list body;
   nir_cf_extract(&body, nir_before_impl(impl), nir_after_impl(impl));
   nir_builder b = nir_builder_at(nir_before_impl(impl));
   nir_push_if(&b, nir_inot(&b, nir_load_helper_invocation(&b, 1)));
   nir_cf_reinsert(&body, b.cursor);
   nir_pop_if(&b, NULL);
   nir_progress(true, impl, nir_metadata_none);
}

/* ---- round 13: the GL uniform buffer's variant (NVMTL_AIR_NIR_GL_UNIFORM) ---- */

/* The SPIR-V road's GL uniform-buffer variant (the plugin's nvmtl_vk_pipeline_try_gl_uniform; the translator's wrapper
 * uniform_cbuf.rs promote): the GL program's uniform buffer, only read, in 32-bit words at offsets known when the
 * shader is made, is read from the dynamic uniform buffer the pipeline binds at binding 641 of the stage's set (from the
 * buffer's offset, gl_extent bytes) instead of through its address. The draw takes this variant only when the bound
 * buffer holds those bytes (nvmtl_uniform_cbuf_pick), so it reads what the address would. Every use of the table's
 * entry of the slot must be an add of a constant or a load of 32-bit components at a word offset; anything else, and a
 * shader that does not read the buffer, is refused, and the plugin keeps the pipeline that reads it through the table,
 * as the SPIR-V road keeps its module when the promotion declines. */
struct air_gl_load {
   nir_intrinsic_instr *load;
   uint32_t off;
};

static void
air_gl_walk(struct air_tr *t, nir_def *addr, uint64_t off, struct util_dynarray *loads, unsigned depth)
{
   if (depth > 16)
      unsupported(t, "the GL uniform buffer's address through more than 16 adds");
   nir_foreach_use_including_if(src, addr) {
      if (nir_src_is_if(src))
         unsupported(t, "the GL uniform buffer's address as a condition");
      nir_instr *u = nir_src_use_instr(src);
      if (u->type == nir_instr_type_alu && nir_instr_as_alu(u)->op == nir_op_iadd) {
         nir_alu_instr *alu = nir_instr_as_alu(u);
         const unsigned other = &alu->src[0].src == src ? 1 : 0;
         if (!nir_src_is_const(alu->src[other].src) || alu->def.num_components != 1)
            unsupported(t, "the GL uniform buffer read at an offset not known when the shader is made");
         const uint64_t k = nir_src_comp_as_uint(alu->src[other].src, alu->src[other].swizzle[0]);
         if (k > NVMTL_AIR_NIR_GL_UNIFORM_LIMIT || off + k > NVMTL_AIR_NIR_GL_UNIFORM_LIMIT)
            unsupported(t, "the GL uniform buffer read past %u bytes", NVMTL_AIR_NIR_GL_UNIFORM_LIMIT);
         air_gl_walk(t, &alu->def, off + k, loads, depth + 1);
         continue;
      }
      if (u->type == nir_instr_type_intrinsic) {
         nir_intrinsic_instr *in = nir_instr_as_intrinsic(u);
         if (in->intrinsic == nir_intrinsic_load_global && &in->src[0] == src) {
            if (in->def.bit_size != 32 || in->def.num_components < 1 || in->def.num_components > 4 || (off & 3))
               unsupported(t, "a load of the GL uniform buffer that is not 32-bit words at a word offset");
            if (off + 4u * in->def.num_components > NVMTL_AIR_NIR_GL_UNIFORM_LIMIT)
               unsupported(t, "the GL uniform buffer read past %u bytes", NVMTL_AIR_NIR_GL_UNIFORM_LIMIT);
            struct air_gl_load l = { in, (uint32_t)off };
            util_dynarray_append(loads, l);
            t->gl_extent = MAX2(t->gl_extent, (uint32_t)off + 4u * in->def.num_components);
            continue;
         }
      }
      unsupported(t, "the GL uniform buffer's address is used other than to read it");
   }
}

static void
air_gl_uniform(struct air_tr *t)
{
   const uint32_t slot = t->req->size >= offsetof(struct nvmtl_air_nir_request, gl_uniform_buffer) + sizeof t->req->gl_uniform_buffer
                         ? t->req->gl_uniform_buffer : ~0u;
   if (slot >= 32)
      unsupported(t, "a GL uniform buffer at [[buffer(%u)]]", slot);
   if (t->table_mode != nir_var_mem_ubo)
      unsupported(t, "the GL uniform buffer's variant with the table a storage buffer");
   if (t->desc_mask & (1u << slot))
      unsupported(t, "the GL uniform buffer read through its storage-buffer descriptor");
   if (!t->table || !(t->buffer_mask & (1u << slot)))
      unsupported(t, "the shader does not read the GL uniform buffer");
   nir_function_impl *impl = nir_shader_get_entrypoint(t->nir);
   bool progress;
   do {
      progress = false;
      NIR_PASS(progress, t->nir, nir_opt_copy_prop);
      NIR_PASS(progress, t->nir, nir_opt_constant_folding);
      NIR_PASS(progress, t->nir, nir_opt_algebraic);
      NIR_PASS(progress, t->nir, nir_opt_cse);
      NIR_PASS(progress, t->nir, nir_opt_dce);
   } while (progress);
   struct util_dynarray loads;
   util_dynarray_init(&loads, t->mem);
   unsigned entries = 0;
   nir_foreach_block(block, impl) {
      nir_foreach_instr(instr, block) {
         if (instr->type != nir_instr_type_intrinsic)
            continue;
         nir_intrinsic_instr *in = nir_instr_as_intrinsic(instr);
         if (in->intrinsic != nir_intrinsic_load_deref)
            continue;
         nir_deref_instr *d = nir_src_as_deref(in->src[0]);
         nir_deref_instr *p = d && d->deref_type == nir_deref_type_array ? nir_deref_instr_parent(d) : NULL;
         if (!p || p->deref_type != nir_deref_type_cast || !nir_deref_mode_is(p, nir_var_mem_ubo) ||
             p->parent.ssa != t->table || !nir_src_is_const(d->arr.index) || nir_src_as_uint(d->arr.index) != slot)
            continue;
         entries++;
         air_gl_walk(t, &in->def, 0, &loads, 0);
      }
   }
   if (!entries || !t->gl_extent)
      unsupported(t, "the shader does not read the GL uniform buffer");
   nir_builder bb = nir_builder_at(nir_before_impl(impl));
   const nir_address_format fmt = t->table_format;
   nir_def *index = nir_vulkan_resource_index(&bb, nir_address_format_num_components(fmt), nir_address_format_bit_size(fmt),
                                              nir_imm_int(&bb, 0), .desc_set = t->set, .binding = NVMTL_AIR_NIR_GL_UNIFORM_BINDING,
                                              .desc_type = nir_descriptor_type_uniform_buffer);
   nir_def *desc = nir_load_vulkan_descriptor(&bb, nir_address_format_num_components(fmt), nir_address_format_bit_size(fmt),
                                              index, .desc_type = nir_descriptor_type_uniform_buffer);
   const struct glsl_type *words = glsl_array_type(glsl_uint_type(), t->gl_extent / 4, 4);
   util_dynarray_foreach(&loads, struct air_gl_load, l) {
      nir_builder b = nir_builder_at(nir_before_instr(&l->load->instr));
      nir_deref_instr *c = nir_build_deref_cast(&b, desc, nir_var_mem_ubo, words, 0);
      c->cast.align_mul = 4;
      c->cast.align_offset = 0;
      nir_def *w[4];
      for (unsigned k = 0; k < l->load->def.num_components; k++)
         w[k] = nir_load_deref_with_access(&b, nir_build_deref_array_imm(&b, c, l->off / 4 + k),
                                           ACCESS_NON_WRITEABLE | ACCESS_CAN_REORDER);
      nir_def_replace(&l->load->def, nir_vec(&b, w, l->load->def.num_components));
   }
   NIR_PASS(_, t->nir, nir_opt_dce);
   t->buffer_mask &= ~(1u << slot);
}

static nir_shader *
air_translate(struct air_tr *t, struct vk_device *dev, const struct vk_pipeline_robustness_state *rs)
{
   LLVMValueRef args_node = NULL;
   t->function = air_find_kernel(t, &args_node);
   t->layout = L.LLVMGetModuleDataLayout(t->module);

   const bool kernel = t->stage == NVMTL_AIR_NIR_STAGE_KERNEL;
   const mesa_shader_stage stage = kernel ? MESA_SHADER_COMPUTE : t->tess ? MESA_SHADER_TESS_EVAL :
                                   t->stage == NVMTL_AIR_NIR_STAGE_VERTEX ? MESA_SHADER_VERTEX : MESA_SHADER_FRAGMENT;
   /* the driver's own answers for this stage and robustness, as its SPIR-V road gets them (vk_pipeline.c) */
   const nir_shader_compiler_options *options = dev->shader_ops->get_nir_options(dev->physical, stage, rs);
   const struct spirv_to_nir_options spirv = dev->shader_ops->get_spirv_options(dev->physical, stage, rs);
   t->set = t->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT ? NVMTL_AIR_NIR_FRAGMENT_SET : 0;
   t->nir = nir_shader_create(NULL, stage, options);
   if (t->tess) {
      /* the modes the plugin sets on the translator's module (nvmtl_tess_patch_tese), as spirv_to_nir reads them;
       * 0, the translator's own: SpacingEqual, VertexOrderCcw */
      const uint32_t sp = t->req->tess_spacing ? t->req->tess_spacing : 1, order = t->req->tess_order ? t->req->tess_order : 5;
      if (sp < 1 || sp > 3 || (order != 4 && order != 5))
         air_refuse(t, NVMTL_AIR_NIR_BAD_REQUEST, "tess_spacing %u, tess_order %u", sp, order);
      t->nir->info.tess._primitive_mode = t->tess_domain == 2 ? TESS_PRIMITIVE_QUADS : TESS_PRIMITIVE_TRIANGLES;
      t->nir->info.tess.spacing = sp == 1 ? TESS_SPACING_EQUAL : sp == 2 ? TESS_SPACING_FRACTIONAL_EVEN : TESS_SPACING_FRACTIONAL_ODD;
      t->nir->info.tess.ccw = order == 5;
      t->nir->info.tess.point_mode = false;
   }
   t->nir->info.name = ralloc_strdup(t->nir, air_name(t->function, NULL));
   for (unsigned i = 0; kernel && i < 3; i++)
      t->nir->info.workgroup_size[i] = t->req->local_size[i];
   if (t->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT)
      t->nir->info.fs.early_fragment_tests = (t->fragment_flags & NVMTL_AIR_NIR_FS_EARLY_TESTS) != 0;
   t->nir->info.api_subgroup_size = 32;
   t->nir->info.max_subgroup_size = 32;
   t->nir->info.min_subgroup_size = 32;

   nir_function *fn = nir_function_create(t->nir, "main");
   fn->is_entrypoint = true;
   t->impl = nir_function_impl_create(fn);
   t->impl->structured = false;
   t->b = nir_builder_at(nir_after_impl(t->impl));
   t->top = nir_builder_at(nir_before_impl(t->impl));

   if (kernel) {   /* a vertex or fragment function reads no push constants */
      struct glsl_struct_field fields[12];
      for (unsigned i = 0; i < 12; i++)
         fields[i] = (struct glsl_struct_field) { .type = glsl_uint_type(), .name = "w", .offset = (int)(4 * i) };
      t->push = nir_variable_create(t->nir, nir_var_mem_push_const,
                                    glsl_interface_type(fields, 12, GLSL_INTERFACE_PACKING_STD430, false, "grid"), "grid");
   }

   if (t->req->flags & NVMTL_AIR_NIR_TABLE_SSBO) {
      t->table_mode = nir_var_mem_ssbo;
      t->table_format = spirv.ssbo_addr_format;
   } else {
      t->table_mode = nir_var_mem_ubo;
      t->table_format = spirv.ubo_addr_format;
   }
   t->table_type = glsl_array_type(glsl_uint64_t_type(), NVMTL_AIR_NIR_MAX_BUFFERS, 8);
   t->ssbo_format = spirv.ssbo_addr_format;
   if ((t->req->flags & NVMTL_AIR_NIR_DESCRIPTORS) &&
       t->req->size >= offsetof(struct nvmtl_air_nir_request, descriptor_buffers) + sizeof t->req->descriptor_buffers) {
      t->desc_given = true;
      t->desc_buffers = t->req->descriptor_buffers;
      if (t->req->size >= offsetof(struct nvmtl_air_nir_request, descriptor_store_guarded) + sizeof t->req->descriptor_store_guarded) {
         t->desc_forms = true;
         memcpy(t->desc_bits, t->req->descriptor_elem_bits, sizeof t->desc_bits);
         t->desc_guarded = t->req->descriptor_store_guarded;
      }
   }

   if ((t->req->flags & NVMTL_AIR_NIR_A8_TARGETS) &&
       t->req->size >= offsetof(struct nvmtl_air_nir_request, a8_targets) + sizeof t->req->a8_targets)
      t->a8_targets = t->req->a8_targets;   /* round 13 */
   if (t->req->flags & NVMTL_AIR_NIR_ARGBUF)
      air_ab_detect(t, args_node);
   air_bind_arguments(t, args_node);
   if (t->req->flags & NVMTL_AIR_NIR_REFLECT)
      air_reflect(t, args_node);
   air_emit_function(t);
   if (t->rf_json && (util_dynarray_num_elements(&t->ab_texs, struct air_ab_tex) ||
                      util_dynarray_num_elements(&t->ab_samps, struct air_ab_samp))) {
      /* which embedded bindings this NIR binds per draw (the plugin's embedded plan binds those, and no texture of
       * an argument buffer the heap reads): the synthetic indices */
      char *pd = ralloc_strdup(t->mem, ",\"air_nir_per_draw\":{\"textures\":[");
      unsigned k = 0;
      util_dynarray_foreach(&t->ab_texs, struct air_ab_tex, e) {
         if (e->var)
            ralloc_asprintf_append(&pd, "%s%u", k++ ? "," : "", e->syn);
      }
      ralloc_strcat(&pd, "],\"samplers\":[");
      k = 0;
      util_dynarray_foreach(&t->ab_samps, struct air_ab_samp, e) {
         if (e->per_draw)
            ralloc_asprintf_append(&pd, "%s%u", k++ ? "," : "", e->syn);
      }
      ralloc_strcat(&pd, "]}}");
      const size_t n = strlen(t->rf_json);
      t->rf_json[n - 1] = 0;   /* the closing brace */
      t->rf_json = ralloc_asprintf(t->mem, "%s%s", t->rf_json, pd);
   }

   t->nir->info.shared_size = t->shared_size;
   t->nir->scratch_size = ALIGN_POT(t->scratch_size, 16);
   unsigned cd = util_dynarray_num_elements(&t->constant_data, uint8_t);
   if (cd) {
      t->nir->constant_data = ralloc_size(t->nir, cd);
      memcpy(t->nir->constant_data, t->constant_data.data, cd);
      t->nir->constant_data_size = cd;
   }
   if (t->shared_size > 48 * 1024)
      unsupported(t, "%u bytes of threadgroup memory", t->shared_size);

   nir_lower_goto_ifs(t->nir);
   if (t->stage == NVMTL_AIR_NIR_STAGE_FRAGMENT && air_helpers_independent(t->nir)) {
      air_guard_helpers(t->nir);
      t->fragment_flags |= NVMTL_AIR_NIR_FS_HELPERS_RETURN;
   }
   NIR_PASS(_, t->nir, nir_lower_vars_to_ssa);
   NIR_PASS(_, t->nir, nir_opt_dce);
   if (t->req->flags & NVMTL_AIR_NIR_GL_UNIFORM)
      air_gl_uniform(t);
   if (!kernel)
      nir_shader_gather_info(t->nir, nir_shader_get_entrypoint(t->nir));
   nir_validate_shader(t->nir, "after AIR to NIR");
   return t->nir;
}

/* A text module that defines one global twice (two linked modules' @__air_sampler_state of one constexpr sampler):
 * LLVM's parser refuses it. A later definition with the same type and initializer as the first (the lines equal
 * once a trailing ", align N" is set aside) is dropped; one that differs is not this frontend's to choose between.
 * The same for functions: the translator's linker appends a linked module after the entry, so the text declares a
 * linked function the entry calls and then defines it, and declares an intrinsic both modules call twice; LLVM takes
 * a name once, and the translator's reader takes the definition. A declaration of a function the text defines is
 * dropped, and a later declaration of a function declared before with the same signature (the line up to the end of
 * its parameters; the attribute groups are the entry module's after the link) is dropped; one with another signature
 * is refused. 0: nothing repeated; 1: *out (malloc'd, *out_n bytes) is the text without the repeats; -1: a global or
 * a function given twice differently, named in why. Globals are the lines that begin with '@' (a function body's
 * lines do not), functions the lines that begin with "define " or "declare ".
 * Round 15: the four globals the translator never reads are left out as it leaves them out (tools.rs
 * sanitize_ll_text_with_datalayout and native/ir is_ignored_global: a line that begins, after its leading white space,
 * with @llvm.global_ctors, @llvm.global_dtors, @llvm.used or @llvm.compiler.used), whatever they hold and however
 * often the text gives them. The translator's linker appends a linked module's @llvm.global_ctors after the entry's
 * (linked_functions.rs append_dependency_module keeps a global defined again with another line): RenderBox's
 * custom_effect_fragment lists its two static initializers and the effects linked into it list none, which this
 * frontend refused as a global defined twice (SecurityAgent, 3.0.34). The static initializers are run as the
 * translator runs them (air_fc_specialize), so nothing here reads those lines. */
static bool
air_translator_ignored_global(const char *line, size_t len)
{
   static const char *const ignored[] = { "@llvm.global_ctors", "@llvm.global_dtors", "@llvm.used",
                                          "@llvm.compiler.used" };
   size_t i = 0;
   /* str::trim_start: the white space before the line's text */
   while (i < len && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r' || line[i] == '\v' || line[i] == '\f'))
      i++;
   for (unsigned k = 0; k < ARRAY_SIZE(ignored); k++) {
      const size_t n = strlen(ignored[k]);
      if (len - i >= n && !strncmp(line + i, ignored[k], n))
         return true;
   }
   return false;
}

static size_t
air_global_def_len(const char *line, size_t len)
{
   /* the definition without a trailing ", align N" */
   size_t n = len;
   while (n && (line[n - 1] == ' ' || line[n - 1] == '\r'))
      n--;
   size_t k = n;
   while (k && line[k - 1] >= '0' && line[k - 1] <= '9')
      k--;
   if (k < n && k >= 8 && !strncmp(line + k - 8, ", align ", 8))
      return k - 8;
   return n;
}

/* the name of the function a "define " or "declare " line gives (from its '@' to its '('), and in *sig_len the length of
 * the line up to the ')' that closes its parameters; NULL when the line is not one */
static char *
air_function_line_name(void *mem, const char *line, size_t len, size_t *sig_len)
{
   if (!(len > 7 && !strncmp(line, "define ", 7)) && !(len > 8 && !strncmp(line, "declare ", 8)))
      return NULL;
   const char *at = memchr(line, '@', len);
   if (!at)
      return NULL;
   const char *p = at + 1, *end = line + len;
   if (p < end && *p == '"') {
      p++;
      while (p < end && *p != '"')
         p++;
      p++;
   } else {
      while (p < end && *p != '(')
         p++;
   }
   if (p >= end || *p != '(')
      return NULL;
   char *name = ralloc_strndup(mem, at, p - at);
   unsigned depth = 0;
   for (const char *q = p; q < end; q++) {
      if (*q == '(')
         depth++;
      else if (*q == ')' && !--depth) {
         *sig_len = (size_t)(q + 1 - line);
         return name;
      }
   }
   return NULL;
}

static int
air_dedupe_globals(const char *text, size_t size, char **out, size_t *out_n, char *why, size_t why_n)
{
   void *mem = ralloc_context(NULL);
   struct hash_table *seen = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   struct hash_table *defined = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   struct hash_table *declared = _mesa_hash_table_create(mem, _mesa_hash_string, _mesa_key_string_equal);
   struct util_dynarray drop;   /* [start, end) of each line to leave out */
   util_dynarray_init(&drop, mem);
   int r = 0;
   /* the functions the text defines */
   for (size_t at = 0; at < size;) {
      const char *line = text + at;
      const char *nl = memchr(line, '\n', size - at);
      const size_t len = nl ? (size_t)(nl - line) : size - at;
      size_t sig = 0;
      char *name = len > 7 && !strncmp(line, "define ", 7) ? air_function_line_name(mem, line, len, &sig) : NULL;
      if (name)
         _mesa_hash_table_insert(defined, name, name);
      at += len + (nl ? 1 : 0);
   }
   for (size_t at = 0; at < size;) {
      const char *line = text + at;
      const char *nl = memchr(line, '\n', size - at);
      const size_t len = nl ? (size_t)(nl - line) : size - at;
      const size_t next = at + len + (nl ? 1 : 0);
      if (air_translator_ignored_global(line, len)) {
         util_dynarray_append(&drop, at);
         util_dynarray_append(&drop, next);
         r = 1;
         at = next;
         continue;
      }
      size_t sig = 0;
      char *fname = len > 8 && !strncmp(line, "declare ", 8) ? air_function_line_name(mem, line, len, &sig) : NULL;
      if (fname) {
         struct hash_entry *e = _mesa_hash_table_search(declared, fname);
         if (_mesa_hash_table_search(defined, fname) ||
             (e && strlen((const char *)e->data) == sig && !memcmp(e->data, line, sig))) {
            util_dynarray_append(&drop, at);
            util_dynarray_append(&drop, next);
            r = 1;
         } else if (e) {
            snprintf(why, why_n, "the text declares the function %s twice, differently", fname);
            r = -1;
            break;
         } else
            _mesa_hash_table_insert(declared, fname, ralloc_strndup(mem, line, sig));
      }
      if (len > 1 && line[0] == '@') {
         const char *eq = NULL;
         for (size_t i = 1; i + 2 < len; i++) {
            if (line[i] == '"') {
               while (++i < len && line[i] != '"')
                  ;
               continue;
            }
            if (line[i] == ' ' && line[i + 1] == '=' && line[i + 2] == ' ') {
               eq = line + i;
               break;
            }
         }
         if (eq) {
            char *name = ralloc_strndup(mem, line, eq - line);
            const size_t def = air_global_def_len(line, len);
            struct hash_entry *e = _mesa_hash_table_search(seen, name);
            if (!e) {
               char *body = ralloc_strndup(mem, line, def);
               _mesa_hash_table_insert(seen, name, body);
            } else if (strlen((const char *)e->data) == def && !memcmp(e->data, line, def)) {
               util_dynarray_append(&drop, at);
               util_dynarray_append(&drop, next);
               r = 1;
            } else {
               snprintf(why, why_n, "the text defines the global %s twice, differently", name);
               r = -1;
               break;
            }
         }
      }
      at = next;
   }
   if (r == 1) {
      const unsigned n = util_dynarray_num_elements(&drop, size_t) / 2;
      const size_t *d = util_dynarray_begin(&drop);
      char *o = malloc(size + 1);
      size_t w = 0, from = 0;
      if (!o) {
         snprintf(why, why_n, "no memory for the text without its repeated globals");
         r = -1;
      } else {
         for (unsigned i = 0; i < n; i++) {
            memcpy(o + w, text + from, d[2 * i] - from);
            w += d[2 * i] - from;
            from = d[2 * i + 1];
         }
         memcpy(o + w, text + from, size - from);
         w += size - from;
         o[w] = 0;
         *out = o;
         *out_n = w;
      }
   }
   ralloc_free(mem);
   return r;
}

void nvmtl_air_nir_free_v1(void *nir);
int nvmtl_air_to_nir_v1(void *device, const struct nvmtl_air_nir_request *req, struct nvmtl_air_nir_result *res);
void *nvmtl_air_nir_clone_v1(void *nir, const uint32_t local_size[3]);
int nvmtl_air_nir_serialize_v1(void *nir, void **data, size_t *size);
void *nvmtl_air_nir_deserialize_v1(void *device, const void *data, size_t size);
int nvmtl_air_nir_version_v1(void);

__attribute__((visibility("default"))) int
nvmtl_air_nir_version_v1(void)
{
   return NVMTL_AIR_NIR_VERSION;
}

/* The kernel for another threadgroup size: the translation reads the size only through nir_load_workgroup_size, which
 * NVK lowers from the shader's workgroup size, so a copy with that size changed is the kernel translated for it. */
__attribute__((visibility("default"))) void *
nvmtl_air_nir_clone_v1(void *nir, const uint32_t local_size[3])
{
   if (!nir || !local_size || !local_size[0] || !local_size[1] || !local_size[2] ||
       (uint64_t)local_size[0] * local_size[1] * local_size[2] > 1024)
      return NULL;
   nir_shader *copy = nir_shader_clone(NULL, (nir_shader *)nir);
   if (!copy)
      return NULL;
   for (unsigned i = 0; i < 3; i++)
      copy->info.workgroup_size[i] = local_size[i];
   return copy;
}

/* A result's shader as bytes, for the plugin's shader cache; only this build of NVK reads them back. */
__attribute__((visibility("default"))) int
nvmtl_air_nir_serialize_v1(void *nir, void **data, size_t *size)
{
   if (!nir || !data || !size)
      return -1;
   struct blob b;
   blob_init(&b);
   nir_serialize(&b, (const nir_shader *)nir, false);
   if (b.out_of_memory) {
      blob_finish(&b);
      return -1;
   }
   blob_finish_get_buffer(&b, data, size);
   return 0;
}

__attribute__((visibility("default"))) void *
nvmtl_air_nir_deserialize_v1(void *device, const void *data, size_t size)
{
   if (!device || !data || !size)
      return NULL;
   VK_FROM_HANDLE(vk_device, dev, (VkDevice)device);
   if (!dev->shader_ops || !dev->shader_ops->get_nir_options)
      return NULL;
   /* A driver's NIR options vary by stage and robustness only (vk_shader.h), and the stage is read from the blob:
    * it is read with the compute stage's, then given its own stage's at the device's robustness (the blob was made by
    * nvmtl_air_to_nir_v1 on this device). nir_deserialize only stores the pointer. */
   struct vk_pipeline_robustness_state rs;
   vk_pipeline_robustness_state_fill(&dev->robustness_state, &rs, NULL, NULL);
   struct blob_reader r;
   blob_reader_init(&r, data, size);
   nir_shader *nir = nir_deserialize(NULL, dev->shader_ops->get_nir_options(dev->physical, MESA_SHADER_COMPUTE, &rs), &r);
   if (!nir || r.overrun || r.current != r.end) {
      ralloc_free(nir);
      return NULL;
   }
   nir->options = dev->shader_ops->get_nir_options(dev->physical, nir->info.stage, &rs);
   return nir;
}

__attribute__((visibility("default"))) void
nvmtl_air_nir_free_v1(void *nir)
{
   ralloc_free(nir);
}

__attribute__((visibility("default"))) int
nvmtl_air_to_nir_v1(void *device, const struct nvmtl_air_nir_request *req, struct nvmtl_air_nir_result *res)
{
   if (!res || res->size < offsetof(struct nvmtl_air_nir_result, message) + 16)
      return NVMTL_AIR_NIR_BAD_REQUEST;
   /* both structs start with their size: an older caller's shorter result gets what it has room for */
   char *message = res->message;
   size_t message_len = res->size - offsetof(struct nvmtl_air_nir_result, message);
   if (message_len > sizeof res->message)
      message_len = sizeof res->message;
   const uint32_t res_size = MIN2(res->size, (uint32_t)sizeof *res);
   memset(res, 0, res_size);
   res->size = res_size;
   message[0] = 0;

   if (!device || !req || req->size < NVMTL_AIR_NIR_REQUEST_V1_SIZE || !req->bitcode || !req->bitcode_size || !req->llvm_library ||
       !req->local_size[0] || !req->local_size[1] || !req->local_size[2] ||
       (uint64_t)req->local_size[0] * req->local_size[1] * req->local_size[2] > 1024) {
      snprintf(message, message_len, "bad request");
      return res->status = NVMTL_AIR_NIR_BAD_REQUEST;
   }
   VK_FROM_HANDLE(vk_device, dev, (VkDevice)device);
   if (!dev->shader_ops || !dev->shader_ops->get_nir_options || !dev->shader_ops->get_spirv_options) {
      snprintf(message, message_len, "the device gives no shader options");
      return res->status = NVMTL_AIR_NIR_BAD_REQUEST;
   }
   if (!air_llvm_open(req->llvm_library, message, message_len))
      return res->status = NVMTL_AIR_NIR_NO_LLVM;

   /* the robustness the pipeline is created with: the table's address format depends on it */
   struct vk_pipeline_robustness_state rs;
   const VkPipelineRobustnessCreateInfoEXT unchecked = {
      VK_STRUCTURE_TYPE_PIPELINE_ROBUSTNESS_CREATE_INFO_EXT, NULL, VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT,
      VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DISABLED_EXT, VK_PIPELINE_ROBUSTNESS_BUFFER_BEHAVIOR_DEVICE_DEFAULT_EXT,
      VK_PIPELINE_ROBUSTNESS_IMAGE_BEHAVIOR_DEVICE_DEFAULT_EXT };
   vk_pipeline_robustness_state_fill(&dev->robustness_state, &rs,
                                     (req->flags & NVMTL_AIR_NIR_UNCHECKED) ? &unchecked : NULL, NULL);

   /* on the heap: what changes between setjmp and longjmp must not live in this frame */
   struct air_tr *t = rzalloc(NULL, struct air_tr);
   if (!t)
      return res->status = NVMTL_AIR_NIR_NO_MEMORY;
   t->req = req;
   t->message = message;
   t->message_len = message_len;
   t->mem = t;
   t->values = _mesa_pointer_hash_table_create(t);
   t->blocks = _mesa_pointer_hash_table_create(t);
   t->globals = _mesa_pointer_hash_table_create(t);
   util_dynarray_init(&t->phis, t);
   util_dynarray_init(&t->statics, t);
   util_dynarray_init(&t->constant_data, t);
   util_dynarray_init(&t->ab_texs, t);
   util_dynarray_init(&t->ab_samps, t);
   util_dynarray_init(&t->ab_fields, t);
   util_dynarray_init(&t->heap_vars, t);

   LLVMContextRef ctx = L.LLVMContextCreate();
   /* without a handler of its own, LLVM ends the process on a bitcode error */
   L.LLVMContextSetDiagnosticHandler(ctx, air_llvm_diagnostic, t);
   /* LLVM's copy ends in the 0 its text parser wants. The text parser takes the buffer (on a failure too), so it is
    * disposed of here only after the bitcode reader; neither variable changes between setjmp and longjmp. */
   const bool text = (req->flags & NVMTL_AIR_NIR_TEXT_IR) != 0;
   char *deduped = NULL, dedupe_why[160] = "";
   size_t deduped_n = 0;
   const int dedupe = text ? air_dedupe_globals(req->bitcode, req->bitcode_size, &deduped, &deduped_n, dedupe_why,
                                                sizeof dedupe_why) : 0;
   LLVMMemoryBufferRef buf = dedupe < 0 ? NULL :
                             L.LLVMCreateMemoryBufferWithMemoryRangeCopy(deduped ? deduped : req->bitcode,
                                                                         deduped ? deduped_n : req->bitcode_size, "air");
   free(deduped);
   if (setjmp(t->fail) == 0) {
      if (dedupe < 0)
         air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "the text IR does not parse: %s", dedupe_why);
      if (buf && text) {
         char *msg = NULL;
         if (L.LLVMParseIRInContext(ctx, buf, &t->module, &msg)) {
            snprintf(t->llvm_error, sizeof t->llvm_error, "%s", msg ? msg : "?");
            if (msg)
               L.LLVMDisposeMessage(msg);
            air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "the text IR does not parse: %s", t->llvm_error);
         }
         if (msg)
            L.LLVMDisposeMessage(msg);
      } else if (!buf || L.LLVMParseBitcodeInContext2(ctx, buf, &t->module))
         air_refuse(t, NVMTL_AIR_NIR_BAD_AIR, "the bitcode does not parse%s%s", t->llvm_error[0] ? ": " : "",
                    t->llvm_error);
      bool fold = air_fc_specialize(t, ctx);
      if (req->flags & (NVMTL_AIR_NIR_REFLECT | NVMTL_AIR_NIR_ARGBUF))
         air_rf_before_passes(t);
      air_dd_before_passes(t);
      air_ib_before_passes(t);
      if (req->flags & NVMTL_AIR_NIR_ARGBUF)
         t->ab_texcalls = air_ab_texcalls(t);
      const char *dump_fc = getenv("NVMTL_AIR_NIR_DUMP_FC");   /* the module once the function constants are in */
      if (dump_fc && *dump_fc) {
         FILE *f = fopen(dump_fc, "w");
         char *text = f ? L.LLVMPrintModuleToString(t->module) : NULL;
         if (text) {
            fputs(text, f);
            L.LLVMDisposeMessage(text);
         }
         if (f)
            fclose(f);
      }
      if (!(req->flags & NVMTL_AIR_NIR_NO_PASSES))
         air_run_passes(t, ctx, fold);
      t->out = air_translate(t, dev, &rs);
      t->status = NVMTL_AIR_NIR_OK;
   } else if (t->nir) {
      ralloc_free(t->nir);
      t->nir = NULL;
      t->out = NULL;
   }
   if (t->module)
      L.LLVMDisposeModule(t->module);
   if (buf && !text)
      L.LLVMDisposeMemoryBuffer(buf);
   L.LLVMContextDispose(ctx);

   res->status = t->status;
   res->nir = t->out;
   res->buffer_mask = t->buffer_mask;
   res->shared_bytes = t->shared_size;
   res->scratch_bytes = t->scratch_size;
   res->instructions = t->instructions;
   if (res->size >= offsetof(struct nvmtl_air_nir_result, static_samplers) + sizeof res->static_samplers && t->out) {
      memcpy(res->texture_mask, t->texture_mask, sizeof t->texture_mask);
      memcpy(res->storage_mask, t->storage_mask, sizeof t->storage_mask);
      memcpy(res->texbuf_mask, t->texbuf_mask, sizeof t->texbuf_mask);
      memcpy(res->stexbuf_mask, t->stexbuf_mask, sizeof t->stexbuf_mask);
      res->sampler_mask = t->sampler_mask;
      unsigned n = 0;
      util_dynarray_foreach(&t->statics, struct air_sampler *, ps) {
         if (n < ARRAY_SIZE(res->static_samplers)) {
            res->static_samplers[n].slot = (*ps)->slot;
            res->static_samplers[n].words[0] = (*ps)->words[0];
            res->static_samplers[n].words[1] = (*ps)->words[1];
         }
         n++;
      }
      res->static_sampler_count = n;
   }
   if (res->size >= offsetof(struct nvmtl_air_nir_result, global_align) + sizeof res->global_align && t->out)
      res->global_align = t->global_align;
   if (res->size >= offsetof(struct nvmtl_air_nir_result, reserved4) + sizeof res->reserved4 && t->out) {
      res->stage = t->stage;
      res->vertex_inputs = t->vertex_inputs;
      memcpy(res->vertex_input_kind, t->vertex_input_kind, sizeof res->vertex_input_kind);
      res->varyings = t->varyings;
      res->color_outputs = t->color_outputs;
      res->fragment_flags = t->fragment_flags;
   }
   if (res->size >= offsetof(struct nvmtl_air_nir_result, resource_flags) + sizeof res->resource_flags && t->out) {
      res->color_inputs = t->color_inputs;
      res->resource_flags = (t->heap_textures ? NVMTL_AIR_NIR_RES_HEAP : 0) |
                            (t->desc_mask ? NVMTL_AIR_NIR_RES_DESCRIPTORS : 0) |
                            (t->kept_self ? NVMTL_AIR_NIR_RES_KEPT_SELF : 0) |
                            (t->si_zero || t->ib_zero || t->reflect_kept ? NVMTL_AIR_NIR_RES_NO_PIPELINE : 0);
   }
   if (res->size >= offsetof(struct nvmtl_air_nir_result, descriptor_wanted) + sizeof res->descriptor_wanted) {
      res->descriptor_mask = t->out ? t->desc_mask : 0;
      res->descriptor_wanted = t->desc_wanted;   /* on a refusal too: the plugin asks again */
   }
   if (res->size >= offsetof(struct nvmtl_air_nir_result, tess_inputs) + sizeof res->tess_inputs) {
      res->tess_domain = t->out && t->tess ? t->tess_domain : 0;
      res->tess_control_points = t->out && t->tess ? t->tess_cps : 0;
      res->tess_patch_id_location = t->out && t->tess ? t->tess_pid_loc : ~0u;
      res->tess_input_count = t->out && t->tess ? t->tess_nin : 0;
      for (unsigned i = 0; i < res->tess_input_count; i++) {
         res->tess_inputs[i].location = t->tess_in[i].location;
         res->tess_inputs[i].patch = t->tess_in[i].patch;
         res->tess_inputs[i].kind = t->tess_in[i].kind;
         res->tess_inputs[i].components = t->tess_in[i].components;
         res->tess_inputs[i].array_length = t->tess_in[i].array_length;
      }
   }
   if (res->size >= offsetof(struct nvmtl_air_nir_result, gl_uniform_extent) + sizeof res->gl_uniform_extent)
      res->gl_uniform_extent = t->out ? t->gl_extent : 0;
   if (res->size >= offsetof(struct nvmtl_air_nir_result, reflection_why) + sizeof res->reflection_why &&
       (req->flags & NVMTL_AIR_NIR_REFLECT) && t->out) {
      if (t->rf_json) {
         const size_t n = strlen(t->rf_json);
         res->reflection = malloc(n + 1);
         if (res->reflection) {
            memcpy(res->reflection, t->rf_json, n + 1);
            res->reflection_size = n;
         } else
            snprintf(res->reflection_why, sizeof res->reflection_why, "out of memory");
      } else
         snprintf(res->reflection_why, sizeof res->reflection_why, "%s", t->rf_why ? t->rf_why : "not reflected");
   }
   if (t->out)
      snprintf(message, message_len, "%s: %u instructions, buffers 0x%x, %u B threadgroup, %u B thread%s%s",
               t->out->info.name, t->instructions, t->buffer_mask, t->shared_size, t->scratch_size,
               (t->fragment_flags & NVMTL_AIR_NIR_FS_HELPERS_RETURN) ? ", helper invocations return" : "",
               t->desc_mask ? ", descriptor buffers" : "");
   ralloc_free(t);
   return res->status;
}
