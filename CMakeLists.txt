# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.22)
project(fuin VERSION 0.3.1 DESCRIPTION "Keyboard-first, AI-aware file manager (KIO + Qt Quick)" LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

option(FUIN_WITH_PARQUET "Parquet preview via Apache Arrow C++" ON)
option(FUIN_WITH_SYNTAX "Syntax highlighting via KSyntaxHighlighting" ON)
option(FUIN_WITH_SFTP "sftp:// in every build through libssh (KIO builds use it instead of KIO's sftp worker)" ON)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  option(FUIN_WITH_KIO "File system and launching through KDE Frameworks (KIO)" ON)
  option(FUIN_WITH_PORTAL "Serve the xdg-desktop-portal file chooser (fuin --portal)" ON)
endif()
option(FUIN_BUILD_TESTS "FolderModel tests and listing benchmark (CTest)" OFF)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(FUIN_WITH_KIO OFF CACHE BOOL "KDE Frameworks are Linux-only in Fūin" FORCE)
endif()

find_package(Qt6 6.6 REQUIRED COMPONENTS Core Gui Widgets Qml Quick QuickControls2 Concurrent Network LinguistTools)
qt_standard_project_setup(REQUIRES 6.6)

if(MSVC)
  set(FUIN_WARNING_FLAGS /W4)
else()
  set(FUIN_WARNING_FLAGS -Wall -Wextra -Wpedantic)
endif()

# Platform layer: interfaces in src/platform/, one backend compiled per build (no runtime plugins).
add_library(fuin_platform STATIC src/platform/Terminal.cpp src/platform/FileEntry.cpp src/platform/DirLister.cpp
  src/platform/FileJobRunner.cpp src/platform/RemoteFs.cpp src/platform/Recents.cpp src/platform/Volumes.cpp
  src/platform/Thumbnailer.cpp src/platform/Paths.cpp)
if(WIN32)
  target_sources(fuin_platform PRIVATE src/platform/win/DirLister.cpp src/platform/win/FileCopy.cpp src/platform/win/Trash.cpp
    src/platform/win/Smb.cpp src/platform/win/Recents.cpp src/platform/win/Volumes.cpp src/platform/win/DefaultApps.cpp
    src/platform/win/Thumbnailer.cpp)
  target_link_libraries(fuin_platform PRIVATE mpr shell32 shlwapi ole32 uuid)
elseif(APPLE)
  enable_language(OBJCXX)
  target_sources(fuin_platform PRIVATE src/platform/mac/DirLister.cpp src/platform/mac/FileCopy.cpp src/platform/mac/Trash.cpp
    src/platform/mac/Smb.cpp src/platform/mac/Recents.cpp src/platform/mac/Volumes.cpp src/platform/mac/DefaultApps.cpp
    src/platform/mac/Thumbnailer.mm)
  target_link_libraries(fuin_platform PRIVATE "-framework CoreServices" "-framework NetFS" "-framework DiskArbitration"
    "-framework Foundation" "-framework QuickLookThumbnailing")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_sources(fuin_platform PRIVATE src/platform/linux/DirLister.cpp src/platform/linux/FileCopy.cpp src/platform/linux/Trash.cpp
    src/platform/linux/Recents.cpp src/platform/linux/Volumes.cpp src/platform/linux/DefaultApps.cpp
    src/platform/linux/Thumbnailer.cpp)
  find_package(Qt6 REQUIRED COMPONENTS DBus)
  target_link_libraries(fuin_platform PRIVATE Qt6::DBus)
endif()
target_include_directories(fuin_platform PUBLIC src)
target_compile_definitions(fuin_platform PUBLIC QT_NO_CAST_FROM_ASCII QT_NO_URL_CAST_FROM_STRING QT_NO_KEYWORDS)
target_compile_definitions(fuin_platform PRIVATE FUIN_VERSION="${PROJECT_VERSION}")
target_compile_options(fuin_platform PRIVATE ${FUIN_WARNING_FLAGS})
target_link_libraries(fuin_platform PUBLIC Qt6::Core Qt6::Gui PRIVATE Qt6::Concurrent)
target_sources(fuin_platform PRIVATE src/platform/FileEntry.h src/platform/DirLister.h src/platform/DirListerBackend.h
  src/platform/RemoteFs.h src/platform/Recents.h src/platform/DirWatch.h src/platform/FileJobRunner.h src/platform/FileJobsBackend.h src/platform/Trash.h src/platform/TrashBackend.h src/platform/Clipboard.h src/platform/Launcher.h
  src/platform/DefaultApps.h src/platform/Volumes.h src/platform/Thumbnailer.h src/platform/ThumbnailerBackend.h src/platform/Paths.h)
if(FUIN_WITH_SFTP)
  find_package(libssh 0.11 CONFIG QUIET)
  if(libssh_FOUND)
    target_sources(fuin_platform PRIVATE src/platform/sftp/SftpFs.cpp)
    target_link_libraries(fuin_platform PRIVATE ssh)
    target_compile_definitions(fuin_platform PUBLIC FUIN_WITH_SFTP)
    message(STATUS "SFTP: libssh ${libssh_VERSION}")
  else()
    message(STATUS "SFTP: disabled (libssh 0.11 or newer not found)")
  endif()
endif()

if(NOT FUIN_WITH_KIO)
  # shortcut: the app still needs KIO for Clipboard and Launcher::open/openWithDialog, which have no native backends yet;
  # only the platform layer and the tests that do not need the app build.
  message(STATUS "FUIN_WITH_KIO=OFF: building the platform layer and tests only")
  if(FUIN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
  endif()
  return()
endif()

# KDE's find modules (LibMount, UDev) are needed by KF6KIO's package config, which pulls in KF6Solid.
find_package(ECM 6.0 NO_MODULE QUIET)
if(ECM_FOUND)
  list(APPEND CMAKE_MODULE_PATH ${ECM_MODULE_PATH} ${ECM_FIND_MODULE_DIR})
endif()
find_package(KF6KIO 6.0 REQUIRED)
find_package(KF6CoreAddons 6.0 REQUIRED)
find_package(KF6Config 6.0 REQUIRED)
target_compile_definitions(fuin_platform PUBLIC FUIN_WITH_KIO)
target_sources(fuin_platform PRIVATE src/platform/kio/DirLister.cpp
  src/platform/kio/FileJobRunner.cpp src/platform/kio/Trash.cpp src/platform/kio/Clipboard.cpp
  src/platform/kio/Launcher.cpp)
target_link_libraries(fuin_platform PUBLIC KF6::KIOCore PRIVATE KF6::KIOGui KF6::KIOWidgets KF6::CoreAddons KF6::ConfigCore)

add_executable(fuin
  src/main.cpp
  src/app/Config.cpp src/app/Theme.cpp src/app/AppInfo.cpp src/app/DefaultAppsModel.cpp src/app/IconProvider.cpp
  src/fs/FileKind.cpp src/fs/FolderModel.cpp src/fs/FileOps.cpp src/fs/PlacesModel.cpp src/fs/ThumbnailProvider.cpp
  src/preview/Inspector.cpp src/preview/Previewer.cpp src/preview/CodeHighlighter.cpp
  src/ai/SecretGuard.cpp src/ai/ContextPacker.cpp src/ai/McpServer.cpp
  src/ipc/Ipc.cpp
)
if(WIN32)
  target_sources(fuin PRIVATE src/app/fuin.manifest)
endif()
target_compile_definitions(fuin PRIVATE FUIN_VERSION="${PROJECT_VERSION}" QT_NO_CAST_FROM_ASCII QT_NO_URL_CAST_FROM_STRING QT_NO_KEYWORDS)
target_compile_options(fuin PRIVATE ${FUIN_WARNING_FLAGS})
target_link_libraries(fuin PRIVATE fuin_platform
  Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Qml Qt6::Quick Qt6::QuickControls2 Qt6::Concurrent Qt6::Network)

if(FUIN_WITH_SYNTAX)
  find_package(KF6SyntaxHighlighting 6.0)
  if(KF6SyntaxHighlighting_FOUND)
    target_link_libraries(fuin PRIVATE KF6::SyntaxHighlighting)
    target_compile_definitions(fuin PRIVATE FUIN_HAVE_KSYNTAX)
  endif()
endif()

if(FUIN_WITH_PARQUET)
  find_package(Arrow CONFIG QUIET)
  find_package(Parquet CONFIG QUIET)
  if(Arrow_FOUND AND Parquet_FOUND)
    target_link_libraries(fuin PRIVATE Parquet::parquet_shared Arrow::arrow_shared)
    target_compile_definitions(fuin PRIVATE FUIN_HAVE_PARQUET)
    message(STATUS "Parquet preview: enabled (Arrow ${Arrow_VERSION})")
  else()
    message(STATUS "Parquet preview: disabled (Apache Arrow/Parquet C++ not found)")
  endif()
endif()

if(FUIN_WITH_PORTAL)
  find_package(Qt6 REQUIRED COMPONENTS DBus)
  target_sources(fuin PRIVATE src/portal/FileChooserPortal.cpp src/portal/PortalLook.cpp)
  target_link_libraries(fuin PRIVATE Qt6::DBus)
  target_compile_definitions(fuin PRIVATE FUIN_WITH_PORTAL)
endif()

file(GLOB FUIN_QML RELATIVE ${CMAKE_CURRENT_SOURCE_DIR} CONFIGURE_DEPENDS qml/*.qml qml/*.js)
qt_add_resources(fuin fuin_ui
  PREFIX "/"
  FILES ${FUIN_QML} assets/tomoe.svg assets/konoha.svg assets/leaf.svg assets/fuin.svg assets/fonts/FuinIcons.ttf)

# The QML lives in a plain resource, not a QML module, so lupdate is pointed at it explicitly.
qt_add_translations(fuin
  TS_FILES i18n/fuin_es.ts
  SOURCES ${FUIN_QML}
  RESOURCE_PREFIX /i18n
  LUPDATE_OPTIONS -no-obsolete -locations relative)

if(FUIN_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

include(GNUInstallDirs)
install(TARGETS fuin RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  install(FILES packaging/fuin.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
  install(FILES assets/fuin.svg DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
  install(FILES packaging/io.github.galactuuus.fuin.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
endif()
if(FUIN_WITH_PORTAL)
  configure_file(packaging/org.freedesktop.impl.portal.desktop.fuin.service.in org.freedesktop.impl.portal.desktop.fuin.service @ONLY)
  install(FILES ${CMAKE_CURRENT_BINARY_DIR}/org.freedesktop.impl.portal.desktop.fuin.service DESTINATION ${CMAKE_INSTALL_DATADIR}/dbus-1/services)
  install(FILES packaging/fuin.portal DESTINATION ${CMAKE_INSTALL_DATADIR}/xdg-desktop-portal/portals)
endif()
