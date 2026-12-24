#pragma once
#include "engine.hpp"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <emmintrin.h>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace creative_mode {

// Immutable chunked snapshot shared between Game, Render, and MCP threads.
// Publishing a 180k-item scene copies only ~704 shared_ptr entries (~3 us)
// instead of deep-copying 180,000 LiveItem structs (~50+ ms).
class SceneSnapshot {
public:
    static constexpr std::size_t ChunkShift = 8;
    static constexpr std::size_t ChunkSize = std::size_t{1} << ChunkShift;
    static constexpr std::size_t ChunkMask = ChunkSize - 1;
    using Chunk = std::vector<LiveItem>;

    struct ConstIterator {
        using iterator_category = std::random_access_iterator_tag;
        using value_type = LiveItem;
        using difference_type = std::ptrdiff_t;
        using pointer = const LiveItem*;
        using reference = const LiveItem&;

        const SceneSnapshot* owner{};
        std::size_t index{};

        reference operator*() const noexcept { return (*owner)[index]; }
        pointer operator->() const noexcept { return &(*owner)[index]; }
        reference operator[](difference_type n) const noexcept { return (*owner)[static_cast<std::size_t>(static_cast<difference_type>(index) + n)]; }
        ConstIterator& operator++() noexcept { ++index; return *this; }
        ConstIterator operator++(int) noexcept { auto copy = *this; ++index; return copy; }
        ConstIterator& operator--() noexcept { --index; return *this; }
        ConstIterator operator--(int) noexcept { auto copy = *this; --index; return copy; }
        ConstIterator& operator+=(difference_type n) noexcept { index = static_cast<std::size_t>(static_cast<difference_type>(index) + n); return *this; }
        ConstIterator& operator-=(difference_type n) noexcept { index = static_cast<std::size_t>(static_cast<difference_type>(index) - n); return *this; }
        friend ConstIterator operator+(ConstIterator it, difference_type n) noexcept { return it += n; }
        friend ConstIterator operator+(difference_type n, ConstIterator it) noexcept { return it += n; }
        friend ConstIterator operator-(ConstIterator it, difference_type n) noexcept { return it -= n; }
        friend difference_type operator-(ConstIterator a, ConstIterator b) noexcept {
            return static_cast<difference_type>(a.index) - static_cast<difference_type>(b.index);
        }
        friend bool operator==(ConstIterator a, ConstIterator b) noexcept { return a.index == b.index && a.owner == b.owner; }
        friend auto operator<=>(ConstIterator a, ConstIterator b) noexcept { return a.index <=> b.index; }
    };

    SceneSnapshot() = default;
    SceneSnapshot(std::vector<std::shared_ptr<const Chunk>> chunks, std::size_t count,
                  std::uint32_t max_asset_id = 0,
                  std::shared_ptr<const std::map<std::uint32_t, std::uint32_t>> group_parents = {}) noexcept
        : chunks_(std::move(chunks)), count_(count), max_asset_id_(max_asset_id), group_parents_(std::move(group_parents)) {}

    std::size_t size() const noexcept { return count_; }
    bool empty() const noexcept { return count_ == 0; }
    std::uint32_t MaxAssetId() const noexcept { return max_asset_id_; }
    const std::shared_ptr<const std::map<std::uint32_t, std::uint32_t>>& GroupParents() const noexcept { return group_parents_; }
    const LiveItem& operator[](std::size_t i) const noexcept { return (*chunks_[i >> ChunkShift])[i & ChunkMask]; }
    const LiveItem& front() const noexcept { return (*this)[0]; }
    const LiveItem& back() const noexcept { return (*this)[count_ - 1]; }
    ConstIterator begin() const noexcept { return {this, 0}; }
    ConstIterator end() const noexcept { return {this, count_}; }

    template<class Fn>
    void ForEach(Fn&& fn) const {
        std::size_t base = 0;
        for (const auto& chunk : chunks_) {
            const auto& vec = *chunk;
            for (std::size_t j = 0; j < vec.size(); ++j) {
                fn(base + j, vec[j]);
            }
            base += vec.size();
        }
    }

    std::vector<LiveItem> Materialize() const {
        std::vector<LiveItem> out;
        out.reserve(count_);
        for (const auto& chunk : chunks_) out.insert(out.end(), chunk->begin(), chunk->end());
        return out;
    }

private:
    std::vector<std::shared_ptr<const Chunk>> chunks_;
    std::size_t count_{};
    std::uint32_t max_asset_id_{};
    std::shared_ptr<const std::map<std::uint32_t, std::uint32_t>> group_parents_;
};

// Game-thread scene owner with Copy-on-Write chunks, O(1) ID/group/asset indices,
// and an exact 2D XY spatial hash grid for snap-target and vertical-ray queries.
class SceneStore {
public:
    static constexpr std::size_t ChunkShift = SceneSnapshot::ChunkShift;
    static constexpr std::size_t ChunkSize = SceneSnapshot::ChunkSize;
    static constexpr std::size_t ChunkMask = SceneSnapshot::ChunkMask;
    static constexpr double SpatialCellSize = 1000.0;
    static constexpr double SpatialInvCell = 1.0 / SpatialCellSize;
    static constexpr double SpatialMaxNormalRadius = 1000.0;
    using Chunk = SceneSnapshot::Chunk;

    struct ConstIterator {
        using iterator_category = std::random_access_iterator_tag;
        using value_type = LiveItem;
        using difference_type = std::ptrdiff_t;
        using pointer = const LiveItem*;
        using reference = const LiveItem&;

        const SceneStore* owner{};
        std::size_t index{};

        reference operator*() const noexcept { return (*owner)[index]; }
        pointer operator->() const noexcept { return &(*owner)[index]; }
        reference operator[](difference_type n) const noexcept { return (*owner)[static_cast<std::size_t>(static_cast<difference_type>(index) + n)]; }
        ConstIterator& operator++() noexcept { ++index; return *this; }
        ConstIterator operator++(int) noexcept { auto copy = *this; ++index; return copy; }
        ConstIterator& operator--() noexcept { --index; return *this; }
        ConstIterator operator--(int) noexcept { auto copy = *this; --index; return copy; }
        ConstIterator& operator+=(difference_type n) noexcept { index = static_cast<std::size_t>(static_cast<difference_type>(index) + n); return *this; }
        ConstIterator& operator-=(difference_type n) noexcept { index = static_cast<std::size_t>(static_cast<difference_type>(index) - n); return *this; }
        friend ConstIterator operator+(ConstIterator it, difference_type n) noexcept { return it += n; }
        friend ConstIterator operator+(difference_type n, ConstIterator it) noexcept { return it += n; }
        friend ConstIterator operator-(ConstIterator it, difference_type n) noexcept { return it -= n; }
        friend difference_type operator-(ConstIterator a, ConstIterator b) noexcept {
            return static_cast<difference_type>(a.index) - static_cast<difference_type>(b.index);
        }
        friend bool operator==(ConstIterator a, ConstIterator b) noexcept { return a.index == b.index && a.owner == b.owner; }
        friend auto operator<=>(ConstIterator a, ConstIterator b) noexcept { return a.index <=> b.index; }
    };

    std::size_t size() const noexcept { return count_; }
    bool empty() const noexcept { return count_ == 0; }
    const LiveItem& operator[](std::size_t i) const noexcept { return (*chunks_[i >> ChunkShift])[i & ChunkMask]; }
    const LiveItem& At(std::size_t i) const noexcept { return (*this)[i]; }
    const LiveItem& front() const noexcept { return (*this)[0]; }
    const LiveItem& back() const noexcept { return (*this)[count_ - 1]; }
    ConstIterator begin() const noexcept { return {this, 0}; }
    ConstIterator end() const noexcept { return {this, count_}; }

    std::uint64_t Version() const noexcept { return version_; }

    LiveItem& MutableAt(std::size_t i) {
        ++version_;
        return DetachChunk(i >> ChunkShift)[i & ChunkMask];
    }

    std::optional<std::size_t> FindIndex(std::uint64_t id) const noexcept {
        const auto found = id_to_index_.find(id);
        return found == id_to_index_.end() ? std::nullopt : std::optional<std::size_t>{found->second};
    }

    bool Contains(std::uint64_t id) const noexcept {
        return id_to_index_.contains(id);
    }

    const LiveItem* Find(std::uint64_t id) const noexcept {
        const auto found = id_to_index_.find(id);
        return found == id_to_index_.end() ? nullptr : &(*this)[found->second];
    }

    LiveItem* FindMutable(std::uint64_t id) {
        const auto found = id_to_index_.find(id);
        return found == id_to_index_.end() ? nullptr : &MutableAt(found->second);
    }

    std::size_t AssetCount(const std::string& asset) const noexcept {
        const auto found = asset_counts_.find(asset);
        return found == asset_counts_.end() ? 0 : found->second;
    }

    std::size_t FurnitureCount() const noexcept { return furniture_count_; }
    std::size_t ActorCount() const noexcept { return actor_indices_.size(); }
    std::size_t ActorIndex(std::size_t slot) const noexcept { return actor_indices_[slot]; }
    void NotifyIsmChanged(std::size_t idx, bool was_ism, bool now_ism) noexcept {
        if (was_ism == now_ism) return;
        if (now_ism) RemoveActor(idx);
        else AddActor(idx);
    }

    bool IsGroupUsed(std::uint32_t group) const noexcept {
        return group != 0 && group_refcount_.contains(group);
    }

    const std::unordered_set<std::uint64_t>* GroupMembers(std::uint32_t group) const noexcept {
        if (!group) return nullptr;
        const auto found = group_members_.find(group);
        return found == group_members_.end() ? nullptr : &found->second;
    }

    std::size_t GroupSize(std::uint32_t group) const noexcept {
        const auto* members = GroupMembers(group);
        return members ? members->size() : 0;
    }

    std::uint32_t AllocateFreeGroup(std::span<const std::uint32_t> reserved = {}) const {
        std::unordered_set<std::uint32_t> extra(reserved.begin(), reserved.end());
        for (std::uint32_t id = 1; id; ++id) {
            if (!group_refcount_.contains(id) && !extra.contains(id)) return id;
        }
        return 0;
    }

    struct CompactBounds {
        float cx{}, cy{}, cz{};
        float ex{}, ey{}, ez{};
        std::uint64_t id{};
    };
    static_assert(sizeof(CompactBounds) == 32);

    std::span<const CompactBounds> BoundsCache() const noexcept { return bounds_cache_; }

    struct SoABoundsView {
        const float* cx{}; const float* cy{}; const float* cz{};
        const float* ex{}; const float* ey{}; const float* ez{};
        const std::uint64_t* id{};
        std::size_t count{};
    };
    SoABoundsView SoABounds() const noexcept {
        return {soa_cx_.data(), soa_cy_.data(), soa_cz_.data(), soa_ex_.data(), soa_ey_.data(), soa_ez_.data(), soa_id_.data(), count_};
    }

    void Reserve(std::size_t expected) {
        id_to_index_.reserve(expected);
        actor_indices_.reserve(expected);
        spatial_records_.reserve(expected);
        bounds_cache_.reserve(expected);
        soa_cx_.reserve(expected); soa_cy_.reserve(expected); soa_cz_.reserve(expected);
        soa_ex_.reserve(expected); soa_ey_.reserve(expected); soa_ez_.reserve(expected);
        soa_id_.reserve(expected);
        chunks_.reserve((expected + ChunkSize - 1) >> ChunkShift);
        chunk_shared_.reserve((expected + ChunkSize - 1) >> ChunkShift);
    }

    std::size_t Push(LiveItem item) {
        const std::size_t idx = count_;
        // A later promotion must be indexable even during exception unwinding.
        if (idx == actor_indices_.capacity()) actor_indices_.reserve(std::max(ChunkSize, idx * 2));
        if (chunks_.empty() || chunks_.back()->size() == ChunkSize) {
            auto chunk = std::make_shared<Chunk>();
            chunk->reserve(ChunkSize);
            chunks_.push_back(std::move(chunk));
            chunk_shared_.push_back(0);
        }
        auto& tail = DetachChunk(chunks_.size() - 1);
        item.asset_id = InternAsset(item.item.asset);
        tail.push_back(std::move(item));
        ++count_;
        const auto& stored = tail.back();
        id_to_index_[stored.id] = idx;
        IndexAdd(idx, stored);
        ++version_;
        return idx;
    }

    // O(1) swap-and-pop removal. Touches at most 2 chunks.
    LiveItem EraseAt(std::size_t idx) {
        const std::size_t last = count_ - 1;
        const auto& dying_ref = (*this)[idx];
        IndexRemove(idx, dying_ref);
        id_to_index_.erase(dying_ref.id);

        LiveItem removed = std::move(MutableAt(idx));
        if (idx != last) {
            LiveItem moved = std::move(MutableAt(last));
            MutableAt(idx) = std::move(moved);
            const auto& relocated = (*this)[idx];
            id_to_index_[relocated.id] = idx;
            RelocateSpatial(last, idx);
            if (!relocated.ism_managed) actor_indices_[spatial_records_[idx].actor_slot] = idx;
            bounds_cache_[idx] = bounds_cache_[last];
            soa_cx_[idx] = soa_cx_[last]; soa_cy_[idx] = soa_cy_[last]; soa_cz_[idx] = soa_cz_[last];
            soa_ex_[idx] = soa_ex_[last]; soa_ey_[idx] = soa_ey_[last]; soa_ez_[idx] = soa_ez_[last];
            soa_id_[idx] = soa_id_[last];
        }
        auto& tail = DetachChunk(chunks_.size() - 1);
        tail.pop_back();
        if (tail.empty()) {
            chunks_.pop_back();
            chunk_shared_.pop_back();
        }
        spatial_records_.pop_back();
        bounds_cache_.pop_back();
        soa_cx_.pop_back(); soa_cy_.pop_back(); soa_cz_.pop_back();
        soa_ex_.pop_back(); soa_ey_.pop_back(); soa_ez_.pop_back();
        soa_id_.pop_back();
        --count_;
        ++version_;
        return removed;
    }

    std::optional<LiveItem> EraseById(std::uint64_t id) {
        const auto found = id_to_index_.find(id);
        if (found == id_to_index_.end()) return std::nullopt;
        return EraseAt(found->second);
    }

    void ReplaceAt(std::size_t idx, LiveItem replacement) {
        const auto& old = (*this)[idx];
        const auto old_id = old.id;
        IndexRemove(idx, old);
        if (old_id != replacement.id) id_to_index_.erase(old_id);
        replacement.asset_id = InternAsset(replacement.item.asset);
        MutableAt(idx) = std::move(replacement);
        const auto& stored = (*this)[idx];
        id_to_index_[stored.id] = idx;
        IndexAddAt(idx, stored);
        ++version_;
    }

    void SetGroups(std::size_t idx, std::uint32_t new_group, std::vector<std::uint32_t> new_subgroups) {
        auto& item = MutableAt(idx);
        if (item.item.group == new_group && item.item.subgroups == new_subgroups) return;
        RemoveGroupRefs(item.id, item.item.group, item.item.subgroups);
        item.item.group = new_group;
        item.item.subgroups = std::move(new_subgroups);
        AddGroupRefs(item.id, item.item.group, item.item.subgroups);
        ++version_;
    }

    void UpdateSpatial(std::size_t idx) {
        const auto& item = (*this)[idx];
        StoreBoundsAt(idx, MakeCompactBounds(item));
        const auto [large, key] = ClassifySpatial(item);
        auto& rec = spatial_records_[idx];
        if (rec.inserted && rec.large == large && (large || rec.cell_key == key)) return;
        RemoveSpatial(idx);
        InsertSpatial(idx, large, key);
    }

    void Clear() {
        chunks_.clear();
        chunk_shared_.clear();
        count_ = 0;
        id_to_index_.clear();
        group_members_.clear();
        group_refcount_.clear();
        group_parent_edges_.clear();
        group_parents_dirty_ = true;
        cached_group_parents_.reset();
        asset_counts_.clear();
        furniture_count_ = 0;
        actor_indices_.clear();
        spatial_records_.clear();
        bounds_cache_.clear();
        soa_cx_.clear(); soa_cy_.clear(); soa_cz_.clear();
        soa_ex_.clear(); soa_ey_.clear(); soa_ez_.clear();
        soa_id_.clear();
        spatial_cells_.clear();
        large_items_.clear();
        ++version_;
    }

    std::shared_ptr<const std::map<std::uint32_t, std::uint32_t>> GroupParentsSnapshot() {
        if (group_parents_dirty_ || !cached_group_parents_) {
            auto parents = std::make_shared<std::map<std::uint32_t, std::uint32_t>>();
            for (const auto& [edge, cnt] : group_parent_edges_) {
                if (cnt == 0) continue;
                const auto child = static_cast<std::uint32_t>(edge >> 32);
                const auto parent = static_cast<std::uint32_t>(edge & 0xffffffffu);
                (*parents)[child] = parent;
            }
            cached_group_parents_ = std::move(parents);
            group_parents_dirty_ = false;
        }
        return cached_group_parents_;
    }

    std::shared_ptr<const SceneSnapshot> Snapshot() {
        std::vector<std::shared_ptr<const Chunk>> shared;
        shared.reserve(chunks_.size());
        for (const auto& chunk : chunks_) shared.push_back(chunk);
        std::fill(chunk_shared_.begin(), chunk_shared_.end(), std::uint8_t{1});
        return std::make_shared<const SceneSnapshot>(std::move(shared), count_, next_asset_id_, GroupParentsSnapshot());
    }

    template<class Fn>
    void ForEach(Fn&& fn) const {
        std::size_t base = 0;
        for (const auto& chunk : chunks_) {
            const auto& vec = *chunk;
            for (std::size_t j = 0; j < vec.size(); ++j) fn(base + j, vec[j]);
            base += vec.size();
        }
    }

    // Invokes fn(index, item) for every item whose center could lie within
    // search_radius + item_radius of anchor in XY. Zero false negatives.
    template<class Fn>
    void QuerySphereCandidates(const Vector& anchor, double max_extra_radius, Fn&& fn) const {
        if (count_ == 0) return;
        const double span = max_extra_radius + SpatialMaxNormalRadius;
        const auto min_x = CellCoord(anchor[0] - span), max_x = CellCoord(anchor[0] + span);
        const auto min_y = CellCoord(anchor[1] - span), max_y = CellCoord(anchor[1] + span);
        const std::int64_t nx = static_cast<std::int64_t>(max_x) - min_x + 1;
        const std::int64_t ny = static_cast<std::int64_t>(max_y) - min_y + 1;
        if (nx <= 0 || ny <= 0 || nx > 64 || ny > 64 || nx * ny > 256) {
            ForEach(std::forward<Fn>(fn));
            return;
        }
        for (std::int32_t cx = min_x; cx <= max_x; ++cx) {
            for (std::int32_t cy = min_y; cy <= max_y; ++cy) {
                const auto found = spatial_cells_.find(PackCell(cx, cy));
                if (found == spatial_cells_.end()) continue;
                for (const auto idx : found->second) fn(idx, (*this)[idx]);
            }
        }
        for (const auto idx : large_items_) fn(idx, (*this)[idx]);
    }

    // Invokes fn(index, item) for every item whose XY AABB contains (x, y) (with margin).
    // Checks at most 9 spatial cells + large_items_. Zero false negatives.
    template<class Fn>
    void QueryXY(double x, double y, double margin, Fn&& fn) const {
        if (count_ == 0) return;
        const double span = margin + SpatialMaxNormalRadius;
        const auto min_x = CellCoord(x - span), max_x = CellCoord(x + span);
        const auto min_y = CellCoord(y - span), max_y = CellCoord(y + span);
        const auto check = [&](std::size_t idx) {
            const auto& item = (*this)[idx];
            if (!Finite(item.center) || !Finite(item.extent) ||
                (std::abs(item.center[0] - x) <= item.extent[0] + margin &&
                 std::abs(item.center[1] - y) <= item.extent[1] + margin)) {
                fn(idx, item);
            }
        };
        const std::int64_t nx = static_cast<std::int64_t>(max_x) - min_x + 1;
        const std::int64_t ny = static_cast<std::int64_t>(max_y) - min_y + 1;
        if (nx <= 0 || ny <= 0 || nx > 32 || ny > 32 || nx * ny > 256) {
            ForEach([&](std::size_t idx, const LiveItem&) { check(idx); });
            return;
        }
        for (std::int32_t cx = min_x; cx <= max_x; ++cx) {
            for (std::int32_t cy = min_y; cy <= max_y; ++cy) {
                const auto found = spatial_cells_.find(PackCell(cx, cy));
                if (found == spatial_cells_.end()) continue;
                for (const auto idx : found->second) check(idx);
            }
        }
        for (const auto idx : large_items_) check(idx);
    }

    // Invokes fn(index, item) for every item whose XY AABB overlaps the XY bounding box
    // of segment (a -> b) with margin. Zero false negatives.
    template<class Fn>
    void QuerySegmentXY(const Vector& a, const Vector& b, double margin, Fn&& fn) const {
        if (count_ == 0) return;
        const double x0 = std::min(a[0], b[0]) - margin, x1 = std::max(a[0], b[0]) + margin;
        const double y0 = std::min(a[1], b[1]) - margin, y1 = std::max(a[1], b[1]) + margin;
        const auto min_x = CellCoord(x0 - SpatialMaxNormalRadius), max_x = CellCoord(x1 + SpatialMaxNormalRadius);
        const auto min_y = CellCoord(y0 - SpatialMaxNormalRadius), max_y = CellCoord(y1 + SpatialMaxNormalRadius);
        const auto check = [&](std::size_t idx) {
            const auto& item = (*this)[idx];
            if (!Finite(item.center) || !Finite(item.extent) ||
                (item.center[0] + item.extent[0] >= x0 && item.center[0] - item.extent[0] <= x1 &&
                 item.center[1] + item.extent[1] >= y0 && item.center[1] - item.extent[1] <= y1)) {
                fn(idx, item);
            }
        };
        const std::int64_t nx = static_cast<std::int64_t>(max_x) - min_x + 1;
        const std::int64_t ny = static_cast<std::int64_t>(max_y) - min_y + 1;
        if (nx <= 0 || ny <= 0 || nx > 32 || ny > 32 || nx * ny > 256) {
            ForEach([&](std::size_t idx, const LiveItem&) { check(idx); });
            return;
        }
        for (std::int32_t cx = min_x; cx <= max_x; ++cx) {
            for (std::int32_t cy = min_y; cy <= max_y; ++cy) {
                const auto found = spatial_cells_.find(PackCell(cx, cy));
                if (found == spatial_cells_.end()) continue;
                for (const auto idx : found->second) check(idx);
            }
        }
        for (const auto idx : large_items_) check(idx);
    }

private:
    struct SpatialRecord {
        std::uint64_t cell_key{};
        std::uint32_t slot{};
        std::uint32_t actor_slot{};
        bool large{};
        bool inserted{};
    };

    struct CellHash {
        std::size_t operator()(std::uint64_t key) const noexcept {
            key ^= key >> 33;
            key *= 0xff51afd7ed558ccdull;
            key ^= key >> 33;
            key *= 0xc4ceb9fe1a85ec53ull;
            key ^= key >> 33;
            return static_cast<std::size_t>(key);
        }
    };

    static std::int32_t CellCoord(double v) noexcept {
        if (!std::isfinite(v)) return 0;
        const double scaled = std::floor(v * SpatialInvCell);
        if (scaled < -1e7) return -10000000;
        if (scaled > 1e7) return 10000000;
        return static_cast<std::int32_t>(scaled);
    }

    static std::uint64_t PackCell(std::int32_t cx, std::int32_t cy) noexcept {
        return (static_cast<std::uint64_t>(static_cast<std::uint32_t>(cx)) << 32) |
            static_cast<std::uint64_t>(static_cast<std::uint32_t>(cy));
    }

    static std::pair<bool, std::uint64_t> ClassifySpatial(const LiveItem& item) noexcept {
        if (!Finite(item.center) || !Finite(item.extent)) return {true, 0};
        const double r2 = item.extent[0] * item.extent[0] + item.extent[1] * item.extent[1] + item.extent[2] * item.extent[2];
        if (!(r2 <= SpatialMaxNormalRadius * SpatialMaxNormalRadius)) return {true, 0};
        return {false, PackCell(CellCoord(item.center[0]), CellCoord(item.center[1]))};
    }

    Chunk& DetachChunk(std::size_t ci) {
        auto& ptr = chunks_[ci];
        if (chunk_shared_[ci]) {
            if (ptr.use_count() > 1) {
                ptr = std::make_shared<Chunk>(*ptr);
            } else {
                // Synchronize with the last release decrement on any other thread.
                std::atomic_thread_fence(std::memory_order_acquire);
            }
            chunk_shared_[ci] = 0;
        }
        return *ptr;
    }

    std::uint32_t InternAsset(const std::string& asset) {
        const auto found = asset_to_id_.find(asset);
        if (found != asset_to_id_.end()) return found->second;
        const auto id = ++next_asset_id_;
        asset_to_id_.emplace(asset, id);
        return id;
    }

    static std::uint64_t PackParentEdge(std::uint32_t child, std::uint32_t parent) noexcept {
        return (static_cast<std::uint64_t>(child) << 32) | static_cast<std::uint64_t>(parent);
    }

    void AddGroupRefs(std::uint64_t id, std::uint32_t group, const std::vector<std::uint32_t>& subgroups) {
        if (group) {
            group_members_[group].insert(id);
            ++group_refcount_[group];
            if (++group_parent_edges_[PackParentEdge(group, 0u)] == 1) group_parents_dirty_ = true;
            for (std::size_t i = 0; i < subgroups.size(); ++i) {
                if (!subgroups[i]) continue;
                const auto parent = i + 1 < subgroups.size() ? subgroups[i + 1] : group;
                if (++group_parent_edges_[PackParentEdge(subgroups[i], parent)] == 1) group_parents_dirty_ = true;
            }
        }
        for (const auto sub : subgroups) if (sub) ++group_refcount_[sub];
    }

    void RemoveGroupRefs(std::uint64_t id, std::uint32_t group, const std::vector<std::uint32_t>& subgroups) {
        if (group) {
            if (const auto gm = group_members_.find(group); gm != group_members_.end()) {
                gm->second.erase(id);
                if (gm->second.empty()) group_members_.erase(gm);
            }
            if (const auto rc = group_refcount_.find(group); rc != group_refcount_.end()) {
                if (--rc->second == 0) group_refcount_.erase(rc);
            }
            if (const auto pe = group_parent_edges_.find(PackParentEdge(group, 0u)); pe != group_parent_edges_.end()) {
                if (--pe->second == 0) { group_parent_edges_.erase(pe); group_parents_dirty_ = true; }
            }
            for (std::size_t i = 0; i < subgroups.size(); ++i) {
                if (!subgroups[i]) continue;
                const auto parent = i + 1 < subgroups.size() ? subgroups[i + 1] : group;
                if (const auto pe = group_parent_edges_.find(PackParentEdge(subgroups[i], parent)); pe != group_parent_edges_.end()) {
                    if (--pe->second == 0) { group_parent_edges_.erase(pe); group_parents_dirty_ = true; }
                }
            }
        }
        for (const auto sub : subgroups) {
            if (!sub) continue;
            if (const auto rc = group_refcount_.find(sub); rc != group_refcount_.end()) {
                if (--rc->second == 0) group_refcount_.erase(rc);
            }
        }
    }

    void InsertSpatial(std::size_t idx, bool large, std::uint64_t key) {
        auto& rec = spatial_records_[idx];
        rec.large = large;
        rec.cell_key = key;
        rec.inserted = true;
        if (large) {
            rec.slot = static_cast<std::uint32_t>(large_items_.size());
            large_items_.push_back(idx);
        } else {
            auto& bucket = spatial_cells_[key];
            rec.slot = static_cast<std::uint32_t>(bucket.size());
            bucket.push_back(idx);
        }
    }

    void RemoveSpatial(std::size_t idx) {
        auto& rec = spatial_records_[idx];
        if (!rec.inserted) return;
        auto& bucket = rec.large ? large_items_ : spatial_cells_.at(rec.cell_key);
        const std::size_t slot = rec.slot;
        if (slot + 1 != bucket.size()) {
            const std::size_t moved = bucket.back();
            bucket[slot] = moved;
            spatial_records_[moved].slot = static_cast<std::uint32_t>(slot);
        }
        bucket.pop_back();
        if (!rec.large && bucket.empty()) spatial_cells_.erase(rec.cell_key);
        rec.inserted = false;
    }

    void RelocateSpatial(std::size_t from_idx, std::size_t to_idx) {
        const auto rec = spatial_records_[from_idx];
        spatial_records_[to_idx] = rec;
        if (!rec.inserted) return;
        auto& bucket = rec.large ? large_items_ : spatial_cells_.at(rec.cell_key);
        bucket[rec.slot] = to_idx;
    }

    static CompactBounds MakeCompactBounds(const LiveItem& item) noexcept {
        CompactBounds b{};
        b.id = item.id;
        if (!Finite(item.center) || !Finite(item.extent) ||
            item.extent[0] < 0.0 || item.extent[1] < 0.0 || item.extent[2] < 0.0 ||
            std::abs(item.center[0]) > 1e30 || std::abs(item.center[1]) > 1e30 || std::abs(item.center[2]) > 1e30 ||
            item.extent[0] > 1e30 || item.extent[1] > 1e30 || item.extent[2] > 1e30) {
            b.ex = -1.0f; // Sentinel: conservatively pass frustum pre-cull
            return b;
        }
        b.cx = static_cast<float>(item.center[0]);
        b.cy = static_cast<float>(item.center[1]);
        b.cz = static_cast<float>(item.center[2]);
        // Pad extents conservatively to strictly cover float rounding error at any world coordinate.
        const double pad_x = std::abs(item.center[0]) * 1e-6 + 0.5;
        const double pad_y = std::abs(item.center[1]) * 1e-6 + 0.5;
        const double pad_z = std::abs(item.center[2]) * 1e-6 + 0.5;
        b.ex = static_cast<float>(item.extent[0] + pad_x);
        b.ey = static_cast<float>(item.extent[1] + pad_y);
        b.ez = static_cast<float>(item.extent[2] + pad_z);
        return b;
    }

    void StoreBoundsAt(std::size_t idx, const CompactBounds& b) noexcept {
        bounds_cache_[idx] = b;
        soa_cx_[idx] = b.cx; soa_cy_[idx] = b.cy; soa_cz_[idx] = b.cz;
        soa_ex_[idx] = b.ex; soa_ey_[idx] = b.ey; soa_ez_[idx] = b.ez;
        soa_id_[idx] = b.id;
    }

    void IndexAdd(std::size_t idx, const LiveItem& item) {
        spatial_records_.emplace_back();
        const auto b = MakeCompactBounds(item);
        bounds_cache_.push_back(b);
        soa_cx_.push_back(b.cx); soa_cy_.push_back(b.cy); soa_cz_.push_back(b.cz);
        soa_ex_.push_back(b.ex); soa_ey_.push_back(b.ey); soa_ez_.push_back(b.ez);
        soa_id_.push_back(b.id);
        IndexAddAt(idx, item);
    }

    void AddActor(std::size_t idx) noexcept {
        spatial_records_[idx].actor_slot = static_cast<std::uint32_t>(actor_indices_.size());
        actor_indices_.push_back(idx);
    }

    void RemoveActor(std::size_t idx) noexcept {
        const auto slot = spatial_records_[idx].actor_slot;
        actor_indices_[slot] = actor_indices_.back();
        spatial_records_[actor_indices_[slot]].actor_slot = slot;
        actor_indices_.pop_back();
    }

    void IndexAddAt(std::size_t idx, const LiveItem& item) {
        StoreBoundsAt(idx, MakeCompactBounds(item));
        AddGroupRefs(item.id, item.item.group, item.item.subgroups);
        ++asset_counts_[item.item.asset];
        if (item.primary_component.id != 0) ++furniture_count_;
        if (!item.ism_managed) AddActor(idx);
        const auto [large, key] = ClassifySpatial(item);
        InsertSpatial(idx, large, key);
    }

    void IndexRemove(std::size_t idx, const LiveItem& item) {
        RemoveGroupRefs(item.id, item.item.group, item.item.subgroups);
        if (const auto ac = asset_counts_.find(item.item.asset); ac != asset_counts_.end()) {
            if (--ac->second == 0) asset_counts_.erase(ac);
        }
        if (item.primary_component.id != 0 && furniture_count_ > 0) --furniture_count_;
        if (!item.ism_managed) RemoveActor(idx);
        RemoveSpatial(idx);
    }

    std::vector<std::shared_ptr<Chunk>> chunks_;
    std::vector<std::uint8_t> chunk_shared_;
    std::size_t count_{};
    std::unordered_map<std::uint64_t, std::size_t> id_to_index_;
    std::unordered_map<std::uint32_t, std::unordered_set<std::uint64_t>> group_members_;
    std::unordered_map<std::uint32_t, std::size_t> group_refcount_;
    std::unordered_map<std::uint64_t, std::size_t> group_parent_edges_;
    bool group_parents_dirty_{true};
    std::shared_ptr<const std::map<std::uint32_t, std::uint32_t>> cached_group_parents_;
    std::unordered_map<std::string, std::size_t> asset_counts_;
    std::unordered_map<std::string, std::uint32_t> asset_to_id_;
    std::uint32_t next_asset_id_{};
    std::size_t furniture_count_{};
    std::vector<std::size_t> actor_indices_;
    std::vector<SpatialRecord> spatial_records_;
    std::vector<CompactBounds> bounds_cache_;
    std::vector<float> soa_cx_, soa_cy_, soa_cz_, soa_ex_, soa_ey_, soa_ez_;
    std::vector<std::uint64_t> soa_id_;
    std::unordered_map<std::uint64_t, std::vector<std::size_t>, CellHash> spatial_cells_;
    std::vector<std::size_t> large_items_;
    std::uint64_t version_{1};
};

// Fast 3x4 projective camera approximation fitted from 6 AHUD::Project probes
// and self-verified against 2 additional probe points (< 0.5 px tolerance).
// Used solely to pre-cull 180k objects in pure C++ (SSE2 4-wide SoA) before exact AHUD::ProjectBox.
struct FastProjector {
    double m[3][4]{};
    double ox{}, oy{}, oz{};
    bool valid{};

    static bool Solve11(double a[11][12], double x[11]) noexcept {
        for (int col = 0; col < 11; ++col) {
            int pivot = col;
            double best = std::abs(a[col][col]);
            for (int row = col + 1; row < 11; ++row) {
                const double v = std::abs(a[row][col]);
                if (v > best) { best = v; pivot = row; }
            }
            if (!(best > 1e-12)) return false;
            if (pivot != col) {
                for (int k = col; k < 12; ++k) std::swap(a[col][k], a[pivot][k]);
            }
            const double inv = 1.0 / a[col][col];
            for (int k = col; k < 12; ++k) a[col][k] *= inv;
            for (int row = 0; row < 11; ++row) {
                if (row == col) continue;
                const double factor = a[row][col];
                if (factor == 0.0) continue;
                for (int k = col; k < 12; ++k) a[row][k] -= factor * a[col][k];
            }
        }
        for (int i = 0; i < 11; ++i) {
            if (!std::isfinite(a[i][11])) return false;
            x[i] = a[i][11];
        }
        return true;
    }

    static FastProjector Fit(const AnomalyUe5AhudFrameV1& native, const Vector& cam_pos, const Vector& cam_rot) noexcept {
        FastProjector proj{};
        const auto basis = FreeCamBasis(cam_rot);
        // 6 non-coplanar probe points in front of the camera + 2 verification points.
        constexpr double samples[8][3]{
            {400.0,    0.0,    0.0},
            {900.0,  220.0,  110.0},
            {1400.0, -280.0,  160.0},
            {600.0,  180.0, -140.0},
            {2200.0, -350.0, -240.0},
            {1100.0,  310.0,  -80.0},
            {750.0, -150.0,   90.0},
            {1800.0,  260.0, -190.0}
        };
        Vector world[8]{};
        editor::Point screen[8]{};
        for (int i = 0; i < 8; ++i) {
            for (std::size_t a = 0; a < 3; ++a) {
                world[i][a] = cam_pos[a] + basis.forward[a] * samples[i][0]
                    + basis.right[a] * samples[i][1] + basis.up[a] * samples[i][2];
            }
            if (!editor::Project(native, world[i], screen[i])) return {};
        }
        // Shift origin to world[0] (guaranteed in front of the camera, so w(world[0]) != 0).
        // Normalizing m_rel[2][3] = 1.0 is then well-conditioned for both perspective and ortho cameras.
        const double ox = world[0][0], oy = world[0][1], oz = world[0][2];
        proj.ox = ox; proj.oy = oy; proj.oz = oz;
        double mat[11][12]{};
        // Use points 0..4 (10 eqs) + X eq of point 5 (11th eq).
        int row = 0;
        for (int i = 0; i < 6 && row < 11; ++i) {
            const double px = world[i][0] - ox;
            const double py = world[i][1] - oy;
            const double pz = world[i][2] - oz;
            const double sx = screen[i][0];
            const double sy = screen[i][1];
            // m00*px + m01*py + m02*pz + m03 - sx*(m20*px + m21*py + m22*pz) = sx
            mat[row][0] = px; mat[row][1] = py; mat[row][2] = pz; mat[row][3] = 1.0;
            mat[row][8] = -sx * px; mat[row][9] = -sx * py; mat[row][10] = -sx * pz;
            mat[row][11] = sx;
            ++row;
            if (row < 11) {
                mat[row][4] = px; mat[row][5] = py; mat[row][6] = pz; mat[row][7] = 1.0;
                mat[row][8] = -sy * px; mat[row][9] = -sy * py; mat[row][10] = -sy * pz;
                mat[row][11] = sy;
                ++row;
            }
        }
        double sol[11]{};
        if (!Solve11(mat, sol)) return {};
        // Translate back from world[0]-relative to world coordinates.
        proj.m[0][0] = sol[0]; proj.m[0][1] = sol[1]; proj.m[0][2] = sol[2];
        proj.m[0][3] = sol[3] - (sol[0] * ox + sol[1] * oy + sol[2] * oz);
        proj.m[1][0] = sol[4]; proj.m[1][1] = sol[5]; proj.m[1][2] = sol[6];
        proj.m[1][3] = sol[7] - (sol[4] * ox + sol[5] * oy + sol[6] * oz);
        proj.m[2][0] = sol[8]; proj.m[2][1] = sol[9]; proj.m[2][2] = sol[10];
        proj.m[2][3] = 1.0 - (sol[8] * ox + sol[9] * oy + sol[10] * oz);
        // Ensure positive w for forward points.
        const double w0 = proj.m[2][0] * world[0][0] + proj.m[2][1] * world[0][1] + proj.m[2][2] * world[0][2] + proj.m[2][3];
        if (std::abs(w0) < 1e-9) return {};
        if (w0 < 0.0) {
            for (int r = 0; r < 3; ++r) for (int c = 0; c < 4; ++c) proj.m[r][c] = -proj.m[r][c];
        }
        // Self-verify on point 5 (Y), point 6, and point 7.
        for (int i = 5; i < 8; ++i) {
            float px{}, py{};
            if (!proj.ProjectPoint(world[i], px, py)) return {};
            if (std::abs(px - screen[i][0]) > 0.5f || std::abs(py - screen[i][1]) > 0.5f) return {};
        }
        proj.valid = true;
        return proj;
    }

    bool ProjectPoint(const Vector& p, float& sx, float& sy) const noexcept {
        const double w = m[2][0] * p[0] + m[2][1] * p[1] + m[2][2] * p[2] + m[2][3];
        if (!(w > 1e-6)) return false;
        const double inv = 1.0 / w;
        const double x = (m[0][0] * p[0] + m[0][1] * p[1] + m[0][2] * p[2] + m[0][3]) * inv;
        const double y = (m[1][0] * p[0] + m[1][1] * p[1] + m[1][2] * p[2] + m[1][3]) * inv;
        if (!std::isfinite(x) || !std::isfinite(y)) return false;
        sx = static_cast<float>(x);
        sy = static_cast<float>(y);
        return true;
    }

    struct Plane {
        double nx{}, ny{}, nz{}, d{};
        double anx{}, any{}, anz{};
        float fnx{}, fny{}, fnz{}, fd_rel{};
        float fanx{}, fany{}, fanz{};
        void Set(double x, double y, double z, double w, double ox, double oy, double oz) noexcept {
            nx = x; ny = y; nz = z; d = w;
            anx = std::abs(x); any = std::abs(y); anz = std::abs(z);
            fnx = static_cast<float>(x); fny = static_cast<float>(y); fnz = static_cast<float>(z);
            fd_rel = static_cast<float>(x * ox + y * oy + z * oz + w);
            fanx = std::abs(fnx); fany = std::abs(fny); fanz = std::abs(fnz);
        }
    };
    struct QueryFrustum {
        Plane near_p, left_p, right_p, top_p, bottom_p;
        float fox{}, foy{}, foz{};
        float min_x{}, max_x{}, min_y{}, max_y{};
    };

    QueryFrustum MakeQueryFrustum(float min_x, float max_x, float min_y, float max_y) const noexcept {
        constexpr double margin = 4.0;
        const double x0 = static_cast<double>(min_x) - margin;
        const double x1 = static_cast<double>(max_x) + margin;
        const double y0 = static_cast<double>(min_y) - margin;
        const double y1 = static_cast<double>(max_y) + margin;
        QueryFrustum f{};
        f.fox = static_cast<float>(ox); f.foy = static_cast<float>(oy); f.foz = static_cast<float>(oz);
        f.min_x = min_x; f.max_x = max_x; f.min_y = min_y; f.max_y = max_y;
        f.near_p.Set(m[2][0], m[2][1], m[2][2], m[2][3], ox, oy, oz);
        f.left_p.Set(m[0][0] - x0 * m[2][0], m[0][1] - x0 * m[2][1], m[0][2] - x0 * m[2][2], m[0][3] - x0 * m[2][3], ox, oy, oz);
        f.right_p.Set(x1 * m[2][0] - m[0][0], x1 * m[2][1] - m[0][1], x1 * m[2][2] - m[0][2], x1 * m[2][3] - m[0][3], ox, oy, oz);
        f.top_p.Set(m[1][0] - y0 * m[2][0], m[1][1] - y0 * m[2][1], m[1][2] - y0 * m[2][2], m[1][3] - y0 * m[2][3], ox, oy, oz);
        f.bottom_p.Set(y1 * m[2][0] - m[1][0], y1 * m[2][1] - m[1][1], y1 * m[2][2] - m[1][2], y1 * m[2][3] - m[1][3], ox, oy, oz);
        return f;
    }

    // SSE2 4-wide SoA frustum pre-cull across 180k objects (~0.3 ms total, zero false negatives).
    template<class Fn>
    void ForEachFrustumCandidate(const QueryFrustum& f, const SceneStore& store, Fn&& fn) const {
        const auto s = store.SoABounds();
        const std::size_t n = s.count;
        const std::size_t vec_n = n & ~std::size_t{3};

        const __m128 vox = _mm_set1_ps(f.fox), voy = _mm_set1_ps(f.foy), voz = _mm_set1_ps(f.foz);
        const __m128 vzero = _mm_setzero_ps();
        const __m128 vabs_mask = _mm_castsi128_ps(_mm_set1_epi32(0x7fffffff));
        const __m128 veps_near = _mm_set1_ps(1e-6f);
        const __m128 vrel_pad = _mm_set1_ps(1e-5f);
        const __m128 vabs_pad = _mm_set1_ps(1e-3f);

        const __m128 n_nx = _mm_set1_ps(f.near_p.fnx), n_ny = _mm_set1_ps(f.near_p.fny), n_nz = _mm_set1_ps(f.near_p.fnz), n_d = _mm_set1_ps(f.near_p.fd_rel);
        const __m128 n_ax = _mm_set1_ps(f.near_p.fanx), n_ay = _mm_set1_ps(f.near_p.fany), n_az = _mm_set1_ps(f.near_p.fanz);
        const __m128 l_nx = _mm_set1_ps(f.left_p.fnx), l_ny = _mm_set1_ps(f.left_p.fny), l_nz = _mm_set1_ps(f.left_p.fnz), l_d = _mm_set1_ps(f.left_p.fd_rel);
        const __m128 l_ax = _mm_set1_ps(f.left_p.fanx), l_ay = _mm_set1_ps(f.left_p.fany), l_az = _mm_set1_ps(f.left_p.fanz);
        const __m128 r_nx = _mm_set1_ps(f.right_p.fnx), r_ny = _mm_set1_ps(f.right_p.fny), r_nz = _mm_set1_ps(f.right_p.fnz), r_d = _mm_set1_ps(f.right_p.fd_rel);
        const __m128 r_ax = _mm_set1_ps(f.right_p.fanx), r_ay = _mm_set1_ps(f.right_p.fany), r_az = _mm_set1_ps(f.right_p.fanz);
        const __m128 t_nx = _mm_set1_ps(f.top_p.fnx), t_ny = _mm_set1_ps(f.top_p.fny), t_nz = _mm_set1_ps(f.top_p.fnz), t_d = _mm_set1_ps(f.top_p.fd_rel);
        const __m128 t_ax = _mm_set1_ps(f.top_p.fanx), t_ay = _mm_set1_ps(f.top_p.fany), t_az = _mm_set1_ps(f.top_p.fanz);
        const __m128 b_nx = _mm_set1_ps(f.bottom_p.fnx), b_ny = _mm_set1_ps(f.bottom_p.fny), b_nz = _mm_set1_ps(f.bottom_p.fnz), b_d = _mm_set1_ps(f.bottom_p.fd_rel);
        const __m128 b_ax = _mm_set1_ps(f.bottom_p.fanx), b_ay = _mm_set1_ps(f.bottom_p.fany), b_az = _mm_set1_ps(f.bottom_p.fanz);

        const auto plane_ok = [&](__m128 dx, __m128 dy, __m128 dz, __m128 ex, __m128 ey, __m128 ez,
                                  __m128 pnx, __m128 pny, __m128 pnz, __m128 pd,
                                  __m128 pax, __m128 pay, __m128 paz, __m128 straddle) noexcept {
            const __m128 val = _mm_add_ps(_mm_add_ps(_mm_mul_ps(pnx, dx), _mm_mul_ps(pny, dy)), _mm_add_ps(_mm_mul_ps(pnz, dz), pd));
            const __m128 rad = _mm_add_ps(_mm_add_ps(_mm_mul_ps(pax, ex), _mm_mul_ps(pay, ey)), _mm_mul_ps(paz, ez));
            const __m128 err = _mm_add_ps(_mm_mul_ps(vrel_pad, _mm_add_ps(_mm_and_ps(val, vabs_mask), rad)), vabs_pad);
            return _mm_or_ps(_mm_cmpge_ps(_mm_add_ps(_mm_add_ps(val, rad), err), vzero), straddle);
        };

        for (std::size_t i = 0; i < vec_n; i += 4) {
            const __m128 dx = _mm_sub_ps(_mm_loadu_ps(s.cx + i), vox);
            const __m128 dy = _mm_sub_ps(_mm_loadu_ps(s.cy + i), voy);
            const __m128 dz = _mm_sub_ps(_mm_loadu_ps(s.cz + i), voz);
            const __m128 ex = _mm_loadu_ps(s.ex + i);
            const __m128 ey = _mm_loadu_ps(s.ey + i);
            const __m128 ez = _mm_loadu_ps(s.ez + i);
            const __m128 invalid = _mm_cmplt_ps(ex, vzero);

            const __m128 wc = _mm_add_ps(_mm_add_ps(_mm_mul_ps(n_nx, dx), _mm_mul_ps(n_ny, dy)), _mm_add_ps(_mm_mul_ps(n_nz, dz), n_d));
            const __m128 wr = _mm_add_ps(_mm_add_ps(_mm_mul_ps(n_ax, ex), _mm_mul_ps(n_ay, ey)), _mm_mul_ps(n_az, ez));
            const __m128 werr = _mm_add_ps(_mm_mul_ps(vrel_pad, _mm_add_ps(_mm_and_ps(wc, vabs_mask), wr)), vabs_pad);
            const __m128 near_ok = _mm_or_ps(_mm_cmpgt_ps(_mm_add_ps(_mm_add_ps(wc, wr), werr), veps_near), invalid);
            if (_mm_movemask_ps(near_ok) == 0) continue;

            const __m128 straddle = _mm_or_ps(_mm_cmple_ps(_mm_sub_ps(_mm_sub_ps(wc, wr), werr), veps_near), invalid);
            __m128 pass = _mm_and_ps(near_ok, plane_ok(dx, dy, dz, ex, ey, ez, l_nx, l_ny, l_nz, l_d, l_ax, l_ay, l_az, straddle));
            pass = _mm_and_ps(pass, plane_ok(dx, dy, dz, ex, ey, ez, r_nx, r_ny, r_nz, r_d, r_ax, r_ay, r_az, straddle));
            if (_mm_movemask_ps(pass) == 0) continue;

            pass = _mm_and_ps(pass, plane_ok(dx, dy, dz, ex, ey, ez, t_nx, t_ny, t_nz, t_d, t_ax, t_ay, t_az, straddle));
            pass = _mm_and_ps(pass, plane_ok(dx, dy, dz, ex, ey, ez, b_nx, b_ny, b_nz, b_d, b_ax, b_ay, b_az, straddle));
            int mask = _mm_movemask_ps(pass);
            while (mask) {
                const int lane = (mask & 1) ? 0 : (mask & 2) ? 1 : (mask & 4) ? 2 : 3;
                mask &= ~(1 << lane);
                const std::size_t idx = i + static_cast<std::size_t>(lane);
                fn(idx, s.id[idx]);
            }
        }
        const auto tail = store.BoundsCache();
        for (std::size_t i = vec_n; i < n; ++i) {
            if (CouldOverlapBounds(f, tail[i])) fn(i, tail[i].id);
        }
    }

    // Ultra-fast SoA bounds-only frustum pre-cull (reads 32 bytes instead of 500-byte LiveItem).
    // Returns false ONLY when the item is guaranteed outside the query frustum.
    bool CouldOverlapBounds(const QueryFrustum& f, const SceneStore::CompactBounds& b) const noexcept {
        if (b.ex < 0.0f) return true;
        const double cx = b.cx, cy = b.cy, cz = b.cz;
        const double ex = b.ex, ey = b.ey, ez = b.ez;
        const double wc = f.near_p.nx * cx + f.near_p.ny * cy + f.near_p.nz * cz + f.near_p.d;
        const double wr = f.near_p.anx * ex + f.near_p.any * ey + f.near_p.anz * ez;
        if (wc + wr <= 1e-6) return false;
        if (wc - wr > 1e-6) {
            if (f.left_p.nx * cx + f.left_p.ny * cy + f.left_p.nz * cz + f.left_p.d +
                f.left_p.anx * ex + f.left_p.any * ey + f.left_p.anz * ez < 0.0) return false;
            if (f.right_p.nx * cx + f.right_p.ny * cy + f.right_p.nz * cz + f.right_p.d +
                f.right_p.anx * ex + f.right_p.any * ey + f.right_p.anz * ez < 0.0) return false;
            if (f.top_p.nx * cx + f.top_p.ny * cy + f.top_p.nz * cz + f.top_p.d +
                f.top_p.anx * ex + f.top_p.any * ey + f.top_p.anz * ez < 0.0) return false;
            if (f.bottom_p.nx * cx + f.bottom_p.ny * cy + f.bottom_p.nz * cz + f.bottom_p.d +
                f.bottom_p.anx * ex + f.bottom_p.any * ey + f.bottom_p.anz * ez < 0.0) return false;
        }
        return true;
    }

    // Fast world-AABB frustum pre-cull (zero divisions, zero sqrts) before 8-corner projection.
    // Every LiveItem's (center, extent) is the exact world AABB of its 8 corners.
    bool CouldOverlap(const QueryFrustum& f, const LiveItem& item, bool require_all_visible) const noexcept {
        const double cx = item.center[0], cy = item.center[1], cz = item.center[2];
        const double ex = item.extent[0], ey = item.extent[1], ez = item.extent[2];
        if (std::isfinite(cx) && std::isfinite(cy) && std::isfinite(cz) &&
            std::isfinite(ex) && std::isfinite(ey) && std::isfinite(ez) &&
            ex >= 0.0 && ey >= 0.0 && ez >= 0.0) {
            const double wc = f.near_p.nx * cx + f.near_p.ny * cy + f.near_p.nz * cz + f.near_p.d;
            const double wr = f.near_p.anx * ex + f.near_p.any * ey + f.near_p.anz * ez;
            if (wc + wr <= 1e-6) return false;
            if (wc - wr > 1e-6) {
                if (f.left_p.nx * cx + f.left_p.ny * cy + f.left_p.nz * cz + f.left_p.d +
                    f.left_p.anx * ex + f.left_p.any * ey + f.left_p.anz * ez < 0.0) return false;
                if (f.right_p.nx * cx + f.right_p.ny * cy + f.right_p.nz * cz + f.right_p.d +
                    f.right_p.anx * ex + f.right_p.any * ey + f.right_p.anz * ez < 0.0) return false;
                if (f.top_p.nx * cx + f.top_p.ny * cy + f.top_p.nz * cz + f.top_p.d +
                    f.top_p.anx * ex + f.top_p.any * ey + f.top_p.anz * ez < 0.0) return false;
                if (f.bottom_p.nx * cx + f.bottom_p.ny * cy + f.bottom_p.nz * cz + f.bottom_p.d +
                    f.bottom_p.anx * ex + f.bottom_p.any * ey + f.bottom_p.anz * ez < 0.0) return false;
            }
        }
        return CouldOverlap(item.corners, f.min_x, f.max_x, f.min_y, f.max_y, require_all_visible);
    }

    // Conservative screen-space AABB overlap test (with safety margin) for an 8-corner box.
    // Returns false ONLY when the exact projected box is guaranteed not to hit [min_x..max_x, min_y..max_y].
    bool CouldOverlap(const std::array<Vector, 8>& corners, float min_x, float max_x, float min_y, float max_y, bool require_all_visible) const noexcept {
        float bx0 = 1e30f, bx1 = -1e30f, by0 = 1e30f, by1 = -1e30f;
        bool any{};
        for (std::size_t i = 0; i < 8; ++i) {
            float sx{}, sy{};
            if (!ProjectPoint(corners[i], sx, sy)) {
                if (require_all_visible) return false;
                continue;
            }
            any = true;
            if (sx < bx0) bx0 = sx;
            if (sx > bx1) bx1 = sx;
            if (sy < by0) by0 = sy;
            if (sy > by1) by1 = sy;
        }
        if (!any) return false;
        constexpr float margin = 4.0f;
        return bx1 + margin >= min_x && bx0 - margin <= max_x && by1 + margin >= min_y && by0 - margin <= max_y;
    }
};

}
