cmake_minimum_required(VERSION 3.20)
project(OpenIME VERSION 0.2.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "")
endif()

set(REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(ENGINE_DIR ${REPO_ROOT}/App/src)
set(MAC_ENGINE ${CMAKE_CURRENT_SOURCE_DIR}/engine)
set(RIME_DATA ${REPO_ROOT}/resources/rime/runtime/rime-data)

# 引擎是 Windows 版的同一份源码：compat 放最前面，让 `#include <windows.h>` 命中替身。
# char_lm 是 Windows 里的内存映射实现，非 Windows 平台换成 char_lm_stub（没有模型）。
set(ENGINE_SOURCES
    ${ENGINE_DIR}/engine.cpp
    ${ENGINE_DIR}/split.cpp
    ${ENGINE_DIR}/shuangpin.cpp
    ${MAC_ENGINE}/char_lm_stub.cpp
    ${MAC_ENGINE}/rime_backend_mac.cpp)

# librime：brew 在 /opt/homebrew 或 /usr/local，apt 在 /usr。找不到就走系统默认路径。
find_path(RIME_INCLUDE_DIR rime_api.h
    HINTS /opt/homebrew/opt/librime/include /usr/local/opt/librime/include)
find_library(RIME_LIBRARY rime
    HINTS /opt/homebrew/opt/librime/lib /usr/local/opt/librime/lib)
if(NOT RIME_LIBRARY)
    message(FATAL_ERROR "找不到 librime：macOS 用 `brew install librime`，Ubuntu 用 `apt install librime-dev`")
endif()
message(STATUS "librime: ${RIME_LIBRARY}")

add_library(openime-engine STATIC ${ENGINE_SOURCES})
target_include_directories(openime-engine PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/compat      # 必须排在系统头之前
    ${ENGINE_DIR})
if(RIME_INCLUDE_DIR)
    target_include_directories(openime-engine PUBLIC ${RIME_INCLUDE_DIR})
endif()
target_link_libraries(openime-engine PUBLIC ${RIME_LIBRARY})

# 皮肤解析：同一份 App/src/candidate_skin.cpp，Linux 上也编，保证非 Windows 平台读得懂皮肤。
add_library(openime-skin STATIC ${ENGINE_DIR}/candidate_skin.cpp)
target_include_directories(openime-skin PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/compat
    ${ENGINE_DIR})

# 皮肤效果运行时（docs/皮肤效果引擎设计.md）：表达式、JSON、事件时间轴。纯 C++，不依赖 compat 层，
# 和 Windows 编的是同一份 App/src/fx。fx_test 是单元测试 + 模糊测试。
add_library(openime-fx STATIC
    ${ENGINE_DIR}/fx/fx_expr.cpp
    ${ENGINE_DIR}/fx/fx_json.cpp
    ${ENGINE_DIR}/fx/fx_runtime.cpp
    ${ENGINE_DIR}/fx/fx_paint.cpp
    ${ENGINE_DIR}/fx/fx_presets.cpp)
target_include_directories(openime-fx PUBLIC ${ENGINE_DIR}/fx)
add_executable(fx_test ${ENGINE_DIR}/fx/fx_test.cpp)
target_link_libraries(fx_test PRIVATE openime-fx)

# 命令行自测：macOS 和 Linux 都能编，CI 用它验证引擎
add_executable(openime-cli ${CMAKE_CURRENT_SOURCE_DIR}/tools/cli.cpp)
target_link_libraries(openime-cli PRIVATE openime-engine)

if(APPLE)
    # 皮肤渲染器（Core Graphics + AppKit 文字），候选窗和预览工具共用
    add_library(openime-render STATIC ${CMAKE_CURRENT_SOURCE_DIR}/render/skin_render.mm)
    target_include_directories(openime-render PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/render)
    target_compile_options(openime-render PRIVATE -fobjc-arc)
    target_link_libraries(openime-render PUBLIC openime-skin "-framework AppKit" "-framework CoreGraphics")

    # 皮肤预览：每套皮肤画一张 PNG，和 Windows 的 preview.exe 截图对照
    add_executable(skin_preview ${CMAKE_CURRENT_SOURCE_DIR}/tools/skin_preview.mm)
    target_compile_options(skin_preview PRIVATE -fobjc-arc)
    target_link_libraries(skin_preview PRIVATE openime-render)

    # 输入法本体：.inputmethod 包（本质是个 bundle），只有 macOS 能编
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
        # 引擎在「模块所在目录」找基础词表；main.mm 把模块路径指到 Resources 下
        COMMAND ${CMAKE_COMMAND} -E copy
            ${REPO_ROOT}/App/data/base-phrases.txt "$<TARGET_BUNDLE_DIR:OpenIME>/Contents/Resources/base-phrases.txt"
        COMMENT "复制 rime-data 与基础词表进包")
endif()
