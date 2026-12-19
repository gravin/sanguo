#pragma once

#include "game_memory.hpp"
#include "relation_circles.hpp"

#include <algorithm>

namespace bazhen {

// 输入已应用分配移除的完整武将快照，按页面筛选重算圈子、类型和关系值。
OperationResult build_relation_circles(
    const std::vector<Officer>& officers,
    const std::unordered_set<std::uint16_t>& included_ids,
    std::vector<RelationCircle>& output);

inline std::uint32_t relation_pair_key(std::uint16_t left, std::uint16_t right) {
    if (left > right) std::swap(left, right);
    return (static_cast<std::uint32_t>(left) << 16) | right;
}

// 亲子页直接读父母指针，避免同一对武将的金兰等关系遮住亲子关系。
inline std::vector<AffinityGroup> parent_child_groups(const std::vector<Officer>& officers) {
    std::unordered_map<std::uintptr_t, std::vector<std::uint16_t>> children;
    for (const auto& child : officers) {
        for (const auto parent : {child.father_address, child.mother_address}) {
            if (parent && parent != child.address) children[parent].push_back(child.id);
        }
    }
    std::vector<AffinityGroup> groups;
    for (const auto& parent : officers) {
        auto it = children.find(parent.address);
        if (it == children.end()) continue;
        auto& ids = it->second;
        std::sort(ids.begin(), ids.end());
        ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
        groups.push_back({parent.id, std::move(ids)});
    }
    std::sort(groups.begin(), groups.end(), [](const auto& a, const auto& b) {
        if (a.related_ids.size() != b.related_ids.size())
            return a.related_ids.size() > b.related_ids.size();
        return a.primary_id < b.primary_id;
    });
    return groups;
}

// 显示与分配共用原始关系解析。以空排除表生成完整快照，分配时按类型分别过滤。
template<class DynamicRelations, class FixedRelations>
void rebuild_officer_relations(std::vector<Officer>& next,
                               const DynamicRelations& dynamic_relations,
                               const FixedRelations& fixed_relations,
                               const AllocationExclusions& excluded) {
    // 列表中的完整关系数量和关系组核心排序必须在刷新时统一生成，不能只在
    // 打开关系弹窗后临时统计。两端都属于当前有效武将时才显示和计数。
    std::unordered_map<std::uintptr_t, std::size_t> next_index_by_address;
    next_index_by_address.reserve(next.size());
    for (std::size_t index = 0; index < next.size(); ++index) {
        next[index].relations.clear();
        next[index].circle_summon_ids.clear();
        next_index_by_address.emplace(next[index].address, index);
    }
    std::vector<std::unordered_set<std::uintptr_t>> oath_neighbors(next.size());
    std::vector<std::unordered_set<std::uintptr_t>> affinity_neighbors(next.size());
    std::unordered_set<std::uint32_t> affinity_exempt_pairs;
    std::vector<CircleEdge> circle_peers;
    std::vector<CircleEdge> circle_parent_children;
    const auto relation_priority = [](OfficerRelationType type) {
        switch (type) {
            case OfficerRelationType::Oath:
                return 5;
            case OfficerRelationType::FatherChild:
            case OfficerRelationType::MotherChild:
                return 4;
            case OfficerRelationType::Spouse:
                return 3;
            case OfficerRelationType::Affinity:
                return 2;
        }
        return 0;
    };
    const auto append_relation = [&](std::size_t owner,
                                     std::size_t related,
                                     OfficerRelationType type) {
        auto& relations = next[owner].relations;
        const auto existing = std::find_if(
            relations.begin(), relations.end(), [&](const OfficerRelation& relation) {
                return relation.related_id == next[related].id;
            });
        if (existing == relations.end()) {
            relations.push_back({type, next[related].id});
        } else if (relation_priority(type) > relation_priority(existing->type)) {
            // 游戏底层可能同时保存同一对武将的普通相生和金兰/配偶等关系。
            // 列表按“关联武将”去重，只保留金兰>父母子女>配偶>相生的最强类型。
            existing->type = type;
        }
    };
    const auto append_bidirectional_relation = [&](std::size_t left,
                                                   std::size_t right,
                                                   OfficerRelationType type) {
        if (type == OfficerRelationType::Oath || type == OfficerRelationType::Affinity ||
            type == OfficerRelationType::Spouse) {
            // 独立保存原始非亲子边，不能被显示层的“最强关系”去重覆盖。
            circle_peers.emplace_back(left, right);
        }
        append_relation(left, right, type);
        append_relation(right, left, type);
    };
    for (const auto& relation : dynamic_relations) {
        if (relation.type != 1 && relation.type != 2) {
            continue;
        }
        const auto left = next_index_by_address.find(relation.left);
        const auto right = next_index_by_address.find(relation.right);
        if (left == next_index_by_address.end() ||
            right == next_index_by_address.end() || left->second == right->second) {
            continue;
        }
        const auto a = next[left->second].id, b = next[right->second].id;
        // 金兰或配偶覆盖的隐藏相生不能在移除金兰时重新激活。
        affinity_exempt_pairs.insert(relation_pair_key(a, b));
        if (relation.type == 1) {
            if (excluded.oath_members.contains(a) || excluded.oath_members.contains(b)) continue;
            oath_neighbors[left->second].insert(relation.right);
            oath_neighbors[right->second].insert(relation.left);
            append_bidirectional_relation(
                left->second, right->second, OfficerRelationType::Oath);
        } else {
            append_bidirectional_relation(
                left->second, right->second, OfficerRelationType::Spouse);
        }
    }
    for (const auto& relation : fixed_relations) {
        if (relation.type != 2) {
            continue;
        }
        const auto left = next_index_by_address.find(relation.left);
        const auto right = next_index_by_address.find(relation.right);
        if (left == next_index_by_address.end() ||
            right == next_index_by_address.end() || left->second == right->second) {
            continue;
        }
        const auto key = relation_pair_key(next[left->second].id, next[right->second].id);
        if (excluded.affinity_pairs.contains(key) || affinity_exempt_pairs.contains(key)) continue;
        append_bidirectional_relation(
            left->second, right->second, OfficerRelationType::Affinity);
        affinity_neighbors[left->second].insert(relation.right);
        affinity_neighbors[right->second].insert(relation.left);
    }
    // 游戏只在子女对象里保存父母指针；这里从子女向父母读取后同时补入反向
    // 条目，使马腾等父母能统计到马休、马超、马铁，而不依赖游戏界面的单向显示。
    for (std::size_t child = 0; child < next.size(); ++child) {
        for (const auto [parent_address, type] : {
                 std::pair{next[child].father_address,
                           OfficerRelationType::FatherChild},
                 std::pair{next[child].mother_address,
                           OfficerRelationType::MotherChild}}) {
            const auto parent = next_index_by_address.find(parent_address);
            if (parent != next_index_by_address.end() && parent->second != child) {
                if (excluded.parent_pairs.contains(
                        relation_pair_key(next[parent->second].id, next[child].id))) continue;
                circle_parent_children.emplace_back(parent->second, child);
                append_bidirectional_relation(child, parent->second, type);
            }
        }
    }
    const auto circle_summons =
        build_circle_summons(next.size(), circle_peers, circle_parent_children);
    for (std::size_t index = 0; index < next.size(); ++index) {
        next[index].oath_count = oath_neighbors[index].size();
        next[index].affinity_count = affinity_neighbors[index].size();
        std::sort(
            next[index].relations.begin(),
            next[index].relations.end(),
            [](const OfficerRelation& left, const OfficerRelation& right) {
                return left.type != right.type
                           ? left.type < right.type
                           : left.related_id < right.related_id;
            });
        next[index].relation_count = next[index].relations.size();
        for (const auto neighbor : circle_summons[index]) {
            next[index].circle_summon_ids.push_back(next[neighbor].id);
        }
    }

}

} // namespace bazhen
