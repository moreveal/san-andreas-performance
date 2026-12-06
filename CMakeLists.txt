cmake_minimum_required(VERSION 3.21)
project(SanAndreasParallel LANGUAGES C CXX RC)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "X86")
    message(FATAL_ERROR "Build with the MSVC x86 toolchain (Win32).")
endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

include(FetchContent)
FetchContent_Declare(audio_runtime
    GIT_REPOSITORY https://github.com/sonochiwa/sa-audio-runtime.git
    GIT_TAG 482fe430b0288edd21a3c3340ed1373de088d2ae
)
FetchContent_MakeAvailable(audio_runtime)

# Build the core without its standalone DLL entry point or ModLoader bridge.
file(GLOB audio_runtime_sources
    "${audio_runtime_SOURCE_DIR}/src/autotest/*.cpp"
    "${audio_runtime_SOURCE_DIR}/src/backend/*.cpp"
    "${audio_runtime_SOURCE_DIR}/src/modules/*.cpp"
)
set(minhook_dir "${audio_runtime_SOURCE_DIR}/vendor/minhook")
add_library(AudioRuntimeCore STATIC
    ${audio_runtime_sources}
    "${audio_runtime_SOURCE_DIR}/src/audio_config.cpp"
    "${audio_runtime_SOURCE_DIR}/src/cheat_command.cpp"
    "${audio_runtime_SOURCE_DIR}/src/sound_bank.cpp"
    "${audio_runtime_SOURCE_DIR}/src/weapon_backend.cpp"
    "${minhook_dir}/src/buffer.c"
    "${minhook_dir}/src/hook.c"
    "${minhook_dir}/src/trampoline.c"
    "${minhook_dir}/src/hde/hde32.c"
)
# Route the embedded audio shortcut through the ASI's performance switch.
set_source_files_properties("${audio_runtime_SOURCE_DIR}/src/cheat_command.cpp"
    PROPERTIES COMPILE_DEFINITIONS "CheatCommandConsume=ConsumeEmbeddedAudioCommand")
target_include_directories(AudioRuntimeCore PUBLIC
    "${audio_runtime_SOURCE_DIR}/src"
    "${minhook_dir}/include"
)
target_compile_features(AudioRuntimeCore PRIVATE cxx_std_17)
target_compile_definitions(AudioRuntimeCore PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
target_link_libraries(AudioRuntimeCore PRIVATE dsound dxguid winmm user32)

configure_file(src/audio_defaults.rc.in audio_defaults.rc @ONLY)
add_library(SanAndreasParallel MODULE
    src/alpha_order.cpp
    src/plugin.cpp
    src/audio_runtime.cpp
    src/collision.cpp
    src/collision_bounds.cpp
    src/ped_scan.cpp
    src/performance_mode.cpp
    src/stencil_render.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/audio_defaults.rc"
)
set_target_properties(SanAndreasParallel PROPERTIES PREFIX "" SUFFIX ".asi")
target_link_libraries(SanAndreasParallel PRIVATE AudioRuntimeCore)
add_custom_command(TARGET SanAndreasParallel POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt" "$<TARGET_FILE_DIR:SanAndreasParallel>"
)

include(CTest)
if(BUILD_TESTING)
    add_executable(stencil_tests tests/stencil_tests.cpp)
    target_include_directories(stencil_tests PRIVATE src)
    add_test(NAME stencil_tests COMMAND stencil_tests)
endif()

foreach(target SanAndreasParallel stencil_tests)
    if(TARGET ${target})
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
    endif()
endforeach()
