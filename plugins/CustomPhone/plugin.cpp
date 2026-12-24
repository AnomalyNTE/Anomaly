// SPDX-License-Identifier: AGPL-3.0-only
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "runtime.hpp"
#include "model_io.hpp"
#include "preset.hpp"
#include <anomaly/sdk/config_save_queue.hpp>
#include <anomaly/sdk/localization.hpp>
#include <anomaly/sdk/services/game_lifecycle.h>
#include <atomic>
#include <filesystem>
#include <memory>
#include <mutex>
#include <sstream>
#include <iomanip>

namespace {
using namespace anomaly::sdk;
using Handle=AnomalyGenerationHandleV1;
constexpr char kId[]="community.custom-phone";
constexpr char kSchema[]="custom-phone-settings";
constexpr char kConfig[]=R"({"type":"object","additionalProperties":false,"required":["enabled","selected","x","y","z","pitch","yaw","roll","scale"],"properties":{"enabled":{"type":"boolean"},"selected":{"type":"string","maxLength":128},"x":{"type":"number","minimum":-30,"maximum":30},"y":{"type":"number","minimum":-30,"maximum":30},"z":{"type":"number","minimum":-30,"maximum":30},"pitch":{"type":"number","minimum":-180,"maximum":180},"yaw":{"type":"number","minimum":-180,"maximum":180},"roll":{"type":"number","minimum":-180,"maximum":180},"scale":{"type":"number","minimum":0.1,"maximum":3},"brightness":{"type":"number","minimum":0.1,"maximum":1},"presets":{"type":"array","maxItems":16,"items":{"type":"object","additionalProperties":false,"required":["name","model","x","y","z","pitch","yaw","roll","scale","brightness"],"properties":{"name":{"type":"string","minLength":1,"maxLength":32,"pattern":"^[a-zA-Z0-9 _-]+$"},"model":{"type":"string","minLength":1,"maxLength":128,"pattern":"^[a-zA-Z0-9_-]+$"},"enabled":{"type":"boolean"},"x":{"type":"number","minimum":-30,"maximum":30},"y":{"type":"number","minimum":-30,"maximum":30},"z":{"type":"number","minimum":-30,"maximum":30},"pitch":{"type":"number","minimum":-180,"maximum":180},"yaw":{"type":"number","minimum":-180,"maximum":180},"roll":{"type":"number","minimum":-180,"maximum":180},"scale":{"type":"number","minimum":0.1,"maximum":3},"brightness":{"type":"number","minimum":0.1,"maximum":1}}}}}})";
struct Model {std::string id;phone::Mesh mesh;};
struct Settings {bool enabled{true};std::string selected;float offset[3]{},rotation[3]{},scale{1},brightness{0.42f};};
struct Context {
    const AnomalyHostApiV1* host{};
    const AnomalyCoreServiceV1* core{};
    const AnomalyConfigServiceV1* config{};
    const AnomalyJsonServiceV1* json{};
    const AnomalyGameLifecycleServiceV1* lifecycle{};
    const AnomalyWindowServiceV1* windows{};
    Localizer text;ConfigSaveQueue saves;phone::Runtime runtime;
    Handle schema{},cleanup{},window{};
    std::atomic<bool> running{};
    std::mutex mutex;Settings settings;std::vector<Model> models;
    std::vector<phone::Preset> presets;std::array<char,phone::kPresetNameLimit+1> preset_name{};
    std::string status{"initializing"},target,last_log,model_error,preset_message;
    std::uint64_t next_tick{};bool save_failed{};
};
AnomalyStatusV1 Error(const char* s){return {ANOMALY_STATUS_V1_FAILED,0,StringView(s)};}
template<class T> const T* Query(const Host& h,const char* id){return h.Query<T>(id).get();}
std::string Serialize(const Settings& s) {
    // Model IDs are restricted to ASCII filename stems when loading the package
    std::ostringstream out;out.imbue(std::locale::classic());out<<std::setprecision(8);
    out<<"{\"enabled\":"<<(s.enabled?"true":"false")<<",\"selected\":\""<<s.selected<<"\"";
    const char* names[]={"x","y","z","pitch","yaw","roll","scale","brightness"};
    const float values[]={s.offset[0],s.offset[1],s.offset[2],s.rotation[0],s.rotation[1],s.rotation[2],s.scale,s.brightness};
    for(unsigned i=0;i<8;++i)out<<",\""<<names[i]<<"\":"<<values[i];
    out<<'}';return out.str();
}
bool SafeId(const std::string& id){return !id.empty()&&id.size()<=128&&id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-")==std::string::npos;}
phone::Preset SnapshotPreset(const Settings& settings,std::string name){
    phone::Preset result;result.name=std::move(name);result.model=settings.selected;
    std::copy_n(settings.offset,3,result.position.begin());std::copy_n(settings.rotation,3,result.rotation.begin());
    result.scale=settings.scale;result.brightness=settings.brightness;result.enabled=settings.enabled;result.has_enabled=true;return result;
}
void ApplyPreset(Settings& settings,const phone::Preset& preset){
    settings.selected=preset.model;std::copy(preset.position.begin(),preset.position.end(),settings.offset);
    std::copy(preset.rotation.begin(),preset.rotation.end(),settings.rotation);settings.scale=preset.scale;settings.brightness=preset.brightness;
    settings.enabled=phone::EnabledForPreset(settings.enabled,preset);
}
std::string Serialize(const Settings& s,const std::vector<phone::Preset>& presets) {
    auto output=Serialize(s);output.pop_back();output+=",\"presets\":[";bool first=true;
    for(const auto& preset:presets){if(!first)output.push_back(',');first=false;
        output+="{\"name\":\""+preset.name+"\",\"model\":\""+preset.model+"\"";
        const char* names[]={"x","y","z","pitch","yaw","roll","scale","brightness"};
        const float values[]={preset.position[0],preset.position[1],preset.position[2],preset.rotation[0],preset.rotation[1],preset.rotation[2],preset.scale,preset.brightness};
        output.push_back(',');for(unsigned i=0;i<8;++i){if(i)output.push_back(',');output+='\"';output+=names[i];output+="\":"+std::to_string(values[i]);}
        if(preset.has_enabled)output+=std::string(",\"enabled\":")+(preset.enabled?"true":"false");
        output.push_back('}');
    }
    output+="]}";return output;
}
void Save(Context& c,const Settings& settings){c.save_failed=!c.saves.Queue(Serialize(settings,c.presets));}
void RestoreSettings(Context& c) {
    std::array<std::uint8_t,16384> bytes{};std::size_t n=bytes.size();std::uint32_t version{};
    const auto s=c.config->read(c.config->user,StringView(kSchema),&version,{bytes.data(),bytes.size()},&n);
    if(s.code==ANOMALY_STATUS_V1_NOT_FOUND)return;
    if(s.code||version!=1||n>bytes.size()||!n){c.save_failed=true;return;}
    if(!bytes[n-1])--n;
    Handle document{};
    if(c.json->parse(c.json->user,{reinterpret_cast<const char*>(bytes.data()),n},&document).code)return;
    auto field=[&](const char* key,auto action){Handle v{};if(!c.json->object_find(c.json->user,document,StringView(key),&v).code){action(v);c.json->release(c.json->user,v);}};
    field("enabled",[&](Handle v){std::int32_t value{};if(!c.json->boolean_value(c.json->user,v,&value).code)c.settings.enabled=value!=0;});
    field("selected",[&](Handle v){std::array<char,129> value{};auto size=value.size();if(!c.json->string_value(c.json->user,v,value.data(),&size).code&&size&&size<=value.size()&&SafeId(value.data()))c.settings.selected=value.data();});
    const char* names[]={"x","y","z","pitch","yaw","roll","scale"};
    float* values[]={&c.settings.offset[0],&c.settings.offset[1],&c.settings.offset[2],&c.settings.rotation[0],&c.settings.rotation[1],&c.settings.rotation[2],&c.settings.scale};
    for(unsigned i=0;i<7;++i)field(names[i],[&](Handle v){double value{};const double bound=i<3?30:i<6?180:3;const double low=i==6?.1:-bound;if(!c.json->number_value(c.json->user,v,&value).code&&std::isfinite(value)&&value>=low&&value<=bound)*values[i]=static_cast<float>(value);});
    field("brightness",[&](Handle v){double value{};if(!c.json->number_value(c.json->user,v,&value).code&&std::isfinite(value)&&value>=.1&&value<=1)c.settings.brightness=static_cast<float>(value);});
    Handle presets{};std::size_t preset_count{};
    if(!c.json->object_find(c.json->user,document,StringView("presets"),&presets).code){
        if(!c.json->array_size(c.json->user,presets,&preset_count).code){
            preset_count=std::min(preset_count,phone::kPresetLimit);
            auto number=[&](Handle item,const char* key,double& result){Handle v{};if(c.json->object_find(c.json->user,item,StringView(key),&v).code)return false;const auto status=c.json->number_value(c.json->user,v,&result);c.json->release(c.json->user,v);return !status.code&&std::isfinite(result);};
            for(std::size_t i=0;i<preset_count;++i){Handle item{};if(c.json->array_item(c.json->user,presets,i,&item).code)continue;
                phone::Preset preset;std::array<char,phone::kPresetNameLimit+1> name{};std::size_t size=name.size();
                Handle label{},model{};bool valid=!c.json->object_find(c.json->user,item,StringView("name"),&label).code;
                if(valid){const auto status=c.json->string_value(c.json->user,label,name.data(),&size);valid=!status.code&&size&&size<=name.size()&&phone::ValidPresetName(name.data());c.json->release(c.json->user,label);}
                if(valid)valid=!c.json->object_find(c.json->user,item,StringView("model"),&model).code;
                if(valid){std::array<char,129> value{};size=value.size();const auto status=c.json->string_value(c.json->user,model,value.data(),&size);valid=!status.code&&size&&size<=value.size()&&SafeId(value.data());if(valid)preset.model=value.data();c.json->release(c.json->user,model);}
                preset.name=name.data();double values[8]{};const char* keys[]={"x","y","z","pitch","yaw","roll","scale","brightness"};
                for(unsigned j=0;j<8&&valid;++j)valid=number(item,keys[j],values[j]);
                valid=valid&&values[0]>=-30&&values[0]<=30&&values[1]>=-30&&values[1]<=30&&values[2]>=-30&&values[2]<=30&&
                    values[3]>=-180&&values[3]<=180&&values[4]>=-180&&values[4]<=180&&values[5]>=-180&&values[5]<=180&&values[6]>=.1&&values[6]<=3&&values[7]>=.1&&values[7]<=1;
                Handle enabled{};if(valid&&!c.json->object_find(c.json->user,item,StringView("enabled"),&enabled).code){std::int32_t value{};valid=!c.json->boolean_value(c.json->user,enabled,&value).code;preset.enabled=value!=0;preset.has_enabled=valid;c.json->release(c.json->user,enabled);}
                if(valid&&std::none_of(c.models.begin(),c.models.end(),[&](const auto& candidate){return candidate.id==preset.model;}))valid=false;
                if(valid){for(unsigned j=0;j<3;++j){preset.position[j]=static_cast<float>(values[j]);preset.rotation[j]=static_cast<float>(values[j+3]);}preset.scale=static_cast<float>(values[6]);preset.brightness=static_cast<float>(values[7]);phone::SavePreset(c.presets,std::move(preset));}
                c.json->release(c.json->user,item);
            }
        }
        c.json->release(c.json->user,presets);
    }
    c.json->release(c.json->user,document);
}
void LoadModels(Context& c) {
    std::size_t n{};c.core->plugin_directory(c.core->user,nullptr,&n);
    if(!n||n>32768)throw std::runtime_error("Plugin directory unavailable");
    std::string directory(n,'\0');
    if(c.core->plugin_directory(c.core->user,directory.data(),&n).code)throw std::runtime_error("Plugin directory unavailable");
    if(!directory.empty()&&!directory.back())directory.pop_back();
    const auto assets=std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(directory.data()),directory.size()))/"assets";
    if(!std::filesystem::exists(assets))return;
    std::vector<std::filesystem::path> files;
    for(const auto& f:std::filesystem::directory_iterator(assets))if(f.is_regular_file()&&f.path().extension()==".phone")files.push_back(f.path());
    std::sort(files.begin(),files.end());
    std::uint64_t revision=1;
    for(const auto& f:files) {
        const auto id=f.stem().string();if(!SafeId(id))continue;
        try {auto mesh=phone::ReadMesh(f);mesh.revision=revision++;c.models.push_back({id,std::move(mesh)});}
        catch(const std::exception& e){c.model_error=id+": "+e.what();}
    }
    if(std::none_of(c.models.begin(),c.models.end(),[&](const auto& m){return m.id==c.settings.selected;}))c.settings.selected=c.models.empty()?"":c.models.front().id;
}
AnomalyStatusV1 ANOMALY_CALL Cleanup(void* raw) noexcept {
    auto& c=*static_cast<Context*>(raw);
    try {return c.runtime.Restore()?Ok():Error("Phone restoration failed");}catch(...){return Error("Phone restoration failed");}
}
AnomalyStatusV1 ANOMALY_CALL Load(const AnomalyHostApiV1* host,void** output) noexcept {
    if(!output)return Error("Missing context output");*output=nullptr;
    try {
        auto c=std::make_unique<Context>();c->host=host;Host api(host);
        c->core=Query<AnomalyCoreServiceV1>(api,ANOMALY_CORE_SERVICE_V1_ID);
        c->config=Query<AnomalyConfigServiceV1>(api,ANOMALY_CONFIG_SERVICE_V1_ID);
        c->json=Query<AnomalyJsonServiceV1>(api,ANOMALY_JSON_SERVICE_V1_ID);
        c->lifecycle=Query<AnomalyGameLifecycleServiceV1>(api,ANOMALY_GAME_LIFECYCLE_SERVICE_V1_ID);
        c->windows=Query<AnomalyWindowServiceV1>(api,ANOMALY_WINDOW_SERVICE_V1_ID);
        if(!c->core||c->core->struct_size<sizeof(*c->core)||!c->core->plugin_directory||
           !c->config||c->config->struct_size<sizeof(*c->config)||!c->config->register_schema||!c->config->read||!c->config->write_atomic||!c->config->unregister_schema||
           !c->json||c->json->struct_size<sizeof(*c->json)||!c->json->parse||!c->json->release||!c->json->object_find||!c->json->number_value||!c->json->boolean_value||!c->json->string_value||
           !c->lifecycle||c->lifecycle->struct_size<sizeof(*c->lifecycle)||!c->lifecycle->register_stop_cleanup||!c->lifecycle->unregister_stop_cleanup)
            return Error("Required Anomaly services unavailable");
        if(c->windows&&(c->windows->struct_size<sizeof(*c->windows)||!c->windows->begin||!c->windows->end||!c->windows->register_window||!c->windows->release_window))c->windows=nullptr;
        c->text=Localizer(host);
        if(!c->runtime.Initialize(host))return Error("Phone runtime services unavailable");
        *output=c.release();return Ok();
    }catch(...){return Error("Phone plugin load failed");}
}
AnomalyStatusV1 ANOMALY_CALL Start(void* raw) noexcept {
    auto& c=*static_cast<Context*>(raw);
    try {
        if(c.config->register_schema(c.config->user,StringView(kSchema),1,{reinterpret_cast<const std::uint8_t*>(kConfig),sizeof(kConfig)-1},&c.schema).code)return Error("Settings registration failed");
        c.saves.Bind(c.host,c.config,kSchema,1);LoadModels(c);RestoreSettings(c);
        if(!c.runtime.LoadProfile())return Error("Phone compatibility profile validation failed");
        if(c.lifecycle->register_stop_cleanup(c.lifecycle->user,Cleanup,&c,&c.cleanup).code)return Error("Phone restoration registration failed");
        if(c.windows){const auto title=c.text.Text("window.title","Custom Phone");AnomalyWindowSpecV1 spec{sizeof(spec),ANOMALY_WINDOW_V1_NO_COLLAPSE,StringView(kId),StringView(title),600,680,400,350,1400,1600,1,0};c.windows->register_window(c.windows->user,&spec,&c.window);}
        c.running=true;return Ok();
    }catch(...){return Error("Phone plugin start failed");}
}
void ANOMALY_CALL Update(void* raw,double) noexcept {
    auto& c=*static_cast<Context*>(raw);if(!c.running.load())return;
    const auto now=GetTickCount64();if(now<c.next_tick)return;c.next_tick=now+100;
    try {
        Settings s;{std::scoped_lock lock(c.mutex);s=c.settings;}
        const phone::Mesh* mesh{};for(const auto& m:c.models)if(m.id==s.selected){mesh=&m.mesh;break;}
        phone::Transform transform;
        for(unsigned i=0;i<3;++i){transform.offset[i]=s.offset[i];transform.rotation[i]=s.rotation[i];transform.scale[i]=s.scale;}
        c.runtime.Tick(mesh,transform,s.enabled,s.brightness);
        const auto status=c.runtime.Status();
        if(status!=c.last_log){c.last_log=status;const auto log="CustomPhone "+status+" target="+c.runtime.Target();if(c.core->log)c.core->log(c.core->user,ANOMALY_CORE_LOG_LEVEL_V1_INFO,StringView(log));}
        {std::scoped_lock lock(c.mutex);c.status=status;c.target=c.runtime.Target();}
    }catch(...){std::scoped_lock lock(c.mutex);c.status="runtime_exception";c.settings.enabled=false;}
}
AnomalyStatusV1 ANOMALY_CALL Stop(void* raw,std::uint32_t) noexcept {
    auto& c=*static_cast<Context*>(raw);c.running=false;
    try {
        const auto saved=c.saves.Flush();c.saves.Reset();
        if(c.window.id){c.windows->release_window(c.windows->user,c.window);c.window={};}
        if(c.cleanup.id){const auto result=c.lifecycle->unregister_stop_cleanup(c.lifecycle->user,c.cleanup);if(result.code)return result;c.cleanup={};}
        if(c.schema.id){c.config->unregister_schema(c.config->user,c.schema);c.schema={};}
        return saved?Ok():Error("Settings could not be saved");
    }catch(...){return Error("Phone plugin stop failed");}
}
void ANOMALY_CALL Unload(void* raw) noexcept {delete static_cast<Context*>(raw);}
void Body(Context& c,const AnomalyUiServiceV1* ui) {
    auto t=[&](const char* key,const char* fallback){return c.text.Text(key,fallback);};
    auto text=[&](const char* key,const char* fallback){const auto s=t(key,fallback);ui->text(ui->user,StringView(s));};
    std::scoped_lock lock(c.mutex);auto& s=c.settings;bool changed=false;
    text("intro","Replaces the local character's held phone when it appears");
    int enabled=s.enabled?1:0;if(ui->checkbox(ui->user,StringView(t("enabled","Replace held phone")),&enabled)){s.enabled=enabled!=0;changed=true;}
    ui->separator(ui->user);text("models","Phone model");
    for(const auto& m:c.models){
        auto label=c.text.Text(std::string("model.")+m.id,m.id);if(m.id==s.selected)label="[ "+label+" ]";
        if(ui->button(ui->user,StringView(label),-1,0)){s.selected=m.id;changed=true;}
    }
    if(c.models.empty())text("empty","No imported models were found in assets");
    ui->separator(ui->user);
    changed|=ui->slider_float(ui->user,StringView(t("brightness","Phone brightness")),&s.brightness,.1f,1.f)!=0;
    if(ui->button(ui->user,StringView(t("brightness.reset","Reset brightness to 42%")),0,0)){s.brightness=.42f;changed=true;}
    ui->separator(ui->user);text("transform","Grip adjustment (cm / degrees)");
    const char* keys[]={"position.x","position.y","position.z","rotation.pitch","rotation.yaw","rotation.roll"};
    const char* fallbacks[]={"Position X","Position Y","Position Z","Pitch","Yaw","Roll"};
    for(unsigned i=0;i<6;++i){auto* value=i<3?&s.offset[i]:&s.rotation[i-3];const float bound=i<3?30.f:180.f;changed|=ui->slider_float(ui->user,StringView(t(keys[i],fallbacks[i])),value,-bound,bound)!=0;}
    changed|=ui->slider_float(ui->user,StringView(t("scale","Size")),&s.scale,.1f,3.f)!=0;
    if(ui->button(ui->user,StringView(t("reset","Reset grip")),0,0)){std::fill_n(s.offset,3,0.f);std::fill_n(s.rotation,3,0.f);s.scale=1;changed=true;}
    ui->separator(ui->user);text("presets.title","Presets");
    constexpr auto input_end=offsetof(AnomalyUiServiceV1,input_text)+sizeof(decltype(AnomalyUiServiceV1::input_text));
    if(ui->struct_size>=input_end&&ui->input_text){
        changed|=ui->input_text(ui->user,StringView(t("presets.name","Preset name")),c.preset_name.data(),c.preset_name.size(),0)!=0;
        const std::string preset_name(c.preset_name.data());
        if(ui->button(ui->user,StringView(t("presets.save","Save / overwrite preset")),0,0)){
            if(!phone::ValidPresetName(preset_name)||s.selected.empty())c.preset_message="invalid";
            else if(phone::SavePreset(c.presets,SnapshotPreset(s,preset_name))){c.preset_message="saved";Save(c,s);}
            else c.preset_message="full";
        }
    }else text("presets.unsupported","Preset name input is unavailable in this Anomaly UI build");
    for(const auto& preset:c.presets){
        ui->text(ui->user,StringView(preset.name));
        const auto load=t("presets.load","Load ")+preset.name;
        if(ui->button(ui->user,StringView(load),0,0)){ApplyPreset(s,preset);c.preset_message="loaded";Save(c,s);}
        if(ui->same_line)ui->same_line(ui->user,0,4);
        const auto remove=t("presets.delete","Delete ")+preset.name;
        if(ui->button(ui->user,StringView(remove),0,0)){phone::DeletePreset(c.presets,preset.name);c.preset_message="deleted";Save(c,s);break;}
    }
    if(!c.preset_message.empty()){
        const auto message_key=std::string("presets.message.")+c.preset_message;const auto message=c.text.Text(message_key,c.preset_message);ui->text(ui->user,StringView(message));
    }
    if(changed)Save(c,s);
}
void ANOMALY_CALL Draw(void* raw,const AnomalyUiServiceV1* ui) noexcept {
    auto& c=*static_cast<Context*>(raw);if(!c.running.load()||!ui||ui->struct_size<offsetof(AnomalyUiServiceV1,separator)+sizeof(ui->separator)||!ui->text||!ui->button||!ui->checkbox||!ui->slider_float||!ui->separator)return;
    try {
        if(c.window.id){std::int32_t visible{};if(!c.windows->begin(c.windows->user,c.window,0,&visible).code){if(visible)Body(c,ui);c.windows->end(c.windows->user,c.window);}}
        else{const auto title=c.text.Text("window.title","Custom Phone");UiWindow window(ui,title);if(window)Body(c,ui);}
    }catch(...){}
}
}
ANOMALY_SDK_EXPORT AnomalyStatusV1 ANOMALY_CALL AnomalyPluginEntryV1(AnomalyPluginDescriptorV1* d) noexcept {
    if(!d||d->struct_size<sizeof(*d))return Error("Plugin descriptor is too small");
    *d={sizeof(*d),ANOMALY_PLUGIN_API_V1_MAJOR,ANOMALY_PLUGIN_API_V1_MINOR,StringView(kId),StringView("Custom Phone"),StringView("crow"),StringView("1.0.0"),Load,Start,Stop,Unload,Update,Draw,nullptr};return Ok();
}
