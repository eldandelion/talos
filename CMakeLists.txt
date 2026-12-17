cmake_minimum_required(VERSION 3.13)
project(talos LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(TALOS_BUILD_CLI "Build the generic talos-loader CLI binary" ON)
option(TALOS_BUILD_TESTS "Build and register Talos asset-free unit tests" ON)
option(TALOS_ENABLE_JNIVM_DEBUG "Enable libjnivm debug dump hooks" OFF)

# Registered tests include CLI smoke cases even when TALOS_BUILD_TESTS=OFF.
enable_testing()

# Configure libjnivm before adding subdirectory
set(JNIVM_ENABLE_DEBUG ${TALOS_ENABLE_JNIVM_DEBUG} CACHE BOOL "Enable jnivm codegen/debug" FORCE)
option(JNIVM_ENABLE_TRACE "Enable jnivm trace logging" OFF)
set(JNIVM_ENABLE_GC ON CACHE BOOL "Enable jnivm local-frame GC" FORCE)
set(JNIVM_ENABLE_RETURN_NON_ZERO ON CACHE BOOL "Synthesize stub objects for missing classes" FORCE)
set(JNIVM_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(JNIVM_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/third_party/libjnivm EXCLUDE_FROM_ALL)

set(TALOS_ARM_TARGET_FLAGS "")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
    set(TALOS_ARM_TARGET_FLAGS -march=armv7-a -mtune=cortex-a35 -mfpu=neon-vfpv4 -mfloat-abi=hard)
endif()

set(TALOS_EXPORTS_LIST "${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports.list"
    CACHE INTERNAL "Talos dynamic symbol exports list")

# 1. Hidden-visibility Bionic-to-glibc ABI translation layer
set(TALOS_ABI_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_aeabi.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_errno_stdio.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_stat_dirent.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_pthread.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_signal_setjmp.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_dl_unwind.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_net_misc.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/softfp_math_wrappers.c
)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
    list(APPEND TALOS_ABI_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_aeabi_arm.S
        ${CMAKE_CURRENT_SOURCE_DIR}/src/abi/bionic_setjmp_arm.S
    )
endif()

add_library(talos_abi OBJECT ${TALOS_ABI_SOURCES})
target_include_directories(talos_abi PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(talos_abi PRIVATE _LARGEFILE64_SOURCE _FILE_OFFSET_BITS=64 _GNU_SOURCE)
target_compile_options(talos_abi PRIVATE
    ${TALOS_ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
    -fvisibility=hidden
)

# 2. ELF32 ARM loader + M1 diagnostic JNI/NDK/EGL stubs
add_library(talos_loader STATIC
    $<TARGET_OBJECTS:talos_abi>
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/so_util.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/dynlib_table.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/talos_zip.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/apk_inspect.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/talos_config.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/talos_strutil.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/stubs/egl_stubs_m1.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/stubs/ndk_stubs_m1.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni/jni_softfp_hooks.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/stubs/jni_bridge_m1.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni/jni_vm_common.cpp
)
target_include_directories(talos_loader PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libjnivm/include
)
target_compile_features(talos_loader PUBLIC cxx_std_17)
target_compile_options(talos_loader PRIVATE
    ${TALOS_ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(talos_loader PUBLIC jnivm pthread dl m z)

# 3. Runtime: headless EGL/GLESv2, Boehm GC bridge, Android/Unity JNI surface
add_library(talos_runtime STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/stubs/egl_gles_headless_m2.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/gc_bridge.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni/android_classes_m2.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni/java_lang_m2.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni/android_framework_m2.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/unity/android_unity_m2.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni/jni_bridge_m2.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/native_activity/native_activity_m2.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/cocos2dx/android_cocos2dx_m2.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/cocos2dx/cocos_text_m2.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/jni/talos_jni_runtime.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/talos_engine_registry.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/engines/sdl/sdl_engine_m2.cpp
)
target_include_directories(talos_runtime PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb)
target_compile_options(talos_runtime PRIVATE
    ${TALOS_ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(talos_runtime PUBLIC talos_loader talos_graphics talos_audio)

# 4. SDL2 graphics, audio, and input backends
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(SDL2 QUIET sdl2)
endif()
if(NOT SDL2_FOUND)
    find_path(SDL2_INCLUDE_DIRS NAMES SDL.h PATH_SUFFIXES SDL2)
    find_library(SDL2_LIBRARIES NAMES SDL2 SDL2-2.0)
endif()
if(NOT SDL2_INCLUDE_DIRS OR NOT SDL2_LIBRARIES)
    message(FATAL_ERROR "SDL2 development headers/library required for talos")
endif()

add_library(talos_graphics STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/graphics/egl_gles_m3.c
)
target_include_directories(talos_graphics PRIVATE ${SDL2_INCLUDE_DIRS})
if(SDL2_LIBRARY_DIRS)
    target_link_directories(talos_graphics PUBLIC ${SDL2_LIBRARY_DIRS})
endif()
target_compile_options(talos_graphics PRIVATE
    ${TALOS_ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(talos_graphics PUBLIC talos_loader ${SDL2_LIBRARIES})

add_library(talos_audio STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/audio/opensl_sdl2_m4.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/audio/m4_sound_m4.c
)
target_include_directories(talos_audio PRIVATE ${SDL2_INCLUDE_DIRS} ${CMAKE_CURRENT_SOURCE_DIR}/third_party/stb)
if(SDL2_LIBRARY_DIRS)
    target_link_directories(talos_audio PUBLIC ${SDL2_LIBRARY_DIRS})
endif()
target_compile_options(talos_audio PRIVATE
    ${TALOS_ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(talos_audio PUBLIC talos_loader ${SDL2_LIBRARIES})

add_library(talos_input STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/input/sdl2_input_m5.c
)
target_include_directories(talos_input PRIVATE ${SDL2_INCLUDE_DIRS})
if(SDL2_LIBRARY_DIRS)
    target_link_directories(talos_input PUBLIC ${SDL2_LIBRARY_DIRS})
endif()
target_compile_options(talos_input PRIVATE
    ${TALOS_ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(talos_input PUBLIC talos_loader ${SDL2_LIBRARIES})

# 5. Reusable CLI & game profile runner library + umbrella interface target
add_library(talos_app STATIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/talos_cli.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/talos_runtime.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/loader/talos_app.c
)
target_compile_options(talos_app PRIVATE
    ${TALOS_ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(talos_app PUBLIC
    talos_input
    talos_audio
    talos_graphics
    talos_runtime
)

add_library(talos_core INTERFACE)
target_link_libraries(talos_core INTERFACE talos_app)
target_compile_options(talos_core INTERFACE ${TALOS_ARM_TARGET_FLAGS})
if(UNIX AND NOT APPLE)
    target_link_options(talos_core INTERFACE
        -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
        -static-libstdc++
        -static-libgcc
    )
endif()

add_library(talos::loader ALIAS talos_loader)
add_library(talos::runtime ALIAS talos_runtime)
add_library(talos::graphics ALIAS talos_graphics)
add_library(talos::audio ALIAS talos_audio)
add_library(talos::input ALIAS talos_input)
add_library(talos::app ALIAS talos_app)
add_library(talos::core ALIAS talos_core)

# 6. Generic CLI runner executable
if(TALOS_BUILD_CLI)
    add_executable(talos-loader ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c)
    target_compile_options(talos-loader PRIVATE -Wall -Wextra)
    target_link_libraries(talos-loader PRIVATE talos::core)

    add_test(NAME talos_cli_help COMMAND talos-loader --help)
    add_test(NAME talos_cli_bad_flag COMMAND talos-loader --definitely-not-a-flag)
    set_tests_properties(talos_cli_bad_flag PROPERTIES WILL_FAIL TRUE)
endif()

# 7. Asset-free unit and synthetic integration tests
if(TALOS_BUILD_TESTS)
    add_executable(talos_abi_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_m1_abi.c)
    target_compile_options(talos_abi_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra)
    target_link_libraries(talos_abi_tests PRIVATE talos_loader)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_abi_tests PRIVATE -static-libstdc++ -static-libgcc)
    endif()
    add_test(NAME talos_abi_tests COMMAND talos_abi_tests)

    add_executable(talos_runtime_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_m2_boot.cpp)
    target_compile_options(talos_runtime_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_runtime_tests PRIVATE talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_runtime_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_runtime_tests COMMAND talos_runtime_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_graphics_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_m3_graphics.cpp)
    target_compile_options(talos_graphics_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_graphics_tests PRIVATE talos_graphics talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_graphics_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_graphics_tests COMMAND talos_graphics_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_audio_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_m4_audio.cpp)
    target_compile_options(talos_audio_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_audio_tests PRIVATE talos_audio talos_graphics talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_audio_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_audio_tests COMMAND talos_audio_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_input_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_m5_input.cpp)
    target_compile_options(talos_input_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_include_directories(talos_input_tests PRIVATE ${SDL2_INCLUDE_DIRS})
    target_link_libraries(talos_input_tests PRIVATE talos_input talos_audio talos_graphics talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_input_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_input_tests COMMAND talos_input_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_ndk_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_ndk_runtime.cpp)
    target_compile_options(talos_ndk_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_ndk_tests PRIVATE talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_ndk_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_ndk_tests COMMAND talos_ndk_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_apk_config_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_apk_config.cpp)
    target_compile_options(talos_apk_config_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_apk_config_tests PRIVATE talos_app)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_apk_config_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_apk_config_tests COMMAND talos_apk_config_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_cli_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_cli.cpp)
    target_compile_options(talos_cli_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_cli_tests PRIVATE talos_app)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_cli_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_cli_tests COMMAND talos_cli_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_runtime_prepare_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_runtime_prepare.cpp)
    target_compile_options(talos_runtime_prepare_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_runtime_prepare_tests PRIVATE talos_app)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_runtime_prepare_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_runtime_prepare_tests COMMAND talos_runtime_prepare_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_loader_lifetime_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_loader_lifetime.cpp)
    target_compile_options(talos_loader_lifetime_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_loader_lifetime_tests PRIVATE talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_loader_lifetime_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_loader_lifetime_tests COMMAND talos_loader_lifetime_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_m2_state_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_m2_state.cpp)
    target_compile_options(talos_m2_state_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_m2_state_tests PRIVATE talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_m2_state_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_m2_state_tests COMMAND talos_m2_state_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

    add_executable(talos_engine_tests ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_engine_registry.cpp)
    target_compile_options(talos_engine_tests PRIVATE ${TALOS_ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
    target_link_libraries(talos_engine_tests PRIVATE talos_runtime)
    if(UNIX AND NOT APPLE)
        target_link_options(talos_engine_tests PRIVATE
            -Wl,--dynamic-list=${TALOS_EXPORTS_LIST}
            -static-libstdc++
            -static-libgcc
        )
    endif()
    add_test(NAME talos_engine_tests COMMAND talos_engine_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
endif()
