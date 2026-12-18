#pragma once

#include "game_memory.hpp"

#include <filesystem>

namespace bazhen {

std::filesystem::path allocation_settings_path();
OperationResult load_allocation_settings(const std::filesystem::path& path,
                                         AllocationExclusions& settings);
OperationResult save_allocation_settings(const std::filesystem::path& path,
                                         const AllocationExclusions& settings);

} // namespace bazhen
