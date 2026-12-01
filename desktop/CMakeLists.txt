cmake_minimum_required(VERSION 3.16)
project(lined_desktop LANGUAGES CXX)

# Native shell for Lined. No Electron: on Windows the game runs inside the Edge
# WebView2 control that this executable hosts (the engine already installed on
# Windows 10/11); on macOS/Linux the same binary serves the built client and
# opens it in the system browser.

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

set(LINED_SOURCES
  src/desktop_app.cpp
  src/http_server.cpp
  src/log.cpp
)

if(WIN32)
  list(APPEND LINED_SOURCES src/platform_win.cpp)
  add_executable(lined WIN32 ${LINED_SOURCES})
else()
  list(APPEND LINED_SOURCES src/platform_posix.cpp)
  add_executable(lined ${LINED_SOURCES})
endif()

target_include_directories(lined PRIVATE src)
set_target_properties(lined PROPERTIES OUTPUT_NAME "lined")

if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(lined PRIVATE Threads::Threads)
endif()

if(WIN32)
  target_link_libraries(lined PRIVATE ole32 oleaut32 shell32 user32 advapi32 ws2_32)

  if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    # One file to ship: no libstdc++-6.dll / libgcc_s_seh-1.dll beside the exe.
    target_link_options(lined PRIVATE -static-libgcc -static-libstdc++)
  endif()

  option(LINED_WEBVIEW2 "Host the game in the Edge WebView2 control" ON)
  set(LINED_WEBVIEW2_SDK "" CACHE PATH "Existing Microsoft.Web.WebView2 SDK root (contains build/native)")

  if(LINED_WEBVIEW2)
    if(CMAKE_SIZEOF_VOID_P EQUAL 8)
      set(LINED_WEBVIEW2_ARCH "x64")
    else()
      set(LINED_WEBVIEW2_ARCH "x86")
    endif()

    if(NOT LINED_WEBVIEW2_SDK)
      # The SDK is a NuGet package: headers plus WebView2Loader.dll. Pinned by
      # hash so a build always gets the same bits.
      set(LINED_WEBVIEW2_VERSION "1.0.2903.40")
      set(LINED_WEBVIEW2_SHA256 "ef128016dd1e51c59178c827ed5b8aa3322c57afa8675d930f8109505542ad74")
      set(_wv2_root "${CMAKE_BINARY_DIR}/webview2-sdk")
      if(NOT EXISTS "${_wv2_root}/build/native/include/WebView2.h")
        message(STATUS "Fetching Microsoft.Web.WebView2 ${LINED_WEBVIEW2_VERSION}")
        file(DOWNLOAD
          "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/${LINED_WEBVIEW2_VERSION}"
          "${_wv2_root}/webview2.nupkg"
          EXPECTED_HASH "SHA256=${LINED_WEBVIEW2_SHA256}"
          TLS_VERIFY ON
          STATUS _wv2_status)
        list(GET _wv2_status 0 _wv2_code)
        if(NOT _wv2_code EQUAL 0)
          list(GET _wv2_status 1 _wv2_message)
          file(REMOVE "${_wv2_root}/webview2.nupkg")
          message(FATAL_ERROR
            "Could not download the WebView2 SDK (${_wv2_message}).\n"
            "Configure with -DLINED_WEBVIEW2_SDK=<path to Microsoft.Web.WebView2> "
            "or -DLINED_WEBVIEW2=OFF to build the browser fallback only.")
        endif()
        file(ARCHIVE_EXTRACT INPUT "${_wv2_root}/webview2.nupkg" DESTINATION "${_wv2_root}")
      endif()
      set(LINED_WEBVIEW2_SDK "${_wv2_root}" CACHE PATH "" FORCE)
    endif()

    set(_wv2_include "${LINED_WEBVIEW2_SDK}/build/native/include")
    if(NOT EXISTS "${_wv2_include}/WebView2.h")
      message(FATAL_ERROR "WebView2 SDK headers not found in ${_wv2_include}")
    endif()

    target_include_directories(lined PRIVATE "${_wv2_include}")
    target_compile_definitions(lined PRIVATE LINED_HAVE_WEBVIEW2=1)

    # WebView2.h includes "EventToken.h", which only the Windows SDK ships. mingw
    # has it as eventtoken.h, so compat/ bridges the spelling there. It stays off
    # the MSVC include path: on a case-insensitive file system the shim would
    # shadow the real header and leave EventRegistrationToken undefined.
    if(MINGW OR CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
      target_include_directories(lined PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/compat")
    endif()

    set(_wv2_loader "${LINED_WEBVIEW2_SDK}/build/native/${LINED_WEBVIEW2_ARCH}/WebView2Loader.dll")
    add_custom_command(TARGET lined POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_wv2_loader}" "$<TARGET_FILE_DIR:lined>/WebView2Loader.dll"
      COMMAND ${CMAKE_COMMAND} -E echo "Copy the built client into $<TARGET_FILE_DIR:lined>/dist before running.")
  endif()
endif()
