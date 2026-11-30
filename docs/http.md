# http

HTTP/1.1 client and a small threaded HTTP server. The client is written from
scratch on top of the `socket` OS primitives; there is no external HTTP
library.

## Client functions

All client functions return a response map:

```
{
  status:  Number,   # e.g. 200
  reason:  String,   # e.g. "OK"
  headers: Map,      # header name -> value
  body:    String,   # binary safe
  url:     String
}
```

| Function | Description |
| --- | --- |
| `parse_url(url) -> Map` | Returns `{scheme, host, port, path, https}`. Supports `http://` and `https://` URLs, IPv6 literals and explicit ports. |
| `urlencode(value) -> String` | Percent-encodes a value. |
| `request(method, url, [body], [headers]) -> Map` | Generic request. The third argument may be a `String` body or a `Map` of headers. |
| `get(url, [headers]) -> Map` | GET request. |
| `post(url, [body], [headers]) -> Map` | POST request. |
| `put(url, [body], [headers]) -> Map` | PUT request. |
| `patch(url, [body], [headers]) -> Map` | PATCH request. |
| `delete_request(url, [body], [headers]) -> Map` | DELETE request. Also available as `del`. |

`delete` is a Saynaa language keyword, so the DELETE method is exposed as
`delete_request` rather than `delete`.

An `https://` URL passed to the client is rejected with an error; open a TLS
connection with the `ssl` module and send the request through
`SSLConnection.send()`/`recv()` instead.

The client follows neither redirects nor proxies. It reads until the server
closes the connection, decodes `Content-Length` and chunked transfer encoding,
and times out after 5 seconds.

## `http.Server`

A local server that runs its accept/respond loop on a native thread, so it can
be used from ordinary synchronous scripts.

| Method | Description |
| --- | --- |
| `Server()` | Creates a server. |
| `bind(host, port)` | Binds; port `0` selects an ephemeral port. |
| `listen([backlog])` | Starts listening. |
| `route(method, path, status, body, [headers])` | Registers a static response. An empty method or path acts as a wildcard. |
| `default(status, body, [headers])` | Fallback for unmatched requests. |
| `start()` | Starts the background thread. Routes must be registered before this. |
| `stop()` | Stops the thread and closes the listener. |
| `port() -> Number` | Returns the bound port. |
| `socket() -> socket.Socket` | Returns the listening socket (for `asyncio.add_reader`). |

Route bodies may contain the placeholders `{method}`, `{path}` and `{body}`,
which are replaced with the corresponding request values. This is convenient
for building small echo endpoints and tests.

Because the server thread must not call back into the VM, responses are
static (with placeholder expansion); dynamic request handling should be built
on the `socket` and `asyncio` modules instead.

## Error behaviour

Invalid URLs, connection failures, timeouts and malformed responses set runtime
errors. Header maps are stringified with the normal `str()` conversion. A
5-second socket timeout prevents a stalled server from hanging the script.

## Dependencies

No third-party HTTP library. Server threads use `pthreads` on POSIX and
`CreateThread` on Windows.

## Example

```ruby
import http

server = http.Server()
server.bind("127.0.0.1", 0)
server.route("GET", "/ping", 200, "pong")
server.default(404, "missing")
server.listen(4)
server.start()

url = "http://127.0.0.1:" + str(server.port()) + "/ping"
response = http.get(url)
print(response["status"])  # 200
print(response["body"])    # pong

server.stop()
```
