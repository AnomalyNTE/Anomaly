#include "anomaly/mcp_service.hpp"
#include <Windows.h>
#include <sddl.h>
#include <nlohmann/json.hpp>
#include <array>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace anomaly {
namespace {
using Json = nlohmann::json;
constexpr std::uint32_t MaximumRequest = 1024*1024,MaximumResponse = 16*1024*1024;
AnomalyStatusV1 Status(std::uint32_t code) { return {code,0,{}}; }
std::string Copy(AnomalyStringViewV1 value) { return value.data ? std::string(value.data,value.size) : std::string{}; }
bool ToolName(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    for (const unsigned char ch : name) if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
        (ch >= '0' && ch <= '9') || ch == '_' || ch == '.' || ch == '-')) return false;
    return true;
}
class PipeSecurity final {
public:
    ~PipeSecurity() { if (descriptor_) LocalFree(descriptor_); }
    bool Prepare() {
        HANDLE token{};
        if (!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token)) return false;
        alignas(TOKEN_USER) std::array<std::byte,sizeof(TOKEN_USER)+SECURITY_MAX_SID_SIZE> user{};
        DWORD returned{};
        const auto read = GetTokenInformation(token,TokenUser,user.data(),static_cast<DWORD>(user.size()),&returned);
        CloseHandle(token);
        if (!read) return false;
        LPWSTR raw_sid{};
        if (!ConvertSidToStringSidW(reinterpret_cast<const TOKEN_USER*>(user.data())->User.Sid,&raw_sid)) return false;
        const std::unique_ptr<WCHAR,decltype(&LocalFree)> sid(raw_sid,LocalFree);
        // Local agents normally run at medium integrity even when the game is elevated.
        // Keep access restricted to this user, with an explicit medium object label.
        const std::wstring sddl = L"D:P(A;;GA;;;"+std::wstring(sid.get())+L")S:(ML;;NW;;;ME)";
        return ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(),SDDL_REVISION_1,&descriptor_,nullptr) != FALSE;
    }
    PSECURITY_DESCRIPTOR Descriptor() const noexcept { return descriptor_; }
private:
    PSECURITY_DESCRIPTOR descriptor_{};
};
}
class McpService::Impl final : public std::enable_shared_from_this<McpService::Impl> {
    struct Tool {
        std::uint64_t id{},token{};
        std::weak_ptr<PluginScope> scope;
        std::uint64_t generation{};
        std::uint32_t domain{};
        Json descriptor;
        Callback callback;
        std::atomic_bool active{true};
        std::atomic_bool registered{};
    };
    struct Request {
        std::uint64_t id{};
        std::shared_ptr<Tool> tool;
        std::mutex mutex;
        std::condition_variable_any ready;
        std::optional<std::string> response;
        std::atomic_bool abandoned{};
        std::atomic_bool finished{};
    };
public:
    explicit Impl(Dispatcher dispatcher) : dispatcher_(std::move(dispatcher)),endpoint_("\\\\.\\pipe\\Anomaly.Mcp."+std::to_string(GetCurrentProcessId())) {}
    ~Impl() { Stop(); }
    bool Start() noexcept {
        if (worker_.joinable()) return true;
        try {
        PipeSecurity security;
        if (!security.Prepare()) return false;
        SECURITY_ATTRIBUTES attributes{sizeof(attributes),security.Descriptor(),FALSE};
        stop_ = CreateEventW(nullptr,TRUE,FALSE,nullptr); io_ = CreateEventW(nullptr,TRUE,FALSE,nullptr);
        const std::wstring name(endpoint_.begin(),endpoint_.end());
        pipe_ = CreateNamedPipeW(name.c_str(),PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED|FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,65536,65536,10000,&attributes);
        if (!stop_ || !io_ || pipe_ == INVALID_HANDLE_VALUE) { Stop(); return false; }
        worker_ = std::jthread([this](std::stop_token token) { Serve(token); }); return true;
        }
        catch (...) { Stop(); return false; }
    }
    void Stop() noexcept {
        { std::scoped_lock lock(mutex_);
            for (const auto& [unused,tool] : tools_) tool->active.store(false,std::memory_order_release);
            for (const auto& [unused,request] : requests_) { request->abandoned.store(true); request->ready.notify_all(); }
        }
        if (stop_) SetEvent(stop_);
        if (worker_.joinable()) worker_.request_stop();
        if (pipe_ != INVALID_HANDLE_VALUE) CancelIoEx(pipe_,nullptr);
        if (worker_.joinable()) worker_.join();
        if (pipe_ != INVALID_HANDLE_VALUE) { CloseHandle(pipe_); pipe_ = INVALID_HANDLE_VALUE; }
        if (io_) { CloseHandle(io_); io_ = nullptr; }
        if (stop_) { CloseHandle(stop_); stop_ = nullptr; }
        for (;;) {
            std::shared_ptr<Tool> tool;
            { std::scoped_lock lock(mutex_); if (tools_.empty()) break; const auto found = tools_.begin(); tool = found->second; tools_.erase(found); }
            if (const auto scope = tool->scope.lock()) scope->Release(tool->token);
        }
        std::scoped_lock lock(mutex_); requests_.clear();
    }
    AnomalyStatusV1 Register(const std::shared_ptr<PluginScope>& scope,const AnomalyMcpToolSpecV1& spec,Callback callback,AnomalyGenerationHandleV1* out) {
        if (!out) return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT); *out = {};
        constexpr auto flags = ANOMALY_MCP_TOOL_V1_READ_ONLY|ANOMALY_MCP_TOOL_V1_DESTRUCTIVE;
        if (!scope || scope->SourcesFrozen() || !callback) return Status(ANOMALY_STATUS_V1_UNAVAILABLE);
        if (spec.struct_size < sizeof(spec) || spec.domain < ANOMALY_MCP_DOMAIN_V1_LIFECYCLE || spec.domain > ANOMALY_MCP_DOMAIN_V1_GAME ||
            (spec.flags&~flags) || spec.reserved || spec.input_schema.size > MaximumRequest || spec.title.size > 1024 || spec.description.size > 8192)
            return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        const auto local = Copy(spec.name),name = scope->Owner()+"."+local;
        if (!ToolName(local) || !ToolName(name)) return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        const auto schema = Json::parse(Copy(spec.input_schema),nullptr,false);
        if (!schema.is_object() || schema.value("type",std::string{}) != "object") return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        auto tool = std::make_shared<Tool>(); tool->scope = scope; tool->generation = scope->Generation(); tool->domain = spec.domain; tool->callback = std::move(callback);
        tool->descriptor = {{"name",name},{"title",Copy(spec.title)},{"description",Copy(spec.description)},{"inputSchema",schema},
            {"annotations",{{"readOnlyHint",(spec.flags&ANOMALY_MCP_TOOL_V1_READ_ONLY) != 0},{"destructiveHint",(spec.flags&ANOMALY_MCP_TOOL_V1_DESTRUCTIVE) != 0},{"openWorldHint",false}}}};
        { std::scoped_lock lock(mutex_); for (const auto& [unused,other] : tools_) if (other->descriptor.at("name") == name) return Status(ANOMALY_STATUS_V1_CONFLICT); tool->id = next_tool_++; tools_.emplace(tool->id,tool); }
        const auto weak = weak_from_this(); const auto id = tool->id;
        tool->token = scope->Register(PluginResourceKind::Ipc,name,[weak,id] { if (const auto self = weak.lock()) self->Remove(id); });
        if (!tool->token || scope->SourcesFrozen()) { Remove(id); if (tool->token) scope->Release(tool->token); return Status(ANOMALY_STATUS_V1_CANCELLED); }
        tool->registered.store(true,std::memory_order_release); *out = {id,scope->Generation()}; return Status(ANOMALY_STATUS_V1_OK);
    }
    AnomalyStatusV1 Release(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 handle) {
        if (!scope || handle.generation != scope->Generation()) return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        std::shared_ptr<Tool> tool;
        { std::scoped_lock lock(mutex_); const auto found = tools_.find(handle.id); if (found == tools_.end() || found->second->scope.lock() != scope) return Status(ANOMALY_STATUS_V1_NOT_FOUND); tool = found->second; }
        Remove(handle.id); scope->Release(tool->token); return Status(ANOMALY_STATUS_V1_OK);
    }
    AnomalyStatusV1 Complete(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 handle,std::string_view result) {
        if (!scope || handle.generation != scope->Generation() || result.empty() || result.size() > MaximumResponse) return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        std::shared_ptr<Request> request;
        { std::scoped_lock lock(mutex_); const auto found = requests_.find(handle.id); if (found == requests_.end()) return Status(ANOMALY_STATUS_V1_NOT_FOUND); request = found->second; }
        if (request->tool->scope.lock() != scope || !request->tool->active.load(std::memory_order_acquire) || request->abandoned.load()) return Status(ANOMALY_STATUS_V1_CANCELLED);
        { std::scoped_lock lock(request->mutex); if (request->response) return Status(ANOMALY_STATUS_V1_CONFLICT); request->response.emplace(result); request->finished.store(true,std::memory_order_release); }
        request->ready.notify_all(); return Status(ANOMALY_STATUS_V1_OK);
    }
    AnomalyStatusV1 RequestActive(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 handle,std::int32_t* active) const {
        if (!active) return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT); *active = 0;
        if (!scope || handle.generation != scope->Generation()) return Status(ANOMALY_STATUS_V1_INVALID_ARGUMENT);
        std::shared_ptr<Request> request;
        { std::scoped_lock lock(mutex_); const auto found = requests_.find(handle.id); if (found == requests_.end()) return Status(ANOMALY_STATUS_V1_OK); request = found->second; }
        if (request->tool->scope.lock() != scope) return Status(ANOMALY_STATUS_V1_PERMISSION_DENIED);
        *active = !scope->SourcesFrozen() && request->tool->active.load(std::memory_order_acquire) &&
            !request->abandoned.load(std::memory_order_acquire) && !request->finished.load(std::memory_order_acquire);
        return Status(ANOMALY_STATUS_V1_OK);
    }
    std::size_t ToolCount() const { std::scoped_lock lock(mutex_); return tools_.size(); }
    std::string Endpoint() const { return endpoint_; }
private:
    void Remove(std::uint64_t id) {
        std::vector<std::shared_ptr<Request>> cancelled;
        { std::scoped_lock lock(mutex_); const auto found = tools_.find(id); if (found == tools_.end()) return;
            found->second->active.store(false,std::memory_order_release); tools_.erase(found);
            for (const auto& [unused,request] : requests_) if (request->tool->id == id) cancelled.push_back(request);
        }
        for (const auto& request : cancelled) { request->abandoned.store(true); request->ready.notify_all(); }
    }
    bool FinishIo(OVERLAPPED& operation,BOOL started,DWORD& bytes,DWORD timeout = 15000) {
        if (started) return GetOverlappedResult(pipe_,&operation,&bytes,FALSE) != FALSE;
        const auto error = GetLastError(); if (error != ERROR_IO_PENDING) return false;
        const HANDLE handles[]{stop_,io_};
        if (WaitForMultipleObjects(2,handles,FALSE,timeout) != WAIT_OBJECT_0+1) {
            CancelIoEx(pipe_,&operation); GetOverlappedResult(pipe_,&operation,&bytes,TRUE); return false;
        }
        return GetOverlappedResult(pipe_,&operation,&bytes,FALSE) != FALSE;
    }
    bool Transfer(void* data,std::uint32_t length,bool write) {
        auto* cursor = static_cast<std::uint8_t*>(data);
        while (length) {
            ResetEvent(io_); OVERLAPPED operation{}; operation.hEvent = io_; DWORD bytes{};
            const auto started = write ? WriteFile(pipe_,cursor,length,nullptr,&operation) : ReadFile(pipe_,cursor,length,nullptr,&operation);
            if (!FinishIo(operation,started,bytes) || !bytes) return false;
            cursor += bytes; length -= bytes;
        }
        return true;
    }
    Json Dispatch(const Json& input,std::stop_token token) {
        const auto id = input.value("id",Json{}); const auto method = input.value("method",std::string{});
        if (method == "tools/list") {
            Json result = Json::array();
            { std::scoped_lock lock(mutex_); for (const auto& [unused,tool] : tools_) if (tool->active.load() && tool->registered.load()) {
                const auto scope = tool->scope.lock(); if (scope && !scope->SourcesFrozen()) result.push_back(tool->descriptor);
            } }
            return {{"id",id},{"result",{{"tools",std::move(result)},{"pid",GetCurrentProcessId()}}}};
        }
        if (method != "tools/call") return {{"id",id},{"error",{{"code","method_not_found"}}}};
        const auto& params = input.at("params"); const auto name = params.at("name").get<std::string>();
        const auto args = params.value("arguments",Json::object());
        if (!args.is_object()) return {{"id",id},{"error",{{"code","invalid_arguments"}}}};
        std::shared_ptr<Tool> tool;
        { std::scoped_lock lock(mutex_); for (const auto& [unused,candidate] : tools_) if (candidate->registered.load() && candidate->descriptor.at("name") == name) { tool = candidate; break; } }
        if (!tool || !tool->active.load()) return {{"id",id},{"error",{{"code","tool_not_found"}}}};
        const auto scope = tool->scope.lock(); if (!scope || scope->SourcesFrozen()) return {{"id",id},{"error",{{"code","scope_stopped"}}}};
        auto request = std::make_shared<Request>(); request->tool = tool;
        { std::scoped_lock lock(mutex_); request->id = next_request_++; requests_.emplace(request->id,request); }
        const auto arguments = args.dump();
        bool submitted{};
        try { submitted = dispatcher_ && dispatcher_(scope,tool->domain,[tool,request,arguments] {
            const auto owner = tool->scope.lock(); if (!owner || request->abandoned.load() || !tool->active.load()) return;
            auto lease = owner->AcquireCallback(tool->generation); if (!lease) { request->abandoned.store(true); request->ready.notify_all(); return; }
            try { tool->callback({request->id,tool->generation},arguments); }
            catch (...) { request->abandoned.store(true); request->ready.notify_all(); }
        }); } catch (...) {}
        std::string response; bool answered{};
        if (submitted) {
            std::unique_lock lock(request->mutex);
            answered = request->ready.wait_for(lock,token,std::chrono::seconds(15),[&] { return request->response.has_value() || request->abandoned.load(); }) && request->response.has_value();
            if (answered) response = std::move(*request->response);
        }
        request->abandoned.store(true);
        { std::scoped_lock lock(mutex_); requests_.erase(request->id); }
        if (!answered) return {{"id",id},{"error",{{"code",submitted ? "request_cancelled_or_timed_out" : "dispatcher_unavailable"}}}};
        auto result = Json::parse(response,nullptr,false);
        if (!result.is_object() || !result.contains("content") || !result.at("content").is_array()) return {{"id",id},{"error",{{"code","invalid_tool_result"}}}};
        return {{"id",id},{"result",std::move(result)}};
    }
    void Serve(std::stop_token token) noexcept {
        while (!token.stop_requested()) {
            ResetEvent(io_); OVERLAPPED operation{}; operation.hEvent = io_; DWORD bytes{};
            const auto connected = ConnectNamedPipe(pipe_,&operation);
            if (!connected && GetLastError() != ERROR_PIPE_CONNECTED && !FinishIo(operation,FALSE,bytes,INFINITE)) { if (token.stop_requested()) break; DisconnectNamedPipe(pipe_); continue; }
            try {
                std::uint32_t length{};
                if (Transfer(&length,sizeof(length),false) && length && length <= MaximumRequest) {
                    std::string input(length,'\0');
                    if (Transfer(input.data(),length,false)) {
                        const auto parsed = Json::parse(input,nullptr,false);
                        auto result = parsed.is_object() ? Dispatch(parsed,token) : Json{{"id",nullptr},{"error",{{"code","invalid_request"}}}};
                        auto output = result.dump(); length = static_cast<std::uint32_t>(output.size());
                        if (length <= MaximumResponse && Transfer(&length,sizeof(length),true) && Transfer(output.data(),length,true)) {
                            // DisconnectNamedPipe discards unread output. Wait for the
                            // client's receipt instead of synchronously flushing a pipe.
                            std::uint8_t received{}; Transfer(&received,sizeof(received),false);
                        }
                    }
                }
            } catch (...) {}
            DisconnectNamedPipe(pipe_);
        }
    }
    Dispatcher dispatcher_;
    const std::string endpoint_;
    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t,std::shared_ptr<Tool>> tools_;
    std::unordered_map<std::uint64_t,std::shared_ptr<Request>> requests_;
    std::uint64_t next_tool_{1},next_request_{1};
    HANDLE pipe_{INVALID_HANDLE_VALUE},stop_{},io_{};
    std::jthread worker_;
};
McpService::McpService(Dispatcher dispatcher) : impl_(std::make_shared<Impl>(std::move(dispatcher))) {}
McpService::~McpService() { Stop(); }
bool McpService::Start() noexcept { return impl_->Start(); }
void McpService::Stop() noexcept { impl_->Stop(); }
AnomalyStatusV1 McpService::Register(const std::shared_ptr<PluginScope>& scope,const AnomalyMcpToolSpecV1& spec,Callback callback,AnomalyGenerationHandleV1* handle) { return impl_->Register(scope,spec,std::move(callback),handle); }
AnomalyStatusV1 McpService::Release(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 handle) { return impl_->Release(scope,handle); }
AnomalyStatusV1 McpService::Complete(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 handle,std::string_view result) { return impl_->Complete(scope,handle,result); }
AnomalyStatusV1 McpService::RequestActive(const std::shared_ptr<PluginScope>& scope,AnomalyGenerationHandleV1 handle,std::int32_t* active) const { return impl_->RequestActive(scope,handle,active); }
std::size_t McpService::ToolCount() const { return impl_->ToolCount(); }
std::string McpService::Endpoint() const { return impl_->Endpoint(); }
}
