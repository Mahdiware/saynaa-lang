/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_bytecode.h"

#include "../runtime/saynaa_core.h"
#include "../runtime/saynaa_exceptions.h"
#include "../runtime/saynaa_vm.h"
#include "../utils/saynaa_utils.h"
#include "saynaa_decode.h"

#include <stdio.h>

typedef struct {
  Function** data;
  uint32_t count;
  uint32_t capacity;
} FunctionList;

static bool functionListPush(VM* vm, FunctionList* list, Function* fn) {
  if (list->count == list->capacity) {
    uint32_t new_capacity = (list->capacity == 0) ? 8u : list->capacity * 2u;
    Function** next = (Function**) vmRealloc(vm, list->data,
                                             sizeof(Function*) * list->capacity,
                                             sizeof(Function*) * new_capacity);
    if (next == NULL)
      return false;
    list->data = next;
    list->capacity = new_capacity;
  }
  list->data[list->count++] = fn;
  return true;
}

static void functionListClear(VM* vm, FunctionList* list) {
  if (list->data != NULL) {
    vmRealloc(vm, list->data, sizeof(Function*) * list->capacity, 0);
    list->data = NULL;
  }
  list->count = 0;
  list->capacity = 0;
}

static Result remapOpcodeIndex(uint8_t* args, const uint32_t* remap, uint32_t remap_count) {
  uint16_t index = (uint16_t) ((args[0] << 8) | args[1]);
  if (index >= remap_count) {
    return RESULT_BYTECODE_INVALID_FORMAT;
  }
  uint32_t mapped = remap[index];
  if (mapped > UINT16_MAX) {
    return RESULT_BYTECODE_INVALID_FORMAT;
  }
  args[0] = (uint8_t) ((mapped >> 8) & 0xff);
  args[1] = (uint8_t) (mapped & 0xff);
  return RESULT_SUCCESS;
}

typedef struct {
  VM* vm;
  const SaynaaDecodeContext* ctx;
  uint64_t* targets;
  uint32_t target_count;
  uint32_t target_capacity;
} BytecodeValidation;

static uint16_t validationShort(const uint8_t* code, uint32_t at) {
  return (uint16_t) ((code[at] << 8) | code[at + 1]);
}

// Maps a serialized constant index to the index used by the module. While a
// payload is deserialized into a module that already has constants, operand
// indices refer to the payload's constant table and must go through [remap].
static bool validationResolveConstant(const SaynaaDecodeContext* ctx, uint16_t index,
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

static Result validationAddTarget(BytecodeValidation* validation, SaynaaTarget target) {
  // A 0xffff finally offset means "no finally block" and is not a jump that
  // needs a boundary check.
  if (target.absent)
    return RESULT_SUCCESS;
  if (!target.valid)
    return RESULT_BYTECODE_INVALID_FORMAT;

  if (validation->target_count == validation->target_capacity) {
    uint32_t capacity = (validation->target_capacity == 0)
                            ? 16u : validation->target_capacity * 2u;
    uint64_t* next = (uint64_t*) vmRealloc(
        validation->vm, validation->targets,
        sizeof(uint64_t) * validation->target_capacity,
        sizeof(uint64_t) * capacity);
    if (next == NULL)
      return RESULT_BYTECODE_IO_ERROR;
    validation->targets = next;
    validation->target_capacity = capacity;
  }
  validation->targets[validation->target_count++] = target.target;
  return RESULT_SUCCESS;
}

// Check that a constant operand is in range and, when [object_type] is not
// negative, that it points at the expected object kind.
static Result validationConstant(const BytecodeValidation* validation, uint16_t index,
                                 int object_type) {
  const Module* module = validation->ctx->module;
  if (module == NULL || module->context == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  uint32_t resolved = 0;
  if (!validationResolveConstant(validation->ctx, index, &resolved)
      || resolved >= module->context->constants.count) {
    return RESULT_BYTECODE_INVALID_FORMAT;
  }
  if (object_type >= 0) {
    Var constant = module->context->constants.data[resolved];
    if (!IS_OBJ_TYPE(constant, object_type))
      return RESULT_BYTECODE_INVALID_FORMAT;
  }
  return RESULT_SUCCESS;
}

// Semantic operand checks. The decoder has already verified that every
// operand byte is inside the code buffer, so it is safe to read them here.
static Result validationOperands(const BytecodeValidation* validation,
                                 const Function* fn, const uint8_t* code,
                                 const SaynaaInstruction* insn) {
  VM* vm = validation->vm;
  const uint8_t* op = code + insn->operand_at;
  int stack_size = fn->fn->stack_size;
  if (stack_size < 0)
    return RESULT_BYTECODE_INVALID_FORMAT;

  switch ((Opcode) insn->opcode) {
    case OP_PUSH_CONSTANT:
      return validationConstant(validation, validationShort(op, 0), -1);

    case OP_PUSH_GLOBAL_NAME:
    case OP_STORE_GLOBAL_NAME:
    case OP_IMPORT:
    case OP_IMPORT_WILDCARD:
    case OP_GET_ATTRIB:
    case OP_GET_ATTRIB_KEEP:
    case OP_SET_ATTRIB:
      return validationConstant(validation, validationShort(op, 0), OBJ_STRING);

    case OP_CREATE_CLASS:
      return validationConstant(validation, validationShort(op, 0), OBJ_CLASS);

    case OP_METHOD_CALL:
    case OP_SUPER_CALL:
      // argc is a single byte, so MAX_ARGC is implied; only stack_size needs
      // an explicit check.
      if (op[0] > stack_size)
        return RESULT_BYTECODE_INVALID_FORMAT;
      return validationConstant(validation, validationShort(op, 1), OBJ_STRING);

    case OP_CALL:
    case OP_TAIL_CALL:
      // argc is a single byte, so MAX_ARGC is implied; only stack_size needs
      // an explicit check.
      if (op[0] > stack_size)
        return RESULT_BYTECODE_INVALID_FORMAT;
      break;

    case OP_PUSH_LOCAL_N:
    case OP_STORE_LOCAL_N:
      if (validationShort(op, 0) >= (uint16_t) stack_size)
        return RESULT_BYTECODE_INVALID_FORMAT;
      break;

    case OP_PUSH_UPVALUE:
    case OP_STORE_UPVALUE:
      if (fn->upvalue_count < 0
          || validationShort(op, 0) >= (uint16_t) fn->upvalue_count) {
        return RESULT_BYTECODE_INVALID_FORMAT;
      }
      break;

    case OP_PUSH_LIST:
      if (validationShort(op, 0) > (uint16_t) stack_size)
        return RESULT_BYTECODE_INVALID_FORMAT;
      break;

    case OP_PUSH_BUILTIN_FN:
      if (op[0] >= vm->builtins_count)
        return RESULT_BYTECODE_INVALID_FORMAT;
      break;

    case OP_PUSH_BUILTIN_TY:
      if (op[0] >= vINSTANCE)
        return RESULT_BYTECODE_INVALID_FORMAT;
      break;

    case OP_PUSH_BUILTIN_EXC:
      if (op[0] >= vBUILTIN_EXCEPTION_COUNT)
        return RESULT_BYTECODE_INVALID_FORMAT;
      break;

    case OP_PUSH_CLOSURE:
      {
        Result status = validationConstant(validation, validationShort(op, 0), OBJ_FUNC);
        if (status != RESULT_SUCCESS)
          return status;

        // The decoder resolved the referenced function and sized its upvalue
        // descriptor table. Validate each descriptor before the VM uses it.
        uint32_t count = (uint32_t) insn->closure_upvalues;
        for (uint32_t i = 0; i < count; i++) {
          const uint8_t* descriptor = op + 2u + 3u * i;
          uint16_t index = validationShort(descriptor, 1);
          if (descriptor[0] > 1)
            return RESULT_BYTECODE_INVALID_FORMAT;
          if (descriptor[0] == 1) {
            if (index >= (uint16_t) stack_size)
              return RESULT_BYTECODE_INVALID_FORMAT;
          } else if (fn->upvalue_count < 0 || index >= (uint16_t) fn->upvalue_count) {
            return RESULT_BYTECODE_INVALID_FORMAT;
          }
        }
      }
      break;

    default:
      break;
  }
  return RESULT_SUCCESS;
}

// Validate externally supplied bytecode before it can reach the interpreter.
//
// Pass one decodes every instruction with the shared decoder, builds a map of
// valid instruction boundaries and collects all jump targets (including the
// exception handlers, finally and after offsets of PUSH_TRY). Pass two checks
// that every target lands on a decoded instruction boundary. This rejects
// jumps into the middle of an operand instead of letting the interpreter
// resume at an arbitrary byte.
static Result validateFunctionOpcodes(VM* vm, Function* fn,
                                      const SaynaaDecodeContext* ctx) {
  if (fn == NULL || fn->fn == NULL || ctx == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  uint8_t* code = fn->fn->opcodes.data;
  uint32_t count = fn->fn->opcodes.count;

  // An empty instruction stream would make the interpreter read past the end
  // of the code buffer on its first DISPATCH().
  if (code == NULL || count == 0)
    return RESULT_BYTECODE_INVALID_FORMAT;

  uint8_t* boundary = (uint8_t*) vmRealloc(vm, NULL, 0, (size_t) count + 1u);
  if (boundary == NULL)
    return RESULT_BYTECODE_IO_ERROR;
  memset(boundary, 0, (size_t) count + 1u);
  boundary[0] = 1;

  BytecodeValidation validation = {vm, ctx, NULL, 0, 0};
  Result status = RESULT_SUCCESS;
  uint32_t ip = 0;

  while (ip < count) {
    SaynaaInstruction insn;
    status = saynaa_decode_instruction(code, count, ip, ctx, &insn);
    if (status != RESULT_SUCCESS)
      goto done;
    boundary[ip] = 1;

    status = validationOperands(&validation, fn, code, &insn);
    if (status != RESULT_SUCCESS)
      goto done;

    if (insn.has_jump) {
      status = validationAddTarget(&validation, saynaa_jump_target(&insn));
      if (status != RESULT_SUCCESS)
        goto done;
    } else if (insn.is_push_try) {
      for (uint32_t i = 0; i < insn.catch_count; i++) {
        status = validationAddTarget(
            &validation, saynaa_try_target(code, &insn, SAYNAA_TRY_CATCH, i));
        if (status != RESULT_SUCCESS)
          goto done;
      }
      status = validationAddTarget(
          &validation, saynaa_try_target(code, &insn, SAYNAA_TRY_FINALLY, 0));
      if (status != RESULT_SUCCESS)
        goto done;
      status = validationAddTarget(
          &validation, saynaa_try_target(code, &insn, SAYNAA_TRY_AFTER, 0));
      if (status != RESULT_SUCCESS)
        goto done;
    }

    // The decoder bounds-checked the whole instruction, so this cannot wrap.
    ip = insn.offset + insn.size;
  }

  for (uint32_t i = 0; i < validation.target_count; i++) {
    uint64_t target = validation.targets[i];
    if (target >= count || boundary[target] == 0) {
      status = RESULT_BYTECODE_INVALID_FORMAT;
      goto done;
    }
  }

done:
  if (validation.targets != NULL) {
    vmRealloc(vm, validation.targets,
              sizeof(uint64_t) * validation.target_capacity, 0);
  }
  vmRealloc(vm, boundary, (size_t) count + 1u, 0);
  return status;
}

static Result remapFunctionConstants(Function* fn, const uint32_t* remap, uint32_t remap_count) {
  if (fn == NULL || fn->fn == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;
  if (remap_count == 0)
    return RESULT_SUCCESS;

  SaynaaDecodeContext ctx;
  ctx.module = fn->owner;
  ctx.remap = remap;
  ctx.remap_count = remap_count;

  uint8_t* code = fn->fn->opcodes.data;
  uint32_t count = fn->fn->opcodes.count;
  uint32_t ip = 0;

  while (ip < count) {
    SaynaaInstruction insn;
    Result status = saynaa_decode_instruction(code, count, ip, &ctx, &insn);
    if (status != RESULT_SUCCESS)
      return status;

    uint8_t* operand = code + insn.operand_at;
    switch ((Opcode) insn.opcode) {
      case OP_PUSH_CONSTANT:
      case OP_PUSH_GLOBAL_NAME:
      case OP_STORE_GLOBAL_NAME:
      case OP_CREATE_CLASS:
      case OP_IMPORT:
      case OP_IMPORT_WILDCARD:
      case OP_GET_ATTRIB:
      case OP_GET_ATTRIB_KEEP:
      case OP_SET_ATTRIB:
      case OP_PUSH_CLOSURE:
        status = remapOpcodeIndex(operand, remap, remap_count);
        if (status != RESULT_SUCCESS)
          return status;
        break;

      case OP_METHOD_CALL:
      case OP_SUPER_CALL:
        // These encode argc first, then the 16-bit name index.
        status = remapOpcodeIndex(operand + 1, remap, remap_count);
        if (status != RESULT_SUCCESS)
          return status;
        break;

      default:
        break;
    }

    ip = insn.offset + insn.size;
  }
  return RESULT_SUCCESS;
}

void saynaa_bytecode_init(SaynaaBytecode* bytecode) {
  if (bytecode == NULL)
    return;
  bytecode->data = NULL;
  bytecode->size = 0;
  bytecode->flags = 0;
  bytecode->checksum = 0;
  bytecode->timestamp = 0;
}

void saynaa_bytecode_clear(VM* vm, SaynaaBytecode* bytecode) {
  if (bytecode == NULL)
    return;
  if (bytecode->data != NULL) {
    Realloc(vm, bytecode->data, 0);
  }
  saynaa_bytecode_init(bytecode);
}

Result saynaa_bytecode_set_payload(VM* vm, SaynaaBytecode* bytecode,
                                   const uint8_t* payload, size_t payload_size,
                                   uint8_t flags, uint64_t timestamp) {
  if (bytecode == NULL || payload == NULL || payload_size == 0)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  saynaa_bytecode_clear(vm, bytecode);
  bytecode->data = (uint8_t*) Realloc(vm, NULL, payload_size);
  if (bytecode->data == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;
  memcpy(bytecode->data, payload, payload_size);
  bytecode->size = payload_size;
  bytecode->flags = flags;
  bytecode->timestamp = timestamp;
  bytecode->checksum = saynaa_bytecode_crc32(payload, payload_size);
  return RESULT_SUCCESS;
}

static Result saynaa_bytecode_write_file_with_checksum(const char* path,
                                                       const uint8_t* bytecode,
                                                       size_t bytecode_size,
                                                       uint8_t flags, uint64_t timestamp,
                                                       uint32_t checksum) {
  if (path == NULL || bytecode == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  SaynaaBytecodeHeader header;
  saynaa_bytecode_init_header(&header, flags, (uint32_t) bytecode_size, checksum, timestamp);

  uint8_t header_buf[SAYNAA_BYTECODE_HEADER_SIZE];
  Result status = saynaa_bytecode_encode_header(&header, header_buf, sizeof(header_buf));
  if (status != RESULT_SUCCESS)
    return status;

  FILE* file = fopen(path, "wb");
  if (file == NULL)
    return RESULT_BYTECODE_IO_ERROR;

  size_t written = fwrite(header_buf, 1, sizeof(header_buf), file);
  if (written != sizeof(header_buf)) {
    fclose(file);
    return RESULT_BYTECODE_IO_ERROR;
  }

  if (bytecode_size > 0) {
    written = fwrite(bytecode, 1, bytecode_size, file);
    if (written != bytecode_size) {
      fclose(file);
      return RESULT_BYTECODE_IO_ERROR;
    }
  }

  fclose(file);
  return RESULT_SUCCESS;
}

Result saynaa_bytecode_save(const SaynaaBytecode* bytecode, const char* path) {
  if (bytecode == NULL || path == NULL || bytecode->data == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  uint32_t checksum = bytecode->checksum;
  if (checksum == 0 && bytecode->size > 0) {
    checksum = saynaa_bytecode_crc32(bytecode->data, bytecode->size);
  }

  return saynaa_bytecode_write_file_with_checksum(path, bytecode->data,
                                                  bytecode->size, bytecode->flags,
                                                  bytecode->timestamp, checksum);
}

Result saynaa_bytecode_run(VM* vm, const SaynaaBytecode* bytecode) {
  if (vm == NULL || bytecode == NULL || bytecode->data == NULL || bytecode->size == 0) {
    return RESULT_RUNTIME_ERROR;
  }

  // Bytecode execution is a top-level operation just like RunString/RunFile.
  // Without this reset the previous operation's status would stay visible to
  // GetExecutionStatus() after a successful bytecode run.
  vmResetExecutionStatus(vm);

  Module* module = newModule(vm);
  module->context = newContext(vm);
  vmPushTempRef(vm, &module->_super); // module.

  module->path = newString(vm, "@(Bytecode)");
  Result status = saynaa_bytecode_deserialize_module(vm, module, bytecode->data,
                                                     bytecode->size);
  if (status != RESULT_SUCCESS) {
    if (!VM_HAS_ERROR(vm)) {
      vmRaiseBuiltinErrorString(
          vm, vSyntaxError,
          stringFormat(vm, "Bytecode deserialize failed: $",
                       saynaa_status_message(status), false));
    }
    vmPopTempRef(vm); // module.
    return RESULT_COMPILE_ERROR;
  }

  initializeModule(vm, module, true);
  vmRegisterModule(vm, module, module->path);
  module->initialized = true;

  Result result = vmCallFunction(vm, module->body, 0, NULL, NULL);
  vmPopTempRef(vm); // module.
  return result;
}

/*****************************************************************************/
/* PATH HELPERS                                                              */
/*****************************************************************************/

static bool has_suffix(const char* value, const char* suffix) {
  size_t value_len = strlen(value);
  size_t suffix_len = strlen(suffix);
  if (suffix_len > value_len)
    return false;
  return strcmp(value + (value_len - suffix_len), suffix) == 0;
}

char* saynaa_bytecode_build_path(VM* vm, const char* input_path) {
  if (vm == NULL || input_path == NULL)
    return NULL;

  size_t input_len = strlen(input_path);
  size_t ext_len = strlen(SAYNAA_FILE_EXT);
  size_t out_len = 0;
  bool has_sa_ext = has_suffix(input_path, SAYNAA_FILE_EXT) && input_len > ext_len;

  if (has_sa_ext) {
    out_len = input_len - ext_len + strlen(SAYNAA_BYTECODE_EXT);
  } else {
    out_len = input_len + strlen(SAYNAA_BYTECODE_EXT);
  }

  char* out_path = (char*) Realloc(vm, NULL, out_len + 1);
  if (out_path == NULL)
    return NULL;

  if (has_sa_ext) {
    memcpy(out_path, input_path, input_len - ext_len);
    memcpy(out_path + (input_len - ext_len), SAYNAA_BYTECODE_EXT,
           strlen(SAYNAA_BYTECODE_EXT) + 1);
  } else {
    memcpy(out_path, input_path, input_len);
    memcpy(out_path + input_len, SAYNAA_BYTECODE_EXT, strlen(SAYNAA_BYTECODE_EXT) + 1);
  }

  return out_path;
}

/*****************************************************************************/
/* HEADER IO                                                                 */
/*****************************************************************************/

static void write_u32_le(uint8_t* out, uint32_t value) {
  out[0] = (uint8_t) (value & 0xff);
  out[1] = (uint8_t) ((value >> 8) & 0xff);
  out[2] = (uint8_t) ((value >> 16) & 0xff);
  out[3] = (uint8_t) ((value >> 24) & 0xff);
}

static void write_u64_le(uint8_t* out, uint64_t value) {
  out[0] = (uint8_t) (value & 0xff);
  out[1] = (uint8_t) ((value >> 8) & 0xff);
  out[2] = (uint8_t) ((value >> 16) & 0xff);
  out[3] = (uint8_t) ((value >> 24) & 0xff);
  out[4] = (uint8_t) ((value >> 32) & 0xff);
  out[5] = (uint8_t) ((value >> 40) & 0xff);
  out[6] = (uint8_t) ((value >> 48) & 0xff);
  out[7] = (uint8_t) ((value >> 56) & 0xff);
}

static uint32_t read_u32_le(const uint8_t* data) {
  return (uint32_t) data[0] | ((uint32_t) data[1] << 8)
         | ((uint32_t) data[2] << 16) | ((uint32_t) data[3] << 24);
}

static uint64_t read_u64_le(const uint8_t* data) {
  return (uint64_t) data[0] | ((uint64_t) data[1] << 8)
         | ((uint64_t) data[2] << 16) | ((uint64_t) data[3] << 24)
         | ((uint64_t) data[4] << 32) | ((uint64_t) data[5] << 40)
         | ((uint64_t) data[6] << 48) | ((uint64_t) data[7] << 56);
}

void saynaa_bytecode_init_header(SaynaaBytecodeHeader* header, uint8_t flags,
                                 uint32_t bytecode_size, uint32_t checksum,
                                 uint64_t timestamp) {
  if (header == NULL)
    return;

  memset(header->magic, 0, SAYNAA_BYTECODE_MAGIC_SIZE);
  memcpy(header->magic, SAYNAA_BYTECODE_PAYLOAD_MAGIC, SAYNAA_BYTECODE_PAYLOAD_MAGIC_SIZE);
  header->version_major = (uint8_t) VERSION_MAJOR;
  header->version_minor = (uint8_t) VERSION_MINOR;
  header->version_patch = (uint8_t) VERSION_PATCH;
  header->flags = flags;
  header->bytecode_size = bytecode_size;
  header->checksum = checksum;
  header->timestamp = timestamp;
}

Result saynaa_bytecode_encode_header(const SaynaaBytecodeHeader* header,
                                     uint8_t* out, size_t out_size) {
  if (header == NULL || out == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;
  if (out_size < SAYNAA_BYTECODE_HEADER_SIZE)
    return RESULT_BYTECODE_INCOMPLETE_HEADER;

  memcpy(out, header->magic, SAYNAA_BYTECODE_MAGIC_SIZE);
  out[8] = header->version_major;
  out[9] = header->version_minor;
  out[10] = header->version_patch;
  out[11] = header->flags;
  write_u32_le(out + 12, header->bytecode_size);
  write_u32_le(out + 16, header->checksum);
  write_u64_le(out + 20, header->timestamp);

  return RESULT_SUCCESS;
}

Result saynaa_bytecode_decode_header(const uint8_t* data, size_t data_size,
                                     SaynaaBytecodeHeader* out) {
  if (data == NULL || out == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;
  if (data_size < SAYNAA_BYTECODE_HEADER_SIZE)
    return RESULT_BYTECODE_INCOMPLETE_HEADER;

  memcpy(out->magic, data, SAYNAA_BYTECODE_MAGIC_SIZE);
  out->version_major = data[8];
  out->version_minor = data[9];
  out->version_patch = data[10];
  out->flags = data[11];
  out->bytecode_size = read_u32_le(data + 12);
  out->checksum = read_u32_le(data + 16);
  out->timestamp = read_u64_le(data + 20);

  return RESULT_SUCCESS;
}

Result saynaa_bytecode_validate_header(const SaynaaBytecodeHeader* header, size_t total_size) {
  if (header == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  if (memcmp(header->magic, SAYNAA_BYTECODE_PAYLOAD_MAGIC, SAYNAA_BYTECODE_PAYLOAD_MAGIC_SIZE)
      != 0) {
    return RESULT_BYTECODE_INVALID_MAGIC;
  }
  for (uint32_t i = SAYNAA_BYTECODE_PAYLOAD_MAGIC_SIZE;
       i < SAYNAA_BYTECODE_MAGIC_SIZE; i++) {
    if (header->magic[i] != 0)
      return RESULT_BYTECODE_INVALID_MAGIC;
  }

  if (header->version_major != (uint8_t) VERSION_MAJOR)
    return RESULT_BYTECODE_VERSION_MISMATCH;

  if (total_size > 0) {
    if (total_size < SAYNAA_BYTECODE_HEADER_SIZE)
      return RESULT_BYTECODE_INCOMPLETE_HEADER;
    if (header->bytecode_size > total_size - SAYNAA_BYTECODE_HEADER_SIZE)
      return RESULT_BYTECODE_SIZE_MISMATCH;
  }

  return RESULT_SUCCESS;
}

uint32_t saynaa_bytecode_crc32(const uint8_t* data, size_t size) {
  static uint32_t table[256];
  static bool table_ready = false;

  if (!table_ready) {
    for (uint32_t i = 0; i < 256; i++) {
      uint32_t c = i;
      for (int j = 0; j < 8; j++) {
        if (c & 1)
          c = 0xedb88320u ^ (c >> 1);
        else
          c = c >> 1;
      }
      table[i] = c;
    }
    table_ready = true;
  }

  uint32_t crc = 0xffffffffu;
  for (size_t i = 0; i < size; i++) {
    uint8_t byte = data[i];
    crc = table[(crc ^ byte) & 0xff] ^ (crc >> 8);
  }

  return crc ^ 0xffffffffu;
}

Result saynaa_bytecode_validate_checksum(const SaynaaBytecodeHeader* header,
                                         const uint8_t* bytecode, size_t bytecode_size) {
  if (header == NULL || bytecode == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  if (bytecode_size != header->bytecode_size)
    return RESULT_BYTECODE_SIZE_MISMATCH;

  uint32_t computed = saynaa_bytecode_crc32(bytecode, bytecode_size);
  if (computed != header->checksum)
    return RESULT_BYTECODE_CHECKSUM_MISMATCH;

  return RESULT_SUCCESS;
}

Result saynaa_bytecode_validate_payload(const uint8_t* payload, size_t payload_size) {
  if (payload == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;
  size_t offset = 0;
  if (payload_size >= SAYNAA_BYTECODE_PAYLOAD_MAGIC_SIZE
      && memcmp(payload, SAYNAA_BYTECODE_PAYLOAD_MAGIC, SAYNAA_BYTECODE_PAYLOAD_MAGIC_SIZE)
             == 0) {
    offset = SAYNAA_BYTECODE_PAYLOAD_MAGIC_SIZE;
  }
  if (payload_size < offset + 1)
    return RESULT_BYTECODE_TRUNCATED;
  uint8_t version = payload[offset];
  if (version != SAYNAA_BYTECODE_PAYLOAD_VERSION)
    return RESULT_BYTECODE_VERSION_MISMATCH;
  return RESULT_SUCCESS;
}

Result saynaa_bytecode_write_file(const char* path, const uint8_t* bytecode,
                                  size_t bytecode_size, uint8_t flags, uint64_t timestamp) {
  if (path == NULL || bytecode == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  uint32_t checksum = saynaa_bytecode_crc32(bytecode, bytecode_size);
  return saynaa_bytecode_write_file_with_checksum(path, bytecode, bytecode_size,
                                                  flags, timestamp, checksum);
}

/*****************************************************************************/
/* PAYLOAD IO                                                                */
/*****************************************************************************/

typedef enum {
  SAYNAA_BC_CONST_NULL = 0,
  SAYNAA_BC_CONST_BOOL = 1,
  SAYNAA_BC_CONST_NUMBER = 2,
  SAYNAA_BC_CONST_STRING = 3,
  SAYNAA_BC_CONST_FUNCTION = 4,
  SAYNAA_BC_CONST_CLASS = 5,
} SaynaaBytecodeConstTag;

static void bc_write_u8(ByteBuffer* out, VM* vm, uint8_t value) {
  ByteBufferWrite(out, vm, value);
}

#define SAYNAA_BC_VARINT_MAX_BYTES 10

// MSB-varint (same direction as Lua's dump/load): each byte stores 7 bits,
// and all but the last byte have the continuation flag set.
static void bc_write_varu(ByteBuffer* out, VM* vm, uint64_t value) {
  uint8_t buff[SAYNAA_BC_VARINT_MAX_BYTES];
  uint32_t n = 1;

  buff[SAYNAA_BC_VARINT_MAX_BYTES - 1] = (uint8_t) (value & 0x7fu);
  while ((value >>= 7) != 0) {
    buff[SAYNAA_BC_VARINT_MAX_BYTES - (++n)] = (uint8_t) ((value & 0x7fu) | 0x80u);
  }

  ByteBufferAddString(out, vm, (const char*) (buff + SAYNAA_BC_VARINT_MAX_BYTES - n), n);
}

static void bc_write_vari32(ByteBuffer* out, VM* vm, int32_t value) {
  // ZigZag encoding keeps small negative/positive values compact.
  uint32_t uv = ((uint32_t) value << 1) ^ (uint32_t) (value >> 31);
  bc_write_varu(out, vm, uv);
}

static void bc_write_double(ByteBuffer* out, VM* vm, double value) {
  uint64_t bits = utilDoubleToBits(value);
  uint8_t bytes[8];
  write_u64_le(bytes, bits);
  ByteBufferAddString(out, vm, (const char*) bytes, 8);
}

typedef struct {
  const uint8_t* data;
  size_t size;
  size_t offset;
} BytecodeReader;

static bool bc_read_bytes(BytecodeReader* reader, uint8_t* out, size_t length) {
  if (reader->offset + length > reader->size)
    return false;
  if (out != NULL) {
    memcpy(out, reader->data + reader->offset, length);
  }
  reader->offset += length;
  return true;
}

static bool bc_read_u8(BytecodeReader* reader, uint8_t* out) {
  return bc_read_bytes(reader, out, 1);
}

static Result bc_read_varu(BytecodeReader* reader, uint64_t limit, uint64_t* out) {
  uint64_t value = 0;
  uint64_t shifted_limit = limit >> 7;

  uint8_t b = 0;
  do {
    if (!bc_read_u8(reader, &b))
      return RESULT_BYTECODE_TRUNCATED;

    if (value > shifted_limit) {
      return RESULT_BYTECODE_INVALID_FORMAT;
    }

    value = (value << 7) | (uint64_t) (b & 0x7fu);
  } while ((b & 0x80u) != 0);

  if (value > limit) {
    return RESULT_BYTECODE_INVALID_FORMAT;
  }

  *out = value;
  return RESULT_SUCCESS;
}

static Result bc_read_vari32(BytecodeReader* reader, int32_t* out) {
  uint64_t raw = 0;
  Result status = bc_read_varu(reader, UINT32_MAX, &raw);
  if (status != RESULT_SUCCESS)
    return status;

  uint32_t uv = (uint32_t) raw;
  uint32_t decoded = (uv >> 1) ^ (0u - (uv & 1u));
  *out = (int32_t) decoded;
  return RESULT_SUCCESS;
}

static bool bc_read_double(BytecodeReader* reader, double* out) {
  uint8_t bytes[8];
  if (!bc_read_bytes(reader, bytes, sizeof(bytes)))
    return false;
  uint64_t bits = read_u64_le(bytes);
  *out = utilDoubleFromBits(bits);
  return true;
}

static int find_constant_index(Module* module, Var value) {
  for (uint32_t i = 0; i < module->context->constants.count; i++) {
    if (isValuesSame(module->context->constants.data[i], value))
      return (int) i;
  }
  return -1;
}

static void bc_write_string_nullable(ByteBuffer* out, VM* vm, const char* text,
                                     uint32_t length) {
  if (text == NULL) {
    bc_write_varu(out, vm, 0);
    return;
  }

  // Store length as (len + 1) so zero is reserved for NULL.
  bc_write_varu(out, vm, (uint64_t) length + 1u);
  if (length > 0) {
    ByteBufferAddString(out, vm, text, length);
  }
}

static void bc_write_string_obj_nullable(ByteBuffer* out, VM* vm, String* value) {
  if (value == NULL) {
    bc_write_varu(out, vm, 0);
    return;
  }
  bc_write_string_nullable(out, vm, value->data, value->length);
}

Result saynaa_bytecode_serialize_module(VM* vm, Module* module, ByteBuffer* out) {
  if (vm == NULL || module == NULL || out == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;
  if (module->body == NULL || module->body->fn == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;
  bc_write_u8(out, vm, SAYNAA_BYTECODE_PAYLOAD_VERSION);

  bc_write_varu(out, vm, module->context->constants.count);

  for (uint32_t i = 0; i < module->context->constants.count; i++) {
    Var constant = module->context->constants.data[i];

    if (IS_NULL(constant)) {
      bc_write_u8(out, vm, SAYNAA_BC_CONST_NULL);
      continue;
    }

    if (IS_BOOL(constant)) {
      bc_write_u8(out, vm, SAYNAA_BC_CONST_BOOL);
      bc_write_u8(out, vm, AS_BOOL(constant) ? 1 : 0);
      continue;
    }

    if (IS_NUM(constant)) {
      bc_write_u8(out, vm, SAYNAA_BC_CONST_NUMBER);
      bc_write_double(out, vm, AS_NUM(constant));
      continue;
    }

    if (!IS_OBJ(constant))
      return RESULT_BYTECODE_UNSUPPORTED_CONST;

    Object* obj = AS_OBJ(constant);
    switch (obj->type) {
      case OBJ_STRING:
        {
          String* str = (String*) obj;
          bc_write_u8(out, vm, SAYNAA_BC_CONST_STRING);
          bc_write_varu(out, vm, str->length);
          if (str->length > 0) {
            ByteBufferAddString(out, vm, str->data, str->length);
          }
        }
        break;

      case OBJ_FUNC:
        {
          Function* fn = (Function*) obj;
          if (fn->is_native || fn->fn == NULL)
            return RESULT_BYTECODE_UNSUPPORTED_CONST;

          if (fn->name == NULL)
            return RESULT_BYTECODE_INVALID_FORMAT;
          if (fn->upvalue_count < 0)
            return RESULT_BYTECODE_INVALID_FORMAT;

          bc_write_u8(out, vm, SAYNAA_BC_CONST_FUNCTION);
          bc_write_string_nullable(out, vm, fn->name, (uint32_t) strlen(fn->name));
          if (fn->docstring != NULL) {
            bc_write_string_nullable(out, vm, fn->docstring,
                                     (uint32_t) strlen(fn->docstring));
          } else {
            bc_write_varu(out, vm, 0);
          }
          bc_write_vari32(out, vm, fn->arity);
          bc_write_u8(out, vm, fn->is_method ? 1 : 0);
          bc_write_varu(out, vm, (uint64_t) fn->upvalue_count);
          bc_write_vari32(out, vm, fn->fn->stack_size);

          bc_write_varu(out, vm, fn->fn->opcodes.count);
          if (fn->fn->opcodes.count > 0) {
            ByteBufferAddString(out, vm, (const char*) fn->fn->opcodes.data,
                                fn->fn->opcodes.count);
          }

          bc_write_varu(out, vm, fn->fn->oplines.count);
          for (uint32_t j = 0; j < fn->fn->oplines.count; j++) {
            bc_write_varu(out, vm, fn->fn->oplines.data[j]);
          }
        }
        break;

      case OBJ_CLASS:
        {
          Class* cls = (Class*) obj;
          if (cls->name == NULL)
            return RESULT_BYTECODE_INVALID_FORMAT;

          bc_write_u8(out, vm, SAYNAA_BC_CONST_CLASS);
          bc_write_string_obj_nullable(out, vm, cls->name);
          if (cls->docstring != NULL) {
            bc_write_string_nullable(out, vm, cls->docstring,
                                     (uint32_t) strlen(cls->docstring));
          } else {
            bc_write_varu(out, vm, 0);
          }
          bc_write_varu(out, vm, (uint64_t) cls->class_of);
        }
        break;

      default:
        return RESULT_BYTECODE_UNSUPPORTED_CONST;
    }
  }

  int body_index = find_constant_index(module, VAR_OBJ(module->body->fn));
  if (body_index < 0)
    return RESULT_BYTECODE_INVALID_FORMAT;
  bc_write_varu(out, vm, (uint32_t) body_index);

  return RESULT_SUCCESS;
}

static Result bc_read_module_string(BytecodeReader* reader, VM* vm,
                                    bool nullable, String** out) {
  uint64_t encoded_len = 0;
  Result status = bc_read_varu(reader, (uint64_t) UINT32_MAX + 1u, &encoded_len);
  if (status != RESULT_SUCCESS)
    return status;

  if (encoded_len == 0) {
    if (!nullable)
      return RESULT_BYTECODE_INVALID_FORMAT;
    *out = NULL;
    return RESULT_SUCCESS;
  }

  uint64_t len64 = encoded_len - 1u;
  if (len64 > reader->size - reader->offset)
    return RESULT_BYTECODE_TRUNCATED;

  uint32_t len = (uint32_t) len64;
  *out = newInternedStringLength(vm, (const char*) (reader->data + reader->offset), len);
  reader->offset += len;
  return RESULT_SUCCESS;
}

Result saynaa_bytecode_deserialize_module(VM* vm, Module* module,
                                          const uint8_t* data, size_t data_size) {
  if (vm == NULL || module == NULL || data == NULL)
    return RESULT_BYTECODE_INVALID_ARGUMENT;

  BytecodeReader reader;
  reader.data = data;
  reader.size = data_size;
  reader.offset = 0;

  size_t magic_size = SAYNAA_BYTECODE_PAYLOAD_MAGIC_SIZE;
  char* payload_magic = SAYNAA_BYTECODE_PAYLOAD_MAGIC;
  if (reader.size - reader.offset >= magic_size
      && memcmp(reader.data + reader.offset, &payload_magic, magic_size) == 0) {
    reader.offset += magic_size;
  }

  uint8_t version = 0;
  if (!bc_read_u8(&reader, &version))
    return RESULT_BYTECODE_TRUNCATED;
  if (version != SAYNAA_BYTECODE_PAYLOAD_VERSION)
    return RESULT_BYTECODE_VERSION_MISMATCH;

  uint64_t constants_count64 = 0;
  Result status = bc_read_varu(&reader, MAX_CONSTANTS, &constants_count64);
  if (status != RESULT_SUCCESS)
    return status;
  uint32_t constants_count = (uint32_t) constants_count64;

  bool needs_remap = module->context->constants.count != 0;
  VarBufferReserve(&module->context->constants, vm,
                   module->context->constants.count + constants_count);

  uint32_t* remap = NULL;
  FunctionList fn_list = {0};

// Every failure after the scratch buffers below are allocated must unwind
// through the shared cleanup label, otherwise malformed bytecode leaks.
#define BC_FAIL(code) \
  do { \
    status = (code); \
    goto cleanup; \
  } while (false)
  if (needs_remap) {
    remap = (uint32_t*) vmRealloc(vm, NULL, 0, sizeof(uint32_t) * constants_count);
    if (remap == NULL)
      return RESULT_BYTECODE_IO_ERROR;
  }

  for (uint32_t i = 0; i < constants_count; i++) {
    uint8_t tag = 0;
    if (!bc_read_u8(&reader, &tag))
      BC_FAIL(RESULT_BYTECODE_TRUNCATED);

    switch ((SaynaaBytecodeConstTag) tag) {
      case SAYNAA_BC_CONST_NULL:
        if (needs_remap) {
          remap[i] = moduleAddConstant(vm, module, VAR_NULL);
        } else {
          VarBufferWrite(&module->context->constants, vm, VAR_NULL);
        }
        break;

      case SAYNAA_BC_CONST_BOOL:
        {
          uint8_t value = 0;
          if (!bc_read_u8(&reader, &value))
            BC_FAIL(RESULT_BYTECODE_TRUNCATED);
          if (needs_remap) {
            remap[i] = moduleAddConstant(vm, module, VAR_BOOL(value != 0));
          } else {
            VarBufferWrite(&module->context->constants, vm, VAR_BOOL(value != 0));
          }
        }
        break;

      case SAYNAA_BC_CONST_NUMBER:
        {
          double value = 0;
          if (!bc_read_double(&reader, &value))
            BC_FAIL(RESULT_BYTECODE_TRUNCATED);
          if (needs_remap) {
            remap[i] = moduleAddConstant(vm, module, VAR_NUM(value));
          } else {
            VarBufferWrite(&module->context->constants, vm, VAR_NUM(value));
          }
        }
        break;

      case SAYNAA_BC_CONST_STRING:
        {
          uint64_t length64 = 0;
          status = bc_read_varu(&reader, UINT32_MAX, &length64);
          if (status != RESULT_SUCCESS)
            goto cleanup;

          if (length64 > reader.size - reader.offset)
            BC_FAIL(RESULT_BYTECODE_TRUNCATED);

          uint32_t length = (uint32_t) length64;
          if (needs_remap) {
            int name_index = 0;
            moduleAddString(module, vm, (const char*) (reader.data + reader.offset),
                            length, &name_index);
            remap[i] = (uint32_t) name_index;
          } else {
            String* name = newInternedStringLength(
                vm, (const char*) (reader.data + reader.offset), length);
            VarBufferWrite(&module->context->constants, vm, VAR_OBJ(name));
          }
          reader.offset += length;
        }
        break;

      case SAYNAA_BC_CONST_FUNCTION:
        {
          String* name = NULL;
          String* doc = NULL;

          status = bc_read_module_string(&reader, vm, false, &name);
          if (status != RESULT_SUCCESS)
            goto cleanup;

          status = bc_read_module_string(&reader, vm, true, &doc);
          if (status != RESULT_SUCCESS)
            goto cleanup;

          int32_t arity = 0;
          status = bc_read_vari32(&reader, &arity);
          if (status != RESULT_SUCCESS)
            goto cleanup;

          uint8_t is_method = 0;
          if (!bc_read_u8(&reader, &is_method))
            BC_FAIL(RESULT_BYTECODE_TRUNCATED);
          if (is_method != 0 && is_method != 1)
            BC_FAIL(RESULT_BYTECODE_INVALID_FORMAT);

          uint64_t upvalue_count64 = 0;
          status = bc_read_varu(&reader, MAX_UPVALUES, &upvalue_count64);
          if (status != RESULT_SUCCESS)
            goto cleanup;

          int32_t stack_size = 0;
          status = bc_read_vari32(&reader, &stack_size);
          if (status != RESULT_SUCCESS)
            goto cleanup;
          if (stack_size < 0 || (size_t) stack_size >= (MAX_STACK_SIZE / sizeof(Var))) {
            BC_FAIL(RESULT_BYTECODE_INVALID_FORMAT);
          }

          uint64_t opcodes_count64 = 0;
          status = bc_read_varu(&reader, UINT32_MAX, &opcodes_count64);
          if (status != RESULT_SUCCESS)
            goto cleanup;
          if (opcodes_count64 > reader.size - reader.offset)
            BC_FAIL(RESULT_BYTECODE_TRUNCATED);

          uint32_t opcodes_count = (uint32_t) opcodes_count64;
          uint32_t oplines_count = 0;
          Function* fn = newFunctionRaw(vm, module, name, doc, arity,
                                        is_method != 0, (int) upvalue_count64);
          vmPushTempRef(vm, &fn->_super); // fn.

          fn->fn->stack_size = stack_size;

          if (opcodes_count > 0) {
            ByteBufferReserve(&fn->fn->opcodes, vm, opcodes_count);
            memcpy(fn->fn->opcodes.data, reader.data + reader.offset, opcodes_count);
            fn->fn->opcodes.count = opcodes_count;
            reader.offset += opcodes_count;
          }

          uint64_t oplines_count64 = 0;
          status = bc_read_varu(&reader, UINT32_MAX, &oplines_count64);
          if (status != RESULT_SUCCESS) {
            vmPopTempRef(vm); // fn.
            goto cleanup;
          }
          if (oplines_count64 > opcodes_count64 + 1u) {
            vmPopTempRef(vm); // fn.
            BC_FAIL(RESULT_BYTECODE_INVALID_FORMAT);
          }
          oplines_count = (uint32_t) oplines_count64;

          if (oplines_count > 0) {
            UintBufferReserve(&fn->fn->oplines, vm, oplines_count);
            for (uint32_t j = 0; j < oplines_count; j++) {
              uint64_t line64 = 0;
              status = bc_read_varu(&reader, UINT32_MAX, &line64);
              if (status != RESULT_SUCCESS) {
                vmPopTempRef(vm); // fn.
                goto cleanup;
              }
              fn->fn->oplines.data[j] = (uint32_t) line64;
            }
            fn->fn->oplines.count = oplines_count;
          }

          VarBufferWrite(&module->context->constants, vm, VAR_OBJ(fn));
          if (needs_remap)
            remap[i] = module->context->constants.count - 1;

          // Validation is deferred until every constant has been read. An
          // instruction's constant operands may refer to constants serialized
          // after the function that uses them.
          if (!functionListPush(vm, &fn_list, fn)) {
            vmPopTempRef(vm); // fn.
            status = RESULT_BYTECODE_IO_ERROR;
            goto cleanup;
          }
          vmPopTempRef(vm); // fn.
        }
        break;

      case SAYNAA_BC_CONST_CLASS:
        {
          String* name = NULL;
          String* doc = NULL;

          status = bc_read_module_string(&reader, vm, false, &name);
          if (status != RESULT_SUCCESS)
            goto cleanup;

          status = bc_read_module_string(&reader, vm, true, &doc);
          if (status != RESULT_SUCCESS)
            goto cleanup;

          uint64_t class_of64 = 0;
          status = bc_read_varu(&reader, UINT8_MAX, &class_of64);
          if (status != RESULT_SUCCESS)
            goto cleanup;

          Class* cls = newClassRaw(vm, module, name, doc);
          vmPushTempRef(vm, &cls->_super); // cls.
          cls->class_of = (VarType) (uint8_t) class_of64;
          VarBufferWrite(&module->context->constants, vm, VAR_OBJ(cls));
          if (needs_remap) {
            remap[i] = module->context->constants.count - 1;
          }
          vmPopTempRef(vm); // cls.
        }
        break;

      default:
        status = RESULT_BYTECODE_UNSUPPORTED_CONST;
        goto cleanup;
    }
  }

  uint64_t body_index64 = 0;
  status = bc_read_varu(&reader, UINT32_MAX, &body_index64);
  if (status != RESULT_SUCCESS)
    goto cleanup;

  if (body_index64 >= constants_count64) {
    status = RESULT_BYTECODE_INVALID_FORMAT;
    goto cleanup;
  }

  // The whole constant table is now available, so validate every function
  // with an index space that matches its operands (serialized indices when
  // remapping is needed, module indices otherwise).
  {
    SaynaaDecodeContext decode_ctx;
    decode_ctx.module = module;
    decode_ctx.remap = needs_remap ? remap : NULL;
    decode_ctx.remap_count = needs_remap ? constants_count : 0u;
    for (uint32_t i = 0; i < fn_list.count; i++) {
      status = validateFunctionOpcodes(vm, fn_list.data[i], &decode_ctx);
      if (status != RESULT_SUCCESS)
        goto cleanup;
    }
  }

  Var body_fn = VAR_NULL;
  if (needs_remap) {
    for (uint32_t i = 0; i < fn_list.count; i++) {
      status = remapFunctionConstants(fn_list.data[i], remap, constants_count);
      if (status != RESULT_SUCCESS)
        goto cleanup;
    }

    uint32_t mapped_body = remap[(uint32_t) body_index64];
    body_fn = module->context->constants.data[mapped_body];
  } else {
    if (body_index64 >= (uint64_t) module->context->constants.count) {
      status = RESULT_BYTECODE_INVALID_FORMAT;
      goto cleanup;
    }
    body_fn = module->context->constants.data[(uint32_t) body_index64];
  }
  if (!IS_OBJ_TYPE(body_fn, OBJ_FUNC)) {
    status = RESULT_BYTECODE_INVALID_FORMAT;
    goto cleanup;
  }

  Closure* body = newClosure(vm, (Function*) AS_OBJ(body_fn));
  vmPushTempRef(vm, &body->_super); // body.
  module->body = body;
  vmPopTempRef(vm); // body.

  moduleSetGlobal(vm, module, IMPLICIT_MAIN_NAME,
                  (uint32_t) strlen(IMPLICIT_MAIN_NAME), VAR_OBJ(module->body));

  // Keep strict parsing to detect accidental schema mismatches early.
  if (reader.offset != reader.size) {
    status = RESULT_BYTECODE_INVALID_FORMAT;
    goto cleanup;
  }

  status = RESULT_SUCCESS;

cleanup:
  functionListClear(vm, &fn_list);
  if (needs_remap && remap != NULL)
    vmRealloc(vm, remap, sizeof(uint32_t) * constants_count, 0);
  return status;
#undef BC_FAIL
}
