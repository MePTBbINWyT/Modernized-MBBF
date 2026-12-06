cmake_minimum_required(VERSION 3.21)

project(ModernizedMBBF VERSION 1.0.3 LANGUAGES CXX)

find_package(directxtk CONFIG REQUIRED)
find_package(CommonLibSSE CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)

file(GLOB_RECURSE PLUGIN_SOURCES CONFIGURE_DEPENDS "src/*.cpp" "src/*.h")
add_commonlibsse_plugin(${PROJECT_NAME} SOURCES ${PLUGIN_SOURCES})

target_compile_features(${PROJECT_NAME} PRIVATE cxx_std_23)
target_compile_definitions(${PROJECT_NAME} PRIVATE UNICODE _UNICODE NOMINMAX)
target_precompile_headers(${PROJECT_NAME} PRIVATE src/PCH.h)
target_include_directories(${PROJECT_NAME} PRIVATE "src")
target_link_libraries(${PROJECT_NAME} PRIVATE nlohmann_json::nlohmann_json)

# Фикс старого абсолютного пути openvr_api.lib из кэша vcpkg
get_target_property(CLIB_LIBS CommonLibSSE::CommonLibSSE INTERFACE_LINK_LIBRARIES)
string(REGEX REPLACE "[^;]*openvr_api\\.lib" "" CLIB_LIBS "${CLIB_LIBS}")
set_target_properties(CommonLibSSE::CommonLibSSE PROPERTIES INTERFACE_LINK_LIBRARIES "${CLIB_LIBS}")
