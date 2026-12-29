#include "fake_gpu.h"

#include <mutex>

namespace {

// Several threads can use the fake GPU at once; the log they all write to is shared.
std::mutex& pipeline_mutex() {
    static std::mutex mutex;
    return mutex;
}

} // namespace

void FakeFence::signal(uint64_t value) {
    if (value > value_) {
        value_ = value;
    }
    for (auto it = pending_.begin(); it != pending_.end();) {
        if (value_ >= it->first) {
            it->second();
            it = pending_.erase(it);
        } else {
            ++it;
        }
    }
}

void FakeFence::notify(uint64_t value, std::function<void()> fn) {
    if (value_ >= value) {
        fn();
    } else {
        pending_.emplace_back(value, std::move(fn));
    }
}

void FakeBuffer::set_label(const std::string& label) {
    {
        const std::lock_guard<std::mutex> lock(pipeline_mutex());
        fake_log().labels.push_back(label);
    }
}

void FakeQueue::execute(
    const std::vector<std::shared_ptr<const me::backend::CommandStream>>& lists) {
    for (const auto& list : lists) {
        {
            const std::lock_guard<std::mutex> lock(pipeline_mutex());
            fake_log().executed.push_back(me::backend::flatten(list));
        }
    }
}

FakeSwapChain::FakeSwapChain(const me::backend::SwapChainDesc& desc)
    : width_(desc.width != 0 ? desc.width : 640), height_(desc.height != 0 ? desc.height : 480) {
    for (uint32_t i = 0; i < desc.buffer_count; ++i) {
        buffers_.push_back(std::make_shared<FakeTexture>());
    }
}

bool FakeSwapChain::resize(uint32_t width, uint32_t height, uint32_t buffer_count, uint32_t) {
    width_ = width != 0 ? width : 640;
    height_ = height != 0 ? height : 480;
    const uint32_t count = buffer_count != 0 ? buffer_count : this->buffer_count();
    buffers_.clear();
    for (uint32_t i = 0; i < count; ++i) {
        buffers_.push_back(std::make_shared<FakeTexture>());
    }
    index_ = 0;
    return true;
}

void FakeSwapChain::present(me::backend::GpuQueue&) {
    {
        const std::lock_guard<std::mutex> lock(pipeline_mutex());
        ++fake_log().presents;
    }
    index_ = (index_ + 1) % buffer_count();
}

std::unique_ptr<me::backend::GpuQueue> FakeGpu::create_queue() {
    return std::make_unique<FakeQueue>();
}

std::unique_ptr<me::backend::GpuSwapChain>
FakeGpu::create_swapchain(const me::backend::SwapChainDesc& desc) {
    return desc.window == 0 ? nullptr : std::make_unique<FakeSwapChain>(desc);
}

std::shared_ptr<me::backend::GpuPipeline>
FakeGpu::create_render_pipeline(const me::backend::RenderPipelineDesc& desc, std::string*) {
    const std::lock_guard<std::mutex> lock(pipeline_mutex());
    fake_log().pipelines.push_back(desc);
    auto pipeline = std::make_shared<FakePipeline>();
    pipeline->heaps = !desc.vertex_heap.empty() || !desc.fragment_heap.empty();
    return pipeline;
}

std::shared_ptr<me::backend::GpuPipeline>
FakeGpu::create_compute_pipeline(const me::backend::ComputePipelineDesc& desc, std::string*) {
    const std::lock_guard<std::mutex> lock(pipeline_mutex());
    fake_log().compute_pipelines.push_back(desc);
    auto pipeline = std::make_shared<FakePipeline>();
    pipeline->heaps = !desc.heap.empty();
    return pipeline;
}

std::shared_ptr<me::backend::GpuTexture>
FakeGpu::create_texture(const me::backend::TextureDesc& desc) {
    {
        const std::lock_guard<std::mutex> lock(pipeline_mutex());
        fake_log().textures.push_back(desc);
    }
    return std::make_shared<FakeTexture>();
}

std::shared_ptr<me::backend::GpuBuffer>
FakeGpu::create_placed_buffer(me::backend::GpuHeap&, uint64_t offset, uint64_t size) {
    {
        const std::lock_guard<std::mutex> lock(pipeline_mutex());
        fake_log().placements.push_back(offset);
    }
    return std::make_shared<FakeBuffer>(size);
}

std::shared_ptr<me::backend::GpuTexture>
FakeGpu::create_placed_texture(me::backend::GpuHeap&, uint64_t offset,
                               const me::backend::TextureDesc& desc) {
    {
        const std::lock_guard<std::mutex> lock(pipeline_mutex());
        fake_log().placements.push_back(offset);
    }
    {
        const std::lock_guard<std::mutex> lock(pipeline_mutex());
        fake_log().textures.push_back(desc);
    }
    return std::make_shared<FakeTexture>();
}

FakeLog& fake_log() {
    static FakeLog log;
    return log;
}

std::vector<std::shared_ptr<me::backend::GpuDevice>>& fake_gpus() {
    static std::vector<std::shared_ptr<me::backend::GpuDevice>> gpus;
    return gpus;
}

namespace me::backend {

bool enable_validation() {
    {
        const std::lock_guard<std::mutex> lock(pipeline_mutex());
        ++fake_log().validations;
    }
    return true;
}

std::vector<std::shared_ptr<GpuDevice>> enumerate_devices() {
    return fake_gpus();
}

} // namespace me::backend

std::shared_ptr<me::backend::GpuDescriptorSnapshot>
FakeGpu::create_descriptor_snapshot(std::vector<me::backend::HeapEntry> entries) {
    auto snapshot = std::make_shared<FakeSnapshot>();
    snapshot->entries = std::move(entries);
    return snapshot;
}

std::shared_ptr<me::backend::GpuSampler>
FakeGpu::create_sampler(const me::backend::SamplerDesc& desc) {
    {
        const std::lock_guard<std::mutex> lock(pipeline_mutex());
        fake_log().samplers.push_back(desc);
    }
    return std::make_shared<FakeSampler>();
}
