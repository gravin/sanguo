#include "resource_allocation.hpp"

#include <iostream>
#include <limits>
#include <random>

namespace {

void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void verify(const std::vector<bazhen::TroopAllocationCity>& cities) {
    const auto result = bazhen::allocate_city_troops(cities);
    check(result.size() == cities.size(), "allocation only includes selected cities");
    std::uint64_t original_total = 0;
    std::uint64_t reserve_total = 0;
    const bool has_target = std::any_of(cities.begin(), cities.end(), [](const auto& city) {
        return city.weight > 0.0;
    });
    for (const auto& city : cities) {
        original_total += city.current_troops;
        reserve_total += city.bandit_reserve;
    }
    std::uint64_t added = 0, required_transfers = 0;
    for (std::size_t index = 0; index < cities.size(); ++index) {
        const auto& city = cities[index];
        if (reserve_total > original_total) {
            if (city.bandit_reserve == 0) {
                check(result[index] == 0, "scarce troops go only to bandit cities");
            }
            const long double share = static_cast<long double>(original_total) *
                                      city.bandit_reserve / reserve_total;
            check(std::abs(static_cast<long double>(result[index]) - share) < 1.0L,
                  "insufficient anti-bandit troops must follow proportional demand");
        } else if (!has_target) {
            check(result[index] >= city.bandit_reserve,
                  "rear-only selections must meet affordable anti-bandit reserves");
            if (result[index] > city.current_troops) added += result[index] - city.current_troops;
            if (city.bandit_reserve > city.current_troops) {
                required_transfers += city.bandit_reserve - city.current_troops;
            }
        } else if (cities[index].weight == 0.0) {
            check(result[index] == city.bandit_reserve,
                  "rear cities receive only the anti-bandit reserve, never weighted extras");
        } else {
            check(result[index] >= city.bandit_reserve,
                  "ordinary frontline floors cannot cancel affordable anti-bandit reserves");
        }
    }
    if (!has_target && reserve_total <= original_total) {
        check(added == required_transfers,
              "rear-only redistribution must move only troops required to meet reserve shortages");
    }
    check(std::accumulate(result.begin(), result.end(), std::uint64_t{0}) == original_total,
          "all selected troops, including rear garrisons, must be conserved");
}

void test_bandit_reserves() {
    using bazhen::allocate_city_troops;
    // 后方只留足贼王所需驻军，余兵仍按原公式流向前线与支援。
    const auto expected = bazhen::allocate_resource(52'000, {15'000, 9'000}, {340, 180});
    check(allocate_city_troops({{10'000, 15'000, 340}, {2'000, 9'000, 180},
                                {50'000, 0, 0, 10'000}}) ==
              std::vector<std::uint64_t>{expected[0], expected[1], 10'000},
          "bandit rear city keeps its requested reserve before ordinary allocation");
    check(allocate_city_troops({{0, 15'000, 340, 20'000}, {40'000, 0, 0, 10'000}}) ==
              std::vector<std::uint64_t>{30'000, 10'000},
          "frontline reserve can exceed its ordinary floor without double counting");
    // 兵够剿匪但不够普通前线最低兵力时，仍须优先保留剿匪兵。
    check(allocate_city_troops({{0, 15'000, 340, 5'000}, {12'000, 0, 0, 5'000}}) ==
              std::vector<std::uint64_t>{7'000, 5'000},
          "dropping unaffordable frontline floors must not drop bandit reserves");
    check(allocate_city_troops({{0, 15'000, 340}, {0, 9'000, 180},
                                {8'000, 0, 0, 5'000}}) ==
              std::vector<std::uint64_t>{1'962, 1'038, 5'000},
          "only troops remaining after the rear reserve enter weighted scarcity allocation");
    check(allocate_city_troops({{0, 15'000, 340}, {0, 0, 0, 3},
                                {7, 0, 0, 6}}) ==
              std::vector<std::uint64_t>{0, 2, 5},
          "insufficient reserves allocate proportionally to bandit cities only");
    check(allocate_city_troops({{1, 0, 0, 1}, {0, 0, 0, 1}, {0, 15'000, 340}}) ==
              std::vector<std::uint64_t>{1, 0, 0},
          "equal bandit reserve remainders break ties by stable input order");
    check(allocate_city_troops({{0, 0, 0, 100}, {0, 15'000, 340, 200}}) ==
              std::vector<std::uint64_t>{0, 0},
          "zero available troops cannot create anti-bandit garrisons");

    // 全后方时只补缺，不将其余各城原驻军清空或平均分配。
    check(allocate_city_troops({{1'000, 0, 0, 5'000}, {9'000, 0, 0},
                                {5'000, 0, 0, 2'000}}) ==
              std::vector<std::uint64_t>{5'000, 6'000, 4'000},
          "rear-only shortages take exactly the missing troops proportionally from surplus");
    check(allocate_city_troops({{5'000, 0, 0, 5'000}, {9'000, 0, 0},
                                {5'000, 0, 0, 2'000}}) ==
              std::vector<std::uint64_t>{5'000, 9'000, 5'000},
          "rear-only selection with met reserves preserves every original garrison");
    check(allocate_city_troops({{0, 0, 0, 5'000}, {7'000, 0, 0, 2'000}}) ==
              std::vector<std::uint64_t>{5'000, 2'000},
          "rear-only reserves exactly equal to total troop pool are all satisfied");
    check(allocate_city_troops({{0, 15'000, 340, 5'000}, {0, 9'000, 180, 3'000},
                                {10'000, 0, 0, 2'000}}) ==
              std::vector<std::uint64_t>{5'000, 3'000, 2'000},
          "zero weighted remainder is valid when all troops are reserved for bandits");
}

void test_mixed_and_rear_only() {
    using bazhen::TroopAllocationCity;
    // 前线重要度4，支援重要度2：原有最低储备及权重保持不变。
    const std::vector<TroopAllocationCity> mixed{
        {10'000, 15'000, 340}, {2'000, 9'000, 180}, {50'000, 0, 0}};
    const auto expected = bazhen::allocate_resource(62'000, {15'000, 9'000}, {340, 180});
    const auto actual = bazhen::allocate_city_troops(mixed);
    check(actual == std::vector<std::uint64_t>{expected[0], expected[1], 0},
          "rear troops move into the unchanged frontline/support allocation formula");
    verify(mixed);
    verify({{3'333, 0, 0}, {7'777, 0, 0}, {0, 0, 0}});
    verify({{12'345, 0, 0}});
    verify({});
    check(bazhen::allocate_city_troops({{7, 0, 0}, {0, 9'000, 180}}) ==
              std::vector<std::uint64_t>{0, 7},
          "support-only targets receive all selected troops even below their floor");
    check(bazhen::allocate_city_troops({{0, 15'000, 340}, {7, 0, 0}}) ==
              std::vector<std::uint64_t>{7, 0},
          "a sole frontline receives all troops from the selected rear city");
}

void test_zero_small_and_rounding() {
    // 后方排在第一位，防止取整补余按原下标把兵误分回后方。
    for (std::uint64_t total = 0; total < 1'000; ++total) {
        verify({{total, 0, 0}, {0, 15'000, 340}, {0, 9'000, 180}});
    }
    check(bazhen::allocate_city_troops({{1, 0, 0}, {0, 15'000, 340}, {0, 9'000, 180}}) ==
              std::vector<std::uint64_t>{0, 1, 0},
          "the only rounding remainder goes to a positive-weight city");
    check(bazhen::allocate_city_troops({{24'000, 0, 0}, {0, 15'000, 340}, {0, 9'000, 180}}) ==
              std::vector<std::uint64_t>{0, 15'000, 9'000},
          "exactly enough troops still satisfy the original frontline/support floors");
    verify({{0, 0, 0}, {0, 15'000, 340}, {0, 9'000, 180}});
}

void test_shared_resource_formula() {
    check(bazhen::allocate_resource(100, {10, 20, 30}, {1, 1, 2}) ==
              std::vector<std::uint64_t>{20, 30, 50},
          "gold/supplies still receive their original floors plus weighted remainder");
    check(bazhen::allocate_resource(5, {10, 20, 30}, {1, 1, 2}) ==
              std::vector<std::uint64_t>{1, 1, 3},
          "insufficient resources still discard floors and use weighted allocation");
    check(bazhen::allocate_resource(0, {10, 20}, {1, 2}) ==
              std::vector<std::uint64_t>{0, 0},
          "zero resources cannot create resources from minimum reserves");
    // 兵粮公式使用最终兵力：后方仍有原来的基础粮食权重和储备。
    const auto troops = bazhen::allocate_city_troops({{0, 15'000, 340}, {100'000, 0, 0}});
    const auto supplies = bazhen::allocate_resource(
        300'000, {std::max<std::uint64_t>(80'000, troops[0] * 2),
                  std::max<std::uint64_t>(30'000, troops[1] * 2)},
        {static_cast<double>(troops[0]) * 3 + 100'000,
         static_cast<double>(troops[1]) * 3 + 50'000});
    check(supplies[0] >= 200'000 && supplies[1] >= 30'000 &&
              supplies[0] + supplies[1] == 300'000,
          "rear cities still receive supplies, with troop-dependent needs following final troops");
}

void test_random_conservation() {
    std::mt19937 random(20260915);
    for (int trial = 0; trial < 2'000; ++trial) {
        std::vector<bazhen::TroopAllocationCity> cities;
        const auto count = 1 + random() % 50;
        for (std::size_t index = 0; index < count; ++index) {
            const auto type = random() % 3;
            const double importance = random() % 12;
            const std::uint64_t troops = trial % 2 == 0 ? random() % 500'000 : random();
            cities.push_back({troops, type == 0 ? 15'000ULL : type == 1 ? 9'000ULL : 0ULL,
                              type == 0 ? 240 + importance * 25
                            : type == 1 ? 150 + importance * 15 : 0.0});
        }
        verify(cities);
    }
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    verify({{maximum, 0, 0}, {maximum, 0, 0}, {maximum, 15'000, 340}});
}

void test_random_bandit_conservation() {
    std::mt19937 random(20261108);
    for (int trial = 0; trial < 3'000; ++trial) {
        std::vector<bazhen::TroopAllocationCity> cities;
        const auto count = 1 + random() % 50;
        const bool rear_only = trial % 3 == 0;
        for (std::size_t index = 0; index < count; ++index) {
            const auto type = rear_only ? 2 : random() % 3;
            const auto troops = trial % 2 == 0 ? random() % 20'000 : random();
            const auto reserve = random() % 3 == 0 ? 0 : 1 + random() % 100'000;
            cities.push_back({troops,
                              type == 0 ? 15'000ULL : type == 1 ? 9'000ULL : 0ULL,
                              type == 0 ? 340.0 : type == 1 ? 180.0 : 0.0,
                              reserve});
        }
        verify(cities);
    }
    constexpr auto maximum = std::numeric_limits<std::uint32_t>::max();
    verify({{maximum, 0, 0, maximum}, {maximum, 0, 0, maximum},
            {maximum, 15'000, 340, maximum}});
}

} // namespace

int main() {
    try {
        test_mixed_and_rear_only();
        test_bandit_reserves();
        test_zero_small_and_rounding();
        test_shared_resource_formula();
        test_random_conservation();
        test_random_bandit_conservation();
        std::cout << "PASS resource allocation: rear zero, rear-only unchanged, positive-target "
                     "remainders, original floors, gold/supplies, bandit reserves, "
                     "5000 conservation cases\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL resource allocation: " << error.what() << '\n';
        return 1;
    }
}
