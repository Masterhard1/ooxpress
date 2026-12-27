vcpkg_from_github(
        OUT_SOURCE_PATH SOURCE_PATH
        REPO Masterhard1/ooxpress
        REF "v${VERSION}"
        # Before publishing the port replace with the SHA512 of the release archive:
        # curl -LO https://github.com/Masterhard1/ooxpress/archive/refs/tags/v0.1.0-alpha.tar.gz
        # vcpkg hash ooxpress-0.1.0-alpha.tar.gz
        SHA512 0
        HEAD_REF main
)

vcpkg_cmake_configure(
        SOURCE_PATH "${SOURCE_PATH}"
        OPTIONS
        -DOOXPRESS_BUILD_TESTS=OFF
        -DOOXPRESS_BUILD_EXAMPLES=OFF
        -DOOXPRESS_BUILD_BENCHMARKS=OFF
        -DOOXPRESS_STRICT_WARNINGS=OFF
)

vcpkg_cmake_install()

vcpkg_cmake_config_fixup(
        PACKAGE_NAME ooxpress
        CONFIG_PATH lib/cmake/ooxpress
)

vcpkg_fixup_pkgconfig()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")

if(EXISTS "${SOURCE_PATH}/LICENSE")
    vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
endif()