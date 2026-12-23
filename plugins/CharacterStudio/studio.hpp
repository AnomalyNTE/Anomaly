#pragma once
#include "catalog.hpp"
#include "../common/character_studio_ipc.hpp"
#include "follow.hpp"

namespace character_studio {
namespace parts_ipc = anomaly::plugins::character_ipc;
inline constexpr double RefreshSeconds = 1.0;
class ModelMoveRejected : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

// A fashion swap can be requested by a plugin for a manually created model.
// Its receipt belongs to the caller, while ownership stays with the user.
struct SpawnOrigin {
    std::uint64_t request{};
    std::string caller;
};

struct Model {
    std::uint64_t id{};
    Handle actor{}, world{};
    std::string label;
    Vector position{};
    double yaw{};
    std::string animation;
    std::string appearance;
    bool can_follow{};
    std::string follow_error;
    Name character{};
    SpawnOrigin origin;
    std::string owner_plugin; // Empty for models created in the Studio UI.
    std::uint64_t body_asset{};
    // Only authored fashion attachments. The value tracks our HiddenInGame flag.
    std::map<std::uint64_t, bool> hidden_parts;
    std::map<std::uint64_t, bool> manual_visibility;
    std::string body_name;
    std::map<std::uint64_t, std::string> part_names;
};
struct Clip {
    Address asset{}; // Appearance loading only; never kept across Game callbacks.
    float duration{};
};
struct Part {
    Address mesh{};
    Name socket{};
    Transform transform{};
    bool leader{};
};
struct Appearance {
    std::vector<Part> parts;
    Address idle{};
    float duration{};
    Clip walk{}, run{};
    // Stable marker ("pose" / "loop"): the panel localizes it, records never hold text.
    std::string animation{"pose"};
};

// Game-domain owner. Render sees copies of Character/Model, never UE addresses.
class Studio {
public:
    explicit Studio(Engine& engine, const anomaly::sdk::Localizer& l10n)
        : ue_(engine), localizer(l10n) {}
    // One synchronous Game update, after spawn/destroy/refresh commands. The
    // controlled transform/pose calls neither destroy these actors nor fire
    // gameplay notifies, so Follow and Animate share the same validated actors.
    class Frame {
        friend class Studio;
        explicit Frame(Studio& studio) : objects(studio.ue_) {
            if (studio.models_.empty()) return;
            move = studio.ue_.Prepare("/Script/Engine.Actor.K2_SetActorLocationAndRotation");
            pose = studio.ue_.Prepare("/Script/Engine.SkeletalMeshComponent.SetPosition");
            actors.reserve(studio.models_.size());
            for (const auto& model : studio.models_) actors.push_back(objects.Resolve(model.actor));
        }
        Engine::ObjectBatch objects;
        Engine::PreparedCall move, pose;
        std::vector<Engine::ObjectRef> actors;
    public:
        Frame(Frame&&) = default;
        Frame(const Frame&) = delete;
    };
    Frame BeginFrame() { return Frame(*this); }
    const std::vector<Character>& characters() const { return characters_; }
    const std::vector<Model>& models() const { return models_; }
    Handle world() const { return world_; }
    void World(Handle current) {
        if (Same(world_, current)) return;
        // Release live actors through their old validated identities before the
        // new World becomes current. Never replay them against the new World.
        DestroyAll();
        world_ = current;
        characters_.clear();
        outfit_visibility_.clear();
        models_.clear();
        playback_.clear();
        trail_.Clear();
        formation_slots_.clear();
        character_table_ = default_table_ = appearance_table_ = {};
        ue_.Reset();
    }
    void Catalog() {
        if (!ue_.Resolve(world_))
            throw std::runtime_error(
                localizer.Text("error.world_pending", "The world is not ready yet"));
        const auto library = ue_.Find("/Script/HTGame.Default__HTGameData");
        const auto data = ue_.Call("/Script/HTGame.HTGameData.GetGameData", library)
                              .Get<Address>("ReturnValue");
        if (!ue_.IsA(data, "HTGameData"))
            throw std::runtime_error(localizer.Text("error.character_data_not_ready",
                "The character data service is not ready yet"));
        const auto table = ue_.ObjectField(data, "CharacterDataTable");
        const auto rows = ue_.Rows(table, "StaticItemData");
        if (rows.rows.empty())
            throw std::runtime_error(localizer.Text("error.character_table_not_loaded",
                "The character data table is not loaded; refresh the complete catalog"));
        const auto text = ue_.Expect(rows.type, "ItemName", "TextProperty", ue_.data_layout().text_size);
        const auto asset = ue_.ObjectField(data, "CharacterDataAsset");
        if (!ue_.IsA(asset, "CharacterDataAsset"))
            throw std::runtime_error(localizer.Text("error.appearance_not_ready",
                "The appearance catalog is not ready; refresh once the character data has loaded"));
        const auto defaults = ue_.ObjectField(asset, "DefaultAppearanceDataTable");
        const auto fashions = ue_.ObjectField(asset, "AppearanceDataTable");
        if (!defaults && !fashions)
            throw std::runtime_error(localizer.Text("error.appearance_not_ready",
                "The appearance catalog is not ready; refresh once the character data has loaded"));
        std::set<std::uint64_t> default_ids;
        if (defaults) {
            for (const auto& [key, row] : ue_.Rows(defaults, "StaticDefaultAppearanceData").rows)
                default_ids.insert(key);
        }
        std::map<std::uint64_t, Name> fashion_owners;
        std::map<std::uint64_t, std::vector<Fashion>> fashion_options;
        if (fashions) {
            const auto appearances = ue_.Rows(fashions, "StaticAppearanceData");
            for (const auto& [key, row] : appearances.rows) {
                const Name fashion{static_cast<std::uint32_t>(key),
                                   static_cast<std::uint32_t>(key >> 32)};
                const auto owner = ue_.Value<Name>(row, appearances.type,
                    "CharacterID", "NameProperty");
                fashion_owners.emplace(key, owner);
                fashion_options[Key(owner)].push_back({fashion, ue_.Spelling(fashion)});
            }
        }
        // Publish atomically after joining the same two appearance routes used
        // by Spawn. This reads metadata without loading any model assets.
        std::vector<CatalogRow> next;
        next.reserve(rows.rows.size());
        for (const auto& [key, row] : rows.rows) {
            CatalogRow candidate;
            auto& item = candidate.character;
            item.id = {static_cast<std::uint32_t>(key),
                       static_cast<std::uint32_t>(key >> 32)};
            item.code = ue_.Spelling(item.id);
            item.display_name = ue_.Text(row + text.offset);
            if (!default_ids.contains(key)) {
                const auto character = ue_.Instanced(row, rows.type,
                    "ElementData", "CharacterItemData");
                candidate.default_fashion = ue_.Value<Name>(character.data, character.type,
                    "DefaultFashionID", "NameProperty");
            }
            const auto options = fashion_options.find(Key(item.id));
            if (options != fashion_options.end())
                candidate.fashions = options->second;
            next.push_back(std::move(candidate));
        }
        auto catalog = BuildCatalog(std::move(next), default_ids, fashion_owners,
                                    fashion_options);
        const auto character_handle = ue_.Pin(table);
        const auto default_handle = ue_.Pin(defaults);
        const auto appearance_handle = ue_.Pin(fashions);
        if (!character_handle.id || (defaults && !default_handle.id) ||
            (fashions && !appearance_handle.id))
            throw std::runtime_error(localizer.Text("error.catalog_handle_invalid",
                "The character catalog object failed identity validation"));
        character_table_ = character_handle;
        default_table_ = default_handle;
        appearance_table_ = appearance_handle;
        characters_ = std::move(catalog);
    }
    std::uint64_t Spawn(Name character, Name fashion,
                        Vector position, double yaw, std::string owner_plugin, SpawnOrigin origin,
                        const std::map<std::string, bool>* defaults = nullptr) {
        if (!position.finite() || !std::isfinite(yaw))
            throw std::runtime_error(localizer.Text("error.transform_not_finite",
                "The position and angle must be finite numbers"));
        const auto chosen = std::find_if(characters_.begin(), characters_.end(),
            [&](const Character& item) { return item.id == character; });
        if (chosen == characters_.end())
            throw std::runtime_error(localizer.Text("error.catalog_refreshed",
                "The catalog was refreshed, so select the character again"));
        const auto world = ue_.Resolve(world_);
        if (!world)
            throw std::runtime_error(
                localizer.Text("error.world_stale", "The world is no longer valid"));
        // All resource loading and all function validation precede allocation.
        const auto appearance = ReadAppearance(character, fashion);
        Preflight();
        const auto cls = ue_.Find("/Script/Engine.SkeletalMeshActor");
        const auto statics = ue_.Find("/Script/Engine.Default__GameplayStatics");
        if (!ue_.Derived(cls, "SkeletalMeshActor"))
            throw std::runtime_error(localizer.Text("error.model_class_invalid",
                "The model actor class failed validation"));
        // Reserve before spawning so an allocation failure cannot lose a live actor.
        if (models_.size() == models_.capacity())
            models_.reserve(std::max(models_.size() + 1, models_.capacity() * 2));
        Model record{next_id_, {}, world_, chosen->display_name + " [" + chosen->code + "]",
                     position, yaw, {}, fashion.index ? ue_.Spelling(fashion) : std::string()};
        record.character = character;
        record.body_asset = AssetKey(appearance.parts.front().mesh);
        record.body_name = ue_.ObjectName(appearance.parts.front().mesh);
        for (std::size_t i = 1; i < appearance.parts.size(); ++i) {
            const auto& part = appearance.parts[i];
            if (part.leader) continue;
            const auto key = AssetKey(part.mesh);
            record.hidden_parts.emplace(key, false);
            const auto name = ue_.ObjectName(part.mesh);
            record.part_names.emplace(key, name);
            if (defaults && owner_plugin.empty()) {
                const auto saved = defaults->find(record.body_name + "/" + name);
                if (saved != defaults->end()) record.manual_visibility[key] = saved->second;
            }
        }
        record.origin = std::move(origin);
        record.owner_plugin = std::move(owner_plugin);
        Transform transform = At(position, yaw);
        const auto begin = ue_.Call(
            "/Script/Engine.GameplayStatics.BeginDeferredActorSpawnFromClass", statics,
            [&](Engine::Parameters& p) {
                p.Put("WorldContextObject", world);
                p.Put("ActorClass", cls);
                p.Put("SpawnTransform", transform);
                p.Put("CollisionHandlingOverride", std::uint8_t{1}); // AlwaysSpawn, not Undefined.
                p.Put("Owner", Address{}); // No controller, pawn, inventory, or network owner.
                p.Put("TransformScaleMethod", std::uint8_t{0});
            });
        const auto actor = begin.Get<Address>("ReturnValue");
        if (!actor)
            throw std::runtime_error(
                localizer.Text("error.spawn_rejected", "The engine did not create the model"));
        try {
            record.actor = ue_.Pin(actor);
            if (!record.actor.id)
                throw std::runtime_error(localizer.Text("error.new_model_handle_invalid",
                    "The new model failed identity validation"));
            // Active models must survive skipped plugin callbacks. The host's
            // scoped Game cleanup destroys them before this generation unloads.
            ue_.Set(actor, "Actor.SetLifeSpan", "InLifespan", 0.0f);
            ue_.Set(actor, "Actor.SetReplicates", "bInReplicates", false);
            ue_.Set(actor, "Actor.SetReplicateMovement", "bInReplicateMovement", false);
            ue_.Set(actor, "Actor.SetActorEnableCollision", "bNewActorEnableCollision", false);
            const auto finish = ue_.Call(
                "/Script/Engine.GameplayStatics.FinishSpawningActor", statics,
                [&](Engine::Parameters& p) {
                    p.Put("Actor", actor);
                    p.Put("SpawnTransform", transform);
                    p.Put("TransformScaleMethod", std::uint8_t{0});
                });
            if (finish.Get<Address>("ReturnValue") != actor)
                throw std::runtime_error(localizer.Text("error.spawn_incomplete",
                    "Model construction did not complete"));
            const auto body_field = ue_.Expect(ue_.Class(actor), "SkeletalMeshComponent",
                "ObjectProperty", sizeof(Address));
            const auto body = ue_.Read<Address>(actor + body_field.offset);
            Configure(body, appearance.parts.front().mesh);
            SyncOutfitFromPlayer(world, body, appearance.parts.front().mesh);
            Playback playback;
            playback.body_offset = body_field.offset;
            playback.idle.duration = appearance.duration;
            record.can_follow = appearance.idle && appearance.walk.asset && appearance.run.asset;
            if (record.can_follow) {
                // Object identity handles do not retain assets for UE GC. Give each
                // clip an engine-owned, meshless component that expires with this actor.
                playback.idle = KeepAnimation(actor, body, {appearance.idle, appearance.duration});
                playback.walk = KeepAnimation(actor, body, appearance.walk);
                playback.run = KeepAnimation(actor, body, appearance.run);
            }
            if (appearance.idle) {
                StartIdle(body, appearance.idle);
                playback.time = std::fmod(record.id * 0.38196601125, appearance.duration);
                record.animation = "loop";
            } else {
                record.animation = appearance.animation;
            }
            // This component IS the Actor root. The appearance RelativeLocation
            // belongs to the game's capsule, not to this capsule-free model.
            // Applying it here would move Actor.Location behind the user's back.
            const auto component_class = ue_.Find("/Script/Engine.SkeletalMeshComponent");
            for (std::size_t i = 1; i < appearance.parts.size(); ++i) {
                const auto& part = appearance.parts[i];
                const auto added = ue_.Call("/Script/Engine.Actor.AddComponentByClass", actor,
                    [&](Engine::Parameters& p) {
                        p.Put("Class", component_class);
                        p.Put("bManualAttachment", true);
                        p.Put("RelativeTransform", part.transform);
                        p.Put("bDeferredFinish", false);
                    }).Get<Address>("ReturnValue");
                if (!added)
                    throw std::runtime_error(localizer.Text("error.attached_mesh_failed",
                        "Creating an attached model mesh failed"));
                Configure(added, part.mesh);
                SyncOutfitFromPlayer(world, added, part.mesh);
                const auto attached = ue_.Call(
                    "/Script/Engine.SceneComponent.K2_AttachToComponent", added,
                    [&](Engine::Parameters& p) {
                        p.Put("Parent", body);
                        p.Put("SocketName", part.socket);
                        p.Put("LocationRule", std::uint8_t{0}); // KeepRelative.
                        p.Put("RotationRule", std::uint8_t{0});
                        p.Put("ScaleRule", std::uint8_t{0});
                        p.Put("bWeldSimulatedBodies", false);
                    }).Get<bool>("ReturnValue");
                if (!attached)
                    throw std::runtime_error(localizer.Text("error.attached_mesh_attach_failed",
                        "Attaching an attached model mesh failed"));
                Relative(added, part.transform);
                if (part.leader || (!part.socket.index &&
                    ue_.ObjectField(part.mesh, "Skeleton") ==
                    ue_.ObjectField(appearance.parts.front().mesh, "Skeleton"))) {
                    ue_.Call("/Script/Engine.SkinnedMeshComponent.SetLeaderPoseComponent", added,
                        [&](Engine::Parameters& p) {
                            p.Put("NewLeaderBoneComponent", body);
                            p.Put("bForceUpdate", true);
                            p.Put("bInFollowerShouldTickPose", false);
                        });
                }
            }
            // Actor setters are checked after construction; BeginPlay cannot silently
            // leave a replicated or colliding shell in a successful result.
            ue_.Set(actor, "Actor.SetReplicates", "bInReplicates", false);
            ue_.Set(actor, "Actor.SetActorEnableCollision", "bNewActorEnableCollision", false);
            VerifyLocation(actor, position);
            const auto facing = ue_.Call(
                "/Script/Engine.SceneComponent.K2_GetComponentRotation", body)
                .Get<Vector>("ReturnValue");
            if (!std::isfinite(facing.y) ||
                std::abs(std::remainder(facing.y - yaw, 360.0)) > 0.05)
                throw std::runtime_error(localizer.Text("error.facing_mismatch",
                    "The model body facing does not match after reading it back"));
            if (appearance.idle) playback_.emplace(record.id, playback);
            models_.push_back(std::move(record)); // no allocation after reserve above
            return next_id_++;
        } catch (...) {
            try { ue_.Call("/Script/Engine.Actor.K2_DestroyActor", actor); } catch (...) {}
            throw;
        }
    }
    bool Destroy(std::uint64_t id) {
        const auto found = std::find_if(models_.begin(), models_.end(),
            [&](const Model& model) { return model.id == id; });
        if (found == models_.end()) return false;
        if (!Same(found->world, world_))
            throw std::runtime_error(localizer.Text("error.model_other_world",
                "The model belongs to another world"));
        if (const auto actor = ue_.Resolve(found->actor)) {
            ue_.Call("/Script/Engine.Actor.K2_DestroyActor", actor);
        }
        // K2_DestroyActor is latent. Once accepted, retire the UI record and
        // animation immediately instead of waiting for destruction flags or GC.
        playback_.erase(id);
        models_.erase(found);
        return true;
    }
    void DestroyAll() {
        const auto copy = models_;
        for (const auto& model : copy) Destroy(model.id);
    }
    void Move(std::uint64_t id, Vector position, double yaw) {
        if (!position.finite() || !std::isfinite(yaw))
            throw std::runtime_error(localizer.Text("error.transform_not_finite",
                "The position and angle must be finite numbers"));
        auto found = std::find_if(models_.begin(), models_.end(),
            [&](const Model& model) { return model.id == id; });
        if (found == models_.end() || !Same(found->world, world_))
            throw std::runtime_error(localizer.Text("error.model_missing",
                "The model does not exist or the world changed"));
        auto move = ue_.Prepare("/Script/Engine.Actor.K2_SetActorLocationAndRotation");
        MoveModel(*found, position, yaw, ue_.ResolveObject(found->actor), move, true);
    }
private:
    void MoveModel(Model& model, Vector position, double yaw, Engine::ObjectRef receiver,
                   const Engine::PreparedCall& move, bool verify) {
        const auto actor = receiver.get();
        if (!actor)
            throw std::runtime_error(
                localizer.Text("error.model_destroyed", "The model was already destroyed"));
        const auto moved = move(receiver,
            [&](Engine::Parameters& p) {
                p.Put("NewLocation", position);
                p.Put("NewRotation", Vector{0, yaw, 0});
                p.Put("bSweep", false);
                p.Put("bTeleport", true);
            }).Get<bool>("ReturnValue");
        // Explicit editor moves promise a readback. Steady following trusts a
        // successful native result; read back only a rejection/no-op to classify it.
        if (verify || !moved) {
            const auto actual = ue_.Call("/Script/Engine.Actor.K2_GetActorLocation", actor)
                .Get<Vector>("ReturnValue");
            const bool at_destination = actual.finite() && Distance(actual, position) <= 0.05;
            if (!at_destination) {
                if (!moved) throw ModelMoveRejected(
                    localizer.Text("error.move_rejected", "The engine rejected moving the model"));
                throw std::runtime_error(localizer.Text("error.location_mismatch",
                    "The model position does not match after reading it back"));
            }
        }
        if (!moved) {
            const auto body = ue_.ObjectField(actor, "SkeletalMeshComponent");
            const auto facing = ue_.Call("/Script/Engine.SceneComponent.K2_GetComponentRotation", body)
                .Get<Vector>("ReturnValue").y;
            if (!std::isfinite(facing) || std::abs(std::remainder(facing - yaw, 360.0)) > 0.05)
                throw ModelMoveRejected(localizer.Text("error.move_rejected",
                    "The engine rejected moving the model"));
        }
        model.position = position;
        model.yaw = yaw;
    }
public:
    std::size_t DestroyOwned(std::string_view caller) {
        std::vector<std::uint64_t> owned;
        for (const auto& model : models_)
            if (!model.owner_plugin.empty() && model.owner_plugin == caller) owned.push_back(model.id);
        std::size_t removed{};
        for (const auto id : owned)
            if (Destroy(id)) ++removed;
        return removed;
    }
    std::size_t RefreshModels() {
        const auto previous_size = models_.size();
        std::erase_if(models_, [&](const Model& model) {
            const auto actor = ue_.Resolve(model.actor);
            const bool removed = !Same(model.world, world_) || !actor ||
                ue_.Call("/Script/Engine.Actor.IsActorBeingDestroyed", actor).Get<bool>("ReturnValue");
            if (removed) playback_.erase(model.id);
            return removed;
        });
        return previous_size - models_.size();
    }
    std::string SyncOutfit(Address world) {
        std::string report;
        const auto pawn = ue_.Call("/Script/Engine.GameplayStatics.GetPlayerPawn",
            ue_.Find("/Script/Engine.Default__GameplayStatics"), [&](Engine::Parameters& p) {
                p.Put("WorldContextObject", world);
                p.Put("PlayerIndex", std::int32_t{0});
            }).Get<Address>("ReturnValue");
        if (ue_.IsA(pawn, "Character")) {
            const auto body = ue_.ObjectField(pawn, "Mesh");
            if (ue_.IsA(body, "SkeletalMeshComponent") && Visible(body))
                report = ObserveOutfit(body);
        }
        for (auto& model : models_) {
            if (model.hidden_parts.empty()) continue;
            const auto changed = ApplyOutfit(model, OutfitVisibility(model));
            if (changed) report += " model=" + std::to_string(model.id) +
                                   " updated=" + std::to_string(changed);
        }
        return report;
    }
    // Work from the live model so a queued UI edit cannot undo another editor's changes.
    bool SetPart(std::uint64_t id, std::uint64_t asset, parts_ipc::PartMode mode) {
        const auto found = std::find_if(models_.begin(), models_.end(),
            [id](const Model& model) { return model.id == id; });
        if (found == models_.end() || mode > parts_ipc::PartMode::hide) return false;
        if (!found->hidden_parts.contains(asset) || !Same(found->world, world_) || !ue_.Resolve(found->actor))
            return false;
        auto manual = found->manual_visibility;
        if (mode == parts_ipc::PartMode::automatic) manual.erase(asset);
        else manual[asset] = mode == parts_ipc::PartMode::show;
        return ApplyManualVisibility(*found, std::move(manual));
    }
    bool Parts(const parts_ipc::PartsRequest& request, parts_ipc::PartsPage& page) {
        const auto found = std::find_if(models_.begin(), models_.end(),
            [&](const Model& model) { return model.id == request.model.id; });
        if (found == models_.end() || !Same(found->world, world_) || !ue_.Resolve(found->actor))
            return false;
        auto& model = *found;
        if (request.offset > model.hidden_parts.size()) return false;
        const auto count = std::min(page.parts.size(), model.hidden_parts.size() - request.offset);
        if (request.count && request.count != count) return false;
        auto copy_name = [&](std::uint64_t key, parts_ipc::FashionCode& out) {
            const Name name{static_cast<std::uint32_t>(key), static_cast<std::uint32_t>(key >> 32)};
            const auto text = ue_.Spelling(name);
            if (text.empty() || text.size() >= out.size()) return false;
            std::memcpy(out.data(), text.data(), text.size());
            return true;
        };
        if (!copy_name(model.body_asset, page.body)) return false;
        auto part = model.hidden_parts.begin();
        std::advance(part, request.offset);
        auto manual = model.manual_visibility;
        for (std::size_t i = 0; i < count; ++i, ++part) {
            const auto key = part->first;
            auto& item = page.parts[i];
            if (!copy_name(key, item.asset)) return false;
            using Mode = parts_ipc::PartMode;
            if (request.count) {
                const auto mode = request.modes[i];
                if (mode > Mode::keep) return false;
                if (mode == Mode::automatic) manual.erase(key);
                else if (mode != Mode::keep) manual[key] = mode == Mode::show;
            }
            const auto setting = manual.find(key);
            if (setting != manual.end()) item.mode = setting->second ? Mode::show : Mode::hide;
        }
        if (request.count && !ApplyManualVisibility(model, std::move(manual))) return false;
        page.count = static_cast<std::uint32_t>(count);
        page.more = part != model.hidden_parts.end();
        for (std::size_t i = count; i > 0; --i) page.parts[i-1].hidden = (--part)->second;
        return true;
    }
    void RetryFollow() {
        for (auto& model : models_) if (!model.follow_error.empty()) {
            model.follow_error.clear();
            model.can_follow = true;
        }
    }
    void Animate(double delta, Frame& frame) {
        if (!std::isfinite(delta) || delta <= 0) return;
        for (std::size_t i = 0; i < models_.size(); ++i) {
            const auto& model = models_[i];
            const auto found = playback_.find(model.id);
            if (found == playback_.end()) continue;
            auto& playback = found->second;
            const auto actor = frame.actors[i].get();
            if (!actor) continue;
            // The reflected member was validated against this actor's immutable
            // class at construction. Read its current strong pointer, not a cached
            // weak handle or a fresh reflection lookup on every pose sample.
            const auto body = ue_.Read<Address>(actor + playback.body_offset);
            // SingleNode evaluates the sampled pose in its normal component tick.
            // Explicit time advancement loops without dispatching game AnimNotifies.
            const auto& clip = playback.gait == 2 ? playback.run :
                playback.gait == 1 ? playback.walk : playback.idle;
            playback.time = std::fmod(playback.time + delta * playback.rate, clip.duration);
            frame.pose(frame.objects.Pin(body), [&](Engine::Parameters& p) {
                p.Put("InPos", static_cast<float>(playback.time));
                p.Put("bFireNotifies", false);
            });
        }
    }
    void Follow(const FollowSettings& settings, const LeaderPose* leader, double delta, Frame& frame) {
        if (!settings.enabled || !leader) {
            trail_.Clear();
            for (std::size_t i = 0; i < models_.size(); ++i) {
                auto& model = models_[i];
                if (!frame.actors[i]) continue;
                if (const auto playback = playback_.find(model.id); playback != playback_.end()) {
                    playback->second.animation_speed = playback->second.quiet_time = 0;
                    if (playback->second.gait) Gait(model, playback->second, 0, 0);
                }
            }
            return;
        }
        if (!std::isfinite(delta) || delta <= 0) return;
        const auto count = std::count_if(models_.begin(), models_.end(),
            [](const Model& model) { return model.can_follow; });
        if (!count) { trail_.Clear(); return; }
        if (formation_slots_.size() != static_cast<std::size_t>(count) ||
            formation_ != settings.formation || formation_distance_ != settings.distance ||
            formation_spacing_ != settings.spacing) {
            formation_slots_ = FormationSlots(settings.formation, count, settings.distance, settings.spacing);
            formation_ = settings.formation;
            formation_distance_ = settings.distance;
            formation_spacing_ = settings.spacing;
        }
        double reach = settings.distance;
        if (UsesTrail(settings.formation))
            for (const auto& slot : formation_slots_) reach = std::max(reach, -slot.x);
        const bool reset = trail_.Update(*leader, reach, delta);
        std::size_t slot{};
        for (std::size_t i = 0; i < models_.size(); ++i) {
            auto& model = models_[i];
            if (!model.can_follow) continue;
            auto& playback = playback_.at(model.id);
            const auto offset = formation_slots_[slot++];
            if (!frame.actors[i]) continue;
            const auto heading = trail_.heading();
            const auto center = trail_.Target(0);
            auto target = UsesTrail(settings.formation) ? trail_.Target(-offset.x)
                : Vector{center.x + heading.x * offset.x - heading.y * offset.y,
                         center.y + heading.y * offset.x + heading.x * offset.y, center.z};
            if (UsesTrail(settings.formation)) {
                const auto direction = trail_.Direction(-offset.x);
                playback.route_direction = reset ? direction :
                    TurnDirection(playback.route_direction, direction, 180 * delta);
                target.x -= playback.route_direction.y * offset.y;
                target.y += playback.route_direction.x * offset.y;
            }
            const auto distance = Distance(model.position, target);
            if (reset) playback.moving = false;
            else if (playback.moving) {
                if (distance < 20 && trail_.speed() < 30) playback.moving = false;
            } else if (distance > 70 || (trail_.speed() >= 30 && distance > 10)) playback.moving = true;
            const auto mesh_offset = std::remainder(leader->mesh_yaw - leader->yaw, 360.0);
            auto step = reset || playback.moving
                ? StepFollower(model.position, model.yaw, target, trail_.speed(), mesh_offset, delta, reset)
                : FollowStep{model.position, model.yaw, 0};
            if (!playback.moving && playback.gait == 0 && settings.look_at_player &&
                std::hypot(center.x - step.position.x, center.y - step.position.y) > 30) {
                const auto facing = std::atan2(center.y - step.position.y, center.x - step.position.x) *
                    180 / 3.14159265358979323846 + mesh_offset;
                step.yaw += std::clamp(std::remainder(facing - step.yaw, 360.0), -180 * delta, 180 * delta);
            }
            try {
                if (Distance(model.position, step.position) > 0.001 ||
                    std::abs(std::remainder(step.yaw - model.yaw, 360.0)) > 0.001)
                    MoveModel(model, step.position, step.yaw, frame.actors[i], frame.move, false);
            } catch (const ModelMoveRejected& error) {
                model.follow_error = error.what();
                model.can_follow = false;
                playback.moving = false;
                Gait(model, playback, 0, 0);
                continue; // A rejected transform belongs to this actor, not the group.
            }
            if (reset) playback.animation_speed = playback.quiet_time = 0;
            else {
                playback.animation_speed += (step.speed - playback.animation_speed) *
                    (1 - std::exp(-delta / 0.12));
                playback.quiet_time = step.speed > 10 ? 0 : playback.quiet_time + delta;
            }
            int gait = playback.gait;
            if (reset || (playback.quiet_time >= 0.2 && playback.animation_speed < 35)) gait = 0;
            else if (playback.animation_speed >= 40) gait =
                (playback.gait == 2 ? playback.animation_speed >= 280 : playback.animation_speed > 350) ? 2 : 1;
            Gait(model, playback, gait, playback.animation_speed);
        }
    }
private:
    struct Playback {
        struct Animation {
            Name keeper{};
            float duration{};
        };
        double time{};
        std::int32_t body_offset{};
        Animation idle{}, walk{}, run{};
        int gait{};
        double rate{1};
        bool moving{};
        double animation_speed{}, quiet_time{};
        Vector route_direction{1, 0, 0};
    };
    void Gait(Model& model, Playback& playback, int gait, double speed) {
        if (gait != playback.gait) {
            const auto& clip = gait == 2 ? playback.run : gait == 1 ? playback.walk : playback.idle;
            const auto actor = ue_.Resolve(model.actor);
            const auto component = actor ? ue_.ObjectField(actor, "SkeletalMeshComponent") : 0;
            if (!ue_.IsA(component, "SkeletalMeshComponent"))
                throw std::runtime_error(localizer.Text("error.follow_component_stale",
                    "The model body component is no longer available; respawn the model"));
            // Reacquire through the live actor's strong references. A cached slot
            // serial can change when UE first creates a weak reference to a live clip.
            const auto keeper = AnimationKeeper(component, clip.keeper);
            const auto sequence = keeper ? SavedAnimation(keeper) : 0;
            if (!ue_.IsA(sequence, "AnimSequence"))
                throw std::runtime_error(localizer.Text("error.follow_animation_stale",
                    "A follow animation is no longer available; respawn the model"));
            const auto previous_duration = playback.gait == 2 ? playback.run.duration :
                playback.gait == 1 ? playback.walk.duration : playback.idle.duration;
            const auto phase = playback.time / previous_duration;
            const auto next_time = phase * clip.duration;
            SelectAnimation(component, sequence, static_cast<float>(next_time));
            playback.gait = gait;
            playback.time = next_time;
            model.animation = gait == 2 ? "run" : gait == 1 ? "walk" : "loop";
        }
        // Policy reference speeds, in cm/s; only pose time advances, never game notifies.
        playback.rate = gait ? std::clamp(speed / (gait == 2 ? 450.0 : 180.0), 0.15, 2.0) : 1;
    }
    static Transform At(Vector position, double yaw) {
        Transform transform;
        const auto half = yaw * 3.14159265358979323846 / 360.0;
        transform.rotation[2] = std::sin(half);
        transform.rotation[3] = std::cos(half);
        transform.translation = position;
        return transform;
    }
    void Preflight() {
        for (const auto& [path, unused] : ue_.contracts()) {
            static_cast<void>(unused);
            // Follow and outfit sync bind their optional functions on demand.
            if (path == "/Script/Engine.SceneComponent.IsVisible" ||
                path == "/Script/Engine.SceneComponent.SetHiddenInGame" ||
                path == "/Script/Engine.SceneComponent.K2_GetComponentLocation" ||
                path == "/Script/Engine.ActorComponent.SetComponentTickEnabled") continue;
            ue_.Bind(path);
        }
    }
    Address LoadAppearance(Address soft, Address type, std::string_view field) {
        const auto property = ue_.Expect(type, field, "SoftObjectProperty", ue_.data_layout().soft_object_size);
        const auto asset = SoftAsset(soft + property.offset);
        if (!ue_.IsA(asset, "HTPlayerAppearance"))
            throw std::runtime_error(localizer.Text("error.appearance_unavailable",
                "This character has no usable local appearance asset"));
        return asset;
    }
    Appearance ReadAppearance(Name id, Name override_fashion) {
        // Reacquire expired metadata handles; model assets still load only here.
        if (!ue_.Resolve(default_table_) && !ue_.Resolve(appearance_table_)) {
            const auto library = ue_.Find("/Script/HTGame.Default__HTGameData");
            const auto data = ue_.Call("/Script/HTGame.HTGameData.GetGameData", library)
                                  .Get<Address>("ReturnValue");
            const auto asset = ue_.ObjectField(data, "CharacterDataAsset");
            if (!ue_.IsA(asset, "CharacterDataAsset"))
                throw std::runtime_error(localizer.Text("error.appearance_not_ready",
                    "The appearance catalog is not ready; refresh once the character data has loaded"));
            default_table_ = ue_.Pin(ue_.ObjectField(asset, "DefaultAppearanceDataTable"));
            appearance_table_ = ue_.Pin(ue_.ObjectField(asset, "AppearanceDataTable"));
        }
        Address appearance{};
        if (override_fashion.index) {
            const auto fashions = ue_.Resolve(appearance_table_);
            if (!fashions)
                throw std::runtime_error(localizer.Text("error.appearance_not_ready",
                    "The appearance catalog is not ready; refresh once the character data has loaded"));
            const auto rows = ue_.Rows(fashions, "StaticAppearanceData");
            const auto row = rows.rows.find(Key(override_fashion));
            if (row == rows.rows.end())
                throw std::runtime_error(localizer.Text("error.appearance_missing",
                    "The selected appearance is no longer available"));
            const auto owner = ue_.Value<Name>(row->second, rows.type,
                                               "CharacterID", "NameProperty");
            if (owner != id)
                throw std::runtime_error(localizer.Text("error.appearance_id_mismatch",
                    "The appearance does not match the character id"));
            const auto data = ue_.Instanced(row->second, rows.type,
                                            "AppearanceData", "FashionData");
            appearance = LoadAppearance(data.data, data.type, "PlayerAppearanceAsset");
        }
        const auto defaults = ue_.Resolve(default_table_);
        if (!appearance && defaults) {
            const auto rows = ue_.Rows(defaults, "StaticDefaultAppearanceData");
            if (const auto row = rows.rows.find(Key(id)); row != rows.rows.end())
                appearance = LoadAppearance(row->second, rows.type, "PlayerAppearanceAsset");
        }
        if (!appearance) {
            const auto character_table = ue_.Resolve(character_table_);
            const auto appearance_table = ue_.Resolve(appearance_table_);
            if (!character_table || !appearance_table)
                throw std::runtime_error(localizer.Text("error.character_tables_stale",
                    "The character resource tables are no longer valid; refresh"));
            const auto rows = ue_.Rows(character_table, "StaticItemData");
            const auto item = rows.rows.find(Key(id));
            if (item == rows.rows.end())
                throw std::runtime_error(localizer.Text("error.character_missing",
                    "The character is not in the resource catalog"));
            const auto character = ue_.Instanced(item->second, rows.type,
                                                 "ElementData", "CharacterItemData");
            const auto fashion = ue_.Value<Name>(character.data, character.type,
                                                 "DefaultFashionID", "NameProperty");
            const auto fashions = ue_.Rows(appearance_table, "StaticAppearanceData");
            const auto row = fashions.rows.find(Key(fashion));
            if (!fashion.index || row == fashions.rows.end())
                throw std::runtime_error(localizer.Text("error.default_appearance_missing",
                    "The character's default appearance is missing, so no empty model was created"));
            const auto actual = ue_.Value<Name>(row->second, fashions.type,
                                                "CharacterID", "NameProperty");
            if (actual != id)
                throw std::runtime_error(localizer.Text("error.appearance_id_mismatch",
                    "The appearance does not match the character id"));
            const auto data = ue_.Instanced(row->second, fashions.type,
                                            "AppearanceData", "FashionData");
            appearance = LoadAppearance(data.data, data.type, "PlayerAppearanceAsset");
        }
        Appearance recipe;
        const auto type = ue_.Class(appearance);
        const auto mesh_data = ue_.ExpectStruct(type, "FashionMeshData", "CharacterMeshData");
        const auto mesh_field = ue_.ExpectMember(mesh_data, "CharacterMesh", "ObjectProperty", sizeof(Address));
        Part body;
        body.mesh = ue_.Read<Address>(appearance + mesh_data.offset + mesh_field.offset);
        if (!ue_.IsA(body.mesh, "SkeletalMesh"))
            throw std::runtime_error(localizer.Text("error.body_mesh_missing",
                "The character's main mesh is missing, so no empty model was created"));
        recipe.parts.push_back(body);
        ReadIdle(appearance + mesh_data.offset, mesh_data, body.mesh, recipe);
        ReadLocomotion(appearance + mesh_data.offset, mesh_data, body.mesh, recipe);
        const auto& layout = ue_.data_layout();
        const auto attached = ue_.Expect(type, "ArrayFashionAttachedMeshData", "ArrayProperty", layout.array_size);
        const auto inner = ue_.Layout<Address>(attached.field, "farrayProperty.inner");
        const auto inner_type = ue_.Layout<Address>(inner, "fstructProperty.struct");
        const auto stride = ue_.Layout<std::int32_t>(inner, "fproperty.elementSize");
        const auto array = appearance + attached.offset;
        const auto count = ue_.Read<std::int32_t>(array + layout.array_count);
        const auto capacity = ue_.Read<std::int32_t>(array + layout.array_capacity);
        const auto data = ue_.Read<Address>(array + layout.array_data);
        if (!inner_type || ue_.ObjectName(inner_type) != "AttachedMeshData" ||
            stride <= 0 || stride > 65536 || count < 0 || count > 4096 ||
            capacity < count || (count && !data))
            throw std::runtime_error(localizer.Text("error.attached_array_layout",
                "The attached mesh array layout does not match"));
        for (std::int32_t i = 0; i < count; ++i) {
            const auto item = data + std::size_t(i) * stride;
            Part part;
            part.mesh = ue_.Value<Address>(item, inner_type, "CharacterMesh", "ObjectProperty");
            if (!part.mesh) continue; // Authored optional component.
            if (!ue_.IsA(part.mesh, "SkeletalMesh"))
                throw std::runtime_error(localizer.Text("error.attached_not_skeletal",
                    "The attached asset is not a skeletal mesh"));
            part.socket = ue_.Value<Name>(item, inner_type, "SocketName", "NameProperty");
            part.transform = At(
                ue_.Value<Vector>(item, inner_type, "RelativeLocation", "StructProperty"), 0);
            const auto rotation = ue_.Value<Vector>(item, inner_type,
                                                    "RelativeRotation", "StructProperty");
            part.transform = Rotation(part.transform, rotation);
            part.transform.scale = ue_.Value<Vector>(item, inner_type,
                                                     "RelativeScale3D", "StructProperty");
            if (!part.transform.translation.finite() || !rotation.finite() ||
                !part.transform.scale.finite())
                throw std::runtime_error(localizer.Text("error.attached_transform_invalid",
                    "An attached mesh transform is not valid"));
            recipe.parts.push_back(part);
        }
        // Facial/secondary meshes are authored as a separate sparse map.
        const auto child = ue_.Expect(type, "ChildMeshDataMap", "MapProperty", layout.map_size);
        if (static_cast<std::size_t>(mesh_data.size) > layout.child_stride - layout.child_value)
            throw std::runtime_error(localizer.Text("error.child_mesh_type",
                "The child mesh asset type does not match"));
        for (const auto item : ue_.Sparse(appearance + child.offset, layout.child_stride)) {
            Part part;
            part.mesh = ue_.Read<Address>(item + layout.child_value + mesh_field.offset);
            if (!part.mesh) continue;
            if (!ue_.IsA(part.mesh, "SkeletalMesh"))
                throw std::runtime_error(localizer.Text("error.child_mesh_type",
                    "The child mesh asset type does not match"));
            part.leader = true;
            recipe.parts.push_back(part);
        }
        return recipe;
    }
    static Transform Rotation(Transform transform, Vector degrees) {
        // UE FRotator: Pitch, Yaw, Roll, in degrees; match its quaternion handedness.
        const auto factor = 3.14159265358979323846 / 360.0;
        const auto sp = std::sin(degrees.x * factor), cp = std::cos(degrees.x * factor);
        const auto sy = std::sin(degrees.y * factor), cy = std::cos(degrees.y * factor);
        const auto sr = std::sin(degrees.z * factor), cr = std::cos(degrees.z * factor);
        transform.rotation[0] = cr * sp * sy - sr * cp * cy;
        transform.rotation[1] = -cr * sp * cy - sr * cp * sy;
        transform.rotation[2] = cr * cp * sy - sr * sp * cy;
        transform.rotation[3] = cr * cp * cy + sr * sp * sy;
        return transform;
    }
    void Configure(Address component, Address mesh) {
        if (!ue_.IsA(component, "SkeletalMeshComponent"))
            throw std::runtime_error(localizer.Text("error.component_type",
                "The model component type does not match"));
        ue_.Set(component, "PrimitiveComponent.SetSimulatePhysics", "bSimulate", false);
        ue_.Set(component, "PrimitiveComponent.SetCollisionEnabled", "NewType", std::uint8_t{0});
        // Neither the mesh's post-process BP nor a game UHTAnimInstance may run
        // on this capsule-free actor: both can assume a gameplay-character owner.
        ue_.Set(component, "SkeletalMeshComponent.SetDisablePostProcessBlueprint",
                "bInDisablePostProcess", true);
        ue_.Call("/Script/Engine.SkeletalMeshComponent.SetAnimationMode", component,
            [](Engine::Parameters& p) {
                p.Put("InAnimationMode", std::uint8_t{2}); // AnimationCustomMode.
                p.Put("bForceInitAnimScriptInstance", false);
            });
        ue_.Set(component, "SkeletalMeshComponent.SetSkeletalMeshAsset", "NewMesh", mesh);
        const auto got = ue_.Call("/Script/Engine.SkeletalMeshComponent.GetSkeletalMeshAsset",
                                  component).Get<Address>("ReturnValue");
        if (got != mesh)
            throw std::runtime_error(localizer.Text("error.mesh_verify_failed",
                "The mesh failed validation after construction"));
    }
    bool HasMaterialOverride(Address component, std::int32_t index) {
        try {
            const auto& layout = ue_.data_layout();
            const auto prop = ue_.Expect(ue_.Class(component), "OverrideMaterials", "ArrayProperty", layout.array_size);
            const auto array = component + prop.offset;
            const auto count = ue_.Read<std::int32_t>(array + layout.array_count);
            const auto capacity = ue_.Read<std::int32_t>(array + layout.array_capacity);
            const auto data = ue_.Read<Address>(array + layout.array_data);
            if (count <= 0 || count > 512 || capacity < count || !data || index < 0 || index >= count) return false;
            return ue_.Read<Address>(data + sizeof(Address) * static_cast<std::size_t>(index)) != 0;
        } catch (...) {
            return false;
        }
    }
    Address StaticMaterial(Address mat) {
        for (int depth = 0; mat && depth < 4 && ue_.IsA(mat, "MaterialInstanceDynamic"); ++depth) {
            try {
                const auto parent = ue_.ObjectField(mat, "Parent");
                if (!parent || !ue_.IsA(parent, "MaterialInterface")) break;
                mat = parent;
            } catch (...) {
                break;
            }
        }
        return mat;
    }
    Address FindMatchingPlayerMesh(Address world, Address wanted_mesh) {
        const auto pawn = ue_.Call("/Script/Engine.GameplayStatics.GetPlayerPawn",
            ue_.Find("/Script/Engine.Default__GameplayStatics"), [&](Engine::Parameters& p) {
                p.Put("WorldContextObject", world);
                p.Put("PlayerIndex", std::int32_t{0});
            }).Get<Address>("ReturnValue");
        if (!ue_.IsA(pawn, "Character")) return 0;
        const auto mesh_of = [&](Address comp) -> Address {
            if (!comp || !ue_.IsA(comp, "SkeletalMeshComponent")) return 0;
            return ue_.Call("/Script/Engine.SkeletalMeshComponent.GetSkeletalMeshAsset", comp)
                .Get<Address>("ReturnValue");
        };
        const auto match_character = [&](Address body) -> Address {
            if (!body) return 0;
            if (mesh_of(body) == wanted_mesh) return body;
            if (!ue_.IsA(body, "SceneComponent")) return 0;
            try {
                for (const auto child : AttachedChildren(body)) {
                    if (mesh_of(child) == wanted_mesh) return child;
                }
            } catch (...) {
            }
            return 0;
        };
        const auto player_body = ue_.ObjectField(pawn, "Mesh");
        if (const auto hit = match_character(player_body)) return hit;

        // Tier 2: check background party / cached Character actors in the same PersistentLevel.
        if (!player_body) return 0;
        const auto persistent_level = ue_.Layout<Address>(pawn, "object.outer");
        const auto mesh_name = ue_.Layout<Name>(player_body, "object.nameOffset");
        if (!persistent_level || !mesh_name.index) return 0;
        Address matched{};
        ue_.ForEachNamedObject(mesh_name.index, [&](Address obj) {
            if (obj == player_body) return true;
            const auto outer = ue_.Layout<Address>(obj, "object.outer");
            if (!outer || outer == pawn) return true;
            if (ue_.Layout<Address>(outer, "object.outer") != persistent_level) return true;
            if (!ue_.IsA(outer, "Character")) return true;
            if (ue_.Call("/Script/Engine.Actor.IsActorBeingDestroyed", outer).Get<bool>("ReturnValue")) return true;
            if (const auto hit = match_character(obj)) {
                matched = hit;
                return false;
            }
            return true;
        });
        return matched;
    }
    // Inherit live per-component material overrides, section visibility, and morph weights
    // from the active player or background party character when spawning the same mesh asset.
    void EnsureOutfitSyncBindings() {
        ue_.BindReflected("/Script/Engine.PrimitiveComponent.GetNumMaterials", {{"ReturnValue", "IntProperty", 4}});
        ue_.BindReflected("/Script/Engine.PrimitiveComponent.GetMaterial",
            {{"ElementIndex", "IntProperty", 4}, {"ReturnValue", "ObjectProperty", sizeof(Address)}});
        ue_.BindReflected("/Script/Engine.PrimitiveComponent.SetMaterial",
            {{"ElementIndex", "IntProperty", 4}, {"Material", "ObjectProperty", sizeof(Address)}});
        ue_.BindReflected("/Script/Engine.SkinnedMeshComponent.IsMaterialSectionShown",
            {{"MaterialID", "IntProperty", 4}, {"LODIndex", "IntProperty", 4}, {"ReturnValue", "BoolProperty", 1}});
        ue_.BindReflected("/Script/Engine.SkinnedMeshComponent.ShowMaterialSection",
            {{"MaterialID", "IntProperty", 4}, {"SectionIndex", "IntProperty", 4},
             {"bShow", "BoolProperty", 1}, {"LODIndex", "IntProperty", 4}});
        ue_.BindReflected("/Script/Engine.SkeletalMeshComponent.GetMorphTarget",
            {{"MorphTargetName", "NameProperty", sizeof(Name)}, {"ReturnValue", "FloatProperty", 4}});
        ue_.BindReflected("/Script/Engine.SkeletalMeshComponent.SetMorphTarget",
            {{"MorphTargetName", "NameProperty", sizeof(Name)}, {"Value", "FloatProperty", 4},
             {"bRemoveZeroWeight", "BoolProperty", 1}});
    }
    void SyncOutfitFromPlayer(Address world, Address stage_comp, Address mesh) noexcept {
        try {
            const auto player_comp = FindMatchingPlayerMesh(world, mesh);
            if (!player_comp) return;
            EnsureOutfitSyncBindings();
            const auto num_stage = ue_.Call("/Script/Engine.PrimitiveComponent.GetNumMaterials", stage_comp)
                .Get<std::int32_t>("ReturnValue");
            const auto num_player = ue_.Call("/Script/Engine.PrimitiveComponent.GetNumMaterials", player_comp)
                .Get<std::int32_t>("ReturnValue");
            const auto slots = std::clamp(std::min(num_stage, num_player), std::int32_t{0}, std::int32_t{256});
            for (std::int32_t i = 0; i < slots; ++i) {
                const bool player_has = HasMaterialOverride(player_comp, i);
                const auto player_raw = player_has
                    ? ue_.Call("/Script/Engine.PrimitiveComponent.GetMaterial", player_comp,
                        [&](Engine::Parameters& p) { p.Put("ElementIndex", i); }).Get<Address>("ReturnValue")
                    : Address{};
                const auto player_mat = StaticMaterial(player_raw);
                const auto stage_raw = ue_.Call("/Script/Engine.PrimitiveComponent.GetMaterial", stage_comp,
                    [&](Engine::Parameters& p) { p.Put("ElementIndex", i); }).Get<Address>("ReturnValue");
                const auto stage_mat = StaticMaterial(stage_raw);
                if (player_has) {
                    if (!player_mat || player_mat == stage_mat) continue;
                    ue_.Call("/Script/Engine.PrimitiveComponent.SetMaterial", stage_comp, [&](Engine::Parameters& p) {
                        p.Put("ElementIndex", i);
                        p.Put("Material", player_mat);
                    });
                } else if (HasMaterialOverride(stage_comp, i)) {
                    ue_.Call("/Script/Engine.PrimitiveComponent.SetMaterial", stage_comp, [&](Engine::Parameters& p) {
                        p.Put("ElementIndex", i);
                        p.Put("Material", Address{});
                    });
                }
            }
            for (std::int32_t lod = 0; lod < 4; ++lod) {
                for (std::int32_t i = 0; i < slots; ++i) {
                    const bool player_shown = ue_.Call("/Script/Engine.SkinnedMeshComponent.IsMaterialSectionShown",
                        player_comp, [&](Engine::Parameters& p) {
                            p.Put("MaterialID", i);
                            p.Put("LODIndex", lod);
                        }).Get<bool>("ReturnValue");
                    const bool stage_shown = ue_.Call("/Script/Engine.SkinnedMeshComponent.IsMaterialSectionShown",
                        stage_comp, [&](Engine::Parameters& p) {
                            p.Put("MaterialID", i);
                            p.Put("LODIndex", lod);
                        }).Get<bool>("ReturnValue");
                    if (player_shown == stage_shown) continue;
                    ue_.Call("/Script/Engine.SkinnedMeshComponent.ShowMaterialSection", stage_comp,
                        [&](Engine::Parameters& p) {
                            p.Put("MaterialID", i);
                            p.Put("SectionIndex", std::int32_t{0});
                            p.Put("bShow", player_shown);
                            p.Put("LODIndex", lod);
                        });
                }
            }
            const auto& layout = ue_.data_layout();
            const auto morph_field = ue_.Expect(ue_.Class(mesh), "MorphTargets", "ArrayProperty", layout.array_size);
            const auto array = mesh + morph_field.offset;
            const auto count = ue_.Read<std::int32_t>(array + layout.array_count);
            const auto capacity = ue_.Read<std::int32_t>(array + layout.array_capacity);
            const auto data = ue_.Read<Address>(array + layout.array_data);
            if (count > 0 && count <= 512 && capacity >= count && data) {
                std::vector<Address> morphs(static_cast<std::size_t>(count));
                ue_.Bytes(data, morphs.data(), morphs.size() * sizeof(Address));
                for (const auto morph_obj : morphs) {
                    if (!morph_obj) continue;
                    const auto name = ue_.Layout<Name>(morph_obj, "object.nameOffset");
                    if (!name.index) continue;
                    const float player_val = ue_.Call("/Script/Engine.SkeletalMeshComponent.GetMorphTarget",
                        player_comp, [&](Engine::Parameters& p) { p.Put("MorphTargetName", name); })
                        .Get<float>("ReturnValue");
                    if (!std::isfinite(player_val)) continue;
                    const float stage_val = ue_.Call("/Script/Engine.SkeletalMeshComponent.GetMorphTarget",
                        stage_comp, [&](Engine::Parameters& p) { p.Put("MorphTargetName", name); })
                        .Get<float>("ReturnValue");
                    if (std::abs(player_val - stage_val) <= 0.0001f) continue;
                    const float clamped = std::clamp(player_val, -10.0f, 10.0f);
                    const bool remove = std::abs(clamped) <= 0.0001f;
                    ue_.Call("/Script/Engine.SkeletalMeshComponent.SetMorphTarget", stage_comp,
                        [&](Engine::Parameters& p) {
                            p.Put("MorphTargetName", name);
                            p.Put("Value", remove ? 0.0f : clamped);
                            p.Put("bRemoveZeroWeight", remove);
                        });
                }
            }
        } catch (...) {
        }
    }
    Address ClassDefault(Address type, std::string_view base) {
        if (!type || !ue_.Derived(type, base)) return 0;
        const auto object = ue_.Layout<Address>(type, "uclass.classDefaultObject");
        return ue_.IsA(object, base) ? object : 0;
    }
    Address SoftAsset(Address address) {
        std::vector<std::uint8_t> soft(ue_.data_layout().soft_object_size);
        ue_.Bytes(address, soft.data(), soft.size());
        return ue_.Call("/Script/Engine.KismetSystemLibrary.LoadAsset_Blocking",
            ue_.Find("/Script/Engine.Default__KismetSystemLibrary"),
            [&](Engine::Parameters& p) { p.PutBytes("Asset", soft.data(), soft.size()); }).Get<Address>("ReturnValue");
    }
    bool IdleCandidate(Address sequence, Address mesh, Appearance& recipe) {
        if (!ue_.IsA(sequence, "AnimSequence")) return false;
        const auto skeleton = ue_.ObjectField(mesh, "Skeleton");
        if (!ue_.IsA(skeleton, "Skeleton") ||
            ue_.ObjectField(sequence, "Skeleton") != skeleton)
            return false; // Never retarget an arbitrary character's clip.
        const auto length = ue_.Value<float>(sequence, ue_.Class(sequence),
                                            "SequenceLength", "FloatProperty");
        if (!std::isfinite(length) || length <= 1.0f / 30.0f) return false;
        recipe.idle = sequence;
        recipe.duration = length;
        return true;
    }
    void ReadIdle(Address mesh_data, const Property& type, Address mesh, Appearance& recipe) {
        const auto anim = ue_.ExpectMember(type, "AnimInstance", "ClassProperty", sizeof(Address));
        const auto cls = ue_.Read<Address>(mesh_data + anim.offset);
        const auto defaults = ClassDefault(cls, "HTAnimInstance");
        if (!defaults) return;
        // These are authored resources on CDOs, not initialized gameplay instances.
        // Read only; do not call any HT initialization / layer / character method.
        const auto layer_cls = ue_.Value<Address>(defaults, ue_.Class(defaults),
                                                  "HTNotMovingAnimLayer", "ClassProperty");
        if (const auto layer = ClassDefault(layer_cls, "HTNotMovingAnimLayer")) {
            const auto assets = ue_.ExpectStruct(ue_.Class(layer), "NotMovingAnimAssets",
                                                 "NotMovingAnimAssets");
            const auto data = layer + assets.offset;
            const auto idle = ue_.ExpectMember(assets, "base_stand_pe",
                                               "ObjectProperty", sizeof(Address));
            if (IdleCandidate(ue_.Read<Address>(data + idle.offset), mesh, recipe)) return;
            const auto exclusive = ue_.ExpectMember(assets, "base_stand_exclusive",
                                                     "SoftObjectProperty", ue_.data_layout().soft_object_size);
            if (IdleCandidate(SoftAsset(data + exclusive.offset), mesh, recipe)) return;
        }
        if (ue_.IsA(defaults, "HTPlayerAnimInstance")) {
            const auto assets = ue_.ExpectStruct(ue_.Class(defaults), "PlayerAnims",
                                                 "HTPlayerAnim");
            const auto idle = ue_.ExpectMember(assets, "base_stand_pe",
                                               "ObjectProperty", sizeof(Address));
            IdleCandidate(ue_.Read<Address>(defaults + assets.offset + idle.offset), mesh, recipe);
        }
    }
    void ReadLocomotion(Address mesh_data, const Property& type, Address mesh, Appearance& recipe) {
        // Optional authored resources: a missing/mismatched contract disables following
        // for this model, while its established appearance/idle route stays available.
        try {
            const auto anim = ue_.ExpectMember(type, "AnimInstance", "ClassProperty", sizeof(Address));
            const auto defaults = ClassDefault(ue_.Read<Address>(mesh_data + anim.offset),
                                                "HTPlayerAnimInstance");
            if (!defaults) return;
            const auto assets = ue_.ExpectStruct(ue_.Class(defaults), "PlayerAnims", "HTPlayerAnim");
            const auto read = [&](std::string_view name) -> Clip {
                const auto member = ue_.ExpectMember(assets, name, "ObjectProperty", sizeof(Address));
                Appearance candidate;
                if (!IdleCandidate(ue_.Read<Address>(defaults + assets.offset + member.offset),
                                   mesh, candidate)) return {};
                return {candidate.idle, candidate.duration};
            };
            recipe.walk = read("base_walk");
            recipe.run = read("base_run");
        } catch (const std::exception&) {
            recipe.walk = recipe.run = {};
        }
    }
    Address SavedAnimation(Address component) {
        const auto data = ue_.ExpectStruct(ue_.Class(component), "AnimationData", "SingleAnimationPlayData");
        const auto asset = ue_.ExpectMember(data, "AnimToPlay", "ObjectProperty", sizeof(Address));
        return ue_.Read<Address>(component + data.offset + asset.offset);
    }
    using Visibility = std::map<std::uint64_t, bool>;
    std::uint64_t AssetKey(Address asset) {
        return asset ? Key(ue_.Layout<Name>(asset, "object.nameOffset")) : 0;
    }
    Address MeshAsset(Address component) {
        if (ue_.IsA(component, "SkeletalMeshComponent"))
            return ue_.Call("/Script/Engine.SkeletalMeshComponent.GetSkeletalMeshAsset",
                            component).Get<Address>("ReturnValue");
        if (ue_.IsA(component, "PoseableMeshComponent"))
            return ue_.ObjectField(component, "SkinnedAsset");
        return 0;
    }
    bool Visible(Address component) {
        return ue_.Call("/Script/Engine.SceneComponent.IsVisible", component).Get<bool>("ReturnValue");
    }
    std::string ObserveOutfit(Address body) {
        const auto body_asset = MeshAsset(body);
        if (!body_asset) return {};
        Visibility observed;
        std::string detail;
        for (const auto component : AttachedChildren(body)) {
            const auto asset = MeshAsset(component);
            if (!asset || asset == body_asset) continue;
            // BetterPose hides the original while its poseable copy is visible.
            const bool visible = Visible(component);
            auto& showing = observed[AssetKey(asset)];
            showing = showing || visible;
        }
        auto& known = outfit_visibility_[AssetKey(body_asset)];
        for (const auto& [id, visible] : observed) {
            const auto old = known.find(id);
            if (old != known.end() && old->second == visible) continue;
            known[id] = visible;
            const Name name{static_cast<std::uint32_t>(id), static_cast<std::uint32_t>(id >> 32)};
            detail += " " + ue_.Spelling(name) + (visible ? "=shown" : "=hidden");
        }
        return detail.empty() ? detail : ue_.ObjectName(body_asset) + detail;
    }
    bool ApplyManualVisibility(Model& model, Visibility manual) {
        model.manual_visibility.swap(manual);
        try {
            const auto desired = OutfitVisibility(model);
            ApplyOutfit(model, desired);
            for (const auto& [key, hidden] : model.hidden_parts) {
                if (hidden == desired.at(key)) {
                    model.manual_visibility.swap(manual);
                    return false;
                }
            }
        } catch (...) {
            model.manual_visibility.swap(manual);
            throw;
        }
        return true;
    }
    Visibility OutfitVisibility(const Model& model) const {
        auto result = model.manual_visibility;
        const auto preset = outfit_visibility_.find(model.body_asset);
        for (const auto& [asset, hidden] : model.hidden_parts) {
            if (result.contains(asset)) continue;
            bool visible = true;
            if (preset != outfit_visibility_.end()) {
                const auto setting = preset->second.find(asset);
                if (setting != preset->second.end()) visible = setting->second;
            }
            result.emplace(asset, visible);
        }
        return result;
    }
    unsigned ApplyOutfit(Model& model, const Visibility& visible) {
        Visibility updates;
        for (const auto& [asset, hidden] : model.hidden_parts) {
            const auto setting = visible.find(asset);
            if (setting == visible.end()) continue;
            const bool should_hide = !setting->second;
            if (hidden != should_hide) updates.emplace(asset, should_hide);
        }
        if (updates.empty()) return 0;
        const auto actor = ue_.Resolve(model.actor);
        if (!actor) return 0;
        const auto body = ue_.ObjectField(actor, "SkeletalMeshComponent");
        if (!body || AssetKey(MeshAsset(body)) != model.body_asset) return 0;
        std::multimap<std::uint64_t, Address> targets;
        for (const auto component : AttachedChildren(body)) {
            const auto key = AssetKey(MeshAsset(component));
            if (updates.contains(key)) targets.emplace(key, component);
        }
        unsigned changed{};
        for (const auto& [key, hidden] : updates) {
            const auto [begin, end] = targets.equal_range(key);
            if (begin == end) continue;
            // Keep BetterPose's source visibility independent from the outfit flag.
            // Mark the part complete only after both source and replacement succeeded.
            const auto setHidden = [&](Address target, bool value) {
                ue_.Call("/Script/Engine.SceneComponent.SetHiddenInGame", target,
                    [&](Engine::Parameters& p) {
                        p.Put("NewHidden", value);
                        p.Put("bPropagateToChildren", false);
                    });
            };
            auto it = begin;
            try {
                for (; it != end; ++it) setHidden(it->second, hidden);
            } catch (...) {
                while (it != begin) setHidden((--it)->second, !hidden);
                throw;
            }
            model.hidden_parts.at(key) = hidden;
            ++changed;
        }
        return changed;
    }
    std::vector<Address> AttachedChildren(Address body) {
        const auto& layout = ue_.data_layout();
        const auto components = ue_.Expect(ue_.Class(body), "AttachChildren", "ArrayProperty", layout.array_size);
        const auto inner = ue_.Layout<Address>(components.field, "farrayProperty.inner");
        const auto kind = ue_.Layout<Address>(inner, "ffield.class");
        const auto array = body + components.offset;
        const auto count = ue_.Read<std::int32_t>(array + layout.array_count);
        const auto capacity = ue_.Read<std::int32_t>(array + layout.array_capacity);
        const auto data = ue_.Read<Address>(array + layout.array_data);
        if (ue_.Spelling(ue_.Layout<Name>(kind, "ffieldClass.name")) != "ObjectProperty" ||
            ue_.Layout<std::int32_t>(inner, "fproperty.elementSize") != sizeof(Address) ||
            count < 0 || count > 8192 || capacity < count || (count && !data))
            throw std::runtime_error(localizer.Text("error.follow_retention_failed",
                "The model could not retain its follow animations"));
        std::vector<Address> children(count);
        ue_.Bytes(data, children.data(), children.size() * sizeof(Address));
        return children;
    }
    Address AnimationKeeper(Address body, Name name) {
        for (const auto component : AttachedChildren(body)) {
            if (component && ue_.Layout<Name>(component, "object.nameOffset") == name &&
                ue_.IsA(component, "SkeletalMeshComponent")) return component;
        }
        return 0;
    }
    Playback::Animation KeepAnimation(Address actor, Address body, Clip clip) {
        const auto component = ue_.Call("/Script/Engine.Actor.AddComponentByClass", actor,
            [&](Engine::Parameters& p) {
                p.Put("Class", ue_.Find("/Script/Engine.SkeletalMeshComponent"));
                p.Put("bManualAttachment", true);
                p.Put("RelativeTransform", Transform{});
                p.Put("bDeferredFinish", false);
            }).Get<Address>("ReturnValue");
        if (!ue_.IsA(component, "SkeletalMeshComponent"))
            throw std::runtime_error(localizer.Text("error.follow_retention_failed",
                "The model could not retain its follow animations"));
        ue_.Set(component, "ActorComponent.SetComponentTickEnabled", "bEnabled", false);
        const auto attached = ue_.Call("/Script/Engine.SceneComponent.K2_AttachToComponent", component,
            [&](Engine::Parameters& p) {
                p.Put("Parent", body);
                p.Put("SocketName", Name{});
                p.Put("LocationRule", std::uint8_t{0});
                p.Put("RotationRule", std::uint8_t{0});
                p.Put("ScaleRule", std::uint8_t{0});
                p.Put("bWeldSimulatedBodies", false);
            }).Get<bool>("ReturnValue");
        if (!attached)
            throw std::runtime_error(localizer.Text("error.follow_retention_failed",
                "The model could not retain its follow animations"));
        // AnimationData.AnimToPlay is a reflected TObjectPtr. No mesh, animation
        // instance, ticking, gameplay notifies, DLL callback, or AddToRoot is needed.
        ue_.Call("/Script/Engine.SkeletalMeshComponent.OverrideAnimationData", component,
            [&](Engine::Parameters& p) {
                p.Put("InAnimToPlay", clip.asset);
                p.Put("bIsLooping", true);
                p.Put("bIsPlaying", false);
                p.Put("position", 0.0f);
                p.Put("PlayRate", 1.0f);
            });
        const auto name = ue_.Layout<Name>(component, "object.nameOffset");
        if (!name.index || AnimationKeeper(body, name) != component || SavedAnimation(component) != clip.asset)
            throw std::runtime_error(localizer.Text("error.follow_retention_failed",
                "The model could not retain its follow animations"));
        return {name, clip.duration};
    }
    void StartIdle(Address component, Address sequence) {
        ue_.Call("/Script/Engine.SkeletalMeshComponent.SetAnimationMode", component,
            [](Engine::Parameters& p) {
                p.Put("InAnimationMode", std::uint8_t{1}); // AnimationSingleNode.
                p.Put("bForceInitAnimScriptInstance", true);
            });
        SelectAnimation(component, sequence, 0);
    }
    void SelectAnimation(Address component, Address sequence, float time) {
        const auto instance = ue_.Call("/Script/Engine.SkeletalMeshComponent.GetAnimInstance",
                                       component).Get<Address>("ReturnValue");
        if (!ue_.IsA(instance, "AnimSingleNodeInstance"))
            throw std::runtime_error(localizer.Text("error.idle_instance_missing",
                "Idle initialization failed: no valid SingleNode instance"));
        ue_.Call("/Script/Engine.SkeletalMeshComponent.OverrideAnimationData", component,
            [&](Engine::Parameters& p) {
                p.Put("InAnimToPlay", sequence);
                p.Put("bIsLooping", true);
                // Our Game callback advances time with bFireNotifies=false.
                // Native auto-playing would run gameplay notifies on this model.
                p.Put("bIsPlaying", false);
                p.Put("position", time);
                p.Put("PlayRate", 1.0f);
            });
        // Preserve the live instance and phase across gait changes. Reinitializing
        // SingleNode or sampling frame zero here visibly snaps a stop/start cycle.
        ue_.Call("/Script/Engine.AnimSingleNodeInstance.SetAnimationAsset", instance,
            [&](Engine::Parameters& p) {
                p.Put("NewAsset", sequence);
                p.Put("bIsLooping", true);
                p.Put("InPlayRate", 1.0f);
            });
        ue_.Set(instance, "AnimSingleNodeInstance.SetPlaying", "bIsPlaying", false);
        ue_.Set(instance, "AnimSingleNodeInstance.SetLooping", "bIsLooping", true);
        ue_.Set(instance, "AnimSingleNodeInstance.SetPlayRate", "InPlayRate", 1.0f);
        if (ue_.Call("/Script/Engine.AnimSingleNodeInstance.GetAnimationAsset", instance)
                .Get<Address>("ReturnValue") != sequence)
            throw std::runtime_error(localizer.Text("error.idle_rejected",
                "Idle initialization failed: the instance did not accept this character's animation"));
        Position(component, time);
    }
    void Position(Address component, float time) {
        ue_.Call("/Script/Engine.SkeletalMeshComponent.SetPosition", component,
            [&](Engine::Parameters& p) {
                p.Put("InPos", time);
                p.Put("bFireNotifies", false);
            });
    }
    void Relative(Address component, const Transform& transform) {
        ue_.Call("/Script/Engine.SceneComponent.K2_SetRelativeTransform", component,
            [&](Engine::Parameters& p) {
                p.Put("NewTransform", transform);
                p.Put("bSweep", false);
                p.Put("bTeleport", true);
            });
    }
    void VerifyLocation(Address actor, Vector expected) {
        const auto actual = ue_.Call("/Script/Engine.Actor.K2_GetActorLocation", actor)
                                .Get<Vector>("ReturnValue");
        if (!actual.finite() || std::abs(actual.x - expected.x) > 0.05 ||
            std::abs(actual.y - expected.y) > 0.05 || std::abs(actual.z - expected.z) > 0.05)
            throw std::runtime_error(localizer.Text("error.location_mismatch",
                "The model position does not match after reading it back"));
    }
    Engine& ue_;
    Handle world_{}, character_table_{}, default_table_{}, appearance_table_{};
    std::vector<Character> characters_;
    std::vector<Model> models_;
    std::map<std::uint64_t, Playback> playback_;
    std::map<std::uint64_t, Visibility> outfit_visibility_;
    FollowTrail trail_;
    std::vector<Vector> formation_slots_;
    Formation formation_{};
    double formation_distance_{}, formation_spacing_{};
    std::uint64_t next_id_{1};
    const anomaly::sdk::Localizer& localizer;
};
} // namespace character_studio
