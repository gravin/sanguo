#include "affinity_removal.hpp"

#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {
using namespace bazhen::affinity_removal;

void check(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

struct FakeGame {
    Snapshot state;
    int writes{}, sorts{}, snapshots{};
    int fail_write{}, fail_snapshot{}, fail_sort{};
    bool partial_write{}, reuse_object{};

    std::optional<Record> read(std::uintptr_t object) const {
        for (const auto* table : {&state.runtime, &state.source}) {
            for (const auto& record : *table) if (record.object == object) return record;
        }
        return std::nullopt;
    }
    bool write(const Record& expected, const Record& replacement) {
        if (read(expected.object) != expected) return false;
        const bool fail = ++writes == fail_write;
        for (auto* table : {&state.runtime, &state.source}) {
            for (auto& record : *table) {
                if (record.object != expected.object) continue;
                if (fail && reuse_object) record.fields = {501, 900, 2};
                else if (fail && partial_write) std::memcpy(record.fields.data(), replacement.fields.data(), 9);
                else if (!fail) record = replacement;
            }
        }
        return !fail;
    }
    bool sort() {
        if (++sorts == fail_sort) return false;
        std::stable_sort(state.runtime.begin(), state.runtime.end(), [](const auto& a, const auto& b) {
            if (!a.type() || !b.type()) return a.type() > b.type();
            return a.pair() < b.pair();
        });
        return true;
    }
    Result execute_plan(const Plan& plan) {
        return execute(plan,
            [&]() -> std::optional<Snapshot> {
                if (++snapshots == fail_snapshot) return std::nullopt;
                return state;
            },
            [&](auto object) { return read(object); },
            [&](const auto& before, const auto& after) { return write(before, after); },
            [&]() { return sort(); });
    }
};

Snapshot fixture() {
    // 张辽663/马超769仅存在于当前表；旧源表仍有高顺254/张辽663。
    return {{{100, {147, 663, 2}}, {101, {663, 769, 2}},
             {102, {663, 987, 2}}, {103, {0, 0, 0}}},
            {{200, {254, 663, 2}}, {201, {0, 0, 0}}}};
}

void check_state(Snapshot actual, Snapshot expected, const char* message) {
    check(canonicalize(actual) && canonicalize(expected) && actual == expected, message);
}

void run_tests() {
    auto before = fixture();
    auto plan = make_plan(before, {{663, 769}});
    check(plan && plan->changes.size() == 1 && plan->pair_count == 1,
          "runtime-only affinity must be removable without an old source record");
    FakeGame game{before};
    check(game.execute_plan(*plan) == Result::Success, "runtime-only deletion failed");
    check_state(game.state, plan->after, "unselected/source relations changed");
    check(game.state.runtime[1].fields[1] == 987 && !game.state.runtime.back().type(),
          "deleted slot must move after surviving relations for binary search");
    check(game.sorts == 1 && game.writes == 1, "unexpected writes/reindex calls");

    before.source.push_back({202, {769, 663, 2}});
    before.runtime.insert(before.runtime.end() - 1, {104, {663, 769, 0xaabbcc0000000102ULL}});
    plan = make_plan(before, {{663, 769}});
    check(plan && plan->changes.size() == 2, "clear all current duplicates, never change source");
    game = FakeGame{before};
    check(game.execute_plan(*plan) == Result::Success, "runtime-only flagged affinity deletion failed");
    check(game.state.source == before.source, "matching source records must remain untouched");
    check(game.read(104)->fields[2] == 0xaabbcc0000000000ULL,
          "clear type and flags, preserve reserved bytes");
    check_state(game.state, plan->after, "multi-record deletion changed unrelated data");

    check(!make_plan(fixture(), {{254, 663}}), "source-only stale relationship must not be removed");
    check(!make_plan(fixture(), {{663, 769}, {1, 2}}), "missing pair must reject entire batch");
    check(!make_plan(fixture(), {}), "empty selection must not produce a plan");
    check(!make_plan(fixture(), {{663, 663}}), "self-pair must be rejected");
    auto invalid = fixture();
    invalid.runtime[1].fields[2] = 1;
    check(!make_plan(invalid, {{663, 769}}), "hatred is not a removable affinity");
    invalid = fixture();
    invalid.runtime[1].fields[2] = 3;
    check(!make_plan(invalid, {{663, 769}}), "unknown record type must be rejected");
    invalid = fixture();
    invalid.runtime.push_back(invalid.runtime[0]);
    check(!make_plan(invalid, {{663, 769}}), "duplicate object pointers must be rejected");

    game = FakeGame{before};
    game.state.runtime[0].fields[2] = 1;
    check(game.execute_plan(*plan) == Result::Stale && game.writes == 0 && game.sorts == 0,
          "stale whole-table snapshot must cause zero writes");

    for (int failed = 1; failed <= 2; ++failed) {
        game = FakeGame{before};
        game.fail_write = failed;
        game.partial_write = true;
        check(game.execute_plan(*plan) == Result::RolledBack, "partial write must roll back");
        check_state(game.state, before, "rollback must restore all attempted records exactly");
    }
    game = FakeGame{before};
    game.fail_sort = 1;
    check(game.execute_plan(*plan) == Result::RolledBack, "sort failure must restore records");
    check_state(game.state, before, "sort failure lost original relations");
    game = FakeGame{before};
    game.fail_snapshot = 2;
    check(game.execute_plan(*plan) == Result::RolledBack, "post-write read failure must roll back");
    check_state(game.state, before, "readback failure lost original relations");
    game = FakeGame{before};
    game.fail_write = 1;
    game.reuse_object = true;
    check(game.execute_plan(*plan) == Result::RestoreFailed, "reused object must report unsafe restore");
    check(game.read(plan->changes.front().before.object)->fields == Fields{501, 900, 2},
          "rollback must not overwrite a newly created foreign relationship");

    // 不允许通过别名对象间接改写源表。
    auto shared = fixture();
    shared.source.push_back(shared.runtime[1]);
    plan = make_plan(shared, {{663, 769}});
    check(!plan, "shared current/source target must be rejected");
}

void run_add_tests() {
    // 用户复现：张辽已有高顺，同时有只在当前表中的关系及只在旧表中的关系。
    Snapshot before{{{100, {254, 663, 2}}, {101, {663, 769, 2}},
                     {102, {0, 0, 0xaabbcc0000000000ULL}}, {103, {0, 0, 0}},
                     {104, {40, 41, 0x102}}, {105, {60, 61, 1}}},
                    {{200, {254, 663, 2}}, {201, {663, 987, 2}}}};
    const auto plan = make_add_plan(before, {{663, 2008}});
    check(plan && plan->changes.size() == 1, "Xiang-Zhang should add exactly one current record");
    FakeGame game{before};
    check(game.execute_plan(*plan) == Result::Success, "overlapping Xiang-Zhang addition failed");
    check_state(game.state, plan->after, "Gao-Zhang or unrelated runtime/source relations changed");
    check(game.read(102)->fields == Fields{663, 2008, 0xaabbcc0000000002ULL},
          "new affinity must preserve slot reserved bytes");
    auto counts = affinity_counts(game.state, {254, 663, 769, 987, 2008}, {});
    check(counts[663] == 3 && counts[987] == 0,
          "capacity must count current additions and ignore old-source-only affinity");
    counts = affinity_counts(game.state, {254, 663, 769, 987, 2008}, {{254, 663}});
    check(counts[663] == 2, "oath/spouse exemptions must not consume affinity capacity");

    auto repeated = make_add_plan(game.state, {{663, 2008}, {2008, 663}});
    check(repeated && repeated->changes.empty() && repeated->pair_count == 1,
          "repeated addition must not duplicate or rebuild");
    const auto writes = game.writes, sorts = game.sorts;
    check(game.execute_plan(*repeated) == Result::Success && game.writes == writes && game.sorts == sorts,
          "existing affinity must cause no writes or index rebuild");
    const auto deletion = make_plan(game.state, {{663, 769}});
    check(deletion && game.execute_plan(*deletion) == Result::Success, "overlap deletion failed");
    const auto second = make_add_plan(game.state, {{769, 2008}});
    check(second && game.execute_plan(*second) == Result::Success, "second overlapping addition failed");
    counts = affinity_counts(game.state, {254, 663, 769, 987, 2008}, {});
    check(counts[663] == 2 && counts[769] == 1 && counts[987] == 0,
          "deleted current affinity must not return; old source must not be imported");
    check(game.state.source == before.source && game.read(100)->fields == before.runtime[0].fields,
          "repeated edit must preserve Gao-Zhang and source");
    for (int i = 0; i < 20; ++i) {
        const auto del = make_plan(game.state, {{663, 2008}});
        check(del && game.execute_plan(*del) == Result::Success, "repeated deletion failed");
        const auto add = make_add_plan(game.state, {{663, 2008}});
        check(add && game.execute_plan(*add) == Result::Success, "repeated addition failed");
        check(game.state.source == before.source, "repeated edits changed source");
    }

    game = FakeGame{before};
    check(game.execute_plan(*plan) == Result::Success &&
          game.execute_plan(reversed(*plan)) == Result::Success, "explicit addition undo failed");
    check_state(game.state, before, "addition undo must restore complete snapshot");
    const auto batch = make_add_plan(before, {{663, 2008}, {769, 2008}, {60, 61}});
    check(batch && batch->changes.size() == 3, "batch must add two and convert one hatred");
    for (int failed = 1; failed <= 3; ++failed) {
        game = FakeGame{before}; game.fail_write = failed; game.partial_write = true;
        check(game.execute_plan(*batch) == Result::RolledBack, "partial addition must roll back");
        check_state(game.state, before, "batch rollback changed unrelated/source relations");
    }
    game = FakeGame{before}; game.fail_sort = 1;
    check(game.execute_plan(*plan) == Result::RolledBack, "addition index failure must roll back");
    check_state(game.state, before, "addition sort rollback failed");
    game = FakeGame{before}; game.fail_snapshot = 2;
    check(game.execute_plan(*plan) == Result::RolledBack, "addition readback failure must roll back");
    check_state(game.state, before, "addition readback rollback failed");
    game = FakeGame{before}; game.state.source[0].fields[2] = 1;
    check(game.execute_plan(*plan) == Result::Stale && !game.writes,
          "changed source observer must cancel without writes");
    game = FakeGame{before}; game.fail_write = 1; game.reuse_object = true;
    check(game.execute_plan(*plan) == Result::RestoreFailed,
          "reused empty slot must not be blindly restored");

    const auto conflict = make_plan(before, {{40, 41}, {60, 61}}, true);
    check(conflict && conflict->changes.size() == 2, "oath cleanup must include current hatred and affinity");
    game = FakeGame{before};
    check(game.execute_plan(*conflict) == Result::Success && game.state.source == before.source,
          "oath cleanup must not rebuild or change source");
    check_state(game.state, conflict->after, "oath cleanup touched unrelated current relationships");

    auto full = before;
    full.runtime.erase(full.runtime.begin() + 2, full.runtime.begin() + 4);
    full.source.push_back({202, {0, 0, 0}});
    check(!make_add_plan(full, {{663, 2008}}), "free source slot must not be used when current pool is full");
    const auto convert = make_add_plan(full, {{61, 60}});
    check(convert && convert->changes.size() == 1 && convert->changes[0].after.fields[0] == 61,
          "hatred conversion needs no empty slot and preserves caller's ID order, not address order");
    auto mixed = before;
    mixed.runtime.push_back({106, {254, 663, 1}});
    check(!make_add_plan(mixed, {{254, 663}}), "ambiguous hatred/affinity pair must be rejected");
    auto duplicate = before;
    duplicate.runtime.push_back({106, {663, 254, 0x102}});
    counts = affinity_counts(duplicate, {254, 663, 769}, {});
    check(counts[663] == 2, "flagged duplicate current pair must count once for capacity");
    check(!make_add_plan(before, {}) && !make_add_plan(before, {{663, 663}}),
          "empty or self additions must be rejected");
}
void run_suppressed_tests() {
    // 关羽—岳飞/秦琼记录尚在当前表，但屏蔽位为1；游戏不显示，也不应占格。
    const Snapshot before{
        {{100, {147, 2016, 0xaabbcc0000000302ULL}}, {101, {147, 2072, 0x102}},
         {102, {147, 952, 2}}, {103, {254, 663, 2}}},
        {{200, {147, 2016, 2}}, {201, {147, 2072, 2}}}};
    const std::set<std::uintptr_t> officers{147, 2016, 2072, 952, 254, 663};
    const std::set<Pair> exempt{{147, 952}};
    auto counts = affinity_counts(before, officers, exempt);
    check(counts[147] == 0 && counts[2016] == 0 && counts[2072] == 0,
          "suppressed affinity must not consume capacity; oath still exempt");
    for (unsigned flags = 0; flags <= 255; ++flags) {
        check(fixed_relation_active(2, flags) == ((flags & 1) == 0),
              "only bit0 suppresses ordinary affinity");
    }
    check(!fixed_relation_active(0, 0) && !fixed_relation_active(3, 0), "unknown types excluded");
    check(!make_plan(before, {{147, 2016}}), "stale removal of a now-suppressed pair must be rejected");
    check(make_plan(before, {{147, 2016}}, true).has_value(), "oath cleanup can remove suppressed residue");

    // 表没有空槽也能恢复原对象；只改目标屏蔽位，不改旧表、其它标志或关系。
    const auto plan = make_add_plan(before, {{147, 2016}, {147, 2072}});
    check(plan && plan->changes.size() == 2 && plan->after.runtime.size() == before.runtime.size(),
          "restore both existing records without allocating duplicate slots");
    FakeGame game{before};
    check(game.execute_plan(*plan) == Result::Success, "reactivation transaction failed");
    check(game.read(100)->fields == Fields{147, 2016, 0xaabbcc0000000202ULL} &&
          game.read(101)->fields == Fields{147, 2072, 2}, "reactivation must clear only suppression bit");
    check(game.read(102) == before.runtime[2] && game.read(103) == before.runtime[3] &&
          game.state.source == before.source, "reactivation changed unrelated or source data");
    counts = affinity_counts(game.state, officers, exempt);
    check(counts[147] == 2 && counts[2016] == 1 && counts[2072] == 1,
          "restored pairs count for capacity in the final plan");
    auto repeat = make_add_plan(game.state, {{147, 2016}, {147, 2072}});
    check(repeat && repeat->changes.empty(), "restoring twice must be idempotent");
    check(game.execute_plan(reversed(*plan)) == Result::Success, "reactivation undo failed");
    check_state(game.state, before, "undo must restore original suppression flags");

    for (const int failure : {1, 2}) {
        game = FakeGame{before}; game.fail_write = failure;
        check(game.execute_plan(*plan) == Result::RolledBack, "reactivation failure must roll back");
        check_state(game.state, before, "failed reactivation altered other pairs or flags");
    }
    game = FakeGame{before}; game.fail_sort = 1;
    check(game.execute_plan(*plan) == Result::RolledBack, "reactivation index failure must roll back");
    check_state(game.state, before, "index failure lost flags");
    game = FakeGame{before}; game.fail_snapshot = 2;
    check(game.execute_plan(*plan) == Result::RolledBack, "reactivation readback failure must roll back");
    check_state(game.state, before, "readback failure lost flags");
    game = FakeGame{before}; game.state.runtime[0].fields[2] &= ~std::uint64_t{0x100};
    check(game.execute_plan(*plan) == Result::Stale && game.writes == 0,
          "concurrent change of suppression state must cause zero writes");
    auto shared = before; shared.source.push_back(shared.runtime[0]);
    check(!make_add_plan(shared, {{147, 2016}}), "restoration must never write source through aliases");

    auto mixed = before; mixed.runtime.push_back({104, {0, 0, 0}});
    const auto combined = make_add_plan(mixed, {{147, 2016}, {147, 2072}, {147, 663}});
    check(combined && combined->changes.size() == 3, "mixed restoration and new pair batch");
    counts = affinity_counts(combined->after, officers, exempt);
    check(counts[147] == 3, "capacity validation must include both reactivated and new pairs");
}
} // namespace

int main() {
    try {
        run_tests();
        run_add_tests();
        run_suppressed_tests();
        std::cout << "PASS current-only affinity add/remove/oath cleanup: overlap, capacity, source isolation, flags, stale data, partial writes and rollback\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "FAIL " << error.what() << '\n';
        return 1;
    }
}
