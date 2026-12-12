cmake_minimum_required(VERSION 3.21)
project(IRMH VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(IRMH_BUILD_CLI "Build IRMH CLI executable" ON)
option(IRMH_BUILD_GUI "Build IRMH Slint GUI executable" OFF)

# ==========================================
# Dependencies
# ==========================================

find_package(CURL REQUIRED)

find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    include(FetchContent)
    FetchContent_Declare(
            json
            URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    )
    FetchContent_MakeAvailable(json)
endif()
set(IRMH_JSON_TARGET nlohmann_json::nlohmann_json)

if(IRMH_BUILD_GUI)
    include(FetchContent)
    FetchContent_Declare(
            Slint
            GIT_REPOSITORY https://github.com/slint-ui/slint.git
            GIT_TAG release/1
            SOURCE_SUBDIR api/cpp
    )
    FetchContent_MakeAvailable(Slint)
endif()

# ==========================================
# Shared Core Library
# ==========================================

add_library(irmh_core STATIC
        src/app/application.h
        src/app/application.cpp
        src/cli/cli_handler.h
        src/cli/cli_handler.cpp
        src/config/launcher_config.h
        src/auth/account_manager.cpp
        src/config/launcher_config.cpp
        src/download/download.h
        src/download/download.cpp
        src/download/download_handler.h
        src/download/download_handler.cpp
        src/instance/instance_manager.h
        src/instance/instance_manager.cpp
        src/launch/launcher.h
        src/launch/launcher.cpp
        src/minecraft/minecraft_manager.h
        src/minecraft/minecraft_manager.cpp
        src/minecraft/mod_loader.h
        src/minecraft/mod_loader.cpp
        src/modpack/mod_compat_checker.h
        src/modpack/mod_compat_checker.cpp
    src/modpack/mod_updater.cpp
        src/modpack/modrinth_client.h
        src/modpack/modrinth_client.cpp
        src/modpack/mrpack_installer.h
        src/modpack/mrpack_installer.cpp
        src/runtime/jre_provider.h
        src/runtime/mojang_jre_provider.h
        src/runtime/mojang_jre_provider.cpp
        src/storage/storage_handler.h
        src/storage/storage_handler.cpp
        src/version/version_compat.h
        src/version/version_compat.cpp
)

target_include_directories(irmh_core PUBLIC src)
target_link_libraries(irmh_core PUBLIC CURL::libcurl ${IRMH_JSON_TARGET})

# ==========================================
# CLI Executable
# ==========================================

if(IRMH_BUILD_CLI)
    add_executable(irmh-cli src/main.cpp)
    target_link_libraries(irmh-cli PRIVATE irmh_core)
    set_target_properties(irmh-cli PROPERTIES OUTPUT_NAME "irmh")
endif()

# ==========================================
# Slint GUI Executable (when ready)
# ==========================================

if(IRMH_BUILD_GUI)
    add_executable(irmh-gui src/main_gui.cpp)
    slint_target_sources(irmh-gui ui/main-window.slint)
    target_link_libraries(irmh-gui PRIVATE irmh_core Slint::Slint)
endif()