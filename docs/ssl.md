# ssl

TLS/SSL support built on OpenSSL. It provides client and server contexts,
certificate verification, CA configuration and encrypted sockets.

## Dependencies

OpenSSL 1.1.1 or newer (`libssl`, `libcrypto`). The Makefile links `-lssl
-lcrypto`; Windows builds detect OpenSSL headers under `deps/openssl` and link
`libssl.lib`/`libcrypto.lib` when present. If the development files are absent,
the build defines `NO_OPENSSL`: the module still imports, `ssl.available` is
`false`, and every SSL call raises a clear runtime error explaining how to
enable support. TLS versions below 1.2 are disabled in full builds.

The Windows CI job installs the vcpkg `openssl:x64-windows` package and copies
its headers, import libraries and DLLs into `deps/openssl` / the executable
directory, so full TLS support is built and tested there.

## Module constant

`ssl.available` is `true` when this binary was built with OpenSSL and `false`
in compatibility builds.

## Module functions

| Function | Description |
| --- | --- |
| `ssl.create_default_context() -> SSLContext` | Client context with peer verification and the operating system CA store enabled. |
| `ssl.wrap_socket(context, socket, [hostname]) -> SSLConnection` | Wraps an already connected `socket.Socket`. When `hostname` is supplied, SNI is sent and the peer certificate is checked against that name. |

## `ssl.SSLContext`

| Method | Description |
| --- | --- |
| `SSLContext([mode])` | Creates a context. `mode` is `"client"` (default) or `"server"`. |
| `set_verify(verify, [depth])` | Enables/disables peer verification and sets the chain depth (default 9). |
| `load_verify_locations(cafile, [capath])` | Loads trusted CA certificates from a PEM file and/or directory. |
| `set_default_verify_paths()` | Loads the platform default CA store. |
| `load_cert_chain(certfile, keyfile)` | Loads a certificate chain and private key (needed by servers) and validates the pair. |

Properties: `verify` (Bool), `server` (Bool).

## `ssl.SSLConnection`

| Method | Description |
| --- | --- |
| `do_handshake()` | Runs `SSL_connect` for clients or `SSL_accept` for servers. Retry on WANT_READ/WANT_WRITE is handled internally. |
| `send(data) -> Number` | Encrypts and sends all bytes. |
| `recv([size]) -> String` | Receives decrypted bytes. Clean shutdown returns an empty string. |
| `close()` | Sends close_notify, frees the SSL object and releases the wrapped socket. |
| `verified() -> Bool` | True when the peer certificate chain validated. |
| `getpeercert() -> Map\|Null` | Returns `{subject, issuer, verified, cipher}` or null when the peer sent no certificate. |

## `ssl.SSLServer`

| Method | Description |
| --- | --- |
| `SSLServer(context)` | Creates a TLS server using a server-mode context with a certificate chain loaded. |
| `bind(host, port)` / `listen([backlog])` | Same semantics as `http.Server`. |
| `route(method, path, status, body, [headers])` | Static response; supports `{method}`, `{path}`, `{body}` placeholders. |
| `default(status, body, [headers])` | Fallback response. |
| `start()` / `stop()` / `port()` | Thread control and bound port. |

Static routes keep VM callbacks out of the server thread. For dynamic TLS
applications use `ssl.wrap_socket()` together with `asyncio`.

## Error behaviour

OpenSSL errors are formatted with `ERR_error_string`, for example
`SSL SSL_connect failed: error:0A000086:SSL routines::certificate verify failed`.
Handshake failures, missing files and invalid arguments raise normal runtime
errors that can be caught with `pcall()`.

## Example

```ruby
import ssl
import socket

# Local TLS server (certificate and key generated beforehand)
ctx = ssl.SSLContext("server")
ctx.load_cert_chain("server.crt", "server.key")
srv = ssl.SSLServer(ctx)
srv.bind("127.0.0.1", 0)
srv.route("GET", "/", 200, "hello over TLS")
srv.listen(4)
srv.start()

# Verified client
client_ctx = ssl.SSLContext("client")
client_ctx.load_verify_locations("server.crt")
client_ctx.set_verify(true)

sock = socket.socket()
sock.connect("127.0.0.1", srv.port())
tls = ssl.wrap_socket(client_ctx, sock, "localhost")
tls.do_handshake()
assert(tls.verified())
tls.send("GET / HTTP/1.0\r\nHost: localhost\r\n\r\n")
print(tls.recv(4096))
tls.close()
srv.stop()
```
