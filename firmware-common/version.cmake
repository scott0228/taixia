# Shared firmware version: <base>-<commit count>-g<short hash>[-dirty]
# e.g. 1.0.0-129-g850920e-dirty. The commit count orders builds across boards;
# "-dirty" marks a build made with uncommitted changes (same count as its parent).
#
# Usage (before include(project.cmake)):
#   include(${CMAKE_CURRENT_LIST_DIR}/../firmware-common/version.cmake)
#   taixia_set_project_version("1.0.0")
#
# Evaluated at CMake configure time. Re-configure is triggered when HEAD moves or
# the index changes (commit / checkout / stage); unstaged-only edits made after the
# last configure are not reflected in "-dirty" until the next re-configure.

set(_TAIXIA_VERSION_REPO_DIR "${CMAKE_CURRENT_LIST_DIR}/..")

function(taixia_set_project_version base)
  set(repo_dir "${_TAIXIA_VERSION_REPO_DIR}")
  find_package(Git QUIET)

  set(ver "${base}")
  if(GIT_FOUND)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-list --count HEAD
                    WORKING_DIRECTORY "${repo_dir}"
                    OUTPUT_VARIABLE count OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE count_rc ERROR_QUIET)
    execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --short=7 HEAD
                    WORKING_DIRECTORY "${repo_dir}"
                    OUTPUT_VARIABLE hash OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE hash_rc ERROR_QUIET)
    execute_process(COMMAND "${GIT_EXECUTABLE}" status --porcelain --untracked-files=no
                    WORKING_DIRECTORY "${repo_dir}"
                    OUTPUT_VARIABLE dirty OUTPUT_STRIP_TRAILING_WHITESPACE
                    RESULT_VARIABLE dirty_rc ERROR_QUIET)
    if(count_rc EQUAL 0 AND hash_rc EQUAL 0)
      set(ver "${base}-${count}-g${hash}")
      if(dirty_rc EQUAL 0 AND NOT dirty STREQUAL "")
        string(APPEND ver "-dirty")
      endif()

      execute_process(COMMAND "${GIT_EXECUTABLE}" rev-parse --absolute-git-dir
                      WORKING_DIRECTORY "${repo_dir}"
                      OUTPUT_VARIABLE git_dir OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
      foreach(f HEAD index)
        if(EXISTS "${git_dir}/${f}")
          set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${git_dir}/${f}")
        endif()
      endforeach()
    else()
      message(WARNING "taixia version: not a git checkout; using '${base}'")
    endif()
  else()
    message(WARNING "taixia version: git not found; using '${base}'")
  endif()

  # esp_app_desc_t.version is char[32].
  string(LENGTH "${ver}" ver_len)
  if(ver_len GREATER 31)
    message(FATAL_ERROR "taixia version '${ver}' exceeds 31 chars")
  endif()
  message(STATUS "taixia firmware version: ${ver}")
  set(PROJECT_VER "${ver}" PARENT_SCOPE)
endfunction()
