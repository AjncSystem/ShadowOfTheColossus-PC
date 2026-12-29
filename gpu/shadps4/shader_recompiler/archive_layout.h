// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "common/types.h"

namespace Shader {
struct Info;
void EstimateArchiveLayout(Info& info);

// Only used by the isolated archive process. The recompiler runs on the
// same worker as the enclosing translation.
struct ArchiveParticleLayout {
    u32 emitter{};
    u32 particle{};
    u32 role{}; // 1 emit, 2 spawn, 3 update
};
inline thread_local ArchiveParticleLayout archive_particle{};
inline thread_local u32 archive_trial{};
inline thread_local u32 archive_extra_trials{};
} // namespace Shader
