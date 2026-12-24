#pragma once

#include "morph_catalog.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <string>
#include <string_view>
#include <vector>

// MMD morph names -> NTE morph targets, for playing a VMD's facial keys.
//
// MMD models share a de-facto set of morph names (the ones below cover every
// non-zero morph in 27 real motions); NTE characters use their own English
// names, and different characters carry different sets (one has jawOpen_a ...
// jawOpen_o vowel shapes, another only per-emotion jawOpen_*). So each MMD
// morph lists *targets*, and each target lists *candidates* tried in order:
// the first candidate the character has is driven. A target is a weight
// multiplier on the MMD value, so one MMD morph can drive several NTE morphs
// (上 raises both brows) or a partial one.
//
// Directions were checked in game: biyan_L closes the character's own left
// eye (MMD ウィンク is the model's left eye too), EB_UD_* at 1 raises a brow.
namespace better_pose::mmd_morph {

// One candidate NTE morph. Its own scale multiplies the target's: fallbacks
// are different shapes, so one can need a different strength than the first
// choice (TD_EyesClo closes further than biyan and looks right at half).
struct Candidate {
  std::string_view name;
  float scale = 1.0F;
  Candidate(const char *n) : name(n) {}  // NOLINT: implicit, keeps the table terse
  Candidate(const std::string_view n, const float s = 1.0F) : name(n), scale(s) {}
};

struct Target {
  std::vector<Candidate> candidates;  // first one present wins
  float scale = 1.0F;
};

struct Rule {
  std::string_view mmd;  // UTF-8
  std::vector<Target> targets;
  std::string_view bone_override{}; // A distinct simulated shape, e.g. a smiling wink.
};

// Builders keep the table readable: T(scale, candidates...) is one target,
// C(name, scale) a candidate with its own strength, R(mmd, targets...) one rule.
inline Candidate C(const std::string_view name, const float scale) { return {name, scale}; }
inline Target T(const float scale, std::initializer_list<Candidate> candidates) {
  return Target{std::vector<Candidate>(candidates), scale};
}
inline Target T(std::initializer_list<Candidate> candidates) { return T(1.0F, candidates); }
inline Rule R(const std::string_view mmd, std::initializer_list<Target> targets) {
  return Rule{mmd, std::vector<Target>(targets)};
}

inline const std::vector<Rule> &Rules() {
  const auto smile = [](float scale) {
    Target target{{}, scale};
    for (const auto name : morph::DuetFace::candidates[anomaly::plugins::face::Smile])
      if (!name.empty()) target.candidates.emplace_back(name);
    return target;
  };
  static const std::vector<Rule> rules{
      // Mouth: the vowel shapes MMD lip sync is built from.
      R("あ", {T({"jawOpen_a", "jawOpen", "mouthOpen"})}),
      R("い", {T({"jawOpen_yi", C("jawOpen", 0.6F)})}),
      R("う", {T({"jawOpen_wu", "mouthPucker"})}),
      R("え", {T({"jawOpen_ei", C("jawOpen", 0.7F)})}),
      R("お", {T({"jawOpen_o", "mouthFunnel"})}),
      R("ワ", {T({"jawOpen_a", "jawOpen", "mouthOpen"})}),
      R("口横広げ", {T({"LPSmouthSmile", "mouthStretch"})}),
      R("ω", {T({"mouthPucker"})}),
      R("口角上げ", {smile(0.5F)}),
      R("にやり", {smile(1.0F)}),
      // Eyes.
      R("まばたき", {T({"biyan", C("TD_EyesClo", 0.5F), "eyeBlink"})}),
      R("ウィンク", {T({"biyan_L"})}),
      Rule{"ウィンク２", {T({"biyan_L", "EL_Smile_01_CLO_L"})}, "EL_Smile_01_CLO_L"},
      Rule{"ウィンク2", {T({"biyan_L", "EL_Smile_01_CLO_L"})}, "EL_Smile_01_CLO_L"},
      R("ウィンク右", {T({"biyan_R"})}),
      Rule{"ｳｨﾝｸ２右", {T({"biyan_R", "EL_Smile_01_CLO_R"})}, "EL_Smile_01_CLO_R"},
      Rule{"ウィンク２右", {T({"biyan_R", "EL_Smile_01_CLO_R"})}, "EL_Smile_01_CLO_R"},
      Rule{"ウィンク2右", {T({"biyan_R", "EL_Smile_01_CLO_R"})}, "EL_Smile_01_CLO_R"},
      R("笑い", {T({"EL_Smile_01_CLO", "EL_Happy_01", "eyeSmile"})}),
      R("にこり", {T({"EB_Smile_01", "EB_Happy_01"})}),
      R("喜び", {T({"EB_Happy_01"})}),
      R("びっくり", {T({"EL_Surprised_01", "EL_Surprised_01_OP"})}),
      R("怒り目", {T({"EL_Angry_01_OP"})}),
      R("じと目", {T({"EL_Despise_01_OP"})}),
      // Brows.
      R("困る", {T({"EB_Sad_01"})}),
      R("怒り", {T({"EB_Angry_01"})}),
      R("真面目", {T({"EB_Serious_01", "jiangmei"})}),
      R("上", {T({"EB_UD_L"}), T({"EB_UD_R"})}),
      R("下", {T(0.5F, {"EB_Sad_01"})}),
      // Blush.
      R("照れ", {T({"TDS_lianhong", "TDS_haixiu"})}),
  };
  return rules;
}

// A resolved mapping for one character: which catalogue entries an MMD morph
// drives and by how much.
struct Drive {
  std::uint32_t entry;  // index into the character's morph catalogue
  float scale;
};

struct Resolved {
  std::string mmd;
  std::vector<Drive> drives;  // empty: no NTE morph for it on this character
};

// Resolve a complete expression against native morphs first. A synthetic
// vowel must never displace an authored fallback such as jawOpen at 60%.
inline std::vector<Resolved> ResolveEntries(const std::vector<std::string> &mmd_names,
                                            const std::vector<morph::Entry> &entries) {
  std::vector<Resolved> out;
  out.reserve(mmd_names.size());
  for (const auto &mmd : mmd_names) {
    auto &resolved = out.emplace_back(Resolved{mmd, {}});
    const auto rule = std::find_if(Rules().begin(), Rules().end(),
                                   [&](const Rule &r) { return r.mmd == mmd; });
    const auto resolve = [&](bool simulated) {
      const auto drive = [&](std::string_view name, float scale) {
        const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto &entry) {
          return entry.name == name && (entry.bone_control != morph::Native) == simulated;
        });
        if (it == entries.end()) return false;
        const auto index = static_cast<std::uint32_t>(it - entries.begin());
        resolved.drives.push_back({index, scale});
        return true;
      };
      // Blender exports the actual target name.
      if (drive(mmd, 1.0F) || rule == Rules().end()) return;
      if (simulated && !rule->bone_override.empty() && drive(rule->bone_override, 1.0F)) return;
      for (const auto &target : rule->targets) {
        for (const auto &candidate : target.candidates)
          if (drive(candidate.name, target.scale * candidate.scale)) break;
      }
      // A bilateral fallback would double the surviving authored brow.
      if (resolved.drives.empty() && mmd == "上")
        drive("EB_Surprised_01", 1.0F);
    };
    resolve(false);
    if (resolved.drives.empty()) resolve(true);
  }
  return out;
}

inline std::vector<Resolved> Resolve(const std::vector<std::string> &mmd_names,
                                     const std::vector<std::string> &names) {
  std::vector<morph::Entry> entries;
  entries.reserve(names.size());
  for (const auto &name : names) entries.push_back({name});
  return ResolveEntries(mmd_names, entries);
}

// Sample a sparse morph track: linear between keys, held at the ends.
struct Key {
  std::uint32_t frame;
  float weight;
};

inline float Sample(const std::vector<Key> &keys, const double frame) {
  if (keys.empty())
    return 0.0F;
  if (frame <= keys.front().frame)
    return keys.front().weight;
  if (frame >= keys.back().frame)
    return keys.back().weight;
  const auto next = std::upper_bound(keys.begin(), keys.end(), frame,
                                     [](const double f, const Key &k) { return f < k.frame; });
  const auto &b = *next;
  const auto &a = *(next - 1);
  const double span = static_cast<double>(b.frame) - static_cast<double>(a.frame);
  if (!(span > 0.0))
    return b.weight;
  const double t = (frame - static_cast<double>(a.frame)) / span;
  return static_cast<float>(a.weight + (b.weight - a.weight) * t);
}

// Combine the sampled MMD morphs into NTE weights: several MMD morphs can land
// on the same NTE morph (あ and ワ on jawOpen_a), and MMD adds morphs, so the
// contributions are summed and clamped. `touched` marks the NTE morphs the
// motion drives at all, so the caller can hand every other morph to the game.
inline void Combine(const std::vector<Resolved> &resolved, const std::vector<float> &mmd_weights,
                    const std::size_t nte_count, std::vector<float> &weights,
                    std::vector<std::uint8_t> &touched) {
  weights.assign(nte_count, 0.0F);
  touched.assign(nte_count, 0);
  const std::size_t count = (std::min)(resolved.size(), mmd_weights.size());
  for (std::size_t i{}; i != count; ++i) {
    for (const auto &drive : resolved[i].drives) {
      if (drive.entry >= nte_count)
        continue;
      weights[drive.entry] += mmd_weights[i] * drive.scale;
      touched[drive.entry] = 1;
    }
  }
  for (auto &weight : weights)
    weight = std::clamp(weight, 0.0F, 1.0F);
}

}  // namespace better_pose::mmd_morph
