#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bazhen {

// 只管理弹窗草稿，不修改游戏。原圈用完整快照，搜索/阵营筛选不改变联动单位。
class OathSelection {
public:
    static constexpr std::size_t kMaximum = 4;
    enum class Block { None, Capacity, DifferentGroups };

    void reset(const std::vector<std::vector<std::uint16_t>>& groups = {}) {
        groups_ = groups;
        group_by_id_.clear();
        selected_.clear();
        for (std::size_t index = 0; index < groups_.size(); ++index) {
            for (const auto id : groups_[index]) {
                group_by_id_.emplace(id, index);
            }
        }
    }

    [[nodiscard]] const std::unordered_set<std::uint16_t>& selected() const {
        return selected_;
    }

    [[nodiscard]] std::size_t group_size(std::uint16_t id) const {
        const auto found = group_by_id_.find(id);
        return found == group_by_id_.end() ? 0 : groups_[found->second].size();
    }

    [[nodiscard]] Block blocked(std::uint16_t id) const {
        auto proposed = selected_;
        for (const auto member : unit(id)) {
            proposed.insert(member);
        }
        if (proposed.size() > kMaximum) {
            return Block::Capacity;
        }
        // 与GameMemory::set_oath的既有安全限制一致，不合并两个原金兰圈。
        std::unordered_set<std::size_t> existing_groups;
        for (const auto member : proposed) {
            const auto found = group_by_id_.find(member);
            if (found != group_by_id_.end()) {
                existing_groups.insert(found->second);
            }
        }
        return existing_groups.size() > 1 ? Block::DifferentGroups : Block::None;
    }

    bool set_selected(std::uint16_t id, bool checked) {
        if (checked && blocked(id) != Block::None) {
            return false;
        }
        for (const auto member : unit(id)) {
            if (checked) {
                selected_.insert(member);
            } else {
                selected_.erase(member);
            }
        }
        return true;
    }

    void clear() { selected_.clear(); }

private:
    [[nodiscard]] std::vector<std::uint16_t> unit(std::uint16_t id) const {
        const auto found = group_by_id_.find(id);
        return found == group_by_id_.end() ? std::vector<std::uint16_t>{id}
                                          : groups_[found->second];
    }

    std::vector<std::vector<std::uint16_t>> groups_;
    std::unordered_map<std::uint16_t, std::size_t> group_by_id_;
    std::unordered_set<std::uint16_t> selected_;
};

} // namespace bazhen
