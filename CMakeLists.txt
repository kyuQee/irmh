cmake_minimum_required(VERSION 3.21)
project(IRMH VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

option(IRMH_BUILD_CLI "Build the CLI-only IRMH executable (irmh-cli)" ON)
option(IRMH_BUILD_GUI "Build the GUI IRMH executable (irmh)" ON)
option(IRMH_STATIC_WINDOWS "Link MSVC runtime statically on Windows" OFF)

if(MSVC AND IRMH_STATIC_WINDOWS)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(NOT IRMH_BUILD_CLI AND NOT IRMH_BUILD_GUI)
    message(FATAL_ERROR "At least one of IRMH_BUILD_CLI or IRMH_BUILD_GUI must be enabled.")
endif()

# ==========================================
# Core Dependencies
# ==========================================

find_package(Threads REQUIRED)
find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(nlohmann_json 3.12.0 QUIET)
if(NOT nlohmann_json_FOUND)
    include(FetchContent)
    FetchContent_Declare(
            json
            URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
            DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(json)
endif()
set(IRMH_JSON_TARGET nlohmann_json::nlohmann_json)

# ==========================================
# GUI-Only Dependencies
# ==========================================

if(IRMH_BUILD_GUI)
    find_package(Slint QUIET)
    if(NOT Slint_FOUND)
        find_program(CARGO_EXECUTABLE cargo)
        if(NOT CARGO_EXECUTABLE)
            message(FATAL_ERROR "Rust/Cargo is required to build Slint. Install via https://rustup.rs and ensure ~/.cargo/bin is in PATH.")
        endif()

        include(FetchContent)
        FetchContent_Declare(
                Slint
                GIT_REPOSITORY https://github.com/slint-ui/slint.git
                GIT_TAG release/1
                GIT_SHALLOW TRUE
                SOURCE_SUBDIR api/cpp
        )
        FetchContent_MakeAvailable(Slint)
    endif()
endif()

# ==========================================
# Shared Core Library
# ==========================================

add_library(irmh_core STATIC
        src/app/application.h
        src/app/application.cpp
        src/auth/account_manager.h
        src/auth/account_manager.cpp
        src/cli/cli_handler.h
        src/cli/cli_handler.cpp
        src/config/launcher_config.h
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
        src/modpack/mod_updater.h
        src/modpack/mod_updater.cpp
        src/modpack/modrinth_client.h
        src/modpack/modrinth_client.cpp
        src/modpack/mrpack_installer.h
        src/modpack/mrpack_installer.cpp
        src/modpack/shared_instance_client.h
        src/modpack/shared_instance_client.cpp
        src/runtime/jre_provider.h
        src/runtime/mojang_jre_provider.h
        src/runtime/mojang_jre_provider.cpp
        src/storage/storage_handler.h
        src/storage/storage_handler.cpp
        src/version/version_compat.h
        src/version/version_compat.cpp
)

target_include_directories(irmh_core PUBLIC src)
target_link_libraries(irmh_core PUBLIC
        Threads::Threads
        CURL::libcurl
        OpenSSL::Crypto
        ${IRMH_JSON_TARGET}
)

if(WIN32)
    target_compile_definitions(irmh_core PUBLIC
            WIN32_LEAN_AND_MEAN
            NOMINMAX
            _CRT_SECURE_NO_WARNINGS
    )
    if(MSVC)
        target_compile_options(irmh_core PUBLIC /utf-8)
    endif()
endif()

# ==========================================
# CLI-Only Executable (no IRMH_HAS_GUI, no Slint)
# ==========================================

if(IRMH_BUILD_CLI)
    add_executable(irmh-cli src/main.cpp)
    target_link_libraries(irmh-cli PRIVATE irmh_core)
endif()

# ==========================================
# GUI Executable (IRMH_HAS_GUI + Slint)
# ==========================================

if(IRMH_BUILD_GUI)
    set(IRMH_SPLASHES_INPUT "${CMAKE_CURRENT_SOURCE_DIR}/splashes.txt")
    set(IRMH_SPLASHES_HEADER "${CMAKE_CURRENT_BINARY_DIR}/generated/generated_splashes.h")

    add_custom_command(
            OUTPUT "${IRMH_SPLASHES_HEADER}"
            COMMAND ${CMAKE_COMMAND}
                    -DINPUT=${IRMH_SPLASHES_INPUT}
                    -DOUTPUT=${IRMH_SPLASHES_HEADER}
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_splashes.cmake"
            DEPENDS "${IRMH_SPLASHES_INPUT}" "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_splashes.cmake"
            COMMENT "Generating compiled splash texts from splashes.txt"
            VERBATIM
    )

    add_executable(irmh
            src/main.cpp
            src/gui/gui_controller.h
            src/gui/gui_controller.cpp
            "${IRMH_SPLASHES_HEADER}"
    )
    slint_target_sources(irmh ui/main-window.slint)
    target_include_directories(irmh PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    target_link_libraries(irmh PRIVATE
            irmh_core
            Slint::Slint
    )
    target_compile_definitions(irmh PRIVATE IRMH_HAS_GUI)

    if(WIN32)
        target_link_libraries(irmh PRIVATE shell32)
        set_target_properties(irmh PROPERTIES WIN32_EXECUTABLE TRUE)
        if(MSVC)
            target_link_options(irmh PRIVATE /ENTRY:mainCRTStartup)
        endif()
        add_custom_command(TARGET irmh POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                $<TARGET_RUNTIME_DLLS:irmh>
                $<TARGET_FILE_DIR:irmh>
                COMMAND_EXPAND_LISTS
        )
    endif()
endif()
