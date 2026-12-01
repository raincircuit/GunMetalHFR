cmake_minimum_required(VERSION 3.21)

project(GunMetalHFR VERSION 1.0.1 LANGUAGES C CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GMHFR_BUILD_HOST_TESTS "Build the host-side compatibility test (native compiler)" OFF)
# Release build: only the verified layers (core timing, camera, world, HUD interpolation).
# Everything else is compiled out. GMHFR_RELEASE_TEST adds the [test] automation to the
# release set so tools/test-all.sh can drive exactly the shipped code.
option(GMHFR_RELEASE "Build only the released feature set (OFF = development build)" ON)
option(GMHFR_RELEASE_TEST "Release feature set plus test automation" OFF)
if(GMHFR_RELEASE_TEST)
    set(GMHFR_RELEASE ON)
endif()

# Shared, platform-neutral code (config parsing + structural signature checks).
set(GMHFR_COMMON_SOURCES
    src/common/config.cpp
    src/common/compatibility.cpp
    src/common/sha256.cpp
)
if(NOT GMHFR_RELEASE)
    list(APPEND GMHFR_COMMON_SOURCES src/common/gamevars.cpp src/common/vector_upscale.cpp)
endif()

if(GMHFR_BUILD_HOST_TESTS)
    # Native build: only the signature test that reads Gunmetal.exe from disk.
    add_executable(GunMetalHFRCompatTest src/compat_test/main.cpp ${GMHFR_COMMON_SOURCES})
    target_include_directories(GunMetalHFRCompatTest PRIVATE src)
    target_compile_definitions(GunMetalHFRCompatTest PRIVATE $<$<BOOL:${GMHFR_RELEASE}>:GMHFR_RELEASE>)
    if(NOT GMHFR_RELEASE AND EXISTS ${CMAKE_SOURCE_DIR}/tools/upscale/main.cpp)
        add_executable(GunMetalHFRUpscale tools/upscale/main.cpp src/common/vector_upscale.cpp)
        target_include_directories(GunMetalHFRUpscale PRIVATE src)
    endif()
    # The GOG Gunmetal.exe to check the patch sites against (not part of this project).
    set(GMHFR_TEST_EXE "" CACHE FILEPATH "GOG Gunmetal.exe for the host compatibility test")
    if(NOT GMHFR_TEST_EXE)
        message(FATAL_ERROR "Set -DGMHFR_TEST_EXE=/path/to/Gunmetal.exe (your own GOG copy)")
    endif()
    if(GMHFR_RELEASE)
        set(GMHFR_TEST_INI ${CMAKE_SOURCE_DIR}/packaging/GunMetalHFR.ini)
    else()
        set(GMHFR_TEST_INI ${CMAKE_SOURCE_DIR}/GunMetalHFR.ini)
    endif()
    enable_testing()
    add_test(NAME compat COMMAND GunMetalHFRCompatTest ${GMHFR_TEST_EXE} ${GMHFR_TEST_INI})
    return()
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "GunMetalHFR must be built as 32-bit x86 (use cmake/mingw-i686.cmake)")
endif()

set(GMHFR_HOOK_SOURCES
    src/common/log.cpp
    src/hook/patch.cpp
    src/hook/guard.cpp
    src/hook/timeline.cpp
    src/hook/camera_interp.cpp
    src/hook/world_interp.cpp
    src/hook/hud_interp.cpp
    src/hook/trails.cpp
    src/hook/trace.cpp
    src/hook/stubs.S
    src/hook/dllmain.cpp
)
if(GMHFR_RELEASE)
    list(APPEND GMHFR_HOOK_SOURCES src/hook/release_stubs.cpp)
    if(GMHFR_RELEASE_TEST)
        list(APPEND GMHFR_HOOK_SOURCES src/hook/autotest.cpp)
    endif()
else()
    list(APPEND GMHFR_HOOK_SOURCES
        src/hook/gamevars_hook.cpp
        src/hook/autotest.cpp
        src/hook/widescreen.cpp
        src/hook/hud_scale.cpp
        src/hook/hud_textures.cpp
        src/hook/audio_limiter.cpp
        src/hook/movies.cpp
        src/hook/mouse_aim.cpp
        src/hook/effects.cpp)
endif()
add_library(GunMetalHFR SHARED ${GMHFR_COMMON_SOURCES} ${GMHFR_HOOK_SOURCES})
target_include_directories(GunMetalHFR PRIVATE src)
target_compile_definitions(GunMetalHFR PRIVATE
    WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0601
    GMHFR_VERSION="${PROJECT_VERSION}"
    $<$<BOOL:${GMHFR_RELEASE}>:GMHFR_RELEASE>
    $<$<BOOL:${GMHFR_RELEASE_TEST}>:GMHFR_RELEASE_TEST>)
target_compile_options(GunMetalHFR PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -fno-exceptions -fno-rtti -fno-strict-aliasing -msse2 -mfpmath=sse -mstackrealign>)
target_link_options(GunMetalHFR PRIVATE -static -static-libgcc -static-libstdc++ -Wl,--enable-stdcall-fixup -Wl,--no-insert-timestamp)
target_link_libraries(GunMetalHFR PRIVATE winmm ole32)  # d3d9 is used through the game's device only
set_target_properties(GunMetalHFR PROPERTIES PREFIX "" SUFFIX ".asi" OUTPUT_NAME "GunMetalHFR")

# Release folder: plugin + ini + docs + the vendored Ultimate ASI Loader (as winmm.dll).
set(GMHFR_LOADER_DIR "${CMAKE_SOURCE_DIR}/vendor/ultimate-asi-loader")
set(GMHFR_RELEASE_DIR "${CMAKE_BINARY_DIR}/release")
if(GMHFR_RELEASE)
    set(GMHFR_PACKAGE_INI "${CMAKE_SOURCE_DIR}/packaging/GunMetalHFR.ini")   # shipped keys only
else()
    set(GMHFR_PACKAGE_INI "${CMAKE_SOURCE_DIR}/GunMetalHFR.ini")
endif()
add_custom_target(GunMetalHFRPackage ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory ${GMHFR_RELEASE_DIR}
    # SOURCE_DATE_EPOCH=0: strip would otherwise stamp the current time (reproducible build)
    COMMAND ${CMAKE_COMMAND} -E env SOURCE_DATE_EPOCH=0 ${CMAKE_STRIP} --strip-debug -o ${GMHFR_RELEASE_DIR}/GunMetalHFR.asi $<TARGET_FILE:GunMetalHFR>
    COMMAND ${CMAKE_COMMAND} -E copy ${GMHFR_PACKAGE_INI} ${GMHFR_RELEASE_DIR}/GunMetalHFR.ini
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/packaging/GunMetalHFR-README.txt ${GMHFR_RELEASE_DIR}/
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_SOURCE_DIR}/LICENSE ${GMHFR_RELEASE_DIR}/GunMetalHFR-LICENSE.txt
    DEPENDS GunMetalHFR
    COMMENT "Assembling release folder")
add_custom_command(TARGET GunMetalHFRPackage POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy
            ${GMHFR_LOADER_DIR}/winmm.dll
            ${GMHFR_LOADER_DIR}/Ultimate-ASI-Loader-LICENSE.txt
            ${GMHFR_LOADER_DIR}/Ultimate-ASI-Loader-NOTICE.txt
            ${GMHFR_RELEASE_DIR}/
    COMMENT "Bundling Ultimate ASI Loader as winmm.dll")
# Release zips + manifest (dist/ in the build directory), only for the shipped build.
if(GMHFR_RELEASE AND NOT GMHFR_RELEASE_TEST)
    find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)
    add_custom_command(TARGET GunMetalHFRPackage POST_BUILD
        COMMAND Python3::Interpreter -I ${CMAKE_SOURCE_DIR}/tools/package.py
                ${GMHFR_RELEASE_DIR} ${CMAKE_BINARY_DIR}/dist ${PROJECT_VERSION}
                30063137b3393482c7f1f2a9a2a48f4adcc342bac8f82b4595416b0ce8711ad6
        COMMENT "Packaging release zips")
endif()
