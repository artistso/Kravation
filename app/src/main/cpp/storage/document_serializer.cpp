#include "storage/document_serializer.h"

#include "layers/undo_manager.h"
#include "animation/cel_store.h"

#include <miniz.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <unistd.h>
#include <utility>

#if defined(__ANDROID__)
#include <android/log.h>
#define SLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "KravationStore", __VA_ARGS__)
#else
#define SLOGE(...) ((void)0)
#endif

namespace {

namespace fs = std::filesystem;

int64_t nowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

struct TileKey {
    uint32_t layer = 0;
    int32_t tx = 0;
    int32_t ty = 0;
    bool operator==(const TileKey& o) const { return layer == o.layer && tx == o.tx && ty == o.ty; }
};

struct TileKeyHash {
    size_t operator()(const TileKey& k) const {
        size_t h = static_cast<size_t>(k.layer) * 1315423911u;
        h ^= (static_cast<size_t>(static_cast<uint32_t>(k.tx)) << 16);
        h ^= static_cast<size_t>(static_cast<uint32_t>(k.ty));
        return h;
    }
};

struct TileSlot {
    bool present = false;
    bool dirty = false;
    bool hasBytes = false;
    uint64_t revision = 0;
    std::vector<char> bytes;
};

bool atomicWrite(const fs::path& dest, const void* data, size_t size) {
    std::error_code ec;
    fs::create_directories(dest.parent_path(), ec);
    const fs::path tmp = fs::path(dest.string() + ".tmp");
    FILE* file = std::fopen(tmp.string().c_str(), "wb");
    if (file == nullptr) {
        SLOGE("tmp open failed %s", tmp.string().c_str());
        return false;
    }
    const auto* bytes = static_cast<const uint8_t*>(data);
    size_t written = 0;
    while (written < size) {
        const size_t n = std::fwrite(bytes + written, 1, size - written, file);
        if (n == 0) {
            std::fclose(file);
            fs::remove(tmp, ec);
            return false;
        }
        written += n;
    }
    if (std::fflush(file) != 0) {
        std::fclose(file);
        fs::remove(tmp, ec);
        return false;
    }
    const int fd = fileno(file);
    if (fd >= 0 && fsync(fd) != 0) {
        std::fclose(file);
        fs::remove(tmp, ec);
        return false;
    }
    if (std::fclose(file) != 0) {
        fs::remove(tmp, ec);
        return false;
    }
    fs::rename(tmp, dest, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

void purgeTmp(const fs::path& root) {
    std::error_code ec;
    if (!fs::exists(root, ec)) {
        return;
    }
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec);
    const fs::recursive_directory_iterator end;
    for (; !ec && it != end; it.increment(ec)) {
        // Animation owns its own recovery files; painting cleanup must not
        // erase unknown or interrupted animation transactions.
        if (it->path() == root / "animation") {
            it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) {
            continue;
        }
        if (it->path().extension() == ".tmp") {
            fs::remove(it->path(), ec);
        }
    }
}

std::string jsonEscape(const std::string& text) {
    std::string out;
    out.reserve(text.size() + 8);
    for (unsigned char c : text) {
        switch (c) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

struct Json {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool b = false;
    double num = 0;
    std::string str;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    const Json* field(const std::string& key) const {
        for (const auto& entry : obj) {
            if (entry.first == key) {
                return &entry.second;
            }
        }
        return nullptr;
    }
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    bool parse(Json& out) {
        skip();
        if (!value(out)) {
            return false;
        }
        skip();
        return index_ == text_.size();
    }

private:
    const std::string& text_;
    size_t index_ = 0;

    void skip() {
        while (index_ < text_.size() && std::isspace(static_cast<unsigned char>(text_[index_]))) {
            ++index_;
        }
    }

    bool value(Json& out) {
        skip();
        if (index_ >= text_.size()) {
            return false;
        }
        const char c = text_[index_];
        if (c == '{') return object(out);
        if (c == '[') return array(out);
        if (c == '"') return string(out);
        if (c == 't' || c == 'f') return boolean(out);
        if (c == 'n') return null(out);
        if (c == '-' || (c >= '0' && c <= '9')) return number(out);
        return false;
    }

    bool object(Json& out) {
        ++index_;
        out = Json{};
        out.type = Json::Type::Object;
        skip();
        if (index_ < text_.size() && text_[index_] == '}') {
            ++index_;
            return true;
        }
        while (index_ < text_.size()) {
            skip();
            Json key;
            if (!string(key)) return false;
            skip();
            if (index_ >= text_.size() || text_[index_] != ':') return false;
            ++index_;
            Json child;
            if (!value(child)) return false;
            out.obj.emplace_back(key.str, std::move(child));
            skip();
            if (index_ < text_.size() && text_[index_] == ',') {
                ++index_;
                continue;
            }
            if (index_ < text_.size() && text_[index_] == '}') {
                ++index_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool array(Json& out) {
        ++index_;
        out = Json{};
        out.type = Json::Type::Array;
        skip();
        if (index_ < text_.size() && text_[index_] == ']') {
            ++index_;
            return true;
        }
        while (index_ < text_.size()) {
            Json child;
            if (!value(child)) return false;
            out.arr.push_back(std::move(child));
            skip();
            if (index_ < text_.size() && text_[index_] == ',') {
                ++index_;
                continue;
            }
            if (index_ < text_.size() && text_[index_] == ']') {
                ++index_;
                return true;
            }
            return false;
        }
        return false;
    }

    bool string(Json& out) {
        if (index_ >= text_.size() || text_[index_] != '"') return false;
        ++index_;
        out = Json{};
        out.type = Json::Type::String;
        while (index_ < text_.size()) {
            char c = text_[index_++];
            if (c == '"') return true;
            if (c == '\\') {
                if (index_ >= text_.size()) return false;
                char e = text_[index_++];
                switch (e) {
                    case '"':
                    case '\\':
                    case '/': out.str.push_back(e); break;
                    case 'b': out.str.push_back('\b'); break;
                    case 'f': out.str.push_back('\f'); break;
                    case 'n': out.str.push_back('\n'); break;
                    case 'r': out.str.push_back('\r'); break;
                    case 't': out.str.push_back('\t'); break;
                    case 'u': {
                        if (index_ + 4 > text_.size()) return false;
                        int code = 0;
                        for (int i = 0; i < 4; ++i) {
                            char h = text_[index_++];
                            code <<= 4;
                            if (h >= '0' && h <= '9') code += h - '0';
                            else if (h >= 'a' && h <= 'f') code += h - 'a' + 10;
                            else if (h >= 'A' && h <= 'F') code += h - 'A' + 10;
                            else return false;
                        }
                        if (code < 0x80) {
                            out.str.push_back(static_cast<char>(code));
                        } else if (code < 0x800) {
                            out.str.push_back(static_cast<char>(0xC0 | (code >> 6)));
                            out.str.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        } else {
                            out.str.push_back(static_cast<char>(0xE0 | (code >> 12)));
                            out.str.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
                            out.str.push_back(static_cast<char>(0x80 | (code & 0x3F)));
                        }
                        break;
                    }
                    default: return false;
                }
            } else {
                out.str.push_back(c);
            }
        }
        return false;
    }

    bool boolean(Json& out) {
        if (text_.compare(index_, 4, "true") == 0) {
            index_ += 4;
            out.type = Json::Type::Bool;
            out.b = true;
            return true;
        }
        if (text_.compare(index_, 5, "false") == 0) {
            index_ += 5;
            out.type = Json::Type::Bool;
            out.b = false;
            return true;
        }
        return false;
    }

    bool null(Json& out) {
        if (text_.compare(index_, 4, "null") != 0) return false;
        index_ += 4;
        out = Json{};
        return true;
    }

    bool number(Json& out) {
        const size_t start = index_;
        if (text_[index_] == '-') ++index_;
        while (index_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[index_]))) ++index_;
        if (index_ < text_.size() && text_[index_] == '.') {
            ++index_;
            while (index_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[index_]))) ++index_;
        }
        if (index_ < text_.size() && (text_[index_] == 'e' || text_[index_] == 'E')) {
            ++index_;
            if (index_ < text_.size() && (text_[index_] == '+' || text_[index_] == '-')) ++index_;
            while (index_ < text_.size() && std::isdigit(static_cast<unsigned char>(text_[index_]))) ++index_;
        }
        if (start == index_) return false;
        out = Json{};
        out.type = Json::Type::Number;
        out.num = std::strtod(text_.c_str() + start, nullptr);
        out.str = text_.substr(start, index_ - start);
        return true;
    }
};

bool parseTileToken(const std::string& token, int32_t& tx, int32_t& ty) {
    int a = 0;
    int b = 0;
    if (std::sscanf(token.c_str(), "%d_%d", &a, &b) != 2) {
        return false;
    }
    tx = a;
    ty = b;
    return true;
}

std::string tileFileName(uint32_t layer, int32_t tx, int32_t ty) {
    char buf[96];
    std::snprintf(buf, sizeof(buf), "L%u_%d_%d.lz4", layer, tx, ty);
    return buf;
}

bool parseTileFileName(const std::string& name, uint32_t& layer, int32_t& tx, int32_t& ty) {
    // from_chars rejects overflow instead of scanf's undefined numeric overflow.
    if (name.size() < 10 || name[0] != 'L' || name.compare(name.size() - 4, 4, ".lz4") != 0) return false;
    const auto first = name.find('_', 1);
    const auto second = first == std::string::npos ? first : name.find('_', first + 1);
    if (first == std::string::npos || second == std::string::npos) return false;
    uint32_t id = 0;
    int32_t a = 0, b = 0;
    const char* begin = name.data();
    const auto read = [](const char* from, const char* to, auto& value) {
        const auto result = std::from_chars(from, to, value);
        return result.ec == std::errc{} && result.ptr == to;
    };
    if (!read(begin + 1, begin + first, id) || !read(begin + first + 1, begin + second, a) ||
        !read(begin + second + 1, begin + name.size() - 4, b) || tileFileName(id, a, b) != name) return false;
    layer = id; tx = a; ty = b;
    return true;
}

float srgbChannelToLinear(float c) {
    c = std::clamp(c, 0.f, 1.f);
    if (c <= 0.04045f) {
        return c / 12.92f;
    }
    return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

float linearChannelToSrgb(float c) {
    c = std::max(c, 0.f);
    if (c <= 0.0031308f) {
        return 12.92f * c;
    }
    return 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f;
}

uint8_t u8FromUnit(float c) {
    return static_cast<uint8_t>(std::lround(std::clamp(c, 0.f, 1.f) * 255.f));
}

bool parseHexColor(const std::string& text, float& r, float& g, float& b) {
    std::string hex = text;
    if (!hex.empty() && hex[0] == '#') {
        hex.erase(hex.begin());
    }
    if (hex.size() != 6) {
        return false;
    }
    auto nib = [](char c, int& out) {
        if (c >= '0' && c <= '9') { out = c - '0'; return true; }
        if (c >= 'a' && c <= 'f') { out = c - 'a' + 10; return true; }
        if (c >= 'A' && c <= 'F') { out = c - 'A' + 10; return true; }
        return false;
    };
    int v[6];
    for (int i = 0; i < 6; ++i) {
        if (!nib(hex[static_cast<size_t>(i)], v[i])) return false;
    }
    r = ((v[0] << 4) | v[1]) / 255.f;
    g = ((v[2] << 4) | v[3]) / 255.f;
    b = ((v[4] << 4) | v[5]) / 255.f;
    return true;
}

Premul backgroundPremul(const DocumentManifest& manifest) {
    if (manifest.backgroundColor == "#F0EDEA" || manifest.backgroundColor == "F0EDEA") {
        return {kPaperR, kPaperG, kPaperB, kPaperA};
    }
    float r = 1.f;
    float g = 1.f;
    float b = 1.f;
    if (!parseHexColor(manifest.backgroundColor, r, g, b)) {
        return {kPaperR, kPaperG, kPaperB, kPaperA};
    }
    return {srgbChannelToLinear(r), srgbChannelToLinear(g), srgbChannelToLinear(b), 1.f};
}

bool readFile(const fs::path& path, std::vector<char>& out, uint64_t maxBytes = 8ull << 20) {
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        return false;
    }
    const auto size = fs::file_size(path, ec);
    if (ec || size > maxBytes) {
        return false;
    }
    FILE* file = std::fopen(path.string().c_str(), "rb");
    if (file == nullptr) {
        return false;
    }
    out.resize(static_cast<size_t>(size));
    const size_t n = out.empty() ? 0 : std::fread(out.data(), 1, out.size(), file);
    std::fclose(file);
    if (n != out.size()) {
        out.clear();
        return false;
    }
    return true;
}

// Bounded experimental interchange: avoids buffering whole archives, but does
// not yet claim long-animation scale. Limits apply on both export and import.
constexpr uint64_t kArchiveLimit = 512ull << 20;
constexpr size_t kArchiveEntries = 100000;

bool animationBlobName(const std::string& name) {
    constexpr const char* prefix = "animation/blobs/";
    if (name.rfind(prefix, 0) != 0 || name.size() <= 20 || name.substr(name.size() - 4) != ".lz4") return false;
    const auto digits = name.substr(16, name.size() - 20);
    if (digits.empty() || digits.size() > 20 || digits[0] == '0') return false;
    uint64_t id = 0;
    for (char c : digits) {
        if (c < '0' || c > '9' || id > (UINT64_MAX - static_cast<unsigned>(c - '0')) / 10) return false;
        id = id * 10 + static_cast<unsigned>(c - '0');
    }
    return id != 0;
}

bool zipEntryAllowed(const std::string& name) {
    if (name == "manifest.json" || name == "thumbnail.webp" || name == "animation/index.bin" || animationBlobName(name)) return true;
    if (name.rfind("tiles/", 0) != 0) return false;
    uint32_t layer = 0;
    int32_t tx = 0, ty = 0;
    return parseTileFileName(name.substr(6), layer, tx, ty);
}

bool zipDirectoryAllowed(const std::string& name) {
    return name == "tiles/" || name == "animation/" || name == "animation/blobs/";
}

bool pathExists(const fs::path& p, bool& exists) {
    std::error_code ec;
    const auto status = fs::symlink_status(p, ec);
    if (ec && ec != std::errc::no_such_file_or_directory) return false;
    exists = status.type() != fs::file_type::not_found;
    return true;
}

bool regularNoSymlink(const fs::path& p) {
    std::error_code ec;
    return fs::symlink_status(p, ec).type() == fs::file_type::regular && !ec;
}

// Unknown animation files may contain recovery data or a future schema. Refuse
// export instead of dropping them. Canonical, unreferenced blobs are preserved.
bool animationFiles(const fs::path& root, std::vector<std::string>& files, const DocumentManifest& manifest) {
    animation::ProjectIndex index;
    if (!animation::loadCelProject(root, index) || index.width != manifest.width || index.height != manifest.height) return false;
    std::error_code ec;
    if (fs::symlink_status(root / "animation", ec).type() != fs::file_type::directory || ec) return false;
    fs::recursive_directory_iterator it(root / "animation", ec), end;
    for (; !ec && it != end; it.increment(ec)) {
        const auto status = it->symlink_status(ec);
        if (ec) return false;
        const std::string name = it->path().lexically_relative(root).generic_string();
        if (status.type() == fs::file_type::directory) {
            if (name != "animation/blobs") return false;
        } else if (status.type() == fs::file_type::regular) {
            if (name != "animation/index.bin" && !animationBlobName(name)) return false;
            files.push_back(name);
        } else return false;
    }
    return !ec;
}

void fillActiveTiles(DocumentManifest& manifest, const std::unordered_map<TileKey, TileSlot, TileKeyHash>& tiles) {
    for (LayerRecord& layer : manifest.layers) {
        layer.activeTiles.clear();
        for (const auto& entry : tiles) {
            if (entry.first.layer == layer.id && entry.second.present) {
                layer.activeTiles.push_back(TileCoord{entry.first.tx, entry.first.ty});
            }
        }
        std::sort(layer.activeTiles.begin(), layer.activeTiles.end(), [](const TileCoord& a, const TileCoord& b) {
            if (a.ty != b.ty) return a.ty < b.ty;
            return a.tx < b.tx;
        });
    }
}

Premul loadTilePixel(const uint8_t* raw, int localX, int localY) {
    const uint8_t* p = raw + (static_cast<size_t>(localY) * TILE_SIZE + static_cast<size_t>(localX)) * 8u;
    uint16_t h[4];
    std::memcpy(h, p, sizeof(h));
    return {halfToFloat(h[0]), halfToFloat(h[1]), halfToFloat(h[2]), halfToFloat(h[3])};
}

void storeTilePixel(std::vector<uint8_t>& tile, int localX, int localY, Premul color) {
    uint16_t h[4] = {
        floatToHalf(color.r),
        floatToHalf(color.g),
        floatToHalf(color.b),
        floatToHalf(color.a),
    };
    std::memcpy(
        tile.data() + (static_cast<size_t>(localY) * TILE_SIZE + static_cast<size_t>(localX)) * 8u,
        h,
        sizeof(h)
    );
}

} // namespace

std::string writeManifestJson(const DocumentManifest& manifest) {
    std::string out;
    out.reserve(512 + manifest.layers.size() * 160);
    out += "{\n";
    out += "  \"formatVersion\": " + std::to_string(manifest.formatVersion) + ",\n";
    out += "  \"title\": \"" + jsonEscape(manifest.title) + "\",\n";
    out += "  \"lastModifiedMs\": " + std::to_string(manifest.lastModifiedMs) + ",\n";
    out += "  \"canvas\": {\n";
    out += "    \"width\": " + std::to_string(manifest.width) + ",\n";
    out += "    \"height\": " + std::to_string(manifest.height) + ",\n";
    char dpi[64];
    std::snprintf(dpi, sizeof(dpi), "%.4f", manifest.dpi);
    out += "    \"dpi\": ";
    out += dpi;
    out += ",\n";
    out += "    \"colorProfile\": \"" + jsonEscape(manifest.colorProfile) + "\",\n";
    out += "    \"backgroundColor\": \"" + jsonEscape(manifest.backgroundColor) + "\",\n";
    out += "    \"tileSize\": " + std::to_string(manifest.tileSize) + ",\n";
    out += "    \"maxLayers\": " + std::to_string(manifest.maxLayers) + "\n";
    out += "  },\n";
    out += "  \"layers\": [\n";
    for (size_t i = 0; i < manifest.layers.size(); ++i) {
        const LayerRecord& layer = manifest.layers[i];
        char opacity[64];
        std::snprintf(opacity, sizeof(opacity), "%.6f", layer.opacity);
        out += "    {\n";
        out += "      \"id\": " + std::to_string(layer.id) + ",\n";
        out += "      \"name\": \"" + jsonEscape(layer.name) + "\",\n";
        out += "      \"opacity\": ";
        out += opacity;
        out += ",\n";
        out += "      \"blendMode\": \"" + jsonEscape(blendModeName(layer.blendMode)) + "\",\n";
        out += std::string("      \"visible\": ") + (layer.visible ? "true" : "false") + ",\n";
        out += std::string("      \"alphaLock\": ") + (layer.alphaLock ? "true" : "false") + ",\n";
        out += std::string("      \"clippingMask\": ") + (layer.clippingMask ? "true" : "false") + ",\n";
        out += "      \"maskLayerId\": ";
        if (layer.maskLayerId == kNoLayerId) {
            out += "null";
        } else {
            out += std::to_string(layer.maskLayerId);
        }
        out += ",\n";
        out += "      \"activeTiles\": [";
        for (size_t t = 0; t < layer.activeTiles.size(); ++t) {
            if (t != 0) out += ", ";
            out += "\"" + std::to_string(layer.activeTiles[t].tx) + "_" + std::to_string(layer.activeTiles[t].ty) + "\"";
        }
        out += "]\n";
        out += "    }";
        if (i + 1 != manifest.layers.size()) out += ",";
        out += "\n";
    }
    out += "  ]\n";
    out += "}\n";
    return out;
}

bool parseManifestJson(const std::string& json, DocumentManifest& out) {
    JsonParser parser(json);
    Json root;
    if (!parser.parse(root) || root.type != Json::Type::Object) {
        return false;
    }
    DocumentManifest manifest;
    if (const Json* version = root.field("formatVersion")) {
        if (version->type != Json::Type::Number || static_cast<int>(version->num) != 1) {
            return false;
        }
        manifest.formatVersion = 1;
    } else {
        return false;
    }
    if (const Json* title = root.field("title"); title && title->type == Json::Type::String) {
        manifest.title = title->str;
    }
    if (const Json* modified = root.field("lastModifiedMs"); modified && modified->type == Json::Type::Number) {
        manifest.lastModifiedMs = static_cast<int64_t>(modified->num);
    }
    const Json* canvas = root.field("canvas");
    if (canvas == nullptr || canvas->type != Json::Type::Object) {
        return false;
    }
    const Json* width = canvas->field("width");
    const Json* height = canvas->field("height");
    if (width == nullptr || height == nullptr || width->type != Json::Type::Number || height->type != Json::Type::Number) {
        return false;
    }
    if (width->num < 1.0 || height->num < 1.0 || width->num > 16384.0 || height->num > 16384.0) {
        return false;
    }
    manifest.width = static_cast<uint32_t>(width->num);
    manifest.height = static_cast<uint32_t>(height->num);
    if (const Json* dpi = canvas->field("dpi"); dpi && dpi->type == Json::Type::Number && dpi->num > 0.0) {
        manifest.dpi = static_cast<float>(dpi->num);
    }
    if (const Json* profile = canvas->field("colorProfile"); profile && profile->type == Json::Type::String) {
        manifest.colorProfile = profile->str;
    }
    if (const Json* bg = canvas->field("backgroundColor"); bg && bg->type == Json::Type::String) {
        manifest.backgroundColor = bg->str;
    }
    manifest.tileSize = TILE_SIZE;
    if (const Json* tiles = canvas->field("tileSize"); tiles && tiles->type == Json::Type::Number) {
        if (static_cast<uint32_t>(tiles->num) != TILE_SIZE) {
            return false;
        }
    }
    if (const Json* maxLayers = canvas->field("maxLayers"); maxLayers && maxLayers->type == Json::Type::Number) {
        manifest.maxLayers = static_cast<uint32_t>(std::max(1.0, maxLayers->num));
    }
    const Json* layers = root.field("layers");
    if (layers == nullptr || layers->type != Json::Type::Array) {
        return false;
    }
    for (const Json& item : layers->arr) {
        if (item.type != Json::Type::Object) return false;
        const Json* id = item.field("id");
        if (id == nullptr || id->type != Json::Type::Number) return false;
        LayerRecord layer;
        layer.id = static_cast<uint32_t>(id->num);
        if (const Json* name = item.field("name"); name && name->type == Json::Type::String) {
            layer.name = name->str;
        }
        if (layer.name.empty()) {
            layer.name = "Layer " + std::to_string(layer.id);
        }
        if (const Json* opacity = item.field("opacity"); opacity && opacity->type == Json::Type::Number) {
            layer.opacity = std::clamp(static_cast<float>(opacity->num), 0.f, 1.f);
        }
        if (const Json* blend = item.field("blendMode"); blend && blend->type == Json::Type::String) {
            layer.blendMode = blendModeFromName(blend->str.c_str());
        }
        if (const Json* visible = item.field("visible"); visible && visible->type == Json::Type::Bool) {
            layer.visible = visible->b;
        }
        if (const Json* lock = item.field("alphaLock"); lock && lock->type == Json::Type::Bool) {
            layer.alphaLock = lock->b;
        }
        if (const Json* clip = item.field("clippingMask"); clip && clip->type == Json::Type::Bool) {
            layer.clippingMask = clip->b;
        }
        if (const Json* mask = item.field("maskLayerId")) {
            if (mask->type == Json::Type::Number) {
                layer.maskLayerId = static_cast<uint32_t>(mask->num);
            }
        }
        if (const Json* tiles = item.field("activeTiles"); tiles && tiles->type == Json::Type::Array) {
            for (const Json& tile : tiles->arr) {
                int32_t tx = 0;
                int32_t ty = 0;
                if (tile.type == Json::Type::String && parseTileToken(tile.str, tx, ty)) {
                    layer.activeTiles.push_back(TileCoord{tx, ty});
                }
            }
        }
        manifest.layers.push_back(std::move(layer));
    }
    if (manifest.layers.empty()) {
        LayerRecord layer;
        layer.id = 1;
        layer.name = "Layer 1";
        manifest.layers.push_back(layer);
    }
    out = std::move(manifest);
    return true;
}

struct DocumentSerializer::State {
    enum class Kind { None, Put, Del, Thumb, Manifest };

    struct Work {
        Kind kind = Kind::None;
        TileKey key{};
        uint64_t revision = 0;
        std::vector<char> bytes;
        std::vector<uint8_t> thumb;
        std::string manifest;
    };

    fs::path root;
    DocumentManifest manifest;
    std::unordered_map<TileKey, TileSlot, TileKeyHash> tiles;
    bool manifestDirty = false;
    bool thumbDirty = false;
    std::vector<uint8_t> thumbnail;
    bool accept = false;
    bool stop = false;
    bool busy = false;
    bool running = false;
    bool hasFailed = false;
    bool retryRequested = false;
    Work failed;
    mutable std::mutex mu;
    std::condition_variable cv;
    std::condition_variable doneCv;
    std::thread writer;

    bool hasDirtyLocked() const {
        if (manifestDirty || thumbDirty) return true;
        for (const auto& entry : tiles) {
            if (entry.second.dirty) return true;
        }
        return false;
    }

    Work takeLocked() {
        for (auto it = tiles.begin(); it != tiles.end(); ++it) {
            if (!it->second.dirty) continue;
            Work work;
            work.key = it->first;
            work.kind = it->second.present ? Kind::Put : Kind::Del;
            work.revision = it->second.revision;
            if (it->second.present) work.bytes = it->second.bytes;
            // Keep the newest bytes available for reads until the write has
            // succeeded; a failed work item is retained separately for retry.
            it->second.dirty = false;
            return work;
        }
        if (thumbDirty) {
            Work work;
            work.kind = Kind::Thumb;
            work.thumb = thumbnail;
            thumbDirty = false;
            return work;
        }
        if (manifestDirty) {
            DocumentManifest copy = manifest;
            fillActiveTiles(copy, tiles);
            Work work;
            work.kind = Kind::Manifest;
            work.manifest = writeManifestJson(copy);
            manifestDirty = false;
            return work;
        }
        return {};
    }

    bool perform(const Work& work) {
        std::error_code ec;
        if (work.kind == Kind::Put) {
            const fs::path path = root / "tiles" / tileFileName(work.key.layer, work.key.tx, work.key.ty);
            return atomicWrite(path, work.bytes.data(), work.bytes.size());
        }
        if (work.kind == Kind::Del) {
            fs::remove(root / "tiles" / tileFileName(work.key.layer, work.key.tx, work.key.ty), ec);
            return !ec;
        }
        if (work.kind == Kind::Thumb) {
            return work.thumb.empty() || atomicWrite(root / "thumbnail.webp", work.thumb.data(), work.thumb.size());
        }
        if (work.kind == Kind::Manifest) {
            return atomicWrite(root / "manifest.json", work.manifest.data(), work.manifest.size());
        }
        return true;
    }

    void threadMain() {
        for (;;) {
            Work work;
            {
                std::unique_lock<std::mutex> lock(mu);
                cv.wait(lock, [&] { return stop || (hasFailed ? retryRequested : hasDirtyLocked()); });
                if (stop) { busy = false; doneCv.notify_all(); return; }
                if (hasFailed) {
                    work = std::move(failed);
                    hasFailed = false;
                    retryRequested = false;
                } else work = takeLocked();
                busy = true;
            }
            const bool success = perform(work);
            {
                std::lock_guard<std::mutex> lock(mu);
                if (!success) {
                    SLOGE("document journal write failed; pending work retained");
                    failed = std::move(work);
                    hasFailed = true;
                } else if (work.kind == Kind::Put || work.kind == Kind::Del) {
                    auto it = tiles.find(work.key);
                    if (it != tiles.end() && it->second.revision == work.revision && !it->second.dirty) {
                        if (work.kind == Kind::Del) tiles.erase(it);
                        else { it->second.bytes.clear(); it->second.hasBytes = false; }
                    }
                }
                busy = false;
                doneCv.notify_all();
            }
        }
    }

    void start() {
        stop = false;
        accept = true;
        running = true;
        hasFailed = false;
        retryRequested = false;
        failed = {};
        writer = std::thread([this] { threadMain(); });
    }

    // A later flush retries one retained failure once. Never spin on a full
    // disk, and never report a drained queue as durable after an I/O error.
    bool flushLockedWait() {
        std::unique_lock<std::mutex> lock(mu);
        if (hasFailed) retryRequested = true;
        cv.notify_all();
        doneCv.wait(lock, [&] {
            return !busy && !retryRequested && (hasFailed || !hasDirtyLocked());
        });
        return !hasFailed;
    }

};

DocumentSerializer::DocumentSerializer() : state_(new State()) {}

DocumentSerializer::~DocumentSerializer() {
    close();
    delete state_;
    state_ = nullptr;
}

bool DocumentSerializer::isOpen() const {
    std::lock_guard<std::mutex> lock(state_->mu);
    return state_->running;
}

std::string DocumentSerializer::directory() const {
    std::lock_guard<std::mutex> lock(state_->mu);
    return state_->root.string();
}

void DocumentSerializer::close() {
    if (state_ == nullptr) return;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        if (!state_->running) return;
        state_->accept = false;
    }
    state_->flushLockedWait();
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->stop = true;
    }
    state_->cv.notify_all();
    if (state_->writer.joinable()) {
        state_->writer.join();
    }
    std::lock_guard<std::mutex> lock(state_->mu);
    state_->running = false;
    state_->tiles.clear();
    state_->root.clear();
}

bool DocumentSerializer::open(const std::string& directory) {
    if (isOpen() && !flush()) return false;
    close();
    const fs::path root(directory);
    std::error_code ec;
    fs::create_directories(root / "tiles", ec);
    if (ec) return false;
    purgeTmp(root);
    std::vector<char> raw;
    if (!readFile(root / "manifest.json", raw)) {
        return false;
    }
    DocumentManifest manifest;
    if (!parseManifestJson(std::string(raw.begin(), raw.end()), manifest)) {
        return false;
    }
    std::unordered_map<TileKey, TileSlot, TileKeyHash> tiles;
    auto remember = [&](uint32_t layer, int32_t tx, int32_t ty) {
        bool known = false;
        for (const LayerRecord& record : manifest.layers) {
            if (record.id == layer) {
                known = true;
                break;
            }
        }
        const fs::path path = root / "tiles" / tileFileName(layer, tx, ty);
        if (!known || !fs::is_regular_file(path, ec)) {
            if (!known) {
                fs::remove(path, ec);
            }
            return;
        }
        TileSlot slot;
        slot.present = true;
        tiles[TileKey{layer, tx, ty}] = slot;
    };
    for (const LayerRecord& layer : manifest.layers) {
        for (const TileCoord& coord : layer.activeTiles) {
            remember(layer.id, coord.tx, coord.ty);
        }
    }
    fs::directory_iterator iter(root / "tiles", ec);
    const fs::directory_iterator end;
    for (; !ec && iter != end; iter.increment(ec)) {
        if (!iter->is_regular_file(ec)) continue;
        uint32_t layer = 0;
        int32_t tx = 0;
        int32_t ty = 0;
        if (!parseTileFileName(iter->path().filename().string(), layer, tx, ty)) {
            continue;
        }
        remember(layer, tx, ty);
    }
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->root = root;
        state_->manifest = std::move(manifest);
        state_->tiles = std::move(tiles);
        state_->manifestDirty = false;
        state_->thumbDirty = false;
        state_->stop = false;
    }
    state_->start();
    return true;
}

bool DocumentSerializer::create(const std::string& directory, const DocumentManifest& manifest) {
    if (isOpen() && !flush()) return false;
    close();
    const fs::path root(directory);
    std::error_code ec;
    fs::create_directories(root / "tiles", ec);
    if (ec) return false;
    purgeTmp(root);
    DocumentManifest copy = manifest;
    if (copy.layers.empty()) {
        LayerRecord layer;
        layer.id = 1;
        layer.name = "Layer 1";
        copy.layers.push_back(layer);
    }
    if (copy.lastModifiedMs == 0) {
        copy.lastModifiedMs = nowMs();
    }
    copy.formatVersion = 1;
    copy.tileSize = TILE_SIZE;
    const std::string json = writeManifestJson(copy);
    if (!atomicWrite(root / "manifest.json", json.data(), json.size())) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        state_->root = root;
        state_->manifest = std::move(copy);
        state_->tiles.clear();
        state_->manifestDirty = false;
        state_->stop = false;
    }
    state_->start();
    return true;
}

DocumentManifest DocumentSerializer::manifest() const {
    std::lock_guard<std::mutex> lock(state_->mu);
    DocumentManifest copy = state_->manifest;
    fillActiveTiles(copy, state_->tiles);
    return copy;
}

std::string DocumentSerializer::manifestJson() const {
    return writeManifestJson(manifest());
}

void DocumentSerializer::setManifestMeta(const DocumentManifest& meta) {
    std::lock_guard<std::mutex> lock(state_->mu);
    if (!state_->accept) return;
    state_->manifest.title = meta.title;
    state_->manifest.dpi = meta.dpi;
    state_->manifest.colorProfile = meta.colorProfile;
    state_->manifest.backgroundColor = meta.backgroundColor;
    state_->manifest.maxLayers = meta.maxLayers;
    state_->manifest.width = meta.width;
    state_->manifest.height = meta.height;
    state_->manifest.lastModifiedMs = nowMs();
    state_->manifestDirty = true;
    state_->cv.notify_all();
}

void DocumentSerializer::setLayers(std::vector<LayerRecord> layers) {
    std::lock_guard<std::mutex> lock(state_->mu);
    if (!state_->accept) return;
    state_->manifest.layers = std::move(layers);
    state_->manifest.lastModifiedMs = nowMs();
    state_->manifestDirty = true;
    state_->cv.notify_all();
}

void DocumentSerializer::putTileLz4(uint32_t layerId, int32_t tx, int32_t ty, std::vector<char> lz4) {
    if (lz4.empty()) {
        removeTile(layerId, tx, ty);
        return;
    }
    std::lock_guard<std::mutex> lock(state_->mu);
    if (!state_->accept) return;
    TileSlot& slot = state_->tiles[TileKey{layerId, tx, ty}];
    slot.present = true;
    ++slot.revision;
    slot.dirty = true;
    slot.hasBytes = true;
    slot.bytes = std::move(lz4);
    state_->manifest.lastModifiedMs = nowMs();
    state_->manifestDirty = true;
    state_->cv.notify_all();
}

void DocumentSerializer::removeTile(uint32_t layerId, int32_t tx, int32_t ty) {
    std::lock_guard<std::mutex> lock(state_->mu);
    if (!state_->accept) return;
    auto it = state_->tiles.find(TileKey{layerId, tx, ty});
    if (it == state_->tiles.end() || !it->second.present) {
        return;
    }
    it->second.present = false;
    ++it->second.revision;
    it->second.dirty = true;
    it->second.hasBytes = false;
    it->second.bytes.clear();
    state_->manifest.lastModifiedMs = nowMs();
    state_->manifestDirty = true;
    state_->cv.notify_all();
}

void DocumentSerializer::removeLayer(uint32_t layerId) {
    std::lock_guard<std::mutex> lock(state_->mu);
    if (!state_->accept) return;
    for (auto& entry : state_->tiles) {
        if (entry.first.layer == layerId && entry.second.present) {
            entry.second.present = false;
            ++entry.second.revision;
            entry.second.dirty = true;
            entry.second.hasBytes = false;
            entry.second.bytes.clear();
        }
    }
    auto& layers = state_->manifest.layers;
    layers.erase(std::remove_if(layers.begin(), layers.end(), [&](const LayerRecord& layer) {
        return layer.id == layerId;
    }), layers.end());
    state_->manifest.lastModifiedMs = nowMs();
    state_->manifestDirty = true;
    state_->cv.notify_all();
}

void DocumentSerializer::clearTiles() {
    std::lock_guard<std::mutex> lock(state_->mu);
    if (!state_->accept) return;
    for (auto& entry : state_->tiles) {
        if (!entry.second.present) continue;
        entry.second.present = false;
        ++entry.second.revision;
        entry.second.dirty = true;
        entry.second.hasBytes = false;
        entry.second.bytes.clear();
    }
    state_->manifest.lastModifiedMs = nowMs();
    state_->manifestDirty = true;
    state_->cv.notify_all();
}

void DocumentSerializer::setThumbnail(const uint8_t* webp, size_t size) {
    if (webp == nullptr || size == 0 || size > (4u << 20)) return;
    std::lock_guard<std::mutex> lock(state_->mu);
    if (!state_->accept) return;
    state_->thumbnail.assign(webp, webp + size);
    state_->thumbDirty = true;
    state_->cv.notify_all();
}

bool DocumentSerializer::readTileLz4(uint32_t layerId, int32_t tx, int32_t ty, std::vector<char>& out) const {
    fs::path path;
    {
        std::lock_guard<std::mutex> lock(state_->mu);
        const TileKey key{layerId, tx, ty};
        auto it = state_->tiles.find(key);
        if (it == state_->tiles.end() || !it->second.present) {
            return false;
        }
        if (it->second.hasBytes) {
            out = it->second.bytes;
            return true;
        }
        path = state_->root / "tiles" / tileFileName(layerId, tx, ty);
    }
    return readFile(path, out);
}

bool DocumentSerializer::flush() {
    if (!isOpen()) return false;
    return state_->flushLockedWait();
}

bool DocumentSerializer::exportZip(const std::string& zipPath) {
    if (!flush()) return false;
    return exportDirectory(directory(), zipPath);
}

bool DocumentSerializer::exportDirectory(const std::string& directory, const std::string& zipPath) {
    const fs::path root(directory);
    std::error_code pathEc;
    const fs::path canonicalRoot = fs::weakly_canonical(root, pathEc);
    if (pathEc) return false;
    const fs::path canonicalDest = fs::weakly_canonical(fs::path(zipPath), pathEc);
    if (pathEc) return false;
    auto r = canonicalRoot.begin(), d = canonicalDest.begin();
    while (r != canonicalRoot.end() && d != canonicalDest.end() && *r == *d) { ++r; ++d; }
    if (r == canonicalRoot.end()) return false; // Do not overwrite any project file.
    std::vector<char> manifestBytes;
    DocumentManifest manifest;
    if (!regularNoSymlink(root / "manifest.json") || !readFile(root / "manifest.json", manifestBytes) ||
        !parseManifestJson(std::string(manifestBytes.begin(), manifestBytes.end()), manifest)) return false;
    std::vector<std::string> files{"manifest.json"};
    bool exists = false;
    if (!pathExists(root / "thumbnail.webp", exists)) return false;
    if (exists) {
        if (!regularNoSymlink(root / "thumbnail.webp")) return false;
        files.emplace_back("thumbnail.webp");
    }
    if (!pathExists(root / "animation", exists)) return false;
    if (exists && !animationFiles(root, files, manifest)) return false;
    std::error_code ec;
    if (!pathExists(root / "tiles", exists)) return false;
    if (exists) {
        if (fs::symlink_status(root / "tiles", ec).type() != fs::file_type::directory || ec) return false;
        fs::directory_iterator it(root / "tiles", ec), end;
        for (; !ec && it != end; it.increment(ec)) {
            const auto name = "tiles/" + it->path().filename().string();
            if (!zipEntryAllowed(name)) continue; // legacy painting journal scratch files
            if (!regularNoSymlink(it->path())) return false;
            files.push_back(name);
        }
        if (ec) return false;
    }
    if (files.size() > kArchiveEntries) return false;
    uint64_t total = 0;
    for (const auto& name : files) {
        const auto size = fs::file_size(root / name, ec);
        const uint64_t perFile = animationBlobName(name) ? animation::kMaxCelBlobBytes : (8ull << 20);
        if (ec || size > perFile || size > kArchiveLimit - total) return false;
        total += size;
    }
    const fs::path dest(zipPath);
    std::string pattern = dest.string() + ".XXXXXX";
    std::vector<char> tmp(pattern.begin(), pattern.end()); tmp.push_back('\0');
    int fd = ::mkstemp(tmp.data());
    if (fd < 0) return false;
    FILE* file = ::fdopen(fd, "w+b");
    if (!file) { ::close(fd); ::unlink(tmp.data()); return false; }
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    bool initialized = mz_zip_writer_init_cfile(&zip, file, MZ_ZIP_FLAG_WRITE_ZIP64) == MZ_TRUE;
    bool ok = initialized;
    for (const auto& name : files) {
        if (!ok) break;
        ok = mz_zip_writer_add_file(&zip, name.c_str(), (root / name).c_str(), nullptr, 0, MZ_NO_COMPRESSION) == MZ_TRUE;
    }
    if (ok) ok = mz_zip_writer_finalize_archive(&zip) == MZ_TRUE;
    if (initialized) ok = (mz_zip_writer_end(&zip) == MZ_TRUE) && ok;
    if (ok) ok = std::fflush(file) == 0 && ::fsync(fd) == 0;
    ok = (std::fclose(file) == 0) && ok;
    if (ok) { const auto size = fs::file_size(tmp.data(), ec); ok = !ec && size <= kArchiveLimit; }
    if (ok) ok = ::rename(tmp.data(), dest.c_str()) == 0;
    if (!ok) ::unlink(tmp.data());
    return ok;
}

bool DocumentSerializer::importZip(const std::string& zipPath, const std::string& destDirectory) {
    std::error_code ec;
    const auto archiveSize = fs::file_size(zipPath, ec);
    if (ec || archiveSize == 0 || archiveSize > kArchiveLimit) return false;
    mz_zip_archive zip;
    mz_zip_zero_struct(&zip);
    if (!mz_zip_reader_init_file(&zip, zipPath.c_str(), 0)) return false;
    const mz_uint count = mz_zip_reader_get_num_files(&zip);
    if (count == 0 || count > kArchiveEntries) { mz_zip_reader_end(&zip); return false; }
    const fs::path root(destDirectory);
    if (!fs::create_directory(root, ec) || ec) { mz_zip_reader_end(&zip); return false; }
    if (!animation::detail::syncDirectory(root.parent_path().empty() ? fs::path(".") : root.parent_path())) {
        fs::remove_all(root, ec); mz_zip_reader_end(&zip); return false;
    }
    const fs::path stage = root / ".incoming";
    fs::create_directory(stage, ec);
    bool ok = !ec, sawManifest = false, sawAnimation = false, sawIndex = false;
    uint64_t total = 0;
    std::unordered_set<std::string> names;
    for (mz_uint i = 0; i < count && ok; ++i) {
        mz_zip_archive_file_stat stat;
        const mz_uint length = mz_zip_reader_get_filename(&zip, i, nullptr, 0);
        if (!length || length > 256 || !mz_zip_reader_file_stat(&zip, i, &stat) || !stat.m_is_supported) { ok = false; break; }
        std::vector<char> buf(length);
        if (mz_zip_reader_get_filename(&zip, i, buf.data(), length) != length || std::strlen(buf.data()) != length - 1) { ok = false; break; }
        const std::string name(buf.data());
        if (!names.insert(name).second) { ok = false; break; }
        if (stat.m_is_directory) {
            if (!zipDirectoryAllowed(name)) ok = false;
            if (name.rfind("animation/", 0) == 0) sawAnimation = true;
            continue;
        }
        if (!zipEntryAllowed(name)) { ok = false; break; }
        const uint64_t perFile = animationBlobName(name) ? animation::kMaxCelBlobBytes : (8ull << 20);
        if (stat.m_uncomp_size > perFile || stat.m_uncomp_size > kArchiveLimit - total) { ok = false; break; }
        total += stat.m_uncomp_size;
        size_t extracted = 0;
        void* data = mz_zip_reader_extract_to_heap(&zip, i, &extracted, 0);
        if (!data || extracted != stat.m_uncomp_size) { if (data) mz_free(data); ok = false; break; }
        ok = atomicWrite(stage / name, data, extracted);
        mz_free(data);
        if (name == "manifest.json") sawManifest = true;
        if (name.rfind("animation/", 0) == 0) sawAnimation = true;
        if (name == "animation/index.bin") sawIndex = true;
    }
    mz_zip_reader_end(&zip);
    std::vector<char> manifestBytes;
    DocumentManifest manifest;
    if (ok) ok = sawManifest && readFile(stage / "manifest.json", manifestBytes) &&
        parseManifestJson(std::string(manifestBytes.begin(), manifestBytes.end()), manifest);
    if (ok && sawAnimation) {
        animation::ProjectIndex index;
        ok = sawIndex && animation::loadCelProject(stage, index) && index.width == manifest.width && index.height == manifest.height;
    }
    if (ok) {
        fs::create_directories(stage / "tiles", ec);
        ok = !ec;
    }
    // Sync extracted files' directory entries before publishing. Failure before
    // the manifest rename can still be rolled back without exposing a project.
    if (ok && sawAnimation) {
        bool blobs = false;
        ok = pathExists(stage / "animation" / "blobs", blobs);
        if (ok && blobs) ok = animation::detail::syncDirectory(stage / "animation" / "blobs");
        if (ok) ok = animation::detail::syncDirectory(stage / "animation");
    }
    if (ok) ok = animation::detail::syncDirectory(stage / "tiles") && animation::detail::syncDirectory(stage);
    // Publish manifest last: an interrupted import is never listed as a project.
    for (const char* name : {"tiles", "animation", "thumbnail.webp"}) {
        if (!ok) break;
        bool present = false;
        if (!pathExists(stage / name, present)) { ok = false; break; }
        if (present) { fs::rename(stage / name, root / name, ec); ok = !ec; }
    }
    if (ok) ok = animation::detail::syncDirectory(root);
    if (ok) { fs::rename(stage / "manifest.json", root / "manifest.json", ec); ok = !ec; }
    // After publication never remove it: a sync failure leaves durability
    // uncertain, not a safely reversible failed import (the API returns bool).
    if (ok) { animation::detail::syncDirectory(root); fs::remove_all(stage, ec); }
    else fs::remove_all(root, ec);
    return ok;
}

namespace {

struct DecodedTile {
    bool present = false;
    std::vector<uint8_t> raw;
};

DecodedTile decodeTile(const DocumentSerializer& store, uint32_t layer, int tx, int ty) {
    DecodedTile tile;
    std::vector<char> lz4;
    if (!store.readTileLz4(layer, tx, ty, lz4)) {
        return tile;
    }
    tile.raw.assign(TILE_BYTE_SIZE, 0);
    if (!UndoRedoManager::decompressTileRaw(lz4, tile.raw.data())) {
        tile.raw.clear();
        return tile;
    }
    tile.present = true;
    return tile;
}

void writeStraight(std::vector<uint8_t>& rgba, int width, int x, int y, Premul linear) {
    float r = linear.r;
    float g = linear.g;
    float b = linear.b;
    float a = std::clamp(linear.a, 0.f, 1.f);
    if (a > kEmptyAlphaEpsilon) {
        r /= a;
        g /= a;
        b /= a;
    } else {
        r = g = b = 0.f;
        a = 0.f;
    }
    const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4u;
    rgba[i] = u8FromUnit(linearChannelToSrgb(r));
    rgba[i + 1] = u8FromUnit(linearChannelToSrgb(g));
    rgba[i + 2] = u8FromUnit(linearChannelToSrgb(b));
    rgba[i + 3] = u8FromUnit(a);
}

} // namespace

std::vector<uint8_t> DocumentSerializer::renderRgba(int edge) const {
    const DocumentManifest snapshot = manifest();
    if (snapshot.width == 0 || snapshot.height == 0) {
        return {};
    }
    const bool preview = edge > 0;
    const int outW = preview ? edge : static_cast<int>(snapshot.width);
    const int outH = preview ? edge : static_cast<int>(snapshot.height);
    if (outW <= 0 || outH <= 0 || outW > 16384 || outH > 16384) {
        return {};
    }
    const float fit = preview
        ? std::min(static_cast<float>(outW) / static_cast<float>(snapshot.width),
                   static_cast<float>(outH) / static_cast<float>(snapshot.height))
        : 1.f;
    const int destW = std::max(1, static_cast<int>(std::lround(snapshot.width * fit)));
    const int destH = std::max(1, static_cast<int>(std::lround(snapshot.height * fit)));
    const int offX = (outW - destW) / 2;
    const int offY = (outH - destH) / 2;
    std::vector<uint8_t> rgba(static_cast<size_t>(outW) * static_cast<size_t>(outH) * 4u);
    const Premul bg = backgroundPremul(snapshot);
    for (int y = 0; y < outH; ++y) {
        for (int x = 0; x < outW; ++x) {
            writeStraight(rgba, outW, x, y, bg);
        }
    }
    const int tilesX = static_cast<int>((snapshot.width + TILE_SIZE - 1) / TILE_SIZE);
    const int tilesY = static_cast<int>((snapshot.height + TILE_SIZE - 1) / TILE_SIZE);
    std::vector<std::pair<int, int>> coords;
    for (const LayerRecord& layer : snapshot.layers) {
        for (const TileCoord& coord : layer.activeTiles) {
            coords.emplace_back(coord.tx, coord.ty);
        }
    }
    std::sort(coords.begin(), coords.end());
    coords.erase(std::unique(coords.begin(), coords.end()), coords.end());
    if (coords.empty()) {
        return rgba;
    }
    for (const auto& coord : coords) {
        const int tx = coord.first;
        const int ty = coord.second;
        if (tx < 0 || ty < 0 || tx >= tilesX || ty >= tilesY) continue;
        std::vector<DecodedTile> decoded(snapshot.layers.size());
        bool any = false;
        for (size_t i = 0; i < snapshot.layers.size(); ++i) {
            decoded[i] = decodeTile(*this, snapshot.layers[i].id, tx, ty);
            any = any || decoded[i].present;
        }
        if (!any) continue;
        const int canvasX0 = tx * static_cast<int>(TILE_SIZE);
        const int canvasY0 = ty * static_cast<int>(TILE_SIZE);
        int ox0 = 0;
        int oy0 = 0;
        int ox1 = destW;
        int oy1 = destH;
        if (preview) {
            ox0 = std::clamp(static_cast<int>((static_cast<int64_t>(canvasX0) * destW) / snapshot.width) - 1, 0, destW);
            oy0 = std::clamp(static_cast<int>((static_cast<int64_t>(canvasY0) * destH) / snapshot.height) - 1, 0, destH);
            ox1 = std::clamp(static_cast<int>(((static_cast<int64_t>(canvasX0) + TILE_SIZE) * destW) / snapshot.width) + 1, 0, destW);
            oy1 = std::clamp(static_cast<int>(((static_cast<int64_t>(canvasY0) + TILE_SIZE) * destH) / snapshot.height) + 1, 0, destH);
        } else {
            ox0 = std::clamp(canvasX0, 0, destW);
            oy0 = std::clamp(canvasY0, 0, destH);
            ox1 = std::clamp(canvasX0 + static_cast<int>(TILE_SIZE), 0, destW);
            oy1 = std::clamp(canvasY0 + static_cast<int>(TILE_SIZE), 0, destH);
        }
        for (int oy = oy0; oy < oy1; ++oy) {
            for (int ox = ox0; ox < ox1; ++ox) {
                const int cx = std::min(
                    static_cast<int>(snapshot.width) - 1,
                    static_cast<int>((static_cast<int64_t>(ox) * snapshot.width) / destW)
                );
                const int cy = std::min(
                    static_cast<int>(snapshot.height) - 1,
                    static_cast<int>((static_cast<int64_t>(oy) * snapshot.height) / destH)
                );
                if (cx / static_cast<int>(TILE_SIZE) != tx || cy / static_cast<int>(TILE_SIZE) != ty) {
                    continue;
                }
                const int lx = cx - canvasX0;
                const int ly = cy - canvasY0;
                std::vector<CompositePixelLayer> stack;
                stack.reserve(snapshot.layers.size());
                for (size_t i = 0; i < snapshot.layers.size(); ++i) {
                    const LayerRecord& layer = snapshot.layers[i];
                    CompositePixelLayer item;
                    item.mode = layer.blendMode;
                    item.opacity = layer.opacity;
                    item.visible = layer.visible;
                    item.clippingMask = layer.clippingMask;
                    item.mask = 1.f;
                    if (decoded[i].present) {
                        item.color = loadTilePixel(decoded[i].raw.data(), lx, ly);
                    }
                    if (layer.maskLayerId != kNoLayerId) {
                        item.mask = 0.f;
                        for (size_t m = 0; m < snapshot.layers.size(); ++m) {
                            if (snapshot.layers[m].id != layer.maskLayerId || !decoded[m].present) continue;
                            item.mask = loadTilePixel(decoded[m].raw.data(), lx, ly).a;
                            break;
                        }
                    }
                    stack.push_back(item);
                }
                writeStraight(rgba, outW, offX + ox, offY + oy, compositePixel(bg, stack));
            }
        }
    }
    return rgba;
}

std::vector<uint8_t> DocumentSerializer::renderFlipbookFrameRgba(uint32_t layerId) const {
    if (!isOpen() || layerId == 0) return {};
    const DocumentManifest snapshot = manifest();
    if (snapshot.width == 0 || snapshot.height == 0 || snapshot.width > 16384 || snapshot.height > 16384 ||
        ((snapshot.width + TILE_SIZE - 1) / TILE_SIZE) * ((snapshot.height + TILE_SIZE - 1) / TILE_SIZE) > 96) return {};
    const auto layer = std::find_if(snapshot.layers.begin(), snapshot.layers.end(),
        [layerId](const LayerRecord& item) { return item.id == layerId; });
    if (layer == snapshot.layers.end() || !std::isfinite(layer->opacity)) return {};
    const float opacity = std::clamp(layer->opacity, 0.f, 1.f);
    const int width = static_cast<int>(snapshot.width);
    const int height = static_cast<int>(snapshot.height);
    std::vector<uint8_t> rgba(static_cast<size_t>(width) * static_cast<size_t>(height) * 4u, 0);
    for (const TileCoord coord : layer->activeTiles) {
        if (coord.tx < 0 || coord.ty < 0 ||
            static_cast<uint32_t>(coord.tx) >= (snapshot.width + TILE_SIZE - 1) / TILE_SIZE ||
            static_cast<uint32_t>(coord.ty) >= (snapshot.height + TILE_SIZE - 1) / TILE_SIZE) return {};
        std::vector<char> lz4;
        std::vector<uint8_t> raw(TILE_BYTE_SIZE);
        if (!readTileLz4(layerId, coord.tx, coord.ty, lz4) ||
            !UndoRedoManager::decompressTileRaw(lz4, raw.data())) return {};
        const int x0 = coord.tx * static_cast<int>(TILE_SIZE);
        const int y0 = coord.ty * static_cast<int>(TILE_SIZE);
        const int copyWidth = std::min<int>(TILE_SIZE, width - x0);
        const int copyHeight = std::min<int>(TILE_SIZE, height - y0);
        for (int y = 0; y < copyHeight; ++y) {
            for (int x = 0; x < copyWidth; ++x) {
                Premul pixel = loadTilePixel(raw.data(), x, y);
                if (!std::isfinite(pixel.r) || !std::isfinite(pixel.g) ||
                    !std::isfinite(pixel.b) || !std::isfinite(pixel.a)) return {};
                pixel.r *= opacity; pixel.g *= opacity; pixel.b *= opacity; pixel.a *= opacity;
                writeStraight(rgba, width, x0 + x, y0 + y, pixel);
            }
        }
    }
    return rgba;
}

bool DocumentSerializer::exportFlipbookFramePng(uint32_t layerId, const std::string& pngPath) const {
    // Never let an export destination overwrite project data, even if a
    // caller accidentally supplies a project path rather than its cache file.
    if (pngPath.empty() || !isOpen()) return false;
    std::error_code ec;
    const fs::path root = fs::weakly_canonical(directory(), ec);
    if (ec || root.empty()) return false;
    const fs::path output = fs::weakly_canonical(pngPath, ec);
    if (ec || output.empty()) return false;
    auto rootPart = root.begin();
    auto outputPart = output.begin();
    while (rootPart != root.end() && outputPart != output.end() && *rootPart == *outputPart) {
        ++rootPart; ++outputPart;
    }
    if (rootPart == root.end()) return false;
    const DocumentManifest snapshot = manifest();
    std::vector<uint8_t> rgba = renderFlipbookFrameRgba(layerId);
    if (rgba.empty()) return false;
    size_t pngSize = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(
        rgba.data(), static_cast<int>(snapshot.width), static_cast<int>(snapshot.height), 4, &pngSize);
    if (png == nullptr || pngSize == 0) { if (png != nullptr) mz_free(png); return false; }
    const bool wrote = atomicWrite(fs::path(pngPath), png, pngSize);
    mz_free(png);
    return wrote;
}

bool DocumentSerializer::exportPng(const std::string& pngPath) const {
    const DocumentManifest snapshot = manifest();
    std::vector<uint8_t> rgba = renderRgba(0);
    if (rgba.empty()) return false;
    size_t pngSize = 0;
    void* png = tdefl_write_image_to_png_file_in_memory(
        rgba.data(),
        static_cast<int>(snapshot.width),
        static_cast<int>(snapshot.height),
        4,
        &pngSize
    );
    if (png == nullptr || pngSize == 0) {
        return false;
    }
    const bool wrote = atomicWrite(fs::path(pngPath), png, pngSize);
    mz_free(png);
    return wrote;
}

bool DocumentSerializer::sampleLinear(float x, float y, float& r, float& g, float& b, float& a) const {
    const DocumentManifest snapshot = manifest();
    if (snapshot.width == 0 || snapshot.height == 0) return false;
    if (x < 0.f || y < 0.f || x >= static_cast<float>(snapshot.width) || y >= static_cast<float>(snapshot.height)) {
        const Premul bg = backgroundPremul(snapshot);
        r = bg.r;
        g = bg.g;
        b = bg.b;
        a = bg.a;
        return true;
    }
    const int cx = std::min(static_cast<int>(snapshot.width) - 1, static_cast<int>(std::floor(x)));
    const int cy = std::min(static_cast<int>(snapshot.height) - 1, static_cast<int>(std::floor(y)));
    const int tx = cx / static_cast<int>(TILE_SIZE);
    const int ty = cy / static_cast<int>(TILE_SIZE);
    const int lx = cx - tx * static_cast<int>(TILE_SIZE);
    const int ly = cy - ty * static_cast<int>(TILE_SIZE);
    std::vector<DecodedTile> decoded(snapshot.layers.size());
    for (size_t i = 0; i < snapshot.layers.size(); ++i) {
        decoded[i] = decodeTile(*this, snapshot.layers[i].id, tx, ty);
    }
    std::vector<CompositePixelLayer> stack;
    for (size_t i = 0; i < snapshot.layers.size(); ++i) {
        const LayerRecord& layer = snapshot.layers[i];
        CompositePixelLayer item;
        item.mode = layer.blendMode;
        item.opacity = layer.opacity;
        item.visible = layer.visible;
        item.clippingMask = layer.clippingMask;
        item.mask = 1.f;
        if (decoded[i].present) {
            item.color = loadTilePixel(decoded[i].raw.data(), lx, ly);
        }
        if (layer.maskLayerId != kNoLayerId) {
            item.mask = 0.f;
            for (size_t m = 0; m < snapshot.layers.size(); ++m) {
                if (snapshot.layers[m].id != layer.maskLayerId || !decoded[m].present) continue;
                item.mask = loadTilePixel(decoded[m].raw.data(), lx, ly).a;
                break;
            }
        }
        stack.push_back(item);
    }
    const Premul out = compositePixel(backgroundPremul(snapshot), stack);
    r = out.r;
    g = out.g;
    b = out.b;
    a = out.a;
    return true;
}

bool DocumentSerializer::importRgba8888(
    const std::string& directory,
    const DocumentManifest& meta,
    const uint8_t* rgba,
    int width,
    int height
) {
    if (rgba == nullptr || width <= 0 || height <= 0 || width > 8192 || height > 8192) {
        return false;
    }
    DocumentManifest manifest = meta;
    manifest.width = static_cast<uint32_t>(width);
    manifest.height = static_cast<uint32_t>(height);
    manifest.formatVersion = 1;
    manifest.tileSize = TILE_SIZE;
    if (manifest.layers.empty()) {
        LayerRecord layer;
        layer.id = 1;
        layer.name = "Layer 1";
        manifest.layers.push_back(layer);
    }
    DocumentSerializer store;
    if (!store.create(directory, manifest)) {
        return false;
    }
    const uint32_t layerId = manifest.layers.front().id;
    const int tilesX = (width + static_cast<int>(TILE_SIZE) - 1) / static_cast<int>(TILE_SIZE);
    const int tilesY = (height + static_cast<int>(TILE_SIZE) - 1) / static_cast<int>(TILE_SIZE);
    for (int ty = 0; ty < tilesY; ++ty) {
        for (int tx = 0; tx < tilesX; ++tx) {
            std::vector<uint8_t> raw(TILE_BYTE_SIZE, 0);
            bool paint = false;
            for (int ly = 0; ly < static_cast<int>(TILE_SIZE); ++ly) {
                const int cy = ty * static_cast<int>(TILE_SIZE) + ly;
                if (cy >= height) break;
                for (int lx = 0; lx < static_cast<int>(TILE_SIZE); ++lx) {
                    const int cx = tx * static_cast<int>(TILE_SIZE) + lx;
                    if (cx >= width) break;
                    const uint8_t* p = rgba + (static_cast<size_t>(cy) * static_cast<size_t>(width) + static_cast<size_t>(cx)) * 4u;
                    const float a = p[3] / 255.f;
                    if (a <= kEmptyAlphaEpsilon) continue;
                    Premul color;
                    color.r = srgbChannelToLinear(p[0] / 255.f) * a;
                    color.g = srgbChannelToLinear(p[1] / 255.f) * a;
                    color.b = srgbChannelToLinear(p[2] / 255.f) * a;
                    color.a = a;
                    storeTilePixel(raw, lx, ly, color);
                    paint = true;
                }
            }
            if (!paint) continue;
            std::vector<char> lz4 = UndoRedoManager::compressTileRaw(raw.data());
            if (lz4.empty()) {
                store.close();
                return false;
            }
            store.putTileLz4(layerId, tx, ty, std::move(lz4));
        }
    }
    store.flush();
    store.close();
    return true;
}

namespace {

std::mutex gImportMu;
std::unique_ptr<DocumentSerializer> gImportStore;
uint32_t gImportLayer = 1;

} // namespace

bool DocumentSerializer::beginImageImport(const std::string& directory, const DocumentManifest& meta) {
    std::lock_guard<std::mutex> lock(gImportMu);
    if (gImportStore) {
        gImportStore->close();
        gImportStore.reset();
    }
    if (meta.width == 0 || meta.height == 0 || meta.width > 8192 || meta.height > 8192) {
        return false;
    }
    auto store = std::make_unique<DocumentSerializer>();
    DocumentManifest manifest = meta;
    manifest.formatVersion = 1;
    manifest.tileSize = TILE_SIZE;
    if (manifest.layers.empty()) {
        LayerRecord layer;
        layer.id = 1;
        layer.name = "Layer 1";
        manifest.layers.push_back(layer);
    }
    if (!store->create(directory, manifest)) {
        return false;
    }
    gImportLayer = manifest.layers.front().id;
    gImportStore = std::move(store);
    return true;
}

bool DocumentSerializer::importImageTile(int tx, int ty, const uint8_t* rgba, int width, int height) {
    std::lock_guard<std::mutex> lock(gImportMu);
    if (!gImportStore || rgba == nullptr || width <= 0 || height <= 0 ||
        width > static_cast<int>(TILE_SIZE) || height > static_cast<int>(TILE_SIZE)) {
        return false;
    }
    std::vector<uint8_t> raw(TILE_BYTE_SIZE, 0);
    bool paint = false;
    for (int ly = 0; ly < height; ++ly) {
        for (int lx = 0; lx < width; ++lx) {
            const uint8_t* p = rgba + (static_cast<size_t>(ly) * static_cast<size_t>(width) + static_cast<size_t>(lx)) * 4u;
            const float a = p[3] / 255.f;
            if (a <= kEmptyAlphaEpsilon) continue;
            Premul color;
            color.r = srgbChannelToLinear(p[0] / 255.f) * a;
            color.g = srgbChannelToLinear(p[1] / 255.f) * a;
            color.b = srgbChannelToLinear(p[2] / 255.f) * a;
            color.a = a;
            storeTilePixel(raw, lx, ly, color);
            paint = true;
        }
    }
    if (!paint) return true;
    std::vector<char> lz4 = UndoRedoManager::compressTileRaw(raw.data());
    if (lz4.empty()) return false;
    gImportStore->putTileLz4(gImportLayer, tx, ty, std::move(lz4));
    return true;
}

void DocumentSerializer::finishImageImport() {
    std::lock_guard<std::mutex> lock(gImportMu);
    if (!gImportStore) return;
    gImportStore->flush();
    gImportStore->close();
    gImportStore.reset();
}
