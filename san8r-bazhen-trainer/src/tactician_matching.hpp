#pragma once

#include "governor_matching.hpp"

#include <numeric>
#include <optional>
#include <unordered_set>

namespace bazhen {

constexpr int elite_strategist_talent_score(std::uint16_t talent_id) {
    switch (talent_id) {
        case 14: return 4; // 兵贵神速
        case 7: return 3;  // 卧龙
        case 13: return 2; // 狼顾
        case 8: return 1;  // 凤雏
        default: return 0;
    }
}

struct RulerCityPlan {
    std::vector<std::size_t> members;
    std::optional<std::size_t> reinforcement;
    int reinforcement_gain{};
};

// 君主先以本城已有成员扩圈，再对圈内全体现有奇才去重计算候选人的额外增益。
// 只额外选一名正增益人选，随后带入其关系圈；不预选深谋远虑、不拆圈、不抢人。
template <typename OfficerAt, typename CanJoin>
RulerCityPlan plan_ruler_city(
    const CircleAdjacency& adjacency, const std::vector<std::size_t>& seeds,
    OfficerAt officer_at, CanJoin can_join) {
    RulerCityPlan plan;
    plan.members = expand_relation_circle(adjacency, seeds, can_join);
    std::vector<bool> in_city(adjacency.size(), false);
    std::unordered_set<std::uint16_t> existing_talents;
    for (const auto member : plan.members) {
        in_city[member] = true;
        const auto& officer = officer_at(member);
        existing_talents.insert(officer.primary_talent_id);
        existing_talents.insert(officer.secondary_talent_id);
    }
    for (std::size_t index = 0; index < adjacency.size(); ++index) {
        if (in_city[index] || !can_join(index)) continue;
        const auto& officer = officer_at(index);
        const auto extra = [&](std::uint16_t talent) {
            return existing_talents.contains(talent) ? 0 : elite_strategist_talent_score(talent);
        };
        const int gain = extra(officer.primary_talent_id) +
                         (officer.secondary_talent_id != officer.primary_talent_id
                              ? extra(officer.secondary_talent_id) : 0);
        if (gain <= 0) continue;
        if (!plan.reinforcement || gain > plan.reinforcement_gain ||
            (gain == plan.reinforcement_gain &&
             (officer.intelligence > officer_at(*plan.reinforcement).intelligence ||
              (officer.intelligence == officer_at(*plan.reinforcement).intelligence &&
               officer.id < officer_at(*plan.reinforcement).id)))) {
            plan.reinforcement = index;
            plan.reinforcement_gain = gain;
        }
    }
    if (plan.reinforcement) {
        auto expanded_seeds = plan.members;
        expanded_seeds.push_back(*plan.reinforcement);
        plan.members = expand_relation_circle(adjacency, expanded_seeds, can_join);
    }
    return plan;
}

struct TacticianCandidate {
    std::size_t officer{};
    std::size_t city{};
    int strategist_increase{};
    int intelligence{};
    int affinity{};
};

struct TacticianMatchingResult {
    std::int64_t priority_multiplier{1};
    std::vector<OfficerCityCandidate> matches;
};

inline int calculate_political_tactician_score(std::uint16_t primary_talent,
                                              std::uint16_t secondary_talent) {
    return primary_talent == 11 || secondary_talent == 11 ? 5 : 0;
}

// relations快照只含金兰、相生、配偶及双向父子/母子关系；这里只查直接关系，
// 不使用圈子召唤方向或历史阵营，也不修改武将原始相性。
template <typename OfficerType>
inline int tactician_affinity_score(const OfficerType& candidate,
                                   const OfficerType* governor,
                                   int compatibility_affinity) {
    if (governor && std::any_of(
            candidate.relations.begin(), candidate.relations.end(),
            [&](const auto& relation) { return relation.related_id == governor->id; })) {
        return 100;
    }
    return compatibility_affinity;
}

// 仅接收合法候选。city_weights按城市索引排列：前线3、支援2、后方1，
// 不参加本轮的城市为0。所有M、I、A都在本轮匹配前统一计算并固定。
// affinity_scale=2时传入2A，精确保留战时两人相性平均值中的0.5分。
inline TacticianMatchingResult match_tacticians(
    std::size_t officer_count,
    const std::vector<int>& city_weights,
    const std::vector<TacticianCandidate>& candidates,
    int affinity_scale = 1) {
    int maximum_intelligence = 0;
    for (const auto& candidate : candidates) {
        maximum_intelligence =
            std::max(maximum_intelligence, candidate.intelligence);
    }
    const auto weight_sum = std::accumulate(
        city_weights.begin(), city_weights.end(), std::int64_t{0});
    TacticianMatchingResult result;
    // H=10I+A，A为0～100，相性最多补偿10点智力。K严格超过所有城市加权H总和的上界，
    // 因此加权谋士总分每增加1分，必定优于任意智力/相性变化。
    // 使用真实最高智力，不能假设武将能力一定不超过100。
    result.priority_multiplier =
        (10LL * maximum_intelligence + 100) * affinity_scale * weight_sum + 1;
    std::vector<OfficerCityCandidate> scored;
    scored.reserve(candidates.size());
    for (const auto& candidate : candidates) {
        const auto secondary_score =
            10LL * candidate.intelligence * affinity_scale + candidate.affinity;
        const auto score = city_weights[candidate.city] *
                           (candidate.strategist_increase * result.priority_multiplier +
                            secondary_score);
        scored.push_back({candidate.officer, candidate.city, score});
    }
    result.matches = match_officers_to_cities(
        officer_count, city_weights.size(), scored);
    return result;
}

struct TacticianAllocationOfficer {
    int city{-1};
    bool governor{};
    bool immovable{};
};

struct TacticianAllocationCity {
    std::optional<std::size_t> governor;
    std::optional<std::size_t> daily;
    std::size_t count{};
    std::size_t capacity{};
    int weight{};
    std::optional<int> rear_leadership_limit;
};

struct TacticianAllocationPlan {
    std::vector<OfficerCityCandidate> political;
    std::vector<OfficerCityCandidate> wartime;
};

// 返回2A，避免取平均时丢掉半分；军师本人不计算与自己的相性。
template <typename OfficerType, typename PairAffinity>
int wartime_tactician_affinity_x2(const OfficerType& candidate,
                                const OfficerType& governor,
                                const OfficerType* daily,
                                PairAffinity pair_affinity) {
    const int governor_affinity = pair_affinity(candidate, governor);
    return !daily || daily->id == candidate.id
               ? 2 * governor_affinity
               : governor_affinity + pair_affinity(candidate, *daily);
}

// 第6步纯内存试算：两轮共用同一份容量/落城状态，不改变调用方快照或游戏。
// 返回政治任命及战时驻城人选；实际任职、写入与回读仍由GameMemory负责。
template <typename OfficerType, typename StrategistGain, typename PairAffinity>
TacticianAllocationPlan plan_tactician_allocation(
    const std::vector<const OfficerType*>& sources,
    std::vector<TacticianAllocationOfficer> officers,
    std::vector<TacticianAllocationCity> cities,
    StrategistGain strategist_gain,
    PairAffinity pair_affinity) {
    TacticianAllocationPlan result;
    for (const bool political : {true, false}) {
        std::vector<int> weights(cities.size(), 0);
        std::vector<TacticianCandidate> candidates;
        for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
            const auto& city = cities[city_index];
            if (!city.governor || (political && city.daily)) continue;
            weights[city_index] = city.weight;
            const auto& governor = *sources[*city.governor];
            const auto* daily = city.daily ? sources[*city.daily] : nullptr;
            for (std::size_t index = 0; index < officers.size(); ++index) {
                const auto& state = officers[index];
                const auto& candidate = *sources[index];
                const bool local = state.city == static_cast<int>(city_index);
                const bool unassigned = state.city < 0;
                // 不可移动者只允许作为本城现任军师兼战时人选，不改身份或城市。
                const bool fixed_daily = !political && local && city.daily == index;
                if ((!local && !unassigned) || state.governor ||
                    (state.immovable && !fixed_daily) ||
                    (unassigned && city.count >= city.capacity) ||
                    (political && candidate.political_tactician_score <= 0) ||
                    (city.rear_leadership_limit &&
                     (candidate.elite_strategist_score != 0 ||
                      candidate.leadership > *city.rear_leadership_limit))) {
                    continue;
                }
                candidates.push_back({
                    index, city_index,
                    political ? candidate.political_tactician_score
                              : strategist_gain(candidate, &governor),
                    candidate.intelligence,
                    political ? pair_affinity(candidate, governor)
                              : wartime_tactician_affinity_x2(
                                    candidate, governor, daily, pair_affinity)});
            }
        }
        auto matches = match_tacticians(sources.size(), weights, candidates,
                                        political ? 1 : 2).matches;
        for (const auto& match : matches) {
            auto& officer = officers[match.officer];
            auto& city = cities[match.city];
            if (officer.city < 0) {
                officer.city = static_cast<int>(match.city);
                ++city.count;
            }
            if (political) city.daily = match.officer;
        }
        (political ? result.political : result.wartime) = std::move(matches);
    }
    return result;
}

}  // namespace bazhen
