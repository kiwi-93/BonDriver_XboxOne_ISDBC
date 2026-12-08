cmake_minimum_required(VERSION 3.24)
project(BonDriver_XboxOne_ISDBC VERSION 1.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(_default_build_installer ON)
else()
    set(_default_build_installer OFF)
endif()

option(BUILD_DRIVER_INSTALLER "Build CLI WinUSB driver helper (xbox-isdbc-driver.exe, libwdi)" ${_default_build_installer})
option(BUILD_TESTS "Build unit tests" ON)

if(MSVC)
    add_compile_options(/W4 /utf-8 /MP)
    # Keep RTTI enabled (/GR) for dynamic_cast<IBonDriver2*> / dynamic_cast<IBonDriver3*>
    add_compile_options(/GR)
    add_compile_definitions(
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        _CRT_SECURE_NO_WARNINGS
    )
endif()

set(OUTPUT_DIR "${CMAKE_BINARY_DIR}/bin")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${OUTPUT_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_RELEASE "${OUTPUT_DIR}")
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_DEBUG "${OUTPUT_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${OUTPUT_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_RELEASE "${OUTPUT_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY_DEBUG "${OUTPUT_DIR}")

# ---------------------------------------------------------------------------
# Core Hardware & Protocol Library (GPL-2.0)
# ---------------------------------------------------------------------------
add_library(xbox_isdbc_core STATIC
    src/core/logger.cpp
    src/core/logger.h
    src/core/usb_device.cpp
    src/core/usb_device.h
    src/core/dib0700.cpp
    src/core/dib0700.h
    src/core/tda18250.cpp
    src/core/tda18250.h
    src/core/mn88472.cpp
    src/core/mn88472.h
    src/core/tsmf_parser.cpp
    src/core/tsmf_parser.h
    src/core/config_ini.cpp
    src/core/config_ini.h
    src/core/scan_logic.cpp
    src/core/scan_logic.h
    src/core/xbox_tuner.cpp
    src/core/xbox_tuner.h
)

target_include_directories(xbox_isdbc_core PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(xbox_isdbc_core PUBLIC
    UNICODE
    _UNICODE
)

target_link_libraries(xbox_isdbc_core PUBLIC
    winusb
    setupapi
    advapi32
    ole32
    winmm
)

# ---------------------------------------------------------------------------
# BonDriver DLL (IBonDriver / IBonDriver2 / IBonDriver3, GPL-2.0)
# ---------------------------------------------------------------------------
add_library(BonDriver_XboxOne_ISDBC SHARED
    src/bondriver/IBonDriver.h
    src/bondriver/IBonDriver2.h
    src/bondriver/IBonDriver3.h
    src/bondriver/BonDriver.cpp
    src/bondriver/BonDriver.h
    src/bondriver/BonDriver.def
)

set_target_properties(BonDriver_XboxOne_ISDBC PROPERTIES
    PREFIX ""
    OUTPUT_NAME "BonDriver_XboxOne_ISDBC"
)

target_link_libraries(BonDriver_XboxOne_ISDBC PRIVATE
    xbox_isdbc_core
)

# ---------------------------------------------------------------------------
# CLI Scanner & Diagnostics Tool (GPL-2.0)
# ---------------------------------------------------------------------------
add_executable(xbox-isdbc-scan
    src/scanner/main.cpp
)

target_link_libraries(xbox-isdbc-scan PRIVATE
    xbox_isdbc_core
)

# ---------------------------------------------------------------------------
# Unit Tests
# ---------------------------------------------------------------------------
if(BUILD_TESTS)
    enable_testing()
    add_executable(xbox-isdbc-tests
        tests/unit_tests.cpp
    )
    target_link_libraries(xbox-isdbc-tests PRIVATE
        xbox_isdbc_core
    )
    add_dependencies(xbox-isdbc-tests BonDriver_XboxOne_ISDBC)
    add_test(NAME unit_tests
        COMMAND xbox-isdbc-tests "$<TARGET_FILE:BonDriver_XboxOne_ISDBC>"
    )
endif()

# ---------------------------------------------------------------------------
# Standalone CLI WinUSB Driver Helper (LGPL-3.0, links libwdi)
# ---------------------------------------------------------------------------
if(BUILD_DRIVER_INSTALLER)
    add_subdirectory(src/driver_installer)
endif()
