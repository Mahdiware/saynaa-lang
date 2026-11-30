/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "net/saynaa_net.h"
#include "net/saynaa_net_socket.h"

#ifndef NO_OPENSSL

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#define SSL_IO_TIMEOUT 5.0

/*****************************************************************************/
/* TYPES                                                                      */
/*****************************************************************************/

typedef struct {
  SSL_CTX* ctx;
  bool verify;
  bool server;
} SSLContext;

typedef struct {
  SSL* ssl;
  NetSocket* socket;
  Handle* socket_handle;
  bool server;
  bool handshaken;
  bool closed;
} SSLConnection;

typedef struct {
  SSL_CTX* ctx;
  Handle* ctx_handle; // keeps the context instance alive for the worker
  NetServerThread worker;
  NetRoute* routes;
  NetRoute fallback;
  int listen_fd;
  int port;
} SSLServer;

/*****************************************************************************/
/* HELPERS                                                                    */
/*****************************************************************************/

static SSLContext* sslContextThis(VM* vm) {
  return (SSLContext*) netGetNativeThis(vm, "SSLContext");
}

static SSLConnection* sslConnectionThis(VM* vm) {
  return (SSLConnection*) netGetNativeThis(vm, "SSLConnection");
}

static SSLServer* sslServerThis(VM* vm) {
  return (SSLServer*) netGetNativeThis(vm, "SSLServer");
}

static void sslSetError(VM* vm, const char* action) {
  unsigned long code = ERR_get_error();
  char message[256];
  if (code != 0) {
    ERR_error_string_n(code, message, sizeof(message));
    NET_ERROR(vm, "SSL %s failed: %s", action, message);
  } else {
    NET_ERROR(vm, "SSL %s failed: %s", action, strerror(errno));
  }
}

static bool sslWaitFor(int fd, int result, int want) {
  if ((result & want) != 0)
    return netWaitWritable(fd, SSL_IO_TIMEOUT);
  return netWaitReadable(fd, SSL_IO_TIMEOUT);
}

static bool sslHandshake(SSL* ssl, bool server) {
  int fd = SSL_get_fd(ssl);
  for (int attempt = 0; attempt < 64; attempt++) {
    int result = server ? SSL_accept(ssl) : SSL_connect(ssl);
    if (result == 1)
      return true;
    if (result <= 0) {
      int error = SSL_get_error(ssl, result);
      if ((error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) &&
          sslWaitFor(fd, error, SSL_ERROR_WANT_WRITE))
        continue;
      return false;
    }
  }
  return false;
}

static bool sslSendAll(SSL* ssl, const char* data, uint32_t length,
                       uint32_t* written) {
  size_t sent = 0;
  while (sent < length) {
    int count = SSL_write(ssl, data + sent, (int) (length - sent));
    if (count > 0) {
      sent += (size_t) count;
      continue;
    }
    int error = SSL_get_error(ssl, count);
    if ((error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) &&
        sslWaitFor(SSL_get_fd(ssl), error, SSL_ERROR_WANT_WRITE))
      continue;
    *written = (uint32_t) sent;
    return false;
  }
  *written = (uint32_t) sent;
  return true;
}

static bool sslRecvSome(SSL* ssl, char* buffer, size_t size, uint32_t* received,
                        bool* clean_close) {
  if (clean_close != NULL)
    *clean_close = false;
  for (;;) {
    int count = SSL_read(ssl, buffer, (int) size);
    if (count > 0) {
      *received = (uint32_t) count;
      return true;
    }
    int error = SSL_get_error(ssl, count);
    if (error == SSL_ERROR_ZERO_RETURN && clean_close != NULL)
      *clean_close = true;
    if ((error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE) &&
        sslWaitFor(SSL_get_fd(ssl), error, SSL_ERROR_WANT_WRITE))
      continue;
    *received = 0;
    return false;
  }
}

static void sslRouteListClear(NetRoute* route) {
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

static void sslFillRoute(VM* vm, NetRoute* route, const char* method,
                         const char* path, int status, const char* body,
                         uint32_t body_length, int headers_slot) {
  route->method = NET_STRDUP((method != NULL && method[0] != '\0') ? method : "");
  route->path = NET_STRDUP((path != NULL && path[0] != '\0') ? path : "");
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

static bool sslServerAccept(void* context, int client_fd) {
  SSLServer* server = (SSLServer*) context;
  SSL* ssl = SSL_new(server->ctx);
  if (ssl == NULL)
    return false;

  netSetTimeout(client_fd, SSL_IO_TIMEOUT);
  if (SSL_set_fd(ssl, client_fd) != 1 || !sslHandshake(ssl, true)) {
    SSL_free(ssl);
    return false;
  }

  NetBuffer received = {0};
  NetBuffer request_bytes = {0};
  bool ok = false;
  char chunk[4096];

  // Read until the complete HTTP request (including a body) is available.
  for (int attempt = 0; attempt < 32; attempt++) {
    uint32_t count = 0;
    if (!sslRecvSome(ssl, chunk, sizeof(chunk), &count, NULL))
      break;
    if (!netBufferAppend(&request_bytes, chunk, count))
      break;

    const char* header_end = strstr(request_bytes.data, "\r\n\r\n");
    if (header_end == NULL)
      continue;
    const char* length_key = strstr(request_bytes.data, "Content-Length:");
    size_t expected = 0;
    if (length_key != NULL) {
      expected = (size_t) strtoul(length_key + strlen("Content-Length:"), NULL, 10);
    }
    size_t header_bytes = (size_t) (header_end - request_bytes.data) + 4;
    if (request_bytes.length >= header_bytes + expected) {
      ok = true;
      break;
    }
  }

  if (ok) {
    // Reuse the plain-text parser by handing it a temporary socket pair is
    // overkill; parse the already buffered request directly.
    const char* first_line_end = strstr(request_bytes.data, "\r\n");
    const char* header_end = strstr(request_bytes.data, "\r\n\r\n");
    if (first_line_end != NULL && header_end != NULL) {
      char method[32] = "", path[2048] = "", version[32] = "";
      size_t line_length = (size_t) (first_line_end - request_bytes.data);
      char* line = (char*) malloc(line_length + 1);
      if (line != NULL) {
        memcpy(line, request_bytes.data, line_length);
        line[line_length] = '\0';
        char* save = NULL;
        char* m = NET_STRTOK_R(line, " ", &save);
        char* p = NET_STRTOK_R(NULL, " ", &save);
        char* v = NET_STRTOK_R(NULL, " ", &save);
        if (m != NULL && p != NULL && v != NULL) {
          snprintf(method, sizeof(method), "%s", m);
          snprintf(path, sizeof(path), "%s", p);
          snprintf(version, sizeof(version), "%s", v);
          const NetRoute* route = netRouteFind(server->routes, method, path);
          if (route == NULL && server->fallback.status != 0)
            route = &server->fallback;

          NetBuffer expanded = {0};
          const char* response_body =
              (route != NULL) ? route->body : "Not Found";
          uint32_t response_length = (route != NULL)
                                         ? route->body_length
                                         : (uint32_t) strlen("Not Found");
          if (route != NULL && strchr(route->body, '{') != NULL) {
            size_t header_bytes =
                (size_t) (header_end - request_bytes.data) + 4;
            if (netExpandTemplate(route->body, route->body_length,
                                  method, strlen(method), path, strlen(path),
                                  request_bytes.data + header_bytes,
                                  request_bytes.length - header_bytes,
                                  &expanded)) {
              response_body = expanded.data;
              response_length = (uint32_t) expanded.length;
            }
          }

          bool built = netHttpBuildResponse(
              route != NULL ? route->status : 404, NULL, response_body,
              response_length, route != NULL ? route->headers : NULL, &received);
          netBufferFree(&expanded);

          if (built) {
            uint32_t sent = 0;
            ok = sslSendAll(ssl, received.data, (uint32_t) received.length,
                            &sent);
          } else {
            ok = false;
          }
        } else {
          ok = false;
        }
        free(line);
      } else {
        ok = false;
      }
    } else {
      ok = false;
    }
  }

  netBufferFree(&received);
  netBufferFree(&request_bytes);
  SSL_shutdown(ssl);
  SSL_free(ssl);
  return ok;
}

/*****************************************************************************/
/* SSL CONTEXT                                                                 */
/*****************************************************************************/

saynaa_function(_sslContextInit, "SSLContext._init([mode:String]) -> Null",
                "Creates a TLS context. Mode is 'client' (default) or 'server'.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 1))
    return;

  SSLContext* context = (SSLContext*) GetThis(vm);
  const char* mode = "client";
  if (argc == 1 && !ValidateSlotString(vm, 1, &mode, NULL))
    return;
  if (strcmp(mode, "client") == 0)
    context->server = false;
  else if (strcmp(mode, "server") == 0)
    context->server = true;
  else {
    NET_ERROR(vm, "Invalid SSL mode '%s'. Use 'client' or 'server'.", mode);
    return;
  }

  const SSL_METHOD* method = context->server ? TLS_server_method()
                                             : TLS_client_method();
  context->ctx = SSL_CTX_new(method);
  if (context->ctx == NULL) {
    sslSetError(vm, "SSL_CTX_new");
    return;
  }
  SSL_CTX_set_min_proto_version(context->ctx, TLS1_2_VERSION);
  context->verify = false;
}

saynaa_function(_sslSetVerify,
                "SSLContext.set_verify(verify:Bool, [depth:Number]) -> Null",
                "Enables or disables peer certificate verification.") {
  int argc = GetArgc(vm);
  SSLContext* context = sslContextThis(vm);
  if (context == NULL || context->ctx == NULL) {
    NET_ERROR(vm, "SSLContext is not initialized.");
    return;
  }

  bool verify = false;
  int depth = 9;
  if (!ValidateSlotBool(vm, 1, &verify))
    return;
  if (argc == 2 && !ValidateSlotInteger(vm, 2, &depth))
    return;
  if (depth < 0) {
    NET_ERROR(vm, "Verification depth cannot be negative.");
    return;
  }

  SSL_CTX_set_verify(context->ctx,
                     verify ? SSL_VERIFY_PEER : SSL_VERIFY_NONE, NULL);
  SSL_CTX_set_verify_depth(context->ctx, depth);
  context->verify = verify;
}

saynaa_function(_sslLoadVerifyLocations,
                "SSLContext.load_verify_locations(cafile:String, "
                "[capath:String|Null]) -> Null",
                "Loads trusted CA certificates from a file or directory.") {
  int argc = GetArgc(vm);
  SSLContext* context = sslContextThis(vm);
  if (context == NULL || context->ctx == NULL) {
    NET_ERROR(vm, "SSLContext is not initialized.");
    return;
  }

  const char* file = NULL;
  const char* path = NULL;
  if (!ValidateSlotString(vm, 1, &file, NULL))
    return;
  if (argc == 2 && GetSlotType(vm, 2) != vNULL &&
      !ValidateSlotString(vm, 2, &path, NULL))
    return;

  if (SSL_CTX_load_verify_locations(context->ctx, file, path) != 1)
    sslSetError(vm, "SSL_CTX_load_verify_locations");
}

saynaa_function(_sslDefaultVerifyPaths,
                "SSLContext.set_default_verify_paths() -> Null",
                "Loads the operating system's default CA store.") {
  SSLContext* context = sslContextThis(vm);
  if (context == NULL || context->ctx == NULL) {
    NET_ERROR(vm, "SSLContext is not initialized.");
    return;
  }
  if (SSL_CTX_set_default_verify_paths(context->ctx) != 1)
    sslSetError(vm, "SSL_CTX_set_default_verify_paths");
}

saynaa_function(_sslLoadCertChain,
                "SSLContext.load_cert_chain(certfile:String, keyfile:String) -> Null",
                "Loads a certificate chain and private key for TLS servers.") {
  SSLContext* context = sslContextThis(vm);
  if (context == NULL || context->ctx == NULL) {
    NET_ERROR(vm, "SSLContext is not initialized.");
    return;
  }

  const char* certificate = NULL;
  const char* key = NULL;
  if (!ValidateSlotString(vm, 1, &certificate, NULL) ||
      !ValidateSlotString(vm, 2, &key, NULL))
    return;

  if (SSL_CTX_use_certificate_chain_file(context->ctx, certificate) != 1) {
    sslSetError(vm, "SSL_CTX_use_certificate_chain_file");
    return;
  }
  if (SSL_CTX_use_PrivateKey_file(context->ctx, key, SSL_FILETYPE_PEM) != 1) {
    sslSetError(vm, "SSL_CTX_use_PrivateKey_file");
    return;
  }
  if (SSL_CTX_check_private_key(context->ctx) != 1)
    sslSetError(vm, "SSL_CTX_check_private_key");
}

saynaa_function(_sslContextGetter, "SSLContext._getter(name:String) -> Var",
                "Exposes verify and server flags.") {
  const char* name = NULL;
  if (!ValidateSlotString(vm, 1, &name, NULL))
    return;
  SSLContext* context = sslContextThis(vm);
  if (context == NULL)
    return;

  if (strcmp(name, "verify") == 0)
    setSlotBool(vm, 0, context->verify);
  else if (strcmp(name, "server") == 0)
    setSlotBool(vm, 0, context->server);
  else
    setSlotNull(vm, 0);
}

saynaa_function(_sslCreateDefaultContext,
                "ssl.create_default_context() -> SSLContext",
                "Creates a client context with verification and the system CA "
                "store enabled.") {
  if (!netNewModuleInstance(vm, "ssl", "SSLContext", 0))
    return;
  SSLContext* context = (SSLContext*) GetSlotNativeInstance(vm, 0);
  const SSL_METHOD* method = TLS_client_method();
  context->ctx = SSL_CTX_new(method);
  if (context->ctx == NULL) {
    sslSetError(vm, "SSL_CTX_new");
    return;
  }
  SSL_CTX_set_min_proto_version(context->ctx, TLS1_2_VERSION);
  SSL_CTX_set_verify(context->ctx, SSL_VERIFY_PEER, NULL);
  SSL_CTX_set_verify_depth(context->ctx, 9);
  context->verify = true;
  if (SSL_CTX_set_default_verify_paths(context->ctx) != 1)
    sslSetError(vm, "SSL_CTX_set_default_verify_paths");
}

/*****************************************************************************/
/* SSL CONNECTION                                                              */
/*****************************************************************************/

saynaa_function(_sslWrapSocket,
                "ssl.wrap_socket(context:SSLContext, socket:Socket, "
                "[hostname:String]) -> SSLConnection",
                "Wraps a connected socket in a TLS connection.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 2, 3))
    return;

  SSLContext* context = (SSLContext*) netGetNativeAt(vm, 1, "SSLContext");
  if (context == NULL || context->ctx == NULL) {
    NET_ERROR(vm, "SSLContext is not initialized.");
    return;
  }

  NetSocket* socket = (NetSocket*) netGetNativeAt(vm, 2, "Socket");
  if (socket == NULL || socket->closed || socket->fd == NET_INVALID_SOCKET) {
    NET_ERROR(vm, "The socket must be open before wrapping it.");
    return;
  }

  if (!netNewModuleInstance(vm, "ssl", "SSLConnection", 0))
    return;

  SSLConnection* connection =
      (SSLConnection*) GetSlotNativeInstance(vm, 0);
  connection->ssl = SSL_new(context->ctx);
  if (connection->ssl == NULL) {
    sslSetError(vm, "SSL_new");
    return;
  }
  if (SSL_set_fd(connection->ssl, socket->fd) != 1) {
    sslSetError(vm, "SSL_set_fd");
    return;
  }

  // Keep the script's Socket instance alive for as long as this connection
  // exists. The native pointer is valid until the socket object is collected.
  connection->socket = socket;
  // Copy the socket value into a temporary slot, then capture a handle so the
  // script-level Socket instance cannot be collected while TLS is in use.
  reserveSlots(vm, 14);
  vm->fiber->ret[13] = vm->fiber->ret[2];
  connection->socket_handle = GetSlotHandle(vm, 13);

  if (argc == 3) {
    const char* hostname = NULL;
    if (!ValidateSlotString(vm, 3, &hostname, NULL))
      return;
    SSL_set_tlsext_host_name(connection->ssl, hostname);
    SSL_set1_host(connection->ssl, hostname);
  }

  netSetTimeout(socket->fd, SSL_IO_TIMEOUT);
  connection->server = context->server;
}

saynaa_function(_sslDoHandshake, "SSLConnection.do_handshake() -> Null",
                "Performs the TLS handshake (connect for clients, accept for "
                "servers).") {
  SSLConnection* connection = sslConnectionThis(vm);
  if (connection == NULL || connection->ssl == NULL) {
    NET_ERROR(vm, "SSLConnection is not initialized.");
    return;
  }
  if (!sslHandshake(connection->ssl, connection->server)) {
    sslSetError(vm, connection->server ? "SSL_accept" : "SSL_connect");
    return;
  }
  connection->handshaken = true;
}

saynaa_function(_sslSend, "SSLConnection.send(data:String) -> Number",
                "Sends all bytes over the encrypted connection.") {
  SSLConnection* connection = sslConnectionThis(vm);
  if (connection == NULL || connection->ssl == NULL || connection->closed) {
    NET_ERROR(vm, "SSLConnection is closed or uninitialized.");
    return;
  }

  const char* data = NULL;
  uint32_t length = 0;
  if (!ValidateSlotString(vm, 1, &data, &length))
    return;

  uint32_t written = 0;
  if (!sslSendAll(connection->ssl, data, length, &written))
    sslSetError(vm, "SSL_write");
  setSlotNumber(vm, 0, (double) written);
}

saynaa_function(_sslRecv, "SSLConnection.recv([size:Number]) -> String",
                "Receives up to [size] decrypted bytes.") {
  int argc = GetArgc(vm);
  SSLConnection* connection = sslConnectionThis(vm);
  if (connection == NULL || connection->ssl == NULL || connection->closed) {
    NET_ERROR(vm, "SSLConnection is closed or uninitialized.");
    return;
  }

  int size = 65536;
  if (argc == 1 && !ValidateSlotInteger(vm, 1, &size))
    return;
  if (size <= 0 || size > 16 * 1024 * 1024) {
    NET_ERROR(vm, "Receive size must be between 1 and 16777216.");
    return;
  }

  char* buffer = (char*) malloc((size_t) size);
  if (buffer == NULL) {
    NET_ERROR(vm, "Out of memory while receiving data.");
    return;
  }

  uint32_t received = 0;
  bool clean = false;
  if (sslRecvSome(connection->ssl, buffer, (size_t) size, &received, &clean)) {
    setSlotStringLength(vm, 0, buffer, received);
  } else if (clean) {
    // A clean TLS shutdown is reported as an empty string, not an error.
    setSlotStringLength(vm, 0, "", 0);
  } else {
    sslSetError(vm, "SSL_read");
  }
  free(buffer);
}

saynaa_function(_sslClose, "SSLConnection.close() -> Null",
                "Shuts down and frees the TLS connection.") {
  SSLConnection* connection = sslConnectionThis(vm);
  if (connection == NULL)
    return;
  if (connection->ssl != NULL && !connection->closed) {
    SSL_shutdown(connection->ssl);
    SSL_free(connection->ssl);
    connection->ssl = NULL;
  }
  connection->closed = true;
  if (connection->socket_handle != NULL) {
    releaseHandle(vm, connection->socket_handle);
    connection->socket_handle = NULL;
  }
  connection->socket = NULL;
}

saynaa_function(_sslVerified, "SSLConnection.verified() -> Bool",
                "Returns true when the peer certificate passed verification.") {
  SSLConnection* connection = sslConnectionThis(vm);
  if (connection == NULL || connection->ssl == NULL)
    return;
  setSlotBool(vm, 0, SSL_get_verify_result(connection->ssl) == X509_V_OK);
}

saynaa_function(_sslPeerCertificate,
                "SSLConnection.getpeercert() -> Map|Null",
                "Returns peer certificate details as a map, or null.") {
  SSLConnection* connection = sslConnectionThis(vm);
  if (connection == NULL || connection->ssl == NULL) {
    setSlotNull(vm, 0);
    return;
  }

  X509* certificate = SSL_get_peer_certificate(connection->ssl);
  if (certificate == NULL) {
    setSlotNull(vm, 0);
    return;
  }

  char subject[512] = "", issuer[512] = "";
  X509_NAME_oneline(X509_get_subject_name(certificate), subject,
                    sizeof(subject));
  X509_NAME_oneline(X509_get_issuer_name(certificate), issuer,
                    sizeof(issuer));

  reserveSlots(vm, 8);
  NewMap(vm, 0);
  netMapPutString(vm, 0, "subject", subject, (uint32_t) strlen(subject));
  netMapPutString(vm, 0, "issuer", issuer, (uint32_t) strlen(issuer));
  netMapPutBool(vm, 0, "verified",
                SSL_get_verify_result(connection->ssl) == X509_V_OK);

  const SSL_CIPHER* cipher = SSL_get_current_cipher(connection->ssl);
  if (cipher != NULL) {
    const char* name = SSL_CIPHER_get_name(cipher);
    netMapPutString(vm, 0, "cipher", name, (uint32_t) strlen(name));
  }
  X509_free(certificate);
}

/*****************************************************************************/
/* SSL SERVER                                                                  */
/*****************************************************************************/

saynaa_function(_sslServerInit, "SSLServer._init(context:SSLContext) -> Null",
                "Creates a TLS server using the supplied context.") {
  SSLServer* server = (SSLServer*) GetThis(vm);
  memset(server, 0, sizeof(*server));
  server->listen_fd = NET_INVALID_SOCKET;

  SSLContext* context = (SSLContext*) netGetNativeAt(vm, 1, "SSLContext");
  if (context == NULL || context->ctx == NULL) {
    NET_ERROR(vm, "SSLContext is not initialized.");
    return;
  }
  server->ctx = context->ctx;
  server->ctx_handle = GetSlotHandle(vm, 1);
}

saynaa_function(_sslServerBind,
                "SSLServer.bind(host:String, port:Number) -> Null",
                "Binds the TLS server to a local address.") {
  SSLServer* server = sslServerThis(vm);
  if (server == NULL || server->worker.thread_started) {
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

  server->listen_fd = (int) socket(address.family, SOCK_STREAM, 0);
  if (server->listen_fd == NET_INVALID_SOCKET) {
    NET_ERRNO(vm, socket);
    return;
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
    char service[NI_MAXSERV], name[NI_MAXHOST];
    getnameinfo((const struct sockaddr*) &local.addr, local.length,
                name, sizeof(name), service, sizeof(service),
                NI_NUMERICHOST | NI_NUMERICSERV);
    server->port = atoi(service);
  }
}

saynaa_function(_sslServerListen, "SSLServer.listen([backlog:Number]) -> Null",
                "Starts listening for TLS connections.") {
  int argc = GetArgc(vm);
  SSLServer* server = sslServerThis(vm);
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

saynaa_function(_sslServerRoute,
                "SSLServer.route(method:String, path:String, status:Number, "
                "body:String, [headers:Map]) -> Null",
                "Registers a static response before start().") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 4, 5))
    return;

  SSLServer* server = sslServerThis(vm);
  if (server == NULL || server->worker.thread_started) {
    NET_ERROR(vm, "Routes must be registered before start().");
    return;
  }

  const char* method = NULL, *path = NULL, *body = NULL;
  uint32_t body_length = 0;
  double status = 0;
  if (!ValidateSlotString(vm, 1, &method, NULL) ||
      !ValidateSlotString(vm, 2, &path, NULL) ||
      !ValidateSlotNumber(vm, 3, &status) ||
      !ValidateSlotString(vm, 4, &body, &body_length))
    return;
  if (status < 100 || status > 599) {
    NET_ERROR(vm, "Status must be an integer between 100 and 599.");
    return;
  }

  NetRoute* route = (NetRoute*) calloc(1, sizeof(NetRoute));
  if (route == NULL) {
    NET_ERROR(vm, "Out of memory while registering a route.");
    return;
  }
  sslFillRoute(vm, route, method, path, (int) status, body, body_length,
               argc == 5 ? 5 : -1);
  if (VM_HAS_ERROR(vm)) {
    sslRouteListClear(route);
    return;
  }

  NetRoute** tail = &server->routes;
  while (*tail != NULL)
    tail = &(*tail)->next;
  *tail = route;
}

saynaa_function(_sslServerDefault,
                "SSLServer.default(status:Number, body:String, [headers:Map]) -> Null",
                "Registers the fallback response before start().") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 2, 3))
    return;

  SSLServer* server = sslServerThis(vm);
  if (server == NULL || server->worker.thread_started) {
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
  sslFillRoute(vm, &server->fallback, "", "", (int) status, body,
               body_length, argc == 3 ? 3 : -1);
}

saynaa_function(_sslServerStart, "SSLServer.start() -> Null",
                "Starts the TLS server thread.") {
  SSLServer* server = sslServerThis(vm);
  if (server == NULL)
    return;
  if (server->worker.thread_started || server->listen_fd == NET_INVALID_SOCKET) {
    NET_ERROR(vm, "Server is already running or not bound.");
    return;
  }
  server->worker.accept_fn = sslServerAccept;
  server->worker.context = server;
  server->worker.listen_fd = server->listen_fd;
  if (!netServerThreadStart(&server->worker))
    NET_ERROR(vm, "Could not start the TLS server thread.");
}

saynaa_function(_sslServerStop, "SSLServer.stop() -> Null",
                "Stops the TLS server thread.") {
  SSLServer* server = sslServerThis(vm);
  if (server == NULL)
    return;
  netServerThreadStop(&server->worker);
  if (server->listen_fd != NET_INVALID_SOCKET) {
    NET_CLOSE(server->listen_fd);
    server->listen_fd = NET_INVALID_SOCKET;
  }
}

saynaa_function(_sslServerPort, "SSLServer.port() -> Number",
                "Returns the bound port.") {
  SSLServer* server = sslServerThis(vm);
  if (server == NULL)
    return;
  setSlotNumber(vm, 0, (double) server->port);
}

/*****************************************************************************/
/* NEW / DELETE                                                                */
/*****************************************************************************/

static void* _sslContextNew(VM* vm) {
  SSLContext* context = (SSLContext*) Realloc(vm, NULL, sizeof(SSLContext));
  if (context == NULL)
    return NULL;
  memset(context, 0, sizeof(*context));
  return context;
}

static void _sslContextDelete(VM* vm, void* ptr) {
  SSLContext* context = (SSLContext*) ptr;
  if (context == NULL)
    return;
  if (context->ctx != NULL)
    SSL_CTX_free(context->ctx);
  Realloc(vm, context, 0);
}

static void* _sslConnectionNew(VM* vm) {
  SSLConnection* connection =
      (SSLConnection*) Realloc(vm, NULL, sizeof(SSLConnection));
  if (connection == NULL)
    return NULL;
  memset(connection, 0, sizeof(*connection));
  return connection;
}

static void _sslConnectionDelete(VM* vm, void* ptr) {
  SSLConnection* connection = (SSLConnection*) ptr;
  if (connection == NULL)
    return;
  if (connection->ssl != NULL) {
    SSL_shutdown(connection->ssl);
    SSL_free(connection->ssl);
    connection->ssl = NULL;
  }
  if (connection->socket_handle != NULL)
    releaseHandle(vm, connection->socket_handle);
  Realloc(vm, connection, 0);
}

static void* _sslServerNew(VM* vm) {
  SSLServer* server = (SSLServer*) Realloc(vm, NULL, sizeof(SSLServer));
  if (server == NULL)
    return NULL;
  memset(server, 0, sizeof(*server));
  server->listen_fd = NET_INVALID_SOCKET;
  return server;
}

static void _sslServerDelete(VM* vm, void* ptr) {
  SSLServer* server = (SSLServer*) ptr;
  if (server == NULL)
    return;
  netServerThreadStop(&server->worker);
  if (server->listen_fd != NET_INVALID_SOCKET) {
    NET_CLOSE(server->listen_fd);
    server->listen_fd = NET_INVALID_SOCKET;
  }
  if (server->ctx_handle != NULL) {
    releaseHandle(vm, server->ctx_handle);
    server->ctx_handle = NULL;
  }
  sslRouteListClear(server->routes);
  free(server->fallback.method);
  free(server->fallback.path);
  free(server->fallback.body);
  free(server->fallback.headers);
  Realloc(vm, server, 0);
}

/*****************************************************************************/
/* MODULE REGISTER                                                            */
/*****************************************************************************/

void registerModuleSsl(VM* vm) {
  Handle* module = NewModule(vm, "ssl");

  REGISTER_FN(module, "create_default_context", _sslCreateDefaultContext, 0);
  REGISTER_FN(module, "wrap_socket", _sslWrapSocket, -1);

  Handle* context = NewClass(vm, "SSLContext", NULL, module, _sslContextNew,
                             _sslContextDelete,
                             "Configuration for TLS connections and servers.");
  ADD_METHOD(context, "_init", _sslContextInit, -1);
  ADD_METHOD(context, "set_verify", _sslSetVerify, -1);
  ADD_METHOD(context, "load_verify_locations", _sslLoadVerifyLocations, -1);
  ADD_METHOD(context, "set_default_verify_paths", _sslDefaultVerifyPaths, 0);
  ADD_METHOD(context, "load_cert_chain", _sslLoadCertChain, 2);
  ADD_METHOD(context, "_getter", _sslContextGetter, 1);

  Handle* connection =
      NewClass(vm, "SSLConnection", NULL, module, _sslConnectionNew,
               _sslConnectionDelete,
               "An encrypted connection created by ssl.wrap_socket().");
  ADD_METHOD(connection, "do_handshake", _sslDoHandshake, 0);
  ADD_METHOD(connection, "send", _sslSend, 1);
  ADD_METHOD(connection, "recv", _sslRecv, -1);
  ADD_METHOD(connection, "close", _sslClose, 0);
  ADD_METHOD(connection, "verified", _sslVerified, 0);
  ADD_METHOD(connection, "getpeercert", _sslPeerCertificate, 0);

  Handle* server = NewClass(vm, "SSLServer", NULL, module, _sslServerNew,
                            _sslServerDelete,
                            "A threaded TLS server with static routes.");
  ADD_METHOD(server, "_init", _sslServerInit, 1);
  ADD_METHOD(server, "bind", _sslServerBind, 2);
  ADD_METHOD(server, "listen", _sslServerListen, -1);
  ADD_METHOD(server, "route", _sslServerRoute, -1);
  ADD_METHOD(server, "default", _sslServerDefault, -1);
  ADD_METHOD(server, "start", _sslServerStart, 0);
  ADD_METHOD(server, "stop", _sslServerStop, 0);
  ADD_METHOD(server, "port", _sslServerPort, 0);

  reserveSlots(vm, 2);
  setSlotHandle(vm, 0, module);
  setSlotBool(vm, 1, true);
  setAttribute(vm, 0, "available", 1);

  registerModule(vm, module);
  releaseHandle(vm, context);
  releaseHandle(vm, connection);
  releaseHandle(vm, server);
  releaseHandle(vm, module);
}

#else // !NO_OPENSSL

// Portable fallback for builds made without OpenSSL development files. The
// module still imports cleanly, but every call reports the missing dependency
// instead of failing to compile or crashing at runtime.
saynaa_function(_sslUnavailable, "ssl.* -> Var",
                "The ssl module requires OpenSSL development files at build time.") {
  SetRuntimeError(vm,
                  "The ssl module requires OpenSSL. Rebuild Saynaa with "
                  "OpenSSL headers and libraries available.");
}

void registerModuleSsl(VM* vm) {
  Handle* module = NewModule(vm, "ssl");

  REGISTER_FN(module, "create_default_context", _sslUnavailable, 0);
  REGISTER_FN(module, "wrap_socket", _sslUnavailable, -1);

  reserveSlots(vm, 2);
  setSlotHandle(vm, 0, module);
  setSlotBool(vm, 1, false);
  setAttribute(vm, 0, "available", 1);

  registerModule(vm, module);
  releaseHandle(vm, module);
}

#endif // NO_OPENSSL
