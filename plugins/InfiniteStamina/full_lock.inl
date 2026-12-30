// Local notification-boundary lock for the current controlled character.
// Uses the host's Game-thread ProcessEvent subscription, not a new native hook.
// It neither calls the game notification nor alters its argument buffer.
LiveObject StrengthNotification(Context& c, Address cls, std::string_view key) {
    if (!c.layout.children || !c.layout.ufield_next) return {};
    for (unsigned depth = 0; cls && depth < 32; ++depth) {
        Address node = Pointer(c, cls + c.layout.children);
        for (unsigned count = 0; node && count < 1024; ++count) {
            if (Name(c, node + c.layout.object_name) == key) {
                auto found = CaptureLiveObject(c, node);
                if (found.handle.id && Name(c, found.object_class + c.layout.object_name) == "Function")
                    return found;
                return {};
            }
            node = Pointer(c, node + c.layout.ufield_next);
        }
        cls = Pointer(c, cls + c.layout.super);
    }
    return {};
}

void ResetFullLock(Context& c) noexcept {
    const auto& f = c.full_lock;
    if (f.state.address) {
        char line[240]{};
        std::snprintf(line, sizeof(line),
            "Infinite Stamina: local full-lock role=%s left events=%llu writes=%llu failures=%llu",
            f.role_id.data(), f.calls, f.writes, f.failures);
        LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, line);
    }
    c.full_lock = {};
}

void BindFullLock(Context& c, bool active, const LiveObject& pawn,
                  const LiveObject& state, std::uint64_t now) {
    auto& f = c.full_lock;
    if (!active) { ResetFullLock(c); return; }
    if (!SameLiveObject(f.pawn, pawn) || !SameLiveObject(f.state, state) ||
        f.display_index != c.flight.display_index) {
        ResetFullLock(c);
        f.pawn = pawn; f.state = state;
        f.current = c.state_bindings.strength_current;
        f.maximum = c.state_bindings.strength_max;
        f.display = c.pawn_bindings.display_id;
        f.display_index = c.flight.display_index;
        std::snprintf(f.role_id.data(), f.role_id.size(), "%s", c.flight.character_id.c_str());
    }
    if (now < f.next_lookup) return;
    f.next_lookup = now + 3000;
    if (IsLiveObject(c, f.notify_current) && IsLiveObject(c, f.notify_max)) return;
    const bool was_current = f.notify_current.handle.id != 0, was_max = f.notify_max.handle.id != 0;
    f.notify_current = StrengthNotification(c, state.object_class, "OnRep_StrengthCurrent");
    f.notify_max = StrengthNotification(c, state.object_class, "OnRep_StrengthMax");
    if (f.logged && was_current == (f.notify_current.handle.id != 0) &&
        was_max == (f.notify_max.handle.id != 0)) return;
    f.logged = true;
    char line[200]{};
    std::snprintf(line, sizeof(line),
        "Infinite Stamina: local full-lock role=%s binding current=%d max=%d subscribed=%d",
        f.role_id.data(), f.notify_current.handle.id ? 1 : 0, f.notify_max.handle.id ? 1 : 0,
        c.full_lock_subscription.id ? 1 : 0);
    LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, line);
}

void ANOMALY_CALL OnFullStrengthEvent(void* user, Address object, Address function, void*) noexcept {
    if (!user) return;
    auto& c = *static_cast<Context*>(user);
    if (!c.running.load(std::memory_order_acquire) || c.stopping.load(std::memory_order_acquire)) return;
    if (c.full_lock_event_busy.exchange(true, std::memory_order_acq_rel)) return;
    struct EventBusyScope {
        std::atomic<bool>& busy;
        ~EventBusyScope() { busy.store(false, std::memory_order_release); }
    } busy_scope{c.full_lock_event_busy};
    auto& f = c.full_lock;
    // Constant-time rejection for unrelated events: no names, reflection or logs.
    if (!object || object != f.state.address || !function ||
        (function != f.notify_current.address && function != f.notify_max.address)) return;
    try {
        const auto& notification = function == f.notify_current.address ? f.notify_current : f.notify_max;
        if (!f.current || !f.maximum || f.current == f.maximum || !f.display ||
            !IsLiveObject(c, f.state) || !IsLiveObject(c, f.pawn) ||
            !IsLiveObject(c, notification)) return;
        // Do not touch the former role during the gap before the next Update.
        std::uint32_t id{};
        if (!Read(c, f.pawn.address + f.display, id) || id != f.display_index) return;
        // Re-check local-player ownership from the player service rather than invoking
        // K2_GetPawn from inside this ProcessEvent callback. Nested ProcessEvent calls can
        // be fragile while the game is changing control state.
        Handle current_pawn{};
        if (!c.player || !c.player->get_object_handles ||
            !Succeeded(c.player->get_object_handles(c.player->user, &current_pawn, nullptr)) ||
            current_pawn.id != f.pawn.handle.id ||
            current_pawn.generation != f.pawn.handle.generation) return;
        if (Pointer(c, f.pawn.address + c.pawn_bindings.player_state) != f.state.address) return;
        float current{}, maximum{}, readback{};
        if (!Read(c, object + f.current, current) || !Read(c, object + f.maximum, maximum) ||
            !std::isfinite(current) || !std::isfinite(maximum) || current < 0 || maximum <= 0) return;
        ++f.calls;
        if (current == maximum) return;
        const bool ok = Write(c, object + f.current, maximum) &&
                        Read(c, object + f.current, readback) && readback == maximum;
        if (ok) ++f.writes;
        else ++f.failures;
        // First hit and failure transitions only; no per-notification log flood.
        if (f.writes + f.failures == 1 || (!ok && f.failures == 1)) {
            char line[240]{};
            std::snprintf(line, sizeof(line),
                "Infinite Stamina: local full-lock role=%s notification before=%.3f target=%.3f after=%.3f confirmed=%d",
                f.role_id.data(), current, maximum, readback, ok ? 1 : 0);
            LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, line);
        }
    } catch (...) { ++f.failures; }
}
