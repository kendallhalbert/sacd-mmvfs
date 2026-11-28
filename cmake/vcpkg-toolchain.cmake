# Toolchain loaded by CMakePresets.json.
# Finds MSVC and Ninja when the shell is not a Visual Studio developer prompt,
# then forwards to the vcpkg manifest toolchain (x64-windows).

if(DEFINED ENV{VCPKG_ROOT} AND NOT "$ENV{VCPKG_ROOT}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{VCPKG_ROOT}" _SACD_VCPKG_ROOT)
endif()

set(_pf86 "ProgramFiles(x86)")
set(_vswhere "$ENV{${_pf86}}/Microsoft Visual Studio/Installer/vswhere.exe")
set(_vs_inst "")
if(EXISTS "${_vswhere}")
  execute_process(
    COMMAND "${_vswhere}" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    OUTPUT_VARIABLE _vs_inst
    OUTPUT_STRIP_TRAILING_WHITESPACE
    RESULT_VARIABLE _vswhere_rc
  )
  string(STRIP "${_vs_inst}" _vs_inst)
  if(NOT _vswhere_rc EQUAL 0)
    set(_vs_inst "")
  endif()
endif()

if(NOT _SACD_VCPKG_ROOT AND _vs_inst)
  if(EXISTS "${_vs_inst}/VC/vcpkg/scripts/buildsystems/vcpkg.cmake")
    set(_SACD_VCPKG_ROOT "${_vs_inst}/VC/vcpkg")
  endif()
endif()

if(NOT _SACD_VCPKG_ROOT OR NOT EXISTS "${_SACD_VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
  message(FATAL_ERROR
    "vcpkg toolchain not found. Set VCPKG_ROOT to a vcpkg root that contains scripts/buildsystems/vcpkg.cmake.")
endif()

if(NOT CMAKE_MAKE_PROGRAM)
  find_program(_SACD_NINJA NAMES ninja ninja.exe)
  if(NOT _SACD_NINJA AND _vs_inst)
    set(_ninja_guess "${_vs_inst}/Common7/IDE/CommonExtensions/Microsoft/CMake/Ninja/ninja.exe")
    if(EXISTS "${_ninja_guess}")
      set(_SACD_NINJA "${_ninja_guess}")
    endif()
  endif()
  if(_SACD_NINJA)
    set(CMAKE_MAKE_PROGRAM "${_SACD_NINJA}" CACHE FILEPATH "Ninja build tool" FORCE)
  endif()
endif()

function(_sacd_latest_windows_sdk out_version)
  set(_kits "$ENV{${_pf86}}/Windows Kits/10")
  file(TO_CMAKE_PATH "${_kits}" _kits)
  file(GLOB _versions LIST_DIRECTORIES true "${_kits}/Include/*")
  set(_good "")
  foreach(_dir IN LISTS _versions)
    get_filename_component(_name "${_dir}" NAME)
    if(EXISTS "${_dir}/ucrt" AND EXISTS "${_dir}/um" AND EXISTS "${_dir}/shared"
       AND EXISTS "${_kits}/Lib/${_name}/ucrt/x64" AND EXISTS "${_kits}/Lib/${_name}/um/x64"
       AND EXISTS "${_kits}/bin/${_name}/x64/rc.exe")
      list(APPEND _good "${_name}")
    endif()
  endforeach()
  if(NOT _good)
    message(FATAL_ERROR "Windows 10 SDK (x64) was not found under ${_kits}.")
  endif()
  list(SORT _good COMPARE NATURAL ORDER DESCENDING)
  list(GET _good 0 _best)
  set(${out_version} "${_best}" PARENT_SCOPE)
  set(_sacd_sdk_root "${_kits}" PARENT_SCOPE)
endfunction()

if(CMAKE_HOST_WIN32)
  find_program(_SACD_CL_ON_PATH NAMES cl.exe cl)
  if(NOT CMAKE_CXX_COMPILER AND NOT _SACD_CL_ON_PATH AND NOT EXISTS "${_vswhere}")
    message(FATAL_ERROR "cl.exe is not on PATH and vswhere.exe was not found.")
  endif()

  set(_cl "")
  if(CMAKE_CXX_COMPILER)
    set(_cl "${CMAKE_CXX_COMPILER}")
  elseif(_SACD_CL_ON_PATH)
    set(_cl "${_SACD_CL_ON_PATH}")
  elseif(EXISTS "${_vswhere}")
    execute_process(
      COMMAND "${_vswhere}" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64
              -find "VC\\Tools\\MSVC\\*\\bin\\Hostx64\\x64\\cl.exe"
      OUTPUT_VARIABLE _cl_raw
      OUTPUT_STRIP_TRAILING_WHITESPACE
      RESULT_VARIABLE _cl_rc
    )
    if(NOT _cl_rc EQUAL 0 OR "${_cl_raw}" STREQUAL "")
      message(FATAL_ERROR "vswhere could not locate a 64-bit MSVC toolset (cl.exe).")
    endif()
    string(REPLACE "\r" "" _cl_raw "${_cl_raw}")
    string(REPLACE "\n" ";" _cl_list "${_cl_raw}")
    list(FILTER _cl_list EXCLUDE REGEX "^$")
    list(SORT _cl_list COMPARE NATURAL ORDER DESCENDING)
    list(GET _cl_list 0 _cl)
  endif()

  if(_cl)
    file(TO_CMAKE_PATH "${_cl}" _cl)
    get_filename_component(_cl_dir "${_cl}" DIRECTORY)
    get_filename_component(_toolset "${_cl_dir}/../../.." ABSOLUTE)
    _sacd_latest_windows_sdk(_sdk_ver)
    set(_sdk "${_sacd_sdk_root}")

    if(NOT CMAKE_CXX_COMPILER)
      set(CMAKE_C_COMPILER "${_cl}" CACHE FILEPATH "MSVC C compiler" FORCE)
      set(CMAKE_CXX_COMPILER "${_cl}" CACHE FILEPATH "MSVC C++ compiler" FORCE)
      set(CMAKE_RC_COMPILER "${_sdk}/bin/${_sdk_ver}/x64/rc.exe" CACHE FILEPATH "Windows resource compiler" FORCE)
      set(CMAKE_MT "${_sdk}/bin/${_sdk_ver}/x64/mt.exe" CACHE FILEPATH "Windows manifest tool" FORCE)
      set(CMAKE_LINKER "${_cl_dir}/link.exe" CACHE FILEPATH "MSVC linker" FORCE)
      set(CMAKE_AR "${_cl_dir}/lib.exe" CACHE FILEPATH "MSVC librarian" FORCE)
    endif()

    file(TO_NATIVE_PATH "${_cl_dir}" _cl_dir_native)
    file(TO_NATIVE_PATH "${_sdk}/bin/${_sdk_ver}/x64" _sdk_bin_native)
    file(TO_NATIVE_PATH "${_toolset}/include" _msvc_inc)
    file(TO_NATIVE_PATH "${_sdk}/Include/${_sdk_ver}/ucrt" _ucrt_inc)
    file(TO_NATIVE_PATH "${_sdk}/Include/${_sdk_ver}/um" _um_inc)
    file(TO_NATIVE_PATH "${_sdk}/Include/${_sdk_ver}/shared" _shared_inc)
    file(TO_NATIVE_PATH "${_toolset}/lib/x64" _msvc_lib)
    file(TO_NATIVE_PATH "${_sdk}/Lib/${_sdk_ver}/ucrt/x64" _ucrt_lib)
    file(TO_NATIVE_PATH "${_sdk}/Lib/${_sdk_ver}/um/x64" _um_lib)

    # Configure-time compiler tests inherit this process environment.
    # The build itself uses SACD_MSVC_* so a normal shell can compile.
    set(ENV{PATH} "${_cl_dir_native};${_sdk_bin_native};$ENV{PATH}")
    set(ENV{INCLUDE} "${_msvc_inc};${_ucrt_inc};${_um_inc};${_shared_inc}")
    set(ENV{LIB} "${_msvc_lib};${_ucrt_lib};${_um_lib}")

    set(SACD_MSVC_INCLUDE_DIRS
      "${_toolset}/include"
      "${_sdk}/Include/${_sdk_ver}/ucrt"
      "${_sdk}/Include/${_sdk_ver}/um"
      "${_sdk}/Include/${_sdk_ver}/shared"
      CACHE INTERNAL "MSVC and Windows SDK include directories")
    set(SACD_MSVC_LINK_DIRS
      "${_toolset}/lib/x64"
      "${_sdk}/Lib/${_sdk_ver}/ucrt/x64"
      "${_sdk}/Lib/${_sdk_ver}/um/x64"
      CACHE INTERNAL "MSVC and Windows SDK library directories")
  endif()
endif()

set(VCPKG_TARGET_TRIPLET "x64-windows" CACHE STRING "vcpkg triplet" FORCE)

include("${_SACD_VCPKG_ROOT}/scripts/buildsystems/vcpkg.cmake")
