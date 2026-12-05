/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

// Opcodes X macro (http://en.wikipedia.org/wiki/X_Macro) should be included
// in the source where it'll be used. Required to define the following macros:
//
// #define OPCODE(name, params, stack)
// #include "saynaa_opcodes.h"
//
// The first parameter is the opcode name, the second specifies the size of the
// parameters in bytes, and the third indicates how many stack slots will be
// affected after executing the instruction.

// Load the constant at index [arg] from the script's literals.
// params: 2 byte (uint16_t) index value.
OPCODE(PUSH_CONSTANT, 2, 1)

// Push null on the stack.
OPCODE(PUSH_NULL, 0, 1)

// Push number 0 on the stack.
OPCODE(PUSH_0, 0, 1)

// Push true on the stack.
OPCODE(PUSH_TRUE, 0, 1)

// Push false on the stack.
OPCODE(PUSH_FALSE, 0, 1)

// Swap the top 2 stack values.
OPCODE(SWAP, 0, 0)

// Duplicate the stack top value.
OPCODE(DUP, 0, 1)

// Push a new list to construct from literal.
// param: 2 bytes list size (default is 0).
OPCODE(PUSH_LIST, 2, 1)

// Push a new map to construct from literal.
OPCODE(PUSH_MAP, 0, 1)

// Push the this of the current method on the stack.
OPCODE(PUSH_THIS, 0, 1)

// Pop the value on the stack the next stack top would be a list. Append the
// value to the list. Used in literal array construction.
OPCODE(LIST_APPEND, 0, -1)

// Pop the top 2 values from the stack, the next stack top would be the map.
// Insert the key value pairs to the map. Used in literal map construction.
OPCODE(MAP_INSERT, 0, -2)

// Pop the top value from the stack, the next stack top would be the map.
// Insert the value with an auto-incremented integer key.
OPCODE(MAP_APPEND, 0, -1)

// Push stack local on top of the stack. Locals at 0 to 8 marked explicitly
// since it's performance critical.
// params: PUSH_LOCAL_N -> 1 byte count value.
OPCODE(PUSH_LOCAL_0, 0, 1)
OPCODE(PUSH_LOCAL_1, 0, 1)
OPCODE(PUSH_LOCAL_2, 0, 1)
OPCODE(PUSH_LOCAL_3, 0, 1)
OPCODE(PUSH_LOCAL_4, 0, 1)
OPCODE(PUSH_LOCAL_5, 0, 1)
OPCODE(PUSH_LOCAL_6, 0, 1)
OPCODE(PUSH_LOCAL_7, 0, 1)
OPCODE(PUSH_LOCAL_8, 0, 1)
OPCODE(PUSH_LOCAL_N, 2, 1)

// Store the stack top value to another stack local index and don't pop since
// it's the result of the assignment.
// params: STORE_LOCAL_N -> 1 byte count value.
OPCODE(STORE_LOCAL_0, 0, 0)
OPCODE(STORE_LOCAL_1, 0, 0)
OPCODE(STORE_LOCAL_2, 0, 0)
OPCODE(STORE_LOCAL_3, 0, 0)
OPCODE(STORE_LOCAL_4, 0, 0)
OPCODE(STORE_LOCAL_5, 0, 0)
OPCODE(STORE_LOCAL_6, 0, 0)
OPCODE(STORE_LOCAL_7, 0, 0)
OPCODE(STORE_LOCAL_8, 0, 0)
OPCODE(STORE_LOCAL_N, 2, 0)

// Push the script global value on the stack.
// params: 2 byte index.
OPCODE(PUSH_GLOBAL, 2, 1)

// Store the stack top value to a global value and don't pop since it's the
// result of the assignment.
// params: 2 byte index.
OPCODE(STORE_GLOBAL, 2, 0)

// Push a global value by name (string constant index).
// params: 2 byte name index.
OPCODE(PUSH_GLOBAL_NAME, 2, 1)

// Store the stack top value to a global by name and don't pop since it's the
// result of the assignment.
// params: 2 byte name index.
OPCODE(STORE_GLOBAL_NAME, 2, 0)

// Push a built in function.
// params: 1 bytes index.
OPCODE(PUSH_BUILTIN_FN, 1, 1)

// Push a built in class.
// params: 1 bytes index.
OPCODE(PUSH_BUILTIN_TY, 1, 1)

// Push a built in exception class (see BuiltinException).
// params: 1 bytes index.
OPCODE(PUSH_BUILTIN_EXC, 1, 1)

// Push an upvalue of the current closure at the index which is the first one
// byte argument.
// params: 2 byte index.
OPCODE(PUSH_UPVALUE, 2, 1)

// Store the stack top value to the upvalues of the current function's upvalues
// array and don't pop it, since it's the result of the assignment.
// params: 2 byte index.
OPCODE(STORE_UPVALUE, 2, 0)

// Push a closure for the function at the constant pool with index of the
// first 2 bytes arguments.
// params: 2 byte index.
OPCODE(PUSH_CLOSURE, 2, 1)

// Pop the stack top, which expected to be the super class of the next class
// to be created and push that class from the constant pool with the index of
// the two bytes argument.
// params: 2 byte index.
OPCODE(CREATE_CLASS, 2, 0)

// At the stack top, a closure and a class should be there. Add the method to
// the class and pop it.
OPCODE(BIND_METHOD, 0, -1)

// Close the upvalue for the local at the stack top and pop it.
OPCODE(CLOSE_UPVALUE, 0, -1)

// Pop the stack top.
OPCODE(POP, 0, -1)

// Push the pre-compiled module at the index (from opcode) on the stack, and
// initialize the module (ie. run the main function) if it's not initialized
// already.
// params: 2 byte name index.
OPCODE(IMPORT, 2, 1)

// Import all modules in the directory given by the path at the index (from
// opcode). params: 2 byte name index.
OPCODE(IMPORT_WILDCARD, 2, 0)

// Call a super class's method on the variable at (stack_top - argc).
// See opcode CALL for detail.
// params: 2 bytes method name index in the constant pool.
//         1 byte argc.
OPCODE(SUPER_CALL, 3, -0) //< Stack size will be calculated at compile time.

// Call a method on the variable at (stack_top - argc). See opcode CALL for
// detail.
// params: 2 bytes method name index in the constant pool.
//         1 byte argc.
OPCODE(METHOD_CALL, 3, -0) //< Stack size will be calculated at compile time.

// Calls a function using stack's top N values as the arguments and once it
// done the stack top should be stored otherwise it'll be disregarded. The
// function should set the 0 th argment to return value.
// params: 1 byte argc.
OPCODE(CALL, 1, -0) //< Stack size will calculated at compile time.

// Moves the [n] arguments and the function at the stack top to the current
// frame's base for the tail call (the caller's frame it taken by the callee)
// to perform the call, instead of creating a new call frame. This will
// optimize memory from O(n) to O(1) and prevent stackoverflow, and for larger
// recursive function it'll be much faster since, we're not allocating new
// stack slots and call frames.
// The return value will be placed at the same slot where it's caller will
// place once the function is called (rbp). So we're jumping from a deep nested
// calls to the initial caller directly once the function is done.
// params: 1 byte argc.
OPCODE(TAIL_CALL, 1, -0) //< Stack size will calculated at compile time.

// Starts the iteration and test the sequence if it's iterable, before the
// iteration instead of checking it everytime.
OPCODE(ITER_TEST, 0, 0)

// The stack top will be iteration value, next one is iterator (integer) and
// next would be the container. It'll update those values but not push or pop
// any values. We need to ensure that stack state at the point.
// param: 2 bytes jump offset if the iteration should stop.
// (The iterator type is read from the stack, not from an operand byte.)
OPCODE(ITER, 2, 0)

// Jumps forward by [offset]. ie. ip += offset.
// param: 2 bytes jump address offset.
OPCODE(JUMP, 2, 0)

// Jumps backward by [offset]. ie. ip -= offset.
// param: 2 bytes jump address offset.
OPCODE(LOOP, 2, 0)

// Pop the stack top value and if it's true jump [offset] forward.
// param: 2 bytes jump address offset.
OPCODE(JUMP_IF, 2, -1)

// Pop the stack top value and if it's false jump [offset] forward.
// param: 2 bytes jump address offset.
OPCODE(JUMP_IF_NOT, 2, -1)

// If the stack top is true jump [offset] forward, otherwise pop and continue.
// Here the stack change is -1 because after we compile an 'or' expression we
// have pushed 2 values at the stack but one of them will either popped or
// jumped over resulting only one value at the stack top.
// param: 2 bytes jump address offset.
OPCODE(OR, 2, -1)

// If the stack top is false jump [offset] forward, otherwise pop and continue.
// Here the stack change is -1 because after we compile an 'and' expression we
// have pushed 2 values at the stack but one of them will either popped or
// jumped over resulting only one value at the stack top.
// param: 2 bytes jump address offset.
OPCODE(AND, 2, -1)

// Pop the stack top value and store it to the current stack frame's 0 index.
// Then it'll pop the current stack frame.
OPCODE(RETURN, 0, -1)

// Raise the exception instance at the stack top. The instance is popped and
// handed to the VM's exception unwinder.
OPCODE(RAISE, 0, -1)

// Begin a try statement. The operands describe the catch handlers and the
// finally/end addresses. See TryFrame in saynaa_value.h.
// params: 1 byte catch count, then for each handler:
//          2 bytes handler offset,
//         then 2 bytes finally offset, 2 bytes after offset.
OPCODE(PUSH_TRY, 0, 0)

// Push the pending exception instance of the active handler onto the stack.
OPCODE(PUSH_EXCEPTION, 0, 1)

// Finish a try body or a catch handler. If a finally block exists execution
// continues there, otherwise it jumps past the whole try construct.
// params: 2 bytes jump offset.
OPCODE(TRY_END, 2, 0)

// Finish a finally block, restoring any pending exception/return/break/
// continue completion before execution continues.
OPCODE(END_FINALLY, 0, 0)

// Break/continue jumps. They are kept distinct from JUMP/LOOP so that the
// exception unwinder can respect pending control flow.
// params: 2 bytes jump offset.
OPCODE(BREAK, 2, 0)
OPCODE(CONTINUE, 2, 0)

// Pop var get attribute push the value.
// param: 2 byte attrib name index.
OPCODE(GET_ATTRIB, 2, 0)

// It'll keep the instance on the stack and push the attribute on the stack.
// param: 2 byte attrib name index.
OPCODE(GET_ATTRIB_KEEP, 2, 1)

// Pop var and value update the attribute push result.
// param: 2 byte attrib name index.
OPCODE(SET_ATTRIB, 2, -1)

// Pop var, key, get value and push the result.
OPCODE(GET_SUBSCRIPT, 0, -1)

// Get subscript to perform assignment operation before store it, so it won't
// pop the var and the key. (ex: map[key] += value).
OPCODE(GET_SUBSCRIPT_KEEP, 0, 1)

// Pop var, key, value set and push value back.
OPCODE(SET_SUBSCRIPT, 0, -2)

// Pop unary operand and push value.
OPCODE(POSITIVE, 0, 0) //< Negative number value.
OPCODE(NEGATIVE, 0, 0) //< Negative number value.
OPCODE(NOT, 0, 0)      //< boolean not.
OPCODE(BIT_NOT, 0, 0)  //< bitwise not.

// Pop binary operands and push value.
// for parameter 1 byte is boolean inplace?.
OPCODE(ADD, 1, -1)
OPCODE(SUBTRACT, 1, -1)
OPCODE(MULTIPLY, 1, -1)
OPCODE(DIVIDE, 1, -1)
OPCODE(EXPONENT, 1, -1)
OPCODE(MOD, 1, -1)

OPCODE(BIT_AND, 1, -1)
OPCODE(BIT_OR, 1, -1)
OPCODE(BIT_XOR, 1, -1)
OPCODE(BIT_LSHIFT, 1, -1)
OPCODE(BIT_RSHIFT, 1, -1)

OPCODE(EQEQ, 0, -1)
OPCODE(NOTEQ, 0, -1)
OPCODE(LT, 0, -1)
OPCODE(LTEQ, 0, -1)
OPCODE(GT, 0, -1)
OPCODE(GTEQ, 0, -1)

OPCODE(RANGE, 0, -1) //< Pop 2 integer make range push.
OPCODE(IN, 0, -1)
OPCODE(IS, 0, -1)

// Print the repr string of the value at the stack top, used in REPL mode.
// This will not pop the value.
OPCODE(REPL_PRINT, 0, 0)

// A sudo instruction which will never be called. A function's last opcode
// used for debugging.
OPCODE(END, 0, 0)