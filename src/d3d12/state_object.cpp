// Ray tracing pipelines: a state object holds the shaders of its libraries, and the commands that
// set one and launch rays. The shaders run as one kernel (see shader/raytracing.h); what a program
// puts in its shader tables are the identifiers made here.
#include <algorithm>
#include <cstring>
#include <map>
#include <set>
#include <string>

#include "core/com_util.h"
#include "core/log.h"
#include "core/raw.h"
#include "d3d12/device.h"
#include "d3d12/objects.h"
#include "d3d12/pipeline.h"
#include "shader/raytracing.h"

namespace me::d3d12 {
namespace {

constexpr HRESULT kRefused = E_NOTIMPL;
constexpr uint64_t kStackPerShader = 1024; // what the kernel keeps on the stack is Metal's to size

std::string narrow(LPCWSTR text) {
    std::string out;
    for (; text != nullptr && *text != 0; ++text) {
        out.push_back(static_cast<char>(*text));
    }
    return out;
}

// The parameters of a local root signature as the layout of a shader record.
bool record_of(const RootSignature* local, std::vector<shader::RtLocalParameter>* out) {
    if (local == nullptr) {
        return true;
    }
    for (const RootParameter& parameter : local->model().parameters) {
        shader::RtLocalParameter made;
        switch (raw(parameter.type)) {
        case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
            made.kind = shader::RtLocalParameter::Kind::Constants;
            made.register_index = parameter.constants.ShaderRegister;
            made.register_space = parameter.constants.RegisterSpace;
            made.words = parameter.constants.Num32BitValues;
            break;
        case D3D12_ROOT_PARAMETER_TYPE_CBV:
        case D3D12_ROOT_PARAMETER_TYPE_SRV:
        case D3D12_ROOT_PARAMETER_TYPE_UAV:
            made.kind = raw(parameter.type) == D3D12_ROOT_PARAMETER_TYPE_CBV
                            ? shader::RtLocalParameter::Kind::ConstantBuffer
                        : raw(parameter.type) == D3D12_ROOT_PARAMETER_TYPE_SRV
                            ? shader::RtLocalParameter::Kind::ShaderResource
                            : shader::RtLocalParameter::Kind::UnorderedAccess;
            made.register_index = parameter.descriptor.ShaderRegister;
            made.register_space = parameter.descriptor.RegisterSpace;
            break;
        case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE: {
            made.kind = shader::RtLocalParameter::Kind::Table;
            uint32_t next = 0;
            for (const D3D12_DESCRIPTOR_RANGE1& range : parameter.ranges) {
                shader::RtTableRange r;
                switch (raw(range.RangeType)) {
                case D3D12_DESCRIPTOR_RANGE_TYPE_SRV:
                    r.type = shader::RtTableRange::Type::ShaderResource;
                    break;
                case D3D12_DESCRIPTOR_RANGE_TYPE_UAV:
                    r.type = shader::RtTableRange::Type::UnorderedAccess;
                    break;
                case D3D12_DESCRIPTOR_RANGE_TYPE_CBV:
                    r.type = shader::RtTableRange::Type::ConstantBuffer;
                    break;
                default:
                    r.type = shader::RtTableRange::Type::Sampler;
                    break;
                }
                r.register_index = range.BaseShaderRegister;
                r.register_space = range.RegisterSpace;
                r.count = range.NumDescriptors;
                r.offset =
                    range.OffsetInDescriptorsFromTableStart == D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND
                        ? next
                        : range.OffsetInDescriptorsFromTableStart;
                next = r.offset + (range.NumDescriptors == UINT_MAX ? 0 : range.NumDescriptors);
                made.ranges.push_back(r);
            }
            break;
        }
        default:
            log("state object: a local root signature has a parameter of a kind this does not "
                "know");
            return false;
        }
        out->push_back(made);
    }
    return true;
}

std::array<uint8_t, 32> bytes_of(const shader::RtIdentifier& identifier) {
    std::array<uint8_t, 32> out{};
    std::memcpy(out.data(), identifier.words, out.size());
    return out;
}

} // namespace

// What a state object is made of, kept so that others can build on it: a collection is nothing
// else, and AddToStateObject starts from the model of the object it grows.
struct StateModel {
    struct Library {
        std::shared_ptr<const std::vector<uint8_t>> code;
        std::vector<shader::RtEntry> entries;
    };
    struct Shader {
        size_t library = 0;
        size_t entry = 0;
    };
    struct Group {
        std::string name, closest, any, intersection;
    };
    using Root = std::shared_ptr<const RootSignature>;

    std::vector<Library> libraries;
    std::map<std::string, Shader> shaders; // every export, with the hidden ones of imports
    std::set<std::string> visible;         // the exports a program can name
    std::vector<Group> groups;
    std::map<std::string, Root> locals; // local root signature of an export or hit group
    Root default_local;                 // of whatever has none of its own
    Root global_root;
    uint32_t max_depth = 1;
    uint32_t imports = 0; // collections imported so far, for the hidden names
};

namespace {

StateModel::Root hold(const RootSignature* root) {
    if (root == nullptr) {
        return nullptr;
    }
    auto* mutable_root = const_cast<RootSignature*>(root);
    mutable_root->AddRef();
    return StateModel::Root(root,
                            [mutable_root](const RootSignature*) { mutable_root->Release(); });
}

// Brings the shaders and hit groups of a collection into a model, under the names the program
// asks for.
HRESULT import_collection(const StateModel& from, const D3D12_EXISTING_COLLECTION_DESC& desc,
                          StateModel* into) {
    const size_t base = into->libraries.size();
    into->libraries.insert(into->libraries.end(), from.libraries.begin(), from.libraries.end());
    const std::string prefix = "\x01" + std::to_string(into->imports++) + ":";
    const auto local_of = [&](const std::string& name) {
        const auto found = from.locals.find(name);
        return found != from.locals.end() ? found->second : from.default_local;
    };
    // Every shader under a hidden name, which the hit groups of the collection use.
    for (const auto& entry : from.shaders) {
        into->shaders[prefix + entry.first] = {base + entry.second.library, entry.second.entry};
        if (const StateModel::Root local = local_of(entry.first)) {
            into->locals[prefix + entry.first] = local;
        }
    }
    const auto expose = [&](const std::string& original, const std::string& name) {
        const auto found = from.shaders.find(original);
        if (found != from.shaders.end() && from.visible.count(original) != 0) {
            if (!into->shaders
                     .emplace(name,
                              StateModel::Shader{base + found->second.library, found->second.entry})
                     .second) {
                return false;
            }
            into->visible.insert(name);
            if (const StateModel::Root local = local_of(original)) {
                into->locals[name] = local;
            }
            return true;
        }
        for (const StateModel::Group& group : from.groups) {
            if (group.name == original) {
                into->groups.push_back({name, prefix + group.closest, prefix + group.any,
                                        prefix + group.intersection});
                // A name that is empty stays empty.
                for (std::string* member : {&into->groups.back().closest, &into->groups.back().any,
                                            &into->groups.back().intersection}) {
                    if (member->size() == prefix.size()) {
                        member->clear();
                    }
                }
                if (const StateModel::Root local = local_of(original)) {
                    into->locals[name] = local;
                }
                return true;
            }
        }
        return false;
    };
    if (desc.NumExports == 0) {
        for (const std::string& name : from.visible) {
            if (!expose(name, name)) {
                return E_INVALIDARG;
            }
        }
        for (const StateModel::Group& group : from.groups) {
            if (!expose(group.name, group.name)) {
                return E_INVALIDARG;
            }
        }
    } else {
        for (UINT i = 0; i < desc.NumExports; ++i) {
            const std::string name = narrow(desc.pExports[i].Name);
            const std::string original = desc.pExports[i].ExportToRename != nullptr
                                             ? narrow(desc.pExports[i].ExportToRename)
                                             : name;
            if (!expose(original, name)) {
                log("state object: the collection has no export called " + original);
                return E_INVALIDARG;
            }
        }
    }
    if (from.global_root && !into->global_root) {
        into->global_root = from.global_root;
    }
    into->max_depth = std::max(into->max_depth, from.max_depth);
    return S_OK;
}

// Adds what a description holds to a model.
HRESULT add_subobjects(Device* device, const D3D12_STATE_OBJECT_DESC& desc, StateModel* model) {
    // Root signatures and associations a library declares itself, by subobject name.
    std::map<std::string, std::pair<bool, StateModel::Root>> declared_roots; // local, root
    struct DeclaredAssociation {
        std::string name;
        std::vector<std::string> exports;
    };
    std::vector<DeclaredAssociation> declared_associations;
    // The local root signatures of this description, and who they are associated with.
    std::map<const D3D12_STATE_SUBOBJECT*, const RootSignature*> local_roots;
    std::vector<const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION*> associations;
    for (UINT i = 0; i < desc.NumSubobjects; ++i) {
        const D3D12_STATE_SUBOBJECT& sub = desc.pSubobjects[i];
        if (sub.pDesc == nullptr) {
            return E_INVALIDARG;
        }
        switch (raw(sub.Type)) {
        case D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY: {
            const auto& library_desc = *static_cast<const D3D12_DXIL_LIBRARY_DESC*>(sub.pDesc);
            const auto* code =
                static_cast<const uint8_t*>(library_desc.DXILLibrary.pShaderBytecode);
            if (code == nullptr) {
                return E_INVALIDARG;
            }
            StateModel::Library library;
            library.code = std::make_shared<const std::vector<uint8_t>>(
                code, code + library_desc.DXILLibrary.BytecodeLength);
            std::string error;
            if (!shader::rt_library_entries(library.code->data(), library.code->size(),
                                            &library.entries, &error)) {
                log("state object: " + error);
                return E_INVALIDARG;
            }
            // What the library says itself: its hit groups and the recursion depth it wants.
            std::vector<shader::RtLibrarySubobject> declared;
            if (!shader::rt_library_subobjects(library.code->data(), library.code->size(),
                                               &declared, &error)) {
                log("state object: " + error);
                return E_INVALIDARG;
            }
            for (const shader::RtLibrarySubobject& found : declared) {
                if (found.kind == shader::RtLibrarySubobject::Kind::HitGroup) {
                    model->groups.push_back(
                        {found.name, found.closest, found.any, found.intersection});
                } else if (found.kind == shader::RtLibrarySubobject::Kind::PipelineConfig) {
                    model->max_depth = std::max(model->max_depth, found.max_depth);
                } else if (found.kind == shader::RtLibrarySubobject::Kind::RootSignature) {
                    // Microsoft's serialized form, made into a root signature as the program's
                    // own would be.
                    RootSignatureModel parsed_model;
                    if (!deserialize_microsoft(found.blob.data(), found.blob.size(),
                                               &parsed_model)) {
                        log("state object: the root signature " + found.name +
                            " in the library is damaged or not supported");
                        return E_INVALIDARG;
                    }
                    auto* made = new RootSignature(device, std::move(parsed_model));
                    declared_roots[found.name] = {found.local, hold(made)};
                    made->Release();
                } else if (found.kind == shader::RtLibrarySubobject::Kind::Association) {
                    declared_associations.push_back({found.associated, found.exports_of});
                }
            }
            const size_t index = model->libraries.size();
            const auto add = [&](const std::string& name, size_t entry) {
                if (!model->shaders.emplace(name, StateModel::Shader{index, entry}).second) {
                    return false;
                }
                model->visible.insert(name);
                return true;
            };
            if (library_desc.NumExports == 0) {
                for (size_t e = 0; e < library.entries.size(); ++e) {
                    if (!add(library.entries[e].display, e)) {
                        return E_INVALIDARG;
                    }
                }
            } else {
                if (library_desc.pExports == nullptr) {
                    return E_INVALIDARG;
                }
                for (UINT e = 0; e < library_desc.NumExports; ++e) {
                    const std::string name = narrow(library_desc.pExports[e].Name);
                    const std::string original =
                        library_desc.pExports[e].ExportToRename != nullptr
                            ? narrow(library_desc.pExports[e].ExportToRename)
                            : name;
                    size_t found = library.entries.size();
                    for (size_t k = 0; k < library.entries.size(); ++k) {
                        if (library.entries[k].display == original ||
                            library.entries[k].name == original) {
                            found = k;
                            break;
                        }
                    }
                    if (found == library.entries.size() || !add(name, found)) {
                        log("state object: the library has no shader called " + original);
                        return E_INVALIDARG;
                    }
                }
            }
            model->libraries.push_back(std::move(library));
            break;
        }
        case D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION: {
            const auto& collection = *static_cast<const D3D12_EXISTING_COLLECTION_DESC*>(sub.pDesc);
            auto* other = dynamic_cast<StateObject*>(collection.pExistingCollection);
            if (other == nullptr || other->model() == nullptr ||
                (collection.NumExports != 0 && collection.pExports == nullptr)) {
                return E_INVALIDARG;
            }
            const HRESULT imported = import_collection(*other->model(), collection, model);
            if (FAILED(imported)) {
                return imported;
            }
            break;
        }
        case D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP: {
            const auto& group = *static_cast<const D3D12_HIT_GROUP_DESC*>(sub.pDesc);
            if (group.HitGroupExport == nullptr) {
                return E_INVALIDARG;
            }
            model->groups.push_back(
                {narrow(group.HitGroupExport), narrow(group.ClosestHitShaderImport),
                 narrow(group.AnyHitShaderImport), narrow(group.IntersectionShaderImport)});
            break;
        }
        case D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE:
            model->global_root = hold(dynamic_cast<const RootSignature*>(
                static_cast<const D3D12_GLOBAL_ROOT_SIGNATURE*>(sub.pDesc)->pGlobalRootSignature));
            break;
        case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG:
            model->max_depth = std::max(
                model->max_depth, static_cast<const D3D12_RAYTRACING_PIPELINE_CONFIG*>(sub.pDesc)
                                      ->MaxTraceRecursionDepth);
            break;
        case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG1:
            model->max_depth = std::max(
                model->max_depth, static_cast<const D3D12_RAYTRACING_PIPELINE_CONFIG1*>(sub.pDesc)
                                      ->MaxTraceRecursionDepth);
            break;
        case D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE:
            local_roots[&sub] = dynamic_cast<const RootSignature*>(
                static_cast<const D3D12_LOCAL_ROOT_SIGNATURE*>(sub.pDesc)->pLocalRootSignature);
            break;
        case D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION:
            associations.push_back(
                static_cast<const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION*>(sub.pDesc));
            break;
        case D3D12_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG:
        case D3D12_STATE_SUBOBJECT_TYPE_NODE_MASK:
        case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG:
            break; // the payload and attribute sizes need no checking here
        default:
            log("state object: a subobject of type " + std::to_string(raw(sub.Type)) +
                " is not supported yet");
            return kRefused;
        }
    }
    // Who each local root signature is for: the exports it is associated with, or, with no
    // association, everything that has no other.
    std::set<const D3D12_STATE_SUBOBJECT*> associated;
    for (const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION* association : associations) {
        const auto found = local_roots.find(association->pSubobjectToAssociate);
        if (found == local_roots.end()) {
            continue; // an association for something else, such as a configuration
        }
        associated.insert(association->pSubobjectToAssociate);
        const StateModel::Root root = hold(found->second);
        if (association->NumExports == 0) {
            model->default_local = root;
        }
        for (UINT i = 0; i < association->NumExports; ++i) {
            model->locals[narrow(association->pExports[i])] = root;
        }
    }
    for (const auto& entry : local_roots) {
        if (associated.count(entry.first) == 0) {
            model->default_local = hold(entry.second);
        }
    }
    // The same for what the libraries declared: a local root signature goes to the exports it is
    // associated with, or to everything that has no other; a global one is the pipeline's.
    std::set<std::string> associated_by_library;
    for (const DeclaredAssociation& association : declared_associations) {
        const auto found = declared_roots.find(association.name);
        if (found == declared_roots.end()) {
            continue;
        }
        associated_by_library.insert(association.name);
        if (!found->second.first) {
            model->global_root = found->second.second;
        } else if (association.exports.empty()) {
            model->default_local = found->second.second;
        }
        for (const std::string& name : association.exports) {
            if (found->second.first && !name.empty()) {
                model->locals[name] = found->second.second;
            }
        }
    }
    for (const auto& [name, entry] : declared_roots) {
        if (associated_by_library.count(name) != 0) {
            continue;
        }
        if (entry.first) {
            model->default_local = entry.second;
        } else {
            model->global_root = entry.second;
        }
    }
    if (model->max_depth == 0 ||
        model->max_depth > D3D12_RAYTRACING_MAX_DECLARABLE_TRACE_RECURSION_DEPTH) {
        return E_INVALIDARG;
    }
    return S_OK;
}

} // namespace

// Makes the pipeline of a model: its shaders as one kernel, and the identifiers for its tables.
HRESULT Device::build_state_object(const std::shared_ptr<const StateModel>& model, REFIID riid,
                                   void** ppStateObject) {
    shader::RtProgram program;
    program.max_depth = model->max_depth;
    std::vector<StateObject::Export> named;
    // A shader that runs with different local root signatures is a stage for each, since what it
    // reads from its record differs.
    std::map<std::pair<std::string, const RootSignature*>, int> stage_by;
    const auto local_for = [&](const std::string& name) -> const RootSignature* {
        const auto found = model->locals.find(name);
        return found != model->locals.end() ? found->second.get() : model->default_local.get();
    };
    const auto stage_of = [&](const std::string& name, const RootSignature* local,
                              shader::RtKind* kind) -> int {
        const auto found = model->shaders.find(name);
        if (found == model->shaders.end()) {
            return -1;
        }
        const StateModel::Library& library = model->libraries[found->second.library];
        const shader::RtEntry& entry = library.entries[found->second.entry];
        if (kind != nullptr) {
            *kind = entry.kind;
        }
        int& index = stage_by.try_emplace({name, local}, -1).first->second;
        if (index < 0) {
            shader::RtStage stage;
            stage.dxil = library.code->data();
            stage.size = library.code->size();
            stage.entry = entry.name;
            stage.kind = entry.kind;
            if (!record_of(local, &stage.record)) {
                return -2;
            }
            index = static_cast<int>(program.stages.size());
            program.stages.push_back(stage);
        }
        return index;
    };
    // The ray generation, miss and callable shaders the program can name, and the shaders the hit
    // groups name.
    for (const std::string& name : model->visible) {
        const StateModel::Shader& found = model->shaders.at(name);
        const shader::RtKind kind = model->libraries[found.library].entries[found.entry].kind;
        if (kind != shader::RtKind::RayGen && kind != shader::RtKind::Miss &&
            kind != shader::RtKind::Callable) {
            continue;
        }
        const int stage = stage_of(name, local_for(name), nullptr);
        if (stage < 0) {
            return stage == -2 ? kRefused : E_INVALIDARG;
        }
        named.push_back(
            {name, bytes_of(shader::rt_shader_identifier(kind, stage)), kStackPerShader});
    }
    for (const StateModel::Group& group : model->groups) {
        shader::RtGroup made;
        const auto import = [&](const std::string& name, shader::RtKind wanted, int* out) {
            if (name.empty()) {
                return true;
            }
            shader::RtKind kind{};
            const int stage = stage_of(name, local_for(group.name), &kind);
            if (stage < 0 || kind != wanted) {
                log("state object: hit group " + group.name +
                    " names a shader that is not there, or of the wrong kind");
                return false;
            }
            *out = stage;
            return true;
        };
        if (!import(group.closest, shader::RtKind::ClosestHit, &made.closest) ||
            !import(group.any, shader::RtKind::AnyHit, &made.any) ||
            !import(group.intersection, shader::RtKind::Intersection, &made.intersection)) {
            return E_INVALIDARG;
        }
        program.groups.push_back(made);
        named.push_back({group.name, bytes_of(shader::rt_group_identifier(made)), kStackPerShader});
    }
    bool has_raygen = false;
    for (const shader::RtStage& stage : program.stages) {
        has_raygen = has_raygen || stage.kind == shader::RtKind::RayGen;
    }
    if (!has_raygen) {
        log("state object: no ray generation shader is exported");
        return E_INVALIDARG;
    }

    std::shared_ptr<backend::GpuPipeline> pipeline;
    bool addresses = false;
    const HRESULT built =
        build_raytracing_pipeline(*gpu_, program, model->global_root.get(), &pipeline, &addresses);
    if (FAILED(built)) {
        return built;
    }
    if (ppStateObject == nullptr) {
        return S_FALSE;
    }
    PipelineTraits traits;
    traits.known = true;
    traits.compute = true;
    traits.uses_heaps = pipeline->uses_descriptor_heaps();
    traits.root_signature = reinterpret_cast<uintptr_t>(model->global_root.get());
    auto* object = new StateObject(this, std::move(pipeline), std::move(named), traits,
                                   kStackPerShader * (model->max_depth + 1), addresses, model);
    const HRESULT result = object->QueryInterface(riid, ppStateObject);
    object->Release();
    return result;
}

HRESULT Device::CreateStateObject(const D3D12_STATE_OBJECT_DESC* pDesc, REFIID riid,
                                  void** ppStateObject) {
    if (pDesc == nullptr || (pDesc->NumSubobjects != 0 && pDesc->pSubobjects == nullptr)) {
        return E_INVALIDARG;
    }
    const bool collection = raw(pDesc->Type) == D3D12_STATE_OBJECT_TYPE_COLLECTION;
    if (!collection && raw(pDesc->Type) != D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
        log("this type of state object is not supported");
        return kRefused;
    }
    auto model = std::make_shared<StateModel>();
    const HRESULT parsed = add_subobjects(this, *pDesc, model.get());
    if (FAILED(parsed)) {
        return parsed;
    }
    if (!collection) {
        return build_state_object(model, riid, ppStateObject);
    }
    // A collection has nothing to run until a pipeline imports it; it keeps what it is made of.
    if (ppStateObject == nullptr) {
        return S_FALSE;
    }
    auto* object = new StateObject(this, nullptr, {}, PipelineTraits{}, 0, false, model);
    const HRESULT result = object->QueryInterface(riid, ppStateObject);
    object->Release();
    return result;
}

HRESULT Device::AddToStateObject(const D3D12_STATE_OBJECT_DESC* pAddition,
                                 ID3D12StateObject* pStateObjectToGrowFrom, REFIID riid,
                                 void** ppNewStateObject) {
    auto* from = dynamic_cast<StateObject*>(pStateObjectToGrowFrom);
    if (pAddition == nullptr || from == nullptr || from->model() == nullptr ||
        (pAddition->NumSubobjects != 0 && pAddition->pSubobjects == nullptr) ||
        raw(pAddition->Type) != D3D12_STATE_OBJECT_TYPE_RAYTRACING_PIPELINE) {
        return E_INVALIDARG;
    }
    auto model = std::make_shared<StateModel>(*from->model());
    const HRESULT parsed = add_subobjects(this, *pAddition, model.get());
    if (FAILED(parsed)) {
        return parsed;
    }
    return build_state_object(model, riid, ppNewStateObject);
}

HRESULT StateObject::QueryInterface(REFIID riid, void** ppvObject) {
    if (ppvObject != nullptr && same_iid(riid, IID_ID3D12StateObjectProperties)) {
        AddRef();
        *ppvObject = static_cast<ID3D12StateObjectProperties*>(&properties_);
        return S_OK;
    }
    return Child::QueryInterface(riid, ppvObject);
}

void* StateObject::Properties::GetShaderIdentifier(LPCWSTR pExportName) {
    const std::string name = narrow(pExportName);
    for (Export& found : owner_.exports_) {
        if (found.name == name) {
            return found.identifier.data();
        }
    }
    return nullptr;
}

UINT64 StateObject::Properties::GetShaderStackSize(LPCWSTR pExportName) {
    const std::string name = narrow(pExportName);
    for (const Export& found : owner_.exports_) {
        if (found.name == name) {
            return found.stack_bytes;
        }
    }
    return ~UINT64{0};
}

void GraphicsCommandList::SetPipelineState1(ID3D12StateObject* pStateObject) {
    auto* state = dynamic_cast<StateObject*>(pStateObject);
    if (is_closed(__func__)) {
        return;
    }
    if (state == nullptr) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH,
                     __func__, "the state object is null or not one this library made");
        }
        return;
    }
    if (state->pipeline() == nullptr) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR, D3D12_MESSAGE_ID_PIPELINE_STATE_TYPE_MISMATCH,
                     __func__, "a collection cannot be set: it has no pipeline to run");
        }
        return;
    }
    pipeline_ = state->traits();
    pipeline_set_ = true;
    ray_addresses_ = state->ray_addresses();
    stream_->commands.push_back(backend::SetPipeline{state->pipeline()});
}

void GraphicsCommandList::DispatchRays(const D3D12_DISPATCH_RAYS_DESC* pDesc) {
    if (is_closed(__func__) || pDesc == nullptr || pDesc->Width == 0 || pDesc->Height == 0 ||
        pDesc->Depth == 0) {
        return;
    }
    check_dispatch(__func__);
    backend::DispatchRays rays;
    rays.width = pDesc->Width;
    rays.height = pDesc->Height;
    rays.depth = pDesc->Depth;
    const auto resolve = [&](D3D12_GPU_VIRTUAL_ADDRESS address, UINT64 stride,
                             backend::ShaderTable* table) {
        if (address == 0) {
            return true;
        }
        table->stride = stride;
        return device().resolve_address(address, &table->buffer, &table->offset);
    };
    if (!resolve(pDesc->RayGenerationShaderRecord.StartAddress, 0, &rays.raygen) ||
        !resolve(pDesc->MissShaderTable.StartAddress, pDesc->MissShaderTable.StrideInBytes,
                 &rays.miss) ||
        !resolve(pDesc->HitGroupTable.StartAddress, pDesc->HitGroupTable.StrideInBytes,
                 &rays.hit) ||
        !resolve(pDesc->CallableShaderTable.StartAddress, pDesc->CallableShaderTable.StrideInBytes,
                 &rays.callable)) {
        if (checking()) {
            complain(D3D12_MESSAGE_SEVERITY_ERROR,
                     D3D12_MESSAGE_ID_COMMAND_LIST_DISPATCH_ROOT_SIGNATURE_NOT_SET, __func__,
                     "a shader table does not point into a buffer this library made");
        }
        return;
    }
    for (DescriptorHeap* heap : heaps_) {
        const auto low = static_cast<uint32_t>(heap->GetGPUDescriptorHandleForHeapStart().ptr);
        if (raw(heap->GetDesc().Type) == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
            rays.sampler_heap_low = low;
        } else if (raw(heap->GetDesc().Type) == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
            rays.resource_heap_low = low;
        }
    }
    rays.descriptor_size = sizeof(Descriptor);
    if (ray_addresses_) {
        rays.ranges = device().address_ranges();
    }
    place_tables(true);
    stream_->commands.push_back(std::move(rays));
}

} // namespace me::d3d12
