#pragma once

namespace bazhen::ui {

// 全局界面缩放只改这一处。窗口留白、按钮、复选框、表格行高等由 main.cpp
// 对 ImGuiStyle 调用 ScaleAllSizes(kScale)，代码中自定义宽高则经过 scaled()。
// 字体在 `基础字号 * kScale` 的真实像素尺寸重新栅格化，不是把小字位图拉伸，
// 所以增大后仍清晰。若觉得整体太大/太小，优先调整 kScale，不要逐控件改数字。
inline constexpr float kScale = 1.48F;
// kBaseFontSize 是缩放为 100% 时的中文字体像素大小。
inline constexpr float kBaseFontSize = 17.0F;

[[nodiscard]] constexpr float scaled(float value) {
    // constexpr 表示参数在编译期已知时可由编译器直接算出，不产生额外运行成本。
    return value * kScale;
}

}  // namespace bazhen::ui
