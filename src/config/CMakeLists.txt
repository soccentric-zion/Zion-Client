add_library(zion_config STATIC
    client_config.cpp
    client_id.cpp
    os_release.cpp
)

target_include_directories(zion_config PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)

# Where the top-level CMakeLists installs the module list.
target_compile_definitions(zion_config PUBLIC
    ZION_MODULES_YAML="${CMAKE_INSTALL_FULL_DATADIR}/zion/modules.yaml"
)

target_link_libraries(zion_config PRIVATE
    spdlog::spdlog
    tomlplusplus::tomlplusplus
    yaml-cpp::yaml-cpp
)
