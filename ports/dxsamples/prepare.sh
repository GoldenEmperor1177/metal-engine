#!/bin/bash
# Makes a patched copy of one DirectX-Graphics-Samples D3D12 sample to build from. The original is
# only read. Usage: prepare.sh <Samples/Desktop folder> <sample name> <output folder>
set -euo pipefail
src=$1/$2/src
# The HelloWorld programs share one sample folder.
[ -d "$src" ] || src=$1/D3D12HelloWorld/src/$2
out=$3
rm -rf "$out"
mkdir -p "$out"
cp "$src"/*.cpp "$src"/*.h "$src"/*.hlsl* "$src"/*.bin "$out/" 2>/dev/null || true
# Residency management is a header Microsoft keeps outside the sample.
if [ "$2" = D3D12Residency ]; then cp "$1"/../../Libraries/D3DX12Residency/d3dx12Residency.h "$out/"; fi
# Our own window and message loop (src/harness.cpp) replace Microsoft's.
rm -f "$out/Win32Application.cpp"

# replace <file> <Perl pattern> <replacement>: fails if the pattern is not found.
replace() {
    FROM=$2 TO=$3 perl -0pi -e '
        $to = $ENV{TO}; $count += s/$ENV{FROM}/$to/gs;
        END { if (!$count) { print STDERR "prepare.sh: no match for $ENV{FROM}\n"; $? = 1 } }
    ' "$out/$1"
}

# The harness saves the last presented frame, so it needs the swap chain.
for f in "$out"/*.cpp; do
    if grep -q 'swapChain.As(&m_swapChain)' "$f"; then
        perl -0pi -e 's/(ThrowIfFailed\(swapChain\.As\(&m_swapChain\)\);)/$1\n    MeRegisterSwapChain(m_swapChain.Get());/' "$f"
    fi
done

# Reading a file: the Windows file API replaced by the C library; paths are narrow on the Mac.
replace DXSampleHelper.h 'inline HRESULT ReadDataFromFile\(LPCWSTR filename, byte\*\* data, UINT\* size\)\s*\{.*?\r?\n\}\r?\n' \
    'inline HRESULT ReadDataFromFile(LPCWSTR filename, byte** data, UINT* size)
{
    return MeReadFile(filename, data, size);
}
'
replace DXSampleHelper.h 'DWORD size = GetModuleFileName\(nullptr, path, pathSize\);' \
    'DWORD size = MeModulePath(path, pathSize);'
replace DXSampleHelper.h "wcsrchr\\(path, L'\\\\\\\\'\\)" "MeLastSlash(path)"

# Include names as spelled on a case-sensitive file system.
perl -pi -e 's/<windows\.h>/<Windows.h>/; s/<D3Dcompiler\.h>/<D3DCompiler.h>/' "$out"/*.h "$out"/*.cpp

# Microsoft's compiler lets the string prefix meet a macro argument; the standard way is a join.
perl -pi -e 's/\bL#x\b/L"" #x/g' "$out"/*.h
perl -pi -e 's/\b_uuidof\(/__uuidof(/g' "$out"/*.cpp "$out"/*.h

# Say where a call failed.
replace DXSampleHelper.h 'inline void ThrowIfFailed\(HRESULT hr\)' \
    'inline void ThrowIfFailed(HRESULT hr, const char* file = __builtin_FILE(), int line = __builtin_LINE())'
replace DXSampleHelper.h 'throw HrException\(hr\);' \
    'fprintf(stderr, "%s:%d: HRESULT 0x%08X\n", file, line, static_cast<unsigned>(hr)); throw HrException(hr);'

# The samples ask Windows for a newer D3D12 runtime (the Agility SDK) that is not installed here.
perl -ni -e 'print unless /D3D12SDK(Version|Path)/' "$out"/*.cpp
# ReservedResources starts at its smallest mip; ME_MIP=n picks another, to test the standard mips.
perl -pi -e 's/m_activeMip = mipLevels - 1;/m_activeMip = getenv("ME_MIP") ? static_cast<UINT>(atoi(getenv("ME_MIP"))) : mipLevels - 1;/' "$out"/*.cpp
# There is no window to make full screen: the harness runs a hidden one.
perl -pi -e 's/Win32Application::(ToggleFullscreenWindow|SetWindowZorderToTopMost)\([^;]*\);/;/' "$out"/*.cpp
# MSVC's max macro takes an unsigned and an int, and a constant without a definition; std::max
# does not (it takes references).
perl -pi -e 's/\bmax\(height >> 3, 1\)/max<UINT>(height >> 3, 1)/; s/\bmax\(rowPitch >> 3, TexturePixelSizeInBytes\)/max<UINT>(rowPitch >> 3, UINT(TexturePixelSizeInBytes))/' "$out"/*.cpp

# rand() differs between the C libraries of Windows and macOS; a fixed sequence lets the two draw
# the same scene.
perl -pi -e 's/static_cast<float>\(rand\(\)\)\s*\/\s*RAND_MAX/MeRandom01()/g' "$out"/*.cpp
