cmake_minimum_required(VERSION 3.25)

project(VoiceTSF LANGUAGES C CXX)

if(NOT WIN32)
    message(FATAL_ERROR "VoiceTSF must be built for Windows.")
endif()

if(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Build 32-bit host components with MSVC: static MinGW DW2 cannot preserve the cross-DLL exception boundary.")
endif()

option(VOICE_TSF_BUILD_RECOVERY_TEST "Build isolated keyboard/pipe recovery tests" OFF)
if(VOICE_TSF_BUILD_RECOVERY_TEST)
    add_library(VoiceTsfRecoveryDll SHARED src/tsf/dll_main.cpp src/tsf/display_attribute.cpp
        src/tsf/registration.cpp src/tsf/text_service.cpp)
    add_executable(VoiceTsfRecoveryTest tests/recovery.cpp src/ipc/command_pipe_server.cpp)
    foreach(target VoiceTsfRecoveryDll VoiceTsfRecoveryTest)
        target_include_directories(${target} PRIVATE src)
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN
            NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00 VOICE_TSF_ISOLATED_TEST)
        if(MSVC)
            target_link_libraries(${target} PRIVATE uuid ole32 oleaut32 advapi32 user32)
            set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        else()
            target_link_libraries(${target} PRIVATE uuid ole32 oleaut32 advapi32 user32)
            target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
            target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        endif()
    endforeach()
    if(NOT MSVC)
        target_link_options(VoiceTsfRecoveryTest PRIVATE -municode)
    endif()
    set_target_properties(VoiceTsfRecoveryDll PROPERTIES PREFIX "")
endif()

include(FetchContent)
# Older third-party CMakeLists still specify policy versions before 3.5.
if(CMAKE_VERSION VERSION_GREATER_EQUAL "4.0")
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif()

set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    nlohmann_json
    URL https://codeload.github.com/nlohmann/json/tar.gz/9cca280a4d0ccf0c08f47a99aa71d1b0e52f8d03
    URL_HASH SHA256=0dbc5e40a01ff142e7e68c03e85247a4dcede2f592d12d3677dee3664d17975a
    TLS_VERIFY ON
)
FetchContent_MakeAvailable(nlohmann_json)

set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZLIB_BUILD_SHARED OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    zlib
    URL https://codeload.github.com/madler/zlib/tar.gz/51b7f2abdade71cd9bb0e7a373ef2610ec6f9daf
    URL_HASH SHA256=d9e270d46252734aa49770fbc544125391617956266f220bd63216c834f3a522
    TLS_VERIFY ON
)
FetchContent_MakeAvailable(zlib)

# miniaudio is a single-header library. Pin the same release used by the
# upstream Metasequoia project so audio behavior stays predictable.
FetchContent_Declare(
    miniaudio
    URL https://codeload.github.com/mackron/miniaudio/tar.gz/13d161bc8d856ad61ae46b798bbeffc0f49808e8
    URL_HASH SHA256=db54fd076b7dd0a42ef216a37a41c7968318639e5ee54a4b036e73cac5723077
    TLS_VERIFY ON
)
cmake_policy(PUSH)
if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()
FetchContent_GetProperties(miniaudio)
if(NOT miniaudio_POPULATED)
    FetchContent_Populate(miniaudio)
endif()
cmake_policy(POP)

add_library(VoiceTsfTip SHARED
    src/tsf/dll_main.cpp
    src/tsf/display_attribute.cpp
    src/tsf/registration.cpp
    src/tsf/text_service.cpp
)

target_include_directories(VoiceTsfTip PRIVATE src)
target_compile_features(VoiceTsfTip PRIVATE cxx_std_17)
target_compile_definitions(VoiceTsfTip PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)
# TSF is activated through COM; GUID definitions are in uuid.lib/libuuid.
set(TSF_UUID_LIBRARY uuid)
target_link_libraries(VoiceTsfTip PRIVATE ${TSF_UUID_LIBRARY} ole32 oleaut32 advapi32 user32)

add_executable(VoiceTsfControlTool src/tsf/controller.cpp)
# Existing managed installations require this filename in the release manifest.
set_target_properties(VoiceTsfControlTool PROPERTIES OUTPUT_NAME "VoiceTsfPocCtl")
target_include_directories(VoiceTsfControlTool PRIVATE src)
target_compile_features(VoiceTsfControlTool PRIVATE cxx_std_17)
target_compile_definitions(VoiceTsfControlTool PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)
target_link_libraries(VoiceTsfControlTool PRIVATE ${TSF_UUID_LIBRARY} ole32 user32)

add_executable(VoiceTsf WIN32
    src/asr/audio_capture.cpp
    src/ipc/command_pipe_server.cpp
    src/asr/doubao_asr_client.cpp
    src/ui/listening_overlay.cpp
    src/input/pen_input.cpp
    src/ipc/core_control.cpp
    src/history/learning_store.cpp
    src/core/voice_core.cpp
    src/core/startup_integration.cpp
    src/core/voice_config.cpp
    src/core/voice_main.cpp
    src/voice_tsf.rc
    src/history/vocabulary.cpp
)
target_include_directories(VoiceTsf PRIVATE src "${miniaudio_SOURCE_DIR}")
target_compile_features(VoiceTsf PRIVATE cxx_std_17)
target_compile_definitions(VoiceTsf PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _WIN32_WINNT=0x0A00
    WINVER=0x0A00
)
target_link_libraries(VoiceTsf PRIVATE
    nlohmann_json::nlohmann_json
    zlibstatic
    winhttp
    hid
    user32
    gdi32
    shell32
    comctl32
    advapi32
    ole32
    winmm
    uuid
    avrt
    d2d1
    dwrite
    dbghelp
)
if(MSVC)
    set_property(TARGET VoiceTsfTip VoiceTsfControlTool VoiceTsf PROPERTY
        MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    )
    target_compile_options(VoiceTsfTip PRIVATE /W4 /permissive- /utf-8 /Zc:threadSafeInit-)
    target_compile_options(VoiceTsfControlTool PRIVATE /W4 /permissive- /utf-8)
    target_compile_options(VoiceTsf PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(VoiceTsfTip PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(VoiceTsfControlTool PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(VoiceTsf PRIVATE -Wall -Wextra -Wpedantic)
    # Produce portable PE files for the WSL cross-build. Only Windows system
    # DLLs remain as runtime dependencies.
    target_link_options(VoiceTsfTip PRIVATE -static -static-libgcc -static-libstdc++)
    target_link_options(VoiceTsfControlTool PRIVATE -municode -static -static-libgcc -static-libstdc++)
    target_link_options(VoiceTsf PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()

set_target_properties(VoiceTsfTip PROPERTIES
    OUTPUT_NAME "VoiceTsfCore"
    PREFIX ""
)

install(TARGETS VoiceTsfTip VoiceTsfControlTool
    RUNTIME DESTINATION .
    LIBRARY DESTINATION .
)

install(TARGETS VoiceTsf RUNTIME DESTINATION .)
install(FILES config.example.toml vocabulary.example.yaml LICENSE THIRD_PARTY_NOTICES.md DESTINATION .)
install(DIRECTORY licenses DESTINATION .)

option(VOICE_TSF_BUILD_LIFECYCLE_TEST "Build the manual idle-pipe shutdown regression test" OFF)
if(VOICE_TSF_BUILD_LIFECYCLE_TEST)
    # Requires a running Voice TSF server. Loads the specified DLL directly,
    # without changing COM registration or sending text to other applications.
    add_executable(VoiceTsfPipeLifecycleTest tests/pipe_client_lifecycle.cpp)
    target_include_directories(VoiceTsfPipeLifecycleTest PRIVATE src)
    target_compile_features(VoiceTsfPipeLifecycleTest PRIVATE cxx_std_17)
    target_compile_definitions(VoiceTsfPipeLifecycleTest PRIVATE
        UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_link_libraries(VoiceTsfPipeLifecycleTest PRIVATE ${TSF_UUID_LIBRARY} ole32 user32)
    if(MSVC)
        set_property(TARGET VoiceTsfPipeLifecycleTest PROPERTY MSVC_RUNTIME_LIBRARY
            "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(VoiceTsfPipeLifecycleTest PRIVATE /W4 /utf-8)
    else()
        target_compile_options(VoiceTsfPipeLifecycleTest PRIVATE -Wall -Wextra -Wpedantic)
        target_link_options(VoiceTsfPipeLifecycleTest PRIVATE
            -municode -static -static-libgcc -static-libstdc++)
    endif()
endif()

# The settings process has no microphone, TSF or networking implementation.
add_executable(VoiceTsfSettings WIN32
    src/ui/settings_main.cpp src/ipc/core_control.cpp src/ui/management_window.cpp
    src/history/learning_store.cpp src/core/voice_config.cpp src/history/vocabulary.cpp src/voice_tsf.rc)
add_executable(VoiceTsfWatchdog WIN32 src/install/watchdog_main.cpp)
foreach(target VoiceTsfSettings VoiceTsfWatchdog)
    target_include_directories(${target} PRIVATE src)
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    if(MSVC)
        set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        target_link_options(${target} PRIVATE -municode -static -static-libgcc -static-libstdc++)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()
target_link_libraries(VoiceTsfSettings PRIVATE nlohmann_json::nlohmann_json user32 gdi32 shell32 comctl32 advapi32)
target_link_libraries(VoiceTsfWatchdog PRIVATE user32 shell32)
install(TARGETS VoiceTsfSettings VoiceTsfWatchdog RUNTIME DESTINATION .)

option(VOICE_TSF_BUILD_UNIT_TESTS "Build isolated regression tests (no registration or microphone)" OFF)
if(VOICE_TSF_BUILD_UNIT_TESTS)
    enable_testing()
    add_executable(VoiceTsfOverlayTest tests/overlay_model_test.cpp)
    add_executable(VoiceTsfFullscreenTest tests/fullscreen_overlay.cpp src/ui/listening_overlay.cpp)
    target_link_libraries(VoiceTsfFullscreenTest PRIVATE d2d1 dwrite)
    add_executable(VoiceTsfLearningTest tests/learning_store.cpp src/history/learning_store.cpp)
    add_executable(VoiceTsfControlTest tests/core_control.cpp src/ipc/core_control.cpp)
    target_compile_definitions(VoiceTsfControlTest PRIVATE VOICE_TSF_CORE_CONTROL_TEST)
    add_executable(VoiceTsfSettingsTest tests/settings_window.cpp src/ui/management_window.cpp src/history/vocabulary.cpp)
    target_compile_definitions(VoiceTsfSettingsTest PRIVATE VOICE_TSF_MANAGEMENT_TEST)
    add_executable(VoiceTsfEditContractTest tests/tsf_edit_contract.cpp src/tsf/text_service.cpp src/tsf/display_attribute.cpp)
    target_compile_definitions(VoiceTsfEditContractTest PRIVATE VOICE_TSF_ISOLATED_TEST)
    add_executable(VoiceTsfCoreTest tests/voice_core.cpp src/input/pen_input.cpp src/core/voice_core.cpp src/core/voice_config.cpp src/history/vocabulary.cpp src/history/learning_store.cpp)
    target_compile_definitions(VoiceTsfCoreTest PRIVATE VOICE_TSF_CORE_TEST)
    target_link_libraries(VoiceTsfCoreTest PRIVATE hid)
    add_executable(VoiceTsfAsrProtocolTest tests/asr_protocol.cpp)
    add_executable(VoiceTsfVocabularyTest tests/vocabulary.cpp src/history/vocabulary.cpp)
    add_executable(VoiceTsfWatchdogFixture WIN32 src/install/watchdog_main.cpp)
    target_compile_definitions(VoiceTsfWatchdogFixture PRIVATE VOICE_TSF_WATCHDOG_TEST)
    add_executable(VoiceTsfWatchdogTest tests/watchdog.cpp)
    add_dependencies(VoiceTsfWatchdogTest VoiceTsfWatchdogFixture)
    add_executable(VoiceTsfAsrAbortTest tests/asr_winhttp_abort.cpp src/asr/doubao_asr_client.cpp)
    target_link_libraries(VoiceTsfAsrAbortTest PRIVATE winhttp ws2_32)
    add_executable(VoiceTsfPenTest tests/pen_input.cpp)
    set(voice_tests VoiceTsfPenTest VoiceTsfOverlayTest VoiceTsfFullscreenTest VoiceTsfLearningTest VoiceTsfControlTest VoiceTsfSettingsTest
        VoiceTsfEditContractTest VoiceTsfCoreTest VoiceTsfAsrProtocolTest VoiceTsfAsrAbortTest
        VoiceTsfVocabularyTest VoiceTsfWatchdogTest)
    if(MINGW)
        add_executable(VoiceTsfAsrTransportTest tests/asr_transport.cpp src/asr/doubao_asr_client.cpp)
        target_compile_definitions(VoiceTsfAsrTransportTest PRIVATE _WINHTTP_INTERNAL_)
        list(APPEND voice_tests VoiceTsfAsrTransportTest)
    endif()
    foreach(target IN LISTS voice_tests)
        target_include_directories(${target} PRIVATE src)
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
        target_link_libraries(${target} PRIVATE nlohmann_json::nlohmann_json zlibstatic user32 gdi32 shell32 comctl32 advapi32 ole32 oleaut32 ${TSF_UUID_LIBRARY})
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4 /utf-8 /UNDEBUG)
            set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
            target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
        add_test(NAME ${target} COMMAND ${target})
        set_tests_properties(${target} PROPERTIES TIMEOUT 30)
    endforeach()
    target_compile_features(VoiceTsfWatchdogFixture PRIVATE cxx_std_17)
    target_compile_definitions(VoiceTsfWatchdogFixture PRIVATE UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    target_link_libraries(VoiceTsfWatchdogFixture PRIVATE user32 shell32)
    if(MSVC)
        target_compile_options(VoiceTsfWatchdogFixture PRIVATE /W4 /utf-8)
        set_property(TARGET VoiceTsfWatchdogFixture PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        target_compile_options(VoiceTsfWatchdogFixture PRIVATE -Wall -Wextra -Wpedantic)
        target_link_options(VoiceTsfWatchdogFixture PRIVATE -municode -static -static-libgcc -static-libstdc++)
    endif()
endif()

# ABI 1 bootstrap remains stable; ordinary releases only replace versioned files.
add_library(VoiceTsfInstall STATIC src/install/install_layout.cpp)
target_include_directories(VoiceTsfInstall PUBLIC src)
target_compile_features(VoiceTsfInstall PUBLIC cxx_std_17)
target_compile_definitions(VoiceTsfInstall PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(VoiceTsfInstall PUBLIC nlohmann_json::nlohmann_json bcrypt advapi32)
add_library(VoiceTsfUpgrade STATIC src/install/upgrade_engine.cpp src/ipc/core_control.cpp)
target_link_libraries(VoiceTsfUpgrade PUBLIC VoiceTsfInstall user32 shell32)
add_library(VoiceTsfLoader SHARED src/install/tsf_loader.cpp)
add_executable(VoiceTsfLauncher WIN32 src/install/launcher_main.cpp)
add_executable(VoiceTsfUpdate src/install/updater_main.cpp)
foreach(target VoiceTsfLoader VoiceTsfLauncher VoiceTsfUpdate VoiceTsfInstall VoiceTsfUpgrade)
    target_include_directories(${target} PRIVATE src)
    target_compile_features(${target} PRIVATE cxx_std_17)
    target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
        set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
        target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
endforeach()
if(MINGW)
    target_link_options(VoiceTsfLauncher PRIVATE -municode)
    target_link_options(VoiceTsfUpdate PRIVATE -municode)
endif()
target_link_libraries(VoiceTsfLauncher PRIVATE VoiceTsfUpgrade)
target_link_libraries(VoiceTsfUpdate PRIVATE VoiceTsfUpgrade)
foreach(target VoiceTsf VoiceTsfSettings VoiceTsfWatchdog)
    target_link_libraries(${target} PRIVATE VoiceTsfInstall)
endforeach()
set_target_properties(VoiceTsfLoader PROPERTIES OUTPUT_NAME "VoiceTsf" PREFIX "" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bootstrap" LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bootstrap")
if(CMAKE_SIZEOF_VOID_P EQUAL 4)
    set_target_properties(VoiceTsfTip PROPERTIES OUTPUT_NAME "VoiceTsfCore32")
    set_target_properties(VoiceTsfLoader PROPERTIES OUTPUT_NAME "VoiceTsf32")
endif()
set_target_properties(VoiceTsfLauncher PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bootstrap")
install(TARGETS VoiceTsfLoader VoiceTsfLauncher RUNTIME DESTINATION bootstrap LIBRARY DESTINATION bootstrap)
install(TARGETS VoiceTsfUpdate RUNTIME DESTINATION .)

if(VOICE_TSF_BUILD_UNIT_TESTS)
    target_link_libraries(VoiceTsfWatchdogFixture PRIVATE VoiceTsfInstall)
    add_library(VoiceTsfUpgradeTestDll SHARED src/tsf/dll_main.cpp src/tsf/registration.cpp src/tsf/display_attribute.cpp src/tsf/text_service.cpp)
    target_compile_definitions(VoiceTsfUpgradeTestDll PRIVATE VOICE_TSF_ISOLATED_TEST)
    set_target_properties(VoiceTsfUpgradeTestDll PROPERTIES PREFIX "")
    add_executable(VoiceTsfUpgradeReconnectTest tests/upgrade_reconnect.cpp src/ipc/command_pipe_server.cpp)
    target_compile_definitions(VoiceTsfUpgradeReconnectTest PRIVATE VOICE_TSF_ISOLATED_TEST)
    add_executable(VoiceTsfLoaderTest tests/tsf_loader.cpp)
    target_compile_definitions(VoiceTsfLoaderTest PRIVATE VOICE_TSF_LOADER_ISOLATED_TEST)
    foreach(version 1 2 3)
        add_library(VoiceTsfLoaderFixture${version} SHARED tests/tsf_loader_fixture.cpp)
        target_compile_definitions(VoiceTsfLoaderFixture${version} PRIVATE VOICE_TSF_LOADER_FIXTURE_VERSION=${version})
        set_target_properties(VoiceTsfLoaderFixture${version} PROPERTIES PREFIX "")
    endforeach()
    target_compile_definitions(VoiceTsfLoaderFixture3 PRIVATE VOICE_TSF_LOADER_FIXTURE_ABI=2)
    set(upgrade_tests VoiceTsfUpgradeTestDll VoiceTsfUpgradeReconnectTest VoiceTsfLoaderTest VoiceTsfLoaderFixture1 VoiceTsfLoaderFixture2 VoiceTsfLoaderFixture3)
    foreach(target IN LISTS upgrade_tests)
        target_include_directories(${target} PRIVATE src)
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
        target_link_libraries(${target} PRIVATE ${TSF_UUID_LIBRARY} ole32 oleaut32 advapi32 user32)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4 /utf-8 /UNDEBUG)
            set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
            target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
    endforeach()
    if(MINGW)
        target_link_options(VoiceTsfLoaderTest PRIVATE -municode)
        target_link_options(VoiceTsfUpgradeReconnectTest PRIVATE -municode)
    endif()
    add_test(NAME VoiceTsfLoaderTest COMMAND VoiceTsfLoaderTest $<TARGET_FILE:VoiceTsfLoader> $<TARGET_FILE:VoiceTsfLoaderFixture1> $<TARGET_FILE:VoiceTsfLoaderFixture2> $<TARGET_FILE:VoiceTsfLoaderFixture3>)
endif()

if(VOICE_TSF_BUILD_UNIT_TESTS)
    set(legacy_fixture tests/fixtures/legacy_v2)
    add_library(VoiceTsfBaselineV2Test SHARED ${legacy_fixture}/dll_main.cpp ${legacy_fixture}/registration.cpp ${legacy_fixture}/display_attribute.cpp ${legacy_fixture}/text_service.cpp)
    target_include_directories(VoiceTsfBaselineV2Test PRIVATE ${legacy_fixture})
    target_compile_definitions(VoiceTsfBaselineV2Test PRIVATE VOICE_TSF_ISOLATED_TEST)
    set_target_properties(VoiceTsfBaselineV2Test PROPERTIES PREFIX "")
    add_executable(VoiceTsfUpgradeEngineTest tests/upgrade_engine.cpp src/install/upgrade_engine.cpp src/ipc/core_control.cpp)
    add_executable(VoiceTsfUpgradeServiceFixture WIN32 tests/upgrade_service_fixture.cpp src/ipc/core_control.cpp)
    foreach(target VoiceTsfUpgradeEngineTest VoiceTsfUpgradeServiceFixture)
        target_compile_definitions(${target} PRIVATE VOICE_TSF_CORE_CONTROL_TEST)
        target_link_libraries(${target} PRIVATE VoiceTsfInstall)
    endforeach()
    foreach(target VoiceTsfBaselineV2Test VoiceTsfUpgradeEngineTest VoiceTsfUpgradeServiceFixture)
        target_compile_features(${target} PRIVATE cxx_std_17)
        target_include_directories(${target} PRIVATE src)
        target_compile_definitions(${target} PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
        target_link_libraries(${target} PRIVATE ${TSF_UUID_LIBRARY} ole32 oleaut32 advapi32 user32 shell32)
        if(MSVC)
            target_compile_options(${target} PRIVATE /W4 /utf-8 /UNDEBUG)
            set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        else()
            target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -UNDEBUG)
            target_link_options(${target} PRIVATE -static -static-libgcc -static-libstdc++)
        endif()
    endforeach()
    if(MINGW)
        target_link_options(VoiceTsfUpgradeEngineTest PRIVATE -municode)
        target_link_options(VoiceTsfUpgradeServiceFixture PRIVATE -municode)
    endif()
    add_test(NAME VoiceTsfUpgradeReconnectTest COMMAND VoiceTsfUpgradeReconnectTest $<TARGET_FILE:VoiceTsfUpgradeTestDll> $<TARGET_FILE:VoiceTsfBaselineV2Test>)
    add_test(NAME VoiceTsfUpgradeEngineTest COMMAND VoiceTsfUpgradeEngineTest $<TARGET_FILE:VoiceTsfUpgradeServiceFixture> $<TARGET_FILE:VoiceTsfWatchdogFixture>)
    set_tests_properties(VoiceTsfLoaderTest VoiceTsfUpgradeReconnectTest PROPERTIES TIMEOUT 60)
    set_tests_properties(VoiceTsfUpgradeEngineTest PROPERTIES TIMEOUT 180)
endif()
if(VOICE_TSF_BUILD_UNIT_TESTS)
    # Named IPC fixtures are isolated from production, but shared among tests.
    set_tests_properties(VoiceTsfControlTest PROPERTIES RESOURCE_LOCK voice_control)
    set_tests_properties(VoiceTsfWatchdogTest PROPERTIES RESOURCE_LOCK voice_watchdog)
    set_tests_properties(VoiceTsfUpgradeEngineTest PROPERTIES RESOURCE_LOCK "voice_control;voice_watchdog")
    set_tests_properties(VoiceTsfUpgradeReconnectTest VoiceTsfEditContractTest PROPERTIES RESOURCE_LOCK voice_pipe)
endif()

# Durable text history and local-agent tooling. Uses Windows' system SQLite.
add_library(VoiceTsfHistoryStore STATIC src/history/history_db.cpp src/history/text_history.cpp src/core/voice_config.cpp)
target_include_directories(VoiceTsfHistoryStore PUBLIC src)
target_compile_features(VoiceTsfHistoryStore PUBLIC cxx_std_17)
target_compile_definitions(VoiceTsfHistoryStore PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(VoiceTsfHistoryStore PUBLIC nlohmann_json::nlohmann_json ole32)
add_executable(VoiceTsfHistory src/history/history_main.cpp)
target_link_libraries(VoiceTsfHistory PRIVATE VoiceTsfHistoryStore)
foreach(target VoiceTsfHistoryStore VoiceTsfHistory)
    if(MSVC)
        set_property(TARGET ${target} PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()
if(MINGW)
    target_link_options(VoiceTsfHistory PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()
foreach(target VoiceTsf VoiceTsfSettings VoiceTsfCoreTest VoiceTsfSettingsTest)
    if(TARGET ${target})
        target_link_libraries(${target} PRIVATE VoiceTsfHistoryStore)
    endif()
endforeach()
foreach(target VoiceTsf VoiceTsfTip VoiceTsfRecoveryDll VoiceTsfEditContractTest VoiceTsfUpgradeTestDll VoiceTsfCoreTest)
    if(TARGET ${target})
        target_sources(${target} PRIVATE src/ipc/observation_pipe.cpp)
    endif()
endforeach()
install(TARGETS VoiceTsfHistory RUNTIME DESTINATION .)

if(VOICE_TSF_BUILD_UNIT_TESTS)
    add_executable(VoiceTsfHistoryTest tests/text_history.cpp src/ipc/observation_pipe.cpp)
    target_compile_definitions(VoiceTsfHistoryTest PRIVATE VOICE_TSF_ISOLATED_TEST)
    target_link_libraries(VoiceTsfHistoryTest PRIVATE VoiceTsfHistoryStore)
    if(MSVC)
        target_compile_options(VoiceTsfHistoryTest PRIVATE /W4 /utf-8)
        set_property(TARGET VoiceTsfHistoryTest PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        target_link_options(VoiceTsfHistoryTest PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    add_test(NAME VoiceTsfHistoryTest COMMAND VoiceTsfHistoryTest)
    set_tests_properties(VoiceTsfHistoryTest VoiceTsfCoreTest VoiceTsfUpgradeReconnectTest VoiceTsfEditContractTest PROPERTIES RESOURCE_LOCK voice_pipe)
    set_tests_properties(VoiceTsfHistoryTest PROPERTIES TIMEOUT 30)
endif()

if(VOICE_TSF_BUILD_UNIT_TESTS)
    add_executable(VoiceTsfHostCompatTest tests/host_compat.cpp src/ipc/command_pipe_server.cpp src/ipc/observation_pipe.cpp)
    target_compile_definitions(VoiceTsfHostCompatTest PRIVATE VOICE_TSF_ISOLATED_TEST)
    target_link_libraries(VoiceTsfHostCompatTest PRIVATE VoiceTsfInstall userenv user32 ole32 oleaut32 ${TSF_UUID_LIBRARY})
    if(MSVC)
        set_property(TARGET VoiceTsfHostCompatTest PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
        target_compile_options(VoiceTsfHostCompatTest PRIVATE /W4 /utf-8)
    else()
        target_compile_options(VoiceTsfHostCompatTest PRIVATE -Wall -Wextra -Wpedantic)
        target_link_options(VoiceTsfHostCompatTest PRIVATE -municode -static -static-libgcc -static-libstdc++)
    endif()
    add_test(NAME VoiceTsfHostCompatTest COMMAND VoiceTsfHostCompatTest $<TARGET_FILE:VoiceTsfLoader> $<TARGET_FILE:VoiceTsfUpgradeTestDll>)
    set_tests_properties(VoiceTsfHostCompatTest PROPERTIES TIMEOUT 30 RESOURCE_LOCK voice_pipe)
endif()

if(VOICE_TSF_BUILD_UNIT_TESTS)
    add_executable(VoiceTsfCrossArchTest tests/cross_arch.cpp src/ipc/command_pipe_server.cpp src/ipc/observation_pipe.cpp)
    target_include_directories(VoiceTsfCrossArchTest PRIVATE src)
    target_compile_features(VoiceTsfCrossArchTest PRIVATE cxx_std_17)
    target_compile_definitions(VoiceTsfCrossArchTest PRIVATE VOICE_TSF_ISOLATED_TEST UNICODE _UNICODE NOMINMAX _WIN32_WINNT=0x0A00)
    target_link_libraries(VoiceTsfCrossArchTest PRIVATE user32 advapi32 ole32 oleaut32 ${TSF_UUID_LIBRARY})
    if(MSVC)
        target_compile_options(VoiceTsfCrossArchTest PRIVATE /W4 /utf-8)
        set_property(TARGET VoiceTsfCrossArchTest PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    else()
        target_link_options(VoiceTsfCrossArchTest PRIVATE -municode -static -static-libgcc -static-libstdc++)
    endif()
endif()

# Export exact COM/loader names; MSVC rejects adding dllexport to SDK declarations.
if(MSVC)
    foreach(target VoiceTsfLoader VoiceTsfTip VoiceTsfRecoveryDll VoiceTsfUpgradeTestDll VoiceTsfBaselineV2Test
            VoiceTsfLoaderFixture1 VoiceTsfLoaderFixture2 VoiceTsfLoaderFixture3)
        if(TARGET ${target})
            # The loader explicitly catches even misbehaving C ABI exports.
            target_compile_options(${target} PRIVATE /EHs /EHc-)
            set(exports DllGetClassObject:12 DllCanUnloadNow:0 DllUnregisterServer:0)
            if(NOT target MATCHES "^VoiceTsfLoaderFixture")
                list(APPEND exports DllRegisterServer:0)
            endif()
            if(NOT target MATCHES "^(VoiceTsfLoader|VoiceTsfBaselineV2Test)$")
                list(APPEND exports VoiceTsfGetAbiVersion:0 VoiceTsfRegisterProxy:4)
            endif()
            foreach(spec IN LISTS exports)
                string(REPLACE ":" ";" parts "${spec}")
                list(GET parts 0 symbol)
                list(GET parts 1 bytes)
                if(CMAKE_SIZEOF_VOID_P EQUAL 4)
                    target_link_options(${target} PRIVATE "/EXPORT:${symbol}=_${symbol}@${bytes}")
                else()
                    target_link_options(${target} PRIVATE "/EXPORT:${symbol}")
                endif()
            endforeach()
        endif()
    endforeach()
endif()
