#pragma once

#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/services/ui.h>

#include "core/body_groups.hpp"
#include "core/history.hpp"
#include "core/morphs.hpp"
#include "core/presets.hpp"
#include "core/proportions.hpp"
#include "core/registry.hpp"
#include "core/symmetry.hpp"

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace body_module_lab {

struct TargetChoice {
    std::string id;       // "auto" or actor hex address
    std::string label;    // display name
    std::string key;      // stable actor_key in Registry
    std::string engine;   // raw engine object name
    std::string identity; // stable character memory filename stem
};

class TargetSource {
  public:
    virtual ~TargetSource() = default;
    virtual std::vector<TargetChoice> targets() = 0;
    virtual TargetChoice current_target() = 0;
    virtual void pick_target(const std::string& id) = 0;
    virtual void refresh_targets() = 0;
    virtual void relist_targets() = 0;
    virtual void request_rescan() = 0;
    virtual std::string write_diagnostics() = 0;
    virtual int auto_ground() = 0;
    virtual void set_auto_ground(bool on) = 0;
    virtual bool hand_contact(uuepbs::HandOptions& out, bool& custom) = 0;
    virtual void set_hand_contact(const uuepbs::HandOptions& o) = 0;
    virtual void reset_hand_contact() = 0;
    virtual std::string identity_of(const std::string& key) = 0;
    virtual std::string status_note() = 0;
    virtual std::string last_diag_path() = 0;
    virtual std::string state_dir_utf8() = 0;
    virtual void notify_dirty() = 0;
};

class NativePanel {
  public:
    void configure(const uuepbs::PresetShelf* shelf,
                   TargetSource* targets,
                   std::string version,
                   std::string author);

    void post_message(const std::string& text);

    // Draws the complete plugin window via AnomalyUiServiceV1.
    void draw(const AnomalyUiServiceV1* ui,
              const anomaly::sdk::Localizer& loc,
              int* open_flag);

  private:
    struct Category {
        std::string name;
        std::vector<size_t> groups;
        std::vector<size_t> sliders;
        std::vector<size_t> morphs;
        size_t total{0};
        size_t changed{0};
    };

    void sync();
    void refresh_body_sliders();
    std::vector<Category> body_categories() const;
    std::vector<Category> scale_categories() const;

    bool has_bone(const std::string& bone) const;
    uuepbs::Spread spread_of(const std::string& bone, uuepbs::Spread fallback) const;
    uuepbs::BoneEdit scale_of(const std::string& bone, uuepbs::Spread fallback) const;
    void write_bone(const std::string& bone, uuepbs::BoneEdit edit);
    void write_group(const uuepbs::GroupBones& group, const double axis[3]);
    std::optional<double> morph_of(const std::string& morph) const;
    void write_morph(const std::string& morph, std::optional<double> weight);
    bool scale_available(const uuepbs::ScaleSlider& sl) const;
    void write_scale(const uuepbs::ScaleSlider& sl, double value);

    uuepbs::EditSnapshot snapshot() const;
    void apply_snapshot(const uuepbs::EditSnapshot& s);
    void apply_action(const uuepbs::EditSnapshot& next, const std::string& msg);
    void track_history(bool any_active);
    void undo_edit();
    void redo_edit();
    void mirror_all(uuepbs::Side from);
    void randomize_body();

    void draw_character_header(const AnomalyUiServiceV1* ui);
    void draw_body_tab(const AnomalyUiServiceV1* ui);
    void draw_body_category(const AnomalyUiServiceV1* ui, const Category& cat);
    void draw_scale_tab(const AnomalyUiServiceV1* ui);
    void draw_animation_fixes(const AnomalyUiServiceV1* ui);
    void draw_looks_tab(const AnomalyUiServiceV1* ui);
    void draw_presets_tab(const AnomalyUiServiceV1* ui);
    void draw_advanced_tab(const AnomalyUiServiceV1* ui);
    void draw_advanced_bones(const AnomalyUiServiceV1* ui);
    void draw_advanced_morphs(const AnomalyUiServiceV1* ui);
    void draw_status_tab(const AnomalyUiServiceV1* ui, const anomaly::sdk::Localizer& loc);
    void draw_popups(const AnomalyUiServiceV1* ui);

    void refresh_presets();
    void load_preset(const std::string& name);
    void save_preset(const std::string& name);

    const uuepbs::PresetShelf* m_shelf{};
    TargetSource* m_targets{};
    std::string m_version{"1.0.0"};
    std::string m_author{"NEKONIKO"};

    using Clock = std::chrono::steady_clock;
    uuepbs::SkeletonView m_skeleton;
    uint64_t m_skeleton_rev{0};
    std::set<std::string> m_bone_keys;

    uuepbs::BodyMap m_body;
    uint64_t m_body_rev{0};
    std::string m_body_status;

    uuepbs::EditBook m_book;
    uint64_t m_book_rev{0};
    std::map<std::string, uuepbs::Spread> m_spread_hint;

    uuepbs::MorphProfile m_morph_profile;
    uint64_t m_morph_profile_rev{0};
    std::vector<std::string> m_morph_names;
    std::set<std::string> m_morph_keys;
    uint64_t m_morph_names_rev{0};
    std::vector<uuepbs::MorphGroupMorphs> m_morph_groups;
    uuepbs::MorphBook m_morphs;
    uint64_t m_morph_rev{0};
    std::vector<size_t> m_body_sliders;

    std::vector<uuepbs::RigSummary> m_rigs;
    std::vector<uuepbs::ActorSummary> m_edited;
    Clock::time_point m_rigs_time{};

    TargetChoice m_target{"auto", "Player", uuepbs::kPlayerActor, "", ""};
    std::vector<TargetChoice> m_target_list;
    Clock::time_point m_target_time{};

    uuepbs::EditHistory m_history;
    bool m_symmetry{true};
    bool m_changed_only{false};
    uuepbs::RandomLimits m_random_limits{};
    uint64_t m_random_seed{0};

    std::string m_body_category;
    std::string m_scale_category{"Overall"};
    std::string m_look_category{"Skin"};
    std::set<std::string> m_xyz_open;

    char m_body_search[128]{};
    char m_bone_search[128]{};
    char m_morph_search[128]{};
    bool m_adv_changed_only{false};
    int m_adv_mode{0};
    std::string m_selected_bone;

    std::vector<std::string> m_presets;
    bool m_presets_loaded{false};
    std::string m_selected_preset;
    char m_preset_name[128]{};
    char m_preset_search[128]{};
    std::string m_preset_preview;
    char m_share_buf[4096]{};

    bool m_open_chooser{false};
    bool m_open_rename{false};
    bool m_open_random_limits{false};
    char m_rename_buf[128]{};

    std::string m_message;
    Clock::time_point m_message_time{};
};

}  // namespace body_module_lab
