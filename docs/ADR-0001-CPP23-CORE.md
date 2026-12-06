# ADR 0001: C++23 engine core

- Status: accepted
- Date: 2026-09-04

## Decision

Use a C++23 core with a deliberately small Python API. Prefer native C/C++
integration for Cycles, OpenVDB, OpenSubdiv, GPU APIs, and related DCC
infrastructure.

All interfaces—including the GUI, keyboard interface, CLI, and agents—must
submit the same typed, transactional commands. GUI automation is not an
architectural control surface.

## Safety requirements

- RAII and explicit ownership; no undocumented owning raw pointers.
- Warnings as errors for project-owned code.
- AddressSanitizer and UndefinedBehaviorSanitizer configurations in CI.
- ThreadSanitizer in a separate supported configuration.
- Fuzz structured input, journal recovery, and imported asset boundaries.
- Crash-safe deterministic command journals and tested recovery.
- Unsafe render/import backends may be isolated behind process boundaries.

## Consequences

C++ reduces wrapper, copying, and build-system friction around the target DCC
ecosystem. In exchange, the project assumes an ongoing obligation to test
memory lifetime, concurrency, malformed input, and recovery aggressively.

The Rust/C++ bake-off is deferred rather than discarded. It should be reopened
only if measured C++ correctness or maintenance costs become persistent.

