/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_compiler.h"

#include "../runtime/saynaa_core.h"
#include "../runtime/saynaa_exceptions.h"
#include "../runtime/saynaa_vm.h"
#include "../shared/saynaa_buffers.h"
#include "../utils/saynaa_debug.h"
#include "../utils/saynaa_utils.h"

/*****************************************************************************/
/* TOKENS                                                                    */
/*****************************************************************************/

typedef enum {

  TK_ERROR = 0,
  TK_EOF,
  TK_LINE,

  // symbols
  TK_DOT,        // .
  TK_DOTDOT,     // ..
  TK_COMMA,      // ,
  TK_COLLON,     // :
  TK_SEMICOLLON, // ;
  TK_HASH,       // #
  TK_LPARAN,     // (
  TK_RPARAN,     // )
  TK_LBRACKET,   // [
  TK_RBRACKET,   // ]
  TK_LBRACE,     // {
  TK_RBRACE,     // }
  TK_PERCENT,    // %

  TK_TILD,  // ~
  TK_AMP,   // &
  TK_PIPE,  // |
  TK_CARET, // ^
  TK_ARROW, // ->

  TK_PLUS,     // +
  TK_MINUS,    // -
  TK_STAR,     // *
  TK_FSLASH,   // /
  TK_STARSTAR, // **
  TK_QUESTION, // ?
  TK_EQ,       // =
  TK_GT,       // >
  TK_LT,       // <

  TK_EQEQ,  // ==
  TK_NOTEQ, // !=
  TK_GTEQ,  // >=
  TK_LTEQ,  // <=

  TK_PLUSEQ,  // +=
  TK_MINUSEQ, // -=
  TK_STAREQ,  // *=
  TK_DIVEQ,   // /=
  TK_MODEQ,   // %=
  TK_POWEQ,   // **=

  TK_ANDEQ, // &=
  TK_OREQ,  // |=
  TK_XOREQ, // ^=

  TK_SRIGHT, // >>
  TK_SLEFT,  // <<

  TK_SRIGHTEQ, // >>=
  TK_SLEFTEQ,  // <<=

  // Keywords.
  TK_CLASS,    // class
  TK_FROM,     // from
  TK_IMPORT,   // import
  TK_AS,       // as
  TK_FUNCTION, // function
  TK_END,      // end

  TK_NULL,  // null
  TK_IN,    // in
  TK_IS,    // is
  TK_AND,   // and
  TK_OR,    // or
  TK_NOT,   // not / !
  TK_TRUE,  // true
  TK_FALSE, // false
  TK_THIS,  // this
  TK_SUPER, // super

  TK_DO,       // do
  TK_THEN,     // then
  TK_WHILE,    // while
  TK_FOR,      // for
  TK_IF,       // if
  TK_ELIF,     // elif
  TK_ELSE,     // else
  TK_BREAK,    // break
  TK_CONTINUE, // continue
  TK_RETURN,   // return

  TK_TRY,     // try
  TK_CATCH,   // catch
  TK_FINALLY, // finally
  TK_RAISE,   // raise

  TK_NAME, // identifier

  TK_NUMBER, // number literal
  TK_STRING, // string literal

  /* String interpolation
   *  "a ${b} c $d e"
   * tokenized as:
   *   TK_STR_INTERP  "a "
   *   TK_NAME        b
   *   TK_STR_INTERP  " c "
   *   TK_NAME        d
   *   TK_STRING     " e" */
  TK_STRING_INTERP,

} _TokenType;
// Winint.h defines TokenType which conflicts with our build, so we use
// _TokenType instead.

typedef struct {
  _TokenType type;

  const char* start; //< Beginning of the token in the source.
  int length;        //< Number of chars of the token.
  int line;          //< Line number of the token (1 based).
  Var value;         //< Literal value of the token.
} Token;

typedef struct {
  const char* identifier;
  int length;
  _TokenType tk_type;
} _Keyword;

// Mapping of keyword strings to their token types.
static _Keyword _keywords[] = {
    {"class", 5, TK_CLASS},
    {"from", 4, TK_FROM},
    {"import", 6, TK_IMPORT},
    {"as", 2, TK_AS},
    {"function", 8, TK_FUNCTION},
    {"end", 3, TK_END},
    {"null", 4, TK_NULL},
    {"in", 2, TK_IN},
    {"is", 2, TK_IS},
    {"and", 3, TK_AND},
    {"or", 2, TK_OR},
    {"not", 3, TK_NOT},
    {"true", 4, TK_TRUE},
    {"false", 5, TK_FALSE},
    {"this", 4, TK_THIS},
    {"super", 5, TK_SUPER},
    {"do", 2, TK_DO},
    {"then", 4, TK_THEN},
    {"while", 5, TK_WHILE},
    {"for", 3, TK_FOR},
    {"if", 2, TK_IF},
    {"elif", 4, TK_ELIF},
    {"else", 4, TK_ELSE},
    {"break", 5, TK_BREAK},
    {"continue", 8, TK_CONTINUE},
    {"return", 6, TK_RETURN},
    {"try", 3, TK_TRY},
    {"catch", 5, TK_CATCH},
    {"finally", 7, TK_FINALLY},
    {"raise", 5, TK_RAISE},

    {NULL, 0, (_TokenType) (0)}, // Sentinel to mark the end of the array.
};

/*****************************************************************************/
/* COMPILER INTERNAL TYPES                                                   */
/*****************************************************************************/

// Precedence parsing references:
// http://journal.stuffwithstuff.com/2011/03/19/pratt-parsers-expression-parsing-made-easy/

typedef enum {
  PREC_NONE,
  PREC_LOWEST,
  PREC_CONDITIONAL,   // ?:
  PREC_LOGICAL_OR,    // or
  PREC_LOGICAL_AND,   // and
  PREC_EQUALITY,      // == !=
  PREC_TEST,          // in is
  PREC_COMPARISION,   // < > <= >=
  PREC_BITWISE_OR,    // |
  PREC_BITWISE_XOR,   // ^
  PREC_BITWISE_AND,   // &
  PREC_BITWISE_SHIFT, // << >>
  PREC_RANGE,         // ..
  PREC_TERM,          // + -
  PREC_FACTOR,        // * / %
  PREC_UNARY,         // - ! ~ not
  PREC_EXPONENT,      // **
  PREC_CALL,          // ()
  PREC_SUBSCRIPT,     // []
  PREC_ATTRIB,        // .index
  PREC_PRIMARY,
} Precedence;

typedef void (*GrammarFn)(Compiler* compiler);

typedef struct {
  GrammarFn prefix;
  GrammarFn infix;
  Precedence precedence;
} GrammarRule;

typedef enum {
  DEPTH_GLOBAL = -1, //< Global variables.
  DEPTH_LOCAL,       //< Local scope. Increase with inner scope.
} Depth;

typedef enum {
  FUNC_MAIN, // The body function of the script.
  FUNC_TOPLEVEL,
  FUNC_NAMED, // Named function declared in a statement.
  FUNC_LITERAL,
  FUNC_METHOD,
  FUNC_CONSTRUCTOR,
} FuncType;

typedef struct {
  const char* name; //< Directly points into the source string.
  uint32_t length;  //< Length of the name.
  int depth;        //< The depth the local is defined in.
  bool is_upvalue;  //< Is this an upvalue for a nested function.
  int line;         //< The line variable declared for debugging.
} Local;

typedef struct sLoop {
  // Index of the loop's start instruction where execution jumps
  // back to when the loop ends or 'continue' is used.
  int start;

  // Index of the jump out address instruction to patch its value once done
  // compiling the loop.
  int exit_jump;

  // Array of address indexes to patch break address.
  int patches[MAX_BREAK_PATCH];
  int patch_count;

  // The outer loop of the current loop used to set and reset the compiler's
  // current loop context.
  struct sLoop* outer_loop;

  // Depth of the loop, required to pop all the locals in that loop when it
  // meets a break/continue statement inside.
  int depth;

} Loop;

// This struct is used to keep track of the upvalues for the current function
// to generate opcodes to capture them.
typedef struct sUpvalueInfo {
  // If true, the external local belongs to the immediate enclosing function
  // and [index] refers to the locals of that function.
  // If false, the external local upvalue doesn't belong to the immediate
  // enclosing function, and [index] refers to the upvalues array of the
  // enclosing function.
  bool is_immediate;

  // Index of the upvalue's external local variable, in the local or upvalues
  // array of the enclosing function.
  int index;

} UpvalueInfo;

typedef struct sFunc {
  // Type of the current function.
  FuncType type;

  // Scope of the function. -2 for module body function; -1 for top-level
  // function. Literal functions will have the scope where they are declared.
  int depth;

  Local* locals;      //< Variables in the current context.
  int local_count;    //< Number of locals in [locals].
  int local_capacity; //< Capacity of the locals array.

  UpvalueInfo* upvalues; //< Upvalues in the current context.
  int upvalue_count;     //< Number of upvalues in [upvalues].
  int upvalue_capacity;  //< Capacity of the upvalues array.

  int stack_size; //< Current size including locals and temps.

  // The actual function pointer which is being compiled.
  Function* ptr;

  // The outer function of this function. For a top-level function, the outer
  // function will be the module's body function.
  struct sFunc* outer_func;

} Func;

// A convenient macro to get the current function.
#define _FN (compiler->func->ptr->fn)

// Deliberate outcome of a parse. In REPL mode RESULT_UNEXPECTED_EOF is used as
// the host-visible form of PARSE_INCOMPLETE; everything else is either a
// complete submission or an invalid one.
typedef enum {
  PARSE_COMPLETE,
  PARSE_INCOMPLETE,
  PARSE_INVALID,
} ParseStatus;

// The context of the parsing phase for the compiler.
typedef struct sParser {
  // The Parser needs a reference to the VM to allocate strings (for string
  // literals in the source) and to report any errors.
  VM* vm;

  // The [source] and the [file_path] are pointers to an allocated string.
  // The parser doesn't keep references to those objects (to prevent them
  // from being garbage collected). It's the compiler's responsibility to keep
  // the strings alive as long as the parser is alive.

  const char* source;            //< Currently compiled source.
  const char* file_path;         //< Path of the module (for reporting errors).
  const char* token_start;       //< Start of the currently parsed token.
  int token_line;                //< Line number of the start of the token.
  const char* current_char;      //< Current char position in the source.
  int current_line;              //< Line number of the current char.
  Token previous, current, next; //< Currently parsed tokens.

  // The current depth of the string interpolation. 0 means we're not inside
  // an interpolated string.
  int si_depth;

  // If we're parsing an interpolated string and found a TK_RBRACE (i.e. '}')
  // we need to know if that belongs to the expression we're parsing, or the
  // end of the current interpolation.
  //
  // To achieve that we need to keep track of the number of open braces at the
  // current depth. If we don't have any open braces then the TK_RBRACE token
  // is consumed to end the interpolation.
  //
  // If we're inside an interpolated string (i.e. si_depth > 0)
  // si_open_brace[si_depth - 1] will return the number of open braces at the
  // current depth.
  int si_open_brace[MAX_STR_INTERP_DEPTH];

  // Since we support both single and double quotes, we need to keep
  // track of the quote that surrounds the interpolation to properly
  // terminate the string.
  // si_quote[si_depth - 1] will return the surrounding quote of the
  // expression at current depth.
  char si_quote[MAX_STR_INTERP_DEPTH];

  // When we're parsing a name interpolated string (e.g. "Hello $name!") we
  // have to keep track of where the name ends to start the interpolation
  // from there. The below value [si_name_end] will be NULL if we're not
  // parsing a name interpolated string; otherwise it points to the end of
  // the name.
  //
  // Also we use [si_name_quote] to store the quote of the string to
  // properly terminate.
  const char* si_name_end;
  char si_name_quote;

  // A syntax sugar to skip call parentheses. Like Lua support for number of
  // literals. We're doing it for literal functions for now. It'll be set to
  // true before exprCall to indicate that the call parentheses should be skipped.
  bool optional_call_paran;

  bool repl_mode;
  bool parsing_class;
  bool need_more_lines; //< True if the current EOF can be satisfied by more lines.
  ParseStatus status;   //< Classification of the completed parse.

  // [has_errors] is for all kinds of errors. If it's set we don't terminate
  // the compilation since we can cascade more errors by continuing. But
  // [has_syntax_error] will be set to true if we encounter one and this will
  // terminate the compilation.
  bool has_syntax_error;
  bool has_errors;

  bool has_wildcard_import;

} Parser;

struct Compiler {
  // The parser of the compiler which contains all the parsing context for the
  // current compilation.
  Parser parser;

  // Each module will be compiled with it's own compiler and a module is
  // imported, a new compiler is created for that module and it'll be added to
  // the linked list of compilers at the begining. VM will use this compiler
  // reference as a root object (objects which won't garbage collected) and
  // the chain of compilers will be marked at the marking phase.
  //
  // Here is how the chain change when a new compiler (compiler_3) created.
  //
  //      VM -> compiler_2 -> compiler_1 -> NULL
  //
  //      VM -> compiler_3 -> compiler_2 -> compiler_1 -> NULL
  //
  Compiler* next_compiler;

  const CompileOptions* options; //< To configure the compilation.

  Module* module; //< Current module that's being compiled.
  Loop* loop;     //< Current loop the we're parsing.
  Func* func;     //< Current function we're parsing.

  // Current depth the compiler in (-1 means top level) 0 means function
  // level and > 0 is inner scope.
  int scope_depth;

  // True if the last statement is a new local variable assignment. Because
  // the assignment is different than regular assignment and use this boolean
  // to tell the compiler that dont pop it's assigned value because the value
  // itself is the local.
  bool new_local;

  // Will be true when parsing an "l-value" which can be assigned to a value
  // using the assignment operator ('='). ie. 'a = 42' here a is an "l-value"
  // and the 42 is a "r-value" so the assignment is consumed and compiled.
  // Consider '42 = a' where 42 is a "r-value" which cannot be assigned.
  // Similarly 'a = 1 + b = 2' the expression '(1 + b)' is a "r value" and
  // the assignment here is invalid, however 'a = 1 + (b = 2)' is valid
  // because the 'b' is an "l-value" and can be assigned but the '(b = 2)' is
  // a "r-value".
  bool l_value;

  // We can do a new assignment inside an expression however we shouldn't
  // define a new one, since in assignment and definition
  // are syntactically the same, we use [can_define] "context" to prevent
  // such assignments.
  bool can_define;

  // This value will be true after parsing a call expression, for every other
  // Expressions it'll be false. This is **ONLY** to be used when compiling a
  // return statement to check if the last parsed expression is a call to
  // perform a tail call optimization (anywhere else this below boolean is
  // meaningless).
  bool is_last_call;

  // Number of enclosing try constructs. Tail calls are disabled inside them
  // because a try/finally frame must remain bound to its call frame.
  int try_depth;

  // Since the compiler manually call some builtin functions we need to cache
  // the index of the functions in order to prevent search for them each time.
  int bifn_list_join;

  // Globals defined at compile time (indexes into module->context->constants).
  UintBuffer global_names;
};

typedef struct {
  int params;
  int stack;
} OpInfo;

static OpInfo opcode_info[] = {
#define OPCODE(name, params, stack) {params, stack},
#include "../shared/saynaa_opcodes.h"
#undef OPCODE
};

/*****************************************************************************/
/* INITIALIZATION FUNCTIONS                                                  */
/*****************************************************************************/

// FIXME: Remove this forward declaration once "list_join" is replaced by the BUILD_STRING opcode.
// Currently required by the compiler initialization to locate "list_join".
static int findBuiltinFunction(const VM* vm, const char* name, uint32_t length);

// This should be called once the compiler initialized (to access it's fields).
static void parserInit(Parser* parser, VM* vm, Compiler* compiler,
                       const char* source, const char* path) {
  parser->vm = vm;

  parser->source = source;
  parser->file_path = path;
  parser->token_start = parser->source;
  parser->token_line = 1;
  parser->current_char = parser->source;
  parser->current_line = 1;

  parser->previous.type = TK_ERROR;
  parser->current.type = TK_ERROR;
  parser->next.type = TK_ERROR;

  parser->next.start = NULL;
  parser->next.length = 0;
  parser->next.line = 1;
  parser->next.value = VAR_UNDEFINED;

  parser->si_depth = 0;
  parser->si_name_end = NULL;
  parser->si_name_quote = '\0';

  parser->repl_mode = !!(compiler->options && compiler->options->repl_mode);
  parser->optional_call_paran = false;
  parser->parsing_class = false;
  parser->has_errors = false;
  parser->has_syntax_error = false;
  parser->need_more_lines = false;
  parser->status = PARSE_COMPLETE;
  parser->has_wildcard_import = false;
}

static void compilerInit(Compiler* compiler, VM* vm, const char* source,
                         Module* module, const CompileOptions* options) {
  memset(compiler, 0, sizeof(Compiler));

  compiler->next_compiler = NULL;

  compiler->module = module;
  compiler->options = options;

  compiler->scope_depth = DEPTH_GLOBAL;

  compiler->loop = NULL;
  compiler->func = NULL;

  compiler->can_define = true;
  compiler->new_local = false;
  compiler->is_last_call = false;
  compiler->try_depth = 0;

  UintBufferInit(&compiler->global_names);

  const char* source_path = "@??";
  if (module->path != NULL) {
    source_path = module->path->data;

  } else if (options && options->repl_mode) {
    source_path = "@REPL";
  }

  parserInit(&compiler->parser, vm, compiler, source, source_path);

  // Cache the required built functions.
  compiler->bifn_list_join = findBuiltinFunction(vm, "list_join", 9);
  ASSERT(compiler->bifn_list_join >= 0, OOPS);
}

// Mark the current EOF as one that additional input can satisfy. Errors
// reported after this point are withheld from the user in REPL mode so an
// incomplete block is never shown as a finished (invalid) program.
static void markNeedMoreLines(Compiler* compiler) {
  if (compiler->parser.repl_mode)
    compiler->parser.need_more_lines = true;
}

// Classify a parse once all tokens have been consumed. A parse is incomplete
// only when an error occurred at an EOF that more input can complete; every
// other error is a completed invalid submission.
static ParseStatus classifyParseResult(const Parser* parser) {
  if (!parser->has_errors)
    return PARSE_COMPLETE;
  if (parser->repl_mode && parser->need_more_lines)
    return PARSE_INCOMPLETE;
  return PARSE_INVALID;
}

/*****************************************************************************/
/* ERROR HANDLERS                                                            */
/*****************************************************************************/

// Internal error report function for lexing and parsing.
static void reportError(Parser* parser, bool runtime, Token tk, const char* fmt, va_list args) {
  parser->has_errors = true;

  VM* vm = parser->vm;

  if (runtime) {
    ASSERT(vm->fiber != NULL, OOPS);

    ByteBuffer buff;
    ByteBufferInit(&buff);

    va_list args_copy;
    va_copy(args_copy, args);
    int size = vsnprintf(NULL, 0, fmt, args_copy) + 1;
    va_end(args_copy);

    ASSERT(size >= 0, "vnsprintf() failed.");
    ByteBufferReserve(&buff, vm, size);
    vsnprintf((char*) buff.data, size, fmt, args);
    vmRaiseBuiltinErrorString(vm, vSyntaxError, newString(vm, (char*) buff.data));
    ByteBufferClear(&buff, vm);
    return;
  }

  if (vm->config.stderr_write == NULL)
    return;

  // If the source is incomplete we're not printing an error message,
  // instead return RESULT_UNEXPECTED_EOF to the host.
  if (parser->need_more_lines) {
    ASSERT(parser->repl_mode, OOPS);
    return;
  }

  reportCompileTimeError(vm, parser->file_path, tk.line, parser->source,
                         tk.start, tk.length, fmt, args);
}

// Error caused when parsing. The associated token assumed to be last consumed
// which is [parser->previous].
static void vErrorAt(Compiler* compiler, Token tk, const char* fmt, va_list args) {
  Parser* parser = &compiler->parser;
  bool runtime = compiler->options && compiler->options->runtime;

  // Only one syntax error is reported.
  if (parser->has_syntax_error)
    return;

  parser->has_syntax_error = true;
  reportError(parser, runtime, tk, fmt, args);
}

static void errorAt(Compiler* compiler, Token tk, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vErrorAt(compiler, tk, fmt, args);
  va_end(args);
}

static void error(Compiler* compiler, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vErrorAt(compiler, compiler->parser.previous, fmt, args);
  va_end(args);
}

static void errorAtCurrent(Compiler* compiler, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vErrorAt(compiler, compiler->parser.current, fmt, args);
  va_end(args);
}

static void semanticError(Compiler* compiler, Token tk, const char* fmt, ...) {
  Parser* parser = &compiler->parser;
  bool runtime = compiler->options && compiler->options->runtime;

  // If the parser has synax errors, semantic errors are not reported.
  if (parser->has_syntax_error)
    return;

  va_list args;
  va_start(args, fmt);
  reportError(parser, runtime, tk, fmt, args);
  va_end(args);
}

// Check if the given [index] is greater than or equal to the maximum constants
// that a module can contain and report an error.
static void checkMaxConstantsReached(Compiler* compiler, int index) {
  ASSERT(index >= 0, OOPS);
  if (index >= MAX_CONSTANTS) {
    semanticError(compiler, compiler->parser.previous,
                  "A module should contain at most %d unique constants.", MAX_CONSTANTS);
  }
}

/*****************************************************************************/
/* LEXING                                                                    */
/*****************************************************************************/

// Forward declaration of lexer methods.

static Token makeErrToken(Parser* parser);
static char peekChar(Parser* parser);
static char peekNextChar(Parser* parser);
static char eatChar(Parser* parser);
static void setNextValueToken(Parser* parser, _TokenType type, Var value);
static void setNextToken(Parser* parser, _TokenType type);
static bool matchChar(Parser* parser, char c);

static void eatString(Compiler* compiler, bool single_quote) {
  Parser* parser = &compiler->parser;

  ByteBuffer buff;
  ByteBufferInit(&buff);

  char quote = (single_quote) ? '\'' : '"';

  // For interpolated string it'll be TK_STRING_INTERP.
  _TokenType tk_type = TK_STRING;

  while (true) {
    char c = eatChar(parser);

    if (c == quote)
      break;

    if (c == '\0') {
      parser->current_char--; // Null byte is required by TK_EOF.
      // An interpolation expression can span lines, so an unterminated string
      // while one is still open is incomplete in interactive mode. The plain
      // "abc form is a completed (invalid) input and is reported normally.
      if (parser->si_depth > 0)
        markNeedMoreLines(compiler);
      errorAt(compiler, makeErrToken(parser), "Non terminated string.");
      return;
    }

    if (c == '$' && !single_quote) {
      if (parser->si_depth < MAX_STR_INTERP_DEPTH) {
        tk_type = TK_STRING_INTERP;

        char c2 = peekChar(parser);
        if (c2 == '{') { // Expression interpolation (ie. "${expr}").
          eatChar(parser);
          parser->si_depth++;
          parser->si_quote[parser->si_depth - 1] = quote;
          parser->si_open_brace[parser->si_depth - 1] = 0;

        } else { // Name Interpolation.
          if (!utilIsName(c2)) {
            errorAt(compiler, makeErrToken(parser), "Expected '{' or identifier after '$'.");
            return;

          } else { // Name interpolation (ie. "Hello $name!").

            // The pointer [ptr] will points to the character at
            // where the interpolated string ends. (ie. the next
            // character after name ends).
            const char* ptr = parser->current_char;
            while (utilIsName(*(ptr)) || utilIsDigit(*(ptr))) {
              ptr++;
            }
            parser->si_name_end = ptr;
            parser->si_name_quote = quote;
          }
        }

      } else {
        semanticError(compiler, makeErrToken(parser),
                      "Maximum interpolation level reached (can only "
                      "interpolate upto depth %d).",
                      MAX_STR_INTERP_DEPTH);
      }
      break;
    }

    if (c == '\r') {
      if (peekChar(parser) == '\n')
        eatChar(parser);
      ByteBufferWrite(&buff, parser->vm, '\n');
      continue;
    }

    if (c == '\\') {
      switch (eatChar(parser)) {
        case '"':
          ByteBufferWrite(&buff, parser->vm, '"');
          break;
        case '\'':
          ByteBufferWrite(&buff, parser->vm, '\'');
          break;
        case '\\':
          ByteBufferWrite(&buff, parser->vm, '\\');
          break;
        case 'n':
          ByteBufferWrite(&buff, parser->vm, '\n');
          break;
        case 'r':
          ByteBufferWrite(&buff, parser->vm, '\r');
          break;
        case 't':
          ByteBufferWrite(&buff, parser->vm, '\t');
          break;
        case '\n':
          break; // Just ignore the next line.

        case '\0':
          // A trailing backslash continues the string on the next line.
          markNeedMoreLines(compiler);
          break;

        // '$' string is used for interpolation.
        case '$':
          ByteBufferWrite(&buff, parser->vm, '$');
          break;

        // Hex literal in string should match `\x[0-9a-zA-Z][0-9a-zA-Z]`
        case 'x':
          {
            uint8_t val = 0;

            c = eatChar(parser);
            if (!utilIsCharHex(c)) {
              semanticError(compiler, makeErrToken(parser), "Invalid hex escape.");
              break;
            }

            val = utilCharHexVal(c);

            c = eatChar(parser);
            if (!utilIsCharHex(c)) {
              semanticError(compiler, makeErrToken(parser), "Invalid hex escape.");
              break;
            }

            val = (val << 4) | utilCharHexVal(c);

            ByteBufferWrite(&buff, parser->vm, val);
          }
          break;

        case '\r':
          if (matchChar(parser, '\n'))
            break;
          // Else fallthrough.

        default:
          if (single_quote) {
            parser->current_char--;
            ByteBufferWrite(&buff, parser->vm, c);
          } else {
            semanticError(compiler, makeErrToken(parser), "Invalid escape character.");
            break;
          }
      }
    } else {
      ByteBufferWrite(&buff, parser->vm, c);
    }
  }

  // '\0' will be added by varNewSring();
  Var string = VAR_OBJ(newStringLength(parser->vm, (const char*) buff.data,
                                       (uint32_t) buff.count));

  ByteBufferClear(&buff, parser->vm);

  setNextValueToken(parser, tk_type, string);
}

// Returns the current char of the compiler on.
static char peekChar(Parser* parser) {
  return *parser->current_char;
}

// Returns the next char of the compiler on.
static char peekNextChar(Parser* parser) {
  if (peekChar(parser) == '\0')
    return '\0';
  return *(parser->current_char + 1);
}

// Advance the compiler by 1 char.
static char eatChar(Parser* parser) {
  char c = peekChar(parser);
  parser->current_char++;
  if (c == '\n')
    parser->current_line++;
  return c;
}

// Complete lexing an identifier name.
static void eatName(Parser* parser) {
  char c = peekChar(parser);
  while (utilIsName(c) || utilIsDigit(c)) {
    eatChar(parser);
    c = peekChar(parser);
  }

  const char* name_start = parser->token_start;

  _TokenType type = TK_NAME;

  int length = (int) (parser->current_char - name_start);
  for (int i = 0; _keywords[i].identifier != NULL; i++) {
    if (_keywords[i].length == length
        && strncmp(name_start, _keywords[i].identifier, length) == 0) {
      type = _keywords[i].tk_type;
      break;
    }
  }

  setNextToken(parser, type);
}

// Complete lexing a number literal.
static void eatNumber(Compiler* compiler) {
  Parser* parser = &compiler->parser;

#define IS_BIN_CHAR(c) (((c) == '0') || ((c) == '1'))

  Var value = VAR_NULL; // The number value.
  char c = *parser->token_start;

  // Binary literal.
  if (c == '0' && ((peekChar(parser) == 'b') || (peekChar(parser) == 'B'))) {
    eatChar(parser); // Consume '0b'

    uint64_t bin = 0;
    c = peekChar(parser);
    if (!IS_BIN_CHAR(c)) {
      errorAt(compiler, makeErrToken(parser), "Invalid binary literal.");
      return;

    } else {
      do {
        // Consume the next digit.
        c = peekChar(parser);
        if (!IS_BIN_CHAR(c))
          break;
        eatChar(parser);

        // Check the length of the binary literal.
        int length = (int) (parser->current_char - parser->token_start);
        if (length > STR_BIN_BUFF_SIZE - 2) { // -2: '-\0' 0b is in both side.
          semanticError(compiler, makeErrToken(parser), "Binary literal is too long.");
          break;
        }

        // "Append" the next digit at the end.
        bin = (bin << 1) | (c - '0');

      } while (true);
    }
    value = VAR_NUM((double) bin);

  } else if (c == '0' && ((peekChar(parser) == 'x') || (peekChar(parser) == 'X'))) {
    eatChar(parser); // Consume '0x'

    uint64_t hex = 0;
    c = peekChar(parser);

    // The first digit should be hex digit.
    if (!utilIsCharHex(c)) {
      errorAt(compiler, makeErrToken(parser), "Invalid hex literal.");
      return;

    } else {
      do {
        // Consume the next digit.
        c = peekChar(parser);
        if (!utilIsCharHex(c))
          break;
        eatChar(parser);

        // Check the length of the binary literal.
        int length = (int) (parser->current_char - parser->token_start);
        if (length > STR_HEX_BUFF_SIZE - 2) { // -2: '-\0' 0x is in both side.
          semanticError(compiler, makeErrToken(parser), "Hex literal is too long.");
          break;
        }

        // "Append" the next digit at the end.
        hex = (hex << 4) | utilCharHexVal(c);

      } while (true);

      value = VAR_NUM((double) hex);
    }

  } else { // Regular number literal.

    while (utilIsDigit(peekChar(parser))) {
      eatChar(parser);
    }

    if (c != '.') { // Number starts with a decimal point.
      if (peekChar(parser) == '.' && utilIsDigit(peekNextChar(parser))) {
        matchChar(parser, '.');
        while (utilIsDigit(peekChar(parser))) {
          eatChar(parser);
        }
      }
    }

    // Parse if in scientific notation format (MeN == M * 10 ** N).
    if (matchChar(parser, 'e') || matchChar(parser, 'E')) {
      if (peekChar(parser) == '+' || peekChar(parser) == '-') {
        eatChar(parser);
      }

      if (!utilIsDigit(peekChar(parser))) {
        errorAt(compiler, makeErrToken(parser), "Invalid number literal.");
        return;

      } else { // Eat the exponent.
        while (utilIsDigit(peekChar(parser)))
          eatChar(parser);
      }
    }

    errno = 0;
    value = VAR_NUM(atof(parser->token_start));
    if (errno == ERANGE) {
      const char* start = parser->token_start;
      int len = (int) (parser->current_char - start);
      semanticError(compiler, makeErrToken(parser),
                    "Number literal is too large (%.*s).", len, start);
      value = VAR_NUM(0);
    }
  }

  setNextValueToken(parser, TK_NUMBER, value);
#undef IS_BIN_CHAR
}

// Read and ignore chars till it reach new line or EOF.
static void skipLineComment(Parser* parser) {
  char c;
  while ((c = peekChar(parser)) != '\0') {
    // Don't eat new line it's not part of the comment.
    if (c == '\n')
      return;
    eatChar(parser);
  }
}

// Skips the rest of a block comment.
static void skipBlockComment(Compiler* compiler) {
  Parser* parser = &compiler->parser;
  int nesting = 1;
  while (nesting > 0) {
    if (peekChar(parser) == '\0') {
      errorAt(compiler, makeErrToken(parser), "Unterminated block comment.");
      return;
    }

    if (peekChar(parser) == '/' && peekNextChar(parser) == '*') {
      eatChar(parser);
      eatChar(parser);
      nesting++;
      continue;
    }

    if (peekChar(parser) == '*' && peekNextChar(parser) == '/') {
      eatChar(parser);
      eatChar(parser);
      nesting--;
      continue;
    }

    // Regular comment character.
    eatChar(parser);
  }
}

// If the current char is [c] consume it and advance char by 1 and returns
// true otherwise returns false.
static bool matchChar(Parser* parser, char c) {
  if (peekChar(parser) != c)
    return false;
  eatChar(parser);
  return true;
}

// If the current char is [c] eat the char and add token two otherwise eat
// append token one.
static void setNextTwoCharToken(Parser* parser, char c, _TokenType one, _TokenType two) {
  if (matchChar(parser, c)) {
    setNextToken(parser, two);
  } else {
    setNextToken(parser, one);
  }
}

// Returns an error token from the current position for reporting error.
static Token makeErrToken(Parser* parser) {
  Token tk;
  tk.type = TK_ERROR;
  tk.start = parser->token_start;
  tk.length = (int) (parser->current_char - parser->token_start);
  tk.line = parser->token_line;
  return tk;
}

// Initialize the next token as the type.
static void setNextToken(Parser* parser, _TokenType type) {
  Token* next = &parser->next;
  next->type = type;
  next->start = parser->token_start;
  next->length = (int) (parser->current_char - parser->token_start);
  next->line = parser->token_line;
}

// Initialize the next token as the type and assign the value.
static void setNextValueToken(Parser* parser, _TokenType type, Var value) {
  setNextToken(parser, type);
  parser->next.value = value;
}

// Lex the next token and set it as the next token.
static void lexToken(Compiler* compiler) {
  Parser* parser = &compiler->parser;

  parser->previous = parser->current;
  parser->current = parser->next;

  if (parser->current.type == TK_EOF)
    return;

  while (peekChar(parser) != '\0') {
    parser->token_start = parser->current_char;
    parser->token_line = parser->current_line;

    // If we're parsing a name interpolation and the current character is
    // where the name end, continue parsing the string.
    //
    //        "Hello $name!"
    //                    ^-- si_name_end
    //
    if (parser->si_name_end != NULL) {
      if (parser->current_char == parser->si_name_end) {
        parser->si_name_end = NULL;
        eatString(compiler, parser->si_name_quote == '\'');
        return;
      } else {
        ASSERT(parser->current_char < parser->si_name_end, OOPS);
      }
    }

    char c = eatChar(parser);
    switch (c) {
      case '{':
        {
          // If we're inside an interpolation, increase the open brace count
          // of the current depth.
          if (parser->si_depth > 0) {
            parser->si_open_brace[parser->si_depth - 1]++;
          }
          setNextToken(parser, TK_LBRACE);
          return;
        }

      case '}':
        {
          // If we're inside of an interpolated string.
          if (parser->si_depth > 0) {
            // No open braces, then end the expression and complete the string.
            if (parser->si_open_brace[parser->si_depth - 1] == 0) {
              char quote = parser->si_quote[parser->si_depth - 1];
              parser->si_depth--; //< Exit the depth.
              eatString(compiler, quote == '\'');
              return;

            } else { // Decrease the open brace at the current depth.
              parser->si_open_brace[parser->si_depth - 1]--;
            }
          }

          setNextToken(parser, TK_RBRACE);
          return;
        }

      case ',':
        setNextToken(parser, TK_COMMA);
        return;
      case ':':
        setNextToken(parser, TK_COLLON);
        return;
      case ';':
        setNextToken(parser, TK_SEMICOLLON);
        return;
      case '#':
        skipLineComment(parser);
        break;
      case '/':
        {
          c = peekChar(parser);
          if (c == '/') {
            skipLineComment(parser);
            break;
          } else if (c == '*') {
            // eatChar(parser);
            skipBlockComment(compiler);
            break;
          }
          setNextTwoCharToken(parser, '=', TK_FSLASH, TK_DIVEQ);
          return;
        }
      case '(':
        setNextToken(parser, TK_LPARAN);
        return;
      case ')':
        setNextToken(parser, TK_RPARAN);
        return;
      case '[':
        setNextToken(parser, TK_LBRACKET);
        return;
      case ']':
        setNextToken(parser, TK_RBRACKET);
        return;
      case '%':
        setNextTwoCharToken(parser, '=', TK_PERCENT, TK_MODEQ);
        return;

      case '~':
        setNextToken(parser, TK_TILD);
        return;

      case '&':
        setNextTwoCharToken(parser, '=', TK_AMP, TK_ANDEQ);
        return;

      case '|':
        setNextTwoCharToken(parser, '=', TK_PIPE, TK_OREQ);
        return;

      case '^':
        setNextTwoCharToken(parser, '=', TK_CARET, TK_XOREQ);
        return;

      case '\n':
        setNextToken(parser, TK_LINE);
        return;

      case ' ':
      case '\t':
      case '\r':
        {
          c = peekChar(parser);
          while (c == ' ' || c == '\t' || c == '\r') {
            eatChar(parser);
            c = peekChar(parser);
          }
          break;
        }

      case '.':
        if (matchChar(parser, '.')) {
          setNextToken(parser, TK_DOTDOT); // '..'
        } else if (utilIsDigit(peekChar(parser))) {
          eatChar(parser);     // Consume the decimal point.
          eatNumber(compiler); // Consume the rest of the number
          if (parser->has_syntax_error)
            return;
        } else {
          setNextToken(parser, TK_DOT); // '.'
        }
        return;

      case '?':
        setNextToken(parser, TK_QUESTION);
        return;

      case '=':
        setNextTwoCharToken(parser, '=', TK_EQ, TK_EQEQ);
        return;

      case '!':
        setNextTwoCharToken(parser, '=', TK_NOT, TK_NOTEQ);
        return;

      case '>':
        if (matchChar(parser, '>')) {
          setNextTwoCharToken(parser, '=', TK_SRIGHT, TK_SRIGHTEQ);
        } else {
          setNextTwoCharToken(parser, '=', TK_GT, TK_GTEQ);
        }
        return;

      case '<':
        if (matchChar(parser, '<')) {
          setNextTwoCharToken(parser, '=', TK_SLEFT, TK_SLEFTEQ);
        } else {
          setNextTwoCharToken(parser, '=', TK_LT, TK_LTEQ);
        }
        return;

      case '+':
        setNextTwoCharToken(parser, '=', TK_PLUS, TK_PLUSEQ);
        return;

      case '-':
        if (matchChar(parser, '=')) {
          setNextToken(parser, TK_MINUSEQ); // '-='
        } else if (matchChar(parser, '>')) {
          setNextToken(parser, TK_ARROW); // '->'
        } else {
          setNextToken(parser, TK_MINUS); // '-'
        }
        return;

      case '*':
        if (matchChar(parser, '*')) {
          setNextTwoCharToken(parser, '=', TK_STARSTAR, TK_POWEQ);
        } else {
          setNextTwoCharToken(parser, '=', TK_STAR, TK_STAREQ);
        }
        return;

      case '"':
        eatString(compiler, false);
        return;

      case '\'':
        eatString(compiler, true);
        return;

      default:
        {
          if (utilIsDigit(c)) {
            eatNumber(compiler);
            if (parser->has_syntax_error)
              return;

          } else if (utilIsName(c)) {
            eatName(parser);

          } else {
            setNextToken(parser, TK_ERROR);

            if (c >= 32 && c <= 126) {
              errorAt(compiler, parser->next, "Invalid character '%c'", c);
            } else {
              errorAt(compiler, parser->next, "Invalid byte 0x%x", (uint8_t) c);
            }
          }
          return;
        }
    }
  }

  parser->token_start = parser->current_char;
  parser->token_line = parser->current_line;
  setNextToken(parser, TK_EOF);
}

/*****************************************************************************/
/* PARSING                                                                   */
/*****************************************************************************/

// Returns current token type without lexing a new token.
static _TokenType peek(Compiler* compiler) {
  return compiler->parser.current.type;
}

// Consume the current token if it's expected and lex for the next token
// and return true otherwise return false.
static bool match(Compiler* compiler, _TokenType expected) {
  if (peek(compiler) != expected)
    return false;

  lexToken(compiler);
  if (compiler->parser.has_syntax_error)
    return false;

  return true;
}

// Consume the the current token and if it's not [expected] emits error log
// and continue parsing for more error logs.
static void consume(Compiler* compiler, _TokenType expected, const char* err_msg) {
  lexToken(compiler);
  if (compiler->parser.has_syntax_error)
    return;

  Token* prev = &compiler->parser.previous;
  if (prev->type != expected) {
    errorAt(compiler, *prev, "%s", err_msg);
    return;
  }
}

// Match one or more lines and return true if there any.
static bool matchLine(Compiler* compiler) {
  bool consumed = false;

  if (peek(compiler) == TK_LINE) {
    while (peek(compiler) == TK_LINE) {
      lexToken(compiler);
      if (compiler->parser.has_syntax_error)
        return false;
    }
    consumed = true;
  }

  // If we're running on REPL mode, at the EOF and compile time error
  // occurred, signal the host to get more lines and try re-compiling it.
  if (!compiler->parser.has_errors && peek(compiler) == TK_EOF)
    markNeedMoreLines(compiler);

  return consumed;
}

// Will skip multiple new lines.
static void skipNewLines(Compiler* compiler) {
  matchLine(compiler);
}

// Match semi collon, multiple new lines or peek 'end', 'else', 'elif'
// keywords.
static bool matchEndStatement(Compiler* compiler) {
  if (match(compiler, TK_SEMICOLLON)) {
    skipNewLines(compiler);
    return true;
  }
  if (matchLine(compiler) || peek(compiler) == TK_EOF)
    return true;

  // In the below statement we don't require any new lines or semicolons.
  // 'if cond then stmnt1 else if cond2 then stmnt2 else stmnt3 end'
  // The exception keywords also delimit a single-line try statement.
  if (peek(compiler) == TK_END || peek(compiler) == TK_ELSE || peek(compiler) == TK_ELIF
      || peek(compiler) == TK_CATCH || peek(compiler) == TK_FINALLY)
    return true;

  return false;
}

// Consume semi collon, multiple new lines or peek 'end' keyword.
static void consumeEndStatement(Compiler* compiler) {
  if (!matchEndStatement(compiler)) {
    errorAtCurrent(compiler, "Expected statement end with '\\n' or ';'.");
    return;
  }
}

// Match optional "do" or "then" keyword and new lines.
static void consumeStartBlock(Compiler* compiler, _TokenType delimiter) {
  bool consumed = false;

  // Match optional "do" or "then".
  if (delimiter == TK_DO || delimiter == TK_THEN) {
    if (match(compiler, delimiter))
      consumed = true;
  }

  if (matchLine(compiler))
    consumed = true;

  if (!consumed) {
    const char* msg;
    if (delimiter == TK_DO)
      msg = "Expected enter block with newline or 'do'.";
    else
      msg = "Expected enter block with newline or 'then'.";
    error(compiler, msg);
    return;
  }
}

// Returns a optional compound assignment.
static bool matchAssignment(Compiler* compiler) {
  if (match(compiler, TK_EQ))
    return true;
  if (match(compiler, TK_PLUSEQ))
    return true;
  if (match(compiler, TK_MINUSEQ))
    return true;
  if (match(compiler, TK_STAREQ))
    return true;
  if (match(compiler, TK_DIVEQ))
    return true;
  if (match(compiler, TK_MODEQ))
    return true;
  if (match(compiler, TK_POWEQ))
    return true;
  if (match(compiler, TK_ANDEQ))
    return true;
  if (match(compiler, TK_OREQ))
    return true;
  if (match(compiler, TK_XOREQ))
    return true;
  if (match(compiler, TK_SRIGHTEQ))
    return true;
  if (match(compiler, TK_SLEFTEQ))
    return true;

  return false;
}

/*****************************************************************************/
/* NAME SEARCH (AT COMPILATION PHASE)                                        */
/*****************************************************************************/

// Find the builtin function name and returns it's index in the builtins array
// if not found returns -1.
static int findBuiltinFunction(const VM* vm, const char* name, uint32_t length) {
  for (int i = 0; i < vm->builtins_count; i++) {
    uint32_t bfn_length = (uint32_t) strlen(vm->builtins_funcs[i]->fn->name);
    if (bfn_length != length)
      continue;
    if (strncmp(name, vm->builtins_funcs[i]->fn->name, length) == 0) {
      return i;
    }
  }
  return -1;
}

// Find the builtin classes name and returns it's index in the VM's builtin
// classes array, if not found returns -1.
static int findBuiltinClass(const VM* vm, const char* name, uint32_t length) {
  for (int i = 0; i < vINSTANCE; i++) {
    if (IS_CSTR_EQ(vm->builtin_classes[i]->name, name, length)) {
      return i;
    }
  }
  return -1;
}

// Find a built in exception class and returns its index, or -1 when not found.
// The shared helper also handles compatibility aliases such as "IOError".
static int findBuiltinException(const VM* vm, const char* name, uint32_t length) {
  return vmBuiltinExceptionIndexByName(vm, name, length);
}

// Find the local with the [name] in the given function [func] and return
// it's index, if not found returns -1.
static int findLocal(Func* func, const char* name, uint32_t length) {
  ASSERT(func != NULL, OOPS);
  for (int i = 0; i < func->local_count; i++) {
    if (func->locals[i].length != length)
      continue;
    if (strncmp(func->locals[i].name, name, length) == 0) {
      return i;
    }
  }
  return -1;
}

// Add the upvalue to the given function and return it's index, if the upvalue
// already present in the function's upvalue array it'll return it.
static int addUpvalue(Compiler* compiler, Func* func, int index, bool is_immediate) {
  // Search the upvalue in the existsing upvalues array.
  for (int i = 0; i < func->ptr->upvalue_count; i++) {
    UpvalueInfo info = func->upvalues[i];
    if (info.index == index && info.is_immediate == is_immediate) {
      return i;
    }
  }

  if (func->ptr->upvalue_count == MAX_UPVALUES) {
    semanticError(compiler, compiler->parser.previous,
                  "A function cannot capture more thatn %d upvalues.", MAX_UPVALUES);
    return -1;
  }

  if (func->ptr->upvalue_count >= func->upvalue_capacity) {
    int old_capacity = func->upvalue_capacity;
    func->upvalue_capacity = (old_capacity < 8) ? 8 : old_capacity * 2;
    func->upvalues = (UpvalueInfo*) vmRealloc(
        compiler->parser.vm, func->upvalues, old_capacity * sizeof(UpvalueInfo),
        func->upvalue_capacity * sizeof(UpvalueInfo));
  }

  func->upvalues[func->ptr->upvalue_count].index = index;
  func->upvalues[func->ptr->upvalue_count].is_immediate = is_immediate;
  return func->ptr->upvalue_count++;
}

// Search for an upvalue with the given [name] for the current function [func].
// If an upvalue found, it'll add the upvalue info to the upvalue infor array
// of the [func] and return the index of the upvalue in the current function's
// upvalues array.
static int findUpvalue(Compiler* compiler, Func* func, const char* name, uint32_t length) {
  // TODO: Return -1 for class methods as well, ensuring they don't capture
  // upvalues incorrectly. Note: Top-level functions cannot have upvalues.
  if (func->depth <= DEPTH_GLOBAL)
    return -1;

  // Search in the immediate enclosing function's locals.
  int index = findLocal(func->outer_func, name, length);
  if (index != -1) {
    // Mark the locals as an upvalue to close it when it goes out of the scope.
    func->outer_func->locals[index].is_upvalue = true;

    // Add upvalue to the function and return it's index.
    return addUpvalue(compiler, func, index, true);
  }

  // Recursively search for the upvalue in the outer function. If we found one
  // all the outer function in the chain would have captured the upvalue for
  // the local, we can add it to the current function as non-immediate upvalue.
  index = findUpvalue(compiler, func->outer_func, name, length);

  if (index != -1) {
    return addUpvalue(compiler, func, index, false);
  }

  // If we reached here, the upvalue doesn't exists.
  return -1;
}

// Result type for an identifier definition.
typedef enum {
  NAME_NOT_DEFINED,
  NAME_LOCAL_VAR, //< Including parameter.
  NAME_UPVALUE,   //< Local to an enclosing function.
  NAME_GLOBAL_VAR,
  NAME_BUILTIN_FN, //< Native builtin function.
  NAME_BUILTIN_TY, //< Builtin primitive type classes.
  NAME_BUILTIN_EXC, //< Builtin exception classes.
} NameDefnType;

// Identifier search result.
typedef struct {
  NameDefnType type;

  // Index in the variable/function buffer/array.
  int index;

  // The line it declared.
  int line;

} NameSearchResult;

// Will check if the name already defined.
static NameSearchResult compilerSearchName(Compiler* compiler, const char* name,
                                           uint32_t length) {
  NameSearchResult result;
  result.type = NAME_NOT_DEFINED;

  int index; // For storing the search result below.

  // Search through locals.
  index = findLocal(compiler->func, name, length);
  if (index != -1) {
    result.type = NAME_LOCAL_VAR;
    result.index = index;
    return result;
  }

  // Search through upvalues.
  index = findUpvalue(compiler, compiler->func, name, length);
  if (index != -1) {
    result.type = NAME_UPVALUE;
    result.index = index;
    return result;
  }

  // Search through globals.
  for (uint32_t i = 0; i < compiler->global_names.count; i++) {
    uint32_t name_index = compiler->global_names.data[i];
    String* g_name = moduleGetStringAt(compiler->module, (int) name_index);
    ASSERT(g_name != NULL, OOPS);
    if (g_name->length == length && strncmp(g_name->data, name, length) == 0) {
      result.type = NAME_GLOBAL_VAR;
      result.index = (int) name_index;
      return result;
    }
  }

  // Search through builtin functions.
  index = findBuiltinFunction(compiler->parser.vm, name, length);
  if (index != -1) {
    result.type = NAME_BUILTIN_FN;
    result.index = index;
    return result;
  }

  index = findBuiltinClass(compiler->parser.vm, name, length);
  if (index != -1) {
    result.type = NAME_BUILTIN_TY;
    result.index = index;
    return result;
  }

  index = findBuiltinException(compiler->parser.vm, name, length);
  if (index != -1) {
    result.type = NAME_BUILTIN_EXC;
    result.index = index;
    return result;
  }

  return result;
}

/*****************************************************************************/
/* PARSING GRAMMAR                                                           */
/*****************************************************************************/

// Forward declaration of codegen functions.
static void emitOpcode(Compiler* compiler, Opcode opcode);
static int emitByte(Compiler* compiler, int byte);
static int emitShort(Compiler* compiler, int arg);

static void emitLoopJump(Compiler* compiler);
static void emitAssignedOp(Compiler* compiler, _TokenType assignment);
static void emitFunctionEnd(Compiler* compiler);

static void patchJump(Compiler* compiler, int addr_index);
static void patchListSize(Compiler* compiler, int size_index, int size);

static int compilerAddConstant(Compiler* compiler, Var value);
static int compilerAddGlobalName(Compiler* compiler, const char* name, uint32_t length);
static int compilerAddVariable(Compiler* compiler, const char* name,
                               uint32_t length, int line);
static void compilerChangeStack(Compiler* compiler, int num);

// Forward declaration of grammar functions.
static void parsePrecedence(Compiler* compiler, Precedence precedence);
static void compileFunction(Compiler* compiler, FuncType fn_type);
static void compileExpression(Compiler* compiler);
static void compilePureExpression(Compiler* compiler);

static void exprLiteral(Compiler* compiler);
static void exprInterpolation(Compiler* compiler);
static void exprFunction(Compiler* compiler);
static void exprName(Compiler* compiler);

static void exprOr(Compiler* compiler);
static void exprAnd(Compiler* compiler);
static void exprConditional(Compiler* compiler);

static void exprBinaryOp(Compiler* compiler);
static void exprUnaryOp(Compiler* compiler);

static void exprGrouping(Compiler* compiler);
static void exprList(Compiler* compiler);
static void exprMap(Compiler* compiler);

static void exprCall(Compiler* compiler);
static void exprAttrib(Compiler* compiler);
static void exprSubscript(Compiler* compiler);
static void exprIf(Compiler* compiler);

// true, false, null, this.
static void exprValue(Compiler* compiler);

static void exprThis(Compiler* compiler);
static void exprSuper(Compiler* compiler);
static bool valueToNumber(Var value, double* out);

#define NO_RULE {NULL, NULL, PREC_NONE}
#define NO_INFIX PREC_NONE

GrammarRule rules[] = {
    // Prefix         Infix           Infix Precedence
    /* TK_ERROR       */ NO_RULE,
    /* TK_EOF         */ NO_RULE,
    /* TK_LINE        */ NO_RULE,
    /* TK_DOT         */ {NULL, exprAttrib, PREC_ATTRIB},
    /* TK_DOTDOT      */ {NULL, exprBinaryOp, PREC_RANGE},
    /* TK_COMMA       */ NO_RULE,
    /* TK_COLLON      */ NO_RULE,
    /* TK_SEMICOLLON  */ NO_RULE,
    /* TK_HASH        */ NO_RULE,
    /* TK_LPARAN      */ {exprGrouping, exprCall, PREC_CALL},
    /* TK_RPARAN      */ NO_RULE,
    /* TK_LBRACKET    */ {exprList, exprSubscript, PREC_SUBSCRIPT},
    /* TK_RBRACKET    */ NO_RULE,
    /* TK_LBRACE      */ {exprMap, NULL, NO_INFIX},
    /* TK_RBRACE      */ NO_RULE,
    /* TK_PERCENT     */ {NULL, exprBinaryOp, PREC_FACTOR},
    /* TK_TILD        */ {exprUnaryOp, NULL, NO_INFIX},
    /* TK_AMP         */ {NULL, exprBinaryOp, PREC_BITWISE_AND},
    /* TK_PIPE        */ {NULL, exprBinaryOp, PREC_BITWISE_OR},
    /* TK_CARET       */ {NULL, exprBinaryOp, PREC_BITWISE_XOR},
    /* TK_ARROW       */ NO_RULE,
    /* TK_PLUS        */ {exprUnaryOp, exprBinaryOp, PREC_TERM},
    /* TK_MINUS       */ {exprUnaryOp, exprBinaryOp, PREC_TERM},
    /* TK_STAR        */ {NULL, exprBinaryOp, PREC_FACTOR},
    /* TK_FSLASH      */ {NULL, exprBinaryOp, PREC_FACTOR},
    /* TK_STARSTAR    */ {NULL, exprBinaryOp, PREC_EXPONENT},
    /* TK_QUESTION    */ {NULL, exprConditional, PREC_CONDITIONAL},
    /* TK_EQ          */ NO_RULE,
    /* TK_GT          */ {NULL, exprBinaryOp, PREC_COMPARISION},
    /* TK_LT          */ {NULL, exprBinaryOp, PREC_COMPARISION},
    /* TK_EQEQ        */ {NULL, exprBinaryOp, PREC_EQUALITY},
    /* TK_NOTEQ       */ {NULL, exprBinaryOp, PREC_EQUALITY},
    /* TK_GTEQ        */ {NULL, exprBinaryOp, PREC_COMPARISION},
    /* TK_LTEQ        */ {NULL, exprBinaryOp, PREC_COMPARISION},
    /* TK_PLUSEQ      */ NO_RULE,
    /* TK_MINUSEQ     */ NO_RULE,
    /* TK_STAREQ      */ NO_RULE,
    /* TK_DIVEQ       */ NO_RULE,
    /* TK_MODEQ       */ NO_RULE,
    /* TK_POWEQ       */ NO_RULE,
    /* TK_ANDEQ       */ NO_RULE,
    /* TK_OREQ        */ NO_RULE,
    /* TK_XOREQ       */ NO_RULE,
    /* TK_SRIGHT      */ {NULL, exprBinaryOp, PREC_BITWISE_SHIFT},
    /* TK_SLEFT       */ {NULL, exprBinaryOp, PREC_BITWISE_SHIFT},
    /* TK_SRIGHTEQ    */ NO_RULE,
    /* TK_SLEFTEQ     */ NO_RULE,
    /* TK_CLASS       */ NO_RULE,
    /* TK_FROM        */ NO_RULE,
    /* TK_IMPORT      */ NO_RULE,
    /* TK_AS          */ NO_RULE,
    /* TK_FUNCTION    */ {exprFunction, NULL, NO_INFIX},
    /* TK_END         */ NO_RULE,
    /* TK_NULL        */ {exprValue, NULL, NO_INFIX},
    /* TK_IN          */ {NULL, exprBinaryOp, PREC_TEST},
    /* TK_IS          */ {NULL, exprBinaryOp, PREC_TEST},
    /* TK_AND         */ {NULL, exprAnd, PREC_LOGICAL_AND},
    /* TK_OR          */ {NULL, exprOr, PREC_LOGICAL_OR},
    /* TK_NOT         */ {exprUnaryOp, NULL, NO_INFIX},
    /* TK_TRUE        */ {exprValue, NULL, NO_INFIX},
    /* TK_FALSE       */ {exprValue, NULL, NO_INFIX},
    /* TK_THIS        */ {exprThis, NULL, NO_INFIX},
    /* TK_SUPER       */ {exprSuper, NULL, NO_INFIX},
    /* TK_DO          */ NO_RULE,
    /* TK_THEN        */ NO_RULE,
    /* TK_WHILE       */ NO_RULE,
    /* TK_FOR         */ NO_RULE,
    /* TK_IF          */ {exprIf, NULL, NO_INFIX},
    /* TK_ELIF        */ NO_RULE,
    /* TK_ELSE        */ NO_RULE,
    /* TK_BREAK       */ NO_RULE,
    /* TK_CONTINUE    */ NO_RULE,
    /* TK_RETURN      */ NO_RULE,
    /* TK_TRY         */ NO_RULE,
    /* TK_CATCH       */ NO_RULE,
    /* TK_FINALLY     */ NO_RULE,
    /* TK_RAISE       */ NO_RULE,
    /* TK_NAME        */ {exprName, NULL, NO_INFIX},
    /* TK_NUMBER      */ {exprLiteral, NULL, NO_INFIX},
    /* TK_STRING      */ {exprLiteral, NULL, NO_INFIX},
    /* TK_STRING_INTERP */ {exprInterpolation, NULL, NO_INFIX},
};

static GrammarRule* getRule(_TokenType type) {
  return &(rules[(int) type]);
}

// Uses `OP_STORE_GLOBAL_NAME` to store the stack top value into the global at
// the specified name constant index.
static void emitStoreGlobal(Compiler* compiler, int index) {
  emitOpcode(compiler, OP_STORE_GLOBAL_NAME);
  emitShort(compiler, index);
}

// Emit opcode to push the value of [type] at the [index] in it's array.
static void emitPushValue(Compiler* compiler, NameDefnType type, int index) {
  ASSERT(index >= 0, OOPS);

  switch (type) {
    case NAME_NOT_DEFINED:
      {
        if (compiler->parser.has_errors) {
          return;
        }
        UNREACHABLE();
      }

    case NAME_LOCAL_VAR:
      if (index < 9) { //< 0..8 locals have single opcode.
        emitOpcode(compiler, (Opcode) (OP_PUSH_LOCAL_0 + index));
      } else {
        emitOpcode(compiler, OP_PUSH_LOCAL_N);
        emitShort(compiler, index);
      }
      return;

    case NAME_UPVALUE:
      emitOpcode(compiler, OP_PUSH_UPVALUE);
      emitShort(compiler, index);
      return;

    case NAME_GLOBAL_VAR:
      emitOpcode(compiler, OP_PUSH_GLOBAL_NAME);
      emitShort(compiler, index);
      return;

    case NAME_BUILTIN_FN:
      emitOpcode(compiler, OP_PUSH_BUILTIN_FN);
      emitByte(compiler, index);
      return;

    case NAME_BUILTIN_TY:
      emitOpcode(compiler, OP_PUSH_BUILTIN_TY);
      emitByte(compiler, index);
      return;

    case NAME_BUILTIN_EXC:
      emitOpcode(compiler, OP_PUSH_BUILTIN_EXC);
      emitByte(compiler, index);
      return;
  }
}

// Emit opcode to store the stack top value to the named value to the [type]
// at the [index] in it's array.
static void emitStoreValue(Compiler* compiler, NameDefnType type, int index) {
  ASSERT(index >= 0, OOPS);

  switch (type) {
    case NAME_NOT_DEFINED:
    case NAME_BUILTIN_FN:
    case NAME_BUILTIN_TY:
    case NAME_BUILTIN_EXC:
      {
        if (compiler->parser.has_errors)
          return;
        UNREACHABLE();
      }

    case NAME_LOCAL_VAR:
      if (index < 9) { //< 0..8 locals have single opcode.
        emitOpcode(compiler, (Opcode) (OP_STORE_LOCAL_0 + index));
      } else {
        emitOpcode(compiler, OP_STORE_LOCAL_N);
        emitShort(compiler, index);
      }
      return;

    case NAME_UPVALUE:
      emitOpcode(compiler, OP_STORE_UPVALUE);
      emitShort(compiler, index);
      return;

    case NAME_GLOBAL_VAR:
      emitStoreGlobal(compiler, index);
      return;
  }
}

// This function is reused between calls and method calls. if the [call_type]
// is OP_METHOD_CALL the [method] should refer a string in the module's
// constant pool, otherwise it's ignored.
static void _compileCall(Compiler* compiler, Opcode call_type, int method) {
  ASSERT((call_type == OP_CALL) || (call_type == OP_METHOD_CALL) || (call_type == OP_SUPER_CALL),
         OOPS);
  // Compile parameters.
  int argc = 0;

  if (compiler->parser.optional_call_paran) {
    compiler->parser.optional_call_paran = false;
    compileExpression(compiler);
    argc = 1;

  } else {
    if (!match(compiler, TK_RPARAN)) {
      do {
        skipNewLines(compiler);
        compileExpression(compiler);
        skipNewLines(compiler);
        argc++;
      } while (match(compiler, TK_COMMA));
      consume(compiler, TK_RPARAN, "Expected ')' after parameter list.");
    }
  }

  emitOpcode(compiler, call_type);

  emitByte(compiler, argc);

  if ((call_type == OP_METHOD_CALL) || (call_type == OP_SUPER_CALL)) {
    ASSERT_INDEX(method, (int) compiler->module->context->constants.count);
    emitShort(compiler, method);
  }

  // After the call the arguments will be popped and the callable
  // will be replaced with the return value.
  compilerChangeStack(compiler, -argc);
}

// Like lua, we're omitting the paranthese for literals, it'll check for
// literals that can be passed for no pranthese call (a syntax sugar) and
// emit the call. Return true if such call matched. If [method] >= 0 it'll
// compile a method call otherwise a regular call.
static bool _compileOptionalParanCall(Compiler* compiler, int method) {
  static _TokenType tk[] = {
      TK_FUNCTION,
      // TK_STRING,
      // TK_STRING_INTERP,
      TK_ERROR, // Sentinel to stop the iteration.
  };

  for (int i = 0; tk[i] != TK_ERROR; i++) {
    if (peek(compiler) == tk[i]) {
      compiler->parser.optional_call_paran = true;
      Opcode call_type = ((method >= 0) ? OP_METHOD_CALL : OP_CALL);
      _compileCall(compiler, call_type, method);
      return true;
    }
  }

  return false;
}

static void exprLiteral(Compiler* compiler) {
  Token* value = &compiler->parser.previous;
  if (value->type == TK_NUMBER) {
    double n = 0.0;
    if (valueToNumber(value->value, &n) && n == 0.0) {
      emitOpcode(compiler, OP_PUSH_0);
      return;
    }
  }
  int index = compilerAddConstant(compiler, value->value);
  emitOpcode(compiler, OP_PUSH_CONSTANT);
  emitShort(compiler, index);
}

// Consider the bellow string.
//
//     "Hello $name!"
//
// This will be compiled as:
//
//     list_join(["Hello ", name, "!"])
//
static void exprInterpolation(Compiler* compiler) {
  emitOpcode(compiler, OP_PUSH_BUILTIN_FN);
  emitByte(compiler, compiler->bifn_list_join);

  emitOpcode(compiler, OP_PUSH_LIST);
  int size_index = emitShort(compiler, 0);

  int size = 0;
  do {
    // Push the string on the stack and append it to the list.
    exprLiteral(compiler);
    emitOpcode(compiler, OP_LIST_APPEND);
    size++;

    // Compile the expression and append it to the list.
    skipNewLines(compiler);
    compileExpression(compiler);
    emitOpcode(compiler, OP_LIST_APPEND);
    size++;
    skipNewLines(compiler);
  } while (match(compiler, TK_STRING_INTERP));

  // The last string is not TK_STRING_INTERP but it would be
  // TK_STRING. Apped it.
  // Optimize case last string could be empty. Skip it.
  consume(compiler, TK_STRING, "Non terminated interpolated string.");
  if (compiler->parser.previous.type == TK_STRING /* != if syntax error. */) {
    ASSERT(IS_OBJ_TYPE(compiler->parser.previous.value, OBJ_STRING), OOPS);
    String* str = (String*) AS_OBJ(compiler->parser.previous.value);
    if (str->length != 0) {
      exprLiteral(compiler);
      emitOpcode(compiler, OP_LIST_APPEND);
      size++;
    }
  }

  patchListSize(compiler, size_index, size);

  // Call the list_join function (which is at the stack top).
  emitOpcode(compiler, OP_CALL);
  emitByte(compiler, 1);

  // After the above call, the lits and the "list_join" function will be
  // popped from the stack and a string will be pushed. The so the result
  // stack effect is -1.
  compilerChangeStack(compiler, -1);
}

static void exprFunction(Compiler* compiler) {
  bool can_define = compiler->can_define;

  compiler->can_define = true;
  compileFunction(compiler, FUNC_LITERAL);
  compiler->can_define = can_define;
}

static void exprName(Compiler* compiler) {
  Token tkname = compiler->parser.previous;

  const char* start = tkname.start;
  int length = tkname.length;
  int line = tkname.line;
  NameSearchResult result = compilerSearchName(compiler, start, length);

  if (compiler->l_value && matchAssignment(compiler)) {
    _TokenType assignment = compiler->parser.previous.type;
    skipNewLines(compiler);

    // Type of the name that's being assigned. Could only be local, global
    // or an upvalue.
    NameDefnType name_type = result.type;
    int index = result.index; // Index of the name in it's array.

    // Will be set to true if the name is a new local.
    bool new_local = false;

    if (assignment == TK_EQ) { // name = (expr);

      // Assignment to builtin functions will override the name and it'll
      // become a local or global variable. Note that if the names is a
      // global which hasent defined yet we treat that as a local (no
      // global keyword like python does) and it's recommented to define
      // all the globals before entering a local scope.

      if (result.type == NAME_NOT_DEFINED || result.type == NAME_BUILTIN_FN
          || result.type == NAME_BUILTIN_TY || result.type == NAME_BUILTIN_EXC) {
        // In module scope, only top-level assignments create globals.
        // Nested blocks create locals to keep block scope.
        if (compiler->func->type == FUNC_MAIN && compiler->scope_depth == DEPTH_GLOBAL) {
          name_type = NAME_GLOBAL_VAR;
          index = compilerAddGlobalName(compiler, start, length);
        } else {
          name_type = NAME_LOCAL_VAR;
          index = compilerAddVariable(compiler, start, length, line);
        }

        // We cannot set `compiler->new_local = true;` here since there
        // is an expression after the assignment pending. We'll update
        // it once the expression is compiled.
        if (name_type == NAME_LOCAL_VAR) {
          new_local = true;
        }

        if (!compiler->can_define) {
          semanticError(compiler, tkname, "Variable definition isn't allowed here.");
        }
      }

      // Compile the assigned value.
      compilePureExpression(compiler);

    } else { // name += / -= / *= ... = (expr);

      if (result.type == NAME_NOT_DEFINED) {
        name_type = NAME_GLOBAL_VAR;
        index = 0;
        moduleAddString(compiler->module, compiler->parser.vm, start, length, &index);
      }

      // Push the named value.
      emitPushValue(compiler, name_type, index);

      // Compile the RHS of the assigned operation.
      compileExpression(compiler);

      // Do the arithmatic operation of the assignment.
      emitAssignedOp(compiler, assignment);
    }

    // If it's a new local we don't have to store it, it's already at it's
    // stack slot.
    if (new_local) {
      // This will prevent the assignment from being popped out from the
      // stack since the assigned value itself is the local and not a temp.
      compiler->new_local = true;

      // Ensure the local variable's index is equals to the stack top index.
      // If the compiler has errors, we cannot and don't have to assert.
      ASSERT(compiler->parser.has_errors || (compiler->func->stack_size - 1) == index, OOPS);

    } else {
      // The assigned value or the result of the operator will be at the
      // top of the stack by now. Store it.
      emitStoreValue(compiler, name_type, index);
    }

  } else { // Just the name and no assignment followed by.

    // The name could be a global value which hasn't been defined at this
    // point. We add an implicit forward declaration and once this
    // expression executed the value could be initialized only if the
    // expression is at a local depth.
    if (result.type == NAME_NOT_DEFINED) {
      int index = 0;
      moduleAddString(compiler->module, compiler->parser.vm, start, length, &index);
      emitOpcode(compiler, OP_PUSH_GLOBAL_NAME);
      emitShort(compiler, index);
    } else {
      emitPushValue(compiler, result.type, result.index);
    }

    _compileOptionalParanCall(compiler, -1);
  }
}

// Compiling (expr a) or (expr b)
//
//            (expr a)
//             |  At this point (expr a) is at the stack top.
//             V
//        .-- (OP_OR [offset])
//        |    |  if true short circuit and skip (expr b)
//        |    |  otherwise pop (expr a) and continue.
//        |    V
//        |   (expr b)
//        |    |  At this point (expr b) is at the stack top.
//        |    V
//        '->  (...)
//              At this point stack top would be
//              either (expr a) or (expr b)
//
// Compiling 'and' expression is also similler but we jump if the (expr a) is
// false.

void exprOr(Compiler* compiler) {
  emitOpcode(compiler, OP_OR);
  int orpatch = emitShort(compiler, 0xffff); //< Will be patched.
  skipNewLines(compiler);
  parsePrecedence(compiler, PREC_LOGICAL_OR);
  patchJump(compiler, orpatch);
}

void exprAnd(Compiler* compiler) {
  emitOpcode(compiler, OP_AND);
  int andpatch = emitShort(compiler, 0xffff); //< Will be patched.
  skipNewLines(compiler);
  parsePrecedence(compiler, PREC_LOGICAL_AND);
  patchJump(compiler, andpatch);
}

static void exprConditional(Compiler* compiler) {
  // skip newline after '?'.
  skipNewLines(compiler);

  // Jump to the else branch if the condition is false.
  emitOpcode(compiler, OP_JUMP_IF_NOT);
  int ifJump = emitShort(compiler, 0xffff);

  // Compile the then branch.
  parsePrecedence(compiler, PREC_CONDITIONAL);

  consume(compiler, TK_COLLON, "Expect ':' after then branch of conditional operator.");
  skipNewLines(compiler);

  // Jump over the else branch when the if branch is taken.
  emitOpcode(compiler, OP_JUMP);
  int elseJump = emitShort(compiler, 0xffff);

  // Compile the else branch.
  patchJump(compiler, ifJump);
  compilerChangeStack(compiler, -1);

  parsePrecedence(compiler, PREC_CONDITIONAL);

  // Patch the jump over the else.
  patchJump(compiler, elseJump);
}

static bool valueToNumber(Var value, double* out) {
  if (IS_NUM(value)) {
    *out = AS_NUM(value);
    return true;
  }
  if (IS_INT(value)) {
    *out = (double) AS_INT(value);
    return true;
  }
  return false;
}

static bool tryFoldBinaryConstants(Compiler* compiler, Opcode opcode,
                                   uint8_t inplace, bool has_inplace) {
  if (has_inplace && inplace != 0)
    return false;

  bool is_arith = (opcode == OP_ADD || opcode == OP_SUBTRACT
                   || opcode == OP_MULTIPLY || opcode == OP_DIVIDE);
  bool is_compare = (opcode == OP_EQEQ || opcode == OP_NOTEQ || opcode == OP_LT
                     || opcode == OP_LTEQ || opcode == OP_GT || opcode == OP_GTEQ);

  if (!is_arith && !is_compare)
    return false;

  ByteBuffer* code = &_FN->opcodes;
  UintBuffer* lines = &_FN->oplines;

  uint32_t op_bytes = has_inplace ? 2u : 1u;
  uint32_t min_count = 6u + op_bytes;
  if (code->count < min_count)
    return false;

  uint32_t op_pos = code->count - op_bytes;
  if (code->data[op_pos] != (uint8_t) opcode)
    return false;
  if (has_inplace && code->data[op_pos + 1] != inplace)
    return false;

  uint32_t rhs_pos = op_pos - 3;
  uint32_t lhs_pos = rhs_pos - 3;
  if (code->data[lhs_pos] != OP_PUSH_CONSTANT || code->data[rhs_pos] != OP_PUSH_CONSTANT)
    return false;

  uint16_t lhs_index = (uint16_t) ((code->data[lhs_pos + 1] << 8) | code->data[lhs_pos + 2]);
  uint16_t rhs_index = (uint16_t) ((code->data[rhs_pos + 1] << 8) | code->data[rhs_pos + 2]);

  if (lhs_index >= compiler->module->context->constants.count
      || rhs_index >= compiler->module->context->constants.count) {
    return false;
  }

  Var lhs = compiler->module->context->constants.data[lhs_index];
  Var rhs = compiler->module->context->constants.data[rhs_index];

  double n1, n2;
  if (!valueToNumber(lhs, &n1) || !valueToNumber(rhs, &n2))
    return false;

  if (is_arith && opcode == OP_DIVIDE && n2 == 0.0)
    return false;

  code->count = lhs_pos;
  lines->count = lhs_pos;

  if (is_arith) {
    double result = 0.0;
    switch (opcode) {
      case OP_ADD:
        result = n1 + n2;
        break;
      case OP_SUBTRACT:
        result = n1 - n2;
        break;
      case OP_MULTIPLY:
        result = n1 * n2;
        break;
      case OP_DIVIDE:
        result = n1 / n2;
        break;
      default:
        return false;
    }

    int index = compilerAddConstant(compiler, VAR_NUM(result));
    emitByte(compiler, OP_PUSH_CONSTANT);
    emitShort(compiler, index);
    return true;
  }

  if (is_compare) {
    bool result = false;
    switch (opcode) {
      case OP_EQEQ:
        result = (n1 == n2);
        break;
      case OP_NOTEQ:
        result = (n1 != n2);
        break;
      case OP_LT:
        result = (n1 < n2);
        break;
      case OP_LTEQ:
        result = (n1 <= n2);
        break;
      case OP_GT:
        result = (n1 > n2);
        break;
      case OP_GTEQ:
        result = (n1 >= n2);
        break;
      default:
        return false;
    }

    emitByte(compiler, result ? OP_PUSH_TRUE : OP_PUSH_FALSE);
    return true;
  }

  return true;
}

static void exprBinaryOp(Compiler* compiler) {
  _TokenType op = compiler->parser.previous.type;
  skipNewLines(compiler);
  parsePrecedence(compiler, (Precedence) (getRule(op)->precedence + 1));

  // Emits the opcode and 0 (means false) as inplace operation.
#define EMIT_BINARY_OP_INPLACE(opcode) \
  do { \
    emitOpcode(compiler, opcode); \
    emitByte(compiler, 0); \
  } while (false)

  Opcode emitted = OP_END;
  uint8_t emitted_inplace = 0;
  bool emitted_has_inplace = false;
  bool try_fold = false;

  switch (op) {
    case TK_DOTDOT:
      emitOpcode(compiler, OP_RANGE);
      break;
    case TK_PERCENT:
      EMIT_BINARY_OP_INPLACE(OP_MOD);
      break;
    case TK_PLUS:
      EMIT_BINARY_OP_INPLACE(OP_ADD);
      emitted = OP_ADD;
      emitted_has_inplace = true;
      try_fold = true;
      break;
    case TK_MINUS:
      EMIT_BINARY_OP_INPLACE(OP_SUBTRACT);
      emitted = OP_SUBTRACT;
      emitted_has_inplace = true;
      try_fold = true;
      break;
    case TK_STAR:
      EMIT_BINARY_OP_INPLACE(OP_MULTIPLY);
      emitted = OP_MULTIPLY;
      emitted_has_inplace = true;
      try_fold = true;
      break;
    case TK_FSLASH:
      EMIT_BINARY_OP_INPLACE(OP_DIVIDE);
      emitted = OP_DIVIDE;
      emitted_has_inplace = true;
      try_fold = true;
      break;
    case TK_STARSTAR:
      EMIT_BINARY_OP_INPLACE(OP_EXPONENT);
      break;
    case TK_AMP:
      EMIT_BINARY_OP_INPLACE(OP_BIT_AND);
      break;
    case TK_PIPE:
      EMIT_BINARY_OP_INPLACE(OP_BIT_OR);
      break;
    case TK_CARET:
      EMIT_BINARY_OP_INPLACE(OP_BIT_XOR);
      break;
    case TK_SRIGHT:
      EMIT_BINARY_OP_INPLACE(OP_BIT_RSHIFT);
      break;
    case TK_SLEFT:
      EMIT_BINARY_OP_INPLACE(OP_BIT_LSHIFT);
      break;
#undef EMIT_BINARY_OP_INPLACE

    case TK_GT:
      emitOpcode(compiler, OP_GT);
      emitted = OP_GT;
      try_fold = true;
      break;
    case TK_LT:
      emitOpcode(compiler, OP_LT);
      emitted = OP_LT;
      try_fold = true;
      break;
    case TK_EQEQ:
      emitOpcode(compiler, OP_EQEQ);
      emitted = OP_EQEQ;
      try_fold = true;
      break;
    case TK_NOTEQ:
      emitOpcode(compiler, OP_NOTEQ);
      emitted = OP_NOTEQ;
      try_fold = true;
      break;
    case TK_GTEQ:
      emitOpcode(compiler, OP_GTEQ);
      emitted = OP_GTEQ;
      try_fold = true;
      break;
    case TK_LTEQ:
      emitOpcode(compiler, OP_LTEQ);
      emitted = OP_LTEQ;
      try_fold = true;
      break;
    case TK_IN:
      emitOpcode(compiler, OP_IN);
      break;
    case TK_IS:
      emitOpcode(compiler, OP_IS);
      break;
    default:
      UNREACHABLE();
  }

  if (try_fold) {
    tryFoldBinaryConstants(compiler, emitted, emitted_inplace, emitted_has_inplace);
  }
}

static void exprUnaryOp(Compiler* compiler) {
  _TokenType op = compiler->parser.previous.type;
  skipNewLines(compiler);
  parsePrecedence(compiler, (Precedence) (PREC_UNARY + 1));

  switch (op) {
    case TK_TILD:
      emitOpcode(compiler, OP_BIT_NOT);
      break;
    case TK_PLUS:
      emitOpcode(compiler, OP_POSITIVE);
      break;
    case TK_MINUS:
      emitOpcode(compiler, OP_NEGATIVE);
      break;
    case TK_NOT:
      emitOpcode(compiler, OP_NOT);
      break;
    default:
      UNREACHABLE();
  }
}

static void exprGrouping(Compiler* compiler) {
  skipNewLines(compiler);
  compileExpression(compiler);
  skipNewLines(compiler);
  consume(compiler, TK_RPARAN, "Expected ')' after expression.");
}

static void exprList(Compiler* compiler) {
  emitOpcode(compiler, OP_PUSH_LIST);
  int size_index = emitShort(compiler, 0);

  int size = 0;
  do {
    skipNewLines(compiler);
    if (peek(compiler) == TK_RBRACKET)
      break;

    compileExpression(compiler);
    emitOpcode(compiler, OP_LIST_APPEND);
    size++;

    skipNewLines(compiler);
  } while (match(compiler, TK_COMMA));

  skipNewLines(compiler);
  consume(compiler, TK_RBRACKET, "Expected ']' after list elements.");

  patchListSize(compiler, size_index, size);
}

static void exprMap(Compiler* compiler) {
  emitOpcode(compiler, OP_PUSH_MAP);

  do {
    skipNewLines(compiler);
    if (peek(compiler) == TK_RBRACE)
      break;

    if (peek(compiler) == TK_NAME && compiler->parser.next.type == TK_COLLON) {
      consume(compiler, TK_NAME, "Expected map identifier key.");
      Token key = compiler->parser.previous;
      int index;
      moduleAddString(compiler->module, compiler->parser.vm, key.start, key.length, &index);
      emitOpcode(compiler, OP_PUSH_CONSTANT);
      emitShort(compiler, index);
      consume(compiler, TK_COLLON, "Expected ':' after map's key.");
      compileExpression(compiler);

    } else {
      compileExpression(compiler);
      if (match(compiler, TK_COLLON)) {
        compileExpression(compiler);
        emitOpcode(compiler, OP_MAP_INSERT);
        skipNewLines(compiler);
        continue;
      } else {
        emitOpcode(compiler, OP_MAP_APPEND);
        skipNewLines(compiler);
        continue;
      }
    }

    emitOpcode(compiler, OP_MAP_INSERT);

    skipNewLines(compiler);
  } while (match(compiler, TK_COMMA));

  skipNewLines(compiler);
  consume(compiler, TK_RBRACE, "Expected '}' after map elements.");
}

static void exprCall(Compiler* compiler) {
  _compileCall(compiler, OP_CALL, -1);
}

static void exprAttrib(Compiler* compiler) {
  consume(compiler, TK_NAME, "Expected an attribute name after '.'.");
  const char* name = compiler->parser.previous.start;
  int length = compiler->parser.previous.length;

  // Store the name in module's names buffer.
  int index = 0;
  moduleAddString(compiler->module, compiler->parser.vm, name, length, &index);

  // Check if it's a method call.
  if (match(compiler, TK_LPARAN)) {
    _compileCall(compiler, OP_METHOD_CALL, index);
    return;
  }

  // Check if it's a method call without paranthese.
  if (_compileOptionalParanCall(compiler, index))
    return;

  if (compiler->l_value && matchAssignment(compiler)) {
    _TokenType assignment = compiler->parser.previous.type;
    skipNewLines(compiler);

    if (assignment != TK_EQ) {
      emitOpcode(compiler, OP_GET_ATTRIB_KEEP);
      emitShort(compiler, index);
      compileExpression(compiler);
      emitAssignedOp(compiler, assignment);
    } else {
      compileExpression(compiler);
    }

    emitOpcode(compiler, OP_SET_ATTRIB);
    emitShort(compiler, index);

  } else {
    emitOpcode(compiler, OP_GET_ATTRIB);
    emitShort(compiler, index);
  }
}

static void exprSubscript(Compiler* compiler) {
  compileExpression(compiler);
  consume(compiler, TK_RBRACKET, "Expected ']' after subscription ends.");

  if (compiler->l_value && matchAssignment(compiler)) {
    _TokenType assignment = compiler->parser.previous.type;
    skipNewLines(compiler);

    if (assignment != TK_EQ) {
      emitOpcode(compiler, OP_GET_SUBSCRIPT_KEEP);
      compileExpression(compiler);
      emitAssignedOp(compiler, assignment);

    } else {
      compileExpression(compiler);
    }

    emitOpcode(compiler, OP_SET_SUBSCRIPT);

  } else {
    emitOpcode(compiler, OP_GET_SUBSCRIPT);
  }
}

static void exprIf(Compiler* compiler) {
  skipNewLines(compiler);

  compilePureExpression(compiler); //< Condition.
  skipNewLines(compiler);

  // then is optional
  if (match(compiler, TK_THEN)) {
    skipNewLines(compiler);
  }

  emitOpcode(compiler, OP_JUMP_IF_NOT);
  int ifpatch = emitShort(compiler, 0xffff); //< Will be patched.

  compilePureExpression(compiler); //< Value
  skipNewLines(compiler);

  emitOpcode(compiler, OP_JUMP);
  int exit_jump = emitShort(compiler, 0xffff); //< Will be patched.
  patchJump(compiler, ifpatch);

  if (match(compiler, TK_ELIF)) {
    exprIf(compiler);
    compilerChangeStack(compiler, -1);

  } else if (match(compiler, TK_ELSE)) {
    skipNewLines(compiler);

    compilePureExpression(compiler); //< Value

    patchJump(compiler, exit_jump);
    compilerChangeStack(compiler, -1);
  } else {
    patchJump(compiler, ifpatch);
    compilerChangeStack(compiler, -1);
  }

  // elif will not consume the 'end' keyword as it'll be leaved to be consumed
  // by it's 'if'.
  if (false) {
    skipNewLines(compiler);
    consume(compiler, TK_END, "Expected 'end' after statement end.");
  }
}

static void exprValue(Compiler* compiler) {
  _TokenType op = compiler->parser.previous.type;
  switch (op) {
    case TK_NULL:
      emitOpcode(compiler, OP_PUSH_NULL);
      break;
    case TK_TRUE:
      emitOpcode(compiler, OP_PUSH_TRUE);
      break;
    case TK_FALSE:
      emitOpcode(compiler, OP_PUSH_FALSE);
      break;
    default:
      UNREACHABLE();
  }
}

static void exprThis(Compiler* compiler) {
  if (compiler->func->type == FUNC_CONSTRUCTOR || compiler->func->type == FUNC_METHOD) {
    emitOpcode(compiler, OP_PUSH_THIS);
    return;
  }

  // If we reach here 'this' is used in either non method or a closure
  // inside a method.

  if (!compiler->parser.parsing_class) {
    semanticError(compiler, compiler->parser.previous, "Invalid use of 'this'.");
  } else {
    // FIXME:
    semanticError(compiler, compiler->parser.previous,
                  "TODO: Closures cannot capture 'this' for now.");
  }
}

static void exprSuper(Compiler* compiler) {
  if (compiler->func->type != FUNC_CONSTRUCTOR && compiler->func->type != FUNC_METHOD) {
    semanticError(compiler, compiler->parser.previous, "Invalid use of 'super'.");
    return;
  }

  ASSERT(compiler->func->ptr != NULL, OOPS);

  int index = 0;
  const char* name = compiler->func->ptr->name;
  int name_length = -1;

  if (!match(compiler, TK_LPARAN)) { // super.method().
    consume(compiler, TK_DOT, "Invalid use of 'super'.");

    consume(compiler, TK_NAME, "Expected a method name after 'super'.");
    name = compiler->parser.previous.start;
    name_length = compiler->parser.previous.length;

    consume(compiler, TK_LPARAN, "Expected symbol '('.");

  } else { // super().
    name_length = (int) strlen(name);
  }

  if (compiler->parser.has_syntax_error)
    return;

  emitOpcode(compiler, OP_PUSH_THIS);
  moduleAddString(compiler->module, compiler->parser.vm, name, name_length, &index);
  _compileCall(compiler, OP_SUPER_CALL, index);
}

static void parsePrecedence(Compiler* compiler, Precedence precedence) {
  lexToken(compiler);
  if (compiler->parser.has_syntax_error)
    return;

  GrammarFn prefix = getRule(compiler->parser.previous.type)->prefix;

  if (prefix == NULL) {
    error(compiler, "invalid syntax");
    return;
  }

  // Make a "backup" of the l value before parsing next operators to
  // reset once it done.
  bool l_value = compiler->l_value;

  // Inside an expression no new difinition is allowed. We make a "backup"
  // here to prevent such and reset it once we're done.
  bool can_define = compiler->can_define;
  if (prefix != exprName)
    compiler->can_define = false;

  compiler->l_value = precedence <= PREC_LOWEST;
  prefix(compiler);

  // Prefix expression can be either allow or not allow a definition however
  // an infix expression can never be a definition.
  compiler->can_define = false;

  // The above expression cannot be a call '(', since call is an infix
  // operator. But could be true (ex: x = f()). we set is_last_call to false
  // here and if the next infix operator is call this will be set to true
  // once the call expression is parsed.
  compiler->is_last_call = false;

  while (getRule(compiler->parser.current.type)->precedence >= precedence) {
    lexToken(compiler);
    if (compiler->parser.has_syntax_error)
      return;

    _TokenType op = compiler->parser.previous.type;
    GrammarFn infix = getRule(op)->infix;

    infix(compiler);

    // TK_LPARAN '(' as infix is the call operator.
    compiler->is_last_call = (op == TK_LPARAN);
  }

  compiler->l_value = l_value;
  compiler->can_define = can_define;
}

/*****************************************************************************/
/* COMPILING                                                                 */
/*****************************************************************************/

// Add a global name constant and return its index.
// Globals are resolved at runtime by name.
static int compilerAddGlobalName(Compiler* compiler, const char* name, uint32_t length) {
  int index = 0;
  moduleAddString(compiler->module, compiler->parser.vm, name, length, &index);
  for (uint32_t i = 0; i < compiler->global_names.count; i++) {
    if (compiler->global_names.data[i] == (uint32_t) index)
      return index;
  }
  UintBufferWrite(&compiler->global_names, compiler->parser.vm, (uint32_t) index);
  return index;
}

// Add a local variable and return its index. Assumes the variable name is
// unique and not defined before in the current scope.
static int compilerAddVariable(Compiler* compiler, const char* name,
                               uint32_t length, int line) {
  // TODO: should I validate the name for pre-defined, etc?

  // Check if maximum variable count is reached.
  bool max_vars_reached = false;
  const char* var_type = ""; // For max variables reached error message.
  if (compiler->func->local_count >= MAX_VARIABLES) {
    max_vars_reached = true;
    var_type = "locals";
  }
  if (max_vars_reached) {
    semanticError(compiler, compiler->parser.previous,
                  "A module should contain at most %d %s.", MAX_VARIABLES, var_type);
    return -1;
  }

  if (compiler->func->local_count == compiler->func->local_capacity) {
    int old_capacity = compiler->func->local_capacity;
    compiler->func->local_capacity = (old_capacity < 8) ? 8 : old_capacity * 2;
    compiler->func->locals = (Local*) vmRealloc(
        compiler->parser.vm, compiler->func->locals, old_capacity * sizeof(Local),
        compiler->func->local_capacity * sizeof(Local));
  }
  Local* local = &compiler->func->locals[compiler->func->local_count];
  local->name = name;
  local->length = length;
  local->depth = compiler->scope_depth;
  local->is_upvalue = false;
  local->line = line;
  return compiler->func->local_count++;

  UNREACHABLE();
  return -1;
}

// Add a literal constant to module literals and return it's index.
static int compilerAddConstant(Compiler* compiler, Var value) {
  uint32_t index = moduleAddConstant(compiler->parser.vm, compiler->module, value);
  checkMaxConstantsReached(compiler, index);
  return (int) index;
}

// Enters inside a block.
static void compilerEnterBlock(Compiler* compiler) {
  compiler->scope_depth++;
}

// Change the stack size by the [num], if it's positive, the stack will
// grow otherwise it'll shrink.
static void compilerChangeStack(Compiler* compiler, int num) {
  compiler->func->stack_size += num;

  // If the compiler has error (such as undefined name), that will not popped
  // because of the semantic error but it'll be popped once the expression
  // parsing is done. So it's possible for negative size in error.
  ASSERT(compiler->parser.has_errors || compiler->func->stack_size >= 0, OOPS);

  if (compiler->func->stack_size > _FN->stack_size) {
    _FN->stack_size = compiler->func->stack_size;
  }
}

// Write instruction to pop all the locals at the current [depth] or higher,
// but it won't change the stack size of locals count because this function
// is called by break/continue statements at the middle of a scope, so we need
// those locals till the scope ends. This will returns the number of locals
// that were popped.
static int compilerPopLocals(Compiler* compiler, int depth) {
  ASSERT(depth > (int) DEPTH_GLOBAL, "Cannot pop global variables.");

  int local = compiler->func->local_count - 1;
  while (local >= 0 && compiler->func->locals[local].depth >= depth) {
    // Note: Do not use emitOpcode(compiler, OP_POP);
    // Because this function is called at the middle of a scope (break,
    // continue). So we need the pop instruction here but we still need the
    // locals to continue parsing the next statements in the scope. They'll
    // be popped once the scope is ended.

    if (compiler->func->locals[local].is_upvalue) {
      emitByte(compiler, OP_CLOSE_UPVALUE);
    } else {
      emitByte(compiler, OP_POP);
    }

    local--;
  }
  return (compiler->func->local_count - 1) - local;
}

// Exits a block.
static void compilerExitBlock(Compiler* compiler) {
  ASSERT(compiler->scope_depth > (int) DEPTH_GLOBAL, "Cannot exit toplevel.");

  // Discard all the locals at the current scope.
  int popped = compilerPopLocals(compiler, compiler->scope_depth);
  compiler->func->local_count -= popped;
  compiler->func->stack_size -= popped;
  compiler->scope_depth--;
}

static void compilerPushFunc(Compiler* compiler, Func* fn, Function* func, FuncType type) {
  fn->type = type;
  fn->outer_func = compiler->func;
  fn->local_count = 0;
  fn->local_capacity = 0;
  fn->locals = NULL;
  fn->stack_size = 0;
  fn->upvalue_count = 0;
  fn->upvalue_capacity = 0;
  fn->upvalues = NULL;
  fn->ptr = func;
  fn->depth = compiler->scope_depth;
  compiler->func = fn;
}

/*****************************************************************************/
/* COMPILING (EMIT BYTECODE)                                                 */
/*****************************************************************************/

// Emit a single byte and return it's index.
static int emitByte(Compiler* compiler, int byte) {
  ByteBufferWrite(&_FN->opcodes, compiler->parser.vm, (uint8_t) byte);
  UintBufferWrite(&_FN->oplines, compiler->parser.vm, compiler->parser.previous.line);
  return (int) _FN->opcodes.count - 1;
}

// Emit 2 bytes argument as big indian. return it's starting index.
static int emitShort(Compiler* compiler, int arg) {
  emitByte(compiler, (arg >> 8) & 0xff);
  return emitByte(compiler, arg & 0xff) - 1;
}

// Emits an instruction and update stack size (variable stack size opcodes
// should be handled).
static void emitOpcode(Compiler* compiler, Opcode opcode) {
  emitByte(compiler, (int) opcode);
  // If the opcode is OP_CALL the compiler should change the stack size
  // manually because we don't know that here.
  compilerChangeStack(compiler, opcode_info[opcode].stack);
}

// Jump back to the start of the loop.
static void emitLoopJump(Compiler* compiler) {
  emitOpcode(compiler, OP_LOOP);
  int offset = (int) _FN->opcodes.count - compiler->loop->start + 2;
  emitShort(compiler, offset);
}

static void emitAssignedOp(Compiler* compiler, _TokenType assignment) {
  // Emits the opcode and 1 (means true) as inplace operation.
#define EMIT_BINARY_OP_INPLACE(opcode) \
  do { \
    emitOpcode(compiler, opcode); \
    emitByte(compiler, 1); \
  } while (false)

  switch (assignment) {
    case TK_PLUSEQ:
      EMIT_BINARY_OP_INPLACE(OP_ADD);
      break;
    case TK_MINUSEQ:
      EMIT_BINARY_OP_INPLACE(OP_SUBTRACT);
      break;
    case TK_STAREQ:
      EMIT_BINARY_OP_INPLACE(OP_MULTIPLY);
      break;
    case TK_DIVEQ:
      EMIT_BINARY_OP_INPLACE(OP_DIVIDE);
      break;
    case TK_MODEQ:
      EMIT_BINARY_OP_INPLACE(OP_MOD);
      break;
    case TK_POWEQ:
      EMIT_BINARY_OP_INPLACE(OP_EXPONENT);
      break;
    case TK_ANDEQ:
      EMIT_BINARY_OP_INPLACE(OP_BIT_AND);
      break;
    case TK_OREQ:
      EMIT_BINARY_OP_INPLACE(OP_BIT_OR);
      break;
    case TK_XOREQ:
      EMIT_BINARY_OP_INPLACE(OP_BIT_XOR);
      break;
    case TK_SRIGHTEQ:
      EMIT_BINARY_OP_INPLACE(OP_BIT_RSHIFT);
      break;
    case TK_SLEFTEQ:
      EMIT_BINARY_OP_INPLACE(OP_BIT_LSHIFT);
      break;
    default:
      UNREACHABLE();
      break;
#undef EMIT_BINARY_OP_INPLACE
  }
}

static void emitFunctionEnd(Compiler* compiler) {
  // Don't use emitOpcode(compiler, OP_RETURN); Because it'll reduce the stack
  // size by -1, (return value will be popped). This return is implictly added
  // by the compiler.
  // Since we're returning from the end of the function, there'll always be a
  // null value at the base of the current call frame the reserved return
  // value slot.
  emitByte(compiler, OP_RETURN);

  emitOpcode(compiler, OP_END);
}

// Update a jump to an explicit target instruction index. The target may point
// backwards (loops) or forwards (branches) relative to the operand.
static void patchJumpTo(Compiler* compiler, int addr_index, int target) {
  int offset = target - (addr_index + 2 /*bytes index*/);
  ASSERT(offset >= 0 && offset < MAX_JUMP, "Too large address offset to jump to.");

  _FN->opcodes.data[addr_index] = (offset >> 8) & 0xff;
  _FN->opcodes.data[addr_index + 1] = offset & 0xff;
}

// Update the jump offset to point to the current instruction.
static void patchJump(Compiler* compiler, int addr_index) {
  patchJumpTo(compiler, addr_index, (int) _FN->opcodes.count);
}

// Update the size value for OP_PUSH_LIST instruction.
static void patchListSize(Compiler* compiler, int size_index, int size) {
  _FN->opcodes.data[size_index] = (size >> 8) & 0xff;
  _FN->opcodes.data[size_index + 1] = size & 0xff;
}

/*****************************************************************************/
/* COMPILING (PARSE TOPLEVEL)                                                */
/*****************************************************************************/

typedef enum {
  BLOCK_FUNC,
  BLOCK_LOOP,
  BLOCK_IF,
  BLOCK_ELSE,
  BLOCK_TRY,
  BLOCK_CATCH,
  BLOCK_FINALLY,
} BlockType;

static void compileStatement(Compiler* compiler);
static void compileBlockBody(Compiler* compiler, BlockType type);
static void compileNamedFunctionStatement(Compiler* compiler);
static void compileRaiseStatement(Compiler* compiler);
static void compileTryStatement(Compiler* compiler);

// Compile a class and return it's index in the module's types buffer.
static int compileClass(Compiler* compiler) {
  ASSERT(compiler->scope_depth == DEPTH_GLOBAL, OOPS);

  // Consume the name of the type.
  consume(compiler, TK_NAME, "Expected a class name.");
  const char* name = compiler->parser.previous.start;
  int name_len = compiler->parser.previous.length;
  int name_line = compiler->parser.previous.line;

  // Create a new class.
  int cls_index;
  VM* _vm = compiler->parser.vm;
  Class* cls = newClass(_vm, name, name_len, _vm->builtin_classes[vOBJECT],
                        compiler->module, NULL, &cls_index);
  vmPushTempRef(_vm, &cls->_super); // cls.
  compiler->parser.parsing_class = true;

  checkMaxConstantsReached(compiler, cls_index);

  bool has_parent = false;
  if (match(compiler, TK_LPARAN)) {
    skipNewLines(compiler);
    consume(compiler, TK_NAME, "Expected a parent class name.");
    if (!compiler->parser.has_syntax_error) {
      exprName(compiler); // Push the super class on the stack.
      has_parent = true;
    }
    skipNewLines(compiler);
    consume(compiler, TK_RPARAN, "Expected ')' after parent class name.");

  } else if (match(compiler, TK_IS)) {
    consume(compiler, TK_NAME, "Expected a parent class name.");
    if (!compiler->parser.has_syntax_error) {
      exprName(compiler); // Push the super class on the stack.
      has_parent = true;
    }
  }

  if (!has_parent) {
    // Implicitly inherit from 'Object' class.
    emitPushValue(compiler, NAME_BUILTIN_TY, (int) vOBJECT);
  }

  emitOpcode(compiler, OP_CREATE_CLASS);
  emitShort(compiler, cls_index);

  skipNewLines(compiler);
  if (match(compiler, TK_STRING)) {
    Token* str = &compiler->parser.previous;
    int index = compilerAddConstant(compiler, str->value);
    String* docstring = moduleGetStringAt(compiler->module, index);
    cls->docstring = docstring->data;
  }

  skipNewLines(compiler);
  while (!compiler->parser.has_syntax_error && !match(compiler, TK_END)) {
    if (match(compiler, TK_EOF)) {
      error(compiler, "Unexpected EOF while parsing class.");
      break;
    }

    // At the top level the stack size should be 1 -- the class, before and
    // after compiling the class.
    ASSERT(compiler->parser.has_errors || compiler->func->stack_size == 1, OOPS);

    consume(compiler, TK_FUNCTION, "Expected method definition.");
    if (compiler->parser.has_syntax_error)
      break;

    compileFunction(compiler, FUNC_METHOD);
    if (compiler->parser.has_syntax_error)
      break;

    // At the top level the stack size should be 1 -- the class, before and
    // after compiling the class.
    ASSERT(compiler->parser.has_errors || compiler->func->stack_size == 1, OOPS);

    skipNewLines(compiler);
  }

  int global_index = compilerAddGlobalName(compiler, name, name_len);
  emitStoreValue(compiler, NAME_GLOBAL_VAR, global_index);
  emitOpcode(compiler, OP_POP); // Pop the class.

  compiler->parser.parsing_class = false;
  vmPopTempRef(_vm); // cls.

  return cls_index;
}

// Match operator mathod definition. This will match the operator overloading
// method syntax of ruby.
static bool matchOperatorMethod(Compiler* compiler, const char** name,
                                int* length, int* argc) {
  ASSERT((name != NULL) && (length != NULL) && (argc != NULL), OOPS);
#define _RET(_name, _argc) \
  do { \
    *name = _name; \
    *length = (int) strlen(_name); \
    *argc = _argc; \
    return true; \
  } while (false)

  if (match(compiler, TK_PLUS)) {
    if (match(compiler, TK_THIS))
      _RET("+this", 0);
    else
      _RET("+", 1);
  }
  if (match(compiler, TK_MINUS)) {
    if (match(compiler, TK_THIS))
      _RET("-this", 0);
    else
      _RET("-", 1);
  }
  if (match(compiler, TK_TILD)) {
    if (match(compiler, TK_THIS))
      _RET("~this", 0);
    error(compiler, "Expected keyword this for unary operator definition.");
    return false;
  }
  if (match(compiler, TK_NOT)) {
    if (match(compiler, TK_THIS))
      _RET("!this", 0);
    error(compiler, "Expected keyword this for unary operator definition.");
    return false;
  }
  if (match(compiler, TK_LBRACKET)) {
    if (match(compiler, TK_RBRACKET)) {
      if (match(compiler, TK_EQ))
        _RET("[]=", 2);
      _RET("[]", 1);
    }
    error(compiler, "Invalid operator method symbol.");
    return false;
  }

  if (match(compiler, TK_PLUSEQ))
    _RET("+=", 1);
  if (match(compiler, TK_MINUSEQ))
    _RET("-=", 1);
  if (match(compiler, TK_STAR))
    _RET("*", 1);
  if (match(compiler, TK_STAREQ))
    _RET("*=", 1);
  if (match(compiler, TK_FSLASH))
    _RET("/", 1);
  if (match(compiler, TK_STARSTAR))
    _RET("**", 1);
  if (match(compiler, TK_DIVEQ))
    _RET("/=", 1);
  if (match(compiler, TK_PERCENT))
    _RET("%", 1);
  if (match(compiler, TK_MODEQ))
    _RET("%=", 1);
  if (match(compiler, TK_POWEQ))
    _RET("**=", 1);
  if (match(compiler, TK_AMP))
    _RET("&", 1);
  if (match(compiler, TK_ANDEQ))
    _RET("&=", 1);
  if (match(compiler, TK_PIPE))
    _RET("|", 1);
  if (match(compiler, TK_OREQ))
    _RET("|=", 1);
  if (match(compiler, TK_CARET))
    _RET("^", 1);
  if (match(compiler, TK_XOREQ))
    _RET("^=", 1);
  if (match(compiler, TK_SLEFT))
    _RET("<<", 1);
  if (match(compiler, TK_SLEFTEQ))
    _RET("<<=", 1);
  if (match(compiler, TK_SRIGHT))
    _RET(">>", 1);
  if (match(compiler, TK_SRIGHTEQ))
    _RET(">>=", 1);
  if (match(compiler, TK_EQEQ))
    _RET("==", 1);
  if (match(compiler, TK_GT))
    _RET(">", 1);
  if (match(compiler, TK_LT))
    _RET("<", 1);
  if (match(compiler, TK_DOTDOT))
    _RET("..", 1);
  if (match(compiler, TK_IN))
    _RET("in", 1);

  return false;
#undef _RET
}

// Compile a function, if it's a literal function after this call a closure of
// the function will be at the stack top, toplevel functions will be assigned
// to a global variable and popped, and methods will be bind to the class and
// popped.
static void compileFunction(Compiler* compiler, FuncType fn_type) {
  const char* name = "(?)"; // Setting "(?)" in case of syntax errors.
  int name_length = 3;

  // If it's an operator method the bellow value will set to a positive value
  // (the argc of the method) it requires to throw a compile time error.
  int operator_argc = -2;

  if (fn_type != FUNC_LITERAL) {
    if (match(compiler, TK_NAME)) {
      name = compiler->parser.previous.start;
      name_length = compiler->parser.previous.length;

    } else if (fn_type == FUNC_METHOD
               && matchOperatorMethod(compiler, &name, &name_length, &operator_argc)) {
      // Check if any error has been set by operator definition.
    } else if (!compiler->parser.has_syntax_error) {
      error(compiler, "Expected a function name.");
    }

  } else {
    name = LITERAL_FN_NAME;
    name_length = (int) strlen(name);
  }

  if (compiler->parser.has_syntax_error)
    return;

  // The function will register itself in the owner's constant pool and it's
  // GC root so we don't need to push it to temp references.
  int fn_index;
  Function* func = newFunction(compiler->parser.vm, name, name_length,
                               compiler->module, false, NULL, &fn_index);

  func->is_method = (fn_type == FUNC_METHOD || fn_type == FUNC_CONSTRUCTOR);

  checkMaxConstantsReached(compiler, fn_index);

  // Only to be used by the toplevle function to define itself on the globals
  // of the module.
  int global_index = -1;

  if (fn_type == FUNC_TOPLEVEL) {
    ASSERT(compiler->scope_depth == DEPTH_GLOBAL, OOPS);
    int name_line = compiler->parser.previous.line;
    global_index = compilerAddGlobalName(compiler, name, name_length);
  }

  if (fn_type == FUNC_METHOD && strncmp(name, LITS__init, name_length) == 0) {
    fn_type = FUNC_CONSTRUCTOR;
  }

  Func curr_fn;
  compilerPushFunc(compiler, &curr_fn, func, fn_type);

  int argc = 0;
  compilerEnterBlock(compiler); // Parameter depth.

  // Parameter list is optional.
  if (match(compiler, TK_LPARAN) && !match(compiler, TK_RPARAN)) {
    do {
      skipNewLines(compiler);

      consume(compiler, TK_NAME, "Expected a parameter name.");
      argc++;

      const char* param_name = compiler->parser.previous.start;
      uint32_t param_len = compiler->parser.previous.length;

      // TODO: move this to a functions.
      bool predefined = false;
      for (int i = compiler->func->local_count - 1; i >= 0; i--) {
        Local* local = &compiler->func->locals[i];
        if (local->length == param_len && strncmp(local->name, param_name, param_len) == 0) {
          predefined = true;
          break;
        }
      }
      if (predefined) {
        semanticError(compiler, compiler->parser.previous, "Multiple definition of a parameter.");
      }

      int index = compilerAddVariable(compiler, param_name, param_len,
                                      compiler->parser.previous.line);

      // parameter with default value
      // function foo(a=expr) compile into: if (a != null) then a = expr end
      if (match(compiler, TK_EQ)) {
        emitPushValue(compiler, NAME_LOCAL_VAR, index);
        emitOpcode(compiler, OP_PUSH_NULL);
        emitOpcode(compiler, OP_EQEQ);
        emitOpcode(compiler, OP_JUMP_IF_NOT);
        int ifpatch = emitShort(compiler, 0xffff); //< Will be patched.
        compileExpression(compiler);
        emitStoreValue(compiler, NAME_LOCAL_VAR, index);
        emitOpcode(compiler, OP_POP);
        patchJump(compiler, ifpatch);
      }

    } while (match(compiler, TK_COMMA));

    skipNewLines(compiler); // \n is allowed both after '(' and before ')'.
    consume(compiler, TK_RPARAN, "Expected ')' after parameter list.");
  }

  if (operator_argc >= 0 && argc != operator_argc) {
    semanticError(compiler, compiler->parser.previous,
                  "Expected exactly %d parameters.", operator_argc);
  }

  func->arity = argc;
  compilerChangeStack(compiler, argc);

  skipNewLines(compiler);
  if (match(compiler, TK_STRING)) {
    Token* str = &compiler->parser.previous;
    int index = compilerAddConstant(compiler, str->value);
    String* docstring = moduleGetStringAt(compiler->module, index);
    func->docstring = docstring->data;
  }

  compileBlockBody(compiler, BLOCK_FUNC);

  if (fn_type == FUNC_CONSTRUCTOR) {
    emitOpcode(compiler, OP_PUSH_THIS);
    emitOpcode(compiler, OP_RETURN);
  }

  consume(compiler, TK_END, "Expected 'end' after function definition end.");
  compilerExitBlock(compiler); // Parameter depth.
  emitFunctionEnd(compiler);

#if DUMP_BYTECODE
  // FIXME:
  // Forward patch are pending so we can't dump constant value that
  // needs to be patched.
  // dumpFunctionCode(compiler->parser.vm, compiler->func->ptr);
#endif

  compiler->func = compiler->func->outer_func;

  // Note: Now we're at the outer function of this function (we popped the
  // current function compiler above), and the below emit calls will write to
  // the outer function. If it's a literal function, we need to push a closure
  // of it on the stack.
  emitOpcode(compiler, OP_PUSH_CLOSURE);
  emitShort(compiler, fn_index);

  // Capture the upvalues when the closure is created.
  for (int i = 0; i < curr_fn.ptr->upvalue_count; i++) {
    emitByte(compiler, (curr_fn.upvalues[i].is_immediate) ? 1 : 0);
    emitShort(compiler, curr_fn.upvalues[i].index);
  }

  // Free allocations for the popped function.
  if (curr_fn.locals != NULL) {
    DEALLOCATE_ARRAY(compiler->parser.vm, curr_fn.locals, Local, curr_fn.local_capacity);
  }
  if (curr_fn.upvalues != NULL) {
    DEALLOCATE_ARRAY(compiler->parser.vm, curr_fn.upvalues, UpvalueInfo, curr_fn.upvalue_capacity);
  }

  if (fn_type == FUNC_TOPLEVEL) {
    emitStoreValue(compiler, NAME_GLOBAL_VAR, global_index);
    emitOpcode(compiler, OP_POP);

  } else if (fn_type == FUNC_METHOD || fn_type == FUNC_CONSTRUCTOR) {
    // Bind opcode will also pop the method so, we shouldn't do it here.
    emitOpcode(compiler, OP_BIND_METHOD);
  }
}

// Finish a block body.
static void compileBlockBody(Compiler* compiler, BlockType type) {
  compilerEnterBlock(compiler);

  if (type == BLOCK_IF) {
    consumeStartBlock(compiler, TK_THEN);
    skipNewLines(compiler);

  } else if (type == BLOCK_ELSE) {
    skipNewLines(compiler);

  } else if (type == BLOCK_FUNC || type == BLOCK_TRY || type == BLOCK_CATCH
             || type == BLOCK_FINALLY) {
    // Function and exception blocks don't require a 'do' or 'then' delimiter
    // to enter; both single-line and multiline forms are supported.
    skipNewLines(compiler);

  } else {
    // For/While loop block body delimiter is 'do'.
    consumeStartBlock(compiler, TK_DO);
    skipNewLines(compiler);
  }

  _TokenType next = peek(compiler);
  while (!(next == TK_END || next == TK_EOF
           || ((type == BLOCK_IF) && (next == TK_ELSE || next == TK_ELIF))
           || ((type == BLOCK_TRY || type == BLOCK_CATCH)
               && (next == TK_CATCH || next == TK_FINALLY)))) {
    compileStatement(compiler);
    skipNewLines(compiler);

    next = peek(compiler);
  }

  compilerExitBlock(compiler);
}

// Parse import path syntax into a string constant used by bytecode.
//
// Compile phase does not resolve filesystem paths or normalize separators;
// runtime import/searchers are responsible for path handling.
//
//   ex: import foo.bar.baz   // => "foo.bar.baz"   => return token 'baz'
// Returns the index of the path string in the constant table.
// Returns the index of the path string in the constant table.
static int compileImportPath(Compiler* compiler, Token* name_token, bool* is_wildcard) {
  VM* vm = compiler->parser.vm;
  ByteBuffer buff;
  ByteBufferInit(&buff);
  *is_wildcard = false;
  Token tkmodule = makeErrToken(&compiler->parser);

  if (peek(compiler) == TK_STRING) {
    consume(compiler, TK_STRING, "Expected a name after 'import'.");
    tkmodule = compiler->parser.previous;
    Token* value = &compiler->parser.previous;

    // Adjust token to skip quotes
    String* str = (String*) AS_OBJ(value->value);
    int seg_start = 0;
    int seg_len = (int) str->length;
    // Wildcard import syntax is language-level (".*").
    // Filesystem separator concerns are handled at runtime.
    if (seg_len >= 2 && str->data[seg_len - 1] == '*' && str->data[seg_len - 2] == '.') {
      *is_wildcard = true;
      seg_len -= 2;
    }
    for (int i = seg_len - 1; i >= 0; i--) {
      if (str->data[i] == '/' || str->data[i] == '.') {
        seg_start = i + 1;
        seg_len = seg_len - seg_start;
        break;
      }
    }
    tkmodule.start += 1 + seg_start;
    tkmodule.length = seg_len;
    *name_token = tkmodule;

    for (uint32_t i = 0; i < str->length; i++) {
      char c = str->data[i];
      ByteBufferWrite(&buff, vm, c);
    }
  } else {
    bool first = true;
    do {
      if (match(compiler, TK_STAR)) {
        *is_wildcard = true;
        if (!first)
          ByteBufferWrite(&buff, vm, '.');
        ByteBufferWrite(&buff, vm, '*');
        break;
      }

      consume(compiler, TK_NAME, "Expected a module name");
      if (compiler->parser.has_syntax_error)
        break;
      tkmodule = compiler->parser.previous;

      if (!first)
        ByteBufferWrite(&buff, vm, '.');
      ByteBufferAddString(&buff, vm, tkmodule.start, tkmodule.length);
      first = false;

    } while (match(compiler, TK_DOT));
    *name_token = tkmodule;
  }

  ByteBufferWrite(&buff, vm, '\0');

  if (compiler->parser.has_syntax_error) {
    ByteBufferClear(&buff, vm);
    return -1;
  }

  int index = 0;
  // Use buff.count - 1 because we explicitly wrote \0
  moduleAddString(compiler->module, vm, (const char*) buff.data, buff.count - 1, &index);
  ByteBufferClear(&buff, vm);
  return index;
}

static void compileWildcardImport(Compiler* compiler, int path_idx) {
  compiler->parser.has_wildcard_import = true;
  emitOpcode(compiler, OP_IMPORT_WILDCARD);
  emitShort(compiler, path_idx);
}

// import module1 [as alias1 [, module2 [as alias2 ...]]
void compileRegularImport(Compiler* compiler) {
  ASSERT(compiler->scope_depth == DEPTH_GLOBAL, OOPS);

  do {
    Token name_tk;
    bool wildcard = false;
    int path_idx = compileImportPath(compiler, &name_tk, &wildcard);
    if (path_idx == -1)
      return;

    if (wildcard) {
      if (match(compiler, TK_AS)) {
        errorAtCurrent(compiler, "Cannot alias a wildcard import.");
      }
      compileWildcardImport(compiler, path_idx);
    } else {
      emitOpcode(compiler, OP_IMPORT);
      emitShort(compiler, path_idx);

      if (match(compiler, TK_AS)) {
        consume(compiler, TK_NAME, "Expected a name after 'as'.");
        if (!compiler->parser.has_syntax_error)
          name_tk = compiler->parser.previous;
      }

      int global_index = compilerAddGlobalName(compiler, name_tk.start, name_tk.length);
      emitStoreGlobal(compiler, global_index);
      emitOpcode(compiler, OP_POP);
    }

  } while (match(compiler, TK_COMMA) && (skipNewLines(compiler), true));

  // Always end the import statement.
  consumeEndStatement(compiler);
}

static void compileFromImport(Compiler* compiler) {
  ASSERT(compiler->scope_depth == DEPTH_GLOBAL, OOPS);

  Token tkmodule;
  bool wildcard = false;
  int path_idx = compileImportPath(compiler, &tkmodule, &wildcard);

  if (path_idx == -1)
    return;
  if (wildcard) {
    errorAtCurrent(compiler, "Cannot use wildcard in path of 'from' import.");
    return;
  }

  consume(compiler, TK_IMPORT, "Expected keyword 'import'.");
  if (compiler->parser.has_syntax_error)
    return;

  if (match(compiler, TK_STAR)) {
    compileWildcardImport(compiler, path_idx);
    consumeEndStatement(compiler);
    return;
  }

  emitOpcode(compiler, OP_IMPORT);
  emitShort(compiler, path_idx);

  // At this point the module would be on the stack before executing the next
  // instruction.

  do {
    // Consume the symbol name to import from the module.
    consume(compiler, TK_NAME, "Expected symbol to import.");
    if (compiler->parser.has_syntax_error)
      return;
    Token tkname = compiler->parser.previous;

    // Add the name of the symbol to the constant pool.
    int name_index = 0;
    moduleAddString(compiler->module, compiler->parser.vm, tkname.start,
                    tkname.length, &name_index);

    // Don't pop the lib since it'll be used for the next entry.
    emitOpcode(compiler, OP_GET_ATTRIB_KEEP);
    emitShort(compiler, name_index); //< Name of the attrib.

    // Check if it has an alias.
    if (match(compiler, TK_AS)) {
      consume(compiler, TK_NAME, "Expected a name after 'as'.");
      tkname = compiler->parser.previous;
    }

    int global_index = compilerAddGlobalName(compiler, tkname.start, tkname.length);

    emitStoreGlobal(compiler, global_index);
    emitOpcode(compiler, OP_POP);

  } while (match(compiler, TK_COMMA) && (skipNewLines(compiler), true));

  // Done getting all the attributes, now pop the lib from the stack.
  emitOpcode(compiler, OP_POP);

  // Always end the import statement.
  consumeEndStatement(compiler);
}

// Compiles an expression. An expression will result a value on top of the
// stack.
static void compileExpression(Compiler* compiler) {
  parsePrecedence(compiler, PREC_LOWEST);
}

// Same as compileExpression, but set `can_define` to false.
static void compilePureExpression(Compiler* compiler) {
  bool can_define = compiler->can_define;
  compiler->can_define = false;
  // compileExpression(compiler); //< Condition.
  parsePrecedence(compiler, PREC_LOWEST);
  compiler->can_define = can_define;
}

static void compileIfStatement(Compiler* compiler, bool elif) {
  skipNewLines(compiler);
  compilePureExpression(compiler); //< Condition.

  emitOpcode(compiler, OP_JUMP_IF_NOT);
  int ifpatch = emitShort(compiler, 0xffff); //< Will be patched.

  compileBlockBody(compiler, BLOCK_IF);

  if (match(compiler, TK_ELIF)) {
    // Jump pass else.
    emitOpcode(compiler, OP_JUMP);
    int exit_jump = emitShort(compiler, 0xffff); //< Will be patched.

    // if (false) jump here.
    patchJump(compiler, ifpatch);

    compilerEnterBlock(compiler);
    compileIfStatement(compiler, true);
    compilerExitBlock(compiler);

    patchJump(compiler, exit_jump);

  } else if (match(compiler, TK_ELSE)) {
    // Jump pass else.
    emitOpcode(compiler, OP_JUMP);
    int exit_jump = emitShort(compiler, 0xffff); //< Will be patched.

    patchJump(compiler, ifpatch);
    compileBlockBody(compiler, BLOCK_ELSE);
    patchJump(compiler, exit_jump);

  } else {
    patchJump(compiler, ifpatch);
  }

  // elif will not consume the 'end' keyword as it'll be leaved to be consumed
  // by it's 'if'.
  if (!elif) {
    skipNewLines(compiler);
    consume(compiler, TK_END, "Expected 'end' after statement end.");
  }
}

static void compileWhileStatement(Compiler* compiler) {
  Loop loop;
  loop.start = (int) _FN->opcodes.count;
  loop.patch_count = 0;
  loop.outer_loop = compiler->loop;
  loop.depth = compiler->scope_depth;
  compiler->loop = &loop;

  compilePureExpression(compiler); //< Condition.

  emitOpcode(compiler, OP_JUMP_IF_NOT);
  int whilepatch = emitShort(compiler, 0xffff); //< Will be patched.

  compileBlockBody(compiler, BLOCK_LOOP);

  emitLoopJump(compiler);
  patchJump(compiler, whilepatch);

  // Patch break statement.
  for (int i = 0; i < compiler->loop->patch_count; i++) {
    patchJump(compiler, compiler->loop->patches[i]);
  }
  compiler->loop = loop.outer_loop;

  skipNewLines(compiler);
  consume(compiler, TK_END, "Expected 'end' after statement end.");
}

static void compileForStatement(Compiler* compiler) {
  compilerEnterBlock(compiler);
  consume(compiler, TK_NAME, "Expected an iterator name.");

  // Unlike functions local variable could shadow a name.
  const char* iter_name = compiler->parser.previous.start;
  int iter_len = compiler->parser.previous.length;
  int iter_line = compiler->parser.previous.line;

  consume(compiler, TK_IN, "Expected 'in' after iterator name.");

  // Compile and store sequence.
  compilerAddVariable(compiler, "@Sequence", 9, iter_line); // Sequence

  compilePureExpression(compiler); //< Condition.

  // Add iterator to locals and initialize it to null.
  compilerAddVariable(compiler, "@iterator", 9, iter_line); // Iterator.
  emitOpcode(compiler, OP_PUSH_NULL);

  // Add the iteration value. It'll be updated to each element in an array of
  // each character in a string etc.
  compilerAddVariable(compiler, iter_name, iter_len, iter_line); // Iter value.
  emitOpcode(compiler, OP_PUSH_NULL);

  // Start the iteration, and check if the sequence is iterable.
  emitOpcode(compiler, OP_ITER_TEST);

  Loop loop;
  loop.start = (int) _FN->opcodes.count;
  loop.patch_count = 0;
  loop.outer_loop = compiler->loop;
  loop.depth = compiler->scope_depth;
  compiler->loop = &loop;

  // Compile next iteration.
  emitOpcode(compiler, OP_ITER);
  int forpatch = emitShort(compiler, 0xffff);

  compileBlockBody(compiler, BLOCK_LOOP);

  emitLoopJump(compiler);        //< Loop back to iteration.
  patchJump(compiler, forpatch); //< Patch exit iteration address.

  // Patch break statement.
  for (int i = 0; i < compiler->loop->patch_count; i++) {
    patchJump(compiler, compiler->loop->patches[i]);
  }
  compiler->loop = loop.outer_loop;

  skipNewLines(compiler);
  consume(compiler, TK_END, "Expected 'end' after statement end.");
  compilerExitBlock(compiler); //< Iterator scope.
}

// Compiles a statement. Assignment could be an assignment statement or a new
// variable declaration, which will be handled.
static void compileStatement(Compiler* compiler) {
  // is_temporary will be set to true if the statement is an temporary
  // expression, it'll used to be pop from the stack.
  bool is_temporary = false;

  // This will be set to true if the statement is an expression. It'll used to
  // print it's value when running in REPL mode.
  bool is_expression = false;

  if (peek(compiler) == TK_FUNCTION && compiler->parser.next.type == TK_NAME) {
    lexToken(compiler); // Consume TK_FUNCTION.
    compileNamedFunctionStatement(compiler);

  } else if (match(compiler, TK_BREAK)) {
    if (compiler->loop == NULL) {
      error(compiler, "Cannot use 'break' outside a loop.");
      return;
    }

    ASSERT(compiler->loop->patch_count < MAX_BREAK_PATCH,
           "Too many break statements (" STRINGIFY(MAX_BREAK_PATCH) ").");

    consumeEndStatement(compiler);
    // Pop all the locals at the loop's body depth.
    compilerPopLocals(compiler, compiler->loop->depth + 1);

    emitOpcode(compiler, OP_BREAK);
    int patch = emitShort(compiler, 0xffff); //< Will be patched.
    compiler->loop->patches[compiler->loop->patch_count++] = patch;

  } else if (match(compiler, TK_CONTINUE)) {
    if (compiler->loop == NULL) {
      error(compiler, "Cannot use 'continue' outside a loop.");
      return;
    }

    consumeEndStatement(compiler);
    // Pop all the locals at the loop's body depth.
    compilerPopLocals(compiler, compiler->loop->depth + 1);

    emitOpcode(compiler, OP_CONTINUE);
    int continue_offset = (int) _FN->opcodes.count - compiler->loop->start + 2;
    emitShort(compiler, continue_offset);

  } else if (match(compiler, TK_RETURN)) {
    if (compiler->scope_depth == DEPTH_GLOBAL
        && !(compiler->options && compiler->options->runtime)) {
      error(compiler, "Invalid 'return' outside a function.");
      return;
    }

    if (matchEndStatement(compiler)) {
      // Constructors will return this.
      if (compiler->func->type == FUNC_CONSTRUCTOR) {
        emitOpcode(compiler, OP_PUSH_THIS);
      } else {
        emitOpcode(compiler, OP_PUSH_NULL);
      }

      emitOpcode(compiler, OP_RETURN);

    } else {
      if (compiler->func->type == FUNC_CONSTRUCTOR) {
        error(compiler, "Cannor 'return' a value from constructor.");
      }

      compilePureExpression(compiler); //< Condition.

      // If the last expression parsed with compileExpression() is a call
      // is_last_call would be true by now.
      if (compiler->is_last_call && compiler->try_depth == 0) {
        // Tail call optimization disabled at debug mode.
        if (compiler->options && compiler->options->debug) {
          ASSERT(_FN->opcodes.count >= 2, OOPS); // OP_CALL, argc
          ASSERT(_FN->opcodes.data[_FN->opcodes.count - 2] == OP_CALL, OOPS);
          _FN->opcodes.data[_FN->opcodes.count - 2] = OP_TAIL_CALL;
        }
      }

      consumeEndStatement(compiler);
      emitOpcode(compiler, OP_RETURN);
    }
  } else if (match(compiler, TK_RAISE)) {
    compileRaiseStatement(compiler);

  } else if (match(compiler, TK_TRY)) {
    compileTryStatement(compiler);

  } else if (match(compiler, TK_IF)) {
    compileIfStatement(compiler, false);

  } else if (match(compiler, TK_WHILE)) {
    compileWhileStatement(compiler);

  } else if (match(compiler, TK_FOR)) {
    compileForStatement(compiler);

  } else {
    compiler->new_local = false;
    compileExpression(compiler);
    consumeEndStatement(compiler);

    is_expression = true;
    if (!compiler->new_local)
      is_temporary = true;

    compiler->new_local = false;
  }

  // If running REPL mode, print the expression's evaluated value.
  if (compiler->options && compiler->options->repl_mode
      && compiler->func->ptr == compiler->module->body->fn
      && is_expression /*&& compiler->scope_depth == DEPTH_GLOBAL*/) {
    emitOpcode(compiler, OP_REPL_PRINT);
  }

  if (is_temporary)
    emitOpcode(compiler, OP_POP);
}

// Compiles `raise <expression>`. The expression must evaluate to an instance
// of a class in the BaseException hierarchy; that is validated at runtime.
static void compileRaiseStatement(Compiler* compiler) {
  skipNewLines(compiler);
  compilePureExpression(compiler);
  emitOpcode(compiler, OP_RAISE);
  consumeEndStatement(compiler);
}

// Compiles the complete try/catch/finally construct.
//
//   try <body> catch Class as name <body> ... [finally <body>] end
//
// Catch class expressions are evaluated when the try is entered, so the VM can
// match a raised instance against actual class objects (and their inheritance
// chain) without relying on names.
static void compileTryStatement(Compiler* compiler) {
  VM* vm = compiler->parser.vm;

  typedef struct {
    Token class_tk;
    Token name_tk;
    int handler_patch;
    int handler_ip;
  } CatchInfo;

  CatchInfo* catches = NULL;
  int catch_count = 0;
  int catch_capacity = 0;

  compiler->try_depth++;

  // The compiler is single pass and consumes tokens in source order: the
  // protected body appears before the catch headers, but the class values must
  // be evaluated before the body is entered. Do a light lookahead over the
  // tokens (nesting aware), record the header tokens, then restore the parser
  // and emit the real bytecode in the correct order.
  Parser saved_parser = compiler->parser;
  bool scan_incomplete = false;
  int nesting = 0;
  for (;;) {
    // Inspect the token the real compiler would see next, then advance. The
    // first token of the try body is therefore included in the scan as well
    // (important for `try catch ... end` with an empty body).
    _TokenType t = peek(compiler);
    if (t == TK_EOF) {
      // In the REPL this is simply an unfinished block: ask for the next line
      // instead of reporting a finished but invalid program.
      markNeedMoreLines(compiler);
      scan_incomplete = true;
      error(compiler, "Unexpected EOF while parsing try statement.");
      break;
    }

    bool scan_failed = false;
    if (t == TK_TRY || t == TK_IF || t == TK_WHILE || t == TK_FOR
        || t == TK_FUNCTION || t == TK_CLASS) {
      // Nested block openers always consume their own 'end'.
      nesting++;
      lexToken(compiler);
    } else if (t == TK_END) {
      nesting--;
      lexToken(compiler);
      if (nesting < 0)
        break; //< The 'end' closing this try statement.
      scan_failed = compiler->parser.has_syntax_error;
    } else if (nesting == 0 && t == TK_CATCH) {
      lexToken(compiler); //< Exception class name.
      Token class_tk = compiler->parser.current;
      if (class_tk.type == TK_EOF)
        scan_incomplete = true;
      if (class_tk.type != TK_NAME) {
        if (class_tk.type == TK_EOF)
          markNeedMoreLines(compiler);
        errorAtCurrent(compiler, "Expected an exception class name after 'catch'.");
        scan_failed = true;
      } else {
        lexToken(compiler); //< 'as'.
        if (compiler->parser.current.type == TK_EOF)
          scan_incomplete = true;
        if (compiler->parser.current.type != TK_AS) {
          if (compiler->parser.current.type == TK_EOF)
            markNeedMoreLines(compiler);
          errorAtCurrent(compiler, "Expected 'as' after exception class.");
          scan_failed = true;
        } else {
          lexToken(compiler); //< Exception variable name.
          Token name_tk = compiler->parser.current;
          if (name_tk.type == TK_EOF)
            scan_incomplete = true;
          if (name_tk.type != TK_NAME) {
            if (name_tk.type == TK_EOF)
              markNeedMoreLines(compiler);
            errorAtCurrent(compiler, "Expected an exception variable name after 'as'.");
            scan_failed = true;
          } else {
            if (catch_count == catch_capacity) {
              int old_capacity = catch_capacity;
              catch_capacity = (old_capacity < 4) ? 4 : old_capacity * 2;
              catches = (CatchInfo*) vmRealloc(vm, catches,
                                               (size_t) old_capacity * sizeof(CatchInfo),
                                               (size_t) catch_capacity * sizeof(CatchInfo));
            }
            catches[catch_count].class_tk = class_tk;
            catches[catch_count].name_tk = name_tk;
            catch_count++;
            lexToken(compiler); //< Move past the exception variable name.
          }
        }
      }
      scan_failed = scan_failed || compiler->parser.has_syntax_error;
    } else {
      lexToken(compiler);
      scan_failed = compiler->parser.has_syntax_error;
    }

    if (scan_failed)
      break;
  }

  bool scan_error = compiler->parser.has_syntax_error || compiler->parser.has_errors
                    || saved_parser.has_errors;
  bool scan_need_more_lines = compiler->parser.need_more_lines || scan_incomplete;
  compiler->parser = saved_parser;
  compiler->parser.has_syntax_error = scan_error;
  compiler->parser.has_errors = scan_error;
  // The lookahead runs on a copy of the parser; carry the incompleteness back
  // so compile() can request another line instead of reporting a syntax error.
  if (scan_need_more_lines)
    markNeedMoreLines(compiler);

  if (compiler->parser.has_syntax_error) {
    if (catches != NULL)
      vmRealloc(vm, catches, (size_t) catch_capacity * sizeof(CatchInfo), 0);
    compiler->try_depth--;
    return;
  }

  // Push each catch class. Name lookup is identical to a normal expression's
  // name lookup, so built in, global and local classes all work here.
  for (int i = 0; i < catch_count; i++) {
    Token* tk = &catches[i].class_tk;
    NameSearchResult result = compilerSearchName(compiler, tk->start, tk->length);
    if (result.type == NAME_NOT_DEFINED) {
      int index = 0;
      moduleAddString(compiler->module, compiler->parser.vm, tk->start, tk->length, &index);
      emitOpcode(compiler, OP_PUSH_GLOBAL_NAME);
      emitShort(compiler, index);
    } else {
      emitPushValue(compiler, result.type, result.index);
    }
  }

  emitOpcode(compiler, OP_PUSH_TRY);
  compilerChangeStack(compiler, -catch_count); //< Class values are popped.

  emitByte(compiler, catch_count);
  for (int i = 0; i < catch_count; i++) {
    catches[i].handler_patch = emitShort(compiler, 0xffff);
  }
  int finally_patch = emitShort(compiler, 0xffff);
  int after_patch = emitShort(compiler, 0xffff);

  // Protected body.
  compileBlockBody(compiler, BLOCK_TRY);
  emitOpcode(compiler, OP_TRY_END);
  int body_end_patch = emitShort(compiler, 0xffff);

  // Catch handlers, in declaration order.
  for (int i = 0; i < catch_count; i++) {
    if (compiler->parser.has_syntax_error)
      break;

    consume(compiler, TK_CATCH, "Expected 'catch'.");
    consume(compiler, TK_NAME, "Expected an exception class name after 'catch'.");
    if (compiler->parser.has_syntax_error)
      break;
    consume(compiler, TK_AS, "Expected 'as' after exception class.");
    if (compiler->parser.has_syntax_error)
      break;
    consume(compiler, TK_NAME, "Expected an exception variable name after 'as'.");
    if (compiler->parser.has_syntax_error)
      break;

    catches[i].name_tk = compiler->parser.previous;
    catches[i].handler_ip = (int) _FN->opcodes.count;

    // The exception instance is pushed by the VM when this handler is chosen,
    // and becomes the handler's local variable.
    emitOpcode(compiler, OP_PUSH_EXCEPTION);
    compilerEnterBlock(compiler);
    compilerAddVariable(compiler, catches[i].name_tk.start,
                        (uint32_t) catches[i].name_tk.length, catches[i].name_tk.line);

    skipNewLines(compiler);
    _TokenType next = peek(compiler);
    while (!(next == TK_END || next == TK_EOF || next == TK_CATCH || next == TK_FINALLY)) {
      compileStatement(compiler);
      skipNewLines(compiler);
      next = peek(compiler);
    }

    compilerExitBlock(compiler);
    emitOpcode(compiler, OP_TRY_END);
    int handler_end_patch = emitShort(compiler, 0xffff);

    patchJumpTo(compiler, catches[i].handler_patch, catches[i].handler_ip);
    // Reuse the field to remember the handler's own end patch; it is patched
    // once the finally/after addresses are known.
    catches[i].handler_patch = handler_end_patch;
  }

  if (compiler->parser.has_syntax_error) {
    vmRealloc(vm, catches, (size_t) catch_capacity * sizeof(CatchInfo), 0);
    compiler->try_depth--;
    return;
  }

  // Optional finally block, always run on every exit path.
  int finally_ip = -1;
  if (match(compiler, TK_FINALLY)) {
    finally_ip = (int) _FN->opcodes.count;
    compileBlockBody(compiler, BLOCK_FINALLY);
    emitOpcode(compiler, OP_END_FINALLY);
  }

  int after_ip = (int) _FN->opcodes.count;
  int continuation = (finally_ip != -1) ? finally_ip : after_ip;

  patchJumpTo(compiler, body_end_patch, continuation);
  for (int i = 0; i < catch_count; i++) {
    patchJumpTo(compiler, catches[i].handler_patch, continuation);
  }
  if (finally_ip != -1) {
    patchJumpTo(compiler, finally_patch, finally_ip);
  }
  patchJumpTo(compiler, after_patch, after_ip);

  vmRealloc(vm, catches, (size_t) catch_capacity * sizeof(CatchInfo), 0);

  compiler->try_depth--;
  skipNewLines(compiler);
  consume(compiler, TK_END, "Expected 'end' after try statement.");
}

static void compileNamedFunctionStatement(Compiler* compiler) {
  if (peek(compiler) != TK_NAME) {
    error(compiler, "Expected a function name.");
    return;
  }

  Token name_token = compiler->parser.current;

  compileFunction(compiler, FUNC_NAMED);
  if (compiler->parser.has_syntax_error)
    return;

  NameSearchResult result = compilerSearchName(compiler, name_token.start,
                                               (uint32_t) name_token.length);

  NameDefnType name_type = result.type;
  int index = result.index;
  bool new_local = false;

  if (result.type == NAME_NOT_DEFINED || result.type == NAME_BUILTIN_FN
      || result.type == NAME_BUILTIN_TY || result.type == NAME_BUILTIN_EXC) {
    // In module scope, only top-level definitions are globals.
    if (compiler->func->type == FUNC_MAIN && compiler->scope_depth == DEPTH_GLOBAL) {
      name_type = NAME_GLOBAL_VAR;
      index = compilerAddGlobalName(compiler, name_token.start,
                                    (uint32_t) name_token.length);
    } else {
      name_type = NAME_LOCAL_VAR;
      index = compilerAddVariable(compiler, name_token.start,
                                  (uint32_t) name_token.length, name_token.line);
      new_local = true;

      if (!compiler->can_define) {
        semanticError(compiler, name_token, "Variable definition isn't allowed here.");
      }
    }
  }

  if (new_local) {
    ASSERT(compiler->parser.has_errors || (compiler->func->stack_size - 1) == index, OOPS);
    return;
  }

  emitStoreValue(compiler, name_type, index);
  emitOpcode(compiler, OP_POP);
}

// Compile statements that are only valid at the top level of the module. Such
// as import statement, function define, and if we're running REPL mode top
// level expression's evaluated value will be printed.
static void compileTopLevelStatement(Compiler* compiler) {
  // At the top level the stack size should be 0, before and after compiling
  // a top level statement, since there aren't any locals at the top level.
  ASSERT(compiler->parser.has_errors || compiler->func->stack_size == 0, OOPS);

  if (match(compiler, TK_CLASS)) {
    compileClass(compiler);

  } else if (peek(compiler) == TK_FUNCTION && compiler->parser.next.type == TK_NAME) {
    lexToken(compiler);
    compileFunction(compiler, FUNC_TOPLEVEL);

  } else if (match(compiler, TK_IMPORT)) {
    compileRegularImport(compiler);

  } else if (match(compiler, TK_FROM)) {
    compileFromImport(compiler);

  } else {
    compileStatement(compiler);
  }

  // At the top level the stack size should be 0, before and after compiling
  // a top level statement, since there aren't any locals at the top level.
  ASSERT(compiler->parser.has_errors || compiler->func->stack_size == 0, OOPS);
}

CompileOptions newCompilerOptions() {
  CompileOptions options = {0};
  options.debug = false;
  options.repl_mode = false;
  options.runtime = false;
  return options;
}

Result compile(VM* vm, Module* module, const char* source, const CompileOptions* options) {
  ASSERT(module != NULL, OOPS);

  // Skip utf8 BOM if there is any.
  if (strncmp(source, "\xEF\xBB\xBF", 3) == 0)
    source += 3;

  Compiler _compiler;
  Compiler* compiler = &_compiler; //< Compiler pointer for quick access.
  compilerInit(compiler, vm, source, module, options);

  // If compiling for an imported module the vm->compiler would be the
  // compiler of the module that imported this module. Add the all the
  // compilers into a link list.
  compiler->next_compiler = vm->compiler;
  vm->compiler = compiler;

  // If the module doesn't has a body by default, it's probably was created by
  // the native api function (NewModule() that'll return a module without a
  // main function) so just create and add the function here.
  if (module->body == NULL)
    moduleAddMain(vm, module);
  ASSERT(module->body != NULL, OOPS);

  // If we're compiling for a module that was already compiled (when running
  // REPL or evaluating an expression) we don't need the old main anymore.
  // just use the globals and functions of the module and use a new body func.
  ByteBufferClear(&module->body->fn->fn->opcodes, vm);

  // Remember the count of constants, names, and globals, If the compilation
  // failed discard all of them and roll back.
  uint32_t constants_count = module->context->constants.count;
  uint32_t globals_count = module->context->globals.count;
  uint32_t global_names_count = module->context->global_names.count;

  Func curr_fn;
  compilerPushFunc(compiler, &curr_fn, module->body->fn, FUNC_MAIN);

  // Lex initial tokens. current <-- next.
  lexToken(compiler);
  lexToken(compiler);
  skipNewLines(compiler);

  while (!match(compiler, TK_EOF) && !compiler->parser.has_syntax_error) {
    compileTopLevelStatement(compiler);
    skipNewLines(compiler);
  }

  emitFunctionEnd(compiler);

  vm->compiler = compiler->next_compiler;

  // If compilation failed, discard all the invalid functions and globals.
  if (compiler->parser.has_errors) {
    module->context->constants.count = constants_count;
    module->context->globals.count = globals_count;
    module->context->global_names.count = global_names_count;
  }
#if DUMP_BYTECODE
  else {
    // If there is any syntax errors we cannot dump the bytecode
    // (otherwise it'll crash with assertion).
    {
      String* dis = dumpFunctionCode(compiler->parser.vm, module->body->fn);
      if (dis != NULL && compiler->parser.vm->config.stdout_write != NULL) {
        compiler->parser.vm->config.stdout_write(compiler->parser.vm, dis->data);
      }
    }
    DEBUG_BREAK();
  }
#endif

  // The module body's Func lives on the stack (unlike nested functions, which
  // are freed in compileFunction()), so its growable arrays must be released
  // here on every exit path. A catch variable in a try statement is a local of
  // this function and is what normally makes these arrays non-NULL.
#define FREE_MAIN_FUNC_ARRAYS() \
  do { \
    if (curr_fn.locals != NULL) { \
      DEALLOCATE_ARRAY(vm, curr_fn.locals, Local, curr_fn.local_capacity); \
      curr_fn.locals = NULL; \
    } \
    if (curr_fn.upvalues != NULL) { \
      DEALLOCATE_ARRAY(vm, curr_fn.upvalues, UpvalueInfo, curr_fn.upvalue_capacity); \
      curr_fn.upvalues = NULL; \
    } \
  } while (false)

  // Return the compilation result using the explicit parse classification.
  ParseStatus status = classifyParseResult(&compiler->parser);
  compiler->parser.status = status;
  UintBufferClear(&compiler->global_names, vm);
  FREE_MAIN_FUNC_ARRAYS();
#undef FREE_MAIN_FUNC_ARRAYS

  switch (status) {
    case PARSE_COMPLETE:
      return RESULT_SUCCESS;
    case PARSE_INCOMPLETE:
      return RESULT_UNEXPECTED_EOF;
    case PARSE_INVALID:
      return RESULT_COMPILE_ERROR;
  }
  UNREACHABLE();
  return RESULT_COMPILE_ERROR;
}

void compilerMarkObjects(VM* vm, Compiler* compiler) {
  // Mark the module which is currently being compiled.
  markObject(vm, &compiler->module->_super);

  // Mark the string literals (they haven't added to the module's literal
  // buffer yet).
  markValue(vm, compiler->parser.current.value);
  markValue(vm, compiler->parser.previous.value);
  markValue(vm, compiler->parser.next.value);

  if (compiler->next_compiler != NULL) {
    compilerMarkObjects(vm, compiler->next_compiler);
  }
}
