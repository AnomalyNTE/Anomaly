#pragma once
#include <anomaly/sdk/cpp.hpp>
#include <anomaly/creative_mode_ipc.hpp>
#include <mutex>
#include <optional>
#include <nlohmann/json.hpp>

namespace camera_director {
class CreativeClient {
public:
    struct Reply { std::string action; bool available{}; nlohmann::json data; };
    void Initialize(const AnomalyHostApiV1* host) { service_=anomaly::sdk::Host(host).QuerySized<AnomalyIpcServiceV1>(ANOMALY_IPC_SERVICE_V1_ID); }
    bool Busy() const { std::scoped_lock lock(mutex_); return pending_; }
    void Send(nlohmann::json request) {
        const auto bytes=request.dump(); const auto selector=anomaly::plugins::camera_creative::Selector();
        {
            std::scoped_lock lock(mutex_);
            if(stopped_ || pending_) throw std::runtime_error("CreativeMode IPC is stopped or a request is still pending");
            action_=request.at("action").get<std::string>();pending_=true;call_={};
        }
        AnomalyGenerationHandleV1 call{};
        const auto status=service_ && service_->invoke_async ? service_->invoke_async(service_->user,&selector,
            {reinterpret_cast<const std::uint8_t*>(bytes.data()),bytes.size()},Complete,this,&call) : AnomalyStatusV1{ANOMALY_STATUS_V1_UNAVAILABLE};
        bool cancel{};
        {
            std::scoped_lock lock(mutex_);
            if(stopped_) cancel=call.id!=0;
            else if(status.code && pending_) {pending_=false;reply_=Reply{action_,false,{}};}
            else if(pending_) call_=call; // Inline completion has already retired its handle.
        }
        if(cancel && service_->cancel) service_->cancel(service_->user,call);
    }
    std::optional<Reply> Take() {
        std::scoped_lock lock(mutex_); auto result=std::move(reply_); reply_.reset(); return result;
    }
    void Stop() {
        AnomalyGenerationHandleV1 call{};
        {std::scoped_lock lock(mutex_);stopped_=true;pending_=false;call=call_;call_={};}
        if(service_ && call.id && service_->cancel) service_->cancel(service_->user,call);
    }
private:
    static void ANOMALY_CALL Complete(void* raw,AnomalyGenerationHandleV1,AnomalyStatusV1 status,AnomalyByteSpanV1 bytes) noexcept {
        auto& self=*static_cast<CreativeClient*>(raw);
        try {
            Reply reply; reply.available=status.code==0;
            if(reply.available) reply.data=nlohmann::json::parse(bytes.data,bytes.data+bytes.size);
            std::scoped_lock lock(self.mutex_);if(!self.pending_ || self.stopped_) return;
            reply.action=self.action_; self.reply_=std::move(reply); self.pending_=false; self.call_={};
        } catch(...) { std::scoped_lock lock(self.mutex_);if(self.pending_ && !self.stopped_) {self.reply_=Reply{self.action_,false,{}}; self.pending_=false; self.call_={};} }
    }
    const AnomalyIpcServiceV1* service_{};
    mutable std::mutex mutex_;
    bool pending_{},stopped_{};
    std::string action_;
    AnomalyGenerationHandleV1 call_{};
    std::optional<Reply> reply_;
};
}
