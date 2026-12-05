/*
 * Copyright (c) 2022-2026 Mohamed Abdifatah. All rights reserved.
 * Distributed Under The MIT License
 */

#pragma once

#include <stdbool.h>

// Input control hooks shared by RunREPL(), the default stdin reader and the
// CLI signal handler. They only touch a sig_atomic_t flag, so requesting an
// interrupt is safe from a signal handler. A request is consumed once: while a
// multiline submission is being collected it cancels that submission, at the
// primary prompt it is simply ignored (the CLI still owns the exit policy).
void RequestReplInterrupt(void);
bool ReplInterruptPending(void);
bool TakeReplInterrupt(void);

// Lets the signal handler tell a cancellation of an incomplete block apart
// from an interrupt at the primary prompt. RunREPL() keeps this in sync with
// its continuation state.
void SetReplAwaitingContinuation(bool awaiting);
bool ReplAwaitingContinuation(void);
