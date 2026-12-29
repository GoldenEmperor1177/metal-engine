/* Compiles one HLSL entry point to DXBC (shader model 5.x and older) with the system's compiler, to
 * be run on Windows or under Wine. Usage: compile-dxbc source.hlsl entry profile output.bin [flag ...]
 * A flag is O0, O3, Zi, Unbounded (unbounded descriptor tables), or name=value for a macro. */
#define COBJMACROS
#define WIN32_LEAN_AND_MEAN
#include <d3dcompiler.h>
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char** argv) {
    if (argc < 5) {
        fprintf(stderr, "usage: compile-dxbc source.hlsl entry profile output.bin [flag ...]\n");
        return 2;
    }
    FILE* in = fopen(argv[1], "rb");
    if (in == NULL) {
        fprintf(stderr, "cannot open %s\n", argv[1]);
        return 2;
    }
    fseek(in, 0, SEEK_END);
    long size = ftell(in);
    fseek(in, 0, SEEK_SET);
    char* text = (char*)malloc((size_t)size + 1);
    if (text == NULL || fread(text, 1, (size_t)size, in) != (size_t)size) {
        return 2;
    }
    fclose(in);
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
    D3D_SHADER_MACRO macros[32];
    int macro_count = 0;
    for (int i = 5; i < argc && macro_count < 30; ++i) {
        char* flag = argv[i];
        char* equals = strchr(flag, '=');
        if (strcmp(flag, "O0") == 0) {
            flags |= D3DCOMPILE_SKIP_OPTIMIZATION | D3DCOMPILE_OPTIMIZATION_LEVEL0;
        } else if (strcmp(flag, "O3") == 0) {
            flags |= D3DCOMPILE_OPTIMIZATION_LEVEL3;
        } else if (strcmp(flag, "Unbounded") == 0) {
            flags |= D3DCOMPILE_ENABLE_UNBOUNDED_DESCRIPTOR_TABLES;
        } else if (strcmp(flag, "Zi") == 0) {
            flags |= D3DCOMPILE_DEBUG;
        } else if (equals != NULL) {
            *equals = 0;
            macros[macro_count].Name = flag;
            macros[macro_count].Definition = equals + 1;
            ++macro_count;
        }
    }
    macros[macro_count].Name = NULL;
    macros[macro_count].Definition = NULL;
    ID3DBlob* code = NULL;
    ID3DBlob* errors = NULL;
    HRESULT result = D3DCompile(text, (SIZE_T)size, argv[1], macros, NULL, argv[2], argv[3], flags, 0,
                                &code, &errors);
    if (errors != NULL) {
        fwrite(ID3D10Blob_GetBufferPointer(errors), 1, ID3D10Blob_GetBufferSize(errors), stderr);
    }
    if (FAILED(result) || code == NULL) {
        fprintf(stderr, "compile failed: 0x%08lx\n", (unsigned long)result);
        return 1;
    }
    FILE* out = fopen(argv[4], "wb");
    if (out == NULL) {
        return 2;
    }
    fwrite(ID3D10Blob_GetBufferPointer(code), 1, ID3D10Blob_GetBufferSize(code), out);
    fclose(out);
    return 0;
}
