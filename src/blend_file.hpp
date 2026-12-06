#pragma once
// A reader for Blender's .blend container, independent of Blender.
//
// A .blend is a header, then a run of blocks, each a small head (a four-byte
// code, the struct type it holds, the address it had in memory when saved,
// its length and an element count) and a payload copied straight out of
// Blender's memory. One block, DNA1, is SDNA: the name, size and member list
// of every struct type in that build of Blender. Reading fields through SDNA
// by name, instead of through compiled struct layouts, is what lets one reader
// open files from several Blender versions, as long as the fields it asks for
// keep their names.
//
// Pointers in a payload are the saved addresses. They are resolved by finding
// the block that was saved from that address. DATA blocks are only unique
// within the ID (object, mesh, material...) whose blocks they follow, so a
// lookup tries the current ID's blocks first.
//
// Files may be zstd compressed (Blender 3.0 onwards) or gzip compressed
// (earlier); both are undone before parsing. Only little-endian files are
// read, which is every file saved since Blender stopped supporting PowerPC.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace dcc::blend {

// Two-letter ID codes as they sit in a block head, e.g. id_code("OB").
[[nodiscard]] constexpr std::uint32_t block_code(char a, char b, char c = 0,
                                                 char d = 0) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(a)) |
           static_cast<std::uint32_t>(static_cast<unsigned char>(b)) << 8U |
           static_cast<std::uint32_t>(static_cast<unsigned char>(c)) << 16U |
           static_cast<std::uint32_t>(static_cast<unsigned char>(d)) << 24U;
}
inline constexpr std::uint32_t kCodeData = block_code('D', 'A', 'T', 'A');
inline constexpr std::uint32_t kCodeGlob = block_code('G', 'L', 'O', 'B');
inline constexpr std::uint32_t kCodeDna = block_code('D', 'N', 'A', '1');
inline constexpr std::uint32_t kCodeEnd = block_code('E', 'N', 'D', 'B');

struct Field {
    std::string name; // bare: "*mat[4]" is stored as "mat"
    std::string type; // "float", "Object", ...
    std::uint32_t offset{};
    std::uint32_t size{};      // whole member, all array elements
    std::uint32_t elem_size{}; // one element
    std::uint32_t count{1};    // array elements, 1 for a scalar
    bool pointer{};            // "*x" or "**x"; function pointers too
    bool is_struct{};          // an embedded struct, not a primitive
};

struct StructDef {
    std::string type;
    std::uint32_t size{};
    std::vector<Field> fields;
    [[nodiscard]] const Field *find(std::string_view name) const;
};

struct Block {
    std::uint32_t code{};
    std::uint32_t sdna{};
    std::uint64_t old{};
    std::uint64_t length{};
    std::uint64_t count{};
    std::size_t offset{}; // payload offset in BlendFile::bytes()
    std::size_t owner{};  // index of the ID (or other non-DATA) block
    [[nodiscard]] bool is_id() const {
        return code != kCodeData && (code >> 16U) == 0;
    }
};

class BlendFile;

// One struct instance inside a block payload. An empty view (no def) reads
// as zero everywhere, so absent optional data needs no special casing.
class View {
  public:
    View() = default;
    View(const BlendFile *file, const StructDef *def, const std::uint8_t *data,
         const Block *block)
        : file_(file), def_(def), data_(data), block_(block) {}

    [[nodiscard]] explicit operator bool() const { return def_ != nullptr; }
    [[nodiscard]] const StructDef *def() const { return def_; }
    [[nodiscard]] const Block *block() const { return block_; }
    [[nodiscard]] const std::uint8_t *data() const { return data_; }
    [[nodiscard]] bool has(std::string_view field) const;

    // Any primitive field read as a number, whatever its stored width, so a
    // field widened between versions still reads. Missing reads as fallback.
    [[nodiscard]] double number(std::string_view field, std::size_t index = 0,
                                double fallback = 0.0) const;
    [[nodiscard]] float f(std::string_view field, std::size_t index = 0,
                          float fallback = 0.F) const {
        return static_cast<float>(number(field, index, fallback));
    }
    [[nodiscard]] std::int64_t i(std::string_view field, std::size_t index = 0,
                                 std::int64_t fallback = 0) const {
        return static_cast<std::int64_t>(
            number(field, index, static_cast<double>(fallback)));
    }
    // A char array field, up to its first NUL.
    [[nodiscard]] std::string str(std::string_view field) const;
    // The saved address in a pointer field; 0 for null or missing.
    [[nodiscard]] std::uint64_t ptr(std::string_view field,
                                    std::size_t index = 0) const;
    // An embedded struct field.
    [[nodiscard]] View sub(std::string_view field) const;
    // The struct a pointer field points at, typed by the block it lands in.
    [[nodiscard]] View deref(std::string_view field) const;
    // The i-th element of the array block this view starts, as `def`.
    [[nodiscard]] View at(std::size_t index) const;

  private:
    const BlendFile *file_{};
    const StructDef *def_{};
    const std::uint8_t *data_{};
    const Block *block_{};
};

class BlendFile {
  public:
    // Throws std::runtime_error when the bytes are not a readable .blend.
    [[nodiscard]] static BlendFile parse(std::vector<std::uint8_t> bytes);
    [[nodiscard]] static BlendFile open(const std::filesystem::path &path);

    // 402 for Blender 4.2, 501 for 5.1.
    [[nodiscard]] int version() const { return version_; }
    [[nodiscard]] bool compressed() const { return compressed_; }
    [[nodiscard]] std::uint32_t pointer_size() const { return pointer_size_; }

    [[nodiscard]] const std::vector<Block> &blocks() const { return blocks_; }
    [[nodiscard]] const StructDef *struct_def(std::string_view type) const;
    [[nodiscard]] const StructDef *struct_of(const Block &block) const;
    [[nodiscard]] std::span<const std::uint8_t>
    payload(const Block &block) const;

    // The block saved from `address`. `scope` is the block the pointer was
    // read from; its ID's own DATA blocks win over same-address ones
    // elsewhere.
    [[nodiscard]] const Block *find(std::uint64_t address,
                                    const Block *scope) const;
    // The block's first struct, typed by its own SDNA index.
    [[nodiscard]] View view(const Block &block) const;
    // As `view`, but typed as `type`, for blocks saved untyped.
    [[nodiscard]] View view_as(const Block &block,
                               std::string_view type) const;
    // The raw payload a pointer lands in, or empty.
    [[nodiscard]] std::span<const std::uint8_t>
    bytes_at(std::uint64_t address, const Block *scope) const;
    // Walks a ListBase field: each element starts with next/prev pointers.
    [[nodiscard]] std::vector<View> list(const View &owner,
                                         std::string_view field) const;
    // Every ID block with this two-letter code, in file order.
    [[nodiscard]] std::vector<View> ids(std::uint32_t code) const;

    [[nodiscard]] std::uint64_t read_pointer(const std::uint8_t *at) const;

  private:
    void parse_blocks();
    void parse_sdna(std::span<const std::uint8_t> dna);

    std::vector<std::uint8_t> bytes_;
    std::vector<Block> blocks_;
    std::vector<StructDef> structs_;       // by struct index
    std::vector<std::int32_t> struct_for_; // SDNA struct index to structs_
    std::unordered_map<std::string, std::size_t> struct_by_type_;
    // Saved address to block index, per owning ID and file-wide.
    std::unordered_map<std::uint64_t, std::size_t> global_;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>> by_address_;
    int version_{};
    bool compressed_{};
    std::uint32_t pointer_size_{8};
    int format_{};
};

// A custom property tree (Blender's IDProperty), as add-ons store their
// data: groups of named values, arrays, and arrays of groups (what a Python
// CollectionProperty becomes). Values left at their defaults are not
// stored, so every accessor takes the fallback to use.
struct IdProperty {
    enum Type : int {
        string = 0,
        integer = 1,
        real = 2,
        array = 5,
        group = 6,
        id = 7,
        real64 = 8,
        group_array = 9,
        boolean = 10
    };
    std::string name;
    int type{};
    std::string text;
    double number{};
    std::vector<double> values;       // array
    std::vector<IdProperty> children; // group members, or group_array items

    [[nodiscard]] const IdProperty *get(std::string_view key) const;
    [[nodiscard]] double num(std::string_view key, double fallback) const;
    [[nodiscard]] std::string str(std::string_view key) const;
    [[nodiscard]] std::vector<double> vec(std::string_view key) const;
    // Items of a group_array member; empty when absent.
    [[nodiscard]] const std::vector<IdProperty> &
    items(std::string_view key) const;
};

// The top-level custom property `name` of an ID (object, material, node
// tree...), looked for in the add-on storage Blender 5 introduced and then
// in the older shared one.
[[nodiscard]] std::optional<IdProperty>
read_id_property(const BlendFile &file, const View &id_owner,
                 std::string_view name);

// Decompression, exposed for the tests.
[[nodiscard]] std::vector<std::uint8_t>
zstd_decompress(std::span<const std::uint8_t> in);
[[nodiscard]] std::vector<std::uint8_t>
gzip_decompress(std::span<const std::uint8_t> in);

} // namespace dcc::blend
