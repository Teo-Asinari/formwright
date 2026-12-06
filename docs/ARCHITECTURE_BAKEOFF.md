# Core-language architecture bake-off

> **Status: deferred.** The project is proceeding with C++23 and Python
> bindings to minimize friction with the native DCC ecosystem. This protocol
> remains available if project evidence later justifies reopening the choice.

## Decision

Choose between:

- a C++23 core with Python bindings; and
- a Rust core interoperating with required C/C++ DCC libraries.

This is an empirical decision. C++ minimizes ecosystem boundaries but accepts
more memory, lifetime, and concurrency risk. Rust reduces those risks in owned
code but adds unavoidable foreign-function-interface design, wrapper, build,
debugging, and maintenance costs.

No production architecture should be selected from language preference or
general coding benchmarks alone.

## Controlled vertical slice

Two isolated teams must implement the same accepted design and fixtures. A
third reviewer evaluates both without being told which result is preferred.

Each implementation must provide:

1. A typed transactional scene-command core.
2. Stable IDs and ownership for a mesh, material, image, and scene object.
3. Apply, validate, undo, redo, serialize, and replay operations.
4. An append-only deterministic action journal with crash-safe recovery.
5. A tiled RGBA image with explicit CPU/GPU ownership and dirty-region
   tracking.
6. Zero-copy array access from Python where technically possible; every copy
   elsewhere must be measured and documented.
7. A minimal headless CLI that accepts structured commands and emits structured
   state, diagnostics, and errors. It must not require GUI automation.
8. One real C++ ecosystem integration, initially OpenSubdiv. The wrapper must
   be deep enough to exercise object lifetime, callbacks, errors, and bulk
   geometry transfer rather than merely report a library version.
9. Equivalent unit, property, fuzz, concurrency, recovery, and integration
   tests using identical fixtures.

The slice deliberately excludes a GUI and full renderer. If the first result
is inconclusive, phase two adds the smallest useful Cycles session and repeats
the measurements before committing to a language.

## C++ implementation constraints

- C++23, CMake, RAII, value types, and explicit ownership.
- No owning raw pointers and no undocumented shared ownership.
- Python bindings through nanobind.
- AddressSanitizer and UndefinedBehaviorSanitizer on every relevant CI run.
- ThreadSanitizer in a separate supported configuration.
- Static analysis and warnings-as-errors for project-owned code.
- Fuzz transaction decoding, journal recovery, and mesh/image inputs.

## Rust implementation constraints

- Stable Rust unless a documented requirement proves otherwise.
- Unsafe code isolated into named boundary modules and justified per block.
- A deliberately narrow C ABI or audited bridge for OpenSubdiv; do not wrap
  unrelated library surface area.
- Explicit allocation, destruction, exception, string, callback, thread, and
  buffer-ownership contracts across the boundary.
- Miri where applicable, sanitizers for the native bridge, and cargo fuzz for
  transaction and recovery inputs.
- Python exposure must present the same public contract as the C++ candidate.

## Measurement protocol

Record agent and system costs, not only runtime performance:

- elapsed time to first passing implementation;
- agent turns, retries, interventions, and unresolved questions;
- project-owned lines of code, wrapper/glue lines, and build configuration;
- clean and incremental build time, binary size, and dependency footprint;
- tests written, failures discovered, sanitizer/Miri/fuzzer findings, crashes,
  and nondeterministic failures;
- CPU time, peak memory, command latency, transaction throughput, undo latency,
  mesh-transfer throughput, texture-transfer throughput, and bytes copied;
- debugging steps needed for one deliberately injected lifetime bug, callback
  failure, malformed command, interrupted journal write, and dependency API
  change;
- effort to add one unannounced command and one OpenSubdiv capability after the
  initial implementation is complete.

Use the same machine, compiler optimization level, fixture data, time budget,
agent model, reasoning effort, prompts, and acceptance tests. Preserve full
logs and failed attempts. Run each nondeterministic agent experiment more than
once if budget permits.

## Scoring

Correctness and maintainability are gates, not tradeable points. A candidate
that corrupts state, cannot recover its journal, or has an ambiguous ownership
contract fails regardless of speed.

For candidates passing those gates, compare:

- 30% extension and maintenance cost;
- 25% correctness evidence and failure containment;
- 20% C/C++ ecosystem integration cost;
- 15% runtime and memory performance;
- 10% build, packaging, and developer ergonomics.

The decision report must include raw measurements, confidence and known
unknowns. A hybrid architecture is allowed only if results identify a narrow,
stable boundary; it must not be selected merely to avoid making a decision.

## Why public model evaluations are insufficient

General coding evaluations estimate a model's broad probability of completing
bounded software tasks. They do not measure this repository's long-horizon
cost of maintaining a changing C++ graphics ecosystem, debugging cross-language
ownership, preserving zero-copy GPU/CPU resources, or repeatedly extending a
transactional DCC core.

They are useful priors when choosing agents and budgets. The bake-off is the
project-specific evaluation needed to choose the architecture.
