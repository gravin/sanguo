#include "app.hpp"
#include "ui_config.hpp"
#include "demand_render.hpp"
#include "ability_value.hpp"
#include "allocation_relations.hpp"
#include "allocation_settings.hpp"

#include <imgui.h>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <set>
#include <cstdio>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

// 本文件是 Dear ImGui 界面层。
//
// Dear ImGui 是“立即模式 GUI”：程序不会创建一个长期存在的 Button 对象，
// 而是在每一帧按顺序再次执行 ImGui::Button/Checkbox/Table 等函数。
// `if (ImGui::Button("刷新"))` 的意思就是：画出按钮，并且只在本帧被点击时
// 进入 if。所有需要跨帧保留的内容（选择、筛选、当前页面）都必须放在 App 成员中。
namespace bazhen {
namespace {

void render_city_troops(const CityInfo& city) {
    ImGui::Text("%u", static_cast<unsigned>(city.troops));
    if (city.bandit_troops == 0) return;
    const bool shortage = city.troops < city.bandit_troops;
    ImGui::TextColored(shortage ? ImVec4(0.82F, 0.12F, 0.10F, 1.0F)
                               : ImVec4(0.70F, 0.45F, 0.08F, 1.0F),
                       "%s %u", city.bandit_leader_name.c_str(),
                       static_cast<unsigned>(city.bandit_troops));
    if (ImGui::BeginItemTooltip()) {
        ImGui::Text("剿匪对象：%s", city.bandit_leader_name.c_str());
        ImGui::Text("贼兵：%u；目标预留：%u", static_cast<unsigned>(city.bandit_troops),
                    static_cast<unsigned>(city.bandit_troops));
        ImGui::TextUnformatted("资源分配先留同等剿匪兵力，余兵再分给前线和支援。");
        ImGui::TextUnformatted("总兵不足时按各城贼兵比例分配；红色表示当前驻军不足。");
        ImGui::EndTooltip();
    }
}

void render_city_type(const CityInfo& city) {
    if (city.type == CityType::Frontline) {
        ImGui::TextColored(ImVec4(0.72F, 0.18F, 0.14F, 1.0F), "前线");
    } else if (city.type == CityType::NearFrontline) {
        ImGui::TextColored(ImVec4(0.70F, 0.45F, 0.08F, 1.0F), "支援城市");
    } else {
        ImGui::TextDisabled("后方");
    }
    if ((city.ruler_dispatch_frontline || city.bandit_support) && ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted(city.ruler_dispatch_frontline
            ? "君主已解锁派遣精兵（势），所在城按前线参与人员和资源分配。"
            : "该后方城有贼兵，按支援城市分配武将和资源。");
        ImGui::EndTooltip();
    }
}

void render_wartime_tactician(const CityInfo& city) {
    ImGui::TextUnformatted(city.wartime_tactician_name.empty()
                              ? "—" : city.wartime_tactician_name.c_str());
    if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted("智能分配记录的战时备选，出阵时自行选择；不代表游戏任职。");
        ImGui::TextUnformatted("可与现任军师为同一人；重新连接清空，调动或任职变化后失效。");
        ImGui::EndTooltip();
    }
}

// ImGui 排序回调给的是用户自定义列 ID，而不是固定的屏幕列号。
// 使用枚举让 compare_officers 能明确知道用户点击的是哪一种属性。
enum ColumnId : ImGuiID {
    kColumnSelect = 0,
    kColumnName,
    kColumnGovernorScore,
    kColumnHistoricalFaction,
    kColumnFaction,
    kColumnCity,
    kColumnIdentity,
    kColumnCompatibility,
    kColumnRelations,
    kColumnTalent,
    kColumnRelationType,
    kColumnRelationshipValue,
    kColumnLeadership,
    kColumnMartial,
    kColumnIntelligence,
    kColumnPolitics,
    kColumnLoyalty,
    kColumnAffinitySlots,
    kColumnCharisma,
    kColumnOathGroupSize,
};

const char* relation_type_label(OfficerRelationType type) {
    switch (type) {
        case OfficerRelationType::Oath:
            return "金兰";
        case OfficerRelationType::Affinity:
            return "相生";
        case OfficerRelationType::FatherChild:
            return "父子";
        case OfficerRelationType::MotherChild:
            return "母子";
        case OfficerRelationType::Spouse:
            return "配偶";
    }
    return "未知";
}

const char* relation_circle_type_label(RelationCircleMemberType type) {
    switch (type) {
        case RelationCircleMemberType::Oath:
            return "金兰";
        case RelationCircleMemberType::FatherChild:
            return "父子";
        case RelationCircleMemberType::MotherChild:
            return "母子";
        case RelationCircleMemberType::Spouse:
            return "配偶";
        case RelationCircleMemberType::Affinity:
            return "相生";
        case RelationCircleMemberType::Teammate:
            return "战友";
        case RelationCircleMemberType::Unassigned:
            return "-";
    }
    return "未知";
}

int relation_circle_type_rank(RelationCircleMemberType type) {
    switch (type) {
        case RelationCircleMemberType::Oath:
            return 6;
        case RelationCircleMemberType::FatherChild:
            return 5;
        case RelationCircleMemberType::MotherChild:
            return 4;
        case RelationCircleMemberType::Spouse:
            return 3;
        case RelationCircleMemberType::Affinity:
            return 2;
        case RelationCircleMemberType::Teammate:
            return 1;
        case RelationCircleMemberType::Unassigned:
            return 0;
    }
    return 0;
}

const char* talent_name(std::uint16_t id) {
    // 奇才定义对象只保存编号，界面在这里统一转换为游戏中的名称。1～70
    // 为本体及威力加强版目录，201～202 为追加奇才。
    switch (id) {
        case 1: return "大德";
        case 2: return "义心";
        case 3: return "万人敌";
        case 4: return "一身是胆";
        case 5: return "锦马超";
        case 6: return "老当益壮";
        case 7: return "卧龙";
        case 8: return "凤雏";
        case 9: return "麒麟儿";
        case 10: return "超世之杰";
        case 11: return "王佐";
        case 12: return "不屈不挠";
        case 13: return "狼顾";
        case 14: return "兵贵神速";
        case 15: return "辽来辽来";
        case 16: return "金刚不坏";
        case 17: return "伪书心攻";
        case 18: return "山道强袭";
        case 19: return "江东猛虎";
        case 20: return "小霸王";
        case 21: return "用才";
        case 22: return "火神";
        case 23: return "冷炎";
        case 24: return "刮目";
        case 25: return "铃甘宁";
        case 26: return "深谋远虑";
        case 27: return "天下无双";
        case 28: return "闭月羞花";
        case 29: return "名家威光";
        case 30: return "恶逆无道";
        case 31: return "求心";
        case 32: return "黄天";
        case 33: return "战场之花";
        case 34: return "护卫";
        case 35: return "奇兵";
        case 36: return "看破";
        case 37: return "军纪";
        case 38: return "冷静";
        case 39: return "机略";
        case 40: return "阵法";
        case 41: return "诡计";
        case 42: return "猛攻";
        case 43: return "坚守";
        case 44: return "不屈";
        case 45: return "山战";
        case 46: return "森战";
        case 47: return "刚枪";
        case 48: return "操骑统制";
        case 49: return "北方马术";
        case 50: return "疾走弓";
        case 51: return "水神";
        case 52: return "象调教";
        case 53: return "才媛";
        case 54: return "教化";
        case 55: return "虎狼之心";
        case 56: return "富家";
        case 57: return "能吏";
        case 58: return "勤勉";
        case 59: return "诗才";
        case 60: return "游心";
        case 61: return "倾城";
        case 62: return "直情";
        case 63: return "慢心";
        case 64: return "反感";
        case 65: return "臆病";
        case 66: return "狼狈";
        case 67: return "短气";
        case 68: return "任性";
        case 69: return "病弱";
        case 70: return "傲慢";
        case 201: return "怪物";
        case 202: return "残兵谍报";
        default: return nullptr;
    }
}

std::string officer_talent_label(const Officer& officer) {
    std::string result;
    const auto append_talent = [&](std::uint16_t id) {
        if (id == 0) {
            return;
        }
        if (!result.empty()) {
            result += "、";
        }
        if (const char* name = talent_name(id)) {
            result += name;
        } else {
            result += "奇才#" + std::to_string(id);
        }
    };
    // 两个槽位按游戏内原顺序直接显示。
    append_talent(officer.primary_talent_id);
    append_talent(officer.secondary_talent_id);
    return result;
}

std::string ascii_lower(std::string_view value) {
    // 搜索不区分英文字母大小写；中文 UTF-8 字节不经过 tolower 改写，仍可匹配。
    // 参数用 string_view 避免调用处为了只读而额外复制，返回 string 供后续 find。
    std::string result(value);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return result;
}

AffinityPair relation_pair_from_key(std::uint32_t key) {
    // 与 relation_pair_key 相反：右移取高 16 位，按位与 0xFFFF 取低 16 位。
    return {static_cast<std::uint16_t>(key >> 16), static_cast<std::uint16_t>(key & 0xFFFF)};
}

int compare_officers(const Officer& left, const Officer& right, ImGuiID column) {
    // 约定：负数=left 较小，0=相等，正数=left 较大。排序方向由调用处决定，
    // 因而同一比较函数可支持升序、降序及多列排序。
    switch (column) {
        case kColumnName:
            return left.name.compare(right.name);
        case kColumnHistoricalFaction:
            return left.historical_faction.compare(right.historical_faction);
        case kColumnFaction:
            return left.faction.compare(right.faction);
        case kColumnCity:
            return left.city.compare(right.city);
        case kColumnIdentity: {
            const auto identity_rank = [](std::uint8_t status) {
                if (status >= 1 && status <= 3) {
                    return 0;
                }
                if (status >= 4 && status <= 6) {
                    return 1;
                }
                return 2;
            };
            return identity_rank(left.status) - identity_rank(right.status);
        }
        case kColumnCompatibility:
        return static_cast<int>(left.compatibility) - static_cast<int>(right.compatibility);
        case kColumnRelations:
        return static_cast<int>(left.relation_count) - static_cast<int>(right.relation_count);
        case kColumnAffinitySlots:
        return static_cast<int>(left.affinity_count) - static_cast<int>(right.affinity_count);
        case kColumnLeadership:
            return static_cast<int>(left.leadership) - static_cast<int>(right.leadership);
        case kColumnMartial:
            return static_cast<int>(left.martial) - static_cast<int>(right.martial);
        case kColumnIntelligence:
            return static_cast<int>(left.intelligence) - static_cast<int>(right.intelligence);
        case kColumnPolitics:
            return static_cast<int>(left.politics) - static_cast<int>(right.politics);
        case kColumnCharisma:
            return static_cast<int>(left.charisma) - static_cast<int>(right.charisma);
        case kColumnLoyalty:
            return static_cast<int>(left.loyalty) - static_cast<int>(right.loyalty);
        default:
            return static_cast<int>(left.id) - static_cast<int>(right.id);
    }
}

void help_marker(const char* text) {
    // 在上一控件右侧画灰色 (?)；鼠标悬停时显示自动换行的说明气泡。
    ImGui::SameLine();
    ImGui::TextDisabled("(?)");
    if (ImGui::BeginItemTooltip()) {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 28.0F);
        ImGui::TextUnformatted(text);
        ImGui::PopTextWrapPos();
        ImGui::EndTooltip();
    }
}

bool render_governor_weight_config(
    const char* table_id,
    CityManagementConfig& config) {
    const ImGuiTableFlags flags =
        ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
        ImGuiTableFlags_SizingStretchProp;
    ImGui::SeparatorText("太守评分权重");
    if (ImGui::BeginTable(table_id, 6, flags)) {
        ImGui::TableSetupColumn("城市类型", ImGuiTableColumnFlags_None, 1.0F);
        ImGui::TableSetupColumn("统率权重", ImGuiTableColumnFlags_None, 1.0F);
        ImGui::TableSetupColumn("武力权重", ImGuiTableColumnFlags_None, 1.0F);
        ImGui::TableSetupColumn("智力权重", ImGuiTableColumnFlags_None, 1.0F);
        ImGui::TableSetupColumn("政治权重", ImGuiTableColumnFlags_None, 1.0F);
        ImGui::TableSetupColumn("魅力权重", ImGuiTableColumnFlags_None, 1.0F);
        ImGui::TableHeadersRow();
        const auto row = [](const char* label, const char* id,
                            GovernorScoreWeights& weights) {
            ImGui::PushID(id);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(label);
            int* values[] = {&weights.leadership, &weights.martial,
                             &weights.intelligence, &weights.politics,
                             &weights.charisma};
            for (int column = 0; column < 5; ++column) {
                ImGui::TableSetColumnIndex(column + 1);
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGui::PushID(column);
                if (ImGui::InputInt("##value", values[column], 0, 0)) {
                    *values[column] = std::clamp(*values[column], 0, 10'000);
                }
                ImGui::PopID();
            }
            ImGui::PopID();
        };
        row("前线", "frontline_governor", config.frontline_governor);
        row("支援城市", "support_governor", config.support_governor);
        row("后方", "rear_governor", config.rear_governor);
        ImGui::EndTable();
    }
    const auto weight_sum = [](const GovernorScoreWeights& weights) {
        return weights.leadership + weights.martial + weights.intelligence +
               weights.politics + weights.charisma;
    };
    const bool valid = weight_sum(config.frontline_governor) > 0 &&
                       weight_sum(config.support_governor) > 0 &&
                       weight_sum(config.rear_governor) > 0;
    if (valid) {
        ImGui::TextDisabled(
            "每行只看五项之间的比例，计算时按该行合计自动归一化，无需凑成100。");
    } else {
        ImGui::TextColored(
            ImVec4(0.78F, 0.16F, 0.13F, 1.0F), "每类城市的五项权重不能全为0。");
    }
    return valid;
}

}  // namespace

App::App() : status_("请先进入剧本，然后点击 Attach。仅支持 SAN8RPK v1.1.0。") {}

void App::set_status(OperationResult result) {
    // std::move 把 result.message 的内存所有权转给 status_，避免再复制一遍字符串。
    status_ok_ = result.ok;
    status_ = std::move(result.message);
}

OperationResult App::refresh_views(bool reread_officers) {
    OperationResult result{true, "列表已刷新。"};
    if (reread_officers) {
        result = memory_.refresh_officers();
        if (!result.ok) return result;
    }
    // 只在Attach、显式刷新或写入之后调用。页面切换只用下面的本地快照。
    circle_cache_key_.reset();
    rows_cache_key_.reset();
    governor_rows_key_.reset();
    views_revision_ = memory_.snapshot_revision();
    result = memory_.read_player_cities(city_management_cities_);
    if (!result.ok) return result;
    result = memory_.read_oath_groups(snapshot_oath_groups_);
    if (!result.ok) return result;
    result = memory_.read_spouse_groups(snapshot_spouse_groups_);
    if (!result.ok) return result;
    result = memory_.read_affinity_groups(snapshot_affinity_groups_);
    if (!result.ok) return result;
    parent_groups_ = parent_child_groups(memory_.officers());
    snapshot_affinity_counts_.clear();
    snapshot_affinity_pairs_.clear();
    for (const auto& group : snapshot_affinity_groups_) {
        for (const auto id : group.related_ids) {
            if (snapshot_affinity_pairs_.insert(relation_pair_key(group.primary_id, id)).second) {
                ++snapshot_affinity_counts_[group.primary_id];
                ++snapshot_affinity_counts_[id];
            }
        }
    }
    // 每次连接和刷新都从磁盘读取，剧本中暂时不存在的关系只从界面副本中过滤。
    const auto loaded = load_allocation_settings(allocation_settings_path(), allocation_exclusions_);
    allocation_settings_error_ = loaded.message;
    filter_allocation_exclusions();
    oath_groups_ = snapshot_oath_groups_;
    affinity_groups_ = snapshot_affinity_groups_;
    std::unordered_set<std::uint16_t> live_cities;
    for (const auto& city : city_management_cities_) live_cities.insert(city.id);
    for (auto* selected : {&city_management_selected_, &officer_city_filter_selected_,
                           &governor_management_city_filter_selected_}) {
        std::erase_if(*selected, [&](auto id) { return !live_cities.contains(id); });
    }
    if (!live_cities.contains(governor_management_city_id_)) {
        governor_management_city_id_ = governor_management_officer_id_ = 0;
    }
    return {true, "武将、城市和关系列表已刷新。"};
}

void App::filter_allocation_exclusions() {
    auto& excluded = allocation_exclusions_;
    std::erase_if(excluded.affinity_pairs,
        [&](auto key) { return !snapshot_affinity_pairs_.contains(key); });
    std::erase_if(excluded.oath_members, [&](auto id) {
        const auto* officer = memory_.find_officer(id);
        return !officer || officer->oath_count == 0;
    });
    std::erase_if(excluded.parent_pairs, [&](auto key) {
        const auto pair = relation_pair_from_key(key);
        const auto* a = memory_.find_officer(pair.left_id);
        const auto* b = memory_.find_officer(pair.right_id);
        return !a || !b || (a->father_address != b->address && a->mother_address != b->address &&
                            b->father_address != a->address && b->mother_address != a->address);
    });
}

OperationResult App::after_edit(OperationResult result) {
    // 失败也可能包含部分写入；下一轮消息循环统一刷新，避免在表格绘制中
    // 主动刷新导致缓存的Officer指针失效。原有写入前校验和写后回读不变。
    data_refresh_pending_ = true;
    return result;
}

double App::next_update_time() const {
    if (data_refresh_pending_ || views_revision_ != memory_.snapshot_revision()) return 0.0;
    return unlimited_talk_ || unlimited_action_points_ ? next_maintenance_time_
                                                      : DemandRender::idle;
}

bool App::update(double now) {
    bool changed = false;
    if (data_refresh_pending_ || views_revision_ != memory_.snapshot_revision()) {
        const auto refreshed = refresh_views(data_refresh_pending_);
        data_refresh_pending_ = false;
        views_revision_ = memory_.snapshot_revision();
        if (!refreshed.ok) {
            set_status({false, status_ + " 列表刷新失败：" + refreshed.message});
        }
        changed = true;
    }
    if (!(unlimited_talk_ || unlimited_action_points_) || now < next_maintenance_time_) {
        return changed;
    }
    next_maintenance_time_ = now + 0.25;
    if (!memory_.attached()) {
        unlimited_talk_ = unlimited_action_points_ = false;
        set_status({false, "游戏连接已经失效；常驻功能已自动关闭。"});
        return true;
    }
    if (unlimited_talk_) {
        const auto result = memory_.clear_talked_flags();
        if (!result.ok) {
            unlimited_talk_ = false;
            set_status(result);
            changed = true;
        }
    }
    if (unlimited_action_points_) {
        const auto result = memory_.ensure_player_action_points(200);
        if (!result.ok) {
            unlimited_action_points_ = false;
            set_status(result);
            changed = true;
        }
    }
    return changed;
}

bool App::matches_filter(const Officer& officer) const {
    // 阵营、城市和关键字筛选是“且”的关系。
    if (!faction_filter_.empty() && officer.faction != faction_filter_) {
        return false;
    }
    // 城市下拉框只列出我方城市，所以只有明确选择当前势力时才参与过滤；
    // “全部阵营”、无所属和其他阵营都完全忽略它，避免把对方武将全部误滤掉。
    const Officer* player = memory_.player_officer();
    const bool city_filter_enabled = player && !player->faction.empty() &&
                                     faction_filter_ == player->faction;
    const bool all_cities_selected = std::all_of(
        city_management_cities_.begin(),
        city_management_cities_.end(),
        [&](const CityInfo& city) {
            return officer_city_filter_selected_.contains(city.id);
        });
    if (city_filter_enabled && !city_management_cities_.empty() && !all_cities_selected) {
        const bool selected_city = std::any_of(
            city_management_cities_.begin(),
            city_management_cities_.end(),
            [&](const CityInfo& city) {
                return officer_city_filter_selected_.contains(city.id) &&
                       officer.city == city.name;
            });
        if (!selected_city) {
            return false;
        }
    }
    if (filter_[0] == '\0') {
        return true;
    }
    const std::string needle = ascii_lower(filter_);
    return ascii_lower(officer.name).find(needle) != std::string::npos ||
           ascii_lower(officer.faction).find(needle) != std::string::npos ||
           std::to_string(officer.id).find(needle) != std::string::npos;
}

void App::reset_affinity_add() {
    affinity_add_new_circle_ = false;
    affinity_add_selecting_primary_ = false;
    affinity_add_primary_id_.reset();
    affinity_add_candidates_.clear();
    affinity_add_selected_.clear();
    affinity_add_filter_[0] = '\0';
    affinity_add_faction_.clear();
    affinity_add_cross_ = false;
}

void App::reset_oath_add() {
    oath_add_selection_.reset();
    oath_add_filter_[0] = '\0';
    oath_add_faction_.clear();
}

void App::render_oath_add_popup(bool open) {
    constexpr const char* title = "添加金兰圈##oath_add";
    if (open) {
        ImGui::OpenPopup(title);
    }
    ImGui::SetNextWindowSize(ImVec2(ui::scaled(820.0F), ui::scaled(570.0F)), ImGuiCond_Appearing);
    bool keep_open = true;
    if (ImGui::BeginPopupModal(title, &keep_open, ImGuiWindowFlags_NoSavedSettings)) {
        if (!memory_.attached()) {
            ImGui::TextUnformatted("游戏连接已失效，请关闭后重新连接。");
            if (ImGui::Button("关闭")) {
                reset_oath_add();
                ImGui::CloseCurrentPopup();
            }
        } else {
            ImGui::TextUnformatted("选择2～4名武将，不需要选择主武将。");
            ImGui::TextDisabled("勾选或取消已有金兰成员时，整圈联动；筛选隐藏的成员也计入人数。");
            help_marker("可新建金兰圈，或为一个已有金兰圈补人；沿用现有保存限制，不直接合并两个旧圈。"
                        "保存时仍检查配偶、仇敌等冲突，并校验游戏写入结果。");

            ImGui::SetNextItemWidth(ui::scaled(230.0F));
            ImGui::InputTextWithHint("##oath_add_filter", "搜索武将 / 阵营 / ID",
                oath_add_filter_, sizeof(oath_add_filter_));
            ImGui::SameLine();
            ImGui::TextUnformatted("阵营");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ui::scaled(180.0F));
            if (ImGui::BeginCombo("##oath_add_faction",
                    oath_add_faction_.empty() ? "全部阵营" : oath_add_faction_.c_str())) {
                if (ImGui::Selectable("全部阵营", oath_add_faction_.empty())) {
                    oath_add_faction_.clear();
                }
                std::vector<std::string> factions;
                for (const auto& officer : memory_.officers()) {
                    if (!officer.faction.empty()) {
                        factions.push_back(officer.faction);
                    }
                }
                std::sort(factions.begin(), factions.end());
                factions.erase(std::unique(factions.begin(), factions.end()), factions.end());
                for (const auto& faction : factions) {
                    if (ImGui::Selectable(faction.c_str(), oath_add_faction_ == faction)) {
                        oath_add_faction_ = faction;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("清空选择")) {
                oath_add_selection_.clear();
            }

            // 摘要不应用筛选，避免自动勾上的其他阵营成员被隐藏后用户看不到。
            std::vector<std::uint16_t> selected_ids(
                oath_add_selection_.selected().begin(), oath_add_selection_.selected().end());
            std::sort(selected_ids.begin(), selected_ids.end());
            std::string selected_names;
            bool selected_valid = true;
            for (const auto id : selected_ids) {
                const Officer* officer = memory_.find_officer(id);
                selected_valid = selected_valid && officer;
                if (!selected_names.empty()) {
                    selected_names += "、";
                }
                selected_names += officer ? officer->name : "已失效武将";
            }
            ImGui::TextWrapped("已选武将 %zu/4：%s", selected_ids.size(),
                selected_names.empty() ? "未选择" : selected_names.c_str());

            std::vector<const Officer*> candidates;
            const std::string needle = ascii_lower(oath_add_filter_);
            for (const auto& officer : memory_.officers()) {
                if (!oath_add_faction_.empty() && officer.faction != oath_add_faction_) {
                    continue;
                }
                if (!needle.empty() && ascii_lower(officer.name).find(needle) == std::string::npos &&
                    ascii_lower(officer.faction).find(needle) == std::string::npos &&
                    std::to_string(officer.id).find(needle) == std::string::npos) {
                    continue;
                }
                candidates.push_back(&officer);
            }
            const ImGuiTableFlags flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_Sortable |
                ImGuiTableFlags_SortMulti | ImGuiTableFlags_SizingStretchProp;
            const float height = std::max(ui::scaled(120.0F),
                ImGui::GetContentRegionAvail().y - ui::scaled(80.0F));
            if (ImGui::BeginTable("oath_add_candidates", 11, flags, ImVec2(0.0F, height))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("选择", ImGuiTableColumnFlags_WidthFixed |
                    ImGuiTableColumnFlags_NoSort, ui::scaled(54.0F), kColumnSelect);
                ImGui::TableSetupColumn("武将", ImGuiTableColumnFlags_DefaultSort, 1.5F, kColumnName);
                ImGui::TableSetupColumn("所属阵营", ImGuiTableColumnFlags_None, 1.6F, kColumnFaction);
                ImGui::TableSetupColumn("历史阵营", ImGuiTableColumnFlags_None, 1.3F,
                    kColumnHistoricalFaction);
                ImGui::TableSetupColumn("相性", ImGuiTableColumnFlags_PreferSortDescending, 0.6F,
                    kColumnCompatibility);
                ImGui::TableSetupColumn("金兰人数", ImGuiTableColumnFlags_PreferSortAscending, 0.9F,
                    kColumnOathGroupSize);
                ImGui::TableSetupColumn("统", ImGuiTableColumnFlags_PreferSortDescending, 0.5F,
                    kColumnLeadership);
                ImGui::TableSetupColumn("武", ImGuiTableColumnFlags_PreferSortDescending, 0.5F,
                    kColumnMartial);
                ImGui::TableSetupColumn("智", ImGuiTableColumnFlags_PreferSortDescending, 0.5F,
                    kColumnIntelligence);
                ImGui::TableSetupColumn("政", ImGuiTableColumnFlags_PreferSortDescending, 0.5F,
                    kColumnPolitics);
                ImGui::TableSetupColumn("魅力", ImGuiTableColumnFlags_PreferSortDescending, 0.65F,
                    kColumnCharisma);
                ImGui::TableHeadersRow();
                if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs()) {
                    std::sort(candidates.begin(), candidates.end(),
                        [&](const Officer* left, const Officer* right) {
                            for (int index = 0; index < specs->SpecsCount; ++index) {
                                const auto& spec = specs->Specs[index];
                                const int compared = spec.ColumnUserID == kColumnOathGroupSize
                                    ? static_cast<int>(oath_add_selection_.group_size(left->id)) -
                                          static_cast<int>(oath_add_selection_.group_size(right->id))
                                    : compare_officers(*left, *right, spec.ColumnUserID);
                                if (compared != 0) {
                                    return spec.SortDirection == ImGuiSortDirection_Ascending
                                               ? compared < 0 : compared > 0;
                                }
                            }
                            return left->id < right->id;
                        });
                    specs->SpecsDirty = false;
                }
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(candidates.size()));
                while (clipper.Step()) {
                    for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                        const Officer& officer = *candidates[static_cast<std::size_t>(index)];
                        ImGui::PushID(static_cast<int>(officer.id));
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        bool checked = oath_add_selection_.selected().contains(officer.id);
                        const auto blocked = checked ? OathSelection::Block::None
                                                     : oath_add_selection_.blocked(officer.id);
                        ImGui::BeginDisabled(blocked != OathSelection::Block::None);
                        if (ImGui::Checkbox("##selected", &checked)) {
                            oath_add_selection_.set_selected(officer.id, checked);
                        }
                        ImGui::EndDisabled();
                        if (blocked != OathSelection::Block::None &&
                            ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                            ImGui::SetTooltip("%s", blocked == OathSelection::Block::Capacity
                                ? "连同原金兰圈成员加入后超过4人，无法勾选。"
                                : "不支持直接合并两个已有金兰圈，可为一个旧圈添加未结金兰的武将。");
                        }
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextUnformatted(officer.name.c_str());
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextUnformatted(officer.faction.c_str());
                        ImGui::TableSetColumnIndex(3);
                        ImGui::TextUnformatted(officer.historical_faction.empty()
                            ? "—" : officer.historical_faction.c_str());
                        ImGui::TableSetColumnIndex(4);
                        ImGui::Text("%u", static_cast<unsigned>(officer.compatibility));
                        ImGui::TableSetColumnIndex(5);
                        const auto group_size = oath_add_selection_.group_size(officer.id);
                        if (group_size == 0) {
                            ImGui::TextDisabled("—");
                        } else {
                            ImGui::Text("%zu/4", group_size);
                        }
                        ImGui::TableSetColumnIndex(6);
                        ImGui::Text("%u", static_cast<unsigned>(officer.leadership));
                        ImGui::TableSetColumnIndex(7);
                        ImGui::Text("%u", static_cast<unsigned>(officer.martial));
                        ImGui::TableSetColumnIndex(8);
                        ImGui::Text("%u", static_cast<unsigned>(officer.intelligence));
                        ImGui::TableSetColumnIndex(9);
                        ImGui::Text("%u", static_cast<unsigned>(officer.politics));
                        ImGui::TableSetColumnIndex(10);
                        ImGui::Text("%u", static_cast<unsigned>(officer.charisma));
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }
            const auto selected_count = oath_add_selection_.selected().size();
            ImGui::Text("已选 %zu/4", selected_count);
            ImGui::SameLine();
            ImGui::BeginDisabled(!selected_valid || selected_count < 2 ||
                                 selected_count > OathSelection::kMaximum);
            if (ImGui::Button("保存", ImVec2(ui::scaled(100.0F), 0.0F))) {
                OperationResult result = after_edit(memory_.set_oath(oath_add_selection_.selected()));
                if (result.ok) {
                    selected_.clear();
                    OperationResult refreshed = memory_.refresh_officers();
                    if (refreshed.ok) {
                        refreshed = memory_.read_oath_groups(oath_groups_);
                    }
                    if (!refreshed.ok) {
                        result = {false, "金兰已保存，但刷新列表失败：" + refreshed.message};
                    }
                    reset_oath_add();
                    ImGui::CloseCurrentPopup();
                }
                set_status(std::move(result));
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("取消")) {
                reset_oath_add();
                ImGui::CloseCurrentPopup();
            }
            if (!selected_valid) {
                ImGui::TextColored(ImVec4(0.72F, 0.18F, 0.14F, 1.0F),
                    "选择中有已失效武将，请关闭后刷新。");
            } else if (!status_ok_) {
                ImGui::PushTextWrapPos(0.0F);
                ImGui::TextColored(ImVec4(0.72F, 0.18F, 0.14F, 1.0F), "%s", status_.c_str());
                ImGui::PopTextWrapPos();
            }
        }
        ImGui::EndPopup();
    }
    if (!keep_open) {
        reset_oath_add();
    }
}

void App::reset_spouse_add() {
    spouse_add_primary_id_.reset();
    spouse_add_candidates_.clear();
    spouse_add_selected_.clear();
    spouse_add_slots_ = 0;
    spouse_add_revision_ = 0;
    spouse_add_filter_[0] = '\0';
    spouse_add_faction_.clear();
}

void App::render_spouse_add_popup(bool open) {
    constexpr const char* title = "添加配偶圈##spouse_add";
    if (open) ImGui::OpenPopup(title);
    ImGui::SetNextWindowSize(ImVec2(ui::scaled(860.0F), ui::scaled(600.0F)), ImGuiCond_Appearing);
    bool keep_open = true;
    if (ImGui::BeginPopupModal(title, &keep_open, ImGuiWindowFlags_NoSavedSettings)) {
        if (!memory_.attached()) {
            ImGui::TextUnformatted("游戏连接已失效，请关闭后重新连接。");
            if (ImGui::Button("关闭")) {
                reset_spouse_add();
                ImGui::CloseCurrentPopup();
            }
        } else {
            const Officer* primary = spouse_add_primary_id_
                ? memory_.find_officer(*spouse_add_primary_id_) : nullptr;
            // 手动刷新、编辑或重新连接后旧候选失效，要求重新选择，不高频读取游戏。
            if (spouse_add_primary_id_ &&
                (!primary || spouse_add_revision_ != memory_.snapshot_revision())) {
                spouse_add_primary_id_.reset();
                spouse_add_candidates_.clear();
                spouse_add_selected_.clear();
                spouse_add_slots_ = 0;
                primary = nullptr;
                set_status({false, "武将或关系数据已刷新，请重新选择主武将。"});
            }
            ImGui::TextUnformatted(primary ? "第二步：选择配偶武将" : "第一步：选择主武将");
            ImGui::TextDisabled("男性最多3位配偶，女性最多1位；保留已有婚姻，不在候选人之间建立关系。");
            if (primary) {
                ImGui::Text("主武将：%s　可新增：%zu 人", primary->name.c_str(), spouse_add_slots_);
                ImGui::SameLine();
                if (ImGui::Button("重选主武将")) {
                    spouse_add_primary_id_.reset();
                    spouse_add_candidates_.clear();
                    spouse_add_selected_.clear();
                    spouse_add_slots_ = 0;
                    primary = nullptr;
                }
            }
            ImGui::SetNextItemWidth(ui::scaled(240.0F));
            ImGui::InputTextWithHint("##spouse_search", "搜索武将 / 阵营 / ID",
                                    spouse_add_filter_, sizeof(spouse_add_filter_));
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ui::scaled(180.0F));
            if (ImGui::BeginCombo("##spouse_faction",
                    spouse_add_faction_.empty() ? "全部阵营" : spouse_add_faction_.c_str())) {
                if (ImGui::Selectable("全部阵营", spouse_add_faction_.empty())) spouse_add_faction_.clear();
                std::set<std::string> factions;
                for (const auto& officer : memory_.officers()) factions.insert(officer.faction);
                for (const auto& faction : factions) {
                    if (!faction.empty() && ImGui::Selectable(faction.c_str(), spouse_add_faction_ == faction)) {
                        spouse_add_faction_ = faction;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            if (ImGui::Button("清空选择")) spouse_add_selected_.clear();

            std::vector<std::uint16_t> selected_ids(spouse_add_selected_.begin(), spouse_add_selected_.end());
            std::sort(selected_ids.begin(), selected_ids.end());
            std::string names;
            for (const auto id : selected_ids) {
                const auto* officer = memory_.find_officer(id);
                if (!names.empty()) names += "、";
                names += officer ? officer->name : "已失效武将";
            }
            ImGui::TextWrapped("已选配偶 %zu/%zu：%s", selected_ids.size(), spouse_add_slots_,
                                   names.empty() ? "未选择" : names.c_str());

            std::vector<const Officer*> rows;
            const auto needle = ascii_lower(spouse_add_filter_);
            for (const auto& officer : memory_.officers()) {
                if (officer.sex > 1 || (primary && !spouse_add_candidates_.contains(officer.id)) ||
                    (!spouse_add_faction_.empty() && officer.faction != spouse_add_faction_)) continue;
                if (!needle.empty() && ascii_lower(officer.name).find(needle) == std::string::npos &&
                    ascii_lower(officer.faction).find(needle) == std::string::npos &&
                    std::to_string(officer.id).find(needle) == std::string::npos) continue;
                rows.push_back(&officer);
            }
            const auto flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable | ImGuiTableFlags_Sortable |
                ImGuiTableFlags_SortMulti | ImGuiTableFlags_SizingStretchProp;
            const float height = std::max(ui::scaled(120.0F),
                ImGui::GetContentRegionAvail().y - ui::scaled(85.0F));
            std::optional<std::uint16_t> chosen_primary;
            if (ImGui::BeginTable("spouse_add_candidates", 11, flags, ImVec2(0, height))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn("选择", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoSort,
                                        ui::scaled(54.0F), kColumnSelect);
                ImGui::TableSetupColumn("武将", ImGuiTableColumnFlags_DefaultSort, 1.4F, kColumnName);
                ImGui::TableSetupColumn("性别", ImGuiTableColumnFlags_NoSort, 0.6F);
                ImGui::TableSetupColumn("所属阵营", 0, 1.4F, kColumnFaction);
                ImGui::TableSetupColumn("历史阵营", 0, 1.3F, kColumnHistoricalFaction);
                ImGui::TableSetupColumn("相性", 0, 0.6F, kColumnCompatibility);
                ImGui::TableSetupColumn("统", ImGuiTableColumnFlags_PreferSortDescending, 0.5F, kColumnLeadership);
                ImGui::TableSetupColumn("武", ImGuiTableColumnFlags_PreferSortDescending, 0.5F, kColumnMartial);
                ImGui::TableSetupColumn("智", ImGuiTableColumnFlags_PreferSortDescending, 0.5F, kColumnIntelligence);
                ImGui::TableSetupColumn("政", ImGuiTableColumnFlags_PreferSortDescending, 0.5F, kColumnPolitics);
                ImGui::TableSetupColumn("魅力", ImGuiTableColumnFlags_PreferSortDescending, 0.65F, kColumnCharisma);
                ImGui::TableHeadersRow();
                if (auto* specs = ImGui::TableGetSortSpecs()) {
                    std::sort(rows.begin(), rows.end(), [&](const Officer* a, const Officer* b) {
                        for (int i = 0; i < specs->SpecsCount; ++i) {
                            const auto& spec = specs->Specs[i];
                            const auto compared = compare_officers(*a, *b, spec.ColumnUserID);
                            if (compared != 0) return spec.SortDirection == ImGuiSortDirection_Ascending
                                ? compared < 0 : compared > 0;
                        }
                        return a->id < b->id;
                    });
                    specs->SpecsDirty = false;
                }
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(rows.size()));
                while (clipper.Step()) {
                    for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                        const auto& officer = *rows[static_cast<std::size_t>(i)];
                        ImGui::PushID(officer.id);
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        if (!primary) {
                            if (ImGui::RadioButton("##primary", false)) chosen_primary = officer.id;
                        } else {
                            bool selected = spouse_add_selected_.contains(officer.id);
                            ImGui::BeginDisabled(!selected && spouse_add_selected_.size() >= spouse_add_slots_);
                            if (ImGui::Checkbox("##spouse", &selected)) {
                                if (selected) spouse_add_selected_.insert(officer.id);
                                else spouse_add_selected_.erase(officer.id);
                            }
                            ImGui::EndDisabled();
                        }
                        ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(officer.name.c_str());
                        ImGui::TableSetColumnIndex(2); ImGui::TextUnformatted(officer.sex == 0 ? "男" : "女");
                        ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(officer.faction.c_str());
                        ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(officer.historical_faction.empty()
                            ? "—" : officer.historical_faction.c_str());
                        ImGui::TableSetColumnIndex(5); ImGui::Text("%u", unsigned(officer.compatibility));
                        ImGui::TableSetColumnIndex(6); ImGui::Text("%u", unsigned(officer.leadership));
                        ImGui::TableSetColumnIndex(7); ImGui::Text("%u", unsigned(officer.martial));
                        ImGui::TableSetColumnIndex(8); ImGui::Text("%u", unsigned(officer.intelligence));
                        ImGui::TableSetColumnIndex(9); ImGui::Text("%u", unsigned(officer.politics));
                        ImGui::TableSetColumnIndex(10); ImGui::Text("%u", unsigned(officer.charisma));
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }
            // 表格结束后才切换候选阶段，避免一次点击使后续行用错选择模式。
            if (chosen_primary) {
                std::vector<std::uint16_t> candidates;
                auto result = memory_.read_spouse_candidates(*chosen_primary, candidates, spouse_add_slots_);
                if (result.ok) {
                    spouse_add_primary_id_ = *chosen_primary;
                    spouse_add_revision_ = memory_.snapshot_revision();
                    spouse_add_candidates_ = {candidates.begin(), candidates.end()};
                    spouse_add_selected_.clear();
                    spouse_add_filter_[0] = '\0';
                }
                set_status(std::move(result));
            }
            ImGui::BeginDisabled(!spouse_add_primary_id_ || spouse_add_selected_.empty() ||
                                 spouse_add_selected_.size() > spouse_add_slots_);
            if (ImGui::Button("保存", ImVec2(ui::scaled(100.0F), 0))) {
                auto result = after_edit(memory_.set_spouses(*spouse_add_primary_id_, spouse_add_selected_));
                if (result.ok) {
                    reset_spouse_add();
                    ImGui::CloseCurrentPopup();
                }
                set_status(std::move(result));
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("取消")) {
                reset_spouse_add();
                ImGui::CloseCurrentPopup();
            }
            if (!status_ok_) {
                ImGui::PushTextWrapPos(0);
                ImGui::TextColored(ImVec4(0.72F, 0.18F, 0.14F, 1), "%s", status_.c_str());
                ImGui::PopTextWrapPos();
            } else if (primary && spouse_add_candidates_.empty()) {
                ImGui::TextDisabled("没有可新增的配偶；请检查名额或重选主武将。");
            }
        }
        ImGui::EndPopup();
    }
    if (!keep_open) reset_spouse_add();
}

void App::render() {
    // 主窗口始终铺满 viewport 的可工作区域。标题中的 `##main` 是 ImGui 的
    // 隐藏 ID：用户只看到“八阵图”，内部仍用 main 区分同名控件/窗口。
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("八阵图##main", nullptr,
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings);

    // 弹窗本身由 ImGui 跨帧维护；这些局部变量只用于“某个按钮在本帧刚被
    // 点击”时调用一次 OpenPopup。跨帧状态则放在 App 成员中保存。
    bool open_city_officer_list_popup = false;
    bool open_relation_list_popup = false;
    bool open_affinity_add_popup = false;
    bool open_oath_add_popup = false;
    bool open_spouse_add_popup = false;

    // 主窗口固定分为菜单栏、快捷功能、主面板和状态栏四块。各块使用独立的
    // 背景与边框；前三块之间保留间距，主面板自动占用剩余高度。
    constexpr float footer_height = ui::scaled(30.0F);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::scaled(4.0F));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.94F, 0.96F, 0.98F, 1.0F));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.55F, 0.64F, 0.73F, 1.0F));
    ImGui::BeginChild("top_menu_panel", ImVec2(0.0F, 0.0F),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding |
            ImGuiChildFlags_AutoResizeY,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    const char* page_title = governor_management_view_ ? "八阵图 · 太守管理"
                             : city_management_view_    ? "八阵图 · 人员管理"
                             : relation_circle_view_    ? "八阵图 · 关系圈"
                             : oath_view_               ? "八阵图 · 金兰与配偶管理"
                             : parent_view_             ? "八阵图 · 父子管理"
                             : affinity_view_           ? "八阵图 · 相生管理"
                                                        : "八阵图 · 三国志8 重制版修改器";
    ImGui::TextUnformatted(page_title);
    ImGui::SameLine();
    ImGui::TextDisabled("v0.1.9 · 游戏 v1.1.0");
    ImGui::Separator();

    // Attach/重新 Attach 都视为一次全新会话：先清空所有依赖旧进程地址的 UI
    // 状态，再连接、读取武将与城市，并默认进入人员管理页且全选当前势力城市。
    if (ImGui::Button(memory_.attached() ? "重新 Attach" : "Attach")) {
        selected_.clear();
        selected_pairs_.clear();
        allocation_settings_error_.clear();
        reset_affinity_add();
        reset_oath_add();
        city_management_cities_.clear();
        city_management_selected_.clear();
        officer_city_filter_selected_.clear();
        governor_management_city_filter_selected_.clear();
        governor_management_city_id_ = 0;
        governor_management_officer_id_ = 0;
        governor_management_city_page_ = 0;
        governor_management_filter_[0] = '\0';
        city_officer_list_city_id_ = 0;
        city_relation_list_officer_id_ = 0;
        city_management_resources_ = true;
        city_management_preserve_governors_ = true;
        governor_management_view_ = false;
        city_management_view_ = false;
        oath_view_ = false;
        oath_groups_.clear();
        parent_view_ = false;
        affinity_view_ = false;
        affinity_groups_.clear();
        relation_circle_view_ = false;
        relation_circles_.clear();
        relation_list_officer_id_ = 0;
        faction_filter_.clear();
        unlimited_talk_ = false;
        unlimited_action_points_ = false;
        next_maintenance_time_ = 0.0;
        OperationResult result = memory_.attach();
        if (result.ok) {
            const std::string attached_message = result.message;
            result = refresh_views(false);
            if (result.ok) {
                for (const auto& city : city_management_cities_) {
                    city_management_selected_.insert(city.id);
                    officer_city_filter_selected_.insert(city.id);
                    governor_management_city_filter_selected_.insert(city.id);
                }
                city_management_view_ = true;
                result.message = attached_message + " 已进入人员管理并全选当前势力城市。";
            } else {
                result.message = "游戏已连接，但读取人员管理城市失败：" + result.message;
            }
        }
        set_status(std::move(result));
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!memory_.attached());
    // 显式刷新统一更新快照；切换页面不再读取游戏。
    if (ImGui::Button("刷新")) {
        set_status(refresh_views());
        city_officer_list_city_id_ = city_relation_list_officer_id_ = 0;
    }
    // 较窄的窗口允许导航按钮换行，确保新增的父子页不会挤掉人员管理和断开按钮。
    const auto continue_line = [](const char* label, float extra = 0.0F) {
        const auto& style = ImGui::GetStyle();
        const float next_width = ImGui::CalcTextSize(label).x + 2 * style.FramePadding.x + extra;
        if (ImGui::GetItemRectMax().x + style.ItemSpacing.x + next_width <=
            ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x) {
            ImGui::SameLine();
        }
    };
    // 七个固定按钮作为同级页面导航；当前页使用选中底色，不再把按钮文字
    // 改成“返回武将列表”。从关系页进入武将列表时仍会带回已选武将并置顶。
    const auto page_button = [&](const char* label, bool active) {
        continue_line(label);
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.70F, 0.82F, 0.94F, 1.0F));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.66F, 0.79F, 0.93F, 1.0F));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.60F, 0.75F, 0.90F, 1.0F));
        }
        const bool clicked = ImGui::Button(label);
        if (active) {
            ImGui::PopStyleColor(3);
        }
        return clicked;
    };
    const bool officer_view = !oath_view_ && !affinity_view_ && !parent_view_ && !relation_circle_view_ &&
                              !governor_management_view_ && !city_management_view_;
    if (page_button("武将列表", officer_view) && !officer_view) {
        if (affinity_view_ || parent_view_) {
            selected_.clear();
            for (const auto key : selected_pairs_) {
                const AffinityPair pair = relation_pair_from_key(key);
                selected_.insert(pair.left_id);
                selected_.insert(pair.right_id);
            }
            selected_pairs_.clear();
        } else if (city_management_view_ || governor_management_view_) {
            city_management_selected_.clear();
            officer_city_filter_selected_.clear();
            for (const auto& city : city_management_cities_) {
                officer_city_filter_selected_.insert(city.id);
            }
            city_officer_list_city_id_ = 0;
            city_relation_list_officer_id_ = 0;
            city_management_resources_ = true;
            city_management_preserve_governors_ = true;
            governor_management_city_id_ = 0;
            governor_management_officer_id_ = 0;
            governor_management_city_page_ = 0;
            governor_management_filter_[0] = '\0';
        } else {
            selected_pairs_.clear();
        }
        oath_view_ = false;
        oath_groups_.clear();
        parent_view_ = false;
        affinity_view_ = false;
        affinity_groups_.clear();
        relation_circle_view_ = false;
        relation_circles_.clear();
        governor_management_view_ = false;
        city_management_view_ = false;
        if (selected_.empty()) {
            const Officer* player = memory_.player_officer();
            faction_filter_ = player ? player->faction : std::string{};
            set_status({true, "已切换到武将列表。"});
        } else {
            faction_filter_.clear();
            set_status({true, "已将关系页勾选的 " + std::to_string(selected_.size()) +
                                  " 名武将带回列表并置顶。"});
        }
    }
    if (page_button("管理金兰", oath_view_) && !oath_view_) {
        selected_.clear();
        selected_pairs_.clear();
        oath_groups_ = snapshot_oath_groups_;
        OperationResult result{memory_.attached(), "已切换到金兰与配偶管理（使用本地快照）。"};
        if (result.ok) {
            oath_view_ = true;
            parent_view_ = false;
            affinity_view_ = false;
            affinity_groups_.clear();
            relation_circle_view_ = false;
            relation_circles_.clear();
            governor_management_view_ = false;
            city_management_view_ = false;
            city_officer_list_city_id_ = 0;
            city_relation_list_officer_id_ = 0;
            faction_filter_.clear();
            filter_[0] = '\0';
        }
        set_status(std::move(result));
    }
    const bool open_affinity = page_button("管理相生", affinity_view_) && !affinity_view_;
    const bool open_parent = page_button("管理父子", parent_view_) && !parent_view_;
    if (open_affinity || open_parent) {
        selected_.clear();
        selected_pairs_.clear();
        affinity_groups_ = snapshot_affinity_groups_;
        OperationResult result{memory_.attached(), open_parent
            ? "父母与子女关系只读，可调整智能分配。" : "已切换到相生管理（使用本地快照）。"};
        if (result.ok) {
            parent_view_ = open_parent;
            affinity_view_ = open_affinity;
            oath_view_ = false;
            oath_groups_.clear();
            relation_circle_view_ = false;
            relation_circles_.clear();
            governor_management_view_ = false;
            city_management_view_ = false;
            city_officer_list_city_id_ = 0;
            city_relation_list_officer_id_ = 0;
            const Officer* player = memory_.player_officer();
            faction_filter_ = player ? player->faction : std::string{};
            filter_[0] = '\0';
        }
        set_status(std::move(result));
    }
    if (page_button("关系圈", relation_circle_view_) && !relation_circle_view_) {
        selected_.clear();
        selected_pairs_.clear();
        circle_cache_key_.reset();
        OperationResult result{memory_.attached(), "已切换到关系圈（使用本地快照）。"};
        if (result.ok) {
            relation_circle_view_ = true;
            oath_view_ = false;
            oath_groups_.clear();
            parent_view_ = false;
            affinity_view_ = false;
            affinity_groups_.clear();
            governor_management_view_ = false;
            city_management_view_ = false;
            city_officer_list_city_id_ = 0;
            city_relation_list_officer_id_ = 0;
            const Officer* player = memory_.player_officer();
            faction_filter_ = player ? player->faction : std::string{};
            officer_city_filter_selected_.clear();
            for (const auto& city : city_management_cities_) {
                officer_city_filter_selected_.insert(city.id);
            }
            filter_[0] = '\0';
        }
        set_status(std::move(result));
    }
    if (page_button("管理太守", governor_management_view_) && !governor_management_view_) {
        OperationResult result{memory_.attached(), "已切换到太守管理（使用本地快照）。"};
        if (result.ok) {
            governor_management_city_id_ = 0;
            governor_management_officer_id_ = 0;
            governor_management_city_page_ = 0;
            governor_management_filter_[0] = '\0';
            governor_management_city_filter_selected_.clear();
            for (const auto& city : city_management_cities_) {
                governor_management_city_filter_selected_.insert(city.id);
            }
            governor_management_view_ = true;
            city_management_view_ = false;
            oath_view_ = false;
            oath_groups_.clear();
            parent_view_ = false;
            affinity_view_ = false;
            affinity_groups_.clear();
            relation_circle_view_ = false;
            relation_circles_.clear();
            selected_.clear();
            selected_pairs_.clear();
            faction_filter_.clear();
            filter_[0] = '\0';
        }
        set_status(std::move(result));
    }
    if (page_button("管理人员", city_management_view_) && !city_management_view_) {
        OperationResult result{memory_.attached(), "已切换到人员管理（使用本地快照）。"};
        if (result.ok) {
            city_management_selected_.clear();
            for (const auto& city : city_management_cities_) {
                city_management_selected_.insert(city.id);
            }
            city_officer_list_city_id_ = 0;
            city_relation_list_officer_id_ = 0;
            city_management_resources_ = true;
            city_management_preserve_governors_ = true;
            city_management_view_ = true;
            governor_management_view_ = false;
            oath_view_ = false;
            oath_groups_.clear();
            parent_view_ = false;
            affinity_view_ = false;
            affinity_groups_.clear();
            relation_circle_view_ = false;
            relation_circles_.clear();
            selected_.clear();
            selected_pairs_.clear();
            faction_filter_.clear();
            filter_[0] = '\0';
        }
        set_status(std::move(result));
    }
    help_marker("只重排勾选城市内的人员。先固定君主、都督和后方王佐，再整体安置"
                "金兰/相生/父母/"
                "配偶关系组，随后确定太守、军师，并按可配置的城市权重、四维目标"
                "与隐藏相性分配剩余人员。资源只在所选城市之间守恒重分配。");
    continue_line("Detach");
    // Detach 关闭进程 HANDLE，并清空所有页面/常驻状态，避免 UI 保留无效快照。
    if (ImGui::Button("Detach")) {
        memory_.detach();
        views_revision_ = memory_.snapshot_revision();
        data_refresh_pending_ = false;
        snapshot_oath_groups_.clear();
        snapshot_spouse_groups_.clear();
        reset_spouse_add();
        parent_groups_.clear();
        snapshot_affinity_groups_.clear();
        snapshot_affinity_counts_.clear();
        snapshot_affinity_pairs_.clear();
        circle_cache_key_.reset();
        rows_cache_key_.reset();
        governor_rows_key_.reset();
        selected_.clear();
        selected_pairs_.clear();
        allocation_settings_error_.clear();
        reset_affinity_add();
        reset_oath_add();
        city_management_cities_.clear();
        city_management_selected_.clear();
        officer_city_filter_selected_.clear();
        governor_management_city_filter_selected_.clear();
        governor_management_city_id_ = 0;
        governor_management_officer_id_ = 0;
        governor_management_city_page_ = 0;
        governor_management_filter_[0] = '\0';
        city_officer_list_city_id_ = 0;
        city_relation_list_officer_id_ = 0;
        city_management_resources_ = true;
        city_management_preserve_governors_ = true;
        governor_management_view_ = false;
        city_management_view_ = false;
        oath_view_ = false;
        oath_groups_.clear();
        parent_view_ = false;
        affinity_view_ = false;
        affinity_groups_.clear();
        relation_circle_view_ = false;
        relation_circles_.clear();
        relation_list_officer_id_ = 0;
        faction_filter_.clear();
        unlimited_talk_ = false;
        unlimited_action_points_ = false;
        next_maintenance_time_ = 0.0;
        set_status({true, "已断开连接。"});
    }
    ImGui::EndDisabled();

    continue_line(memory_.attached() ? "已连接 · PID 000000 · 0000 名武将" : "未连接");
    if (memory_.attached()) {
        ImGui::TextColored(ImVec4(0.12F, 0.48F, 0.24F, 1.0F), "已连接 · PID %lu · %zu 名武将",
            static_cast<unsigned long>(memory_.process_id()),
            memory_.officers().size());
    } else {
        ImGui::TextDisabled("未连接");
    }

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();

    ImGui::Spacing();
    // 快捷功能区：满忠是单次操作；无限对话和无限行动力是需要定期维护的开关。
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::scaled(4.0F));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.98F, 0.97F, 0.92F, 1.0F));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.72F, 0.65F, 0.46F, 1.0F));
    ImGui::BeginChild("quick_actions_panel", ImVec2(0.0F, 0.0F),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding |
            ImGuiChildFlags_AutoResizeY,
        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::TextColored(ImVec4(0.45F, 0.34F, 0.10F, 1.0F), "快捷功能");
    ImGui::Separator();
    ImGui::BeginDisabled(!memory_.attached());
    if (ImGui::Button("本势力一键满忠")) {
        set_status(after_edit(memory_.maximize_player_force_loyalty()));
    }
    help_marker("不依赖筛选或勾选，直接把当前扮演武将所属势力中忠诚为 1～99 的非玩家武将设为 "
                "100；玩家自己、忠诚 0 和已经满忠者均跳过。");
    ImGui::SameLine();
    if (ImGui::Checkbox("无限对话", &unlimited_talk_)) {
        if (unlimited_talk_) {
            OperationResult result = memory_.clear_talked_flags();
            if (!result.ok) {
                unlimited_talk_ = false;
            }
            set_status(std::move(result));
        } else {
            set_status({true, "无限对话已关闭。"});
        }
    }
    help_marker("开启后周期性清除普通交流的“已对话”标志，返回交流界面后可再次对话；不会改动礼物次数"
                "或事件自身的触发条件。");
    ImGui::SameLine();
    if (ImGui::Checkbox("无限行动力（≥200）", &unlimited_action_points_)) {
        if (unlimited_action_points_) {
            OperationResult result = memory_.ensure_player_action_points(200);
            if (!result.ok) {
                unlimited_action_points_ = false;
            }
            set_status(std::move(result));
        } else {
            set_status({true, "无限行动力已关闭。"});
        }
    }
    help_marker("开启后每 0.25 秒检查当前扮演武将；行动力低于 200 时补到 200，高于 200 "
                "时保持原值。切换回合时也会继续补充。");
    ImGui::EndDisabled();
    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();

    ImGui::Spacing();
    const float main_panel_height = std::max(
        1.0F,
        ImGui::GetContentRegionAvail().y - footer_height - ImGui::GetStyle().ItemSpacing.y);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, ui::scaled(4.0F));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.98F, 0.98F, 0.97F, 1.0F));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.66F, 0.68F, 0.69F, 1.0F));
    ImGui::BeginChild("main_content_panel", ImVec2(0.0F, main_panel_height),
        ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding);
    const char* main_panel_title = governor_management_view_ ? "太守管理"
                                  : city_management_view_    ? "人员管理"
                                  : relation_circle_view_    ? "关系圈"
                                  : oath_view_               ? "金兰与配偶关系"
                                  : parent_view_             ? "父母与子女"
                                  : affinity_view_           ? "相生关系"
                                                             : "武将列表";
    ImGui::TextColored(ImVec4(0.20F, 0.28F, 0.36F, 1.0F), "%s", main_panel_title);
    ImGui::Separator();
    auto& exclusions = allocation_exclusions_;
    auto& excluded_pairs = parent_view_ ? exclusions.parent_pairs : exclusions.affinity_pairs;
    const bool pair_view = affinity_view_ || parent_view_;
    const auto& pair_groups = parent_view_ ? parent_groups_ : affinity_groups_;
    constexpr ImVec4 exclusion_color{0.65F, 0.16F, 0.055F, 1.0F};
    if ((pair_view || oath_view_ || city_management_view_) && !allocation_settings_error_.empty()) {
        ImGui::TextColored(exclusion_color, "%s 请检查后刷新。", allocation_settings_error_.c_str());
    }
    // 武将、金兰、相生、父子和关系圈页共用筛选；两个管理页绘制各自的专用面板。
    if (!city_management_view_ && !governor_management_view_) {
        ImGui::SetNextItemWidth(ui::scaled(230.0F));
        ImGui::InputTextWithHint("##filter", "搜索武将 / 阵营 / ID", filter_, sizeof(filter_));
        ImGui::SameLine();
        ImGui::TextUnformatted("阵营");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ui::scaled(180.0F));
        const Officer* player = memory_.player_officer();
        const std::string player_faction = player ? player->faction : std::string{};
        const char* faction_preview =
            faction_filter_.empty() ? "全部阵营" : faction_filter_.c_str();
        // 阵营顺序特意固定为：全部 -> 当前势力 -> 无所属 -> 其他阵营（字典序）。
        // “无所属”在内存层已限定为当前有效在野武将；死亡/未出场不会进入
        // officers_。
        if (ImGui::BeginCombo("##faction_filter", faction_preview)) {
            if (ImGui::Selectable("全部阵营", faction_filter_.empty())) {
                faction_filter_.clear();
            }
            if (!player_faction.empty()) {
                const std::string current_label = player_faction + "  · 当前势力";
                if (ImGui::Selectable(current_label.c_str(), faction_filter_ == player_faction)) {
                    faction_filter_ = player_faction;
                }
            }
            if (player_faction != "无所属" &&
                ImGui::Selectable("无所属", faction_filter_ == "无所属")) {
                faction_filter_ = "无所属";
            }
            ImGui::Separator();
            std::vector<std::string> factions;
            factions.reserve(32);
            for (const auto& officer : memory_.officers()) {
                if (!officer.faction.empty() && officer.faction != "无所属" &&
                    officer.faction != player_faction) {
                    factions.push_back(officer.faction);
                }
            }
            std::sort(factions.begin(), factions.end());
            factions.erase(std::unique(factions.begin(), factions.end()), factions.end());
            for (const auto& faction : factions) {
                if (ImGui::Selectable(faction.c_str(), faction_filter_ == faction)) {
                    faction_filter_ = faction;
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        ImGui::TextUnformatted("城市");
        ImGui::SameLine();
        std::size_t selected_city_count = 0;
        for (const auto& city : city_management_cities_) {
            selected_city_count += officer_city_filter_selected_.contains(city.id) ? 1 : 0;
        }
        const bool all_cities_selected =
            selected_city_count == city_management_cities_.size();
        const bool city_filter_enabled = !player_faction.empty() &&
                                         faction_filter_ == player_faction;
        const std::string city_filter_preview = city_management_cities_.empty()
                                                    ? "无可用城市"
                                                : all_cities_selected
                                                    ? "全部城市"
                                                    : "已选 " +
                                                          std::to_string(selected_city_count) +
                                                          "/" +
                                                          std::to_string(
                                                              city_management_cities_.size());
        ImGui::SetNextItemWidth(ui::scaled(170.0F));
        ImGui::BeginDisabled(city_management_cities_.empty() || !city_filter_enabled);
        if (ImGui::BeginCombo("##city_filter", city_filter_preview.c_str())) {
            bool select_all = all_cities_selected;
            if (ImGui::Checkbox("全部城市", &select_all)) {
                officer_city_filter_selected_.clear();
                if (select_all) {
                    for (const auto& city : city_management_cities_) {
                        officer_city_filter_selected_.insert(city.id);
                    }
                }
            }
            ImGui::Separator();
            for (const auto& city : city_management_cities_) {
                ImGui::PushID(static_cast<int>(city.id));
                bool selected = officer_city_filter_selected_.contains(city.id);
                if (ImGui::Checkbox(city.name.c_str(), &selected)) {
                    if (selected) {
                        officer_city_filter_selected_.insert(city.id);
                    } else {
                        officer_city_filter_selected_.erase(city.id);
                    }
                }
                ImGui::SameLine();
                const char* city_type = city.type == CityType::Frontline
                                            ? "前线"
                                        : city.type == CityType::NearFrontline
                                            ? "支援城市"
                                            : "后方";
                ImGui::TextDisabled("%s", city_type);
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }
        ImGui::EndDisabled();
        if (!city_filter_enabled &&
            ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("城市筛选只在阵营选择当前势力时生效。");
        }
        // 关系圈只在武将快照或筛选变化时重建；悬停、滚动和光标闪烁复用结果。
        if (relation_circle_view_) {
            RowsKey key{memory_.snapshot_revision(), 0, filter_, faction_filter_,
                        officer_city_filter_selected_, {}};
            if (!circle_cache_key_ || *circle_cache_key_ != key) {
            std::unordered_set<std::uint16_t> filtered_ids;
            filtered_ids.reserve(memory_.officers().size());
            for (const auto& officer : memory_.officers()) {
                if (matches_filter(officer)) {
                    filtered_ids.insert(officer.id);
                }
            }
            const OperationResult rebuilt =
                memory_.read_relation_circles(relation_circles_, filtered_ids);
            if (!rebuilt.ok) {
                relation_circles_.clear();
            }
            circle_cache_key_ = std::move(key);
            rows_cache_key_.reset();
            }
        }
        continue_line("选择筛选结果   清空选择   已选 000 对亲子", ui::scaled(35.0F));
        // 在普通页选择可见武将；金兰页只要组内一人匹配就选整组；相生页只要
        // 主武将或任一关联武将匹配，就选中该主武将显示的全部关系。
        if (ImGui::Button("选择筛选结果")) {
            if (relation_circle_view_) {
                for (const auto& circle : relation_circles_) {
                    for (const auto& member : circle.members) {
                        selected_.insert(member.officer_id);
                    }
                }
            } else if (pair_view) {
                for (const auto& group : pair_groups) {
                    const Officer* primary = memory_.find_officer(group.primary_id);
                    bool visible = primary && matches_filter(*primary);
                    for (const auto id : group.related_ids) {
                        const Officer* related = memory_.find_officer(id);
                        visible = visible || (related && matches_filter(*related));
                    }
                    if (visible) {
                        for (const auto related_id : group.related_ids) {
                            selected_pairs_.insert(
                                relation_pair_key(group.primary_id, related_id));
                        }
                    }
                }
            } else if (oath_view_) {
                for (const auto& group : oath_groups_) {
                    bool visible = false;
                    for (const auto id : group.member_ids) {
                        const Officer* officer = memory_.find_officer(id);
                        visible = visible || (officer && matches_filter(*officer));
                    }
                    if (visible) {
                        selected_.insert(group.member_ids.begin(), group.member_ids.end());
                    }
                }
            } else {
                for (const auto& officer : memory_.officers()) {
                    if (matches_filter(officer)) {
                        selected_.insert(officer.id);
                    }
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("清空选择")) {
            selected_.clear();
            selected_pairs_.clear();
        }
        ImGui::SameLine();
        // 同一位置根据当前页面显示不同批量按钮，避免用户在错误页面执行不相干操作。
        // BeginDisabled/EndDisabled 之间的控件仍会绘制，但不能点击。
        if (pair_view) {
            ImGui::Text(parent_view_ ? "已选 %zu 对亲子" : "已选 %zu 组相生", selected_pairs_.size());
        } else {
            ImGui::Text("已选 %zu", selected_.size());
        }

        if (affinity_view_) {
            ImGui::BeginDisabled(!memory_.attached());
            if (ImGui::Button("添加相生圈")) {
                affinity_groups_ = snapshot_affinity_groups_;
                OperationResult result{true, "请选择主武将和相生武将。"};
                if (result.ok) {
                    reset_affinity_add();
                    affinity_add_new_circle_ = true;
                    affinity_add_selecting_primary_ = true;
                    affinity_add_faction_ = player_faction;
                    open_affinity_add_popup = true;
                }
                set_status(std::move(result));
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!memory_.attached() || selected_pairs_.empty());
            if (ImGui::Button("移除选中相生")) {
                std::vector<AffinityPair> pairs;
                pairs.reserve(selected_pairs_.size());
                for (const auto key : selected_pairs_) {
                    pairs.push_back(relation_pair_from_key(key));
                }
                OperationResult result = after_edit(memory_.remove_affinities(pairs));
                if (result.ok) {
                    selected_pairs_.clear();
                    const OperationResult refreshed =
                        memory_.read_affinity_groups(affinity_groups_);
                    if (!refreshed.ok) {
                        result = refreshed;
                    }
                }
                set_status(std::move(result));
            }
            help_marker(
                "主武将行可选择其全部相生；下方武将行可只选择这一对。相同关"
                "系在双方分组中会联动，删除时只处理一次。");
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("刷新相生")) {
                set_status(refresh_views());
                selected_pairs_.clear();
            }
        } else if (oath_view_) {
            ImGui::BeginDisabled(!memory_.attached());
            if (ImGui::Button("添加金兰圈")) {
                oath_groups_ = snapshot_oath_groups_;
                OperationResult result{true, "请选择金兰武将。"};
                if (result.ok) {
                    reset_oath_add();
                    std::vector<std::vector<std::uint16_t>> groups;
                    for (const auto& group : oath_groups_) {
                        groups.push_back(group.member_ids);
                    }
                    oath_add_selection_.reset(groups);
                    const Officer* current_player = memory_.player_officer();
                    oath_add_faction_ = current_player ? current_player->faction : std::string{};
                    open_oath_add_popup = true;
                }
                set_status(std::move(result));
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!memory_.attached());
            if (ImGui::Button("添加配偶圈")) {
                reset_spouse_add();
                spouse_add_faction_ = player_faction;
                open_spouse_add_popup = true;
                set_status({true, "请选择主武将，再选择配偶；已有婚姻不会解除。"});
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::BeginDisabled(!memory_.attached() || selected_.empty());
            if (ImGui::Button("将选中武将移出金兰")) {
                OperationResult result = after_edit(memory_.remove_from_oath(selected_));
                if (result.ok) {
                    selected_.clear();
                    const OperationResult refreshed = memory_.read_oath_groups(oath_groups_);
                    if (!refreshed.ok) {
                        result = refreshed;
                    }
                }
                set_status(std::move(result));
            }
            help_marker(
                "从各自金兰组中移除所选武将；没有选中的成员仍保留原组。支持"
                "同时处理多个金兰组。");
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::Button("刷新金兰/配偶")) {
                set_status(refresh_views());
                selected_.clear();
            }
        } else if (parent_view_) {
            if (ImGui::Button("刷新父子")) {
                set_status(refresh_views());
                selected_pairs_.clear();
            }
            ImGui::SameLine();
            ImGui::TextDisabled("勾选父母可选整组，勾选子女只选当前一对。");
        } else if (relation_circle_view_) {
            if (ImGui::Button("刷新关系圈")) {
                set_status(refresh_views());
                selected_.clear();
            }
        } else {
            ImGui::BeginDisabled(!memory_.attached() || selected_.empty());
            if (ImGui::Button("批量补满忠诚")) {
                set_status(after_edit(memory_.maximize_loyalty(selected_)));
            }
            help_marker(
                "自己永远不会被写入；其他已选武将只把当前忠诚为 1～99 "
                "的设为 100，忠诚 0 和已经 100 的也会跳过。");
            ImGui::SameLine();
            if (ImGui::Button("设为金兰")) {
                set_status(after_edit(memory_.set_oath(selected_)));
            }
            help_marker(
                "选择 2～4 人。若其中有人已有金兰，会在总人数不超过 4 "
                "的前提下自动补全整个金兰组。只有整组金兰成功并校验通过后，"
                "才会清除组内旧厌恶与重复相生，并把组内亲密度设为敬爱；失败"
                "时保留原宿命关系。配偶或动态仇敌组合会被拒绝。");
            ImGui::SameLine();
            if (ImGui::Button("设为交叉相生")) {
                set_status(after_edit(memory_.set_affinity(selected_)));
            }
            help_marker(
                "为所选武将建立交叉相生，即所有人两两相生，并把成功建立关系"
                "的双方设为敬爱；若双方原有宿命厌恶，会在相生建立成功后自动"
                "改为相生。会先检查每人的相生栏（基础 4 格，名声提升后最多 "
                "8 格），空间不足时不会写入。");
            ImGui::EndDisabled();
        }
        if (pair_view || oath_view_) {
            // 独立一行，与真正修改游戏关系的按钮分开。操作后取消勾选，避免误删关系。
            const auto allocation_controls = [&](auto& selected, auto field) {
                const auto& excluded = exclusions.*field;
                const auto removed = std::count_if(selected.begin(), selected.end(),
                    [&](auto id) { return excluded.contains(id); });
                const auto change = [&](bool remove) {
                    const auto path = allocation_settings_path();
                    AllocationExclusions updated;
                    auto result = load_allocation_settings(path, updated);
                    if (!result.ok) {
                        allocation_settings_error_ = result.message;
                        set_status(std::move(result));
                        return;
                    }
                    auto& records = updated.*field;
                    for (const auto id : selected) {
                        if (remove) records.insert(id);
                        else records.erase(id);
                    }
                    result = save_allocation_settings(path, updated);
                    if (!result.ok) {
                        set_status(std::move(result));
                        return;
                    }
                    allocation_settings_error_.clear();
                    exclusions = std::move(updated);
                    filter_allocation_exclusions();
                    selected.clear();
                    set_status({true, remove ? "已保存到本地。智能分配将忽略所选关系，游戏关系保留。"
                                             : "已恢复分配并保存到本地。"});
                };
                ImGui::BeginDisabled(!memory_.attached() ||
                                     static_cast<std::size_t>(removed) == selected.size());
                ImGui::PushStyleColor(ImGuiCol_Button, exclusion_color);
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.77F, 0.22F, 0.08F, 1));
                ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.52F, 0.12F, 0.04F, 1));
                ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32_WHITE);
                if (ImGui::Button("分配移除")) change(true);
                ImGui::PopStyleColor(4);
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::BeginDisabled(!memory_.attached() || removed == 0);
                if (ImGui::Button("恢复分配")) change(false);
                ImGui::EndDisabled();
                ImGui::SameLine();
                ImGui::TextColored(excluded.empty() ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)
                                                    : exclusion_color,
                    oath_view_ ? "已移除 %zu 名成员的金兰关系 · 本地保存" : "已移除 %zu 对 · 本地保存",
                    excluded.size());
                help_marker("橙色行仅在智能分配中忽略，游戏关系保留，武将仍可调动和任职。"
                            "其他关系或选拔结果仍可能使双方同城。设置按武将 ID 保存，重连和重启后保留。");
            };
            if (pair_view) {
                allocation_controls(selected_pairs_, parent_view_ ? &AllocationExclusions::parent_pairs
                                                                 : &AllocationExclusions::affinity_pairs);
            } else {
                allocation_controls(selected_, &AllocationExclusions::oath_members);
            }
        }
    }

    // 缓存列表行；快照版本变化时才替换指针，管理页面不构造隐藏的武将列表。
    auto& rows = cached_rows_;
    auto& grouped_rows = cached_grouped_rows_;
    auto& affinity_rows = cached_affinity_rows_;
    auto& relation_circle_rows = cached_circle_rows_;
    RowsKey rows_key{memory_.snapshot_revision(),
                    parent_view_ ? 6 : city_management_view_ ? 5 : governor_management_view_ ? 4 :
                    relation_circle_view_ ? 3 : affinity_view_ ? 2 : oath_view_ ? 1 : 0,
                    filter_, faction_filter_, officer_city_filter_selected_, selected_};
    if (!rows_cache_key_ || *rows_cache_key_ != rows_key) {
    rows.clear();
    grouped_rows.clear();
    affinity_rows.clear();
    relation_circle_rows.clear();
    // 金兰和相生页采用“组可见”规则；关系圈已经在上方先过滤全部武将并重新
    // 建图，这里只把重算结果转换为表格行，不再二次裁剪。
    if (relation_circle_view_) {
        relation_circle_rows.reserve(relation_circles_.size());
        for (const auto& circle : relation_circles_) {
            RelationCircleRows visible_circle;
            visible_circle.historical_only = circle.historical_only;
            visible_circle.unassigned = circle.unassigned;
            for (const auto& member : circle.members) {
                const Officer* officer = memory_.find_officer(member.officer_id);
                if (officer) {
                    visible_circle.members.push_back({officer, &member});
                }
            }
            if (visible_circle.members.empty()) {
                continue;
            }
            for (const auto& member : visible_circle.members) {
                rows.push_back(member.officer);
            }
            relation_circle_rows.push_back(std::move(visible_circle));
        }
    } else if (pair_view) {
        affinity_rows.reserve(pair_groups.size());
        for (const auto& affinity_group : pair_groups) {
            const Officer* primary = memory_.find_officer(affinity_group.primary_id);
            if (!primary) {
                continue;
            }
            AffinityRows group;
            group.primary = primary;
            bool visible = matches_filter(*primary);
            for (const auto id : affinity_group.related_ids) {
                if (const Officer* officer = memory_.find_officer(id)) {
                    group.related.push_back(officer);
                    visible = visible || matches_filter(*officer);
                }
            }
            if (!visible || group.related.empty()) {
                continue;
            }
            rows.push_back(primary);
            rows.insert(rows.end(), group.related.begin(), group.related.end());
            affinity_rows.push_back(std::move(group));
        }
    } else if (oath_view_) {
        grouped_rows.reserve(oath_groups_.size() + snapshot_spouse_groups_.size());
        std::unordered_set<std::uint16_t> listed;
        const auto add_group = [&](const auto& source, bool spouse) {
            SpecialGroupRows group{spouse, {}};
            bool visible = false;
            for (const auto id : source.member_ids) {
                if (const Officer* officer = memory_.find_officer(id)) {
                    group.members.push_back(officer);
                    visible = visible || matches_filter(*officer);
                }
            }
            if (visible && group.members.size() >= 2) {
                for (const auto* officer : group.members) {
                    if (listed.insert(officer->id).second) rows.push_back(officer);
                }
                grouped_rows.push_back(std::move(group));
            }
        };
        for (const auto& group : oath_groups_) add_group(group, false);
        for (const auto& group : snapshot_spouse_groups_) add_group(group, true);
    } else if (!city_management_view_ && !governor_management_view_) {
        for (const auto& officer : memory_.officers()) {
            if (matches_filter(officer)) {
                rows.push_back(&officer);
            }
        }
    }
    rows_cache_key_ = std::move(rows_key);
    rows_need_sort_ = true;
    }

    // 普通相生数量在刷新快照时统一计算，不随重绘重复统计。
    auto& affinity_counts = snapshot_affinity_counts_;
    const auto& existing_affinity_pairs = snapshot_affinity_pairs_;

    // 表格允许调整列宽、拖换列、隐藏列和多列排序；ScrollY 让表头固定。
    if (!city_management_view_ && !governor_management_view_) {
        const ImGuiTableFlags flags =
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
            ImGuiTableFlags_Reorderable | ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable |
            ImGuiTableFlags_SortMulti | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
        const float table_height = std::max(1.0F, ImGui::GetContentRegionAvail().y);
        const int officer_column_count = relation_circle_view_ ? 15 : 13;
        const bool relation_management = pair_view || oath_view_;
        if (ImGui::BeginTable(
                relation_management ? "relationship_officers" : "officers",
                officer_column_count, flags, ImVec2(0.0F, table_height))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn(
                relation_management ? "选择 / 分配" : "选择",
                ImGuiTableColumnFlags_NoSort | ImGuiTableColumnFlags_WidthFixed,
                relation_management ? ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.x +
                                          ImGui::CalcTextSize("已移除").x + ui::scaled(6.0F)
                                    : ui::scaled(54.0F),
                kColumnSelect);
            ImGui::TableSetupColumn(
                parent_view_ ? "父母 / 子女" : affinity_view_ ? "主武将 / 相生武将" : "武将",
                relation_circle_view_ ? ImGuiTableColumnFlags_None
                                      : ImGuiTableColumnFlags_DefaultSort,
                relation_management ? 2.5F : 1.7F,
                kColumnName);
            if (relation_circle_view_) {
                ImGui::TableSetupColumn(
                    "类型", ImGuiTableColumnFlags_None, 0.9F, kColumnRelationType);
                ImGui::TableSetupColumn(
                    "关系值",
                    ImGuiTableColumnFlags_DefaultSort |
                        ImGuiTableColumnFlags_PreferSortDescending,
                    0.7F,
                    kColumnRelationshipValue);
            }
            ImGui::TableSetupColumn(
                "历史阵营", ImGuiTableColumnFlags_None, 1.35F,
                kColumnHistoricalFaction);
            ImGui::TableSetupColumn("所属阵营", ImGuiTableColumnFlags_None, 1.6F, kColumnFaction);
            ImGui::TableSetupColumn("城市", ImGuiTableColumnFlags_None, 0.9F, kColumnCity);
            ImGui::TableSetupColumn(
                "相性", ImGuiTableColumnFlags_PreferSortDescending, 0.6F, kColumnCompatibility);
            ImGui::TableSetupColumn(
                "关系", ImGuiTableColumnFlags_PreferSortDescending, 0.6F, kColumnRelations);
            ImGui::TableSetupColumn(
                "奇才", ImGuiTableColumnFlags_NoSort, 1.4F, kColumnTalent);
            ImGui::TableSetupColumn(
                "统", ImGuiTableColumnFlags_PreferSortDescending, 0.6F, kColumnLeadership);
            ImGui::TableSetupColumn(
                "武", ImGuiTableColumnFlags_PreferSortDescending, 0.6F, kColumnMartial);
            ImGui::TableSetupColumn(
                "智", ImGuiTableColumnFlags_PreferSortDescending, 0.6F, kColumnIntelligence);
            ImGui::TableSetupColumn(
                "政", ImGuiTableColumnFlags_PreferSortDescending, 0.6F, kColumnPolitics);
            ImGui::TableSetupColumn(
                "忠", ImGuiTableColumnFlags_PreferSortDescending, 0.6F, kColumnLoyalty);
            ImGui::TableHeadersRow();

            // ImGui 只告诉我们“用户希望如何排序”，实际数据仍由应用自己 std::sort。
            // 多列排序按 Specs 顺序逐项比较；全部相等时用 ID 保证结果稳定可预测。
            if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                if (sort_specs->SpecsCount > 0 && (sort_specs->SpecsDirty || rows_need_sort_)) {
                    const auto ordered_before =
                        [sort_specs](const Officer* left, const Officer* right) {
                            for (int index = 0; index < sort_specs->SpecsCount; ++index) {
                                const ImGuiTableColumnSortSpecs& spec = sort_specs->Specs[index];
                                int compared = compare_officers(*left, *right, spec.ColumnUserID);
                                if (compared == 0) {
                                    continue;
                                }
                                return spec.SortDirection == ImGuiSortDirection_Ascending
                                           ? compared < 0
                                           : compared > 0;
                            }
                            return left->id < right->id;
                        };
                    if (relation_circle_view_) {
                        for (auto& circle : relation_circle_rows) {
                            std::sort(
                                circle.members.begin(), circle.members.end(),
                                [sort_specs](const RelationCircleRow& left,
                                             const RelationCircleRow& right) {
                                    for (int index = 0; index < sort_specs->SpecsCount; ++index) {
                                        const auto& spec = sort_specs->Specs[index];
                                        int compared = 0;
                                        if (spec.ColumnUserID == kColumnRelationType) {
                                            compared = relation_circle_type_rank(
                                                           left.member->type) -
                                                       relation_circle_type_rank(
                                                           right.member->type);
                                        } else if (spec.ColumnUserID ==
                                                   kColumnRelationshipValue) {
                                            compared = left.member->relationship_value -
                                                       right.member->relationship_value;
                                        } else {
                                            compared = compare_officers(
                                                *left.officer, *right.officer,
                                                spec.ColumnUserID);
                                        }
                                        if (compared == 0) {
                                            continue;
                                        }
                                        return spec.SortDirection ==
                                                       ImGuiSortDirection_Ascending
                                                   ? compared < 0
                                                   : compared > 0;
                                    }
                                    return left.officer->id < right.officer->id;
                                });
                        }
                    } else if (pair_view) {
                        for (auto& group : affinity_rows) {
                            std::sort(group.related.begin(), group.related.end(), ordered_before);
                        }
                    } else if (oath_view_) {
                        for (auto& group : grouped_rows) {
                            std::sort(group.members.begin(), group.members.end(), ordered_before);
                        }
                    } else {
                        std::sort(rows.begin(), rows.end(), ordered_before);
                    }
                    sort_specs->SpecsDirty = false;
                    rows_need_sort_ = true; // 排序改变后重新应用已选置顶。
                }
            }
            // 从关系页带回的勾选项需要排在普通列表最前。stable_partition 只把
            // 已选/未选分区，不破坏各区内部刚刚得到的属性排序顺序。
            if (!relation_circle_view_ && !pair_view && !oath_view_ &&
                !selected_.empty() && rows_need_sort_) {
                std::stable_partition(rows.begin(), rows.end(), [&](const Officer* officer) {
                    return selected_.contains(officer->id);
                });
            }
            rows_need_sort_ = false;

            // 三种页面共用信息列，集中在 lambda 中可以避免复制粘贴后某一页
            // 漏改。relation_label 用于显示“自己 / 主武将 / 相生武将”等灰色说明。
            const auto render_officer_columns = [&](const Officer& officer,
                                                    const char* relation_label,
                                                    const RelationCircleMember* circle_member,
                                                    bool excluded = false,
                                                    bool partial = false) {
                // 在复选框旁固定显示状态，武将名再长也不会挤掉标记。整组仅部分
                // 移除时保留主行底色，以免把其他子项误认为也已移除。
                if (excluded || partial) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_CellBg,
                        partial ? IM_COL32(145, 90, 12, 255) : ImGui::GetColorU32(exclusion_color), 0);
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(1, 1, 1, 1), "%s", partial ? "部分" : "已移除");
                    if (ImGui::IsItemHovered()) {
                        ImGui::SetTooltip("%s", partial ? "仅下方标记为已移除的关系不参与分配。"
                                                        : "仅智能分配忽略此关系，游戏关系不变。");
                    }
                }
                if (excluded) {
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(255, 221, 188, 255));
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.40F, 0.14F, 0.045F, 1.0F));
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(officer.name.c_str());
                if (officer.is_player) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("自己");
                }
                if (relation_label && relation_label[0] != '\0') {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", relation_label);
                }
                if (ImGui::BeginItemTooltip()) {
                    ImGui::Text("ID %u", static_cast<unsigned>(officer.id));
                    ImGui::EndTooltip();
                }
                const int circle_column_offset = circle_member ? 2 : 0;
                if (circle_member) {
                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextUnformatted(relation_circle_type_label(circle_member->type));
                    ImGui::TableSetColumnIndex(3);
                    ImGui::Text("%d", circle_member->relationship_value);
                }
                ImGui::TableSetColumnIndex(2 + circle_column_offset);
                ImGui::TextUnformatted(officer.historical_faction.c_str());
                ImGui::TableSetColumnIndex(3 + circle_column_offset);
                ImGui::TextUnformatted(officer.faction.c_str());
                ImGui::TableSetColumnIndex(4 + circle_column_offset);
                ImGui::TextUnformatted(officer.city.empty() ? "—" : officer.city.c_str());
                ImGui::TableSetColumnIndex(5 + circle_column_offset);
                ImGui::Text("%u", static_cast<unsigned>(officer.compatibility));
                if (ImGui::BeginItemTooltip()) {
                    ImGui::TextUnformatted(
                        "隐藏相性范围为 0～149；它是环形坐标，所以 0 与 149 的距离为 "
                        "1。\n"
                        "此数值表示天生合拍程度，不代表两人已经建立相生关系。");
                    ImGui::EndTooltip();
                }
                ImGui::TableSetColumnIndex(6 + circle_column_offset);
                if (officer.relation_count == 0) {
                    ImGui::TextDisabled("—");
                } else if (pair_view || oath_view_) {
                    ImGui::Text("%zu", officer.relation_count);
                } else {
                    const std::string count =
                        std::to_string(officer.relation_count) + "##relation_count";
                    if (ImGui::TextLink(count.c_str())) {
                        relation_list_officer_id_ = officer.id;
                        open_relation_list_popup = true;
                    }
                }
                ImGui::TableSetColumnIndex(7 + circle_column_offset);
                const std::string talent_label = officer_talent_label(officer);
                if (talent_label.empty()) {
                    ImGui::TextDisabled("—");
                } else {
                    ImGui::TextUnformatted(talent_label.c_str());
                }
                ImGui::TableSetColumnIndex(8 + circle_column_offset);
                ImGui::Text("%u", static_cast<unsigned>(officer.leadership));
                ImGui::TableSetColumnIndex(9 + circle_column_offset);
                ImGui::Text("%u", static_cast<unsigned>(officer.martial));
                ImGui::TableSetColumnIndex(10 + circle_column_offset);
                ImGui::Text("%u", static_cast<unsigned>(officer.intelligence));
                ImGui::TableSetColumnIndex(11 + circle_column_offset);
                ImGui::Text("%u", static_cast<unsigned>(officer.politics));
                ImGui::TableSetColumnIndex(12 + circle_column_offset);
                ImGui::Text("%u", static_cast<unsigned>(officer.loyalty));
                if (excluded) ImGui::PopStyleColor();
            };

            // PushID 用武将 ID 建立独立控件命名空间。所有复选框可继续叫
            // `##selected`，ImGui 内部仍能区分每一行；PopID 必须成对出现。
            const auto render_officer = [&](const Officer& officer) {
                ImGui::PushID(static_cast<int>(officer.id));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                bool checked = selected_.contains(officer.id);
                if (ImGui::Checkbox("##selected", &checked)) {
                    if (checked) {
                        selected_.insert(officer.id);
                    } else {
                        selected_.erase(officer.id);
                    }
                }
                render_officer_columns(officer, nullptr, nullptr,
                    oath_view_ && exclusions.oath_members.contains(officer.id));
                ImGui::PopID();
            };

            // 关系圈是筛选后重算的结果；无归属圈即使只有一人也照常显示。
            if (relation_circle_view_) {
                for (std::size_t circle_index = 0;
                     circle_index < relation_circle_rows.size(); ++circle_index) {
                    const auto& circle = relation_circle_rows[circle_index];
                    const char* circle_kind = circle.unassigned
                                                  ? "无归属圈"
                                              : circle.historical_only
                                                  ? "历史阵营圈"
                                                  : "硬关系圈";
                    std::string title = std::string(circle_kind);
                    if (!circle.unassigned) {
                        title += " " + std::to_string(circle_index + 1);
                    }
                    title += "  ·  " + std::to_string(circle.members.size()) + " 人";
                    if (circle.historical_only && !circle.members.empty()) {
                        title += "  ·  " +
                                 circle.members.front().officer->historical_faction;
                    }
                    ImGui::PushID("relation_circle");
                    ImGui::PushID(static_cast<int>(circle_index));
                    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
                    ImGui::TableSetBgColor(
                        ImGuiTableBgTarget_RowBg0,
                        circle.unassigned ? IM_COL32(238, 238, 238, 255)
                        : circle.historical_only ? IM_COL32(234, 238, 226, 255)
                                                 : IM_COL32(224, 232, 240, 255));
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Selectable(
                        title.c_str(), false,
                        ImGuiSelectableFlags_SpanAllColumns |
                            ImGuiSelectableFlags_AllowOverlap);
                    for (const auto& member : circle.members) {
                        ImGui::PushID(static_cast<int>(member.officer->id));
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        bool checked = selected_.contains(member.officer->id);
                        if (ImGui::Checkbox("##selected", &checked)) {
                            if (checked) {
                                selected_.insert(member.officer->id);
                            } else {
                                selected_.erase(member.officer->id);
                            }
                        }
                        render_officer_columns(
                            *member.officer, nullptr, member.member);
                        ImGui::PopID();
                    }
                    ImGui::PopID();
                    ImGui::PopID();
                }
            // 相生视图：标题展示“主武将 - 已用格/上限”，主武将复选框选择本组
            // 全部关系，子行复选框只选择一对。相同 pair key 在其他组会同步勾选。
            } else if (pair_view) {
                for (std::size_t group_index = 0; group_index < affinity_rows.size();
                     ++group_index) {
                    const auto& group = affinity_rows[group_index];
                    ImGui::PushID("affinity_group");
                    ImGui::PushID(static_cast<int>(group.primary->id));

                    const auto primary_affinity_count =
                        parent_view_ ? 0U : affinity_counts[group.primary->id];
                    const bool father = parent_view_ &&
                        group.related.front()->father_address == group.primary->address;
                    const std::string title = parent_view_
                        ? group.primary->name + (father ? " · 父亲 · " : " · 母亲 · ") +
                          std::to_string(group.related.size()) + " 名子女"
                        : group.primary->name + " - " + std::to_string(primary_affinity_count) +
                          "/" + std::to_string(group.primary->affinity_capacity());
                    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(224, 232, 240, 255));
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Selectable(
                        title.c_str(),
                        false,
                        ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
                    if (affinity_view_) {
                        ImGui::TableSetColumnIndex(10);
                        const bool primary_full =
                            primary_affinity_count >=
                            static_cast<std::size_t>(group.primary->affinity_capacity());
                        ImGui::BeginDisabled(primary_full);
                        // 弹窗候选人由内存层先按动态仇敌/现有金兰配偶等规则过滤；UI
                        // 再提供搜索、阵营和容量提示。主武将相生栏已满时禁止打开。
                        if (ImGui::SmallButton("+ 添加相生")) {
                            std::vector<std::uint16_t> candidate_ids;
                            OperationResult result =
                                memory_.read_affinity_candidates(group.primary->id, candidate_ids, true);
                            if (result.ok) {
                                reset_affinity_add();
                                affinity_add_primary_id_ = group.primary->id;
                                affinity_add_candidates_.insert(
                                    candidate_ids.begin(), candidate_ids.end());
                                open_affinity_add_popup = true;
                            }
                            set_status(std::move(result));
                        }
                        ImGui::EndDisabled();
                        if (primary_full && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                            ImGui::SetTooltip(
                                "%s的相生栏已满（%zu/%d）。",
                                group.primary->name.c_str(),
                                primary_affinity_count,
                                group.primary->affinity_capacity());
                        }
                    }

                    std::vector<std::uint32_t> group_keys;
                    group_keys.reserve(group.related.size());
                    bool all_selected = true;
                    for (const Officer* related : group.related) {
                        const auto key = relation_pair_key(group.primary->id, related->id);
                        group_keys.push_back(key);
                        all_selected = all_selected && selected_pairs_.contains(key);
                    }
                    ImGui::PushID("primary");
                    ImGui::TableNextRow();
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(243, 239, 222, 255));
                    ImGui::TableSetColumnIndex(0);
                    bool select_group = all_selected;
                    if (ImGui::Checkbox("##select_group", &select_group)) {
                        for (const auto key : group_keys) {
                            if (select_group) {
                                selected_pairs_.insert(key);
                            } else {
                                selected_pairs_.erase(key);
                            }
                        }
                    }
                    const std::string primary_label = parent_view_ ? (father ? "父亲" : "母亲") :
                        "主武将 · " + std::to_string(group.related.size()) + " 相生";
                    const auto removed_count = static_cast<std::size_t>(
                        std::count_if(group_keys.begin(), group_keys.end(),
                            [&](auto key) { return excluded_pairs.contains(key); }));
                    const bool all_removed = removed_count == group_keys.size();
                    render_officer_columns(*group.primary, primary_label.c_str(), nullptr,
                                           all_removed, removed_count > 0 && !all_removed);
                    ImGui::PopID();

                    for (const Officer* related : group.related) {
                        ImGui::PushID(static_cast<int>(related->id));
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        const auto key = relation_pair_key(group.primary->id, related->id);
                        bool checked = selected_pairs_.contains(key);
                        if (ImGui::Checkbox("##selected_pair", &checked)) {
                            if (checked) {
                                selected_pairs_.insert(key);
                            } else {
                                selected_pairs_.erase(key);
                            }
                        }
                        render_officer_columns(*related, parent_view_ ? "子女" : "相生武将",
                                               nullptr, excluded_pairs.contains(key));
                        ImGui::PopID();
                    }
                    ImGui::PopID();
                    ImGui::PopID();
                }
            } else if (oath_view_) {
                // 金兰成员保留移出选择；配偶组只展示，避免“移出金兰”误操作。
                std::size_t oath_number = 0, spouse_number = 0;
                for (std::size_t group_index = 0; group_index < grouped_rows.size(); ++group_index) {
                    const auto& group = grouped_rows[group_index];
                    const auto number = group.spouse ? ++spouse_number : ++oath_number;
                    std::string title = std::string(group.spouse ? "配偶组 " : "金兰组 ") +
                        std::to_string(number) + "  ·  " + std::to_string(group.members.size()) + " 人  ·  ";
                    for (std::size_t i = 0; i < group.members.size(); ++i) {
                        if (i) title += "、";
                        title += group.members[i]->name;
                    }
                    ImGui::PushID(static_cast<int>(group_index));
                    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, group.spouse
                        ? IM_COL32(244, 228, 234, 255) : IM_COL32(224, 232, 240, 255));
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Selectable(title.c_str(), false,
                        ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
                    for (const Officer* officer : group.members) {
                        if (group.spouse) {
                            ImGui::PushID(static_cast<int>(officer->id));
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextDisabled("—");
                            render_officer_columns(*officer, nullptr, nullptr);
                            ImGui::PopID();
                        } else {
                            render_officer(*officer);
                        }
                    }
                    ImGui::PopID();
                }
            } else {
                // 普通列表可能有数百行。ImGuiListClipper 只生成当前滚动区域可见行，
                // 大幅减少每帧控件数量；关系页有额外组标题，故没有直接使用 clipper。
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(rows.size()));
                while (clipper.Step()) {
                    for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                        render_officer(*rows[static_cast<std::size_t>(index)]);
                    }
                }
            }
            ImGui::EndTable();
        }
    }

    // 主武将列表和城市人员表复用同一套关系明细。popup_name 不同，使后者
    // 能作为城市人员窗口的子弹窗打开，关闭时仍回到原来的城市人员表。
    const auto render_relation_list_popup = [&](const char* popup_name,
                                                bool open_popup,
                                                std::uint16_t& officer_id) {
        if (open_popup) {
            ImGui::OpenPopup(popup_name);
        }
        ImGui::SetNextWindowSize(
            ImVec2(ui::scaled(900.0F), ui::scaled(440.0F)), ImGuiCond_Appearing);
        bool keep_relation_list_open = true;
        if (ImGui::BeginPopupModal(
                popup_name, &keep_relation_list_open, ImGuiWindowFlags_NoSavedSettings)) {
            const Officer* primary = memory_.find_officer(officer_id);
            if (!primary) {
                ImGui::TextUnformatted("武将数据已经失效，请关闭后刷新。");
            } else {
                ImGui::Text("%s的关系（%zu）", primary->name.c_str(), primary->relation_count);
                ImGui::Separator();
                struct RelationListRow {
                    OfficerRelationType type{};
                    const Officer* related{};
                };
                std::vector<RelationListRow> relation_rows;
                relation_rows.reserve(primary->relations.size());
                for (const auto& relation : primary->relations) {
                    if (const Officer* related = memory_.find_officer(relation.related_id)) {
                        relation_rows.push_back({relation.type, related});
                    }
                }

                const ImGuiTableFlags relation_list_flags =
                    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                    ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable | ImGuiTableFlags_SortMulti |
                    ImGuiTableFlags_SizingStretchProp;
                const float relation_table_height = std::max(
                    ui::scaled(180.0F),
                    ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing());
                if (ImGui::BeginTable(
                        "relation_list_table",
                        8,
                        relation_list_flags,
                        ImVec2(0.0F, relation_table_height))) {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    ImGui::TableSetupColumn(
                        "关系", ImGuiTableColumnFlags_DefaultSort, 0.8F, kColumnRelationType);
                    ImGui::TableSetupColumn("武将", ImGuiTableColumnFlags_None, 1.25F, kColumnName);
                    ImGui::TableSetupColumn(
                        "所属阵营", ImGuiTableColumnFlags_None, 1.5F, kColumnFaction);
                    ImGui::TableSetupColumn("城市", ImGuiTableColumnFlags_None, 0.9F, kColumnCity);
                    ImGui::TableSetupColumn(
                        "统", ImGuiTableColumnFlags_PreferSortDescending, 0.5F, kColumnLeadership);
                    ImGui::TableSetupColumn(
                        "武", ImGuiTableColumnFlags_PreferSortDescending, 0.5F, kColumnMartial);
                    ImGui::TableSetupColumn(
                        "智",
                        ImGuiTableColumnFlags_PreferSortDescending,
                        0.5F,
                        kColumnIntelligence);
                    ImGui::TableSetupColumn(
                        "政", ImGuiTableColumnFlags_PreferSortDescending, 0.5F, kColumnPolitics);
                    ImGui::TableHeadersRow();

                    if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                        if (sort_specs->SpecsCount > 0) {
                            std::sort(
                                relation_rows.begin(),
                                relation_rows.end(),
                                [sort_specs](
                                    const RelationListRow& left, const RelationListRow& right) {
                                    for (int index = 0; index < sort_specs->SpecsCount; ++index) {
                                        const auto& spec = sort_specs->Specs[index];
                                        int compared = 0;
                                        if (spec.ColumnUserID == kColumnRelationType) {
                                            compared =
                                                std::string_view(relation_type_label(left.type))
                                                    .compare(relation_type_label(right.type));
                                        } else {
                                            compared = compare_officers(
                                                *left.related, *right.related, spec.ColumnUserID);
                                        }
                                        if (compared == 0) {
                                            continue;
                                        }
                                        return spec.SortDirection == ImGuiSortDirection_Ascending
                                                   ? compared < 0
                                                   : compared > 0;
                                    }
                                    if (left.type != right.type) {
                                        return left.type < right.type;
                                    }
                                    return left.related->id < right.related->id;
                                });
                            sort_specs->SpecsDirty = false;
                        }
                    }

                    for (const auto& row : relation_rows) {
                        ImGui::PushID(static_cast<int>(row.related->id));
                        ImGui::PushID(static_cast<int>(row.type));
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextUnformatted(relation_type_label(row.type));
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextUnformatted(row.related->name.c_str());
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextUnformatted(row.related->faction.c_str());
                        ImGui::TableSetColumnIndex(3);
                        ImGui::TextUnformatted(
                            row.related->city.empty() ? "—" : row.related->city.c_str());
                        ImGui::TableSetColumnIndex(4);
                        ImGui::Text("%u", static_cast<unsigned>(row.related->leadership));
                        ImGui::TableSetColumnIndex(5);
                        ImGui::Text("%u", static_cast<unsigned>(row.related->martial));
                        ImGui::TableSetColumnIndex(6);
                        ImGui::Text("%u", static_cast<unsigned>(row.related->intelligence));
                        ImGui::TableSetColumnIndex(7);
                        ImGui::Text("%u", static_cast<unsigned>(row.related->politics));
                        ImGui::PopID();
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
            }
            if (ImGui::Button("关闭")) {
                officer_id = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (!keep_relation_list_open) {
            officer_id = 0;
        }
    };
    // OpenPopup 只负责发出“本帧打开”的请求；真正内容必须每帧放在
    // BeginPopupModal/EndPopup 中。布尔 keep_affinity_add_open 让标题栏 X 可关闭。
    const char* affinity_add_title = affinity_add_new_circle_
                                        ? "添加相生圈###affinity_add"
                                        : "添加相生###affinity_add";
    if (open_affinity_add_popup) {
        ImGui::OpenPopup(affinity_add_title);
    }
    ImGui::SetNextWindowSize(ImVec2(ui::scaled(820.0F), ui::scaled(570.0F)), ImGuiCond_Appearing);
    bool keep_affinity_add_open = true;
    if (ImGui::BeginPopupModal(affinity_add_title, &keep_affinity_add_open,
            ImGuiWindowFlags_NoSavedSettings)) {
        const bool selecting_primary = affinity_add_selecting_primary_;
        const Officer* primary = affinity_add_primary_id_
                                     ? memory_.find_officer(*affinity_add_primary_id_)
                                     : nullptr;
        // 新建圈尚未选择主武将是正常状态；已选主武将失效则禁止写入。
        if (!memory_.attached() || (!selecting_primary && !primary)) {
            ImGui::TextUnformatted("主武将数据已经失效，请关闭后刷新相生列表。");
            if (ImGui::Button("关闭")) {
                reset_affinity_add();
                ImGui::CloseCurrentPopup();
            }
        } else {
            if (selecting_primary) {
                ImGui::TextUnformatted("先选择一名主武将，再选择要与其建立相生的武将。");
                ImGui::TextDisabled("没有现有相生的武将也可选择；相生栏已满者不可选。");
            } else {
                const std::size_t primary_count = affinity_counts[primary->id];
                ImGui::Text("主武将：%s", primary->name.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled("所属 %s  ·  当前相生 %zu/%d", primary->faction.c_str(),
                                    primary_count, primary->affinity_capacity());
                if (affinity_add_new_circle_) {
                    ImGui::SameLine();
                    if (ImGui::Button("更换主武将")) {
                        affinity_add_selecting_primary_ = true;
                        affinity_add_selected_.clear();
                        affinity_add_filter_[0] = '\0';
                        const Officer* player = memory_.player_officer();
                        affinity_add_faction_ = player ? player->faction : std::string{};
                    }
                }

                // 默认只连主武将与候选人；交叉模式才连接候选人之间的关系。
                ImGui::Checkbox("交叉相生", &affinity_add_cross_);
                help_marker("默认关闭：只建立主武将与每名所选武将的相生。勾选后，所选武将彼此之间也会两"
                            "两建立相生，等同于武将列表中的“设为交叉相生”。成功建立的双方都会设为敬爱，"
                            "原有宿命厌恶会自动转换为相生。");
                ImGui::SameLine();
                ImGui::TextDisabled(affinity_add_cross_ ? "主武将和所有已选武将两两相生"
                                        : "仅给主武将添加相生");
            }

            ImGui::SeparatorText(selecting_primary ? "1. 选择主武将（单选）"
                                                  : "2. 选择相生武将（多选）");
            ImGui::SetNextItemWidth(ui::scaled(230.0F));
            ImGui::InputTextWithHint("##affinity_add_filter", "搜索武将 / 阵营 / ID",
                                     affinity_add_filter_, sizeof(affinity_add_filter_));
            ImGui::SameLine();
            ImGui::TextUnformatted("阵营");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ui::scaled(180.0F));
            const char* add_faction_preview =
                affinity_add_faction_.empty() ? "全部阵营" : affinity_add_faction_.c_str();
            if (ImGui::BeginCombo("##affinity_add_faction", add_faction_preview)) {
                if (ImGui::Selectable("全部阵营", affinity_add_faction_.empty())) {
                    affinity_add_faction_.clear();
                }
                std::vector<std::string> factions;
                factions.reserve(32);
                for (const auto& officer : memory_.officers()) {
                    if (!officer.faction.empty()) {
                        factions.push_back(officer.faction);
                    }
                }
                std::sort(factions.begin(), factions.end());
                factions.erase(std::unique(factions.begin(), factions.end()), factions.end());
                for (const auto& faction : factions) {
                    if (ImGui::Selectable(faction.c_str(), affinity_add_faction_ == faction)) {
                        affinity_add_faction_ = faction;
                    }
                }
                ImGui::EndCombo();
            }

            // 选主武将时从全部有效武将中筛选，不依赖现有相生分组。
            // 选相生武将时复用内存层的冲突过滤；保存时仍对整批精确校验。
            const std::string add_needle = ascii_lower(affinity_add_filter_);
            std::vector<const Officer*> candidates;
            candidates.reserve(memory_.officers().size());
            for (const auto& officer : memory_.officers()) {
                if (!selecting_primary &&
                    (!affinity_add_candidates_.contains(officer.id) || officer.id == primary->id ||
                     existing_affinity_pairs.contains(relation_pair_key(primary->id, officer.id)))) {
                    continue;
                }
                if (!affinity_add_faction_.empty() && officer.faction != affinity_add_faction_) {
                    continue;
                }
                if (!add_needle.empty() &&
                    ascii_lower(officer.name).find(add_needle) == std::string::npos &&
                    ascii_lower(officer.faction).find(add_needle) == std::string::npos &&
                    std::to_string(officer.id).find(add_needle) == std::string::npos) {
                    continue;
                }
                candidates.push_back(&officer);
            }
            std::sort(candidates.begin(), candidates.end(),
                      [](const Officer* left, const Officer* right) {
                    if (left->faction != right->faction) {
                        return left->faction < right->faction;
                    }
                    if (left->name != right->name) {
                        return left->name < right->name;
                    }
                    return left->id < right->id;
                });

            if (!selecting_primary) {
                ImGui::SameLine();
                if (ImGui::Button("选择当前结果")) {
                    for (const Officer* candidate : candidates) {
                        if (affinity_counts[candidate->id] <
                            static_cast<std::size_t>(candidate->affinity_capacity())) {
                            affinity_add_selected_.insert(candidate->id);
                        }
                    }
                }
                ImGui::SameLine();
                if (ImGui::Button("清空")) {
                    affinity_add_selected_.clear();
                }
            }

            const float candidate_table_height =
                std::max(ui::scaled(120.0F), ImGui::GetContentRegionAvail().y - ui::scaled(76.0F));
            const ImGuiTableFlags candidate_flags =
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_Resizable | ImGuiTableFlags_Sortable |
                ImGuiTableFlags_SortMulti;
            // 弹窗候选表也支持点击任意属性列排序，包括“相生栏”列。
            if (ImGui::BeginTable(selecting_primary ? "affinity_add_primaries"
                                                   : "affinity_add_candidates", 11, candidate_flags,
                    ImVec2(0.0F, candidate_table_height))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn(
                    "选择", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoSort,
                    ui::scaled(54.0F), kColumnSelect);
                ImGui::TableSetupColumn("武将", ImGuiTableColumnFlags_DefaultSort, 1.5F,
                                        kColumnName);
                ImGui::TableSetupColumn("所属阵营", ImGuiTableColumnFlags_None, 1.6F,
                                        kColumnFaction);
                ImGui::TableSetupColumn("历史阵营", ImGuiTableColumnFlags_None, 1.3F,
                                        kColumnHistoricalFaction);
                ImGui::TableSetupColumn("相性", ImGuiTableColumnFlags_PreferSortDescending, 0.6F,
                                        kColumnCompatibility);
                ImGui::TableSetupColumn("相生栏", ImGuiTableColumnFlags_PreferSortAscending, 0.8F,
                    kColumnAffinitySlots);
                ImGui::TableSetupColumn("统", ImGuiTableColumnFlags_PreferSortDescending, 0.5F,
                    kColumnLeadership);
                ImGui::TableSetupColumn("武", ImGuiTableColumnFlags_PreferSortDescending, 0.5F,
                    kColumnMartial);
                ImGui::TableSetupColumn("智", ImGuiTableColumnFlags_PreferSortDescending, 0.5F,
                    kColumnIntelligence);
                ImGui::TableSetupColumn("政", ImGuiTableColumnFlags_PreferSortDescending, 0.5F,
                    kColumnPolitics);
                ImGui::TableSetupColumn("魅力", ImGuiTableColumnFlags_PreferSortDescending, 0.65F,
                    kColumnCharisma);
                ImGui::TableHeadersRow();

                // 相生栏先比较已用数；相等时比较上限。其他列复用 compare_officers。
                if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                    if (sort_specs->SpecsCount > 0) {
                        const auto affinity_count_for = [&](std::uint16_t id) {
                            const auto found = affinity_counts.find(id);
                            return found == affinity_counts.end() ? std::size_t{0} : found->second;
                        };
                        std::sort(candidates.begin(), candidates.end(),
                            [&](const Officer* left, const Officer* right) {
                                      for (int sort_index = 0; sort_index < sort_specs->SpecsCount;
                                     ++sort_index) {
                                    const ImGuiTableColumnSortSpecs& spec =
                                        sort_specs->Specs[sort_index];
                                    int compared = 0;
                                    if (spec.ColumnUserID == kColumnAffinitySlots) {
                                        const auto left_count = affinity_count_for(left->id);
                                              const auto right_count =
                                                  affinity_count_for(right->id);
                                        if (left_count != right_count) {
                                            compared = left_count < right_count ? -1 : 1;
                                        } else if (left->affinity_capacity() !=
                                                   right->affinity_capacity()) {
                                            compared = left->affinity_capacity() <
                                                               right->affinity_capacity()
                                                           ? -1
                                                           : 1;
                                        }
                                    } else {
                                              compared = compare_officers(*left, *right,
                                                                          spec.ColumnUserID);
                                    }
                                    if (compared == 0) {
                                        continue;
                                    }
                                          return spec.SortDirection == ImGuiSortDirection_Ascending
                                               ? compared < 0
                                               : compared > 0;
                                }
                                return left->id < right->id;
                            });
                        sort_specs->SpecsDirty = false;
                    }
                }

                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(candidates.size()));
                while (clipper.Step()) {
                    for (int index = clipper.DisplayStart; index < clipper.DisplayEnd; ++index) {
                        const Officer& candidate = *candidates[static_cast<std::size_t>(index)];
                        const std::size_t count = affinity_counts[candidate.id];
                        const bool full =
                            count >= static_cast<std::size_t>(candidate.affinity_capacity());
                        ImGui::PushID(static_cast<int>(candidate.id));
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        ImGui::BeginDisabled(full);
                        if (selecting_primary) {
                            if (ImGui::RadioButton("##primary_selected",
                                    affinity_add_primary_id_ == candidate.id)) {
                                affinity_add_primary_id_ = candidate.id;
                            }
                        } else {
                            bool checked = affinity_add_selected_.contains(candidate.id);
                            if (ImGui::Checkbox("##add_selected", &checked)) {
                                if (checked) {
                                    affinity_add_selected_.insert(candidate.id);
                                } else {
                                    affinity_add_selected_.erase(candidate.id);
                                }
                            }
                        }
                        ImGui::EndDisabled();
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextUnformatted(candidate.name.c_str());
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextUnformatted(candidate.faction.c_str());
                        ImGui::TableSetColumnIndex(3);
                        ImGui::TextUnformatted(candidate.historical_faction.empty()
                                                   ? "—" : candidate.historical_faction.c_str());
                        ImGui::TableSetColumnIndex(4);
                        ImGui::Text("%u", static_cast<unsigned>(candidate.compatibility));
                        ImGui::TableSetColumnIndex(5);
                        if (full) {
                            ImGui::TextColored(ImVec4(0.72F, 0.18F, 0.14F, 1.0F), "%zu/%d 已满",
                                               count, candidate.affinity_capacity());
                        } else {
                            ImGui::Text("%zu/%d", count, candidate.affinity_capacity());
                        }
                        ImGui::TableSetColumnIndex(6);
                        ImGui::Text("%u", static_cast<unsigned>(candidate.leadership));
                        ImGui::TableSetColumnIndex(7);
                        ImGui::Text("%u", static_cast<unsigned>(candidate.martial));
                        ImGui::TableSetColumnIndex(8);
                        ImGui::Text("%u", static_cast<unsigned>(candidate.intelligence));
                        ImGui::TableSetColumnIndex(9);
                        ImGui::Text("%u", static_cast<unsigned>(candidate.politics));
                        ImGui::TableSetColumnIndex(10);
                        ImGui::Text("%u", static_cast<unsigned>(candidate.charisma));
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }

            if (selecting_primary) {
                // 单选可能刚在本帧改变，重新按 ID 获取，不沿用帧首的 primary。
                const Officer* chosen = affinity_add_primary_id_
                                            ? memory_.find_officer(*affinity_add_primary_id_)
                                            : nullptr;
                ImGui::Text("已选主武将：%s", chosen ? chosen->name.c_str() : "未选择");
                ImGui::SameLine();
                ImGui::BeginDisabled(!chosen || affinity_counts[chosen->id] >=
                    static_cast<std::size_t>(chosen->affinity_capacity()));
                if (ImGui::Button("下一步：选择相生武将")) {
                    std::vector<std::uint16_t> candidate_ids;
                    OperationResult result =
                        memory_.read_affinity_candidates(chosen->id, candidate_ids, true);
                    if (result.ok) {
                        affinity_add_candidates_.clear();
                        affinity_add_candidates_.insert(candidate_ids.begin(), candidate_ids.end());
                        affinity_add_selected_.clear();
                        affinity_add_filter_[0] = '\0';
                        const Officer* player = memory_.player_officer();
                        affinity_add_faction_ = player ? player->faction : std::string{};
                        affinity_add_selecting_primary_ = false;
                    }
                    set_status(std::move(result));
                }
                ImGui::EndDisabled();
            } else {
                // 默认新增至多 n 对；交叉模式另加 n*(n-1)/2 对候选人关系。
                const std::size_t selected_count = affinity_add_selected_.size();
                const std::size_t requested_pairs =
                    selected_count + (affinity_add_cross_ && selected_count > 1
                         ? selected_count * (selected_count - 1) / 2
                         : 0);
                ImGui::TextDisabled("已选 %zu 名 · 本次最多建立 %zu 组关系", selected_count,
                    requested_pairs);
                ImGui::SameLine();
                ImGui::BeginDisabled(affinity_add_selected_.empty());
                if (ImGui::Button("保存")) {
                    OperationResult result = after_edit(memory_.add_affinities_to_primary(
                        primary->id, affinity_add_selected_, affinity_add_cross_));
                    if (result.ok) {
                        const OperationResult refreshed =
                            memory_.read_affinity_groups(affinity_groups_);
                        if (!refreshed.ok) {
                            result = {false, "相生已保存，但刷新列表失败：" + refreshed.message};
                        }
                        reset_affinity_add();
                        ImGui::CloseCurrentPopup();
                    }
                    set_status(std::move(result));
                }
                ImGui::EndDisabled();
            }
            ImGui::SameLine();
            if (ImGui::Button("取消")) {
                reset_affinity_add();
                ImGui::CloseCurrentPopup();
            }
            if (!status_ok_) {
                ImGui::PushTextWrapPos(0.0F);
                ImGui::TextColored(ImVec4(0.72F, 0.18F, 0.14F, 1.0F), "%s", status_.c_str());
                ImGui::PopTextWrapPos();
            }
        }
        ImGui::EndPopup();
    }
    // 点击标题栏 X 与“取消”效果一致：丢弃所有未确认选择和过滤条件。
    if (!keep_affinity_add_open) {
        reset_affinity_add();
    }

    render_oath_add_popup(open_oath_add_popup);
    render_spouse_add_popup(open_spouse_add_popup);

    // ------------------------------------------------------------------
    // 管理太守主视图
    // ------------------------------------------------------------------
    if (governor_management_view_) {
        ImGui::PushID("governor_management");
        render_governor_weight_config(
            "governor_score_config", city_management_config_);
        if (ImGui::Button("恢复默认太守权重")) {
            const CityManagementConfig defaults;
            city_management_config_.frontline_governor = defaults.frontline_governor;
            city_management_config_.support_governor = defaults.support_governor;
            city_management_config_.rear_governor = defaults.rear_governor;
        }

        ImGui::SeparatorText("选择城市");
        constexpr std::size_t kGovernorCityPageSize = 10;
        const std::size_t city_page_count = std::max<std::size_t>(
            1, (city_management_cities_.size() + kGovernorCityPageSize - 1) /
                   kGovernorCityPageSize);
        governor_management_city_page_ = std::min(
            governor_management_city_page_, city_page_count - 1);
        const std::size_t city_begin = std::min(
            governor_management_city_page_ * kGovernorCityPageSize,
            city_management_cities_.size());
        const std::size_t city_end = std::min(
            city_begin + kGovernorCityPageSize, city_management_cities_.size());
        const ImGuiTableFlags city_flags =
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
            ImGuiTableFlags_Resizable | ImGuiTableFlags_SizingStretchProp;
        if (ImGui::BeginTable("city_table", 13, city_flags)) {
            ImGui::TableSetupColumn(
                "选择", ImGuiTableColumnFlags_WidthFixed, ui::scaled(54.0F));
            ImGui::TableSetupColumn("城市", ImGuiTableColumnFlags_None, 0.8F);
            ImGui::TableSetupColumn("城市类型", ImGuiTableColumnFlags_None, 0.9F);
            ImGui::TableSetupColumn("重要度", ImGuiTableColumnFlags_None, 0.65F);
            ImGui::TableSetupColumn("现任太守", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("太守历史阵营", ImGuiTableColumnFlags_None, 1.25F);
            ImGui::TableSetupColumn("太守相性", ImGuiTableColumnFlags_None, 0.7F);
            ImGui::TableSetupColumn("现任军师", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("战时军师", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("人数", ImGuiTableColumnFlags_None, 0.65F);
            ImGui::TableSetupColumn("金", ImGuiTableColumnFlags_None, 0.8F);
            ImGui::TableSetupColumn("兵粮", ImGuiTableColumnFlags_None, 0.9F);
            ImGui::TableSetupColumn("士兵", ImGuiTableColumnFlags_None, 1.6F);
            ImGui::TableHeadersRow();

            for (std::size_t index = city_begin; index < city_end; ++index) {
                const auto& city = city_management_cities_[index];
                ImGui::PushID(static_cast<int>(city.id));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                const Officer* city_governor = memory_.find_officer(city.governor_id);
                const bool city_locked = city_governor &&
                    (city_governor->is_player || city_governor->status == 1 ||
                     city_governor->status == 2);
                bool selected = governor_management_city_id_ == city.id;
                if (city_locked && selected) {
                    governor_management_city_id_ = 0;
                    governor_management_officer_id_ = 0;
                    selected = false;
                }
                ImGui::BeginDisabled(city_locked);
                if (ImGui::RadioButton("##selected", selected)) {
                    governor_management_city_id_ = city.id;
                    governor_management_officer_id_ = 0;
                }
                ImGui::EndDisabled();
                if (city_locked &&
                    ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                    ImGui::SetTooltip(
                        city_governor->is_player && city_governor->status != 1 &&
                                city_governor->status != 2
                            ? "玩家本人担任太守的城市不可改任。"
                            : "君主或都督担任太守的城市不可选。"
                    );
                }
                ImGui::TableSetColumnIndex(1);
                ImGui::TextUnformatted(city.name.c_str());
                ImGui::TableSetColumnIndex(2);
                render_city_type(city);
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%u", static_cast<unsigned>(city.importance));
                if (ImGui::BeginItemTooltip()) {
                    ImGui::Text(
                        "友方连接（己方及同盟>3个月）%u + 敌方连接 %u = %u",
                        static_cast<unsigned>(city.friendly_neighbors),
                        static_cast<unsigned>(city.enemy_neighbors),
                        static_cast<unsigned>(city.importance));
                    ImGui::EndTooltip();
                }
                ImGui::TableSetColumnIndex(4);
                ImGui::TextUnformatted(
                    city.governor_name.empty() ? "—" : city.governor_name.c_str());
                ImGui::TableSetColumnIndex(5);
                ImGui::TextUnformatted(
                    city_governor ? city_governor->historical_faction.c_str() : "—");
                ImGui::TableSetColumnIndex(6);
                if (city.compatibility) {
                    ImGui::Text("%u", static_cast<unsigned>(*city.compatibility));
                } else {
                    ImGui::TextDisabled("—");
                }
                ImGui::TableSetColumnIndex(7);
                ImGui::TextUnformatted(
                    city.tactician_name.empty() ? "—" : city.tactician_name.c_str());
                ImGui::TableSetColumnIndex(8);
                render_wartime_tactician(city);
                ImGui::TableSetColumnIndex(9);
                ImGui::Text("%zu", city.officer_count);
                ImGui::TableSetColumnIndex(10);
                ImGui::Text("%u", static_cast<unsigned>(city.gold));
                ImGui::TableSetColumnIndex(11);
                ImGui::Text("%u", static_cast<unsigned>(city.supplies));
                ImGui::TableSetColumnIndex(12);
                render_city_troops(city);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::BeginDisabled(governor_management_city_page_ == 0);
        if (ImGui::Button("上一页")) {
            --governor_management_city_page_;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled(
            "第 %zu / %zu 页 · 每页 10 城",
            governor_management_city_page_ + 1,
            city_page_count);
        ImGui::SameLine();
        ImGui::BeginDisabled(governor_management_city_page_ + 1 >= city_page_count);
        if (ImGui::Button("下一页")) {
            ++governor_management_city_page_;
        }
        ImGui::EndDisabled();

        const auto selected_city = std::find_if(
            city_management_cities_.begin(), city_management_cities_.end(),
            [&](const CityInfo& city) {
                return city.id == governor_management_city_id_;
            });
        if (selected_city == city_management_cities_.end()) {
            governor_management_city_id_ = 0;
            governor_management_officer_id_ = 0;
            ImGui::Spacing();
            ImGui::TextDisabled("请先从上方城市列表中选择一座城市。");
        } else {
            const Officer* player = memory_.player_officer();
            const std::string player_faction = player ? player->faction : std::string{};
            const auto& weights = selected_city->type == CityType::Frontline
                                      ? city_management_config_.frontline_governor
                                  : selected_city->type == CityType::NearFrontline
                                      ? city_management_config_.support_governor
                                      : city_management_config_.rear_governor;
            const int selected_weight_sum = weights.leadership + weights.martial +
                                            weights.intelligence + weights.politics +
                                            weights.charisma;
            const Officer* current_governor =
                memory_.find_officer(selected_city->governor_id);
            const bool target_city_locked =
                current_governor &&
                (current_governor->is_player || current_governor->status != 3);
            const Officer* selected_officer =
                memory_.find_officer(governor_management_officer_id_);
            const auto can_appoint = [](const Officer* officer) {
                return officer && !officer->is_player && officer->status >= 1 &&
                       officer->status <= 7 && officer->status != 1 &&
                       officer->status != 2 && officer->status != 5;
            };

            ImGui::SeparatorText(
                (selected_city->name + "城市选取太守").c_str());
            bool appoint_requested = false;
            ImGui::BeginDisabled(
                !memory_.attached() || target_city_locked ||
                selected_weight_sum <= 0 || !can_appoint(selected_officer));
            if (ImGui::Button("设为太守")) {
                appoint_requested = true;
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (selected_officer) {
                ImGui::TextDisabled("已选：%s", selected_officer->name.c_str());
            } else {
                ImGui::TextDisabled("请在下表单选一名武将");
            }
            if (target_city_locked) {
                ImGui::TextColored(
                    ImVec4(0.78F, 0.16F, 0.13F, 1.0F),
                    "该城现任太守是君主、都督或玩家本人，不能在此处改任。");
            } else if (selected_weight_sum <= 0) {
                ImGui::TextColored(
                    ImVec4(0.78F, 0.16F, 0.13F, 1.0F),
                    "当前城市类型的五项太守权重不能全为0。");
            }

            ImGui::SetNextItemWidth(ui::scaled(230.0F));
            ImGui::InputTextWithHint(
                "##filter", "搜索武将 / 城市 / ID",
                governor_management_filter_, sizeof(governor_management_filter_));
            ImGui::SameLine();
            ImGui::TextUnformatted("阵营");
            ImGui::SameLine();
            ImGui::SetNextItemWidth(ui::scaled(180.0F));
            ImGui::BeginDisabled();
            const std::string faction_preview =
                player_faction.empty() ? "当前势力" : player_faction + " · 当前势力";
            if (ImGui::BeginCombo("##faction_filter", faction_preview.c_str())) {
                ImGui::Selectable(faction_preview.c_str(), true);
                ImGui::EndCombo();
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextUnformatted("城市");
            ImGui::SameLine();
            std::size_t selected_filter_city_count = 0;
            for (const auto& city : city_management_cities_) {
                selected_filter_city_count +=
                    governor_management_city_filter_selected_.contains(city.id) ? 1 : 0;
            }
            const bool all_filter_cities_selected =
                selected_filter_city_count == city_management_cities_.size();
            const std::string city_filter_preview =
                all_filter_cities_selected
                    ? "全部城市"
                    : "已选 " + std::to_string(selected_filter_city_count) + "/" +
                          std::to_string(city_management_cities_.size());
            ImGui::SetNextItemWidth(ui::scaled(170.0F));
            if (ImGui::BeginCombo("##city_filter", city_filter_preview.c_str())) {
                bool select_all = all_filter_cities_selected;
                if (ImGui::Checkbox("全部城市", &select_all)) {
                    governor_management_city_filter_selected_.clear();
                    if (select_all) {
                        for (const auto& city : city_management_cities_) {
                            governor_management_city_filter_selected_.insert(city.id);
                        }
                    }
                }
                ImGui::Separator();
                for (const auto& city : city_management_cities_) {
                    ImGui::PushID(static_cast<int>(city.id));
                    bool city_selected =
                        governor_management_city_filter_selected_.contains(city.id);
                    if (ImGui::Checkbox(city.name.c_str(), &city_selected)) {
                        if (city_selected) {
                            governor_management_city_filter_selected_.insert(city.id);
                        } else {
                            governor_management_city_filter_selected_.erase(city.id);
                        }
                    }
                    ImGui::SameLine();
                    const char* city_type = city.type == CityType::Frontline
                                                ? "前线"
                                            : city.type == CityType::NearFrontline
                                                ? "支援城市"
                                                : "后方";
                    ImGui::TextDisabled("%s", city_type);
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }

            const auto governor_score = [&](const Officer& officer) {
                return calculate_governor_score_x100(officer, weights);
            };
            auto& governor_rows = cached_governor_rows_;
            GovernorRowsKey governor_key{
                memory_.snapshot_revision(), selected_city->id, governor_management_filter_,
                governor_management_city_filter_selected_,
                {weights.leadership, weights.martial, weights.intelligence,
                 weights.politics, weights.charisma}};
            if (!governor_rows_key_ || *governor_rows_key_ != governor_key) {
            std::unordered_set<std::string> selected_city_names;
            selected_city_names.reserve(
                governor_management_city_filter_selected_.size());
            for (const auto& city : city_management_cities_) {
                if (governor_management_city_filter_selected_.contains(city.id)) {
                    selected_city_names.insert(city.name);
                }
            }
            const std::string needle = ascii_lower(governor_management_filter_);
            governor_rows.clear();
            governor_rows.reserve(memory_.officers().size());
            for (const auto& officer : memory_.officers()) {
                if (!player || officer.force_address != player->force_address ||
                    !selected_city_names.contains(officer.city)) {
                    continue;
                }
                if (!needle.empty() &&
                    ascii_lower(officer.name).find(needle) == std::string::npos &&
                    ascii_lower(officer.city).find(needle) == std::string::npos &&
                    std::to_string(officer.id).find(needle) == std::string::npos) {
                    continue;
                }
                governor_rows.push_back(&officer);
            }
            std::stable_sort(
                governor_rows.begin(), governor_rows.end(),
                [&](const Officer* left, const Officer* right) {
                    const int left_score = governor_score(*left);
                    const int right_score = governor_score(*right);
                    if (left_score != right_score) {
                        return left_score > right_score;
                    }
                    return left->id < right->id;
                });
            governor_rows_key_ = std::move(governor_key);
            governor_rows_need_sort_ = true;
            }

            const ImGuiTableFlags officer_flags =
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
                ImGuiTableFlags_Resizable | ImGuiTableFlags_Reorderable |
                ImGuiTableFlags_Hideable | ImGuiTableFlags_Sortable |
                ImGuiTableFlags_SortMulti | ImGuiTableFlags_ScrollY |
                ImGuiTableFlags_SizingStretchProp;
            const float officer_table_height =
                std::max(ui::scaled(240.0F), ImGui::GetContentRegionAvail().y);
            if (ImGui::BeginTable(
                    "officer_table", 14, officer_flags,
                    ImVec2(0.0F, officer_table_height))) {
                ImGui::TableSetupScrollFreeze(0, 1);
                ImGui::TableSetupColumn(
                    "选择", ImGuiTableColumnFlags_NoSort |
                                ImGuiTableColumnFlags_WidthFixed,
                    ui::scaled(54.0F), kColumnSelect);
                ImGui::TableSetupColumn("武将", ImGuiTableColumnFlags_None, 1.4F, kColumnName);
                ImGui::TableSetupColumn(
                    "太守评分",
                    ImGuiTableColumnFlags_DefaultSort |
                        ImGuiTableColumnFlags_PreferSortDescending,
                    0.9F, kColumnGovernorScore);
                ImGui::TableSetupColumn("城市", ImGuiTableColumnFlags_None, 0.9F, kColumnCity);
                ImGui::TableSetupColumn(
                    "身份", ImGuiTableColumnFlags_NoSort, 0.65F);
                ImGui::TableSetupColumn(
                    "历史阵营", ImGuiTableColumnFlags_None, 1.25F,
                    kColumnHistoricalFaction);
                ImGui::TableSetupColumn(
                    "相性", ImGuiTableColumnFlags_PreferSortDescending,
                    0.6F, kColumnCompatibility);
                ImGui::TableSetupColumn(
                    "关系", ImGuiTableColumnFlags_PreferSortDescending,
                    0.6F, kColumnRelations);
                ImGui::TableSetupColumn(
                    "奇才", ImGuiTableColumnFlags_NoSort, 1.4F, kColumnTalent);
                ImGui::TableSetupColumn(
                    "统", ImGuiTableColumnFlags_PreferSortDescending,
                    0.55F, kColumnLeadership);
                ImGui::TableSetupColumn(
                    "武", ImGuiTableColumnFlags_PreferSortDescending,
                    0.55F, kColumnMartial);
                ImGui::TableSetupColumn(
                    "智", ImGuiTableColumnFlags_PreferSortDescending,
                    0.55F, kColumnIntelligence);
                ImGui::TableSetupColumn(
                    "政", ImGuiTableColumnFlags_PreferSortDescending,
                    0.55F, kColumnPolitics);
                ImGui::TableSetupColumn(
                    "忠", ImGuiTableColumnFlags_PreferSortDescending,
                    0.55F, kColumnLoyalty);
                ImGui::TableHeadersRow();

                if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                    if (sort_specs->SpecsCount > 0 &&
                        (sort_specs->SpecsDirty || governor_rows_need_sort_)) {
                        std::sort(
                            governor_rows.begin(), governor_rows.end(),
                            [&](const Officer* left, const Officer* right) {
                                for (int index = 0; index < sort_specs->SpecsCount; ++index) {
                                    const auto& spec = sort_specs->Specs[index];
                                    int compared = 0;
                                    if (spec.ColumnUserID == kColumnGovernorScore) {
                                        compared = governor_score(*left) - governor_score(*right);
                                    } else {
                                        compared = compare_officers(
                                            *left, *right, spec.ColumnUserID);
                                    }
                                    if (compared == 0) {
                                        continue;
                                    }
                                    return spec.SortDirection == ImGuiSortDirection_Ascending
                                               ? compared < 0
                                               : compared > 0;
                                }
                                return left->id < right->id;
                            });
                        sort_specs->SpecsDirty = false;
                        governor_rows_need_sort_ = false;
                    }
                }

                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(governor_rows.size()));
                while (clipper.Step()) {
                    for (int index = clipper.DisplayStart;
                         index < clipper.DisplayEnd; ++index) {
                        const Officer& officer =
                            *governor_rows[static_cast<std::size_t>(index)];
                        ImGui::PushID(static_cast<int>(officer.id));
                        ImGui::TableNextRow();
                        ImGui::TableSetColumnIndex(0);
                        const bool selectable = can_appoint(&officer);
                        const bool checked =
                            governor_management_officer_id_ == officer.id;
                        ImGui::BeginDisabled(!selectable);
                        if (ImGui::RadioButton("##selected", checked)) {
                            governor_management_officer_id_ = officer.id;
                        }
                        ImGui::EndDisabled();
                        if (!selectable &&
                            ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                            ImGui::SetTooltip(
                                "玩家、君主、都督、都督军师或特殊身份不能在此处改任太守。");
                        }
                        ImGui::TableSetColumnIndex(1);
                        ImGui::TextUnformatted(officer.name.c_str());
                        if (officer.is_player) {
                            ImGui::SameLine();
                            ImGui::TextDisabled("自己");
                        }
                        if (ImGui::BeginItemTooltip()) {
                            ImGui::Text("ID %u", static_cast<unsigned>(officer.id));
                            ImGui::EndTooltip();
                        }
                        ImGui::TableSetColumnIndex(2);
                        ImGui::Text("%.2f", governor_score(officer) / 100.0);
                        ImGui::TableSetColumnIndex(3);
                        ImGui::TextUnformatted(
                            officer.city.empty() ? "—" : officer.city.c_str());
                        ImGui::TableSetColumnIndex(4);
                        ImGui::TextUnformatted(
                            officer.status >= 1 && officer.status <= 3
                                ? "太守"
                            : officer.status >= 4 && officer.status <= 6
                                ? "军师"
                                : "普通");
                        ImGui::TableSetColumnIndex(5);
                        ImGui::TextUnformatted(officer.historical_faction.c_str());
                        ImGui::TableSetColumnIndex(6);
                        ImGui::Text(
                            "%u", static_cast<unsigned>(officer.compatibility));
                        ImGui::TableSetColumnIndex(7);
                        if (officer.relation_count == 0) {
                            ImGui::TextDisabled("—");
                        } else {
                            const std::string relation_count =
                                std::to_string(officer.relation_count) +
                                "##governor_relation_count";
                            if (ImGui::TextLink(relation_count.c_str())) {
                                relation_list_officer_id_ = officer.id;
                                open_relation_list_popup = true;
                            }
                        }
                        ImGui::TableSetColumnIndex(8);
                        const std::string talent_label = officer_talent_label(officer);
                        if (talent_label.empty()) {
                            ImGui::TextDisabled("—");
                        } else {
                            ImGui::TextUnformatted(talent_label.c_str());
                        }
                        ImGui::TableSetColumnIndex(9);
                        ImGui::Text("%u", static_cast<unsigned>(officer.leadership));
                        ImGui::TableSetColumnIndex(10);
                        ImGui::Text("%u", static_cast<unsigned>(officer.martial));
                        ImGui::TableSetColumnIndex(11);
                        ImGui::Text("%u", static_cast<unsigned>(officer.intelligence));
                        ImGui::TableSetColumnIndex(12);
                        ImGui::Text("%u", static_cast<unsigned>(officer.politics));
                        ImGui::TableSetColumnIndex(13);
                        ImGui::Text("%u", static_cast<unsigned>(officer.loyalty));
                        ImGui::PopID();
                    }
                }
                ImGui::EndTable();
            }

            if (appoint_requested) {
                OperationResult result = after_edit(memory_.appoint_governor(
                    selected_city->id, governor_management_officer_id_));
                if (result.ok) {
                    const std::string success_message = result.message;
                    std::vector<CityInfo> refreshed_cities;
                    const OperationResult cities_refreshed =
                        memory_.read_player_cities(refreshed_cities);
                    if (cities_refreshed.ok) {
                        city_management_cities_ = std::move(refreshed_cities);
                        governor_management_officer_id_ = 0;
                        result.message = success_message;
                    } else {
                        result = {
                            false,
                            "任命已完成，但刷新城市列表失败：" +
                                cities_refreshed.message};
                    }
                }
                set_status(std::move(result));
            }
        }
        ImGui::PopID();
    }

    // 普通武将页和管理太守页共用同一个关系明细弹窗；调用放在两个页面都
    // 完成绘制之后，保证任一页面本帧点击关系数字都能立即打开。
    render_relation_list_popup(
        "武将关系##relation_list", open_relation_list_popup, relation_list_officer_id_);

    // ------------------------------------------------------------------
    // 管理人员主视图
    // ------------------------------------------------------------------
    // 进入页面时已经读取过一份 CityInfo 快照；执行按钮还会在 GameMemory 内
    // 重新 refresh 和校验实时字段。如果玩家期间读档、运输或任免，底层会
    // 发现旧值不一致并取消，绝不会把过期方案强行写进新局面。
    if (city_management_view_) {
        ImGui::PushTextWrapPos(0.0F);
        ImGui::TextUnformatted("只管理已勾选城市中的人员。君主、都督和后方王佐先"
                               "固定，再整体安排金兰/相生/父母/"
                               "配偶关系组；随后确定太守、军师，最后按城市四维有效能力缺"
                               "口与相性分配散人。未勾选城市完全不动。");
        ImGui::PopTextWrapPos();

        if (!exclusions.empty()) {
            ImGui::TextColored(exclusion_color, "本次分配忽略相生 %zu 对、金兰成员 %zu 名、亲子 %zu 对。可在对应管理页恢复。",
                exclusions.affinity_pairs.size(), exclusions.oath_members.size(),
                exclusions.parent_pairs.size());
        }
        const bool governor_weights_valid = render_governor_weight_config(
            "governor_score_config", city_management_config_);

        ImGui::SeparatorText("人员配置");
        const ImGuiTableFlags config_flags =
            ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
            ImGuiTableFlags_SizingStretchProp;
        if (ImGui::BeginTable("city_management_config", 6, config_flags)) {
            ImGui::TableSetupColumn("城市类型", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("武将分配权重", ImGuiTableColumnFlags_None, 1.2F);
            ImGui::TableSetupColumn("目标等效统率", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("目标等效武力", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("目标等效智力", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("目标等效政治", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableHeadersRow();
            const auto config_row = [](const char* label, const char* id,
                                       CityManagementTypeConfig& config) {
                ImGui::PushID(id);
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(label);
                int* values[] = {&config.officer_weight, &config.target_leadership,
                                 &config.target_martial, &config.target_intelligence,
                    &config.target_politics};
                for (int column = 0; column < 5; ++column) {
                    ImGui::TableSetColumnIndex(column + 1);
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    ImGui::PushID(column);
                    if (ImGui::InputInt("##value", values[column], 0, 0)) {
                        const int maximum = column == 0 ? 10'000 : 100;
                        *values[column] = std::clamp(*values[column], 0, maximum);
                    }
                    ImGui::PopID();
                }
                ImGui::PopID();
            };
            config_row("前线", "frontline", city_management_config_.frontline);
            config_row("支援城市", "support", city_management_config_.support);
            config_row("后方", "rear", city_management_config_.rear);
            ImGui::EndTable();
        }
        if (ImGui::Button("恢复默认配置")) {
            city_management_config_ = CityManagementConfig{};
        }
        help_marker("同时恢复太守权重和人员配置。太守每行五维权重会独立归一化；武"
                    "将分配权重只看三类城市之间的比例。等效目标保持0～100，内部按"
                    "V(x)=x+2×max(x-60,0)转换；城市和候选武将逐人逐项转换后求和，"
                    "按最大人数计算总需求，不额外惩罚圈子人数。城市等效值按当前人数"
                    "平均后换回0～100；均值达标但人数不足时仍有总量缺口。太守、军师"
                    "评分及原始能力不变，四维目标不是硬性门槛。");
        ImGui::TextDisabled("等效目标仍填0～100；城市等效值悬停可查看原始平均值。");

        if (ImGui::Button("全选")) {
            for (const auto& city : city_management_cities_) {
                city_management_selected_.insert(city.id);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("只选前线")) {
            city_management_selected_.clear();
            for (const auto& city : city_management_cities_) {
                if (city.is_frontline) {
                    city_management_selected_.insert(city.id);
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("清空")) {
            city_management_selected_.clear();
        }
        ImGui::SameLine();
        ImGui::Checkbox("同时合理分配资源", &city_management_resources_);
        help_marker("只在勾选城市之间分配，金、兵粮、士兵三项各自总量严格守恒。"
                    "先按各城贼兵数量预留同等剿匪兵力，余兵分给前线和支援；"
                    "有贼兵的后方按支援城分配。只选无匪后方时，保留各城兵力；"
                    "总兵不足则按各城剿匪需求比例分配。"
                    "金、兵粮规则不变，兵粮跟随最终兵数；关闭后不调整资源。");
        ImGui::SameLine();
        ImGui::Checkbox("不变更当前太守", &city_management_preserve_governors_);
        help_marker("勾选后固定所选城市的现任太守；原本没有太守的城市仍会正常选拔。");

        const ImGuiTableFlags city_flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg |
            ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY |
            ImGuiTableFlags_SizingStretchProp;
        const float city_table_height =
            std::max(ui::scaled(180.0F), ImGui::GetContentRegionAvail().y - ui::scaled(95.0F));
        if (ImGui::BeginTable("city_management_table", 21, city_flags,
                ImVec2(0.0F, city_table_height), ui::scaled(2140.0F))) {
            ImGui::TableSetupScrollFreeze(2, 1);
            ImGui::TableSetupColumn("选择", ImGuiTableColumnFlags_WidthFixed, ui::scaled(54.0F));
            ImGui::TableSetupColumn("城市", ImGuiTableColumnFlags_None, 0.8F);
            ImGui::TableSetupColumn("城市类型", ImGuiTableColumnFlags_None, 0.9F);
            ImGui::TableSetupColumn("重要度", ImGuiTableColumnFlags_None, 0.65F);
            ImGui::TableSetupColumn("现任太守", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("太守历史阵营", ImGuiTableColumnFlags_None, 1.25F);
            ImGui::TableSetupColumn("太守相性", ImGuiTableColumnFlags_None, 0.7F);
            ImGui::TableSetupColumn("现任军师", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("战时军师", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("人数", ImGuiTableColumnFlags_None, 0.65F);
            ImGui::TableSetupColumn("金", ImGuiTableColumnFlags_None, 0.8F);
            ImGui::TableSetupColumn("兵粮", ImGuiTableColumnFlags_None, 0.9F);
            ImGui::TableSetupColumn("士兵", ImGuiTableColumnFlags_None, 1.6F);
            ImGui::TableSetupColumn("目标等效统率", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("等效统率", ImGuiTableColumnFlags_None, 0.8F);
            ImGui::TableSetupColumn("目标等效武力", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("等效武力", ImGuiTableColumnFlags_None, 0.8F);
            ImGui::TableSetupColumn("目标等效智力", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("等效智力", ImGuiTableColumnFlags_None, 0.8F);
            ImGui::TableSetupColumn("目标等效政治", ImGuiTableColumnFlags_None, 1.0F);
            ImGui::TableSetupColumn("等效政治", ImGuiTableColumnFlags_None, 0.8F);
            ImGui::TableHeadersRow();

            for (const auto& city : city_management_cities_) {
                ImGui::PushID(static_cast<int>(city.id));
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(0);
                bool selected = city_management_selected_.contains(city.id);
                if (ImGui::Checkbox("##selected", &selected)) {
                    if (selected) {
                        city_management_selected_.insert(city.id);
                    } else {
                        city_management_selected_.erase(city.id);
                    }
                }
                ImGui::TableSetColumnIndex(1);
                if (ImGui::TextLink(city.name.c_str())) {
                    city_officer_list_city_id_ = city.id;
                    open_city_officer_list_popup = true;
                }
                ImGui::TableSetColumnIndex(2);
                render_city_type(city);
                ImGui::TableSetColumnIndex(3);
                ImGui::Text("%u", static_cast<unsigned>(city.importance));
                if (ImGui::BeginItemTooltip()) {
                    ImGui::Text("友方连接（己方及同盟>3个月）%u + 敌方连接 %u = %u",
                        static_cast<unsigned>(city.friendly_neighbors),
                        static_cast<unsigned>(city.enemy_neighbors),
                        static_cast<unsigned>(city.importance));
                    ImGui::EndTooltip();
                }
                ImGui::TableSetColumnIndex(4);
                const Officer* city_governor = memory_.find_officer(city.governor_id);
                ImGui::TextUnformatted(city.governor_name.empty() ? "—"
                                                                  : city.governor_name.c_str());
                ImGui::TableSetColumnIndex(5);
                ImGui::TextUnformatted(
                    city_governor ? city_governor->historical_faction.c_str() : "—");
                ImGui::TableSetColumnIndex(6);
                if (city.compatibility) {
                    ImGui::Text("%u", static_cast<unsigned>(*city.compatibility));
                } else {
                    ImGui::TextDisabled("—");
                }
                ImGui::TableSetColumnIndex(7);
                ImGui::TextUnformatted(city.tactician_name.empty() ? "—"
                                                                   : city.tactician_name.c_str());
                ImGui::TableSetColumnIndex(8);
                render_wartime_tactician(city);
                ImGui::TableSetColumnIndex(9);
                const std::string officer_count =
                    std::to_string(city.officer_count) + "##city_officer_count";
                if (ImGui::TextLink(officer_count.c_str())) {
                    city_officer_list_city_id_ = city.id;
                    open_city_officer_list_popup = true;
                }
                ImGui::TableSetColumnIndex(10);
                ImGui::Text("%u", static_cast<unsigned>(city.gold));
                ImGui::TableSetColumnIndex(11);
                ImGui::Text("%u", static_cast<unsigned>(city.supplies));
                ImGui::TableSetColumnIndex(12);
                render_city_troops(city);
                const CityManagementTypeConfig& targets =
                    city.type == CityType::Frontline
                        ? city_management_config_.frontline
                    : city.type == CityType::NearFrontline
                        ? city_management_config_.support
                        : city_management_config_.rear;
                const auto render_average = [&](int column, std::uint32_t total,
                                                double effective_total, int target) {
                    ImGui::TableSetColumnIndex(column);
                    const auto average = ability_average_summary(
                        total, effective_total, city.officer_count, target);
                    if (!average) {
                        ImGui::TextDisabled("—");
                        return;
                    }
                    if (average->highlight) {
                        ImGui::TextColored(
                            ImVec4(0.82F, 0.12F, 0.10F, 1.0F), "%.1f", average->equivalent);
                    } else {
                        ImGui::Text("%.1f", average->equivalent);
                    }
                    if (ImGui::BeginItemTooltip()) {
                        ImGui::Text("原始平均：%.1f", average->original);
                        ImGui::Text("等效平均：%.1f（按当前 %zu 人计算）",
                                    average->equivalent, city.officer_count);
                        ImGui::TextUnformatted("先逐人转换有效能力，求平均后再换回0～100。");
                        ImGui::EndTooltip();
                    }
                };
                ImGui::TableSetColumnIndex(13);
                ImGui::Text("%d", targets.target_leadership);
                render_average(14, city.total_leadership, city.effective_ability_totals[0], targets.target_leadership);
                ImGui::TableSetColumnIndex(15);
                ImGui::Text("%d", targets.target_martial);
                render_average(16, city.total_martial, city.effective_ability_totals[1], targets.target_martial);
                ImGui::TableSetColumnIndex(17);
                ImGui::Text("%d", targets.target_intelligence);
                render_average(18, city.total_intelligence, city.effective_ability_totals[2], targets.target_intelligence);
                ImGui::TableSetColumnIndex(19);
                ImGui::Text("%d", targets.target_politics);
                render_average(20, city.total_politics, city.effective_ability_totals[3], targets.target_politics);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        std::size_t selected_officers = 0;
        std::size_t selected_frontlines = 0;
        for (const auto& city : city_management_cities_) {
            if (!city_management_selected_.contains(city.id)) {
                continue;
            }
            selected_officers += city.officer_count;
            selected_frontlines += city.is_frontline ? 1 : 0;
        }
        ImGui::Spacing();
        ImGui::TextDisabled("已选 %zu 座城市（前线 %zu）· 人员池 %zu 人",
                            city_management_selected_.size(), selected_frontlines,
            selected_officers);
        constexpr float execute_button_width = ui::scaled(198.0F);
        const float execute_button_height = ImGui::GetFrameHeight() * 1.5F;
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(),
                                      ImGui::GetWindowContentRegionMax().x - execute_button_width));
        ImGui::BeginDisabled(
            city_management_selected_.empty() || !governor_weights_valid);
        if (ImGui::Button(
                "执行智能分配", ImVec2(execute_button_width, execute_button_height))) {
            OperationResult result = after_edit(memory_.auto_manage_cities(
                city_management_selected_, city_management_resources_,
                city_management_preserve_governors_, city_management_config_, allocation_exclusions_));
            if (result.ok) {
                std::vector<CityInfo> refreshed_cities;
                const OperationResult refreshed = memory_.read_player_cities(refreshed_cities);
                if (refreshed.ok) {
                    city_management_cities_ = std::move(refreshed_cities);
                    result.message = "分配完成：" + result.message;
                } else {
                    result = {false, "分配已完成，但刷新城市列表失败：" + refreshed.message};
                }
            } else {
                result.message = "分配失败：" + result.message;
            }
            set_status(result);
        }
        ImGui::EndDisabled();

        // 城市名和人数共用这个只读明细窗。关闭后仍回到人员管理主视图，
        // 不改变城市勾选和配置。
        if (open_city_officer_list_popup) {
            ImGui::OpenPopup("城市人员##city_officer_list");
        }
        ImGui::SetNextWindowSize(ImVec2(ui::scaled(1080.0F), ui::scaled(500.0F)),
                                 ImGuiCond_Appearing);
        bool keep_city_officer_list_open = true;
        if (ImGui::BeginPopupModal("城市人员##city_officer_list", &keep_city_officer_list_open,
                ImGuiWindowFlags_NoSavedSettings)) {
            bool open_city_relation_list_popup = false;
            const auto city = std::find_if(
                city_management_cities_.begin(), city_management_cities_.end(),
                [&](const CityInfo& value) { return value.id == city_officer_list_city_id_; });
            if (city == city_management_cities_.end()) {
                ImGui::TextUnformatted("城市数据已经失效，请关闭后重新打开管理人员。");
            } else {
                std::vector<const Officer*> city_officers;
                city_officers.reserve(city->officer_count);
                for (const auto& officer : memory_.officers()) {
                    if (officer.city == city->name) {
                        city_officers.push_back(&officer);
                    }
                }
                ImGui::Text("%s的人员（%zu）", city->name.c_str(), city_officers.size());
                ImGui::Separator();

                const ImGuiTableFlags officer_list_flags =
                    ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
                    ImGuiTableFlags_ScrollY | ImGuiTableFlags_Sortable | ImGuiTableFlags_SortMulti |
                    ImGuiTableFlags_SizingStretchProp;
                const float officer_table_height =
                    std::max(ui::scaled(180.0F),
                             ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing());
                if (ImGui::BeginTable("city_officer_list_table", 10, officer_list_flags,
                        ImVec2(0.0F, officer_table_height))) {
                    ImGui::TableSetupScrollFreeze(0, 1);
                    ImGui::TableSetupColumn("武将", ImGuiTableColumnFlags_None, 1.4F,
                                            kColumnName);
                    ImGui::TableSetupColumn("身份", ImGuiTableColumnFlags_DefaultSort, 0.65F,
                                            kColumnIdentity);
                    ImGui::TableSetupColumn("历史阵营", ImGuiTableColumnFlags_None, 1.25F,
                                            kColumnHistoricalFaction);
                    ImGui::TableSetupColumn("相性", ImGuiTableColumnFlags_PreferSortDescending,
                                            0.65F, kColumnCompatibility);
                    ImGui::TableSetupColumn("关系", ImGuiTableColumnFlags_PreferSortDescending,
                                            0.65F, kColumnRelations);
                    ImGui::TableSetupColumn("奇才", ImGuiTableColumnFlags_NoSort, 1.4F,
                                            kColumnTalent);
                    ImGui::TableSetupColumn("统", ImGuiTableColumnFlags_PreferSortDescending, 0.55F,
                        kColumnLeadership);
                    ImGui::TableSetupColumn("武", ImGuiTableColumnFlags_PreferSortDescending, 0.55F,
                        kColumnMartial);
                    ImGui::TableSetupColumn("智", ImGuiTableColumnFlags_PreferSortDescending, 0.55F,
                        kColumnIntelligence);
                    ImGui::TableSetupColumn("政", ImGuiTableColumnFlags_PreferSortDescending, 0.55F,
                        kColumnPolitics);
                    ImGui::TableHeadersRow();

                    if (ImGuiTableSortSpecs* sort_specs = ImGui::TableGetSortSpecs()) {
                        if (sort_specs->SpecsCount > 0) {
                            std::sort(
                                city_officers.begin(), city_officers.end(),
                                [sort_specs](const Officer* left, const Officer* right) {
                                    for (int index = 0; index < sort_specs->SpecsCount; ++index) {
                                        const auto& spec = sort_specs->Specs[index];
                                        const int compared =
                                            compare_officers(*left, *right, spec.ColumnUserID);
                                        if (compared == 0) {
                                            continue;
                                        }
                                        return spec.SortDirection == ImGuiSortDirection_Ascending
                                                   ? compared < 0
                                                   : compared > 0;
                                    }
                                    return left->id < right->id;
                                });
                            sort_specs->SpecsDirty = false;
                        }
                    }

                    ImGuiListClipper clipper;
                    clipper.Begin(static_cast<int>(city_officers.size()));
                    while (clipper.Step()) {
                        for (int index = clipper.DisplayStart; index < clipper.DisplayEnd;
                             ++index) {
                            const Officer& officer =
                                *city_officers[static_cast<std::size_t>(index)];
                            ImGui::PushID(static_cast<int>(officer.id));
                            ImGui::TableNextRow();
                            ImGui::TableSetColumnIndex(0);
                            ImGui::TextUnformatted(officer.name.c_str());
                            if (officer.is_player) {
                                ImGui::SameLine();
                                ImGui::TextDisabled("自己");
                            }
                            if (ImGui::BeginItemTooltip()) {
                                ImGui::Text("ID %u", static_cast<unsigned>(officer.id));
                                ImGui::EndTooltip();
                            }
                            ImGui::TableSetColumnIndex(1);
                            ImGui::TextUnformatted(
                                officer.status >= 1 && officer.status <= 3
                                    ? "太守"
                                : officer.status >= 4 && officer.status <= 6
                                    ? "军师"
                                    : "普通");
                            ImGui::TableSetColumnIndex(2);
                            ImGui::TextUnformatted(officer.historical_faction.c_str());
                            ImGui::TableSetColumnIndex(3);
                            ImGui::Text("%u", static_cast<unsigned>(officer.compatibility));
                            ImGui::TableSetColumnIndex(4);
                            if (officer.relation_count == 0) {
                                ImGui::TextDisabled("—");
                            } else {
                                const std::string relation_count =
                                    std::to_string(officer.relation_count) +
                                    "##city_relation_count";
                                if (ImGui::TextLink(relation_count.c_str())) {
                                    city_relation_list_officer_id_ = officer.id;
                                    open_city_relation_list_popup = true;
                                }
                            }
                            ImGui::TableSetColumnIndex(5);
                            const std::string talent_label = officer_talent_label(officer);
                            if (talent_label.empty()) {
                                ImGui::TextDisabled("—");
                            } else {
                                ImGui::TextUnformatted(talent_label.c_str());
                            }
                            ImGui::TableSetColumnIndex(6);
                            ImGui::Text("%u", static_cast<unsigned>(officer.leadership));
                            ImGui::TableSetColumnIndex(7);
                            ImGui::Text("%u", static_cast<unsigned>(officer.martial));
                            ImGui::TableSetColumnIndex(8);
                            ImGui::Text("%u", static_cast<unsigned>(officer.intelligence));
                            ImGui::TableSetColumnIndex(9);
                            ImGui::Text("%u", static_cast<unsigned>(officer.politics));
                            ImGui::PopID();
                        }
                    }
                    ImGui::EndTable();
                }
            }
            render_relation_list_popup(
                "武将关系##city_officer_relation_list",
                open_city_relation_list_popup,
                city_relation_list_officer_id_);
            if (ImGui::Button("关闭")) {
                city_officer_list_city_id_ = 0;
                city_relation_list_officer_id_ = 0;
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (!keep_city_officer_list_open) {
            city_officer_list_city_id_ = 0;
            city_relation_list_officer_id_ = 0;
        }
    }

    ImGui::EndChild();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar();

    // 底栏采用浅灰背景，只用文字颜色区分成功/错误，避免深色块降低可读性。
    // 右侧元信息空间不足时不绘制，防止覆盖左侧详细错误文字。
    const ImVec4 status_color =
        status_ok_ ? ImVec4(0.12F, 0.55F, 0.27F, 1.0F) : ImVec4(0.78F, 0.16F, 0.13F, 1.0F);
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.94F, 0.94F, 0.93F, 1.0F));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.66F, 0.66F, 0.66F, 1.0F));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.04F, 0.04F, 0.04F, 1.0F));
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ImVec4(0.38F, 0.38F, 0.38F, 1.0F));
    if (ImGui::BeginChild("status_bar", ImVec2(0.0F, footer_height),
            ImGuiChildFlags_Borders | ImGuiChildFlags_AlwaysUseWindowPadding,
            ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(status_color, "%s", status_ok_ ? "就绪" : "错误");
        ImGui::SameLine();
        ImGui::TextDisabled("|");
        ImGui::SameLine();
        ImGui::TextUnformatted(status_.c_str());

        std::string footer_meta;
        if (!memory_.attached()) {
            footer_meta = "未连接游戏";
        } else if (governor_management_view_) {
            const auto selected_city = std::find_if(
                city_management_cities_.begin(), city_management_cities_.end(),
                [&](const CityInfo& city) {
                    return city.id == governor_management_city_id_;
                });
            const Officer* selected_officer =
                memory_.find_officer(governor_management_officer_id_);
            footer_meta = selected_city == city_management_cities_.end()
                              ? "请选择城市"
                              : "已选城市 " + selected_city->name + "  ·  已选武将 " +
                                    (selected_officer ? selected_officer->name
                                                      : std::string("无"));
        } else if (city_management_view_) {
            footer_meta = "当前显示 " + std::to_string(city_management_cities_.size()) +
                          " 座城市  ·  已选 " +
                          std::to_string(city_management_selected_.size()) + " 座";
        } else if (relation_circle_view_) {
            footer_meta = "当前显示 " + std::to_string(relation_circle_rows.size()) +
                          " 个关系圈 / " + std::to_string(rows.size()) +
                          " 名  ·  已选 " + std::to_string(selected_.size()) + " 名";
        } else if (pair_view) {
            footer_meta = "当前显示 " + std::to_string(affinity_rows.size()) +
                          (parent_view_ ? " 组亲子  ·  已选 " : " 名主武将  ·  已选 ") +
                          std::to_string(selected_pairs_.size()) + (parent_view_ ? " 对亲子" : " 组相生");
        } else if (oath_view_) {
            footer_meta = "当前显示 " + std::to_string(grouped_rows.size()) + " 组 / " +
                          std::to_string(rows.size()) + " 名  ·  已选 " +
                          std::to_string(selected_.size()) + " 名";
        } else {
            footer_meta = "当前显示 " + std::to_string(rows.size()) + " 名  ·  已选 " +
                          std::to_string(selected_.size()) + " 名";
        }
        ImGui::SameLine();
        const float right =
            ImGui::GetWindowContentRegionMax().x - ImGui::CalcTextSize(footer_meta.c_str()).x;
        if (right > ImGui::GetCursorPosX() + 16.0F) {
            ImGui::SetCursorPosX(right);
            ImGui::TextDisabled("%s", footer_meta.c_str());
        }
    }
    ImGui::EndChild();
    ImGui::PopStyleColor(4);

    ImGui::End();
}

}  // namespace bazhen
