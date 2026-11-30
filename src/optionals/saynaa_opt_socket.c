/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "net/saynaa_net.h"
#include "net/saynaa_net_socket.h"

#include <limits.h>

#if defined(__linux__) || defined(__APPLE__) || defined(__ANDROID__)
#include <sys/un.h>
#if !defined(MSG_NOSIGNAL)
#define MSG_NOSIGNAL 0
#endif
#define NET_SEND_FLAGS MSG_NOSIGNAL
#else
#define NET_SEND_FLAGS 0
#endif

/*****************************************************************************/
/* INTERNAL HELPERS                                                           */
/*****************************************************************************/

void netSocketClose(NetSocket* sock) {
  if (sock == NULL || sock->closed || sock->fd == NET_INVALID_SOCKET)
    return;
  shutdown(sock->fd, NET_SHUT_RDWR);
  NET_CLOSE(sock->fd);
  sock->fd = NET_INVALID_SOCKET;
  sock->closed = true;
}

static NetSocket* socketThis(VM* vm) {
  return (NetSocket*) netGetNativeThis(vm, "Socket");
}

static bool socketRequireOpen(VM* vm, NetSocket* sock) {
  if (sock == NULL)
    return false;
  if (sock->closed) {
    NET_ERROR(vm, "Socket is closed.");
    return false;
  }
  return true;
}

static bool socketPortArg(VM* vm, int slot, char* buffer, size_t size) {
  VarType type = GetSlotType(vm, slot);
  if (type == vNUMBER) {
    double value;
    if (!ValidateSlotNumber(vm, slot, &value))
      return false;
    if (value < 0 || value > 65535 || value != (double) (int) value) {
      NET_ERROR(vm, "Port must be an integer between 0 and 65535.");
      return false;
    }
    snprintf(buffer, size, "%d", (int) value);
    return true;
  }

  if (type == vSTRING) {
    uint32_t length = 0;
    const char* text = NULL;
    if (!ValidateSlotString(vm, slot, &text, &length))
      return false;
    if (length == 0 || length >= size) {
      NET_ERROR(vm, "Invalid port string.");
      return false;
    }
    memcpy(buffer, text, length);
    buffer[length] = '\0';
    return true;
  }

  NET_ERROR(vm, "Port must be a Number or String.");
  return false;
}

static bool socketHostArg(VM* vm, int slot, const char** host) {
  if (GetSlotType(vm, slot) == vNULL) {
    *host = NULL;
    return true;
  }
  return ValidateSlotString(vm, slot, host, NULL);
}

static bool socketWait(VM* vm, NetSocket* sock, bool write) {
  if (sock->blocking || sock->timeout <= 0)
    return true;
  if (write ? netWaitWritable(sock->fd, sock->timeout)
            : netWaitReadable(sock->fd, sock->timeout))
    return true;
  NET_ERROR(vm, "Socket operation timed out after %.3f seconds.", sock->timeout);
  return false;
}

/*****************************************************************************/
/* NATIVE FUNCTIONS                                                           */
/*****************************************************************************/

saynaa_function(_socketInit,
                "Socket._init([family:Number, type:Number, protocol:Number]) -> Null",
                "Creates an OS socket. Defaults to IPv4 TCP.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 3))
    return;

  NetSocket* sock = (NetSocket*) GetThis(vm);
  if (sock == NULL || sock->fd != NET_INVALID_SOCKET || sock->closed) {
    NET_ERROR(vm, "Socket is already initialized.");
    return;
  }

  int domain = AF_INET;
  int type = SOCK_STREAM;
  int protocol = 0;
  if (argc >= 1 && !ValidateSlotInteger(vm, 1, &domain))
    return;
  if (argc >= 2 && !ValidateSlotInteger(vm, 2, &type))
    return;
  if (argc >= 3 && !ValidateSlotInteger(vm, 3, &protocol))
    return;

  int fd = (int) socket(domain, type, protocol);
  if (fd == NET_INVALID_SOCKET) {
    NET_ERRNO(vm, socket);
    return;
  }

  sock->fd = fd;
  sock->domain = domain;
  sock->type = type;
  sock->protocol = protocol;
  sock->closed = false;
  sock->blocking = true;
  sock->timeout = 0;
}

saynaa_function(_socketBind, "Socket.bind(host:String|Null, port:Number|String) -> Null",
                "Binds the socket to a local address. Use null or '0.0.0.0' "
                "to listen on every interface.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  const char* host;
  char port[16];
  if (!socketHostArg(vm, 1, &host) || !socketPortArg(vm, 2, port, sizeof(port)))
    return;

  NetAddr address;
  if (!netResolveAddr(vm, host, port, sock->domain, true, &address))
    return;

  int reuse = 1;
  setsockopt(sock->fd, SOL_SOCKET, SO_REUSEADDR, (const char*) &reuse,
             sizeof(reuse));

  if (bind(sock->fd, (const struct sockaddr*) &address.addr, address.length) != 0) {
    NET_ERRNO(vm, bind);
    return;
  }
}

saynaa_function(_socketListen, "Socket.listen([backlog:Number]) -> Null",
                "Marks a TCP socket as a passive listener.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 1))
    return;

  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  int backlog = 16;
  if (argc == 1 && !ValidateSlotInteger(vm, 1, &backlog))
    return;
  if (backlog < 0) {
    NET_ERROR(vm, "Backlog cannot be negative.");
    return;
  }

  if (listen(sock->fd, backlog) != 0) {
    NET_ERRNO(vm, listen);
    return;
  }
}

saynaa_function(_socketConnect, "Socket.connect(host:String, port:Number|String) -> Null",
                "Connects a TCP or UDP socket to a remote address.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  const char* host = NULL;
  char port[16];
  if (!ValidateSlotString(vm, 1, &host, NULL) ||
      !socketPortArg(vm, 2, port, sizeof(port)))
    return;

  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = sock->domain;
  hints.ai_socktype = sock->type;
  hints.ai_protocol = sock->protocol;

  struct addrinfo* result = NULL;
  int status = getaddrinfo(host, port, &hints, &result);
  if (status != 0) {
    NET_ERROR(vm, "Could not resolve '%s:%s': %s", host, port,
              gai_strerror(status));
    return;
  }

  bool connected = false;
  int last_error = 0;
  for (struct addrinfo* entry = result; entry != NULL; entry = entry->ai_next) {
    if (connect(sock->fd, entry->ai_addr, entry->ai_addrlen) == 0) {
      connected = true;
      break;
    }
    last_error = errno;
  }
  freeaddrinfo(result);

  if (!connected) {
    NET_ERROR(vm, "Could not connect to '%s:%s': %s", host, port,
              strerror(last_error));
    return;
  }
}

saynaa_function(_socketAccept, "Socket.accept() -> Socket",
                "Accepts an incoming connection and returns a new Socket.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  if (!socketWait(vm, sock, false))
    return;

  NetAddr address;
  socklen_t length = sizeof(address.addr);
  int client = (int) accept(sock->fd, (struct sockaddr*) &address.addr, &length);
  if (client == NET_INVALID_SOCKET) {
    NET_ERRNO(vm, accept);
    return;
  }

  if (!netNewModuleInstance(vm, "socket", "Socket", 0)) {
    NET_CLOSE(client);
    return;
  }

  NetSocket* accepted = (NetSocket*) GetSlotNativeInstance(vm, 0);
  accepted->fd = client;
  accepted->domain = address.family;
  accepted->type = SOCK_STREAM;
  accepted->protocol = 0;
  accepted->blocking = true;
  accepted->timeout = 0;
  accepted->closed = false;
}

static bool socketSendRaw(VM* vm, NetSocket* sock, const char* data,
                          uint32_t length, double* written) {
  size_t sent = 0;
  while (sent < length) {
    if (!socketWait(vm, sock, true))
      break;
    int count = (int) send(sock->fd, data + sent, (size_t) (length - sent),
                           NET_SEND_FLAGS);
    if (count > 0) {
      sent += (size_t) count;
      continue;
    }
    if (count < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK))
      continue;
    NET_ERRNO(vm, send);
    break;
  }
  *written = (double) sent;
  return !VM_HAS_ERROR(vm);
}

saynaa_function(_socketSend, "Socket.send(data:String) -> Number",
                "Sends all bytes of [data] and returns the number sent.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  const char* data = NULL;
  uint32_t length = 0;
  if (!ValidateSlotString(vm, 1, &data, &length))
    return;

  double written = 0;
  socketSendRaw(vm, sock, data, length, &written);
  setSlotNumber(vm, 0, written);
}

static bool socketRecvRaw(VM* vm, NetSocket* sock, char* buffer, size_t size,
                          uint32_t* received) {
  if (!socketWait(vm, sock, false))
    return false;

  int count = (int) recv(sock->fd, buffer, size, 0);
  if (count < 0) {
    NET_ERRNO(vm, recv);
    return false;
  }

  *received = (uint32_t) count;
  return true;
}

saynaa_function(_socketRecv, "Socket.recv([size:Number]) -> String",
                "Receives up to [size] bytes (default 65536). The result is "
                "binary safe and may contain NUL bytes.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 1))
    return;

  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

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
  bool ok = socketRecvRaw(vm, sock, buffer, (size_t) size, &received);
  if (ok)
    setSlotStringLength(vm, 0, buffer, received);
  free(buffer);
}

saynaa_function(_socketSendTo,
                "Socket.sendto(data:String, host:String, port:Number|String) -> Number",
                "Sends a datagram to an explicit address.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  const char* data = NULL;
  const char* host = NULL;
  uint32_t length = 0;
  char port[16];
  if (!ValidateSlotString(vm, 1, &data, &length) ||
      !ValidateSlotString(vm, 2, &host, NULL) ||
      !socketPortArg(vm, 3, port, sizeof(port)))
    return;

  NetAddr address;
  if (!netResolveAddr(vm, host, port, sock->domain, false, &address))
    return;

  int sent = (int) sendto(sock->fd, data, length, 0,
                          (const struct sockaddr*) &address.addr, address.length);
  if (sent < 0) {
    NET_ERRNO(vm, sendto);
    return;
  }
  setSlotNumber(vm, 0, (double) sent);
}

saynaa_function(_socketRecvFrom, "Socket.recvfrom([size:Number]) -> Map",
                "Receives a datagram and returns {data, host, port}.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 1))
    return;

  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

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

  NetAddr address;
  socklen_t address_length = sizeof(address.addr);
  int count = (int) recvfrom(sock->fd, buffer, (size_t) size, 0,
                             (struct sockaddr*) &address.addr, &address_length);
  if (count < 0) {
    free(buffer);
    NET_ERRNO(vm, recvfrom);
    return;
  }
  address.length = address_length;
  address.family = ((struct sockaddr*) &address.addr)->sa_family;

  reserveSlots(vm, 8);
  NewMap(vm, 0);
  char host[NI_MAXHOST];
  char service[NI_MAXSERV];
  host[0] = '\0';
  service[0] = '\0';
  getnameinfo((const struct sockaddr*) &address.addr, address.length,
              host, sizeof(host), service, sizeof(service),
              NI_NUMERICHOST | NI_NUMERICSERV);
  netMapPutString(vm, 0, "data", buffer, (uint32_t) count);
  netMapPutString(vm, 0, "host", host, (uint32_t) strlen(host));
  netMapPutNumber(vm, 0, "port", (double) atoi(service));
  free(buffer);
}

saynaa_function(_socketClose, "Socket.close() -> Null", "Closes the socket.") {
  NetSocket* sock = socketThis(vm);
  if (sock == NULL)
    return;
  netSocketClose(sock);
}

saynaa_function(_socketShutdown, "Socket.shutdown([how:Number]) -> Null",
                "Disables reads (0), writes (1) or both (2).") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 1))
    return;

  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  int how = NET_SHUT_RDWR;
  if (argc == 1 && !ValidateSlotInteger(vm, 1, &how))
    return;
#ifdef _WIN32
  if (how < 0 || how > 2) {
#else
  if (how < SHUT_RD || how > SHUT_RDWR) {
#endif
    NET_ERROR(vm, "Invalid shutdown mode.");
    return;
  }

  if (shutdown(sock->fd, how) != 0)
    NET_ERRNO(vm, shutdown);
}

saynaa_function(_socketSetTimeout,
                "Socket.settimeout(seconds:Number) -> Null",
                "Sets read/write timeouts in seconds. Zero removes the timeout.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  double seconds;
  if (!ValidateSlotNumber(vm, 1, &seconds) || seconds < 0) {
    NET_ERROR(vm, "Timeout must be a non-negative number of seconds.");
    return;
  }

  if (!netSetTimeout(sock->fd, seconds)) {
    NET_ERRNO(vm, setsockopt);
    return;
  }
  sock->timeout = seconds;
}

saynaa_function(_socketSetBlocking, "Socket.setblocking(value:Bool) -> Null",
                "Enables or disables blocking mode.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  bool blocking;
  if (!ValidateSlotBool(vm, 1, &blocking))
    return;

  if (!netSetBlocking(sock->fd, blocking)) {
    NET_ERRNO(vm, fcntl);
    return;
  }
  sock->blocking = blocking;
  if (blocking && sock->timeout > 0)
    netSetTimeout(sock->fd, sock->timeout);
}

saynaa_function(_socketSetSockOpt,
                "Socket.setsockopt(level:Number, option:Number, value:Number) -> Null",
                "Sets an integer socket option.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  int level, option, value;
  if (!ValidateSlotInteger(vm, 1, &level) ||
      !ValidateSlotInteger(vm, 2, &option) ||
      !ValidateSlotInteger(vm, 3, &value))
    return;

  if (setsockopt(sock->fd, level, option, (const char*) &value,
                 sizeof(value)) != 0)
    NET_ERRNO(vm, setsockopt);
}

saynaa_function(_socketGetSockOpt,
                "Socket.getsockopt(level:Number, option:Number) -> Number",
                "Returns the value of an integer socket option.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;

  int level, option, value = 0;
  socklen_t length = sizeof(value);
  if (!ValidateSlotInteger(vm, 1, &level) ||
      !ValidateSlotInteger(vm, 2, &option))
    return;

  if (getsockopt(sock->fd, level, option, (char*) &value, &length) != 0) {
    NET_ERRNO(vm, getsockopt);
    return;
  }
  setSlotNumber(vm, 0, (double) value);
}

static void socketFillAddressMap(VM* vm, int slot, const NetAddr* address) {
  reserveSlots(vm, 8);
  NewMap(vm, slot);
  char host[NI_MAXHOST];
  char service[NI_MAXSERV];
  host[0] = '\0';
  service[0] = '\0';
  getnameinfo((const struct sockaddr*) &address->addr, address->length,
              host, sizeof(host), service, sizeof(service),
              NI_NUMERICHOST | NI_NUMERICSERV);
  netMapPutString(vm, slot, "host", host, (uint32_t) strlen(host));
  netMapPutNumber(vm, slot, "port", (double) atoi(service));
  netMapPutNumber(vm, slot, "family", (double) address->family);
}

saynaa_function(_socketGetSockName, "Socket.getsockname() -> Map",
                "Returns {host, port, family} for the local endpoint.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;
  NetAddr address;
  if (netSocketAddress(vm, sock->fd, &address, false))
    socketFillAddressMap(vm, 0, &address);
}

saynaa_function(_socketGetPeerName, "Socket.getpeername() -> Map",
                "Returns {host, port, family} for the remote endpoint.") {
  NetSocket* sock = socketThis(vm);
  if (!socketRequireOpen(vm, sock))
    return;
  NetAddr address;
  if (netSocketAddress(vm, sock->fd, &address, true))
    socketFillAddressMap(vm, 0, &address);
}

saynaa_function(_socketFileno, "Socket.fileno() -> Number",
                "Returns the native socket descriptor, or -1 when closed.") {
  NetSocket* sock = socketThis(vm);
  if (sock == NULL) {
    setSlotNumber(vm, 0, -1);
    return;
  }
  setSlotNumber(vm, 0, (double) sock->fd);
}

saynaa_function(_socketGetter, "Socket._getter(name:String) -> Var",
                "Exposes closed, family, type, blocking, timeout and fileno.") {
  const char* name = NULL;
  if (!ValidateSlotString(vm, 1, &name, NULL))
    return;

  NetSocket* sock = socketThis(vm);
  if (sock == NULL)
    return;

  if (strcmp(name, "closed") == 0)
    setSlotBool(vm, 0, sock->closed);
  else if (strcmp(name, "family") == 0)
    setSlotNumber(vm, 0, (double) sock->domain);
  else if (strcmp(name, "type") == 0)
    setSlotNumber(vm, 0, (double) sock->type);
  else if (strcmp(name, "blocking") == 0)
    setSlotBool(vm, 0, sock->blocking);
  else if (strcmp(name, "timeout") == 0)
    setSlotNumber(vm, 0, sock->timeout);
  else if (strcmp(name, "fileno") == 0)
    setSlotNumber(vm, 0, (double) sock->fd);
  else
    setSlotNull(vm, 0);
}

saynaa_function(_socketNew,
                "socket.socket([family:Number, type:Number, protocol:Number]) -> Socket",
                "Creates a new Socket instance.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 3))
    return;

  if (!netNewModuleInstance(vm, "socket", "Socket", 0))
    return;

  // The instance was created with the default (uninitialized) state. Create
  // the descriptor directly from the supplied arguments.
  NetSocket* sock = (NetSocket*) GetSlotNativeInstance(vm, 0);
  int domain = AF_INET, type = SOCK_STREAM, protocol = 0;
  if (argc >= 1 && !ValidateSlotInteger(vm, 1, &domain))
    return;
  if (argc >= 2 && !ValidateSlotInteger(vm, 2, &type))
    return;
  if (argc >= 3 && !ValidateSlotInteger(vm, 3, &protocol))
    return;

  int fd = (int) socket(domain, type, protocol);
  if (fd == NET_INVALID_SOCKET) {
    NET_ERRNO(vm, socket);
    return;
  }
  sock->fd = fd;
  sock->domain = domain;
  sock->type = type;
  sock->protocol = protocol;
  sock->closed = false;
  sock->blocking = true;
  sock->timeout = 0;
}

saynaa_function(_socketPair,
                "socket.socketpair([type:Number]) -> List",
                "Returns two connected sockets. Uses AF_UNIX on POSIX and an "
                "emulated loopback TCP pair on Windows.") {
  int argc = GetArgc(vm);
  if (!CheckArgcRange(vm, argc, 0, 1))
    return;

  int type = SOCK_STREAM;
  if (argc == 1 && !ValidateSlotInteger(vm, 1, &type))
    return;

  int fds[2];
  int domain = AF_UNIX;
#ifdef _WIN32
  // Winsock has no socketpair(). Emulate it with a real loopback TCP
  // connection so that callers get two connected, bidirectional sockets.
  int listener = (int) socket(AF_INET, type, 0);
  if (listener == NET_INVALID_SOCKET) {
    NET_ERRNO(vm, socket);
    return;
  }

  struct sockaddr_in local;
  memset(&local, 0, sizeof(local));
  local.sin_family = AF_INET;
  local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  local.sin_port = 0;
  if (bind(listener, (const struct sockaddr*) &local, sizeof(local)) != 0 ||
      listen(listener, 1) != 0) {
    NET_ERRNO(vm, bind);
    NET_CLOSE(listener);
    return;
  }

  socklen_t local_length = sizeof(local);
  if (getsockname(listener, (struct sockaddr*) &local, &local_length) != 0) {
    NET_ERRNO(vm, getsockname);
    NET_CLOSE(listener);
    return;
  }

  fds[0] = (int) socket(AF_INET, type, 0);
  if (fds[0] == NET_INVALID_SOCKET) {
    NET_ERRNO(vm, socket);
    NET_CLOSE(listener);
    return;
  }
  if (connect(fds[0], (const struct sockaddr*) &local, local_length) != 0) {
    NET_ERRNO(vm, connect);
    NET_CLOSE(fds[0]);
    NET_CLOSE(listener);
    return;
  }
  fds[1] = (int) accept(listener, NULL, NULL);
  NET_CLOSE(listener);
  if (fds[1] == NET_INVALID_SOCKET) {
    NET_ERRNO(vm, accept);
    NET_CLOSE(fds[0]);
    return;
  }
  domain = AF_INET;
#else
  if (socketpair(AF_UNIX, type, 0, fds) != 0) {
    NET_ERRNO(vm, socketpair);
    return;
  }
#endif

  reserveSlots(vm, 4);
  NewList(vm, 0);

  for (int i = 0; i < 2; i++) {
    if (!netNewModuleInstance(vm, "socket", "Socket", 2))
      return;
    NetSocket* sock = (NetSocket*) GetSlotNativeInstance(vm, 2);
    sock->fd = fds[i];
    sock->domain = domain;
    sock->type = type;
    sock->protocol = 0;
    sock->closed = false;
    sock->blocking = true;
    sock->timeout = 0;
    ListInsert(vm, 0, -1, 2);
  }
}

/*****************************************************************************/
/* NEW / DELETE                                                                */
/*****************************************************************************/

static void* _socketNewInstance(VM* vm) {
  NetSocket* sock = (NetSocket*) Realloc(vm, NULL, sizeof(NetSocket));
  if (sock == NULL)
    return NULL;
  memset(sock, 0, sizeof(*sock));
  sock->fd = NET_INVALID_SOCKET;
  sock->domain = AF_INET;
  sock->type = SOCK_STREAM;
  sock->blocking = true;
  return sock;
}

static void _socketDeleteInstance(VM* vm, void* ptr) {
  NetSocket* sock = (NetSocket*) ptr;
  if (sock == NULL)
    return;
  netSocketClose(sock);
  Realloc(vm, sock, 0);
}

/*****************************************************************************/
/* MODULE REGISTER                                                            */
/*****************************************************************************/

static void socketAddConstant(VM* vm, Handle* module, const char* name,
                              double value) {
  reserveSlots(vm, 2);
  setSlotHandle(vm, 0, module);
  setSlotNumber(vm, 1, value);
  setAttribute(vm, 0, name, 1);
}

void registerModuleSocket(VM* vm) {
  Handle* module = NewModule(vm, "socket");

  Handle* cls = NewClass(vm, "Socket", NULL, module, _socketNewInstance,
                         _socketDeleteInstance,
                         "A TCP or UDP socket. Instances are created with "
                         "socket() or Socket().");

  ADD_METHOD(cls, "_init", _socketInit, -1);
  ADD_METHOD(cls, "bind", _socketBind, 2);
  ADD_METHOD(cls, "listen", _socketListen, -1);
  ADD_METHOD(cls, "connect", _socketConnect, 2);
  ADD_METHOD(cls, "accept", _socketAccept, 0);
  ADD_METHOD(cls, "send", _socketSend, 1);
  ADD_METHOD(cls, "recv", _socketRecv, -1);
  ADD_METHOD(cls, "sendto", _socketSendTo, 3);
  ADD_METHOD(cls, "recvfrom", _socketRecvFrom, -1);
  ADD_METHOD(cls, "close", _socketClose, 0);
  ADD_METHOD(cls, "shutdown", _socketShutdown, -1);
  ADD_METHOD(cls, "settimeout", _socketSetTimeout, 1);
  ADD_METHOD(cls, "setblocking", _socketSetBlocking, 1);
  ADD_METHOD(cls, "setsockopt", _socketSetSockOpt, 3);
  ADD_METHOD(cls, "getsockopt", _socketGetSockOpt, 2);
  ADD_METHOD(cls, "getsockname", _socketGetSockName, 0);
  ADD_METHOD(cls, "getpeername", _socketGetPeerName, 0);
  ADD_METHOD(cls, "fileno", _socketFileno, 0);
  ADD_METHOD(cls, "_getter", _socketGetter, 1);

  REGISTER_FN(module, "socket", _socketNew, -1);
  REGISTER_FN(module, "socketpair", _socketPair, -1);

  socketAddConstant(vm, module, "AF_UNSPEC", AF_UNSPEC);
  socketAddConstant(vm, module, "AF_INET", AF_INET);
  socketAddConstant(vm, module, "AF_INET6", AF_INET6);
#if defined(AF_UNIX)
  socketAddConstant(vm, module, "AF_UNIX", AF_UNIX);
#endif
  socketAddConstant(vm, module, "SOCK_STREAM", SOCK_STREAM);
  socketAddConstant(vm, module, "SOCK_DGRAM", SOCK_DGRAM);
  socketAddConstant(vm, module, "IPPROTO_TCP", IPPROTO_TCP);
  socketAddConstant(vm, module, "IPPROTO_UDP", IPPROTO_UDP);
  socketAddConstant(vm, module, "SOL_SOCKET", SOL_SOCKET);
  socketAddConstant(vm, module, "SO_REUSEADDR", SO_REUSEADDR);
  socketAddConstant(vm, module, "SO_BROADCAST", SO_BROADCAST);
  socketAddConstant(vm, module, "SO_KEEPALIVE", SO_KEEPALIVE);
  socketAddConstant(vm, module, "SO_RCVBUF", SO_RCVBUF);
  socketAddConstant(vm, module, "SO_SNDBUF", SO_SNDBUF);
#ifdef SO_TYPE
  socketAddConstant(vm, module, "SO_TYPE", SO_TYPE);
#endif
  socketAddConstant(vm, module, "IPPROTO_IPV6", IPPROTO_IPV6);
  socketAddConstant(vm, module, "IPV6_V6ONLY", IPV6_V6ONLY);
#ifdef IP_MULTICAST_TTL
  socketAddConstant(vm, module, "IP_MULTICAST_TTL", IP_MULTICAST_TTL);
#endif
#ifdef SHUT_RD
  socketAddConstant(vm, module, "SHUT_RD", SHUT_RD);
  socketAddConstant(vm, module, "SHUT_WR", SHUT_WR);
  socketAddConstant(vm, module, "SHUT_RDWR", SHUT_RDWR);
#endif

  registerModule(vm, module);
  releaseHandle(vm, cls);
  releaseHandle(vm, module);
}
