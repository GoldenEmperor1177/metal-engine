// MiniEngine converts source models and textures with DirectXMesh and DirectXTex, which are not
// ported. The port loads what has been converted already and says so when something has not.

#include "pch.h"

#include "ModelH3D.h"
#include "ModelLoader.h"
#include "TextureConvert.h"
#include "glTF.h"

void CompileTextureOnDemand(const std::wstring& originalFile, uint32_t) {
    const std::wstring converted = Utility::RemoveExtension(originalFile) + L".dds";
    struct _stat64 info;
    if (_wstat64(converted.c_str(), &info) != 0) {
        Utility::Printf("texture has not been converted to DDS: %ls\n", converted.c_str());
    }
}

bool ConvertToDDS(const std::wstring& filePath, uint32_t) {
    Utility::Printf("converting textures is not supported: %ls\n", filePath.c_str());
    return false;
}

bool Renderer::BuildModel(ModelData&, const glTF::Asset&, int) {
    Utility::Print("converting glTF models is not supported\n");
    return false;
}

bool Renderer::SaveModel(const std::wstring&, const ModelData&) {
    return false;
}

// Turning an H3D model into the newer format goes through the mesh converter.
bool ModelH3D::BuildModel(Renderer::ModelData&, const std::wstring&) const {
    Utility::Print("converting H3D models is not supported\n");
    return false;
}
