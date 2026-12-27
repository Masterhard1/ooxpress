vcpkg_from_github(
        OUT_SOURCE_PATH SOURCE_PATH
        REPO Masterhard1/ooxpress
        # Commit of the v${VERSION} tag; tarball hash is stable for a commit archive
        REF "12025517da8ce8635f570faf3115bfd57373acc1"
        SHA512 bfa90e10eb1a8d36fa34ce1cfaa5186b6d02fad920133b1d639d5a098fc0d3cd6b0c2d11ca459090544c0143abda9bb0950548e89be47f0d2f7d7b0ac726852a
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