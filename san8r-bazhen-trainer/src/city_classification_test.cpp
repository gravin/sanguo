#include "city_classification.hpp"
#include "resource_allocation.hpp"

#include <iostream>
#include <numeric>
#include <random>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}
void connect(std::vector<bazhen::CityConnections>& map, std::uint16_t a, std::uint16_t b) {
    map[a].neighbors.push_back(b);
    map[b].neighbors.push_back(a);
}

void test_bandit_support_classification() {
    using namespace bazhen;
    // 1和2都能支援前线3，按原规则淘汰1。4和5是无敌邻的内陆城市。
    std::vector<CityConnections> map{
        {}, {1, {3}, 5'000}, {1, {3}}, {1, {1, 2, 6}, 500},
        {1, {5}, 17'500}, {1, {4}}, {2, {3}, 17'500}};
    const auto result = classify_city_connections(map, 1, {});
    require(result[1].type == CityType::NearFrontline && result[1].bandit_support,
            "redundant support becomes support again for bandit suppression");
    require(result[2].type == CityType::NearFrontline && !result[2].bandit_support,
            "ordinary support remains active independently of the bandit override");
    require(result[3].type == CityType::Frontline && !result[3].bandit_support,
            "natural frontline must keep its frontline classification");
    require(result[4].type == CityType::NearFrontline && result[4].bandit_support &&
                result[4].enemy_neighbors == 0 && result[4].friendly_neighbors == 1,
            "isolated bandit city receives support treatment with factual neighbor counts");
    require(result[5].type == CityType::Rear && result[6].type == CityType::Rear,
            "ordinary rear and foreign bandit city are not promoted");

    // 只勾选4和5时，有匪城仍参与余兵分配，而非只补足贼兵数。
    std::vector<TroopAllocationCity> selected;
    for (const auto id : {4, 5}) {
        const bool support = result[id].type == CityType::NearFrontline;
        selected.push_back({15'000, support ? 9'000U : 0U, support ? 150.0 : 0.0,
                            map[id].bandit_troops});
    }
    require(allocate_city_troops(selected) == std::vector<std::uint64_t>{30'000, 0},
            "support override directs spare troops to the bandit city");

    const auto ruler_front = classify_city_connections(map, 1, {}, 4, true);
    require(ruler_front[4].type == CityType::Frontline && !ruler_front[4].bandit_support,
            "ruler dispatch frontline takes priority over bandit support");
    map[4].bandit_troops = 0;
    const auto cleared = classify_city_connections(map, 1, {});
    require(cleared[4].type == CityType::Rear && !cleared[4].bandit_support,
            "cleared bandit city returns to its ordinary type");
}

void test_ruler_dispatch_frontline() {
    using namespace bazhen;
    std::vector<CityConnections> map(6);
    for (const auto id : {1, 2, 3, 4}) map[id].force_address = 1;
    map[5].force_address = 2;
    connect(map, 1, 2);
    connect(map, 2, 3);
    connect(map, 3, 4);

    const auto locked = classify_city_connections(map, 1, {}, 2, false);
    for (const auto& city : locked) {
        require(city.type == CityType::Rear && !city.ruler_dispatch_frontline,
                "locked dispatch gem must preserve ordinary rear classification");
    }
    auto unlocked = classify_city_connections(map, 1, {}, 2, true);
    require(unlocked[2].type == CityType::Frontline && unlocked[2].ruler_dispatch_frontline,
            "unlocked ruler city becomes marked reinforcement frontline");
    require(unlocked[2].enemy_neighbors == 0 && unlocked[2].friendly_neighbors == 2,
            "reinforcement frontline must not invent enemy neighbors");
    require(unlocked[3].type == CityType::NearFrontline &&
                unlocked[1].type == CityType::Rear && unlocked[4].type == CityType::Rear,
            "ruler frontline participates in normal support coverage and redundancy pruning");

    const auto moved = classify_city_connections(map, 1, {}, 4, true);
    require(moved[4].type == CityType::Frontline && moved[4].ruler_dispatch_frontline &&
                moved[3].type == CityType::NearFrontline && moved[2].type == CityType::Rear &&
                !moved[2].ruler_dispatch_frontline,
            "moving the ruler recomputes the reinforcement base and clears the old marker");
    for (const std::uint16_t invalid : {0, 5, 6, 65535}) {
        const auto ignored = classify_city_connections(map, 1, {}, invalid, true);
        for (const auto& city : ignored) {
            require(city.type == CityType::Rear && !city.ruler_dispatch_frontline,
                    "foreign, zero and out-of-range ruler cities cannot become reinforcement bases");
        }
    }
    const auto no_force = classify_city_connections(map, 0, {}, 2, true);
    require(no_force[2].type == CityType::Rear && !no_force[2].ruler_dispatch_frontline,
            "ruler dispatch cannot create a frontline without a player force");
    require(classify_city_connections({}, 1, {}, 1, true).empty(),
            "ruler dispatch handles an empty map");

    // 人员、资源都使用同一城市类型：补给基地进入前线兵力池，无需敌邻。
    std::vector<TroopAllocationCity> selected;
    for (std::size_t id = 1; id <= 4; ++id) {
        const auto type = unlocked[id].type;
        selected.push_back({10'000,
            type == CityType::Frontline ? 15'000ULL : type == CityType::NearFrontline ? 9'000ULL : 0ULL,
            type == CityType::Frontline ? 240.0 : type == CityType::NearFrontline ? 150.0 : 0.0});
    }
    const auto troops = allocate_city_troops(selected);
    require(troops[0] == 0 && troops[3] == 0 && troops[1] >= 15'000 && troops[2] >= 9'000 &&
                std::accumulate(troops.begin(), troops.end(), std::uint64_t{0}) == 40'000,
            "reinforcement base receives frontline troops while unneeded rear troops move out");

    connect(map, 2, 5);
    unlocked = classify_city_connections(map, 1, {}, 2, true);
    require(unlocked[2].type == CityType::Frontline && unlocked[2].ruler_dispatch_frontline &&
                unlocked[2].enemy_neighbors == 1 && unlocked[2].friendly_neighbors == 2,
            "naturally frontline ruler cities retain both dispatch marker and factual counts");
    const auto natural = classify_city_connections(map, 1, {}, 2, false);
    require(natural[2].type == CityType::Frontline && !natural[2].ruler_dispatch_frontline,
            "locking dispatch does not demote a naturally frontline ruler city");

    // 增援基地与自然前线直接相连，也可互相支援，不再要求单独支援城市。
    const std::vector<CityConnections> connected{{}, {1, {2}}, {1, {1, 3}},
                                                {1, {2, 4}}, {3, {3}}};
    require(classify_city_connections(connected, 1, {})[2].type == CityType::NearFrontline,
            "ordinary isolated front initially needs the ruler city as support");
    const auto reinforced = classify_city_connections(connected, 1, {}, 2, true);
    require(reinforced[2].type == CityType::Frontline && reinforced[3].type == CityType::Frontline &&
                reinforced[1].type == CityType::Rear,
            "adjacent reinforcement and natural fronts remove redundant dedicated support");
}
}  // namespace

int main() {
    using namespace bazhen;
    try {
        test_bandit_support_classification();
        test_ruler_dispatch_frontline();
        // 包括截图的孙坚6月、公孙瓒3月；严格大于3，预留下一季调整时间。
        for (int months = 0; months <= 255; ++months) {
            std::vector<CityConnections> map{{}, {1, {2}}, {101, {1}}};
            std::unordered_set<std::uintptr_t> allies;
            if (is_safe_alliance(static_cast<std::uint8_t>(months))) allies.insert(101);
            const auto result = classify_city_connections(map, 1, allies);
            require(result[1].type == (months > 3 ? CityType::Rear : CityType::Frontline),
                    "alliance month boundary");
            require(result[1].enemy_neighbors == (months <= 3), "enemy count boundary");
            require(result[1].friendly_neighbors == (months > 3), "friendly count boundary");
        }

        // 多个外方邻城取最短期限：6+4安全，6+3仍是前线。
        const std::vector<CityConnections> two_allies{{}, {1, {2, 3}}, {2, {1}}, {3, {1}}};
        for (const auto minimum : {3, 4}) {
            std::unordered_set<std::uintptr_t> safe{2};
            if (is_safe_alliance(minimum)) safe.insert(3);
            require(classify_city_connections(two_allies, 1, safe)[1].type ==
                        (minimum == 4 ? CityType::Rear : CityType::Frontline), "shortest allied term matters");
        }

        // 我方1--我方2--盟方3--敌方4。盟友的敌境不会跨城变成我方前线。
        std::vector<CityConnections> map(6);
        map[1].force_address = map[2].force_address = 1;
        map[3].force_address = 2;
        map[4].force_address = 3;
        connect(map, 1, 2);
        connect(map, 2, 3);
        connect(map, 3, 4);
        connect(map, 1, 5);  // 空城不算敌城，也不增加重要度。
        auto result = classify_city_connections(map, 1, {2});
        require(result[1].type == CityType::Rear && result[2].type == CityType::Rear,
                "safe allied border / support recomputation");
        require(result[1].friendly_neighbors == 1 && result[1].enemy_neighbors == 0,
                "empty city retains old behavior");
        require(result[2].friendly_neighbors == 2, "allied connection counts toward importance");
        require(result[3].type == CityType::Rear && result[3].enemy_neighbors == 0,
                "allies never become managed frontline/support candidates");
        result = classify_city_connections(map, 1, {});  // 同盟到期或只剩3月及以下。
        require(result[2].type == CityType::Frontline && result[1].type == CityType::NearFrontline,
                "expired alliance updates frontline and support");
        connect(map, 2, 4);
        result = classify_city_connections(map, 1, {2});
        require(result[2].type == CityType::Frontline && result[2].enemy_neighbors == 1 &&
                    result[2].friendly_neighbors == 2, "mixed safe ally and enemy still frontline");

        // 只统计己方的支援候选；盟城同样连前线也不能替代我方支援。
        require(result[1].type == CityType::NearFrontline, "allied city cannot cover our support duty");
        require(classify_city_connections({}, 1, {}).empty(), "empty map");
        require(classify_city_connections(map, 0, {})[1].type == CityType::Rear, "no player force");

        // 新类型直接用于既有资源规则：盟边全后方时保留原兵力；到期恢复分配。
        const std::vector<CityConnections> chain{{}, {1, {2}}, {1, {1, 3}}, {2, {2}}};
        const auto troops_for = [&](const std::unordered_set<std::uintptr_t>& allies) {
            const auto types = classify_city_connections(chain, 1, allies);
            std::vector<TroopAllocationCity> selected;
            for (std::size_t id = 1; id <= 2; ++id) {
                const auto type = types[id].type;
                selected.push_back({id * 10000, 0,
                    type == CityType::Frontline ? 240.0 : type == CityType::NearFrontline ? 150.0 : 0.0});
            }
            return allocate_city_troops(selected);
        };
        require(troops_for({2}) == std::vector<std::uint64_t>{10000, 20000}, "all rear preserves troops");
        const auto active_troops = troops_for({});
        require(active_troops[0] + active_troops[1] == 30000 && active_troops[0] != 10000,
                "expiry uses current frontline/support resource weights");

        // 前线1--前线2--前线3互相支援；城4只连前线1，改为后方。
        // 即使每座前线面对的是不同敌城，也不需要专门支援；链状不要求两两相连。
        std::vector<CityConnections> connected_fronts(11);
        for (const auto id : {1, 2, 3, 4, 5, 6, 10}) connected_fronts[id].force_address = 1;
        for (const auto id : {7, 8, 9}) connected_fronts[id].force_address = 3;
        connect(connected_fronts, 1, 2);
        connect(connected_fronts, 2, 3);
        connect(connected_fronts, 1, 7);
        connect(connected_fronts, 2, 8);
        connect(connected_fronts, 3, 9);
        connect(connected_fronts, 4, 1);
        // 独立前线5不连其它前线；城6同时连前线1和5，仍应支援5。
        connect(connected_fronts, 5, 9);
        connect(connected_fronts, 6, 1);
        connect(connected_fronts, 6, 5);
        auto fronts_result = classify_city_connections(connected_fronts, 1, {});
        for (const auto id : {1, 2, 3, 5}) {
            require(fronts_result[id].type == CityType::Frontline, "connected fronts retain frontline type");
        }
        require(fronts_result[4].type == CityType::Rear, "connected fronts do not require dedicated support");
        require(fronts_result[6].type == CityType::NearFrontline,
                "shared candidate still supports isolated front; indirect connection is insufficient");
        // 新增另一个只服务前线5的候选：按覆盖数、总连接数、ID去冗余，保留城6。
        connect(connected_fronts, 10, 5);
        fronts_result = classify_city_connections(connected_fronts, 1, {});
        require(fronts_result[6].type == CityType::NearFrontline && fronts_result[10].type == CityType::Rear,
                "redundancy pruning only covers fronts that need support");
        // 新类型用于资源分配：退为后方的原支援城兵力归零，其余兵力守恒。
        std::vector<TroopAllocationCity> front_resources;
        for (const auto id : {1, 2, 3, 4, 5, 6, 10}) {
            const auto type = fronts_result[id].type;
            front_resources.push_back({10000, 0,
                type == CityType::Frontline ? 240.0 : type == CityType::NearFrontline ? 150.0 : 0.0});
        }
        const auto front_troops = allocate_city_troops(front_resources);
        require(front_troops[3] == 0 && front_troops[6] == 0 && front_troops[5] > 0 &&
                    std::accumulate(front_troops.begin(), front_troops.end(), std::uint64_t{0}) == 70000,
                "removed support becomes rear in resource allocation");
        // 孤立前线没有任何可用支援城时，不能拿盟城补位，也不能降级前线。
        const std::vector<CityConnections> no_candidate{{}, {1, {2, 3}}, {2, {1}}, {3, {1}}};
        require(classify_city_connections(no_candidate, 1, {2})[1].type == CityType::Frontline,
                "isolated frontline without eligible support remains frontline");

        // 随机图：敌邻或君主精兵驻城判前线；支援只来自己方且覆盖不丢失、不可再删。
        std::mt19937 random(20260915);
        for (int trial = 0; trial < 1000; ++trial) {
            std::vector<CityConnections> graph(15);
            for (std::size_t id = 1; id < graph.size(); ++id) graph[id].force_address = random() % 4;
            for (std::uint16_t a = 1; a < graph.size(); ++a) {
                for (std::uint16_t b = a + 1; b < graph.size(); ++b) {
                    if (random() % 5 == 0) connect(graph, a, b);
                }
            }
            const auto ruler_city = static_cast<std::uint16_t>(random() % (graph.size() + 3));
            const bool dispatch_unlocked = random() % 2 != 0;
            const auto actual = classify_city_connections(graph, 1, {2}, ruler_city, dispatch_unlocked);
            // 独立从归属及敌邻推导应受支援集合，不依赖被测算法的分类输出。
            std::vector<bool> expected_front(graph.size(), false), needs_support(graph.size(), false);
            for (std::size_t id = 1; id < graph.size(); ++id) {
                expected_front[id] = graph[id].force_address == 1 &&
                    ((dispatch_unlocked && id == ruler_city) || std::any_of(
                    graph[id].neighbors.begin(), graph[id].neighbors.end(),
                    [&](auto n) { return graph[n].force_address == 3; }));
            }
            for (std::size_t id = 1; id < graph.size(); ++id) {
                needs_support[id] = expected_front[id] && std::none_of(
                    graph[id].neighbors.begin(), graph[id].neighbors.end(),
                    [&](auto n) { return expected_front[n]; });
            }
            for (std::size_t id = 1; id < graph.size(); ++id) {
                require(actual[id].ruler_dispatch_frontline ==
                            (dispatch_unlocked && id == ruler_city && graph[id].force_address == 1),
                        "ruler dispatch marker requires a valid owned ruler city and unlocked gem");
                if (graph[id].force_address != 1) {
                    require(actual[id].type == CityType::Rear, "foreign city excluded");
                    continue;
                }
                int enemies = 0, friendly = 0, possible_support = 0, chosen_support = 0;
                bool adjacent_needy_front = false;
                for (const auto n : graph[id].neighbors) {
                    const auto force = graph[n].force_address;
                    enemies += force == 3;
                    friendly += force == 1 || force == 2;
                    adjacent_needy_front |= needs_support[n];
                    possible_support += force == 1 && actual[n].type != CityType::Frontline;
                    chosen_support += actual[n].type == CityType::NearFrontline;
                }
                require(actual[id].enemy_neighbors == enemies && actual[id].friendly_neighbors == friendly,
                        "neighbor counts consistent");
                require((actual[id].type == CityType::Frontline) == expected_front[id], "frontline equivalence");
                if (needs_support[id] && possible_support) {
                    require(chosen_support > 0, "frontline support coverage preserved");
                }
                if (actual[id].type == CityType::NearFrontline) {
                    require(adjacent_needy_front && enemies == 0, "support neighbors a frontline needing support");
                    bool indispensable = false;
                    for (const auto n : graph[id].neighbors) {
                        if (!needs_support[n]) continue;
                        int coverage = 0;
                        for (const auto s : graph[n].neighbors) coverage += actual[s].type == CityType::NearFrontline;
                        indispensable |= coverage == 1;
                    }
                    require(indispensable, "support redundancy removed");
                }
            }
        }
        std::cout << "PASS alliance boundaries, connected/isolated fronts, ruler dispatch bases, ownership, "
                     "support pruning, resource integration and 1000 random maps\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
