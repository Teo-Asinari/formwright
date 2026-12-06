# BUI as a reference for Blender's interface behaviour

[BUI](https://github.com/ppmpreetham/BUI) re-ports Blender's interface code
(`interface_widgets.cc` drawing, `interface_handlers.cc` interaction) as a
small C runtime. Formwright does not link it. Its `kit/` sources are a compact,
readable statement of Blender's interaction rules, and their comments name
the Blender functions each rule comes from. We read them for that purpose.

## Licence rule

BUI is GPL-3.0-or-later, because it is derived from Blender. Formwright takes
**behaviour** from it: thresholds, speeds, snapping steps, key bindings and
the order of events. It does not take **code**. Write the Formwright version
yourself, cite the Blender function a rule comes from, and do not paste or
transliterate BUI or Blender source. The same applies to data files generated
from Blender's GPL sources, such as `kit_theme_presets.c`. Leave them out
until the project decides its licence.

Reviewed: BUI `09a154c` (v0.4.1, 2026-11-06).

## Done

**R1: number fields in the workspace panels** (`dcc::NumberDrag`,
[`include/dcc/number_edit.hpp`](../include/dcc/number_edit.hpp)). From
`kit/intern/kit_widgets.c` (`number_drag_value`, `snap`, `scrub_value`,
`drag_origin`) and `kit_core.c` (`bk_value_key`, `bk_value_wheel`), which
port Blender's `ui_numedit_but_NUM`, `ui_numedit_apply_snapf` and
`ui_do_but_NUM`:

- A press becomes a drag after 3 pixels, counted from the threshold's edge,
  so the value does not jump when it is crossed.
- The value changes by one step per pixel. Shift gives a tenth of a step,
  and pressing or releasing Shift restarts from the current value. Ctrl snaps
  by the field's range: 0.1, 1 or 10, and a tenth of that with Shift. Wide
  ranges snap to 1, except angles, which snap to 10. Past a limit the drag's
  start point moves with the pointer, so dragging back responds at once.
- A click types into the field with its value selected. Ctrl+click types
  immediately. Typed text is an expression (`2*pi`, `90/4`, `sqrt(2)`), and
  Esc restores the original value.
- Over a field that is not being edited, Ctrl+C and Ctrl+V copy and paste its
  value, Minus negates it, and Ctrl+wheel steps it. Each of these is one undo
  step.

Unit test: `tests/test_number_edit.cpp` (`ui.number_edit`).

## Gaps worth taking next

Ordered by value to Formwright. File pointers are to BUI v0.4.1.

| Area | Formwright today | Reference |
| --- | --- | --- |
| Other number fields | The node editor (`drag_node_value`), the readout sliders, the fixture panel, Lookdev and Render Settings each have their own drag. The node editor maps the drag to a fraction of the range and has no Ctrl snapping. Move them onto `dcc::NumberDrag`. | `kit_widgets.c`: `slider_drag_value` for sliders. |
| Reset to default | `WorkspaceControl` and `AgentProp` carry no default value, so Backspace cannot reset a field. Only the node editor resets. | `kit_core.c`: `bk_value_key`, `vc_reset`. |
| Several fields at once | None. | `kit_widgets.c`: `multi_drag` (press, drag vertically over fields, then horizontally). `number_drag` with Alt edits every XYZ component. |
| Number-field context menu | None. | `bk_value_context_items`: Copy Value, Paste Value, Reset to Default. |
| Step arrows | None. | `number_release`, `arrow_w`: clicking the outer thirds steps the value. |
| Drag-toggle | Each switch needs its own click. | `kit_core.c`: `bk_start_drag_toggle`, `drag_toggle_apply`. |
| Text editing | Typed fields append and delete at the end only. There is no cursor, word selection or Tab to the next field. | `kit_core.c`: the `te_*` functions and `bk_edit_next`. |
| Menu search | The command palette has its own matching. | `kit/intern/blender/interface_string_search.cc` (fuzzy match with recent searches). This file is Blender's own, so read Blender's copy instead. |
| Tooltips | Delay and wrapping are per panel. | `kit_core.c`: `arm_tooltip`, `tip_wrap_len`. |
| Widget drawing | Formwright has its own flat/glass look on purpose. | `ui/intern/interface_widgets.cc`, if matching Blender's look is ever wanted. |
