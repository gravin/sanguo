#include "app.hpp"
#include "demand_render.hpp"
#include "imgui_demand_render.hpp"

#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
}

// 只构建ImGui帧，不创建原生窗口、不连接游戏、不发送系统输入。
int main() {
    ImGui::CreateContext();
    try {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = {1180, 760};
        unsigned char* pixels{};
        int width{}, height{};
        io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
        bazhen::DemandRender policy;
        double now = 0.0, previous = -1.0 / 30;
        int clicks = 0, tooltips = 0;
        char input[64]{};
        ImVec2 button_center{}, input_center{};
        const auto frame = [&] {
            io.DeltaTime = static_cast<float>(std::max(0.001, now - previous));
            previous = now;
            ImGui::NewFrame();
            ImGui::SetNextWindowPos({20, 20});
            ImGui::SetNextWindowSize({500, 300});
            ImGui::Begin("offline form", nullptr, ImGuiWindowFlags_NoSavedSettings);
            if (ImGui::Button("click")) ++clicks;
            const auto button_min = ImGui::GetItemRectMin();
            const auto button_max = ImGui::GetItemRectMax();
            button_center = {(button_min.x + button_max.x) / 2, (button_min.y + button_max.y) / 2};
            if (ImGui::BeginItemTooltip()) {
                ++tooltips;
                ImGui::TextUnformatted("delayed help");
                ImGui::EndTooltip();
            }
            ImGui::InputText("search", input, sizeof(input));
            const auto input_min = ImGui::GetItemRectMin();
            const auto input_max = ImGui::GetItemRectMax();
            input_center = {(input_min.x + input_max.x) / 2, (input_min.y + input_max.y) / 2};
            ImGui::End();
            ImGui::Render();
            policy.rendered(now, bazhen::imgui_needs_followup_frames(true), io.WantTextInput);
        };
        const auto settle = [&](int limit = 40) {
            int frames = 0;
            while (std::isfinite(policy.deadline())) {
                check(++frames <= limit, "static form must settle without continuous frames");
                now = std::max(now, policy.deadline());
                frame();
            }
        };
        settle();
        now += 10.0;
        io.AddMousePosEvent(button_center.x, button_center.y);
        policy.request(now, true);
        settle();
        check(tooltips > 0, "delayed tooltip must appear without further mouse movement");
        now += 10.0;
        io.AddMouseButtonEvent(0, true);
        io.AddMouseButtonEvent(0, false);
        policy.request(now);
        settle();
        check(clicks == 1, "queued press/release must be processed exactly once");

        now += 10.0;
        io.AddMousePosEvent(input_center.x, input_center.y);
        io.AddMouseButtonEvent(0, true);
        io.AddMouseButtonEvent(0, false);
        policy.request(now);
        for (int i = 0; i < 6; ++i) {
            now = std::max(now, policy.deadline());
            frame();
        }
        check(io.WantTextInput, "text focus must survive demand rendering");
        io.AddInputCharactersUTF8("abc");
        policy.request(now);
        for (int i = 0; i < 6; ++i) {
            now = std::max(now, policy.deadline());
            frame();
        }
        check(std::strcmp(input, "abc") == 0, "text input must not be lost across idle frames");
        check(policy.deadline() - now >= 0.24, "focused text must use slow caret ticks");

        // 实际App的未连接界面也能在任意间隔正常构帧，update不会自行刷新/Attach。
        io.AddFocusEvent(false);
        bazhen::App app;
        for (double time : {0.0, 0.25, 10000.0}) {
            check(!app.update(time) && std::isinf(app.next_update_time()),
                  "idle app must not poll game data or schedule updates");
            io.DeltaTime = 0.033F;
            ImGui::NewFrame();
            app.render();
            ImGui::Render();
        }
        ImGui::DestroyContext();
        std::cout << "PASS UI demand: tooltip, queued click, text input, caret and idle App (no game)\n";
        return 0;
    } catch (const std::exception& error) {
        ImGui::DestroyContext();
        std::cerr << "FAIL UI demand: " << error.what() << '\n';
        return 1;
    }
}
