cmake_minimum_required(VERSION 3.24)

project(sacd-mmvfs
  VERSION 0.1.0
  DESCRIPTION "Read-only SACD ISO virtual filesystem that serves Sony DSF files to MediaMonkey."
  LANGUAGES CXX
)

if(NOT WIN32)
  message(FATAL_ERROR "sacd-mmvfs targets 64-bit Windows.")
endif()

if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "sacd-mmvfs requires an x64 build. Configure with the x64-debug or x64-release preset.")
endif()

# CMake's MSVC ABI probe does not record INCLUDE/LIB when they come from the
# toolchain environment. Put the toolset and Windows SDK on every target so
# `cmake --build` works outside a developer prompt.
if(SACD_MSVC_INCLUDE_DIRS)
  include_directories(SYSTEM ${SACD_MSVC_INCLUDE_DIRS})
endif()
if(SACD_MSVC_LINK_DIRS)
  link_directories(${SACD_MSVC_LINK_DIRS})
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(
    /W4
    /WX
    /permissive-
    /Zc:__cplusplus
    /utf-8
    /external:W0
    /external:anglebrackets
  )
  add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
  )
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

find_package(nlohmann_json CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(FFMPEG REQUIRED)
find_package(WinFsp REQUIRED)
find_package(Catch2 CONFIG REQUIRED)

set(SACD_FFMPEG_TARGETS "")
if(TARGET FFMPEG::avcodec)
  list(APPEND SACD_FFMPEG_TARGETS FFMPEG::avcodec)
endif()
if(TARGET FFMPEG::avutil)
  list(APPEND SACD_FFMPEG_TARGETS FFMPEG::avutil)
endif()

add_library(sacd_core STATIC
  src/core/config.cpp
  src/core/contracts.cpp
  src/core/iso_file.cpp
  src/core/scarlet_book_parser.cpp
  src/core/virtual_dsf_stream.cpp
  src/core/dst_decoder.cpp
  src/catalog/catalog_store.cpp
  src/catalog/id3_synthesizer.cpp
  src/catalog/sidecar_store.cpp
  src/vfs/tag_write_session.cpp
  src/vfs/io_failure_log.cpp
)
target_include_directories(sacd_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_link_libraries(sacd_core
  PUBLIC
    unofficial::sqlite3::sqlite3
  PRIVATE
    nlohmann_json::nlohmann_json
    bcrypt
)
if(SACD_FFMPEG_TARGETS)
  target_link_libraries(sacd_core PUBLIC ${SACD_FFMPEG_TARGETS})
else()
  target_include_directories(sacd_core SYSTEM PUBLIC ${FFMPEG_INCLUDE_DIRS})
  target_link_libraries(sacd_core PUBLIC ${FFMPEG_LIBRARIES})
endif()

add_executable(sacd-mmvfs
  src/service/main.cpp
  src/service/service_log.cpp
  src/service/nas_connection.cpp
  src/vfs/winfsp_host.cpp
  src/vfs/iso_watcher.cpp
)
target_link_libraries(sacd-mmvfs PRIVATE sacd_core WinFsp::WinFsp delayimp mpr advapi32)
target_link_options(sacd-mmvfs PRIVATE "/DELAYLOAD:winfsp-x64.dll")

add_library(mm_qualify STATIC tests/mm_qualify/qualify.cpp)
target_include_directories(mm_qualify PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/tests")
target_link_libraries(mm_qualify PUBLIC unofficial::sqlite3::sqlite3)

add_executable(mm_db_check tests/mm_qualify/mm_db_check.cpp)
target_link_libraries(mm_db_check PRIVATE mm_qualify)

add_executable(verify_id3_sidecars tests/mm_qualify/verify_id3_sidecars.cpp)
target_link_libraries(verify_id3_sidecars PRIVATE mm_qualify)

include(CTest)
if(BUILD_TESTING)
  add_executable(sacd_tests
    tests/test_config.cpp
    tests/test_dsf_mapper.cpp
    tests/test_scarlet_book.cpp
    tests/test_dst_decoder.cpp
    tests/test_catalog.cpp
    tests/test_id3_synthesizer.cpp
    tests/test_sidecar.cpp
    tests/test_tag_write_sm.cpp
    tests/test_mm_db_check.cpp
    tests/test_installer.cpp
    tests/test_io_failure_log.cpp
    installer/ca/install_logic.cpp
    src/service/nas_connection.cpp
  )
  target_link_libraries(sacd_tests
    PRIVATE
      sacd_core
      mm_qualify
      Catch2::Catch2WithMain
      nlohmann_json::nlohmann_json
      mpr
      advapi32
  )
  target_include_directories(sacd_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/installer/ca")
  include(Catch)
  catch_discover_tests(sacd_tests DISCOVERY_MODE PRE_TEST)
endif()

add_library(sacd_mmvfs_ca SHARED
  installer/ca/sacd_mmvfs_ca.cpp
  installer/ca/install_logic.cpp
  src/core/config.cpp
  src/service/nas_connection.cpp
)
target_include_directories(sacd_mmvfs_ca PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${CMAKE_CURRENT_SOURCE_DIR}/installer/ca")
target_link_libraries(sacd_mmvfs_ca PRIVATE nlohmann_json::nlohmann_json bcrypt msi mpr advapi32)
set_target_properties(sacd_mmvfs_ca PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS OFF OUTPUT_NAME sacd_mmvfs_ca)

add_executable(sacd_remove_service WIN32 installer/remove_service/remove_service.cpp)
target_link_libraries(sacd_remove_service PRIVATE advapi32)

add_executable(dsf_parity_check
  tests/tools/dsf_parity_check.cpp
)
target_link_libraries(dsf_parity_check PRIVATE sacd_core bcrypt)

# vcpkg shared libraries are not on the default DLL search path. Keep them beside the executables.
set(SACD_RUNTIME_DLLS
  "${CMAKE_BINARY_DIR}/vcpkg_installed/x64-windows/bin/sqlite3.dll"
  "${CMAKE_BINARY_DIR}/vcpkg_installed/x64-windows/bin/avcodec-63.dll"
  "${CMAKE_BINARY_DIR}/vcpkg_installed/x64-windows/bin/avutil-61.dll"
)
set(SACD_RUNTIME_TARGETS sacd-mmvfs dsf_parity_check mm_db_check verify_id3_sidecars)
if(TARGET sacd_tests)
  list(APPEND SACD_RUNTIME_TARGETS sacd_tests)
endif()
foreach(sacd_runtime_target ${SACD_RUNTIME_TARGETS})
  add_custom_command(TARGET ${sacd_runtime_target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${SACD_RUNTIME_DLLS} "$<TARGET_FILE_DIR:${sacd_runtime_target}>"
    COMMAND_EXPAND_LISTS
  )
endforeach()

set(SACD_WINFSP_MSI "" CACHE FILEPATH "Official WinFsp MSI embedded in sacd-mmvfs-setup.exe")
if(NOT SACD_WINFSP_MSI AND DEFINED ENV{SACD_WINFSP_MSI})
  set(SACD_WINFSP_MSI "$ENV{SACD_WINFSP_MSI}")
endif()
if(NOT SACD_WINFSP_MSI)
  file(GLOB sacd_winfsp_candidates "$ENV{TEMP}/winfsp-*.msi" "$ENV{LOCALAPPDATA}/Temp/winfsp-*.msi")
  if(sacd_winfsp_candidates)
    list(SORT sacd_winfsp_candidates)
    list(GET sacd_winfsp_candidates -1 SACD_WINFSP_MSI)
  endif()
endif()
find_program(DOTNET_EXECUTABLE dotnet)
if(DOTNET_EXECUTABLE AND SACD_WINFSP_MSI)
  add_custom_target(sacd_installer ALL
    COMMAND "${DOTNET_EXECUTABLE}" build "${CMAKE_SOURCE_DIR}/installer/msi/sacd-mmvfs.wixproj" -c Release -p:InstallerPlatform=x64 "-p:SacdBin=${CMAKE_BINARY_DIR}/" "-p:SacdCaDll=$<TARGET_FILE:sacd_mmvfs_ca>" -o "${CMAKE_BINARY_DIR}/installer"
    COMMAND "${DOTNET_EXECUTABLE}" build "${CMAKE_SOURCE_DIR}/installer/bundle/sacd-mmvfs-setup.wixproj" -c Release -p:InstallerPlatform=x64 "-p:SacdMsi=${CMAKE_BINARY_DIR}/installer/sacd-mmvfs.msi" "-p:WinFspMsi=${SACD_WINFSP_MSI}" "-p:RemoveServiceExe=$<TARGET_FILE:sacd_remove_service>" -o "${CMAKE_BINARY_DIR}/installer"
    DEPENDS sacd-mmvfs sacd_mmvfs_ca sacd_remove_service
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
    COMMENT "Building sacd-mmvfs.msi and sacd-mmvfs-setup.exe"
    VERBATIM
  )
else()
  message(STATUS "sacd_installer was not added. Install the .NET SDK and set SACD_WINFSP_MSI to the official WinFsp MSI.")
endif()
