/*
 * Public C API regression test.
 *
 * This file deliberately includes only the public saynaa.h header. It checks
 * that embedders can tell success, a recoverable language exception and a
 * subsequent clean run apart without touching Fiber internals. The fatal
 * boundary is covered by fatal_boundary.c, which uses the internal macro only
 * to *inject* the failure and then asserts through these public accessors.
 *
 * Creating and destroying several VMs here also acts as a LeakSanitizer
 * regression test for the VM-owned scratch buffers.
 */

#include "saynaa/saynaa.h"

#include <stdio.h>
#include <string.h>

static char g_stdout[8192];

static void captureOut(VM* vm, const char* str) {
  (void) vm;
  strncat(g_stdout, str, sizeof(g_stdout) - strlen(g_stdout) - 1);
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

static Configuration testConfig(void) {
  Configuration config = NewConfiguration();
  config.stdout_write = captureOut;
  config.stderr_write = NULL; // protected runs must not print diagnostics.
  return config;
}

static bool has(const char* needle) {
  return strstr(g_stdout, needle) != NULL;
}

int main(void) {
  for (int round = 0; round < 3; round++) {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);

    // A newly created VM has a bootstrap fiber and therefore reports a clean
    // (not fatal, not pending-exception) status.
    check(GetExecutionStatus(vm) == EXECUTION_OK,
          "fresh VM has a clean public execution status");
    check(!HasFatalError(vm) && !HasPendingException(vm)
              && GetErrorMessage(vm) == NULL,
          "fresh VM has no fatal or pending error");

    g_stdout[0] = '\0';
    check(RunString(vm, "print(\"public-ok\")") == RESULT_SUCCESS,
          "public source execution succeeds");
    check(has("public-ok"), "public execution output is observable");
    check(GetExecutionStatus(vm) == EXECUTION_OK && GetErrorMessage(vm) == NULL,
          "successful execution reports EXECUTION_OK");

    // An uncaught language exception is recoverable: hosts can tell it apart
    // from success and read its message, but it is never reported as fatal.
    check(RunString(vm, "raise ValueError(\"public-boom\")")
              == RESULT_RUNTIME_ERROR,
          "uncaught language exception returns a runtime error");
    check(GetExecutionStatus(vm) == EXECUTION_EXCEPTION,
          "uncaught language exception reports EXECUTION_EXCEPTION");
    check(HasPendingException(vm) && !HasFatalError(vm),
          "public predicates classify a language exception correctly");
    check(GetErrorMessage(vm) != NULL && strstr(GetErrorMessage(vm), "public-boom"),
          "public API exposes the exception message after unwinding");

    // Protected source execution is also recoverable and must not suppress
    // the status for an embedder that asks about the last operation.
    check(RunStringPcall(vm, "raise RuntimeError(\"protected-boom\")")
              == RESULT_RUNTIME_ERROR,
          "protected execution reports failure for a language exception");
    check(GetExecutionStatus(vm) == EXECUTION_EXCEPTION,
          "protected execution still reports EXECUTION_EXCEPTION");
    check(GetErrorMessage(vm) != NULL
              && strstr(GetErrorMessage(vm), "protected-boom"),
          "protected execution retains the recoverable exception message");

    // Each top-level operation starts with a clean snapshot.
    g_stdout[0] = '\0';
    check(RunString(vm, "print(\"public-clean\")") == RESULT_SUCCESS,
          "execution after an exception succeeds");
    check(has("public-clean") && GetExecutionStatus(vm) == EXECUTION_OK,
          "successful run resets the public status snapshot");

    FreeVM(vm);
  }

  check(GetExecutionStatus(NULL) == EXECUTION_NONE,
        "NULL VM reports EXECUTION_NONE");
  check(!HasFatalError(NULL) && !HasPendingException(NULL)
            && GetErrorMessage(NULL) == NULL,
        "NULL VM predicates are safe");

  if (failures > 0) {
    printf("\n%d public-API check(s) failed\n", failures);
    return 1;
  }
  printf("\nAll public-API checks passed\n");
  return 0;
}
