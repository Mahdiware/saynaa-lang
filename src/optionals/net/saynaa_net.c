/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "saynaa_net.h"

#include <stdarg.h>

/*****************************************************************************/
/* PLATFORM INITIALIZATION                                                    */
/*****************************************************************************/

#ifdef _WIN32
static void netWinsockShutdown(void) {
  WSACleanup();
}
#endif

void netInitPlatform(void) {
#ifdef _WIN32
  // Winsock is process-wide. Initialize exactly once, no matter how many VMs
  // are created, and clean it up after all objects (and sockets) are gone.
  static bool initialized = false;
  if (initialized)
    return;

  initialized = true;
  WSADATA data;
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
    initialized = false;
    return;
  }
  atexit(netWinsockShutdown);
#endif
}

const char* netLastErrorString(void) {
#ifdef _WIN32
  // Winsock reports failures through WSAGetLastError(); errno is left
  // untouched, which used to produce misleading "No error" messages.
  DWORD error = WSAGetLastError();
  if (error == 0)
    return "no error";

  static char message[256];
  DWORD length = FormatMessageA(
      FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, error,
      0, message, (DWORD) sizeof(message), NULL);
  if (length == 0)
    return "unknown Winsock error";

  while (length > 0 &&
         (message[length - 1] == '\r' || message[length - 1] == '\n'))
    message[--length] = '\0';
  return message;
#else
  return strerror(errno);
#endif
}

/*****************************************************************************/
/* BUFFERS                                                                    */
/*****************************************************************************/

bool netBufferReserve(NetBuffer* buffer, size_t extra) {
  if (extra > (size_t) -1 - buffer->length)
    return false;

  size_t needed = buffer->length + extra;
  if (needed <= buffer->capacity)
    return true;

  size_t capacity = (buffer->capacity == 0) ? 128 : buffer->capacity;
  while (capacity < needed) {
    if (capacity > (size_t) -1 / 2)
      return false;
    capacity *= 2;
  }

  char* data = (char*) realloc(buffer->data, capacity);
  if (data == NULL)
    return false;

  buffer->data = data;
  buffer->capacity = capacity;
  return true;
}

bool netBufferAppend(NetBuffer* buffer, const void* data, size_t length) {
  if (length == 0)
    return true;
  if (!netBufferReserve(buffer, length + 1))
    return false;

  memcpy(buffer->data + buffer->length, data, length);
  buffer->length += length;
  buffer->data[buffer->length] = '\0';
  return true;
}

bool netBufferAppendFmt(NetBuffer* buffer, const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  int count = vsnprintf(NULL, 0, fmt, args);
  va_end(args);

  if (count < 0)
    return false;
  if (!netBufferReserve(buffer, (size_t) count + 1))
    return false;

  va_start(args, fmt);
  vsnprintf(buffer->data + buffer->length, (size_t) count + 1, fmt, args);
  va_end(args);
  buffer->length += (size_t) count;
  return true;
}

void netBufferClear(NetBuffer* buffer) {
  free(buffer->data);
  buffer->data = NULL;
  buffer->length = 0;
  buffer->capacity = 0;
}

char* netBufferTake(NetBuffer* buffer) {
  char* data = buffer->data;
  buffer->data = NULL;
  buffer->length = 0;
  buffer->capacity = 0;
  return data;
}

void netBufferFree(NetBuffer* buffer) {
  netBufferClear(buffer);
}

/*****************************************************************************/
/* ADDRESSES                                                                  */
/*****************************************************************************/

bool netResolveAddr(VM* vm, const char* host, const char* port, int family,
                    bool passive, NetAddr* out) {
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = family;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_flags = passive ? AI_PASSIVE : 0;

  struct addrinfo* result = NULL;
  int status = getaddrinfo((host != NULL && host[0] != '\0') ? host : NULL,
                           port, &hints, &result);
  if (status != 0) {
    NET_ERROR(vm, "Could not resolve '%s:%s': %s",
              (host != NULL) ? host : "*", port, gai_strerror(status));
    return false;
  }

  if (result == NULL) {
    freeaddrinfo(result);
    NET_ERROR(vm, "Could not resolve '%s:%s': no address found",
              (host != NULL) ? host : "*", port);
    return false;
  }

  memset(out, 0, sizeof(*out));
  if (result->ai_addrlen > sizeof(out->addr)) {
    freeaddrinfo(result);
    NET_ERROR(vm, "Resolved address is too large.");
    return false;
  }

  memcpy(&out->addr, result->ai_addr, result->ai_addrlen);
  out->length = result->ai_addrlen;
  out->family = result->ai_family;
  freeaddrinfo(result);
  return true;
}

bool netAddrToString(const NetAddr* addr, char* out, size_t out_size) {
  char service[32];
  int result = getnameinfo((const struct sockaddr*) &addr->addr, addr->length,
                           out, (socklen_t) out_size, service, sizeof(service),
                           NI_NUMERICHOST | NI_NUMERICSERV);
  return result == 0;
}

bool netSocketAddress(VM* vm, int fd, NetAddr* out, bool peer) {
  socklen_t length = sizeof(out->addr);
  int result = peer ? getpeername(fd, (struct sockaddr*) &out->addr, &length)
                    : getsockname(fd, (struct sockaddr*) &out->addr, &length);
  if (result != 0) {
    NET_ERRNO(vm, peer ? getpeername : getsockname);
    return false;
  }

  out->length = length;
  out->family = ((struct sockaddr*) &out->addr)->sa_family;
  return true;
}

/*****************************************************************************/
/* SOCKET OPTIONS                                                             */
/*****************************************************************************/

bool netSetBlocking(int fd, bool blocking) {
#ifdef _WIN32
  u_long mode = blocking ? 0 : 1;
  return ioctlsocket(fd, FIONBIO, &mode) == 0;
#else
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags == -1)
    return false;
  if (blocking)
    return fcntl(fd, F_SETFL, flags & ~O_NONBLOCK) == 0;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
#endif
}

bool netSetTimeout(int fd, double seconds) {
#ifdef _WIN32
  DWORD value = (seconds <= 0) ? 0 : (DWORD) (seconds * 1000.0);
  return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, (const char*) &value,
                    sizeof(value)) == 0 &&
         setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, (const char*) &value,
                    sizeof(value)) == 0;
#else
  struct timeval value;
  value.tv_sec = (NET_TIME_T) seconds;
  value.tv_usec = (NET_USECONDS_T) ((seconds - (double) value.tv_sec) * 1000000.0);
  return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &value, sizeof(value)) == 0 &&
         setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &value, sizeof(value)) == 0;
#endif
}

static bool netWait(int fd, bool write, double seconds) {
  fd_set set;
  FD_ZERO(&set);
#ifdef _WIN32
  if (fd == (int) INVALID_SOCKET)
    return false;
#endif
  FD_SET(NET_FD(fd), &set);

  struct timeval timeout;
  timeout.tv_sec = (NET_TIME_T) seconds;
  timeout.tv_usec = (NET_USECONDS_T) ((seconds - (double) timeout.tv_sec) * 1000000.0);

  int result;
  if (write)
    result = select(fd + 1, NULL, &set, NULL, &timeout);
  else
    result = select(fd + 1, &set, NULL, NULL, &timeout);

  return result > 0;
}

bool netWaitReadable(int fd, double seconds) {
  return netWait(fd, false, seconds);
}

bool netWaitWritable(int fd, double seconds) {
  return netWait(fd, true, seconds);
}

/*****************************************************************************/
/* NATIVE INSTANCE HELPERS                                                    */
/*****************************************************************************/

static void* netGetNativeVar(VM* vm, Var value, const char* class_name,
                             const char* label) {
  if (!IS_OBJ_TYPE(value, OBJ_INST)) {
    NET_ERROR(vm, "Expected a %s instance%s%s.", class_name,
              label[0] ? " for " : "", label);
    return NULL;
  }

  Instance* instance = (Instance*) AS_OBJ(value);
  if (instance->native == NULL ||
      instance->cls == NULL ||
      instance->cls->name == NULL ||
      strcmp(instance->cls->name->data, class_name) != 0) {
    NET_ERROR(vm, "Expected a %s instance%s%s.", class_name,
              label[0] ? " for " : "", label);
    return NULL;
  }

  return instance->native;
}

void* netGetNativeThis(VM* vm, const char* class_name) {
  if (vm->fiber == NULL) {
    NET_ERROR(vm, "No active fiber.");
    return NULL;
  }
  return netGetNativeVar(vm, vm->fiber->thiz, class_name, "");
}

void* netGetNativeAt(VM* vm, int slot, const char* class_name) {
  if (vm->fiber == NULL || slot < 0 || slot >= GetSlotsCount(vm)) {
    NET_ERROR(vm, "Expected a %s instance.", class_name);
    return NULL;
  }
  return netGetNativeVar(vm, vm->fiber->ret[slot], class_name, "argument");
}

/*****************************************************************************/
/* VALUE PUBLISHING HELPERS                                                   */
/*****************************************************************************/

void netMapPutString(VM* vm, int map_slot, const char* key, const char* value,
                     uint32_t value_length) {
  reserveSlots(vm, 8);
  setSlotString(vm, 6, key);
  setSlotStringLength(vm, 7, (value != NULL) ? value : "",
                      (value == NULL) ? 0 : value_length);
  MapSet(vm, map_slot, 6, 7);
}

void netMapPutNumber(VM* vm, int map_slot, const char* key, double value) {
  reserveSlots(vm, 8);
  setSlotString(vm, 6, key);
  setSlotNumber(vm, 7, value);
  MapSet(vm, map_slot, 6, 7);
}

void netMapPutBool(VM* vm, int map_slot, const char* key, bool value) {
  reserveSlots(vm, 8);
  setSlotString(vm, 6, key);
  setSlotBool(vm, 7, value);
  MapSet(vm, map_slot, 6, 7);
}

void netListAddString(VM* vm, int list_slot, const char* value, uint32_t length) {
  reserveSlots(vm, 8);
  setSlotStringLength(vm, 7, (value != NULL) ? value : "",
                      (value == NULL) ? 0 : length);
  ListInsert(vm, list_slot, -1, 7);
}

bool netValidateMap(VM* vm, int slot, Map** out) {
  if (GetSlotType(vm, slot) != vMAP) {
    NET_ERROR(vm, "Expected a Map at argument %d.", slot);
    return false;
  }
  *out = (Map*) AS_OBJ(vm->fiber->ret[slot]);
  return true;
}

Handle* netValidateCallback(VM* vm, int slot) {
  if (GetSlotType(vm, slot) != vCLOSURE) {
    NET_ERROR(vm, "Expected a callable at argument %d.", slot);
    return NULL;
  }
  return GetSlotHandle(vm, slot);
}

bool netNewModuleInstance(VM* vm, const char* module, const char* cls,
                          int out_slot) {
  // Use high scratch slots so the arguments of the calling native function
  // (slots 1, 2, ...) are never overwritten.
  const int module_slot = 12;
  const int class_slot = 13;
  int needed = out_slot + 1;
  if (needed < 14)
    needed = 14;
  reserveSlots(vm, needed + 2);

  if (!ImportModule(vm, module, module_slot))
    return false;
  if (!GetAttribute(vm, module_slot, cls, class_slot))
    return false;
  return NewInstance(vm, class_slot, out_slot, 0, 0);
}

/*****************************************************************************/
/* HTTP SHARED HELPERS                                                        */
/*****************************************************************************/

// Portable replacement for the GNU memmem() extension.
static void* netMemMem(const void* haystack, size_t haystack_length,
                       const void* needle, size_t needle_length) {
  if (needle_length == 0 || haystack_length < needle_length)
    return NULL;

  const char* start = (const char*) haystack;
  const char* last = start + (haystack_length - needle_length);
  for (const char* cursor = start; cursor <= last; cursor++) {
    if (memcmp(cursor, needle, needle_length) == 0)
      return (void*) cursor;
  }
  return NULL;
}

bool netExpandTemplate(const char* template, size_t length, const char* method,
                       size_t method_length, const char* path,
                       size_t path_length, const char* body,
                       size_t body_length, NetBuffer* out) {
  size_t offset = 0;
  while (offset < length) {
    bool expanded = false;
    if (length - offset >= 8 && memcmp(template + offset, "{method}", 8) == 0) {
      if (!netBufferAppend(out, method, method_length))
        return false;
      offset += 8;
      expanded = true;
    } else if (length - offset >= 6 &&
               memcmp(template + offset, "{path}", 6) == 0) {
      if (!netBufferAppend(out, path, path_length))
        return false;
      offset += 6;
      expanded = true;
    } else if (length - offset >= 6 &&
               memcmp(template + offset, "{body}", 6) == 0) {
      if (body_length > 0 && !netBufferAppend(out, body, body_length))
        return false;
      offset += 6;
      expanded = true;
    }
    if (expanded)
      continue;

    size_t next = offset;
    while (next < length && template[next] != '{')
      next++;
    if (next == offset)
      next++;
    if (!netBufferAppend(out, template + offset, next - offset))
      return false;
    offset = next;
  }
  return true;
}

void netHttpRequestClear(NetHttpRequest* request) {
  free(request->method);
  free(request->path);
  free(request->version);
  netBufferFree(&request->body);
  netBufferFree(&request->headers);
  memset(request, 0, sizeof(*request));
}

static bool netRecvSome(int fd, NetBuffer* buffer, double timeout) {
  char chunk[4096];
  if (!netWaitReadable(fd, timeout))
    return false;

  int received = (int) recv(fd, chunk, sizeof(chunk), 0);
  if (received <= 0)
    return false;

  return netBufferAppend(buffer, chunk, (size_t) received);
}

bool netHttpReadRequest(int fd, NetHttpRequest* request) {
  memset(request, 0, sizeof(*request));

  NetBuffer raw = {0};
  size_t header_end = 0;
  size_t body_length = 0;
  bool complete = false;

  // Read until the header terminator and the full body (when present) are
  // available. A two second timeout keeps a stalled client from blocking
  // the server thread forever.
  for (int attempt = 0; attempt < 64 && !complete; attempt++) {
    char* terminator = (char*) netMemMem(raw.data, raw.length, "\r\n\r\n", 4);
    if (terminator != NULL) {
      header_end = (size_t) (terminator - raw.data) + 4;
      if (body_length == 0) {
        const char* length_key = "Content-Length:";
        const char* header_start = (const char*) netMemMem(
            raw.data, header_end, length_key, strlen(length_key));
        if (header_start != NULL) {
          const char* value = header_start + strlen(length_key);
          while (*value == ' ' || *value == '\t')
            value++;
          char* end = NULL;
          long parsed = strtol(value, &end, 10);
          if (parsed > 0 && end != value)
            body_length = (size_t) parsed;
        }
      }
      if (raw.length >= header_end + body_length)
        complete = true;
    }

    if (!complete && !netRecvSome(fd, &raw, 2.0)) {
      netBufferFree(&raw);
      return false;
    }
  }

  if (!complete || raw.data == NULL) {
    netBufferFree(&raw);
    return false;
  }

  // First line: METHOD PATH VERSION
  char* line_end = (char*) netMemMem(raw.data, header_end, "\r\n", 2);
  if (line_end == NULL) {
    netBufferFree(&raw);
    return false;
  }

  *line_end = '\0';
  char* save = NULL;
  char* method = NET_STRTOK_R(raw.data, " ", &save);
  char* path = NET_STRTOK_R(NULL, " ", &save);
  char* version = NET_STRTOK_R(NULL, " ", &save);
  if (method == NULL || path == NULL || version == NULL) {
    netBufferFree(&raw);
    return false;
  }

  request->method = NET_STRDUP(method);
  request->path = NET_STRDUP(path);
  request->version = NET_STRDUP(version);
  if (request->method == NULL || request->path == NULL ||
      request->version == NULL) {
    netBufferFree(&raw);
    netHttpRequestClear(request);
    return false;
  }

  // Store the header block without the terminating CRLF CRLF, and the body.
  size_t headers_length = header_end - 4 - ((size_t) (line_end - raw.data) + 2);
  const char* headers_start = line_end + 2;
  if (headers_length > 0 &&
      !netBufferAppend(&request->headers, headers_start, headers_length)) {
    netBufferFree(&raw);
    netHttpRequestClear(request);
    return false;
  }

  if (body_length > 0 &&
      !netBufferAppend(&request->body, raw.data + header_end, body_length)) {
    netBufferFree(&raw);
    netHttpRequestClear(request);
    return false;
  }

  netBufferFree(&raw);
  return true;
}

const NetRoute* netRouteFind(NetRoute* routes, const char* method,
                             const char* path) {
  const NetRoute* wildcard = NULL;
  for (NetRoute* route = routes; route != NULL; route = route->next) {
    bool method_ok = route->method[0] == '\0' ||
                     strcmp(route->method, method) == 0;
    bool path_ok = route->path[0] == '\0' || strcmp(route->path, path) == 0;
    if (!method_ok || !path_ok)
      continue;

    if (route->method[0] != '\0' && route->path[0] != '\0')
      return route;
    if (wildcard == NULL)
      wildcard = route;
  }
  return wildcard;
}

static const char* netHttpReason(int status) {
  switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 304: return "Not Modified";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 415: return "Unsupported Media Type";
    case 418: return "I'm a Teapot";
    case 500: return "Internal Server Error";
    case 501: return "Not Implemented";
    case 503: return "Service Unavailable";
    default: return "Status";
  }
}

bool netHttpBuildResponse(int status, const char* reason, const char* body,
                          uint32_t body_length, const char* extra_headers,
                          NetBuffer* response) {
  if (reason == NULL)
    reason = netHttpReason(status);

  bool has_type = extra_headers != NULL &&
                  (strstr(extra_headers, "Content-Type:") != NULL ||
                   strstr(extra_headers, "content-type:") != NULL);
  bool has_length = extra_headers != NULL &&
                    (strstr(extra_headers, "Content-Length:") != NULL ||
                     strstr(extra_headers, "content-length:") != NULL);

  bool ok = netBufferAppendFmt(response, "HTTP/1.1 %d %s\r\n", status, reason);
  if (ok && extra_headers != NULL)
    ok = netBufferAppend(response, extra_headers, strlen(extra_headers));
  if (ok && !has_type)
    ok = netBufferAppend(response, "Content-Type: text/plain; charset=utf-8\r\n",
                         strlen("Content-Type: text/plain; charset=utf-8\r\n"));
  if (ok && !has_length)
    ok = netBufferAppendFmt(response, "Content-Length: %u\r\n", body_length);
  if (ok)
    ok = netBufferAppend(response, "Connection: close\r\n\r\n",
                         strlen("Connection: close\r\n\r\n"));
  if (ok && body != NULL && body_length > 0)
    ok = netBufferAppend(response, body, body_length);

  return ok;
}

bool netHttpWriteResponse(int fd, int status, const char* reason,
                          const char* body, uint32_t body_length,
                          const char* extra_headers) {
  NetBuffer response = {0};
  if (!netHttpBuildResponse(status, reason, body, body_length, extra_headers,
                            &response)) {
    netBufferFree(&response);
    return false;
  }

  size_t sent = 0;
  while (sent < response.length) {
    int count = (int) send(fd, response.data + sent,
                           (size_t) (response.length - sent), 0);
    if (count <= 0) {
      netBufferFree(&response);
      return false;
    }
    sent += (size_t) count;
  }

  netBufferFree(&response);
  return true;
}

char* netHeadersFromMap(VM* vm, int map_slot) {
  Map* map = NULL;
  if (!netValidateMap(vm, map_slot, &map))
    return NULL;

  NetBuffer result = {0};
  for (uint32_t i = 0; i < map->order_keys.count; i++) {
    Var key = map->order_keys.data[i];
    Var value = mapGet(map, key);
    if (IS_UNDEF(value))
      continue;

    String* key_string = toString(vm, key);
    if (key_string == NULL || VM_HAS_ERROR(vm))
      break;
    String* value_string = toString(vm, value);
    if (value_string == NULL || VM_HAS_ERROR(vm))
      break;

    bool ok = netBufferAppend(&result, key_string->data, key_string->length) &&
              netBufferAppend(&result, ": ", 2) &&
              netBufferAppend(&result, value_string->data, value_string->length) &&
              netBufferAppend(&result, "\r\n", 2);
    if (!ok) {
      NET_ERROR(vm, "Out of memory while serializing headers.");
      break;
    }
  }

  if (VM_HAS_ERROR(vm) || result.data == NULL) {
    netBufferFree(&result);
    return NULL;
  }

  return netBufferTake(&result);
}

/*****************************************************************************/
/* SERVER THREAD                                                              */
/*****************************************************************************/

#ifdef _WIN32
static DWORD WINAPI netServerThreadProc(LPVOID param) {
  NetServerThread* server = (NetServerThread*) param;
  while (!server->stop) {
    if (!netWaitReadable(server->listen_fd, 0.25))
      continue;
    SOCKET client = accept(server->listen_fd, NULL, NULL);
    if (client == INVALID_SOCKET)
      continue;
    server->accept_fn(server->context, (int) client);
    NET_CLOSE(client);
  }
  return 0;
}
#else
static void* netServerThreadProc(void* param) {
  NetServerThread* server = (NetServerThread*) param;
  while (!server->stop) {
    if (!netWaitReadable(server->listen_fd, 0.25))
      continue;
    int client = (int) accept(server->listen_fd, NULL, NULL);
    if (client < 0)
      continue;
    server->accept_fn(server->context, client);
    NET_CLOSE(client);
  }
  return NULL;
}
#endif

bool netServerThreadStart(NetServerThread* server) {
  if (server->thread_started || server->accept_fn == NULL ||
      server->listen_fd == NET_INVALID_SOCKET)
    return false;

  server->stop = false;
#ifdef _WIN32
  server->thread = CreateThread(NULL, 0, netServerThreadProc, server, 0, NULL);
  if (server->thread == NULL)
    return false;
#else
  if (pthread_create(&server->thread, NULL, netServerThreadProc, server) != 0)
    return false;
#endif
  server->thread_started = true;
  return true;
}

void netServerThreadStop(NetServerThread* server) {
  if (!server->thread_started)
    return;

  server->stop = true;
#ifdef _WIN32
  shutdown(server->listen_fd, SD_BOTH);
  WaitForSingleObject(server->thread, INFINITE);
  CloseHandle(server->thread);
#else
  shutdown(server->listen_fd, SHUT_RDWR);
  pthread_join(server->thread, NULL);
#endif
  server->thread_started = false;
  server->thread = 0;
}

/*****************************************************************************/
/* URL PARSING                                                                */
/*****************************************************************************/

bool netParseUrl(const char* url, char* scheme, size_t scheme_size,
                 char* host, size_t host_size, int* port, char* path,
                 size_t path_size, bool* https) {
  if (url == NULL || url[0] == '\0')
    return false;

  const char* separator = strstr(url, "://");
  if (separator == NULL)
    return false;

  size_t scheme_length = (size_t) (separator - url);
  if (scheme_length == 0 || scheme_length >= scheme_size)
    return false;
  memcpy(scheme, url, scheme_length);
  scheme[scheme_length] = '\0';

  *https = strcmp(scheme, "https") == 0;
  if (!*https && strcmp(scheme, "http") != 0)
    return false;

  const char* authority = separator + 3;
  const char* path_start = strchr(authority, '/');
  const char* query = strchr(authority, '?');
  if (query != NULL && (path_start == NULL || query < path_start))
    path_start = query;

  size_t authority_length = (path_start != NULL)
                                ? (size_t) (path_start - authority)
                                : strlen(authority);
  if (authority_length == 0 || authority_length >= host_size)
    return false;

  // Strip user information if present.
  const char* at = memchr(authority, '@', authority_length);
  if (at != NULL) {
    authority = at + 1;
    authority_length -= (size_t) (at - (separator + 3)) + 1;
  }

  // Split host and port, taking care of IPv6 literals in brackets.
  const char* colon = NULL;
  if (authority[0] == '[') {
    const char* close = memchr(authority, ']', authority_length);
    if (close == NULL)
      return false;
    size_t host_length = (size_t) (close - authority) - 1;
    if (host_length == 0 || host_length >= host_size)
      return false;
    memcpy(host, authority + 1, host_length);
    host[host_length] = '\0';
    if ((size_t) (close - authority) + 1 < authority_length &&
        close[1] == ':')
      colon = close + 1;
  } else {
    colon = memchr(authority, ':', authority_length);
    size_t host_length = (colon != NULL) ? (size_t) (colon - authority)
                                         : authority_length;
    if (host_length == 0 || host_length >= host_size)
      return false;
    memcpy(host, authority, host_length);
    host[host_length] = '\0';
  }

  if (colon != NULL) {
    char* end = NULL;
    long parsed = strtol(colon + 1, &end, 10);
    if (end == colon + 1 || parsed < 1 || parsed > 65535)
      return false;
    *port = (int) parsed;
  } else {
    *port = *https ? 443 : 80;
  }

  if (path_start != NULL) {
    size_t length = strlen(path_start);
    if (length >= path_size)
      return false;
    memcpy(path, path_start, length);
    path[length] = '\0';
  } else {
    path[0] = '/';
    path[1] = '\0';
  }

  return true;
}
