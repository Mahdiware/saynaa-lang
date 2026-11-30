/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#pragma once

// The native state behind socket.Socket instances. It is shared with the
// ssl and asyncio modules so they can wrap an already connected socket
// without going through a script-level API.

typedef struct {
  int fd;
  int domain;
  int type;
  int protocol;
  bool closed;
  bool blocking;
  double timeout; // seconds; zero means no timeout
} NetSocket;

void netSocketClose(NetSocket* socket);
