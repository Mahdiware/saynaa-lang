/*
 * Fatal-error boundary regression test.
 *
 * The VM's fatal state represents an internal invariant failure and must never
 * enter ordinary script catch handling. Deliberately corrupting VM memory from
 * a script is unsafe and non-deterministic, so this test drives the boundary
 * through the same macro the VM uses (VM_SET_FATAL_ERROR) from a native
 * callback. It also checks that recoverable errors still travel through the
 * normal exception path and that a fresh VM/execution starts clean.
 */

#include "../../src/runtime/saynaa_vm.h"
#include "../../src/saynaa/saynaa.h"
#include "../../src/shared/saynaa_value.h"

#include <stdio.h>
#include <string.h>

static char g_stdout[8192];
static char g_stderr[8192];

static void captureOut(VM* vm, const char* str) {
  (void) vm;
  strncat(g_stdout, str, sizeof(g_stdout) - strlen(g_stdout) - 1);
}

static void captureErr(VM* vm, const char* str) {
  (void) vm;
  strncat(g_stderr, str, sizeof(g_stderr) - strlen(g_stderr) - 1);
}

static Configuration testConfig(void) {
  Configuration config = NewConfiguration();
  config.stdout_write = captureOut;
  config.stderr_write = captureErr;
  return config;
}

static void resetCapture(void) {
  g_stdout[0] = '\0';
  g_stderr[0] = '\0';
}

static bool has(const char* haystack, const char* needle) {
  return strstr(haystack, needle) != NULL;
}

static int failures = 0;

static void check(bool condition, const char* what) {
  if (!condition) {
    failures++;
    fprintf(stderr, "FAIL: %s\n", what);
  } else {
    printf("ok: %s\n", what);
  }
}

/*****************************************************************************/
/* NATIVE PROBES                                                              */
/*****************************************************************************/

// Reports the fiber state visible at the start of a normal script execution.
static void nativeCleanStatus(VM* vm) {
  if (vm->fiber == NULL) {
    SetRuntimeError(vm, "No active fiber.");
    return;
  }
  if (GetExecutionStatus(vm) == EXECUTION_OK
      && !HasFatalError(vm) && !HasPendingException(vm)
      && IS_NULL(vm->fiber->exception) && vm->fiber->try_stack == NULL)
    captureOut(vm, "CLEAN-STATUS\n");
  else
    captureOut(vm, "DIRTY-STATUS\n");
}

// A recoverable error raised from native code must be catchable by a script.
static void nativeRecoverable(VM* vm) {
  SetRuntimeError(vm, "recoverable from native");
}

// A fatal failure simulated at the exact status transition used by the VM for
// corrupted stack/frame/bytecode invariants.
static void nativeFatal(VM* vm) {
  String* msg = newString(vm, "simulated internal invariant failure");
  if (msg == NULL)
    return;
  VM_SET_FATAL_ERROR(vm, msg);
  // The explicit flag is authoritative and the null exception is its redundant
  // invariant. Both must be visible before control returns to the interpreter.
  if (vm->fiber->fatal_error && IS_NULL(vm->fiber->exception))
    captureOut(vm, "FATAL-STATE-SET\n");
}

// Nested VM execution boundary: RunStringPcall must not erase or swallow a
// fatal failure produced by a script invoked from native code.
static void nativeNestedFatal(VM* vm) {
  Result result = RunStringPcall(vm, "triggerFatal()");
  // A native callback can keep executing C code after a nested failure, but
  // the fatal state must have travelled back to this fiber so the enclosing
  // script is aborted instead of resuming normally.
  if (result != RESULT_SUCCESS && vm->fiber != NULL && vm->fiber->fatal_error)
    captureOut(vm, "NESTED-FATAL-PROPAGATED\n");
  else
    captureOut(vm, "NESTED-FATAL-LOST\n");
}

/*****************************************************************************/
/* TESTS                                                                      */
/*****************************************************************************/

int main(void) {
  /*** 1. Clean status and recoverable catch ***/
  {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);
    // Builtin registration may create a bootstrap fiber. It must still be in
    // the clean state: no error, no pending exception, no fatal marker.
    check(vm != NULL && GetExecutionStatus(vm) == EXECUTION_OK,
          "fresh VM reports a clean execution status");
    check(vm != NULL && vm->fiber != NULL && !HasFatalError(vm)
              && IS_NULL(vm->fiber->exception) && vm->fiber->error == NULL,
          "fresh VM has clean bootstrap fiber status");
    RegisterBuiltinFn(vm, "statusProbe", nativeCleanStatus, 0, "");
    RegisterBuiltinFn(vm, "recoverable", nativeRecoverable, 0, "");

    resetCapture();
    Result result = RunString(vm,
                              "statusProbe()\n"
                              "try\n"
                              "  recoverable()\n"
                              "catch RuntimeError as err\n"
                              "  print(\"RECOVERABLE-CAUGHT\")\n"
                              "end\n");
    check(result == RESULT_SUCCESS, "recoverable native error is catchable");
    check(GetExecutionStatus(vm) == EXECUTION_OK,
          "public API reports EXECUTION_OK after a caught exception");
    check(has(g_stdout, "CLEAN-STATUS"), "execution starts with clean fiber status");
    check(has(g_stdout, "RECOVERABLE-CAUGHT"), "recoverable error reached a catch handler");
    check(!has(g_stderr, "Fatal"), "recoverable error is not reported as fatal");
    FreeVM(vm);
    check(true, "cleanup after successful execution is safe");
  }

  /*** 2. Fatal state is distinct and cannot be caught ***/
  {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);
    RegisterBuiltinFn(vm, "triggerFatal", nativeFatal, 0, "");

    resetCapture();
    Result result = RunString(vm,
                              "try\n"
                              "  triggerFatal()\n"
                              "catch BaseException as err\n"
                              "  print(\"FATAL-WAS-CAUGHT\")\n"
                              "end\n"
                              "print(\"FATAL-CONTINUED\")\n");
    check(result != RESULT_SUCCESS, "fatal failure aborts execution");
    check(GetExecutionStatus(vm) == EXECUTION_FATAL && HasFatalError(vm)
              && !HasPendingException(vm),
          "public API reports EXECUTION_FATAL without a catchable exception");
    check(GetErrorMessage(vm) != NULL && has(GetErrorMessage(vm), "simulated"),
          "public API exposes the fatal message after the fiber is unwound");
    check(has(g_stdout, "FATAL-STATE-SET"), "fatal flag and null exception are set");
    check(!has(g_stdout, "FATAL-WAS-CAUGHT"), "fatal state cannot enter a catch handler");
    check(!has(g_stdout, "FATAL-CONTINUED"), "fatal errors cannot silently continue");
    check(has(g_stderr, "Fatal internal error"), "fatal failure is reported distinctly");
    FreeVM(vm);
    check(true, "cleanup after fatal failure is safe");
  }

  /*** 3. pcall() must not convert a fatal failure into a value ***/
  {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);
    RegisterBuiltinFn(vm, "triggerFatal", nativeFatal, 0, "");

    resetCapture();
    Result result = RunString(vm,
                              "r = pcall(triggerFatal)\n"
                              "print(\"PCALL-CONTINUED\")\n");
    check(result != RESULT_SUCCESS, "pcall does not succeed after a fatal failure");
    check(!has(g_stdout, "PCALL-CONTINUED"), "pcall cannot swallow a fatal failure");
    FreeVM(vm);
  }

  /*** 4. Nested VM boundary propagates fatal state outwards ***/
  {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);
    RegisterBuiltinFn(vm, "triggerFatal", nativeFatal, 0, "");
    RegisterBuiltinFn(vm, "nestedFatal", nativeNestedFatal, 0, "");

    resetCapture();
    Result result = RunString(vm,
                              "try\n"
                              "  nestedFatal()\n"
                              "catch BaseException as err\n"
                              "  print(\"NESTED-WAS-CAUGHT\")\n"
                              "end\n"
                              "print(\"OUTER-CONTINUED\")\n");
    check(result != RESULT_SUCCESS, "nested fatal failure aborts outer execution");
    check(GetExecutionStatus(vm) == EXECUTION_FATAL,
          "public API reports fatal after a nested VM failure");
    check(has(g_stdout, "NESTED-FATAL-PROPAGATED"),
          "nested fatal state reaches the native caller fiber");
    check(!has(g_stdout, "NESTED-FATAL-LOST"),
          "nested fatal state is not erased at the native boundary");
    check(!has(g_stdout, "NESTED-WAS-CAUGHT"), "nested fatal state cannot be caught");
    check(!has(g_stdout, "OUTER-CONTINUED"), "outer script cannot continue after nested fatal");
    FreeVM(vm);
  }

  /*** 5. A new VM starts clean after an earlier fatal failure ***/
  {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);
    RegisterBuiltinFn(vm, "triggerFatal", nativeFatal, 0, "");
    resetCapture();
    (void) RunString(vm, "triggerFatal()\n");
    FreeVM(vm);

    VM* fresh = NewVM(&config);
    RegisterBuiltinFn(fresh, "statusProbe", nativeCleanStatus, 0, "");
    resetCapture();
    Result result = RunString(fresh, "statusProbe()\n");
    check(result == RESULT_SUCCESS, "independent VM execution succeeds after fatal failure");
    check(has(g_stdout, "CLEAN-STATUS"), "independent execution has clean status");
    FreeVM(fresh);
  }

  if (failures > 0) {
    printf("\n%d fatal-boundary check(s) failed\n", failures);
    return 1;
  }
  printf("\nAll fatal-boundary checks passed\n");
  return 0;
}
