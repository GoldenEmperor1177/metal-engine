#pragma once

#include <atomic>
#include <type_traits>

#include "core/com_util.h"
#include "core/refcount.h"
#include "d3d12/api.h"
#include "d3d12/device.h"
#include "d3d12/private_data.h"

namespace me::d3d12 {

// How many times an object has been made resident more than it has been evicted. Objects start
// resident, and are resident while the count is above zero. Apple GPUs share memory with the CPU,
// so nothing is paged out and the count has no effect on the data; it keeps MakeResident and Evict
// honest for programs that pair them.
class Residency {
public:
    virtual ~Residency() = default;
    int residency_count() const {
        return count_.load();
    }
    void make_resident() {
        ++count_;
    }
    // An eviction of an object that is not resident changes nothing.
    void evict() {
        int expected = count_.load();
        while (expected > 0 && !count_.compare_exchange_weak(expected, expected - 1)) {
        }
    }

private:
    std::atomic<int> count_{1};
};

struct NoResidency {};

// Reference counting, QueryInterface and the ID3D12Object / ID3D12DeviceChild methods shared by
// every object a device creates.
template <typename Interface>
class Child : public Interface,
              public std::conditional_t<std::is_base_of_v<ID3D12Pageable, Interface>, Residency,
                                        NoResidency> {
public:
    Child(Device* device, REFIID iid) : device_(device), iid_(iid) {
        device_->AddRef();
    }

    virtual ~Child() {
        device_->Release();
    }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override {
        if (ppvObject == nullptr) {
            return kEPointer;
        }
        if (same_iid(riid, IID_IUnknown) || same_iid(riid, IID_ID3D12Object) ||
            same_iid(riid, IID_ID3D12DeviceChild) || same_iid(riid, iid_) ||
            matches_pageable(riid) || matches_extra(riid)) {
            AddRef();
            *ppvObject = static_cast<Interface*>(this);
            return S_OK;
        }
        *ppvObject = nullptr;
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override {
        return refs_.add();
    }

    ULONG STDMETHODCALLTYPE Release() override {
        const ULONG remaining = refs_.release();
        if (remaining == 0) {
            delete this;
        }
        return remaining;
    }

    HRESULT STDMETHODCALLTYPE GetPrivateData(REFGUID guid, UINT* pDataSize, void* pData) override {
        return private_data_.get(guid, pDataSize, pData);
    }
    HRESULT STDMETHODCALLTYPE SetPrivateData(REFGUID guid, UINT DataSize,
                                             const void* pData) override {
        HRESULT result = S_OK;
        if (private_data_.set(guid, DataSize, pData, &result)) {
            on_named(private_data_.name());
        }
        return result;
    }
    HRESULT STDMETHODCALLTYPE SetPrivateDataInterface(REFGUID guid,
                                                      const IUnknown* pData) override {
        return private_data_.set_interface(guid, pData);
    }
    HRESULT STDMETHODCALLTYPE SetName(LPCWSTR Name) override {
        private_data_.set_name(Name);
        on_named(private_data_.name());
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetDevice(REFIID riid, void** ppvDevice) override {
        return device_->QueryInterface(riid, ppvDevice);
    }

    Device& device() const {
        return *device_;
    }

protected:
    // Called when the program names the object, so that the name can reach Metal's tools.
    virtual void on_named(const std::string&) {}

    // Interfaces a derived object answers to beyond its own chain, such as ID3D12CommandList.
    virtual bool matches_extra(REFIID) const {
        return false;
    }

private:
    PrivateData private_data_;

    static bool matches_pageable(REFIID riid) {
        if constexpr (std::is_base_of_v<ID3D12Pageable, Interface>) {
            return same_iid(riid, IID_ID3D12Pageable);
        } else {
            return false;
        }
    }

    RefCount refs_;
    Device* device_;
    const IID& iid_;
};

} // namespace me::d3d12
