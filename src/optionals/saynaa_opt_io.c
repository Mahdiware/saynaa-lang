/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_optionals.h"

#include <math.h>

saynaa_function(
    _ioWrite, "io.write(stream:Var, bytes:String) -> Null",
    "Warning: the function is subjected to be changed anytime soon.\n"
    "Write [bytes] string to the stream. stream should be any of io.stdin, "
    "io.stdout, io.stderr.") {
  double stream;
  if (!ValidateSlotNumber(vm, 1, &stream))
    return;

  if (stream != 0 && stream != 1 && stream != 2) {
    char stream_buff[STR_INT_BUFF_SIZE];
    sprintf(stream_buff, "%d", (int) stream);
    vmRaiseValueErrorString(
        vm, stringFormat(vm,
                         "Invalid stream ($). Only use any of io.stdin, "
                         "io.stdout, io.stderr.",
                         stream_buff));
    return;
  }

  const char* bytes;
  uint32_t length;
  if (!ValidateSlotString(vm, 2, &bytes, &length))
    return;

  switch ((int) stream) {
    case 0:
      vmRaiseOSError(vm, "Cannot write to stdin.");
      return;

    case 1:
      fwrite(bytes, sizeof(char), length, stdout);
      return;

    case 2:
      fwrite(bytes, sizeof(char), length, stderr);
      return;
  }
}

saynaa_function(
    _ioFlush, "io.flush() -> Null",
    "Warning: the function is subjected to be changed anytime soon.\n"
    "Flush stdout buffer.") {
  fflush(stdout);
}

saynaa_function(_ioGetc, "io.getc() -> String",
                "Read a single character from stdin and return it.") {
  char c = (char) fgetc(stdin);
  setSlotStringLength(vm, 0, &c, 1);
}

/*****************************************************************************/
/* FILE CLASS                                                                */
/*****************************************************************************/

// Str  | If already exists | If does not exist |
// -----+-------------------+-------------------|
// 'r'  |  read from start  |   failure to open |
// 'w'  |  destroy contents |   create new      |
// 'a'  |  write to end     |   create new      |
// 'r+' |  read from start  |   error           |
// 'w+' |  destroy contents |   create new      |
// 'a+' |  write to end     |   create new      |
typedef enum {
  FMODE_NONE = 0,

  FMODE_READ = (1 << 0),
  FMODE_WRITE = (1 << 1),
  FMODE_APPEND = (1 << 2),

  _FMODE_EXT = (1 << 3),
  _FMODE_BIN = (1 << 4),

  FMODE_READ_EXT = (_FMODE_EXT | FMODE_READ),
  FMODE_WRITE_EXT = (_FMODE_EXT | FMODE_WRITE),
  FMODE_APPEND_EXT = (_FMODE_EXT | FMODE_APPEND),

  FMODE_READ_BIN = (_FMODE_BIN | FMODE_READ),
  FMODE_WRITE_BIN = (_FMODE_BIN | FMODE_WRITE),
  FMODE_APPEND_BIN = (_FMODE_BIN | FMODE_APPEND),

  FMODE_READ_BIN_EXT = (_FMODE_BIN | FMODE_READ_EXT),
  FMODE_WRITE_BIN_EXT = (_FMODE_BIN | FMODE_WRITE_EXT),
  FMODE_APPEND_BIN_EXT = (_FMODE_BIN | FMODE_APPEND_EXT),

} FileAccessMode;

typedef struct {
  FILE* fp;            // C file poinnter.
  FileAccessMode mode; // Access mode of the file.
  bool closed;         // True if the file isn't cl
} File;

void* _fileNew(VM* vm) {
  File* file = Realloc(vm, NULL, sizeof(File));
  ASSERT(file != NULL, "Realloc failed.");
  file->closed = true;
  file->mode = FMODE_NONE;
  file->fp = NULL;
  return file;
}

void _fileDelete(VM* vm, void* ptr) {
  File* file = (File*) ptr;
  if (!file->closed) {
    ASSERT(file->fp != NULL, OOPS);
    if (fclose(file->fp) != 0) { /* TODO: error! */
    }
    file->closed = true;
    file->fp = NULL;

  } else {
    ASSERT(file->fp == NULL, OOPS);
  }

  Realloc(vm, file, 0);
}

/*****************************************************************************/
/* FILE MODULE FUNCTIONS                                                     */
/*****************************************************************************/

saynaa_function(
    _fileOpen, "io.File.open(path:String, mode:String) -> Null",
    "Opens a file at the [path] with the [mode]. Path should be either "
    "absolute or relative to the current working directory. and [mode] can be"
    "'r', 'w', 'a' in combination with 'b' (binary) and/or '+' (extended).\n"
    "```\n"
    " mode | If already exists | If does not exist |\n"
    " -----+-------------------+-------------------|\n"
    " 'r'  |  read from start  |   failure to open |\n"
    " 'w'  |  destroy contents |   create new      |\n"
    " 'a'  |  write to end     |   create new      |\n"
    " 'r+' |  read from start  |   error           |\n"
    " 'w+' |  destroy contents |   create new      |\n"
    " 'a+' |  write to end     |   create new      |\n"
    "```") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 1, 2))
    return;

  const char* path;
  if (!ValidateSlotString(vm, 1, &path, NULL))
    return;

  const char* mode_str = "r";
  FileAccessMode mode = FMODE_READ;

  if (argc == 2) {
    if (!ValidateSlotString(vm, 2, &mode_str, NULL))
      return;

    // TODO: I should properly parser thiz.
    do {
      if (strcmp(mode_str, "r") == 0) {
        mode = FMODE_READ;
        break;
      }
      if (strcmp(mode_str, "w") == 0) {
        mode = FMODE_WRITE;
        break;
      }
      if (strcmp(mode_str, "a") == 0) {
        mode = FMODE_APPEND;
        break;
      }

      if (strcmp(mode_str, "r+") == 0) {
        mode = FMODE_READ_EXT;
        break;
      }
      if (strcmp(mode_str, "w+") == 0) {
        mode = FMODE_WRITE_EXT;
        break;
      }
      if (strcmp(mode_str, "a+") == 0) {
        mode = FMODE_APPEND_EXT;
        break;
      }

      if (strcmp(mode_str, "rb") == 0) {
        mode = FMODE_READ_BIN;
        break;
      }
      if (strcmp(mode_str, "wb") == 0) {
        mode = FMODE_WRITE_BIN;
        break;
      }
      if (strcmp(mode_str, "ab") == 0) {
        mode = FMODE_APPEND_BIN;
        break;
      }

      if (strcmp(mode_str, "rb+") == 0) {
        mode = FMODE_READ_BIN_EXT;
        break;
      }
      if (strcmp(mode_str, "wb+") == 0) {
        mode = FMODE_WRITE_BIN_EXT;
        break;
      }
      if (strcmp(mode_str, "ab+") == 0) {
        mode = FMODE_APPEND_BIN_EXT;
        break;
      }

      // TODO: (fmt, ...) va_arg for runtime error public api.
      // If we reached here, that means it's an invalid mode string.
      vmRaiseValueError(vm, "Invalid mode string.");
      return;
    } while (false);
  }

  FILE* fp = fopen(path, mode_str);

  if (fp != NULL) {
    File* thiz = (File*) GetThis(vm);
    thiz->fp = fp;
    thiz->mode = mode;
    thiz->closed = false;

  } else {
    vmRaiseOSError(vm, "Error opening the file.");
  }
}

saynaa_function(
    _fileRead, "io.File.read(count:Number) -> String",
    "Reads [count] number of bytes from the file and return it as String."
    "If the count is -1 it'll read till the end of file and return it.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 1))
    return;

  // If count == -1, that means read all bytes.
  long count = -1;

  if (argc == 1) {
    // Not using ValidateInteger since it's supports 32 bit int range.
    // but we need a long.
    double count_;
    if (!ValidateSlotNumber(vm, 1, &count_))
      return;
    if (floor(count_) != count_) {
      vmRaiseTypeError(vm, "Expected an integer.");
      return;
    }
    if (count_ < 0 && count_ != -1) {
      vmRaiseValueError(vm, "Read bytes count should be either > 0 or == -1.");
      return;
    }
    count = (long) count_;
  }

  File* file = (File*) GetThis(vm);

  if (file->closed) {
    vmRaiseValueError(vm, "Cannot read from a closed file.");
    return;
  }

  if (!(file->mode & FMODE_READ) && !(_FMODE_EXT & file->mode)) {
    vmRaiseOSError(vm, "File is not readable.");
    return;
  }

  if (count == -1) {
    // Get the source length. In windows the ftell will includes the cariage
    // return when using ftell with fseek. But that's not an issue since
    // we'll be allocating more memory than needed for fread().
    long current = ftell(file->fp);
    fseek(file->fp, 0, SEEK_END);
    count = ftell(file->fp);
    fseek(file->fp, current, SEEK_SET);
  }

  // Allocate string + 1 for the NULL terminator.
  char* buff = Realloc(vm, NULL, (size_t) count + 1);
  ASSERT(buff != NULL, "Realloc failed.");

  clearerr(file->fp);
  size_t read = fread(buff, sizeof(char), count, file->fp);

  if (ferror(file->fp)) {
    REPORT_ERRNO(fread);
    goto L_done;
  }

  bool is_read_failed = read > count;
  if (!is_read_failed)
    buff[read] = '\0';

  // If EOF is already reached it won't read anymore bytes.
  if (read == 0) {
    setSlotStringLength(vm, 0, "", 0);
    goto L_done;
  }

  if (is_read_failed) {
    vmRaiseOSError(vm, "C.fread() failed.");
    goto L_done;
  }

  // TODO: maybe I should check if the [read] length is larger for uint32_t.
  setSlotStringLength(vm, 0, buff, (uint32_t) read);
  goto L_done;

L_done:
  Realloc(vm, buff, 0);
  return;
}

// Note that fgetline is not standard in older version of C. so we're defining
// something similler.
saynaa_function(
    _fileGetLine, "io.File.getline() -> String",
    "Reads a line from the file and return it as string. This function "
    "can only "
    "be used for files that are opened with text mode.") {
  File* file = (File*) GetThis(vm);

  if (file->closed) {
    vmRaiseValueError(vm, "Cannot read from a closed file.");
    return;
  }

  if (!(file->mode & FMODE_READ) && !(_FMODE_EXT & file->mode)) {
    vmRaiseOSError(vm, "File is not readable.");
    return;
  }

  if (file->mode & _FMODE_BIN) {
    vmRaiseOSError(vm, "Cannot getline binary files.");
    return;
  }

  // TODO: Optimize line reading (use fgets or buffered read).
  ByteBuffer buff;
  ByteBufferInit(&buff);
  char c;
  do {
    c = (char) fgetc(file->fp);

    // End of file or error.
    if (c == EOF) {
      if (ferror(file->fp)) {
        REPORT_ERRNO(fgetc);
        goto L_done;
      }
      break; // EOF is reached.
    }

    ByteBufferWrite(&buff, vm, (uint8_t) c);
    if (c == '\n')
      break;

  } while (true);

  // A null byte '\0' will be added.
  setSlotStringLength(vm, 0, buff.data, buff.count);

L_done:
  ByteBufferClear(&buff, vm);
  return;
}

saynaa_function(
    _fileWrite, "io.File.write(data:String) -> Null",
    "Write the [data] to the file. Since string support any valid"
    "byte value in it's string, binary data can also be written with "
    "strings.") {
  File* file = (File*) GetThis(vm);
  const char* text;
  uint32_t length;
  if (!ValidateSlotString(vm, 1, &text, &length))
    return;

  if (file->closed) {
    vmRaiseValueError(vm, "Cannot write to a closed file.");
    return;
  }

  if (!(file->mode & FMODE_WRITE) && !(file->mode & FMODE_APPEND)
      && !(file->mode & _FMODE_EXT)) {
    vmRaiseOSError(vm, "File is not writable.");
    return;
  }

  clearerr(file->fp);
  fwrite(text, sizeof(char), (size_t) length, file->fp);
  if (ferror(file->fp)) {
    REPORT_ERRNO(fwrite);
    return;
  }
}

saynaa_function(_fileClose, "io.File.close()", "Closes the opend file.") {
  File* file = (File*) GetThis(vm);

  if (file->closed) {
    ASSERT(file->fp == NULL, OOPS);
    vmRaiseValueError(vm, "File already closed.");
    return;
  }

  if (fclose(file->fp) != 0) {
    REPORT_ERRNO(fclose);
    return;
  }

  file->fp = NULL;
  file->closed = true;
}

saynaa_function(
    _fileSeek, "io.File.seek(offset:Number, whence:Number) -> Null",
    "Move the file read/write offset. where [offset] is the offset from "
    "[whence] which should be any of the bellow three.\n"
    "  0: Begining of the file.\n"
    "  1: Current position.\n"
    "  2: End of the file.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 1, 2))
    return;

  int32_t offset = 0, whence = 0;
  if (!ValidateSlotInteger(vm, 1, &offset))
    return;

  if (argc == 2) {
    if (!ValidateSlotInteger(vm, 2, &whence))
      return;
    if (whence < 0 || whence > 2) {
      vmRaiseValueError(vm, "Invalid whence value.");
      return;
    }
  }

  File* file = (File*) GetThis(vm);

  if (file->closed) {
    vmRaiseValueError(vm, "Cannot seek from a closed file.");
    return;
  }

  if (fseek(file->fp, offset, whence) != 0) {
    REPORT_ERRNO(fseek);
    return;
  }
}

saynaa_function(_fileTell, "io.File.tell() -> Number",
                "Returns the read/write position of the file.") {
  File* file = (File*) GetThis(vm);

  if (file->closed) {
    vmRaiseValueError(vm, "Cannot tell from a closed file.");
    return;
  }

  // C.ftell() doesn't "throw" any error right?
  setSlotNumber(vm, 0, (double) ftell(file->fp));
}

// TODO: The docstring is copyied from io.File.open() this violates DRY.
saynaa_function(
    _open, "open(path:String, mode:String) -> Null",
    "Opens a file at the [path] with the [mode]. Path should be either "
    "absolute or relative to the current working directory. and [mode] can be"
    "'r', 'w', 'a' in combination with 'b' (binary) and/or '+' (extended).\n"
    "```\n"
    " mode | If already exists | If does not exist |\n"
    " -----+-------------------+-------------------|\n"
    " 'r'  |  read from start  |   failure to open |\n"
    " 'w'  |  destroy contents |   create new      |\n"
    " 'a'  |  write to end     |   create new      |\n"
    " 'r+' |  read from start  |   error           |\n"
    " 'w+' |  destroy contents |   create new      |\n"
    " 'a+' |  write to end     |   create new      |\n"
    "```") {
  reserveSlots(vm, 3);

  // slots[1] = path
  // slots[2] = mode
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 1, 2))
    return;
  if (argc == 1)
    setSlotString(vm, 2, "r");

  if (!ImportModule(vm, "io", 0))
    return; // slots[0] = io
  if (!GetAttribute(vm, 0, "File", 0))
    return; // slots[0] = File
  if (!NewInstance(vm, 0, 0, 0, 0))
    return; // slots[0] = File()
  if (!CallMethod(vm, 0, "open", 2, 1, -1))
    return; // slots[0] = opened file
}

/*****************************************************************************/
/* MODULE REGISTER                                                           */
/*****************************************************************************/

void registerModuleIO(VM* vm) {
  Handle* io = NewModule(vm, "io");

  RegisterBuiltinFn(vm, "open", _open, -1, DOCSTRING(_open));
  REGISTER_FN(io, "open", _open, -1);

  reserveSlots(vm, 2);
  setSlotHandle(vm, 0, io);         // slot[0]         =  io
  setSlotNumber(vm, 1, 0);          // slot[1]         =  0
  setAttribute(vm, 0, "stdin", 1);  // slot[0].stdin   =  slot[1]
  setSlotNumber(vm, 1, 1);          // slot[1]         =  1
  setAttribute(vm, 0, "stdout", 1); // slot[0].stdout  =  slot[1]
  setSlotNumber(vm, 1, 2);          // slot[1]         =  2
  setAttribute(vm, 0, "stderr", 1); // slot[0].stderr  =  slot[1]

  // moduleSetGlobal(vm, ((Module*) AS_OBJ(math->value)), "pi", 2, VAR_NUM(PI));

  REGISTER_FN(io, "write", _ioWrite, 2);
  REGISTER_FN(io, "flush", _ioFlush, 0);
  REGISTER_FN(io, "getc", _ioGetc, 0);

  Handle* cls_file = NewClass(vm, "File", NULL, io, _fileNew, _fileDelete, "A simple file type.");

  ADD_METHOD(cls_file, "open", _fileOpen, -1);
  ADD_METHOD(cls_file, "read", _fileRead, -1);
  ADD_METHOD(cls_file, "write", _fileWrite, 1);
  ADD_METHOD(cls_file, "getline", _fileGetLine, 0);
  ADD_METHOD(cls_file, "close", _fileClose, 0);
  ADD_METHOD(cls_file, "seek", _fileSeek, -1);
  ADD_METHOD(cls_file, "tell", _fileTell, 0);
  releaseHandle(vm, cls_file);

  // A convinent function to read file by io.readfile(path).
  ModuleAddSource(vm, io,
                  "function readfile(filepath)\n"
                  "  \"Reads a file and return it's content as string\""
                  "  fp = File()\n"
                  "  fp.open(filepath, 'r')\n"
                  "  text = fp.read()\n"
                  "  fp.close()\n"
                  "  return text\n"
                  "end\n");

  registerModule(vm, io);
  releaseHandle(vm, io);
}