#include "governor_matching.hpp"

#include <chrono>
#include <iostream>
#include <random>
#include <stdexcept>

namespace {

using bazhen::GovernorCandidate;
using Objective = std::pair<std::size_t, std::int64_t>;

enum class TestCityType { Frontline, NearFrontline, Rear };
struct TestRelation { std::uint16_t related_id; };
struct TestOfficer {
    std::uint16_t id{};
    int leadership{}, martial{}, intelligence{}, politics{}, charisma{};
    std::vector<TestRelation> relations;
    int assigned_city{};
};

TestOfficer partner(std::uint16_t id, int quality, int city = 0) {
    return {id, quality, quality, quality, quality, quality, {}, city};
}

int relation_bonus(const TestOfficer& candidate, const std::vector<TestOfficer>& officers,
                   TestCityType type = TestCityType::Frontline, int city = 0) {
    return bazhen::governor_relation_bonus_x12500(
        candidate, type, [&](std::uint16_t id) -> const TestOfficer* {
            const auto found = std::find_if(officers.begin(), officers.end(),
                                           [&](const auto& officer) {
                return officer.id == id && officer.assigned_city == city;
            });
            return found == officers.end() ? nullptr : &*found;
        });
}

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

Objective verify_matching(
    std::size_t officer_count, std::size_t city_count,
    const std::vector<GovernorCandidate>& candidates,
    const std::vector<GovernorCandidate>& matches) {
    std::vector<bool> used_officers(officer_count, false);
    std::vector<bool> used_cities(city_count, false);
    std::int64_t total = 0;
    for (const auto& match : matches) {
        check(match.officer < officer_count && match.city < city_count,
              "match index must remain inside the supplied pools");
        check(!used_officers[match.officer] && !used_cities[match.city],
              "each officer and each city may be matched at most once");
        used_officers[match.officer] = true;
        used_cities[match.city] = true;
        check(std::any_of(candidates.begin(), candidates.end(),
                          [&](const GovernorCandidate& edge) {
                              return edge.officer == match.officer &&
                                     edge.city == match.city &&
                                     edge.score == match.score;
                          }),
              "matching must not invent forbidden officer-city pairs");
        total += match.score;
    }
    return {matches.size(), total};
}

// 独立穷举小图，与费用流比较“任命数、总分”两个目标。
Objective exhaustive_best(std::size_t officer_count, std::size_t city_count,
                          const std::vector<GovernorCandidate>& candidates) {
    std::vector<std::vector<GovernorCandidate>> by_city(city_count);
    for (const auto& candidate : candidates) {
        by_city[candidate.city].push_back(candidate);
    }
    std::vector<bool> used(officer_count, false);
    Objective best{};
    const auto visit = [&](auto&& self, std::size_t city, Objective current) -> void {
        if (city == city_count) {
            best = std::max(best, current);
            return;
        }
        self(self, city + 1, current);
        for (const auto& candidate : by_city[city]) {
            if (!used[candidate.officer]) {
                used[candidate.officer] = true;
                self(self, city + 1,
                     {current.first + 1, current.second + candidate.score});
                used[candidate.officer] = false;
            }
        }
    };
    visit(visit, 0, {});
    return best;
}

void test_rear_wangzuo_circle_eligibility() {
    // 萧何经韩信递归连到张郃，不能只检查本人或一层邻居。
    auto graph = bazhen::build_circle_summons(3, {{0, 1}, {1, 2}}, {});
    std::vector<TestOfficer> officers{
        {0, 32, 27, 84, 99, 87, {}, -1},
        {1, 83, 74, 93, 72, 67, {}, -1},
        {2, 80, 83, 69, 52, 64, {}, -1},
    };
    const auto allowed = [&] {
        return bazhen::rear_wangzuo_circle_allowed(
            graph, 0, [&](std::size_t member) { return officers[member].assigned_city < 0; },
            [&](std::size_t member) -> const TestOfficer& { return officers[member]; });
    };
    check(allowed(), "all circle members at or below 83 must be allowed");
    officers[1].leadership = 100;
    check(!allowed(), "Xiao He must not drag high-leadership Han Xin into the rear");
    officers[1].leadership = 83;
    officers[2].martial = 84;
    check(!allowed(), "transitive member with martial 84 must reject the candidate");
    officers[2].martial = 83;
    officers[2].leadership = 84;
    check(!allowed(), "transitive member with leadership 84 must reject the candidate");
    officers[2].leadership = 80;
    officers[0].leadership = 84;
    check(!allowed(), "the Wang Zuo candidate is part of the circle limit");
    officers[0].leadership = 32;
    officers[0].martial = 84;
    check(!allowed(), "the Wang Zuo candidate's martial must also be at most 83");
    officers[0].martial = 27;

    officers[1].assigned_city = 0;
    officers[1].leadership = 100;
    officers[2].martial = 91;
    check(allowed(), "assigned officers cannot join or bridge to a high-stat member");
    officers[1].assigned_city = -1;
    check(!allowed(), "restoring availability must recheck the reachable circle");
    graph = bazhen::build_circle_summons(3, {}, {{1, 0}, {1, 2}});
    check(allowed(), "circle check must not reverse a one-way parent summons");
    graph = bazhen::build_circle_summons(3, {}, {{0, 1}, {0, 2}});
    check(!allowed(), "parent candidate must check all children it can summon");
    check(officers[0].assigned_city == -1 && officers[1].assigned_city == -1 &&
              officers[2].assigned_city == -1,
          "eligibility checks must leave all members available for later allocation");
}

void test_rear_governor_eligibility() {
    // 84/84允许；任一为85及以上即排除，智政魅、关系和相性不能抵消硬门槛。
    for (int leadership = 0; leadership <= 100; ++leadership) {
        for (int martial = 0; martial <= 100; ++martial) {
            const TestOfficer officer{0, leadership, martial, 100, 100, 100, {}, -1};
            check(bazhen::governor_candidate_allowed(officer, TestCityType::Rear) ==
                      (leadership < 85 && martial < 85), "rear governor fixed stat boundary");
            check(bazhen::governor_candidate_allowed(officer, TestCityType::Frontline),
                  "frontline candidates are unaffected");
            check(bazhen::governor_candidate_allowed(officer, TestCityType::NearFrontline) ==
                      (leadership < 90 && martial < 90), "unassigned support governor boundary");
            check(bazhen::governor_candidate_allowed(officer, TestCityType::NearFrontline, true),
                  "officers already allocated to support bypass both limits");
            check(bazhen::governor_candidate_allowed(officer, TestCityType::Rear, true) ==
                      (leadership < 85 && martial < 85), "local rear candidates still have limits");
        }
    }
    // 全能高分武将仍可匹配前线；后方只能选合格者，不通过降分来软约束。
    const std::vector<TestOfficer> officers{
        {0, 100, 100, 100, 100, 100, {}, -1},
        {1, 84, 84, 70, 70, 70, {}, -1},
        {2, 84, 85, 100, 100, 100, {}, 1},
        {3, 85, 84, 100, 100, 100, {}, 1},
    };
    const std::array types{TestCityType::Frontline, TestCityType::Rear};
    std::vector<GovernorCandidate> candidates;
    for (std::size_t city = 0; city < types.size(); ++city) {
        for (std::size_t officer = 0; officer < officers.size(); ++officer) {
            const auto& candidate = officers[officer];
            if ((candidate.assigned_city >= 0 && candidate.assigned_city != static_cast<int>(city)) ||
                !bazhen::governor_candidate_allowed(candidate, types[city],
                    candidate.assigned_city == static_cast<int>(city))) continue;
            candidates.push_back({officer, city, bazhen::governor_matching_score(
                officer == 1 ? 7000 : 10000, 100, 100000)});
        }
    }
    const auto matches = bazhen::match_governors(officers.size(), types.size(), candidates);
    check(matches.size() == 2, "eligible candidates can fill both cities");
    for (const auto& match : matches) {
        check(match.officer == (match.city == 0 ? 0U : 1U),
              "high stats cannot win rear appointment even with maximum affinity and relation bonus");
    }
    // 合格者不存在或被其它城占用时也不创造非法候选补位。
    std::erase_if(candidates, [](const auto& edge) { return edge.officer == 1; });
    const auto scarce = bazhen::match_governors(officers.size(), types.size(), candidates);
    check(scarce.size() == 1 && scarce.front().city == 0,
          "no eligible rear candidate leaves vacancy instead of relaxing threshold");
}

void test_support_governor_eligibility() {
    const std::vector<TestOfficer> officers{
        {0, 100, 100, 100, 100, 100, {}, -1},
        {1, 89, 89, 70, 70, 70, {}, -1},
        {2, 84, 84, 60, 60, 60, {}, -1},
        {3, 89, 90, 100, 100, 100, {}, 1},
        {4, 90, 89, 100, 100, 100, {}, 1},
    };
    const std::array types{TestCityType::Frontline, TestCityType::NearFrontline, TestCityType::Rear};
    std::vector<GovernorCandidate> candidates;
    for (std::size_t city = 0; city < types.size(); ++city) {
        for (std::size_t officer = 0; officer < officers.size(); ++officer) {
            const auto& candidate = officers[officer];
            if ((candidate.assigned_city >= 0 && candidate.assigned_city != static_cast<int>(city)) ||
                !bazhen::governor_candidate_allowed(candidate, types[city],
                    candidate.assigned_city == static_cast<int>(city))) continue;
            candidates.push_back({officer, city, bazhen::governor_matching_score(
                candidate.politics * 100, 100, 100000)});
        }
    }
    const auto matches = bazhen::match_governors(officers.size(), types.size(), candidates);
    check(matches.size() == 3, "three city tiers can fill with legal candidates");
    for (const auto& match : matches) {
        check(match.city == 1 ? (match.officer == 3 || match.officer == 4)
                              : match.officer == match.city,
              "local support officers may exceed either limit and compete by score");
    }
    // 移除两位本城人选后，只有89/89的待分配者可以调入支援城，100/100仍只能任前线。
    std::erase_if(candidates, [](const auto& edge) { return edge.officer >= 3; });
    const auto external = bazhen::match_governors(officers.size(), types.size(), candidates);
    check(external.size() == 3, "support can still recruit a qualified outsider");
    for (const auto& match : external) {
        check(match.officer == match.city, "unassigned support officers retain both limits");
    }
    std::erase_if(candidates, [](const auto& edge) { return edge.officer == 1 || edge.officer == 2; });
    const auto scarce = bazhen::match_governors(officers.size(), types.size(), candidates);
    check(scarce.size() == 1 && scarce.front().city == 0,
          "no legal support candidate must not trigger high-stat fallback");
}

void test_xiangyang_governor() {
    // 同等相性下，李世民随关系圈先到襄阳时可以凭评分胜出，仍在人员池时不能外调。
    const TestOfficer li{2068, 92, 81, 90, 100, 92, {}, -1};
    const TestOfficer pang{829, 80, 33, 98, 91, 69, {}, -1};
    for (bool li_local : {false, true}) {
        std::vector<GovernorCandidate> candidates;
        if (bazhen::governor_candidate_allowed(li, TestCityType::NearFrontline, li_local))
            candidates.push_back({0, 0, bazhen::governor_matching_score(9220, 70)});
        if (bazhen::governor_candidate_allowed(pang, TestCityType::NearFrontline, false))
            candidates.push_back({1, 0, bazhen::governor_matching_score(7855, 70)});
        const auto matches = bazhen::match_governors(2, 1, candidates);
        check(matches.size() == 1 && matches.front().officer == (li_local ? 0U : 1U),
              "Xiangyang appointment must honor pre-match allocation");
    }
}

void test_global_choice() {
    const std::vector<GovernorCandidate> candidates{
        {0, 0, 90}, {1, 1, 60}, {2, 0, 95}, {2, 1, 94}};
    const auto matches = bazhen::match_governors(3, 2, candidates);
    check(verify_matching(3, 2, candidates, matches) == Objective{2, 184},
          "shared talent must go to the city with the larger overall gain");
    check(std::any_of(matches.begin(), matches.end(), [](const auto& match) {
              return match.officer == 2 && match.city == 1;
          }),
          "city zero must yield the shared officer to city one");
    check(candidates[2].score == 95 && candidates[3].score == 94,
          "matching must leave the precomputed scores unchanged");

    const std::vector<GovernorCandidate> chain{
        {0, 0, 100}, {0, 1, 99}, {1, 1, 98}, {1, 2, 97}, {2, 0, 1}};
    check(verify_matching(3, 3, chain, bazhen::match_governors(3, 3, chain)) ==
              Objective{3, 197},
          "augmenting paths must be able to reroute multiple tentative pairs");
}

void test_coverage_and_eligibility() {
    const std::vector<GovernorCandidate> coverage{
        {0, 0, 10000}, {0, 1, 0}, {1, 0, 0}};
    check(verify_matching(2, 2, coverage,
                          bazhen::match_governors(2, 2, coverage)) == Objective{2, 0},
          "two appointments must beat one even when their total score is lower");

    const std::vector<GovernorCandidate> negative{{0, 0, -5}, {1, 1, -8}};
    check(verify_matching(2, 2, negative,
                          bazhen::match_governors(2, 2, negative)) ==
              Objective{2, -13},
          "augmentation must not stop just because the next cost is positive");

    // 城市1和武将1已锁定，建边阶段排除；城市3无合适候选。
    const std::vector<GovernorCandidate> sparse{
        {0, 0, 80}, {2, 2, 70}, {3, 0, 95}, {3, 2, 100}};
    check(verify_matching(4, 4, sparse,
                          bazhen::match_governors(4, 4, sparse)) ==
              Objective{2, 180},
          "locked and unreachable cities/officers must stay unmatched");
    check(bazhen::match_governors(0, 0, {}).empty() &&
              bazhen::match_governors(10, 0, {}).empty() &&
              bazhen::match_governors(0, 10, {}).empty() &&
              bazhen::match_governors(5, 5, {}).empty(),
          "empty candidate sets must be harmless");
}

void test_scoring() {
    check(bazhen::governor_matching_score(9000, 50) == 41000 * 25 &&
              bazhen::governor_matching_score(8001, 33) == 35304 * 25 &&
              bazhen::governor_matching_score(10000, 100) == 50000 * 25,
          "integer costs must retain the existing 80/20 weighting and precision");
    const std::vector<GovernorCandidate> candidates{
        {0, 0, bazhen::governor_matching_score(9000, 0)},
        {1, 0, bazhen::governor_matching_score(8500, 100)}};
    const auto matches = bazhen::match_governors(2, 1, candidates);
    check(matches.size() == 1 && matches.front().officer == 1,
          "affinity must still contribute to governor selection");

    const std::vector<GovernorCandidate> large_scores{
        {0, 0, 4'000'000'000LL}, {1, 1, 4'000'000'000LL}};
    check(verify_matching(2, 2, large_scores,
                          bazhen::match_governors(2, 2, large_scores)) ==
              Objective{2, 8'000'000'000LL},
          "costs and totals must use 64-bit arithmetic");
}

void test_partner_quality() {
    const TestOfficer adviser{1, 10, 20, 90, 99, 100, {}, 0};
    check(bazhen::governor_partner_quality_x100(adviser, TestCityType::Frontline) == 90 &&
              bazhen::governor_partner_quality_x100(adviser, TestCityType::NearFrontline) == 99 &&
              bazhen::governor_partner_quality_x100(adviser, TestCityType::Rear) == 100,
          "city-specific quality must value intelligence and use the correct stat subsets");
    const TestOfficer warrior{2, 95, 90, 20, 30, 40, {}, 0};
    check(bazhen::governor_partner_quality_x100(warrior, TestCityType::Frontline) == 95 &&
              bazhen::governor_partner_quality_x100(warrior, TestCityType::NearFrontline) == 95 &&
              bazhen::governor_partner_quality_x100(warrior, TestCityType::Rear) == 40,
          "rear quality must not include leadership or martial ability");
    for (const auto type : {TestCityType::Frontline, TestCityType::NearFrontline,
                            TestCityType::Rear}) {
        check(bazhen::governor_partner_quality_x100(partner(1, 255), type) == 100 &&
                  bazhen::governor_partner_quality_x100(partner(1, 0), type) == 0,
              "partner quality must stay between zero and one");
    }
}

void test_relation_bonus() {
    auto candidate = partner(100, 100);
    check(relation_bonus(candidate, {partner(1, 100)}) == 0,
          "residents without a direct relationship must not grant a bonus");
    candidate.relations = {{1}, {2}, {3}, {4}, {5}, {6}};
    check(relation_bonus(candidate, {}) == 0 &&
              relation_bonus(candidate, {partner(1, 90)}) == 40500 &&
              relation_bonus(candidate, {partner(1, 90), partner(2, 90)}) == 64800,
          "missing partners must contribute zero; one/two quality-90 partners give 3.24/5.184");
    std::vector<TestOfficer> weak;
    std::vector<TestOfficer> strong;
    for (std::uint16_t id = 1; id <= 6; ++id) {
        weak.push_back(partner(id, 50));
        strong.push_back(partner(id, 255));
    }
    check(relation_bonus(candidate, weak) == 25000 &&
              relation_bonus(candidate, strong) == 100000,
          "six weak partners give only two points; any number of strong partners is capped at eight");
    const std::vector<TestOfficer> mixed{
        partner(1, 10), partner(2, 80), partner(3, 40), partner(4, 90), partner(5, 70)};
    check(relation_bonus(candidate, mixed) == 69500,
          "top three partners must be chosen by quality, not relation order");
    std::reverse(candidate.relations.begin(), candidate.relations.end());
    check(relation_bonus(candidate, mixed) == 69500,
          "reversing relation order must not change the score");

    candidate.relations = {{100}, {1}, {1}, {2}, {3}, {99}};
    check(relation_bonus(candidate, {candidate, partner(1, 90), partner(2, 100, 1),
                                      partner(3, 100, -1), partner(4, 100)}) == 40500,
          "self, duplicates, other cities, unassigned, missing and unrelated officers must be excluded");
    candidate.relations = {{1}};
    auto intermediary = partner(1, 50);
    intermediary.relations = {{2}};
    check(relation_bonus(candidate, {intermediary, partner(2, 100)}) == 12500,
          "indirect relationships must not be traversed");
    check(relation_bonus(candidate, {partner(1, 1)}) == 5,
          "fixed-point arithmetic must retain a bonus as small as 0.0004");
}

void test_relation_scored_matching() {
    auto candidate = partner(100, 0);
    candidate.relations = {{1}, {2}, {3}};
    const int two_strong = relation_bonus(candidate, {partner(1, 90), partner(2, 90)});
    const int full_bonus = relation_bonus(
        candidate, {partner(1, 100), partner(2, 100), partner(3, 100)});
    const std::vector<GovernorCandidate> candidates{
        {0, 0, bazhen::governor_matching_score(9000, 70)},
        {1, 0, bazhen::governor_matching_score(8500, 70, two_strong)},
        {2, 0, bazhen::governor_matching_score(7500, 70, full_bonus)}};
    const auto matches = bazhen::match_governors(3, 1, candidates);
    check(verify_matching(3, 1, candidates, matches) == Objective{1, 1089800} &&
              matches.front().officer == 1,
          "relations may compensate a small ability gap but not a large one");
    check(bazhen::governor_matching_score(9000, 70) ==
              bazhen::governor_matching_score(8000, 70, full_bonus),
          "at equal affinity, the maximum relation bonus compensates exactly ten ability points");

    const std::vector<GovernorCandidate> shared{
        {0, 0, bazhen::governor_matching_score(9000, 70)},
        {1, 1, bazhen::governor_matching_score(8500, 70)},
        {2, 0, bazhen::governor_matching_score(9000, 70, 40500)},
        {2, 1, bazhen::governor_matching_score(9000, 70, two_strong)}};
    check(verify_matching(3, 2, shared, bazhen::match_governors(3, 2, shared)) ==
              Objective{2, 2214800},
          "city-specific relation gains must participate in the global non-repeating matching");
}

void test_relation_bonus_against_reference() {
    std::mt19937 random(20260908);
    for (int trial = 0; trial < 300; ++trial) {
        auto candidate = partner(100, 100);
        candidate.relations.push_back({100});
        for (int edge = 0; edge < 20; ++edge) {
            candidate.relations.push_back({static_cast<std::uint16_t>(1 + random() % 15)});
        }
        std::vector<TestOfficer> officers{candidate};
        for (std::uint16_t id = 1; id <= 12; ++id) {
            officers.push_back({id, int(random() % 256), int(random() % 256),
                                int(random() % 256), int(random() % 256),
                                int(random() % 256), {}, int(random() % 3) - 1});
        }
        const auto type = static_cast<TestCityType>(trial % 3);
        std::vector<int> qualities;
        for (const auto& officer : officers) {
            if (officer.id == candidate.id || officer.assigned_city != 0 ||
                std::none_of(candidate.relations.begin(), candidate.relations.end(),
                             [&](const auto& relation) { return relation.related_id == officer.id; })) {
                continue;
            }
            int quality = officer.intelligence;
            if (type != TestCityType::Rear) {
                quality = std::max(quality, std::max(officer.leadership, officer.martial));
            }
            if (type != TestCityType::Frontline) {
                quality = std::max(quality, officer.politics);
            }
            if (type == TestCityType::Rear) {
                quality = std::max(quality, officer.charisma);
            }
            qualities.push_back(std::min(quality, 100));
        }
        std::sort(qualities.begin(), qualities.end(), std::greater<>{});
        qualities.resize(3, 0);
        const int expected = 5 * qualities[0] * qualities[0] +
                             3 * qualities[1] * qualities[1] + 2 * qualities[2] * qualities[2];
        check(relation_bonus(candidate, officers, type) == expected,
              "relation bonus must match independent resident-first filtering and full sorting");
    }
}

void test_against_exhaustive_search() {
    std::mt19937 random(20260906);
    for (int trial = 0; trial < 500; ++trial) {
        const std::size_t officer_count = 1 + random() % 7;
        const std::size_t city_count = 1 + random() % 6;
        std::vector<GovernorCandidate> candidates;
        for (std::size_t officer = 0; officer < officer_count; ++officer) {
            for (std::size_t city = 0; city < city_count; ++city) {
                if (random() % 3 != 0) {
                    candidates.push_back(
                        {officer, city, static_cast<int>(random() % 201) - 50});
                }
            }
        }
        const auto expected = exhaustive_best(officer_count, city_count, candidates);
        for (int order = 0; order < 2; ++order) {
            const auto matches =
                bazhen::match_governors(officer_count, city_count, candidates);
            check(verify_matching(officer_count, city_count, candidates, matches) ==
                      expected,
                  "matching must equal exhaustive optimum in either input order");
            std::reverse(candidates.begin(), candidates.end());
        }
    }
}

void test_game_sized_pool() {
    constexpr std::size_t city_count = 51;
    constexpr std::size_t officer_count = 2000;
    std::vector<GovernorCandidate> candidates;
    candidates.reserve(officer_count * city_count);
    for (std::size_t officer = 0; officer < officer_count; ++officer) {
        for (std::size_t city = 0; city < city_count; ++city) {
            candidates.push_back({officer, city, officer == city ? 50000 : 49999});
        }
    }
    const auto started = std::chrono::steady_clock::now();
    const auto matches =
        bazhen::match_governors(officer_count, city_count, candidates);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    check(verify_matching(officer_count, city_count, candidates, matches) ==
              Objective{city_count, 50000LL * city_count},
          "large dense pool must reach the known optimal total without pruning");
    std::cout << "PASS dense pool: 51 cities / 2000 officers / "
              << candidates.size() << " edges, " << elapsed << " ms\n";
}

}  // namespace

int main() {
    try {
        test_rear_wangzuo_circle_eligibility();
        test_rear_governor_eligibility();
        test_support_governor_eligibility();
        test_xiangyang_governor();
        test_global_choice();
        test_coverage_and_eligibility();
        test_scoring();
        test_partner_quality();
        test_relation_bonus();
        test_relation_scored_matching();
        test_relation_bonus_against_reference();
        test_against_exhaustive_search();
        test_game_sized_pool();
        std::cout << "PASS governor matching: global gain, unique assignments, "
                     "coverage first, eligibility, 80/20 scores, bounded direct relations, "
                     "500 exhaustive comparisons in both edge orders\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL governor matching: " << error.what() << '\n';
        return 1;
    }
}
