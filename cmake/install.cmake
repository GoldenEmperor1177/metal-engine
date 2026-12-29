include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(headers ${CMAKE_INSTALL_INCLUDEDIR}/metal_engine)
set(package ${CMAKE_INSTALL_LIBDIR}/cmake/MetalEngine)

# Every library the program side links, the warnings interface included because the others name it.
set_target_properties(metal_engine PROPERTIES EXPORT_NAME MetalEngine)
target_include_directories(metal_engine SYSTEM INTERFACE
  $<INSTALL_INTERFACE:${headers}>
  $<INSTALL_INTERFACE:${headers}/wsl/stubs>)
install(TARGETS metal_engine me_d3d12 me_metal me_shader me_core me_warnings me_directx_headers
                me_directx_guids me_spirv_cross me_dxil_spirv me_dxbc_spirv
        EXPORT MetalEngineTargets
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/metal_engine)
install(EXPORT MetalEngineTargets NAMESPACE MetalEngine:: DESTINATION ${package})

install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/ DESTINATION ${headers})
install(DIRECTORY ${PROJECT_SOURCE_DIR}/third_party/directx-headers/include/directx
                  ${PROJECT_SOURCE_DIR}/third_party/directx-headers/include/wsl
        DESTINATION ${headers})
install(FILES ${PROJECT_SOURCE_DIR}/LICENSE ${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/metal_engine)

file(WRITE ${PROJECT_BINARY_DIR}/MetalEngineConfig.cmake
"include(CMakeFindDependencyMacro)
find_dependency(Threads)
include(\"\${CMAKE_CURRENT_LIST_DIR}/MetalEngineTargets.cmake\")
")
write_basic_package_version_file(${PROJECT_BINARY_DIR}/MetalEngineConfigVersion.cmake
  COMPATIBILITY SameMinorVersion)
install(FILES ${PROJECT_BINARY_DIR}/MetalEngineConfig.cmake
              ${PROJECT_BINARY_DIR}/MetalEngineConfigVersion.cmake
        DESTINATION ${package})
