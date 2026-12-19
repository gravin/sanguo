#pragma once

#include "relation_circles.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <queue>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bazhen {

// 智能分配的新任太守资格；固定阈值，不使用评分权重或目标平均值。
// 已保留的现任太守、君主/都督等固定任职不参加候选筛选。
template <typename OfficerType, typename CityTypeType>
constexpr bool governor_candidate_allowed(const OfficerType& officer, CityTypeType type,
                                          bool assigned_here_before_appointment = false) {
    if (type == CityTypeType::Rear) return officer.leadership < 85 && officer.martial < 85;
    // 以本轮分配计划为准，不能用执行前的驻城或任命后的城市判断。
    if (type == CityTypeType::NearFrontline && !assigned_here_before_appointment) {
        return officer.leadership < 90 && officer.martial < 90;
    }
    return true;
}

// 后方王佐优先任命前，检查本人及本轮仍可沿召唤方向纳入的完整关系圈。
// 83允许，任一成员的原始统率或武力达到84即跳过该王佐，不拆圈或占用成员。
template <typename CanJoin, typename OfficerAt>
bool rear_wangzuo_circle_allowed(
    const CircleAdjacency& adjacency, std::size_t candidate,
    CanJoin can_join, OfficerAt officer_at) {
    const auto members = expand_relation_circle(adjacency, {candidate}, can_join);
    return !members.empty() &&
           std::all_of(members.begin(), members.end(), [&](std::size_t member) {
               const auto& officer = officer_at(member);
               return officer.leadership <= 83 && officer.martial <= 83;
           });
}

struct OfficerCityCandidate {
    std::size_t officer{};
    std::size_t city{};
    std::int64_t score{};
};

// 伙伴质量Q放大100倍保存；按城市用途取关键能力的最大值，而非伙伴的太守分。
template <typename OfficerType, typename CityTypeType>
inline int governor_partner_quality_x100(const OfficerType& officer, CityTypeType type) {
    int quality = 0;
    switch (type) {
        case CityTypeType::Frontline:
            quality = std::max({int(officer.leadership), int(officer.martial),
                                int(officer.intelligence)});
            break;
        case CityTypeType::NearFrontline:
            quality = std::max({int(officer.leadership), int(officer.martial),
                                int(officer.intelligence), int(officer.politics)});
            break;
        case CityTypeType::Rear:
            quality = std::max({int(officer.intelligence), int(officer.politics),
                                int(officer.charisma)});
            break;
    }
    return std::clamp(quality, 0, 100);
}

// find_city_partner只返回第5步开始时已分配到本城的武将，其余返回nullptr。
// relations只含直接金兰、相生、配偶及双向父子/母子，不沿圈子继续查找。
template <typename OfficerType, typename CityTypeType, typename FindCityPartner>
inline int governor_relation_bonus_x12500(const OfficerType& candidate,
                                         CityTypeType type,
                                         FindCityPartner find_city_partner) {
    std::array<int, 3> highest{};
    std::unordered_set<std::uint16_t> counted;
    for (const auto& relation : candidate.relations) {
        if (relation.related_id == candidate.id ||
            !counted.insert(relation.related_id).second) {
            continue;
        }
        const auto* partner = find_city_partner(relation.related_id);
        if (!partner) {
            continue;
        }
        int quality = governor_partner_quality_x100(*partner, type);
        for (auto& value : highest) {
            if (quality > value) {
                std::swap(quality, value);
            }
        }
    }
    // R=8*(0.5*Q1²+0.3*Q2²+0.2*Q3²)，不足三人补0。
    // 放大12500倍后恰好为整数，保留全部精度，最高100000即8分。
    return 5 * highest[0] * highest[0] + 3 * highest[1] * highest[1] +
           2 * highest[2] * highest[2];
}

// G已经放大100倍，关系加分已放大12500倍；结果为(0.8G+0.2A+R)*12500。
// 不引入浮点费用，也不额外乘城市权重；R为0时与原评分排序完全一致。
inline std::int64_t governor_matching_score(int governor_score_x100, int affinity,
                                           int relation_bonus_x12500 = 0) {
    return 100LL * governor_score_x100 + 2500LL * affinity + relation_bonus_x12500;
}

// 输入只包含合法的武将—城市边，索引对应调用方的人员池和城市列表。
// 最小费用最大流：先最大化任命数，再最大化这些任命的总分。
// 这里只计算匹配，不改变城市、武将或游戏内存。
inline std::vector<OfficerCityCandidate> match_officers_to_cities(
    std::size_t officer_count,
    std::size_t city_count,
    const std::vector<OfficerCityCandidate>& candidates) {
    if (candidates.empty()) {
        return {};
    }

    struct Edge {
        std::size_t to{};
        std::size_t reverse{};
        int capacity{};
        std::int64_t cost{};
    };
    const auto source = officer_count + city_count;
    const auto sink = source + 1;
    const auto node_count = sink + 1;
    std::vector<std::vector<Edge>> graph(node_count);
    const auto add_edge = [&](std::size_t from, std::size_t to,
                              std::int64_t cost) {
        const auto forward_index = graph[from].size();
        const auto reverse_index = graph[to].size();
        graph[from].push_back({to, reverse_index, 1, cost});
        graph[to].push_back({from, forward_index, 0, -cost});
        return forward_index;
    };
    for (std::size_t officer = 0; officer < officer_count; ++officer) {
        add_edge(source, officer, 0);
    }
    for (std::size_t city = 0; city < city_count; ++city) {
        add_edge(officer_count + city, sink, 0);
    }

    std::vector<std::size_t> candidate_edges;
    candidate_edges.reserve(candidates.size());
    std::vector<std::int64_t> potential(node_count, 0);
    for (const auto& candidate : candidates) {
        const auto city_node = officer_count + candidate.city;
        candidate_edges.push_back(
            add_edge(candidate.officer, city_node, -candidate.score));
        // 初始有容量的网络只有源→武将→城市→汇四层，可以直接初始化
        // 可行势能，使后续Dijkstra使用的约化费用非负。
        potential[city_node] =
            std::min(potential[city_node], -candidate.score);
        potential[sink] = std::min(potential[sink], potential[city_node]);
    }

    constexpr auto infinity = std::numeric_limits<std::int64_t>::max() / 4;
    std::vector<std::int64_t> distance(node_count);
    std::vector<std::size_t> previous_node(node_count);
    std::vector<std::size_t> previous_edge(node_count);
    using QueueEntry = std::pair<std::int64_t, std::size_t>;
    while (true) {
        std::fill(distance.begin(), distance.end(), infinity);
        distance[source] = 0;
        std::priority_queue<QueueEntry, std::vector<QueueEntry>, std::greater<>>
            pending;
        pending.emplace(0, source);
        while (!pending.empty()) {
            const auto [current_distance, node] = pending.top();
            pending.pop();
            if (current_distance != distance[node]) {
                continue;
            }
            for (std::size_t edge_index = 0; edge_index < graph[node].size();
                 ++edge_index) {
                const auto& edge = graph[node][edge_index];
                if (edge.capacity == 0) {
                    continue;
                }
                const auto next_distance = current_distance + edge.cost +
                                           potential[node] - potential[edge.to];
                if (next_distance < distance[edge.to]) {
                    distance[edge.to] = next_distance;
                    previous_node[edge.to] = node;
                    previous_edge[edge.to] = edge_index;
                    pending.emplace(next_distance, edge.to);
                }
            }
        }
        if (distance[sink] == infinity) {
            break;
        }
        for (std::size_t node = 0; node < node_count; ++node) {
            if (distance[node] != infinity) {
                potential[node] += distance[node];
            }
        }
        // 即使本次增广降低总分也继续，确保任命数量优先；反向边可以撤销
        // 搜索中的暂定配对，为其他城市让出人才，最终只返回整套匹配结果。
        for (auto node = sink; node != source; node = previous_node[node]) {
            auto& edge = graph[previous_node[node]][previous_edge[node]];
            --edge.capacity;
            ++graph[node][edge.reverse].capacity;
        }
    }

    std::vector<OfficerCityCandidate> result;
    result.reserve(std::min(officer_count, city_count));
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        const auto& candidate = candidates[index];
        if (graph[candidate.officer][candidate_edges[index]].capacity == 0) {
            result.push_back(candidate);
        }
    }
    return result;
}

// 第5步和第6步共用匹配内核，各自在建边阶段计算评分。
using GovernorCandidate = OfficerCityCandidate;

inline std::vector<GovernorCandidate> match_governors(
    std::size_t officer_count,
    std::size_t city_count,
    const std::vector<GovernorCandidate>& candidates) {
    return match_officers_to_cities(officer_count, city_count, candidates);
}

}  // namespace bazhen
