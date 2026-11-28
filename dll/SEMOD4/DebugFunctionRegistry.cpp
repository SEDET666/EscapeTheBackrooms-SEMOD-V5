#include "DebugFunctionRegistry.h"
#include "NativeCallStatus.h"

#include "Console.h"
#include "FunctionHook.h"
#include "Protocol.h"
#include "WorldResolver.h"
#include "RuntimeResourceCatalog.h"
#include "NativeInvoker.h"
#include "ScriptHookProgram.h"
#include "GameThreadDispatcher.h"

#include "CoreUObject_classes.hpp"
#include "CoreUObject_structs.hpp"
#include "Engine_classes.hpp"

#include <Windows.h>
#include <bcrypt.h>
#include <stdexcept>
#include "AssetRegistry_classes.hpp"
#include "PhysicsCore_classes.hpp"

#include <algorithm>
#include <cerrno>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <array>
#include <atomic>
#include <cstdint>
#include <chrono>
#include <deque>
#include <limits>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "WeakObjectReference.h"
#include "ReflectedStructFields.h"
#include "OwnedInvokeBuffers.h"
#include "InterfaceReference.h"
#include "NativeStructOps427.h"
#include "KismetDisassembler427.h"

namespace semod {
namespace {

struct NameKey final {
    std::int32_t comparisonIndex = -1;
    std::uint32_t number = 0;
};

struct BlockRule final {
    std::uint64_t id = 0;
    std::int32_t classIndex = -1;
    std::int32_t functionIndex = -1;
    std::string className;
    std::string classFullName;
    std::string functionName;
    std::string functionFullName;
    std::atomic<std::uint64_t>* blockCount = nullptr;
};

struct CompiledRule final {
    std::uintptr_t functionAddress = 0;
    NameKey functionName;
    NameKey functionOwnerName;
    NameKey targetClassName;
    NameKey targetClassOuterName;
    std::uint64_t id = 0;
    std::atomic<std::uint64_t>* blockCount = nullptr;
};

struct BlockSnapshot final {
    std::vector<CompiledRule> rules;
    bool recording = false;
    std::uint64_t recordGeneration = 1;
};

struct ScriptHookRule final {
    std::uint64_t id = 0;
    std::string ownerToken;
    std::int32_t classIndex = -1;
    std::int32_t functionIndex = -1;
    std::string className;
    std::string classFullName;
    std::string functionName;
    std::string functionFullName;
    bool observe = false;
    bool controlled=false,post=false;
    std::string objectLease;
    std::uint32_t operations=16,budgetUs=1000;
    std::shared_ptr<std::atomic<bool>> blockState;
    std::shared_ptr<ScriptHookProgram> callback;
};

struct CompiledScriptHook final {
    std::uintptr_t functionAddress = 0;
    NameKey functionName;
    NameKey functionOwnerName;
    NameKey targetClassName;
    NameKey targetClassOuterName;
    std::uint64_t id = 0;
    std::string ownerToken;
    bool observe = false;
    bool controlled=false,post=false;
    std::string objectLease;
    std::uint32_t operations=16,budgetUs=1000;
    std::shared_ptr<std::atomic<bool>> blockState;
    std::shared_ptr<ScriptHookProgram> callback;
};

struct ScriptHookSnapshot final {
    std::vector<CompiledScriptHook> rules;
};

struct ScriptHookEvent final {
    std::uint64_t sequence = 0;
    std::uint64_t hookId = 0;
    std::string ownerToken;
    std::string contextFullName;
    std::int32_t contextObjectIndex = -1;
    std::string contextClassName;
    std::string contextClassFullName;
    std::int32_t contextClassIndex = -1;
    std::string functionFullName;
    std::string paramsJson;
};

constexpr std::size_t kRecordCapacity = 8192;
constexpr std::size_t kRecordProbeLimit = 24;
static_assert((kRecordCapacity & (kRecordCapacity - 1)) == 0,
    "record table capacity must be a power of two");

struct RecordSlot final {
    // 0 = never initialized; even = writer owns slot for generation state>>1;
    // odd = fully published for generation state>>1. Metadata is immutable
    // while a slot is in READY state.
    std::atomic<std::uint64_t> state{0};
    std::uintptr_t functionAddress = 0;
    std::int32_t functionIndex = -1;
    NameKey functionName;
    NameKey ownerName;
    NameKey contextClassName;
    bool contextIsActor = false;
    std::uint32_t functionFlags = 0;
    std::uint64_t sequence = 0;
};

std::mutex gRuleMutex;
std::vector<BlockRule> gRules;
std::vector<std::unique_ptr<std::atomic<std::uint64_t>>> gBlockCounterHistory;
std::vector<std::unique_ptr<BlockSnapshot>> gSnapshotHistory;
std::atomic<const BlockSnapshot*> gPublishedSnapshot{nullptr};
std::atomic<std::size_t> gPublishedRuleCount{0};
std::atomic<std::uint64_t> gNextRuleId{1};
bool gRecordingEnabled = false;
std::uint64_t gRecordGeneration = 1;
std::array<RecordSlot, kRecordCapacity> gRecordSlots{};
std::atomic<std::uint64_t> gRecordSequence{0};
std::atomic<std::uint64_t> gRecordDropped{0};

std::vector<ScriptHookRule> gScriptHooks;
std::atomic<std::shared_ptr<const ScriptHookSnapshot>> gPublishedScriptHookSnapshot{};
std::atomic<bool> gHasScriptHooks{false};
std::atomic<std::uint64_t> gNextScriptHookId{1};
std::atomic<std::uint64_t> gScriptHookSequence{1};
std::mutex gScriptHookEventMutex;
std::deque<ScriptHookEvent> gScriptHookEvents;
constexpr std::size_t kScriptHookEventCapacity = 2048;
// Owner-token tombstones make Stop/Error teardown race-safe: once an owner has
// been cleared, a late RegisterHook request carrying that same token is never
// allowed to create an orphan hook. Tokens are UUID-like and single-use.
std::unordered_set<std::string> gCancelledScriptHookOwners;
std::deque<std::string> gCancelledScriptHookOwnerOrder;
constexpr std::size_t kCancelledScriptHookOwnerCapacity = 4096;

struct RecordMetadata final {
    std::string functionName;
    std::string ownerName;
    std::string contextClassName;
};
std::unordered_map<std::uint64_t, RecordMetadata> gRecordMetadataCache;

GameTaskResult Ok(const std::string& extra = {}) {
    std::ostringstream out;
    out << "{\"implemented\":true,\"native\":true";
    if (!extra.empty()) out << ',' << extra;
    out << '}';
    return {true, out.str(), {}};
}

GameTaskResult Fail(const std::string& error) {
    return {false, {}, error};
}

NameKey ToNameKey(const SDK::FName& name) noexcept {
    return {name.ComparisonIndex, name.Number};
}

bool NameKeyEquals(const SDK::FName& name, const NameKey& key) noexcept {
    return name.ComparisonIndex == key.comparisonIndex &&
           name.Number == key.number;
}

NameKey OuterNameKey(const SDK::UObject* object) noexcept;
bool SameOuterName(const SDK::UObject* object, const NameKey& key) noexcept;
SDK::UClass* ClassByIndex(std::int32_t index) noexcept;
SDK::UFunction* FunctionByIndex(std::int32_t index) noexcept;
bool MatchesFullName(const SDK::UObject* object, const std::string& fullName);
bool FunctionBelongsToClassHierarchy(
    SDK::UClass* targetClass, SDK::UFunction* targetFunction) noexcept;
SDK::UClass* FindLoadedClassByQuery(std::string query) noexcept;
SDK::UFunction* FindFunctionInClassHierarchyByFullName(
    SDK::UClass* targetClass, const std::string& functionFullName) noexcept;
SDK::UFunction* FindFunctionInClassHierarchyByName(
    SDK::UClass* targetClass, const std::string& functionName) noexcept;

void PublishScriptHookSnapshotLocked() {
    auto snapshot = std::make_unique<ScriptHookSnapshot>();
    snapshot->rules.reserve(gScriptHooks.size());
    for (ScriptHookRule& rule : gScriptHooks) {
        // GObjects indices are cache hints only. Travel/reinstancing can reuse
        // both class and UFunction slots while the .secmd hook is still alive.
        // Snapshot publication is a cold-path operation under gRuleMutex, so
        // recover identities here from stable FullName/name without adding any
        // work to ProcessEvent / ProcessInternal.
        SDK::UClass* targetClass = ClassByIndex(rule.classIndex);
        if (!targetClass ||
            (!rule.classFullName.empty() && !MatchesFullName(targetClass, rule.classFullName))) {
            targetClass = FindLoadedClassByQuery(
                !rule.classFullName.empty() ? rule.classFullName : rule.className);
        }
        if (!targetClass) continue;

        SDK::UFunction* function = FunctionByIndex(rule.functionIndex);
        const bool indexedFunctionValid = function &&
            FunctionBelongsToClassHierarchy(targetClass, function) &&
            (rule.functionFullName.empty() || MatchesFullName(function, rule.functionFullName));
        if (!indexedFunctionValid) {
            function = !rule.functionFullName.empty()
                ? FindFunctionInClassHierarchyByFullName(targetClass, rule.functionFullName)
                : FindFunctionInClassHierarchyByName(targetClass, rule.functionName);
        }
        if (!function || !function->Outer) continue;

        // Refresh cache identities so subsequent republishes usually remain O(1).
        rule.classIndex = targetClass->Index;
        rule.className = targetClass->GetName();
        rule.classFullName = targetClass->GetFullName();
        rule.functionIndex = function->Index;
        rule.functionName = function->GetName();
        rule.functionFullName = function->GetFullName();

        CompiledScriptHook compiled{};
        compiled.functionAddress = reinterpret_cast<std::uintptr_t>(function);
        compiled.functionName = ToNameKey(function->Name);
        compiled.functionOwnerName = ToNameKey(function->Outer->Name);
        compiled.targetClassName = ToNameKey(targetClass->Name);
        compiled.targetClassOuterName = OuterNameKey(targetClass);
        compiled.id = rule.id;
        compiled.ownerToken = rule.ownerToken;
        compiled.observe = rule.observe;compiled.controlled=rule.controlled;compiled.post=rule.post;
        compiled.objectLease=rule.objectLease;compiled.operations=rule.operations;compiled.budgetUs=rule.budgetUs;
        compiled.blockState = rule.blockState;
        compiled.callback = rule.callback;
        snapshot->rules.push_back(compiled);
    }
    std::sort(snapshot->rules.begin(), snapshot->rules.end(),
        [](const CompiledScriptHook& a, const CompiledScriptHook& b) {
            if (a.functionAddress != b.functionAddress) return a.functionAddress < b.functionAddress;
            return a.id < b.id;
        });
    std::shared_ptr<const ScriptHookSnapshot> published = std::move(snapshot);
    gPublishedScriptHookSnapshot.store(
        published, std::memory_order_release);
    gHasScriptHooks.store(
        published && !published->rules.empty(), std::memory_order_release);
}

bool HasTypeFlag(const SDK::UObject* object, SDK::EClassCastFlags flag) noexcept {
    if (!object || !object->Class) return false;
    return (object->Class->CastFlags & flag);
}

SDK::UObject* ObjectByIndex(std::int32_t index) noexcept {
    if (!SDK::UObject::GObjects || index < 0 ||
        index >= SDK::UObject::GObjects->Num()) {
        return nullptr;
    }
    return SDK::UObject::GObjects->GetByIndex(index);
}

SDK::UClass* ClassByIndex(std::int32_t index) noexcept {
    SDK::UObject* object = ObjectByIndex(index);
    if (!HasTypeFlag(object, SDK::EClassCastFlags::Class)) return nullptr;
    return static_cast<SDK::UClass*>(object);
}

SDK::FUObjectItem* ObjectItemByIndex(std::int32_t index) noexcept {
    if (!SDK::UObject::GObjects || index < 0 || index >= SDK::UObject::GObjects->Num()) return nullptr;
    auto* array = SDK::UObject::GObjects.GetTypedPtr();
    const auto chunk = index / SDK::TUObjectArray::ElementsPerChunk;
    if (!array || chunk >= array->NumChunks) return nullptr;
    auto** chunks = array->GetDecrytedObjPtr();
    if (!chunks || !chunks[chunk]) return nullptr;
    return &chunks[chunk][index % SDK::TUObjectArray::ElementsPerChunk];
}

SDK::UFunction* FunctionByIndex(std::int32_t index) noexcept {
    SDK::UObject* object = ObjectByIndex(index);
    if (!HasTypeFlag(object, SDK::EClassCastFlags::Function)) return nullptr;
    return static_cast<SDK::UFunction*>(object);
}

bool EndsWith(const std::string& value, const char* suffix) {
    if (!suffix) return false;
    const std::size_t length = std::char_traits<char>::length(suffix);
    return value.size() >= length &&
        value.compare(value.size() - length, length, suffix) == 0;
}

const char* ClassSource(const std::string& name, const std::string& fullName) {
    if (fullName.find("/Game/") != std::string::npos || EndsWith(name, "_C")) {
        return "blueprint";
    }
    return "cpp";
}

bool MatchesFullName(const SDK::UObject* object, const std::string& fullName) {
    if(!object || fullName.empty())return false;
    if(object->GetFullName()==fullName)return true;
    // Saved scripts from earlier releases contain Dumper's short package names.
    if(fullName.find('/')!=std::string::npos || !object->Class)return false;
    std::string legacy;
    for(auto* outer=object->Outer;outer;outer=outer->Outer)legacy=outer->GetName()+"."+legacy;
    return object->Class->GetName()+" "+legacy+object->GetName()==fullName;
}

SDK::UClass* ResolveRequestClass(
    std::int32_t classIndex,
    const std::string& classFullName) noexcept {
    SDK::UClass* targetClass = ClassByIndex(classIndex);
    // GObjects indices are cache hints only. If the slot was reused after map
    // travel/reload, prefer the stable reflected full name instead of forcing
    // the user to refresh the developer scan before every command.
    if (!classFullName.empty() &&
        (!targetClass || !MatchesFullName(targetClass, classFullName))) {
        targetClass = SDK::UObject::FindObject<SDK::UClass>(
            classFullName, SDK::EClassCastFlags::Class);
    }
    return targetClass;
}

bool SuperClassMatch(const SDK::UClass* candidate, const SDK::UClass* target) noexcept {
    std::size_t guard=0;
    for (auto* type=static_cast<const SDK::UStruct*>(candidate); type && guard++<4096; type=type->Super)
        if(type==target)return true;
    return false;
}

SDK::UClass* InterfaceRoot() {
    static SDK::UClass* root=nullptr;static std::int32_t index=-1;
    if(!root || ClassByIndex(index)!=root){root=SDK::UObject::FindClass("Class CoreUObject.Interface");index=root?root->Index:-1;}
    return root;
}

template<class Matches> bool ValidatedInterface(const SDK::UClass* type, Matches matches) {
    if(!type || ClassByIndex(type->Index)!=type || type->Size<=0)return false;
    const auto read=[](std::uintptr_t address,void* buffer,std::size_t size){SIZE_T bytes=0;
        return ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(address),buffer,size,&bytes) && bytes==size;};
    reflection::ImplementedInterface found;
    return reflection::FindInterfaceImplementation(reinterpret_cast<std::uintptr_t>(type),
        sizeof(SDK::UStruct),sizeof(SDK::UClass),read,[&](const auto& entry){
            SDK::UObject header{};
            if(!entry.type || !read(entry.type,&header,sizeof(header)))return false;
            auto* interfaceClass=ClassByIndex(header.Index);
            if(reinterpret_cast<std::uintptr_t>(interfaceClass)!=entry.type ||
               !SuperClassMatch(interfaceClass,InterfaceRoot()))return false;
            return entry.offset>=0 && entry.offset<type->Size && (entry.blueprint ||
                (entry.offset>0 && entry.offset+static_cast<std::int64_t>(sizeof(void*))<=type->Size));
        },matches,&found);
}

bool ClassIsOrDerivedFrom(const SDK::UClass* candidate,const SDK::UClass* target) noexcept {
    if(!candidate || !target)return false;
    if(SuperClassMatch(candidate,target))return true;
    if(!SuperClassMatch(target,InterfaceRoot()))return false;
    std::size_t guard=0;
    for(auto* type=candidate;type && guard++<4096;type=static_cast<const SDK::UClass*>(type->Super))
        if(ValidatedInterface(type,[&](const auto& e){return SuperClassMatch(reinterpret_cast<SDK::UClass*>(e.type),target);}))return true;
    return false;
}

SDK::UFunction* FindImplementedInterfaceFunction(SDK::UClass* targetClass,const std::string& name,bool full) {
    SDK::UFunction* result=nullptr;std::size_t classGuard=0;
    for(auto* type=targetClass;type && classGuard++<4096;type=static_cast<SDK::UClass*>(type->Super)) {
        const bool found=ValidatedInterface(type,[&](const auto& entry){
            std::size_t guard=0;
            for(auto* iface=reinterpret_cast<SDK::UStruct*>(entry.type);iface && guard++<4096;iface=iface->Super){
                std::size_t fields=0;
                for(auto* field=iface->Children;field && fields++<65536;field=field->Next){
                    if(!HasTypeFlag(field,SDK::EClassCastFlags::Function))continue;
                    auto* fn=static_cast<SDK::UFunction*>(field);
                    if(full?MatchesFullName(fn,name):fn->GetName()==name){result=fn;return true;}
                }
            }return false;
        });
        if(found)return result;
    }return nullptr;
}

bool FunctionBelongsToClassHierarchy(
    SDK::UClass* targetClass,
    SDK::UFunction* targetFunction) noexcept {
    if (!targetClass || !targetFunction) return false;
    // Reflected functions are owned by their declaring UClass. Comparing that
    // owner to the superclass chain avoids rescanning every sibling function
    // for each metadata query (quadratic work on large Blueprint classes).
    if (targetFunction->Outer && HasTypeFlag(targetFunction->Outer, SDK::EClassCastFlags::Class)) {
        std::size_t guard = 0;
        for (SDK::UStruct* type = targetClass; type && guard < 4096;
             type = type->Super, ++guard) {
            if (type == targetFunction->Outer) return true;
        }
        return ClassIsOrDerivedFrom(targetClass,static_cast<SDK::UClass*>(targetFunction->Outer));
    }
    std::size_t classGuard = 0;
    for (SDK::UStruct* type = targetClass;
         type && classGuard < 4096;
         type = type->Super, ++classGuard) {
        std::size_t fieldGuard = 0;
        for (SDK::UField* field = type->Children;
             field && fieldGuard < 65536;
             field = field->Next, ++fieldGuard) {
            if (field == targetFunction) return true;
        }
    }
    return false;
}

SDK::UFunction* FindFunctionInClassHierarchyByFullName(
    SDK::UClass* targetClass,
    const std::string& functionFullName) noexcept {
    if (!targetClass || functionFullName.empty()) return nullptr;
    try {
        std::size_t classGuard = 0;
        for (SDK::UStruct* type = targetClass;
             type && classGuard < 4096;
             type = type->Super, ++classGuard) {
            std::size_t fieldGuard = 0;
            for (SDK::UField* field = type->Children;
                 field && fieldGuard < 65536;
                 field = field->Next, ++fieldGuard) {
                if (!HasTypeFlag(field, SDK::EClassCastFlags::Function)) continue;
                auto* function = static_cast<SDK::UFunction*>(field);
                if (MatchesFullName(function, functionFullName)) return function;
            }
        }
    } catch (...) {
        return nullptr;
    }
    return FindImplementedInterfaceFunction(targetClass,functionFullName,true);
}

std::string TrimAscii(std::string value);

SDK::UClass* FindLoadedClassByQuery(std::string query) noexcept {
    try {
        query = TrimAscii(std::move(query));
        if (query.empty()) return nullptr;
        if (auto* found = SDK::UObject::FindObject<SDK::UClass>(
                query, SDK::EClassCastFlags::Class)) {
            return found;
        }
        const auto quote = query.find('\'');
        if (quote != std::string::npos && query.back() == '\'') query = query.substr(quote + 1, query.size() - quote - 2);
        for (const char* prefix : {"BlueprintGeneratedClass ", "Class "}) {
            const std::size_t length = std::strlen(prefix);
            if (query.rfind(prefix, 0) == 0) {
                query.erase(0, length);
                break;
            }
        }
        if (query.size() >= 2 &&
            ((query.front() == '\'' && query.back() == '\'') ||
             (query.front() == '"' && query.back() == '"'))) {
            query = query.substr(1, query.size() - 2);
        }
        if (auto* found = SDK::UObject::FindClass(query)) return found;
        if (auto* found = SDK::UObject::FindClass("Class " + query)) return found;
        if (auto* found = SDK::UObject::FindClass("BlueprintGeneratedClass " + query)) return found;
        if (query.rfind("/Script/", 0) == 0) {
            return SDK::UObject::FindClass("Class " + query.substr(8));
        }
        if (query.rfind("/Game/", 0) == 0) {
            if (query.find('.') == std::string::npos) query += "." + query.substr(query.find_last_of('/') + 1);
            if (query.size() < 2 || query.substr(query.size() - 2) != "_C") query += "_C";
            if (auto* found = SDK::UObject::FindClass("BlueprintGeneratedClass " + query)) return found;
            if (auto* found = SDK::UObject::FindClass("Class " + query)) return found;
            // A qualified path must never pick a same-named class in another package.
            return nullptr;
        }
        if (query.find_first_of("/.") != std::string::npos) return nullptr;
        std::string shortName = query;
        const auto slash = shortName.find_last_of('/');
        if (slash != std::string::npos) shortName = shortName.substr(slash + 1);
        const auto dot = shortName.find_last_of('.');
        if (dot != std::string::npos) shortName = shortName.substr(dot + 1);
        return shortName.empty() ? nullptr : SDK::UObject::FindClassFast(shortName);
    } catch (...) {
        return nullptr;
    }
}

SDK::UFunction* FindFunctionInClassHierarchyByName(
    SDK::UClass* targetClass, const std::string& functionName) noexcept {
    if (!targetClass || functionName.empty()) return nullptr;
    try {
        std::size_t classGuard = 0;
        for (SDK::UStruct* type = targetClass; type && classGuard < 4096;
             type = type->Super, ++classGuard) {
            std::size_t fieldGuard = 0;
            for (SDK::UField* field = type->Children; field && fieldGuard < 65536;
                 field = field->Next, ++fieldGuard) {
                if (!HasTypeFlag(field, SDK::EClassCastFlags::Function)) continue;
                auto* function = static_cast<SDK::UFunction*>(field);
                if (function->GetName() == functionName) return function;
            }
        }
    } catch (...) {
        return nullptr;
    }
    return FindImplementedInterfaceFunction(targetClass,functionName,false);
}


bool ObjectIsInstanceOf(
    const SDK::UObject* object,
    const SDK::UClass* target) noexcept {
    return object && object->Class && ClassIsOrDerivedFrom(object->Class, target);
}

std::string TrimAscii(std::string value) {
    const auto isSpace = [](unsigned char ch) {
        return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
    };
    while (!value.empty() && isSpace(static_cast<unsigned char>(value.front()))) {
        value.erase(value.begin());
    }
    while (!value.empty() && isSpace(static_cast<unsigned char>(value.back()))) {
        value.pop_back();
    }
    return value;
}

std::wstring Utf8ToWideDebug(const std::string& value) {
    if (value.empty()) return {};
    const int required = MultiByteToWideChar(
        CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
        static_cast<int>(value.size()), nullptr, 0);
    if (required <= 0) return {};
    std::wstring out(static_cast<std::size_t>(required), L'\0');
    if (MultiByteToWideChar(
            CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
            static_cast<int>(value.size()), out.data(), required) != required) {
        return {};
    }
    return out;
}

SDK::FString FStringFromUtf8Debug(const std::string& value) {
    // Dumper-8 FString is a view over caller-provided storage. Keep a small
    // per-thread ring alive long enough for the generated ProcessEvent wrapper.
    thread_local std::array<std::wstring, 8> buffers;
    thread_local std::size_t cursor = 0;
    std::wstring& wide = buffers[cursor++ % buffers.size()];
    wide = Utf8ToWideDebug(value);
    return SDK::FString(wide.c_str());
}

SDK::FName FNameFromUtf8Debug(const std::string& value) {
    return SDK::UKismetStringLibrary::Conv_StringToName(
        FStringFromUtf8Debug(value));
}


std::string PropertyTypeName(const SDK::FProperty* property) {
    if (!property || !property->ClassPrivate) return {};
    return property->ClassPrivate->Name.ToString();
}

// FInterfaceProperty is omitted from the Dumper-8 SDK's predefined types.
struct ReflectedInterfaceProperty : SDK::FProperty { SDK::UClass* InterfaceClass; };
static_assert(sizeof(ReflectedInterfaceProperty) == sizeof(SDK::FProperty) + sizeof(void*));
bool MakeScriptInterface(SDK::UObject* object, SDK::UClass* interfaceClass, SDK::FScriptInterface* result);

std::string PropertyDisplayType(const SDK::FProperty* property) {
    const std::string type = PropertyTypeName(property);
    if (type == "InterfaceProperty") {
        const auto* value = static_cast<const ReflectedInterfaceProperty*>(property);
        return type + "<" + (value->InterfaceClass ? value->InterfaceClass->GetName() : std::string{}) + ">";
    }
    if (type == "StructProperty") {
        const auto* value = static_cast<const SDK::FStructProperty*>(property);
        if (value->Struct) return type + "(" + value->Struct->GetName() + ")";
    } else if (type == "ArrayProperty") {
        const auto* value = static_cast<const SDK::FArrayProperty*>(property);
        if (value->InnerProperty) {
            return type + "<" + PropertyDisplayType(value->InnerProperty) + ">";
        }
    } else if (type == "MapProperty") {
        const auto* value = static_cast<const SDK::FMapProperty*>(property);
        if (value->KeyProperty && value->ValueProperty) {
            return type + "<" + PropertyDisplayType(value->KeyProperty) + ", " +
                PropertyDisplayType(value->ValueProperty) + ">";
        }
    } else if (type == "SetProperty") {
        const auto* value = static_cast<const SDK::FSetProperty*>(property);
        if (value->ElementProperty) {
            return type + "<" + PropertyDisplayType(value->ElementProperty) + ">";
        }
    } else if (type == "ObjectProperty" || type == "ObjectPropertyBase" ||
               type == "ClassProperty") {
        const auto* value = static_cast<const SDK::FObjectPropertyBase*>(property);
        if (value->PropertyClass) {
            return type + "<" + value->PropertyClass->GetName() + ">";
        }
    } else if (type == "EnumProperty") {
        const auto* value = static_cast<const SDK::FEnumProperty*>(property);
        if (value->Enum) return type + "(" + value->Enum->GetName() + ")";
    }
    return type.empty() ? std::string("UnknownProperty") : type;
}

bool IsNumericPropertyType(const std::string& type) noexcept {
    return type == "ByteProperty" || type == "FloatProperty" ||
        type == "DoubleProperty" || type == "Int8Property" ||
        type == "Int16Property" || type == "IntProperty" ||
        type == "Int64Property" || type == "UInt16Property" ||
        type == "UInt32Property" || type == "UInt64Property";
}

std::string EffectiveNumericType(const SDK::FProperty* property) {
    const std::string type = PropertyTypeName(property);
    if (type != "EnumProperty") return type;
    const auto* enumProperty = static_cast<const SDK::FEnumProperty*>(property);
    return enumProperty->UnderlayingProperty
        ? PropertyTypeName(enumProperty->UnderlayingProperty)
        : std::string{};
}

bool InvokePropertySupported(const SDK::FProperty* property, int depth);
bool PersistentValueSupported(const SDK::FProperty* property, int depth);
bool WritePersistentStructuredValue(SDK::FProperty* property, std::uint8_t* address, const std::string& raw);

bool IsSupportedStructProperty(const SDK::FProperty* property) {
    if (PropertyTypeName(property) != "StructProperty") return false;
    const auto* value = static_cast<const SDK::FStructProperty*>(property);
    if (!value->Struct) return false;
    const std::string name = value->Struct->GetName();
    return name == "Vector" || name == "Vector2D" || name == "Rotator" ||
        name == "LinearColor" || name == "Color" ||
        name == "IntPoint" || name == "IntVector";
}

bool PropertyReadable(const SDK::FProperty* property) {
    if (!property || !property->ClassPrivate || property->Offset < 0 ||
        property->ElementSize <= 0 || property->ArrayDim <= 0) {
        return false;
    }
    // Keep the variable browser on the same recursive type surface as the
    // reflected function caller: arbitrary supported structs and TArray values
    // are readable instead of being limited to a handful of engine structs.
    return InvokePropertySupported(property, 0);
}

bool EditorManagedPropertyName(const std::string& name) {
    static const std::unordered_set<std::string> names{
        "RootComponent","OwnedComponents","InstanceComponents","BlueprintCreatedComponents",
        "Owner","Instigator","Tags","bHidden","bReplicates","bReplicateMovement",
        "bCanBeDamaged","InitialLifeSpan","CustomTimeDilation","NetCullDistanceSquared",
        "NetUpdateFrequency","MinNetUpdateFrequency","NetPriority","InputPriority",
        "NetDormancy","SpawnCollisionHandlingMethod","RelativeLocation","RelativeRotation",
        "RelativeScale3D","AttachParent","AttachChildren","AttachSocketName",
        "ClientAttachedChildren","ComponentToWorld","bAbsoluteLocation","bAbsoluteRotation",
        "bAbsoluteScale","bVisible","bHiddenInGame","Mobility","ComponentTags",
        "bAutoActivate","bIsActive","PrimaryComponentTick","PrimaryActorTick"};
    return names.count(name)!=0;
}

bool EditorBodyInstanceProperty(const SDK::FProperty* p) {
    return p && p->ClassPrivate && p->Offset>=0 && p->ArrayDim==1 && p->ElementSize==sizeof(SDK::FBodyInstance) &&
        p->Name.ToString()=="BodyInstance" && PropertyTypeName(p)=="StructProperty" &&
        static_cast<const SDK::FStructProperty*>(p)->Struct && static_cast<const SDK::FStructProperty*>(p)->Struct->GetName()=="BodyInstance";
}
bool PropertyWritable(const SDK::FProperty* property, const bool* knownReadable = nullptr, bool editor = false) {
    if (!(editor && EditorBodyInstanceProperty(property)) && !(knownReadable ? *knownReadable : PropertyReadable(property))) return false;
    const std::uint64_t rejected =
        static_cast<std::uint64_t>(SDK::EPropertyFlags::Parm) |
        static_cast<std::uint64_t>(SDK::EPropertyFlags::ReturnParm) |
        (editor ? 0ull : static_cast<std::uint64_t>(SDK::EPropertyFlags::EditConst));
    if ((property->PropertyFlags & rejected) != 0) return false;
    if (editor && EditorManagedPropertyName(property->Name.ToString())) return false;
    const std::string type = PropertyTypeName(property);
    // Persistent reflected writes have stricter ownership rules than temporary
    // ProcessEvent parameters. Dynamic arrays / arbitrary structs are writable
    // only when every nested value has trivial UE ownership semantics.
    if (type == "WeakObjectProperty") return false;
    if ((type == "ArrayProperty" || type == "StructProperty") &&
        !(editor && EditorBodyInstanceProperty(property)) && !PersistentValueSupported(property, 0)) {
        return false;
    }
    // FString/FText setters address a named scalar property and therefore do
    // not safely target a static C-style array element.
    if (property->ArrayDim != 1 &&
        (type == "StrProperty" || type == "TextProperty")) {
        return false;
    }
    return true;
}

struct PropertyFlagName final {
    std::uint64_t mask;
    const char* name;
};

constexpr std::array<PropertyFlagName, 50> kPropertyFlagNames{{
    {0x0000000000000001ull, "Edit"},
    {0x0000000000000002ull, "ConstParm"},
    {0x0000000000000004ull, "BlueprintVisible"},
    {0x0000000000000008ull, "ExportObject"},
    {0x0000000000000010ull, "BlueprintReadOnly"},
    {0x0000000000000020ull, "Net"},
    {0x0000000000000040ull, "EditFixedSize"},
    {0x0000000000000080ull, "Parm"},
    {0x0000000000000100ull, "OutParm"},
    {0x0000000000000200ull, "ZeroConstructor"},
    {0x0000000000000400ull, "ReturnParm"},
    {0x0000000000000800ull, "DisableEditOnTemplate"},
    {0x0000000000002000ull, "Transient"},
    {0x0000000000004000ull, "Config"},
    {0x0000000000010000ull, "DisableEditOnInstance"},
    {0x0000000000020000ull, "EditConst"},
    {0x0000000000040000ull, "GlobalConfig"},
    {0x0000000000080000ull, "InstancedReference"},
    {0x0000000000200000ull, "DuplicateTransient"},
    {0x0000000000400000ull, "SubobjectReference"},
    {0x0000000001000000ull, "SaveGame"},
    {0x0000000002000000ull, "NoClear"},
    {0x0000000008000000ull, "ReferenceParm"},
    {0x0000000010000000ull, "BlueprintAssignable"},
    {0x0000000020000000ull, "Deprecated"},
    {0x0000000040000000ull, "IsPlainOldData"},
    {0x0000000080000000ull, "RepSkip"},
    {0x0000000100000000ull, "RepNotify"},
    {0x0000000200000000ull, "Interp"},
    {0x0000000400000000ull, "NonTransactional"},
    {0x0000000800000000ull, "EditorOnly"},
    {0x0000001000000000ull, "NoDestructor"},
    {0x0000004000000000ull, "AutoWeak"},
    {0x0000008000000000ull, "ContainsInstancedReference"},
    {0x0000010000000000ull, "AssetRegistrySearchable"},
    {0x0000020000000000ull, "SimpleDisplay"},
    {0x0000040000000000ull, "AdvancedDisplay"},
    {0x0000080000000000ull, "Protected"},
    {0x0000100000000000ull, "BlueprintCallable"},
    {0x0000200000000000ull, "BlueprintAuthorityOnly"},
    {0x0000400000000000ull, "TextExportTransient"},
    {0x0000800000000000ull, "NonPIEDuplicateTransient"},
    {0x0001000000000000ull, "ExposeOnSpawn"},
    {0x0002000000000000ull, "PersistentInstance"},
    {0x0004000000000000ull, "UObjectWrapper"},
    {0x0008000000000000ull, "HasGetValueTypeHash"},
    {0x0010000000000000ull, "NativePublic"},
    {0x0020000000000000ull, "NativeProtected"},
    {0x0040000000000000ull, "NativePrivate"},
    {0x0080000000000000ull, "SkipSerialization"},
}};

void AppendPropertyFlagsJson(std::ostringstream& out, std::uint64_t flags) {
    out << '[';
    bool first = true;
    for (const PropertyFlagName& entry : kPropertyFlagNames) {
        if ((flags & entry.mask) == 0) continue;
        if (!first) out << ',';
        first = false;
        out << '"' << entry.name << '"';
    }
    out << ']';
}

SDK::FProperty* FindPropertyInSelectedClass(
    SDK::UClass* selectedClass,
    const std::string& ownerFullName,
    const std::string& propertyName) {
    if (!selectedClass || propertyName.empty()) return nullptr;
    std::size_t classGuard = 0;
    for (SDK::UStruct* type = selectedClass;
         type && classGuard < 4096;
         type = type->Super, ++classGuard) {
        if (!ownerFullName.empty() && !MatchesFullName(type, ownerFullName)) continue;
        std::size_t fieldGuard = 0;
        for (SDK::FField* field = type->ChildProperties;
             field && fieldGuard < 65536;
             field = field->Next, ++fieldGuard) {
            if (field->Name.ToString() == propertyName) {
                return static_cast<SDK::FProperty*>(field);
            }
        }
        if (!ownerFullName.empty()) return nullptr;
    }
    return nullptr;
}

SDK::UObject* ResolveDebugObject(
    std::int32_t objectIndex,
    const std::string& objectFullName,
    SDK::UClass* selectedClass) {
    SDK::UObject* object = ObjectByIndex(objectIndex);
    if (!object || !object->Class || !selectedClass) return nullptr;
    if (!objectFullName.empty() && !MatchesFullName(object, objectFullName)) return nullptr;
    if (!ObjectIsInstanceOf(object, selectedClass)) return nullptr;
    return object;
}

template <typename T>
std::string NumberToString(T value) {
    std::ostringstream out;
    if constexpr (std::is_floating_point_v<T>) {
        out.precision(std::is_same_v<T, double> ? 17 : 9);
    }
    out << value;
    return out.str();
}

std::string JoinNumbers(std::initializer_list<double> values) {
    std::ostringstream out;
    out.precision(9);
    bool first = true;
    for (double value : values) {
        if (!first) out << ", ";
        first = false;
        out << value;
    }
    return out.str();
}

bool ParseSigned64(const std::string& text, std::int64_t* out) {
    if (!out) return false;
    const std::string value = TrimAscii(text);
    if (value.empty()) return false;
    errno = 0;
    char* end = nullptr;
    const long long parsed = std::strtoll(value.c_str(), &end, 0);
    if (errno == ERANGE || !end || *end != '\0') return false;
    *out = static_cast<std::int64_t>(parsed);
    return true;
}

bool ParseUnsigned64(const std::string& text, std::uint64_t* out) {
    if (!out) return false;
    const std::string value = TrimAscii(text);
    if (value.empty() || value.front() == '-') return false;
    errno = 0;
    char* end = nullptr;
    const unsigned long long parsed = std::strtoull(value.c_str(), &end, 0);
    if (errno == ERANGE || !end || *end != '\0') return false;
    *out = static_cast<std::uint64_t>(parsed);
    return true;
}

bool ParseDoubleValue(const std::string& text, double* out) {
    if (!out) return false;
    const std::string value = TrimAscii(text);
    if (value.empty()) return false;
    errno = 0;
    char* end = nullptr;
    const double parsed = std::strtod(value.c_str(), &end);
    if (errno == ERANGE || !end || *end != '\0' || !std::isfinite(parsed)) return false;
    *out = parsed;
    return true;
}

bool ParseTuple(const std::string& text, std::size_t expected, std::vector<double>* out) {
    if (!out || expected == 0) return false;
    std::string normalized = text;
    for (char& ch : normalized) {
        if (ch == ',' || ch == ';' || ch == '|' || ch == '\t') ch = ' ';
    }
    std::istringstream input(normalized);
    out->clear();
    double value = 0.0;
    while (input >> value) {
        if (!std::isfinite(value)) return false;
        out->push_back(value);
        if (out->size() > expected) return false;
    }
    return out->size() == expected && input.eof();
}

bool DoubleToInt32Exact(double value, std::int32_t* out) noexcept {
    if (!out || !std::isfinite(value) || std::trunc(value) != value ||
        value < static_cast<double>(std::numeric_limits<std::int32_t>::min()) ||
        value > static_cast<double>(std::numeric_limits<std::int32_t>::max())) {
        return false;
    }
    *out = static_cast<std::int32_t>(value);
    return true;
}

bool DoubleToUInt8Exact(double value, std::uint8_t* out) noexcept {
    if (!out || !std::isfinite(value) || std::trunc(value) != value ||
        value < 0.0 || value > 255.0) {
        return false;
    }
    *out = static_cast<std::uint8_t>(value);
    return true;
}

bool DoubleToFloatFinite(double value, float* out) noexcept {
    if (!out || !std::isfinite(value) ||
        value < -static_cast<double>(std::numeric_limits<float>::max()) ||
        value > static_cast<double>(std::numeric_limits<float>::max())) {
        return false;
    }
    *out = static_cast<float>(value);
    return std::isfinite(*out);
}

const std::uint8_t* PropertyElementAddress(
    const SDK::UObject* object,
    const SDK::FProperty* property,
    std::int32_t arrayIndex) noexcept {
    if (!object || !property || property->Offset < 0 || property->ElementSize <= 0 ||
        arrayIndex < 0 || arrayIndex >= property->ArrayDim) return nullptr;
    return reinterpret_cast<const std::uint8_t*>(object) + property->Offset +
        static_cast<std::size_t>(arrayIndex) * static_cast<std::size_t>(property->ElementSize);
}

std::uint8_t* PropertyElementAddress(
    SDK::UObject* object,
    SDK::FProperty* property,
    std::int32_t arrayIndex) noexcept {
    return const_cast<std::uint8_t*>(PropertyElementAddress(
        static_cast<const SDK::UObject*>(object), property, arrayIndex));
}

bool ReadNumericValue(
    const SDK::FProperty* property,
    const std::uint8_t* address,
    std::string* out) {
    if (!property || !address || !out) return false;
    const std::string type = EffectiveNumericType(property);
    if (type == "ByteProperty") *out = NumberToString(static_cast<unsigned int>(*reinterpret_cast<const std::uint8_t*>(address)));
    else if (type == "Int8Property") *out = NumberToString(static_cast<int>(*reinterpret_cast<const std::int8_t*>(address)));
    else if (type == "Int16Property") *out = NumberToString(*reinterpret_cast<const std::int16_t*>(address));
    else if (type == "IntProperty") *out = NumberToString(*reinterpret_cast<const std::int32_t*>(address));
    else if (type == "Int64Property") *out = NumberToString(*reinterpret_cast<const std::int64_t*>(address));
    else if (type == "UInt16Property") *out = NumberToString(*reinterpret_cast<const std::uint16_t*>(address));
    else if (type == "UInt32Property") *out = NumberToString(*reinterpret_cast<const std::uint32_t*>(address));
    else if (type == "UInt64Property") *out = NumberToString(*reinterpret_cast<const std::uint64_t*>(address));
    else if (type == "FloatProperty") *out = NumberToString(*reinterpret_cast<const float*>(address));
    else if (type == "DoubleProperty") *out = NumberToString(*reinterpret_cast<const double*>(address));
    else return false;
    return true;
}

bool WriteNumericValue(
    SDK::FProperty* property,
    std::uint8_t* address,
    const std::string& text) {
    if (!property || !address) return false;
    const std::string type = EffectiveNumericType(property);
    if (type == "FloatProperty" || type == "DoubleProperty") {
        double value = 0.0;
        if (!ParseDoubleValue(text, &value)) return false;
        if (type == "FloatProperty") {
            if (value < -std::numeric_limits<float>::max() ||
                value > std::numeric_limits<float>::max()) return false;
            *reinterpret_cast<float*>(address) = static_cast<float>(value);
        } else {
            *reinterpret_cast<double*>(address) = value;
        }
        return true;
    }

    if (type == "ByteProperty" || type == "UInt16Property" ||
        type == "UInt32Property" || type == "UInt64Property") {
        std::uint64_t value = 0;
        if (!ParseUnsigned64(text, &value)) return false;
        if (type == "ByteProperty") {
            if (value > std::numeric_limits<std::uint8_t>::max()) return false;
            *reinterpret_cast<std::uint8_t*>(address) = static_cast<std::uint8_t>(value);
        } else if (type == "UInt16Property") {
            if (value > std::numeric_limits<std::uint16_t>::max()) return false;
            *reinterpret_cast<std::uint16_t*>(address) = static_cast<std::uint16_t>(value);
        } else if (type == "UInt32Property") {
            if (value > std::numeric_limits<std::uint32_t>::max()) return false;
            *reinterpret_cast<std::uint32_t*>(address) = static_cast<std::uint32_t>(value);
        } else {
            *reinterpret_cast<std::uint64_t*>(address) = value;
        }
        return true;
    }

    std::int64_t value = 0;
    if (!ParseSigned64(text, &value)) return false;
    if (type == "Int8Property") {
        if (value < std::numeric_limits<std::int8_t>::min() || value > std::numeric_limits<std::int8_t>::max()) return false;
        *reinterpret_cast<std::int8_t*>(address) = static_cast<std::int8_t>(value);
    } else if (type == "Int16Property") {
        if (value < std::numeric_limits<std::int16_t>::min() || value > std::numeric_limits<std::int16_t>::max()) return false;
        *reinterpret_cast<std::int16_t*>(address) = static_cast<std::int16_t>(value);
    } else if (type == "IntProperty") {
        if (value < std::numeric_limits<std::int32_t>::min() || value > std::numeric_limits<std::int32_t>::max()) return false;
        *reinterpret_cast<std::int32_t*>(address) = static_cast<std::int32_t>(value);
    } else if (type == "Int64Property") {
        *reinterpret_cast<std::int64_t*>(address) = value;
    } else {
        return false;
    }
    return true;
}

bool ParseBoolValue(const std::string& text, bool* out) {
    if (!out) return false;
    std::string value = TrimAscii(text);
    std::transform(value.begin(), value.end(), value.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (value == "1" || value == "true" || value == "yes" || value == "on") {
        *out = true;
        return true;
    }
    if (value == "0" || value == "false" || value == "no" || value == "off") {
        *out = false;
        return true;
    }
    return false;
}

std::string DebugObjectReferenceValue(const SDK::UObject* object) {
    if (!object) return "null";
    if (object->Index >= 0 && ObjectByIndex(object->Index) == object) {
        return "#" + std::to_string(object->Index) + " " + object->GetFullName();
    }
    return object->GetFullName();
}

SDK::UObject* ParseDebugObjectReference(
    const std::string& text,
    bool* explicitNull) {
    if (explicitNull) *explicitNull = false;
    std::string value = TrimAscii(text);
    std::string lower = value;
    std::transform(lower.begin(), lower.end(), lower.begin(),
        [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
    if (lower.empty() || lower == "null" || lower == "none" || lower == "nullptr") {
        if (explicitNull) *explicitNull = true;
        return nullptr;
    }
    if (!value.empty() && value.front() == '#') value.erase(value.begin());
    const std::size_t delimiter = value.find_first_of(" \t");
    if (delimiter != std::string::npos) value.resize(delimiter);
    std::int64_t index64 = -1;
    if (!ParseSigned64(value, &index64) || index64 < 0 ||
        index64 > std::numeric_limits<std::int32_t>::max()) return nullptr;
    return ObjectByIndex(static_cast<std::int32_t>(index64));
}

bool JsonRawIsNull(const std::string& raw);

SDK::UObject* ResolveLoadedObjectReference(
    const std::string& rawText,
    SDK::UClass* expectedClass,
    bool requireClass);

bool ReadPropertyValue(
    SDK::UObject* object,
    SDK::FProperty* property,
    std::int32_t arrayIndex,
    std::string* out) {
    if (!object || !property || !out || !PropertyReadable(property)) return false;
    const std::uint8_t* address = PropertyElementAddress(object, property, arrayIndex);
    if (!address) return false;
    const std::string type = PropertyTypeName(property);
    if (type == "InterfaceProperty") {
        *out = DebugObjectReferenceValue(reinterpret_cast<const SDK::FScriptInterface*>(address)->ObjectPointer);
        return true;
    }
    if (type == "BoolProperty") {
        const auto* boolean = static_cast<const SDK::FBoolProperty*>(property);
        *out = ((*(address + boolean->ByteOffset) & boolean->ByteMask) != 0) ? "true" : "false";
        return true;
    }
    if (type == "EnumProperty" || IsNumericPropertyType(type)) {
        return ReadNumericValue(property, address, out);
    }
    if (type == "NameProperty") {
        *out = reinterpret_cast<const SDK::FName*>(address)->ToString();
        return true;
    }
    if (type == "StrProperty") {
        *out = reinterpret_cast<const SDK::FString*>(address)->ToString();
        return true;
    }
    if (type == "TextProperty") {
        const auto* text = reinterpret_cast<const SDK::FText*>(address);
        *out = text->TextData ? text->ToString() : std::string{};
        return true;
    }
    if (type == "ObjectProperty" || type == "ObjectPropertyBase" ||
        type == "ClassProperty") {
        *out = DebugObjectReferenceValue(
            *reinterpret_cast<SDK::UObject* const*>(address));
        return true;
    }
    if (type == "StructProperty") {
        const auto* structProperty = static_cast<const SDK::FStructProperty*>(property);
        if (!structProperty->Struct) return false;
        const std::string name = structProperty->Struct->GetName();
        if (name == "Vector") {
            const auto& value = *reinterpret_cast<const SDK::FVector*>(address);
            *out = JoinNumbers({value.X, value.Y, value.Z});
        } else if (name == "Vector2D") {
            const auto& value = *reinterpret_cast<const SDK::FVector2D*>(address);
            *out = JoinNumbers({value.X, value.Y});
        } else if (name == "Rotator") {
            const auto& value = *reinterpret_cast<const SDK::FRotator*>(address);
            *out = JoinNumbers({value.Pitch, value.Yaw, value.Roll});
        } else if (name == "LinearColor") {
            const auto& value = *reinterpret_cast<const SDK::FLinearColor*>(address);
            *out = JoinNumbers({value.R, value.G, value.B, value.A});
        } else if (name == "Color") {
            const auto& value = *reinterpret_cast<const SDK::FColor*>(address);
            *out = std::to_string(value.R) + ", " + std::to_string(value.G) + ", " +
                std::to_string(value.B) + ", " + std::to_string(value.A);
        } else if (name == "IntPoint") {
            const auto& value = *reinterpret_cast<const SDK::FIntPoint*>(address);
            *out = std::to_string(value.X) + ", " + std::to_string(value.Y);
        } else if (name == "IntVector") {
            const auto& value = *reinterpret_cast<const SDK::FIntVector*>(address);
            *out = std::to_string(value.X) + ", " + std::to_string(value.Y) + ", " + std::to_string(value.Z);
        } else {
            return false;
        }
        return true;
    }
    return false;
}

bool WritePropertyValue(
    SDK::UObject* object,
    SDK::FProperty* property,
    std::int32_t arrayIndex,
    const std::string& text, bool editor = false) {
    if (!object || !property || !PropertyWritable(property, nullptr, editor)) return false;
    std::uint8_t* address = PropertyElementAddress(object, property, arrayIndex);
    if (!address) return false;
    const std::string type = PropertyTypeName(property);
    if (type == "BoolProperty") {
        bool value = false;
        if (!ParseBoolValue(text, &value)) return false;
        auto* boolean = static_cast<SDK::FBoolProperty*>(property);
        std::uint8_t* byte = address + boolean->ByteOffset;
        if (value) *byte = static_cast<std::uint8_t>(*byte | boolean->ByteMask);
        else *byte = static_cast<std::uint8_t>(*byte & ~boolean->ByteMask);
        return true;
    }
    if (type == "EnumProperty" || IsNumericPropertyType(type)) {
        return WriteNumericValue(property, address, text);
    }
    if (type == "NameProperty") {
        *reinterpret_cast<SDK::FName*>(address) = FNameFromUtf8Debug(text);
        return true;
    }
    if (type == "StrProperty") {
        if (property->ArrayDim != 1) return false;
        SDK::UKismetSystemLibrary::SetStringPropertyByName(
            object, property->Name, FStringFromUtf8Debug(text));
        return true;
    }
    if (type == "TextProperty") {
        if (property->ArrayDim != 1) return false;
        SDK::UKismetSystemLibrary::SetTextPropertyByName(
            object, property->Name,
            SDK::UKismetTextLibrary::Conv_StringToText(FStringFromUtf8Debug(text)));
        return true;
    }
    if (type == "ObjectProperty" || type == "ObjectPropertyBase" ||
        type == "ClassProperty") {
        const bool requireClass = type == "ClassProperty";
        auto* objectProperty = static_cast<SDK::FObjectPropertyBase*>(property);
        if (JsonRawIsNull(text)) {
            *reinterpret_cast<SDK::UObject**>(address) = nullptr;
            return true;
        }
        SDK::UObject* candidate = ResolveLoadedObjectReference(
            text, objectProperty->PropertyClass, requireClass);
        if (!candidate) return false;
        if (requireClass) {
            auto* classProperty = static_cast<SDK::FClassProperty*>(property);
            auto* candidateClass = static_cast<SDK::UClass*>(candidate);
            if (classProperty->MetaClass &&
                !ClassIsOrDerivedFrom(candidateClass, classProperty->MetaClass)) {
                return false;
            }
        }
        *reinterpret_cast<SDK::UObject**>(address) = candidate;
        return true;
    }
    if (type == "InterfaceProperty") {
        SDK::FScriptInterface value{};
        auto* candidate = JsonRawIsNull(text) ? nullptr : ResolveLoadedObjectReference(text, nullptr, false);
        if (!candidate && !JsonRawIsNull(text)) return false;
        if (!MakeScriptInterface(candidate, static_cast<ReflectedInterfaceProperty*>(property)->InterfaceClass, &value)) return false;
        std::memcpy(address, &value, sizeof(value));
        return true;
    }
    if ((type == "StructProperty" || type == "ArrayProperty") &&
        PersistentValueSupported(property, 0)) {
        return WritePersistentStructuredValue(property, address, text);
    }
    if (type == "StructProperty") {
        auto* structProperty = static_cast<SDK::FStructProperty*>(property);
        if (!structProperty->Struct) return false;
        const std::string name = structProperty->Struct->GetName();
        std::vector<double> values;
        if (name == "Vector") {
            if (!ParseTuple(text, 3, &values)) return false;
            float x = 0.0f, y = 0.0f, z = 0.0f;
            if (!DoubleToFloatFinite(values[0], &x) || !DoubleToFloatFinite(values[1], &y) ||
                !DoubleToFloatFinite(values[2], &z)) return false;
            auto& value = *reinterpret_cast<SDK::FVector*>(address);
            value.X = x; value.Y = y; value.Z = z;
        } else if (name == "Vector2D") {
            if (!ParseTuple(text, 2, &values)) return false;
            float x = 0.0f, y = 0.0f;
            if (!DoubleToFloatFinite(values[0], &x) || !DoubleToFloatFinite(values[1], &y)) return false;
            auto& value = *reinterpret_cast<SDK::FVector2D*>(address);
            value.X = x; value.Y = y;
        } else if (name == "Rotator") {
            if (!ParseTuple(text, 3, &values)) return false;
            float pitch = 0.0f, yaw = 0.0f, roll = 0.0f;
            if (!DoubleToFloatFinite(values[0], &pitch) || !DoubleToFloatFinite(values[1], &yaw) ||
                !DoubleToFloatFinite(values[2], &roll)) return false;
            auto& value = *reinterpret_cast<SDK::FRotator*>(address);
            value.Pitch = pitch; value.Yaw = yaw; value.Roll = roll;
        } else if (name == "LinearColor") {
            if (!ParseTuple(text, 4, &values)) return false;
            float r = 0.0f, g = 0.0f, b = 0.0f, a = 0.0f;
            if (!DoubleToFloatFinite(values[0], &r) || !DoubleToFloatFinite(values[1], &g) ||
                !DoubleToFloatFinite(values[2], &b) || !DoubleToFloatFinite(values[3], &a)) return false;
            auto& value = *reinterpret_cast<SDK::FLinearColor*>(address);
            value.R = r; value.G = g; value.B = b; value.A = a;
        } else if (name == "Color") {
            if (!ParseTuple(text, 4, &values)) return false;
            std::uint8_t r = 0, g = 0, b = 0, a = 0;
            if (!DoubleToUInt8Exact(values[0], &r) || !DoubleToUInt8Exact(values[1], &g) ||
                !DoubleToUInt8Exact(values[2], &b) || !DoubleToUInt8Exact(values[3], &a)) return false;
            auto& color = *reinterpret_cast<SDK::FColor*>(address);
            color.R = r; color.G = g; color.B = b; color.A = a;
        } else if (name == "IntPoint") {
            if (!ParseTuple(text, 2, &values)) return false;
            std::int32_t x = 0, y = 0;
            if (!DoubleToInt32Exact(values[0], &x) || !DoubleToInt32Exact(values[1], &y)) return false;
            auto& value = *reinterpret_cast<SDK::FIntPoint*>(address);
            value.X = x; value.Y = y;
        } else if (name == "IntVector") {
            if (!ParseTuple(text, 3, &values)) return false;
            std::int32_t x = 0, y = 0, z = 0;
            if (!DoubleToInt32Exact(values[0], &x) || !DoubleToInt32Exact(values[1], &y) ||
                !DoubleToInt32Exact(values[2], &z)) return false;
            auto& value = *reinterpret_cast<SDK::FIntVector*>(address);
            value.X = x; value.Y = y; value.Z = z;
        } else {
            return false;
        }
        return true;
    }
    return false;
}

// -------------------------------------------------------------------------
// Generic reflected function invocation used by the owner-only Debug page
// and by SECOMMAND developer mode.
//
// This path is intentionally demand-driven.  Metadata can be queried without
// invoking anything; ProcessEvent is entered only after an explicit call.  No
// function invocation or full-object scan is performed from ProcessEvent's hot
// path.
// -------------------------------------------------------------------------

constexpr std::uint64_t kConstParmFlag = 0x0000000000000002ull;
constexpr std::uint64_t kParmFlag = 0x0000000000000080ull;
constexpr std::uint64_t kOutParmFlag = 0x0000000000000100ull;
constexpr std::uint64_t kReturnParmFlag = 0x0000000000000400ull;
constexpr std::uint64_t kReferenceParmFlag = 0x0000000008000000ull;

std::string ExtractTopLevelJsonRawValue(
    const std::string& json,
    const std::string& key) {
    if (json.empty() || key.empty()) return {};
    std::size_t pos = 0;
    while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
    if (pos >= json.size() || json[pos] != '{') return {};
    ++pos;
    while (pos < json.size()) {
        while (pos < json.size() &&
               (std::isspace(static_cast<unsigned char>(json[pos])) || json[pos] == ',')) ++pos;
        if (pos >= json.size() || json[pos] == '}') return {};
        if (json[pos] != '"') return {};

        ++pos;
        std::string currentKey;
        bool escaped = false;
        while (pos < json.size()) {
            const char c = json[pos++];
            if (escaped) {
                switch (c) {
                case 'n': currentKey += '\n'; break;
                case 'r': currentKey += '\r'; break;
                case 't': currentKey += '\t'; break;
                default: currentKey += c; break;
                }
                escaped = false;
            } else if (c == '\\') {
                escaped = true;
            } else if (c == '"') {
                break;
            } else {
                currentKey += c;
            }
        }
        while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
        if (pos >= json.size() || json[pos] != ':') return {};
        ++pos;
        while (pos < json.size() && std::isspace(static_cast<unsigned char>(json[pos]))) ++pos;
        const std::size_t valueStart = pos;
        if (valueStart >= json.size()) return {};

        bool inString = false;
        escaped = false;
        int objectDepth = 0;
        int arrayDepth = 0;
        std::size_t valueEnd = valueStart;
        for (; valueEnd < json.size(); ++valueEnd) {
            const char c = json[valueEnd];
            if (inString) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') inString = false;
                continue;
            }
            if (c == '"') {
                inString = true;
                continue;
            }
            if (c == '{') ++objectDepth;
            else if (c == '}') {
                if (objectDepth == 0 && arrayDepth == 0) break;
                --objectDepth;
            } else if (c == '[') ++arrayDepth;
            else if (c == ']') --arrayDepth;
            else if (c == ',' && objectDepth == 0 && arrayDepth == 0) break;
        }
        std::size_t trimmedEnd = valueEnd;
        while (trimmedEnd > valueStart &&
               std::isspace(static_cast<unsigned char>(json[trimmedEnd - 1]))) --trimmedEnd;
        if (currentKey == key) return json.substr(valueStart, trimmedEnd - valueStart);
        pos = valueEnd;
        if (pos < json.size() && json[pos] == '}') return {};
        ++pos;
    }
    return {};
}

std::vector<std::string> SplitJsonArrayRaw(
    const std::string& raw,
    std::size_t maxItems = 4096) {
    std::vector<std::string> values;
    std::size_t pos = 0;
    while (pos < raw.size() && std::isspace(static_cast<unsigned char>(raw[pos]))) ++pos;
    if (pos >= raw.size() || raw[pos] != '[') return values;
    ++pos;
    while (pos < raw.size()) {
        while (pos < raw.size() &&
               (std::isspace(static_cast<unsigned char>(raw[pos])) || raw[pos] == ',')) ++pos;
        if (pos >= raw.size() || raw[pos] == ']') break;
        const std::size_t start = pos;
        bool inString = false;
        bool escaped = false;
        int objectDepth = 0;
        int arrayDepth = 0;
        for (; pos < raw.size(); ++pos) {
            const char c = raw[pos];
            if (inString) {
                if (escaped) escaped = false;
                else if (c == '\\') escaped = true;
                else if (c == '"') inString = false;
                continue;
            }
            if (c == '"') { inString = true; continue; }
            if (c == '{') ++objectDepth;
            else if (c == '}') --objectDepth;
            else if (c == '[') ++arrayDepth;
            else if (c == ']') {
                if (arrayDepth == 0 && objectDepth == 0) break;
                --arrayDepth;
            } else if (c == ',' && objectDepth == 0 && arrayDepth == 0) {
                break;
            }
        }
        std::size_t end = pos;
        while (end > start && std::isspace(static_cast<unsigned char>(raw[end - 1]))) --end;
        if (end > start) values.push_back(raw.substr(start, end - start));
        if (values.size() >= maxItems) break;
        if (pos < raw.size() && raw[pos] == ']') break;
        if (pos < raw.size()) ++pos;
    }
    return values;
}

std::string JsonRawToText(const std::string& raw) {
    const std::string trimmed = TrimAscii(raw);
    if (trimmed.size() >= 2 && trimmed.front() == '"' && trimmed.back() == '"') {
        return ExtractJsonString("{\"v\":" + trimmed + "}", "v");
    }
    return trimmed;
}

bool JsonRawIsNull(const std::string& raw) {
    std::string text = TrimAscii(raw);
    std::transform(text.begin(), text.end(), text.begin(),
        [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text.empty() || text == "null" || text == "none" || text == "nullptr";
}

SDK::UObject* ResolveLoadedObjectReference(
    const std::string& rawText,
    SDK::UClass* expectedClass,
    bool requireClass) {
    std::string text = TrimAscii(rawText);
    if (JsonRawIsNull(text)) return nullptr;
    if (!text.empty() && text.front() == '{') {
        const auto fullName = ExtractJsonString(text, "full_name");
        std::int32_t index = -1;
        (void)TryExtractJsonInt32(text, "object_index", &index);
        const auto serialRaw=ExtractJsonRawValue(text,"object_serial");
        const auto generationRaw=ExtractJsonRawValue(text,"world_generation");
        if(!serialRaw.empty() || !generationRaw.empty()) {
            std::int32_t serial=0;
            if(!TryExtractJsonInt32(text,"object_serial",&serial) || serial<=0 ||
                ExtractJsonString(text,"world_generation")!=std::to_string(GameThreadDispatcher::Instance().WorldGeneration()))return nullptr;
            auto* object=reflection::ResolveWeakReference({index,serial},SDK::UObject::GObjects?SDK::UObject::GObjects->Num():0,ObjectItemByIndex);
            // A concrete lifetime never falls back to a same-name replacement.
            if(!object || fullName.empty() || !MatchesFullName(object,fullName) ||
                (requireClass && !HasTypeFlag(object,SDK::EClassCastFlags::Class)) ||
                (expectedClass && !requireClass && !ObjectIsInstanceOf(object,expectedClass)))return nullptr;
            return object;
        }
        if (index >= 0 && !fullName.empty()) {
            auto* object = ObjectByIndex(index);
            if (MatchesFullName(object, fullName) &&
                (!requireClass || HasTypeFlag(object, SDK::EClassCastFlags::Class)) &&
                (!expectedClass || requireClass || ObjectIsInstanceOf(object, expectedClass))) {
                return object;
            }
        }
        text = fullName.empty() ? ExtractJsonString(text, "object_path") : fullName;
    }
    if (!text.empty() && text.front() == '#') {
        std::string indexText = text.substr(1);
        const std::size_t space = indexText.find_first_of(" \t");
        if (space != std::string::npos) indexText.resize(space);
        const auto first=indexText.find('@');
        if(first!=std::string::npos) {
            const auto second=indexText.find('@',first+1);
            std::int64_t index=-1,serial=0;
            if(second==std::string::npos || !ParseSigned64(indexText.substr(0,first),&index) ||
                !ParseSigned64(indexText.substr(first+1,second-first-1),&serial) ||
                index<0 || index>INT32_MAX || serial<=0 || serial>INT32_MAX ||
                indexText.substr(second+1)!=std::to_string(GameThreadDispatcher::Instance().WorldGeneration()))return nullptr;
            auto* object=reflection::ResolveWeakReference({static_cast<std::int32_t>(index),static_cast<std::int32_t>(serial)},
                SDK::UObject::GObjects?SDK::UObject::GObjects->Num():0,ObjectItemByIndex);
            const auto fullName=space==std::string::npos?std::string{}:text.substr(space+2);
            // space is relative to text.substr(1).
            if(!object || fullName.empty() || !MatchesFullName(object,fullName) ||
                (requireClass && !HasTypeFlag(object,SDK::EClassCastFlags::Class)) ||
                (expectedClass && !requireClass && !ObjectIsInstanceOf(object,expectedClass)))return nullptr;
            return object;
        }
        std::int64_t index = -1;
        if (ParseSigned64(indexText, &index) && index >= 0 &&
            index <= std::numeric_limits<std::int32_t>::max()) {
            SDK::UObject* candidate = ObjectByIndex(static_cast<std::int32_t>(index));
            if (!candidate) return nullptr;
            if (requireClass && !HasTypeFlag(candidate, SDK::EClassCastFlags::Class)) return nullptr;
            if (expectedClass && !requireClass && !ObjectIsInstanceOf(candidate, expectedClass)) return nullptr;
            return candidate;
        }
    }

    if (requireClass) return FindLoadedClassByQuery(text);
    // Try the exact SDK name first, including its type prefix.
    if (auto* exact = SDK::UObject::FindObject<SDK::UObject>(text)) {
        if (!expectedClass || ObjectIsInstanceOf(exact, expectedClass)) return exact;
        return nullptr;
    }
    if (text.rfind("Class ", 0) == 0) text.erase(0, 6);
    if (text.rfind("BlueprintGeneratedClass ", 0) == 0) text.erase(0, 24);
    if (text.rfind("Object ", 0) == 0) text.erase(0, 7);
    if (text.size() >= 2 && text.front() == '\'' && text.back() == '\'') {
        text = text.substr(1, text.size() - 2);
    }

    SDK::UObject* candidate = nullptr;
    if (requireClass) {
        candidate = SDK::UObject::FindClass(text);
        if (!candidate) candidate = SDK::UObject::FindObject<SDK::UObject>(text, SDK::EClassCastFlags::Class);
        if (!candidate) {
            const std::size_t slash = text.find_last_of('/');
            const std::string shortName = slash == std::string::npos ? text : text.substr(slash + 1);
            candidate = SDK::UObject::FindClassFast(shortName);
        }
    } else {
        candidate = SDK::UObject::FindObject<SDK::UObject>(text);
        if (!candidate) {
            // FindObjectImpl accepts the SDK full-name form as well as package
            // paths.  As a convenience, strip a leading type token returned by
            // GetFullName() and try the object portion too.
            const std::size_t space = text.find(' ');
            if (space != std::string::npos && space + 1 < text.size()) {
                candidate = SDK::UObject::FindObject<SDK::UObject>(text.substr(space + 1));
            }
        }
    }
    if (!candidate && !requireClass && text.rfind("/Game/", 0) == 0) {
        auto* actorClass = FindLoadedClassByQuery(text);
        if (actorClass && (actorClass->CastFlags & SDK::EClassCastFlags::Actor) &&
            (!expectedClass || ClassIsOrDerivedFrom(actorClass, expectedClass))) {
            candidate = world::FindActorInWorld(world::CurrentGameWorld(), actorClass);
        }
    }
    if (!candidate) return nullptr;
    if (requireClass && !HasTypeFlag(candidate, SDK::EClassCastFlags::Class)) return nullptr;
    if (expectedClass && !requireClass && !ObjectIsInstanceOf(candidate, expectedClass)) return nullptr;
    return candidate;
}

bool MakeScriptInterface(SDK::UObject* object, SDK::UClass* interfaceClass, SDK::FScriptInterface* result) {
    if (!result || !interfaceClass) return false;
    *result = {};
    if (!object) return true;
    if (!object->Class || !SDK::UKismetSystemLibrary::DoesImplementInterface(object, interfaceClass)) return false;
    const auto read = [](std::uintptr_t address, void* buffer, std::size_t size) {
        SIZE_T bytes = 0;
        return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), buffer, size, &bytes) && bytes == size;
    };
    std::size_t guard = 0;
    for (auto* type = static_cast<SDK::UStruct*>(object->Class); type && guard++ < 4096; type = type->Super) {
        reflection::ImplementedInterface entry;
        const auto valid = [&](const reflection::ImplementedInterface& candidate) {
            SDK::UObject header{};
            if (!candidate.type || !read(candidate.type, &header, sizeof(header)) ||
                    ClassByIndex(header.Index) != reinterpret_cast<SDK::UClass*>(candidate.type) ||
                    candidate.offset < 0 || candidate.offset >= object->Class->Size ||
                    (!candidate.blueprint && (candidate.offset == 0 ||
                        candidate.offset + static_cast<std::int64_t>(sizeof(void*)) > object->Class->Size))) return false;
            return SDK::UKismetSystemLibrary::DoesImplementInterface(object, reinterpret_cast<SDK::UClass*>(candidate.type));
        };
        const auto matches = [&](const reflection::ImplementedInterface& candidate) {
            return SuperClassMatch(reinterpret_cast<SDK::UClass*>(candidate.type), interfaceClass);
        };
        if (reflection::FindInterfaceImplementation(reinterpret_cast<std::uintptr_t>(type),
                sizeof(SDK::UStruct), sizeof(SDK::UClass), read, valid, matches, &entry)) {
            result->ObjectPointer = object;
            // Blueprint-only interfaces have no native interface subobject.
            result->InterfacePointer = entry.blueprint ? nullptr : reinterpret_cast<std::uint8_t*>(object) + entry.offset;
            return true;
        }
    }
    return false;
}

SDK::UObject* FindFirstLoadedInstance(SDK::UClass* targetClass) {
    if (!targetClass || !SDK::UObject::GObjects) return nullptr;
    if (targetClass->CastFlags & SDK::EClassCastFlags::Actor) {
        return world::FindActorInWorld(world::CurrentGameWorld(), targetClass);
    }
    const std::int32_t count = SDK::UObject::GObjects->Num();
    for (std::int32_t i = 0; i < count; ++i) {
        SDK::UObject* object = ObjectByIndex(i);
        if (!object || !object->Class || object->IsDefaultObject()) continue;
        if (ObjectIsInstanceOf(object, targetClass)) return object;
    }
    return nullptr;
}

SDK::UObject* ResolveRequestObject(
    std::int32_t objectIndex,
    const std::string& objectFullName,
    const std::string& objectPath,
    SDK::UClass* targetClass,
    bool allowFirstInstance) {
    if (!targetClass) return nullptr;

    // Explicit soft/full path is the stable identity across world/object
    // recreation.  The GObjects index is only a fast cache and may legally
    // change after travel, respawn or UObject compaction.
    SDK::UObject* object = nullptr;
    if (!objectPath.empty()) {
        object = ResolveLoadedObjectReference(objectPath, targetClass, false);
        // Explicit script lifetime tokens must fail closed after GC/travel.
        if(objectPath.front()=='{' || (objectPath.front()=='#' && objectPath.find('@')!=std::string::npos))return object;
    }
    if (!object && objectIndex >= 0) {
        object = ResolveDebugObject(objectIndex, objectFullName, targetClass);
    }
    if (!object && !objectFullName.empty()) {
        object = ResolveLoadedObjectReference(objectFullName, targetClass, false);
    }
    if (!object && allowFirstInstance && objectPath.empty() &&
        objectFullName.empty() && objectIndex < 0) {
        object = FindFirstLoadedInstance(targetClass);
    }
    return object;
}

bool TryEnumTextToNumber(const SDK::FProperty* property, const std::string& raw, std::string* numeric) {
    if (!property || !numeric) return false;
    SDK::UEnum* valueEnum = nullptr;
    const std::string type = PropertyTypeName(property);
    if (type == "EnumProperty") {
        valueEnum = static_cast<const SDK::FEnumProperty*>(property)->Enum;
    } else if (type == "ByteProperty") {
        valueEnum = static_cast<const SDK::FByteProperty*>(property)->Enum;
    }
    if (!valueEnum || JsonRawToText(raw).empty()) return false;
    const std::string wanted = JsonRawToText(raw);
    const int count = std::clamp(valueEnum->Names.Num(), 0, 4096);
    for (int i = 0; i < count; ++i) {
        if (!valueEnum->Names.IsValidIndex(i)) continue;
        const auto& pair = valueEnum->Names[i];
        const std::string full = pair.First.ToString();
        const std::size_t scope = full.rfind("::");
        const std::string shortName = scope == std::string::npos ? full : full.substr(scope + 2);
        if (wanted == full || wanted == shortName) {
            *numeric = std::to_string(pair.Second);
            return true;
        }
    }
    return false;
}

#include "ScriptNativeValues.inl"

bool InvokePropertySupported(const SDK::FProperty* property, int depth) {
    if (!property || !property->ClassPrivate || depth > 8 ||
        property->ElementSize <= 0 || property->ArrayDim <= 0) return false;
    const std::string type = PropertyTypeName(property);
    if (type == "InterfaceProperty") return property->ElementSize == sizeof(SDK::FScriptInterface) && static_cast<const ReflectedInterfaceProperty*>(property)->InterfaceClass;
    if (type == "WeakObjectProperty") return property->ElementSize == sizeof(reflection::WeakReference);
    if (type == "BoolProperty" || type == "EnumProperty" ||
        IsNumericPropertyType(type) || type == "NameProperty" ||
        type == "StrProperty" || type == "TextProperty" ||
        type == "ObjectProperty" || type == "ObjectPropertyBase" ||
        type == "ClassProperty") return true;
    if (type == "StructProperty") {
        const auto* value = static_cast<const SDK::FStructProperty*>(property);
        if (!value->Struct || value->Struct->Size < 0 || value->Struct->Size > (1 << 20)) return false;
        if(OpaqueStructType(value->Struct)){reflection::NativeStructOps427 ops;return OpaqueStructOps(value->Struct,&ops);}
        std::vector<SDK::FField*> fields;
        if (!reflection::CollectStructFields(value->Struct, fields)) return false;
        for (SDK::FField* field : fields) {
            auto* child = static_cast<SDK::FProperty*>(field);
            if (!InvokePropertySupported(child, depth + 1)) return false;
        }
        return true;
    }
    if (type == "ArrayProperty") {
        const auto* value = static_cast<const SDK::FArrayProperty*>(property);
        return value->InnerProperty && InvokePropertySupported(value->InnerProperty, depth + 1);
    }
    return false;
}

void AppendEnumValuesJson(std::ostringstream& out, const SDK::FProperty* property) {
    SDK::UEnum* valueEnum = nullptr;
    const std::string type = PropertyTypeName(property);
    if (type == "EnumProperty") valueEnum = static_cast<const SDK::FEnumProperty*>(property)->Enum;
    else if (type == "ByteProperty") valueEnum = static_cast<const SDK::FByteProperty*>(property)->Enum;
    out << '[';
    if (valueEnum) {
        const int count = std::clamp(valueEnum->Names.Num(), 0, 4096);
        bool first = true;
        for (int i = 0; i < count; ++i) {
            if (!valueEnum->Names.IsValidIndex(i)) continue;
            const auto& pair = valueEnum->Names[i];
            if (!first) out << ',';
            first = false;
            out << "{\"name\":\"" << JsonEscape(pair.First.ToString())
                << "\",\"value\":" << pair.Second << '}';
        }
    }
    out << ']';
}

void AppendInvokePropertyDescriptorJson(
    std::ostringstream& out,
    const SDK::FProperty* property,
    int depth = 0,
    const bool* knownSupported = nullptr) {
    if (!property) { out << "null"; return; }
    const std::string type = PropertyTypeName(property);
    out << "{\"name\":\"" << JsonEscape(property->Name.ToString()) << "\""
        << ",\"type\":\"" << JsonEscape(type) << "\""
        << ",\"display_type\":\"" << JsonEscape(PropertyDisplayType(property)) << "\""
        << ",\"array_dim\":" << property->ArrayDim
        << ",\"element_size\":" << property->ElementSize
        << ",\"offset\":" << property->Offset
        << ",\"flags_raw\":" << property->PropertyFlags
        << ",\"supported\":" << ((knownSupported ? *knownSupported : InvokePropertySupported(property, depth)) ? "true" : "false");

    const bool isParm = (property->PropertyFlags & kParmFlag) != 0;
    const bool isOut = (property->PropertyFlags & kOutParmFlag) != 0 && (property->PropertyFlags & kConstParmFlag) == 0;
    const bool isReturn = (property->PropertyFlags & kReturnParmFlag) != 0;
    const bool isReference = (property->PropertyFlags & kReferenceParmFlag) != 0;
    out << ",\"is_param\":" << (isParm ? "true" : "false")
        << ",\"is_out\":" << (isOut ? "true" : "false")
        << ",\"is_return\":" << (isReturn ? "true" : "false")
        << ",\"is_reference\":" << (isReference ? "true" : "false")
        << ",\"direction\":\""
        << (isReturn ? "return" : (isOut && isReference ? "inout" : (isOut ? "out" : "in")))
        << "\"";

    if (type == "InterfaceProperty") {
        const auto* value = static_cast<const ReflectedInterfaceProperty*>(property);
        out << ",\"interface_class\":\"" << JsonEscape(value->InterfaceClass ? value->InterfaceClass->GetFullName() : std::string{}) << "\"";
    }
    if ((type == "EnumProperty") ||
        (type == "ByteProperty" && static_cast<const SDK::FByteProperty*>(property)->Enum)) {
        out << ",\"enum_values\":";
        AppendEnumValuesJson(out, property);
    }
    if (type == "ObjectProperty" || type == "ObjectPropertyBase" || type == "ClassProperty" || type == "WeakObjectProperty") {
        const auto* objectProperty = static_cast<const SDK::FObjectPropertyBase*>(property);
        out << ",\"object_class\":\""
            << JsonEscape(objectProperty->PropertyClass ? objectProperty->PropertyClass->GetFullName() : std::string{})
            << "\"";
        if (type == "ClassProperty") {
            const auto* classProperty = static_cast<const SDK::FClassProperty*>(property);
            out << ",\"meta_class\":\""
                << JsonEscape(classProperty->MetaClass ? classProperty->MetaClass->GetFullName() : std::string{})
                << "\"";
        }
    }
    if (type == "StructProperty" && depth < 8) {
        const auto* structProperty = static_cast<const SDK::FStructProperty*>(property);
        out << ",\"struct_name\":\""
            << JsonEscape(structProperty->Struct ? structProperty->Struct->GetName() : std::string{})
            << "\",\"fields\":[";
        bool first = true;
        std::vector<SDK::FField*> fields;
        if (structProperty->Struct) {
            reflection::CollectStructFields(structProperty->Struct, fields);
            for (SDK::FField* field : fields) {
                if (!first) out << ',';
                first = false;
                AppendInvokePropertyDescriptorJson(out, static_cast<SDK::FProperty*>(field), depth + 1);
            }
        }
        out << ']';
    } else if (type == "ArrayProperty" && depth < 8) {
        const auto* arrayProperty = static_cast<const SDK::FArrayProperty*>(property);
        out << ",\"inner\":";
        AppendInvokePropertyDescriptorJson(out, arrayProperty->InnerProperty, depth + 1);
    }
    out << '}';
}

struct RawScriptArray final {
    void* data = nullptr;
    std::int32_t num = 0;
    std::int32_t max = 0;
};
static_assert(sizeof(RawScriptArray) == 0x10);

struct EngineInvokeFree final { void operator()(void* p) const { UC::FMemory::Free(p); } };
struct InvokeMarshalArena final : reflection::OwnedInvokeBuffers<RawScriptArray, EngineInvokeFree> {
    std::vector<std::pair<reflection::NativeStructOps427,void*>> nativeValues;
    ~InvokeMarshalArena(){for(auto it=nativeValues.rbegin();it!=nativeValues.rend();++it)it->first.Destroy(it->second);}
    bool ConstructNative(SDK::UStruct* type,void* address){
        reflection::NativeStructOps427 ops;if(!OpaqueStructOps(type,&ops))return false;
        ops.Construct(address);nativeValues.emplace_back(ops,address);return true;
    }
    std::deque<std::wstring> wideStrings;
    const wchar_t* HoldWide(const std::string& text) {
        wideStrings.push_back(Utf8ToWideDebug(text));
        return wideStrings.back().c_str();
    }
};

// Rebuild ownership from the final parameter values after the engine call.
// Native reference parameters may have resized parent arrays, invalidating the
// old addresses of nested array/string headers recorded while writing inputs.
bool TrackInvokeResources(SDK::FProperty* property, std::uint8_t* address,
                          InvokeMarshalArena* arena, int depth = 0) {
    if (!property || !address || !arena || depth > 8) return false;
    const std::string type = PropertyTypeName(property);
    if (type == "StrProperty") {
        arena->TrackArray(reinterpret_cast<RawScriptArray*>(address));
    } else if (type == "ArrayProperty") {
        auto* array = reinterpret_cast<RawScriptArray*>(address);
        arena->TrackArray(array);
        auto* inner = static_cast<SDK::FArrayProperty*>(property)->InnerProperty;
        if (!inner || inner->ElementSize <= 0 || array->num < 0 ||
            array->num > 8192 || array->max < array->num ||
            (array->num && !array->data)) return false;
        for (int i = 0; i < array->num; ++i) {
            if (!TrackInvokeResources(inner, static_cast<std::uint8_t*>(array->data) +
                    static_cast<std::size_t>(i) * inner->ElementSize, arena, depth + 1)) return false;
        }
    } else if (type == "StructProperty") {
        auto* structure = static_cast<SDK::FStructProperty*>(property)->Struct;
        if(OpaqueStructType(structure)){reflection::NativeStructOps427 ops;if(!OpaqueStructOps(structure,&ops))return false;arena->nativeValues.emplace_back(ops,address);return true;}
        std::vector<SDK::FField*> fields;
        if (!structure || !reflection::CollectStructFields(structure, fields)) return false;
        for (SDK::FField* field : fields) {
            auto* child = static_cast<SDK::FProperty*>(field);
            if (child->Offset < 0 || child->ElementSize <= 0 || child->ArrayDim <= 0 ||
                static_cast<std::int64_t>(child->Offset) +
                    static_cast<std::int64_t>(child->ArrayDim) * child->ElementSize > structure->Size) return false;
            for (int i = 0; i < child->ArrayDim; ++i) {
                if (!TrackInvokeResources(child, address + child->Offset +
                        i * child->ElementSize, arena, depth + 1)) return false;
            }
        }
    }
    return true;
}

bool PrepareNativeOut(SDK::FProperty* property,std::uint8_t* address,InvokeMarshalArena* arena,int depth=0){
    if(depth>8)return false;
    if(PropertyTypeName(property)!="StructProperty")return true;
    auto* type=static_cast<SDK::FStructProperty*>(property)->Struct;
    if(OpaqueStructType(type))return arena->ConstructNative(type,address);
    std::vector<SDK::FField*> fields;if(!type || !reflection::CollectStructFields(type,fields))return false;
    for(auto* field:fields){auto* child=static_cast<SDK::FProperty*>(field);
        if(child->Offset<0 || child->ElementSize<=0 || child->ArrayDim<=0 || static_cast<std::int64_t>(child->Offset)+static_cast<std::int64_t>(child->ElementSize)*child->ArrayDim>type->Size)return false;
        for(int i=0;i<child->ArrayDim;i++)if(!PrepareNativeOut(child,address+child->Offset+i*child->ElementSize,arena,depth+1))return false;
    }return true;
}

bool WriteInvokeValue(
    SDK::FProperty* property,
    std::uint8_t* address,
    const std::string& raw,
    InvokeMarshalArena* arena,
    int depth = 0);

bool WriteInvokeStruct(
    SDK::UStruct* type,
    std::uint8_t* address,
    const std::string& raw,
    InvokeMarshalArena* arena,
    int depth) {
    if (!type || !address || !arena || depth > 8) return false;
    if (JsonRawIsNull(raw)) return true;
    const std::string objectRaw = TrimAscii(raw);
    if (objectRaw.empty() || objectRaw.front() != '{') return false;
    std::vector<SDK::FField*> fields;
    if (!reflection::CollectStructFields(type, fields)) return false;
    for (SDK::FField* field : fields) {
        auto* child = static_cast<SDK::FProperty*>(field);
        if (!InvokePropertySupported(child, depth + 1)) return false;
        const std::string childRaw = ExtractTopLevelJsonRawValue(objectRaw, child->Name.ToString());
        if (childRaw.empty()) continue; // omitted struct members stay zero/default
        const int count = std::max(1, child->ArrayDim);
        if (count == 1) {
            if (child->Offset < 0 || child->Offset + child->ElementSize > type->Size) return false;
            if (!WriteInvokeValue(child, address + child->Offset, childRaw, arena, depth + 1)) return false;
        } else {
            const auto items = SplitJsonArrayRaw(childRaw, static_cast<std::size_t>(count));
            if (items.empty() || static_cast<int>(items.size()) > count) return false;
            for (int i = 0; i < static_cast<int>(items.size()); ++i) {
                const std::int64_t end = static_cast<std::int64_t>(child->Offset) +
                    static_cast<std::int64_t>(i + 1) * child->ElementSize;
                if (child->Offset < 0 || end > type->Size) return false;
                if (!WriteInvokeValue(child, address + child->Offset + i * child->ElementSize,
                                      items[static_cast<std::size_t>(i)], arena, depth + 1)) return false;
            }
        }
    }
    return true;
}

bool WriteInvokeValue(
    SDK::FProperty* property,
    std::uint8_t* address,
    const std::string& raw,
    InvokeMarshalArena* arena,
    int depth) {
    if (!property || !address || !arena || depth > 8 || !InvokePropertySupported(property, depth)) return false;
    const std::string type = PropertyTypeName(property);
    const std::string text = JsonRawToText(raw);
    if (type == "BoolProperty") {
        bool value = false;
        if (TrimAscii(raw) == "true") value = true;
        else if (TrimAscii(raw) == "false") value = false;
        else if (!ParseBoolValue(text, &value)) return false;
        const auto* boolean = static_cast<const SDK::FBoolProperty*>(property);
        std::uint8_t* byte = address + boolean->ByteOffset;
        if (value) *byte = static_cast<std::uint8_t>(*byte | boolean->ByteMask);
        else *byte = static_cast<std::uint8_t>(*byte & ~boolean->ByteMask);
        return true;
    }
    if (type == "EnumProperty" || IsNumericPropertyType(type)) {
        std::string numericText = text;
        double parsedNumber = 0.0;
        if ((type == "EnumProperty" || type == "ByteProperty") &&
            !ParseDoubleValue(numericText, &parsedNumber)) {
            std::string enumNumber;
            if (TryEnumTextToNumber(property, raw, &enumNumber)) numericText = enumNumber;
        }
        // WriteNumericValue performs the final exact signed/unsigned validation.
        return WriteNumericValue(property, address, numericText);
    }
    if (type == "NameProperty") {
        *reinterpret_cast<SDK::FName*>(address) = FNameFromUtf8Debug(text);
        return true;
    }
    if (type == "StrProperty") {
        const std::wstring wide = Utf8ToWideDebug(text);
        if (wide.size() > (1u << 20)) return false;
        auto* string = reinterpret_cast<RawScriptArray*>(address);
        string->data = UC::FMemory::Realloc(nullptr, (wide.size() + 1) * sizeof(wchar_t), 16u);
        if (!string->data) return false;
        std::memcpy(string->data, wide.c_str(), (wide.size() + 1) * sizeof(wchar_t));
        string->num = static_cast<std::int32_t>(wide.size() + 1);
        string->max = string->num;
        arena->TrackArray(string);
        return true;
    }
    if (type == "TextProperty") {
        *reinterpret_cast<SDK::FText*>(address) =
            SDK::UKismetTextLibrary::Conv_StringToText(SDK::FString(arena->HoldWide(text)));
        return true;
    }
    if (type == "InterfaceProperty") {
        auto* interfaceClass = static_cast<ReflectedInterfaceProperty*>(property)->InterfaceClass;
        auto* candidate = JsonRawIsNull(raw) ? nullptr : ResolveLoadedObjectReference(text, nullptr, false);
        if (!candidate && !JsonRawIsNull(raw)) return false;
        SDK::FScriptInterface value{};
        if (!MakeScriptInterface(candidate, interfaceClass, &value)) return false;
        std::memcpy(address, &value, sizeof(value));
        return true;
    }
    if (type == "WeakObjectProperty") {
        reflection::WeakReference weak;
        SDK::UObject* candidate = nullptr;
        if (!JsonRawIsNull(raw)) {
            auto* objectProperty = static_cast<SDK::FObjectPropertyBase*>(property);
            candidate = ResolveLoadedObjectReference(text, objectProperty->PropertyClass, false);
            if (!candidate) return false;
        }
        const auto count = SDK::UObject::GObjects ? SDK::UObject::GObjects->Num() : 0;
        if (!reflection::MakeWeakReference(candidate, candidate ? candidate->Index : -1,
                count, ObjectItemByIndex, &weak)) return false;
        std::memcpy(address, &weak, sizeof(weak));
        return true;
    }
    if (type == "ObjectProperty" || type == "ObjectPropertyBase" || type == "ClassProperty") {
        if (JsonRawIsNull(raw)) {
            *reinterpret_cast<SDK::UObject**>(address) = nullptr;
            return true;
        }
        auto* objectProperty = static_cast<SDK::FObjectPropertyBase*>(property);
        const bool requireClass = type == "ClassProperty";
        SDK::UObject* candidate = ResolveLoadedObjectReference(text, objectProperty->PropertyClass, requireClass);
        if (!candidate) return false;
        if (requireClass) {
            auto* classProperty = static_cast<SDK::FClassProperty*>(property);
            auto* candidateClass = static_cast<SDK::UClass*>(candidate);
            if (classProperty->MetaClass && !ClassIsOrDerivedFrom(candidateClass, classProperty->MetaClass)) return false;
        } else if (objectProperty->PropertyClass && !ObjectIsInstanceOf(candidate, objectProperty->PropertyClass)) {
            return false;
        }
        *reinterpret_cast<SDK::UObject**>(address) = candidate;
        return true;
    }
    if (type == "StructProperty") {
        auto* structProperty = static_cast<SDK::FStructProperty*>(property);
        if(OpaqueStructType(structProperty->Struct)){
            auto* value=FindNativeValue(structProperty->Struct,raw);
            if(!value ||
               !arena->ConstructNative(structProperty->Struct,address))return false;
            return value->ops.Copy(address,value->data);
        }
        return WriteInvokeStruct(structProperty->Struct, address, raw, arena, depth);
    }
    if (type == "ArrayProperty") {
        auto* arrayProperty = static_cast<SDK::FArrayProperty*>(property);
        if (!arrayProperty->InnerProperty) return false;
        auto* array = reinterpret_cast<RawScriptArray*>(address);
        arena->TrackArray(array);
        if (JsonRawIsNull(raw)) return true;
        const auto items = SplitJsonArrayRaw(raw, 8192);
        const std::size_t elementSize = static_cast<std::size_t>(arrayProperty->InnerProperty->ElementSize);
        if (elementSize == 0 || elementSize > (1u << 20)) return false;
        if (items.empty()) return TrimAscii(raw) == "[]";
        if (items.size() > 8192 || elementSize * items.size() > (16u << 20)) return false;
        void* data = UC::FMemory::Realloc(nullptr, elementSize * items.size(), 16u);
        if (!data) return false;
        std::memset(data, 0, elementSize * items.size());
        array->data = data;
        array->num = static_cast<std::int32_t>(items.size());
        array->max = array->num;
        for (std::size_t i = 0; i < items.size(); ++i) {
            if (!WriteInvokeValue(arrayProperty->InnerProperty,
                    reinterpret_cast<std::uint8_t*>(data) + i * elementSize,
                    items[i], arena, depth + 1)) return false;
        }
        return true;
    }
    return false;
}

bool PersistentValueSupported(const SDK::FProperty* property, int depth) {
    if (!property || depth > 8) return false;
    const std::string type = PropertyTypeName(property);
    if (type == "InterfaceProperty") return InvokePropertySupported(property, depth);
    if (type == "BoolProperty" || type == "EnumProperty" ||
        IsNumericPropertyType(type) || type == "NameProperty" ||
        type == "ObjectProperty" || type == "ObjectPropertyBase" ||
        type == "ClassProperty") {
        return true;
    }
    if (type == "StrProperty" || type == "TextProperty") return false;
    if (type == "StructProperty") {
        const auto* structProperty = static_cast<const SDK::FStructProperty*>(property);
        if (!structProperty->Struct || OpaqueStructType(structProperty->Struct)) return false;
        std::vector<SDK::FField*> fields;
        if (!reflection::CollectStructFields(structProperty->Struct, fields)) return false;
        for (SDK::FField* field : fields) {
            const auto* child = static_cast<const SDK::FProperty*>(field);
            if (!PersistentValueSupported(child, depth + 1)) return false;
        }
        return true;
    }
    if (type == "ArrayProperty") {
        // Persistent dynamic-array replacement is implemented only for a
        // top-level TArray.  Allowing a TArray nested in a struct/another
        // TArray would require recursively destroying/rebuilding ownership-
        // bearing array headers in live UObject memory. Reject it explicitly
        // instead of advertising a write that cannot be made atomically.
        if (depth != 0) return false;
        const auto* arrayProperty = static_cast<const SDK::FArrayProperty*>(property);
        return arrayProperty->InnerProperty &&
            PersistentValueSupported(arrayProperty->InnerProperty, depth + 1);
    }
    return false;
}

bool WritePersistentStructuredValue(
    SDK::FProperty* property,
    std::uint8_t* address,
    const std::string& raw) {
    if (!property || !address || !PersistentValueSupported(property, 0)) return false;
    const std::string type = PropertyTypeName(property);
    if (type == "StructProperty") {
        const std::size_t size = static_cast<std::size_t>(std::max(0, property->ElementSize));
        if (size == 0 || size > (16u << 20)) return false;
        std::vector<std::uint8_t> shadow(size);
        std::memcpy(shadow.data(), address, size);
        InvokeMarshalArena arena;
        if (!WriteInvokeValue(property, shadow.data(), raw, &arena, 0)) return false;
        if (!arena.arrays.empty() || !arena.wideStrings.empty()) return false;
        std::memcpy(address, shadow.data(), size);
        return true;
    }
    if (type == "ArrayProperty") {
        auto* arrayProperty = static_cast<SDK::FArrayProperty*>(property);
        if (!arrayProperty->InnerProperty ||
            !PersistentValueSupported(arrayProperty->InnerProperty, 1)) return false;
        const std::string trimmed = TrimAscii(raw);
        const auto items = SplitJsonArrayRaw(trimmed, 8192);
        if (items.empty() && trimmed != "[]" && !JsonRawIsNull(trimmed)) return false;
        const std::size_t elementSize = static_cast<std::size_t>(
            std::max(0, arrayProperty->InnerProperty->ElementSize));
        if (elementSize == 0 || elementSize > (1u << 20) ||
            items.size() > 8192 || elementSize * items.size() > (16u << 20)) {
            return false;
        }

        void* newData = nullptr;
        if (!items.empty()) {
            newData = UC::FMemory::Realloc(nullptr, elementSize * items.size(), 16u);
            if (!newData) return false;
            std::memset(newData, 0, elementSize * items.size());
            InvokeMarshalArena arena;
            for (std::size_t i = 0; i < items.size(); ++i) {
                if (!WriteInvokeValue(
                        arrayProperty->InnerProperty,
                        reinterpret_cast<std::uint8_t*>(newData) + i * elementSize,
                        items[i], &arena, 1) ||
                    !arena.arrays.empty() || !arena.wideStrings.empty()) {
                    UC::FMemory::Free(newData);
                    return false;
                }
            }
        }
        auto* array = reinterpret_cast<RawScriptArray*>(address);
        void* oldData = array->data;
        array->data = newData;
        array->num = static_cast<std::int32_t>(items.size());
        array->max = array->num;
        if (oldData) UC::FMemory::Free(oldData);
        return true;
    }
    return false;
}


struct HookSerializationBudget {
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(250);
    unsigned values = 0;
    bool exceeded = false;
};

std::string ScriptObjectReferenceValue(SDK::UObject* object) {
    if(!object)return {};
    // Keep the existing string reference contract. The optional lifetime
    // suffix is parsed by the resolver and remains readable (#... FullName).
    if(HasTypeFlag(object,SDK::EClassCastFlags::Class))return object->GetFullName();
    const auto weak=NativeValueWeak(object);
    if(weak.serial<=0)throw std::runtime_error("object_weak_identity_unavailable");
    return "#"+std::to_string(weak.index)+"@"+std::to_string(weak.serial)+"@"+
        std::to_string(GameThreadDispatcher::Instance().WorldGeneration())+" "+object->GetFullName();
}

bool AppendInvokeValueJson(
    std::ostringstream& out,
    SDK::FProperty* property,
    const std::uint8_t* address,
    int depth = 0, HookSerializationBudget* hookBudget = nullptr) {
    if (!property || !address) return false;
    if (hookBudget) {
        auto& budget = *hookBudget;
        if (++budget.values > 128 || out.tellp() > 16384 || std::chrono::steady_clock::now() >= budget.deadline) {
            budget.exceeded = true; return false;
        }
        // Avoid walking recursively through arbitrarily large reflected types just
        // to decide whether a live callback parameter can be copied this frame.
        const auto type = PropertyTypeName(property);
        if (type == "StrProperty" && reinterpret_cast<const SDK::FString*>(address)->Num() > 4096) {budget.exceeded=true;return false;}
        if (type == "TextProperty") {budget.exceeded=true;return false;}
        if (type == "ArrayProperty" && reinterpret_cast<const RawScriptArray*>(address)->num > 128) {budget.exceeded=true;return false;}
        if (type == "StructProperty") {
            const auto* structure = static_cast<const SDK::FStructProperty*>(property)->Struct;
            if (!structure || structure->Size > 1024) {budget.exceeded=true;return false;}
        }
    }
    if (!property || !address || depth > 8 || (!hookBudget && !InvokePropertySupported(property, depth))) return false;
    const std::string type = PropertyTypeName(property);
    if (type == "BoolProperty") {
        const auto* boolean = static_cast<const SDK::FBoolProperty*>(property);
        out << (((*(address + boolean->ByteOffset)) & boolean->ByteMask) != 0 ? "true" : "false");
        return true;
    }
    if (type == "EnumProperty" || IsNumericPropertyType(type)) {
        std::string value;
        if (!ReadNumericValue(property, address, &value)) return false;
        out << value;
        return true;
    }
    if (type == "NameProperty") {
        out << '"' << JsonEscape(reinterpret_cast<const SDK::FName*>(address)->ToString()) << '"';
        return true;
    }
    if (type == "StrProperty") {
        out << '"' << JsonEscape(reinterpret_cast<const SDK::FString*>(address)->ToString()) << '"';
        return true;
    }
    if (type == "TextProperty") {
        const auto* text = reinterpret_cast<const SDK::FText*>(address);
        out << '"' << JsonEscape(text->TextData ? text->ToString() : std::string{}) << '"';
        return true;
    }
    if (type == "InterfaceProperty") {
        const auto* value = reinterpret_cast<const SDK::FScriptInterface*>(address);
        if (value->ObjectPointer) out << '\"' << JsonEscape(hookBudget?value->ObjectPointer->GetFullName():ScriptObjectReferenceValue(value->ObjectPointer)) << '\"'; else out << "null";
        return true;
    }
    if (type == "WeakObjectProperty") {
        reflection::WeakReference weak;
        std::memcpy(&weak, address, sizeof(weak));
        const auto count = SDK::UObject::GObjects ? SDK::UObject::GObjects->Num() : 0;
        SDK::UObject* object = reflection::ResolveWeakReference(weak, count, ObjectItemByIndex);
        if (!object) out << "null";
        else out << '"' << JsonEscape(hookBudget?object->GetFullName():ScriptObjectReferenceValue(object)) << '"';
        return true;
    }
    if (type == "ObjectProperty" || type == "ObjectPropertyBase" || type == "ClassProperty") {
        SDK::UObject* object = *reinterpret_cast<SDK::UObject* const*>(address);
        if (!object) out << "null";
        else out << '"' << JsonEscape(hookBudget?object->GetFullName():ScriptObjectReferenceValue(object)) << '"';
        return true;
    }
    if (type == "StructProperty") {
        auto* structProperty = static_cast<SDK::FStructProperty*>(property);
        if (!structProperty->Struct) return false;
        if(OpaqueStructType(structProperty->Struct)){
            if(hookBudget)return false;out<<HoldNativeValue(structProperty->Struct,address);return true;
        }
        out << '{';
        bool first = true;
        std::vector<SDK::FField*> fields;
        if (!reflection::CollectStructFields(structProperty->Struct, fields, hookBudget ? 128u : 4096u)) return false;
        for (SDK::FField* field : fields) {
            auto* child = static_cast<SDK::FProperty*>(field);
            if (!hookBudget && !InvokePropertySupported(child, depth + 1)) return false;
            if (!first) out << ',';
            first = false;
            out << '"' << JsonEscape(child->Name.ToString()) << "\":";
            if (child->ArrayDim <= 1) {
                if (!AppendInvokeValueJson(out, child, address + child->Offset, depth + 1, hookBudget)) return false;
            } else {
                out << '[';
                for (int i = 0; i < child->ArrayDim; ++i) {
                    if (i) out << ',';
                    if (!AppendInvokeValueJson(out, child,
                            address + child->Offset + i * child->ElementSize, depth + 1, hookBudget)) return false;
                }
                out << ']';
            }
        }
        out << '}';
        return true;
    }
    if (type == "ArrayProperty") {
        auto* arrayProperty = static_cast<SDK::FArrayProperty*>(property);
        if (!arrayProperty->InnerProperty) return false;
        const auto* array = reinterpret_cast<const RawScriptArray*>(address);
        if (array->num < 0 || array->num > 8192 || (array->num > 0 && !array->data)) return false;
        const std::size_t elementSize = static_cast<std::size_t>(arrayProperty->InnerProperty->ElementSize);
        out << '[';
        for (int i = 0; i < array->num; ++i) {
            if (i) out << ',';
            if (!AppendInvokeValueJson(out, arrayProperty->InnerProperty,
                    reinterpret_cast<const std::uint8_t*>(array->data) +
                        static_cast<std::size_t>(i) * elementSize,
                    depth + 1, hookBudget)) return false;
        }
        out << ']';
        return true;
    }
    return false;
}

std::string SerializeScriptHookParams(SDK::UFunction* function, const void* params,bool includeOutputs=false,const void* result=nullptr) {
    if (!function || (!params && !result)) return "{}";
    HookSerializationBudget budget;
    std::ostringstream out; out << '{'; bool first=true;
    const auto* base=static_cast<const std::uint8_t*>(params);
    unsigned fields=0;
    for (SDK::FField* field=function->ChildProperties;field;field=field->Next) {
        if (++fields>128 || budget.exceeded || out.tellp()>16384 || std::chrono::steady_clock::now()>=budget.deadline) {budget.exceeded=true;break;}
        auto* property=static_cast<SDK::FProperty*>(field);
        const bool isReturn=(property->PropertyFlags&kReturnParmFlag)!=0;
        if ((property->PropertyFlags & kParmFlag)==0 || (!includeOutputs && (isReturn ||
            ((property->PropertyFlags & kOutParmFlag)!=0 && (property->PropertyFlags & kReferenceParmFlag)==0)))) continue;
        std::ostringstream value;
        const int count=std::max(1,property->ArrayDim);
        const std::int64_t bytes=static_cast<std::int64_t>(count)*property->ElementSize;
        if(count>128)budget.exceeded=true;
        bool valid=property->Offset>=0 && bytes>0 && count<=128 && property->Offset+bytes<=function->Size;
        const auto* address=!valid?nullptr:isReturn && result?static_cast<const std::uint8_t*>(result):base?base+property->Offset:nullptr;
        valid=valid && address;
        if(valid && count==1)valid=AppendInvokeValueJson(value,property,address,0,&budget);
        else if(valid){value << '[';for(int i=0;i<count;i++){if(i)value << ',';if(!AppendInvokeValueJson(value,property,address+i*property->ElementSize,0,&budget)){valid=false;break;}}value << ']';}
        if (!first)out << ',';first=false;
        out << '\"' << JsonEscape(property->Name.ToString()) << "\":" << (valid?value.str():"null");
    }
    if (budget.exceeded) {if(!first)out << ',';out << "\"__secmd_truncated\":true";}
    out << '}';return out.str();
}

bool ScriptHookContextMatches(
    const SDK::UObject* context, const CompiledScriptHook& rule) noexcept {
    if (!context || !context->Class) return false;
    std::size_t guard = 0;
    for (SDK::UStruct* type = context->Class;
         type && guard < 4096; type = type->Super, ++guard) {
        if (!NameKeyEquals(type->Name, rule.targetClassName)) continue;
        if (SameOuterName(type, rule.targetClassOuterName)) return true;
    }
    return false;
}

void QueueScriptHookEvent(
    const CompiledScriptHook& rule,
    const SDK::UObject* context,
    SDK::UFunction* function,
    void* params) {
    if (!rule.observe || rule.ownerToken.empty() || !function) return;
    ScriptHookEvent event{};
    event.sequence = gScriptHookSequence.fetch_add(1, std::memory_order_relaxed);
    event.hookId = rule.id;
    event.ownerToken = rule.ownerToken;
    try {
        event.contextFullName = context ? context->GetFullName() : std::string{};
        if (context) {
            event.contextObjectIndex = context->Index;
            if (context->Class) {
                event.contextClassName = context->Class->GetName();
                event.contextClassFullName = context->Class->GetFullName();
                event.contextClassIndex = context->Class->Index;
            }
        }
        event.functionFullName = function->GetFullName();
        event.paramsJson = SerializeScriptHookParams(function, params);
    } catch (...) {
        event.paramsJson = "{}";
    }

    // Only the tiny bounded-deque mutation is protected. Reflection/string
    // serialization above runs outside the mutex, so the game thread never
    // holds the callback queue lock while walking UFunction parameters. Never
    // wait for the Python/UI poller: direct Block semantics are independent of
    // this observation queue and remain immediate even if one callback event is
    // skipped during the very short poller critical section.
    std::unique_lock<std::mutex> lock(gScriptHookEventMutex, std::try_to_lock);
    if (!lock.owns_lock()) return;
    if (gScriptHookEvents.size() >= kScriptHookEventCapacity) {
        gScriptHookEvents.pop_front();
    }
    gScriptHookEvents.push_back(std::move(event));
}

std::string DeveloperFunctionName(const std::string& className, const std::string& functionName) {
    auto sanitize = [](std::string value) {
        for (char& c : value) {
            if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) c = '_';
        }
        return value;
    };
    return "Functions_" + sanitize(className) + "_" + sanitize(functionName);
}

NameKey OuterNameKey(const SDK::UObject* object) noexcept {
    return object && object->Outer ? ToNameKey(object->Outer->Name) : NameKey{};
}

bool SameOuterName(const SDK::UObject* object, const NameKey& key) noexcept {
    if (key.comparisonIndex < 0) return !object || !object->Outer;
    return object && object->Outer && NameKeyEquals(object->Outer->Name, key);
}

struct FunctionFlagName final {
    std::uint32_t mask;
    const char* name;
};

constexpr std::array<FunctionFlagName, 30> kFunctionFlagNames{{
    {0x00000001u, "Final"},
    {0x00000002u, "RequiredAPI"},
    {0x00000004u, "BlueprintAuthorityOnly"},
    {0x00000008u, "BlueprintCosmetic"},
    {0x00000040u, "Net"},
    {0x00000080u, "NetReliable"},
    {0x00000100u, "NetRequest"},
    {0x00000200u, "Exec"},
    {0x00000400u, "Native"},
    {0x00000800u, "Event"},
    {0x00001000u, "NetResponse"},
    {0x00002000u, "Static"},
    {0x00004000u, "NetMulticast"},
    {0x00008000u, "UbergraphFunction"},
    {0x00010000u, "MulticastDelegate"},
    {0x00020000u, "Public"},
    {0x00040000u, "Private"},
    {0x00080000u, "Protected"},
    {0x00100000u, "Delegate"},
    {0x00200000u, "NetServer"},
    {0x00400000u, "HasOutParms"},
    {0x00800000u, "HasDefaults"},
    {0x01000000u, "NetClient"},
    {0x02000000u, "DLLImport"},
    {0x04000000u, "BlueprintCallable"},
    {0x08000000u, "BlueprintEvent"},
    {0x10000000u, "BlueprintPure"},
    {0x20000000u, "EditorOnly"},
    {0x40000000u, "Const"},
    {0x80000000u, "NetValidate"},
}};

void AppendFunctionFlagsJson(std::ostringstream& out, std::uint32_t flags) {
    out << '[';
    bool first = true;
    for (const FunctionFlagName& entry : kFunctionFlagNames) {
        if ((flags & entry.mask) == 0u) continue;
        if (!first) out << ',';
        first = false;
        out << '"' << entry.name << '"';
    }
    out << ']';
}

std::string NameKeyToString(const NameKey& key) {
    if (key.comparisonIndex < 0) return {};
    SDK::FName name{};
    name.ComparisonIndex = key.comparisonIndex;
    name.Number = key.number;
    return name.ToString();
}

std::uint64_t RecordBusyState(std::uint64_t generation) noexcept {
    return generation << 1U;
}

std::uint64_t RecordReadyState(std::uint64_t generation) noexcept {
    return (generation << 1U) | 1U;
}

std::size_t RecordHash(std::uintptr_t address) noexcept {
    const std::uint64_t value =
        static_cast<std::uint64_t>(address >> 4U) * 11400714819323198485ull;
    return static_cast<std::size_t>(value) & (kRecordCapacity - 1U);
}

void RecordObservedFunction(
    const SDK::UObject* context,
    SDK::UFunction* function,
    std::uint64_t generation) noexcept {
    if (!context || !context->Class || !function || generation == 0) return;
    const SDK::UObject* owner = function->Outer;
    if (!owner) return;

    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(function);
    const NameKey functionName = ToNameKey(function->Name);
    const NameKey ownerName = ToNameKey(owner->Name);
    const std::uint64_t readyState = RecordReadyState(generation);
    const std::uint64_t busyState = RecordBusyState(generation);
    const std::size_t start = RecordHash(address);

    for (std::size_t probe = 0; probe < kRecordProbeLimit; ++probe) {
        RecordSlot& slot = gRecordSlots[(start + probe) & (kRecordCapacity - 1U)];
        std::uint64_t state = slot.state.load(std::memory_order_acquire);
        if (state == readyState) {
            if (slot.functionAddress == address &&
                slot.functionName.comparisonIndex == functionName.comparisonIndex &&
                slot.functionName.number == functionName.number &&
                slot.ownerName.comparisonIndex == ownerName.comparisonIndex &&
                slot.ownerName.number == ownerName.number) {
                return;
            }
            continue;
        }

        // Never steal a slot from an in-flight writer. A later ProcessEvent can
        // retry after that writer publishes, avoiding duplicate entries without
        // adding a spin loop to the game hot path.
        if (state != 0 && (state & 1U) == 0U) return;

        if (!slot.state.compare_exchange_strong(
                state, busyState,
                std::memory_order_acq_rel,
                std::memory_order_acquire)) {
            continue;
        }

        slot.functionAddress = address;
        slot.functionIndex = function->Index;
        slot.functionName = functionName;
        slot.ownerName = ownerName;
        slot.contextClassName = ToNameKey(context->Class->Name);
        // Resolve the Actor classification only for the first successful insert
        // of a unique UFunction. Repeated high-frequency hits return from the
        // READY-slot match above and never pay this extra class-flag read.
        slot.contextIsActor =
            (context->Class->CastFlags & SDK::EClassCastFlags::Actor);
        slot.functionFlags = function->FunctionFlags;
        slot.sequence = gRecordSequence.fetch_add(1, std::memory_order_relaxed) + 1U;
        slot.state.store(readyState, std::memory_order_release);
        return;
    }

    gRecordDropped.fetch_add(1, std::memory_order_relaxed);
}

std::string BlockListJsonLocked() {
    std::ostringstream out;
    out << "\"rules\":[";
    for (std::size_t i = 0; i < gRules.size(); ++i) {
        if (i) out << ',';
        const BlockRule& rule = gRules[i];
        out << "{\"id\":" << rule.id
            << ",\"class_index\":" << rule.classIndex
            << ",\"function_index\":" << rule.functionIndex
            << ",\"class_name\":\"" << JsonEscape(rule.className) << "\""
            << ",\"class_full_name\":\"" << JsonEscape(rule.classFullName) << "\""
            << ",\"function_name\":\"" << JsonEscape(rule.functionName) << "\""
            << ",\"function_full_name\":\"" << JsonEscape(rule.functionFullName) << "\""
            << ",\"blocked_count\":"
            << (rule.blockCount
                    ? rule.blockCount->load(std::memory_order_relaxed)
                    : 0U)
            << '}';
    }
    out << "],\"count\":" << gRules.size();
    return out.str();
}

void PublishSnapshotLocked() {
    if (gRules.empty() && !gRecordingEnabled) {
        gPublishedRuleCount.store(0, std::memory_order_release);
        gPublishedSnapshot.store(nullptr, std::memory_order_release);
        return;
    }

    auto snapshot = std::make_unique<BlockSnapshot>();
    snapshot->recording = gRecordingEnabled;
    snapshot->recordGeneration = gRecordGeneration;
    snapshot->rules.reserve(gRules.size());

    for (const BlockRule& rule : gRules) {
        SDK::UClass* targetClass = ClassByIndex(rule.classIndex);
        SDK::UFunction* function = FunctionByIndex(rule.functionIndex);
        if (!targetClass || !function) continue;
        if (!MatchesFullName(targetClass, rule.classFullName) ||
            !MatchesFullName(function, rule.functionFullName) ||
            !FunctionBelongsToClassHierarchy(targetClass, function)) {
            continue;
        }

        CompiledRule compiled{};
        compiled.functionAddress =
            reinterpret_cast<std::uintptr_t>(function);
        compiled.functionName = ToNameKey(function->Name);
        compiled.functionOwnerName =
            function->Outer ? ToNameKey(function->Outer->Name) : NameKey{};
        compiled.targetClassName = ToNameKey(targetClass->Name);
        compiled.targetClassOuterName = OuterNameKey(targetClass);
        compiled.id = rule.id;
        compiled.blockCount = rule.blockCount;
        snapshot->rules.push_back(compiled);
    }

    std::sort(snapshot->rules.begin(), snapshot->rules.end(),
        [](const CompiledRule& left, const CompiledRule& right) {
            if (left.functionAddress != right.functionAddress) {
                return left.functionAddress < right.functionAddress;
            }
            return left.id < right.id;
        });

    if (snapshot->rules.empty() && !snapshot->recording) {
        gPublishedRuleCount.store(0, std::memory_order_release);
        gPublishedSnapshot.store(nullptr, std::memory_order_release);
        return;
    }

    const BlockSnapshot* published = snapshot.get();
    gSnapshotHistory.push_back(std::move(snapshot));
    gPublishedRuleCount.store(published->rules.size(), std::memory_order_release);
    gPublishedSnapshot.store(published, std::memory_order_release);
}

} // namespace

DebugFunctionRegistry& DebugFunctionRegistry::Instance() noexcept {
    static DebugFunctionRegistry instance;
    return instance;
}

GameTaskResult DebugFunctionRegistry::ScanClasses(
    const std::string& requestJson) noexcept {
    try {
        if (!SDK::UObject::GObjects) return Fail("gobjects_not_ready");
        GameTaskResult discovery;
        if (!runtime_catalog::PrepareReflection(requestJson,&discovery)) return discovery;


        std::int32_t cursor = 0;
        std::int32_t requestedLimit = 256;
        std::int32_t scanLimit = -1;
        std::int32_t budgetUs = 1000;
        (void)TryExtractJsonInt32(requestJson, "cursor", &cursor);
        (void)TryExtractJsonInt32(requestJson, "limit", &requestedLimit);
        (void)TryExtractJsonInt32(requestJson, "scan_limit", &scanLimit);
        (void)TryExtractJsonInt32(requestJson, "budget_us", &budgetUs);
        cursor = std::max<std::int32_t>(0, cursor);
        requestedLimit = std::clamp<std::int32_t>(requestedLimit, 32, 4096);
        budgetUs = std::clamp<std::int32_t>(budgetUs, 200, 10000);

        const std::int32_t currentCount = SDK::UObject::GObjects->Num();
        scanLimit = currentCount; // packages may register classes during the scan
        cursor = std::min(cursor, scanLimit);

        const auto started = std::chrono::steady_clock::now();
        std::int32_t index = cursor;
        std::int32_t visited = 0;
        std::ostringstream rows;
        rows << "\"classes\":[";
        bool first = true;
        for (; index < scanLimit && visited < requestedLimit; ++index, ++visited) {
            SDK::UClass* type = ClassByIndex(index);
            if (type) {
                const std::string name = type->GetName();
                const std::string fullName = type->GetFullName();
                if (!name.empty() && !fullName.empty()) {
                    if (!first) rows << ',';
                    first = false;
                    rows << "{\"object_index\":" << index
                         << ",\"name\":\"" << JsonEscape(name) << "\""
                         << ",\"full_name\":\"" << JsonEscape(fullName) << "\""
                         << ",\"source\":\"" << ClassSource(name, fullName) << "\""
                         << ",\"is_actor\":"
                         << ((type->CastFlags & SDK::EClassCastFlags::Actor) ? "true" : "false")
                         << '}';
                }
            }
            if ((visited & 7) == 7) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - started).count();
                if (elapsed >= budgetUs) { ++index; ++visited; break; }
            }
        }
        rows << ']'
             << ",\"cursor\":" << index
             << ",\"scan_limit\":" << scanLimit
             << ",\"visited\":" << visited
             << ",\"done\":" << (index >= scanLimit ? "true" : "false");
        return Ok(rows.str());
    } catch (...) {
        return Fail("debug_class_scan_failed");
    }
}

GameTaskResult DebugFunctionRegistry::QueryFunctions(
    const std::string& requestJson) noexcept {
    try {
        std::int32_t classIndex = -1;
        if (!TryExtractJsonInt32(requestJson, "class_index", &classIndex)) {
            return Fail("class_index_missing");
        }
        const std::string expectedFullName =
            ExtractJsonString(requestJson, "class_full_name");
        SDK::UClass* targetClass = ResolveRequestClass(classIndex, expectedFullName);
        if (!targetClass) return Fail("class_not_loaded");
        if (!expectedFullName.empty() &&
            !MatchesFullName(targetClass, expectedFullName)) {
            return Fail("class_changed_refresh_required");
        }

        std::ostringstream rows;
        rows << "\"class_index\":" << targetClass->Index
             << ",\"class_name\":\"" << JsonEscape(targetClass->GetName()) << "\""
             << ",\"class_full_name\":\"" << JsonEscape(targetClass->GetFullName()) << "\""
             << ",\"functions\":[";

        bool first = true;
        std::size_t classDepth = 0;
        std::size_t classGuard = 0;
        for (SDK::UStruct* type = targetClass;
             type && classGuard < 4096;
             type = type->Super, ++classGuard, ++classDepth) {
            const std::string ownerName = type->GetName();
            const std::string ownerFullName = type->GetFullName();
            std::size_t fieldGuard = 0;
            for (SDK::UField* field = type->Children;
                 field && fieldGuard < 65536;
                 field = field->Next, ++fieldGuard) {
                if (!HasTypeFlag(field, SDK::EClassCastFlags::Function)) continue;
                auto* function = static_cast<SDK::UFunction*>(field);
                if (function->Index < 0) continue;
                if (ObjectByIndex(function->Index) != function) continue;

                if (!first) rows << ',';
                first = false;
                const std::string functionName = function->GetName();
                const std::string functionFullName = function->GetFullName();
                rows << "{\"object_index\":" << function->Index
                     << ",\"name\":\"" << JsonEscape(functionName) << "\""
                     << ",\"full_name\":\"" << JsonEscape(functionFullName) << "\""
                     << ",\"owner_class\":\"" << JsonEscape(ownerName) << "\""
                     << ",\"owner_full_name\":\"" << JsonEscape(ownerFullName) << "\""
                     << ",\"inherited\":" << (classDepth > 0 ? "true" : "false")
                     << ",\"native\":"
                     << ((function->FunctionFlags & 0x400u) != 0u ? "true" : "false")
                     << ",\"flags_raw\":" << function->FunctionFlags
                     << ",\"flags\":";
                AppendFunctionFlagsJson(rows, function->FunctionFlags);
                rows << ",\"pure\":"
                     << ((function->FunctionFlags & 0x10000000u) != 0u ? "true" : "false")
                     << '}';
            }
        }
        rows << ']';
        return Ok(rows.str());
    } catch (...) {
        return Fail("debug_function_query_failed");
    }
}


GameTaskResult DebugFunctionRegistry::QueryFunctionParameters(
    const std::string& requestJson) noexcept {
    try {
        std::int32_t classIndex = -1;
        std::int32_t functionIndex = -1;
        if (!TryExtractJsonInt32(requestJson, "class_index", &classIndex)) {
            return Fail("class_index_missing");
        }
        if (!TryExtractJsonInt32(requestJson, "function_index", &functionIndex)) {
            return Fail("function_index_missing");
        }
        const std::string classFullName = ExtractJsonString(requestJson, "class_full_name");
        const std::string functionFullName = ExtractJsonString(requestJson, "function_full_name");
        bool strictIdentity = false;
        (void)TryExtractJsonBool(requestJson, "scan_identity_only", &strictIdentity);
        SDK::UClass* targetClass = strictIdentity ? ClassByIndex(classIndex) :
            ResolveRequestClass(classIndex, classFullName);
        if (!targetClass) return Fail("class_not_loaded");
        if (!classFullName.empty() && !MatchesFullName(targetClass, classFullName)) {
            return Fail("class_changed_refresh_required");
        }
        SDK::UFunction* function = FunctionByIndex(functionIndex);
        if ((!function || !FunctionBelongsToClassHierarchy(targetClass, function) ||
             (!functionFullName.empty() && !MatchesFullName(function, functionFullName))) &&
            !functionFullName.empty() && !strictIdentity) {
            function = FindFunctionInClassHierarchyByFullName(targetClass, functionFullName);
        }
        if (!function) return Fail("function_not_loaded");
        if (!functionFullName.empty() && !MatchesFullName(function, functionFullName)) {
            return Fail("function_changed_refresh_required");
        }
        if (!FunctionBelongsToClassHierarchy(targetClass, function)) {
            return Fail("function_not_in_selected_class");
        }
        if (function->Size < 0 || function->Size > (1 << 20)) {
            return Fail("function_parameter_buffer_invalid");
        }

        std::ostringstream rows;
        rows << "\"class_index\":" << targetClass->Index
             << ",\"class_name\":\"" << JsonEscape(targetClass->GetName()) << "\""
             << ",\"class_full_name\":\"" << JsonEscape(targetClass->GetFullName()) << "\""
             << ",\"function_index\":" << function->Index
             << ",\"function_name\":\"" << JsonEscape(function->GetName()) << "\""
             << ",\"function_full_name\":\"" << JsonEscape(function->GetFullName()) << "\""
             << ",\"call_name\":\"" << JsonEscape(DeveloperFunctionName(targetClass->GetName(), function->GetName())) << "\""
             << ",\"params_size\":" << function->Size
             << ",\"static\":" << ((function->FunctionFlags & 0x2000u) != 0u ? "true" : "false")
             << ",\"function_flags_raw\":" << function->FunctionFlags
             << ",\"function_flags\":";
        AppendFunctionFlagsJson(rows, function->FunctionFlags);
        rows << ",\"pure\":"
             << ((function->FunctionFlags & 0x10000000u) != 0u ? "true" : "false")
             << ",\"parameters\":[";

        // SECOMMAND keeps callable inputs and readable outputs as two separate
        // concepts.  In/out reference parameters appear in both collections: they
        // must be supplied as arguments and can also be read after ProcessEvent.
        std::ostringstream parameters;
        std::ostringstream returns;
        bool firstParameter = true;
        bool firstReturn = true;
        bool allSupported = true;
        std::size_t guard = 0;
        for (SDK::FField* field = function->ChildProperties;
             field && guard < 4096; field = field->Next, ++guard) {
            auto* property = static_cast<SDK::FProperty*>(field);
            if (!property || (property->PropertyFlags & kParmFlag) == 0) continue;
            const bool supported = InvokePropertySupported(property, 0);
            allSupported = allSupported && supported;
            const bool isReturn = (property->PropertyFlags & kReturnParmFlag) != 0;
            const bool isOut = (property->PropertyFlags & kOutParmFlag) != 0 && (property->PropertyFlags & kConstParmFlag) == 0;
            const bool isReference = (property->PropertyFlags & kReferenceParmFlag) != 0;
            std::ostringstream descriptor;
            AppendInvokePropertyDescriptorJson(descriptor, property, 0, &supported);
            const std::string encoded = descriptor.str();
            if (!isReturn && (!isOut || isReference)) {
                if (!firstParameter) parameters << ',';
                firstParameter = false;
                parameters << encoded;
            }
            if (isReturn || isOut) {
                if (!firstReturn) returns << ',';
                firstReturn = false;
                returns << encoded;
            }
        }
        if (guard >= 4096) return Fail("function_parameter_guard_exceeded");

        rows << parameters.str() << "]" << ",\"returns\":[" << returns.str() << "]"
             << ",\"callable\":" << (allSupported ? "true" : "false");
        return Ok(rows.str());
    } catch (...) {
        return Fail("debug_function_parameter_query_failed");
    }
}


namespace {
bool DumpNameAppend(const SDK::FName* name,SDK::FString* out) noexcept {
    __try {
        if(!SDK::FName::AppendString)SDK::FName::InitInternal();
        reinterpret_cast<void(*)(const SDK::FName*,SDK::FString&)>(SDK::FName::AppendString)(name,*out);
        return true;
    } __except(EXCEPTION_EXECUTE_HANDLER){return false;}
}
std::string DumpBlueprintName(const SDK::FName& name){
    // AppendString may grow the buffer through the engine allocator.
    SDK::FEngineString buffer(1024);
    if(name.ComparisonIndex>=0 && name.Number<1000000 && DumpNameAppend(&name,&buffer))return buffer.ToString();
    return "Name("+std::to_string(name.ComparisonIndex)+","+std::to_string(name.Number)+")";
}
}
GameTaskResult DebugFunctionRegistry::DumpBlueprint(const std::string& requestJson) noexcept {
    try {
        std::int32_t classIndex = -1;
        std::int32_t functionIndex = -1;
        if (!TryExtractJsonInt32(requestJson, "class_index", &classIndex)) {
            return Fail("class_index_missing");
        }
        if (!TryExtractJsonInt32(requestJson, "function_index", &functionIndex)) {
            return Fail("function_index_missing");
        }
        const std::string classFullName = ExtractJsonString(requestJson, "class_full_name");
        const std::string functionFullName = ExtractJsonString(requestJson, "function_full_name");
        bool strictIdentity = false;
        (void)TryExtractJsonBool(requestJson, "scan_identity_only", &strictIdentity);
        SDK::UClass* targetClass = strictIdentity ? ClassByIndex(classIndex) :
            ResolveRequestClass(classIndex, classFullName);
        if (!targetClass) return Fail("class_not_loaded");
        if (!classFullName.empty() && !MatchesFullName(targetClass, classFullName)) {
            return Fail("class_changed_refresh_required");
        }
        SDK::UFunction* function = FunctionByIndex(functionIndex);
        if ((!function || !FunctionBelongsToClassHierarchy(targetClass, function) ||
             (!functionFullName.empty() && !MatchesFullName(function, functionFullName))) &&
            !functionFullName.empty() && !strictIdentity) {
            function = FindFunctionInClassHierarchyByFullName(targetClass, functionFullName);
        }
        if (!function) return Fail("function_not_loaded");
        if (!functionFullName.empty() && !MatchesFullName(function, functionFullName)) {
            return Fail("function_changed_refresh_required");
        }
        if (!FunctionBelongsToClassHierarchy(targetClass, function)) {
            return Fail("function_not_in_selected_class");
        }

        struct ScriptArray {const std::uint8_t* data;std::int32_t num,max;};
        static_assert(offsetof(SDK::UStruct,MinAlignemnt)+sizeof(std::int32_t)==0x60,"UE4.27 Script layout");
        ScriptArray script{};SIZE_T copied=0;
        if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const char*>(function)+0x60,&script,sizeof(script),&copied)||copied!=sizeof(script)||script.num<0||script.max<script.num||script.num>(1<<20))return Fail("blueprint_script_invalid");
        std::int32_t cursor=0,limit=48,budget=1000;
        (void)TryExtractJsonInt32(requestJson,"cursor",&cursor);(void)TryExtractJsonInt32(requestJson,"limit",&limit);(void)TryExtractJsonInt32(requestJson,"budget_us",&budget);
        if(cursor<0||cursor>script.num)return Fail("blueprint_cursor_invalid");
        limit=std::clamp(limit,1,48);budget=std::clamp(budget,250,2000);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(script.num));
        if(script.num&&(!script.data||!ReadProcessMemory(GetCurrentProcess(),script.data,bytes.data(),bytes.size(),&copied)||copied!=bytes.size()))return Fail("blueprint_script_unreadable");
        // Resolve field names only from actual reflected property chains, not
        // arbitrary bytecode pointer operands or user-provided addresses.
        std::unordered_map<std::uint64_t,std::string> fields;
        std::unordered_set<SDK::FFieldClass*> fieldClasses;std::size_t remainingFields=512;
        auto addFields=[&](SDK::UStruct* type){unsigned guard=0;for(auto* f=type?type->ChildProperties:nullptr;f&&guard++<128&&remainingFields;f=f->Next){--remainingFields;fields.emplace(reinterpret_cast<std::uint64_t>(f),f->Name.ToString());fieldClasses.insert(f->ClassPrivate);}};
        addFields(function);unsigned depth=0;for(auto* c=static_cast<SDK::UStruct*>(targetClass);c&&depth++<64;c=c->Super)addFields(c);
        kismet427::Reader reader(bytes);reader.cursor=static_cast<std::size_t>(cursor);
        reader.reference=[&](std::uint64_t pointer,bool field){
            if(field){const auto it=fields.find(pointer);if(it!=fields.end())return it->second;
                SDK::FField header{};SIZE_T read=0;
                if(ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const void*>(pointer),&header,sizeof(header),&read)&&read==sizeof(header)&&fieldClasses.count(header.ClassPrivate))return DumpBlueprintName(header.Name);
                return std::string("<unresolved property>");}
            std::int32_t index=-1;SIZE_T read=0;
            if(!ReadProcessMemory(GetCurrentProcess(),reinterpret_cast<const char*>(pointer)+offsetof(SDK::UObject,Index),&index,sizeof(index),&read)||read!=sizeof(index))return std::string("<expired object>");
            auto* object=ObjectByIndex(index);return object&&reinterpret_cast<std::uint64_t>(object)==pointer?object->GetFullName():std::string("<expired object>");
        };
        // FScriptName is 12 bytes in UE4.27, distinct from SDK FName (8).
        // Name operands use an SEH-protected engine append. Invalid or expired
        // pool entries remain explicit numeric identifiers.
        reader.name=[&](std::uint32_t comparison,std::uint32_t number){
            SDK::FName n{};n.ComparisonIndex=static_cast<std::int32_t>(comparison);n.Number=number;
            // Bytecode is engine-authored; comparison still must be a valid
            // pool entry. ReadNameSafe protects the engine's pool conversion.
            return DumpBlueprintName(n);
        };
        std::ostringstream out;out<<"\"function_full_name\":\""<<JsonEscape(function->GetFullName())<<"\",\"byte_count\":"<<script.num
            <<",\"native\":"<<((function->FunctionFlags&0x400u)?"true":"false")<<",\"format\":\"UE4.27 Kismet readable control flow\",\"statements\":[";
        bool first=true,failed=false;std::string error;unsigned count=0;const auto started=std::chrono::steady_clock::now();
        reader.checkpoint=[&](){if(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-started).count()>budget+1000)throw std::runtime_error("statement_time_budget_exceeded");};
        while(reader.cursor<bytes.size()&&count<static_cast<unsigned>(limit)){
            const auto at=reader.cursor;reader.ops=0;
            try{const auto text=reader.expr();if(!first)out<<',';first=false;out<<"{\"offset\":"<<at<<",\"label\":\""<<kismet427::Reader::label(static_cast<std::uint32_t>(at))<<"\",\"logic\":\""<<JsonEscape(text)<<"\"}";++count;}
            catch(const std::exception& e){reader.cursor=at;failed=true;error=e.what();break;}
            if(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-started).count()>=budget)break;
        }
        out<<"],\"next_cursor\":"<<reader.cursor<<",\"done\":"<<(reader.cursor==bytes.size()?"true":"false")<<",\"decode_failed\":"<<(failed?"true":"false")
           <<",\"decode_error\":\""<<JsonEscape(error)<<"\",\"note\":\""<<(script.num?"Readable bytecode, not original Blueprint nodes; unresolved operands are explicitly marked.":(function->FunctionFlags&0x400u)?"Native C++ function has no Kismet body.":"Function has no Kismet body.")<<"\"";
        return Ok(out.str());
    }catch(...){return Fail("blueprint_dump_failed");}
}

GameTaskResult DebugFunctionRegistry::QueryFunctionParametersBatch(
    const std::string& requestJson) noexcept {
    try {
        const std::string rawFunctions = ExtractJsonRawValue(requestJson, "functions");
        const auto functions = SplitJsonArrayRaw(rawFunctions, 256);
        if (functions.empty()) return Fail("function_batch_missing");

        std::int32_t cursor = 0;
        std::int32_t requestedLimit = 16;
        std::int32_t budgetUs = 1000;
        (void)TryExtractJsonInt32(requestJson, "cursor", &cursor);
        (void)TryExtractJsonInt32(requestJson, "limit", &requestedLimit);
        (void)TryExtractJsonInt32(requestJson, "budget_us", &budgetUs);
        cursor = std::clamp<std::int32_t>(cursor, 0,
            static_cast<std::int32_t>(functions.size()));
        requestedLimit = std::clamp<std::int32_t>(requestedLimit, 1, 32);
        budgetUs = std::clamp<std::int32_t>(budgetUs, 250, 4000);

        const auto started = std::chrono::steady_clock::now();
        std::int32_t index = cursor;
        std::int32_t processed = 0;
        std::ostringstream rows;
        rows << "\"items\":[";
        bool first = true;
        for (; index < static_cast<std::int32_t>(functions.size()) &&
                    processed < requestedLimit;) {
            const std::string& item = functions[static_cast<std::size_t>(index)];
            std::int32_t classIndex = -1;
            std::int32_t functionIndex = -1;
            (void)TryExtractJsonInt32(item, "class_index", &classIndex);
            (void)TryExtractJsonInt32(item, "function_index", &functionIndex);
            const std::string classFullName = ExtractJsonString(item, "class_full_name");
            const std::string functionFullName = ExtractJsonString(item, "function_full_name");
            std::ostringstream single;
            single << "{\"class_index\":" << classIndex
                   << ",\"function_index\":" << functionIndex
                   << ",\"class_full_name\":\"" << JsonEscape(classFullName)
                   << "\",\"function_full_name\":\"" << JsonEscape(functionFullName)
                   << "\",\"scan_identity_only\":true}";
            const GameTaskResult result = QueryFunctionParameters(single.str());
            if (!first) rows << ',';
            first = false;
            rows << "{\"function_full_name\":\"" << JsonEscape(functionFullName)
                 << "\",\"ok\":" << (result.ok ? "true" : "false");
            if (result.ok) {
                rows << ",\"metadata\":" << result.dataJson;
            } else {
                rows << ",\"error\":\"" << JsonEscape(result.error) << '\"';
            }
            rows << '}';

            ++index;
            ++processed;
            // A batch is deliberately bounded by elapsed game-thread time. A
            // complex nested struct may consume the whole slice by itself; in
            // that case the next request continues at the following function.
            if (processed > 0 &&
                std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - started).count() >= budgetUs) {
                break;
            }
        }
        rows << "]"
             << ",\"cursor\":" << index
             << ",\"processed\":" << processed
             << ",\"total\":" << functions.size()
             << ",\"done\":" << (index >= static_cast<std::int32_t>(functions.size()) ? "true" : "false");
        return Ok(rows.str());
    } catch (...) {
        return Fail("debug_function_parameter_batch_failed");
    }
}

GameTaskResult DebugFunctionRegistry::InvokeFunction(
    const std::string& requestJson) noexcept {
    try {
        NativeValueScope nativeScope(requestJson);
        std::int32_t classIndex = -1;
        std::int32_t functionIndex = -1;
        std::int32_t objectIndex = -1;
        if (!TryExtractJsonInt32(requestJson, "class_index", &classIndex)) {
            return Fail("class_index_missing");
        }
        if (!TryExtractJsonInt32(requestJson, "function_index", &functionIndex)) {
            return Fail("function_index_missing");
        }
        (void)TryExtractJsonInt32(requestJson, "object_index", &objectIndex);
        const std::string classFullName = ExtractJsonString(requestJson, "class_full_name");
        const std::string functionFullName = ExtractJsonString(requestJson, "function_full_name");
        const std::string objectFullName = ExtractJsonString(requestJson, "object_full_name");
        const std::string objectPath = ExtractJsonString(requestJson, "object_path");
        const std::string argsRaw = [&]() {
            // NativeBridge passes the complete authenticated IPC envelope to
            // NativeRuntime, so function arguments live under params.args, not
            // at the root of requestJson.  ExtractJsonRawValue intentionally
            // searches the complete envelope and returns the raw args object;
            // once we have that object, ExtractTopLevelJsonRawValue below is
            // the correct strict parser for individual reflected parameters.
            std::string raw = ExtractJsonRawValue(requestJson, "args");
            return raw.empty() ? std::string("{}") : raw;
        }();

        SDK::UClass* targetClass = ResolveRequestClass(classIndex, classFullName);
        if (!targetClass) return Fail("class_not_loaded");
        if (!classFullName.empty() && !MatchesFullName(targetClass, classFullName)) {
            return Fail("class_changed_refresh_required");
        }
        SDK::UFunction* function = FunctionByIndex(functionIndex);
        if ((!function || !FunctionBelongsToClassHierarchy(targetClass, function) ||
             (!functionFullName.empty() && !MatchesFullName(function, functionFullName))) &&
            !functionFullName.empty()) {
            function = FindFunctionInClassHierarchyByFullName(targetClass, functionFullName);
        }
        if (!function) return Fail("function_not_loaded");
        if (!functionFullName.empty() && !MatchesFullName(function, functionFullName)) {
            return Fail("function_changed_refresh_required");
        }
        if (!FunctionBelongsToClassHierarchy(targetClass, function)) {
            return Fail("function_not_in_selected_class");
        }
        if (function->Size < 0 || function->Size > (1 << 20)) {
            return Fail("function_parameter_buffer_invalid");
        }

        SDK::UObject* context = nullptr;
        const bool isStatic = (function->FunctionFlags & 0x2000u) != 0u;
        if (isStatic) {
            context = targetClass->DefaultObject;
        } else {
            context = ResolveRequestObject(
                objectIndex, objectFullName, objectPath, targetClass, true);
        }
        if (!context) return Fail(isStatic ? "class_default_object_not_loaded" : "function_target_not_found");

        gNativeValueSource=context;
        std::vector<std::uint8_t> params(static_cast<std::size_t>(std::max(0, function->Size)), 0);
        InvokeMarshalArena arena;
        std::size_t guard = 0;
        for (SDK::FField* field = function->ChildProperties;
             field && guard < 4096; field = field->Next, ++guard) {
            auto* property = static_cast<SDK::FProperty*>(field);
            if (!property || (property->PropertyFlags & kParmFlag) == 0) continue;
            if (!InvokePropertySupported(property, 0)) {
                return Fail(std::string("function_argument_type_unsupported:") + property->Name.ToString() + ":" + PropertyDisplayType(property));
            }
            const int count = std::max(1, property->ArrayDim);
            const std::int64_t end = static_cast<std::int64_t>(property->Offset) +
                static_cast<std::int64_t>(count) * property->ElementSize;
            if (property->Offset < 0 || property->ElementSize <= 0 || end > function->Size) {
                return Fail(std::string("function_argument_layout_invalid:") + property->Name.ToString());
            }
            std::uint8_t* address = params.data() + property->Offset;
            if (PropertyTypeName(property) == "ArrayProperty") {
                // Track top-level script arrays whether used as input, output or return
                // values, so temporary allocations are always reclaimed after result
                // serialization.  Nested input arrays are tracked by WriteInvokeValue.
                arena.TrackArray(reinterpret_cast<RawScriptArray*>(address));
            }
            const bool isReturn = (property->PropertyFlags & kReturnParmFlag) != 0;
            const bool isOut = (property->PropertyFlags & kOutParmFlag) != 0 && (property->PropertyFlags & kConstParmFlag) == 0;
            const bool isReference = (property->PropertyFlags & kReferenceParmFlag) != 0;
            if (isReturn || (isOut && !isReference)) {
                for(int i=0;i<count;i++)if(!PrepareNativeOut(property,address+i*property->ElementSize,&arena))return Fail("native_output_initialization_failed");
                continue;
            }

            const std::string parameterName = property->Name.ToString();
            const std::string raw = ExtractTopLevelJsonRawValue(argsRaw, parameterName);
            if (raw.empty()) {
                if (count == 1 && (parameterName == "WorldContextObject" ||
                    parameterName == "__WorldContext" || parameterName == "WorldContext" ||
                    parameterName == "GetWorldContentObject") &&
                    (PropertyTypeName(property) == "ObjectProperty" ||
                     PropertyTypeName(property) == "ObjectPropertyBase")) {
                    auto* currentWorld = world::CurrentGameWorld();
                    auto* objectProperty = static_cast<SDK::FObjectPropertyBase*>(property);
                    if (!currentWorld || (objectProperty->PropertyClass &&
                        !ObjectIsInstanceOf(currentWorld, objectProperty->PropertyClass))) {
                        return Fail("world_context_not_ready");
                    }
                    *reinterpret_cast<SDK::UObject**>(address) = currentWorld;
                    continue;
                }
                return Fail(std::string("function_argument_missing:") + property->Name.ToString());
            }
            if (count == 1) {
                if (!WriteInvokeValue(property, address, raw, &arena)) {
                    return Fail(std::string("function_argument_invalid:") + property->Name.ToString());
                }
            } else {
                const auto items = SplitJsonArrayRaw(raw, static_cast<std::size_t>(count));
                if (items.size() != static_cast<std::size_t>(count)) {
                    return Fail(std::string("function_argument_static_array_size_invalid:") + property->Name.ToString());
                }
                for (int i = 0; i < count; ++i) {
                    if (!WriteInvokeValue(property, address + i * property->ElementSize,
                                          items[static_cast<std::size_t>(i)], &arena)) {
                        return Fail(std::string("function_argument_invalid:") + property->Name.ToString());
                    }
                }
            }
        }
        if (guard >= 4096) return Fail("function_parameter_guard_exceeded");

        const auto callSequence = gNativeCallFailureSequence;
        context->ProcessEvent(function, params.empty() ? nullptr : params.data());
        if (gNativeCallFailureSequence != callSequence) {
            // Engine unwinding may have resized or partially destroyed nested
            // values. Neither serialize nor destruct stale ownership headers.
            arena.arrays.clear();arena.nativeValues.clear();
            return Fail("function_native_call_failed_results_discarded");
        }
        arena.arrays.clear();arena.nativeValues.clear();
        for (SDK::FField* field = function->ChildProperties; field; field = field->Next) {
            auto* property = static_cast<SDK::FProperty*>(field);
            if ((property->PropertyFlags & kParmFlag) == 0) continue;
            for (int i = 0; i < property->ArrayDim; ++i) {
                if (!TrackInvokeResources(property, params.data() + property->Offset +
                        i * property->ElementSize, &arena)) return Fail("function_result_layout_invalid");
            }
        }

        std::ostringstream result;
        result << "\"class_index\":" << targetClass->Index
               << ",\"class_full_name\":\"" << JsonEscape(targetClass->GetFullName()) << "\""
               << ",\"function_index\":" << function->Index
               << ",\"function_name\":\"" << JsonEscape(function->GetName()) << "\""
               << ",\"function_full_name\":\"" << JsonEscape(function->GetFullName()) << "\""
               << ",\"target_index\":" << context->Index
               << ",\"target_full_name\":\"" << JsonEscape(context->GetFullName()) << "\""
               << ",\"return\":";

        SDK::FProperty* returnProperty = nullptr;
        for (SDK::FField* field = function->ChildProperties; field; field = field->Next) {
            auto* property = static_cast<SDK::FProperty*>(field);
            if (property && (property->PropertyFlags & kReturnParmFlag) != 0) {
                returnProperty = property;
                break;
            }
        }
        if (returnProperty) {
            const int count = std::max(1, returnProperty->ArrayDim);
            if (count == 1) {
                if (!AppendInvokeValueJson(result, returnProperty, params.data() + returnProperty->Offset)) return Fail("function_result_encode_failed");
            } else {
                result << '[';
                for (int i = 0; i < count; ++i) {
                    if (i) result << ',';
                    if (!AppendInvokeValueJson(result, returnProperty,
                        params.data() + returnProperty->Offset + i * returnProperty->ElementSize)) return Fail("function_result_encode_failed");
                }
                result << ']';
            }
        } else {
            result << "null";
        }

        result << ",\"out\":{";
        bool firstOut = true;
        for (SDK::FField* field = function->ChildProperties; field; field = field->Next) {
            auto* property = static_cast<SDK::FProperty*>(field);
            if (!property || (property->PropertyFlags & kOutParmFlag) == 0 ||
                (property->PropertyFlags & (kReturnParmFlag | kConstParmFlag)) != 0) continue;
            if (!firstOut) result << ',';
            firstOut = false;
            result << "\"" << JsonEscape(property->Name.ToString()) << "\":";
            const int count = std::max(1, property->ArrayDim);
            if (count == 1) {
                if (!AppendInvokeValueJson(result, property, params.data() + property->Offset)) return Fail("function_result_encode_failed");
            } else {
                result << '[';
                for (int i = 0; i < count; ++i) {
                    if (i) result << ',';
                    if (!AppendInvokeValueJson(result, property,
                        params.data() + property->Offset + i * property->ElementSize)) return Fail("function_result_encode_failed");
                }
                result << ']';
            }
        }
        result << '}' << ",\"returns\":{";
        bool firstNamedReturn = true;
        for (SDK::FField* field = function->ChildProperties; field; field = field->Next) {
            auto* property = static_cast<SDK::FProperty*>(field);
            if (!property || (property->PropertyFlags & kParmFlag) == 0) continue;
            const bool isReturn = (property->PropertyFlags & kReturnParmFlag) != 0;
            const bool isOut = (property->PropertyFlags & kOutParmFlag) != 0 && (property->PropertyFlags & kConstParmFlag) == 0;
            if (!isReturn && !isOut) continue;
            if (!firstNamedReturn) result << ',';
            firstNamedReturn = false;
            result << "\"" << JsonEscape(property->Name.ToString()) << "\":";
            const int count = std::max(1, property->ArrayDim);
            if (count == 1) {
                if (!AppendInvokeValueJson(result, property, params.data() + property->Offset)) return Fail("function_result_encode_failed");
            } else {
                result << '[';
                for (int i = 0; i < count; ++i) {
                    if (i) result << ',';
                    if (!AppendInvokeValueJson(result, property,
                        params.data() + property->Offset + i * property->ElementSize)) return Fail("function_result_encode_failed");
                }
                result << ']';
            }
        }
        result << '}';
        auto response=Ok(result.str());nativeScope.Commit();return response;
    } catch (...) {
        return Fail("debug_function_invoke_failed");
    }
}

GameTaskResult DebugFunctionRegistry::ScanDeveloperSymbols(
    const std::string& requestJson) noexcept {
    try {
        if (!SDK::UObject::GObjects) return Fail("gobjects_not_ready");
        GameTaskResult discovery;
        if (!runtime_catalog::PrepareReflection(requestJson,&discovery)) return discovery;

        std::int32_t cursor = 0;
        std::int32_t requestedLimit = 256;
        std::int32_t scanLimit = -1;
        std::int32_t budgetUs = 1250;
        (void)TryExtractJsonInt32(requestJson, "cursor", &cursor);
        (void)TryExtractJsonInt32(requestJson, "limit", &requestedLimit);
        (void)TryExtractJsonInt32(requestJson, "scan_limit", &scanLimit);
        (void)TryExtractJsonInt32(requestJson, "budget_us", &budgetUs);
        cursor = std::max<std::int32_t>(0, cursor);
        requestedLimit = std::clamp<std::int32_t>(requestedLimit, 32, 4096);
        budgetUs = std::clamp<std::int32_t>(budgetUs, 250, 4000);
        const std::int32_t count = SDK::UObject::GObjects->Num();
        scanLimit = count; // do not drop classes appended after the first page
        cursor = std::min(cursor, scanLimit);

        const auto started = std::chrono::steady_clock::now();
        std::int32_t index = cursor;
        std::int32_t visited = 0;
        std::ostringstream classes;
        std::ostringstream functions;
        std::ostringstream actors;
        classes << "\"classes\":[";
        functions << "\"functions\":[";
        actors << "\"actors\":[";
        bool firstClass = true;
        bool firstFunction = true;
        bool firstActor = true;

        for (; index < scanLimit && visited < requestedLimit; ++index, ++visited) {
            SDK::UObject* object = ObjectByIndex(index);
            if (!object || object->Index != index) continue;

            if (HasTypeFlag(object, SDK::EClassCastFlags::Class)) {
                auto* type = static_cast<SDK::UClass*>(object);
                const std::string name = type->GetName();
                const std::string full = type->GetFullName();
                if (!name.empty() && !full.empty()) {
                    if (!firstClass) classes << ',';
                    firstClass = false;
                    // Keep the global developer scan intentionally shallow. Property
                    // metadata is fetched on demand for the one class currently being
                    // completed, otherwise large SDKs pay class×property traversal cost
                    // during every scan and can visibly hitch the game thread.
                    classes << "{\"object_index\":" << index
                            << ",\"name\":\"" << JsonEscape(name) << "\""
                            << ",\"full_name\":\"" << JsonEscape(full) << "\""
                            << ",\"super_full_name\":\"" << JsonEscape(type->Super ? type->Super->GetFullName() : std::string{}) << "\""
                            << ",\"source\":\"" << ClassSource(name, full) << "\""
                            << ",\"is_actor\":" << ((type->CastFlags & SDK::EClassCastFlags::Actor) ? "true" : "false")
                            << '}';
                }
            } else if (HasTypeFlag(object, SDK::EClassCastFlags::Function)) {
                auto* function = static_cast<SDK::UFunction*>(object);
                auto* owner = function->Outer && HasTypeFlag(function->Outer, SDK::EClassCastFlags::Class)
                    ? static_cast<SDK::UClass*>(function->Outer) : nullptr;
                if (owner) {
                    if (!firstFunction) functions << ',';
                    firstFunction = false;
                    functions << "{\"object_index\":" << index
                              << ",\"name\":\"" << JsonEscape(function->GetName()) << "\""
                              << ",\"full_name\":\"" << JsonEscape(function->GetFullName()) << "\""
                              << ",\"owner_class_index\":" << owner->Index
                              << ",\"owner_class\":\"" << JsonEscape(owner->GetName()) << "\""
                              << ",\"owner_full_name\":\"" << JsonEscape(owner->GetFullName()) << "\""
                              << ",\"call_name\":\"" << JsonEscape(DeveloperFunctionName(owner->GetName(), function->GetName())) << "\""
                              << ",\"native\":" << ((function->FunctionFlags & 0x400u) ? "true" : "false")
                              << ",\"static\":" << ((function->FunctionFlags & 0x2000u) ? "true" : "false")
                              << ",\"flags_raw\":" << function->FunctionFlags
                              << ",\"flags\":";
                    AppendFunctionFlagsJson(functions, function->FunctionFlags);
                    functions << ",\"pure\":" << ((function->FunctionFlags & 0x10000000u) ? "true" : "false")
                              << '}';
                }
            } else if (object->Class && (object->Class->CastFlags & SDK::EClassCastFlags::Actor) && !object->IsDefaultObject()) {
                if (!firstActor) actors << ',';
                firstActor = false;
                actors << "{\"object_index\":" << index
                       << ",\"name\":\"" << JsonEscape(object->GetName()) << "\""
                       << ",\"full_name\":\"" << JsonEscape(object->GetFullName()) << "\""
                       << ",\"class_name\":\"" << JsonEscape(object->Class->GetName()) << "\""
                       << ",\"class_full_name\":\"" << JsonEscape(object->Class->GetFullName()) << "\""
                       << ",\"class_lineage\":[";
                bool firstLineage = true;
                std::size_t lineageGuard = 0;
                for (SDK::UStruct* type = object->Class;
                     type && lineageGuard < 64; type = type->Super, ++lineageGuard) {
                    const std::string lineageName = type->GetName();
                    if (lineageName.empty()) continue;
                    if (!firstLineage) actors << ',';
                    firstLineage = false;
                    actors << '\"' << JsonEscape(lineageName) << '\"';
                }
                actors << "]}";
            }

            if ((visited & 7) == 7) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - started).count();
                if (elapsed >= budgetUs) { ++index; ++visited; break; }
            }
        }
        classes << ']';
        functions << ']';
        actors << ']';
        std::ostringstream result;
        result << classes.str() << ',' << functions.str() << ',' << actors.str()
               << ",\"cursor\":" << index
               << ",\"scan_limit\":" << scanLimit
               << ",\"visited\":" << visited
               << ",\"done\":" << (index >= scanLimit ? "true" : "false") << ",\"asset_discovery_complete\":true";
        return Ok(result.str());
    } catch (...) {
        return Fail("developer_symbol_scan_failed");
    }
}


GameTaskResult DebugFunctionRegistry::QueryProperties(
    const std::string& requestJson) noexcept {
    try {
        std::int32_t classIndex = -1;
        if (!TryExtractJsonInt32(requestJson, "class_index", &classIndex)) {
            return Fail("class_index_missing");
        }
        const std::string expectedFullName =
            ExtractJsonString(requestJson, "class_full_name");
        bool strictIdentity = false;
        bool includeInherited = true;
        (void)TryExtractJsonBool(requestJson, "scan_identity_only", &strictIdentity);
        (void)TryExtractJsonBool(requestJson, "include_inherited", &includeInherited);
        SDK::UClass* targetClass = strictIdentity ? ClassByIndex(classIndex) :
            ResolveRequestClass(classIndex, expectedFullName);
        if (!targetClass) return Fail("class_not_loaded");
        if (!expectedFullName.empty() &&
            !MatchesFullName(targetClass, expectedFullName)) {
            return Fail("class_changed_refresh_required");
        }

        // The normal debug page still receives the complete list in one request.
        // SECOMMAND developer completion opts into the paged path so only a tiny
        // bounded slice of reflection work runs on the game thread per frame.
        // requestJson is the complete IPC envelope; paged is inside params.
        const std::string pagedRaw = TrimAscii(ExtractJsonRawValue(requestJson, "paged"));
        const bool paged = pagedRaw == "true" || pagedRaw == "1";
        std::int32_t typeCursor = 0;
        std::int32_t fieldCursor = 0;
        std::int32_t requestedLimit = paged ? 96 : 65536;
        std::int32_t budgetUs = paged ? 350 : 4000;
        (void)TryExtractJsonInt32(requestJson, "type_cursor", &typeCursor);
        (void)TryExtractJsonInt32(requestJson, "field_cursor", &fieldCursor);
        (void)TryExtractJsonInt32(requestJson, "limit", &requestedLimit);
        (void)TryExtractJsonInt32(requestJson, "budget_us", &budgetUs);
        typeCursor = std::clamp<std::int32_t>(typeCursor, 0, 4095);
        fieldCursor = std::clamp<std::int32_t>(fieldCursor, 0, 65535);
        requestedLimit = std::clamp<std::int32_t>(requestedLimit, 1, 65536);
        budgetUs = std::clamp<std::int32_t>(budgetUs, 200, 10000);

        std::ostringstream rows;
        rows << "\"class_index\":" << targetClass->Index
             << ",\"class_name\":\"" << JsonEscape(targetClass->GetName()) << "\""
             << ",\"class_full_name\":\"" << JsonEscape(targetClass->GetFullName()) << "\""
             << ",\"properties\":[";

        const auto started = std::chrono::steady_clock::now();
        bool first = true;
        bool stopped = false;
        bool done = true;
        std::int32_t emitted = 0;
        std::int32_t nextTypeCursor = typeCursor;
        std::int32_t nextFieldCursor = fieldCursor;
        std::size_t classDepth = 0;
        std::size_t classGuard = 0;
        for (SDK::UStruct* type = targetClass;
             type && classGuard < 4096;
             type = type->Super, ++classGuard, ++classDepth) {
            if (!includeInherited && classDepth > 0) break;
            if (paged && static_cast<std::int32_t>(classDepth) < typeCursor) continue;
            const std::string ownerName = type->GetName();
            const std::string ownerFullName = type->GetFullName();
            std::size_t fieldGuard = 0;
            for (SDK::FField* field = type->ChildProperties;
                 field && fieldGuard < 65536;
                 field = field->Next, ++fieldGuard) {
                if (paged && static_cast<std::int32_t>(classDepth) == typeCursor &&
                    static_cast<std::int32_t>(fieldGuard) < fieldCursor) {
                    continue;
                }
                auto* property = static_cast<SDK::FProperty*>(field);
                if (property && property->ClassPrivate) {
                    const std::string propertyName = property->Name.ToString();
                    if (!propertyName.empty()) {
                        const bool readable = PropertyReadable(property);
                        const bool writable = PropertyWritable(property, &readable);
                        if (!first) rows << ',';
                        first = false;
                        rows << "{\"name\":\"" << JsonEscape(propertyName) << "\""
                             << ",\"owner_class\":\"" << JsonEscape(ownerName) << "\""
                             << ",\"owner_full_name\":\"" << JsonEscape(ownerFullName) << "\""
                             << ",\"inherited\":" << (classDepth > 0 ? "true" : "false")
                             << ",\"type\":\"" << JsonEscape(PropertyTypeName(property)) << "\""
                             << ",\"display_type\":\"" << JsonEscape(PropertyDisplayType(property)) << "\""
                             << ",\"array_dim\":" << std::max(1, property->ArrayDim)
                             << ",\"element_size\":" << property->ElementSize
                             << ",\"offset\":" << property->Offset
                             << ",\"flags_raw\":" << property->PropertyFlags
                             << ",\"flags\":";
                        AppendPropertyFlagsJson(rows, property->PropertyFlags);
                        rows << ",\"readable\":" << (readable ? "true" : "false")
                             << ",\"writable\":" << (writable ? "true" : "false")
                             << '}';
                        ++emitted;
                    }
                }

                if (paged && (emitted >= requestedLimit || (emitted > 0 &&
                    std::chrono::duration_cast<std::chrono::microseconds>(
                        std::chrono::steady_clock::now() - started).count() >= budgetUs))) {
                    nextTypeCursor = static_cast<std::int32_t>(classDepth);
                    nextFieldCursor = static_cast<std::int32_t>(fieldGuard + 1);
                    stopped = true;
                    done = false;
                    break;
                }
            }
            if (stopped) break;
            nextTypeCursor = static_cast<std::int32_t>(classDepth + 1);
            nextFieldCursor = 0;
        }
        if (!stopped) done = true;
        rows << ']';
        if (paged) {
            rows << ",\"type_cursor\":" << nextTypeCursor
                 << ",\"field_cursor\":" << nextFieldCursor
                 << ",\"emitted\":" << emitted
                 << ",\"done\":" << (done ? "true" : "false");
        }
        return Ok(rows.str());
    } catch (...) {
        return Fail("debug_property_query_failed");
    }
}


GameTaskResult DebugFunctionRegistry::QueryPropertiesBatch(
    const std::string& requestJson) noexcept {
    try {
        const auto classes = SplitJsonArrayRaw(ExtractJsonRawValue(requestJson, "classes"), 32);
        if (classes.empty()) return Fail("class_batch_missing");
        std::int32_t cursor = 0, fieldCursor = 0, budgetUs = 1000;
        (void)TryExtractJsonInt32(requestJson, "cursor", &cursor);
        (void)TryExtractJsonInt32(requestJson, "field_cursor", &fieldCursor);
        (void)TryExtractJsonInt32(requestJson, "budget_us", &budgetUs);
        cursor = std::clamp<std::int32_t>(cursor, 0, static_cast<std::int32_t>(classes.size()));
        fieldCursor = std::clamp<std::int32_t>(fieldCursor, 0, 65535);
        budgetUs = std::clamp<std::int32_t>(budgetUs, 250, 4000);
        const auto started = std::chrono::steady_clock::now();
        std::ostringstream rows;
        rows << "\"items\":[";
        bool first = true;
        std::int32_t index = cursor;
        while (index < static_cast<std::int32_t>(classes.size())) {
            const auto& item = classes[static_cast<std::size_t>(index)];
            std::int32_t classIndex = -1;
            (void)TryExtractJsonInt32(item, "class_index", &classIndex);
            const std::string fullName = ExtractJsonString(item, "class_full_name");
            const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started).count();
            std::ostringstream single;
            // All loaded declaring classes are scanned exactly once. Inherited
            // fields are available from their declaring class, avoiding the old
            // subclass count x superclass fields explosion. Debug's individual
            // class browser retains its complete inherited list.
            single << "{\"class_index\":" << classIndex
                   << ",\"class_full_name\":\"" << JsonEscape(fullName)
                   << "\",\"scan_identity_only\":true,\"include_inherited\":false"
                   << ",\"paged\":true,\"type_cursor\":0,\"field_cursor\":" << fieldCursor
                   << ",\"limit\":96,\"budget_us\":" << std::max<std::int64_t>(200, budgetUs - elapsed) << '}';
            const GameTaskResult result = QueryProperties(single.str());
            if (!first) rows << ',';
            first = false;
            rows << "{\"class_full_name\":\"" << JsonEscape(fullName)
                 << "\",\"ok\":" << (result.ok ? "true" : "false");
            bool done = true;
            if (result.ok) {
                rows << ",\"page\":" << result.dataJson;
                (void)TryExtractJsonBool(result.dataJson, "done", &done);
                if (!done) (void)TryExtractJsonInt32(result.dataJson, "field_cursor", &fieldCursor);
            } else {
                rows << ",\"error\":\"" << JsonEscape(result.error) << '\"';
            }
            rows << '}';
            if (!done) break;
            ++index;
            fieldCursor = 0;
            if (std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - started).count() >= budgetUs) break;
        }
        rows << "]" << ",\"cursor\":" << index
             << ",\"field_cursor\":" << fieldCursor
             << ",\"done\":" << (index >= static_cast<std::int32_t>(classes.size()) ? "true" : "false");
        return Ok(rows.str());
    } catch (...) {
        return Fail("debug_property_batch_failed");
    }
}

GameTaskResult DebugFunctionRegistry::ScanInstances(
    const std::string& requestJson) noexcept {
    try {
        if (!SDK::UObject::GObjects) return Fail("gobjects_not_ready");
        std::int32_t classIndex = -1;
        if (!TryExtractJsonInt32(requestJson, "class_index", &classIndex)) {
            return Fail("class_index_missing");
        }
        const std::string expectedFullName =
            ExtractJsonString(requestJson, "class_full_name");
        SDK::UClass* targetClass = ResolveRequestClass(classIndex, expectedFullName);
        if (!targetClass) return Fail("class_not_loaded");
        if (!expectedFullName.empty() &&
            !MatchesFullName(targetClass, expectedFullName)) {
            return Fail("class_changed_refresh_required");
        }

        std::int32_t cursor = 0;
        std::int32_t requestedLimit = 512;
        std::int32_t scanLimit = -1;
        std::int32_t budgetUs = 2000;
        bool currentWorldOnly = false;
        (void)TryExtractJsonBool(requestJson, "current_world", &currentWorldOnly);
        auto* activeWorld = currentWorldOnly ? world::CurrentGameWorld() : nullptr;
        (void)TryExtractJsonInt32(requestJson, "cursor", &cursor);
        (void)TryExtractJsonInt32(requestJson, "limit", &requestedLimit);
        (void)TryExtractJsonInt32(requestJson, "scan_limit", &scanLimit);
        (void)TryExtractJsonInt32(requestJson, "budget_us", &budgetUs);
        cursor = std::max<std::int32_t>(0, cursor);
        requestedLimit = std::clamp<std::int32_t>(requestedLimit, 32, 2048);
        budgetUs = std::clamp<std::int32_t>(budgetUs, 200, 10000);
        const std::int32_t currentCount = SDK::UObject::GObjects->Num();
        scanLimit = currentCount; // packages may register classes during the scan
        cursor = std::min(cursor, scanLimit);
        const auto started = std::chrono::steady_clock::now();
        std::int32_t index = cursor;
        std::int32_t visited = 0;
        std::ostringstream rows;
        rows << "\"instances\":[";
        bool first = true;
        for (; index < scanLimit && visited < requestedLimit; ++index, ++visited) {
            SDK::UObject* object = ObjectByIndex(index);
            const bool actorInOtherWorld = currentWorldOnly && object && object->Class &&
                (object->Class->CastFlags & SDK::EClassCastFlags::Actor) &&
                !world::IsLiveActorInWorld(static_cast<SDK::AActor*>(object), activeWorld, targetClass);
            if (object && object->Class && !actorInOtherWorld && ObjectIsInstanceOf(object, targetClass) && object->Index == index) {
                const std::string name = object->GetName();
                const std::string fullName = object->GetFullName();
                if (!name.empty() && !fullName.empty()) {
                    if (!first) rows << ',';
                    first = false;
                    rows << "{\"object_index\":" << index
                         << ",\"object_serial\":" << reflection::ItemSerial(ObjectItemByIndex(index))
                         << ",\"world_generation\":\"" << GameThreadDispatcher::Instance().WorldGeneration() << "\""
                         << ",\"name\":\"" << JsonEscape(name) << "\""
                         << ",\"full_name\":\"" << JsonEscape(fullName) << "\""
                         << ",\"class_name\":\"" << JsonEscape(object->Class->GetName()) << "\""
                         << ",\"class_index\":" << object->Class->Index
                         << ",\"class_full_name\":\"" << JsonEscape(object->Class->GetFullName()) << "\""
                         << ",\"is_default_object\":" << (object->IsDefaultObject() ? "true" : "false")
                         << ",\"is_actor\":"
                         << ((object->Class->CastFlags & SDK::EClassCastFlags::Actor) ? "true" : "false")
                         << '}';
                }
            }
            if ((visited & 7) == 7) {
                const auto elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - started).count();
                if (elapsed >= budgetUs) { ++index; ++visited; break; }
            }
        }
        rows << ']'
             << ",\"class_index\":" << targetClass->Index
             << ",\"cursor\":" << index
             << ",\"scan_limit\":" << scanLimit
             << ",\"visited\":" << visited
             << ",\"done\":" << (index >= scanLimit ? "true" : "false");
        return Ok(rows.str());
    } catch (...) {
        return Fail("debug_instance_scan_failed");
    }
}

namespace { void ReleaseResourceOwner(const std::string&);void ReleasePhysicsOwner(const std::string&);void MaintainScriptRuntime(); }
#include "ScriptFoundations.inl"
#include "ScriptRuntimeResources.inl"
#include "ScriptPhysicsTasks.inl"
#include "ScriptControlledHooks.inl"
namespace { void RetireFailedRuntimeHooks(const std::string& owner){
    std::lock_guard<std::mutex> lock(gRuleMutex);
    gScriptHooks.erase(std::remove_if(gScriptHooks.begin(),gScriptHooks.end(),[&](const ScriptHookRule& rule){return rule.ownerToken==owner;}),gScriptHooks.end());
    PublishScriptHookSnapshotLocked();
}}
#include "AMSEPropertySetters.inl"

GameTaskResult DebugFunctionRegistry::ReadProperty(const std::string& requestJson) noexcept {
    try {
        NativeValueScope nativeScope(requestJson);
        std::int32_t classIndex = -1;
        std::int32_t objectIndex = -1;
        std::int32_t arrayIndex = 0;
        if (!TryExtractJsonInt32(requestJson, "class_index", &classIndex)) {
            return Fail("class_index_missing");
        }
        (void)TryExtractJsonInt32(requestJson, "object_index", &objectIndex);
        (void)TryExtractJsonInt32(requestJson, "array_index", &arrayIndex);
        const std::string classFullName =
            ExtractJsonString(requestJson, "class_full_name");
        const std::string objectFullName =
            ExtractJsonString(requestJson, "object_full_name");
        const std::string objectPath =
            ExtractJsonString(requestJson, "object_path");
        const std::string ownerFullName =
            ExtractJsonString(requestJson, "owner_full_name");
        const std::string propertyName =
            ExtractJsonString(requestJson, "property_name");
        if (propertyName.empty()) return Fail("property_name_missing");

        SDK::UClass* targetClass = ResolveRequestClass(classIndex, classFullName);
        if (!targetClass) return Fail("class_not_loaded");
        if (!classFullName.empty() && !MatchesFullName(targetClass, classFullName)) {
            return Fail("class_changed_refresh_required");
        }
        SDK::UObject* object = ResolveRequestObject(
            objectIndex, objectFullName, objectPath, targetClass, true);
        if (!object) return Fail("object_changed_refresh_required");
        objectIndex = object->Index;
        gNativeValueSource=object;
        SDK::FProperty* property = FindPropertyInSelectedClass(
            targetClass, ownerFullName, propertyName);
        if (!property) return Fail("property_changed_refresh_required");
        if (!PropertyReadable(property)) return Fail("property_type_read_unsupported");
        if (arrayIndex < 0 || arrayIndex >= std::max(1, property->ArrayDim)) {
            return Fail("property_array_index_out_of_range");
        }

        std::string value;
        std::string jsonValue;
        if (!ReadPropertyValue(object, property, arrayIndex, &value)) {
            const std::uint8_t* address = PropertyElementAddress(object, property, arrayIndex);
            std::ostringstream encoded;
            if (!address || !AppendInvokeValueJson(encoded, property, address, 0)) {
                return Fail("property_read_failed");
            }
            jsonValue = encoded.str();
            value = jsonValue;
        }
        std::ostringstream extra;
        extra << "\"object_index\":" << objectIndex
              << ",\"object_full_name\":\"" << JsonEscape(object->GetFullName()) << "\""
              << ",\"property_name\":\"" << JsonEscape(propertyName) << "\""
              << ",\"owner_full_name\":\"" << JsonEscape(ownerFullName.empty() && property->Owner.bIsUObject && property->Owner.Container.Object ? property->Owner.Container.Object->GetFullName() : ownerFullName) << "\""
              << ",\"array_index\":" << arrayIndex
              << ",\"type\":\"" << JsonEscape(PropertyTypeName(property)) << "\""
              << ",\"display_type\":\"" << JsonEscape(PropertyDisplayType(property)) << "\""
              << ",\"writable\":" << (PropertyWritable(property) ? "true" : "false")
              << ",\"value\":\"" << JsonEscape(value) << "\"";
        if (!jsonValue.empty()) extra << ",\"json_value\":" << jsonValue;
        auto response=Ok(extra.str());nativeScope.Commit();return response;
    } catch (...) {
        return Fail("debug_property_read_failed");
    }
}

GameTaskResult DebugFunctionRegistry::WriteProperty(const std::string& requestJson) noexcept {
    return WritePropertyInternal(requestJson, false);
}
GameTaskResult DebugFunctionRegistry::WriteAMSEProperty(const std::string& requestJson) noexcept {
    return WritePropertyInternal(requestJson, true);
}
GameTaskResult DebugFunctionRegistry::WritePropertyInternal(
    const std::string& requestJson, bool editor) noexcept {
    try {
        std::int32_t classIndex = -1;
        std::int32_t objectIndex = -1;
        std::int32_t arrayIndex = 0;
        if (!TryExtractJsonInt32(requestJson, "class_index", &classIndex)) {
            return Fail("class_index_missing");
        }
        (void)TryExtractJsonInt32(requestJson, "object_index", &objectIndex);
        (void)TryExtractJsonInt32(requestJson, "array_index", &arrayIndex);
        const std::string classFullName =
            ExtractJsonString(requestJson, "class_full_name");
        const std::string objectFullName =
            ExtractJsonString(requestJson, "object_full_name");
        const std::string objectPath =
            ExtractJsonString(requestJson, "object_path");
        const std::string ownerFullName =
            ExtractJsonString(requestJson, "owner_full_name");
        const std::string propertyName =
            ExtractJsonString(requestJson, "property_name");
        const std::string value = ExtractJsonString(requestJson, "value");
        if (propertyName.empty()) return Fail("property_name_missing");

        SDK::UClass* targetClass = ResolveRequestClass(classIndex, classFullName);
        if (!targetClass) return Fail("class_not_loaded");
        if (!classFullName.empty() && !MatchesFullName(targetClass, classFullName)) {
            return Fail("class_changed_refresh_required");
        }
        SDK::UObject* object = ResolveRequestObject(
            objectIndex, objectFullName, objectPath, targetClass, true);
        if (!object) return Fail("object_changed_refresh_required");
        objectIndex = object->Index;
        SDK::FProperty* property = FindPropertyInSelectedClass(
            targetClass, ownerFullName, propertyName);
        if (!property) return Fail("property_changed_refresh_required");
        if (editor) {
            const auto expectedType = ExtractJsonString(requestJson, "expected_type");
            const auto expectedDisplay = ExtractJsonString(requestJson, "expected_display_type");
            if (expectedType.empty() || expectedType != PropertyTypeName(property) ||
                (!expectedDisplay.empty() && expectedDisplay != PropertyDisplayType(property)))
                return Fail("property_type_changed_refresh_required");
        }
        if (!PropertyWritable(property, nullptr, editor)) return Fail("property_type_write_unsupported_or_const");
        if (arrayIndex < 0 || arrayIndex >= std::max(1, property->ArrayDim)) {
            return Fail("property_array_index_out_of_range");
        }
        if (!(editor ? WriteEditorPropertyValue(object, property, arrayIndex, value) : WritePropertyValue(object, property, arrayIndex, value))) {
            return Fail("property_value_invalid_or_write_failed");
        }

        std::string currentValue;
        if (!ReadPropertyValue(object, property, arrayIndex, &currentValue)) {
            currentValue = value;
        }
        std::ostringstream extra;
        extra << "\"object_index\":" << objectIndex
              << ",\"object_full_name\":\"" << JsonEscape(object->GetFullName()) << "\""
              << ",\"property_name\":\"" << JsonEscape(propertyName) << "\""
              << ",\"owner_full_name\":\"" << JsonEscape(ownerFullName.empty() && property->Owner.bIsUObject && property->Owner.Container.Object ? property->Owner.Container.Object->GetFullName() : ownerFullName) << "\""
              << ",\"array_index\":" << arrayIndex
              << ",\"type\":\"" << JsonEscape(PropertyTypeName(property)) << "\""
              << ",\"display_type\":\"" << JsonEscape(PropertyDisplayType(property)) << "\""
              << ",\"writable\":true"
              << ",\"value\":\"" << JsonEscape(currentValue) << "\"";
        return Ok(extra.str());
    } catch (...) {
        return Fail("debug_property_write_failed");
    }
}

bool DebugFunctionRegistry::IsScriptOwnerCancelled(const std::string& owner) const noexcept {
    if (owner.empty()) return false;
    std::lock_guard<std::mutex> lock(gRuleMutex);
    return gCancelledScriptHookOwners.find(owner) != gCancelledScriptHookOwners.end();
}

GameTaskResult DebugFunctionRegistry::CheckScriptRuntime(const std::string& owner) const noexcept {
    if(!GameThreadDispatcher::Instance().IsGameThread())return Fail("runtime_check_game_thread_required");
    try{const auto error=RuntimeFailure(owner);return error.empty()?Ok():Fail("runtime_owner_failed:"+error);}
    catch(...){return Fail("runtime_check_failed");}
}

GameTaskResult DebugFunctionRegistry::RegisterScriptHook(
    const std::string& requestJson, std::shared_ptr<ScriptHookProgram> prepared) noexcept {
    try {
        const std::string ownerToken = ExtractJsonString(requestJson, "owner_token");
        const std::string className = ExtractJsonString(requestJson, "class_name");
        const std::string functionName = ExtractJsonString(requestJson, "function_name");
        bool block = false;
        bool observe = false;
        (void)TryExtractJsonBool(requestJson, "block", &block);
        (void)TryExtractJsonBool(requestJson, "observe", &observe);
        if (ownerToken.empty()) return Fail("hook_owner_token_missing");
        if (className.empty()) return Fail("hook_class_name_missing");
        if (functionName.empty()) return Fail("hook_function_name_missing");
        {
            std::lock_guard<std::mutex> lock(gRuleMutex);
            if (gCancelledScriptHookOwners.find(ownerToken) !=
                gCancelledScriptHookOwners.end()) {
                return Fail("hook_owner_cancelled");
            }
            if(gScriptHooks.size()>=512)return Fail("script_hook_capacity_reached");
        }

        const bool controlled=ExtractJsonRawValue(requestJson,"controlled")=="true";
        const bool post=ExtractJsonString(requestJson,"phase")=="post";
        const auto objectLease=ExtractJsonString(requestJson,"object_lease");
        std::int32_t operations=16,budgetUs=1000;TryExtractJsonInt32(requestJson,"operations",&operations);TryExtractJsonInt32(requestJson,"budget_us",&budgetUs);
        if(controlled && (operations<1 || operations>64 || budgetUs<50 || budgetUs>4000 || !ResourceLease(ownerToken,objectLease) || !prepared))return Fail("controlled_hook_config_invalid");
        if(post && !controlled)return Fail("post_hook_requires_controlled_callback");
        SDK::UClass* targetClass = FindLoadedClassByQuery(className);
        if (!targetClass) return Fail("hook_class_not_loaded");
        SDK::UFunction* function = functionName.rfind("Function ",0)==0?
            FindFunctionInClassHierarchyByFullName(targetClass,functionName):
            FindFunctionInClassHierarchyByName(targetClass, functionName);
        if (!function) return Fail("hook_function_not_loaded");
        if(controlled){auto* bound=ResourceLease(ownerToken,objectLease);
            if(!bound || !ObjectIsInstanceOf(ResourceWeak(bound->object),targetClass))return Fail("controlled_hook_object_class_mismatch");}

        auto callback = std::move(prepared);
        if (!callback && !ExtractJsonString(requestJson, "callback_program").empty())
            return Fail("hook_callback_requires_pipe_worker_compilation");

        // Blueprint-to-Blueprint calls can bypass ProcessEvent. Reuse the same
        // ProcessInternal hook used by Debug, but only while managed hooks exist.
        std::string vmHookError;
        if (!FunctionHook::SetDebugBlueprintVmEnabled(
                true, function, &vmHookError)) {
            return Fail(vmHookError.empty()
                ? "hook_process_internal_enable_failed"
                : vmHookError);
        }

        auto blockState = std::make_shared<std::atomic<bool>>(block);
        const std::uint64_t id = gNextScriptHookId.fetch_add(
            1, std::memory_order_relaxed);
        bool cancelledAfterEnable = false;
        {
            std::lock_guard<std::mutex> lock(gRuleMutex);
            if (gCancelledScriptHookOwners.find(ownerToken) !=
                gCancelledScriptHookOwners.end()) {
                cancelledAfterEnable = true;
            } else {
                ScriptHookRule rule{};
                rule.id = id;
                rule.ownerToken = ownerToken;
                rule.classIndex = targetClass->Index;
                rule.functionIndex = function->Index;
                rule.className = targetClass->GetName();
                rule.classFullName = targetClass->GetFullName();
                rule.functionName = function->GetName();
                rule.functionFullName = function->GetFullName();
                rule.observe = observe;rule.controlled=controlled;rule.post=post;
                rule.objectLease=objectLease;rule.operations=static_cast<std::uint32_t>(operations);rule.budgetUs=budgetUs;
                rule.blockState = std::move(blockState);
                rule.callback = std::move(callback);
                gScriptHooks.push_back(std::move(rule));
                PublishScriptHookSnapshotLocked();
            }
        }
        if (cancelledAfterEnable) {
            bool disableVm = false;
            {
                std::lock_guard<std::mutex> lock(gRuleMutex);
                disableVm = gScriptHooks.empty() && gRules.empty() && !gRecordingEnabled;
            }
            if (disableVm) {
                std::string ignored;
                (void)FunctionHook::SetDebugBlueprintVmEnabled(false, nullptr, &ignored);
            }
            return Fail("hook_owner_cancelled");
        }
        std::ostringstream extra;
        extra << "\"hook_id\":" << id
              << ",\"class_full_name\":\"" << JsonEscape(targetClass->GetFullName()) << "\""
              << ",\"function_full_name\":\"" << JsonEscape(function->GetFullName()) << "\""
              << ",\"block\":" << (block ? "true" : "false")
              << ",\"observe\":" << (observe ? "true" : "false");
        return Ok(extra.str());
    } catch (...) {
        return Fail("script_hook_register_failed");
    }
}

GameTaskResult DebugFunctionRegistry::DestroyScriptHook(
    const std::string& requestJson) noexcept {
    try {
        std::int32_t hookId32 = -1;
        if (!TryExtractJsonInt32(requestJson, "hook_id", &hookId32) || hookId32 < 0) {
            return Fail("hook_id_missing");
        }
        const std::string ownerToken = ExtractJsonString(requestJson, "owner_token");
        if (ownerToken.empty()) return Fail("hook_owner_token_missing");
        const std::uint64_t hookId = static_cast<std::uint64_t>(hookId32);
        bool disableVm = false;
        {
            std::lock_guard<std::mutex> lock(gRuleMutex);
            const auto before = gScriptHooks.size();
            gScriptHooks.erase(
                std::remove_if(gScriptHooks.begin(), gScriptHooks.end(),
                    [&](const ScriptHookRule& rule) {
                        return rule.id == hookId && rule.ownerToken == ownerToken;
                    }),
                gScriptHooks.end());
            if (gScriptHooks.size() == before) return Fail("hook_not_found");
            PublishScriptHookSnapshotLocked();
            disableVm = gScriptHooks.empty() && gRules.empty() && !gRecordingEnabled;
        }
        if (disableVm) {
            std::string ignored;
            (void)FunctionHook::SetDebugBlueprintVmEnabled(false, nullptr, &ignored);
        }
        return Ok("\"destroyed\":true,\"hook_id\":" + std::to_string(hookId));
    } catch (...) {
        return Fail("script_hook_destroy_failed");
    }
}

GameTaskResult DebugFunctionRegistry::ClearScriptHooks(
    const std::string& requestJson) noexcept {
    try {
        const std::string ownerToken = ExtractJsonString(requestJson, "owner_token");
        if (ownerToken.empty()) return Fail("hook_owner_token_missing");
        ReleaseFoundationOwner(ownerToken);
        std::size_t removed = 0;
        bool disableVm = false;
        {
            std::lock_guard<std::mutex> lock(gRuleMutex);
            if (gCancelledScriptHookOwners.insert(ownerToken).second) {
                gCancelledScriptHookOwnerOrder.push_back(ownerToken);
                while (gCancelledScriptHookOwnerOrder.size() >
                       kCancelledScriptHookOwnerCapacity) {
                    const std::string expired =
                        std::move(gCancelledScriptHookOwnerOrder.front());
                    gCancelledScriptHookOwnerOrder.pop_front();
                    gCancelledScriptHookOwners.erase(expired);
                }
            }
            const auto before = gScriptHooks.size();
            gScriptHooks.erase(
                std::remove_if(gScriptHooks.begin(), gScriptHooks.end(),
                    [&](const ScriptHookRule& rule) {
                        return rule.ownerToken == ownerToken;
                    }),
                gScriptHooks.end());
            removed = before - gScriptHooks.size();
            PublishScriptHookSnapshotLocked();
            disableVm = gScriptHooks.empty() && gRules.empty() && !gRecordingEnabled;
        }
        {
            std::lock_guard<std::mutex> lock(gScriptHookEventMutex);
            gScriptHookEvents.erase(
                std::remove_if(gScriptHookEvents.begin(), gScriptHookEvents.end(),
                    [&](const ScriptHookEvent& event) {
                        return event.ownerToken == ownerToken;
                    }),
                gScriptHookEvents.end());
        }
        if (disableVm) {
            std::string ignored;
            (void)FunctionHook::SetDebugBlueprintVmEnabled(false, nullptr, &ignored);
        }
        return Ok("\"cleared\":true,\"removed\":" + std::to_string(removed));
    } catch (...) {
        return Fail("script_hook_clear_failed");
    }
}

GameTaskResult DebugFunctionRegistry::SetScriptHookBlock(
    const std::string& requestJson) noexcept {
    try {
        std::int32_t hookId32 = -1;
        bool block = false;
        if (!TryExtractJsonInt32(requestJson, "hook_id", &hookId32) || hookId32 < 0) {
            return Fail("hook_id_missing");
        }
        if (!TryExtractJsonBool(requestJson, "block", &block)) {
            return Fail("hook_block_missing");
        }
        const std::string ownerToken = ExtractJsonString(requestJson, "owner_token");
        if (ownerToken.empty()) return Fail("hook_owner_token_missing");
        std::lock_guard<std::mutex> lock(gRuleMutex);
        for (ScriptHookRule& rule : gScriptHooks) {
            if (rule.id != static_cast<std::uint64_t>(hookId32) ||
                rule.ownerToken != ownerToken) continue;
            if (rule.blockState) {
                rule.blockState->store(block, std::memory_order_release);
            }
            return Ok(std::string("\"hook_id\":") + std::to_string(hookId32) +
                ",\"block\":" + (block ? "true" : "false"));
        }
        return Fail("hook_not_found");
    } catch (...) {
        return Fail("script_hook_set_block_failed");
    }
}

GameTaskResult DebugFunctionRegistry::QueryScriptHookEvents(
    const std::string& requestJson) noexcept {
    try {
        const std::string ownerToken = ExtractJsonString(requestJson, "owner_token");
        if (ownerToken.empty()) return Fail("hook_owner_token_missing");
        std::int32_t requestedLimit = 64;
        (void)TryExtractJsonInt32(requestJson, "limit", &requestedLimit);
        requestedLimit = std::clamp<std::int32_t>(requestedLimit, 1, 256);
        std::vector<ScriptHookEvent> result;
        result.reserve(static_cast<std::size_t>(requestedLimit));
        {
            std::lock_guard<std::mutex> lock(gScriptHookEventMutex);
            for (auto it = gScriptHookEvents.begin();
                 it != gScriptHookEvents.end() && result.size() < static_cast<std::size_t>(requestedLimit);) {
                if (it->ownerToken == ownerToken) {
                    result.push_back(std::move(*it));
                    it = gScriptHookEvents.erase(it);
                } else {
                    ++it;
                }
            }
        }
        std::ostringstream extra;
        extra << "\"events\":[";
        for (std::size_t i = 0; i < result.size(); ++i) {
            if (i) extra << ',';
            const auto& event = result[i];
            extra << "{\"sequence\":" << event.sequence
                  << ",\"hook_id\":" << event.hookId
                  << ",\"context_full_name\":\"" << JsonEscape(event.contextFullName) << "\""
                  << ",\"context_object_index\":" << event.contextObjectIndex
                  << ",\"context_class_name\":\"" << JsonEscape(event.contextClassName) << "\""
                  << ",\"context_class_full_name\":\"" << JsonEscape(event.contextClassFullName) << "\""
                  << ",\"context_class_index\":" << event.contextClassIndex
                  << ",\"function_full_name\":\"" << JsonEscape(event.functionFullName) << "\""
                  << ",\"params\":" << (event.paramsJson.empty() ? "{}" : event.paramsJson)
                  << '}';
        }
        extra << "]";
        return Ok(extra.str());
    } catch (...) {
        return Fail("script_hook_event_query_failed");
    }
}

void DebugFunctionRegistry::RefreshScriptHooks() noexcept {
    try {
        MaintainScriptRuntime();
        std::lock_guard<std::mutex> lock(gRuleMutex);
        if (gScriptHooks.empty()) return;
        PublishScriptHookSnapshotLocked();
    } catch (...) {
        // World lifecycle recovery must never break the native maintenance tick.
    }
}

GameTaskResult DebugFunctionRegistry::QueryBlockList() noexcept {
    try {
        std::lock_guard<std::mutex> lock(gRuleMutex);
        return Ok(BlockListJsonLocked());
    } catch (...) {
        return Fail("debug_blocklist_query_failed");
    }
}

GameTaskResult DebugFunctionRegistry::AddBlockRule(
    const std::string& requestJson) noexcept {
    try {
        std::int32_t classIndex = -1;
        std::int32_t functionIndex = -1;
        (void)TryExtractJsonInt32(requestJson, "class_index", &classIndex);
        (void)TryExtractJsonInt32(requestJson, "function_index", &functionIndex);

        const std::string classFullName =
            ExtractJsonString(requestJson, "class_full_name");
        const std::string functionFullName =
            ExtractJsonString(requestJson, "function_full_name");
        if (classIndex < 0 && classFullName.empty()) {
            return Fail("class_identity_missing");
        }
        if (functionIndex < 0 && functionFullName.empty()) {
            return Fail("function_identity_missing");
        }

        SDK::UClass* targetClass = ClassByIndex(classIndex);
        if ((!targetClass ||
             (!classFullName.empty() && !MatchesFullName(targetClass, classFullName))) &&
            !classFullName.empty()) {
            targetClass = SDK::UObject::FindObject<SDK::UClass>(
                classFullName, SDK::EClassCastFlags::Class);
        }
        if (!targetClass) return Fail("class_not_loaded");
        if (!classFullName.empty() && !MatchesFullName(targetClass, classFullName)) {
            return Fail("class_changed_refresh_required");
        }

        SDK::UFunction* function = FunctionByIndex(functionIndex);
        if ((!function ||
             (!functionFullName.empty() && !MatchesFullName(function, functionFullName)) ||
             !FunctionBelongsToClassHierarchy(targetClass, function)) &&
            !functionFullName.empty()) {
            function = FindFunctionInClassHierarchyByFullName(
                targetClass, functionFullName);
        }
        if (!function) return Fail("function_not_loaded");
        if (!functionFullName.empty() && !MatchesFullName(function, functionFullName)) {
            return Fail("function_changed_refresh_required");
        }
        if (!FunctionBelongsToClassHierarchy(targetClass, function)) {
            return Fail("function_not_in_selected_class");
        }

        // GObjects indices are process-lifetime identities only. Persistent UI
        // restore intentionally submits -1 indices plus exact full names; after
        // resolving the currently loaded objects, always store their fresh indices.
        classIndex = targetClass->Index;
        functionIndex = function->Index;

        std::string vmHookError;
        if (!FunctionHook::SetDebugBlueprintVmEnabled(
                true, function, &vmHookError)) {
            return Fail(vmHookError.empty()
                ? "debug_process_internal_hook_enable_failed"
                : vmHookError);
        }

        const std::string resolvedClassFullName = targetClass->GetFullName();
        const std::string resolvedFunctionFullName = function->GetFullName();
        std::lock_guard<std::mutex> lock(gRuleMutex);
        for (const BlockRule& existing : gRules) {
            if (existing.classFullName == resolvedClassFullName &&
                existing.functionFullName == resolvedFunctionFullName) {
                return Ok(BlockListJsonLocked());
            }
        }

        BlockRule rule{};
        rule.id = gNextRuleId.fetch_add(1, std::memory_order_relaxed);
        rule.classIndex = classIndex;
        rule.functionIndex = functionIndex;
        rule.className = targetClass->GetName();
        rule.classFullName = resolvedClassFullName;
        rule.functionName = function->GetName();
        rule.functionFullName = resolvedFunctionFullName;
        auto counter = std::make_unique<std::atomic<std::uint64_t>>(0);
        rule.blockCount = counter.get();
        gBlockCounterHistory.push_back(std::move(counter));
        gRules.push_back(std::move(rule));
        PublishSnapshotLocked();
        LogInfo("Debug ProcessEvent/ProcessInternal block rule added: class='%s', function='%s'.",
            resolvedClassFullName.c_str(), resolvedFunctionFullName.c_str());
        return Ok(BlockListJsonLocked());
    } catch (...) {
        return Fail("debug_block_rule_add_failed");
    }
}

GameTaskResult DebugFunctionRegistry::RemoveBlockRule(
    const std::string& requestJson) noexcept {
    try {
        std::int32_t ruleId32 = -1;
        if (!TryExtractJsonInt32(requestJson, "rule_id", &ruleId32) ||
            ruleId32 < 0) {
            return Fail("rule_id_missing");
        }
        const std::uint64_t ruleId = static_cast<std::uint64_t>(ruleId32);
        std::string response;
        bool disableVmHook = false;
        {
            std::lock_guard<std::mutex> lock(gRuleMutex);
            const auto before = gRules.size();
            gRules.erase(
                std::remove_if(gRules.begin(), gRules.end(),
                    [ruleId](const BlockRule& rule) { return rule.id == ruleId; }),
                gRules.end());
            if (gRules.size() == before) return Fail("rule_not_found");
            PublishSnapshotLocked();
            response = BlockListJsonLocked();
            disableVmHook = gRules.empty() && gScriptHooks.empty() && !gRecordingEnabled;
        }
        if (disableVmHook) {
            std::string ignored;
            (void)FunctionHook::SetDebugBlueprintVmEnabled(false, nullptr, &ignored);
        }
        LogInfo("Debug ProcessEvent/ProcessInternal block rule removed: id=%llu.",
            static_cast<unsigned long long>(ruleId));
        return Ok(response);
    } catch (...) {
        return Fail("debug_block_rule_remove_failed");
    }
}

GameTaskResult DebugFunctionRegistry::ClearBlockRules() noexcept {
    try {
        std::string response;
        bool disableVmHook = false;
        {
            std::lock_guard<std::mutex> lock(gRuleMutex);
            gRules.clear();
            PublishSnapshotLocked();
            response = BlockListJsonLocked();
            disableVmHook = gScriptHooks.empty() && !gRecordingEnabled;
        }
        if (disableVmHook) {
            std::string ignored;
            (void)FunctionHook::SetDebugBlueprintVmEnabled(false, nullptr, &ignored);
        }
        LogInfo("Debug ProcessEvent/ProcessInternal block rules cleared.");
        return Ok(response);
    } catch (...) {
        return Fail("debug_block_rule_clear_failed");
    }
}

bool DebugFunctionRegistry::ObserveAndShouldBlock(
    const SDK::UObject* context,
    SDK::UFunction* function,
    void* params,bool post,void* result) const noexcept {
    if (!context || !context->Class || !function) return false;

    bool shouldBlock = false;
    try {

    // Existing Debug record/deny snapshot. Empty Debug state does not prevent
    // the independent SECOMMAND managed-hook snapshot below from running.
    const BlockSnapshot* snapshot =
        gPublishedSnapshot.load(std::memory_order_relaxed);
    if (snapshot && !post) {
        if (snapshot->recording) {
            RecordObservedFunction(context, function, snapshot->recordGeneration);
        }
        if (!snapshot->rules.empty()) {
            const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(function);
            const auto& rules = snapshot->rules;
            std::size_t low = 0;
            std::size_t high = rules.size();
            while (low < high) {
                const std::size_t mid = low + ((high - low) >> 1U);
                if (rules[mid].functionAddress < address) low = mid + 1;
                else high = mid;
            }
            if (low < rules.size() && rules[low].functionAddress == address) {
                const SDK::FName currentFunctionName = function->Name;
                const SDK::UObject* currentOwner = function->Outer;
                if (currentOwner) {
                    for (std::size_t i = low;
                         i < rules.size() && rules[i].functionAddress == address;
                         ++i) {
                        const CompiledRule& rule = rules[i];
                        if (!NameKeyEquals(currentFunctionName, rule.functionName) ||
                            !NameKeyEquals(currentOwner->Name, rule.functionOwnerName)) {
                            continue;
                        }
                        std::size_t guard = 0;
                        for (SDK::UStruct* type = context->Class;
                             type && guard < 4096;
                             type = type->Super, ++guard) {
                            if (!NameKeyEquals(type->Name, rule.targetClassName)) continue;
                            if (SameOuterName(type, rule.targetClassOuterName)) {
                                if (rule.blockCount) {
                                    rule.blockCount->fetch_add(1, std::memory_order_relaxed);
                                }
                                shouldBlock = true;
                                break;
                            }
                        }
                    }
                }
            }
        }
    }

    // SECOMMAND hooks are exact-pointer compiled rules. With no registered
    // hooks this is one relaxed atomic load and one null/empty check. Only a
    // matched rule serializes callback params or takes the bounded event mutex.
    if (!gHasScriptHooks.load(std::memory_order_relaxed)) return shouldBlock;
    // Reading object names, class hierarchies and parameter snapshots is UE work.
    // A background ProcessEvent never executes script callbacks or reflection.
    if (!GameThreadDispatcher::Instance().IsGameThread()) return shouldBlock;
    const std::shared_ptr<const ScriptHookSnapshot> scriptSnapshot =
        gPublishedScriptHookSnapshot.load(std::memory_order_acquire);
    if (!scriptSnapshot || scriptSnapshot->rules.empty()) return shouldBlock;

    const std::uintptr_t address = reinterpret_cast<std::uintptr_t>(function);
    const auto& rules = scriptSnapshot->rules;
    std::size_t low = 0;
    std::size_t high = rules.size();
    while (low < high) {
        const std::size_t mid = low + ((high - low) >> 1U);
        if (rules[mid].functionAddress < address) low = mid + 1;
        else high = mid;
    }
    if (low >= rules.size() || rules[low].functionAddress != address) {
        return shouldBlock;
    }
    const SDK::UObject* currentOwner = function->Outer;
    if (!currentOwner) return shouldBlock;
    static thread_local auto windowStart = std::chrono::steady_clock::now();
    static thread_local std::chrono::steady_clock::duration used{};
    const auto now = std::chrono::steady_clock::now();
    if (now - windowStart >= std::chrono::milliseconds(16)) { windowStart = now; used = {}; }
    for (std::size_t i = low;
         i < rules.size() && rules[i].functionAddress == address;
         ++i) {
        const CompiledScriptHook& rule = rules[i];
        if(!RuntimeFailure(rule.ownerToken).empty())continue;
        if (!NameKeyEquals(function->Name, rule.functionName) ||
            !NameKeyEquals(currentOwner->Name, rule.functionOwnerName) ||
            !ScriptHookContextMatches(context, rule)) {
            continue;
        }
        if(rule.post!=post)continue;
        ScriptResourceLease* bound=nullptr;
        if(rule.controlled){
            if(gScriptRuntimeCallDepth)continue;
            bound=ResourceLease(rule.ownerToken,rule.objectLease);
            if(!bound || ResourceWeak(bound->object)!=context)continue;
            if(!GameThreadDispatcher::Instance().TryAcquireScriptExecution(rule.ownerToken,rule.operations,true)){
                RuntimeFailOwner(rule.ownerToken,"controlled_hook_original_dispatch_budget_unavailable");continue;
            }
        }
        if (!post && rule.blockState && rule.blockState->load(std::memory_order_relaxed)) shouldBlock = true;
        if (used >= std::chrono::microseconds(rule.controlled?4000:1000)) {
            if(rule.controlled)RuntimeFailOwner(rule.ownerToken,"controlled_hook_shared_time_budget_exceeded");
            continue;
        }
        const auto callbackStarted = std::chrono::steady_clock::now();
        if (rule.observe) {
            QueueScriptHookEvent(rule, context, function, params);
        }
        if (rule.callback && rule.callback->ReadyForInvoke()) {
            std::ostringstream event;event.precision(17);
            event << "{\"object\":{\"object_index\":" << context->Index
                  << ",\"full_name\":\"" << JsonEscape(context->GetFullName()) << "\""
                  << ",\"class_index\":" << (context->Class ? context->Class->Index : -1)
                  << ",\"class_full_name\":\"" << JsonEscape(context->Class ? context->Class->GetFullName() : "") << "\"}"
                  << ",\"function_name\":\"" << JsonEscape(function->GetName()) << "\""
                  << ",\"function_full_name\":\"" << JsonEscape(function->GetFullName()) << "\""
                  << ",\"time_seconds\":" << (GetTickCount64()/1000.0)
                  << ",\"hook_id\":" << rule.id
                  << ",\"phase\":\"" << (post?"post":"pre") << "\",\"internal_call\":" << (gScriptRuntimeCallDepth?"true":"false")
                  << ",\"params\":" << SerializeScriptHookParams(function, params,post,result) << '}';
            if(rule.controlled){
                ControlledHookInvocation invocation{rule.ownerToken,context,function,params,result,post,rule.operations};
                bool block=rule.callback->Invoke(event.str(),ControlledHookOperation,&invocation,nullptr,rule.budgetUs*1000LL);
                if(invocation.failed || !rule.callback->ReadyForInvoke())RuntimeFailOwner(rule.ownerToken,"controlled_hook_callback_failed_or_budget_exceeded");
                else if(block && !post){
                    if(ControlledInitializeReturn(invocation))shouldBlock=true;
                    else RuntimeFailOwner(rule.ownerToken,"controlled_hook_block_return_not_supported");
                }
            }else shouldBlock = rule.callback->Invoke(event.str()) || shouldBlock;
        }
        used += std::chrono::steady_clock::now() - callbackStarted;
        if (!post && rule.blockState && rule.blockState->load(std::memory_order_relaxed)) {
            shouldBlock = true;
        }
    }
    return shouldBlock;
    } catch (...) { return shouldBlock; }
}

GameTaskResult DebugFunctionRegistry::QueryRecords(
    const std::string& requestJson) noexcept {
    try {
        std::int32_t requestedLimit = 600;
        std::int32_t afterSequence32 = -1;
        (void)TryExtractJsonInt32(requestJson, "limit", &requestedLimit);
        (void)TryExtractJsonInt32(requestJson, "after_sequence", &afterSequence32);
        requestedLimit = std::clamp<std::int32_t>(requestedLimit, 50, 2000);
        const bool incremental = afterSequence32 >= 0;
        const std::uint64_t afterSequence = incremental
            ? static_cast<std::uint64_t>(afterSequence32)
            : 0U;

        // Keep the generation stable while serializing. This mutex is never
        // taken by ProcessEvent writers, so it cannot stall the hook hot path.
        std::lock_guard<std::mutex> lock(gRuleMutex);
        const bool recording = gRecordingEnabled;
        const std::uint64_t generation = gRecordGeneration;

        struct RecordView final {
            const RecordSlot* slot = nullptr;
        };
        std::vector<RecordView> views;
        views.reserve(1024);
        const std::uint64_t readyState = RecordReadyState(generation);
        for (const RecordSlot& slot : gRecordSlots) {
            if (slot.state.load(std::memory_order_acquire) != readyState) continue;
            views.push_back({&slot});
        }
        const std::size_t totalUnique = views.size();
        if (incremental) {
            views.erase(
                std::remove_if(views.begin(), views.end(),
                    [afterSequence](const RecordView& view) {
                        return view.slot->sequence <= afterSequence;
                    }),
                views.end());
            // Incremental callers consume a contiguous sequence prefix. This
            // makes it safe to retain every row client-side without re-sending
            // the entire record table on every 700 ms UI poll.
            std::sort(views.begin(), views.end(),
                [](const RecordView& left, const RecordView& right) {
                    return left.slot->sequence < right.slot->sequence;
                });
        } else {
            std::sort(views.begin(), views.end(),
                [](const RecordView& left, const RecordView& right) {
                    return left.slot->sequence > right.slot->sequence;
                });
        }

        if (views.size() > static_cast<std::size_t>(requestedLimit)) {
            views.resize(static_cast<std::size_t>(requestedLimit));
        }

        std::ostringstream rows;
        rows << "\"recording\":" << (recording ? "true" : "false")
             << ",\"generation\":" << generation
             << ",\"capacity\":" << kRecordCapacity
             << ",\"total_unique\":" << totalUnique
             << ",\"selected\":" << views.size()
             << ",\"dropped\":"
             << gRecordDropped.load(std::memory_order_relaxed)
             << ",\"records\":[";

        bool first = true;
        std::size_t metadataResolvedThisQuery = 0;
        std::size_t serialized = 0;
        std::uint64_t nextAfterSequence = afterSequence;
        constexpr std::size_t kMetadataResolveBudget = 64;
        for (const RecordView& view : views) {
            const RecordSlot& slot = *view.slot;
            if (slot.state.load(std::memory_order_acquire) != readyState) continue;

            auto metadataIt = gRecordMetadataCache.find(slot.sequence);
            if (metadataIt == gRecordMetadataCache.end()) {
                // FName -> string conversion calls into UE. Resolve only a
                // small bounded number of newly observed functions per UI poll
                // so a burst of hundreds of unique events cannot make one
                // game-thread frame do hundreds of name conversions.
                if (metadataResolvedThisQuery >= kMetadataResolveBudget) {
                    // In incremental mode we must not skip an unresolved row
                    // and then advance the cursor past it. Stop at the first
                    // row beyond this poll's bounded UE name-conversion budget.
                    if (incremental) break;
                    continue;
                }
                RecordMetadata metadata{};
                metadata.functionName = NameKeyToString(slot.functionName);
                metadata.ownerName = NameKeyToString(slot.ownerName);
                metadata.contextClassName = NameKeyToString(slot.contextClassName);
                metadataIt = gRecordMetadataCache.emplace(
                    slot.sequence, std::move(metadata)).first;
                ++metadataResolvedThisQuery;
            }

            const RecordMetadata& metadata = metadataIt->second;
            if (!first) rows << ',';
            first = false;
            ++serialized;
            if (incremental) nextAfterSequence = slot.sequence;
            const std::string composedFullName = metadata.ownerName.empty()
                ? metadata.functionName
                : metadata.ownerName + "." + metadata.functionName;
            rows << "{\"sequence\":" << slot.sequence
                 << ",\"function_index\":" << slot.functionIndex
                 << ",\"function_name\":\"" << JsonEscape(metadata.functionName) << "\""
                 << ",\"function_full_name\":\"" << JsonEscape(composedFullName) << "\""
                 << ",\"owner_name\":\"" << JsonEscape(metadata.ownerName) << "\""
                 << ",\"context_class\":\"" << JsonEscape(metadata.contextClassName) << "\""
                 << ",\"context_is_actor\":" << (slot.contextIsActor ? "true" : "false")
                 << ",\"flags_raw\":" << slot.functionFlags
                 << ",\"flags\":";
            AppendFunctionFlagsJson(rows, slot.functionFlags);
            rows << '}';
        }
        rows << ']'
             << ",\"returned\":" << serialized
             << ",\"next_after_sequence\":" << nextAfterSequence
             << ",\"incremental\":" << (incremental ? "true" : "false")
             << ",\"metadata_pending\":"
             << (views.size() >= serialized ? views.size() - serialized : 0U);
        return Ok(rows.str());
    } catch (...) {
        return Fail("debug_record_query_failed");
    }
}

GameTaskResult DebugFunctionRegistry::StartRecording() noexcept {
    try {
        std::string vmHookError;
        if (!FunctionHook::SetDebugBlueprintVmEnabled(
                true, nullptr, &vmHookError)) {
            return Fail(vmHookError.empty()
                ? "debug_process_internal_hook_enable_failed"
                : vmHookError);
        }
        std::uint64_t generation = 0;
        {
            std::lock_guard<std::mutex> lock(gRuleMutex);
            gRecordingEnabled = true;
            generation = gRecordGeneration;
            PublishSnapshotLocked();
        }
        return Ok("\"recording\":true,\"vm_internal_hook\":true,\"generation\":" +
            std::to_string(generation));
    } catch (...) {
        return Fail("debug_record_start_failed");
    }
}

GameTaskResult DebugFunctionRegistry::StopRecording() noexcept {
    try {
        std::uint64_t generation = 0;
        bool disableVmHook = false;
        {
            std::lock_guard<std::mutex> lock(gRuleMutex);
            gRecordingEnabled = false;
            generation = gRecordGeneration;
            PublishSnapshotLocked();
            disableVmHook = gRules.empty() && gScriptHooks.empty();
        }
        if (disableVmHook) {
            std::string ignored;
            (void)FunctionHook::SetDebugBlueprintVmEnabled(false, nullptr, &ignored);
        }
        return Ok(std::string("\"recording\":false,\"vm_internal_hook\":") +
            (FunctionHook::ProcessInternalHookEnabled() ? "true" : "false") +
            ",\"generation\":" + std::to_string(generation));
    } catch (...) {
        return Fail("debug_record_stop_failed");
    }
}

GameTaskResult DebugFunctionRegistry::ClearRecords() noexcept {
    try {
        std::lock_guard<std::mutex> lock(gRuleMutex);
        ++gRecordGeneration;
        if (gRecordGeneration == 0 || gRecordGeneration >= (1ull << 62U)) {
            gRecordGeneration = 1;
        }
        gRecordSequence.store(0, std::memory_order_relaxed);
        gRecordDropped.store(0, std::memory_order_relaxed);
        gRecordMetadataCache.clear();
        PublishSnapshotLocked();
        return Ok(std::string("\"recording\":") +
            (gRecordingEnabled ? "true" : "false") +
            ",\"generation\":" + std::to_string(gRecordGeneration) +
            ",\"records\":[],\"total_unique\":0,\"returned\":0,\"dropped\":0");
    } catch (...) {
        return Fail("debug_record_clear_failed");
    }
}

std::size_t DebugFunctionRegistry::RuleCount() const noexcept {
    return gPublishedRuleCount.load(std::memory_order_acquire);
}

void DebugFunctionRegistry::Shutdown() noexcept {
    std::lock_guard<std::mutex> lock(gRuleMutex);
    gPublishedSnapshot.store(nullptr, std::memory_order_release);
    gPublishedRuleCount.store(0, std::memory_order_release);
    gRecordingEnabled = false;
    ++gRecordGeneration;
    gRules.clear();
    gScriptHooks.clear();
    gCancelledScriptHookOwners.clear();
    gCancelledScriptHookOwnerOrder.clear();
    gPublishedScriptHookSnapshot.store(
        std::shared_ptr<const ScriptHookSnapshot>{},
        std::memory_order_release);
    gHasScriptHooks.store(false, std::memory_order_release);
    {
        std::lock_guard<std::mutex> eventLock(gScriptHookEventMutex);
        gScriptHookEvents.clear();
    }
    // SECOMMAND hook snapshots use atomic shared_ptr publication, so a detour
    // already in flight keeps its immutable snapshot alive until it returns.
    // Legacy Debug deny-list snapshots retain their original process-lifetime
    // history contract separately in gSnapshotHistory.
}

} // namespace semod

