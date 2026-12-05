#include "app.hpp"
#include "demand_render.hpp"
#include "imgui_demand_render.hpp"
#include "resource.h"
#include "ui_config.hpp"

#include <Windows.h>
#include <d3d11.h>

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_impl_dx11.h>
#include <imgui_impl_win32.h>

#include <iterator>
#include <chrono>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND window, UINT message, WPARAM wparam, LPARAM lparam);

// 本文件负责程序“外壳”：创建原生 Win32 窗口、初始化 DirectX 11 和 ImGui，
// 每帧调用 App::render()，退出时按相反顺序释放资源。游戏功能在 app/game_memory。
namespace {

// 这些是 DirectX 的 COM 接口指针。COM 对象使用引用计数，取得后必须 Release；
// cleanup_* 在释放后置 nullptr，可防止重复释放。它们只在 UI 主线程访问。
ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swap_chain = nullptr;
ID3D11RenderTargetView* g_render_target = nullptr;
UINT g_resize_width = 0;
UINT g_resize_height = 0;
bool g_redraw_requested = true;
bool g_hover_changed = false;

void create_render_target() {
    // swap chain 的 back buffer 是最终显示到窗口的纹理；ImGui 需要一个
    // RenderTargetView 才能把三角形/文字绘制进去。GetBuffer 增加引用计数，
    // 创建视图后立即 Release 临时 back_buffer，视图本身仍持有所需资源。
    ID3D11Texture2D* back_buffer = nullptr;
    g_swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    if (back_buffer) {
        g_device->CreateRenderTargetView(back_buffer, nullptr, &g_render_target);
        back_buffer->Release();
    }
}

void cleanup_render_target() {
    // 窗口改变大小前必须先释放旧尺寸的视图，ResizeBuffers 才能成功。
    if (g_render_target) {
        g_render_target->Release();
        g_render_target = nullptr;
    }
}

bool create_device(HWND window) {
    // 双缓冲减少画面撕裂：一张正在显示，另一张由程序绘制。RGBA8 是普通
    // 8 位颜色格式；SampleDesc.Count=1 表示不启用多重采样。
    DXGI_SWAP_CHAIN_DESC description{};
    description.BufferCount = 2;
    description.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.OutputWindow = window;
    description.SampleDesc.Count = 1;
    description.Windowed = TRUE;
    description.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    // 优先请求 D3D 11，旧显卡可退到 10；实际选择结果写入 selected_level。
    constexpr D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    D3D_FEATURE_LEVEL selected_level{};
    const HRESULT result = D3D11CreateDeviceAndSwapChain(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        0,
        levels,
        static_cast<UINT>(std::size(levels)),
        D3D11_SDK_VERSION,
        &description,
        &g_swap_chain,
        &g_device,
        &selected_level,
        &g_context);
    if (FAILED(result)) {
        return false;
    }
    create_render_target();
    return g_render_target != nullptr;
}

void cleanup_device() {
    // 按依赖关系的逆序释放：视图 -> 交换链 -> 上下文 -> 设备。
    cleanup_render_target();
    if (g_swap_chain) {
        g_swap_chain->Release();
        g_swap_chain = nullptr;
    }
    if (g_context) {
        g_context->Release();
        g_context = nullptr;
    }
    if (g_device) {
        g_device->Release();
        g_device = nullptr;
    }
}

LRESULT WINAPI window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    // 不把WM_TIMER/WM_SETCURSOR等无画面变化的消息当成重绘理由。
    switch (message) {
        case WM_MOUSEMOVE: case WM_NCMOUSEMOVE:
        case WM_MOUSELEAVE: case WM_NCMOUSELEAVE:
            g_hover_changed = true;
            [[fallthrough]];
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN: case WM_XBUTTONUP: case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL: case WM_MOUSEHWHEEL:
        case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYDOWN: case WM_SYSKEYUP:
        case WM_CHAR: case WM_UNICHAR: case WM_IME_COMPOSITION:
        case WM_SETFOCUS: case WM_KILLFOCUS: case WM_ACTIVATEAPP:
        case WM_SIZE: case WM_SHOWWINDOW: case WM_DISPLAYCHANGE: case WM_DPICHANGED:
        case WM_CAPTURECHANGED:
            g_redraw_requested = true;
            break;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            BeginPaint(window, &paint);
            EndPaint(window, &paint);
            g_redraw_requested = true;
            return 0;
        }
        default:
            break;
    }
    // Windows 把鼠标、键盘、缩放、关闭等事件送到窗口过程。先交给 ImGui，
    // 若它已经消费事件就直接返回；其余只处理本程序关心的少数消息。
    if (ImGui_ImplWin32_WndProcHandler(window, message, wparam, lparam)) {
        return TRUE;
    }
    switch (message) {
        case WM_SIZE:
            // 这里只记录新尺寸，不在消息回调里立刻重建图形资源；主循环会在
            // 安全位置完成。最小化时宽高可能为 0，不能据此创建缓冲区。
            if (wparam != SIZE_MINIMIZED) {
                g_resize_width = static_cast<UINT>(LOWORD(lparam));
                g_resize_height = static_cast<UINT>(HIWORD(lparam));
            }
            return 0;
        case WM_SYSCOMMAND:
            // 屏蔽 Alt 激活系统菜单产生的 SC_KEYMENU，避免出现空菜单/提示音。
            if ((wparam & 0xFFF0U) == SC_KEYMENU) {
                return 0;
            }
            break;
        case WM_DESTROY:
            // 投递 WM_QUIT，让主循环自然结束并统一清理，而不是在回调内退出进程。
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

void configure_style() {
    // 以 ImGui 浅色主题为基础，调整成接近传统 Windows 数据编辑器的高对比
    // 表格风格。颜色分量范围是 0.0～1.0，最后一个分量是透明度 alpha。
    ImGui::StyleColorsLight();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 0.0F;
    style.ChildRounding = 0.0F;
    style.PopupRounding = 0.0F;
    style.FrameRounding = 0.0F;
    style.GrabRounding = 0.0F;
    style.ScrollbarRounding = 0.0F;
    style.WindowBorderSize = 0.0F;
    style.ChildBorderSize = 1.0F;
    style.FrameBorderSize = 1.0F;
    style.CellPadding = ImVec2(6.0F, 3.0F);
    style.WindowPadding = ImVec2(8.0F, 6.0F);
    style.FramePadding = ImVec2(6.0F, 3.0F);
    style.ItemSpacing = ImVec2(6.0F, 4.0F);

    auto& colors = style.Colors;
    colors[ImGuiCol_Text] = ImVec4(0.04F, 0.04F, 0.04F, 1.00F);
    colors[ImGuiCol_TextDisabled] = ImVec4(0.38F, 0.38F, 0.38F, 1.00F);
    colors[ImGuiCol_WindowBg] = ImVec4(0.98F, 0.98F, 0.97F, 1.00F);
    colors[ImGuiCol_ChildBg] = ImVec4(0.98F, 0.98F, 0.97F, 1.00F);
    colors[ImGuiCol_PopupBg] = ImVec4(1.00F, 1.00F, 1.00F, 1.00F);
    colors[ImGuiCol_Border] = ImVec4(0.66F, 0.66F, 0.66F, 1.00F);
    colors[ImGuiCol_BorderShadow] = ImVec4(0.00F, 0.00F, 0.00F, 0.00F);
    colors[ImGuiCol_FrameBg] = ImVec4(1.00F, 1.00F, 1.00F, 1.00F);
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.90F, 0.94F, 0.98F, 1.00F);
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.82F, 0.89F, 0.96F, 1.00F);
    colors[ImGuiCol_TitleBg] = ImVec4(0.94F, 0.94F, 0.93F, 1.00F);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.91F, 0.92F, 0.92F, 1.00F);
    colors[ImGuiCol_MenuBarBg] = ImVec4(0.95F, 0.95F, 0.94F, 1.00F);
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.94F, 0.94F, 0.94F, 1.00F);
    colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.72F, 0.72F, 0.72F, 1.00F);
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.62F, 0.62F, 0.62F, 1.00F);
    colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.52F, 0.52F, 0.52F, 1.00F);
    colors[ImGuiCol_CheckMark] = ImVec4(0.05F, 0.32F, 0.68F, 1.00F);
    colors[ImGuiCol_SliderGrab] = ImVec4(0.35F, 0.55F, 0.78F, 1.00F);
    colors[ImGuiCol_Button] = ImVec4(0.94F, 0.94F, 0.93F, 1.00F);
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.86F, 0.91F, 0.97F, 1.00F);
    colors[ImGuiCol_ButtonActive] = ImVec4(0.78F, 0.86F, 0.94F, 1.00F);
    colors[ImGuiCol_Header] = ImVec4(0.83F, 0.90F, 0.97F, 1.00F);
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.75F, 0.85F, 0.95F, 1.00F);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.68F, 0.80F, 0.92F, 1.00F);
    colors[ImGuiCol_Separator] = ImVec4(0.68F, 0.68F, 0.68F, 1.00F);
    colors[ImGuiCol_SeparatorHovered] = ImVec4(0.40F, 0.58F, 0.78F, 1.00F);
    colors[ImGuiCol_ResizeGrip] = ImVec4(0.45F, 0.60F, 0.76F, 0.18F);
    colors[ImGuiCol_TableHeaderBg] = ImVec4(0.93F, 0.93F, 0.92F, 1.00F);
    colors[ImGuiCol_TableBorderStrong] = ImVec4(0.66F, 0.66F, 0.66F, 1.00F);
    colors[ImGuiCol_TableBorderLight] = ImVec4(0.84F, 0.84F, 0.84F, 1.00F);
    colors[ImGuiCol_TableRowBg] = ImVec4(1.00F, 1.00F, 1.00F, 1.00F);
    colors[ImGuiCol_TableRowBgAlt] = ImVec4(0.97F, 0.97F, 0.97F, 1.00F);
    colors[ImGuiCol_TextSelectedBg] = ImVec4(0.62F, 0.78F, 0.94F, 0.55F);
    colors[ImGuiCol_NavHighlight] = ImVec4(0.30F, 0.55F, 0.82F, 0.80F);
    // 这一步统一放大 padding、圆角、滚动条等几何尺寸；字体单独按同倍率加载。
    style.ScaleAllSizes(bazhen::ui::kScale);
}

void load_chinese_font() {
    // ImGui 默认字体不含完整中文。优先使用 Windows 自带微软雅黑，其次黑体；
    // GetGlyphRangesChineseFull 构建中文字形范围。目标电脑不需要随包携带字体。
    ImGuiIO& io = ImGui::GetIO();
    constexpr const char* regular_candidates[]{
        "C:\\Windows\\Fonts\\msyh.ttc",
        "C:\\Windows\\Fonts\\simhei.ttf",
    };
    bool regular_loaded = false;
    for (const char* path : regular_candidates) {
        if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
            io.Fonts->AddFontFromFileTTF(
                path,
                bazhen::ui::scaled(bazhen::ui::kBaseFontSize),
                nullptr,
                io.Fonts->GetGlyphRangesChineseFull());
            regular_loaded = true;
            break;
        }
    }
    // 极少数精简系统没有候选字体时退回默认字体，程序仍能启动，但中文可能缺字。
    if (!regular_loaded) {
        io.Fonts->AddFontDefault();
    }

}

}  // namespace

int WINAPI WinMain(HINSTANCE instance, HINSTANCE, LPSTR, int) {
    // WinMain 是 Windows GUI 子系统入口（不同于控制台程序的 main）。先启用
    // DPI 感知，避免系统把整个窗口当低分辨率位图二次缩放导致模糊。
    ImGui_ImplWin32_EnableDpiAwareness();
    // 图标已由 .rc 资源编译进 exe；同一资源同时用于任务栏大图标和窗口小图标。
    HICON app_icon = LoadIconW(instance, MAKEINTRESOURCEW(IDI_BAZHEN_ICON));
    const WNDCLASSEXW window_class{
        sizeof(WNDCLASSEXW), CS_CLASSDC, window_proc, 0L, 0L, instance,
        app_icon,
        LoadCursorW(nullptr, IDC_ARROW),
        nullptr,
        nullptr,
        L"BaZhenTrainerWindow",
        app_icon};
    // “窗口类”是 Windows 的创建模板，注册后再用类名创建具体窗口实例。
    RegisterClassExW(&window_class);
    HWND window = CreateWindowW(
        window_class.lpszClassName,
        L"八阵图 · 三国志8 重制版修改器",
        WS_OVERLAPPEDWINDOW,
        80,
        60,
        1180,
        760,
        nullptr,
        nullptr,
        window_class.hInstance,
        nullptr);
    // 初始化失败也走完整清理，并弹出用户可见的错误；返回非零代表异常退出。
    if (!window || !create_device(window)) {
        cleanup_device();
        if (window) {
            DestroyWindow(window);
        }
        UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
        MessageBoxW(nullptr, L"DirectX 11 初始化失败。", L"八阵图", MB_ICONERROR);
        return 1;
    }

    ShowWindow(window, SW_SHOWDEFAULT);
    UpdateWindow(window);

    // 创建 ImGui 上下文并连接两个后端：Win32 负责输入/窗口，DX11 负责绘制。
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // 不生成 imgui.ini，便携包不会在目标电脑旁额外留下布局配置文件。
    io.IniFilename = nullptr;
    configure_style();
    load_chinese_font();
    ImGui_ImplWin32_Init(window);
    ImGui_ImplDX11_Init(g_device, g_context);

    // 主循环可分为三段：处理 Windows 消息 -> 构造 ImGui 本帧 -> 提交并显示。
    // app 是栈对象，退出循环后析构，其 GameMemory 成员会自动 Detach（RAII）。
    bazhen::App app;
    bazhen::DemandRender redraw;
    const auto epoch = std::chrono::steady_clock::now();
    const auto clock_now = [&] {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - epoch).count();
    };
    bool occluded = false;
    double next_visibility_check = 0.0;
    bool done = false;
    while (!done) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0U, 0U, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
            if (message.message == WM_QUIT) {
                done = true;
            }
        }
        if (done) {
            break;
        }
        double now = clock_now();
        if (app.update(now)) {
            redraw.request(now);
        }
        if (g_redraw_requested) {
            redraw.request(now, g_hover_changed);
            g_redraw_requested = g_hover_changed = false;
            next_visibility_check = now;
        }
        const bool minimized = IsIconic(window) != FALSE;
        if (occluded && !minimized && now >= next_visibility_check) {
            occluded = g_swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED;
            next_visibility_check = now + 0.25;
            if (!occluded) {
                redraw.request(now);
            }
        }
        const double next_frame = redraw.deadline(!minimized && !occluded);
        if (now < next_frame) {
            double next_work = std::min(next_frame, app.next_update_time());
            if (occluded && !minimized) {
                next_work = std::min(next_work, next_visibility_check);
            }
            MsgWaitForMultipleObjectsEx(
                0, nullptr, bazhen::DemandRender::wait_milliseconds(now, next_work),
                QS_ALLINPUT, MWMO_INPUTAVAILABLE);
            continue;
        }
        // 在这里响应 window_proc 记录的尺寸变化，重建与窗口等大的后备缓冲视图。
        if (g_resize_width != 0 && g_resize_height != 0) {
            cleanup_render_target();
            g_swap_chain->ResizeBuffers(0, g_resize_width, g_resize_height, DXGI_FORMAT_UNKNOWN, 0);
            g_resize_width = g_resize_height = 0;
            create_render_target();
        }

        // NewFrame 收集本帧输入并清空绘制列表；App::render 只描述控件；
        // ImGui::Render 将描述转换为顶点/索引，DX11 后端最终绘制。
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        app.render();
        ImGui::Render();

        constexpr float clear_color[4]{0.98F, 0.98F, 0.97F, 1.0F};
        g_context->OMSetRenderTargets(1, &g_render_target, nullptr);
        g_context->ClearRenderTargetView(g_render_target, clear_color);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        const HRESULT presented = g_swap_chain->Present(1, 0);
        occluded = presented == DXGI_STATUS_OCCLUDED;
        now = clock_now();
        next_visibility_check = now + 0.25;
        if (FAILED(presented)) {
            // 设备丢失时退出，不能围绕一个失败的Present无限空转。
            done = true;
        }

        // 这里只查询固定版本ImGui的过渡状态，不重读游戏。普通悬停保持静止
        // 后会睡眠；按住输入、弹窗淡入淡出、排队输入需要少量后续帧。
        const bool foreground = GetForegroundWindow() == window;
        redraw.rendered(now, bazhen::imgui_needs_followup_frames(foreground),
                        foreground && io.WantTextInput);
    }

    // 严格按初始化的反顺序关闭后端、上下文、DirectX、窗口和窗口类。
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanup_device();
    DestroyWindow(window);
    UnregisterClassW(window_class.lpszClassName, window_class.hInstance);
    return 0;
}
