cmake_minimum_required(VERSION 3.24)

# CMake 是“生成构建系统”的工具：CLion 读取本文件后生成 Ninja/Makefile，
# 再由编译器把下面列出的 C++、资源和第三方库链接成 exe。
# VERSION 同时代表项目版本；Windows 文件属性中的版本另在 BaZhen.rc 中声明。
project(BaZhenTrainer VERSION 0.1.9 LANGUAGES CXX RC)

# 强制使用标准 C++20，并禁止编译器私有扩展，减少 MSVC/MinGW 行为差异。
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(FetchContent)
# 首次配置时下载固定标签的 Dear ImGui 源码。锁定版本能避免上游更新后接口
# 突然变化；GIT_SHALLOW 只取必要历史，缩短下载时间。
FetchContent_Declare(
    imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.91.9b
    GIT_SHALLOW TRUE
)
FetchContent_MakeAvailable(imgui)

# ImGui 官方不强制提供一种构建方式，因此在这里明确列出核心文件、表格/控件
# 模块和 Win32+DirectX11 两个后端，编成静态库后直接链接进 BaZhen.exe。
add_library(imgui STATIC
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_demo.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_dx11.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_win32.cpp
)
target_include_directories(imgui PUBLIC
    ${imgui_SOURCE_DIR}
    ${imgui_SOURCE_DIR}/backends
)
target_compile_definitions(imgui PUBLIC UNICODE _UNICODE)
target_link_libraries(imgui PUBLIC d3d11 d3dcompiler dxgi dwmapi imm32)

# 与界面无关的游戏内存层单独成库，GUI 程序和命令行实时测试可复用同一实现。
add_library(bazhen_core STATIC
    src/game_memory.cpp
    src/game_memory.hpp
    src/city_classification.hpp
    src/ability_value.hpp
    src/affinity_removal.hpp
    src/governor_matching.hpp
    src/officer_allocation.hpp
    src/historical_factions.hpp
    src/relation_circles.hpp
    src/allocation_relations.hpp
    src/allocation_settings.cpp
    src/allocation_settings.hpp
    src/resource_allocation.hpp
    src/spouse_rules.hpp
    src/tactician_matching.hpp
)
target_include_directories(bazhen_core PUBLIC src)
target_compile_definitions(bazhen_core PUBLIC UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)

# WIN32 表示使用 WinMain 的窗口程序，启动时不会额外弹出黑色控制台窗口。
add_executable(BaZhen WIN32
    src/app.cpp
    src/app.hpp
    src/main.cpp
    src/oath_selection.hpp
    src/ui_config.hpp
    src/demand_render.hpp
    src/imgui_demand_render.hpp
    resources/BaZhen.rc
    resources/bazhen.ico
    resources/resource.h
)
target_include_directories(BaZhen PRIVATE resources)
target_link_libraries(BaZhen PRIVATE bazhen_core imgui)

# 实时回归测试保留控制台入口，方便输出 PASS/FAIL 诊断信息。
add_executable(BaZhenLiveTest
    src/live_self_test.cpp
)
target_link_libraries(BaZhenLiveTest PRIVATE bazhen_core)

# 历史圈部分入城的离线回归，不连接游戏。
add_executable(BaZhenAllocationTest src/historical_batch_test.cpp)

# 统一逐人分配：能力补缺、本人相性和动态历史归队的离线回归。
add_executable(BaZhenOfficerAllocationTest src/officer_allocation_test.cpp)

# 太守全局匹配的离线回归，不连接游戏。
add_executable(BaZhenGovernorMatchingTest src/governor_matching_test.cpp)

# 军师全局匹配及动态优先系数的离线回归，不连接游戏。
add_executable(BaZhenTacticianMatchingTest src/tactician_matching_test.cpp)

# 有向圈子及亲子召唤规则的离线回归，不连接游戏。
add_executable(BaZhenRelationCirclesTest src/relation_circles_test.cpp)

add_executable(BaZhenAllocationRelationsTest src/allocation_relations_test.cpp)
target_link_libraries(BaZhenAllocationRelationsTest PRIVATE bazhen_core)

# 金兰弹窗整组勾选与4人上限的离线回归，不连接游戏。
add_executable(BaZhenOathSelectionTest src/oath_selection_test.cpp)

# 配偶分组、人数及关系冲突的离线回归，不连接游戏。
add_executable(BaZhenSpouseRulesTest src/spouse_rules_test.cpp)
target_link_libraries(BaZhenSpouseRulesTest PRIVATE bazhen_core)

# 相生增删/金兰清理事务的离线回归：覆盖关系交叉、旧表隔离与失败恢复。
add_executable(BaZhenAffinityRemovalTest src/affinity_removal_test.cpp)

# 资源分配离线回归：剿匪留兵、无匪后方归零、全后方补缺及三项资源守恒。
add_executable(BaZhenResourceAllocationTest src/resource_allocation_test.cpp)

# 城市分类离线回归：同盟期限、管理范围、支援覆盖与资源联动。
add_executable(BaZhenCityClassificationTest src/city_classification_test.cpp)

# 按需重绘的调度与真实ImGui交互离线测试，不连接游戏、不创建原生窗口。
add_executable(BaZhenDemandRenderTest src/demand_render_test.cpp)
add_executable(BaZhenUiDemandTest src/ui_demand_test.cpp src/app.cpp)
target_link_libraries(BaZhenUiDemandTest PRIVATE bazhen_core imgui)
enable_testing()
add_test(NAME historical_batch COMMAND BaZhenAllocationTest)
add_test(NAME officer_allocation COMMAND BaZhenOfficerAllocationTest)
add_test(NAME governor_matching COMMAND BaZhenGovernorMatchingTest)
add_test(NAME tactician_matching COMMAND BaZhenTacticianMatchingTest)
add_test(NAME relation_circles COMMAND BaZhenRelationCirclesTest)
add_test(NAME allocation_relations COMMAND BaZhenAllocationRelationsTest)
add_test(NAME oath_selection COMMAND BaZhenOathSelectionTest)
add_test(NAME spouse_rules COMMAND BaZhenSpouseRulesTest)
add_test(NAME affinity_removal COMMAND BaZhenAffinityRemovalTest)
add_test(NAME resource_allocation COMMAND BaZhenResourceAllocationTest)
add_test(NAME city_classification COMMAND BaZhenCityClassificationTest)
add_test(NAME demand_render COMMAND BaZhenDemandRenderTest)
add_test(NAME ui_demand COMMAND BaZhenUiDemandTest)

if(MINGW)
    # 把体积较大的 GCC/C++ 运行库静态链接进 exe，小型线程运行库 DLL 则在
    # 每次构建后自动复制到 exe 旁。这样整个输出目录拷到其他 Windows 电脑后，
    # 不要求目标电脑安装 CLion、MinGW 或 Visual C++ 运行库。
    target_link_options(BaZhen PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenLiveTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenAllocationTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenOfficerAllocationTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenGovernorMatchingTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenTacticianMatchingTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenRelationCirclesTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenAllocationRelationsTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenOathSelectionTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenSpouseRulesTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenAffinityRemovalTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenResourceAllocationTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenCityClassificationTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenDemandRenderTest PRIVATE -static-libgcc -static-libstdc++)
    target_link_options(BaZhenUiDemandTest PRIVATE -static-libgcc -static-libstdc++)
    get_filename_component(MINGW_RUNTIME_DIR "${CMAKE_CXX_COMPILER}" DIRECTORY)
    foreach(target BaZhen BaZhenLiveTest BaZhenAllocationTest BaZhenOfficerAllocationTest BaZhenGovernorMatchingTest BaZhenTacticianMatchingTest BaZhenRelationCirclesTest BaZhenAllocationRelationsTest BaZhenOathSelectionTest BaZhenSpouseRulesTest BaZhenAffinityRemovalTest BaZhenResourceAllocationTest BaZhenCityClassificationTest BaZhenDemandRenderTest BaZhenUiDemandTest)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${MINGW_RUNTIME_DIR}/libwinpthread-1.dll"
                "$<TARGET_FILE_DIR:${target}>/libwinpthread-1.dll"
        )
    endforeach()
endif()

foreach(target imgui bazhen_core BaZhen BaZhenLiveTest BaZhenAllocationTest BaZhenOfficerAllocationTest BaZhenGovernorMatchingTest BaZhenTacticianMatchingTest BaZhenRelationCirclesTest BaZhenAllocationRelationsTest BaZhenOathSelectionTest BaZhenSpouseRulesTest BaZhenAffinityRemovalTest BaZhenResourceAllocationTest BaZhenCityClassificationTest BaZhenDemandRenderTest BaZhenUiDemandTest)
    # 两套编译器都开启较严格警告。/utf-8 保证中文源码和字符串按 UTF-8 解释；
    # WIN32_LEAN_AND_MEAN/NOMINMAX 则减少 Windows.h 内容及 min/max 宏冲突。
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /W4 /permissive- /EHsc)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endforeach()

# `cmake --install` 时只安装面向用户的 GUI 可执行文件；运行时 DLL 由上面复制。
install(TARGETS BaZhen RUNTIME DESTINATION .)
