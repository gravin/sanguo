#include "historical_batch.hpp"

#include <iostream>
#include <numeric>
#include <stdexcept>
#include <unordered_set>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_batch_selection() {
    // 开始时两个统将都优于智将；加入第一个统将后，应改选智将。
    const std::array<std::array<double, 4>, 4> values{{
        {95, 0, 0, 0}, {90, 0, 0, 0}, {0, 0, 70, 0}, {10, 0, 0, 0}}};
    const std::vector<std::size_t> members{0, 1, 2, 3};
    const auto attributes = [&](std::size_t member) { return values.at(member); };
    const auto gain = [](const std::array<double, 4>& totals) {
        double result = 0;
        for (const auto value : totals) {
            const double remaining = std::max(100.0 - value, 0.0);
            result += 10000.0 - remaining * remaining;
        }
        return result;
    };
    const auto batch = bazhen::select_historical_batch(
        members, 2, std::nullopt, attributes, gain);
    check(batch.members == std::vector<std::size_t>{0, 2},
          "must recalculate after each pick, not sort initial gains");
    check(batch.totals == std::array<double, 4>{95, 0, 70, 0},
          "score must use only the selected batch totals");

    const auto with_leader = bazhen::select_historical_batch(
        members, 2, 3, attributes, gain);
    check(with_leader.members == std::vector<std::size_t>{3, 2},
          "weak leader must be included first, then recalculate remaining gains");
    const auto outside_leader = bazhen::select_historical_batch(
        members, 2, 99, attributes, gain);
    check(outside_leader.members == batch.members,
          "leader outside this circle must not be pulled in");

    for (const auto capacity : {std::size_t{0}, std::size_t{1}}) {
        check(bazhen::select_historical_batch(
                  members, capacity, 3, attributes, gain).members.empty(),
              "fewer than two available slots must not form a batch");
    }
    for (const auto capacity : {members.size(), members.size() + 10}) {
        const auto whole = bazhen::select_historical_batch(
            members, capacity, 3, attributes,
            [](const std::array<double, 4>&) -> double {
                throw std::runtime_error("whole circle needs no greedy search");
            });
        check(whole.members == members &&
                  whole.totals == std::array<double, 4>{195, 0, 70, 0},
              "whole circle should be kept intact when it fits");
    }
    const auto zero_gain = bazhen::select_historical_batch(
        members, 2, std::nullopt, attributes,
        [](const std::array<double, 4>&) { return 0.0; });
    check(zero_gain.members == std::vector<std::size_t>{0, 1},
          "zero gains must still select the first available members");
    check(members == std::vector<std::size_t>{0, 1, 2, 3},
          "candidate simulation must not mutate circle membership");

    // 12人圈只能接纳5人时，君主仍须包含在5人内，另外7人保持未选。
    std::vector<std::size_t> large_circle(12);
    std::iota(large_circle.begin(), large_circle.end(), std::size_t{0});
    const auto selected = bazhen::select_historical_batch(
        large_circle, 5, 11,
        [](std::size_t member) {
            return std::array<double, 4>{static_cast<double>(member + 1), 0, 0, 0};
        }, gain);
    const std::unordered_set<std::size_t> unique(
        selected.members.begin(), selected.members.end());
    check(unique.size() == 5 && unique.contains(11) && large_circle.size() == 12,
          "partial circle must select five distinct members including the leader");
}

}  // namespace

int main() {
    try {
        test_batch_selection();
        std::cout << "PASS historical batch: partial/full capacity, leader inclusion, "
                     "marginal recalculation, selected totals, zero gains, isolation\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL historical batch: " << error.what() << '\n';
        return 1;
    }
}
