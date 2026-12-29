add_library(me_core STATIC refcount.cpp event.cpp format.cpp log.cpp)
target_include_directories(me_core PUBLIC $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>)
target_link_libraries(me_core PUBLIC Microsoft::DirectX-Headers PRIVATE me_warnings)
