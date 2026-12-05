/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#pragma once

#include "saynaa_buffers.h"
#include "saynaa_internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * A simple dynamic type system library for small dynamic typed languages using
 * a technique called NaN-tagging (optional). The method is inspired from the
 * wren (https://wren.io/) an awesome language written by Bob Nystrom the
 * author of "Crafting Interpreters" and it's contrbuters.
 * Reference:
 *     https://github.com/wren-lang/wren/blob/main/src/vm/wren_value.h
 *     https://leonardschuetz.ch/blog/nan-boxing/
 *
 * The previous implementation was to add a type field to every var and use
 * smart pointers(C++17) to object with custom destructors, which makes the
 * programme inefficient for small types such null, bool, int and float.
 */

// There are 2 main implemenation of Var's internal representation. First one
// is NaN-tagging, and the second one is union-tagging. (read below for more).
#if VAR_NAN_TAGGING
typedef uint64_t Var;
#else
typedef struct Var Var;
#endif

/**
 * The IEEE 754 double precision float bit representation.
 *
 * 1 Sign bit
 * | 11 Exponent bits
 * | |          52 Mantissa (i.e. fraction values) bits
 * | |          |
 * S[Exponent-][Mantissa------------------------------------------]
 *
 * if all bits of the exponent are set it's a NaN ("Not a Number") value.
 *
 *  v~~~~~~~~~~ NaN value
 * -11111111111----------------------------------------------------
 *
 * We define our variant \ref Var as an unsigned 64-bit integer (treating it
 * as a bit array). If the exponent bits are not set, we reinterpret it as
 * an IEEE 754 double precision 64-bit number. Otherwise, there are a lot of
 * different combinations of bits we can use for our custom tagging. This method
 * is called NaN-Tagging.
 *
 * There are two kinds of NaN values: "signalling" and "quiet". The first is
 * intended to halt execution, while the second allows execution to continue
 * quietly. We get the quiet NaN by setting the highest mantissa bit.
 *
 *             v~Highest mantissa bit
 * -[NaN      ]1---------------------------------------------------
 *
 * If the sign bit is set, it's a heap allocated pointer.
 * |             these 2 bits are type tags representing 4 different types
 * |             vv
 * S[NaN      ]1cXX------------------------------------------------
 *              |  ^~~~~~~~ 48 bits to represent the value
 *              '- if this (const) bit is set, it's a constant.
 *
 * On a 32-bit machine, a pointer size is 32 bits, and on a 64-bit machine,
 * 48 bits are effectively used for pointers. Ta-da! Now we have double
 * precision numbers, primitives, and pointers all inside a 64-bit sequence. For
 * numbers, it doesn't require any bit mask operations, which means math on the
 * Var is even faster.
 *
 * Our custom 2-bit type tagging:
 * c00        : NULL
 * c01 ...  0 : UNDEF  (used in unused map keys)
 *     ...  1 : VOID   (void function return void not null)
 *     ... 10 : FALSE
 *     ... 11 : TRUE
 * c10        : INTEGER
 * |
 * '-- c is the const bit.
 *
 */

#if VAR_NAN_TAGGING

// Masks and payloads.
#define _MASK_SIGN ((uint64_t) 0x8000000000000000)
#define _MASK_QNAN ((uint64_t) 0x7ffc000000000000)
#define _MASK_TYPE ((uint64_t) 0x0003000000000000)
#define _MASK_CONST ((uint64_t) 0x0004000000000000)

#define _MASK_INTEGER (_MASK_QNAN | (uint64_t) 0x0002000000000000)
#define _MASK_OBJECT (_MASK_QNAN | (uint64_t) 0x8000000000000000)

#define _PAYLOAD_INTEGER ((uint64_t) 0x00000000ffffffff)
#define _PAYLOAD_OBJECT ((uint64_t) 0x0000ffffffffffff)

// Primitive types.
#define VAR_NULL (_MASK_QNAN | (uint64_t) 0x0000000000000000)
#define VAR_UNDEFINED (_MASK_QNAN | (uint64_t) 0x0001000000000000)
#define VAR_VOID (_MASK_QNAN | (uint64_t) 0x0001000000000001)
#define VAR_FALSE (_MASK_QNAN | (uint64_t) 0x0001000000000002)
#define VAR_TRUE (_MASK_QNAN | (uint64_t) 0x0001000000000003)

// Encode types.
#define VAR_BOOL(value) ((value) ? VAR_TRUE : VAR_FALSE)
#define VAR_INT(value) (_MASK_INTEGER | (uint32_t) (int32_t) (value))
#define VAR_NUM(value) (doubleToVar(value))
#define VAR_OBJ(value) /* [value] is an instance of Object */ \
  ((Var) (_MASK_OBJECT | (uint64_t) (uintptr_t) (&value->_super)))

// Const casting.
#define ADD_CONST(value) ((value) | _MASK_CONST)
#define REMOVE_CONST(value) ((value) & ~_MASK_CONST)

// Check types.
#define IS_CONST(value) ((value & _MASK_CONST) == _MASK_CONST)
#define IS_NULL(value) ((value) == VAR_NULL)
#define IS_UNDEF(value) ((value) == VAR_UNDEFINED)
#define IS_FALSE(value) ((value) == VAR_FALSE)
#define IS_TRUE(value) ((value) == VAR_TRUE)
#define IS_BOOL(value) (IS_TRUE(value) || IS_FALSE(value))
#define IS_INT(value) ((value & _MASK_INTEGER) == _MASK_INTEGER)
#define IS_NUM(value) ((value & _MASK_QNAN) != _MASK_QNAN)
#define IS_OBJ(value) ((value & _MASK_OBJECT) == _MASK_OBJECT)

// Evaluate to true if the var is an object and type of [obj_type].
#define IS_OBJ_TYPE(var, obj_type) \
  (IS_OBJ(var) && (AS_OBJ(var)->type == (obj_type)))

// Check if the 2 strings are equal.
#define IS_STR_EQ(s1, s2) \
  (((s1)->hash == (s2)->hash) && ((s1)->length == (s2)->length) \
   && (memcmp((const void*) (s1)->data, (const void*) (s2)->data, (s1)->length) == 0))

// Compare string with C string.
#define IS_CSTR_EQ(str, cstr, len) \
  (((str)->length == len) \
   && (memcmp((const void*) (str)->data, (const void*) (cstr), len) == 0))

// For Var values.
#define VAR_EQ(a, b) ((a) == (b))

// Compare object pointers while ignoring the ARM64 top-byte tag (TBI/MTE).
// arm64 may return tagged heap pointers (e.g. 0xb4xxxxxxxxxxxxxx),
// while NaN-tag decoding produces the canonical untagged address.
// Masking the top byte allows both representations of the same object
// to compare equal.
//   (For decoded object pointers.)
#define PTR_EQ(a, b) \
  ((((uintptr_t) (a)) & 0x00FFFFFFFFFFFFFFULL) == (((uintptr_t) (b)) & 0x00FFFFFFFFFFFFFFULL))

// Decode types.
#define AS_BOOL(value) ((value) == VAR_TRUE)
#define AS_INT(value) ((int32_t) ((value) & _PAYLOAD_INTEGER))
#define AS_NUM(value) (varToDouble(value))
#define AS_OBJ(value) ((Object*) (value & _PAYLOAD_OBJECT))

#define AS_STRING(value) ((String*) AS_OBJ(value))
#define AS_CSTRING(value) (AS_STRING(value)->data)
#define AS_ARRAY(value) ((List*) AS_OBJ(value))
#define AS_MAP(value) ((Map*) AS_OBJ(value))
#define AS_RANGE(value) ((Range*) AS_OBJ(value))

#else

// TODO: Union tagging implementation of all the above macros ignore macros
//       starts with an underscore.

typedef enum {
  VAL_UNDEF,
  VAL_NULL,
  VAL_VOID,
  VAL_TRUE,
  VAL_FALSE,
  VAL_INT,
  VAL_NUMBER,
  VAL_OBJECT,
} ValueType;

struct Var {
  ValueType type;
  union {
    bool _bool;
    int _int;
    double _number;
    Object* _obj;
  };
};

#define VAR_NULL ((Var) {VAL_NULL})
#define VAR_UNDEFINED ((Var) {VAL_UNDEF})
#define VAR_VOID ((Var) {VAL_VOID})

#define VAR_TRUE ((Var) {VAL_TRUE, ._bool = true})
#define VAR_FALSE ((Var) {VAL_FALSE, ._bool = false})

#define IS_NULL(value) ((value).type == VAL_NULL)
#define IS_UNDEF(value) ((value).type == VAL_UNDEF)
#define IS_FALSE(value) ((value).type == VAL_FALSE)
#define IS_TRUE(value) ((value).type == VAL_TRUE)
#define IS_BOOL(value) ((value).type == VAL_TRUE || (value).type == VAL_FALSE)
#define IS_INT(value) ((value).type == VAL_INT)
#define IS_NUM(value) ((value).type == VAL_NUMBER)
#define IS_OBJ(value) ((value).type == VAL_OBJECT)

#define AS_BOOL(value) ((value)._bool)
#define AS_INT(value) ((value)._int)
#define AS_NUM(value) ((value)._number)
#define AS_OBJ(value) ((value)._obj)

#define VAR_BOOL(value) ((value) ? VAR_TRUE : VAR_FALSE)
#define VAR_INT(value) ((Var) {VAL_INT, ._int = value})
#define VAR_NUM(value) ((Var) {VAL_NUMBER, ._number = value})
#define VAR_OBJ(value) ((Var) {VAL_OBJECT, ._obj = value})

// Evaluate to true if the var is an object and type of [obj_type].
#define IS_OBJ_TYPE(var, obj_type) \
  (IS_OBJ(var) && (AS_OBJ(var)->type == (obj_type)))

// Check if the 2 strings are equal.
#define IS_STR_EQ(s1, s2) \
  (((s1)->hash == (s2)->hash) && ((s1)->length == (s2)->length) \
   && (memcmp((const void*) (s1)->data, (const void*) (s2)->data, (s1)->length) == 0))

// Compare string with C string.
#define IS_CSTR_EQ(str, cstr, len) \
  (((str)->length == len) \
   && (memcmp((const void*) (str)->data, (const void*) (cstr), len) == 0))

#define AS_STRING(value) ((String*) AS_OBJ(value))
#define AS_CSTRING(value) (AS_STRING(value)->data)
#define AS_ARRAY(value) ((List*) AS_OBJ(value))
#define AS_MAP(value) ((Map*) AS_OBJ(value))
#define AS_RANGE(value) ((Range*) AS_OBJ(value))

#endif // VAR_NAN_TAGGING

// Type definition of heap allocated types.
typedef struct Object Object;
typedef struct String String;
typedef struct List List;
typedef struct Map Map;
typedef struct Range Range;
typedef struct Module Module;
typedef struct Context Context;
typedef struct Function Function;
typedef struct Closure Closure;
typedef struct MethodBind MethodBind;
typedef struct Upvalue Upvalue;
typedef struct Fiber Fiber;
typedef struct Instance Instance;

// Declaration of buffer objects of different types.
DECLARE_BUFFER(Uint, uint32_t)
DECLARE_BUFFER(Byte, uint8_t)
DECLARE_BUFFER(Var, Var)
DECLARE_BUFFER(String, String*)
DECLARE_BUFFER(Closure, Closure*)
DECLARE_BUFFER(Object, Object*)

// Returns a human-readable message for Result codes.
const char* saynaa_status_message(Result status);

// Add all the characters to the buffer, byte buffer can also be used as a
// buffer to write string (like a string stream). Note that this will not
// add a null byte '\0' at the end.
void ByteBufferAddString(ByteBuffer* thiz, VM* vm, const char* str, uint32_t length);

// Add formated string to the byte buffer.
void ByteBufferAddStringFmt(ByteBuffer* thiz, VM* vm, const char* fmt, ...);

// Base struct for all heap allocated objects.
struct Object {
  ObjectType type; //< Type of the object in \ref ObjectType.
  bool is_marked;  //< Marked when garbage collection's marking phase.
  Object* next;    //< Next object in the heap allocated link list.
};

struct String {
  Object _super;

  uint32_t hash;     //< 32 bit hash value of the string.
  uint32_t length;   //< Length of the string in \ref data.
  uint32_t capacity; //< Size of allocated \ref data.
  char data[DYNAMIC_TAIL_ARRAY];
};

struct List {
  Object _super;

  VarBuffer elements; //< Elements of the array.
};

typedef struct {
  // If the key is VAR_UNDEFINED it's an empty slot and if the value is false
  // the entry is new and available, if true it's a tombstone - the entry
  // previously used but then deleted.

  Var key;   //< The entry's key or VAR_UNDEFINED of the entry is not in use.
  Var value; //< The entry's value.
} MapEntry;

struct Map {
  Object _super;

  uint32_t capacity;    //< Allocated entry's count.
  uint32_t count;       //< Number of entries in the map.
  MapEntry* entries;    //< Pointer to the contiguous array.
  VarBuffer order_keys; //< Keys in insertion order.
  int64_t next_index;   //< Next auto key for value-only entries.
};

struct Range {
  Object _super;

  double from; //< Beggining of the range inclusive.
  double to;   //< End of the range exclusive.
};

struct Context {
  Object _super;
  // The constant pool of the module, which contains literal values like
  // numbers, strings, and functions which are considered constants to
  // a moduel as well as classes.
  VarBuffer constants;

  // Globals is an array of global variables of the module. All the names
  // (including global variables) are stored in the constant pool of the
  // module. The (i)th global variable's names is located at index (j)
  // in the constant pool where j = global_names[i].
  VarBuffer globals;
  UintBuffer global_names;

  // Cache for global name -> global index lookup. Rebuilt lazily when dirty.
  Map* global_indices;
  bool global_indices_dirty;

  // Hot lookup cache for repeated global-name access on the same module.
  String* global_lookup_name_cache;
  int32_t global_lookup_index_cache;
};

// Module is a collection of globals, functions, classes and top
// level statements, they can be imported in other modules generally a
// script will compiled to a module.
struct Module {
  Object _super;

  // The [name] is the module name defined with either 'module' statement
  // in the script or the provided name for native modules when creating.
  // For core modules the name and the path are same and will points to the
  // same String objects. For modules compiled from a script the path will
  // be it's resolved path (could be absolute path but thats depend on the
  // path resolver).
  String* name;
  String* path;

  Context* context;

  // Top level statements of a module are compiled to an implicit function
  // body which will be executed if it's imported for the first time.
  Closure* body;

  // If the [initialized] boolean is false, the body function of the module
  // will be executed when it's first imported and the 'initialized' boolean
  // will be set to true. If a module doesn't have globals, We can safely set
  // it to true to prevent from running the above body function, if it has one.
  bool initialized;

#ifndef NO_DL
  // If the module loaded from a native extension, this pointer references the
  // VM-managed native library cache entry and will be released on module GC.
  // The cache entry owns the platform dependent library handle.
  void* handle;
#endif
};

// A struct contain opcodes and other information of a compiled function.
typedef struct {
  ByteBuffer opcodes; //< Buffer of opcodes.
  UintBuffer oplines; //< Line number of opcodes for debug (1 based).
  int stack_size;     //< Maximum size of stack required.
} Fn;

#define ARITY_VARIADIC -1
#define ARITY_UNINITIALIZED -2

struct Function {
  Object _super;

  // The module that owns this function. Since built in functions doesn't
  // belongs to a module it'll be NULL for them.
  Module* owner;

  // FIXME:
  // Because of the builtin function cannot have modules, we cannot reference
  // the name of a function with a index which points to the name entry in the
  // owner module's names buffer.
  //
  // The [name] is the name of the function which the function won't have a
  // reference to that (to prevent it from garbage collected), it's either
  // a C literal string or a name entry in the owner modules names buffer.
  // Either way it's guranteed to be alive till the function is alive.
  //
  // For embedding the user must ensure the name exists till the
  // function is alive, and it's recomented to use literal C string for that.
  const char* name;

  // Number of argument the function expects. If the arity is ARITY_VARIADIC
  // that means the function has a variadic number of parameters. When a
  // function is constructed the value for arity is set to ARITY_UNINITIALIZED
  // to indicate that it hasn't initialized.
  int arity;

  // A function can be either a function or a method, and if it's a method, it
  // cannot directly invoked without an instance.
  bool is_method;

  // Number of upvalues it uses, we're defining it here (and not in object Fn)
  // is prevent checking is_native everytime (which might be a bit faster).
  int upvalue_count;

  // Docstring of the function. Could be either a C string literal or a string
  // entry in it's owner module's constant pool.
  const char* docstring;

  // Function can be either native C function pointers or compiled
  // functions.
  bool is_native;
  union {
    nativeFn native; //< Native function pointer.
    Fn* fn;          //< function pointer.
  };
};

// Closure are the first class citizen callables which wraps around a function
// [fn] which will be invoked each time the closure is called. In contrary to
// functions, closures have lexical scoping support via Upvalues. Consider the
// following function 'foo'
//
//     function foo()
//       bar = "bar"
//       return saynaa_function()  ##< We'll be using the name 'baz' to identify
//       thiz.
//         print(bar)
//       end
//     end
//
// The inner literal function 'baz' need variable named 'bar', It's only exists
// as long as the function 'foo' is active. Once the function 'foo' is returned
// all of it's local variables (including 'bar') will be popped and 'baz' will
// becom in-accessible.
//
// This is where closure and upvalues comes into picture. A closure will use
// upvalues to hold a reference of the variable ('bar') and when the variable
// ran out of it's scope / popped from stack, the upvalue will make it's own
// copy of that variable to make sure that a closure referenceing the variable
// via this upvalue has still access to the variable.
struct Closure {
  Object _super;

  Function* fn;
  Upvalue* upvalues[DYNAMIC_TAIL_ARRAY];
};

// Method bounds are first class callable of methods. That are bound to an
// instace which will be used as the this when the underlying method invoked.
// If the vallue [instance] is VAR_UNDEFINED it's unbound and cannot be
// called.
struct MethodBind {
  Object _super;

  Closure* method;
  Var instance;
};

// In addition to locals (which lives on the stack), a closure has upvalues.
// When a closure is created, an array of upvalues will be created for every
// closures, They works as a bridge between a closure and it's non-local
// variable. When the variable is still on the stack, upvalue has a state of
// 'open' and will points to the variable on the stack. When the variable is
// popped from the stack, the upvalue will be changed to the state 'closed'
// it'll make a copy of that variable inside of it and the pointer will points
// to the copyied (closed) variable.
//
//       |       |   .----------------v
//       |       |   | .-------------------.
//       |       |   '-| u1 closed | (qux) |
//       |       |     '-------------------'
//       |       | <- stack top
//       |  baz  |     .------------------.
//       |  bar  | <---| u2 open   | null |
//       |  foo  |     '------------------'
//       '-------'
//         stack
//
struct Upvalue {
  Object _super;

  // The pointer which points to the non-local variable, once the variable is
  // out of scope the [ptr] will points to the below value [closed].
  Var* ptr;

  // The copyied value of the non-local.
  Var closed;

  // To prevent multiple upvalues created for a single variable we keep track
  // of all the open upvalues on a linked list. Once we need an upvalue and if
  // it's already exists on the chain we re-use it, otherwise a new upvalue
  // instance will be created (here [next] is the next upvalue on the chain).
  Upvalue* next;
};

typedef struct {
  const uint8_t* ip;      //< Pointer to the next instruction byte code.
  const Closure* closure; //< Closure of the frame.
  Var* rbp;               //< Stack base pointer. (%rbp)
  Var thiz;               //< This reference of the current method.
} CallFrame;

typedef enum {
  FIBER_NEW,     //< Fiber haven't started yet.
  FIBER_RUNNING, //< Fiber is currently running.
  FIBER_YIELDED, //< Yielded fiber, can be resumed.
  FIBER_DONE,    //< Fiber finished and cannot be resumed.
} FiberState;

// The phase a try frame is currently in.
typedef enum {
  TRY_PHASE_BODY,    //< Executing the protected try body.
  TRY_PHASE_HANDLER, //< Executing a matching catch handler.
  TRY_PHASE_FINALLY, //< Executing the finally block.
  // A break/continue ran the finally block and resumed a target that is still
  // lexically inside the try body. The frame stays alive only so the try's
  // TRY_END can skip that (already completed) finally and jump past the try.
  TRY_PHASE_DONE,
} TryPhase;

// Completion that has to be resumed once a finally block has run.
typedef enum {
  PENDING_NONE = 0,
  PENDING_EXCEPTION,
  PENDING_RETURN,
  PENDING_BREAK,
  PENDING_CONTINUE,
} PendingType;

// A runtime try/catch/finally frame. Frames are allocated with vmRealloc (not
// by the GC) and owned by the fiber. They stay on the fiber's stack while the
// construct is active so that exceptions can unwind to them.
typedef struct TryFrame {
  struct TryFrame* outer;

  // Index into fiber->frames of the call frame that opened this try.
  int frame_index;

  // Stack pointer and frame base captured when the try was entered. Used to
  // discard temporary values created inside a failing try body.
  Var* sp;
  Var* rbp;

  // Catch classes (in declaration order) and the matching handler addresses.
  int catch_count;
  Var* catch_classes;
  const uint8_t** handler_ips;

  const uint8_t* start_ip;   //< First instruction of the protected body.
  const uint8_t* finally_ip; //< NULL when no finally block.
  const uint8_t* after_ip;   //< Address just after the whole try construct.

  TryPhase phase;

  // True once this try's finally block has started running. It is kept
  // separate from [phase] because a catch handler or a resumed break/continue
  // overwrites the phase while the finally must still be skipped at TRY_END.
  // Without it, an exception raised after a break inside the try body could
  // select a catch handler and re-enter an already completed finally.
  bool finally_ran;

  PendingType pending;
  Var pending_value;         //< Exception instance or return value.
  String* pending_error;     //< Error message accompanying a pending exception.
  const uint8_t* pending_ip; //< Target address of a pending break/continue.
  Var* pending_sp;           //< Stack pointer at the point control was intercepted.

} TryFrame;

struct Fiber {
  Object _super;

  // Current execution state of the fiber.
  FiberState state;

  // Entry closure executed by this fiber.
  Closure* closure;

  // Stack containing local variables and temporary values.
  // The storage is heap allocated and grows as needed.
  Var* stack;
  int stack_size; //< Capacity of the stack in number of Var entries.

  // Stack pointer (%rsp). Points one past the top-most value.
  Var* sp;

  // Next available temporary slot reserved by reserveSlots().
  // Updated by nextSlot().
  int slot_next;

  // One past the last reserved temporary slot.
  // slot_next must never exceed slot_end.
  int slot_end;

  // Buffer of free temporary slots.
  UintBuffer free_slots;

  // Heap allocated array of call frames. Grows as needed.
  CallFrame* frames;
  int frame_capacity; //< Capacity of the frames array.
  int frame_count;    //< Number of active call frames.

  // Linked list of open upvalues. The list is sorted by descending stack
  // address (nearest to the stack top first).
  Upvalue* open_upvalues;

  // Base slot of the current call frame. Before invoking a native function,
  // this is updated to point at the current frame's base. It is also the
  // location where the function's return value is written.
  Var* ret;

  // Receiver ('this') of the currently executing method. Native methods do
  // not have call frames, so the VM stores it here temporarily. Script
  // methods copy this value into their call frame before execution.
  Var thiz;

  // Fiber that resumed this fiber, and the native (root) fiber that started
  // its execution.
  Fiber *caller, *native;

  // Runtime error object, or NULL if no error has occurred.
  String* error;

  // The raised exception instance (VAR_NULL when the error is not a catchable
  // application exception). Kept separately from [error] which is the human
  // readable message used for diagnostics.
  Var exception;

  // Explicit marker for fatal internal VM failures. Relying only on
  // [exception == VAR_NULL] to distinguish fatal errors is fragile because any
  // future path that clears the exception would silently make a fatal state
  // look catchable. This flag travels with the error across fibers.
  bool fatal_error;

  // Innermost active try frame (linked through TryFrame.outer).
  TryFrame* try_stack;
};

typedef enum {
  METHOD_INIT,
  METHOD_NEW,
  METHOD_DEL,
  METHOD_STR,
  METHOD_REPR,
  METHOD_GETATTRIBUTE,
  METHOD_GETATTR,
  METHOD_GETTER,
  METHOD_SETATTR,
  METHOD_SETTER,
  METHOD_DELATTR,
  METHOD_CALL,
  MAX_MAGIC_METHODS,
} MagicMethod;

struct Class {
  Object _super;

  // The base class of this class.
  Class* super_class;

  // The module that owns this class.
  Module* owner;

  // Name of the class.
  String* name;

  // Docstring of the class. Could be either a C string literal or a string
  // entry in it's owner module's constant pool.
  const char* docstring;

  // For builtin type it'll be it's enum (ex: STRING, NUMBER, ...) for
  // every other classes it'll be vINSTANCE to indicate that it's not a
  // builtin type's class.
  VarType class_of;

  // True when this class is part of the exception hierarchy (BaseException or
  // one of its descendants). Instances of such classes can be raised/caught.
  bool is_exception;

  // Magic methods, ctor/getter/setter etc.
  Closure* magic_methods[MAX_MAGIC_METHODS];

  // A buffer of methods of the class.
  ClosureBuffer methods;

  // Cached method-name -> method closure map for fast lookup.
  Map* method_lookup;

  // Static attributes of the class.
  Map* static_attribs;

  // Allocater and de-allocator functions for native types.
  // For script/ builtin types it'll be NULL.
  NewInstanceFn new_fn;
  DeleteInstanceFn delete_fn;
};

// Pointer struct for native types to interact with API.
typedef struct {
  Object _super;

  String* name; // Name of the pointer, used for debugging.

  void* native_ptr; // Native pointer to the API object

  Destructor destructor; // Optional destructor function to clean up the native pointer.
} Pointer;

typedef struct {
  Class* type;      //< Class this instance belongs to.
  VarBuffer fields; //< Var buffer of the instance.
} Inst;

#define INSTANCE_INLINE_ATTR_CAPACITY 8

struct Instance {
  Object _super;

  Class* cls; //< Class of the instance.

  // If the instance is native, the [native] pointer points to the user data
  // (generally a heap allocated struct of that type) that contains it's
  // attributes. We'll use it to access an attribute first with setters and
  // getters and if the attribute not exists we'll continue search in the
  // bellow attribs map.
  void* native;

  // Hot attributes are stored inline to avoid per-instance map allocation and
  // hashing overhead for common small objects (e.g. vectors/matrices).
  uint8_t inline_attrib_count;
  String* inline_attrib_names[INSTANCE_INLINE_ATTR_CAPACITY];
  Var inline_attrib_values[INSTANCE_INLINE_ATTR_CAPACITY];

  // Dynamic attributes of an instance.
  Map* attribs;
};

/*****************************************************************************/
/* "CONSTRUCTORS"                                                            */
/*****************************************************************************/

void varInitObject(Object* thiz, VM* vm, ObjectType type);

String* newStringLength(VM* vm, const char* text, uint32_t length);

// Allocate a string buffer of [length] bytes whose contents are filled by the
// caller before it is read. The hash is initialized to zero and must be
// recomputed after the buffer is populated. This avoids passing a short string
// literal (such as "") to newStringLength() with a larger computed length,
// which would make memcpy() read out of bounds.
String* newStringUninitialized(VM* vm, uint32_t length);

// Returns an interned short string (for identifier/name heavy paths).
String* newInternedStringLength(VM* vm, const char* text, uint32_t length);

String* newStringVaArgs(VM* vm, const char* fmt, va_list args);

// An inline function/macro implementation of newString(). Set below 0 to 1, to
// make the implementation a static inline function, it's totally okey to
// define a function inside a header as long as it's static (but not a fan).
#if 0 // Function implementation.
  // Allocate new string using the cstring [text].
  static inline String* newString(VM* vm, const char* text) {
    uint32_t length = (text == NULL) ? 0 : (uint32_t)strlen(text);
    return newStringLength(vm, text, length);
  }
#else // Macro implementation.
// Allocate new string using the cstring [text].
#define newString(vm, text) \
  (newStringLength(vm, text, (!(text)) ? 0 : (uint32_t) strlen(text)))

// Allocate/find an interned short string using a C-string.
#define newInternedString(vm, text) \
  (newInternedStringLength(vm, text, (!(text)) ? 0 : (uint32_t) strlen(text)))
#endif

List* newList(VM* vm, uint32_t size);

Map* newMap(VM* vm);

Range* newRange(VM* vm, double from, double to);

Context* newContext(VM* vm);

Module* newModule(VM* vm);

Handle* newHandle(VM* vm, Var value);

Closure* newClosure(VM* vm, Function* fn);

Closure* newClosureSafe(VM* vm, Function* fn);

MethodBind* newMethodBind(VM* vm, Closure* method);

Upvalue* newUpvalue(VM* vm, Var* value);

Fiber* newFiber(VM* vm, Closure* closure);

// FIXME:
// The docstring should be allocated and stored in the module's constants
// as a string if it's not a native function. (native function's docs are
// C string liteals).
//
// Allocate a new function and return it.
Function* newFunction(VM* vm, const char* name, int length, Module* owner,
                      bool is_native, const char* docstring, int* fn_index);

// Allocate a new non-native function without registering it in the module.
Function* newFunctionRaw(VM* vm, Module* owner, String* name, String* docstring,
                         int arity, bool is_method, int upvalue_count);

// If the module is not NULL, the name and the class object will be added to
// the module's constant pool. The class will be added to the modules global
// as well.
Class* newClass(VM* vm, const char* name, int length, Class* super,
                Module* module, const char* docstring, int* cls_index);

// Allocate a new script class without registering it in the module.
Class* newClassRaw(VM* vm, Module* owner, String* name, String* docstring);

// Function to create a new Pointer object for Android API interaction.
Pointer* newPointer(VM* vm, void* native_ptr, Destructor destructor);

Closure* newNativeClosure(VM* vm, const char* name, nativeFn fptr, int arity,
                          const char* docstring);

// Allocate new instance with of the base [type].
Instance* newInstance(VM* vm, Class* cls);

/*****************************************************************************/
/* METHODS                                                                   */
/*****************************************************************************/

// Mark the reachable objects at the mark-and-sweep phase of the garbage
// collection.
void markObject(VM* vm, Object* thiz);

// Mark the reachable values at the mark-and-sweep phase of the garbage
// collection.
void markValue(VM* vm, Var thiz);

// Mark the elements of the buffer as reachable at the mark-and-sweep phase of
// the garbage collection.
void markVarBuffer(VM* vm, VarBuffer* thiz);

// Pop the marked objects from the working set of the VM and add it's
// referenced objects to the working set, continue traversing and mark
// all the reachable objects.
void popMarkedObjects(VM* vm);

// Returns a number list from the range. starts with range.from and ends with
List* rangeAsList(VM* vm, Range* thiz);

// Returns a length of range
double rangeLength(VM* vm, Range* thiz);

// Returns a lower case version of the given string. If the string is
// already lower it'll return the same string.
String* stringLower(VM* vm, String* thiz);

// Returns a upper case version of the given string. If the string is
// already upper it'll return the same string.
String* stringUpper(VM* vm, String* thiz);

// Returns string with the leading and trailing white spaces are trimmed.
// If the string is already trimmed it'll return the same string.
String* stringStrip(VM* vm, String* thiz);

// Replace the [count] occurence of the [old] string with [new_] string. If
// [count] == -1. It'll replace all the occurences. If nothing is replaced
// the original string will be returned.
String* stringReplace(VM* vm, String* thiz, String* old, String* new_, int count);

// Split the string into a list of string separated by [sep]. String [sep] must
// If [sep] == "", split string into characters.
List* stringSplit(VM* vm, String* thiz, String* sep);

// Creates a new string from the arguments. This is intended for internal
// usage and it has 2 formated characters (just like wren does).
// $ - a C string
// @ - a String object
String* stringFormat(VM* vm, const char* fmt, ...);

// Create a new string by joining the 2 given string and return the result.
// Which would be faster than using "@@" format.
String* stringJoin(VM* vm, String* str1, String* str2);

// You replace a string by specifying the place you want to replace and
// you replace one or more strings, if it is one, it will be replaced
// by the index you specified, otherwise the index you specified and
// the next strings will be replaced as long as the replace is similar.
//     for example: x = "Hello World"
//                  x[6] = "Ok"
//                  print(x)     output: "Hello Okrld"
String* replaceSubstring(VM* vm, uint32_t index, String* str, String* replace);

// An inline function/macro implementation of listAppend(). Set below 0 to 1,
// to make the implementation a static inline function, it's totally okey to
// define a function inside a header as long as it's static (but not a fan).
#if 0 // Function implementation.
  static inline void listAppend(VM* vm, List* thiz, Var value) {
    VarBufferWrite(&thiz->elements, vm, value);
  }
#else // Macro implementation.
#define listAppend(vm, thiz, value) VarBufferWrite(&thiz->elements, vm, value)
#endif

// Insert [value] to the list at [index] and shift down the rest of the
// elements.
void listInsert(VM* vm, List* thiz, uint32_t index, Var value);

// Shrink the size if it's too much excess.
void listShrink(VM* vm, List* thiz);

// Remove and return element at [index].
Var listRemoveAt(VM* vm, List* thiz, uint32_t index);

// Remove all the elements of the list.
void listClear(VM* vm, List* thiz);

// Create a new list by joining the 2 given list and return the result.
List* listAdd(VM* vm, List* l1, List* l2);

// Returns the value for the [key] in the map. If key not exists return
// VAR_UNDEFINED.
Var mapGet(Map* thiz, Var key);

// String-key specialization for hot attribute/name lookups.
Var mapGetStringKey(Map* thiz, String* key);

// Add the [key], [value] entry to the map.
void mapSet(VM* vm, Map* thiz, Var key, Var value);

// String-key specialization for hot attribute/name writes.
void mapSetStringKey(VM* vm, Map* thiz, String* key, Var value);

// Remove all the entries from the map.
void mapClear(VM* vm, Map* thiz);

// Remove the [key] from the map. If the key exists return it's value
// otherwise return VAR_UNDEFINED.
Var mapRemoveKey(VM* vm, Map* thiz, Var key);

// Returns true if the fiber has error, and if it has any the fiber cannot be
// resumed anymore.
bool fiberHasError(Fiber* fiber);

// Add a constant [value] to the [module] if it doesn't already present in the
// constant buffer and return it's index.
uint32_t moduleAddConstant(VM* vm, Module* module, Var value);

// Add a string literal to the module's constant buffer if not already exists
// and return it. If the [index] isn't NULL, the index of the string will be
// written on it.
String* moduleAddString(Module* module, VM* vm, const char* name,
                        uint32_t length, int* index);

// Returns a string at the index of the module, if the index is invalid or the
// constant at the index is not a string, it'll return NULL. (however if the
// index is negative i'll fail an assertion).
String* moduleGetStringAt(Module* module, int index);

// Set the global [value] to the [module] and return its index. If the global
// [name] already exists it'll update otherwise one will be created.
uint32_t moduleSetGlobal(VM* vm, Module* module, const char* name, uint32_t length, Var value);

// Set a global using an existing name string, resolving through the module's
// cached global-name index.
uint32_t moduleSetGlobalByName(VM* vm, Module* module, String* name, Var value);

// Search for the [name] in the module's globals and return it's index.
// If not found it'll return -1.
int moduleGetGlobalIndex(Module* module, const char* name, uint32_t length);

// Search for a global index by string object name. This path uses a cached
// lookup map and is intended for runtime hot paths.
int moduleGetGlobalIndexByName(VM* vm, Module* module, String* name);

// Delete a global by name. Returns true if deleted, false if not found.
bool moduleDeleteGlobal(VM* vm, Module* module, const char* name, uint32_t length);

// This will allocate a new implicit main function for the module and assign to
// the module's body attribute. And the attribute initialized will be set to
// false. Note that the body of the module should be NULL before calling this
// function.
void moduleAddMain(VM* vm, Module* module);

// Release all the object owned by the [thiz] including itself.
void freeObject(VM* vm, Object* thiz);

/*****************************************************************************/
/* UTILITY FUNCTIONS                                                         */
/*****************************************************************************/

// Internal method behind VAR_NUM(value) don't use it directly.
Var doubleToVar(double value);

// Internal method behind AS_NUM(value) don't use it directly.
double varToDouble(Var value);

// Returns the VarType of the object type.
VarType getObjVarType(ObjectType type);

// Returns the ObjectType of the Var type.
ObjectType getVarObjType(VarType type);

// Returns the type name of the VarType enum value.
const char* getVarTypeName(VarType type);

// Returns the type name of the ObjectType enum value.
const char* getObjectTypeName(ObjectType type);

// Returns the type name of the var [v]. If [v] is an instance of a class
// the return pointer will be the class name string's data, which would be
// dangling if [v] is garbage collected.
const char* varTypeName(Var v);

// Returns the VarType of the first class varaible [v].
VarType getVarType(Var v);

// Returns true if both variables are the same (ie v1 is v2).
bool isValuesSame(Var v1, Var v2);

// Returns true if both variables are equal (ie v1 == v2).
bool isValuesEqual(Var v1, Var v2);

// Return the hash value of the variable. (variable should be hashable).
uint32_t varHashValue(Var v);

// Return true if the object type is hashable.
bool isObjectHashable(ObjectType type);

// Returns the string version of the [value].
String* toString(VM* vm, const Var value);

// Returns the representation version of the [value], similar to python's
// __repr__() method.
String* toRepr(VM* vm, const Var value);

// Returns the truthy value of the var.
bool toBool(Var v);

#ifdef __cplusplus
} // extern "C"
#endif
