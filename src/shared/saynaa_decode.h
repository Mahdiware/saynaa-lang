/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#pragma once

#include "../compiler/saynaa_compiler.h"
#include "saynaa_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

// The authoritative operand byte count table. It is generated from the same
// X macro that defines the Opcode enum, so validation, disassembly and
// deserialization can never disagree about how long an instruction is.
// PUSH_CLOSURE and PUSH_TRY have variable length tails that are resolved by
// saynaa_decode_instruction() on top of this fixed base size.
extern const uint8_t saynaa_opcode_params[];

#define SAYNAA_OPCODE_COUNT \
  ((uint32_t) (sizeof(saynaa_opcode_params) / sizeof(saynaa_opcode_params[0])))

typedef struct {
  // Module that owns the bytecode. Required for PUSH_CLOSURE, whose tail is
  // sized from the referenced function's upvalue count.
  const Module* module;

  // Optional map from a serialized constant index to the module's real index.
  // Used while deserializing into a module that already owns constants.
  const uint32_t* remap;
  uint32_t remap_count;
} SaynaaDecodeContext;

typedef enum {
  SAYNAA_TRY_CATCH = 0,
  SAYNAA_TRY_FINALLY = 1,
  SAYNAA_TRY_AFTER = 2,
} SaynaaTryTargetKind;

typedef struct {
  uint8_t opcode;               // Opcode byte.
  uint32_t offset;              // Offset of the opcode byte.
  uint32_t size;                // Total bytes consumed (opcode + operands).
  uint32_t operand_at;          // Offset of the first operand byte.

  bool is_push_try;
  uint8_t catch_count;          // Valid when [is_push_try] is true.
  uint32_t table_at;            // Offset of the catch count byte.

  bool has_jump;
  bool backward;                // LOOP and CONTINUE jump backwards.
  uint16_t jump_offset;         // Valid when [has_jump] is true.

  // Resolved upvalue count for PUSH_CLOSURE, -1 for every other instruction.
  int closure_upvalues;
} SaynaaInstruction;

typedef struct {
  bool valid;                   // False when the offset would under/overflow.
  bool absent;                  // Optional target that is deliberately unset
                                // (a try without a finally block).
  uint64_t target;              // Absolute byte offset in the code buffer.
} SaynaaTarget;

// Decode a single instruction at [offset] with full bounds checking. On
// success [out] describes the complete instruction, including its variable
// length tail. Every consumer (validation, disassembly, deserialization) uses
// this one decoder instead of maintaining its own opcode length table.
Result saynaa_decode_instruction(const uint8_t* code, uint32_t code_count,
                                 uint32_t offset, const SaynaaDecodeContext* ctx,
                                 SaynaaInstruction* out);

// Absolute target of a decoded jump instruction.
SaynaaTarget saynaa_jump_target(const SaynaaInstruction* insn);

// Absolute target of one of a PUSH_TRY instruction's operands. [catch_index]
// selects a handler for SAYNAA_TRY_CATCH and is ignored otherwise. A missing
// finally block (0xffff) yields an invalid target.
SaynaaTarget saynaa_try_target(const uint8_t* code, const SaynaaInstruction* insn,
                               SaynaaTryTargetKind kind, uint32_t catch_index);

#ifdef __cplusplus
} // extern "C"
#endif
