#include "dcc/core.hpp"

#include <algorithm>
#include <bit>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <type_traits>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#else
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>
#endif

namespace dcc {
namespace {
template <class... Ts> struct overloaded : Ts... {
    using Ts::operator()...;
};
template <class... Ts> overloaded(Ts...) -> overloaded<Ts...>;

// The sidecar is never removed: unlinking a lock file while another process
// has it open permits a third process to lock a new inode and enter the same
// critical section.  File descriptors/handles release automatically on crash.
class JournalFileLock {
  public:
    explicit JournalFileLock(const std::filesystem::path &journal) {
        auto path = journal;
        path += ".lock";
        if (!path.parent_path().empty())
            std::filesystem::create_directories(path.parent_path());
#ifndef _WIN32
        fd_ = ::open(path.string().c_str(), O_CREAT | O_RDWR, 0666);
        if (fd_ < 0)
            throw std::runtime_error("cannot open journal lock");
        while (::flock(fd_, LOCK_EX) != 0) {
            if (errno == EINTR)
                continue;
            const int saved = errno;
            ::close(fd_);
            fd_ = -1;
            errno = saved;
            throw std::runtime_error("cannot lock journal");
        }
#else
        for (;;) {
            const errno_t error =
                ::_sopen_s(&fd_, path.string().c_str(), _O_CREAT | _O_RDWR,
                           _SH_DENYRW, _S_IREAD | _S_IWRITE);
            if (error == 0)
                break;
            if (error != EACCES && error != EDEADLK)
                throw std::runtime_error("cannot open journal lock");
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
#endif
    }
    JournalFileLock(const JournalFileLock &) = delete;
    JournalFileLock &operator=(const JournalFileLock &) = delete;
    ~JournalFileLock() {
        if (fd_ < 0)
            return;
#ifndef _WIN32
        static_cast<void>(::flock(fd_, LOCK_UN));
        static_cast<void>(::close(fd_));
#else
        static_cast<void>(::_close(fd_));
#endif
    }

  private:
    int fd_{-1};
};

std::string hex(std::string_view input) {
    constexpr char digits[] = "0123456789abcdef";
    std::string out;
    out.reserve(input.size() * 2);
    for (const char value : input) {
        const auto c = static_cast<unsigned char>(value);
        out += digits[c >> 4];
        out += digits[c & 15];
    }
    return out;
}
std::string unhex(std::string_view input) {
    if (input.size() % 2)
        throw std::runtime_error("odd hex string");
    auto nibble = [](char c) -> unsigned {
        if (c >= '0' && c <= '9')
            return static_cast<unsigned>(c - '0');
        if (c >= 'a' && c <= 'f')
            return static_cast<unsigned>(c - 'a' + 10);
        throw std::runtime_error("invalid hex string");
    };
    std::string out;
    out.reserve(input.size() / 2);
    for (std::size_t i = 0; i < input.size(); i += 2)
        out +=
            static_cast<char>((nibble(input[i]) << 4) | nibble(input[i + 1]));
    return out;
}
std::vector<std::uint8_t> unhex_bytes(std::string_view input) {
    const auto decoded = unhex(input);
    return {decoded.begin(), decoded.end()};
}
std::string hex_bytes(std::span<const std::uint8_t> input) {
    return hex({reinterpret_cast<const char *>(input.data()), input.size()});
}
std::vector<std::string_view> split(std::string_view text, char separator) {
    std::vector<std::string_view> result;
    for (;;) {
        const auto at = text.find(separator);
        result.push_back(text.substr(0, at));
        if (at == std::string_view::npos)
            return result;
        text.remove_prefix(at + 1);
    }
}
std::uint64_t number(std::string_view text) {
    std::uint64_t value{};
    const auto [end, error] =
        std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size())
        throw std::runtime_error("invalid integer");
    return value;
}
std::uint32_t number32(std::string_view text) {
    const auto value = number(text);
    if (value > UINT32_MAX)
        throw std::runtime_error("integer exceeds uint32 range");
    return static_cast<std::uint32_t>(value);
}
std::uint64_t checksum(std::string_view text) {
    std::uint64_t hash = 1469598103934665603ULL;
    for (const char value : text) {
        hash ^= static_cast<unsigned char>(value);
        hash *= 1099511628211ULL;
    }
    return hash;
}
std::string optional_id(const auto &id) {
    return id ? std::to_string(id->value) : "0";
}
template <class I> std::optional<I> parse_optional(std::string_view s) {
    const auto value = number(s);
    return value ? std::optional<I>{I{value}} : std::nullopt;
}
template <class Map, class Id> bool exists(const Map &map, Id id) {
    return map.contains(id);
}
std::string bits(float value) {
    return std::to_string(std::bit_cast<std::uint32_t>(value));
}
float float_bits(std::string_view text) {
    const auto value = number(text);
    if (value > UINT32_MAX)
        throw std::runtime_error("invalid float bits");
    return std::bit_cast<float>(static_cast<std::uint32_t>(value));
}
std::string vec3(const Vec3 &v) {
    return bits(v.x) + ":" + bits(v.y) + ":" + bits(v.z);
}
Vec3 parse_vec3(std::string_view value) {
    auto p = split(value, ':');
    if (p.size() != 3)
        throw std::runtime_error("invalid vec3");
    return {float_bits(p[0]), float_bits(p[1]), float_bits(p[2])};
}
std::string transform(const Transform &v) {
    return vec3(v.translation) + ',' + vec3(v.rotation) + ',' + vec3(v.scale);
}
bool finite(const Vec3 &v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}
bool valid(const Transform &v) {
    return finite(v.translation) && finite(v.rotation) && finite(v.scale) &&
           v.scale.x != 0.0F && v.scale.y != 0.0F && v.scale.z != 0.0F;
}
bool valid(const Mesh &mesh) {
    if (mesh.vertices.empty() || mesh.indices.empty())
        return mesh.vertices.empty() && mesh.indices.empty();
    if (mesh.indices.size() % 3 != 0)
        return false;
    if (!std::ranges::all_of(mesh.vertices, [](const Vertex &v) {
            return finite(v.position) && finite(v.normal);
        }))
        return false;
    return std::ranges::all_of(mesh.indices, [&](std::uint32_t i) {
        return i < mesh.vertices.size();
    });
}
std::string geometry(const Mesh &mesh) {
    std::ostringstream out;
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        if (i)
            out << ':';
        const auto &v = mesh.vertices[i];
        out << bits(v.position.x) << '.' << bits(v.position.y) << '.'
            << bits(v.position.z) << '.' << bits(v.normal.x) << '.'
            << bits(v.normal.y) << '.' << bits(v.normal.z);
    }
    out << ',';
    for (std::size_t i = 0; i < mesh.indices.size(); ++i) {
        if (i)
            out << ':';
        out << mesh.indices[i];
    }
    return out.str();
}
void parse_geometry(std::string_view vertices, std::string_view indices,
                    Mesh &mesh) {
    if (!vertices.empty())
        for (auto encoded : split(vertices, ':')) {
            auto p = split(encoded, '.');
            if (p.size() != 6)
                throw std::runtime_error("invalid vertex");
            mesh.vertices.push_back(
                {{float_bits(p[0]), float_bits(p[1]), float_bits(p[2])},
                 {float_bits(p[3]), float_bits(p[4]), float_bits(p[5])}});
        }
    if (!indices.empty())
        for (auto encoded : split(indices, ':')) {
            auto i = number(encoded);
            if (i > UINT32_MAX)
                throw std::runtime_error("invalid index");
            mesh.indices.push_back(static_cast<std::uint32_t>(i));
        }
}
} // namespace

// The command visitor covers the existing journal schema. Its size is tracked
// as legacy debt while new functions remain subject to the readability gate.
// NOLINTNEXTLINE
Result Scene::apply_one(const Command &command, Command *inverse) {
    return std::visit(
        overloaded{
            [&](const CreateMesh &c) -> Result {
                if (!c.value.id || exists(meshes_, c.value.id) ||
                    !valid(c.value))
                    return Error{0, "mesh ID/geometry invalid or exists"};
                meshes_.emplace(c.value.id, c.value);
                if (inverse)
                    *inverse = DeleteMesh{c.value.id};
                next_id_ = std::max(next_id_, c.value.id.value + 1);
                return {};
            },
            [&](const CreateMaterial &c) -> Result {
                if (!c.value.id || exists(materials_, c.value.id))
                    return Error{0, "material ID invalid or exists"};
                materials_.emplace(c.value.id, c.value);
                if (inverse)
                    *inverse = DeleteMaterial{c.value.id};
                next_id_ = std::max(next_id_, c.value.id.value + 1);
                return {};
            },
            [&](const CreateImage &c) -> Result {
                if (!c.value.id || exists(images_, c.value.id) ||
                    !image_size_allowed(c.value.width, c.value.height))
                    return Error{0, "image ID/dimensions invalid or exists"};
                auto value = c.value;
                if (!value.pixels)
                    value.pixels.emplace(value.width, value.height);
                if (value.pixels->width() != value.width ||
                    value.pixels->height() != value.height)
                    return Error{0, "image pixel dimensions mismatch"};
                images_.emplace(value.id, std::move(value));
                if (inverse)
                    *inverse = DeleteImage{c.value.id};
                next_id_ = std::max(next_id_, c.value.id.value + 1);
                return {};
            },
            [&](const CreateObject &c) -> Result {
                if (!c.value.id || exists(objects_, c.value.id) ||
                    !valid(c.value.transform))
                    return Error{0, "object ID/transform invalid or exists"};
                if (c.value.mesh && !exists(meshes_, *c.value.mesh))
                    return Error{0, "object mesh missing"};
                if (c.value.material && !exists(materials_, *c.value.material))
                    return Error{0, "object material missing"};
                objects_.emplace(c.value.id, c.value);
                if (inverse)
                    *inverse = DeleteObject{c.value.id};
                next_id_ = std::max(next_id_, c.value.id.value + 1);
                return {};
            },
            [&](const DeleteMesh &c) -> Result {
                auto it = meshes_.find(c.id);
                if (it == meshes_.end())
                    return Error{0, "mesh missing"};
                if (std::ranges::any_of(objects_, [&](const auto &p) {
                        return p.second.mesh == c.id;
                    }))
                    return Error{0, "mesh is referenced"};
                if (inverse)
                    *inverse = CreateMesh{it->second};
                meshes_.erase(it);
                return {};
            },
            [&](const DeleteMaterial &c) -> Result {
                auto it = materials_.find(c.id);
                if (it == materials_.end())
                    return Error{0, "material missing"};
                if (std::ranges::any_of(objects_, [&](const auto &p) {
                        return p.second.material == c.id;
                    }))
                    return Error{0, "material is referenced"};
                if (inverse)
                    *inverse = CreateMaterial{it->second};
                materials_.erase(it);
                return {};
            },
            [&](const DeleteImage &c) -> Result {
                auto it = images_.find(c.id);
                if (it == images_.end())
                    return Error{0, "image missing"};
                if (inverse)
                    *inverse = CreateImage{it->second};
                images_.erase(it);
                return {};
            },
            [&](const DeleteObject &c) -> Result {
                auto it = objects_.find(c.id);
                if (it == objects_.end())
                    return Error{0, "object missing"};
                if (inverse)
                    *inverse = CreateObject{it->second};
                objects_.erase(it);
                return {};
            },
            [&](const RenameObject &c) -> Result {
                auto it = objects_.find(c.id);
                if (it == objects_.end())
                    return Error{0, "object missing"};
                if (c.name.empty())
                    return Error{0, "object name empty"};
                if (inverse)
                    *inverse = RenameObject{c.id, it->second.name};
                it->second.name = c.name;
                return {};
            },
            [&](const SetObjectMesh &c) -> Result {
                auto it = objects_.find(c.id);
                if (it == objects_.end())
                    return Error{0, "object missing"};
                if (c.mesh && !exists(meshes_, *c.mesh))
                    return Error{0, "mesh missing"};
                if (inverse)
                    *inverse = SetObjectMesh{c.id, it->second.mesh};
                it->second.mesh = c.mesh;
                return {};
            },
            [&](const SetObjectMaterial &c) -> Result {
                auto it = objects_.find(c.id);
                if (it == objects_.end())
                    return Error{0, "object missing"};
                if (c.material && !exists(materials_, *c.material))
                    return Error{0, "material missing"};
                if (inverse)
                    *inverse = SetObjectMaterial{c.id, it->second.material};
                it->second.material = c.material;
                return {};
            },
            [&](const SetObjectTransform &c) -> Result {
                auto it = objects_.find(c.id);
                if (it == objects_.end())
                    return Error{0, "object missing"};
                if (!valid(c.transform))
                    return Error{0, "object transform invalid"};
                if (inverse)
                    *inverse = SetObjectTransform{c.id, it->second.transform};
                it->second.transform = c.transform;
                return {};
            },
            [&](const WriteImageRegion &c) -> Result {
                auto it = images_.find(c.id);
                if (it == images_.end())
                    return Error{0, "image missing"};
                try {
                    auto old = it->second.pixels->read_region(c.region);
                    it->second.pixels->write_region(c.region, c.rgba);
                    if (inverse)
                        *inverse =
                            WriteImageRegion{c.id, c.region, std::move(old)};
                    return {};
                } catch (const std::exception &e) {
                    return Error{0, e.what()};
                }
            }},
        command);
}

Result Scene::validate(const Transaction &transaction) const {
    Scene candidate = *this;
    for (std::size_t i = 0; i < transaction.commands.size(); ++i)
        if (auto error =
                candidate.apply_one(transaction.commands[i], nullptr)) {
            error->command_index = i;
            return error;
        }
    return {};
}
Result Scene::apply(const Transaction &transaction) {
    if (auto error = validate(transaction))
        return error;
    for (const auto &command : transaction.commands)
        if (auto error = apply_one(command, nullptr))
            return error;
    return {};
}
std::string Scene::canonical_state() const {
    std::ostringstream out;
    for (const auto &[id, v] : meshes_)
        out << "M " << id.value << ' ' << hex(v.name) << ' ' << geometry(v)
            << '\n';
    for (const auto &[id, v] : materials_)
        out << "T " << id.value << ' ' << hex(v.name) << '\n';
    for (const auto &[id, v] : images_)
        out << "I " << id.value << ' ' << v.width << ' ' << v.height << ' '
            << hex(v.name) << '\n';
    for (const auto &[id, v] : objects_)
        out << "O " << id.value << ' ' << optional_id(v.mesh) << ' '
            << optional_id(v.material) << ' ' << hex(v.name) << ' '
            << transform(v.transform) << '\n';
    return out.str();
}

std::string serialize(const Transaction &t) {
    std::ostringstream out;
    for (std::size_t i = 0; i < t.commands.size(); ++i) {
        if (i)
            out << ';';
        std::visit(
            overloaded{
                [&](const CreateMesh &c) {
                    out << "CM," << c.value.id.value << ','
                        << hex(c.value.name) << ',' << geometry(c.value);
                },
                [&](const CreateMaterial &c) {
                    out << "CT," << c.value.id.value << ','
                        << hex(c.value.name);
                },
                [&](const CreateImage &c) {
                    out << "CI," << c.value.id.value << ',' << c.value.width
                        << ',' << c.value.height << ',' << hex(c.value.name);
                    if (c.value.pixels)
                        out << ','
                            << hex_bytes(c.value.pixels->read_region(
                                   {0, 0, c.value.width, c.value.height}));
                },
                [&](const CreateObject &c) {
                    out << "CO," << c.value.id.value << ','
                        << optional_id(c.value.mesh) << ','
                        << optional_id(c.value.material) << ','
                        << hex(c.value.name) << ','
                        << transform(c.value.transform);
                },
                [&](const DeleteMesh &c) { out << "DM," << c.id.value; },
                [&](const DeleteMaterial &c) { out << "DT," << c.id.value; },
                [&](const DeleteImage &c) { out << "DI," << c.id.value; },
                [&](const DeleteObject &c) { out << "DO," << c.id.value; },
                [&](const RenameObject &c) {
                    out << "RO," << c.id.value << ',' << hex(c.name);
                },
                [&](const SetObjectMesh &c) {
                    out << "SM," << c.id.value << ',' << optional_id(c.mesh);
                },
                [&](const SetObjectMaterial &c) {
                    out << "ST," << c.id.value << ','
                        << optional_id(c.material);
                },
                [&](const SetObjectTransform &c) {
                    out << "SX," << c.id.value << ','
                        << transform(c.transform);
                },
                [&](const WriteImageRegion &c) {
                    out << "WI," << c.id.value << ',' << c.region.x << ','
                        << c.region.y << ',' << c.region.width << ','
                        << c.region.height << ',' << hex_bytes(c.rgba);
                }},
            t.commands[i]);
    }
    return out.str();
}
// Preserve the established command decoding table while the format is stable.
// NOLINTNEXTLINE
Transaction deserialize(std::string_view text) {
    Transaction t;
    if (text.empty())
        return t;
    for (auto encoded : split(text, ';')) {
        auto p = split(encoded, ',');
        if (p.empty())
            throw std::runtime_error("empty command");
        const auto id = number(p.at(1));
        if (p[0] == "CM" && (p.size() == 3 || p.size() == 5)) {
            Mesh mesh{MeshId{id}, unhex(p[2])};
            if (p.size() == 5)
                parse_geometry(p[3], p[4], mesh);
            t.commands.emplace_back(CreateMesh{std::move(mesh)});
        } else if (p[0] == "CT" && p.size() == 3)
            t.commands.emplace_back(
                CreateMaterial{{MaterialId{id}, unhex(p[2])}});
        else if (p[0] == "CI" && (p.size() == 5 || p.size() == 6)) {
            Image image{ImageId{id}, unhex(p[4]), number32(p[2]),
                        number32(p[3])};
            // Checked before the pixels are allocated, not only when the
            // transaction is applied.
            if (!image_size_allowed(image.width, image.height))
                throw std::runtime_error("image dimensions exceed the limit");
            if (p.size() == 6) {
                image.pixels.emplace(image.width, image.height);
                image.pixels->write_region({0, 0, image.width, image.height},
                                           unhex_bytes(p[5]));
            }
            t.commands.emplace_back(CreateImage{std::move(image)});
        } else if (p[0] == "CO" && (p.size() == 5 || p.size() == 8)) {
            Object object{ObjectId{id}, unhex(p[4]),
                          parse_optional<MeshId>(p[2]),
                          parse_optional<MaterialId>(p[3])};
            if (p.size() == 8)
                object.transform = {parse_vec3(p[5]), parse_vec3(p[6]),
                                    parse_vec3(p[7])};
            t.commands.emplace_back(CreateObject{std::move(object)});
        } else if (p[0] == "WI" && p.size() == 7)
            t.commands.emplace_back(
                WriteImageRegion{ImageId{id},
                                 {number32(p[2]), number32(p[3]),
                                  number32(p[4]), number32(p[5])},
                                 unhex_bytes(p[6])});
        else if (p[0] == "DM" && p.size() == 2)
            t.commands.emplace_back(DeleteMesh{MeshId{id}});
        else if (p[0] == "DT" && p.size() == 2)
            t.commands.emplace_back(DeleteMaterial{MaterialId{id}});
        else if (p[0] == "DI" && p.size() == 2)
            t.commands.emplace_back(DeleteImage{ImageId{id}});
        else if (p[0] == "DO" && p.size() == 2)
            t.commands.emplace_back(DeleteObject{ObjectId{id}});
        else if (p[0] == "RO" && p.size() == 3)
            t.commands.emplace_back(RenameObject{ObjectId{id}, unhex(p[2])});
        else if (p[0] == "SM" && p.size() == 3)
            t.commands.emplace_back(
                SetObjectMesh{ObjectId{id}, parse_optional<MeshId>(p[2])});
        else if (p[0] == "ST" && p.size() == 3)
            t.commands.emplace_back(SetObjectMaterial{
                ObjectId{id}, parse_optional<MaterialId>(p[2])});
        else if (p[0] == "SX" && p.size() == 5)
            t.commands.emplace_back(SetObjectTransform{
                ObjectId{id},
                {parse_vec3(p[2]), parse_vec3(p[3]), parse_vec3(p[4])}});
        else
            throw std::runtime_error("unknown/malformed command");
    }
    return t;
}

struct JournalScan {
    std::vector<Transaction> transactions;
    std::uint64_t valid_bytes{};
};

JournalScan scan_journal_unlocked(const std::filesystem::path &path) {
    JournalScan scan;
    std::ifstream stream(path, std::ios::binary);
    if (!stream) {
        std::error_code error;
        if (std::filesystem::exists(path, error))
            throw std::runtime_error("cannot read journal");
        return scan;
    }
    std::string line;
    while (std::getline(stream, line)) {
        if (stream.eof())
            break;
        const auto bar = line.rfind('|');
        if (bar == std::string::npos)
            break;
        const auto payload = std::string_view(line).substr(0, bar);
        try {
            if (number(std::string_view(line).substr(bar + 1)) !=
                checksum(payload))
                break;
            scan.transactions.push_back(deserialize(payload));
        } catch (const std::exception &) {
            break;
        }
        scan.valid_bytes += static_cast<std::uint64_t>(line.size()) + 1;
    }
    if (stream.bad())
        throw std::runtime_error("cannot read journal");
    return scan;
}

void append_journal_unlocked(const std::filesystem::path &path,
                             const Transaction &transaction,
                             bool validated_tail = false) {
    const auto payload = serialize(transaction);
    const auto line = payload + '|' + std::to_string(checksum(payload)) + '\n';
    if (!path.parent_path().empty())
        std::filesystem::create_directories(path.parent_path());
    // A crash or corrupt final record must not hide every later append from
    // recovery. The caller holds the sidecar lock across scan, repair and
    // write.
    if (!validated_tail) {
        std::error_code size_error;
        const auto physical_bytes =
            std::filesystem::file_size(path, size_error);
        if (!size_error) {
            const auto valid_bytes = scan_journal_unlocked(path).valid_bytes;
            if (valid_bytes < physical_bytes)
                std::filesystem::resize_file(path, valid_bytes);
        }
    }
    std::FILE *file = nullptr;
#ifdef _WIN32
    if (::fopen_s(&file, path.string().c_str(), "ab") != 0)
        file = nullptr;
#else
    file = std::fopen(path.string().c_str(), "ab");
#endif
    if (!file)
        throw std::runtime_error("cannot open journal");
    const bool wrote =
        std::fwrite(line.data(), 1, line.size(), file) == line.size();
    const bool flushed = wrote && std::fflush(file) == 0;
#ifndef _WIN32
    const bool durable = flushed && ::fsync(::fileno(file)) == 0;
#else
    const bool durable = flushed && ::_commit(::_fileno(file)) == 0;
#endif
    const bool closed = std::fclose(file) == 0;
    if (!durable || !closed)
        throw std::runtime_error("cannot durably write journal");
}

std::vector<Transaction>
recover_journal_unlocked(const std::filesystem::path &path) {
    return scan_journal_unlocked(path).transactions;
}

std::uint64_t journal_file_size(const std::filesystem::path &path) {
    std::error_code error;
    const auto size = std::filesystem::file_size(path, error);
    return error ? 0U : static_cast<std::uint64_t>(size);
}

void Journal::append(const Transaction &transaction) {
    const JournalFileLock lock{path_};
    append_journal_unlocked(path_, transaction);
}
std::vector<Transaction> Journal::recover() const {
    const JournalFileLock lock{path_};
    return recover_journal_unlocked(path_);
}

std::vector<Transaction> Journal::follow(std::uint64_t &offset) const {
    const JournalFileLock lock{path_};
    std::vector<Transaction> result;
    std::ifstream stream(path_, std::ios::binary);
    if (!stream)
        return result;
    stream.seekg(static_cast<std::streamoff>(offset));
    if (!stream)
        return result;
    std::string line;
    while (std::getline(stream, line)) {
        // getline sets eofbit only when it stopped without consuming a
        // newline, which is exactly a record another process has not finished
        // writing.
        if (stream.eof())
            break;
        const auto bar = line.rfind('|');
        if (bar == std::string::npos)
            break;
        const auto payload = std::string_view(line).substr(0, bar);
        try {
            if (number(std::string_view(line).substr(bar + 1)) !=
                checksum(payload))
                break;
            result.push_back(deserialize(payload));
        } catch (const std::exception &) {
            break;
        }
        offset += static_cast<std::uint64_t>(line.size()) + 1;
    }
    return result;
}

History::History(Scene scene, std::optional<Journal> journal)
    : scene_(std::move(scene)), journal_(std::move(journal)) {}
Result History::prepare(const Transaction &t, Scene &candidate,
                        Transaction &inverse) const {
    if (auto e = candidate.validate(t))
        return e;
    for (std::size_t i = 0; i < t.commands.size(); ++i) {
        Command inv;
        if (auto e = candidate.apply_one(t.commands[i], &inv)) {
            e->command_index = i;
            return e;
        }
        inverse.commands.insert(inverse.commands.begin(), std::move(inv));
    }
    return {};
}
void History::refresh_journal_locked() {
    if (!journal_)
        return;
    const auto size = journal_file_size(journal_->path());
    if (size == journal_size_)
        return;
    const auto scan = scan_journal_unlocked(journal_->path());
    Scene durable;
    for (const auto &transaction : scan.transactions)
        if (auto error = durable.apply(transaction))
            throw std::runtime_error("invalid recovered transaction: " +
                                     error->message);
    if (scan.valid_bytes < size)
        std::filesystem::resize_file(journal_->path(), scan.valid_bytes);
    if (durable.canonical_state() != scene_.canonical_state()) {
        scene_ = std::move(durable);
        undo_.clear();
        redo_.clear();
    }
    journal_size_ = scan.valid_bytes;
}
Result History::commit(const Transaction &transaction) {
    std::optional<JournalFileLock> lock;
    if (journal_) {
        lock.emplace(journal_->path());
        refresh_journal_locked();
    }
    Scene candidate = scene_;
    Transaction inverse;
    if (auto error = prepare(transaction, candidate, inverse))
        return error;
    if (journal_) {
        append_journal_unlocked(journal_->path(), transaction, true);
        journal_size_ = journal_file_size(journal_->path());
    }
    scene_ = std::move(candidate);
    undo_.push_back(std::move(inverse));
    redo_.clear();
    return {};
}
Result History::adopt(const Transaction &t) {
    Scene candidate = scene_;
    Transaction inverse;
    if (auto e = prepare(t, candidate, inverse))
        return e;
    scene_ = std::move(candidate);
    undo_.push_back(std::move(inverse));
    redo_.clear();
    return {};
}
Result History::undo() {
    std::optional<JournalFileLock> lock;
    if (journal_) {
        lock.emplace(journal_->path());
        refresh_journal_locked();
    }
    if (undo_.empty())
        return Error{0, "nothing to undo"};
    auto inverse = undo_.back();
    Scene candidate = scene_;
    Transaction redo;
    if (auto error = prepare(inverse, candidate, redo))
        return error;
    if (journal_) {
        append_journal_unlocked(journal_->path(), inverse, true);
        journal_size_ = journal_file_size(journal_->path());
    }
    scene_ = std::move(candidate);
    undo_.pop_back();
    redo_.push_back(std::move(redo));
    return {};
}
Result History::redo() {
    std::optional<JournalFileLock> lock;
    if (journal_) {
        lock.emplace(journal_->path());
        refresh_journal_locked();
    }
    if (redo_.empty())
        return Error{0, "nothing to redo"};
    auto forward = redo_.back();
    Scene candidate = scene_;
    Transaction inverse;
    if (auto error = prepare(forward, candidate, inverse))
        return error;
    if (journal_) {
        append_journal_unlocked(journal_->path(), forward, true);
        journal_size_ = journal_file_size(journal_->path());
    }
    scene_ = std::move(candidate);
    redo_.pop_back();
    undo_.push_back(std::move(inverse));
    return {};
}
History History::recover(const Journal &journal) {
    const JournalFileLock lock{journal.path()};
    History history{{}, journal};
    for (const auto &transaction : recover_journal_unlocked(journal.path()))
        if (auto error = history.scene_.apply(transaction))
            throw std::runtime_error("invalid recovered transaction: " +
                                     error->message);
    history.journal_size_ = journal_file_size(journal.path());
    return history;
}

Mesh make_cube_mesh(MeshId id, std::string name) {
    Mesh mesh{id, std::move(name)};
    constexpr float h = 0.5F;
    const auto face = [&](Vec3 n, Vec3 a, Vec3 b, Vec3 c, Vec3 d) {
        const auto base = static_cast<std::uint32_t>(mesh.vertices.size());
        mesh.vertices.insert(mesh.vertices.end(),
                             {{a, n}, {b, n}, {c, n}, {d, n}});
        mesh.indices.insert(mesh.indices.end(), {base, base + 1, base + 2,
                                                 base, base + 2, base + 3});
    };
    face({0, 0, 1}, {-h, -h, h}, {h, -h, h}, {h, h, h}, {-h, h, h});
    face({0, 0, -1}, {h, -h, -h}, {-h, -h, -h}, {-h, h, -h}, {h, h, -h});
    face({1, 0, 0}, {h, -h, h}, {h, -h, -h}, {h, h, -h}, {h, h, h});
    face({-1, 0, 0}, {-h, -h, -h}, {-h, -h, h}, {-h, h, h}, {-h, h, -h});
    face({0, 1, 0}, {-h, h, h}, {h, h, h}, {h, h, -h}, {-h, h, -h});
    face({0, -1, 0}, {-h, -h, -h}, {h, -h, -h}, {h, -h, h}, {-h, -h, h});
    return mesh;
}
} // namespace dcc
