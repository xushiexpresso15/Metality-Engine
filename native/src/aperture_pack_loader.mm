#import "metality/metal_context.hpp"
#import <JavaScriptCore/JavaScriptCore.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

#ifndef METALITY_ENGINE_VERSION
#define METALITY_ENGINE_VERSION "0.1.0-beta.2"
#endif
#ifndef METALITY_SHADER_ABI_CURRENT
#define METALITY_SHADER_ABI_CURRENT 2u
#endif
#ifndef METALITY_SHADER_ABI_MIN_SUPPORTED
#define METALITY_SHADER_ABI_MIN_SUPPORTED 2u
#endif

namespace {

struct PassProfileAgg {
    double total_ms = 0.0;
    uint64_t count = 0;
};

struct PassProfileStore {
    std::mutex mu;
    std::unordered_map<std::string, PassProfileAgg> map;
    std::vector<std::string> order;
};

PassProfileStore& pass_profile_store() {
    static PassProfileStore* s = new PassProfileStore();
    return *s;
}

std::atomic<bool> g_runtime_pass_profile{false};

bool is_pass_profile_enabled() {
    if (g_runtime_pass_profile.load(std::memory_order_relaxed)) {
        return true;
    }
    static const bool enabled = []() {
        const char* env = std::getenv("METALITY_PROFILE_PASSES");
        return env != nullptr && std::strcmp(env, "1") == 0;
    }();
    return enabled;
}

void record_pass_profile_sample(const char* name, double ms) {
    if (!name || !name[0]) return;
    auto& st = pass_profile_store();
    std::lock_guard<std::mutex> lock(st.mu);
    auto it = st.map.find(name);
    if (it == st.map.end()) {
        st.order.emplace_back(name);
        st.map.emplace(name, PassProfileAgg{ms, 1u});
    } else {
        it->second.total_ms += ms;
        it->second.count += 1u;
    }
}

std::string read_text_file(const std::filesystem::path& path) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs) {
        return {};
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return oss.str();
}

std::string expand_slang_includes(
    const std::filesystem::path& file_path,
    const std::filesystem::path& pack_root,
    int depth,
    std::vector<std::filesystem::path>& active_stack
) {
    if (depth > 24) {
        return {};
    }
    std::error_code ec;
    std::filesystem::path canon = std::filesystem::weakly_canonical(file_path, ec);
    for (const auto& prev : active_stack) {
        if (prev == canon) {
            return {};
        }
    }
    std::string raw = read_text_file(file_path);
    if (raw.empty()) {
        return {};
    }
    active_stack.push_back(canon);

    std::istringstream iss(raw);
    std::ostringstream out;
    std::string line;
    while (std::getline(iss, line)) {
        std::string trimmed = line;
        size_t first = trimmed.find_first_not_of(" \t\r");
        if (first != std::string::npos) {
            trimmed = trimmed.substr(first);
        }
        if (depth > 0 && trimmed.rfind("module ", 0) == 0) {
            continue;
        }
        if (trimmed.rfind("#include", 0) == 0) {
            size_t q1 = trimmed.find('"');
            size_t q2 = (q1 != std::string::npos) ? trimmed.find('"', q1 + 1) : std::string::npos;
            if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1) {
                std::string rel = trimmed.substr(q1 + 1, q2 - q1 - 1);
                if (!rel.empty() && rel[0] == '/') {
                    rel = rel.substr(1);
                }
                std::filesystem::path cand = file_path.parent_path() / rel;
                if (!std::filesystem::exists(cand, ec)) {
                    cand = pack_root / "shaders" / rel;
                }
                if (!std::filesystem::exists(cand, ec)) {
                    cand = pack_root / rel;
                }
                std::string inc = expand_slang_includes(cand, pack_root, depth + 1, active_stack);
                if (!inc.empty()) {
                    out << "\n// begin include " << rel << "\n" << inc << "\n// end include " << rel << "\n";
                    continue;
                }
            }
        }
        out << line << "\n";
    }
    active_stack.pop_back();
    return out.str();
}

std::string load_slang_with_includes(const std::filesystem::path& file_path, const std::filesystem::path& pack_root) {
    std::vector<std::filesystem::path> stack;
    return expand_slang_includes(file_path, pack_root, 0, stack);
}

void set_err(char* err_buf, uint32_t err_cap, const std::string& msg) {
    if (!err_buf || err_cap == 0) {
        return;
    }
    std::strncpy(err_buf, msg.c_str(), err_cap - 1);
    err_buf[err_cap - 1] = '\0';
}

struct ParsedSemVer {
    int major = 0;
    int minor = 0;
    int patch = 0;
    std::vector<std::string> prerelease;
    bool valid = false;
};

std::string trim_ascii(std::string s) {
    size_t a = 0;
    while (a < s.size() && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    size_t b = s.size();
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

bool is_digits_only(const std::string& s) {
    if (s.empty()) return false;
    for (char c : s) {
        if (!std::isdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

ParsedSemVer parse_semver(std::string raw) {
    ParsedSemVer out;
    raw = trim_ascii(raw);
    if (!raw.empty() && (raw[0] == 'v' || raw[0] == 'V')) {
        raw = raw.substr(1);
    }
    size_t plus = raw.find('+');
    if (plus != std::string::npos) {
        raw = raw.substr(0, plus);
    }
    if (raw.empty()) {
        return out;
    }
    std::string core = raw;
    std::string pre;
    size_t dash = raw.find('-');
    if (dash != std::string::npos) {
        core = raw.substr(0, dash);
        pre = raw.substr(dash + 1);
    }
    std::istringstream css(core);
    std::string part;
    std::vector<int> nums;
    while (std::getline(css, part, '.')) {
        if (!is_digits_only(part)) {
            return out;
        }
        nums.push_back(std::atoi(part.c_str()));
    }
    if (nums.empty()) {
        return out;
    }
    out.major = nums[0];
    out.minor = (nums.size() > 1) ? nums[1] : 0;
    out.patch = (nums.size() > 2) ? nums[2] : 0;
    if (!pre.empty()) {
        std::istringstream pss(pre);
        while (std::getline(pss, part, '.')) {
            out.prerelease.push_back(part);
        }
    }
    out.valid = true;
    return out;
}

int compare_semver(const std::string& aStr, const std::string& bStr, bool* out_valid = nullptr) {
    ParsedSemVer a = parse_semver(aStr);
    ParsedSemVer b = parse_semver(bStr);
    if (!a.valid || !b.valid) {
        if (out_valid) *out_valid = false;
        return 0;
    }
    if (out_valid) *out_valid = true;
    if (a.major != b.major) return (a.major < b.major) ? -1 : 1;
    if (a.minor != b.minor) return (a.minor < b.minor) ? -1 : 1;
    if (a.patch != b.patch) return (a.patch < b.patch) ? -1 : 1;
    if (a.prerelease.empty() && b.prerelease.empty()) return 0;
    if (a.prerelease.empty()) return 1;
    if (b.prerelease.empty()) return -1;
    const size_t n = std::min(a.prerelease.size(), b.prerelease.size());
    for (size_t i = 0; i < n; ++i) {
        const std::string& pa = a.prerelease[i];
        const std::string& pb = b.prerelease[i];
        if (pa == pb) continue;
        bool na = is_digits_only(pa);
        bool nb = is_digits_only(pb);
        if (na && nb) {
            long va = std::strtol(pa.c_str(), nullptr, 10);
            long vb = std::strtol(pb.c_str(), nullptr, 10);
            if (va != vb) return (va < vb) ? -1 : 1;
        } else if (na != nb) {
            return na ? -1 : 1;
        } else {
            return (pa < pb) ? -1 : 1;
        }
    }
    if (a.prerelease.size() == b.prerelease.size()) return 0;
    return (a.prerelease.size() < b.prerelease.size()) ? -1 : 1;
}

bool validate_pack_json_compatibility(
    const std::filesystem::path& root,
    uint32_t& out_shader_abi,
    std::string& out_err
) {
    out_shader_abi = METALITY_SHADER_ABI_CURRENT;
    const std::filesystem::path manifest_path = root / "pack.json";
    std::error_code ec;
    if (!std::filesystem::exists(manifest_path, ec)) {
        return true;
    }
    const std::string raw = read_text_file(manifest_path);
    if (raw.empty()) {
        out_err = "INCOMPATIBLE_SHADER_PACK: pack.json is empty at " + manifest_path.string();
        return false;
    }

    @autoreleasepool {
        NSData* data = [NSData dataWithBytes:raw.data() length:raw.size()];
        NSError* jsonErr = nil;
        id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:&jsonErr];
        if (jsonErr || ![obj isKindOfClass:[NSDictionary class]]) {
            std::string reason = jsonErr && jsonErr.localizedDescription.UTF8String
                ? jsonErr.localizedDescription.UTF8String : "Invalid JSON object";
            out_err = "INCOMPATIBLE_SHADER_PACK: Failed to parse pack.json: " + reason;
            return false;
        }
        NSDictionary* dict = (NSDictionary*)obj;
        std::string pack_name = root.filename().string();
        id nameVal = dict[@"name"];
        if ([nameVal isKindOfClass:[NSString class]] && [(NSString*)nameVal length] > 0) {
            pack_name = [(NSString*)nameVal UTF8String];
        }

        std::string engine_min;
        id minVal = dict[@"engineMinVersion"];
        if ([minVal isKindOfClass:[NSString class]]) {
            engine_min = trim_ascii([(NSString*)minVal UTF8String]);
        }

        std::string engine_max;
        id maxVal = dict[@"engineMaxVersion"];
        if ([maxVal isKindOfClass:[NSString class]]) {
            engine_max = trim_ascii([(NSString*)maxVal UTF8String]);
        }

        id abiVal = dict[@"shaderAbi"];
        if (abiVal && abiVal != [NSNull null]) {
            if (![abiVal isKindOfClass:[NSNumber class]]) {
                out_err = "INCOMPATIBLE_SHADER_PACK: Shader pack '" + pack_name + "' has invalid non-numeric shaderAbi in pack.json.";
                return false;
            }
            int64_t abi = [(NSNumber*)abiVal longLongValue];
            if (abi < static_cast<int64_t>(METALITY_SHADER_ABI_MIN_SUPPORTED)) {
                out_err = "INCOMPATIBLE_SHADER_PACK: Shader pack '" + pack_name + "' targets legacy Shader ABI v" +
                          std::to_string(abi) + ", but Metality " + METALITY_ENGINE_VERSION +
                          " requires ABI v" + std::to_string(METALITY_SHADER_ABI_MIN_SUPPORTED) +
                          "..v" + std::to_string(METALITY_SHADER_ABI_CURRENT) +
                          ". Please update the shader pack.";
                return false;
            }
            if (abi > static_cast<int64_t>(METALITY_SHADER_ABI_CURRENT)) {
                out_err = "INCOMPATIBLE_SHADER_PACK: Shader pack '" + pack_name + "' requires newer Shader ABI v" +
                          std::to_string(abi) + ", but Metality " + METALITY_ENGINE_VERSION +
                          " only supports up to ABI v" + std::to_string(METALITY_SHADER_ABI_CURRENT) +
                          ". Please update Metality engine.";
                return false;
            }
            out_shader_abi = static_cast<uint32_t>(abi);
        } else if (!engine_min.empty()) {
            bool valid_cmp = false;
            int cmp_b2 = compare_semver(engine_min, "0.1.0-beta.2", &valid_cmp);
            if (valid_cmp && cmp_b2 < 0) {
                out_err = "INCOMPATIBLE_SHADER_PACK: Shader pack '" + pack_name + "' was built for legacy Metality " +
                          engine_min + " (ABI v1) and is incompatible with Metality " + METALITY_ENGINE_VERSION +
                          " (ABI v" + std::to_string(METALITY_SHADER_ABI_CURRENT) +
                          "). Please download the v0.1.0-beta.2+ shader pack.";
                return false;
            }
        }

        if (!engine_min.empty()) {
            bool valid_cmp = false;
            int cmp = compare_semver(METALITY_ENGINE_VERSION, engine_min, &valid_cmp);
            if (!valid_cmp) {
                out_err = "INCOMPATIBLE_SHADER_PACK: Invalid engineMinVersion '" + engine_min + "' in pack.json.";
                return false;
            }
            if (cmp < 0) {
                out_err = "INCOMPATIBLE_SHADER_PACK: Shader pack '" + pack_name + "' requires Metality >= " +
                          engine_min + " (installed: " + METALITY_ENGINE_VERSION + "). Please update Metality engine.";
                return false;
            }
        }

        if (!engine_max.empty()) {
            bool valid_cmp = false;
            int cmp = compare_semver(METALITY_ENGINE_VERSION, engine_max, &valid_cmp);
            if (!valid_cmp) {
                out_err = "INCOMPATIBLE_SHADER_PACK: Invalid engineMaxVersion '" + engine_max + "' in pack.json.";
                return false;
            }
            if (cmp > 0) {
                out_err = "INCOMPATIBLE_SHADER_PACK: Shader pack '" + pack_name + "' only supports Metality <= " +
                          engine_max + " (installed: " + METALITY_ENGINE_VERSION + "). Please update the shader pack.";
                return false;
            }
        }
    }
    return true;
}

bool is_id_char(char c) {
    return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
}

// 去除 TS 註解（完整保留字串與範本字串內文），避免後續語法掃描誤判註解中的冒號
std::string strip_js_comments_preserving_strings(const std::string& src) {
    std::string out;
    out.reserve(src.size());
    size_t i = 0;
    const size_t n = src.size();
    while (i < n) {
        char c = src[i];
        if (c == '"' || c == '\'' || c == '`') {
            char quote = c;
            out.push_back(c);
            ++i;
            while (i < n) {
                char sc = src[i];
                out.push_back(sc);
                ++i;
                if (sc == '\\' && i < n) {
                    out.push_back(src[i++]);
                    continue;
                }
                if (sc == quote) {
                    break;
                }
            }
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '/') {
            while (i < n && src[i] != '\n') ++i;
            continue;
        }
        if (c == '/' && i + 1 < n && src[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(src[i] == '*' && src[i + 1] == '/')) ++i;
            if (i + 1 < n) i += 2;
            continue;
        }
        out.push_back(c);
        ++i;
    }
    return out;
}

bool match_kw(const std::string& s, size_t pos, const char* kw) {
    const size_t len = std::strlen(kw);
    if (pos + len > s.size() || s.compare(pos, len, kw) != 0) {
        return false;
    }
    const bool left_ok = (pos == 0) || !is_id_char(s[pos - 1]);
    const bool right_ok = (pos + len >= s.size()) || !is_id_char(s[pos + len]);
    return left_ok && right_ok;
}

// 跳過型別表達式（支援泛型 <A, B>、Tuple [number, number]、聯集 A | B、函式型別 (x) => Y）
size_t skip_type_expr(const std::string& s, size_t pos, bool stop_at_equals, bool stop_at_brace) {
    int paren = 0;
    int bracket = 0;
    int angle = 0;
    int brace = 0;
    const size_t n = s.size();
    while (pos < n) {
        char c = s[pos];
        if (c == '"' || c == '\'' || c == '`') {
            char q = c;
            ++pos;
            while (pos < n) {
                if (s[pos] == '\\' && pos + 1 < n) { pos += 2; continue; }
                if (s[pos++] == q) break;
            }
            continue;
        }
        if (paren == 0 && bracket == 0 && angle == 0 && brace == 0) {
            if (stop_at_equals && c == '=') return pos;
            if (stop_at_brace && c == '{') return pos;
            if (c == ',' || c == ')' || c == ';') return pos;
        }
        if (c == '(') ++paren;
        else if (c == ')') { if (paren > 0) --paren; else return pos; }
        else if (c == '[') ++bracket;
        else if (c == ']') { if (bracket > 0) --bracket; }
        else if (c == '<') ++angle;
        else if (c == '>') {
            // 避免箭頭函式 '=>' 被誤當作泛型右角括號
            if (pos > 0 && s[pos - 1] == '=') {
                ++pos;
                continue;
            }
            if (angle > 0) --angle;
        } else if (c == '{') ++brace;
        else if (c == '}') { if (brace > 0) --brace; else return pos; }
        ++pos;
    }
    return pos;
}

// 將 Aperture pack.ts 轉譯為純 ES2022 JavaScript 以供系統內建 JavaScriptCore 高速執行
std::string strip_typescript_syntax(const std::string& raw_ts) {
    const std::string s = strip_js_comments_preserving_strings(raw_ts);
    std::string out;
    out.reserve(s.size());

    const size_t n = s.size();
    size_t i = 0;
    while (i < n) {
        char c = s[i];
        // 原封不動保留字串內容
        if (c == '"' || c == '\'' || c == '`') {
            char q = c;
            out.push_back(c);
            ++i;
            while (i < n) {
                char sc = s[i++];
                out.push_back(sc);
                if (sc == '\\' && i < n) {
                    out.push_back(s[i++]);
                    continue;
                }
                if (sc == q) break;
            }
            continue;
        }

        // 移除 import ... from "..."; 與單純 import "...";
        if (match_kw(s, i, "import")) {
            size_t j = i + 6;
            bool in_str = false;
            char q = 0;
            while (j < n) {
                char jc = s[j++];
                if (in_str) {
                    if (jc == '\\' && j < n) { ++j; continue; }
                    if (jc == q) in_str = false;
                } else {
                    if (jc == '"' || jc == '\'') { in_str = true; q = jc; }
                    else if (jc == ';') break;
                }
            }
            i = j;
            continue;
        }

        // 移除 interface Name { ... } 與 type Name = ...;
        if (match_kw(s, i, "interface")) {
            size_t lb = s.find('{', i);
            if (lb != std::string::npos) {
                int depth = 1;
                size_t k = lb + 1;
                while (k < n && depth > 0) {
                    if (s[k] == '{') ++depth;
                    else if (s[k] == '}') --depth;
                    ++k;
                }
                i = k;
                continue;
            }
        }
        if (match_kw(s, i, "type")) {
            size_t eq = s.find('=', i);
            size_t semi = s.find(';', i);
            if (eq != std::string::npos && semi != std::string::npos && eq < semi) {
                i = semi + 1;
                continue;
            }
        }

        // 處理 export 關鍵字
        if (match_kw(s, i, "export")) {
            size_t j = i + 6;
            while (j < n && std::isspace(static_cast<unsigned char>(s[j]))) ++j;
            if (match_kw(s, j, "default")) {
                out += "globalThis.__metalityDefaultExport = ";
                i = j + 7;
                continue;
            }
            i = j;
            continue;
        }

        // 處理 function name(p1: T1, p2: T2): RetType { ... }
        if (match_kw(s, i, "function")) {
            size_t lp = s.find('(', i + 8);
            if (lp != std::string::npos) {
                out += s.substr(i, lp - i + 1);
                size_t p = lp + 1;
                int pdepth = 1;
                while (p < n && pdepth > 0) {
                    char pc = s[p];
                    if (pc == '(') {
                        ++pdepth;
                        out.push_back(pc);
                        ++p;
                    } else if (pc == ')') {
                        --pdepth;
                        out.push_back(pc);
                        ++p;
                    } else if (pc == ':' && pdepth == 1) {
                        p = skip_type_expr(s, p + 1, true, false);
                    } else {
                        out.push_back(pc);
                        ++p;
                    }
                }
                // 檢查是否有 ': ReturnType' 位於 '{' 之前
                size_t q = p;
                while (q < n && std::isspace(static_cast<unsigned char>(s[q]))) ++q;
                if (q < n && s[q] == ':') {
                    p = skip_type_expr(s, q + 1, false, true);
                    out.push_back(' ');
                }
                i = p;
                continue;
            }
        }

        // 處理 const / let / var 變數型別標註 (例如 const x: CommandList = ...)
        if (match_kw(s, i, "const") || match_kw(s, i, "let") || match_kw(s, i, "var")) {
            size_t kw_len = match_kw(s, i, "const") ? 5 : 3;
            out += s.substr(i, kw_len);
            size_t p = i + kw_len;
            while (p < n && std::isspace(static_cast<unsigned char>(s[p]))) {
                out.push_back(s[p++]);
            }
            if (p < n && is_id_char(s[p])) {
                while (p < n && is_id_char(s[p])) out.push_back(s[p++]);
                size_t ws = p;
                while (ws < n && std::isspace(static_cast<unsigned char>(s[ws]))) ++ws;
                if (ws < n && s[ws] == ':') {
                    p = skip_type_expr(s, ws + 1, true, false);
                    out.push_back(' ');
                }
            }
            i = p;
            continue;
        }

        out.push_back(c);
        ++i;
    }
    return out;
}

MetalityPixelFormat parse_format_string(const std::string& fmt) {
    if (fmt == "RGBA8_UNORM" || fmt == "RGBA8") return METALITY_FORMAT_RGBA8_UNORM;
    if (fmt == "RGBA8_SRGB") return METALITY_FORMAT_RGBA8_SRGB;
    if (fmt == "BGRA8_SRGB") return METALITY_FORMAT_BGRA8_SRGB;
    if (fmt == "RGB10A2_UNORM") return METALITY_FORMAT_RGB10A2_UNORM;
    if (fmt == "RG11B10_FLOAT" || fmt == "RG11B10F" || fmt == "R11G11B10F") return METALITY_FORMAT_RG11B10_FLOAT;
    if (fmt == "RGBA16_FLOAT" || fmt == "RGBA16F") return METALITY_FORMAT_RGBA16_FLOAT;
    if (fmt == "R32_FLOAT" || fmt == "R32F") return METALITY_FORMAT_R32_FLOAT;
    if (fmt == "DEPTH32_FLOAT" || fmt == "DEPTH32F") return METALITY_FORMAT_DEPTH32_FLOAT;
    if (fmt == "RG16_FLOAT" || fmt == "RG16F") return METALITY_FORMAT_RG16_FLOAT;
    if (fmt == "R16_FLOAT" || fmt == "R16F") return METALITY_FORMAT_R16_FLOAT;
    if (fmt == "R8_UNORM" || fmt == "R8") return METALITY_FORMAT_R8_UNORM;
    return METALITY_FORMAT_RGBA8_UNORM;
}

MTLPixelFormat to_mtl_fmt(MetalityPixelFormat fmt) {
    switch (fmt) {
        case METALITY_FORMAT_RGBA8_UNORM: return MTLPixelFormatRGBA8Unorm;
        case METALITY_FORMAT_RGBA8_SRGB: return MTLPixelFormatRGBA8Unorm_sRGB;
        case METALITY_FORMAT_BGRA8_SRGB: return MTLPixelFormatBGRA8Unorm_sRGB;
        case METALITY_FORMAT_RGB10A2_UNORM: return MTLPixelFormatRGB10A2Unorm;
        case METALITY_FORMAT_RG11B10_FLOAT: return MTLPixelFormatRG11B10Float;
        case METALITY_FORMAT_RGBA16_FLOAT: return MTLPixelFormatRGBA16Float;
        case METALITY_FORMAT_R32_FLOAT: return MTLPixelFormatR32Float;
        case METALITY_FORMAT_DEPTH32_FLOAT: return MTLPixelFormatDepth32Float;
        case METALITY_FORMAT_RG16_FLOAT: return MTLPixelFormatRG16Float;
        case METALITY_FORMAT_R16_FLOAT: return MTLPixelFormatR16Float;
        case METALITY_FORMAT_R8_UNORM: return MTLPixelFormatR8Unorm;
        case METALITY_FORMAT_R8_SINT: return MTLPixelFormatR8Sint;
        case METALITY_FORMAT_R32_SINT: return MTLPixelFormatR32Sint;
        case METALITY_FORMAT_RGBA32_FLOAT: return MTLPixelFormatRGBA32Float;
        case METALITY_FORMAT_RGBA16_SINT: return MTLPixelFormatRGBA16Sint;
    }
    return MTLPixelFormatRGBA16Float;
}

MetalityUpscaleMode parse_upscale_mode(const std::string& m) {
    if (m == "METALFX_TEMPORAL_DENOISED") return METALITY_UPSCALE_TEMPORAL_DENOISED;
    if (m == "METALFX_TEMPORAL") return METALITY_UPSCALE_TEMPORAL;
    if (m == "METALFX_SPATIAL") return METALITY_UPSCALE_SPATIAL;
    return METALITY_UPSCALE_OFF;
}

constexpr const char* kFullscreenQuadVertexMsl = R"(
struct _MetalityFsVertOut {
    float4 position [[position]];
};
vertex _MetalityFsVertOut vs_metality_fullscreen(uint vid [[vertex_id]]) {
    constexpr float2 pos[3] = { float2(-1.0, -1.0), float2(3.0, -1.0), float2(-1.0, 3.0) };
    _MetalityFsVertOut out;
    out.position = float4(pos[vid % 3], 0.0, 1.0);
    return out;
}
)";

constexpr const char* kTileLightCullMsl = R"(
#include <metal_stdlib>
using namespace metal;

struct MetalityFrameCull {
    float4x4 invProj;
    float4x4 proj;
    float4x4 viewRot;
    float4x4 invViewRot;
    float4x4 invViewProj;
    float4x4 prevViewProj;
    float4 camWorldPos;
    float4 sunWorldDir;
    float4 moonWorldDir;
    float4 skyColor;
    float4 fogColor;
    float4 sunriseColor;
    int4 voxelOrigin;
    uint width;
    uint height;
    float timeSeconds;
    float rainStrength;
    float thunderStrength;
    float seaLevel;
    float edrHeadroom;
    int dimensionId;
    int submergedMode;
    uint rtInstanceCount;
    uint rtHardwareActive;
    uint tonemapMode;
    float4 userParams;
    float4 tonemapParams;
    float4 lightingParams;
    float4 surfaceParams;
};

constant sampler cull_nearest_clamp(coord::normalized, address::clamp_to_edge, filter::nearest);

inline float3 cull_reconstruct_rel(constant MetalityFrameCull& f, float2 uv, float depth) {
    float4 clip = float4(uv.x * 2.0f - 1.0f, uv.y * 2.0f - 1.0f, max(depth, 1e-5f), 1.0f);
    float4 viewH = f.invProj * clip;
    float w = abs(viewH.w) > 1e-6f ? viewH.w : (viewH.w >= 0.0f ? 1e-6f : -1e-6f);
    float3 viewPos = viewH.xyz / w;
    return (f.invViewRot * float4(viewPos, 0.0f)).xyz;
}

inline uint cull_depth_slice(float viewZ) {
    return (viewZ < 6.0f) ? 0u : ((viewZ < 18.0f) ? 1u : ((viewZ < 52.0f) ? 2u : 3u));
}

inline uint eval_slice_light_key(float4 lp, float3 sMin, float3 sMax, uint li) {
    float maxR = clamp(sqrt(max(lp.w, 0.5f)) * 3.6f + 2.5f, 6.0f, 34.0f);
    float maxR2 = maxR * maxR;
    float3 c = clamp(lp.xyz, sMin, sMax);
    float3 dv = lp.xyz - c;
    float d2 = dot(dv, dv);
    if (d2 >= maxR2) {
        return 0u;
    }
    float win = 1.0f - (d2 / max(maxR2, 1e-4f));
    win *= win;
    float prio = clamp((max(lp.w, 0.5f) * win) / (d2 + 0.5f), 1e-12f, 1e6f);
    uint q = max(as_type<uint>(prio) >> 10u, 1u);
    return (q << 11u) | (li & 0x7FFu);
}

inline uint simd_bitonic_sort32_desc(uint v, uint lane) {
    for (uint k = 2u; k <= 32u; k <<= 1u) {
        bool dir = ((lane & k) == 0u);
        for (uint j = k >> 1u; j > 0u; j >>= 1u) {
            uint other = simd_shuffle_xor(v, j);
            bool is_hi_lane = ((lane & j) != 0u);
            bool want_max = (dir != is_hi_lane);
            v = want_max ? max(v, other) : min(v, other);
        }
    }
    return v;
}

inline uint simd_bitonic_merge32_desc(uint v, uint lane) {
    for (uint j = 16u; j > 0u; j >>= 1u) {
        uint other = simd_shuffle_xor(v, j);
        bool is_hi_lane = ((lane & j) != 0u);
        v = is_hi_lane ? min(v, other) : max(v, other);
    }
    return v;
}

inline uint simd_top32_merge_desc(uint a_desc, uint b_desc, uint lane) {
    uint b_asc = simd_shuffle(b_desc, 31u - lane);
    return simd_bitonic_merge32_desc(max(a_desc, b_asc), lane);
}

inline uint2 simd_top64_merge32_desc(uint aHi, uint aLo, uint b_desc, uint lane) {
    uint b_asc = simd_shuffle(b_desc, 31u - lane);
    uint newHi = simd_bitonic_merge32_desc(max(aHi, b_asc), lane);
    uint rem32 = simd_bitonic_merge32_desc(min(aHi, b_asc), lane);
    uint newLo = simd_any(aLo != 0u) ? simd_top32_merge_desc(aLo, rem32, lane) : rem32;
    return uint2(newHi, newLo);
}

inline uint2 simd_top64_merge_desc(uint aHi, uint aLo, uint bHi, uint bLo, uint lane) {
    uint2 m = simd_top64_merge32_desc(aHi, aLo, bHi, lane);
    if (simd_any(bLo != 0u)) {
        m.y = simd_top32_merge_desc(m.y, bLo, lane);
    }
    return m;
}

kernel void cs_metality_tile_light_cull(
    uint2 tgid [[threadgroup_position_in_grid]],
    uint2 lid [[thread_position_in_threadgroup]],
    uint tidx [[thread_index_in_threadgroup]],
    uint simd_lane [[thread_index_in_simdgroup]],
    uint simd_id [[simdgroup_index_in_threadgroup]],
    constant MetalityFrameCull& u [[buffer(0)]],
    device const float4* emissiveLights [[buffer(1)]],
    device uint* outTileLights [[buffer(2)]],
    texture2d<float> sceneDepthTex [[texture(0)]],
    texture2d<float> translucentDepthTex [[texture(1)]]
) {
    constexpr uint kNumSlices = 4u;
    constexpr uint kSliceStride = 64u;
    const uint tilesX = (u.width + 31u) / 32u;
    const uint tilesY = (u.height + 31u) / 32u;
    if (tgid.x >= tilesX || tgid.y >= tilesY) {
        return;
    }

    const uint lightCount = min(uint(emissiveLights[0].x + 0.5f), 2048u);
    const uint tileIdx = tgid.y * tilesX + tgid.x;
    const uint tileBase = 8u + tileIdx * (kNumSlices * kSliceStride);

    if (tileIdx == 0u && tidx == 0u) {
        outTileLights[0] = tilesX;
        outTileLights[1] = tilesY;
        outTileLights[2] = (u.width & 0xFFFFu) | ((u.height & 0xFFFFu) << 16u);
        outTileLights[3] = lightCount;
        outTileLights[4] = kNumSlices;
        outTileLights[5] = kSliceStride;
        outTileLights[6] = 0u;
        outTileLights[7] = 0u;
    }

    if (lightCount == 0u) {
        if (tidx < kNumSlices) {
            outTileLights[tileBase + tidx * kSliceStride] = 0u;
        }
        return;
    }

    uint2 px = min(tgid * 32u + lid * 2u + 1u, uint2(max(u.width, 1u) - 1u, max(u.height, 1u) - 1u));
    float2 uv = clamp((float2(px) + 0.5f) / float2(max(u.width, 1u), max(u.height, 1u)),
                      float2(0.0005f), float2(0.9995f));
    float dO = sceneDepthTex.sample(cull_nearest_clamp, uv, level(0.0f)).r;
    float dT = translucentDepthTex.sample(cull_nearest_clamp, uv, level(0.0f)).r;
    bool hasO = (dO > 1e-6f);
    bool hasT = (dT > 1e-6f) && (!hasO || dT > dO + 1e-6f);

    float3 relO = hasO ? cull_reconstruct_rel(u, uv, dO) : float3(0.0f);
    float viewZO = hasO ? max(-(u.viewRot * float4(relO, 0.0f)).z, 0.01f) : 0.0f;
    uint sliceO = hasO ? cull_depth_slice(viewZO) : 0xFFFFFFFFu;

    float3 relT = hasT ? cull_reconstruct_rel(u, uv, dT) : float3(0.0f);
    float viewZT = hasT ? max(-(u.viewRot * float4(relT, 0.0f)).z, 0.01f) : 0.0f;
    uint sliceT = hasT ? cull_depth_slice(viewZT) : 0xFFFFFFFFu;

    threadgroup float3 s_min[4][8];
    threadgroup float3 s_max[4][8];
    threadgroup float3 s_sliceMin[4];
    threadgroup float3 s_sliceMax[4];
    threadgroup uint s_activeMask;
    threadgroup uint s_topHi[8][32];
    threadgroup uint s_topLo[8][32];

    for (uint s = 0u; s < kNumSlices; ++s) {
        bool hitO = (hasO && sliceO == s);
        bool hitT = (hasT && sliceT == s);
        float3 pMin = min(hitO ? relO : float3( 1e9f), hitT ? relT : float3( 1e9f));
        float3 pMax = max(hitO ? relO : float3(-1e9f), hitT ? relT : float3(-1e9f));
        pMin.x = simd_min(pMin.x); pMin.y = simd_min(pMin.y); pMin.z = simd_min(pMin.z);
        pMax.x = simd_max(pMax.x); pMax.y = simd_max(pMax.y); pMax.z = simd_max(pMax.z);
        if (simd_lane == 0u && simd_id < 8u) {
            s_min[s][simd_id] = pMin;
            s_max[s][simd_id] = pMax;
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    if (tidx == 0u) {
        uint active = 0u;
        constexpr float slicePads[4] = { 0.65f, 0.85f, 1.25f, 2.00f };
        for (uint s = 0u; s < kNumSlices; ++s) {
            float3 bmin = float3( 1e9f);
            float3 bmax = float3(-1e9f);
            for (uint i = 0u; i < 8u; ++i) {
                bmin = min(bmin, s_min[s][i]);
                bmax = max(bmax, s_max[s][i]);
            }
            if (bmin.x <= bmax.x) {
                active |= (1u << s);
                s_sliceMin[s] = bmin - float3(slicePads[s]);
                s_sliceMax[s] = bmax + float3(slicePads[s]);
            } else {
                outTileLights[tileBase + s * kSliceStride] = 0u;
            }
        }
        s_activeMask = active;
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    const uint activeMask = s_activeMask;
    if (activeMask == 0u) {
        return;
    }

    for (uint s = 0u; s < kNumSlices; ++s) {
        if ((activeMask & (1u << s)) == 0u) {
            continue;
        }
        const float3 sliceMin = s_sliceMin[s];
        const float3 sliceMax = s_sliceMax[s];

        uint myHi = 0u;
        uint myLo = 0u;
        bool hasTop = false;
        for (uint base = 0u; base < lightCount; base += 256u) {
            uint li = base + tidx;
            uint cand = 0u;
            if (li < lightCount) {
                float4 lp = emissiveLights[1u + 2u * li];
                cand = eval_slice_light_key(lp, sliceMin, sliceMax, li);
            }
            if (simd_any(cand != 0u)) {
                uint sortedCand = simd_bitonic_sort32_desc(cand, simd_lane);
                if (!hasTop) {
                    myHi = sortedCand;
                    myLo = 0u;
                    hasTop = true;
                } else {
                    uint2 m = simd_top64_merge32_desc(myHi, myLo, sortedCand, simd_lane);
                    myHi = m.x;
                    myLo = m.y;
                }
            }
        }

        // 3-stage zero-atomic binary-tree Top-64 merge (8 -> 4 -> 2 -> 1) filling all 63 allocated slots
        if (simd_id >= 4u && simd_id < 8u) {
            s_topHi[simd_id][simd_lane] = myHi;
            s_topLo[simd_id][simd_lane] = myLo;
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);

        if (simd_id < 4u) {
            uint otherHi = s_topHi[simd_id + 4u][simd_lane];
            uint otherLo = s_topLo[simd_id + 4u][simd_lane];
            if (simd_any(otherHi != 0u)) {
                if (hasTop) {
                    uint2 m = simd_top64_merge_desc(myHi, myLo, otherHi, otherLo, simd_lane);
                    myHi = m.x;
                    myLo = m.y;
                } else {
                    myHi = otherHi;
                    myLo = otherLo;
                    hasTop = true;
                }
            }
            if (simd_id >= 2u) {
                s_topHi[simd_id][simd_lane] = myHi;
                s_topLo[simd_id][simd_lane] = myLo;
            }
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);

        if (simd_id < 2u) {
            uint otherHi = s_topHi[simd_id + 2u][simd_lane];
            uint otherLo = s_topLo[simd_id + 2u][simd_lane];
            if (simd_any(otherHi != 0u)) {
                if (hasTop) {
                    uint2 m = simd_top64_merge_desc(myHi, myLo, otherHi, otherLo, simd_lane);
                    myHi = m.x;
                    myLo = m.y;
                } else {
                    myHi = otherHi;
                    myLo = otherLo;
                    hasTop = true;
                }
            }
            if (simd_id == 1u) {
                s_topHi[1][simd_lane] = myHi;
                s_topLo[1][simd_lane] = myLo;
            }
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);

        const uint sliceBase = tileBase + s * kSliceStride;
        if (simd_id == 0u) {
            uint otherHi = s_topHi[1][simd_lane];
            uint otherLo = s_topLo[1][simd_lane];
            if (simd_any(otherHi != 0u)) {
                if (hasTop) {
                    uint2 m = simd_top64_merge_desc(myHi, myLo, otherHi, otherLo, simd_lane);
                    myHi = m.x;
                    myLo = m.y;
                } else {
                    myHi = otherHi;
                    myLo = otherLo;
                }
            }
            uint hiCnt = simd_sum((myHi != 0u) ? 1u : 0u);
            uint loCnt = simd_sum((myLo != 0u) ? 1u : 0u);
            uint finalCount = min(hiCnt + loCnt, 63u);
            if (simd_lane == 0u) {
                outTileLights[sliceBase] = finalCount;
            }
            if (simd_lane < finalCount) {
                outTileLights[sliceBase + 1u + simd_lane] = myHi & 0x7FFu;
            }
            if (simd_lane < 31u && (32u + simd_lane) < finalCount) {
                outTileLights[sliceBase + 1u + 32u + simd_lane] = myLo & 0x7FFu;
            }
        }
        threadgroup_barrier(mem_flags::mem_threadgroup);
    }
}
)";

constexpr const char* kTranslucentTileCullMsl = R"(
#include <metal_stdlib>
using namespace metal;

kernel void cs_metality_translucent_tile_cull(
    device atomic_uint* drawArgs [[buffer(0)]],
    device uint* tileList [[buffer(1)]],
    constant uint2& targetDim [[buffer(2)]],
    texture2d<float> translucentColorTex [[texture(0)]],
    texture2d<float> translucentDepthTex [[texture(1)]],
    texture2d<float> opaqueDepthTex [[texture(2)]],
    uint2 tid [[thread_position_in_threadgroup]],
    uint2 tgid [[threadgroup_position_in_grid]],
    uint simdLane [[thread_index_in_simdgroup]]
) {
    threadgroup atomic_uint tgActive;
    if (tid.x == 0u && tid.y == 0u) {
        atomic_store_explicit(&tgActive, 0u, memory_order_relaxed);
        if (tgid.x == 0u && tgid.y == 0u) {
            atomic_store_explicit(&drawArgs[0], 4u, memory_order_relaxed);
            atomic_store_explicit(&drawArgs[2], 0u, memory_order_relaxed);
            atomic_store_explicit(&drawArgs[3], 0u, memory_order_relaxed);
        }
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    uint2 basePx = tgid * 32u + tid * 2u;
    int2 trDim = max(int2(translucentColorTex.get_width(), translucentColorTex.get_height()), int2(1));
    int2 odDim = max(int2(opaqueDepthTex.get_width(), opaqueDepthTex.get_height()), int2(1));
    float2 uDim = max(float2(targetDim), float2(1.0f));
    bool sameDim = (trDim.x == int(targetDim.x) && trDim.y == int(targetDim.y) &&
                    odDim.x == int(targetDim.x) && odDim.y == int(targetDim.y));

    bool active = false;
    for (uint oy = 0u; oy < 2u && !active; ++oy) {
        for (uint ox = 0u; ox < 2u && !active; ++ox) {
            uint2 px = basePx + uint2(ox, oy);
            if (px.x >= targetDim.x || px.y >= targetDim.y) continue;
            uint2 trPx;
            uint2 odPx;
            if (sameDim) {
                trPx = px;
                odPx = px;
            } else {
                float2 uv = clamp((float2(px) + 0.5f) / uDim, float2(0.0005f), float2(0.9995f));
                trPx = uint2(clamp(int2(floor(uv * float2(trDim))), int2(0), trDim - int2(1)));
                odPx = uint2(clamp(int2(floor(uv * float2(odDim))), int2(0), odDim - int2(1)));
            }
            float4 tc = translucentColorTex.read(trPx);
            float tcMax = max(tc.a, max(tc.r, max(tc.g, tc.b)));
            if (tcMax > 0.002f) {
                active = true;
            } else {
                float tDepth = translucentDepthTex.read(trPx).r;
                if (tDepth > 1e-6f) {
                    float oDepth = opaqueDepthTex.read(odPx).r;
                    if (oDepth <= 1e-6f || tDepth > oDepth + max(tDepth * 1e-4f, 1e-7f)) {
                        active = true;
                    }
                }
            }
        }
    }

    if (simd_any(active) && simdLane == 0u) {
        atomic_store_explicit(&tgActive, 1u, memory_order_relaxed);
    }
    threadgroup_barrier(mem_flags::mem_threadgroup);

    if (tid.x == 0u && tid.y == 0u) {
        if (atomic_load_explicit(&tgActive, memory_order_relaxed) != 0u) {
            uint slot = atomic_fetch_add_explicit(&drawArgs[1], 1u, memory_order_relaxed);
            tileList[slot] = (tgid.y << 16u) | (tgid.x & 0xFFFFu);
        }
    }
}
)";

constexpr const char* kTranslucentCompositeMsl = R"(
#include <metal_stdlib>
#include <metal_raytracing>
using namespace metal;
using namespace metal::raytracing;

constant uint kTrSpecFlags [[function_constant(0)]];
constant bool kTrHasSpecFlags = is_function_constant_defined(kTrSpecFlags);
constant bool kTrUseHwRt = kTrHasSpecFlags && ((kTrSpecFlags & 0x04000000u) != 0u);

struct MetalityFrameTrans {
    float4x4 invProj;
    float4x4 proj;
    float4x4 viewRot;
    float4x4 invViewRot;
    float4x4 invViewProj;
    float4x4 prevViewProj;
    float4 camWorldPos;
    float4 sunWorldDir;
    float4 moonWorldDir;
    float4 skyColor;
    float4 fogColor;
    float4 sunriseColor;
    int4 voxelOrigin;
    uint width;
    uint height;
    float timeSeconds;
    float rainStrength;
    float thunderStrength;
    float seaLevel;
    float edrHeadroom;
    int dimensionId;
    int submergedMode;
    uint rtInstanceCount;
    uint rtHardwareActive;
    uint tonemapMode;
    float4 userParams;
    float4 tonemapParams;
    float4 lightingParams;
    float4 surfaceParams;
};

struct TransVertOut {
    float4 position [[position]];
};

vertex TransVertOut vs_metality_translucent_fs(uint vid [[vertex_id]]) {
    constexpr float2 pos[3] = { float2(-1.0f, -1.0f), float2(3.0f, -1.0f), float2(-1.0f, 3.0f) };
    TransVertOut out;
    out.position = float4(pos[vid % 3], 0.0f, 1.0f);
    return out;
}

vertex TransVertOut vs_metality_translucent_tile(
    uint vid [[vertex_id]],
    uint iid [[instance_id]],
    constant uint2& targetDim [[buffer(0)]],
    device const uint* tileList [[buffer(1)]]
) {
    uint packed = tileList[iid];
    uint tx = packed & 0xFFFFu;
    uint ty = packed >> 16u;
    float px0 = float(tx * 32u);
    float px1 = float(min(tx * 32u + 32u, targetDim.x));
    float py0 = float(ty * 32u);
    float py1 = float(min(ty * 32u + 32u, targetDim.y));
    float2 invD = 1.0f / max(float2(targetDim), float2(1.0f));
    float x0 = px0 * invD.x * 2.0f - 1.0f;
    float x1 = px1 * invD.x * 2.0f - 1.0f;
    float y0 = 1.0f - py0 * invD.y * 2.0f;
    float y1 = 1.0f - py1 * invD.y * 2.0f;
    float2 p = float2(((vid & 1u) != 0u) ? x1 : x0, ((vid & 2u) != 0u) ? y1 : y0);
    TransVertOut out;
    out.position = float4(p, 0.0f, 1.0f);
    return out;
}

constant sampler tr_nearest_clamp(coord::normalized, address::clamp_to_edge, filter::nearest);
constant sampler tr_linear_clamp(coord::normalized, address::clamp_to_edge, filter::linear);
constant sampler tr_linear_repeat(coord::normalized, address::repeat, filter::linear);
constant sampler tr_shadow_cmp(coord::normalized, address::clamp_to_edge, filter::linear, compare_func::less_equal);

inline float tr_luminance(float3 c) {
    return dot(c, float3(0.2126f, 0.7152f, 0.0722f));
}

inline float3 tr_srgb_to_lin(float3 c) {
    return pow(max(c, float3(1e-6f)), float3(2.2f));
}

inline bool tr_in_voxel_bounds(int3 c) {
    return (c.x >= 0 && c.x < 512 && c.y >= 0 && c.y < 128 && c.z >= 0 && c.z < 512);
}

inline uint tr_voxel_idx(int3 c) {
    return uint((c.y * 512 + c.z) * 512 + c.x);
}

inline bool tr_is_opaque_shadow_voxel(uint tag) {
    return (tag >= 1u && tag <= 7u && tag != 3u) || (tag == 12u);
}

inline int2 tr_sample_top_solid_opaque(device const uint* vGrid, int gx, int gz) {
    if (gx < 0 || gx >= 512 || gz < 0 || gz >= 512) return int2(-10000, -10000);
    uint col = uint(gz) * 512u + uint(gx);
    uint word = vGrid[8421376u + (col >> 1u)];
    uint raw16 = (word >> ((col & 1u) * 16u)) & 0xFFFFu;
    uint solidRaw = raw16 & 0x0FFFu;
    if (solidRaw == 0u) return int2(-10000, -10000);
    int solidY = int(solidRaw) - 1024;
    int leafOff = int((raw16 >> 12u) & 0xFu) * 2;
    return int2(solidY, solidY + leafOff);
}

inline float3 tr_reconstruct_view_pos(constant MetalityFrameTrans& f, float2 uv, float depth) {
    float4 clip = float4(uv.x * 2.0f - 1.0f, uv.y * 2.0f - 1.0f, max(depth, 1e-5f), 1.0f);
    float4 viewH = f.invProj * clip;
    float w = abs(viewH.w) > 1e-6f ? viewH.w : (viewH.w >= 0.0f ? 1e-6f : -1e-6f);
    return viewH.xyz / w;
}

inline float3 tr_reconstruct_rel(constant MetalityFrameTrans& f, float2 uv, float depth) {
    return (f.invViewRot * float4(tr_reconstruct_view_pos(f, uv, depth), 0.0f)).xyz;
}

inline float2 tr_sky_dir_to_lut_uv(float3 dir) {
    float3 d = normalize(dir);
    float phi = atan2(d.z, d.x);
    float u = phi * (1.0f / 6.28318530f) + 0.5f;
    float lat = asin(clamp(d.y, -1.0f, 1.0f));
    float signLat = (lat >= 0.0f) ? 1.0f : -1.0f;
    float v = 0.5f + 0.5f * signLat * sqrt(abs(lat) * (2.0f / 3.14159265f));
    v = clamp(v, 0.5f / 96.0f, 95.5f / 96.0f);
    return float2(u, v);
}

inline float tr_eval_sky_open(device const uint* vGrid, int3 vOrg, float3 worldP, float3 nrm, bool fastMode) {
    float3 gp = worldP - float3(vOrg);
    int gx = int(floor(gp.x)), gz = int(floor(gp.z));
    if (gx < 0 || gx >= 512 || gz < 0 || gz >= 512) return 1.0f;
    int2 topC = tr_sample_top_solid_opaque(vGrid, gx, gz);
    float sY = worldP.y + 0.15f;
    float zVis = (topC.x > -9000) ? (1.0f - smoothstep(0.15f, 1.25f, float(topC.x) - sY)) : 1.0f;
    float horizAcc = 0.0f;
    constexpr float2 dirs[8] = {
        float2(2.2f, 0.9f), float2(-0.9f, 2.2f), float2(-2.2f, -0.9f), float2(0.9f, -2.2f),
        float2(4.4f, 4.4f), float2(-4.4f, 4.4f), float2(-4.4f, -4.4f), float2(4.4f, -4.4f)
    };
    constexpr float invR[8] = {
        1.0f / 2.38f, 1.0f / 2.38f, 1.0f / 2.38f, 1.0f / 2.38f,
        1.0f / 6.22f, 1.0f / 6.22f, 1.0f / 6.22f, 1.0f / 6.22f
    };
    int startIdx = fastMode ? 4 : 0;
    for (int i = startIdx; i < 8; ++i) {
        int hx = clamp(gx + int(round(dirs[i].x)), 0, 511);
        int hz = clamp(gz + int(round(dirs[i].y)), 0, 511);
        int2 th = tr_sample_top_solid_opaque(vGrid, hx, hz);
        float slope = (th.x > -9000) ? max((float(th.x) - sY) * invR[i], 0.0f) : 0.0f;
        float sinH = slope * rsqrt(1.0f + slope * slope);
        horizAcc += clamp(1.0f - sinH, 0.0f, 1.0f);
    }
    float avgHoriz = horizAcc * (fastMode ? 0.25f : 0.125f);
    return clamp(avgHoriz * mix(0.64f, 1.0f, zVis) * (0.72f + 0.28f * clamp(nrm.y, -0.5f, 1.0f)), 0.02f, 1.0f);
}

inline float tr_eval_soft_sky_open_fast(device const uint* vGrid, int3 vOrg, float3 worldP) {
    float2 gp = (worldP.xz - float2(float(vOrg.x), float(vOrg.z))) - float2(0.5f, 0.5f);
    int2 g0 = int2(floor(gp));
    float2 fr = gp - float2(g0);
    float wyThresh = worldP.y + 0.35f;
    int y00 = tr_sample_top_solid_opaque(vGrid, g0.x, g0.y).x;
    int y10 = tr_sample_top_solid_opaque(vGrid, g0.x + 1, g0.y).x;
    int y01 = tr_sample_top_solid_opaque(vGrid, g0.x, g0.y + 1).x;
    int y11 = tr_sample_top_solid_opaque(vGrid, g0.x + 1, g0.y + 1).x;
    float o00 = (y00 > -9000 && float(y00) > wyThresh) ? 0.0f : 1.0f;
    float o10 = (y10 > -9000 && float(y10) > wyThresh) ? 0.0f : 1.0f;
    float o01 = (y01 > -9000 && float(y01) > wyThresh) ? 0.0f : 1.0f;
    float o11 = (y11 > -9000 && float(y11) > wyThresh) ? 0.0f : 1.0f;
    float softSolid = saturate(mix(mix(o00, o10, fr.x), mix(o01, o11, fr.x), fr.y));
    if (softSolid >= 0.995f) {
        return 1.0f;
    }
    int gx = int(floor(worldP.x)) - vOrg.x;
    int gz = int(floor(worldP.z)) - vOrg.z;
    constexpr int2 kC4[4] = { int2(3, 0), int2(-3, 0), int2(0, 3), int2(0, -3) };
    float porchOpen = 0.0f;
    for (int i = 0; i < 4; ++i) {
        int hx = clamp(gx + kC4[i].x, 0, 511);
        int hz = clamp(gz + kC4[i].y, 0, 511);
        int topH = tr_sample_top_solid_opaque(vGrid, hx, hz).x;
        if (topH <= -9000 || float(topH) <= worldP.y + 1.35f) {
            porchOpen += 0.14f;
        }
    }
    return saturate(mix(clamp(porchOpen, 0.04f, 0.56f), 1.0f, softSolid));
}

inline float tr_sample_csm_pcf(
    depth2d<float> shadowAtlas,
    device const float4* sMats,
    int ci,
    float3 sampleRelPos,
    float3 surfNormal,
    float ndotl,
    int tapCount
) {
    float4 r0 = (ci == 0) ? sMats[0] : ((ci == 1) ? sMats[4] : sMats[9]);
    float4 r1 = (ci == 0) ? sMats[1] : ((ci == 1) ? sMats[5] : sMats[10]);
    float4 r2 = (ci == 0) ? sMats[2] : ((ci == 1) ? sMats[6] : sMats[11]);
    float invRes = sMats[8].z;
    float uScale = 1.0f / max(sMats[8].w, 1.0f);
    float4 sp = float4(sampleRelPos, 1.0f);
    float ndcX = dot(r0, sp), ndcY = dot(r1, sp), zRef = dot(r2, sp);
    if (abs(ndcX) >= 0.99f || abs(ndcY) >= 0.99f || zRef <= 0.002f || zRef >= 0.998f) return -1.0f;
    float uLoc = ndcX * 0.5f + 0.5f;
    float vLoc = 0.5f - ndcY * 0.5f;
    float uBase = float(ci) * uScale;
    float pad = max(2.0f * invRes, 0.0012f);
    float cascadeBiasScale = (ci == 0) ? 1.0f : ((ci == 1) ? 1.35f : 1.75f);
    float zEps = (0.00018f + 0.00028f * (1.0f - saturate(ndotl))) * cascadeBiasScale;
    if (tapCount <= 1) {
        float uT = clamp(uLoc, pad, 1.0f - pad);
        float vT = clamp(vLoc, pad, 1.0f - pad);
        return shadowAtlas.sample_compare(tr_shadow_cmp, float2(uBase + uT * uScale, vT), saturate(zRef - zEps));
    }
    float halfM = (ci == 0) ? max(sMats[8].x, 12.0f) : ((ci == 1) ? max(sMats[8].y, 48.0f) : max(sMats[13].x, 120.0f));
    float invWorldSpan = 1.0f / (2.0f * halfM);
    float rad = clamp(0.045f * invWorldSpan, 1.10f * invRes, 1.85f * invRes);
    float zHalfM = (ci == 0) ? max(sMats[13].y, 60.0f) : ((ci == 1) ? max(sMats[13].z, 100.0f) : max(sMats[13].w, 160.0f));
    float nr = dot(surfNormal, r0.xyz) * halfM;
    float nu = dot(surfNormal, r1.xyz) * halfM;
    float nl = max(-dot(surfNormal, r2.xyz) * (2.0f * zHalfM), 0.18f);
    float planeScale = halfM / (zHalfM * nl);
    float maxTapDz = (2.0f * halfM * rad / zHalfM) * 1.5f;
    float fixedPhi = 0.392699f;
    int effTaps = clamp(tapCount, 2, 5);
    float acc = 0.0f;
    for (int i = 0; i < 5; ++i) {
        if (i >= effTaps) break;
        float2 vo = float2(0.0f);
        if (i > 0) {
            if (effTaps == 4) {
                if (i == 1) vo = float2(0.377964f, 0.156558f);
                else if (i == 2) vo = float2(-0.637806f, 0.302629f);
                else vo = float2(0.556134f, -0.712423f);
            } else {
                float vr = sqrt((float(i - 1) + 0.5f) / float(effTaps - 1));
                float th = float(i - 1) * 2.39996323f + fixedPhi;
                vo = float2(cos(th), sin(th)) * vr;
            }
            vo *= rad;
        }
        float uT = clamp(uLoc + vo.x, pad, 1.0f - pad);
        float vT = clamp(vLoc + vo.y, pad, 1.0f - pad);
        float dzPlane = clamp(planeScale * (vo.x * nr - vo.y * nu), -maxTapDz, maxTapDz);
        float cmpRef = saturate(zRef + dzPlane - zEps);
        acc += shadowAtlas.sample_compare(tr_shadow_cmp, float2(uBase + uT * uScale, vT), cmpRef);
    }
    return acc / float(effTaps);
}

inline float tr_eval_far_hm_shadow(
    device const uint* vGrid,
    int3 vOrg,
    float3 startWorld,
    float3 sunDir
) {
    float fvis = 1.0f;
    constexpr float dSteps[6] = { 2.0f, 5.0f, 10.0f, 18.0f, 32.0f, 56.0f };
    for (int i = 0; i < 6; ++i) {
        float3 wp = startWorld + sunDir * dSteps[i];
        int hx = int(floor(wp.x)) - vOrg.x;
        int hz = int(floor(wp.z)) - vOrg.z;
        int2 th = tr_sample_top_solid_opaque(vGrid, hx, hz);
        if (th.x > -9000 && float(th.x) - 0.15f > wp.y) return 0.0f;
        if (th.y > th.x && float(th.y) - 0.15f > wp.y) fvis *= 0.72f;
    }
    return fvis;
}

inline float tr_sun_shadow_voxel_dda(
    device const uint* vGrid,
    int3 vOrg,
    float3 startWorld,
    float3 sunDir,
    float pixelDist
) {
    if (sunDir.y <= 0.002f) return 0.0f;
    if (pixelDist >= 62.0f) {
        return tr_eval_far_hm_shadow(vGrid, vOrg, startWorld, sunDir);
    }
    float vis = 1.0f;
    float3 pos = startWorld - float3(vOrg);
    int3 cell = int3(floor(pos));
    int3 startCell = cell;
    float3 invDir = float3(
        abs(sunDir.x) > 1e-5f ? 1.0f / sunDir.x : 1e5f,
        abs(sunDir.y) > 1e-5f ? 1.0f / sunDir.y : 1e5f,
        abs(sunDir.z) > 1e-5f ? 1.0f / sunDir.z : 1e5f
    );
    int3 stepV = int3(sunDir.x >= 0.0f ? 1 : -1, sunDir.y >= 0.0f ? 1 : -1, sunDir.z >= 0.0f ? 1 : -1);
    float3 tMax = (float3(cell) + float3(stepV.x > 0 ? 1.0f : 0.0f, stepV.y > 0 ? 1.0f : 0.0f, stepV.z > 0 ? 1.0f : 0.0f) - pos) * invDir;
    float3 tDelta = abs(invDir);
    float dist = 0.0f;
    bool ddaBlocked = false;
    for (int iter = 0; iter < 28; ++iter) {
        if (!tr_in_voxel_bounds(cell) || dist > 34.0f) break;
        if (any(cell != startCell) && dist > 0.04f) {
            uint idx = tr_voxel_idx(cell);
            uint b = (vGrid[idx >> 2u] >> ((idx & 3u) * 8u)) & 0xFFu;
            if (b != 0u) {
                uint tag = (b >> 4u) & 0xFu;
                uint sub = b & 0xFu;
                if (tag == 2u) {
                    vis *= 0.55f;
                    if (vis <= 0.05f) {
                        vis = 0.0f;
                        ddaBlocked = true;
                        break;
                    }
                } else if (tag != 8u && tag != 3u) {
                    bool isCaster = tr_is_opaque_shadow_voxel(tag) || (tag == 15u) || (tag == 14u && sub >= 1u && sub <= 13u);
                    if (isCaster) {
                        vis = 0.0f;
                        ddaBlocked = true;
                        break;
                    }
                }
            }
        }
        if (tMax.x < tMax.y) {
            if (tMax.x < tMax.z) { dist = tMax.x; tMax.x += tDelta.x; cell.x += stepV.x; }
            else { dist = tMax.z; tMax.z += tDelta.z; cell.z += stepV.z; }
        } else {
            if (tMax.y < tMax.z) { dist = tMax.y; tMax.y += tDelta.y; cell.y += stepV.y; }
            else { dist = tMax.z; tMax.z += tDelta.z; cell.z += stepV.z; }
        }
    }
    if (!ddaBlocked && vis > 0.005f) {
        // Far heightmap catch for tall towers/mountains beyond the 28-step DDA exit
        constexpr float hSteps[6] = { 12.0f, 22.0f, 36.0f, 54.0f, 78.0f, 108.0f };
        for (int i = 0; i < 6; ++i) {
            float t = hSteps[i];
            if (t <= dist) continue;
            float3 wp = startWorld + sunDir * t;
            int hx = int(floor(wp.x)) - vOrg.x;
            int hz = int(floor(wp.z)) - vOrg.z;
            int2 th = tr_sample_top_solid_opaque(vGrid, hx, hz);
            if (th.x > -9000 && float(th.x) - 0.15f > wp.y) { vis = 0.0f; break; }
            if (th.y > th.x && float(th.y) - 0.15f > wp.y) vis *= 0.72f;
        }
    }
    if (pixelDist > 46.0f) {
        float farHmVis = tr_eval_far_hm_shadow(vGrid, vOrg, startWorld, sunDir);
        vis = mix(vis, farHmVis, smoothstep(46.0f, 62.0f, pixelDist));
    }
    return vis;
}

inline float4 tr_trace_glass_ssr(
    constant MetalityFrameTrans& u,
    texture2d<float> opaqueDepthTex,
    texture2d<float> hdrBgTex,
    float3 relPos,
    float3 reflDir,
    float3 surfNormal,
    float2 fragPx,
    int maxSteps
) {
    float3 reflView = (u.viewRot * float4(reflDir, 0.0f)).xyz;
    float backFade = smoothstep(-0.985f, -0.78f, -reflView.z);
    if (backFade <= 0.01f) {
        return float4(0.0f);
    }
    float3 startView = (u.viewRot * float4(relPos + surfNormal * 0.03f, 0.0f)).xyz;
    float startZ = -startView.z;
    if (startZ <= 0.08f) {
        return float4(0.0f);
    }
    float maxRayDist = 200.0f;
    const float nearClipZ = 0.24f;
    if (reflView.z > 1e-5f) {
        maxRayDist = min(maxRayDist, (startZ - nearClipZ) / reflView.z);
    }
    if (maxRayDist <= 0.05f) {
        return float4(0.0f);
    }

    float4 clip0 = u.proj * float4(startView, 1.0f);
    float4 clip1 = u.proj * float4(startView + reflView * maxRayDist, 1.0f);
    if (clip0.w <= 0.08f || clip1.w <= 0.08f) {
        return float4(0.0f);
    }
    float invW0 = 1.0f / max(clip0.w, 1e-4f);
    float invW1 = 1.0f / max(clip1.w, 1e-4f);
    float2 uv0 = clip0.xy * invW0 * 0.5f + 0.5f;
    float2 uv1 = clip1.xy * invW1 * 0.5f + 0.5f;
    if (uv0.x <= 0.0025f || uv0.x >= 0.9975f || uv0.y <= 0.0025f || uv0.y >= 0.9975f) {
        return float4(0.0f);
    }

    float2 dUv = uv1 - uv0;
    float sMax = 1.0f;
    if (abs(dUv.x) > 1e-6f) {
        float tx = ((dUv.x > 0.0f ? 0.998f : 0.002f) - uv0.x) / dUv.x;
        sMax = min(sMax, tx);
    }
    if (abs(dUv.y) > 1e-6f) {
        float ty = ((dUv.y > 0.0f ? 0.998f : 0.002f) - uv0.y) / dUv.y;
        sMax = min(sMax, ty);
    }
    if (sMax <= 1e-5f) {
        return float4(0.0f);
    }

    const float tMin = 0.045f;
    float denomMin = tMin * (invW0 - invW1) + maxRayDist * invW1;
    float sMin = (abs(denomMin) > 1e-6f) ? clamp((tMin * invW0) / denomMin, 0.0f, sMax * 0.45f) : 0.0f;
    if (sMax <= sMin + 1e-5f) {
        return float4(0.0f);
    }

    int2 odDim = max(int2(opaqueDepthTex.get_width(), opaqueDepthTex.get_height()), int2(1));
    float pixLen = length(dUv * (sMax - sMin) * float2(odDim));
    int stepCap = clamp(maxSteps, 16, 96);
    int stepCount = (pixLen < 4.0f) ? min(stepCap, 32) : clamp(int(ceil(pixLen * 1.15f)), 24, stepCap);

    float3 reflViewNrm = (u.viewRot * float4(surfNormal, 0.0f)).xyz;
    const bool allowTowardCross = (reflView.z > 0.0f);
    float ign = fract(52.9829189f * fract(dot(fragPx, float2(0.06711056f, 0.00583715f))));

    float prevS = sMin;
    float prevT = 0.0f;
    float2 prevUv = float2(-1.0f);
    bool prevInFront = true;
    bool prevCanHit = false;
    float prevDiff = -1.0f;
    float prevSceneZ = 1e9f;
    float3 hitUvDepth = float3(-1.0f, -1.0f, 0.0f);
    float hitThickConf = 1.0f;
    float hitHdC = 0.0f;
    float hitHdMaxDiff = 0.0f;
    bool found = false;

    float uPrev = 0.0f;
    for (int i = 0; i < 96; ++i) {
        if (i >= stepCount) break;
        float uJitter = (float(i) + 0.35f + ign * 0.30f) / float(stepCount);
        float uStep = (i + 1 == stepCount) ? 1.0f : clamp(uJitter, uPrev + 1e-4f, 1.0f);
        uPrev = uStep;
        float curS = (i + 1 == stepCount) ? sMax : min(sMin + (sMax - sMin) * (uStep * (0.28f + 0.72f * uStep)), sMax);
        float2 pUv = uv0 + dUv * curS;
        float curInvW = mix(invW0, invW1, curS);
        float curT = (curS * maxRayDist * invW1) / max(curInvW, 1e-6f);
        float rayZ = -(startView.z + reflView.z * curT);

        int2 gPx = clamp(int2(floor(pUv * float2(odDim))), int2(0), odDim - int2(1));
        float gD = opaqueDepthTex.read(uint2(gPx)).r;
        bool isSkySample = (gD <= 1e-6f);
        bool canHit = false;
        bool sampleInFront = true;
        float curDiff = -1.0f;
        float curSceneZ = 1e9f;
        if (!isSkySample) {
            float3 gView = tr_reconstruct_view_pos(u, (float2(gPx) + 0.5f) / float2(odDim), gD);
            curSceneZ = -gView.z;
            float rawDiff = rayZ - curSceneZ;
            sampleInFront = (rawDiff <= 0.0f);
            if (dot(gView - startView, reflViewNrm) >= 0.04f) {
                canHit = true;
                curDiff = rawDiff;
            }
        }
        float stepLen = max(curT - prevT, 0.04f);
        float bracketThick = clamp(max(0.38f, stepLen * 1.65f + curT * 0.045f), 0.38f, 6.0f);
        float towardFactor = smoothstep(0.0f, 0.55f, reflView.z);
        float towardCap = clamp(max(0.50f, stepLen * 1.20f + curT * 0.042f), 0.50f, 3.5f);
        float frontCrossThick = mix(bracketThick, min(bracketThick, towardCap), towardFactor);
        bool occluderReentry = (!prevInFront && !isSkySample && (curSceneZ > prevSceneZ + 0.35f));
        bool frontCross = ((prevInFront || occluderReentry) && canHit && curDiff > 0.0f && curDiff < frontCrossThick);
        float backToFrontPrevMax = clamp(bracketThick * 2.8f, 3.0f, 10.0f);
        float backToFrontCurMax = clamp(bracketThick * 2.2f, 2.5f, 8.0f);
        bool backToFront = (reflView.z > -0.04f) && prevCanHit && prevDiff > 0.0f && prevDiff < backToFrontPrevMax && !isSkySample && sampleInFront && canHit && (-curDiff) < backToFrontCurMax;
        bool towardExitToSky = allowTowardCross && prevCanHit && prevDiff > 0.0f && prevDiff < frontCrossThick && isSkySample;
        bool grazeExitToSky = isSkySample && prevCanHit && prevDiff <= 0.0f && (-prevDiff) < max(0.35f, stepLen * 0.85f);
        if (frontCross || backToFront || towardExitToSky || grazeExitToSky) {
            float sLo = prevS;
            float sHi = curS;
            bool bisectToward = (backToFront || towardExitToSky);
            bool bisectGraze = (!bisectToward && grazeExitToSky);
            bool usePrevInit = towardExitToSky || (backToFront && abs(prevDiff) < abs(curDiff));
            float bestT = usePrevInit ? prevT : curT;
            float2 bestUv = (usePrevInit && prevUv.x >= 0.0f) ? prevUv : pUv;
            float bestDiff = usePrevInit ? prevDiff : curDiff;
            float bestAbsDiff = bisectGraze ? 1e9f : abs(bestDiff);
            bool bisectFoundCross = !bisectGraze;
            for (int b = 0; b < 5; ++b) {
                float sMid = 0.5f * (sLo + sHi);
                float2 mUv = uv0 + dUv * sMid;
                float mInvW = mix(invW0, invW1, sMid);
                float mT = (sMid * maxRayDist * invW1) / max(mInvW, 1e-6f);
                float mRayZ = -(startView.z + reflView.z * mT);
                int2 mPx = clamp(int2(floor(mUv * float2(odDim))), int2(0), odDim - int2(1));
                float mD = opaqueDepthTex.read(uint2(mPx)).r;
                if (mD > 1e-6f) {
                    float3 mgView = tr_reconstruct_view_pos(u, (float2(mPx) + 0.5f) / float2(odDim), mD);
                    float md = mRayZ - (-mgView.z);
                    bool mPlaneOk = (dot(mgView - startView, reflViewNrm) >= 0.04f);
                    if (bisectToward) {
                        if (mPlaneOk && abs(md) < bestAbsDiff) {
                            bestAbsDiff = abs(md);
                            bestDiff = md;
                            bestT = mT;
                            bestUv = mUv;
                        }
                        if (md > 0.0f) sLo = sMid; else sHi = sMid;
                    } else {
                        if (mPlaneOk && md > 0.0f && md < frontCrossThick) {
                            bisectFoundCross = true;
                            if (md < bestAbsDiff) {
                                bestAbsDiff = md;
                                bestDiff = md;
                                bestT = mT;
                                bestUv = mUv;
                            }
                            sHi = sMid;
                        } else {
                            sLo = sMid;
                        }
                    }
                } else {
                    if (bisectToward || bisectGraze) {
                        sHi = sMid;
                    } else {
                        sLo = sMid;
                    }
                }
            }
            if (bisectFoundCross) {
                int2 hPx = clamp(int2(floor(bestUv * float2(odDim))), int2(0), odDim - int2(1));
                float hdC = opaqueDepthTex.read(uint2(hPx)).r;
                if (hdC > 1e-6f) {
                    int2 pxL = int2(max(hPx.x - 1, 0), hPx.y);
                    int2 pxR = int2(min(hPx.x + 1, odDim.x - 1), hPx.y);
                    int2 pxD = int2(hPx.x, max(hPx.y - 1, 0));
                    int2 pxU = int2(hPx.x, min(hPx.y + 1, odDim.y - 1));
                    float hdL = opaqueDepthTex.read(uint2(pxL)).r;
                    float hdR = opaqueDepthTex.read(uint2(pxR)).r;
                    float hdD = opaqueDepthTex.read(uint2(pxD)).r;
                    float hdU = opaqueDepthTex.read(uint2(pxU)).r;
                    float hdMaxDiff = max(max(abs(hdL - hdC), abs(hdR - hdC)), max(abs(hdD - hdC), abs(hdU - hdC)));
                    float tolH = max(hdC * 0.03f, 5e-6f);
                    bool isSilhouetteEdge = (hdMaxDiff > max(hdC * 0.04f, 5e-6f));
                    bool vL = (pxL.x < hPx.x) && (hdL > 1e-6f) && (abs(hdL - hdC) <= tolH);
                    bool vR = (pxR.x > hPx.x) && (hdR > 1e-6f) && (abs(hdR - hdC) <= tolH);
                    bool vD = (pxD.y < hPx.y) && (hdD > 1e-6f) && (abs(hdD - hdC) <= tolH);
                    bool vU = (pxU.y > hPx.y) && (hdU > 1e-6f) && (abs(hdU - hdC) <= tolH);
                    float3 pC = tr_reconstruct_view_pos(u, (float2(hPx) + 0.5f) / float2(odDim), hdC);
                    float3 pCWorld = (u.invViewRot * float4(pC, 0.0f)).xyz;
                    bool yUpIsPlus = ((u.proj * float4((u.viewRot * float4(0.0f, 1.0f, 0.0f, 0.0f)).xyz, 0.0f)).y >= 0.0f);
                    float hdSkyTop = yUpIsPlus ? hdU : hdD;
                    float hdBodyBot = yUpIsPlus ? hdD : hdU;
                    bool vBodyBot = yUpIsPlus ? vD : vU;
                    bool topEdgeBackface = (reflDir.y > 0.05f) && (pCWorld.y < -0.05f)
                                        && (hdSkyTop <= 1e-6f) && vBodyBot && (hdBodyBot > hdC + hdC * 3e-4f);
                    float normalConf = topEdgeBackface ? 0.0f : 1.0f;
                    float pixelDz = 0.0f;
                    if (!topEdgeBackface && (vL || vR) && (vD || vU)) {
                        float3 dx = (vR && (!vL || abs(hdR - hdC) < abs(hdL - hdC)))
                            ? (tr_reconstruct_view_pos(u, (float2(pxR) + 0.5f) / float2(odDim), hdR) - pC)
                            : (pC - tr_reconstruct_view_pos(u, (float2(pxL) + 0.5f) / float2(odDim), hdL));
                        float3 dy = (vU && (!vD || abs(hdU - hdC) < abs(hdD - hdC)))
                            ? (tr_reconstruct_view_pos(u, (float2(pxU) + 0.5f) / float2(odDim), hdU) - pC)
                            : (pC - tr_reconstruct_view_pos(u, (float2(pxD) + 0.5f) / float2(odDim), hdD));
                        pixelDz = max(abs(dx.z), abs(dy.z));
                        float lx2 = dot(dx, dx), ly2 = dot(dy, dy);
                        if (lx2 > 1e-18f && ly2 > 1e-18f) {
                            float3 rawN = cross(dx * rsqrt(lx2), dy * rsqrt(ly2));
                            float ln2 = dot(rawN, rawN);
                            if (ln2 > 1e-6f) {
                                float3 hitViewNrm = rawN * rsqrt(ln2);
                                if (dot(hitViewNrm, -pC) < 0.0f) hitViewNrm = -hitViewNrm;
                                float dNR = dot(hitViewNrm, reflView);
                                normalConf = isSilhouetteEdge
                                    ? (1.0f - smoothstep(-0.02f, 0.14f, dNR))
                                    : (1.0f - smoothstep(0.18f, 0.45f, dNR));
                            }
                        }
                    }
                    float refinedStep = stepLen * 0.0625f;
                    float tightThick = max(0.12f, refinedStep * 2.2f + bestT * 0.022f);
                    float surfTightThick = isSilhouetteEdge
                        ? tightThick
                        : max(tightThick, min(pixelDz * 1.15f + 0.04f, 0.42f));
                    bool minTravelOk = (bestT > 0.14f) || (bestT > 0.07f && abs(bestDiff) < 0.05f);
                    if (abs(bestDiff) < surfTightThick && normalConf > 0.01f && minTravelOk) {
                        hitUvDepth = float3(bestUv, bestT);
                        hitThickConf = (1.0f - smoothstep(surfTightThick * 0.72f, surfTightThick, abs(bestDiff))) * normalConf;
                        hitHdC = hdC;
                        hitHdMaxDiff = hdMaxDiff;
                        found = true;
                        break;
                    }
                }
            }
        }
        prevInFront = sampleInFront;
        prevCanHit = canHit;
        prevDiff = curDiff;
        prevSceneZ = curSceneZ;
        prevS = curS;
        prevT = curT;
        prevUv = pUv;
    }

    if (!found) {
        return float4(0.0f);
    }

    float2 hUv = hitUvDepth.xy;
    int2 hPx = clamp(int2(floor(hUv * float2(odDim))), int2(0), odDim - int2(1));
    float3 hitCol = (hitHdMaxDiff > max(hitHdC * 0.035f, 5e-6f))
        ? hdrBgTex.sample(tr_nearest_clamp, (float2(hPx) + 0.5f) / float2(odDim), level(0.0f)).rgb
        : hdrBgTex.sample(tr_linear_clamp, hUv, level(0.0f)).rgb;
    float hitLum = tr_luminance(hitCol);
    if (hitLum > 6.5f) {
        hitCol *= 6.5f / hitLum;
    }
    float2 edge = abs(hUv * 2.0f - 1.0f);
    float edgeFade = saturate(1.0f - smoothstep(0.95f, 0.998f, max(edge.x, edge.y)));
    float rangeFade = 1.0f - smoothstep(145.0f, 198.0f, hitUvDepth.z);
    float distFade = exp(-hitUvDepth.z * 0.0032f) * rangeFade;
    float hitViewZ = -(startView.z + reflView.z * hitUvDepth.z);
    float nearFade = smoothstep(0.24f, 0.55f, hitViewZ);
    float conf = clamp(edgeFade * distFade * hitThickConf * backFade * nearFade, 0.0f, 1.0f);
    return float4(max(hitCol, float3(0.0f)), conf);
}

inline float3 tr_sample_sky_cloud_refl(
    constant MetalityFrameTrans& u,
    texture2d<float> opaqueDepthTex,
    texture2d<float> hdrBgTex,
    texture2d<half> skyReflLut,
    float3 relPos,
    float3 reflDir
) {
    return max(float3(skyReflLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(float3(reflDir.x, max(reflDir.y, 0.01f), reflDir.z))).rgb), float3(0.0f));
}

inline float3 tr_decode_bvh_face_nrm(uint fdir) {
    if (fdir == 0u) return float3(-1.0f,  0.0f,  0.0f);
    if (fdir == 1u) return float3( 1.0f,  0.0f,  0.0f);
    if (fdir == 2u) return float3( 0.0f, -1.0f,  0.0f);
    if (fdir == 3u) return float3( 0.0f,  1.0f,  0.0f);
    if (fdir == 4u) return float3( 0.0f,  0.0f, -1.0f);
    return float3(0.0f, 0.0f, 1.0f);
}

inline float3 tr_trace_glass_bvh_refl(
    constant MetalityFrameTrans& u,
    instance_acceleration_structure sceneTlas,
    device const uint* quadMeta,
    device const uint* instanceMetaOffsets,
    device const uint* vGrid,
    int3 vOrg,
    device const float4* eLights,
    texture2d<half> skyReflLut,
    float3 relPos,
    float3 reflDir,
    float3 reflNrm,
    float3 directCol,
    float3 skyAmb,
    float3 keyDir,
    float skyOpen,
    float nightFactor
) {
    intersector<triangle_data, instancing> inter;
    inter.assume_geometry_type(geometry_type::triangle);
    inter.accept_any_intersection(false);

    ray rray;
    rray.origin = relPos + reflNrm * 0.04f;
    rray.direction = reflDir;
    rray.min_distance = 0.04f;
    rray.max_distance = 160.0f;
    auto rhit = inter.intersect(rray, sceneTlas);
    if (rhit.type != intersection_type::none && rhit.distance < 0.16f) {
        uint qPre = instanceMetaOffsets[rhit.instance_id] + (rhit.primitive_id >> 1u);
        uint fPre = quadMeta[qPre] & 7u;
        if (dot(tr_decode_bvh_face_nrm(fPre), reflDir) > 0.15f) {
            rray.origin = rray.origin + reflDir * (rhit.distance + 0.04f);
            rhit = inter.intersect(rray, sceneTlas);
        }
    }

    if (rhit.type == intersection_type::none) {
        float3 skySample = float3(skyReflLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(float3(reflDir.x, max(reflDir.y, 0.015f), reflDir.z))).rgb);
        if (u.dimensionId != 0) {
            return max(float3(skyReflLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(reflDir)).rgb), float3(0.0f));
        }
        float skyMissW = smoothstep(0.04f, 0.35f, skyOpen) * smoothstep(-0.18f, 0.06f, reflDir.y) * (1.0f - nightFactor * 0.25f);
        float3 enclosedAmb = skyAmb * 0.45f + float3(0.008f, 0.011f, 0.016f);
        return max(mix(enclosedAmb, skySample, skyMissW), float3(0.0f));
    }

    uint qIdx = instanceMetaOffsets[rhit.instance_id] + (rhit.primitive_id >> 1u);
    uint meta = quadMeta[qIdx];
    uint fdir = meta & 7u;
    bool hitIsFoliage = ((meta & 0x80u) != 0u);
    float hitEmit = float((meta >> 3u) & 0xFu) / 15.0f;
    float3 hitAlbedo = float3(float((meta >> 8u) & 0xFFu),
                              float((meta >> 16u) & 0xFFu),
                              float((meta >> 24u) & 0xFFu)) / 255.0f * 0.85f + 0.06f;
    float3 hitNrm = tr_decode_bvh_face_nrm(fdir);
    float backScale = 1.0f;
    if (dot(reflDir, hitNrm) > 0.0f) {
        hitNrm = -hitNrm;
        backScale = hitIsFoliage ? 1.0f : 0.78f;
    }

    float3 hitPos = rray.origin + reflDir * rhit.distance + hitNrm * 0.04f;
    float hitSunVis = (u.dimensionId == -1) ? 0.35f : 0.0f;
    if (u.dimensionId != -1 && dot(hitNrm, keyDir) > 0.04f) {
        intersector<triangle_data, instancing> shadowInter;
        shadowInter.assume_geometry_type(geometry_type::triangle);
        shadowInter.accept_any_intersection(true);
        ray sray;
        sray.origin = hitPos;
        sray.direction = keyDir;
        sray.min_distance = 0.04f;
        sray.max_distance = 64.0f;
        if (shadowInter.intersect(sray, sceneTlas).type == intersection_type::none) {
            hitSunVis = 1.0f;
        }
    }

    float hitSkyOpen = (u.dimensionId == 0 && (u.voxelOrigin.w & 1) != 0)
        ? tr_eval_soft_sky_open_fast(vGrid, vOrg, u.camWorldPos.xyz + hitPos)
        : 1.0f;
    if (u.dimensionId == 0 && hitNrm.y < -0.5f && skyOpen > 0.20f) {
        hitSkyOpen = max(hitSkyOpen, skyOpen * 0.48f);
    }
    float3 hitAmb = skyAmb * mix(0.28f, 0.85f, hitSkyOpen) + float3(0.008f, 0.011f, 0.016f);

    float3 hitPt = float3(0.0f);
    uint lightCnt = min(uint(eLights[0].x + 0.5f), 2048u);
    uint roomLightCap = min(lightCnt, 6u);
    for (uint ri = 0u; ri < roomLightCap; ++ri) {
        float4 lp = eLights[1u + 2u * ri];
        float4 lc = eLights[2u + 2u * ri];
        float3 toL = lp.xyz - hitPos;
        float d2 = dot(toL, toL);
        float maxR = clamp(sqrt(max(lp.w, 0.5f)) * 3.6f + 2.5f, 6.0f, 34.0f);
        if (d2 >= maxR * maxR || d2 < 0.02f) continue;
        float d = sqrt(d2);
        float r = saturate(d / max(maxR, 1e-4f));
        float win = (1.0f - r * r); win *= win;
        float geom = mix(0.25f, 1.0f, saturate(dot(hitNrm, toL / d)));
        hitPt += lc.rgb * (lp.w / (d2 + 1.8f)) * win * geom;
    }
    hitPt = hitPt / (float3(1.0f) + max(hitPt, float3(0.0f)) * 0.25f);

    float3 litHit = hitAlbedo * backScale * (directCol * max(dot(hitNrm, keyDir), 0.0f) * hitSunVis + hitAmb + hitPt)
                  + hitAlbedo * (hitEmit * 10.5f);
    if (u.dimensionId == 0) {
        float fogBlend = 1.0f - exp(-max(rhit.distance - 48.0f, 0.0f) * 0.0048f);
        float3 missSky = float3(skyReflLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(float3(reflDir.x, max(reflDir.y, 0.015f), reflDir.z))).rgb);
        litHit = mix(litHit, mix(skyAmb * 0.45f, missSky, smoothstep(0.04f, 0.35f, skyOpen)), clamp(fogBlend, 0.0f, 0.85f));
    }
    float lum = tr_luminance(litHit);
    if (lum > 1.80f) {
        float targetL = 1.80f + (lum - 1.80f) / (1.0f + (lum - 1.80f) * 0.65f);
        litHit *= targetL / lum;
    }
    return max(litHit, float3(0.0f));
}

inline float3 tr_decode_stained_glass_color(uint sub) {
    switch (sub) {
        case 2u:  return float3(0.86f, 0.18f, 0.18f);
        case 3u:  return float3(0.92f, 0.52f, 0.18f);
        case 4u:  return float3(0.92f, 0.84f, 0.22f);
        case 5u:  return float3(0.45f, 0.86f, 0.22f);
        case 6u:  return float3(0.22f, 0.62f, 0.20f);
        case 7u:  return float3(0.20f, 0.72f, 0.76f);
        case 8u:  return float3(0.45f, 0.78f, 0.94f);
        case 9u:  return float3(0.22f, 0.34f, 0.86f);
        case 10u: return float3(0.58f, 0.24f, 0.84f);
        case 11u: return float3(0.82f, 0.32f, 0.76f);
        case 12u: return float3(0.94f, 0.56f, 0.72f);
        case 13u: return float3(0.86f, 0.88f, 0.90f);
        case 14u: return float3(0.24f, 0.26f, 0.29f);
        case 15u: return float3(0.52f, 0.34f, 0.22f);
        default:  return float3(0.86f, 0.94f, 1.0f);
    }
}

inline float3 tr_trace_glass_voxel_refl(
    constant MetalityFrameTrans& u,
    device const uint* vGrid,
    int3 vOrg,
    device const float4* eLights,
    texture2d<half> skyReflLut,
    float3 worldPos,
    float3 reflDir,
    float3 reflNrm,
    float3 directCol,
    float3 skyAmb,
    float3 keyDir,
    float surfSkyOpen,
    int maxVoxSteps
) {
    float3 startW = worldPos + reflNrm * 0.04f;
    float3 pos = startW - float3(vOrg);
    int3 cell = int3(floor(pos));
    int3 startCell = cell;
    float3 invDir = float3(
        abs(reflDir.x) > 1e-5f ? 1.0f / reflDir.x : 1e5f,
        abs(reflDir.y) > 1e-5f ? 1.0f / reflDir.y : 1e5f,
        abs(reflDir.z) > 1e-5f ? 1.0f / reflDir.z : 1e5f
    );
    int3 stepV = int3(reflDir.x >= 0.0f ? 1 : -1, reflDir.y >= 0.0f ? 1 : -1, reflDir.z >= 0.0f ? 1 : -1);
    float3 tMax = (float3(cell) + float3(stepV.x > 0 ? 1.0f : 0.0f, stepV.y > 0 ? 1.0f : 0.0f, stepV.z > 0 ? 1.0f : 0.0f) - pos) * invDir;
    float3 tDelta = abs(invDir);

    float dist = 0.0f;
    int hitAxis = -1;
    bool hitSolid = false;
    bool hitEmit = false;
    bool hitDirectDone = false;
    uint hitTag = 0u;
    uint hitSub = 0u;
    float hitT = 0.0f;
    float3 hitNrm = -reflDir;
    float3 glassTrans = float3(1.0f);
    float3 glassTintAccum = float3(0.0f);
    float3 rad = float3(0.0f);

    int voxStepCap = clamp(maxVoxSteps, 24, 64);
    for (int st = 0; st < 64; ++st) {
        if (st >= voxStepCap || !tr_in_voxel_bounds(cell) || dist > 72.0f) break;
        if (any(cell != startCell)) {
            uint idx = tr_voxel_idx(cell);
            uint b = (vGrid[idx >> 2u] >> ((idx & 3u) * 8u)) & 0xFFu;
            if (b != 0u) {
                uint tag = (b >> 4u) & 0xFu;
                uint sub = b & 0xFu;
                if (!(tag == 14u && sub == 15u)) {
                    if (tag == 8u) {
                        float3 gCol = tr_decode_stained_glass_color(sub);
                        glassTintAccum += glassTrans * gCol * 0.14f;
                        glassTrans = max(glassTrans * mix(float3(1.0f), gCol, 0.28f), float3(0.48f));
                    } else if (tag == 14u && sub == 0u) {
                        float3 latCol = float3(0.58f, 0.55f, 0.48f);
                        glassTintAccum += glassTrans * latCol * 0.12f;
                        glassTrans = max(glassTrans * 0.78f, 0.42f);
                    } else if (tag == 4u || (tag >= 5u && tag <= 7u) || (tag >= 9u && tag <= 11u) || tag == 13u) {
                        float3 emCol = float3(1.25f, 0.88f, 0.48f);
                        if (tag == 4u) emCol = float3(1.50f, 0.48f, 0.09f);
                        else if (tag == 6u) emCol = float3(0.80f, 0.96f, 1.05f);
                        else if (tag == 7u || tag == 10u) emCol = float3(0.30f, 0.92f, 1.15f);
                        else if (tag == 11u) emCol = float3(0.75f, 0.30f, 1.15f);
                        rad = emCol * (1.25f / (1.0f + dist * 0.04f));
                        hitEmit = true;
                        hitSolid = true;
                        break;
                    } else if (tag == 3u) {
                        float3 skyWater = float3(skyReflLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(float3(reflDir.x, max(reflDir.y, 0.04f), reflDir.z))).rgb);
                        rad = mix(float3(0.05f, 0.20f, 0.32f), skyWater, 0.45f);
                        hitSolid = true;
                        hitDirectDone = true;
                        break;
                    } else {
                        hitTag = tag;
                        hitSub = sub;
                        hitT = dist;
                        if (hitAxis == 0) hitNrm = float3(-float(stepV.x), 0.0f, 0.0f);
                        else if (hitAxis == 1) hitNrm = float3(0.0f, -float(stepV.y), 0.0f);
                        else if (hitAxis == 2) hitNrm = float3(0.0f, 0.0f, -float(stepV.z));
                        hitSolid = true;
                        break;
                    }
                }
            }
        }
        if (tMax.x < tMax.y) {
            if (tMax.x < tMax.z) { dist = tMax.x; tMax.x += tDelta.x; cell.x += stepV.x; hitAxis = 0; }
            else { dist = tMax.z; tMax.z += tDelta.z; cell.z += stepV.z; hitAxis = 2; }
        } else {
            if (tMax.y < tMax.z) { dist = tMax.y; tMax.y += tDelta.y; cell.y += stepV.y; hitAxis = 1; }
            else { dist = tMax.z; tMax.z += tDelta.z; cell.z += stepV.z; hitAxis = 2; }
        }
    }

    uint lightCnt = min(uint(eLights[0].x + 0.5f), 2048u);
    uint roomLightCap = min(lightCnt, 6u);

    if (!hitSolid) {
        float3 skySample = float3(skyReflLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(float3(reflDir.x, max(reflDir.y, 0.015f), reflDir.z))).rgb);
        if (u.dimensionId != 0) {
            rad = float3(skyReflLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(reflDir)).rgb);
        } else {
            float3 endW = startW + reflDir * max(dist, 12.0f);
            int endTopY = tr_sample_top_solid_opaque(vGrid, int(floor(endW.x)) - vOrg.x, int(floor(endW.z)) - vOrg.z).x;
            float openEnd = (endTopY <= -9000) ? 1.0f : smoothstep(-1.2f, 2.2f, endW.y - float(endTopY));
            float skyMix = openEnd * mix(smoothstep(0.08f, 0.45f, reflDir.y) * 0.45f, 1.0f, smoothstep(0.10f, 0.55f, surfSkyOpen));
            float3 skyEnv = (reflDir.y >= -0.04f)
                ? skySample
                : (skySample * mix(0.32f, 0.72f, smoothstep(-0.45f, -0.04f, reflDir.y)));
            float upGrad = mix(0.28f, 0.85f, smoothstep(-0.35f, 0.45f, reflDir.y));
            float3 surfRel = worldPos - u.camWorldPos.xyz;
            float3 hallLight = float3(0.0f);
            for (uint ri = 0u; ri < roomLightCap; ++ri) {
                float4 lp = eLights[1u + 2u * ri];
                float4 lc = eLights[2u + 2u * ri];
                float3 toL = lp.xyz - surfRel;
                float d2 = dot(toL, toL);
                float maxR = clamp(sqrt(max(lp.w, 0.5f)) * 3.6f + 2.5f, 6.0f, 34.0f);
                if (d2 >= maxR * maxR || d2 < 0.04f) continue;
                float align = saturate(dot(toL * rsqrt(d2), reflDir));
                hallLight += lc.rgb * (pow(align, 3.0f) * lp.w / (d2 + 4.0f)) * 0.55f;
            }
            hallLight = hallLight / (float3(1.0f) + max(hallLight, float3(0.0f)) * 0.35f);
            float3 hallEnv = skyAmb * (0.28f * upGrad) + hallLight + float3(0.012f, 0.016f, 0.022f) * upGrad;
            rad = mix(hallEnv, skyEnv, skyMix);
        }
    } else if (!hitEmit && !hitDirectDone) {
        float3 hitAlb = float3(0.42f, 0.44f, 0.47f);
        if (hitTag == 2u) {
            hitAlb = float3(0.17f, 0.34f, 0.14f);
        } else if (hitTag == 12u) {
            hitAlb = (hitSub == 1u)
                ? float3(0.76f, 0.58f, 0.14f)
                : ((hitSub == 2u || hitSub == 3u)
                    ? float3(0.60f, 0.65f, 0.70f)
                    : ((hitSub == 4u || hitSub == 5u) ? float3(0.38f, 0.48f, 0.44f) : float3(0.46f, 0.49f, 0.52f)));
        }
        float faceShade = 0.62f + 0.38f * saturate(hitNrm.y * 0.5f + 0.5f) + 0.12f * abs(hitNrm.x);
        float3 hitPosW = startW + reflDir * hitT + hitNrm * 0.08f;
        float hitSkyOpen = (u.dimensionId == -1) ? 0.0f : 1.0f;
        float hitSunVis = 0.0f;
        if (u.dimensionId == 0) {
            int topY = tr_sample_top_solid_opaque(vGrid, int(floor(hitPosW.x)) - vOrg.x, int(floor(hitPosW.z)) - vOrg.z).x;
            if (topY > -9000 && float(topY) > hitPosW.y + 0.6f) {
                hitSkyOpen = 0.0f;
                if (hitNrm.y < -0.5f) {
                    int hx0 = int(floor(hitPosW.x)) - vOrg.x;
                    int hz0 = int(floor(hitPosW.z)) - vOrg.z;
                    constexpr int2 kSkyOff[4] = { int2(3, 0), int2(-3, 0), int2(0, 3), int2(0, -3) };
                    for (int si = 0; si < 4; ++si) {
                        int sTop = tr_sample_top_solid_opaque(vGrid, hx0 + kSkyOff[si].x, hz0 + kSkyOff[si].y).x;
                        if (sTop <= -9000 || float(sTop) <= hitPosW.y + 0.6f) {
                            hitSkyOpen = 0.42f;
                            break;
                        }
                    }
                    if (hitSkyOpen < 0.01f) {
                        constexpr int2 kSkyFar[4] = { int2(7, 0), int2(-7, 0), int2(0, 7), int2(0, -7) };
                        for (int si = 0; si < 4; ++si) {
                            int sTop = tr_sample_top_solid_opaque(vGrid, hx0 + kSkyFar[si].x, hz0 + kSkyFar[si].y).x;
                            if (sTop <= -9000 || float(sTop) <= hitPosW.y + 0.6f) {
                                hitSkyOpen = 0.30f;
                                break;
                            }
                        }
                    }
                } else {
                    float3 adjW = hitPosW + hitNrm * 2.0f;
                    int adjTopY = tr_sample_top_solid_opaque(vGrid, int(floor(adjW.x)) - vOrg.x, int(floor(adjW.z)) - vOrg.z).x;
                    if (adjTopY <= -9000 || float(adjTopY) <= adjW.y + 0.6f) hitSkyOpen = 0.28f;
                }
            }
            if (hitNrm.y < -0.5f && surfSkyOpen > 0.15f) {
                hitSkyOpen = max(hitSkyOpen, surfSkyOpen * 0.46f);
            }
            if (hitSkyOpen > 0.5f && dot(hitNrm, keyDir) > 0.02f) {
                hitSunVis = 1.0f;
            }
        }
        float3 hitRel = hitPosW - u.camWorldPos.xyz;
        float3 hitPt = float3(0.0f);
        for (uint ri = 0u; ri < roomLightCap; ++ri) {
            float4 lp = eLights[1u + 2u * ri];
            float4 lc = eLights[2u + 2u * ri];
            float3 toL = lp.xyz - hitRel;
            float d2 = dot(toL, toL);
            float maxR = clamp(sqrt(max(lp.w, 0.5f)) * 3.6f + 2.5f, 6.0f, 34.0f);
            if (d2 >= maxR * maxR || d2 < 0.02f) continue;
            float d = sqrt(d2);
            float r = saturate(d / max(maxR, 1e-4f));
            float win = (1.0f - r * r); win *= win;
            float geom = mix(0.25f, 1.0f, saturate(dot(hitNrm, toL / d)));
            hitPt += lc.rgb * (lp.w / (d2 + 2.4f)) * win * geom;
        }
        hitPt = hitPt / (float3(1.0f) + max(hitPt, float3(0.0f)) * 0.25f);
        float3 hitIrr = directCol * hitSunVis * max(dot(hitNrm, keyDir), 0.0f) * 0.75f
                      + skyAmb * hitSkyOpen * 0.85f
                      + hitPt * 0.82f
                      + float3(0.009f, 0.012f, 0.017f);
        rad = hitAlb * faceShade * hitIrr;
        if (u.dimensionId == 0) {
            float vFog = clamp(1.0f - exp(-max(hitT - 30.0f, 0.0f) * 0.016f), 0.0f, 0.65f);
            float3 skySample = float3(skyReflLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(float3(reflDir.x, max(reflDir.y, 0.015f), reflDir.z))).rgb);
            float3 envTint = mix(skyAmb * 0.45f, skySample, smoothstep(0.08f, 0.45f, surfSkyOpen));
            rad = mix(rad, envTint, vFog);
        }
    }

    rad = rad * glassTrans + glassTintAccum * (skyAmb + directCol * 0.16f);

    float lum = tr_luminance(rad);
    float maxLum = hitEmit ? 1.60f : 1.35f;
    if (lum > 0.80f) {
        float targetLum = 0.80f + (lum - 0.80f) / (1.0f + (lum - 0.80f) / max(maxLum - 0.80f, 0.2f));
        rad *= targetLum / lum;
    }
    return max(rad, float3(0.0f));
}

inline bool tr_point_light_visible(device const uint* vGrid, int3 vOrg, float3 startWorld, float3 rayDir, float totalDist, int maxSteps) {
    float3 pos = startWorld - float3(vOrg);
    int3 cell = int3(floor(pos));
    int3 startCell = cell;
    int3 lightCell = int3(floor(pos + rayDir * totalDist));
    float3 invDir = float3(
        abs(rayDir.x) > 1e-5f ? 1.0f / rayDir.x : 1e5f,
        abs(rayDir.y) > 1e-5f ? 1.0f / rayDir.y : 1e5f,
        abs(rayDir.z) > 1e-5f ? 1.0f / rayDir.z : 1e5f
    );
    int3 stepV = int3(rayDir.x >= 0.0f ? 1 : -1, rayDir.y >= 0.0f ? 1 : -1, rayDir.z >= 0.0f ? 1 : -1);
    float3 tMax = (float3(cell) + float3(stepV.x > 0 ? 1.0f : 0.0f, stepV.y > 0 ? 1.0f : 0.0f, stepV.z > 0 ? 1.0f : 0.0f) - pos) * invDir;
    float3 tDelta = abs(invDir);
    float dist = 0.0f;
    float occStop = max(totalDist - 0.12f, 0.0f);
    for (int iter = 0; iter < 32; ++iter) {
        if (iter >= maxSteps || !tr_in_voxel_bounds(cell) || dist >= occStop) break;
        uint idx = tr_voxel_idx(cell);
        uint b = (vGrid[idx >> 2u] >> ((idx & 3u) * 8u)) & 0xFFu;
        if (b != 0u) {
            uint tag = (b >> 4u) & 0xFu;
            uint sub = b & 0xFu;
            if (tr_is_opaque_shadow_voxel(tag) && any(cell != startCell) && any(cell != lightCell)) {
                int3 dL = abs(cell - lightCell);
                bool sameLava = (tag == 4u && sub >= 10u && dL.x <= 4 && dL.z <= 4 && dL.y <= 10);
                bool sameSolid = (tag >= 5u && tag <= 7u && sub >= 6u && dL.x <= 1 && dL.y <= 1 && dL.z <= 1);
                if (!sameLava && !sameSolid) return false;
            }
        }
        if (tMax.x < tMax.y) {
            if (tMax.x < tMax.z) { dist = tMax.x; tMax.x += tDelta.x; cell.x += stepV.x; }
            else { dist = tMax.z; tMax.z += tDelta.z; cell.z += stepV.z; }
        } else {
            if (tMax.y < tMax.z) { dist = tMax.y; tMax.y += tDelta.y; cell.y += stepV.y; }
            else { dist = tMax.z; tMax.z += tDelta.z; cell.z += stepV.z; }
        }
    }
    return true;
}

inline float tr_eval_fog_outdoor_air(
    device const uint* vGrid,
    int3 vOrg,
    float3 camPos,
    float3 rayDir,
    float dist,
    float fogStart
) {
    float segStart = min(max(fogStart * 0.55f, 3.0f), dist * 0.35f);
    float segEnd = min(dist, 160.0f);
    if (segEnd <= segStart + 0.5f) {
        segStart = 0.0f;
        segEnd = dist;
    }
    float openSum = 0.0f;
    for (int i = 0; i < 4; ++i) {
        float fracT = 0.15f + 0.25f * float(i);
        float t = mix(segStart, segEnd, fracT);
        float3 p = camPos + rayDir * t;
        int gx = int(floor(p.x)) - vOrg.x;
        int gz = int(floor(p.z)) - vOrg.z;
        float sampleOpen = 1.0f;
        if (gx >= 0 && gx < 512 && gz >= 0 && gz < 512) {
            int topSolidY = tr_sample_top_solid_opaque(vGrid, gx, gz).x;
            if (topSolidY > -9000) {
                float roofDepth = float(topSolidY) - p.y;
                sampleOpen = 1.0f - smoothstep(0.35f, 1.15f, roofDepth);
            }
        }
        openSum += sampleOpen;
    }
    return openSum * 0.25f;
}

inline float tr_eval_entity_sun_shadow(
    device const float4* casters,
    float3 surfRel,
    float3 rayOrigin,
    float3 sunDir,
    float maxDist
) {
    uint cnt = min(uint(casters[0].x + 0.5f), 24u);
    if (cnt == 0u || maxDist <= 0.02f) {
        return 1.0f;
    }
    float vis = 1.0f;
    for (uint ci = 0u; ci < cnt; ++ci) {
        float4 c0 = casters[1u + 2u * ci];
        float4 c1 = casters[2u + 2u * ci];
        float3 ext = float3(c0.w, c1.x, c1.y);

        float3 toC = c0.xyz - rayOrigin;
        float proj = dot(toC, sunDir);
        float l1Ext = ext.x + ext.y + ext.z;
        float maxR = l1Ext + 0.06f;
        if (proj < -maxR || proj > maxDist + maxR) {
            continue;
        }
        float rBound2 = dot(ext, ext) + 0.14f * l1Ext + 0.004f;
        float dPerp2 = dot(toC, toC) - proj * proj;
        if (dPerp2 > rBound2) {
            continue;
        }

        float sinY = sin(c1.z);
        float cosY = cos(c1.z);
        float sinP = sin(c1.w);
        float cosP = cos(c1.w);

        float3 ds = surfRel - c0.xyz;
        float3 s1 = float3(ds.x * cosY + ds.z * sinY, ds.y, -ds.x * sinY + ds.z * cosY);
        float3 sLoc = float3(s1.x, s1.y * cosP + s1.z * sinP, -s1.y * sinP + s1.z * cosP);
        if (abs(sLoc.x) < ext.x + 0.055f && sLoc.y >= -ext.y + 0.015f && sLoc.y <= ext.y + 0.055f && abs(sLoc.z) < ext.z + 0.055f) {
            continue;
        }

        float3 dr = rayOrigin - c0.xyz;
        float3 o1 = float3(dr.x * cosY + dr.z * sinY, dr.y, -dr.x * sinY + dr.z * cosY);
        float3 oLoc = float3(o1.x, o1.y * cosP + o1.z * sinP, -o1.y * sinP + o1.z * cosP);
        float3 d1 = float3(sunDir.x * cosY + sunDir.z * sinY, sunDir.y, -sunDir.x * sinY + sunDir.z * cosY);
        float3 dLoc = float3(d1.x, d1.y * cosP + d1.z * sinP, -d1.y * sinP + d1.z * cosP);
        float3 invD = float3(
            abs(dLoc.x) > 1e-5f ? 1.0f / dLoc.x : 1e5f,
            abs(dLoc.y) > 1e-5f ? 1.0f / dLoc.y : 1e5f,
            abs(dLoc.z) > 1e-5f ? 1.0f / dLoc.z : 1e5f
        );

        float tEst = max(proj, 0.05f);
        float penumbraW = clamp(0.012f + tEst * 0.011f, 0.012f, 0.12f);
        float3 extPad = ext + float3(penumbraW, penumbraW, penumbraW);
        float3 tp0 = (-extPad - oLoc) * invD;
        float3 tp1 = ( extPad - oLoc) * invD;
        float3 tpMin = min(tp0, tp1);
        float3 tpMax = max(tp0, tp1);
        float tNearPad = max(tpMin.x, max(tpMin.y, tpMin.z));
        float tFarPad = min(tpMax.x, min(tpMax.y, tpMax.z));
        if (tFarPad < max(tNearPad, 0.015f) || tNearPad >= maxDist) {
            continue;
        }

        float tMid = clamp(0.5f * (max(tNearPad, 0.015f) + min(tFarPad, maxDist)), 0.015f, maxDist);
        float3 pMid = oLoc + dLoc * tMid;
        float3 q = abs(pMid) - ext;
        float sd = length(max(q, float3(0.0f))) + min(max(q.x, max(q.y, q.z)), 0.0f);
        float boxVis = smoothstep(-penumbraW * 0.55f, penumbraW * 0.75f, sd);
        float distFade = 1.0f - smoothstep(maxDist * 0.78f, maxDist, tEst);
        vis = min(vis, mix(1.0f, boxVis, distFade));
        if (vis <= 0.005f) {
            return 0.0f;
        }
    }
    return vis;
}

fragment float4 fs_metality_translucent_composite(
    TransVertOut in [[stage_in]],
    float4 bgHdr [[color(0)]],
    constant MetalityFrameTrans& u [[buffer(0)]],
    device const uint* voxelGrid [[buffer(1)]],
    device const float4* emissiveLights [[buffer(2)]],
    device const float4* shadowMatrices [[buffer(4)]],
    device const uint* tileLightGrid [[buffer(5)]],
    device const float4* entityShadowCasters [[buffer(6)]],
    instance_acceleration_structure sceneTlas [[buffer(7)]],
    device const uint* quadMeta [[buffer(8)]],
    device const uint* instanceMetaOffsets [[buffer(9)]],
    texture2d<float> translucentColorTex [[texture(0)]],
    texture2d<float> translucentDepthTex [[texture(1)]],
    texture2d<float> opaqueDepthTex [[texture(2)]],
    depth2d<float> shadowMapTex [[texture(3)]],
    texture2d<half> skyReflLut [[texture(4)]],
    texture2d<half> skyViewLut [[texture(5)]],
    texture2d<float> translucentBgHdrTex [[texture(6)]],
    depth2d<float> entityShadowMapTex [[texture(7)]]
) {
    float2 uDim = max(float2(float(u.width), float(u.height)), float2(1.0f));
    float2 uv = clamp(in.position.xy / uDim, float2(0.0005f), float2(0.9995f));
    int2 trDim = max(int2(translucentColorTex.get_width(), translucentColorTex.get_height()), int2(1));
    int2 trPx = clamp(int2(floor(uv * float2(trDim))), int2(0), trDim - int2(1));
    float4 tc = translucentColorTex.read(uint2(trPx));
    float tcMax = max(tc.a, max(tc.r, max(tc.g, tc.b)));
    int2 odDim = max(int2(opaqueDepthTex.get_width(), opaqueDepthTex.get_height()), int2(1));
    int2 odPx = clamp(int2(floor(uv * float2(odDim))), int2(0), odDim - int2(1));
    float tDepth = translucentDepthTex.read(uint2(trPx)).r;
    float oDepth = opaqueDepthTex.read(uint2(odPx)).r;
    float trDepthEps = max(tDepth * 1e-4f, 1e-7f);
    bool isDepthSurface = (tDepth > 1e-6f) && (oDepth <= 1e-6f || tDepth > oDepth + trDepthEps);
    if (tcMax <= 0.002f && !isDepthSurface) {
        return bgHdr;
    }

    float alpha = saturate(tc.a);
    float3 transSrgb = (alpha > 0.004f) ? clamp(tc.rgb / alpha, 0.0f, 1.0f) : clamp(tc.rgb, 0.0f, 1.0f);
    float3 transLin = tr_srgb_to_lin(transSrgb);
    float3 addGlow = tr_srgb_to_lin(max(tc.rgb - float3(alpha), float3(0.0f)));

    // Environment terms
    float3 sunDir = normalize(u.sunWorldDir.xyz + float3(0.0f, 1e-5f, 0.0f));
    float3 moonDir = normalize(u.moonWorldDir.xyz + float3(0.0f, 1e-5f, 0.0f));
    float sunY = sunDir.y;
    float dayFactor = smoothstep(0.18f, 0.56f, sunY);
    float nightFactor = 1.0f - smoothstep(-0.20f, -0.02f, sunY);
    float goldenFactor = smoothstep(-0.02f, 0.14f, sunY) * (1.0f - smoothstep(0.24f, 0.58f, sunY));
    float dSet = (sunY - 0.05f) / 0.145f;
    float sunsetFactor = exp(-(dSet * dSet)) * (1.0f - 0.55f * nightFactor);
    float dTwi = (sunY + 0.065f) / 0.085f;
    float twilightFactor = exp(-(dTwi * dTwi));
    uint effMode = kTrHasSpecFlags ? kTrSpecFlags : u.tonemapMode;
    bool trDuskFast = (effMode & 0x08000000u) != 0u;
    bool trIsRaining = (u.rainStrength > 0.02f);
    bool trIsOverworld = (u.dimensionId == 0);
    float rainFactor = trIsRaining ? saturate(u.rainStrength) : 0.0f;
    float thunderFactor = trIsRaining ? saturate(u.thunderStrength) : 0.0f;
    float moonFull = 0.42f + 0.58f * (0.5f + 0.5f * cos(clamp(u.moonWorldDir.w, 0.0f, 1.0f) * 5.497787f));

    float3 keyDir = (trIsOverworld && sunDir.y < -0.05f) ? moonDir : ((u.dimensionId == 1) ? normalize(float3(-0.56f, 0.34f, -0.75f)) : sunDir);
    float3 shadowKeyDir = trIsOverworld ? normalize(float3(keyDir.x, max(keyDir.y, 0.10f), keyDir.z)) : keyDir;

    float3 directCol = float3(0.0f);
    if (!trIsOverworld) {
        if (u.dimensionId == 1) directCol = float3(1.65f, 1.25f, 2.05f);
    } else {
        float3 solarCol = mix(float3(2.38f, 2.16f, 1.84f), float3(2.75f, 1.48f, 0.54f), goldenFactor);
        solarCol = mix(solarCol, float3(3.05f, 1.18f, 0.30f), saturate(sunsetFactor * 0.92f));
        float sunAbove = smoothstep(-0.08f, 0.04f, sunDir.y);
        float moonElev = smoothstep(-0.04f, 0.24f, moonDir.y);
        float3 lunarCol = float3(0.060f, 0.092f, 0.165f) * (0.58f + 0.42f * moonFull) * (0.28f + 0.72f * moonElev);
        directCol = mix(lunarCol, solarCol, sunAbove * (1.0f - nightFactor));
        if (trIsRaining) {
            float3 rainTarget = mix(float3(0.055f, 0.068f, 0.092f), float3(0.14f, 0.085f, 0.062f), saturate(sunsetFactor + goldenFactor * 0.45f) * 0.78f);
            rainTarget = mix(rainTarget, float3(0.018f, 0.030f, 0.062f), nightFactor);
            float rainDirectMix = 1.0f - pow(1.0f - rainFactor, 2.2f);
            directCol = mix(directCol, rainTarget, rainDirectMix) * (1.0f - thunderFactor * 0.26f);
        }
    }

    float3 baseSkyAmb = mix(float3(0.24f, 0.36f, 0.54f), float3(0.42f, 0.28f, 0.28f), saturate(sunsetFactor + goldenFactor * 0.5f));
    baseSkyAmb = mix(baseSkyAmb, float3(0.032f, 0.042f, 0.078f), twilightFactor * 0.5f);
    baseSkyAmb = mix(baseSkyAmb, float3(0.014f, 0.022f, 0.046f) * (0.72f + 0.28f * moonFull), nightFactor);
    if (trIsRaining) {
        float rainSkyScale = mix(0.06f, 1.0f, 1.0f - nightFactor * 0.94f) * (1.0f - thunderFactor * 0.24f);
        baseSkyAmb = mix(baseSkyAmb, float3(0.26f, 0.30f, 0.35f) * rainSkyScale, rainFactor * 0.86f);
    }
    if (!trIsOverworld) {
        baseSkyAmb = (u.dimensionId == -1) ? float3(0.22f, 0.08f, 0.04f) : float3(0.10f, 0.055f, 0.18f);
    }

    if (!isDepthSurface) {
        // Non-depth-writing translucent (particles, rain/snow, beacon/enchant glints)
        float rainBlueMask = (trIsOverworld && trIsRaining && rainFactor > 0.01f)
            ? (smoothstep(0.06f, 0.22f, transSrgb.b - transSrgb.r)
             * smoothstep(0.03f, 0.14f, transSrgb.b - transSrgb.g)
             * smoothstep(-0.01f, 0.05f, transSrgb.g - transSrgb.r)
             * smoothstep(0.01f, 0.10f, rainFactor))
            : 0.0f;
        float partMax = max(transSrgb.r, max(transSrgb.g, transSrgb.b));
        float partMin = min(transSrgb.r, min(transSrgb.g, transSrgb.b));
        float partSat = (partMax > 0.04f) ? saturate((partMax - partMin) / partMax) : 0.0f;
        float satEmit = smoothstep(0.72f, 0.96f, partMax) * smoothstep(0.12f, 0.35f, partSat);
        float snowEmit = smoothstep(0.92f, 0.99f, partMax) * smoothstep(0.80f, 0.88f, alpha) * (1.0f - smoothstep(0.06f, 0.16f, partSat));
        float emitMask = max(satEmit, snowEmit) * (1.0f - rainBlueMask);
        float3 partIllum = directCol * (0.35f * (1.0f - rainFactor * 0.5f)) + baseSkyAmb * 1.15f;
        float3 litPart = transLin * mix(max(partIllum, float3(0.015f)), float3(1.55f), emitMask * 0.80f);
        if (rainBlueMask > 0.001f) {
            float rainDensity = saturate(max(transSrgb.b, tr_luminance(transSrgb)));
            float illumLuma = tr_luminance(partIllum);
            float3 clearRainIllum = mix(partIllum, float3(illumLuma), 0.62f) * 0.94f + float3(0.010f, 0.014f, 0.018f);
            float3 clearRainLit = float3(0.82f, 0.93f, 0.96f) * (0.62f + 0.38f * rainDensity) * clearRainIllum;
            litPart = mix(litPart, clearRainLit, rainBlueMask);
        }
        float outAlpha = mix(alpha, clamp(alpha * 0.28f, 0.0f, 0.28f), rainBlueMask);
        float3 bgTint = mix(float3(1.0f), float3(0.95f, 0.99f, 1.0f), rainBlueMask * outAlpha);
        float3 outCol = bgHdr.rgb * bgTint * (1.0f - outAlpha) + litPart * outAlpha + addGlow * (1.0f - rainBlueMask);
        return float4(max(outCol, float3(0.0f)), 1.0f);
    }

    float2 trCenterUv = (float2(trPx) + 0.5f) / float2(trDim);
    float3 relPos = tr_reconstruct_rel(u, trCenterUv, tDepth);
    float dist = length(relPos);
    float3 rayDir = (dist > 1e-4f) ? (relPos / dist) : float3(0.0f, 0.0f, 1.0f);
    float3 viewDir = -rayDir;
    float3 worldPos = u.camWorldPos.xyz + relPos;

    // Normal from translucentDepthTex neighbors (rejecting cutout/background opaque pixels & silhouette jumps)
    int2 pxL = int2(max(trPx.x - 1, 0), trPx.y), pxR = int2(min(trPx.x + 1, trDim.x - 1), trPx.y);
    int2 pxD = int2(trPx.x, max(trPx.y - 1, 0)), pxU = int2(trPx.x, min(trPx.y + 1, trDim.y - 1));
    float2 fDim = float2(trDim);
    int2 odMax = odDim - int2(1);
    bool trSameOd = (trDim.x == odDim.x && trDim.y == odDim.y);
    int2 opxL = trSameOd ? clamp(pxL, int2(0), odMax) : clamp(int2(floor(((float2(pxL) + 0.5f) / fDim) * float2(odDim))), int2(0), odMax);
    int2 opxR = trSameOd ? clamp(pxR, int2(0), odMax) : clamp(int2(floor(((float2(pxR) + 0.5f) / fDim) * float2(odDim))), int2(0), odMax);
    int2 opxD = trSameOd ? clamp(pxD, int2(0), odMax) : clamp(int2(floor(((float2(pxD) + 0.5f) / fDim) * float2(odDim))), int2(0), odMax);
    int2 opxU = trSameOd ? clamp(pxU, int2(0), odMax) : clamp(int2(floor(((float2(pxU) + 0.5f) / fDim) * float2(odDim))), int2(0), odMax);
    float dL = translucentDepthTex.read(uint2(pxL)).r, dR = translucentDepthTex.read(uint2(pxR)).r;
    float dD = translucentDepthTex.read(uint2(pxD)).r, dU = translucentDepthTex.read(uint2(pxU)).r;
    float oL = opaqueDepthTex.read(uint2(opxL)).r, oR = opaqueDepthTex.read(uint2(opxR)).r;
    float oD = opaqueDepthTex.read(uint2(opxD)).r, oU = opaqueDepthTex.read(uint2(opxU)).r;
    float tolD = max(tDepth * 0.08f, 1.5e-5f);
    bool validL = (pxL.x < trPx.x) && (dL > 1e-6f) && (oL <= 1e-6f || dL > oL + trDepthEps) && (abs(dL - tDepth) <= tolD);
    bool validR = (pxR.x > trPx.x) && (dR > 1e-6f) && (oR <= 1e-6f || dR > oR + trDepthEps) && (abs(dR - tDepth) <= tolD);
    bool validD = (pxD.y < trPx.y) && (dD > 1e-6f) && (oD <= 1e-6f || dD > oD + trDepthEps) && (abs(dD - tDepth) <= tolD);
    bool validU = (pxU.y > trPx.y) && (dU > 1e-6f) && (oU <= 1e-6f || dU > oU + trDepthEps) && (abs(dU - tDepth) <= tolD);
    bool hasValidX = validL || validR;
    bool hasValidY = validD || validU;
    float3 pL = validL ? tr_reconstruct_rel(u, (float2(pxL) + 0.5f) / fDim, dL) : relPos;
    float3 pR = validR ? tr_reconstruct_rel(u, (float2(pxR) + 0.5f) / fDim, dR) : relPos;
    float3 pD = validD ? tr_reconstruct_rel(u, (float2(pxD) + 0.5f) / fDim, dD) : relPos;
    float3 pU = validU ? tr_reconstruct_rel(u, (float2(pxU) + 0.5f) / fDim, dU) : relPos;
    float3 dx = (validR && (!validL || abs(dR - tDepth) < abs(dL - tDepth))) ? (pR - relPos) : (relPos - pL);
    float3 dy = (validU && (!validD || abs(dU - tDepth) < abs(dD - tDepth))) ? (pU - relPos) : (relPos - pD);
    float dLR = abs(dR - dL);
    if (validL && validR && abs(dL + dR - 2.0f * tDepth) > max(dLR * 0.18f, 2e-6f) && dLR < max(tDepth * 0.12f, 3.0e-5f)) {
        dx = 0.5f * (pR - pL);
    }
    float dUD = abs(dU - dD);
    if (validD && validU && abs(dD + dU - 2.0f * tDepth) > max(dUD * 0.18f, 2e-6f) && dUD < max(tDepth * 0.12f, 3.0e-5f)) {
        dy = 0.5f * (pU - pD);
    }
    float lenDx2 = dot(dx, dx);
    float lenDy2 = dot(dy, dy);
    bool validAxis = hasValidX && hasValidY && (lenDx2 > 1e-18f) && (lenDy2 > 1e-18f);
    float3 rawN = validAxis ? cross(dx * rsqrt(lenDx2), dy * rsqrt(lenDy2)) : float3(0.0f);
    float nLen2 = dot(rawN, rawN);
    bool validDepthNormal = validAxis && (nLen2 > 1e-6f);
    bool interiorFlat = validDepthNormal && validL && validR && validD && validU;
    float3 surfNormal = validDepthNormal ? (rawN * rsqrt(nLen2)) : viewDir;
    if (dot(surfNormal, viewDir) < 0.0f) surfNormal = -surfNormal;
    float maxAxisN = max(abs(surfNormal.x), max(abs(surfNormal.y), abs(surfNormal.z)));

    bool canSampleVoxels = (u.voxelOrigin.w & 1) != 0;
    int3 vOrg = u.voxelOrigin.xyz;
    uint activeTag = 0u, activeSub = 0u;
    if (canSampleVoxels) {
        int3 cIn = int3(floor(worldPos - surfNormal * 0.08f)) - vOrg;
        int3 cMid = int3(floor(worldPos + rayDir * 0.04f)) - vOrg;
        int3 cOut = int3(floor(worldPos + surfNormal * 0.06f)) - vOrg;
        if (tr_in_voxel_bounds(cIn)) {
            uint b = (voxelGrid[tr_voxel_idx(cIn) >> 2u] >> ((tr_voxel_idx(cIn) & 3u) * 8u)) & 0xFFu;
            activeTag = (b >> 4u) & 0xFu;
            activeSub = b & 0xFu;
        }
        if (activeTag != 8u && activeTag != 11u && tr_in_voxel_bounds(cMid)) {
            uint b = (voxelGrid[tr_voxel_idx(cMid) >> 2u] >> ((tr_voxel_idx(cMid) & 3u) * 8u)) & 0xFFu;
            uint tB = (b >> 4u) & 0xFu;
            if (tB == 8u || tB == 11u || activeTag == 0u) { activeTag = tB; activeSub = b & 0xFu; }
        }
        if (activeTag != 8u && activeTag != 11u && tr_in_voxel_bounds(cOut)) {
            uint b = (voxelGrid[tr_voxel_idx(cOut) >> 2u] >> ((tr_voxel_idx(cOut) & 3u) * 8u)) & 0xFFu;
            uint tB = (b >> 4u) & 0xFu;
            if (tB != 0u) { activeTag = tB; activeSub = b & 0xFu; }
        }
        if (activeTag != 8u && activeTag != 11u && dist > 16.0f) {
            float farProbe = clamp(dist * 0.006f, 0.12f, 0.55f);
            int3 cFarF = int3(floor(worldPos + rayDir * farProbe)) - vOrg;
            int3 cFarB = int3(floor(worldPos - rayDir * (farProbe * 0.7f))) - vOrg;
            int3 cFarN = int3(floor(worldPos - surfNormal * farProbe)) - vOrg;
            if (tr_in_voxel_bounds(cFarF)) {
                uint b = (voxelGrid[tr_voxel_idx(cFarF) >> 2u] >> ((tr_voxel_idx(cFarF) & 3u) * 8u)) & 0xFFu;
                uint tB = (b >> 4u) & 0xFu;
                if (tB == 8u || tB == 11u) { activeTag = tB; activeSub = b & 0xFu; }
            }
            if (activeTag != 8u && activeTag != 11u && tr_in_voxel_bounds(cFarB)) {
                uint b = (voxelGrid[tr_voxel_idx(cFarB) >> 2u] >> ((tr_voxel_idx(cFarB) & 3u) * 8u)) & 0xFFu;
                uint tB = (b >> 4u) & 0xFu;
                if (tB == 8u || tB == 11u) { activeTag = tB; activeSub = b & 0xFu; }
            }
            if (activeTag != 8u && activeTag != 11u && tr_in_voxel_bounds(cFarN)) {
                uint b = (voxelGrid[tr_voxel_idx(cFarN) >> 2u] >> ((tr_voxel_idx(cFarN) & 3u) * 8u)) & 0xFFu;
                uint tB = (b >> 4u) & 0xFu;
                if (tB == 8u || tB == 11u) { activeTag = tB; activeSub = b & 0xFu; }
            }
        }
        if (activeTag == 0u && (!tr_in_voxel_bounds(cIn) || (dist > 20.0f && interiorFlat && maxAxisN > 0.94f))
            && validDepthNormal && alpha >= 0.05f && alpha <= 0.96f && maxAxisN > 0.92f) {
            activeTag = 8u;
            activeSub = (alpha < 0.14f) ? 0u : 2u;
        }
        if (activeTag == 1u && interiorFlat && maxAxisN > 0.95f && alpha >= 0.05f && alpha <= 0.96f
            && max(transSrgb.r, max(transSrgb.g, transSrgb.b)) < 0.38f) {
            activeTag = 8u;
            activeSub = 14u;
        }
    } else if (activeTag == 0u && validDepthNormal && alpha >= 0.05f && alpha <= 0.96f && maxAxisN > 0.92f) {
        activeTag = 8u;
        activeSub = (alpha < 0.14f) ? 0u : 2u;
    }
    if (tcMax <= 0.002f) {
        if (activeTag == 8u && activeSub == 0u) {
            alpha = 0.06f;
            transLin = float3(0.84f, 0.92f, 1.0f);
        } else {
            return bgHdr;
        }
    }

    // Stabilize flat architectural glass face normals against depth-quantization & cutout-edge corruption
    float3 reflNormal = surfNormal;
    if (activeTag == 8u) {
        float3 absN = abs(surfNormal);
        float3 cardN = (absN.y >= absN.x && absN.y >= absN.z)
            ? float3(0.0f, (surfNormal.y >= 0.0f) ? 1.0f : -1.0f, 0.0f)
            : ((absN.x >= absN.z)
                ? float3((surfNormal.x >= 0.0f) ? 1.0f : -1.0f, 0.0f, 0.0f)
                : float3(0.0f, 0.0f, (surfNormal.z >= 0.0f) ? 1.0f : -1.0f));
        if (dot(cardN, viewDir) < 0.0f) cardN = -cardN;
        float align = saturate(dot(surfNormal, cardN));
        if (!validDepthNormal) {
            float3 wf = fract(worldPos);
            float3 fd = min(wf, float3(1.0f) - wf);
            float minFd = min(fd.x, min(fd.y, fd.z));
            float3 planeN;
            if (minFd < 0.04f) {
                planeN = (fd.y <= fd.x && fd.y <= fd.z)
                    ? float3(0.0f, (wf.y >= 0.5f) ? 1.0f : -1.0f, 0.0f)
                    : ((fd.x <= fd.z)
                        ? float3((wf.x >= 0.5f) ? 1.0f : -1.0f, 0.0f, 0.0f)
                        : float3(0.0f, 0.0f, (wf.z >= 0.5f) ? 1.0f : -1.0f));
            } else {
                float3 av = abs(viewDir);
                planeN = (av.y >= av.x && av.y >= av.z)
                    ? float3(0.0f, (viewDir.y >= 0.0f) ? 1.0f : -1.0f, 0.0f)
                    : ((av.x >= av.z)
                        ? float3((viewDir.x >= 0.0f) ? 1.0f : -1.0f, 0.0f, 0.0f)
                        : float3(0.0f, 0.0f, (viewDir.z >= 0.0f) ? 1.0f : -1.0f));
            }
            if (dot(planeN, viewDir) < 0.0f) planeN = -planeN;
            surfNormal = planeN;
        } else {
            float flatSnap = smoothstep(0.28f, 0.55f, align);
            surfNormal = normalize(mix(surfNormal, cardN, flatSnap));
        }
        reflNormal = surfNormal;
    }

    float highlightBoost = clamp(u.lightingParams.x, 0.4f, 2.5f);
    float specStrength = clamp(u.surfaceParams.z, 0.0f, 2.5f);
    float reflStrength = clamp(u.surfaceParams.w, 0.0f, 2.5f);
    float hazeScale = clamp(u.lightingParams.w, 0.0f, 2.5f);

    uint trTier = ((effMode & 0x100u) != 0u) ? ((effMode >> 17u) & 3u) : 2u;
    bool trShadows = (effMode & 0x200u) != 0u;
    int trCsmTaps = (trTier <= 1u || (activeTag == 8u && activeSub == 1u && dist > 20.0f)) ? 1 : 4;

    float ndotl = max(dot(surfNormal, keyDir), 0.0f);
    float skyOpen = 1.0f;
    if (trIsOverworld && canSampleVoxels) {
        if (trDuskFast) {
            skyOpen = tr_eval_soft_sky_open_fast(voxelGrid, vOrg, worldPos);
        } else {
            skyOpen = tr_eval_sky_open(voxelGrid, vOrg, worldPos + surfNormal * 0.05f, surfNormal, !trShadows || trTier <= 1u);
        }
    }

    float sunVis = (u.dimensionId == -1) ? 0.0f : 1.0f;
    if (u.dimensionId != -1 && trShadows) {
        float3 sPos = (dot(surfNormal, keyDir) > 0.02f)
            ? (relPos + surfNormal * 0.035f + shadowKeyDir * 0.018f)
            : (relPos + shadowKeyDir * 0.055f);
        float fallbackVis = canSampleVoxels
            ? (trDuskFast ? skyOpen : tr_sun_shadow_voxel_dda(voxelGrid, vOrg, u.camWorldPos.xyz + sPos, shadowKeyDir, dist))
            : skyOpen;
        if (shadowMatrices[8].w > 0.5f && (effMode & 0x80000000u) != 0u) {
            float4 sp4 = float4(sPos, 1.0f);
            float ndc0 = max(abs(dot(shadowMatrices[0], sp4)), abs(dot(shadowMatrices[1], sp4)));
            float z0 = dot(shadowMatrices[2], sp4);
            float w0 = (1.0f - smoothstep(0.72f, 0.95f, ndc0)) * smoothstep(0.004f, 0.032f, z0) * (1.0f - smoothstep(0.968f, 0.996f, z0));

            float w1 = 0.0f;
            if (shadowMatrices[8].w > 1.5f && w0 < 0.99f) {
                float ndc1 = max(abs(dot(shadowMatrices[4], sp4)), abs(dot(shadowMatrices[5], sp4)));
                float z1 = dot(shadowMatrices[6], sp4);
                w1 = (1.0f - smoothstep(0.78f, 0.96f, ndc1)) * smoothstep(0.004f, 0.032f, z1) * (1.0f - smoothstep(0.968f, 0.996f, z1));
            }
            float w2 = 0.0f;
            if (shadowMatrices[8].w > 2.5f && max(w0, w1) < 0.99f) {
                float ndc2 = max(abs(dot(shadowMatrices[9], sp4)), abs(dot(shadowMatrices[10], sp4)));
                float z2 = dot(shadowMatrices[11], sp4);
                w2 = (1.0f - smoothstep(0.78f, 0.96f, ndc2)) * smoothstep(0.004f, 0.032f, z2) * (1.0f - smoothstep(0.968f, 0.996f, z2));
            }

            float vis = fallbackVis;
            if (w2 > 0.005f) {
                float v2 = tr_sample_csm_pcf(shadowMapTex, shadowMatrices, 2, sPos, surfNormal, ndotl, trCsmTaps);
                if (v2 >= 0.0f) vis = mix(vis, v2, w2);
            }
            if (w1 > 0.005f) {
                float v1 = tr_sample_csm_pcf(shadowMapTex, shadowMatrices, 1, sPos, surfNormal, ndotl, trCsmTaps);
                if (v1 >= 0.0f) vis = mix(vis, v1, w1);
            }
            if (w0 > 0.005f) {
                float v0 = tr_sample_csm_pcf(shadowMapTex, shadowMatrices, 0, sPos, surfNormal, ndotl, trCsmTaps);
                if (v0 >= 0.0f) vis = mix(vis, v0, w0);
            }
            sunVis = vis;
        } else {
            // Meteor Zenith (uses_builtin_shadow_map == false -> shadowMatrices[8].w == 0): evaluate real 3D sun shadow via voxel DDA + heightmap
            sunVis = fallbackVis;
        }
    }
    if (u.dimensionId != -1 && trShadows && sunVis > 0.01f && dist < 72.0f) {
        bool sampledRealEnt = false;
        if (shadowMatrices[18].w > 0.5f) {
            float3 ep = relPos + surfNormal * 0.025f + shadowKeyDir * 0.015f;
            float eNdcX = dot(shadowMatrices[14], float4(ep, 1.0f));
            float eNdcY = dot(shadowMatrices[15], float4(ep, 1.0f));
            float eZ = dot(shadowMatrices[16], float4(ep, 1.0f));
            if (abs(eNdcX) < 0.985f && abs(eNdcY) < 0.985f && eZ > 0.002f && eZ < 0.998f) {
                float invResE = max(shadowMatrices[18].z, 1.0f / 2048.0f);
                float2 eUv = float2(eNdcX * 0.5f + 0.5f, 0.5f - eNdcY * 0.5f);
                float eCmp = saturate(eZ - (0.00032f + 0.00048f * (1.0f - saturate(ndotl))));
                float radE = 1.1f * invResE;
                float ev = (entityShadowMapTex.sample_compare(tr_shadow_cmp, clamp(eUv + float2(-radE, -radE), 0.001f, 0.999f), eCmp)
                          + entityShadowMapTex.sample_compare(tr_shadow_cmp, clamp(eUv + float2( radE, -radE), 0.001f, 0.999f), eCmp)
                          + entityShadowMapTex.sample_compare(tr_shadow_cmp, clamp(eUv + float2(-radE,  radE), 0.001f, 0.999f), eCmp)
                          + entityShadowMapTex.sample_compare(tr_shadow_cmp, clamp(eUv + float2( radE,  radE), 0.001f, 0.999f), eCmp)) * 0.25f;
                float edgeE = smoothstep(0.86f, 0.98f, max(abs(eNdcX), abs(eNdcY)));
                sunVis = min(sunVis, mix(ev, 1.0f, edgeE));
                sampledRealEnt = true;
            }
        }
        if (!sampledRealEnt && !trDuskFast) {
            uint entCount = min(uint(entityShadowCasters[0].x + 0.5f), 24u);
            if (entCount > 0u) {
                float entMaxRay = min(20.0f, 3.6f / max(abs(keyDir.y), 0.14f));
                float entVis = tr_eval_entity_sun_shadow(entityShadowCasters, relPos, relPos + surfNormal * 0.035f, keyDir, entMaxRay);
                sunVis = min(sunVis, mix(0.18f, 1.0f, entVis));
            }
        }
    }

    // 4-Depth-Slice Clustered Point Lights + Stage-1/Stage-2 Per-Pixel Top-8 Selection
    float3 ptLight = float3(0.0f);
    uint lightCount = min(uint(emissiveLights[0].x + 0.5f), 2048u);
    if (lightCount > 0u && dist < 160.0f) {
        uint tilesX = tileLightGrid[0], tilesY = tileLightGrid[1], tileOff = 0u;
        if (tilesX > 0u && tilesY > 0u && tileLightGrid[3] != 0u) {
            uint packedDim = tileLightGrid[2];
            uint scrW = max(packedDim & 0xFFFFu, 1u), scrH = max(packedDim >> 16u, 1u);
            uint tx = min(uint(saturate(uv.x) * float(scrW)) >> 5u, tilesX - 1u);
            uint ty = min(uint(saturate(uv.y) * float(scrH)) >> 5u, tilesY - 1u);
            uint numSlices = tileLightGrid[4];
            uint sliceStride = tileLightGrid[5];
            if (numSlices >= 1u && sliceStride >= 16u) {
                float viewZT = max(-(u.viewRot * float4(relPos, 0.0f)).z, 0.01f);
                uint sl = (viewZT < 6.0f) ? 0u : ((viewZT < 18.0f) ? 1u : ((viewZT < 52.0f) ? 2u : 3u));
                sl = min(sl, numSlices - 1u);
                tileOff = 8u + ((ty * tilesX + tx) * numSlices + sl) * sliceStride;
            } else {
                tileOff = 4u + (ty * tilesX + tx) * 64u;
            }
        }
        uint maxScan = trDuskFast ? 32u : ((!trShadows || trTier <= 1u) ? 20u : 32u);
        uint maxLitTr = trDuskFast ? 3u : ((!trShadows || trTier <= 1u) ? 2u : 4u);
        uint scanCap = (tileOff >= 4u) ? min(tileLightGrid[tileOff], maxScan) : min(lightCount, maxScan);
        uint ti0 = 0u, ti1 = 0u, ti2 = 0u, ti3 = 0u, ti4 = 0u, ti5 = 0u, ti6 = 0u, ti7 = 0u;
        float ta0 = 0.0f, ta1 = 0.0f, ta2 = 0.0f, ta3 = 0.0f, ta4 = 0.0f, ta5 = 0.0f, ta6 = 0.0f, ta7 = 0.0f;
        uint topCnt = 0u;
        for (uint ti = 0u; ti < scanCap; ++ti) {
            uint li = (tileOff >= 4u) ? tileLightGrid[tileOff + 1u + ti] : ti;
            if (li >= lightCount) continue;
            float4 lp = emissiveLights[1u + 2u * li];
            float3 toL = lp.xyz - relPos;
            float d2 = dot(toL, toL);
            float maxR = clamp(sqrt(max(lp.w, 0.5f)) * 3.6f + 2.5f, 6.0f, 34.0f);
            if (d2 >= maxR * maxR || d2 < 0.005f) continue;
            float cutA = trDuskFast ? ta2 : ta7;
            if ((lp.w * 0.90f / (d2 + 2.1f)) <= cutA) continue;
            float dDist = sqrt(d2);
            float r = saturate(dDist / max(maxR, 1e-4f));
            float win = (1.0f - r * r); win *= win;
            float3 lDir = toL / dDist;
            float geom = 0.45f + 0.55f * abs(dot(surfNormal, lDir));
            float atten = (lp.w * 0.90f / (d2 + 2.1f)) * geom * win;
            if (atten < 0.0005f || atten <= cutA) continue;
            uint ci = li; float ca = atten;
            if (ca > ta0) { float tA = ta0; ta0 = ca; ca = tA; uint tI = ti0; ti0 = ci; ci = tI; }
            if (ca > ta1) { float tA = ta1; ta1 = ca; ca = tA; uint tI = ti1; ti1 = ci; ci = tI; }
            if (ca > ta2) { float tA = ta2; ta2 = ca; ca = tA; uint tI = ti2; ti2 = ci; ci = tI; }
            if (!trDuskFast) {
                if (ca > ta3) { float tA = ta3; ta3 = ca; ca = tA; uint tI = ti3; ti3 = ci; ci = tI; }
                if (ca > ta4) { float tA = ta4; ta4 = ca; ca = tA; uint tI = ti4; ti4 = ci; ci = tI; }
                if (ca > ta5) { float tA = ta5; ta5 = ca; ca = tA; uint tI = ti5; ti5 = ci; ci = tI; }
                if (ca > ta6) { float tA = ta6; ta6 = ca; ca = tA; uint tI = ti6; ti6 = ci; ci = tI; }
                if (ca > ta7) { ta7 = ca; ti7 = ci; }
            }
            if (topCnt < (trDuskFast ? 3u : 8u)) ++topCnt;
        }
        uint lit = 0u;
        for (uint k = 0u; k < topCnt && lit < maxLitTr; ++k) {
            uint li = (k == 0u) ? ti0 : ((k == 1u) ? ti1 : ((k == 2u) ? ti2 : ((k == 3u) ? ti3 : ((k == 4u) ? ti4 : ((k == 5u) ? ti5 : ((k == 6u) ? ti6 : ti7))))));
            float atten = (k == 0u) ? ta0 : ((k == 1u) ? ta1 : ((k == 2u) ? ta2 : ((k == 3u) ? ta3 : ((k == 4u) ? ta4 : ((k == 5u) ? ta5 : ((k == 6u) ? ta6 : ta7))))));
            float4 lp = emissiveLights[1u + 2u * li];
            float3 toL = lp.xyz - relPos;
            float dDist = max(length(toL), 0.001f);
            float3 lDir = toL / dDist;
            if (!trDuskFast && canSampleVoxels && trShadows && dDist > 0.45f) {
                float3 originW = worldPos + surfNormal * ((dot(surfNormal, lDir) >= 0.0f) ? 0.03f : -0.03f);
                int maxSteps = (!trShadows || trTier <= 1u) ? 18 : clamp(int(ceil(abs(toL.x) + abs(toL.y) + abs(toL.z))) + 1, 6, 24);
                if (!tr_point_light_visible(voxelGrid, vOrg, originW, lDir, dDist, maxSteps)) continue;
            }
            float4 lc = emissiveLights[2u + 2u * li];
            ptLight += lc.rgb * atten;
            ++lit;
        }
        float ptDistFade = 1.0f - smoothstep(125.0f, 155.0f, dist);
        ptLight *= ptDistFade;
    }
    ptLight = ptLight / (float3(1.0f) + max(ptLight, float3(0.0f)) * 0.42f);

    float3 skyAmb = baseSkyAmb * (pow(skyOpen, 0.95f) * 0.66f + 0.03f) + float3(0.004f, 0.006f, 0.009f);
    float3 reflDir = reflect(rayDir, reflNormal);
    float ndotv = saturate(dot(reflNormal, viewDir));
    bool enableGlassRefl = ((effMode & 0x400u) != 0u) && (reflStrength > 0.01f);

    float3 sunSpec = float3(0.0f);
    if (u.dimensionId != -1 && specStrength > 0.01f && sunVis > 0.01f && ndotl > 0.01f) {
        float3 hV = normalize(viewDir + keyDir);
        float ndoth = saturate(dot(reflNormal, hV));
        float rgh = (activeTag == 8u && activeSub == 1u) ? 0.11f : 0.055f;
        float a = rgh * rgh; float a2 = a * a;
        float dnm = ndoth * ndoth * (a2 - 1.0f) + 1.0f;
        float specD = a2 / max(3.14159265f * dnm * dnm, 1e-5f);
        float3 rawSunSpec = directCol * sunVis * (specD * 0.048f * specStrength * highlightBoost * ndotl);
        sunSpec = rawSunSpec / (float3(1.0f) + max(rawSunSpec, float3(0.0f)) * 0.45f);
    }

    float3 outCol;
    if (activeTag == 11u) {
        float3 portalGlow = transLin * 3.8f + float3(0.75f, 0.25f, 1.05f) * 1.4f;
        outCol = mix(bgHdr.rgb, portalGlow, alpha) + addGlow;
    } else if (activeTag == 8u && activeSub != 1u) {
        // Optical Stained/Clear Glass: Beer-Lambert tinted transmission preserves full shadow contrast behind glass,
        // while guarded frame detection prevents desaturated particles over glass from blowing out opaque white.
        float maxCh = max(transLin.r, max(transLin.g, transLin.b));
        float minCh = min(transLin.r, min(transLin.g, transLin.b));
        float chromaSat = (maxCh > 0.04f) ? saturate((maxCh - minCh) / maxCh) : 0.0f;
        float frameMask = smoothstep(0.84f, 0.97f, alpha);
        if (activeSub >= 2u && activeSub != 13u && activeSub != 14u) {
            frameMask *= smoothstep(0.14f, 0.42f, chromaSat);
        }
        float effAlpha = (activeSub == 0u)
            ? clamp(max(alpha, 0.06f), 0.0f, 0.92f)
            : clamp(alpha * mix(0.92f, 1.0f, frameMask), 0.0f, 0.92f);
        float3 tintChroma = (maxCh > 0.04f) ? (transLin / maxCh) : transLin;
        float filterStrength = saturate(effAlpha * mix(0.48f, 1.72f, chromaSat));
        float3 bgFilter = mix(float3(1.0f), mix(tintChroma, transLin, mix(0.28f, 0.72f, chromaSat)), filterStrength);
        float chromaShadowW = smoothstep(0.18f, 0.42f, chromaSat);
        float shadowBgMod = mix(1.0f - clamp(effAlpha * 0.48f, 0.0f, 0.22f) * chromaShadowW, 1.0f, sunVis);
        float bgKeep = mix(1.0f - effAlpha * mix(0.66f, 0.82f, chromaSat), 1.0f - effAlpha * 0.90f, frameMask);
        float3 bgTrans = bgHdr.rgb * bgFilter * bgKeep * shadowBgMod;

        float scatterScale = mix(mix(0.24f, 0.34f, chromaSat), 0.84f, frameMask);
        float sunWrap = (activeSub == 0u) ? 0.08f : 0.12f;
        float3 glassDirect = directCol * sunVis * (sunWrap + (1.0f - sunWrap) * ndotl) * 0.95f;
        float3 glassAmb = skyAmb * mix(0.40f, 0.90f, sunVis);
        float ptScale = mix(mix(0.36f, 0.62f, chromaSat), 0.82f, frameMask);
        float3 glassLit = transLin * ((glassDirect + glassAmb) * scatterScale + ptLight * ptScale) * effAlpha;
        float gLum = tr_luminance(glassLit);
        if (gLum > 0.85f) {
            glassLit *= (0.85f + (gLum - 0.85f) * 0.25f) / gLum;
        }
        float3 glassBase = bgTrans + glassLit;

        if (enableGlassRefl) {
            float ssrDistFade = 1.0f - smoothstep(140.0f, 220.0f, dist);
            float4 ssrRes = (ssrDistFade > 0.01f)
                ? tr_trace_glass_ssr(u, opaqueDepthTex, translucentBgHdrTex, relPos, reflDir, reflNormal, in.position.xy, trDuskFast ? 56 : 80)
                : float4(0.0f);
            ssrRes.a *= ssrDistFade;
            float3 fallbackRefl = float3(0.0f);
            if (ssrRes.a < 0.96f) {
                if (kTrUseHwRt) {
                    fallbackRefl = tr_trace_glass_bvh_refl(u, sceneTlas, quadMeta, instanceMetaOffsets, voxelGrid, vOrg, emissiveLights, skyReflLut, relPos, reflDir, reflNormal, directCol, skyAmb, keyDir, skyOpen, nightFactor);
                } else {
                    float3 farEnvBase = tr_sample_sky_cloud_refl(u, opaqueDepthTex, translucentBgHdrTex, skyReflLut, relPos, reflDir);
                    if (trDuskFast) {
                        farEnvBase = mix(skyAmb * 0.55f + ptLight * 0.16f, farEnvBase, smoothstep(-0.18f, 0.10f, reflDir.y));
                    }
                    float skyReflGate = smoothstep(0.08f, 0.42f, skyOpen) * (1.0f - nightFactor * 0.35f);
                    float3 farEnvRefl = mix(skyAmb * 0.55f + ptLight * 0.16f, farEnvBase, skyReflGate);
                    float voxDistW = (canSampleVoxels && u.dimensionId == 0)
                        ? (1.0f - smoothstep(80.0f, 130.0f, dist))
                        : 0.0f;
                    if (voxDistW > 0.01f) {
                        float3 voxRefl = tr_trace_glass_voxel_refl(u, voxelGrid, vOrg, emissiveLights, skyReflLut, worldPos, reflDir, reflNormal, directCol, skyAmb, keyDir, skyOpen, trDuskFast ? 48 : 64);
                        fallbackRefl = mix(farEnvRefl, voxRefl, voxDistW);
                    } else {
                        fallbackRefl = farEnvRefl;
                    }
                }
            }
            float3 reflRad = mix(fallbackRefl, ssrRes.rgb, ssrRes.a);
            float fresnelBase = 0.072f + 0.50f * pow(saturate(1.0f - ndotv), 3.5f);
            float glassFresnel = clamp(fresnelBase * reflStrength, 0.0f, trDuskFast ? 0.46f : 0.50f);
            outCol = mix(glassBase, reflRad, glassFresnel) + sunSpec + addGlow;
        } else {
            outCol = glassBase + sunSpec + addGlow;
        }
    } else if (activeTag == 8u && activeSub == 1u) {
        // Ice: frosted translucent body + cool refraction tint + crisp world/sky SSR reflection
        float3 iceIllum = directCol * sunVis * (0.20f + 0.80f * ndotl) + skyAmb * mix(0.68f, 0.98f, sunVis) + ptLight * 0.88f;
        float3 body = mix(bgHdr.rgb * float3(0.80f, 0.91f, 1.0f) * mix(0.76f, 1.0f, sunVis),
                          transLin * iceIllum,
                          clamp(alpha * 0.88f, 0.22f, 0.90f));
        if (enableGlassRefl) {
            float ssrDistFade = 1.0f - smoothstep(140.0f, 220.0f, dist);
            float4 ssrRes = (ssrDistFade > 0.01f)
                ? tr_trace_glass_ssr(u, opaqueDepthTex, translucentBgHdrTex, relPos, reflDir, reflNormal, in.position.xy, trDuskFast ? 56 : 80)
                : float4(0.0f);
            ssrRes.a *= ssrDistFade;
            float3 fallbackRefl = float3(0.0f);
            if (ssrRes.a < 0.96f) {
                if (kTrUseHwRt) {
                    fallbackRefl = tr_trace_glass_bvh_refl(u, sceneTlas, quadMeta, instanceMetaOffsets, voxelGrid, vOrg, emissiveLights, skyReflLut, relPos, reflDir, reflNormal, directCol, skyAmb, keyDir, skyOpen, nightFactor);
                } else {
                    float3 envRefl = tr_sample_sky_cloud_refl(u, opaqueDepthTex, translucentBgHdrTex, skyReflLut, relPos, reflDir);
                    float skyGate = smoothstep(0.10f, 0.46f, skyOpen) * (1.0f - nightFactor * 0.35f);
                    float3 farEnvRefl = mix(skyAmb * 0.45f, envRefl, skyGate);
                    float voxDistW = (canSampleVoxels && u.dimensionId == 0)
                        ? (1.0f - smoothstep(80.0f, 130.0f, dist))
                        : 0.0f;
                    if (voxDistW > 0.01f) {
                        float3 voxRefl = tr_trace_glass_voxel_refl(u, voxelGrid, vOrg, emissiveLights, skyReflLut, worldPos, reflDir, reflNormal, directCol, skyAmb, keyDir, skyOpen, trDuskFast ? 48 : 64);
                        fallbackRefl = mix(farEnvRefl, voxRefl, voxDistW);
                    } else {
                        fallbackRefl = farEnvRefl;
                    }
                }
            }
            float3 reflRad = mix(fallbackRefl, ssrRes.rgb, ssrRes.a);
            float iceFresnel = clamp((0.045f + 0.40f * pow(saturate(1.0f - ndotv), 4.0f)) * reflStrength, 0.0f, 0.44f);
            outCol = mix(body, reflRad, iceFresnel) + sunSpec + addGlow;
        } else {
            outCol = body + sunSpec + addGlow;
        }
    } else {
        // Slime, honey, translucent blocks/entities/particles
        float3 blockIllum = directCol * sunVis * (0.20f + 0.80f * ndotl) + skyAmb + ptLight * 0.88f;
        float dropBlueMask = (activeTag == 0u && u.dimensionId == 0 && alpha < 0.72f)
            ? (smoothstep(0.06f, 0.22f, transSrgb.b - transSrgb.r)
             * smoothstep(0.03f, 0.14f, transSrgb.b - transSrgb.g)
             * smoothstep(-0.01f, 0.05f, transSrgb.g - transSrgb.r))
            : 0.0f;
        float dropClearMask = (activeTag == 0u && u.dimensionId == 0 && alpha > 0.25f && alpha < 0.65f)
            ? (smoothstep(0.03f, 0.12f, transSrgb.b - transSrgb.r)
             * smoothstep(0.02f, 0.09f, transSrgb.g - transSrgb.r)
             * smoothstep(0.32f, 0.52f, transSrgb.r))
            : 0.0f;
        float waterDropMask = max(dropBlueMask, dropClearMask);
        float3 stdOut = mix(bgHdr.rgb * mix(0.82f, 1.0f, sunVis), transLin * blockIllum, alpha) + sunSpec * 0.45f + addGlow;
        if (waterDropMask > 0.001f) {
            float dropDensity = saturate(max(transSrgb.b, tr_luminance(transSrgb)));
            float bLuma = tr_luminance(blockIllum);
            float3 dropIllum = mix(blockIllum, float3(bLuma), 0.62f) * 0.94f + float3(0.015f, 0.016f, 0.017f);
            float3 dropAlbedo = mix(transLin, float3(0.80f, 0.92f, 0.96f) * (0.65f + 0.35f * dropDensity), dropBlueMask);
            float dropAlpha = clamp(alpha * 0.56f, 0.0f, 0.30f);
            float3 dropOut = mix(bgHdr.rgb * float3(0.96f, 0.99f, 1.0f), dropAlbedo * dropIllum, dropAlpha) + sunSpec * 0.35f;
            outCol = mix(stdOut, dropOut, waterDropMask);
        } else {
            outCol = stdOut;
        }
    }

    // Distance atmospheric fog matching Dusk & Zenith composites (continuous ray-path outdoor fraction)
    if (trIsOverworld && dist > 28.0f && hazeScale > 0.01f) {
        float fogStart = mix(mix(58.0f, 42.0f, saturate(sunsetFactor + goldenFactor * 0.5f)), 34.0f, nightFactor);
        fogStart = mix(fogStart, 28.0f, rainFactor * 0.65f);
        float fogDist = max(dist - fogStart, 0.0f);
        if (fogDist > 1e-4f) {
            float outdoorAir = canSampleVoxels ? (trDuskFast ? skyOpen : tr_eval_fog_outdoor_air(voxelGrid, vOrg, u.camWorldPos.xyz, rayDir, dist, fogStart)) : 1.0f;
            float warmHaze = saturate(sunsetFactor + goldenFactor * 0.55f);
            float heightMist = exp(-max(worldPos.y - (u.seaLevel - 2.0f), 0.0f) * 0.045f) * outdoorAir;
            float baseHazeCoeff = mix(mix(0.00055f, 0.00110f, warmHaze), 0.00135f, nightFactor);
            float heightMistCoeff = mix(mix(0.00038f, 0.00062f, warmHaze), 0.00075f, nightFactor);
            float fogRamp = smoothstep(0.0f, 28.0f, fogDist);
            float fogW = clamp((1.0f - exp(-fogDist * (baseHazeCoeff + heightMistCoeff * heightMist + rainFactor * 0.0024f) * hazeScale)) * fogRamp, 0.0f, 0.78f);
            if (fogW > 1e-4f) {
                float3 fogDir = normalize(float3(rayDir.x, max(rayDir.y, 0.015f), rayDir.z));
                float3 rawSkyAir = float3(skyViewLut.sample(tr_linear_repeat, tr_sky_dir_to_lut_uv(fogDir)).rgb);
                float3 dayAerialCap = rawSkyAir / (float3(1.0f) + rawSkyAir * 0.52f);
                float3 skyBg = mix(rawSkyAir, dayAerialCap * float3(0.76f, 0.84f, 0.96f), dayFactor * (1.0f - rainFactor * 0.65f));
                skyBg = mix(skyBg, float3(0.003f, 0.005f, 0.008f), 1.0f - outdoorAir);
                outCol = mix(outCol, skyBg, fogW);
            }
        }
    }

    return float4(max(outCol, float3(0.0f)), 1.0f);
}
)";

// 注入給 JavaScriptCore 執行 pack.ts 的 @metality/sdk Runtime Bridge
constexpr const char* kJsPackBootstrap = R"JS(
const METALITY_SHADER_ABI_VERSION = 2;

const Format = Object.freeze({
  RGBA8: "RGBA8_UNORM",
  RGBA8_SRGB: "RGBA8_SRGB",
  RGB10A2: "RGB10A2_UNORM",
  RG11B10F: "RG11B10_FLOAT",
  RGBA16F: "RGBA16_FLOAT",
  R32F: "R32_FLOAT",
  DEPTH32F: "DEPTH32_FLOAT"
});

const GeometryStage = Object.freeze({
  TerrainSolid: "TERRAIN_SOLID",
  TerrainCutout: "TERRAIN_CUTOUT",
  TerrainTranslucent: "TERRAIN_TRANSLUCENT",
  Entities: "ENTITIES",
  BlockEntities: "BLOCK_ENTITIES",
  Particles: "PARTICLES",
  Sky: "SKY"
});

const StorageHint = Object.freeze({
  AutoTileOptimal: "AUTO_TILE_OPTIMAL",
  ForceMemoryless: "FORCE_MEMORYLESS",
  Persistent: "PERSISTENT"
});

const MetalFXMode = Object.freeze({
  Off: "OFF",
  Spatial: "METALFX_SPATIAL",
  Temporal: "METALFX_TEMPORAL",
  TemporalDenoised: "METALFX_TEMPORAL_DENOISED"
});

globalThis.__metalityDefinedOptions = [];
globalThis.__metalityDefinedProfiles = [];
function defineOption(name, defaultValue, allowedValues, slider, group) {
  globalThis.__metalityDefinedOptions.push({ name, defaultValue: String(defaultValue), allowedValues: (allowedValues || [defaultValue]).map(String), slider: !!slider, group: group || "MAIN" });
}
function defineProfile(name, overrides) {
  globalThis.__metalityDefinedProfiles.push({ name, overrides: overrides || {} });
}

function __metalityRunPack(envInfo) {
  const rendererConfig = {
    disableShade: false,
    ambientOcclusionLevel: 1.0,
    shadow: { enabled: true, resolution: 1024, cascades: 2, gpuDrivenCulling: false },
    render: { sun: true, moon: true, stars: true, vanillaClouds: true, vignette: true },
    appleSilicon: { enableEDR: false, enableHardwareRayTracing: false, thermalAdaptiveScaling: false }
  };

  if (typeof configureRenderer === "function") {
    configureRenderer(rendererConfig);
  }

  const textures = [];
  const stages = [];
  const passes = [];
  let metalfxSpec = null;
  let presentedName = null;
  let cachedBuiltinSceneColor = null;
  let cachedBuiltinShadowMap = null;
  let cachedBuiltinEntityShadowMap = null;

  function registerTex(name, format, width, height, storage, isBuiltinColor, useScale, scaleFactor) {
    const t = {
      __id: textures.length,
      name,
      format,
      width,
      height,
      storage,
      isBuiltinColor: !!isBuiltinColor,
      isBuiltinDepth: name === "__builtin_main_depth" || name === "__builtin_solid_depth",
      isBuiltinShadow: name === "__builtin_shadow_map",
      isBuiltinEntityShadow: name === "__builtin_entity_shadow_map",
      useScale: !!useScale,
      scaleFactor: scaleFactor || 1.0
    };
    textures.push(t);
    return t;
  }

  const solidDepthTex = registerTex("__builtin_solid_depth", Format.DEPTH32F, envInfo.internalWidth, envInfo.internalHeight, StorageHint.Persistent, false, true, 1.0);
  const mainDepthTex = registerTex("__builtin_main_depth", Format.DEPTH32F, envInfo.internalWidth, envInfo.internalHeight, StorageHint.Persistent, false, true, 1.0);
  const builtinMotionVectors = registerTex("__builtin_motion_vectors", "RG16_FLOAT", envInfo.internalWidth, envInfo.internalHeight, StorageHint.Persistent, false, true, 1.0);

  const pipeline = {
    env: envInfo,
    shaderAbiVersion: envInfo.shaderAbiVersion || METALITY_SHADER_ABI_VERSION,
    engineVersion: envInfo.engineVersion || "0.1.0-beta.2",
    hasCapability(name) {
      return !!(envInfo.capabilities && envInfo.capabilities[name]);
    },
    mainDepthTex,
    solidDepthTex,
    builtinMotionVectors,
    get builtinSceneColor() {
      if (!cachedBuiltinSceneColor) {
        cachedBuiltinSceneColor = registerTex("__builtin_scene_color", Format.RGBA8, envInfo.screenWidth, envInfo.screenHeight, StorageHint.Persistent, true, true, 1.0);
      }
      return cachedBuiltinSceneColor;
    },
    get builtinShadowMap() {
      if (!cachedBuiltinShadowMap) {
        const sres = Math.max(512, Number(rendererConfig.shadow.resolution) || 2048);
        cachedBuiltinShadowMap = registerTex("__builtin_shadow_map", Format.DEPTH32F, sres * 2, sres, StorageHint.Persistent, false, false, 1.0);
      }
      return cachedBuiltinShadowMap;
    },
    get builtinEntityShadowMap() {
      if (!cachedBuiltinEntityShadowMap) {
        cachedBuiltinEntityShadowMap = registerTex("__builtin_entity_shadow_map", Format.DEPTH32F, 2048, 2048, StorageHint.Persistent, false, false, 1.0);
      }
      return cachedBuiltinEntityShadowMap;
    },
    createTexture(name) {
      let fmt = Format.RGBA8_UNORM;
      let w = envInfo.screenWidth;
      let h = envInfo.screenHeight;
      let storage = StorageHint.AutoTileOptimal;
      let useScale = false;
      let scaleFactor = 1.0;
      const builder = {
        format(f) { fmt = f; return builder; },
        size(width, height) { w = width; h = height; useScale = false; return builder; },
        scale(factor) {
          useScale = true;
          scaleFactor = Number(factor) > 0 ? Number(factor) : 1.0;
          w = Math.max(1, Math.round(envInfo.screenWidth * scaleFactor));
          h = Math.max(1, Math.round(envInfo.screenHeight * scaleFactor));
          return builder;
        },
        storage(s) { storage = s; return builder; },
        clear() { return builder; },
        build() { return registerTex(name, fmt, w, h, storage, false, useScale, scaleFactor); }
      };
      return builder;
    },
    forStage(stageName) {
      const rec = {
        stage: stageName,
        vsShader: "",
        vsEntry: "main",
        fsShader: "",
        fsEntry: "main",
        targets: [],
        blend: false
      };
      const sb = {
        vertex(path, entry) { rec.vsShader = path; rec.vsEntry = entry || "vsMain"; return sb; },
        fragment(path, entry) { rec.fsShader = path; rec.fsEntry = entry || "fsMain"; return sb; },
        target(idx, tex) { rec.targets[idx] = tex; return sb; },
        blend(enabled) { rec.blend = !!enabled; return sb; },
        register() { stages.push(rec); }
      };
      return sb;
    },
    createCommandList(phase) {
      const cl = {
        fullscreenPass(spec) {
          passes.push({
            kind: "FULLSCREEN",
            phase,
            name: spec.name,
            shader: spec.shader,
            entry: spec.entry || "fsMain",
            reads: (spec.reads || []).map(t => t.__id),
            writes: (spec.writes || []).map(t => t.__id),
            samplesNeighbors: !!spec.samplesNeighbors
          });
          return cl;
        },
        computeDispatch(spec) {
          passes.push({
            kind: "COMPUTE",
            phase,
            name: spec.name,
            shader: spec.shader,
            entry: spec.entry || "csMain",
            wgX: (spec.workgroupSize && spec.workgroupSize[0]) || 8,
            wgY: (spec.workgroupSize && spec.workgroupSize[1]) || 8,
            wgZ: (spec.workgroupSize && spec.workgroupSize[2]) || 1,
            bindRayTracingScene: !!spec.bindRayTracingScene,
            reads: (spec.reads || []).map(t => t.__id),
            writes: (spec.writes || []).map(t => t.__id),
            samplesNeighbors: true
          });
          return cl;
        },
        applyMetalFX(spec) {
          metalfxSpec = {
            mode: spec.mode,
            inputColor: spec.inputColor ? spec.inputColor.__id : -1,
            depth: spec.depth ? spec.depth.__id : -1,
            motionVectors: spec.motionVectors ? spec.motionVectors.__id : -1,
            outputColor: spec.outputColor ? spec.outputColor.__id : -1,
            enableRayTracingDenoiser: !!spec.enableRayTracingDenoiser,
            enableFrameInterpolation: !!spec.enableFrameInterpolation
          };
          passes.push({
            kind: "METALFX",
            phase,
            name: "metalfx_upscale",
            shader: "",
            entry: "",
            reads: [metalfxSpec.inputColor, metalfxSpec.depth, metalfxSpec.motionVectors].filter(x => x >= 0),
            writes: metalfxSpec.outputColor >= 0 ? [metalfxSpec.outputColor] : [],
            samplesNeighbors: true
          });
          return cl;
        },
        present(tex) {
          presentedName = tex ? tex.name : null;
        }
      };
      return cl;
    }
  };

  if (typeof configurePipeline === "function") {
    configurePipeline(pipeline);
  }

  return { rendererConfig, textures, stages, passes, metalfxSpec, presentedName };
}
)JS";

} // namespace

struct TexExecSpec {
    std::string name;
    MetalityPixelFormat format = METALITY_FORMAT_RGBA8_UNORM;
    bool is_builtin_color = false;
    bool is_builtin_depth = false;
    bool is_builtin_shadow = false;
    bool is_builtin_entity_shadow = false;
    bool use_scale = true;
    float scale_factor = 1.0f;
    uint32_t fixed_w = 1;
    uint32_t fixed_h = 1;
    bool is_referenced = false;
    bool written_by_render = false;
    bool written_by_compute = false;
    id<MTLTexture> runtime_tex = nil;
    uint32_t alloc_w = 0;
    uint32_t alloc_h = 0;
};

struct PassExecRecord {
    enum Kind { FULLSCREEN, COMPUTE } kind = FULLSCREEN;
    std::string name;
    id<MTLRenderPipelineState> render_pso = nil;
    id<MTLRenderPipelineState> render_pso_hdr = nil;
    id<MTLComputePipelineState> compute_pso = nil;
    id<MTLLibrary> msl_lib = nil;
    id<MTLFunction> vertex_fn = nil;
    std::string entry_name;
    bool supports_feature_spec = false;
    bool targets_builtin_color = false;
    std::vector<MTLPixelFormat> color_formats;
    std::unordered_map<uint32_t, id<MTLRenderPipelineState>> spec_render_psos;
    std::unordered_map<uint32_t, id<MTLRenderPipelineState>> spec_render_psos_hdr;
    std::unordered_map<uint32_t, id<MTLComputePipelineState>> spec_compute_psos;
    uint32_t wg_x = 8;
    uint32_t wg_y = 8;
    uint32_t wg_z = 1;
    bool bind_rt_scene = false;
    bool needs_rt_fragment_buffers = false;
    bool needs_tile_light_buffer = false;
    std::vector<uint32_t> read_tex_indices;
    std::vector<uint32_t> write_tex_indices;
};

static bool is_feature_specialized_pass(const std::string& pname) {
    return pname == "meteor_dusk_world_composite" ||
           pname == "meteor_dusk_shadow_ssgi" ||
           pname == "meteor_dusk_ssr" ||
           pname == "meteor_rt_world_composite" ||
           pname == "meteor_rt_pathtrace" ||
           pname == "meteor_final_tonemap";
}

struct MetalityShaderPackImpl {
    std::filesystem::path root_dir;
    uint32_t shader_abi = METALITY_SHADER_ABI_CURRENT;
    MetalityPackManifestSummary summary{};
    MetalityUpscalerHandle upscaler = nullptr;
    id<MTLFXSpatialScaler> runtime_spatial_scaler = nil;
    uint32_t runtime_scaler_in_w = 0;
    uint32_t runtime_scaler_in_h = 0;
    uint32_t runtime_scaler_out_w = 0;
    uint32_t runtime_scaler_out_h = 0;
    MTLPixelFormat runtime_scaler_fmt = MTLPixelFormatInvalid;
    id<MTLTexture> upscale_input_tex = nil;
    id<MTLTexture> upscale_output_tex = nil;
    id<MTLComputePipelineState> tile_cull_pso = nil;
    id<MTLBuffer> tile_light_buf = nil;
    id<MTLBuffer> tile_light_fallback_buf = nil;
    NSUInteger tile_light_buf_bytes = 0;
    std::vector<id<MTLRenderPipelineState>> compiled_psos;
    std::vector<id<MTLComputePipelineState>> compiled_compute_psos;
    std::vector<TexExecSpec> exec_textures;
    std::vector<PassExecRecord> exec_passes;
    id<MTLTexture> scene_color_snapshot = nil;
    id<MTLTexture> fallback_shadow_tex = nil;
    id<MTLTexture> fallback_black_tex = nil;
    bool fallback_shadow_cleared = false;
    bool needs_scene_color_snapshot = false;
    uint32_t dusk_lighting_raw_idx = UINT32_MAX;
    uint32_t dusk_lighting_filtered_idx = UINT32_MAX;
    uint32_t dusk_sun_raw_idx = UINT32_MAX;
    uint32_t dusk_sun_filtered_idx = UINT32_MAX;
    uint32_t rt_gi_raw_idx = UINT32_MAX;
    uint32_t rt_gi_step2_idx = UINT32_MAX;
    uint32_t rt_gi_step3_idx = UINT32_MAX;
    uint32_t rt_sun_raw_idx = UINT32_MAX;
    uint32_t rt_sun_step2_idx = UINT32_MAX;
    uint32_t rt_sun_step3_idx = UINT32_MAX;
    // Zenith zero-copy ping-pong history pairs (replaces rt_history_copy / rt_reflect_history_copy / rt_gbuf_copy!)
    uint32_t rt_gi_temporal_idx = UINT32_MAX;
    uint32_t rt_gi_history_idx = UINT32_MAX;
    uint32_t rt_sun_temporal_idx = UINT32_MAX;
    uint32_t rt_sun_history_idx = UINT32_MAX;
    uint32_t rt_reflect_temporal_idx = UINT32_MAX;
    uint32_t rt_reflect_history_idx = UINT32_MAX;
    uint32_t rt_gbuf_curr_idx = UINT32_MAX;
    uint32_t rt_gbuf_history_idx = UINT32_MAX;
    uint32_t sky_view_lut_idx = UINT32_MAX;
    uint32_t sky_refl_lut_idx = UINT32_MAX;
    MetalityTextureHandle translucent_color_handle = 0;
    MetalityTextureHandle translucent_depth_handle = 0;
    id<MTLTexture> translucent_bg_snapshot = nil;
    id<MTLLibrary> translucent_lib = nil;
    id<MTLRenderPipelineState> translucent_comp_pso_rg11 = nil;
    id<MTLRenderPipelineState> translucent_comp_pso_rgba16 = nil;
    std::unordered_map<uint64_t, id<MTLRenderPipelineState>> translucent_spec_tile_psos;
    id<MTLComputePipelineState> translucent_cull_pso = nil;
    id<MTLBuffer> translucent_indirect_buf = nil;
    id<MTLBuffer> translucent_tile_list_buf = nil;
    NSUInteger translucent_tile_list_bytes = 0;
    bool translucent_pso_failed = false;
    bool has_rt_history_copy = false;
    bool has_rt_reflect_history_copy = false;
    bool has_rt_gbuf_copy = false;
    uint32_t snapshot_w = 0;
    uint32_t snapshot_h = 0;
    MTLPixelFormat snapshot_fmt = MTLPixelFormatInvalid;
    bool enable_hw_raytracing = false;
    bool uses_builtin_shadow_map = false;
    bool uses_builtin_entity_shadow_map = false;
    uint32_t shadow_resolution = 2048;
};

static id<MTLTexture> find_ctx_texture(MetalityContext* ctx, MetalityTextureHandle handle) {
    if (!ctx || handle == 0) {
        return nil;
    }
    std::lock_guard<std::mutex> lock(ctx->resource_mutex);
    auto it = ctx->textures.find(handle);
    return (it != ctx->textures.end()) ? it->second.texture : nil;
}

extern "C" {

MetalityPackHandle metality_pack_load_directory(
    MetalityContext* ctx,
    const char* pack_root_dir,
    uint32_t screen_width,
    uint32_t screen_height,
    float internal_scale,
    MetalityPackManifestSummary* out_summary,
    char* err_buf,
    uint32_t err_cap
) {
    if (!pack_root_dir || screen_width == 0 || screen_height == 0) {
        set_err(err_buf, err_cap, "Invalid pack_root_dir or screen dimensions");
        return nullptr;
    }

    const std::filesystem::path root(pack_root_dir);
    uint32_t declared_shader_abi = METALITY_SHADER_ABI_CURRENT;
    std::string compat_err;
    if (!validate_pack_json_compatibility(root, declared_shader_abi, compat_err)) {
        set_err(err_buf, err_cap, compat_err);
        return nullptr;
    }

    const std::filesystem::path pack_ts_path = root / "pack.ts";
    const std::string raw_ts = read_text_file(pack_ts_path);
    if (raw_ts.empty()) {
        set_err(err_buf, err_cap, "Failed to read pack.ts at " + pack_ts_path.string());
        return nullptr;
    }

    const float clamped_scale = std::clamp(internal_scale, 0.33f, 1.0f);
    const uint32_t internal_w = std::max<uint32_t>(64u, static_cast<uint32_t>(std::lround(screen_width * clamped_scale)) & ~1u);
    const uint32_t internal_h = std::max<uint32_t>(64u, static_cast<uint32_t>(std::lround(screen_height * clamped_scale)) & ~1u);

    MetalityDeviceCaps caps{};
    if (ctx) {
        metality_query_capabilities(ctx, &caps);
    } else {
        caps.apple_gpu_family = 9;
        caps.supports_hardware_raytracing = 1;
        caps.supports_metalfx_temporal = 1;
        caps.supports_metal4_command_queue = 0;
    }

    @autoreleasepool {
        const std::string stripped_js = strip_typescript_syntax(raw_ts);

        JSContext* js = [[JSContext alloc] init];
        __block std::string js_error;
        js.exceptionHandler = ^(JSContext* c, JSValue* exception) {
            (void)c;
            js_error = exception.toString.UTF8String ? exception.toString.UTF8String : "JS exception";
        };

        [js evaluateScript:[NSString stringWithUTF8String:kJsPackBootstrap]];
        if (!js_error.empty()) {
            set_err(err_buf, err_cap, "SDK JS bootstrap error: " + js_error);
            return nullptr;
        }

        [js evaluateScript:[NSString stringWithUTF8String:stripped_js.c_str()]];
        if (!js_error.empty()) {
            set_err(err_buf, err_cap, "pack.ts evaluation error: " + js_error);
            return nullptr;
        }

        NSDictionary* envDict = @{
            @"screenWidth": @(screen_width),
            @"screenHeight": @(screen_height),
            @"internalWidth": @(internal_w),
            @"internalHeight": @(internal_h),
            @"appleGpuFamily": @(caps.apple_gpu_family),
            @"supportsHardwareRayTracing": @(caps.supports_hardware_raytracing != 0),
            @"supportsMetalFXTemporal": @(caps.supports_metalfx_temporal != 0),
            @"supportsMetal4": @(caps.supports_metal4_command_queue != 0),
            @"engineVersion": @METALITY_ENGINE_VERSION,
            @"shaderAbiVersion": @(METALITY_SHADER_ABI_CURRENT),
            @"minSupportedShaderAbi": @(METALITY_SHADER_ABI_MIN_SUPPORTED),
            @"capabilities": @{
                @"hardwareRayTracing": @(caps.supports_hardware_raytracing != 0),
                @"metalfxTemporal": @(caps.supports_metalfx_temporal != 0),
                @"metal4": @(caps.supports_metal4_command_queue != 0),
                @"clusteredLights": @YES,
                @"entityShadowMap": @YES,
                @"edr": @YES,
                @"specializationConstants": @YES,
            },
        };

        JSValue* runFn = js[@"__metalityRunPack"];
        JSValue* manifestVal = [runFn callWithArguments:@[ envDict ]];
        if (!js_error.empty() || !manifestVal || manifestVal.isUndefined) {
            set_err(err_buf, err_cap, "pack.ts configurePipeline execution failed: " + js_error);
            return nullptr;
        }

        NSDictionary* manifest = [manifestVal toDictionary];
        NSDictionary* rc = manifest[@"rendererConfig"];
        NSDictionary* rcShadow = rc[@"shadow"];
        NSDictionary* rcApple = rc[@"appleSilicon"];
        NSArray* jsTextures = manifest[@"textures"];
        NSArray* jsStages = manifest[@"stages"];
        NSArray* jsPasses = manifest[@"passes"];
        NSDictionary* jsMfx = manifest[@"metalfxSpec"];

        auto* pack = new MetalityShaderPackImpl();
        pack->root_dir = root;
        pack->shader_abi = declared_shader_abi;

        auto& sum = pack->summary;
        sum.shadow_enabled = [rcShadow[@"enabled"] boolValue] ? 1 : 0;
        sum.shadow_resolution = static_cast<uint32_t>([rcShadow[@"resolution"] unsignedIntValue]);
        sum.shadow_cascades = static_cast<uint32_t>([rcShadow[@"cascades"] unsignedIntValue]);
        sum.gpu_driven_shadow_cull = [rcShadow[@"gpuDrivenCulling"] boolValue] ? 1 : 0;
        sum.enable_edr = [rcApple[@"enableEDR"] boolValue] ? 1 : 0;
        sum.enable_hw_raytracing = [rcApple[@"enableHardwareRayTracing"] boolValue] ? 1 : 0;
        sum.thermal_adaptive = [rcApple[@"thermalAdaptiveScaling"] boolValue] ? 1 : 0;
        pack->enable_hw_raytracing = (sum.enable_hw_raytracing != 0);
        pack->shadow_resolution = sum.shadow_resolution > 0 ? sum.shadow_resolution : 2048u;

        // 1. 將 pack.ts 宣告的貼圖與 Passes 送入 TBDR Render Graph 編譯器進行自動 Pass 融合與 Memoryless 分析
        MetalityGraphHandle graph = metality_graph_create();
        std::vector<uint32_t> graph_tex_ids;
        std::vector<MetalityPixelFormat> tex_formats;
        graph_tex_ids.reserve(jsTextures.count);
        tex_formats.reserve(jsTextures.count);

        uint32_t solid_depth_js_idx = UINT32_MAX;
        for (NSUInteger ti = 0; ti < jsTextures.count; ++ti) {
            NSDictionary* td = jsTextures[ti];
            std::string tname = td[@"name"] ? [td[@"name"] UTF8String] : "tex";
            std::string fmt_str = td[@"format"] ? [td[@"format"] UTF8String] : "RGBA8_UNORM";
            std::string st_str = td[@"storage"] ? [td[@"storage"] UTF8String] : "AUTO_TILE_OPTIMAL";
            uint32_t tw = [td[@"width"] unsignedIntValue];
            uint32_t th = [td[@"height"] unsignedIntValue];
            bool force_persistent = (st_str == "PERSISTENT");

            MetalityPixelFormat pfmt = parse_format_string(fmt_str);
            tex_formats.push_back(pfmt);
            uint32_t gid = metality_graph_declare_texture(graph, tname.c_str(), pfmt, tw, th, force_persistent);
            graph_tex_ids.push_back(gid);

            TexExecSpec tspec;
            tspec.name = tname;
            tspec.format = pfmt;
            tspec.is_builtin_color = [td[@"isBuiltinColor"] boolValue];
            tspec.is_builtin_depth = [td[@"isBuiltinDepth"] boolValue];
            tspec.is_builtin_shadow = [td[@"isBuiltinShadow"] boolValue];
            tspec.is_builtin_entity_shadow = [td[@"isBuiltinEntityShadow"] boolValue];
            if (tspec.is_builtin_shadow) {
                pack->uses_builtin_shadow_map = true;
            }
            if (tspec.is_builtin_entity_shadow) {
                pack->uses_builtin_entity_shadow_map = true;
            }
            tspec.use_scale = [td[@"useScale"] boolValue];
            tspec.scale_factor = td[@"scaleFactor"] ? [td[@"scaleFactor"] floatValue] : 1.0f;
            tspec.fixed_w = std::max(1u, tw);
            tspec.fixed_h = std::max(1u, th);
            pack->exec_textures.push_back(std::move(tspec));
            if (tname == "dusk_lighting_raw") {
                pack->dusk_lighting_raw_idx = static_cast<uint32_t>(ti);
            } else if (tname == "dusk_lighting_filtered") {
                pack->dusk_lighting_filtered_idx = static_cast<uint32_t>(ti);
            } else if (tname == "dusk_sun_raw") {
                pack->dusk_sun_raw_idx = static_cast<uint32_t>(ti);
            } else if (tname == "dusk_sun_filtered") {
                pack->dusk_sun_filtered_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_gi_raw") {
                pack->rt_gi_raw_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_gi_step2") {
                pack->rt_gi_step2_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_gi_step3") {
                pack->rt_gi_step3_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_sun_raw") {
                pack->rt_sun_raw_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_sun_step2") {
                pack->rt_sun_step2_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_sun_step3") {
                pack->rt_sun_step3_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_gi_temporal") {
                pack->rt_gi_temporal_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_gi_history") {
                pack->rt_gi_history_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_sun_temporal") {
                pack->rt_sun_temporal_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_sun_history") {
                pack->rt_sun_history_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_reflect_temporal") {
                pack->rt_reflect_temporal_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_reflect_history") {
                pack->rt_reflect_history_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_gbuf_curr") {
                pack->rt_gbuf_curr_idx = static_cast<uint32_t>(ti);
            } else if (tname == "meteor_rt_gbuf_history") {
                pack->rt_gbuf_history_idx = static_cast<uint32_t>(ti);
            } else if (tname == "sky_view_lut") {
                pack->sky_view_lut_idx = static_cast<uint32_t>(ti);
            } else if (tname == "sky_refl_lut") {
                pack->sky_refl_lut_idx = static_cast<uint32_t>(ti);
            }
            if (tname == "__builtin_solid_depth") {
                solid_depth_js_idx = static_cast<uint32_t>(ti);
            }
        }

        // 若 pack.ts 註冊了任何地形/幾何 Stage，將其統整為 Render Graph 的 G-Buffer 繪製 Pass 0
        if (jsStages.count > 0) {
            std::vector<uint32_t> stage_writes;
            NSDictionary* firstStage = jsStages[0];
            NSArray* targets = firstStage[@"targets"];
            for (id item in targets) {
                if ([item isKindOfClass:[NSDictionary class]]) {
                    uint32_t js_idx = [item[@"__id"] unsignedIntValue];
                    if (js_idx < graph_tex_ids.size() &&
                        std::find(stage_writes.begin(), stage_writes.end(), graph_tex_ids[js_idx]) == stage_writes.end()) {
                        stage_writes.push_back(graph_tex_ids[js_idx]);
                    }
                }
            }
            if (solid_depth_js_idx != UINT32_MAX) {
                stage_writes.push_back(graph_tex_ids[solid_depth_js_idx]);
            }
            metality_graph_add_pass(graph, "geometry_gbuffers", nullptr, 0, false,
                                    stage_writes.data(), static_cast<uint32_t>(stage_writes.size()));
        }

        for (NSDictionary* pd in jsPasses) {
            std::string pname = pd[@"name"] ? [pd[@"name"] UTF8String] : "pass";
            bool samples_neighbors = [pd[@"samplesNeighbors"] boolValue];

            std::vector<uint32_t> reads;
            for (NSNumber* ridx in pd[@"reads"]) {
                uint32_t idx = [ridx unsignedIntValue];
                if (idx < graph_tex_ids.size()) reads.push_back(graph_tex_ids[idx]);
            }
            std::vector<uint32_t> writes;
            for (NSNumber* widx in pd[@"writes"]) {
                uint32_t idx = [widx unsignedIntValue];
                if (idx < graph_tex_ids.size()) writes.push_back(graph_tex_ids[idx]);
            }
            metality_graph_add_pass(graph, pname.c_str(),
                                    reads.data(), static_cast<uint32_t>(reads.size()),
                                    samples_neighbors,
                                    writes.data(), static_cast<uint32_t>(writes.size()));
        }

        MetalityGraphPlanStats stats{};
        metality_graph_compile_tbdr(graph, &stats);
        metality_graph_destroy(graph);

        sum.declared_texture_count = stats.total_textures;
        sum.memoryless_texture_count = stats.memoryless_textures;
        sum.total_pass_count = stats.total_passes;
        sum.fused_group_count = stats.fused_encoder_groups;
        sum.saved_dram_bytes_per_frame = stats.saved_dram_bytes_per_frame;

        if (jsMfx && [jsMfx isKindOfClass:[NSDictionary class]] && jsMfx[@"mode"]) {
            std::string mstr = [jsMfx[@"mode"] UTF8String];
            sum.upscaler_mode = static_cast<uint32_t>(parse_upscale_mode(mstr));
        } else {
            sum.upscaler_mode = METALITY_UPSCALE_OFF;
        }

        // 2. 將 pack.ts 參考的 .slang 著色器轉譯為 MSL，並在有活躍 Metal Device 時編譯真實 Apple GPU PSO 與 MetalFX
        std::vector<char> msl_buf(512 * 1024);
        char compile_err[1024] = {0};

        auto compile_slang_source = [&](const std::string& msl_code, const char* label) -> id<MTLLibrary> {
            if (!ctx || !ctx->device) {
                return nil;
            }
            MTLCompileOptions* opts = [[MTLCompileOptions alloc] init];
            opts.languageVersion = MTLLanguageVersion3_1;
            opts.mathMode = MTLMathModeFast;
            NSError* err = nil;
            id<MTLLibrary> lib = [ctx->device newLibraryWithSource:[NSString stringWithUTF8String:msl_code.c_str()]
                                                           options:opts
                                                             error:&err];
            if (!lib) {
                std::string msg = (err && err.localizedDescription) ? err.localizedDescription.UTF8String : "MSL compile failed";
                set_err(err_buf, err_cap, std::string(label) + ": " + msg);
            }
            return lib;
        };

        auto get_unspec_fn = [](id<MTLLibrary> lib, NSString* name) -> id<MTLFunction> {
            if (!lib || !name) return nil;
            id<MTLFunction> fn = [lib newFunctionWithName:name];
            if (fn && fn.functionConstantsDictionary.count > 0u) {
                MTLFunctionConstantValues* empty_fcv = [[MTLFunctionConstantValues alloc] init];
                NSError* ferr = nil;
                id<MTLFunction> sfn = [lib newFunctionWithName:name constantValues:empty_fcv error:&ferr];
                if (sfn) return sfn;
            }
            return fn;
        };

        for (NSDictionary* st in jsStages) {
            std::string vs_rel = st[@"vsShader"] ? [st[@"vsShader"] UTF8String] : "";
            std::string vs_entry = st[@"vsEntry"] ? [st[@"vsEntry"] UTF8String] : "";
            std::string fs_rel = st[@"fsShader"] ? [st[@"fsShader"] UTF8String] : "";
            std::string fs_entry = st[@"fsEntry"] ? [st[@"fsEntry"] UTF8String] : "";
            if (vs_rel.empty() || fs_rel.empty()) continue;

            std::string vs_src = load_slang_with_includes(root / vs_rel, root);
            std::string fs_src = (fs_rel == vs_rel) ? vs_src : load_slang_with_includes(root / fs_rel, root);
            if (vs_src.empty() || fs_src.empty()) {
                set_err(err_buf, err_cap, "Missing shader file referenced in pack.ts: " + vs_rel);
                delete pack;
                return nullptr;
            }

            if (!metality_transpile_slang_to_msl(vs_src.c_str(), vs_entry.c_str(), msl_buf.data(),
                                                static_cast<uint32_t>(msl_buf.size()), compile_err, sizeof(compile_err))) {
                set_err(err_buf, err_cap, std::string("Slang VS transpile failed: ") + compile_err);
                delete pack;
                return nullptr;
            }
            std::string vs_msl(msl_buf.data());

            if (!metality_transpile_slang_to_msl(fs_src.c_str(), fs_entry.c_str(), msl_buf.data(),
                                                static_cast<uint32_t>(msl_buf.size()), compile_err, sizeof(compile_err))) {
                set_err(err_buf, err_cap, std::string("Slang FS transpile failed: ") + compile_err);
                delete pack;
                return nullptr;
            }
            std::string fs_msl(msl_buf.data());

            if (ctx && ctx->device) {
                id<MTLLibrary> vlib = compile_slang_source(vs_msl, vs_entry.c_str());
                id<MTLLibrary> flib = compile_slang_source(fs_msl, fs_entry.c_str());
                if (!vlib || !flib) {
                    delete pack;
                    return nullptr;
                }
                id<MTLFunction> vfn = get_unspec_fn(vlib, [NSString stringWithUTF8String:vs_entry.c_str()]);
                id<MTLFunction> ffn = get_unspec_fn(flib, [NSString stringWithUTF8String:fs_entry.c_str()]);
                if (!vfn || !ffn) {
                    set_err(err_buf, err_cap, "Missing Metal entry point for stage " + fs_entry);
                    delete pack;
                    return nullptr;
                }

                MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
                rpd.vertexFunction = vfn;
                rpd.fragmentFunction = ffn;
                rpd.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;

                NSArray* targets = st[@"targets"];
                for (NSUInteger ti = 0; ti < targets.count; ++ti) {
                    id item = targets[ti];
                    if ([item isKindOfClass:[NSDictionary class]]) {
                        uint32_t tidx = [item[@"__id"] unsignedIntValue];
                        if (tidx < tex_formats.size()) {
                            rpd.colorAttachments[ti].pixelFormat = to_mtl_fmt(tex_formats[tidx]);
                        }
                    }
                }
                if (ctx->binary_archive) {
                    rpd.binaryArchives = @[ ctx->binary_archive ];
                }

                NSError* pso_err = nil;
                id<MTLRenderPipelineState> pso = [ctx->device newRenderPipelineStateWithDescriptor:rpd error:&pso_err];
                if (!pso) {
                    std::string msg = (pso_err && pso_err.localizedDescription) ? pso_err.localizedDescription.UTF8String : "Stage PSO failed";
                    set_err(err_buf, err_cap, msg);
                    delete pack;
                    return nullptr;
                }
                pack->compiled_psos.push_back(pso);
                sum.compiled_pso_count += 1;
            }
        }

        for (NSDictionary* pd in jsPasses) {
            std::string kind = pd[@"kind"] ? [pd[@"kind"] UTF8String] : "";
            std::string pname = pd[@"name"] ? [pd[@"name"] UTF8String] : "pass";

            std::vector<uint32_t> read_ids;
            for (NSNumber* ridx in pd[@"reads"]) {
                uint32_t tidx = [ridx unsignedIntValue];
                if (tidx < pack->exec_textures.size()) read_ids.push_back(tidx);
            }
            std::vector<uint32_t> write_ids;
            for (NSNumber* widx in pd[@"writes"]) {
                uint32_t tidx = [widx unsignedIntValue];
                if (tidx < pack->exec_textures.size()) write_ids.push_back(tidx);
            }

            if (kind == "COMPUTE") {
                std::string cs_rel = pd[@"shader"] ? [pd[@"shader"] UTF8String] : "";
                std::string cs_entry = pd[@"entry"] ? [pd[@"entry"] UTF8String] : "";
                std::string cs_src = load_slang_with_includes(root / cs_rel, root);
                if (cs_src.empty()) {
                    set_err(err_buf, err_cap, "Missing compute shader: " + cs_rel);
                    delete pack;
                    return nullptr;
                }
                if (!metality_transpile_slang_to_msl(cs_src.c_str(), cs_entry.c_str(), msl_buf.data(),
                                                    static_cast<uint32_t>(msl_buf.size()), compile_err, sizeof(compile_err))) {
                    set_err(err_buf, err_cap, std::string("Slang Compute transpile failed: ") + compile_err);
                    delete pack;
                    return nullptr;
                }
                if (ctx && ctx->device) {
                    id<MTLLibrary> lib = compile_slang_source(std::string(msl_buf.data()), cs_entry.c_str());
                    if (!lib) {
                        delete pack;
                        return nullptr;
                    }
                    id<MTLFunction> cfn = get_unspec_fn(lib, [NSString stringWithUTF8String:cs_entry.c_str()]);
                    if (!cfn) {
                        set_err(err_buf, err_cap, "Missing compute entry point " + cs_entry);
                        delete pack;
                        return nullptr;
                    }
                    const uint32_t wg_x = std::max<uint32_t>(1u, pd[@"wgX"] ? [pd[@"wgX"] unsignedIntValue] : 8u);
                    const uint32_t wg_y = std::max<uint32_t>(1u, pd[@"wgY"] ? [pd[@"wgY"] unsignedIntValue] : 8u);
                    const uint32_t wg_z = std::max<uint32_t>(1u, pd[@"wgZ"] ? [pd[@"wgZ"] unsignedIntValue] : 1u);
                    MTLComputePipelineDescriptor* cpd = [[MTLComputePipelineDescriptor alloc] init];
                    cpd.computeFunction = cfn;
                    cpd.threadGroupSizeIsMultipleOfThreadExecutionWidth = (((wg_x * wg_y * wg_z) % 32u) == 0u) ? YES : NO;
                    if (ctx->binary_archive) {
                        cpd.binaryArchives = @[ ctx->binary_archive ];
                    }
                    NSError* cpso_err = nil;
                    id<MTLComputePipelineState> cpso = [ctx->device newComputePipelineStateWithDescriptor:cpd
                                                                                                  options:0
                                                                                               reflection:nil
                                                                                                    error:&cpso_err];
                    if (!cpso) {
                        std::string msg = (cpso_err && cpso_err.localizedDescription) ? cpso_err.localizedDescription.UTF8String : "Compute PSO failed";
                        set_err(err_buf, err_cap, msg);
                        delete pack;
                        return nullptr;
                    }
                    if (ctx->binary_archive) {
                        NSError* arch_err = nil;
                        if ([ctx->binary_archive addComputePipelineFunctionsWithDescriptor:cpd error:&arch_err]) {
                            ctx->archive_dirty = true;
                        }
                    }
                    pack->compiled_compute_psos.push_back(cpso);
                    sum.compiled_pso_count += 1;

                    PassExecRecord prec;
                    prec.kind = PassExecRecord::COMPUTE;
                    prec.name = pname;
                    prec.compute_pso = cpso;
                    prec.msl_lib = lib;
                    prec.entry_name = cs_entry;
                    prec.supports_feature_spec = is_feature_specialized_pass(pname);
                    prec.wg_x = wg_x;
                    prec.wg_y = wg_y;
                    prec.wg_z = wg_z;
                    prec.bind_rt_scene = [pd[@"bindRayTracingScene"] boolValue];
                    prec.read_tex_indices = std::move(read_ids);
                    prec.write_tex_indices = std::move(write_ids);
                    pack->exec_passes.push_back(std::move(prec));
                }
                continue;
            }
            if (kind != "FULLSCREEN") continue;

            if (pname == "meteor_rt_history_copy") pack->has_rt_history_copy = true;
            else if (pname == "meteor_rt_reflect_history_copy") pack->has_rt_reflect_history_copy = true;
            else if (pname == "meteor_rt_gbuf_copy") pack->has_rt_gbuf_copy = true;

            std::string fs_rel = pd[@"shader"] ? [pd[@"shader"] UTF8String] : "";
            std::string fs_entry = pd[@"entry"] ? [pd[@"entry"] UTF8String] : "";
            std::string fs_src = load_slang_with_includes(root / fs_rel, root);
            if (fs_src.empty()) {
                set_err(err_buf, err_cap, "Missing pass shader: " + fs_rel);
                delete pack;
                return nullptr;
            }
            if (!metality_transpile_slang_to_msl(fs_src.c_str(), fs_entry.c_str(), msl_buf.data(),
                                                static_cast<uint32_t>(msl_buf.size()), compile_err, sizeof(compile_err))) {
                set_err(err_buf, err_cap, std::string("Slang pass transpile failed: ") + compile_err);
                delete pack;
                return nullptr;
            }

            if (ctx && ctx->device) {
                const std::string pass_msl(msl_buf.data());
                const bool needs_rt_bufs =
                    (pass_msl.find("[[buffer(1)]]") != std::string::npos) ||
                    (pass_msl.find("[[buffer(2)]]") != std::string::npos) ||
                    (pass_msl.find("[[buffer(3)]]") != std::string::npos) ||
                    (pass_msl.find("[[buffer(4)]]") != std::string::npos) ||
                    (pass_msl.find("[[buffer(6)]]") != std::string::npos);
                const bool needs_tile_buf = (pass_msl.find("[[buffer(5)]]") != std::string::npos);

                std::string combined_msl = pass_msl + "\n" + kFullscreenQuadVertexMsl;
                id<MTLLibrary> lib = compile_slang_source(combined_msl, fs_entry.c_str());
                if (!lib) {
                    delete pack;
                    return nullptr;
                }
                id<MTLFunction> vfn = get_unspec_fn(lib, @"vs_metality_fullscreen");
                id<MTLFunction> ffn = get_unspec_fn(lib, [NSString stringWithUTF8String:fs_entry.c_str()]);
                if (!vfn || !ffn) {
                    set_err(err_buf, err_cap, "Missing pass entry point " + fs_entry);
                    delete pack;
                    return nullptr;
                }

                MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
                rpd.vertexFunction = vfn;
                rpd.fragmentFunction = ffn;

                bool targets_builtin_color = false;
                std::vector<MTLPixelFormat> color_formats;
                for (NSUInteger wi = 0; wi < write_ids.size(); ++wi) {
                    uint32_t tidx = write_ids[wi];
                    if (tidx < tex_formats.size()) {
                        MTLPixelFormat fmt = to_mtl_fmt(tex_formats[tidx]);
                        rpd.colorAttachments[wi].pixelFormat = fmt;
                        color_formats.push_back(fmt);
                        if (wi == 0 && pack->exec_textures[tidx].is_builtin_color) {
                            targets_builtin_color = true;
                        }
                    }
                }
                if (ctx->binary_archive) {
                    rpd.binaryArchives = @[ ctx->binary_archive ];
                }

                NSError* pso_err = nil;
                id<MTLRenderPipelineState> pso = [ctx->device newRenderPipelineStateWithDescriptor:rpd error:&pso_err];
                if (!pso) {
                    std::string msg = (pso_err && pso_err.localizedDescription) ? pso_err.localizedDescription.UTF8String : "Pass PSO failed";
                    set_err(err_buf, err_cap, msg);
                    delete pack;
                    return nullptr;
                }
                if (ctx->binary_archive) {
                    NSError* arch_err = nil;
                    if ([ctx->binary_archive addRenderPipelineFunctionsWithDescriptor:rpd error:&arch_err]) {
                        ctx->archive_dirty = true;
                    }
                }
                pack->compiled_psos.push_back(pso);
                sum.compiled_pso_count += 1;

                id<MTLRenderPipelineState> pso_hdr = nil;
                if (targets_builtin_color && write_ids.size() == 1u) {
                    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
                    NSError* hdr_err = nil;
                    pso_hdr = [ctx->device newRenderPipelineStateWithDescriptor:rpd error:&hdr_err];
                    if (pso_hdr && ctx->binary_archive) {
                        NSError* arch_err = nil;
                        if ([ctx->binary_archive addRenderPipelineFunctionsWithDescriptor:rpd error:&arch_err]) {
                            ctx->archive_dirty = true;
                        }
                    }
                }

                PassExecRecord prec;
                prec.kind = PassExecRecord::FULLSCREEN;
                prec.name = pname;
                prec.render_pso = pso;
                prec.render_pso_hdr = pso_hdr;
                prec.msl_lib = lib;
                prec.vertex_fn = vfn;
                prec.entry_name = fs_entry;
                prec.supports_feature_spec = is_feature_specialized_pass(pname);
                prec.targets_builtin_color = targets_builtin_color;
                prec.color_formats = std::move(color_formats);
                prec.needs_rt_fragment_buffers = needs_rt_bufs;
                prec.needs_tile_light_buffer = needs_tile_buf;
                prec.read_tex_indices = std::move(read_ids);
                prec.write_tex_indices = std::move(write_ids);
                pack->exec_passes.push_back(std::move(prec));
            }
        }

        // Compute minimal Apple Silicon MTLTextureUsage per texture:
        // - Strip MTLTextureUsageShaderWrite from fragment-only render targets (RE-ENABLES hardware lossless compression!)
        // - Strip MTLTextureUsageRenderTarget from compute-only targets
        // - Skip allocating unreferenced textures (deletes dead 21.25 MB __builtin_motion_vectors when unused!)
        for (const auto& prec : pack->exec_passes) {
            for (uint32_t rid : prec.read_tex_indices) {
                if (rid < pack->exec_textures.size()) {
                    pack->exec_textures[rid].is_referenced = true;
                }
            }
            for (uint32_t wid : prec.write_tex_indices) {
                if (wid < pack->exec_textures.size()) {
                    pack->exec_textures[wid].is_referenced = true;
                    if (prec.kind == PassExecRecord::COMPUTE) {
                        pack->exec_textures[wid].written_by_compute = true;
                    } else {
                        pack->exec_textures[wid].written_by_render = true;
                    }
                }
            }
        }
        if (jsMfx && [jsMfx isKindOfClass:[NSDictionary class]]) {
            for (NSString* k in @[@"inputColor", @"depth", @"motionVectors", @"outputColor"]) {
                NSNumber* idxNum = jsMfx[k];
                if (idxNum && [idxNum intValue] >= 0) {
                    uint32_t tidx = static_cast<uint32_t>([idxNum intValue]);
                    if (tidx < pack->exec_textures.size()) {
                        pack->exec_textures[tidx].is_referenced = true;
                        if ([k isEqualToString:@"outputColor"]) {
                            pack->exec_textures[tidx].written_by_compute = true;
                        }
                    }
                }
            }
        }
        auto sync_pingpong_pair_usage = [&](uint32_t a, uint32_t b) {
            if (a < pack->exec_textures.size() && b < pack->exec_textures.size()) {
                auto& ta = pack->exec_textures[a];
                auto& tb = pack->exec_textures[b];
                const bool ref = ta.is_referenced || tb.is_referenced;
                const bool wr = ta.written_by_render || tb.written_by_render;
                const bool wc = ta.written_by_compute || tb.written_by_compute;
                ta.is_referenced = tb.is_referenced = ref;
                ta.written_by_render = tb.written_by_render = wr;
                ta.written_by_compute = tb.written_by_compute = wc;
            }
        };
        if (!pack->has_rt_history_copy) {
            sync_pingpong_pair_usage(pack->rt_gi_temporal_idx, pack->rt_gi_history_idx);
            sync_pingpong_pair_usage(pack->rt_sun_temporal_idx, pack->rt_sun_history_idx);
        }
        if (!pack->has_rt_reflect_history_copy) {
            sync_pingpong_pair_usage(pack->rt_reflect_temporal_idx, pack->rt_reflect_history_idx);
        }
        if (!pack->has_rt_gbuf_copy) {
            sync_pingpong_pair_usage(pack->rt_gbuf_curr_idx, pack->rt_gbuf_history_idx);
        }

        if (ctx && ctx->device) {
            bool builtin_color_written = false;
            pack->needs_scene_color_snapshot = false;
            for (const auto& prec : pack->exec_passes) {
                bool reads_c = false;
                bool writes_c = false;
                for (uint32_t rid : prec.read_tex_indices) {
                    if (rid < pack->exec_textures.size() && pack->exec_textures[rid].is_builtin_color) {
                        reads_c = true;
                    }
                }
                for (uint32_t wid : prec.write_tex_indices) {
                    if (wid < pack->exec_textures.size() && pack->exec_textures[wid].is_builtin_color) {
                        writes_c = true;
                    }
                }
                if (reads_c && (writes_c || builtin_color_written)) {
                    pack->needs_scene_color_snapshot = true;
                    break;
                }
                if (writes_c) {
                    builtin_color_written = true;
                }
            }

            MTLCompileOptions* cull_opts = [[MTLCompileOptions alloc] init];
            cull_opts.languageVersion = MTLLanguageVersion3_1;
            cull_opts.mathMode = MTLMathModeFast;
            NSError* cull_err = nil;
            id<MTLLibrary> cull_lib = [ctx->device newLibraryWithSource:[NSString stringWithUTF8String:kTileLightCullMsl]
                                                                options:cull_opts
                                                                  error:&cull_err];
            if (cull_lib) {
                id<MTLFunction> cull_fn = [cull_lib newFunctionWithName:@"cs_metality_tile_light_cull"];
                if (cull_fn) {
                    MTLComputePipelineDescriptor* tcpd = [[MTLComputePipelineDescriptor alloc] init];
                    tcpd.computeFunction = cull_fn;
                    tcpd.threadGroupSizeIsMultipleOfThreadExecutionWidth = YES;
                    if (ctx->binary_archive) {
                        tcpd.binaryArchives = @[ ctx->binary_archive ];
                    }
                    pack->tile_cull_pso = [ctx->device newComputePipelineStateWithDescriptor:tcpd
                                                                                     options:0
                                                                                  reflection:nil
                                                                                       error:&cull_err];
                    if (pack->tile_cull_pso && ctx->binary_archive) {
                        NSError* arch_err = nil;
                        if ([ctx->binary_archive addComputePipelineFunctionsWithDescriptor:tcpd error:&arch_err]) {
                            ctx->archive_dirty = true;
                        }
                    }
                }
            }
            uint32_t fb_hdr[64] = {};
            fb_hdr[0] = 1u;
            fb_hdr[1] = 1u;
            fb_hdr[2] = (1u | (1u << 16u));
            fb_hdr[3] = 0u;
            fb_hdr[4] = 4u;
            fb_hdr[5] = 64u;
            pack->tile_light_fallback_buf = [ctx->device newBufferWithBytes:fb_hdr
                                                                     length:256u
                                                                    options:MTLResourceStorageModeShared];
        }

        if (ctx && ctx->device && sum.upscaler_mode != METALITY_UPSCALE_OFF) {
            MetalityUpscalerDesc udesc{};
            udesc.mode = static_cast<MetalityUpscaleMode>(sum.upscaler_mode);
            udesc.input_width = internal_w;
            udesc.input_height = internal_h;
            udesc.output_width = screen_width;
            udesc.output_height = screen_height;
            udesc.color_format = METALITY_FORMAT_RGBA16_FLOAT;
            udesc.depth_format = METALITY_FORMAT_DEPTH32_FLOAT;
            udesc.motion_format = METALITY_FORMAT_RG16_FLOAT;
            udesc.output_format = METALITY_FORMAT_RGBA16_FLOAT;
            udesc.auto_exposure = 1;
            udesc.depth_reversed = 0;
            pack->upscaler = metality_upscaler_create(ctx, &udesc);
        }

        if (out_summary) {
            *out_summary = sum;
        }
        return pack;
    }
}

void metality_pack_destroy(MetalityPackHandle pack) {
    if (!pack) {
        return;
    }
    if (pack->upscaler) {
        metality_upscaler_destroy(pack->upscaler);
        pack->upscaler = nullptr;
    }
    delete pack;
}

void metality_pack_set_translucent_layer(
    MetalityContext* ctx,
    MetalityPackHandle pack,
    MetalityTextureHandle translucent_color,
    MetalityTextureHandle translucent_depth
) {
    (void)ctx;
    if (!pack) {
        return;
    }
    pack->translucent_color_handle = translucent_color;
    pack->translucent_depth_handle = translucent_depth;
}

extern "C" METALITY_API void metality_pack_set_pass_profile_enabled(bool enabled) {
    g_runtime_pass_profile.store(enabled, std::memory_order_relaxed);
}

extern "C" METALITY_API void metality_pack_reset_pass_profile(void) {
    auto& st = pass_profile_store();
    std::lock_guard<std::mutex> lock(st.mu);
    st.map.clear();
    st.order.clear();
}

extern "C" METALITY_API void metality_pack_dump_pass_profile(const char* label) {
    auto& st = pass_profile_store();
    std::lock_guard<std::mutex> lock(st.mu);
    if (st.map.empty()) {
        return;
    }
    double sum_avg = 0.0;
    for (const auto& name : st.order) {
        const auto& agg = st.map[name];
        if (agg.count > 0u) {
            sum_avg += agg.total_ms / static_cast<double>(agg.count);
        }
    }
    std::printf("  [PassProfile] %s (sum=%.2f ms/frame across %zu stages):\n",
                (label && label[0]) ? label : "PackPasses", sum_avg, st.order.size());
    for (const auto& name : st.order) {
        const auto& agg = st.map[name];
        const double avg = (agg.count > 0u) ? (agg.total_ms / static_cast<double>(agg.count)) : 0.0;
        const double pct = (sum_avg > 1e-6) ? (avg * 100.0 / sum_avg) : 0.0;
        std::printf("    - %-32s : %6.3f ms (%5.1f%%) [%llu samples]\n",
                    name.c_str(), avg, pct, static_cast<unsigned long long>(agg.count));
    }
    std::fflush(stdout);
}

bool metality_pack_execute(
    MetalityContext* ctx,
    MetalityPackHandle pack,
    MetalityRtSceneHandle opt_rt_scene,
    MetalityTextureHandle inout_scene_color,
    MetalityTextureHandle scene_depth,
    const MetalityWorldFrameUniforms* frame_uniforms
) {
    if (!ctx || !ctx->device || !ctx->active_command_buffer || !pack || !frame_uniforms) {
        return false;
    }
    @autoreleasepool {
        id<MTLTexture> t_color = find_ctx_texture(ctx, inout_scene_color);
        id<MTLTexture> t_depth = find_ctx_texture(ctx, scene_depth);
        if (!t_color) {
            return false;
        }
        if (pack->exec_passes.empty()) {
            pack->translucent_color_handle = 0;
        pack->translucent_depth_handle = 0;
        return true;
        }

        if (ctx->active_render_encoder) {
            [ctx->active_render_encoder endEncoding];
            ctx->active_render_encoder = nil;
            ctx->enc_state.reset();
            ctx->active_pass_width = 0;
            ctx->active_pass_height = 0;
        }

        const uint32_t screen_w = static_cast<uint32_t>(t_color.width);
        const uint32_t screen_h = static_cast<uint32_t>(t_color.height);

        // 解碼統一功能旗標與陰影階級（若外部未設定 bit 8，依預設全開與 user_params[3] 推導）
        uint32_t eff_flags = frame_uniforms->tonemap_mode;
        if ((eff_flags & 0x100u) == 0u) {
            const float sq = (frame_uniforms->user_params[3] > 0.0f) ? frame_uniforms->user_params[3] : 1.0f;
            uint32_t tier = 2u;
            if (sq < 0.72f) tier = 0u;
            else if (sq < 0.90f) tier = 1u;
            else if (sq >= 1.15f) tier = 3u;
            eff_flags = (eff_flags & 1u) | 0x1FF00u | (tier << 17);
        }
        const bool f_shadows = (eff_flags & 0x200u) != 0u;
        const bool f_refl    = (eff_flags & 0x400u) != 0u;
        const bool f_clouds  = (eff_flags & 0x1000u) != 0u;
        const bool f_godrays = (eff_flags & 0x2000u) != 0u;
        const bool f_bloom   = (eff_flags & 0x4000u) != 0u;
        const bool f_gi_ao   = (eff_flags & 0x8000u) != 0u;
        const uint32_t shadow_tier = (eff_flags >> 17) & 3u;
        const bool profile_passes = is_pass_profile_enabled() && (ctx->active_drawable == nil);
        auto flush_profile_cb = [&](const char* stage_name, bool record_timing) {
            if (!profile_passes || !ctx->active_command_buffer) {
                return;
            }
            id<MTLCommandBuffer> prev = ctx->active_command_buffer;
            [prev commit];
            [prev waitUntilCompleted];
            if (record_timing && prev.GPUEndTime > prev.GPUStartTime && stage_name && stage_name[0]) {
                record_pass_profile_sample(stage_name, (prev.GPUEndTime - prev.GPUStartTime) * 1000.0);
            }
            ctx->active_command_buffer = [ctx->command_queue commandBuffer];
            ctx->active_command_buffer.label = @"MetalityFrameProfiled";
        };

        // 1. 僅在有讀寫 Hazard 或外部輸入無 ShaderRead 權限時才執行 SceneColor Blit 快照（Zero-Copy Fast Path）
        const bool do_snapshot = pack->needs_scene_color_snapshot || ((t_color.usage & MTLTextureUsageShaderRead) == 0);
        if (do_snapshot) {
            if (!pack->scene_color_snapshot ||
                pack->snapshot_w != screen_w ||
                pack->snapshot_h != screen_h ||
                pack->snapshot_fmt != t_color.pixelFormat) {
                MTLTextureDescriptor* sd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:t_color.pixelFormat
                                                                                              width:screen_w
                                                                                             height:screen_h
                                                                                          mipmapped:NO];
                sd.usage = MTLTextureUsageShaderRead;
                sd.storageMode = MTLStorageModePrivate;
                pack->scene_color_snapshot = [ctx->device newTextureWithDescriptor:sd];
                pack->scene_color_snapshot.label = @"MetalitySceneColorSnapshot";
                pack->snapshot_w = screen_w;
                pack->snapshot_h = screen_h;
                pack->snapshot_fmt = t_color.pixelFormat;
            }
            id<MTLBlitCommandEncoder> blit = [ctx->active_command_buffer blitCommandEncoder];
            [blit copyFromTexture:t_color
                      sourceSlice:0
                      sourceLevel:0
                     sourceOrigin:MTLOriginMake(0, 0, 0)
                       sourceSize:MTLSizeMake(screen_w, screen_h, 1)
                        toTexture:pack->scene_color_snapshot
                 destinationSlice:0
                 destinationLevel:0
                destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
        }

        if (!pack->fallback_black_tex) {
            MTLTextureDescriptor* bd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA16Float
                                                                                          width:1 height:1 mipmapped:NO];
            bd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
            bd.storageMode = MTLStorageModePrivate;
            pack->fallback_black_tex = [ctx->device newTextureWithDescriptor:bd];
            pack->fallback_black_tex.label = @"MetalityFallbackBlack";
            if (pack->fallback_black_tex) {
                MTLRenderPassDescriptor* brpd = [MTLRenderPassDescriptor renderPassDescriptor];
                brpd.colorAttachments[0].texture = pack->fallback_black_tex;
                brpd.colorAttachments[0].loadAction = MTLLoadActionClear;
                brpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                brpd.colorAttachments[0].clearColor = MTLClearColorMake(0.0, 0.0, 0.0, 0.0);
                [[ctx->active_command_buffer renderCommandEncoderWithDescriptor:brpd] endEncoding];
            }
        }

        // 2. 依當前解析度與引擎縮放比動態配置／調整所有中間紋理（1.0x / 0.5x / 0.25x）與 MetalFX Spatial 目標
        const float rscale = std::clamp(ctx->shader_render_scale, 0.5f, 1.0f);
        const bool use_spatial_upscale =
            (rscale < 0.99f) &&
            (screen_w >= 128u && screen_h >= 128u) &&
            [MTLFXSpatialScalerDescriptor supportsDevice:ctx->device];
        const uint32_t color_in_w = use_spatial_upscale
            ? std::max<uint32_t>(64u, static_cast<uint32_t>(std::lround(screen_w * rscale)) & ~1u)
            : screen_w;
        const uint32_t color_in_h = use_spatial_upscale
            ? std::max<uint32_t>(64u, static_cast<uint32_t>(std::lround(screen_h * rscale)) & ~1u)
            : screen_h;
        id<MTLTexture> final_color_target = t_color;
        if (use_spatial_upscale) {
            if (!pack->runtime_spatial_scaler ||
                pack->runtime_scaler_in_w != color_in_w ||
                pack->runtime_scaler_in_h != color_in_h ||
                pack->runtime_scaler_out_w != screen_w ||
                pack->runtime_scaler_out_h != screen_h ||
                pack->runtime_scaler_fmt != t_color.pixelFormat) {
                MTLFXSpatialScalerDescriptor* sd = [[MTLFXSpatialScalerDescriptor alloc] init];
                sd.colorTextureFormat = t_color.pixelFormat;
                sd.outputTextureFormat = t_color.pixelFormat;
                sd.inputWidth = color_in_w;
                sd.inputHeight = color_in_h;
                sd.outputWidth = screen_w;
                sd.outputHeight = screen_h;
                sd.colorProcessingMode = (t_color.pixelFormat == MTLPixelFormatRGBA16Float)
                    ? MTLFXSpatialScalerColorProcessingModeHDR
                    : MTLFXSpatialScalerColorProcessingModePerceptual;
                pack->runtime_spatial_scaler = [sd newSpatialScalerWithDevice:ctx->device];
                pack->runtime_scaler_in_w = color_in_w;
                pack->runtime_scaler_in_h = color_in_h;
                pack->runtime_scaler_out_w = screen_w;
                pack->runtime_scaler_out_h = screen_h;
                pack->runtime_scaler_fmt = t_color.pixelFormat;
            }
            if (pack->runtime_spatial_scaler) {
                const MTLTextureUsage req_in = pack->runtime_spatial_scaler.colorTextureUsage;
                if (!pack->upscale_input_tex ||
                    static_cast<uint32_t>(pack->upscale_input_tex.width) != color_in_w ||
                    static_cast<uint32_t>(pack->upscale_input_tex.height) != color_in_h ||
                    pack->upscale_input_tex.pixelFormat != t_color.pixelFormat ||
                    (pack->upscale_input_tex.usage & req_in) != req_in) {
                    MTLTextureDescriptor* ud = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:t_color.pixelFormat
                                                                                                  width:color_in_w
                                                                                                 height:color_in_h
                                                                                              mipmapped:NO];
                    ud.usage = MTLTextureUsageRenderTarget | MTLTextureUsageShaderRead | req_in;
                    ud.storageMode = MTLStorageModePrivate;
                    pack->upscale_input_tex = [ctx->device newTextureWithDescriptor:ud];
                    pack->upscale_input_tex.label = @"MetalitySpatialUpscaleInput";
                }
                if (pack->upscale_input_tex) {
                    final_color_target = pack->upscale_input_tex;
                }
            }
        }

        for (auto& tspec : pack->exec_textures) {
            if (tspec.is_builtin_color || tspec.is_builtin_depth || tspec.is_builtin_shadow ||
                tspec.is_builtin_entity_shadow || !tspec.is_referenced) {
                continue;
            }
            uint32_t tw = 1u;
            uint32_t th = 1u;
            if (tspec.use_scale) {
                double raw_w = static_cast<double>(screen_w) * tspec.scale_factor * rscale;
                double raw_h = static_cast<double>(screen_h) * tspec.scale_factor * rscale;
                // Cap Retina (>1080p) 0.5x indirect passes: Dusk uses 960x540 (768x432 LOW/MEDIUM); Zenith keeps 1024x576 (854x480);
                // 1.0x geometry/composite/water/tonemap stay 100% native Retina resolution.
                const bool is_dusk_non_rt = pack->uses_builtin_shadow_map && !pack->enable_hw_raytracing;
                const double max_half_res_pixels = is_dusk_non_rt
                    ? ((shadow_tier <= 1u && !f_gi_ao && !f_refl) ? (768.0 * 432.0) : (960.0 * 540.0))
                    : ((shadow_tier <= 1u && !f_gi_ao && !f_refl) ? (854.0 * 480.0) : (1024.0 * 576.0));
                if (tspec.scale_factor >= 0.45f && tspec.scale_factor <= 0.55f &&
                    (raw_w * raw_h) > max_half_res_pixels) {
                    const double s = std::sqrt(max_half_res_pixels / (raw_w * raw_h));
                    tw = std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(raw_w * s)) & ~1u);
                    th = std::max<uint32_t>(2u, static_cast<uint32_t>(std::lround(raw_h * s)) & ~1u);
                } else {
                    tw = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(raw_w)));
                    th = std::max<uint32_t>(1u, static_cast<uint32_t>(std::lround(raw_h)));
                }
            } else {
                tw = std::max<uint32_t>(1u, tspec.fixed_w);
                th = std::max<uint32_t>(1u, tspec.fixed_h);
            }
            if (!tspec.runtime_tex || tspec.alloc_w != tw || tspec.alloc_h != th) {
                MTLTextureDescriptor* td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:to_mtl_fmt(tspec.format)
                                                                                              width:tw
                                                                                             height:th
                                                                                          mipmapped:NO];
                // Minimal Apple Silicon texture usage: omit ShaderWrite on fragment-only targets to enable hardware lossless compression!
                MTLTextureUsage usage = MTLTextureUsageShaderRead;
                if (tspec.written_by_render) usage |= MTLTextureUsageRenderTarget;
                if (tspec.written_by_compute) usage |= MTLTextureUsageShaderWrite;
                if (usage == MTLTextureUsageShaderRead) usage |= MTLTextureUsageRenderTarget;
                td.usage = usage;
                td.storageMode = MTLStorageModePrivate;
                tspec.runtime_tex = [ctx->device newTextureWithDescriptor:td];
                tspec.runtime_tex.label = [NSString stringWithUTF8String:tspec.name.c_str()];
                tspec.alloc_w = tw;
                tspec.alloc_h = th;
            }
        }

        auto ensure_fallback_shadow_tex = [&]() -> id<MTLTexture> {
            if (!pack->fallback_shadow_tex) {
                MTLTextureDescriptor* sd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatDepth32Float
                                                                                              width:1 height:1 mipmapped:NO];
                sd.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget;
                sd.storageMode = MTLStorageModePrivate;
                pack->fallback_shadow_tex = [ctx->device newTextureWithDescriptor:sd];
                pack->fallback_shadow_cleared = false;
            }
            if (pack->fallback_shadow_tex && !pack->fallback_shadow_cleared) {
                MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                rpd.depthAttachment.texture = pack->fallback_shadow_tex;
                rpd.depthAttachment.loadAction = MTLLoadActionClear;
                rpd.depthAttachment.storeAction = MTLStoreActionStore;
                rpd.depthAttachment.clearDepth = 1.0;
                [[ctx->active_command_buffer renderCommandEncoderWithDescriptor:rpd] endEncoding];
                pack->fallback_shadow_cleared = true;
            }
            return pack->fallback_shadow_tex;
        };

        metality::RasterShadowRenderResult shadow_res{};
        if (pack->uses_builtin_shadow_map) {
            flush_profile_cb(nullptr, false);
            if (f_shadows && opt_rt_scene) {
                uint32_t dyn_res = 1024u;
                uint32_t dyn_cascades = 2u;
                if (shadow_tier == 0u) { dyn_res = 1024u; dyn_cascades = 1u; }
                else if (shadow_tier == 1u) { dyn_res = 1280u; dyn_cascades = 2u; }
                else if (shadow_tier == 2u) { dyn_res = 1536u; dyn_cascades = 2u; }
                else { dyn_res = 2048u; dyn_cascades = 2u; }
                shadow_res = metality::render_raster_shadow_map(ctx, opt_rt_scene, frame_uniforms, dyn_res, dyn_cascades);
            }
            if (!shadow_res.shadow_atlas_tex) {
                shadow_res.shadow_atlas_tex = ensure_fallback_shadow_tex();
            }
            flush_profile_cb("RasterShadowMap", true);
        }

        metality::EntityShadowRenderResult ent_shadow_res{};
        if (pack->uses_builtin_entity_shadow_map) {
            flush_profile_cb(nullptr, false);
            if (opt_rt_scene) {
                ent_shadow_res = metality::render_entity_shadow_map(
                    ctx, opt_rt_scene, frame_uniforms, f_shadows ? 2048u : 0u, pack->uses_builtin_shadow_map);
            }
            if (!ent_shadow_res.entity_shadow_tex) {
                ent_shadow_res.entity_shadow_tex = ensure_fallback_shadow_tex();
            }
            flush_profile_cb("EntityShadowMap", true);
        }

        const bool skip_dusk_blur = (!f_shadows && !f_gi_ao);
        const bool skip_rt_denoise = (!f_shadows && !f_gi_ao);
        std::vector<uint8_t> tex_skipped(pack->exec_textures.size(), 0u);

        auto resolve_read_tex = [&](uint32_t tidx) -> id<MTLTexture> {
            if (tidx >= pack->exec_textures.size()) return nil;
            if (tidx == pack->dusk_lighting_filtered_idx && skip_dusk_blur &&
                pack->dusk_lighting_raw_idx < pack->exec_textures.size()) {
                return pack->exec_textures[pack->dusk_lighting_raw_idx].runtime_tex;
            }
            if (tidx == pack->dusk_sun_filtered_idx && skip_dusk_blur &&
                pack->dusk_sun_raw_idx < pack->exec_textures.size()) {
                return pack->exec_textures[pack->dusk_sun_raw_idx].runtime_tex;
            }
            if ((tidx == pack->rt_gi_step2_idx || tidx == pack->rt_gi_step3_idx) && skip_rt_denoise &&
                pack->rt_gi_raw_idx < pack->exec_textures.size()) {
                return pack->exec_textures[pack->rt_gi_raw_idx].runtime_tex;
            }
            if ((tidx == pack->rt_sun_step2_idx || tidx == pack->rt_sun_step3_idx) && skip_rt_denoise &&
                pack->rt_sun_raw_idx < pack->exec_textures.size()) {
                return pack->exec_textures[pack->rt_sun_raw_idx].runtime_tex;
            }
            if (tex_skipped[tidx]) {
                return pack->fallback_black_tex;
            }
            const auto& ts = pack->exec_textures[tidx];
            if (ts.is_builtin_color) return do_snapshot ? pack->scene_color_snapshot : t_color;
            if (ts.is_builtin_depth) return t_depth ? t_depth : (do_snapshot ? pack->scene_color_snapshot : t_color);
            if (ts.is_builtin_shadow) return shadow_res.shadow_atlas_tex;
            if (ts.is_builtin_entity_shadow) return ent_shadow_res.entity_shadow_tex;
            return ts.runtime_tex;
        };

        auto resolve_write_tex = [&](uint32_t tidx) -> id<MTLTexture> {
            if (tidx >= pack->exec_textures.size()) return nil;
            const auto& ts = pack->exec_textures[tidx];
            if (ts.is_builtin_color) return final_color_target;
            if (ts.is_builtin_depth) return t_depth;
            return ts.runtime_tex;
        };

        // 2b. GPU Compute 32x32 Screen-Tile Light Culling（一次執行，供全幀點光源與水面/PBR鏡面共用）
        if (opt_rt_scene && frame_uniforms) {
            metality::reprioritize_rt_emissive_lights_for_view(opt_rt_scene, frame_uniforms);
        }
        const metality::RtSceneCustomBindResult rt_state = metality::query_rt_scene_state(opt_rt_scene);
        id<MTLBuffer> active_tile_light_buf = pack->tile_light_fallback_buf;
        if (pack->tile_cull_pso && opt_rt_scene && t_depth && rt_state.emissive_light_count > 0u) {
            const uint32_t tiles_x = (screen_w + 31u) / 32u;
            const uint32_t tiles_y = (screen_h + 31u) / 32u;
            const NSUInteger need_bytes = static_cast<NSUInteger>(8u + tiles_x * tiles_y * 256u) * sizeof(uint32_t);
            if (!pack->tile_light_buf || pack->tile_light_buf_bytes < need_bytes) {
                const NSUInteger alloc_bytes = std::max<NSUInteger>(need_bytes, need_bytes + 32u * 1024u);
                pack->tile_light_buf = [ctx->device newBufferWithLength:alloc_bytes
                                                               options:MTLResourceStorageModePrivate];
                pack->tile_light_buf.label = @"MetalityTileLightGrid";
                pack->tile_light_buf_bytes = alloc_bytes;
            }
            if (pack->tile_light_buf) {
                flush_profile_cb(nullptr, false);
                uint32_t emit_cnt = 0u;
                id<MTLBuffer> emit_buf = metality::get_rt_emissive_light_buffer(ctx->device, opt_rt_scene, &emit_cnt);
                MetalityWorldFrameUniforms cull_u = *frame_uniforms;
                cull_u.width = screen_w;
                cull_u.height = screen_h;
                id<MTLComputeCommandEncoder> ce = [ctx->active_command_buffer computeCommandEncoder];
                if (ce) {
                    ce.label = @"MetalityTileLightCull";
                    [ce setComputePipelineState:pack->tile_cull_pso];
                    [ce setBytes:&cull_u length:sizeof(cull_u) atIndex:0];
                    [ce setBuffer:emit_buf offset:0 atIndex:1];
                    [ce setBuffer:pack->tile_light_buf offset:0 atIndex:2];
                    id<MTLTexture> t_tr_dep_cull = (pack->translucent_depth_handle != 0) ? find_ctx_texture(ctx, pack->translucent_depth_handle) : nil;
                    [ce setTexture:t_depth atIndex:0];
                    [ce setTexture:(t_tr_dep_cull ? t_tr_dep_cull : t_depth) atIndex:1];
                    [ce dispatchThreadgroups:MTLSizeMake(tiles_x, tiles_y, 1)
                       threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
                    [ce endEncoding];
                    active_tile_light_buf = pack->tile_light_buf;
                    flush_profile_cb("TileLightCull", true);
                }
            }
        }

        // 3. 依排程順序執行 COMPUTE 與 FULLSCREEN Pass（停用的特效直接略過 GPU Pass）
        auto should_skip_pass = [&](const std::string& pname) -> bool {
            if (pname == "meteor_dusk_lighting_blur" ||
                pname == "meteor_dusk_lighting_blur_2") return skip_dusk_blur;
            if (pname == "meteor_rt_temporal" ||
                pname == "meteor_rt_history_copy" ||
                pname == "meteor_rt_atrous_1" ||
                pname == "meteor_rt_atrous_2" ||
                pname == "meteor_rt_atrous_3") return skip_rt_denoise;
            if (pname == "meteor_rt_gbuf_copy") return (skip_rt_denoise && !f_refl);
            if (pname == "meteor_dusk_ssr" ||
                pname == "meteor_rt_reflect_temporal" ||
                pname == "meteor_rt_reflect_history_copy") return !f_refl;
            if (pname == "meteor_clouds_qres") return !f_clouds;
            if (pname == "meteor_volumetric_godrays") return !f_godrays;
            if (pname.rfind("meteor_bloom_", 0) == 0) return !f_bloom;
            return false;
        };
        const uint32_t spec_key = (eff_flags & 0x7FF00u);
        auto get_spec_compute_pso = [&](PassExecRecord& prec) -> id<MTLComputePipelineState> {
            if (!prec.supports_feature_spec || !prec.msl_lib || prec.entry_name.empty()) {
                return prec.compute_pso;
            }
            auto it = prec.spec_compute_psos.find(spec_key);
            if (it != prec.spec_compute_psos.end()) {
                return it->second;
            }
            MTLFunctionConstantValues* fcv = [[MTLFunctionConstantValues alloc] init];
            uint32_t sc_val = spec_key;
            [fcv setConstantValue:&sc_val type:MTLDataTypeUInt atIndex:0];
            NSError* fn_err = nil;
            id<MTLFunction> spec_fn = [prec.msl_lib newFunctionWithName:[NSString stringWithUTF8String:prec.entry_name.c_str()]
                                                          constantValues:fcv
                                                                   error:&fn_err];
            id<MTLComputePipelineState> spec_pso = nil;
            if (spec_fn) {
                MTLComputePipelineDescriptor* cpd = [[MTLComputePipelineDescriptor alloc] init];
                cpd.computeFunction = spec_fn;
                cpd.threadGroupSizeIsMultipleOfThreadExecutionWidth =
                    (((prec.wg_x * prec.wg_y * prec.wg_z) % 32u) == 0u) ? YES : NO;
                if (ctx->binary_archive) {
                    cpd.binaryArchives = @[ ctx->binary_archive ];
                }
                NSError* cpso_err = nil;
                spec_pso = [ctx->device newComputePipelineStateWithDescriptor:cpd
                                                                      options:0
                                                                   reflection:nil
                                                                        error:&cpso_err];
                if (spec_pso && ctx->binary_archive) {
                    NSError* arch_err = nil;
                    if ([ctx->binary_archive addComputePipelineFunctionsWithDescriptor:cpd error:&arch_err]) {
                        ctx->archive_dirty = true;
                    }
                }
            }
            if (!spec_pso) {
                spec_pso = prec.compute_pso;
            }
            prec.spec_compute_psos.emplace(spec_key, spec_pso);
            return spec_pso;
        };

        auto get_spec_render_pso = [&](PassExecRecord& prec, bool use_hdr) -> id<MTLRenderPipelineState> {
            id<MTLRenderPipelineState> fallback = use_hdr && prec.render_pso_hdr ? prec.render_pso_hdr : prec.render_pso;
            if (!prec.supports_feature_spec || !prec.msl_lib || !prec.vertex_fn || prec.entry_name.empty()) {
                return fallback;
            }
            auto& cache = use_hdr ? prec.spec_render_psos_hdr : prec.spec_render_psos;
            auto it = cache.find(spec_key);
            if (it != cache.end()) {
                return it->second;
            }
            MTLFunctionConstantValues* fcv = [[MTLFunctionConstantValues alloc] init];
            uint32_t sc_val = spec_key;
            [fcv setConstantValue:&sc_val type:MTLDataTypeUInt atIndex:0];
            NSError* fn_err = nil;
            id<MTLFunction> spec_fn = [prec.msl_lib newFunctionWithName:[NSString stringWithUTF8String:prec.entry_name.c_str()]
                                                          constantValues:fcv
                                                                   error:&fn_err];
            id<MTLRenderPipelineState> spec_pso = nil;
            if (spec_fn) {
                MTLRenderPipelineDescriptor* rpd = [[MTLRenderPipelineDescriptor alloc] init];
                rpd.vertexFunction = prec.vertex_fn;
                rpd.fragmentFunction = spec_fn;
                if (use_hdr) {
                    rpd.colorAttachments[0].pixelFormat = MTLPixelFormatRGBA16Float;
                } else {
                    for (NSUInteger wi = 0; wi < prec.color_formats.size(); ++wi) {
                        rpd.colorAttachments[wi].pixelFormat = prec.color_formats[wi];
                    }
                }
                if (ctx->binary_archive) {
                    rpd.binaryArchives = @[ ctx->binary_archive ];
                }
                NSError* pso_err = nil;
                spec_pso = [ctx->device newRenderPipelineStateWithDescriptor:rpd error:&pso_err];
                if (spec_pso && ctx->binary_archive) {
                    NSError* arch_err = nil;
                    if ([ctx->binary_archive addRenderPipelineFunctionsWithDescriptor:rpd error:&arch_err]) {
                        ctx->archive_dirty = true;
                    }
                }
            }
            if (!spec_pso) {
                spec_pso = fallback;
            }
            cache.emplace(spec_key, spec_pso);
            return spec_pso;
        };

        for (auto& prec : pack->exec_passes) {
            if (should_skip_pass(prec.name)) {
                for (uint32_t wid : prec.write_tex_indices) {
                    if (wid < tex_skipped.size()) tex_skipped[wid] = 1u;
                }
                continue;
            }
            id<MTLTexture> primary_write = prec.write_tex_indices.empty()
                    ? final_color_target
                    : resolve_write_tex(prec.write_tex_indices[0]);
            if (!primary_write) {
                continue;
            }
            const uint32_t target_w = static_cast<uint32_t>(primary_write.width);
            const uint32_t target_h = static_cast<uint32_t>(primary_write.height);

            MetalityWorldFrameUniforms local_u = *frame_uniforms;
            local_u.tonemap_mode = eff_flags;
            if (local_u.tonemap_params[0] <= 0.0f) {
                local_u.tonemap_params[0] = 0.90f;
                local_u.tonemap_params[1] = 1.16f;
                local_u.tonemap_params[2] = 1.16f;
                local_u.tonemap_params[3] = 1.25f;
            }
            if (local_u.lighting_params[0] <= 0.0f) {
                local_u.lighting_params[0] = 1.22f;
                local_u.lighting_params[1] = 1.18f;
                local_u.lighting_params[2] = 1.12f;
                local_u.lighting_params[3] = 0.65f;
            }
            if (local_u.surface_params[0] <= 0.0f) {
                local_u.surface_params[0] = 1.15f;
                local_u.surface_params[1] = 1.15f;
                local_u.surface_params[2] = 1.15f;
                local_u.surface_params[3] = 1.10f;
            }
            local_u.width = target_w;
            local_u.height = target_h;
            local_u.rt_hardware_active = (pack->enable_hw_raytracing && rt_state.hardware_active) ? 1u : 0u;
            local_u.rt_instance_count = rt_state.instance_count;
            if (rt_state.voxel_valid) {
                local_u.voxel_origin[0] = rt_state.voxel_origin[0];
                local_u.voxel_origin[1] = rt_state.voxel_origin[1];
                local_u.voxel_origin[2] = rt_state.voxel_origin[2];
                local_u.voxel_origin[3] = static_cast<int32_t>(rt_state.voxel_flags != 0u ? rt_state.voxel_flags : 1u);
            }

            if (prec.kind == PassExecRecord::COMPUTE) {
                id<MTLComputePipelineState> active_compute_pso = get_spec_compute_pso(prec);
                if (!active_compute_pso) continue;
                flush_profile_cb(nullptr, false);
                id<MTLComputeCommandEncoder> ce = [ctx->active_command_buffer computeCommandEncoder];
                if (!ce) return false;
                ce.label = [NSString stringWithUTF8String:prec.name.c_str()];
                [ce setComputePipelineState:active_compute_pso];

                if (prec.bind_rt_scene) {
                    metality::RtSceneCustomBindResult rtb =
                            metality::bind_rt_scene_for_custom_compute(ctx->device, opt_rt_scene, ce, 1u, 2u, 3u, 4u, 5u, 6u, 7u);
                    if (active_tile_light_buf) {
                        [ce setBuffer:active_tile_light_buf offset:0 atIndex:8u];
                    }
                    local_u.rt_hardware_active = rtb.hardware_active ? 1u : 0u;
                    local_u.rt_instance_count = rtb.instance_count;
                    if (rtb.voxel_valid) {
                        local_u.voxel_origin[0] = rtb.voxel_origin[0];
                        local_u.voxel_origin[1] = rtb.voxel_origin[1];
                        local_u.voxel_origin[2] = rtb.voxel_origin[2];
                        local_u.voxel_origin[3] = static_cast<int32_t>(rtb.voxel_flags != 0u ? rtb.voxel_flags : 1u);
                    }
                } else if (active_tile_light_buf) {
                    [ce setBuffer:active_tile_light_buf offset:0 atIndex:8u];
                }
                [ce setBytes:&local_u length:sizeof(local_u) atIndex:0];

                NSUInteger tslot = 0;
                for (uint32_t rid : prec.read_tex_indices) {
                    [ce setTexture:resolve_read_tex(rid) atIndex:tslot++];
                }
                for (uint32_t wid : prec.write_tex_indices) {
                    [ce setTexture:resolve_write_tex(wid) atIndex:tslot++];
                }
                [ce dispatchThreads:MTLSizeMake(target_w, target_h, 1)
                      threadsPerThreadgroup:MTLSizeMake(prec.wg_x, prec.wg_y, prec.wg_z)];
                [ce endEncoding];
                flush_profile_cb(prec.name.c_str(), true);
            } else {
                const bool use_hdr_builtin =
                    (primary_write == final_color_target && t_color.pixelFormat == MTLPixelFormatRGBA16Float && prec.render_pso_hdr);
                id<MTLRenderPipelineState> chosen_pso = get_spec_render_pso(prec, use_hdr_builtin);
                if (!chosen_pso) continue;

                const bool is_world_composite =
                    (prec.name == "meteor_dusk_world_composite" ||
                     prec.name == "meteor_rt_world_composite" ||
                     prec.name == "meteor_world_composite");
                id<MTLTexture> t_tr_col = nil;
                id<MTLTexture> t_tr_dep = nil;
                id<MTLRenderPipelineState> tr_pso = nil;
                bool tr_use_tile_cull = false;
                const bool dusk_fast_translucent = pack->uses_builtin_shadow_map && !pack->enable_hw_raytracing;
                const bool tr_hw_rt_active = (!dusk_fast_translucent && f_refl && opt_rt_scene != nullptr && local_u.rt_hardware_active != 0u && local_u.rt_instance_count > 0u);
                if (is_world_composite && pack->translucent_color_handle != 0 && pack->translucent_depth_handle != 0 && !pack->translucent_pso_failed) {
                    t_tr_col = find_ctx_texture(ctx, pack->translucent_color_handle);
                    t_tr_dep = find_ctx_texture(ctx, pack->translucent_depth_handle);
                    if (t_tr_col && t_tr_dep) {
                        const bool use_rgba16 = (primary_write.pixelFormat == MTLPixelFormatRGBA16Float);
                        if (!pack->translucent_lib) {
                            MTLCompileOptions* tropts = [[MTLCompileOptions alloc] init];
                            tropts.languageVersion = MTLLanguageVersion3_1;
                            tropts.mathMode = MTLMathModeFast;
                            NSError* trerr = nil;
                            pack->translucent_lib = [ctx->device newLibraryWithSource:[NSString stringWithUTF8String:kTranslucentCompositeMsl]
                                                                              options:tropts
                                                                                error:&trerr];
                            if (!pack->translucent_lib) {
                                pack->translucent_pso_failed = true;
                                NSLog(@"[Metality] Translucent composite library failed: %@", trerr ? trerr.localizedDescription : @"unknown");
                            }
                        }
                        if (pack->translucent_lib && !pack->translucent_cull_pso) {
                            MTLCompileOptions* copts = [[MTLCompileOptions alloc] init];
                            copts.languageVersion = MTLLanguageVersion3_1;
                            copts.mathMode = MTLMathModeFast;
                            NSError* cerr = nil;
                            id<MTLLibrary> cull_lib = [ctx->device newLibraryWithSource:[NSString stringWithUTF8String:kTranslucentTileCullMsl]
                                                                                options:copts
                                                                                  error:&cerr];
                            if (cull_lib) {
                                id<MTLFunction> cfn = [cull_lib newFunctionWithName:@"cs_metality_translucent_tile_cull"];
                                if (cfn) {
                                    MTLComputePipelineDescriptor* cpd = [[MTLComputePipelineDescriptor alloc] init];
                                    cpd.computeFunction = cfn;
                                    cpd.threadGroupSizeIsMultipleOfThreadExecutionWidth = YES;
                                    if (ctx->binary_archive) {
                                        cpd.binaryArchives = @[ ctx->binary_archive ];
                                    }
                                    pack->translucent_cull_pso = [ctx->device newComputePipelineStateWithDescriptor:cpd
                                                                                                            options:0
                                                                                                         reflection:nil
                                                                                                              error:&cerr];
                                    if (pack->translucent_cull_pso && ctx->binary_archive) {
                                        NSError* arch_err = nil;
                                        if ([ctx->binary_archive addComputePipelineFunctionsWithDescriptor:cpd error:&arch_err]) {
                                            ctx->archive_dirty = true;
                                        }
                                    }
                                }
                            }
                        }
                        if (pack->translucent_lib && pack->translucent_cull_pso) {
                            if (!pack->translucent_indirect_buf) {
                                pack->translucent_indirect_buf = [ctx->device newBufferWithLength:16u
                                                                                           options:MTLResourceStorageModePrivate];
                                pack->translucent_indirect_buf.label = @"MetalityTranslucentIndirectArgs";
                            }
                            const uint32_t tr_tiles_x = (target_w + 31u) / 32u;
                            const uint32_t tr_tiles_y = (target_h + 31u) / 32u;
                            const NSUInteger need_list_bytes = std::max<NSUInteger>(64u, static_cast<NSUInteger>(tr_tiles_x * tr_tiles_y) * sizeof(uint32_t));
                            if (!pack->translucent_tile_list_buf || pack->translucent_tile_list_bytes < need_list_bytes) {
                                pack->translucent_tile_list_buf = [ctx->device newBufferWithLength:need_list_bytes
                                                                                            options:MTLResourceStorageModePrivate];
                                pack->translucent_tile_list_buf.label = @"MetalityTranslucentTileList";
                                pack->translucent_tile_list_bytes = need_list_bytes;
                            }
                            if (pack->translucent_indirect_buf && pack->translucent_tile_list_buf) {
                                const uint32_t tr_csm_bit = (pack->uses_builtin_shadow_map && shadow_res.shadow_atlas_tex) ? 0x80000000u : 0u;
                                const uint32_t tr_dusk_fast_bit = dusk_fast_translucent ? 0x08000000u : 0u;
                                const uint32_t tr_hw_rt_bit = tr_hw_rt_active ? 0x04000000u : 0u;
                                const uint32_t tr_spec_flags = (eff_flags & 0x60700u) | tr_csm_bit | tr_dusk_fast_bit | tr_hw_rt_bit;
                                const uint64_t tr_pso_key =
                                    (static_cast<uint64_t>(tr_spec_flags) << 1) | (use_rgba16 ? 1ULL : 0ULL);
                                auto it_tr = pack->translucent_spec_tile_psos.find(tr_pso_key);
                                if (it_tr != pack->translucent_spec_tile_psos.end()) {
                                    tr_pso = it_tr->second;
                                } else {
                                    id<MTLFunction> vfn = [pack->translucent_lib newFunctionWithName:@"vs_metality_translucent_tile"];
                                    MTLFunctionConstantValues* tr_fcv = [[MTLFunctionConstantValues alloc] init];
                                    uint32_t sc_val = tr_spec_flags;
                                    [tr_fcv setConstantValue:&sc_val type:MTLDataTypeUInt atIndex:0];
                                    NSError* trerr = nil;
                                    id<MTLFunction> ffn = [pack->translucent_lib newFunctionWithName:@"fs_metality_translucent_composite"
                                                                                      constantValues:tr_fcv
                                                                                               error:&trerr];
                                    if (vfn && ffn) {
                                        MTLRenderPipelineDescriptor* trpd = [[MTLRenderPipelineDescriptor alloc] init];
                                        trpd.vertexFunction = vfn;
                                        trpd.fragmentFunction = ffn;
                                        trpd.colorAttachments[0].pixelFormat = use_rgba16 ? MTLPixelFormatRGBA16Float : MTLPixelFormatRG11B10Float;
                                        if (ctx->binary_archive) {
                                            trpd.binaryArchives = @[ ctx->binary_archive ];
                                        }
                                        tr_pso = [ctx->device newRenderPipelineStateWithDescriptor:trpd error:&trerr];
                                        if (tr_pso) {
                                            pack->translucent_spec_tile_psos.emplace(tr_pso_key, tr_pso);
                                            if (ctx->binary_archive) {
                                                NSError* arch_err = nil;
                                                if ([ctx->binary_archive addRenderPipelineFunctionsWithDescriptor:trpd error:&arch_err]) {
                                                    ctx->archive_dirty = true;
                                                }
                                            }
                                        }
                                    }
                                }
                                tr_use_tile_cull = (tr_pso != nil);
                            }
                        }
                        if (!tr_pso && pack->translucent_lib) {
                            tr_pso = use_rgba16 ? pack->translucent_comp_pso_rgba16 : pack->translucent_comp_pso_rg11;
                            if (!tr_pso) {
                                id<MTLFunction> vfn = [pack->translucent_lib newFunctionWithName:@"vs_metality_translucent_fs"];
                                MTLFunctionConstantValues* empty_tr_fcv = [[MTLFunctionConstantValues alloc] init];
                                NSError* tr_fn_err = nil;
                                id<MTLFunction> ffn = [pack->translucent_lib newFunctionWithName:@"fs_metality_translucent_composite"
                                                                                  constantValues:empty_tr_fcv
                                                                                           error:&tr_fn_err];
                                NSError* trerr = nil;
                                if (vfn && ffn) {
                                    MTLRenderPipelineDescriptor* trpd = [[MTLRenderPipelineDescriptor alloc] init];
                                    trpd.vertexFunction = vfn;
                                    trpd.fragmentFunction = ffn;
                                    trpd.colorAttachments[0].pixelFormat = use_rgba16 ? MTLPixelFormatRGBA16Float : MTLPixelFormatRG11B10Float;
                                    if (ctx->binary_archive) {
                                        trpd.binaryArchives = @[ ctx->binary_archive ];
                                    }
                                    tr_pso = [ctx->device newRenderPipelineStateWithDescriptor:trpd error:&trerr];
                                    if (tr_pso) {
                                        if (use_rgba16) pack->translucent_comp_pso_rgba16 = tr_pso;
                                        else pack->translucent_comp_pso_rg11 = tr_pso;
                                    }
                                }
                            }
                        }
                    }
                }
                const bool want_translucent = (t_tr_col != nil && t_tr_dep != nil && tr_pso != nil);
                const bool fuse_translucent = want_translucent && !f_refl;

                if (want_translucent && tr_use_tile_cull) {
                    flush_profile_cb(nullptr, false);
                    id<MTLBlitCommandEncoder> fill_blit = [ctx->active_command_buffer blitCommandEncoder];
                    if (fill_blit) {
                        fill_blit.label = @"MetalityTranslucentIndirectZero";
                        [fill_blit fillBuffer:pack->translucent_indirect_buf range:NSMakeRange(0, 16) value:0];
                        [fill_blit endEncoding];
                    }
                    id<MTLComputeCommandEncoder> tce = [ctx->active_command_buffer computeCommandEncoder];
                    if (tce) {
                        tce.label = @"MetalityTranslucentTileCull";
                        [tce setComputePipelineState:pack->translucent_cull_pso];
                        struct { uint32_t w; uint32_t h; } tr_target_dim{ target_w, target_h };
                        [tce setBuffer:pack->translucent_indirect_buf offset:0 atIndex:0];
                        [tce setBuffer:pack->translucent_tile_list_buf offset:0 atIndex:1];
                        [tce setBytes:&tr_target_dim length:sizeof(tr_target_dim) atIndex:2];
                        [tce setTexture:t_tr_col atIndex:0];
                        [tce setTexture:t_tr_dep atIndex:1];
                        [tce setTexture:(t_depth ? t_depth : t_tr_dep) atIndex:2];
                        const uint32_t tr_tiles_x = (target_w + 31u) / 32u;
                        const uint32_t tr_tiles_y = (target_h + 31u) / 32u;
                        [tce dispatchThreadgroups:MTLSizeMake(tr_tiles_x, tr_tiles_y, 1)
                            threadsPerThreadgroup:MTLSizeMake(16, 16, 1)];
                        [tce endEncoding];
                        flush_profile_cb("TranslucentTileCull", true);
                    }
                }

                flush_profile_cb(nullptr, false);
                MTLRenderPassDescriptor* rpd = [MTLRenderPassDescriptor renderPassDescriptor];
                for (NSUInteger wi = 0; wi < prec.write_tex_indices.size(); ++wi) {
                    id<MTLTexture> wt = resolve_write_tex(prec.write_tex_indices[wi]);
                    if (wt) {
                        rpd.colorAttachments[wi].texture = wt;
                        rpd.colorAttachments[wi].loadAction = MTLLoadActionDontCare;
                        rpd.colorAttachments[wi].storeAction = MTLStoreActionStore;
                    }
                }
                id<MTLRenderCommandEncoder> enc = [ctx->active_command_buffer renderCommandEncoderWithDescriptor:rpd];
                if (!enc) return false;
                enc.label = [NSString stringWithUTF8String:prec.name.c_str()];
                [enc setRenderPipelineState:chosen_pso];
                [enc setViewport:MTLViewport{0.0, 0.0, static_cast<double>(target_w), static_cast<double>(target_h), 0.0, 1.0}];
                [enc setFragmentBytes:&local_u length:sizeof(local_u) atIndex:0];
                // Gate RT/voxel/shadow/tile buffer binding strictly to passes that declare them (-8..12 sections_mutex locks/frame!)
                if (prec.needs_rt_fragment_buffers) {
                    metality::bind_rt_scene_for_custom_fragment(ctx->device, opt_rt_scene, enc, 1u, 2u, 3u, 4u, 6u);
                }
                if (prec.needs_tile_light_buffer && active_tile_light_buf) {
                    [enc setFragmentBuffer:active_tile_light_buf offset:0 atIndex:5u];
                }
                for (NSUInteger ri = 0; ri < prec.read_tex_indices.size(); ++ri) {
                    [enc setFragmentTexture:resolve_read_tex(prec.read_tex_indices[ri]) atIndex:ri];
                }
                [enc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];

                auto encode_translucent_draw = [&](id<MTLRenderCommandEncoder> trenc, id<MTLTexture> t_bg_refl, bool bind_rt_and_tile) {
                    MetalityWorldFrameUniforms tr_u = local_u;
                    if (pack->uses_builtin_shadow_map && shadow_res.shadow_atlas_tex) {
                        tr_u.tonemap_mode |= 0x80000000u;
                    } else {
                        tr_u.tonemap_mode &= ~0x80000000u;
                    }
                    if (dusk_fast_translucent) {
                        tr_u.tonemap_mode |= 0x08000000u;
                    } else {
                        tr_u.tonemap_mode &= ~0x08000000u;
                    }
                    if (tr_hw_rt_active) {
                        tr_u.tonemap_mode |= 0x04000000u;
                    } else {
                        tr_u.tonemap_mode &= ~0x04000000u;
                    }
                    [trenc setRenderPipelineState:tr_pso];
                    [trenc setFragmentBytes:&tr_u length:sizeof(tr_u) atIndex:0];
                    if (bind_rt_and_tile) {
                        metality::bind_rt_scene_for_custom_fragment(ctx->device, opt_rt_scene, trenc, 1u, 2u, 3u, 4u, 6u);
                        if (active_tile_light_buf) {
                            [trenc setFragmentBuffer:active_tile_light_buf offset:0 atIndex:5u];
                        }
                    }
                    metality::bind_rt_scene_bvh_for_fragment(ctx->device, tr_hw_rt_active ? opt_rt_scene : nullptr, trenc, 7u, 8u, 9u);
                    id<MTLTexture> t_view_lut = (pack->sky_view_lut_idx != UINT32_MAX) ? resolve_read_tex(pack->sky_view_lut_idx) : pack->fallback_black_tex;
                    id<MTLTexture> t_refl_lut = (pack->sky_refl_lut_idx != UINT32_MAX) ? resolve_read_tex(pack->sky_refl_lut_idx) : t_view_lut;
                    [trenc setFragmentTexture:t_tr_col atIndex:0];
                    [trenc setFragmentTexture:t_tr_dep atIndex:1];
                    [trenc setFragmentTexture:(t_depth ? t_depth : t_tr_dep) atIndex:2];
                    [trenc setFragmentTexture:(shadow_res.shadow_atlas_tex ? shadow_res.shadow_atlas_tex : (pack->fallback_shadow_tex ? pack->fallback_shadow_tex : t_tr_dep)) atIndex:3];
                    [trenc setFragmentTexture:(t_refl_lut ? t_refl_lut : pack->fallback_black_tex) atIndex:4];
                    [trenc setFragmentTexture:(t_view_lut ? t_view_lut : pack->fallback_black_tex) atIndex:5];
                    [trenc setFragmentTexture:(t_bg_refl ? t_bg_refl : pack->fallback_black_tex) atIndex:6];
                    id<MTLTexture> t_ent_sh = ent_shadow_res.entity_shadow_tex ? ent_shadow_res.entity_shadow_tex : pack->fallback_shadow_tex;
                    [trenc setFragmentTexture:(t_ent_sh ? t_ent_sh : t_tr_dep) atIndex:7];
                    if (tr_use_tile_cull) {
                        struct { uint32_t w; uint32_t h; } tr_target_dim{ target_w, target_h };
                        [trenc setCullMode:MTLCullModeNone];
                        [trenc setVertexBytes:&tr_target_dim length:sizeof(tr_target_dim) atIndex:0];
                        [trenc setVertexBuffer:pack->translucent_tile_list_buf offset:0 atIndex:1];
                        [trenc drawPrimitives:MTLPrimitiveTypeTriangleStrip
                               indirectBuffer:pack->translucent_indirect_buf
                         indirectBufferOffset:0];
                    } else {
                        [trenc drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:3];
                    }
                };

                if (fuse_translucent) {
                    // True TBDR programmable-blend pass fusion: composite translucent directly in tile SRAM with ZERO hdrLit DRAM load/store!
                    encode_translucent_draw(enc, pack->fallback_black_tex, !prec.needs_rt_fragment_buffers || !prec.needs_tile_light_buffer);
                    [enc endEncoding];
                    std::string fused_label = prec.name + "+Translucent";
                    flush_profile_cb(fused_label.c_str(), true);
                } else {
                    [enc endEncoding];
                    flush_profile_cb(prec.name.c_str(), true);

                    if (want_translucent) {
                        id<MTLTexture> t_bg_refl = pack->fallback_black_tex;
                        if (f_refl) {
                            if (!pack->translucent_bg_snapshot ||
                                static_cast<uint32_t>(pack->translucent_bg_snapshot.width) != target_w ||
                                static_cast<uint32_t>(pack->translucent_bg_snapshot.height) != target_h ||
                                pack->translucent_bg_snapshot.pixelFormat != primary_write.pixelFormat) {
                                MTLTextureDescriptor* bgd = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:primary_write.pixelFormat
                                                                                                               width:target_w
                                                                                                              height:target_h
                                                                                                           mipmapped:NO];
                                bgd.usage = MTLTextureUsageShaderRead;
                                bgd.storageMode = MTLStorageModePrivate;
                                pack->translucent_bg_snapshot = [ctx->device newTextureWithDescriptor:bgd];
                                pack->translucent_bg_snapshot.label = @"MetalityTranslucentBgSnapshot";
                            }
                            if (pack->translucent_bg_snapshot) {
                                id<MTLBlitCommandEncoder> bg_blit = [ctx->active_command_buffer blitCommandEncoder];
                                if (bg_blit) {
                                    bg_blit.label = @"MetalityTranslucentBgCopy";
                                    [bg_blit copyFromTexture:primary_write
                                                 sourceSlice:0
                                                 sourceLevel:0
                                                sourceOrigin:MTLOriginMake(0, 0, 0)
                                                  sourceSize:MTLSizeMake(target_w, target_h, 1)
                                                   toTexture:pack->translucent_bg_snapshot
                                            destinationSlice:0
                                            destinationLevel:0
                                           destinationOrigin:MTLOriginMake(0, 0, 0)];
                                    [bg_blit endEncoding];
                                    t_bg_refl = pack->translucent_bg_snapshot;
                                }
                            }
                        }
                        MTLRenderPassDescriptor* trpd = [MTLRenderPassDescriptor renderPassDescriptor];
                        trpd.colorAttachments[0].texture = primary_write;
                        trpd.colorAttachments[0].loadAction = MTLLoadActionLoad;
                        trpd.colorAttachments[0].storeAction = MTLStoreActionStore;
                        id<MTLRenderCommandEncoder> trenc = [ctx->active_command_buffer renderCommandEncoderWithDescriptor:trpd];
                        if (trenc) {
                            trenc.label = @"MetalityTranslucentComposite";
                            [trenc setViewport:MTLViewport{0.0, 0.0, static_cast<double>(target_w), static_cast<double>(target_h), 0.0, 1.0}];
                            encode_translucent_draw(trenc, t_bg_refl, true);
                            [trenc endEncoding];
                            flush_profile_cb("TranslucentComposite", true);
                        }
                    }
                }
            }
        }

        // Zero-copy Zenith temporal/G-Buffer ping-pong swap (eliminates rt_history_copy, rt_reflect_history_copy, rt_gbuf_copy!)
        auto swap_pingpong_tex = [&](uint32_t a, uint32_t b) {
            if (a < pack->exec_textures.size() && b < pack->exec_textures.size()) {
                std::swap(pack->exec_textures[a].runtime_tex, pack->exec_textures[b].runtime_tex);
            }
        };
        if (!pack->has_rt_history_copy && !skip_rt_denoise) {
            swap_pingpong_tex(pack->rt_gi_temporal_idx, pack->rt_gi_history_idx);
            swap_pingpong_tex(pack->rt_sun_temporal_idx, pack->rt_sun_history_idx);
        }
        if (!pack->has_rt_reflect_history_copy && f_refl) {
            swap_pingpong_tex(pack->rt_reflect_temporal_idx, pack->rt_reflect_history_idx);
        }
        if (!pack->has_rt_gbuf_copy) {
            swap_pingpong_tex(pack->rt_gbuf_curr_idx, pack->rt_gbuf_history_idx);
        }

        if (final_color_target != t_color && pack->runtime_spatial_scaler) {
            const MTLTextureUsage req_out = pack->runtime_spatial_scaler.outputTextureUsage;
            id<MTLTexture> scale_dst = t_color;
            if ((t_color.usage & req_out) != req_out) {
                if (!pack->upscale_output_tex ||
                    static_cast<uint32_t>(pack->upscale_output_tex.width) != screen_w ||
                    static_cast<uint32_t>(pack->upscale_output_tex.height) != screen_h ||
                    pack->upscale_output_tex.pixelFormat != t_color.pixelFormat ||
                    (pack->upscale_output_tex.usage & req_out) != req_out) {
                    MTLTextureDescriptor* od = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:t_color.pixelFormat
                                                                                                  width:screen_w
                                                                                                 height:screen_h
                                                                                              mipmapped:NO];
                    od.usage = req_out | MTLTextureUsageShaderRead;
                    od.storageMode = MTLStorageModePrivate;
                    pack->upscale_output_tex = [ctx->device newTextureWithDescriptor:od];
                    pack->upscale_output_tex.label = @"MetalitySpatialUpscaleOutput";
                }
                scale_dst = pack->upscale_output_tex;
            }
            if (scale_dst) {
                pack->runtime_spatial_scaler.colorTexture = final_color_target;
                pack->runtime_spatial_scaler.outputTexture = scale_dst;
                pack->runtime_spatial_scaler.inputContentWidth = color_in_w;
                pack->runtime_spatial_scaler.inputContentHeight = color_in_h;
                [pack->runtime_spatial_scaler encodeToCommandBuffer:ctx->active_command_buffer];
                if (scale_dst != t_color) {
                    id<MTLBlitCommandEncoder> copy_blit = [ctx->active_command_buffer blitCommandEncoder];
                    [copy_blit copyFromTexture:scale_dst
                                   sourceSlice:0
                                   sourceLevel:0
                                  sourceOrigin:MTLOriginMake(0, 0, 0)
                                    sourceSize:MTLSizeMake(screen_w, screen_h, 1)
                                     toTexture:t_color
                              destinationSlice:0
                              destinationLevel:0
                             destinationOrigin:MTLOriginMake(0, 0, 0)];
                    [copy_blit endEncoding];
                }
                flush_profile_cb("SpatialUpscaler", true);
            }
        }
        pack->translucent_color_handle = 0;
        pack->translucent_depth_handle = 0;
        return true;
    }
}

} // extern "C"
