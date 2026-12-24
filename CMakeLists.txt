cmake_minimum_required(VERSION 3.21)
project(SanAndreasPerformance VERSION 1.2 LANGUAGES C CXX RC)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "X86")
    message(FATAL_ERROR "Build with the MSVC x86 toolchain (Win32).")
endif()

set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vendor/kthook/xbyak/CMakeLists.txt" OR
   NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/vendor/kthook/ktsignal/CMakeLists.txt")
    message(FATAL_ERROR "Initialize kthook with git submodule update --init --recursive")
endif()
add_subdirectory(vendor/kthook EXCLUDE_FROM_ALL)
target_include_directories(kthook SYSTEM INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/vendor/kthook/include")

# MinHook and kthook bundle different versions of the x86 disassembler.
target_compile_definitions(hde PRIVATE hde32_disasm=kthook_hde32_disasm hde32_table=kthook_hde32_table)
set_source_files_properties(src/samp_objects.cpp src/world_assets.cpp
    PROPERTIES COMPILE_DEFINITIONS hde32_disasm=kthook_hde32_disasm)

include(FetchContent)
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(imgui
    URL https://codeload.github.com/ocornut/imgui/zip/f5befd2d29e66809cd1110a152e375a7f1981f06
    URL_HASH SHA256=e17c195c7b98a5edf5be1d034114a3920beb3c182e49384ed04ef7fab35fa702
)
FetchContent_MakeAvailable(imgui)
add_library(sap_imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx9.cpp)
target_include_directories(sap_imgui SYSTEM PUBLIC ${imgui_SOURCE_DIR})
target_compile_definitions(sap_imgui PUBLIC IMGUI_DISABLE_OBSOLETE_FUNCTIONS)
FetchContent_Declare(audio_runtime
    GIT_REPOSITORY https://github.com/sonochiwa/sa-audio-runtime.git
    GIT_TAG 482fe430b0288edd21a3c3340ed1373de088d2ae
    PATCH_COMMAND "${CMAKE_COMMAND}"
        "-DPATCH_FILE=${CMAKE_CURRENT_SOURCE_DIR}/cmake/audio-runtime-resources.patch"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/ApplyPatch.cmake"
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
add_library(SanAndreasPerformance MODULE
    src/alpha_order.cpp
    src/audio_runtime.cpp
    src/collision.cpp
    src/collision_bounds.cpp
    src/contact_preparation.cpp
    src/frame_tuning.cpp
    src/grass.cpp
    src/ped_scan.cpp
    src/menu.cpp
    src/menu_mouse.cpp
    src/performance_mode.cpp
    src/plugin.cpp
    src/prelight.cpp
    src/presentation.cpp
    src/samp_objects.cpp
    src/samp_text.cpp
    src/settings.cpp
    src/static_shadow_slots.cpp
    src/stencil_render.cpp
    src/stencil_worker.cpp
    src/world_assets.cpp
    src/world_layer.cpp
    src/world_packets/device_route.cpp
    src/world_scan.cpp
    "${CMAKE_CURRENT_BINARY_DIR}/audio_defaults.rc"
)
# atomic_ref keeps duplicate scan-mark writes well defined during world resets.
set_source_files_properties(src/world_scan.cpp PROPERTIES COMPILE_OPTIONS "/std:c++20")
set_target_properties(SanAndreasPerformance PROPERTIES PREFIX "" SUFFIX ".asi")
target_link_libraries(SanAndreasPerformance PRIVATE AudioRuntimeCore dxguid kthook sap_imgui)
add_custom_command(TARGET SanAndreasPerformance POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/THIRD_PARTY_NOTICES.txt" "$<TARGET_FILE_DIR:SanAndreasPerformance>"
)

set_source_files_properties(src/menu.cpp PROPERTIES COMPILE_OPTIONS "/utf-8")
option(SAP_PROFILE "Enable diagnostic CSV capture" OFF)
option(SAP_BENCHMARK "Build the private benchmark instrumentation" OFF)
if(SAP_BENCHMARK)
    target_sources(SanAndreasPerformance PRIVATE dev/benchmark/runtime.cpp dev/benchmark/samp_inputs.cpp
        dev/benchmark/snapshot.cpp dev/benchmark/native_tape.cpp dev/benchmark/boot_marker.cpp dev/benchmark/checkpoints.cpp
        dev/benchmark/offline_transport.cpp dev/benchmark/user_directory.cpp dev/benchmark/record_config.cpp
        dev/benchmark/game_window.cpp dev/benchmark/game_start.cpp dev/benchmark/runtime_inventory.cpp dev/benchmark/gameplay_init.cpp)
    set_source_files_properties(dev/benchmark/samp_inputs.cpp dev/benchmark/samp_input_contract_test.cpp dev/benchmark/native_tape.cpp
        dev/benchmark/offline_transport.cpp dev/benchmark/user_directory.cpp dev/benchmark/game_start.cpp dev/benchmark/gameplay_init.cpp
        PROPERTIES COMPILE_DEFINITIONS hde32_disasm=kthook_hde32_disasm)
    target_include_directories(SanAndreasPerformance PRIVATE dev/benchmark src)
    target_compile_definitions(SanAndreasPerformance PRIVATE SAP_BENCHMARK)
    target_link_libraries(SanAndreasPerformance PRIVATE ws2_32 iphlpapi)
    set_target_properties(SanAndreasPerformance PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/private"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/private")
    set(SAP_PROFILE ON)
    add_executable(sapbench_desktop_probe dev/benchmark/desktop_probe.cpp dev/benchmark/snapshot.cpp)
    target_compile_features(sapbench_desktop_probe PRIVATE cxx_std_17)
    target_compile_definitions(sapbench_desktop_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(sapbench_desktop_probe PRIVATE /W4 /permissive-)
    target_link_libraries(sapbench_desktop_probe PRIVATE user32 userenv advapi32 ole32)
    add_executable(sapbench_game_probe dev/benchmark/game_probe.cpp dev/benchmark/game_audio_mute.cpp)
    target_compile_features(sapbench_game_probe PRIVATE cxx_std_17)
    target_compile_definitions(sapbench_game_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(sapbench_game_probe PRIVATE /W4 /permissive-)
    target_link_libraries(sapbench_game_probe PRIVATE user32 userenv advapi32 ole32)
endif()
if(SAP_PROFILE)
    target_sources(SanAndreasPerformance PRIVATE src/profile.cpp src/world_packets.cpp)
    target_compile_definitions(SanAndreasPerformance PRIVATE SAP_PROFILE)
endif()

include(CTest)
if(BUILD_TESTING)
    if(SAP_BENCHMARK)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
        add_executable(benchmark_runtime_tests dev/benchmark/runtime_test.cpp dev/benchmark/runtime.cpp)
        target_include_directories(benchmark_runtime_tests PRIVATE src dev/benchmark)
        target_compile_definitions(benchmark_runtime_tests PRIVATE SAP_PROFILE SAP_BENCHMARK_TEST)
        target_compile_features(benchmark_runtime_tests PRIVATE cxx_std_17)
        target_compile_options(benchmark_runtime_tests PRIVATE /W4 /permissive-)
        add_test(NAME benchmark_runtime_tests COMMAND "${Python3_EXECUTABLE}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/dev/benchmark/test_sapbench.py"
            "$<TARGET_FILE:benchmark_runtime_tests>" "${CMAKE_CURRENT_BINARY_DIR}")
        add_executable(benchmark_samp_input_contract_tests dev/benchmark/samp_input_contract_test.cpp)
        target_compile_features(benchmark_samp_input_contract_tests PRIVATE cxx_std_17)
        target_compile_options(benchmark_samp_input_contract_tests PRIVATE /W4 /permissive-)
        target_compile_definitions(benchmark_samp_input_contract_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(benchmark_samp_input_contract_tests PRIVATE kthook)
        add_test(NAME benchmark_samp_input_contract_tests COMMAND benchmark_samp_input_contract_tests)
        add_executable(benchmark_gameplay_init_contract_tests dev/benchmark/gameplay_init_contract_test.cpp)
        target_compile_features(benchmark_gameplay_init_contract_tests PRIVATE cxx_std_17)
        target_compile_options(benchmark_gameplay_init_contract_tests PRIVATE /W4 /permissive-)
        add_test(NAME benchmark_gameplay_init_contract_tests COMMAND benchmark_gameplay_init_contract_tests)
        find_program(SAP_LUAJIT_EXECUTABLE luajit)
        if(SAP_LUAJIT_EXECUTABLE)
            add_test(NAME benchmark_semantic_tape_tests COMMAND "${Python3_EXECUTABLE}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/dev/benchmark/test_session.py" "${SAP_LUAJIT_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/dev/benchmark/lua" "${CMAKE_CURRENT_BINARY_DIR}")
        endif()
    endif()
    if(SAP_PROFILE)
        add_executable(retained_device_tests tests/retained_device_tests.cpp)
        target_include_directories(retained_device_tests PRIVATE src)
        target_link_libraries(retained_device_tests PRIVATE d3d9)
        add_test(NAME retained_device_tests COMMAND retained_device_tests)
        set_tests_properties(retained_device_tests PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    add_executable(compat_tests tests/compat_tests.cpp)
    target_include_directories(compat_tests PRIVATE src)
    add_test(NAME compat_tests COMMAND compat_tests)
    add_executable(menu_tests tests/menu_tests.cpp src/menu.cpp src/menu_mouse.cpp)
    target_include_directories(menu_tests PRIVATE src)
    target_compile_definitions(menu_tests PRIVATE SAP_MENU_TEST)
    target_compile_options(menu_tests PRIVATE /utf-8)
    target_link_libraries(menu_tests PRIVATE sap_imgui d3d9)
    add_test(NAME menu_tests COMMAND menu_tests)
    set_tests_properties(menu_tests PROPERTIES SKIP_RETURN_CODE 77)
    if(SAP_PROFILE)
        target_compile_definitions(menu_tests PRIVATE SAP_PROFILE)
        target_compile_definitions(compat_tests PRIVATE SAP_PROFILE)
    endif()
    if(SAP_PROFILE)
        add_executable(profile_tests tests/profile_tests.cpp src/profile.cpp)
        target_include_directories(profile_tests PRIVATE src)
        target_compile_definitions(profile_tests PRIVATE SAP_PROFILE)
        add_test(NAME profile_tests COMMAND profile_tests)
    endif()
    add_executable(stencil_tests tests/stencil_tests.cpp)
    target_include_directories(stencil_tests PRIVATE src)
    add_test(NAME stencil_tests COMMAND stencil_tests)
    add_executable(render_tuning_tests tests/render_tuning_tests.cpp)
    target_include_directories(render_tuning_tests PRIVATE src)
    add_test(NAME render_tuning_tests COMMAND render_tuning_tests)
    add_executable(audio_bank_tests tests/audio_bank_tests.cpp "${audio_runtime_SOURCE_DIR}/src/sound_bank.cpp")
    target_include_directories(audio_bank_tests PRIVATE "${audio_runtime_SOURCE_DIR}/src")
    add_test(NAME audio_bank_tests COMMAND audio_bank_tests)
endif()

foreach(target SanAndreasPerformance retained_device_tests compat_tests menu_tests profile_tests stencil_tests render_tuning_tests audio_bank_tests)
    if(TARGET ${target})
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(${target} PRIVATE /W4 /permissive-)
    endif()
endforeach()
