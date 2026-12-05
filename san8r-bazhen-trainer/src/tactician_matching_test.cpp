#include "tactician_matching.hpp"
#include "officer_allocation.hpp"

#include <iostream>
#include <random>
#include <stdexcept>
#include <tuple>

namespace {

using bazhen::TacticianCandidate;
using bazhen::TacticianMatchingResult;
using Objective = std::tuple<std::size_t, std::int64_t, std::int64_t>;

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

Objective verify_matching(
    std::size_t officer_count, const std::vector<int>& weights,
    const std::vector<TacticianCandidate>& candidates,
    const TacticianMatchingResult& result, int affinity_scale = 1) {
    std::vector<bool> used_officers(officer_count, false);
    std::vector<bool> used_cities(weights.size(), false);
    std::int64_t strategist_total = 0;
    std::int64_t secondary_total = 0;
    for (const auto& match : result.matches) {
        check(match.officer < officer_count && match.city < weights.size(),
              "matched indices must stay within the selected pools");
        check(!used_officers[match.officer] && !used_cities[match.city],
              "officers and cities must not be appointed twice");
        used_officers[match.officer] = true;
        used_cities[match.city] = true;
        const auto found = std::find_if(
            candidates.begin(), candidates.end(), [&](const auto& candidate) {
                return candidate.officer == match.officer && candidate.city == match.city;
            });
        check(found != candidates.end() && weights[match.city] > 0,
              "matching must not introduce an ineligible officer or locked city");
        const auto weighted_strategist =
            static_cast<std::int64_t>(weights[match.city]) * found->strategist_increase;
        const auto weighted_secondary = weights[match.city] *
                                        (10LL * found->intelligence * affinity_scale + found->affinity);
        check(match.score == weighted_strategist * result.priority_multiplier +
                                 weighted_secondary,
              "score must use W*(M*K+10I+A) without per-edge rounding");
        strategist_total += weighted_strategist;
        secondary_total += weighted_secondary;
    }
    return {result.matches.size(), strategist_total, secondary_total};
}

// 不使用K，直接按“任命数、加权谋士分、加权智力相性”三项穷举比较。
Objective exhaustive_best(std::size_t officer_count, const std::vector<int>& weights,
                          const std::vector<TacticianCandidate>& candidates,
                          int affinity_scale = 1) {
    std::vector<std::vector<TacticianCandidate>> by_city(weights.size());
    for (const auto& candidate : candidates) {
        by_city[candidate.city].push_back(candidate);
    }
    std::vector<bool> used(officer_count, false);
    Objective best{};
    const auto visit = [&](auto&& self, std::size_t city, Objective current) -> void {
        if (city == weights.size()) {
            best = std::max(best, current);
            return;
        }
        self(self, city + 1, current);
        for (const auto& candidate : by_city[city]) {
            if (!used[candidate.officer]) {
                used[candidate.officer] = true;
                self(self, city + 1,
                     {std::get<0>(current) + 1,
                      std::get<1>(current) +
                          static_cast<std::int64_t>(weights[city]) *
                              candidate.strategist_increase,
                      std::get<2>(current) + weights[city] *
                          (10LL * candidate.intelligence * affinity_scale + candidate.affinity)});
                used[candidate.officer] = false;
            }
        }
    };
    visit(visit, 0, {});
    return best;
}

void test_ruler_circle_before_reinforcement() {
    struct Officer {
        std::uint16_t id, primary_talent_id, secondary_talent_id;
        int intelligence;
    };
    // 刘备先召吴起；郭嘉经荀彧连接曹操。郭嘉智力虽更高，重复兵贵神速不能加人。
    std::vector<Officer> officers{
        {952, 1, 27, 74}, {2014, 14, 11, 96}, {95, 14, 39, 97},
        {419, 11, 0, 95}, {521, 10, 60, 93}, {997, 26, 56, 100}};
    auto graph = bazhen::build_circle_summons(officers.size(), {{0, 1}, {2, 3}, {3, 4}}, {});
    const auto run = [&](const std::vector<std::size_t>& seeds, auto can_join) {
        return bazhen::plan_ruler_city(graph, seeds,
            [&](std::size_t member) -> const Officer& { return officers[member]; }, can_join);
    };
    const auto all = [](std::size_t) { return true; };
    auto plan = run({0}, all);
    check(plan.members == std::vector<std::size_t>({0, 1}) &&
          !plan.reinforcement && plan.reinforcement_gain == 0,
          "ruler must recruit Wu Qi first, then reject duplicate Guo Jia without dragging Cao Cao");
    check(std::find(plan.members.begin(), plan.members.end(), 5) == plan.members.end(),
          "Deep Strategy must not receive a special ruler-city appointment");

    officers.push_back({100, 14, 7, 80}); // 兵贵神速已覆盖，仅卧龙新增3分。
    officers.push_back({101, 13, 0, 100}); // 新增狼顾2分，智力更高仍不能反超。
    graph = bazhen::build_circle_summons(officers.size(), {{0, 1}, {2, 3}, {3, 4}, {6, 7}}, {});
    plan = run({0}, all);
    check(plan.reinforcement == 6 && plan.reinforcement_gain == 3 &&
          plan.members == std::vector<std::size_t>({0, 1, 6, 7}),
          "only new talents count, positive gain precedes intelligence, and new recruit expands its circle");

    // 两个原有成员共同覆盖全部四种谋士奇才，两槽都要参与去重。
    officers[0].primary_talent_id = 7;
    officers[0].secondary_talent_id = 13;
    officers[1].primary_talent_id = 8;
    officers[1].secondary_talent_id = 14;
    plan = run({0}, all);
    check(!plan.reinforcement && plan.members == std::vector<std::size_t>({0, 1}),
          "ruler and all circle members jointly cover both talent slots");

    // 其他城市已分配者不能被纳入，也不能作为起圈的中转；不经不合格成员扩圈。
    officers.resize(6);
    officers[0] = {952, 14, 0, 74};
    graph = bazhen::build_circle_summons(officers.size(), {{0, 1}, {1, 3}, {2, 3}, {3, 4}}, {});
    plan = run({0}, [](std::size_t member) { return member != 1; });
    check(!plan.reinforcement && plan.members == std::vector<std::size_t>{0},
          "assigned officer cannot be recruited or used as a bridge to another city");

    graph = bazhen::build_circle_summons(officers.size(), {}, {});
    officers[0].primary_talent_id = 1;
    officers[1] = {90, 14, 14, 97};
    officers[2] = {80, 14, 0, 97};
    plan = run({0}, all);
    check(plan.reinforcement == 2 && plan.reinforcement_gain == 4,
          "duplicate candidate slots count once; equal gain/intelligence uses stable officer ID");
}

void test_complementarity() {
    // 太守分别已有卧龙、狼顾，军师应去能够增加奇才的城市。
    const std::vector<int> weights{3, 2};
    const std::vector<TacticianCandidate> candidates{
        {0, 0, 0, 95, 50}, {0, 1, 3, 95, 50},
        {1, 0, 2, 90, 50}, {1, 1, 0, 90, 50}};
    const auto result = bazhen::match_tacticians(2, weights, candidates);
    check(verify_matching(2, weights, candidates, result) == Objective{2, 12, 4850},
          "city-dependent talent increase must consider the fixed governor");
    check(result.priority_multiplier == 5251,
          "K must count each city weight once, not once per candidate edge");
    check(candidates.front().strategist_increase == 0 &&
              candidates.front().affinity == 50,
          "planning must leave all candidate scores unchanged");
}

void test_affinity_and_city_weights() {
    const std::vector<TacticianCandidate> affinity{
        {0, 0, 0, 95, 0}, {1, 0, 0, 90, 100}};
    const auto affinity_result = bazhen::match_tacticians(2, {3}, affinity);
    check(verify_matching(2, {3}, affinity, affinity_result) == Objective{1, 0, 3000} &&
              affinity_result.matches.front().officer == 1,
          "better affinity may outweigh a small intelligence difference at equal M");

    const std::vector<int> weights{3, 1};
    const std::vector<TacticianCandidate> candidates{
        {0, 0, 0, 95, 50}, {0, 1, 0, 95, 50},
        {1, 0, 0, 60, 50}, {1, 1, 0, 60, 50}};
    check(verify_matching(2, weights, candidates,
                          bazhen::match_tacticians(2, weights, candidates)) ==
              Objective{2, 0, 3650},
          "higher intelligence should benefit the higher-weight frontline city");

    const std::vector<TacticianCandidate> priority{
        {0, 0, 1, 0, 0}, {1, 0, 0, 255, 100}};
    const auto priority_result = bazhen::match_tacticians(2, {3}, priority);
    check(priority_result.priority_multiplier == 7951 &&
              verify_matching(2, {3}, priority, priority_result) == Objective{1, 3, 0},
          "M must take priority even with an intelligence value above 100");
}

void test_intelligence_affinity_tradeoff() {
    // 同城、同M：相性100不能弥补超过10点智力，恰好10点时仅打平。
    // 同时验证政治轮与战时轮的2A半分精度口径。
    for (const int scale : {1, 2}) {
        for (const int merit : {0, 5}) {
            for (const int lower_intelligence : {79, 80, 81}) {
                const std::vector<TacticianCandidate> candidates{
                    {0, 0, merit, 90, 0}, {1, 0, merit, lower_intelligence, 100 * scale}};
                const auto result = bazhen::match_tacticians(2, {3}, candidates, scale);
                const auto objective = verify_matching(2, {3}, candidates, result, scale);
                check(std::get<2>(objective) ==
                          3LL * scale * std::max(900, 10 * lower_intelligence + 100),
                      "ten-point intelligence/affinity exchange rate");
                if (lower_intelligence != 80) {
                    check(result.matches.front().officer == (lower_intelligence < 80 ? 0U : 1U),
                          "more than ten intelligence points cannot be outweighed by affinity");
                }
            }
            // 当前反馈对应的比较：78智满相性，不能再压过90智零相性。
            const auto result = bazhen::match_tacticians(2, {3},
                {{0, 0, merit, 78, 100 * scale}, {1, 0, merit, 90, 0}}, scale);
            check(result.matches.front().officer == 1, "90 intelligence beats 78 with full affinity");
        }
    }
}

void test_direct_relation_affinity() {
    // 只需双向关系快照的ID；关系类型不影响满分，召唤方向也不参与判断。
    struct Relation { std::uint16_t related_id; };
    struct OfficerSnapshot {
        std::uint16_t id;
        std::vector<Relation> relations;
        std::vector<std::uint16_t> circle_summon_ids;
    };
    const OfficerSnapshot governor{10, {{20}, {30}}, {20, 30}};
    const OfficerSnapshot child{20, {{10}}, {}};
    const OfficerSnapshot unrelated{40, {{30}}, {10}};
    check(bazhen::tactician_affinity_score(child, &governor, 0) == 100 &&
              bazhen::tactician_affinity_score(governor, &child, 25) == 100,
          "direct parent-child affinity must be maximal in both appointment directions");
    for (int fallback : {0, 50, 100}) {
        check(bazhen::tactician_affinity_score(unrelated, &governor, fallback) == fallback,
              "shared contacts or circle summons must not replace direct relations");
        check(bazhen::tactician_affinity_score(
                  child, static_cast<const OfficerSnapshot*>(nullptr), fallback) == fallback,
              "missing governor snapshot must preserve normal compatibility scoring");
    }

    // 关系满分足以弥补小幅智力差，但仍不能压过谋士奇才增益。
    std::vector<TacticianCandidate> candidates{
        {0, 0, 0, 95, bazhen::tactician_affinity_score(unrelated, &governor, 0)},
        {1, 0, 0, 90, bazhen::tactician_affinity_score(child, &governor, 0)}};
    auto result = bazhen::match_tacticians(2, {3}, candidates);
    check(verify_matching(2, {3}, candidates, result) == Objective{1, 0, 3000} &&
              result.matches.front().officer == 1,
          "direct relation override must feed into the matching objective");
    candidates[0].strategist_increase = 1;
    result = bazhen::match_tacticians(2, {3}, candidates);
    check(verify_matching(2, {3}, candidates, result) == Objective{1, 3, 2850} &&
              result.matches.front().officer == 0,
          "relation affinity must not override strategist increase priority");
}

void test_coverage_and_missing_candidates() {
    const std::vector<int> weights{3, 2};
    const std::vector<TacticianCandidate> candidates{
        {0, 0, 4, 100, 100}, {0, 1, 0, 100, 0}, {1, 0, 0, 0, 0}};
    check(verify_matching(2, weights, candidates,
                          bazhen::match_tacticians(2, weights, candidates)) ==
              Objective{2, 0, 2000},
          "maximum appointment count must precede even the strategist objective");

    // 本城专属候选只建本城边；城市1已有军师，其他锁定人员不进入候选。
    const std::vector<int> sparse_weights{3, 0, 1};
    const std::vector<TacticianCandidate> sparse{
        {0, 0, 0, 80, 100}, {2, 2, 0, 75, 100}};
    check(verify_matching(4, sparse_weights, sparse,
                          bazhen::match_tacticians(4, sparse_weights, sparse)) ==
              Objective{2, 0, 3550},
          "local-only candidates and preassigned cities must remain isolated");
    check(bazhen::match_tacticians(0, {}, {}).matches.empty() &&
              bazhen::match_tacticians(0, {3, 2, 1}, {}).matches.empty() &&
              bazhen::match_tacticians(10, {0, 0}, {}).matches.empty(),
          "no eligible candidates or target cities must be harmless");
}

void test_global_priority_bound() {
    // 50城环上只有两套完整匹配。智力对同一武将固定，但换城后W和A不同。
    // 固定K=10000会用少1分的加权谋士总分换取59100分次级收益；动态K不能。
    constexpr std::size_t count = 50;
    std::vector<int> weights(count);
    std::vector<TacticianCandidate> candidates;
    for (std::size_t index = 0; index < count; ++index) {
        weights[index] = index % 2 == 0 ? 3 : 1;
    }
    weights.back() = 2;
    for (std::size_t officer = 0; officer < count; ++officer) {
        const int intelligence = officer % 2 == 0 ? 0 : 100;
        const auto shifted_city = (officer + 1) % count;
        candidates.push_back(
            {officer, officer, officer == 0 ? 1 : 0, intelligence, 0});
        candidates.push_back(
            {officer, shifted_city, shifted_city == count - 1 ? 1 : 0,
             intelligence, 100});
    }
    const auto result = bazhen::match_tacticians(count, weights, candidates);
    check(result.priority_multiplier == 111101 &&
              verify_matching(count, weights, candidates, result) ==
                  Objective{count, 3, 26000},
          "dynamic K must protect global M against a long chain of secondary gains");

    std::vector<bazhen::OfficerCityCandidate> fixed_scores;
    for (const auto& candidate : candidates) {
        fixed_scores.push_back(
            {candidate.officer, candidate.city,
             weights[candidate.city] *
                 (candidate.strategist_increase * 10000LL +
                  10LL * candidate.intelligence + candidate.affinity)});
    }
    const TacticianMatchingResult fixed_result{
        10000, bazhen::match_officers_to_cities(count, count, fixed_scores)};
    check(verify_matching(count, weights, candidates, fixed_result) ==
              Objective{count, 2, 85100},
          "regression fixture must expose the failure of a too-small fixed K");
}

void test_against_exhaustive_search() {
    std::mt19937 random(20260907);
    for (int trial = 0; trial < 400; ++trial) {
        const std::size_t officer_count = 1 + random() % 7;
        const std::size_t city_count = 1 + random() % 6;
        std::vector<int> weights(city_count);
        for (auto& weight : weights) {
            weight = 1 + static_cast<int>(random() % 3);
        }
        std::vector<TacticianCandidate> candidates;
        for (std::size_t officer = 0; officer < officer_count; ++officer) {
            const int intelligence = static_cast<int>(random() % 256);
            for (std::size_t city = 0; city < city_count; ++city) {
                if (random() % 3 != 0) {
                    candidates.push_back(
                        {officer, city, static_cast<int>(random() % 9), intelligence,
                         static_cast<int>(random() % 101)});
                }
            }
        }
        const auto expected = exhaustive_best(officer_count, weights, candidates);
        for (int order = 0; order < 2; ++order) {
            check(verify_matching(
                      officer_count, weights, candidates,
                      bazhen::match_tacticians(officer_count, weights, candidates)) ==
                      expected,
                  "encoded matching must equal direct lexicographic exhaustive search");
            std::reverse(candidates.begin(), candidates.end());
        }
        for (auto& candidate : candidates) {
            candidate.affinity *= 2;
            if (candidate.affinity < 200) candidate.affinity += random() % 2;
        }
        check(verify_matching(officer_count, weights, candidates,
                  bazhen::match_tacticians(officer_count, weights, candidates, 2), 2) ==
                  exhaustive_best(officer_count, weights, candidates, 2),
              "scaled wartime matching with half-point affinities must also match exhaustive search");
    }
}

struct PlanningOfficer {
    struct Relation { std::uint16_t related_id; };
    std::uint16_t id{};
    int political_tactician_score{};
    int elite_strategist_score{};
    int intelligence{80};
    int leadership{50};
    int compatibility{75};
    unsigned talents{};
    std::vector<Relation> relations;
};

int planning_gain(const PlanningOfficer& officer, const PlanningOfficer* governor) {
    int result = 0;
    constexpr int scores[]{4, 3, 2, 1};
    for (unsigned bit = 0; bit < 4; ++bit) {
        if ((officer.talents & (1U << bit)) &&
            (!governor || !(governor->talents & (1U << bit)))) result += scores[bit];
    }
    return result;
}

int planning_affinity(const PlanningOfficer& candidate, const PlanningOfficer& partner) {
    return bazhen::tactician_affinity_score(
        candidate, &partner,
        bazhen::allocation_affinity_score(candidate.compatibility, partner.compatibility));
}

bazhen::TacticianAllocationPlan plan(
    std::vector<PlanningOfficer> sources,
    std::vector<bazhen::TacticianAllocationOfficer> states,
    std::vector<bazhen::TacticianAllocationCity> cities) {
    std::vector<const PlanningOfficer*> pointers;
    for (auto& source : sources) {
        source.elite_strategist_score = planning_gain(source, nullptr);
        pointers.push_back(&source);
    }
    const auto result = bazhen::plan_tactician_allocation(
        pointers, states, cities, planning_gain, planning_affinity);
    // 按生产顺序应用两轮计划，检查唯一性、固定人选、容量及正式身份不被替换。
    for (const bool political : {true, false}) {
        std::unordered_set<std::size_t> people, targets;
        for (const auto& match : political ? result.political : result.wartime) {
            check(people.insert(match.officer).second && targets.insert(match.city).second,
                  "each round must have unique officers and cities");
            auto& officer = states.at(match.officer);
            auto& city = cities.at(match.city);
            check(!officer.governor && city.governor.has_value(),
                  "governors and governorless cities cannot become tactician pairs");
            check(officer.city < 0 || officer.city == static_cast<int>(match.city),
                  "assigned officers cannot be stolen from another city");
            if (officer.city < 0) {
                check(!officer.immovable && city.count < city.capacity,
                      "two rounds must share capacity and respect immovable officers");
                officer.city = static_cast<int>(match.city);
                ++city.count;
            }
            if (political) {
                check(!city.daily && sources[match.officer].political_tactician_score > 0,
                      "political round only fills vacancies with positive political scores");
                city.daily = match.officer;
            } else if (!city.daily) {
                city.daily = match.officer;
            }
        }
    }
    return result;
}

void test_two_round_allocation() {
    check(bazhen::calculate_political_tactician_score(11, 7) == 5 &&
          bazhen::calculate_political_tactician_score(14, 11) == 5 &&
          bazhen::calculate_political_tactician_score(7, 13) == 0 &&
          bazhen::calculate_political_tactician_score(0, 0) == 0,
          "either talent slot grants exactly 5 political points for Wang Zuo");

    std::vector<PlanningOfficer> sources(3);
    for (std::size_t i = 0; i < sources.size(); ++i) sources[i].id = i;
    sources[1].political_tactician_score = 5;
    sources[2].talents = 1;
    sources[2].intelligence = 99;
    std::vector<bazhen::TacticianAllocationOfficer> states{
        {0, true, true}, {-1, false, false}, {-1, false, false}};
    std::vector<bazhen::TacticianAllocationCity> cities{
        {0, std::nullopt, 1, 3, 3, std::nullopt}};
    auto result = plan(sources, states, cities);
    check(result.political.size() == 1 && result.political[0].officer == 1 &&
          result.wartime.size() == 1 && result.wartime[0].officer == 2,
          "appoint Wang Zuo first and still assign an elite wartime adviser to that city");

    cities[0].capacity = 2;
    result = plan(sources, states, cities);
    check(result.wartime.size() == 1 && result.wartime[0].officer == 1,
          "a political adviser may cover both roles when the city becomes full");

    cities[0].count = cities[0].capacity = 3;
    states[1].city = states[2].city = 0;
    result = plan(sources, states, cities);
    check(result.political[0].officer == 1 && result.wartime[0].officer == 2,
          "full cities can use existing residents in both rounds");

    sources[1].political_tactician_score = 0;
    result = plan(sources, states, cities);
    check(result.political.empty() && result.wartime.size() == 1 &&
          result.wartime[0].officer == 2,
          "without Wang Zuo, leave politics empty and choose the normal wartime/fallback adviser");

    cities[0].governor.reset();
    result = plan(sources, states, cities);
    check(result.political.empty() && result.wartime.empty(),
          "no governor means neither round can appoint or relocate anyone");
}

void test_wartime_affinity_and_fixed_daily() {
    PlanningOfficer governor, daily, candidate;
    governor.id = 1;
    daily.id = 2;
    candidate.id = 3;
    governor.compatibility = candidate.compatibility = 0;
    daily.compatibility = 75;
    check(bazhen::wartime_tactician_affinity_x2(
              candidate, governor, &daily, planning_affinity) == 100,
          "war affinity must average governor 100 and daily adviser 0 into 50");
    candidate.relations.push_back({daily.id});
    check(bazhen::wartime_tactician_affinity_x2(
              candidate, governor, &daily, planning_affinity) == 200,
          "direct relation override applies independently to both partners");
    check(bazhen::wartime_tactician_affinity_x2(
              daily, governor, &daily, planning_affinity) == 0,
          "self-compatibility must never inflate the existing daily adviser's score");
    check(bazhen::wartime_tactician_affinity_x2(
              candidate, governor, static_cast<const PlanningOfficer*>(nullptr),
              planning_affinity) == 200,
          "without a daily adviser, use only governor compatibility");
    const auto half_score = bazhen::match_tacticians(
        2, {3}, {{0, 0, 0, 80, 100}, {1, 0, 0, 80, 101}}, 2);
    check(half_score.matches[0].officer == 1,
          "a half-point affinity advantage must not be rounded away");

    std::vector<PlanningOfficer> sources(4);
    for (std::size_t i = 0; i < sources.size(); ++i) sources[i].id = i;
    sources[1].political_tactician_score = 5;
    sources[1].talents = 1; // 日常军师已有兵贵神速，但不扣除其奇才。
    sources[2].talents = 1;
    sources[2].intelligence = 99;
    sources[3].talents = 2;
    std::vector<bazhen::TacticianAllocationOfficer> states{
        {0, true, true}, {0, false, true}, {-1, false, false}, {-1, false, false}};
    std::vector<bazhen::TacticianAllocationCity> cities{
        {0, 1, 2, 3, 3, std::nullopt}};
    auto result = plan(sources, states, cities);
    check(result.political.empty() && result.wartime[0].officer == 2,
          "fixed daily adviser stays; wartime gain excludes governor talents, not daily talents");
    sources[0].talents = 1;
    result = plan(sources, states, cities);
    check(result.wartime[0].officer == 3,
          "wartime gain must still exclude the governor's overlapping talents");
    sources[0].talents = 0;
    cities[0].capacity = 2;
    result = plan(sources, states, cities);
    check(result.wartime[0].officer == 1,
          "an immovable existing daily adviser may also be the local wartime recommendation");
    cities[0].daily.reset();
    result = plan(sources, states, cities);
    check(result.political.empty() && result.wartime.empty(),
          "an immovable ordinary officer is not promoted just to fill a slot");
}

void test_two_round_city_limits() {
    std::vector<PlanningOfficer> sources(5);
    for (std::size_t i = 0; i < sources.size(); ++i) sources[i].id = i;
    sources[2].political_tactician_score = 5;
    sources[3].talents = 1;
    sources[4].talents = 2;
    std::vector<bazhen::TacticianAllocationOfficer> states{
        {0, true, true}, {1, true, true}, {-1, false, false},
        {-1, false, false}, {-1, false, false}};
    std::vector<bazhen::TacticianAllocationCity> cities{
        {0, std::nullopt, 1, 3, 3, std::nullopt},
        {1, std::nullopt, 1, 3, 2, std::nullopt}};
    auto result = plan(sources, states, cities);
    check(result.political.size() == 1 && result.political[0].city == 0 &&
          result.wartime.size() == 2,
          "scarce Wang Zuo prioritizes frontline while both cities receive wartime advisers");
    states[2].city = 1;
    cities[1].count = 2;
    result = plan(sources, states, cities);
    check(result.political[0].city == 1,
          "a Wang Zuo already placed by a hard circle stays in that city");

    cities[1].rear_leadership_limit = 55;
    cities[1].weight = 1;
    sources[2].leadership = 56;
    result = plan(sources, states, cities);
    check(result.political.empty() && result.wartime.size() == 1 &&
          result.wartime[0].city == 0,
          "both rounds preserve the rear leadership and own-elite-score restrictions");
    sources[2].leadership = 55;
    result = plan(sources, states, cities);
    check(result.political.size() == 1 && result.political[0].city == 1 &&
          result.wartime.size() == 2,
          "rear leadership threshold remains inclusive");
    sources[2].talents = 1;
    result = plan(sources, states, cities);
    check(result.political.empty(),
          "Wang Zuo does not bypass the existing rear restriction on elite talents");
}

}  // namespace

int main() {
    try {
        test_ruler_circle_before_reinforcement();
        test_complementarity();
        test_affinity_and_city_weights();
        test_intelligence_affinity_tradeoff();
        test_direct_relation_affinity();
        test_coverage_and_missing_candidates();
        test_global_priority_bound();
        test_against_exhaustive_search();
        test_two_round_allocation();
        test_wartime_affinity_and_fixed_daily();
        test_two_round_city_limits();
        std::cout << "PASS tactician matching: talent complementarity, direct relations, 10I+A affinity, "
                     "city weights, coverage, dynamic K, 50-city chain, "
                     "400 exhaustive comparisons in both edge orders plus 400 half-point cases; political/war rounds, "
                     "shared capacity, self-affinity, fixed advisers and rear limits\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL tactician matching: " << error.what() << '\n';
        return 1;
    }
}
