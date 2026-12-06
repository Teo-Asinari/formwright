# Fuzzing

Three libFuzzer targets feed generated input to the code that reads untrusted
data:

| Target | Reads | Seed corpus |
|---|---|---|
| `formwright_fuzz_codec` | serialized transactions (journal lines, CLI commands) | `tests/fuzz_corpus/codec` |
| `formwright_fuzz_gltf` | `.gltf` / `.glb` import | `tests/fuzz_corpus/gltf` |
| `formwright_fuzz_obj` | `.obj` import | `tests/fuzz_corpus/obj` |

## Building

Clang is required. Build with the sanitizers on, or a memory fault passes
unseen:

```sh
cmake -S . -B build/fuzz -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DFORMWRIGHT_BUILD_FUZZERS=ON -DFORMWRIGHT_ENABLE_ASAN_UBSAN=ON \
  -DFORMWRIGHT_BUILD_VIEWPORT=OFF -DFORMWRIGHT_BUILD_OPENSUBDIV=OFF -DBUILD_TESTING=OFF
cmake --build build/fuzz --target formwright_fuzz_codec formwright_fuzz_gltf formwright_fuzz_obj
```

`FORMWRIGHT_BUILD_FUZZERS` also compiles `dcc_core` with
`-fsanitize=fuzzer-no-link`. Without that only the small harness is
coverage-instrumented and libFuzzer steers blind: the glTF target reached 39
edges in 800,000 runs that way, against about 6,000 in a minute with it.

Clang 14 with GCC 11's libstdc++ is known to work. Older Clang releases fail
on some C++20 range and lambda-capture forms the code avoids for that reason.

## Running

Copy a seed corpus to a scratch directory, because libFuzzer adds to the
corpus it is given:

```sh
mkdir -p /tmp/fuzz/gltf && cp tests/fuzz_corpus/gltf/* /tmp/fuzz/gltf/
build/fuzz/formwright_fuzz_gltf -max_total_time=3600 -max_len=65536 \
  -artifact_prefix=/tmp/fuzz/ /tmp/fuzz/gltf
```

On the WSL2 development machine, prefix the command with `setarch -R`, as for
every sanitizer run there. A finding is written as `crash-*`, `oom-*` or
`leak-*` under the artifact prefix; replay it by passing the file as the only
argument. Fix it, then add a regression test that feeds the same bytes to the
code under test.

## Findings

- 2026-09-28, codec: `CI,2,549269,2269,,` -- an 18-byte "create image" that
  asked for about 5 GB of pixels. Transactional images are now bounded to
  16384 pixels per side and 64 Mi pixels, checked before allocation
  (`image_size_allowed` in `dcc/core.hpp`), with a test in `test_core.cpp`.
- The glTF findings from the earlier milestone 13 campaign are listed in
  `ROADMAP.md` under "Importer fuzzing findings".
