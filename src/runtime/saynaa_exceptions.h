/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#pragma once

#include "saynaa_vm.h"

#ifdef __cplusplus
extern "C" {
#endif

// Return true when [cls] is BaseException or a descendant of it. Both built in
// and script defined exception classes participate in the same hierarchy.
bool exceptionIsExceptionClass(Class* cls);

// Class based matching: [raised] is caught by [handler] when [handler] is a
// super class of (or identical to) the raised instance's class.
bool exceptionClassMatches(Class* raised, Class* handler);

// Resolve a built in exception class by its script-visible name. Handles the
// "IOError" compatibility alias which maps to the OSError class object.
// Returns -1 when the name is not a built in exception.
int vmBuiltinExceptionIndexByName(const VM* vm, const char* name, uint32_t length);

/*****************************************************************************/
/* THE COMMON EXCEPTION API                                                   */
/*****************************************************************************/

// Every recoverable language level error ends up in one of the two functions
// below. They construct/keep a real exception instance, root it on the fiber
// (fiber->exception and fiber->error are both GC roots), and set the pending
// exception state. The VM's normal CHECK_ERROR()/HANDLE_OR_ABORT_ERROR() macros
// then perform handler search, unwinding, finally execution and reporting.

// Raise an existing exception instance, preserving its identity, class,
// message and attributes. Used by `raise err`, `error(err)` and by the
// OP_RAISE opcode.
void vmRaiseException(VM* vm, Var exc);

// Construct an instance of the given (built in or script defined) exception
// class with [message] as its "message" attribute and raise it. [message]
// must stay reachable (normally through vmPushTempRef()) for the call.
void vmRaiseExceptionClass(VM* vm, Class* cls, String* message);

// Convenience wrappers selecting a built in exception class by index.
void vmRaiseBuiltinErrorString(VM* vm, BuiltinException index, String* message);
void vmRaiseBuiltinError(VM* vm, BuiltinException index, const char* message);

// printf-style variant for call sites that already build messages with %-format.
void vmRaiseBuiltinErrorFmt(VM* vm, BuiltinException index, const char* fmt, ...);

// Thin, typed entry points. They all delegate to the same construction,
// rooting and dispatch path above -- no exception logic lives in callers.
#define vmRaiseRuntimeError(vm, msg) vmRaiseBuiltinError((vm), vRuntimeError, (msg))
#define vmRaiseRuntimeErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vRuntimeError, (msg))
#define vmRaiseTypeError(vm, msg) vmRaiseBuiltinError((vm), vTypeError, (msg))
#define vmRaiseTypeErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vTypeError, (msg))
#define vmRaiseValueError(vm, msg) vmRaiseBuiltinError((vm), vValueError, (msg))
#define vmRaiseValueErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vValueError, (msg))
#define vmRaiseIndexError(vm, msg) vmRaiseBuiltinError((vm), vIndexError, (msg))
#define vmRaiseIndexErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vIndexError, (msg))
#define vmRaiseKeyError(vm, msg) vmRaiseBuiltinError((vm), vKeyError, (msg))
#define vmRaiseKeyErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vKeyError, (msg))
#define vmRaiseNameError(vm, msg) vmRaiseBuiltinError((vm), vNameError, (msg))
#define vmRaiseNameErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vNameError, (msg))
#define vmRaiseAttributeError(vm, msg) vmRaiseBuiltinError((vm), vAttributeError, (msg))
#define vmRaiseAttributeErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vAttributeError, (msg))
#define vmRaiseAssertionError(vm, msg) vmRaiseBuiltinError((vm), vAssertionError, (msg))
#define vmRaiseAssertionErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vAssertionError, (msg))
#define vmRaiseZeroDivisionError(vm, msg) \
  vmRaiseBuiltinError((vm), vZeroDivisionError, (msg))
#define vmRaiseZeroDivisionErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vZeroDivisionError, (msg))
#define vmRaiseOverflowError(vm, msg) vmRaiseBuiltinError((vm), vOverflowError, (msg))
#define vmRaiseOverflowErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vOverflowError, (msg))
#define vmRaiseImportError(vm, msg) vmRaiseBuiltinError((vm), vImportError, (msg))
#define vmRaiseImportErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vImportError, (msg))
#define vmRaiseModuleNotFoundError(vm, msg) \
  vmRaiseBuiltinError((vm), vModuleNotFoundError, (msg))
#define vmRaiseModuleNotFoundErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vModuleNotFoundError, (msg))
#define vmRaiseOSError(vm, msg) vmRaiseBuiltinError((vm), vOSError, (msg))
#define vmRaiseOSErrorString(vm, msg) vmRaiseBuiltinErrorString((vm), vOSError, (msg))
#define vmRaiseRecursionError(vm, msg) vmRaiseBuiltinError((vm), vRecursionError, (msg))
#define vmRaiseRecursionErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vRecursionError, (msg))
#define vmRaiseNotImplementedError(vm, msg) \
  vmRaiseBuiltinError((vm), vNotImplementedError, (msg))
#define vmRaiseNotImplementedErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vNotImplementedError, (msg))
#define vmRaiseMemoryError(vm, msg) vmRaiseBuiltinError((vm), vMemoryError, (msg))
#define vmRaiseMemoryErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vMemoryError, (msg))
#define vmRaiseStopIteration(vm, msg) vmRaiseBuiltinError((vm), vStopIteration, (msg))
#define vmRaiseStopIterationString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vStopIteration, (msg))
#define vmRaiseSyntaxError(vm, msg) vmRaiseBuiltinError((vm), vSyntaxError, (msg))
#define vmRaiseSyntaxErrorString(vm, msg) \
  vmRaiseBuiltinErrorString((vm), vSyntaxError, (msg))

// Chaining helpers. Both store real object references as attributes of the
// exception instance, so they are marked by the normal instance GC traversal.
void vmSetExceptionCause(VM* vm, Var exc, Var cause);
Var vmGetExceptionCause(VM* vm, Var exc);
Var vmGetExceptionContext(VM* vm, Var exc);

// Try frame lifetime helpers used by the GC/fiber allocator.
void vmMarkTryFrames(VM* vm, Fiber* fiber);
void vmFreeTryFrames(VM* vm, Fiber* fiber);

// When a fiber's value stack is reallocated, every stack pointer recorded in a
// try frame must be remapped to the new block. Otherwise unwinding to a try
// opened before the move would restore a dangling stack pointer.
void vmRemapTryFrames(Fiber* fiber, Var* old_stack);

#ifdef __cplusplus
} // extern "C"
#endif
