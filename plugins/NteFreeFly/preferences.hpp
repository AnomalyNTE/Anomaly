#pragma once
// Editor state is copied on Render and committed only by Worker/lifecycle callbacks.
#include <anomaly/sdk/cpp.hpp>
#include <anomaly/sdk/services/platform.h>
#include <nlohmann/json.hpp>
#include "model.hpp"
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>

namespace character_flight {
class SettingsStore {
    using Clock=std::chrono::steady_clock;
    struct Job { std::string document; uint64_t revision{}; Clock::time_point ready_at; };
    std::mutex mutex,io_mutex;
    std::optional<Job> pending;
    uint64_t revision{},acknowledged{};
    bool last_success{true};
    std::atomic<bool> scheduled{};
    static AnomalyByteSpanV1 Bytes(std::string_view value) {return {reinterpret_cast<const uint8_t*>(value.data()),value.size()};}
    // Keep the previous implementation's v1/v2 "settings" document intact.
    static constexpr std::string_view Schema = R"({"type":"object","additionalProperties":false,"required":["speed","key","modifiers","noclip","pitch"],"properties":{"speed":{"type":"integer","minimum":1,"maximum":1000},"key":{"type":"integer","minimum":0,"maximum":255},"modifiers":{"type":"integer","minimum":0,"maximum":7},"noclip":{"type":"boolean"},"pitch":{"type":"boolean"}}})";
public:
    const AnomalyConfigServiceV1* config{};
    const AnomalySchedulerServiceV1* scheduler{};
    bool writable{};
    bool Load(Settings& value) {
        AnomalyGenerationHandleV1 schema{};
        if (!config || !config->register_schema || !config->read || !config->write_atomic ||
            !anomaly::sdk::Succeeded(config->register_schema(config->user,anomaly::sdk::StringView("flight"),1,Bytes(Schema),&schema))) return false;
        uint32_t version{}; std::array<uint8_t,512> bytes{};size_t size=bytes.size();
        auto status = config->read(config->user,anomaly::sdk::StringView("flight"),&version,{bytes.data(),bytes.size()},&size);
        if (status.code == ANOMALY_STATUS_V1_NOT_FOUND) {writable=true;return true;}
        if (!anomaly::sdk::Succeeded(status) || version!=1 || !size || size>bytes.size()) return false;
        try {
            const auto document = nlohmann::json::parse(bytes.begin(),bytes.begin() + size);
            if (!document.is_object() || document.size()!=5 || !document.at("speed").is_number_integer() ||
                !document.at("key").is_number_integer() || !document.at("modifiers").is_number_integer() ||
                !document.at("noclip").is_boolean() || !document.at("pitch").is_boolean()) return false;
            const auto speed=document.at("speed").get<int64_t>(),key=document.at("key").get<int64_t>(),modifiers=document.at("modifiers").get<int64_t>();
            if (speed<MinSpeed || speed>MaxSpeed || key<0 || key>255 || modifiers<0 || modifiers>7) return false;
            Settings parsed;
            parsed.speed=int(speed);parsed.toggle.key=uint32_t(key);
            parsed.toggle.modifiers=uint32_t(modifiers);parsed.noclip=document.at("noclip").get<bool>();parsed.pitch=document.at("pitch").get<bool>();
            if (!Valid(parsed)) return false;
            value = std::move(parsed); writable = true; return true;
        } catch (...) {return false;}
    }
    void Save(const Settings& value) {
        if (!writable || !Valid(value)) return;
        auto document=nlohmann::json{{"speed",value.speed},{"key",value.toggle.key},{"modifiers",value.toggle.modifiers},{"noclip",value.noclip},{"pitch",value.pitch}}.dump();
        std::scoped_lock lock(mutex); pending = Job{std::move(document),++revision,Clock::now()+std::chrono::milliseconds(500)};
    }
    bool Commit(bool debounce=false) {
        std::scoped_lock io(io_mutex);
        std::optional<Job> job;
        {
            std::scoped_lock lock(mutex);
            if (!pending || (debounce && Clock::now()<pending->ready_at)) return true;
            job = std::move(pending); pending.reset();
        }
        bool success{};
        try {success=anomaly::sdk::Succeeded(config->write_atomic(config->user,anomaly::sdk::StringView("flight"),1,Bytes(job->document)));} catch (...) {}
        std::scoped_lock lock(mutex);
        if (job->revision == revision) {acknowledged = revision;last_success = success;}
        if (!success && !pending) {
            job->ready_at=Clock::now()+std::chrono::milliseconds(500);
            pending=std::move(job);
        }
        return success;
    }
    bool Failed() {
        std::scoped_lock lock(mutex); return acknowledged == revision && !last_success;
    }
    void Schedule() {
        uint32_t delay{};
        {
            std::scoped_lock lock(mutex); if (!pending || scheduled.exchange(true)) return;
            const auto remaining=pending->ready_at-Clock::now();
            if (remaining>Clock::duration::zero()) delay=uint32_t(std::chrono::ceil<std::chrono::milliseconds>(remaining).count());
        }
        AnomalyGenerationHandleV1 handle{};
        const auto status = scheduler->schedule(scheduler->user,delay,[](void* raw,AnomalyGenerationHandleV1) noexcept {
            auto& store = *static_cast<SettingsStore*>(raw);
            try {store.Commit(true);} catch (...) {std::scoped_lock lock(store.mutex);store.acknowledged = store.revision;store.last_success = false;}
            store.scheduled = false;
        },this,&handle);
        if (!anomaly::sdk::Succeeded(status) || !handle.id) {
            std::scoped_lock lock(mutex); acknowledged = revision;last_success = false;scheduled = false;
        }
    }
};
} // namespace character_flight
