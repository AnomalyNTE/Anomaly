#include "registry.hpp"

#include "proportions.hpp"
#include "pose_hook.hpp"

#include <algorithm>
#include <cstring>

namespace uuepbs
{
    namespace
    {
        // UObjectBase members used to make sure a tracked address still holds the same
        // component (the allocator may hand a freed component's memory to a new one).
        constexpr uintptr_t kObjIndexOffset = 0x0C; // int32 InternalIndex
        constexpr uintptr_t kObjClassOffset = 0x10; // UClass* ClassPrivate
        // (same in UE4 and UE5)

        template <typename T> T peek(uintptr_t address)
        {
            T value;
            std::memcpy(&value, reinterpret_cast<const void*>(address), sizeof(T));
            return value;
        }

        constexpr uint64_t kDisabledBit = 1ull << 63;
        // Any entry that scales a bone: a bone edit with a scale, or a Character Scale / Body tab
        // slider that is a factor (Height, Head size, Muscle...). Offset sliders only move bones.
        bool book_scales(const EditBook& book)
        {
            for (const auto& [key, entry] : book)
            {
                if (entry.edit.has_scale())
                {
                    return true;
                }
            }
            return false;
        }


        Xform read_bone(const RawArray& pose, uint32_t elem_size, int32_t i)
        {
            if (elem_size == 96)
            {
                return static_cast<const Xform*>(pose.data)[i];
            }
            Xform x{};
            const XformF& f = static_cast<const XformF*>(pose.data)[i];
            for (int a = 0; a < 4; ++a)
            {
                x.rot[a] = f.rot[a];
                x.pos[a] = f.pos[a];
                x.scl[a] = f.scl[a];
            }
            return x;
        }

        // Frames to wait before measuring mirroring from a live pose (lets the idle animation settle).
        constexpr uint64_t kLiveMirrorFrame = 30;
    } // namespace

    bool Registry::peek_raw(uintptr_t address, void* out, size_t size) const
    {
        if (m_read)
        {
            return m_read(address, out, size);
        }
        std::memcpy(out, reinterpret_cast<const void*>(address), size);
        return true;
    }

    void Registry::measure_mirror_locked(const Rig& rig, const std::vector<Xform>& pose, bool local, const char* source)
    {
        MirrorTable table = build_mirror_table(rig.sculptor.names(), rig.sculptor.parents(), pose, local);
        if (table.centre_axis < 0)
        {
            m_mirror_source = std::string("could not measure from ") + source + " (no left/right bone pairs found)";
            return;
        }
        static const char* axis_names[3] = {"X", "Y", "Z"};
        m_mirror_source = std::string("measured from ") + source + ": " + std::to_string(table.pairs) + " pairs across " +
                          axis_names[table.centre_axis] + (table.inexact ? ", " + std::to_string(table.inexact) + " uncertain" : "");
        m_mirror = std::move(table);
    }

    Registry& Registry::instance()
    {
        static Registry registry;
        return registry;
    }

    Registry::Rig* Registry::find_rig(uintptr_t component)
    {
        for (auto& rig : m_rigs)
        {
            if (rig->component == component)
            {
                return rig.get();
            }
        }
        return nullptr;
    }

    const Registry::Rig* Registry::find_rig(uintptr_t component) const
    {
        for (const auto& rig : m_rigs)
        {
            if (rig->component == component)
            {
                return rig.get();
            }
        }
        return nullptr;
    }

    void Registry::rebuild_hot_list()
    {
        size_t i = 0;
        for (; i < m_rigs.size() && i < kMaxRigs; ++i)
        {
            m_hot[i].store(m_rigs[i]->component, std::memory_order_release);
        }
        const size_t used = i;
        for (; i < kMaxRigs; ++i)
        {
            m_hot[i].store(0, std::memory_order_release);
        }
        m_hot_count.store(used, std::memory_order_release);
    }

    void Registry::rebuild_skeleton_view()
    {
        // The window lists the bones of the active character's main mesh.
        const Rig* source = nullptr;
        for (const auto& rig : m_rigs)
        {
            if (rig->primary && !rig->stale && rig->actor_key == m_active)
            {
                source = rig.get();
                break;
            }
        }
        if (!source)
        {
            for (const auto& rig : m_rigs)
            {
                if (!rig->stale && rig->actor_key == m_active && (!source || rig->sculptor.bone_count() > source->sculptor.bone_count()))
                {
                    source = rig.get();
                }
            }
        }

        SkeletonView view;
        if (source)
        {
            view.names = source->sculptor.names();
            view.parents = source->sculptor.parents();
            view.depth.assign(view.names.size(), 0);
            for (size_t i = 0; i < view.parents.size(); ++i)
            {
                const int32_t p = view.parents[i];
                view.depth[i] = p >= 0 ? view.depth[p] + 1 : 0;
            }
            view.label = source->label;
            view.owner = source->owner;
        }
        if (view.names != m_view.names)
        {
            m_mirror = {};
            m_mirror_from_reference = false;
            m_mirror_source = view.names.empty() ? "not measured yet" : "waiting for a pose to measure";
        }
        if (m_mirror.centre_axis < 0 && source && !source->reference.empty() && source->reference.size() == view.names.size())
        {
            // Another character became active (or came back): measure from its reference pose right away.
            measure_mirror_locked(*source, source->reference, true, "the reference pose");
            m_mirror_from_reference = m_mirror.centre_axis >= 0;
        }
        m_view = std::move(view);
        m_skeleton_revision.fetch_add(1, std::memory_order_acq_rel);
    }

    bool Registry::track(uintptr_t component, const std::string& label, const std::string& owner, std::vector<std::string> names,
                         std::vector<int32_t> parents, bool primary, std::string& message, const std::string& actor)
    {
        if (component == 0)
        {
            message = "null component";
            return false;
        }
        uintptr_t vtable = 0;
        int32_t object_index = 0;
        uintptr_t object_class = 0;
        if (!peek_raw(component, &vtable, sizeof(vtable)) || !peek_raw(component + kObjIndexOffset, &object_index, sizeof(object_index)) ||
            !peek_raw(component + kObjClassOffset, &object_class, sizeof(object_class)) || vtable == 0)
        {
            message = label + ": component memory is not readable";
            return false;
        }

        std::lock_guard guard(m_lock);
        Rig* rig = find_rig(component);
        if (!rig)
        {
            if (m_rigs.size() >= kMaxRigs)
            {
                message = "too many tracked meshes";
                return false;
            }
            m_rigs.push_back(std::make_unique<Rig>());
            rig = m_rigs.back().get();
        }

        // Re-registering the same skeleton keeps the per-buffer memory intact.
        const bool unchanged = rig->component == component && rig->sculptor.names() == names && rig->sculptor.parents() == parents;
        std::string why;
        if (!unchanged && !rig->sculptor.set_skeleton(std::move(names), std::move(parents), &why))
        {
            m_rigs.erase(std::remove_if(m_rigs.begin(), m_rigs.end(),
                                        [&](const auto& r) {
                                            return r.get() == rig;
                                        }),
                         m_rigs.end());
            rebuild_hot_list();
            prune_actors_locked();
            message = why;
            return false;
        }

        rig->component = component;
        rig->vtable = vtable;
        rig->object_index = object_index;
        rig->object_class = object_class;
        rig->label = label;
        rig->owner = owner;
        const std::string key = actor.empty() ? std::string(kPlayerActor) : actor;
        if (rig->actor_key != key)
        {
            rig->reference.clear();
        }
        rig->actor_key = key;
        rig->actor = &actor_locked(key);
        rig->primary = primary;
        const bool was_stale = rig->stale;
        rig->stale = false;
        if (!unchanged || was_stale)
        {
            rig->frames = 0;
        }
        prune_actors_locked();

        rebuild_hot_list();
        rebuild_skeleton_view();
        message = "tracking " + label + " (" + std::to_string(rig->sculptor.bone_count()) + " bones)";
        return true;
    }

    void Registry::set_reference_pose(uintptr_t component, std::vector<Xform> local_pose)
    {
        std::lock_guard guard(m_lock);
        Rig* rig = find_rig(component);
        if (!rig || local_pose.size() != static_cast<size_t>(rig->sculptor.bone_count()))
        {
            return;
        }
        rig->reference = std::move(local_pose); // kept for when this character becomes active
        if (m_view.names != rig->sculptor.names() || rig->actor_key != m_active)
        {
            return;
        }
        measure_mirror_locked(*rig, rig->reference, true, "the reference pose");
        m_mirror_from_reference = m_mirror.centre_axis >= 0;
    }

    std::vector<uintptr_t> Registry::tracked_components() const
    {
        std::lock_guard guard(m_lock);
        std::vector<uintptr_t> out;
        for (const auto& rig : m_rigs)
        {
            if (!rig->stale)
            {
                out.push_back(rig->component);
            }
        }
        return out;
    }

    uintptr_t Registry::primary_component() const
    {
        std::lock_guard guard(m_lock);
        uintptr_t best = 0;
        int32_t bones = -1;
        for (const auto& rig : m_rigs)
        {
            if (rig->stale || rig->actor_key != m_active)
            {
                continue;
            }
            if (rig->primary)
            {
                return rig->component;
            }
            if (rig->sculptor.bone_count() > bones)
            {
                bones = rig->sculptor.bone_count();
                best = rig->component;
            }
        }
        return best;
    }

    void Registry::untrack(uintptr_t component)
    {
        std::lock_guard guard(m_lock);
        const auto before = m_rigs.size();
        m_rigs.erase(std::remove_if(m_rigs.begin(), m_rigs.end(),
                                    [&](const auto& r) {
                                        return r->component == component;
                                    }),
                     m_rigs.end());
        if (m_rigs.size() != before)
        {
            rebuild_hot_list();
            rebuild_skeleton_view();
            prune_actors_locked();
        }
    }

    void Registry::untrack_all()
    {
        std::lock_guard guard(m_lock);
        m_rigs.clear();
        rebuild_hot_list();
        rebuild_skeleton_view();
        prune_actors_locked();
    }

    bool Registry::is_tracked(uintptr_t component) const
    {
        std::lock_guard guard(m_lock);
        const Rig* rig = find_rig(component);
        return rig && !rig->stale;
    }

    void Registry::set_layout(const PoseLayout& layout)
    {
        std::lock_guard guard(m_lock);
        m_layout = layout;
    }

    PoseLayout Registry::layout() const
    {
        std::lock_guard guard(m_lock);
        return m_layout;
    }

    void Registry::on_pose_finalized(void* component)
    {
        // Bit 0 encodes pre-finalize pass (Editable buffer before FinalizeBoneTransform flips it).
        const uintptr_t raw = reinterpret_cast<uintptr_t>(component);
        const bool pre_flip = (raw & 1ull) != 0;
        const uintptr_t self = raw & ~1ull;

        // Runs for every skeletal mesh in the game, every frame: reject untracked ones
        // with a few plain loads before touching the lock.
        const size_t used = m_hot_count.load(std::memory_order_acquire);
        if (used == 0 || self == 0)
        {
            return;
        }
        bool hot = false;
        for (size_t i = 0; i < used; ++i)
        {
            if (m_hot[i].load(std::memory_order_relaxed) == self)
            {
                hot = true;
                break;
            }
        }
        if (!hot)
        {
            return;
        }

        std::lock_guard guard(m_lock);
        Rig* rig = find_rig(self);
        if (!rig || rig->stale || !m_layout.valid())
        {
            return;
        }

        // Same object as when Lua registered it?
        if (peek<uintptr_t>(self) != rig->vtable || peek<int32_t>(self + kObjIndexOffset) != rig->object_index ||
            peek<uintptr_t>(self + kObjClassOffset) != rig->object_class)
        {
            rig->stale = true;
            rebuild_skeleton_view();
            request_rescan();
            return;
        }

        uint32_t idx_off = m_layout.read_index;
        if (pre_flip)
        {
            const uint32_t ed = anomaly_uuepbs::hook_bridge::editable_index_offset();
            if (ed == 0 || ed == m_layout.read_index)
            {
                return;
            }
            idx_off = ed;
        }
        const int32_t read = peek<int32_t>(self + idx_off);
        if (read != 0 && read != 1)
        {
            return;
        }
        const RawArray pose = peek<RawArray>(self + m_layout.buffers + static_cast<uintptr_t>(read) * m_layout.array_stride);
        if (!pose.data || pose.num <= 0)
        {
            return;
        }
        if (pose.num != rig->sculptor.bone_count())
        {
            // Mesh swapped under us: stop touching it until Lua re-registers the bones.
            rig->stale = true;
            rig->sculptor.forget_buffers();
            rebuild_skeleton_view();
            request_rescan();
            return;
        }

        // Each mesh is sculpted with its own character's edits. An extra mesh (head, face, eyes, hair...) that copies
        // the main mesh's finished pose is told apart inside the sculptor (RigSculptor::decide_copy): the bones it
        // shares with the main mesh already carry the edits and are left alone, its own bones are still edited.
        const bool on = applying(); // off, or showing the original for a before/after compare
        const uint64_t wanted = rig->actor->revision | (on ? 0 : kDisabledBit);
        const EditBook& book = on ? rig->actor->book : m_empty_book;
        rig->sculptor.set_ground(m_ground); // cheap when unchanged; a change forces the re-bind below
        {
            // Hand Contact: the main mesh only (meshes copying its pose get the corrected arms with it), and only
            // while the character plays one of the listed animations when there is a list.
            HandOptions h = m_hands;
            h.enabled = h.enabled && hands_wanted_locked(*rig);
            rig->sculptor.set_hands(h);
        }
        // Auto Ground: the character's main mesh measures the lift. Its other meshes (head, outfit - even ones on
        // the full skeleton with legs) compare their pose with the main mesh's: a pose copied from the main mesh's
        // grounded pose needs nothing more; one animated on its own is lifted the same way.
        rig->sculptor.set_ground_primary(rig->primary); // (before the bind: other meshes plan a little differently)
        const bool proportions = has_proportions(book);
        const uint64_t body_rev = proportions ? BodyMapSource::instance().revision() : 0;
        if (rig->sculptor.bound_revision() != wanted || rig->bound_body != body_rev)
        {
            if (proportions)
            {
                // Character Scale: fold the proportion sliders into this rig's bone edits.
                if (rig->body_revision != body_rev)
                {
                    BoneDictionary dict;
                    std::vector<UserGroup> user;
                    std::string status;
                    BodyMapSource::instance().get(dict, user, status);
                    rig->body = resolve_body_groups(rig->sculptor.names(), rig->sculptor.parents(), dict, user);
                    rig->body_revision = body_rev;
                    // Which way each bone runs, from this frame's pose (Length / Girth sliders).
                    std::vector<Xform> live(static_cast<size_t>(pose.num));
                    for (int32_t i = 0; i < pose.num; ++i)
                    {
                        if (m_layout.elem_size == 96)
                        {
                            live[i] = static_cast<const Xform*>(pose.data)[i];
                        }
                        else
                        {
                            const XformF& f = static_cast<const XformF*>(pose.data)[i];
                            for (int a = 0; a < 4; ++a)
                            {
                                live[i].rot[a] = f.rot[a];
                                live[i].pos[a] = f.pos[a];
                                live[i].scl[a] = f.scl[a];
                            }
                        }
                    }
                    measure_long_axes(rig->body, rig->sculptor.names(), rig->sculptor.parents(), live);
                }
                double world = 1.0;
                const EditBook folded = apply_proportions(book, rig->body, world);
                rig->sculptor.bind(folded, wanted, world);
            }
            else
            {
                rig->sculptor.bind(book, wanted);
            }
            rig->bound_body = body_rev;
        }
        rig->sculptor.set_shared_lift(rig->actor->ground_lift);
        if (!rig->primary)
        {
            if (rig->probe_name != rig->actor->hip_bone)
            {
                rig->probe_name = rig->actor->hip_bone;
                rig->probe_index = rig->probe_name.empty() ? -1 : rig->sculptor.find(rig->probe_name);
            }
            rig->sculptor.set_lift_probe(rig->probe_index, rig->actor->hip_before, rig->actor->hip_after);
            // Copy detection: map this mesh's bones onto the main mesh's by name (rebuilt when the main mesh changes).
            Actor& a = *rig->actor;
            if (rig->follow_revision != a.main_revision)
            {
                rig->follow_revision = a.main_revision;
                const auto& names = rig->sculptor.names();
                rig->follow_map.assign(names.size(), -1);
                for (size_t i = 0; i < names.size(); ++i)
                {
                    const auto it = a.main_lookup.find(fold_case(names[i]));
                    if (it != a.main_lookup.end())
                    {
                        rig->follow_map[i] = it->second;
                    }
                }
            }
            const bool ready = !a.main_lookup.empty() && a.main_before.size() == static_cast<size_t>(a.main_bones) * RigSculptor::kPublishStride &&
                               a.main_after.size() == a.main_before.size() && rig->follow_map.size() == rig->sculptor.names().size();
            rig->sculptor.set_follow_reference(ready ? rig->follow_map.data() : nullptr, ready ? a.main_before.data() : nullptr,
                                               ready ? a.main_after.data() : nullptr, ready ? static_cast<size_t>(a.main_bones) : 0);
        }
        struct LiftOut
        {
            Rig* rig;
            ~LiftOut()
            {
                if (!rig->primary)
                {
                    return;
                }
                Actor& a = *rig->actor;
                // the main mesh's bones and their positions before / after, for the other meshes
                if (a.main_component != rig->component || a.main_bones != rig->sculptor.bone_count())
                {
                    a.main_component = rig->component;
                    a.main_bones = rig->sculptor.bone_count();
                    a.main_lookup.clear();
                    const auto& names = rig->sculptor.names();
                    for (size_t i = 0; i < names.size(); ++i)
                    {
                        a.main_lookup.emplace(fold_case(names[i]), static_cast<int32_t>(i));
                    }
                    ++a.main_revision;
                }
                if (rig->sculptor.published_before().size() == static_cast<size_t>(a.main_bones) * RigSculptor::kPublishStride)
                {
                    a.main_before = rig->sculptor.published_before();
                    a.main_after = rig->sculptor.published_after();
                }
                if (rig->sculptor.has_legs())
                {
                    a.ground_lift = rig->sculptor.last_lift();
                    const int32_t hip = rig->sculptor.hip_bone();
                    a.hip_bone = hip >= 0 ? fold_case(rig->sculptor.names()[hip]) : std::string();
                    a.hip_before = rig->sculptor.hip_before();
                    a.hip_after = rig->sculptor.hip_after();
                }
            }
        } lift_out{rig};
        // No reference pose from Lua: measure mirroring from an early live frame instead
        // (before this frame's edits are applied).
        if (!pre_flip && rig->frames + 1 == kLiveMirrorFrame && !m_mirror_from_reference && m_mirror.centre_axis < 0 && m_view.names == rig->sculptor.names())
        {
            std::vector<Xform> live(static_cast<size_t>(pose.num));
            for (int32_t i = 0; i < pose.num; ++i)
            {
                if (m_layout.elem_size == 96)
                {
                    live[i] = static_cast<const Xform*>(pose.data)[i];
                }
                else
                {
                    const XformF& f = static_cast<const XformF*>(pose.data)[i];
                    for (int a = 0; a < 4; ++a)
                    {
                        live[i].rot[a] = f.rot[a];
                        live[i].pos[a] = f.pos[a];
                        live[i].scl[a] = f.scl[a];
                    }
                }
            }
            measure_mirror_locked(*rig, live, false, "a live pose");
        }

        if (!pre_flip)
        {
            ++rig->frames;
        }
        if (!rig->sculptor.has_work(pose.data))
        {
            return; // no sliders moved and nothing of ours to undo: leave the pose alone
        }
        int32_t written_bones = 0;
        if (m_layout.elem_size == 96)
        {
            rig->sculptor.set_quantize(false);
            written_bones = rig->sculptor.apply(static_cast<Xform*>(pose.data), pose.num);
        }
        else
        {
            // UE4: widen the bones the sculptor reads to double, sculpt, write back the ones it
            // changed. Unchanged bones round-trip exactly; untouched bones are never converted.
            auto* floats = static_cast<XformF*>(pose.data);
            rig->scratch.resize(static_cast<size_t>(pose.num));
            rig->sculptor.gather_inputs(pose.data, rig->inputs);
            for (const int32_t i : rig->inputs)
            {
                for (int a = 0; a < 4; ++a)
                {
                    rig->scratch[i].rot[a] = floats[i].rot[a];
                    rig->scratch[i].pos[a] = floats[i].pos[a];
                    rig->scratch[i].scl[a] = floats[i].scl[a];
                }
            }
            rig->sculptor.set_quantize(true);
            written_bones = rig->sculptor.apply(rig->scratch.data(), pose.num, pose.data);
            if (written_bones > 0)
            {
                for (const int32_t i : rig->sculptor.touched())
                {
                    for (int a = 0; a < 4; ++a)
                    {
                        floats[i].rot[a] = static_cast<float>(rig->scratch[i].rot[a]);
                        floats[i].pos[a] = static_cast<float>(rig->scratch[i].pos[a]);
                        floats[i].scl[a] = static_cast<float>(rig->scratch[i].scl[a]);
                    }
                }
            }
        }
        if (written_bones > 0)
        {
            anomaly_uuepbs::hook_bridge::note_write();
            if (!pre_flip)
            {
                anomaly_uuepbs::hook_bridge::mark_mesh_dirty(self);
            }
        }
    }

    void Registry::set_ground(const GroundOptions& options)
    {
        std::lock_guard guard(m_lock);
        m_ground = options;
    }

    GroundOptions Registry::ground() const
    {
        std::lock_guard guard(m_lock);
        return m_ground;
    }

    double Registry::ground_lift_of(const std::string& key) const
    {
        std::lock_guard guard(m_lock);
        const auto it = m_actors.find(key);
        return it == m_actors.end() ? 0.0 : it->second.ground_lift;
    }

    std::string Registry::ground_report() const
    {
        std::lock_guard guard(m_lock);
        std::string out;
        for (const auto& rig : m_rigs)
        {
            if (rig->stale || !rig->actor || rig->actor->book.empty() || rig->frames == 0)
            {
                continue;
            }
            out += "  " + rig->owner + " / " + rig->label + " (" + std::to_string(rig->sculptor.legs().size()) + " legs): " +
                   rig->sculptor.ground_report() + "\n";
        }
        return out;
    }

    void Registry::set_hands(const HandOptions& options, std::vector<std::string> anims)
    {
        std::lock_guard guard(m_lock);
        m_hands = options;
        m_hand_anims.clear();
        for (const auto& a : anims)
        {
            if (!a.empty())
            {
                m_hand_anims.push_back(fold_case(a));
            }
        }
    }

    HandOptions Registry::hands() const
    {
        std::lock_guard guard(m_lock);
        return m_hands;
    }

    std::vector<std::string> Registry::hand_anims() const
    {
        std::lock_guard guard(m_lock);
        return m_hand_anims;
    }

    void Registry::set_playing(std::map<std::string, std::string> playing)
    {
        std::lock_guard guard(m_lock);
        m_playing = std::move(playing);
    }

    bool Registry::hands_wanted_locked(const Rig& rig) const
    {
        if (!m_hands.enabled || !rig.primary)
        {
            return false;
        }
        if (m_hand_anims.empty())
        {
            return true;
        }
        const auto it = m_playing.find(rig.actor_key);
        if (it == m_playing.end() || it->second.empty())
        {
            return false;
        }
        const std::string playing = fold_case(it->second);
        for (const auto& part : m_hand_anims)
        {
            if (playing.find(part) != std::string::npos)
            {
                return true;
            }
        }
        return false;
    }

    std::string Registry::hands_report() const
    {
        std::lock_guard guard(m_lock);
        std::string out;
        for (const auto& rig : m_rigs)
        {
            if (rig->stale || !rig->primary || !rig->actor || rig->frames == 0)
            {
                continue;
            }
            const auto it = m_playing.find(rig->actor_key);
            const std::string playing = it == m_playing.end() || it->second.empty() ? "(nothing reported)" : it->second;
            std::string state = rig->sculptor.hands_report();
            if (m_hands.enabled && !hands_wanted_locked(*rig))
            {
                state = "waiting (animation not in HandContactAnims)";
            }
            else if (m_hands.enabled && rig->actor->book.empty())
            {
                state = "no sliders on this character";
            }
            out += "  " + rig->owner + " / " + rig->label + ", playing " + playing + ": " + state + "\n";
        }
        return out;
    }

    std::vector<std::string> Registry::hand_status(const std::string& key) const
    {
        std::lock_guard guard(m_lock);
        std::vector<std::string> out;
        const auto it = m_playing.find(key);
        out.push_back("Playing: " + (it == m_playing.end() || it->second.empty() ? std::string("no montage") : it->second));
        for (const auto& rig : m_rigs)
        {
            if (rig->stale || !rig->primary || rig->actor_key != key || rig->frames == 0)
            {
                continue;
            }
            if (!m_hands.enabled)
            {
                break;
            }
            if (!hands_wanted_locked(*rig))
            {
                out.push_back("Waiting: this animation is not in HandContactAnims (config.lua).");
                break;
            }
            if (rig->actor->book.empty())
            {
                out.push_back("No sliders on this character, nothing to correct.");
                break;
            }
            const RigSculptor& sc = rig->sculptor;
            if (sc.arms().empty())
            {
                out.push_back("No arms found on this skeleton (upper arm, forearm, hand by name).");
                break;
            }
            const auto& names = sc.names();
            for (size_t i = 0; i < sc.arms().size(); ++i)
            {
                const HandSample h = i < sc.hand_samples().size() ? sc.hand_samples()[i] : HandSample{};
                char line[320];
                if (h.weight <= 0.0)
                {
                    std::snprintf(line, sizeof line, "%s: free (nearest body part %s)", names[sc.arms()[i].hand].c_str(),
                                  h.anchor >= 0 ? names[h.anchor].c_str() : "none close");
                }
                else
                {
                    std::snprintf(line, sizeof line, "%s: %s %s, %.0f%% corrected, moved %.0f cm%s%s%s", names[sc.arms()[i].hand].c_str(),
                                  h.elbow ? "elbow on" : "on", h.anchor >= 0 ? names[h.anchor].c_str() : "?", h.weight * 100.0, h.moved,
                                  h.fingers > 0 ? ", fingers shaped" : "", h.turned > 0.5 || h.stretched > 1.005 ? ", shoulder/arm helping" : "",
                                  h.shortfall > 0.5 ? ", still out of reach" : "");
                }
                out.push_back(line);
            }
            for (size_t i = 0; i < sc.legs().size() && i < sc.foot_samples().size(); ++i)
            {
                const HandSample h = sc.foot_samples()[i];
                if (h.weight <= 0.0)
                {
                    continue; // feet on the ground are the usual case; only feet resting on the body are listed
                }
                char line[320];
                std::snprintf(line, sizeof line, "%s: on %s, %.0f%% corrected, moved %.0f cm%s", names[sc.legs()[i].foot].c_str(),
                              h.anchor >= 0 ? names[h.anchor].c_str() : "?", h.weight * 100.0, h.moved,
                              h.shortfall > 0.5 ? ", still out of reach" : "");
                out.push_back(line);
            }
            break;
        }
        return out;
    }

    void Registry::bump_edits(Actor& actor)
    {
        actor.revision = m_edit_revision.fetch_add(1, std::memory_order_acq_rel) + 1;
    }

    Registry::Actor& Registry::actor_locked(const std::string& key)
    {
        auto it = m_actors.find(key);
        if (it == m_actors.end())
        {
            it = m_actors.emplace(key, Actor{}).first;
            it->second.label = key == kPlayerActor ? "Player" : key;
            it->second.pick_id = key == kPlayerActor ? "auto" : key;
            bump_edits(it->second); // a revision no other actor has
        }
        return it->second;
    }

    // Characters with no edits, no meshes and not active are forgotten.
    void Registry::prune_actors_locked()
    {
        for (auto it = m_actors.begin(); it != m_actors.end();)
        {
            const bool used = it->first == m_active || it->first == kPlayerActor || !it->second.book.empty() ||
                              std::any_of(m_rigs.begin(), m_rigs.end(), [&](const auto& r) { return r->actor == &it->second; });
            it = used ? std::next(it) : m_actors.erase(it);
        }
    }

    void Registry::set_active_actor(const std::string& key_in, const std::string& label, const std::string& pick_id, const std::string& engine)
    {
        const std::string key = key_in.empty() ? std::string(kPlayerActor) : key_in;
        {
            std::lock_guard guard(m_lock);
            Actor& a = actor_locked(key);
            if (!label.empty())
            {
                a.label = label;
            }
            if (!pick_id.empty())
            {
                a.pick_id = pick_id;
            }
            if (!engine.empty())
            {
                a.engine = engine;
            }
            if (m_active == key)
            {
                return;
            }
            m_active = key;
            m_edit_revision.fetch_add(1, std::memory_order_acq_rel); // the window re-reads edits()
            rebuild_skeleton_view();
            prune_actors_locked();
        }
        std::lock_guard morph_guard(m_morph_lock);
        m_morph_active = key;
        m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
        m_morph_names_revision.fetch_add(1, std::memory_order_acq_rel);
    }

    std::string Registry::active_actor() const
    {
        std::lock_guard guard(m_lock);
        return m_active;
    }

    std::vector<std::string> Registry::scaling_actors() const
    {
        std::vector<std::string> out;
        if (!applying())
        {
            return out;
        }
        std::lock_guard guard(m_lock);
        for (const auto& [key, a] : m_actors)
        {
            if (book_scales(a.book))
            {
                out.push_back(key);
            }
        }
        return out;
    }

    std::vector<std::pair<std::string, CameraWish>> Registry::camera_wishes() const
    {
        std::vector<std::pair<std::string, CameraWish>> out;
        std::lock_guard guard(m_lock);
        for (const auto& [key, a] : m_actors)
        {
            const CameraWish w = camera_wish(a.book);
            if (w.active())
            {
                out.emplace_back(key, w);
            }
        }
        return out;
    }

    std::vector<std::pair<std::string, double>> Registry::height_wishes() const
    {
        std::vector<std::pair<std::string, double>> out;
        std::lock_guard guard(m_lock);
        for (const auto& [key, a] : m_actors)
        {
            const double h = scale_value(a.book, "height");
            if (std::fabs(h - 1.0) >= kScaleNeutralEps)
            {
                out.emplace_back(key, h);
            }
        }
        return out;
    }

    std::vector<ActorSummary> Registry::edited_actors() const
    {
        std::vector<ActorSummary> out;
        std::map<std::string, size_t> morph_counts;
        {
            std::lock_guard morph_guard(m_morph_lock);
            for (const auto& [key, book] : m_morph_books)
            {
                if (!book.empty())
                {
                    morph_counts[key] = book.size();
                }
            }
        }
        std::lock_guard guard(m_lock);
        for (const auto& [key, a] : m_actors)
        {
            const auto m = morph_counts.find(key);
            const size_t morphs = m == morph_counts.end() ? 0 : m->second;
            if (a.book.empty() && morphs == 0)
            {
                continue;
            }
            out.push_back({key, a.label, a.pick_id, a.book.size(), morphs, key == m_active, a.identity, a.engine});
        }
        // morphs only, character not known to the bone side (should not happen, but keep them)
        for (const auto& [key, n] : morph_counts)
        {
            if (!m_actors.count(key))
            {
                out.push_back({key, key == kPlayerActor ? "Player" : key, key == kPlayerActor ? "auto" : key, 0, n, key == m_active, {}});
            }
        }
        std::stable_partition(out.begin(), out.end(), [](const ActorSummary& s) { return s.active; });
        return out;
    }

    void Registry::forget_actor(const std::string& key, bool forget_memory)
    {
        {
            std::lock_guard guard(m_lock);
            const auto it = m_actors.find(key);
            if (it != m_actors.end())
            {
                if (!it->second.identity.empty())
                {
                    if (forget_memory)
                    {
                        m_forgotten.push_back(it->second.identity);
                    }
                    it->second.identity.clear(); // either way this actor no longer stands for that character
                }
                if (!it->second.book.empty())
                {
                    it->second.book.clear();
                    bump_edits(it->second);
                }
            }
            prune_actors_locked();
        }
        std::lock_guard morph_guard(m_morph_lock);
        if (m_morph_books.erase(key) > 0)
        {
            m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    void Registry::set_actor_identity(const std::string& key, const std::string& identity)
    {
        if (key.empty() || key == kPlayerActor)
        {
            return;
        }
        std::lock_guard guard(m_lock);
        actor_locked(key).identity = identity;
    }

    std::vector<CharacterBook> Registry::character_books() const
    {
        std::vector<CharacterBook> out;
        std::vector<std::string> keys;
        {
            std::lock_guard guard(m_lock);
            for (const auto& [key, a] : m_actors)
            {
                if (key != kPlayerActor && !a.identity.empty())
                {
                    out.push_back({a.identity, a.label, a.book, {}});
                    keys.push_back(key);
                }
            }
        }
        std::lock_guard morph_guard(m_morph_lock);
        for (size_t i = 0; i < out.size(); ++i)
        {
            const auto it = m_morph_books.find(keys[i]);
            if (it != m_morph_books.end())
            {
                out[i].morphs = it->second;
            }
        }
        return out;
    }

    std::vector<std::string> Registry::take_forgotten_identities()
    {
        std::lock_guard guard(m_lock);
        std::vector<std::string> out;
        out.swap(m_forgotten);
        return out;
    }

    void Registry::set_remembered(std::vector<std::string> identities)
    {
        std::lock_guard guard(m_lock);
        m_remembered = std::move(identities);
    }

    std::vector<std::string> Registry::remembered() const
    {
        std::lock_guard guard(m_lock);
        return m_remembered;
    }

    EditBook Registry::edits_of(const std::string& key) const
    {
        std::lock_guard guard(m_lock);
        const auto it = m_actors.find(key);
        return it == m_actors.end() ? EditBook{} : it->second.book;
    }

    void Registry::replace_edits_of(const std::string& key, EditBook book)
    {
        std::lock_guard guard(m_lock);
        Actor& a = actor_locked(key);
        a.book = std::move(book);
        bump_edits(a);
    }

    MorphBook Registry::morphs_of(const std::string& key) const
    {
        std::lock_guard guard(m_morph_lock);
        const auto it = m_morph_books.find(key);
        return it == m_morph_books.end() ? MorphBook{} : it->second;
    }

    void Registry::replace_morphs_of(const std::string& key, MorphBook book)
    {
        for (auto& [k, e] : book)
        {
            e.weight = clamp_morph(e.weight);
        }
        std::lock_guard guard(m_morph_lock);
        if (book.empty())
        {
            m_morph_books.erase(key);
        }
        else
        {
            m_morph_books[key] = std::move(book);
        }
        m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
    }

    std::map<std::string, MorphBook> Registry::all_morphs(uint64_t* revision) const
    {
        std::lock_guard guard(m_morph_lock);
        if (revision)
        {
            *revision = m_morph_revision.load(std::memory_order_acquire);
        }
        return m_morph_books;
    }

    EditBook Registry::edits(uint64_t* revision) const
    {
        std::lock_guard guard(m_lock);
        if (revision)
        {
            *revision = m_edit_revision.load(std::memory_order_acquire);
        }
        const auto it = m_actors.find(m_active);
        return it == m_actors.end() ? EditBook{} : it->second.book;
    }

    void Registry::set_bone(const std::string& bone, const BoneEdit& scale)
    {
        end_compare_for_edit(); // show what was just changed
        if (bone.empty())
        {
            return;
        }
        BoneEdit s = scale;
        s.clamp();
        std::lock_guard guard(m_lock);
        Actor& a = active_locked();
        EditEntry& entry = a.book[fold_case(bone)];
        entry.bone = bone;
        entry.edit = s;
        bump_edits(a);
    }

    void Registry::clear_bone(const std::string& bone)
    {
        end_compare_for_edit(); // show what was just changed
        std::lock_guard guard(m_lock);
        Actor& a = active_locked();
        if (a.book.erase(fold_case(bone)) > 0)
        {
            bump_edits(a);
        }
    }

    void Registry::replace_edits(EditBook book)
    {
        end_compare_for_edit(); // show what was just changed
        std::lock_guard guard(m_lock);
        Actor& a = active_locked();
        a.book = std::move(book);
        bump_edits(a);
    }

    void Registry::clear_edits()
    {
        end_compare_for_edit(); // show what was just changed
        std::lock_guard guard(m_lock);
        Actor& a = active_locked();
        a.book.clear();
        bump_edits(a);
    }

    void Registry::set_enabled(bool on)
    {
        m_enabled.store(on, std::memory_order_relaxed);
        m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
    }

    void Registry::set_compare(bool show_original)
    {
        if (m_compare.set_latched(show_original))
        {
            m_morph_revision.fetch_add(1, std::memory_order_acq_rel); // morphs go back to (or leave) the game's values
        }
    }

    void Registry::set_compare_held(bool down)
    {
        if (m_compare.set_held(down))
        {
            m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    void Registry::end_compare_for_edit()
    {
        set_compare(false); // the hotkey's hold is left alone: it ends when the key comes up
    }

    MorphBook Registry::morphs(uint64_t* revision) const
    {
        std::lock_guard guard(m_morph_lock);
        if (revision)
        {
            *revision = m_morph_revision.load(std::memory_order_acquire);
        }
        const auto it = m_morph_books.find(m_morph_active);
        return it == m_morph_books.end() ? MorphBook{} : it->second;
    }

    void Registry::set_morph(const std::string& morph, double weight)
    {
        end_compare_for_edit(); // show what was just changed
        if (morph.empty())
        {
            return;
        }
        std::lock_guard guard(m_morph_lock);
        MorphEntry& e = m_morph_books[m_morph_active][fold_case(morph)];
        e.name = morph;
        e.weight = clamp_morph(weight);
        m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
    }

    void Registry::clear_morph(const std::string& morph)
    {
        end_compare_for_edit(); // show what was just changed
        std::lock_guard guard(m_morph_lock);
        auto it = m_morph_books.find(m_morph_active);
        if (it != m_morph_books.end() && it->second.erase(fold_case(morph)) > 0)
        {
            if (it->second.empty())
            {
                m_morph_books.erase(it);
            }
            m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    void Registry::replace_morphs(MorphBook book)
    {
        end_compare_for_edit(); // show what was just changed
        for (auto& [key, e] : book)
        {
            e.weight = clamp_morph(e.weight);
        }
        std::lock_guard guard(m_morph_lock);
        if (book.empty())
        {
            m_morph_books.erase(m_morph_active);
        }
        else
        {
            m_morph_books[m_morph_active] = std::move(book);
        }
        m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
    }

    void Registry::clear_morphs()
    {
        end_compare_for_edit(); // show what was just changed
        std::lock_guard guard(m_morph_lock);
        m_morph_books.erase(m_morph_active);
        m_morph_revision.fetch_add(1, std::memory_order_acq_rel);
    }

    void Registry::set_morph_names(std::vector<std::string> names)
    {
        std::lock_guard guard(m_morph_lock);
        if (names != m_morph_names)
        {
            m_morph_names = std::move(names);
            m_morph_names_revision.fetch_add(1, std::memory_order_acq_rel);
        }
    }

    std::vector<std::string> Registry::morph_names(uint64_t* revision) const
    {
        std::lock_guard guard(m_morph_lock);
        if (revision)
        {
            *revision = m_morph_names_revision.load(std::memory_order_acquire);
        }
        return m_morph_names;
    }

    void Registry::set_animated_morphs(std::set<std::string> folded)
    {
        std::lock_guard guard(m_morph_lock);
        m_animated_morphs = std::move(folded);
    }

    std::set<std::string> Registry::animated_morphs() const
    {
        std::lock_guard guard(m_morph_lock);
        return m_animated_morphs;
    }

    SkeletonView Registry::skeleton(uint64_t* revision) const
    {
        std::lock_guard guard(m_lock);
        if (revision)
        {
            *revision = m_skeleton_revision.load(std::memory_order_acquire);
        }
        return m_view;
    }

    std::vector<RigSummary> Registry::rigs() const
    {
        std::lock_guard guard(m_lock);
        std::vector<RigSummary> out;
        out.reserve(m_rigs.size());
        for (const auto& rig : m_rigs)
        {
            out.push_back({rig->label, rig->owner, rig->sculptor.bone_count(), rig->frames, rig->stale, rig->primary, rig->actor_key, rig->actor_key == m_active,
                           !rig->primary && rig->sculptor.copy_state() == 1, static_cast<int32_t>(rig->sculptor.legs().size()), rig->sculptor.took_shared_lift()});
        }
        return out;
    }

    MirrorTable Registry::mirror_table() const
    {
        std::lock_guard guard(m_lock);
        return m_mirror;
    }

    std::string Registry::mirror_source() const
    {
        std::lock_guard guard(m_lock);
        return m_mirror_source;
    }

    BoneEdit Registry::mirror_edit(const std::string& bone, const BoneEdit& edit) const
    {
        std::lock_guard guard(m_lock);
        return mirror_with(m_mirror, bone, edit);
    }
} // namespace uuepbs
