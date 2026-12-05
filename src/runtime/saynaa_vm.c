/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_vm.h"

#include "../runtime/saynaa_exceptions.h"
#include "../runtime/saynaa_import.h"
#include "../shared/saynaa_bytecode.h"
#include "../utils/saynaa_debug.h"
#include "../utils/saynaa_utils.h"

#include <math.h>

#define INTERN_POOL_INITIAL_CAPACITY 1024u
#define INTERN_POOL_LOAD_PERCENT 75u

static uint32_t vmStringPoolTargetCapacity(uint32_t live_count) {
  uint32_t capacity = INTERN_POOL_INITIAL_CAPACITY;
  while (capacity < UINT32_MAX / 2 && live_count * 100 > capacity * INTERN_POOL_LOAD_PERCENT) {
    capacity *= 2;
  }
  return capacity;
}

static void vmResizeStringPool(VM* vm, uint32_t new_capacity) {
  ASSERT(vm != NULL, OOPS);
  ASSERT(new_capacity >= INTERN_POOL_INITIAL_CAPACITY, OOPS);

  String** new_entries = (String**) vm->config.realloc_fn(
      NULL, sizeof(String*) * new_capacity, vm->config.user_data);
  ASSERT(new_entries != NULL, "Out of memory.");
  memset(new_entries, 0, sizeof(String*) * new_capacity);

  uint32_t new_count = 0;
  if (vm->interned_strings != NULL) {
    uint32_t mask = new_capacity - 1;
    for (uint32_t i = 0; i < vm->interned_strings_capacity; i++) {
      String* str = vm->interned_strings[i];
      if (str == NULL)
        continue;

      uint32_t index = str->hash & mask;
      while (new_entries[index] != NULL) {
        index = (index + 1) & mask;
      }

      new_entries[index] = str;
      new_count++;
    }

    vm->config.realloc_fn(vm->interned_strings, 0, vm->config.user_data);
  }

  vm->interned_strings = new_entries;
  vm->interned_strings_capacity = new_capacity;
  vm->interned_strings_count = new_count;
}

// Rebuild the interned string pool keeping only live strings.
// The pool does not keep strings alive by itself.
static void vmSweepStringPool(VM* vm) {
  ASSERT(vm != NULL, OOPS);

  if (vm->interned_strings == NULL || vm->interned_strings_capacity == 0) {
    return;
  }

  uint32_t live_count = 0;
  bool has_dead = false;
  for (uint32_t i = 0; i < vm->interned_strings_capacity; i++) {
    String* str = vm->interned_strings[i];
    if (str == NULL)
      continue;

    if (str->_super.is_marked)
      live_count++;
    else
      has_dead = true;
  }

  // Nothing to reclaim on this cycle.
  if (!has_dead)
    return;

  uint32_t new_capacity = vmStringPoolTargetCapacity(live_count);
  String** new_entries = (String**) vm->config.realloc_fn(
      NULL, sizeof(String*) * new_capacity, vm->config.user_data);
  ASSERT(new_entries != NULL, "Out of memory.");
  memset(new_entries, 0, sizeof(String*) * new_capacity);

  uint32_t mask = new_capacity - 1;
  for (uint32_t i = 0; i < vm->interned_strings_capacity; i++) {
    String* str = vm->interned_strings[i];
    if (str == NULL || !str->_super.is_marked)
      continue;

    uint32_t index = str->hash & mask;
    while (new_entries[index] != NULL) {
      index = (index + 1) & mask;
    }
    new_entries[index] = str;
  }

  vm->config.realloc_fn(vm->interned_strings, 0, vm->config.user_data);
  vm->interned_strings = new_entries;
  vm->interned_strings_capacity = new_capacity;
  vm->interned_strings_count = live_count;
}

String* vmFindInternedString(VM* vm, const char* text, uint32_t length, uint32_t hash) {
  ASSERT(vm != NULL, OOPS);
  ASSERT(length == 0 || text != NULL, OOPS);

  if (vm->interned_strings == NULL || vm->interned_strings_capacity == 0)
    return NULL;
  if (vm->interned_strings_count == 0)
    return NULL;

  uint32_t mask = vm->interned_strings_capacity - 1;
  uint32_t index = hash & mask;

  for (uint32_t scanned = 0; scanned < vm->interned_strings_count; scanned++) {
    String* candidate = vm->interned_strings[index];
    if (candidate == NULL)
      return NULL;

    if (candidate->hash == hash && candidate->length == length
        && (length == 0 || memcmp(candidate->data, text, length) == 0)) {
      return candidate;
    }

    index = (index + 1) & mask;
  }

  return NULL;
}

void vmInternString(VM* vm, String* string) {
  ASSERT(vm != NULL && string != NULL, OOPS);

  if (vm->interned_strings == NULL || vm->interned_strings_capacity == 0) {
    vmResizeStringPool(vm, INTERN_POOL_INITIAL_CAPACITY);
  }

  if ((vm->interned_strings_count + 1) * 100
      > vm->interned_strings_capacity * INTERN_POOL_LOAD_PERCENT) {
    vmResizeStringPool(vm, vm->interned_strings_capacity * 2);
  }

  if (vmFindInternedString(vm, string->data, string->length, string->hash) != NULL)
    return;

  uint32_t mask = vm->interned_strings_capacity - 1;
  uint32_t index = string->hash & mask;
  while (vm->interned_strings[index] != NULL) {
    index = (index + 1) & mask;
  }

  vm->interned_strings[index] = string;
  vm->interned_strings_count++;
}

typedef struct {
  VM* vm;
  String* base_ptr;
  String* current_ptr;
  VarBuffer* modules;
  Module* target_module;
} WildcardImportRuntimeData;

#define VM_METHOD_INLINE_CACHE_MASK (VM_METHOD_INLINE_CACHE_SIZE - 1u)
#define VM_ATTRIB_INLINE_CACHE_MASK (VM_ATTRIB_INLINE_CACHE_SIZE - 1u)

static inline VMMethodInlineCacheEntry* vmMethodInlineCacheAt(VM* vm, const uint8_t* site) {
  uintptr_t key = (uintptr_t) site;
  return &vm->method_inline_cache[((key >> 2) ^ (key >> 9)) & VM_METHOD_INLINE_CACHE_MASK];
}

static inline VMAttribInlineCacheEntry* vmAttribInlineCacheAt(VM* vm, const uint8_t* site) {
  uintptr_t key = (uintptr_t) site;
  return &vm->attrib_inline_cache[((key >> 2) ^ (key >> 10)) & VM_ATTRIB_INLINE_CACHE_MASK];
}

/*****************************************************************************/
/* IMPORT HELPERS                                                            */
/*****************************************************************************/

// Build a dotted module name from wildcard base path and filename.
// Example: base="foo.bar.*", name="file1.sa" -> "foo.bar.file1.sa"
static void buildWildcardModuleName(const String* base, const char* name,
                                    char* out, size_t out_size) {
  ASSERT(base != NULL && name != NULL && out != NULL, OOPS);
  ASSERT(out_size > 0, OOPS);

  int base_len = (int) base->length;
  if (base_len >= 2 && base->data[base_len - 2] == '.' && base->data[base_len - 1] == '*') {
    base_len -= 2;
  }

  if (base_len <= 0) {
    snprintf(out, out_size, "%s", name);
    return;
  }

  size_t copy_len = (size_t) base_len;
  if (copy_len >= out_size)
    copy_len = out_size - 1;

  memcpy(out, base->data, copy_len);
  out[copy_len] = '\0';
  snprintf(out + copy_len, out_size - copy_len, ".%s", name);
}

// Convert dotted import path to filesystem path for directory walking.
// Example: "foo.bar.*" -> "foo/bar"
static void wildcardImportToFsPath(const String* import_path, char* out, size_t out_size) {
  ASSERT(import_path != NULL && out != NULL, OOPS);
  ASSERT(out_size > 0, OOPS);

  int fs_len = (int) import_path->length;
  if (fs_len >= 2 && import_path->data[fs_len - 2] == '.'
      && import_path->data[fs_len - 1] == '*') {
    fs_len -= 2;
  }

  if ((size_t) fs_len >= out_size)
    fs_len = (int) out_size - 1;

  for (int i = 0; i < fs_len; i++) {
    char c = import_path->data[i];
    out[i] = (c == '.') ? '/' : c;
  }
  out[fs_len] = '\0';
}

static void wildcardRuntimeCallback(const char* name, void* user_data) {
  WildcardImportRuntimeData* data = (WildcardImportRuntimeData*) user_data;
  VM* vm = data->vm;

  char full_name[MAX_PATH_LEN];
  buildWildcardModuleName(data->base_ptr, name, full_name, sizeof(full_name));

  String* mod_name = newString(vm, full_name);
  vmPushTempRef(vm, &mod_name->_super);

  // Import relative to current module path
  Var imported = vmImportModule(vm, data->current_ptr, mod_name);
  if (IS_OBJ_TYPE(imported, OBJ_MODULE)) {
    VarBufferWrite(data->modules, vm, imported);

    // Bind the module to a variable in the current module with the name of the
    // file without extension.
    // e.g. from test import * (where test contains debug.sa)
    // debug = import("test/debug")
    const char* ext = strrchr(name, '.');
    size_t name_len = (ext != NULL) ? (size_t) (ext - name) : strlen(name);

    if (name_len > 0) {
      moduleSetGlobal(vm, data->target_module, name, (int) name_len, imported);
    }
  }
  vmPopTempRef(vm);
}

static String* importNameToPath(VM* vm, String* name, bool* needs_pop) {
  if (needs_pop)
    *needs_pop = false;

  if (name == NULL)
    return NULL;

  uint32_t len = name->length;
  bool has_dot = false;
  bool is_wildcard = false;

  if (len >= 2 && name->data[len - 2] == '.' && name->data[len - 1] == '*') {
    len -= 2;
    is_wildcard = true;
  }

  for (uint32_t i = 0; i < len; i++) {
    if (name->data[i] == '.') {
      has_dot = true;
      break;
    }
  }

  if (!has_dot && !is_wildcard)
    return name;

  String* path = newStringLength(vm, name->data, len);
  for (uint32_t i = 0; i < path->length; i++) {
    if (path->data[i] == '.')
      path->data[i] = '/';
  }
  path->hash = utilHashString(path->data);
  vmPushTempRef(vm, &path->_super);
  if (needs_pop)
    *needs_pop = true;
  return path;
}

void* vmRealloc(VM* vm, void* memory, size_t old_size, size_t new_size) {
  // Track heap delta to trigger GC on growth. During sweep we keep accounting
  // frozen and recalculate bytes_allocated from marked objects.
  if (!vm->collecting_garbage) {
    if (new_size >= old_size) {
      vm->bytes_allocated += new_size - old_size;
    } else {
      size_t released = old_size - new_size;
      vm->bytes_allocated = (released >= vm->bytes_allocated) ? 0 : vm->bytes_allocated - released;
    }
  }

  // If we're garbage collecting no new allocation is allowed.
  ASSERT(!vm->collecting_garbage || new_size == 0,
         "No new allocation is allowed while garbage collection is running.");

  // Trigger GC only when an operation grows memory.
  if (new_size > old_size && vm->bytes_allocated > vm->next_gc) {
    ASSERT(vm->collecting_garbage == false, OOPS);
    vm->collecting_garbage = true;
    vmCollectGarbage(vm);
    vm->collecting_garbage = false;
  }

  return vm->config.realloc_fn(memory, new_size, vm->config.user_data);
}

void vmPushTempRef(VM* vm, Object* obj) {
  ASSERT(vm != NULL, OOPS);
  ASSERT(obj != NULL, "Cannot reference to NULL.");

  ObjectBufferWrite(&vm->temp_reference, vm, obj);
}

void vmInvalidateInlineCaches(VM* vm) {
  ASSERT(vm != NULL, OOPS);

  vm->inline_cache_epoch++;
  if (vm->inline_cache_epoch == 0) {
    // Rare wrap-around: fully clear cache metadata.
    memset(vm->method_inline_cache, 0, sizeof(vm->method_inline_cache));
    memset(vm->attrib_inline_cache, 0, sizeof(vm->attrib_inline_cache));
    vm->inline_cache_epoch = 1;
  }
}

void vmPopTempRef(VM* vm) {
  // ASSERT(vm->temp_reference_count > 0, "Temporary reference is empty to
  // pop."); vm->temp_reference_count--;
  vm->temp_reference.count -= 1;
}

void vmRegisterModule(VM* vm, Module* module, String* key) {
  ASSERT((((module->name != NULL) && IS_STR_EQ(module->name, key))
          || IS_STR_EQ(module->path, key)),
         OOPS);

  // FIXME:
  // Not sure what to do, if a module the the same key already exists. Should
  // I override or assert.
  mapSet(vm, vm->modules, VAR_OBJ(key), VAR_OBJ(module));
}

Module* vmGetModule(VM* vm, String* key) {
  Var module = mapGet(vm->modules, VAR_OBJ(key));
  if (IS_UNDEF(module))
    return NULL;
  ASSERT(AS_OBJ(module)->type == OBJ_MODULE, OOPS);
  return (Module*) AS_OBJ(module);
}

void vmCollectGarbage(VM* vm) {
  //  Drop transient caches before mark/sweep to avoid stale raw pointers.
  vm->method_cache_class = NULL;
  vm->method_cache_name = NULL;
  vm->method_cache_closure = NULL;
  vmInvalidateInlineCaches(vm);

  // Mark builtin functions.
  for (int i = 0; i < vm->builtins_count; i++) {
    markObject(vm, &vm->builtins_funcs[i]->_super);
  }

  // Mark primitive types' classes and magic_methods.
  for (int i = 0; i < vINSTANCE; i++) {
    // It's possible that a garbage collection could be triggered while
    // we're building the primitives and the class could be NULL.

    Class* cls = vm->builtin_classes[i];

    if (cls == NULL)
      continue;

    markObject(vm, &cls->_super);

    for (int i = 0; i < MAX_MAGIC_METHODS; i++) {
      if (cls->magic_methods[i] != (Closure*) -1) {
        markObject(vm, &cls->magic_methods[i]->_super);
      }
    }
  }

  // Mark the built in exception classes.
  for (int i = 0; i < vBUILTIN_EXCEPTION_COUNT; i++) {
    Class* cls = vm->builtin_exceptions[i];
    if (cls == NULL)
      continue;
    markObject(vm, &cls->_super);
    for (int j = 0; j < MAX_MAGIC_METHODS; j++) {
      if (cls->magic_methods[j] != (Closure*) -1) {
        markObject(vm, &cls->magic_methods[j]->_super);
      }
    }
  }

  // Mark the modules and search path.
  markObject(vm, &vm->modules->_super);
  markObject(vm, &vm->search_paths->_super);
  markObject(vm, &vm->import_resolve_cache->_super);

  // uint32_t index = vm->temp_reference.data[vm->temp_reference.count - 1];

  // Mark temp references.
  for (int i = 0; i < vm->temp_reference.count; i++) {
    markObject(vm, vm->temp_reference.data[i]);
  }

  // Mark the handles.
  for (Handle* h = vm->handles; h != NULL; h = h->next) {
    markValue(vm, h->value);
  }

  // Garbage collection triggered at the middle of a compilation.
  if (vm->compiler != NULL) {
    compilerMarkObjects(vm, vm->compiler);
  }

  if (vm->fiber != NULL) {
    markObject(vm, &vm->fiber->_super);
  }

  // Reset VM's bytes_allocated value and count it again so that we don't
  // required to know the size of each object that'll be freeing.
  vm->bytes_allocated = 0;

  // Pop the marked objects from the working set and push all of it's
  // referenced objects. This will repeat till no more objects left in the
  // working set.
  popMarkedObjects(vm);

  // Interned string pool is weak: keep only strings marked through real roots.
  vmSweepStringPool(vm);

  // Now [vm->bytes_allocated] is equal to the number of bytes allocated for
  // the root objects which are marked above. Since we're garbage collecting
  // freeObject() shouldn't modify vm->bytes_allocated. We ensure this by
  // copying the value to [bytes_allocated] and check after freeing.
#ifdef DEBUG
  size_t bytes_allocated = vm->bytes_allocated;
#endif

  // Now sweep all the un-marked objects in then link list and remove them
  // from the chain.

  // [ptr] is an Object* reference that should be equal to the next
  // non-garbage Object*.
  Object** ptr = &vm->first;
  while (*ptr != NULL) {
    // If the object the pointer points to wasn't marked it's unreachable.
    // Clean it. And update the pointer points to the next object.
    if (!(*ptr)->is_marked) {
      Object* garbage = *ptr;
      *ptr = garbage->next;
      freeObject(vm, garbage);

    } else {
      // Unmark the object for the next garbage collection.
      (*ptr)->is_marked = false;
      ptr = &(*ptr)->next;
    }
  }

#ifdef DEBUG
  // Safety check: during GC sweep, freeObject() must not mutate
  // vm->bytes_allocated. This assert helps catch accounting bugs that can
  // break GC trigger thresholds (too frequent or too late collections).
  // ASSERT(bytes_allocated == vm->bytes_allocated, OOPS);
#endif

  // Next GC heap size will be change depends on the byte we've left with now,
  // and the [heap_fill_percent].
  vm->next_gc = vm->bytes_allocated + ((vm->bytes_allocated * vm->heap_fill_percent) / 100);
  if (vm->next_gc < vm->min_heap_size)
    vm->next_gc = vm->min_heap_size;
}

#define _ERR_FAIL(msg) \
  do { \
    if (vm->fiber != NULL) \
      VM_SET_ERROR(vm, msg); \
    return false; \
  } while (false)

bool vmPrepareFiber(VM* vm, Fiber* fiber, int argc, Var* argv) {
  ASSERT(fiber->closure->fn->arity >= -1,
         OOPS " (Forget to initialize arity.)");

  // Current call semantics: extra arguments are dropped; missing ones become null.
  int nulls = 0;
  if (fiber->closure->fn->arity != -1) {
    if (argc > fiber->closure->fn->arity) {
      argc = fiber->closure->fn->arity;
    } else {
      nulls = fiber->closure->fn->arity - argc;
    }
  }

  if (fiber->state != FIBER_NEW) {
    switch (fiber->state) {
      case FIBER_NEW:
        UNREACHABLE();
      case FIBER_RUNNING:
        _ERR_FAIL(newString(vm, "The fiber has already been running."));
      case FIBER_YIELDED:
        _ERR_FAIL(newString(vm, "Cannot run a fiber which is yielded, use "
                                "fiber_resume() instead."));
      case FIBER_DONE:
        _ERR_FAIL(newString(vm, "The fiber has done running."));
    }
    UNREACHABLE();
  }

  ASSERT(fiber->stack != NULL && fiber->sp == fiber->stack + 1, OOPS);
  ASSERT(fiber->ret == fiber->stack, OOPS);

  vmEnsureStackSize(vm, fiber, (int) (fiber->sp - fiber->stack) + argc + nulls);
  // Stack growth can fail with a RecursionError. Report it through the caller
  // instead of asserting on a stack that was never grown.
  if (vm->fiber != NULL && VM_HAS_ERROR(vm))
    return false;
  ASSERT((fiber->stack + fiber->stack_size) - fiber->sp >= argc + nulls, OOPS);

  // Pass the function arguments.

  // ARG1 is fiber, function arguments are ARG(2), ARG(3), ... ARG(argc).
  // And ret[0] is the return value, parameters starts at ret[1], ...
  for (int i = 0; i < argc; i++) {
    fiber->ret[1 + i] = *(argv + i); // +1: ret[0] is return value.
  }

  for (int i = 0; i < nulls; i++) {
    fiber->ret[1 + i + argc] = VAR_NULL;
  }
  fiber->sp += argc + nulls; // Parameters.

  // Native functions doesn't own a stack frame so, we're done here.
  if (fiber->closure->fn->is_native)
    return true;

  // Assert we have the first frame (to push the arguments). And assert we
  // have enough stack space for parameters.
  ASSERT(fiber->frame_count == 1, OOPS);
  ASSERT(fiber->frames[0].rbp == fiber->ret, OOPS);

  // Capture thiz.
  fiber->frames[0].thiz = fiber->thiz;
  fiber->thiz = VAR_UNDEFINED;

  // On success return true.
  return true;
}

bool vmSwitchFiber(VM* vm, Fiber* fiber, Var* value) {
  if (fiber->state != FIBER_YIELDED) {
    switch (fiber->state) {
      case FIBER_NEW:
        _ERR_FAIL(newString(vm, "The fiber hasn't started. call fiber_run() "
                                "to start."));
      case FIBER_RUNNING:
        _ERR_FAIL(newString(vm, "The fiber has already been running."));
      case FIBER_YIELDED:
        UNREACHABLE();
      case FIBER_DONE:
        _ERR_FAIL(newString(vm, "The fiber has done running."));
    }
    UNREACHABLE();
  }

  // Pass the resume argument if it has any.

  // Assert if we have a call frame and the stack size enough for the return
  // value and the resumed value.
  ASSERT(fiber->frame_count != 0, OOPS);
  ASSERT((fiber->stack + fiber->stack_size) - fiber->sp >= 2, OOPS);

  // fb->ret will points to the return value of the 'yield()' call.
  if (value == NULL)
    *fiber->ret = VAR_NULL;
  else
    *fiber->ret = *value;

  // Switch fiber.
  fiber->caller = vm->fiber;
  vm->fiber = fiber;

  // On success return true.
  return true;
}

#undef _ERR_FAIL

void vmYieldFiber(VM* vm, Var* value) {
  Fiber* caller = vm->fiber->caller;

  // Return the yield value to the caller fiber.
  if (caller != NULL) {
    if (value == NULL)
      *caller->ret = VAR_NULL;
    else
      *caller->ret = *value;
  }

  // Can be resumed by another caller fiber.
  vm->fiber->caller = NULL;
  vm->fiber->state = FIBER_YIELDED;
  vm->fiber = caller;
}

Result vmCallMethod(VM* vm, Var thiz, Closure* fn, int argc, Var* argv, Var* ret) {
  ASSERT(argc >= 0, "argc cannot be negative.");
  ASSERT(argc == 0 || argv != NULL, "argv was NULL when argc > 0.");

  // A fatal failure is a one-way trip for the current execution. Native code
  // must not start further nested VM operations after one: doing so could
  // overwrite the fatal state or keep a script loop running after the VM is
  // no longer in a valid state.
  if (vm->fiber != NULL && vm->fiber->fatal_error)
    return RESULT_RUNTIME_ERROR;

  Fiber* fiber = newFiber(vm, fn);
  fiber->thiz = thiz;
  fiber->native = vm->fiber;
  vmPushTempRef(vm, &fiber->_super); // fiber.
  bool success = vmPrepareFiber(vm, fiber, argc, argv);

  if (!success) {
    vmPopTempRef(vm); // fiber.
    return RESULT_RUNTIME_ERROR;
  }

  Result result;

  Fiber* last = vm->fiber;
  if (last != NULL)
    vmPushTempRef(vm, &last->_super); // last.
  {
    if (fiber->closure->fn->is_native) {
      ASSERT(fiber->closure->fn->native != NULL, "Native function was NULL");
      vm->fiber = fiber;
      fiber->closure->fn->native(vm);
      result = VM_HAS_ERROR(vm) ? RESULT_RUNTIME_ERROR : RESULT_SUCCESS;

    } else {
      result = vmRunFiber(vm, fiber);
    }

    // Native/script boundaries must not become exception propagation barriers.
    // A failure in the callee (whether it is a native function or a script
    // callback invoked from one) is published on the caller fiber so the
    // enclosing script's try/catch/finally machinery sees the very same
    // exception instance.
    if (result != RESULT_SUCCESS && last != NULL) {
      last->error = fiber->error;
      last->exception = fiber->exception;
      last->fatal_error = fiber->fatal_error;
    }
  }

  if (last != NULL)
    vmPopTempRef(vm); // last.
  vmPopTempRef(vm);   // fiber.

  vm->fiber = last;

  if (ret != NULL)
    *ret = *fiber->ret;

  return result;
}

Result vmCallFunction(VM* vm, Closure* fn, int argc, Var* argv, Var* ret) {
  // Calling functions and methods are the same, except for the methods have
  // this defined, and for functions it'll be VAR_UNDEFINED.
  return vmCallMethod(vm, VAR_UNDEFINED, fn, argc, argv, ret);
}

/*****************************************************************************/
/* VM INTERNALS                                                              */
/*****************************************************************************/

static Module* _importResolved(VM* vm, String* resolved, String* name) {
  // If the script already imported and cached, return it.
  Var entry = mapGet(vm->modules, VAR_OBJ(resolved));
  if (!IS_UNDEF(entry)) {
    ASSERT(AS_OBJ(entry)->type == OBJ_MODULE, OOPS);
    return (Module*) AS_OBJ(entry); // We're done.
  }

  // The script not exists in the VM, make sure we have the script loading
  // api function.

#ifndef NO_DL
  bool isdl = isPathDL(resolved);
  if (isdl && vm->config.load_dl_fn == NULL || vm->config.load_script_fn == NULL) {
#else
  if (vm->config.load_script_fn == NULL) {
#endif

    vmRaiseImportError(
        vm, "Cannot import. The hosting application "
            "haven't registered the module loading API");
    return NULL;
  }

  Module* module = NULL;

  vmPushTempRef(vm, &resolved->_super); // resolved.
  {
    // FIXME:
    // stringReplace() function expect 2 strings old, and new to replace but
    // we cannot afford to allocate new strings for single char, so we're
    // replaceing and rehashing the string here. I should add some update
    // string function that update a string after it's data was modified.
    //
    // The path of the module contain '/' which was replacement of '.' in
    // the import syntax, this is done so that path resolving can be done
    // easily. However it needs to be '.' for the name of the module.
    /*
     * Note: String name is likely const or shared?
     * No, _importResolved takes 'name'.
     * In original code, _name was created inside vmImportModule.
     * I should probably clone it if I modify it?
     * Or pass already modified name.
     * The original code created new string `_name` from `path->data`.
     * Let's create `_name` here using `name->data`.
     */

    String* _name = newStringLength(vm, name->data, name->length);
    for (char* c = _name->data; c < _name->data + _name->length; c++) {
      if (*c == '/')
        *c = '.';
    }
    _name->hash = utilHashString(_name->data);
    vmPushTempRef(vm, &_name->_super); // _name.

#ifndef NO_DL
    if (isdl)
      module = importDL(vm, resolved, _name);
    else /* ... */
#endif
    {
      // Make a new module
      module = newModule(vm);
      module->context = newContext(vm);
      module->path = resolved;
      module->name = _name;

      vmPushTempRef(vm, &module->_super); // module.
      {
        if (!importScript(vm, module, resolved, false, false)) {
          ASSERT(VM_HAS_ERROR(vm), OOPS);
          vmPopTempRef(vm); // module.
          vmPopTempRef(vm); // _name.
          vmPopTempRef(vm); // resolved
          return NULL;
        }
        vmRegisterModule(vm, module, resolved);
      }
      vmPopTempRef(vm); // module.
    }
    vmPopTempRef(vm); // _name.
  }
  vmPopTempRef(vm); // resolved.

  if (module == NULL) {
    ASSERT(VM_HAS_ERROR(vm), OOPS);
    return NULL;
  }
  return module;
}

static Map* _getImportResolveBucket(VM* vm, Var from_key, bool create) {
  Var bucket_var = mapGet(vm->import_resolve_cache, from_key);
  if (!IS_UNDEF(bucket_var)) {
    ASSERT(IS_OBJ_TYPE(bucket_var, OBJ_MAP), OOPS);
    return (Map*) AS_OBJ(bucket_var);
  }

  if (!create)
    return NULL;

  Map* bucket = newMap(vm);
  vmPushTempRef(vm, &bucket->_super); // bucket.
  mapSet(vm, vm->import_resolve_cache, from_key, VAR_OBJ(bucket));
  vmPopTempRef(vm); // bucket.
  return bucket;
}

static bool _resolvePathCacheGet(VM* vm, Var from_key, String* path, String** resolved) {
  Map* bucket = _getImportResolveBucket(vm, from_key, false);
  if (bucket == NULL)
    return false;

  Var cached = mapGet(bucket, VAR_OBJ(path));
  if (IS_UNDEF(cached))
    return false;

  if (IS_FALSE(cached)) {
    *resolved = NULL;
    return true;
  }

  ASSERT(IS_OBJ_TYPE(cached, OBJ_STRING), OOPS);
  *resolved = AS_STRING(cached);
  return true;
}

static void _resolvePathCacheSet(VM* vm, Var from_key, String* path, String* resolved) {
  if (vm->import_resolve_cache_entries >= vm->import_resolve_cache_limit) {
    ClearImportResolveCache(vm);
  }

  Map* bucket = _getImportResolveBucket(vm, from_key, true);
  ASSERT(bucket != NULL, OOPS);

  Var existing = mapGet(bucket, VAR_OBJ(path));
  bool is_new = IS_UNDEF(existing);

  if (resolved != NULL)
    mapSet(vm, bucket, VAR_OBJ(path), VAR_OBJ(resolved));
  else
    mapSet(vm, bucket, VAR_OBJ(path), VAR_FALSE);

  if (is_new)
    vm->import_resolve_cache_entries++;
}

static String* _resolvePathWithCache(VM* vm, Var from_key,
                                     const char* from_path, String* path) {
  String* resolved = NULL;
  if (_resolvePathCacheGet(vm, from_key, path, &resolved)) {
    return resolved;
  }

  char* raw = vm->config.resolve_path_fn(vm, from_path, path->data);
  if (raw == NULL) {
    _resolvePathCacheSet(vm, from_key, path, NULL);
    return NULL;
  }

  resolved = newString(vm, raw);
  Realloc(vm, raw, 0);

  vmPushTempRef(vm, &resolved->_super); // resolved.
  _resolvePathCacheSet(vm, from_key, path, resolved);
  vmPopTempRef(vm); // resolved.

  return resolved;
}

static Var _importPathSearch(VM* vm, String* path) {
  // Try resolver from default root first, then each configured search path.
  const uint32_t candidates = (uint32_t) vm->search_paths->elements.count + 1;
  for (uint32_t idx = 0; idx < candidates; idx++) {
    Var from_key = VAR_NULL;
    const char* from_path = NULL;

    if (idx > 0) {
      Var sp = vm->search_paths->elements.data[idx - 1];
      ASSERT(IS_OBJ_TYPE(sp, OBJ_STRING), OOPS);
      from_key = sp;
      from_path = AS_STRING(sp)->data;
    }

    String* resolved = _resolvePathWithCache(vm, from_key, from_path, path);
    if (resolved == NULL)
      continue;

    Module* module = _importResolved(vm, resolved, path);
    if (module == NULL)
      return VAR_NULL;
    return VAR_OBJ(module);
  }

  return VAR_NULL;
}

void vmStandardSearcher(VM* vm) {
  if (!IS_OBJ_TYPE(vm->fiber->ret[1], OBJ_STRING)) {
    vm->fiber->ret[0] = VAR_NULL;
    return;
  }
  String* name = AS_STRING(vm->fiber->ret[1]);

  // Convert dots to slashes for file path search. A copy is made to avoid
  // mutating the original import name.
  bool needs_pop = false;
  String* path = importNameToPath(vm, name, &needs_pop);
  Var result = _importPathSearch(vm, path);
  if (needs_pop)
    vmPopTempRef(vm);

  vm->fiber->ret[0] = result;
}

// Import and return the Module object with the [path] string. If the path
// starts with with './' or '../' we'll only try relative imports, otherwise
// we'll search native modules first and then at relative path.
Var vmImportModule(VM* vm, String* from, String* path) {
  ASSERT((path != NULL) && (path->length > 0), OOPS);

  bool is_relative = path->data[0] == '.';

  Var entry = mapGet(vm->modules, VAR_OBJ(path));
  if (!IS_UNDEF(entry)) {
    ASSERT(AS_OBJ(entry)->type == OBJ_MODULE, OOPS);
    return entry; // We're done.
  }

  // Relative Import Logic
  if (vm->config.resolve_path_fn == NULL) {
    vmRaiseImportError(
        vm, "Cannot import. The hosting application "
            "haven't registered the module loading API");
    return VAR_NULL;
  }

  const char* from_path = (from) ? from->data : NULL;
  Var from_key = (from != NULL) ? VAR_OBJ(from) : VAR_NULL;
  String* resolved = _resolvePathWithCache(vm, from_key, from_path, path);
  if (resolved != NULL) {
    // We use _importResolved which handles cache check for resolved path
    Module* mod = _importResolved(vm, resolved, path);
    if (mod != NULL)
      return VAR_OBJ(mod);
    return VAR_NULL;
  }

  // Searchers Logic
  for (int i = 0; i < vm->searchers->elements.count; i++) {
    Var searcher = vm->searchers->elements.data[i];
    if (!IS_OBJ(searcher))
      continue; // TODO: Warning?

    // Prepare call
    Closure* closure = NULL;
    Var thiz = VAR_UNDEFINED;

    if (IS_OBJ_TYPE(searcher, OBJ_CLOSURE)) {
      closure = (Closure*) AS_OBJ(searcher);
    } // TODO: Handle MethodBind/Class? For now assume closure (native or script).

    if (closure) {
      // Fast path for the default searcher to avoid fiber setup overhead.
      if (closure->fn->is_native && closure->fn->native == vmStandardSearcher) {
        bool needs_pop = false;
        String* search_path = importNameToPath(vm, path, &needs_pop);
        Var result = _importPathSearch(vm, search_path);
        if (needs_pop)
          vmPopTempRef(vm);

        if (!IS_NULL(result)) {
          return result;
        }

        continue;
      }

      Var args[1] = {VAR_OBJ(path)};
      Var result;
      // Call searcher(path)
      if (vmCallMethod(vm, thiz, closure, 1, args, &result) != RESULT_SUCCESS) {
        return VAR_NULL; // Error in searcher
      }

      if (!IS_NULL(result)) {
        return result;
      }
    }
  }

  vmRaiseBuiltinErrorString(vm, vModuleNotFoundError,
                            stringFormat(vm, "Cannot import module '@'", path));
  return VAR_NULL;
}

void vmEnsureStackSize(VM* vm, Fiber* fiber, int size) {
  // Prevent the stack from growing beyond the VM's maximum allowed size.
  if (size >= (MAX_STACK_SIZE / sizeof(Var))) {
    vmRaiseRecursionError(vm, "Maximum stack limit reached.");
    return;
  }

  // The current stack is already large enough.
  if (fiber->stack_size >= size)
    return;

  // Grow the stack capacity to the next power of two.
  int new_size = utilPowerOf2Ceil(size);

  // Keep the previous stack base address so we can remap pointers if the
  // allocation moves to a different memory location.
  Var* old_rbp = fiber->stack;

  Var* new_stack = (Var*) vmRealloc(vm, fiber->stack, sizeof(Var) * fiber->stack_size,
                                    sizeof(Var) * new_size);
  if (new_stack == NULL) {
    // realloc() failure leaves the old block intact. Never publish a NULL
    // stack or a capacity we did not actually get: that would crash the VM
    // instead of surfacing a catchable error.
    vmRaiseRecursionError(vm, "Cannot grow the value stack.");
    return;
  }

  fiber->stack = new_stack;

  fiber->stack_size = new_size;

  // If realloc() returned the same address, the stack wasn't moved and all
  // existing pointers remain valid.
  if (old_rbp == fiber->stack)
    return;

  // The stack has moved to a new address. Every pointer into the old stack
  // must be remapped to the corresponding location in the new stack.
  //
  //                                     '        '
  //             '        '              '        '
  //             '        '              |        | < new_sp
  //    old_sp > |        |              |        |
  //             |        |       .----> | value  | < new_ptr
  //             |        |       |      |        |
  //   old_ptr > | value  | ------'      |________| < new_rbp
  //             |        | ^             new stack
  //   old_rbp > |________| | offset
  //             old stack
  //
  // Every pointer keeps the same offset from the stack base:
  //
  //     offset  = old_ptr - old_rbp
  //     new_ptr = new_rbp + offset
  //
#define MAP_PTR(old_ptr) (fiber->stack + ((old_ptr) - old_rbp))

  // Update the current stack pointer and the return value slot.
  fiber->sp = MAP_PTR(fiber->sp);
  fiber->ret = MAP_PTR(fiber->ret);

  // Update every call frame's base pointer.
  for (int i = 0; i < fiber->frame_count; i++) {
    CallFrame* frame = fiber->frames + i;
    frame->rbp = MAP_PTR(frame->rbp);
  }

#undef MAP_PTR

  // Try frames also record stack pointers; they must follow the moved block
  // or unwinding from a frame opened earlier would use freed stack slots.
  vmRemapTryFrames(fiber, old_rbp);
}
// Count the frames of every fiber in the current native/script call chain.
// Script recursion lives in one fiber; native callbacks create nested fibers.
// Checking the whole chain keeps both forms of excessive recursion catchable.
static inline bool vmCallDepthExceeded(VM* vm) {
  int depth = 0;
  for (Fiber* f = vm->fiber; f != NULL; f = f->native) {
    depth += f->frame_count;
    if (depth >= MAX_CALL_FRAMES || f == f->native)
      return true;
  }
  return false;
}

// The return address for the next call frame (rbp) has to be set to the
// fiber's ret (fiber->ret == next rbp).
static inline void pushCallFrame(VM* vm, const Closure* closure) {
  ASSERT(!closure->fn->is_native, OOPS);
  ASSERT(vm->fiber->ret != NULL, OOPS);

  // Refuse the call instead of exhausting memory. Callers check the pending
  // error right after this function returns (LOAD_FRAME() + CHECK_ERROR()).
  if (vmCallDepthExceeded(vm)) {
    vmRaiseRecursionError(vm, "Maximum call depth reached.");
    return;
  }

  // Grow the stack frame if needed.
  if (vm->fiber->frame_count + 1 > vm->fiber->frame_capacity) {
    // Native functions doesn't allocate a frame initially.
    int new_capacity = vm->fiber->frame_capacity << 1;
    if (new_capacity == 0)
      new_capacity = 1;

    vm->fiber->frames = (CallFrame*) vmRealloc(vm, vm->fiber->frames,
                                               sizeof(CallFrame) * vm->fiber->frame_capacity,
                                               sizeof(CallFrame) * new_capacity);
    vm->fiber->frame_capacity = new_capacity;
  }

  // Grow the stack if needed.
  int current_stack_slots = (int) (vm->fiber->sp - vm->fiber->stack) + 1;
  int needed = closure->fn->fn->stack_size + current_stack_slots;
  vmEnsureStackSize(vm, vm->fiber, needed);

  CallFrame* frame = vm->fiber->frames + vm->fiber->frame_count++;
  frame->rbp = vm->fiber->ret;
  frame->closure = closure;
  frame->ip = closure->fn->fn->opcodes.data;

  // Capture thiz.
  frame->thiz = vm->fiber->thiz;
  vm->fiber->thiz = VAR_UNDEFINED;
}

static inline void reuseCallFrame(VM* vm, const Closure* closure) {
  ASSERT(!closure->fn->is_native, OOPS);
  ASSERT(closure->fn->arity >= 0, OOPS);
  ASSERT(vm->fiber->frame_count > 0, OOPS);

  Fiber* fb = vm->fiber;

  CallFrame* frame = fb->frames + fb->frame_count - 1;
  frame->closure = closure;
  frame->ip = closure->fn->fn->opcodes.data;

  // Capture thiz.
  frame->thiz = vm->fiber->thiz;
  vm->fiber->thiz = VAR_UNDEFINED;

  ASSERT(*frame->rbp == VAR_NULL, OOPS);

  // Move all the argument(s) to the base of the current frame.
  Var* arg = fb->sp - closure->fn->arity;
  Var* target = frame->rbp + 1;
  for (; arg < fb->sp; arg++, target++) {
    *target = *arg;
  }

  // At this point target points to the stack pointer of the next call.
  fb->sp = target;

  // Grow the stack if needed (least probably).
  int needed = (closure->fn->fn->stack_size + (int) (vm->fiber->sp - vm->fiber->stack));
  vmEnsureStackSize(vm, vm->fiber, needed);
}

// Capture the [local] into an upvalue and return it. If the upvalue already
// exists on the fiber, it'll return it.
static Upvalue* captureUpvalue(VM* vm, Fiber* fiber, Var* local) {
  // If the fiber doesn't have any upvalues yet, create new one and add it.
  if (fiber->open_upvalues == NULL) {
    Upvalue* upvalue = newUpvalue(vm, local);
    fiber->open_upvalues = upvalue;
    return upvalue;
  }

  // In the bellow diagram 'u0' is the head of the open upvalues of the fiber.
  // We'll walk through the upvalues to see if any of it's value is similar
  // to the [local] we want to capture.
  //
  // This can be optimized with binary search since the upvalues are sorted
  // but it's not a frequent task neither the number of upvalues would be very
  // few and the local mostly located at the stack top.
  //
  // 1. If say 'l3' is what we want to capture, that local already has an
  //    upavlue 'u1' return it.
  // 2. If say 'l4' is what we want to capture, It doesn't have an upvalue yet.
  //    Create a new upvalue and insert to the link list (ie. u1.next = u3,
  //    u3.next = u2) and return it.
  //
  //           |      |
  //           |  l1  | <-- u0 (u1.value = l3)
  //           |  l2  |     |
  //           |  l3  | <-- u1 (u1.value = l3)
  //           |  l4  |     |
  //           |  l5  | <-- u2 (u2.value = l5)
  //           '------'     |
  //            stack       NULL

  // Edge case: if the local is located higher than all the open upvalues, we
  // cannot walk the chain, it's going to be the new head of the open upvalues.
  if (fiber->open_upvalues->ptr < local) {
    Upvalue* head = newUpvalue(vm, local);
    head->next = fiber->open_upvalues;
    fiber->open_upvalues = head;
    return head;
  }

  // Now we walk the chain of open upvalues and if we find an upvalue for the
  // local return it, otherwise insert it in the chain.
  Upvalue* last = NULL;
  Upvalue* current = fiber->open_upvalues;

  while (current->ptr > local) {
    last = current;
    current = current->next;

    // If the current is NULL, we've walked all the way to the end of the
    // open upvalues, and there isn't one upvalue for the local.
    if (current == NULL) {
      last->next = newUpvalue(vm, local);
      return last->next;
    }
  }

  // If [current] is the upvalue that captured [local] then return it.
  if (current->ptr == local)
    return current;

  ASSERT(last != NULL, OOPS);

  // If we've reached here, the upvalue isn't found, create a new one and
  // insert it to the chain.
  Upvalue* upvalue = newUpvalue(vm, local);
  last->next = upvalue;
  upvalue->next = current;
  return upvalue;
}

// Close all the upvalues for the locals including [top] and higher in the
// stack.
static void closeUpvalues(Fiber* fiber, Var* top) {
  while (fiber->open_upvalues != NULL && fiber->open_upvalues->ptr >= top) {
    Upvalue* upvalue = fiber->open_upvalues;
    upvalue->closed = *upvalue->ptr;
    upvalue->ptr = &upvalue->closed;

    fiber->open_upvalues = upvalue->next;
  }
}

static void vmReportError(VM* vm) {
  ASSERT(VM_HAS_ERROR(vm), "runtimeError() should be called after an error.");

  // TODO: pass the error to the caller of the fiber.

  if (vm->config.stderr_write == NULL)
    return;
  reportRuntimeError(vm, vm->fiber);
}

/*****************************************************************************/
/* EXCEPTION UNWINDING                                                       */
/*****************************************************************************/

static void vmPopTryFrame(VM* vm, Fiber* fiber) {
  TryFrame* tf = fiber->try_stack;
  ASSERT(tf != NULL, OOPS);
  fiber->try_stack = tf->outer;

  if (tf->catch_classes != NULL) {
    vmRealloc(vm, tf->catch_classes, (size_t) tf->catch_count * sizeof(Var), 0);
  }
  if (tf->handler_ips != NULL) {
    vmRealloc(vm, tf->handler_ips, (size_t) tf->catch_count * sizeof(const uint8_t*), 0);
  }
  vmRealloc(vm, tf, sizeof(TryFrame), 0);
}

// True when a break/continue [target] is still inside the lexical extent of
// this try construct. Both bounds matter: a continue at the top of a loop
// wrapping a try jumps to an address *before* the try, which is outside it
// even though it is below after_ip. Treating such a target as "inside" kept a
// stale frame alive and made the next TRY_END pop it in the middle of a loop.
static bool vmTryTargetInside(const TryFrame* tf, const uint8_t* target) {
  return target != NULL && target >= tf->start_ip && target < tf->after_ip;
}

// Find the innermost active try frame in the current call frame and divert the
// pending completion (return/break/continue) to its finally block. Returns
// false when the completion should be performed by the caller.
static bool vmInterceptControl(VM* vm, Fiber* fiber, PendingType type, Var value,
                               const uint8_t* target, const uint8_t** ip_out) {
  while (fiber->try_stack != NULL) {
    TryFrame* tf = fiber->try_stack;

    // Try frames belonging to an outer call frame must not intercept a return
    // from the current function.
    if (tf->frame_index != fiber->frame_count - 1)
      return false;

    // A try that is already running its finally must not re-run that same
    // finally. Its pending completion is superseded by the new one, so drop
    // the frame and let an enclosing try (if any) intercept instead.
    if (tf->phase == TRY_PHASE_FINALLY) {
      closeUpvalues(fiber, tf->sp);
      vmPopTryFrame(vm, fiber);
      continue;
    }

    // The finally block already completed (TRY_PHASE_DONE, or a catch handler
    // reached after it). Never run it twice. A return, or a break/continue
    // whose target leaves this construct, discards the frame so enclosing
    // tries can still intercept. A break/continue that resumes inside the
    // body keeps the frame alive for its TRY_END and needs no new finally.
    if (tf->finally_ran) {
      bool leaves = !vmTryTargetInside(tf, target);
      if (leaves) {
        closeUpvalues(fiber, tf->sp);
        vmPopTryFrame(vm, fiber);
        continue;
      }
      return false;
    }

    tf->pending = type;
    tf->pending_value = value;
    tf->pending_ip = target;
    tf->pending_sp = fiber->sp;
    tf->phase = TRY_PHASE_FINALLY;

    if (tf->finally_ip != NULL) {
      tf->finally_ran = true;
      *ip_out = tf->finally_ip;
      return true;
    }

    // No finally here: discard this frame and let an outer try see the pending
    // completion as well.
    vmPopTryFrame(vm, fiber);
  }
  return false;
}

// Attempt to handle the exception currently set on the fiber. On success the
// execution state ([fiber], [frame], [ip]) is rewound to a catch handler or a
// finally block and true is returned. On failure the error is left untouched so
// the caller can report it and abort.
static bool vmTryHandleError(VM* vm, Fiber** fiber_ptr, CallFrame** frame_ptr,
                             const uint8_t** ip_ptr) {
  Fiber* fiber = *fiber_ptr;
  // Fatal interpreter failures are never routed through catch handlers. The
  // explicit flag is authoritative; the null exception is kept as a redundant
  // invariant so a corrupted error state cannot become catchable either.
  if (fiber->fatal_error || IS_NULL(fiber->exception))
    return false;

  String* err = fiber->error;
  Var exc = fiber->exception;
  Class* exc_cls = IS_OBJ_TYPE(exc, OBJ_INST) ? ((Instance*) AS_OBJ(exc))->cls : NULL;

  while (fiber->try_stack != NULL) {
    TryFrame* tf = fiber->try_stack;

    // An exception raised inside finally supersedes that try frame's pending
    // completion; discard it and keep looking outwards.
    if (tf->phase == TRY_PHASE_FINALLY) {
      closeUpvalues(fiber, tf->sp);
      vmPopTryFrame(vm, fiber);
      continue;
    }

    // Discard frames whose owning call frame has already been popped.
    if (tf->frame_index >= fiber->frame_count) {
      vmPopTryFrame(vm, fiber);
      continue;
    }

    // Unwind call frames below the one that opened the try. Close their
    // upvalues first, like the normal RETURN path does, so no upvalue is left
    // pointing into a stack slot that will be reused.
    while (fiber->frame_count - 1 > tf->frame_index) {
      CallFrame* dead = &fiber->frames[fiber->frame_count - 1];
      closeUpvalues(fiber, dead->rbp + 1);
      fiber->frame_count--;
    }
    closeUpvalues(fiber, tf->sp);
    fiber->sp = tf->sp;

    CallFrame* frame = &fiber->frames[tf->frame_index];
    *frame_ptr = frame;
    // Native functions read 'this' from the fiber, so it must follow the
    // frame we are unwinding to (the callee's 'this' may still be there).
    fiber->thiz = frame->thiz;
    // The return slot still points into the deepest (now discarded) call.
    // Restore it to the frame we resume so a later return writes to a live
    // stack slot instead of tripping the corrupted-pointer guard.
    fiber->ret = frame->rbp;

    // Only handlers of a try that is still executing its protected body are
    // eligible. An exception raised inside a catch handler must not be caught
    // by a sibling handler of the same try (Python semantics); only that
    // try's finally block still runs before the exception propagates.
    bool match_allowed = (tf->phase == TRY_PHASE_BODY
                          || tf->phase == TRY_PHASE_DONE);
    bool matched = false;
    if (match_allowed) {
      for (int i = 0; i < tf->catch_count; i++) {
        Var cls_var = tf->catch_classes[i];
        if (!IS_OBJ_TYPE(cls_var, OBJ_CLASS) || exc_cls == NULL)
          continue;
        if (exceptionClassMatches(exc_cls, (Class*) AS_OBJ(cls_var))) {
          fiber->error = NULL;
          tf->phase = TRY_PHASE_HANDLER;
          // Remember the exception that selected this handler so an exception
          // raised while handling it gets the original as __context__.
          tf->pending_value = exc;
          tf->pending_error = err;
          *ip_ptr = tf->handler_ips[i];
          frame->ip = *ip_ptr;
          matched = true;
          break;
        }
      }
    }
    if (matched)
      return true;

    fiber->error = NULL;
    if (tf->finally_ip != NULL && !tf->finally_ran) {
      // Remember the exception so END_FINALLY can resume propagating it.
      tf->phase = TRY_PHASE_FINALLY;
      tf->finally_ran = true;
      tf->pending = PENDING_EXCEPTION;
      tf->pending_value = exc;
      tf->pending_error = err;
      *ip_ptr = tf->finally_ip;
      frame->ip = *ip_ptr;
      fiber->exception = VAR_NULL;
      return true;
    }
    // The finally already ran (a break/continue resumed a target inside the
    // body). Propagate outwards without re-entering it. If a handler above
    // matched, TRY_END sees finally_ran and skips the finally as well.

    // No matching handler and no finally: keep the error for an outer try or
    // for the final abort, then continue searching outwards.
    fiber->error = err;
    vmPopTryFrame(vm, fiber);
  }

  return false;
}

// Fast numeric check for VM hot paths.
static inline bool vmIsNumeric(Var v, double* out) {
  if (IS_NUM(v)) {
    *out = AS_NUM(v);
    return true;
  }
  if (IS_INT(v)) {
    *out = (double) AS_INT(v);
    return true;
  }
  return false;
}

/******************************************************************************
 * RUNTIME                                                                    *
 *****************************************************************************/

Result vmRunFiber(VM* vm, Fiber* fiber_) {
  // Set the fiber as the VM's current fiber (another root object) to prevent
  // it from garbage collection and get the reference from native functions.
  // If this is being called when running another fiber, that'll be garbage
  // collected, if protected with vmPushTempRef() by the caller otherwise.
  vm->fiber = fiber_;

  ASSERT(fiber_->state == FIBER_NEW || fiber_->state == FIBER_YIELDED, OOPS);
  fiber_->state = FIBER_RUNNING;

  // The instruction pointer.
  // These used to be declared `register`, but exception unwinding needs to
  // update the execution state through pointers.
  const uint8_t* ip;

  Var* rbp;         //< Stack base pointer register.
  Var* thiz;        //< Points to the this in the current call frame.
  CallFrame* frame; //< Current call frame.
  Module* module;   //< Currently executing module.
  Fiber* fiber = fiber_;

#if DEBUG
#define PUSH(value) \
  do { \
    ASSERT(fiber->sp < (fiber->stack + ((intptr_t) fiber->stack_size - 1)), OOPS); \
    (*fiber->sp++ = (value)); \
  } while (false)
#else
#define PUSH(value) (*fiber->sp++ = (value))
#endif

#define POP() (*(--fiber->sp))
#define DROP() (--fiber->sp)
#define PEEK(off) (*(fiber->sp + (off)))
#define READ_BYTE() (*ip++)
#define READ_SHORT() (ip += 2, (uint16_t) ((ip[-2] << 8) | ip[-1]))

// Switch back to the caller of the current fiber, will be called when we're
// done with the fiber or aborting it for runtime errors.
#define FIBER_SWITCH_BACK() \
  do { \
    Fiber* caller = fiber->caller; \
    ASSERT(caller == NULL || caller->state == FIBER_RUNNING, OOPS); \
    fiber->state = FIBER_DONE; \
    fiber->caller = NULL; \
    fiber = caller; \
    vm->fiber = fiber; \
  } while (false)

// If a catchable exception is pending, hand it to the innermost try frame and
// resume execution there. Otherwise report the error and abort as before.
#define HANDLE_OR_ABORT_ERROR() \
  do { \
    if (vmTryHandleError(vm, &fiber, &frame, &ip)) { \
      UPDATE_FRAME(); \
      LOAD_FRAME(); \
      DISPATCH(); \
    } \
    UPDATE_FRAME(); \
    /* Nested fibers hand their error to vmCallMethod(), which republishes it \
       on the caller fiber. Reporting here would duplicate the diagnostic. */ \
    if (fiber->native == NULL) \
      vmReportError(vm); \
    FIBER_SWITCH_BACK(); \
    return RESULT_RUNTIME_ERROR; \
  } while (false)

// Check if any runtime error exists and if so tries to unwind to a handler or
// returns RESULT_RUNTIME_ERROR.
#define CHECK_ERROR() \
  do { \
    if (VM_HAS_ERROR(vm)) { \
      HANDLE_OR_ABORT_ERROR(); \
    } \
  } while (false)

// [err_msg] must be of type String.
#define RUNTIME_ERROR(err_msg) \
  do { \
    VM_SET_ERROR(vm, err_msg); \
    HANDLE_OR_ABORT_ERROR(); \
  } while (false)

// For corrupted VM state / impossible bytecode invariants. These are reported
// as fatal interpreter failures and are deliberately never catchable by script
// code, so a broken VM cannot be disguised as an ordinary RuntimeError.
#define FATAL_ERROR(err_msg) \
  do { \
    VM_SET_FATAL_ERROR(vm, err_msg); \
    UPDATE_FRAME(); \
    if (fiber->native == NULL) \
      vmReportError(vm); \
    FIBER_SWITCH_BACK(); \
    return RESULT_RUNTIME_ERROR; \
  } while (false)

// Load the last call frame to vm's execution variables to resume/run the
// function.
#define LOAD_FRAME() \
  do { \
    frame = &fiber->frames[fiber->frame_count - 1]; \
    ip = frame->ip; \
    rbp = frame->rbp; \
    thiz = &frame->thiz; \
    module = frame->closure->fn->owner; \
  } while (false)

// Update the frame's execution variables before pushing another call frame.
#define UPDATE_FRAME() frame->ip = ip

#ifdef OPCODE
#error "OPCODE" should not be deifined here.
#endif

#if (defined(__GNUC__) || defined(__clang__)) && !defined(NO_COMPUTED_GOTO)
#define USE_COMPUTED_GOTO 1
#else
#define USE_COMPUTED_GOTO 0
#endif

  Opcode instruction;

#if USE_COMPUTED_GOTO
#define OPCODE(CODE) L_##CODE
#define DISPATCH() \
  do { \
    instruction = (Opcode) READ_BYTE(); \
    goto* dispatch_table[instruction]; \
  } while (false)
#else
#define OPCODE(CODE) case OP_##CODE
#define DISPATCH() goto L_vm_main_loop
#endif

  // Load the fiber's top call frame to the vm's execution variables.
  LOAD_FRAME();

L_vm_main_loop:
  // This NO_OP is required since Labels can only be followed by statements
  // and, declarations are not statements, If the macro DUMP_STACK isn't
  // defined, the next line become a declaration (Opcode instruction;).
  NO_OP;

#define _DUMP_STACK() \
  do { \
    system("clear"); \
    dumpGlobalValues(vm); \
    dumpStackFrame(vm); \
    DEBUG_BREAK(); \
  } while (false)

#if DUMP_STACK && defined(DEBUG)
  _DUMP_STACK();
#endif
#undef _DUMP_STACK

#if USE_COMPUTED_GOTO
#undef OPCODE
#define OPCODE(name, params, stack) &&L_##name,
  static void* dispatch_table[] = {
#include "../shared/saynaa_opcodes.h"
  };
#undef OPCODE
#define OPCODE(CODE) L_##CODE
  DISPATCH();
#else
  switch (instruction = (Opcode) READ_BYTE()) {
#endif
  OPCODE(PUSH_CONSTANT) : {
    uint16_t index = READ_SHORT();
    ASSERT_INDEX(index, module->context->constants.count);
    PUSH(module->context->constants.data[index]);
    DISPATCH();
  }

  OPCODE(PUSH_NULL) : PUSH(VAR_NULL);
  DISPATCH();

  OPCODE(PUSH_0) : PUSH(VAR_NUM(0));
  DISPATCH();

  OPCODE(PUSH_TRUE) : PUSH(VAR_TRUE);
  DISPATCH();

  OPCODE(PUSH_FALSE) : PUSH(VAR_FALSE);
  DISPATCH();

  OPCODE(SWAP) : {
    Var tmp = *(fiber->sp - 1);
    *(fiber->sp - 1) = *(fiber->sp - 2);
    *(fiber->sp - 2) = tmp;
    DISPATCH();
  }

  OPCODE(DUP) : {
    PUSH(*(fiber->sp - 1));
    DISPATCH();
  }

  OPCODE(PUSH_LIST) : {
    List* list = newList(vm, (uint32_t) READ_SHORT());
    PUSH(VAR_OBJ(list));
    DISPATCH();
  }

  OPCODE(PUSH_MAP) : {
    Map* map = newMap(vm);
    PUSH(VAR_OBJ(map));
    DISPATCH();
  }

  OPCODE(PUSH_THIS) : {
    PUSH(*thiz);
    DISPATCH();
  }

  OPCODE(LIST_APPEND) : {
    Var elem = PEEK(-1); // Don't pop yet, we need the reference for gc.
    Var list = PEEK(-2);
    ASSERT(IS_OBJ_TYPE(list, OBJ_LIST), OOPS);
    VarBufferWrite(&((List*) AS_OBJ(list))->elements, vm, elem);
    DROP(); // elem
    DISPATCH();
  }

  OPCODE(MAP_INSERT) : {
    Var value = PEEK(-1); // Don't pop yet, we need the reference for gc.
    Var key = PEEK(-2);   // Don't pop yet, we need the reference for gc.
    Var on = PEEK(-3);

    ASSERT(IS_OBJ_TYPE(on, OBJ_MAP), OOPS);

    if (IS_OBJ(key) && !isObjectHashable(AS_OBJ(key)->type)) {
      vmRaiseTypeErrorString(
          vm, stringFormat(vm, "$ type is not hashable.", varTypeName(key)));
      CHECK_ERROR();
    }
    mapSet(vm, (Map*) AS_OBJ(on), key, value);

    DROP(); // value
    DROP(); // key

    DISPATCH();
  }

  OPCODE(MAP_APPEND) : {
    Var value = PEEK(-1); // Don't pop yet, we need the reference for gc.
    Var on = PEEK(-2);

    ASSERT(IS_OBJ_TYPE(on, OBJ_MAP), OOPS);

    Map* map = (Map*) AS_OBJ(on);
    Var key = VAR_NUM((double) map->next_index);
    mapSet(vm, map, key, value);

    DROP(); // value

    DISPATCH();
  }

  OPCODE(PUSH_LOCAL_0) :
      OPCODE(PUSH_LOCAL_1) :
      OPCODE(PUSH_LOCAL_2) :
      OPCODE(PUSH_LOCAL_3) :
      OPCODE(PUSH_LOCAL_4) :
      OPCODE(PUSH_LOCAL_5) :
      OPCODE(PUSH_LOCAL_6) : OPCODE(PUSH_LOCAL_7) : OPCODE(PUSH_LOCAL_8) : {
    int index = (int) (instruction - OP_PUSH_LOCAL_0);
    PUSH(rbp[index + 1]); // +1: rbp[0] is return value.
    DISPATCH();
  }
  OPCODE(PUSH_LOCAL_N) : {
    uint16_t index = READ_SHORT();
    PUSH(rbp[index + 1]); // +1: rbp[0] is return value.
    DISPATCH();
  }

  OPCODE(STORE_LOCAL_0) :
      OPCODE(STORE_LOCAL_1) :
      OPCODE(STORE_LOCAL_2) :
      OPCODE(STORE_LOCAL_3) :
      OPCODE(STORE_LOCAL_4) :
      OPCODE(STORE_LOCAL_5) :
      OPCODE(STORE_LOCAL_6) : OPCODE(STORE_LOCAL_7) : OPCODE(STORE_LOCAL_8) : {
    int index = (int) (instruction - OP_STORE_LOCAL_0);
    rbp[index + 1] = PEEK(-1); // +1: rbp[0] is return value.
    DISPATCH();
  }
  OPCODE(STORE_LOCAL_N) : {
    uint16_t index = READ_SHORT();
    rbp[index + 1] = PEEK(-1); // +1: rbp[0] is return value.
    DISPATCH();
  }

  OPCODE(PUSH_GLOBAL) : {
    uint16_t index = READ_SHORT();
    ASSERT_INDEX(index, module->context->globals.count);
    PUSH(module->context->globals.data[index]);
    DISPATCH();
  }

  OPCODE(PUSH_GLOBAL_NAME) : {
    uint16_t name_index = READ_SHORT();
    String* name = moduleGetStringAt(module, (int) name_index);
    if (name == NULL) {
      FATAL_ERROR(stringFormat(vm, "Invalid global name in module data."));
    }

    int g_index = moduleGetGlobalIndexByName(vm, module, name);
    if (g_index == -1) {
      int missing_index = moduleGetGlobalIndex(module, LITS__missing,
                                               (uint32_t) strlen(LITS__missing));
      if (missing_index != -1) {
        Var missing = module->context->globals.data[missing_index];
        if (IS_OBJ_TYPE(missing, OBJ_CLOSURE)) {
          Var args[1] = {VAR_OBJ(name)};
          Var result = VAR_NULL;
          Result call_result = vmCallFunction(vm, (Closure*) AS_OBJ(missing), 1,
                                              args, &result);
          if (call_result != RESULT_SUCCESS) {
            CHECK_ERROR();
          }
          if (!IS_NULL(result) && !IS_UNDEF(result)) {
            PUSH(result);
            DISPATCH();
          }
        }
      }

      vmRaiseBuiltinErrorString(vm, vNameError,
                                stringFormat(vm, "Name '@' is not defined.", name));
      HANDLE_OR_ABORT_ERROR();
    }

    PUSH(module->context->globals.data[g_index]);
    DISPATCH();
  }

  OPCODE(STORE_GLOBAL) : {
    uint16_t index = READ_SHORT();
    ASSERT_INDEX(index, module->context->globals.count);
    module->context->globals.data[index] = PEEK(-1);
    DISPATCH();
  }

  OPCODE(STORE_GLOBAL_NAME) : {
    uint16_t name_index = READ_SHORT();
    String* name = moduleGetStringAt(module, (int) name_index);
    if (name == NULL) {
      FATAL_ERROR(stringFormat(vm, "Invalid global name in module data."));
    }
    moduleSetGlobalByName(vm, module, name, PEEK(-1));
    DISPATCH();
  }

  OPCODE(PUSH_BUILTIN_FN) : {
    uint8_t index = READ_BYTE();
    ASSERT_INDEX(index, vm->builtins_count);
    Closure* closure = vm->builtins_funcs[index];
    PUSH(VAR_OBJ(closure));
    DISPATCH();
  }

  OPCODE(PUSH_BUILTIN_TY) : {
    uint8_t index = READ_BYTE();
    ASSERT_INDEX(index, vINSTANCE);
    Class* cls = vm->builtin_classes[index];
    PUSH(VAR_OBJ(cls));
    DISPATCH();
  }

  OPCODE(PUSH_BUILTIN_EXC) : {
    uint8_t index = READ_BYTE();
    ASSERT_INDEX(index, vBUILTIN_EXCEPTION_COUNT);
    Class* cls = vm->builtin_exceptions[index];
    PUSH(VAR_OBJ(cls));
    DISPATCH();
  }

  OPCODE(PUSH_UPVALUE) : {
    uint16_t index = READ_SHORT();
    PUSH(*(frame->closure->upvalues[index]->ptr));
    DISPATCH();
  }

  OPCODE(STORE_UPVALUE) : {
    uint16_t index = READ_SHORT();
    *(frame->closure->upvalues[index]->ptr) = PEEK(-1);
    DISPATCH();
  }

  OPCODE(PUSH_CLOSURE) : {
    uint16_t index = READ_SHORT();
    ASSERT_INDEX(index, module->context->constants.count);
    ASSERT(IS_OBJ_TYPE(module->context->constants.data[index], OBJ_FUNC), OOPS);
    Function* fn = (Function*) AS_OBJ(module->context->constants.data[index]);

    Closure* closure = newClosure(vm, fn);
    vmPushTempRef(vm, &closure->_super); // closure.

    // Capture the vaupes.
    for (int i = 0; i < fn->upvalue_count; i++) {
      uint8_t is_immediate = READ_BYTE();
      uint16_t idx = READ_SHORT();

      if (is_immediate) {
        // rbp[0] is the return value, rbp + 1 is the first local and so on.
        closure->upvalues[i] = captureUpvalue(vm, fiber, (rbp + 1 + idx));
      } else {
        // The upvalue is already captured by the current function, reuse it.
        closure->upvalues[i] = frame->closure->upvalues[idx];
      }
    }

    PUSH(VAR_OBJ(closure));
    vmPopTempRef(vm); // closure.

    DISPATCH();
  }

  OPCODE(CREATE_CLASS) : {
    Var cls = POP();
    if (!IS_OBJ_TYPE(cls, OBJ_CLASS)) {
      vmRaiseTypeError(vm, "Cannot inherit a non class object.");
      CHECK_ERROR();
    }

    Class* base = (Class*) AS_OBJ(cls);

    // All Builtin type class except for Object are "final" ie. cannot
    // be inherited from.
    if (base->class_of != vINSTANCE && base->class_of != vOBJECT) {
      vmRaiseTypeErrorString(vm, stringFormat(vm, "$ type cannot be inherited.",
                                              getVarTypeName(base->class_of)));
      CHECK_ERROR();
    }

    uint16_t index = READ_SHORT();
    ASSERT_INDEX(index, module->context->constants.count);
    ASSERT(IS_OBJ_TYPE(module->context->constants.data[index], OBJ_CLASS), OOPS);

    Class* drived = (Class*) AS_OBJ(module->context->constants.data[index]);
    drived->super_class = base;

    // Exception status is class metadata inherited through the real class
    // hierarchy. A class name never grants exception semantics: a user defined
    // root must inherit the registered BaseException class explicitly.
    drived->is_exception = base != NULL && base->is_exception;

    PUSH(VAR_OBJ(drived));
    DISPATCH();
  }

  OPCODE(BIND_METHOD) : {
    ASSERT(IS_OBJ_TYPE(PEEK(-1), OBJ_CLOSURE), OOPS);
    ASSERT(IS_OBJ_TYPE(PEEK(-2), OBJ_CLASS), OOPS);

    Closure* method = (Closure*) AS_OBJ(PEEK(-1));
    Class* cls = (Class*) AS_OBJ(PEEK(-2));

    bindMethod(vm, cls, method);

    DROP();
    DISPATCH();
  }

  OPCODE(CLOSE_UPVALUE) : {
    closeUpvalues(fiber, fiber->sp - 1);
    DROP();
    DISPATCH();
  }

  OPCODE(POP) : DROP();
  DISPATCH();

  OPCODE(IMPORT_WILDCARD) : {
    uint16_t index = READ_SHORT();
    String* import_path = moduleGetStringAt(module, (int) index);
    ASSERT(import_path != NULL, OOPS);

    String* current_path = module->path;
    // In REPL or some contexts, current_path might be NULL.
    // Default to "." if NULL.
    const char* base_path = (current_path != NULL) ? current_path->data : ".";

    char search_path[MAX_PATH_LEN];

    // Convert import path to a filesystem path for directory walking only.
    // Keep `import_path` unchanged so custom searchers still receive
    // the original dotted module path.
    char import_path_fs[MAX_PATH_LEN];
    wildcardImportToFsPath(import_path, import_path_fs, sizeof(import_path_fs));

    utilResolvePath(search_path, MAX_PATH_LEN, base_path, import_path_fs);

    VarBuffer modules;
    VarBufferInit(&modules);

    WildcardImportRuntimeData data;
    data.vm = vm;
    data.base_ptr = import_path;
    data.current_ptr = current_path; // Keep as is, vmImportModule handles NULL?
    data.modules = &modules;
    data.target_module = module;

    // Update frame before external call to ensure IP is saved (for GC safety).
    UPDATE_FRAME();

    bool success = utilWalkDirectory(search_path, SAYNAA_FILE_EXT,
                                     wildcardRuntimeCallback, &data);
    if (!success) {
      // Not a directory? Try single module import.
      // Pass the ORIGINAL import path (e.g. "path.to.module"), NOT proper path.
      Var imported = vmImportModule(vm, current_path, import_path);
      if (IS_OBJ_TYPE(imported, OBJ_MODULE)) {
        VarBufferWrite(&modules, vm, imported);
      } else {
        // If failed, an error is already set by vmImportModule.
        // We should bail out to report it.
        CHECK_ERROR();
      }
    }

    // 1. Check for uninitialized modules and run them ONE BY ONE.
    // This uses a "rewind and retry" strategy to handle recursion and stack safely.
    for (int i = 0; i < modules.count; i++) {
      Module* imported = (Module*) AS_OBJ(modules.data[i]);
      if (!imported->initialized) {
        imported->initialized = true;
        ASSERT(imported->body != NULL, OOPS);

        // Push the module to reserve a slot for the return value.
        PUSH(VAR_OBJ(imported));
        fiber->ret = fiber->sp - 1;

        pushCallFrame(vm, imported->body);

        // Rewind IP of the current frame so we execute this IMPORT_WILDCARD instruction
        // again when the module returns.
        // 3 bytes = 1 (OP_IMPORT_WILDCARD) + 2 (SHORT index)
        frame->ip -= 3;

        // Load the new frame and run it.
        LOAD_FRAME();
        CHECK_ERROR();

        VarBufferClear(&modules, vm);
        DISPATCH();
        // The VM will now execute the imported module.
        // When it returns, it will resume THIS frame at the rewound IP.
      }
    }

    // 2. If we reach here, all modules are initialized. Now import their symbols.
    for (int i = 0; i < modules.count; i++) {
      Module* imported = (Module*) AS_OBJ(modules.data[i]);

      // Copy public globals from imported module to current module
      for (uint32_t j = 0; j < imported->context->global_names.count; j++) {
        uint32_t name_idx = imported->context->global_names.data[j];
        ASSERT(name_idx < imported->context->constants.count, OOPS);

        String* name = moduleGetStringAt(imported, (int) name_idx);
        if (name == NULL) {
          continue;
        }

        // Skip internal/private names (starting with @ or _)
        if (name->length > 0 && (name->data[0] == '@' || name->data[0] == '_')) {
          continue;
        }

        // Re-fetch the global value from the module's globals buffer
        // Note: The index in 'globals' matches the index in 'global_names' (j)
        Var value = imported->context->globals.data[j];
        moduleSetGlobal(vm, module, name->data, name->length, value);
      }
    }

    // Reload frame (just in case)
    LOAD_FRAME();

    VarBufferClear(&modules, vm);
    DISPATCH();
  }

  OPCODE(IMPORT) : {
    uint16_t index = READ_SHORT();
    String* name = moduleGetStringAt(module, (int) index);
    if (name == NULL) {
      FATAL_ERROR(stringFormat(vm, "Invalid import name in module data."));
    }

    // Regular import bytecode is followed by STORE_GLOBAL for the imported
    // symbol. For handled imports (true), we bind from that target global slot.
    bool has_target_global = false;
    uint16_t target_global_index = 0;
    if ((Opcode) (*ip) == OP_STORE_GLOBAL) {
      target_global_index = (uint16_t) ((ip[1] << 8) | ip[2]);
      ASSERT_INDEX(target_global_index, module->context->globals.count);
      has_target_global = true;
    }

    Var _imported = vmImportModule(vm, module->path, name);
    CHECK_ERROR();

    // If a searcher returned true, it means "handled".
    // In this mode, true is only a sentinel and import value is read from
    // the target global slot (supports null values set by define()).
    if (IS_BOOL(_imported) && AS_BOOL(_imported) == true) {
      if (!has_target_global && (Opcode) (*ip) != OP_STORE_GLOBAL_NAME) {
        FATAL_ERROR(stringFormat(vm,
                                  "Invalid import instruction state for '@': "
                                  "missing STORE_GLOBAL target.",
                                  name));
      }

      if ((Opcode) (*ip) == OP_STORE_GLOBAL) {
        _imported = module->context->globals.data[target_global_index];

      } else if ((Opcode) (*ip) == OP_STORE_GLOBAL_NAME) {
        uint16_t name_index = (uint16_t) ((ip[1] << 8) | ip[2]);
        String* gname = moduleGetStringAt(module, (int) name_index);

        if (gname == NULL) {
          FATAL_ERROR(
              stringFormat(vm, "Invalid import target name in module data."));
        }

        int g_index = moduleGetGlobalIndexByName(vm, module, gname);
        if (g_index == -1) {
          _imported = VAR_NULL;
        } else {
          _imported = module->context->globals.data[g_index];
        }
      }
      // Skip the STORE_GLOBAL or STORE_GLOBAL_NAME instruction, since we already handled it.
      // ip += 3; // Skip the STORE_GLOBAL or STORE_GLOBAL_NAME instruction.
    }

    // NOTE: _imported could be any value (module, class, function or just true).
    PUSH(_imported);

    if (IS_OBJ_TYPE(_imported, OBJ_MODULE)) {
      Module* imported = (Module*) AS_OBJ(_imported);
      if (!imported->initialized) {
        imported->initialized = true;

        ASSERT(imported->body != NULL, OOPS);

        UPDATE_FRAME(); //< Update the current frame's ip.

        // Note that we're setting the main function's return address to the
        // module itself (for every other function we'll push a null at the
        // rbp before calling them and it'll be returned without modified if
        // the function doesn't returned anything). Also We can't return from
        // the body of the module, so the main function will return what's at
        // the rbp without modifying it. So at the end of the main function
        // the stack top would be the module itself.
        fiber->ret = fiber->sp - 1;
        pushCallFrame(vm, imported->body);

        LOAD_FRAME();  //< Load the top frame to vm's execution variables.
        CHECK_ERROR(); //< Stack overflow.
      }
    }

    DISPATCH();
  }

  {
    uint8_t argc;
    Var callable;
    const Closure* closure;

    uint16_t index; //< To get the method name.
    String* name;   //< The method name.

    OPCODE(SUPER_CALL) : argc = READ_BYTE();
    fiber->ret = (fiber->sp - argc - 1);
    fiber->thiz = *fiber->ret; //< This for the next call.
    index = READ_SHORT();
    name = moduleGetStringAt(module, (int) index);
    Closure* super_method = getSuperMethod(vm, fiber->thiz, name);
    CHECK_ERROR(); // Will return if super_method is NULL.
    callable = VAR_OBJ(super_method);
    goto L_do_call;

    OPCODE(METHOD_CALL) : {
      const uint8_t* call_site = ip - 1;
      argc = READ_BYTE();
      fiber->ret = (fiber->sp - argc - 1);
      fiber->thiz = *fiber->ret; //< This for the next call.

      index = READ_SHORT();
      name = moduleGetStringAt(module, (int) index);

      Class* recv_cls = getClass(vm, fiber->thiz);
      VMMethodInlineCacheEntry* mic = vmMethodInlineCacheAt(vm, call_site);
      if (mic->site == call_site && mic->epoch == vm->inline_cache_epoch
          && mic->cls == recv_cls && mic->name == name && mic->method != NULL) {
        callable = VAR_OBJ(mic->method);
        goto L_do_call;
      }

      Closure* resolved_method = NULL;
      if (hasMethod(vm, fiber->thiz, name, &resolved_method)) {
        callable = VAR_OBJ(resolved_method);

        mic->site = call_site;
        mic->epoch = vm->inline_cache_epoch;
        mic->cls = recv_cls;
        mic->name = name;
        mic->method = resolved_method;
        goto L_do_call;
      }

      callable = varGetAttrib(vm, fiber->thiz, name, false, true);
      CHECK_ERROR();
      goto L_do_call;
    }

    OPCODE(CALL) : OPCODE(TAIL_CALL) : {
      argc = READ_BYTE();
      fiber->ret = fiber->sp - argc - 1;
      callable = *fiber->ret;
    }

  L_do_call:
    // Raw functions cannot be on the stack, since they're not first
    // class citizens.
    ASSERT(!IS_OBJ_TYPE(callable, OBJ_FUNC), OOPS);

    *(fiber->ret) = VAR_NULL; //< Set the return value to null.

    if (IS_OBJ_TYPE(callable, OBJ_CLOSURE)) {
      closure = (const Closure*) AS_OBJ(callable);

    } else if (IS_OBJ_TYPE(callable, OBJ_METHOD_BIND)) {
      const MethodBind* mb = (const MethodBind*) AS_OBJ(callable);
      /*if (IS_UNDEF(mb->instance)) {
        RUNTIME_ERROR(newString(vm, "Cannot call an unbound
      method.")); CHECK_ERROR();
      }*/
      fiber->thiz = mb->instance;
      closure = mb->method;

    } else if (IS_OBJ_TYPE(callable, OBJ_CLASS)) {
      Class* cls = (Class*) AS_OBJ(callable);

      Closure* new_method = getMagicMethod(cls, METHOD_NEW);
      if (new_method != NULL) {
        Var new_instance = VAR_NULL;
        Result new_result = vmCallMethod(vm, VAR_OBJ(cls), new_method, argc,
                                         fiber->ret + 1, &new_instance);
        if (new_result != RESULT_SUCCESS) {
          CHECK_ERROR();
        }

        if (IS_NULL(new_instance) || IS_UNDEF(new_instance)) {
          // Fall back to default allocation and call _init.
          fiber->thiz = preConstructThis(vm, cls);
          CHECK_ERROR();
          *fiber->ret = fiber->thiz;
          closure = (const Closure*) getMagicMethod(cls, METHOD_INIT);
          if (closure == NULL) {
            if (argc != 0) {
              String* msg = stringFormat(vm,
                                         "Expected exactly 0 argument(s) "
                                         "for constructor $.",
                                         cls->name->data);
              vmRaiseTypeErrorString(vm, msg);
              CHECK_ERROR();
            }
            fiber->thiz = VAR_UNDEFINED;
            DISPATCH();
          }

        } else {
          *fiber->ret = new_instance;
          fiber->thiz = new_instance;

          closure = (const Closure*) getMagicMethod(cls, METHOD_INIT);
          if (closure == NULL || !IS_OBJ_TYPE(new_instance, OBJ_INST)) {
            fiber->sp = fiber->ret + 1; // Pop args, leave return value.
            fiber->thiz = VAR_UNDEFINED;
            DISPATCH();
          }
        }

      } else {
        // Allocate / create a new this before calling constructor on it.
        fiber->thiz = preConstructThis(vm, cls);
        CHECK_ERROR();

        // Note:
        // For instance the constructor will update this and return
        // the instance (which might not be necessary since we're
        // setting it here).
        *fiber->ret = fiber->thiz;

        closure = (const Closure*) getMagicMethod(cls, METHOD_INIT);

        // No constructor is defined on the class. Just return thiz.
        if (closure == NULL) {
          if (argc != 0) {
            String* msg = stringFormat(vm,
                                       "Expected exactly 0 argument(s) "
                                       "for constructor $.",
                                       cls->name->data);
            vmRaiseTypeErrorString(vm, msg);
              CHECK_ERROR();
          }

          fiber->thiz = VAR_UNDEFINED;
          DISPATCH();
        }
      }

    } else {
      closure = NULL;

      // try to call a "callable instance" via "_call".
      if (IS_OBJ_TYPE(callable, OBJ_INST)) {
        Instance* inst = (Instance*) AS_OBJ(callable);
        closure = getMagicMethod(inst->cls, METHOD_CALL);
      }

      if (closure == NULL) {
        vmRaiseTypeErrorString(vm, stringFormat(vm, "$ '$'.",
                                              "Expected a callable to "
                                              "call, instead got",
                                              varTypeName(callable)));
        CHECK_ERROR();

      } else {
        fiber->thiz = callable;
      }
    }

    // If we reached here it's a valid callable.
    ASSERT(closure != NULL, OOPS);
    ASSERT(closure->_super.type == OBJ_CLOSURE, OOPS);

    // Current call semantics: extra arguments are dropped; missing ones become null.
    if (closure->fn->arity != -1) {
      if (argc > closure->fn->arity) { // adjust stack
        fiber->sp -= argc - closure->fn->arity;
      }
      while (closure->fn->arity > argc) {
        PUSH(VAR_NULL);
        argc++;
      }
    }

    if (closure->fn->is_native) {
      if (closure->fn->native == NULL) {
        FATAL_ERROR(stringFormat(vm, "Native function pointer of $ was NULL.",
                                  closure->fn->name));
      }

      // Update the current frame's ip.
      UPDATE_FRAME();

      closure->fn->native(vm); //< Call the native function.

      // Calling yield() will change vm->fiber to it's caller fiber, which
      // would be null if we're not running the function with a fiber.
      if (vm->fiber == NULL)
        return RESULT_SUCCESS;

      // Pop function arguments except for the return value.
      // Note that calling fiber_new() and yield() would change the
      // vm->fiber so we're using fiber.
      fiber->sp = fiber->ret + 1;

      // If the fiber has changed, Load the top frame to vm's
      // execution variables.
      if (vm->fiber != fiber) {
        fiber = vm->fiber;

        // A switched fiber must have at least one VM frame to resume.
        // Native-only fibers (frame_count == 0) cannot be resumed here.
        if (fiber == NULL || fiber->frame_count == 0) {
          RUNTIME_ERROR(newString(
              vm, "Cannot continue: switched fiber has no VM call frame. "
                  "Start it with fiber_run() before resuming."));
        }

        LOAD_FRAME();
      }

      CHECK_ERROR();

    } else {
      if (instruction == OP_TAIL_CALL) {
        reuseCallFrame(vm, closure);
        LOAD_FRAME(); //< Re-load the frame to vm's execution variables.

      } else {
        ASSERT((instruction == OP_CALL) || (instruction == OP_METHOD_CALL)
                   || (instruction == OP_SUPER_CALL),
               OOPS);

        UPDATE_FRAME(); //< Update the current frame's ip.
        pushCallFrame(vm, closure);
        LOAD_FRAME();  //< Load the top frame to vm's execution variables.
        CHECK_ERROR(); //< Stack overflow.
      }
    }

    DISPATCH();
  }

  OPCODE(ITER_TEST) : {
    Var seq = PEEK(-3);

    // Primitive types are not iterable.
    if (!IS_OBJ(seq)) {
      if (IS_NULL(seq)) {
        vmRaiseBuiltinError(vm, vTypeError, "Null is not iterable.");
        HANDLE_OR_ABORT_ERROR();
      } else if (IS_BOOL(seq)) {
        vmRaiseBuiltinError(vm, vTypeError, "Boolenan is not iterable.");
        HANDLE_OR_ABORT_ERROR();
      } else if (IS_NUM(seq)) {
        vmRaiseBuiltinError(vm, vTypeError, "Number is not iterable.");
        HANDLE_OR_ABORT_ERROR();
      } else {
        UNREACHABLE();
      }
    }

    DISPATCH();
  }

  OPCODE(ITER) : {
    Var* value = (fiber->sp - 1);
    Var* iterator = (fiber->sp - 2);
    Var seq = PEEK(-3);
    uint16_t jump_offset = READ_SHORT();

#define JUMP_ITER_EXIT() \
  do { \
    ip += jump_offset; \
    DISPATCH(); \
  } while (false)

    bool cont;
    if (IS_OBJ_TYPE(seq, OBJ_RANGE)) {
      Range* range = AS_RANGE(seq);
      double iter = IS_NULL(*iterator) ? 0 : AS_NUM(*iterator);
      double from = range->from;
      double to = range->to;
      if (from == to) {
        cont = false;
      } else {
        double current = (from <= to) ? from + iter : from - iter;
        if (current == to) {
          cont = false;
        } else {
          *value = VAR_NUM(current);
          *iterator = VAR_NUM(iter + 1);
          cont = true;
        }
      }
    } else {
      cont = varIterate(vm, seq, iterator, value);
      CHECK_ERROR();
    }

    if (!cont)
      JUMP_ITER_EXIT();
    DISPATCH();
  }

  OPCODE(JUMP) : {
    uint16_t offset = READ_SHORT();
    ip += offset;
    DISPATCH();
  }

  OPCODE(LOOP) : {
    uint16_t offset = READ_SHORT();
    ip -= offset;
    DISPATCH();
  }

  OPCODE(BREAK) : {
    uint16_t offset = READ_SHORT();
    const uint8_t* target = ip + offset;
    const uint8_t* resume_ip = NULL;
    if (vmInterceptControl(vm, fiber, PENDING_BREAK, VAR_NULL, target, &resume_ip)) {
      ip = resume_ip;
      frame->ip = ip;
      DISPATCH();
    }
    ip = target;
    DISPATCH();
  }

  OPCODE(CONTINUE) : {
    uint16_t offset = READ_SHORT();
    const uint8_t* target = ip - offset;
    const uint8_t* resume_ip = NULL;
    if (vmInterceptControl(vm, fiber, PENDING_CONTINUE, VAR_NULL, target, &resume_ip)) {
      ip = resume_ip;
      frame->ip = ip;
      DISPATCH();
    }
    ip = target;
    DISPATCH();
  }

  OPCODE(JUMP_IF) : {
    Var cond = POP();
    uint16_t offset = READ_SHORT();
    if (toBool(cond)) {
      ip += offset;
    }
    DISPATCH();
  }

  OPCODE(JUMP_IF_NOT) : {
    Var cond = POP();
    uint16_t offset = READ_SHORT();
    if (!toBool(cond)) {
      ip += offset;
    }
    DISPATCH();
  }

  OPCODE(OR) : {
    Var cond = PEEK(-1);
    uint16_t offset = READ_SHORT();
    if (toBool(cond)) {
      ip += offset;
    } else {
      DROP();
    }
    DISPATCH();
  }

  OPCODE(AND) : {
    Var cond = PEEK(-1);
    uint16_t offset = READ_SHORT();
    if (!toBool(cond)) {
      ip += offset;
    } else {
      DROP();
    }
    DISPATCH();
  }

  OPCODE(RETURN) : {
    // A return inside a try body (or catch handler) must run its finally first.
    {
      const uint8_t* resume_ip = NULL;
      if (vmInterceptControl(vm, fiber, PENDING_RETURN, PEEK(-1), NULL, &resume_ip)) {
        ip = resume_ip;
        frame->ip = ip;
        DISPATCH();
      }
    }

  L_do_return:
    // Close all the locals of the current frame.
    closeUpvalues(fiber, rbp + 1);

    // Set the return value.
    Var ret_value = POP();

    // Guard against corrupted return/base pointers to avoid native crashes.
    if (fiber->ret == NULL || fiber->stack == NULL || fiber->ret < fiber->stack
        || fiber->ret >= (fiber->stack + fiber->stack_size)) {
      FATAL_ERROR(newString(vm, "Invalid fiber return pointer state."));
    }

    // Pop the last frame, and if no more call frames, we're done with
    // the current fiber.
    if (--fiber->frame_count == 0) {
      // TODO: if we're evaluating an expression we need to set it's
      // value on the stack.
      // fiber->sp = fiber->stack; ??

      if (fiber->caller == NULL) {
        *fiber->ret = ret_value;
        return RESULT_SUCCESS;

      } else {
        FIBER_SWITCH_BACK();
        *fiber->ret = ret_value;
      }

    } else {
      Var* return_slot = rbp;
      if (return_slot == NULL || return_slot < fiber->stack
          || return_slot >= (fiber->stack + fiber->stack_size)) {
        // Fallback for rare stale frame-base states.
        return_slot = fiber->ret;
      }

      if (return_slot == NULL || return_slot < fiber->stack
          || return_slot >= (fiber->stack + fiber->stack_size)) {
        FATAL_ERROR(newString(vm, "Invalid frame base pointer state."));
      }

      *return_slot = ret_value;
      // Pop the params (locals should have popped at this point) and
      // update stack pointer.
      fiber->sp = return_slot + 1; // +1: return slot is returned value.
    }

    LOAD_FRAME();
    DISPATCH();
  }

  OPCODE(PUSH_TRY) : {
    uint8_t catch_count = READ_BYTE();

    // Unlike fixed width opcodes, PUSH_TRY carries a variable length table:
    // 1 catch count + 2 bytes per handler + finally + after offsets. Externally
    // supplied bytecode is untrusted, so validate the table against the
    // function's opcode bounds before reading it (ASSERT_INDEX is compiled out
    // in release builds and must not be the only guard).
    {
      const uint8_t* code = frame->closure->fn->fn->opcodes.data;
      uint32_t code_count = frame->closure->fn->fn->opcodes.count;
      uint32_t needed = 2u * (uint32_t) catch_count + 4u;
      if (code == NULL || ip < code || (uint32_t) (ip - code) > code_count
          || needed > code_count - (uint32_t) (ip - code)) {
        FATAL_ERROR(newString(vm, "Truncated PUSH_TRY operand table."));
      }
    }

    TryFrame* tf = (TryFrame*) vmRealloc(vm, NULL, 0, sizeof(TryFrame));
    memset(tf, 0, sizeof(TryFrame));
    tf->outer = fiber->try_stack;
    tf->frame_index = fiber->frame_count - 1;
    tf->sp = NULL; //< Set after the catch class values are popped.
    tf->rbp = rbp;
    tf->catch_count = catch_count;
    tf->phase = TRY_PHASE_BODY;
    tf->finally_ran = false;
    tf->pending = PENDING_NONE;
    tf->pending_value = VAR_NULL;

    if (catch_count > 0) {
      tf->catch_classes = (Var*) vmRealloc(vm, NULL, 0, (size_t) catch_count * sizeof(Var));
      tf->handler_ips = (const uint8_t**) vmRealloc(
          vm, NULL, 0, (size_t) catch_count * sizeof(const uint8_t*));
      memset(tf->catch_classes, 0, (size_t) catch_count * sizeof(Var));
    }

    // Make the frame reachable before reading the handler table (allocation
    // inside the table parsing would otherwise leave the classes unrooted).
    fiber->try_stack = tf;

    for (int i = 0; i < catch_count; i++) {
      uint16_t offset = READ_SHORT();
      const uint8_t* operand = ip - 2;
      tf->handler_ips[i] = operand + 2 + offset;
    }

    uint16_t finally_offset = READ_SHORT();
    const uint8_t* finally_operand = ip - 2;
    tf->finally_ip = (finally_offset == 0xffff)
                         ? NULL
                         : finally_operand + 2 + finally_offset;

    uint16_t after_offset = READ_SHORT();
    const uint8_t* after_operand = ip - 2;
    tf->after_ip = after_operand + 2 + after_offset;
    tf->start_ip = ip; //< First byte of the protected body.

    // The class expressions were evaluated before this opcode; pop them into
    // the frame in declaration order.
    for (int i = catch_count - 1; i >= 0; i--) {
      Var cls_var = POP();
      tf->catch_classes[i] = cls_var;
      if (!IS_OBJ_TYPE(cls_var, OBJ_CLASS)
          || !((Class*) AS_OBJ(cls_var))->is_exception) {
        // Invalid handler class: fail before the try is entered. Outer try
        // frames (if any) may still catch this as a TypeError.
        vmPopTryFrame(vm, fiber);
        vmRaiseBuiltinError(vm, vTypeError,
                            "catch expects a class deriving from BaseException.");
        CHECK_ERROR();
        DISPATCH();
      }
    }

    // Only now the stack is back at the level the compiler expects for the
    // try body and its handler locals.
    tf->sp = fiber->sp;

    DISPATCH();
  }

  OPCODE(PUSH_EXCEPTION) : {
    PUSH(fiber->exception);
    fiber->exception = VAR_NULL;
    DISPATCH();
  }

  OPCODE(TRY_END) : {
    uint16_t offset = READ_SHORT();
    const uint8_t* after = ip + offset;

    TryFrame* tf = fiber->try_stack;
    ASSERT(tf != NULL && tf->phase != TRY_PHASE_FINALLY, OOPS);
    ASSERT(tf->frame_index == fiber->frame_count - 1, OOPS);

    // A break/continue resumed a target inside the try body after its finally
    // already ran, or a catch handler was selected after that resume. Keep the
    // frame alive only long enough for TRY_END to skip the finished finally.
    if (tf->finally_ran) {
      const uint8_t* done_after = tf->after_ip;
      vmPopTryFrame(vm, fiber);
      ip = done_after;
      frame->ip = ip;
      DISPATCH();
    }

    if (tf->finally_ip != NULL) {
      tf->phase = TRY_PHASE_FINALLY;
      tf->finally_ran = true;
      tf->pending = PENDING_NONE;
      tf->pending_value = VAR_NULL;
      tf->pending_error = NULL;
      ip = tf->finally_ip;
      frame->ip = ip;
    } else {
      vmPopTryFrame(vm, fiber);
      ip = after;
    }
    DISPATCH();
  }

  OPCODE(END_FINALLY) : {
    TryFrame* tf = fiber->try_stack;
    ASSERT(tf != NULL && tf->phase == TRY_PHASE_FINALLY, OOPS);
    ASSERT(tf->frame_index == fiber->frame_count - 1, OOPS);

    PendingType type = tf->pending;
    Var value = tf->pending_value;
    String* pending_error = tf->pending_error;
    const uint8_t* target = tf->pending_ip;
    Var* pending_sp = tf->pending_sp;
    const uint8_t* after = tf->after_ip;

    // Break/continue targets can land back inside the try body. In that case
    // keep the frame in DONE phase so its TRY_END skips the finally we just
    // ran. When the target is past this try, the construct is fully exited and
    // the frame must be popped so enclosing tries can intercept.
    bool leaving_try = !vmTryTargetInside(tf, target);
    if ((type == PENDING_BREAK || type == PENDING_CONTINUE) && !leaving_try) {
      tf->phase = TRY_PHASE_DONE;
    } else {
      vmPopTryFrame(vm, fiber);
    }

    switch (type) {
      case PENDING_NONE:
        ip = after;
        frame->ip = ip;
        DISPATCH();

      case PENDING_EXCEPTION:
        fiber->exception = value;
        fiber->error = pending_error;
        HANDLE_OR_ABORT_ERROR();

      case PENDING_RETURN:
        fiber->sp = pending_sp;
        PUSH(value);
        {
          const uint8_t* resume_ip = NULL;
          if (vmInterceptControl(vm, fiber, PENDING_RETURN, value, NULL, &resume_ip)) {
            ip = resume_ip;
            frame->ip = ip;
            DISPATCH();
          }
        }
        goto L_do_return;

      case PENDING_BREAK:
      case PENDING_CONTINUE:
        fiber->sp = pending_sp;
        {
          // When the target is still inside the try body, this construct is
          // not fully exited, so an enclosing try's finally must not run yet.
          // Otherwise the frame was popped above and enclosing tries get a
          // chance to divert the completion to their own finally blocks.
          if (!leaving_try) {
            frame->ip = target;
            ip = target;
            DISPATCH();
          }
          const uint8_t* resume_ip = NULL;
          if (vmInterceptControl(vm, fiber, type, value, target, &resume_ip)) {
            ip = resume_ip;
            frame->ip = ip;
            DISPATCH();
          }
        }
        ip = target;
        frame->ip = ip;
        DISPATCH();
    }
    UNREACHABLE();
  }

  OPCODE(RAISE) : {
    Var exc = POP();
    if (!IS_OBJ_TYPE(exc, OBJ_INST)
        || !((Instance*) AS_OBJ(exc))->cls->is_exception) {
      vmRaiseBuiltinError(
          vm, vTypeError,
          "raise expects an instance of a class deriving from BaseException.");
      CHECK_ERROR();
      DISPATCH();
    }

    // Go through the common API so identity, implicit context, traceback and
    // GC rooting are handled in exactly one place.
    vmPushTempRef(vm, &((Instance*) AS_OBJ(exc))->_super); // exc.
    vmRaiseException(vm, exc);
    vmPopTempRef(vm); // exc.
    HANDLE_OR_ABORT_ERROR();
  }

  OPCODE(GET_ATTRIB) : {
    const uint8_t* attrib_site = ip - 1;
    Var on = PEEK(-1); // Don't pop yet, we need the reference for gc.
    String* name = moduleGetStringAt(module, READ_SHORT());
    ASSERT(name != NULL, OOPS);

    VMAttribInlineCacheEntry* aic = vmAttribInlineCacheAt(vm, attrib_site);
    Var value = VAR_UNDEFINED;
    bool cache_hit = false;

    if (aic->site == attrib_site && aic->epoch == vm->inline_cache_epoch && aic->name == name) {
      switch (aic->kind) {
        case VM_ATTRIB_IC_INST_INLINE:
          if (IS_OBJ_TYPE(on, OBJ_INST)) {
            Instance* inst = (Instance*) AS_OBJ(on);
            uint32_t slot = aic->slot_or_index;
            if (inst->cls == aic->receiver_cls && slot < inst->inline_attrib_count) {
              String* slot_name = inst->inline_attrib_names[slot];
              if (slot_name == name) {
                value = inst->inline_attrib_values[slot];
                cache_hit = true;
              }
            }
          }
          break;

        case VM_ATTRIB_IC_METHOD_BIND:
          if (aic->method != NULL && getClass(vm, on) == aic->receiver_cls
              && (aic->receiver_obj == NULL || (IS_OBJ(on) && AS_OBJ(on) == aic->receiver_obj))) {
            MethodBind* mb = newMethodBind(vm, aic->method);
            vmPushTempRef(vm, &mb->_super); // mb.
            mb->instance = on;
            value = VAR_OBJ(mb);
            vmPopTempRef(vm); // mb.
            cache_hit = true;
          }
          break;

        case VM_ATTRIB_IC_NONE:
        default:
          break;
      }
    }

    if (!cache_hit) {
      value = varGetAttrib(vm, on, name, false, false);
      CHECK_ERROR();

      aic->site = attrib_site;
      aic->epoch = vm->inline_cache_epoch;
      aic->kind = VM_ATTRIB_IC_NONE;
      aic->name = name;
      aic->receiver_cls = NULL;
      aic->receiver_obj = NULL;
      aic->slot_or_index = 0;
      aic->method = NULL;

      if (IS_OBJ_TYPE(on, OBJ_INST)) {
        Instance* inst = (Instance*) AS_OBJ(on);
        for (uint8_t i = 0; i < inst->inline_attrib_count; i++) {
          String* slot_name = inst->inline_attrib_names[i];
          if (slot_name == name) {
            aic->kind = VM_ATTRIB_IC_INST_INLINE;
            aic->receiver_cls = inst->cls;
            aic->slot_or_index = i;
            break;
          }
        }
      }

      if (IS_OBJ_TYPE(value, OBJ_METHOD_BIND)) {
        MethodBind* mb = (MethodBind*) AS_OBJ(value);
        if (mb->method != NULL && !IS_OBJ_TYPE(on, OBJ_CLASS)) {
          aic->kind = VM_ATTRIB_IC_METHOD_BIND;
          aic->receiver_cls = getClass(vm, on);
          aic->receiver_obj = NULL;
          aic->method = mb->method;
        }
      }
    }

    DROP(); // on
    PUSH(value);
    DISPATCH();
  }

  OPCODE(GET_ATTRIB_KEEP) : {
    const uint8_t* attrib_site = ip - 1;
    Var on = PEEK(-1);
    String* name = moduleGetStringAt(module, READ_SHORT());
    ASSERT(name != NULL, OOPS);

    VMAttribInlineCacheEntry* aic = vmAttribInlineCacheAt(vm, attrib_site);
    Var value = VAR_UNDEFINED;
    bool cache_hit = false;

    if (aic->site == attrib_site && aic->epoch == vm->inline_cache_epoch && aic->name == name) {
      switch (aic->kind) {
        case VM_ATTRIB_IC_INST_INLINE:
          if (IS_OBJ_TYPE(on, OBJ_INST)) {
            Instance* inst = (Instance*) AS_OBJ(on);
            uint32_t slot = aic->slot_or_index;
            if (inst->cls == aic->receiver_cls && slot < inst->inline_attrib_count) {
              String* slot_name = inst->inline_attrib_names[slot];
              if (slot_name == name) {
                value = inst->inline_attrib_values[slot];
                cache_hit = true;
              }
            }
          }
          break;

        case VM_ATTRIB_IC_METHOD_BIND:
          if (aic->method != NULL && getClass(vm, on) == aic->receiver_cls
              && (aic->receiver_obj == NULL || (IS_OBJ(on) && AS_OBJ(on) == aic->receiver_obj))) {
            MethodBind* mb = newMethodBind(vm, aic->method);
            vmPushTempRef(vm, &mb->_super); // mb.
            mb->instance = on;
            value = VAR_OBJ(mb);
            vmPopTempRef(vm); // mb.
            cache_hit = true;
          }
          break;

        case VM_ATTRIB_IC_NONE:
        default:
          break;
      }
    }

    if (!cache_hit) {
      value = varGetAttrib(vm, on, name, false, false);
      CHECK_ERROR();

      aic->site = attrib_site;
      aic->epoch = vm->inline_cache_epoch;
      aic->kind = VM_ATTRIB_IC_NONE;
      aic->name = name;
      aic->receiver_cls = NULL;
      aic->receiver_obj = NULL;
      aic->slot_or_index = 0;
      aic->method = NULL;

      if (IS_OBJ_TYPE(on, OBJ_INST)) {
        Instance* inst = (Instance*) AS_OBJ(on);
        for (uint8_t i = 0; i < inst->inline_attrib_count; i++) {
          String* slot_name = inst->inline_attrib_names[i];
          if (slot_name == name) {
            aic->kind = VM_ATTRIB_IC_INST_INLINE;
            aic->receiver_cls = inst->cls;
            aic->slot_or_index = i;
            break;
          }
        }
      }

      if (IS_OBJ_TYPE(value, OBJ_METHOD_BIND)) {
        MethodBind* mb = (MethodBind*) AS_OBJ(value);
        if (mb->method != NULL && !IS_OBJ_TYPE(on, OBJ_CLASS)) {
          aic->kind = VM_ATTRIB_IC_METHOD_BIND;
          aic->receiver_cls = getClass(vm, on);
          aic->receiver_obj = NULL;
          aic->method = mb->method;
        }
      }
    }

    PUSH(value);
    DISPATCH();
  }

  OPCODE(SET_ATTRIB) : {
    Var value = PEEK(-1); // Don't pop yet, we need the reference for gc.
    Var on = PEEK(-2);    // Don't pop yet, we need the reference for gc.
    String* name = moduleGetStringAt(module, READ_SHORT());
    ASSERT(name != NULL, OOPS);
    varSetAttrib(vm, on, name, value, false);

    DROP(); // value
    DROP(); // on
    PUSH(value);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(GET_SUBSCRIPT) : {
    Var key = PEEK(-1); // Don't pop yet, we need the reference for gc.
    Var on = PEEK(-2);  // Don't pop yet, we need the reference for gc.
    Var value = varGetSubscript(vm, on, key);
    DROP(); // key
    DROP(); // on
    PUSH(value);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(GET_SUBSCRIPT_KEEP) : {
    Var key = PEEK(-1);
    Var on = PEEK(-2);
    PUSH(varGetSubscript(vm, on, key));
    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(SET_SUBSCRIPT) : {
    Var value = PEEK(-1); // Don't pop yet, we need the reference for gc.
    Var key = PEEK(-2);   // Don't pop yet, we need the reference for gc.
    Var on = PEEK(-3);    // Don't pop yet, we need the reference for gc.
    varsetSubscript(vm, on, key, value);
    DROP(); // value
    DROP(); // key
    DROP(); // on
    PUSH(value);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(POSITIVE) : {
    // Don't pop yet, we need the reference for gc.
    Var thiz_ = PEEK(-1);
    Var result = varPositive(vm, thiz_);
    DROP(); // this
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(NEGATIVE) : {
    // Don't pop yet, we need the reference for gc.
    Var v = PEEK(-1);
    Var result = varNegative(vm, v);
    DROP(); // this
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(NOT) : {
    // Don't pop yet, we need the reference for gc.
    Var v = PEEK(-1);
    Var result = varNot(vm, v);
    DROP(); // this
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(BIT_NOT) : {
    // Don't pop yet, we need the reference for gc.
    Var v = PEEK(-1);
    Var result = varBitNot(vm, v);
    DROP(); // this
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  // Do not ever use PUSH(binaryOp(vm, POP(), POP()));
  // Function parameters are not evaluated in a defined order in C.

  OPCODE(ADD) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_NUM(n1 + n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varAdd(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(SUBTRACT) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_NUM(n1 - n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varSubtract(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(MULTIPLY) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_NUM(n1 * n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varMultiply(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(DIVIDE) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      if (n2 == 0) {
        vmRaiseBuiltinError(vm, vZeroDivisionError, "Division by zero.");
        CHECK_ERROR();
      }
      Var result = VAR_NUM(n1 / n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varDivide(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(EXPONENT) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_NUM(pow(n1, n2));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varExponent(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(MOD) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      if (n2 == 0) {
        vmRaiseBuiltinError(vm, vZeroDivisionError, "Division by zero.");
        CHECK_ERROR();
      }
      Var result = VAR_NUM(fmod(n1, n2));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varModulo(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(BIT_AND) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2) && floor(n1) == n1 && floor(n2) == n2) {
      Var result = VAR_NUM((double) (((int64_t) n1) & ((int64_t) n2)));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varBitAnd(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(BIT_OR) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2) && floor(n1) == n1 && floor(n2) == n2) {
      Var result = VAR_NUM((double) (((int64_t) n1) | ((int64_t) n2)));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varBitOr(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(BIT_XOR) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2) && floor(n1) == n1 && floor(n2) == n2) {
      Var result = VAR_NUM((double) (((int64_t) n1) ^ ((int64_t) n2)));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varBitXor(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(BIT_LSHIFT) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2) && floor(n1) == n1 && floor(n2) == n2) {
      Var result = VAR_NUM((double) (((int64_t) n1) << ((int64_t) n2)));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varBitLshift(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(BIT_RSHIFT) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    uint8_t inplace = READ_BYTE();
    ASSERT(inplace <= 1, OOPS);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2) && floor(n1) == n1 && floor(n2) == n2) {
      Var result = VAR_NUM((double) (((int64_t) n1) >> ((int64_t) n2)));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varBitRshift(vm, l, r, inplace);
    DROP();
    DROP(); // r, l
    PUSH(result);

    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(EQEQ) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_BOOL(n1 == n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    if (IS_OBJ_TYPE(l, OBJ_STRING) && IS_OBJ_TYPE(r, OBJ_STRING)) {
      String* ls = AS_STRING(l);
      String* rs = AS_STRING(r);
      Var result = VAR_BOOL(IS_STR_EQ(ls, rs));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varEqals(vm, l, r);
    DROP();
    DROP(); // r, l
    PUSH(result);
    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(NOTEQ) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_BOOL(n1 != n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    if (IS_OBJ_TYPE(l, OBJ_STRING) && IS_OBJ_TYPE(r, OBJ_STRING)) {
      String* ls = AS_STRING(l);
      String* rs = AS_STRING(r);
      Var result = VAR_BOOL(!IS_STR_EQ(ls, rs));
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varEqals(vm, l, r);
    DROP();
    DROP(); // r, l
    PUSH(VAR_BOOL(!toBool(result)));
    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(LT) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_BOOL(n1 < n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varLesser(vm, l, r);
    DROP();
    DROP(); // r, l
    PUSH(result);
    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(LTEQ) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_BOOL(n1 <= n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }

    Var result = varLesser(vm, l, r);
    CHECK_ERROR();
    bool lteq = toBool(result);

    if (!lteq)
      result = varEqals(vm, l, r);
    CHECK_ERROR();

    DROP();
    DROP(); // r, l
    PUSH(result);
    DISPATCH();
  }

  OPCODE(GT) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_BOOL(n1 > n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varGreater(vm, l, r);
    DROP();
    DROP(); // r, l
    PUSH(result);
    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(GTEQ) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    double n1, n2;
    if (vmIsNumeric(l, &n1) && vmIsNumeric(r, &n2)) {
      Var result = VAR_BOOL(n1 >= n2);
      DROP();
      DROP(); // r, l
      PUSH(result);
      DISPATCH();
    }
    Var result = varGreater(vm, l, r);
    CHECK_ERROR();
    bool gteq = toBool(result);

    if (!gteq)
      result = varEqals(vm, l, r);
    CHECK_ERROR();

    DROP();
    DROP(); // r, l
    PUSH(result);
    DISPATCH();
  }

  OPCODE(RANGE) : {
    // Don't pop yet, we need the reference for gc.
    Var r = PEEK(-1), l = PEEK(-2);
    Var result = varOpRange(vm, l, r);
    DROP();
    DROP(); // r, l
    PUSH(result);
    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(IN) : {
    // Don't pop yet, we need the reference for gc.
    Var container = PEEK(-1), elem = PEEK(-2);
    bool contains = varContains(vm, elem, container);
    DROP();
    DROP(); // container, elem
    PUSH(VAR_BOOL(contains));
    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(IS) : {
    // Don't pop yet, we need the reference for gc.
    Var type = PEEK(-1), inst = PEEK(-2);
    bool is = varIsType(vm, inst, type);
    DROP();
    DROP(); // container, elem
    PUSH(VAR_BOOL(is));
    CHECK_ERROR();
    DISPATCH();
  }

  OPCODE(REPL_PRINT) : {
    if (vm->config.stdout_write != NULL) {
      Var tmp = PEEK(-1);
      if (!IS_NULL(tmp)) {
        vm->config.stdout_write(vm, varToString(vm, tmp, true)->data);
        vm->config.stdout_write(vm, "\n");
      }
    }
    DISPATCH();
  }

  OPCODE(END) : UNREACHABLE();
#if !USE_COMPUTED_GOTO
  break;

  default:
    UNREACHABLE();
#endif
#if !USE_COMPUTED_GOTO
}
#endif

UNREACHABLE();
return RESULT_RUNTIME_ERROR;
}