# SPDX-License-Identifier: MIT
find_package(Qt6 REQUIRED COMPONENTS Test)

set(S ${PROJECT_SOURCE_DIR}/src)

add_executable(tst_terminal tst_terminal.cpp)
target_link_libraries(tst_terminal PRIVATE fuin_platform Qt6::Test)
add_test(NAME tst_terminal COMMAND tst_terminal)

add_executable(tst_icons tst_icons.cpp)
target_link_libraries(tst_icons PRIVATE Qt6::Gui Qt6::Test)
target_compile_definitions(tst_icons PRIVATE QT_NO_CAST_FROM_ASCII QT_NO_KEYWORDS
    FUIN_ICON_FONT="${PROJECT_SOURCE_DIR}/assets/fonts/FuinIcons.ttf"
    FUIN_ICON_LIST="${PROJECT_SOURCE_DIR}/assets/fonts/icons.txt"
    FUIN_QML_DIR="${PROJECT_SOURCE_DIR}/qml")
add_test(NAME tst_icons COMMAND tst_icons)
set_tests_properties(tst_icons PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(tst_dragdrop tst_dragdrop.cpp)
target_link_libraries(tst_dragdrop PRIVATE Qt6::Quick Qt6::Test)
target_compile_definitions(tst_dragdrop PRIVATE QT_NO_KEYWORDS FUIN_DRAGDROP_QML="${CMAKE_CURRENT_SOURCE_DIR}/dragdrop.qml")
add_test(NAME tst_dragdrop COMMAND tst_dragdrop)
set_tests_properties(tst_dragdrop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_library(fuin_core STATIC ${S}/fs/FileKind.cpp ${S}/fs/Search.cpp ${S}/app/Config.cpp ${S}/ai/SecretGuard.cpp)
target_include_directories(fuin_core PUBLIC ${S})
target_compile_definitions(fuin_core PUBLIC QT_NO_CAST_FROM_ASCII QT_NO_URL_CAST_FROM_STRING QT_NO_KEYWORDS)
target_compile_options(fuin_core PUBLIC ${FUIN_WARNING_FLAGS})
target_link_libraries(fuin_core PUBLIC Qt6::Core Qt6::Gui fuin_platform)

add_executable(tst_dirlister tst_dirlister.cpp)
target_link_libraries(tst_dirlister PRIVATE fuin_platform Qt6::Test)
add_test(NAME tst_dirlister COMMAND tst_dirlister)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # A user namespace lowers the inotify limits without root; skipped where unprivileged namespaces are off.
    # One instance for all DirListers, plus the one KDirWatch takes in KIO builds.
    if(FUIN_WITH_KIO)
        set(instances 2)
    else()
        set(instances 1)
    endif()
    add_test(NAME tst_dirlister_watchlimit COMMAND sh -c [=[
        unshare -Ur true 2>/dev/null || exit 77
        exec unshare -Ur sh -c 'echo "$1" >/proc/sys/user/max_inotify_instances && echo 2 >/proc/sys/user/max_inotify_watches && exec "$0" outOfWatches' "$@"
    ]=] sh $<TARGET_FILE:tst_dirlister> ${instances})
    set_tests_properties(tst_dirlister_watchlimit PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(tst_paths tst_paths.cpp)
target_link_libraries(tst_paths PRIVATE fuin_platform Qt6::Test)
add_test(NAME tst_paths COMMAND tst_paths)

add_executable(tst_recents tst_recents.cpp)
target_link_libraries(tst_recents PRIVATE fuin_platform Qt6::Test)
add_test(NAME tst_recents COMMAND tst_recents)

add_executable(tst_filejobs tst_filejobs.cpp)
target_link_libraries(tst_filejobs PRIVATE fuin_platform Qt6::Test)
add_test(NAME tst_filejobs COMMAND tst_filejobs)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # A 4 MiB tmpfs mounted in a user namespace, for a move across volumes and a full disk without root.
    set(volume ${CMAKE_CURRENT_BINARY_DIR}/small_volume)
    file(MAKE_DIRECTORY ${volume})
    add_test(NAME tst_filejobs_volumes COMMAND sh -c [=[
        unshare -Urm true 2>/dev/null || exit 77
        exec unshare -Urm sh -c 'mount -t tmpfs -o size=4m fuin "$1" && FUIN_TEST_SMALL_VOLUME="$1" exec "$0" crossVolumeMove diskFull' "$@"
    ]=] sh $<TARGET_FILE:tst_filejobs> ${volume})
    set_tests_properties(tst_filejobs_volumes PROPERTIES SKIP_RETURN_CODE 77)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND libssh_FOUND)
    add_executable(tst_sftp tst_sftp.cpp)
    target_link_libraries(tst_sftp PRIVATE fuin_platform Qt6::Network Qt6::Test)
    add_test(NAME tst_sftp COMMAND tst_sftp)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(tst_trash tst_trash.cpp)
    target_link_libraries(tst_trash PRIVATE fuin_platform Qt6::Test)
    add_test(NAME tst_trash COMMAND tst_trash)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(tst_thumbnailer tst_thumbnailer.cpp)
    target_link_libraries(tst_thumbnailer PRIVATE fuin_platform Qt6::Test)
    target_compile_definitions(tst_thumbnailer PRIVATE FUIN_VERSION="${PROJECT_VERSION}")
    add_test(NAME tst_thumbnailer COMMAND tst_thumbnailer)

    add_executable(bench_thumbnails bench_thumbnails.cpp)
    target_link_libraries(bench_thumbnails PRIVATE fuin_platform Qt6::Concurrent)
    add_test(NAME bench_thumbnails COMMAND bench_thumbnails)
    set_tests_properties(bench_thumbnails PROPERTIES LABELS bench TIMEOUT 600)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(tst_defaultapps tst_defaultapps.cpp)
    target_link_libraries(tst_defaultapps PRIVATE fuin_platform Qt6::Test)
    add_test(NAME tst_defaultapps COMMAND tst_defaultapps)
endif()

add_library(fuin_foldermodel STATIC ${S}/fs/FolderModel.cpp)
target_link_libraries(fuin_foldermodel PUBLIC fuin_core)

add_executable(tst_foldermodel tst_foldermodel.cpp)
target_link_libraries(tst_foldermodel PRIVATE fuin_foldermodel Qt6::Test)
add_test(NAME tst_foldermodel COMMAND tst_foldermodel)

add_executable(bench_foldermodel bench_foldermodel.cpp)
target_link_libraries(bench_foldermodel PRIVATE fuin_foldermodel)
add_test(NAME bench_foldermodel COMMAND bench_foldermodel)
set_tests_properties(bench_foldermodel PROPERTIES LABELS bench)

add_executable(tst_secretguard tst_secretguard.cpp)
target_link_libraries(tst_secretguard PRIVATE fuin_core Qt6::Test)
add_test(NAME tst_secretguard COMMAND tst_secretguard)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(tst_search tst_search.cpp)
    target_link_libraries(tst_search PRIVATE fuin_core Qt6::Test)
    add_test(NAME tst_search COMMAND tst_search)

    add_executable(bench_search bench_search.cpp)
    target_link_libraries(bench_search PRIVATE fuin_core)
    add_test(NAME bench_search COMMAND bench_search)
    set_tests_properties(bench_search PROPERTIES LABELS bench SKIP_RETURN_CODE 77 TIMEOUT 600)
endif()

add_executable(tst_config tst_config.cpp)
target_link_libraries(tst_config PRIVATE fuin_core Qt6::Test)
add_test(NAME tst_config COMMAND tst_config)

if(FUIN_WITH_PORTAL)
    add_executable(tst_portallook tst_portallook.cpp ${S}/portal/PortalLook.cpp)
    target_include_directories(tst_portallook PRIVATE ${S})
    target_compile_definitions(tst_portallook PRIVATE QT_NO_CAST_FROM_ASCII QT_NO_KEYWORDS)
    target_link_libraries(tst_portallook PRIVATE Qt6::Widgets Qt6::Test)
    add_test(NAME tst_portallook COMMAND tst_portallook)
    set_tests_properties(tst_portallook PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_QPA_PLATFORMTHEME=generic;QT_NO_XDG_DESKTOP_PORTAL=1")
endif()

add_executable(tst_placesmodel tst_placesmodel.cpp ${S}/fs/PlacesModel.cpp)
target_link_libraries(tst_placesmodel PRIVATE fuin_core Qt6::Test)
add_test(NAME tst_placesmodel COMMAND tst_placesmodel)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(tst_volumes tst_volumes.cpp ${S}/fs/PlacesModel.cpp)
    target_link_libraries(tst_volumes PRIVATE fuin_core Qt6::DBus Qt6::Test)
    add_test(NAME tst_volumes COMMAND tst_volumes)
endif()

add_library(fuin_inspector STATIC ${S}/preview/Inspector.cpp ${S}/preview/Parquet.cpp)
target_link_libraries(fuin_inspector PUBLIC fuin_core)

add_executable(tst_inspector tst_inspector.cpp)
target_link_libraries(tst_inspector PRIVATE fuin_inspector Qt6::Test)
target_compile_definitions(tst_inspector PRIVATE FUIN_TEST_DATA="${CMAKE_CURRENT_SOURCE_DIR}/data")
add_test(NAME tst_inspector COMMAND tst_inspector)
add_test(NAME tst_inspector_noduckdb COMMAND tst_inspector parquetRows)
set_tests_properties(tst_inspector_noduckdb PROPERTIES ENVIRONMENT "FUIN_DUCKDB_LIBRARY=${CMAKE_CURRENT_BINARY_DIR}/missing/libduckdb")

if(FUIN_BUILD_FUZZERS)
    add_executable(fuzz_parquet fuzz_parquet.cpp)
    target_link_libraries(fuzz_parquet PRIVATE fuin_inspector)
    target_link_options(fuzz_parquet PRIVATE -fsanitize=fuzzer)
endif()

add_test(NAME release_notes COMMAND ${PROJECT_SOURCE_DIR}/.github/scripts/release-notes.sh 0.1.0 ${PROJECT_SOURCE_DIR}/CHANGELOG.md)
set_tests_properties(release_notes PROPERTIES PASS_REGULAR_EXPRESSION "^First public release\\.\n")

# These need the app, which only builds with KIO until Clipboard and Launcher have native backends.
if(NOT FUIN_WITH_KIO)
    return()
endif()

if(FUIN_WITH_PORTAL)
    add_test(NAME smoke_portal
             COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/portal_startup.sh $<TARGET_FILE:fuin> ${PROJECT_SOURCE_DIR}/packaging/fuin.portal
                     ${CMAKE_CURRENT_BINARY_DIR}/smoke_portal)
    set_tests_properties(smoke_portal PROPERTIES LABELS smoke SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()

foreach(mode version context mcp)
    add_test(NAME smoke_${mode}
             COMMAND ${CMAKE_COMMAND} -DFUIN=$<TARGET_FILE:fuin> -DMODE=${mode} -DVERSION=${PROJECT_VERSION}
                     -DWORK=${CMAKE_CURRENT_BINARY_DIR}/smoke_${mode} -P ${CMAKE_CURRENT_SOURCE_DIR}/smoke.cmake)
    set_tests_properties(smoke_${mode} PROPERTIES LABELS smoke ENVIRONMENT QT_QPA_PLATFORM=offscreen)
endforeach()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(bench_startup bench_startup.cpp)
    add_test(NAME bench_startup COMMAND bench_startup $<TARGET_FILE:fuin>)
    set_tests_properties(bench_startup PROPERTIES LABELS bench TIMEOUT 300)
endif()
