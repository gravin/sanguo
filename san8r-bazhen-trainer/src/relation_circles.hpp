#pragma once

#include <algorithm>
#include <cstddef>
#include <utility>
#include <vector>

namespace bazhen {

using CircleEdge = std::pair<std::size_t, std::size_t>;
using CircleAdjacency = std::vector<std::vector<std::size_t>>;

// 输入必须来自完整有效武将快照，不能先按阵营、城市或分配状态过滤。
// peers为原始金兰/相生/配偶边，不能使用只保留最强类型的显示关系替代。
// parent_children中的每一对依次为父母、子女；父亲与母亲分别统计。
inline CircleAdjacency build_circle_summons(
    std::size_t officer_count,
    const std::vector<CircleEdge>& peers,
    const std::vector<CircleEdge>& parent_children) {
    CircleAdjacency adjacency(officer_count);
    CircleAdjacency children(officer_count);
    std::vector<bool> has_peer(officer_count, false);
    const auto valid = [&](std::size_t left, std::size_t right) {
        return left < officer_count && right < officer_count && left != right;
    };
    for (const auto& [left, right] : peers) {
        if (valid(left, right)) {
            adjacency[left].push_back(right);
            adjacency[right].push_back(left);
            has_peer[left] = has_peer[right] = true;
        }
    }
    for (const auto& [parent, child] : parent_children) {
        if (valid(parent, child)) {
            children[parent].push_back(child);
        }
    }
    for (std::size_t parent = 0; parent < officer_count; ++parent) {
        auto& members = children[parent];
        std::sort(members.begin(), members.end());
        members.erase(std::unique(members.begin(), members.end()), members.end());
        for (const auto child : members) {
            adjacency[parent].push_back(child);
            if (members.size() == 1 && !has_peer[parent]) {
                adjacency[child].push_back(parent);
            }
        }
    }
    for (auto& neighbors : adjacency) {
        std::sort(neighbors.begin(), neighbors.end());
        neighbors.erase(std::unique(neighbors.begin(), neighbors.end()), neighbors.end());
    }
    return adjacency;
}

// 成圈起点沿用核心优先级；ID只用于完全同分时稳定结果。
template <typename OfficerType>
bool circle_core_before(const OfficerType& left, const OfficerType& right) {
    if (left.relation_count != right.relation_count) {
        return left.relation_count > right.relation_count;
    }
    const auto total = [](const OfficerType& officer) {
        return static_cast<int>(officer.leadership) + officer.martial +
               officer.intelligence + officer.politics + officer.charisma;
    };
    const int left_total = total(left);
    const int right_total = total(right);
    return left_total != right_total ? left_total > right_total : left.id < right.id;
}

// 按召唤方向递归，excluded/已分配节点既不能加入，也不能作为中转。
// 城市扩圈可将本城已有成员作为允许进入的多个起点。
template <typename CanJoin>
std::vector<std::size_t> expand_relation_circle(
    const CircleAdjacency& adjacency,
    const std::vector<std::size_t>& seeds,
    CanJoin can_join) {
    std::vector<bool> visited(adjacency.size(), false);
    std::vector<std::size_t> members;
    const auto enqueue = [&](std::size_t member) {
        if (member < adjacency.size() && !visited[member] && can_join(member)) {
            visited[member] = true;
            members.push_back(member);
        }
    };
    for (const auto seed : seeds) {
        enqueue(seed);
    }
    for (std::size_t cursor = 0; cursor < members.size(); ++cursor) {
        for (const auto neighbor : adjacency[members[cursor]]) {
            enqueue(neighbor);
        }
    }
    return members;
}

// ordered_candidates由调用方按核心优先级排序，并已排除不在范围内或已分配者。
// 少于2人不占用：单人仍可能被后续起点召入；已成圈者不被其他圈抢回。
inline std::vector<std::vector<std::size_t>> form_relation_circles(
    const CircleAdjacency& adjacency,
    const std::vector<std::size_t>& ordered_candidates) {
    std::vector<bool> available(adjacency.size(), false);
    for (const auto candidate : ordered_candidates) {
        if (candidate < adjacency.size()) {
            available[candidate] = true;
        }
    }
    std::vector<std::vector<std::size_t>> circles;
    for (const auto seed : ordered_candidates) {
        if (seed >= adjacency.size() || !available[seed]) {
            continue;
        }
        auto members = expand_relation_circle(
            adjacency, {seed}, [&](std::size_t member) { return available[member]; });
        if (members.size() < 2) {
            continue;
        }
        for (const auto member : members) {
            available[member] = false;
        }
        circles.push_back(std::move(members));
    }
    return circles;
}

} // namespace bazhen
