#include "i18n.hpp"

#include "core/json.hpp"

#include <atomic>
#include <cctype>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace body_module_lab::i18n {
namespace {

std::atomic<int> g_lang{static_cast<int>(Lang::Zh)};
std::mutex g_lock;
std::filesystem::path g_lang_file;
std::unordered_map<std::string, std::string> g_zh_messages;

std::string slugify(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 6);
    bool prev_us = false;
    for (unsigned char c : s) {
        if (std::isalnum(c)) {
            out.push_back(static_cast<char>(std::tolower(c)));
            prev_us = false;
        } else if (!prev_us && !out.empty()) {
            out.push_back('_');
            prev_us = true;
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out.empty() ? std::string("empty") : out;
}

std::string format_placeholders(std::string_view pattern, std::span<const std::string_view> args) {
    std::string out;
    out.reserve(pattern.size() + 32);
    for (size_t i = 0; i < pattern.size();) {
        if (pattern[i] == '{') {
            if (i + 1 < pattern.size() && pattern[i + 1] == '{') {
                out.push_back('{');
                i += 2;
                continue;
            }
            if (i + 2 < pattern.size() && pattern[i + 1] >= '0' && pattern[i + 1] <= '7' && pattern[i + 2] == '}') {
                const size_t idx = static_cast<size_t>(pattern[i + 1] - '0');
                if (idx < args.size()) {
                    out.append(args[idx]);
                }
                i += 3;
                continue;
            }
        } else if (pattern[i] == '}' && i + 1 < pattern.size() && pattern[i + 1] == '}') {
            out.push_back('}');
            i += 2;
            continue;
        }
        out.push_back(pattern[i]);
        ++i;
    }
    return out;
}

bool lookup_zh(std::string_view key, std::string& out) {
    std::lock_guard lk(g_lock);
    const auto it = g_zh_messages.find(std::string(key));
    if (it == g_zh_messages.end() || it->second.empty()) return false;
    out = it->second;
    return true;
}

void save_lang_locked(Lang lang) {
    if (g_lang_file.empty()) return;
    std::error_code ec;
    std::filesystem::create_directories(g_lang_file.parent_path(), ec);
    std::ofstream out(g_lang_file, std::ios::binary | std::ios::trunc);
    if (out) {
        out << (lang == Lang::Zh ? "zh-CN\n" : "en-US\n");
    }
}

}  // namespace

Lang current_lang() noexcept {
    return g_lang.load(std::memory_order_acquire) == static_cast<int>(Lang::Zh) ? Lang::Zh : Lang::En;
}

bool is_zh() noexcept {
    return current_lang() == Lang::Zh;
}

void load_zh_catalog(const std::filesystem::path& zh_json_path) {
    std::ifstream in(zh_json_path, std::ios::binary);
    if (!in) return;
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    if (text.empty()) return;

    uuepbs::json::JsonValue root;
    std::string err;
    uuepbs::json::JsonReader reader(text);
    if (!reader.read(root, err)) return;

    const auto* msgs = root.find("messages");
    if (msgs == nullptr || msgs->kind != uuepbs::json::JsonValue::Kind::Object) return;

    std::unordered_map<std::string, std::string> loaded;
    loaded.reserve(msgs->members.size());
    for (const auto& [k, v] : msgs->members) {
        if (v.kind == uuepbs::json::JsonValue::Kind::String && !v.text.empty()) {
            loaded.emplace(k, v.text);
        }
    }
    std::lock_guard lk(g_lock);
    g_zh_messages = std::move(loaded);
}

void init_lang_file(std::filesystem::path file, Lang default_lang) {
    std::lock_guard lk(g_lock);
    g_lang_file = std::move(file);
    Lang chosen = default_lang;
    std::ifstream in(g_lang_file, std::ios::binary);
    if (in) {
        std::string line;
        std::getline(in, line);
        if (line.rfind("en", 0) == 0 || line.rfind("EN", 0) == 0) {
            chosen = Lang::En;
        } else if (line.rfind("zh", 0) == 0 || line.rfind("ZH", 0) == 0) {
            chosen = Lang::Zh;
        }
    }
    g_lang.store(static_cast<int>(chosen), std::memory_order_release);
}

void set_lang(Lang lang) {
    g_lang.store(static_cast<int>(lang), std::memory_order_release);
    std::lock_guard lk(g_lock);
    save_lang_locked(lang);
}

void toggle_lang() {
    set_lang(is_zh() ? Lang::En : Lang::Zh);
}

std::string tr_key(std::string_view key, std::string_view en_fallback) {
    if (!is_zh()) return std::string(en_fallback);
    std::string hit;
    if (lookup_zh(key, hit)) return hit;
    return std::string(en_fallback);
}

std::string fmt_key(std::string_view key,
                    std::string_view en_fallback,
                    std::span<const std::string_view> args) {
    const std::string tpl = tr_key(key, en_fallback);
    return format_placeholders(tpl, args);
}

std::string tr_term(std::string_view en_term) {
    if (en_term.empty() || !is_zh()) return std::string(en_term);
    std::string hit;
    if (lookup_zh("term." + slugify(en_term), hit)) return hit;

    // Fallback for "<GroupTitle> size" composed dynamically
    constexpr std::string_view kSizeSuffix = " size";
    if (en_term.size() > kSizeSuffix.size() &&
        en_term.substr(en_term.size() - kSizeSuffix.size()) == kSizeSuffix) {
        const std::string_view base = en_term.substr(0, en_term.size() - kSizeSuffix.size());
        if (lookup_zh("term." + slugify(base), hit)) {
            const std::array<std::string_view, 1> args{hit};
            return fmt_key("ui.term_suffix.size", "{0} size", args);
        }
    }
    return std::string(en_term);
}

std::string tr_looks_summary(const std::string& en_summary) {
    if (en_summary.empty() || !is_zh()) return en_summary;
    std::string out;
    size_t pos = 0;
    while (pos < en_summary.size()) {
        size_t sep = en_summary.find(" + ", pos);
        const std::string tok = (sep == std::string::npos) ? en_summary.substr(pos) : en_summary.substr(pos, sep - pos);
        if (!out.empty()) out += " + ";
        out += tr_key("ui.looks." + slugify(tok), tok);
        if (sep == std::string::npos) break;
        pos = sep + 3;
    }
    return out;
}

std::string tr_display_name(const std::string& name) {
    if (!is_zh()) return name;
    auto replace_suffix = [&](std::string_view suffix) -> std::string {
        if (name.size() > suffix.size() &&
            name.compare(name.size() - suffix.size(), suffix.size(), suffix) == 0) {
            return name.substr(0, name.size() - suffix.size()) + tr_key("ui.player_suffix", " (Player)");
        }
        return {};
    };
    if (std::string r = replace_suffix(" (Player)"); !r.empty()) return r;
    if (std::string r = replace_suffix(" (player)"); !r.empty()) return r;
    return name;
}

}  // namespace body_module_lab::i18n
