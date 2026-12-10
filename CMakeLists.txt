cmake_minimum_required(VERSION 3.13)
project(shadowgun_loader LANGUAGES C CXX ASM)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 14)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Configure libjnivm before adding subdirectory
set(JNIVM_ENABLE_DEBUG ON CACHE BOOL "Enable jnivm codegen/debug" FORCE)
set(JNIVM_ENABLE_TRACE ON CACHE BOOL "Enable jnivm trace logging" FORCE)
set(JNIVM_ENABLE_GC ON CACHE BOOL "Enable jnivm local-frame GC" FORCE)
set(JNIVM_ENABLE_RETURN_NON_ZERO ON CACHE BOOL "Synthesize stub objects for missing classes" FORCE)
set(JNIVM_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
set(JNIVM_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

add_subdirectory(third_party/libjnivm EXCLUDE_FROM_ALL)

set(ARM_TARGET_FLAGS "")
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
    # Target Anbernic RG351P Cortex-A35 (ARMv7-A + NEON) in armhf hardfp ABI
    set(ARM_TARGET_FLAGS -march=armv7-a -mfpu=neon -mfloat-abi=hard)
endif()

# 1. Hidden-visibility Bionic-to-glibc ABI translation layer
set(ABI_SOURCES
    src/abi/bionic_aeabi.c
    src/abi/bionic_errno_stdio.c
    src/abi/bionic_stat_dirent.c
    src/abi/bionic_pthread.c
    src/abi/bionic_signal_setjmp.c
    src/abi/bionic_dl_unwind.c
    src/abi/bionic_net_misc.c
    src/abi/softfp_math_wrappers.c
)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
    list(APPEND ABI_SOURCES
        src/abi/bionic_aeabi_arm.S
        src/abi/bionic_setjmp_arm.S
    )
endif()

add_library(shadowgun_abi OBJECT ${ABI_SOURCES})
target_include_directories(shadowgun_abi PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_definitions(shadowgun_abi PRIVATE _LARGEFILE64_SOURCE _FILE_OFFSET_BITS=64 _GNU_SOURCE)
target_compile_options(shadowgun_abi PRIVATE
    ${ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
    -fvisibility=hidden
)

# 2. ELF32 ARM loader + M1 diagnostic JNI/NDK/EGL stubs
add_library(shadowgun_loader STATIC
    $<TARGET_OBJECTS:shadowgun_abi>
    src/loader/so_util.c
    src/loader/dynlib_table.c
    src/stubs/egl_stubs_m1.c
    src/stubs/ndk_stubs_m1.c
    src/jni/jni_softfp_hooks.cpp
    src/stubs/jni_bridge_m1.cpp
)
target_include_directories(shadowgun_loader PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/libjnivm/include
)
target_compile_options(shadowgun_loader PRIVATE
    ${ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(shadowgun_loader PUBLIC jnivm pthread dl m z)

# 3. Milestone 2 runtime: headless EGL/GLESv2, Boehm GC bridge, Android/Unity JNI surface
add_library(shadowgun_m2 STATIC
    src/stubs/egl_gles_headless_m2.c
    src/loader/gc_bridge.c
    src/jni/android_classes_m2.cpp
    src/jni/jni_bridge_m2.cpp
)
target_compile_options(shadowgun_m2 PRIVATE
    ${ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(shadowgun_m2 PUBLIC shadowgun_loader)

# 3b. Milestone 3 graphics runtime: SDL2 OpenGL ES / KMSDRM + Mesa Surfaceless GLESv2 bridge
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(SDL2 QUIET sdl2)
endif()
if(NOT SDL2_FOUND)
    find_path(SDL2_INCLUDE_DIRS NAMES SDL.h PATH_SUFFIXES SDL2)
    find_library(SDL2_LIBRARIES NAMES SDL2 SDL2-2.0)
endif()
if(NOT SDL2_INCLUDE_DIRS OR NOT SDL2_LIBRARIES)
    message(FATAL_ERROR "SDL2 development headers/library required for shadowgun_m3")
endif()

add_library(shadowgun_m3 STATIC
    src/graphics/egl_gles_m3.c
)
target_include_directories(shadowgun_m3 PRIVATE ${SDL2_INCLUDE_DIRS})
if(SDL2_LIBRARY_DIRS)
    target_link_directories(shadowgun_m3 PUBLIC ${SDL2_LIBRARY_DIRS})
endif()
target_compile_options(shadowgun_m3 PRIVATE
    ${ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(shadowgun_m3 PUBLIC shadowgun_loader ${SDL2_LIBRARIES})

# 3c. Milestone 4 audio runtime: OpenSL ES 1.0.1 -> SDL2 AUDIO_S16LSB + memory stats
add_library(shadowgun_m4 STATIC
    src/audio/opensl_sdl2_m4.c
)
target_include_directories(shadowgun_m4 PRIVATE ${SDL2_INCLUDE_DIRS})
if(SDL2_LIBRARY_DIRS)
    target_link_directories(shadowgun_m4 PUBLIC ${SDL2_LIBRARY_DIRS})
endif()
target_compile_options(shadowgun_m4 PRIVATE
    ${ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(shadowgun_m4 PUBLIC shadowgun_loader ${SDL2_LIBRARIES})

# 3d. Milestone 5 input runtime: SDL2 GameController / keyboard / touch -> Android InputEvent
add_library(shadowgun_m5 STATIC
    src/input/sdl2_input_m5.c
)
target_include_directories(shadowgun_m5 PRIVATE ${SDL2_INCLUDE_DIRS})
if(SDL2_LIBRARY_DIRS)
    target_link_directories(shadowgun_m5 PUBLIC ${SDL2_LIBRARY_DIRS})
endif()
target_compile_options(shadowgun_m5 PRIVATE
    ${ARM_TARGET_FLAGS}
    -Wall -Wextra -Wno-unused-parameter
)
target_link_libraries(shadowgun_m5 PUBLIC shadowgun_loader ${SDL2_LIBRARIES})

# 4. Main Shadowgun loader executable (M1, --m2 headless, --m3/--m4/--m5 live runtime)
add_executable(shadowgun-loader src/main.c)
target_compile_options(shadowgun-loader PRIVATE ${ARM_TARGET_FLAGS} -Wall -Wextra)
target_link_libraries(shadowgun-loader PRIVATE shadowgun_m5 shadowgun_m4 shadowgun_m3 shadowgun_m2)
if(UNIX AND NOT APPLE)
    target_link_options(shadowgun-loader PRIVATE
        -Wl,--dynamic-list=${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports.list
        -static-libstdc++
        -static-libgcc
    )
endif()

# 5. Milestone 1 & Milestone 2 unit + integration tests
enable_testing()
add_executable(m1_abi_tests tests/test_m1_abi.c)
target_compile_options(m1_abi_tests PRIVATE ${ARM_TARGET_FLAGS} -Wall -Wextra)
target_link_libraries(m1_abi_tests PRIVATE shadowgun_loader)
if(UNIX AND NOT APPLE)
    target_link_options(m1_abi_tests PRIVATE -static-libstdc++ -static-libgcc)
endif()
add_test(NAME m1_abi_tests COMMAND m1_abi_tests)

add_executable(m2_boot_tests tests/test_m2_boot.cpp)
target_compile_options(m2_boot_tests PRIVATE ${ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(m2_boot_tests PRIVATE shadowgun_m2)
if(UNIX AND NOT APPLE)
    target_link_options(m2_boot_tests PRIVATE
        -Wl,--dynamic-list=${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports.list
        -static-libstdc++
        -static-libgcc
    )
endif()
add_test(NAME m2_boot_tests COMMAND m2_boot_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(m3_boot_tests tests/test_m3_graphics.cpp)
target_compile_options(m3_boot_tests PRIVATE ${ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(m3_boot_tests PRIVATE shadowgun_m3 shadowgun_m2)
if(UNIX AND NOT APPLE)
    target_link_options(m3_boot_tests PRIVATE
        -Wl,--dynamic-list=${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports.list
        -static-libstdc++
        -static-libgcc
    )
endif()
add_test(NAME m3_boot_tests COMMAND m3_boot_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(m4_audio_tests tests/test_m4_audio.cpp)
target_compile_options(m4_audio_tests PRIVATE ${ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
target_link_libraries(m4_audio_tests PRIVATE shadowgun_m4 shadowgun_m3 shadowgun_m2)
if(UNIX AND NOT APPLE)
    target_link_options(m4_audio_tests PRIVATE
        -Wl,--dynamic-list=${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports.list
        -static-libstdc++
        -static-libgcc
    )
endif()
add_test(NAME m4_audio_tests COMMAND m4_audio_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

add_executable(m5_input_tests tests/test_m5_input.cpp)
target_compile_options(m5_input_tests PRIVATE ${ARM_TARGET_FLAGS} -Wall -Wextra -Wno-unused-parameter)
target_include_directories(m5_input_tests PRIVATE ${SDL2_INCLUDE_DIRS})
target_link_libraries(m5_input_tests PRIVATE shadowgun_m5 shadowgun_m4 shadowgun_m3 shadowgun_m2)
if(UNIX AND NOT APPLE)
    target_link_options(m5_input_tests PRIVATE
        -Wl,--dynamic-list=${CMAKE_CURRENT_SOURCE_DIR}/cmake/exports.list
        -static-libstdc++
        -static-libgcc
    )
endif()
add_test(NAME m5_input_tests COMMAND m5_input_tests WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
