#include "dcc/core.hpp"
#include "scratch_path.hpp"

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <stdexcept>
#include <string>
#include <system_error>

using namespace dcc;

namespace {
void require(bool value, const char *message) {
    if (!value)
        throw std::runtime_error(message);
}
std::string read_all(const std::filesystem::path &path) {
    std::ifstream stream(path, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>(stream),
                       std::istreambuf_iterator<char>()};
}
std::uint64_t file_size_or_zero(const std::filesystem::path &path) {
    std::error_code code;
    const auto size = std::filesystem::file_size(path, code);
    return code ? 0U : static_cast<std::uint64_t>(size);
}
} // namespace

int main() {
    const auto path = dcc::test::scratch_path("formwright_journal_follow");
    Journal journal{path};

    // A journal that does not exist yet yields nothing and moves no offset.
    std::uint64_t offset = 0;
    require(journal.follow(offset).empty(),
            "missing journal produced records");
    require(offset == 0, "missing journal advanced the offset");

    // Writer side: one process appending across several transactions.
    History writer{{}, journal};
    const ObjectId first{1};
    const ObjectId second{2};
    require(!writer.commit({{CreateObject{
                {first, "Alpha", std::nullopt, std::nullopt, {}}}}}),
            "create Alpha failed");

    // Follower side: no journal of its own, so nothing it adopts is written
    // back.
    History follower{};
    auto drain = [&](std::size_t expected) {
        const auto records = journal.follow(offset);
        require(records.size() == expected,
                "unexpected record count from follow");
        for (const auto &record : records)
            require(!follower.adopt(record),
                    "adopting a journalled record failed");
    };

    drain(1);
    require(offset == file_size_or_zero(path),
            "offset did not reach end of file");
    require(follower.scene().objects().size() == 1,
            "follower missed the first record");

    // An idle poll must return nothing and must not move the offset.
    const auto idle_offset = offset;
    require(journal.follow(offset).empty(), "idle follow produced records");
    require(offset == idle_offset, "idle follow advanced the offset");

    // Several appends between polls arrive together, in order.
    require(!writer.commit({{CreateObject{
                {second, "Beta", std::nullopt, std::nullopt, {}}}}}),
            "create Beta failed");
    require(!writer.commit({{RenameObject{first, "Alpha2"}}}),
            "rename Alpha failed");
    require(!writer.commit({{SetObjectTransform{
                second, Transform{{1, 2, 3}, {}, {2, 2, 2}}}}}),
            "transform Beta failed");
    drain(3);
    require(follower.scene().canonical_state() ==
                writer.scene().canonical_state(),
            "follower state diverged from the writer");
    require(offset == file_size_or_zero(path),
            "offset did not reach end of file after batch");

    // Offsets are monotonic, and an incremental replay lands where recover()
    // does.
    std::uint64_t previous = 0;
    std::uint64_t replay = 0;
    History replayer{};
    for (int poll = 0; poll < 8; ++poll) {
        for (const auto &record : journal.follow(replay))
            require(!replayer.adopt(record), "replay adopt failed");
        require(replay >= previous, "follow offset went backwards");
        previous = replay;
    }
    require(replay == offset, "full replay disagreed with incremental follow");
    require(replayer.scene().canonical_state() ==
                writer.scene().canonical_state(),
            "full replay state differs");

    // A record another process has only half written is a torn tail: ignore it
    // and leave the offset in front of it.
    const auto complete_offset = offset;
    const auto pending = serialize({{RenameObject{first, "Alpha3"}}});
    {
        std::ofstream partial(path, std::ios::app | std::ios::binary);
        partial << pending.substr(0, 4);
    }
    require(journal.follow(offset).empty(), "torn tail was interpreted");
    require(offset == complete_offset, "torn tail advanced the offset");

    // The next append repairs the torn suffix before writing a new record.
    require(!writer.commit({{RenameObject{first, "Alpha3"}}}),
            "append after torn tail failed");
    drain(1);
    require(History::recover(journal).scene().canonical_state() ==
                writer.scene().canonical_state(),
            "recovery lost a record after a torn tail");

    // A whole line whose checksum does not match is refused just as firmly.
    const auto repaired_offset = offset;
    {
        std::ofstream corrupt(path, std::ios::app | std::ios::binary);
        corrupt << pending << "|0\n";
    }
    require(journal.follow(offset).empty(), "corrupt checksum was accepted");
    require(offset == repaired_offset, "corrupt record advanced the offset");

    // Appending after a corrupt complete record must also restore a replayable
    // journal, without requiring the caller to trim the file first.
    require(!writer.commit({{RenameObject{first, "Alpha4"}}}),
            "append after corrupt checksum failed");
    drain(1);
    require(follower.scene().objects().at(first).name == "Alpha4",
            "repaired record not picked up");
    require(offset == file_size_or_zero(path),
            "offset lagged behind the completed record");
    require(History::recover(journal).scene().canonical_state() ==
                writer.scene().canonical_state(),
            "recovery lost a record after a corrupt checksum");

    // The raw Journal API uses the same repair boundary without a History
    // instance to cache the previous valid file length.
    {
        std::ofstream partial(path, std::ios::app | std::ios::binary);
        partial << "broken";
    }
    journal.append({{RenameObject{first, "Alpha5"}}});
    drain(1);
    require(follower.scene().objects().at(first).name == "Alpha5",
            "raw journal append stayed hidden behind a torn tail");
    require(History::recover(journal).scene().canonical_state() ==
                follower.scene().canonical_state(),
            "raw journal repair did not recover");

    // adopt() must leave the journal byte-identical while staying undoable.
    const auto bytes_before = read_all(path);
    History adopter = History::recover(journal);
    require(!adopter.adopt({{RenameObject{second, "Gamma"}}}), "adopt failed");
    require(read_all(path) == bytes_before, "adopt wrote to the journal");
    require(adopter.scene().objects().at(second).name == "Gamma",
            "adopt did not apply");
    require(adopter.undo_size() == 1, "adopt did not record an inverse");
    require(!adopter.undo(), "undo of an adopted transaction failed");
    require(adopter.scene().objects().at(second).name == "Beta",
            "adopt undo did not restore");
    require(!adopter.redo(), "redo of an adopted transaction failed");
    require(adopter.scene().objects().at(second).name == "Gamma",
            "adopt redo did not reapply");

    // Undo and redo of an adopted transaction DO journal, because they are new
    // authored edits; the point of adopt() is only that the adoption itself
    // does not echo a record that is already durable.
    require(read_all(path).size() > bytes_before.size(),
            "undo/redo of an adopted record wrote nothing");
    std::uint64_t echo = static_cast<std::uint64_t>(bytes_before.size());
    require(journal.follow(echo).size() == 2,
            "undo and redo were not both journalled");

    // adopt() rejects an invalid transaction and leaves the scene untouched.
    const auto guarded = adopter.scene().canonical_state();
    require(
        adopter.adopt({{RenameObject{ObjectId{9999}, "Nope"}}}).has_value(),
        "adopt accepted a transaction against a missing object");
    require(adopter.scene().canonical_state() == guarded,
            "rejected adopt mutated the scene");

    dcc::test::remove_scratch(path);
    std::cout << "journal follow tests passed\n";
}
