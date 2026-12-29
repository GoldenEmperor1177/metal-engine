#!/bin/bash
# Makes a patched copy of MiniEngine to build from. The original is only read.
# Usage: prepare.sh <MiniEngine folder> <output folder>
set -euo pipefail
source_dir=$1
out=$2
rm -rf "$out"
mkdir -p "$out"
cp -R "$source_dir/Core" "$source_dir/Model" "$source_dir/ModelViewer" "$out/"
cp "$source_dir/License.txt" "$out/"

# replace <file> <Perl pattern> <replacement>: fails if the pattern is not found, so that a newer
# MiniEngine cannot be built with a fix silently missing.
replace() {
    FROM=$2 TO=$3 perl -0pi -e '
        $to = $ENV{TO}; $count += s/$ENV{FROM}/$to/gs;
        END { if (!$count) { print STDERR "prepare.sh: no match for $ENV{FROM}\n"; $? = 1 } }
    ' "$out/$1"
}

# `unsigned long` is 4 bytes on Windows and 8 on macOS. MiniEngine passes the address of 4-byte
# variables as `unsigned long*`, which would overwrite their neighbours here.
find "$out" \( -name '*.cpp' -o -name '*.h' -o -name '*.inl' \) -print0 |
    xargs -0 perl -pi -e 's/\bunsigned long\b(?!\s+long)/DWORD/g'

# Microsoft's compiler lets a temporary be cast to a reference of an unrelated class.
replace Core/Math/BoundingBox.h \
    'return \(OrientedBox&\)\(xform \* obb\.m_repr\);' \
    'OrientedBox result; result.m_repr = xform * obb.m_repr; return result;'

# libc++ opens files by narrow names only.
replace Core/FileUtility.cpp 'ifstream file\( fileName,' 'ifstream file( MeNarrow(fileName.c_str()),'

# Only the in-memory texture loader is used; the file one is written against the Win32 file API.
replace Core/DDSTextureLoader.cpp 'struct handle_closer.*?(?=//-+\r?\n// Return the BPP)' ''
replace Core/DDSTextureLoader.cpp '_Use_decl_annotations_\r?\nHRESULT CreateDDSTextureFromFile\(.*' ''

# Loading saved engine settings needs fscanf_s.
replace Core/EngineTuning.cpp \
    'VariableGroup::sm_RootGroup\.LoadSettingsFromFile\(settingsFile\);' \
    'fputs("Loading settings is not supported by this port.\n", stderr);'

# These headers use a class that nothing has declared yet.
replace Core/BitonicSort.h '#pragma once' "#pragma once
class ComputeContext;"
replace Core/ParticleEffect.h '#pragma once' "#pragma once
class ComputeContext;"

replace Core/PixelBuffer.cpp 'std::ofstream OutFile\(FilePath,' \
    'std::ofstream OutFile(MeNarrow(FilePath.c_str()),'

# libc++ already has these.
replace Core/EngineTuning.cpp '__forceinline float log2\( float x \)[^\n]*\n' ''
replace Core/EngineTuning.cpp '__forceinline float exp2\( float x \)[^\n]*\n' ''

# Only calls that IDXGIFactory4 has are made through this.
replace Core/GraphicsCore.cpp 'ComPtr<IDXGIFactory6>' 'ComPtr<IDXGIFactory4>'

# There is no HDR output.
replace Core/Display.cpp '#define CONDITIONALLY_ENABLE_HDR_OUTPUT 1' \
    '#define CONDITIONALLY_ENABLE_HDR_OUTPUT 0'

# Microsoft's compiler binds a temporary to a non-const reference. The source is only read.
replace Core/TextureManager.h 'void operator= \(TextureRef& rhs\);' 'void operator= (const TextureRef& rhs);'
replace Core/TextureManager.cpp 'void TextureRef::operator= \(TextureRef& rhs\)' \
    'void TextureRef::operator= (const TextureRef& rhs)'
# With a window the port needs real frame times; the setting is private to the file.
replace Core/Display.cpp 'BoolVar s_DropRandomFrames\("Timing/Drop Random Frames", false\);\r?\n\}' \
    'BoolVar s_DropRandomFrames("Timing/Drop Random Frames", false);
}
bool g_MePortVSync = false;
void MePortMeasureFrames(bool vsync) { s_EnableVSync = false; g_MePortVSync = vsync; }'
# MiniEngine presents every frame in a window with the sync interval 1 when the port asks for it:
# its own setting also decides how long a frame is taken to last, which a screen has to measure.
replace Core/Display.cpp \
    'UINT PresentInterval = s_EnableVSync \? std::min\(4, \(int\)Round\(s_FrameTime \* 60\.0f\)\) : 0;' \
    'UINT PresentInterval = s_EnableVSync ? std::min(4, (int)Round(s_FrameTime * 60.0f)) : (g_MePortVSync ? 1 : 0);'

# The port can fly the camera, since there is no input to move it.
replace ModelViewer/ModelViewer.cpp '#include "CameraController.h"' '#include "CameraController.h"
bool MePortCamera(Math::Camera& camera);'
replace ModelViewer/ModelViewer.cpp 'm_CameraController->Update\(deltaT\);' \
    'if (!MePortCamera(m_Camera)) m_CameraController->Update(deltaT);'

replace Model/SponzaRenderer.cpp 'auto& pfnSetupGraphicsState =' 'auto pfnSetupGraphicsState ='

replace Model/ModelH3D.cpp 'std::ifstream file\(filename,' 'std::ifstream file(MeNarrow(filename.c_str()),'
replace Model/ModelH3D.cpp 'std::ofstream file\(filename,' 'std::ofstream file(MeNarrow(filename.c_str()),'

replace Model/ModelLoader.cpp 'std::ifstream\(miniFileName,' \
    'std::ifstream(MeNarrow(miniFileName.c_str()),'
replace Model/glTF.cpp 'ifstream file\(fileName,' 'ifstream file(MeNarrow(fileName.c_str()),'
replace Model/glTF.cpp 'ifstream glbFile\(filepath,' 'ifstream glbFile(MeNarrow(filepath.c_str()),'
replace Model/ParticleEffects.cpp 'ifstream\(InitJsonFile\) >>' \
    'ifstream(MeNarrow(InitJsonFile.c_str())) >>'

# TextureManager::Shutdown frees every texture while textures are still referenced from globals
# (the particle effects keep a vector of them), and those references are released at exit, which
# writes to freed memory. On Windows that is a heap corruption and an access violation at exit.
replace Core/TextureManager.cpp 'namespace TextureManager\r?\n\{' 'static bool g_TexturesFreed = false;
namespace TextureManager
{'
replace Core/TextureManager.cpp 's_TextureCache\.clear\(\);' 's_TextureCache.clear();
        g_TexturesFreed = true;'
replace Core/TextureManager.cpp 'TextureRef::~TextureRef\(\)\r?\n\{\r?\n    if \(m_ref != nullptr &&' \
    'TextureRef::~TextureRef()
{
    if (!g_TexturesFreed && m_ref != nullptr &&'

# A console program with its own main in place of wWinMain.
replace Core/GameCore.h 'int RunApplication\( IGameApp& app,[^;]*;' \
    'int RunPortApplication( IGameApp& app, int argc, char** argv );'
replace Core/GameCore.h '#define CREATE_APPLICATION.*' \
    '#define CREATE_APPLICATION( app_class ) \
    int main(int argc, char** argv) \
    { \
        app_class app; \
        return GameCore::RunPortApplication( app, argc, argv ); \
    }
'

# The performance graph asks for a depth test and names its color format as the depth format. It
# draws without a depth target, so the test is turned off.
replace Core/GraphRenderer.cpp \
    's_RenderPerfGraphPSO\.SetDepthStencilState\(Graphics::DepthStateReadOnly\);' \
    's_RenderPerfGraphPSO.SetDepthStencilState(Graphics::DepthStateDisabled);'
replace Core/GraphRenderer.cpp \
    '&g_OverlayBuffer\.GetFormat\(\), g_OverlayBuffer\.GetFormat\(\)\);' \
    '&g_OverlayBuffer.GetFormat(), DXGI_FORMAT_UNKNOWN);'

# MiniEngine places its lights with the C library's rand(), whose sequence differs from one system to
# another, so the Mac would light another scene than Windows. Both get the sequence Microsoft's C
# library makes for the same seed.
replace Model/LightManager.cpp 'srand\(12645\);' 'uint32_t mePortSeed = 12645;'
replace Model/LightManager.cpp 'auto randUint = \[\]\(\) -> uint32_t' \
    'auto randUint = [&mePortSeed]() -> uint32_t'
replace Model/LightManager.cpp 'return rand\(\);[^\r\n]*' \
    'mePortSeed = mePortSeed * 214013u + 2531011u;
        return (mePortSeed >> 16) & 0x7FFFu;'
replace Model/LightManager.cpp 'randUint\(\) \* \(1\.0f / RAND_MAX\);' 'randUint() * (1.0f / 32767.0f);'

# `wchar_t` is 2 bytes on Windows and 4 on macOS. The font file lists its characters in 2 bytes each,
# and the text renderer steps through wide strings 2 bytes at a time, so no text was drawn.
replace Core/TextRenderer.cpp 'const wchar_t\* wcharList = \(wchar_t\*\)' \
    'const uint16_t* wcharList = (uint16_t*)'
replace Core/TextRenderer.cpp '\(stride == 2 \?' '(stride == sizeof(wchar_t) ?'
replace Core/TextRenderer.cpp '\(char\*\)str\.c_str\(\), 2,' '(char*)str.c_str(), sizeof(wchar_t),'
