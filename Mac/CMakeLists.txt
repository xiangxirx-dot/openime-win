cmake_minimum_required(VERSION 3.20)
project(OpenIME VERSION 0.2.0 LANGUAGES C CXX OBJCXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")

set(REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(ENGINE_DIR ${REPO_ROOT}/App/src)
set(RIME_DATA ${REPO_ROOT}/resources/rime/runtime/rime-data)

# 引擎是 Windows 版的同一份源码：Mac/compat 放最前面，让 `#include <windows.h>` 命中替身。
set(ENGINE_SOURCES
    ${ENGINE_DIR}/engine.cpp
    ${ENGINE_DIR}/split.cpp
    ${ENGINE_DIR}/shuangpin.cpp
    ${ENGINE_DIR}/char_lm.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/engine/rime_backend_mac.cpp)

# librime：brew 装到 /opt/homebrew（Apple Silicon）或 /usr/local（Intel）
find_path(RIME_INCLUDE_DIR rime_api.h
    HINTS /opt/homebrew/opt/librime/include /usr/local/opt/librime/include /opt/homebrew/include /usr/local/include)
find_library(RIME_LIBRARY rime
    HINTS /opt/homebrew/opt/librime/lib /usr/local/opt/librime/lib /opt/homebrew/lib /usr/local/lib)
if(NOT RIME_INCLUDE_DIR OR NOT RIME_LIBRARY)
    message(FATAL_ERROR "找不到 librime，先 `brew install librime`")
endif()
message(STATUS "librime: ${RIME_LIBRARY}")

add_library(openime-engine STATIC ${ENGINE_SOURCES})
target_include_directories(openime-engine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/compat      # 必须排在系统头之前
    ${ENGINE_DIR}
    ${RIME_INCLUDE_DIR})
target_link_libraries(openime-engine PUBLIC ${RIME_LIBRARY})

# 命令行自测，CI 用它验证引擎
add_executable(openime-cli ${CMAKE_CURRENT_SOURCE_DIR}/tools/cli.cpp)
target_link_libraries(openime-cli PRIVATE openime-engine)

# 输入法本体：.inputmethod 包（本质是个 bundle）
set(BUNDLE_NAME OpenIME)
add_executable(OpenIME MACOSX_BUNDLE
    ${CMAKE_CURRENT_SOURCE_DIR}/Sources/main.mm
    ${CMAKE_CURRENT_SOURCE_DIR}/Sources/OpenIMEInputController.mm)
target_link_libraries(OpenIME PRIVATE openime-engine
    "-framework Cocoa" "-framework InputMethodKit")
set_target_properties(OpenIME PROPERTIES
    BUNDLE TRUE
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/Resources/Info.plist
    MACOSX_BUNDLE_GUI_IDENTIFIER com.openime.inputmethod.OpenIME
    OUTPUT_NAME OpenIME
    RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/pkg)

# 词库跟着包走：Contents/Resources/rime-data
add_custom_command(TARGET OpenIME POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${RIME_DATA} "$<TARGET_BUNDLE_DIR:OpenIME>/Contents/Resources/rime-data"
    COMMENT "复制 rime-data 进包")
