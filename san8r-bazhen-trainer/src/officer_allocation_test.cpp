#include "officer_allocation.hpp"

#include <iostream>
#include <stdexcept>
#include <vector>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

std::array<double, 4> effective(std::array<double, 4> raw) {
    for (auto& value : raw) value = bazhen::effective_ability(value);
    return raw;
}

void test_effective_ability_and_display() {
    using bazhen::effective_ability;
    using bazhen::ability_average_summary;
    for (const auto [raw, value] : std::array<std::pair<double, double>, 7>{
            {{0, 0}, {30, 30}, {60, 60}, {70, 90}, {80, 120}, {90, 150}, {100, 180}}}) {
        check(effective_ability(raw) == value, "piecewise contribution mapping");
    }
    for (int raw = 0; raw <= 100; ++raw) {
        check(std::abs(bazhen::equivalent_ability(effective_ability(raw)) - raw) < 1e-12,
              "all configured targets must round-trip without changing their displayed value");
        const auto same = ability_average_summary(3 * raw, 3 * effective_ability(raw), 3, raw);
        check(same && same->equivalent == raw && same->original == raw && !same->highlight,
              "homogeneous city should display the original ability unchanged");
    }
    check(3 * effective_ability(60) == effective_ability(100), "medium officers retain meaningful value");
    check(effective_ability(100) / effective_ability(90) == 1.2, "100 must not double 90");
    check(!ability_average_summary(0, 0, 0, 80), "empty city has no average, not zero");
    const auto mixed = ability_average_summary(90 + 30, effective_ability(90) + effective_ability(30), 2, 90);
    check(mixed && mixed->original == 60 && mixed->equivalent == 70 && mixed->highlight,
          "90+30 must show equivalent 70, original 60, and highlight exact 20-point shortage");
    check(!ability_average_summary(120, 180, 2, 89)->highlight,
          "19-point equivalent shortage must not be red even if raw mean is 29 below target");
    check(ability_average_summary(120, 180, 2, 50)->highlight, "20-point surplus remains red");
    check(!ability_average_summary(120, 180, 2, 51)->highlight, "19-point surplus is not red");
    const auto all_zero = ability_average_summary(0, 0, 2, 20);
    check(all_zero && all_zero->equivalent == 0 && all_zero->highlight,
          "occupied city with zero ability is distinct from empty city");
    const auto fractional = ability_average_summary(125, 175, 2, 70);
    check(fractional && std::abs(fractional->equivalent - 69.16666666666667) < 1e-12,
          "retain fractional precision until UI formatting");
    struct Officer { int leadership, martial, intelligence, politics; } officer{90, 30, 100, 60};
    check(bazhen::effective_officer_abilities(officer) == std::array<double, 4>{150, 30, 180, 60},
          "shared city snapshot/allocation conversion preserves stat order");
    check(officer.leadership == 90 && officer.martial == 30 && officer.intelligence == 100 && officer.politics == 60,
          "conversion must not change original officer stats");
}

void test_affinity_and_deficit() {
    using bazhen::allocation_affinity_score;
    using bazhen::allocation_deficit_benefit;
    check(allocation_affinity_score(72, std::nullopt) == 50, "empty affinity is neutral");
    check(allocation_affinity_score(72, 72) == 100, "identical affinity");
    check(allocation_affinity_score(0, 149) == 99, "affinity wraps at 150");
    check(allocation_affinity_score(0, 75) == 0, "opposite affinity");
    check(allocation_affinity_score(0, 0) == 100, "zero is a valid city affinity");

    const std::array<double, 4> target{70, 70, 70, 70};
    const std::array<double, 4> totals{900, 900, 100, 900};
    const auto fighter = effective({95, 95, 20, 20});
    const auto scholar = effective({20, 20, 95, 95});
    check(allocation_deficit_benefit(10, totals, target, scholar) >
              allocation_deficit_benefit(10, totals, target, fighter),
          "nearly full military-heavy city must prefer intelligence shortage");
    check(allocation_deficit_benefit(0, totals, target, scholar) == 0,
          "zero capacity has zero benefit");
    check(allocation_deficit_benefit(1, totals, target, scholar) == 0,
          "no shortages means zero benefit");
    check(std::abs(allocation_deficit_benefit(10, {}, target, effective({100, 0, 0, 0})) -
                   0.9) < 1e-12,
          "targets must convert once and normalize by capacity times 180");

    const std::array<double, 4> target80{80, 80, 80, 80};
    check(allocation_deficit_benefit(10, {}, target80, effective({0, 0, 90, 90})) >
              allocation_deficit_benefit(10, {}, target80, effective({60, 60, 60, 60})),
          "specialist should beat all-60 generalist when all dimensions are short");
    const std::array<double, 4> scholar_full{0, 0, 1200, 1200};
    check(allocation_deficit_benefit(10, scholar_full, target80, effective({0, 0, 90, 90})) == 0 &&
              allocation_deficit_benefit(10, scholar_full, target80, effective({60, 60, 60, 60})) > 0,
          "strong specialist must stop taking priority once those city capabilities are full");
    auto group = effective({90, 0, 0, 0});
    group[0] += bazhen::effective_ability(30);
    check(group[0] == 180 && group[0] != bazhen::effective_ability(120),
          "sum individual contributions, never transform summed raw attributes");
    const auto first = effective({90, 0, 0, 0});
    const auto second = effective({30, 0, 0, 0});
    check(std::abs(allocation_deficit_benefit(10, {}, target80, group) -
                   allocation_deficit_benefit(10, {}, target80, first) -
                   allocation_deficit_benefit(10, first, target80, second)) < 1e-12,
          "whole-circle benefit equals sequential contributions without dividing by group size");
    check(allocation_deficit_benefit(10, first, target80, first) <
              allocation_deficit_benefit(10, {}, target80, first),
          "already supplied ability has diminishing marginal benefit");
    const auto one = effective({80, 80, 80, 80});
    check(bazhen::ability_average_summary(80, 120, 1, 80)->equivalent == 80 &&
              allocation_deficit_benefit(2, one, target80, one) > 0 &&
              allocation_deficit_benefit(1, one, target80, one) == 0,
          "average at target but below capacity still has a total-contribution shortage");
    check(allocation_deficit_benefit(2, {}, {}, one) == 0, "zero targets have no shortage");
}

void test_history() {
    bazhen::CityHistoricalPresence changan;
    bazhen::CityHistoricalPresence hanzhong;
    check(changan.score(830) == 0, "old source city cannot grant history credit");
    changan.add(760);  // 马休 -> 马腾军
    check(changan.score(830) == 60, "one assigned teammate gives 60");
    changan.add(770);  // 马铁
    changan.add(760);
    check(changan.score(830) == 60, "more teammates do not accumulate credit");
    check(hanzhong.score(830) == 0, "other cities do not share historical presence");
    changan.add(771);  // 马腾，无论当前身份
    check(changan.score(830) == 100, "assigned historical leader gives 100");
    check(changan.score(271) == 0, "different historical faction gives no credit");
    hanzhong.add(0);
    hanzhong.add(2076);
    check(hanzhong.score(0) == 0 && hanzhong.score(2001) == 0,
          "unknown histories never count as a shared faction");
    hanzhong.add(158);  // 韩玄，不要求有其他同阵营待分配者
    check(hanzhong.score(271) == 100, "a lone remaining candidate can return to leader");
}

void test_global_selection() {
    using bazhen::IndividualAllocationCandidate;
    using bazhen::select_officer_city;
    std::vector<IndividualAllocationCandidate> pairs{
        {0, 0, 10.0, 0, 0}, {1, 1, 9.0, 90, 60}, {2, 2, 8.999, 100, 100}};
    check(select_officer_city(pairs)->officer == 1,
          "global 90 percent band includes boundary and excludes lower benefits");
    pairs = {{0, 0, 10, 50, 100}, {0, 1, 10, 100, 0}};
    check(select_officer_city(pairs)->city == 1,
          "personal affinity can outweigh historical leader preference");
    pairs = {{0, 0, 10, 90, 0}, {0, 1, 9.5, 90, 100}};
    check(select_officer_city(pairs)->city == 1,
          "similar ability and affinity prefer historical return");
    pairs = {{0, 0, 0, 90, 0}, {1, 1, 0, 90, 60}};
    check(select_officer_city(pairs)->officer == 1,
          "all zero benefits choose the highest combined fit");
    pairs = {{0, 0, 10, 96, 60}, {1, 1, 10, 89, 100}};
    check(select_officer_city(pairs)->officer == 1,
          "comparison must retain fractional fit precision");
    pairs = {{0, 0, 10, 90, 0}, {1, 1, 10, 90, 0}};
    check(select_officer_city(pairs)->officer == 0, "ties keep the first candidate");
    check(!select_officer_city({}), "empty candidate set terminates safely");

    // 黄忠本人72、韩玄9；城市75时必须用本人，而不是用历史君主相性。
    pairs = {{0, 0, 10, bazhen::allocation_affinity_score(72, 75), 0},
             {0, 1, 10, bazhen::allocation_affinity_score(72, 9), 100}};
    check(select_officer_city(pairs)->city == 0, "use officer affinity, not leader affinity");
}

void test_sequential_allocation() {
    struct Person {
        std::uint16_t id;
        std::array<double, 4> values;
        int city{-1};
    };
    struct City {
        std::size_t capacity;
        std::size_t count;
        std::array<double, 4> totals;
        std::array<double, 4> targets;
        double weight;
        bazhen::CityHistoricalPresence history;
    };
    // 一个强将加两个弱同阵营武将，另有一名强智政将。
    std::vector<Person> people{{830, {100, 100, 0, 0}},
                               {760, {10, 10, 10, 10}},
                               {770, {10, 10, 10, 10}},
                               {271, {0, 0, 95, 95}}};
    std::vector<City> cities{{2, 0, {}, {80, 80, 80, 80}, 3, {}},
                             {2, 0, {}, {30, 30, 30, 30}, 1, {}},
                             {0, 0, {}, {100, 100, 100, 100}, 100, {}}};
    std::vector<std::size_t> order;
    while (true) {
        std::vector<bazhen::IndividualAllocationCandidate> pairs;
        for (std::size_t c = 0; c < cities.size(); ++c) {
            const auto& city = cities[c];
            if (city.count >= city.capacity) continue;
            for (std::size_t p = 0; p < people.size(); ++p) {
                const auto& person = people[p];
                if (person.city >= 0) continue;
                pairs.push_back({p, c, bazhen::allocation_deficit_benefit(
                    city.capacity, city.totals, city.targets, effective(person.values)) * city.weight,
                    100, city.history.score(person.id)});
            }
        }
        const auto best = bazhen::select_officer_city(pairs);
        if (!best) break;
        auto& city = cities[best->city];
        auto& person = people[best->officer];
        check(person.city < 0 && city.count < city.capacity,
              "each person assigned once within capacity");
        person.city = static_cast<int>(best->city);
        ++city.count;
        for (std::size_t x = 0; x < city.totals.size(); ++x) {
            city.totals[x] += bazhen::effective_ability(person.values[x]);
        }
        city.history.add(person.id);
        order.push_back(best->officer);
        if (order.size() == 1) {
            check(city.history.score(760) == 60, "history updates after each assignment");
            check(people[1].city < 0 && people[2].city < 0, "teammates do not follow automatically");
        }
    }
    check(order == std::vector<std::size_t>{0, 3, 1, 2},
          "strong officer is not diluted, then deficits favor strong scholar");
    check(people[0].city == 0 && people[3].city == 0 &&
              people[1].city == 1 && people[2].city == 1,
          "strong officers fill frontline while weaker historical teammates can separate");
    check(cities[0].count == 2 && cities[1].count == 2 && cities[2].count == 0,
          "all available slots filled, zero capacity ignored");
}

}  // namespace

int main() {
    try {
        test_effective_ability_and_display();
        test_affinity_and_deficit();
        test_history();
        test_global_selection();
        test_sequential_allocation();
        std::cout << "PASS: effective ability, equivalent display, and unified officer allocation\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        return 1;
    }
}
