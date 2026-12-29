#!/usr/bin/env bash
# Rebuild the DXBC (shader model 5) version of each sample's shaders, <sample>_dxbc_shaders.h, with
# the same names as the DXIL header so that one main.cpp serves both. The compiler is Microsoft's, on
# a Windows machine (windows/compile-dxbc.c built there):
#   tools/gen-dxbc-twins.sh ssh:USER@HOST:C:/path/compile-dxbc.exe [sample ...]
# or under Wine with the same program built by mingw-w64. With sample names, only those are rebuilt.
set -euo pipefail
root="$(cd "$(dirname "$0")/.." && pwd)"
cd "$root"
compiler="${1:?usage: gen-dxbc-twins.sh <compiler> [sample ...]}"
shift
only=" $* "

# sample: NAME:ENTRY:PROFILE ... (psuav has no twin: shader model 5 puts a pixel shader's UAVs after its render targets)
twins() {
    cat <<'LIST'
triangle kTriangleVS:VSMain:vs_5_0 kTrianglePS:PSMain:ps_5_0
constbuffer kConstBufferVS:VSMain:vs_5_0 kConstBufferPS:PSMain:ps_5_0
texture kTextureVS:VSMain:vs_5_0 kTexturePS:PSMain:ps_5_0
compute kComputeCS:CSMain:cs_5_0
groupshared kGroupSharedCS:CSMain:cs_5_0
atomics kAtomicsCS:CSMain:cs_5_0
uavcounter kUavCounterFill:CSFill:cs_5_0 kUavCounterDrain:CSDrain:cs_5_0
typedbuffer kTypedBufferCS:CSMain:cs_5_0
geometry kGeometryVS:VSMain:vs_5_0 kGeometryGS:GSMain:gs_5_0 kGeometryPS:PSMain:ps_5_0
tessellation kTessVS:VSMain:vs_5_0 kTessHS:HSMain:hs_5_0 kTessDS:DSMain:ds_5_0 kTessQuadHS:HSQuad:hs_5_0 kTessQuadDS:DSQuad:ds_5_0 kTessPS:PSMain:ps_5_0
arrayslices kArraySlicesCS:CSMain:cs_5_0
cubemap kCubeMapCS:CSMain:cs_5_0
depthbias kDepthBiasVS:VSMain:vs_5_0 kDepthBiasCS:CSMain:cs_5_0
depthonly kRectVS:VSMain:vs_5_0 kRectPS:PSMain:ps_5_0
highviews kHighCS:CSHigh:cs_5_0 kLowCS:CSLow:cs_5_0 kHighVS:VSMain:vs_5_0 kHighPS:PSMain:ps_5_0
indirect kIndirectArgsCS:CSArgs:cs_5_0 kIndirectWorkCS:CSWork:cs_5_0 kIndirectVS:VSMain:vs_5_0 kIndirectPS:PSMain:ps_5_0
indirectroot kRootCS:CSRoot:cs_5_0 kRootVS:VSRoot:vs_5_0 kRootPS:PSRoot:ps_5_0
msaaread kMsaaReadVS:VSMain:vs_5_0 kMsaaReadPS:PSMain:ps_5_0 kMsaaReadCS:CSMain:cs_5_0
occlusion kOcclusionVS:VSMain:vs_5_0 kOcclusionPS:PSMain:ps_5_0
samplerstate kSamplerStateVS:VSMain:vs_5_0 kSamplerStatePS:PSMain:ps_5_0
spaces kSpacesCS:CSMain:cs_5_1:Unbounded
statecheck kStateCheckVS:VSMain:vs_5_0 kStateCheckPS:PSMain:ps_5_0
swizzle kSwizzleCS:CSMain:cs_5_0
sysvalues kSysValuesVS:VSMain:vs_5_0 kSysValuesPS:PSMain:ps_5_0
textureformats kReadFloatCS:CSFloat:cs_5_0 kReadUintCS:CSUint:cs_5_0
timestamps kTimestampsSpin:CSSpin:cs_5_0
typedload kLoadFloatCS:CSFloat:cs_5_0 kLoadUintCS:CSUint:cs_5_0 kLoadSintCS:CSSint:cs_5_0 kLoadColorCS:CSColor:cs_5_0 kLoadLayersCS:CSLayers:cs_5_0 kLoadBufferCS:CSBuffer:cs_5_0
typeless kTypelessCS:CSMain:cs_5_0
uavtexture kUavTextureCS:CSMain:cs_5_0
vertexformats kFloatVS:VSFloat:vs_5_0 kUintVS:VSUint:vs_5_0 kSintVS:VSSint:vs_5_0 kPassPS:PSMain:ps_5_0
volume kVolumeCS:CSMain:cs_5_0 kVolumeVS:VSMain:vs_5_0 kVolumePS:PSMain:ps_5_0
reduction kReductionCS:CSMain:cs_5_0
streamout kStreamOutVS:VSMain:vs_5_0 kStreamOutGS:GSMain:gs_5_0 kStreamOutPS:PSMain:ps_5_0
LIST
}

failed=""
while read -r sample specs; do
    [ -n "$sample" ] || continue
    if [ "$only" != "  " ] && [[ "$only" != *" $sample "* ]]; then continue; fi
    # shellcheck disable=SC2086
    if python3 tools/compile-hlsl-dxbc.py "$compiler" "samples/$sample/$sample.hlsl" \
        "samples/$sample/${sample}_dxbc_shaders.h" $specs 2> "/tmp/gen-dxbc-$sample.log" < /dev/null; then
        echo "ok   $sample"
    else
        echo "FAIL $sample: $(grep -m1 -E 'error|E[0-9]{4}' "/tmp/gen-dxbc-$sample.log" || tail -1 "/tmp/gen-dxbc-$sample.log")"
        rm -f "samples/$sample/${sample}_dxbc_shaders.h"
        failed="$failed $sample"
    fi
done < <(twins)
[ -z "$failed" ] || echo "not built:$failed"
