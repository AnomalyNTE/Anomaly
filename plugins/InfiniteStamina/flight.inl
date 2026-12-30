// Heiyu is character 1042 in the local character catalogue. The identity
// is used only to select stamina discovery cadence and read-only telemetry.
// No input simulation or automatic skill activation.
bool MatchingHandle(Handle a, Handle b) noexcept {
    return a.id && a.id == b.id && a.generation == b.generation;
}

void FlightSummary(Context& c, const char* reason) noexcept {
    auto& f = c.flight;
    if (!f.heiyu || !f.frames) return;
    char line[300]{};
    std::snprintf(line, sizeof(line),
        "Infinite Stamina: Heiyu %s samples=%llu min=%.2f max=%.2f below=%llu confirmed=%llu "
        "unconfirmed=%llu skill_samples=%llu",
        reason, f.frames, f.minimum, f.last_max, f.spent, f.refilled,
        f.readback_failures, f.sample_count);
    LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, line);
    f.minimum = f.last_max;
    f.frames = f.spent = f.refilled = f.readback_failures = f.sample_count = 0;
}

// Return true only for an identity validated on this update.
bool IdentifyCharacter(Context& c, Address pawn, std::uint64_t now) {
    auto& f = c.flight;
    auto& b = c.pawn_bindings;
    if (!b.display_id) {
        if (now < f.lookup_ms) return false;
        f.lookup_ms = now + 1500;
        b.display_id = PropInChain(c, b.object_class, "CurrentDisplayCharacterID", "NameProperty", 8);
        if (!b.display_id) return false;
    }
    std::uint32_t index{};
    if (!Read(c, pawn + b.display_id, index) || !index) return false;
    if (f.identified && index == f.display_index) return true;
    const auto id = Name(c, pawn + b.display_id);
    if (id.empty()) return false;
    EndStamina(c, "character_changed");
    FlightSummary(c, "character_changed");
    f = {};
    f.identified = true;
    f.display_index = index;
    f.character_id = id;
    f.heiyu = id == "1042";
    f.nixia = id == "1078";
    LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
               "Infinite Stamina: controlled character=" + id + "; full-lock target");
    c.next_hud = c.next_attributes = c.next_logic = 0;
    if (f.heiyu) {
        f.window_ms = now + 3000;
        LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO,
                   "Infinite Stamina: Heiyu 1042 active; native meter enabled, late attributes monitored");
    }
    return true;
}

void LogFormChange(Context& c, const char* source, float current,
                   float duration, std::string_view title, std::uint64_t now) {
    auto& f = c.flight;
    // A change in the local skill/buff set also triggers immediate re-binding.
    c.next_attributes = 0;
    if (now >= f.log_window) { f.reports = 0; f.log_window = now + 2000; }
    if (f.reports >= 6) return;
    ++f.reports;
    const std::string_view display_title = title.empty() ? std::string_view("(unnamed)") : title;
    const int title_length = std::min<int>(130, static_cast<int>(display_title.size()));
    char msg[320]{};
    std::snprintf(msg, sizeof(msg),
        "Infinite Stamina: Heiyu %s strength=%.2f duration=%.2f name=%.*s",
        source, current, duration, title_length, display_title.data());
    LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, msg);
}

void SampleFlight(Context& c, float before, float maximum, bool spent, bool confirmed, std::uint64_t now) {
    auto& f = c.flight;
    if (!f.heiyu) return;
    if (!f.frames || before < f.minimum) f.minimum = before;
    f.last_max = maximum;
    ++f.frames;
    if (spent) {
        ++f.spent;
        if (confirmed) ++f.refilled;
        else ++f.readback_failures;
    }
    if (now >= f.window_ms) {
        FlightSummary(c, "window");
        f.window_ms = now + 3000;
    }
    if (now < f.sample_ms) return;
    f.sample_ms = now + 160;
    if (c.host && (!c.skills || !c.combat) && now >= c.skill_retry) {
        const Host host(c.host);
        c.skill_retry = now + 3000;
        if (!c.skills) c.skills = QueryService<AnomalyNteSkillsServiceV1>(host, ANOMALY_NTE_SKILLS_SERVICE_V1_ID);
        if (!c.combat) c.combat = QueryService<AnomalyNteCombatServiceV1>(host, ANOMALY_NTE_COMBAT_SERVICE_V1_ID);
    }
    // Optional host snapshots are diagnostic. They never authorize a write.
    const auto* s = c.skills;
    if (s && s->frame && s->page) {
        AnomalyNteSkillFrameV1 frame{sizeof(frame)};
        if (Succeeded(s->frame(s->user, &frame)) && frame.character.id &&
            (frame.flags & ANOMALY_NTE_SKILL_V1_VALID) && !(frame.flags & ANOMALY_NTE_SKILL_V1_STALE)) {
            std::array<AnomalyNteSkillSnapshotV1,128> list{};
            for (auto& v : list) v.struct_size = sizeof(v);
            AnomalyNteSkillPageRequestV1 req{sizeof(req), 0, frame.generation, 0,
                static_cast<std::uint32_t>(list.size())};
            AnomalyNteSkillPageResultV1 res{sizeof(res)};
            if (Succeeded(s->page(s->user, &req, list.data(), &res)) &&
                res.returned <= list.size() && res.generation == frame.generation &&
                !(res.flags & ANOMALY_NTE_SKILL_V1_STALE)) {
                ++f.sample_count;
                Handle last{};
                std::uint64_t fingerprint = 0;
                for (unsigned k = 0; k < res.returned; ++k) {
                    const auto& skill = list[k];
                    if (!MatchingHandle(frame.character, skill.character) ||
                        !(skill.flags & ANOMALY_NTE_SKILL_V1_ACTIVE) ||
                        !(skill.flags & ANOMALY_NTE_SKILL_V1_VALID) ||
                        (skill.flags & ANOMALY_NTE_SKILL_V1_STALE)) continue;
                    last = skill.ability_class;
                    fingerprint ^= skill.handle.id * 0x9e3779b97f4a7c15ull + skill.handle.generation;
                }
                if (fingerprint != f.last_skill_mask) {
                    f.last_skill_mask = fingerprint;
                    std::array<char,256> label{};
                    std::size_t bytes = label.size();
                    if (last.id && s->ability_display_name_utf8 &&
                        !Succeeded(s->ability_display_name_utf8(s->user, last, label.data(), &bytes))) label[0] = 0;
                    label.back() = 0;
                    LogFormChange(c, fingerprint ? "skill_change" : "skill_idle", before, -1.f, label.data(), now);
                }
            }
        }
    }
    const auto* combat = c.combat;
    if (!combat || !combat->current_combatant || !combat->latest_event_sequence || !combat->next_event) return;
    const auto latest = combat->latest_event_sequence(combat->user);
    if (!f.event_ready || latest < f.cursor) { f.event_ready = true; f.cursor = latest; return; }
    if (latest == f.cursor) return;
    AnomalyNteCombatantSnapshotV1 local{sizeof(local)};
    if (!Succeeded(combat->current_combatant(combat->user, &local)) ||
        !(local.flags & ANOMALY_NTE_COMBATANT_V1_VALID) || (local.flags & ANOMALY_NTE_SNAPSHOT_V1_STALE) ||
        !local.character.id) { f.cursor = latest; return; }
    for (unsigned i = 0; i < 12 && f.cursor < latest; ++i) {
        AnomalyNteCombatEventV1 event{sizeof(event)};
        if (!Succeeded(combat->next_event(combat->user, f.cursor, &event)) ||
            event.sequence <= f.cursor) { f.cursor = latest; break; }
        f.cursor = event.sequence;
        if (!MatchingHandle(event.target, local.character) ||
            !(event.kind == ANOMALY_NTE_COMBAT_EVENT_V1_BUFF_ADD ||
              event.kind == ANOMALY_NTE_COMBAT_EVENT_V1_BUFF_REMOVE)) continue;
        std::array<char,256> label{};
        std::size_t bytes = label.size();
        if (combat->event_name_utf8 &&
            !Succeeded(combat->event_name_utf8(combat->user, &event, label.data(), &bytes))) label[0] = 0;
        label.back() = 0;
        LogFormChange(c, event.kind == ANOMALY_NTE_COMBAT_EVENT_V1_BUFF_ADD ? "effect_on" : "effect_off",
                      before, event.duration_seconds, label.data(), now);
    }
}
