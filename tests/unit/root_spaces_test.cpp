// Register spaces in a root signature: where the bindings outside space 0 go.
#include <climits>

#include "check.h"
#include "d3d12/root_signature.h"
#include "tests.h"

namespace {

me::d3d12::RootParameter table(std::vector<D3D12_DESCRIPTOR_RANGE1> ranges) {
    me::d3d12::RootParameter p{};
    p.type = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    p.visibility = D3D12_SHADER_VISIBILITY_ALL;
    p.ranges = std::move(ranges);
    return p;
}

D3D12_DESCRIPTOR_RANGE1 srv(UINT count, UINT reg, UINT space) {
    return {
        D3D12_DESCRIPTOR_RANGE_TYPE_SRV,     count, reg, space, D3D12_DESCRIPTOR_RANGE_FLAG_NONE,
        D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND};
}

} // namespace

void test_root_spaces() {
    using me::d3d12::RootSignatureModel;
    // A range with no upper bound in space 1 goes after every texture register that is taken.
    {
        RootSignatureModel model;
        model.parameters.push_back(table({srv(3, 0, 0), srv(2, 5, 2)}));
        model.parameters.push_back(table({srv(UINT_MAX, 7, 1)}));
        me::d3d12::flatten(&model);
        const auto& array = model.parameters[1].ranges[0];
        CHECK(array.RegisterSpace == 0);
        // t0 to t2 hold the first range and the bounded one of space 2 took the next two.
        CHECK(array.BaseShaderRegister == 5);
        bool found = false;
        for (const auto& move : model.moves) {
            if (move.kind == 't' && move.space == 1) {
                found = true;
                CHECK(move.first == 7);
                CHECK(move.count == UINT_MAX);
                CHECK(move.to == 5);
            }
        }
        CHECK(found);
    }
    // Alone, it starts at register 0.
    {
        RootSignatureModel model;
        model.parameters.push_back(table({srv(UINT_MAX, 0, 4)}));
        me::d3d12::flatten(&model);
        CHECK(model.parameters[0].ranges[0].RegisterSpace == 0);
        CHECK(model.parameters[0].ranges[0].BaseShaderRegister == 0);
    }
    // Only one range can have the slots that are left; the second keeps its space.
    {
        RootSignatureModel model;
        model.parameters.push_back(table({srv(UINT_MAX, 0, 1)}));
        model.parameters.push_back(table({srv(UINT_MAX, 0, 2)}));
        me::d3d12::flatten(&model);
        CHECK(model.parameters[0].ranges[0].RegisterSpace == 0);
        CHECK(model.parameters[1].ranges[0].RegisterSpace == 2);
    }
    // One with no upper bound in space 0 already has them all.
    {
        RootSignatureModel model;
        model.parameters.push_back(table({srv(UINT_MAX, 0, 0)}));
        model.parameters.push_back(table({srv(UINT_MAX, 0, 3)}));
        me::d3d12::flatten(&model);
        CHECK(model.parameters[1].ranges[0].RegisterSpace == 3);
        CHECK(model.moves.empty());
    }
}
