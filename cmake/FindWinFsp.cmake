# Locates the WinFsp user-mode SDK installed by the WinFsp Developer feature.
# Headers: C:/Program Files (x86)/WinFsp/inc/winfsp/winfsp.h
# Import library: C:/Program Files (x86)/WinFsp/lib/winfsp-x64.lib

set(_WINFSP_INCLUDE_DIR "C:/Program Files (x86)/WinFsp/inc")
set(_WINFSP_LIBRARY_DIR "C:/Program Files (x86)/WinFsp/lib")

find_path(WinFsp_INCLUDE_DIR
  NAMES winfsp/winfsp.h
  PATHS "${_WINFSP_INCLUDE_DIR}"
  NO_DEFAULT_PATH
)

find_library(WinFsp_LIBRARY
  NAMES winfsp-x64
  PATHS "${_WINFSP_LIBRARY_DIR}"
  NO_DEFAULT_PATH
)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(WinFsp
  REQUIRED_VARS WinFsp_INCLUDE_DIR WinFsp_LIBRARY
)

if(WinFsp_FOUND AND NOT TARGET WinFsp::WinFsp)
  add_library(WinFsp::WinFsp UNKNOWN IMPORTED)
  set_target_properties(WinFsp::WinFsp PROPERTIES
    IMPORTED_LOCATION "${WinFsp_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${WinFsp_INCLUDE_DIR}"
    INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${WinFsp_INCLUDE_DIR}"
  )
endif()

mark_as_advanced(WinFsp_INCLUDE_DIR WinFsp_LIBRARY)
