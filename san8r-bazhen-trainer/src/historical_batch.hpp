#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <optional>
#include <vector>

namespace bazhen {

struct HistoricalBatch {
    std::vector<std::size_t> members;
    std::array<double, 4> totals{};
};

// 仅在本地挑选，不改变城市或武将状态。capacity已经扣除预留名额；
// benefit计算“原城市加入整批人”的收益，始终使用原最大人数N。
template <class Values, class Benefit>
HistoricalBatch select_historical_batch(
    const std::vector<std::size_t>& members,
    std::size_t capacity,
    std::optional<std::size_t> leader,
    const Values& values,
    const Benefit& benefit) {
    HistoricalBatch batch;
    const auto count = std::min(capacity, members.size());
    if (count < 2) {
        return batch;
    }
    const auto add = [&](std::size_t member) {
        batch.members.push_back(member);
        const auto attributes = values(member);
        for (std::size_t x = 0; x < batch.totals.size(); ++x) {
            batch.totals[x] += attributes[x];
        }
    };
    if (count == members.size()) {
        for (const auto member : members) {
            add(member);
        }
        return batch;
    }

    auto remaining = members;
    if (leader) {
        const auto found = std::find(remaining.begin(), remaining.end(), *leader);
        if (found != remaining.end()) {
            add(*found);
            remaining.erase(found);
        }
    }
    while (batch.members.size() < count) {
        auto best = remaining.begin();
        double best_gain = -1.0;
        for (auto candidate = remaining.begin(); candidate != remaining.end();
             ++candidate) {
            auto totals = batch.totals;
            const auto attributes = values(*candidate);
            for (std::size_t x = 0; x < totals.size(); ++x) {
                totals[x] += attributes[x];
            }
            // 已选批次的收益在本轮恒定，比较加入后的整批收益等价于比较
            // 每个候选的新增收益；每选一人后都用新的四维总和重算。
            const double gain = benefit(totals);
            if (gain > best_gain) {
                best = candidate;
                best_gain = gain;
            }
        }
        add(*best);
        remaining.erase(best);
    }
    return batch;
}

}  // namespace bazhen
