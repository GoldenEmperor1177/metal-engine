#pragma once

#include <cstddef>
#include <vector>

#include "d3d12/api.h"
#include "shader/translate.h"

namespace me::d3d12 {

struct RootParameter {
    D3D12_ROOT_PARAMETER_TYPE type;
    D3D12_SHADER_VISIBILITY visibility;
    D3D12_ROOT_CONSTANTS constants;
    D3D12_ROOT_DESCRIPTOR1 descriptor;
    std::vector<D3D12_DESCRIPTOR_RANGE1> ranges;
};

struct RootSignatureModel {
    D3D12_ROOT_SIGNATURE_FLAGS flags = D3D12_ROOT_SIGNATURE_FLAG_NONE;
    std::vector<RootParameter> parameters;
    std::vector<D3D12_STATIC_SAMPLER_DESC> static_samplers;
    // Set by flatten: how the shaders' bindings outside space 0 are renamed.
    std::vector<shader::RegisterMove> moves;
};

// Renames every bounded binding outside register space 0 to a free register of space 0, so that
// nothing after this has to know about spaces. One that finds no room keeps its space and is
// refused when a shader uses it.
void flatten(RootSignatureModel* model);

// Both return false when the description holds a value that is not one of the enumerators.
bool model_from_desc(const D3D12_ROOT_SIGNATURE_DESC& desc, RootSignatureModel* model);
bool model_from_desc(const D3D12_ROOT_SIGNATURE_DESC1& desc, RootSignatureModel* model);

std::vector<unsigned char> serialize(const RootSignatureModel& model);
// Returns false if the bytes were not produced by serialize().
bool deserialize(const void* data, size_t size, RootSignatureModel* model);

// Reads the form Microsoft's compiler stores a root signature in (version 1.0 or 1.1, the content
// of the part of a DXBC container), as a shader library carries it. False for damaged bytes.
bool deserialize_microsoft(const void* data, size_t size, RootSignatureModel* model);

// Writes that same form (version 1.1 when `v11`, else 1.0, which has no range or descriptor
// flags). D3D12SerializeRootSignature hands out these bytes.
std::vector<unsigned char> serialize_microsoft(const RootSignatureModel& model, bool v11);

} // namespace me::d3d12
