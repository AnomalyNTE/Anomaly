#pragma once
#include "model.hpp"
#include "layout_storage.hpp"
#include "native_plans.hpp"
#include "services.hpp"
#include <atomic>
#include <mutex>

namespace creative_mode {
class Persistence {
    static constexpr std::string_view Id = "creative-mode-editor";
    static std::string Schema() {
        auto settings = nlohmann::json::parse(R"({
  "type": "object",
  "additionalProperties": false,
  "required": [
    "filter",
    "asset",
    "distance",
    "height",
    "moveStep",
    "angleStep",
    "grid",
    "snap",
    "collision",
    "rotation",
    "scale"
  ],
  "properties": {
    "filter": {
      "type": "string",
      "maxLength": 128
    },
    "sceneFilter": {
      "type": "string",
      "maxLength": 128
    },
    "nativeKind": { "type": "integer", "minimum": -1, "maximum": 3 },
    "nativeModified": { "type": "boolean" },
    "nativeHidden": { "type": "boolean" },
    "nativeColorable": { "type": "boolean" },
    "nearbyRadius": { "type": "number", "minimum": 10, "maximum": 200 },
    "nearbyQuery": { "type": "string", "maxLength": 128 },
    "nearbyKind": { "type": "integer", "minimum": -1, "maximum": 3 },
    "nearbyColorable": { "type": "boolean" },
    "editColorSlots": { "type": "boolean" },
    "asset": {
      "type": "string",
      "maxLength": 512
    },
    "distance": {
      "type": "number",
      "minimum": 10,
      "maximum": 100000
    },
    "height": {
      "type": "number",
      "minimum": -100000,
      "maximum": 100000
    },
    "moveStep": {
      "type": "number",
      "minimum": 0.1,
      "maximum": 10000
    },
    "angleStep": {
      "type": "number",
      "minimum": 0.1,
      "maximum": 180
    },
    "grid": {
      "type": "number",
      "minimum": 0.1,
      "maximum": 10000
    },
    "moveHandles": {
      "type": "boolean"
    },
    "rotateHandles": {
      "type": "boolean"
    },
    "scaleHandles": {
      "type": "boolean"
    },
    "localMove": {
      "type": "boolean"
    },
    "alignSurface": {
      "type": "boolean"
    },
    "category": {
      "type": "integer",
      "minimum": 0,
      "maximum": 9
    },
    "editorEnabled": {
      "type": "boolean"
    },
    "fineTune": {
      "type": "boolean"
    },
    "followPlayer": {
      "type": "boolean"
    },
    "folder": {
      "type": "string",
      "maxLength": 512
    },
    "blueprintFile": {
      "type": "string",
      "maxLength": 4096
    },
    "blueprintRelative": {
      "type": "boolean"
    },
    "blueprintCombine": {
      "type": "boolean"
    },
    "blueprintLoadSpeed": {
      "type": "number",
      "minimum": 0.1,
      "maximum": 100,
      "default": 1
    },
    "previewYaw": {
      "type": "number"
    },
    "previewElevation": {
      "type": "number",
      "minimum": -85,
      "maximum": 85
    },
    "previewZoom": {
      "type": "number",
      "minimum": 0.25,
      "maximum": 4
    },
    "favorites": {
      "type": "array",
      "maxItems": 128,
      "items": {
        "type": "string",
        "maxLength": 512
      }
    },
    "recentAssets": {
      "type": "array",
      "maxItems": 32,
      "items": {
        "type": "string",
        "maxLength": 512
      }
    },
    "favoriteFolders": {
      "type": "array",
      "maxItems": 32,
      "items": {
        "type": "string",
        "maxLength": 512
      }
    },
    "recentBlueprints": {
      "type": "array",
      "maxItems": 32,
      "items": {
        "type": "string",
        "maxLength": 4096
      }
    },
    "hiddenBlueprints": {
      "type": "array",
      "items": {
        "type": "string",
        "maxLength": 4096
      }
    },
    "folderSortByCount": {
      "type": "boolean"
    },
    "brushRandomYaw": {
      "type": "boolean"
    },
    "brushRandomScale": {
      "type": "boolean"
    },
    "terrainOp": {
      "type": "integer",
      "minimum": 0,
      "maximum": 3
    },
    "terrainRadius": {
      "type": "number",
      "minimum": 1,
      "maximum": 200
    },
    "terrainStrength": {
      "type": "number",
      "minimum": 1,
      "maximum": 100
    },
    "freeCamSpeed": {
      "type": "number",
      "minimum": 0.1,
      "maximum": 10
    },
    "freeCamSensitivity": {
      "type": "number",
      "minimum": 0.05,
      "maximum": 2
    },
    "freeCamStream": {
      "type": "boolean"
    },
    "snap": {
      "type": "boolean"
    },
    "collision": {
      "type": "boolean"
    },
    "rotation": {
      "type": "array",
      "minItems": 3,
      "maxItems": 3,
      "items": {
        "type": "number"
      }
    },
    "scale": {
      "type": "array",
      "minItems": 3,
      "maxItems": 3,
      "items": {
        "type": "number",
        "minimum": 0.01,
        "maximum": 1000
      }
    }
  }
})");
        settings["properties"]["objectLimit"] = {{"type","integer"},{"minimum",1},{"maximum",Limits::MaximumSceneItems},{"default",Limits::DefaultSceneItems}};
        settings["properties"]["disablePuddles"] = {{"type","boolean"},{"default",false}};
        // Accept settings saved before CameraDirector was split out. The camera
        // document is transferred separately; the next editor save removes it.
        settings["properties"]["cameraPath"] = {{"type","object"}};
        settings["properties"]["cameraVideo"] = {{"type","object"}};
        const nlohmann::json layout = {{"type","object"},{"additionalProperties",false},{"required",{"generation","parts","bytes"}},
            {"properties",{{"generation",{{"type","integer"},{"minimum",1}}},
                {"parts",{{"type","integer"},{"minimum",1},{"maximum",(Limits::LayoutBytes+blueprint_file::HeaderSize+LayoutStorage::ChunkBytes-1)/LayoutStorage::ChunkBytes}}},
                {"bytes",{{"type","integer"},{"minimum",blueprint_file::HeaderSize},{"maximum",Limits::LayoutBytes+blueprint_file::HeaderSize}}}}}};
        return nlohmann::json{{"type","object"},{"additionalProperties",false},{"required",{"settings"}},
            {"properties",{{"settings",settings},{"layoutStorage",layout}}}}.dump();
    }
public:
    using PlanList = std::shared_ptr<const NativePlans>;
    PlanList Plans() const { std::scoped_lock lock(mutex_); return plans_; }
    bool PlanError() const { return plan_error_.load(); }
    bool PlansPending() const { std::scoped_lock lock(mutex_); return plans_dirty_; }
    bool ChangePlans(PlanList plans) {
        {
            std::scoped_lock lock(mutex_);
            if (!plans_writable_ || !writable_) return false;
            plans_ = std::move(plans);
            plans_dirty_ = true;
        }
        Schedule();
        return true;
    }
    void Initialize(const AnomalyHostApiV1* host) {
        const anomaly::sdk::Host api(host);
        config_ = api.Query<AnomalyConfigServiceV1>(ANOMALY_CONFIG_SERVICE_V1_ID).get();
        scheduler_ = api.Query<AnomalySchedulerServiceV1>(ANOMALY_SCHEDULER_SERVICE_V1_ID).get();
        storage_ = QueryStorage(host);
        const auto schema = Schema();
        if (!config_ || config_->struct_size < offsetof(AnomalyConfigServiceV1, write_atomic) + sizeof(config_->write_atomic) ||
            !config_->register_schema || !config_->read || !config_->write_atomic ||
            !scheduler_ || scheduler_->struct_size < sizeof(*scheduler_) || !scheduler_->schedule ||
            config_->register_schema(config_->user, anomaly::sdk::StringView(Id), 1, Bytes(schema), &schema_).code != 0) {
            failed_ = true; return;
        }
        try { LoadPlans(); } catch (...) { plan_error_ = true; }
        std::uint32_t version{}; std::size_t size{};
        const auto status = config_->read(config_->user, anomaly::sdk::StringView(Id), &version, {}, &size);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) { writable_ = true; return; }
        if ((status.code != ANOMALY_STATUS_V1_OK && status.code != ANOMALY_STATUS_V1_BUFFER_TOO_SMALL) ||
            !size || size > Limits::ConfigBytes || version != 1) {
            failed_ = true; return;
        }
        std::vector<std::uint8_t> bytes(size);
        if (config_->read(config_->user, anomaly::sdk::StringView(Id), &version, {bytes.data(), bytes.size()}, &size).code != 0 ||
            version != 1 || size > bytes.size()) { failed_ = true; return; }
        try {
            const auto json = nlohmann::json::parse(bytes.begin(),bytes.begin()+size);
            settings_ = DecodeSettings(json.at("settings"));
            layout_record_ = json.value("layoutStorage",nlohmann::json(nullptr));
            if (layout_record_.is_object()) saved_ = std::make_shared<const SavedLayout>(LayoutStorage(storage_).Read(layout_record_));
            writable_ = true;
        } catch (...) { failed_ = true; }
    }
    Document Snapshot() const { std::scoped_lock lock(mutex_); return {settings_,*saved_}; }
    void SettingsChanged(const Settings& settings) {
        { std::scoped_lock lock(mutex_); settings_ = settings; ++revision_; dirty_ = true; }
        Schedule();
    }
    void LayoutChanged(SavedLayout layout) {
        { std::scoped_lock lock(mutex_); saved_ = std::make_shared<const SavedLayout>(std::move(layout)); ++revision_; dirty_ = layout_dirty_ = true; }
        Schedule();
    }
    bool Failed() const { return failed_.load(); }
    void Flush() noexcept {
        // Only Worker and the drained stop callback enter here. Render never
        // takes this I/O lock and the document lock is released before writing.
        std::scoped_lock writer(write_mutex_);
        PlanList pending;
        {
            std::scoped_lock lock(mutex_);
            scheduled_ = false;
            if (plans_dirty_) pending = plans_;
        }
        if (pending) {
            try {
                const auto bytes = nlohmann::json{{"version",1},{"plans",*pending}}.dump();
                plan_error_ = bytes.size() > Limits::StorageEntryBytes ||
                    storage_->write_atomic(storage_->user,anomaly::sdk::StringView(PlanPath),Bytes(bytes)).code != 0;
                std::scoped_lock lock(mutex_);
                if (!plan_error_ && plans_ == pending) plans_dirty_ = false;
            } catch (...) { plan_error_ = true; }
        }
        try {
            Settings settings; std::shared_ptr<const SavedLayout> saved;
            nlohmann::json previous; std::uint64_t revision{}; bool layout_dirty{};
            {
                std::scoped_lock lock(mutex_);
                if (!dirty_ || !writable_) return;
                settings = settings_; saved = saved_; previous = layout_record_; revision = revision_; layout_dirty = layout_dirty_;
            }
            const LayoutStorage layouts(storage_);
            const auto record = layout_dirty ? layouts.Write(*saved,previous) : previous;
            nlohmann::json json = {{"settings",EncodeSettings(settings)}};
            if (record.is_object()) json["layoutStorage"] = record;
            const auto serialized = json.dump();
            if (config_->write_atomic(config_->user, anomaly::sdk::StringView(Id), 1, Bytes(serialized)).code != 0) {
                failed_ = true; return;
            }
            {
                std::scoped_lock lock(mutex_); layout_record_ = record;
                if (saved_ == saved) layout_dirty_ = false;
                if (revision_ == revision) dirty_ = false;
            }
            if (layout_dirty && record != previous) layouts.Remove(previous);
            failed_ = false;
        } catch (...) { failed_ = true; }
    }
private:
    static constexpr std::string_view PlanPath = "native-scenes-v1.json";
    void LoadPlans() {
        if (!storage_ || !storage_->read || !storage_->write_atomic) { plan_error_ = true; return; }
        const auto path = anomaly::sdk::StringView(PlanPath);
        std::size_t size{};
        const auto status = storage_->read(storage_->user,path,{},&size);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) { plans_writable_ = true; return; }
        if ((status.code && status.code != ANOMALY_STATUS_V1_BUFFER_TOO_SMALL) ||
            !size || size > Limits::StorageEntryBytes) { plan_error_ = true; return; }
        std::vector<std::uint8_t> data(size);
        if (storage_->read(storage_->user,path,{data.data(),data.size()},&size).code || size != data.size()) {
            plan_error_ = true;
            return;
        }
        const auto doc = nlohmann::json::parse(data);
        if (doc.at("version") != 1) { plan_error_ = true; return; }
        plans_ = std::make_shared<const NativePlans>(doc.at("plans").get<NativePlans>());
        plans_writable_ = true;
    }
    PlanList plans_{std::make_shared<const NativePlans>()};
    bool plans_dirty_{}, plans_writable_{};
    std::atomic<bool> plan_error_{};
    static AnomalyByteSpanV1 Bytes(std::string_view text) {
        return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
    }
    void Schedule() {
        {
            std::scoped_lock lock(mutex_);
            if (!writable_) { failed_ = true; return; }
            if (scheduled_) return;
            scheduled_ = true;
        }
        AnomalyGenerationHandleV1 task{};
        if (scheduler_->schedule(scheduler_->user, 250, SaveTask, this, &task).code != 0) {
            std::scoped_lock lock(mutex_); scheduled_ = false; failed_ = true;
        }
    }
    static void ANOMALY_CALL SaveTask(void* raw, AnomalyGenerationHandleV1) noexcept {
        static_cast<Persistence*>(raw)->Flush();
    }
    const AnomalyConfigServiceV1* config_{};
    const AnomalySchedulerServiceV1* scheduler_{};
    const AnomalyStorageServiceV1* storage_{};
    AnomalyGenerationHandleV1 schema_{};
    mutable std::mutex mutex_;
    std::mutex write_mutex_;
    Settings settings_;
    std::shared_ptr<const SavedLayout> saved_{std::make_shared<const SavedLayout>()};
    nlohmann::json layout_record_ = nullptr;
    std::uint64_t revision_{};
    bool writable_{}, dirty_{}, layout_dirty_{}, scheduled_{};
    std::atomic<bool> failed_{};
};
}
