# Reuse the upstream compiler and linker. Windows blocks the historic RC.EXE
# on some machines. Never run it or change the user's compatibility settings.
include("${CMAKE_CURRENT_LIST_DIR}/../re/ext/mafia-re/cmake/vc6.cmake")
file(TO_CMAKE_PATH "$ENV{MML_WINDOWS_RC}" MML_RC_PATH)
if(NOT IS_ABSOLUTE "${MML_RC_PATH}" OR NOT EXISTS "${MML_RC_PATH}" OR
   NOT MML_RC_PATH MATCHES "/10\\.[0-9.]+/(x64|x86|arm64)/[Rr][Cc]\\.[Ee][Xx][Ee]$")
    message(FATAL_ERROR "MML_WINDOWS_RC must name the Windows SDK 10 resource compiler")
endif()
set(CMAKE_RC_COMPILER "${MML_RC_PATH}")
