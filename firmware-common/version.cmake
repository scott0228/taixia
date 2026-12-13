# Shared firmware version: <base>-<commit count>-g<short hash>[-dirty]
# e.g. 1.0.0-129-g850920e-dirty. The commit count orders builds across boards;
# "-dirty" marks a build made with uncommitted changes (same count as its parent).
#
# Usage (before include(project.cmake)):
#   include(${CMAKE_CURRENT_LIST_DIR}/../firmware-common/version.cmake)
#   taixia_set_project_version("1.0.0")
#
# Evaluated at CMake configure time. .git/HEAD, .git/index and every tracked
# C/C++ source/header are configure dependencies, so any build that follows a
# commit, checkout, stage or source edit re-configures and re-evaluates the
# version. A build with no changes since the last one skips re-configure.
# Edits to other tracked files (docs, yaml) show up in "-dirty" only at the next
# re-configure; IDF already re-configures on partitions.csv / listfile edits.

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
      set(deps "")
      foreach(f HEAD index)
        if(EXISTS "${git_dir}/${f}")
          list(APPEND deps "${git_dir}/${f}")
        endif()
      endforeach()
      # Tracked source files: an unstaged edit or delete touches the file but not
      # the index, so without these "-dirty" would go stale until a manual
      # re-configure. Only C/C++ sources and headers are listed: IDF itself adds
      # other files (partitions.csv, idf_component.yml, listfiles) as configure
      # dependencies, and Ninja rejects a dependency listed twice.
      execute_process(COMMAND "${GIT_EXECUTABLE}" ls-files -- "*.c" "*.cc" "*.cpp" "*.h" "*.hpp"
                      WORKING_DIRECTORY "${repo_dir}"
                      OUTPUT_VARIABLE tracked OUTPUT_STRIP_TRAILING_WHITESPACE
                      RESULT_VARIABLE tracked_rc ERROR_QUIET)
      if(tracked_rc EQUAL 0)
        string(REPLACE "\n" ";" tracked "${tracked}")
        foreach(f IN LISTS tracked)
          # Skip already-deleted files: a missing dependency would force a
          # re-configure on every build.
          if(EXISTS "${repo_dir}/${f}")
            list(APPEND deps "${repo_dir}/${f}")
          endif()
        endforeach()
      endif()
      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${deps})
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
