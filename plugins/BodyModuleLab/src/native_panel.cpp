#include "native_panel.hpp"

#include "i18n.hpp"
#include "pose_hook.hpp"
#include "core/character_names.hpp"
#include "core/looks.hpp"
#include "core/morph_sort.hpp"
#include "core/rig_names.hpp"
#include "core/share_code.hpp"
#include "win/pose_hook.hpp"

#include <anomaly/sdk/cpp.hpp>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace body_module_lab {
namespace {

using i18n::fmt_key;
using i18n::is_zh;
using i18n::tr_display_name;
using i18n::tr_key;
using i18n::tr_looks_summary;
using i18n::tr_term;

inline AnomalyStringViewV1 sv(const std::string& s) noexcept {
    return anomaly::sdk::StringView(s);
}

inline AnomalyStringViewV1 sv(const char* s) noexcept {
    return anomaly::sdk::StringView(std::string_view(s ? s : ""));
}

// Always pairs begin_child with end_child even when begin_child returns 0,
// guaranteeing Anomaly UI stack balance.
class ScopedChild {
  public:
    ScopedChild(const AnomalyUiServiceV1* ui, const char* id, float w, float h, uint32_t flags = 0)
        : m_ui(ui) {
        if (m_ui != nullptr && m_ui->begin_child != nullptr) {
            m_visible = m_ui->begin_child(m_ui->user, sv(id), w, h, flags) != 0;
            m_opened = true;
        }
    }
    ~ScopedChild() {
        if (m_opened && m_ui != nullptr && m_ui->end_child != nullptr) {
            m_ui->end_child(m_ui->user);
        }
    }
    explicit operator bool() const noexcept { return m_visible; }

  private:
    const AnomalyUiServiceV1* m_ui{};
    bool m_opened{false};
    bool m_visible{false};
};

inline bool contains_ci(const std::string& haystack, const std::string& needle_folded) {
    if (needle_folded.empty()) return true;
    return uuepbs::fold_case(haystack).find(needle_folded) != std::string::npos;
}

inline std::string fmt_f2(double v) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%.2f", v);
    return buf;
}

inline void copy_to_clipboard(const std::string& utf8) {
    if (utf8.empty()) return;
    const int wlen = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    if (wlen <= 0) return;
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(wlen) * sizeof(wchar_t));
    if (hmem != nullptr) {
        auto* dst = static_cast<wchar_t*>(GlobalLock(hmem));
        if (dst != nullptr) {
            MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, dst, wlen);
            GlobalUnlock(hmem);
            SetClipboardData(CF_UNICODETEXT, hmem);
        } else {
            GlobalFree(hmem);
        }
    }
    CloseClipboard();
}

inline std::string read_clipboard_utf8() {
    std::string out;
    if (!OpenClipboard(nullptr)) return out;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h != nullptr) {
        const auto* w = static_cast<const wchar_t*>(GlobalLock(h));
        if (w != nullptr) {
            const int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
            if (len > 1) {
                out.resize(static_cast<size_t>(len - 1));
                WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), len - 1, nullptr, nullptr);
            }
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

inline void ui_text(const AnomalyUiServiceV1* ui, const std::string& s) {
    if (ui->text != nullptr) ui->text(ui->user, sv(s));
}

inline void ui_text_wrapped(const AnomalyUiServiceV1* ui, const std::string& s) {
    if (ui->text_wrapped != nullptr) {
        ui->text_wrapped(ui->user, sv(s));
    } else if (ui->text != nullptr) {
        ui->text(ui->user, sv(s));
    }
}

inline void ui_sep(const AnomalyUiServiceV1* ui) {
    if (ui->separator != nullptr) ui->separator(ui->user);
}

inline void ui_same_line(const AnomalyUiServiceV1* ui, float offset = 0.0f, float spacing = -1.0f) {
    if (ui->same_line != nullptr) ui->same_line(ui->user, offset, spacing);
}

inline void ui_next_width(const AnomalyUiServiceV1* ui, float w) {
    if (ui->set_next_item_width != nullptr) ui->set_next_item_width(ui->user, w);
}

inline bool ui_button(const AnomalyUiServiceV1* ui, const std::string& lbl, float w = 0.0f, float h = 0.0f) {
    return ui->button != nullptr && ui->button(ui->user, sv(lbl), w, h) != 0;
}

inline bool ui_button_enabled(const AnomalyUiServiceV1* ui, const std::string& lbl, bool enabled, float w = 0.0f, float h = 0.0f) {
    if (ui->button_enabled != nullptr) {
        return ui->button_enabled(ui->user, sv(lbl), w, h, enabled ? 1 : 0) != 0;
    }
    return enabled && ui_button(ui, lbl, w, h);
}

inline bool ui_button_selected(const AnomalyUiServiceV1* ui, const std::string& lbl, bool selected, bool enabled = true, float w = 0.0f, float h = 0.0f) {
    if (ui->button_selected != nullptr) {
        return ui->button_selected(ui->user, sv(lbl), w, h, selected ? 1 : 0, enabled ? 1 : 0) != 0;
    }
    return ui_button_enabled(ui, selected ? ("> " + lbl) : lbl, enabled, w, h);
}

inline bool ui_toggle(const AnomalyUiServiceV1* ui, const std::string& lbl, bool& val) {
    if (ui->checkbox == nullptr) return false;
    int v = val ? 1 : 0;
    if (ui->checkbox(ui->user, sv(lbl), &v) != 0) {
        val = (v != 0);
        return true;
    }
    return false;
}

inline bool ui_check(const AnomalyUiServiceV1* ui, const std::string& lbl, bool& val) {
    int v = val ? 1 : 0;
    if (ui->checkbox_square != nullptr) {
        if (ui->checkbox_square(ui->user, sv(lbl), &v) != 0) {
            val = (v != 0);
            return true;
        }
        return false;
    }
    if (ui->checkbox != nullptr) {
        if (ui->checkbox(ui->user, sv(lbl), &v) != 0) {
            val = (v != 0);
            return true;
        }
    }
    return false;
}

inline bool ui_slider(const AnomalyUiServiceV1* ui, const std::string& id, float& v, float lo, float hi, bool enabled = true) {
    if (ui->slider_float_enabled != nullptr) {
        return ui->slider_float_enabled(ui->user, sv(id), &v, lo, hi, enabled ? 1 : 0) != 0;
    }
    return enabled && ui->slider_float != nullptr && ui->slider_float(ui->user, sv(id), &v, lo, hi) != 0;
}

inline float avail_width(const AnomalyUiServiceV1* ui, float fallback = 500.0f) {
    if (ui->get_layout_metrics != nullptr) {
        AnomalyUiLayoutMetricsV1 m{};
        m.struct_size = sizeof(m);
        if (ui->get_layout_metrics(ui->user, &m) != 0 && m.available_width > 40.0f) {
            return m.available_width;
        }
    }
    return fallback;
}

inline float avail_height(const AnomalyUiServiceV1* ui, float fallback = 380.0f) {
    if (ui->get_layout_metrics != nullptr) {
        AnomalyUiLayoutMetricsV1 m{};
        m.struct_size = sizeof(m);
        if (ui->get_layout_metrics(ui->user, &m) != 0 && m.available_height > 60.0f) {
            return m.available_height;
        }
    }
    return fallback;
}

std::string strip_player_tag(const std::string& label) {
    for (std::string_view tag : {std::string_view(" (Player)"), std::string_view(" (player)")}) {
        if (label.size() > tag.size() && label.compare(label.size() - tag.size(), tag.size(), tag) == 0) {
            return label.substr(0, label.size() - tag.size());
        }
    }
    return label;
}

}  // namespace

void NativePanel::configure(const uuepbs::PresetShelf* shelf,
                            TargetSource* targets,
                            std::string version,
                            std::string author) {
    m_shelf = shelf;
    m_targets = targets;
    m_version = std::move(version);
    m_author = std::move(author);
}

void NativePanel::post_message(const std::string& text) {
    m_message = text;
    m_message_time = Clock::now();
}

void NativePanel::sync() {
    auto& reg = uuepbs::Registry::instance();
    if (reg.skeleton_revision() != m_skeleton_rev) {
        m_skeleton = reg.skeleton(&m_skeleton_rev);
        m_bone_keys.clear();
        for (const auto& n : m_skeleton.names) {
            m_bone_keys.insert(uuepbs::fold_case(n));
        }
        m_body_rev = 0;
    }
    const uint64_t body_rev = uuepbs::BodyMapSource::instance().revision();
    if (body_rev != m_body_rev) {
        uuepbs::BoneDictionary dict;
        std::vector<uuepbs::UserGroup> user;
        uuepbs::BodyMapSource::instance().get(dict, user, m_body_status);
        m_body = uuepbs::resolve_body_groups(m_skeleton.names, m_skeleton.parents, dict, user);
        m_body_rev = body_rev;
        refresh_body_sliders();
    }
    if (reg.edit_revision() != m_book_rev) {
        m_book = reg.edits(&m_book_rev);
    }

    const uint64_t prof_rev = uuepbs::MorphProfileSource::instance().revision();
    if (reg.morph_names_revision() != m_morph_names_rev || prof_rev != m_morph_profile_rev) {
        std::string morph_status;
        uuepbs::MorphProfileSource::instance().get(m_morph_profile, morph_status);
        m_morph_profile_rev = prof_rev;
        const auto all = reg.morph_names(&m_morph_names_rev);
        m_morph_names.clear();
        m_morph_keys.clear();
        for (const auto& m : all) {
            if (!m_morph_profile.excluded(m)) {
                m_morph_names.push_back(m);
                m_morph_keys.insert(uuepbs::fold_case(m));
            }
        }
        m_morph_groups = uuepbs::body_morph_groups(m_morph_names, m_morph_profile);
        refresh_body_sliders();
    }
    if (reg.morph_revision() != m_morph_rev) {
        m_morphs = reg.morphs(&m_morph_rev);
    }

    const auto now = Clock::now();
    if (now - m_rigs_time > std::chrono::milliseconds(400)) {
        m_rigs = reg.rigs();
        m_edited = reg.edited_actors();
        m_rigs_time = now;
        std::set<std::string> keep{uuepbs::kPlayerActor, reg.active_actor()};
        for (const auto& a : m_edited) keep.insert(a.key);
        m_history.retain(keep);
    }
    if (m_targets != nullptr && now - m_target_time > std::chrono::milliseconds(400)) {
        m_target = m_targets->current_target();
        m_target_list = m_targets->targets();
        m_target_time = now;
    }
}

void NativePanel::refresh_body_sliders() {
    m_body_sliders.clear();
    const auto& all = uuepbs::scale_sliders();
    for (size_t i = 0; i < all.size(); ++i) {
        if (all[i].body && scale_available(all[i])) {
            m_body_sliders.push_back(i);
        }
    }
}

bool NativePanel::has_bone(const std::string& bone) const {
    return m_bone_keys.count(uuepbs::fold_case(bone)) > 0;
}

uuepbs::Spread NativePanel::spread_of(const std::string& bone, uuepbs::Spread fallback) const {
    const std::string key = uuepbs::fold_case(bone);
    if (const auto it = m_book.find(key); it != m_book.end()) return it->second.edit.spread;
    if (const auto h = m_spread_hint.find(key); h != m_spread_hint.end()) return h->second;
    return fallback;
}

uuepbs::BoneEdit NativePanel::scale_of(const std::string& bone, uuepbs::Spread fallback) const {
    if (const auto it = m_book.find(uuepbs::fold_case(bone)); it != m_book.end()) {
        return it->second.edit;
    }
    uuepbs::BoneEdit e;
    e.spread = spread_of(bone, fallback);
    return e;
}

void NativePanel::write_bone(const std::string& bone, uuepbs::BoneEdit edit) {
    auto& reg = uuepbs::Registry::instance();
    edit.clamp();
    const std::string key = uuepbs::fold_case(bone);
    m_spread_hint[key] = edit.spread;
    if (edit.is_neutral()) {
        reg.clear_bone(bone);
        m_book.erase(key);
    } else {
        reg.set_bone(bone, edit);
        m_book[key] = uuepbs::EditEntry{bone, edit};
    }
    m_book_rev = reg.edit_revision();
    if (m_targets != nullptr) m_targets->notify_dirty();
}

void NativePanel::write_group(const uuepbs::GroupBones& group, const double axis[3]) {
    for (const std::string& bone : group.bones) {
        uuepbs::BoneEdit e = scale_of(bone, group.group.spread);
        for (int a = 0; a < 3; ++a) e.axis[a] = axis[a];
        write_bone(bone, e);
    }
}

std::optional<double> NativePanel::morph_of(const std::string& morph) const {
    const auto it = m_morphs.find(uuepbs::fold_case(morph));
    return it == m_morphs.end() ? std::nullopt : std::optional<double>(it->second.weight);
}

void NativePanel::write_morph(const std::string& morph, std::optional<double> weight) {
    auto& reg = uuepbs::Registry::instance();
    const std::string key = uuepbs::fold_case(morph);
    if (!weight.has_value()) {
        reg.clear_morph(morph);
        m_morphs.erase(key);
    } else {
        reg.set_morph(morph, *weight);
        m_morphs[key] = uuepbs::MorphEntry{morph, *weight};
    }
    m_morph_rev = reg.morph_revision();
    if (m_targets != nullptr) m_targets->notify_dirty();
}

bool NativePanel::scale_available(const uuepbs::ScaleSlider& sl) const {
    if (uuepbs::is_camera_axes(sl.axes)) return false;
    if (sl.groups.empty() && sl.parts.empty()) return !m_skeleton.names.empty();
    for (const char* title : sl.groups) {
        const std::string want = uuepbs::fold_case(title);
        for (const auto& gb : m_body.groups) {
            if (uuepbs::fold_case(gb.group.title) == want && !gb.bones.empty()) return true;
        }
    }
    for (const char* pid : sl.parts) {
        const std::string want = uuepbs::fold_case(pid);
        for (const auto& pb : m_body.parts) {
            if (uuepbs::fold_case(pb.id) == want && !pb.bones.empty()) return true;
        }
    }
    return false;
}

void NativePanel::write_scale(const uuepbs::ScaleSlider& sl, double value) {
    const double clamped = std::clamp(value, sl.lo, sl.hi);
    const std::string key = uuepbs::scale_key(sl.id);
    if (std::fabs(clamped - sl.neutral()) <= uuepbs::kScaleNeutralEps) {
        auto& reg = uuepbs::Registry::instance();
        reg.clear_bone(key);
        m_book.erase(key);
        m_book_rev = reg.edit_revision();
    } else {
        const uuepbs::EditEntry entry = uuepbs::scale_entry(sl.id, clamped);
        write_bone(entry.bone, entry.edit);
    }
    if (m_targets != nullptr) m_targets->notify_dirty();
}

std::vector<NativePanel::Category> NativePanel::body_categories() const {
    static const std::array<const char*, 8> kOrder = {
        "Head & Neck", "Face", "Torso", "Chest", "Hips & Legs", "Arms", "Outfit", "Other"
    };
    std::vector<Category> cats;
    auto find_or_add = [&](const std::string& sec) -> Category& {
        for (auto& c : cats) {
            if (uuepbs::fold_case(c.name) == uuepbs::fold_case(sec)) return c;
        }
        cats.push_back(Category{sec});
        return cats.back();
    };
    for (const char* s : kOrder) find_or_add(s);

    for (size_t i = 0; i < m_body.groups.size(); ++i) {
        const auto& gb = m_body.groups[i];
        if (gb.bones.empty() || uuepbs::fold_case(gb.group.section) == "muscles") continue;
        Category& cat = find_or_add(gb.group.section.empty() ? "Other" : gb.group.section);
        cat.groups.push_back(i);
        ++cat.total;
        for (const auto& b : gb.bones) {
            if (scale_of(b, gb.group.spread).has_scale()) {
                ++cat.changed;
                break;
            }
        }
    }

    const auto& all_sl = uuepbs::scale_sliders();
    for (size_t idx : m_body_sliders) {
        const auto& sl = all_sl[idx];
        Category& cat = find_or_add(sl.section && *sl.section ? sl.section : "Other");
        cat.sliders.push_back(idx);
        ++cat.total;
        if (std::fabs(uuepbs::scale_value(m_book, sl.id) - sl.neutral()) > uuepbs::kScaleNeutralEps) {
            ++cat.changed;
        }
    }

    for (size_t i = 0; i < m_morph_groups.size(); ++i) {
        const auto& mg = m_morph_groups[i];
        if (mg.morphs.empty()) continue;
        Category& cat = find_or_add(mg.group.section.empty() ? "Face" : mg.group.section);
        cat.morphs.push_back(i);
        ++cat.total;
        for (const auto& m : mg.morphs) {
            if (morph_of(m).has_value()) {
                ++cat.changed;
                break;
            }
        }
    }

    cats.erase(std::remove_if(cats.begin(), cats.end(), [](const Category& c) { return c.total == 0; }),
               cats.end());
    return cats;
}

std::vector<NativePanel::Category> NativePanel::scale_categories() const {
    static const std::array<const char*, 3> kSections = {"Overall", "Proportions", "Muscle"};
    std::vector<Category> cats;
    const auto& all = uuepbs::scale_sliders();
    for (const char* sec : kSections) {
        Category c;
        c.name = sec;
        for (size_t i = 0; i < all.size(); ++i) {
            if (all[i].body || !all[i].section || uuepbs::fold_case(all[i].section) != uuepbs::fold_case(sec)) continue;
            if (!scale_available(all[i])) continue;
            c.sliders.push_back(i);
            ++c.total;
            if (std::fabs(uuepbs::scale_value(m_book, all[i].id) - all[i].neutral()) > uuepbs::kScaleNeutralEps) {
                ++c.changed;
            }
        }
        if (c.total > 0) cats.push_back(std::move(c));
    }
    Category anim;
    anim.name = "Animation";
    anim.total = 2;
    cats.push_back(std::move(anim));
    return cats;
}

uuepbs::EditSnapshot NativePanel::snapshot() const {
    return uuepbs::EditSnapshot{m_book, m_morphs};
}

void NativePanel::apply_snapshot(const uuepbs::EditSnapshot& s) {
    auto& reg = uuepbs::Registry::instance();
    reg.replace_edits(s.bones);
    reg.replace_morphs(s.morphs);
    m_book = reg.edits(&m_book_rev);
    m_morphs = reg.morphs(&m_morph_rev);
    if (m_targets != nullptr) m_targets->notify_dirty();
}

void NativePanel::apply_action(const uuepbs::EditSnapshot& next, const std::string& msg) {
    const std::string actor = uuepbs::Registry::instance().active_actor();
    m_history.checkpoint(actor, snapshot());
    apply_snapshot(next);
    m_history.checkpoint(actor, snapshot());
    post_message(msg);
}

void NativePanel::track_history(bool any_active) {
    const std::string actor = uuepbs::Registry::instance().active_actor();
    m_history.observe(actor, snapshot(), any_active);
}

void NativePanel::undo_edit() {
    const std::string actor = uuepbs::Registry::instance().active_actor();
    if (const auto s = m_history.undo(actor, snapshot())) {
        apply_snapshot(*s);
        post_message(tr_key("ui.msg.undid", "Undid last change"));
    }
}

void NativePanel::redo_edit() {
    const std::string actor = uuepbs::Registry::instance().active_actor();
    if (const auto s = m_history.redo(actor, snapshot())) {
        apply_snapshot(*s);
        post_message(tr_key("ui.msg.redid", "Redid change"));
    }
}

void NativePanel::mirror_all(uuepbs::Side from) {
    auto& reg = uuepbs::Registry::instance();
    uuepbs::MirrorCount cnt{};
    const uuepbs::EditSnapshot next =
        uuepbs::mirror_sides(snapshot(), m_skeleton.names, m_morph_names, from, reg.mirror_table(), &cnt);
    const std::string b_s = std::to_string(cnt.bones);
    const std::string m_s = std::to_string(cnt.morphs);
    const std::array<std::string_view, 2> args{b_s, m_s};
    const std::string msg =
        from == uuepbs::Side::Left
            ? fmt_key("ui.msg.mirrored_lr", "Mirrored L -> R: {0} bone(s), {1} morph(s)", args)
            : fmt_key("ui.msg.mirrored_rl", "Mirrored R -> L: {0} bone(s), {1} morph(s)", args);
    apply_action(next, msg);
}

void NativePanel::randomize_body() {
    m_random_limits.clamp();
    std::vector<uuepbs::RandomPart> parts;
    for (const auto& gb : m_body.groups) {
        if (gb.bones.empty()) continue;
        const std::string sec = uuepbs::fold_case(gb.group.section);
        if (sec == "outfit" || sec == "muscles") continue;
        parts.push_back(uuepbs::RandomPart{gb.bones, gb.group.spread});
    }
    std::vector<std::vector<std::string>> mg_lists;
    for (const auto& mg : m_morph_groups) {
        if (!mg.morphs.empty()) mg_lists.push_back(mg.morphs);
    }
    ++m_random_seed;
    const uint64_t seed =
        static_cast<uint64_t>(Clock::now().time_since_epoch().count()) ^ (m_random_seed * 0x9E3779B97F4A7C15ull);
    const uuepbs::EditSnapshot next = uuepbs::randomize_parts(snapshot(), parts, mg_lists, m_random_limits, seed);
    apply_action(next, tr_key("ui.msg.randomized", "Randomized body shape"));
}

void NativePanel::draw(const AnomalyUiServiceV1* ui,
                       const anomaly::sdk::Localizer& loc,
                       int* open_flag) {
    if (ui == nullptr || open_flag == nullptr || *open_flag == 0) return;

    sync();

    if (ui->set_next_window_size != nullptr) {
        ui->set_next_window_size(ui->user, 760.0f, 640.0f, 2 /* FirstUseEver */);
    }
    if (ui->set_next_window_size_constraints != nullptr) {
        ui->set_next_window_size_constraints(ui->user, 520.0f, 420.0f, 1500.0f, 1100.0f);
    }

    const std::string title = tr_key("window.title", "Body Module Lab") + "###nekoniko.body-module-lab";
    anomaly::sdk::UiWindow win(ui, title, open_flag, 0);
    if (!win) return;

    draw_character_header(ui);
    ui_sep(ui);

    if (ui->begin_tab_bar != nullptr &&
        ui->begin_tab_bar(ui->user, sv("##bml_main_tabs"), ANOMALY_UI_TAB_BAR_V1_NONE) != 0) {
        if (ui->begin_tab_item(ui->user, sv(tr_term("Body") + "###tab_body"), nullptr, 0, 1) != 0) {
            draw_body_tab(ui);
            ui->end_tab_item(ui->user);
        }
        if (ui->begin_tab_item(ui->user, sv(tr_term("Character Scale") + "###tab_scale"), nullptr, 0, 1) != 0) {
            draw_scale_tab(ui);
            ui->end_tab_item(ui->user);
        }
        if (ui->begin_tab_item(ui->user, sv(tr_term("Looks") + "###tab_looks"), nullptr, 0, 1) != 0) {
            draw_looks_tab(ui);
            ui->end_tab_item(ui->user);
        }
        if (ui->begin_tab_item(ui->user, sv(tr_term("Presets") + "###tab_presets"), nullptr, 0, 1) != 0) {
            draw_presets_tab(ui);
            ui->end_tab_item(ui->user);
        }
        if (ui->begin_tab_item(ui->user, sv(tr_term("Advanced") + "###tab_adv"), nullptr, 0, 1) != 0) {
            draw_advanced_tab(ui);
            ui->end_tab_item(ui->user);
        }
        if (ui->begin_tab_item(ui->user, sv(tr_term("Status") + "###tab_status"), nullptr, 0, 1) != 0) {
            draw_status_tab(ui, loc);
            ui->end_tab_item(ui->user);
        }
        ui->end_tab_bar(ui->user);
    }

    draw_popups(ui);

    const uint32_t fs = ui->frame_state != nullptr ? ui->frame_state(ui->user) : 0;
    track_history((fs & ANOMALY_UI_FRAME_V1_ITEM_ACTIVE) != 0);

    if (!m_message.empty() && Clock::now() - m_message_time < std::chrono::seconds(6)) {
        ui_sep(ui);
        ui_text_wrapped(ui, m_message);
    }
}

void NativePanel::draw_character_header(const AnomalyUiServiceV1* ui) {
    auto& reg = uuepbs::Registry::instance();
    const std::string actor_key = reg.active_actor();
    const std::string identity =
        m_target.identity.empty() && m_targets ? m_targets->identity_of(actor_key) : m_target.identity;
    const std::string shown =
        tr_display_name(uuepbs::CharacterNames::instance().shown(m_target.label, actor_key, identity));

    int live_meshes = 0;
    for (const auto& r : m_rigs) {
        if (r.active && !r.stale && r.frames > 0) ++live_meshes;
    }

    std::string state_tag;
    if (!reg.enabled()) {
        state_tag = tr_key("ui.status.edits_off", "Edits off");
    } else if (reg.comparing()) {
        state_tag = tr_key("ui.status.comparing", "Showing original");
    } else {
        state_tag = tr_key("ui.status.edits_on", "Edits on");
    }
    ui_text(ui, shown + "   [" + state_tag + "]");

    const std::string m_s = std::to_string(live_meshes);
    const std::string b_s = std::to_string(m_skeleton.names.size());
    const std::string mp_s = std::to_string(m_morph_names.size());
    const std::array<std::string_view, 3> stat_args{m_s, b_s, mp_s};
    std::string sub = fmt_key("ui.header.stats", "Live {0} mesh(es) · {1} bones · {2} morphs", stat_args);
    if (!m_target.engine.empty()) sub += " · " + m_target.engine;
    ui_text(ui, sub);

    if (ui_button(ui, tr_term("Change character") + "##hdr_pick")) {
        if (m_targets != nullptr) m_targets->refresh_targets();
        m_open_chooser = true;
    }
    ui_same_line(ui);
    if (ui_button_enabled(ui, tr_term("Undo") + "##hdr_undo", m_history.can_undo(actor_key))) {
        undo_edit();
    }
    ui_same_line(ui);
    if (ui_button_enabled(ui, tr_term("Redo") + "##hdr_redo", m_history.can_redo(actor_key))) {
        redo_edit();
    }
    ui_same_line(ui);
    if (ui_button(ui, tr_term("Rename") + "##hdr_rename")) {
        const std::string name_key = uuepbs::CharacterNames::key_for(actor_key, identity);
        const std::string cur = uuepbs::CharacterNames::instance().get(name_key);
        const std::string init = cur.empty() ? strip_player_tag(m_target.label) : cur;
        std::snprintf(m_rename_buf, sizeof(m_rename_buf), "%s", init.c_str());
        m_open_rename = true;
    }
    ui_same_line(ui);
    const bool has_any_edit = !m_book.empty() || !m_morphs.empty();
    if (ui_button_enabled(ui, tr_key("ui.btn.reset_character", "Reset character") + "##hdr_rst", has_any_edit)) {
        apply_action(uuepbs::EditSnapshot{}, tr_key("ui.msg.reset_char", "Reset all edits on this character"));
    }
}

void NativePanel::draw_body_tab(const AnomalyUiServiceV1* ui) {
    ui_check(ui, tr_term("Symmetry lock") + "##body_sym", m_symmetry);
    ui_same_line(ui);
    if (ui_button(ui, tr_term("Mirror L to R") + "##body_mlr")) mirror_all(uuepbs::Side::Left);
    ui_same_line(ui);
    if (ui_button(ui, tr_term("Mirror R to L") + "##body_mrl")) mirror_all(uuepbs::Side::Right);
    ui_same_line(ui);
    if (ui_button(ui, tr_term("Randomize") + "##body_rnd")) randomize_body();
    ui_same_line(ui);
    if (ui_button(ui, tr_term("Limits") + "##body_lim")) m_open_random_limits = true;

    ui_check(ui, tr_term("Changed only") + "##body_chg", m_changed_only);
    ui_same_line(ui);
    if (ui->input_text != nullptr) {
        ui_next_width(ui, std::max(180.0f, avail_width(ui) - 180.0f));
        const std::string q_lbl = tr_key("ui.search.sliders", "Search sliders") + "##body_q";
        ui->input_text(ui->user, sv(q_lbl), m_body_search, sizeof(m_body_search), ANOMALY_UI_TEXT_INPUT_V1_NONE);
    }

    const auto cats = body_categories();
    if (cats.empty()) {
        ui_sep(ui);
        ui_text_wrapped(ui, tr_key("ui.body.empty",
                                   "No character skeleton tracked yet. Enter the world or click Rescan (F7) in Status."));
        return;
    }

    if (std::none_of(cats.begin(), cats.end(), [&](const Category& c) { return c.name == m_body_category; })) {
        m_body_category = cats.front().name;
    }

    const float total_w = avail_width(ui, 700.0f);
    const float rail_w = std::clamp(total_w * 0.25f, 140.0f, 195.0f);
    const float content_h = std::max(260.0f, avail_height(ui, 420.0f) - 12.0f);

    if (ui->begin_table != nullptr &&
        ui->begin_table(ui->user, sv("##body_split"), 2, ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP, 0.0f, content_h) != 0) {
        ui->table_next_row(ui->user);
        if (ui->table_next_column(ui->user) != 0) {
            ScopedChild rail(ui, "##body_rail", rail_w, content_h);
            if (rail) {
                for (const auto& c : cats) {
                    std::string lbl = tr_term(c.name);
                    if (c.changed > 0) lbl += " (" + std::to_string(c.changed) + ")";
                    lbl += "##bcat_" + c.name;
                    if (ui_button_selected(ui, lbl, m_body_category == c.name, true, -1.0f, 0.0f)) {
                        m_body_category = c.name;
                    }
                }
            }
        }
        if (ui->table_next_column(ui->user) != 0) {
            ScopedChild right(ui, "##body_right", 0.0f, content_h);
            if (right) {
                for (const auto& c : cats) {
                    if (c.name == m_body_category) {
                        draw_body_category(ui, c);
                        break;
                    }
                }
            }
        }
        ui->end_table(ui->user);
    }
}

void NativePanel::draw_body_category(const AnomalyUiServiceV1* ui, const Category& cat) {
    const std::string needle = uuepbs::fold_case(m_body_search);
    const std::string cat_disp = tr_term(cat.name);

    ui_text(ui, cat_disp + " (" + std::to_string(cat.changed) + "/" + std::to_string(cat.total) + ")");
    ui_same_line(ui);
    if (ui_button_enabled(ui, tr_term("Reset") + "##cat_rst_" + cat.name, cat.changed > 0)) {
        const auto& all_sl = uuepbs::scale_sliders();
        const double one[3] = {1.0, 1.0, 1.0};
        for (size_t gi : cat.groups) write_group(m_body.groups[gi], one);
        for (size_t si : cat.sliders) write_scale(all_sl[si], all_sl[si].neutral());
        for (size_t mi : cat.morphs) {
            for (const auto& m : m_morph_groups[mi].morphs) write_morph(m, std::nullopt);
        }
        const std::array<std::string_view, 1> args{cat_disp};
        post_message(fmt_key("ui.msg.reset_cat", "Reset category: {0}", args));
    }
    ui_sep(ui);

    const float row_w = avail_width(ui, 460.0f);
    const float slider_w = std::max(140.0f, row_w - 135.0f);

    bool showed_size_hdr = false;
    for (size_t gi : cat.groups) {
        const auto& gb = m_body.groups[gi];
        const std::string title_loc = tr_term(gb.group.title + " size");
        if (!needle.empty() && !contains_ci(gb.group.title, needle) && !contains_ci(title_loc, needle)) {
            bool bone_match = false;
            for (const auto& b : gb.bones) {
                if (contains_ci(b, needle)) {
                    bone_match = true;
                    break;
                }
            }
            if (!bone_match) continue;
        }

        uuepbs::BoneEdit cur = scale_of(gb.bones.front(), gb.group.spread);
        if (!cur.has_scale()) {
            for (size_t bi = 1; bi < gb.bones.size(); ++bi) {
                const auto alt = scale_of(gb.bones[bi], gb.group.spread);
                if (alt.has_scale()) {
                    cur = alt;
                    break;
                }
            }
        }
        const bool edited = cur.has_scale();
        if (m_changed_only && !edited) continue;

        if (!showed_size_hdr) {
            ui_text(ui, tr_term("SIZE"));
            showed_size_hdr = true;
        }

        const std::string gid = gb.group.title;
        const bool xyz_open = m_xyz_open.count(gid) > 0;
        const double avg = (cur.axis[0] + cur.axis[1] + cur.axis[2]) / 3.0;
        float fv = static_cast<float>(avg);

        ui_text(ui, title_loc + (edited ? ("  [" + fmt_f2(avg) + "]") : ""));
        ui_next_width(ui, slider_w);
        if (ui_slider(ui, "##grp_" + gid, fv, 0.10f, 5.00f)) {
            const double ax[3] = {fv, fv, fv};
            write_group(gb, ax);
        }
        ui_same_line(ui);
        if (ui_button_selected(ui, "XYZ##xyz_" + gid, xyz_open)) {
            if (xyz_open) m_xyz_open.erase(gid);
            else m_xyz_open.insert(gid);
        }
        ui_same_line(ui);
        if (ui_button_enabled(ui, tr_term("Reset") + "##grst_" + gid, edited)) {
            const double one[3] = {1.0, 1.0, 1.0};
            write_group(gb, one);
        }

        if (xyz_open) {
            static const char* kAxNames[3] = {"Length", "Width", "Depth"};
            double next_ax[3] = {cur.axis[0], cur.axis[1], cur.axis[2]};
            bool ax_changed = false;
            for (int a = 0; a < 3; ++a) {
                float av = static_cast<float>(next_ax[a]);
                ui_text(ui, "  " + tr_term(kAxNames[a]));
                ui_same_line(ui, 85.0f);
                ui_next_width(ui, std::max(120.0f, slider_w - 85.0f));
                if (ui_slider(ui, "##grp_ax_" + gid + "_" + std::to_string(a), av, 0.10f, 5.00f)) {
                    next_ax[a] = av;
                    ax_changed = true;
                }
            }
            if (ax_changed) write_group(gb, next_ax);
        }
    }

    const auto& all_sl = uuepbs::scale_sliders();
    bool showed_shape_hdr = false;
    for (size_t si : cat.sliders) {
        const auto& sl = all_sl[si];
        const std::string title_loc = tr_term(sl.title);
        if (!needle.empty() && !contains_ci(sl.title, needle) && !contains_ci(title_loc, needle) && !contains_ci(sl.id, needle)) {
            continue;
        }
        const double cur = uuepbs::scale_value(m_book, sl.id);
        const bool edited = std::fabs(cur - sl.neutral()) > uuepbs::kScaleNeutralEps;
        if (m_changed_only && !edited) continue;

        if (!showed_shape_hdr) {
            if (showed_size_hdr) ui_sep(ui);
            ui_text(ui, tr_term("SHAPE"));
            showed_shape_hdr = true;
        }

        float fv = static_cast<float>(cur);
        ui_text(ui, title_loc + (edited ? ("  [" + fmt_f2(cur) + "]") : ""));
        ui_next_width(ui, slider_w + 48.0f);
        if (ui_slider(ui, std::string("##bsl_") + sl.id, fv, static_cast<float>(sl.lo), static_cast<float>(sl.hi))) {
            write_scale(sl, fv);
        }
        ui_same_line(ui);
        if (ui_button_enabled(ui, tr_term("Reset") + "##bslrst_" + sl.id, edited)) {
            write_scale(sl, sl.neutral());
        }
    }

    bool showed_morph_hdr = false;
    for (size_t mi : cat.morphs) {
        const auto& mg = m_morph_groups[mi];
        const std::string title_loc = tr_term(mg.group.title);
        if (!needle.empty() && !contains_ci(mg.group.title, needle) && !contains_ci(title_loc, needle)) {
            bool m_hit = false;
            for (const auto& m : mg.morphs) {
                if (contains_ci(m, needle)) {
                    m_hit = true;
                    break;
                }
            }
            if (!m_hit) continue;
        }
        const auto cur_opt = morph_of(mg.morphs.front());
        const bool edited = cur_opt.has_value();
        if (m_changed_only && !edited) continue;

        if (!showed_morph_hdr) {
            if (showed_size_hdr || showed_shape_hdr) ui_sep(ui);
            ui_text(ui, tr_term("MORPHS"));
            showed_morph_hdr = true;
        }

        float fv = static_cast<float>(cur_opt.value_or(0.0));
        ui_text(ui, title_loc + (edited ? ("  [" + fmt_f2(fv) + "]") : ""));
        ui_next_width(ui, slider_w + 48.0f);
        if (ui_slider(ui, "##bmg_" + mg.group.title, fv,
                      static_cast<float>(uuepbs::kMorphMin), static_cast<float>(uuepbs::kMorphMax))) {
            for (const auto& m : mg.morphs) write_morph(m, fv);
        }
        ui_same_line(ui);
        if (ui_button_enabled(ui, tr_term("Reset") + "##bmgrst_" + mg.group.title, edited)) {
            for (const auto& m : mg.morphs) write_morph(m, std::nullopt);
        }
    }
}

void NativePanel::draw_scale_tab(const AnomalyUiServiceV1* ui) {
    const auto cats = scale_categories();
    if (cats.empty()) return;
    if (std::none_of(cats.begin(), cats.end(), [&](const Category& c) { return c.name == m_scale_category; })) {
        m_scale_category = cats.front().name;
    }

    const float total_w = avail_width(ui, 700.0f);
    const float rail_w = std::clamp(total_w * 0.25f, 140.0f, 195.0f);
    const float content_h = std::max(280.0f, avail_height(ui, 440.0f) - 12.0f);

    if (ui->begin_table != nullptr &&
        ui->begin_table(ui->user, sv("##scale_split"), 2, ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP, 0.0f, content_h) != 0) {
        ui->table_next_row(ui->user);
        if (ui->table_next_column(ui->user) != 0) {
            ScopedChild rail(ui, "##scale_rail", rail_w, content_h);
            if (rail) {
                for (const auto& c : cats) {
                    std::string lbl = tr_term(c.name);
                    if (c.changed > 0) lbl += " (" + std::to_string(c.changed) + ")";
                    lbl += "##scat_" + c.name;
                    if (ui_button_selected(ui, lbl, m_scale_category == c.name, true, -1.0f, 0.0f)) {
                        m_scale_category = c.name;
                    }
                }
            }
        }
        if (ui->table_next_column(ui->user) != 0) {
            ScopedChild right(ui, "##scale_right", 0.0f, content_h);
            if (right) {
                if (m_scale_category == "Animation") {
                    draw_animation_fixes(ui);
                } else {
                    const auto& all_sl = uuepbs::scale_sliders();
                    for (const auto& c : cats) {
                        if (c.name != m_scale_category) continue;
                        ui_text(ui, tr_term(c.name));
                        ui_same_line(ui);
                        if (ui_button_enabled(ui, tr_term("Reset") + "##sc_rst_" + c.name, c.changed > 0)) {
                            for (size_t si : c.sliders) write_scale(all_sl[si], all_sl[si].neutral());
                        }
                        ui_sep(ui);

                        const float sw = std::max(160.0f, avail_width(ui, 450.0f) - 90.0f);
                        for (size_t si : c.sliders) {
                            const auto& sl = all_sl[si];
                            const double cur = uuepbs::scale_value(m_book, sl.id);
                            const bool edited = std::fabs(cur - sl.neutral()) > uuepbs::kScaleNeutralEps;
                            float fv = static_cast<float>(cur);
                            ui_text(ui, tr_term(sl.title) + (edited ? ("  [" + fmt_f2(cur) + "]") : ""));
                            ui_next_width(ui, sw);
                            if (ui_slider(ui, std::string("##scl_") + sl.id, fv, static_cast<float>(sl.lo), static_cast<float>(sl.hi))) {
                                write_scale(sl, fv);
                            }
                            ui_same_line(ui);
                            if (ui_button_enabled(ui, tr_term("Reset") + "##scl_r_" + sl.id, edited)) {
                                write_scale(sl, sl.neutral());
                            }
                        }
                    }
                }
            }
        }
        ui->end_table(ui->user);
    }
}

void NativePanel::draw_animation_fixes(const AnomalyUiServiceV1* ui) {
    if (m_targets == nullptr) return;
    ui_text(ui, tr_term("Animation"));
    ui_sep(ui);

    bool ground = m_targets->auto_ground() != 0;
    if (ui_toggle(ui, tr_key("ui.anim.auto_ground", "Auto Ground (keeps feet on floor after leg edits)") + "##ag_chk", ground)) {
        m_targets->set_auto_ground(ground);
    }

    ui_sep(ui);
    uuepbs::HandOptions o{};
    bool custom = false;
    if (m_targets->hand_contact(o, custom)) {
        bool hc = o.enabled;
        bool changed = false;
        if (ui_toggle(ui, tr_key("ui.anim.hand_contact", "Enable Hand Contact") + "##hc_en", hc)) {
            o.enabled = hc;
            changed = true;
        }
        if (o.enabled) {
            const float sw = std::max(160.0f, avail_width(ui, 440.0f) - 40.0f);
            float str = static_cast<float>(o.strength);
            ui_text(ui, tr_key("ui.anim.strength", "Strength"));
            ui_next_width(ui, sw);
            if (ui_slider(ui, "##hc_str", str, 0.0f, 1.0f)) {
                o.strength = str;
                changed = true;
            }
            float full_w = static_cast<float>(o.full_within);
            ui_text(ui, tr_key("ui.anim.full_within", "Full contact range"));
            ui_next_width(ui, sw);
            if (ui_slider(ui, "##hc_fw", full_w, 0.05f, 0.8f)) {
                o.full_within = full_w;
                changed = true;
            }
            float fade_o = static_cast<float>(o.fade_out);
            ui_text(ui, tr_key("ui.anim.fade_out", "Fade-out range"));
            ui_next_width(ui, sw);
            if (ui_slider(ui, "##hc_fo", fade_o, 0.1f, 1.0f)) {
                o.fade_out = fade_o;
                changed = true;
            }
            float sh_turn = static_cast<float>(o.shoulder_turn);
            ui_text(ui, tr_key("ui.anim.shoulder_turn", "Max shoulder turn (deg)"));
            ui_next_width(ui, sw);
            if (ui_slider(ui, "##hc_sh", sh_turn, 0.0f, 60.0f)) {
                o.shoulder_turn = sh_turn;
                changed = true;
            }
            float stretch = static_cast<float>(o.stretch);
            ui_text(ui, tr_key("ui.anim.stretch", "Max arm stretch"));
            ui_next_width(ui, sw);
            if (ui_slider(ui, "##hc_st", stretch, 1.0f, 1.5f)) {
                o.stretch = stretch;
                changed = true;
            }
            if (ui_check(ui, tr_key("ui.anim.fingers", "Follow with fingers") + "##hc_fing", o.fingers)) {
                changed = true;
            }
            ui_same_line(ui);
            if (ui_check(ui, tr_key("ui.anim.feet", "Follow with feet/knees") + "##hc_feet", o.feet)) {
                changed = true;
            }
        }
        if (changed) m_targets->set_hand_contact(o);
        if (ui_button_enabled(ui, tr_key("ui.anim.reset_defaults", "Reset hand defaults") + "##hc_rst", custom)) {
            m_targets->reset_hand_contact();
        }
    }
}

void NativePanel::draw_looks_tab(const AnomalyUiServiceV1* ui) {
    const auto& cats = uuepbs::looks::categories();
    if (cats.empty()) return;
    if (std::none_of(cats.begin(), cats.end(), [&](const auto& c) { return m_look_category == c.name; })) {
        m_look_category = cats.front().name;
    }

    const float total_w = avail_width(ui, 700.0f);
    const float rail_w = std::clamp(total_w * 0.25f, 140.0f, 195.0f);
    const float content_h = std::max(280.0f, avail_height(ui, 440.0f) - 12.0f);

    if (ui->begin_table != nullptr &&
        ui->begin_table(ui->user, sv("##looks_split"), 2, ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP, 0.0f, content_h) != 0) {
        ui->table_next_row(ui->user);
        if (ui->table_next_column(ui->user) != 0) {
            ScopedChild rail(ui, "##looks_rail", rail_w, content_h);
            if (rail) {
                for (const auto& c : cats) {
                    std::string lbl = tr_term(c.name);
                    const std::string sum = tr_looks_summary(uuepbs::looks::summary(m_morphs, c.name));
                    if (!sum.empty()) lbl += " (" + sum + ")";
                    lbl += std::string("##lcat_") + c.name;
                    if (ui_button_selected(ui, lbl, m_look_category == c.name, true, -1.0f, 0.0f)) {
                        m_look_category = c.name;
                    }
                }
            }
        }
        if (ui->table_next_column(ui->user) != 0) {
            ScopedChild right(ui, "##looks_right", 0.0f, content_h);
            if (right) {
                const size_t chg = uuepbs::looks::changed(m_morphs, m_look_category);
                ui_text(ui, tr_term(m_look_category));
                ui_same_line(ui);
                if (ui_button_enabled(ui, tr_term("Reset") + "##l_rst", chg > 0)) {
                    for (const auto& c : uuepbs::looks::controls()) {
                        if (std::string_view(c.category) == m_look_category && uuepbs::looks::is_set(m_morphs, c)) {
                            write_morph(uuepbs::looks::key_of(c.id), std::nullopt);
                        }
                    }
                }
                ui_sep(ui);

                const float sw = std::max(160.0f, avail_width(ui, 440.0f) - 90.0f);
                for (const auto& c : uuepbs::looks::controls()) {
                    if (std::string_view(c.category) != m_look_category) continue;
                    const bool edited = uuepbs::looks::is_set(m_morphs, c);
                    float v = uuepbs::looks::value_of(m_morphs, c);
                    ui_text(ui, tr_term(c.title) + (edited ? ("  [" + fmt_f2(v) + "]") : ""));
                    ui_next_width(ui, sw);
                    if (ui_slider(ui, std::string("##lk_") + c.id, v, c.lo, c.hi)) {
                        if (std::fabs(v - c.neutral) <= 1e-4f) {
                            write_morph(uuepbs::looks::key_of(c.id), std::nullopt);
                        } else {
                            write_morph(uuepbs::looks::key_of(c.id), static_cast<double>(v));
                        }
                    }
                    ui_same_line(ui);
                    if (ui_button_enabled(ui, tr_term("Reset") + "##lk_r_" + c.id, edited)) {
                        write_morph(uuepbs::looks::key_of(c.id), std::nullopt);
                    }
                }
            }
        }
        ui->end_table(ui->user);
    }
}

void NativePanel::refresh_presets() {
    m_presets_loaded = true;
    if (m_shelf == nullptr || !m_shelf->ready()) {
        m_presets.clear();
        return;
    }
    m_presets = m_shelf->list(false);
    if (!m_selected_preset.empty() &&
        std::find(m_presets.begin(), m_presets.end(), m_selected_preset) == m_presets.end()) {
        m_selected_preset.clear();
        m_preset_preview.clear();
    }
}

void NativePanel::load_preset(const std::string& name) {
    if (m_shelf == nullptr || !m_shelf->ready()) return;
    uuepbs::EditBook bones;
    uuepbs::MorphBook morphs;
    std::string msg;
    if (!m_shelf->load(name, bones, msg, &morphs)) {
        post_message(msg);
        return;
    }
    uuepbs::looks::keep_when_absent(morphs, m_morphs);
    const std::array<std::string_view, 1> args{name};
    apply_action(uuepbs::EditSnapshot{std::move(bones), std::move(morphs)},
                 fmt_key("ui.msg.loaded_preset", "Loaded preset: {0}", args));
}

void NativePanel::save_preset(const std::string& name) {
    if (m_shelf == nullptr || !m_shelf->ready()) return;
    const std::string clean = uuepbs::PresetShelf::clean_name(name);
    if (clean.empty()) {
        post_message(tr_key("ui.msg.invalid_preset_name", "Enter a valid preset name"));
        return;
    }
    std::string msg;
    if (m_shelf->save(clean, m_book, msg, &m_morphs)) {
        refresh_presets();
        m_selected_preset = clean;
        const std::array<std::string_view, 1> args{clean};
        post_message(fmt_key("ui.msg.saved_preset", "Saved preset: {0}", args));
    } else {
        post_message(msg);
    }
}

void NativePanel::draw_presets_tab(const AnomalyUiServiceV1* ui) {
    if (!m_presets_loaded) refresh_presets();

    if (ui->input_text != nullptr) {
        ui_next_width(ui, std::max(180.0f, avail_width(ui) - 210.0f));
        const std::string lbl = tr_key("ui.presets.name", "Preset name") + "##p_new";
        ui->input_text(ui->user, sv(lbl), m_preset_name, sizeof(m_preset_name), ANOMALY_UI_TEXT_INPUT_V1_NONE);
    }
    ui_same_line(ui);
    if (ui_button(ui, tr_term("Save") + "##p_save")) save_preset(m_preset_name);
    ui_same_line(ui);
    if (ui_button(ui, tr_term("Refresh") + "##p_ref")) refresh_presets();

    if (ui->input_text != nullptr) {
        ui_next_width(ui, std::max(180.0f, avail_width(ui) - 120.0f));
        const std::string lbl = tr_key("ui.presets.filter", "Filter presets") + "##p_flt";
        ui->input_text(ui->user, sv(lbl), m_preset_search, sizeof(m_preset_search), ANOMALY_UI_TEXT_INPUT_V1_NONE);
    }

    const std::string needle = uuepbs::fold_case(m_preset_search);
    const float list_h = std::max(150.0f, avail_height(ui, 380.0f) * 0.48f);

    {
        ScopedChild list_box(ui, "##preset_list", 0.0f, list_h);
        if (list_box) {
            if (m_presets.empty()) {
                ui_text_wrapped(ui, tr_key("ui.presets.empty",
                                           "No saved presets yet. Enter a name above and click Save."));
            }
            for (const auto& name : m_presets) {
                if (!contains_ci(name, needle)) continue;
                if (ui_button_selected(ui, name + "##ps_" + name, m_selected_preset == name, true, -1.0f, 0.0f)) {
                    m_selected_preset = name;
                    std::snprintf(m_preset_name, sizeof(m_preset_name), "%s", name.c_str());
                    uuepbs::EditBook pb;
                    uuepbs::MorphBook pm;
                    std::string msg;
                    if (m_shelf && m_shelf->load(name, pb, msg, &pm)) {
                        const std::string bs = std::to_string(uuepbs::bone_entry_count(pb));
                        const std::string ms = std::to_string(pm.size());
                        const std::array<std::string_view, 2> args{bs, ms};
                        m_preset_preview = fmt_key("ui.presets.preview",
                                                   "Contains {0} bone edit(s), {1} morph/look(s)", args);
                    }
                }
            }
        }
    }

    if (!m_selected_preset.empty()) {
        if (!m_preset_preview.empty()) ui_text(ui, m_selected_preset + " - " + m_preset_preview);
        if (ui_button(ui, tr_term("Load") + "##p_load")) load_preset(m_selected_preset);
        ui_same_line(ui);
        if (ui_button(ui, tr_key("ui.presets.overwrite", "Overwrite") + "##p_ovw")) save_preset(m_selected_preset);
        ui_same_line(ui);
        if (ui_button(ui, tr_term("Delete") + "##p_del")) {
            std::string msg;
            if (m_shelf && m_shelf->remove(m_selected_preset, msg)) {
                const std::array<std::string_view, 1> args{m_selected_preset};
                post_message(fmt_key("ui.msg.deleted_preset", "Deleted preset: {0}", args));
                m_selected_preset.clear();
                m_preset_preview.clear();
                refresh_presets();
            } else {
                post_message(msg);
            }
        }
    }

    ui_sep(ui);
    ui_text(ui, tr_key("ui.presets.share_title", "Share Code Import / Export"));
    if (ui_button(ui, tr_key("ui.presets.share_gen", "Generate & Copy Share Code") + "##sc_gen")) {
        const std::string code = uuepbs::share::encode(m_book, &m_morphs, m_preset_name);
        std::snprintf(m_share_buf, sizeof(m_share_buf), "%s", code.c_str());
        copy_to_clipboard(code);
        post_message(tr_key("ui.msg.share_copied", "Share code generated and copied to clipboard"));
    }
    ui_same_line(ui);
    if (ui_button(ui, tr_key("ui.presets.share_paste", "Paste from Clipboard") + "##sc_paste")) {
        const std::string clip = read_clipboard_utf8();
        std::snprintf(m_share_buf, sizeof(m_share_buf), "%s", clip.c_str());
    }
    if (ui->input_text != nullptr) {
        ui_next_width(ui, std::max(200.0f, avail_width(ui) - 130.0f));
        ui->input_text(ui->user, sv("##sc_in"), m_share_buf, sizeof(m_share_buf), ANOMALY_UI_TEXT_INPUT_V1_NONE);
    }
    ui_same_line(ui);
    if (ui_button(ui, tr_key("ui.presets.share_import", "Import & Apply") + "##sc_imp")) {
        uuepbs::share::Decoded dec;
        std::string msg;
        if (uuepbs::share::decode(m_share_buf, dec, msg)) {
            const std::array<std::string_view, 1> args{dec.summary};
            apply_action(uuepbs::EditSnapshot{std::move(dec.bones), std::move(dec.morphs)},
                         fmt_key("ui.msg.share_imported", "Imported share code: {0}", args));
        } else {
            post_message(msg);
        }
    }
}

void NativePanel::draw_advanced_tab(const AnomalyUiServiceV1* ui) {
    const std::string bc = std::to_string(m_skeleton.names.size());
    const std::string mc = std::to_string(m_morph_names.size());
    const std::array<std::string_view, 1> ba{bc};
    const std::array<std::string_view, 1> ma{mc};
    if (ui_button_selected(ui, fmt_key("ui.adv.all_bones", "All Bones ({0})", ba) + "##adv_b", m_adv_mode == 0)) {
        m_adv_mode = 0;
    }
    ui_same_line(ui);
    if (ui_button_selected(ui, fmt_key("ui.adv.all_morphs", "All Morphs ({0})", ma) + "##adv_m", m_adv_mode == 1)) {
        m_adv_mode = 1;
    }
    ui_same_line(ui);
    ui_check(ui, tr_term("Changed only") + "##adv_chg", m_adv_changed_only);
    ui_sep(ui);

    if (m_adv_mode == 0) draw_advanced_bones(ui);
    else draw_advanced_morphs(ui);
}

void NativePanel::draw_advanced_bones(const AnomalyUiServiceV1* ui) {
    if (ui->input_text != nullptr) {
        ui_next_width(ui, std::max(180.0f, avail_width(ui) - 140.0f));
        const std::string lbl = tr_key("ui.adv.search_bone", "Search bone") + "##adv_bq";
        ui->input_text(ui->user, sv(lbl), m_bone_search, sizeof(m_bone_search), ANOMALY_UI_TEXT_INPUT_V1_NONE);
    }
    const std::string needle = uuepbs::fold_case(m_bone_search);
    const float total_w = avail_width(ui, 700.0f);
    const float list_w = std::clamp(total_w * 0.38f, 190.0f, 280.0f);
    const float content_h = std::max(240.0f, avail_height(ui, 400.0f) - 16.0f);

    if (ui->begin_table != nullptr &&
        ui->begin_table(ui->user, sv("##adv_bone_split"), 2, ANOMALY_UI_TABLE_V1_SIZING_STRETCH_PROP, 0.0f, content_h) != 0) {
        ui->table_next_row(ui->user);
        if (ui->table_next_column(ui->user) != 0) {
            ScopedChild blist(ui, "##adv_blist", list_w, content_h);
            if (blist) {
                for (size_t i = 0; i < m_skeleton.names.size(); ++i) {
                    const std::string& bn = m_skeleton.names[i];
                    if (!contains_ci(bn, needle)) continue;
                    const bool edited = m_book.count(uuepbs::fold_case(bn)) > 0;
                    if (m_adv_changed_only && !edited) continue;
                    const std::string lbl = (edited ? "* " : "") + bn + "##bn_" + std::to_string(i);
                    if (ui_button_selected(ui, lbl, m_selected_bone == bn, true, -1.0f, 0.0f)) {
                        m_selected_bone = bn;
                    }
                }
            }
        }
        if (ui->table_next_column(ui->user) != 0) {
            ScopedChild edit_pane(ui, "##adv_bedit", 0.0f, content_h);
            if (edit_pane) {
                if (m_selected_bone.empty() || !has_bone(m_selected_bone)) {
                    ui_text_wrapped(ui, tr_key("ui.adv.select_bone_hint",
                                               "Select a bone on the left to edit scale, rotation and position."));
                } else {
                    uuepbs::BoneEdit e = scale_of(m_selected_bone, uuepbs::Spread::Chain);
                    const bool edited = !e.is_neutral();
                    ui_text(ui, m_selected_bone);
                    ui_same_line(ui);
                    if (ui_button_enabled(ui, tr_term("Reset") + "##ab_rst", edited)) {
                        uuepbs::BoneEdit neutral;
                        neutral.spread = e.spread;
                        write_bone(m_selected_bone, neutral);
                        if (m_symmetry) {
                            const std::string partner = uuepbs::mirror_bone_name(m_selected_bone);
                            if (!partner.empty() && has_bone(partner)) write_bone(partner, neutral);
                        }
                        e = neutral;
                    }
                    ui_sep(ui);

                    bool dirty = false;
                    const float sw = std::max(140.0f, avail_width(ui, 360.0f) - 20.0f);

                    float uni = static_cast<float>((e.axis[0] + e.axis[1] + e.axis[2]) / 3.0);
                    ui_text(ui, tr_key("ui.adv.uniform_scale", "Uniform Scale"));
                    ui_next_width(ui, sw);
                    if (ui_slider(ui, "##ab_uni", uni, 0.10f, 10.0f)) {
                        e.axis[0] = e.axis[1] = e.axis[2] = uni;
                        dirty = true;
                    }

                    static const char* kScLbls[3] = {"Length", "Width", "Depth"};
                    for (int a = 0; a < 3; ++a) {
                        float v = static_cast<float>(e.axis[a]);
                        ui_text(ui, tr_term(kScLbls[a]) + " (" + fmt_f2(v) + ")");
                        ui_next_width(ui, sw);
                        if (ui_slider(ui, "##ab_s" + std::to_string(a), v, 0.10f, 10.0f)) {
                            e.axis[a] = v;
                            dirty = true;
                        }
                    }

                    ui_sep(ui);
                    ui_text(ui, tr_key("ui.adv.rotate_deg", "Rotate (deg)"));
                    static const char* kXyz[3] = {"X", "Y", "Z"};
                    for (int a = 0; a < 3; ++a) {
                        float v = static_cast<float>(e.turn[a]);
                        ui_text(ui, std::string("  ") + kXyz[a]);
                        ui_same_line(ui, 36.0f);
                        ui_next_width(ui, std::max(110.0f, sw - 36.0f));
                        if (ui_slider(ui, "##ab_r" + std::to_string(a), v, -180.0f, 180.0f)) {
                            e.turn[a] = v;
                            dirty = true;
                        }
                    }

                    ui_sep(ui);
                    ui_text(ui, tr_key("ui.adv.move_cm", "Move (cm)"));
                    for (int a = 0; a < 3; ++a) {
                        float v = static_cast<float>(e.shift[a]);
                        ui_text(ui, std::string("  ") + kXyz[a]);
                        ui_same_line(ui, 36.0f);
                        ui_next_width(ui, std::max(110.0f, sw - 36.0f));
                        if (ui_slider(ui, "##ab_m" + std::to_string(a), v, -100.0f, 100.0f)) {
                            e.shift[a] = v;
                            dirty = true;
                        }
                    }

                    ui_sep(ui);
                    ui_text(ui, tr_key("ui.adv.children_mode", "Children Mode"));
                    if (ui_button_selected(ui, tr_term("Scale children too") + "##sp0", e.spread == uuepbs::Spread::Chain)) {
                        e.spread = uuepbs::Spread::Chain;
                        dirty = true;
                    }
                    ui_same_line(ui);
                    if (ui_button_selected(ui, tr_term("Keep children size") + "##sp1", e.spread == uuepbs::Spread::Keep)) {
                        e.spread = uuepbs::Spread::Keep;
                        dirty = true;
                    }
                    ui_same_line(ui);
                    if (ui_button_selected(ui, tr_term("This bone only") + "##sp2", e.spread == uuepbs::Spread::Solo)) {
                        e.spread = uuepbs::Spread::Solo;
                        dirty = true;
                    }

                    if (dirty) {
                        write_bone(m_selected_bone, e);
                        if (m_symmetry) {
                            const std::string partner = uuepbs::mirror_bone_name(m_selected_bone);
                            if (!partner.empty() && has_bone(partner)) {
                                const uuepbs::BoneEdit pe = uuepbs::Registry::instance().mirror_edit(m_selected_bone, e);
                                write_bone(partner, pe);
                            }
                        }
                    }
                }
            }
        }
        ui->end_table(ui->user);
    }
}

void NativePanel::draw_advanced_morphs(const AnomalyUiServiceV1* ui) {
    if (ui->input_text != nullptr) {
        ui_next_width(ui, std::max(180.0f, avail_width(ui) - 180.0f));
        const std::string lbl = tr_key("ui.adv.search_morph", "Search morph") + "##adv_mq";
        ui->input_text(ui->user, sv(lbl), m_morph_search, sizeof(m_morph_search), ANOMALY_UI_TEXT_INPUT_V1_NONE);
    }
    ui_same_line(ui);
    if (ui_button_enabled(ui, tr_key("ui.adv.reset_all_morphs", "Reset all morphs") + "##adv_mrst", !m_morphs.empty())) {
        for (const auto& m : m_morph_names) write_morph(m, std::nullopt);
    }

    const std::string needle = uuepbs::fold_case(m_morph_search);
    const float content_h = std::max(240.0f, avail_height(ui, 400.0f) - 16.0f);
    ScopedChild mlist(ui, "##adv_mlist", 0.0f, content_h);
    if (!mlist) return;

    const float sw = std::max(160.0f, avail_width(ui, 560.0f) - 100.0f);
    for (size_t i = 0; i < m_morph_names.size(); ++i) {
        const std::string& mn = m_morph_names[i];
        if (!contains_ci(mn, needle)) continue;
        const auto cur_opt = morph_of(mn);
        const bool edited = cur_opt.has_value();
        if (m_adv_changed_only && !edited) continue;

        float v = static_cast<float>(cur_opt.value_or(0.0));
        ui_text(ui, mn + (edited ? ("  [" + fmt_f2(v) + "]") : ""));
        ui_next_width(ui, sw);
        if (ui_slider(ui, "##am_" + std::to_string(i), v,
                      static_cast<float>(uuepbs::kMorphMin), static_cast<float>(uuepbs::kMorphMax))) {
            write_morph(mn, v);
        }
        ui_same_line(ui);
        if (ui_button_enabled(ui, tr_term("Reset") + "##amr_" + std::to_string(i), edited)) {
            write_morph(mn, std::nullopt);
        }
    }
}

void NativePanel::draw_status_tab(const AnomalyUiServiceV1* ui, const anomaly::sdk::Localizer& /*loc*/) {
    auto& reg = uuepbs::Registry::instance();
    const float content_h = std::max(280.0f, avail_height(ui, 440.0f) - 12.0f);
    ScopedChild pane(ui, "##status_pane", 0.0f, content_h);
    if (!pane) return;

    ui_text(ui, tr_key("ui.status.controls_header", "Controls & Quick Actions"));
    ui_sep(ui);

    bool enabled = reg.enabled();
    if (ui_toggle(ui, tr_key("ui.status.chk_enabled", "Enable Body Sliders") + "##st_en", enabled)) {
        reg.set_enabled(enabled);
    }

    bool compare = reg.comparing();
    if (ui_toggle(ui, tr_key("ui.status.chk_compare", "Show Original Body (Before/After, Hold F8)") + "##st_cmp", compare)) {
        reg.set_compare(compare);
    }

    if (ui_button(ui, tr_key("ui.status.btn_rescan", "Rescan Character & Meshes (F7)") + "##st_rescan", -1.0f, 0.0f)) {
        if (m_targets != nullptr) m_targets->request_rescan();
        post_message(tr_key("ui.msg.rescanning", "Rescanning character & meshes..."));
    }

    if (ui_button(ui, tr_key("ui.status.btn_diag", "Write Diagnostics to State Folder") + "##st_diag", -1.0f, 0.0f)) {
        if (m_targets != nullptr) {
            const std::string p = m_targets->write_diagnostics();
            const std::array<std::string_view, 1> args{p};
            post_message(fmt_key("ui.msg.diag_written", "Diagnostics written: {0}", args));
        }
    }

    const std::string lang_lbl =
        is_zh() ? tr_key("ui.status.btn_lang_to_en", "UI Language: Chinese -> Switch to English")
                : tr_key("ui.status.btn_lang_to_zh", "UI Language: English (Click to switch to Chinese)");
    if (ui_button(ui, lang_lbl + "##st_lang", -1.0f, 0.0f)) {
        i18n::toggle_lang();
    }

    ui_sep(ui);
    ui_text(ui, tr_key("ui.status.info_header", "Plugin & Runtime Info"));

    {
        const std::array<std::string_view, 2> args{m_version, m_author};
        ui_text(ui, fmt_key("ui.status.version_author", "Version: {0} · Author: {1}", args));
    }
    {
        const std::string act = reg.active_actor();
        const std::array<std::string_view, 2> args{m_target.label, act};
        ui_text(ui, fmt_key("ui.status.current_target", "Current Target: {0} ({1})", args));
    }
    {
        const std::string rc = std::to_string(m_rigs.size());
        const std::string bc = std::to_string(m_skeleton.names.size());
        const std::string cc = std::to_string(anomaly_uuepbs::hook_bridge::total_calls());
        const std::string wc = std::to_string(anomaly_uuepbs::hook_bridge::total_writes());
        const std::array<std::string_view, 4> args{rc, bc, cc, wc};
        ui_text(ui, fmt_key("ui.status.metrics", "Tracked Meshes: {0} | Bones: {1} | Calls: {2} | Writes: {3}", args));
    }
    {
        const std::string hdesc =
            uuepbs::hook::active() ? uuepbs::hook::describe()
                                   : (m_targets != nullptr ? m_targets->status_note() : std::string());
        const std::array<std::string_view, 1> args{hdesc};
        ui_text_wrapped(ui, fmt_key("ui.status.hook", "Hook: {0}", args));
    }
    ui_text_wrapped(ui, tr_key("ui.status.mode",
                               "Mode: Managed FinalizeBoneTransform Hook (BetterPose-safe, no .rdata vtable patch)"));
    {
        const std::string gc = std::to_string(m_body.groups.size());
        const std::array<std::string_view, 2> args{m_body_status, gc};
        ui_text_wrapped(ui, fmt_key("ui.status.bone_dict", "Bone Dictionary: {0} ({1} groups resolved)", args));
    }

    if (m_targets != nullptr) {
        const std::string sdir = m_targets->state_dir_utf8();
        if (!sdir.empty()) {
            const std::array<std::string_view, 1> args{sdir};
            ui_text_wrapped(ui, fmt_key("ui.status.state_dir", "State & Per-Character Save Dir: {0}", args));
        }
        const std::string dp = m_targets->last_diag_path();
        if (!dp.empty()) {
            const std::array<std::string_view, 1> args{dp};
            ui_text_wrapped(ui, fmt_key("ui.status.last_diag", "Last Diagnostics: {0}", args));
        }
    }

    if (!m_rigs.empty()) {
        ui_sep(ui);
        ui_text(ui, tr_key("ui.status.meshes_header", "Tracked Meshes Detail"));
        const std::string prim_tag = tr_key("ui.status.mesh_primary", ", primary");
        for (const auto& r : m_rigs) {
            if (!r.active || r.stale) continue;
            const std::string bs = std::to_string(r.bones);
            const std::string fs = std::to_string(r.frames);
            const std::string_view pt = r.primary ? std::string_view(prim_tag) : std::string_view("");
            const std::array<std::string_view, 4> args{r.label, bs, fs, pt};
            ui_text(ui, fmt_key("ui.status.mesh_item", "  - {0} ({1} bones, {2} frames{3})", args));
        }
    }
}

void NativePanel::draw_popups(const AnomalyUiServiceV1* ui) {
    if (ui->open_popup == nullptr || ui->begin_popup_modal == nullptr) return;

    const std::string chooser_id = tr_key("ui.popup.choose_title", "Change Character") + "##pop_chooser";
    if (m_open_chooser) {
        ui->open_popup(ui->user, sv(chooser_id));
        m_open_chooser = false;
    }
    int chooser_open = 1;
    if (ui->begin_popup_modal(ui->user, sv(chooser_id), &chooser_open, 0) != 0) {
        if (ui_button(ui, tr_key("ui.popup.refresh_chars", "Refresh Character List") + "##ch_ref")) {
            if (m_targets != nullptr) m_targets->relist_targets();
        }
        ui_sep(ui);
        {
            ScopedChild clist(ui, "##ch_list", 380.0f, 260.0f);
            if (clist) {
                for (const auto& ch : m_target_list) {
                    const bool cur = (ch.id == m_target.id);
                    const std::string lbl = tr_display_name(ch.label) + "##ch_" + ch.id;
                    if (ui_button_selected(ui, lbl, cur, true, -1.0f, 0.0f)) {
                        if (m_targets != nullptr) m_targets->pick_target(ch.id);
                        ui->close_current_popup(ui->user);
                    }
                }
            }
        }
        if (ui_button(ui, tr_term("Close") + "##ch_close", -1.0f, 0.0f)) {
            ui->close_current_popup(ui->user);
        }
        ui->end_popup(ui->user);
    }

    const std::string rename_id = tr_key("ui.popup.rename_title", "Rename Character") + "##pop_rename";
    if (m_open_rename) {
        ui->open_popup(ui->user, sv(rename_id));
        m_open_rename = false;
    }
    int rename_open = 1;
    if (ui->begin_popup_modal(ui->user, sv(rename_id), &rename_open, 0) != 0) {
        ui_text_wrapped(ui, tr_key("ui.popup.rename_hint",
                                   "Set a custom display name (leave blank to restore default):"));
        if (ui->input_text != nullptr) {
            ui_next_width(ui, 300.0f);
            ui->input_text(ui->user, sv("##rn_in"), m_rename_buf, sizeof(m_rename_buf), ANOMALY_UI_TEXT_INPUT_V1_NONE);
        }
        if (ui_button(ui, tr_term("Save") + "##rn_ok")) {
            const std::string actor_key = uuepbs::Registry::instance().active_actor();
            const std::string identity =
                m_target.identity.empty() && m_targets ? m_targets->identity_of(actor_key) : m_target.identity;
            bool stable = false;
            const std::string nkey = uuepbs::CharacterNames::key_for(actor_key, identity, &stable);
            uuepbs::CharacterNames::instance().set(nkey, m_rename_buf, stable);
            ui->close_current_popup(ui->user);
        }
        ui_same_line(ui);
        if (ui_button(ui, tr_term("Cancel") + "##rn_cancel")) {
            ui->close_current_popup(ui->user);
        }
        ui->end_popup(ui->user);
    }

    const std::string lim_id = tr_key("ui.popup.random_title", "Randomize Limits") + "##pop_lim";
    if (m_open_random_limits) {
        ui->open_popup(ui->user, sv(lim_id));
        m_open_random_limits = false;
    }
    int lim_open = 1;
    if (ui->begin_popup_modal(ui->user, sv(lim_id), &lim_open, 0) != 0) {
        float sz = static_cast<float>(m_random_limits.size);
        float sh = static_cast<float>(m_random_limits.shape);
        float mlo = static_cast<float>(m_random_limits.morph_lo);
        float mhi = static_cast<float>(m_random_limits.morph_hi);
        ui_check(ui, tr_key("ui.popup.random_parts", "Randomize body parts") + "##rl_p", m_random_limits.parts);
        ui_check(ui, tr_key("ui.popup.random_morphs", "Randomize morphs") + "##rl_m", m_random_limits.morphs);
        ui_text(ui, tr_key("ui.popup.random_size", "Size variation"));
        ui_next_width(ui, 260.0f);
        if (ui_slider(ui, "##rl_sz", sz, 0.0f, 0.9f)) m_random_limits.size = sz;
        ui_text(ui, tr_key("ui.popup.random_shape", "Per-axis shape variation"));
        ui_next_width(ui, 260.0f);
        if (ui_slider(ui, "##rl_sh", sh, 0.0f, 0.5f)) m_random_limits.shape = sh;
        ui_text(ui, tr_key("ui.popup.random_mlo", "Morph min weight"));
        ui_next_width(ui, 260.0f);
        if (ui_slider(ui, "##rl_mlo", mlo, -2.0f, 2.0f)) m_random_limits.morph_lo = mlo;
        ui_text(ui, tr_key("ui.popup.random_mhi", "Morph max weight"));
        ui_next_width(ui, 260.0f);
        if (ui_slider(ui, "##rl_mhi", mhi, -2.0f, 2.0f)) m_random_limits.morph_hi = mhi;
        m_random_limits.clamp();

        if (ui_button(ui, tr_key("ui.popup.done", "Done") + "##rl_ok", -1.0f, 0.0f)) {
            ui->close_current_popup(ui->user);
        }
        ui->end_popup(ui->user);
    }
}

}  // namespace body_module_lab
