#pragma once

#include "ui/progress_box.hpp"
#include "fs.hpp"
#include <string>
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
// on failure, detail carries libarchive's own message, which names the
// unsupported compression method or the broken part of the file.
Result ExtractAll(ui::ProgressBox* pbox, fs::Fs* fs, const fs::FsPath& in_path, const fs::FsPath& base_path, std::string* detail = nullptr);

} // namespace sphaira::archive
