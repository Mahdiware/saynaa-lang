/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "net/saynaa_net.h"
#include "net/saynaa_net_socket.h"

#include <ctype.h>

#define HTTP_MAX_RESPONSE (32u * 1024u * 1024u)
#define HTTP_TIMEOUT 5.0

/*****************************************************************************/
/* SHARED CLIENT HELPERS                                                       */
/*****************************************************************************/

static char hexDigit(unsigned value) {
  static const char digits[] = "0123456789ABCDEF";
  return digits[value & 0x0f];
}

static bool httpHeaderLookup(VM* vm, Map* headers, const char* key,
                             char* out, size_t out_size) {
  String* string_key = newString(vm, key);
  vmPushTempRef(vm, &string_key->_super);
  Var value = mapGet(headers, VAR_OBJ(string_key));
  vmPopTempRef(vm);

  if (IS_UNDEF(value) || !IS_OBJ_TYPE(value, OBJ_STRING)) {
    out[0] = '\0';
    return false;
  }

  String* text = (String*) AS_OBJ(value);
  size_t length = (text->length < out_size - 1) ? text->length : out_size - 1;
  memcpy(out, text->data, length);
  out[length] = '\0';
  return true;
}

static bool httpDecodeChunked(VM* vm, const char* body, size_t length,
                              NetBuffer* decoded) {
  size_t offset = 0;
  while (offset < length) {
    const char* line_end = strstr(body + offset, "\r\n");
    if (line_end == NULL) {
      NET_ERROR(vm, "Malformed chunked response: missing chunk size.");
      return false;
    }

    char* end = NULL;
    unsigned long chunk = strtoul(body + offset, &end, 16);
    if (end != line_end) {
      NET_ERROR(vm, "Malformed chunked response: invalid chunk size.");
      return false;
    }

    offset = (size_t) (line_end - body) + 2;
    if (chunk == 0)
      return true;
    if (chunk > length - offset) {
      NET_ERROR(vm, "Malformed chunked response: chunk exceeds body.");
      return false;
    }
    if (!netBufferAppend(decoded, body + offset, (size_t) chunk)) {
      NET_ERROR(vm, "Out of memory while decoding response.");
      return false;
    }
    offset += (size_t) chunk;
    if (offset + 2 > length || body[offset] != '\r' || body[offset + 1] != '\n') {
      NET_ERROR(vm, "Malformed chunked response: missing chunk terminator.");
      return false;
    }
    offset += 2;
  }

  NET_ERROR(vm, "Malformed chunked response: missing final chunk.");
  return false;
}

// Performs a complete HTTP request and writes a response map to [out_slot].
static bool httpPerform(VM* vm, const char* method, const char* url,
                        const char* body, uint32_t body_length,
                        int headers_slot, int out_slot) {
  char scheme[16], host[NI_MAXHOST], path[4096];
  int port = -1;
  bool https = false;
  if (!netParseUrl(url, scheme, sizeof(scheme), host, sizeof(host), &port,
                   path, sizeof(path), &https)) {
    NET_ERROR(vm, "Unsupported or invalid URL: %s", url);
    return false;
  }
  if (https) {
    NET_ERROR(vm, "The http module speaks plain HTTP only. Use the ssl "
                 "module to open a TLS connection first.");
    return false;
  }

  char port_text[16];
  snprintf(port_text, sizeof(port_text), "%d", port);

  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  hints.ai_protocol = IPPROTO_TCP;

  struct addrinfo* result = NULL;
  int status = getaddrinfo(host, port_text, &hints, &result);
  if (status != 0) {
    NET_ERROR(vm, "Could not resolve '%s': %s", host, gai_strerror(status));
    return false;
  }

  int fd = NET_INVALID_SOCKET;
  int last_error = 0;
  for (struct addrinfo* entry = result; entry != NULL; entry = entry->ai_next) {
    fd = (int) socket(entry->ai_family, entry->ai_socktype, entry->ai_protocol);
    if (fd == NET_INVALID_SOCKET) {
      last_error = errno;
      continue;
    }
    if (connect(fd, entry->ai_addr, entry->ai_addrlen) == 0)
      break;
    last_error = errno;
    NET_CLOSE(fd);
    fd = NET_INVALID_SOCKET;
  }
  freeaddrinfo(result);

  if (fd == NET_INVALID_SOCKET) {
    NET_ERROR(vm, "Could not connect to '%s:%d': %s", host, port,
              strerror(last_error));
    return false;
  }
  netSetTimeout(fd, HTTP_TIMEOUT);

  NetBuffer request = {0};
  bool ok = netBufferAppendFmt(&request,
                               "%s %s HTTP/1.1\r\n"
                               "Host: %s:%d\r\n"
                               "User-Agent: Saynaa-HTTP/1.0\r\n"
                               "Accept: */*\r\n"
                               "Connection: close\r\n",
                               method, path, host, port);

  // Custom headers are read from a map argument when provided.
  Map* custom = NULL;
  if (headers_slot > 0 && !netValidateMap(vm, headers_slot, &custom))
    ok = false;

  if (ok && custom != NULL) {
    for (uint32_t i = 0; i < custom->order_keys.count && ok; i++) {
      Var key = custom->order_keys.data[i];
      Var value = mapGet(custom, key);
      if (IS_UNDEF(value))
        continue;
      String* key_string = toString(vm, key);
      if (key_string == NULL || VM_HAS_ERROR(vm))
        break;
      String* value_string = toString(vm, value);
      if (value_string == NULL || VM_HAS_ERROR(vm))
        break;
      ok = netBufferAppend(&request, key_string->data, key_string->length) &&
           netBufferAppend(&request, ": ", 2) &&
           netBufferAppend(&request, value_string->data, value_string->length) &&
           netBufferAppend(&request, "\r\n", 2);
    }
  }

  if (ok && body_length > 0)
    ok = netBufferAppendFmt(&request, "Content-Length: %u\r\n", body_length);
  if (ok)
    ok = netBufferAppend(&request, "\r\n", 2);
  if (ok && body != NULL && body_length > 0)
    ok = netBufferAppend(&request, body, body_length);

  if (!ok || VM_HAS_ERROR(vm)) {
    NET_ERROR(vm, "Could not build the HTTP request.");
    netBufferFree(&request);
    NET_CLOSE(fd);
    return false;
  }

  size_t sent = 0;
  while (sent < request.length) {
    int count = (int) send(fd, request.data + sent,
                           (size_t) (request.length - sent), 0);
    if (count <= 0) {
      NET_ERROR(vm, "Failed to send HTTP request: %s", strerror(errno));
      netBufferFree(&request);
      NET_CLOSE(fd);
      return false;
    }
    sent += (size_t) count;
  }
  netBufferFree(&request);
  shutdown(fd, NET_SHUT_WR);

  NetBuffer response = {0};
  for (;;) {
    if (response.length >= HTTP_MAX_RESPONSE) {
      NET_ERROR(vm, "HTTP response is too large.");
      break;
    }
    if (!netWaitReadable(fd, HTTP_TIMEOUT)) {
      NET_ERROR(vm, "Timed out while reading the HTTP response.");
      break;
    }
    char chunk[8192];
    int received = (int) recv(fd, chunk, sizeof(chunk), 0);
    if (received < 0) {
      NET_ERROR(vm, "Failed to read HTTP response: %s", strerror(errno));
      break;
    }
    if (received == 0)
      break;
    if (!netBufferAppend(&response, chunk, (size_t) received)) {
      NET_ERROR(vm, "Out of memory while reading the HTTP response.");
      break;
    }
  }
  NET_CLOSE(fd);

  if (VM_HAS_ERROR(vm)) {
    netBufferFree(&response);
    return false;
  }

  const char* separator = strstr(response.data, "\r\n\r\n");
  if (separator == NULL) {
    netBufferFree(&response);
    NET_ERROR(vm, "Malformed HTTP response: missing header terminator.");
    return false;
  }

  size_t header_length = (size_t) (separator - response.data);
  size_t body_offset = header_length + 4;
  size_t response_body_length = response.length - body_offset;

  // Status line.
  char* line_copy = (char*) malloc(header_length + 1);
  if (line_copy == NULL) {
    netBufferFree(&response);
    NET_ERROR(vm, "Out of memory while parsing the HTTP response.");
    return false;
  }
  memcpy(line_copy, response.data, header_length);
  line_copy[header_length] = '\0';

  char* first_end = strstr(line_copy, "\r\n");
  if (first_end != NULL)
    *first_end = '\0';
  char* save = NULL;
#ifdef _WIN32
  char* version = strtok_s(line_copy, " ", &save);
  char* status_text = strtok_s(NULL, " ", &save);
  char* reason = strtok_s(NULL, "", &save);
#else
  char* version = strtok_r(line_copy, " ", &save);
  char* status_text = strtok_r(NULL, " ", &save);
  char* reason = strtok_r(NULL, "", &save);
#endif
  int status_code = (status_text != NULL) ? atoi(status_text) : 0;
  bool valid_status = version != NULL && strncmp(version, "HTTP/", 5) == 0 &&
                      status_text != NULL && status_code >= 100 && status_code <= 599;
  if (reason == NULL)
    reason = "";
  while (*reason == ' ')
    reason++;

  // Response headers map.
  reserveSlots(vm, 10);
  NewMap(vm, out_slot);
  if (!valid_status) {
    free(line_copy);
    netBufferFree(&response);
    NET_ERROR(vm, "Malformed HTTP status line.");
    return false;
  }

  netMapPutNumber(vm, out_slot, "status", (double) status_code);
  netMapPutString(vm, out_slot, "reason", reason, (uint32_t) strlen(reason));
  netMapPutString(vm, out_slot, "url", url, (uint32_t) strlen(url));

  NewMap(vm, 4);
  if (first_end != NULL) {
    char* cursor = first_end + 2;
    while (cursor < line_copy + header_length) {
      char* end = strstr(cursor, "\r\n");
      if (end == NULL)
        end = line_copy + header_length;
      char* colon = strchr(cursor, ':');
      if (colon != NULL && colon < end) {
        *colon = '\0';
        char* value = colon + 1;
        while (value < end && (*value == ' ' || *value == '\t'))
          value++;
        setSlotStringLength(vm, 5, cursor, (uint32_t) (colon - cursor));
        setSlotStringLength(vm, 6, value, (uint32_t) (end - value));
        MapSet(vm, 4, 5, 6);
      }
      if (end == line_copy + header_length)
        break;
      cursor = end + 2;
    }
  }
  setSlotString(vm, 7, "headers");
  MapSet(vm, out_slot, 7, 4);

  Map* response_headers = NULL;
  netValidateMap(vm, 4, &response_headers);

  char content_length_text[64];
  char transfer_encoding[64];
  httpHeaderLookup(vm, response_headers, "Content-Length",
                   content_length_text, sizeof(content_length_text));
  httpHeaderLookup(vm, response_headers, "Transfer-Encoding",
                   transfer_encoding, sizeof(transfer_encoding));

  const char* body_data = response.data + body_offset;
  NetBuffer decoded = {0};
  if (strstr(transfer_encoding, "chunked") != NULL) {
    if (!httpDecodeChunked(vm, body_data, response_body_length, &decoded)) {
      netBufferFree(&decoded);
      netBufferFree(&response);
      free(line_copy);
      return false;
    }
    body_data = decoded.data;
    body_length = decoded.length;
  } else if (content_length_text[0] != '\0') {
    long declared = strtol(content_length_text, NULL, 10);
    if (declared >= 0 && (size_t) declared < response_body_length)
      response_body_length = (size_t) declared;
  }

  setSlotString(vm, 7, "body");
  setSlotStringLength(vm, 6, body_data, (uint32_t) response_body_length);
  MapSet(vm, out_slot, 7, 6);

  free(line_copy);
  netBufferFree(&decoded);
  netBufferFree(&response);
  return true;
}

/*****************************************************************************/
/* CLIENT FUNCTIONS                                                            */
/*****************************************************************************/

saynaa_function(_httpParseUrl, "http.parse_url(url:String) -> Map",
                "Returns {scheme, host, port, path, https} for a URL.") {
  const char* url = NULL;
  if (!ValidateSlotString(vm, 1, &url, NULL))
    return;

  char scheme[16], host[NI_MAXHOST], path[4096];
  int port = -1;
  bool https = false;
  if (!netParseUrl(url, scheme, sizeof(scheme), host, sizeof(host), &port,
                   path, sizeof(path), &https)) {
    NET_ERROR(vm, "Unsupported or invalid URL: %s", url);
    return;
  }

  reserveSlots(vm, 8);
  NewMap(vm, 0);
  netMapPutString(vm, 0, "scheme", scheme, (uint32_t) strlen(scheme));
  netMapPutString(vm, 0, "host", host, (uint32_t) strlen(host));
  netMapPutNumber(vm, 0, "port", (double) port);
  netMapPutString(vm, 0, "path", path, (uint32_t) strlen(path));
  netMapPutBool(vm, 0, "https", https);
}

saynaa_function(_httpUrlEncode, "http.urlencode(value:String) -> String",
                "Percent-encodes a value for use in a URL.") {
  const char* value = NULL;
  uint32_t length = 0;
  if (!ValidateSlotString(vm, 1, &value, &length))
    return;

  NetBuffer encoded = {0};
  bool ok = true;
  for (uint32_t i = 0; i < length && ok; i++) {
    unsigned char c = (unsigned char) value[i];
    bool unreserved = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '-' || c == '_' ||
                      c == '.' || c == '~';
    if (unreserved) {
      ok = netBufferAppend(&encoded, &c, 1);
    } else {
      char escape[3] = {'%', hexDigit(c >> 4), hexDigit(c)};
      ok = netBufferAppend(&encoded, escape, sizeof(escape));
    }
  }
  if (!ok) {
    netBufferFree(&encoded);
    NET_ERROR(vm, "Out of memory while encoding URL.");
    return;
  }
  setSlotStringLength(vm, 0, encoded.data, (uint32_t) encoded.length);
  netBufferFree(&encoded);
}

saynaa_function(_httpRequest,
                "http.request(method:String, url:String, [body:String], "
                "[headers:Map]) -> Map",
                "Performs an HTTP request and returns the response map.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 2, 4))
    return;

  const char* method = NULL;
  const char* url = NULL;
  if (!ValidateSlotString(vm, 1, &method, NULL) ||
      !ValidateSlotString(vm, 2, &url, NULL))
    return;

  const char* body = NULL;
  uint32_t body_length = 0;
  int headers_slot = -1;
  if (argc >= 3) {
    if (GetSlotType(vm, 3) == vSTRING) {
      if (!ValidateSlotString(vm, 3, &body, &body_length))
        return;
    } else if (GetSlotType(vm, 3) == vMAP) {
      headers_slot = 3;
    } else {
      NET_ERROR(vm, "The third argument must be a body String or headers Map.");
      return;
    }
  }
  if (argc >= 4) {
    if (GetSlotType(vm, 4) != vMAP) {
      NET_ERROR(vm, "The fourth argument must be a headers Map.");
      return;
    }
    headers_slot = 4;
  }

  httpPerform(vm, method, url, body, body_length, headers_slot, 0);
}

#define HTTP_METHOD_FN(fn_name, method_name, signature, doc)          \
  saynaa_function(fn_name, signature, doc) {                          \
    int argc = GetArgc(vm);                                           \
    if (!CheckArgcRange(vm, argc, 1, 3))                              \
      return;                                                         \
    const char* url = NULL;                                           \
    if (!ValidateSlotString(vm, 1, &url, NULL))                       \
      return;                                                         \
    const char* body = NULL;                                          \
    uint32_t body_length = 0;                                         \
    int headers_slot = -1;                                            \
    if (argc >= 2) {                                                  \
      if (GetSlotType(vm, 2) == vSTRING) {                            \
        if (!ValidateSlotString(vm, 2, &body, &body_length))          \
          return;                                                     \
      } else if (GetSlotType(vm, 2) == vMAP) {                        \
        headers_slot = 2;                                             \
      } else {                                                        \
        NET_ERROR(vm, "Expected a String body or Map headers.");      \
        return;                                                       \
      }                                                               \
    }                                                                 \
    if (argc >= 3) {                                                  \
      if (GetSlotType(vm, 3) != vMAP) {                               \
        NET_ERROR(vm, "Expected a Map of headers.");                  \
        return;                                                       \
      }                                                               \
      headers_slot = 3;                                               \
    }                                                                 \
    httpPerform(vm, method_name, url, body, body_length,              \
                headers_slot, 0);                                     \
  }

HTTP_METHOD_FN(_httpGet, "GET",
               "http.get(url:String, [headers:Map]) -> Map",
               "Performs a GET request.")
HTTP_METHOD_FN(_httpPost, "POST",
               "http.post(url:String, [body:String], [headers:Map]) -> Map",
               "Performs a POST request.")
HTTP_METHOD_FN(_httpPut, "PUT",
               "http.put(url:String, [body:String], [headers:Map]) -> Map",
               "Performs a PUT request.")
HTTP_METHOD_FN(_httpPatch, "PATCH",
               "http.patch(url:String, [body:String], [headers:Map]) -> Map",
               "Performs a PATCH request.")
HTTP_METHOD_FN(_httpDelete, "DELETE",
               "http.delete_request(url:String, [body:String], [headers:Map]) -> Map",
               "Performs a DELETE request.")

/*****************************************************************************/
/* SERVER                                                                     */
/*****************************************************************************/

typedef struct {
  NetServerThread worker;
  NetRoute* routes;
  NetRoute fallback;
  int listen_fd;
  int port;
  Handle* socket_handle;
  bool started;
} HttpServer;

static HttpServer* httpServerThis(VM* vm) {
  return (HttpServer*) netGetNativeThis(vm, "Server");
}

// Detach the script-visible Socket from the listening descriptor before the
// descriptor is closed, so the socket finalizer cannot close it twice.
static void httpServerDetachSocket(VM* vm, HttpServer* server) {
  if (server->socket_handle == NULL)
    return;
  setSlotHandle(vm, 0, server->socket_handle);
  NetSocket* exposed = (NetSocket*) netGetNativeAt(vm, 0, "Socket");
  if (exposed != NULL) {
    exposed->fd = NET_INVALID_SOCKET;
    exposed->closed = true;
  }
  releaseHandle(vm, server->socket_handle);
  server->socket_handle = NULL;
}

static void httpRouteListClear(NetRoute* route) {
  while (route != NULL) {
    NetRoute* next = route->next;
    free(route->method);
    free(route->path);
    free(route->body);
    free(route->headers);
    free(route);
    route = next;
  }
}

static bool httpServerAccept(void* context, int client_fd) {
  HttpServer* server = (HttpServer*) context;
  NetHttpRequest request;
  if (!netHttpReadRequest(client_fd, &request))
    return false;

  const NetRoute* route = netRouteFind(server->routes, request.method,
                                       request.path);
  if (route == NULL && server->fallback.status != 0)
    route = &server->fallback;

  NetBuffer expanded = {0};
  const char* response_body = (route != NULL) ? route->body : "Not Found";
  uint32_t response_length = (route != NULL)
                                 ? route->body_length
                                 : (uint32_t) strlen("Not Found");
  if (route != NULL && strchr(route->body, '{') != NULL) {
    if (netExpandTemplate(route->body, route->body_length,
                          request.method, strlen(request.method),
                          request.path, strlen(request.path),
                          request.body.data, request.body.length,
                          &expanded)) {
      response_body = expanded.data;
      response_length = (uint32_t) expanded.length;
    }
  }

  bool ok = netHttpWriteResponse(client_fd,
                                 (route != NULL) ? route->status : 404,
                                 NULL, response_body, response_length,
                                 (route != NULL) ? route->headers : NULL);

  netBufferFree(&expanded);
  netHttpRequestClear(&request);
  return ok;
}

static void httpServerFillRoute(VM* vm, NetRoute* route, const char* method,
                                const char* path, int status, const char* body,
                                uint32_t body_length, int headers_slot) {
  route->method = strdup((method != NULL && method[0] != '\0') ? method : "");
  route->path = strdup((path != NULL && path[0] != '\0') ? path : "");
  route->body = (char*) malloc(body_length + 1);
  if (route->body != NULL) {
    if (body_length > 0)
      memcpy(route->body, body, body_length);
    route->body[body_length] = '\0';
  }
  route->body_length = body_length;
  route->status = status;
  if (headers_slot > 0)
    route->headers = netHeadersFromMap(vm, headers_slot);
}

saynaa_function(_httpServerInit, "Server._init() -> Null",
                "Creates a new HTTP server.") {
  HttpServer* server = (HttpServer*) GetThis(vm);
  memset(server, 0, sizeof(*server));
  server->listen_fd = NET_INVALID_SOCKET;
}

saynaa_function(_httpServerBind, "Server.bind(host:String, port:Number) -> Null",
                "Binds the server to a local address.") {
  HttpServer* server = httpServerThis(vm);
  if (server == NULL || server->started) {
    NET_ERROR(vm, "Cannot bind a running server.");
    return;
  }

  const char* host = NULL;
  double port_number = 0;
  if (!ValidateSlotString(vm, 1, &host, NULL) ||
      !ValidateSlotNumber(vm, 2, &port_number))
    return;
  if (port_number < 0 || port_number > 65535) {
    NET_ERROR(vm, "Port must be between 0 and 65535.");
    return;
  }

  char port[16];
  snprintf(port, sizeof(port), "%d", (int) port_number);
  NetAddr address;
  if (!netResolveAddr(vm, host, port, AF_UNSPEC, true, &address))
    return;

  if (server->listen_fd == NET_INVALID_SOCKET) {
    server->listen_fd = (int) socket(address.family, SOCK_STREAM, 0);
    if (server->listen_fd == NET_INVALID_SOCKET) {
      NET_ERRNO(vm, socket);
      return;
    }
  }

  int reuse = 1;
  setsockopt(server->listen_fd, SOL_SOCKET, SO_REUSEADDR,
             (const char*) &reuse, sizeof(reuse));
  if (bind(server->listen_fd, (const struct sockaddr*) &address.addr,
           address.length) != 0) {
    NET_ERRNO(vm, bind);
    return;
  }

  NetAddr local;
  if (netSocketAddress(vm, server->listen_fd, &local, false)) {
    char service[NI_MAXSERV];
    char name[NI_MAXHOST];
    getnameinfo((const struct sockaddr*) &local.addr, local.length,
                name, sizeof(name), service, sizeof(service),
                NI_NUMERICHOST | NI_NUMERICSERV);
    server->port = atoi(service);
  }
}

saynaa_function(_httpServerListen, "Server.listen([backlog:Number]) -> Null",
                "Starts listening for incoming connections.") {
  int argc = GetArgc(vm);
  HttpServer* server = httpServerThis(vm);
  if (server == NULL)
    return;

  int backlog = 16;
  if (argc == 1 && !ValidateSlotInteger(vm, 1, &backlog))
    return;
  if (server->listen_fd == NET_INVALID_SOCKET) {
    NET_ERROR(vm, "Server is not bound to an address.");
    return;
  }
  if (listen(server->listen_fd, backlog) != 0)
    NET_ERRNO(vm, listen);
}

saynaa_function(_httpServerRoute,
                "Server.route(method:String, path:String, status:Number, "
                "body:String, [headers:Map]) -> Null",
                "Registers a static response. Use an empty string as a wildcard.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 4, 5))
    return;

  HttpServer* server = httpServerThis(vm);
  if (server == NULL || server->started) {
    NET_ERROR(vm, "Routes must be registered before start().");
    return;
  }

  const char* method = NULL;
  const char* path = NULL;
  const char* body = NULL;
  uint32_t body_length = 0;
  double status = 0;
  if (!ValidateSlotString(vm, 1, &method, NULL) ||
      !ValidateSlotString(vm, 2, &path, NULL) ||
      !ValidateSlotNumber(vm, 3, &status) ||
      !ValidateSlotString(vm, 4, &body, &body_length))
    return;
  if (status < 100 || status > 599 || status != (double) (int) status) {
    NET_ERROR(vm, "Status must be an integer between 100 and 599.");
    return;
  }

  NetRoute* route = (NetRoute*) calloc(1, sizeof(NetRoute));
  if (route == NULL) {
    NET_ERROR(vm, "Out of memory while registering a route.");
    return;
  }
  httpServerFillRoute(vm, route, method, path, (int) status, body,
                      body_length, argc == 5 ? 5 : -1);
  if (VM_HAS_ERROR(vm)) {
    httpRouteListClear(route);
    return;
  }

  NetRoute** tail = &server->routes;
  while (*tail != NULL)
    tail = &(*tail)->next;
  *tail = route;
}

saynaa_function(_httpServerDefault,
                "Server.default(status:Number, body:String, [headers:Map]) -> Null",
                "Registers the fallback response for unmatched requests.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 2, 3))
    return;

  HttpServer* server = httpServerThis(vm);
  if (server == NULL || server->started) {
    NET_ERROR(vm, "The fallback must be registered before start().");
    return;
  }

  double status = 0;
  const char* body = NULL;
  uint32_t body_length = 0;
  if (!ValidateSlotNumber(vm, 1, &status) ||
      !ValidateSlotString(vm, 2, &body, &body_length))
    return;
  if (status < 100 || status > 599) {
    NET_ERROR(vm, "Status must be an integer between 100 and 599.");
    return;
  }

  free(server->fallback.method);
  free(server->fallback.path);
  free(server->fallback.body);
  free(server->fallback.headers);
  memset(&server->fallback, 0, sizeof(server->fallback));
  httpServerFillRoute(vm, &server->fallback, "", "", (int) status, body,
                      body_length, argc == 3 ? 3 : -1);
}

saynaa_function(_httpServerStart, "Server.start() -> Null",
                "Starts the background thread that serves requests.") {
  HttpServer* server = httpServerThis(vm);
  if (server == NULL)
    return;
  if (server->started) {
    NET_ERROR(vm, "Server is already running.");
    return;
  }
  if (server->listen_fd == NET_INVALID_SOCKET) {
    NET_ERROR(vm, "Server is not bound to an address.");
    return;
  }

  server->worker.accept_fn = httpServerAccept;
  server->worker.context = server;
  server->worker.listen_fd = server->listen_fd;
  if (!netServerThreadStart(&server->worker)) {
    NET_ERROR(vm, "Could not start the HTTP server thread.");
    return;
  }
  server->started = true;
}

saynaa_function(_httpServerStop, "Server.stop() -> Null",
                "Stops the server thread. The server cannot be restarted.") {
  HttpServer* server = httpServerThis(vm);
  if (server == NULL)
    return;
  netServerThreadStop(&server->worker);
  server->started = false;
  if (server->listen_fd != NET_INVALID_SOCKET) {
    NET_CLOSE(server->listen_fd);
    server->listen_fd = NET_INVALID_SOCKET;
  }
  httpServerDetachSocket(vm, server);
}

saynaa_function(_httpServerPort, "Server.port() -> Number",
                "Returns the bound port (an ephemeral port when bound to 0).") {
  HttpServer* server = httpServerThis(vm);
  if (server == NULL)
    return;
  setSlotNumber(vm, 0, (double) server->port);
}

saynaa_function(_httpServerSocket,
                "Server.socket() -> socket.Socket",
                "Returns the listening socket, useful for asyncio.add_reader.") {
  HttpServer* server = httpServerThis(vm);
  if (server == NULL)
    return;
  if (server->socket_handle == NULL) {
    if (server->listen_fd == NET_INVALID_SOCKET) {
      NET_ERROR(vm, "Server is not bound to an address.");
      return;
    }
    if (!netNewModuleInstance(vm, "socket", "Socket", 0))
      return;
    NetSocket* socket = (NetSocket*) GetSlotNativeInstance(vm, 0);
    socket->fd = server->listen_fd;
    socket->domain = AF_INET;
    socket->type = SOCK_STREAM;
    socket->blocking = true;
    server->socket_handle = GetSlotHandle(vm, 0);
  }
  setSlotHandle(vm, 0, server->socket_handle);
}

static void* _httpServerNew(VM* vm) {
  HttpServer* server = (HttpServer*) Realloc(vm, NULL, sizeof(HttpServer));
  if (server == NULL)
    return NULL;
  memset(server, 0, sizeof(*server));
  server->listen_fd = NET_INVALID_SOCKET;
  return server;
}

static void _httpServerDelete(VM* vm, void* ptr) {
  HttpServer* server = (HttpServer*) ptr;
  if (server == NULL)
    return;

  netServerThreadStop(&server->worker);
  if (server->listen_fd != NET_INVALID_SOCKET) {
    NET_CLOSE(server->listen_fd);
    server->listen_fd = NET_INVALID_SOCKET;
  }
  httpServerDetachSocket(vm, server);

  httpRouteListClear(server->routes);
  free(server->fallback.method);
  free(server->fallback.path);
  free(server->fallback.body);
  free(server->fallback.headers);
  Realloc(vm, server, 0);
}

/*****************************************************************************/
/* MODULE REGISTER                                                            */
/*****************************************************************************/

void registerModuleHttp(VM* vm) {
  Handle* module = NewModule(vm, "http");

  REGISTER_FN(module, "parse_url", _httpParseUrl, 1);
  REGISTER_FN(module, "urlencode", _httpUrlEncode, 1);
  REGISTER_FN(module, "request", _httpRequest, -1);
  REGISTER_FN(module, "get", _httpGet, -1);
  REGISTER_FN(module, "post", _httpPost, -1);
  REGISTER_FN(module, "put", _httpPut, -1);
  REGISTER_FN(module, "patch", _httpPatch, -1);
  // 'delete' is a language keyword, so the callable name is delete_request.
  REGISTER_FN(module, "delete_request", _httpDelete, -1);
  REGISTER_FN(module, "del", _httpDelete, -1);

  Handle* server = NewClass(vm, "Server", NULL, module, _httpServerNew,
                            _httpServerDelete,
                            "A threaded HTTP server with static routes.");
  ADD_METHOD(server, "_init", _httpServerInit, 0);
  ADD_METHOD(server, "bind", _httpServerBind, 2);
  ADD_METHOD(server, "listen", _httpServerListen, -1);
  ADD_METHOD(server, "route", _httpServerRoute, -1);
  ADD_METHOD(server, "default", _httpServerDefault, -1);
  ADD_METHOD(server, "start", _httpServerStart, 0);
  ADD_METHOD(server, "stop", _httpServerStop, 0);
  ADD_METHOD(server, "port", _httpServerPort, 0);
  ADD_METHOD(server, "socket", _httpServerSocket, 0);

  registerModule(vm, module);
  releaseHandle(vm, server);
  releaseHandle(vm, module);
}
