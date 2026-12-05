#include "game_memory.hpp"
#include "affinity_removal.hpp"
#include "governor_matching.hpp"
#include "officer_allocation.hpp"
#include "historical_factions.hpp"
#include "relation_circles.hpp"
#include "resource_allocation.hpp"
#include "spouse_rules.hpp"
#include "tactician_matching.hpp"

#include <TlHelp32.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <numeric>
#include <queue>
#include <set>
#include <sstream>
#include <tuple>

namespace bazhen {
namespace {

// =============================================================================
// 这一文件负责什么？
// =============================================================================
// 界面代码 app.cpp 不直接碰游戏内存，所有危险操作都集中在 GameMemory 中。
// 可以把它理解成三层：
//
//   Dear ImGui 按钮
//        ↓ 调用公开函数（set_oath / maximize_loyalty 等）
//   GameMemory 的规则、校验和回滚
//        ↓ 最终只通过 read_bytes / write_bytes / remote_call
//   Windows API 读取或修改 SAN8RPK.exe
//
// 这样设计的好处是：UI 即使以后换成 Qt，底层安全检查仍然可以原样复用。
//
// 重要术语：
// - “offset/偏移”：某个字段距离对象开头多少字节，例如忠诚在武将+0xEC；
// - “RVA”：函数或全局变量距离 EXE 模块基址的偏移。Windows 的 ASLR 会让
//   每次启动时模块基址不同，因此实际地址必须写成 module_.base + RVA；
// - “指针”：游戏对象的实际内存地址。uintptr_t 只是能容纳这个地址的整数；
// - “回读校验”：写完以后立刻再读一次，确认游戏确实保留了预期值；
// - “回滚”：复杂操作中途失败时，把事先保存的旧字节写回去。

// ----- 进程、管理器和武将对象布局（仅适用于已验证的 v1.1.0） -----
constexpr wchar_t kProcessName[] = L"SAN8RPK.exe";
// EXE 映像大小是第一道版本保险。仅大小相同还不够，validate_profile() 还会
// 校验多个关键函数的机器码签名，避免把 v1.1.0 的地址写到别的版本。
constexpr std::size_t kExpectedModuleSize = 0x43CF000;
constexpr std::uintptr_t kManagerGlobalRva = 0x2E65AF8;
constexpr std::uintptr_t kPlayerOfficerOffset = 0xD0;
constexpr std::uintptr_t kOfficerTableOffset = 0x21BDD8;
constexpr std::size_t kOfficerCapacity = 0x1450;
constexpr std::size_t kOfficerSize = 0x3D0;
constexpr std::size_t kOfficerIdOffset = 0x08;
constexpr std::size_t kOfficerStatusOffset = 0x10;
constexpr std::size_t kStatusIdOffset = 0x08;
constexpr std::size_t kForceOffset = 0x18;
constexpr std::size_t kOfficerCityOffset = 0x20;
// 马休/马超/马铁→马腾与曹昂→曹操共同确认+0x48为父亲；+0x50为母亲。
constexpr std::size_t kFatherOffset = 0x48;
constexpr std::size_t kMotherOffset = 0x50;
constexpr std::size_t kLeadershipOffset = 0x39;
// 隐藏相性是0～149的环形坐标。+0x5D 由十个跨阵营已知样本共同定位：
// 董卓1、曹操25、刘表45、刘璋55、马腾70、刘备75、袁绍101、孙权125、
// 袁术140、吕布145全部唯一命中；当前1224名有姓名武将也全部落在0～149。
constexpr std::size_t kCompatibilityOffset = 0x5D;
constexpr int kCompatibilityCircle = 150;
// 两个奇才槽在运行时保存的是“奇才定义对象指针”，不是直接编号。
// +0x88 是奇才一，+0x90 是奇才二；定义对象+0x08是各自目录中的编号。
// 两个槽里的对象使用同一套编号；王佐是11。这里不按“荀彧”姓名判断，
// 所以玩家通过游戏编辑入口把这些奇才换给其他武将后，算法仍能自动识别。
constexpr std::size_t kPrimaryTalentOffset = 0x88;
constexpr std::size_t kSecondaryTalentOffset = 0x90;
constexpr std::size_t kTalentIdOffset = 0x08;
constexpr std::uint16_t kWangZuoTalentId = 11;

int elite_strategist_score_excluding(
    const Officer& officer,
    const Officer* excluded_talents = nullptr) {
    const auto score = [&](std::uint16_t talent_id) {
        if (talent_id == 0 ||
            (excluded_talents &&
             (excluded_talents->primary_talent_id == talent_id ||
              excluded_talents->secondary_talent_id == talent_id))) {
            return 0;
        }
        return elite_strategist_talent_score(talent_id);
    };
    return score(officer.primary_talent_id) +
           score(officer.secondary_talent_id);
}

constexpr std::size_t kLoyaltyOffset = 0xEC;
constexpr std::size_t kActionPointOffset = 0xEE;
constexpr std::size_t kCivilFameOffset = 0x104;
constexpr std::size_t kMartialFameOffset = 0x106;
constexpr std::size_t kInfamyOffset = 0x108;
// 战败、拒绝战后登用等情况会留下独立的“拒仕记录”。前8字节是被拒绝的
// 主角/君主对象地址，后8字节是游戏自用附属数据。它不属于亲密度、相生或
// 金兰，所以仅修改关系并不会自动消失；必须在关系成功后单独清空整条记录。
constexpr std::size_t kRecruitmentRefusalOffset = 0x110;
constexpr std::size_t kRecruitmentRefusalSize = 0x10;
constexpr std::size_t kTalkFlagOffset = 0x320;
constexpr std::uint32_t kTalkedMask = 0x04;
constexpr std::size_t kNameOffset = 0x398;
constexpr std::size_t kNameBytes = kOfficerSize - kNameOffset;
constexpr std::size_t kForceCurrentRulerOffset = 0xC0;
// v1.1.0 ForceData：ID是单字节（+0x09是颜色，不能一起读成u16）。
// +0x149为按对方势力ID索引的121字节同盟剩余月数表，0表示无同盟。
// 已用外交界面孙坚6个月、公孙瓒3个月及双方反向记录核对；游戏初始化/
// 序列化代码也逐字节处理这段0x79长度数组。友好度、联盟不参与此判定。
constexpr std::uintptr_t kForceVtableRva = 0x265ECF8;
constexpr std::size_t kForceIdOffset = 0x08;
constexpr std::size_t kForceAllianceMonthsOffset = 0x149;
constexpr std::size_t kDiplomacyForceCapacity = 0x79;
// UserPersonData嵌于manager+0xC8；宝珠解锁位图位于其+0x7110。
// GemData 167：名称号167（消息0x5501+167）、君主系8、效果0x6F＝派遣精兵（势）。
// 游戏RVA 0x178F61C同样按 gem_id/8 和 gem_id%8 读取此位图。
constexpr std::size_t kUserPersonDataOffset = 0xC8;
constexpr std::uintptr_t kUserPersonDataVtableRva = 0x265D9D8;
constexpr std::size_t kGemUnlockFlagsOffset = 0x7110;
constexpr std::uint16_t kRulerDispatchGemId = 167;
constexpr std::uintptr_t kGemTableOffset = 0x588ED8;
constexpr std::uintptr_t kGemVtableRva = 0x265ED60;
constexpr std::array<std::uint8_t, 7> kGemUnlockReadSignature{
    0x84, 0x94, 0x28, 0x10, 0x71, 0, 0};

// ----- 城市、人员身份和可运输资源（v1.1.0） -----
// 城市 ID 0 是“无效”哨兵，真正城市是 1～51；表内保存对象指针。
// 城市对象 +0x20 起的 6 个指针构成地图邻接表，可用来判断是否直面敌境。
constexpr std::uintptr_t kCityTableOffset = 0x5467F0;
constexpr std::size_t kCityCapacity = 52;
constexpr std::size_t kCitySize = 0x2A0;
constexpr std::uintptr_t kCityVtableRva = 0x265F3C0;
constexpr std::size_t kCityIdOffset = 0x08;
constexpr std::size_t kCityNeighborOffset = 0x20;
constexpr std::size_t kCityNeighborCapacity = 6;
constexpr std::size_t kCityAdministrationOffset = 0x90;
constexpr std::size_t kAdministrationForceOffset = 0x10;
constexpr std::size_t kCityGovernorOffset = 0x98;
constexpr std::size_t kCityGoldOffset = 0xBC;
constexpr std::size_t kCitySuppliesOffset = 0xC0;
constexpr std::size_t kCityTroopsOffset = 0xC4;
// 剿匪界面RVA 0x1575BB4读取+0xF8；对应getter 0x16EFF10。
// +0xF0保存头目武将模板指针（getter 0x16E7350），不能按普通有效身份过滤。
constexpr std::size_t kCityBanditLeaderOffset = 0xF0;
constexpr std::size_t kCityBanditTroopsOffset = 0xF8;
constexpr std::array<std::uint8_t, 8> kCityBanditLeaderSignature{
    0x48, 0x8B, 0x81, 0xF0, 0, 0, 0, 0xC3};
constexpr std::array<std::uint8_t, 7> kCityBanditTroopsSignature{
    0x8B, 0x81, 0xF8, 0, 0, 0, 0xC3};

// 同一“军师”在内部按服务对象细分为君主军师、都督军师、太守军师。
// 一般武将统一是 7。都督和都督军师牵涉军团委任，本功能保留不动。
constexpr std::uint16_t kRulerStatus = 1;
constexpr std::uint16_t kViceroyStatus = 2;
constexpr std::uint16_t kGovernorStatus = 3;
constexpr std::uint16_t kRulerTacticianStatus = 4;
constexpr std::uint16_t kViceroyTacticianStatus = 5;
constexpr std::uint16_t kGovernorTacticianStatus = 6;
constexpr std::uint16_t kCommonOfficerStatus = 7;

// 名称顺序来自游戏 v1.1.0 自身的简体中文城市消息表；与 CityRecord::id 对齐。
constexpr std::array<const char*, kCityCapacity> kCityNames{
    "无效", "襄平", "北平", "蓟",   "南皮", "邺",   "平原", "北海",
    "济南", "晋阳", "上党", "下邳", "小沛", "濮阳", "陈留", "许昌",
    "谯",   "汝南", "洛阳", "弘农", "长安", "天水", "武威", "广陵",
    "西平", "汉中", "武都", "成都", "永安", "梓潼", "江州", "永昌",
    "宛",   "新野", "襄阳", "江夏", "上庸", "江陵", "长沙", "零陵",
    "武陵", "桂阳", "寿春", "庐江", "秣陵", "吴",   "会稽", "柴桑",
    "鄱阳", "建宁", "云南", "交趾"};

constexpr std::uint16_t kFirstFreeStatus = 10;
constexpr std::uint16_t kLastFreeStatus = 11;
constexpr std::uint16_t kFirstInactiveStatus = 12;

// ----- 游戏内部函数和关系表 -----
// 金兰、配偶、仇敌属于“动态关系”；相生、相克属于“固定宿命关系”。
// 修改器尽量调用游戏自己的动态关系函数；固定宿命则写稳定主表后请求游戏
// 重建运行时缓存。这样战斗助阵等消费者看到的是游戏自己的最终缓存。
constexpr std::uintptr_t kAddRelationRva = 0x16AA6A0;
constexpr std::uintptr_t kOfficerSexOffset = 0x30;
constexpr std::uintptr_t kLatestSpouseOffset = 0x340;
constexpr std::uintptr_t kClearRelationIndexRva = 0x16AC3E0;
constexpr std::uintptr_t kResetDynamicRelationRva = 0x16D8890;
constexpr std::uintptr_t kGetRelationTypeRva = 0x1794830;
constexpr std::uintptr_t kSetIntimacyRva = 0x16F48C0;
constexpr std::uintptr_t kGetIntimacyRva = 0x16F56E0;
constexpr std::uintptr_t kIntimacyManagerOffset = 0x72B8;
constexpr std::uint8_t kAdorationIntimacy = 100;
constexpr std::uintptr_t kTalkFlagReadRva = 0x177C957;
constexpr std::uintptr_t kDynamicRelationArrayOffset = 0x57AE20;
constexpr std::size_t kDynamicRelationCapacity = 0xBB8;
constexpr std::size_t kDynamicRelationSize = 0x40;
constexpr std::uintptr_t kDynamicRelationVtableRva = 0x265E200;

constexpr std::uintptr_t kFixedRelationVtableRva = 0x265F220;
constexpr std::size_t kFixedRelationSize = 0x20;
constexpr std::uintptr_t kRebuildRelationsRva = 0x16A02E0;
// 游戏内删除关系后使用这两步：整理当前表、清除并重算查询缓存。
// 它们不读取196槽剧本源表，不会恢复旧关系或丢失存档中新建的关系。
constexpr std::uintptr_t kSortCurrentRelationsRva = 0x16A9F10;
constexpr std::uintptr_t kRefreshCurrentRelationQueryRva = 0x16A93D0;
constexpr std::array<std::uint8_t, 10> kSortCurrentRelationsSignature{
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
constexpr std::array<std::uint8_t, 12> kRefreshCurrentRelationQuerySignature{
    0x40, 0x53, 0x55, 0x56, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x20};
constexpr std::uintptr_t kRuntimeRelationArrayOffset = 0x547A88;
constexpr std::size_t kRuntimeRelationCapacity = 0x1964;
constexpr std::uintptr_t kFixedRelationSourceArrayOffset = 0x5545A8;
constexpr std::size_t kFixedRelationSourceCapacity = 0xC4;
// 下面的 slab / packed 参数是逆向定位辅助数据。正式相生写入使用上面的稳定
// source 主表；保留这些定位器是为了将来更新游戏版本时比较不同缓存。
// 在已验证的 v1.1.0 分配器布局中，slab 大约位于首个武将对象前 1.5 MiB，
// 向前扫描 4 MiB 既留出余量，也不会让刷新界面长时间卡住。
constexpr std::size_t kFixedRelationScanBack = 0x00400000;
constexpr std::size_t kMinimumFixedRelationCount = 100;
constexpr std::size_t kMaximumFixedRelationCount = kRuntimeRelationCapacity;
constexpr std::size_t kPackedRelationSize = 7;
constexpr std::uintptr_t kPackedRelationPrimaryFromSlab = 0xC6D348;
constexpr std::uintptr_t kPackedRelationSecondaryDelta = 0x400020;

constexpr std::array<std::uint8_t, 10> kAddRelationSignature{
    0x48, 0x89, 0x5C, 0x24, 0x10, 0x44, 0x88, 0x4C, 0x24, 0x20};
constexpr std::array<std::uint8_t, 10> kClearRelationIndexSignature{
    0x48, 0x85, 0xD2, 0x74, 0x70, 0x48, 0x89, 0x5C, 0x24, 0x08};
constexpr std::array<std::uint8_t, 10> kResetDynamicRelationSignature{
    0x33, 0xC0, 0xC6, 0x41, 0x08, 0x00, 0x48, 0x89, 0x41, 0x10};
constexpr std::array<std::uint8_t, 10> kGetRelationSignature{
    0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10};
constexpr std::array<std::uint8_t, 10> kSetIntimacySignature{
    0x66, 0x41, 0x3B, 0xD0, 0x74, 0x4A, 0x48, 0x89, 0x5C, 0x24};
constexpr std::array<std::uint8_t, 10> kGetIntimacySignature{
    0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x66};
constexpr std::array<std::uint8_t, 12> kRebuildRelationsSignature{
    0x48, 0x8B, 0xC4, 0x53, 0x56, 0x57, 0x41, 0x56, 0x48, 0x81, 0xEC, 0xD8};
constexpr std::array<std::uint8_t, 8> kTalkFlagReadSignature{
    0x0F, 0xB6, 0x8C, 0x18, 0xA9, 0x00, 0x00, 0x00};

constexpr DWORD kProcessAccess = PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                                 PROCESS_VM_OPERATION | PROCESS_VM_READ |
                                 PROCESS_VM_WRITE | SYNCHRONIZE;

// 把 GetLastError() 的数字和 Windows 本地化错误文字组合成人能读懂的 UTF-8。
// 这里使用 ostringstream，是因为它能像 cout 一样连续拼接数字和字符串。
std::string win32_error(const char* action) {
    const DWORD code = GetLastError();
    LPWSTR message = nullptr;
    const DWORD length = FormatMessageW(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
            FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        code,
        0,
        reinterpret_cast<LPWSTR>(&message),
        0,
        nullptr);
    std::string converted;
    if (length && message) {
        const int bytes = WideCharToMultiByte(
            CP_UTF8, 0, message, static_cast<int>(length), nullptr, 0, nullptr, nullptr);
        converted.resize(static_cast<std::size_t>(bytes));
        WideCharToMultiByte(
            CP_UTF8,
            0,
            message,
            static_cast<int>(length),
            converted.data(),
            bytes,
            nullptr,
            nullptr);
        LocalFree(message);
        while (!converted.empty() &&
               (converted.back() == '\r' || converted.back() == '\n' ||
                converted.back() == ' ')) {
            converted.pop_back();
        }
    }
    std::ostringstream stream;
    stream << action << "失败（Win32 " << code << "）";
    if (!converted.empty()) {
        stream << "：" << converted;
    }
    return stream.str();
}

// VirtualQueryEx 返回的是位标志。PAGE_GUARD / PAGE_NOACCESS 不能直接读；
// 其余只接受明确可读的页面，避免扫描到保留地址或触发异常。
bool is_readable_protection(DWORD protection) {
    if ((protection & PAGE_GUARD) || (protection & PAGE_NOACCESS)) {
        return false;
    }
    const DWORD base = protection & 0xFF;
    return base == PAGE_READONLY || base == PAGE_READWRITE ||
           base == PAGE_WRITECOPY || base == PAGE_EXECUTE_READ ||
           base == PAGE_EXECUTE_READWRITE || base == PAGE_EXECUTE_WRITECOPY;
}

// 不用 reinterpret_cast 直接解引用，是为了避免“地址未按2/8字节对齐”造成
// 未定义行为。memcpy 对齐安全，编译器在 Release 下仍会优化成普通加载。
std::uint16_t load_u16(const std::uint8_t* data, std::size_t offset) {
    std::uint16_t value{};
    std::memcpy(&value, data + offset, sizeof(value));
    return value;
}

std::uint32_t load_u32(const std::uint8_t* data, std::size_t offset) {
    std::uint32_t value{};
    std::memcpy(&value, data + offset, sizeof(value));
    return value;
}

std::uint64_t load_u64(const std::uint8_t* data, std::size_t offset) {
    std::uint64_t value{};
    std::memcpy(&value, data + offset, sizeof(value));
    return value;
}

std::string join_names(const std::vector<const Officer*>& officers) {
    std::ostringstream stream;
    for (std::size_t index = 0; index < officers.size(); ++index) {
        if (index) {
            stream << "、";
        }
        stream << officers[index]->name;
    }
    return stream.str();
}

}  // namespace

int calculate_governor_score_x100(
    const Officer& officer,
    const GovernorScoreWeights& weights) {
    const std::int64_t total_weight =
        static_cast<std::int64_t>(weights.leadership) + weights.martial +
        weights.intelligence + weights.politics + weights.charisma;
    if (total_weight <= 0) {
        return 0;
    }
    const std::int64_t weighted_sum =
        static_cast<std::int64_t>(officer.leadership) * weights.leadership +
        static_cast<std::int64_t>(officer.martial) * weights.martial +
        static_cast<std::int64_t>(officer.intelligence) * weights.intelligence +
        static_cast<std::int64_t>(officer.politics) * weights.politics +
        static_cast<std::int64_t>(officer.charisma) * weights.charisma;
    // ×100保留两位小数；加一半分母后再整除，相当于四舍五入。
    return static_cast<int>((weighted_sum * 100 + total_weight / 2) / total_weight);
}

int Officer::affinity_capacity() const {
    // 游戏看文名、武名、恶名三者的历史最高值。每满1000多一格，最多加4格。
    const int maximum_fame = std::max({civil_fame, martial_fame, infamy});
    return 4 + std::min(maximum_fame / 1000, 4);
}

GameMemory::~GameMemory() {
    // 析构函数在对象离开作用域时自动调用。用它关闭 HANDLE，确保正常退出和
    // 初始化失败两种路径都不会泄漏 Windows 资源（RAII 思想）。
    detach();
}

// Attach 的顺序刻意固定：先丢弃旧会话 → 找进程 → 找主模块 → OpenProcess
// → 校验版本/关键地址 → 读取武将。任一步失败都会 detach，绝不留下“半连接”。
OperationResult GameMemory::attach() {
    detach();
    const auto pid = find_process_id(kProcessName);
    if (!pid) {
        return {false, "没有找到 SAN8RPK.exe。请先进入游戏，再点击 Attach。"};
    }
    const auto module = find_module(*pid, kProcessName);
    if (!module) {
        return {false, "找到了游戏进程，但读取主模块失败。"};
    }
    HANDLE handle = OpenProcess(kProcessAccess, FALSE, *pid);
    if (!handle) {
        return {false, win32_error("打开游戏进程")};
    }
    process_ = handle;
    pid_ = *pid;
    module_ = *module;
    auto validation = validate_profile();
    if (!validation.ok) {
        detach();
        return validation;
    }
    auto refreshed = refresh_officers();
    if (!refreshed.ok) {
        detach();
        return refreshed;
    }
    std::ostringstream stream;
    stream << "已连接 SAN8RPK.exe（PID " << pid_ << "），读取到 "
           << officers_.size() << " 名武将。";
    return {true, stream.str()};
}

void GameMemory::detach() {
    ++snapshot_revision_;
    snapshot_dynamic_relations_.clear();
    snapshot_fixed_relations_.clear();
    wartime_tacticians_.clear();
    // 地址只在当前游戏进程生命周期内有效。先清缓存再 CloseHandle，能够避免
    // 游戏重启后误用旧 PID、旧模块基址或旧武将对象地址。
    officers_.clear();
    officer_index_.clear();
    manager_ = 0;
    player_officer_id_ = 0;
    module_ = {};
    pid_ = 0;
    if (process_) {
        CloseHandle(process_);
        process_ = nullptr;
    }
}

bool GameMemory::attached() const {
    return process_ && process_alive();
}

DWORD GameMemory::process_id() const {
    return pid_;
}

std::uintptr_t GameMemory::module_base() const {
    return module_.base;
}

const std::vector<Officer>& GameMemory::officers() const {
    return officers_;
}

const Officer* GameMemory::find_officer(std::uint16_t id) const {
    // unordered_map 把“按 ID 线性扫描所有武将”变成平均 O(1) 查找。
    // 返回 nullptr 表示刷新后该 ID 已不存在，调用方必须检查。
    const auto found = officer_index_.find(id);
    return found == officer_index_.end() ? nullptr : &officers_[found->second];
}

const Officer* GameMemory::player_officer() const {
    return player_officer_id_ ? find_officer(player_officer_id_) : nullptr;
}

OperationResult GameMemory::validate_profile() {
    // 只比较版本号文本并不可靠：不同破解/补丁可能沿用同一版本文字却改变
    // 指令地址。因此先验模块大小，再验真正会调用的函数开头机器码。
    if (module_.size != kExpectedModuleSize) {
        std::ostringstream stream;
        stream << "当前 SAN8RPK.exe 不是已验证的 v1.1.0（模块大小 0x"
               << std::hex << module_.size << "）。为避免写错内存，已拒绝连接。";
        return {false, stream.str()};
    }
    std::array<std::uint8_t, kAddRelationSignature.size()> add_signature{};
    std::array<std::uint8_t, kClearRelationIndexSignature.size()> clear_signature{};
    std::array<std::uint8_t, kResetDynamicRelationSignature.size()> reset_signature{};
    std::array<std::uint8_t, kGetRelationSignature.size()> get_signature{};
    std::array<std::uint8_t, kSetIntimacySignature.size()> set_intimacy_signature{};
    std::array<std::uint8_t, kGetIntimacySignature.size()> get_intimacy_signature{};
    std::array<std::uint8_t, kRebuildRelationsSignature.size()> rebuild_signature{};
    std::array<std::uint8_t, kTalkFlagReadSignature.size()> talk_signature{};
    if (!read_bytes(module_.base + kAddRelationRva, add_signature.data(), add_signature.size()) ||
        add_signature != kAddRelationSignature ||
        !read_bytes(
            module_.base + kClearRelationIndexRva,
            clear_signature.data(),
            clear_signature.size()) ||
        clear_signature != kClearRelationIndexSignature ||
        !read_bytes(
            module_.base + kResetDynamicRelationRva,
            reset_signature.data(),
            reset_signature.size()) ||
        reset_signature != kResetDynamicRelationSignature ||
        !read_bytes(module_.base + kGetRelationTypeRva, get_signature.data(), get_signature.size()) ||
        get_signature != kGetRelationSignature ||
        !read_bytes(
            module_.base + kSetIntimacyRva,
            set_intimacy_signature.data(),
            set_intimacy_signature.size()) ||
        set_intimacy_signature != kSetIntimacySignature ||
        !read_bytes(
            module_.base + kGetIntimacyRva,
            get_intimacy_signature.data(),
            get_intimacy_signature.size()) ||
        get_intimacy_signature != kGetIntimacySignature ||
        !read_bytes(
            module_.base + kRebuildRelationsRva,
            rebuild_signature.data(),
            rebuild_signature.size()) ||
        rebuild_signature != kRebuildRelationsSignature ||
        !read_bytes(
            module_.base + kTalkFlagReadRva,
            talk_signature.data(),
            talk_signature.size()) ||
        talk_signature != kTalkFlagReadSignature) {
        return {false, "游戏代码签名与 v1.1.0 配置不符；已拒绝写入。"};
    }
    std::array<std::uint8_t, kCityBanditLeaderSignature.size()> bandit_leader_signature{};
    std::array<std::uint8_t, kCityBanditTroopsSignature.size()> bandit_troops_signature{};
    std::array<std::uint8_t, kGemUnlockReadSignature.size()> gem_unlock_signature{};
    if (!read_bytes(module_.base + 0x16E7350, bandit_leader_signature.data(),
                    bandit_leader_signature.size()) ||
        bandit_leader_signature != kCityBanditLeaderSignature ||
        !read_bytes(module_.base + 0x16EFF10, bandit_troops_signature.data(),
                    bandit_troops_signature.size()) ||
        bandit_troops_signature != kCityBanditTroopsSignature) {
        return {false, "城市剿匪字段代码签名与 v1.1.0 配置不符；已拒绝连接。"};
    }
    if (!read_bytes(module_.base + 0x178F61C, gem_unlock_signature.data(),
                    gem_unlock_signature.size()) || gem_unlock_signature != kGemUnlockReadSignature) {
        return {false, "宝珠解锁读取代码签名与 v1.1.0 配置不符；已拒绝连接。"};
    }
    // manager_ 是游戏绝大多数剧本数据的根对象。玩家还在标题画面时它可能
    // 尚未建立，所以要求用户真正进入剧本/城市画面后再 Attach。
    if (!read(module_.base + kManagerGlobalRva, manager_) || !manager_) {
        return {false, "游戏数据管理器尚未就绪，请进入剧本后再 Attach。"};
    }

    std::uintptr_t player_pointer{};
    if (!read(manager_ + kPlayerOfficerOffset, player_pointer) || !player_pointer) {
        return {false, "当前扮演武将尚未就绪，请进入城市画面后重试。"};
    }
    return {true, "版本校验通过。"};
}

OperationResult GameMemory::refresh_officers() {
    // refresh 使用“先完整构建 next，再一次性替换 officers_”的方式。
    // 如果中途发现表异常，旧快照仍然完整，不会让界面看到半份数据。
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    if (!read(module_.base + kManagerGlobalRva, manager_) || !manager_) {
        return {false, "游戏数据管理器已失效，请重新 Attach。"};
    }
    std::uintptr_t player_pointer{};
    if (!read(manager_ + kPlayerOfficerOffset, player_pointer) || !player_pointer) {
        return {false, "当前扮演武将尚未就绪，请进入城市画面后重试。"};
    }

    std::array<std::uintptr_t, kOfficerCapacity> pointers{};
    if (!read_bytes(
            manager_ + kOfficerTableOffset, pointers.data(), sizeof(pointers))) {
        return {false, win32_error("读取武将指针表")};
    }

    std::vector<Officer> next;
    next.reserve(1400);
    std::array<std::uint8_t, kOfficerSize> data{};
    const CityManagementConfig default_management_config;
    for (std::size_t index = 1; index < pointers.size(); ++index) {
        const auto address = pointers[index];
        if (!address || !read_bytes(address, data.data(), data.size())) {
            continue;
        }
        const auto id = load_u16(data.data(), kOfficerIdOffset);
        const auto vtable = static_cast<std::uintptr_t>(load_u64(data.data(), 0));
        // ID 必须与指针表槽位一致，vtable 必须落在游戏模块中。这两个检查能
        // 排除空槽、已经释放的对象，以及读档瞬间尚未稳定的临时指针。
        if (id != index || vtable < module_.base ||
            vtable >= module_.base + module_.size) {
            continue;
        }
        const auto status_address =
            static_cast<std::uintptr_t>(load_u64(data.data(), kOfficerStatusOffset));
        std::uint16_t status{};
        // status>=12 对应死亡/未出场等非当前有效状态；10～11 是在野相关
        // 状态。阵营最终仍以 force_address 为准，不能只看忠诚或状态猜测。
        if (!status_address || !read(status_address + kStatusIdOffset, status) ||
            status == 0 || status >= kFirstInactiveStatus) {
            continue;
        }
        std::string name = extract_name(data.data(), data.size());
        if (name.empty()) {
            continue;
        }

        Officer officer;
        officer.id = id;
        officer.address = address;
        officer.status = status;
        officer.status_address = status_address;
        officer.city_address =
            static_cast<std::uintptr_t>(load_u64(data.data(), kOfficerCityOffset));
        officer.force_address = static_cast<std::uintptr_t>(load_u64(data.data(), kForceOffset));
        officer.father_address =
            static_cast<std::uintptr_t>(load_u64(data.data(), kFatherOffset));
        officer.mother_address =
            static_cast<std::uintptr_t>(load_u64(data.data(), kMotherOffset));
        officer.is_player = address == player_pointer;
        officer.is_free =
            status >= kFirstFreeStatus && status <= kLastFreeStatus;
        officer.name = std::move(name);
        officer.historical_faction =
            historical_factions::label_for_officer(officer.id);
        officer.leadership = data[kLeadershipOffset];
        officer.sex = data[kOfficerSexOffset];
        officer.martial = data[kLeadershipOffset + 1];
        officer.intelligence = data[kLeadershipOffset + 2];
        officer.politics = data[kLeadershipOffset + 3];
        officer.charisma = data[kLeadershipOffset + 4];
        officer.compatibility = data[kCompatibilityOffset];
        // 相性只有0～149。若以后补丁改变了对象布局，在这里立即拒绝整批刷新，
        // 比把另一个字节误当相性后胡乱调动全势力人员安全得多。
        if (officer.compatibility >= kCompatibilityCircle) {
            return {false, "武将隐藏相性字段超出0～149，已拒绝使用当前版本布局。"};
        }
        officer.loyalty = data[kLoyaltyOffset];
        officer.civil_fame = load_u16(data.data(), kCivilFameOffset);
        officer.martial_fame = load_u16(data.data(), kMartialFameOffset);
        officer.infamy = load_u16(data.data(), kInfamyOffset);
        const auto primary_talent =
            static_cast<std::uintptr_t>(load_u64(data.data(), kPrimaryTalentOffset));
        const auto secondary_talent =
            static_cast<std::uintptr_t>(load_u64(data.data(), kSecondaryTalentOffset));
        // 奇才属于辅助信息。读不到时保留0并继续显示武将，避免游戏切换页面
        // 的瞬间让整个武将表刷新失败。
        if (primary_talent) {
            read(primary_talent + kTalentIdOffset, officer.primary_talent_id);
        }
        if (secondary_talent) {
            read(secondary_talent + kTalentIdOffset, officer.secondary_talent_id);
        }

        officer.frontline_governor_score = calculate_governor_score_x100(
            officer, default_management_config.frontline_governor);
        officer.near_frontline_governor_score = calculate_governor_score_x100(
            officer, default_management_config.support_governor);
        officer.rear_governor_score = calculate_governor_score_x100(
            officer, default_management_config.rear_governor);
        officer.elite_strategist_score =
            elite_strategist_score_excluding(officer);
        officer.political_tactician_score = calculate_political_tactician_score(
            officer.primary_talent_id, officer.secondary_talent_id);
        next.push_back(std::move(officer));
    }

    if (next.size() < 300) {
        return {false, "当前有效武将读取结果异常（少于 300 名），请稍后重试。"};
    }

    // 势力对象本身不直接存“刘备军”文字，只存当前君主的武将指针。先建立
    // 地址→ID、ID→姓名索引，随后才能把势力指针翻译成界面文字。
    std::unordered_map<std::uintptr_t, std::uint16_t> id_by_address;
    std::unordered_map<std::uint16_t, std::string> name_by_id;
    for (const auto& officer : next) {
        id_by_address[officer.address] = officer.id;
        name_by_id[officer.id] = officer.name;
    }
    std::unordered_map<std::uintptr_t, std::uintptr_t> leader_by_force;
    for (auto& officer : next) {
        if (!officer.force_address) {
            if (officer.is_free) {
                officer.faction = "无所属";
            } else {
                officer.faction = "其他状态";
            }
            continue;
        }
        auto found = leader_by_force.find(officer.force_address);
        std::uintptr_t leader = 0;
        if (found == leader_by_force.end()) {
            read(officer.force_address + kForceCurrentRulerOffset, leader);
            leader_by_force[officer.force_address] = leader;
        } else {
            leader = found->second;
        }
        const auto id_found = id_by_address.find(leader);
        if (id_found != id_by_address.end()) {
            officer.force_leader_id = id_found->second;
            officer.faction = name_by_id[officer.force_leader_id] + "军";
        } else {
            officer.faction = "未知势力";
        }
    }

    // 城市名称来自城市对象地址，而不是从身份或忠诚推测。在野武将可以有
    // 当前停留城市却没有势力；这种情况下仍然应当在列表里显示真实城市。
    std::vector<CityRecord> city_records;
    const auto cities_scanned = scan_cities(city_records);
    if (!cities_scanned.ok) {
        return cities_scanned;
    }
    std::unordered_map<std::uintptr_t, std::string> city_name_by_address;
    for (const auto& city : city_records) {
        if (city.id > 0 && city.id < kCityNames.size()) {
            city_name_by_address.emplace(city.address, kCityNames[city.id]);
        }
    }
    for (auto& officer : next) {
        const auto found = city_name_by_address.find(officer.city_address);
        if (found != city_name_by_address.end()) {
            officer.city = found->second;
        }
    }

    // 列表中的完整关系数量和关系组核心排序必须在刷新时统一生成，不能只在
    // 打开关系弹窗后临时统计。两端都属于当前有效武将时才显示和计数。
    std::unordered_map<std::uintptr_t, std::size_t> next_index_by_address;
    next_index_by_address.reserve(next.size());
    for (std::size_t index = 0; index < next.size(); ++index) {
        next_index_by_address.emplace(next[index].address, index);
    }
    std::vector<DynamicRelation> dynamic_relations;
    const auto dynamic_scanned = scan_dynamic_relations(dynamic_relations);
    if (!dynamic_scanned.ok) {
        return dynamic_scanned;
    }
    std::vector<FixedRelation> fixed_relations;
    const auto fixed_scanned = scan_runtime_fixed_relations(fixed_relations);
    if (!fixed_scanned.ok) {
        return fixed_scanned;
    }
    std::vector<std::unordered_set<std::uintptr_t>> oath_neighbors(next.size());
    std::vector<std::unordered_set<std::uintptr_t>> affinity_neighbors(next.size());
    std::unordered_set<std::uint64_t> affinity_exempt_pairs;
    std::vector<CircleEdge> circle_peers;
    std::vector<CircleEdge> circle_parent_children;
    const auto relation_priority = [](OfficerRelationType type) {
        switch (type) {
            case OfficerRelationType::Oath:
                return 5;
            case OfficerRelationType::FatherChild:
            case OfficerRelationType::MotherChild:
                return 4;
            case OfficerRelationType::Spouse:
                return 3;
            case OfficerRelationType::Affinity:
                return 2;
        }
        return 0;
    };
    const auto append_relation = [&](std::size_t owner,
                                     std::size_t related,
                                     OfficerRelationType type) {
        auto& relations = next[owner].relations;
        const auto existing = std::find_if(
            relations.begin(), relations.end(), [&](const OfficerRelation& relation) {
                return relation.related_id == next[related].id;
            });
        if (existing == relations.end()) {
            relations.push_back({type, next[related].id});
        } else if (relation_priority(type) > relation_priority(existing->type)) {
            // 游戏底层可能同时保存同一对武将的普通相生和金兰/配偶等关系。
            // 列表按“关联武将”去重，只保留金兰>父母子女>配偶>相生的最强类型。
            existing->type = type;
        }
    };
    const auto append_bidirectional_relation = [&](std::size_t left,
                                                   std::size_t right,
                                                   OfficerRelationType type) {
        if (type == OfficerRelationType::Oath || type == OfficerRelationType::Affinity ||
            type == OfficerRelationType::Spouse) {
            // 独立保存原始非亲子边，不能被显示层的“最强关系”去重覆盖。
            circle_peers.emplace_back(left, right);
        }
        append_relation(left, right, type);
        append_relation(right, left, type);
    };
    for (const auto& relation : dynamic_relations) {
        if (relation.type == 1 || relation.type == 2) {
            affinity_exempt_pairs.insert(pair_key(relation.left, relation.right));
        }
        if (relation.type != 1 && relation.type != 2) {
            continue;
        }
        const auto left = next_index_by_address.find(relation.left);
        const auto right = next_index_by_address.find(relation.right);
        if (left == next_index_by_address.end() ||
            right == next_index_by_address.end() || left->second == right->second) {
            continue;
        }
        if (relation.type == 1) {
            oath_neighbors[left->second].insert(relation.right);
            oath_neighbors[right->second].insert(relation.left);
            append_bidirectional_relation(
                left->second, right->second, OfficerRelationType::Oath);
        } else {
            append_bidirectional_relation(
                left->second, right->second, OfficerRelationType::Spouse);
        }
    }
    for (const auto& relation : fixed_relations) {
        if (relation.type != 2) {
            continue;
        }
        const auto left = next_index_by_address.find(relation.left);
        const auto right = next_index_by_address.find(relation.right);
        if (left == next_index_by_address.end() ||
            right == next_index_by_address.end() || left->second == right->second) {
            continue;
        }
        append_bidirectional_relation(
            left->second, right->second, OfficerRelationType::Affinity);
        if (!affinity_exempt_pairs.contains(pair_key(relation.left, relation.right))) {
            affinity_neighbors[left->second].insert(relation.right);
            affinity_neighbors[right->second].insert(relation.left);
        }
    }
    // 游戏只在子女对象里保存父母指针；这里从子女向父母读取后同时补入反向
    // 条目，使马腾等父母能统计到马休、马超、马铁，而不依赖游戏界面的单向显示。
    for (std::size_t child = 0; child < next.size(); ++child) {
        for (const auto [parent_address, type] : {
                 std::pair{next[child].father_address,
                           OfficerRelationType::FatherChild},
                 std::pair{next[child].mother_address,
                           OfficerRelationType::MotherChild}}) {
            const auto parent = next_index_by_address.find(parent_address);
            if (parent != next_index_by_address.end() && parent->second != child) {
                circle_parent_children.emplace_back(parent->second, child);
                append_bidirectional_relation(child, parent->second, type);
            }
        }
    }
    const auto circle_summons =
        build_circle_summons(next.size(), circle_peers, circle_parent_children);
    for (std::size_t index = 0; index < next.size(); ++index) {
        next[index].oath_count = oath_neighbors[index].size();
        next[index].affinity_count = affinity_neighbors[index].size();
        std::sort(
            next[index].relations.begin(),
            next[index].relations.end(),
            [](const OfficerRelation& left, const OfficerRelation& right) {
                return left.type != right.type
                           ? left.type < right.type
                           : left.related_id < right.related_id;
            });
        next[index].relation_count = next[index].relations.size();
        for (const auto neighbor : circle_summons[index]) {
            next[index].circle_summon_ids.push_back(next[neighbor].id);
        }
    }

    officers_ = std::move(next);
    snapshot_dynamic_relations_ = std::move(dynamic_relations);
    snapshot_fixed_relations_ = std::move(fixed_relations);
    ++snapshot_revision_;
    officer_index_.clear();
    player_officer_id_ = 0;
    for (std::size_t index = 0; index < officers_.size(); ++index) {
        officer_index_[officers_[index].id] = index;
        if (officers_[index].is_player) {
            player_officer_id_ = officers_[index].id;
        }
    }
    if (!player_officer_id_) {
        return {false, "当前扮演武将不在武将表中，请进入城市画面后重试。"};
    }
    // 推荐仅属于当前会话；调动、换势力或任职变化后不能继续展示旧方案。
    std::erase_if(wartime_tacticians_, [&](const auto& item) {
        const auto& selection = item.second;
        const auto* candidate = find_officer(selection.officer_id);
        const auto* governor = find_officer(selection.governor_id);
        const auto* daily = find_officer(selection.daily_id);
        const auto same_city = [&](const Officer* officer) {
            return officer && officer->city_address == selection.city_address &&
                   officer->force_address == selection.force_address;
        };
        return !same_city(candidate) || !same_city(governor) || !same_city(daily) ||
               candidate->status < kRulerTacticianStatus ||
               candidate->status > kCommonOfficerStatus ||
               governor->status < kRulerStatus || governor->status > kGovernorStatus ||
               (daily->status != kRulerTacticianStatus &&
                daily->status != kViceroyTacticianStatus &&
                daily->status != kGovernorTacticianStatus);
    });
    std::ostringstream stream;
    stream << "已刷新 " << officers_.size() << " 名武将；当前扮演："
           << player_officer()->name << "。";
    return {true, stream.str()};
}

OperationResult GameMemory::set_loyalty(
    const std::unordered_set<std::uint16_t>& ids, int value) {
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    if (ids.empty()) {
        return {false, "请先选择武将。"};
    }
    if (value < 0 || value > 100) {
        return {false, "忠诚必须在 0～100 之间。"};
    }
    const auto loyalty = static_cast<std::uint8_t>(value);
    std::size_t changed = 0;
    for (const auto id : ids) {
        const Officer* officer = find_officer(id);
        if (!officer) {
            continue;
        }
        // 真正写入的只有一个 uint8_t。随后回读同一字节，防止权限失败、地址
        // 失效或游戏在同一时刻覆盖了值却被误报成成功。
        if (!write(officer->address + kLoyaltyOffset, loyalty)) {
            return {false, win32_error("写入忠诚")};
        }
        std::uint8_t verified{};
        if (!read(officer->address + kLoyaltyOffset, verified) || verified != loyalty) {
            return {false, "忠诚写入后校验失败。"};
        }
        ++changed;
    }
    auto refreshed = refresh_officers();
    if (!refreshed.ok) {
        return refreshed;
    }
    std::ostringstream stream;
    stream << "已将 " << changed << " 名武将的忠诚设为 " << value << "。";
    return {true, stream.str()};
}

OperationResult GameMemory::maximize_loyalty(
    const std::unordered_set<std::uint16_t>& ids) {
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    if (ids.empty()) {
        return {false, "请先选择武将。"};
    }

    constexpr std::uint8_t maximum = 100;
    std::size_t changed = 0;
    std::size_t skipped_player = 0;
    std::size_t skipped_zero = 0;
    std::size_t skipped_full = 0;
    for (const auto id : ids) {
        const Officer* officer = find_officer(id);
        if (!officer) {
            continue;
        }
        // 君主/玩家自己的忠诚在游戏语义中通常是0，不代表不忠。把它改成100
        // 会破坏身份含义，因此明确跳过；无所属在野武将的0也同理。
        if (officer->is_player) {
            ++skipped_player;
            continue;
        }
        if (officer->loyalty == 0) {
            ++skipped_zero;
            continue;
        }
        if (officer->loyalty >= maximum) {
            ++skipped_full;
            continue;
        }
        if (!write(officer->address + kLoyaltyOffset, maximum)) {
            return {false, win32_error("写入忠诚")};
        }
        std::uint8_t verified{};
        if (!read(officer->address + kLoyaltyOffset, verified) || verified != maximum) {
            return {false, "忠诚写入后校验失败。"};
        }
        ++changed;
    }
    if (changed) {
        auto refreshed = refresh_officers();
        if (!refreshed.ok) {
            return refreshed;
        }
    }
    std::ostringstream stream;
    stream << "已将 " << changed << " 名忠诚为 1～99 的武将补满至 100";
    if (skipped_player || skipped_zero || skipped_full) {
        stream << "；跳过自己 " << skipped_player
               << " 名、忠诚 0 的 " << skipped_zero
               << " 名、已经满忠的 " << skipped_full << " 名";
    }
    stream << "。";
    return {true, stream.str()};
}

OperationResult GameMemory::maximize_player_force_loyalty() {
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    const Officer* player = player_officer();
    if (!player) {
        return {false, "当前扮演武将无效，请刷新或重新 Attach。"};
    }
    if (!player->force_address) {
        return {false, "当前扮演武将没有所属势力，无法执行本势力满忠。"};
    }

    // 比较 force_address 而不是比较“刘备军”字符串：地址才是游戏中同一势力
    // 的真实身份，字符串只是给人看的派生名称。
    const std::uintptr_t player_force = player->force_address;
    const std::string faction = player->faction;
    std::unordered_set<std::uint16_t> ids;
    for (const auto& officer : officers_) {
        if (officer.force_address == player_force) {
            ids.insert(officer.id);
        }
    }
    if (ids.empty()) {
        return {false, "没有读取到当前势力的有效武将。"};
    }

    OperationResult result = maximize_loyalty(ids);
    if (result.ok) {
        result.message = faction + "：" + result.message;
    }
    return result;
}

OperationResult GameMemory::clear_talked_flags(std::size_t* cleared) {
    if (cleared) {
        *cleared = 0;
    }
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }

    std::size_t changed = 0;
    for (const auto& officer : officers_) {
        std::uint32_t flags{};
        if (!read(officer.address + kTalkFlagOffset, flags)) {
            return {false, win32_error("读取对话状态")};
        }
        if ((flags & kTalkedMask) == 0) {
            continue;
        }
        std::uint16_t live_id{};
        if (!read(officer.address + kOfficerIdOffset, live_id) ||
            live_id != officer.id) {
            return {false, "武将对象已经变化，请刷新或重新 Attach。"};
        }
        // flags 是位集合。~kTalkedMask 把目标位变成0、其余位变成1；再与原值
        // 做 &，只清“已对话”这一位，不影响送礼、事件等其他状态位。
        const std::uint32_t updated = flags & ~kTalkedMask;
        if (!write(officer.address + kTalkFlagOffset, updated)) {
            return {false, win32_error("清除对话限制")};
        }
        std::uint32_t verified{};
        if (!read(officer.address + kTalkFlagOffset, verified) ||
            verified != updated) {
            return {false, "对话状态写入后校验失败。"};
        }
        ++changed;
    }
    if (cleared) {
        *cleared = changed;
    }
    std::ostringstream stream;
    stream << "无限对话已开启；本次清除了 " << changed
           << " 名武将的已对话标志。";
    return {true, stream.str()};
}

OperationResult GameMemory::ensure_player_action_points(
    std::uint8_t minimum,
    bool* raised,
    std::uint8_t* resulting_value) {
    if (raised) {
        *raised = false;
    }
    if (resulting_value) {
        *resulting_value = 0;
    }
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }

    // 常驻功能每0.25秒调用一次，期间可能读档或换场景，所以不能盲信 Attach
    // 时缓存的玩家地址。每次都从 manager 全局重新取当前主角并校验 ID/vtable。
    std::uintptr_t current_manager{};
    std::uintptr_t player_address{};
    if (!read(module_.base + kManagerGlobalRva, current_manager) ||
        !current_manager ||
        !read(current_manager + kPlayerOfficerOffset, player_address) ||
        !player_address) {
        return {false, "当前扮演武将尚未就绪，请进入城市画面后重试。"};
    }
    std::uintptr_t live_vtable{};
    std::uint16_t live_id{};
    if (!read(player_address, live_vtable) ||
        live_vtable < module_.base ||
        live_vtable >= module_.base + module_.size ||
        !read(player_address + kOfficerIdOffset, live_id) ||
        !find_officer(live_id)) {
        return {false, "当前扮演武将对象已经变化，请刷新或重新 Attach。"};
    }

    std::uint8_t value{};
    if (!read(player_address + kActionPointOffset, value)) {
        return {false, win32_error("读取行动力")};
    }
    // 使用“下限”而不是每次强制写200：如果游戏、道具或其他修改让行动力
    // 已经高于200，本修改器不会反而把它降下来。
    if (value < minimum) {
        if (!write(player_address + kActionPointOffset, minimum)) {
            return {false, win32_error("写入行动力")};
        }
        if (!read(player_address + kActionPointOffset, value) || value < minimum) {
            return {false, "行动力写入后校验失败。"};
        }
        if (raised) {
            *raised = true;
        }
    }
    if (resulting_value) {
        *resulting_value = value;
    }
    std::ostringstream stream;
    stream << "无限行动力已开启；当前行动力 "
           << static_cast<unsigned>(value) << "（最低保持 "
           << static_cast<unsigned>(minimum) << "）。";
    return {true, stream.str()};
}

OperationResult GameMemory::scan_cities(std::vector<CityRecord>& output) const {
    // 与武将表一样，城市表先整体读取，再逐个验证对象类型、ID、邻接和资源。
    // 城市写入会影响整个势力，因此任何一项结构不符合 v1.1.0 预期都整批拒绝。
    output.clear();
    std::array<std::uintptr_t, kCityCapacity> pointers{};
    if (!read_bytes(manager_ + kCityTableOffset, pointers.data(), sizeof(pointers))) {
        return {false, win32_error("读取城市指针表")};
    }
    std::unordered_map<std::uintptr_t, std::uint16_t> id_by_address;
    for (std::size_t id = 0; id < pointers.size(); ++id) {
        if (!pointers[id]) {
            return {false, "城市指针表包含空项，已拒绝管理人员。"};
        }
        id_by_address[pointers[id]] = static_cast<std::uint16_t>(id);
    }

    const auto expected_vtable = module_.base + kCityVtableRva;
    std::array<std::uint8_t, kCitySize> raw{};
    output.reserve(kCityCapacity);
    for (std::size_t id = 0; id < pointers.size(); ++id) {
        const auto address = pointers[id];
        if (!read_bytes(address, raw.data(), raw.size()) ||
            load_u64(raw.data(), 0) != expected_vtable ||
            load_u16(raw.data(), kCityIdOffset) != id) {
            return {false, "城市对象结构校验失败，已拒绝管理人员。"};
        }

        CityRecord city;
        city.id = static_cast<std::uint16_t>(id);
        city.address = address;
        const auto administration = static_cast<std::uintptr_t>(
            load_u64(raw.data(), kCityAdministrationOffset));
        if (administration &&
            !read(administration + kAdministrationForceOffset, city.force_address)) {
            return {false, "读取城市所属势力失败，已拒绝管理人员。"};
        }
        city.governor_address = static_cast<std::uintptr_t>(
            load_u64(raw.data(), kCityGovernorOffset));
        city.gold = load_u32(raw.data(), kCityGoldOffset);
        city.supplies = load_u32(raw.data(), kCitySuppliesOffset);
        city.troops = load_u32(raw.data(), kCityTroopsOffset);
        city.bandit_leader_address = static_cast<std::uintptr_t>(
            load_u64(raw.data(), kCityBanditLeaderOffset));
        city.bandit_troops = load_u32(raw.data(), kCityBanditTroopsOffset);
        // 正常资源远低于一亿。这个宽松上限只用于识别偏移错误，不限制玩家存档。
        if (city.gold > 100'000'000U || city.supplies > 100'000'000U ||
            city.troops > 100'000'000U) {
            return {false, "城市资源字段范围异常，已拒绝管理人员。"};
        }
        if (city.bandit_troops > 100'000'000U ||
            (city.bandit_troops && !city.bandit_leader_address)) {
            return {false, "城市剿匪兵力数据异常，请刷新后重试。"};
        }
        if (city.bandit_leader_address) {
            std::array<std::uint8_t, kOfficerSize> leader{};
            if (!read_bytes(city.bandit_leader_address, leader.data(), leader.size())) {
                return {false, "读取城市剿匪头目失败，请刷新后重试。"};
            }
            const auto leader_id = load_u16(leader.data(), kOfficerIdOffset);
            const auto leader_vtable = load_u64(leader.data(), 0);
            std::uintptr_t table_address{};
            if (!leader_id || leader_id >= kOfficerCapacity ||
                leader_vtable < module_.base || leader_vtable >= module_.base + module_.size ||
                !read(manager_ + kOfficerTableOffset + leader_id * sizeof(std::uintptr_t),
                      table_address) || table_address != city.bandit_leader_address) {
                return {false, "城市剿匪头目指针校验失败，请刷新后重试。"};
            }
            city.bandit_leader_name = extract_name(leader.data(), leader.size());
            if (city.bandit_leader_name.empty()) {
                return {false, "城市剿匪头目姓名无效，请刷新后重试。"};
            }
        }
        std::unordered_set<std::uint16_t> unique_neighbors;
        for (std::size_t slot = 0; slot < kCityNeighborCapacity; ++slot) {
            const auto neighbor = static_cast<std::uintptr_t>(load_u64(
                raw.data(), kCityNeighborOffset + slot * sizeof(std::uintptr_t)));
            if (!neighbor) {
                continue;
            }
            const auto found = id_by_address.find(neighbor);
            if (found == id_by_address.end() || found->second == id ||
                !unique_neighbors.insert(found->second).second) {
                return {false, "城市邻接表校验失败，已拒绝管理人员。"};
            }
            city.neighbors.push_back(found->second);
        }
        output.push_back(std::move(city));
    }

    // 地图道路必须双向：A 把 B 列为邻城时，B 也必须列出 A。
    for (const auto& city : output) {
        for (const auto neighbor_id : city.neighbors) {
            const auto& neighbor = output[neighbor_id];
            if (std::find(
                    neighbor.neighbors.begin(), neighbor.neighbors.end(), city.id) ==
                neighbor.neighbors.end()) {
                return {false, "城市邻接关系不是双向数据，已拒绝管理人员。"};
            }
        }
    }
    return {true, "城市表读取成功。"};
}

std::optional<std::uintptr_t> GameMemory::status_object(
    std::uint16_t status_id) const {
    // 身份对象是 0x10 字节连续小对象。优先复用当前武将已经引用的精确地址；
    // 若某身份当前无人担任（常见于都督军师），再从任一已知身份反推数组首址。
    for (const auto& officer : officers_) {
        if (officer.status == status_id && officer.status_address) {
            return officer.status_address;
        }
    }
    for (const auto& officer : officers_) {
        if (!officer.status_address || officer.status < 1 || officer.status > 14) {
            continue;
        }
        const auto first = officer.status_address -
                           static_cast<std::uintptr_t>(officer.status - 1) * 0x10;
        const auto candidate = first + static_cast<std::uintptr_t>(status_id - 1) * 0x10;
        std::uintptr_t known_vtable{};
        std::uintptr_t candidate_vtable{};
        std::uint16_t candidate_id{};
        if (read(officer.status_address, known_vtable) &&
            read(candidate, candidate_vtable) && candidate_vtable == known_vtable &&
            read(candidate + kStatusIdOffset, candidate_id) &&
            candidate_id == status_id) {
            return candidate;
        }
    }
    return std::nullopt;
}

OperationResult GameMemory::classify_city_types(
    const std::vector<CityRecord>& cities,
    std::uintptr_t player_force,
    std::vector<CityClassification>& output) const {
    output.clear();
    std::uintptr_t vtable{};
    std::array<std::uint8_t, kDiplomacyForceCapacity> alliance_months{};
    if (!player_force || !read(player_force, vtable) ||
        vtable != module_.base + kForceVtableRva ||
        !read_bytes(player_force + kForceAllianceMonthsOffset,
                    alliance_months.data(), alliance_months.size())) {
        return {false, "读取同盟期限失败，无法确定城市类型，请刷新后重试。"};
    }
    std::unordered_set<std::uintptr_t> checked_forces{player_force};
    std::unordered_set<std::uintptr_t> safe_allies;
    std::vector<CityConnections> connections;
    connections.reserve(cities.size());
    for (const auto& city : cities) {
        connections.push_back({city.force_address, city.neighbors, city.bandit_troops});
        const auto force = city.force_address;
        if (!force || !checked_forces.insert(force).second) continue;
        std::uint8_t force_id{};
        if (!read(force, vtable) || vtable != module_.base + kForceVtableRva ||
            !read(force + kForceIdOffset, force_id) || force_id >= alliance_months.size()) {
            return {false, "城市势力外交数据校验失败，请刷新后重试。"};
        }
        if (is_safe_alliance(alliance_months[force_id])) safe_allies.insert(force);
    }
    std::uintptr_t user_vtable{}, gem_address{};
    std::uint8_t gem_flags{};
    std::array<std::uint8_t, 0x14> gem{};
    if (!read(manager_ + kUserPersonDataOffset, user_vtable) ||
        user_vtable != module_.base + kUserPersonDataVtableRva ||
        !read(manager_ + kGemTableOffset + kRulerDispatchGemId * sizeof(std::uintptr_t),
              gem_address) || !gem_address ||
        !read_bytes(gem_address, gem.data(), gem.size()) ||
        load_u64(gem.data(), 0) != module_.base + kGemVtableRva ||
        load_u16(gem.data(), 8) != kRulerDispatchGemId ||
        load_u16(gem.data(), 0xA) != kRulerDispatchGemId || gem[0xC] != 8 ||
        load_u16(gem.data(), 0xE) != 0x6F ||
        !read(manager_ + kUserPersonDataOffset + kGemUnlockFlagsOffset +
                  kRulerDispatchGemId / 8, gem_flags)) {
        return {false, "读取派遣精兵（势）宝珠解锁状态失败，请刷新后重试。"};
    }
    const bool dispatch_unlocked = (gem_flags & (1U << (kRulerDispatchGemId % 8))) != 0;
    std::uint16_t ruler_city_id{};
    if (dispatch_unlocked) {
        std::uintptr_t ruler_address{}, ruler_city_address{};
        if (!read(player_force + kForceCurrentRulerOffset, ruler_address) || !ruler_address ||
            !read(ruler_address + kOfficerCityOffset, ruler_city_address)) {
            return {false, "读取君主所在城市失败，请刷新后重试。"};
        }
        for (const auto& city : cities) {
            if (city.id && city.address == ruler_city_address && city.force_address == player_force) {
                ruler_city_id = city.id;
                break;
            }
        }
    }
    output = classify_city_connections(connections, player_force, safe_allies,
                                       ruler_city_id, dispatch_unlocked);
    return {true, "已按同盟期限、派遣精兵（势）和剿匪需求计算城市类型。"};
}

OperationResult GameMemory::read_player_cities(std::vector<CityInfo>& output) const {
    output.clear();
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    const Officer* player = player_officer();
    if (!player || !player->force_address) {
        return {false, "当前扮演武将没有可管理的所属势力。"};
    }

    std::vector<CityRecord> records;
    auto scanned = scan_cities(records);
    if (!scanned.ok) {
        return scanned;
    }
    const auto player_force = player->force_address;

    constexpr auto kUnreachable = std::numeric_limits<std::uint16_t>::max();
    std::vector<CityClassification> city_types;
    const auto classified = classify_city_types(records, player_force, city_types);
    if (!classified.ok) return classified;

    std::unordered_map<std::uintptr_t, const Officer*> officer_by_address;
    for (const auto& officer : officers_) {
        officer_by_address[officer.address] = &officer;
    }

    for (const auto& city : records) {
        if (city.id == 0 || city.force_address != player_force) {
            continue;
        }
        CityInfo info;
        info.id = city.id;
        info.name = kCityNames[city.id];
        info.type = city_types[city.id].type;
        info.ruler_dispatch_frontline = city_types[city.id].ruler_dispatch_frontline;
        info.bandit_support = city_types[city.id].bandit_support;
        info.frontline_distance = info.type == CityType::Frontline
                                      ? 0
                                  : info.type == CityType::NearFrontline
                                      ? 1
                                      : kUnreachable;
        info.is_frontline = info.type == CityType::Frontline;
        info.gold = city.gold;
        info.supplies = city.supplies;
        info.troops = city.troops;
        info.bandit_leader_name = city.bandit_leader_name;
        info.bandit_troops = city.bandit_troops;

        info.friendly_neighbors = city_types[city.id].friendly_neighbors;
        info.enemy_neighbors = city_types[city.id].enemy_neighbors;
        info.importance = info.friendly_neighbors + info.enemy_neighbors;

        const Officer* governor = nullptr;
        const auto governor_found = officer_by_address.find(city.governor_address);
        if (governor_found != officer_by_address.end()) {
            governor = governor_found->second;
            info.governor_id = governor->id;
            info.governor_name = governor->name;
            info.compatibility = governor->compatibility;
            info.is_capital = governor->status == kRulerStatus;
        }
        const std::uint16_t tactician_status =
            governor && governor->status == kRulerStatus
                ? kRulerTacticianStatus
            : governor && governor->status == kViceroyStatus
                ? kViceroyTacticianStatus
                : kGovernorTacticianStatus;
        for (const auto& officer : officers_) {
            if (officer.force_address != player_force ||
                officer.city_address != city.address) {
                continue;
            }
            ++info.officer_count;
            info.total_leadership += officer.leadership;
            info.total_martial += officer.martial;
            info.total_intelligence += officer.intelligence;
            info.total_politics += officer.politics;
            const auto effective = effective_officer_abilities(officer);
            for (std::size_t x = 0; x < effective.size(); ++x) {
                info.effective_ability_totals[x] += effective[x];
            }
            if (!info.tactician_id && officer.status == tactician_status) {
                info.tactician_id = officer.id;
                info.tactician_name = officer.name;
            }
        }
        const auto recommendation = wartime_tacticians_.find(city.id);
        if (recommendation != wartime_tacticians_.end()) {
            const auto& selection = recommendation->second;
            const auto* candidate = find_officer(selection.officer_id);
            if (selection.city_address == city.address &&
                selection.force_address == player_force &&
                selection.governor_id == info.governor_id &&
                selection.daily_id == info.tactician_id && candidate &&
                candidate->city_address == city.address &&
                candidate->force_address == player_force) {
                info.wartime_tactician_id = candidate->id;
                info.wartime_tactician_name = candidate->name;
            }
        }
        output.push_back(std::move(info));
    }

    std::stable_sort(output.begin(), output.end(), [](const CityInfo& left,
                                                       const CityInfo& right) {
        if (left.type != right.type) {
            return left.type < right.type;
        }
        if (left.importance != right.importance) {
            return left.importance > right.importance;
        }
        return left.id < right.id;
    });

    const auto frontline_count = static_cast<std::size_t>(std::count_if(
        output.begin(), output.end(), [](const CityInfo& city) {
            return city.type == CityType::Frontline;
        }));
    std::ostringstream message;
    message << "读取到当前势力 " << output.size() << " 座城市，其中 "
            << frontline_count << " 座前线、"
            << std::count_if(output.begin(), output.end(), [](const CityInfo& city) {
                   return city.type == CityType::NearFrontline;
               })
            << " 座支援城市。";
    return {true, message.str()};
}

OperationResult GameMemory::appoint_governor(
    std::uint16_t city_id,
    std::uint16_t officer_id) {
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    auto refreshed = refresh_officers();
    if (!refreshed.ok) {
        return refreshed;
    }
    const Officer* player = player_officer();
    if (!player || !player->force_address) {
        return {false, "当前扮演武将没有可管理的所属势力。"};
    }
    const auto player_force = player->force_address;

    std::vector<CityRecord> cities;
    auto cities_scanned = scan_cities(cities);
    if (!cities_scanned.ok) {
        return cities_scanned;
    }
    if (city_id == 0 || city_id >= cities.size() ||
        cities[city_id].force_address != player_force) {
        return {false, "目标城市已失效或不再属于当前势力，请刷新后重试。"};
    }
    const CityRecord& target_city = cities[city_id];

    const Officer* selected = find_officer(officer_id);
    if (!selected || selected->force_address != player_force) {
        return {false, "所选武将已失效或不再属于当前势力，请刷新后重试。"};
    }
    if (selected->is_player || selected->status == kRulerStatus ||
        selected->status == kViceroyStatus ||
        selected->status == kViceroyTacticianStatus ||
        selected->status < kRulerStatus || selected->status > kCommonOfficerStatus) {
        return {false, "所选武将是玩家、君主、都督、都督军师或特殊身份，不能安全改任太守。"};
    }
    const std::string selected_name = selected->name;

    const auto source_city = std::find_if(
        cities.begin(), cities.end(), [&](const CityRecord& city) {
            return city.address == selected->city_address;
        });
    if (source_city == cities.end() || source_city->force_address != player_force) {
        return {false, "所选武将当前所在城市无效，请刷新后重试。"};
    }

    const Officer* old_governor = nullptr;
    if (target_city.governor_address) {
        const auto found = std::find_if(
            officers_.begin(), officers_.end(), [&](const Officer& officer) {
                return officer.address == target_city.governor_address;
            });
        if (found == officers_.end() || found->force_address != player_force ||
            found->city_address != target_city.address) {
            return {false, "目标城市的现任太守数据异常，请刷新后重试。"};
        }
        old_governor = &*found;
        if (old_governor->address == selected->address) {
            if (selected->status != kGovernorStatus) {
                return {false, "目标城市的太守身份与城市记录不一致，请刷新后重试。"};
            }
            return {true, selected->name + "已经是" + kCityNames[city_id] + "太守。"};
        }
        if (old_governor->is_player || old_governor->status == kRulerStatus ||
            old_governor->status == kViceroyStatus ||
            old_governor->status != kGovernorStatus) {
            return {false, "君主、都督或玩家担任太守的城市不能在此处改任。"};
        }
    }
    const bool had_old_governor = old_governor != nullptr;
    const std::string old_governor_name = old_governor ? old_governor->name : std::string{};

    const bool clears_source_governor =
        source_city->address != target_city.address &&
        source_city->governor_address == selected->address;
    if (selected->status == kGovernorStatus &&
        source_city->governor_address != selected->address) {
        return {false, "所选武将的太守身份与原城市记录不一致，请刷新后重试。"};
    }

    const auto governor_status = status_object(kGovernorStatus);
    const auto common_status = status_object(kCommonOfficerStatus);
    if (!governor_status || (old_governor && !common_status)) {
        return {false, "无法定位太守或一般武将身份对象，未写入任何数据。"};
    }

    struct OfficerChange {
        const Officer* officer{};
        std::uintptr_t old_status{};
        std::uintptr_t old_city{};
        std::uintptr_t new_status{};
        std::uintptr_t new_city{};
    };
    struct CityChange {
        const CityRecord* city{};
        std::uintptr_t old_governor{};
        std::uintptr_t new_governor{};
    };
    std::vector<OfficerChange> officer_changes;
    if (old_governor) {
        officer_changes.push_back(
            {old_governor,
             old_governor->status_address,
             old_governor->city_address,
             *common_status,
             old_governor->city_address});
    }
    officer_changes.push_back(
        {selected,
         selected->status_address,
         selected->city_address,
         *governor_status,
         target_city.address});

    std::vector<CityChange> city_changes;
    if (clears_source_governor) {
        city_changes.push_back({&*source_city, source_city->governor_address, 0});
    }
    city_changes.push_back(
        {&target_city, target_city.governor_address, selected->address});

    // 点击到真正写入之间游戏可能已经任免或调动。先逐项确认旧快照，避免把
    // 基于旧页面的选择覆盖到新局面。
    for (const auto& change : officer_changes) {
        std::uint16_t live_id{};
        std::uintptr_t live_status{};
        std::uintptr_t live_city{};
        if (!read(change.officer->address + kOfficerIdOffset, live_id) ||
            live_id != change.officer->id ||
            !read(change.officer->address + kOfficerStatusOffset, live_status) ||
            live_status != change.old_status ||
            !read(change.officer->address + kOfficerCityOffset, live_city) ||
            live_city != change.old_city) {
            return {false, "武将任职在确认前已经变化，请刷新后重新选择。"};
        }
    }
    for (const auto& change : city_changes) {
        std::uint16_t live_id{};
        std::uintptr_t live_governor{};
        if (!read(change.city->address + kCityIdOffset, live_id) ||
            live_id != change.city->id ||
            !read(change.city->address + kCityGovernorOffset, live_governor) ||
            live_governor != change.old_governor) {
            return {false, "城市太守在确认前已经变化，请刷新后重新选择。"};
        }
    }

    const auto restore = [&]() {
        bool restored = true;
        for (const auto& change : city_changes) {
            restored = write(
                           change.city->address + kCityGovernorOffset,
                           change.old_governor) &&
                       restored;
        }
        for (const auto& change : officer_changes) {
            restored = write(
                           change.officer->address + kOfficerCityOffset,
                           change.old_city) &&
                       restored;
            restored = write(
                           change.officer->address + kOfficerStatusOffset,
                           change.old_status) &&
                       restored;
        }
        return restored;
    };

    bool wrote = true;
    for (const auto& change : officer_changes) {
        wrote = write(
                    change.officer->address + kOfficerCityOffset,
                    change.new_city) &&
                wrote;
        wrote = write(
                    change.officer->address + kOfficerStatusOffset,
                    change.new_status) &&
                wrote;
    }
    for (const auto& change : city_changes) {
        wrote = write(
                    change.city->address + kCityGovernorOffset,
                    change.new_governor) &&
                wrote;
    }
    if (!wrote) {
        const bool restored = restore();
        refresh_officers();
        return {false,
                restored ? "任命太守写入失败，原数据已恢复。"
                         : "任命太守写入失败，且原数据未能完全恢复。"};
    }

    bool verified = true;
    for (const auto& change : officer_changes) {
        std::uintptr_t live_status{};
        std::uintptr_t live_city{};
        verified = read(
                       change.officer->address + kOfficerStatusOffset,
                       live_status) &&
                   live_status == change.new_status &&
                   read(change.officer->address + kOfficerCityOffset, live_city) &&
                   live_city == change.new_city && verified;
    }
    for (const auto& change : city_changes) {
        std::uintptr_t live_governor{};
        verified = read(
                       change.city->address + kCityGovernorOffset,
                       live_governor) &&
                   live_governor == change.new_governor && verified;
    }
    if (!verified) {
        const bool restored = restore();
        refresh_officers();
        return {false,
                restored ? "任命太守读回校验失败，原数据已恢复。"
                         : "任命太守读回校验失败，且原数据未能完全恢复。"};
    }

    refreshed = refresh_officers();
    if (!refreshed.ok) {
        const bool restored = restore();
        refresh_officers();
        return {false,
                restored ? refreshed.message + " 原数据已恢复。"
                         : refreshed.message + " 原数据未能完全恢复。"};
    }

    std::string message = "已将" + selected_name + "设为" +
                          std::string(kCityNames[city_id]) + "太守";
    if (source_city->address != target_city.address) {
        message += "并调入该城";
    }
    if (had_old_governor) {
        message += "，原太守" + old_governor_name + "已改为一般武将";
    }
    message += "。";
    return {true, std::move(message)};
}

OperationResult GameMemory::auto_manage_cities(
    const std::unordered_set<std::uint16_t>& city_ids,
    bool redistribute_resources,
    bool preserve_current_governors,
    const CityManagementConfig& config) {
    // =========================================================================
    // 一键管理人员：本函数使用的完整分配原则
    // =========================================================================
    //
    // 一、武将太守分
    // --------------
    // 三类城市各有一行可配置的统、武、智、政、魅权重。每行先除以本行权重
    // 总和换算成比例，再计算太守分，因此界面输入不要求合计为100：
    //
    //   前线 =
    //       统率×70% + 武力×15% + 智力×10% + 政治×5% + 魅力×0%
    //
    //   支援城市 =
    //       统率×40% + 武力×10% + 智力×15% + 政治×20% + 魅力×15%
    //
    //   后方 =
    //       统率×0% + 武力×0% + 智力×15% + 政治×50% + 魅力×35%
    //
    // 王佐不靠虚高分数插队，而是在后方太守专属步骤中严格优先。
    // 顶级谋士分也在Officer中预先算好并可叠加：
    // 兵贵神速4、卧龙3、狼顾2、凤雏1；例如吴起14+13得到4+2=6分。
    //
    // 二、城市分类、容量与执行顺序
    // ----------------------------
    // 与敌城相连的是前线；已解锁派遣精兵（势）的君主驻城也作为前线。
    // 支援城按前线覆盖筛除冗余候选，仍有贼兵的后方城也按支援城市分配。
    // 城市按类型优先、同类按连接总数降序。配置中的30/19/12按比例映射到总量610的基础权重。
    //
    // 1. 固定勾选范围内的君主、都督；若启用保留太守，也固定各城现任太守。
    //    君主城先扩圈，再按本城全体现有奇才之外的正增益补入一名谋士并扩圈。
    // 2. 本人及可召唤圈成员统率、武力均<=83的王佐按政治顺序任后方太守；
    //    任命完成后，按城市顺序
    //    对其余已确定太守的城市统一扩圈，包括都督城和保留现任太守的城市。
    // 3. 此时以各城已分配人数为初始最大人数，将人员池剩余名额逐格交给
    //    city_weight/(maximum_count+1)最高的城市，不预留太守或军师。
    // 4. 硬关系圈做全局“圈—城市”匹配，整圈入城；历史阵营不再成批分配。
    // 5. 太守之后先匹配王佐政治军师，再匹配战时人选；各轮先看专属分，
    //    再看智力与相性。硬圈/散将补缺均逐人逐项按V(x)=x+2*max(x-60,0)
    //    转换有效能力，目标也转换，不作人均或人数惩罚。剩余武将先按补缺收益
    //    保留90%候选，再按85%本人相性+15%历史归队分选择。
    //
    // 五、资源和安全
    // --------------
    // 勾选资源管理时，金、兵粮、士兵只在所选城市间守恒重分配，三种城市使用
    // 不同最低储备和权重。真正写入前保存所有旧值并核对实时快照；任意写入或
    // 回读失败都整体回滚。未勾选城市及其人员、资源始终不在本函数的写入范围。
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    if (city_ids.empty()) {
        return {false, "请至少选择一座要管理的城市。"};
    }
    const auto valid_type_config = [](const CityManagementTypeConfig& value) {
        return value.officer_weight >= 0 && value.target_leadership >= 0 &&
               value.target_leadership <= 100 && value.target_martial >= 0 &&
               value.target_martial <= 100 && value.target_intelligence >= 0 &&
               value.target_intelligence <= 100 && value.target_politics >= 0 &&
               value.target_politics <= 100;
    };
    const int configured_weight_sum = config.frontline.officer_weight +
                                       config.support.officer_weight +
                                       config.rear.officer_weight;
    if (!valid_type_config(config.frontline) ||
        !valid_type_config(config.support) || !valid_type_config(config.rear) ||
        configured_weight_sum <= 0) {
        return {false, "城市人员配置无效：权重合计必须大于0，四维目标必须在0～100之间。"};
    }
    const auto valid_governor_weights = [](const GovernorScoreWeights& value) {
        const std::array weights{value.leadership, value.martial, value.intelligence,
                                 value.politics, value.charisma};
        return std::all_of(weights.begin(), weights.end(), [](const int weight) {
                   return weight >= 0 && weight <= 10'000;
               }) &&
               std::accumulate(weights.begin(), weights.end(), 0) > 0;
    };
    if (!valid_governor_weights(config.frontline_governor) ||
        !valid_governor_weights(config.support_governor) ||
        !valid_governor_weights(config.rear_governor)) {
        return {false, "太守评分权重无效：每项必须为0～10000，且每类城市的五项合计必须大于0。"};
    }
    auto refreshed = refresh_officers();
    if (!refreshed.ok) {
        return refreshed;
    }
    // refresh使用默认值供读取型测试和界面快照检查；真正执行分配前必须按用户
    // 当前输入重算。calculate_governor_score_x100内部会先按本行总和归一化。
    for (auto& officer : officers_) {
        officer.frontline_governor_score = calculate_governor_score_x100(
            officer, config.frontline_governor);
        officer.near_frontline_governor_score = calculate_governor_score_x100(
            officer, config.support_governor);
        officer.rear_governor_score = calculate_governor_score_x100(
            officer, config.rear_governor);
    }
    const Officer* player = player_officer();
    if (!player || !player->force_address) {
        return {false, "当前扮演武将没有可管理的所属势力。"};
    }
    const auto player_force = player->force_address;

    std::vector<CityRecord> all_cities;
    auto cities_scanned = scan_cities(all_cities);
    if (!cities_scanned.ok) {
        return cities_scanned;
    }

    constexpr auto kUnreachable = std::numeric_limits<std::uint16_t>::max();
    std::vector<CityClassification> city_types;
    const auto classified = classify_city_types(all_cities, player_force, city_types);
    if (!classified.ok) return classified;

    struct PlannedCity {
        const CityRecord* source{};
        CityType type{CityType::Rear};
        std::uint16_t frontline_distance{kUnreachable};
        std::uint8_t importance{};
        std::uint8_t friendly_neighbors{};
        std::uint8_t enemy_neighbors{};
        std::vector<std::size_t> assigned;
        std::size_t maximum_count{};
        std::optional<int> compatibility;
        std::uintptr_t new_governor{};
        std::uint32_t new_gold{};
        std::uint32_t new_supplies{};
        std::uint32_t new_troops{};
    };

    std::vector<PlannedCity> cities;
    cities.reserve(city_ids.size());
    for (const auto id : city_ids) {
        if (id == 0 || id >= all_cities.size() ||
            all_cities[id].force_address != player_force) {
            return {false, "所选城市已失效或不再属于当前势力，请刷新后重试。"};
        }
        PlannedCity city;
        city.source = &all_cities[id];
        city.type = city_types[id].type;
        city.frontline_distance = city.type == CityType::Frontline
                                      ? 0
                                  : city.type == CityType::NearFrontline
                                      ? 1
                                      : kUnreachable;
        city.friendly_neighbors = city_types[id].friendly_neighbors;
        city.enemy_neighbors = city_types[id].enemy_neighbors;
        city.importance = city.friendly_neighbors + city.enemy_neighbors;
        city.new_gold = all_cities[id].gold;
        city.new_supplies = all_cities[id].supplies;
        city.new_troops = all_cities[id].troops;
        cities.push_back(std::move(city));
    }
    std::stable_sort(cities.begin(), cities.end(), [](const PlannedCity& left,
                                                       const PlannedCity& right) {
        if (left.type != right.type) {
            return left.type < right.type;
        }
        if (left.importance != right.importance) {
            return left.importance > right.importance;
        }
        return left.source->id < right.source->id;
    });

    std::unordered_map<std::uintptr_t, std::size_t> city_index_by_address;
    for (std::size_t index = 0; index < cities.size(); ++index) {
        city_index_by_address[cities[index].source->address] = index;
    }

    struct PlannedOfficer {
        const Officer* source{};
        int assigned_city{-1};
        std::uint16_t new_status{kCommonOfficerStatus};
        bool immovable{};
    };
    std::vector<PlannedOfficer> pool;
    for (const auto& officer : officers_) {
        if (officer.force_address != player_force ||
            !city_index_by_address.contains(officer.city_address)) {
            continue;
        }
        if (officer.status < kRulerStatus || officer.status > kCommonOfficerStatus) {
            return {false, "所选城市含有不能安全调动的特殊身份武将，已取消操作。"};
        }
        PlannedOfficer planned;
        planned.source = &officer;
        const auto current_city_index =
            city_index_by_address.at(officer.city_address);
        const bool preserved_governor =
            preserve_current_governors &&
            cities[current_city_index].source->governor_address == officer.address;
        planned.immovable =
            officer.is_player || officer.status == kRulerStatus ||
            officer.status == kViceroyStatus ||
            officer.status == kViceroyTacticianStatus || preserved_governor;
        if (planned.immovable) {
            planned.assigned_city = static_cast<int>(current_city_index);
            planned.new_status = officer.status;
        }
        pool.push_back(planned);
    }
    std::unordered_map<std::uintptr_t, std::size_t> pool_index_by_address;
    std::unordered_map<std::uint16_t, std::size_t> pool_index_by_id;
    for (std::size_t index = 0; index < pool.size(); ++index) {
        pool_index_by_address[pool[index].source->address] = index;
        pool_index_by_id[pool[index].source->id] = index;
        if (pool[index].assigned_city >= 0) {
            cities[static_cast<std::size_t>(pool[index].assigned_city)]
                .assigned.push_back(index);
        }
    }

    const auto type_config = [&](CityType type) -> const CityManagementTypeConfig& {
        switch (type) {
            case CityType::Frontline:
                return config.frontline;
            case CityType::NearFrontline:
                return config.support;
            case CityType::Rear:
                return config.rear;
        }
        return config.rear;
    };
    const auto city_weight = [&](const PlannedCity& city) {
        const double base = 610.0 *
                            static_cast<double>(type_config(city.type).officer_weight) /
                            static_cast<double>(configured_weight_sum);
        switch (city.type) {
            case CityType::Frontline:
                return base + static_cast<double>(city.importance) * 20.0;
            case CityType::NearFrontline:
                return base + static_cast<double>(city.importance) * 15.0;
            case CityType::Rear:
                return base + static_cast<double>(city.importance) * 10.0;
        }
        return 0.0;
    };
    const auto frontline_count = static_cast<std::size_t>(std::count_if(
        cities.begin(), cities.end(), [](const PlannedCity& city) {
            return city.type == CityType::Frontline;
        }));

    // 亲子方向已在refresh_officers的完整快照上判定；这里仅限制召唤目标到勾选池。
    CircleAdjacency combined_adjacency(pool.size());
    for (std::size_t index = 0; index < pool.size(); ++index) {
        for (const auto related_id : pool[index].source->circle_summon_ids) {
            const auto related = pool_index_by_id.find(related_id);
            if (related != pool_index_by_id.end()) {
                combined_adjacency[index].push_back(related->second);
            }
        }
    }
    const auto governor_score = [](const Officer& officer, CityType type) {
        switch (type) {
            case CityType::Frontline:
                return officer.frontline_governor_score;
            case CityType::NearFrontline:
                return officer.near_frontline_governor_score;
            case CityType::Rear:
                return officer.rear_governor_score;
        }
        return 0;
    };
    const auto has_talent = [](const Officer& officer, std::uint16_t talent_id) {
        return officer.primary_talent_id == talent_id ||
               officer.secondary_talent_id == talent_id;
    };

    const auto remove_from_city = [&](std::size_t officer_index,
                                      std::size_t city_index) {
        auto& members = cities[city_index].assigned;
        members.erase(
            std::remove(members.begin(), members.end(), officer_index),
            members.end());
    };
    const auto assign_to_city = [&](std::size_t officer_index,
                                    std::size_t city_index) {
        auto& officer = pool[officer_index];
        if (officer.assigned_city == static_cast<int>(city_index)) {
            if (std::find(
                    cities[city_index].assigned.begin(),
                    cities[city_index].assigned.end(),
                    officer_index) == cities[city_index].assigned.end()) {
                cities[city_index].assigned.push_back(officer_index);
            }
            return true;
        }
        if (officer.assigned_city >= 0) {
            if (officer.immovable) {
                return false;
            }
            remove_from_city(
                officer_index, static_cast<std::size_t>(officer.assigned_city));
        }
        officer.assigned_city = static_cast<int>(city_index);
        officer.new_status = kCommonOfficerStatus;
        cities[city_index].assigned.push_back(officer_index);
        return true;
    };

    // 本城全部已有成员作为起点，沿召唤方向扩展；不经过其他城市已分配的人。
    const auto expand_circle = [&](std::size_t city_index,
                                   const std::vector<std::size_t>& seeds) {
        auto starting_members = cities[city_index].assigned;
        starting_members.insert(starting_members.end(), seeds.begin(), seeds.end());
        const auto members = expand_relation_circle(
            combined_adjacency, starting_members, [&](std::size_t member) {
                return pool[member].assigned_city < 0 ||
                       pool[member].assigned_city == static_cast<int>(city_index);
            });
        for (const auto member : members) {
            if (pool[member].assigned_city < 0) {
                assign_to_city(member, city_index);
            }
        }
    };

    std::vector<bool> is_governor(pool.size(), false);
    const auto set_governor = [&](std::size_t officer_index,
                                  std::size_t city_index,
                                  std::uint16_t status) {
        if (!assign_to_city(officer_index, city_index)) {
            return false;
        }
        pool[officer_index].new_status = status;
        is_governor[officer_index] = true;
        cities[city_index].new_governor = pool[officer_index].source->address;
        cities[city_index].compatibility =
            static_cast<int>(pool[officer_index].source->compatibility);
        return true;
    };

    // 君主和都督自动成为各自城市太守。若要求保留现任太守，其已在建池时
    // 标记为不可移动；主角本身是旧太守时也照常保留。
    for (std::size_t index = 0; index < pool.size(); ++index) {
        if (pool[index].assigned_city < 0) {
            continue;
        }
        const auto status = pool[index].source->status;
        if (status == kRulerStatus || status == kViceroyStatus) {
            const auto city_index =
                static_cast<std::size_t>(pool[index].assigned_city);
            if (!cities[city_index].new_governor ||
                status == kRulerStatus) {
                set_governor(index, city_index, status);
            }
        }
    }
    for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
        if (cities[city_index].new_governor) {
            continue;
        }
        const auto found = pool_index_by_address.find(
            cities[city_index].source->governor_address);
        if (found != pool_index_by_address.end() &&
            pool[found->second].immovable &&
            pool[found->second].assigned_city == static_cast<int>(city_index)) {
            set_governor(
                found->second, city_index, pool[found->second].source->status);
        }
    }

    const auto is_tactician = [&](std::size_t officer_index) {
        const auto status = pool[officer_index].new_status;
        return status == kRulerTacticianStatus ||
               status == kViceroyTacticianStatus ||
               status == kGovernorTacticianStatus;
    };
    const auto desired_tactician_status = [&](std::size_t city_index) {
        const auto leader_found =
            pool_index_by_address.find(cities[city_index].new_governor);
        if (leader_found == pool_index_by_address.end()) {
            return kGovernorTacticianStatus;
        }
        const auto leader_status = pool[leader_found->second].new_status;
        return leader_status == kRulerStatus
                   ? kRulerTacticianStatus
               : leader_status == kViceroyStatus
                   ? kViceroyTacticianStatus
                   : kGovernorTacticianStatus;
    };

    // 君主城先扩自身关系圈，再按本城全体现有奇才之外的增益补人并二次扩圈。
    // 只处理本次勾选范围内的成员；其他城市已分配者不能加入或作为中转。
    // 都督及其他已确定太守的城市在王佐任命结束后统一扩圈。
    for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
        if (!cities[city_index].new_governor) {
            continue;
        }
        const auto leader_index =
            pool_index_by_address.at(cities[city_index].new_governor);
        if (pool[leader_index].new_status != kRulerStatus) {
            continue;
        }
        const auto plan = plan_ruler_city(
            combined_adjacency, cities[city_index].assigned,
            [&](std::size_t member) -> const Officer& { return *pool[member].source; },
            [&](std::size_t member) {
                return pool[member].assigned_city < 0 ||
                       pool[member].assigned_city == static_cast<int>(city_index);
            });
        for (const auto member : plan.members) {
            if (pool[member].assigned_city < 0) assign_to_city(member, city_index);
        }
    }

    // 王佐按政治从高到低，优先任尚无太守的后方城；本人及当前可召唤圈
    // 中任一成员统率或武力>83即跳过。只读试算，不抢已分配者、不拆圈。
    for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
        if (cities[city_index].type != CityType::Rear ||
            cities[city_index].new_governor) {
            continue;
        }
        std::optional<std::size_t> best_wangzuo;
        for (std::size_t index = 0; index < pool.size(); ++index) {
            if (pool[index].assigned_city >= 0 || pool[index].immovable ||
                !governor_candidate_allowed(*pool[index].source, CityType::Rear) ||
                !has_talent(*pool[index].source, kWangZuoTalentId)) {
                continue;
            }
            if (!rear_wangzuo_circle_allowed(
                    combined_adjacency, index,
                    [&](std::size_t member) { return pool[member].assigned_city < 0; },
                    [&](std::size_t member) -> const Officer& {
                        return *pool[member].source;
                    })) {
                continue;
            }
            if (!best_wangzuo ||
                pool[index].source->politics >
                    pool[*best_wangzuo].source->politics ||
                (pool[index].source->politics ==
                     pool[*best_wangzuo].source->politics &&
                 pool[index].source->id < pool[*best_wangzuo].source->id)) {
                best_wangzuo = index;
            }
        }
        if (!best_wangzuo) {
            break;
        }
        set_governor(*best_wangzuo, city_index, kGovernorStatus);
    }

    // 王佐全部任命后，再按现有的城市类型、连接数顺序统一扩圈。
    // 君主城已优先处理；其余已确定太守的城市均参与，不限于新任王佐。
    // expand_circle以本城已分配成员为起点，只纳入仍未分配的关系武将。
    for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
        if (!cities[city_index].new_governor) {
            continue;
        }
        const auto governor_index =
            pool_index_by_address.at(cities[city_index].new_governor);
        if (pool[governor_index].new_status == kRulerStatus) {
            continue;
        }
        expand_circle(city_index, {});
    }

    // 所有已确定太守的城市扩圈完后才计算容量。总容量严格等于点击确认时所选
    // 城市的人员池大小，不强制每城预留太守或军师。
    std::size_t allocated_slots = 0;
    for (auto& city : cities) {
        city.maximum_count = city.assigned.size();
        allocated_slots += city.maximum_count;
    }
    while (allocated_slots < pool.size()) {
        std::size_t best_city = 0;
        double best_need = -1.0;
        for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
            const double need = city_weight(cities[city_index]) /
                                static_cast<double>(cities[city_index].maximum_count + 1);
            if (need > best_need) {
                best_need = need;
                best_city = city_index;
            }
        }
        ++cities[best_city].maximum_count;
        ++allocated_slots;
    }

    const auto compatibility_score = allocation_affinity_score;
    const auto city_totals = [&](std::size_t city_index) {
        std::array<double, 4> totals{};
        for (const auto member : cities[city_index].assigned) {
            const auto effective = effective_officer_abilities(*pool[member].source);
            for (std::size_t x = 0; x < totals.size(); ++x) totals[x] += effective[x];
        }
        return totals;
    };
    const auto target_values = [&](CityType type) {
        const auto& target = type_config(type);
        return std::array<double, 4>{
            static_cast<double>(target.target_leadership),
            static_cast<double>(target.target_martial),
            static_cast<double>(target.target_intelligence),
            static_cast<double>(target.target_politics)};
    };
    const auto deficit_benefit = [&](std::size_t city_index,
                                     const std::array<double, 4>& values) {
        const auto& city = cities[city_index];
        return allocation_deficit_benefit(
            city.maximum_count, city_totals(city_index), target_values(city.type), values);
    };

    const auto officer_values = [&](std::size_t officer_index) {
        return effective_officer_abilities(*pool[officer_index].source);
    };
    const auto city_has_tactician = [&](std::size_t city_index) {
        const auto desired = desired_tactician_status(city_index);
        return std::any_of(
            cities[city_index].assigned.begin(),
            cities[city_index].assigned.end(),
            [&](std::size_t member) {
                return pool[member].new_status == desired;
            });
    };

    struct RelationGroup {
        std::vector<std::size_t> members;
        std::array<double, 4> attribute_totals{}; // 逐人转换后的有效能力总和。
        std::uint16_t stable_id{};
        int compatibility{};
        bool allocated{};
    };
    const auto relation_group_totals = [&](const std::vector<std::size_t>& members) {
        std::array<double, 4> totals{};
        for (const auto member : members) {
            const auto values = officer_values(member);
            for (std::size_t attribute = 0; attribute < totals.size(); ++attribute) {
                totals[attribute] += values[attribute];
            }
        }
        return totals;
    };
    // 第2步：按核心优先级依次起圈，沿有向边递归；不使用并查集。
    std::vector<std::size_t> circle_candidates;
    for (std::size_t index = 0; index < pool.size(); ++index) {
        if (pool[index].assigned_city < 0) {
            circle_candidates.push_back(index);
        }
    }
    const auto better_hard_core = [&](std::size_t left, std::size_t right) {
        return circle_core_before(*pool[left].source, *pool[right].source);
    };
    std::sort(circle_candidates.begin(), circle_candidates.end(), better_hard_core);
    auto hard_members = form_relation_circles(combined_adjacency, circle_candidates);
    std::vector<RelationGroup> hard_groups;
    for (auto& members : hard_members) {
        const auto core = *std::min_element(
            members.begin(), members.end(), [&](std::size_t left, std::size_t right) {
                return better_hard_core(left, right);
            });
        RelationGroup group;
        group.attribute_totals = relation_group_totals(members);
        group.stable_id = pool[core].source->id;
        group.compatibility = pool[core].source->compatibility;
        group.members = std::move(members);
        hard_groups.push_back(std::move(group));
    }
    std::stable_sort(
        hard_groups.begin(), hard_groups.end(), [](const RelationGroup& left,
                                                    const RelationGroup& right) {
            return left.stable_id < right.stable_id;
        });

    // 第4步：全局硬关系圈—城市匹配。空相性城市命中最高P时直接选中；
    // 否则只在有相性的90%候选中按A选择。整圈入城，不拆分。
    const auto allocate_hard_groups = [&](std::vector<RelationGroup>& groups) {
        struct CandidatePair {
            std::size_t group{};
            std::size_t city{};
            double priority{};
            int affinity{};
        };
        constexpr double kPriorityEpsilon = 1e-12;
        while (true) {
            std::vector<CandidatePair> pairs;
            double maximum_priority = 0.0;
            for (std::size_t group_index = 0; group_index < groups.size();
                 ++group_index) {
                const auto& group = groups[group_index];
                if (group.allocated) {
                    continue;
                }
                for (std::size_t city_index = 0; city_index < cities.size();
                     ++city_index) {
                    const auto& city = cities[city_index];
                    if (city.assigned.size() + group.members.size() >
                        city.maximum_count) {
                        continue;
                    }
                    const double priority =
                        deficit_benefit(city_index, group.attribute_totals) *
                        city_weight(city);
                    maximum_priority = std::max(maximum_priority, priority);
                    pairs.push_back(
                        {group_index,
                         city_index,
                         priority,
                         compatibility_score(group.compatibility,
                                             city.compatibility)});
                }
            }
            if (pairs.empty()) {
                break;
            }

            const CandidatePair* best = nullptr;
            for (const auto& pair : pairs) {
                if (!cities[pair.city].compatibility &&
                    std::abs(pair.priority - maximum_priority) <=
                        kPriorityEpsilon) {
                    best = &pair;
                    break;
                }
            }
            if (!best) {
                const double threshold = maximum_priority > kPriorityEpsilon
                                             ? maximum_priority * 0.9
                                             : 0.0;
                for (const auto& pair : pairs) {
                    if (!cities[pair.city].compatibility ||
                        pair.priority + kPriorityEpsilon < threshold) {
                        continue;
                    }
                    if (!best || pair.affinity > best->affinity) {
                        best = &pair;
                    }
                }
            }
            if (!best) {
                return OperationResult{
                    false, "关系圈与城市组合没有可用的相性候选。"};
            }

            auto& group = groups[best->group];
            for (const auto member : group.members) {
                if (pool[member].assigned_city >= 0 ||
                    !assign_to_city(member, best->city)) {
                    return OperationResult{
                        false, "关系圈分配状态冲突，未写入任何数据。"};
                }
            }
            if (!cities[best->city].compatibility) {
                cities[best->city].compatibility = group.compatibility;
            }
            group.allocated = true;
        }

        if (std::any_of(groups.begin(), groups.end(), [](const RelationGroup& group) {
                return !group.allocated;
            })) {
            return OperationResult{
                false, "没有城市能在最大武将数内完整容纳剩余硬关系圈。"};
        }
        return OperationResult{true, {}};
    };

    const auto group_result = allocate_hard_groups(hard_groups);
    if (!group_result.ok) {
        return group_result;
    }

    const auto appoint_tactician = [&](std::size_t officer_index,
                                       std::size_t city_index) {
        if (is_governor[officer_index] || pool[officer_index].immovable ||
            (pool[officer_index].assigned_city < 0 &&
             cities[city_index].assigned.size() >= cities[city_index].maximum_count) ||
            !assign_to_city(officer_index, city_index)) {
            return false;
        }
        pool[officer_index].new_status = desired_tactician_status(city_index);
        return true;
    };

    // 第5步：统一计算本城现有人和未分配者的合法候选边，匹配期间不任命、
    // 不改变城市相性和关系伙伴范围。先最大化任命城市数，再最大化
    // 80%能力+20%相性+同城直接关系加分总和。
    std::vector<GovernorCandidate> governor_candidates;
    for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
        const auto& city = cities[city_index];
        if (city.new_governor) {
            continue;
        }
        const auto find_city_partner = [&](std::uint16_t id) -> const Officer* {
            const auto found = pool_index_by_id.find(id);
            if (found == pool_index_by_id.end() ||
                pool[found->second].assigned_city != static_cast<int>(city_index)) {
                return nullptr;
            }
            return pool[found->second].source;
        };
        for (std::size_t index = 0; index < pool.size(); ++index) {
            const bool already_here =
                pool[index].assigned_city == static_cast<int>(city_index);
            const bool unassigned = pool[index].assigned_city < 0;
            if ((!already_here && !unassigned) || is_governor[index] ||
                pool[index].immovable ||
                !governor_candidate_allowed(*pool[index].source, city.type) ||
                (unassigned && city.assigned.size() >= city.maximum_count)) {
                continue;
            }
            const int affinity = compatibility_score(
                pool[index].source->compatibility, city.compatibility);
            const int relation_bonus = governor_relation_bonus_x12500(
                *pool[index].source, city.type, find_city_partner);
            governor_candidates.push_back(
                {index, city_index,
                 governor_matching_score(
                     governor_score(*pool[index].source, city.type), affinity,
                     relation_bonus)});
        }
    }
    const auto governor_matches =
        match_governors(pool.size(), cities.size(), governor_candidates);
    for (const auto& match : governor_matches) {
        if (!set_governor(match.officer, match.city, kGovernorStatus)) {
            return {false, "太守匹配结果无法应用，未写入任何数据。"};
        }
    }

    // 第6步：先任命政治军师，再匹配战时人选。试算复用同一份容量和落城状态。
    std::vector<const Officer*> tactician_sources;
    std::vector<TacticianAllocationOfficer> tactician_officers;
    for (std::size_t index = 0; index < pool.size(); ++index) {
        tactician_sources.push_back(pool[index].source);
        tactician_officers.push_back(
            {pool[index].assigned_city, is_governor[index], pool[index].immovable});
    }
    std::vector<TacticianAllocationCity> tactician_cities(cities.size());
    for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
        const auto& city = cities[city_index];
        auto& target = tactician_cities[city_index];
        if (city.new_governor) {
            target.governor = pool_index_by_address.at(city.new_governor);
        }
        for (const auto member : city.assigned) {
            if (pool[member].new_status == desired_tactician_status(city_index)) {
                target.daily = member;
                break;
            }
        }
        target.count = city.assigned.size();
        target.capacity = city.maximum_count;
        target.weight = city.type == CityType::Frontline ? 3
                      : city.type == CityType::NearFrontline ? 2 : 1;
        if (city.type == CityType::Rear) {
            target.rear_leadership_limit = type_config(city.type).target_leadership;
        }
    }
    const auto tactician_plan = plan_tactician_allocation(
        tactician_sources, tactician_officers, tactician_cities,
        elite_strategist_score_excluding,
        [&](const Officer& candidate, const Officer& partner) {
            return tactician_affinity_score(
                candidate, &partner,
                compatibility_score(candidate.compatibility, partner.compatibility));
        });
    for (const auto& match : tactician_plan.political) {
        if (!appoint_tactician(match.officer, match.city)) {
            return {false, "政治军师匹配结果无法应用，未写入任何数据。"};
        }
    }
    std::unordered_map<std::uint16_t, WartimeTacticianSelection> planned_wartime;
    for (const auto& match : tactician_plan.wartime) {
        // 已有军师时只安排驻城；无军师才兼任。现任军师本人也可兼战时人选。
        const bool applied = city_has_tactician(match.city)
                                 ? assign_to_city(match.officer, match.city)
                                 : appoint_tactician(match.officer, match.city);
        if (!applied) {
            return {false, "战时军师匹配结果无法应用，未写入任何数据。"};
        }
        const auto& city = cities[match.city];
        std::uint16_t daily_id = 0;
        for (const auto member : city.assigned) {
            if (pool[member].new_status == desired_tactician_status(match.city)) {
                daily_id = pool[member].source->id;
                break;
            }
        }
        planned_wartime.emplace(city.source->id, WartimeTacticianSelection{
            pool[match.officer].source->id,
            pool[pool_index_by_address.at(city.new_governor)].source->id,
            daily_id, city.source->address, player_force});
    }

    // 第7步：所有剩余武将逐人竞争，不再区分历史圈/散将，也不预留历史名额。
    // 太守、日常军师及战时人选均已确定；历史归队只看本轮计划已入城者。
    std::vector<CityHistoricalPresence> city_history(cities.size());
    for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
        for (const auto member : cities[city_index].assigned) {
            city_history[city_index].add(pool[member].source->id);
        }
    }
    while (std::any_of(pool.begin(), pool.end(), [](const PlannedOfficer& officer) {
        return officer.assigned_city < 0;
    })) {
        std::vector<IndividualAllocationCandidate> pairs;
        for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
            const auto& city = cities[city_index];
            if (city.maximum_count == 0 ||
                city.assigned.size() >= city.maximum_count) {
                continue;
            }
            // 本轮城市总和不变，只算一次；下一人加入后重新计算。
            const auto totals = city_totals(city_index);
            const auto targets = target_values(city.type);
            const auto weight = city_weight(city);
            for (std::size_t officer_index = 0; officer_index < pool.size(); ++officer_index) {
                if (pool[officer_index].assigned_city >= 0) {
                    continue;
                }
                const auto& officer = *pool[officer_index].source;
                const double priority = allocation_deficit_benefit(
                    city.maximum_count, totals, targets, officer_values(officer_index)) * weight;
                pairs.push_back(
                    {officer_index, city_index, priority,
                     compatibility_score(officer.compatibility, city.compatibility),
                     city_history[city_index].score(officer.id)});
            }
        }
        const auto best = select_officer_city(pairs);
        if (!best) {
            break;
        }
        if (!assign_to_city(best->officer, best->city)) {
            return {false, "单个武将分配状态冲突，未写入任何数据。"};
        }
        city_history[best->city].add(pool[best->officer].source->id);
    }

    // 写入前验证一人一城和容量；人员不足时允许空城或没有军师。
    std::size_t planned_total = 0;
    std::size_t largest_planned_city = 0;
    std::size_t largest_hard_limit = 0;
    std::size_t political_tactician_cities = 0;
    for (std::size_t city_index = 0; city_index < cities.size(); ++city_index) {
        const auto& city = cities[city_index];
        if (city.assigned.size() > city.maximum_count) {
            return {false, "最终城市人员或太守计划未通过安全校验。"};
        }
        if (city.new_governor) {
            const auto governor_found =
                pool_index_by_address.find(city.new_governor);
            if (governor_found == pool_index_by_address.end() ||
                pool[governor_found->second].assigned_city !=
                    static_cast<int>(city_index)) {
                return {false, "最终太守不在目标城市，未写入任何数据。"};
            }
            const auto& governor = pool[governor_found->second];
            if (!governor.immovable && !governor_candidate_allowed(*governor.source, city.type)) {
                return {false, "新任太守统武超限（支援须均<90，后方须均<85），未写入任何数据。"};
            }
        }
        planned_total += city.assigned.size();
        largest_planned_city =
            std::max(largest_planned_city, city.assigned.size());
        largest_hard_limit =
            std::max(largest_hard_limit, city.maximum_count);
        for (const auto member : city.assigned) {
            if (is_tactician(member) &&
                pool[member].source->political_tactician_score > 0) {
                ++political_tactician_cities;
                break;
            }
        }
    }
    if (planned_total != pool.size() ||
        std::any_of(pool.begin(), pool.end(), [](const PlannedOfficer& officer) {
            return officer.assigned_city < 0;
        })) {
        return {false, "最终人员分配不完整，未写入任何数据。"};
    }
    if (redistribute_resources) {
        std::uint64_t total_gold = 0;
        std::uint64_t total_supplies = 0;
        for (const auto& city : cities) {
            total_gold += city.source->gold;
            total_supplies += city.source->supplies;
        }

        std::vector<TroopAllocationCity> troop_cities;
        std::vector<std::uint64_t> gold_floors;
        std::vector<double> gold_weights;
        for (const auto& city : cities) {
            switch (city.type) {
                case CityType::Frontline:
                    troop_cities.push_back({city.source->troops, 15'000,
                        240.0 + static_cast<double>(city.importance) * 25.0,
                        city.source->bandit_troops});
                    gold_floors.push_back(30'000);
                    gold_weights.push_back(
                        150.0 + static_cast<double>(city.importance) * 10.0);
                    break;
                case CityType::NearFrontline:
                    troop_cities.push_back({city.source->troops, 9'000,
                        150.0 + static_cast<double>(city.importance) * 15.0,
                        city.source->bandit_troops});
                    gold_floors.push_back(20'000);
                    gold_weights.push_back(
                        120.0 + static_cast<double>(city.importance) * 8.0);
                    break;
                case CityType::Rear:
                    troop_cities.push_back({city.source->troops, 0, 0.0,
                                           city.source->bandit_troops});
                    gold_floors.push_back(15'000);
                    gold_weights.push_back(
                        100.0 + static_cast<double>(city.importance) * 5.0);
                    break;
            }
        }

        const auto troops = allocate_city_troops(troop_cities);
        const auto gold =
            allocate_resource(total_gold, gold_floors, gold_weights);
        std::vector<std::uint64_t> supply_floors;
        std::vector<double> supply_weights;
        for (std::size_t index = 0; index < cities.size(); ++index) {
            const std::uint64_t base_floor =
                cities[index].type == CityType::Frontline
                    ? 80'000
                : cities[index].type == CityType::NearFrontline
                    ? 50'000
                    : 30'000;
            supply_floors.push_back(
                std::max<std::uint64_t>(base_floor, troops[index] * 2));
            supply_weights.push_back(
                static_cast<double>(troops[index]) * 3.0 +
                (cities[index].type == CityType::Frontline
                     ? 100'000.0
                 : cities[index].type == CityType::NearFrontline
                     ? 70'000.0
                     : 50'000.0));
        }
        const auto supplies =
            allocate_resource(total_supplies, supply_floors, supply_weights);
        for (std::size_t index = 0; index < cities.size(); ++index) {
            if (gold[index] > std::numeric_limits<std::uint32_t>::max() ||
                supplies[index] > std::numeric_limits<std::uint32_t>::max() ||
                troops[index] > std::numeric_limits<std::uint32_t>::max()) {
                return {false, "城市资源总量超过可安全写入范围。"};
            }
            cities[index].new_gold =
                static_cast<std::uint32_t>(gold[index]);
            cities[index].new_supplies =
                static_cast<std::uint32_t>(supplies[index]);
            cities[index].new_troops =
                static_cast<std::uint32_t>(troops[index]);
        }
    }

    struct OfficerSnapshot {
        std::uint16_t id{};
        std::uintptr_t address{};
        std::uintptr_t old_status{};
        std::uintptr_t old_city{};
        std::uintptr_t new_status{};
        std::uintptr_t new_city{};
    };
    struct CitySnapshot {
        std::uint16_t id{};
        std::uintptr_t address{};
        std::uintptr_t old_governor{};
        std::uintptr_t new_governor{};
        std::uint32_t old_gold{};
        std::uint32_t old_supplies{};
        std::uint32_t old_troops{};
        std::uint32_t new_gold{};
        std::uint32_t new_supplies{};
        std::uint32_t new_troops{};
        std::uintptr_t old_bandit_leader{};
        std::uint32_t old_bandit_troops{};
    };

    std::vector<OfficerSnapshot> officer_snapshots;
    officer_snapshots.reserve(pool.size());
    for (const auto& planned : pool) {
        const auto new_status = status_object(planned.new_status);
        if (!new_status || planned.assigned_city < 0) {
            return {false, "无法定位计划所需的身份对象，未写入任何数据。"};
        }
        officer_snapshots.push_back(
            {planned.source->id,
             planned.source->address,
             planned.source->status_address,
             planned.source->city_address,
             *new_status,
             cities[static_cast<std::size_t>(planned.assigned_city)]
                 .source->address});
    }

    std::vector<CitySnapshot> city_snapshots;
    city_snapshots.reserve(cities.size());
    for (const auto& city : cities) {
        city_snapshots.push_back(
            {city.source->id,
             city.source->address,
             city.source->governor_address,
             city.new_governor,
             city.source->gold,
             city.source->supplies,
             city.source->troops,
             city.new_gold,
             city.new_supplies,
             city.new_troops,
             city.source->bandit_leader_address,
             city.source->bandit_troops});
    }

    // 计划阶段到真正写入之间，游戏可能刚好任免、运输或读档。逐字段比较旧快照
    // 可阻止把基于旧局面的方案写入新局面。
    for (const auto& snapshot : officer_snapshots) {
        std::uint16_t live_id{};
        std::uintptr_t live_status{};
        std::uintptr_t live_city{};
        if (!read(snapshot.address + kOfficerIdOffset, live_id) ||
            live_id != snapshot.id ||
            !read(snapshot.address + kOfficerStatusOffset, live_status) ||
            live_status != snapshot.old_status ||
            !read(snapshot.address + kOfficerCityOffset, live_city) ||
            live_city != snapshot.old_city) {
            return {false, "武将任职在确认前已经变化，请刷新后重新选择。"};
        }
    }
    for (const auto& snapshot : city_snapshots) {
        std::uint16_t live_id{};
        std::uintptr_t live_governor{};
        std::uint32_t live_gold{};
        std::uint32_t live_supplies{};
        std::uint32_t live_troops{};
        std::uintptr_t live_bandit_leader{};
        std::uint32_t live_bandit_troops{};
        if (!read(snapshot.address + kCityIdOffset, live_id) ||
            live_id != snapshot.id ||
            !read(snapshot.address + kCityGovernorOffset, live_governor) ||
            live_governor != snapshot.old_governor ||
            !read(snapshot.address + kCityGoldOffset, live_gold) ||
            live_gold != snapshot.old_gold ||
            !read(snapshot.address + kCitySuppliesOffset, live_supplies) ||
            live_supplies != snapshot.old_supplies ||
            !read(snapshot.address + kCityTroopsOffset, live_troops) ||
            live_troops != snapshot.old_troops) {
            return {false, "城市任职或资源在确认前已经变化，请刷新后重新选择。"};
        }
        // 贼兵的有无也决定人员分配类型，即使本轮不分配资源也要核对。
        if (!read(snapshot.address + kCityBanditTroopsOffset, live_bandit_troops) ||
            (live_bandit_troops > 0) != (snapshot.old_bandit_troops > 0) ||
            (redistribute_resources &&
             (live_bandit_troops != snapshot.old_bandit_troops ||
              !read(snapshot.address + kCityBanditLeaderOffset, live_bandit_leader) ||
              live_bandit_leader != snapshot.old_bandit_leader))) {
            return {false, "城市剿匪对象或贼兵在确认前已经变化，请刷新后重试。"};
        }
    }

    // 宝珠解锁/君主移动及同盟期限均可改变容量和前线资源权重，写入前再确认。
    std::vector<CityClassification> confirmed_types;
    const auto confirmed_classification =
        classify_city_types(all_cities, player_force, confirmed_types);
    if (!confirmed_classification.ok) return confirmed_classification;
    for (const auto& city : cities) {
        if (confirmed_types[city.source->id].type != city.type) {
            return {false, "城市前线分类在确认前已经变化，请刷新后重试。"};
        }
    }

    const auto restore = [&]() {
        bool restored = true;
        for (const auto& snapshot : city_snapshots) {
            restored =
                write(snapshot.address + kCityGovernorOffset,
                      snapshot.old_governor) &&
                restored;
            restored =
                write(snapshot.address + kCityGoldOffset, snapshot.old_gold) &&
                restored;
            restored =
                write(snapshot.address + kCitySuppliesOffset,
                      snapshot.old_supplies) &&
                restored;
            restored =
                write(snapshot.address + kCityTroopsOffset,
                      snapshot.old_troops) &&
                restored;
        }
        for (const auto& snapshot : officer_snapshots) {
            restored =
                write(snapshot.address + kOfficerCityOffset,
                      snapshot.old_city) &&
                restored;
            restored =
                write(snapshot.address + kOfficerStatusOffset,
                      snapshot.old_status) &&
                restored;
        }
        return restored;
    };

    bool wrote = true;
    for (const auto& snapshot : officer_snapshots) {
        wrote =
            write(snapshot.address + kOfficerCityOffset, snapshot.new_city) &&
            wrote;
        wrote =
            write(snapshot.address + kOfficerStatusOffset,
                  snapshot.new_status) &&
            wrote;
    }
    for (const auto& snapshot : city_snapshots) {
        wrote =
            write(snapshot.address + kCityGovernorOffset,
                  snapshot.new_governor) &&
            wrote;
        wrote =
            write(snapshot.address + kCityGoldOffset, snapshot.new_gold) &&
            wrote;
        wrote =
            write(snapshot.address + kCitySuppliesOffset,
                  snapshot.new_supplies) &&
            wrote;
        wrote =
            write(snapshot.address + kCityTroopsOffset,
                  snapshot.new_troops) &&
            wrote;
    }
    if (!wrote) {
        const bool restored = restore();
        return {
            false,
            restored ? "写入城市管理方案失败，原数据已恢复。"
                     : "写入城市管理方案失败，且原数据未能完全恢复。"};
    }

    bool verified = true;
    for (const auto& snapshot : officer_snapshots) {
        std::uintptr_t status{};
        std::uintptr_t city{};
        verified =
            read(snapshot.address + kOfficerStatusOffset, status) &&
            status == snapshot.new_status &&
            read(snapshot.address + kOfficerCityOffset, city) &&
            city == snapshot.new_city && verified;
    }
    for (const auto& snapshot : city_snapshots) {
        std::uintptr_t governor{};
        std::uint32_t gold{};
        std::uint32_t supplies{};
        std::uint32_t troops{};
        verified =
            read(snapshot.address + kCityGovernorOffset, governor) &&
            governor == snapshot.new_governor &&
            read(snapshot.address + kCityGoldOffset, gold) &&
            gold == snapshot.new_gold &&
            read(snapshot.address + kCitySuppliesOffset, supplies) &&
            supplies == snapshot.new_supplies &&
            read(snapshot.address + kCityTroopsOffset, troops) &&
            troops == snapshot.new_troops && verified;
    }
    if (!verified) {
        const bool restored = restore();
        refresh_officers();
        return {
            false,
            restored ? "城市管理方案读回校验失败，原数据已恢复。"
                     : "城市管理方案读回校验失败，且原数据未能完全恢复。"};
    }

    refreshed = refresh_officers();
    if (!refreshed.ok) {
        const bool restored = restore();
        refresh_officers();
        return {
            false,
            restored ? refreshed.message + " 原数据已恢复。"
                     : refreshed.message + " 原数据未能完全恢复。"};
    }

    // 只在整个写入事务成功且刷新完成后发布推荐；不保存任何旧Officer指针。
    for (const auto city_id : city_ids) wartime_tacticians_.erase(city_id);
    for (const auto& [city_id, selection] : planned_wartime) {
        wartime_tacticians_[city_id] = selection;
    }

    std::size_t moved = 0;
    std::size_t reassigned = 0;
    for (const auto& snapshot : officer_snapshots) {
        moved += snapshot.old_city != snapshot.new_city ? 1 : 0;
        reassigned += snapshot.old_status != snapshot.new_status ? 1 : 0;
    }
    const auto near_frontline_count = static_cast<std::size_t>(std::count_if(
        cities.begin(), cities.end(), [](const PlannedCity& city) {
            return city.type == CityType::NearFrontline;
        }));
    std::ostringstream message;
    message << "已智能管理 " << cities.size() << " 座城市（前线 "
            << frontline_count << "、支援 " << near_frontline_count
            << "）：调动 " << moved << " 人，调整任职 " << reassigned
            << " 人；王佐任军师 " << political_tactician_cities
            << " 城，战时军师已安排 " << planned_wartime.size()
            << " 城；单城实际最多 " << largest_planned_city
            << " 人（硬上限最高 " << largest_hard_limit << "）";
    if (redistribute_resources) {
        message << "；金、兵粮、士兵已守恒重分配";
        const auto bandit_city_count = std::count_if(
            cities.begin(), cities.end(), [](const PlannedCity& city) {
                return city.source->bandit_troops > 0;
            });
        const auto bandit_shortage_count = std::count_if(
            cities.begin(), cities.end(), [](const PlannedCity& city) {
                return city.new_troops < city.source->bandit_troops;
            });
        if (bandit_city_count) {
            message << "，已优先为 " << bandit_city_count << " 城预留剿匪兵力";
            if (bandit_shortage_count) {
                message << "（总兵不足，" << bandit_shortage_count << " 城未足额）";
            }
        }
    }
    for (const auto& city : cities) {
        if ((city.type == CityType::Rear || city.type == CityType::NearFrontline) && !city.new_governor) {
            message << "；" << kCityNames[city.source->id]
                    << "未匹配到合格太守，保持空缺（"
                    << (city.type == CityType::Rear ? "后方要求统率、武力均<85" : "支援要求统率、武力均<90")
                    << "）";
        }
    }
    message << "。";
    return {true, message.str()};
}

OperationResult GameMemory::scan_dynamic_relations(
    std::vector<DynamicRelation>& output) const {
    // 动态关系表是固定容量的“对象指针数组”。空槽可以跳过；非空对象还要
    // 校验 vtable，确认它确实是预期关系类，而不是碰巧看起来像地址的数据。
    output.clear();
    std::array<std::uintptr_t, kDynamicRelationCapacity> pointers{};
    if (!read_bytes(
            manager_ + kDynamicRelationArrayOffset,
            pointers.data(),
            sizeof(pointers))) {
        return {false, win32_error("读取动态关系表")};
    }
    std::array<std::uint8_t, kDynamicRelationSize> data{};
    const auto expected_vtable = module_.base + kDynamicRelationVtableRva;
    for (std::size_t slot = 0; slot < pointers.size(); ++slot) {
        const auto record = pointers[slot];
        if (!record || !read_bytes(record, data.data(), data.size())) {
            continue;
        }
        if (load_u64(data.data(), 0) != expected_vtable) {
            continue;
        }
        const std::uint8_t type = data[8];
        if (type == 0) {
            continue;
        }
        DynamicRelation relation;
        relation.slot = slot;
        relation.record = record;
        relation.type = type;
        relation.left = static_cast<std::uintptr_t>(load_u64(data.data(), 0x10));
        relation.right = static_cast<std::uintptr_t>(load_u64(data.data(), 0x18));
        relation.oath_leader = type == 1
                                     ? static_cast<std::uintptr_t>(load_u64(data.data(), 0x28))
                                     : 0;
        relation.same_force = data[0x38];
        if (relation.left && relation.right) {
            output.push_back(relation);
        }
    }
    return {true, "动态关系表读取完成。"};
}

OperationResult GameMemory::read_oath_groups(
    std::vector<OathGroup>& output) const {
    // 游戏把一个4人金兰组保存成“任意两人之间都有一条关系”的多条边，
    // 并没有直接提供 {A,B,C,D} 这种数组。因此这里先建无向图 adjacency，
    // 再用广度优先搜索（BFS）寻找连通分量；每个连通分量就是一个金兰组。
    output.clear();
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }

    std::vector<DynamicRelation> relations;
    auto scanned = scan_dynamic_relations(relations);
    if (!scanned.ok) {
        return scanned;
    }

    std::unordered_map<std::uintptr_t, std::uint16_t> id_by_address;
    id_by_address.reserve(officers_.size());
    for (const auto& officer : officers_) {
        id_by_address.emplace(officer.address, officer.id);
    }

    std::unordered_map<std::uintptr_t, std::vector<std::uintptr_t>> adjacency;
    for (const auto& relation : relations) {
        if (relation.type != 1 || relation.left == relation.right ||
            !id_by_address.contains(relation.left) ||
            !id_by_address.contains(relation.right)) {
            continue;
        }
        adjacency[relation.left].push_back(relation.right);
        adjacency[relation.right].push_back(relation.left);
    }

    // visited 防止同一个武将被重复加入。queue 保存“已经发现、但邻居还没看”的
    // 地址，是标准 BFS 写法；不要求读者先掌握图论，只需把它想成沿朋友链扩散。
    std::unordered_set<std::uintptr_t> visited;
    for (const auto& officer : officers_) {
        if (!adjacency.contains(officer.address) ||
            !visited.insert(officer.address).second) {
            continue;
        }
        OathGroup group;
        std::queue<std::uintptr_t> pending;
        pending.push(officer.address);
        while (!pending.empty()) {
            const auto address = pending.front();
            pending.pop();
            group.member_ids.push_back(id_by_address.at(address));
            for (const auto neighbor : adjacency[address]) {
                if (visited.insert(neighbor).second) {
                    pending.push(neighbor);
                }
            }
        }
        if (group.member_ids.size() >= 2) {
            std::sort(group.member_ids.begin(), group.member_ids.end());
            output.push_back(std::move(group));
        }
    }

    std::sort(output.begin(), output.end(), [](const OathGroup& left, const OathGroup& right) {
        return left.member_ids.front() < right.member_ids.front();
    });
    std::ostringstream message;
    message << "读取到 " << output.size() << " 组当前有效金兰。";
    return {true, message.str()};
}

OperationResult GameMemory::read_spouse_groups(std::vector<SpouseGroup>& output) const {
    output.clear();
    if (!attached()) return {false, "尚未连接游戏。"};
    std::vector<DynamicRelation> relations;
    auto result = scan_dynamic_relations(relations);
    if (!result.ok) return result;
    std::unordered_map<std::uintptr_t, std::uint16_t> ids;
    for (const auto& officer : officers_) ids.emplace(officer.address, officer.id);
    std::vector<AffinityPair> pairs;
    for (const auto& relation : relations) {
        if (relation.type == 2 && ids.contains(relation.left) && ids.contains(relation.right)) {
            pairs.push_back({ids.at(relation.left), ids.at(relation.right)});
        }
    }
    output = form_spouse_groups(pairs);
    return {true, "已读取当前有效配偶组。"};
}

OperationResult GameMemory::read_spouse_candidates(
    std::uint16_t primary_id, std::vector<std::uint16_t>& output,
    std::size_t& available_slots) const {
    output.clear();
    available_slots = 0;
    if (!attached()) return {false, "尚未连接游戏。"};
    const auto* primary = find_officer(primary_id);
    if (!primary || spouse_limit(*primary) == 0) {
        return {false, "主武将或性别数据已失效，请刷新后重试。"};
    }
    std::vector<DynamicRelation> relations;
    auto result = scan_dynamic_relations(relations);
    if (!result.ok) return result;
    std::unordered_map<std::uintptr_t, std::unordered_set<std::uintptr_t>> spouses;
    std::unordered_set<std::uintptr_t> occupied_pairs;
    for (const auto& relation : relations) {
        if (relation.type == 2) {
            spouses[relation.left].insert(relation.right);
            spouses[relation.right].insert(relation.left);
        }
        if (relation.left == primary->address) occupied_pairs.insert(relation.right);
        if (relation.right == primary->address) occupied_pairs.insert(relation.left);
    }
    const auto count = spouses[primary->address].size();
    if (count >= spouse_limit(*primary)) return {true, "主武将的配偶名额已满。"};
    available_slots = spouse_limit(*primary) - count;
    for (const auto& candidate : officers_) {
        if (spouse_pair_allowed(*primary, candidate, count, spouses[candidate.address].size(),
                                occupied_pairs.contains(candidate.address))) {
            output.push_back(candidate.id);
        }
    }
    return {true, "已排除配偶名额已满、已有特殊关系及直接近亲等冲突候选。"};
}

OperationResult GameMemory::set_spouses(
    std::uint16_t primary_id, const std::unordered_set<std::uint16_t>& ids) {
    if (ids.empty() || ids.size() > 3 || ids.contains(primary_id)) {
        return {false, "请先选择主武将，再选择1～3名配偶武将。"};
    }
    // 保存时重新获取真实快照，不能用弹窗打开时的名额及对象地址直接写入。
    auto result = refresh_officers();
    if (!result.ok) return result;
    std::vector<std::uint16_t> eligible;
    std::size_t slots{};
    result = read_spouse_candidates(primary_id, eligible, slots);
    if (!result.ok) return result;
    if (ids.size() > slots || std::any_of(ids.begin(), ids.end(), [&](auto id) {
            return std::find(eligible.begin(), eligible.end(), id) == eligible.end();
        })) {
        return {false, "配偶名额或关系已变化，所选组合存在冲突；未写入，请重新选择。"};
    }
    const auto* primary = find_officer(primary_id);
    std::vector<const Officer*> candidates;
    for (const auto id : ids) candidates.push_back(find_officer(id));
    std::sort(candidates.begin(), candidates.end(), [](const auto* a, const auto* b) {
        return a->id < b->id;
    });
    // 已核对v1.1.0的AddRelation(type=2)：会设置两端+0x340及关系对象+0x30。
    // 不复用金兰的组主参数，不手工伪造配偶对象。
    constexpr std::array<std::uint8_t, 10> add_signature{
        0x48, 0x89, 0x5C, 0x24, 0x10, 0x44, 0x88, 0x4C, 0x24, 0x20};
    std::array<std::uint8_t, add_signature.size()> actual{};
    if (!read_bytes(module_.base + kAddRelationRva, actual.data(), actual.size()) ||
        actual != add_signature) {
        return {false, "游戏配偶创建函数校验失败，未写入。"};
    }
    const auto original_manager = manager_;
    auto involved = candidates;
    involved.push_back(primary);
    std::unordered_map<std::uintptr_t, std::uintptr_t> original_latest;
    for (const auto* officer : involved) {
        std::uintptr_t latest{};
        if (!read(officer->address + kLatestSpouseOffset, latest)) {
            return {false, "读取配偶缓存失败，未写入。"};
        }
        original_latest.emplace(officer->address, latest);
    }
    const auto session_valid = [&] {
        std::uintptr_t manager{};
        if (!attached() || !read(module_.base + kManagerGlobalRva, manager) ||
            manager != original_manager) return false;
        for (const auto* officer : involved) {
            std::uintptr_t address{};
            std::uint16_t id{};
            std::uint8_t sex{};
            if (!read(manager + kOfficerTableOffset + officer->id * 8, address) ||
                address != officer->address || !read(address + kOfficerIdOffset, id) ||
                id != officer->id || !read(address + kOfficerSexOffset, sex) ||
                sex != officer->sex) return false;
        }
        return true;
    };
    // 回滚只撤销本次新边，并恢复创建函数改过的配偶缓存；旧婚姻从不删除。
    const auto rollback = [&] {
        if (!session_valid()) return false;
        std::vector<DynamicRelation> current;
        if (!scan_dynamic_relations(current).ok) return false;
        bool restored = true;
        for (const auto& relation : current) {
            if (relation.type != 2 || std::none_of(candidates.begin(), candidates.end(),
                    [&](const auto* officer) {
                        return same_pair(relation.left, relation.right,
                                         primary->address, officer->address);
                    })) continue;
            std::string error;
            if (!remote_call(module_.base + kClearRelationIndexRva, manager_, relation.left,
                             relation.right, std::numeric_limits<std::uint64_t>::max(), {}, error)) {
                restored = false;
                continue;
            }
            if (!remote_call(module_.base + kResetDynamicRelationRva, relation.record,
                             0, 0, 0, {}, error)) {
                remote_call(module_.base + kClearRelationIndexRva, manager_, relation.left,
                            relation.right, relation.slot, {}, error);
                restored = false;
            }
        }
        for (const auto& [address, latest] : original_latest) {
            std::uintptr_t verified{};
            restored = write(address + kLatestSpouseOffset, latest) &&
                       read(address + kLatestSpouseOffset, verified) &&
                       verified == latest && restored;
        }
        if (!scan_dynamic_relations(current).ok) return false;
        for (const auto& relation : current) {
            for (const auto* officer : candidates) {
                if (relation.type == 2 && same_pair(relation.left, relation.right,
                        primary->address, officer->address)) restored = false;
            }
        }
        return restored;
    };
    const auto fail = [&](const std::string& reason) {
        return OperationResult{false, reason + (rollback()
            ? " 本次新增配偶已撤销，原关系已恢复。"
            : " 回滚未完全完成，请勿继续操作，检查游戏或重新载入存档。")};
    };
    for (const auto* officer : candidates) {
        if (!session_valid()) return fail("游戏数据在保存期间变化。");
        const bool same_force = primary->force_address &&
                                primary->force_address == officer->force_address;
        std::string error;
        const auto added = remote_call(module_.base + kAddRelationRva, manager_,
            primary->address, officer->address, 2, {same_force ? 1ULL : 0ULL, 0, 0, 0}, error);
        if (!added || (*added & 0xFF) == 0) {
            return fail(error.empty() ? "游戏拒绝创建配偶关系。" : error);
        }
    }
    if (!session_valid()) return fail("游戏数据在保存期间变化。");
    std::vector<DynamicRelation> verified;
    if (!scan_dynamic_relations(verified).ok) return fail("配偶关系回读失败。");
    for (const auto* officer : candidates) {
        const auto count = std::count_if(verified.begin(), verified.end(), [&](const auto& relation) {
            return relation.type == 2 && same_pair(relation.left, relation.right,
                                                  primary->address, officer->address);
        });
        std::uintptr_t latest{};
        if (count != 1 || !read(officer->address + kLatestSpouseOffset, latest) ||
            latest != primary->address) return fail("配偶关系回读校验失败。");
    }
    std::uintptr_t latest{};
    if (!read(primary->address + kLatestSpouseOffset, latest) ||
        latest != candidates.back()->address) return fail("主武将配偶缓存校验失败。");
    return {true, "已为" + primary->name + "添加配偶：" + join_names(candidates) + "。"};
}

OperationResult GameMemory::read_relation_circles(
    std::vector<RelationCircle>& output) const {
    std::unordered_set<std::uint16_t> included_ids;
    included_ids.reserve(officers_.size());
    for (const auto& officer : officers_) {
        included_ids.insert(officer.id);
    }
    return read_relation_circles(output, included_ids);
}

OperationResult GameMemory::read_relation_circles(
    std::vector<RelationCircle>& output,
    const std::unordered_set<std::uint16_t>& included_ids) const {
    output.clear();
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }

    // 方向用完整快照中预先计算的召唤邻居，实际成圈只允许当前筛选范围内的人。
    // 关系显示和关系值仍使用原来的双向关系快照。
    std::unordered_map<std::uint16_t, std::size_t> index_by_id;
    index_by_id.reserve(included_ids.size());
    for (std::size_t index = 0; index < officers_.size(); ++index) {
        if (included_ids.contains(officers_[index].id)) {
            index_by_id.emplace(officers_[index].id, index);
        }
    }
    CircleAdjacency adjacency(officers_.size());
    std::vector<std::size_t> circle_candidates;
    for (const auto& [id, index] : index_by_id) {
        (void)id;
        circle_candidates.push_back(index);
        for (const auto related_id : officers_[index].circle_summon_ids) {
            const auto related = index_by_id.find(related_id);
            if (related != index_by_id.end() && related->second != index) {
                adjacency[index].push_back(related->second);
            }
        }
    }
    std::sort(circle_candidates.begin(), circle_candidates.end(),
        [&](std::size_t left, std::size_t right) {
            return circle_core_before(officers_[left], officers_[right]);
        });
    const auto hard_members = form_relation_circles(adjacency, circle_candidates);
    std::unordered_set<std::uint16_t> consumed;
    consumed.reserve(officers_.size());

    const auto relation_detail = [](OfficerRelationType type) {
        struct Detail {
            int weight;
            int priority;
            RelationCircleMemberType circle_type;
        };
        switch (type) {
            case OfficerRelationType::Oath:
                return Detail{5, 5, RelationCircleMemberType::Oath};
            case OfficerRelationType::FatherChild:
                return Detail{3, 4, RelationCircleMemberType::FatherChild};
            case OfficerRelationType::MotherChild:
                return Detail{3, 4, RelationCircleMemberType::MotherChild};
            case OfficerRelationType::Spouse:
                return Detail{3, 3, RelationCircleMemberType::Spouse};
            case OfficerRelationType::Affinity:
                return Detail{3, 2, RelationCircleMemberType::Affinity};
        }
        return Detail{0, 0, RelationCircleMemberType::Teammate};
    };
    const auto five_stat_total = [&](std::uint16_t officer_id) {
        const Officer& officer = officers_[index_by_id.at(officer_id)];
        return static_cast<int>(officer.leadership) + officer.martial +
               officer.intelligence + officer.politics + officer.charisma;
    };
    const auto sort_members = [&](std::vector<RelationCircleMember>& members) {
        std::stable_sort(
            members.begin(), members.end(), [&](const RelationCircleMember& left,
                                                const RelationCircleMember& right) {
                if (left.relationship_value != right.relationship_value) {
                    return left.relationship_value > right.relationship_value;
                }
                const int left_total = five_stat_total(left.officer_id);
                const int right_total = five_stat_total(right.officer_id);
                return left_total != right_total ? left_total > right_total
                                                 : left.officer_id < right.officer_id;
            });
    };

    std::size_t hard_circle_count = 0;
    for (const auto& member_indexes : hard_members) {
        RelationCircle circle;
        circle.members.reserve(member_indexes.size());
        for (const auto member_index : member_indexes) {
            const Officer& officer = officers_[member_index];
            consumed.insert(officer.id);
            int relationship_value = 0;
            int best_priority = 0;
            RelationCircleMemberType best_type = RelationCircleMemberType::Teammate;
            for (const auto other_index : member_indexes) {
                if (member_index == other_index) {
                    continue;
                }
                const Officer& other = officers_[other_index];
                int pair_weight = 0;
                int pair_priority = 0;
                RelationCircleMemberType pair_type = RelationCircleMemberType::Teammate;
                for (const auto& relation : officer.relations) {
                    if (relation.related_id != other.id) {
                        continue;
                    }
                    const auto detail = relation_detail(relation.type);
                    if (detail.priority > pair_priority) {
                        pair_weight = detail.weight;
                        pair_priority = detail.priority;
                        pair_type = detail.circle_type;
                    }
                }
                // 同一对武将只取最强关系；没有硬关系时，同历史阵营才补一条战友边。
                if (pair_priority == 0 && officer.historical_faction != "—" &&
                    officer.historical_faction == other.historical_faction) {
                    pair_weight = 1;
                    pair_priority = 1;
                    pair_type = RelationCircleMemberType::Teammate;
                }
                relationship_value += pair_weight;
                if (pair_priority > best_priority) {
                    best_priority = pair_priority;
                    best_type = pair_type;
                }
            }
            circle.members.push_back({officer.id, best_type, relationship_value});
        }
        sort_members(circle.members);
        output.push_back(std::move(circle));
        ++hard_circle_count;
    }

    // 没有进入硬关系圈的剩余武将才按历史阵营分组。纯历史阵营圈只表达
    // “属于同一原始团队”，不随圈内人数累加，所以每个人固定为“战友 / 1”。
    std::unordered_set<std::uint16_t> grouped = consumed;
    std::unordered_map<std::string, std::vector<std::uint16_t>> historical_members;
    for (const auto& officer : officers_) {
        if (included_ids.contains(officer.id) && !consumed.contains(officer.id) &&
            officer.historical_faction != "—" &&
            !officer.historical_faction.empty()) {
            historical_members[officer.historical_faction].push_back(officer.id);
        }
    }
    std::size_t historical_circle_count = 0;
    for (auto& [faction, member_ids] : historical_members) {
        (void)faction;
        if (member_ids.size() < 2) {
            continue;
        }
        RelationCircle circle;
        circle.historical_only = true;
        circle.members.reserve(member_ids.size());
        for (const auto id : member_ids) {
            circle.members.push_back(
                {id, RelationCircleMemberType::Teammate, 1});
            grouped.insert(id);
        }
        sort_members(circle.members);
        output.push_back(std::move(circle));
        ++historical_circle_count;
    }

    // 两轮成圈后仍未归组的所有筛选结果统一放在一组。这里不要求至少2人，
    // 因为它还承担解释“筛选把原关系圈打散后，单独留下了谁”的作用。
    RelationCircle unassigned_circle;
    unassigned_circle.unassigned = true;
    for (const auto& officer : officers_) {
        if (included_ids.contains(officer.id) && !grouped.contains(officer.id)) {
            unassigned_circle.members.push_back(
                {officer.id, RelationCircleMemberType::Unassigned, 0});
        }
    }
    if (!unassigned_circle.members.empty()) {
        sort_members(unassigned_circle.members);
        output.push_back(std::move(unassigned_circle));
    }
    std::stable_sort(
        output.begin(), output.end(), [](const RelationCircle& left,
                                         const RelationCircle& right) {
            const auto kind_rank = [](const RelationCircle& circle) {
                return circle.unassigned ? 2 : circle.historical_only ? 1 : 0;
            };
            const int left_kind = kind_rank(left);
            const int right_kind = kind_rank(right);
            if (left_kind != right_kind) {
                return left_kind < right_kind;
            }
            if (left.members.size() != right.members.size()) {
                return left.members.size() > right.members.size();
            }
            return left.members.front().officer_id < right.members.front().officer_id;
        });

    std::ostringstream message;
    message << "读取到 " << hard_circle_count << " 个硬关系圈、"
            << historical_circle_count << " 个历史阵营圈、"
            << (output.empty() || !output.back().unassigned
                    ? 0
                    : output.back().members.size())
            << " 名无归属武将。";
    return {true, message.str()};
}

OperationResult GameMemory::remove_from_oath(
    const std::unordered_set<std::uint16_t>& ids) {
    // 删除金兰不是简单清一个“组号”：底层实际存的是两两关系。
    // 例如 {A,B,C,D} 共有6条边；若只移出 A，要删除 A-B/A-C/A-D，同时
    // 保留 B-C/B-D/C-D，并保证剩余三人的 leader 指针仍然指向有效成员。
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    if (ids.empty()) {
        return {false, "请先选择要移出金兰的武将。"};
    }

    std::unordered_set<std::uintptr_t> selected_addresses;
    selected_addresses.reserve(ids.size());
    for (const auto id : ids) {
        const Officer* officer = find_officer(id);
        if (!officer) {
            return {false, "选择中包含已失效的武将，请刷新金兰后重试。"};
        }
        selected_addresses.insert(officer->address);
    }

    std::vector<DynamicRelation> relations;
    auto scanned = scan_dynamic_relations(relations);
    if (!scanned.ok) {
        return scanned;
    }

    std::vector<DynamicRelation> removed;
    std::unordered_set<std::uintptr_t> affected_selected;
    for (const auto& relation : relations) {
        if (relation.type == 1 &&
            (selected_addresses.contains(relation.left) ||
             selected_addresses.contains(relation.right))) {
            removed.push_back(relation);
            if (selected_addresses.contains(relation.left)) {
                affected_selected.insert(relation.left);
            }
            if (selected_addresses.contains(relation.right)) {
                affected_selected.insert(relation.right);
            }
        }
    }
    if (removed.empty()) {
        return {false, "所选武将已不在任何金兰组中，请刷新后重试。"};
    }

    // 所选成员离开后，为受影响组的每个剩余片段重新选择有效 leader。
    // 正常金兰是完全图，但读档、旧版工具或异常存档可能留下不完整的边，因此
    // 仍按连通分量计算，而不武断地假设一定是完整2/3/4人组。
    std::unordered_map<std::uintptr_t, std::vector<std::uintptr_t>> survivor_graph;
    std::unordered_set<std::uintptr_t> affected_neighbors;
    for (const auto& relation : removed) {
        if (!selected_addresses.contains(relation.left)) {
            affected_neighbors.insert(relation.left);
        }
        if (!selected_addresses.contains(relation.right)) {
            affected_neighbors.insert(relation.right);
        }
    }
    for (const auto& relation : relations) {
        if (relation.type != 1 || selected_addresses.contains(relation.left) ||
            selected_addresses.contains(relation.right)) {
            continue;
        }
        survivor_graph[relation.left].push_back(relation.right);
        survivor_graph[relation.right].push_back(relation.left);
    }

    std::unordered_map<std::uintptr_t, std::uintptr_t> leader_by_member;
    std::unordered_set<std::uintptr_t> component_visited;
    for (const auto start : affected_neighbors) {
        if (!survivor_graph.contains(start) ||
            !component_visited.insert(start).second) {
            continue;
        }
        std::vector<std::uintptr_t> members;
        std::queue<std::uintptr_t> pending;
        pending.push(start);
        while (!pending.empty()) {
            const auto current = pending.front();
            pending.pop();
            members.push_back(current);
            for (const auto neighbor : survivor_graph[current]) {
                if (component_visited.insert(neighbor).second) {
                    pending.push(neighbor);
                }
            }
        }
        const auto leader = *std::min_element(members.begin(), members.end());
        for (const auto member : members) {
            leader_by_member[member] = leader;
        }
    }

    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> changed_leaders;
    for (const auto& relation : relations) {
        const auto found = leader_by_member.find(relation.left);
        if (relation.type != 1 || found == leader_by_member.end() ||
            !leader_by_member.contains(relation.right) ||
            relation.oath_leader == found->second) {
            continue;
        }
        changed_leaders.emplace_back(relation.record, relation.oath_leader);
    }

    // lambda 是一个就地定义的小函数。这里把“通知游戏从索引摘除某一对关系”
    // 包装起来，避免主流程反复写一长串 remote_call 参数。
    const auto set_pair_index = [&](const DynamicRelation& relation,
                                    std::uint64_t slot) {
        std::string error;
        return remote_call(
                   module_.base + kClearRelationIndexRva,
                   manager_,
                   relation.left,
                   relation.right,
                   slot,
                   {},
                   error)
            .has_value();
    };
    // 这是本操作的回滚函数：已经删了多少条，就调用游戏的创建函数补回多少条，
    // 同时恢复我们改过的 leader。任何一步失败都会调用它，避免只删半个组。
    const auto restore_relations = [&](std::size_t count) {
        bool restored = true;
        for (std::size_t index = 0; index < count; ++index) {
            const auto& relation = removed[index];
            std::string error;
            const auto result = remote_call(
                module_.base + kAddRelationRva,
                manager_,
                relation.left,
                relation.right,
                1,
                {relation.same_force, 0, relation.oath_leader, 0},
                error);
            restored = result && ((*result & 0xFF) != 0) && restored;
        }
        for (const auto& [record, leader] : changed_leaders) {
            restored = write(record + 0x28, leader) && restored;
        }
        return restored;
    };

    std::size_t reset_count = 0;
    for (const auto& relation : removed) {
        if (!set_pair_index(relation, std::numeric_limits<std::uint64_t>::max())) {
            const bool restored = restore_relations(reset_count);
            return {
                false,
                restored
                    ? "解除金兰失败，原金兰关系已恢复。"
                    : "解除金兰失败，且原金兰关系未能完全恢复。"};
        }
        std::string error;
        if (!remote_call(
                module_.base + kResetDynamicRelationRva,
                relation.record,
                0,
                0,
                0,
                {},
                error)) {
            set_pair_index(relation, relation.slot);
            const bool restored = restore_relations(reset_count);
            return {
                false,
                restored
                    ? "解除金兰失败，原金兰关系已恢复。"
                    : "解除金兰失败，且原金兰关系未能完全恢复。"};
        }
        ++reset_count;
    }

    for (const auto& relation : relations) {
        const auto found = leader_by_member.find(relation.left);
        if (relation.type == 1 && found != leader_by_member.end() &&
            leader_by_member.contains(relation.right) &&
            !write(relation.record + 0x28, found->second)) {
            const bool restored = restore_relations(reset_count);
            return {
                false,
                restored
                    ? "更新剩余金兰组失败，原金兰关系已恢复。"
                    : "更新剩余金兰组失败，且原金兰关系未能完全恢复。"};
        }
    }

    std::vector<DynamicRelation> verified;
    scanned = scan_dynamic_relations(verified);
    bool removed_cleanly = scanned.ok;
    for (const auto& relation : verified) {
        if (relation.type == 1 &&
            (selected_addresses.contains(relation.left) ||
             selected_addresses.contains(relation.right))) {
            removed_cleanly = false;
            break;
        }
    }
    if (!removed_cleanly) {
        const bool restored = restore_relations(reset_count);
        return {
            false,
            restored
                ? "解除后的关系校验失败，原金兰关系已恢复。"
                : "解除后的关系校验失败，且原金兰关系未能完全恢复。"};
    }

    std::ostringstream message;
    message << "已将 " << affected_selected.size() << " 名武将移出金兰，解除 "
            << removed.size() << " 组两两金兰关系；未选成员保持原组。";
    return {true, message.str()};
}

OperationResult GameMemory::read_affinity_groups(
    std::vector<AffinityGroup>& output) const {
    // 普通相生以游戏当前实际使用的运行时宿命表 type=2 为准。金兰/配偶虽然
    // 也有“相生效果”，但在动态关系表里已经表达，界面若再次把它们列为普通
    // 相生会显得重复，所以
    // 先把动态 type=1/2 的武将对放入 exempt 排除集合。
    output.clear();
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }

    std::vector<FixedRelation> fixed_source;
    auto source_scanned = scan_runtime_fixed_relations(fixed_source);
    if (!source_scanned.ok) {
        return source_scanned;
    }
    std::vector<DynamicRelation> dynamic;
    auto scanned = scan_dynamic_relations(dynamic);
    if (!scanned.ok) {
        return scanned;
    }

    std::unordered_set<std::uint64_t> exempt;
    for (const auto& relation : dynamic) {
        if (relation.type == 1 || relation.type == 2) {
            exempt.insert(pair_key(relation.left, relation.right));
        }
    }
    std::unordered_map<std::uintptr_t, std::uint16_t> id_by_address;
    id_by_address.reserve(officers_.size());
    for (const auto& officer : officers_) {
        id_by_address.emplace(officer.address, officer.id);
    }

    // set 自动去重且按ID排序。每条无方向关系同时记到 A→B 和 B→A，才能统计
    // “每个武将拥有多少相生”，并把相生数多的主武将排在前面。
    std::unordered_map<std::uint16_t, std::set<std::uint16_t>> related_by_id;
    std::size_t pair_count = 0;
    for (const auto& relation : fixed_source) {
        const auto left = id_by_address.find(relation.left);
        const auto right = id_by_address.find(relation.right);
        if (relation.type != 2 || left == id_by_address.end() ||
            right == id_by_address.end() || left->second == right->second ||
            exempt.contains(pair_key(relation.left, relation.right))) {
            continue;
        }
        const bool inserted = related_by_id[left->second].insert(right->second).second;
        related_by_id[right->second].insert(left->second);
        if (inserted) {
            ++pair_count;
        }
    }

    output.reserve(related_by_id.size());
    for (auto& [primary_id, related] : related_by_id) {
        AffinityGroup group;
        group.primary_id = primary_id;
        group.related_ids.assign(related.begin(), related.end());
        output.push_back(std::move(group));
    }
    std::sort(output.begin(), output.end(), [](const AffinityGroup& left,
                                                const AffinityGroup& right) {
        if (left.related_ids.size() != right.related_ids.size()) {
            return left.related_ids.size() > right.related_ids.size();
        }
        return left.primary_id < right.primary_id;
    });

    // 去重显示规则：若某人只有1个相生，而这一对已经在前面某个主武将分组
    // 出现，就省略他的单独分组；拥有2个及以上关系者仍保留，方便观察网络中心。
    const std::size_t involved_count = output.size();
    std::unordered_set<std::uint32_t> displayed_pairs;
    std::vector<AffinityGroup> deduplicated;
    deduplicated.reserve(output.size());
    for (auto& group : output) {
        const auto id_pair_key = [&](std::uint16_t related_id) {
            const auto left = std::min(group.primary_id, related_id);
            const auto right = std::max(group.primary_id, related_id);
            return (static_cast<std::uint32_t>(left) << 16) | right;
        };
        if (group.related_ids.size() == 1 &&
            displayed_pairs.contains(id_pair_key(group.related_ids.front()))) {
            continue;
        }
        for (const auto related_id : group.related_ids) {
            displayed_pairs.insert(id_pair_key(related_id));
        }
        deduplicated.push_back(std::move(group));
    }
    output = std::move(deduplicated);

    std::ostringstream message;
    message << "读取到 " << pair_count << " 组相生关系，涉及 "
            << involved_count << " 名当前有效武将；按去重规则显示 "
            << output.size() << " 个主武将分组。";
    return {true, message.str()};
}

OperationResult GameMemory::read_affinity_candidates(
    std::uint16_t primary_id,
    std::vector<std::uint16_t>& output,
    bool use_snapshot) const {
    output.clear();
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    const Officer* primary = find_officer(primary_id);
    if (!primary) {
        return {false, "主武将已经失效，请刷新相生列表后重试。"};
    }

    // 候选列表不只是排除“已有普通相生”，还排除金兰、配偶和仇敌。否则按钮
    // 看似可以点，真正写入时却会因为关系冲突被拒绝，用户体验会很困惑。
    std::unordered_set<std::uintptr_t> blocked;
    std::vector<DynamicRelation> dynamic;
    auto scanned = use_snapshot ? OperationResult{true, {}} : scan_dynamic_relations(dynamic);
    if (!scanned.ok) {
        return scanned;
    }
    for (const auto& relation : use_snapshot ? snapshot_dynamic_relations_ : dynamic) {
        if (relation.type < 1 || relation.type > 3) {
            continue;
        }
        if (relation.left == primary->address) {
            blocked.insert(relation.right);
        } else if (relation.right == primary->address) {
            blocked.insert(relation.left);
        }
    }

    std::vector<FixedRelation> fixed_source;
    auto source_scanned = use_snapshot ? OperationResult{true, {}}
                                      : scan_runtime_fixed_relations(fixed_source);
    if (!source_scanned.ok) {
        return source_scanned;
    }
    for (const auto& relation : use_snapshot ? snapshot_fixed_relations_ : fixed_source) {
        if (relation.type != 2) {
            continue;
        }
        if (relation.left == primary->address) {
            blocked.insert(relation.right);
        } else if (relation.right == primary->address) {
            blocked.insert(relation.left);
        }
    }

    output.reserve(officers_.size());
    for (const auto& officer : officers_) {
        if (officer.id != primary_id && !blocked.contains(officer.address)) {
            output.push_back(officer.id);
        }
    }
    std::ostringstream message;
    message << primary->name << "可选择 " << output.size()
            << " 名武将添加相生；已排除现有相生、金兰、配偶与仇敌。";
    return {true, message.str()};
}

bool GameMemory::relation_session_valid() const {
    std::uintptr_t current{};
    return attached() && read(module_.base + kManagerGlobalRva, current) && current == manager_;
}

std::optional<affinity_removal::Record> GameMemory::read_relation_record(std::uintptr_t object) const {
    std::array<std::uint64_t, 4> raw{};
    if (!relation_session_valid() || !object || !read_bytes(object, raw.data(), sizeof(raw)) ||
        raw[0] != module_.base + kFixedRelationVtableRva) return std::nullopt;
    return affinity_removal::Record{object, {raw[1], raw[2], raw[3]}};
}

std::optional<affinity_removal::Snapshot> GameMemory::read_relation_snapshot() const {
    using namespace affinity_removal;
    if (!relation_session_valid()) return std::nullopt;
    Snapshot snapshot;
    std::unordered_map<std::uintptr_t, std::uint16_t> ids;
    // 当前表完整校验；旧表仅作只读观察，绝不用于判断存在性、容量或重建。
    const auto read_table = [&](std::uintptr_t offset, std::size_t capacity,
                                std::vector<Record>& records, bool sorted) {
        std::vector<std::uintptr_t> pointers(capacity), verified(capacity);
        if (!read_bytes(manager_ + offset, pointers.data(), capacity * 8)) return false;
        bool empty_seen = false;
        std::pair<std::uint16_t, std::uint16_t> previous{};
        for (const auto object : pointers) {
            const auto record = read_relation_record(object);
            if (!record) return false;
            records.push_back(*record);
            if (!sorted) continue;
            if (record->type() == 0) { empty_seen = true; continue; }
            if (empty_seen) return false;
            std::pair<std::uint16_t, std::uint16_t> key;
            const auto lookup = [&](std::uintptr_t address, std::uint16_t& id) {
                if (const auto found = ids.find(address); found != ids.end()) {
                    id = found->second;
                    return true;
                }
                std::uintptr_t current{};
                // 死亡/未登场武将可能不在展示列表中，仍按原始指针表验证。
                if (!read(address + kOfficerIdOffset, id) || !id || id >= kOfficerCapacity ||
                    !read(manager_ + kOfficerTableOffset + id * 8, current) || current != address) return false;
                ids.emplace(address, id);
                return true;
            };
            if (!lookup(record->fields[0], key.first) || !lookup(record->fields[1], key.second) ||
                key.first >= key.second || key < previous) return false;
            previous = key;
        }
        return read_bytes(manager_ + offset, verified.data(), capacity * 8) && verified == pointers;
    };
    if (!read_table(kRuntimeRelationArrayOffset, kRuntimeRelationCapacity, snapshot.runtime, true) ||
        !read_table(kFixedRelationSourceArrayOffset, kFixedRelationSourceCapacity, snapshot.source, false) ||
        !canonicalize(snapshot) || !relation_session_valid()) return std::nullopt;
    return snapshot;
}

OperationResult GameMemory::apply_relation_plan(const affinity_removal::Plan& plan) const {
    using namespace affinity_removal;
    const auto signatures_valid = [&]() {
        std::array<std::uint8_t, kSortCurrentRelationsSignature.size()> sort{};
        std::array<std::uint8_t, kRefreshCurrentRelationQuerySignature.size()> query{};
        return read_bytes(module_.base + kSortCurrentRelationsRva, sort.data(), sort.size()) &&
               sort == kSortCurrentRelationsSignature &&
               read_bytes(module_.base + kRefreshCurrentRelationQueryRva, query.data(), query.size()) &&
               query == kRefreshCurrentRelationQuerySignature;
    };
    if (!relation_session_valid() || !signatures_valid() || plan.before.source != plan.after.source) {
        return {false, "游戏会话或当前关系整理函数校验失败，本次没有修改，请重新 Attach。"};
    }
    for (const auto& change : plan.changes) {
        if (!runtime_writable(plan.before, change.before.object)) {
            return {false, "关系对象与旧表共享，为避免改动旧表，本次没有修改。"};
        }
        for (const auto address : {change.after.fields[0], change.after.fields[1]}) {
            if (!address) continue;
            std::uint16_t id{};
            std::uintptr_t current{};
            if (!read(address + kOfficerIdOffset, id) || !id || id >= kOfficerCapacity ||
                !read(manager_ + kOfficerTableOffset + id * 8, current) || current != address) {
                return {false, "武将数据已变化，本次没有修改，请刷新后重试。"};
            }
        }
    }
    const auto write_record = [&](const Record& expected, const Record& replacement) {
        const auto actual = read_relation_record(expected.object);
        return actual && *actual == expected &&
               // 仅写双方指针、类型和标志，保留其余字节。
               write_bytes(expected.object + 0x08, replacement.fields.data(), 0x12);
    };
    const auto reindex = [&]() {
        if (!relation_session_valid() || !signatures_valid()) return false;
        std::string error;
        if (!remote_call(module_.base + kSortCurrentRelationsRva, manager_, 0, 0, 0, {}, error)) return false;
        return relation_session_valid() && remote_call(
            module_.base + kRefreshCurrentRelationQueryRva, manager_, 0, 0, 0, {}, error).has_value();
    };
    switch (execute(plan, [&]() { return read_relation_snapshot(); },
                    [&](auto object) { return read_relation_record(object); }, write_record, reindex)) {
        case Result::Stale:
            return {false, "相生关系在写入前发生变化，本次没有修改，请刷新后重试。"};
        case Result::RolledBack:
            return {false, "编辑相生或回读校验失败，原关系已恢复。"};
        case Result::RestoreFailed:
            return {false, "编辑相生失败，原关系未能完全恢复；请勿保存，重新载入存档后 Attach。"};
        case Result::Success:
            return {true, "当前关系已更新，其他关系及旧表已核对未变。"};
    }
    return {false, "关系事务状态异常。"};
}

OperationResult GameMemory::remove_affinities(
    const std::vector<AffinityPair>& pairs, bool preview_only) {
    if (!attached()) return {false, "尚未连接游戏。"};
    if (pairs.empty()) return {false, "请先选择要移除的相生关系。"};
    std::set<affinity_removal::Pair> requested;
    for (const auto& pair : pairs) {
        const auto* left = find_officer(pair.left_id);
        const auto* right = find_officer(pair.right_id);
        if (!left || !right || left == right) {
            return {false, "选择中包含已失效的相生关系，请刷新相生后重试。"};
        }
        for (const auto* officer : {left, right}) {
            std::uintptr_t address{};
            std::uint16_t id{};
            if (!relation_session_valid() || officer->id >= kOfficerCapacity ||
                !read(manager_ + kOfficerTableOffset + officer->id * 8, address) ||
                address != officer->address || !read(address + kOfficerIdOffset, id) || id != officer->id) {
                return {false, "武将数据已变化，本次没有修改，请刷新后重试。"};
            }
        }
        requested.insert(std::minmax(left->address, right->address));
    }
    const auto snapshot = read_relation_snapshot();
    if (!snapshot) return {false, "当前相生关系表结构或排序已变化，本次没有修改，请刷新后重试。"};
    const auto plan = affinity_removal::make_plan(*snapshot, requested);
    if (!plan) return {false, "部分相生关系已经变化；为避免误删，本次没有修改，请刷新相生后重试。"};
    if (preview_only) {
        return {true, "只读检查通过：当前表找到全部 " + std::to_string(plan->pair_count) +
                      " 组相生，拟清除 " + std::to_string(plan->changes.size()) +
                      " 条当前表记录；旧表不修改，未写入游戏、未调用关系整理函数。"};
    }
    const auto result = apply_relation_plan(*plan);
    if (!result.ok) return result;
    return {true, "已移除 " + std::to_string(requested.size()) +
                  " 组相生关系，其他当前关系及旧表已核对未变。"};
}

OperationResult GameMemory::set_oath(
    const std::unordered_set<std::uint16_t>& ids) {
    // “金兰”在游戏内不是简单地给每名武将写入一个相同的组号。
    // 游戏实际保存的是武将之间的“两两关系”（可把它想成一张无向图）：
    // 4 人金兰需要 A-B、A-C、A-D、B-C、B-D、C-D 共 6 条边。
    // 因而本函数必须先补齐整张完全图，再让游戏自己建立内部对象和缓存。
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    if (ids.size() < 2 || ids.size() > 4) {
        return {false, "设为金兰需要选择 2～4 名武将。"};
    }

    std::vector<const Officer*> selected;
    selected.reserve(ids.size());
    for (const auto id : ids) {
        const Officer* officer = find_officer(id);
        if (!officer) {
            return {false, "选择中包含已失效的武将，请刷新后重试。"};
        }
        selected.push_back(officer);
    }
    std::sort(selected.begin(), selected.end(), [](const Officer* left, const Officer* right) {
        return left->id < right->id;
    });

    std::vector<DynamicRelation> relations;
    auto scan = scan_dynamic_relations(relations);
    if (!scan.ok) {
        return scan;
    }

    // 用户可能只勾选了某个旧金兰组中的一人。为了避免把旧组拆成不完整数据，
    // 从所有已选武将出发，沿现有金兰边反复扩张，得到本次真正要处理的完整组。
    std::unordered_set<std::uintptr_t> group;
    for (const auto* officer : selected) {
        group.insert(officer->address);
    }
    bool expanded = true;
    while (expanded) {
        expanded = false;
        for (const auto& relation : relations) {
            if (relation.type != 1) {
                continue;
            }
            if (group.contains(relation.left) && group.insert(relation.right).second) {
                expanded = true;
            }
            if (group.contains(relation.right) && group.insert(relation.left).second) {
                expanded = true;
            }
        }
    }
    if (group.size() > 4) {
        return {false, "所选武将连同其现有金兰共有超过 4 人，已取消操作。"};
    }

    // oath_leader 是游戏为同一金兰组保存的“组主武将”地址。
    // 如果扩张结果里出现两个不同组主，说明用户选中了两个旧组；修改器不会
    // 猜测如何合并，而是整批拒绝，避免游戏留下互相矛盾的组信息。
    std::set<std::uintptr_t> leaders;
    for (const auto& relation : relations) {
        if (relation.type == 1 && group.contains(relation.left) &&
            group.contains(relation.right) && relation.oath_leader) {
            leaders.insert(relation.oath_leader);
        }
    }
    if (leaders.size() > 1) {
        return {false, "所选武将来自不同金兰组，不能安全合并。"};
    }
    const std::uintptr_t leader = leaders.empty() ? selected.front()->address : *leaders.begin();

    std::vector<std::uintptr_t> members(group.begin(), group.end());
    std::sort(members.begin(), members.end());

    // 先从当前表记录冲突项；金兰完整建立后再事务式清理，不重建旧表。
    const auto fixed_snapshot = read_relation_snapshot();
    if (!fixed_snapshot) return {false, "读取当前宿命关系失败，为保护原关系，已取消金兰操作。"};
    std::set<affinity_removal::Pair> conflicts, hates, affinities;
    for (const auto& record : fixed_snapshot->runtime) {
        if (!record.type() || !group.contains(record.fields[0]) || !group.contains(record.fields[1])) continue;
        conflicts.insert(record.pair());
        if (record.type() == 1) hates.insert(record.pair());
        if (record.type() == 2) affinities.insert(record.pair());
    }
    const auto cleanup = conflicts.empty() ? std::optional<affinity_removal::Plan>{}
        : affinity_removal::make_plan(*fixed_snapshot, conflicts, true);
    if (!conflicts.empty() && !cleanup) {
        return {false, "当前宿命关系存在异常，为保护原关系，已取消金兰操作。"};
    }
    const auto hate_count = hates.size(), affinity_count = affinities.size();

    // 枚举 n*(n-1)/2 个不重复组合，仅把尚不存在的金兰边放入 missing。
    // `std::pair` 保存一对地址；结构化绑定 `[left, right]` 在后面把二者取出。
    std::vector<std::pair<std::uintptr_t, std::uintptr_t>> missing;
    for (std::size_t left_index = 0; left_index < members.size(); ++left_index) {
        for (std::size_t right_index = left_index + 1; right_index < members.size(); ++right_index) {
            const auto left = members[left_index];
            const auto right = members[right_index];
            const auto existing = std::find_if(
                relations.begin(), relations.end(), [&](const DynamicRelation& relation) {
                    return same_pair(relation.left, relation.right, left, right);
                });
            if (existing != relations.end()) {
                if (existing->type != 1) {
                    return {false, "所选组合中存在配偶或仇敌关系，不能直接设为金兰。"};
                }
                continue;
            }
            missing.emplace_back(left, right);
        }
    }
    for (const auto& [left, right] : missing) {
        const Officer* left_officer = nullptr;
        const Officer* right_officer = nullptr;
        for (const auto& officer : officers_) {
            if (officer.address == left) {
                left_officer = &officer;
            }
            if (officer.address == right) {
                right_officer = &officer;
            }
        }
        // 调用游戏自己的 AddRelation 函数，而不是手工伪造动态关系对象。
        // 这样分配、索引和内部字段仍由游戏负责。最后一组参数包含同势力标志
        // 和金兰组主地址，它们属于游戏 v1.1.0 的 x64 调用约定参数。
        const bool same_force = left_officer && right_officer &&
                                left_officer->force_address != 0 &&
                                left_officer->force_address == right_officer->force_address;
        std::string error;
        const auto result = remote_call(
            module_.base + kAddRelationRva,
            manager_,
            left,
            right,
            1,
            {same_force ? 1ULL : 0ULL, 0, leader, 0},
            error);
        if (!result || ((*result & 0xFF) == 0)) {
            const std::string reason =
                error.empty() ? "游戏拒绝创建金兰关系。" : error;
            return {false, reason + " 原宿命关系未删除。"};
        }
    }

    // 一次远程调用返回成功并不等于整组必然正确，所以重新扫描游戏关系表，
    // 确认每一条金兰边真实存在；任何一边缺失都不继续删除宿命关系。
    std::vector<DynamicRelation> verified;
    scan = scan_dynamic_relations(verified);
    if (!scan.ok) {
        return {false, scan.message + " 原宿命关系未删除。"};
    }
    for (std::size_t left_index = 0; left_index < members.size(); ++left_index) {
        for (std::size_t right_index = left_index + 1; right_index < members.size(); ++right_index) {
            const bool found = std::any_of(
                verified.begin(), verified.end(), [&](const DynamicRelation& relation) {
                    return relation.type == 1 &&
                           same_pair(
                               relation.left,
                               relation.right,
                               members[left_index],
                               members[right_index]);
                });
            if (!found) {
                return {false, "金兰未能完整建立；原宿命关系未删除。"};
            }
        }
    }

    if (cleanup) {
        const auto cleaned = apply_relation_plan(*cleanup);
        if (!cleaned.ok) return {false, "金兰已建立，但冲突宿命关系清理未完成：" + cleaned.message};
    }

    // 关系结构使用内存地址；敬爱系统使用稳定的武将 ID。这里把地址映射回
    // Officer 快照，然后生成组内全部两两组合，将亲密关系统一设为“敬爱”。
    std::vector<const Officer*> group_officers;
    for (const auto address : members) {
        for (const auto& officer : officers_) {
            if (officer.address == address) {
                group_officers.push_back(&officer);
                break;
            }
        }
    }
    std::vector<std::pair<std::uint16_t, std::uint16_t>> intimacy_pairs;
    for (std::size_t left_index = 0; left_index < group_officers.size(); ++left_index) {
        for (std::size_t right_index = left_index + 1;
             right_index < group_officers.size();
             ++right_index) {
            intimacy_pairs.emplace_back(
                group_officers[left_index]->id,
                group_officers[right_index]->id);
        }
    }
    auto adored = set_adoration(intimacy_pairs);
    if (!adored.ok) {
        return {
            false,
            "金兰关系已经建立，但" + adored.message};
    }
    // 某些在野武将即使已成为金兰，仍可能保留“拒绝当前主角/君主登庸”的
    // 隐藏记录。关系成功后只清除与当前势力有关的记录，其他势力的不动。
    auto refusal_cleared = clear_recruitment_refusals(group_officers);
    if (!refusal_cleared.ok) {
        return {
            false,
            "金兰关系已经建立并设为敬爱，但" + refusal_cleared.message};
    }
    std::ostringstream result_message;
    if (missing.empty()) {
        result_message << "已确认金兰：";
    } else {
        result_message << "已设为金兰：";
    }
    result_message << join_names(group_officers);
    if (hate_count) {
        result_message << "；已清除 " << hate_count << " 组旧厌恶";
    }
    if (affinity_count) {
        result_message << "；已移除 " << affinity_count << " 组重复相生";
    }
    result_message << "；组内关系均已设为敬爱";
    if (!refusal_cleared.message.empty()) {
        result_message << "；" << refusal_cleared.message;
    }
    result_message << "。";
    return {true, result_message.str()};
}

OperationResult GameMemory::scan_fixed_relation_source(
    std::vector<FixedRelation>& output) const {
    // 游戏 v1.1.0 的 manager 内有一个固定长度的“宿命源对象指针数组”。它供
    // 只读诊断定位源记录，不作为关系编辑、列表和人员管理的当前关系依据。
    // 每个 0x20 字节对象布局如下：
    //   +0x00 vtable（用于确认这是正确类型的 C++ 对象）
    //   +0x08 左武将地址，+0x10 右武将地址，+0x18 类型
    // 类型 0=空槽、1=厌恶、2=相生。这里严格验证每项，任何一项异常就停止；
    // 修改器宁可不写，也不会在版本不匹配时“碰运气”写入未知地址。
    output.clear();
    std::array<std::uintptr_t, kFixedRelationSourceCapacity> pointers{};
    if (!read_bytes(
            manager_ + kFixedRelationSourceArrayOffset,
            pointers.data(),
            sizeof(pointers))) {
        return {false, "读取宿命关系主表失败。"};
    }

    const auto expected_vtable = module_.base + kFixedRelationVtableRva;
    output.reserve(pointers.size());
    for (const auto object : pointers) {
        std::array<std::uint8_t, kFixedRelationSize> raw{};
        if (!object || !read_bytes(object, raw.data(), raw.size()) ||
            load_u64(raw.data(), 0) != expected_vtable) {
            return {false, "宿命关系主表结构校验失败。"};
        }
        const auto left = static_cast<std::uintptr_t>(load_u64(raw.data(), 0x08));
        const auto right = static_cast<std::uintptr_t>(load_u64(raw.data(), 0x10));
        const auto type = raw[0x18];
        if ((type == 0 && (left || right)) ||
            ((type == 1 || type == 2) && (!left || !right)) || type > 2) {
            return {false, "宿命关系主表内容校验失败。"};
        }
        output.push_back({object, left, right, type});
    }
    return {true, "宿命关系主表读取成功。"};
}

OperationResult GameMemory::scan_runtime_fixed_relations(
    std::vector<FixedRelation>& output) const {
    // 6500槽运行时表才是游戏关系界面和玩法逻辑实际读取的缓存。196槽源表在
    // 读档或游戏内编辑后可能保留旧关系，不能用于列表统计和一键管理分组。
    // 这里只输出有效记录，统一供关系显示、相生人数、候选过滤及圈子使用。
    // 写入事务另读完整快照，保留屏蔽记录以便按原对象恢复，不能当成空槽。
    output.clear();
    std::array<std::uintptr_t, kRuntimeRelationCapacity> pointers{};
    if (!read_bytes(
            manager_ + kRuntimeRelationArrayOffset,
            pointers.data(),
            sizeof(pointers))) {
        return {false, "读取运行时宿命关系表失败。"};
    }

    const auto expected_vtable = module_.base + kFixedRelationVtableRva;
    std::array<std::uint8_t, kFixedRelationSize> raw{};
    for (const auto object : pointers) {
        if (!object) {
            continue;
        }
        if (!read_bytes(object, raw.data(), raw.size()) ||
            load_u64(raw.data(), 0) != expected_vtable) {
            continue;
        }
        const auto left = static_cast<std::uintptr_t>(load_u64(raw.data(), 0x08));
        const auto right = static_cast<std::uintptr_t>(load_u64(raw.data(), 0x10));
        const auto type = raw[0x18];
        if (!affinity_removal::fixed_relation_active(type, raw[0x19]) || !left || !right) {
            continue;
        }
        output.push_back({object, left, right, type});
    }
    return {true, "运行时宿命关系表读取成功。"};
}

OperationResult GameMemory::locate_fixed_relation_slab(
    FixedRelationSlab& output) const {
    // 这是研究/诊断时期保留的备用定位器，正常的相生写入只使用6500槽当前表。
    // 它在武将对象附近的已提交、可读内存中寻找连续 vtable 签名，再检查是否
    // 构成“既有已用项、又有空项”的关系对象池。不要把它理解为固定地址：
    // Windows 的 ASLR 和游戏堆分配会使每次启动时的绝对地址不同。
    output = {};
    if (officers_.empty()) {
        return {false, "武将表为空。"};
    }
    std::uintptr_t minimum_officer = std::numeric_limits<std::uintptr_t>::max();
    for (const auto& officer : officers_) {
        minimum_officer = std::min(minimum_officer, officer.address);
    }
    const std::uintptr_t expected_vtable = module_.base + kFixedRelationVtableRva;
    const std::uintptr_t scan_start =
        minimum_officer > kFixedRelationScanBack
            ? minimum_officer - kFixedRelationScanBack
            : 0;
    const std::uintptr_t scan_end = minimum_officer;

    MEMORY_BASIC_INFORMATION info{};
    std::uintptr_t cursor = scan_start;
    // 4 MiB 很大，放在 vector 管理的堆上；若做成局部数组，可能耗尽线程栈。
    std::vector<std::uint8_t> buffer(4 * 1024 * 1024);
    std::vector<std::uintptr_t> candidates;
    while (cursor < scan_end) {
        if (!VirtualQueryEx(
                process_,
                reinterpret_cast<LPCVOID>(cursor),
                &info,
                sizeof(info))) {
            break;
        }
        const auto region_start = reinterpret_cast<std::uintptr_t>(info.BaseAddress);
        const auto region_end = region_start + info.RegionSize;
        if (info.State == MEM_COMMIT && is_readable_protection(info.Protect)) {
            std::uintptr_t address = std::max(cursor, region_start);
            const std::uintptr_t end = std::min(scan_end, region_end);
            std::array<std::uint8_t, sizeof(std::uintptr_t) - 1> overlap{};
            std::size_t overlap_size = 0;
            while (address < end) {
                const std::size_t take = std::min<std::size_t>(buffer.size(), end - address);
                SIZE_T got = 0;
                if (!ReadProcessMemory(
                        process_,
                        reinterpret_cast<LPCVOID>(address),
                        buffer.data(),
                        take,
                        &got) || got == 0) {
                    break;
                }
                const std::size_t read_size =
                    std::min<std::size_t>(static_cast<std::size_t>(got), take);
                std::vector<std::uint8_t> scan(overlap_size + read_size);
                std::memcpy(scan.data(), overlap.data(), overlap_size);
                std::memcpy(scan.data() + overlap_size, buffer.data(), read_size);
                const auto scan_base = address - overlap_size;
                // 64 位进程的对象和指针通常按 8 字节对齐，所以只检查对齐位置。
                // overlap 保存上一块最后 7 字节，防止一个 8 字节签名恰好跨越
                // 两次 ReadProcessMemory 分块边界而被漏掉。
                std::size_t offset = static_cast<std::size_t>(
                    (sizeof(std::uintptr_t) - (scan_base % sizeof(std::uintptr_t))) %
                    sizeof(std::uintptr_t));
                for (; offset + sizeof(expected_vtable) <= scan.size();
                     offset += sizeof(std::uintptr_t)) {
                    std::uintptr_t value{};
                    std::memcpy(&value, scan.data() + offset, sizeof(value));
                    if (value == expected_vtable) {
                        candidates.push_back(scan_base + offset);
                    }
                }
                overlap_size = std::min<std::size_t>(overlap.size(), scan.size());
                if (overlap_size) {
                    std::memcpy(
                        overlap.data(), scan.data() + scan.size() - overlap_size, overlap_size);
                }
                address += read_size;
            }
        }
        if (region_end <= cursor) {
            break;
        }
        cursor = region_end;
    }

    std::sort(candidates.begin(), candidates.end());
    candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
    for (std::size_t candidate_index = 0; candidate_index < candidates.size();) {
        const std::uintptr_t start = candidates[candidate_index];
        std::size_t run_end = candidate_index + 1;
        while (run_end < candidates.size() &&
               candidates[run_end] == candidates[run_end - 1] + kFixedRelationSize) {
            ++run_end;
        }
        const std::size_t count = run_end - candidate_index;
        candidate_index = run_end;
        if (count < kMinimumFixedRelationCount || count > kMaximumFixedRelationCount) {
            continue;
        }

        std::vector<std::uint8_t> raw_records(count * kFixedRelationSize);
        if (!read_bytes(start, raw_records.data(), raw_records.size())) {
            continue;
        }
        std::vector<FixedRelation> records;
        records.reserve(count);
        bool has_used = false;
        bool has_free = false;
        bool valid = true;
        for (std::size_t index = 0; index < count; ++index) {
            const auto object = start + index * kFixedRelationSize;
            const auto* raw = raw_records.data() + index * kFixedRelationSize;
            if (load_u64(raw, 0) != expected_vtable) {
                valid = false;
                break;
            }
            FixedRelation relation{
                object,
                static_cast<std::uintptr_t>(load_u64(raw, 0x08)),
                static_cast<std::uintptr_t>(load_u64(raw, 0x10)),
                load_u64(raw, 0x18)};
            if (relation.type == 0 && !relation.left && !relation.right) {
                has_free = true;
            } else if ((relation.type == 1 || relation.type == 2) &&
                       relation.left && relation.right) {
                has_used = true;
            } else {
                valid = false;
                break;
            }
            records.push_back(relation);
        }
        if (valid && has_used && has_free) {
            output.start = start;
            output.count = count;
            output.records = std::move(records);
            return {true, "固定宿命关系表定位完成。"};
        }
    }
    return {false, "没有定位到 v1.1.0 的相生关系表。"};
}

OperationResult GameMemory::locate_packed_relation_tables(
    const FixedRelationSlab& slab,
    PackedRelationTables& output) const {
    // 另一项研究/诊断逻辑：旧版调查发现运行时对象池旁存在两份紧凑源数据。
    // 每条紧凑记录用武将 ID，而不是指针；两份数据应逐字节完全一致。
    // 当前正式写入路径不依赖它，但保留这些高强度校验便于以后适配游戏版本。
    output = {};
    if (!slab.start || slab.count != kRuntimeRelationCapacity) {
        return {false, "运行时宿命关系池大小异常，已拒绝修改源数据。"};
    }

    const std::uintptr_t primary =
        slab.start + kPackedRelationPrimaryFromSlab;
    const std::uintptr_t secondary =
        primary + kPackedRelationSecondaryDelta;
    std::vector<std::uint8_t> primary_bytes(
        kRuntimeRelationCapacity * kPackedRelationSize);
    std::vector<std::uint8_t> secondary_bytes(primary_bytes.size());
    if (!read_bytes(primary, primary_bytes.data(), primary_bytes.size()) ||
        !read_bytes(secondary, secondary_bytes.data(), secondary_bytes.size())) {
        return {false, "读取双份宿命源数据失败，已取消操作。"};
    }
    if (primary_bytes != secondary_bytes) {
        return {false, "双份宿命源数据不一致，已取消操作。"};
    }

    // 已用记录紧密排在前面，第一个 type=0 后应全部是相同的空记录模板。
    std::size_t used_count = 0;
    while (used_count < kRuntimeRelationCapacity &&
           primary_bytes[used_count * kPackedRelationSize] != 0) {
        const auto* record =
            primary_bytes.data() + used_count * kPackedRelationSize;
        const auto type = record[0];
        const auto left_id = load_u16(record, 1);
        const auto right_id = load_u16(record, 3);
        if ((type != 1 && type != 2) || !left_id || !right_id ||
            left_id == right_id || left_id >= kOfficerCapacity ||
            right_id >= kOfficerCapacity) {
            return {false, "宿命源数据格式异常，已取消操作。"};
        }
        ++used_count;
    }
    if (used_count == kRuntimeRelationCapacity) {
        return {false, "宿命源数据没有空位，已取消操作。"};
    }
    std::vector<std::uint8_t> empty_record(kPackedRelationSize);
    std::memcpy(
        empty_record.data(),
        primary_bytes.data() + used_count * kPackedRelationSize,
        kPackedRelationSize);
    for (std::size_t index = used_count; index < kRuntimeRelationCapacity; ++index) {
        const auto* record = primary_bytes.data() + index * kPackedRelationSize;
        if (record[0] != 0 ||
            !std::equal(
                empty_record.begin(), empty_record.end(), record)) {
            return {false, "宿命源数据空闲区格式异常，已取消操作。"};
        }
    }

    using RelationKey = std::tuple<std::uint8_t, std::uint16_t, std::uint16_t>;
    // multiset 与 set 的区别是允许重复。这里保留重复数目，再把紧凑表与
    // 运行时对象池做至少 90% 的交叉匹配，降低把无关内存误认为关系表的概率。
    std::multiset<RelationKey> packed_relations;
    for (std::size_t index = 0; index < used_count; ++index) {
        const auto* record = primary_bytes.data() + index * kPackedRelationSize;
        const auto left_id = load_u16(record, 1);
        const auto right_id = load_u16(record, 3);
        packed_relations.emplace(
            record[0],
            std::min(left_id, right_id),
            std::max(left_id, right_id));
    }

    std::multiset<RelationKey> runtime_relations;
    for (const auto& relation : slab.records) {
        if (relation.type == 0) {
            continue;
        }
        if ((relation.type != 1 && relation.type != 2) ||
            !relation.left || !relation.right) {
            return {false, "运行时宿命关系格式异常，已取消操作。"};
        }
        std::uint16_t left_id{};
        std::uint16_t right_id{};
        if (!read(relation.left + kOfficerIdOffset, left_id) ||
            !read(relation.right + kOfficerIdOffset, right_id) ||
            !left_id || !right_id) {
            return {false, "读取宿命关系武将编号失败，已取消操作。"};
        }
        runtime_relations.emplace(
            static_cast<std::uint8_t>(relation.type),
            std::min(left_id, right_id),
            std::max(left_id, right_id));
    }
    auto unmatched_packed = packed_relations;
    std::size_t overlap = 0;
    for (const auto& relation : runtime_relations) {
        const auto found = unmatched_packed.find(relation);
        if (found != unmatched_packed.end()) {
            unmatched_packed.erase(found);
            ++overlap;
        }
    }
    const auto comparison_count =
        std::min(packed_relations.size(), runtime_relations.size());
    if (comparison_count < 50 || overlap * 10 < comparison_count * 9) {
        return {false, "宿命源数据与运行时关系匹配度异常，已取消操作。"};
    }

    output.primary = primary;
    output.secondary = secondary;
    output.used_count = used_count;
    output.bytes = std::move(primary_bytes);
    output.empty_record = std::move(empty_record);
    return {true, "双份宿命源数据定位完成。"};
}

OperationResult GameMemory::set_affinity(
    const std::unordered_set<std::uint16_t>& ids) {
    // 武将列表上的“设为交叉相生”：没有主武将，所选人之间两两建立相生。
    return set_affinity_impl(ids, std::nullopt, true);
}

OperationResult GameMemory::add_affinities_to_primary(
    std::uint16_t primary_id,
    const std::unordered_set<std::uint16_t>& related_ids,
    bool cross_affinity) {
    if (related_ids.empty()) {
        return {false, "请至少选择一名要添加的相生武将。"};
    }
    // 相生管理弹窗会把顶部那名武将作为 primary。默认只创建“主武将—勾选者”
    // 的星形关系；勾选“交叉相生”后才连同勾选者之间的关系一起创建。
    std::unordered_set<std::uint16_t> ids = related_ids;
    ids.erase(primary_id);
    if (ids.empty()) {
        return {false, "不能把主武将自己添加为相生。"};
    }
    ids.insert(primary_id);
    return set_affinity_impl(ids, primary_id, cross_affinity);
}

OperationResult GameMemory::set_affinity_impl(
    const std::unordered_set<std::uint16_t>& ids,
    std::optional<std::uint16_t> primary_id,
    bool cross_affinity) {
    if (!attached()) {
        return {false, "尚未连接游戏。"};
    }
    if (ids.size() < 2) {
        return {false, "设为交叉相生至少需要选择 2 名武将。"};
    }

    std::vector<const Officer*> selected;
    selected.reserve(ids.size());
    for (const auto id : ids) {
        const Officer* officer = find_officer(id);
        if (!officer) {
            return {false, "选择中包含已失效的武将，请刷新后重试。"};
        }
        selected.push_back(officer);
    }
    std::sort(selected.begin(), selected.end(), [](const Officer* left, const Officer* right) {
        return left->id < right->id;
    });

    // 当前表是唯一依据，旧表只用于确认本次操作未意外修改它。
    const auto snapshot = read_relation_snapshot();
    if (!snapshot) return {false, "读取当前相生关系失败，请刷新后重试。"};
    std::vector<DynamicRelation> dynamic;
    const auto scanned = scan_dynamic_relations(dynamic);
    if (!scanned.ok) return scanned;

    using namespace affinity_removal;
    std::set<Pair> exempt, enemies;
    for (const auto& relation : dynamic) {
        if (relation.type == 1 || relation.type == 2) {
            exempt.insert(std::minmax(relation.left, relation.right));
        } else if (relation.type == 3) {
            enemies.insert(std::minmax(relation.left, relation.right));
        }
    }
    std::vector<Pair> expected_runtime;
    std::vector<std::pair<std::uint16_t, std::uint16_t>> intimacy_pairs;
    std::size_t created = 0, reactivated = 0, converted_hates = 0;
    // selected已按ID排序；传入计划的左右端必须保留ID顺序。
    for (std::size_t l = 0; l < selected.size(); ++l) {
        for (std::size_t r = l + 1; r < selected.size(); ++r) {
            const auto* left = selected[l];
            const auto* right = selected[r];
            if (primary_id && !cross_affinity && left->id != *primary_id && right->id != *primary_id) continue;
            const Pair key = std::minmax(left->address, right->address);
            if (enemies.contains(key)) {
                return {false, left->name + "与" + right->name + "存在仇敌关系，不能建立相生。"};
            }
            if (exempt.contains(key)) continue;
            bool affinity = false, active_affinity = false, hatred = false;
            for (const auto& record : snapshot->runtime) {
                if (!record.type() || record.pair() != key) continue;
                affinity |= record.type() == 2;
                active_affinity |= record.type() == 2 && record.active();
                hatred |= record.type() == 1;
            }
            created += !affinity;
            reactivated += affinity && !active_affinity;
            converted_hates += hatred;
            expected_runtime.emplace_back(left->address, right->address);
            intimacy_pairs.emplace_back(left->id, right->id);
        }
    }
    if (expected_runtime.empty()) {
        return {true, "所选武将已经因金兰/配偶关系互相关联，不占相生栏。"};
    }
    const auto plan = make_add_plan(*snapshot, expected_runtime);
    if (!plan) return {false, "当前关系数据冲突或关系池容量不足，已取消全部操作。"};

    std::set<std::uintptr_t> current_officers;
    for (const auto& officer : officers_) current_officers.insert(officer.address);
    auto used = affinity_counts(plan->after, current_officers, exempt);
    for (const auto* officer : selected) {
        std::uintptr_t address{};
        std::uint16_t id{};
        if (!relation_session_valid() || officer->id >= kOfficerCapacity ||
            !read(manager_ + kOfficerTableOffset + officer->id * 8, address) ||
            address != officer->address || !read(address + kOfficerIdOffset, id) || id != officer->id) {
            return {false, "武将数据已变化，本次没有修改，请刷新后重试。"};
        }
        if (used[officer->address] > officer->affinity_capacity()) {
            std::ostringstream stream;
            stream << officer->name << "的相生栏不足（需要 "
                   << used[officer->address] << " 格，当前上限 "
                   << officer->affinity_capacity() << " 格）。已取消全部操作。";
            return {false, stream.str()};
        }
    }
    const auto applied = apply_relation_plan(*plan);
    if (!applied.ok) return applied;
    // 后续敬爱失败时，只在完整状态仍与本事务一致时恢复本次修改。
    const auto restore = [&]() { return apply_relation_plan(reversed(*plan)).ok; };
    // 相生/金兰和“敬爱亲密度”是不同字段；建立相生不会自动消除原来的厌恶
    // 显示，因此额外调用游戏的亲密度函数，将每一对都设为敬爱。
    auto adored = set_adoration(intimacy_pairs);
    if (!adored.ok) {
        const bool restored = restore();
        return {
            false,
            restored
                ? adored.message + " 相生关系已恢复到操作前状态。"
                : adored.message + " 相生关系未能完全恢复。"};
    }
    auto refusal_cleared = clear_recruitment_refusals(selected);
    if (!refusal_cleared.ok) {
        return {
            false,
            "相生关系已经建立并设为敬爱，但" + refusal_cleared.message};
    }
    std::ostringstream stream;
    if (reactivated) {
        stream << "已恢复 " << reactivated << " 组被屏蔽的相生关系，新增 " << created
               << " 组，双方均已设为敬爱。";
    } else if (!created) {
        stream << "已刷新 " << expected_runtime.size()
               << " 组现有相生关系，并设为敬爱。";
    } else {
        stream << "已创建 " << created
               << " 组相生关系并同步到游戏，双方均已设为敬爱。";
    }
    if (converted_hates) {
        stream << " 已清除 " << converted_hates << " 组原有厌恶。";
    }
    if (!refusal_cleared.message.empty()) {
        stream << ' ' << refusal_cleared.message << "。";
    }
    return {true, stream.str()};
}

OperationResult GameMemory::clear_recruitment_refusals(
    const std::vector<const Officer*>& selected) const {
    // 游戏在武将对象 +0x110 保存 16 字节隐藏拒仕记录。首 8 字节是该武将
    // 当前拒绝登庸的目标武将指针，其余字节是配套状态。外交关系改变不会自动
    // 清除它，这正是“已经金兰/相生但吕布、张辽仍无法登庸”的原因。
    const Officer* player = player_officer();
    if (!player) {
        return {false, "读取当前主角失败，隐藏拒仕限制未清除。"};
    }

    // 只把“当前主角”和“当前势力君主”列为可清除目标。若记录指向其他势力
    // 的人物则原样保留，避免顺手解除本不属于用户当前势力的拒仕限制。
    std::unordered_set<std::uintptr_t> refusal_targets{player->address};
    if (player->force_address) {
        std::uintptr_t ruler{};
        if (!read(player->force_address + kForceCurrentRulerOffset, ruler)) {
            return {false, "读取当前势力君主失败，隐藏拒仕限制未清除。"};
        }
        if (ruler) {
            refusal_targets.insert(ruler);
        }
    }

    struct Snapshot {
        // 保存完整 16 字节而不只保存首指针，这样中途失败时可以逐字节复原。
        const Officer* officer{};
        std::array<std::uint8_t, kRecruitmentRefusalSize> data{};
    };
    std::vector<Snapshot> matched;
    for (const Officer* officer : selected) {
        if (!officer) {
            continue;
        }
        Snapshot snapshot{officer};
        if (!read_bytes(
                officer->address + kRecruitmentRefusalOffset,
                snapshot.data.data(),
                snapshot.data.size())) {
            return {false, "读取隐藏拒仕记录失败，记录未清除。"};
        }
        const auto target = static_cast<std::uintptr_t>(
            load_u64(snapshot.data.data(), 0));
        if (target && refusal_targets.contains(target)) {
            matched.push_back(snapshot);
        }
    }
    if (matched.empty()) {
        return {true, {}};
    }

    // restore 是失败路径共用的回滚函数。这里用 `[&]` 按引用捕获 matched，
    // 因此不用复制整份快照；lambda 只在本函数返回前调用，不会出现悬空引用。
    const auto restore = [&]() {
        bool restored = true;
        for (const auto& snapshot : matched) {
            restored = write_bytes(
                           snapshot.officer->address + kRecruitmentRefusalOffset,
                           snapshot.data.data(),
                           snapshot.data.size()) &&
                       restored;
        }
        return restored;
    };

    // `{}` 会把 std::array 的每个字节零初始化。清零整条记录比只清首指针稳妥，
    // 因为游戏可能同时检查后 8 字节中的日期/状态；失败则恢复全部原字节。
    const std::array<std::uint8_t, kRecruitmentRefusalSize> empty{};
    for (const auto& snapshot : matched) {
        if (!write_bytes(
                snapshot.officer->address + kRecruitmentRefusalOffset,
                empty.data(),
                empty.size())) {
            const bool restored = restore();
            return {
                false,
                restored
                    ? "清除隐藏拒仕记录失败，原记录已恢复。"
                    : "清除隐藏拒仕记录失败，且原记录未能完全恢复。"};
        }
    }

    // 写后读回：先填 0xFF，确保 ReadProcessMemory 失败时不会误把旧缓冲当作 0；
    // any_of 检查是否仍有任意一个非零字节。
    std::array<std::uint8_t, kRecruitmentRefusalSize> verified{};
    for (const auto& snapshot : matched) {
        verified.fill(0xFF);
        if (!read_bytes(
                snapshot.officer->address + kRecruitmentRefusalOffset,
                verified.data(),
                verified.size()) ||
            std::any_of(
                verified.begin(), verified.end(), [](std::uint8_t value) {
                    return value != 0;
                })) {
            const bool restored = restore();
            return {
                false,
                restored
                    ? "隐藏拒仕记录清除校验失败，原记录已恢复。"
                    : "隐藏拒仕记录清除校验失败，且原记录未能完全恢复。"};
        }
    }

    std::vector<const Officer*> cleared;
    cleared.reserve(matched.size());
    for (const auto& snapshot : matched) {
        cleared.push_back(snapshot.officer);
    }
    return {
        true,
        "已清除" + join_names(cleared) + "对当前势力的隐藏拒仕限制"};
}

OperationResult GameMemory::set_adoration(
    const std::vector<std::pair<std::uint16_t, std::uint16_t>>& pairs) const {
    // “金兰/相生”与界面上显示的“敬爱/厌恶”是两套独立数据。本函数通过
    // 游戏自己的亲密度接口把指定武将对设为敬爱值，而不是直接猜测数组地址。
    // 仍然采用“先读取全部旧值 -> 逐项写入并读回 -> 失败则回滚”的事务流程。
    struct Snapshot {
        std::uint16_t left{};
        std::uint16_t right{};
        std::uint8_t intimacy{};
    };

    // (A,B) 与 (B,A) 是同一关系。始终让较小 ID 在前，再放入 set 自动去重。
    std::set<std::pair<std::uint16_t, std::uint16_t>> normalized;
    for (const auto& [raw_left, raw_right] : pairs) {
        if (raw_left == raw_right || !find_officer(raw_left) || !find_officer(raw_right)) {
            return {false, "亲密度目标已经失效，请刷新后重试。"};
        }
        normalized.emplace(
            std::min(raw_left, raw_right),
            std::max(raw_left, raw_right));
    }
    if (normalized.empty()) {
        return {true, "没有需要调整的亲密度。"};
    }

    // 返回 optional：有值表示调用成功，nullopt 表示无法可靠读取。
    // `*value & 0xFF` 只取游戏函数返回值的最低 8 位亲密度。
    const auto read_intimacy = [&](std::uint16_t left,
                                   std::uint16_t right,
                                   std::string& error)
        -> std::optional<std::uint8_t> {
        const auto value = remote_call(
            module_.base + kGetIntimacyRva,
            manager_ + kIntimacyManagerOffset,
            left,
            right,
            0,
            {},
            error);
        if (!value) {
            return std::nullopt;
        }
        return static_cast<std::uint8_t>(*value & 0xFF);
    };

    // 必须在第一次写入之前取得“所有”旧值，否则写到一半才发现后项不可读时，
    // 已经没有完整的操作前状态可供恢复。
    std::vector<Snapshot> snapshots;
    snapshots.reserve(normalized.size());
    for (const auto& [left, right] : normalized) {
        std::string error;
        const auto current = read_intimacy(left, right, error);
        if (!current) {
            return {
                false,
                error.empty() ? "读取原亲密度失败。" : error};
        }
        snapshots.push_back({left, right, *current});
    }

    // changed 表示已经处理到第几个快照，回滚只需覆盖这个前缀。
    // 即使某项原本就是敬爱也计入前缀，恢复它仍是无害且逻辑更简单的。
    std::size_t changed = 0;
    const auto restore = [&]() {
        bool restored = true;
        for (std::size_t index = 0; index < changed; ++index) {
            const auto& snapshot = snapshots[index];
            std::string error;
            const auto result = remote_call(
                module_.base + kSetIntimacyRva,
                manager_ + kIntimacyManagerOffset,
                snapshot.left,
                snapshot.right,
                snapshot.intimacy,
                {},
                error);
            std::string verify_error;
            const auto verified = read_intimacy(
                snapshot.left, snapshot.right, verify_error);
            restored = result && verified && *verified == snapshot.intimacy && restored;
        }
        return restored;
    };

    for (const auto& snapshot : snapshots) {
        if (snapshot.intimacy == kAdorationIntimacy) {
            ++changed;
            continue;
        }
        std::string error;
        const auto result = remote_call(
            module_.base + kSetIntimacyRva,
            manager_ + kIntimacyManagerOffset,
            snapshot.left,
            snapshot.right,
            kAdorationIntimacy,
            {},
            error);
        if (!result) {
            const bool restored = restore();
            return {
                false,
                restored
                    ? "设置敬爱失败，原亲密度已恢复。"
                    : "设置敬爱失败，且原亲密度未能完全恢复。"};
        }
        ++changed;
        std::string verify_error;
        const auto verified = read_intimacy(
            snapshot.left, snapshot.right, verify_error);
        if (!verified || *verified != kAdorationIntimacy) {
            const bool restored = restore();
            return {
                false,
                restored
                    ? "敬爱写入校验失败，原亲密度已恢复。"
                    : "敬爱写入校验失败，且原亲密度未能完全恢复。"};
        }
    }
    return {true, "亲密度已设为敬爱。"};
}


bool GameMemory::runtime_has_fixed_relation(
    std::uintptr_t left,
    std::uintptr_t right,
    std::uint8_t type,
    std::uintptr_t* found_object) const {
    // found_object 是可选输出参数：调用者只想问“有没有”时传 nullptr；
    // 需要后续定位对象时传地址，函数找到后通过 `*found_object` 写回。
    if (found_object) {
        *found_object = 0;
    }
    std::array<std::uintptr_t, kRuntimeRelationCapacity> pointers{};
    if (!read_bytes(
            manager_ + kRuntimeRelationArrayOffset,
            pointers.data(),
            sizeof(pointers))) {
        return false;
    }
    std::array<std::uint8_t, kFixedRelationSize> raw{};
    const auto expected_vtable = module_.base + kFixedRelationVtableRva;
    for (const auto object : pointers) {
        if (!object || !read_bytes(object, raw.data(), raw.size()) ||
            load_u64(raw.data(), 0) != expected_vtable ||
            !affinity_removal::fixed_relation_active(raw[0x18], raw[0x19]) ||
            (type != 0 && raw[0x18] != type)) {
            continue;
        }
        if (same_pair(
                static_cast<std::uintptr_t>(load_u64(raw.data(), 0x08)),
                static_cast<std::uintptr_t>(load_u64(raw.data(), 0x10)),
                left,
                right)) {
            if (found_object) {
                *found_object = object;
            }
            return true;
        }
    }
    return false;
}

std::optional<std::uint64_t> GameMemory::remote_call(
    std::uintptr_t function,
    std::uintptr_t rcx,
    std::uintptr_t rdx,
    std::uintptr_t r8,
    std::uintptr_t r9,
    const std::vector<std::uintptr_t>& stack_args,
    std::string& error) const {
    // 某些操作不能靠 WriteProcessMemory 完成：游戏函数还会分配对象、更新容器
    // 和触发内部逻辑。remote_call 在游戏进程内执行一小段 x64 机器码，按
    // Windows x64 ABI 调用指定游戏函数，并把 RAX 返回值带回来。
    //
    // ABI 的关键规则（理解到这里即可，不必背机器码）：
    //   第 1～4 个整数/指针参数放 RCX、RDX、R8、R9；更多参数放栈上；
    //   调用者为被调用函数预留 32 字节 shadow space；栈必须保持 16 字节对齐；
    //   返回值放 RAX。
    // 机器码数组只由本程序内部已验证的函数地址和整数参数组成，UI 输入不会
    // 被当作指令执行。此逻辑仅针对当前支持的 64 位游戏 v1.1.0。
    if (stack_args.size() > 4) {
        error = "远程调用的栈参数过多。";
        return std::nullopt;
    }
    // 在游戏进程申请一页可执行内存：前部放机器码，+0x300 放返回值。
    // 所有退出路径最后都调用 VirtualFreeEx 释放它。
    LPVOID remote = VirtualAllocEx(
        process_, nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
    if (!remote) {
        error = win32_error("分配远程调用内存");
        return std::nullopt;
    }
    const auto base = reinterpret_cast<std::uintptr_t>(remote);
    const auto result_address = base + 0x300;
    // sub rsp, 0x48：一次留出 shadow space、最多 4 个额外栈参数和对齐空间。
    std::vector<std::uint8_t> code{0x48, 0x83, 0xEC, 0x48};
    // 将 64 位立即数以本机小端序追加到机器码。resize 扩容后 memcpy 写入，
    // 避免手工拆成 8 个字节时出错。
    const auto append_u64 = [&](std::uint64_t value) {
        const auto old = code.size();
        code.resize(old + sizeof(value));
        std::memcpy(code.data() + old, &value, sizeof(value));
    };
    // mov rax, value；mov [rsp+0x20+index*8], rax：写第 5 个以后的参数。
    for (std::size_t index = 0; index < stack_args.size(); ++index) {
        code.insert(code.end(), {0x48, 0xB8});
        append_u64(stack_args[index]);
        code.insert(
            code.end(), {0x48, 0x89, 0x44, 0x24, static_cast<std::uint8_t>(0x20 + index * 8)});
    }
    // 依次装入四个寄存器参数，再把 function 放入 RAX 并 call rax。
    code.insert(code.end(), {0x48, 0xB9});
    append_u64(rcx);
    code.insert(code.end(), {0x48, 0xBA});
    append_u64(rdx);
    code.insert(code.end(), {0x49, 0xB8});
    append_u64(r8);
    code.insert(code.end(), {0x49, 0xB9});
    append_u64(r9);
    code.insert(code.end(), {0x48, 0xB8});
    append_u64(function);
    // 调用完成后把 RAX 写到 result_address；恢复 RSP；让远程线程返回 0。
    code.insert(code.end(), {0xFF, 0xD0, 0x48, 0xA3});
    append_u64(result_address);
    code.insert(code.end(), {0x48, 0x83, 0xC4, 0x48, 0x31, 0xC0, 0xC3});

    // marker 便于调试：若线程根本没写返回区，就不会看起来像一个自然的 0。
    // `do { ... } while(false)` 是常见的单次代码块写法，可用 break 汇总清理，
    // 避免每个失败分支都重复 CloseHandle/VirtualFreeEx。
    std::uint64_t marker = 0xCCCCCCCCCCCCCCCCULL;
    HANDLE thread = nullptr;
    std::optional<std::uint64_t> result;
    do {
        if (!write_bytes(base, code.data(), code.size()) ||
            !write(result_address, marker)) {
            error = win32_error("写入远程调用代码");
            break;
        }
        // CPU 可能缓存过该页旧指令，写完机器码后显式刷新指令缓存。
        FlushInstructionCache(process_, remote, code.size());
        thread = CreateRemoteThread(
            process_, nullptr, 0, reinterpret_cast<LPTHREAD_START_ROUTINE>(remote),
            nullptr, 0, nullptr);
        if (!thread) {
            error = win32_error("创建游戏调用线程");
            break;
        }
        // 最多等 10 秒。超时后不继续读一个尚未完成的返回值。
        const DWORD wait = WaitForSingleObject(thread, 10000);
        if (wait != WAIT_OBJECT_0) {
            error = "等待游戏关系函数超时。";
            break;
        }
        std::uint64_t value{};
        if (!read(result_address, value)) {
            error = win32_error("读取游戏关系函数结果");
            break;
        }
        result = value;
    } while (false);
    if (thread) {
        CloseHandle(thread);
    }
    VirtualFreeEx(process_, remote, 0, MEM_RELEASE);
    return result;
}

bool GameMemory::process_alive() const {
    // Windows 仍能持有已经退出进程的 HANDLE；STILL_ACTIVE 才代表游戏真在运行。
    if (!process_) {
        return false;
    }
    DWORD exit_code = 0;
    return GetExitCodeProcess(process_, &exit_code) && exit_code == STILL_ACTIVE;
}

std::string GameMemory::extract_name(
    const std::uint8_t* object, std::size_t size) const {
    // 游戏名字段是 UTF-16LE，界面和 ImGui 使用 UTF-8。先按 16 位字符读到 NUL，
    // 再过滤对象缓冲中的非姓名杂字，最后交给 Windows 做 Unicode 转码。
    if (size < kNameOffset + 2) {
        return {};
    }
    std::wstring raw;
    const std::size_t units = std::min(kNameBytes, size - kNameOffset) / 2;
    for (std::size_t index = 0; index < units; ++index) {
        const auto character = static_cast<wchar_t>(load_u16(object, kNameOffset + index * 2));
        if (character == L'\0') {
            break;
        }
        raw.push_back(character);
    }
    // 优先保留中日韩统一表意文字及兼容区。若名字含生僻的非此范围字符而导致
    // 全部被滤掉，则退回原始字符串，避免把合法自建武将显示成空名。
    std::wstring filtered;
    for (const auto character : raw) {
        if ((character >= 0x3400 && character <= 0x9FFF) ||
            (character >= 0xF900 && character <= 0xFAFF)) {
            filtered.push_back(character);
        }
    }
    if (filtered.empty() && !raw.empty()) {
        filtered = raw;
    }
    if (filtered.empty()) {
        return {};
    }
    const int bytes = WideCharToMultiByte(
        CP_UTF8, 0, filtered.data(), static_cast<int>(filtered.size()),
        nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return {};
    }
    std::string result(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, filtered.data(), static_cast<int>(filtered.size()),
        result.data(), bytes, nullptr, nullptr);
    return result;
}

std::optional<DWORD> GameMemory::find_process_id(const wchar_t* process_name) {
    // Toolhelp 快照相当于取得某一时刻的进程列表。PROCESSENTRY32W 的 W 表示
    // 宽字符版本；_wcsicmp 做不区分大小写比较。optional 无值表示没找到。
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    std::optional<DWORD> result;
    if (Process32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, process_name) == 0) {
                result = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return result;
}

std::optional<GameMemory::ModuleInfo> GameMemory::find_module(
    DWORD pid, const wchar_t* module_name) {
    // 取得 SAN8RPK.exe 在目标进程本次启动中的模块基址和映像大小。
    // 后续地址都用 base+RVA 计算，因此能适应 Windows ASLR 改变绝对基址。
    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
    if (snapshot == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    std::optional<ModuleInfo> result;
    if (Module32FirstW(snapshot, &entry)) {
        do {
            if (_wcsicmp(entry.szModule, module_name) == 0) {
                result = ModuleInfo{
                    reinterpret_cast<std::uintptr_t>(entry.modBaseAddr),
                    static_cast<std::size_t>(entry.modBaseSize)};
                break;
            }
        } while (Module32NextW(snapshot, &entry));
    }
    CloseHandle(snapshot);
    return result;
}

std::uint64_t GameMemory::pair_key(
    std::uintptr_t left, std::uintptr_t right) {
    // 为无向武将对生成哈希键。先排序地址，保证 pair_key(A,B)==pair_key(B,A)。
    // 后面的常数来自常见 hash-combine 公式；它不是加密，只用于 unordered_set。
    if (left > right) {
        std::swap(left, right);
    }
    const std::uint64_t a = static_cast<std::uint64_t>(left);
    const std::uint64_t b = static_cast<std::uint64_t>(right);
    return a ^ (b + 0x9E3779B97F4A7C15ULL + (a << 6) + (a >> 2));
}

bool GameMemory::same_pair(
    std::uintptr_t left_a,
    std::uintptr_t right_a,
    std::uintptr_t left_b,
    std::uintptr_t right_b) {
    // 关系没有方向，所以正序或反序相等都视为同一对。
    return (left_a == left_b && right_a == right_b) ||
           (left_a == right_b && right_a == left_b);
}

template <typename T>
bool GameMemory::read(std::uintptr_t address, T& value) const {
    // 模板让 uint8_t、uint16_t、指针等“可平凡复制”的类型共用一套读取代码。
    // `&value` 取得本程序变量地址，ReadProcessMemory 把游戏字节复制进来。
    return read_bytes(address, &value, sizeof(value));
}

bool GameMemory::read_bytes(
    std::uintptr_t address, void* output, std::size_t size) const {
    // Windows API 即使返回成功，也要确认 got==size，避免把只读到一部分的
    // 缓冲区当成完整游戏对象使用。
    SIZE_T got = 0;
    return process_ && ReadProcessMemory(
                           process_, reinterpret_cast<LPCVOID>(address), output,
                           size, &got) &&
           got == size;
}

template <typename T>
bool GameMemory::write(std::uintptr_t address, const T& value) const {
    // 与 read 对称。具体功能通常还会在写后重新 read 校验，并在失败时回滚。
    return write_bytes(address, &value, sizeof(value));
}

bool GameMemory::write_bytes(
    std::uintptr_t address, const void* data, std::size_t size) const {
    // 所有实际内存写入最终汇总到这里，并严格要求写入字节数完全匹配。
    SIZE_T written = 0;
    return process_ && WriteProcessMemory(
                           process_, reinterpret_cast<LPVOID>(address), data,
                           size, &written) &&
           written == size;
}

}  // namespace bazhen
