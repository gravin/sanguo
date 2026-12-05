#include "game_memory.hpp"
#include "tactician_matching.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <charconv>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <limits>
#include <set>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// 这是命令行实时回归测试，不会被 BaZhen.exe 的正常界面调用。
// 它连接用户当前运行的游戏，用真实内存验证读取/写入/读回逻辑。涉及修改的
// 测试都尽量记录原值并在结束前恢复；仍应只在“不保存的测试存档”中运行。
// BaZhenLiveTest.exe 的若干参数用于只跑某一类诊断，便于调查具体版本偏移。
namespace {

bool report(const char* label, const bazhen::OperationResult& result) {
    // 统一输出 PASS/FAIL 和底层中文消息，并把结果转成 bool 供 if 直接使用。
    std::cout << (result.ok ? "PASS " : "FAIL ") << label << ": "
              << result.message << '\n';
    return result.ok;
}

struct ScopeExit {
    // 简单的 RAII 清理器：对象离开作用域（包括中途 return）时析构并执行 action。
    // 测试恢复成功后把 action 设为空，可避免析构时重复恢复。
    std::function<void()> action;

    ~ScopeExit() {
        if (action) {
            action();
        }
    }
};

}  // namespace

int main(int argc, char** argv) {
    // 显式只读入口：核对相生显示、统计和快照/实时候选，不执行关系写入。
    if (argc >= 3 && std::string_view(argv[1]) == "--read-only-affinity") {
        std::uint16_t primary_id{};
        const std::string_view argument(argv[2]);
        const auto [end, error] = std::from_chars(argument.data(), argument.data() + argument.size(), primary_id);
        if (error != std::errc{} || end != argument.data() + argument.size() || !primary_id) return 1;
        bazhen::GameMemory memory;
        if (!report("attach-read-only", memory.attach())) return 1;
        const auto* primary = memory.find_officer(primary_id);
        if (!primary) return 1;
        std::vector<bazhen::AffinityGroup> groups;
        if (!report("active-affinity-groups", memory.read_affinity_groups(groups))) return 1;
        std::set<std::uint16_t> neighbors;
        for (const auto& group : groups) {
            for (const auto id : group.related_ids) {
                if (group.primary_id == primary_id) neighbors.insert(id);
                if (id == primary_id) neighbors.insert(group.primary_id);
            }
        }
        if (neighbors.size() != primary->affinity_count) {
            std::cerr << "FAIL group/count mismatch\n";
            return 1;
        }
        std::vector<std::uint16_t> cached, current;
        if (!report("snapshot-candidates", memory.read_affinity_candidates(primary_id, cached, true)) ||
            !report("live-candidates", memory.read_affinity_candidates(primary_id, current, false))) return 1;
        if (cached != current) { std::cerr << "FAIL candidate snapshot mismatch\n"; return 1; }
        std::cout << "PRIMARY " << primary->name << " active=" << neighbors.size() << '\n';
        for (const auto id : neighbors) std::cout << "RELATED " << id << '\n';
        for (int i = 3; i < argc; ++i) {
            std::uint16_t id{};
            const std::string_view text(argv[i]);
            const auto parsed = std::from_chars(text.data(), text.data() + text.size(), id);
            if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return 1;
            const auto* candidate = memory.find_officer(id);
            std::cout << "CANDIDATE " << id << ' ' << (candidate ? candidate->name : "missing")
                      << " allowed=" << (std::find(current.begin(), current.end(), id) != current.end()) << '\n';
        }
        std::cout << "PASS read-only affinity check; no game writes\n";
        return 0;
    }
    // 只读城市分类检查，不依赖某份存档中特定武将的能力/奇才值。
    if (argc > 1 && std::string_view(argv[1]) == "--read-only-cities") {
        bazhen::GameMemory memory;
        if (!report("attach-read-only", memory.attach())) return 1;
        std::vector<bazhen::CityInfo> cities;
        if (!report("alliance-aware-city-table", memory.read_player_cities(cities))) return 1;
        for (const auto& city : cities) {
            if (city.importance != city.friendly_neighbors + city.enemy_neighbors ||
                (city.type == bazhen::CityType::Frontline) !=
                    (city.enemy_neighbors > 0 || city.ruler_dispatch_frontline) ||
                (city.bandit_support && city.type != bazhen::CityType::NearFrontline) ||
                (city.bandit_troops > 0 && city.type == bazhen::CityType::Rear)) {
                std::cerr << "FAIL city classification invariant\n";
                return 1;
            }
            const char* type = city.type == bazhen::CityType::Frontline ? "前线" :
                               city.type == bazhen::CityType::NearFrontline ? "支援" : "后方";
            std::cout << "  city " << city.id << ' ' << city.name << " [" << type
                      << "] friendly=" << static_cast<unsigned>(city.friendly_neighbors)
                      << " enemy=" << static_cast<unsigned>(city.enemy_neighbors)
                      << " importance=" << static_cast<unsigned>(city.importance)
                      << " ruler_dispatch=" << city.ruler_dispatch_frontline
                      << " bandit_support=" << city.bandit_support
                      << " troops=" << city.troops
                      << " bandit=" << (city.bandit_leader_name.empty() ? "—" : city.bandit_leader_name)
                      << " bandit_troops=" << city.bandit_troops << '\n';
        }
        std::cout << "PASS read-only city check; no game writes\n";
        return 0;
    }
    // 精确预检某一对相生；在通用测试之前独立退出，绝不执行任何写入测试。
    if (argc > 1 && std::string_view(argv[1]) == "--preview-remove-affinity") {
        std::array<std::uint16_t, 2> ids{};
        if (argc != 4) {
            std::cerr << "Usage: --preview-remove-affinity LEFT_ID RIGHT_ID (read-only)\n";
            return 1;
        }
        for (std::size_t index = 0; index < ids.size(); ++index) {
            const std::string_view text(argv[index + 2]);
            const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), ids[index]);
            if (error != std::errc{} || end != text.data() + text.size() || !ids[index]) {
                std::cerr << "Invalid officer ID\n";
                return 1;
            }
        }
        bazhen::GameMemory preview;
        if (!report("attach-read-only", preview.attach())) return 1;
        return report("preview-remove-affinity-no-writes",
                      preview.remove_affinities({{ids[0], ids[1]}}, true)) ? 0 : 1;
    }
    // argc/argv 是命令行参数。这里只识别第一个模式开关；没有参数时执行完整
    // 写入回归测试。--read-only 仅进行 Attach、武将/阵营和关系读取检查。
    const bool read_only = argc > 1 && std::string_view(argv[1]) == "--read-only";
    const bool normalize_current_oath =
        argc > 1 && std::string_view(argv[1]) == "--normalize-current-oath";
    const bool set_zhang_liao_affinity =
        argc > 1 && std::string_view(argv[1]) == "--set-zhang-liao-affinity";
    // 该模式会真正执行用户要求的一键管理，用当前势力全部城市作为选择集。
    // 它不会自动恢复，因为目的就是验证游戏界面随后能读到最终调任结果；
    // 只能在用户明确允许修改且不保存的测试局中运行。
    const bool manage_all_cities =
        argc > 1 && std::string_view(argv[1]) == "--manage-all-cities";
    // 所有模式先走相同的基础冒烟测试：版本签名、武将数量、已知 ID/姓名、
    // 当前有效在野状态、当前势力归属和玩家指针。这能尽早发现偏移已变化。
    bazhen::GameMemory memory;
    const auto attached = memory.attach();
    if (!report("attach/profile/officer-table", attached)) {
        return 1;
    }
    if (memory.officers().size() < 300) {
        std::cerr << "FAIL officer-count: expected at least 300 current officers, got "
                  << memory.officers().size() << '\n';
        return 2;
    }
    const bazhen::Officer* guan = memory.find_officer(147);
    const bazhen::Officer* liu = memory.find_officer(952);
    if (!guan || !liu || guan->name.empty() || liu->name.empty()) {
        std::cerr << "FAIL known-officers: Guan Yu / Liu Bei were not decoded\n";
        return 3;
    }
    std::cout << "PASS known-officers: " << guan->name << " / " << liu->name
              << ", factions=" << guan->faction << " / " << liu->faction << '\n';
    if (guan->historical_faction != "刘备军" ||
        liu->historical_faction != "刘备军") {
        std::cerr << "FAIL historical-faction: Guan Yu / Liu Bei should be Liu Bei force\n";
        return 3;
    }
    constexpr std::array<std::pair<std::uint16_t, std::string_view>, 5>
        historical_faction_samples{{
            {189, "韩玄军"}, {254, "吕布军"}, {663, "吕布军"},
            {769, "马腾军"}, {771, "马腾军"},
        }};
    std::size_t historical_faction_checked = 2;
    for (const auto& [id, expected] : historical_faction_samples) {
        const auto* sample = memory.find_officer(id);
        if (!sample) {
            continue;
        }
        ++historical_faction_checked;
        if (sample->historical_faction != expected) {
            std::cerr << "FAIL historical-faction: " << sample->name
                      << " expected " << expected << ", got "
                      << sample->historical_faction << '\n';
            return 3;
        }
    }
    if (const auto* li_shimin = memory.find_officer(2068);
        li_shimin && li_shimin->historical_faction != "—") {
        std::cerr << "FAIL historical-faction: officers outside Hero Gathering should be unassigned\n";
        return 3;
    }
    std::cout << "PASS historical-faction: built-in Hero Gathering map, verified "
              << historical_faction_checked << " active samples\n";
    // 隐藏相性不是通过阵营猜出来的。下面十个传统相性圈横跨0～149全环，
    // 只对当前仍有效的武将做检查（其他剧本可能有人死亡/未登场）。刘备作为
    // 当前玩家必须命中75；其余样本至少能在本测试局进一步排除巧合偏移。
    constexpr std::array<std::pair<std::uint16_t, std::uint8_t>, 10>
        compatibility_samples{{
            {32, 140}, {35, 101}, {521, 25}, {553, 125}, {736, 1},
            {771, 70}, {938, 55}, {952, 75}, {953, 45}, {987, 145},
        }};
    std::size_t compatibility_checked = 0;
    for (const auto [id, expected] : compatibility_samples) {
        const auto* sample = memory.find_officer(id);
        if (!sample) {
            continue;
        }
        ++compatibility_checked;
        if (sample->compatibility != expected) {
            std::cerr << "FAIL hidden-compatibility: " << sample->name
                      << " expected " << static_cast<unsigned>(expected)
                      << ", got " << static_cast<unsigned>(sample->compatibility)
                      << '\n';
            return 3;
        }
    }
    if (liu->compatibility != 75) {
        std::cerr << "FAIL hidden-compatibility: current Liu Bei is not 75\n";
        return 3;
    }
    std::cout << "PASS hidden-compatibility: offset +0x5D, verified "
              << compatibility_checked << " active cross-faction samples\n";
    // 奇才一和奇才二都指向同一套奇才定义对象。这里用跨两个槽的已知样本
    // 验证编号，并核对顶级谋士叠加分：吴起是兵贵神速14+狼顾13，应得6分。
    const bazhen::Officer* xun_yu = memory.find_officer(393);
    if (xun_yu && xun_yu->primary_talent_id != 11) {
        std::cerr << "FAIL primary-talent: Xun Yu should have Wang Zuo (11), got "
                  << xun_yu->primary_talent_id << '\n';
        return 3;
    }
    std::cout << (xun_yu ? "PASS" : "SKIP")
              << " primary-talent-wang-zuo"
              << (xun_yu ? ": Xun Yu=11\n" : ": Xun Yu is not currently active\n");
    constexpr std::array<std::pair<std::uint16_t, int>, 5> strategist_samples{{
        {95, 4}, {344, 2}, {440, 3}, {829, 1}, {2014, 6},
    }};
    std::size_t strategist_checked = 0;
    for (const auto [id, expected_score] : strategist_samples) {
        const auto* sample = memory.find_officer(id);
        if (!sample) {
            continue;
        }
        ++strategist_checked;
        if (sample->elite_strategist_score != expected_score) {
            std::cerr << "FAIL elite-strategist-score: " << sample->name
                      << " expected " << expected_score << ", got "
                      << sample->elite_strategist_score << '\n';
            return 3;
        }
    }
    const auto* wu_qi = memory.find_officer(2014);
    if (wu_qi &&
        !(wu_qi->primary_talent_id == 14 && wu_qi->secondary_talent_id == 13)) {
        std::cerr << "FAIL dual-talent: Wu Qi expected 14+13, got "
                  << wu_qi->primary_talent_id << '+'
                  << wu_qi->secondary_talent_id << '\n';
        return 3;
    }
    const bazhen::CityManagementConfig default_management_config;
    const bazhen::GovernorScoreWeights doubled_frontline_weights{140, 30, 20, 10, 0};
    for (const auto& officer : memory.officers()) {
        const int expected_front = bazhen::calculate_governor_score_x100(
            officer, default_management_config.frontline_governor);
        const int expected_near = bazhen::calculate_governor_score_x100(
            officer, default_management_config.support_governor);
        const int expected_rear = bazhen::calculate_governor_score_x100(
            officer, default_management_config.rear_governor);
        if (officer.frontline_governor_score != expected_front ||
            officer.near_frontline_governor_score != expected_near ||
            officer.rear_governor_score != expected_rear ||
            bazhen::calculate_governor_score_x100(
                officer, doubled_frontline_weights) != expected_front) {
            std::cerr << "FAIL governor-scores: " << officer.name << '\n';
            return 3;
        }
    }
    std::cout << "PASS talent-and-normalized-governor-scores: strategist samples="
              << strategist_checked << '\n';
    std::size_t post_battle_free_count = 0;
    for (const auto& officer : memory.officers()) {
        if (officer.status != 10) {
            continue;
        }
        if (!officer.is_free || officer.faction != "无所属" ||
            officer.force_address != 0) {
            std::cerr << "FAIL post-battle-free-officer: status-10 officer was mislabeled\n";
            return 4;
        }
        ++post_battle_free_count;
    }
    std::cout << "PASS post-battle-free-officer: status-10 count="
              << post_battle_free_count << '\n';
    std::size_t unowned_count = 0;
    for (const auto& officer : memory.officers()) {
        if (officer.faction == "无所属") {
            ++unowned_count;
            if (officer.force_address != 0 || !officer.is_free) {
                std::cerr << "FAIL faction-unowned: non-free officer labeled unowned\n";
                return 4;
            }
        }
    }
    const bazhen::Officer* dong_bai = memory.find_officer(741);
    if (!dong_bai || dong_bai->faction != "董白军") {
        std::cerr << "FAIL faction-current-ruler: expected Dong Bai force\n";
        return 4;
    }
    std::cout << "PASS faction-current-ruler: " << dong_bai->faction
              << ", verified unowned=" << unowned_count << '\n';
    const bazhen::Officer* player = memory.player_officer();
    if (!player || !player->is_player || player->faction.empty()) {
        std::cerr << "FAIL current-player: manager+0xD0 did not resolve to an officer\n";
        return 4;
    }
    std::cout << "PASS current-player: " << player->name
              << ", faction=" << player->faction
              << ", loyalty=" << static_cast<unsigned>(player->loyalty) << '\n';

    // 父亲字段用三名马腾之子交叉确认；关系列表仍双向显示，圈子召唤方向单独判定。
    constexpr std::array<std::pair<std::uint16_t, std::uint16_t>, 3>
        father_samples{{{760, 771}, {769, 771}, {770, 771}}};
    std::size_t father_checked = 0;
    const auto has_father_child = [](const bazhen::Officer& owner,
                                     std::uint16_t related_id) {
        return std::any_of(
            owner.relations.begin(),
            owner.relations.end(),
            [&](const bazhen::OfficerRelation& relation) {
                return relation.type == bazhen::OfficerRelationType::FatherChild &&
                       relation.related_id == related_id;
            });
    };
    for (const auto [child_id, father_id] : father_samples) {
        const auto* child = memory.find_officer(child_id);
        const auto* father = memory.find_officer(father_id);
        if (!child || !father) {
            continue;
        }
        ++father_checked;
        if (child->father_address != father->address ||
            !has_father_child(*child, father->id) ||
            !has_father_child(*father, child->id)) {
            std::cerr << "FAIL officer-father: " << child->name
                      << " and " << father->name
                      << " are not represented bidirectionally\n";
            return 4;
        }
    }
    std::cout << (father_checked ? "PASS" : "SKIP")
              << " officer-father-pointers-and-reverse-relations: checked="
              << father_checked << '\n';

    for (const auto& officer : memory.officers()) {
        std::unordered_set<std::uint32_t> unique_relations;
        std::unordered_set<std::uint16_t> unique_related_officers;
        for (const auto& relation : officer.relations) {
            const auto* related = memory.find_officer(relation.related_id);
            const auto key =
                (static_cast<std::uint32_t>(relation.type) << 16) |
                relation.related_id;
            const bool has_reverse = related && std::any_of(
                related->relations.begin(),
                related->relations.end(),
                [&](const bazhen::OfficerRelation& reverse) {
                    return reverse.type == relation.type &&
                           reverse.related_id == officer.id;
                });
            if (!has_reverse || !unique_relations.insert(key).second) {
                std::cerr << "FAIL officer-relations: invalid or duplicate relation for "
                          << officer.name << '\n';
                return 4;
            }
            if (!unique_related_officers.insert(relation.related_id).second) {
                std::cerr << "FAIL officer-relations: " << officer.name
                          << " repeats related officer "
                          << (related ? related->name : std::string("unknown")) << '\n';
                return 4;
            }
        }
        if (officer.relation_count != officer.relations.size()) {
            std::cerr << "FAIL officer-relation-count: " << officer.name << '\n';
            return 4;
        }
    }
    std::cout << "PASS officer-relation-counts: verified "
              << memory.officers().size() << " officers\n";

    std::vector<bazhen::RelationCircle> relation_circles;
    if (!report("relation-circles", memory.read_relation_circles(relation_circles))) {
        return 4;
    }
    std::unordered_set<std::uint16_t> circle_members;
    std::size_t hard_circle_count = 0;
    std::size_t historical_circle_count = 0;
    std::size_t unassigned_circle_count = 0;
    for (const auto& circle : relation_circles) {
        if (circle.members.empty() || (!circle.unassigned && circle.members.size() < 2)) {
            std::cerr << "FAIL relation-circles: singleton circle was returned\n";
            return 4;
        }
        std::string historical_faction;
        if (circle.unassigned) {
            ++unassigned_circle_count;
        } else if (circle.historical_only) {
            ++historical_circle_count;
        } else {
            ++hard_circle_count;
        }
        for (const auto& member : circle.members) {
            const auto* officer = memory.find_officer(member.officer_id);
            if (!officer || !circle_members.insert(member.officer_id).second) {
                std::cerr << "FAIL relation-circles: invalid or duplicated member\n";
                return 4;
            }
            if (circle.unassigned) {
                if (circle.historical_only ||
                    member.type != bazhen::RelationCircleMemberType::Unassigned ||
                    member.relationship_value != 0) {
                    std::cerr << "FAIL relation-circles: invalid unassigned member\n";
                    return 4;
                }
            } else if (circle.historical_only) {
                if (member.type != bazhen::RelationCircleMemberType::Teammate ||
                    member.relationship_value != 1 ||
                    officer->historical_faction == "—") {
                    std::cerr << "FAIL relation-circles: invalid historical circle member\n";
                    return 4;
                }
                if (historical_faction.empty()) {
                    historical_faction = officer->historical_faction;
                } else if (historical_faction != officer->historical_faction) {
                    std::cerr << "FAIL relation-circles: mixed historical factions\n";
                    return 4;
                }
            } else if (member.relationship_value <= 0 ||
                       member.type == bazhen::RelationCircleMemberType::Teammate ||
                       member.type == bazhen::RelationCircleMemberType::Unassigned) {
                std::cerr << "FAIL relation-circles: hard circle member has no hard type\n";
                return 4;
            }
        }
    }
    if (unassigned_circle_count > 1 || circle_members.size() != memory.officers().size()) {
        std::cerr << "FAIL relation-circles: officers were lost or split into multiple unassigned circles\n";
        return 4;
    }
    std::cout << "PASS relation-circle-membership-and-values: hard="
              << hard_circle_count << ", historical=" << historical_circle_count
              << ", unassigned=" << unassigned_circle_count
              << ", members=" << circle_members.size() << '\n';

    // 模拟界面先选择当前阵营、再重算关系圈；结果必须只包含筛选集合且一个不漏。
    std::unordered_set<std::uint16_t> current_force_ids;
    for (const auto& officer : memory.officers()) {
        if (officer.faction == player->faction) {
            current_force_ids.insert(officer.id);
        }
    }
    std::vector<bazhen::RelationCircle> filtered_relation_circles;
    if (!report("filtered-relation-circles",
                memory.read_relation_circles(
                    filtered_relation_circles, current_force_ids))) {
        return 4;
    }
    std::unordered_set<std::uint16_t> filtered_circle_members;
    for (const auto& circle : filtered_relation_circles) {
        for (const auto& member : circle.members) {
            if (!current_force_ids.contains(member.officer_id) ||
                !filtered_circle_members.insert(member.officer_id).second) {
                std::cerr << "FAIL filtered-relation-circles: leaked or duplicate member\n";
                return 4;
            }
        }
    }
    if (filtered_circle_members != current_force_ids) {
        std::cerr << "FAIL filtered-relation-circles: filtered officers were lost\n";
        return 4;
    }
    std::cout << "PASS filtered-relation-circles: rebuilt "
              << filtered_relation_circles.size() << " circles for "
              << current_force_ids.size() << " officers\n";

    // 城市表是人员管理功能的地基。先做纯读取校验，即使当前模式只测试其他
    // 功能，也能及早发现游戏更新导致城市指针、邻接或资源偏移失效。
    std::vector<bazhen::CityInfo> player_cities;
    if (!report("player-city-table", memory.read_player_cities(player_cities)) ||
        player_cities.empty()) {
        std::cerr << "FAIL player-city-table: current force has no manageable city\n";
        return 5;
    }
    std::uint64_t old_gold = 0;
    std::uint64_t old_supplies = 0;
    std::uint64_t old_troops = 0;
    for (const auto& city : player_cities) {
        if (city.id == 0 || city.name.empty() ||
            city.importance != city.friendly_neighbors + city.enemy_neighbors ||
            city.is_frontline !=
                (city.type == bazhen::CityType::Frontline)) {
            std::cerr << "FAIL player-city-row: invalid city snapshot\n";
            return 5;
        }
        old_gold += city.gold;
        old_supplies += city.supplies;
        old_troops += city.troops;
        const char* city_type = city.type == bazhen::CityType::Frontline
                                    ? "frontline"
                                : city.type == bazhen::CityType::NearFrontline
                                    ? "support"
                                    : "rear";
        std::cout << "  city " << city.name << " [" << city_type << "]"
                  << ", enemy-neighbors=" << static_cast<unsigned>(city.enemy_neighbors)
                  << ", importance=" << static_cast<unsigned>(city.importance)
                  << ", governor=" << city.governor_name
                  << ", tactician=" << (city.tactician_name.empty() ? "-" : city.tactician_name)
                  << ", officers=" << city.officer_count
                  << ", gold/supplies/troops=" << city.gold << '/'
                  << city.supplies << '/' << city.troops << '\n';
    }

    if (manage_all_cities) {
        // 该模式由用户明确授权在“不保存的当前局”中实际写入。先保存只读基线，
        // 用于验证资源守恒、君主城特殊人员以及关系圈结果。
        const std::uintptr_t managed_force = player->force_address;
        const std::uintptr_t old_ruler_city = player->city_address;
        std::unordered_set<std::uint16_t> selected_cities;
        for (const auto& city : player_cities) {
            selected_cities.insert(city.id);
        }

        std::vector<const bazhen::Officer*> ruler_pool;
        std::unordered_map<std::uint16_t, std::size_t> ruler_pool_by_id;
        std::vector<std::size_t> ruler_seeds;
        for (const auto& officer : memory.officers()) {
            if (officer.force_address != managed_force ||
                officer.city.empty()) {
                continue;
            }
            ruler_pool_by_id.emplace(officer.id, ruler_pool.size());
            ruler_pool.push_back(&officer);
            const bool immovable =
                officer.is_player || officer.status == 1 ||
                officer.status == 2 || officer.status == 5;
            if (immovable && officer.city_address == old_ruler_city) {
                ruler_seeds.push_back(ruler_pool.size() - 1);
            }
        }
        bazhen::CircleAdjacency ruler_adjacency(ruler_pool.size());
        for (std::size_t index = 0; index < ruler_pool.size(); ++index) {
            for (const auto id : ruler_pool[index]->circle_summon_ids) {
                const auto found = ruler_pool_by_id.find(id);
                if (found != ruler_pool_by_id.end()) ruler_adjacency[index].push_back(found->second);
            }
        }
        const auto expected_ruler_plan = bazhen::plan_ruler_city(
            ruler_adjacency, ruler_seeds,
            [&](std::size_t member) -> const bazhen::Officer& { return *ruler_pool[member]; },
            [&](std::size_t member) {
                const auto& officer = *ruler_pool[member];
                const bool immovable = officer.is_player || officer.status == 1 ||
                                       officer.status == 2 || officer.status == 5;
                return !immovable || officer.city_address == old_ruler_city;
            });
        const std::uint16_t expected_elite_id = expected_ruler_plan.reinforcement
            ? ruler_pool[*expected_ruler_plan.reinforcement]->id : 0;
        const int expected_elite_gain = expected_ruler_plan.reinforcement_gain;
        std::vector<std::uint16_t> expected_ruler_members;
        for (const auto member : expected_ruler_plan.members) {
            expected_ruler_members.push_back(ruler_pool[member]->id);
        }

        if (!report(
                "auto-manage-all-player-cities",
                memory.auto_manage_cities(selected_cities, true))) {
            return 41;
        }
        std::vector<bazhen::CityInfo> managed_cities;
        if (!report(
                "auto-manage-readback",
                memory.read_player_cities(managed_cities))) {
            return 42;
        }

        std::uint64_t new_gold = 0;
        std::uint64_t new_supplies = 0;
        std::uint64_t new_troops = 0;
        bool assignments_valid = managed_cities.size() == player_cities.size();
        std::uint32_t weakest_frontline_troops =
            std::numeric_limits<std::uint32_t>::max();
        std::uint32_t strongest_nonfront_troops = 0;
        std::uint32_t weakest_frontline_supplies =
            std::numeric_limits<std::uint32_t>::max();
        std::uint32_t strongest_nonfront_supplies = 0;
        std::size_t managed_frontline_count = 0;
        for (const auto& city : managed_cities) {
            // 人员总数可能少于城市数；按通用规则允许空城、无太守或无军师。
            assignments_valid =
                assignments_valid &&
                city.importance ==
                    city.friendly_neighbors + city.enemy_neighbors;
            new_gold += city.gold;
            new_supplies += city.supplies;
            new_troops += city.troops;
            if (city.type == bazhen::CityType::Frontline) {
                ++managed_frontline_count;
                weakest_frontline_troops =
                    std::min(weakest_frontline_troops, city.troops);
                weakest_frontline_supplies =
                    std::min(weakest_frontline_supplies, city.supplies);
            } else {
                strongest_nonfront_troops =
                    std::max(strongest_nonfront_troops, city.troops);
                strongest_nonfront_supplies =
                    std::max(strongest_nonfront_supplies, city.supplies);
            }
            const char* type =
                city.type == bazhen::CityType::Frontline
                    ? "frontline"
                : city.type == bazhen::CityType::NearFrontline
                    ? "support"
                    : "rear";
            std::cout << "  managed " << city.name << " [" << type << "]"
                      << ", importance="
                      << static_cast<unsigned>(city.importance)
                      << ", governor=" << city.governor_name
                      << ", tactician="
                      << (city.tactician_name.empty() ? "-" : city.tactician_name)
                      << ", officers=" << city.officer_count
                      << ", gold/supplies/troops=" << city.gold << '/'
                      << city.supplies << '/' << city.troops << '\n';
        }

        const bool resources_conserved =
            old_gold == new_gold && old_supplies == new_supplies &&
            old_troops == new_troops;
        const bool frontline_resources_valid =
            managed_frontline_count == 0 ||
            (weakest_frontline_troops >= strongest_nonfront_troops &&
             weakest_frontline_supplies >= strongest_nonfront_supplies);

        const bazhen::Officer* managed_player = memory.player_officer();
        const bazhen::Officer* expected_elite =
            expected_elite_id ? memory.find_officer(expected_elite_id) : nullptr;
        const bool ruler_city_valid =
            managed_player &&
            std::all_of(expected_ruler_members.begin(), expected_ruler_members.end(),
                [&](std::uint16_t id) {
                    const auto* member = memory.find_officer(id);
                    return member && member->city_address == managed_player->city_address;
                }) &&
            (!expected_elite ||
             expected_elite->city_address == managed_player->city_address);
        std::cout << (ruler_city_valid ? "PASS" : "FAIL")
                  << " auto-manage-ruler-city-specialists: elite="
                  << (expected_elite ? expected_elite->name : "-")
                  << (expected_elite
                          ? "(gain=" + std::to_string(expected_elite_gain) + ")"
                          : "")
                  << '\n';

        // 所有当前势力金兰组都必须同城。圈子算法还包含相生，但金兰组是更容易
        // 从公开关系接口完整读回的强断言，可直接检查BFS不会拆组。
        std::vector<bazhen::OathGroup> oath_groups;
        if (!report(
                "auto-manage-oath-snapshot",
                memory.read_oath_groups(oath_groups))) {
            return 44;
        }
        bool all_oath_groups_clustered = true;
        std::size_t in_scope_oath_groups = 0;
        for (const auto& group : oath_groups) {
            std::vector<const bazhen::Officer*> members;
            for (const auto id : group.member_ids) {
                const auto* member = memory.find_officer(id);
                if (!member || member->force_address != managed_force) {
                    members.clear();
                    break;
                }
                members.push_back(member);
            }
            if (members.empty()) {
                continue;
            }
            ++in_scope_oath_groups;
            const auto expected_city = members.front()->city_address;
            const bool clustered = std::all_of(
                members.begin(), members.end(), [&](const auto* member) {
                    return member->city_address == expected_city;
                });
            all_oath_groups_clustered =
                all_oath_groups_clustered && clustered;
            std::cout << "  oath group members=" << members.size()
                      << ", clustered=" << (clustered ? "yes" : "no")
                      << '\n';
        }

        std::cout << (assignments_valid ? "PASS" : "FAIL")
                  << " auto-manage-role-and-city-metrics\n";
        std::cout << (resources_conserved ? "PASS" : "FAIL")
                  << " auto-manage-resource-conservation: "
                  << new_gold << '/' << new_supplies << '/' << new_troops
                  << '\n';
        std::cout << (frontline_resources_valid ? "PASS" : "FAIL")
                  << " auto-manage-frontline-resources\n";
        std::cout << (all_oath_groups_clustered ? "PASS" : "FAIL")
                  << " auto-manage-all-oath-groups-clustered: "
                  << in_scope_oath_groups << " groups\n";

        return assignments_valid && resources_conserved && frontline_resources_valid &&
                       ruler_city_valid && all_oath_groups_clustered
                   ? 0
                   : 43;
    }

    if (set_zhang_liao_affinity) {
        const auto pair_present = [](const std::vector<bazhen::AffinityGroup>& groups) {
            return std::any_of(
                groups.begin(), groups.end(), [](const bazhen::AffinityGroup& group) {
                    const auto related = group.primary_id == 663
                                             ? std::uint16_t{952}
                                         : group.primary_id == 952
                                             ? std::uint16_t{663}
                                             : std::uint16_t{};
                    return related != 0 &&
                           std::find(group.related_ids.begin(),
                                     group.related_ids.end(), related) !=
                               group.related_ids.end();
                });
        };
        std::vector<bazhen::AffinityGroup> before;
        if (!report("zhang-liao-affinity-before", memory.read_affinity_groups(before))) {
            return 40;
        }
        std::cout << (pair_present(before) ? "PRESENT" : "MISSING")
                  << " Zhang Liao / Liu Bei affinity before repair\n";
        if (!report(
                "zhang-liao-affinity",
                memory.set_affinity({663, 952}))) {
            return 40;
        }
        std::vector<bazhen::AffinityGroup> after;
        if (!report("zhang-liao-affinity-after", memory.read_affinity_groups(after)) ||
            !pair_present(after)) {
            std::cerr << "FAIL Zhang Liao / Liu Bei affinity missing after repair\n";
            return 40;
        }
        std::cout << "PASS Zhang Liao / Liu Bei affinity established, cache rebuilt, "
                     "and both sides set to adoration\n";
        return 0;
    }

    // 定点修复/验证模式：重新规范指定现有金兰组，清冲突宿命并设为敬爱。
    if (normalize_current_oath) {
        if (!report(
                "normalize-current-oath",
                memory.set_oath({952, 987}))) {
            return 32;
        }
        std::cout << "PASS current oath normalized: fixed conflicts removed and "
                     "pair intimacy set to adoration\n";
        return 0;
    }

    // 快捷功能测试会真实改动忠诚与行动力，因此先按原值分组保存；ScopeExit
    // 是最后保险，即使任一断言提前 return 也会尝试恢复。已对话位本来就是
    // 用户要求清除的消耗标志，没有通用方式恢复其精确历史值。
    const bool convenience_test =
        argc > 1 && std::string_view(argv[1]) == "--convenience-test";
    if (convenience_test) {
        const std::uintptr_t player_force = player->force_address;
        const std::uint16_t player_id = player->id;
        const std::uint8_t player_loyalty = player->loyalty;
        // 以“旧忠诚值”为 key 分组，恢复时可一次 set_loyalty 写回同值的一批人。
        std::unordered_map<int, std::unordered_set<std::uint16_t>> loyalty_restore;
        std::size_t expected_loyalty_changes = 0;
        std::uint16_t outside_force_id = 0;
        std::uint8_t outside_force_loyalty = 0;
        for (const auto& officer : memory.officers()) {
            if (!outside_force_id && officer.force_address != player_force &&
                officer.loyalty > 0 && officer.loyalty < 100) {
                outside_force_id = officer.id;
                outside_force_loyalty = officer.loyalty;
            }
            if (officer.force_address != player_force || officer.is_player ||
                officer.loyalty == 0 || officer.loyalty >= 100) {
                continue;
            }
            loyalty_restore[officer.loyalty].insert(officer.id);
            ++expected_loyalty_changes;
        }
        bool loyalty_restored = false;
        ScopeExit restore_loyalty{[&] {
            if (loyalty_restored) {
                return;
            }
            for (const auto& [value, ids] : loyalty_restore) {
                memory.set_loyalty(ids, value);
            }
        }};
        // 若当前势力人人已满忠，临时把一名 100 忠武将降为 99，构造可重复测试夹具。
        if (expected_loyalty_changes == 0) {
            const bazhen::Officer* fixture = nullptr;
            for (const auto& officer : memory.officers()) {
                if (officer.force_address == player_force && !officer.is_player &&
                    officer.loyalty == 100) {
                    fixture = &officer;
                    break;
                }
            }
            if (!fixture) {
                std::cerr << "FAIL current-force-loyalty-fixture: no eligible officer\n";
                return 31;
            }
            const std::uint16_t fixture_id = fixture->id;
            loyalty_restore[100].insert(fixture_id);
            expected_loyalty_changes = 1;
            if (!report(
                    "current-force-loyalty-fixture",
                    memory.set_loyalty({fixture_id}, 99))) {
                return 31;
            }
        }
        if (!report(
                "current-force-max-loyalty",
                memory.maximize_player_force_loyalty())) {
            return 31;
        }
        std::size_t verified_loyalty_changes = 0;
        bool loyalty_ok = true;
        for (const auto& [value, ids] : loyalty_restore) {
            (void)value;
            for (const auto id : ids) {
                const bazhen::Officer* current = memory.find_officer(id);
                loyalty_ok = loyalty_ok && current && current->loyalty == 100;
                ++verified_loyalty_changes;
            }
        }
        const bazhen::Officer* current_player = memory.find_officer(player_id);
        const bazhen::Officer* outside_force =
            outside_force_id ? memory.find_officer(outside_force_id) : nullptr;
        loyalty_ok = loyalty_ok && current_player &&
                     current_player->loyalty == player_loyalty &&
                     (!outside_force_id ||
                      (outside_force &&
                       outside_force->loyalty == outside_force_loyalty)) &&
                     verified_loyalty_changes == expected_loyalty_changes;
        std::cout << (loyalty_ok ? "PASS" : "FAIL")
                  << " current-force-loyalty-scope: changed="
                  << verified_loyalty_changes
                  << ", player skipped, outside force unchanged\n";
        bool restore_ok = true;
        for (const auto& [value, ids] : loyalty_restore) {
            restore_ok = report(
                             "current-force-loyalty-restore",
                             memory.set_loyalty(ids, value)) &&
                         restore_ok;
        }
        if (restore_ok) {
            loyalty_restored = true;
            restore_loyalty.action = {};
        }
        if (!loyalty_ok || !restore_ok) {
            return 32;
        }

        // 连续清两次对话标志：第一次可能有改动，第二次必须为 0，验证幂等性。
        std::size_t first_clear = 0;
        std::size_t second_clear = 0;
        if (!report(
                "unlimited-talk-first-pass",
                memory.clear_talked_flags(&first_clear)) ||
            !report(
                "unlimited-talk-idempotent-pass",
                memory.clear_talked_flags(&second_clear)) ||
            second_clear != 0) {
            std::cerr << "FAIL unlimited-talk-readback: first=" << first_clear
                      << ", second=" << second_clear << '\n';
            return 33;
        }
        std::cout << "PASS unlimited-talk-readback: cleared=" << first_clear
                  << ", second pass=0\n";

        current_player = memory.player_officer();
        if (!current_player) {
            std::cerr << "FAIL action-point-player: current player disappeared\n";
            return 34;
        }
        HANDLE process = OpenProcess(
            PROCESS_QUERY_INFORMATION | PROCESS_VM_OPERATION |
                PROCESS_VM_READ | PROCESS_VM_WRITE,
            FALSE,
            memory.process_id());
        if (!process) {
            std::cerr << "FAIL action-point-open-process: " << GetLastError() << '\n';
            return 35;
        }
        ScopeExit close_process{[&] { CloseHandle(process); }};
        constexpr std::uintptr_t action_point_offset = 0xEE;
        const std::uintptr_t action_address =
            current_player->address + action_point_offset;
        std::uint8_t original_action{};
        SIZE_T transferred = 0;
        if (!ReadProcessMemory(
                process,
                reinterpret_cast<LPCVOID>(action_address),
                &original_action,
                sizeof(original_action),
                &transferred) ||
            transferred != sizeof(original_action)) {
            std::cerr << "FAIL action-point-snapshot\n";
            return 36;
        }
        bool action_restored = false;
        ScopeExit restore_action{[&] {
            if (!action_restored) {
                SIZE_T ignored = 0;
                WriteProcessMemory(
                    process,
                    reinterpret_cast<LPVOID>(action_address),
                    &original_action,
                    sizeof(original_action),
                    &ignored);
            }
        }};
        const auto write_test_action = [&](std::uint8_t value) {
            SIZE_T written = 0;
            return WriteProcessMemory(
                       process,
                       reinterpret_cast<LPVOID>(action_address),
                       &value,
                       sizeof(value),
                       &written) &&
                   written == sizeof(value);
        };
        bool raised = false;
        std::uint8_t result_value = 0;
        if (!write_test_action(50) ||
            !report(
                "unlimited-action-raise",
                memory.ensure_player_action_points(
                    200, &raised, &result_value)) ||
            !raised || result_value != 200) {
            std::cerr << "FAIL unlimited-action-raise-readback: raised=" << raised
                      << ", value=" << static_cast<unsigned>(result_value) << '\n';
            return 37;
        }
        raised = true;
        result_value = 0;
        if (!write_test_action(225) ||
            !report(
                "unlimited-action-preserve-higher",
                memory.ensure_player_action_points(
                    200, &raised, &result_value)) ||
            raised || result_value != 225) {
            std::cerr << "FAIL unlimited-action-preserve-readback: raised="
                      << raised << ", value="
                      << static_cast<unsigned>(result_value) << '\n';
            return 38;
        }
        if (!write_test_action(original_action)) {
            std::cerr << "FAIL action-point-restore\n";
            return 39;
        }
        action_restored = true;
        restore_action.action = {};
        std::cout << "PASS convenience features; loyalty/AP restored, talk flags cleared\n";
        return 0;
    }

    // 金兰持久性测试：移除后等待 10 秒再读，确认不是只改了短期显示缓存；
    // 默认随后恢复原组，附加 --leave-removed 才故意保留移除后的状态。
    const bool oath_persistence_test =
        argc > 1 && std::string_view(argv[1]) == "--oath-persistence-test";
    if (oath_persistence_test) {
        const bool leave_removed =
            argc > 2 && std::string_view(argv[2]) == "--leave-removed";
        constexpr std::uint16_t target_ids[] = {2001, 2002, 2014, 2016};
        const std::unordered_set<std::uint16_t> targets(
            std::begin(target_ids), std::end(target_ids));
        std::vector<bazhen::OathGroup> original_groups;
        if (!report("oath-persistence-snapshot", memory.read_oath_groups(original_groups))) {
            return 5;
        }
        std::vector<std::unordered_set<std::uint16_t>> groups_to_restore;
        for (const auto& group : original_groups) {
            if (std::any_of(
                    group.member_ids.begin(),
                    group.member_ids.end(),
                    [&](std::uint16_t id) { return targets.contains(id); })) {
                groups_to_restore.emplace_back(
                    group.member_ids.begin(), group.member_ids.end());
            }
        }
        if (groups_to_restore.empty()) {
            std::cerr << "FAIL oath-persistence-fixture: target groups are absent\n";
            return 6;
        }

        const auto targets_still_grouped = [&](const std::vector<bazhen::OathGroup>& groups) {
            return std::any_of(
                groups.begin(), groups.end(), [&](const bazhen::OathGroup& group) {
                    return std::any_of(
                        group.member_ids.begin(),
                        group.member_ids.end(),
                        [&](std::uint16_t id) { return targets.contains(id); });
                });
        };

        bool test_ok = report("oath-persistence-remove", memory.remove_from_oath(targets));
        std::vector<bazhen::OathGroup> current_groups;
        test_ok = report(
                      "oath-persistence-immediate-read",
                      memory.read_oath_groups(current_groups)) &&
                  !targets_still_grouped(current_groups) && test_ok;
        std::this_thread::sleep_for(std::chrono::seconds(10));
        current_groups.clear();
        test_ok = report(
                      "oath-persistence-delayed-read",
                      memory.read_oath_groups(current_groups)) &&
                  !targets_still_grouped(current_groups) && test_ok;
        if (!leave_removed) {
            for (const auto& group : groups_to_restore) {
                test_ok = report(
                              "oath-persistence-restore",
                              memory.set_oath(group)) &&
                          test_ok;
            }
        }
        std::cout << (test_ok ? "PASS" : "FAIL")
                  << " oath-persistence: removed relationships stayed absent for 10 seconds; "
                  << (leave_removed ? "left removed\n" : "original groups restored\n");
        return test_ok ? 0 : 7;
    }

    // 分别验证添加相生弹窗对应的两种图形：
    // star（默认）只连主武将到候选人；cross（交叉）还补齐候选人之间的边。
    const bool affinity_add_mode_test =
        argc > 1 && std::string_view(argv[1]) == "--affinity-add-mode-test";
    if (affinity_add_mode_test) {
        constexpr std::uint16_t primary_id = 2001;
        const std::unordered_set<std::uint16_t> related_ids{2002, 2003};
        const std::vector<bazhen::AffinityPair> star_pairs{
            {2001, 2002}, {2001, 2003}};
        const std::vector<bazhen::AffinityPair> fixture_pairs{
            {2001, 2002}, {2001, 2003}, {2002, 2003}};
        const auto pair_present = [](
                                      const std::vector<bazhen::AffinityGroup>& groups,
                                      const bazhen::AffinityPair& pair) {
            return std::any_of(
                groups.begin(), groups.end(), [&](const bazhen::AffinityGroup& group) {
                    const auto related_id = group.primary_id == pair.left_id
                                                ? pair.right_id
                                            : group.primary_id == pair.right_id
                                                ? pair.left_id
                                                : 0;
                    return related_id != 0 &&
                           std::find(
                               group.related_ids.begin(),
                               group.related_ids.end(),
                               related_id) != group.related_ids.end();
                });
        };

        std::vector<bazhen::AffinityGroup> groups;
        if (!report("affinity-add-snapshot", memory.read_affinity_groups(groups))) {
            return 8;
        }
        std::vector<bazhen::AffinityPair> initially_present;
        for (const auto& pair : fixture_pairs) {
            if (pair_present(groups, pair)) {
                initially_present.push_back(pair);
            }
        }
        if (!initially_present.empty()) {
            const bool cleanup_first =
                argc > 2 && std::string_view(argv[2]) == "--cleanup-first";
            if (!cleanup_first ||
                !report(
                    "affinity-add-recover-fixture",
                    memory.remove_affinities(initially_present))) {
                std::cerr << "FAIL affinity-add-fixture: test pairs already exist\n";
                return 9;
            }
        }

        bool cleanup_needed = false;
        std::vector<bazhen::AffinityPair> cleanup_pairs;
        ScopeExit cleanup_affinity_fixture{[&] {
            if (cleanup_needed) {
                memory.remove_affinities(cleanup_pairs);
            }
        }};

        if (!report(
                "affinity-add-star",
                memory.add_affinities_to_primary(primary_id, related_ids, false))) {
            return 10;
        }
        cleanup_needed = true;
        cleanup_pairs = star_pairs;
        groups.clear();
        if (!report("affinity-add-star-readback", memory.read_affinity_groups(groups)) ||
            !pair_present(groups, fixture_pairs[0]) ||
            !pair_present(groups, fixture_pairs[1]) ||
            pair_present(groups, fixture_pairs[2])) {
            std::cerr << "FAIL affinity-add-star-shape: candidate pair was unexpectedly created\n";
            return 11;
        }
        std::vector<std::uint16_t> candidates;
        if (!report(
                "affinity-add-candidate-filter",
                memory.read_affinity_candidates(primary_id, candidates)) ||
            std::find(candidates.begin(), candidates.end(), 2002) != candidates.end() ||
            std::find(candidates.begin(), candidates.end(), 2003) != candidates.end()) {
            std::cerr << "FAIL affinity-add-candidate-filter: existing affinity was offered\n";
            return 11;
        }
        if (!report("affinity-add-star-cleanup", memory.remove_affinities(star_pairs))) {
            return 12;
        }
        cleanup_needed = false;

        if (!report(
                "affinity-add-cross",
                memory.add_affinities_to_primary(primary_id, related_ids, true))) {
            return 13;
        }
        cleanup_needed = true;
        cleanup_pairs = fixture_pairs;
        groups.clear();
        if (!report("affinity-add-cross-readback", memory.read_affinity_groups(groups)) ||
            !std::all_of(
                fixture_pairs.begin(),
                fixture_pairs.end(),
                [&](const bazhen::AffinityPair& pair) {
                    return pair_present(groups, pair);
                })) {
            std::cerr << "FAIL affinity-add-cross-shape: complete graph is missing a pair\n";
            return 14;
        }
        if (!report("affinity-add-cross-cleanup", memory.remove_affinities(fixture_pairs))) {
            return 15;
        }
        cleanup_needed = false;
        groups.clear();
        if (!report("affinity-add-final-readback", memory.read_affinity_groups(groups)) ||
            std::any_of(
                fixture_pairs.begin(),
                fixture_pairs.end(),
                [&](const bazhen::AffinityPair& pair) {
                    return pair_present(groups, pair);
                })) {
            std::cerr << "FAIL affinity-add-cleanup-readback: fixture relation remains\n";
            return 16;
        }
        std::cout << "PASS affinity-add modes: star and cross shapes verified; fixture removed\n";
        return 0;
    }

    // 只读模式必须在任何写入测试前结束。
    if (read_only) {
        std::cout << "PASS read-only run complete\n";
        return 0;
    }

    // 以下是完整写入回归。关系测试绝不能假设“测试用关系本来不存在”，因为
    // 用户可能已经在真实测试局里建立了任意相生。先把全部普通相生边规范化
    // 为 (小ID, 大ID) 的集合；退出前对当前集合做精确差分：多出来的删掉、
    // 少掉的逐条重建。刘备—张辽曾因这里只恢复局部夹具而丢失，这个全量快照
    // 就是针对该事故增加的保护。
    const auto collect_affinity_pairs = [](
                                            const std::vector<bazhen::AffinityGroup>& groups) {
        std::unordered_set<std::uint32_t> pairs;
        for (const auto& group : groups) {
            for (const auto related_id : group.related_ids) {
                const auto left = std::min(group.primary_id, related_id);
                const auto right = std::max(group.primary_id, related_id);
                pairs.insert((static_cast<std::uint32_t>(left) << 16) | right);
            }
        }
        return pairs;
    };
    std::vector<bazhen::AffinityGroup> initial_affinity_groups;
    if (!report(
            "affinity-full-snapshot",
            memory.read_affinity_groups(initial_affinity_groups))) {
        return 5;
    }
    const auto original_affinity_pairs =
        collect_affinity_pairs(initial_affinity_groups);

    // 固定测试 ID 是已知的古武将夹具；运行前同时记录他们原有金兰分组。
    constexpr std::uint16_t oath_fixture_ids[] = {2001, 2002, 2014, 2016};
    const std::unordered_set<std::uint16_t> oath_fixtures(
        std::begin(oath_fixture_ids), std::end(oath_fixture_ids));
    std::vector<bazhen::OathGroup> original_fixture_groups;
    {
        std::vector<bazhen::OathGroup> initial_groups;
        if (!report("oath-fixture-snapshot", memory.read_oath_groups(initial_groups))) {
            return 5;
        }
        for (const auto& group : initial_groups) {
            if (std::any_of(
                    group.member_ids.begin(),
                    group.member_ids.end(),
                    [&](std::uint16_t id) { return oath_fixtures.contains(id); })) {
                original_fixture_groups.push_back(group);
            }
        }
    }
    // 恢复策略：先读当前关系，把测试武将从现有组移出，再逐组重建原始快照。
    // 每一步用 `... && restored` 累积错误，确保前一步失败也尽量继续恢复其余组。
    const auto restore_oath_fixture_state = [&] {
        bool restored = true;
        std::vector<bazhen::OathGroup> current_groups;
        const auto read_result = memory.read_oath_groups(current_groups);
        restored = read_result.ok;
        if (read_result.ok) {
            const bool has_fixture_relation = std::any_of(
                current_groups.begin(),
                current_groups.end(),
                [&](const bazhen::OathGroup& group) {
                    return std::any_of(
                        group.member_ids.begin(),
                        group.member_ids.end(),
                        [&](std::uint16_t id) {
                            return oath_fixtures.contains(id);
                        });
                });
            if (has_fixture_relation) {
                restored = memory.remove_from_oath(oath_fixtures).ok && restored;
            }
        }
        for (const auto& group : original_fixture_groups) {
            restored = memory
                           .set_oath(std::unordered_set<std::uint16_t>(
                               group.member_ids.begin(), group.member_ids.end()))
                           .ok &&
                       restored;
        }
        return restored;
    };
    const auto restore_affinity_fixture_state = [&] {
        std::vector<bazhen::AffinityGroup> current_groups;
        if (!memory.read_affinity_groups(current_groups).ok) {
            return false;
        }
        auto current_pairs = collect_affinity_pairs(current_groups);

        // 先删除测试额外创建的边，既恢复用户状态，也释放固定关系池槽位，随后
        // 才有足够空间补回丢失边。remove_affinities 支持批量并只重建一次缓存。
        std::vector<bazhen::AffinityPair> added_pairs;
        for (const auto key : current_pairs) {
            if (original_affinity_pairs.contains(key)) {
                continue;
            }
            added_pairs.push_back({
                static_cast<std::uint16_t>(key >> 16),
                static_cast<std::uint16_t>(key & 0xFFFF)});
        }
        if (!added_pairs.empty() && !memory.remove_affinities(added_pairs).ok) {
            return false;
        }

        current_groups.clear();
        if (!memory.read_affinity_groups(current_groups).ok) {
            return false;
        }
        current_pairs = collect_affinity_pairs(current_groups);
        for (const auto key : original_affinity_pairs) {
            if (current_pairs.contains(key)) {
                continue;
            }
            const auto left = static_cast<std::uint16_t>(key >> 16);
            const auto right = static_cast<std::uint16_t>(key & 0xFFFF);
            if (!memory.set_affinity({left, right}).ok) {
                return false;
            }
        }

        // “调用都成功”仍不够，最后重新读取并要求集合逐项完全相等。
        current_groups.clear();
        return memory.read_affinity_groups(current_groups).ok &&
               collect_affinity_pairs(current_groups) == original_affinity_pairs;
    };
    ScopeExit restore_oath_fixtures{
        [&] {
            restore_oath_fixture_state();
            restore_affinity_fixture_state();
        }};

    const bazhen::Officer* eligible = nullptr;
    const bazhen::Officer* zero = nullptr;
    const bazhen::Officer* full = nullptr;
    for (const auto& officer : memory.officers()) {
        if (!eligible && !officer.is_player && officer.loyalty > 0 && officer.loyalty < 100) {
            eligible = &officer;
        }
        if (!zero && !officer.is_player && officer.loyalty == 0) {
            zero = &officer;
        }
        if (!full && !officer.is_player && officer.loyalty == 100) {
            full = &officer;
        }
    }
    if (!eligible || !zero || !full) {
        std::cerr << "FAIL loyalty-fixtures: missing eligible/zero/full officer\n";
        return 5;
    }
    const std::uint16_t eligible_id = eligible->id;
    const std::uint16_t zero_id = zero->id;
    const std::uint16_t full_id = full->id;
    const std::uint16_t player_id = player->id;
    const int eligible_original = eligible->loyalty;
    const int player_original = player->loyalty;
    if (!report(
            "loyalty-maximize",
            memory.maximize_loyalty({eligible_id, zero_id, full_id, player_id}))) {
        return 6;
    }
    const bool loyalty_rule_ok =
        memory.find_officer(eligible_id)->loyalty == 100 &&
        memory.find_officer(zero_id)->loyalty == 0 &&
        memory.find_officer(full_id)->loyalty == 100 &&
        memory.find_officer(player_id)->loyalty == player_original;
    std::cout << (loyalty_rule_ok ? "PASS" : "FAIL")
              << " loyalty-rule-readback: eligible->100, player/zero/full skipped\n";

    const bool restored = report(
        "loyalty-restore",
        memory.set_loyalty({eligible_id}, eligible_original));
    if (!loyalty_rule_ok || !restored) {
        return 7;
    }

    // 功能链测试：新建金兰、交叉相生、相生转金兰、读取/移除/恢复金兰。
    if (!report("oath", memory.set_oath({2001, 2002}))) {
        return 8;
    }
    // These are the relations the user created for Wu Qi. They already exist
    // in the fixed table; this also verifies that existing records are rebuilt
    // into the runtime cache used by the in-game relationship page.
    if (!report("affinity", memory.set_affinity({2014, 2016, 2070}))) {
        return 9;
    }
    if (!report("oath-conversion-setup", memory.set_affinity({2014, 2016}))) {
        return 10;
    }
    if (!report("oath-conversion", memory.set_oath({2014, 2016}))) {
        return 11;
    }
    std::vector<bazhen::OathGroup> oath_groups;
    if (!report("oath-groups", memory.read_oath_groups(oath_groups))) {
        return 12;
    }
    const auto has_pair = [&]() {
        for (const auto& group : oath_groups) {
            const std::unordered_set<std::uint16_t> members(
                group.member_ids.begin(), group.member_ids.end());
            if (members.contains(2014) && members.contains(2016)) {
                return true;
            }
        }
        return false;
    };
    if (!has_pair()) {
        std::cerr << "FAIL oath-groups-readback: Wu Qi / Yue Fei group missing\n";
        return 13;
    }
    if (!report("oath-remove-member", memory.remove_from_oath({2014}))) {
        return 14;
    }
    oath_groups.clear();
    if (!report("oath-groups-after-remove", memory.read_oath_groups(oath_groups)) ||
        has_pair()) {
        std::cerr << "FAIL oath-remove-readback: removed member still grouped\n";
        return 15;
    }
    if (!report("oath-restore-after-test", memory.set_oath({2014, 2016}))) {
        return 16;
    }
    oath_groups.clear();
    if (!report("oath-groups-after-restore", memory.read_oath_groups(oath_groups)) ||
        !has_pair()) {
        std::cerr << "FAIL oath-restore-readback: restored group missing\n";
        return 17;
    }
    const auto larger_group = std::find_if(
        oath_groups.begin(), oath_groups.end(), [](const bazhen::OathGroup& group) {
            return group.member_ids.size() >= 3;
        });
    if (larger_group != oath_groups.end()) {
        const std::unordered_set<std::uint16_t> original_members(
            larger_group->member_ids.begin(), larger_group->member_ids.end());
        const std::uint16_t removed_id = larger_group->member_ids.front();
        if (!report("oath-remove-from-larger-group", memory.remove_from_oath({removed_id}))) {
            return 18;
        }
        oath_groups.clear();
        if (!report(
                "oath-larger-group-after-remove",
                memory.read_oath_groups(oath_groups))) {
            return 19;
        }
        std::unordered_set<std::uint16_t> remaining_members = original_members;
        remaining_members.erase(removed_id);
        const auto contains_group = [&](const std::unordered_set<std::uint16_t>& expected) {
            return std::any_of(
                oath_groups.begin(),
                oath_groups.end(),
                [&](const bazhen::OathGroup& group) {
                    const std::unordered_set<std::uint16_t> actual(
                        group.member_ids.begin(), group.member_ids.end());
                    return std::all_of(
                        expected.begin(), expected.end(),
                        [&](std::uint16_t id) { return actual.contains(id); });
                });
        };
        if (!contains_group(remaining_members)) {
            std::cerr << "FAIL oath-larger-group-readback: remaining members split\n";
            return 20;
        }
        if (!report(
                "oath-restore-larger-group",
                memory.set_oath(original_members))) {
            return 21;
        }
        oath_groups.clear();
        if (!report(
                "oath-larger-group-after-restore",
                memory.read_oath_groups(oath_groups)) ||
            !contains_group(original_members)) {
            std::cerr << "FAIL oath-larger-group-restore-readback\n";
            return 22;
        }
    } else {
        std::cout << "SKIP oath-larger-group: no current 3-4 member group\n";
    }

    // 相生管理页数据规则：主武将按相生数量降序；仅有一条且该对已经在前面
    // 出现的“重复单例组”不再显示。随后真实移除一对、读回确认，再重新建立。
    std::vector<bazhen::AffinityGroup> affinity_groups;
    if (!report(
            "affinity-groups",
            memory.read_affinity_groups(affinity_groups)) ||
        affinity_groups.empty()) {
        std::cerr << "FAIL affinity-groups-readback: no current affinity group\n";
        return 23;
    }
    for (std::size_t index = 1; index < affinity_groups.size(); ++index) {
        if (affinity_groups[index - 1].related_ids.size() <
            affinity_groups[index].related_ids.size()) {
            std::cerr << "FAIL affinity-group-order: counts are not descending\n";
            return 24;
        }
    }
    std::unordered_set<std::uint32_t> displayed_affinity_pairs;
    for (const auto& group : affinity_groups) {
        for (const auto related_id : group.related_ids) {
            const auto left = std::min(group.primary_id, related_id);
            const auto right = std::max(group.primary_id, related_id);
            const auto key = (static_cast<std::uint32_t>(left) << 16) | right;
            if (group.related_ids.size() == 1 &&
                displayed_affinity_pairs.contains(key)) {
                std::cerr << "FAIL affinity-singleton-dedup: repeated singleton group\n";
                return 25;
            }
            displayed_affinity_pairs.insert(key);
        }
    }
    const bazhen::AffinityPair test_affinity{
        affinity_groups.front().primary_id,
        affinity_groups.front().related_ids.front()};
    const auto has_affinity_pair = [&]() {
        return std::any_of(
            affinity_groups.begin(),
            affinity_groups.end(),
            [&](const bazhen::AffinityGroup& group) {
                const auto related_id = group.primary_id == test_affinity.left_id
                                            ? test_affinity.right_id
                                        : group.primary_id == test_affinity.right_id
                                            ? test_affinity.left_id
                                            : 0;
                return related_id != 0 &&
                       std::find(
                           group.related_ids.begin(),
                           group.related_ids.end(),
                           related_id) != group.related_ids.end();
            });
    };
    if (!report(
            "affinity-remove-pair",
            memory.remove_affinities({test_affinity}))) {
        return 26;
    }
    affinity_groups.clear();
    if (!report(
            "affinity-groups-after-remove",
            memory.read_affinity_groups(affinity_groups)) ||
        has_affinity_pair()) {
        std::cerr << "FAIL affinity-remove-readback: removed pair still present\n";
        return 27;
    }
    if (!report(
            "affinity-restore-after-test",
            memory.set_affinity(
                {test_affinity.left_id, test_affinity.right_id}))) {
        return 28;
    }
    affinity_groups.clear();
    if (!report(
            "affinity-groups-after-restore",
            memory.read_affinity_groups(affinity_groups)) ||
        !has_affinity_pair()) {
        std::cerr << "FAIL affinity-restore-readback: restored pair missing\n";
        return 29;
    }
    if (!restore_oath_fixture_state()) {
        std::cerr << "FAIL oath-fixture-restore: pre-test oath state was not restored\n";
        return 30;
    }
    if (!restore_affinity_fixture_state()) {
        std::cerr << "FAIL affinity-full-restore: pre-test affinity state was not restored\n";
        return 31;
    }
    restore_oath_fixtures.action = {};
    std::cout << "PASS full live test complete; loyalty, oath, and full affinity snapshot restored\n";
    return 0;
}
