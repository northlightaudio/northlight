#pragma once

#include "ui/strip/ModuleCard.h"

#include <memory>

namespace northlight::ui::strip
{

// Haar's editor (screens/plugins.md 7.4k): the drone synth's own face, six wires strung
// across a foggy sea, over its strings, texture, movement, tone, envelope and space.
std::unique_ptr<ModuleCard>
createHaarEditor(const Theme& theme, CardHost& host, core::Id channelId, const core::Insert& insert);

} // namespace northlight::ui::strip
