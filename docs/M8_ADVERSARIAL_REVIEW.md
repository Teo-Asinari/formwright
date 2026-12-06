# M8 adversarial review

Date: 2026-09-21. This review used the local Linux build and source inspection.

## Findings closed

| Boundary | Failure case | Change and evidence |
| --- | --- | --- |
| Journal writers | A later append after a torn or corrupt final record was hidden from recovery. | Scan and truncate the invalid suffix while holding the sidecar lock. `core.journal_follow` covers both `History` and direct `Journal::append`, then checks incremental follow and full recovery. |
| glTF import | An integer `byteLength` larger than `uint64_t` bypassed lexical preflight because `from_chars` overflow was ignored. | Reject overflow and malformed integer tokens before cgltf buffer loading. `io.gltf_import` covers the overflow case. |
| GPU paint session | A failed context restore left the session reporting an active context; layer growth could throw after GPU allocation. | Keep failed restores abandoned and retryable; reserve all layer owners before creating GPU resources. `paint.gpu_session_boundary` injects texture and framebuffer failures and checks cleanup. |

## Reviewed boundaries

- The viewport keeps its tile backend alive beyond SDL context teardown but
  calls `abandon_context()` before deleting that context. Keyboard ownership,
  deleted paint targets, text entry, and modal routing have focused coverage in
  `viewport.input_routing`. No further code change arose from this review.
- OBJ import bounds positions, face corners, triangles, and file bytes before
  expanding geometry. Focused `mesh.obj_io` coverage remains the importer gate.
- The OpenGL paint provider still requires a current context for every call
  and destruction; this is the contract in `gpu_paint_session.hpp`. The host
  neutral session ownership path was the locally testable failure boundary.

## Readability gate

Changed C++ files pass the 79-column and `clang-format` checks. The optional
local `clang-tidy` pass treats function size and cognitive complexity as
errors for production source. Existing oversized command and glTF traversal/
export functions have narrow `NOLINTNEXTLINE` markers at their declarations.
They are legacy debt: splitting them would change established validation and
serialization paths, so this review leaves that larger redesign to a separate
change. New functions receive the configured thresholds.

No hosted CI run is needed for this review. Native Windows, live GPU context,
tablet, and visual interaction behavior require their own platform checks.
