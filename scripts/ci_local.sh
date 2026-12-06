#!/usr/bin/env bash
# Runs the checks .github/workflows/ci.yml defines, on this machine.
#
#   scripts/ci_local.sh               every job
#   scripts/ci_local.sh dev style     only the named jobs
#   scripts/ci_local.sh --list        the job names
#
# Run by hand before pushing; no build runs it. Each job builds in its own
# directory under build/ci/, so later runs are incremental, and writes its
# output to build/ci/logs/<job>.log. A summary with each job's result and
# time is printed at the end; the exit status is nonzero if any job failed.
#
# Environment:
#   CI_JOBS=2         jobs run side by side (sanitizer builds need ~4 GB each);
#                     the perf job always runs last, alone
#   CI_THREADS=N      compile threads per job (default: cores / CI_JOBS)
#   FUZZ_SECONDS=60   time each fuzz target runs
#   STYLE_BASE=REV    style-check the commits since REV (default: the last
#                     commit and the working tree, as the local build does)
#
# clang-format and clang-tidy 18, the versions CI uses, are installed on
# first use into build/ci/tools with pip.

set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/build/ci"
LOGS="$OUT/logs"
ALL_JOBS=(dev release viewport asan tsan style tidy fuzz windows perf)

CI_JOBS="${CI_JOBS:-2}"
CI_THREADS="${CI_THREADS:-$(($(nproc) / CI_JOBS))}"
((CI_THREADS < 1)) && CI_THREADS=1
FUZZ_SECONDS="${FUZZ_SECONDS:-60}"

# The same switches every CI configure step passes.
COMMON=(-G Ninja -DBUILD_TESTING=ON -DFORMWRIGHT_WARNINGS_AS_ERRORS=ON
        -DFORMWRIGHT_BUILD_OPENSUBDIV=OFF -DFORMWRIGHT_LOCAL_STYLE=OFF
        -DCMAKE_EXPORT_COMPILE_COMMANDS=ON)

# WSL2 maps memory where the sanitizers want their shadow; without address
# randomization they start. Harmless elsewhere.
norand() {
    if command -v setarch >/dev/null; then
        setarch "$(uname -m)" -R "$@"
    else
        "$@"
    fi
}

# Configure, build, and optionally test one tree.
cmake_job() {
    local dir="$OUT/$1" test="$2"
    shift 2
    cmake -S "$ROOT" -B "$dir" "${COMMON[@]}" "$@" &&
        cmake --build "$dir" --parallel "$CI_THREADS" &&
        if [[ "$test" == test ]]; then
            # Frame-budget tests measure time, which the other jobs would
            # steal; the perf job runs them once the machine is quiet.
            (cd "$dir" && norand ctest --output-on-failure -j "$CI_THREADS" -LE perf)
        fi
}

clang_tools() {
    local venv="$OUT/tools"
    if [[ ! -x "$venv/bin/clang-tidy" ]]; then
        python3 -m venv "$venv" &&
            "$venv/bin/pip" install -q clang-format==18.1.8 clang-tidy==18.1.8 ||
            return 1
    fi
    export PATH="$venv/bin:$PATH"
}

job_dev() { cmake_job dev test -DCMAKE_BUILD_TYPE=Debug -DFORMWRIGHT_BUILD_VIEWPORT=OFF; }
job_release() { cmake_job release test -DCMAKE_BUILD_TYPE=Release -DFORMWRIGHT_BUILD_VIEWPORT=OFF; }
job_asan() { cmake_job asan test -DFORMWRIGHT_ENABLE_ASAN_UBSAN=ON -DFORMWRIGHT_BUILD_VIEWPORT=OFF; }
# CI builds the TSan tree without running it.
job_tsan() { cmake_job tsan build -DFORMWRIGHT_ENABLE_TSAN=ON -DFORMWRIGHT_BUILD_VIEWPORT=OFF; }

# The frame-budget tests, in the release tree, alone and after every other
# job: they time real work, so a loaded machine fails them. Debug builds skip
# them.
job_perf() {
    cmake_job release build -DCMAKE_BUILD_TYPE=Release \
        -DFORMWRIGHT_BUILD_VIEWPORT=OFF &&
        (cd "$OUT/release" && ctest --output-on-failure -L perf)
}

job_viewport() {
    cmake -S "$ROOT" -B "$OUT/viewport" "${COMMON[@]}" \
        -DCMAKE_BUILD_TYPE=Debug -DFORMWRIGHT_BUILD_VIEWPORT=ON &&
        cmake --build "$OUT/viewport" --target formwright_viewport \
            --parallel "$CI_THREADS"
}

job_style() {
    clang_tools || return 1
    cmake -S "$ROOT" -B "$OUT/style" "${COMMON[@]}" \
        -DFORMWRIGHT_BUILD_VIEWPORT=OFF || return 1
    if [[ -n "${STYLE_BASE:-}" ]]; then
        python3 "$ROOT/scripts/check_style.py" --base "$STYLE_BASE" \
            --tidy-build "$OUT/style"
    else
        python3 "$ROOT/scripts/check_style.py" --local --tidy-build "$OUT/style"
    fi
}

# The whole build with clang-tidy on every file: the slowest job.
job_tidy() {
    clang_tools || return 1
    cmake_job tidy build -DCMAKE_BUILD_TYPE=Debug \
        -DFORMWRIGHT_ENABLE_CLANG_TIDY=ON -DFORMWRIGHT_BUILD_VIEWPORT=OFF
}

job_fuzz() {
    local dir="$OUT/fuzz" target
    cmake -S "$ROOT" -B "$dir" -G Ninja -DCMAKE_C_COMPILER=clang \
        -DCMAKE_CXX_COMPILER=clang++ -DCMAKE_BUILD_TYPE=RelWithDebInfo \
        -DFORMWRIGHT_BUILD_FUZZERS=ON -DFORMWRIGHT_ENABLE_ASAN_UBSAN=ON \
        -DFORMWRIGHT_BUILD_VIEWPORT=OFF -DFORMWRIGHT_BUILD_OPENSUBDIV=OFF \
        -DBUILD_TESTING=OFF -DFORMWRIGHT_LOCAL_STYLE=OFF &&
        cmake --build "$dir" --parallel "$CI_THREADS" --target \
            formwright_fuzz_codec formwright_fuzz_gltf formwright_fuzz_obj ||
        return 1
    for target in codec gltf obj; do
        # A fresh copy each run: libFuzzer adds to the corpus it is given.
        rm -rf "$dir/corpus/$target"
        mkdir -p "$dir/corpus/$target"
        cp -r "$ROOT/tests/fuzz_corpus/$target/." "$dir/corpus/$target/"
        norand "$dir/formwright_fuzz_$target" -max_total_time="$FUZZ_SECONDS" \
            -max_len=65536 -artifact_prefix="$dir/" "$dir/corpus/$target" ||
            return 1
    done
}

# The Windows job, through the native build script the release uses.
job_windows() {
    if ! command -v powershell.exe >/dev/null; then
        echo "powershell.exe not found: the Windows job needs WSL on Windows"
        return 1
    fi
    powershell.exe -NoProfile -ExecutionPolicy Bypass \
        -File "$(wslpath -w "$ROOT/scripts/build_windows_native.ps1")" -SkipPerf
}

if [[ "${1:-}" == --list ]]; then
    printf '%s\n' "${ALL_JOBS[@]}"
    exit 0
fi
JOBS=("$@")
((${#JOBS[@]})) || JOBS=("${ALL_JOBS[@]}")
for job in "${JOBS[@]}"; do
    if ! declare -F "job_$job" >/dev/null; then
        echo "unknown job '$job'; one of: ${ALL_JOBS[*]}" >&2
        exit 2
    fi
done

mkdir -p "$LOGS"
declare -A PID_JOB START RESULT ELAPSED
running=0

finish_one() {
    local pid status
    wait -n -p pid
    status=$?
    local job="${PID_JOB[$pid]}"
    ELAPSED[$job]=$((SECONDS - START[$job]))
    if ((status == 0)); then RESULT[$job]=pass; else RESULT[$job]=FAIL; fi
    printf '  %-9s %s  (%ss)\n' "$job" "${RESULT[$job]}" "${ELAPSED[$job]}"
    running=$((running - 1))
}

echo "ci_local: ${JOBS[*]} -- $CI_JOBS at a time, $CI_THREADS threads each"
echo "ci_local: logs in ${LOGS#"$ROOT"/}/"
start_job() {
    START[$1]=$SECONDS
    "job_$1" >"$LOGS/$1.log" 2>&1 &
    PID_JOB[$!]=$1
    running=$((running + 1))
}
for job in "${JOBS[@]}"; do
    [[ "$job" == perf ]] && continue
    ((running >= CI_JOBS)) && finish_one
    start_job "$job"
done
while ((running > 0)); do finish_one; done
if [[ " ${JOBS[*]} " == *" perf "* ]]; then
    start_job perf
    finish_one
fi

failed=()
for job in "${JOBS[@]}"; do
    [[ "${RESULT[$job]}" == pass ]] || failed+=("$job")
done
echo "ci_local: ${#JOBS[@]} job(s) in ${SECONDS}s"
if ((${#failed[@]})); then
    for job in "${failed[@]}"; do
        echo "--- $job: last lines of ${LOGS#"$ROOT"/}/$job.log"
        tail -n 15 "$LOGS/$job.log"
    done
    echo "ci_local: FAILED: ${failed[*]}"
    exit 1
fi
echo "ci_local: all passed"
