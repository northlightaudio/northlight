#pragma once

#include <juce_core/juce_core.h>

namespace northlight::hosting
{

// The library to load for a .clap. On Windows and Linux the .clap is the library; on
// macOS it is a bundle, with the library in Contents/MacOS: the one named after the
// bundle, or the only one there. A bundle without either gives a file that does not
// exist, so loading it fails like any other missing library. The plugin's entry point
// is still told the .clap's own path, as CLAP asks.
inline juce::File clapLibrary(const juce::File& clap)
{
    if (!clap.isDirectory())
        return clap;
    const auto folder = clap.getChildFile("Contents").getChildFile("MacOS");
    const auto named = folder.getChildFile(clap.getFileNameWithoutExtension());
    if (named.existsAsFile())
        return named;
    const auto files = folder.findChildFiles(juce::File::findFiles | juce::File::ignoreHiddenFiles, false);
    return files.size() == 1 ? files.getFirst() : named;
}

// Every .clap under `folder`, bundles included, without looking inside a bundle.
inline juce::StringArray findClaps(const juce::File& folder)
{
    juce::StringArray found;
    for (const auto& file : folder.findChildFiles(juce::File::findFilesAndDirectories, false))
    {
        const bool isFolder = file.isDirectory();
        // Only a bundle's Contents makes a folder named .clap a plugin: on Windows such
        // a folder can hold the plugin instead.
        if (file.hasFileExtension("clap") && (!isFolder || file.getChildFile("Contents").isDirectory()))
            found.add(file.getFullPathName());
        else if (isFolder && !file.isSymbolicLink())
            found.addArray(findClaps(file));
    }
    return found;
}

} // namespace northlight::hosting
