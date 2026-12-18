#include "allocation_settings.hpp"
#include "allocation_relations.hpp"

#include <cstdlib>
#include <fstream>
#include <set>
#include <sstream>

namespace bazhen {
namespace fs = std::filesystem;

fs::path allocation_settings_path() {
    const auto* local = _wgetenv(L"LOCALAPPDATA");
    if (!local || !*local) return {};
    return fs::path(local) / L"San8rBaZhen" / L"allocation-exclusions.txt";
}

namespace {
constexpr char header[] = "BaZhen-Allocation-Exclusions 1";

bool parse_record(const std::string& line, AllocationExclusions& settings) {
    std::istringstream row(line);
    std::string kind, trailing;
    int a{}, b{};
    if (!(row >> kind >> a) || a < 0 || a > UINT16_MAX) return false;
    if (kind == "oath") {
        settings.oath_members.insert(static_cast<std::uint16_t>(a));
    } else {
        if ((kind != "affinity" && kind != "parent") ||
            !(row >> b) || b < 0 || b > UINT16_MAX || a == b) return false;
        auto& pairs = kind == "affinity" ? settings.affinity_pairs : settings.parent_pairs;
        pairs.insert(relation_pair_key(static_cast<std::uint16_t>(a), static_cast<std::uint16_t>(b)));
    }
    return !(row >> trailing);
}
} // namespace

OperationResult load_allocation_settings(const fs::path& path, AllocationExclusions& settings) {
    if (path.empty()) return {false, "无法定位本地分配设置目录。"};
    std::error_code ec;
    if (!fs::exists(path, ec) && !ec) {
        settings = {};
        return {true, {}};
    }
    std::ifstream input(path);
    if (!input) return {false, "无法读取本地分配设置，请检查文件权限。"};
    std::string line;
    AllocationExclusions parsed;
    if (!std::getline(input, line) || line != header) {
        return {false, "本地分配设置格式不正确，原文件已保留。"};
    }
    while (std::getline(input, line)) {
        if (!line.empty() && !parse_record(line, parsed)) {
            return {false, "本地分配设置含有无效记录，原文件已保留。"};
        }
    }
    if (input.bad()) return {false, "读取本地分配设置失败。"};
    settings = std::move(parsed);
    return {true, {}};
}

OperationResult save_allocation_settings(const fs::path& path, const AllocationExclusions& settings) {
    if (path.empty()) return {false, "无法定位本地分配设置目录。"};
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    if (ec) return {false, "无法创建本地分配设置目录。"};

    // 先完整写入同目录的临时文件，关闭成功后再替换，失败时保留上一版。
    auto temp = path;
    temp += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream out(temp, std::ios::trunc);
    if (!out) return {false, "无法写入本地分配设置，请检查目录权限。"};
    out << header << '\n';
    for (auto id : std::set<std::uint16_t>(settings.oath_members.begin(), settings.oath_members.end()))
        out << "oath " << id << '\n';
    const auto write_pairs = [&](const char* name, const auto& pairs) {
        for (auto key : std::set<std::uint32_t>(pairs.begin(), pairs.end()))
            out << name << ' ' << (key >> 16) << ' ' << (key & 0xffff) << '\n';
    };
    write_pairs("affinity", settings.affinity_pairs);
    write_pairs("parent", settings.parent_pairs);
    out.close();
    if (!out || !MoveFileExW(temp.c_str(), path.c_str(),
                             MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fs::remove(temp, ec);
        return {false, "保存分配设置失败，本次更改未生效。"};
    }
    return {true, {}};
}

} // namespace bazhen
