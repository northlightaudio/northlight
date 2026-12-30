#include "hosting/ClapBundle.h"

#include <catch2/catch_test_macros.hpp>

using namespace northlight;

namespace
{
struct TempFolder
{
    TempFolder() { REQUIRE(folder.createDirectory().wasOk()); }
    ~TempFolder() { folder.deleteRecursively(); }

    juce::File add(const juce::String& path) const
    {
        const auto file = folder.getChildFile(path);
        REQUIRE(file.create().wasOk());
        return file;
    }

    juce::File folder = juce::File::createTempFile("claps");
};
} // namespace

TEST_CASE("A .clap file is its own library, and a bundle's is inside it", "[hosting][clap]")
{
    const TempFolder temp;
    const auto flat = temp.add("Flat.clap");
    CHECK(hosting::clapLibrary(flat) == flat);

    const auto named = temp.add("Named.clap/Contents/MacOS/Named");
    temp.add("Named.clap/Contents/MacOS/helper");
    CHECK(hosting::clapLibrary(temp.folder.getChildFile("Named.clap")) == named);

    const auto other = temp.add("Renamed.clap/Contents/MacOS/Original");
    CHECK(hosting::clapLibrary(temp.folder.getChildFile("Renamed.clap")) == other);

    temp.add("Empty.clap/Contents/Info.plist");
    CHECK_FALSE(hosting::clapLibrary(temp.folder.getChildFile("Empty.clap")).exists());
}

TEST_CASE("Looking for CLAP plugins finds files and bundles, but nothing inside a bundle", "[hosting][clap]")
{
    const TempFolder temp;
    const auto flat = temp.add("Vendor/Flat.clap");
    temp.add("Bundle.clap/Contents/MacOS/Bundle.clap");
    const auto inFolder = temp.add("Folder.clap/Folder.clap"); // a plain folder with the name
    temp.add("notes.txt");

    auto found = hosting::findClaps(temp.folder);
    CHECK(found.size() == 3);
    CHECK(found.contains(flat.getFullPathName()));
    CHECK(found.contains(temp.folder.getChildFile("Bundle.clap").getFullPathName()));
    CHECK(found.contains(inFolder.getFullPathName()));
    CHECK(hosting::findClaps(temp.folder.getChildFile("missing")).isEmpty());
}
