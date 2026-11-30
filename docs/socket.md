# socket

Low-level TCP and UDP networking built directly on the operating system's
socket API. Both IPv4 and IPv6 are supported.

## Constants

`AF_INET`, `AF_INET6`, `AF_UNSPEC`, `AF_UNIX`, `SOCK_STREAM`, `SOCK_DGRAM`,
`IPPROTO_TCP`, `IPPROTO_UDP`, `SOL_SOCKET`, `SO_REUSEADDR`, `SO_BROADCAST`,
`SO_KEEPALIVE`, `SO_RCVBUF`, `SO_SNDBUF`, `SO_TYPE`, `IPPROTO_IPV6`,
`IPV6_V6ONLY`, `SHUT_RD`, `SHUT_WR`, `SHUT_RDWR`.

## Functions

### `socket.socket([family, type, protocol]) -> Socket`
Creates a socket. Defaults to `AF_INET`, `SOCK_STREAM`, protocol `0`.
`Socket(...)` constructs the same object directly.

### `socket.socketpair([type]) -> List`
Returns two connected sockets. Uses `AF_UNIX` on POSIX systems and a real
loopback TCP pair on Windows (Winsock has no `socketpair()` function); useful
for local testing and for `asyncio` reader/writer tests.

## `Socket` methods

| Method | Description |
| --- | --- |
| `bind(host, port)` | Binds to a local address. `host` may be `null` or `"0.0.0.0"` for all interfaces. |
| `listen([backlog])` | Marks a TCP socket as a listener (default backlog 16). |
| `accept() -> Socket` | Accepts a connection and returns a new `Socket`. |
| `connect(host, port)` | Connects to a remote address. Tries every address returned by `getaddrinfo`. |
| `send(data) -> Number` | Sends all bytes of `data` (binary safe) and returns the count sent. |
| `recv([size]) -> String` | Receives up to `size` bytes (default 65536). |
| `sendto(data, host, port) -> Number` | Sends a datagram to an explicit address. |
| `recvfrom([size]) -> Map` | Returns `{data, host, port}`. |
| `close()` | Closes the descriptor. Idempotent. |
| `shutdown([how])` | Disables reads (`SHUT_RD`), writes (`SHUT_WR`) or both. |
| `settimeout(seconds)` | Sets SO_RCVTIMEO/SO_SNDTIMEO; `0` removes the timeout. |
| `setblocking(bool)` | Toggles non-blocking mode. |
| `setsockopt(level, option, value)` | Sets an integer socket option. |
| `getsockopt(level, option) -> Number` | Reads an integer socket option. |
| `getsockname() -> Map` | Returns `{host, port, family}` for the local endpoint. |
| `getpeername() -> Map` | Returns `{host, port, family}` for the remote endpoint. |
| `fileno() -> Number` | Native descriptor, or `-1` when closed. |

Read-only properties exposed through the getter: `closed`, `family`, `type`,
`blocking`, `timeout`, `fileno`.

## Error behaviour

Every failure sets a normal Saynaa runtime error containing the failing system
call and `strerror()` text (for example `connect failed: Connection refused`).
Use `pcall()` to catch them. Invalid argument types are rejected before any
system call is made. Descriptors are always closed by the instance finalizer,
even when a script exits early.

## Dependencies

POSIX `sys/socket.h`, `netdb.h`, `fcntl.h`; Winsock2 on Windows. No third-party
library is required.

## Example

```ruby
import socket

server = socket.socket()
server.bind("127.0.0.1", 0)
server.listen(4)
port = server.getsockname()["port"]

client = socket.socket()
client.connect("127.0.0.1", port)
conn = server.accept()

client.send("hello")
print(conn.recv(64)) # hello

conn.close()
client.close()
server.close()
```
