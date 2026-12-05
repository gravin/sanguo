#pragma once

#include "game_memory.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <span>

namespace bazhen {

inline std::size_t spouse_limit(const Officer& officer) {
    return officer.sex == 0 ? 3 : officer.sex == 1 ? 1 : 0;
}

inline bool spouse_pair_allowed(const Officer& primary, const Officer& candidate,
                                std::size_t primary_count, std::size_t candidate_count,
                                bool existing_dynamic_pair) {
    if (primary.id == candidate.id || primary.sex > 1 || candidate.sex > 1 ||
        primary.sex == candidate.sex || primary_count >= spouse_limit(primary) ||
        candidate_count >= spouse_limit(candidate) || existing_dynamic_pair) {
        return false;
    }
    // 不创建直接亲子或同父/同母兄弟姐妹间的婚姻。
    const auto parent_of = [](const Officer& parent, const Officer& child) {
        return parent.address && (child.father_address == parent.address ||
                                  child.mother_address == parent.address);
    };
    return !parent_of(primary, candidate) && !parent_of(candidate, primary) &&
           !(primary.father_address && primary.father_address == candidate.father_address) &&
           !(primary.mother_address && primary.mother_address == candidate.mother_address);
}

// 只合并真实配偶边；重复/反向边不重复显示，不补全为金兰式完全图。
inline std::vector<SpouseGroup> form_spouse_groups(std::span<const AffinityPair> pairs) {
    std::map<std::uint16_t, std::set<std::uint16_t>> graph;
    for (const auto& pair : pairs) {
        if (pair.left_id == pair.right_id) continue;
        graph[pair.left_id].insert(pair.right_id);
        graph[pair.right_id].insert(pair.left_id);
    }
    std::set<std::uint16_t> visited;
    std::vector<SpouseGroup> result;
    for (const auto& [start, neighbors] : graph) {
        (void)neighbors;
        if (!visited.insert(start).second) continue;
        SpouseGroup group{{start}};
        for (std::size_t i = 0; i < group.member_ids.size(); ++i) {
            for (const auto next : graph.at(group.member_ids[i])) {
                if (visited.insert(next).second) group.member_ids.push_back(next);
            }
        }
        std::sort(group.member_ids.begin(), group.member_ids.end());
        result.push_back(std::move(group));
    }
    return result;
}

}  // namespace bazhen
