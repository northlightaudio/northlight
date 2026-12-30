#pragma once

#include <juce_core/juce_core.h>

namespace northlight::ui
{

// The assets the build copies for the app (fonts, icons, brand files, renders): beside
// the executable, or in a macOS bundle's Contents/Resources. It does not exist for the
// tests, which run without them.
inline juce::File assetFolder()
{
    const auto folder =
        juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
#if JUCE_MAC
    return folder.getSiblingFile("Resources").getChildFile("assets");
#else
    return folder.getChildFile("assets");
#endif
}

} // namespace northlight::ui
