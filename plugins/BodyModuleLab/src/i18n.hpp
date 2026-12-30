#pragma once

#include <filesystem>
#include <span>
#include <string>
#include <string_view>

namespace body_module_lab::i18n {

enum class Lang : int {
    En = 0,
    Zh = 1,
};

Lang current_lang() noexcept;
bool is_zh() noexcept;

void load_zh_catalog(const std::filesystem::path& zh_json_path);
void init_lang_file(std::filesystem::path file, Lang default_lang);
void set_lang(Lang lang);
void toggle_lang();

// Translates a catalog key (e.g. "ui.btn.reset_character") with English fallback.
std::string tr_key(std::string_view key, std::string_view en_fallback);

// Formats a catalog key with {0}..{7} placeholders.
std::string fmt_key(std::string_view key,
                    std::string_view en_fallback,
                    std::span<const std::string_view> args);

// Translates a body/part/slider English term via deterministic "term.<slug>" lookup.
std::string tr_term(std::string_view en_term);

// Translates composite looks summary tokens ("tan + sweat", etc.).
std::string tr_looks_summary(const std::string& en_summary);

// Translates "(Player)" suffix on character display names.
std::string tr_display_name(const std::string& name);

}  // namespace body_module_lab::i18n
