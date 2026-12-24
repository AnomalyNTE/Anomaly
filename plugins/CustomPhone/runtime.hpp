// SPDX-License-Identifier: AGPL-3.0-only
// Procedural mesh ABI and Engine material loading adapted from Anomaly's Nailong
// plugin (AnomalyNTE/Anomaly, plugins/Nailong), distributed under AGPL-3.0.
// All mutations use the public Anomaly ProcessEvent service on the Game thread.
#pragma once
#include "model.hpp"
#include "color.hpp"
#include <anomaly/sdk/profile.hpp>
#include <anomaly/sdk/services/nte.h>
#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace phone {
class Runtime {
private:
    using Address=std::uintptr_t;
    struct Ref { Address pointer{}; AnomalyGenerationHandleV1 handle{}; };
    struct Array { void* data{}; std::int32_t count{}, capacity{}; };
    struct alignas(16) NativeTransform {
        double quaternion[4]{0,0,0,1}; double translation[3]{}; double pad0{};
        double scale[3]{1,1,1}; double pad1{};
    };
    struct Field { std::uint32_t offset{}, size{}; Address address{}; };
    struct Argument { const char* name; std::uint32_t offset,size; std::uint32_t inner{}; };
    static_assert(sizeof(Array)==16 && sizeof(NativeTransform)==96);
public:
    bool Initialize(const AnomalyHostApiV1* host) {
        host_=host; const anomaly::sdk::Host api(host);
        core_=api.Query<AnomalyCoreServiceV1>(ANOMALY_CORE_SERVICE_V1_ID).get();
        objects_=api.Query<AnomalyUe5ObjectsServiceV1>(ANOMALY_UE5_OBJECTS_SERVICE_V1_ID).get();
        names_=api.Query<AnomalyUe5NamesServiceV1>(ANOMALY_UE5_NAMES_SERVICE_V1_ID).get();
        framework_=api.Query<AnomalyUe5FrameworkServiceV1>(ANOMALY_UE5_FRAMEWORK_SERVICE_V1_ID).get();
        events_=api.Query<AnomalyUe5ProcessEventServiceV1>(ANOMALY_UE5_PROCESS_EVENT_SERVICE_V1_ID).get();
        player_=api.Query<AnomalyNtePlayerServiceV1>(ANOMALY_NTE_PLAYER_SERVICE_V1_ID).get();
        if (!core_ || core_->struct_size<offsetof(AnomalyCoreServiceV1,read_memory)+sizeof(core_->read_memory) || !core_->read_memory ||
            !objects_ || objects_->struct_size<sizeof(*objects_) || !objects_->snapshot_at || !objects_->snapshot_by_handle || !objects_->find_exact ||
            !names_ || names_->struct_size<offsetof(AnomalyUe5NamesServiceV1,resolve_utf8)+sizeof(names_->resolve_utf8) || !names_->resolve_utf8 ||
            !framework_ || framework_->struct_size<sizeof(*framework_) || !framework_->is_game_thread ||
            !events_ || events_->struct_size<offsetof(AnomalyUe5ProcessEventServiceV1,invoke)+sizeof(events_->invoke) || !events_->invoke ||
            !player_ || player_->struct_size<offsetof(AnomalyNtePlayerServiceV1,get_object_handles)+sizeof(player_->get_object_handles) || !player_->get_object_handles)
            return Fail("required_services_unavailable");
        status_="ready"; return true;
    }
    bool LoadProfile() {
        std::string diagnostic;
        if (!profile_.Load(host_,"runtime.profile.json",{"nte","HTGame.exe",".text","custom-phone-native-v1"},{},true,"Objects",&diagnostic))
            return Fail("profile_unavailable: "+diagnostic);
        try {
            for (const auto* key:{"RegistryItems","RegistryCount","ChunkSize","ItemStride","ItemObject","ItemSerial","ObjectFlags","ObjectIndex","ObjectClass","ObjectName","ObjectOuter","ClassDefaultObject","StructSuper","StructProperties","PropertyName","PropertySize","PropertyOffset","PropertyNext","PropertyInner","BoolByteOffset","BoolFieldMask","FunctionFlags","FunctionSize","RegistryRipOffset","RegistryInstructionSize","RegistrySubtract"})
                layout_.emplace(key,profile_.Value(key,65536));
            if (!L("ChunkSize") || L("ItemStride")<8 || L("ItemSerial")+4>L("ItemStride") || L("ItemObject")+8>L("ItemStride")) return Fail("invalid_profile_layout");
            Address instruction=profile_.Address("Objects"); std::int32_t displacement{};
            if (!instruction || !Read(instruction+L("RegistryRipOffset"),displacement)) return Fail("registry_signature_unavailable");
            registry_=instruction+L("RegistryInstructionSize")+displacement-L("RegistrySubtract");
            loaded_=true; status_="ready"; return true;
        } catch (...) {return Fail("invalid_profile_layout");}
    }
    void SetComponentPath(std::string path) { if(explicit_path_!=path)next_discovery_={};explicit_path_=std::move(path); }
    const std::string& Status() const noexcept {return status_;}
    const std::string& Target() const noexcept {return target_name_;}
    bool Active() const noexcept {return custom_.pointer!=0||pending_custom_!=0;}
    bool Tick(const Mesh* mesh,const Transform& transform,bool enabled,float brightness=0.5f) {
        brightness=std::isfinite(brightness)?std::clamp(brightness,0.1f,1.0f):0.5f;
        if (!InGame()) return Fail("game_thread_required");
        if (!enabled || !mesh) { const auto ok=Restore(); if(ok)status_=enabled?"model_not_loaded":"disabled"; return ok; }
        if (!loaded_ || !RefreshRegistry()) return Fail("runtime_unavailable");
        if(pending_custom_ && !Restore())return false;
        AnomalyGenerationHandleV1 pawn_handle{};
        if (player_->get_object_handles(player_->user,&pawn_handle,nullptr).code) {Restore();return Fail("waiting_for_character");}
        Ref pawn;
        if (!FromHandle(pawn_handle,pawn)) {Restore();return Fail("waiting_for_character");}
        const bool same_pawn=pawn_.handle.id==pawn.handle.id && pawn_.handle.generation==pawn.handle.generation;
        if (custom_.pointer && (!same_pawn || !Alive(original_) || !Alive(custom_) || applied_revision_!=mesh->revision || applied_path_!=explicit_path_)) {
            if (!Restore()) return false;
        }
        pawn_=pawn;
        if (!custom_.pointer) {
            const auto now=std::chrono::steady_clock::now();if(now<next_discovery_)return false;
            Ref target;
            if (!Discover(pawn,target)) {next_discovery_=now+std::chrono::seconds(1);return false;}
            next_discovery_={};
            if (!Apply(target,*mesh,transform,brightness)) return false;
            applied_revision_=mesh->revision; applied_path_=explicit_path_;
        }
        if (!TransformEqual(transform,applied_transform_)) {
            if (!SetTransform(custom_,transform)) return false;
            applied_transform_=transform;
        }
        if(brightness!=applied_brightness_ && !UpdateColors(*mesh,brightness))return false;
        std::uint8_t visible{};
        if (!Call(original_,"/Script/Engine.SceneComponent.IsVisible",&visible,1,{{"ReturnValue",0,1}}) || !Bool(original_.pointer,"bHiddenInGame",wanted_hidden_)) return false;
        wanted_visible_=visible!=0;
        if ((last_visible_!=int(wanted_visible_) && !Visibility(custom_,wanted_visible_)) || (last_hidden_!=int(wanted_hidden_) && !Hidden(custom_,wanted_hidden_))) return false;
        last_visible_=int(wanted_visible_);last_hidden_=int(wanted_hidden_);
        status_="active"; return true;
    }
    // Registered by the caller through anomaly.game-lifecycle before applying.
    // A failed restoration retains ownership so the Host can quarantine the generation.
    bool Restore() {
        if (!custom_.pointer && !original_.pointer && !pending_custom_) return true;
        if (!InGame()) return Fail("game_thread_required");
        if(pending_custom_){if(!Capture(pending_custom_,custom_))return Fail("new_component_cleanup_pending");pending_custom_=0;}
        bool result=true;
        const auto original_life=Life(original_),custom_life=Life(custom_);
        if(original_life<0 || custom_life<0)result=false;
        if (original_life==1) {
            result=RenderFlag(original_,"SetRenderInMainPass","bValue",original_main_) && result;
            result=RenderFlag(original_,"SetRenderInDepthPass","bValue",original_depth_) && result;
            result=RenderFlag(original_,"SetCastShadow","NewCastShadow",original_shadow_) && result;
        }
        if (custom_life==1) {
            if (!Visibility(custom_,false)) result=false;
            Address promoting_child=owner_.pointer;
            if (!Call(custom_,"/Script/Engine.ActorComponent.K2_DestroyComponent",&promoting_child,8,{})) result=false;
        }
        if (!result) return Fail("restore_failed");
        original_={};custom_={};owner_={};target_name_.clear();applied_revision_=0;last_visible_=-1;last_hidden_=-1;applied_brightness_=brightness_default_;return true;
    }
private:
    template<class T> bool Read(Address address,T& value) const {return ReadBytes(address,&value,sizeof(value));}
    bool ReadBytes(Address address,void* value,std::size_t size) const {
        return address>=0x10000 && size && core_ && !core_->read_memory(core_->user,address,{static_cast<std::uint8_t*>(value),size}).code;
    }
    bool Fail(std::string value) {status_=std::move(value);return false;}
    std::uint32_t L(const char* key) const {return layout_.at(key);}
    bool InGame() const {return framework_ && framework_->is_game_thread(framework_->user)!=0;}
    bool RefreshRegistry() {
        return registry_ && Read(registry_+L("RegistryItems"),items_) && items_ && Read(registry_+L("RegistryCount"),count_) && count_>0 && count_<10000000;
    }
    bool Slot(std::uint32_t index,Address& pointer,std::uint32_t& serial) {
        if(index>=count_ && !RefreshRegistry())return false;
        if(index>=count_)return false;
        Address chunk{}; const auto page=index/L("ChunkSize"),slot=index%L("ChunkSize");
        return Read(items_+Address(page)*8,chunk) && chunk && Read(chunk+Address(slot)*L("ItemStride")+L("ItemObject"),pointer) && Read(chunk+Address(slot)*L("ItemStride")+L("ItemSerial"),serial);
    }
    bool FromHandle(AnomalyGenerationHandleV1 handle,Ref& result) {
        if (!std::uint32_t(handle.id)) return false;
        AnomalyUe5ObjectSnapshotV1 snap{};snap.struct_size=sizeof(snap);
        if (objects_->snapshot_by_handle(objects_->user,handle,&snap).code) return false;
        Address pointer{};std::uint32_t serial{};
        if (!Slot(ANOMALY_UE5_OBJECT_HANDLE_INDEX(handle),pointer,serial) || !pointer || serial!=ANOMALY_UE5_OBJECT_HANDLE_SERIAL(snap.handle))return false;
        result={pointer,snap.handle};return true;
    }
    bool Capture(Address pointer,Ref& result) {
        std::uint32_t index{},flags{};if(!pointer || !Read(pointer+L("ObjectIndex"),index) || !Read(pointer+L("ObjectFlags"),flags) || (flags&0x18000u))return false;
        AnomalyUe5ObjectSnapshotV1 snap{};snap.struct_size=sizeof(snap);
        return !objects_->snapshot_at(objects_->user,index,&snap).code && FromHandle(snap.handle,result) && result.pointer==pointer;
    }
    bool Alive(const Ref& ref) {Ref current;return ref.pointer && FromHandle(ref.handle,current) && current.pointer==ref.pointer;}
    int Life(const Ref& ref) {
        if(!ref.pointer)return 0;
        AnomalyUe5ObjectSnapshotV1 snapshot{};snapshot.struct_size=sizeof(snapshot);
        const auto status=objects_->snapshot_by_handle(objects_->user,ref.handle,&snapshot);
        if(status.code==ANOMALY_STATUS_V1_NOT_FOUND)return 0;if(status.code)return -1;
        Address pointer{};std::uint32_t serial{};if(!Slot(ANOMALY_UE5_OBJECT_HANDLE_INDEX(ref.handle),pointer,serial))return -1;
        if(pointer!=ref.pointer || serial!=ANOMALY_UE5_OBJECT_HANDLE_SERIAL(ref.handle))return 0;
        std::uint32_t flags{};if(!Read(pointer+L("ObjectFlags"),flags))return -1;return flags&0x18000u?0:1;
    }
    std::string Name(std::uint32_t id) const {
        std::array<char,512> out{};std::size_t size=out.size();
        if(names_->resolve_utf8(names_->user,id,out.data(),&size).code || !size)return {};
        return std::string(out.data(),std::min(size-1,out.size()-1));
    }
    std::string ObjectName(Address pointer) const {
        std::array<std::uint32_t,2> name{};if(!Read(pointer+L("ObjectName"),name))return {};
        auto text=Name(name[0]);if(!text.empty()&&name[1])text+="_"+std::to_string(name[1]-1);return text;
    }
    std::string Path(Address pointer) const {
        std::string result;
        for(int n=0;pointer&&n<24;++n){const auto part=ObjectName(pointer);if(part.empty())break;result=part+(result.empty()?"":"."+result);if(!Read(pointer+L("ObjectOuter"),pointer))break;}
        return result;
    }
    bool Find(const char* path,Ref& out) {
        const auto cached=path_cache_.find(path);if(cached!=path_cache_.end() && Alive(cached->second)){out=cached->second;return true;}
        AnomalyGenerationHandleV1 handle{};
        if(!objects_->find_exact(objects_->user,anomaly::sdk::StringView(path),&handle).code && FromHandle(handle,out)){path_cache_[path]=out;return true;}
        std::string alternate(path);auto at=alternate.find_last_of('.');if(at==std::string::npos)return false;alternate[at]=':';
        if(!objects_->find_exact(objects_->user,anomaly::sdk::StringView(alternate),&handle).code && FromHandle(handle,out)){path_cache_[path]=out;return true;}return false;
    }
    bool IsClass(Address object,const Ref& base) {
        Address type{};if(!Read(object+L("ObjectClass"),type))return false;
        for(int i=0;type&&i<64;++i){if(type==base.pointer)return true;if(!Read(type+L("StructSuper"),type))return false;}
        return false;
    }
    std::map<std::string,Field,std::less<>> Fields(Address type,bool parents=true) {
        const auto key=std::make_pair(type,parents);const auto cached=field_cache_.find(key);
        if(cached!=field_cache_.end() && Alive(cached->second.first))return cached->second.second;
        const auto original_type=type;
        std::map<std::string,Field,std::less<>> result;
        for(int depth=0;type&&depth<(parents?64:1);++depth){
            Address field{};if(!Read(type+L("StructProperties"),field))break;
            for(int n=0;field&&n<2048;++n){std::uint32_t id{};Field info;info.address=field;
                if(!Read(field+L("PropertyName"),id)||!Read(field+L("PropertySize"),info.size)||!Read(field+L("PropertyOffset"),info.offset)||info.offset>65536||info.size>65536)break;
                result.try_emplace(Name(id),info);if(!Read(field+L("PropertyNext"),field))break;}
            if(!Read(type+L("StructSuper"),type))break;
        }Ref reference;if(Capture(original_type,reference))field_cache_[key]={reference,result};return result;
    }
    bool Property(Address object,const char* name,Field& out,std::uint32_t size) {
        Address type{};if(!Read(object+L("ObjectClass"),type))return false;
        const auto fields=Fields(type);const auto item=fields.find(name);if(item==fields.end() || item->second.size!=size)return false;out=item->second;return true;
    }
    Address ObjectField(Address object,const char* name) {Field field;Address out{};if(Property(object,name,field,8))Read(object+field.offset,out);return out;}
    bool Bool(Address object,const char* name,bool& out) {
        Field field;std::uint8_t byte_offset{},mask{},value{};
        if(!Property(object,name,field,1) || !Read(field.address+L("BoolByteOffset"),byte_offset) || !Read(field.address+L("BoolFieldMask"),mask) || !mask || byte_offset>=field.size || !Read(object+field.offset+byte_offset,value))return false;
        out=(value&mask)!=0;return true;
    }
    bool Call(const Ref& object,const char* path,void* data,std::size_t size,std::initializer_list<Argument> arguments) {
        Ref function;if(!Find(path,function))return Fail(std::string("function_unavailable: ")+path);
        std::uint16_t actual{};std::uint32_t flags{};
        if(!Read(function.pointer+L("FunctionSize"),actual)||actual!=size||!Read(function.pointer+L("FunctionFlags"),flags)||!(flags&0x400))return Fail(std::string("function_abi_mismatch: ")+path);
        if(!validated_functions_.contains(function.handle.id)){
          const auto fields=Fields(function.pointer,false);
          for(const auto& arg:arguments){const auto found=fields.find(arg.name);if(found==fields.end()||found->second.offset!=arg.offset||found->second.size!=arg.size)return Fail(std::string("parameter_abi_mismatch: ")+path+"."+arg.name);
            if(arg.inner){Address inner{};std::uint32_t stride{};if(!Read(found->second.address+L("PropertyInner"),inner)||!inner||!Read(inner+L("PropertySize"),stride)||stride!=arg.inner)return Fail(std::string("array_abi_mismatch: ")+path);}}
          validated_functions_.insert(function.handle.id);
        }
        const bool was_internal=internal_;internal_=true;
        const auto status=events_->invoke(events_->user,object.handle,function.handle,data,size);internal_=was_internal;
        return status.code?Fail(std::string("invoke_failed: ")+path+" "+std::to_string(status.code)):true;
    }
    bool Visibility(const Ref& component,bool visible) {std::uint8_t args[2]{std::uint8_t(visible),0};return Call(component,"/Script/Engine.SceneComponent.SetVisibility",args,2,{{"bNewVisibility",0,1},{"bPropagateToChildren",1,1}});}
    bool Hidden(const Ref& component,bool hidden) {std::uint8_t args[2]{std::uint8_t(hidden),0};return Call(component,"/Script/Engine.SceneComponent.SetHiddenInGame",args,2,{{"NewHidden",0,1},{"bPropagateToChildren",1,1}});}
    bool RenderFlag(const Ref& component,const char* function,const char* argument,bool enabled) {
        const auto path=std::string("/Script/Engine.PrimitiveComponent.")+function;std::uint8_t value=std::uint8_t(enabled);
        return Call(component,path.c_str(),&value,1,{{argument,0,1}});
    }
    static bool ContainsPhone(std::string name) {
        for(auto& c:name)c=char(std::tolower(static_cast<unsigned char>(c)));
        return name.find("phone")!=std::string::npos || name.find("shouji")!=std::string::npos;
    }
    bool Discover(const Ref& pawn,Ref& result) {
        Ref static_class,skeletal_class;if(!Find("/Script/Engine.StaticMeshComponent",static_class)||!Find("/Script/Engine.SkeletalMeshComponent",skeletal_class))return Fail("mesh_classes_unavailable");
        Address root=ObjectField(pawn.pointer,"RootComponent");if(!root)return Fail("waiting_for_character");
        Ref requested;if(!explicit_path_.empty()&&!Find(explicit_path_.c_str(),requested))return Fail("explicit_component_not_loaded");
        std::vector<Address> stack{root};
        // The game also records client-spawned held props on the local pawn.
        // Only that owned list is considered; never scan the global phone actors.
        Field spawned_field;Array spawned{};
        if(Property(pawn.pointer,"ClientSpawnActors",spawned_field,16) && Read(pawn.pointer+spawned_field.offset,spawned) && spawned.count>=0 && spawned.count<=128 && spawned.capacity>=spawned.count){
            Address inner{};std::uint32_t stride{};Ref actor_class;
            if(Read(spawned_field.address+L("PropertyInner"),inner)&&inner&&Read(inner+L("PropertySize"),stride)&&stride==8&&Find("/Script/Engine.Actor",actor_class)){
                std::vector<Address> actors(static_cast<std::size_t>(spawned.count));
                if(!actors.empty()&&ReadBytes(reinterpret_cast<Address>(spawned.data),actors.data(),actors.size()*8))for(const auto actor:actors)if(IsClass(actor,actor_class)){const auto actor_root=ObjectField(actor,"RootComponent");if(actor_root)stack.push_back(actor_root);}
            }
        }
        std::set<Address> visited;std::vector<Ref> candidates;
        while(!stack.empty()&&visited.size()<2048){const auto component=stack.back();stack.pop_back();if(!component||!visited.insert(component).second)continue;
            if(IsClass(component,static_class)||IsClass(component,skeletal_class)){
                const auto asset=ObjectField(component,"StaticMesh");const auto skeletal=ObjectField(component,"SkeletalMeshAsset");const auto legacy=ObjectField(component,"SkeletalMesh");
                bool match=requested.pointer?requested.pointer==component:ContainsPhone(ObjectName(component))||ContainsPhone(ObjectName(asset))||ContainsPhone(ObjectName(skeletal))||ContainsPhone(ObjectName(legacy));
                if(match){Ref candidate;if(Capture(component,candidate))candidates.push_back(candidate);}
            }
            Field field;Array children{};if(Property(component,"AttachChildren",field,16)&&Read(component+field.offset,children)&&children.count>=0&&children.count<=256&&children.capacity>=children.count){
                std::vector<Address> next(static_cast<std::size_t>(children.count));if(!next.empty()&&ReadBytes(reinterpret_cast<Address>(children.data),next.data(),next.size()*8))stack.insert(stack.end(),next.begin(),next.end());}
        }
        if(candidates.empty())return Fail("waiting_for_held_phone");
        if(candidates.size()!=1)return Fail("multiple_phone_components_use_explicit_path");
        result=candidates.front();target_name_=Path(result.pointer);return true;
    }
    bool Material(Ref& material) {
        constexpr const char* path="/Engine/EngineDebugMaterials/VertexColorMaterial.VertexColorMaterial";
        if(Find(path,material))return true;
        Ref library;Address cdo{};
        if(!Find("/Script/Engine.KismetSystemLibrary",library)||!Read(library.pointer+L("ClassDefaultObject"),cdo)||!Capture(cdo,library))return Fail("material_library_unavailable");
        std::wstring text=L"/Engine/EngineDebugMaterials/VertexColorMaterial.VertexColorMaterial";Array string{text.data(),std::int32_t(text.size()+1),std::int32_t(text.size()+1)};
        std::array<std::uint8_t,48> make{};std::memcpy(make.data(),&string,16);
        if(!Call(library,"/Script/Engine.KismetSystemLibrary.MakeSoftObjectPath",make.data(),48,{{"PathString",0,16},{"ReturnValue",16,32}}))return false;
        Array subpath{};std::memcpy(&subpath,make.data()+32,16);if(subpath.data||subpath.count||subpath.capacity)return Fail("unexpected_material_subpath");
        std::array<std::uint8_t,72> convert{};std::memcpy(convert.data(),make.data()+16,32);
        if(!Call(library,"/Script/Engine.KismetSystemLibrary.Conv_SoftObjPathToSoftObjRef",convert.data(),72,{{"SoftObjectPath",0,32},{"ReturnValue",32,40}}))return false;
        std::array<std::uint8_t,48> load{};std::memcpy(load.data(),convert.data()+32,40);
        if(!Call(library,"/Script/Engine.KismetSystemLibrary.LoadAsset_Blocking",load.data(),48,{{"Asset",0,40},{"ReturnValue",40,8}}))return false;
        Address pointer{};std::memcpy(&pointer,load.data()+40,8);return Capture(pointer,material)||Fail("vertex_material_unavailable");
    }
    static NativeTransform Convert(const Transform& input) {
        constexpr double half=3.14159265358979323846/360.0;
        const auto sp=std::sin(input.rotation[0]*half),cp=std::cos(input.rotation[0]*half),sy=std::sin(input.rotation[1]*half),cy=std::cos(input.rotation[1]*half),sr=std::sin(input.rotation[2]*half),cr=std::cos(input.rotation[2]*half);
        NativeTransform out;out.quaternion[0]=cr*sp*sy-sr*cp*cy;out.quaternion[1]=-cr*sp*cy-sr*cp*sy;out.quaternion[2]=cr*cp*sy-sr*sp*cy;out.quaternion[3]=cr*cp*cy+sr*sp*sy;
        std::copy_n(input.offset,3,out.translation);std::copy_n(input.scale,3,out.scale);return out;
    }
    static bool TransformEqual(const Transform& a,const Transform& b) {return std::equal(a.offset,a.offset+3,b.offset)&&std::equal(a.rotation,a.rotation+3,b.rotation)&&std::equal(a.scale,a.scale+3,b.scale);}
    bool SetTransform(const Ref& component,const Transform& input) {
        Ref function;if(!Find("/Script/Engine.SceneComponent.K2_SetRelativeTransform",function))return Fail("transform_function_unavailable");
        std::uint16_t size{};if(!Read(function.pointer+L("FunctionSize"),size)||size>1024)return Fail("transform_abi_mismatch");
        const auto fields=Fields(function.pointer,false);const auto transform=fields.find("NewTransform"),sweep=fields.find("bSweep"),teleport=fields.find("bTeleport"),hit=fields.find("SweepHitResult");
        if(transform==fields.end()||transform->second.size!=96||sweep==fields.end()||sweep->second.size!=1||teleport==fields.end()||teleport->second.size!=1||hit==fields.end())return Fail("transform_abi_mismatch");
        for(const auto* f:{&transform->second,&sweep->second,&teleport->second,&hit->second})if(f->offset+f->size>size)return Fail("transform_abi_mismatch");
        std::vector<std::uint8_t> args(size);const auto value=Convert(input);std::memcpy(args.data()+transform->second.offset,&value,96);args[teleport->second.offset]=1;
        return Call(component,"/Script/Engine.SceneComponent.K2_SetRelativeTransform",args.data(),args.size(),{});
    }
    bool Fit(const Ref& target,const Mesh& input,Mesh& output) {
        Ref static_class;if(!Find("/Script/Engine.StaticMeshComponent",static_class))return false;
        const char* path=IsClass(target.pointer,static_class)?"/Script/Engine.StaticMeshComponent.GetLocalBounds":"/Script/Engine.SkinnedMeshComponent.GetLocalBounds";
        std::array<Vec3,2> bounds{};
        if(!Call(target,path,bounds.data(),48,{{"Min",0,24},{"Max",24,24}}))return false;
        double low[3]{bounds[0].x,bounds[0].y,bounds[0].z},high[3]{bounds[1].x,bounds[1].y,bounds[1].z};
        double extent[3]{high[0]-low[0],high[1]-low[1],high[2]-low[2]},center[3]{(low[0]+high[0])*0.5,(low[1]+high[1])*0.5,(low[2]+high[2])*0.5};
        if(!std::all_of(extent,extent+3,[](double value){return std::isfinite(value)&&value>0.00001&&value<10000;}))return false;
        Vec3 model_low=input.positions.front(),model_high=model_low;
        for(const auto& p:input.positions){model_low.x=std::min(model_low.x,p.x);model_low.y=std::min(model_low.y,p.y);model_low.z=std::min(model_low.z,p.z);model_high.x=std::max(model_high.x,p.x);model_high.y=std::max(model_high.y,p.y);model_high.z=std::max(model_high.z,p.z);}
        const double height=model_high.z-model_low.z;if(height<=0.00001)return false;
        std::array<int,3> axes{0,1,2};std::sort(axes.begin(),axes.end(),[&](int a,int b){return extent[a]<extent[b];});
        const std::array<int,3> mapping{axes[1],axes[0],axes[2]};int inversions=0;for(int i=0;i<3;++i)for(int j=i+1;j<3;++j)if(mapping[i]>mapping[j])++inversions;
        const double y_sign=inversions%2?-1.0:1.0,scale=extent[axes[2]]/height;
        const double model_center[3]{(model_low.x+model_high.x)*0.5,(model_low.y+model_high.y)*0.5,(model_low.z+model_high.z)*0.5};
        auto map=[&](Vec3 value,bool position){double source[3]{value.x,value.y,value.z},result[3]{};for(int i=0;i<3;++i){const auto target_axis=mapping[i];const auto sign=i==1?y_sign:1.0;result[target_axis]=(source[i]-(position?model_center[i]:0))*sign*(position?scale:1)+(position?center[target_axis]:0);}return Vec3{result[0],result[1],result[2]};};
        output=input;for(auto& value:output.positions)value=map(value,true);for(auto& value:output.normals)value=map(value,false);for(auto& value:output.tangents)value.direction=map(value.direction,false);return true;
    }
    static constexpr float brightness_default_=0.42f;
    bool UpdateColors(const Mesh& source,float brightness) {
        // Update an existing section; brightness edits never destroy/recreate the phone
        if(source.positions.empty()||source.positions.size()>1000000)return Fail("brightness_mesh_mismatch");
        Mesh fitted;if(!Fit(original_,source,fitted))fitted=source;
        const auto count=fitted.positions.size();
        auto normals=fitted.normals.size()==count?std::move(fitted.normals):std::vector<Vec3>(count,{0,0,1});
        auto uv=fitted.uv.size()==count?std::move(fitted.uv):std::vector<Vec2>(count);
        auto tangents=fitted.tangents.size()==count?std::move(fitted.tangents):std::vector<Tangent>(count);
        auto colors=BrightnessColors(fitted.colors,count,brightness);
        std::array<std::uint8_t,88> update{};
        const Array vertices{fitted.positions.data(),std::int32_t(fitted.positions.size()),std::int32_t(fitted.positions.size())};
        const Array normal_array{normals.data(),std::int32_t(normals.size()),std::int32_t(normals.size())};
        const Array uv_array{uv.data(),std::int32_t(uv.size()),std::int32_t(uv.size())};
        const Array tangent_array{tangents.data(),std::int32_t(tangents.size()),std::int32_t(tangents.size())};
        const Array color_array{colors.data(),std::int32_t(colors.size()),std::int32_t(colors.size())};
        std::memcpy(update.data()+8,&vertices,16);std::memcpy(update.data()+24,&normal_array,16);std::memcpy(update.data()+40,&uv_array,16);std::memcpy(update.data()+56,&color_array,16);std::memcpy(update.data()+72,&tangent_array,16);
        if(!Call(custom_,"/Script/ProceduralMeshComponent.ProceduralMeshComponent.UpdateMeshSection",update.data(),update.size(),{{"SectionIndex",0,4},{"Vertices",8,16,24},{"Normals",24,16,24},{"UV0",40,16,16},{"VertexColors",56,16,4},{"Tangents",72,16,32}}))return false;
        applied_brightness_=brightness;return true;
    }
    bool Apply(const Ref& target,const Mesh& mesh,const Transform& transform,float brightness=0.5f) {
        if(mesh.positions.empty()||mesh.indices.empty()||mesh.indices.size()%3 || mesh.positions.size()>1000000 || mesh.indices.size()>3000000)return Fail("invalid_mesh");
        for(const auto i:mesh.indices)if(i<0||std::size_t(i)>=mesh.positions.size())return Fail("invalid_mesh_indices");
        Ref pmc,material;if(!Find("/Script/ProceduralMeshComponent.ProceduralMeshComponent",pmc))return Fail("procedural_mesh_unavailable");
        if(!Material(material))return false;
        Mesh fitted;if(!Fit(target,mesh,fitted))fitted=mesh;
        Address owner_pointer{};if(!Call(target,"/Script/Engine.ActorComponent.GetOwner",&owner_pointer,8,{{"ReturnValue",0,8}})||!Capture(owner_pointer,owner_))return Fail("phone_owner_unavailable");
        std::uint8_t visible{};if(!Call(target,"/Script/Engine.SceneComponent.IsVisible",&visible,1,{{"ReturnValue",0,1}}))return false;
        wanted_visible_=visible!=0;
        if(!Bool(target.pointer,"bHiddenInGame",wanted_hidden_) || !Bool(target.pointer,"bRenderInMainPass",original_main_) || !Bool(target.pointer,"bRenderInDepthPass",original_depth_) || !Bool(target.pointer,"CastShadow",original_shadow_))return Fail("original_render_flags_unavailable");
        alignas(16) std::array<std::uint8_t,128> add{};std::memcpy(add.data(),&pmc.pointer,8);add[8]=1;const NativeTransform identity;std::memcpy(add.data()+16,&identity,96);
        if(!Call(owner_,"/Script/Engine.Actor.AddComponentByClass",add.data(),128,{{"Class",0,8},{"bManualAttachment",8,1},{"RelativeTransform",16,96},{"bDeferredFinish",112,1},{"ReturnValue",120,8}}))return false;
        Address new_pointer{};std::memcpy(&new_pointer,add.data()+120,8);
        original_=target;
        pending_custom_=new_pointer;
        if(!Capture(new_pointer,custom_))return Fail("new_component_identity_unavailable");
        pending_custom_=0;
        auto failed=[&](){const auto error=status_;Restore();status_=error;return false;};
        if(!Visibility(custom_,false))return failed();
        std::uint8_t off{};if(!Call(custom_,"/Script/Engine.PrimitiveComponent.SetCollisionEnabled",&off,1,{{"NewType",0,1}})||!Call(custom_,"/Script/Engine.PrimitiveComponent.SetGenerateOverlapEvents",&off,1,{{"bInGenerateOverlapEvents",0,1}}))return failed();
        std::array<std::uint8_t,21> attach{};std::memcpy(attach.data(),&target.pointer,8);
        if(!Call(custom_,"/Script/Engine.SceneComponent.K2_AttachToComponent",attach.data(),21,{{"Parent",0,8},{"SocketName",8,8},{"LocationRule",16,1},{"RotationRule",17,1},{"ScaleRule",18,1},{"bWeldSimulatedBodies",19,1},{"ReturnValue",20,1}})||!attach[20]||!SetTransform(custom_,transform))return failed();
        const auto count=fitted.positions.size();
        std::vector<Vec3> normals=fitted.normals.size()==count?fitted.normals:std::vector<Vec3>(count,{0,0,1});
        std::vector<Vec2> uv=fitted.uv.size()==count?fitted.uv:std::vector<Vec2>(count);
        auto colors=BrightnessColors(fitted.colors,count,brightness);
        std::vector<Tangent> tangents=fitted.tangents.size()==count?fitted.tangents:std::vector<Tangent>(count);
        std::array<std::uint8_t,105> upload{};
        auto array=[&](std::size_t at,const auto& vector){Array value{const_cast<void*>(static_cast<const void*>(vector.data())),std::int32_t(vector.size()),std::int32_t(vector.size())};std::memcpy(upload.data()+at,&value,16);};
        array(8,fitted.positions);array(24,fitted.indices);array(40,normals);array(56,uv);array(72,colors);array(88,tangents);
        if(!Call(custom_,"/Script/ProceduralMeshComponent.ProceduralMeshComponent.CreateMeshSection",upload.data(),105,{{"SectionIndex",0,4},{"Vertices",8,16,24},{"Triangles",24,16,4},{"Normals",40,16,24},{"UV0",56,16,16},{"VertexColors",72,16,4},{"Tangents",88,16,32},{"bCreateCollision",104,1}}))return failed();
        std::int32_t sections{};if(!Call(custom_,"/Script/ProceduralMeshComponent.ProceduralMeshComponent.GetNumSections",&sections,4,{{"ReturnValue",0,4}})||sections<1)return failed();
        std::array<std::uint8_t,16> setmat{};std::memcpy(setmat.data()+8,&material.pointer,8);
        if(!Call(custom_,"/Script/Engine.PrimitiveComponent.SetMaterial",setmat.data(),16,{{"ElementIndex",0,4},{"Material",8,8}})||
           !RenderFlag(original_,"SetRenderInMainPass","bValue",false)||!RenderFlag(original_,"SetRenderInDepthPass","bValue",false)||!RenderFlag(original_,"SetCastShadow","NewCastShadow",false)||!Visibility(custom_,wanted_visible_))return failed();
        applied_brightness_=brightness;
        applied_transform_=transform;last_visible_=int(wanted_visible_);last_hidden_=-1;return true;
    }
    const AnomalyHostApiV1* host_{};
    const AnomalyCoreServiceV1* core_{}; const AnomalyUe5ObjectsServiceV1* objects_{};
    const AnomalyUe5NamesServiceV1* names_{};const AnomalyUe5FrameworkServiceV1* framework_{};
    const AnomalyUe5ProcessEventServiceV1* events_{};const AnomalyNtePlayerServiceV1* player_{};
    anomaly::sdk::ProfileSnapshot profile_;std::map<std::string,std::uint32_t,std::less<>> layout_;
    std::map<std::string,Ref,std::less<>> path_cache_;
    std::map<std::pair<Address,bool>,std::pair<Ref,std::map<std::string,Field,std::less<>>>> field_cache_;
    std::set<std::uint64_t> validated_functions_;
    Address registry_{},items_{},pending_custom_{};std::uint32_t count_{};bool loaded_{},internal_{};
    Ref pawn_,original_,custom_,owner_;bool wanted_visible_{true},wanted_hidden_{},original_main_{true},original_depth_{true},original_shadow_{true};
    std::uint64_t applied_revision_{};Transform applied_transform_;float applied_brightness_{brightness_default_};int last_visible_{-1},last_hidden_{-1};
    std::string status_{"not_initialized"},target_name_,explicit_path_,applied_path_;
    std::chrono::steady_clock::time_point next_discovery_{};
};
}
