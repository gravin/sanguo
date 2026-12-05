#pragma once

#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bazhen {

// 同盟期限只影响威胁判定，不改变城市所有权或管理范围。
enum class CityType : std::uint8_t {
    Frontline = 0,
    NearFrontline = 1,
    Rear = 2,
};

constexpr bool is_safe_alliance(std::uint8_t remaining_months) {
    return remaining_months > 3;
}

struct CityConnections {
    std::uintptr_t force_address{};
    std::vector<std::uint16_t> neighbors;
    std::uint32_t bandit_troops{};
};

struct CityClassification {
    CityType type{CityType::Rear};
    std::uint8_t friendly_neighbors{};  // 己方 + 同盟剩余超过3个月
    std::uint8_t enemy_neighbors{};
    bool ruler_dispatch_frontline{}; // 君主已解锁“派遣精兵（势）”的当前驻城。
    bool bandit_support{}; // 有贼兵而按支援城市分配的后方城。
};

// 输入来自已校验的城市表；下标即城市ID，0是无效城市。已解锁“派遣精兵（势）”
// 的君主驻城按前线参与后续全部分类，邻城统计仍保留真实关系。
inline std::vector<CityClassification> classify_city_connections(
    const std::vector<CityConnections>& cities,
    std::uintptr_t player_force,
    const std::unordered_set<std::uintptr_t>& safe_allies,
    std::uint16_t ruler_city_id = 0,
    bool ruler_dispatch_unlocked = false) {
    std::vector<CityClassification> result(cities.size());
    if (!player_force) return result;
    for (std::size_t id = 1; id < cities.size(); ++id) {
        const auto& city = cities[id];
        if (city.force_address != player_force) continue;
        for (const auto neighbor_id : city.neighbors) {
            const auto neighbor_force = cities[neighbor_id].force_address;
            if (!neighbor_force) continue;  // 无势力城市沿用原规则，不算敌城。
            if (neighbor_force == player_force || safe_allies.contains(neighbor_force)) {
                ++result[id].friendly_neighbors;
            } else {
                ++result[id].enemy_neighbors;
            }
        }
        if (result[id].enemy_neighbors) result[id].type = CityType::Frontline;
    }

    if (ruler_dispatch_unlocked && ruler_city_id > 0 && ruler_city_id < cities.size() &&
        cities[ruler_city_id].force_address == player_force) {
        result[ruler_city_id].type = CityType::Frontline;
        result[ruler_city_id].ruler_dispatch_frontline = true;
    }

    // 已直接相连的己方前线可以互相支援，仍保留前线类型，但不再要求专门
    // 的支援城。必须先识别全部前线，再计算需求，避免受城市遍历顺序影响。
    std::vector<bool> needs_support(cities.size(), false);
    for (std::size_t id = 1; id < cities.size(); ++id) {
        if (result[id].type != CityType::Frontline) continue;
        needs_support[id] = std::none_of(
            cities[id].neighbors.begin(), cities[id].neighbors.end(),
            [&](std::uint16_t neighbor_id) {
                return result[neighbor_id].type == CityType::Frontline;
            });
    }

    // 仅覆盖需要支援的前线；去冗余算法不变，候选仍严格限于己方非前线。
    struct SupportCandidate {
        std::uint16_t city_id{};
        std::vector<std::uint16_t> covered_frontlines;
        std::size_t connection_count{};
        bool active{true};
    };
    std::vector<SupportCandidate> candidates;
    std::vector<std::size_t> reference_count(cities.size(), 0);
    for (std::size_t id = 1; id < cities.size(); ++id) {
        const auto& city = cities[id];
        if (city.force_address != player_force || result[id].type == CityType::Frontline) {
            continue;
        }
        SupportCandidate candidate;
        candidate.city_id = static_cast<std::uint16_t>(id);
        for (const auto neighbor_id : city.neighbors) {
            if (cities[neighbor_id].force_address) ++candidate.connection_count;
            if (needs_support[neighbor_id]) {
                candidate.covered_frontlines.push_back(neighbor_id);
            }
        }
        if (candidate.covered_frontlines.empty()) continue;
        for (const auto frontline_id : candidate.covered_frontlines) {
            ++reference_count[frontline_id];
        }
        candidates.push_back(std::move(candidate));
    }
    std::stable_sort(candidates.begin(), candidates.end(),
        [](const SupportCandidate& left, const SupportCandidate& right) {
            if (left.covered_frontlines.size() != right.covered_frontlines.size()) {
                return left.covered_frontlines.size() < right.covered_frontlines.size();
            }
            if (left.connection_count != right.connection_count) {
                return left.connection_count < right.connection_count;
            }
            return left.city_id < right.city_id;
        });
    for (auto& candidate : candidates) {
        const bool removable = std::all_of(
            candidate.covered_frontlines.begin(), candidate.covered_frontlines.end(),
            [&](std::uint16_t frontline_id) { return reference_count[frontline_id] > 1; });
        if (!removable) continue;
        candidate.active = false;
        for (const auto frontline_id : candidate.covered_frontlines) {
            --reference_count[frontline_id];
        }
    }
    for (const auto& candidate : candidates) {
        if (candidate.active) result[candidate.city_id].type = CityType::NearFrontline;
    }

    // 完成前线支援筛选后，再把需要剿匪的己方后方城纳入支援分配。
    for (std::size_t id = 1; id < cities.size(); ++id) {
        if (cities[id].force_address == player_force && cities[id].bandit_troops > 0 &&
            result[id].type == CityType::Rear) {
            result[id].type = CityType::NearFrontline;
            result[id].bandit_support = true;
        }
    }
    return result;
}

}  // namespace bazhen
