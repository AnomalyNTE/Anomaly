#pragma once
// Included inside CreativeMode's private namespace. Runs on Game only.
namespace inspection {
using Json = nlohmann::json;
using namespace anomaly::plugins::selection;

inline bool ContainsAsciiICase(std::string_view haystack, std::string_view needle) {
    if (needle.empty()) return true;
    if (needle.size() > haystack.size()) return false;
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            auto a = static_cast<unsigned char>(haystack[i + j]);
            auto b = static_cast<unsigned char>(needle[j]);
            if (a >= 'A' && a <= 'Z') a = static_cast<unsigned char>(a - 'A' + 'a');
            if (b >= 'A' && b <= 'Z') b = static_cast<unsigned char>(b - 'A' + 'a');
            if (a != b) { match = false; break; }
        }
        if (match) return true;
    }
    return false;
}

void PruneStateForGeneration(Context& c, Engine& e) {
    const auto gen = e.ObjectsGeneration();
    if (c.inspector_method_gen != gen) {
        c.inspector_method_gen = gen;
        c.inspector_method_cache.clear();
        c.inspector_field_backups.clear();
        c.inspector_pinned.clear();
        c.inspector_hooks.clear();
        c.inspector_hook_log.clear();
        c.inspector_hook_fn_cache.clear();
        c.inspector_seen_names.clear();
        c.inspector_enum_cache.clear();
        c.inspector_hook_has_fn_rules = false;
    }
}

void RememberName(Context& c, const std::string& text, NativeName value) {
    if (text.empty() || text == "None" || (value[0] == 0 && value[1] == 0)) return;
    if (c.inspector_seen_names.size() >= 2048 && !c.inspector_seen_names.contains(text))
        c.inspector_seen_names.clear();
    c.inspector_seen_names[text] = value;
}

std::string TrimAscii(std::string_view sv) {
    std::size_t a = 0, b = sv.size();
    while (a < b && (sv[a] == ' ' || sv[a] == '\t' || sv[a] == '\r' || sv[a] == '\n')) ++a;
    while (b > a && (sv[b - 1] == ' ' || sv[b - 1] == '\t' || sv[b - 1] == '\r' || sv[b - 1] == '\n')) --b;
    return std::string(sv.substr(a, b - a));
}

bool ResolveFName(Context& c, Engine& e, std::string_view raw, NativeName& out) {
    out = {};
    const auto s = TrimAscii(raw);
    if (s.empty() || s == "None") return true;
    if (const auto it = c.inspector_seen_names.find(s); it != c.inspector_seen_names.end()) {
        out = it->second;
        return true;
    }
    if (const auto conv = e.ConvertStringToName(s)) {
        out = *conv;
        RememberName(c, s, out);
        return true;
    }
    if (const auto found = e.FindNameId(s)) {
        out = *found;
        RememberName(c, s, out);
        return true;
    }
    const auto us = s.rfind('_');
    if (us != std::string::npos && us > 0 && us + 1 < s.size()) {
        bool all_digits = true;
        for (std::size_t i = us + 1; i < s.size(); ++i) {
            if (s[i] < '0' || s[i] > '9') { all_digits = false; break; }
        }
        if (all_digits) {
            try {
                const auto num = std::stoull(s.substr(us + 1));
                if (num < std::numeric_limits<std::uint32_t>::max()) {
                    const auto base = s.substr(0, us);
                    if (const auto found = e.FindNameId(base)) {
                        out = {(*found)[0], static_cast<std::uint32_t>(num + 1)};
                        RememberName(c, s, out);
                        return true;
                    }
                }
            } catch (...) {}
        }
    }
    return false;
}

Address ResolveWeakPtr(Engine& e, std::int32_t index, std::int32_t serial) {
    if (index < 0 || serial <= 0) return 0;
    std::uint32_t actual_serial{};
    Address obj{};
    try { obj = e.ObjectAt(static_cast<std::uint32_t>(index), actual_serial); } catch (...) { return 0; }
    if (!obj || actual_serial != static_cast<std::uint32_t>(serial)) return 0;
    try {
        return e.Member<std::int32_t>(obj, "object.internalIndex") == index ? obj : 0;
    } catch (...) { return 0; }
}

std::string FormatSoftPath(Engine& e, Address value, const SoftAssetReference& sr, Context* ctx = nullptr) {
    std::string pkg, asset, sub;
    if (sr.path.asset.package[0] || sr.path.asset.package[1]) {
        try {
            pkg = e.FormatName(sr.path.asset.package);
            if (ctx) RememberName(*ctx, pkg, sr.path.asset.package);
        } catch (...) {}
    }
    if (sr.path.asset.asset[0] || sr.path.asset.asset[1]) {
        try {
            asset = e.FormatName(sr.path.asset.asset);
            if (ctx) RememberName(*ctx, asset, sr.path.asset.asset);
        } catch (...) {}
    }
    if (sr.path.subpath.count > 0 && sr.path.subpath.data) {
        if (const auto s = e.ReadFString(value + offsetof(SoftAssetReference, path) + offsetof(SoftAssetPath, subpath)))
            sub = *s;
    }
    std::string out = (pkg == "None") ? std::string{} : pkg;
    if (!asset.empty() && asset != "None") {
        if (!out.empty()) out += '.';
        out += asset;
    }
    if (!sub.empty()) {
        if (!out.empty()) out += ':';
        out += sub;
    }
    return out;
}

const std::vector<std::pair<std::int64_t, std::string>>* GetEnumEntries(
    Context* ctx, Engine& e, Address uenum, std::vector<std::pair<std::int64_t, std::string>>& scratch) {
    if (!uenum || !e.HasOffset("enum.names") || !e.HasOffset("enum.entryStride") || !e.HasOffset("enum.entryValueOffset"))
        return nullptr;
    try {
        if (ctx) {
            if (const auto it = ctx->inspector_enum_cache.find(uenum); it != ctx->inspector_enum_cache.end())
                return &it->second;
        }
        scratch.clear();
        const auto arr = e.Member<NativeArray>(uenum, "enum.names");
        const auto stride = e.Offset("enum.entryStride");
        const auto val_off = e.Offset("enum.entryValueOffset");
        if (arr.data && arr.count > 0 && arr.count <= arr.capacity && arr.count <= 512 &&
            stride >= 16 && val_off + sizeof(std::int64_t) <= stride) {
            scratch.reserve(static_cast<std::size_t>(arr.count));
            for (int i = 0; i < arr.count; ++i) {
                const auto entry_addr = arr.data + static_cast<std::size_t>(i) * stride;
                const auto n = e.Read<NativeName>(entry_addr);
                const auto ev = e.Read<std::int64_t>(entry_addr + val_off);
                auto name = e.FormatName(n);
                if (const auto sep = name.rfind("::"); sep != std::string::npos) name = name.substr(sep + 2);
                scratch.emplace_back(ev, std::move(name));
            }
        }
        if (ctx) {
            if (ctx->inspector_enum_cache.size() >= 256) ctx->inspector_enum_cache.clear();
            return &ctx->inspector_enum_cache.emplace(uenum, std::move(scratch)).first->second;
        }
        return &scratch;
    } catch (...) { return nullptr; }
}

std::string LookupEnumName(Context* ctx, Engine& e, Address uenum, std::int64_t val) {
    std::vector<std::pair<std::int64_t, std::string>> scratch;
    const auto* entries = GetEnumEntries(ctx, e, uenum, scratch);
    if (!entries) return {};
    for (const auto& [ev, name] : *entries) {
        if (ev == val && !name.empty()) return name;
    }
    return {};
}

bool IsSubclassOf(Engine& e, Address cls, Address target_cls) {
    if (!cls || !target_cls) return false;
    std::unordered_set<Address> seen;
    for (auto cur = cls; cur && seen.size() < 64 && seen.insert(cur).second;) {
        if (cur == target_cls) return true;
        try { cur = e.Member<Address>(cur, "struct.super"); } catch (...) { break; }
    }
    return false;
}

bool CheckObjectAssignCompatible(Engine& e, Address field, std::string_view kind, Address candidate) {
    if (!candidate) return true;
    try {
        if (kind == "ClassProperty") {
            if (!e.IsA(candidate, "Class")) return false;
            if (e.HasOffset("classProp.metaClass")) {
                const auto meta_cls = e.Member<Address>(field, "classProp.metaClass");
                if (meta_cls && !IsSubclassOf(e, candidate, meta_cls)) return false;
            }
            return true;
        }
        if (kind == "ObjectProperty" || kind == "WeakObjectProperty") {
            if (e.HasOffset("objectProp.class")) {
                const auto prop_cls = e.Member<Address>(field, "objectProp.class");
                if (prop_cls && !IsSubclassOf(e, e.Class(candidate), prop_cls)) return false;
            }
            return true;
        }
    } catch (...) { return false; }
    return true;
}

bool WriteEngineFString(Engine& e, Address dst_addr, std::string_view new_utf8) {
    if (!dst_addr) return false;
    const auto alloc = e.AllocEngineFString(new_utf8);
    if (!alloc) return false;
    NativeArray old_arr{};
    try { old_arr = e.Read<NativeArray>(dst_addr); } catch (...) {
        if (alloc->data && e.FreeFn()) FreeNativeMemory(e.FreeFn(), alloc->data);
        return false;
    }
    if (!WriteNativeBytes(dst_addr, &*alloc, sizeof(NativeArray))) {
        if (alloc->data && e.FreeFn()) FreeNativeMemory(e.FreeFn(), alloc->data);
        return false;
    }
    if (old_arr.data && old_arr.data != alloc->data && e.FreeFn())
        FreeNativeMemory(e.FreeFn(), old_arr.data);
    return true;
}

std::string FormatEnumDisplay(Context* ctx, Engine& e, Address uenum, std::int64_t val) {
    const auto ename = LookupEnumName(ctx, e, uenum, val);
    return ename.empty() ? std::to_string(val) : (std::to_string(val) + " (" + ename + ")");
}

struct SparseHeader {
    Address data{};
    std::int32_t num{}, max{}, num_free{}, flags_num{}, flags_max{};
    Address flags_data{};
};

bool ReadSparseContainer(Engine& e, Address addr, SparseHeader& hdr, std::vector<std::uint32_t>* flags_out) {
    hdr = {};
    if (!addr || !e.HasOffset("sparse.data") || !e.HasOffset("sparse.num") || !e.HasOffset("sparse.max") ||
        !e.HasOffset("sparse.numFree") || !e.HasOffset("sparse.inlineFlags") || !e.HasOffset("sparse.flagsData") ||
        !e.HasOffset("sparse.flagsNum") || !e.HasOffset("sparse.flagsMax")) return false;
    try {
        hdr.data = e.Member<Address>(addr, "sparse.data");
        hdr.num = e.Member<std::int32_t>(addr, "sparse.num");
        hdr.max = e.Member<std::int32_t>(addr, "sparse.max");
        hdr.num_free = e.Member<std::int32_t>(addr, "sparse.numFree");
        hdr.flags_data = e.Member<Address>(addr, "sparse.flagsData");
        hdr.flags_num = e.Member<std::int32_t>(addr, "sparse.flagsNum");
        hdr.flags_max = e.Member<std::int32_t>(addr, "sparse.flagsMax");
    } catch (...) { return false; }
    if (hdr.num < 0 || hdr.num_free < 0 || hdr.num_free > hdr.num || hdr.num > hdr.max || hdr.max > 1000000)
        return false;
    if (hdr.num > 0 && !hdr.data) return false;
    if (!flags_out) return true;
    flags_out->clear();
    if (hdr.num == 0) return true;
    if (hdr.flags_num < hdr.num || hdr.flags_max < hdr.flags_num || hdr.flags_num > 1000000) return false;
    const auto capped_num = std::min<std::int32_t>(hdr.num, 65536);
    const auto word_count = static_cast<std::size_t>((capped_num + 31) / 32);
    flags_out->resize(word_count);
    try {
        if (hdr.flags_data != 0) {
            for (std::size_t w = 0; w < word_count; ++w)
                (*flags_out)[w] = e.Read<std::uint32_t>(hdr.flags_data + w * sizeof(std::uint32_t));
        } else {
            if (word_count > 4) return false;
            const auto base = addr + e.Offset("sparse.inlineFlags");
            for (std::size_t w = 0; w < word_count; ++w)
                (*flags_out)[w] = e.Read<std::uint32_t>(base + w * sizeof(std::uint32_t));
        }
    } catch (...) { return false; }
    return true;
}

bool ValidateMapLayout(Engine& e, Address field, Address& key_prop, Address& val_prop,
                       int& key_size, int& val_size, int& val_off, int& stride) {
    if (!field || !e.HasOffset("map.keyProp") || !e.HasOffset("map.valueProp") ||
        !e.HasOffset("map.layoutValueOffset") || !e.HasOffset("map.layoutHashNextOffset") ||
        !e.HasOffset("map.layoutHashIndexOffset") || !e.HasOffset("map.layoutSize")) return false;
    try {
        key_prop = e.Member<Address>(field, "map.keyProp");
        val_prop = e.Member<Address>(field, "map.valueProp");
        if (!key_prop || !val_prop) return false;
        key_size = e.Member<int>(key_prop, "property.size");
        val_size = e.Member<int>(val_prop, "property.size");
        val_off = e.Member<int>(field, "map.layoutValueOffset");
        const auto hash_next = e.Member<int>(field, "map.layoutHashNextOffset");
        const auto hash_idx = e.Member<int>(field, "map.layoutHashIndexOffset");
        stride = e.Member<int>(field, "map.layoutSize");
        return key_size > 0 && val_size > 0 && key_size <= 65536 && val_size <= 65536 &&
               val_off >= key_size && hash_next >= val_off + val_size &&
               hash_idx == hash_next + 4 && stride >= hash_idx + 4 && stride <= 65536;
    } catch (...) { return false; }
}

bool ValidateSetLayout(Engine& e, Address field, Address& elem_prop, int& elem_size, int& stride) {
    if (!field || !e.HasOffset("set.elementProp") || !e.HasOffset("set.layoutHashNextOffset") ||
        !e.HasOffset("set.layoutHashIndexOffset") || !e.HasOffset("set.layoutSize")) return false;
    try {
        elem_prop = e.Member<Address>(field, "set.elementProp");
        if (!elem_prop) return false;
        elem_size = e.Member<int>(elem_prop, "property.size");
        const auto hash_next = e.Member<int>(field, "set.layoutHashNextOffset");
        const auto hash_idx = e.Member<int>(field, "set.layoutHashIndexOffset");
        stride = e.Member<int>(field, "set.layoutSize");
        return elem_size > 0 && elem_size <= 65536 && hash_next >= elem_size &&
               hash_idx == hash_next + 4 && stride >= hash_idx + 4 && stride <= 65536;
    } catch (...) { return false; }
}

std::string DescribePropType(Engine& e, Address prop) {
    if (!prop) return {};
    try {
        const auto fc = e.Member<Address>(prop, "field.class");
        const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
        if (kind == "StructProperty") {
            const auto st = e.Member<Address>(prop, "property.struct");
            if (st) return e.Name(st);
        }
        return kind;
    } catch (...) { return {}; }
}

std::uint64_t PinObjectToken(Context& c, Engine& e, Address obj, std::string label) {
    PruneStateForGeneration(c, e);
    if (!obj) return 0;
    Handle h{};
    try { h = e.Pin(obj); } catch (...) { return 0; }
    if (!h.id) return 0;
    for (auto& p : c.inspector_pinned) {
        if (p.handle.id == h.id && p.handle.generation == h.generation) {
            if (!label.empty()) p.label = std::move(label);
            return p.token;
        }
    }
    if (++c.inspector_next_token == 0) c.inspector_next_token = 1;
    if (c.inspector_pinned.size() >= MaxPinnedObjects) c.inspector_pinned.erase(c.inspector_pinned.begin());
    c.inspector_pinned.push_back({c.inspector_next_token, h, std::move(label)});
    return c.inspector_next_token;
}

Address ResolveToken(Context& c, Engine& e, std::uint64_t token, std::string* label = nullptr) {
    PruneStateForGeneration(c, e);
    if (!token) return 0;
    for (const auto& p : c.inspector_pinned) {
        if (p.token == token) {
            if (label) *label = p.label;
            return e.Resolve(p.handle);
        }
    }
    return 0;
}

enum class ContainerKind : std::uint8_t { none, array, map, set, fixed_array };

struct TargetSlice {
    Address base{};
    Address struct_type{};
    Address owner_object{};
    int owner_offset{}; // >= 0 when addressable relative to owner_object, < 0 for heap container element structs
    bool is_struct{};
    bool is_array{};
    Address array_prop{};
    Address array_addr{};
    std::string name, type, full_path;
    ContainerKind container_kind{ContainerKind::none};
    int fixed_dim{};
};

bool IsEditableScalarLabel(std::string_view label) {
    return label == "BoolProperty" || label == "IntProperty" || label == "ByteProperty" ||
           label == "FloatProperty" || label == "DoubleProperty" ||
           label == "Vector" || label == "Rotator" || label == "LinearColor";
}

bool ReadPropertyValue(Engine& e, Address field, Address value, int size, std::string_view kind,
                       std::vector<Address>* components, Address component_owner,
                       bool editable_owner, std::string& label, Json& data, std::string& meta,
                       Context* ctx = nullptr) {
    label = std::string(kind);
    meta.clear();
    if (kind == "BoolProperty") {
        const auto byte = e.Member<std::uint8_t>(field, "bool.byteOffset");
        const auto mask = e.Member<std::uint8_t>(field, "bool.fieldMask");
        if (byte >= size || !mask) return false;
        data = (e.Read<std::uint8_t>(value + byte) & mask) != 0;
        if (editable_owner) meta = "edit";
        return true;
    }
    if (kind == "FloatProperty" && size == sizeof(float)) {
        data = e.Read<float>(value);
        if (editable_owner) meta = "edit";
        return true;
    }
    if (kind == "DoubleProperty" && size == sizeof(double)) {
        data = e.Read<double>(value);
        if (editable_owner) meta = "edit";
        return true;
    }
    if (kind == "IntProperty" && size == sizeof(int)) {
        data = e.Read<int>(value);
        if (editable_owner) meta = "edit";
        return true;
    }
    if (kind == "ByteProperty" && size == 1) {
        const auto v = e.Read<std::uint8_t>(value);
        Address uenum{};
        if (e.HasOffset("byte.enum")) { try { uenum = e.Member<Address>(field, "byte.enum"); } catch (...) {} }
        if (uenum) {
            const auto ename = LookupEnumName(ctx, e, uenum, v);
            if (!ename.empty()) data = std::to_string(static_cast<unsigned>(v)) + " (" + ename + ")";
            else data = v;
        } else {
            data = v;
        }
        if (editable_owner) meta = "edit";
        return true;
    }
    if (kind == "Int8Property" && size == 1) { data = e.Read<std::int8_t>(value); if (editable_owner) meta = "edit"; return true; }
    if (kind == "Int16Property" && size == 2) { data = e.Read<std::int16_t>(value); if (editable_owner) meta = "edit"; return true; }
    if (kind == "UInt16Property" && size == 2) { data = e.Read<std::uint16_t>(value); if (editable_owner) meta = "edit"; return true; }
    if (kind == "UInt32Property" && size == 4) { data = e.Read<std::uint32_t>(value); if (editable_owner) meta = "edit"; return true; }
    if (kind == "Int64Property" && size == 8) { data = e.Read<std::int64_t>(value); if (editable_owner) meta = "edit"; return true; }
    if (kind == "UInt64Property" && size == 8) { data = e.Read<std::uint64_t>(value); if (editable_owner) meta = "edit"; return true; }
    if (kind == "EnumProperty") {
        std::uint64_t raw_val{};
        if (size == 1) raw_val = e.Read<std::uint8_t>(value);
        else if (size == 2) raw_val = e.Read<std::uint16_t>(value);
        else if (size == 4) raw_val = e.Read<std::uint32_t>(value);
        else if (size == 8) raw_val = e.Read<std::uint64_t>(value);
        else return false;
        Address uenum{};
        if (e.HasOffset("enumProp.enum")) { try { uenum = e.Member<Address>(field, "enumProp.enum"); } catch (...) {} }
        const auto ename = LookupEnumName(ctx, e, uenum, static_cast<std::int64_t>(raw_val));
        if (!ename.empty()) data = std::to_string(raw_val) + " (" + ename + ")";
        else data = raw_val;
        if (editable_owner) meta = "edit";
        return true;
    }
    if (kind == "NameProperty" && size == sizeof(NativeName)) {
        const auto n = e.Read<NativeName>(value);
        const auto s = e.FormatName(n);
        if (ctx) RememberName(*ctx, s, n);
        data = s;
        if (editable_owner) meta = "edit";
        return true;
    }
    if (kind == "StrProperty" && size == sizeof(NativeArray)) {
        const auto str = e.ReadFString(value);
        if (!str) return false;
        data = *str;
        if (editable_owner) meta = "edit";
        return true;
    }
    if (kind == "TextProperty" && size >= 16) {
        const auto txt = e.ReadFText(value);
        if (!txt) return false;
        data = *txt;
        return true;
    }
    if (kind == "ArrayProperty" && size == sizeof(NativeArray)) {
        const auto arr = e.Read<NativeArray>(value);
        if (arr.count < 0 || arr.count > arr.capacity || (arr.count > 0 && !arr.data)) return false;
        data = "[" + std::to_string(arr.count) + "]";
        if (e.HasOffset("array.inner")) {
            try {
                if (e.Member<Address>(field, "array.inner")) meta = "array";
            } catch (...) {}
        }
        return true;
    }
    if (kind == "MapProperty" && size >= 80) {
        SparseHeader hdr;
        if (!ReadSparseContainer(e, value, hdr, nullptr)) return false;
        const auto live = hdr.num - hdr.num_free;
        data = "{" + std::to_string(live) + "}";
        Address kp{}, vp{}; int ks{}, vs{}, vo{}, st{};
        if (ValidateMapLayout(e, field, kp, vp, ks, vs, vo, st)) meta = "map";
        return true;
    }
    if (kind == "SetProperty" && size >= 80) {
        SparseHeader hdr;
        if (!ReadSparseContainer(e, value, hdr, nullptr)) return false;
        const auto live = hdr.num - hdr.num_free;
        data = "{" + std::to_string(live) + "}";
        Address ep{}; int es{}, st{};
        if (ValidateSetLayout(e, field, ep, es, st)) meta = "set";
        return true;
    }
    if (kind == "WeakObjectProperty" && size == 8 && e.HasOffset("weak.index") && e.HasOffset("weak.serial")) {
        const auto idx = e.Read<std::int32_t>(value + e.Offset("weak.index"));
        const auto ser = e.Read<std::int32_t>(value + e.Offset("weak.serial"));
        if (idx < 0 || ser == 0) {
            data = "null";
            if (editable_owner) meta = "edit";
            return true;
        }
        if (const auto obj = ResolveWeakPtr(e, idx, ser)) {
            try { data = e.Name(obj); meta = "jump"; return true; } catch (...) {}
        }
        data = "stale";
        if (editable_owner) meta = "edit";
        return true;
    }
    if ((kind == "SoftObjectProperty" || kind == "SoftClassProperty") && size == static_cast<int>(sizeof(SoftAssetReference))) {
        const auto sr = e.Read<SoftAssetReference>(value);
        std::int32_t idx{}, ser{};
        std::memcpy(&idx, reinterpret_cast<const std::uint8_t*>(&sr.weak), 4);
        std::memcpy(&ser, reinterpret_cast<const std::uint8_t*>(&sr.weak) + 4, 4);
        const auto obj = ResolveWeakPtr(e, idx, ser);
        const auto spath = FormatSoftPath(e, value, sr, ctx);
        if (obj) {
            try {
                const auto oname = e.Name(obj);
                data = spath.empty() ? oname : (oname + " (" + spath + ")");
                meta = "jump";
                return true;
            } catch (...) {}
        }
        data = spath.empty() ? "null" : spath;
        return true;
    }
    if (kind == "StructProperty") {
        const auto structure = e.Member<Address>(field, "property.struct");
        if (!structure || e.Member<int>(structure, "struct.size") != size) return false;
        label = e.Name(structure);
        if ((label == "Vector" || label == "Rotator") && size == sizeof(Vector)) {
            data = e.Read<Vector>(value);
            if (editable_owner) meta = "edit";
            return true;
        }
        if (label == "LinearColor" && size == sizeof(std::array<float, 4>)) {
            data = e.Read<std::array<float, 4>>(value);
            if (editable_owner) meta = "edit";
            return true;
        }
        if (label == "Color" && size == 4) {
            const auto bgra = e.Read<std::array<std::uint8_t, 4>>(value);
            data = std::array<float, 4>{bgra[2] / 255.0f, bgra[1] / 255.0f, bgra[0] / 255.0f, bgra[3] / 255.0f};
            if (editable_owner) meta = "edit";
            return true;
        }
        if (label == "Vector2D" && (size == 16 || size == 8)) {
            if (size == 16) data = e.Read<std::array<double, 2>>(value);
            else {
                const auto f = e.Read<std::array<float, 2>>(value);
                data = std::array<double, 2>{f[0], f[1]};
            }
            if (editable_owner) meta = "edit";
            return true;
        }
        if ((label == "Quat" || label == "Vector4") && (size == 32 || size == 16)) {
            if (size == 32) data = e.Read<std::array<double, 4>>(value);
            else {
                const auto f = e.Read<std::array<float, 4>>(value);
                data = std::array<double, 4>{f[0], f[1], f[2], f[3]};
            }
            if (editable_owner) meta = "edit";
            return true;
        }
        if (label == "IntPoint" && size == 8) {
            data = e.Read<std::array<std::int32_t, 2>>(value);
            if (editable_owner) meta = "edit";
            return true;
        }
        if (label == "IntVector" && size == 12) {
            data = e.Read<std::array<std::int32_t, 3>>(value);
            if (editable_owner) meta = "edit";
            return true;
        }
        if (e.Member<Address>(structure, "struct.propertyLink")) {
            data = "{" + label + "}";
            meta = "struct";
            return true;
        }
        return false;
    }
    if ((kind == "ObjectProperty" || kind == "ClassProperty") && size == sizeof(Address)) {
        const auto ref = e.Read<Address>(value);
        if (!ref) {
            data = "null";
            if (editable_owner) meta = "edit";
            return true;
        }
        if (ref & (alignof(Address) - 1)) return false;
        try {
            if (!e.Resolve(e.Pin(ref))) return false;
            data = e.Name(ref);
            meta = "jump";
            if (components && component_owner && kind == "ObjectProperty" &&
                e.Member<Address>(ref, "object.outer") == component_owner && e.IsA(ref, "ActorComponent") &&
                std::find(components->begin(), components->end(), ref) == components->end())
                components->push_back(ref);
            return true;
        } catch (...) { return false; }
    }
    return false;
}

Json FieldsForStruct(Engine& e, Address base, Address struct_type, Address component_owner,
                     bool editable_owner, std::vector<Address>* components,
                     bool& truncated, bool* cycle = nullptr, bool references_only = false,
                     std::size_t max_rows = 0, Context* ctx = nullptr) {
    Json rows = Json::array();
    if (!base || !struct_type) return rows;
    const auto extent = e.Member<int>(struct_type, "struct.size");
    auto field = e.Member<Address>(struct_type, "struct.propertyLink");
    std::unordered_set<Address> seen;
    for (; field && seen.size() < 16384 && seen.insert(field).second; field = e.Member<Address>(field, "property.next")) {
        if (max_rows && rows.size() >= max_rows) break;
        const auto offset = e.Member<int>(field, "property.offset");
        const auto size = e.Member<int>(field, "property.size");
        const auto array_dim = e.Member<int>(field, "property.arrayDim");
        if (offset < 0 || size <= 0 || array_dim <= 0 || array_dim > 64 || offset > extent ||
            static_cast<std::int64_t>(size) * array_dim > extent - offset) continue;
        const auto fc = e.Member<Address>(field, "field.class");
        const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
        if (array_dim > 1) {
            if (!references_only) {
                const auto prop_name = e.ReadName(field + e.Offset("field.name"));
                rows.push_back(Json::array({prop_name, kind + "[" + std::to_string(array_dim) + "]",
                                            "[" + std::to_string(array_dim) + "]", "fixed"}));
            }
            continue;
        }
        if (references_only && kind != "ObjectProperty") continue;
        std::string label, meta;
        Json data;
        if (!ReadPropertyValue(e, field, base + offset, size, kind, components, component_owner,
                               editable_owner, label, data, meta, ctx)) continue;
        if (!references_only) {
            const auto prop_name = e.ReadName(field + e.Offset("field.name"));
            if (!meta.empty()) rows.push_back(Json::array({prop_name, label, std::move(data), std::move(meta)}));
            else rows.push_back(Json::array({prop_name, label, std::move(data)}));
        }
    }
    if (field && cycle && seen.contains(field)) *cycle = true;
    else if (!max_rows) truncated |= field != 0;
    return rows;
}

Json Fields(Engine& e, Address object, std::vector<Address>* components, bool& truncated,
            bool* cycle = nullptr, bool references_only = false, std::size_t max_rows = 0,
            Context* ctx = nullptr) {
    if (!object) return Json::array();
    return FieldsForStruct(e, object, e.Class(object), object, true, components, truncated, cycle, references_only, max_rows, ctx);
}

Json ReadArrayRows(Engine& e, Address array_prop, Address array_addr, std::size_t page,
                   std::size_t& out_page, std::size_t& out_pages, std::size_t& out_count, std::string& elem_type,
                   Context* ctx = nullptr) {
    out_page = 0; out_pages = 1; out_count = 0; elem_type.clear();
    Json rows = Json::array();
    if (!array_prop || !array_addr || !e.HasOffset("array.inner")) return rows;
    const auto inner = e.Member<Address>(array_prop, "array.inner");
    if (!inner) return rows;
    const auto elem_size = e.Member<int>(inner, "property.size");
    if (elem_size <= 0 || elem_size > 65536) return rows;
    const auto fc = e.Member<Address>(inner, "field.class");
    const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
    elem_type = DescribePropType(e, inner);
    if (elem_type.empty()) elem_type = kind;
    const auto arr = e.Read<NativeArray>(array_addr);
    if (arr.count <= 0 || !arr.data || arr.count > arr.capacity || arr.count > 1000000) return rows;
    out_count = static_cast<std::size_t>(arr.count);
    out_pages = std::max<std::size_t>(1, (out_count + ArrayPageSize - 1) / ArrayPageSize);
    out_page = std::min(page, out_pages - 1);
    const auto start = out_page * ArrayPageSize;
    const auto end = std::min(out_count, start + ArrayPageSize);
    for (std::size_t i = start; i < end; ++i) {
        const auto elem_addr = arr.data + i * static_cast<std::size_t>(elem_size);
        std::string label, meta;
        Json data;
        if (!ReadPropertyValue(e, inner, elem_addr, elem_size, kind, nullptr, 0, true, label, data, meta, ctx)) {
            if (kind == "ObjectProperty" || kind == "ClassProperty") {
                label = kind; data = "null"; meta.clear();
            } else continue;
        }
        elem_type = label;
        const std::string key = "[" + std::to_string(i) + "]";
        if (meta == "jump" || meta == "struct" || meta == "edit")
            rows.push_back(Json::array({key, label, std::move(data), "elem:" + std::to_string(i) + ":" + meta}));
        else
            rows.push_back(Json::array({key, label, std::move(data)}));
    }
    return rows;
}

Json ReadMapRows(Engine& e, Address map_prop, Address map_addr, std::size_t page,
                 std::size_t& out_page, std::size_t& out_pages, std::size_t& out_count, std::string& elem_type,
                 Context* ctx = nullptr) {
    out_page = 0; out_pages = 1; out_count = 0; elem_type.clear();
    Json rows = Json::array();
    Address key_prop{}, val_prop{};
    int key_size{}, val_size{}, val_off{}, stride{};
    if (!ValidateMapLayout(e, map_prop, key_prop, val_prop, key_size, val_size, val_off, stride)) return rows;
    const auto key_kind = e.ReadName(e.Member<Address>(key_prop, "field.class") + e.Offset("fieldClass.name"));
    const auto val_kind = e.ReadName(e.Member<Address>(val_prop, "field.class") + e.Offset("fieldClass.name"));
    std::string key_type = DescribePropType(e, key_prop);
    if (key_type.empty()) key_type = key_kind;
    std::string val_type = DescribePropType(e, val_prop);
    if (val_type.empty()) val_type = val_kind;
    elem_type = key_type + ", " + val_type;
    SparseHeader hdr;
    std::vector<std::uint32_t> flags;
    if (!ReadSparseContainer(e, map_addr, hdr, &flags) || hdr.num <= 0 || !hdr.data) return rows;
    const auto capped_num = std::min<std::int32_t>(hdr.num, 65536);
    std::vector<std::size_t> active_slots;
    active_slots.reserve(static_cast<std::size_t>(std::max(0, hdr.num - hdr.num_free)));
    for (std::int32_t s = 0; s < capped_num; ++s) {
        if ((flags[static_cast<std::size_t>(s) >> 5] & (1u << (s & 31))) != 0)
            active_slots.push_back(static_cast<std::size_t>(s));
    }
    out_count = active_slots.size();
    out_pages = std::max<std::size_t>(1, (out_count + ArrayPageSize - 1) / ArrayPageSize);
    out_page = std::min(page, out_pages - 1);
    const auto start = out_page * ArrayPageSize;
    const auto end = std::min(out_count, start + ArrayPageSize);
    for (std::size_t i = start; i < end; ++i) {
        const auto slot = active_slots[i];
        const auto base = hdr.data + slot * static_cast<std::size_t>(stride);
        std::string klabel, kmeta, vlabel, vmeta;
        Json kdata, vdata;
        bool has_k = ReadPropertyValue(e, key_prop, base, key_size, key_kind, nullptr, 0, false, klabel, kdata, kmeta, ctx);
        bool has_v = ReadPropertyValue(e, val_prop, base + val_off, val_size, val_kind, nullptr, 0, true, vlabel, vdata, vmeta, ctx);
        if (!has_k) { klabel = key_kind; kdata = "?"; }
        if (!has_v) {
            vlabel = val_kind;
            vdata = (val_kind == "ObjectProperty" || val_kind == "ClassProperty") ? Json("null") : Json("?");
        }
        key_type = klabel;
        val_type = vlabel;
        const std::string kstr = kdata.is_string() ? kdata.get<std::string>() : kdata.dump();
        const std::string row_key = "[" + std::to_string(slot) + "] " + kstr;
        if (vmeta == "jump" || vmeta == "struct" || vmeta == "edit")
            rows.push_back(Json::array({row_key, vlabel, std::move(vdata), "mapval:" + std::to_string(slot) + ":" + vmeta}));
        else if (kmeta == "jump" || kmeta == "struct")
            rows.push_back(Json::array({row_key, vlabel, std::move(vdata), "mapkey:" + std::to_string(slot) + ":" + kmeta}));
        else
            rows.push_back(Json::array({row_key, vlabel, std::move(vdata)}));
    }
    elem_type = key_type + ", " + val_type;
    return rows;
}

Json ReadSetRows(Engine& e, Address set_prop, Address set_addr, std::size_t page,
                 std::size_t& out_page, std::size_t& out_pages, std::size_t& out_count, std::string& elem_type,
                 Context* ctx = nullptr) {
    out_page = 0; out_pages = 1; out_count = 0; elem_type.clear();
    Json rows = Json::array();
    Address elem_prop{};
    int elem_size{}, stride{};
    if (!ValidateSetLayout(e, set_prop, elem_prop, elem_size, stride)) return rows;
    const auto kind = e.ReadName(e.Member<Address>(elem_prop, "field.class") + e.Offset("fieldClass.name"));
    elem_type = DescribePropType(e, elem_prop);
    if (elem_type.empty()) elem_type = kind;
    SparseHeader hdr;
    std::vector<std::uint32_t> flags;
    if (!ReadSparseContainer(e, set_addr, hdr, &flags) || hdr.num <= 0 || !hdr.data) return rows;
    const auto capped_num = std::min<std::int32_t>(hdr.num, 65536);
    std::vector<std::size_t> active_slots;
    active_slots.reserve(static_cast<std::size_t>(std::max(0, hdr.num - hdr.num_free)));
    for (std::int32_t s = 0; s < capped_num; ++s) {
        if ((flags[static_cast<std::size_t>(s) >> 5] & (1u << (s & 31))) != 0)
            active_slots.push_back(static_cast<std::size_t>(s));
    }
    out_count = active_slots.size();
    out_pages = std::max<std::size_t>(1, (out_count + ArrayPageSize - 1) / ArrayPageSize);
    out_page = std::min(page, out_pages - 1);
    const auto start = out_page * ArrayPageSize;
    const auto end = std::min(out_count, start + ArrayPageSize);
    for (std::size_t i = start; i < end; ++i) {
        const auto slot = active_slots[i];
        const auto elem_addr = hdr.data + slot * static_cast<std::size_t>(stride);
        std::string label, meta;
        Json data;
        if (!ReadPropertyValue(e, elem_prop, elem_addr, elem_size, kind, nullptr, 0, false, label, data, meta, ctx)) {
            if (kind == "ObjectProperty" || kind == "ClassProperty") { label = kind; data = "null"; }
            else continue;
        }
        elem_type = label;
        const std::string row_key = "[" + std::to_string(slot) + "]";
        if (meta == "jump" || meta == "struct")
            rows.push_back(Json::array({row_key, label, std::move(data), "setelem:" + std::to_string(slot) + ":" + meta}));
        else
            rows.push_back(Json::array({row_key, label, std::move(data)}));
    }
    return rows;
}

Json ReadFixedArrayRows(Engine& e, Address field_prop, Address base_addr, int fixed_dim, std::size_t page,
                        std::size_t& out_page, std::size_t& out_pages, std::size_t& out_count, std::string& elem_type,
                        Context* ctx = nullptr) {
    out_page = 0; out_pages = 1; out_count = 0; elem_type.clear();
    Json rows = Json::array();
    if (!field_prop || !base_addr || fixed_dim <= 1 || fixed_dim > 64) return rows;
    const auto elem_size = e.Member<int>(field_prop, "property.size");
    if (elem_size <= 0 || elem_size > 65536) return rows;
    const auto fc = e.Member<Address>(field_prop, "field.class");
    const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
    elem_type = kind;
    out_count = static_cast<std::size_t>(fixed_dim);
    out_pages = std::max<std::size_t>(1, (out_count + ArrayPageSize - 1) / ArrayPageSize);
    out_page = std::min(page, out_pages - 1);
    const auto start = out_page * ArrayPageSize;
    const auto end = std::min(out_count, start + ArrayPageSize);
    for (std::size_t i = start; i < end; ++i) {
        const auto elem_addr = base_addr + i * static_cast<std::size_t>(elem_size);
        std::string label, meta;
        Json data;
        if (!ReadPropertyValue(e, field_prop, elem_addr, elem_size, kind, nullptr, 0, true, label, data, meta, ctx)) {
            if (kind == "ObjectProperty" || kind == "ClassProperty") { label = kind; data = "null"; meta = "edit"; }
            else continue;
        }
        elem_type = label;
        const std::string key = "[" + std::to_string(i) + "]";
        if (meta == "jump" || meta == "struct" || meta == "edit")
            rows.push_back(Json::array({key, label, std::move(data), "elem:" + std::to_string(i) + ":" + meta}));
        else
            rows.push_back(Json::array({key, label, std::move(data)}));
    }
    return rows;
}

bool StepElementProperty(Engine& e, TargetSlice& cur, Address prop, Address elem_addr, int elem_size,
                         const std::string& label_key, Json& trail_entry) {
    const auto fc = e.Member<Address>(prop, "field.class");
    const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
    Address live{};
    if ((kind == "ObjectProperty" || kind == "ClassProperty") && elem_size == static_cast<int>(sizeof(Address))) {
        const auto ref = e.Read<Address>(elem_addr);
        if (!ref || (ref & (alignof(Address) - 1))) return false;
        try { live = e.Resolve(e.Pin(ref)); } catch (...) { return false; }
    } else if (kind == "WeakObjectProperty" && elem_size == 8 && e.HasOffset("weak.index") && e.HasOffset("weak.serial")) {
        live = ResolveWeakPtr(e, e.Read<std::int32_t>(elem_addr + e.Offset("weak.index")),
                              e.Read<std::int32_t>(elem_addr + e.Offset("weak.serial")));
    } else if ((kind == "SoftObjectProperty" || kind == "SoftClassProperty") &&
               elem_size == static_cast<int>(sizeof(SoftAssetReference))) {
        const auto sr = e.Read<SoftAssetReference>(elem_addr);
        std::int32_t idx{}, ser{};
        std::memcpy(&idx, reinterpret_cast<const std::uint8_t*>(&sr.weak), 4);
        std::memcpy(&ser, reinterpret_cast<const std::uint8_t*>(&sr.weak) + 4, 4);
        live = ResolveWeakPtr(e, idx, ser);
    } else if (kind == "StructProperty") {
        const auto structure = e.Member<Address>(prop, "property.struct");
        if (!structure || e.Member<int>(structure, "struct.size") != elem_size) return false;
        const auto sname = e.Name(structure);
        cur = {elem_addr, structure, cur.owner_object, -1, true, false, 0, 0,
               label_key, sname, cur.full_path + label_key, ContainerKind::none};
        trail_entry = {{"prop", label_key}, {"name", sname}, {"type", "Struct"}};
        return true;
    } else {
        return false;
    }
    if (!live) return false;
    cur = {live, e.Class(live), live, 0, false, false, 0, 0, e.Name(live), e.Name(e.Class(live)), e.Path(live), ContainerKind::none};
    trail_entry = {{"prop", label_key}, {"name", cur.name}, {"type", cur.type}};
    return true;
}

bool StepSlice(Engine& e, TargetSlice& cur, std::string_view hop, Json& trail_entry) {
    if (hop.empty()) return false;
    if (cur.is_array) {
        if (cur.container_kind == ContainerKind::map) {
            const bool want_val = hop.starts_with("mapval:");
            const bool want_key = hop.starts_with("mapkey:");
            if (!want_val && !want_key) return false;
            std::size_t slot{};
            try { slot = std::stoull(std::string(hop.substr(7))); } catch (...) { return false; }
            Address kp{}, vp{}; int ks{}, vs{}, vo{}, st{};
            if (!ValidateMapLayout(e, cur.array_prop, kp, vp, ks, vs, vo, st)) return false;
            SparseHeader hdr;
            std::vector<std::uint32_t> flags;
            if (!ReadSparseContainer(e, cur.array_addr, hdr, &flags) || !hdr.data ||
                slot >= static_cast<std::size_t>(std::min<std::int32_t>(hdr.num, 65536)) ||
                (flags[slot >> 5] & (1u << (slot & 31))) == 0) return false;
            const auto base = hdr.data + slot * static_cast<std::size_t>(st);
            return StepElementProperty(e, cur, want_val ? vp : kp, want_val ? (base + vo) : base,
                                       want_val ? vs : ks, "[" + std::to_string(slot) + "]", trail_entry);
        }
        if (cur.container_kind == ContainerKind::set) {
            if (!hop.starts_with("setelem:")) return false;
            std::size_t slot{};
            try { slot = std::stoull(std::string(hop.substr(8))); } catch (...) { return false; }
            Address ep{}; int es{}, st{};
            if (!ValidateSetLayout(e, cur.array_prop, ep, es, st)) return false;
            SparseHeader hdr;
            std::vector<std::uint32_t> flags;
            if (!ReadSparseContainer(e, cur.array_addr, hdr, &flags) || !hdr.data ||
                slot >= static_cast<std::size_t>(std::min<std::int32_t>(hdr.num, 65536)) ||
                (flags[slot >> 5] & (1u << (slot & 31))) == 0) return false;
            const auto elem_addr = hdr.data + slot * static_cast<std::size_t>(st);
            return StepElementProperty(e, cur, ep, elem_addr, es, "[" + std::to_string(slot) + "]", trail_entry);
        }
        if (cur.container_kind == ContainerKind::fixed_array) {
            if (!hop.starts_with("elem:")) return false;
            std::size_t idx{};
            try { idx = std::stoull(std::string(hop.substr(5))); } catch (...) { return false; }
            if (!cur.array_prop || !cur.array_addr || cur.fixed_dim <= 1 || idx >= static_cast<std::size_t>(cur.fixed_dim))
                return false;
            const auto elem_size = e.Member<int>(cur.array_prop, "property.size");
            if (elem_size <= 0 || elem_size > 65536) return false;
            const auto elem_addr = cur.array_addr + idx * static_cast<std::size_t>(elem_size);
            return StepElementProperty(e, cur, cur.array_prop, elem_addr, elem_size, "[" + std::to_string(idx) + "]", trail_entry);
        }
        if (!hop.starts_with("elem:")) return false;
        std::size_t idx{};
        try { idx = std::stoull(std::string(hop.substr(5))); } catch (...) { return false; }
        if (!cur.array_prop || !cur.array_addr || !e.HasOffset("array.inner")) return false;
        const auto inner = e.Member<Address>(cur.array_prop, "array.inner");
        if (!inner) return false;
        const auto elem_size = e.Member<int>(inner, "property.size");
        const auto arr = e.Read<NativeArray>(cur.array_addr);
        if (!arr.data || arr.count <= 0 || arr.count > arr.capacity || idx >= static_cast<std::size_t>(arr.count) ||
            elem_size <= 0 || elem_size > 65536) return false;
        const auto elem_addr = arr.data + idx * static_cast<std::size_t>(elem_size);
        return StepElementProperty(e, cur, inner, elem_addr, elem_size, "[" + std::to_string(idx) + "]", trail_entry);
    }
    if (!cur.base || !cur.struct_type) return false;
    const bool want_struct = hop.starts_with("struct:");
    const bool want_array = hop.starts_with("array:");
    const bool want_fixed = hop.starts_with("fixed:");
    const bool want_map = hop.starts_with("map:");
    const bool want_set = hop.starts_with("set:");
    const std::string_view prop = want_struct ? hop.substr(7) :
                                  ((want_array || want_fixed) ? hop.substr(6) :
                                  ((want_map || want_set) ? hop.substr(4) : hop));
    if (prop.empty()) return false;
    const auto extent = e.Member<int>(cur.struct_type, "struct.size");
    auto field = e.Member<Address>(cur.struct_type, "struct.propertyLink");
    std::unordered_set<Address> seen;
    for (; field && seen.size() < 16384 && seen.insert(field).second; field = e.Member<Address>(field, "property.next")) {
        if (e.ReadName(field + e.Offset("field.name")) != prop) continue;
        const auto offset = e.Member<int>(field, "property.offset");
        const auto size = e.Member<int>(field, "property.size");
        const auto array_dim = e.Member<int>(field, "property.arrayDim");
        if (want_fixed) {
            if (offset < 0 || size <= 0 || array_dim <= 1 || array_dim > 64 || offset > extent ||
                static_cast<std::int64_t>(size) * array_dim > extent - offset) return false;
            cur = {cur.base, cur.struct_type, cur.owner_object, -1, false, true, field, cur.base + offset,
                   std::string(prop), "Array[" + std::to_string(array_dim) + "]",
                   cur.full_path.empty() ? std::string(prop) : (cur.full_path + "." + std::string(prop)),
                   ContainerKind::fixed_array, array_dim};
            trail_entry = {{"prop", std::string(prop)}, {"name", "[" + std::to_string(array_dim) + "]"}, {"type", "FixedArray"}};
            return true;
        }
        if (offset < 0 || size <= 0 || offset > extent || size > extent - offset || array_dim != 1) return false;
        const auto fc = e.Member<Address>(field, "field.class");
        const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
        if (want_struct) {
            if (kind != "StructProperty") return false;
            const auto structure = e.Member<Address>(field, "property.struct");
            if (!structure || e.Member<int>(structure, "struct.size") != size) return false;
            const auto sname = e.Name(structure);
            const int next_off = cur.owner_offset >= 0 ? (cur.owner_offset + offset) : -1;
            cur = {cur.base + offset, structure, cur.owner_object, next_off, true, false, 0, 0,
                   std::string(prop), sname, cur.full_path.empty() ? std::string(prop) : (cur.full_path + "." + std::string(prop)), ContainerKind::none};
            trail_entry = {{"prop", std::string(prop)}, {"name", sname}, {"type", "Struct"}};
            return true;
        }
        if (want_array) {
            if (kind != "ArrayProperty" || size != static_cast<int>(sizeof(NativeArray))) return false;
            const auto arr = e.Read<NativeArray>(cur.base + offset);
            if (arr.count < 0 || arr.count > arr.capacity || (arr.count > 0 && !arr.data)) return false;
            cur = {cur.base, cur.struct_type, cur.owner_object, -1, false, true, field, cur.base + offset,
                   std::string(prop), "TArray", cur.full_path.empty() ? std::string(prop) : (cur.full_path + "." + std::string(prop)), ContainerKind::array};
            trail_entry = {{"prop", std::string(prop)}, {"name", "[" + std::to_string(arr.count) + "]"}, {"type", "TArray"}};
            return true;
        }
        if (want_map) {
            if (kind != "MapProperty" || size < 80) return false;
            Address kp{}, vp{}; int ks{}, vs{}, vo{}, st{};
            if (!ValidateMapLayout(e, field, kp, vp, ks, vs, vo, st)) return false;
            SparseHeader hdr;
            if (!ReadSparseContainer(e, cur.base + offset, hdr, nullptr)) return false;
            const auto live = hdr.num - hdr.num_free;
            cur = {cur.base, cur.struct_type, cur.owner_object, -1, false, true, field, cur.base + offset,
                   std::string(prop), "TMap", cur.full_path.empty() ? std::string(prop) : (cur.full_path + "." + std::string(prop)), ContainerKind::map};
            trail_entry = {{"prop", std::string(prop)}, {"name", "{" + std::to_string(live) + "}"}, {"type", "TMap"}};
            return true;
        }
        if (want_set) {
            if (kind != "SetProperty" || size < 80) return false;
            Address ep{}; int es{}, st{};
            if (!ValidateSetLayout(e, field, ep, es, st)) return false;
            SparseHeader hdr;
            if (!ReadSparseContainer(e, cur.base + offset, hdr, nullptr)) return false;
            const auto live = hdr.num - hdr.num_free;
            cur = {cur.base, cur.struct_type, cur.owner_object, -1, false, true, field, cur.base + offset,
                   std::string(prop), "TSet", cur.full_path.empty() ? std::string(prop) : (cur.full_path + "." + std::string(prop)), ContainerKind::set};
            trail_entry = {{"prop", std::string(prop)}, {"name", "{" + std::to_string(live) + "}"}, {"type", "TSet"}};
            return true;
        }
        return StepElementProperty(e, cur, field, cur.base + offset, size, std::string(prop), trail_entry);
    }
    return false;
}

std::string ParamTypeLabel(Engine& e, Address field, std::string_view kind, int size) {
    if (kind == "BoolProperty") return "bool";
    if (kind == "FloatProperty") return "float";
    if (kind == "DoubleProperty") return "double";
    if (kind == "IntProperty") return "int32";
    if (kind == "ByteProperty") return "uint8";
    if (kind == "Int8Property") return "int8";
    if (kind == "Int16Property") return "int16";
    if (kind == "UInt16Property") return "uint16";
    if (kind == "UInt32Property") return "uint32";
    if (kind == "Int64Property") return "int64";
    if (kind == "UInt64Property") return "uint64";
    if (kind == "NameProperty") return "FName";
    if (kind == "StrProperty") return "FString";
    if (kind == "TextProperty") return "FText";
    if (kind == "ObjectProperty") return "UObject*";
    if (kind == "ClassProperty") return "UClass*";
    if (kind == "WeakObjectProperty") return "WeakObject";
    if (kind == "ArrayProperty") return "TArray";
    if (kind == "MapProperty") return "TMap";
    if (kind == "SetProperty") return "TSet";
    if (kind == "EnumProperty") return "Enum";
    if (kind == "StructProperty") {
        try {
            const auto structure = e.Member<Address>(field, "property.struct");
            if (structure && e.Member<int>(structure, "struct.size") == size) {
                auto name = e.Name(structure);
                if (!name.empty()) return name;
            }
        } catch (...) {}
        return "Struct";
    }
    return std::string(kind);
}

struct StructFieldSpec {
    std::string name, type;
    int offset{}, size{};
    std::uint8_t bool_byte{}, bool_mask{};
    Address enum_obj{}, prop_field{};
};

struct MethodParam {
    std::string name, type;
    int offset{}, size{};
    std::uint8_t bool_byte{}, bool_mask{};
    bool is_return{}, is_out{};
    Address enum_obj{}, prop_field{};
    Address array_inner{};
    std::string array_elem_type;
    int array_elem_size{};
    std::uint8_t array_elem_bool_byte{}, array_elem_bool_mask{};
    Address array_elem_enum{};
    bool is_custom_struct{};
    std::vector<StructFieldSpec> struct_fields;
};

bool IsSimplePodParamType(std::string_view type, int size) {
    if (type == "bool") return size >= 1;
    if (type == "int32") return size == sizeof(int);
    if (type == "uint8" || type == "int8") return size == 1;
    if (type == "int16" || type == "uint16") return size == 2;
    if (type == "uint32") return size == 4;
    if (type == "int64" || type == "uint64") return size == 8;
    if (type == "float") return size == sizeof(float);
    if (type == "double") return size == sizeof(double);
    if (type == "Vector" || type == "Rotator") return size == sizeof(Vector);
    if (type == "LinearColor") return size == sizeof(std::array<float, 4>);
    if (type == "Color") return size == 4;
    if (type == "Vector2D") return size == 16 || size == 8;
    if (type == "Quat" || type == "Vector4") return size == 32 || size == 16;
    if (type == "IntPoint") return size == 8;
    if (type == "IntVector") return size == 12;
    if (type == "FName") return size == sizeof(NativeName);
    if (type == "Enum") return size == 1 || size == 2 || size == 4 || size == 8;
    if (type == "UObject*" || type == "UClass*") return size == sizeof(Address);
    if (type == "WeakObject") return size == 8;
    return false;
}

bool IsCallableParamType(std::string_view type, int size) {
    if (IsSimplePodParamType(type, size)) return true;
    if (type == "FString") return size == static_cast<int>(sizeof(NativeArray));
    return false;
}

bool IsSafeArrayParamElem(Engine& e, Address inner, std::string& elem_label, int& elem_size,
                          std::uint8_t& bool_byte, std::uint8_t& bool_mask, Address& enum_obj) {
    elem_label.clear();
    elem_size = 0;
    bool_byte = 0; bool_mask = 0; enum_obj = 0;
    if (!inner) return false;
    try {
        elem_size = e.Member<int>(inner, "property.size");
        if (elem_size <= 0 || elem_size > 256 || e.Member<int>(inner, "property.arrayDim") != 1) return false;
        const auto fc = e.Member<Address>(inner, "field.class");
        const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
        const auto label = ParamTypeLabel(e, inner, kind, elem_size);
        if (!IsCallableParamType(label, elem_size)) return false;
        if (kind == "BoolProperty") {
            bool_byte = e.Member<std::uint8_t>(inner, "bool.byteOffset");
            bool_mask = e.Member<std::uint8_t>(inner, "bool.fieldMask");
            if (bool_byte >= elem_size || !bool_mask) return false;
        } else if (kind == "EnumProperty" && e.HasOffset("enumProp.enum")) {
            try { enum_obj = e.Member<Address>(inner, "enumProp.enum"); } catch (...) {}
        } else if (kind == "ByteProperty" && e.HasOffset("byte.enum")) {
            try { enum_obj = e.Member<Address>(inner, "byte.enum"); } catch (...) {}
        }
        elem_label = label;
        return true;
    } catch (...) {}
    return false;
}

bool ParseSimpleStructFields(Engine& e, Address structure, int struct_size,
                             std::vector<StructFieldSpec>& out, int base_offset = 0,
                             const std::string& prefix = "", int depth = 0) {
    if (!structure || struct_size <= 0 || struct_size > 512 || depth > 2) return false;
    try {
        if (e.Member<int>(structure, "struct.size") != struct_size) return false;
        auto field = e.Member<Address>(structure, "struct.propertyLink");
        if (!field) return false;
        std::unordered_set<Address> seen;
        for (; field && seen.size() < 48 && seen.insert(field).second;
               field = e.Member<Address>(field, "property.next")) {
            const auto offset = e.Member<int>(field, "property.offset");
            const auto size = e.Member<int>(field, "property.size");
            if (offset < 0 || size <= 0 || offset > struct_size || size > struct_size - offset ||
                e.Member<int>(field, "property.arrayDim") != 1) return false;
            const auto fc = e.Member<Address>(field, "field.class");
            const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
            const auto fname = e.ReadName(field + e.Offset("field.name"));
            const auto label = ParamTypeLabel(e, field, kind, size);
            const std::string full = prefix.empty() ? fname : (prefix + "." + fname);
            if (IsCallableParamType(label, size)) {
                if (out.size() >= 24) return false;
                StructFieldSpec sf;
                sf.name = full;
                sf.type = label;
                sf.offset = base_offset + offset;
                sf.size = size;
                sf.prop_field = field;
                if (kind == "BoolProperty") {
                    sf.bool_byte = e.Member<std::uint8_t>(field, "bool.byteOffset");
                    sf.bool_mask = e.Member<std::uint8_t>(field, "bool.fieldMask");
                    if (sf.bool_byte >= size || !sf.bool_mask) return false;
                } else if (kind == "EnumProperty" && e.HasOffset("enumProp.enum")) {
                    try { sf.enum_obj = e.Member<Address>(field, "enumProp.enum"); } catch (...) {}
                } else if (kind == "ByteProperty" && e.HasOffset("byte.enum")) {
                    try { sf.enum_obj = e.Member<Address>(field, "byte.enum"); } catch (...) {}
                }
                out.push_back(std::move(sf));
            } else if (kind == "StructProperty") {
                const auto sub = e.Member<Address>(field, "property.struct");
                if (!ParseSimpleStructFields(e, sub, size, out, base_offset + offset, full, depth + 1))
                    return false;
            } else {
                return false;
            }
        }
        if (field || out.empty()) return false;
        return true;
    } catch (...) { return false; }
}

bool ParseMethodParams(Engine& e, Address fn, std::uint16_t& parms_size, std::uint16_t& ret_offset,
                       std::vector<MethodParam>& params, std::optional<MethodParam>& ret_param,
                       std::string& ret_label, std::string& params_str, bool& callable) {
    parms_size = e.Member<std::uint16_t>(fn, "function.size");
    ret_offset = e.Member<std::uint16_t>(fn, "function.return");
    params.clear();
    ret_param.reset();
    ret_label = "void";
    params_str.clear();
    callable = parms_size <= 2048;
    const bool has_flags = e.HasOffset("property.flags");
    auto field = e.Member<Address>(fn, "struct.propertyLink");
    std::unordered_set<Address> seen;
    for (; field && seen.size() < 64 && seen.insert(field).second;
           field = e.Member<Address>(field, "property.next")) {
        const auto offset = e.Member<int>(field, "property.offset");
        const auto size = e.Member<int>(field, "property.size");
        if (offset < 0 || size <= 0 || offset >= static_cast<int>(parms_size) ||
            size > static_cast<int>(parms_size) - offset) continue;
        const auto array_dim = e.Member<int>(field, "property.arrayDim");
        const auto fc = e.Member<Address>(field, "field.class");
        const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
        const auto label = ParamTypeLabel(e, field, kind, size);
        std::uint64_t pflags{};
        if (has_flags) {
            try { pflags = e.Member<std::uint64_t>(field, "property.flags"); } catch (...) {}
        }
        const bool is_ret = (ret_offset != 0xFFFFu && static_cast<std::uint16_t>(offset) == ret_offset) ||
                            ((pflags & 0x400ull) != 0);
        const bool is_out = !is_ret && ((pflags & 0x100ull) != 0) && ((pflags & 0x2ull) == 0);
        MethodParam mp;
        mp.name = e.ReadName(field + e.Offset("field.name"));
        mp.type = label;
        mp.offset = offset;
        mp.size = size;
        mp.is_return = is_ret;
        mp.is_out = is_out;
        mp.prop_field = field;
        if (kind == "BoolProperty") {
            mp.bool_byte = e.Member<std::uint8_t>(field, "bool.byteOffset");
            mp.bool_mask = e.Member<std::uint8_t>(field, "bool.fieldMask");
            if (mp.bool_byte >= size || !mp.bool_mask) callable = false;
        } else if (kind == "EnumProperty" && e.HasOffset("enumProp.enum")) {
            try { mp.enum_obj = e.Member<Address>(field, "enumProp.enum"); } catch (...) {}
        } else if (kind == "ByteProperty" && e.HasOffset("byte.enum")) {
            try { mp.enum_obj = e.Member<Address>(field, "byte.enum"); } catch (...) {}
        }
        bool param_supported = IsCallableParamType(label, size);
        std::string display_label = label;
        if (!param_supported && kind == "ArrayProperty" && size == static_cast<int>(sizeof(NativeArray)) &&
            e.HasOffset("array.inner")) {
            try {
                const auto inner = e.Member<Address>(field, "array.inner");
                std::string elabel; int esize{};
                std::uint8_t ebb{}, ebm{}; Address eenum{};
                if (IsSafeArrayParamElem(e, inner, elabel, esize, ebb, ebm, eenum)) {
                    mp.array_inner = inner;
                    mp.array_elem_type = elabel;
                    mp.array_elem_size = esize;
                    mp.array_elem_bool_byte = ebb;
                    mp.array_elem_bool_mask = ebm;
                    mp.array_elem_enum = eenum;
                    display_label = "TArray<" + elabel + ">";
                    param_supported = true;
                }
            } catch (...) {}
        }
        if (!param_supported && kind == "StructProperty" && size > 0 && size <= 512) {
            try {
                const auto structure = e.Member<Address>(field, "property.struct");
                if (ParseSimpleStructFields(e, structure, size, mp.struct_fields)) {
                    mp.is_custom_struct = true;
                    param_supported = true;
                }
            } catch (...) {}
        }
        if (array_dim != 1) callable = false;
        if (is_ret) {
            ret_label = display_label;
            if (!param_supported || ret_param.has_value()) callable = false;
            else ret_param = std::move(mp);
        } else {
            if (!params_str.empty()) params_str += ", ";
            if (is_out) params_str += "out ";
            params_str += display_label;
            if (!mp.name.empty()) {
                params_str += ' ';
                params_str += mp.name;
            }
            if (!param_supported) callable = false;
            params.push_back(std::move(mp));
        }
    }
    if (field || params.size() > 16) callable = false;
    if (ret_offset != 0xFFFFu && !ret_param.has_value()) callable = false;
    if (callable) {
        std::vector<std::pair<int, int>> spans;
        for (const auto& p : params) spans.emplace_back(p.offset, p.offset + p.size);
        if (ret_param) spans.emplace_back(ret_param->offset, ret_param->offset + ret_param->size);
        std::sort(spans.begin(), spans.end());
        for (std::size_t i = 1; i < spans.size(); ++i) {
            if (spans[i].first < spans[i - 1].second) { callable = false; break; }
        }
    }
    return true;
}

Json Methods(Context& c, Engine& e, Address object, bool& truncated) {
    truncated = false;
    if (!object) return Json::array();
    const auto type = e.Class(object);
    if (!type) return Json::array();
    PruneStateForGeneration(c, e);
    if (const auto cached = c.inspector_method_cache.find(type); cached != c.inspector_method_cache.end()) {
        truncated = cached->second.second;
        return cached->second.first;
    }
    std::vector<Address> chain;
    const auto fns = e.CollectClassFunctions(type, chain, truncated);
    std::unordered_map<Address, std::pair<std::size_t, std::string>> owner_info;
    for (std::size_t i = 0; i < chain.size(); ++i) {
        try { owner_info.emplace(chain[i], std::make_pair(i, e.Name(chain[i]))); } catch (...) {}
    }
    struct Entry {
        std::size_t depth{};
        std::string name, owner, ret, params;
        bool native{}, callable{};
        Json arg_specs;
    };
    std::vector<Entry> entries;
    entries.reserve(fns.size());
    const auto native_flag = e.Offset("function.nativeFlag");
    for (const auto fn : fns) {
        try {
            const auto outer = e.Member<Address>(fn, "object.outer");
            const auto oi = owner_info.find(outer);
            if (oi == owner_info.end()) continue;
            Entry entry;
            entry.depth = oi->second.first;
            entry.owner = oi->second.second;
            entry.name = e.Name(fn);
            if (entry.name.empty()) continue;
            const auto flags = e.Member<std::uint32_t>(fn, "function.flags");
            entry.native = (flags & native_flag) != 0;
            std::uint16_t parms_size{}, ret_offset{};
            std::vector<MethodParam> parsed;
            std::optional<MethodParam> ret_param;
            ParseMethodParams(e, fn, parms_size, ret_offset, parsed, ret_param, entry.ret, entry.params, entry.callable);
            entry.arg_specs = Json::array();
            if (entry.callable) {
                for (const auto& p : parsed) {
                    const std::string spec_type = (p.type == "TArray" && !p.array_elem_type.empty())
                        ? ("TArray<" + p.array_elem_type + ">") : p.type;
                    Json spec = Json::array({p.name, spec_type, p.is_out});
                    Json subs = Json::array();
                    if (p.is_custom_struct) {
                        for (const auto& sf : p.struct_fields) subs.push_back(Json::array({sf.name, sf.type}));
                    }
                    Json eopts = Json::array();
                    const Address eobj = p.enum_obj ? p.enum_obj : p.array_elem_enum;
                    if (eobj) {
                        std::vector<std::pair<std::int64_t, std::string>> scratch;
                        if (const auto* enum_entries = GetEnumEntries(&c, e, eobj, scratch)) {
                            for (const auto& [ev, ename] : *enum_entries) {
                                if (eopts.size() >= 32) break;
                                eopts.push_back(Json::array({ev, ename}));
                            }
                        }
                    }
                    if (!subs.empty() || !eopts.empty()) spec.push_back(std::move(subs));
                    if (!eopts.empty()) spec.push_back(std::move(eopts));
                    entry.arg_specs.push_back(std::move(spec));
                }
            }
            entries.push_back(std::move(entry));
        } catch (...) {}
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
        if (a.depth != b.depth) return a.depth < b.depth;
        return a.name < b.name;
    });
    Json list = Json::array();
    for (auto& entry : entries) {
        list.push_back(Json::array({std::move(entry.name), std::move(entry.owner), std::move(entry.ret),
                                    std::move(entry.params), entry.native, entry.callable, std::move(entry.arg_specs)}));
    }
    if (c.inspector_method_cache.size() >= 64) c.inspector_method_cache.clear();
    c.inspector_method_cache.emplace(type, std::make_pair(list, truncated));
    return list;
}

bool ParseNumericOrPrefix(const Json& value, double& out) {
    if (value.is_number()) { out = value.get<double>(); return std::isfinite(out); }
    if (value.is_string()) {
        const auto& s = value.get_ref<const std::string&>();
        char* end{};
        out = std::strtod(s.c_str(), &end);
        return end != s.c_str() && std::isfinite(out);
    }
    return false;
}

Address FindClassByNameOrPath(Engine& e, std::string_view query) {
    if (query.empty()) return 0;
    try {
        if (const auto direct = e.Find(query)) {
            if (e.IsA(direct, "Class")) return direct;
        }
    } catch (...) {}
    if (query.find('/') != std::string_view::npos || query.find('.') != std::string_view::npos) return 0;
    const auto total = e.ObjectsCount();
    if (total <= 0) return 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(15);
    for (std::int32_t i = 0; i < total; ++i) {
        if ((i & 255) == 0 && i > 0 && std::chrono::steady_clock::now() >= deadline) break;
        std::uint32_t serial{};
        Address obj{};
        try { obj = e.ObjectAt(static_cast<std::uint32_t>(i), serial); } catch (...) { continue; }
        if (!obj) continue;
        try {
            if (e.Name(obj) == query && e.IsA(obj, "Class")) return obj;
        } catch (...) {}
    }
    return 0;
}

bool EncodeValue(Context& c, Engine& e, std::string_view type, const Json& value, std::uint8_t* dst, int size,
                 std::uint8_t bool_byte = 0, std::uint8_t bool_mask = 0, Address prop_field = 0) {
    if (type == "BoolProperty" || type == "bool") {
        if (!value.is_boolean() || bool_byte >= size || !bool_mask) return false;
        if (value.get<bool>()) dst[bool_byte] |= bool_mask;
        else dst[bool_byte] &= static_cast<std::uint8_t>(~bool_mask);
        return true;
    }
    if ((type == "IntProperty" || type == "int32") && size == sizeof(int)) {
        if (!value.is_number()) return false;
        const double v = value.get<double>();
        if (!std::isfinite(v) || v < static_cast<double>(std::numeric_limits<int>::min()) ||
            v > static_cast<double>(std::numeric_limits<int>::max())) return false;
        const int iv = static_cast<int>(std::llround(v));
        std::memcpy(dst, &iv, sizeof(iv));
        return true;
    }
    if ((type == "ByteProperty" || type == "uint8") && size == 1) {
        double v{};
        if (!ParseNumericOrPrefix(value, v) || v < 0.0 || v > 255.0) return false;
        dst[0] = static_cast<std::uint8_t>(std::llround(v));
        return true;
    }
    if ((type == "Int8Property" || type == "int8") && size == 1) {
        double v{};
        if (!ParseNumericOrPrefix(value, v) || v < -128.0 || v > 127.0) return false;
        const auto iv = static_cast<std::int8_t>(std::llround(v));
        std::memcpy(dst, &iv, 1);
        return true;
    }
    if ((type == "Int16Property" || type == "int16") && size == 2) {
        double v{};
        if (!ParseNumericOrPrefix(value, v) || v < -32768.0 || v > 32767.0) return false;
        const auto iv = static_cast<std::int16_t>(std::llround(v));
        std::memcpy(dst, &iv, 2);
        return true;
    }
    if ((type == "UInt16Property" || type == "uint16") && size == 2) {
        double v{};
        if (!ParseNumericOrPrefix(value, v) || v < 0.0 || v > 65535.0) return false;
        const auto uv = static_cast<std::uint16_t>(std::llround(v));
        std::memcpy(dst, &uv, 2);
        return true;
    }
    if ((type == "UInt32Property" || type == "uint32") && size == 4) {
        double v{};
        if (!ParseNumericOrPrefix(value, v) || v < 0.0 || v > 4294967295.0) return false;
        const auto uv = static_cast<std::uint32_t>(std::llround(v));
        std::memcpy(dst, &uv, 4);
        return true;
    }
    if ((type == "Int64Property" || type == "int64") && size == 8) {
        std::int64_t iv{};
        if (value.is_number_integer()) {
            iv = value.get<std::int64_t>();
        } else if (value.is_string()) {
            const auto s = TrimAscii(value.get_ref<const std::string&>());
            if (s.empty()) return false;
            try {
                std::size_t pos{};
                iv = std::stoll(s, &pos, 0);
                if (pos != s.size()) return false;
            } catch (...) { return false; }
        } else if (value.is_number()) {
            const double d = value.get<double>();
            if (!std::isfinite(d)) return false;
            iv = static_cast<std::int64_t>(std::llround(d));
        } else return false;
        std::memcpy(dst, &iv, 8);
        return true;
    }
    if ((type == "UInt64Property" || type == "uint64") && size == 8) {
        std::uint64_t uv{};
        if (value.is_number_unsigned()) {
            uv = value.get<std::uint64_t>();
        } else if (value.is_number_integer()) {
            const auto iv = value.get<std::int64_t>();
            if (iv < 0) return false;
            uv = static_cast<std::uint64_t>(iv);
        } else if (value.is_string()) {
            const auto s = TrimAscii(value.get_ref<const std::string&>());
            if (s.empty() || s.front() == '-') return false;
            try {
                std::size_t pos{};
                uv = std::stoull(s, &pos, 0);
                if (pos != s.size()) return false;
            } catch (...) { return false; }
        } else if (value.is_number()) {
            const double d = value.get<double>();
            if (!std::isfinite(d) || d < 0.0) return false;
            uv = static_cast<std::uint64_t>(std::llround(d));
        } else return false;
        std::memcpy(dst, &uv, 8);
        return true;
    }
    if ((type == "FloatProperty" || type == "float") && size == sizeof(float)) {
        if (!value.is_number()) return false;
        const double v = value.get<double>();
        if (!std::isfinite(v)) return false;
        const float fv = static_cast<float>(v);
        if (!std::isfinite(fv)) return false;
        std::memcpy(dst, &fv, sizeof(fv));
        return true;
    }
    if ((type == "DoubleProperty" || type == "double") && size == sizeof(double)) {
        if (!value.is_number()) return false;
        const double dv = value.get<double>();
        if (!std::isfinite(dv)) return false;
        std::memcpy(dst, &dv, sizeof(dv));
        return true;
    }
    if ((type == "Vector" || type == "Rotator") && size == sizeof(Vector)) {
        if (!value.is_array() || value.size() != 3) return false;
        Vector vec{};
        for (std::size_t i = 0; i < 3; ++i) {
            if (!value[i].is_number()) return false;
            vec[i] = value[i].get<double>();
            if (!std::isfinite(vec[i])) return false;
        }
        std::memcpy(dst, &vec, sizeof(vec));
        return true;
    }
    if (type == "LinearColor" && size == sizeof(std::array<float, 4>)) {
        if (!value.is_array() || value.size() != 4) return false;
        std::array<float, 4> col{};
        for (std::size_t i = 0; i < 4; ++i) {
            if (!value[i].is_number()) return false;
            const double d = value[i].get<double>();
            if (!std::isfinite(d)) return false;
            col[i] = static_cast<float>(d);
            if (!std::isfinite(col[i])) return false;
        }
        std::memcpy(dst, &col, sizeof(col));
        return true;
    }
    if (type == "Color" && size == 4) {
        if (!value.is_array() || value.size() != 4) return false;
        std::array<std::uint8_t, 4> bgra{};
        const auto to_u8 = [&](double d) {
            const double scaled = std::clamp(d, 0.0, 1.0) * 255.0;
            return static_cast<std::uint8_t>(std::llround(scaled));
        };
        for (std::size_t i = 0; i < 4; ++i) if (!value[i].is_number() || !std::isfinite(value[i].get<double>())) return false;
        bgra[2] = to_u8(value[0].get<double>());
        bgra[1] = to_u8(value[1].get<double>());
        bgra[0] = to_u8(value[2].get<double>());
        bgra[3] = to_u8(value[3].get<double>());
        std::memcpy(dst, bgra.data(), 4);
        return true;
    }
    if (type == "Vector2D" && (size == 16 || size == 8)) {
        if (!value.is_array() || value.size() != 2) return false;
        std::array<double, 2> v{};
        for (std::size_t i = 0; i < 2; ++i) {
            if (!value[i].is_number() || !std::isfinite(value[i].get<double>())) return false;
            v[i] = value[i].get<double>();
        }
        if (size == 16) std::memcpy(dst, v.data(), 16);
        else { std::array<float, 2> f{static_cast<float>(v[0]), static_cast<float>(v[1])}; std::memcpy(dst, f.data(), 8); }
        return true;
    }
    if ((type == "Quat" || type == "Vector4") && (size == 32 || size == 16)) {
        if (!value.is_array() || value.size() != 4) return false;
        std::array<double, 4> v{};
        for (std::size_t i = 0; i < 4; ++i) {
            if (!value[i].is_number() || !std::isfinite(value[i].get<double>())) return false;
            v[i] = value[i].get<double>();
        }
        if (size == 32) std::memcpy(dst, v.data(), 32);
        else { std::array<float, 4> f{static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]), static_cast<float>(v[3])}; std::memcpy(dst, f.data(), 16); }
        return true;
    }
    if (type == "IntPoint" && size == 8) {
        if (!value.is_array() || value.size() != 2) return false;
        std::array<std::int32_t, 2> v{};
        for (std::size_t i = 0; i < 2; ++i) {
            if (!value[i].is_number() || !std::isfinite(value[i].get<double>())) return false;
            v[i] = static_cast<std::int32_t>(std::llround(value[i].get<double>()));
        }
        std::memcpy(dst, v.data(), 8);
        return true;
    }
    if (type == "IntVector" && size == 12) {
        if (!value.is_array() || value.size() != 3) return false;
        std::array<std::int32_t, 3> v{};
        for (std::size_t i = 0; i < 3; ++i) {
            if (!value[i].is_number() || !std::isfinite(value[i].get<double>())) return false;
            v[i] = static_cast<std::int32_t>(std::llround(value[i].get<double>()));
        }
        std::memcpy(dst, v.data(), 12);
        return true;
    }
    if ((type == "EnumProperty" || type == "Enum") && (size == 1 || size == 2 || size == 4 || size == 8)) {
        double v{};
        if (!ParseNumericOrPrefix(value, v) || v < 0.0) return false;
        const auto uv = static_cast<std::uint64_t>(std::llround(v));
        if (size == 1) { if (uv > 255ull) return false; dst[0] = static_cast<std::uint8_t>(uv); }
        else if (size == 2) { if (uv > 65535ull) return false; const auto u16 = static_cast<std::uint16_t>(uv); std::memcpy(dst, &u16, 2); }
        else if (size == 4) { if (uv > 4294967295ull) return false; const auto u32 = static_cast<std::uint32_t>(uv); std::memcpy(dst, &u32, 4); }
        else std::memcpy(dst, &uv, 8);
        return true;
    }
    if ((type == "NameProperty" || type == "FName") && size == sizeof(NativeName)) {
        if (!value.is_string()) return false;
        NativeName n{};
        if (!ResolveFName(c, e, value.get_ref<const std::string&>(), n)) return false;
        std::memcpy(dst, &n, sizeof(n));
        return true;
    }
    if ((type == "UObject*" || type == "UClass*" || type == "ObjectProperty" || type == "ClassProperty") && size == sizeof(Address)) {
        const bool is_class = (type == "UClass*" || type == "ClassProperty");
        Address ref{};
        if (value.is_null()) {
            ref = 0;
        } else if (is_class && value.is_string()) {
            const auto& s = value.get_ref<const std::string&>();
            if (!s.empty()) {
                ref = FindClassByNameOrPath(e, s);
                if (!ref) return false;
            }
        } else if (value.is_object() && value.contains("token") && value.at("token").is_number_unsigned()) {
            const auto tok = value.at("token").get<std::uint64_t>();
            if (tok != 0) {
                ref = ResolveToken(c, e, tok);
                if (!ref) return false;
            }
        } else return false;
        if (ref && prop_field && !CheckObjectAssignCompatible(e, prop_field, is_class ? "ClassProperty" : "ObjectProperty", ref))
            return false;
        std::memcpy(dst, &ref, sizeof(ref));
        return true;
    }
    if ((type == "WeakObjectProperty" || type == "WeakObject") && size == 8 && e.HasOffset("weak.index") && e.HasOffset("weak.serial")) {
        std::int32_t idx = -1, ser = 0;
        if (value.is_null()) {
            idx = -1; ser = 0;
        } else if (value.is_object() && value.contains("token") && value.at("token").is_number_unsigned()) {
            const auto tok = value.at("token").get<std::uint64_t>();
            if (tok != 0) {
                const auto ref = ResolveToken(c, e, tok);
                if (!ref) return false;
                if (prop_field && !CheckObjectAssignCompatible(e, prop_field, "WeakObjectProperty", ref))
                    return false;
                idx = e.Member<std::int32_t>(ref, "object.internalIndex");
                if (idx < 0) return false;
                std::uint32_t actual_ser{};
                if (e.ObjectAt(static_cast<std::uint32_t>(idx), actual_ser) != ref || actual_ser == 0) return false;
                ser = static_cast<std::int32_t>(actual_ser);
            }
        } else return false;
        std::memcpy(dst + e.Offset("weak.index"), &idx, 4);
        std::memcpy(dst + e.Offset("weak.serial"), &ser, 4);
        return true;
    }
    return false;
}

std::string FormatPodValue(Engine& e, const MethodParam& rp, const std::uint8_t* src, Context* ctx = nullptr) {
    if (rp.type == "bool") return ((src[rp.bool_byte] & rp.bool_mask) != 0) ? "true" : "false";
    if (rp.type == "int32") { int v{}; std::memcpy(&v, src, sizeof(v)); return std::to_string(v); }
    if (rp.type == "uint8") {
        const auto v = src[0];
        return rp.enum_obj ? FormatEnumDisplay(ctx, e, rp.enum_obj, v) : std::to_string(static_cast<unsigned>(v));
    }
    if (rp.type == "int8") { std::int8_t v{}; std::memcpy(&v, src, 1); return std::to_string(static_cast<int>(v)); }
    if (rp.type == "int16") { std::int16_t v{}; std::memcpy(&v, src, 2); return std::to_string(v); }
    if (rp.type == "uint16") { std::uint16_t v{}; std::memcpy(&v, src, 2); return std::to_string(v); }
    if (rp.type == "uint32") { std::uint32_t v{}; std::memcpy(&v, src, 4); return std::to_string(v); }
    if (rp.type == "int64") { std::int64_t v{}; std::memcpy(&v, src, 8); return std::to_string(v); }
    if (rp.type == "uint64") { std::uint64_t v{}; std::memcpy(&v, src, 8); return std::to_string(v); }
    if (rp.type == "float") { float v{}; std::memcpy(&v, src, sizeof(v)); return Json(v).dump(); }
    if (rp.type == "double") { double v{}; std::memcpy(&v, src, sizeof(v)); return Json(v).dump(); }
    if (rp.type == "Vector" || rp.type == "Rotator") { Vector v{}; std::memcpy(&v, src, sizeof(v)); return Json(v).dump(); }
    if (rp.type == "LinearColor") { std::array<float, 4> v{}; std::memcpy(&v, src, sizeof(v)); return Json(v).dump(); }
    if (rp.type == "Color" && rp.size == 4) {
        std::array<float, 4> rgba{src[2] / 255.0f, src[1] / 255.0f, src[0] / 255.0f, src[3] / 255.0f};
        return Json(rgba).dump();
    }
    if (rp.type == "Vector2D") {
        if (rp.size == 16) { std::array<double, 2> v{}; std::memcpy(&v, src, 16); return Json(v).dump(); }
        if (rp.size == 8) { std::array<float, 2> v{}; std::memcpy(&v, src, 8); return Json(v).dump(); }
    }
    if (rp.type == "Quat" || rp.type == "Vector4") {
        if (rp.size == 32) { std::array<double, 4> v{}; std::memcpy(&v, src, 32); return Json(v).dump(); }
        if (rp.size == 16) { std::array<float, 4> v{}; std::memcpy(&v, src, 16); return Json(v).dump(); }
    }
    if (rp.type == "IntPoint" && rp.size == 8) { std::array<std::int32_t, 2> v{}; std::memcpy(&v, src, 8); return Json(v).dump(); }
    if (rp.type == "IntVector" && rp.size == 12) { std::array<std::int32_t, 3> v{}; std::memcpy(&v, src, 12); return Json(v).dump(); }
    if (rp.type == "WeakObject" && rp.size == 8 && e.HasOffset("weak.index") && e.HasOffset("weak.serial")) {
        std::int32_t idx{}, ser{};
        std::memcpy(&idx, src + e.Offset("weak.index"), 4);
        std::memcpy(&ser, src + e.Offset("weak.serial"), 4);
        if (idx < 0 || ser == 0) return "null";
        if (const auto obj = ResolveWeakPtr(e, idx, ser)) {
            try { return e.Name(obj) + " (" + e.Name(e.Class(obj)) + ")"; } catch (...) {}
        }
        return "stale";
    }
    if (rp.type == "Enum") {
        std::uint64_t uv{};
        if (rp.size == 1) uv = src[0];
        else if (rp.size == 2) { std::uint16_t v{}; std::memcpy(&v, src, 2); uv = v; }
        else if (rp.size == 4) { std::uint32_t v{}; std::memcpy(&v, src, 4); uv = v; }
        else if (rp.size == 8) std::memcpy(&uv, src, 8);
        return rp.enum_obj ? FormatEnumDisplay(ctx, e, rp.enum_obj, static_cast<std::int64_t>(uv)) : std::to_string(uv);
    }
    if (rp.type == "FName") {
        NativeName n{};
        std::memcpy(&n, src, sizeof(n));
        try {
            const auto s = e.FormatName(n);
            if (ctx) RememberName(*ctx, s, n);
            return s;
        } catch (...) { return "invalid"; }
    }
    if (rp.type == "FString") {
        const auto s = e.ReadFString(reinterpret_cast<Address>(src));
        return s ? *s : "invalid";
    }
    if (rp.type == "UObject*" || rp.type == "UClass*") {
        Address ref{};
        std::memcpy(&ref, src, sizeof(ref));
        if (!ref) return "null";
        if (ref & (alignof(Address) - 1)) return "invalid";
        try {
            if (e.Resolve(e.Pin(ref)) != ref) return "invalid";
            return e.Name(ref) + " (" + e.Name(e.Class(ref)) + ")";
        } catch (...) { return "invalid"; }
    }
    if (rp.is_custom_struct && !rp.struct_fields.empty()) {
        std::string out = "{";
        for (std::size_t i = 0; i < rp.struct_fields.size(); ++i) {
            if (i) out += ", ";
            const auto& sf = rp.struct_fields[i];
            MethodParam sub;
            sub.name = sf.name; sub.type = sf.type; sub.size = sf.size;
            sub.bool_byte = sf.bool_byte; sub.bool_mask = sf.bool_mask; sub.enum_obj = sf.enum_obj;
            out += sf.name + "=" + FormatPodValue(e, sub, src + sf.offset, ctx);
        }
        out += "}";
        return out;
    }
    return "ok";
}

std::string FormatReturnArray(Context& c, Engine& e, const MethodParam& rp, const std::uint8_t* src,
                              const std::string& method_name, Json* out_array_card = nullptr) {
    NativeArray arr{};
    std::memcpy(&arr, src, sizeof(arr));
    if (arr.count <= 0 || !arr.data || arr.count > arr.capacity || arr.count > 100000 ||
        !rp.array_inner || rp.array_elem_size <= 0) {
        if (out_array_card) {
            *out_array_card = {{"count", std::max(0, arr.count)}, {"elemType", rp.array_elem_type}, {"items", Json::array()}};
        }
        return "[" + std::to_string(std::max(0, arr.count)) + "]";
    }
    const auto fc = e.Member<Address>(rp.array_inner, "field.class");
    const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
    const std::size_t limit = std::min<std::size_t>(static_cast<std::size_t>(arr.count), 32);
    Json items = Json::array();
    std::string summary = "[" + std::to_string(arr.count) + "]";
    std::size_t pinned_count{};
    for (std::size_t i = 0; i < limit; ++i) {
        const auto elem_addr = arr.data + i * static_cast<std::size_t>(rp.array_elem_size);
        std::string label, meta;
        Json data;
        if (!ReadPropertyValue(e, rp.array_inner, elem_addr, rp.array_elem_size, kind, nullptr, 0, false, label, data, meta, &c)) {
            label = rp.array_elem_type;
            data = (kind == "ObjectProperty" || kind == "ClassProperty") ? Json("null") : Json("?");
        }
        const std::string val_str = data.is_string() ? data.get<std::string>() : data.dump();
        if (i < 4) summary += (i == 0 ? " " : ", ") + val_str;
        std::uint64_t tok{};
        if (out_array_card && meta == "jump" && pinned_count < 16) {
            Address obj{};
            if ((kind == "ObjectProperty" || kind == "ClassProperty") && rp.array_elem_size == static_cast<int>(sizeof(Address))) {
                const auto ref = e.Read<Address>(elem_addr);
                try { obj = e.Resolve(e.Pin(ref)); } catch (...) {}
            } else if (kind == "WeakObjectProperty" && rp.array_elem_size == 8) {
                obj = ResolveWeakPtr(e, e.Read<std::int32_t>(elem_addr + e.Offset("weak.index")),
                                     e.Read<std::int32_t>(elem_addr + e.Offset("weak.serial")));
            }
            if (obj) {
                tok = PinObjectToken(c, e, obj, method_name + "()[" + std::to_string(i) + "]");
                if (tok) ++pinned_count;
            }
        }
        if (out_array_card) {
            if (tok) items.push_back(Json::array({static_cast<int>(i), label, val_str, tok}));
            else items.push_back(Json::array({static_cast<int>(i), label, val_str}));
        }
    }
    if (static_cast<std::size_t>(arr.count) > 4) summary += ", ...";
    if (out_array_card) {
        *out_array_card = {{"count", arr.count}, {"elemType", rp.array_elem_type}, {"items", std::move(items)}};
    }
    return summary;
}

Json ModifiedPropsJson(Context& c, Engine& e, const TargetSlice& slice) {
    PruneStateForGeneration(c, e);
    Json result = Json::object();
    if (!slice.owner_object || slice.is_array || slice.owner_offset < 0) return result;
    Handle h{};
    try { h = e.Pin(slice.owner_object); } catch (...) { return result; }
    if (!h.id) return result;
    const auto extent = e.Member<int>(slice.struct_type, "struct.size");
    for (const auto& b : c.inspector_field_backups) {
        if (b.object.id == h.id && b.object.generation == h.generation &&
            b.offset >= slice.owner_offset && b.offset < slice.owner_offset + extent)
            result[b.prop] = b.original_value;
    }
    return result;
}

// No object handles or raw pointers are accepted from the inspector.
Json Target(const Context& c) {
    const bool native = !c.selected_native_ids.empty();
    return {{"generation",c.inspector_endpoint.generation},{"native",native},
            {"id",native ? c.selected_native_ids.front() : c.selected_ids.front()}};
}
bool Busy(const Context& c) {
    return c.history_replay || c.history.Current() || HistoryBatch(c) || c.preview || c.blueprint_preview ||
           c.nearby_job || c.waiting_command || c.selection_assembly;
}

bool Apply(Context& c, const Json& request) {
    if (!c.ready || !c.engine || Busy(c) || c.selected_native_ids.size()+c.selected_ids.size()!=1 ||
        request.at("target")!=Target(c) || request.at("revision")!=c.edit_revision) return false;
    const bool native = !c.selected_native_ids.empty();
    const auto id = native ? c.selected_native_ids.front() : c.selected_ids.front();
    const auto& field = request.at("field");
    const auto& value = request.at("value");
    Command cmd{};
    cmd.world = c.world;
    cmd.id = id;
    bool can_move = true;
    std::size_t slots = MaxCustomDataFloats;
    const std::vector<float>* colors{};
    if (native) {
        const auto it = std::find_if(c.native_edits.begin(),c.native_edits.end(),[&](const auto& e){ return e.id==id; });
        if (it==c.native_edits.end() || it->hidden || !c.engine->NativeAlive(*it)) return false;
        cmd.pose = it->pose;
        can_move = it->can_transform;
        slots = WritableColorSlots(*it);
        colors = &it->custom_data;
    } else {
        if (c.focus!=id || AnyLocked(c,c.selected_ids)) return false;
        const auto& item = Selected(c,id);
        if (!c.engine->Alive(item) || item.item.hidden) return false;
        cmd.pose = item.item.pose;
        cmd.collision = item.item.collision;
        colors = &item.item.custom_data;
    }
    if (field=="position" || field=="rotation" || field=="scale") {
        if (!can_move || !value.is_array() || value.size()!=3) return false;
        auto& v = field=="position" ? cmd.pose.position : field=="rotation" ? cmd.pose.rotation : cmd.pose.scale;
        v = value.get<Vector>();
        if (!cmd.pose.Valid()) return false;
        cmd.action = native ? Action::move_native : Action::move;
    } else if (field=="slot") {
        const auto index = request.at("index").get<std::size_t>();
        if (index>=slots || !value.is_number()) return false;
        cmd.custom_data_index = static_cast<int>(index);
        cmd.custom_data_value = value.get<float>();
        if (!std::isfinite(cmd.custom_data_value)) return false;
        if (ColorSlot(*colors,index)==cmd.custom_data_value) return true;
        cmd.action = native ? Action::set_native_custom_data : Action::set_custom_data;
    } else if (field=="collision" && !native) {
        cmd.action = Action::set_collision;
        cmd.collision = value.get<bool>();
    } else if (field=="hidden" && can_move && value==true) {
        cmd.action = native ? Action::toggle_native_hide : Action::toggle_hide;
    } else return false;
    Execute(c,cmd);
    if (field=="slot") return ColorSlot(*colors,cmd.custom_data_index)==cmd.custom_data_value;
    return true;
}

Json SearchObjects(Context& c, const Json& query) {
    Json res{{"items", Json::array()}, {"page", 0}, {"hasMore", false}, {"scanned", 0}};
    if (!c.ready || !c.engine) return res;
    auto& e = *c.engine;
    const auto filter = query.value("query", std::string{});
    const auto class_filter = query.value("classFilter", std::string{});
    const bool cdo_only = query.value("cdoOnly", false);
    const auto outer_idx = query.value("outerIndex", std::int32_t{-1});
    const std::size_t page = query.value("page", std::size_t{0});
    res["page"] = page;
    const auto total = e.ObjectsCount();
    if (total <= 0) return res;
    Address target_outer{};
    if (outer_idx >= 0) {
        if (outer_idx >= total) return res;
        std::uint32_t oser{};
        try { target_outer = e.ObjectAt(static_cast<std::uint32_t>(outer_idx), oser); } catch (...) {}
        if (!target_outer) return res;
    }
    const std::size_t skip = page * SearchPageSize;
    std::size_t matched{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(25);
    std::int32_t i = 0;
    for (; i < total; ++i) {
        if ((i & 255) == 0 && i > 0 && std::chrono::steady_clock::now() >= deadline) {
            res["hasMore"] = true;
            break;
        }
        std::uint32_t serial{};
        Address obj{};
        try { obj = e.ObjectAt(static_cast<std::uint32_t>(i), serial); } catch (...) { continue; }
        if (!obj) continue;
        if (target_outer) {
            Address obj_outer{};
            try { obj_outer = e.Member<Address>(obj, "object.outer"); } catch (...) { continue; }
            if (obj_outer != target_outer) continue;
        }
        std::string name, type_name;
        try {
            name = e.Name(obj);
            const auto cls = e.Class(obj);
            if (!cls) continue;
            type_name = e.Name(cls);
        } catch (...) { continue; }
        const bool is_cdo = name.starts_with("Default__");
        if (cdo_only && !is_cdo) continue;
        if (!class_filter.empty() && !ContainsAsciiICase(type_name, class_filter)) continue;
        if (!filter.empty() && !ContainsAsciiICase(name, filter) && !ContainsAsciiICase(type_name, filter)) continue;
        if (matched < skip) { ++matched; continue; }
        if (res["items"].size() >= SearchPageSize) { res["hasMore"] = true; break; }
        std::string outer_name;
        try {
            const auto outer = e.Member<Address>(obj, "object.outer");
            if (outer && e.Resolve(e.Pin(outer)) == outer) outer_name = e.Name(outer);
        } catch (...) {}
        res["items"].push_back({{"index", i}, {"name", name}, {"type", type_name}, {"outer", outer_name}, {"cdo", is_cdo}});
        ++matched;
    }
    res["scanned"] = i;
    return res;
}

Json PickUiWidgetsJson(Context& c) {
    Json res{{"available", false}, {"mouseX", 0.0}, {"mouseY", 0.0}, {"scanned", 0}, {"visible", 0}, {"items", Json::array()}};
    if (!c.ready || !c.engine) return res;
    const auto picked = c.engine->PickUiWidgets();
    res["available"] = picked.available;
    res["mouseX"] = picked.mouse_x;
    res["mouseY"] = picked.mouse_y;
    res["scanned"] = picked.scanned;
    res["visible"] = picked.visible;
    for (const auto& h : picked.hits) {
        res["items"].push_back({{"index", h.index}, {"name", h.name}, {"type", h.type}, {"outer", h.outer},
                                {"w", static_cast<int>(std::llround(h.width))},
                                {"h", static_cast<int>(std::llround(h.height))},
                                {"hovered", h.hovered}});
    }
    return res;
}

Json ListWorldActors(Context& c, const Json& query) {
    Json res{{"items", Json::array()}, {"page", 0}, {"hasMore", false}, {"total", 0}};
    if (!c.ready || !c.engine) return res;
    auto& e = *c.engine;
    const auto world = e.World();
    if (!world || !e.HasOffset("level.actors")) return res;
    const auto filter = query.value("query", std::string{});
    const auto class_filter = query.value("classFilter", std::string{});
    const std::size_t page = query.value("page", std::size_t{0});
    res["page"] = page;
    std::vector<Address> levels;
    try {
        const auto levels_prop = e.Property(e.Class(world), {"Levels", "ArrayProperty", sizeof(NativeArray)});
        const auto arr = e.Read<NativeArray>(world + levels_prop.offset);
        if (arr.data && arr.count > 0 && arr.count <= arr.capacity && arr.count <= 2048) {
            for (int li = 0; li < arr.count; ++li) {
                const auto lv = e.Read<Address>(arr.data + static_cast<std::size_t>(li) * sizeof(Address));
                if (lv && e.Resolve(e.Pin(lv)) == lv) levels.push_back(lv);
            }
        }
    } catch (...) {}
    if (levels.empty()) {
        try {
            const auto pl = e.ObjectField(world, "PersistentLevel");
            if (pl && e.Resolve(e.Pin(pl)) == pl) levels.push_back(pl);
        } catch (...) {}
    }
    const std::size_t skip = page * SearchPageSize;
    std::size_t matched{};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(25);
    for (const auto lv : levels) {
        std::string lv_name;
        try { lv_name = e.Name(lv); } catch (...) {}
        NativeArray actors{};
        try { actors = e.Member<NativeArray>(lv, "level.actors"); } catch (...) { continue; }
        if (!actors.data || actors.count <= 0 || actors.count > actors.capacity || actors.count > 100000) continue;
        for (int ai = 0; ai < actors.count; ++ai) {
            if ((ai & 127) == 0 && ai > 0 && std::chrono::steady_clock::now() >= deadline) {
                res["hasMore"] = true;
                res["total"] = matched;
                return res;
            }
            Address actor{};
            try { actor = e.Read<Address>(actors.data + static_cast<std::size_t>(ai) * sizeof(Address)); } catch (...) { continue; }
            if (!actor) continue;
            std::string name, type_name;
            std::int32_t idx{-1};
            try {
                if (e.Resolve(e.Pin(actor)) != actor) continue;
                name = e.Name(actor);
                type_name = e.Name(e.Class(actor));
                idx = e.Member<std::int32_t>(actor, "object.internalIndex");
            } catch (...) { continue; }
            if (idx < 0) continue;
            if (!class_filter.empty() && !ContainsAsciiICase(type_name, class_filter)) continue;
            if (!filter.empty() && !ContainsAsciiICase(name, filter) && !ContainsAsciiICase(type_name, filter)) continue;
            if (matched < skip) { ++matched; continue; }
            if (res["items"].size() < SearchPageSize) {
                res["items"].push_back({{"index", idx}, {"name", name}, {"type", type_name}, {"outer", lv_name}});
            } else {
                res["hasMore"] = true;
            }
            ++matched;
        }
    }
    res["total"] = matched;
    return res;
}

bool ResolveTargetSlice(Context& c, const Json& query, TargetSlice& out, bool require_revision = true) {
    out = {};
    if (!c.ready || !c.engine || Busy(c)) return false;
    auto& engine = *c.engine;
    const auto token = query.value("objectToken", query.value("invokeToken", std::uint64_t{0}));
    Address base_obj{};
    if (token != 0) {
        const auto root_obj = ResolveToken(c, engine, token);
        if (!root_obj) return false;
        const auto wanted = query.value("node", std::string{});
        const auto root_key = engine.Name(engine.Class(root_obj)) + "/" + engine.Name(root_obj);
        if (wanted.empty() || wanted == root_key) {
            base_obj = root_obj;
        } else if (engine.IsA(root_obj, "Actor")) {
            std::vector<Address> components;
            bool t{}, cy{};
            Fields(engine, root_obj, &components, t, &cy, true);
            engine.InspectComponents(root_obj, components);
            for (const auto comp : components) {
                if (!comp || !engine.ValidObject(comp)) continue;
                if (engine.Name(engine.Class(comp)) + "/" + engine.Name(comp) == wanted) { base_obj = comp; break; }
            }
        }
    } else {
        if (c.selected_native_ids.size() + c.selected_ids.size() != 1) return false;
        if (!query.contains("target") || query.at("target") != Target(c)) return false;
        if (require_revision && query.contains("revision") && query.at("revision").get<std::uint64_t>() != c.edit_revision) return false;
        Address actor{};
        std::vector<Address> components;
        if (!c.selected_native_ids.empty()) {
            const auto it = std::find_if(c.native_edits.begin(), c.native_edits.end(),
                [&](const auto& item) { return item.id == c.selected_native_ids.front(); });
            if (it == c.native_edits.end() || !engine.NativeAlive(*it) || IsFastGeo(it->kind)) return false;
            actor = engine.Resolve(it->actor);
            if (const auto comp = engine.Resolve(it->component)) components.push_back(comp);
        } else {
            const auto it = std::find_if(c.items.begin(), c.items.end(),
                [&](const auto& item) { return item.id == c.selected_ids.front(); });
            if (it == c.items.end() || !engine.Alive(*it)) return false;
            actor = engine.Resolve(it->actor);
        }
        if (!actor) return false;
        const auto wanted = query.value("node", std::string{});
        const auto actor_key = engine.Name(engine.Class(actor)) + "/" + engine.Name(actor);
        if (wanted.empty() || wanted == actor_key) {
            base_obj = actor;
        } else {
            bool t{}, cy{};
            Fields(engine, actor, &components, t, &cy, true);
            engine.InspectComponents(actor, components);
            for (const auto comp : components) {
                if (!comp || !engine.ValidObject(comp)) continue;
                if (engine.Name(engine.Class(comp)) + "/" + engine.Name(comp) == wanted) { base_obj = comp; break; }
            }
        }
    }
    if (!base_obj) return false;
    try { base_obj = engine.Resolve(engine.Pin(base_obj)); } catch (...) { return false; }
    if (!base_obj) return false;
    TargetSlice cur{base_obj, engine.Class(base_obj), base_obj, 0, false, false, 0, 0,
                    engine.Name(base_obj), engine.Name(engine.Class(base_obj)), engine.Path(base_obj)};
    if (query.contains("path") && query.at("path").is_array()) {
        std::size_t depth{};
        for (const auto& hop : query.at("path")) {
            if (++depth > MaxRefDepth) return false;
            if (!hop.is_string() || hop.get_ref<const std::string&>().empty()) return false;
            Json unused;
            if (!StepSlice(engine, cur, hop.get_ref<const std::string&>(), unused)) return false;
        }
    }
    out = std::move(cur);
    return true;
}

Json OpenObjectAction(Context& c, const Json& query) {
    Json res{{"ok", false}, {"clipboard", query.value("clipboard", false)},
             {"openMethod", query.value("openMethod", std::string{})}};
    if (!c.ready || !c.engine) return res;
    auto& e = *c.engine;
    Address obj{};
    if (query.contains("index") && query.at("index").is_number_integer()) {
        const auto idx = query.at("index").get<std::int64_t>();
        if (idx >= 0 && idx < e.ObjectsCount()) {
            std::uint32_t serial{};
            obj = e.ObjectAt(static_cast<std::uint32_t>(idx), serial);
        }
    } else if (query.value("cdo", false)) {
        TargetSlice slice;
        if (ResolveTargetSlice(c, query, slice, false) && slice.owner_object && e.HasOffset("class.cdo")) {
            const auto cls = e.Class(slice.owner_object);
            if (cls) {
                const auto cdo = e.Member<Address>(cls, "class.cdo");
                if (cdo && e.Resolve(e.Pin(cdo)) == cdo) obj = cdo;
            }
        }
    } else if (query.contains("pinHop") && query.at("pinHop").is_string()) {
        TargetSlice slice;
        Json unused;
        if (ResolveTargetSlice(c, query, slice, false) &&
            StepSlice(e, slice, query.at("pinHop").get_ref<const std::string&>(), unused) &&
            !slice.is_struct && !slice.is_array && slice.base) {
            obj = slice.base;
        }
    } else if (query.value("pinCurrent", false)) {
        TargetSlice slice;
        if (ResolveTargetSlice(c, query, slice, false) && !slice.is_struct && !slice.is_array && slice.base)
            obj = slice.base;
    }
    if (!obj) return res;
    try {
        if (e.Resolve(e.Pin(obj)) != obj) return res;
        const auto name = e.Name(obj);
        const auto type = e.Name(e.Class(obj));
        const auto tok = PinObjectToken(c, e, obj, type + " / " + name);
        if (!tok) return res;
        res["ok"] = true;
        res["token"] = tok;
        res["name"] = name;
        res["type"] = type;
        res["fullPath"] = e.Path(obj);
    } catch (...) {}
    return res;
}

// --- ProcessEvent Live Call Monitor ---
// Fast path: zero VirtualQuery syscalls and zero std::map lookups on non-matching calls.
bool IsNoisyTickName(std::string_view name) noexcept {
    return name == "ReceiveTick" || name == "Tick" || name == "TickComponent" || name == "K2_Tick" ||
           name == "BlueprintUpdateAnimation" || name == "BlueprintThreadSafeUpdateAnimation" ||
           name == "BlueprintPostEvaluateAnimation" || name == "ReceiveDrawHUD";
}

void RefreshHookCache(Context& c) {
    bool has_fn = false;
    for (auto& h : c.inspector_hooks) {
        if (h.fn_name_id != 0) has_fn = true;
        if (h.object.id && c.engine) {
            try { h.object_addr = c.engine->Resolve(h.object); } catch (...) { h.object_addr = 0; }
        } else {
            h.object_addr = 0;
        }
    }
    c.inspector_hook_has_fn_rules = has_fn;
}

void ANOMALY_CALL OnProcessEvent(void* raw, std::uintptr_t object, std::uintptr_t function, void* parameters) noexcept {
    auto& c = *static_cast<Context*>(raw);
    if (c.inspector_hook_paused || c.inspector_hooks.empty() || !c.engine || !object || !function) return;
    std::uint32_t fn_id{};
    bool fn_id_loaded = false;
    auto& e = *c.engine;
    const auto ensure_fn_id = [&]() noexcept -> bool {
        if (fn_id_loaded) return fn_id != 0;
        fn_id_loaded = true;
        if (!ReadU32Raw(function + c.inspector_hook_name_offset, &fn_id)) fn_id = 0;
        return fn_id != 0;
    };
    try {
        for (auto& hook : c.inspector_hooks) {
            if (hook.fn_name_id == 0) {
                // Whole-object wildcard watch: single pointer compare (~0.3 ns, zero syscalls).
                if (!hook.object_addr || object != hook.object_addr) continue;
            } else {
                if (hook.object.id) {
                    if (!hook.object_addr || object != hook.object_addr) continue;
                }
                if (!ensure_fn_id() || hook.fn_name_id != fn_id) continue;
                if (!hook.object.id && !hook.owner.empty()) {
                    if (!e.IsA(object, hook.owner)) continue;
                }
            }
            // Look up or populate cached UFunction metadata so matching calls do zero reflection re-walks.
            auto fit = c.inspector_hook_fn_cache.find(function);
            if (fit == c.inspector_hook_fn_cache.end()) {
                if (c.inspector_hook_fn_cache.size() >= 256) c.inspector_hook_fn_cache.clear();
                Context::CachedHookFn cf;
                cf.name = hook.fn_name_id != 0 ? hook.method : e.Name(function);
                cf.ignored_tick = IsNoisyTickName(cf.name);
                std::uint16_t ps{}, ro{};
                std::vector<MethodParam> parsed;
                std::optional<MethodParam> rp;
                std::string rl, pstr;
                bool callable{};
                if (ParseMethodParams(e, function, ps, ro, parsed, rp, rl, pstr, callable) && ps <= 512) {
                    cf.parms_size = ps;
                    for (const auto& p : parsed) {
                        if (cf.params.size() >= 12) break;
                        if (!IsCallableParamType(p.type, p.size) || p.offset + p.size > static_cast<int>(ps)) continue;
                        cf.params.push_back({p.name, p.type, p.offset, p.size, p.bool_byte, p.bool_mask, p.enum_obj});
                    }
                }
                fit = c.inspector_hook_fn_cache.emplace(function, std::move(cf)).first;
            }
            const auto& cf = fit->second;
            if (hook.fn_name_id == 0 && c.inspector_hook_ignore_tick && cf.ignored_tick) continue;
            ++hook.hits;
            // Rate-limit detailed event string capture to 8 events per game tick so combat storms never lag the Game thread.
            const auto tick = e.TickSequence();
            if (tick != c.inspector_hook_frame_tick) {
                c.inspector_hook_frame_tick = tick;
                c.inspector_hook_frame_logged = 0;
            }
            if (c.inspector_hook_frame_logged >= 8) continue;
            ++c.inspector_hook_frame_logged;
            Context::HookEvent ev;
            ev.seq = ++c.inspector_hook_seq;
            ev.tick = tick;
            std::uint32_t raw_idx{};
            if (ReadU32Raw(object + c.inspector_hook_index_offset, &raw_idx))
                ev.object_index = static_cast<std::int32_t>(raw_idx);
            ev.object = hook.object_label.empty() ? e.Name(object) : hook.object_label;
            ev.type = hook.owner.empty() ? e.Name(e.Class(object)) : hook.owner;
            ev.method = cf.name;
            if (parameters && !cf.params.empty() && cf.parms_size > 0 && cf.parms_size <= 512) {
                std::array<std::uint8_t, 512> snap_parms{};
                if (ReadBytesRaw(reinterpret_cast<Address>(parameters), snap_parms.data(), cf.parms_size)) {
                    for (const auto& p : cf.params) {
                        if (!ev.args.empty()) ev.args += ", ";
                        MethodParam mp;
                        mp.name = p.name; mp.type = p.type; mp.offset = p.offset; mp.size = p.size;
                        mp.bool_byte = p.bool_byte; mp.bool_mask = p.bool_mask; mp.enum_obj = p.enum_obj;
                        const auto formatted = FormatPodValue(e, mp, snap_parms.data() + p.offset, &c);
                        ev.args += p.name + "=" + formatted;
                        Context::HookArgCap cap;
                        cap.name = p.name;
                        cap.type = p.type;
                        if (p.type == "Enum" || p.type == "uint8") {
                            mp.enum_obj = 0;
                            cap.raw = FormatPodValue(e, mp, snap_parms.data() + p.offset, &c);
                        } else if (p.type == "UObject*" || p.type == "UClass*") {
                            Address ref{};
                            std::memcpy(&ref, snap_parms.data() + p.offset, sizeof(ref));
                            if (ref && !(ref & (alignof(Address) - 1))) {
                                std::uint32_t ridx{};
                                if (ReadU32Raw(ref + c.inspector_hook_index_offset, &ridx))
                                    cap.obj_index = static_cast<std::int32_t>(ridx);
                                if (p.type == "UClass*") {
                                    try { cap.raw = e.Name(ref); } catch (...) {}
                                }
                            }
                        } else if (p.type == "WeakObject" && e.HasOffset("weak.index") && e.HasOffset("weak.serial")) {
                            std::int32_t wi{}, ws{};
                            std::memcpy(&wi, snap_parms.data() + p.offset + e.Offset("weak.index"), 4);
                            std::memcpy(&ws, snap_parms.data() + p.offset + e.Offset("weak.serial"), 4);
                            if (wi >= 0 && ws != 0) cap.obj_index = wi;
                        } else {
                            cap.raw = formatted;
                        }
                        ev.arg_values.push_back(std::move(cap));
                    }
                }
            }
            if (c.inspector_hook_log.size() >= 120) c.inspector_hook_log.pop_front();
            c.inspector_hook_log.push_back(std::move(ev));
        }
    } catch (...) {}
}

void EnsureHookSubscription(Context& c) {
    if (!c.inspector_pe) return;
    if (!c.inspector_hooks.empty() && !c.inspector_pe_sub.id) {
        if (c.inspector_pe->subscribe)
            static_cast<void>(c.inspector_pe->subscribe(c.inspector_pe->user, OnProcessEvent, &c, &c.inspector_pe_sub));
    } else if (c.inspector_hooks.empty() && c.inspector_pe_sub.id) {
        if (c.inspector_pe->unsubscribe)
            static_cast<void>(c.inspector_pe->unsubscribe(c.inspector_pe->user, c.inspector_pe_sub));
        c.inspector_pe_sub = {};
    }
}

Json HooksJson(Context& c) {
    RefreshHookCache(c);
    Json rules = Json::array();
    for (const auto& h : c.inspector_hooks) {
        std::int32_t obj_idx = -1;
        if (h.object_addr && c.engine) {
            try { obj_idx = c.engine->Member<std::int32_t>(h.object_addr, "object.internalIndex"); } catch (...) {}
        }
        rules.push_back({{"id", h.id}, {"owner", h.owner}, {"method", h.method},
                         {"objectLabel", h.object_label}, {"objectIndex", obj_idx}, {"hits", h.hits}});
    }
    Json events = Json::array();
    for (const auto& ev : c.inspector_hook_log) {
        Json arg_vals = Json::array();
        for (const auto& av : ev.arg_values) {
            std::uint64_t tok{};
            if (av.obj_index >= 0 && c.engine && av.obj_index < c.engine->ObjectsCount()) {
                try {
                    std::uint32_t ser{};
                    if (const auto aobj = c.engine->ObjectAt(static_cast<std::uint32_t>(av.obj_index), ser)) {
                        const auto h = c.engine->Pin(aobj);
                        for (const auto& p : c.inspector_pinned) {
                            if (p.handle.id == h.id && p.handle.generation == h.generation) { tok = p.token; break; }
                        }
                    }
                } catch (...) {}
            }
            arg_vals.push_back(Json::array({av.name, av.type, av.raw, tok}));
        }
        events.push_back({{"seq", ev.seq}, {"tick", ev.tick}, {"objectIndex", ev.object_index},
                          {"object", ev.object}, {"type", ev.type}, {"method", ev.method},
                          {"args", ev.args}, {"argValues", std::move(arg_vals)}});
    }
    return {{"available", c.inspector_pe != nullptr}, {"paused", c.inspector_hook_paused},
            {"ignoreTick", c.inspector_hook_ignore_tick},
            {"rules", std::move(rules)}, {"events", std::move(events)}};
}

bool HandleHookAction(Context& c, std::string_view action, const Json& query) {
    if (!c.engine) return false;
    auto& e = *c.engine;
    PruneStateForGeneration(c, e);
    c.inspector_hook_name_offset = e.Offset("object.name");
    c.inspector_hook_index_offset = e.Offset("object.internalIndex");
    if (action == "hook_add") {
        if (!c.inspector_pe || c.inspector_hooks.size() >= 16) return false;
        const auto owner = query.value("owner", std::string{});
        const auto method = query.value("method", std::string{});
        const bool obj_only = query.value("objectOnly", true);
        if (method.empty()) return false;
        Handle obj_handle{};
        Address obj_addr{};
        std::string obj_label;
        std::uint32_t fn_id{};
        if (method == "*") {
            TargetSlice slice;
            if (!ResolveTargetSlice(c, query, slice, false) || slice.is_struct || slice.is_array || !slice.base)
                return false;
            obj_handle = e.Pin(slice.base);
            if (!obj_handle.id) return false;
            obj_addr = slice.base;
            obj_label = slice.name;
            fn_id = 0;
        } else {
            if (const auto found = e.FindNameId(method)) fn_id = (*found)[0];
            if (!fn_id) {
                TargetSlice slice;
                if (ResolveTargetSlice(c, query, slice, false) && !slice.is_struct && !slice.is_array && slice.base) {
                    std::vector<Address> chain; bool trunc{};
                    for (const auto fn : e.CollectClassFunctions(e.Class(slice.base), chain, trunc)) {
                        if (e.Name(fn) == method) { fn_id = e.Member<std::uint32_t>(fn, "object.name"); break; }
                    }
                }
            }
            if (!fn_id) return false;
            if (obj_only) {
                TargetSlice slice;
                if (ResolveTargetSlice(c, query, slice, false) && !slice.is_struct && !slice.is_array && slice.base) {
                    obj_handle = e.Pin(slice.base);
                    obj_addr = slice.base;
                    obj_label = slice.name;
                }
            }
        }
        for (const auto& existing : c.inspector_hooks) {
            if (existing.fn_name_id == fn_id && existing.owner == owner &&
                existing.object.id == obj_handle.id && existing.object.generation == obj_handle.generation)
                return true;
        }
        c.inspector_hooks.push_back({++c.inspector_hook_next_id, owner, method, fn_id, obj_handle, obj_addr, std::move(obj_label), 0});
        RefreshHookCache(c);
        EnsureHookSubscription(c);
        return true;
    }
    if (action == "hook_remove") {
        const auto id = query.value("id", std::uint64_t{0});
        const auto it = std::find_if(c.inspector_hooks.begin(), c.inspector_hooks.end(), [&](const auto& h) { return h.id == id; });
        if (it == c.inspector_hooks.end()) return false;
        c.inspector_hooks.erase(it);
        RefreshHookCache(c);
        EnsureHookSubscription(c);
        return true;
    }
    if (action == "hook_clear") {
        c.inspector_hook_log.clear();
        for (auto& h : c.inspector_hooks) h.hits = 0;
        if (!query.value("logOnly", true)) {
            c.inspector_hooks.clear();
            c.inspector_hook_fn_cache.clear();
            c.inspector_hook_has_fn_rules = false;
            EnsureHookSubscription(c);
        }
        return true;
    }
    if (action == "hook_pause") {
        if (query.contains("paused")) c.inspector_hook_paused = query.at("paused").get<bool>();
        if (query.contains("ignoreTick")) c.inspector_hook_ignore_tick = query.at("ignoreTick").get<bool>();
        return true;
    }
    return false;
}

Json SlicePropertyRows(Json&& all_rows, const Json& query,
                       std::size_t& out_page, std::size_t& out_pages, std::size_t& out_total) {
    out_page = 0; out_pages = 1; out_total = 0;
    if (!all_rows.is_array()) return Json::array();
    const auto filter = query.value("filter", std::string{});
    const bool pinned_only = query.value("pinnedOnly", false);
    std::unordered_set<std::string> pinned_set;
    if (query.contains("pinned") && query.at("pinned").is_array()) {
        for (const auto& item : query.at("pinned")) {
            if (item.is_string()) pinned_set.insert(item.get<std::string>());
        }
    }
    std::vector<std::size_t> pinned_idx, normal_idx;
    pinned_idx.reserve(pinned_set.size());
    normal_idx.reserve(all_rows.size());
    for (std::size_t i = 0; i < all_rows.size(); ++i) {
        const auto& r = all_rows[i];
        const auto& rname = r.at(0).get_ref<const std::string&>();
        const bool is_pinned = !pinned_set.empty() && pinned_set.contains(rname);
        if (pinned_only && !is_pinned) continue;
        if (!filter.empty()) {
            const auto& rtype = r.at(1).get_ref<const std::string&>();
            bool match = ContainsAsciiICase(rname, filter) || ContainsAsciiICase(rtype, filter);
            if (!match) {
                const auto& rv = r.at(2);
                const std::string vs = rv.is_string() ? rv.get_ref<const std::string&>() : rv.dump();
                match = ContainsAsciiICase(vs, filter);
            }
            if (!match) continue;
        }
        if (is_pinned) pinned_idx.push_back(i);
        else normal_idx.push_back(i);
    }
    std::vector<std::size_t> ordered;
    ordered.reserve(pinned_idx.size() + normal_idx.size());
    ordered.insert(ordered.end(), pinned_idx.begin(), pinned_idx.end());
    ordered.insert(ordered.end(), normal_idx.begin(), normal_idx.end());
    out_total = ordered.size();
    out_pages = std::max<std::size_t>(1, (out_total + PropsPageSize - 1) / PropsPageSize);
    out_page = std::min(query.value("propPage", std::size_t{0}), out_pages - 1);
    const auto start = out_page * PropsPageSize;
    const auto end = std::min(out_total, start + PropsPageSize);
    Json sliced = Json::array();
    for (std::size_t i = start; i < end; ++i) sliced.push_back(std::move(all_rows[ordered[i]]));
    return sliced;
}

Json SliceMethods(const Json& all_methods, std::string_view active_type, const Json& query,
                  std::size_t& out_page, std::size_t& out_pages, std::size_t& out_total) {
    out_page = 0; out_pages = 1; out_total = 0;
    if (!all_methods.is_array()) return Json::array();
    const auto filter = query.value("filter", std::string{});
    const bool own_only = query.value("ownOnly", false);
    const bool callable_only = query.value("callableOnly", false);
    std::vector<std::size_t> matched;
    matched.reserve(all_methods.size());
    for (std::size_t i = 0; i < all_methods.size(); ++i) {
        const auto& m = all_methods[i];
        const auto& mname = m.at(0).get_ref<const std::string&>();
        const auto& mowner = m.at(1).get_ref<const std::string&>();
        const auto& mret = m.at(2).get_ref<const std::string&>();
        const auto& mparams = m.at(3).get_ref<const std::string&>();
        const bool callable = m.size() > 5 && m.at(5).is_boolean() && m.at(5).get<bool>();
        if (own_only && !active_type.empty() && mowner != active_type) continue;
        if (callable_only && !callable) continue;
        if (!filter.empty() &&
            !ContainsAsciiICase(mname, filter) && !ContainsAsciiICase(mowner, filter) &&
            !ContainsAsciiICase(mret, filter) && !ContainsAsciiICase(mparams, filter)) continue;
        matched.push_back(i);
    }
    out_total = matched.size();
    out_pages = std::max<std::size_t>(1, (out_total + MethodsPageSize - 1) / MethodsPageSize);
    out_page = std::min(query.value("methodPage", std::size_t{0}), out_pages - 1);
    const auto start = out_page * MethodsPageSize;
    const auto end = std::min(out_total, start + MethodsPageSize);
    Json sliced = Json::array();
    for (std::size_t i = start; i < end; ++i) sliced.push_back(all_methods[matched[i]]);
    return sliced;
}

Json ObjectMetaJson(Engine& e, Address obj) {
    Json meta = Json::object();
    if (!obj) return meta;
    try {
        if (e.Resolve(e.Pin(obj)) != obj) return meta;
        meta["index"] = e.Member<std::int32_t>(obj, "object.internalIndex");
        std::string outer_name;
        std::int32_t outer_idx = -1;
        try {
            const auto outer = e.Member<Address>(obj, "object.outer");
            if (outer && e.Resolve(e.Pin(outer)) == outer) {
                outer_name = e.Name(outer);
                outer_idx = e.Member<std::int32_t>(outer, "object.internalIndex");
            }
        } catch (...) {}
        meta["outerName"] = std::move(outer_name);
        meta["outerIndex"] = outer_idx;
        const auto cls = e.Class(obj);
        std::int32_t cls_idx = -1;
        Json chain = Json::array();
        if (cls) {
            try {
                if (e.Resolve(e.Pin(cls)) == cls)
                    cls_idx = e.Member<std::int32_t>(cls, "object.internalIndex");
            } catch (...) {}
            std::unordered_set<Address> seen;
            for (auto cur = cls; cur && chain.size() < 16 && seen.insert(cur).second;) {
                std::string cname;
                std::int32_t cidx = -1;
                try {
                    cname = e.Name(cur);
                    if (e.Resolve(e.Pin(cur)) == cur)
                        cidx = e.Member<std::int32_t>(cur, "object.internalIndex");
                } catch (...) { break; }
                if (!cname.empty()) chain.push_back(Json::array({std::move(cname), cidx}));
                try { cur = e.Member<Address>(cur, "struct.super"); } catch (...) { break; }
            }
        }
        meta["classIndex"] = cls_idx;
        meta["superChain"] = std::move(chain);
    } catch (...) {}
    return meta;
}

Json Snapshot(Context& c, const Json& query = Json::object()) {
    if (!c.ready || !c.engine) return {{"state","waiting"}};
    auto& engine = *c.engine;
    const auto req_token = query.value("objectToken", query.value("invokeToken", std::uint64_t{0}));
    const bool standalone_mode = query.contains("objectToken") && query.at("objectToken").get<std::uint64_t>() != 0;

    Address actor{};
    std::vector<Address> components;
    Json nodes = Json::array();
    Json controls = Json::object();
    std::string asset;
    Json target_json = Json::object();
    const Json stale{{"state","stale"}};
    bool same = false;

    if (standalone_mode) {
        std::string tok_label;
        const auto root_obj = ResolveToken(c, engine, req_token, &tok_label);
        if (!root_obj) return {{"state","stale"},{"objectToken",req_token}};
        target_json = {{"token", req_token}};
        same = true;
        actor = root_obj;
        asset = engine.Path(root_obj);
        if (asset.empty()) asset = tok_label;
    } else {
        const auto count = c.selected_ids.size() + c.selected_native_ids.size();
        if (count != 1) return {{"state", count ? "multiple" : "empty"}};
        target_json = Target(c);
        same = query.contains("target") && query.at("target") == target_json;
        if (!c.selected_native_ids.empty()) {
            const auto it = std::find_if(c.native_edits.begin(), c.native_edits.end(),
                [&](const auto& item) { return item.id == c.selected_native_ids.front(); });
            if (it == c.native_edits.end() || !engine.NativeAlive(*it)) return stale;
            asset = it->asset;
            controls = {{"pose",it->pose},{"original",it->original_pose},{"colors",it->custom_data},
                        {"originalColors",it->original_custom_data},{"slots",WritableColorSlots(*it)},
                        {"move",it->can_transform},{"locked",it->hidden}};
            if (!IsFastGeo(it->kind)) {
                actor = engine.Resolve(it->actor);
                components.push_back(engine.Resolve(it->component));
            }
            const auto kind = IsFastGeo(it->kind) ? (IsIsmNative(it->kind) ? "FastGeo ISM" : "FastGeo") :
                              (IsIsmNative(it->kind) ? "ISM" : "StaticMesh");
            nodes.push_back({{"name",kind},{"type","selection"},{"rows",Json::array({
                {"InstanceIndex","int",it->instance_index},{"Position","Vector",it->pose.position},
                {"Rotation","Rotator",it->pose.rotation},{"Scale","Vector",it->pose.scale},
                {"ScaleSigns","Vector",it->scale_signs},{"Hidden","bool",it->hidden},
                {"Group","uint",it->group},{"CustomData","float[]",it->custom_data}
            })}});
        } else {
            const auto it = std::find_if(c.items.begin(), c.items.end(),
                [&](const auto& item) { return item.id == c.selected_ids.front(); });
            if (it == c.items.end() || !engine.Alive(*it)) return stale;
            asset = it->item.asset;
            controls = {{"pose",it->item.pose},{"colors",it->item.custom_data},{"slots",MaxCustomDataFloats},
                        {"move",true},{"collision",it->item.collision},{"locked",it->item.locked || it->item.hidden}};
            actor = engine.Resolve(it->actor);
        }
    }

    bool truncated{}, cycle{}, methods_truncated{};
    std::size_t page{}, pages{1};
    std::size_t prop_page{}, prop_pages{1}, prop_total{};
    std::size_t method_page{}, method_pages{1}, method_total{};
    const auto wanted = same ? query.value("node", std::string{}) : std::string{};
    const auto tab = query.value("tab", std::string{"properties"});
    const bool want_methods = tab == "methods";
    const auto invoke_token = (!standalone_mode && same) ? req_token : std::uint64_t{0};
    std::vector<std::string> ref_path;
    if (same && query.contains("path") && query.at("path").is_array()) {
        for (const auto& hop : query.at("path")) {
            if (ref_path.size() >= MaxRefDepth) break;
            if (hop.is_string() && !hop.get_ref<const std::string&>().empty())
                ref_path.push_back(hop.get<std::string>());
        }
    }
    const bool viewing_ref = invoke_token != 0 || !ref_path.empty();
    Address base_obj{};
    if (actor) {
        const auto root = nodes.size();
        const auto name = engine.Name(actor), type = engine.Name(engine.Class(actor));
        const bool is_actor = wanted.empty() || wanted == type + "/" + name;
        if (is_actor) base_obj = actor;
        const bool read_actor = is_actor && !viewing_ref && !want_methods;
        auto rows = Fields(engine, actor, &components, truncated, &cycle, !read_actor, 0, &c);
        if (read_actor) rows = SlicePropertyRows(std::move(rows), query, prop_page, prop_pages, prop_total);
        nodes.push_back({{"name",name},{"type",type},{"loaded",is_actor},{"rows",std::move(rows)}});
        if (!standalone_mode || engine.IsA(actor, "Actor"))
            engine.InspectComponents(actor, components);
        pages = std::max<std::size_t>(1, (components.size() + PageSize - 1) / PageSize);
        if (same) page = std::min(query.value("page", std::size_t{}), pages - 1);
        std::vector<Address> included;
        for (auto i = page * PageSize; i < std::min(components.size(), (page + 1) * PageSize); ++i) {
            const auto comp = components[i];
            if (!comp || !engine.ValidObject(comp)) continue;
            included.push_back(comp);
            const auto component_name = engine.Name(comp), component_type = engine.Name(engine.Class(comp));
            const bool is_comp = wanted == component_type + "/" + component_name;
            if (is_comp) base_obj = comp;
            const bool load = is_comp && !viewing_ref && !want_methods;
            auto comp_rows = load ? Fields(engine, comp, nullptr, truncated, &cycle, false, 0, &c) : Json::array();
            if (load) comp_rows = SlicePropertyRows(std::move(comp_rows), query, prop_page, prop_pages, prop_total);
            nodes.push_back({{"name",component_name},{"type",component_type},{"loaded",is_comp},
                {"rows",std::move(comp_rows)}});
        }
        std::unordered_map<Address, std::optional<Field>> parents;
        for (std::size_t i = 0; i < included.size(); ++i) {
            auto parent = root;
            try {
                const auto cls = engine.Class(included[i]);
                auto [entry, inserted] = parents.try_emplace(cls);
                if (inserted) entry->second = engine.Property(cls, {"AttachParent", "ObjectProperty", sizeof(Address)});
                const auto attached = entry->second ? engine.Read<Address>(included[i] + entry->second->offset) : Address{};
                const auto found = std::find(included.begin(), included.end(), attached);
                if (found != included.end() && attached != included[i]) parent = root + 1 + (found - included.begin());
            } catch (...) {}
            nodes[root + 1 + i]["parent"] = parent;
        }
    }
    Json out{{"state","ready"},{"target",target_json},{"revision",c.edit_revision},{"controls",controls},
             {"page",page},{"pages",pages},{"cycle",cycle},{"busy",Busy(c)},{"asset",asset},
             {"nodes",std::move(nodes)},{"truncated",truncated},{"tab",want_methods ? "methods" : "properties"},
             {"path",ref_path},{"invokeToken",invoke_token},{"objectToken",standalone_mode ? req_token : std::uint64_t{0}}};
    if (viewing_ref) {
        Json trail = Json::array();
        TargetSlice cur{};
        bool broken = false;
        std::string from_invoke;
        if (invoke_token != 0) {
            const auto inv_obj = ResolveToken(c, engine, invoke_token, &from_invoke);
            if (!inv_obj) broken = true;
            else cur = {inv_obj, engine.Class(inv_obj), inv_obj, 0, false, false, 0, 0,
                        engine.Name(inv_obj), engine.Name(engine.Class(inv_obj)), engine.Path(inv_obj)};
        } else if (base_obj) {
            cur = {base_obj, engine.Class(base_obj), base_obj, 0, false, false, 0, 0,
                   engine.Name(base_obj), engine.Name(engine.Class(base_obj)), engine.Path(base_obj)};
        } else {
            broken = true;
        }
        for (const auto& hop : ref_path) {
            if (broken) break;
            Json entry;
            if (!StepSlice(engine, cur, hop, entry)) { broken = true; break; }
            trail.push_back(std::move(entry));
        }
        Json ref_json{{"broken",broken},{"trail",std::move(trail)},{"isStruct",cur.is_struct},{"isArray",cur.is_array}};
        if (!from_invoke.empty()) ref_json["fromInvoke"] = std::move(from_invoke);
        if (!broken) {
            ref_json["name"] = cur.name;
            ref_json["type"] = cur.type;
            ref_json["fullPath"] = cur.full_path;
            if (cur.is_array) {
                std::size_t ap{}, aps{1}, ac{};
                std::string etype;
                const auto req_page = query.value("arrayPage", std::size_t{0});
                if (cur.container_kind == ContainerKind::map) {
                    ref_json["containerKind"] = "map";
                    ref_json["rows"] = ReadMapRows(engine, cur.array_prop, cur.array_addr, req_page, ap, aps, ac, etype, &c);
                } else if (cur.container_kind == ContainerKind::set) {
                    ref_json["containerKind"] = "set";
                    ref_json["rows"] = ReadSetRows(engine, cur.array_prop, cur.array_addr, req_page, ap, aps, ac, etype, &c);
                } else if (cur.container_kind == ContainerKind::fixed_array) {
                    ref_json["containerKind"] = "fixed";
                    ref_json["rows"] = ReadFixedArrayRows(engine, cur.array_prop, cur.array_addr, cur.fixed_dim, req_page, ap, aps, ac, etype, &c);
                } else {
                    ref_json["containerKind"] = "array";
                    ref_json["rows"] = ReadArrayRows(engine, cur.array_prop, cur.array_addr, req_page, ap, aps, ac, etype, &c);
                }
                ref_json["arrayPage"] = ap;
                ref_json["arrayPages"] = aps;
                ref_json["arrayCount"] = ac;
                ref_json["elemType"] = etype;
                ref_json["methods"] = Json::array();
            } else if (want_methods) {
                ref_json["rows"] = Json::array();
                if (!cur.is_struct && cur.base) {
                    const auto all_m = Methods(c, engine, cur.base, methods_truncated);
                    ref_json["methods"] = SliceMethods(all_m, cur.type, query, method_page, method_pages, method_total);
                } else {
                    ref_json["methods"] = Json::array();
                }
            } else {
                bool ref_truncated{}, ref_cycle{};
                auto all_ref_rows = FieldsForStruct(engine, cur.base, cur.struct_type,
                                                   cur.is_struct ? Address{} : cur.base,
                                                   true, nullptr, ref_truncated, &ref_cycle, false, 0, &c);
                ref_json["rows"] = SlicePropertyRows(std::move(all_ref_rows), query, prop_page, prop_pages, prop_total);
                out["truncated"] = ref_truncated;
                out["cycle"] = ref_cycle;
            }
            out["modifiedProps"] = ModifiedPropsJson(c, engine, cur);
            if (!cur.is_struct && !cur.is_array && cur.base)
                out["objectMeta"] = ObjectMetaJson(engine, cur.base);
        }
        out["ref"] = std::move(ref_json);
    } else {
        if (want_methods) {
            const auto all_m = Methods(c, engine, base_obj, methods_truncated);
            std::string active_type;
            if (base_obj) { try { active_type = engine.Name(engine.Class(base_obj)); } catch (...) {} }
            out["methods"] = SliceMethods(all_m, active_type, query, method_page, method_pages, method_total);
        }
        if (base_obj) {
            TargetSlice base_slice{base_obj, engine.Class(base_obj), base_obj, 0, false, false};
            out["modifiedProps"] = ModifiedPropsJson(c, engine, base_slice);
            out["objectMeta"] = ObjectMetaJson(engine, base_obj);
        } else {
            out["modifiedProps"] = Json::object();
        }
    }
    out["propPage"] = prop_page;
    out["propPages"] = prop_pages;
    out["propTotal"] = prop_total;
    out["methodPage"] = method_page;
    out["methodPages"] = method_pages;
    out["methodTotal"] = method_total;
    out["filter"] = query.value("filter", std::string{});
    out["ownOnly"] = query.value("ownOnly", false);
    out["callableOnly"] = query.value("callableOnly", false);
    out["pinnedOnly"] = query.value("pinnedOnly", false);
    if (want_methods) out["methodsTruncated"] = methods_truncated;
    if (query.contains("enumProp") && query.at("enumProp").is_string()) {
        const auto ep_name = query.at("enumProp").get<std::string>();
        TargetSlice eslice;
        if (!ep_name.empty() && ResolveTargetSlice(c, query, eslice, false)) {
            Address target_field{};
            if (eslice.is_array) {
                if (eslice.container_kind == ContainerKind::array && engine.HasOffset("array.inner"))
                    try { target_field = engine.Member<Address>(eslice.array_prop, "array.inner"); } catch (...) {}
                else if (eslice.container_kind == ContainerKind::map && engine.HasOffset("map.valueProp"))
                    try { target_field = engine.Member<Address>(eslice.array_prop, "map.valueProp"); } catch (...) {}
                else if (eslice.container_kind == ContainerKind::fixed_array)
                    target_field = eslice.array_prop;
            } else if (eslice.struct_type) {
                auto f = engine.Member<Address>(eslice.struct_type, "struct.propertyLink");
                std::unordered_set<Address> seen;
                for (; f && seen.size() < 16384 && seen.insert(f).second; f = engine.Member<Address>(f, "property.next")) {
                    if (engine.ReadName(f + engine.Offset("field.name")) == ep_name) { target_field = f; break; }
                }
            }
            if (target_field) {
                try {
                    const auto fkind = engine.ReadName(engine.Member<Address>(target_field, "field.class") + engine.Offset("fieldClass.name"));
                    Address uenum{};
                    if (fkind == "EnumProperty" && engine.HasOffset("enumProp.enum")) uenum = engine.Member<Address>(target_field, "enumProp.enum");
                    else if (fkind == "ByteProperty" && engine.HasOffset("byte.enum")) uenum = engine.Member<Address>(target_field, "byte.enum");
                    if (uenum) {
                        std::vector<std::pair<std::int64_t, std::string>> scratch;
                        if (const auto* entries = GetEnumEntries(&c, engine, uenum, scratch)) {
                            Json opts = Json::array();
                            for (const auto& [ev, ename] : *entries) {
                                if (opts.size() >= 128) break;
                                opts.push_back(Json::array({ev, ename}));
                            }
                            out["enumProp"] = ep_name;
                            out["enumOptions"] = std::move(opts);
                        }
                    }
                } catch (...) {}
            }
        }
    }
    return out;
}

bool WriteReflectedProp(Context& c, const Json& query) {
    TargetSlice slice;
    if (!ResolveTargetSlice(c, query, slice) ||
        !query.contains("prop") || !query.at("prop").is_string() ||
        !query.contains("type") || !query.at("type").is_string() || !query.contains("value")) return false;
    auto& e = *c.engine;
    PruneStateForGeneration(c, e);
    const auto prop_name = query.at("prop").get<std::string>();
    const auto wanted_type = query.at("type").get<std::string>();
    // In-place TArray element or TMap value editing (prop formatted as "[N]" or "[slot] key")
    if (slice.is_array) {
        if (!slice.array_prop || !slice.array_addr || prop_name.size() < 3 || prop_name.front() != '[') return false;
        const auto rbr = prop_name.find(']');
        if (rbr == std::string::npos || rbr <= 1) return false;
        std::size_t idx{};
        try { idx = std::stoull(prop_name.substr(1, rbr - 1)); } catch (...) { return false; }
        Address elem_prop{};
        Address elem_addr{};
        int elem_size{};
        if (slice.container_kind == ContainerKind::array) {
            if (!e.HasOffset("array.inner")) return false;
            elem_prop = e.Member<Address>(slice.array_prop, "array.inner");
            if (!elem_prop) return false;
            elem_size = e.Member<int>(elem_prop, "property.size");
            const auto arr = e.Read<NativeArray>(slice.array_addr);
            if (!arr.data || arr.count <= 0 || arr.count > arr.capacity || idx >= static_cast<std::size_t>(arr.count))
                return false;
            elem_addr = arr.data + idx * static_cast<std::size_t>(elem_size);
        } else if (slice.container_kind == ContainerKind::map) {
            Address kp{}, vp{}; int ks{}, vs{}, vo{}, st{};
            if (!ValidateMapLayout(e, slice.array_prop, kp, vp, ks, vs, vo, st)) return false;
            SparseHeader hdr;
            std::vector<std::uint32_t> flags;
            if (!ReadSparseContainer(e, slice.array_addr, hdr, &flags) || !hdr.data ||
                idx >= static_cast<std::size_t>(std::min<std::int32_t>(hdr.num, 65536)) ||
                (flags[idx >> 5] & (1u << (idx & 31))) == 0) return false;
            elem_prop = vp;
            elem_size = vs;
            elem_addr = hdr.data + idx * static_cast<std::size_t>(st) + vo;
        } else if (slice.container_kind == ContainerKind::fixed_array) {
            if (slice.fixed_dim <= 1 || idx >= static_cast<std::size_t>(slice.fixed_dim)) return false;
            elem_prop = slice.array_prop;
            elem_size = e.Member<int>(elem_prop, "property.size");
            elem_addr = slice.array_addr + idx * static_cast<std::size_t>(elem_size);
        } else {
            return false;
        }
        if (elem_size <= 0 || elem_size > 32) return false;
        const auto fc = e.Member<Address>(elem_prop, "field.class");
        const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
        std::string label = kind;
        if (kind == "StructProperty") {
            const auto structure = e.Member<Address>(elem_prop, "property.struct");
            if (!structure || e.Member<int>(structure, "struct.size") != elem_size) return false;
            label = e.Name(structure);
        }
        if (label != wanted_type) return false;
        if (kind == "StrProperty" && elem_size == static_cast<int>(sizeof(NativeArray))) {
            if (!query.at("value").is_string()) return false;
            return WriteEngineFString(e, elem_addr, query.at("value").get_ref<const std::string&>());
        }
        if (kind == "BoolProperty") {
            const auto byte_off = e.Member<std::uint8_t>(elem_prop, "bool.byteOffset");
            const auto mask = e.Member<std::uint8_t>(elem_prop, "bool.fieldMask");
            if (byte_off >= elem_size || !mask || !query.at("value").is_boolean()) return false;
            const auto cur = e.Read<std::uint8_t>(elem_addr + byte_off);
            const auto next = query.at("value").get<bool>()
                ? static_cast<std::uint8_t>(cur | mask) : static_cast<std::uint8_t>(cur & ~mask);
            return WriteNativeBytes(elem_addr + byte_off, &next, 1);
        }
        if (kind == "ObjectProperty" || kind == "ClassProperty" || kind == "WeakObjectProperty") {
            Address cand{};
            if (query.at("value").is_object() && query.at("value").contains("token") && query.at("value").at("token").is_number_unsigned()) {
                const auto tok = query.at("value").at("token").get<std::uint64_t>();
                if (tok != 0) {
                    cand = ResolveToken(c, e, tok);
                    if (!cand) return false;
                }
            }
            if (!CheckObjectAssignCompatible(e, elem_prop, kind, cand)) return false;
        }
        std::array<std::uint8_t, 32> bytes{};
        for (int i = 0; i < elem_size; ++i) bytes[i] = e.Read<std::uint8_t>(elem_addr + i);
        if (!EncodeValue(c, e, label, query.at("value"), bytes.data(), elem_size)) return false;
        return WriteNativeBytes(elem_addr, bytes.data(), static_cast<std::size_t>(elem_size));
    }
    if (!slice.base || !slice.struct_type) return false;
    const auto extent = e.Member<int>(slice.struct_type, "struct.size");
    auto field = e.Member<Address>(slice.struct_type, "struct.propertyLink");
    std::unordered_set<Address> seen;
    for (; field && seen.size() < 16384 && seen.insert(field).second; field = e.Member<Address>(field, "property.next")) {
        if (e.ReadName(field + e.Offset("field.name")) != prop_name) continue;
        const auto offset = e.Member<int>(field, "property.offset");
        const auto size = e.Member<int>(field, "property.size");
        if (offset < 0 || size <= 0 || size > 32 || offset > extent || size > extent - offset ||
            e.Member<int>(field, "property.arrayDim") != 1) return false;
        const auto fc = e.Member<Address>(field, "field.class");
        const auto kind = e.ReadName(fc + e.Offset("fieldClass.name"));
        std::string label = kind;
        if (kind == "StructProperty") {
            const auto structure = e.Member<Address>(field, "property.struct");
            if (!structure || e.Member<int>(structure, "struct.size") != size) return false;
            label = e.Name(structure);
        }
        if (label != wanted_type) return false;
        const bool track_backup = slice.owner_offset >= 0 && slice.owner_object != 0;
        Handle handle{};
        if (track_backup) {
            handle = e.Pin(slice.owner_object);
            if (!handle.id) return false;
        }
        const int total_offset = slice.owner_offset + offset;
        if (kind == "StrProperty" && size == static_cast<int>(sizeof(NativeArray))) {
            if (!query.at("value").is_string()) return false;
            const auto& new_str = query.at("value").get_ref<const std::string&>();
            const auto old_str = e.ReadFString(slice.base + offset).value_or(std::string{});
            if (!WriteEngineFString(e, slice.base + offset, new_str)) return false;
            if (track_backup) {
                auto bit = std::find_if(c.inspector_field_backups.begin(), c.inspector_field_backups.end(),
                    [&](const auto& b) {
                        return b.object.id == handle.id && b.object.generation == handle.generation &&
                               b.offset == total_offset && b.type == "StrProperty";
                    });
                if (bit == c.inspector_field_backups.end()) {
                    Context::ReflectedBackup b{};
                    b.object = handle; b.prop = prop_name; b.type = "StrProperty";
                    b.offset = total_offset; b.size = size;
                    b.original_value = old_str;
                    if (c.inspector_field_backups.size() >= 512) c.inspector_field_backups.erase(c.inspector_field_backups.begin());
                    c.inspector_field_backups.push_back(std::move(b));
                    bit = std::prev(c.inspector_field_backups.end());
                }
                if (bit->original_value.is_string() && bit->original_value.get_ref<const std::string&>() == new_str)
                    c.inspector_field_backups.erase(bit);
            }
            return true;
        }
        if (kind == "ObjectProperty" || kind == "ClassProperty" || kind == "WeakObjectProperty") {
            Address cand{};
            if (query.at("value").is_object() && query.at("value").contains("token") && query.at("value").at("token").is_number_unsigned()) {
                const auto tok = query.at("value").at("token").get<std::uint64_t>();
                if (tok != 0) {
                    cand = ResolveToken(c, e, tok);
                    if (!cand) return false;
                }
            }
            if (!CheckObjectAssignCompatible(e, field, kind, cand)) return false;
        }
        if (kind == "BoolProperty") {
            const auto byte_off = e.Member<std::uint8_t>(field, "bool.byteOffset");
            const auto mask = e.Member<std::uint8_t>(field, "bool.fieldMask");
            if (byte_off >= size || !mask || !query.at("value").is_boolean()) return false;
            const auto addr = slice.base + offset + byte_off;
            const auto cur = e.Read<std::uint8_t>(addr);
            const bool old_val = (cur & mask) != 0;
            const bool new_val = query.at("value").get<bool>();
            const auto next_byte = new_val ? static_cast<std::uint8_t>(cur | mask) : static_cast<std::uint8_t>(cur & ~mask);
            if (!track_backup) return WriteNativeBytes(addr, &next_byte, 1);
            auto bit = std::find_if(c.inspector_field_backups.begin(), c.inspector_field_backups.end(),
                [&](const auto& b) {
                    return b.object.id == handle.id && b.object.generation == handle.generation &&
                           b.offset == total_offset && b.bool_byte == byte_off && b.bool_mask == mask;
                });
            if (bit == c.inspector_field_backups.end()) {
                Context::ReflectedBackup b{};
                b.object = handle; b.prop = prop_name; b.type = label;
                b.offset = total_offset; b.size = size; b.bool_byte = byte_off; b.bool_mask = mask;
                b.bytes[0] = old_val ? 1 : 0;
                b.original_value = Json(old_val);
                if (c.inspector_field_backups.size() >= 512) c.inspector_field_backups.erase(c.inspector_field_backups.begin());
                c.inspector_field_backups.push_back(std::move(b));
                bit = std::prev(c.inspector_field_backups.end());
            }
            if (!WriteNativeBytes(addr, &next_byte, 1)) return false;
            if (new_val == (bit->bytes[0] != 0)) c.inspector_field_backups.erase(bit);
            return true;
        }
        std::array<std::uint8_t, 32> cur_bytes{};
        for (int i = 0; i < size; ++i) cur_bytes[i] = e.Read<std::uint8_t>(slice.base + offset + i);
        std::array<std::uint8_t, 32> new_bytes = cur_bytes;
        if (!EncodeValue(c, e, label, query.at("value"), new_bytes.data(), size)) return false;
        if (!track_backup) return WriteNativeBytes(slice.base + offset, new_bytes.data(), static_cast<std::size_t>(size));
        auto bit = std::find_if(c.inspector_field_backups.begin(), c.inspector_field_backups.end(),
            [&](const auto& b) {
                return b.object.id == handle.id && b.object.generation == handle.generation &&
                       b.offset == total_offset && b.size == size && b.bool_mask == 0;
            });
        if (bit == c.inspector_field_backups.end()) {
            Context::ReflectedBackup b{};
            b.object = handle; b.prop = prop_name; b.type = label;
            b.offset = total_offset; b.size = size;
            b.bytes = cur_bytes;
            if (label == "IntProperty") { int v{}; std::memcpy(&v, cur_bytes.data(), sizeof(v)); b.original_value = v; }
            else if (label == "ByteProperty") b.original_value = cur_bytes[0];
            else if (label == "Int8Property") { std::int8_t v{}; std::memcpy(&v, cur_bytes.data(), 1); b.original_value = v; }
            else if (label == "Int16Property") { std::int16_t v{}; std::memcpy(&v, cur_bytes.data(), 2); b.original_value = v; }
            else if (label == "UInt16Property") { std::uint16_t v{}; std::memcpy(&v, cur_bytes.data(), 2); b.original_value = v; }
            else if (label == "UInt32Property") { std::uint32_t v{}; std::memcpy(&v, cur_bytes.data(), 4); b.original_value = v; }
            else if (label == "Int64Property") { std::int64_t v{}; std::memcpy(&v, cur_bytes.data(), 8); b.original_value = v; }
            else if (label == "UInt64Property") { std::uint64_t v{}; std::memcpy(&v, cur_bytes.data(), 8); b.original_value = v; }
            else if (label == "FloatProperty") { float v{}; std::memcpy(&v, cur_bytes.data(), sizeof(v)); b.original_value = v; }
            else if (label == "DoubleProperty") { double v{}; std::memcpy(&v, cur_bytes.data(), sizeof(v)); b.original_value = v; }
            else if (label == "Vector" || label == "Rotator") { Vector v{}; std::memcpy(&v, cur_bytes.data(), sizeof(v)); b.original_value = v; }
            else if (label == "LinearColor") { std::array<float, 4> v{}; std::memcpy(&v, cur_bytes.data(), sizeof(v)); b.original_value = v; }
            else if (label == "Color") { b.original_value = std::array<float, 4>{cur_bytes[2]/255.0f, cur_bytes[1]/255.0f, cur_bytes[0]/255.0f, cur_bytes[3]/255.0f}; }
            else if (label == "Vector2D") {
                if (size == 16) { std::array<double, 2> v{}; std::memcpy(&v, cur_bytes.data(), 16); b.original_value = v; }
                else { std::array<float, 2> v{}; std::memcpy(&v, cur_bytes.data(), 8); b.original_value = v; }
            }
            else if (label == "Quat" || label == "Vector4") {
                if (size == 32) { std::array<double, 4> v{}; std::memcpy(&v, cur_bytes.data(), 32); b.original_value = v; }
                else { std::array<float, 4> v{}; std::memcpy(&v, cur_bytes.data(), 16); b.original_value = v; }
            }
            else if (label == "IntPoint") { std::array<std::int32_t, 2> v{}; std::memcpy(&v, cur_bytes.data(), 8); b.original_value = v; }
            else if (label == "IntVector") { std::array<std::int32_t, 3> v{}; std::memcpy(&v, cur_bytes.data(), 12); b.original_value = v; }
            else if (label == "NameProperty") { NativeName n{}; std::memcpy(&n, cur_bytes.data(), sizeof(n)); b.original_value = e.FormatName(n); }
            else if (label == "ObjectProperty" || label == "ClassProperty") {
                Address ref{}; std::memcpy(&ref, cur_bytes.data(), sizeof(ref));
                if (!ref) b.original_value = "null";
                else { try { b.original_value = e.Name(ref); } catch (...) { b.original_value = "object"; } }
            }
            else if (label == "WeakObjectProperty") {
                std::int32_t wi{}, ws{};
                std::memcpy(&wi, cur_bytes.data() + e.Offset("weak.index"), 4);
                std::memcpy(&ws, cur_bytes.data() + e.Offset("weak.serial"), 4);
                const auto ref = ResolveWeakPtr(e, wi, ws);
                if (!ref) b.original_value = (wi < 0 || ws == 0) ? "null" : "stale";
                else { try { b.original_value = e.Name(ref); } catch (...) { b.original_value = "object"; } }
            }
            else if (label == "EnumProperty") {
                if (size == 1) b.original_value = cur_bytes[0];
                else if (size == 2) { std::uint16_t v{}; std::memcpy(&v, cur_bytes.data(), 2); b.original_value = v; }
                else if (size == 4) { std::uint32_t v{}; std::memcpy(&v, cur_bytes.data(), 4); b.original_value = v; }
                else if (size == 8) { std::uint64_t v{}; std::memcpy(&v, cur_bytes.data(), 8); b.original_value = v; }
            }
            if (c.inspector_field_backups.size() >= 512) c.inspector_field_backups.erase(c.inspector_field_backups.begin());
            c.inspector_field_backups.push_back(std::move(b));
            bit = std::prev(c.inspector_field_backups.end());
        }
        if (!WriteNativeBytes(slice.base + offset, new_bytes.data(), static_cast<std::size_t>(size))) return false;
        if (std::memcmp(new_bytes.data(), bit->bytes.data(), static_cast<std::size_t>(size)) == 0)
            c.inspector_field_backups.erase(bit);
        return true;
    }
    return false;
}

bool RestoreBackupEntry(Engine& e, const Context::ReflectedBackup& b) {
    const auto obj = e.Resolve(b.object);
    if (!obj) return false;
    if (b.type == "StrProperty" && b.original_value.is_string()) {
        return WriteEngineFString(e, obj + b.offset, b.original_value.get_ref<const std::string&>());
    }
    if (b.bool_mask) {
        const auto addr = obj + b.offset + b.bool_byte;
        const auto cur = e.Read<std::uint8_t>(addr);
        const auto next = b.bytes[0] ? static_cast<std::uint8_t>(cur | b.bool_mask)
                                     : static_cast<std::uint8_t>(cur & ~b.bool_mask);
        return WriteNativeBytes(addr, &next, 1);
    }
    return WriteNativeBytes(obj + b.offset, b.bytes.data(), static_cast<std::size_t>(b.size));
}

bool RestoreReflectedProp(Context& c, const Json& query) {
    TargetSlice slice;
    if (!ResolveTargetSlice(c, query, slice) || slice.is_array || slice.owner_offset < 0 ||
        !query.contains("prop") || !query.at("prop").is_string()) return false;
    auto& e = *c.engine;
    PruneStateForGeneration(c, e);
    const auto handle = e.Pin(slice.owner_object);
    if (!handle.id) return false;
    const auto extent = e.Member<int>(slice.struct_type, "struct.size");
    const auto prop_name = query.at("prop").get<std::string>();
    const auto it = std::find_if(c.inspector_field_backups.begin(), c.inspector_field_backups.end(),
        [&](const auto& b) {
            return b.object.id == handle.id && b.object.generation == handle.generation &&
                   b.prop == prop_name && b.offset >= slice.owner_offset && b.offset < slice.owner_offset + extent;
        });
    if (it == c.inspector_field_backups.end()) return false;
    if (!RestoreBackupEntry(e, *it)) return false;
    c.inspector_field_backups.erase(it);
    return true;
}

bool RestoreAllReflectedProps(Context& c, const Json& query) {
    TargetSlice slice;
    if (!ResolveTargetSlice(c, query, slice) || slice.is_array || slice.owner_offset < 0) return false;
    auto& e = *c.engine;
    PruneStateForGeneration(c, e);
    const auto handle = e.Pin(slice.owner_object);
    if (!handle.id) return false;
    const auto extent = e.Member<int>(slice.struct_type, "struct.size");
    bool any{}, ok = true;
    for (auto it = c.inspector_field_backups.begin(); it != c.inspector_field_backups.end();) {
        if (it->object.id == handle.id && it->object.generation == handle.generation &&
            it->offset >= slice.owner_offset && it->offset < slice.owner_offset + extent) {
            any = true;
            if (RestoreBackupEntry(e, *it)) it = c.inspector_field_backups.erase(it);
            else { ok = false; ++it; }
        } else ++it;
    }
    return any && ok;
}

Json InvokeReflectedMethod(Context& c, const Json& query) {
    const auto method_name = query.value("method", std::string{});
    const auto owner_name = query.value("owner", std::string{});
    Json res{{"ok", false}, {"method", method_name}, {"value", ""}, {"fault", 0}, {"error", ""}, {"outs", Json::array()}};
    TargetSlice slice;
    if (!ResolveTargetSlice(c, query, slice)) {
        res["error"] = "target_unavailable";
        return res;
    }
    if (slice.is_struct || slice.is_array || !slice.base || method_name.empty() || owner_name.empty()) {
        res["error"] = "invalid_target";
        return res;
    }
    const auto obj = slice.base;
    auto& e = *c.engine;
    const auto type = e.Class(obj);
    if (!type) {
        res["error"] = "missing_class";
        return res;
    }
    std::vector<Address> chain;
    bool trunc{};
    const auto fns = e.CollectClassFunctions(type, chain, trunc);
    Address target_fn{};
    for (const auto fn : fns) {
        try {
            if (e.Name(fn) != method_name) continue;
            const auto outer = e.Member<Address>(fn, "object.outer");
            if (outer && e.Name(outer) == owner_name) { target_fn = fn; break; }
        } catch (...) {}
    }
    if (!target_fn) {
        res["error"] = "method_not_found";
        return res;
    }
    std::uint16_t parms_size{}, ret_offset{};
    std::vector<MethodParam> params;
    std::optional<MethodParam> ret_param;
    std::string ret_label, params_str;
    bool callable{};
    if (!ParseMethodParams(e, target_fn, parms_size, ret_offset, params, ret_param, ret_label, params_str, callable) ||
        !callable) {
        res["error"] = "not_callable";
        return res;
    }
    const auto empty_args = Json::array();
    const auto& args = query.contains("args") && query.at("args").is_array() ? query.at("args") : empty_args;
    if (args.size() != params.size()) {
        res["error"] = "arg_count (" + std::to_string(args.size()) + "/" + std::to_string(params.size()) + ")";
        return res;
    }
    std::vector<std::uint8_t> buf(parms_size, 0);
    std::deque<std::wstring> owned_wstrings;
    std::deque<std::vector<std::uint8_t>> owned_arrays;
    std::vector<Address> input_ptrs;
    const auto encode_fstring = [&](const Json& val, std::uint8_t* dst) -> bool {
        if (!val.is_string()) return false;
        const auto& utf8 = val.get_ref<const std::string&>();
        if (!utf8.empty()) {
            owned_wstrings.push_back(NativeWide(utf8));
            auto& w = owned_wstrings.back();
            if (!w.empty()) {
                const auto count = static_cast<std::int32_t>(w.size() + 1);
                const auto ptr = reinterpret_cast<Address>(w.c_str());
                input_ptrs.push_back(ptr);
                const NativeArray arr{ptr, count, count};
                std::memcpy(dst, &arr, sizeof(arr));
            }
        }
        return true;
    };
    for (std::size_t i = 0; i < params.size(); ++i) {
        const auto& p = params[i];
        const auto bad_label = "bad_arg: " + (p.name.empty() ? ("#" + std::to_string(i)) : p.name) + " (" + p.type + ")";
        if (p.type == "TArray") {
            if (p.is_out) continue;
            if (!args[i].is_array() || args[i].size() > 256) { res["error"] = bad_label; return res; }
            if (!args[i].empty()) {
                if (p.array_elem_size <= 0) { res["error"] = bad_label; return res; }
                owned_arrays.emplace_back(args[i].size() * static_cast<std::size_t>(p.array_elem_size), std::uint8_t{0});
                auto& raw_vec = owned_arrays.back();
                for (std::size_t ei = 0; ei < args[i].size(); ++ei) {
                    auto* elem_dst = raw_vec.data() + ei * static_cast<std::size_t>(p.array_elem_size);
                    bool ok_elem = false;
                    if (p.array_elem_type == "FString")
                        ok_elem = encode_fstring(args[i][ei], elem_dst);
                    else
                        ok_elem = EncodeValue(c, e, p.array_elem_type, args[i][ei], elem_dst, p.array_elem_size,
                                              p.array_elem_bool_byte, p.array_elem_bool_mask, p.array_inner);
                    if (!ok_elem) {
                        res["error"] = "bad_arg: " + p.name + "[" + std::to_string(ei) + "] (" + p.array_elem_type + ")";
                        return res;
                    }
                }
                const auto data_ptr = reinterpret_cast<Address>(raw_vec.data());
                input_ptrs.push_back(data_ptr);
                const auto cnt = static_cast<std::int32_t>(args[i].size());
                const NativeArray arr{data_ptr, cnt, cnt};
                std::memcpy(buf.data() + p.offset, &arr, sizeof(arr));
            }
            continue;
        }
        if (p.type == "FString") {
            if (!encode_fstring(args[i], buf.data() + p.offset)) { res["error"] = bad_label; return res; }
            continue;
        }
        if (p.is_custom_struct) {
            if (!args[i].is_array() || args[i].size() != p.struct_fields.size()) { res["error"] = bad_label; return res; }
            for (std::size_t fi = 0; fi < p.struct_fields.size(); ++fi) {
                const auto& sf = p.struct_fields[fi];
                bool ok_sf = false;
                if (sf.type == "FString")
                    ok_sf = encode_fstring(args[i][fi], buf.data() + p.offset + sf.offset);
                else
                    ok_sf = EncodeValue(c, e, sf.type, args[i][fi], buf.data() + p.offset + sf.offset,
                                        sf.size, sf.bool_byte, sf.bool_mask, sf.prop_field);
                if (!ok_sf) {
                    res["error"] = "bad_arg: " + p.name + "." + sf.name + " (" + sf.type + ")";
                    return res;
                }
            }
            continue;
        }
        if (!EncodeValue(c, e, p.type, args[i], buf.data() + p.offset, p.size, p.bool_byte, p.bool_mask, p.prop_field)) {
            res["error"] = bad_label;
            return res;
        }
    }
    const auto free_fn = e.FreeFn();
    struct HeapRelease {
        Address free_fn{};
        const std::vector<MethodParam>& params;
        const std::optional<MethodParam>& ret_param;
        const std::vector<Address>& input_ptrs;
        const std::vector<std::uint8_t>& buf;
        bool active{};
        void FreeNativeArrayAt(int offset, bool elem_is_fstring = false) const noexcept {
            if (!free_fn || offset < 0 || offset + static_cast<int>(sizeof(NativeArray)) > static_cast<int>(buf.size())) return;
            NativeArray arr{};
            std::memcpy(&arr, buf.data() + offset, sizeof(arr));
            if (!arr.data) return;
            if (std::find(input_ptrs.begin(), input_ptrs.end(), arr.data) != input_ptrs.end()) return;
            if (elem_is_fstring && arr.count > 0 && arr.count <= arr.capacity && arr.count <= 4096) {
                for (int i = 0; i < arr.count; ++i) {
                    NativeArray s{};
                    std::memcpy(&s, reinterpret_cast<const void*>(arr.data + static_cast<std::size_t>(i) * sizeof(NativeArray)), sizeof(s));
                    if (s.data && std::find(input_ptrs.begin(), input_ptrs.end(), s.data) == input_ptrs.end())
                        FreeNativeMemory(free_fn, s.data);
                }
            }
            FreeNativeMemory(free_fn, arr.data);
        }
        void FreeSlot(const MethodParam& p) const noexcept {
            if (!free_fn) return;
            if (p.type == "FString") FreeNativeArrayAt(p.offset, false);
            else if (p.type == "TArray") FreeNativeArrayAt(p.offset, p.array_elem_type == "FString");
            else if (p.is_custom_struct) {
                for (const auto& sf : p.struct_fields) {
                    if (sf.type == "FString") FreeNativeArrayAt(p.offset + sf.offset, false);
                }
            }
        }
        ~HeapRelease() {
            if (!active) return;
            for (const auto& p : params) FreeSlot(p);
            if (ret_param) FreeSlot(*ret_param);
        }
    } release{free_fn, params, ret_param, input_ptrs, buf, false};
    std::uint32_t fault{};
    if (!e.InvokeReflected(obj, target_fn, buf.data(), parms_size, &fault)) {
        res["fault"] = fault;
        if (fault != 0) {
            char hex[16]{};
            std::snprintf(hex, sizeof(hex), "0x%08X", fault);
            res["error"] = std::string("exception ") + hex;
        } else {
            res["error"] = "invoke_rejected";
        }
        return res;
    }
    release.active = true;
    res["ok"] = true;
    const auto resolve_live_obj_slot = [&](std::string_view ptype, const std::uint8_t* src) -> Address {
        Address addr{};
        if (ptype == "UObject*" || ptype == "UClass*") {
            std::memcpy(&addr, src, sizeof(addr));
            if (!addr || (addr & (alignof(Address) - 1))) return 0;
            try { return e.Resolve(e.Pin(addr)) == addr ? addr : 0; } catch (...) { return 0; }
        }
        if (ptype == "WeakObject" && e.HasOffset("weak.index") && e.HasOffset("weak.serial")) {
            std::int32_t idx{}, ser{};
            std::memcpy(&idx, src + e.Offset("weak.index"), 4);
            std::memcpy(&ser, src + e.Offset("weak.serial"), 4);
            return ResolveWeakPtr(e, idx, ser);
        }
        return 0;
    };
    for (const auto& p : params) {
        if (!p.is_out) continue;
        if (p.type == "TArray") {
            res["outs"].push_back(Json::array({p.name, "TArray<" + p.array_elem_type + ">",
                                               FormatReturnArray(c, e, p, buf.data() + p.offset, method_name)}));
        } else {
            Json row = Json::array({p.name, p.type, FormatPodValue(e, p, buf.data() + p.offset, &c)});
            if (const auto out_addr = resolve_live_obj_slot(p.type, buf.data() + p.offset)) {
                try {
                    const auto oname = e.Name(out_addr);
                    const auto otype = e.Name(e.Class(out_addr));
                    const auto otok = PinObjectToken(c, e, out_addr, method_name + "() out " + p.name);
                    if (otok) {
                        row.push_back(otok);
                        row.push_back(oname);
                        row.push_back(otype);
                    }
                } catch (...) {}
            }
            res["outs"].push_back(std::move(row));
        }
    }
    if (ret_param) {
        if (ret_param->type == "TArray") {
            Json arr_card;
            res["value"] = FormatReturnArray(c, e, *ret_param, buf.data() + ret_param->offset, method_name, &arr_card);
            res["retArray"] = std::move(arr_card);
        } else {
            res["value"] = FormatPodValue(e, *ret_param, buf.data() + ret_param->offset, &c);
        }
        if (const auto ret_addr = resolve_live_obj_slot(ret_param->type, buf.data() + ret_param->offset)) {
            try {
                const auto ret_name = e.Name(ret_addr);
                const auto ret_type = e.Name(e.Class(ret_addr));
                const auto tok = PinObjectToken(c, e, ret_addr, method_name + "() -> " + ret_name);
                std::string outer_name;
                try {
                    const auto outer = e.Member<Address>(ret_addr, "object.outer");
                    if (outer && e.Resolve(e.Pin(outer)) == outer) outer_name = e.Name(outer);
                } catch (...) {}
                bool p_trunc{}, p_cycle{};
                Json preview = Json::array();
                try { preview = Fields(e, ret_addr, nullptr, p_trunc, &p_cycle, false, 10); } catch (...) {}
                res["retObject"] = {
                    {"token", tok},
                    {"name", ret_name},
                    {"type", ret_type},
                    {"fullPath", e.Path(ret_addr)},
                    {"outer", outer_name},
                    {"index", e.Member<std::int32_t>(ret_addr, "object.internalIndex")},
                    {"preview", std::move(preview)}
                };
            } catch (...) {}
        }
    } else {
        res["value"] = "void";
    }
    return res;
}

AnomalyStatusV1 ANOMALY_CALL Inspect(void* raw, const AnomalyIpcRequestContextV1* request,
    AnomalyByteSpanV1 input, AnomalyMutableByteSpanV1 output, std::size_t* size) noexcept {
    *size = 0;
    auto& c = *static_cast<Context*>(raw);
    if (!request || std::string_view(request->caller_plugin_id.data, request->caller_plugin_id.size) != "anomaly.object-inspector")
        return {ANOMALY_STATUS_V1_PERMISSION_DENIED};
    if (!c.framework || !c.framework->is_game_thread(c.framework->user)) return {ANOMALY_STATUS_V1_UNAVAILABLE};
    try {
        const auto query = input.size ? Json::parse(input.data, input.data + input.size) : Json::object();
        const auto action = query.value("action", std::string{});
        Json result;
        if (action == "search_objects") {
            result = {{"state", "search"}, {"search", SearchObjects(c, query)}};
        } else if (action == "list_world_actors") {
            result = {{"state", "world_actors"}, {"worldActors", ListWorldActors(c, query)}};
        } else if (action == "pick_ui") {
            result = {{"state", "ui_pick"}, {"uiPick", PickUiWidgetsJson(c)}};
        } else if (action == "open_object") {
            result = {{"state", "opened"}, {"opened", OpenObjectAction(c, query)}};
        } else if (action == "hook_poll") {
            result = {{"state", "hooks"}, {"hooks", HooksJson(c)}};
        } else if (action == "hook_add" || action == "hook_remove" || action == "hook_clear" || action == "hook_pause") {
            const bool ok = HandleHookAction(c, action, query);
            result = {{"state", "hooks"}, {"applied", ok}, {"hooks", HooksJson(c)}};
        } else {
            const bool editing = query.contains("field") || action == "write_prop" ||
                                 action == "restore_prop" || action == "restore_all_props";
            bool applied{};
            Json invoke_result;
            if (query.contains("field")) {
                try { applied = Apply(c, query); } catch (...) { applied = false; }
            } else if (action == "write_prop") {
                try { applied = WriteReflectedProp(c, query); } catch (...) { applied = false; }
            } else if (action == "restore_prop") {
                try { applied = RestoreReflectedProp(c, query); } catch (...) { applied = false; }
            } else if (action == "restore_all_props") {
                try { applied = RestoreAllReflectedProps(c, query); } catch (...) { applied = false; }
            } else if (action == "invoke_method") {
                try { invoke_result = InvokeReflectedMethod(c, query); }
                catch (const std::exception& ex) {
                    invoke_result = {{"ok",false},{"method",query.value("method",std::string{})},{"value",""},{"fault",0},{"error",ex.what()},{"outs",Json::array()}};
                }
                catch (...) {
                    invoke_result = {{"ok",false},{"method",query.value("method",std::string{})},{"value",""},{"fault",0},{"error","exception"},{"outs",Json::array()}};
                }
            }
            result = Snapshot(c, query);
            if (editing) result["applied"] = applied;
            if (!invoke_result.is_null()) result["invokeResult"] = std::move(invoke_result);
        }
        auto bytes = result.dump();
        if (bytes.size() > output.size && result.contains("nodes")) {
            result["oversize"] = true;
            for (auto& node : result["nodes"]) node["rows"] = Json::array();
            if (result.contains("methods")) result["methods"] = Json::array();
            if (result.contains("ref") && result["ref"].is_object()) {
                result["ref"]["rows"] = Json::array();
                result["ref"]["methods"] = Json::array();
            }
            if (result.contains("invokeResult") && result["invokeResult"].is_object()) {
                if (result["invokeResult"].contains("retObject") && result["invokeResult"]["retObject"].is_object())
                    result["invokeResult"]["retObject"]["preview"] = Json::array();
                if (result["invokeResult"].contains("retArray") && result["invokeResult"]["retArray"].is_object())
                    result["invokeResult"]["retArray"]["items"] = Json::array();
            }
            bytes = result.dump();
        }
        if (bytes.size() > output.size) return {ANOMALY_STATUS_V1_BUFFER_TOO_SMALL};
        std::memcpy(output.data, bytes.data(), bytes.size());
        *size = bytes.size();
        return anomaly::sdk::Ok();
    } catch (...) { return {ANOMALY_STATUS_V1_FAILED}; }
}

void Register(Context& c) {
    c.inspector_ipc = Query<AnomalyIpcServiceV1>(c.host, ANOMALY_IPC_SERVICE_V1_ID);
    c.inspector_pe = Query<AnomalyUe5ProcessEventServiceV1>(c.host, ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID);
    if (!c.inspector_ipc || !c.inspector_ipc->register_endpoint || !c.inspector_ipc->unregister_endpoint) return;
    AnomalyIpcEndpointDescriptorV1 spec{sizeof(spec)};
    spec.endpoint_id = Endpoint;
    spec.major_version = 1;
    spec.request_schema = Request;
    spec.response_schema = Response;
    spec.modes = ANOMALY_IPC_MODE_V1_ASYNC_REQUEST;
    spec.affinity = ANOMALY_IPC_AFFINITY_V1_GAME;
    spec.timeout_milliseconds = 1500;
    spec.maximum_request_bytes = MaxEditBytes;
    spec.maximum_response_bytes = MaxBytes;
    spec.maximum_queue_depth = 1;
    c.inspector_ipc->register_endpoint(c.inspector_ipc->user, &spec, Inspect, &c, &c.inspector_endpoint);
}

void Stop(Context& c) {
    if (c.inspector_pe && c.inspector_pe_sub.id && c.inspector_pe->unsubscribe)
        static_cast<void>(c.inspector_pe->unsubscribe(c.inspector_pe->user, c.inspector_pe_sub));
    c.inspector_pe_sub = {};
    c.inspector_hooks.clear();
    c.inspector_hook_log.clear();
    c.inspector_hook_fn_cache.clear();
    c.inspector_seen_names.clear();
    c.inspector_enum_cache.clear();
    c.inspector_hook_has_fn_rules = false;
    c.inspector_pinned.clear();
    c.inspector_field_backups.clear();
    c.inspector_method_cache.clear();
}
}
