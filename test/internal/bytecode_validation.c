/*
 * Bytecode validation regression test.
 *
 * Externally supplied bytecode is untrusted. These tests build minimal
 * payloads directly through the internal bytecode API and verify that the VM
 * rejects malformed instruction streams before any of them reaches the
 * interpreter. A control case compiles and runs real compiler-generated
 * bytecode containing every jump shape (try/catch/finally, break, continue).
 */

#include "../../src/compiler/saynaa_compiler.h"
#include "../../src/runtime/saynaa_vm.h"
#include "../../src/saynaa/saynaa.h"
#include "../../src/shared/saynaa_bytecode.h"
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
/* PAYLOAD BUILDER                                                            */
/*****************************************************************************/

static void put8(uint8_t* buffer, size_t* at, uint8_t value) {
  buffer[(*at)++] = value;
}

// Same MSB varint encoding used by the serializer.
static void putVaru(uint8_t* buffer, size_t* at, uint64_t value) {
  uint8_t bytes[10];
  int count = 1;
  bytes[9] = (uint8_t) (value & 0x7fu);
  while ((value >>= 7) != 0) {
    bytes[9 - (++count)] = (uint8_t) ((value & 0x7fu) | 0x80u);
  }
  for (int i = 0; i < count; i++)
    put8(buffer, at, bytes[10 - count + i]);
}

static void putVari32(uint8_t* buffer, size_t* at, int32_t value) {
  uint32_t encoded = ((uint32_t) value << 1) ^ (uint32_t) (value >> 31);
  putVaru(buffer, at, encoded);
}

// One function constant (the module body) followed by its body index.
// The function has no constants of its own, so any constant operand in the
// supplied instruction stream is resolved against this single-entry pool.
static size_t buildPayload(uint8_t* buffer, const uint8_t* opcodes,
                           size_t opcode_count) {
  size_t at = 0;
  put8(buffer, &at, SAYNAA_BYTECODE_PAYLOAD_VERSION);
  putVaru(buffer, &at, 1); // constants.
  put8(buffer, &at, 4);    // SAYNAA_BC_CONST_FUNCTION.
  putVaru(buffer, &at, 1); // name length + 1 (empty name).
  putVaru(buffer, &at, 0); // nullable docstring.
  putVari32(buffer, &at, 0); // arity.
  put8(buffer, &at, 0);    // is_method.
  putVaru(buffer, &at, 0); // upvalue count.
  putVari32(buffer, &at, 16); // stack size.
  putVaru(buffer, &at, (uint64_t) opcode_count);
  if (opcode_count > 0) {
    memcpy(buffer + at, opcodes, opcode_count);
    at += opcode_count;
  }
  putVaru(buffer, &at, 0); // oplines.
  putVaru(buffer, &at, 0); // body index.
  return at;
}

// Returns true when the VM accepts the instruction stream. Malformed streams
// must be rejected during deserialization, before execution.
static bool accepted(const uint8_t* opcodes, size_t opcode_count) {
  Configuration config = testConfig();
  VM* vm = NewVM(&config);
  if (vm == NULL)
    return false;

  uint8_t payload[512];
  size_t payload_size = buildPayload(payload, opcodes, opcode_count);

  SaynaaBytecode bytecode;
  saynaa_bytecode_init(&bytecode);
  Result set = saynaa_bytecode_set_payload(vm, &bytecode, payload,
                                           payload_size, 0, 0);
  bool ok = (set == RESULT_SUCCESS)
            && (saynaa_bytecode_run(vm, &bytecode) == RESULT_SUCCESS);
  saynaa_bytecode_clear(vm, &bytecode);
  FreeVM(vm);
  return ok;
}

static void rejects(const char* what, const uint8_t* opcodes, size_t count) {
  check(!accepted(opcodes, count), what);
}

/*****************************************************************************/
/* TESTS                                                                      */
/*****************************************************************************/

int main(void) {
  resetCapture();

  // A valid minimal body: push null and return it.
  {
    const uint8_t valid[] = {OP_PUSH_NULL, OP_RETURN};
    check(accepted(valid, sizeof(valid)), "valid serialized bytecode executes");
  }

  // 1. Unknown opcode.
  {
    const uint8_t bad[] = {200, OP_RETURN};
    rejects("unknown opcode is rejected", bad, sizeof(bad));
  }

  // 2. Truncated instruction (PUSH_CONSTANT needs two operand bytes).
  {
    const uint8_t bad[] = {OP_PUSH_CONSTANT, 0};
    rejects("truncated instruction is rejected", bad, sizeof(bad));
  }

  // 3. Missing operand (CALL needs an argc byte).
  {
    const uint8_t bad[] = {OP_CALL};
    rejects("missing operand is rejected", bad, sizeof(bad));
  }

  // 4. Out-of-range constant index.
  {
    const uint8_t bad[] = {OP_PUSH_CONSTANT, 0xff, 0xff, OP_RETURN};
    rejects("out-of-range constant index is rejected", bad, sizeof(bad));
  }

  // 5. Out-of-range jump target.
  {
    const uint8_t bad[] = {OP_JUMP, 0xff, 0xff, OP_RETURN};
    rejects("out-of-range jump target is rejected", bad, sizeof(bad));
  }

  // 6. Jump into the middle of another instruction's operand.
  {
    // JUMP at 0 (size 3) targets offset 4, the first operand of the
    // PUSH_CONSTANT at offset 3 (operands at 4 and 5).
    const uint8_t bad[] = {OP_JUMP, 0x00, 0x01,
                           OP_PUSH_CONSTANT, 0x00, 0x00, OP_RETURN};
    rejects("forward jump into an operand is rejected", bad, sizeof(bad));
  }

  // 7. Invalid catch-table handler target.
  {
    // PUSH_TRY: one handler with an unreachable offset, no finally, after=0.
    const uint8_t bad[] = {OP_PUSH_TRY, 1, 0xff, 0xff,
                           0xff, 0xff, 0x00, 0x00, OP_RETURN};
    rejects("invalid catch handler target is rejected", bad, sizeof(bad));
  }

  // 8. Invalid finally target.
  {
    // Handler lands on RETURN (offset 8), finally offset 4 lands outside.
    const uint8_t bad[] = {OP_PUSH_TRY, 1, 0x00, 0x04,
                           0x00, 0x04, 0x00, 0x00, OP_RETURN};
    rejects("invalid finally target is rejected", bad, sizeof(bad));
  }

  // 9. Invalid after-handler target.
  {
    const uint8_t bad[] = {OP_PUSH_TRY, 1, 0x00, 0x04,
                           0xff, 0xff, 0x00, 0x01, OP_RETURN};
    rejects("invalid after-handler target is rejected", bad, sizeof(bad));
  }

  // 10. Overflowing variable-length operand (catch count 255 needs 515 bytes).
  {
    const uint8_t bad[] = {OP_PUSH_TRY, 0xff, OP_RETURN};
    rejects("oversized variable-length operand is rejected", bad, sizeof(bad));
  }

  // 11. Truncated PUSH_TRY data.
  {
    const uint8_t bad[] = {OP_PUSH_TRY, 1, 0x00};
    rejects("truncated PUSH_TRY data is rejected", bad, sizeof(bad));
  }

  // 12. Backward jump into an operand, i.e. inconsistent boundaries.
  {
    // LOOP at 3 (size 3) targets offset 4, inside its own operand bytes.
    const uint8_t bad[] = {OP_PUSH_CONSTANT, 0x00, 0x00,
                           OP_LOOP, 0x00, 0x02, OP_RETURN};
    rejects("backward jump into an operand is rejected", bad, sizeof(bad));
  }

  // 13. A function with no instructions at all must be rejected before the
  // interpreter can dispatch past the end of its code buffer.
  {
    rejects("empty instruction stream is rejected", NULL, 0);
  }

  // Real compiler-generated bytecode must remain accepted. This exercises
  // PUSH_TRY, TRY_END, END_FINALLY, BREAK, CONTINUE, JUMP_IF_NOT and LOOP.
  {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);
    SaynaaBytecode bytecode;
    saynaa_bytecode_init(&bytecode);
    const char* source =
        "try\n"
        "  for i in 1..3\n"
        "    if i == 2\n"
        "      continue\n"
        "    end\n"
        "    if i == 3\n"
        "      break\n"
        "    end\n"
        "  end\n"
        "catch RuntimeError as err\n"
        "  print(\"caught\")\n"
        "finally\n"
        "  print(\"finally\")\n"
        "end\n";
    Result compiled = CompileStringToBytecode(vm, source, &bytecode);
    check(compiled == RESULT_SUCCESS, "compiler generates bytecode for all jumps");
    if (compiled == RESULT_SUCCESS) {
      resetCapture();
      Result run = saynaa_bytecode_run(vm, &bytecode);
      check(run == RESULT_SUCCESS, "compiler-generated bytecode passes validation");
      check(strstr(g_stdout, "finally") != NULL,
            "compiler-generated bytecode executes finally");
    }
    saynaa_bytecode_clear(vm, &bytecode);
    FreeVM(vm);
  }

  // A try/catch with no finally block encodes a 0xffff finally offset. That is
  // an absent target, not an invalid jump, and must survive serialization.
  {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);
    SaynaaBytecode bytecode;
    saynaa_bytecode_init(&bytecode);
    const char* source =
        "try\n"
        "  raise ValueError(\"boom\")\n"
        "catch ValueError as err\n"
        "  print(\"caught-no-finally\")\n"
        "end\n"
        "print(\"done-no-finally\")\n";
    Result compiled = CompileStringToBytecode(vm, source, &bytecode);
    check(compiled == RESULT_SUCCESS,
          "compiler generates try/catch bytecode without finally");
    if (compiled == RESULT_SUCCESS) {
      resetCapture();
      Result run = saynaa_bytecode_run(vm, &bytecode);
      check(run == RESULT_SUCCESS,
            "try/catch without finally passes bytecode validation");
      check(strstr(g_stdout, "caught-no-finally") != NULL
                && strstr(g_stdout, "done-no-finally") != NULL,
            "try/catch without finally executes from bytecode");
    }
    saynaa_bytecode_clear(vm, &bytecode);
    FreeVM(vm);
  }

  // Loading/running bytecode is a top-level operation: it must publish a fresh
  // public status rather than leave a previous run's exception visible.
  {
    Configuration config = testConfig();
    VM* vm = NewVM(&config);
    (void) RunString(vm, "raise ValueError(\"previous\")");
    check(GetExecutionStatus(vm) == EXECUTION_EXCEPTION,
          "source failure is observable before bytecode run");

    SaynaaBytecode bytecode;
    saynaa_bytecode_init(&bytecode);
    const uint8_t valid[] = {OP_PUSH_NULL, OP_RETURN};
    uint8_t payload[512];
    size_t payload_size = buildPayload(payload, valid, sizeof(valid));
    check(saynaa_bytecode_set_payload(vm, &bytecode, payload, payload_size, 0, 0)
              == RESULT_SUCCESS
              && saynaa_bytecode_run(vm, &bytecode) == RESULT_SUCCESS,
          "valid bytecode runs after a previous failure");
    check(GetExecutionStatus(vm) == EXECUTION_OK,
          "bytecode execution resets the public status snapshot");
    saynaa_bytecode_clear(vm, &bytecode);
    FreeVM(vm);
  }

  if (failures > 0) {
    printf("\n%d bytecode-validation check(s) failed\n", failures);
    return 1;
  }
  printf("\nAll bytecode-validation checks passed\n");
  return 0;
}
