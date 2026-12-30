// The validated controlled-character branch calls SampleStamina. Use values already obtained by
// Refill. A low pre-sample measures a deficit, not its cause or gross cost.
void StaminaGap(Context& c) noexcept {
    auto& n = c.meter;
    if (n.pending) {
        n.pending = false;
        ++n.gaps;
    }
}

void EndStamina(Context& c, const char* reason) noexcept {
    auto& n = c.meter;
    if (!n.samples) return;
    StaminaGap(c);
    // Do not print 0 for an unavailable read: empty stamina is a real 0.
    char before[48] = "na", after[48] = "na", next[48] = "na", line[600]{};
    if (n.below) std::snprintf(before, sizeof(before), "%.3f", n.first_before);
    if (n.first_read) std::snprintf(after, sizeof(after), "%.3f", n.first_after);
    if (n.first_paired) std::snprintf(next, sizeof(next), "%.3f", n.first_next);
    std::snprintf(line, sizeof(line),
        "Infinite Stamina: Local stamina %s %s samples=%llu min=%.3f max=%.3f last=%.3f "
        "below=%llu confirmed=%llu unconfirmed=%llu next_full=%llu next_below=%llu "
        "gaps=%llu first_before=%s after=%s next_before=%s",
        c.flight.character_id.c_str(), reason, n.samples, n.minimum, n.cap, n.last, n.below, n.confirmed, n.below - n.confirmed,
        n.next_full, n.next_below, n.gaps, before, after, next);
    LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, line);
    n = {};
}

void SampleStamina(Context& c, float before, float maximum, bool spent, bool readable,
                 float after, bool confirmed, std::uint64_t now) noexcept {
    auto& n = c.meter;
    if (n.samples && maximum != n.cap) EndStamina(c, "cap_changed");
    // Pair only the very next comparable pre-sample after a confirmed readback.
    // Resolve the pending pair before closing a window on a clock boundary.
    if (n.pending) {
        if (now < n.pending_ms || now - n.pending_ms > 250) {
            StaminaGap(c);
        } else {
            if (spent) ++n.next_below;
            else ++n.next_full;
            if (n.below == 1) {
                n.first_paired = true;
                n.first_next = before;
            }
            n.pending = false;
        }
    }
    if (n.samples && now >= n.until) EndStamina(c, "window");
    if (!n.samples) {
        n.until = now + 3000;
        n.minimum = before;
        n.cap = maximum;
    }
    ++n.samples;
    if (before < n.minimum) n.minimum = before;
    n.last = before;
    if (!spent) return;
    if (++n.below == 1) {
        n.first_before = before;
        n.first_read = readable;
        n.first_after = after;
    }
    if (confirmed) {
        ++n.confirmed;
        n.pending = true;
        n.pending_ms = now;
    }
}
