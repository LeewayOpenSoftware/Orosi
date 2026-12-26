cmake_minimum_required(VERSION 3.16)

project(ntfslib_linux LANGUAGES C CXX)

include(CTest)

option(NTFSLIB_DEBUG "Enable verbose ntfslib diagnostics" OFF)
option(NTFSLIB_BUILD_FUSE "Build the FUSE/image-inspection frontend" ON)
option(
    NTFSLIB_STATIC_CXX_RUNTIME
    "Link GNU C++ support into Linux test executables to avoid loader-dominated startup"
    ON
)
option(
    NTFSLIB_SANITIZE
    "Build the library, the FUSE frontend and the tests under AddressSanitizer and UndefinedBehaviorSanitizer, with asserts kept"
    OFF
)

set(NTFSLIB_ROOT "${CMAKE_CURRENT_LIST_DIR}/..")

add_library(ntfslib_linux STATIC
    "${NTFSLIB_ROOT}/env/linux/linux.cpp"
    "${NTFSLIB_ROOT}/src/btree/directory/directory.cpp"
    "${NTFSLIB_ROOT}/src/btree/directory/editdir.cpp"
    "${NTFSLIB_ROOT}/src/btree/directory/find.cpp"
    "${NTFSLIB_ROOT}/src/btree/directory/get.cpp"
    "${NTFSLIB_ROOT}/src/btree/btree.cpp"
    "${NTFSLIB_ROOT}/src/check/check.cpp"
    "${NTFSLIB_ROOT}/src/capi/btree.cpp"
    "${NTFSLIB_ROOT}/src/capi/filerecord.cpp"
    "${NTFSLIB_ROOT}/src/capi/lfs.cpp"
    "${NTFSLIB_ROOT}/src/capi/mft.cpp"
    "${NTFSLIB_ROOT}/src/capi/volume.cpp"
    "${NTFSLIB_ROOT}/src/usn/journal.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/attributes/addattr.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/attributes/findattr.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/read/allocation.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/read/compression.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/read/copy.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/read/ea.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/read/reparse.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/read/security.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/read/streams.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/read/wof.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/basic.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/create.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/ea.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/filedata.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/filename.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/move.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/objectid.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/quota.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/reparse.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/write/streamrename.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/filerecord.cpp"
    "${NTFSLIB_ROOT}/src/filerecord/fixup.cpp"
    "${NTFSLIB_ROOT}/src/lfs/lfs.cpp"
    "${NTFSLIB_ROOT}/src/lfs/recovery.cpp"
    "${NTFSLIB_ROOT}/src/mft/get.cpp"
    "${NTFSLIB_ROOT}/src/mft/create.cpp"
    "${NTFSLIB_ROOT}/src/mft/mft.cpp"
    "${NTFSLIB_ROOT}/src/mft/namespace.cpp"
    "${NTFSLIB_ROOT}/src/NtfsIsNameInExpression.cpp"
    "${NTFSLIB_ROOT}/src/volume/metadata/attrdef.cpp"
    "${NTFSLIB_ROOT}/src/volume/metadata/bitmap.cpp"
    "${NTFSLIB_ROOT}/src/volume/metadata/upcase.cpp"
    "${NTFSLIB_ROOT}/src/volume/metadata/volume.cpp"
    "${NTFSLIB_ROOT}/src/volume/disk.cpp"
    "${NTFSLIB_ROOT}/src/volume/volume.cpp"
    "${NTFSLIB_ROOT}/src/util.cpp"
    "${NTFSLIB_ROOT}/src/verify/shape.cpp"
)

# The formatter is independent of the environment layer, so it builds here as
# its own target for host-side validation against ntfsprogs.
add_library(ntfslib_format_host STATIC
    "${NTFSLIB_ROOT}/src/format/bootsect.cpp"
    "${NTFSLIB_ROOT}/src/format/format.cpp"
    "${NTFSLIB_ROOT}/src/format/record.cpp"
    "${NTFSLIB_ROOT}/src/format/sysfiles.cpp"
    "${NTFSLIB_ROOT}/src/format/tables.cpp"
)
target_compile_features(ntfslib_format_host PUBLIC cxx_std_17)
target_compile_definitions(ntfslib_format_host PUBLIC
    NTFSLIB_PORTABLE=1
    _FILE_OFFSET_BITS=64
)
target_compile_options(ntfslib_format_host PUBLIC
    -fshort-wchar
    -Wall
    -Wextra
    -Wno-multichar
)
target_include_directories(ntfslib_format_host PUBLIC
    "${NTFSLIB_ROOT}/include/public"
    "${NTFSLIB_ROOT}/src/format"
)

target_compile_features(ntfslib_linux PUBLIC cxx_std_17)
target_compile_definitions(ntfslib_linux
    PUBLIC
        NTFSLIB_PORTABLE=1
        _FILE_OFFSET_BITS=64
)
if(NTFSLIB_DEBUG)
    target_compile_definitions(ntfslib_linux PRIVATE NTFSLIB_DEBUG=1)
endif()

# Shape invariants after each change (src/verify/shape.cpp), as in checked
# builds: a broken one is printed and asserted.
option(NTFSLIB_VERIFY_SHAPE "Verify record and index shapes after each change" OFF)
if(NTFSLIB_VERIFY_SHAPE)
    target_compile_definitions(ntfslib_linux PRIVATE NTFSLIB_VERIFY_SHAPE=1)
endif()

target_compile_options(ntfslib_linux PUBLIC
    -fshort-wchar
    -Wall
    -Wextra
    -Wno-multichar
)

target_include_directories(ntfslib_linux
    PUBLIC
        "${NTFSLIB_ROOT}/include/public"
        "${NTFSLIB_ROOT}/env/linux"
    PRIVATE
        "${NTFSLIB_ROOT}/include/internal"
)

# Sanitizers: one interface target carried PUBLIC by both libraries, so every
# executable that links them (the FUSE frontend, the tests) is instrumented
# and linked against the runtimes with the same flags, once. Undefined
# behaviour is fatal, not recovered, and -UNDEBUG keeps the library's ASSERTs
# live whatever the build type adds.
if(NTFSLIB_SANITIZE)
    add_library(ntfslib_sanitize INTERFACE)
    target_compile_options(ntfslib_sanitize INTERFACE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer
        -fno-sanitize-recover=undefined
        -UNDEBUG
    )
    target_link_options(ntfslib_sanitize INTERFACE
        -fsanitize=address,undefined
        -fno-omit-frame-pointer
        -fno-sanitize-recover=undefined
    )
    target_link_libraries(ntfslib_linux PUBLIC ntfslib_sanitize)
    target_link_libraries(ntfslib_format_host PUBLIC ntfslib_sanitize)
endif()

if(NTFSLIB_BUILD_FUSE)
    add_subdirectory(fuse)
endif()

if(BUILD_TESTING)
    add_executable(ntfslib_record_refresh_test tests/record_refresh.cpp)
    target_include_directories(ntfslib_record_refresh_test PRIVATE
        "${NTFSLIB_ROOT}/include/internal")
    target_link_libraries(ntfslib_record_refresh_test PRIVATE ntfslib_linux)
    add_test(NAME ntfslib_linux_record_refresh COMMAND ntfslib_record_refresh_test)

    add_executable(ntfslib_usa_stride_test tests/usa_stride.cpp)
    target_include_directories(ntfslib_usa_stride_test PRIVATE
        "${NTFSLIB_ROOT}/include/internal")
    target_link_libraries(ntfslib_usa_stride_test PRIVATE ntfslib_linux)
    add_test(NAME ntfslib_linux_usa_stride COMMAND ntfslib_usa_stride_test)

    add_executable(ntfslib_usa_stride_a4_test tests/usa_stride_a4.cpp)
    target_include_directories(ntfslib_usa_stride_a4_test PRIVATE
        "${NTFSLIB_ROOT}/include/internal")
    target_link_libraries(ntfslib_usa_stride_a4_test PRIVATE ntfslib_linux)
    add_test(
        NAME ntfslib_linux_usa_stride_a4
        COMMAND ntfslib_usa_stride_a4_test
            "${CMAKE_CURRENT_LIST_DIR}/tests/fixtures/server2025-4kn"
    )

    add_executable(ntfslib_pool_new_test tests/pool_new.cpp)
    target_include_directories(ntfslib_pool_new_test PRIVATE
        "${NTFSLIB_ROOT}/include/internal")
    target_link_libraries(ntfslib_pool_new_test PRIVATE ntfslib_linux)
    add_test(NAME ntfslib_linux_pool_new COMMAND ntfslib_pool_new_test)

    add_executable(ntfslib_cache_late_install_test
        tests/cache_late_install.cpp
    )
    target_compile_features(ntfslib_cache_late_install_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_cache_late_install_test PRIVATE -Wall -Wextra)
    add_test(NAME ntfslib_linux_cache_late_install COMMAND ntfslib_cache_late_install_test)

    add_executable(ntfslib_format_image
        tests/format_image.cpp
    )
    target_link_libraries(ntfslib_format_image PRIVATE ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_format_image_512
        COMMAND ntfslib_format_image
            "${CMAKE_CURRENT_BINARY_DIR}/format_image_512.img" 64 4096 SECT512 512
    )
    add_test(
        NAME ntfslib_linux_format_image_4kn
        COMMAND ntfslib_format_image
            "${CMAKE_CURRENT_BINARY_DIR}/format_image_4kn.img" 64 4096 SECT4KN 4096
    )

    add_executable(ntfslib_posix_bench
        tests/posix_bench.cpp
    )
    target_compile_features(ntfslib_posix_bench PRIVATE cxx_std_17)
    target_compile_options(ntfslib_posix_bench PRIVATE
        -Wall
        -Wextra
    )

    add_executable(ntfslib_resident_update_test
        tests/resident_update.cpp
    )
    target_compile_features(ntfslib_resident_update_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_resident_update_test PRIVATE
        -Wall
        -Wextra
    )
    target_include_directories(ntfslib_resident_update_test PRIVATE
        "${NTFSLIB_ROOT}/include/internal"
    )
    target_link_libraries(ntfslib_resident_update_test PRIVATE ntfslib_linux)
    add_test(
        NAME ntfslib_linux_resident_update
        COMMAND ntfslib_resident_update_test
    )

    add_executable(ntfslib_security_rollback_test
        tests/security_rollback.cpp
    )
    target_compile_features(ntfslib_security_rollback_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_security_rollback_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_libraries(ntfslib_security_rollback_test PRIVATE
        ntfslib_linux
        ntfslib_format_host
    )
    add_test(
        NAME ntfslib_linux_security_rollback
        COMMAND ntfslib_security_rollback_test
    )

    add_executable(ntfslib_secure_insert_4kn_test
        tests/secure_insert_repro.cpp
    )
    target_compile_features(ntfslib_secure_insert_4kn_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_secure_insert_4kn_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_libraries(ntfslib_secure_insert_4kn_test PRIVATE ntfslib_linux ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_secure_insert_4kn
        COMMAND ntfslib_secure_insert_4kn_test
            "${CMAKE_CURRENT_BINARY_DIR}/secure_insert_4kn.img" 4096 fmt 1 40
    )
    add_test(
        NAME ntfslib_linux_secure_insert_4kn_64k
        COMMAND ntfslib_secure_insert_4kn_test
            "${CMAKE_CURRENT_BINARY_DIR}/secure_insert_4kn_64k.img" 4096 fmt 16 40
    )

    # The index walk of the checker on hand-built nodes: a split cut short is
    # trimmed, not reset. It includes check.cpp to reach the walk.
    add_executable(ntfslib_check_split_trim_test
        tests/check_split_trim.cpp
    )
    target_compile_features(ntfslib_check_split_trim_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_check_split_trim_test PRIVATE
        -Wall
        -Wextra
    )
    target_include_directories(ntfslib_check_split_trim_test PRIVATE
        "${NTFSLIB_ROOT}/include/internal"
    )
    target_link_libraries(ntfslib_check_split_trim_test PRIVATE ntfslib_linux)
    add_test(
        NAME ntfslib_linux_check_split_trim
        COMMAND ntfslib_check_split_trim_test
    )

    add_executable(ntfslib_size_persist_times_test
        tests/size_persist_times.cpp
    )
    target_compile_features(ntfslib_size_persist_times_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_size_persist_times_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_libraries(ntfslib_size_persist_times_test PRIVATE ntfslib_linux ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_size_persist_times
        COMMAND ntfslib_size_persist_times_test
    )

    add_executable(ntfslib_mft_mirror_fallback_test
        tests/mft_mirror_fallback.cpp
    )
    target_compile_features(ntfslib_mft_mirror_fallback_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_mft_mirror_fallback_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_libraries(ntfslib_mft_mirror_fallback_test PRIVATE ntfslib_linux ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_mft_mirror_fallback
        COMMAND ntfslib_mft_mirror_fallback_test
    )

    add_executable(ntfslib_corrupt_runlist_dirty_test
        tests/corrupt_runlist_dirty.cpp
    )
    target_compile_features(ntfslib_corrupt_runlist_dirty_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_corrupt_runlist_dirty_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_libraries(ntfslib_corrupt_runlist_dirty_test PRIVATE ntfslib_linux ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_corrupt_runlist_dirty
        COMMAND ntfslib_corrupt_runlist_dirty_test
    )

    add_executable(ntfslib_lost_write_dirty_test
        tests/lost_write_dirty.cpp
    )
    target_compile_features(ntfslib_lost_write_dirty_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_lost_write_dirty_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_libraries(ntfslib_lost_write_dirty_test PRIVATE ntfslib_linux ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_lost_write_dirty
        COMMAND ntfslib_lost_write_dirty_test
    )

    add_executable(ntfslib_refused_commit_test
        tests/refused_commit.cpp
    )
    target_compile_features(ntfslib_refused_commit_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_refused_commit_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_options(ntfslib_refused_commit_test PRIVATE
        -Wl,--wrap=NtfsCommitRangeContext
        -Wl,--wrap=NtfsFlushVolumeContext
    )
    target_link_libraries(ntfslib_refused_commit_test PRIVATE ntfslib_linux ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_refused_commit
        COMMAND ntfslib_refused_commit_test
    )

    add_executable(ntfslib_clean_check_after_lost_write_test
        tests/clean_check_after_lost_write.cpp
    )
    target_compile_features(ntfslib_clean_check_after_lost_write_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_clean_check_after_lost_write_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_libraries(ntfslib_clean_check_after_lost_write_test PRIVATE ntfslib_linux ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_clean_check_after_lost_write
        COMMAND ntfslib_clean_check_after_lost_write_test
    )

    add_executable(ntfslib_lookup_index_cache_test
        tests/lookup_index_cache.cpp
    )
    target_compile_features(ntfslib_lookup_index_cache_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_lookup_index_cache_test PRIVATE
        -Wall
        -Wextra
    )
    target_link_libraries(ntfslib_lookup_index_cache_test PRIVATE ntfslib_linux ntfslib_format_host)
    add_test(
        NAME ntfslib_linux_lookup_index_cache
        COMMAND ntfslib_lookup_index_cache_test
    )

    add_executable(ntfslib_lznt1_roundtrip_test
        tests/lznt1_roundtrip.cpp
    )
    target_compile_features(ntfslib_lznt1_roundtrip_test PRIVATE cxx_std_17)
    target_compile_options(ntfslib_lznt1_roundtrip_test PRIVATE
        -Wall
        -Wextra
    )
    target_include_directories(ntfslib_lznt1_roundtrip_test PRIVATE
        "${NTFSLIB_ROOT}/include/internal"
    )
    target_link_libraries(ntfslib_lznt1_roundtrip_test PRIVATE ntfslib_linux)
    add_test(
        NAME ntfslib_linux_lznt1_roundtrip
        COMMAND ntfslib_lznt1_roundtrip_test
    )
endif()

if(BUILD_TESTING AND NTFSLIB_BUILD_FUSE)
    find_program(MKNTFS_EXECUTABLE NAMES mkntfs mkfs.ntfs)
    find_program(NTFSCP_EXECUTABLE NAMES ntfscp)
    find_program(NTFSTRUNCATE_EXECUTABLE NAMES ntfstruncate)
    find_program(NTFSLS_EXECUTABLE NAMES ntfsls)
    find_program(NTFSLABEL_EXECUTABLE NAMES ntfslabel)
    find_program(NTFSFIX_EXECUTABLE NAMES ntfsfix)
    find_program(NTFSINFO_EXECUTABLE NAMES ntfsinfo)
    find_program(NTFSCAT_EXECUTABLE NAMES ntfscat)
    find_program(NTFSCLUSTER_EXECUTABLE NAMES ntfscluster)
    find_program(NTFS3G_EXECUTABLE NAMES ntfs-3g)
    find_program(FUSERMOUNT3_EXECUTABLE NAMES fusermount3)
    find_program(NTFSSECAUDIT_EXECUTABLE NAMES ntfssecaudit)
    find_program(FAKEROOT_EXECUTABLE NAMES fakeroot)
    find_program(XXD_EXECUTABLE NAMES xxd)
    find_library(WIM_LIBRARY NAMES wim libwim.so.15)
    set(_ntfslib_format_4k_reference "")
    if(NTFSFIX_EXECUTABLE)
        set(_ntfslib_format_4k_reference "${NTFSFIX_EXECUTABLE}")
    endif()
    add_test(
        NAME ntfslib_linux_format_4k
        COMMAND /bin/sh
            "${CMAKE_CURRENT_LIST_DIR}/tests/format_4k_smoke.sh"
            "$<TARGET_FILE:ntfslib_fuse>"
            ${_ntfslib_format_4k_reference}
    )
    add_test(
        NAME ntfslib_linux_replace_4k
        COMMAND /bin/sh
            "${CMAKE_CURRENT_LIST_DIR}/tests/replace_4k_smoke.sh"
            "$<TARGET_FILE:ntfslib_fuse>")
    add_test(
        NAME ntfslib_linux_index_block_count
        COMMAND /bin/sh
            "${CMAKE_CURRENT_LIST_DIR}/tests/index_block_count_smoke.sh"
            "$<TARGET_FILE:ntfslib_fuse>")
    add_test(
        NAME ntfslib_linux_format_4k_entry_header
        COMMAND /bin/sh
            "${CMAKE_CURRENT_LIST_DIR}/tests/format_entry_header_smoke.sh"
            "$<TARGET_FILE:ntfslib_fuse>"
    )
    if(WIM_LIBRARY)
        add_executable(ntfslib_wof_fixture
            tests/wof_fixture.cpp
        )
        target_compile_features(ntfslib_wof_fixture PRIVATE cxx_std_17)
        target_compile_options(ntfslib_wof_fixture PRIVATE
            -Wall
            -Wextra
        )
        target_link_libraries(ntfslib_wof_fixture PRIVATE "${WIM_LIBRARY}")
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSCP_EXECUTABLE AND
       NTFSTRUNCATE_EXECUTABLE AND
       NTFSLS_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSINFO_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_image_smoke
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/image_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSLIB_ROOT}/../../../../README.md"
                "${NTFSLIB_ROOT}/env/fl/CMakeLists.txt"
                "${NTFSLIB_ROOT}/env/fl/ntfs_fl.h"
                "${NTFSTRUNCATE_EXECUTABLE}"
                "${NTFSLS_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
        )
    endif()
    if(MKNTFS_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_grow_fragmented_index
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/grow_fragmented_index_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSLABEL_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_label_write
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/label_write_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSLABEL_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        add_library(ntfslib_cut_writes MODULE "${CMAKE_CURRENT_LIST_DIR}/tests/cut_writes.c")
        target_link_libraries(ntfslib_cut_writes PRIVATE ${CMAKE_DL_LIBS})
        add_test(
            NAME ntfslib_linux_replace_file
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/replace_file_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "$<TARGET_FILE:ntfslib_cut_writes>"
        )
        set_tests_properties(
            ntfslib_linux_replace_file
            PROPERTIES TIMEOUT 300
        )
        add_test(
            NAME ntfslib_linux_lost_parts
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/lost_parts_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "$<TARGET_FILE:ntfslib_cut_writes>"
        )
        set_tests_properties(
            ntfslib_linux_lost_parts
            PROPERTIES TIMEOUT 300
        )
        add_test(
            NAME ntfslib_linux_system_indexes
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/system_indexes_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "$<TARGET_FILE:ntfslib_cut_writes>"
        )
        set_tests_properties(
            ntfslib_linux_system_indexes
            PROPERTIES TIMEOUT 300
        )
        add_test(
            NAME ntfslib_linux_nameless_files
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/nameless_files_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "$<TARGET_FILE:ntfslib_cut_writes>"
        )
        set_tests_properties(
            ntfslib_linux_nameless_files
            PROPERTIES TIMEOUT 300
        )
        add_test(
            NAME ntfslib_linux_own_record_list
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/own_record_list_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_own_record_list
            PROPERTIES TIMEOUT 300
        )
        if(NTFSCP_EXECUTABLE AND NTFSCAT_EXECUTABLE)
            add_test(
                NAME ntfslib_linux_make_link_indexes
                COMMAND /bin/sh
                    "${CMAKE_CURRENT_LIST_DIR}/tests/make_link_indexes_smoke.sh"
                    "$<TARGET_FILE:ntfslib_fuse>"
                    "${MKNTFS_EXECUTABLE}"
                    "${NTFSCP_EXECUTABLE}"
                    "$<TARGET_FILE:ntfslib_cut_writes>"
            )
            add_test(
                NAME ntfslib_linux_log_repair
                COMMAND /bin/sh
                    "${CMAKE_CURRENT_LIST_DIR}/tests/log_repair_smoke.sh"
                    "$<TARGET_FILE:ntfslib_fuse>"
                    "${MKNTFS_EXECUTABLE}"
                    "${NTFSCP_EXECUTABLE}"
                    "${NTFSCAT_EXECUTABLE}"
                    "$<TARGET_FILE:ntfslib_cut_writes>"
            )
            set_tests_properties(
                ntfslib_linux_log_repair
                PROPERTIES TIMEOUT 300
            )
        endif()
        add_test(
            NAME ntfslib_linux_empty_index_leaf
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/empty_index_leaf_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "$<TARGET_FILE:ntfslib_cut_writes>"
        )
        set_tests_properties(
            ntfslib_linux_empty_index_leaf
            PROPERTIES TIMEOUT 600
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSCP_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_data_write
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/data_write_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        if(NTFSINFO_EXECUTABLE AND
           NTFSCLUSTER_EXECUTABLE)
            add_test(
                NAME ntfslib_linux_usn
                COMMAND /bin/sh
                    "${CMAKE_CURRENT_LIST_DIR}/tests/usn_smoke.sh"
                    "$<TARGET_FILE:ntfslib_fuse>"
                    "${MKNTFS_EXECUTABLE}"
                    "${NTFSCP_EXECUTABLE}"
                    "${NTFSCAT_EXECUTABLE}"
                    "${NTFSFIX_EXECUTABLE}"
                    "${NTFSINFO_EXECUTABLE}"
            )
            add_test(
                NAME ntfslib_linux_ads
                COMMAND /bin/sh
                    "${CMAKE_CURRENT_LIST_DIR}/tests/ads_smoke.sh"
                    "$<TARGET_FILE:ntfslib_fuse>"
                    "${MKNTFS_EXECUTABLE}"
                    "${NTFSCP_EXECUTABLE}"
                    "${NTFSCAT_EXECUTABLE}"
                    "${NTFSFIX_EXECUTABLE}"
                    "${NTFSINFO_EXECUTABLE}"
                    "${NTFSCLUSTER_EXECUTABLE}"
            )
            add_test(
                NAME ntfslib_linux_ea_write
                COMMAND /bin/sh
                    "${CMAKE_CURRENT_LIST_DIR}/tests/ea_write_smoke.sh"
                    "$<TARGET_FILE:ntfslib_fuse>"
                    "${MKNTFS_EXECUTABLE}"
                    "${NTFSCP_EXECUTABLE}"
                    "${NTFSCAT_EXECUTABLE}"
                    "${NTFSINFO_EXECUTABLE}"
                    "${NTFSFIX_EXECUTABLE}"
            )
            if(XXD_EXECUTABLE)
                add_test(
                    NAME ntfslib_linux_reparse_write
                    COMMAND /bin/sh
                        "${CMAKE_CURRENT_LIST_DIR}/tests/reparse_write_smoke.sh"
                        "$<TARGET_FILE:ntfslib_fuse>"
                        "${MKNTFS_EXECUTABLE}"
                        "${NTFSCP_EXECUTABLE}"
                        "${NTFSCAT_EXECUTABLE}"
                        "${NTFSINFO_EXECUTABLE}"
                        "${NTFSFIX_EXECUTABLE}"
                        "${XXD_EXECUTABLE}"
                )
            endif()
        endif()
        add_test(
            NAME ntfslib_linux_missing_link_index
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/missing_link_index_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_growth_write
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/growth_write_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_full_base_growth
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/full_base_growth_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_truncate
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/truncate_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSLS_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSINFO_EXECUTABLE AND
       NTFSFIX_EXECUTABLE AND
       NTFS3G_EXECUTABLE AND
       FUSERMOUNT3_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_create
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/create_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSLS_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
                "${NTFS3G_EXECUTABLE}"
                "${FUSERMOUNT3_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_create
            PROPERTIES SKIP_RETURN_CODE 77
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSLS_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSINFO_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_namespace
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/namespace_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSLS_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_namespace
            PROPERTIES TIMEOUT 600
        )
        add_test(
            NAME ntfslib_linux_unlink
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/unlink_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSLS_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFS3G_EXECUTABLE AND
       FUSERMOUNT3_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSCLUSTER_EXECUTABLE AND
       NTFSINFO_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_sparse_write
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/sparse_write_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFS3G_EXECUTABLE}"
                "${FUSERMOUNT3_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
                "${NTFSCLUSTER_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_sparse_write
            PROPERTIES SKIP_RETURN_CODE 77
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFS3G_EXECUTABLE AND
       FUSERMOUNT3_EXECUTABLE AND
       NTFSLS_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_mount_write
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/mount_write_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFS3G_EXECUTABLE}"
                "${FUSERMOUNT3_EXECUTABLE}"
                "${NTFSLS_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_mount_write
            PROPERTIES SKIP_RETURN_CODE 77
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       FUSERMOUNT3_EXECUTABLE AND
       NTFSLS_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_index_spill
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/index_spill_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${FUSERMOUNT3_EXECUTABLE}"
                "${NTFSLS_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_index_spill
            PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSCP_EXECUTABLE AND
       NTFSLS_EXECUTABLE AND
       NTFSCAT_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_fuzz
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/fuzz_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSLS_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_fuzz
            PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFS3G_EXECUTABLE AND
       FUSERMOUNT3_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_crash_consistency
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/crash_consistency_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFS3G_EXECUTABLE}"
                "${FUSERMOUNT3_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_crash_consistency
            PROPERTIES SKIP_RETURN_CODE 77
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFS3G_EXECUTABLE AND
       FUSERMOUNT3_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSINFO_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_compressed_write
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/compressed_write_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFS3G_EXECUTABLE}"
                "${FUSERMOUNT3_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_compressed_write
            PROPERTIES SKIP_RETURN_CODE 77
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSCP_EXECUTABLE AND
       NTFS3G_EXECUTABLE AND
       FUSERMOUNT3_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_security_write
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/security_write_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFS3G_EXECUTABLE}"
                "${FUSERMOUNT3_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        set_tests_properties(
            ntfslib_linux_security_write
            PROPERTIES SKIP_RETURN_CODE 77
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSCP_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSFIX_EXECUTABLE AND
       NTFSINFO_EXECUTABLE AND
       XXD_EXECUTABLE AND
       WIM_LIBRARY)
        add_test(
            NAME ntfslib_linux_wof
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/wof_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "$<TARGET_FILE:ntfslib_wof_fixture>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
                "${XXD_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSCP_EXECUTABLE AND
       NTFSINFO_EXECUTABLE AND
       NTFSFIX_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_basic_info
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/basic_info_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_dirty_log_readonly
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/dirty_log_readonly_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_log11_replay
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/log11_replay_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_legacy_record
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/legacy_record_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSINFO_EXECUTABLE}"
                "${NTFSFIX_EXECUTABLE}"
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSCP_EXECUTABLE AND
       NTFSCAT_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_startup_repair
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/startup_repair_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
    endif()
    if(MKNTFS_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_check_claim
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/check_claim_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_verify_shape
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/verify_shape_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_check_attrlist
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/check_attrlist_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_check_attrlist_rebuild
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/check_attrlist_rebuild_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_data_mapping_spill
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/data_mapping_spill_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_check_shape
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/check_shape_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_check_crosslink
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/check_crosslink_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_check_damaged_attribute
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/check_damaged_attribute_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_check_mft_growth
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/check_mft_growth_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
        )
        add_test(
            NAME ntfslib_linux_check_stale_extension
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/check_stale_extension_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
        )
    endif()
    if(MKNTFS_EXECUTABLE AND
       NTFSCP_EXECUTABLE AND
       NTFSCAT_EXECUTABLE AND
       NTFSSECAUDIT_EXECUTABLE AND
       FAKEROOT_EXECUTABLE AND
       XXD_EXECUTABLE)
        add_test(
            NAME ntfslib_linux_security
            COMMAND /bin/sh
                "${CMAKE_CURRENT_LIST_DIR}/tests/security_smoke.sh"
                "$<TARGET_FILE:ntfslib_fuse>"
                "${MKNTFS_EXECUTABLE}"
                "${NTFSCP_EXECUTABLE}"
                "${NTFSCAT_EXECUTABLE}"
                "${NTFSSECAUDIT_EXECUTABLE}"
                "${FAKEROOT_EXECUTABLE}"
                "${XXD_EXECUTABLE}"
        )
    endif()
    add_test(
        NAME ntfslib_linux_case_sensitive
        COMMAND /bin/sh
            "${CMAKE_CURRENT_LIST_DIR}/tests/case_sensitive_smoke.sh"
            "$<TARGET_FILE:ntfslib_fuse>"
    )
endif()
