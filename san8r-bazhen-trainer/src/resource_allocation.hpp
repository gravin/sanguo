#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numeric>
#include <stdexcept>
#include <utility>
#include <vector>

namespace bazhen {

// 原资源分配算法：先满足最低储备，总量不足时取消储备，再按最大余数法分配。
inline std::vector<std::uint64_t> allocate_resource(
    std::uint64_t total,
    const std::vector<std::uint64_t>& requested_floors,
    const std::vector<double>& weights) {
    if (requested_floors.size() != weights.size()) {
        throw std::invalid_argument("resource floors and weights must have equal sizes");
    }
    std::vector<std::uint64_t> floors = requested_floors;
    auto floor_sum = std::accumulate(floors.begin(), floors.end(), std::uint64_t{0});
    if (floor_sum > total) {
        std::fill(floors.begin(), floors.end(), 0);
        floor_sum = 0;
    }
    const auto remaining_total = total - floor_sum;
    const double weight_sum = std::accumulate(weights.begin(), weights.end(), 0.0);
    if (remaining_total > 0 && weight_sum <= 0.0) {
        throw std::invalid_argument("remaining resources require a positive-weight target");
    }
    std::vector<std::uint64_t> result = floors;
    std::vector<std::pair<double, std::size_t>> remainders;
    std::uint64_t distributed = 0;
    for (std::size_t index = 0; index < result.size(); ++index) {
        const double exact = weight_sum > 0.0
                                 ? static_cast<double>(remaining_total) * weights[index] / weight_sum
                                 : 0.0;
        const auto whole = static_cast<std::uint64_t>(std::floor(exact));
        result[index] += whole;
        distributed += whole;
        remainders.emplace_back(exact - static_cast<double>(whole), index);
    }
    std::stable_sort(remainders.begin(), remainders.end(), [](const auto& left,
                                                           const auto& right) {
        return left.first > right.first;
    });
    for (std::uint64_t index = 0; index < remaining_total - distributed; ++index) {
        ++result[remainders[static_cast<std::size_t>(index) % remainders.size()].second];
    }
    return result;
}

struct TroopAllocationCity {
    std::uint64_t current_troops{};
    std::uint64_t minimum_troops{};
    double weight{}; // 前线/支援为正，后方为0。
    std::uint64_t bandit_reserve{}; // 按本城贼王兵力计算的优先剿匪驻军。
};

// 输入仅包含勾选城市。先满足剿匪驻军，余兵再按原前线/支援规则分配，
// 无贼王的后方不参加分配。有贼王但总兵不足时，仅按各城剿匪需求比例分兵。
// 全为后方时，只为补足剿匪缺口调兵；原已足额或没有贼王则原样返回。
inline std::vector<std::uint64_t> allocate_city_troops(
    const std::vector<TroopAllocationCity>& cities) {
    std::uint64_t total = 0;
    std::uint64_t reserve_total = 0;
    std::vector<std::uint64_t> result, floors;
    std::vector<double> weights;
    std::vector<std::size_t> targets;
    for (std::size_t index = 0; index < cities.size(); ++index) {
        const auto& city = cities[index];
        total += city.current_troops;
        reserve_total += city.bandit_reserve;
        result.push_back(city.current_troops);
        if (city.weight > 0.0) {
            targets.push_back(index);
            floors.push_back(city.minimum_troops > city.bandit_reserve
                                 ? city.minimum_troops - city.bandit_reserve : 0);
            weights.push_back(city.weight);
        }
    }

    if (reserve_total > total) {
        // 储备不够时不能沿用 allocate_resource 的“取消全部最低储备”行为，
        // 否则剿匪城会重新归零。这里只给有剿匪需求的城市按比例分兵。
        std::vector<double> reserve_weights;
        for (const auto& city : cities) {
            reserve_weights.push_back(static_cast<double>(city.bandit_reserve));
        }
        return allocate_resource(total, std::vector<std::uint64_t>(cities.size(), 0),
                                 reserve_weights);
    }

    if (targets.empty()) {
        std::uint64_t shortage = 0;
        std::vector<std::uint64_t> donor_floors;
        std::vector<double> donor_weights;
        std::vector<std::size_t> donors;
        for (std::size_t index = 0; index < cities.size(); ++index) {
            const auto& city = cities[index];
            if (city.current_troops < city.bandit_reserve) {
                shortage += city.bandit_reserve - city.current_troops;
                result[index] = city.bandit_reserve;
            } else if (city.current_troops > city.bandit_reserve) {
                donors.push_back(index);
                donor_floors.push_back(0);
                donor_weights.push_back(
                    static_cast<double>(city.current_troops - city.bandit_reserve));
            }
        }
        if (shortage == 0) return result;
        // 只转移缺少的兵力；各供兵城按可供余兵比例分担，不动其自身剿匪驻军。
        const auto transfers = allocate_resource(shortage, donor_floors, donor_weights);
        for (std::size_t index = 0; index < donors.size(); ++index) {
            result[donors[index]] -= transfers[index];
        }
        return result;
    }

    const auto allocated = allocate_resource(total - reserve_total, floors, weights);
    for (std::size_t index = 0; index < cities.size(); ++index) {
        result[index] = cities[index].bandit_reserve;
    }
    for (std::size_t index = 0; index < targets.size(); ++index) {
        result[targets[index]] += allocated[index];
    }
    return result;
}

} // namespace bazhen
