#pragma once
#include "engine.hpp"
#include <atomic>

namespace character_flight {
// These are native action handlers, rather than ProcessEvent exec thunks: the
// game's EnhancedInput bindings can call the handlers directly.
class InputGate {
    struct Slot {uintptr_t target{},original{};AnomalyGenerationHandleV1 handle{};};
    std::array<Slot,4> slots_{};
    const AnomalyHookServiceV1* hooks_{};
    std::atomic<uintptr_t> pawn_{},controller_{},player_input_{};
    std::array<std::atomic<uint64_t>,4> blocked_{};
    std::array<std::atomic<uint32_t>,2> shift_names_{};
    std::array<std::atomic<uint32_t>,64> other_names_{};
    const AnomalyUe5NamesServiceV1* name_service_{};
    uint32_t key_name_offset_{},key_event_offset_{},key_vtable_slot_{};
    inline static std::atomic<InputGate*> owner_{};
    template<size_t Index,class... Args> static void Invoke(void* receiver,Args... args) noexcept {
        auto* self=owner_.load();
        if (!self) return;
        auto& slot=self->slots_[Index];
        const auto original=reinterpret_cast<void(*)(void*,Args...)>(slot.original);
        if (!original) return;
        AnomalyGenerationHandleV1 lease{};
        if (!anomaly::sdk::Succeeded(self->hooks_->begin_callback(self->hooks_->user,slot.handle,&lease))) {
            original(receiver,args...);return;
        }
        const auto held=Index==0 ? self->controller_.load() : self->pawn_.load();
        if (!held || held!=reinterpret_cast<uintptr_t>(receiver)) original(receiver,args...);
        else ++self->blocked_[Index];
        static_cast<void>(self->hooks_->end_callback(self->hooks_->user,lease));
    }
    static void JumpInput(void* receiver,const void* value) noexcept {Invoke<0>(receiver,value);}
    static void Sprint(void* receiver) noexcept {Invoke<1>(receiver);}
    static void Jump(void* receiver,bool force_first) noexcept {Invoke<2>(receiver,force_first);}
    bool IsShift(uint32_t name) noexcept {
        if (!name) return false;
        if (name==shift_names_[0].load() || name==shift_names_[1].load()) return true;
        if (other_names_[name%other_names_.size()].load()==name) return false;
        if (!name_service_ || !name_service_->resolve_utf8) return false;
        // Forward resolution also covers built-in names in old FName blocks;
        // the host's bounded reverse search only scans recently added blocks.
        std::array<char,32> text{};size_t size=text.size();
        if (!anomaly::sdk::Succeeded(name_service_->resolve_utf8(name_service_->user,name,text.data(),&size))) return false;
        const std::string_view value(text.data(),size_t(std::find(text.begin(),text.end(),'\0')-text.begin()));
        if (value=="LeftShift") {shift_names_[0]=name;return true;}
        if (value=="RightShift") {shift_names_[1]=name;return true;}
        other_names_[name%other_names_.size()]=name;
        return false;
    }
    static bool InputKey(void* receiver,const void* parameters) noexcept {
        auto* self=owner_.load();if (!self) return false;
        const auto original=reinterpret_cast<bool(*)(void*,const void*)>(self->slots_[3].original);
        if (!original) return false;
        AnomalyGenerationHandleV1 lease{};
        if (!anomaly::sdk::Succeeded(self->hooks_->begin_callback(self->hooks_->user,self->slots_[3].handle,&lease)))
            return original(receiver,parameters);
        bool suppress=false;
        if (parameters && self->player_input_.load()==reinterpret_cast<uintptr_t>(receiver)) {
            // The native InputKey call owns this argument for the whole call.
            // Read only the profile-validated FName and EInputEvent fields.
            std::array<uint32_t,2> name{};uint32_t event{};
            const auto* bytes=static_cast<const uint8_t*>(parameters);
            std::memcpy(name.data(),bytes+self->key_name_offset_,sizeof(name));
            std::memcpy(&event,bytes+self->key_event_offset_,sizeof(event));
            suppress=name[1]==0 && (event==0 || event==2 || event==3) && self->IsShift(name[0]);
        }
        bool handled{};
        if (suppress) {++self->blocked_[3];handled=true;}
        else handled=original(receiver,parameters);
        static_cast<void>(self->hooks_->end_callback(self->hooks_->user,lease));return handled;
    }
public:
    ~InputGate() {
        static_cast<void>(Stop());
        // Failed Start can go straight to Unload; do not publish a destroyed
        // gate while the host revokes any remaining scope-owned hooks.
        auto* expected=this;owner_.compare_exchange_strong(expected,nullptr);
    }
    void ConfigureKeys(std::array<uint32_t,2> names,uint32_t name_offset,uint32_t event_offset,uint32_t vtable_slot,const AnomalyUe5NamesServiceV1* name_service=nullptr) {
        for (size_t i=0;i<names.size();++i) shift_names_[i]=names[i];
        for (auto& name:other_names_) name=0;
        name_service_=name_service;key_name_offset_=name_offset;key_event_offset_=event_offset;key_vtable_slot_=vtable_slot;
    }
    bool Resolve(const AnomalySignatureServiceV1* signatures,const AnomalyCoreServiceV1* core,const AnomalyUe5NamesServiceV1* name_service,const anomaly::sdk::Profile& profile) {
        const auto fail=[&](const std::string& message) {
            if (core && core->log) core->log(core->user,ANOMALY_CORE_LOG_LEVEL_V1_WARNING,anomaly::sdk::StringView("CharacterFlight input discovery: "+message));
            return false;
        };
        constexpr std::array names{"InputJump","StartSprint","PlayerJump","PlayerInputKey"};
        for (size_t i=0;i<slots_.size();++i) {
            const auto result=anomaly::sdk::ResolveProfileSymbol(signatures,core,profile,names[i]);
            if (!result) return fail(std::string(names[i])+": "+result.error);
            slots_[i].target=result.address;
        }
        if (!name_service || !name_service->resolve_utf8) return fail("FName resolution service is unavailable");
        constexpr uint32_t parameter_limit=128;
        constexpr auto name_size=sizeof(std::array<uint32_t,2>),event_size=sizeof(uint32_t);
        ConfigureKeys({},profile.Value("InputKeyNameOffset",parameter_limit-name_size,alignof(uint32_t)),
            profile.Value("InputKeyEventOffset",parameter_limit-event_size,alignof(uint32_t)),
            profile.Value("InputKeyVtableSlot",65536,sizeof(uintptr_t)),name_service);
        return key_vtable_slot_!=0 && (key_name_offset_+name_size<=key_event_offset_ || key_event_offset_+event_size<=key_name_offset_);
    }
    bool MatchesPlayerInput(Engine& engine,Ref input) const {
        uintptr_t vtable{},function{};
        return engine.IsA(input,"HTEnhancedPlayerInput") && engine.Read(input.address,vtable) &&
            engine.Read(vtable+key_vtable_slot_,function) && function==slots_[3].target;
    }
    AnomalyStatusV1 Start(const AnomalyHookServiceV1* hooks,const std::array<uintptr_t,4>& targets) noexcept {
        hooks_=hooks;
        if (!hooks || hooks->struct_size<sizeof(*hooks) || !hooks->create || !hooks->release || !hooks->begin_callback || !hooks->end_callback ||
            std::ranges::any_of(targets,[](auto target){return !target;})) return {ANOMALY_STATUS_V1_UNAVAILABLE};
        InputGate* empty{};
        if (!owner_.compare_exchange_strong(empty,this)) return {ANOMALY_STATUS_V1_CONFLICT};
        const std::array<void*,4> detours{reinterpret_cast<void*>(JumpInput),reinterpret_cast<void*>(Sprint),reinterpret_cast<void*>(Jump),reinterpret_cast<void*>(InputKey)};
        constexpr std::array labels{"character-flight-jump-input","character-flight-sprint","character-flight-jump","character-flight-shift-input"};
        for (size_t i=0;i<slots_.size();++i) {
            auto& slot=slots_[i];slot.target=targets[i];
            const AnomalyHookRequestV1 request{sizeof(request),ANOMALY_HOOK_V1_FUNCTION,slot.target,detours[i],anomaly::sdk::StringView(labels[i])};
            const auto status=hooks->create(hooks->user,&request,&slot.original,&slot.handle);
            if (!anomaly::sdk::Succeeded(status) || !slot.handle.id || !slot.original) {
                const auto cleanup=Stop();
                return !anomaly::sdk::Succeeded(cleanup) ? cleanup : AnomalyStatusV1{ANOMALY_STATUS_V1_FAILED};
            }
        }
        return anomaly::sdk::Ok();
    }
    AnomalyStatusV1 Start(const AnomalyHookServiceV1* hooks) noexcept {
        return Start(hooks,{slots_[0].target,slots_[1].target,slots_[2].target,slots_[3].target});
    }
    bool Hold(Ref pawn,Ref controller,Ref player_input) noexcept {
        if (!pawn || !controller || !player_input || (!name_service_ && (!shift_names_[0].load() || !shift_names_[1].load())) ||
            std::ranges::any_of(slots_,[](const auto& slot){return !slot.handle.id;})) return false;
        for (auto& count:blocked_) count=0;
        controller_=controller.address;pawn_=pawn.address;player_input_=player_input.address;return true;
    }
    std::array<uint64_t,4> Counts() const noexcept {return {blocked_[0].load(),blocked_[1].load(),blocked_[2].load(),blocked_[3].load()};}
    void Release() noexcept {player_input_=0;pawn_=0;controller_=0;}
    AnomalyStatusV1 Stop() noexcept {
        Release();
        auto result=anomaly::sdk::Ok();
        for (auto& slot:slots_) if (slot.handle.id) {
            const auto status=hooks_->release(hooks_->user,slot.handle);
            if (anomaly::sdk::Succeeded(status) || status.code==ANOMALY_STATUS_V1_NOT_FOUND) slot.handle={};
            else if (anomaly::sdk::Succeeded(result)) result=status;
        }
        if (std::ranges::none_of(slots_,[](const auto& slot){return slot.handle.id!=0;})) {
            auto* expected=this;owner_.compare_exchange_strong(expected,nullptr);
        }
        return result;
    }
};
}
