# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

cmake_minimum_required(VERSION 3.29)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS VERSION)
file(STRINGS VERSION CAMEL_VERSION LIMIT_COUNT 1)
project(CamelPlayer VERSION ${CAMEL_VERSION} LANGUAGES C CXX)

set(CAMEL_TREE "${CMAKE_BUILD_TYPE}" CACHE STRING "Folder of build/ that receives the libraries and programs")
set(CAMEL_SANITIZER "" CACHE STRING "Empty, address, undefined, thread or fuzzer")
set_property(CACHE CAMEL_SANITIZER PROPERTY STRINGS "" address undefined thread fuzzer)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT ProgramDatabase)

include_directories(src)
if(APPLE)
    set(CMAKE_Swift_COMPILER_TARGET "arm64-apple-macosx${CMAKE_OSX_DEPLOYMENT_TARGET}")
    enable_language(Swift)
    set(CMAKE_Swift_LANGUAGE_VERSION 6)
    include_directories(BEFORE SYSTEM src/Common/platform/mac/include)
    set(not_swift "$<NOT:$<COMPILE_LANGUAGE:Swift>>")
    add_compile_options("$<${not_swift}:-Wall;-Wextra;-Wno-missing-field-initializers;-include;concurrencysal.h>")
    if(CAMEL_SANITIZER STREQUAL "fuzzer")
        add_compile_options(-fsanitize=fuzzer,address)
        add_link_options(-fsanitize=fuzzer,address)
    elseif(CAMEL_SANITIZER)
        add_compile_options("$<IF:${not_swift},-fsanitize=${CAMEL_SANITIZER};-fno-omit-frame-pointer,-sanitize=${CAMEL_SANITIZER}>")
        add_link_options("$<IF:$<LINK_LANGUAGE:Swift>,-sanitize=${CAMEL_SANITIZER},-fsanitize=${CAMEL_SANITIZER}>")
    endif()
else()
add_compile_definitions(WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00 _UNICODE UNICODE)
add_compile_options(/permissive- /sdl /utf-8 /Zc:__cplusplus /Zc:inline /FC /diagnostics:column
    /external:anglebrackets /external:W0)
add_link_options(/DEBUG /MANIFEST:EMBED)
add_link_options($<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)

if(CAMEL_SANITIZER STREQUAL "undefined")
    add_compile_options(/w -fsanitize=undefined)
    cmake_path(GET CMAKE_CXX_COMPILER PARENT_PATH clang_bin)
    string(REGEX MATCH "^[0-9]+" clang_major "${CMAKE_CXX_COMPILER_VERSION}")
    add_link_options("/LIBPATH:${clang_bin}/../lib/clang/${clang_major}/lib/windows"
        /NODEFAULTLIB:libcmt.lib /NODEFAULTLIB:clang_rt.ubsan_standalone_cxx-x86_64.lib)
    link_libraries(clang_rt.ubsan_standalone-x86_64.lib)
else()
    add_compile_options(/W4)
endif()
if(CAMEL_SANITIZER MATCHES "^(address|fuzzer)$")
    add_compile_options(/fsanitize=address)
    add_compile_definitions(_DISABLE_STRING_ANNOTATION _DISABLE_VECTOR_ANNOTATION _DISABLE_OPTIONAL_ANNOTATION)
endif()
if(CAMEL_SANITIZER STREQUAL "fuzzer")
    add_compile_options(/fsanitize=fuzzer)
endif()
if(NOT CAMEL_SANITIZER)
    add_compile_options($<$<CONFIG:Release>:/guard:cf>)
    add_link_options($<$<CONFIG:Release>:/guard:cf>)
endif()
endif()

find_package(FLAC CONFIG REQUIRED)
find_package(GTest CONFIG REQUIRED)
find_package(ICU REQUIRED COMPONENTS i18n uc data)
find_package(mp3lame CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(OpenCC CONFIG REQUIRED)
find_package(SndFile CONFIG REQUIRED)
find_package(taglib CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(WebP CONFIG REQUIRED)
if(WIN32)
    find_package(wil CONFIG REQUIRED)
endif()
find_library(EBUR128_LIBRARY ebur128 REQUIRED)
find_library(SOXR_LIBRARY soxr REQUIRED)

find_program(CARGO cargo HINTS "$ENV{USERPROFILE}/.cargo/bin" "$ENV{HOME}/.cargo/bin" REQUIRED)
set(cargo_target "${PROJECT_SOURCE_DIR}/build/cargo")
set(engine_library "${cargo_target}/release/${CMAKE_STATIC_LIBRARY_PREFIX}camel_audio_engine${CMAKE_STATIC_LIBRARY_SUFFIX}")
add_custom_target(rust_engine
    COMMAND "${CMAKE_COMMAND}" -E env "CARGO_TARGET_DIR=${cargo_target}" "${CARGO}" build --release --locked
    WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}/rust/audio_engine"
    BYPRODUCTS "${engine_library}"
    USES_TERMINAL VERBATIM)
add_library(camel_audio_engine STATIC IMPORTED)
set_target_properties(camel_audio_engine PROPERTIES IMPORTED_LOCATION "${engine_library}")
target_link_libraries(camel_audio_engine INTERFACE "${SOXR_LIBRARY}")
if(WIN32)
    target_link_libraries(camel_audio_engine INTERFACE
        ws2_32 userenv ntdll synchronization bcrypt advapi32 ole32 oleaut32 $<$<CONFIG:Debug>:-NODEFAULTLIB:msvcrt.lib>)
endif()
add_dependencies(camel_audio_engine rust_engine)

function(camel_output target folder)
    set(directory "${PROJECT_SOURCE_DIR}/build/${CAMEL_TREE}/${folder}")
    set_target_properties(${target} PROPERTIES
        ARCHIVE_OUTPUT_DIRECTORY "${directory}"
        PDB_OUTPUT_DIRECTORY "${directory}"
        RUNTIME_OUTPUT_DIRECTORY "${directory}")
endfunction()

function(camel_library target)
    file(GLOB_RECURSE sources CONFIGURE_DEPENDS "src/${target}/*.cpp")
    if(APPLE)
        list(FILTER sources EXCLUDE REGEX "/platform/win/|/OutputBridge/win/|/decode/win/|/OutputBridge/(AsioCallbacks|AsioOutput|KsOutput|WasapiOutput|DeviceWatcher)\\.cpp$")
    else()
        list(FILTER sources EXCLUDE REGEX "/mac/")
    endif()
    add_library(${target} STATIC ${sources})
    target_compile_definitions(${target} PRIVATE CAMEL_CORE)
    camel_output(${target} ${target})
    set_target_properties(${target} PROPERTIES
        COMPILE_PDB_NAME ${target}
        COMPILE_PDB_OUTPUT_DIRECTORY "${PROJECT_SOURCE_DIR}/build/${CAMEL_TREE}/${target}")
endfunction()

add_custom_target(check_includes COMMAND "${CMAKE_COMMAND}" -P "${PROJECT_SOURCE_DIR}/cmake/check-includes.cmake" VERBATIM)
camel_library(Common)
add_dependencies(Common check_includes)
target_link_libraries(Common PUBLIC nlohmann_json::nlohmann_json)
if(WIN32)
    target_link_libraries(Common PUBLIC WIL::WIL
        windowscodecs ws2_32 bcrypt advapi32 ole32 oleaut32 uuid secur32 ncrypt crypt32 shlwapi winhttp)
else()
    target_link_libraries(Common PUBLIC ICU::uc ICU::data xml2 curl "-framework CoreFoundation" "-framework CoreServices"
        "-framework Security" "-framework ImageIO" "-framework CoreGraphics" "-framework IOKit"
        "-framework SystemConfiguration")
endif()

camel_library(OutputBridge)
target_link_libraries(OutputBridge PUBLIC Common)
if(WIN32)
    target_link_libraries(OutputBridge PUBLIC avrt winmm setupapi cfgmgr32 mfuuid strmiids)
else()
    target_link_libraries(OutputBridge PUBLIC "-framework CoreAudio")
endif()

camel_library(Engine)
target_include_directories(Engine PRIVATE rust/audio_engine)
target_link_libraries(Engine PUBLIC OutputBridge camel_audio_engine
    "${SOXR_LIBRARY}")
if(APPLE)
    target_link_libraries(Engine PUBLIC "-framework AudioToolbox")
endif()

camel_library(Server)
target_compile_definitions(Server PRIVATE CAMEL_VERSION=${CAMEL_VERSION})
target_link_libraries(Server PUBLIC Engine
    ICU::i18n ICU::uc ICU::data OpenCC::OpenCC TagLib::tag unofficial::sqlite3::sqlite3 WebP::webp "${EBUR128_LIBRARY}")

set(opencc "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/share/opencc")
file(GLOB dictionaries CONFIGURE_DEPENDS "${opencc}/*.json" "${opencc}/*.ocd2")
function(camel_program target folder)
    add_executable(${target} ${ARGN})
    target_link_libraries(${target} PRIVATE Server)
    camel_output(${target} ${folder})
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:${target}>/opencc"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${dictionaries} "$<TARGET_FILE_DIR:${target}>/opencc"
        VERBATIM)
endfunction()

if(CAMEL_SANITIZER STREQUAL "fuzzer")
    foreach(name network zip)
        camel_program(${name} fuzz src/Tools/fuzz/${name}.cpp)
    endforeach()
    return()
endif()

file(GLOB camelcli_sources CONFIGURE_DEPENDS src/Tools/camelcli/*.cpp)
camel_program(camelcli camelcli ${camelcli_sources} src/Tools/testaudio/TestAudio.cpp)
target_compile_definitions(camelcli PRIVATE CAMEL_VERSION=${CAMEL_VERSION})
target_link_libraries(camelcli PRIVATE FLAC::FLAC SndFile::sndfile)

if(APPLE)
    add_library(Bridge STATIC src/MacApp/Bridge/ServerBridge.cpp src/MacApp/Bridge/SettingsBridge.cpp src/MacApp/Bridge/UpdateBridge.cpp)
    target_compile_definitions(Bridge PRIVATE CAMEL_VERSION=${CAMEL_VERSION})
    target_link_libraries(Bridge PUBLIC Server)
    camel_output(Bridge Bridge)

    execute_process(COMMAND xcode-select -p OUTPUT_VARIABLE xcode OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    set(xctest "${xcode}/Platforms/MacOSX.platform/Developer")
    file(GLOB mac_swift CONFIGURE_DEPENDS src/MacApp/Bridge/*.swift src/MacApp/Look/*.swift)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    file(GLOB look_sources CONFIGURE_DEPENDS src/ControlPoint/*.xaml src/ControlPoint/*.cpp src/ControlPoint/*.h
        src/ControlPoint/Strings/*/Resources.resw src/MacApp/Look/*.strings third_party/winui/*.xaml)
    set(look "${CMAKE_CURRENT_BINARY_DIR}/look")
    set(look_texts "${look}/en.lproj/Localizable.strings" "${look}/zh-Hant.lproj/Localizable.strings")
    add_custom_command(OUTPUT "${look}/Tokens.swift" ${look_texts}
        COMMAND Python3::Interpreter src/MacApp/Look/generate.py . "${look}"
        DEPENDS src/MacApp/Look/generate.py src/MacApp/Look/icons.txt ${look_sources}
        WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" VERBATIM)
    set(icon_fonts third_party/fluent-icons/FluentSystemIcons-Regular.ttf third_party/fluent-icons/FluentSystemIcons-Filled.ttf)
    set_source_files_properties(${icon_fonts} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_source_files_properties("${look}/en.lproj/Localizable.strings" PROPERTIES MACOSX_PACKAGE_LOCATION Resources/en.lproj)
    set_source_files_properties("${look}/zh-Hant.lproj/Localizable.strings" PROPERTIES MACOSX_PACKAGE_LOCATION Resources/zh-Hant.lproj)
    set(mac_interop -cxx-interoperability-mode=default "SHELL:-Xcc -std=c++20 -Xcc -include -Xcc concurrencysal.h")
    set(info_texts src/MacApp/App/zh-Hant.lproj/InfoPlist.strings)
    set_source_files_properties(${info_texts} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/zh-Hant.lproj)
    set(mac_resources ${look_texts} ${icon_fonts} ${info_texts})
    file(GLOB app_swift CONFIGURE_DEPENDS src/MacApp/App/*.swift)
    file(GLOB_RECURSE headers_swift_reads CONFIGURE_DEPENDS src/*.h)
    set(headers_changed "${CMAKE_CURRENT_BINARY_DIR}/HeadersChanged.swift")
    add_custom_command(OUTPUT "${headers_changed}" COMMAND "${CMAKE_COMMAND}" -E touch "${headers_changed}"
        DEPENDS ${headers_swift_reads} VERBATIM)
    list(APPEND mac_swift "${headers_changed}")

    set(app_icon "${CMAKE_CURRENT_BINARY_DIR}/CamelPlayer.icns")
    add_custom_command(OUTPUT "${app_icon}" COMMAND sh src/MacApp/App/icon.sh assets/camelplayer-logo.jpg "${app_icon}"
        DEPENDS src/MacApp/App/icon.sh assets/camelplayer-logo.jpg WORKING_DIRECTORY "${PROJECT_SOURCE_DIR}" VERBATIM)
    set_source_files_properties("${app_icon}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_source_files_properties(${dictionaries} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/opencc)
    add_executable(CamelPlayer MACOSX_BUNDLE ${app_swift} ${mac_swift} "${look}/Tokens.swift" ${mac_resources} ${dictionaries}
        "${app_icon}")
    set_target_properties(CamelPlayer PROPERTIES MACOSX_BUNDLE_INFO_PLIST "${PROJECT_SOURCE_DIR}/src/MacApp/App/Info.plist"
        RUNTIME_OUTPUT_DIRECTORY "${PROJECT_SOURCE_DIR}/build/${CAMEL_TREE}/CamelPlayer")
    target_include_directories(CamelPlayer PRIVATE src/MacApp/Bridge)
    target_compile_options(CamelPlayer PRIVATE ${mac_interop})
    target_link_libraries(CamelPlayer PRIVATE Bridge)

    add_executable(Updater src/Updater/mac/Install.cpp src/Updater/mac/main.cpp src/Common/platform/mac/ChildProcess.cpp)
    set_target_properties(Updater PROPERTIES OUTPUT_NAME CamelUpdater)
    camel_output(Updater Updater)
    add_dependencies(CamelPlayer Updater)
    add_custom_command(TARGET CamelPlayer POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_BUNDLE_CONTENT_DIR:CamelPlayer>/Helpers"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:Updater>" "$<TARGET_BUNDLE_CONTENT_DIR:CamelPlayer>/Helpers"
        VERBATIM)

    file(GLOB mac_tests CONFIGURE_DEPENDS tests/mac_tests/*.swift)
    list(FILTER app_swift EXCLUDE REGEX "/CamelPlayerApp\\.swift$")
    add_library(BridgeTests MODULE ${mac_tests} ${app_swift} ${mac_swift} "${look}/Tokens.swift" ${mac_resources})
    set_target_properties(BridgeTests PROPERTIES BUNDLE ON BUNDLE_EXTENSION xctest
        LIBRARY_OUTPUT_DIRECTORY "${PROJECT_SOURCE_DIR}/build/${CAMEL_TREE}/BridgeTests")
    target_include_directories(BridgeTests PRIVATE src/MacApp/Bridge)
    target_compile_options(BridgeTests PRIVATE ${mac_interop}
        "SHELL:-F \"${xctest}/Library/Frameworks\"" "SHELL:-I \"${xctest}/usr/lib\"")
    target_link_options(BridgeTests PRIVATE "SHELL:-F \"${xctest}/Library/Frameworks\"" "SHELL:-L \"${xctest}/usr/lib\"")
    target_link_libraries(BridgeTests PRIVATE Bridge "-framework XCTest")
endif()

file(GLOB_RECURSE tests_sources CONFIGURE_DEPENDS tests/*.cpp tests/*.c)
if(APPLE)
    list(APPEND tests_sources src/Updater/mac/Install.cpp)
    list(FILTER tests_sources EXCLUDE REGEX "/(AsioCallbacks|OutputBoundary|HardwarePlayback|TaskbarIcon|StartWithWindows|BuildHardening|WindowPlace|ZoneHardware)Test\\.cpp$")
else()
    list(FILTER tests_sources EXCLUDE REGEX "/mac_tests/")
    list(APPEND tests_sources src/Updater/Install.cpp)
endif()
camel_program(tests tests ${tests_sources} src/Tools/testaudio/TestAudio.cpp)
target_compile_definitions(tests PRIVATE CAMEL_VERSION=${CAMEL_VERSION})
target_include_directories(tests PRIVATE tests)
target_link_libraries(tests PRIVATE GTest::gtest_main FLAC::FLAC mp3lame::mp3lame SndFile::sndfile)
if(APPLE)
    target_link_libraries(tests PRIVATE Bridge)
endif()

if(NOT WIN32)
    return()
endif()
add_executable(Updater WIN32 src/Updater/Install.cpp src/Updater/main.cpp src/Common/platform/win/Folders.cpp)
set_target_properties(Updater PROPERTIES
    OUTPUT_NAME CamelUpdater
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
target_link_libraries(Updater PRIVATE shell32 shlwapi ole32 oleaut32)
target_link_options(Updater PRIVATE /DEPENDENTLOADFLAG:0x800)
camel_output(Updater Updater)
