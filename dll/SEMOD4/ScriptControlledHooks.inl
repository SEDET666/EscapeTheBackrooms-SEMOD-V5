namespace {
struct ControlledHookInvocation {
    std::string owner;const SDK::UObject* context=nullptr;SDK::UFunction* function=nullptr;void* params=nullptr;void* result=nullptr;
    bool post=false;std::uint32_t limit=16,used=0;bool returnWritten=false,failed=false;
};
bool ControlledInitializeReturn(ControlledHookInvocation& call){
    if(call.returnWritten)return true;
    unsigned guard=0;
    for(auto* field=call.function->ChildProperties;field && ++guard<=128;field=field->Next){
        auto* p=static_cast<SDK::FProperty*>(field);if(!(p->PropertyFlags&kReturnParmFlag))continue;
        const auto type=PropertyTypeName(p);
        if(p->ArrayDim!=1 || p->Offset<0 || p->ElementSize<=0 ||
           static_cast<std::int64_t>(p->Offset)+p->ElementSize>call.function->Size ||
           (type!="BoolProperty" && type!="ByteProperty" && type!="FloatProperty" && type!="IntProperty"))return false;
        if(type=="BoolProperty"){
            auto* b=static_cast<SDK::FBoolProperty*>(p);
            if(b->ByteOffset>=p->ElementSize || !b->FieldMask)return false;
        }
        auto* destination=call.result?static_cast<std::uint8_t*>(call.result):
            call.params?static_cast<std::uint8_t*>(call.params)+p->Offset:nullptr;
        if(!destination)return false;
        InvokeMarshalArena arena;
        if(!WriteInvokeValue(p,destination,type=="BoolProperty"?"false":"0",&arena,0))return false;
    }
    return guard<=128;
}
std::string ControlledHookOperationUnsafe(void* context,const std::string& request){
    auto& call=*static_cast<ControlledHookInvocation*>(context);
    if(call.failed)return ResourceReply(Fail("controlled_hook_already_failed"));
    if(++call.used>call.limit){call.failed=true;return ResourceReply(Fail("controlled_hook_operation_budget"));}
    try{
        const auto op=ExtractJsonString(request,"operation");
        if(op=="batch"){
            const auto rows=SplitJsonArrayRaw(ExtractJsonRawValue(ExtractJsonRawValue(request,"arguments"),"operations"),65);
            if(rows.empty() || rows.size()>64 || call.used+rows.size()>call.limit){call.failed=true;return ResourceReply(Fail("controlled_hook_batch_budget"));}
            std::string output="\"results\":[";bool first=true;
            for(auto& row:rows){
            if(!ScriptHookProgram::WithinNativeBudget()){call.failed=true;return ResourceReply(Fail("controlled_hook_batch_time_budget"));}
                if(ExtractJsonString(row,"operation")=="batch"){call.failed=true;return ResourceReply(Fail("controlled_hook_nested_batch_forbidden"));}
                ++call.used;auto result=RuntimeResourceOperation(call.owner,row,true);
                if(!result.ok){call.failed=true;return ResourceReply(result);}
                if(!first)output+=',';first=false;output+=result.dataJson;
            }
            return ResourceReply(Ok(output+"]"));
        }
        if(op=="parameter.lease"){
            if(!call.params)return ResourceReply(Fail("hook_parameter_frame_missing"));
            const auto args=ExtractJsonRawValue(request,"arguments"),name=ExtractJsonString(args,"name");
            unsigned guard=0;for(auto* f=call.function->ChildProperties;f && ++guard<=128;f=f->Next){
                auto* p=static_cast<SDK::FProperty*>(f);if(p->Name.ToString()!=name)continue;
                if(!(p->PropertyFlags&kParmFlag) || p->ArrayDim!=1 || p->Offset<0 || p->ElementSize!=sizeof(void*) || p->Offset+p->ElementSize>call.function->Size || PropertyTypeName(p)!="ObjectProperty")return ResourceReply(Fail("hook_object_parameter_invalid"));
                auto* value=*reinterpret_cast<SDK::UObject**>(static_cast<unsigned char*>(call.params)+p->Offset);
                if(!value)return ResourceReply(Ok("\"lease\":null"));
                auto* actor=ResourceActor(value);
                if(!actor || !world::IsLiveActorInWorld(actor,world::CurrentGameWorld(),SDK::AActor::StaticClass()))return ResourceReply(Fail("hook_parameter_world_invalid"));
                // Only objects already enrolled on the cold Worker path are
                // returned; hot callbacks cannot allocate arbitrary capabilities.
                for(auto& [_,borrowed]:gScriptResources)if(borrowed.owner==call.owner && ResourceWeak(borrowed.object)==value)
                    return ResourceReply(Ok("\"lease\":"+ResourceLeaseJson(borrowed)));
                return ResourceReply(Ok("\"lease\":null"));
            }return ResourceReply(Fail("hook_object_parameter_missing"));
        }
        if(op=="movement.ack_current"){
            // The only networking operation in this lane. No script supplied
            // timestamp or arbitrary RPC; derive it from this exact correction.
            if(call.post || !call.params)return ResourceReply(Fail("hook_correction_frame_required"));
            const auto full=call.function->GetFullName();
            static const std::unordered_set<std::string> corrections={
                "Function Engine.Character.ClientAdjustPosition",
                "Function Engine.Character.ClientVeryShortAdjustPosition",
                "Function Engine.Character.ClientAdjustRootMotionPosition",
                "Function Engine.Character.ClientAdjustRootMotionSourcePosition"};
            auto* target=ResourceLease(call.owner,ResourceId(ExtractJsonRawValue(request,"target")));
            if(!target || !corrections.contains(full))return ResourceReply(Fail("hook_correction_target_invalid"));
            auto* object=ResourceWeak(target->object);
            if(!object || object!=call.context || !object->IsA(SDK::ACharacter::StaticClass()))return ResourceReply(Fail("hook_character_required"));
            auto* character=static_cast<SDK::ACharacter*>(object);
            if(character->IsLocallyControlled())return ResourceReply(Fail("hook_remote_character_required"));
            SDK::FProperty* p=nullptr;unsigned guard=0;
            for(auto* f=call.function->ChildProperties;f && ++guard<=128;f=f->Next){auto* candidate=static_cast<SDK::FProperty*>(f);
                auto name=candidate->Name.ToString();if(name=="TimeStamp" || name=="timestamp"){p=candidate;break;}}
            if(!p || PropertyTypeName(p)!="FloatProperty" || p->ArrayDim!=1 || p->Offset<0 || p->Offset+4>call.function->Size)return ResourceReply(Fail("hook_correction_timestamp_invalid"));
            float timestamp=0;std::memcpy(&timestamp,static_cast<unsigned char*>(call.params)+p->Offset,4);
            if(!std::isfinite(timestamp))return ResourceReply(Fail("hook_correction_timestamp_nonfinite"));
            ++gScriptRuntimeCallDepth;struct AckGuard{~AckGuard(){--gScriptRuntimeCallDepth;}}guardDepth;character->ClientAckGoodMove(timestamp);return ResourceReply(Ok());
        }
        if(op=="parameter.write"){
            if(call.post)return ResourceReply(Fail("hook_post_cannot_change_completed_input"));
            const auto args=ExtractJsonRawValue(request,"arguments"),name=ExtractJsonString(args,"name"),value=ExtractJsonRawValue(args,"value");
            if(name.empty() || value.empty() || value.size()>256)return ResourceReply(Fail("hook_parameter_value_invalid"));
            SDK::FProperty* parameter=nullptr;unsigned guard=0;
            for(auto* field=call.function->ChildProperties;field && ++guard<=128;field=field->Next){
                auto* p=static_cast<SDK::FProperty*>(field);if((p->PropertyFlags&kParmFlag) && p->Name.ToString()==name){parameter=p;break;}
            }
            if(!parameter || parameter->ArrayDim!=1 || parameter->Offset<0 || parameter->ElementSize<=0 ||
               static_cast<std::int64_t>(parameter->Offset)+parameter->ElementSize>call.function->Size)return ResourceReply(Fail("hook_parameter_identity_invalid"));
            auto type=PropertyTypeName(parameter);
            if(type!="BoolProperty" && type!="ByteProperty" && type!="FloatProperty" && type!="IntProperty")return ResourceReply(Fail("hook_parameter_type_not_allowed"));
            if(type=="BoolProperty"){
                auto* b=static_cast<SDK::FBoolProperty*>(parameter);
                if(b->ByteOffset>=parameter->ElementSize || !b->FieldMask)return ResourceReply(Fail("hook_parameter_bool_layout_invalid"));
            }
            void* destination=nullptr;
            if((parameter->PropertyFlags&kReturnParmFlag) && call.result)destination=call.result;
            else if(call.params)destination=static_cast<unsigned char*>(call.params)+parameter->Offset;
            if(!destination)return ResourceReply(Fail("hook_parameter_frame_unavailable"));
            InvokeMarshalArena arena;
            if(!WriteInvokeValue(parameter,static_cast<std::uint8_t*>(destination),value,&arena,0))return ResourceReply(Fail("hook_parameter_value_invalid"));
            if(parameter->PropertyFlags&kReturnParmFlag)call.returnWritten=true;
            return ResourceReply(Ok());
        }
        auto result=RuntimeResourceOperation(call.owner,request,true);
        if(!result.ok && result.error=="resource_native_access_fault")call.failed=true;
        return ResourceReply(result);
    }catch(const std::exception& e){return ResourceReply(Fail(e.what()));}catch(...){return ResourceReply(Fail("controlled_hook_operation_failed"));}
}
void ControlledHookOperationCpp(void* context,const std::string& request,std::string* response){*response=ControlledHookOperationUnsafe(context,request);}
bool ControlledHookOperationProtected(void* context,const std::string& request,std::string* response){
    const auto depth=gScriptRuntimeCallDepth;
    __try{ControlledHookOperationCpp(context,request,response);return true;}
    __except((GetExceptionCode()==EXCEPTION_ACCESS_VIOLATION || GetExceptionCode()==EXCEPTION_IN_PAGE_ERROR)?EXCEPTION_EXECUTE_HANDLER:EXCEPTION_CONTINUE_SEARCH){gScriptRuntimeCallDepth=depth;return false;}
}
std::string ControlledHookOperation(void* context,const std::string& request){
    std::string response;if(ControlledHookOperationProtected(context,request,&response))return response;
    static_cast<ControlledHookInvocation*>(context)->failed=true;return ResourceReply(Fail("controlled_hook_native_access_fault"));
}

}
