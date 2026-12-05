/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_decode.h"

const uint8_t saynaa_opcode_params[] = {
#define OPCODE(name, params, stack) params,
#include "saynaa_opcodes.h"
#undef OPCODE
};

static uint16_t decodeShort(const uint8_t* code, uint32_t at) {
  return (uint16_t) ((code[at] << 8) | code[at + 1]);
}

// Resolve a serialized constant index to the index actually used by the
// module. Returns false when the index cannot be resolved.
static bool decodeConstantIndex(const SaynaaDecodeContext* ctx, uint16_t index,
                                uint32_t* resolved) {
  if (ctx != NULL && ctx->remap != NULL) {
    if (index >= ctx->remap_count)
      return false;
    *resolved = ctx->remap[index];
  } else {
    *resolved = index;
  }
  return true;
}

static Result decodeClosureSize(const uint8_t* code, const SaynaaDecodeContext* ctx,
                                uint32_t operand_at, uint32_t* extra) {
  uint16_t index = decodeShort(code, operand_at);
  uint32_t resolved = 0;
  if (!decodeConstantIndex(ctx, index, &resolved))
    return RESULT_BYTECODE_INVALID_FORMAT;

  const Module* module = (ctx != NULL) ? ctx->module : NULL;
  if (module == NULL || module->context == NULL
      || resolved >= module->context->constants.count) {
    return RESULT_BYTECODE_INVALID_FORMAT;
  }

  Var constant = module->context->constants.data[resolved];
  if (!IS_OBJ_TYPE(constant, OBJ_FUNC))
    return RESULT_BYTECODE_INVALID_FORMAT;

  const Function* fn = (const Function*) AS_OBJ(constant);
  if (fn->is_native || fn->fn == NULL || fn->upvalue_count < 0
      || fn->upvalue_count > MAX_UPVALUES) {
    return RESULT_BYTECODE_INVALID_FORMAT;
  }

  // Each captured upvalue is stored as one flag byte followed by a 16-bit
  // index. Check the multiplication before adding it to the operand offset.
  if ((uint64_t) fn->upvalue_count * 3u > UINT32_MAX)
    return RESULT_BYTECODE_INVALID_FORMAT;
  *extra = (uint32_t) fn->upvalue_count * 3u;
  return RESULT_SUCCESS;
}

Result saynaa_decode_instruction(const uint8_t* code, uint32_t code_count,
                                 uint32_t offset, const SaynaaDecodeContext* ctx,
                                 SaynaaInstruction* out) {
  if (code == NULL || out == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;
  if (offset >= code_count)
    return RESULT_BYTECODE_TRUNCATED;

  memset(out, 0, sizeof(*out));
  out->opcode = code[offset];
  out->offset = offset;
  out->operand_at = offset + 1u;
  out->closure_upvalues = -1;

  if (out->opcode >= SAYNAA_OPCODE_COUNT)
    return RESULT_BYTECODE_INVALID_FORMAT;

  uint8_t params = saynaa_opcode_params[out->opcode];
  if (out->operand_at + params > code_count)
    return RESULT_BYTECODE_TRUNCATED;
  out->size = 1u + params;

  switch ((Opcode) out->opcode) {
    case OP_PUSH_TRY:
      {
        out->is_push_try = true;
        out->table_at = out->operand_at;
        out->catch_count = code[out->operand_at];

        // 1 catch-count byte + 2 bytes per handler + finally + after offsets.
        uint64_t table_size = 1u + 2u * (uint64_t) out->catch_count + 4u;
        if ((uint64_t) out->operand_at + table_size > code_count)
          return RESULT_BYTECODE_TRUNCATED;
        out->size = 1u + (uint32_t) table_size;
      }
      break;

    case OP_PUSH_CLOSURE:
      {
        uint32_t extra = 0;
        Result status = decodeClosureSize(code, ctx, out->operand_at, &extra);
        if (status != RESULT_SUCCESS)
          return status;
        if ((uint64_t) out->operand_at + params + extra > code_count)
          return RESULT_BYTECODE_TRUNCATED;
        out->size = 1u + params + extra;
        out->closure_upvalues = (int) (extra / 3u);
      }
      break;

    case OP_JUMP:
    case OP_JUMP_IF:
    case OP_JUMP_IF_NOT:
    case OP_OR:
    case OP_AND:
    case OP_ITER:
    case OP_TRY_END:
    case OP_BREAK:
    case OP_LOOP:
    case OP_CONTINUE:
      out->has_jump = true;
      out->backward = ((Opcode) out->opcode == OP_LOOP
                       || (Opcode) out->opcode == OP_CONTINUE);
      out->jump_offset = decodeShort(code, out->operand_at);
      break;

    default:
      break;
  }

  return RESULT_SUCCESS;
}

SaynaaTarget saynaa_jump_target(const SaynaaInstruction* insn) {
  SaynaaTarget result = {false, false, 0};
  if (insn == NULL || !insn->has_jump)
    return result;

  uint64_t after = (uint64_t) insn->offset + insn->size;
  if (insn->backward) {
    if (after < insn->jump_offset)
      return result;
    result.target = after - insn->jump_offset;
  } else {
    if (after + insn->jump_offset > UINT64_MAX)
      return result;
    result.target = after + insn->jump_offset;
  }
  result.valid = true;
  return result;
}

SaynaaTarget saynaa_try_target(const uint8_t* code, const SaynaaInstruction* insn,
                               SaynaaTryTargetKind kind, uint32_t catch_index) {
  SaynaaTarget result = {false, false, 0};
  if (code == NULL || insn == NULL || !insn->is_push_try)
    return result;
  if (kind == SAYNAA_TRY_CATCH && catch_index >= insn->catch_count)
    return result;

  uint64_t operand_at = 0;
  switch (kind) {
    case SAYNAA_TRY_CATCH:
      operand_at = (uint64_t) insn->table_at + 1u + 2u * catch_index;
      break;
    case SAYNAA_TRY_FINALLY:
      operand_at = (uint64_t) insn->table_at + 1u + 2u * insn->catch_count;
      break;
    case SAYNAA_TRY_AFTER:
      operand_at = (uint64_t) insn->table_at + 3u + 2u * insn->catch_count;
      break;
    default:
      return result;
  }

  uint16_t offset = decodeShort(code, (uint32_t) operand_at);
  if (kind == SAYNAA_TRY_FINALLY && offset == 0xffff) {
    result.absent = true; // A try/catch without a finally block is valid.
    return result;
  }

  uint64_t after = operand_at + 2u;
  result.target = after + offset;
  result.valid = true;
  return result;
}
