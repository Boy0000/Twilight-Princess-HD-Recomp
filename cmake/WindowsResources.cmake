# Windows: version information (VERSIONINFO) and an application manifest for the programs a release ships
# or builds (Twilight Princess HD.exe, tphd-extract.exe, the game). Unsigned programs without them look like
# anonymous droppers to antivirus heuristics (issue #58).
#
#   tphd_windows_resources(TARGET DESCRIPTION ORIGINAL_FILENAME gui|console)
#
# The version comes from TPHD_VERSION (release builds pass the tag, e.g. v0.2.7): its first three numbers
# become FILEVERSION, the text itself the version strings ("dev" without one).
if(NOT WIN32)
  function(tphd_windows_resources)
  endfunction()
  return()
endif()

enable_language(RC)

function(tphd_windows_resources target description original kind)
  get_target_property(already_has_resources ${target} TPHD_WINDOWS_RESOURCES)
  if(already_has_resources)
    return()
  endif()
  set_property(TARGET ${target} PROPERTY TPHD_WINDOWS_RESOURCES TRUE)
  target_sources(${target} PRIVATE "${CMAKE_SOURCE_DIR}/cmake/windows/utf8_startup.cpp")
  set(TPHD_RC_DESCRIPTION "${description}")
  set(TPHD_RC_ORIGINAL "${original}")
  get_filename_component(TPHD_RC_INTERNAL "${original}" NAME_WE)
  set(TPHD_RC_VERSION_STRING "${TPHD_VERSION}")
  if(NOT TPHD_RC_VERSION_STRING)
    set(TPHD_RC_VERSION_STRING "dev")
  endif()
  string(REGEX REPLACE "[\"\\\\]" "" TPHD_RC_VERSION_STRING "${TPHD_RC_VERSION_STRING}")
  set(TPHD_RC_VERSION_COMMAS "0,0,0,0")
  if(TPHD_RC_VERSION_STRING MATCHES "^v?([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    set(TPHD_RC_VERSION_COMMAS "${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},0")
  endif()
  set(manifest "${CMAKE_SOURCE_DIR}/cmake/windows/${kind}.manifest")
  if(CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC" OR MSVC)
    # link.exe / lld-link embed the manifest themselves (a second one in the .rc would collide)
    set(TPHD_RC_MANIFEST_LINE "")
    target_sources(${target} PRIVATE "${manifest}")
  else()
    # MinGW (llvm-mingw, MSYS2): the manifest as resource 1 of type RT_MANIFEST (24)
    file(TO_CMAKE_PATH "${manifest}" manifest_path)
    set(TPHD_RC_MANIFEST_LINE "1 24 \"${manifest_path}\"")
  endif()
  set(rc "${CMAKE_BINARY_DIR}/generated/${target}.rc")
  configure_file("${CMAKE_SOURCE_DIR}/cmake/windows/app.rc.in" "${rc}" @ONLY)
  set_source_files_properties("${rc}" PROPERTIES OBJECT_DEPENDS "${manifest}")
  target_sources(${target} PRIVATE "${rc}")
endfunction()

# Tests and developer utilities use the same process encoding as shipped programs.
# Run after all targets exist; explicit GUI/console resources above take precedence.
function(tphd_windows_resources_for_all_executables)
  get_property(targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
  foreach(target IN LISTS targets)
    get_target_property(type ${target} TYPE)
    if(type STREQUAL "EXECUTABLE")
      tphd_windows_resources(${target} "Wind Waker HD utility or test" "${target}.exe" console)
    endif()
  endforeach()
endfunction()
cmake_language(DEFER CALL tphd_windows_resources_for_all_executables)
