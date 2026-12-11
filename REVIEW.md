# Reviewing changes

This checklist is for reviewers (people and AI agents) and for authors who
review their own change before they open a PR. It does not replace the design
review. It lists the defect classes that are easy to miss when you only read
the diff from top to bottom.

**Keep this document alive.** When a defect gets past review, add an item or
make an existing item more precise. Describe the defect class, not the single
instance: a rule, one sentence about the mechanism and, only if the shape is
not obvious, a short code example. Put the defect that motivated the item in
the commit message. Remove items that never find anything. Do not add what
tools already enforce (formatting, log ID uniqueness, metric documentation)
or what `STYLEGUIDE.md` covers.

## How to use it

Do the review in two passes:

1. **Design pass.** Does the change solve the stated problem completely? Does
   it fit the architecture? What does it cost (blocking, memory, complexity)?
2. **Hazard sweep.** Apply all core sections, and each triggered section whose
   trigger the change touches. For each section, find all candidates in the
   change, then check each candidate. Record the result per section, for
   example "async lifetime: 4 call sites checked, 1 finding" or
   "distributed: not applicable, no remote calls". If you do not record a
   section, it was not checked.

Read the full functions that the diff touches, not only the hunks. Many
defects come from the interaction with unchanged code.

## Core sections

### 1. Lifetime of deferred work

Work that runs later (a coroutine after suspension, a stored future, a
callback, a queued task, another thread) must not refer to anything that can
end before it runs: temporaries, locals, `this`, references into containers.
The defect often only shows on the slow path, when the work really is
deferred.

    co_await f(tmp);            // safe: tmp lives until f completes
    pending.push_back(f(tmp));  // unsafe if f keeps a reference to tmp

- Trace each reference (parameter, capture, view, pointer) through the whole
  call chain of the deferred work. The reference is often kept by a callee
  that the diff does not change.
- Implicit conversions create temporaries that you do not see in the code.
- Implicit state (thread-locals) is not carried along, except what
  `lib/Async/include/Async/context.h` restores.

### 2. Tests that cannot fail

- Can the test pass without the code path it is meant to test? Look for
  timing-based tests, and for test-only fallbacks that make deferred work run
  synchronously. Such tests cannot show the defects of section 1.
- Does a test reproduce the original bug, not only the new behaviour? Does it
  fail without the fix?
- Is every intended side effect asserted? For each effect of the change
  (state change, call, message, persisted data), ask: if I remove it, does a
  test fail? If not, the effect is not tested. Ideally a dedicated test
  asserts the effect. If there is none, at least one test that runs the code
  path must assert it.

### 3. Blocking and waiting

- New waits, sleeps or retry loops: which thread runs them, for how long at
  most, and what else waits for that thread meanwhile?
- A function that was non-blocking and now blocks: check **every** caller,
  not only the callers in the change.
- A lock that is held across a blocking call or across `co_await`.

### 4. Locks and shared state

- For each field the change reads or writes: which lock protects the read and
  which lock protects the write?
- New lock nesting: does it agree with the existing lock order?
- References, iterators or pointers used after the lock that protects them is
  released.

### 5. Changed contracts

- A changed return value, error code, exception or blocking behaviour: grep
  all callers. Look for callers that ignore or filter specific error codes.
- User-visible changes need a CHANGELOG entry and release notes.

### 6. Failure paths and error handling

- For each new operation, what happens on timeout, partial failure, shutdown
  and exception? Does the caller get enough information to react?
- Errors that are swallowed or only logged.
- Assertions that only exist in some build types: is production code still
  correct when the condition is false?

### 7. Resources and observability

- New state per entry (per transaction, shard, request): is it bounded, and
  is it removed on every path?
- Could an operator diagnose this in production? Are log levels and messages
  correct? Does a metric now count something else?
- Comments that the change made wrong.

## Triggered sections

### 8. Distributed behaviour

Trigger: remote calls, handlers that other servers call, agency access,
maintenance actions, replication.

- Can the same request arrive twice, or arrive late from an old leader, a
  rebooted server or an old plan? What rejects or tolerates it?
- After a timeout, the caller does not know if the operation ran.
- A server fails between two steps. Who cleans up, and when?
- Does the change apply to all replication versions it should apply to?

### 9. Compatibility

Trigger: wire formats, persisted data, REST API.

- Does a cluster with mixed versions work during a rolling upgrade?
- Is persisted data still readable after an upgrade?
- Backports and enterprise code that use the changed interfaces.

### 10. Security and untrusted input

Trigger: REST handlers, authentication, authorization, data from clients or
other servers.

- Is every new operation authorized, in the correct scope? Do internal
  operations depend on the identity of the current user?
- Is input validated before use? Can input cause unbounded memory or work?

### 11. Storage

Trigger: storage engine code, persisted state, recovery.

- Are writes that must be atomic actually atomic?
- After a crash between any two steps, does recovery reach a consistent state?
