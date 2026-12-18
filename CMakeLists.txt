cmake_minimum_required(VERSION 3.15)
project(WebcamLib VERSION 2.0.0 LANGUAGES C)

if(WIN32)
    enable_language(CXX)   # el backend de Media Foundation es C++
endif()

# ── Opciones ────────────────────────────────────────────────────────────────
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_webcam_top ON)
else()
    set(_webcam_top OFF)
endif()

option(WEBCAM_BUILD_EXAMPLES      "Compilar la app de ejemplo"                         ${_webcam_top})
option(WEBCAM_BUILD_TESTS         "Compilar y registrar tests (backend simulado)"      ${_webcam_top})
option(WEBCAM_ENABLE_MJPEG_DECODE "Incluir decodificador MJPEG (stb_image)"            ON)
option(WEBCAM_WARNINGS_AS_ERRORS  "Tratar warnings como errores"                       OFF)
option(WEBCAM_SANITIZE            "Tests con AddressSanitizer + UBSan (GCC/Clang)"     OFF)

set(CMAKE_C_STANDARD 99)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
if(MSVC)
    # CRT estatico: la DLL no depende del redistribuible de Visual C++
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
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    set(WEBCAM_PLATFORM_SOURCES src/webcam_linux.c)
    set(WEBCAM_PLATFORM_LIBS m)
else()
    message(FATAL_ERROR "Plataforma no soportada: ${CMAKE_SYSTEM_NAME} (solo Linux y Windows)")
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
    set_target_properties(webcam PROPERTIES PREFIX "")   # webcam.dll (sin "lib")
elseif(NOT APPLE)
    target_link_options(webcam PRIVATE -Wl,--no-undefined)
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
