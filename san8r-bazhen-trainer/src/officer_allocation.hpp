#pragma once

#include "historical_factions.hpp"
#include "ability_value.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <unordered_set>

namespace bazhen {

inline int allocation_affinity_score(int compatibility,
                                     std::optional<int> city_compatibility) {
    if (!city_compatibility) {
        return 50;
    }
    const int straight = std::abs(compatibility - *city_compatibility);
    const int distance = std::min(straight, 150 - straight);
    return static_cast<int>(std::lround(100.0 * (75 - distance) / 75.0));
}

// 城市/候选已逐人转换为有效能力；targets仍是界面输入的0～100等效目标。
// 硬圈与散将共用，不除以候选人数，也不额外添加人数惩罚。
inline double allocation_deficit_benefit(
    std::size_t capacity, const std::array<double, 4>& effective_totals,
    const std::array<double, 4>& targets, const std::array<double, 4>& effective_values) {
    if (capacity == 0) {
        return 0.0;
    }
    const double denominator = static_cast<double>(capacity) * effective_ability(100.0);
    double benefit = 0.0;
    for (std::size_t x = 0; x < effective_values.size(); ++x) {
        const double gap = static_cast<double>(capacity) * effective_ability(targets[x]) - effective_totals[x];
        const double before = std::max(gap, 0.0) / denominator;
        const double after = std::max(gap - effective_values[x], 0.0) / denominator;
        benefit += before * before - after * after;
    }
    return benefit * static_cast<double>(capacity);
}

// 只记录本轮计划中已入城的人，不读取武将原城市，也不按同阵营人数累加。
class CityHistoricalPresence {
public:
    void add(std::uint16_t officer_id) {
        officer_ids_.insert(officer_id);
        const auto leader = leader_for(officer_id);
        if (leader != 0) {
            faction_leaders_.insert(leader);
        }
    }

    [[nodiscard]] int score(std::uint16_t candidate_id) const {
        const auto leader = leader_for(candidate_id);
        if (leader == 0) {
            return 0;
        }
        if (officer_ids_.contains(leader)) {
            return 100;
        }
        return faction_leaders_.contains(leader) ? 60 : 0;
    }

private:
    static std::uint16_t leader_for(std::uint16_t officer_id) {
        return officer_id < historical_factions::kLeaderByOfficerId.size()
                   ? historical_factions::kLeaderByOfficerId[officer_id]
                   : 0;
    }

    std::unordered_set<std::uint16_t> officer_ids_;
    std::unordered_set<std::uint16_t> faction_leaders_;
};

struct IndividualAllocationCandidate {
    std::size_t officer{};
    std::size_t city{};
    double priority{};
    int affinity{};
    int history{};

    [[nodiscard]] int fit_x100() const {
        // 保留精度：F=85%本人相性+15%历史归队分。
        return 85 * affinity + 15 * history;
    }
};

// 输入仅含未分配武将和未满城市；同分保留首项，不增加额外排序。
inline std::optional<IndividualAllocationCandidate> select_officer_city(
    std::span<const IndividualAllocationCandidate> candidates) {
    double maximum_priority = 0.0;
    for (const auto& candidate : candidates) {
        maximum_priority = std::max(maximum_priority, candidate.priority);
    }
    constexpr double epsilon = 1e-12;
    const double threshold = maximum_priority > epsilon ? maximum_priority * 0.9 : 0.0;
    std::optional<IndividualAllocationCandidate> best;
    for (const auto& candidate : candidates) {
        if (candidate.priority + epsilon < threshold) {
            continue;
        }
        if (!best || candidate.fit_x100() > best->fit_x100()) {
            best = candidate;
        }
    }
    return best;
}

}  // namespace bazhen
