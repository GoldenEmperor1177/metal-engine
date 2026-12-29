#pragma once

#include <memory>

#include "core/backend.h"
#include "d3d12/api.h"
#include "d3d12/pipeline_stream.h"

namespace me::shader {
struct RtProgram;
}

namespace me::d3d12 {

// Size in bytes of the supported vertex formats, 0 for any other.
uint32_t vertex_format_size(DXGI_FORMAT format);

// Validates the description, converts its shaders and asks the backend for a pipeline.
// The backend's form of a sampler's settings. False when a value is outside its enumeration or
// range, as a D3D12 runtime would refuse it.
bool sampler_desc_of(uint32_t filter, const uint32_t address[3], float lod_bias,
                     uint32_t max_anisotropy, uint32_t comparison, float min_lod, float max_lod,
                     backend::SamplerDesc* out);

HRESULT build_graphics_pipeline(backend::GpuDevice& gpu,
                                const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc,
                                std::shared_ptr<backend::GpuPipeline>* out,
                                const float* float_depth_bias = nullptr,
                                const D3D12_SHADER_BYTECODE* mesh = nullptr,
                                const D3D12_SHADER_BYTECODE* amplification = nullptr,
                                const ViewInstancing* views = nullptr);

// The same for the shaders of a ray tracing pipeline, which run as one compute kernel; `root` is
// the pipeline's global root signature, or null.
class RootSignature;
HRESULT build_raytracing_pipeline(backend::GpuDevice& gpu, shader::RtProgram& program,
                                  const RootSignature* root,
                                  std::shared_ptr<backend::GpuPipeline>* out, bool* addresses);

// The same for a compute pipeline.
HRESULT build_compute_pipeline(backend::GpuDevice& gpu,
                               const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc,
                               std::shared_ptr<backend::GpuPipeline>* out);

} // namespace me::d3d12
