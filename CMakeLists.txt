cmake_minimum_required(VERSION 3.15)

set(BOREALIS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/borealis)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/Switch2Libraries.cmake)
set(BOREALIS_LIBRARY ${BOREALIS_DIR}/library)
set(LUNASVG_DIR ${CMAKE_CURRENT_SOURCE_DIR}/vendor/lunasvg)
set(CMAKE_DISABLE_FIND_PACKAGE_DBus TRUE CACHE BOOL "Disable DBus for Switch builds" FORCE)
set(LIBROMFS_PREBUILT_GENERATOR
    ${BOREALIS_DIR}/libromfs-generator
    CACHE FILEPATH "Host libromfs generator"
    FORCE)

include(${BOREALIS_LIBRARY}/cmake/commonOption.cmake)
include(${BOREALIS_LIBRARY}/cmake/toolchain.cmake)

project(kaitube
    VERSION 1.1.0
    LANGUAGES C CXX
)

set(KAITUBE_RELEASE "1.1.0")
set(PROJECT_AUTHOR "Sank-kab")
set(PROJECT_ICON ${CMAKE_CURRENT_SOURCE_DIR}/resources/icon/icon.jpg)
# Stage Borealis defaults first, then the app overrides. Both resource backends
# must embed the same tree; missing system icons can abort startup.
set(PROJECT_RESOURCES ${CMAKE_BINARY_DIR}/kaitube-resources)
file(REMOVE_RECURSE ${PROJECT_RESOURCES})
file(MAKE_DIRECTORY ${PROJECT_RESOURCES})
file(COPY ${BOREALIS_DIR}/resources/img/sys DESTINATION ${PROJECT_RESOURCES}/img)
file(COPY ${BOREALIS_DIR}/resources/material DESTINATION ${PROJECT_RESOURCES})
file(COPY ${CMAKE_CURRENT_SOURCE_DIR}/resources/ DESTINATION ${PROJECT_RESOURCES})
file(REMOVE ${PROJECT_RESOURCES}/google-client.json)

set(USE_LIBROMFS ON CACHE BOOL "Use libromfs for resource embedding" FORCE)
if (USE_LIBROMFS)
    add_libromfs(${PROJECT_NAME} ${PROJECT_RESOURCES})
endif()

file(GLOB_RECURSE MAIN_SRC
    src/activity/*.cpp
    src/common/*.cpp
    src/tab/*.cpp
    src/view/*.cpp
)
list(APPEND MAIN_SRC src/main.cpp)

if (PLATFORM_SWITCH)
    file(GLOB_RECURSE SWITCH_SRC src/switch/*.cpp)
    list(APPEND MAIN_SRC ${SWITCH_SRC})
    list(APPEND MAIN_SRC ${BOREALIS_LIBRARY}/lib/platforms/switch/switch_wrapper.c)
endif()

add_subdirectory(${BOREALIS_LIBRARY})
target_compile_definitions(borealis PUBLIC BRLS_I18N_PREFIX="strings/")

set(BUILD_SHARED_LIBS OFF)
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(LUNASVG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(PLUTOVG_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
add_compile_definitions(PLUTOVG_DISABLE_FONT_FACE_CACHE_LOAD)
add_subdirectory(${LUNASVG_DIR} EXCLUDE_FROM_ALL)

set(QJS_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QJS_BUILD_CLI OFF CACHE BOOL "" FORCE)
if (PLATFORM_SWITCH)
    set(CMAKE_DL_LIBS "" CACHE STRING "" FORCE)
    set(CMAKE_THREAD_LIBS_INIT "" CACHE STRING "" FORCE)
    set(M_LIBRARIES "" CACHE STRING "" FORCE)
    set(M_LIBRARIES-NOTFOUND TRUE CACHE BOOL "" FORCE)
endif()
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/vendor/quickjs EXCLUDE_FROM_ALL)

program_target(${PROJECT_NAME} "${MAIN_SRC}")
set_target_properties(${PROJECT_NAME} PROPERTIES CXX_STANDARD 17)
if(PLATFORM_SWITCH)
    target_link_options(${PROJECT_NAME} PRIVATE "-Wl,-Map=${CMAKE_BINARY_DIR}/kaitube-native.map")
    target_link_options(${PROJECT_NAME} PRIVATE "-Wl,--wrap=abort")
endif()

target_include_directories(${PROJECT_NAME} PRIVATE
    include
    vendor/third_party
)

target_compile_definitions(${PROJECT_NAME} PRIVATE
    APP_NAME="${PROJECT_NAME}"
    APP_VERSION="${KAITUBE_RELEASE}"
)

target_compile_options(${PROJECT_NAME} PRIVATE
    -ffunction-sections
    -fdata-sections
)

set(APP_PLATFORM_LIB "")
if (PLATFORM_SWITCH)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(FFMPEG REQUIRED IMPORTED_TARGET
        libavformat
        libavcodec
        libavfilter
        libswscale
        libswresample
        libavutil
    )
    pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl)
    pkg_check_modules(SDL2 REQUIRED IMPORTED_TARGET sdl2)
    pkg_check_modules(EGL REQUIRED IMPORTED_TARGET egl)
    pkg_check_modules(WEBP REQUIRED IMPORTED_TARGET libwebp)
    get_target_property(FFMPEG_LINK_LIBS PkgConfig::FFMPEG INTERFACE_LINK_LIBRARIES)
    if (FFMPEG_LINK_LIBS)
        set_property(TARGET PkgConfig::FFMPEG PROPERTY INTERFACE_LINK_LIBRARIES
            "${FFMPEG_LINK_LIBS};mbedtls;mbedx509;mbedcrypto;bz2;z")
    else()
        set_property(TARGET PkgConfig::FFMPEG PROPERTY INTERFACE_LINK_LIBRARIES
            "mbedtls;mbedx509;mbedcrypto;bz2;z")
    endif()
    target_compile_definitions(${PROJECT_NAME} PRIVATE KAITUBE_HAS_WEBP=1)
    list(APPEND APP_PLATFORM_LIB
        PkgConfig::FFMPEG
        PkgConfig::SDL2
        PkgConfig::EGL
        PkgConfig::CURL
        PkgConfig::WEBP
        GLESv2
    )
else()
    find_package(PkgConfig QUIET)
    if (PkgConfig_FOUND)
        pkg_check_modules(WEBP QUIET IMPORTED_TARGET libwebp)
        if (WEBP_FOUND)
            target_compile_definitions(${PROJECT_NAME} PRIVATE KAITUBE_HAS_WEBP=1)
            list(APPEND APP_PLATFORM_LIB PkgConfig::WEBP)
        endif()
    endif()
endif()

target_link_libraries(${PROJECT_NAME} PRIVATE
    borealis
    lunasvg::lunasvg
    qjs
    z
    ${APP_PLATFORM_LIB}
)

if(PLATFORM_SWITCH)
    kaitube_fix_directory_links()
endif()

if (PLATFORM_SWITCH)
    add_custom_target(${PROJECT_NAME}.nro ALL
        DEPENDS ${PROJECT_NAME}
        COMMAND ${NX_NACPTOOL_EXE} --create "KaiTube" "${PROJECT_AUTHOR}" "${KAITUBE_RELEASE}" ${PROJECT_NAME}.nacp
        COMMAND ${CMAKE_COMMAND} -E remove_directory ${CMAKE_BINARY_DIR}/resources
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${PROJECT_RESOURCES} ${CMAKE_BINARY_DIR}/resources
        COMMAND ${NX_ELF2NRO_EXE} ${PROJECT_NAME}.elf ${PROJECT_NAME}.nro
            --icon=${PROJECT_ICON}
            --nacp=${PROJECT_NAME}.nacp --romfsdir=${CMAKE_BINARY_DIR}/resources
        VERBATIM
    )
endif()
