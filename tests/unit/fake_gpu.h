#pragma once

#include <memory>
#include <string>
#include <vector>

#include "core/backend.h"

class FakeTexture final : public me::backend::GpuTexture {};

class FakeBuffer final : public me::backend::GpuBuffer {
public:
    explicit FakeBuffer(uint64_t size) : bytes_(size) {}

    void* data() override {
        return bytes_.data();
    }
    uint64_t size() const override {
        return bytes_.size();
    }
    void set_label(const std::string& label) override;

private:
    std::vector<unsigned char> bytes_;
};

class FakeSampler final : public me::backend::GpuSampler {};

class FakePipeline final : public me::backend::GpuPipeline {
public:
    bool heaps = false;
    bool uses_descriptor_heaps() const override {
        return heaps;
    }
};

// What a descriptor heap held when a list was submitted: the tests read the entries.
class FakeSnapshot final : public me::backend::GpuDescriptorSnapshot {
public:
    std::vector<me::backend::HeapEntry> entries;
};

class FakeFence final : public me::backend::GpuFence {
public:
    explicit FakeFence(uint64_t initial) : value_(initial) {}

    uint64_t completed_value() override {
        return value_;
    }
    void signal(uint64_t value) override;
    bool wait(uint64_t value, uint32_t) override {
        return value_ >= value;
    }
    void notify(uint64_t value, std::function<void()> fn) override;

private:
    uint64_t value_;
    std::vector<std::pair<uint64_t, std::function<void()>>> pending_;
};

class FakeQueue final : public me::backend::GpuQueue {
public:
    void
    execute(const std::vector<std::shared_ptr<const me::backend::CommandStream>>& lists) override;
    void signal(me::backend::GpuFence& fence, uint64_t value) override {
        fence.signal(value);
    }
    void wait(me::backend::GpuFence&, uint64_t) override {
        ++waits;
    }
    bool calibrate_clocks(uint64_t* gpu, uint64_t* cpu) override {
        *gpu = 1000;
        *cpu = 2000;
        return true;
    }

    int waits = 0;
};

class FakeSwapChain final : public me::backend::GpuSwapChain {
public:
    explicit FakeSwapChain(const me::backend::SwapChainDesc& desc);

    uint32_t width() const override {
        return width_;
    }
    uint32_t height() const override {
        return height_;
    }
    uint32_t buffer_count() const override {
        return static_cast<uint32_t>(buffers_.size());
    }
    std::shared_ptr<me::backend::GpuTexture> buffer(uint32_t index) override {
        return buffers_[index];
    }
    uint32_t current_index() const override {
        return index_;
    }
    void present(me::backend::GpuQueue&) override;
    bool save_png(uint32_t, const std::string&) override {
        return true;
    }
    bool resize(uint32_t width, uint32_t height, uint32_t buffer_count, uint32_t) override;

    uint32_t width_;
    uint32_t height_;
    uint32_t index_ = 0;
    std::vector<std::shared_ptr<me::backend::GpuTexture>> buffers_;
};

class FakeHeap final : public me::backend::GpuHeap {
public:
    explicit FakeHeap(uint64_t size) : size_(size) {}
    uint64_t size() const override {
        return size_;
    }

private:
    uint64_t size_;
};

class FakeGpu final : public me::backend::GpuDevice {
public:
    FakeGpu(std::string name, uint64_t registry_id)
        : name_(std::move(name)), registry_id_(registry_id) {}

    // Tests lower this to stand for a GPU with less read-write texture support.
    uint32_t tier = 2;
    std::vector<me::backend::DisplayInfo> screens; // none unless a test adds some
    std::vector<me::backend::DisplayInfo> displays() const override {
        return screens;
    }

    std::string name() const override {
        return name_;
    }
    bool supports_sample_count(uint32_t, uint32_t sample_count) override {
        return sample_count == 1 || sample_count == 2 || sample_count == 4 || sample_count == 8;
    }
    uint32_t read_write_tier() const override {
        return tier;
    }
    uint64_t registry_id() const override {
        return registry_id_;
    }
    uint64_t recommended_max_working_set() const override {
        return 4096;
    }
    uint64_t current_allocated_size() const override {
        return 1024;
    }
    // Tests turn this on to stand for a GPU that can trace rays; its structures take 1000 bytes
    // and 500 bytes of scratch whatever they hold.
    bool rays = false;
    bool supports_raytracing() const override {
        return rays;
    }
    bool accel_sizes(const me::backend::AccelBuildDesc& desc,
                     me::backend::AccelSizes* out) override {
        out->result = 1000 + 100 * (desc.geometries.size() + desc.instance_count);
        out->scratch = 500;
        out->update_scratch = 300;
        return true;
    }
    // Tests set this to stand for a GPU that has failed.
    uint32_t removed = 0;
    bool low = false;
    bool low_power() const override {
        return low;
    }
    uint32_t removed_reason() const override {
        return removed;
    }
    std::unique_ptr<me::backend::GpuQueue> create_queue() override;
    std::shared_ptr<me::backend::GpuFence> create_fence(uint64_t initial_value) override {
        return std::make_shared<FakeFence>(initial_value);
    }
    std::shared_ptr<me::backend::GpuBuffer> create_buffer(uint64_t size) override {
        return std::make_shared<FakeBuffer>(size);
    }
    std::shared_ptr<me::backend::GpuHeap> create_heap(uint64_t size) override {
        return std::make_shared<FakeHeap>(size);
    }
    std::shared_ptr<me::backend::GpuBuffer>
    create_placed_buffer(me::backend::GpuHeap&, uint64_t offset, uint64_t size) override;
    std::shared_ptr<me::backend::GpuTexture>
    create_placed_texture(me::backend::GpuHeap&, uint64_t offset,
                          const me::backend::TextureDesc& desc) override;
    // Four bytes a texel for every sample, enough to exercise the sizes a test needs.
    uint64_t texture_size(const me::backend::TextureDesc& desc) override {
        return uint64_t{desc.width} * desc.height * desc.array_layers * desc.sample_count * 4;
    }
    std::shared_ptr<me::backend::GpuSampler>
    create_sampler(const me::backend::SamplerDesc& desc) override;
    std::shared_ptr<me::backend::GpuDescriptorSnapshot>
    create_descriptor_snapshot(std::vector<me::backend::HeapEntry> entries) override;
    std::shared_ptr<me::backend::GpuTexture>
    create_texture(const me::backend::TextureDesc& desc) override;
    std::shared_ptr<me::backend::GpuPipeline>
    create_render_pipeline(const me::backend::RenderPipelineDesc& desc,
                           std::string* error) override;
    std::shared_ptr<me::backend::GpuPipeline>
    create_compute_pipeline(const me::backend::ComputePipelineDesc& desc,
                            std::string* error) override;
    std::unique_ptr<me::backend::GpuSwapChain>
    create_swapchain(const me::backend::SwapChainDesc& desc) override;

private:
    std::string name_;
    uint64_t registry_id_;
};

// The GPUs returned by me::backend::enumerate_devices() in the unit tests.
std::vector<std::shared_ptr<me::backend::GpuDevice>>& fake_gpus();

// What the fake backend saw, for the tests to inspect.
struct FakeLog {
    std::vector<std::shared_ptr<const me::backend::CommandStream>> executed;
    std::vector<me::backend::RenderPipelineDesc> pipelines;
    std::vector<me::backend::TextureDesc> textures;
    std::vector<uint64_t> placements; // the offsets of placed resources, in order of creation
    std::vector<me::backend::ComputePipelineDesc> compute_pipelines;
    std::vector<me::backend::SamplerDesc> samplers;
    std::vector<std::string> labels; // the names given to buffers, in order
    int validations = 0;             // times validation was asked for
    int presents = 0;
};
FakeLog& fake_log();
