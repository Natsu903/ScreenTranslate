cmake_minimum_required(VERSION 3.28)
project(ScreenTranslate VERSION 0.1.1 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

find_package(Boost CONFIG REQUIRED COMPONENTS json)
find_package(GTest CONFIG REQUIRED)
find_package(wil CONFIG REQUIRED)
find_package(unofficial-webview2 CONFIG REQUIRED)

option(ST_ENABLE_DEV_FALLBACKS "Allow development machine fallback paths for runtime assets" OFF)

find_package(Git QUIET)
set(ST_BUILD_GIT_COMMIT "unknown")
set(ST_BUILD_GIT_FULL_COMMIT "unknown")
set(ST_BUILD_GIT_DIRTY 0)
if(GIT_FOUND)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse --short=12 HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE ST_BUILD_GIT_COMMIT_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE ST_GIT_SHORT_RES
    )
    if(ST_GIT_SHORT_RES EQUAL 0 AND ST_BUILD_GIT_COMMIT_RAW)
        set(ST_BUILD_GIT_COMMIT "${ST_BUILD_GIT_COMMIT_RAW}")
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE ST_BUILD_GIT_FULL_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE ST_GIT_FULL_RES
    )
    if(ST_GIT_FULL_RES EQUAL 0 AND ST_BUILD_GIT_FULL_RAW)
        set(ST_BUILD_GIT_FULL_COMMIT "${ST_BUILD_GIT_FULL_RAW}")
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" status --porcelain
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        OUTPUT_VARIABLE ST_BUILD_GIT_STATUS_RAW
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE ST_GIT_STATUS_RES
    )
    if(ST_GIT_STATUS_RES EQUAL 0 AND NOT ST_BUILD_GIT_STATUS_RAW STREQUAL "")
        set(ST_BUILD_GIT_DIRTY 1)
    endif()
endif()
string(TIMESTAMP ST_BUILD_TIMESTAMP_UTC "%Y-%m-%dT%H:%M:%SZ" UTC)

function(st_apply_compile_options target_name)
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /utf-8 /W4 /WX /EHsc)
    endif()
    target_compile_definitions(${target_name} PRIVATE
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
endfunction()

function(st_apply_build_metadata target_name)
    target_compile_definitions(${target_name} PRIVATE
        ST_BUILD_GIT_COMMIT="${ST_BUILD_GIT_COMMIT}"
        ST_BUILD_GIT_FULL_COMMIT="${ST_BUILD_GIT_FULL_COMMIT}"
        ST_BUILD_GIT_DIRTY=${ST_BUILD_GIT_DIRTY}
        ST_BUILD_TIMESTAMP_UTC="${ST_BUILD_TIMESTAMP_UTC}"
    )
    if(ST_ENABLE_DEV_FALLBACKS)
        target_compile_definitions(${target_name} PRIVATE ST_DEV_FALLBACK_PATHS=1)
    else()
        target_compile_definitions(${target_name} PRIVATE
            $<$<CONFIG:Debug>:ST_DEV_FALLBACK_PATHS=1>
            $<$<NOT:$<CONFIG:Debug>>:ST_DEV_FALLBACK_PATHS=0>
        )
    endif()
endfunction()

# Pure C++20 domain library (NO windows.h)
file(GLOB_RECURSE ST_DOMAIN_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/domain/*.cpp"
)
if(ST_DOMAIN_SOURCES)
    add_library(st_domain STATIC ${ST_DOMAIN_SOURCES})
    target_include_directories(st_domain PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    st_apply_compile_options(st_domain)
else()
    add_library(st_domain INTERFACE)
    target_include_directories(st_domain INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src")
endif()

# Settings adapter (atomic temp+rename JSON store, migration, DPAPI)
file(GLOB_RECURSE ST_SETTINGS_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/settings/*.cpp"
)
if(ST_SETTINGS_SOURCES)
    add_library(st_settings STATIC ${ST_SETTINGS_SOURCES})
    target_include_directories(st_settings PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_settings PUBLIC st_domain Boost::json PRIVATE crypt32 bcrypt)
    st_apply_compile_options(st_settings)
endif()

# Leveled buffered rotating file logger
file(GLOB_RECURSE ST_LOGGING_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/logging/*.cpp"
)
if(ST_LOGGING_SOURCES)
    add_library(st_logging STATIC ${ST_LOGGING_SOURCES})
    target_include_directories(st_logging PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_logging PUBLIC st_domain)
    st_apply_compile_options(st_logging)
endif()

# Translation logic (prompts, chunking, token budget)
file(GLOB_RECURSE ST_TRANSLATION_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/translation/*.cpp"
)
if(ST_TRANSLATION_SOURCES)
    add_library(st_translation STATIC ${ST_TRANSLATION_SOURCES})
    target_include_directories(st_translation PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_translation PUBLIC st_domain Boost::json)
    st_apply_compile_options(st_translation)
endif()

# Application layer (ModelManager, TranslationCoordinator)
file(GLOB_RECURSE ST_APPLICATION_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/application/*.cpp"
)
if(ST_APPLICATION_SOURCES)
    add_library(st_application STATIC ${ST_APPLICATION_SOURCES})
    target_include_directories(st_application PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_application PUBLIC st_domain st_translation st_settings)
    st_apply_compile_options(st_application)
endif()

# Llama.cpp server adapter (created by @win-platform)
file(GLOB_RECURSE ST_LLAMA_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/llama/*.cpp"
)
if(ST_LLAMA_SOURCES)
    add_library(st_llama STATIC ${ST_LLAMA_SOURCES})
    target_include_directories(st_llama PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_llama PUBLIC st_domain Boost::json PRIVATE ws2_32)
    st_apply_compile_options(st_llama)
    st_apply_build_metadata(st_llama)
endif()

# Local OpenAI-compatible HTTP server adapter (created by @win-platform)
file(GLOB_RECURSE ST_HTTP_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/http/*.cpp"
)
if(ST_HTTP_SOURCES)
    add_library(st_http STATIC ${ST_HTTP_SOURCES})
    target_include_directories(st_http PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_http PUBLIC st_domain st_application st_settings Boost::json PRIVATE ws2_32)
    st_apply_compile_options(st_http)
endif()

# OCR IPC protocol (created by @ocr-worker, no ORT dependency)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/ocr/OcrIpcProtocol.cpp")
    add_library(st_ocr_ipc STATIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/ocr/OcrIpcProtocol.cpp"
    )
    target_include_directories(st_ocr_ipc PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_ocr_ipc PUBLIC st_domain Boost::json)
    st_apply_compile_options(st_ocr_ipc)
endif()

# OCR engine adapter (ONNX Runtime CPU, created by @ocr-worker)
file(GLOB_RECURSE ST_OCR_ENGINE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/ocr/*.cpp"
)
list(REMOVE_ITEM ST_OCR_ENGINE_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/ocr/OcrIpcProtocol.cpp"
)
if(ST_OCR_ENGINE_SOURCES)
    add_library(st_ocr_engine STATIC ${ST_OCR_ENGINE_SOURCES})
    target_include_directories(st_ocr_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/include")
        target_include_directories(st_ocr_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/include")
    endif()
    target_link_libraries(st_ocr_engine PUBLIC
        st_domain
        $<$<TARGET_EXISTS:st_ocr_ipc>:st_ocr_ipc>
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/lib/onnxruntime.lib")
        target_link_libraries(st_ocr_engine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/lib/onnxruntime.lib")
    endif()
    st_apply_compile_options(st_ocr_engine)
endif()

# Windows platform layer (created by @win-platform)
file(GLOB_RECURSE ST_PLATFORM_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/windows/*.cpp"
)
if(ST_PLATFORM_SOURCES)
    add_library(st_platform STATIC ${ST_PLATFORM_SOURCES})
    target_include_directories(st_platform PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_platform
        PUBLIC
            st_domain
            WIL::WIL
            unofficial::webview2::webview2
        PRIVATE
            dwmapi
            d3d11
            d2d1
            dcomp
            dwrite
            dxgi
            shlwapi
            shell32
            ole32
            uuid
            user32
            gdi32
            advapi32
    )
    st_apply_compile_options(st_platform)
    st_apply_build_metadata(st_platform)
endif()

# UI bridge adapter (created by @win-platform)
file(GLOB_RECURSE ST_UI_BRIDGE_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/adapters/ui_bridge/*.cpp"
)
if(ST_UI_BRIDGE_SOURCES)
    add_library(st_ui_bridge STATIC ${ST_UI_BRIDGE_SOURCES})
    target_include_directories(st_ui_bridge PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_ui_bridge PUBLIC st_domain st_settings Boost::json)
    st_apply_compile_options(st_ui_bridge)
    st_apply_build_metadata(st_ui_bridge)
endif()

# Host executable (created by @win-platform)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/host/main.cpp")
    set(ST_HOST_SOURCES
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/host/main.cpp"
    )
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/host/app.manifest")
        list(APPEND ST_HOST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/apps/host/app.manifest")
    endif()
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/host/app.rc")
        list(APPEND ST_HOST_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/apps/host/app.rc")
    endif()

    add_executable(ScreenTranslate WIN32 ${ST_HOST_SOURCES})
    target_include_directories(ScreenTranslate PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(ScreenTranslate PRIVATE
        st_domain
        st_logging
        st_settings
        st_platform
        st_ui_bridge
        $<$<TARGET_EXISTS:st_translation>:st_translation>
        $<$<TARGET_EXISTS:st_application>:st_application>
        $<$<TARGET_EXISTS:st_llama>:st_llama>
        $<$<TARGET_EXISTS:st_http>:st_http>
        $<$<TARGET_EXISTS:st_ocr_ipc>:st_ocr_ipc>
        delayimp.lib
    )
    target_link_options(ScreenTranslate PRIVATE
        /DELAYLOAD:d3d11.dll
        /DELAYLOAD:d2d1.dll
        /DELAYLOAD:dcomp.dll
        /DELAYLOAD:dwrite.dll
    )
    st_apply_compile_options(ScreenTranslate)
    st_apply_build_metadata(ScreenTranslate)

    install(TARGETS ScreenTranslate RUNTIME DESTINATION .)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ui/web/dist/.vite/manifest.json")
        install(DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/ui/web/dist/"
            DESTINATION ui/web
        )
    endif()
endif()

# OCR worker executable (created by @ocr-worker)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/apps/ocr_worker/main.cpp")
    add_executable(OcrWorker "${CMAKE_CURRENT_SOURCE_DIR}/apps/ocr_worker/main.cpp")
    target_include_directories(OcrWorker PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/include")
        target_include_directories(OcrWorker PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/include")
    endif()
    target_link_libraries(OcrWorker PRIVATE
        st_domain
        st_logging
        Boost::json
        $<$<TARGET_EXISTS:st_ocr_ipc>:st_ocr_ipc>
        $<$<TARGET_EXISTS:st_ocr_engine>:st_ocr_engine>
    )
    st_apply_compile_options(OcrWorker)

    install(TARGETS OcrWorker RUNTIME DESTINATION runtime/ocr)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/bin/onnxruntime.dll")
        install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/bin/onnxruntime.dll"
            DESTINATION runtime/ocr
        )
    endif()
endif()

# Unit tests
file(GLOB_RECURSE ST_UNIT_TEST_SOURCES CONFIGURE_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/unit/*.cpp"
)
if(ST_UNIT_TEST_SOURCES)
    add_executable(st_unit_tests ${ST_UNIT_TEST_SOURCES})
    target_include_directories(st_unit_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_link_libraries(st_unit_tests PRIVATE
        st_domain
        st_logging
        st_settings
        $<$<TARGET_EXISTS:st_ui_bridge>:st_ui_bridge>
        $<$<TARGET_EXISTS:st_translation>:st_translation>
        $<$<TARGET_EXISTS:st_application>:st_application>
        $<$<TARGET_EXISTS:st_http>:st_http>
        $<$<TARGET_EXISTS:st_llama>:st_llama>
        $<$<TARGET_EXISTS:st_ocr_ipc>:st_ocr_ipc>
        ws2_32
        GTest::gtest_main
    )
    target_compile_definitions(st_unit_tests PRIVATE
        ST_FIXTURES_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures"
        ST_CONTRACTS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/contracts"
    )
    st_apply_compile_options(st_unit_tests)

    add_test(NAME st_unit_tests COMMAND st_unit_tests)
endif()
