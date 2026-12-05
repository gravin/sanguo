#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace bazhen {

// 只安排有原因的帧：输入后的短暂收尾、延迟提示、光标闪烁和按住操作。
// 所有时间来自独立单调时钟；没有工作时返回infinity，让消息循环真正睡眠。
class DemandRender {
public:
    static constexpr double idle = std::numeric_limits<double>::infinity();
    static constexpr double frame_interval = 1.0 / 30.0;

    void request(double now, bool hover_changed = false) {
        pending_ = std::max(pending_, 3);
        if (hover_changed) {
            // ImGui的短/长悬停延迟及tooltip自动尺寸可能跨帧完成。
            hover_probes_ = {now + 0.20, now + 0.50, now + 0.80};
        }
    }

    [[nodiscard]] double deadline(bool drawable = true) const {
        if (!drawable) {
            return idle;
        }
        double next = pending_ > 0 ? 0.0 : idle;
        next = std::min(next, blink_);
        for (const double probe : hover_probes_) {
            next = std::min(next, probe);
        }
        return std::max(last_frame_ + frame_interval, next);
    }

    void rendered(double now, bool continuous_input, bool text_input) {
        for (double& probe : hover_probes_) {
            if (probe <= now) {
                probe = idle;
                pending_ = std::max(pending_, 2);
            }
        }
        pending_ = std::max(0, pending_ - 1);
        if (continuous_input) {
            pending_ = std::max(pending_, 1);
        }
        blink_ = text_input ? now + 0.25 : idle;
        last_frame_ = now;
    }

    // Win32的INFINITE为0xffffffff；向上取整，避免不足1ms时反复空转。
    static unsigned wait_milliseconds(double now, double next) {
        if (!std::isfinite(next)) {
            return 0xffffffffU;
        }
        return static_cast<unsigned>(std::clamp(
            std::ceil((next - now) * 1000.0), 0.0, 4294967294.0));
    }

private:
    int pending_{3};
    double last_frame_{-frame_interval};
    double blink_{idle};
    std::array<double, 3> hover_probes_{idle, idle, idle};
};

}  // namespace bazhen
