#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

namespace bazhen::affinity_removal {

using Pair = std::pair<std::uintptr_t, std::uintptr_t>;
using Fields = std::array<std::uint64_t, 3>;

// v1.1.0宿命查询会跳过+0x19的bit0置位记录；保留记录不等于当前有效。
constexpr bool fixed_relation_active(unsigned type, unsigned flags) {
    return (type == 1 || type == 2) && (flags & 1U) == 0;
}

struct Record {
    std::uintptr_t object{};
    // +08/+10为双方指针；+18为类型字节，+19为标志，其余为保留字节。
    Fields fields{};
    bool operator==(const Record&) const = default;
    unsigned type() const { return fields[2] & 0xff; }
    bool active() const { return fixed_relation_active(type(), (fields[2] >> 8) & 0xff); }
    Pair pair() const { return std::minmax(fields[0], fields[1]); }
    Record cleared() const {
        Record result = *this;
        result.fields[0] = result.fields[1] = 0;
        result.fields[2] &= ~std::uint64_t{0xffff};
        return result;
    }
};

struct Snapshot {
    std::vector<Record> runtime;
    std::vector<Record> source;
    bool operator==(const Snapshot&) const = default;
};

// 指针表会在删除后重新排序，按对象地址比较可验证全部内容而不依赖槽位。
inline bool canonicalize(Snapshot& snapshot) {
    std::map<std::uintptr_t, Fields> objects;
    for (auto* table : {&snapshot.runtime, &snapshot.source}) {
        std::sort(table->begin(), table->end(), [](const auto& a, const auto& b) {
            return a.object < b.object;
        });
        std::uintptr_t previous{};
        for (const auto& record : *table) {
            if (!record.object || record.object == previous || record.type() > 2 ||
                (record.type() == 0 ? (record.fields[0] || record.fields[1])
                                    : (!record.fields[0] || !record.fields[1] ||
                                       record.fields[0] == record.fields[1]))) return false;
            previous = record.object;
            const auto [at, inserted] = objects.emplace(record.object, record.fields);
            if (!inserted && at->second != record.fields) return false;
        }
    }
    return true;
}

struct Change { Record before, after; };
struct Plan {
    Snapshot before, after;
    std::vector<Change> changes;
    std::size_t pair_count{};
};

// 旧表仅作只读观察，不能经由共享对象间接写入旧表。
inline bool runtime_writable(const Snapshot& snapshot, std::uintptr_t object) {
    return std::none_of(snapshot.source.begin(), snapshot.source.end(),
        [&](const auto& record) { return record.object == object; });
}

// 存在性及修改目标均以当前表为准；include_hatred只用于金兰冲突清理。
inline std::optional<Plan> make_plan(Snapshot snapshot, const std::set<Pair>& requested,
                                     bool include_hatred = false) {
    if (requested.empty() || !canonicalize(snapshot)) return std::nullopt;
    for (const auto& [left, right] : requested) {
        if (!left || left >= right) return std::nullopt;
    }
    std::set<Pair> found;
    for (const auto& record : snapshot.runtime) {
        if ((record.type() == 2 || (include_hatred && record.type() == 1)) &&
            (include_hatred || record.active()) &&
            requested.contains(record.pair())) found.insert(record.pair());
    }
    if (found != requested) return std::nullopt;

    Plan plan{snapshot, snapshot, {}, requested.size()};
    for (auto& record : plan.after.runtime) {
        if (!(record.type() == 2 || (include_hatred && record.type() == 1)) ||
            !requested.contains(record.pair())) continue;
        if (!runtime_writable(snapshot, record.object)) return std::nullopt;
        const auto cleared = record.cleared();
        plan.changes.push_back({record, cleared});
        record = cleared;
    }
    return plan;
}

// 输入双方已按武将ID排序；恢复被屏蔽的相生原记录，不另占空槽或重建旧表。
inline std::optional<Plan> make_add_plan(Snapshot snapshot, const std::vector<Pair>& requested) {
    if (requested.empty() || !canonicalize(snapshot)) return std::nullopt;
    Plan plan{snapshot, snapshot, {}, 0};
    std::set<Pair> processed;
    for (const auto& [left, right] : requested) {
        if (!left || !right || left == right) return std::nullopt;
        const Pair key = std::minmax(left, right);
        if (!processed.insert(key).second) continue;
        ++plan.pair_count;
        bool affinity = false, hatred = false;
        for (const auto& record : plan.after.runtime) {
            if (!record.type() || record.pair() != key) continue;
            affinity |= record.type() == 2;
            hatred |= record.type() == 1;
        }
        if (affinity && hatred) return std::nullopt; // 矛盾数据，不擅自覆盖。
        if (affinity) {
            for (auto& record : plan.after.runtime) {
                if (record.type() != 2 || record.pair() != key || record.active()) continue;
                if (!runtime_writable(snapshot, record.object)) return std::nullopt;
                auto next = record;
                next.fields[2] &= ~std::uint64_t{0x100}; // 只清除屏蔽位，保留其它标志。
                plan.changes.push_back({record, next});
                record = next;
            }
            continue;
        }
        if (hatred) {
            for (auto& record : plan.after.runtime) {
                if (record.type() != 1 || record.pair() != key) continue;
                if (!runtime_writable(snapshot, record.object)) return std::nullopt;
                auto next = record.cleared();
                next.fields[0] = left;
                next.fields[1] = right;
                next.fields[2] |= 2;
                plan.changes.push_back({record, next});
                record = next;
            }
        } else {
            const auto slot = std::find_if(plan.after.runtime.begin(), plan.after.runtime.end(),
                [&](const auto& record) { return !record.type() && runtime_writable(snapshot, record.object); });
            if (slot == plan.after.runtime.end()) return std::nullopt;
            auto next = slot->cleared();
            next.fields[0] = left;
            next.fields[1] = right;
            next.fields[2] |= 2;
            plan.changes.push_back({*slot, next});
            *slot = next;
        }
    }
    return plan;
}

// 按当前表的不同相生对象计数；金兰/配偶及不在展示范围内者沿用原有豁免规则。
inline std::map<std::uintptr_t, int> affinity_counts(
    const Snapshot& snapshot, const std::set<std::uintptr_t>& officers,
    const std::set<Pair>& exempt) {
    std::map<std::uintptr_t, int> counts;
    std::set<Pair> seen;
    for (const auto& record : snapshot.runtime) {
        if (record.type() != 2 || !record.active() || !officers.contains(record.fields[0]) ||
            !officers.contains(record.fields[1]) || exempt.contains(record.pair()) ||
            !seen.insert(record.pair()).second) continue;
        ++counts[record.fields[0]];
        ++counts[record.fields[1]];
    }
    return counts;
}

inline Plan reversed(const Plan& plan) {
    Plan undo{plan.after, plan.before, {}, plan.pair_count};
    for (const auto& change : plan.changes) undo.changes.push_back({change.after, change.before});
    return undo;
}

enum class Result { Success, Stale, RolledBack, RestoreFailed };

// 注入读写与重排接口，使真实事务的失败/部分写入/回滚路径可以离线测试。
// read_record和write_record必须校验会话及vtable；reindex不得从旧源表重建。
template <class ReadSnapshot, class ReadRecord, class WriteRecord, class Reindex>
Result execute(const Plan& plan, ReadSnapshot read_snapshot, ReadRecord read_record,
               WriteRecord write_record, Reindex reindex) {
    const auto matches = [&](const Snapshot& expected) {
        auto actual = read_snapshot();
        return actual && canonicalize(*actual) && *actual == expected;
    };
    if (!matches(plan.before)) return Result::Stale;
    if (plan.changes.empty()) return Result::Success;

    std::size_t attempted = 0;
    const auto restore = [&]() {
        bool restored = true;
        for (std::size_t index = 0; index < attempted; ++index) {
            const auto& change = plan.changes[index];
            const auto current = read_record(change.before.object);
            if (!current) { restored = false; continue; }
            if (*current == change.before) continue;
            // 允许WriteProcessMemory的部分写入；若出现第三种数据，不能覆盖
            // 游戏刚刚复用此对象建立的新关系。
            bool ours = true;
            for (std::size_t field = 0; field < 3; ++field) {
                for (unsigned shift = 0; shift < 64; shift += 8) {
                    const auto value = (current->fields[field] >> shift) & 0xff;
                    ours &= value == ((change.before.fields[field] >> shift) & 0xff) ||
                            value == ((change.after.fields[field] >> shift) & 0xff);
                }
            }
            if (!ours || !write_record(*current, change.before)) restored = false;
        }
        if (attempted && !reindex()) restored = false;
        for (std::size_t index = 0; index < attempted; ++index) {
            const auto actual = read_record(plan.changes[index].before.object);
            if (!actual || *actual != plan.changes[index].before) restored = false;
        }
        if (!matches(plan.before)) restored = false;
        return restored ? Result::RolledBack : Result::RestoreFailed;
    };

    for (const auto& change : plan.changes) {
        const auto actual = read_record(change.before.object);
        if (!actual || *actual != change.before) {
            return attempted ? restore() : Result::Stale;
        }
        ++attempted; // 失败的写入也可能已写入一部分，必须纳入恢复。
        if (!write_record(change.before, change.after)) return restore();
    }
    if (!reindex() || !matches(plan.after)) return restore();
    return Result::Success;
}

} // namespace bazhen::affinity_removal
