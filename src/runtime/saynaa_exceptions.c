/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_exceptions.h"

#include "../shared/saynaa_buffers.h"
#include "../shared/saynaa_value.h"

#include <stdarg.h>
#include <string.h>

bool exceptionIsExceptionClass(Class* cls) {
  return cls != NULL && cls->is_exception;
}

bool exceptionClassMatches(Class* raised, Class* handler) {
  ASSERT(raised != NULL && handler != NULL, OOPS);

  for (Class* cls = raised; cls != NULL; cls = cls->super_class) {
    if (cls == handler)
      return true;
  }
  return false;
}

int vmBuiltinExceptionIndexByName(const VM* vm, const char* name, uint32_t length) {
  // "IOError" is deliberately kept as an alias of "OSError" and does not get
  // its own class object, so it needs an explicit name check.
  if (length == 7 && strncmp(name, "IOError", 7) == 0)
    return vOSError;

  for (int i = 0; i < vBUILTIN_EXCEPTION_COUNT; i++) {
    Class* cls = vm->builtin_exceptions[i];
    if (cls != NULL && IS_CSTR_EQ(cls->name, name, length))
      return i;
  }
  return -1;
}

/*****************************************************************************/
/* EXCEPTION OBJECT HELPERS                                                   */
/*****************************************************************************/

// Read a field directly from an exception instance without invoking getters
// (which could raise a new exception while we are constructing one).
static Var vmExceptionGetField(Instance* inst, String* name) {
  for (uint8_t i = 0; i < inst->inline_attrib_count; i++) {
    if (inst->inline_attrib_names[i] == name)
      return inst->inline_attrib_values[i];
  }
  if (inst->attribs != NULL) {
    Var value = mapGet(inst->attribs, VAR_OBJ(name));
    if (!IS_UNDEF(value))
      return value;
  }
  return VAR_UNDEFINED;
}

static void vmExceptionSetField(VM* vm, Var exc, const char* field, Var value) {
  String* name = newInternedString(vm, field);
  vmPushTempRef(vm, &name->_super); // name.
  varSetAttrib(vm, exc, name, value, true);
  vmPopTempRef(vm); // name.
}

// Capture a traceback from the frames that are active at the raise point.
// Lines come from the function's opline table; nothing is invented when the
// information is unavailable.
static String* vmCaptureTraceback(VM* vm) {
  Fiber* fiber = vm->fiber;
  if (fiber == NULL || fiber->frame_count == 0)
    return NULL;

  ByteBuffer bb;
  ByteBufferInit(&bb);
  ByteBufferAddString(&bb, vm, "Traceback (most recent call last):\n", 35);

  for (int i = fiber->frame_count - 1; i >= 0; i--) {
    CallFrame* frame = &fiber->frames[i];
    Function* fn = frame->closure->fn;
    int line = 0;

    if (fn != NULL && !fn->is_native && fn->fn != NULL
        && fn->fn->opcodes.data != NULL && fn->fn->oplines.data != NULL) {
      int index = (int) (frame->ip - fn->fn->opcodes.data) - 1;
      if (index < 0)
        index = 0;
      if ((uint32_t) index < fn->fn->oplines.count)
        line = fn->fn->oplines.data[index];
    }

    const char* path = (fn != NULL && fn->owner != NULL && fn->owner->path != NULL)
                           ? fn->owner->path->data
                           : "<?>";
    const char* name = (fn != NULL && fn->name != NULL) ? fn->name : "<?>";
    ByteBufferAddStringFmt(&bb, vm, "  File \"%s\", line %d, in %s\n", path, line, name);
  }

  String* result = newStringLength(vm, (char*) bb.data, bb.count);
  ByteBufferClear(&bb, vm);
  return result;
}

// The implicit context is the exception being handled by an active catch
// handler, or the exception a finally block is currently unwinding (Python's
// __context__). Both kinds of try frame remember it in pending_value.
static Var vmCurrentExceptionContext(VM* vm, Var exc) {
  Fiber* fiber = vm->fiber;
  if (fiber == NULL)
    return VAR_NULL;

  for (TryFrame* tf = fiber->try_stack; tf != NULL; tf = tf->outer) {
    bool handling = (tf->phase == TRY_PHASE_HANDLER)
                    || (tf->phase == TRY_PHASE_FINALLY
                        && tf->pending == PENDING_EXCEPTION);
    if (handling && IS_OBJ_TYPE(tf->pending_value, OBJ_INST)
        && ((Instance*) AS_OBJ(tf->pending_value))->cls->is_exception
        && tf->pending_value != exc) {
      return tf->pending_value;
    }
  }
  return VAR_NULL;
}

// Final step shared by every raising path: attach chaining/traceback metadata
// and publish the exception as the fiber's pending exception. [message] must
// remain reachable for the duration of this call.
static void vmPublishException(VM* vm, Var exc, String* message) {
  ASSERT(vm->fiber != NULL, OOPS);
  ASSERT(message != NULL, OOPS);
  ASSERT(!VM_HAS_ERROR(vm), OOPS);
  ASSERT(IS_OBJ_TYPE(exc, OBJ_INST), OOPS);

  Instance* inst = (Instance*) AS_OBJ(exc);
  ASSERT(inst->cls->is_exception, OOPS);

  vmPushTempRef(vm, &inst->_super); // exc.
  vmPushTempRef(vm, &message->_super); // message.

  // Implicit chaining. Do not overwrite a context that is already present and
  // never make an exception its own context. An explicit __cause__ written by
  // native code via vmSetExceptionCause() is always left untouched.
  Var ctx = vmCurrentExceptionContext(vm, exc);
  if (!IS_NULL(ctx) && ctx != exc) {
    String* field = newInternedString(vm, "__context__");
    vmPushTempRef(vm, &field->_super); // field.
    if (IS_UNDEF(vmExceptionGetField(inst, field)))
      varSetAttrib(vm, exc, field, ctx, true);
    vmPopTempRef(vm); // field.
  }

  String* field = newInternedString(vm, "__traceback__");
  vmPushTempRef(vm, &field->_super); // field.
  if (IS_UNDEF(vmExceptionGetField(inst, field))) {
    String* tb = vmCaptureTraceback(vm);
    if (tb != NULL) {
      vmPushTempRef(vm, &tb->_super); // tb.
      varSetAttrib(vm, exc, field, VAR_OBJ(tb), true);
      vmPopTempRef(vm); // tb.
    }
  }
  vmPopTempRef(vm); // field.

  // Both fields are GC roots on the fiber (see blackenObject(): OBJ_FIBER),
  // so the instance and its message stay alive while they are pending.
  // Publishing a real exception always clears any fatal marker: a fatal state
  // is a one-way trip and must never be overwritten by a recoverable error.
  ASSERT(!vm->fiber->fatal_error, OOPS);
  vm->fiber->exception = exc;
  vm->fiber->error = message;

  // Keep the VM-level status snapshot in sync so hosts can still distinguish
  // an uncaught recoverable exception after the top-level fiber is unwound.
  vm->last_status = EXECUTION_EXCEPTION;
  vm->last_error = message;

  vmPopTempRef(vm); // message.
  vmPopTempRef(vm); // exc.
}

void vmRaiseException(VM* vm, Var exc) {
  ASSERT(vm->fiber != NULL, OOPS);
  ASSERT(IS_OBJ_TYPE(exc, OBJ_INST), OOPS);
  ASSERT(((Instance*) AS_OBJ(exc))->cls->is_exception, OOPS);
  ASSERT(!VM_HAS_ERROR(vm), OOPS);

  Object* exc_obj = AS_OBJ(exc);
  vmPushTempRef(vm, exc_obj); // exc.

  String* message = varToString(vm, exc, false);
  if (VM_HAS_ERROR(vm)) {
    // A custom _str() failed; the error it raised takes precedence.
    vmPopTempRef(vm); // exc.
    return;
  }
  if (message == NULL)
    message = ((Instance*) AS_OBJ(exc))->cls->name;

  vmPushTempRef(vm, &message->_super); // message.
  vmPublishException(vm, exc, message);
  vmPopTempRef(vm); // message.
  vmPopTempRef(vm); // exc.
}

void vmRaiseExceptionClass(VM* vm, Class* cls, String* message) {
  ASSERT(cls != NULL && cls->is_exception, OOPS);
  ASSERT(message != NULL, OOPS);
  ASSERT(vm->fiber != NULL, OOPS);
  ASSERT(!VM_HAS_ERROR(vm), OOPS);

  vmPushTempRef(vm, &message->_super); // message.
  vmPushTempRef(vm, &cls->_super); // cls.

  Instance* inst = newInstance(vm, cls);
  vmPushTempRef(vm, &inst->_super); // inst.

  String* attr_name = newInternedString(vm, "message");
  vmPushTempRef(vm, &attr_name->_super); // attr_name.
  varSetAttrib(vm, VAR_OBJ(inst), attr_name, VAR_OBJ(message), true);
  vmPopTempRef(vm); // attr_name.

  vmPublishException(vm, VAR_OBJ(inst), message);

  vmPopTempRef(vm); // inst.
  vmPopTempRef(vm); // cls.
  vmPopTempRef(vm); // message.
}

void vmRaiseBuiltinErrorString(VM* vm, BuiltinException index, String* message) {
  ASSERT(index >= 0 && index < vBUILTIN_EXCEPTION_COUNT, OOPS);
  ASSERT(message != NULL, OOPS);
  ASSERT(vm->fiber != NULL, OOPS);
  ASSERT(!VM_HAS_ERROR(vm), OOPS);

  vmPushTempRef(vm, &message->_super); // message.

  // Built in failures always use the class registered for that error. Script
  // code may shadow built in names for its own expressions, but runtime error
  // production must not depend on ambient globals: class identity, not a
  // string lookup, decides which exception an operation raises.
  Class* cls = vm->builtin_exceptions[index];
  ASSERT(cls != NULL, OOPS);
  vmPushTempRef(vm, &cls->_super); // cls.

  Instance* inst = newInstance(vm, cls);
  vmPushTempRef(vm, &inst->_super); // inst.

  String* attr_name = newInternedString(vm, "message");
  vmPushTempRef(vm, &attr_name->_super); // attr_name.
  varSetAttrib(vm, VAR_OBJ(inst), attr_name, VAR_OBJ(message), true);
  vmPopTempRef(vm); // attr_name.

  vmPublishException(vm, VAR_OBJ(inst), message);

  vmPopTempRef(vm); // inst.
  vmPopTempRef(vm); // cls.
  vmPopTempRef(vm); // message.
}

void vmRaiseBuiltinError(VM* vm, BuiltinException index, const char* message) {
  vmRaiseBuiltinErrorString(vm, index, newString(vm, message));
}

void vmRaiseBuiltinErrorFmt(VM* vm, BuiltinException index, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  String* message = newStringVaArgs(vm, fmt, args);
  va_end(args);
  vmRaiseBuiltinErrorString(vm, index, message);
}

// Default class used by the VM_SET_ERROR macro. Call sites that know the more
// precise error class call vmRaise*() directly instead.
void vmRaiseDefaultError(VM* vm, String* message) {
  vmRaiseBuiltinErrorString(vm, vRuntimeError, message);
}

void vmSetExceptionCause(VM* vm, Var exc, Var cause) {
  ASSERT(IS_OBJ_TYPE(exc, OBJ_INST), OOPS);
  if (exc == cause)
    return;
  vmPushTempRef(vm, AS_OBJ(exc)); // exc.
  if (IS_OBJ(cause))
    vmPushTempRef(vm, AS_OBJ(cause)); // cause.
  vmExceptionSetField(vm, exc, "__cause__", cause);
  if (IS_OBJ(cause))
    vmPopTempRef(vm); // cause.
  vmPopTempRef(vm); // exc.
}

Var vmGetExceptionCause(VM* vm, Var exc) {
  if (!IS_OBJ_TYPE(exc, OBJ_INST))
    return VAR_NULL;
  String* name = newInternedString(vm, "__cause__");
  vmPushTempRef(vm, &name->_super); // name.
  Var cause = vmExceptionGetField((Instance*) AS_OBJ(exc), name);
  vmPopTempRef(vm); // name.
  return IS_UNDEF(cause) ? VAR_NULL : cause;
}

Var vmGetExceptionContext(VM* vm, Var exc) {
  if (!IS_OBJ_TYPE(exc, OBJ_INST))
    return VAR_NULL;
  String* name = newInternedString(vm, "__context__");
  vmPushTempRef(vm, &name->_super); // name.
  Var context = vmExceptionGetField((Instance*) AS_OBJ(exc), name);
  vmPopTempRef(vm); // name.
  return IS_UNDEF(context) ? VAR_NULL : context;
}

void vmMarkTryFrames(VM* vm, Fiber* fiber) {
  for (TryFrame* tf = fiber->try_stack; tf != NULL; tf = tf->outer) {
    for (int i = 0; i < tf->catch_count; i++) {
      markValue(vm, tf->catch_classes[i]);
    }
    markValue(vm, tf->pending_value);
    if (tf->pending_error != NULL)
      markObject(vm, &tf->pending_error->_super);
  }
}

void vmRemapTryFrames(Fiber* fiber, Var* old_stack) {
  Var* new_stack = fiber->stack;
  for (TryFrame* tf = fiber->try_stack; tf != NULL; tf = tf->outer) {
    if (tf->sp != NULL)
      tf->sp = new_stack + (tf->sp - old_stack);
    if (tf->rbp != NULL)
      tf->rbp = new_stack + (tf->rbp - old_stack);
    if (tf->pending_sp != NULL)
      tf->pending_sp = new_stack + (tf->pending_sp - old_stack);
  }
}

void vmFreeTryFrames(VM* vm, Fiber* fiber) {
  TryFrame* tf = fiber->try_stack;
  while (tf != NULL) {
    TryFrame* outer = tf->outer;
    if (tf->catch_classes != NULL) {
      vmRealloc(vm, tf->catch_classes, (size_t) tf->catch_count * sizeof(Var), 0);
    }
    if (tf->handler_ips != NULL) {
      vmRealloc(vm, tf->handler_ips, (size_t) tf->catch_count * sizeof(const uint8_t*), 0);
    }
    vmRealloc(vm, tf, sizeof(TryFrame), 0);
    tf = outer;
  }
  fiber->try_stack = NULL;
}
