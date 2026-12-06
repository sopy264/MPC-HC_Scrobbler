vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO lipnitsk/libcue
    REF "v${VERSION}"
    SHA512 c080905dda6dd3f7d8b548bd134bffb58a7a18850b6b66500b3f25bac6235d297e9c87418b6ccc56a84a2b8d1d9a465fe94898e082f1d3665cd41735d4161b1c
    HEAD_REF master
)

vcpkg_find_acquire_program(BISON)
vcpkg_find_acquire_program(FLEX)

if(VCPKG_LIBRARY_LINKAGE STREQUAL "static")
    vcpkg_replace_string("${SOURCE_PATH}/libcue.h"
        "#define CUE_EXPORT __declspec(dllexport)"
        "#define CUE_EXPORT"
    )
endif()

vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt"
    "FLEX_TARGET(CueScanner\n\tcue_scanner.l\n\t\${CMAKE_BINARY_DIR}/cue_scanner.c)"
    "if(WIN32)\n\tSET(CUE_FLEX_FLAGS COMPILE_FLAGS \"--wincompat --nounistd\")\nendif()\nFLEX_TARGET(CueScanner\n\tcue_scanner.l\n\t\${CMAKE_BINARY_DIR}/cue_scanner.c\n\t\${CUE_FLEX_FLAGS})"
)

vcpkg_replace_string("${SOURCE_PATH}/CMakeLists.txt"
    "ADD_LIBRARY(cue \${CUE_SOURCES}"
    "if(MSVC)\n\tADD_DEFINITIONS(-D_CRT_SECURE_NO_WARNINGS -D_CRT_NONSTDC_NO_DEPRECATE -DYY_NO_UNISTD_H)\nendif()\nADD_LIBRARY(cue \${CUE_SOURCES}"
)

# Skip upstream test executables when building the library via vcpkg.
file(READ "${SOURCE_PATH}/CMakeLists.txt" cmakelists)
string(FIND "${cmakelists}" "ENABLE_TESTING()" testing_pos)
if(NOT testing_pos EQUAL -1)
    string(SUBSTRING "${cmakelists}" 0 "${testing_pos}" cmakelists)
    file(WRITE "${SOURCE_PATH}/CMakeLists.txt" "${cmakelists}")
endif()

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        "-DBISON_EXECUTABLE=${BISON}"
        "-DFLEX_EXECUTABLE=${FLEX}"
)

vcpkg_cmake_install()
vcpkg_fixup_pkgconfig()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/share")

vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
