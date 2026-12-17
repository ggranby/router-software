cmake_minimum_required(VERSION 3.20)
project(hornet_link VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(hornet-link WIN32
    src/main.cpp
    src/HornetNative.hpp
    src/HornetNativeLink.hpp
    src/HornetNativeSource.hpp
    src/LogPost.hpp
    src/TextConv.hpp
)

target_include_directories(hornet-link PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../../libraries/HornetLink/src
)

set_target_properties(hornet-link PROPERTIES
    OUTPUT_NAME "hornet-link"
)

# Single version source: project(VERSION) above feeds the binary, the
# Windows VERSIONINFO resource and the CPack package name.
if(WIN32)
    enable_language(RC)
    configure_file(src/version.rc.in ${CMAKE_CURRENT_BINARY_DIR}/version.rc @ONLY)
    target_sources(hornet-link PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/version.rc)
endif()

target_compile_definitions(hornet-link PRIVATE
    UNICODE
    _UNICODE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    HORNET_LINK_VERSION="${PROJECT_VERSION}"
)

target_link_libraries(hornet-link PRIVATE
    ws2_32
)

if(MSVC)
    # /WX: warnings are errors (this replaces the MinGW -Werror CI job).
    # /sdl: extra security checks; /guard:cf + /CETCOMPAT: control-flow hardening.
    target_compile_options(hornet-link PRIVATE /W4 /WX /permissive- /utf-8 /sdl /guard:cf)
    target_link_options(hornet-link PRIVATE /guard:cf /DYNAMICBASE /NXCOMPAT /CETCOMPAT)
endif()

# Install + CPack packaging (ZIP by default; NSIS optional when available)
install(TARGETS hornet-link
    RUNTIME DESTINATION .
)

install(FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/lua/HornetLinkNative.lua
    ${CMAKE_CURRENT_SOURCE_DIR}/quick-start.cmd
    ${CMAKE_CURRENT_SOURCE_DIR}/README.md
    DESTINATION .
)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE")
    install(FILES
        ${CMAKE_CURRENT_SOURCE_DIR}/../../LICENSE
        DESTINATION .
    )
endif()

set(CPACK_PACKAGE_NAME "hornet-link")
set(CPACK_PACKAGE_VENDOR "Hornet Link")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_INSTALL_DIRECTORY "Hornet Link")
set(CPACK_PACKAGE_FILE_NAME "hornet-link-${CPACK_PACKAGE_VERSION}-${CMAKE_SYSTEM_NAME}")
set(CPACK_MONOLITHIC_INSTALL ON)
set(CPACK_GENERATOR "ZIP")

include(CPack)
