include(FetchContent)

FetchContent_Declare(
    libwdi
    GIT_REPOSITORY https://github.com/pbatard/libwdi.git
    GIT_TAG        v1.5.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  __nonexistent_cmake_subdir__
)
FetchContent_MakeAvailable(libwdi)

set(LIBWDI_SRC_DIR "${libwdi_SOURCE_DIR}/libwdi")
set(WDI_OVERRIDE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/libwdi_override")
set(WDI_STAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/wdi_stage")
file(MAKE_DIRECTORY "${WDI_STAGE_DIR}")

# Patch libwdi.c at configure time for zero-WDK inbox WinUSB support
file(READ "${LIBWDI_SRC_DIR}/libwdi.c" _libwdi_c_src)

string(REPLACE
    "if ((driver_type < 0) || (driver_type >= WDI_USER) || (driver_info == NULL)) {\n\t\tr = WDI_ERROR_INVALID_PARAM;\n\t\tgoto out;\n\t}"
    "if ((driver_type < 0) || (driver_type >= WDI_USER) || (driver_info == NULL)) {\n\t\tr = WDI_ERROR_INVALID_PARAM;\n\t\tgoto out;\n\t}\n#if defined(INBOX_WINUSB_ONLY)\n\tif (driver_type == WDI_WINUSB) {\n\t\tmemset(driver_info, 0, sizeof(VS_FIXEDFILEINFO));\n\t\tdriver_info->dwSignature = 0xFEEF04BD;\n\t\tdriver_info->dwFileVersionMS = 0x000A0000;\n\t\tdriver_info->dwFileVersionLS = 0x00000000;\n\t\tmemcpy(&driver_version[driver_type], driver_info, sizeof(VS_FIXEDFILEINFO));\n\t\treturn WDI_SUCCESS;\n\t}\n#endif"
    _libwdi_c_src "${_libwdi_c_src}"
)

string(REPLACE
    "case WDI_WINUSB:\n#if defined(WDK_DIR)\n\t\treturn TRUE;"
    "case WDI_WINUSB:\n#if defined(WDK_DIR) || defined(INBOX_WINUSB_ONLY)\n\t\treturn TRUE;"
    _libwdi_c_src "${_libwdi_c_src}"
)

file(WRITE "${WDI_STAGE_DIR}/libwdi_patched.c" "${_libwdi_c_src}")

# Stage .inf.in and .cat.in templates (use our inbox-only winusb.inf.in / winusb.cat.in)
foreach(_tmpl IN ITEMS libusb0.inf.in libusbk.inf.in usbser.inf.in libusb0.cat.in libusbk.cat.in usbser.cat.in)
    configure_file("${LIBWDI_SRC_DIR}/${_tmpl}" "${WDI_STAGE_DIR}/${_tmpl}" COPYONLY)
endforeach()
configure_file("${WDI_OVERRIDE_DIR}/winusb.inf.in" "${WDI_STAGE_DIR}/winusb.inf.in" COPYONLY)
configure_file("${WDI_OVERRIDE_DIR}/winusb.cat.in" "${WDI_STAGE_DIR}/winusb.cat.in" COPYONLY)
configure_file("${WDI_OVERRIDE_DIR}/embedder.h" "${WDI_STAGE_DIR}/embedder.h" COPYONLY)
configure_file("${WDI_OVERRIDE_DIR}/embedder_files.h" "${WDI_STAGE_DIR}/embedder_files.h" COPYONLY)
configure_file("${LIBWDI_SRC_DIR}/embedder.c" "${WDI_STAGE_DIR}/embedder_staged.c" COPYONLY)

# 1. Helper executable embedded inside libwdi (installer_x64.exe)
add_executable(wdi_installer_x64
    "${LIBWDI_SRC_DIR}/installer.c"
)
set_target_properties(wdi_installer_x64 PROPERTIES
    OUTPUT_NAME "installer_x64"
    RUNTIME_OUTPUT_DIRECTORY "${WDI_STAGE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${WDI_STAGE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${WDI_STAGE_DIR}"
)
target_include_directories(wdi_installer_x64 PRIVATE
    "${WDI_OVERRIDE_DIR}"
    "${LIBWDI_SRC_DIR}"
)
target_compile_definitions(wdi_installer_x64 PRIVATE
    _CRT_SECURE_NO_WARNINGS
    ssize_t=SSIZE_T
    UNICODE
    _UNICODE
)
target_link_libraries(wdi_installer_x64 PRIVATE
    newdev
    setupapi
)

# 2. Resource embedder tool (embedder.exe)
add_executable(wdi_embedder
    "${WDI_STAGE_DIR}/embedder_staged.c"
)
target_include_directories(wdi_embedder PRIVATE
    "${WDI_STAGE_DIR}"
    "${WDI_OVERRIDE_DIR}"
    "${LIBWDI_SRC_DIR}"
)
target_compile_definitions(wdi_embedder PRIVATE
    _CRT_SECURE_NO_WARNINGS
    "INSTALLER_PATH_64=\"${WDI_STAGE_DIR}\""
    "INSTALLER_PATH_32=\"${WDI_STAGE_DIR}\""
)

# 3. Generate embedded.h from staged files
add_custom_command(
    OUTPUT "${WDI_STAGE_DIR}/embedded.h"
    COMMAND $<TARGET_FILE:wdi_embedder> embedded.h
    WORKING_DIRECTORY "${WDI_STAGE_DIR}"
    DEPENDS
        wdi_embedder
        wdi_installer_x64
        "${WDI_STAGE_DIR}/winusb.inf.in"
        "${WDI_STAGE_DIR}/winusb.cat.in"
    COMMENT "Generating libwdi embedded.h (inbox WinUSB)"
)

# 4. libwdi static library
add_library(libwdi_static STATIC
    "${WDI_STAGE_DIR}/libwdi_patched.c"
    "${LIBWDI_SRC_DIR}/libwdi_dlg.c"
    "${LIBWDI_SRC_DIR}/logging.c"
    "${LIBWDI_SRC_DIR}/pki.c"
    "${LIBWDI_SRC_DIR}/tokenizer.c"
    "${LIBWDI_SRC_DIR}/vid_data.c"
    "${WDI_STAGE_DIR}/embedded.h"
)
target_include_directories(libwdi_static PUBLIC
    "${LIBWDI_SRC_DIR}"
)
target_include_directories(libwdi_static PRIVATE
    "${WDI_OVERRIDE_DIR}"
    "${WDI_STAGE_DIR}"
    "${LIBWDI_SRC_DIR}"
)
target_compile_definitions(libwdi_static PRIVATE
    _LIB
    _CRT_SECURE_NO_WARNINGS
    ssize_t=SSIZE_T
    UNICODE
    _UNICODE
)
if(MSVC)
    target_compile_options(libwdi_static PRIVATE /W3)
endif()
target_link_libraries(libwdi_static PUBLIC
    setupapi
    newdev
    crypt32
    wintrust
    ole32
    shell32
    shlwapi
    advapi32
)

# 5. Standalone CLI WinUSB Driver Helper (invoked by install.bat / uninstall.bat)
add_executable(xbox-isdbc-driver
    main.cpp
    app.manifest
)
target_compile_definitions(xbox-isdbc-driver PRIVATE
    UNICODE
    _UNICODE
)
target_link_libraries(xbox-isdbc-driver PRIVATE
    libwdi_static
    setupapi
    newdev
    shell32
    cfgmgr32
)
if(MSVC)
    target_link_options(xbox-isdbc-driver PRIVATE /MANIFESTUAC:NO)
endif()
