#pragma once

#include <Windows.h>
#include "city_classification.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bazhen {

namespace affinity_removal { struct Record; struct Snapshot; struct Plan; }

// 武将列表“关系”列使用的关系类型。父母指针虽然只保存在子女对象上，刷新
// 快照时会补成双向关系，因此父母也能在自己的关系列表中看到子女。
enum class OfficerRelationType : std::uint8_t {
    Oath,
    Affinity,
    FatherChild,
    MotherChild,
    Spouse,
};

struct OfficerRelation {
    OfficerRelationType type{OfficerRelationType::Affinity};
    std::uint16_t related_id{};
};

// -----------------------------------------------------------------------------
// Officer：修改器在自己进程中保存的“武将快照”
// -----------------------------------------------------------------------------
// 游戏真正的武将对象位于 SAN8RPK.exe 的进程内存中。我们不能把那个对象
// 直接当成 C++ 对象长期保存，因为游戏随时可能换场景、读档或释放内存。
// refresh_officers() 每次都会读取游戏内存，然后把界面需要的字段复制到这个
// 普通结构体中。界面只读 Officer；真正修改游戏时，再用 address 找回原对象。
//
// 初学者提示：
// - std::uint16_t / std::uint8_t 是“位数固定”的无符号整数，适合对应内存字段；
// - std::uintptr_t 是足以保存一个内存地址的整数类型；
// - 尾部的 {} 表示值初始化，数字会从 0 开始，bool 会从 false 开始。
struct Officer {
    std::uint16_t id{};
    std::uintptr_t address{};
    std::uint16_t status{};
    // status_address 指向游戏的“身份类型对象”（君主/太守/军师/一般等）；
    // city_address 指向武将当前所在城市。智能城市管理需要成对修改并校验它们。
    std::uintptr_t status_address{};
    std::uintptr_t city_address{};
    std::uintptr_t force_address{};
    // 运行时武将对象直接保存父亲和母亲的武将对象指针；0表示未设置。
    std::uintptr_t father_address{};
    std::uintptr_t mother_address{};
    std::uint16_t force_leader_id{};
    std::string name;
    // 固定取自英雄集结原始剧本，不随当前存档中的投奔、灭亡或调动变化。
    std::string historical_faction;
    std::string faction;
    // city 是给界面看的城市名；city_address 才是写内存时使用的稳定对象地址。
    std::string city;
    std::uint8_t leadership{};
    std::uint8_t martial{};
    std::uint8_t intelligence{};
    std::uint8_t politics{};
    std::uint8_t charisma{};
    // 游戏隐藏相性值，范围0～149。它不是“已经结成相生”的关系，而是
    // 武将之间天生合不合拍的环形坐标；0和149只差1，一键管理用它把最后
    // 剩余的散人安排给相性更接近的太守。
    std::uint8_t compatibility{};
    // v1.1.0运行时对象+0x30：0男、1女；未知值不允许添加配偶。
    std::uint8_t sex{0xFF};
    std::uint8_t loyalty{};
    std::uint16_t civil_fame{};
    std::uint16_t martial_fame{};
    std::uint16_t infamy{};
    // 两个奇才槽都保存“奇才定义对象”的指针，对象+0x08才是编号。编号属于
    // 同一套目录：卧龙7、凤雏8、王佐11、狼顾13、兵贵神速14、深谋远虑26。
    // 若某个可选指针暂时无效则保持0，不能因此丢掉整名武将。
    std::uint16_t primary_talent_id{};
    std::uint16_t secondary_talent_id{};

    // 三个太守分均放大100倍保存，避免浮点数比较造成边界不稳定。例如80.25
    // 保存为8025。刷新时按默认权重计算；执行人员管理时再按界面配置重算。
    // 王佐优先属于独立分配步骤，不混入这些五维分数。
    int frontline_governor_score{};
    int near_frontline_governor_score{};
    int rear_governor_score{};
    // 顶级谋士分可叠加：兵贵神速4、卧龙3、狼顾2、凤雏1。
    int elite_strategist_score{};
    // 政治军师分独立于顶级谋士分：任一奇才槽含王佐为5，否则0。
    int political_tactician_score{};
    // 金兰、相生数量仍供各自管理页面使用；relation_count及relations汇总
    // 金兰、相生、双向父子/母子和配偶。同一人有多种关系时只保留最强类型，
    // 供主列表、关系明细及关系组核心排序使用。
    std::size_t oath_count{};
    std::size_t affinity_count{};
    std::size_t relation_count{};
    std::vector<OfficerRelation> relations;
    // 圈子专用有向邻居：基于完整快照判定亲子方向，不改变上面的双向关系显示。
    std::vector<std::uint16_t> circle_summon_ids;
    bool is_player{};
    bool is_free{};

    // 根据武将历史最高名声计算普通相生栏：基础4格，最高8格。
    // 金兰和配偶属于特殊关系，不消耗这里计算的普通相生栏。
    [[nodiscard]] int affinity_capacity() const;
};

// 所有可能失败的内存操作都返回这个结构，而不是只返回 true/false。
// ok 供代码判断成败，message 直接显示到界面底部状态栏，方便用户知道
// 哪一步成功、哪一步被安全取消，以及失败时是否完成了回滚。
struct OperationResult {
    bool ok{};
    std::string message;
};

struct OathGroup {
    // 一个金兰组最多4人。这里只保存武将ID，不保存裸指针，刷新后更安全。
    std::vector<std::uint16_t> member_ids;
};

struct SpouseGroup {
    // 配偶边的连通组，不表示成员两两都是配偶。
    std::vector<std::uint16_t> member_ids;
};

struct AffinityPair {
    // 一条无方向的相生边。left/right 只是存储顺序，不表示谁主动。
    std::uint16_t left_id{};
    std::uint16_t right_id{};
};

struct AffinityGroup {
    // “显示相生”页面为了易读，把无方向的相生网络临时整理成：
    // 主武将一行 + 与他相生的若干武将。该结构不是游戏原生数据格式。
    std::uint16_t primary_id{};
    std::vector<std::uint16_t> related_ids;
};

// “关系圈”页面先按金兰、相生、父母子女和配偶生成不可拆的硬关系圈；
// 剩余武将再按英雄集结历史阵营生成战友圈。界面会先筛选武将再调用本算法，
// 所以类型和关系值都以筛选后重新形成的圈子为准；最后的散人进入无归属圈。
enum class RelationCircleMemberType : std::uint8_t {
    Oath,
    FatherChild,
    MotherChild,
    Spouse,
    Affinity,
    Teammate,
    Unassigned,
};

struct RelationCircleMember {
    std::uint16_t officer_id{};
    RelationCircleMemberType type{RelationCircleMemberType::Teammate};
    int relationship_value{};
    // 与圈子使用同一份分配快照。筛选只改变成圈范围，不裁掉直接关系明细。
    std::vector<OfficerRelation> relations;
};

struct RelationCircle {
    bool historical_only{};
    bool unassigned{};
    std::vector<RelationCircleMember> members;
};

// “一键管理人员”弹窗使用的城市快照。与 Officer 一样，它只是把目标进程中的
// 数据复制到修改器本地，界面不会拿这里的数值直接写游戏。
struct CityInfo {
    std::uint16_t id{};
    std::string name;
    bool is_capital{};
    bool is_frontline{};
    bool ruler_dispatch_frontline{};
    bool bandit_support{};
    CityType type{CityType::Rear};
    std::uint16_t frontline_distance{};
    // 重要程度是全部有势力邻城数；友方连接含己方和同盟剩余超过3个月的城市。
    std::uint8_t importance{};
    std::uint8_t friendly_neighbors{};
    std::uint8_t enemy_neighbors{};
    std::uint16_t governor_id{};
    std::uint16_t tactician_id{};
    std::string governor_name;
    std::string tactician_name;
    // 本次Attach会话中智能分配记录的战时备选，不是游戏中的正式任职。
    std::optional<std::uint16_t> wartime_tactician_id;
    std::string wartime_tactician_name;
    std::size_t officer_count{};
    std::size_t maximum_officer_count{};
    std::optional<std::uint8_t> compatibility;
    std::uint32_t total_leadership{};
    std::uint32_t total_martial{};
    std::uint32_t total_intelligence{};
    std::uint32_t total_politics{};
    // 统、武、智、政逐人转换后的有效能力总和；原始总和保留供悬停对照。
    std::array<double, 4> effective_ability_totals{};
    std::uint32_t gold{};
    std::uint32_t supplies{};
    std::uint32_t troops{};
    // 当前剿匪对象（贼王、山越头目等），不依赖普通有效武将列表。
    std::string bandit_leader_name;
    std::uint32_t bandit_troops{};
};

struct CityManagementTypeConfig {
    int officer_weight{};
    int target_leadership{};
    int target_martial{};
    int target_intelligence{};
    int target_politics{};
};

// 太守五维权重只看同一城市类型一行内的相对比例，不要求合计为100。
struct GovernorScoreWeights {
    int leadership{};
    int martial{};
    int intelligence{};
    int politics{};
    int charisma{};
};

// 按武将 ID 保存在本地，仅用于智能分配。金兰页按成员选择，其他两页按关系对选择。
struct AllocationExclusions {
    std::unordered_set<std::uint16_t> oath_members;
    std::unordered_set<std::uint32_t> affinity_pairs, parent_pairs;

    [[nodiscard]] bool empty() const {
        return oath_members.empty() && affinity_pairs.empty() && parent_pairs.empty();
    }
};

// 可调的三类城市人员配置。人员权重看三类之间的相对比例；四维是0～100等效目标。
struct CityManagementConfig {
    GovernorScoreWeights frontline_governor{70, 15, 10, 5, 0};
    GovernorScoreWeights support_governor{40, 10, 15, 20, 15};
    GovernorScoreWeights rear_governor{0, 0, 15, 50, 35};
    CityManagementTypeConfig frontline{30, 80, 70, 75, 55};
    CityManagementTypeConfig support{19, 70, 60, 75, 75};
    CityManagementTypeConfig rear{12, 55, 50, 65, 80};
};

// 先把五项配置除以本行权重总和，再计算0～100分；返回值放大100倍。
// 权重总和为0时返回0，人员管理入口会在调用前把这种配置判为无效。
[[nodiscard]] int calculate_governor_score_x100(
    const Officer& officer,
    const GovernorScoreWeights& weights);

class GameMemory {
public:
    GameMemory() = default;
    ~GameMemory();

    GameMemory(const GameMemory&) = delete;
    GameMemory& operator=(const GameMemory&) = delete;

    // 寻找 SAN8RPK.exe、打开进程、校验版本并读取第一份武将列表。
    // Attach 不会注入 DLL；它只取得 Windows 进程句柄并读写指定地址。
    OperationResult attach();
    // 关闭 Windows 进程句柄，并清空所有由旧游戏进程得到的缓存地址。
    void detach();
    [[nodiscard]] bool attached() const;
    [[nodiscard]] DWORD process_id() const;
    [[nodiscard]] std::uintptr_t module_base() const;
    [[nodiscard]] std::uint64_t snapshot_revision() const { return snapshot_revision_; }

    // 重新从游戏读取当前有效武将。会排除死亡和未出场状态，并重新解析阵营。
    OperationResult refresh_officers();
    // 把指定武将忠诚直接写成 value，主要供测试和精确恢复使用。
    OperationResult set_loyalty(const std::unordered_set<std::uint16_t>& ids, int value);
    // 批量满忠：玩家本人、忠诚0、忠诚100均跳过，仅把1～99写成100。
    OperationResult maximize_loyalty(const std::unordered_set<std::uint16_t>& ids);
    // 无需界面勾选，自动找出当前势力内的武将并执行同样的满忠规则。
    OperationResult maximize_player_force_loyalty();
    // 清除每名武将“本月已经普通对话”的位；无限对话定时调用它。
    OperationResult clear_talked_flags(std::size_t* cleared = nullptr);
    // 当前主角行动力低于 minimum 才补足，高于门槛时绝不向下覆盖。
    OperationResult ensure_player_action_points(
        std::uint8_t minimum,
        bool* raised = nullptr,
        std::uint8_t* resulting_value = nullptr);
    // 建立/补全2～4人的金兰组，移除冲突宿命，设为敬爱，并清除拒仕记录。
    OperationResult set_oath(const std::unordered_set<std::uint16_t>& ids);
    // 从游戏动态关系表整理出全部金兰连通组，供“显示金兰”页面使用。
    OperationResult read_oath_groups(std::vector<OathGroup>& output) const;
    OperationResult read_spouse_groups(std::vector<SpouseGroup>& output) const;
    OperationResult read_spouse_candidates(
        std::uint16_t primary_id, std::vector<std::uint16_t>& output,
        std::size_t& available_slots) const;
    // 仅新增主武将与候选人的配偶边，保留已有婚姻；不创建候选人之间的边。
    OperationResult set_spouses(
        std::uint16_t primary_id, const std::unordered_set<std::uint16_t>& ids);
    // 把勾选武将从各自金兰组移除；未勾选成员之间仍保持原组。
    OperationResult remove_from_oath(const std::unordered_set<std::uint16_t>& ids);
    // 读取普通相生关系，并按相生数量和去重规则生成界面分组。
    OperationResult read_affinity_groups(std::vector<AffinityGroup>& output) const;
    // 生成只读关系圈：硬关系圈优先占用成员，剩余人员才按历史阵营成圈。
    OperationResult read_relation_circles(std::vector<RelationCircle>& output) const;
    // 先按智能分配的移除设置重建完整关系，再限定参与成圈的武将。
    OperationResult read_relation_circles(
        std::vector<RelationCircle>& output,
        const std::unordered_set<std::uint16_t>& included_ids,
        const AllocationExclusions& exclusions = {}) const;
    // 为“给主武将添加相生”弹窗找出仍可选择的候选武将。
    OperationResult read_affinity_candidates(
        std::uint16_t primary_id,
        std::vector<std::uint16_t>& output,
        bool use_snapshot = false) const;
    // 仅增量编辑当前关系表；旧表不写入，整理当前表后全量回读。
    // preview_only仅定位/校验，不写入也不调用游戏函数，供只读诊断使用。
    OperationResult remove_affinities(
        const std::vector<AffinityPair>& pairs, bool preview_only = false);
    // 列表页的“交叉相生”：所选武将两两建立普通相生。
    OperationResult set_affinity(const std::unordered_set<std::uint16_t>& ids);
    // 相生管理页的添加操作。cross_affinity=false 时只连接主武将与候选人；
    // true 时主武将和候选人彼此两两连接。
    OperationResult add_affinities_to_primary(
        std::uint16_t primary_id,
        const std::unordered_set<std::uint16_t>& related_ids,
        bool cross_affinity);

    // 读取当前势力全部城市，并标出首都、敌境前线、太守/军师和三项可运输资源。
    OperationResult read_player_cities(std::vector<CityInfo>& output) const;
    // 把当前势力的一名普通可调动武将调到目标城市并任命为太守；君主、都督、
    // 都督军师和玩家本人不会被改动，写入失败时恢复原任职与城市太守指针。
    OperationResult appoint_governor(std::uint16_t city_id, std::uint16_t officer_id);
    // 在选中城市之间重新安排人员与任职；资源只在勾选城市间守恒重分配。
    OperationResult auto_manage_cities(
        const std::unordered_set<std::uint16_t>& city_ids,
        bool redistribute_resources = true,
        bool preserve_current_governors = false,
        const CityManagementConfig& config = CityManagementConfig{},
        const AllocationExclusions& exclusions = {});

    [[nodiscard]] const std::vector<Officer>& officers() const;
    [[nodiscard]] const Officer* find_officer(std::uint16_t id) const;
    [[nodiscard]] const Officer* player_officer() const;

private:
    // 未设置移除时直接使用原快照，否则在调用方持有的副本上重算。
    const std::vector<Officer>& allocation_snapshot(
        const AllocationExclusions& exclusions, std::vector<Officer>& storage) const;
    std::uint64_t snapshot_revision_{};
    struct WartimeTacticianSelection {
        std::uint16_t officer_id{};
        std::uint16_t governor_id{};
        std::uint16_t daily_id{};
        std::uintptr_t city_address{};
        std::uintptr_t force_address{};
    };
    std::unordered_map<std::uint16_t, WartimeTacticianSelection> wartime_tacticians_;
    // 主模块的加载基址和映像大小。RVA + base 才是本次运行的实际地址。
    struct ModuleInfo {
        std::uintptr_t base{};
        std::size_t size{};
    };

    // 动态关系对象用于金兰、配偶、仇敌等会随剧本变化的关系。
    // record 是游戏对象地址；slot 是它在固定容量指针数组中的位置。
    struct DynamicRelation {
        std::size_t slot{};
        std::uintptr_t record{};
        std::uint8_t type{};
        std::uintptr_t left{};
        std::uintptr_t right{};
        std::uintptr_t oath_leader{};
        std::uint8_t same_force{};
    };

    // 固定宿命记录用于相生/相克。它的有效数据非常小：双方地址 + 类型。
    // “共鸣次数”只是自然形成相生之前的进度，不在最终关系记录里；因此
    // 修改器创建出同样的 type=2 记录并重建缓存后，助阵判断与自然相生一致。
    struct FixedRelation {
        std::uintptr_t object{};
        std::uintptr_t left{};
        std::uintptr_t right{};
        std::uint64_t type{};
    };

    // 以下两个结构服务于逆向研究和兼容性定位。当前正式写入使用稳定主表，
    // 不直接依赖临时打包缓冲区；保留定位代码便于以后游戏版本变化时核对。
    struct FixedRelationSlab {
        std::uintptr_t start{};
        std::size_t count{};
        std::vector<FixedRelation> records;
    };

    struct PackedRelationTables {
        std::uintptr_t primary{};
        std::uintptr_t secondary{};
        std::size_t used_count{};
        std::vector<std::uint8_t> bytes;
        std::vector<std::uint8_t> empty_record;
    };

    // 城市在游戏内的原始快照。邻接使用城市 ID，界面所需的名称稍后再转换。
    struct CityRecord {
        std::uint16_t id{};
        std::uintptr_t address{};
        std::uintptr_t force_address{};
        std::uintptr_t governor_address{};
        std::vector<std::uint16_t> neighbors;
        std::uint32_t gold{};
        std::uint32_t supplies{};
        std::uint32_t troops{};
        std::uintptr_t bandit_leader_address{};
        std::string bandit_leader_name;
        std::uint32_t bandit_troops{};
    };

    template <typename T>
    // 模板让 read(address, value) 可以读取多种固定大小类型。
    // 例如 uint8_t、uint16_t 和 uintptr_t 都复用同一套边界检查。
    bool read(std::uintptr_t address, T& value) const;
    bool read_bytes(std::uintptr_t address, void* output, std::size_t size) const;
    template <typename T>
    bool write(std::uintptr_t address, const T& value) const;
    bool write_bytes(std::uintptr_t address, const void* data, std::size_t size) const;

    static std::optional<DWORD> find_process_id(const wchar_t* process_name);
    static std::optional<ModuleInfo> find_module(DWORD pid, const wchar_t* module_name);
    OperationResult validate_profile();
    [[nodiscard]] bool process_alive() const;
    [[nodiscard]] std::string extract_name(const std::uint8_t* object, std::size_t size) const;

    // 下面是界面功能背后的低层步骤。它们保持 private，避免 UI 绕过校验。
    OperationResult scan_dynamic_relations(std::vector<DynamicRelation>& output) const;
    OperationResult scan_fixed_relation_source(
        std::vector<FixedRelation>& output) const;
    OperationResult scan_runtime_fixed_relations(
        std::vector<FixedRelation>& output) const;
    OperationResult locate_fixed_relation_slab(FixedRelationSlab& output) const;
    OperationResult locate_packed_relation_tables(
        const FixedRelationSlab& slab,
        PackedRelationTables& output) const;
    OperationResult set_affinity_impl(
        const std::unordered_set<std::uint16_t>& ids,
        std::optional<std::uint16_t> primary_id,
        bool cross_affinity);
    // 清除所选武将对“当前主角/当前势力君主”的隐藏拒仕记录。
    // 该记录与亲密、相生、金兰相互独立，所以必须单独处理。
    OperationResult clear_recruitment_refusals(
        const std::vector<const Officer*>& selected) const;
    OperationResult set_adoration(
        const std::vector<std::pair<std::uint16_t, std::uint16_t>>& pairs) const;
    [[nodiscard]] bool relation_session_valid() const;
    [[nodiscard]] std::optional<affinity_removal::Record> read_relation_record(std::uintptr_t object) const;
    [[nodiscard]] std::optional<affinity_removal::Snapshot> read_relation_snapshot() const;
    OperationResult apply_relation_plan(const affinity_removal::Plan& plan) const;
    [[nodiscard]] bool runtime_has_fixed_relation(
        std::uintptr_t left,
        std::uintptr_t right,
        std::uint8_t type = 0,
        std::uintptr_t* object = nullptr) const;
    OperationResult scan_cities(std::vector<CityRecord>& output) const;
    OperationResult classify_city_types(
        const std::vector<CityRecord>& cities,
        std::uintptr_t player_force,
        std::vector<CityClassification>& output) const;
    [[nodiscard]] std::optional<std::uintptr_t> status_object(
        std::uint16_t status_id) const;
    std::optional<std::uint64_t> remote_call(
        std::uintptr_t function,
        std::uintptr_t rcx,
        std::uintptr_t rdx,
        std::uintptr_t r8,
        std::uintptr_t r9,
        const std::vector<std::uintptr_t>& stack_args,
        std::string& error) const;

    static std::uint64_t pair_key(std::uintptr_t left, std::uintptr_t right);
    static bool same_pair(
        std::uintptr_t left_a,
        std::uintptr_t right_a,
        std::uintptr_t left_b,
        std::uintptr_t right_b);

    // 这些成员描述当前 Attach 会话。detach() 会全部清零，防止把旧地址用于
    // 新进程。Windows HANDLE 不是 C++ 智能指针，因此析构函数必须主动关闭。
    HANDLE process_{nullptr};
    DWORD pid_{};
    ModuleInfo module_{};
    std::uintptr_t manager_{};
    std::uint16_t player_officer_id_{};
    std::vector<Officer> officers_;
    std::unordered_map<std::uint16_t, std::size_t> officer_index_;
    // 仅用于弹窗候选展示；实际写入仍重新扫描并校验游戏中的关系。
    std::vector<DynamicRelation> snapshot_dynamic_relations_;
    std::vector<FixedRelation> snapshot_fixed_relations_;
};

}  // namespace bazhen
