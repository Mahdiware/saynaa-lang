/*
 * REPL regression tests.
 *
 * These drive the real RunREPL() input/submission loop through a scripted
 * stdin_read callback. Script files cannot exercise incomplete input,
 * continuation prompts, cancellation or recovery between submissions, so they
 * are not a substitute for this harness.
 */

#include "saynaa/saynaa.h"

#include "../src/shared/saynaa_repl.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CAP 16384

static char g_out[CAP];
static char g_err[CAP];

static int g_failures;
static int g_checks;

static void append(char* dst, const char* str) {
  size_t len = strlen(dst);
  size_t n = strlen(str);
  if (len + n >= CAP)
    n = CAP - len - 1;
  memcpy(dst + len, str, n);
  dst[len + n] = '\0';
}

static void captureOut(VM* vm, const char* str) {
  (void) vm;
  append(g_out, str);
}

static void captureErr(VM* vm, const char* str) {
  (void) vm;
  append(g_err, str);
}

static void check(bool condition, const char* what) {
  g_checks++;
  if (condition) {
    printf("ok: %s\n", what);
  } else {
    g_failures++;
    fprintf(stderr, "FAIL: %s\n", what);
  }
}

static int countOf(const char* haystack, const char* needle) {
  int count = 0;
  size_t n = strlen(needle);
  for (const char* p = haystack; *p != '\0'; p++) {
    if (n > 0 && strncmp(p, needle, n) == 0) {
      count++;
      p += n - 1;
    }
  }
  return count;
}

static bool contains(const char* haystack, const char* needle) {
  return strstr(haystack, needle) != NULL;
}

typedef struct {
  const char** lines;
  int count;
  int index;
  int cancel_at;  // Index that simulates SIGINT by returning NULL.
  bool eof_null;  // Return NULL at EOF instead of the EOF-byte marker.
  bool verify_status;
} Script;

static Script g_script;

static char* duplicate(const char* str, size_t length) {
  char* copy = (char*) malloc(length + 1);
  memcpy(copy, str, length);
  copy[length] = '\0';
  return copy;
}

static char* scriptRead(VM* vm) {
  if (g_script.verify_status && g_script.index == 1) {
    // After the NameError submission the public API must report a recoverable
    // exception with its message, not a fatal error.
    check(GetExecutionStatus(vm) == EXECUTION_EXCEPTION,
          "status after NameError is EXECUTION_EXCEPTION");
    check(HasPendingException(vm) && !HasFatalError(vm),
          "NameError is pending but not fatal");
    check(GetErrorMessage(vm) != NULL && contains(GetErrorMessage(vm), "jssss"),
          "NameError message remains queryable");
  }
  if (g_script.verify_status && g_script.index == 2) {
    check(GetExecutionStatus(vm) == EXECUTION_OK,
          "status snapshot is clean after the next submission");
    check(!HasPendingException(vm) && GetErrorMessage(vm) == NULL,
          "no stale pending error after NameError recovery");
  }

  if (g_script.index == g_script.cancel_at && g_script.cancel_at >= 0) {
    g_script.index++;
    RequestReplInterrupt();
    return NULL; // Same shape as a read interrupted by Ctrl+C.
  }
  if (g_script.index < g_script.count) {
    const char* line = g_script.lines[g_script.index++];
    return duplicate(line, strlen(line));
  }
  if (g_script.eof_null)
    return NULL;
  return duplicate("\xff", 1); // Last byte EOF ends the REPL cleanly.
}

static void runScenario(const char* name, const char** lines, int count,
                        int cancel_at, bool eof_null, bool verify_status) {
  printf("\n-- %s --\n", name);
  g_out[0] = '\0';
  g_err[0] = '\0';

  g_script.lines = lines;
  g_script.count = count;
  g_script.index = 0;
  g_script.cancel_at = cancel_at;
  g_script.eof_null = eof_null;
  g_script.verify_status = verify_status;

  Configuration config = NewConfiguration();
  config.stdout_write = captureOut;
  config.stderr_write = captureErr;
  config.stdin_read = scriptRead;

  VM* vm = NewVM(&config);
  check(RunREPL(vm) == RESULT_SUCCESS, "REPL exits cleanly at EOF");

  if (verify_status) {
    check(GetExecutionStatus(vm) == EXECUTION_OK,
          "final public status is clean after recovery");
    check(!HasPendingException(vm) && !HasFatalError(vm),
          "final public predicates report no error");
  }
  FreeVM(vm);
}

int main(void) {
  {
    const char* lines[] = {
        "function name(you)",
        "  print(\"you name is $you\")",
        "end",
        "name(\"mohaan\")",
    };
    runScenario("multiline function definition", lines, 4, -1, false, false);
    check(contains(g_out, "you name is mohaan"),
          "function interpolation resolves the parameter");
    check(countOf(g_out, "... ") == 2, "function body uses continuation prompt");
  }

  {
    const char* lines[] = {
        "class Box", "  function _init(v)", "    this.v = v", "  end", "end",
        "b = Box(7)", "print(b.v)",
    };
    runScenario("multiline class definition", lines, 7, -1, false, false);
    check(contains(g_out, "7"), "class definition is executed after completion");
  }

  {
    const char* lines[] = {
        "if true", "  print(\"if-body\")", "else", "  print(\"else-body\")", "end",
    };
    runScenario("multiline if", lines, 5, -1, false, false);
    check(contains(g_out, "if-body") && !contains(g_out, "else-body"),
          "if block executes only its taken branch");
  }

  {
    const char* lines[] = {
        "for i in [1, 2, 3]", "  print(i)", "end",
        "while false", "  print(\"never\")", "end",
    };
    runScenario("multiline loops", lines, 6, -1, false, false);
    check(contains(g_out, "1") && contains(g_out, "2") && contains(g_out, "3"),
          "for loop executes after its end");
    check(!contains(g_out, "never"), "while body is not executed");
  }

  {
    const char* lines[] = {
        "try", "  raise ValueError(\"boom\")",
        "catch ValueError as err", "  print(\"caught: ${err}\")", "end",
        "print(\"after try/catch\")",
    };
    runScenario("multiline try/catch", lines, 6, -1, false, false);
    check(contains(g_out, "caught: boom"), "caught exception reaches handler");
    check(contains(g_out, "after try/catch"), "submission after try/catch runs");
    check(!contains(g_err, "Error:"), "caught exception is not reported as uncaught");
  }

  {
    const char* lines[] = {
        "try", "  print(\"try-body\")", "finally", "  print(\"cleanup\")", "end",
    };
    runScenario("multiline try/finally", lines, 5, -1, false, false);
    check(contains(g_out, "try-body") && contains(g_out, "cleanup"),
          "finally runs after the protected body");
  }

  {
    const char* lines[] = {
        "try",
        "  try",
        "    raise ValueError(\"inner\")",
        "  catch ValueError as e",
        "    print(\"inner caught: ${e}\")",
        "  finally",
        "    print(\"inner finally\")",
        "  end",
        "  print(\"outer body\")",
        "finally",
        "  print(\"outer finally\")",
        "end",
        "print(\"nested done\")",
    };
    runScenario("nested try/catch/finally", lines, 13, -1, false, false);
    check(contains(g_out, "inner caught: inner"), "inner catch handles the exception");
    check(contains(g_out, "inner finally"), "inner finally runs");
    check(contains(g_out, "outer body") && contains(g_out, "outer finally"),
          "outer block continues with its finally");
    check(contains(g_out, "nested done"), "submission after nested try runs");
  }

  {
    const char* lines[] = {
        "try", "  print(\"inside try\")",
        "catch ValueError as err", "  print(\"caught: ${err}\")",
        "finally", "  print(\"cleanup\")", "end",
    };
    runScenario("incomplete try followed by more input", lines, 7, -1, false, false);
    check(countOf(g_out, "... ") == 6,
          "every line of an unfinished try uses the continuation prompt");
    check(contains(g_out, "inside try") && contains(g_out, "cleanup"),
          "the completed try is executed once");
    check(countOf(g_out, "inside try") == 1, "partial input is never executed early");
  }

  {
    const char* lines[] = {"name(\"mohaan)", "print(\"ok\")"};
    runScenario("unterminated string then valid input", lines, 2, -1, false, false);
    check(contains(g_err, "Non terminated string"), "unterminated string is reported");
    check(contains(g_err, "@REPL:1"), "lexical error keeps its source location");
    check(countOf(g_err, "Non terminated string") == 1, "error is reported once");
    check(contains(g_out, "ok"), "next submission runs normally");
  }

  {
    const char* lines[] = {"print(1))", "print(\"after-syntax\")"};
    runScenario("syntax error then valid input", lines, 2, -1, false, false);
    check(contains(g_err, "error:"), "invalid syntax is reported");
    check(contains(g_out, "after-syntax"), "next submission runs after syntax error");
  }

  {
    const char* lines[] = {"jssss", "print(\"after-nameerror\")"};
    runScenario("NameError then valid input", lines, 2, -1, false, true);
    check(countOf(g_err, "NameError") == 1, "NameError is reported exactly once");
    check(contains(g_out, "after-nameerror"), "next submission runs after NameError");
  }

  {
    const char* lines[] = {"raise RuntimeError(\"boom\")", "print(\"after-uncaught\")"};
    runScenario("uncaught exception then valid input", lines, 2, -1, false, false);
    check(contains(g_err, "RuntimeError: boom"), "uncaught exception is visible");
    check(countOf(g_err, "RuntimeError: boom") == 1, "uncaught exception is reported once");
    check(contains(g_out, "after-uncaught"), "REPL continues after uncaught exception");
  }

  {
    const char* lines[] = {
        "try", "  raise ValueError(\"ignored\")",
        "catch ValueError as err", "  print(\"handled\")", "end",
        "print(\"after-caught\")",
    };
    runScenario("caught exception then valid input", lines, 6, -1, false, false);
    check(contains(g_out, "handled") && contains(g_out, "after-caught"),
          "caught exception leaves no stale state");
    check(!contains(g_err, "Error:"), "no uncaught diagnostic after a catch");
  }

  {
    const char* lines[] = {
        "print(\"one\")", "print(\"two\")", "x = 3", "print(x)", "print(\"five\")",
    };
    runScenario("multiple consecutive submissions", lines, 5, -1, false, false);
    check(contains(g_out, "one") && contains(g_out, "two") && contains(g_out, "3")
              && contains(g_out, "five"),
          "every consecutive submission executes");
  }

  {
    const char* lines[] = {"try", "  print(\"cancelled\")", "print(\"after-cancel\")"};
    runScenario("Ctrl+C cancellation of incomplete input", lines, 3, 1, false, false);
    check(!contains(g_out, "cancelled"), "cancelled block never executes");
    check(contains(g_out, "after-cancel"), "next submission runs after cancellation");
    check(countOf(g_out, "... ") == 1, "continuation prompt was shown before cancel");
    check(g_err[0] == '\0', "cancellation is not an error");
  }

  {
    const char* lines[] = {NULL};
    runScenario("EOF handling", lines, 0, -1, true, false);
    check(strcmp(g_out, ">>> \n") == 0, "EOF restores the primary prompt and exits");
    check(g_err[0] == '\0', "EOF produces no diagnostic");
  }

  {
    const char* lines[] = {
        "x = 41", "function inc(n)", "  return n + 1", "end", "print(inc(x))",
    };
    runScenario("globals and functions persist", lines, 5, -1, false, false);
    check(contains(g_out, "42"), "globals and functions survive between submissions");
  }

  printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
