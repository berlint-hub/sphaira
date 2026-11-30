#pragma once

#include "ui/progress_box.hpp"
#include "fs.hpp"
#include <string_view>

namespace sphaira::archive {

// formats libarchive reads that the minizip based code cannot.
// 7zip is the common one, the others ride along on the same lzma reader.
inline constexpr std::string_view ARCHIVE_EXTENSIONS[] = {
    "7z",
};

// true when the extension is one of the above.
auto IsExtension(std::string_view ext) -> bool;

// extracts every member of the archive at in_path into base_path.
// entries whose path would escape base_path are skipped.
Result ExtractAll(ui::ProgressBox* pbox, fs::Fs* fs, const fs::FsPath& in_path, const fs::FsPath& base_path);

} // namespace sphaira::archive
