# MiniEngine's ModelViewer, built from a patched copy of a MiniEngine checkout. See README.md.

if(NOT ME_DIRECTXMATH_DIR OR NOT ME_MINIENGINE_SHADERS)
  message(FATAL_ERROR "ME_MINIENGINE_DIR also needs ME_DIRECTXMATH_DIR and ME_MINIENGINE_SHADERS")
endif()

set(prepared ${PROJECT_BINARY_DIR}/miniengine-source)
execute_process(
  COMMAND bash ${CMAKE_CURRENT_SOURCE_DIR}/prepare.sh ${ME_MINIENGINE_DIR} ${prepared}
  COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
  ${CMAKE_CURRENT_SOURCE_DIR}/prepare.sh)

file(GLOB engine_sources
  ${prepared}/Core/*.cpp ${prepared}/Core/Math/*.cpp ${prepared}/Core/Util/*.cpp
  ${prepared}/Model/*.cpp ${prepared}/ModelViewer/*.cpp)
# Replaced by the files in src/, or needing libraries that are not ported.
list(FILTER engine_sources EXCLUDE REGEX
  "/(GameCore|Input|GameInput|TextureConvert|MeshConvert|ModelConvert|BuildH3D)\\.cpp$")

# Apart from the viewer, whose Windows-flavoured settings AppKit's headers do not take.
add_library(me_port_window STATIC src/PortWindow.mm)
target_compile_options(me_port_window PRIVATE -fobjc-arc)
target_link_libraries(me_port_window PRIVATE me_warnings "-framework AppKit")

add_executable(modelviewer
  ${engine_sources} src/GameCore.cpp src/Input.cpp src/Converters.cpp)
set_target_properties(modelviewer PROPERTIES CXX_STANDARD 14)
target_include_directories(modelviewer PRIVATE
  compat ${prepared}/Core ${prepared}/Model ${ME_MINIENGINE_SHADERS})
target_include_directories(modelviewer SYSTEM PRIVATE ${ME_DIRECTXMATH_DIR})
target_compile_definitions(modelviewer PRIVATE UNICODE _UNICODE _GAMING_DESKTOP _M_ARM64=1)
# Someone else's code: warnings are left off.
target_compile_options(modelviewer PRIVATE -fms-extensions -fno-autolink -w -Wno-address-of-temporary
  # DirectXMath uses size_t without including it.
  "SHELL:-include stddef.h")
target_link_libraries(modelviewer PRIVATE me_d3d12 me_metal me_port_window)

add_executable(shadercheck shadercheck.mm)
target_link_libraries(shadercheck PRIVATE me_shader me_warnings "-framework Metal"
  "-framework Foundation")
target_compile_options(shadercheck PRIVATE -fobjc-arc)
