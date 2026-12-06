// Proposals (docs/AGENT_DRIVEN_WORKFLOW.md, phase 4): the agent's work held
// for the user to keep or reject.
//
// `propose` writes everything the work could change to
// <project>.proposal/<id>.*: the project as it stands (a sculpt committed
// first, as a save does), the World and compositor files beside it, every
// named setting, the mode and the selection. `accept` throws that away.
// `reject` puts it all back: the sidecar files are copied back, and the
// viewport reopens the saved project -- the way opening a file always has,
// the process leaving and coming back -- knowing it as the user's own
// project, then sets the settings, selection and mode as they were. Exact
// whatever the work touched, sculpt, paint, scene or settings; undo history
// does not survive it.
//
// After a keep, what the hand changes for the next ten minutes is logged as a
// correction of it (src/viewport_contrib.cpp).
#include "viewport_agent.hpp"

#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace formwright_viewport {
namespace {

std::string proposal_id() {
    const std::time_t t = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    std::ostringstream out;
    out << std::put_time(&local, "p-%Y%m%d-%H%M%S");
    return out.str();
}

std::filesystem::path with_suffix(std::filesystem::path path,
                                  const std::string &suffix) {
    path += suffix;
    return path;
}

std::string read_text(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// The World and compositor files: beside the project, not in it.
struct Sidecar {
    const char *suffix;
    std::filesystem::path (Viewport::*path)() const;
};
constexpr Sidecar kSidecars[]{
    {".world.json", &Viewport::world_graph_path},
    {".compositor.json", &Viewport::compositor_path}};

} // namespace

std::filesystem::path Viewport::proposal_dir() const {
    auto dir = paint_project_path;
    dir.replace_extension();
    dir += ".proposal";
    return dir;
}

void Viewport::propose(const std::string &label, std::string_view by) {
    if (proposal.open)
        throw std::runtime_error("proposal \"" + proposal.label +
                                 "\" is open: accept or reject it first");
    end_sculpt_stroke();
    // A sculpt is committed to the scene first, as a save does, which ends
    // the session; it starts again on the same object at once, so the
    // agent's work goes on where it was. Like a save, that drops the mask and
    // the sculpt's undo history.
    const bool was_sculpting = sculpt_on,
               was_surface = sculpt_on && surface_mode;
    if (was_sculpting) {
        static_cast<void>(commit_sculpt_to_scene());
        sculpt_key(SDLK_y, false, false);
        if (sculpt_on && surface_mode != was_surface)
            sculpt_key(SDLK_d, false, false);
    }
    const auto dir = proposal_dir();
    std::filesystem::create_directories(dir);
    const auto id = proposal_id();
    const auto base = dir / id;
    static_cast<void>(
        write_project(with_suffix(base, ".andcc"),
                      "Proposal: keeping the state to go back to", false));
    dcc::rec::Json sidecars;
    for (const auto &s : kSidecars) {
        const auto path = (this->*s.path)();
        const bool had = std::filesystem::exists(path);
        if (had)
            std::filesystem::copy_file(
                path, with_suffix(base, s.suffix),
                std::filesystem::copy_options::overwrite_existing);
        sidecars.boolean(s.suffix, had);
    }
    dcc::rec::Json props;
    for (const auto &p : agent_props(*this))
        props.raw(p.name, p.get());
    std::vector<std::string> selected;
    for (const int i : selected_objects)
        if (i >= 0 && static_cast<std::size_t>(i) < scene.objects.size())
            selected.push_back(
                scene.objects[static_cast<std::size_t>(i)].name);
    const int object = sculpt_on          ? sculpt_object
                       : paint.painting() ? paint.object
                                          : cursor;
    std::string selected_json = "[";
    for (const auto &name : selected)
        selected_json +=
            (selected_json.size() > 1 ? "," : "") + dcc::rec::quote(name);
    const auto state =
        dcc::rec::Json()
            .str("id", id)
            .str("label", label)
            .str("project", paint_project_path.string())
            .str("mode", rec_mode())
            .str("object",
                 object >= 0 && static_cast<std::size_t>(object) <
                                    scene.objects.size()
                     ? scene.objects[static_cast<std::size_t>(object)].name
                     : std::string())
            .raw("selected", selected_json + "]")
            .boolean("unsaved", paint_unsaved || sculpt_unsaved)
            .object("sidecars", sidecars)
            .object("props", props)
            .text();
    {
        std::ofstream out(with_suffix(base, ".json"), std::ios::binary);
        out << state << '\n';
    }
    proposal = {id, label, true};
    log_contribution(by, dcc::rec::Json()
                             .str("type", "proposal")
                             .str("id", id)
                             .str("label", label)
                             .str("outcome", "open"));
    say("Proposal: " + label + "   Enter keeps it, Ctrl+Backspace rejects it");
}

void Viewport::forget_proposal_files(const std::string &id) {
    std::error_code ec;
    const auto base = proposal_dir() / id;
    for (const char *suffix :
         {".andcc", ".andcc.bak", ".json", ".world.json", ".compositor.json"})
        std::filesystem::remove(with_suffix(base, suffix), ec);
    std::filesystem::remove(proposal_dir(), ec); // only if now empty
}

void Viewport::accept_proposal(std::string_view by) {
    if (!proposal.open)
        throw std::runtime_error("no proposal is open");
    log_contribution(by, dcc::rec::Json()
                             .str("type", "proposal")
                             .str("id", proposal.id)
                             .str("label", proposal.label)
                             .str("outcome", "kept"));
    correction_of = proposal.id;
    correction_until = std::chrono::steady_clock::now() + kCorrectionWindow;
    forget_proposal_files(proposal.id);
    say("Kept: " + proposal.label);
    proposal = {};
}

void Viewport::reject_proposal(std::string_view by) {
    if (!proposal.open)
        throw std::runtime_error("no proposal is open");
    end_sculpt_stroke();
    const auto base = proposal_dir() / proposal.id;
    const auto saved = dcc::rec::parse(read_text(with_suffix(base, ".json")));
    for (const auto &s : kSidecars) {
        const auto path = (this->*s.path)();
        std::error_code ec;
        if (saved["sidecars"][s.suffix].yes())
            std::filesystem::copy_file(
                with_suffix(base, s.suffix), path,
                std::filesystem::copy_options::overwrite_existing, ec);
        else
            std::filesystem::remove(path, ec);
    }
    log_contribution(by, dcc::rec::Json()
                             .str("type", "proposal")
                             .str("id", proposal.id)
                             .str("label", proposal.label)
                             .str("outcome", "rejected"));
    say("Rejected: " + proposal.label + " -- going back");
    // Reopened as opening a file is, without the unsaved-work question: what
    // is unsaved is what is being thrown away, and the state before it is
    // what comes back.
    pending_open_path = with_suffix(base, ".andcc");
    running = false;
    proposal = {};
}

// In setup, once the project's path is known: a project opened from a
// proposal's snapshot is the user's own project, put back as it was.
void Viewport::resume_from_proposal(const std::filesystem::path &opened) {
    if (opened.parent_path().extension() != ".proposal")
        return;
    auto sidecar = opened;
    sidecar.replace_extension(".json");
    if (!std::filesystem::exists(sidecar))
        return;
    try {
        const auto saved = dcc::rec::parse(read_text(sidecar));
        paint_project_path = std::filesystem::path(saved["project"].str());
        proposal_restore = sidecar;
    } catch (const std::exception &error) {
        say_error(std::string("Cannot read the proposal to go back to: ") +
                  error.what());
    }
}

// On the first frame after a reject: the selection, the mode and every
// setting as they were when the proposal began.
void Viewport::apply_proposal_restore() {
    if (proposal_restore.empty())
        return;
    const auto sidecar = std::exchange(proposal_restore, {});
    const auto saved = dcc::rec::parse(read_text(sidecar));
    const auto index_of = [&](const std::string &name) {
        for (std::size_t i = 0; i < scene.objects.size(); ++i)
            if (scene.objects[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    if (const int object = index_of(saved["object"].str()); object >= 0)
        select_fixture(object);
    const auto &selected = saved["selected"];
    for (std::size_t i = 0; i < selected.size(); ++i)
        if (const int object = index_of(selected[i].str()); object >= 0)
            selected_objects.insert(object);
    const auto &mode = saved["mode"].str();
    if (mode == "sculpt_surface" || mode == "sculpt_voxel") {
        sculpt_key(SDLK_y, false, false);
        if (sculpt_on && surface_mode != (mode == "sculpt_surface"))
            sculpt_key(SDLK_d, false, false);
    } else if (mode == "paint") {
        dcc::ViewportCommand paint_mode{};
        paint_mode.id = dcc::ViewportCommandId::paint;
        run_palette_command(paint_mode);
    } else if (mode == "uv") {
        set_edit_mode(true);
    }
    int failed = 0;
    for (const auto &p : agent_props(*this)) {
        if (!saved["props"].has(p.name))
            continue;
        const auto &value = saved["props"][p.name];
        if (agent_json_text(dcc::rec::parse(p.get())) ==
            agent_json_text(value))
            continue;
        if (!p.set(value).empty())
            ++failed;
    }
    if (saved["unsaved"].yes()) {
        if (sculpt_on)
            sculpt_unsaved = true;
        if (paint.painting())
            paint_unsaved = true;
    }
    forget_proposal_files(saved["id"].str());
    refresh_window_title();
    say("Rejected: back to before " + saved["label"].str() +
        (failed != 0 ? " (" + std::to_string(failed) +
                           " setting(s) could not be put back)"
                     : ""));
}

} // namespace formwright_viewport
