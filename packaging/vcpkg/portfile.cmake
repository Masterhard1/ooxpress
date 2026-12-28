vcpkg_from_github(
        OUT_SOURCE_PATH SOURCE_PATH
        REPO Masterhard1/ooxpress
        REF "v${VERSION}"
        SHA512 8e96babbc14d85b0d645bb6e60d1e526351d5b0c749e546c5b2f20c2813279e45c4df7613f710349819904de79f5d801a561a9736419345f938c052837ac42ca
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
    vcpkg_install_copyright(FILE_LIST
            "${SOURCE_PATH}/LICENSE"
            "${SOURCE_PATH}/vendor/pugixml/LICENSE"
            "${SOURCE_PATH}/vendor/miniz/LICENSE")
endif()