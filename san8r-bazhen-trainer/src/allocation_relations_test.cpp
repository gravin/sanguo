#include "allocation_relations.hpp"
#include "allocation_settings.hpp"

#include <fstream>
#include "governor_matching.hpp"
#include "tactician_matching.hpp"

#include <iostream>
#include <stdexcept>

namespace {
using namespace bazhen;

struct Edge {
    std::uintptr_t left, right;
    int type;
};

void check(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

std::vector<Officer> make_officers() {
    std::vector<Officer> officers(5);
    for (std::uint16_t i = 0; i < officers.size(); ++i) {
        officers[i].id = i + 10;
        officers[i].address = i + 100;
        officers[i].intelligence = 90;
    }
    return officers;
}

void test_persistent_exclusions() {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        (L"BaZhen-test-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
         std::to_wstring(GetTickCount64()));
    const auto path = dir / L"分配设置.txt";
    AllocationExclusions saved, reloaded;
    check(load_allocation_settings(path, saved).ok && saved.empty() && !fs::exists(dir),
          "first start should not require or create settings");
    const auto affinity = relation_pair_key(11, 10);
    const auto parent = relation_pair_key(10, 65535);
    saved.affinity_pairs.insert(affinity);
    saved.parent_pairs.insert(parent);
    saved.oath_members.insert(12);
    check(save_allocation_settings(path, saved).ok, "save all three relation types");
    check(load_allocation_settings(path, reloaded).ok &&
          reloaded.affinity_pairs == saved.affinity_pairs &&
          reloaded.parent_pairs == saved.parent_pairs &&
          reloaded.oath_members == saved.oath_members, "reopen saved exclusions");
    reloaded.affinity_pairs.clear();
    check(save_allocation_settings(path, reloaded).ok && load_allocation_settings(path, saved).ok &&
          saved.affinity_pairs.empty() && saved.parent_pairs.contains(parent) &&
          saved.oath_members.contains(12), "restore one relation and retain others");

    const auto locked = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    check(locked != INVALID_HANDLE_VALUE, "open settings without delete sharing");
    const auto blocked = save_allocation_settings(path, {});
    CloseHandle(locked);
    check(!blocked.ok && load_allocation_settings(path, saved).ok &&
          saved.oath_members.contains(12), "failed replacement preserves last good file");
    std::ofstream(path, std::ios::app) << "parent 1 70000\n";
    check(!load_allocation_settings(path, saved).ok && saved.oath_members.contains(12),
          "invalid records must not replace in-memory settings");
    check(save_allocation_settings(path, {}).ok && load_allocation_settings(path, saved).ok &&
          saved.empty(), "restore all and reopen");
    fs::remove(path);
    check(fs::remove(dir), "no temporary settings file left behind");
}

void test_affinity() {
    auto display = make_officers();
    const std::vector<Edge> dynamic, fixed{{100, 101, 2}, {101, 102, 2}};
    rebuild_officer_relations(display, dynamic, fixed, {});
    auto plan = display;
    AllocationExclusions excluded;
    excluded.affinity_pairs.insert(relation_pair_key(11, 10));
    rebuild_officer_relations(plan, dynamic, fixed, excluded);
    check(plan[0].circle_summon_ids.empty() && plan[0].relation_count == 0 &&
          plan[1].circle_summon_ids == std::vector<std::uint16_t>{12} &&
          plan[1].relation_count == 1, "ignore only the chosen pair in both directions");
    check(display[0].affinity_count == 1 && display[1].relation_count == 2 &&
          display[1].circle_summon_ids.size() == 2, "display snapshot must not change");
    const auto bonus = [](const auto& officers) {
        return governor_relation_bonus_x12500(officers[1], CityType::Rear,
            [&](auto id) { return id == 10 ? &officers[0] : nullptr; });
    };
    check(bonus(display) > 0 && bonus(plan) == 0, "no governor bonus for excluded relationship");
    check(tactician_affinity_score(plan[1], &plan[0], 42) == 42 &&
          tactician_affinity_score(plan[1], &plan[2], 42) == 100,
          "tacticians use normal compatibility where relationship was ignored");
    rebuild_officer_relations(plan, dynamic, fixed, {});
    check(plan[1].relation_count == 2 && plan[1].circle_summon_ids.size() == 2,
          "restoration must not duplicate edges");
}

void test_circle_display() {
    auto officers = make_officers();
    for (auto& officer : officers) officer.historical_faction = "—";
    officers[4].father_address = 100;
    const std::vector<Edge> dynamic{{100, 101, 1}, {102, 103, 2}};
    const std::vector<Edge> fixed{{100, 102, 2}};
    std::vector<RelationCircle> circles;
    const std::unordered_set<std::uint16_t> all{10, 11, 12, 13, 14};
    const auto rebuild = [&](const AllocationExclusions& settings) {
        rebuild_officer_relations(officers, dynamic, fixed, settings);
        check(build_relation_circles(officers, all, circles).ok, "build circle display");
    };
    rebuild({});
    check(circles.size() == 1 && circles[0].members.size() == 5 &&
          circles[0].members.front().relationship_value == 11,
          "the original affinity joins both groups and the child");
    AllocationExclusions settings;
    settings.affinity_pairs.insert(relation_pair_key(10, 12));
    settings.parent_pairs.insert(relation_pair_key(10, 14));
    rebuild(settings);
    check(circles.size() == 3 && circles[0].members.size() == 2 &&
          circles[1].members.size() == 2 && circles[2].unassigned,
          "removed bridge and parent split the original circle");
    const auto& ruler = circles[0].members[0];
    const auto& adviser = circles[1].members[0];
    check(ruler.officer_id == 10 && ruler.type == RelationCircleMemberType::Oath &&
          ruler.relationship_value == 5 && ruler.relations.size() == 1 &&
          ruler.relations.front().related_id == 11, "ruler details and score exclude both pairs");
    check(adviser.officer_id == 12 && adviser.type == RelationCircleMemberType::Spouse &&
          adviser.relationship_value == 3 && adviser.relations.size() == 1 &&
          adviser.relations.front().related_id == 13, "adviser retains spouse only");
    check(circles[2].members.front().relations.empty(), "child details are empty");
    settings.oath_members.insert(11);
    officers[0].historical_faction = officers[1].historical_faction = "team";
    rebuild(settings);
    check(circles[1].historical_only && circles[1].members.front().relationship_value == 1 &&
          circles[1].members.front().relations.empty(), "ignored oath permits historical fallback");
    check(build_relation_circles(officers, {12}, circles).ok && circles.size() == 1 &&
          circles.front().unassigned && circles.front().members.front().relations.size() == 1,
          "scope narrows circle membership without losing unexcluded direct relations");
    rebuild({});
    check(circles.size() == 1 && circles[0].members.size() == 5,
          "restoration merges circles without stale entries");
}

void test_oath() {
    auto plan = make_officers();
    const std::vector<Edge> dynamic{{100, 101, 1}, {101, 102, 1}, {100, 102, 1}, {101, 103, 2}};
    const std::vector<Edge> fixed{{101, 104, 2}, {101, 100, 2}};
    AllocationExclusions excluded;
    excluded.oath_members.insert(11);
    rebuild_officer_relations(plan, dynamic, fixed, excluded);
    check(plan[0].circle_summon_ids == std::vector<std::uint16_t>{12} &&
          plan[2].oath_count == 1, "remaining oath members stay together");
    check(plan[1].circle_summon_ids == std::vector<std::uint16_t>{13, 14} &&
          plan[1].oath_count == 0, "spouse and other affinity survive oath exclusion");
}

void test_parents() {
    auto plan = make_officers();
    plan[2].father_address = plan[3].father_address = 100;
    plan[2].mother_address = 101;
    plan[4].father_address = 999;
    const std::vector<Edge> dynamic, fixed{{100, 103, 2}};
    AllocationExclusions excluded;
    excluded.parent_pairs.insert(relation_pair_key(12, 10));
    rebuild_officer_relations(plan, dynamic, fixed, excluded);
    check(plan[2].father_address == 100 && plan[2].circle_summon_ids ==
          std::vector<std::uint16_t>{11}, "keep mother and raw father pointer");
    const auto groups = parent_child_groups(plan);
    check(groups.size() == 2 && groups[0].primary_id == 10 &&
          groups[0].related_ids == std::vector<std::uint16_t>{12, 13} &&
          groups[1].primary_id == 11, "parent page uses full unfiltered family data");
    excluded.parent_pairs.insert(relation_pair_key(10, 13));
    rebuild_officer_relations(plan, dynamic, fixed, excluded);
    check(plan[0].relations.size() == 1 && plan[0].relations[0].type == OfficerRelationType::Affinity,
          "overlapping affinity remains after parent exclusion");
    excluded.parent_pairs.clear();
    excluded.affinity_pairs.insert(relation_pair_key(10, 13));
    rebuild_officer_relations(plan, dynamic, fixed, excluded);
    check(plan[0].relation_count == 2 && plan[3].circle_summon_ids.empty(),
          "parent direction must be recomputed without the overlapping affinity");
    excluded.parent_pairs.insert(relation_pair_key(10, 12));
    rebuild_officer_relations(plan, dynamic, fixed, excluded);
    check(plan[3].circle_summon_ids == std::vector<std::uint16_t>{10},
          "only remaining child can summon parent with no peers");
}
} // namespace

int main() {
    try {
        test_persistent_exclusions();
        test_affinity();
        test_circle_display();
        test_oath();
        test_parents();
        std::cout << "PASS allocation relationship exclusions and restoration\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
