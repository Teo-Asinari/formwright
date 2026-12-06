#pragma once
// The viewport's look, editable while it runs. theme.json in the theme folder
// (%LOCALAPPDATA%\Formwright on Windows, ~/.config/formwright elsewhere, or
// $FORMWRIGHT_THEME_DIR) is read over the defaults below and re-read whenever
// it changes; glass_card.frag there replaces the loading card's fragment
// shader the same way. theme.default.json and glass_card.default.frag are
// written beside them at every start, as references to copy from.
#include "viewport_common.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace formwright_viewport {

struct Theme {
    // The loading card (F11 shows it on demand).
    struct Loading {
        float card_width{516.F}, card_height{196.F}, radius{9.F};
        Rgb backdrop{rgb8(10, 10, 12)};
        float backdrop_image{0.F}; // 0 flat .. 1 the blurred splash
        float backdrop_blur{3.F};
        float glow{0.F};
        Rgb card{rgb8(20, 20, 22)};
        float glass{0.F}; // 0 solid card .. 1 frosted glass
        float glass_blur{4.5F};
        float glass_tint{0.04F};
        float refraction{0.F};
        float bevel{0.12F};
        float rim{0.06F};
        float shadow{0.35F};
        float shadow_offset{10.F};
        float sheen{0.015F};
        float title_size{1.05F}, text_size{0.88F};
        bool logo{true};
        Rgb bar{rgb8(247, 247, 247)};
    } loading;
    // The palette every panel, list, menu and readout draws with
    // (viewport_common.hpp), and the panels' frosting and corners.
    struct Interface {
        Rgb canvas{rgb8(10, 10, 10)}, surface{rgb8(17, 17, 17)};
        Rgb elevated{rgb8(26, 26, 26)}, highlight{rgb8(42, 42, 42)};
        Rgb zebra{rgb8(26, 26, 26)}, border{rgb8(40, 40, 40)};
        Rgb text{rgb8(225, 225, 225)}, text_secondary{rgb8(200, 200, 200)};
        Rgb muted{rgb8(135, 135, 135)}, accent{rgb8(122, 162, 247)};
        Rgb danger{rgb8(247, 148, 167)}, success{rgb8(64, 224, 92)};
        Rgb selection{rgb8(255, 64, 64)};
        float corner_scale{0.825F}, panel_dim{0.775F}, panel_opacity{1.05F};
    } panels;
    // The 3D view's grid, axes and the ink of lines drawn on surfaces.
    struct ViewportLook {
        Rgb grid_minor{rgb8(74, 74, 74)}, grid_major{rgb8(104, 104, 104)};
        float grid_spacing{16.F}; // pixels between the finest lines
        float grid_width{1.062F}, axis_width{1.F}; // line thickness, pixels
        Rgb axis_x{rgb8(247, 118, 142)}, axis_y{rgb8(158, 206, 106)};
        Rgb axis_z{rgb8(91, 140, 255)};
        Rgb overlay_ink{rgb8(16, 16, 18)};
    } viewport;
    // The readout panels (Object, Paint, Sculpt, UV Edit): sizes, stripes
    // and their sliders.
    struct Readout {
        float width{520.F}, row_height{35.8F}, label_column{122.F};
        float opacity{0.275F}, stripe{0.7F};
        float track_width{300.F}, track_height{8.025F};
        float knob_width{5.625F}, knob_height{14.6F};
        // Margins and type: where the title sits, the gap below it, the
        // text's left and right margins, the space under the last row, and
        // the rows' text size.
        float title_top{8.5F}, title_size{0.945F}, title_gap{38.1F};
        float margin_left{16.F}, margin_right{18.F}, margin_bottom{6.5F};
        float text_size{1.F};
        // The colour/value swatches on the right of the channel rows, and
        // the one beside the title showing the channel being painted.
        float swatch_width{24.F}, swatch_height{14.F}, swatch_round{2.25F};
        float swatch_inset{6.F};   // further in from the right margin
        float swatch_gap{17.F};    // between the values and the swatches
        float swatch_raise{-3.5F}; // up from the row's middle
        float swatch_dim{0.245F};  // opacity of an unarmed channel's swatch
        float title_swatch_height{15.7F};
        float armed_mark{5.4F}; // width of the accent bar on armed ones
    } readout;
    // The sculpt brush palette (B). Its size is fixed: clicks are tested
    // against it.
    struct Palette {
        float opacity{0.5F}, highlight{0.95F}, icon_size{22.F};
        // Pixels down from centred on the row's highlight; negative raises.
        float icon_nudge{0.F}, text_nudge{0.F};
    } palette;
    // The UV atlas panel (I in UV Edit).
    struct Atlas {
        float opacity{0.305F};
        Rgb ground{rgb8(10, 10, 10)};
        float ground_opacity{0.395F};
        float cut_opacity{0.975F}, boundary_opacity{0.6F};
        float picked_brighten{0.625F};
        // The panel: the docked square's share of the window width and its
        // limits, padding, corners, where it sits, the title row and the
        // footer under the square.
        float size{0.34F}, min_size{268.F}, max_size{720.F};
        float padding{12.F}, radius{8.F};
        float margin_right{16.F}, stack_gap{12.F}, large_margin{48.F};
        float header{30.F}, title_top{7.F}, title_size{1.F};
        float footer{72.F}, footer_top{8.F}, footer_spacing{20.F};
        float footer_size{0.85F}, footer_hints{1.F};
        float ground_round{0.F};
        // The lines: cut seams, open mesh edges and seams marked by hand.
        Rgb cut{rgb8(255, 255, 255)}, boundary{rgb8(255, 255, 255)};
        Rgb seam{rgb8(247, 118, 142)};
        float seam_opacity{1.F};
        float line_width{1.F}, line_soft{1.F}; // pixels
        // The 0..1 square's frame, an optional grid in it, and the picked
        // island's move/turn/scale handles.
        Rgb frame{rgb8(122, 162, 247)};
        float frame_opacity{0.5F}, frame_width{1.F};
        float grid_divisions{0.F}, grid_opacity{0.15F};
        Rgb gizmo{rgb8(122, 162, 247)};
        float gizmo_width{1.F}, gizmo_size{1.F}, gizmo_opacity{1.F};
        // How much more solid the picked island's fill is.
        float picked_fill{2.4F};
    } atlas;
    // Lights and cameras: the panel a selected one opens, and the markers
    // drawn for them in the viewport.
    struct Fixtures {
        float panel_width{280.F}, panel_top{120.F}, panel_right{20.F};
        float radius{10.F}, opacity{0.94F};
        float padding{16.F}, title_top{12.F}, title_size{1.F};
        float rows_top{44.F}, row_height{28.F}, text_size{1.F};
        float row_highlight{0.95F}, highlight_inset{8.F}, highlight_round{6.F};
        float footer{56.F}, hint_size{0.85F}, hints{1.F};
        Rgb line{rgb8(190, 190, 190)};
        float line_opacity{0.85F}, selected_opacity{1.F};
        float line_width{0.6F}, line_soft{0.9F};           // pixels each side
        float dot{3.F}, inner_ring{8.F}, outer_ring{12.F}; // pixels
        float dash{5.F}, drop_opacity{0.6F};
        float sun_rays{1.F}, direction_length{90.F}, spot_reach{110.F};
    } fixtures;
    // The object Move and Rotate gizmos (G and R). Sizes are pixels.
    struct Gizmo {
        // Each axis's colour, on its line, its ring and its sweep.
        Rgb x{rgb8(247, 118, 142)}, y{rgb8(158, 206, 106)};
        Rgb z{rgb8(91, 140, 255)};
        // Free rotation's ring, round the view axis.
        Rgb view{rgb8(220, 222, 228)};
        // The handles on a selected object (move cones, scale cubes and
        // squares, rotate arcs) wear their axis colour: scaled by
        // handle_dim at rest, and mixed handle_lift of the way to white
        // under the pointer.
        float handle_dim{0.55F}, handle_lift{0.45F};
        // The axis lines through the pivot.
        float axis_width{1.4F}, axis_opacity{0.85F};
        // Every part not chosen while an axis is: lines, rings, labels.
        float unchosen_opacity{0.2F};
        // The rotate rings and the chosen one.
        float ring_radius{100.F}, ring_width{1.6F}, chosen_width{3.F};
        float ring_soft{0.9F}, ring_opacity{1.F};
        // The swept angle: a filled wedge, its edge on the ring and the
        // start and current spokes.
        float sweep_opacity{0.22F}, spoke_width{1.4F}, spoke_opacity{0.9F};
        // The readout beside the sweep (or the move's end).
        Rgb label{rgb8(240, 241, 245)};
        float label_size{0.95F}, label_gap{18.F}, label_backing{0.6F};
        // Move: the line from where the object was to where it is, a tick at
        // every unit along it, and a ring left at the start.
        Rgb trail{rgb8(240, 241, 245)};
        float trail_width{2.F}, trail_opacity{0.9F};
        float tick_length{7.F}, tick_width{1.2F};
        float start_ring{6.F}, start_opacity{0.7F};
        // Scale: the bounding box in green while it grows and red while it
        // shrinks, the box it started as, and the factor at its centre.
        Rgb grow{rgb8(126, 214, 120)}, shrink{rgb8(240, 98, 110)};
        float box_width{2.F}, box_opacity{0.95F};
        float rest_width{1.F}, rest_opacity{0.45F};
        float factor_size{1.25F};
    } gizmo;
    // Liquid glass on every frosted panel (GlassLook in viewport_common.hpp).
    GlassLook glass;
    // The selection outline round selected objects.
    // The unsaved-work question asked on exit (viewport_confirm.cpp).
    struct Dialog {
        float radius{12.F}, opacity{0.5F}, backdrop{0.55F};
        float padding{26.F}, title_size{1.15F}, body_size{0.95F};
        float hint_size{0.8F};
        float button_height{34.F}, button_radius{7.F}, button_gap{10.F};
        // Pixels down from centred in the button; negative raises.
        float label_nudge{0.F};
    } dialog;
    struct Outline {
        Rgb colour{rgb8(242, 218, 144)};
        float width{2.463F}; // pixels at 900 px tall; scales with the window
        float opacity{1.F};
    } outline;
    // UV island tints, in the atlas and on the model.
    struct Islands {
        float hue_start{0.F}, hue_span{360.F}; // degrees
        float saturation{0.65F}, value{0.9F};
        float fill_opacity{0.42F};
        float shade_step{0.F}; // second and third islands darker by this
    } islands;
};

[[nodiscard]] std::string theme_to_json(const Theme &theme);
// `base` with every key `text` sets. Unknown keys are listed in `notes`, not
// fatal; malformed JSON or a wrong type throws std::invalid_argument naming
// the key.
[[nodiscard]] Theme theme_from_json(const std::string &text, Theme base,
                                    std::string &notes);

[[nodiscard]] std::filesystem::path theme_folder();

// What Lookdev's sliders edit (viewport_lookdev.cpp): every value one theme
// element reads, with the range its slider spans. A colour is three rows --
// hue, saturation, value -- so it can be steered rather than mixed.
enum class LookdevElement : int {
    loading,
    panels,
    viewport,
    readout,
    palette,
    atlas,
    glass,
    outline,
    islands,
    fixtures,
    dialog,
    gizmo,
    logo,
    count
};
// Writes the palette and panel globals in viewport_common.hpp from `theme`.
void apply_theme(const Theme &theme);
[[nodiscard]] const char *lookdev_element_name(LookdevElement) noexcept;
struct ThemeParam {
    std::string label;
    float lo, hi;
    std::function<float()> get;
    std::function<void(float)> set;
    bool toggle = false; // 0 or 1 only
    std::string help;    // one line on what it does, shown when picked
};
// Three rows -- hue, saturation, lightness -- steering one colour.
void theme_colour_params(std::vector<ThemeParam> &out,
                         const std::string &label, Rgb &c,
                         const std::string &what);
[[nodiscard]] std::vector<ThemeParam> theme_params(Theme &theme,
                                                   LookdevElement element);

// Watches a file by modification time; changed() is true once per change,
// including the file appearing or going.
class FileWatch {
  public:
    explicit FileWatch(std::filesystem::path path = {})
        : path_(std::move(path)) {}
    [[nodiscard]] const std::filesystem::path &path() const { return path_; }
    [[nodiscard]] bool changed();

  private:
    std::filesystem::path path_;
    std::optional<std::filesystem::file_time_type> seen_;
    bool first_{true};
};

} // namespace formwright_viewport
