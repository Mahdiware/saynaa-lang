/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

// Shared low level networking helpers used by the socket, http, ssl,
// asyncio and dns native modules. Everything here is plain C: the only
// dependency on the Saynaa runtime is the VM pointer passed by native
// functions and the helpers that publish values back to a script.

#pragma once

#include "../saynaa_optionals.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32
#include <process.h>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#define NET_STRTOK_R(s, delim, save) strtok_s(s, delim, save)
#define NET_STRDUP(s) _strdup(s)
#define NET_STRCASECMP(a, b) _stricmp(a, b)
#define NET_GETPID() _getpid()
#define NET_CLOSE closesocket
#define NET_SHUT_RDWR SD_BOTH
#define NET_SHUT_WR SD_SEND
#define NET_INVALID_SOCKET INVALID_SOCKET
#define NET_FD(fd) ((SOCKET) (fd))
// Winsock's timeval uses long for both fields; suseconds_t is POSIX-only.
#define NET_TIME_T long
#define NET_USECONDS_T long
// Winsock send()/recv() return int (SOCKET_ERROR == -1); ssize_t is POSIX.
#define NET_SSIZE_T int
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>
#define NET_CLOSE close
#define NET_SHUT_RDWR SHUT_RDWR
#define NET_SHUT_WR SHUT_WR
#define NET_INVALID_SOCKET (-1)
#define NET_FD(fd) (fd)
#define NET_TIME_T time_t
#define NET_USECONDS_T suseconds_t
#define NET_SSIZE_T ssize_t
#define NET_STRTOK_R(s, delim, save) strtok_r(s, delim, save)
#define NET_STRDUP(s) strdup(s)
#define NET_STRCASECMP(a, b) strcasecmp(a, b)
#define NET_GETPID() getpid()
#endif

// Winsock must be initialized before any socket, resolver or select() call.
// Safe to call repeatedly: initialization happens once per process and is
// released at exit. It is a no-op on POSIX platforms.
void netInitPlatform(void);

// Human readable text for the most recent platform socket error. Winsock does
// not set errno, so on Windows this uses WSAGetLastError() instead.
const char* netLastErrorString(void);

// Report a failed network operation as an OSError, but never overwrite an
// error that a nested script callback already published on this fiber.
#define NET_ERROR(vm, ...)                              \
  do {                                                  \
    if (!VM_HAS_ERROR(vm))                              \
      vmRaiseBuiltinErrorFmt(vm, vOSError, __VA_ARGS__); \
  } while (false)

#define NET_ERRNO(vm, action) \
  NET_ERROR(vm, #action " failed: %s", netLastErrorString())

typedef struct {
  struct sockaddr_storage addr;
  socklen_t length;
  int family;
} NetAddr;

// A small growable byte buffer. It is intentionally independent from the
// VM allocator so that it can be used from server worker threads as well.
typedef struct {
  char* data;
  size_t length;
  size_t capacity;
} NetBuffer;

bool netBufferAppend(NetBuffer* buffer, const void* data, size_t length);
bool netBufferAppendFmt(NetBuffer* buffer, const char* fmt, ...);
bool netBufferReserve(NetBuffer* buffer, size_t extra);
void netBufferClear(NetBuffer* buffer);
char* netBufferTake(NetBuffer* buffer);
void netBufferFree(NetBuffer* buffer);

// Address helpers.
bool netResolveAddr(VM* vm, const char* host, const char* port, int family,
                    bool passive, NetAddr* out);
bool netAddrToString(const NetAddr* addr, char* out, size_t out_size);
bool netSocketAddress(VM* vm, int fd, NetAddr* out, bool peer);

// Socket configuration helpers.
bool netSetBlocking(int fd, bool blocking);
bool netSetTimeout(int fd, double seconds);
bool netWaitReadable(int fd, double seconds);
bool netWaitWritable(int fd, double seconds);

// Native instance helpers. They validate slots before touching the VM's
// instance internals, so a wrong argument produces a normal runtime error
// instead of an assertion failure.
void* netGetNativeThis(VM* vm, const char* class_name);
void* netGetNativeAt(VM* vm, int slot, const char* class_name);

// Conversions from native values to Saynaa container objects.
void netMapPutString(VM* vm, int map_slot, const char* key, const char* value,
                     uint32_t value_length);
void netMapPutNumber(VM* vm, int map_slot, const char* key, double value);
void netMapPutBool(VM* vm, int map_slot, const char* key, bool value);
void netListAddString(VM* vm, int list_slot, const char* value, uint32_t length);

// Read a map argument without asserting on a wrong type.
bool netValidateMap(VM* vm, int slot, Map** out);

// Read a callable argument from a slot and keep it alive with a handle.
Handle* netValidateCallback(VM* vm, int slot);

// Create an instance of a native class from a module without caching a
// static class handle. The new instance is written to [out_slot].
bool netNewModuleInstance(VM* vm, const char* module, const char* cls,
                          int out_slot);

// ---------------------------------------------------------------------------
// Minimal HTTP building blocks (shared by http and ssl servers)
// ---------------------------------------------------------------------------

typedef struct NetRoute {
  char* method;
  char* path;
  int status;
  char* body;
  uint32_t body_length;
  char* headers; // already serialized "Header: value\r\n" blocks, may be NULL
  struct NetRoute* next;
} NetRoute;

typedef struct {
  char* method;
  char* path;
  char* version;
  NetBuffer body;
  // Serialized request headers as "Name: value\r\n" blocks.
  NetBuffer headers;
} NetHttpRequest;

void netHttpRequestClear(NetHttpRequest* request);

// Expands {method}, {path} and {body} placeholders in a route body.
bool netExpandTemplate(const char* template, size_t length, const char* method,
                       size_t method_length, const char* path,
                       size_t path_length, const char* body,
                       size_t body_length, NetBuffer* out);

// Reads one HTTP request from [fd]. Returns false on timeout, peer close or
// malformed data; no runtime error is set because this may run on a worker
// thread.
bool netHttpReadRequest(int fd, NetHttpRequest* request);

// Finds the best matching route. An empty [method] or [path] in a route acts
// as a wildcard. Returns NULL when no route matches.
const NetRoute* netRouteFind(NetRoute* routes, const char* method,
                             const char* path);

// Builds a complete HTTP response into [out]. [extra_headers] may be NULL.
bool netHttpBuildResponse(int status, const char* reason, const char* body,
                          uint32_t body_length, const char* extra_headers,
                          NetBuffer* out);

// Writes a complete HTTP response to [fd]. [extra_headers] may be NULL.
bool netHttpWriteResponse(int fd, int status, const char* reason,
                          const char* body, uint32_t body_length,
                          const char* extra_headers);

// Builds a serialized header block from a Saynaa map placed at [map_slot].
// The returned buffer must be freed with free().
char* netHeadersFromMap(VM* vm, int map_slot);

// Starts/stops a detached-free worker thread that serves static routes.
// The [stop_flag] is set by the owner to request a shutdown. [get_fd]
// returns the listening socket. Implementations are in saynaa_net.c and
// are shared by the HTTP and SSL server classes.
typedef bool (*NetAcceptFn)(void* context, int client_fd);

typedef struct {
  NetAcceptFn accept_fn;
  void* context;
  volatile bool stop;
  int listen_fd;
#ifdef _WIN32
  HANDLE thread;
#else
  pthread_t thread;
#endif
  bool thread_started;
} NetServerThread;

bool netServerThreadStart(NetServerThread* server);
void netServerThreadStop(NetServerThread* server);

// URL parsing helper. Fills the caller-provided buffers. [port] receives -1
// when no port is written in the URL. Returns false for unsupported schemes.
bool netParseUrl(const char* url, char* scheme, size_t scheme_size,
                 char* host, size_t host_size, int* port, char* path,
                 size_t path_size, bool* https);
