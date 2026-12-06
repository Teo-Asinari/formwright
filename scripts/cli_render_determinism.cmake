# Renders one scene through formwright_cli several times at different thread
# counts and requires every run to produce the same file and report the same
# content hash.
#
# The expected hash is not hard-coded. Floating point rounding is a property of
# the compiler, the libm and the CPU, so a golden value would be a
# cross-platform trap; what is actually promised -- and what this checks -- is
# that one build produces one answer no matter how the work was split.
#
#   cmake -DFORMWRIGHT_CLI=<path> -DFORMWRIGHT_WORK=<dir> -P cli_render_determinism.cmake

if(NOT FORMWRIGHT_CLI OR NOT FORMWRIGHT_WORK)
  message(FATAL_ERROR "FORMWRIGHT_CLI and FORMWRIGHT_WORK are required")
endif()

file(MAKE_DIRECTORY "${FORMWRIGHT_WORK}")

# One cube, created transactionally, then rendered.
set(transaction "CM,1,43756265;CO,2,1,0,43756265")

set(reference_hash "")
set(reference_file "")
foreach(threads 1 2 3 8)
  set(output "${FORMWRIGHT_WORK}/render_t${threads}.ppm")
  file(REMOVE "${output}")
  execute_process(
    COMMAND "${FORMWRIGHT_CLI}" --command "${transaction}"
            --render "${output}" --render-width 48 --render-height 32
            --render-samples 2 --render-threads ${threads}
    OUTPUT_VARIABLE report
    RESULT_VARIABLE status)
  if(NOT status EQUAL 0)
    message(FATAL_ERROR "formwright_cli failed at ${threads} threads: ${report}")
  endif()
  if(NOT report MATCHES "\"content_hash\":\"([0-9a-f]+)\"")
    message(FATAL_ERROR "no content hash reported at ${threads} threads: ${report}")
  endif()
  set(hash "${CMAKE_MATCH_1}")
  if(NOT EXISTS "${output}")
    message(FATAL_ERROR "no image written at ${threads} threads")
  endif()
  file(SIZE "${output}" bytes)
  # P6 header plus three bytes per pixel.
  if(bytes LESS 4608)
    message(FATAL_ERROR "image at ${threads} threads is too small: ${bytes} bytes")
  endif()
  if(reference_hash STREQUAL "")
    set(reference_hash "${hash}")
    set(reference_file "${output}")
  else()
    if(NOT hash STREQUAL reference_hash)
      message(FATAL_ERROR
        "content hash changed with the thread count: ${hash} at ${threads}, "
        "${reference_hash} at 1")
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files
                    "${reference_file}" "${output}" RESULT_VARIABLE differs)
    if(NOT differs EQUAL 0)
      message(FATAL_ERROR "image bytes changed with the thread count at ${threads}")
    endif()
  endif()
endforeach()

message(STATUS "cli render is byte-identical across thread counts (${reference_hash})")
