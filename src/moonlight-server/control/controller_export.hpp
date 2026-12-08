#pragma once

#include <filesystem>
#include <state/data-structures.hpp>

namespace wolf::core::controller_export {
// Optional, host-root-only fd export. Retain the returned owner for the
// lifetime of Wolf; this is intentionally separate from the Wolf UI API.
std::shared_ptr<void> start(const immer::box<state::AppState> &state, const std::filesystem::path &path);
} // namespace wolf::core::controller_export
