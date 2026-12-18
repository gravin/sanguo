#pragma once

#include "game_memory.hpp"
#include "oath_selection.hpp"

#include <cstdint>
#include <array>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace bazhen {

// App 只负责“界面状态和用户操作编排”，不直接读写游戏内存。
// 真正的 Attach、扫描、校验、写入和回滚都封装在 GameMemory 中。这样分层后，
// 看界面代码时只需关心“按钮触发什么”，看内存代码时不用关心控件如何绘制。
class App {
public:
    // 构造函数设置启动提示；render() 每一帧由 WinMain 调用一次。
    App();
    void render();
    // 与绘制分离：只有常驻维护到期或修改后的数据待刷新时才工作。
    bool update(double now);
    [[nodiscard]] double next_update_time() const;

private:
    // 把底层操作统一转换为底栏的成功/错误状态。
    void set_status(OperationResult result);
    // 同时应用搜索框和阵营下拉框；true 表示该武将应出现在当前表格中。
    [[nodiscard]] bool matches_filter(const Officer& officer) const;
    void reset_affinity_add();
    void reset_oath_add();
    void render_oath_add_popup(bool open);
    void reset_spouse_add();
    void render_spouse_add_popup(bool open);
    OperationResult refresh_views(bool reread_officers = true);
    OperationResult after_edit(OperationResult result);

    // 与游戏进程交互的唯一入口。App 本身不保存 HANDLE 或裸内存地址。
    GameMemory memory_;
    bool data_refresh_pending_{};
    std::uint64_t views_revision_{};
    std::vector<OathGroup> snapshot_oath_groups_;
    std::vector<SpouseGroup> snapshot_spouse_groups_;
    std::vector<AffinityGroup> snapshot_affinity_groups_;
    std::unordered_map<std::uint16_t, std::size_t> snapshot_affinity_counts_;
    std::unordered_set<std::uint32_t> snapshot_affinity_pairs_;

    struct RowsKey {
        std::uint64_t revision{};
        int view{};
        std::string filter, faction;
        std::unordered_set<std::uint16_t> cities, selected;
        bool operator==(const RowsKey&) const = default;
    };
    struct AffinityRows {
        const Officer* primary{};
        std::vector<const Officer*> related;
    };
    struct RelationCircleRow {
        const Officer* officer{};
        const RelationCircleMember* member{};
    };
    struct RelationCircleRows {
        bool historical_only{}, unassigned{};
        std::vector<RelationCircleRow> members;
    };
    std::optional<RowsKey> circle_cache_key_, rows_cache_key_;
    std::vector<const Officer*> cached_rows_;
    struct SpecialGroupRows {
        bool spouse{};
        std::vector<const Officer*> members;
    };
    std::vector<SpecialGroupRows> cached_grouped_rows_;
    std::vector<AffinityRows> cached_affinity_rows_;
    std::vector<RelationCircleRows> cached_circle_rows_;
    bool rows_need_sort_{true};

    struct GovernorRowsKey {
        std::uint64_t revision{};
        std::uint16_t city{};
        std::string filter;
        std::unordered_set<std::uint16_t> cities;
        std::array<int, 5> weights{};
        bool operator==(const GovernorRowsKey&) const = default;
    };
    std::optional<GovernorRowsKey> governor_rows_key_;
    std::vector<const Officer*> cached_governor_rows_;
    bool governor_rows_need_sort_{true};
    // 武将列表/金兰页按武将 ID 保存勾选。unordered_set 查找接近
    // O(1)，且自动去重。
    std::unordered_set<std::uint16_t> selected_;
    // Dear ImGui::InputText 需要可修改的定长 char 缓冲；内容采用 UTF-8。
    char filter_[128]{};
    // 空字符串表示“全部阵营”，其他值必须与 Officer::faction 完全相等。
    std::string faction_filter_;
    // 武将列表的城市多选筛选；候选城市与人员管理页使用同一份城市快照。
    std::unordered_set<std::uint16_t> officer_city_filter_selected_;

    // 七个主页面互斥：普通武将列表、金兰管理、相生管理、父子管理、关系圈、太守管理、人员管理。
    bool oath_view_{};
    std::vector<OathGroup> oath_groups_;
    bool affinity_view_{};
    bool parent_view_{};
    std::vector<AffinityGroup> parent_groups_;
    std::vector<AffinityGroup> affinity_groups_;
    bool relation_circle_view_{};
    std::vector<RelationCircle> relation_circles_;
    bool governor_management_view_{};
    bool city_management_view_{};
    // 普通武将列表点击“关系”数量时，用完整关系快照显示关系类型和对方武将。
    std::uint16_t relation_list_officer_id_{};
    // 相生和父子页选择的是“关系对”而非单个武将，因此使用压缩后的 32 位 pair key。
    std::unordered_set<std::uint32_t> selected_pairs_;

    // 新建相生圈先单选主武将；已有圈的添加入口直接进入相生武将多选。
    // 弹窗的临时状态在关闭/取消时全部清空，
    // 防止下一次打开时沿用上一次的候选人、搜索条件或交叉相生选项。
    bool affinity_add_new_circle_{};
    bool affinity_add_selecting_primary_{};
    std::optional<std::uint16_t> affinity_add_primary_id_;
    std::unordered_set<std::uint16_t> affinity_add_candidates_;
    std::unordered_set<std::uint16_t> affinity_add_selected_;
    char affinity_add_filter_[128]{};
    std::string affinity_add_faction_;
    bool affinity_add_cross_{};

    // 添加金兰圈没有主武将，整组联动勾选，草稿独立于主列表的批量删除选择。
    OathSelection oath_add_selection_;
    char oath_add_filter_[128]{};
    std::string oath_add_faction_;

    std::optional<std::uint16_t> spouse_add_primary_id_;
    std::unordered_set<std::uint16_t> spouse_add_candidates_, spouse_add_selected_;
    std::size_t spouse_add_slots_{};
    std::uint64_t spouse_add_revision_{};
    char spouse_add_filter_[128]{};
    std::string spouse_add_faction_;

    // “管理人员”主视图持有一份进入页面时的城市快照。selection 只保存城市
    // ID，因此即使 std::vector 因刷新重新分配内存，也不会留下悬空指针。
    // 资源重分配和现任太守保留均默认开启，两者都只影响本次管理。
    std::vector<CityInfo> city_management_cities_;
    std::unordered_set<std::uint16_t> city_management_selected_;
    // “管理太守”独立保存单选城市、单选武将、城市分页和武将筛选状态；太守
    // 权重则与人员管理共用 city_management_config_，两个页面修改后立即同步。
    std::uint16_t governor_management_city_id_{};
    std::uint16_t governor_management_officer_id_{};
    std::size_t governor_management_city_page_{};
    char governor_management_filter_[128]{};
    std::unordered_set<std::uint16_t> governor_management_city_filter_selected_;
    // 管理人员城市表点击城市名或人数后，保存要查看人员明细的城市 ID。
    std::uint16_t city_officer_list_city_id_{};
    // 城市人员表里的关系弹窗单独保存武将 ID，避免与主列表弹窗互相清零。
    std::uint16_t city_relation_list_officer_id_{};
    bool city_management_resources_{true};
    bool city_management_preserve_governors_{true};
    CityManagementConfig city_management_config_;
    // 仅缓存当前剧本存在的关系。保存时合并磁盘文件中其他剧本的记录。
    AllocationExclusions allocation_exclusions_;
    std::string allocation_settings_error_;
    void filter_allocation_exclusions();

    // 常驻功能不是给内存“冻结值”，而是每隔 0.25 秒安全检查并按需补写。
    bool unlimited_talk_{};
    bool unlimited_action_points_{};
    double next_maintenance_time_{};

    // 底栏状态：ok 决定颜色，status 保存给用户看的详细结果。
    bool status_ok_{true};
    std::string status_;
};

} // namespace bazhen
