# asyncio

Cooperative asynchronous I/O. The event loop uses `select()` over real
non-blocking sockets and a monotonic timer queue; callbacks are *not* executed
synchronously when scheduled.

## Classes

### `asyncio.EventLoop()`

| Method | Description |
| --- | --- |
| `call_soon(callback) -> Task` | Runs `callback(task)` on the next loop iteration. |
| `call_later(seconds, callback) -> Task` | Runs `callback(task)` after a delay. |
| `add_reader(socket, callback) -> Task` | Runs `callback(task)` when the socket is readable. The socket is switched to non-blocking mode. |
| `add_writer(socket, callback) -> Task` | Same for writability. |
| `run_once([timeout]) -> Number` | Performs one polling iteration and returns the number of callbacks fired. |
| `run_forever()` | Runs until `stop()` is called or no tasks remain. |
| `run_until_complete(task) -> Var` | Runs until the given task is done and returns its result. |
| `stop()` | Requests that `run_forever()` stops. |
| `close()` | Cancels pending tasks and closes the loop. |
| `create_future() -> Future` | Creates a manually resolvable future. |

Properties: `stopping`, `closed`, `pending`.

### `asyncio.Task`

Created by the loop methods above.

| Method | Description |
| --- | --- |
| `cancel()` | Cancels the task, unlinks it from the loop and releases its callback. |
| `result() -> Var` | Returns the stored result or null. |
| `set_result(value)` | Stores a result and marks the task done. |

Properties: `done`, `cancelled`, `id`, `fd`.

### `asyncio.Future`

| Method | Description |
| --- | --- |
| `Future()` | Creates an unresolved future. |
| `set_result(value)` | Resolves it and invokes any `add_done_callback` callback. |
| `result() -> Var` | Returns the value or null. |
| `add_done_callback(callback)` | Registers `callback(future)`; invoked immediately when already resolved. |

Property: `done`.

### Synchronisation primitives

| Class / method | Description |
| --- | --- |
| `Event()` | Initially unset. `set()`, `clear()`, `is_set()`, `wait(loop, callback)` registers a non-blocking waiter and returns a `Task` (or null if already set). |
| `Lock()` | `is_locked()`, `acquire(loop, callback)` returns null when acquired immediately or a `Task` when contended, `release()` hands the lock to the first waiter. |

Waiters are resolved through the loop's ready queue, so they never block the
VM. `Event.set()` and `Lock.release()` deliver their callbacks synchronously
at the point of the state change, which is still non-blocking with respect to
I/O.

## Error behaviour

Wrong argument types, negative delays and operations on closed loops set
runtime errors. Exceptions raised inside callbacks propagate out of
`run_once()`/`run_forever()` and stop the loop. A hard limit of 100000
iterations protects `run_forever()` from runaway loops.

## Dependencies

POSIX `select()` / Winsock `select()`. No threads and no external event
library; sockets can come from the `socket` module.

## Example

```ruby
import asyncio
import socket

loop = asyncio.EventLoop()
pair = socket.socketpair()
reader, writer = pair[0], pair[1]

loop.add_reader(reader, function(task)
	print("received: " + reader.recv(64))
end)
loop.call_later(0.05, function(task)
	writer.send("hello async")
end)
loop.run_forever()
```
