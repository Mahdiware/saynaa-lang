/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_debug.h"

#include "../runtime/saynaa_vm.h"
#include "../shared/saynaa_decode.h"

#include <stdio.h>

// FIXME:
// Refactor this. Maybe move to a module, Rgb values are hardcoded ?!
// Should check stderr/stdout etc.
static void _printRed(VM* vm, const char* msg) {
  if (vm->config.use_ansi_escape) {
    vm->config.stderr_write(vm, "\033[38;2;220;100;100m");
    vm->config.stderr_write(vm, msg);
    vm->config.stderr_write(vm, "\033[0m");
  } else {
    vm->config.stderr_write(vm, msg);
  }
}

void reportCompileTimeError(VM* vm, const char* path, int line, const char* source,
                            const char* at, int length, const char* fmt, va_list args) {
  WriteFn writefn = vm->config.stderr_write;
  if (writefn == NULL)
    return;

  ByteBuffer buff;
  ByteBufferInit(&buff);
  {
    // Initial size set to 512. Will grow if needed.
    ByteBufferReserve(&buff, vm, 512);

    buff.count = 0;
    writefn(vm, path);
    writefn(vm, ":");
    snprintf((char*) buff.data, buff.capacity, "%d", line);
    writefn(vm, (char*) buff.data);
    _printRed(vm, " error: ");

    // Print the error message.
    buff.count = 0;

    va_list args_copy;
    va_copy(args_copy, args);
    int size = vsnprintf(NULL, 0, fmt, args_copy) + 1;
    va_end(args_copy);

    ASSERT(size >= 0, "vnsprintf() failed.");
    ByteBufferReserve(&buff, vm, size);
    vsnprintf((char*) buff.data, size, fmt, args);
    writefn(vm, (char*) buff.data);
    writefn(vm, "\n");

    // Print the lines. (TODO: Optimize it).

    int start = line - 2; // First line.
    if (start < 1)
      start = 1;
    int end = start + 5; // Exclisive last line.

    int line_number_width = 5;

    int curr_line = line;
    const char* c = at;

    // Get the first character of the [start] line.
    if (c != source) {
      do {
        c--;
        if (*c == '\n')
          curr_line--;
        if (c == source)
          break;
      } while (curr_line >= start);
    }

    curr_line = start;
    if (c != source) {
      ASSERT(*c == '\n', OOPS);
      c++; // Enter the line.
    }

    // Print each lines.
    while (curr_line < end) {
      buff.count = 0;
      snprintf((char*) buff.data, buff.capacity, "%*d", line_number_width, curr_line);
      writefn(vm, (char*) buff.data);
      writefn(vm, " | ");

      if (curr_line != line) {
        // Run to the line end.
        const char* line_start = c;
        while (*c != '\0' && *c != '\n')
          c++;

        buff.count = 0;
        ByteBufferAddString(&buff, vm, line_start, (uint32_t) (c - line_start));
        ByteBufferWrite(&buff, vm, '\0');
        writefn(vm, (char*) buff.data);
        writefn(vm, "\n");

      } else {
        const char* line_start = c;

        // Print line till error.
        buff.count = 0;
        if (at >= line_start) {
          ByteBufferAddString(&buff, vm, line_start, (uint32_t) (at - line_start));
        }
        ByteBufferWrite(&buff, vm, '\0');
        writefn(vm, (char*) buff.data);

        // Print error token - if the error token is a new line ignore it.
        if (*at != '\n') {
          buff.count = 0;
          ByteBufferAddString(&buff, vm, at, length);
          ByteBufferWrite(&buff, vm, '\0');
          _printRed(vm, (char*) buff.data);

          // Run to the line end. Note that tk.length is not reliable
          // and sometimes longer than the actual string which will
          // cause a buffer overflow.
          const char* tail_start = at;
          for (int i = 0; i < length; i++) {
            if (*tail_start == '\0')
              break;
            tail_start++;
          }

          c = tail_start;
          while (*c != '\0' && *c != '\n')
            c++;

          // Print rest of the line.
          if (c != tail_start) {
            buff.count = 0;
            ByteBufferAddString(&buff, vm, tail_start, (uint32_t) (c - tail_start));
            ByteBufferWrite(&buff, vm, '\0');
            writefn(vm, (char*) buff.data);
          }
        } else {
          c = at; // Run 'c' to the end of the line.
        }
        writefn(vm, "\n");

        // White space before error token.
        buff.count = 0;
        ByteBufferFill(&buff, vm, ' ', line_number_width);
        ByteBufferAddString(&buff, vm, " | ", 3);

        for (const char* c2 = line_start; c2 < at; c2++) {
          char white_space = (*c2 == '\t') ? '\t' : ' ';
          ByteBufferWrite(&buff, vm, white_space);
        }

        ByteBufferWrite(&buff, vm, '\0');
        writefn(vm, (char*) buff.data);

        // Error token underline.
        buff.count = 0;
        ByteBufferFill(&buff, vm, '^', (uint32_t) (length ? length : 1));
        ByteBufferWrite(&buff, vm, '\0');
        _printRed(vm, (char*) buff.data);
        writefn(vm, "\n");
      }

      if (*c == '\0')
        break;
      curr_line++;
      c++;
    }
  }
  ByteBufferClear(&buff, vm);
}

static void _reportStackFrame(VM* vm, CallFrame* frame) {
  WriteFn writefn = vm->config.stderr_write;
  const Function* fn = frame->closure->fn;
  ASSERT(!fn->is_native, OOPS);

  // After fetching the instruction the ip will be inceased so we're
  // reducing it by 1. But stack overflows are occure before executing
  // any instruction of that function, so the instruction_index possibly
  // be -1 (set it to zero in that case).
  int instruction_index = (int) (frame->ip - fn->fn->opcodes.data) - 1;
  if (instruction_index == -1)
    instruction_index++;

  int line = fn->fn->oplines.data[instruction_index];

  if (fn->owner->path == NULL) {
    writefn(vm, "  [at:");
    char buff[STR_INT_BUFF_SIZE];
    sprintf(buff, "%2d", line);
    writefn(vm, buff);
    writefn(vm, "] ");
    writefn(vm, fn->name);
    writefn(vm, "()\n");

  } else {
    writefn(vm, "  ");
    writefn(vm, fn->name);
    writefn(vm, "() [");
    writefn(vm, fn->owner->path->data);
    writefn(vm, ":");
    char buff[STR_INT_BUFF_SIZE];
    sprintf(buff, "%d", line);
    writefn(vm, buff);
    writefn(vm, "]\n");
  }
}

void reportRuntimeError(VM* vm, Fiber* fiber) {
  WriteFn writefn = vm->config.stderr_write;
  if (writefn == NULL || fiber == NULL || fiber->error == NULL)
    return;

  // Error message. Catchable exceptions report their real class so an uncaught
  // failure reads like "ZeroDivisionError: division by zero". Fatal internal
  // errors are reported distinctly and never as a language exception.
  if (fiber->fatal_error) {
    _printRed(vm, "Fatal internal error: ");
  } else {
    _printRed(vm, "Error: ");
  }
  if (IS_OBJ_TYPE(fiber->exception, OBJ_INST)) {
    Instance* inst = (Instance*) AS_OBJ(fiber->exception);
    if (inst->cls != NULL && inst->cls->name != NULL) {
      writefn(vm, inst->cls->name->data);
      writefn(vm, ": ");
    }
  }
  writefn(vm, fiber->error->data);
  writefn(vm, "\n");

  // A fatal failure may have been raised from corrupt frame state. Reporting
  // must not itself dereference that state.
  if (fiber->frames == NULL || fiber->frame_count <= 0)
    return;

  // If the stack frames are greater than 2 * max_dump_frames + 1,
  // we're only print the first [max_dump_frames] and last [max_dump_frames]
  // lines.
  int max_dump_frames = 10;

  if (fiber->frame_count > 2 * max_dump_frames) {
    for (int i = 0; i < max_dump_frames; i++) {
      CallFrame* frame = &fiber->frames[fiber->frame_count - 1 - i];
      _reportStackFrame(vm, frame);
    }

    int skipped_count = fiber->frame_count - max_dump_frames * 2;
    writefn(vm, "  ...  skipping ");
    char buff[STR_INT_BUFF_SIZE];
    sprintf(buff, "%d", skipped_count);
    writefn(vm, buff);
    writefn(vm, " stack frames\n");

    for (int i = max_dump_frames; i >= 0; i--) {
      CallFrame* frame = &fiber->frames[i];
      _reportStackFrame(vm, frame);
    }

  } else {
    for (int i = fiber->frame_count - 1; i >= 0; i--) {
      CallFrame* frame = &fiber->frames[i];
      _reportStackFrame(vm, frame);
    }
  }
}

// Opcode names array.
static const char* op_names[] = {
#define OPCODE(name, params, stack) #name,
#include "../shared/saynaa_opcodes.h"
#undef OPCODE
};

static void dumpValue(VM* vm, Var value) {
  if (!vm->config.stdout_write)
    return;
  String* repr = toRepr(vm, value);
  vm->config.stdout_write(vm, repr->data);
  // String repr will be garbage collected - No need to clean.
}

String* dumpFunctionCode(VM* vm, Function* func) {
  ByteBuffer bb;
  ByteBufferInit(&bb);

  if (func == NULL) {
    ASSERT(vm->fiber != NULL && vm->fiber->frame_count > 0, OOPS);
    CallFrame* frame = &vm->fiber->frames[vm->fiber->frame_count - 1];
    Module* module = frame->closure->fn->owner;
    ASSERT(module != NULL, OOPS);
    ASSERT(module->body != NULL, OOPS);
    func = module->body->fn;
  }

  if (func->fn == NULL) {
    return NULL;
  }

  // Validate function bytecode pointers to avoid crashes when disassembling
  // potentially corrupted or native functions.
  if (func->fn->opcodes.data == NULL || func->fn->oplines.data == NULL) {
    ByteBufferClear(&bb, vm);
    return newStringLength(vm, "<invalid or empty bytecode>",
                           (uint32_t) strlen("<invalid or empty bytecode>"));
  }

#define _INDENTATION "  "
#define _INT_WIDTH 5 // Width of the integer string to print.

// Helpers to append into the byte buffer instead of writing to stdout.
#define PRINT(str) \
  ByteBufferAddString(&bb, vm, (const uint8_t*) (str), (uint32_t) strlen(str))
#define NEWLINE() ByteBufferWrite(&bb, vm, '\n')

#define _PRINT_INT(value, width) \
  do { \
    char sbuff[STR_INT_BUFF_SIZE]; \
    int length; \
    if ((width) > 0) \
      length = sprintf(sbuff, "%*d", (width), value); \
    else \
      length = sprintf(sbuff, "%d", value); \
    sbuff[length] = '\0'; \
    PRINT(sbuff); \
  } while (false)
#define PRINT_INT(value) _PRINT_INT(value, _INT_WIDTH)

#define READ_BYTE() (opcodes[i++])
#define READ_SHORT() (i += 2, opcodes[i - 2] << 8 | opcodes[i - 1])

#define NO_ARGS() NEWLINE()

#define BYTE_ARG() \
  do { \
    PRINT_INT(READ_BYTE()); \
    NEWLINE(); \
  } while (false)

#define SHORT_ARG() \
  do { \
    PRINT_INT(READ_SHORT()); \
    NEWLINE(); \
  } while (false)

  uint32_t i = 0;
  uint8_t* opcodes = func->fn->opcodes.data;
  uint32_t* lines = func->fn->oplines.data;
  uint32_t line = 1, last_line = 0;

  const uint32_t oplines_count = func->fn->oplines.count;

  // Either path or name should be valid to a module.
  ASSERT(func->owner->path != NULL || func->owner->name != NULL, OOPS);
  const char* path = (func->owner->path) ? func->owner->path->data
                                         : func->owner->name->data;

  // Write header: Instruction Dump of function 'fn' "path."\n
  ByteBufferAddStringFmt(&bb, vm, "Instruction Dump of function %s %s\n", func->name, path);

  while (i < func->fn->opcodes.count) {
    ASSERT_INDEX(i, func->fn->opcodes.count);

    // Prints the line number (guarded).
    if (i < oplines_count) {
      line = lines[i];
    } else {
      line = last_line;
    }
    if (line != last_line) {
      last_line = line;
      PRINT(_INDENTATION);
      _PRINT_INT(line, _INT_WIDTH - 1);
      PRINT(":");

    } else {
      PRINT(_INDENTATION "     ");
    }

    // Prints: INDENTATION "%4d  %-16s"
    PRINT(_INDENTATION);
    _PRINT_INT(i, _INT_WIDTH - 1);
    PRINT(_INDENTATION);

    // Use the shared decoder so disassembly and validation always agree on
    // instruction boundaries, including PUSH_TRY and PUSH_CLOSURE tails.
    SaynaaDecodeContext decode_ctx;
    decode_ctx.module = func->owner;
    decode_ctx.remap = NULL;
    decode_ctx.remap_count = 0;
    SaynaaInstruction insn;
    Result status = saynaa_decode_instruction(
        opcodes, func->fn->opcodes.count, i, &decode_ctx, &insn);
    if (status != RESULT_SUCCESS) {
      ByteBufferAddStringFmt(&bb, vm, "<invalid-opcode:%u>", opcodes[i]);
      NEWLINE();
      i++; // advance past this byte
      // Truncate if buffer grows too large
      if (bb.count > (1u << 20)) {
        ByteBufferAddString(&bb, vm, "<disassembly truncated>",
                            (uint32_t) strlen("<disassembly truncated>"));
        NEWLINE();
        break;
      }
      continue;
    }

    uint8_t raw_op = insn.opcode;
    const char* op_name = op_names[raw_op];
    uint32_t op_length = (uint32_t) strlen(op_name);
    PRINT(op_name);
    /* Padding: print spaces up to 16 columns after the opcode name. Use a
       distinct loop variable to avoid shadowing or optimizer-related issues. */
    uint32_t pad = (op_length < 16) ? (16u - op_length) : 0u;
    for (uint32_t p = 0; p < pad; ++p) {
      PRINT(" ");
    }

    Opcode op = (Opcode) raw_op;
    i = insn.operand_at; // READ_BYTE/READ_SHORT below read the operands.
    switch (op) {
      case OP_PUSH_CONSTANT:
        {
          int index = READ_SHORT();
          ASSERT_INDEX((uint32_t) index, func->owner->context->constants.count);
          Var value = func->owner->context->constants.data[index];

          // Prints: %5d [val]\n
          _PRINT_INT(index, _INT_WIDTH);
          ByteBufferWrite(&bb, vm, ' ');
          // Append value repr
          String* repr = toRepr(vm, value);
          if (repr == NULL) {
            ByteBufferClear(&bb, vm);
            return NULL;
          }
          ByteBufferAddString(&bb, vm, (const uint8_t*) repr->data, repr->length);
          NEWLINE();
          break;
        }

      case OP_PUSH_NULL:
      case OP_PUSH_0:
      case OP_PUSH_TRUE:
      case OP_PUSH_FALSE:
      case OP_SWAP:
      case OP_DUP:
        NO_ARGS();
        break;

      case OP_PUSH_LIST:
        SHORT_ARG();
        break;

      case OP_PUSH_MAP:
      case OP_PUSH_THIS:
      case OP_LIST_APPEND:
      case OP_MAP_INSERT:
      case OP_MAP_APPEND:
        NO_ARGS();
        break;

      case OP_PUSH_LOCAL_0:
      case OP_PUSH_LOCAL_1:
      case OP_PUSH_LOCAL_2:
      case OP_PUSH_LOCAL_3:
      case OP_PUSH_LOCAL_4:
      case OP_PUSH_LOCAL_5:
      case OP_PUSH_LOCAL_6:
      case OP_PUSH_LOCAL_7:
      case OP_PUSH_LOCAL_8:
      case OP_PUSH_LOCAL_N:
        {
          int arg;
          if (op == OP_PUSH_LOCAL_N) {
            arg = READ_BYTE();
            PRINT_INT(arg);

          } else {
            arg = (int) (op - OP_PUSH_LOCAL_0);
            for (int j = 0; j < _INT_WIDTH; j++)
              PRINT(" ");
          }

          // Prints: (arg:%d)\n
          if (arg < func->arity) {
            PRINT(" (param:");
            _PRINT_INT(arg, 1);
            PRINT(")\n");
          } else {
            NEWLINE();
          }
        }
        break;

      case OP_STORE_LOCAL_0:
      case OP_STORE_LOCAL_1:
      case OP_STORE_LOCAL_2:
      case OP_STORE_LOCAL_3:
      case OP_STORE_LOCAL_4:
      case OP_STORE_LOCAL_5:
      case OP_STORE_LOCAL_6:
      case OP_STORE_LOCAL_7:
      case OP_STORE_LOCAL_8:
      case OP_STORE_LOCAL_N:
        {
          int arg;
          if (op == OP_STORE_LOCAL_N) {
            arg = READ_BYTE();
            PRINT_INT(arg);

          } else {
            arg = (int) (op - OP_STORE_LOCAL_0);
            for (int j = 0; j < _INT_WIDTH; j++)
              PRINT(" ");
          }

          if (arg < func->arity) {
            // Prints: (arg:%d)\n
            PRINT(" (param:");
            _PRINT_INT(arg, 1);
            PRINT(")\n");
          } else {
            NEWLINE();
          }
        }
        break;

      case OP_PUSH_GLOBAL:
      case OP_STORE_GLOBAL:
        {
          int index = READ_SHORT();
          ASSERT_INDEX(index, (int) func->owner->context->global_names.count);
          int name_index = func->owner->context->global_names.data[index];
          ASSERT_INDEX(name_index, (int) func->owner->context->constants.count);

          Var name = func->owner->context->constants.data[name_index];
          ASSERT(IS_OBJ_TYPE(name, OBJ_STRING), OOPS);

          // Prints: %5d '%s'\n
          PRINT_INT(index);
          PRINT(" '");
          PRINT(((String*) AS_OBJ(name))->data);
          PRINT("'\n");
          break;
        }

      case OP_PUSH_GLOBAL_NAME:
      case OP_STORE_GLOBAL_NAME:
        {
          int name_index = READ_SHORT();
          ASSERT_INDEX(name_index, (int) func->owner->context->constants.count);
          Var name = func->owner->context->constants.data[name_index];
          ASSERT(IS_OBJ_TYPE(name, OBJ_STRING), OOPS);

          // Prints: %5d '%s'\n
          PRINT_INT(name_index);
          PRINT(" '");
          PRINT(((String*) AS_OBJ(name))->data);
          PRINT("'\n");
          break;
        }

      case OP_PUSH_BUILTIN_FN:
        {
          int index = READ_BYTE();
          ASSERT_INDEX(index, vm->builtins_count);
          const char* name = vm->builtins_funcs[index]->fn->name;
          // Prints: %5d [Fn:%s]\n
          PRINT_INT(index);
          PRINT(" [Fn:");
          PRINT(name);
          PRINT("]\n");
          break;
        }

      case OP_PUSH_BUILTIN_TY:
        {
          int index = READ_BYTE();
          ASSERT_INDEX(index, vINSTANCE);
          const char* name = vm->builtin_classes[index]->name->data;
          // Prints: %5d [Fn:%s]\n
          PRINT_INT(index);
          PRINT(" [Class:");
          PRINT(name);
          PRINT("]\n");
          break;
        }

      case OP_PUSH_BUILTIN_EXC:
        {
          int index = READ_BYTE();
          ASSERT_INDEX(index, vBUILTIN_EXCEPTION_COUNT);
          const char* name = vm->builtin_exceptions[index]->name->data;
          PRINT_INT(index);
          PRINT(" [Exception:");
          PRINT(name);
          PRINT("]\n");
          break;
        }

      case OP_PUSH_UPVALUE:
      case OP_STORE_UPVALUE:
        {
          int index = READ_BYTE();
          PRINT_INT(index);
          NEWLINE();
          break;
        }

      case OP_PUSH_CLOSURE:
        {
          int index = READ_SHORT();
          ASSERT_INDEX((uint32_t) index, func->owner->context->constants.count);
          Var value = func->owner->context->constants.data[index];
          ASSERT(IS_OBJ_TYPE(value, OBJ_FUNC), OOPS);

          // Prints: %5d [val]\n
          PRINT_INT(index);
          PRINT(" ");
          PRINT(toRepr(vm, value)->data);
          NEWLINE();
          break;
        }

      case OP_CREATE_CLASS:
        {
          int index = READ_SHORT();
          ASSERT_INDEX((uint32_t) index, func->owner->context->constants.count);
          Var value = func->owner->context->constants.data[index];
          ASSERT(IS_OBJ_TYPE(value, OBJ_CLASS), OOPS);

          // Prints: %5d [val]\n
          PRINT_INT(index);
          PRINT(" ");
          PRINT(toRepr(vm, value)->data);
          NEWLINE();
          break;
        }

      case OP_BIND_METHOD:
      case OP_CLOSE_UPVALUE:
      case OP_POP:
        NO_ARGS();
        break;

      case OP_IMPORT:
      case OP_IMPORT_WILDCARD:
        {
          int index = READ_SHORT();
          String* name = moduleGetStringAt(func->owner, index);
          ASSERT(name != NULL, OOPS);
          // Prints: %5d '%s'\n
          PRINT_INT(index);
          PRINT(" '");
          PRINT(name->data);
          PRINT("'\n");
          break;
        }

      case OP_SUPER_CALL:
      case OP_METHOD_CALL:
        {
          int argc = READ_BYTE();
          int index = READ_SHORT();
          String* name = moduleGetStringAt(func->owner, index);
          ASSERT(name != NULL, OOPS);

          // Prints: %5d (argc) %d '%s'\n
          PRINT_INT(argc);
          PRINT(" (argc) ");

          _PRINT_INT(index, 0);
          PRINT(" '");
          PRINT(name->data);
          PRINT("'\n");
          break;
        }

      case OP_CALL:
        // Prints: %5d (argc)\n
        PRINT_INT(READ_BYTE());
        PRINT(" (argc)\n");
        break;

      case OP_TAIL_CALL:
        // Prints: %5d (argc)\n
        PRINT_INT(READ_BYTE());
        PRINT(" (argc)\n");
        break;

      case OP_ITER_TEST:
        NO_ARGS();
        break;

      case OP_ITER:
      case OP_JUMP:
      case OP_JUMP_IF:
      case OP_JUMP_IF_NOT:
      case OP_OR:
      case OP_AND:
        {
          int offset = READ_SHORT();
          // Prints: %5d (ip:%d)\n
          PRINT_INT(offset);
          PRINT(" (ip:");
          _PRINT_INT(i + offset, 0);
          PRINT(")\n");
          break;
        }

      case OP_LOOP:
        {
          int offset = READ_SHORT();
          // Prints: %5d (ip:%d)\n
          PRINT_INT(-offset);
          PRINT(" (ip:");
          _PRINT_INT(i - offset, 0);
          PRINT(")\n");
          break;
        }

      case OP_RETURN:
      case OP_RAISE:
      case OP_PUSH_EXCEPTION:
      case OP_END_FINALLY:
        NO_ARGS();
        break;

      case OP_PUSH_TRY:
        {
          // 1 byte catch count, 2 bytes per handler, finally and after.
          int catch_count = READ_BYTE();
          PRINT_INT(catch_count);
          PRINT(" (handlers:");
          for (int c = 0; c < catch_count; c++) {
            int offset = READ_SHORT();
            PRINT(" ");
            _PRINT_INT(i + offset, 0);
          }
          int finally_offset = READ_SHORT();
          int after_offset = READ_SHORT();
          PRINT(") finally:");
          _PRINT_INT(finally_offset == 0xffff ? -1 : (int) (i + finally_offset), 0);
          PRINT(" after:");
          _PRINT_INT((int) (i + after_offset), 0);
          NEWLINE();
          break;
        }

      case OP_TRY_END:
      case OP_BREAK:
        {
          int offset = READ_SHORT();
          PRINT_INT(offset);
          PRINT(" (ip:");
          _PRINT_INT(i + offset, 0);
          PRINT(")\n");
          break;
        }

      case OP_CONTINUE:
        {
          int offset = READ_SHORT();
          PRINT_INT(-offset);
          PRINT(" (ip:");
          _PRINT_INT(i - offset, 0);
          PRINT(")\n");
          break;
        }

      case OP_GET_ATTRIB:
      case OP_GET_ATTRIB_KEEP:
      case OP_SET_ATTRIB:
        {
          int index = READ_SHORT();
          String* name = moduleGetStringAt(func->owner, index);
          ASSERT(name != NULL, OOPS);

          // Prints: %5d '%s'\n
          PRINT_INT(index);
          PRINT(" '");
          PRINT(name->data);
          PRINT("'\n");
        }
        break;

      case OP_GET_SUBSCRIPT:
      case OP_GET_SUBSCRIPT_KEEP:
      case OP_SET_SUBSCRIPT:
        NO_ARGS();
        break;

      case OP_POSITIVE:
      case OP_NEGATIVE:
      case OP_NOT:
      case OP_BIT_NOT:

      case OP_ADD:
      case OP_SUBTRACT:
      case OP_MULTIPLY:
      case OP_DIVIDE:
      case OP_EXPONENT:
      case OP_MOD:
      case OP_BIT_AND:
      case OP_BIT_OR:
      case OP_BIT_XOR:
      case OP_BIT_LSHIFT:
      case OP_BIT_RSHIFT:
        {
          uint8_t inplace = READ_BYTE();
          if (inplace == 1) {
            PRINT("(inplace)\n");
          } else {
            PRINT("\n");
            ASSERT(inplace == 0, "inplace should be either 0 or 1");
          }
          break;
        }

      case OP_EQEQ:
      case OP_NOTEQ:
      case OP_LT:
      case OP_LTEQ:
      case OP_GT:
      case OP_GTEQ:
      case OP_RANGE:
      case OP_IN:
      case OP_IS:
      case OP_REPL_PRINT:
      case OP_END:
        NO_ARGS();
        break;

      default:
        UNREACHABLE();
        break;
    }

    // Skip the whole instruction, including variable length operand tables.
    i = insn.offset + insn.size;
  }

  // Convert buffer to String and return
  String* out = newStringLength(vm, (char*) bb.data, bb.count);
  ByteBufferClear(&bb, vm);
  return out;

// Undefin everything defined for this function.
#undef PRINT
#undef NEWLINE
#undef _INT_WIDTH
#undef _INDENTATION
#undef READ_BYTE
#undef READ_SHORT
#undef BYTE_ARG
#undef SHORT_ARG
}

void dumpGlobalValues(VM* vm) {
  Fiber* fiber = vm->fiber;
  int frame_ind = fiber->frame_count - 1;
  ASSERT(frame_ind >= 0, OOPS);
  CallFrame* frame = &fiber->frames[frame_ind];
  Module* module = frame->closure->fn->owner;

  for (uint32_t i = 0; i < module->context->global_names.count; i++) {
    String* name = moduleGetStringAt(module, module->context->global_names.data[i]);
    ASSERT(name != NULL, OOPS);
    Var value = module->context->globals.data[i];
    printf("%10s = ", name->data);
    dumpValue(vm, value);
    printf("\n");
  }
}

void dumpStackFrame(VM* vm) {
  Fiber* fiber = vm->fiber;
  int frame_ind = fiber->frame_count - 1;
  ASSERT(frame_ind >= 0, OOPS);
  CallFrame* frame = &fiber->frames[frame_ind];
  Var* sp = fiber->sp - 1;

  printf("Frame[%d]\n", frame_ind);
  for (; sp >= frame->rbp; sp--) {
    printf("       ");

    // Dump value. TODO: refactor.
    dumpValue(vm, *sp);
    printf("\n");
  }
}