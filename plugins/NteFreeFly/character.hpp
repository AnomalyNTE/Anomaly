#pragma once
#include "engine.hpp"
#include "motion.hpp"
#include <optional>

namespace character_flight {
struct SavedState {
    Ref pawn,controller,movement,capsule;
    float gravity{},jump_rate{},jump_velocity{},root_scale{};
    Vector hold_root_speed{};
    int32_t jump_max_count{};
    uint8_t mode{},custom_mode{},collision{},close_input{},movement_tick{};
    bool root_motion_ignored{},accept_root_speed{},ignored_input{},inactive_capsule{};
    bool mode_changed{},jump_changed{},close_changed{},collision_changed{},stop_pending{},
        root_scale_changed{},root_ignore_changed{},jump_max_changed{},jump_velocity_changed{},root_speed_changed{};
};

template<class EngineType> class BasicCharacterAccess {
    Bound location_,move_,view_,get_collision_,set_collision_,get_close_,set_close_,get_jump_,set_jump_,
        mode_,ht_mode_,stop_,clear_forces_,stop_jump_,stop_sprint_,ignore_,driver_,get_tick_,set_root_speed_,consume_input_,get_input_direction_,set_input_direction_,set_capsule_collision_,get_capsule_collision_;
    int gravity_{-1},movement_mode_{-1},custom_mode_{-1},root_scale_{-1},jump_max_{-1},jump_velocity_{-1},hold_root_speed_{-1};
    BitField root_ignore_,accept_root_;
    std::array<int,5> motion_fields_{-1,-1,-1,-1,-1};
    Ref position_pawn_,position_root_;
    int root_slot_{-1},relative_location_{-1},attach_parent_{-1};
    int pending_input_{-1},last_input_{-1},game_input_direction_{-1};
    BitField actor_collision_;
    bool ready_{};
    Ref Child(Ref object,const char* name) {
        uintptr_t type{},pointer{};
        if (!engine.Read(object.address+engine.layout.object_class,type)) return {};
        const auto offset=engine.Field(type,name,8,"ObjectProperty");
        return offset>=0 && engine.Read(object.address+offset,pointer) ? engine.Reference(pointer) : Ref{};
    }
    template<class T> bool Set(Ref receiver,const Bound& binding,T value) {return engine.Call(receiver,binding,&value,sizeof(value));}
    template<class T> bool Write(Ref object,int offset,const T& value) {
        return offset>=0 && engine.Resolve(object.handle)==object && engine.core && engine.core->write_memory &&
            anomaly::sdk::Succeeded(engine.core->write_memory(engine.core->user,object.address+offset,
                {reinterpret_cast<const uint8_t*>(&value),sizeof(value)}));
    }
    bool ReadBool(Ref object,BitField field,bool& value) {
        uint8_t raw{};
        if (!field || !engine.Read(object.address+field.offset,raw)) return false;
        value=(raw&field.field_mask)!=0;return true;
    }
    bool WriteBool(Ref object,BitField field,bool value) {
        uint8_t raw{};
        if (!field || !engine.Read(object.address+field.offset,raw)) return false;
        const auto next=uint8_t((raw&~field.field_mask)|(value ? field.byte_mask : 0));
        return next==raw || Write(object,field.offset,next);
    }
    template<class T> bool Override(Ref object,int offset,const T& value,bool& dirty) {
        T current{};
        if (!engine.Read(object.address+offset,current)) return false;
        if (current==value) return true;
        if (!Write(object,offset,value)) return false;
        dirty=true;return true;
    }
    template<class T> bool RestoreProperty(Ref object,int offset,const T& value) {
        T current{};
        return engine.Read(object.address+offset,current) && (current==value || Write(object,offset,value));
    }
    bool RootMotion(SavedState& saved) {
        bool ignored{};
        if (!Override(saved.pawn,root_scale_,0.0f,saved.root_scale_changed) ||
            !ReadBool(saved.pawn,root_ignore_,ignored)) return false;
        if (!ignored) {
            if (!WriteBool(saved.pawn,root_ignore_,true)) return false;
            saved.root_ignore_changed=true;
        }
        return RootSpeed(saved);
    }
    bool SetRootSpeed(Ref movement,bool accept,const Vector& speed) {
        struct Parameters {uint8_t accept{},padding[7]{};Vector speed{};} parameters;
        static_assert(offsetof(Parameters,speed)==8 && sizeof(Parameters)==32);
        parameters.accept=accept;parameters.speed=speed;
        return engine.Call(movement,set_root_speed_,&parameters,sizeof(parameters));
    }
    bool RootSpeed(SavedState& saved) {
        bool accept{};Vector hold{};
        if (!ReadBool(saved.movement,accept_root_,accept) ||
            !engine.Read(saved.movement.address+hold_root_speed_,hold) || !Finite(hold)) return false;
        if (!accept && hold==Vector{}) return true;
        if (!SetRootSpeed(saved.movement,false,{})) return false;
        saved.root_speed_changed=true;return true;
    }
    bool MovementMode(Ref movement,uint8_t expected,uint8_t expected_custom) {
        const auto matches=[&] {
            uint8_t mode{},custom{};
            return engine.Read(movement.address+movement_mode_,mode) && engine.Read(movement.address+custom_mode_,custom) &&
                mode==expected && custom==expected_custom;
        };
        if (matches()) return true;
        const auto params=std::array<uint8_t,2>{expected,expected_custom};
        if (Set(movement,ht_mode_,params) && matches()) return true;
        return Set(movement,mode_,params) && matches();
    }
    bool Walking(SavedState& saved) {
        uint8_t mode{},custom{};
        if (!engine.Read(saved.movement.address+movement_mode_,mode) ||
            !engine.Read(saved.movement.address+custom_mode_,custom)) return false;
        if (mode==1 && custom==0) return true;
        saved.mode_changed=true;
        return MovementMode(saved.movement,1,0);
    }
    bool Quiesce(SavedState& saved,bool force=false) {
        saved.stop_pending=true;
        bool stop=force,clear=force;
        for (size_t i=0;i<motion_fields_.size();++i) {
            Vector value{};
            if (!engine.Read(saved.movement.address+motion_fields_[i],value) || !Finite(value)) return false;
            if (Length(value)>0.000001) (i<2 ? stop : clear)=true;
        }
        return (!stop || engine.Call(saved.movement,stop_,nullptr,0)) &&
            (!clear || engine.Call(saved.movement,clear_forces_,nullptr,0));
    }
    bool DrainInput(Ref pawn,bool include_agent=false) {
        Vector pending{},last{},consumed{},direction{},agent{};
        if (pending_input_<0 || last_input_<0 || game_input_direction_<0 || !engine.Read(pawn.address+pending_input_,pending) ||
            !engine.Read(pawn.address+last_input_,last) || !engine.Read(pawn.address+game_input_direction_,direction) ||
            !Finite(pending) || !Finite(last) || !Finite(direction)) return false;
        // Consume also moves pending input into LastControlInputVector, so a
        // second consumption is needed when the first one consumed a direction.
        if ((pending!=Vector{} || last!=Vector{}) &&
            (!engine.Call(pawn,consume_input_,consumed.data(),sizeof(consumed)) ||
             (pending!=Vector{} && !engine.Call(pawn,consume_input_,consumed.data(),sizeof(consumed))))) return false;
        // HT keeps an additional direction on both the actor and its character
        // agent. Its setter updates both; consuming Pawn input reaches neither.
        if (include_agent && (!engine.Call(pawn,get_input_direction_,agent.data(),sizeof(agent)) || !Finite(agent))) return false;
        if (direction==Vector{} && agent==Vector{}) return true;
        Vector zero{};
        return engine.Call(pawn,set_input_direction_,zero.data(),sizeof(zero));
    }
public:
    EngineType engine;
    Ref PlayerInput(Ref controller) {return Child(controller,"PlayerInput");}
    Ref Movement(Ref pawn) {return Child(pawn,"CharacterMovement");}
    Ref Capsule(Ref pawn) {return Child(pawn,"CapsuleComponent");}
    bool CanResume(Ref pawn) {
        uint8_t closed{};
        return engine.Call(pawn,get_close_,&closed,sizeof(closed)) && !closed;
    }
    bool Bind() {
        if (ready_) return true;
        const auto bind=[&](const char* pkg,const char* owner,const char* name,uint8_t count,uint16_t size,std::initializer_list<Param> fields) {
            return engine.Bind(pkg,owner,name,count,size,fields);
        };
        location_=bind("Engine","Actor","K2_GetActorLocation",1,24,{{"ReturnValue",0,24,"StructProperty"}});
        move_=bind("Engine","Actor","K2_SetActorLocation",5,298,{{"NewLocation",0,24,"StructProperty"},{"bSweep",24,1,"BoolProperty"},
            {"SweepHitResult",32,264,"StructProperty"},{"bTeleport",296,1,"BoolProperty"},{"ReturnValue",297,1,"BoolProperty"}});
        view_=bind("Engine","Controller","GetPlayerViewPoint",2,48,{{"Location",0,24,"StructProperty"},{"Rotation",24,24,"StructProperty"}});
        get_collision_=bind("Engine","Actor","GetActorEnableCollision",1,1,{{"ReturnValue",0,1,"BoolProperty"}});
        set_collision_=bind("Engine","Actor","SetActorEnableCollision",1,1,{{"bNewActorEnableCollision",0,1,"BoolProperty"}});
        get_close_=bind("HTGame","HTPlayerCharacter","GetCloseInputMoveLocation",1,1,{{"ReturnValue",0,1,"BoolProperty"}});
        set_close_=bind("HTGame","HTPlayerCharacter","SetCloseInputMoveLocation",1,1,{{"bIsClose",0,1,"BoolProperty"}});
        get_jump_=bind("HTGame","HTPlayerCharacter","GetCustomJumpZVelocityRate",1,4,{{"ReturnValue",0,4,"FloatProperty"}});
        set_jump_=bind("HTGame","HTPlayerCharacter","SetCustomJumpZVelocityRate",1,4,{{"InJumpZVelocityRate",0,4,"FloatProperty"}});
        mode_=bind("Engine","CharacterMovementComponent","SetMovementMode",2,2,{{"NewMovementMode",0,1,"EnumProperty"},{"NewCustomMode",1,1,"ByteProperty"}});
        ht_mode_=bind("HTGame","HTCharacterMovementComponent","HTSetMovementMode",2,2,{{"NewMovementMode",0,1,"EnumProperty"},{"NewCustomMode",1,1,"ByteProperty"}});
        stop_=bind("Engine","MovementComponent","StopMovementImmediately",0,0,{});
        clear_forces_=bind("Engine","CharacterMovementComponent","ClearAccumulatedForces",0,0,{});
        stop_jump_=bind("Engine","Character","StopJumping",0,0,{});
        stop_sprint_=bind("HTGame","HTPlayerCharacter","StopSprint",0,0,{});
        ignore_=bind("Engine","Controller","SetIgnoreMoveInput",1,1,{{"bNewMoveInput",0,1,"BoolProperty"}});
        driver_=bind("HTGame","HTPlayerController","BP_GetCurrentDriveVehicle",1,8,{{"ReturnValue",0,8,"ObjectProperty"}});
        get_tick_=bind("Engine","ActorComponent","IsComponentTickEnabled",1,1,{{"ReturnValue",0,1,"BoolProperty"}});
        set_root_speed_=bind("HTGame","HTPlayerCharacterMovementComponent","SetAcceptRootSpeed",2,32,
            {{"bNewValue",0,1,"BoolProperty"},{"NewHoldRootSpeed",8,24,"StructProperty"}});
        consume_input_=bind("Engine","Pawn","ConsumeMovementInputVector",1,24,{{"ReturnValue",0,24,"StructProperty"}});
        get_input_direction_=bind("HTGame","HTPlayerCharacter","GetLastInputMovementDirection",1,24,{{"ReturnValue",0,24,"StructProperty"}});
        set_input_direction_=bind("HTGame","HTPlayerCharacter","SetLastInputMovementDirection",1,24,{{"NewDirection",0,24,"StructProperty"}});
        set_capsule_collision_=bind("Engine","PrimitiveComponent","SetCollisionEnabled",1,1,{{"NewType",0,1,"EnumProperty"}});
        get_capsule_collision_=bind("Engine","PrimitiveComponent","GetCollisionEnabled",1,1,{{"ReturnValue",0,1,"EnumProperty"}});
        ready_=location_.function && move_.function && view_.function && get_collision_.function && set_collision_.function &&
            get_close_.function && set_close_.function && get_jump_.function && set_jump_.function && mode_.function &&
            ht_mode_.function && stop_.function && clear_forces_.function && stop_jump_.function && stop_sprint_.function && ignore_.function && driver_.function &&
            get_tick_.function && set_root_speed_.function && consume_input_.function && get_input_direction_.function && set_input_direction_.function &&
            set_capsule_collision_.function && get_capsule_collision_.function;
        return ready_;
    }
    bool Position(Ref pawn,Vector& value) {
        if (!(position_pawn_==pawn)) {
            position_pawn_=pawn;position_root_={};root_slot_=relative_location_=attach_parent_=-1;
            uintptr_t type{},root_type{};
            if (engine.Read(pawn.address+engine.layout.object_class,type)) {
                root_slot_=engine.Field(type,"RootComponent",8,"ObjectProperty");
                position_root_=Child(pawn,"RootComponent");
                if (engine.IsA(position_root_,"SceneComponent") && engine.Read(position_root_.address+engine.layout.object_class,root_type)) {
                    relative_location_=engine.Field(root_type,"RelativeLocation",24,"StructProperty");
                    attach_parent_=engine.Field(root_type,"AttachParent",8,"ObjectProperty");
                }
            }
        }
        uintptr_t root{},parent{};
        // An unattached root's RelativeLocation is its world location. Validate
        // both weak identities and the owning pointer even after a native move.
        if (root_slot_>=0 && relative_location_>=0 && attach_parent_>=0 &&
            engine.Resolve(pawn.handle)==pawn && engine.Resolve(position_root_.handle)==position_root_ &&
            engine.Read(pawn.address+root_slot_,root) && root==position_root_.address &&
            engine.Read(root+attach_parent_,parent) && parent==0 &&
            engine.Read(root+relative_location_,value) && Finite(value)) return true;
        return engine.Call(pawn,location_,value.data(),sizeof(value)) && Finite(value);
    }
    bool Camera(Ref controller,Vector& rotation) {
        struct View {Vector location,rotation;} view{};
        if (!engine.Call(controller,view_,&view,sizeof(view)) || !Finite(view.rotation)) return false;
        rotation=view.rotation;return true;
    }
    bool Driving(Ref controller) {
        uintptr_t vehicle{};
        return !engine.Call(controller,driver_,&vehicle,sizeof(vehicle)) || vehicle!=0;
    }
    bool Capture(Ref pawn,Ref controller,SavedState& saved) {
        if (!Bind() || !engine.IsA(pawn,"HTPlayerCharacter") || !engine.IsA(controller,"HTPlayerController")) return false;
        const auto movement=Movement(pawn);
        const auto capsule=Capsule(pawn);
        uintptr_t type{},pawn_type{};
        if (!engine.IsA(movement,"HTPlayerCharacterMovementComponent") || !engine.IsA(capsule,"CapsuleComponent") ||
            !engine.Read(movement.address+engine.layout.object_class,type) ||
            !engine.Read(pawn.address+engine.layout.object_class,pawn_type)) return false;
        gravity_=engine.Field(type,"GravityScale",4,"FloatProperty");
        movement_mode_=engine.Field(type,"MovementMode",1,"EnumProperty");
        custom_mode_=engine.Field(type,"CustomMovementMode",1,"ByteProperty");
        jump_velocity_=engine.Field(type,"JumpZVelocity",4,"FloatProperty");
        hold_root_speed_=engine.Field(type,"HoldRootSpeed",24,"StructProperty");
        root_scale_=engine.Field(pawn_type,"AnimRootMotionTranslationScale",4,"FloatProperty");
        jump_max_=engine.Field(pawn_type,"JumpMaxCount",4,"IntProperty");
        pending_input_=engine.Field(pawn_type,"ControlInputVector",24,"StructProperty");
        last_input_=engine.Field(pawn_type,"LastControlInputVector",24,"StructProperty");
        game_input_direction_=engine.Field(pawn_type,"LastInputMovementDirection",24,"StructProperty");
        root_ignore_=engine.Boolean(pawn_type,"bServerMoveIgnoreRootMotion");
        actor_collision_=engine.Boolean(pawn_type,"bActorEnableCollision");
        accept_root_=engine.Boolean(type,"bAcceptRootSpeed");
        constexpr std::array motion_names{"Velocity","Acceleration","PendingImpulseToApply","PendingForceToApply","PendingLaunchVelocity"};
        for (size_t i=0;i<motion_fields_.size();++i) motion_fields_[i]=engine.Field(type,motion_names[i],24,"StructProperty");
        saved={};saved.pawn=pawn;saved.controller=controller;saved.movement=movement;saved.capsule=capsule;
        return gravity_>=0 && movement_mode_>=0 && custom_mode_>=0 && root_scale_>=0 && jump_max_>=0 &&
            jump_velocity_>=0 && hold_root_speed_>=0 && pending_input_>=0 && last_input_>=0 && game_input_direction_>=0 && root_ignore_ && accept_root_ &&
            std::ranges::all_of(motion_fields_,[](int offset){return offset>=0;}) &&
            engine.Read(movement.address+gravity_,saved.gravity) && std::isfinite(saved.gravity) &&
            engine.Read(movement.address+movement_mode_,saved.mode) && saved.mode>0 && saved.mode<=6 &&
            engine.Read(movement.address+custom_mode_,saved.custom_mode) &&
            engine.Read(movement.address+jump_velocity_,saved.jump_velocity) && std::isfinite(saved.jump_velocity) &&
            engine.Read(movement.address+hold_root_speed_,saved.hold_root_speed) && Finite(saved.hold_root_speed) &&
            engine.Read(pawn.address+root_scale_,saved.root_scale) && std::isfinite(saved.root_scale) &&
            engine.Read(pawn.address+jump_max_,saved.jump_max_count) && saved.jump_max_count>=0 && saved.jump_max_count<=1000 &&
            ReadBool(pawn,root_ignore_,saved.root_motion_ignored) && ReadBool(movement,accept_root_,saved.accept_root_speed) &&
            engine.Call(pawn,get_collision_,&saved.collision,1) && engine.Call(pawn,get_close_,&saved.close_input,1) &&
            engine.Call(pawn,get_jump_,&saved.jump_rate,4) && std::isfinite(saved.jump_rate) &&
            engine.Call(movement,get_tick_,&saved.movement_tick,1);
    }
    bool Enter(SavedState& saved,bool noclip) {
        if (!Set(saved.controller,ignore_,uint8_t(1))) return false;
        saved.ignored_input=true;saved.stop_pending=true;
        if (!Set(saved.pawn,set_close_,uint8_t(1))) return false;
        saved.close_changed=true;
        if (!Set(saved.pawn,set_jump_,0.0f)) return false;
        saved.jump_changed=true;
        // The native jump-rate setter may also update the velocity property.
        saved.jump_velocity_changed=true;
        return engine.Call(saved.pawn,stop_jump_,nullptr,0) && engine.Call(saved.pawn,stop_sprint_,nullptr,0) && RootMotion(saved) && Override(saved.pawn,jump_max_,int32_t(0),saved.jump_max_changed) &&
            Override(saved.movement,jump_velocity_,0.0f,saved.jump_velocity_changed) &&
            Walking(saved) && Quiesce(saved,true) && DrainInput(saved.pawn,true) && Collision(saved,noclip);
    }
    bool Collision(SavedState& saved,bool noclip) {
        uint8_t current{};const auto expected=uint8_t(noclip ? 0 : saved.collision);
        bool collision{};
        if (actor_collision_ && ReadBool(saved.pawn,actor_collision_,collision)) current=collision;
        else if (!engine.Call(saved.pawn,get_collision_,&current,1)) return false;
        if (current==expected) return true;
        if (!Set(saved.pawn,set_collision_,expected)) return false;
        saved.collision_changed=true;return true;
    }
    bool Maintain(SavedState& saved,bool noclip) {
        if (!(engine.Resolve(saved.movement.handle)==saved.movement) || !(Movement(saved.pawn)==saved.movement)) return false;
        return RootMotion(saved) && Override(saved.pawn,jump_max_,int32_t(0),saved.jump_max_changed) &&
            Override(saved.movement,jump_velocity_,0.0f,saved.jump_velocity_changed) &&
            Walking(saved) && Quiesce(saved) && DrainInput(saved.pawn) && Collision(saved,noclip);
    }
    bool Move(Ref pawn,const Vector& target,bool noclip,Vector& actual) {
        struct Parameters {Vector target;uint8_t sweep{},pad[7]{};std::array<uint8_t,264> hit{};uint8_t teleport{1},result{};} params;
        static_assert(offsetof(Parameters,result)==297);
        params.target=target;params.sweep=!noclip;
        return engine.Call(pawn,move_,&params,sizeof(params)) && Position(pawn,actual);
    }
    bool Restore(SavedState& saved) {
        bool ok=true;
        const bool pawn=bool(engine.Resolve(saved.pawn.handle));
        const bool movement=bool(engine.Resolve(saved.movement.handle));
        const auto restore=[&](bool& dirty,auto&& operation) {
            if (dirty) {if (operation()) dirty=false;else ok=false;}
        };
        if (movement) {
            restore(saved.root_speed_changed,[&]{return SetRootSpeed(saved.movement,saved.accept_root_speed,saved.hold_root_speed);});
            restore(saved.mode_changed,[&]{
                const auto mode=uint8_t(saved.mode==3 ? 1 : saved.mode);
                return MovementMode(saved.movement,mode,saved.custom_mode);
            });
        }
        if (pawn) {
            restore(saved.jump_changed,[&]{return Set(saved.pawn,set_jump_,saved.jump_rate);});
            restore(saved.close_changed,[&]{return Set(saved.pawn,set_close_,saved.close_input);});
        }
        // Keep the Actor flag at its original value so a later party activation
        // can enable this capsule normally. Retired capsules themselves stay off.
        if (pawn) restore(saved.collision_changed,[&]{return Set(saved.pawn,set_collision_,saved.collision);});
        if (saved.inactive_capsule && engine.Resolve(saved.capsule.handle)==saved.capsule) {
            // The native setter compares effective collision (including the
            // Actor gate), so calling it before restoring the Actor can no-op.
            uint8_t actual=0xFF;
            const bool disabled=Set(saved.capsule,set_capsule_collision_,uint8_t(0)) &&
                engine.Call(saved.capsule,get_capsule_collision_,&actual,1) && actual==0;
            if (!disabled) {
                ok=false;
                // Keep the old body non-solid until the native operation can
                // be retried; remember to restore the original Actor gate too.
                if (pawn && saved.collision) {
                    saved.collision_changed=true;
                    static_cast<void>(Set(saved.pawn,set_collision_,uint8_t(0)));
                }
            }
        }
        const bool native_pending=(movement && (saved.mode_changed || saved.root_speed_changed)) ||
            (pawn && (saved.jump_changed || saved.close_changed || saved.collision_changed));
        const auto restore_property=[&](bool& dirty,auto&& operation) {
            if (dirty) {
                if (!operation()) ok=false;
                else if (!native_pending) dirty=false;
            }
        };
        if (pawn) {
            restore_property(saved.root_scale_changed,[&]{return RestoreProperty(saved.pawn,root_scale_,saved.root_scale);});
            restore_property(saved.root_ignore_changed,[&]{return WriteBool(saved.pawn,root_ignore_,saved.root_motion_ignored);});
            restore_property(saved.jump_max_changed,[&]{return RestoreProperty(saved.pawn,jump_max_,saved.jump_max_count);});
        }
        if (movement) {
            // Restore this after native jump-rate and movement-mode setters.
            restore_property(saved.jump_velocity_changed,[&]{return RestoreProperty(saved.movement,jump_velocity_,saved.jump_velocity);});
        }
        if (pawn && !DrainInput(saved.pawn,true)) ok=false;
        // Native root-speed, mode, collision and jump setters may add motion.
        // Stop only after those setters, and before returning movement input.
        if (movement && saved.stop_pending) {
            const bool stopped=engine.Call(saved.movement,stop_,nullptr,0) && engine.Call(saved.movement,clear_forces_,nullptr,0);
            if (!stopped) ok=false;
            if (ok) saved.stop_pending=false;
        }
        if (saved.ignored_input && (ok || !engine.Resolve(saved.controller.handle))) {
            if (!engine.Resolve(saved.controller.handle) || Set(saved.controller,ignore_,uint8_t(0))) saved.ignored_input=false;
            else ok=false;
        }
        return ok;
    }
};
using CharacterAccess=BasicCharacterAccess<Engine>;

template<class Access> class FlightState {
    Access& access_;
    std::optional<SavedState> saved_;
    bool active_{},enabled_{},handover_{};
public:
    explicit FlightState(Access& access):access_(access){}
    bool Active() const {return active_;}
    bool Enabled() const {return enabled_;}
    bool HandoverPending() const {return handover_;}
    void Enable() {enabled_=true;}
    bool Owned() const {return saved_.has_value();}
    const SavedState* Saved() const {return saved_ ? &*saved_ : nullptr;}
    void RetirePawn() {if (saved_) saved_->inactive_capsule=true;}
    bool Begin(Ref pawn,Ref controller,bool noclip) {
        if (saved_) return false;
        SavedState state;
        if (!access_.Capture(pawn,controller,state)) return false;
        saved_=state;
        if (!access_.Enter(*saved_,noclip)) {End();return false;}
        active_=enabled_=true;handover_=false;return true;
    }
    bool Tick(bool noclip) {return active_ && access_.Maintain(*saved_,noclip);}
    bool Suspend() {
        if (enabled_ && saved_) handover_=true;
        active_=false;
        if (!saved_) return true;
        if (!access_.Restore(*saved_)) return false;
        saved_.reset();return true;
    }
    bool End() {enabled_=handover_=false;return Suspend();}
};
} // namespace character_flight
