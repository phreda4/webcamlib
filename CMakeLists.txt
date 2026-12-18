cmake_minimum_required(VERSION 3.16)

# macOS: AVCaptureDeviceDiscoverySession requiere 10.15+ (debe fijarse antes de project())
if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "10.15" CACHE STRING "Version minima de macOS")
endif()

project(WebcamLib VERSION 1.2.0 LANGUAGES C)

if(WIN32)
    enable_language(CXX)   # el backend de Media Foundation es C++
elseif(APPLE)
    enable_language(OBJC)  # el backend de AVFoundation es Objective-C
endif()

# ── Opciones ────────────────────────────────────────────────────────────────
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_webcam_top ON)
else()
    set(_webcam_top OFF)
endif()

option(WEBCAM_BUILD_EXAMPLES      "Compilar la app de ejemplo"                         ${_webcam_top})
option(WEBCAM_BUILD_TESTS         "Compilar y registrar tests (backend simulado)"      ${_webcam_top})
option(WEBCAM_ENABLE_MJPEG_DECODE "Incluir decodificador MJPEG (stb_image, ~+20 KB)"   OFF)
option(WEBCAM_OPTIMIZE_SIZE       "Flags de tamano (gc-sections, ICF, strip en release)" ON)
option(WEBCAM_STRIP               "Quitar simbolos de la libreria en configs no-Debug" ON)
option(WEBCAM_STATIC_CRT          "MSVC: CRT estatico (/MT). OFF = /MD como la libreria original" OFF)
option(WEBCAM_LEGACY_WIN_RGB      "Windows: RGB24/RGB32 con el orden nativo B,G,R de la libreria original" ON)
option(WEBCAM_WARNINGS_AS_ERRORS  "Tratar warnings como errores"                       OFF)
option(WEBCAM_SANITIZE            "Tests con AddressSanitizer + UBSan (GCC/Clang)"     OFF)

# Por defecto, build pequeno (equivalente a lo que se distribuia)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE MinSizeRel CACHE STRING "Tipo de build" FORCE)
endif()

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
if(MSVC AND WEBCAM_STATIC_CRT)
    # CRT estatico: la DLL no depende del redistribuible de Visual C++ (pero pesa bastante mas)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Directorios de salida (bin y lib juntos)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# ── Fuentes ─────────────────────────────────────────────────────────────────
set(WEBCAM_CORE_SOURCES src/webcam_common.c src/webcam_mjpeg.c)

# El codigo de terceros (stb_image) y el decodificador se compilan sin warnings
if(MSVC)
    set_source_files_properties(src/webcam_mjpeg.c PROPERTIES COMPILE_OPTIONS /W0)
else()
    set_source_files_properties(src/webcam_mjpeg.c PROPERTIES COMPILE_OPTIONS -w)
endif()

if(WIN32)
    set(WEBCAM_PLATFORM_SOURCES src/webcam_win.cpp)
    # strmiids: IID de IAMVideoProcAmp / IAMCameraControl (necesario tambien con MinGW,
    # donde los #pragma comment(lib) se ignoran)
    set(WEBCAM_PLATFORM_LIBS mf mfplat mfreadwrite mfuuid strmiids ole32 user32 shlwapi)
elseif(APPLE)
    set(WEBCAM_PLATFORM_SOURCES src/webcam_mac.m)
    set(WEBCAM_PLATFORM_LIBS "-framework Foundation" "-framework AVFoundation"
                             "-framework CoreMedia" "-framework CoreVideo")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(WEBCAM_PLATFORM_SOURCES src/webcam_linux.c)
    set(WEBCAM_PLATFORM_LIBS m)
else()
    message(FATAL_ERROR "Plataforma no soportada: ${CMAKE_SYSTEM_NAME} (Linux, Windows y macOS)")
endif()

function(webcam_apply_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W3)
        if(WEBCAM_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra)
        if(WEBCAM_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE -Werror)
        endif()
    endif()
endfunction()

function(webcam_apply_defs target)
    target_compile_definitions(${target} PRIVATE WEBCAM_VERSION_STRING="${PROJECT_VERSION}")
    if(WEBCAM_ENABLE_MJPEG_DECODE)
        target_compile_definitions(${target} PRIVATE WEBCAM_ENABLE_MJPEG_DECODE)
    endif()
    target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)
endfunction()

# ── Libreria compartida (DLL / .so) ─────────────────────────────────────────
add_library(webcam SHARED ${WEBCAM_CORE_SOURCES} ${WEBCAM_PLATFORM_SOURCES})
target_include_directories(webcam PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>)
target_link_libraries(webcam PRIVATE ${WEBCAM_PLATFORM_LIBS})
set_target_properties(webcam PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION ${PROJECT_VERSION_MAJOR})
webcam_apply_warnings(webcam)
webcam_apply_defs(webcam)

if(WIN32)
    # Solo para la DLL: el ejecutable debe ver dllimport, no dllexport
    target_compile_definitions(webcam PRIVATE BUILDING_DLL _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
    if(WEBCAM_LEGACY_WIN_RGB)
        target_compile_definitions(webcam PRIVATE WEBCAM_LEGACY_WIN_RGB=1)
    else()
        target_compile_definitions(webcam PRIVATE WEBCAM_LEGACY_WIN_RGB=0)
    endif()
    set_target_properties(webcam PROPERTIES PREFIX "")   # webcam.dll (sin "lib")
elseif(APPLE)
    # ARC para el backend Objective-C; libwebcam.dylib (CMake agrega VERSION/SOVERSION)
    target_compile_options(webcam PRIVATE $<$<COMPILE_LANGUAGE:OBJC>:-fobjc-arc>)
    set_target_properties(webcam PROPERTIES MACOSX_RPATH ON)
else()
    target_link_options(webcam PRIVATE -Wl,--no-undefined)
endif()

# ── Tamano ──────────────────────────────────────────────────────────────────
if(WEBCAM_OPTIMIZE_SIZE)
    if(MSVC)
        target_compile_options(webcam PRIVATE /Gy /Gw)
        target_link_options(webcam PRIVATE /OPT:REF /OPT:ICF)
    elseif(APPLE)
        target_compile_options(webcam PRIVATE -ffunction-sections -fdata-sections)
        target_link_options(webcam PRIVATE -Wl,-dead_strip)
        if(WEBCAM_STRIP)
            target_link_options(webcam PRIVATE $<$<NOT:$<CONFIG:Debug>>:-Wl,-x>)
        endif()
    else()
        target_compile_options(webcam PRIVATE -ffunction-sections -fdata-sections)
        target_link_options(webcam PRIVATE -Wl,--gc-sections)
        if(WEBCAM_STRIP)
            target_link_options(webcam PRIVATE $<$<NOT:$<CONFIG:Debug>>:-s>)
        endif()
    endif()
endif()

# ── Ejemplo ─────────────────────────────────────────────────────────────────
if(WEBCAM_BUILD_EXAMPLES)
    add_executable(demo_app examples/main.c)
    target_link_libraries(demo_app PRIVATE webcam)
    webcam_apply_warnings(demo_app)
    if(WIN32)   # copiar la DLL junto al .exe
        add_custom_command(TARGET demo_app POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:webcam> $<TARGET_FILE_DIR:demo_app>
            COMMENT "Copiando DLL al directorio del ejecutable...")
    endif()
endif()

# ── Tests (backend simulado, sin hardware) ──────────────────────────────────
if(WEBCAM_BUILD_TESTS)
    enable_testing()
    add_library(webcam_fake STATIC ${WEBCAM_CORE_SOURCES} src/webcam_fake.c)
    target_compile_definitions(webcam_fake PUBLIC WEBCAM_STATIC WEBCAM_BACKEND_FAKE)
    target_include_directories(webcam_fake PUBLIC include src)
    webcam_apply_defs(webcam_fake)
    webcam_apply_warnings(webcam_fake)
    if(UNIX)
        target_link_libraries(webcam_fake PUBLIC m)
    endif()

    add_executable(webcam_tests tests/test_main.c)
    target_link_libraries(webcam_tests PRIVATE webcam_fake)
    target_include_directories(webcam_tests PRIVATE tests)
    if(WEBCAM_ENABLE_MJPEG_DECODE)
        target_compile_definitions(webcam_tests PRIVATE WEBCAM_TEST_MJPEG)
    endif()
    webcam_apply_warnings(webcam_tests)
    if(WEBCAM_SANITIZE AND NOT MSVC)
        foreach(t webcam_fake webcam_tests)
            target_compile_options(${t} PRIVATE -fsanitize=address,undefined -fno-omit-frame-pointer -g)
            target_link_options(${t} PRIVATE -fsanitize=address,undefined)
        endforeach()
    endif()
    add_test(NAME webcam_tests COMMAND webcam_tests)

    # Compatibilidad binaria con la v1 original (bindings externos como r3forth)
    add_executable(webcam_abi_v1 tests/test_abi_v1.c)
    target_link_libraries(webcam_abi_v1 PRIVATE webcam_fake)
    target_include_directories(webcam_abi_v1 PRIVATE tests)
    if(WEBCAM_SANITIZE AND NOT MSVC)
        target_compile_options(webcam_abi_v1 PRIVATE -fsanitize=address,undefined -g)
        target_link_options(webcam_abi_v1 PRIVATE -fsanitize=address,undefined)
    endif()
    add_test(NAME webcam_abi_v1 COMMAND webcam_abi_v1)

    # Todos los simbolos exportados por la libreria original deben seguir exportandose
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" OR APPLE)
        add_test(NAME webcam_exports
                 COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/tools/check_exports.sh $<TARGET_FILE:webcam>)
    endif()
endif()

# ── Instalacion (usada por el workflow de CI para empaquetar) ───────────────
include(GNUInstallDirs)
install(TARGETS webcam
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(FILES include/webcam.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
if(UNIX)
    configure_file(webcam.pc.in ${CMAKE_BINARY_DIR}/webcam.pc @ONLY)
    install(FILES ${CMAKE_BINARY_DIR}/webcam.pc DESTINATION ${CMAKE_INSTALL_LIBDIR}/pkgconfig)
endif()
