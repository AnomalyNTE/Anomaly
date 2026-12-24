#pragma once

#include "../common/face_presets.hpp"
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Morph target (blend shape) catalogue for the expression page: groups the
// names a mesh carries into the categories an animator thinks in, and keeps
// the per-morph weights the panel edits. Pure data, no game access.
//
// The groups follow the NTE facial rig's naming, measured on the live body
// mesh (148 morphs): look_* (gaze), EL_* (eyelids/eyes), EB_* (brows),
// jawOpen* (mouth shapes by emotion), mouth* (lip shapes), and the rest.
namespace better_pose::morph {

enum class Group : std::uint8_t { Eyes, Gaze, Brows, Mouth, Other, Count };

inline constexpr std::array<std::string_view, static_cast<std::size_t>(Group::Count)> kGroupKeys{
    "morph.group.eyes", "morph.group.gaze", "morph.group.brows", "morph.group.mouth",
    "morph.group.other"};
inline constexpr std::array<std::string_view, static_cast<std::size_t>(Group::Count)> kGroupNames{
    "Eyes", "Gaze", "Brows", "Mouth", "Other"};

inline bool StartsWith(const std::string_view name, const std::string_view prefix) {
  return name.size() >= prefix.size() && name.substr(0, prefix.size()) == prefix;
}

inline Group GroupOf(const std::string_view name) {
  if (StartsWith(name, "look_"))
    return Group::Gaze;
  if (StartsWith(name, "EL_") || StartsWith(name, "eye") || StartsWith(name, "biyan") ||
      name.find("EyesClo") != std::string_view::npos)
    return Group::Eyes;
  if (StartsWith(name, "EB_"))
    return Group::Brows;
  if (StartsWith(name, "jaw") || StartsWith(name, "mouth"))
    return Group::Mouth;
  return Group::Other;
}

// Additional MMD controls stay local to BetterPose, outside the stage IPC layout.
enum BoneControl : unsigned {
  VowelI = anomaly::plugins::face::Count, VowelE, WinkLeft, WinkRight,
  SmileLeft, SmileRight, Native
};

struct Entry {
  std::string name;
  std::array<std::uint8_t, 8> fname{};  // the engine FName, {ComparisonIndex, Number}
  Group group{Group::Other};
  unsigned bone_control{Native};
};

// The mesh's morphs in their authored order, grouped. `Order` lists entry
// indices group by group (stable within a group), which is how the panel
// shows them.
struct Catalog {
  std::uintptr_t asset{};
  std::vector<Entry> entries;
  std::vector<std::uint32_t> order;

  void Build(std::uintptr_t mesh_asset, std::vector<Entry> list) {
    asset = mesh_asset;
    entries = std::move(list);
    for (auto &entry : entries)
      entry.group = GroupOf(entry.name);
    order.resize(entries.size());
    for (std::uint32_t i{}; i != order.size(); ++i)
      order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](const std::uint32_t a, const std::uint32_t b) {
      return entries[a].group < entries[b].group;
    });
  }

  std::size_t CountIn(const Group group) const {
    return static_cast<std::size_t>(std::count_if(
        entries.begin(), entries.end(), [&](const Entry &e) { return e.group == group; }));
  }
};

// Resolve controls against each model's own catalogue when it is selected.
// The bindings and release flags stay with that model while its clip is parked.
struct DuetFace {
  using Name = std::array<std::uint8_t,8>;
  using Values = anomaly::plugins::face::Values;
  struct Binding {
    Name name{};
    size_t index{};
    bool available{}, driven{};
  };
  std::array<Binding,anomaly::plugins::face::Count> bindings{};
  Binding right_brow{};
  std::uintptr_t asset{};

  inline static constexpr std::array<std::array<std::string_view,3>,anomaly::plugins::face::Count> candidates{{
        {"biyan", "TD_EyesClo", "eyeBlink"},
        {"EL_Smile_01_CLO", "EL_Happy_01", "eyeSmile"},
        {"EB_Happy_01", "brow"},
        {"jawOpen_Smile_01_CLO", "jawOpen_Happy_01_CLO", "mouthSmile"},
        {"jawOpen", "jawOpen_a", "mouthOpen"},
        {"mouthPucker", "mouthFunnel", "lipPucker"},
        {"look_L", "look_left", "gazeLeft"},
        {"look_R", "look_right", "gazeRight"},
        {"look_U", "look_up", "gazeUp"},
        {"look_D", "look_down", "gazeDown"},
        {"EB_Surprised_01", "taimei"},
        {"jiangmei", "EB_Serious_01"},
        {"EB_Angry_01"},
        {"EB_Sad_01", "jiongmei"},
        {"jawOpen_Sad_01_CLO", "mouthFrown"},
        {"TDS_lianhong", "TDS_haixiu", "haixiu"},
        {"jawOpen_wu"},
        {"jawOpen_o"},
        {"EL_Surprised_01"},
        {"LPSmouthSmile", "mouthStretch"}
    }};
  void Bind(const Catalog &catalog) {
    const auto resolve = [&](std::string_view name, const Binding &previous) -> Binding {
      const auto found = std::find_if(catalog.entries.begin(), catalog.entries.end(),
          [name](const Entry &entry) { return entry.name == name; });
      if (found == catalog.entries.end()) return {};
      const bool driven = asset == catalog.asset && previous.name == found->fname && previous.driven;
      return {found->fname, static_cast<size_t>(found - catalog.entries.begin()), true, driven};
    };
    const auto left = resolve("EB_UD_L", bindings[anomaly::plugins::face::Brows]);
    const auto right = resolve("EB_UD_R", right_brow);
    right_brow = {};
    for (size_t i=0; i<bindings.size(); ++i) {
      auto &binding = bindings[i];
      const auto previous = binding;
      if (i == anomaly::plugins::face::Brows && left.available && right.available) {
        binding = left;
        right_brow = right;
        continue;
      }
      binding = {};
      for (const auto name : candidates[i]) {
        if (name.empty()) break;
        binding = resolve(name, previous);
        if (binding.available) break;
      }
    }
    asset = catalog.asset;
  }

  std::uint32_t Supported() const noexcept {
    std::uint32_t result{};
    for (size_t i = 0; i < bindings.size(); ++i)
      if (bindings[i].available) result |= 1u << i;
    return result;
  }

  void Collect(const Values &values, std::vector<std::pair<Name,float>> &out) {
    const auto collect = [&](Binding &binding, float value) {
      if (!binding.available) return;
      const float weight = std::clamp(value / 100.0F, 0.0F, 1.0F);
      if (weight > 0 || binding.driven)
        out.emplace_back(binding.name, weight);
      binding.driven = weight > 0;
    };
    for (size_t i=0; i<bindings.size(); ++i) collect(bindings[i], values[i]);
    collect(right_brow, values[anomaly::plugins::face::Brows]);
  }
};

// Only the editor catalogue gets synthetic entries. Studio dispatch and
// native sampling keep the original engine names and handles.
inline void AddBoneControls(Catalog &catalog, std::uint32_t supported) {
  using namespace anomaly::plugins::face;
  DuetFace native;
  native.Bind(catalog);
  const auto add = [&](unsigned id, std::string_view name, Channel required) {
    if (!(supported & (1u << required)) ||
        std::any_of(catalog.entries.begin(), catalog.entries.end(),
                    [&](const Entry &entry) { return entry.name == name; })) return;
    catalog.entries.push_back({std::string(name), {}, GroupOf(name), id});
  };
  for (unsigned i = 0; i < Count; ++i)
    if (!native.bindings[i].available)
      add(i, DuetFace::candidates[i][0], static_cast<Channel>(i));
  add(VowelI, "jawOpen_yi", Open);
  add(VowelE, "jawOpen_ei", Open);
  add(WinkLeft, "biyan_L", Blink);
  add(WinkRight, "biyan_R", Blink);
  add(SmileLeft, "EL_Smile_01_CLO_L", SmileEyes);
  add(SmileRight, "EL_Smile_01_CLO_R", SmileEyes);
  catalog.Build(catalog.asset, std::move(catalog.entries));
}

struct BoneExpression {
  DuetFace::Values values{};
  std::array<float, 2> wink{}, smile{};
  bool active{};

  void Set(unsigned control, float weight) {
    if (!(weight > 0)) return;
    const float amount = (std::min)(weight, 1.f) * 100.f;
    active = true;
    if (control < values.size()) values[control] += amount;
    else if (control == VowelI || control == VowelE) {
      // Reuse the existing open and spread limits for sung vowels.
      values[anomaly::plugins::face::Open] += amount * (control == VowelI ? .25f : .60f);
      values[anomaly::plugins::face::WideLips] += amount * (control == VowelI ? .80f : .50f);
    } else if (control == WinkLeft || control == WinkRight) {
      wink[control - WinkLeft] = amount;
    } else if (control == SmileLeft || control == SmileRight) {
      smile[control - SmileLeft] = amount;
    }
  }
};

// A Studio character can have a separate facial mesh. Keep a single list
// for the editor but route each weight to the parts that actually own it.
struct StudioFace {
  using Write = std::pair<DuetFace::Name, float>;
  struct Part {
    std::uintptr_t component{}, asset{};
    std::vector<DuetFace::Name> names;
  };
  std::uintptr_t owner{};
  Catalog catalog;
  DuetFace controls;
  std::vector<Part> parts;
  bool failed{};

  void Add(std::uintptr_t component, std::uintptr_t asset, const std::vector<Entry> &entries) {
    if (entries.empty()) return;
    Part part{component, asset};
    for (const auto &entry : entries) {
      part.names.push_back(entry.fname);
      const auto found = std::find_if(catalog.entries.begin(), catalog.entries.end(),
          [&](const Entry &item) { return item.name == entry.name; });
      if (found == catalog.entries.end()) catalog.entries.push_back(entry);
    }
    parts.push_back(std::move(part));
  }

  void Finish(std::uintptr_t body_asset) {
    catalog.Build(body_asset, std::move(catalog.entries));
    controls.Bind(catalog);
  }

  template<class Apply>
  bool Route(const std::vector<Write> &writes, Apply apply) const {
    bool ok = true;
    std::vector<Write> selected;
    for (const auto &part : parts) {
      selected.clear();
      for (const auto &write : writes)
        if (std::find(part.names.begin(), part.names.end(), write.first) != part.names.end())
          selected.push_back(write);
      if (!selected.empty() && !apply(part, selected)) ok = false;
    }
    return ok;
  }
};

// Weights the user has set, by entry index. Only touched morphs are driven:
// an untouched morph is left to the game, so the character still blinks and
// talks unless the user took that morph over.
struct Weights {
  std::vector<float> value;
  std::vector<std::uint8_t> driven;

  void Resize(const std::size_t count) {
    value.assign(count, 0.0F);
    driven.assign(count, 0);
  }

  void Set(const std::size_t index, const float weight) {
    if (index >= value.size())
      return;
    value[index] = std::clamp(weight, 0.0F, 1.0F);
    driven[index] = 1;
  }

  // Release one morph back to the game.
  void Release(const std::size_t index) {
    if (index >= value.size())
      return;
    value[index] = 0.0F;
    driven[index] = 0;
  }

  std::size_t DrivenCount() const {
    return static_cast<std::size_t>(std::count(driven.begin(), driven.end(), std::uint8_t{1}));
  }
};

// Replace only controls used by the preset bank. Other manually edited
// morphs (accessories, effects, etc.) remain owned by the editor.
inline void ApplyLook(const DuetFace &face, const DuetFace::Values &values, Weights &weights) {
  const auto apply = [&](const DuetFace::Binding &binding, float value) {
    if (!binding.available) return;
    if (value > 0)
      weights.Set(binding.index, value / 100.f);
    else
      weights.Release(binding.index);
  };
  for (size_t i = 0; i < face.bindings.size(); ++i) apply(face.bindings[i], values[i]);
  apply(face.right_brow, values[anomaly::plugins::face::Brows]);
}

// An expression file stores morphs by name, so it survives a different mesh
// load order and carries over to another character that shares the names.
// Only driven morphs are saved: the rest belong to the game.
struct SavedMorph {
  std::string name;
  float weight{};
};

// Apply a saved expression to the catalogue. Every morph named in the file is
// driven at its weight; every other morph is released, so loading a file
// gives exactly that expression rather than mixing it into the current one.
// Returns how many names matched; `missing` collects the ones that did not.
inline std::size_t ApplySaved(const Catalog &catalog, const std::vector<SavedMorph> &saved,
                              Weights &weights, std::vector<std::string> &missing) {
  missing.clear();
  weights.Resize(catalog.entries.size());
  std::size_t matched{};
  for (const auto &morph : saved) {
    const auto it = std::find_if(catalog.entries.begin(), catalog.entries.end(),
                                 [&](const Entry &e) { return e.name == morph.name; });
    if (it == catalog.entries.end()) {
      missing.push_back(morph.name);
      continue;
    }
    weights.Set(static_cast<std::size_t>(it - catalog.entries.begin()), morph.weight);
    ++matched;
  }
  return matched;
}

inline std::vector<SavedMorph> CollectDriven(const Catalog &catalog, const Weights &weights) {
  std::vector<SavedMorph> out;
  const std::size_t count = (std::min)(catalog.entries.size(), weights.value.size());
  for (std::size_t i{}; i != count; ++i)
    if (weights.driven[i] != 0)
      out.push_back({catalog.entries[i].name, weights.value[i]});
  return out;
}

}  // namespace better_pose::morph
