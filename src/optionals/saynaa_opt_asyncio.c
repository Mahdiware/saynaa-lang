/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#include "net/saynaa_net.h"
#include "net/saynaa_net_socket.h"

/*****************************************************************************/
/* TYPES                                                                      */
/*****************************************************************************/

typedef enum {
  ASYNC_TASK_READY = 0,
  ASYNC_TASK_READ,
  ASYNC_TASK_WRITE,
  ASYNC_TASK_TIMER,
  ASYNC_TASK_EVENT,
} AsyncTaskKind;

typedef struct AsyncLoop AsyncLoop;

typedef struct AsyncTask {
  VM* vm;
  AsyncLoop* loop; // NULL when the loop has been freed
  int id;
  AsyncTaskKind kind;
  int fd;
  double deadline;
  bool cancelled;
  bool done;
  bool active; // linked in loop->tasks
  Handle* callback;
  Handle* arg;
  Handle* result;
  Handle* self; // keeps the script Task instance alive
  struct AsyncTask* next;
} AsyncTask;

struct AsyncLoop {
  VM* vm;
  AsyncTask* tasks;
  int count;
  int next_id;
  bool stop;
  bool closed;
};

typedef struct {
  bool done;
  Handle* result;
  Handle* callback;
} AsyncFuture;

typedef struct {
  bool set;
  Handle* loop;
  AsyncTask* waiter;
} AsyncEvent;

typedef struct {
  bool locked;
  Handle* loop;
  AsyncTask* waiter;
} AsyncLock;

#define ASYNC_MAX_ITERATIONS 100000

/*****************************************************************************/
/* HELPERS                                                                    */
/*****************************************************************************/

static double asyncNow(void) {
  return (double) nanotime() / 1e9;
}

static AsyncLoop* asyncLoopThis(VM* vm) {
  return (AsyncLoop*) netGetNativeThis(vm, "EventLoop");
}

static AsyncTask* asyncTaskThis(VM* vm) {
  return (AsyncTask*) netGetNativeThis(vm, "Task");
}

static void asyncTaskReleaseHandles(VM* vm, AsyncTask* task) {
  if (task->callback != NULL) {
    releaseHandle(vm, task->callback);
    task->callback = NULL;
  }
  if (task->arg != NULL) {
    releaseHandle(vm, task->arg);
    task->arg = NULL;
  }
  if (task->result != NULL) {
    releaseHandle(vm, task->result);
    task->result = NULL;
  }
  if (task->self != NULL) {
    releaseHandle(vm, task->self);
    task->self = NULL;
  }
}

static void asyncTaskUnlink(AsyncLoop* loop, AsyncTask* task) {
  if (loop == NULL || !task->active)
    return;

  AsyncTask** cursor = &loop->tasks;
  while (*cursor != NULL && *cursor != task)
    cursor = &(*cursor)->next;
  if (*cursor == task) {
    *cursor = task->next;
    task->next = NULL;
    task->active = false;
    loop->count--;
  }
}

static void asyncInvokeCallback(VM* vm, AsyncTask* task) {
  if (task == NULL || task->callback == NULL || task->self == NULL)
    return;

  reserveSlots(vm, 18);
  setSlotHandle(vm, 14, task->callback);
  setSlotHandle(vm, 15, task->self);
  CallFunction(vm, 14, 1, 15, 16);

  // The callback has been delivered; its closure no longer needs to be kept.
  releaseHandle(vm, task->callback);
  task->callback = NULL;
}

static AsyncTask* asyncCreateTask(VM* vm, AsyncLoop* loop, AsyncTaskKind kind,
                                  int fd, double deadline,
                                  Handle* callback, Handle* arg,
                                  int out_slot) {
  if (loop == NULL || loop->closed) {
    NET_ERROR(vm, "The event loop is closed.");
    return NULL;
  }

  if (!netNewModuleInstance(vm, "asyncio", "Task", out_slot))
    return NULL;

  AsyncTask* task = (AsyncTask*) GetSlotNativeInstance(vm, out_slot);
  if (task == NULL)
    return NULL;

  task->vm = vm;
  task->loop = loop;
  task->id = ++loop->next_id;
  task->kind = kind;
  task->fd = fd;
  task->deadline = deadline;
  task->cancelled = false;
  task->done = false;
  task->active = false;
  task->callback = callback;
  task->arg = arg;
  task->result = NULL;
  task->self = GetSlotHandle(vm, out_slot);

  task->next = loop->tasks;
  loop->tasks = task;
  loop->count++;
  task->active = true;
  return task;
}

static Handle* asyncValidateCallback(VM* vm, int slot) {
  if (GetSlotType(vm, slot) != vCLOSURE) {
    NET_ERROR(vm, "Expected a callback function at argument %d.", slot);
    return NULL;
  }
  return GetSlotHandle(vm, slot);
}

static void asyncFireList(VM* vm, AsyncLoop* loop, AsyncTask** tasks,
                          int count) {
  for (int i = 0; i < count; i++) {
    AsyncTask* task = tasks[i];
    if (VM_HAS_ERROR(vm))
      break;
    asyncInvokeCallback(vm, task);
  }
}

// Performs one multiplexing iteration. Returns the number of callbacks run.
static int asyncRunOnce(VM* vm, AsyncLoop* loop, double timeout) {
  if (loop == NULL || loop->closed) {
    NET_ERROR(vm, "The event loop is closed.");
    return 0;
  }

  AsyncTask** fired = NULL;
  Handle** guards = NULL;
  int fired_count = 0;

  // Expired timers and ready callbacks run first, without blocking.
  double now = asyncNow();
  AsyncTask* keep_head = NULL;
  AsyncTask* keep_tail = NULL;
  AsyncTask* cursor = loop->tasks;
  int capacity = loop->count + 1;
  if (capacity > 0) {
    fired = (AsyncTask**) malloc(sizeof(AsyncTask*) * (size_t) capacity);
    guards = (Handle**) malloc(sizeof(Handle*) * (size_t) capacity);
    if (fired == NULL || guards == NULL) {
      free(fired);
      free(guards);
      NET_ERROR(vm, "Out of memory in the event loop.");
      return 0;
    }
  }

  while (cursor != NULL) {
    AsyncTask* next = cursor->next;
    bool should_fire = !cursor->cancelled && !cursor->done &&
                       (cursor->kind == ASYNC_TASK_READY ||
                        (cursor->kind == ASYNC_TASK_TIMER &&
                         cursor->deadline <= now));
    if (should_fire) {
      cursor->done = true;
      cursor->active = false;
      fired[fired_count] = cursor;
      guards[fired_count] = newHandle(vm, cursor->self->value);
      fired_count++;
    } else {
      cursor->next = NULL;
      if (keep_tail == NULL)
        keep_head = cursor;
      else
        keep_tail->next = cursor;
      keep_tail = cursor;
    }
    cursor = next;
  }
  loop->tasks = keep_head;
  loop->count -= fired_count;

  if (fired_count > 0) {
    asyncFireList(vm, loop, fired, fired_count);
    for (int i = 0; i < fired_count; i++)
      releaseHandle(vm, guards[i]);
    free(fired);
    free(guards);
    return fired_count;
  }

  // Build the descriptor sets for readability/writability and find the next
  // timer deadline. select() is the actual blocking point of the loop.
  fd_set read_set, write_set;
  FD_ZERO(&read_set);
  FD_ZERO(&write_set);
  int max_fd = -1;
  double next_deadline = -1;
  int watch_count = 0;
  int read_count = 0;
  int write_count = 0;

  for (AsyncTask* task = loop->tasks; task != NULL; task = task->next) {
    if (task->cancelled || task->done)
      continue;
    if (task->kind == ASYNC_TASK_TIMER) {
      if (next_deadline < 0 || task->deadline < next_deadline)
        next_deadline = task->deadline;
      continue;
    }
    if (task->kind != ASYNC_TASK_READ && task->kind != ASYNC_TASK_WRITE)
      continue;
    if (task->fd < 0)
      continue;
    if (task->kind == ASYNC_TASK_READ) {
      FD_SET(NET_FD(task->fd), &read_set);
      read_count++;
    } else {
      FD_SET(NET_FD(task->fd), &write_set);
      write_count++;
    }
    if (task->fd > max_fd)
      max_fd = task->fd;
    watch_count++;
  }

  if (loop->tasks == NULL) {
    free(fired);
    free(guards);
    return 0;
  }

  double wait_time = (timeout > 0) ? timeout : 0.05;
  if (next_deadline >= 0) {
    double diff = next_deadline - asyncNow();
    if (diff < 0)
      diff = 0;
    if (wait_time > diff)
      wait_time = diff;
  }
  if (watch_count == 0 && next_deadline < 0) {
    free(fired);
    free(guards);
    return 0;
  }

  struct timeval tv;
  tv.tv_sec = (NET_TIME_T) wait_time;
  tv.tv_usec = (NET_USECONDS_T) ((wait_time - (double) tv.tv_sec) * 1000000.0);

  int result;
  bool select_ready;
  if (max_fd < 0) {
    // Timer-only iteration: no socket to watch. POSIX select() with empty
    // sets works as a high-resolution sleep, but Winsock fails the same call
    // with WSAEINVAL (all descriptor sets empty), so sleep directly instead.
#ifdef _WIN32
    DWORD sleep_ms = (DWORD) (wait_time * 1000.0 + 0.999);
    if (sleep_ms == 0)
      sleep_ms = 1;
    Sleep(sleep_ms);

    // Sleep is quantized and can return slightly before the timer deadline.
    // Continue sleeping for the remaining deadline time so run_once reliably
    // observes timers without requiring a second call.
    if (next_deadline >= 0) {
      for (;;) {
        double remaining = next_deadline - asyncNow();
        if (remaining <= 0)
          break;
        DWORD remaining_ms = (DWORD) (remaining * 1000.0 + 0.999);
        if (remaining_ms == 0)
          remaining_ms = 1;
        Sleep(remaining_ms);
      }
    }
    result = 0;
#else
    result = select(0, NULL, NULL, NULL, &tv);
#endif
  } else {
    // Winsock requires every non-NULL descriptor set to contain at least one
    // socket; pass NULL for the sets that have none.
    fd_set* read_ptr = read_count > 0 ? &read_set : NULL;
    fd_set* write_ptr = write_count > 0 ? &write_set : NULL;
    result = select(max_fd + 1, read_ptr, write_ptr, NULL, &tv);
  }
  select_ready = result > 0;
  if (result < 0) {
    free(fired);
    free(guards);
    NET_ERROR(vm, "select() failed: %s", netLastErrorString());
    return 0;
  }

  now = asyncNow();
  keep_head = NULL;
  keep_tail = NULL;
  cursor = loop->tasks;
  while (cursor != NULL) {
    AsyncTask* next = cursor->next;
    bool ready = false;
    if (!cursor->cancelled && !cursor->done) {
      if (cursor->kind == ASYNC_TASK_TIMER && cursor->deadline <= now)
        ready = true;
      else if (select_ready && cursor->kind == ASYNC_TASK_READ &&
               cursor->fd >= 0 && FD_ISSET(NET_FD(cursor->fd), &read_set))
        ready = true;
      else if (select_ready && cursor->kind == ASYNC_TASK_WRITE &&
               cursor->fd >= 0 && FD_ISSET(NET_FD(cursor->fd), &write_set))
        ready = true;
    }
    if (ready) {
      cursor->done = true;
      cursor->active = false;
      fired[fired_count] = cursor;
      guards[fired_count] = newHandle(vm, cursor->self->value);
      fired_count++;
    } else {
      cursor->next = NULL;
      if (keep_tail == NULL)
        keep_head = cursor;
      else
        keep_tail->next = cursor;
      keep_tail = cursor;
    }
    cursor = next;
  }
  loop->tasks = keep_head;
  loop->count -= fired_count;

  if (fired_count > 0) {
    asyncFireList(vm, loop, fired, fired_count);
    for (int i = 0; i < fired_count; i++)
      releaseHandle(vm, guards[i]);
  }

  free(fired);
  free(guards);
  return fired_count;
}

/*****************************************************************************/
/* EVENT LOOP                                                                  */
/*****************************************************************************/

saynaa_function(_asyncLoopInit, "EventLoop._init() -> Null",
                "Creates an event loop.") {
  AsyncLoop* loop = (AsyncLoop*) GetThis(vm);
  memset(loop, 0, sizeof(*loop));
  loop->vm = vm;
}

saynaa_function(_asyncCallSoon, "EventLoop.call_soon(callback) -> Task",
                "Schedules a callback for the next event loop iteration.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;
  Handle* callback = asyncValidateCallback(vm, 1);
  if (callback == NULL)
    return;
  asyncCreateTask(vm, loop, ASYNC_TASK_READY, -1, 0, callback, NULL, 0);
}

saynaa_function(_asyncCallLater,
                "EventLoop.call_later(seconds:Number, callback) -> Task",
                "Schedules a callback after a relative delay in seconds.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;

  double seconds = 0;
  if (!ValidateSlotNumber(vm, 1, &seconds) || seconds < 0) {
    NET_ERROR(vm, "Delay must be a non-negative number of seconds.");
    return;
  }
  Handle* callback = asyncValidateCallback(vm, 2);
  if (callback == NULL)
    return;

  asyncCreateTask(vm, loop, ASYNC_TASK_TIMER, -1,
                  asyncNow() + seconds, callback, NULL, 0);
}

saynaa_function(_asyncAddReader,
                "EventLoop.add_reader(socket:Socket, callback) -> Task",
                "Calls back when the socket becomes readable. The socket is "
                "switched to non-blocking mode.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;

  NetSocket* socket = (NetSocket*) netGetNativeAt(vm, 1, "Socket");
  if (socket == NULL || socket->closed || socket->fd == NET_INVALID_SOCKET) {
    NET_ERROR(vm, "The socket must be open.");
    return;
  }
  Handle* callback = asyncValidateCallback(vm, 2);
  if (callback == NULL)
    return;

  netSetBlocking(socket->fd, false);
  socket->blocking = false;
  Handle* arg = GetSlotHandle(vm, 1);
  asyncCreateTask(vm, loop, ASYNC_TASK_READ, socket->fd, 0, callback, arg, 0);
}

saynaa_function(_asyncAddWriter,
                "EventLoop.add_writer(socket:Socket, callback) -> Task",
                "Calls back when the socket becomes writable.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;

  NetSocket* socket = (NetSocket*) netGetNativeAt(vm, 1, "Socket");
  if (socket == NULL || socket->closed || socket->fd == NET_INVALID_SOCKET) {
    NET_ERROR(vm, "The socket must be open.");
    return;
  }
  Handle* callback = asyncValidateCallback(vm, 2);
  if (callback == NULL)
    return;

  netSetBlocking(socket->fd, false);
  socket->blocking = false;
  Handle* arg = GetSlotHandle(vm, 1);
  asyncCreateTask(vm, loop, ASYNC_TASK_WRITE, socket->fd, 0, callback, arg, 0);
}

saynaa_function(_asyncRunOnce, "EventLoop.run_once([timeout:Number]) -> Number",
                "Runs one polling iteration and returns the number of tasks "
                "that fired.") {
  int argc = GetArgc(vm);
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;

  double timeout = 0.05;
  if (argc == 1 && !ValidateSlotNumber(vm, 1, &timeout))
    return;
  if (timeout < 0) {
    NET_ERROR(vm, "Timeout cannot be negative.");
    return;
  }

  setSlotNumber(vm, 0, (double) asyncRunOnce(vm, loop, timeout));
}

saynaa_function(_asyncRunForever, "EventLoop.run_forever() -> Null",
                "Runs until stop() is called or no tasks remain.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;

  for (int i = 0; i < ASYNC_MAX_ITERATIONS && !loop->stop; i++) {
    if (loop->count == 0)
      break;
    asyncRunOnce(vm, loop, 1.0);
    if (VM_HAS_ERROR(vm))
      return;
  }
}

saynaa_function(_asyncRunUntilComplete,
                "EventLoop.run_until_complete(task:Task) -> Var",
                "Runs the loop until the given task is done.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;
  AsyncTask* task = (AsyncTask*) netGetNativeAt(vm, 1, "Task");
  if (task == NULL)
    return;
  if (task->loop != loop) {
    NET_ERROR(vm, "The task belongs to a different event loop.");
    return;
  }

  for (int i = 0; i < ASYNC_MAX_ITERATIONS && !task->done && !task->cancelled;
       i++) {
    if (loop->count == 0)
      break;
    asyncRunOnce(vm, loop, 1.0);
    if (VM_HAS_ERROR(vm))
      return;
  }

  if (task->result != NULL) {
    setSlotHandle(vm, 0, task->result);
  } else {
    setSlotNull(vm, 0);
  }
}

saynaa_function(_asyncStop, "EventLoop.stop() -> Null",
                "Requests that run_forever() stops after the current iteration.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;
  loop->stop = true;
}

saynaa_function(_asyncClose, "EventLoop.close() -> Null",
                "Cancels pending tasks and closes the loop.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL || loop->closed)
    return;

  AsyncTask* cursor = loop->tasks;
  while (cursor != NULL) {
    AsyncTask* next = cursor->next;
    cursor->cancelled = true;
    cursor->done = true;
    cursor->active = false;
    cursor->loop = NULL;
    asyncTaskReleaseHandles(vm, cursor);
    cursor = next;
  }
  loop->tasks = NULL;
  loop->count = 0;
  loop->closed = true;
}

saynaa_function(_asyncCreateFuture, "EventLoop.create_future() -> Future",
                "Creates a Future that can be resolved manually.") {
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;
  if (!netNewModuleInstance(vm, "asyncio", "Future", 0))
    return;
  (void) loop;
}

saynaa_function(_asyncLoopGetter, "EventLoop._getter(name:String) -> Var",
                "Exports stopping, closed and pending.") {
  const char* name = NULL;
  if (!ValidateSlotString(vm, 1, &name, NULL))
    return;
  AsyncLoop* loop = asyncLoopThis(vm);
  if (loop == NULL)
    return;

  if (strcmp(name, "stopping") == 0)
    setSlotBool(vm, 0, loop->stop);
  else if (strcmp(name, "closed") == 0)
    setSlotBool(vm, 0, loop->closed);
  else if (strcmp(name, "pending") == 0)
    setSlotNumber(vm, 0, (double) loop->count);
  else
    setSlotNull(vm, 0);
}

/*****************************************************************************/
/* TASK                                                                       */
/*****************************************************************************/

saynaa_function(_asyncTaskInit, "Task._init() -> Null",
                "Creates a standalone Task.") {
  AsyncTask* task = (AsyncTask*) GetThis(vm);
  memset(task, 0, sizeof(*task));
  task->vm = vm;
  task->fd = -1;
}

saynaa_function(_asyncTaskCancel, "Task.cancel() -> Null",
                "Cancels a pending task and releases its callback.") {
  AsyncTask* task = asyncTaskThis(vm);
  if (task == NULL)
    return;
  task->cancelled = true;
  task->done = true;
  asyncTaskUnlink(task->loop, task);
  if (task->callback != NULL) {
    releaseHandle(vm, task->callback);
    task->callback = NULL;
  }
  if (task->arg != NULL) {
    releaseHandle(vm, task->arg);
    task->arg = NULL;
  }
}

saynaa_function(_asyncTaskResult, "Task.result() -> Var",
                "Returns the task result, or null when none was produced.") {
  AsyncTask* task = asyncTaskThis(vm);
  if (task == NULL)
    return;
  if (task->result != NULL)
    setSlotHandle(vm, 0, task->result);
  else
    setSlotNull(vm, 0);
}

saynaa_function(_asyncTaskSetResult, "Task.set_result(value:Var) -> Null",
                "Stores a result value on the task.") {
  AsyncTask* task = asyncTaskThis(vm);
  if (task == NULL)
    return;
  if (task->result != NULL)
    releaseHandle(vm, task->result);
  task->result = GetSlotHandle(vm, 1);
  task->done = true;
}

saynaa_function(_asyncTaskGetter, "Task._getter(name:String) -> Var",
                "Exports done, cancelled, id and fd.") {
  const char* name = NULL;
  if (!ValidateSlotString(vm, 1, &name, NULL))
    return;
  AsyncTask* task = asyncTaskThis(vm);
  if (task == NULL)
    return;

  if (strcmp(name, "done") == 0)
    setSlotBool(vm, 0, task->done);
  else if (strcmp(name, "cancelled") == 0)
    setSlotBool(vm, 0, task->cancelled);
  else if (strcmp(name, "id") == 0)
    setSlotNumber(vm, 0, (double) task->id);
  else if (strcmp(name, "fd") == 0)
    setSlotNumber(vm, 0, (double) task->fd);
  else
    setSlotNull(vm, 0);
}

/*****************************************************************************/
/* FUTURE                                                                      */
/*****************************************************************************/

static AsyncFuture* asyncFutureThis(VM* vm) {
  return (AsyncFuture*) netGetNativeThis(vm, "Future");
}

saynaa_function(_asyncFutureInit, "Future._init() -> Null",
                "Creates an unresolved Future.") {
  AsyncFuture* future = (AsyncFuture*) GetThis(vm);
  memset(future, 0, sizeof(*future));
}

saynaa_function(_asyncFutureSetResult, "Future.set_result(value:Var) -> Null",
                "Resolves the Future and invokes its done callback.") {
  AsyncFuture* future = asyncFutureThis(vm);
  if (future == NULL)
    return;
  if (future->done) {
    NET_ERROR(vm, "Future is already resolved.");
    return;
  }
  if (future->result != NULL)
    releaseHandle(vm, future->result);
  future->result = GetSlotHandle(vm, 1);
  future->done = true;

  if (future->callback != NULL) {
    reserveSlots(vm, 18);
    setSlotHandle(vm, 14, future->callback);
    vm->fiber->ret[15] = vm->fiber->thiz;
    CallFunction(vm, 14, 1, 15, 16);
    releaseHandle(vm, future->callback);
    future->callback = NULL;
  }
}

saynaa_function(_asyncFutureResult, "Future.result() -> Var",
                "Returns the resolved value, or null.") {
  AsyncFuture* future = asyncFutureThis(vm);
  if (future == NULL)
    return;
  if (future->result != NULL)
    setSlotHandle(vm, 0, future->result);
  else
    setSlotNull(vm, 0);
}

saynaa_function(_asyncFutureAddCallback,
                "Future.add_done_callback(callback) -> Null",
                "Registers a callback(future) invoked on resolution.") {
  AsyncFuture* future = asyncFutureThis(vm);
  if (future == NULL)
    return;
  Handle* callback = asyncValidateCallback(vm, 1);
  if (callback == NULL)
    return;

  if (future->done) {
    reserveSlots(vm, 18);
    setSlotHandle(vm, 14, callback);
    vm->fiber->ret[15] = vm->fiber->thiz;
    CallFunction(vm, 14, 1, 15, 16);
    releaseHandle(vm, callback);
    return;
  }
  if (future->callback != NULL)
    releaseHandle(vm, future->callback);
  future->callback = callback;
}

saynaa_function(_asyncFutureGetter, "Future._getter(name:String) -> Var",
                "Exports done.") {
  const char* name = NULL;
  if (!ValidateSlotString(vm, 1, &name, NULL))
    return;
  AsyncFuture* future = asyncFutureThis(vm);
  if (future == NULL)
    return;
  if (strcmp(name, "done") == 0)
    setSlotBool(vm, 0, future->done);
  else
    setSlotNull(vm, 0);
}

/*****************************************************************************/
/* EVENT                                                                       */
/*****************************************************************************/

static AsyncEvent* asyncEventThis(VM* vm) {
  return (AsyncEvent*) netGetNativeThis(vm, "Event");
}

static void asyncEventWake(VM* vm, AsyncEvent* event) {
  AsyncTask* waiter = event->waiter;
  if (waiter == NULL)
    return;
  event->waiter = NULL;
  if (waiter->callback != NULL) {
    reserveSlots(vm, 18);
    setSlotHandle(vm, 14, waiter->callback);
    setSlotHandle(vm, 15, waiter->self);
    CallFunction(vm, 14, 1, 15, 16);
    releaseHandle(vm, waiter->callback);
    waiter->callback = NULL;
  }
  waiter->done = true;
  asyncTaskUnlink(waiter->loop, waiter);
}

saynaa_function(_asyncEventInit, "Event._init() -> Null",
                "Creates an initially unset event.") {
  AsyncEvent* event = (AsyncEvent*) GetThis(vm);
  memset(event, 0, sizeof(*event));
}

saynaa_function(_asyncEventSet, "Event.set() -> Null",
                "Sets the event and wakes a waiting task.") {
  AsyncEvent* event = asyncEventThis(vm);
  if (event == NULL)
    return;
  if (event->set)
    return;
  event->set = true;
  asyncEventWake(vm, event);
}

saynaa_function(_asyncEventClear, "Event.clear() -> Null",
                "Clears the event.") {
  AsyncEvent* event = asyncEventThis(vm);
  if (event == NULL)
    return;
  event->set = false;
}

saynaa_function(_asyncEventIsSet, "Event.is_set() -> Bool",
                "Returns true if the event is set.") {
  AsyncEvent* event = asyncEventThis(vm);
  if (event == NULL)
    return;
  setSlotBool(vm, 0, event->set);
}

saynaa_function(_asyncEventWait,
                "Event.wait(loop:EventLoop, callback) -> Task|Null",
                "Registers a callback to run when the event is set. Returns "
                "null immediately if already set.") {
  AsyncEvent* event = asyncEventThis(vm);
  if (event == NULL)
    return;

  AsyncLoop* loop = (AsyncLoop*) netGetNativeAt(vm, 1, "EventLoop");
  if (loop == NULL)
    return;
  Handle* callback = asyncValidateCallback(vm, 2);
  if (callback == NULL)
    return;

  if (event->loop == NULL)
    event->loop = GetSlotHandle(vm, 1);

  if (event->set) {
    // Already set: queue the callback on the loop instead of running it
    // synchronously, so the API stays non-blocking.
    asyncCreateTask(vm, loop, ASYNC_TASK_READY, -1, 0, callback, NULL, 0);
    return;
  }

  if (event->waiter != NULL) {
    releaseHandle(vm, callback);
    NET_ERROR(vm, "This event already has a waiter.");
    return;
  }

  event->waiter = asyncCreateTask(vm, loop, ASYNC_TASK_EVENT, -1, 0,
                                  callback, NULL, 0);
  if (event->waiter != NULL)
    setSlotHandle(vm, 0, event->waiter->self);
}

/*****************************************************************************/
/* LOCK                                                                        */
/*****************************************************************************/

static AsyncLock* asyncLockThis(VM* vm) {
  return (AsyncLock*) netGetNativeThis(vm, "Lock");
}

saynaa_function(_asyncLockInit, "Lock._init() -> Null",
                "Creates an unlocked Lock.") {
  AsyncLock* lock = (AsyncLock*) GetThis(vm);
  memset(lock, 0, sizeof(*lock));
}

saynaa_function(_asyncLockIsLocked, "Lock.is_locked() -> Bool",
                "Returns true if the lock is held.") {
  AsyncLock* lock = asyncLockThis(vm);
  if (lock == NULL)
    return;
  setSlotBool(vm, 0, lock->locked);
}

saynaa_function(_asyncLockAcquire,
                "Lock.acquire(loop:EventLoop, callback) -> Task|Null",
                "Acquires the lock, or schedules a callback when it becomes "
                "available.") {
  AsyncLock* lock = asyncLockThis(vm);
  if (lock == NULL)
    return;

  AsyncLoop* loop = (AsyncLoop*) netGetNativeAt(vm, 1, "EventLoop");
  if (loop == NULL)
    return;
  Handle* callback = asyncValidateCallback(vm, 2);
  if (callback == NULL)
    return;

  if (lock->loop == NULL)
    lock->loop = GetSlotHandle(vm, 1);

  if (!lock->locked) {
    lock->locked = true;
    releaseHandle(vm, callback);
    setSlotNull(vm, 0);
    return;
  }

  if (lock->waiter != NULL) {
    releaseHandle(vm, callback);
    NET_ERROR(vm, "This lock already has a waiter.");
    return;
  }

  lock->waiter = asyncCreateTask(vm, loop, ASYNC_TASK_EVENT, -1, 0,
                                 callback, NULL, 0);
  if (lock->waiter != NULL)
    setSlotHandle(vm, 0, lock->waiter->self);
}

saynaa_function(_asyncLockRelease, "Lock.release() -> Null",
                "Releases the lock and hands it to a waiter when present.") {
  AsyncLock* lock = asyncLockThis(vm);
  if (lock == NULL)
    return;
  if (!lock->locked) {
    NET_ERROR(vm, "Lock is not locked.");
    return;
  }

  AsyncTask* waiter = lock->waiter;
  if (waiter == NULL) {
    lock->locked = false;
    return;
  }

  lock->waiter = NULL;
  if (waiter->callback != NULL) {
    reserveSlots(vm, 18);
    setSlotHandle(vm, 14, waiter->callback);
    setSlotHandle(vm, 15, waiter->self);
    CallFunction(vm, 14, 1, 15, 16);
    releaseHandle(vm, waiter->callback);
    waiter->callback = NULL;
  }
  waiter->done = true;
  asyncTaskUnlink(waiter->loop, waiter);
  // The lock remains held by the woken waiter.
}

/*****************************************************************************/
/* NEW / DELETE                                                                */
/*****************************************************************************/

static void* _asyncLoopNew(VM* vm) {
  AsyncLoop* loop = (AsyncLoop*) Realloc(vm, NULL, sizeof(AsyncLoop));
  if (loop == NULL)
    return NULL;
  memset(loop, 0, sizeof(*loop));
  loop->vm = vm;
  return loop;
}

static void _asyncLoopDelete(VM* vm, void* ptr) {
  AsyncLoop* loop = (AsyncLoop*) ptr;
  if (loop == NULL)
    return;
  for (AsyncTask* task = loop->tasks; task != NULL; task = task->next)
    task->loop = NULL;
  Realloc(vm, loop, 0);
}

static void* _asyncTaskNew(VM* vm) {
  AsyncTask* task = (AsyncTask*) Realloc(vm, NULL, sizeof(AsyncTask));
  if (task == NULL)
    return NULL;
  memset(task, 0, sizeof(*task));
  task->fd = -1;
  task->vm = vm;
  return task;
}

static void _asyncTaskDelete(VM* vm, void* ptr) {
  AsyncTask* task = (AsyncTask*) ptr;
  if (task == NULL)
    return;
  asyncTaskUnlink(task->loop, task);
  asyncTaskReleaseHandles(vm, task);
  Realloc(vm, task, 0);
}

static void* _asyncFutureNew(VM* vm) {
  AsyncFuture* future = (AsyncFuture*) Realloc(vm, NULL, sizeof(AsyncFuture));
  if (future == NULL)
    return NULL;
  memset(future, 0, sizeof(*future));
  return future;
}

static void _asyncFutureDelete(VM* vm, void* ptr) {
  AsyncFuture* future = (AsyncFuture*) ptr;
  if (future == NULL)
    return;
  if (future->result != NULL)
    releaseHandle(vm, future->result);
  if (future->callback != NULL)
    releaseHandle(vm, future->callback);
  Realloc(vm, future, 0);
}

static void* _asyncEventNew(VM* vm) {
  AsyncEvent* event = (AsyncEvent*) Realloc(vm, NULL, sizeof(AsyncEvent));
  if (event == NULL)
    return NULL;
  memset(event, 0, sizeof(*event));
  return event;
}

static void _asyncEventDelete(VM* vm, void* ptr) {
  AsyncEvent* event = (AsyncEvent*) ptr;
  if (event == NULL)
    return;
  if (event->loop != NULL)
    releaseHandle(vm, event->loop);
  if (event->waiter != NULL)
    event->waiter->loop = NULL;
  Realloc(vm, event, 0);
}

static void* _asyncLockNew(VM* vm) {
  AsyncLock* lock = (AsyncLock*) Realloc(vm, NULL, sizeof(AsyncLock));
  if (lock == NULL)
    return NULL;
  memset(lock, 0, sizeof(*lock));
  return lock;
}

static void _asyncLockDelete(VM* vm, void* ptr) {
  AsyncLock* lock = (AsyncLock*) ptr;
  if (lock == NULL)
    return;
  if (lock->loop != NULL)
    releaseHandle(vm, lock->loop);
  if (lock->waiter != NULL)
    lock->waiter->loop = NULL;
  Realloc(vm, lock, 0);
}

/*****************************************************************************/
/* MODULE REGISTER                                                            */
/*****************************************************************************/

void registerModuleAsyncio(VM* vm) {
  Handle* module = NewModule(vm, "asyncio");

  Handle* loop = NewClass(vm, "EventLoop", NULL, module, _asyncLoopNew,
                          _asyncLoopDelete,
                          "A select() based cooperative event loop.");
  ADD_METHOD(loop, "_init", _asyncLoopInit, 0);
  ADD_METHOD(loop, "call_soon", _asyncCallSoon, 1);
  ADD_METHOD(loop, "call_later", _asyncCallLater, 2);
  ADD_METHOD(loop, "add_reader", _asyncAddReader, 2);
  ADD_METHOD(loop, "add_writer", _asyncAddWriter, 2);
  ADD_METHOD(loop, "run_once", _asyncRunOnce, -1);
  ADD_METHOD(loop, "run_forever", _asyncRunForever, 0);
  ADD_METHOD(loop, "run_until_complete", _asyncRunUntilComplete, 1);
  ADD_METHOD(loop, "stop", _asyncStop, 0);
  ADD_METHOD(loop, "close", _asyncClose, 0);
  ADD_METHOD(loop, "create_future", _asyncCreateFuture, 0);
  ADD_METHOD(loop, "_getter", _asyncLoopGetter, 1);

  Handle* task = NewClass(vm, "Task", NULL, module, _asyncTaskNew,
                          _asyncTaskDelete,
                          "A scheduled unit of work with a result.");
  ADD_METHOD(task, "_init", _asyncTaskInit, 0);
  ADD_METHOD(task, "cancel", _asyncTaskCancel, 0);
  ADD_METHOD(task, "result", _asyncTaskResult, 0);
  ADD_METHOD(task, "set_result", _asyncTaskSetResult, 1);
  ADD_METHOD(task, "_getter", _asyncTaskGetter, 1);

  Handle* future = NewClass(vm, "Future", NULL, module, _asyncFutureNew,
                            _asyncFutureDelete,
                            "A manually resolvable asynchronous result.");
  ADD_METHOD(future, "_init", _asyncFutureInit, 0);
  ADD_METHOD(future, "set_result", _asyncFutureSetResult, 1);
  ADD_METHOD(future, "result", _asyncFutureResult, 0);
  ADD_METHOD(future, "add_done_callback", _asyncFutureAddCallback, 1);
  ADD_METHOD(future, "_getter", _asyncFutureGetter, 1);

  Handle* event = NewClass(vm, "Event", NULL, module, _asyncEventNew,
                           _asyncEventDelete,
                           "A non-blocking event synchronization primitive.");
  ADD_METHOD(event, "_init", _asyncEventInit, 0);
  ADD_METHOD(event, "set", _asyncEventSet, 0);
  ADD_METHOD(event, "clear", _asyncEventClear, 0);
  ADD_METHOD(event, "is_set", _asyncEventIsSet, 0);
  ADD_METHOD(event, "wait", _asyncEventWait, 2);

  Handle* lock = NewClass(vm, "Lock", NULL, module, _asyncLockNew,
                          _asyncLockDelete,
                          "A non-blocking lock synchronization primitive.");
  ADD_METHOD(lock, "_init", _asyncLockInit, 0);
  ADD_METHOD(lock, "is_locked", _asyncLockIsLocked, 0);
  ADD_METHOD(lock, "acquire", _asyncLockAcquire, 2);
  ADD_METHOD(lock, "release", _asyncLockRelease, 0);

  registerModule(vm, module);
  releaseHandle(vm, loop);
  releaseHandle(vm, task);
  releaseHandle(vm, future);
  releaseHandle(vm, event);
  releaseHandle(vm, lock);
  releaseHandle(vm, module);
}
