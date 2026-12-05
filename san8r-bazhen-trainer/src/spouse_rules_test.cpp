#include "spouse_rules.hpp"

#include <iostream>
#include <stdexcept>

namespace {
void check(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

void test_limits_and_conflicts() {
    bazhen::Officer man, woman, unknown;
    man.id = 1; man.address = 0x1000; man.sex = 0;
    woman.id = 2; woman.address = 0x2000; woman.sex = 1;
    check(bazhen::spouse_limit(man) == 3 && bazhen::spouse_limit(woman) == 1 &&
          bazhen::spouse_limit(unknown) == 0, "sex-specific and unknown-sex limits");
    check(bazhen::spouse_pair_allowed(man, woman, 0, 0, false), "new pair allowed");
    check(bazhen::spouse_pair_allowed(woman, man, 0, 2, false), "female primary allowed");
    check(bazhen::spouse_pair_allowed(man, woman, 2, 0, false), "third wife allowed");
    check(!bazhen::spouse_pair_allowed(man, woman, 3, 0, false), "fourth wife blocked");
    check(!bazhen::spouse_pair_allowed(man, woman, 0, 1, false), "existing husband retained");
    check(!bazhen::spouse_pair_allowed(woman, man, 1, 0, false), "female primary already married");
    check(!bazhen::spouse_pair_allowed(woman, man, 0, 3, false), "candidate husband full");
    check(!bazhen::spouse_pair_allowed(man, woman, 0, 0, true), "duplicate/oath/enemy pair blocked");
    check(!bazhen::spouse_pair_allowed(man, man, 0, 0, false), "self blocked");
    check(!bazhen::spouse_pair_allowed(man, unknown, 0, 0, false), "unknown sex blocked");
    auto other = woman;
    other.id = 3;
    check(!bazhen::spouse_pair_allowed(woman, other, 0, 0, false), "same sex blocked");
    woman.father_address = man.address;
    check(!bazhen::spouse_pair_allowed(man, woman, 0, 0, false) &&
          !bazhen::spouse_pair_allowed(woman, man, 0, 0, false), "parent-child both directions blocked");
    woman.father_address = man.father_address = 0x9000;
    check(!bazhen::spouse_pair_allowed(man, woman, 0, 0, false), "shared father blocked");
    woman.father_address = man.father_address = 0;
    woman.mother_address = man.mother_address = 0xA000;
    check(!bazhen::spouse_pair_allowed(man, woman, 0, 0, false), "shared mother blocked");
}

void test_groups() {
    std::vector<bazhen::AffinityPair> pairs{{10, 11}, {10, 12}, {10, 13},
        {11, 10}, {10, 11}, {20, 21}, {30, 30}};
    auto groups = bazhen::form_spouse_groups(pairs);
    check(groups.size() == 2, "one husband and three wives are one group");
    check(groups[0].member_ids == std::vector<std::uint16_t>{10, 11, 12, 13},
          "reverse and duplicate edges do not duplicate members");
    check(groups[1].member_ids == std::vector<std::uint16_t>{20, 21}, "separate marriages stay separate");
    check(bazhen::form_spouse_groups({}).empty(), "empty snapshot supported");
    pairs = {{2, 3}, {1, 2}, {4, 3}};
    groups = bazhen::form_spouse_groups(pairs);
    check(groups.size() == 1 && groups[0].member_ids.size() == 4,
          "unusual existing marriage graph is displayed, not rewritten");
}
}

int main() {
    try {
        test_limits_and_conflicts();
        test_groups();
        std::cout << "PASS spouse rules: groups, limits, existing marriages and conflicts\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL spouse rules: " << error.what() << '\n';
        return 1;
    }
}
