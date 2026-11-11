vcpkg_from_github(
        OUT_SOURCE_PATH SOURCE_PATH
        REPO docxlite/docxlite
        REF "v${VERSION}"
        SHA512 0
        HEAD_REF main
)

vcpkg_cmake_configure(
        SOURCE_PATH "${SOURCE_PATH}"
        OPTIONS
        -DDOCXLITE_BUILD_TESTS=OFF
        -DDOCXLITE_BUILD_EXAMPLES=OFF
        -DDOCXLITE_STRICT_WARNINGS=OFF
)

vcpkg_cmake_install()

vcpkg_cmake_config_fixup(
        PACKAGE_NAME DocxLite
        CONFIG_PATH lib/cmake/DocxLite
)

vcpkg_fixup_pkgconfig()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

if(EXISTS "${SOURCE_PATH}/LICENSE")
    vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
endif()