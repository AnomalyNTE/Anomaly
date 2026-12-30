// Included in namespace infinite_stamina. Only the fields already supported by
// the 1.5.0 profile are maintained. Caches store type metadata, never a
// substitute for live ownership validation.
std::int32_t CachedProp(Context& c, Address cls, std::string_view key,
                        std::string_view kind, std::int32_t bytes, std::uint64_t now) {
    if (!cls) return 0;
    FieldMemo* target{};
    for (auto& e : c.field_cache) {
        if (e.cls == cls && e.name == key) {
            if (e.offset || now < e.retry) return e.offset;
            target = &e;
            break;
        }
        if (!target && !e.cls) target = &e;
    }
    if (!target) target = &c.field_cache[c.field_next++ % c.field_cache.size()];
    // The names passed to this helper are all compile-time literals.
    const auto off = PropInChain(c, cls, key, kind, bytes);
    *target = {cls, key, off, now + 5000};
    return off;
}

enum class OwnerState { Same, Replaced, Unavailable };

OwnerState Recheck(const Context& c, const LiveObject& obj) noexcept {
    if (!obj.handle.id || !c.objects || !c.objects->snapshot_at) return OwnerState::Unavailable;
    const auto index = ANOMALY_UE5_OBJECT_HANDLE_INDEX(obj.handle);
    AnomalyUe5ObjectSnapshotV1 current{sizeof(current)};
    auto result = c.objects->snapshot_at(c.objects->user, index, &current);
    if (result.code == ANOMALY_STATUS_V1_NOT_FOUND) return OwnerState::Replaced;
    if (!Succeeded(result) || !current.handle.id) return OwnerState::Unavailable;
    if (current.handle.id != obj.handle.id || current.handle.generation != obj.handle.generation)
        return OwnerState::Replaced;
    Address cls{};
    std::int32_t live_index{};
    std::uint32_t name{};
    if (!Read(c, obj.address + c.layout.object_index, live_index) ||
        !Read(c, obj.address + c.layout.object_class, cls) ||
        !Read(c, obj.address + c.layout.object_name, name)) return OwnerState::Unavailable;
    return cls == obj.object_class && live_index >= 0 &&
        static_cast<std::uint32_t>(live_index) == index && name == current.name_id ?
        OwnerState::Same : OwnerState::Replaced;
}

bool RestoreOne(Context& c, EfficiencyEntry& e) noexcept {
    if (!e.owns_base && !e.owns_current) return true;
    const auto status = Recheck(c, e.owner);
    if (status == OwnerState::Replaced) return true;
    if (status != OwnerState::Same) return false;
    auto restore = [&](std::int32_t offset, float original, bool& owned) {
        if (!owned) return;
        float value{};
        const Address dest = e.attr_address + offset;
        if (!Read(c, dest, value) || !std::isfinite(value)) return;
        // A later change by the game or another plugin takes precedence.
        if (value != 0.f) { owned = false; return; }
        if (Write(c, dest, original) && Read(c, dest, value) && value == original) {
            ++c.restores;
            owned = false;
        } else ++c.write_failures;
    };
    restore(e.base_offset, e.original_base, e.owns_base);
    restore(e.current_offset, e.original_current, e.owns_current);
    return !e.owns_base && !e.owns_current;
}

void SweepInactive(Context& c) noexcept {
    int used = 0;
    for (int i = 0; i < c.eff_count; ++i) {
        auto& e = c.eff_entries[i];
        if (!e.active && RestoreOne(c, e)) continue;
        if (used != i) c.eff_entries[used] = e;
        ++used;
    }
    c.eff_count = used;
    if (used < static_cast<int>(c.eff_entries.size())) c.full_reported = false;
}

bool RestoreEfficiency(Context& c) noexcept {
    for (int i = 0; i < c.eff_count; ++i) c.eff_entries[i].active = false;
    SweepInactive(c);
    c.eff_pawn = {};
    c.eff_state = {};
    c.next_attributes = 0;
    return c.eff_count == 0;
}

void AddEffAttr(Context& c, Address attr, std::uint64_t now) {
    if (!attr) return;
    const LiveObject owner = CaptureLiveObject(c, attr);
    if (!owner.handle.id) return;
    for (int i = 0; i < c.eff_count; ++i) {
        auto& e = c.eff_entries[i];
        if (SameLiveObject(e.owner, owner)) { e.active = true; return; }
    }
    const auto off = CachedProp(c, owner.object_class, "StrengthUseEfficiency", "StructProperty",
        static_cast<std::int32_t>(c.layout.attribute_data_size), now);
    if (!off) return;
    const auto base = static_cast<std::int32_t>(c.layout.attribute_base_value);
    const auto cur = static_cast<std::int32_t>(c.layout.attribute_current_value);
    if (base == cur || base < 0 || cur < 0 ||
        static_cast<std::size_t>(base) + sizeof(float) > c.layout.attribute_data_size ||
        static_cast<std::size_t>(cur) + sizeof(float) > c.layout.attribute_data_size) return;
    if (c.eff_count >= static_cast<int>(c.eff_entries.size())) {
        if (!c.full_reported) LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_WARNING,
            "Infinite Stamina: pending originals retained; attribute capacity reached");
        c.full_reported = true;
        return;
    }
    c.eff_entries[c.eff_count++] = {owner, attr + off, base, cur, 0.f, 0.f, false, false, true};
}

void ResolveEfficiency(Context& c, Address pawn, Address state, std::uint64_t now) {
    ++c.discovery_count;
    for (int i = 0; i < c.eff_count; ++i) c.eff_entries[i].active = false;
    constexpr std::array<std::string_view,5> keys{
        "AbilityAttributeSet", "CharacterAttribute", "DefaultMovementAttributeSet",
        "FirstJumpMovementAttributeSet", "SecondJumpMovementAttributeSet"};
    Address visited[4]{};
    unsigned used = 0;
    auto get = [&](Address obj, Address cls, std::string_view name) {
        const auto off = CachedProp(c, cls, name, "ObjectProperty", sizeof(Address), now);
        return off ? Pointer(c, obj + off) : Address{};
    };
    for (const Address obj : {pawn, state}) {
        if (!obj) continue;
        const Address cls = Pointer(c, obj + c.layout.object_class);
        if (!cls) continue;
        for (auto name : keys) AddEffAttr(c, get(obj, cls, name), now);
        for (auto key : {"HTAbilitySystemComponent", "AbilitySystemComponent"}) {
            const Address asc = get(obj, cls, key);
            if (!asc) continue;
            bool seen = false;
            for (unsigned j = 0; j < used; ++j) if (visited[j] == asc) seen = true;
            if (seen || used >= 4) continue;
            visited[used++] = asc;
            const Address type = Pointer(c, asc + c.layout.object_class);
            if (!type) continue;
            AddEffAttr(c, get(asc, type, "AbilityAttributeSet"), now);
            const auto off = CachedProp(c, type, "SpawnedAttributes", "ArrayProperty", 16, now);
            if (!off) continue;
            std::int32_t count{};
            const Address data = Pointer(c, asc + off);
            if (!data || !Read(c, asc + off + c.layout.array_num, count) ||
                count <= 0 || count > 64) continue;
            for (int j = 0; j < count; ++j) {
                const auto item = Pointer(c, data + j * sizeof(Address));
                AddEffAttr(c, item, now);
            }
        }
    }
    SweepInactive(c);
}

void LockEfficiency(Context& c, const LiveObject& pawn, const LiveObject& state) {
    const auto now = NowMs();
    if (now >= c.next_attributes) {
        // During Heiyu's transformation, an attribute set can appear after
        // possession. A known base set must not suppress later discovery.
        c.next_attributes = now + (c.flight.heiyu ? 70 : 280);
        ResolveEfficiency(c, pawn.address, state.address, now);
    }
    int active = 0;
    for (int i = 0; i < c.eff_count; ++i) {
        auto& e = c.eff_entries[i];
        if (!e.active) continue;
        const auto status = Recheck(c, e.owner);
        if (status != OwnerState::Same) {
            if (status == OwnerState::Replaced) {
                e.active = false;
                e.owns_base = e.owns_current = false;
                c.next_attributes = 0;
            }
            continue;
        }
        ++active;
        auto maintain = [&](std::int32_t offset, float& original, bool& owned) {
            float value{};
            const auto dest = e.attr_address + offset;
            if (!Read(c, dest, value) || !std::isfinite(value) || value == 0.f) return;
            if (!Write(c, dest, 0.f)) { ++c.write_failures; return; }
            original = value;
            owned = true;
            if (!Read(c, dest, value) || value != 0.f) ++c.write_failures;
            else ++c.value_writes;
        };
        maintain(e.base_offset, e.original_base, e.owns_base);
        maintain(e.current_offset, e.original_current, e.owns_current);
    }
    if (active && !c.eff_found_logged) {
        LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, "Infinite Stamina: movement attributes bound");
        c.eff_found_logged = true;
    }
    if (!active && !c.eff_missing_logged) {
        LogMessage(c, ANOMALY_CORE_LOG_LEVEL_V1_INFO, "Infinite Stamina: awaiting movement attributes");
        c.eff_missing_logged = true;
    }
}
