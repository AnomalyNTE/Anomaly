#pragma once
// Included inside Engine. Batches plain static-mesh placements into
// UHierarchicalInstancedStaticMeshComponent (native BVH culling & LODs, no
// artificial cell fragmentation) or spatially-bucketed UInstancedStaticMeshComponent
// pools so 180,000 objects render as ~100-200 static instanced primitives on
// ~2-4 non-ticking container Actors instead of 180,000 movable AStaticMeshActors.
private:
    static constexpr double IsmCellSize = 10000.0; // Used only when falling back to non-hierarchical ISM
    static constexpr double IsmInvCellSize = 1.0 / IsmCellSize;
    static constexpr std::int32_t IsmMaxInstancesPlain = 4096;
    static constexpr std::int32_t IsmMaxInstancesHierarchical = 32768;
    static constexpr std::size_t IsmMaxPoolsPerContainer = 128;

    struct IsmPoolKey {
        std::string asset;
        std::vector<float> custom_data;
        std::int32_t cell_x{};
        std::int32_t cell_y{};
        bool collision{};
        bool dry_surface{};
        bool operator==(const IsmPoolKey&) const = default;
    };
    struct IsmPoolKeyHash {
        std::size_t operator()(const IsmPoolKey& k) const noexcept {
            std::size_t h = std::hash<std::string_view>{}(k.asset);
            const auto mix = [&](std::size_t v) noexcept {
                h ^= v + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            };
            mix(static_cast<std::size_t>(static_cast<std::uint32_t>(k.cell_x)));
            mix(static_cast<std::size_t>(static_cast<std::uint32_t>(k.cell_y)));
            mix(k.collision ? 1u : 0u);
            mix(k.dry_surface ? 1u : 0u);
            for (const float f : k.custom_data) {
                std::uint32_t bits{};
                std::memcpy(&bits, &f, sizeof(bits));
                mix(bits);
            }
            return h;
        }
    };
    struct IsmContainer {
        std::uint64_t id{};
        Handle actor{};
        std::vector<std::uint64_t> pool_ids;
    };
    struct IsmPool {
        std::uint64_t id{};
        std::uint64_t container_id{};
        Handle actor{};
        Handle component{};
        IsmPoolKey key;
        std::int32_t total_slots{};
        std::size_t live_count{};
        std::vector<std::int32_t> free_slots;
        Vector park_origin{};
        bool has_park_origin{};
        bool is_static_mobility{};
        bool dead{};
        std::int32_t last_dirty_slot{-1};
        Transform last_dirty_transform{};
    };

    std::int32_t IsmCellCoord(double v) const noexcept {
        // HISM builds an internal spatial BVH cluster tree for per-cluster frustum
        // culling and LODs, so avoid fragmenting it into 100m cells.
        if (ism_is_hierarchical_) return 0;
        if (!std::isfinite(v)) return 0;
        const double scaled = std::floor(v * IsmInvCellSize);
        if (scaled < -1000000.0) return -1000000;
        if (scaled > 1000000.0) return 1000000;
        return static_cast<std::int32_t>(scaled);
    }
    std::int32_t IsmMaxInstancesForPool() const noexcept {
        return ism_is_hierarchical_ ? IsmMaxInstancesHierarchical : IsmMaxInstancesPlain;
    }
    static bool HasEvenMirrorParity(std::uint8_t mirror_axes) noexcept {
        const unsigned bits = ((mirror_axes & 1u) ? 1u : 0u) +
                              ((mirror_axes & 2u) ? 1u : 0u) +
                              ((mirror_axes & 4u) ? 1u : 0u);
        return (bits & 1u) == 0u;
    }

    bool EnsureIsmApi() {
        EnsureGenCache();
        const auto gen = objects_.generation(objects_.user);
        if (ism_api_generation_ != gen) {
            ism_api_generation_ = gen;
            ism_api_state_ = 0;
            ism_add_mode_ = 0;
            ism_add_batch_mode_ = 0;
            ism_is_hierarchical_ = false;
            add_comp_by_class_state_ = 0;
            ism_add_ws_state_ = 0;
            ism_add_ws_alt_state_ = 0;
            ism_add_local_state_ = 0;
            ism_add_batch_ws_state_ = 0;
            ism_add_batch_local_state_ = 0;
            ism_batch_upd_state_ = 0;
            ism_clear_state_ = 0;
            actor_tick_enabled_state_ = 0;
            comp_tick_enabled_state_ = 0;
            comp_nav_affect_state_ = 0;
            comp_overlap_events_state_ = 0;
            comp_notify_hit_state_ = 0;
            ism_component_class_ = {};
        }
        if (ism_api_state_ < 0) return false;
        if (ism_api_state_ > 0 && Resolve(ism_component_class_)) return true;
        ism_api_state_ = -1;
        ism_add_mode_ = 0;
        ism_add_batch_mode_ = 0;
        ism_is_hierarchical_ = false;
        // Prefer HISM for built-in BVH per-cluster frustum culling & LODs; fall back to plain ISM.
        Handle cls = FindHandle("/Script/Engine.HierarchicalInstancedStaticMeshComponent");
        if (Resolve(cls)) {
            ism_is_hierarchical_ = true;
        } else {
            cls = FindHandle("/Script/Engine.InstancedStaticMeshComponent");
        }
        const auto cls_addr = Resolve(cls);
        if (!cls_addr || !IsA(cls_addr, "Class")) return false;

        if (!TryBindOptional(add_comp_by_class_state_, "/Script/Engine.Actor:AddComponentByClass", {
            {"Class", "ClassProperty", sizeof(Address)},
            {"bManualAttachment", "BoolProperty", 1},
            {"RelativeTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bDeferredFinish", "BoolProperty", 1},
            {"ReturnValue", "ObjectProperty", sizeof(Address)}
        })) return false;

        if (!TryBindOptional(ism_upd_tf_state_, "/Script/Engine.InstancedStaticMeshComponent:UpdateInstanceTransform", {
            {"InstanceIndex", "IntProperty", 4},
            {"NewInstanceTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bWorldSpace", "BoolProperty", 1},
            {"bMarkRenderStateDirty", "BoolProperty", 1},
            {"bTeleport", "BoolProperty", 1},
            {"ReturnValue", "BoolProperty", 1}
        })) return false;

        if (TryBindOptional(ism_add_ws_state_, "/Script/Engine.InstancedStaticMeshComponent:AddInstance", {
            {"InstanceTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"bWorldSpace", "BoolProperty", 1},
            {"ReturnValue", "IntProperty", 4}
        })) {
            ism_add_mode_ = 1;
        } else if (TryBindOptional(ism_add_ws_alt_state_, "/Script/Engine.InstancedStaticMeshComponent:AddInstanceWorldSpace", {
            {"WorldTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"ReturnValue", "IntProperty", 4}
        })) {
            ism_add_mode_ = 2;
        } else if (TryBindOptional(ism_add_local_state_, "/Script/Engine.InstancedStaticMeshComponent:AddInstance", {
            {"InstanceTransform", "StructProperty", sizeof(Transform), "Transform"},
            {"ReturnValue", "IntProperty", 4}
        })) {
            ism_add_mode_ = 3;
        } else {
            return false;
        }

        // Optional batch AddInstances for 10x+ faster loading (1 BVH build + 1 RenderStateDirty per pool).
        if (TryBindOptional(ism_count_state_, "/Script/Engine.InstancedStaticMeshComponent:GetInstanceCount", {
            {"ReturnValue", "IntProperty", 4}
        })) {
            if (TryBindOptional(ism_add_batch_ws_state_, "/Script/Engine.InstancedStaticMeshComponent:AddInstances", {
                {"InstanceTransforms", "ArrayProperty", sizeof(NativeArray)},
                {"bShouldReturnIndices", "BoolProperty", 1},
                {"bWorldSpace", "BoolProperty", 1},
                {"ReturnValue", "ArrayProperty", sizeof(NativeArray)}
            })) {
                ism_add_batch_mode_ = 1;
            } else if (TryBindOptional(ism_add_batch_local_state_, "/Script/Engine.InstancedStaticMeshComponent:AddInstances", {
                {"InstanceTransforms", "ArrayProperty", sizeof(NativeArray)},
                {"bShouldReturnIndices", "BoolProperty", 1},
                {"ReturnValue", "ArrayProperty", sizeof(NativeArray)}
            })) {
                ism_add_batch_mode_ = 2;
            }
        }

        TryBindOptional(ism_batch_upd_state_, "/Script/Engine.InstancedStaticMeshComponent:BatchUpdateInstancesTransforms", {
            {"StartInstanceIndex", "IntProperty", 4},
            {"NewInstancesTransforms", "ArrayProperty", sizeof(NativeArray)},
            {"bWorldSpace", "BoolProperty", 1},
            {"bMarkRenderStateDirty", "BoolProperty", 1},
            {"bTeleport", "BoolProperty", 1},
            {"ReturnValue", "BoolProperty", 1}
        });
        TryBindOptional(ism_clear_state_, "/Script/Engine.InstancedStaticMeshComponent:ClearInstances", {});
        TryBindOptional(actor_tick_enabled_state_, "/Script/Engine.Actor:SetActorTickEnabled", {
            {"bEnabled", "BoolProperty", 1}
        });
        TryBindOptional(comp_tick_enabled_state_, "/Script/Engine.ActorComponent:SetComponentTickEnabled", {
            {"bEnabled", "BoolProperty", 1}
        });
        TryBindOptional(comp_nav_affect_state_, "/Script/Engine.ActorComponent:SetCanEverAffectNavigation", {
            {"bRelevant", "BoolProperty", 1}
        });
        TryBindOptional(comp_overlap_events_state_, "/Script/Engine.PrimitiveComponent:SetGenerateOverlapEvents", {
            {"bInGenerateOverlapEvents", "BoolProperty", 1}
        });
        TryBindOptional(comp_notify_hit_state_, "/Script/Engine.PrimitiveComponent:SetNotifyRigidBodyCollision", {
            {"bNewNotifyRigidBodyCollision", "BoolProperty", 1}
        });
        ism_component_class_ = cls;
        ism_api_state_ = 1;
        return true;
    }

    void OptimizeStaticPrimitive(Address comp) {
        if (!comp) return;
        if (comp_tick_enabled_state_ > 0) {
            try { Set(comp, "ActorComponent:SetComponentTickEnabled", "bEnabled", false); } catch (...) {}
        }
        if (comp_nav_affect_state_ > 0) {
            try { Set(comp, "ActorComponent:SetCanEverAffectNavigation", "bRelevant", false); } catch (...) {}
        }
        if (comp_overlap_events_state_ > 0) {
            try { Set(comp, "PrimitiveComponent:SetGenerateOverlapEvents", "bInGenerateOverlapEvents", false); } catch (...) {}
        }
        if (comp_notify_hit_state_ > 0) {
            try { Set(comp, "PrimitiveComponent:SetNotifyRigidBodyCollision", "bNewNotifyRigidBodyCollision", false); } catch (...) {}
        }
    }

    std::int32_t CallAddInstance(Address comp, const Transform& tf) {
        if (ism_add_mode_ == 1) {
            return Call("/Script/Engine.InstancedStaticMeshComponent:AddInstance", comp, [&](Parameters& p) {
                p.Put("InstanceTransform", tf);
                p.Put("bWorldSpace", true);
            }).Get<std::int32_t>("ReturnValue");
        }
        if (ism_add_mode_ == 2) {
            return Call("/Script/Engine.InstancedStaticMeshComponent:AddInstanceWorldSpace", comp, [&](Parameters& p) {
                p.Put("WorldTransform", tf);
            }).Get<std::int32_t>("ReturnValue");
        }
        return Call("/Script/Engine.InstancedStaticMeshComponent:AddInstance", comp, [&](Parameters& p) {
            p.Put("InstanceTransform", tf);
        }).Get<std::int32_t>("ReturnValue");
    }

    void ClearIsmDirty(IsmPool& pool) noexcept {
        if (pool.last_dirty_slot < 0) return;
        pool.last_dirty_slot = -1;
        ism_dirty_pools_.erase(pool.id);
    }

    void RecordIsmUpdate(IsmPool& pool, std::int32_t slot, const Transform& tf, bool mark_dirty) {
        if (mark_dirty) return ClearIsmDirty(pool);
        if (pool.last_dirty_slot < 0) ism_dirty_pools_.insert(pool.id);
        pool.last_dirty_slot = slot;
        pool.last_dirty_transform = tf;
    }

    bool CallAddInstancesBatch(IsmPool& pool, Address comp, const std::vector<Transform>& transforms, std::int32_t& out_first_slot) {
        if (ism_add_batch_mode_ == 0 || ism_count_state_ <= 0 || transforms.empty()) return false;
        const auto before = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstanceCount", comp).Get<std::int32_t>("ReturnValue");
        if (before < 0) return false;
        const auto n = static_cast<std::int32_t>(transforms.size());
        const NativeArray view{reinterpret_cast<Address>(transforms.data()), n, n};
        NativeArray ret{};
        if (ism_add_batch_mode_ == 1) {
            ret = Call("/Script/Engine.InstancedStaticMeshComponent:AddInstances", comp, [&](Parameters& p) {
                p.Put("InstanceTransforms", view);
                p.Put("bShouldReturnIndices", false);
                p.Put("bWorldSpace", true);
            }).Get<NativeArray>("ReturnValue");
        } else {
            ret = Call("/Script/Engine.InstancedStaticMeshComponent:AddInstances", comp, [&](Parameters& p) {
                p.Put("InstanceTransforms", view);
                p.Put("bShouldReturnIndices", false);
            }).Get<NativeArray>("ReturnValue");
        }
        if (ret.data) {
            if (const auto fm = profile_.Address("ue5.FMemory.Free"); fm != 0) FreeNativeMemory(fm, ret.data);
        }
        const auto after = Call("/Script/Engine.InstancedStaticMeshComponent:GetInstanceCount", comp).Get<std::int32_t>("ReturnValue");
        if (after == before) return false;
        ClearIsmDirty(pool);
        if (after < before || after - before != n) {
            // A partial append must not be followed by a second, duplicate batch.
            for (auto slot = before; slot < after; ++slot) {
                ParkIsmSlot(pool, comp, slot, true);
                pool.free_slots.push_back(slot);
            }
            pool.total_slots = std::max(pool.total_slots, after);
            LocalizedStatus("error.spawn", "The engine could not create this object");
        }
        out_first_slot = before;
        return true;
    }

    bool CallUpdateInstance(IsmPool& pool, Address comp, std::int32_t index, const Transform& tf, bool mark_dirty) {
        const bool ok = Call("/Script/Engine.InstancedStaticMeshComponent:UpdateInstanceTransform", comp, [&](Parameters& p) {
            p.Put("InstanceIndex", index);
            p.Put("NewInstanceTransform", tf);
            p.Put("bWorldSpace", true);
            p.Put("bMarkRenderStateDirty", mark_dirty);
            p.Put("bTeleport", true);
        }).Get<bool>("ReturnValue");
        if (ok) RecordIsmUpdate(pool, index, tf, mark_dirty);
        return ok;
    }

    bool CallBatchUpdateInstances(IsmPool& pool, Address comp, std::int32_t start_index, std::span<const Transform> transforms, bool mark_dirty) {
        if (ism_batch_upd_state_ <= 0 || transforms.empty()) return false;
        const auto n = static_cast<std::int32_t>(transforms.size());
        const NativeArray view{reinterpret_cast<Address>(transforms.data()), n, n};
        const bool ok = Call("/Script/Engine.InstancedStaticMeshComponent:BatchUpdateInstancesTransforms", comp, [&](Parameters& p) {
            p.Put("StartInstanceIndex", start_index);
            p.Put("NewInstancesTransforms", view);
            p.Put("bWorldSpace", true);
            p.Put("bMarkRenderStateDirty", mark_dirty);
            p.Put("bTeleport", true);
        }).Get<bool>("ReturnValue");
        if (ok) RecordIsmUpdate(pool, start_index + n - 1, transforms.back(), mark_dirty);
        return ok;
    }

    IsmContainer& AcquireIsmContainer() {
        for (auto& [cid, container] : ism_containers_) {
            if (container.pool_ids.size() < IsmMaxPoolsPerContainer && ActorAlive(container.actor))
                return container;
        }
        const auto type = CachedRequire(static_mesh_actor_class_, "/Script/Engine.StaticMeshActor");
        const auto statics = CachedRequire(gameplay_statics_, "/Script/Engine.Default__GameplayStatics");
        const auto world = World();
        if (!world || !IsA(world, "World")) LocalizedStatus("error.world", "The current world is unavailable");
        const Transform origin{};
        const auto actor = Call("/Script/Engine.GameplayStatics:BeginDeferredActorSpawnFromClass", statics, [&](Parameters& p) {
            p.Put("WorldContextObject", world);
            p.Put("ActorClass", type);
            p.Put("SpawnTransform", origin);
            p.Put("CollisionHandlingOverride", std::uint8_t{1});
            p.Put("Owner", Address{});
            p.Put("TransformScaleMethod", std::uint8_t{0});
        }).Get<Address>("ReturnValue");
        if (!actor) LocalizedStatus("error.spawn", "The engine could not create this object");
        try {
            Set(actor, "Actor:SetLifeSpan", "InLifespan", lease_seconds_);
            Set(actor, "Actor:SetReplicates", "bInReplicates", false);
            Set(actor, "Actor:SetReplicateMovement", "bInReplicateMovement", false);
            if (const auto root = ObjectField(actor, "StaticMeshComponent")) {
                Set(root, "SceneComponent:SetMobility", "NewMobility", std::uint8_t{0});
                Set(root, "PrimitiveComponent:SetSimulatePhysics", "bSimulate", false);
                Set(root, "PrimitiveComponent:SetCollisionEnabled", "NewType", std::uint8_t{0});
                OptimizeStaticPrimitive(root);
            }
            Set(actor, "Actor:SetActorEnableCollision", "bNewActorEnableCollision", true);
            if (Call("/Script/Engine.GameplayStatics:FinishSpawningActor", statics, [&](Parameters& p) {
                p.Put("Actor", actor);
                p.Put("SpawnTransform", origin);
                p.Put("TransformScaleMethod", std::uint8_t{0});
            }).Get<Address>("ReturnValue") != actor)
                LocalizedStatus("error.spawn", "The engine could not create this object");
            if (actor_tick_enabled_state_ > 0) {
                try { Set(actor, "Actor:SetActorTickEnabled", "bEnabled", false); } catch (...) {}
            }
            const auto pinned = Pin(actor);
            if (!pinned.id) LocalizedStatus("error.spawn", "The engine could not create this object");
            const auto cid = ++ism_next_container_id_;
            auto [it, inserted] = ism_containers_.emplace(cid, IsmContainer{cid, pinned, {}});
            return it->second;
        } catch (...) {
            try { Call("/Script/Engine.Actor:K2_DestroyActor", actor); } catch (...) {}
            throw;
        }
    }

    IsmPool& AcquireIsmPool(const IsmPoolKey& key, Address mesh, std::int32_t min_free_capacity = 1) {
        const auto max_inst = IsmMaxInstancesForPool();
        if (const auto bucket_it = ism_pools_by_key_.find(key); bucket_it != ism_pools_by_key_.end()) {
            for (const auto pid : bucket_it->second) {
                const auto it = ism_pools_.find(pid);
                if (it == ism_pools_.end() || it->second.dead) continue;
                auto& pool = it->second;
                const bool fits = min_free_capacity <= 1
                    ? (!pool.free_slots.empty() || pool.total_slots < max_inst)
                    : (pool.free_slots.empty() && pool.total_slots + min_free_capacity <= max_inst);
                if (fits && Resolve(pool.component) && ActorAlive(pool.actor)) {
                    return pool;
                }
            }
        }
        auto& container = AcquireIsmContainer();
        Address comp{};
        try {
            const auto actor = Resolve(container.actor);
            const auto comp_class = Resolve(ism_component_class_);
            if (!actor || !comp_class) LocalizedStatus("error.spawn", "The engine could not create this object");
            comp = Call("/Script/Engine.Actor:AddComponentByClass", actor, [&](Parameters& p) {
                p.Put("Class", comp_class);
                p.Put("bManualAttachment", false);
                p.Put("RelativeTransform", Transform{});
                p.Put("bDeferredFinish", false);
            }).Get<Address>("ReturnValue");
            auto pool = ConfigureIsmPool(container, comp, mesh, key);
            const auto pid = pool.id;
            container.pool_ids.reserve(container.pool_ids.size() + 1);
            auto& bucket_ids = ism_pools_by_key_[key];
            bucket_ids.reserve(bucket_ids.size() + 1);
            auto& inserted = ism_pools_.emplace(pid, std::move(pool)).first->second;
            container.pool_ids.push_back(pid);
            bucket_ids.push_back(pid);
            return inserted;
        } catch (...) {
            if (const auto bucket_it = ism_pools_by_key_.find(key);
                bucket_it != ism_pools_by_key_.end() && bucket_it->second.empty()) {
                ism_pools_by_key_.erase(bucket_it);
            }
            if (comp && !container.pool_ids.empty()) DestroyIsmComponent(comp);
            MaybeRetireEmptyContainer(container.id);
            throw;
        }
    }

    void DestroyIsmComponent(Address comp) noexcept {
        try {
            constexpr auto path = "/Script/Engine.ActorComponent:K2_DestroyComponent";
            Bind(path, {{"Object", "ObjectProperty", sizeof(Address)}});
            Call(path, comp, [&](Parameters& p) { p.Put("Object", comp); });
        } catch (...) {}
    }

    // A new pool isn't owned by an item until its first successful append.
    struct EmptyPoolCleanup {
        Engine& engine;
        std::uint64_t id;
        EmptyPoolCleanup(Engine& owner, const IsmPool& pool)
            : engine(owner), id(pool.total_slots ? 0 : pool.id) {}
        ~EmptyPoolCleanup() {
            if (!id) return;
            const auto it = engine.ism_pools_.find(id);
            if (it == engine.ism_pools_.end() || it->second.live_count) return;
            const auto cid = it->second.container_id;
            auto& ids = engine.ism_containers_.at(cid).pool_ids;
            std::erase(ids, id);
            if (!ids.empty()) {
                try {
                    if (const auto comp = engine.Resolve(it->second.component)) engine.DestroyIsmComponent(comp);
                } catch (...) {}
            }
            engine.ForgetIsmPool(id);
            if (ids.empty()) engine.MaybeRetireEmptyContainer(cid);
        }
    };

    IsmPool ConfigureIsmPool(const IsmContainer& container, Address comp, Address mesh, const IsmPoolKey& key) {
        if (!comp || !IsA(comp, "InstancedStaticMeshComponent"))
            LocalizedStatus("error.spawn", "The engine could not create this object");
        // SetMobility(Movable) while assigning the mesh, disable tick/nav/overlaps,
        // then switch to Static so UE5 caches VSM shadow pages and skips movable updates.
        Set(comp, "SceneComponent:SetMobility", "NewMobility", std::uint8_t{2});
        if (!Call("/Script/Engine.StaticMeshComponent:SetStaticMesh", comp, [&](Parameters& p) {
            p.Put("NewMesh", mesh);
        }).Get<bool>("ReturnValue"))
            LocalizedStatus("error.mesh", "The engine did not accept this mesh");
        Set(comp, "PrimitiveComponent:SetSimulatePhysics", "bSimulate", false);
        if (key.collision) SetBlockingProfile(comp);
        Set(comp, "PrimitiveComponent:SetCollisionResponseToAllChannels", "NewResponse", std::uint8_t{2});
        Set(comp, "PrimitiveComponent:SetCollisionEnabled", "NewType", std::uint8_t(key.collision ? 3 : 0));
        OptimizeStaticPrimitive(comp);
        if (!key.custom_data.empty()) ApplyCustomDataToBody(comp, key.custom_data);
        if (key.dry_surface) ApplyDrySurface(comp);
        bool static_ok = false;
        try {
            Set(comp, "SceneComponent:SetMobility", "NewMobility", std::uint8_t{0});
            static_ok = true;
        } catch (...) {}
        const auto pinned_comp = Pin(comp);
        if (!pinned_comp.id) LocalizedStatus("error.spawn", "The engine could not create this object");
        IsmPool pool{};
        pool.id = ++ism_next_pool_id_;
        pool.container_id = container.id;
        pool.actor = container.actor;
        pool.component = pinned_comp;
        pool.key = key;
        pool.is_static_mobility = static_ok;
        return pool;
    }

    std::pair<Vector, Vector> IsmLocalBounds(const LiveItem& item, Address comp, Address mesh = 0) {
        if (comp) return StaticLocalBounds(item, comp);
        EnsureGenCache();
        if (const auto found = mesh_bounds_cache_.find(item.item.asset); found != mesh_bounds_cache_.end())
            return found->second;
        if (!mesh) mesh = LoadedMesh(item.item.asset);
        if (TryBindOptional(static_mesh_bounds_state_, "/Script/Engine.StaticMesh:GetBounds", {
                {"ReturnValue", "StructProperty", sizeof(MeshBounds), "BoxSphereBounds"}})) {
            const auto mb = Call("/Script/Engine.StaticMesh:GetBounds", mesh).Get<MeshBounds>("ReturnValue");
            const std::pair bounds{editor::geometry::Sub(mb.origin, mb.extent), editor::geometry::Add(mb.origin, mb.extent)};
            if (mesh_bounds_cache_.size() < 8192) mesh_bounds_cache_.emplace(item.item.asset, bounds);
            return bounds;
        }
        const auto pos = item.item.pose.position;
        auto& pool = AcquireIsmPool({item.item.asset, {}, IsmCellCoord(pos[0]), IsmCellCoord(pos[1]), false}, mesh);
        EmptyPoolCleanup cleanup{*this, pool};
        const auto component = Resolve(pool.component);
        if (!component) LocalizedStatus("error.stale", "This placed object no longer exists");
        return StaticLocalBounds(item, component);
    }

    void ComputeIsmBounds(LiveItem& item, const std::pair<Vector, Vector>& bounds, const Transform& actual) noexcept {
        const auto& [lo, hi] = bounds;
        for (std::size_t i = 0; i < 8; ++i) {
            Vector point{};
            for (std::size_t axis = 0; axis < 3; ++axis)
                point[axis] = (i & (std::size_t{1} << axis)) ? hi[axis] : lo[axis];
            item.corners[i] = editor::TransformPoint(actual, point);
        }
        for (std::size_t axis = 0; axis < 3; ++axis) {
            double low = item.corners[0][axis], high = low;
            for (const auto& point : item.corners) {
                low = std::min(low, point[axis]);
                high = std::max(high, point[axis]);
            }
            item.center[axis] = (low + high) / 2;
            item.extent[axis] = (high - low) / 2;
        }
        if (const auto found = surface_anchors_.find(item.item.asset); found != surface_anchors_.end() && found->second) {
            item.local_anchor = *found->second;
            item.has_local_anchor = true;
            item.anchor = editor::TransformPoint(actual, item.local_anchor);
        } else {
            item.has_local_anchor = false;
            item.anchor = item.center;
        }
    }

    void ParkIsmSlot(IsmPool& pool, Address comp, std::int32_t slot, bool batch_dirty) {
        Transform parked{};
        parked.translation = pool.has_park_origin ? pool.park_origin : Vector{0.0, 0.0, 0.0};
        parked.scale = {0.0, 0.0, 0.0};
        bool ok = false;
        try { ok = CallUpdateInstance(pool, comp, slot, parked, !batch_dirty); } catch (...) {}
        if (!ok) {
            parked.translation[2] -= 50000.0;
            parked.scale = {0.0001, 0.0001, 0.0001};
            ok = CallUpdateInstance(pool, comp, slot, parked, !batch_dirty);
        }
        if (!ok) LocalizedStatus("error.move", "The engine rejected this transform");
    }

    void ForgetIsmPool(std::uint64_t pid) noexcept {
        ism_dirty_pools_.erase(pid);
        const auto pit = ism_pools_.find(pid);
        if (pit == ism_pools_.end()) return;
        if (const auto kit = ism_pools_by_key_.find(pit->second.key); kit != ism_pools_by_key_.end()) {
            std::erase(kit->second, pid);
            if (kit->second.empty()) ism_pools_by_key_.erase(kit);
        }
        ism_pools_.erase(pit);
    }

    void MaybeRetireEmptyContainer(std::uint64_t container_id) noexcept {
        const auto cit = ism_containers_.find(container_id);
        if (cit == ism_containers_.end()) return;
        for (const auto pid : cit->second.pool_ids) {
            const auto pit = ism_pools_.find(pid);
            if (pit != ism_pools_.end() && pit->second.live_count > 0 && !pit->second.dead) return;
        }
        try {
            if (const auto actor = Resolve(cit->second.actor); actor && ActorAlive(cit->second.actor))
                Call("/Script/Engine.Actor:K2_DestroyActor", actor);
        } catch (...) {}
        for (const auto pid : cit->second.pool_ids) ForgetIsmPool(pid);
        ism_containers_.erase(cit);
    }

    void ReleaseIsmSlot(IsmPool& pool, std::int32_t slot, bool batch_dirty) {
        const auto comp = Resolve(pool.component);
        bool cleared = false;
        if (comp && !pool.dead && pool.live_count == 1 && ism_clear_state_ > 0) {
            try {
                Call("/Script/Engine.InstancedStaticMeshComponent:ClearInstances", comp);
                cleared = true;
            } catch (...) {}
        }
        if (cleared) {
            pool.free_slots.clear();
            pool.total_slots = 0;
            ClearIsmDirty(pool);
        } else if (comp && !pool.dead) {
            pool.free_slots.push_back(slot);
            try { ParkIsmSlot(pool, comp, slot, batch_dirty); }
            catch (...) { pool.free_slots.pop_back(); throw; }
        }
        if (--pool.live_count == 0) MaybeRetireEmptyContainer(pool.container_id);
    }

    void DetachFromIsmPool(LiveItem& item, bool batch_dirty) {
        if (item.ism_pool_id && item.ism_instance_index >= 0) {
            const auto it = ism_pools_.find(item.ism_pool_id);
            if (it != ism_pools_.end()) ReleaseIsmSlot(it->second, item.ism_instance_index, batch_dirty);
        }
        item.ism_pool_id = 0;
        item.ism_instance_index = -1;
        item.actor = {};
    }

    std::int32_t AllocateIsmSlot(IsmPool& pool, Address comp, const Transform& actual, bool batch_dirty) {
        const bool reuse = !pool.free_slots.empty();
        const auto assign = [&]() -> std::int32_t {
            if (!reuse) return CallAddInstance(comp, actual);
            const auto slot = pool.free_slots.back();
            return CallUpdateInstance(pool, comp, slot, actual, !batch_dirty) ? slot : -1;
        };
        auto slot = assign();
        if (slot < 0 && pool.is_static_mobility) {
            Set(comp, "SceneComponent:SetMobility", "NewMobility", std::uint8_t{2});
            pool.is_static_mobility = false;
            slot = assign();
        }
        if (slot < 0) LocalizedStatus("error.spawn", "The engine could not create this object");
        if (reuse) pool.free_slots.pop_back();
        else {
            ClearIsmDirty(pool);
            pool.total_slots = std::max(pool.total_slots, slot + 1);
        }
        ++pool.live_count;
        if (!pool.has_park_origin) {
            pool.park_origin = actual.translation;
            pool.has_park_origin = true;
        }
        return slot;
    }

    void AttachToIsmPool(LiveItem& item, Address mesh, bool collision, bool batch_dirty,
                         const std::vector<float>* custom_data = nullptr) {
        const auto actual = PlacedTransform(item.item, item.item.pose);
        IsmPoolKey key{item.item.asset, custom_data ? *custom_data : item.item.custom_data,
            IsmCellCoord(actual.translation[0]), IsmCellCoord(actual.translation[1]), collision, item.item.dry_surface};
        auto& pool = AcquireIsmPool(key, mesh);
        EmptyPoolCleanup cleanup{*this, pool};
        // Resolve bounds and claim the new slot before releasing the old one.
        std::int32_t slot = -1;
        try {
            const auto comp = Resolve(pool.component);
            if (!comp) LocalizedStatus("error.spawn", "The engine could not create this object");
            const auto bounds = StaticLocalBounds(item, comp);
            slot = AllocateIsmSlot(pool, comp, actual, batch_dirty);
            if (item.ism_pool_id) DetachFromIsmPool(item, batch_dirty);
            item.ism_managed = true;
            item.ism_pool_id = pool.id;
            item.ism_instance_index = slot;
            item.actor = pool.actor;
            ComputeIsmBounds(item, bounds, actual);
        } catch (...) {
            if (slot >= 0) ReleaseIsmSlot(pool, slot, batch_dirty);
            throw;
        }
    }

    LiveItem SpawnInstanced(const Item& item, std::uint64_t id, Address mesh, bool has_collision_data, bool preview_no_col) {
        LiveItem record{id, item};
        record.ism_managed = true;
        record.has_collision_data = has_collision_data;
        if (item.hidden && !preview_no_col) {
            const auto actual = PlacedTransform(record.item, record.item.pose);
            ComputeIsmBounds(record, IsmLocalBounds(record, 0, mesh), actual);
            return record;
        }
        AttachToIsmPool(record, mesh, preview_no_col ? false : item.collision, false);
        return record;
    }

public:
    struct IsmFlush {
        Engine& engine;
        ~IsmFlush() { engine.FlushDirtyIsmPools(); }
    };

    struct SpawnRollback {
        Engine& engine;
        std::span<LiveItem> pending;
        void TakeOne() noexcept { pending = pending.subspan(1); }
        ~SpawnRollback() {
            if (pending.empty()) return;
            for (auto& item : pending) {
                if (!item.ism_pool_id && !item.actor.id) continue;
                try { engine.Destroy(item, true); } catch (...) {}
            }
            engine.FlushDirtyIsmPools();
        }
    };

    bool CanUseIsm(const Item& item, bool skeletal = false) {
        return !skeletal && !item.terrain && item.furniture_class.empty() &&
               !item.source_mesh && !item.light && item.source_lights.empty() &&
               HasEvenMirrorParity(item.mirror_axes) && EnsureIsmApi();
    }

    struct BatchSpawnSpec {
        Item item;
        std::uint64_t id{};
        bool preview_no_col{};
    };

    // High-throughput batch spawn: groups ISM-eligible items by pool key and submits
    // a single AddInstances() call per pool (1 BVH build + 1 RenderStateDirty per pool).
    std::vector<LiveItem> SpawnBatch(std::span<const BatchSpawnSpec> specs) {
        std::vector<LiveItem> results(specs.size());
        if (specs.empty()) return results;
        SpawnRollback rollback{*this, results};
        Preflight();
        const bool can_batch_api = EnsureIsmApi() && ism_add_batch_mode_ > 0;
        if (!can_batch_api || specs.size() < 2) {
            for (std::size_t i = 0; i < specs.size(); ++i) {
                results[i] = Spawn(specs[i].item, specs[i].id, specs[i].preview_no_col, true, specs[i].preview_no_col);
            }
            rollback.pending = {};
            return results;
        }

        struct PendingGroup {
            Address mesh{};
            bool has_collision_data{};
            std::vector<std::size_t> indices;
            std::vector<Transform> transforms;
        };
        std::unordered_map<IsmPoolKey, PendingGroup, IsmPoolKeyHash> groups;
        std::vector<std::size_t> fallback;

        for (std::size_t i = 0; i < specs.size(); ++i) {
            const auto& s = specs[i];
            if (!s.item.pose.Valid() || (s.item.hidden && !s.preview_no_col) || !CanUseIsm(s.item, false)) {
                fallback.push_back(i);
                continue;
            }
            const auto mesh = LoadedMesh(s.item.asset);
            if (!mesh || !IsA(mesh, "StaticMesh")) {
                fallback.push_back(i);
                continue;
            }
            const auto tf = PlacedTransform(s.item, s.item.pose);
            IsmPoolKey key{
                s.item.asset,
                s.item.custom_data,
                IsmCellCoord(tf.translation[0]),
                IsmCellCoord(tf.translation[1]),
                s.preview_no_col ? false : s.item.collision, s.item.dry_surface
            };
            auto [it, inserted] = groups.try_emplace(std::move(key));
            if (inserted) {
                it->second.mesh = mesh;
                it->second.has_collision_data = ObjectField(mesh, "BodySetup") != 0;
            }
            it->second.indices.push_back(i);
            it->second.transforms.push_back(tf);
        }

        for (auto& [key, g] : groups) {
            if (g.indices.size() < 2) {
                const std::size_t idx = g.indices[0];
                results[idx] = SpawnInstanced(specs[idx].item, specs[idx].id, g.mesh, g.has_collision_data, specs[idx].preview_no_col);
                continue;
            }
            const auto max_chunk = static_cast<std::size_t>(IsmMaxInstancesForPool());
            std::size_t offset = 0;
            while (offset < g.indices.size()) {
                const std::size_t chunk_n = std::min(max_chunk, g.indices.size() - offset);
                auto& pool = AcquireIsmPool(key, g.mesh, static_cast<std::int32_t>(chunk_n));
                EmptyPoolCleanup cleanup{*this, pool};
                const auto comp = Resolve(pool.component);
                std::vector<Transform> slice(g.transforms.begin() + static_cast<std::ptrdiff_t>(offset),
                                             g.transforms.begin() + static_cast<std::ptrdiff_t>(offset + chunk_n));
                std::int32_t first_slot = -1;
                // Finish allocating records and querying the mesh before the native append.
                if (!comp) LocalizedStatus("error.spawn", "The engine could not create this object");
                for (std::size_t k = 0; k < chunk_n; ++k) {
                    const auto idx = g.indices[offset + k];
                    auto& rec = results[idx];
                    rec.id = specs[idx].id;
                    rec.item = specs[idx].item;
                    rec.has_collision_data = g.has_collision_data;
                }
                const auto bounds = StaticLocalBounds(results[g.indices[offset]], comp);
                for (std::size_t k = 0; k < chunk_n; ++k)
                    ComputeIsmBounds(results[g.indices[offset + k]], bounds, slice[k]);
                bool batched = pool.free_slots.empty() && CallAddInstancesBatch(pool, comp, slice, first_slot);
                if (!batched && pool.free_slots.empty() && pool.is_static_mobility) {
                    Set(comp, "SceneComponent:SetMobility", "NewMobility", std::uint8_t{2});
                    pool.is_static_mobility = false;
                    batched = CallAddInstancesBatch(pool, comp, slice, first_slot);
                }
                if (batched) {
                    pool.total_slots = std::max(pool.total_slots, first_slot + static_cast<std::int32_t>(chunk_n));
                    pool.live_count += chunk_n;
                    if (!pool.has_park_origin) {
                        pool.park_origin = slice.front().translation;
                        pool.has_park_origin = true;
                    }
                    for (std::size_t k = 0; k < chunk_n; ++k) {
                        const std::size_t out_i = g.indices[offset + k];
                        auto& rec = results[out_i];
                        rec.ism_managed = true;
                        rec.ism_pool_id = pool.id;
                        rec.ism_instance_index = first_slot + static_cast<std::int32_t>(k);
                        rec.actor = pool.actor;
                    }
                } else {
                    for (std::size_t k = 0; k < chunk_n; ++k) {
                        const std::size_t out_i = g.indices[offset + k];
                        results[out_i] = SpawnInstanced(specs[out_i].item, specs[out_i].id, g.mesh, g.has_collision_data, specs[out_i].preview_no_col);
                    }
                }
                offset += chunk_n;
            }
        }

        for (const std::size_t idx : fallback) {
            results[idx] = Spawn(specs[idx].item, specs[idx].id, specs[idx].preview_no_col, true, specs[idx].preview_no_col);
        }
        rollback.pending = {};
        return results;
    }

    bool IsmAlive(const LiveItem& item) {
        if (!item.ism_managed) return ActorAlive(item.actor);
        if (!item.ism_pool_id) return item.item.hidden && active_world_.id != 0;
        const auto it = ism_pools_.find(item.ism_pool_id);
        if (it == ism_pools_.end() || it->second.dead) return false;
        return ActorAlive(it->second.actor) && Resolve(it->second.component) != 0;
    }

    void SyncInstancedTransform(LiveItem& item, bool batch_dirty) {
        if (!item.ism_managed) return;
        const auto actual = PlacedTransform(item.item, item.item.pose);
        if (!item.ism_pool_id || item.ism_instance_index < 0) return;
        const auto it = ism_pools_.find(item.ism_pool_id);
        if (it == ism_pools_.end() || it->second.dead)
            LocalizedStatus("error.stale", "This placed object no longer exists");
        auto& pool = it->second;
        const auto new_cx = IsmCellCoord(actual.translation[0]);
        const auto new_cy = IsmCellCoord(actual.translation[1]);
        if (new_cx != pool.key.cell_x || new_cy != pool.key.cell_y) {
            const bool col = pool.key.collision;
            const auto mesh = LoadedMesh(item.item.asset);
            AttachToIsmPool(item, mesh, col, batch_dirty);
            return;
        }
        const auto comp = Resolve(pool.component);
        if (!comp) LocalizedStatus("error.stale", "This placed object no longer exists");
        if (!CallUpdateInstance(pool, comp, item.ism_instance_index, actual, !batch_dirty))
            LocalizedStatus("error.move", "The engine rejected this transform");
    }

    void FlushDirtyIsmPools() noexcept {
        while (!ism_dirty_pools_.empty()) {
            const auto pid = *ism_dirty_pools_.begin();
            ism_dirty_pools_.erase(ism_dirty_pools_.begin());
            const auto it = ism_pools_.find(pid);
            if (it == ism_pools_.end() || it->second.dead) continue;
            auto& pool = it->second;
            const auto slot = std::exchange(pool.last_dirty_slot, -1);
            try {
                if (const auto comp = Resolve(pool.component))
                    CallUpdateInstance(pool, comp, slot, pool.last_dirty_transform, true);
            } catch (...) {}
        }
    }

    void IsmMove(LiveItem& item, const Pose& pose, bool update_bounds, bool batch_dirty = false) {
        if (!pose.Valid()) LocalizedStatus("error.pose", "Position, angles and positive scale must be valid numbers");
        const auto actual = PlacedTransform(item.item, pose);
        std::pair<Vector, Vector> bounds;
        if (update_bounds) {
            Address comp{};
            if (const auto it = ism_pools_.find(item.ism_pool_id); it != ism_pools_.end()) comp = Resolve(it->second.component);
            bounds = IsmLocalBounds(item, comp);
        }
        const auto previous = item.item.pose;
        item.item.pose = pose;
        try { SyncInstancedTransform(item, batch_dirty); }
        catch (...) { item.item.pose = previous; throw; }
        if (update_bounds) ComputeIsmBounds(item, bounds, actual);
    }

    // Coalesce contiguous slot runs per pool into BatchUpdateInstancesTransforms calls
    // for 10x-200x faster multi-object dragging; falls back cleanly for non-contiguous runs.
    void BatchSyncInstancedTransforms(std::span<LiveItem*> items) {
        if (items.empty()) return;
        IsmFlush flush{*this};
        if (ism_batch_upd_state_ <= 0 || items.size() < 2) {
            for (auto* item : items) if (item && item->ism_managed) SyncInstancedTransform(*item, true);
            return;
        }
        struct Entry {
            std::uint64_t pool_id{};
            std::int32_t slot{};
            Transform tf{};
        };
        std::vector<Entry> entries;
        entries.reserve(items.size());
        for (auto* item : items) {
            if (!item || !item->ism_managed || !item->ism_pool_id || item->ism_instance_index < 0) continue;
            const auto actual = PlacedTransform(item->item, item->item.pose);
            const auto it = ism_pools_.find(item->ism_pool_id);
            if (it == ism_pools_.end() || it->second.dead)
                LocalizedStatus("error.stale", "This placed object no longer exists");
            const auto new_cx = IsmCellCoord(actual.translation[0]);
            const auto new_cy = IsmCellCoord(actual.translation[1]);
            if (new_cx != it->second.key.cell_x || new_cy != it->second.key.cell_y) {
                SyncInstancedTransform(*item, true);
                continue;
            }
            entries.push_back({item->ism_pool_id, item->ism_instance_index, actual});
        }
        std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
            return a.pool_id != b.pool_id ? a.pool_id < b.pool_id : a.slot < b.slot;
        });
        std::vector<Transform> run_tfs;
        for (std::size_t i = 0; i < entries.size(); ) {
            const auto pid = entries[i].pool_id;
            std::size_t pool_end = i + 1;
            while (pool_end < entries.size() && entries[pool_end].pool_id == pid) ++pool_end;
            const auto pit = ism_pools_.find(pid);
            const auto comp = (pit != ism_pools_.end() && !pit->second.dead) ? Resolve(pit->second.component) : Address{};
            if (!comp) LocalizedStatus("error.stale", "This placed object no longer exists");
            for (std::size_t j = i; j < pool_end; ) {
                std::size_t run_end = j + 1;
                while (run_end < pool_end && entries[run_end].slot == entries[run_end - 1].slot + 1) ++run_end;
                const bool is_last_in_pool = (run_end == pool_end);
                const std::size_t run_len = run_end - j;
                if (run_len >= 2) {
                    run_tfs.clear();
                    run_tfs.reserve(run_len);
                    for (std::size_t k = j; k < run_end; ++k) run_tfs.push_back(entries[k].tf);
                    if (!CallBatchUpdateInstances(pit->second, comp, entries[j].slot, run_tfs, is_last_in_pool)) {
                        for (std::size_t k = j; k < run_end; ++k) {
                            if (!CallUpdateInstance(pit->second, comp, entries[k].slot, entries[k].tf, is_last_in_pool && (k + 1 == run_end)))
                                LocalizedStatus("error.move", "The engine rejected this transform");
                        }
                    }
                } else {
                    if (!CallUpdateInstance(pit->second, comp, entries[j].slot, entries[j].tf, is_last_in_pool))
                        LocalizedStatus("error.move", "The engine rejected this transform");
                }
                j = run_end;
            }
            i = pool_end;
        }
    }

    // Batch-commit preview ISM items to their final collision/hidden state using AddInstances.
    void BatchCommitBlueprintIsm(std::span<LiveItem*> items, std::span<const std::uint8_t> want_cols, std::span<const std::uint8_t> want_hiddens) {
        IsmFlush flush{*this};
        std::vector<BatchSpawnSpec> replacements;
        std::vector<LiveItem*> targets;
        replacements.reserve(items.size());
        targets.reserve(items.size());
        for (std::size_t i = 0; i < items.size(); ++i) {
            auto* item = items[i];
            if (!item || !item->ism_managed) continue;
            const bool collision = want_cols[i] != 0;
            if (want_hiddens[i]) {
                IsmSetHidden(*item, true, true);
                item->item.collision = collision;
                continue;
            }
            const auto pool = ism_pools_.find(item->ism_pool_id);
            if (pool != ism_pools_.end() && !pool->second.dead && pool->second.key.collision == collision) {
                item->item.hidden = false;
                item->item.collision = collision;
                continue;
            }
            auto& spec = replacements.emplace_back(item->item, item->id, false);
            spec.item.hidden = false;
            spec.item.collision = collision;
            targets.push_back(item);
        }
        // Use the same grouped append and rollback as initial loading. Preview slots
        // stay owned until the corresponding final slots have been created.
        if (targets.empty()) return;
        auto spawned = SpawnBatch(replacements);
        SpawnRollback rollback{*this, spawned};
        for (std::size_t i = 0; i < targets.size(); ++i) {
            DetachFromIsmPool(*targets[i], true);
            *targets[i] = std::move(spawned[i]);
            rollback.TakeOne();
        }
    }

    void IsmSetCollision(LiveItem& item, bool enabled, bool batch_dirty = false) {
        if (!item.ism_managed) return;
        if (!item.item.hidden) {
            const auto pool = ism_pools_.find(item.ism_pool_id);
            if (pool == ism_pools_.end() || pool->second.key.collision != enabled)
                AttachToIsmPool(item, LoadedMesh(item.item.asset), enabled, batch_dirty);
        }
        item.item.collision = enabled;
    }

    void IsmSetHidden(LiveItem& item, bool hidden, bool batch_dirty = false) {
        if (!item.ism_managed) return;
        if (hidden) DetachFromIsmPool(item, batch_dirty);
        else if (!item.ism_pool_id)
            AttachToIsmPool(item, LoadedMesh(item.item.asset), item.item.collision, batch_dirty);
        item.item.hidden = hidden;
    }

    bool IsmSetCustomData(LiveItem& item, const std::vector<float>& data, bool batch_dirty = false) {
        if (!item.ism_managed) return false;
        auto normalized = data;
        NormalizeCustomData(normalized);
        if (item.item.custom_data == normalized) return true;
        if (!normalized.empty() && !EnsureCustomDataApi()) return false;
        if (item.ism_pool_id) {
            const auto pool = ism_pools_.find(item.ism_pool_id);
            if (pool == ism_pools_.end()) LocalizedStatus("error.stale", "This placed object no longer exists");
            AttachToIsmPool(item, LoadedMesh(item.item.asset), pool->second.key.collision, batch_dirty, &normalized);
        }
        item.item.custom_data = std::move(normalized);
        return true;
    }

    // Promote an ISM-managed item to a dedicated StaticMeshActor (e.g., when adding
    // lights/source mesh, odd mirror parity, or single-object interactive editing).
    void EnsureActor(LiveItem& item) {
        if (!item.ism_managed) return;
        auto spec = item.item;
        const auto id = item.id;
        auto fresh = SpawnActorDirect(spec, id, false, true);
        try { DetachFromIsmPool(item, false); }
        catch (...) { try { Destroy(fresh); } catch (...) {} throw; }
        fresh.asset_id = item.asset_id;
        item = std::move(fresh);
    }

    // Demote a plain StaticMeshActor into an HISM/ISM pool to free its Actor & SceneProxy.
    bool DemoteToIsm(LiveItem& item, bool preview_no_col = false) {
        if (item.ism_managed || !item.actor.id) return item.ism_managed;
        if (item.primary_component.id || item.terrain_component.id || item.light_actor.id ||
            !item.furniture_actors.empty() || !item.source_light_actors.empty()) return false;
        if (!CanUseIsm(item.item, false)) return false;
        try {
            const auto mesh = LoadedMesh(item.item.asset);
            if (!mesh || !IsA(mesh, "StaticMesh")) return false;
            const bool has_col = item.has_collision_data;
            auto instanced = SpawnInstanced(item.item, item.id, mesh, has_col, preview_no_col);
            try { Destroy(item); }
            catch (...) { Destroy(instanced); throw; }
            instanced.asset_id = item.asset_id;
            item = std::move(instanced);
            return true;
        } catch (...) {
            return false;
        }
    }

    // Renew only the few container Actors (~1-4 for 180k items) instead of 180,000 individual actors.
    void RenewIsmPools() {
        for (auto& [cid, container] : ism_containers_) {
            const auto actor = Resolve(container.actor);
            if (actor && ActorAlive(container.actor)) {
                try { Set(actor, "Actor:SetLifeSpan", "InLifespan", lease_seconds_); } catch (...) {}
            } else {
                for (const auto pid : container.pool_ids) {
                    if (const auto pit = ism_pools_.find(pid); pit != ism_pools_.end()) pit->second.dead = true;
                }
            }
        }
    }

    void DestroyAllIsmPools() {
        for (auto& [cid, container] : ism_containers_) {
            if (const auto actor = Resolve(container.actor); actor && ActorAlive(container.actor)) {
                try { Call("/Script/Engine.Actor:K2_DestroyActor", actor); } catch (...) {}
            }
        }
        ResetIsmPools();
    }

    void ResetIsmPools() {
        ism_containers_.clear();
        ism_pools_.clear();
        ism_pools_by_key_.clear();
        ism_dirty_pools_.clear();
    }

    void AppendIsmContainerActors(std::vector<Address>& ignored) const {
        for (const auto& [cid, container] : ism_containers_) {
            if (const auto actor = Resolve(container.actor)) ignored.push_back(actor);
        }
    }

    std::size_t IsmPoolCount() const noexcept { return ism_pools_.size(); }
    std::size_t IsmContainerCount() const noexcept { return ism_containers_.size(); }
    bool IsmIsHierarchical() const noexcept { return ism_is_hierarchical_; }

private:
    std::uint64_t ism_api_generation_{};
    Handle ism_component_class_{};
    std::int8_t ism_api_state_{};
    std::uint8_t ism_add_mode_{};
    std::uint8_t ism_add_batch_mode_{};
    bool ism_is_hierarchical_{};
    std::int8_t add_comp_by_class_state_{}, ism_add_ws_state_{}, ism_add_ws_alt_state_{}, ism_add_local_state_{};
    std::int8_t ism_add_batch_ws_state_{}, ism_add_batch_local_state_{}, ism_batch_upd_state_{};
    std::int8_t ism_clear_state_{}, actor_tick_enabled_state_{};
    std::int8_t comp_tick_enabled_state_{}, comp_nav_affect_state_{}, comp_overlap_events_state_{}, comp_notify_hit_state_{};
    std::uint64_t ism_next_container_id_{}, ism_next_pool_id_{};
    std::unordered_map<std::uint64_t, IsmContainer> ism_containers_;
    std::unordered_map<std::uint64_t, IsmPool> ism_pools_;
    std::unordered_map<IsmPoolKey, std::vector<std::uint64_t>, IsmPoolKeyHash> ism_pools_by_key_;
    std::unordered_set<std::uint64_t> ism_dirty_pools_;
