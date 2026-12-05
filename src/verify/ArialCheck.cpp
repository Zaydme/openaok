#include "verify/Harness.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>
#include <vector>

#include "rendering/Text.h"

namespace Verify {

namespace {

namespace fs = std::filesystem;

// An empty file at `path`, its folders made.
void Touch(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream(path).put('\0');
}

bool Is(const std::string& found, const fs::path& want) {
    return !found.empty() && fs::path(found) == want;
}

} // namespace

// Arial's files are found in the folders the systems keep fonts in, through
// their subfolders, their names compared in any case: Arch Linux's
// TTF/Arial.TTF and TTF/Arialbd.TTF, macOS's "Arial Bold.ttf". Arial is taken
// over Liberation Sans wherever each lies, and the first folder's Arial over a
// later one's; Liberation Sans stands in when there is no Arial; an Arial
// with no bold file has none; folders that do not exist are passed over.
bool CheckArial() {
    std::error_code error;
    const fs::path root = fs::temp_directory_path(error) / "openaok-arial-check";
    fs::remove_all(root, error);
    const fs::path liberation = root / "share" / "liberation";
    const fs::path arch = root / "arch" / "TTF";
    const fs::path mac = root / "mac";
    const fs::path later = root / "later";
    const fs::path lone = root / "lone";
    Touch(liberation / "LiberationSans-Regular.ttf");
    Touch(liberation / "LiberationSans-Bold.ttf");
    Touch(arch / "Arial.TTF");
    Touch(arch / "Arialbd.TTF");
    Touch(mac / "Arial.ttf");
    Touch(mac / "Arial Bold.ttf");
    Touch(later / "arial.ttf");
    Touch(lone / "ARIAL.TTF");

    const std::string missing = (root / "none").string();
    const char* verdict = nullptr;
    const auto found = [](const std::vector<fs::path>& folders) {
        std::vector<std::string> names;
        for (const fs::path& folder : folders) names.push_back(folder.string());
        return Rendering::Text::FindArial(names);
    };
    const Rendering::Text::ArialFiles both = found({root / "share", root / "arch"});
    const Rendering::Text::ArialFiles apple = found({mac, later});
    const Rendering::Text::ArialFiles stand_in = found({fs::path(missing), root / "share"});
    const Rendering::Text::ArialFiles no_bold = found({lone, root / "share"});
    const Rendering::Text::ArialFiles none = found({fs::path(missing)});
    if (!Is(both.regular, arch / "Arial.TTF") || !Is(both.bold, arch / "Arialbd.TTF")) {
        verdict = "Arial in a subfolder, named in upper case, is not taken over Liberation Sans";
    } else if (!Is(apple.regular, mac / "Arial.ttf") || !Is(apple.bold, mac / "Arial Bold.ttf")) {
        verdict = "the first folder's Arial, named as macOS names it, is not the one taken";
    } else if (!Is(stand_in.regular, liberation / "LiberationSans-Regular.ttf") ||
               !Is(stand_in.bold, liberation / "LiberationSans-Bold.ttf")) {
        verdict = "Liberation Sans does not stand in for a missing Arial";
    } else if (!Is(no_bold.regular, lone / "ARIAL.TTF") || !no_bold.bold.empty()) {
        verdict = "an Arial with no bold file takes another family's bold";
    } else if (!none.regular.empty() || !none.bold.empty()) {
        verdict = "a folder that does not exist yields a file";
    }
    fs::remove_all(root, error);
    std::printf("arial=%s\n", verdict == nullptr ? "ok" : verdict);
    return verdict == nullptr;
}

} // namespace Verify
