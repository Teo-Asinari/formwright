#include "blend_file.hpp"

#include "stb_image.h"
#include "zstd.h"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>

namespace dcc::blend {
namespace {

template <class T> T load(const std::uint8_t *at) {
    T value{};
    std::memcpy(&value, at, sizeof(T));
    return value;
}

// A bounds-checked cursor over the SDNA block.
class Cursor {
  public:
    explicit Cursor(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}
    template <class T> T read() {
        need(sizeof(T));
        const T value = load<T>(bytes_.data() + at_);
        at_ += sizeof(T);
        return value;
    }
    std::string string() {
        const auto *begin = bytes_.data() + at_;
        const auto *end = std::find(begin, bytes_.data() + bytes_.size(), 0);
        if (end == bytes_.data() + bytes_.size())
            throw std::runtime_error("Unterminated name in the .blend SDNA");
        std::string text(begin, end);
        at_ += text.size() + 1;
        return text;
    }
    void expect(const char (&tag)[5]) {
        need(4);
        if (std::memcmp(bytes_.data() + at_, tag, 4) != 0)
            throw std::runtime_error(std::string("The .blend SDNA lacks ") +
                                     tag);
        at_ += 4;
    }
    void align4() { at_ = (at_ + 3U) & ~std::size_t{3}; }

  private:
    void need(std::size_t n) const {
        if (at_ + n > bytes_.size())
            throw std::runtime_error("The .blend SDNA is truncated");
    }
    std::span<const std::uint8_t> bytes_;
    std::size_t at_{};
};

struct MemberName {
    std::string bare;
    std::uint32_t count{1};
    bool pointer{};
};

MemberName parse_member_name(std::string_view text) {
    MemberName out;
    std::size_t i = 0;
    while (i < text.size() && (text[i] == '*' || text[i] == '(')) {
        out.pointer = out.pointer || text[i] == '*';
        ++i;
    }
    while (i < text.size() && text[i] != '[' && text[i] != ')')
        out.bare.push_back(text[i++]);
    // "(*func)()" is one pointer, whatever follows.
    if (i < text.size() && text[i] == ')')
        return out;
    while (i < text.size() && text[i] == '[') {
        const auto close = text.find(']', i);
        if (close == std::string_view::npos)
            break;
        out.count *= static_cast<std::uint32_t>(
            std::stoul(std::string(text.substr(i + 1, close - i - 1))));
        i = close + 1;
    }
    return out;
}

bool is_primitive(std::string_view type) {
    static constexpr std::string_view kPrimitive[] = {
        "char",     "uchar",    "short",    "ushort",  "int",
        "uint",     "long",     "ulong",    "float",   "double",
        "int64_t",  "uint64_t", "int8_t",   "uint8_t", "int16_t",
        "uint16_t", "int32_t",  "uint32_t", "void",    "bool"};
    return std::find(std::begin(kPrimitive), std::end(kPrimitive), type) !=
           std::end(kPrimitive);
}

double read_primitive(std::string_view type, const std::uint8_t *at) {
    if (type == "float")
        return load<float>(at);
    if (type == "double")
        return load<double>(at);
    if (type == "char" || type == "int8_t")
        return load<std::int8_t>(at);
    if (type == "uchar" || type == "uint8_t" || type == "bool")
        return load<std::uint8_t>(at);
    if (type == "short" || type == "int16_t")
        return load<std::int16_t>(at);
    if (type == "ushort" || type == "uint16_t")
        return load<std::uint16_t>(at);
    if (type == "int" || type == "int32_t")
        return load<std::int32_t>(at);
    if (type == "uint" || type == "uint32_t")
        return load<std::uint32_t>(at);
    if (type == "int64_t" || type == "long")
        return static_cast<double>(load<std::int64_t>(at));
    if (type == "uint64_t" || type == "ulong")
        return static_cast<double>(load<std::uint64_t>(at));
    return 0.0;
}

std::vector<std::uint8_t> read_all(const std::filesystem::path &path) {
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in)
        throw std::runtime_error("Cannot open " + path.string());
    // One sized read: a .blend runs to hundreds of MB, and streambuf
    // iterators took seconds over it.
    const auto size = static_cast<std::streamoff>(in.tellg());
    if (size < 0)
        throw std::runtime_error("Cannot size " + path.string());
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    in.seekg(0);
    if (!bytes.empty() &&
        !in.read(reinterpret_cast<char *>(bytes.data()), size))
        throw std::runtime_error("Cannot read " + path.string());
    return bytes;
}

} // namespace

std::vector<std::uint8_t> zstd_decompress(std::span<const std::uint8_t> in) {
    // Blender writes independent frames plus a skippable seek table, and
    // does not always record the content size, so stream it.
    const std::unique_ptr<ZSTD_DCtx, decltype(&ZSTD_freeDCtx)> ctx(
        ZSTD_createDCtx(), ZSTD_freeDCtx);
    if (!ctx)
        throw std::runtime_error("Cannot allocate a zstd decoder");
    std::vector<std::uint8_t> out;
    std::vector<std::uint8_t> chunk(ZSTD_DStreamOutSize());
    ZSTD_inBuffer input{in.data(), in.size(), 0};
    while (input.pos < input.size) {
        ZSTD_outBuffer output{chunk.data(), chunk.size(), 0};
        const auto result = ZSTD_decompressStream(ctx.get(), &output, &input);
        if (ZSTD_isError(result))
            throw std::runtime_error(
                std::string("The .blend zstd stream is damaged: ") +
                ZSTD_getErrorName(result));
        out.insert(out.end(), chunk.begin(),
                   chunk.begin() + static_cast<std::ptrdiff_t>(output.pos));
    }
    return out;
}

std::vector<std::uint8_t> gzip_decompress(std::span<const std::uint8_t> in) {
    // RFC 1952 header: magic, method, flags, mtime, xfl, os, then optional
    // fields the flags announce. The body is raw deflate.
    if (in.size() < 18 || in[0] != 0x1F || in[1] != 0x8B || in[2] != 8)
        throw std::runtime_error("The .blend gzip header is damaged");
    const auto flags = in[3];
    std::size_t at = 10;
    if ((flags & 4U) != 0U) {
        if (at + 2 > in.size())
            throw std::runtime_error("The .blend gzip header is damaged");
        at += 2U + (in[at] | static_cast<std::size_t>(in[at + 1]) << 8U);
    }
    for (const unsigned bit : {8U, 16U})
        if ((flags & bit) != 0U) {
            while (at < in.size() && in[at] != 0)
                ++at;
            ++at;
        }
    if ((flags & 2U) != 0U)
        at += 2;
    if (at >= in.size())
        throw std::runtime_error("The .blend gzip header is damaged");
    int length = 0;
    char *raw = stbi_zlib_decode_noheader_malloc(
        reinterpret_cast<const char *>(in.data() + at),
        static_cast<int>(in.size() - at), &length);
    if (!raw)
        throw std::runtime_error("The .blend gzip stream is damaged");
    std::vector<std::uint8_t> out(raw, raw + length);
    std::free(raw);
    return out;
}

const Field *StructDef::find(std::string_view name) const {
    for (const auto &field : fields)
        if (field.name == name)
            return &field;
    return nullptr;
}

bool View::has(std::string_view field) const {
    return def_ && def_->find(field);
}

double View::number(std::string_view field, std::size_t index,
                    double fallback) const {
    const Field *f = def_ ? def_->find(field) : nullptr;
    if (!f || f->pointer || f->is_struct || index >= f->count)
        return fallback;
    return read_primitive(f->type, data_ + f->offset + index * f->elem_size);
}

std::string View::str(std::string_view field) const {
    const Field *f = def_ ? def_->find(field) : nullptr;
    if (!f || f->pointer)
        return {};
    const auto *begin = reinterpret_cast<const char *>(data_ + f->offset);
    return {begin, strnlen(begin, f->size)};
}

std::uint64_t View::ptr(std::string_view field, std::size_t index) const {
    const Field *f = def_ ? def_->find(field) : nullptr;
    if (!f || !f->pointer || index >= f->count)
        return 0;
    return file_->read_pointer(data_ + f->offset + index * f->elem_size);
}

View View::sub(std::string_view field) const {
    const Field *f = def_ ? def_->find(field) : nullptr;
    if (!f || f->pointer || !f->is_struct)
        return {};
    return {file_, file_->struct_def(f->type), data_ + f->offset, block_};
}

View View::deref(std::string_view field) const {
    const Block *target = file_ ? file_->find(ptr(field), block_) : nullptr;
    if (!target)
        return {};
    const Field *f = def_->find(field);
    // Typed by the pointer when the block was saved untyped (as raw bytes).
    const auto view = file_->view(*target);
    if (view && view.def()->type != "char")
        return view;
    return file_->view_as(*target, f->type);
}

View View::at(std::size_t index) const {
    if (!def_ || !block_)
        return {};
    const auto payload = file_->payload(*block_);
    const auto start = static_cast<std::size_t>(data_ - payload.data());
    const auto offset = start + index * def_->size;
    if (offset + def_->size > payload.size())
        return {};
    return {file_, def_, payload.data() + offset, block_};
}

namespace {

IdProperty read_property(const BlendFile &file, const View &p, int depth) {
    IdProperty out;
    out.name = p.str("name");
    out.type = static_cast<int>(p.i("type"));
    const auto data = p.sub("data");
    const auto len =
        static_cast<std::size_t>(std::max<std::int64_t>(0, p.i("len")));
    // Nested far deeper than any add-on writes is a damaged file.
    if (depth > 32)
        return out;
    switch (out.type) {
    case IdProperty::string: {
        const auto bytes = file.bytes_at(data.ptr("pointer"), p.block());
        const auto *text = reinterpret_cast<const char *>(bytes.data());
        out.text = bytes.empty()
                       ? std::string{}
                       : std::string(text, strnlen(text, bytes.size()));
        break;
    }
    case IdProperty::integer:
    case IdProperty::boolean:
        out.number = static_cast<double>(data.i("val"));
        break;
    case IdProperty::real: {
        const auto bits = static_cast<std::int32_t>(data.i("val"));
        float value = 0.F;
        std::memcpy(&value, &bits, sizeof value);
        out.number = value;
        break;
    }
    case IdProperty::real64: {
        const std::int64_t bits =
            (data.i("val2") << 32) | (data.i("val") & 0xFFFFFFFFLL);
        double value = 0.0;
        std::memcpy(&value, &bits, sizeof value);
        out.number = value;
        break;
    }
    case IdProperty::array: {
        const auto bytes = file.bytes_at(data.ptr("pointer"), p.block());
        const auto subtype = p.i("subtype");
        const std::size_t size = subtype == IdProperty::real64    ? 8
                                 : subtype == IdProperty::boolean ? 1
                                                                  : 4;
        for (std::size_t k = 0; k < len && (k + 1) * size <= bytes.size();
             ++k) {
            const auto *at = bytes.data() + k * size;
            if (subtype == IdProperty::real) {
                out.values.push_back(load<float>(at));
            } else if (subtype == IdProperty::real64) {
                out.values.push_back(load<double>(at));
            } else if (subtype == IdProperty::boolean) {
                out.values.push_back(*at);
            } else {
                out.values.push_back(load<std::int32_t>(at));
            }
        }
        break;
    }
    case IdProperty::group:
        for (const auto &child : file.list(data, "group"))
            out.children.push_back(read_property(file, child, depth + 1));
        break;
    case IdProperty::group_array: {
        const Block *block = file.find(data.ptr("pointer"), p.block());
        const auto first = block ? file.view_as(*block, "IDProperty") : View{};
        for (std::size_t k = 0; first && k < len; ++k) {
            const auto item = first.at(k);
            if (!item)
                break;
            out.children.push_back(read_property(file, item, depth + 1));
        }
        break;
    }
    default:
        break;
    }
    return out;
}

} // namespace

const IdProperty *IdProperty::get(std::string_view key) const {
    for (const auto &child : children)
        if (child.name == key)
            return &child;
    return nullptr;
}

double IdProperty::num(std::string_view key, double fallback) const {
    const auto *p = get(key);
    return p && p->type != array && p->type != group ? p->number : fallback;
}

std::string IdProperty::str(std::string_view key) const {
    const auto *p = get(key);
    return p ? p->text : std::string{};
}

std::vector<double> IdProperty::vec(std::string_view key) const {
    const auto *p = get(key);
    return p ? p->values : std::vector<double>{};
}

const std::vector<IdProperty> &IdProperty::items(std::string_view key) const {
    static const std::vector<IdProperty> kNone;
    const auto *p = get(key);
    return p && p->type == group_array ? p->children : kNone;
}

std::optional<IdProperty> read_id_property(const BlendFile &file,
                                           const View &id_owner,
                                           std::string_view name) {
    const auto id = id_owner.sub("id");
    for (const auto field : {"system_properties", "properties"}) {
        const Block *block = file.find(id.ptr(field), id_owner.block());
        const auto root = block ? file.view(*block) : View{};
        if (!root)
            continue;
        for (const auto &child : file.list(root.sub("data"), "group"))
            if (child.str("name") == name)
                return read_property(file, child, 0);
    }
    return std::nullopt;
}

BlendFile BlendFile::open(const std::filesystem::path &path) {
    return parse(read_all(path));
}

BlendFile BlendFile::parse(std::vector<std::uint8_t> bytes) {
    BlendFile file;
    if (bytes.size() >= 4 && bytes[0] == 0x28 && bytes[1] == 0xB5 &&
        bytes[2] == 0x2F && bytes[3] == 0xFD) {
        bytes = zstd_decompress(bytes);
        file.compressed_ = true;
    } else if (bytes.size() >= 2 && bytes[0] == 0x1F && bytes[1] == 0x8B) {
        bytes = gzip_decompress(bytes);
        file.compressed_ = true;
    }
    file.bytes_ = std::move(bytes);
    file.parse_blocks();
    return file;
}

// NOLINTNEXTLINE(readability-function-size)
void BlendFile::parse_blocks() {
    const auto &b = bytes_;
    if (b.size() < 12 || std::memcmp(b.data(), "BLENDER", 7) != 0)
        throw std::runtime_error("Not a .blend file");
    std::size_t at = 0;
    const auto digits = [&](std::size_t from, std::size_t n) {
        int value = 0;
        for (std::size_t k = from; k < from + n; ++k) {
            if (b[k] < '0' || b[k] > '9')
                throw std::runtime_error("Unrecognised .blend header");
            value = value * 10 + (b[k] - '0');
        }
        return value;
    };
    if (b[7] == '_' || b[7] == '-') {
        // BLENDER-v402: pointer size, endianness, version.
        pointer_size_ = b[7] == '_' ? 4U : 8U;
        if (b[8] != 'v')
            throw std::runtime_error(
                "Big-endian .blend files are not supported");
        version_ = digits(9, 3);
        at = 12;
    } else {
        // BLENDER17-01v0501: header size, format version, version.
        if (b.size() < 17 || digits(7, 2) != 17 || b[9] != '-' || b[12] != 'v')
            throw std::runtime_error("Unrecognised .blend header");
        format_ = digits(10, 2);
        if (format_ != 1)
            throw std::runtime_error("Unsupported .blend format version " +
                                     std::to_string(format_));
        version_ = digits(13, 4);
        at = 17;
    }

    std::size_t owner = 0;
    std::optional<std::size_t> dna;
    while (true) {
        Block block;
        std::size_t head = 0;
        if (format_ == 1) {
            head = 32;
            if (at + head > b.size())
                break;
            block.code = load<std::uint32_t>(&b[at]);
            block.sdna = load<std::uint32_t>(&b[at + 4]);
            block.old = load<std::uint64_t>(&b[at + 8]);
            block.length = load<std::uint64_t>(&b[at + 16]);
            block.count = load<std::uint64_t>(&b[at + 24]);
        } else {
            head = 16 + pointer_size_;
            if (at + head > b.size())
                break;
            block.code = load<std::uint32_t>(&b[at]);
            block.length = load<std::uint32_t>(&b[at + 4]);
            block.old = pointer_size_ == 8 ? load<std::uint64_t>(&b[at + 8])
                                           : load<std::uint32_t>(&b[at + 8]);
            block.sdna = load<std::uint32_t>(&b[at + 8 + pointer_size_]);
            block.count = load<std::uint32_t>(&b[at + 12 + pointer_size_]);
        }
        if (block.code == kCodeEnd)
            break;
        block.offset = at + head;
        if (block.length > b.size() - block.offset)
            throw std::runtime_error("A .blend block runs past the file end");
        const auto index = blocks_.size();
        if (block.code != kCodeData)
            owner = index;
        block.owner = owner;
        if (block.code == kCodeDna)
            dna = index;
        blocks_.push_back(block);
        at = block.offset + static_cast<std::size_t>(block.length);
    }
    if (!dna)
        throw std::runtime_error("The .blend file has no SDNA block");
    parse_sdna(payload(blocks_[*dna]));
    for (std::size_t i = 0; i < blocks_.size(); ++i) {
        const auto &block = blocks_[i];
        if (block.old == 0)
            continue;
        by_address_[block.old].push_back(i);
        // ID blocks win the file-wide slot: they are what other IDs point
        // at, and they are unique.
        const auto [it, fresh] = global_.emplace(block.old, i);
        if (!fresh && block.is_id() && !blocks_[it->second].is_id())
            it->second = i;
    }
}

// NOLINTNEXTLINE(readability-function-size)
void BlendFile::parse_sdna(std::span<const std::uint8_t> dna) {
    Cursor c(dna);
    c.expect("SDNA");
    c.expect("NAME");
    std::vector<std::string> names(c.read<std::uint32_t>());
    for (auto &name : names)
        name = c.string();
    c.align4();
    c.expect("TYPE");
    std::vector<std::string> types(c.read<std::uint32_t>());
    for (auto &type : types)
        type = c.string();
    c.align4();
    c.expect("TLEN");
    std::vector<std::uint16_t> sizes(types.size());
    for (auto &size : sizes)
        size = c.read<std::uint16_t>();
    c.align4();
    c.expect("STRC");
    const auto struct_count = c.read<std::uint32_t>();
    std::vector<bool> is_struct(types.size());
    struct Raw {
        std::uint16_t type;
        std::vector<std::pair<std::uint16_t, std::uint16_t>> members;
    };
    std::vector<Raw> raw(struct_count);
    for (auto &r : raw) {
        r.type = c.read<std::uint16_t>();
        r.members.resize(c.read<std::uint16_t>());
        for (auto &[type, name] : r.members) {
            type = c.read<std::uint16_t>();
            name = c.read<std::uint16_t>();
        }
        if (r.type >= types.size())
            throw std::runtime_error("The .blend SDNA is damaged");
        is_struct[r.type] = true;
    }
    structs_.reserve(raw.size());
    for (const auto &r : raw) {
        StructDef def;
        def.type = types[r.type];
        def.size = sizes[r.type];
        std::uint32_t offset = 0;
        for (const auto &[type, name] : r.members) {
            if (type >= types.size() || name >= names.size())
                throw std::runtime_error("The .blend SDNA is damaged");
            const auto parsed = parse_member_name(names[name]);
            Field field;
            field.name = parsed.bare;
            field.type = types[type];
            field.pointer = parsed.pointer;
            field.count = parsed.count;
            field.is_struct = !parsed.pointer && is_struct[type];
            field.elem_size = parsed.pointer ? pointer_size_ : sizes[type];
            field.size = field.elem_size * field.count;
            field.offset = offset;
            offset += field.size;
            if (!field.pointer && !field.is_struct &&
                !is_primitive(field.type))
                field.is_struct = true; // an opaque type; never read as number
            def.fields.push_back(std::move(field));
        }
        struct_by_type_.emplace(def.type, structs_.size());
        structs_.push_back(std::move(def));
    }
}

const StructDef *BlendFile::struct_def(std::string_view type) const {
    const auto it = struct_by_type_.find(std::string(type));
    return it == struct_by_type_.end() ? nullptr : &structs_[it->second];
}

const StructDef *BlendFile::struct_of(const Block &block) const {
    return block.sdna < structs_.size() ? &structs_[block.sdna] : nullptr;
}

std::span<const std::uint8_t> BlendFile::payload(const Block &block) const {
    return {bytes_.data() + block.offset,
            static_cast<std::size_t>(block.length)};
}

const Block *BlendFile::find(std::uint64_t address, const Block *scope) const {
    if (address == 0)
        return nullptr;
    const auto it = by_address_.find(address);
    if (it == by_address_.end())
        return nullptr;
    if (scope)
        for (const auto index : it->second)
            if (blocks_[index].owner == scope->owner)
                return &blocks_[index];
    return &blocks_[global_.at(address)];
}

View BlendFile::view(const Block &block) const {
    const auto *def = struct_of(block);
    if (!def || def->size > block.length)
        return {};
    return {this, def, payload(block).data(), &block};
}

View BlendFile::view_as(const Block &block, std::string_view type) const {
    const auto *def = struct_def(type);
    if (!def || def->size > block.length)
        return {};
    return {this, def, payload(block).data(), &block};
}

std::span<const std::uint8_t> BlendFile::bytes_at(std::uint64_t address,
                                                  const Block *scope) const {
    const Block *block = find(address, scope);
    return block ? payload(*block) : std::span<const std::uint8_t>{};
}

std::vector<View> BlendFile::list(const View &owner,
                                  std::string_view field) const {
    std::vector<View> out;
    const auto base = owner.sub(field);
    std::uint64_t next = base ? base.ptr("first") : 0;
    const Block *scope = owner.block();
    // Bounded, so a damaged file with a cycle cannot hang the import.
    while (next != 0 && out.size() < blocks_.size()) {
        const Block *block = find(next, scope);
        if (!block)
            break;
        const auto element = view(*block);
        if (!element)
            break;
        out.push_back(element);
        next = element.ptr("next");
    }
    return out;
}

std::vector<View> BlendFile::ids(std::uint32_t code) const {
    std::vector<View> out;
    for (const auto &block : blocks_)
        if (block.code == code)
            if (const auto v = view(block))
                out.push_back(v);
    return out;
}

std::uint64_t BlendFile::read_pointer(const std::uint8_t *at) const {
    return pointer_size_ == 8 ? load<std::uint64_t>(at)
                              : load<std::uint32_t>(at);
}

} // namespace dcc::blend
