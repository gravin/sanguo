#include "oath_selection.hpp"

#include <iostream>
#include <random>
#include <stdexcept>

namespace {

void check(bool condition, const char* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

void test_oath_selection() {
    bazhen::OathSelection draft;
    draft.reset({{10, 11, 12}, {20, 21}, {30, 31, 32, 33}});
    check(draft.set_selected(11, true) && draft.selected().size() == 3 &&
              draft.selected().contains(10) && draft.selected().contains(12),
          "selecting one member must select complete original circle, even if others are hidden");
    check(draft.set_selected(12, true) && draft.selected().size() == 3,
          "same circle must not be double counted");
    check(draft.set_selected(1, true) && draft.selected().size() == 4,
          "three-person old circle can add one unaffiliated officer");
    const auto before_overflow = draft.selected();
    check(draft.blocked(2) == bazhen::OathSelection::Block::Capacity &&
              !draft.set_selected(2, true) && draft.selected() == before_overflow,
          "fifth member must be rejected atomically");
    check(draft.set_selected(10, false) &&
              draft.selected() == std::unordered_set<std::uint16_t>{1},
          "unchecking any old member removes entire circle but preserves unrelated selection");

    check(draft.blocked(30) == bazhen::OathSelection::Block::Capacity &&
              !draft.set_selected(30, true) && draft.selected().size() == 1,
          "whole-circle expansion must respect cap, not merely count the clicked row");
    draft.clear();
    check(draft.set_selected(30, true) && draft.selected().size() == 4,
          "existing full four-member group may be selected");
    check(draft.set_selected(33, false) && draft.selected().empty(),
          "full group can be unchecked when already at cap");
    check(draft.set_selected(20, true), "select two-person original group");
    check(draft.blocked(10) == bazhen::OathSelection::Block::Capacity,
          "two plus three exceeds cap");
    draft.reset({{10, 11}, {20, 21}});
    check(draft.set_selected(10, true) &&
              draft.blocked(20) == bazhen::OathSelection::Block::DifferentGroups &&
              !draft.set_selected(20, true) && draft.selected().size() == 2,
          "retain backend's existing no-merge restriction before save");

    draft.reset();
    check(draft.selected().empty() && draft.group_size(10) == 0,
          "closing or reopening clears selection and old snapshot");
    for (std::uint16_t id = 1; id <= 4; ++id) {
        check(draft.set_selected(id, true), "new group accepts up to four unaffiliated officers");
    }
    check(!draft.set_selected(5, true), "new group rejects fifth member");
    draft.set_selected(2, false);
    check(draft.set_selected(5, true), "unchecking frees capacity");
}

void test_random_toggles() {
    const std::vector<std::vector<std::uint16_t>> groups{{10, 11}, {20, 21, 22}, {30, 31, 32, 33}};
    const std::vector<std::uint16_t> ids{1, 2, 3, 4, 5, 10, 11, 20, 21, 22, 30, 31, 32, 33};
    bazhen::OathSelection draft;
    draft.reset(groups);
    std::mt19937 random(91);
    for (int step = 0; step < 1000; ++step) {
        const auto old = draft.selected();
        const bool success = draft.set_selected(ids[random() % ids.size()], random() % 2 != 0);
        check(success || draft.selected() == old, "rejected selection must never partially apply");
        check(draft.selected().size() <= 4, "random selections must obey four-person cap");
        int group_count = 0;
        for (const auto& group : groups) {
            std::size_t selected_count = 0;
            for (const auto id : group) {
                selected_count += draft.selected().contains(id) ? 1 : 0;
            }
            check(selected_count == 0 || selected_count == group.size(),
                  "original circles must always be completely checked or unchecked");
            group_count += selected_count > 0 ? 1 : 0;
        }
        check(group_count <= 1, "unsupported old-circle merges cannot enter draft");
    }
}

} // namespace

int main() {
    try {
        test_oath_selection();
        test_random_toggles();
        std::cout << "PASS oath selection: whole-group toggle, 4-person cap, reset, 1000 random toggles\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
