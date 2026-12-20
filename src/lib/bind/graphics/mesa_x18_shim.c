#include <dlfcn.h>

/* LLVM C API opaque handles. Resolve the implementation in the guest's
 * own libLLVM so the shim does not depend on an LLVM SONAME. */
typedef struct LLVMOpaqueModule *LLVMModuleRef;
typedef struct LLVMOpaqueType *LLVMTypeRef;
typedef struct LLVMOpaqueValue *LLVMValueRef;

typedef void (*add_target_attr_fn)(LLVMValueRef, const char *, const char *);

/* Lazy so the shim can be preloaded before libLLVM is loaded (or in
 * programs that never use Mesa's LLVM JIT). */
static add_target_attr_fn target_attr(void) {
  static add_target_attr_fn fn;
  static int tried;
  if (!tried) {
    fn = (add_target_attr_fn)dlsym(RTLD_DEFAULT, "LLVMAddTargetDependentFunctionAttr");
    if (!fn)
      fn = (add_target_attr_fn)dlsym(RTLD_NEXT, "LLVMAddTargetDependentFunctionAttr");
    tried = 1;
  }
  return fn;
}

LLVMValueRef LLVMAddFunction(LLVMModuleRef module, const char *name,
                             LLVMTypeRef type) {
  typedef LLVMValueRef (*add_function_fn)(LLVMModuleRef, const char *, LLVMTypeRef);
  add_function_fn add_function = (add_function_fn)dlsym(RTLD_NEXT, "LLVMAddFunction");
  /* Mesa may have loaded libLLVM with RTLD_LOCAL; fall back to the global
   * scope and, if the symbol is still hidden, do not abort the process. */
  if (!add_function)
    add_function = (add_function_fn)dlsym(RTLD_DEFAULT, "LLVMAddFunction");
  if (!add_function)
    return 0;

  LLVMValueRef function = add_function(module, name, type);
  /* Linux lets LLVM allocate x18; Darwin reserves it and can clear it
   * during a kernel transition. Keep it out of newly generated code. */
  add_target_attr_fn attr = target_attr();
  if (attr)
    attr(function, "target-features", "+reserve-x18");
  return function;
}
