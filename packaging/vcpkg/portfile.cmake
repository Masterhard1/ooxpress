vcpkg_from_github(
        OUT_SOURCE_PATH SOURCE_PATH
        REPO Masterhard1/DocxLite
        REF "v${VERSION}"
        # Before publishing the port replace with the SHA512 of the release archive:
        # curl -LO https://github.com/Masterhard1/DocxLite/archive/refs/tags/v0.9.0.tar.gz
        # vcpkg hash DocxLite-0.9.0.tar.gz
        SHA512 0
        HEAD_REF main
)

vcpkg_cmake_configure(
        SOURCE_PATH "${SOURCE_PATH}"
        OPTIONS
        -DDOCXLITE_BUILD_TESTS=OFF
        -DDOCXLITE_BUILD_EXAMPLES=OFF
        -DDOCXLITE_BUILD_BENCHMARKS=OFF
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