# Concurrency contract

The core data types deliberately do not hide locking. `Scene`, `History`, and
`TiledRgbaImage` are **thread-confined**: one thread may own and use an instance,
or callers must serialize every access. This includes nominally read-only
access, because the API returns borrowed references and may be used alongside
writes. Moving an instance transfers its confinement to the receiving thread;
no other thread may still be using it.

`GpuTileStorage` implementations may be bound to a graphics context. Attach,
upload, download, detach, and destruction therefore run on the owning image's
thread. Sharing a backend between images is permitted only when the backend
itself supports it and each image remains externally serialized.

`Synchronized<T>` is the supported boundary for shared access. It owns the
value and executes a callback under one mutex. A callback may perform a compound
operation—for example allocate an ID and commit a transaction—atomically with
respect to other callbacks. Reference return values are rejected at compile
time so protected state cannot accidentally escape. Callbacks must remain
short, must not call `with_lock` recursively, and must copy any snapshot they
need after the lock is released.

`Journal` instances remain thread-confined, but independent instances and
processes may use the same path. Every read or append takes an interprocess
exclusive lock on a persistent `<journal>.lock` sidecar; the sidecar is not
removed because unlinking a held lock would let a third process lock a new
inode. Operating-system descriptor cleanup releases the lock after a crash.

A journal-backed `History` holds that same lock across refresh, validation and
durable append. If another writer advanced the file, the history first replays
the valid log and clears local undo/redo only when its scene actually differs.
Conflicting stale transactions are rejected before append. `Journal::append`
alone guarantees record serialization, not semantic validation, because a raw
journal has no scene state; authored edits should go through `History`.

`EvaluationGraph` guards its current snapshot with an internal mutex, so
publishing and reading snapshots may happen from different threads. Snapshots
are immutable once published; any number of workers may read one. Each
`schedule*` call runs one callback on one `std::async` thread, and
`EvaluationJob::cancel` may be called from any thread. An `EvaluationCursor`
belongs to one consumer and is not shared.

`dcc::render_headless` (the shaded reference renderer) is the only call in the
library that spreads one call across several threads, and it does so without
a lock. The frame is split into bands of whole output rows; each band is
rendered by exactly one worker into bytes no other worker touches, and nothing
is accumulated across threads, so neither the thread count nor the order the
bands finish can change a pixel.

The evaluation-graph test holds a pinned snapshot inside a worker while the
owner thread publishes a newer one and a third thread cancels, sixty-four
times over, and asserts the worker's snapshot never changes. The reference
render test renders one snapshot at several thread counts and band sizes and
requires identical bytes.

The native concurrency test covers both boundaries: workers sharing one
`Synchronized<History>`, and independent journal-backed histories racing from
one durable revision. In the latter case exactly one conflicting create is
accepted, every stale duplicate is rejected, and recovery produces one valid
serial state. It runs in normal, ASan/UBSan, and TSan presets. Python-hosted
tests remain excluded from TSan because CPython and its dependencies are not
instrumented.
