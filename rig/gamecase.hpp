// SPDX-License-Identifier: GPL-3.0-or-later
//
// Recorded game case replay (`rig gamecase`) and corpus driver compile check
// (`rig gamecompile`). Split out of main.cpp so incremental rig builds stay
// fast and multi-pass command-list replay has a clean home.
#pragma once

#include "vk.hpp"

#include <string>

namespace rig {

int gamecase(Context& ctx, const std::string& dir);
int gamecompile(Context& ctx, const std::string& dir);
int framebarrier(Context& ctx, const std::string& ops_path);
int framepasses(Context& ctx, const std::string& ops_path);
int gamesamplers(Context& ctx, const std::string& samplers_path);

} // namespace rig
