/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#pragma once

#include "../compiler/saynaa_compiler.h"
#include "saynaa_core.h"

#ifdef __cplusplus
extern "C" {
#endif

// Evaluated to "true" if a runtime error set on the current fiber.
#define VM_HAS_ERROR(vm) (vm->fiber->error != NULL)

// Start a new top-level operation: clear the VM-level outcome snapshot used by
// GetExecutionStatus(). Nested VM calls must NOT use this, as it would erase a
// fatal state that is still propagating through the current fiber.
void vmResetExecutionStatus(VM* vm);

// Every recoverable language level error is raised through the shared
// exception API. The default class for untyped error sites is RuntimeError;
// specific operations use the typed vmRaise*() entry points instead.
// [err] must remain reachable (normally via vmPushTempRef()) for the call.
void vmRaiseDefaultError(VM* vm, String* err);

#define VM_SET_ERROR(vm, err) vmRaiseDefaultError((vm), (err))

// Only for internal VM invariant violations / corrupted bytecode. Such errors
// are deliberately NOT catchable by script code and are reported as fatal.
#define VM_SET_FATAL_ERROR(vm, err) \
  do { \
    ASSERT(!VM_HAS_ERROR(vm), OOPS); \
    (vm->fiber->error = err); \
    (vm->fiber->exception = VAR_NULL); \
    (vm->fiber->fatal_error = true); \
    (vm->last_status = EXECUTION_FATAL); \
    (vm->last_error = (err)); \
  } while (false)

// A doubly link list of vars that have reference in the host application.
// Handles are wrapper around Var that lives on the host application.
struct Handle {
  Var value;

  Handle* prev;
  Handle* next;
};

#ifndef NO_DL
typedef struct NativeLibCacheEntry NativeLibCacheEntry;
#endif

#define VM_METHOD_INLINE_CACHE_SIZE 1024u
#define VM_ATTRIB_INLINE_CACHE_SIZE 2048u

typedef enum {
  VM_ATTRIB_IC_NONE = 0,
  VM_ATTRIB_IC_INST_INLINE = 1,
  VM_ATTRIB_IC_MODULE_GLOBAL = 2,
  VM_ATTRIB_IC_METHOD_BIND = 3,
} VMAttribInlineCacheKind;

typedef struct {
  const uint8_t* site;
  uint32_t epoch;
  Class* cls;
  String* name;
  Closure* method;
} VMMethodInlineCacheEntry;

typedef struct {
  const uint8_t* site;
  uint32_t epoch;
  VMAttribInlineCacheKind kind;
  String* name;
  Class* receiver_cls;
  Object* receiver_obj;
  uint32_t slot_or_index;
  Closure* method;
} VMAttribInlineCacheEntry;

//  Virtual Machine. It'll contain the state of the execution, stack,
// heap, and manage memory allocations.
struct VM {
  // The first object in the link list of all heap allocated objects.
  Object* first;

  // The number of bytes allocated by the vm and not (yet) garbage collected.
  size_t bytes_allocated;

  // The number of bytes that'll trigger the next GC.
  size_t next_gc;

  // True if VM is running a garbage collection, and no new allocation is
  // allowed in this phase.
  bool collecting_garbage;

  // Minimum size the heap could get.
  size_t min_heap_size;

  // The heap size for the next GC will be calculated as the bytes we have
  // allocated so far plus the fill factor of it.
  int heap_fill_percent;

  // In the tri coloring scheme gray is the working list. We recursively pop
  // from the list color it black and add it's referenced objects to gray_list.

  // Working set is the is the list of objects that were marked reachable from
  // VM's root (ex: stack values, temp references, handles, vm's running
  // fiber, current compiler etc). But yet tobe perform a reachability
  // analysis of the objects it reference to.
  Object** working_set;
  int working_set_count;
  int working_set_capacity;

  // A stack of temporary object references to ensure that the object
  // doesn't garbage collected.
  // Object* temp_reference[MAX_TEMP_REFERENCE];
  ObjectBuffer temp_reference;
  // int temp_reference_count;

  // Pointer to the first handle in the doubly linked list of handles. Handles
  // are wrapper around Var that lives on the host application. This linked
  // list will keep them alive till the host uses the variable.
  Handle* handles;

  // VM's configurations.
  Configuration config;

  // time vm taked.
  double time;

  // Outcome snapshot for the public GetExecutionStatus() API. The top-level
  // fiber is unwound to NULL after a Run*/Call* operation, so the status of
  // the last operation must be kept at VM level as well.
  ExecutionStatus last_status;
  String* last_error;

  // Current compiler reference to mark it's heap allocated objects. Note that
  // The compiler isn't heap allocated. It'll be a link list of all the
  // compiler we have so far. A new compiler will be created and appended when
  // a new module is being imported and compiled at compiletime.
  Compiler* compiler;

  // A map of all the modules which are compiled or natively registered.
  // The key of the modules will be:
  // 1. Native modules  : name of the module.
  // 2. Compiled script :
  //      - module name if one defined with the module keyword
  //      - otherwise path of the module.
  Map* modules;

  // Interned short strings table for fast identifier/name reuse.
  String** interned_strings;
  uint32_t interned_strings_count;
  uint32_t interned_strings_capacity;

  // List of directories that used for search modules.
  List* search_paths;
  List* searchers;

  // Import path resolution cache.
  // Key: from-path (String) or VAR_NULL for default search root.
  // Value: Map[path(String)] -> resolved(String) or VAR_FALSE (negative cache).
  Map* import_resolve_cache;
  uint32_t import_resolve_cache_entries;
  uint32_t import_resolve_cache_limit;

  // Array of all builtin functions.
  Closure* builtins_funcs[BUILTIN_FN_CAPACITY];
  int builtins_count;

  // An array of all the primitive types' class except for OBJ_INST. Since the
  // type of the objects are enums starting from 0 we can directly get the
  // class by using their enum (ex: primitives[OBJ_LIST]).
  Class* builtin_classes[vINSTANCE];

  // Built in exception classes (indexed by BuiltinException).
  Class* builtin_exceptions[vBUILTIN_EXCEPTION_COUNT];

  // Monomorphic cache for repeated class method lookups.
  Class* method_cache_class;
  String* method_cache_name;
  Closure* method_cache_closure;

  // Opcode-site inline cache epoch and storage.
  uint32_t inline_cache_epoch;
  VMMethodInlineCacheEntry method_inline_cache[VM_METHOD_INLINE_CACHE_SIZE];
  VMAttribInlineCacheEntry attrib_inline_cache[VM_ATTRIB_INLINE_CACHE_SIZE];

#ifndef NO_DL
  // Loaded native libraries cache, keyed by resolved module path.
  NativeLibCacheEntry* native_dl_cache;
#endif

  // Current fiber.
  Fiber* fiber;
};

// A realloc() function wrapper which handles memory allocations of the VM.
// - To allocate new memory pass NULL to parameter [memory] and 0 to
//   parameter [old_size] on failure it'll return NULL.
// - To free an already allocated memory pass 0 to parameter [new_size]
//   and it returns NULL.
// - The [old_size] parameter is required to keep track of the VM's
//    allocations to trigger the garbage collections.
// Pass an accurate [old_size] whenever possible to keep allocation accounting
// stable and reduce unnecessary full-GC triggers.
void* vmRealloc(VM* vm, void* memory, size_t old_size, size_t new_size);

// If the stack size is less than [size], the stack will grow to keep more
// values on it.
void vmEnsureStackSize(VM* vm, Fiber* fiber, int size);

// Trigger garbage collection. This is an implementation of mark and sweep
// garbage collection
// (https://en.wikipedia.org/wiki/Tracing_garbage_collection).
//
// 1. MARKING PHASE
//
//       |          |
//       |  [obj0] -+---> [obj2] -> [obj6]    .------- Garbage --------.
//       |  [obj3]  |       |                 |                        |
//       |  [obj8]  |       '-----> [obj1]    |   [obj7] ---> [obj5]   |
//       '----------'                         |       [obj4]           |
//        working set                         '------------------------'
//
//   First we preform a tree traversal from all the vm's root objects. such as
//   stack values, temp references, handles, vm's running fiber, current
//   compiler (if it has any) etc. Mark them (ie. is_marked = true) and add
//   them to the working set (the gray_list). Pop the top object from the
//   working set add all of it's referenced objects to the working set and mark
//   it black (try-color marking) We'll keep doing this till the working set
//   become empty, at this point any object which isn't marked is a garbage.
//
//   Every single heap allocated objects will be in the VM's link list. Those
//   objects which are reachable have marked (ie. is_marked = true) once the
//   marking phase is completed.
//    .----------------.
//    |  VM            |
//    | Object* first -+--------> [obj8] -> [obj7] -> [obj6] ... [obj0] -> NULL
//    '----------------' marked =  true      false     true       true
//
// 2. SWEEPING PHASE
//
//    .----------------.                .-------------.
//    |  VM            |                |             V
//    | Object* first -+--------> [obj8]    [obj7]    [obj6] ... [obj0] -> NULL
//    '----------------' marked =  true      false     true       true
//                                       '--free()--'
//
//   Once the marking phase is done, we iterate through the objects and remove
//   the objects which are not marked from the linked list and deallocate them.
//
void vmCollectGarbage(VM* vm);

// Push the object to temporary references stack. This reference will prevent
// the object from garbage collection.
void vmPushTempRef(VM* vm, Object* obj);

// Pop the top most object from temporary reference stack.
void vmPopTempRef(VM* vm);

// Regsiter a module to the VM's modules map, the key could be either it's
// name (for core module) or it's path (if it's a compiled script). If the
// key doesn't match either of it's name or path an assertion will fail.
void vmRegisterModule(VM* vm, Module* module, String* key);

// Returns the module, where the [key] could be either it's name or path that
// was used to register the module. If it doesn't exists, returns NULL.
Module* vmGetModule(VM* vm, String* key);

// Lookup an interned string by raw bytes/hash.
String* vmFindInternedString(VM* vm, const char* text, uint32_t length, uint32_t hash);

// Insert a string into the intern table if not already present.
void vmInternString(VM* vm, String* string);

// Invalidate opcode-site inline caches (e.g. after GC or class method changes).
void vmInvalidateInlineCaches(VM* vm);

// ((Context switching - start))
// Prepare a new fiber for execution with the given arguments. That can be used
// different fiber_run apis. Return true on success, otherwise it'll set the
// error to the vm's current fiber (if it has any).
bool vmPrepareFiber(VM* vm, Fiber* fiber, int argc, Var* argv);

// ((Context switching - resume))
// Switch the running fiber of the vm from the current fiber to the provided
// [fiber]. with an optional [value] (could be set to NULL). used in different
// fiber_resume apis. Return true on success, otherwise it'll set the error to
// the vm's current fiber (if it has any).
bool vmSwitchFiber(VM* vm, Fiber* fiber, Var* value);

// Yield from the current fiber. If the [value] isn't NULL it'll set it as the
// yield value.
void vmYieldFiber(VM* vm, Var* value);

// Runs the [fiber] if it's at yielded state, this will resume the execution
// till the next yield or return statement, and return result.
Result vmRunFiber(VM* vm, Fiber* fiber);

// Runs the function and if the [ret] is not NULL the return value will be set.
// [argv] should be the first argument pointer following the rest of the
// arguments in an array.
Result vmCallFunction(VM* vm, Closure* fn, int argc, Var* argv, Var* ret);

// Call the method on the [thiz], (witch has retrieved by the getMethod()
// function) and if the [ret] is not NULL, the return value will be set.
// [argv] should be the first argument pointer following the rest of the
// arguments in an array.
Result vmCallMethod(VM* vm, Var thiz, Closure* fn, int argc, Var* argv, Var* ret);

// Import a module with the [path] and return it. The path sepearation should
// be '/' example: to import module "a.b" the [path] should be "a/b".
// If the [from] is not NULL, it'll be used for relative path search.
// On failure, it'll set an error and return VAR_NULL.
void vmStandardSearcher(VM* vm);
Var vmImportModule(VM* vm, String* from, String* path);

#ifdef __cplusplus
} // extern "C"
#endif
