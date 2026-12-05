#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <optional>

namespace bazhen {

// 仅用于城市补缺与等效均值；不改武将原属性、太守评分或军师任职条件。
// 输入0～100对应有效能力0～180，必须逐人逐项转换，不能转换总和/平均值。
inline constexpr double effective_ability(double value) {
    return value + 2.0 * std::max(value - 60.0, 0.0);
}

inline constexpr double equivalent_ability(double effective_value) {
    return effective_value <= 60.0 ? effective_value : (effective_value + 120.0) / 3.0;
}

template <typename OfficerType>
inline std::array<double, 4> effective_officer_abilities(const OfficerType& officer) {
    return {effective_ability(officer.leadership), effective_ability(officer.martial),
            effective_ability(officer.intelligence), effective_ability(officer.politics)};
}

struct AbilityAverage {
    double original{};
    double equivalent{};
    bool highlight{};
};

// 界面按当前人数显示；分配算法按最大人数计算需求，二者不可混用。
inline std::optional<AbilityAverage> ability_average_summary(
    double original_total, double effective_total, std::size_t current_count, double target) {
    if (current_count == 0) return std::nullopt;
    const double count = static_cast<double>(current_count);
    const double equivalent = equivalent_ability(effective_total / count);
    return AbilityAverage{original_total / count, equivalent,
                          std::abs(equivalent - target) >= 20.0};
}

} // namespace bazhen
