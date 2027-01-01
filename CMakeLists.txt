cmake_minimum_required(VERSION 3.16)
# Versionen står bara här. Programmet, .exe-filens egenskaper och zip-filens namn hämtar den härifrån,
# och paketeringen stannar om website/info.json har en annan version.
project(WLCue VERSION 0.11.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(POLICY CMP0169)
    cmake_policy(SET CMP0169 OLD)
endif()
if(POLICY CMP0135)
    cmake_policy(SET CMP0135 NEW)
endif()

if(MSVC)
    add_compile_options(/O2 /arch:AVX2 /utf-8)
elseif(WIN32)
    # x86-64-v3 = AVX2, samma krav som WLC Player.
    add_compile_options(-O2 -march=x86-64-v3)
    add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _USE_MATH_DEFINES UNICODE _UNICODE)
else()
    add_compile_options(-O2)
endif()

include(FetchContent)

# Codec-koden: samma som WLC Player och WLC Batch Transcoder, från det öppna källkodsrepot.
# Låst till en viss version så att bygget alltid blir likadant. Byt WLCUE_CODEC_TAG för att uppdatera.
set(WLCUE_CODEC_TAG "6afa24aaa8cb7717e5aaa7e4124782d05e7bf104" CACHE STRING "Version av widelane-codec-source")
set(WLCUE_CODEC_DIR "" CACHE PATH "Lokal kopia av codec-koden i stället för att hämta den")
if(WLCUE_CODEC_DIR)
    set(codec_SOURCE_DIR "${WLCUE_CODEC_DIR}")
else()
    FetchContent_Declare(codec
        GIT_REPOSITORY https://github.com/babyrave95-byte/widelane-codec-source.git
        GIT_TAG        ${WLCUE_CODEC_TAG})
    FetchContent_GetProperties(codec)
    if(NOT codec_POPULATED)
        FetchContent_Populate(codec)
    endif()
endif()

FetchContent_Declare(lz4
    GIT_REPOSITORY https://github.com/lz4/lz4.git
    GIT_TAG        v1.10.0
    SOURCE_SUBDIR  build/cmake)
set(LZ4_BUILD_CLI OFF CACHE BOOL "" FORCE)
set(LZ4_BUILD_LEGACY_LZ4C OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(lz4)

FetchContent_Declare(bc7enc
    GIT_REPOSITORY https://github.com/richgel999/bc7enc_rdo.git
    GIT_TAG        b9438627eef73a1157e84201b6fa6eb2ffd6d9f0)
FetchContent_GetProperties(bc7enc)
if(NOT bc7enc_POPULATED)
    FetchContent_Populate(bc7enc)
endif()

set(IMGUI_DIR "${CMAKE_BINARY_DIR}/_deps/imgui-src")
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG        v1.91.5
    SOURCE_DIR     "${IMGUI_DIR}")
FetchContent_GetProperties(imgui)
if(NOT imgui_POPULATED)
    FetchContent_Populate(imgui)
endif()

FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.11.3/json.tar.xz
    URL_HASH SHA256=d6c65aca6b1ed68e7a182f4757257b107ae403032760ed6ef121c9d55e81757d)
FetchContent_GetProperties(json)
if(NOT json_POPULATED)
    FetchContent_Populate(json)
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET libavformat libavcodec libswscale libswresample libavutil)
pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)

# Konverteringen till WLC1 använder nyheter i swscale. Ubuntu 24.04 har för gammal FFmpeg, se docs/projektanteckningar.md.
if(FFMPEG_libswscale_VERSION VERSION_LESS 9)
    message(FATAL_ERROR "FFmpeg 8 or later is needed (libswscale 9, found ${FFMPEG_libswscale_VERSION})")
endif()

# Codec-biblioteket: avkodningen, som används vid uppspelning.
add_library(wlcue-codec STATIC
    ${codec_SOURCE_DIR}/src/wlc1.cpp
    ${codec_SOURCE_DIR}/src/notchlc.cpp
    ${codec_SOURCE_DIR}/src/wlc_color.cpp
    ${codec_SOURCE_DIR}/src/wlc_codec.cpp
    ${codec_SOURCE_DIR}/wlc2_core_work/src/wlc2_format.cpp
    ${codec_SOURCE_DIR}/wlc2_core_work/src/wlc2_stream.cpp
    ${codec_SOURCE_DIR}/wlc2_core_work/src/wlc2_predict.cpp
    ${bc7enc_SOURCE_DIR}/bc7decomp.cpp)
target_include_directories(wlcue-codec PUBLIC
    ${codec_SOURCE_DIR}/include
    ${codec_SOURCE_DIR}/wlc2_core_work/include
    ${bc7enc_SOURCE_DIR})
target_compile_definitions(wlcue-codec PUBLIC WLC2_ENABLE_LZ4)
target_link_libraries(wlcue-codec PUBLIC lz4_static Threads::Threads PkgConfig::FFMPEG)

# Konverteringen: samma motor som WLC Batch Transcoder.
add_library(wlcue-transcode STATIC
    ${codec_SOURCE_DIR}/src/wlc_transcode.cpp
    ${codec_SOURCE_DIR}/src/wlc_hap.cpp
    ${bc7enc_SOURCE_DIR}/rgbcx.cpp)
target_link_libraries(wlcue-transcode PUBLIC wlcue-codec)

# Själva programmet
add_executable(wlcue
    src/main.cpp
    src/app.cpp
    src/crash_log.cpp
    src/triggers.cpp
    src/media/video_source.cpp
    src/media/unpack.cpp
    src/media/audio_source.cpp
    src/media/cleanup.cpp
    src/media/probe.cpp
    src/audio/mixer.cpp
    src/io/ndi.cpp
    src/io/decklink.cpp
    src/render/gpu.cpp
    src/render/mapped_memory.cpp
    src/render/cards.cpp
    src/render/text_raster.cpp
    src/render/outputs.cpp
    src/render/window_present.cpp
    src/show/cue.cpp
    src/show/workspace.cpp
    src/show/mapping.cpp
    src/show/engine.cpp
    src/show/slideshow.cpp
    src/ui/ui.cpp
    src/ui/clip_view.cpp
    src/ui/mapping_window.cpp
    src/ui/theme.cpp
    src/ui/logo.cpp
    src/ui/dialogs.cpp
    src/perf/perf_monitor.cpp
    src/perf/capacity.cpp
    src/control/control_server.cpp
    src/control/remote.cpp
    src/control/midi.cpp
    src/control/countdown.cpp
    src/convert/converter.cpp
    src/convert/process.cpp
    src/convert/worker.cpp
    src/sync/files.cpp
    src/sync/group.cpp
    src/sync/link.cpp src/sync/changes.cpp
    src/ui/computers_window.cpp
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
    ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp)
target_include_directories(wlcue PRIVATE
    src
    third_party/ndi
    third_party/decklink
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
    ${json_SOURCE_DIR}/include)
target_link_libraries(wlcue PRIVATE wlcue-codec wlcue-transcode PkgConfig::FFMPEG PkgConfig::SDL2)
target_compile_definitions(wlcue PRIVATE WLCUE_VERSION="${PROJECT_VERSION}")

set_target_properties(wlcue PROPERTIES
    OUTPUT_NAME "WL Cue"
    WIN32_EXECUTABLE TRUE)

if(WIN32)
    enable_language(RC)
    configure_file(resources/windows/wlcue.rc.in "${CMAKE_BINARY_DIR}/wlcue.rc" @ONLY)
    target_sources(wlcue PRIVATE "${CMAKE_BINARY_DIR}/wlcue.rc")
    target_link_libraries(wlcue PRIVATE opengl32 ole32 oleaut32 uuid shell32 comdlg32 pdh psapi dxgi d3d11 winmm ws2_32)
    if(TARGET SDL2::SDL2main)
        target_link_libraries(wlcue PRIVATE SDL2::SDL2main)
    endif()
elseif(APPLE)
    enable_language(OBJCXX)
    target_sources(wlcue PRIVATE src/platform/mac.mm resources/mac/wlcue.icns resources/wlcue-logo.png)
    set_source_files_properties(src/platform/mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
    set_source_files_properties(resources/mac/wlcue.icns resources/wlcue-logo.png PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(wlcue PROPERTIES MACOSX_BUNDLE TRUE MACOSX_BUNDLE_INFO_PLIST "${CMAKE_SOURCE_DIR}/resources/mac/Info.plist.in")
    target_link_libraries(wlcue PRIVATE "-framework OpenGL" "-framework AppKit" "-framework UniformTypeIdentifiers" "-framework CoreMIDI"
        "-framework CoreFoundation" "-framework IOKit")
else()
    target_link_libraries(wlcue PRIVATE GL ${CMAKE_DL_LIBS})
    set_target_properties(wlcue PROPERTIES ENABLE_EXPORTS TRUE) # namn på funktionerna i loggen efter en krasch
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_sources(wlcue PRIVATE third_party/decklink/linux/DeckLinkAPIDispatch.cpp)
    endif()
endif()

if(NOT APPLE)   # på Mac ligger loggan i programmets Resources
    add_custom_command(TARGET wlcue POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_SOURCE_DIR}/resources/wlcue-logo.png" "$<TARGET_FILE_DIR:wlcue>/wlcue-logo.png")
endif()

# Test av visningsmodellen (cuer, sparning, GO-logik) utan grafik och ljudkort.
add_executable(wlcue-model-test
    tests/model_test.cpp
    src/control/midi.cpp
    src/show/cue.cpp
    src/show/mapping.cpp
    src/show/slideshow.cpp
    src/show/workspace.cpp)
target_include_directories(wlcue-model-test PRIVATE src ${json_SOURCE_DIR}/include)
enable_testing()
add_test(NAME wlcue-model-test COMMAND wlcue-model-test)

# Test av loggen: programmet kraschar på sex sätt och läser vad som står i loggen nästa gång.
add_executable(wlcue-crash-log-test tests/crash_log_test.cpp src/crash_log.cpp)
target_include_directories(wlcue-crash-log-test PRIVATE src)
target_link_libraries(wlcue-crash-log-test PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
if(APPLE)
    target_link_libraries(wlcue-crash-log-test PRIVATE "-framework CoreFoundation")
endif()
if(WIN32)
    target_link_libraries(wlcue-crash-log-test PRIVATE shell32 psapi)
endif()
add_test(NAME wlcue-crash-log-test COMMAND wlcue-crash-log-test)

# Test av motorn: övergångar, lager, triggers och stopp. Mixern går utan ljudkort, på systemtiden.
add_executable(wlcue-engine-test
    tests/engine_test.cpp
    src/show/cue.cpp
    src/show/workspace.cpp
    src/show/engine.cpp
    src/show/slideshow.cpp
    src/audio/mixer.cpp
    src/media/video_source.cpp
    src/media/unpack.cpp
    src/media/audio_source.cpp
    src/media/cleanup.cpp
    src/media/probe.cpp
    src/io/ndi.cpp)
target_include_directories(wlcue-engine-test PRIVATE src third_party/ndi ${json_SOURCE_DIR}/include)
target_link_libraries(wlcue-engine-test PRIVATE wlcue-codec PkgConfig::FFMPEG PkgConfig::SDL2 ${CMAKE_DL_LIBS})
add_test(NAME wlcue-engine-test COMMAND wlcue-engine-test)

# Test av länken mellan flera datorer: klockan, godkännandet och filerna.
add_executable(wlcue-group-test tests/group_test.cpp src/sync/files.cpp src/sync/group.cpp src/control/control_server.cpp)
target_include_directories(wlcue-group-test PRIVATE src ${json_SOURCE_DIR}/include)
target_compile_definitions(wlcue-group-test PRIVATE WLCUE_VERSION="${PROJECT_VERSION}")
target_link_libraries(wlcue-group-test PRIVATE wlcue-codec)
if(WIN32)
    target_link_libraries(wlcue-group-test PRIVATE ws2_32 iphlpapi)
endif()
add_test(NAME wlcue-group-test COMMAND wlcue-group-test)

# Test av ändringar från en extra dator.
add_executable(wlcue-changes-test tests/changes_test.cpp src/sync/changes.cpp)
target_include_directories(wlcue-changes-test PRIVATE src ${json_SOURCE_DIR}/include)
add_test(NAME wlcue-changes-test COMMAND wlcue-changes-test)

# Test av uppackningen direkt till grafikkortets minne.
add_executable(wlcue-unpack-test tests/unpack_test.cpp src/media/unpack.cpp)
target_include_directories(wlcue-unpack-test PRIVATE src)
target_link_libraries(wlcue-unpack-test PRIVATE wlcue-codec)
add_test(NAME wlcue-unpack-test COMMAND wlcue-unpack-test)

# Test av NDI och DeckLink. DeckLink körs mot ett låtsat kort (Linux och Mac), NDI hoppas över om runtimen inte finns.
add_executable(wlcue-io-test tests/io_test.cpp src/io/ndi.cpp src/io/decklink.cpp)
target_include_directories(wlcue-io-test PRIVATE src third_party/ndi third_party/decklink)
target_link_libraries(wlcue-io-test PRIVATE wlcue-codec PkgConfig::FFMPEG ${CMAKE_DL_LIBS})
if(WIN32)
    target_link_libraries(wlcue-io-test PRIVATE ole32 oleaut32 uuid)
endif()
if(WIN32)
    target_link_libraries(wlcue-model-test PRIVATE winmm)
elseif(APPLE)
    target_link_libraries(wlcue-model-test PRIVATE "-framework CoreMIDI" "-framework CoreFoundation")
    # MIDI genom hela vägen, med en låtsad enhet i CoreMIDI.
    add_executable(wlcue-midi-test tests/midi_mac_test.cpp src/control/midi.cpp src/show/cue.cpp)
    target_include_directories(wlcue-midi-test PRIVATE src)
    target_link_libraries(wlcue-midi-test PRIVATE "-framework CoreMIDI" "-framework CoreFoundation")
    add_test(NAME wlcue-midi-test COMMAND wlcue-midi-test)
    target_link_libraries(wlcue-io-test PRIVATE "-framework CoreFoundation")
endif()
add_test(NAME wlcue-audio-tap-test COMMAND wlcue-io-test tap)
add_test(NAME wlcue-ndi-test COMMAND wlcue-io-test ndi)
set_tests_properties(wlcue-ndi-test PROPERTIES SKIP_RETURN_CODE 77)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE)
    if(APPLE)
        target_compile_definitions(wlcue-io-test PRIVATE WLCUE_DECKLINK_LIBRARY="${CMAKE_BINARY_DIR}/fake-decklink/libDeckLinkAPI.dylib")
    else()
        target_sources(wlcue-io-test PRIVATE third_party/decklink/linux/DeckLinkAPIDispatch.cpp)
    endif()
    add_library(fake-decklink SHARED tests/fake_decklink.cpp)
    target_include_directories(fake-decklink PRIVATE third_party/decklink)
    set_target_properties(fake-decklink PROPERTIES OUTPUT_NAME DeckLinkAPI LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/fake-decklink")
    if(APPLE)
        target_link_libraries(fake-decklink PRIVATE "-framework CoreFoundation")
    endif()
    add_dependencies(wlcue-io-test fake-decklink)
    add_test(NAME wlcue-decklink-test COMMAND wlcue-io-test decklink)
    set_tests_properties(wlcue-decklink-test PROPERTIES ENVIRONMENT "LD_LIBRARY_PATH=${CMAKE_BINARY_DIR}/fake-decklink")
endif()

# Test av konverteringskön. Kör det riktiga programmet och behöver en film, så det körs för sig:
#   wlcue-convert-test "WL Cue" <film> <tom mapp>
add_executable(wlcue-convert-test tests/convert_test.cpp src/convert/converter.cpp src/convert/process.cpp src/media/probe.cpp)
target_include_directories(wlcue-convert-test PRIVATE src)
target_link_libraries(wlcue-convert-test PRIVATE wlcue-codec PkgConfig::FFMPEG)
if(WIN32)
    enable_language(RC)
    target_sources(wlcue-convert-test PRIVATE "${codec_SOURCE_DIR}/resources/windows/console.rc")   # åäö i filnamn
endif()
