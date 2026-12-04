cmake_minimum_required(VERSION 3.20)
project(RlxLoader LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "RLX Loader is an x64 tool. Configure with -A x64.")
endif()

# ImGui is vendored under third_party/imgui so the build works offline. If that
# folder is empty, the pinned tag is fetched instead.
if (EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/imgui.cpp)
    set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
    message(STATUS "ImGui: vendored at ${IMGUI_DIR}")
else()
    include(FetchContent)
    FetchContent_Declare(
        imgui
        GIT_REPOSITORY https://github.com/ocornut/imgui.git
        GIT_TAG        v1.90.9
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(imgui)
    set(IMGUI_DIR ${imgui_SOURCE_DIR})
    message(STATUS "ImGui: fetched tag v1.90.9 into ${IMGUI_DIR}")
endif()

add_library(rlx_imgui STATIC
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_win32.cpp
    ${IMGUI_DIR}/backends/imgui_impl_dx11.cpp
)
target_include_directories(rlx_imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_compile_definitions(rlx_imgui PUBLIC IMGUI_DEFINE_MATH_OPERATORS)

add_executable(rlx_loader WIN32
    src/main.cpp
    src/core/auth.cpp
    src/core/injector.cpp
    src/core/process.cpp
    src/core/profiles.cpp
    src/core/text.cpp
    src/ui/theme.cpp
    src/ui/app.cpp
    src/rlx.rc
)

# rlx.rc references rlx.ico by name, so assets\ has to be on the resource
# compiler's include path.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/assets)

target_include_directories(rlx_loader PRIVATE src)
target_compile_definitions(rlx_loader PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS
                                           _WIN32_WINNT=0x0A00 WINVER=0x0A00)
target_link_libraries(rlx_loader PRIVATE rlx_imgui d3d11 d3dcompiler dxgi dwmapi comdlg32 shell32 user32 gdi32 ole32
                                         uuid advapi32)

if (MSVC)
    target_compile_options(rlx_loader PRIVATE /W4 /permissive- /EHsc /utf-8)
else()
    target_compile_options(rlx_loader PRIVATE -Wall -Wextra)
    target_link_options(rlx_loader PRIVATE -municode -static -static-libgcc -static-libstdc++)
endif()

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT rlx_loader)
