#include "archive_helper.hpp"
#include "log.hpp"
#include "defines.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <sys/stat.h>

#include <vector>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string_view>

namespace sphaira::archive {
namespace {

// libarchive pulls the file in blocks, this is the size of one block.
constexpr u64 ARCHIVE_BUFFER_SIZE = 1024 * 1024;

// the state libarchive keeps between the read callbacks.
struct Reader {
    fs::File file;
    std::vector<u8> buf;
    s64 offset{};
};

auto ReaderOpen(struct archive*, void* client_data) -> int {
    auto reader = static_cast<Reader*>(client_data);
    reader->buf.resize(ARCHIVE_BUFFER_SIZE);
    return ARCHIVE_OK;
}

auto ReaderRead(struct archive*, void* client_data, const void** buff) -> ssize_t {
    auto reader = static_cast<Reader*>(client_data);
    u64 bytes_read{};

    const auto rc = reader->file.Read(reader->offset, reader->buf.data(), reader->buf.size(), FsReadOption_None, &bytes_read);
    if (R_FAILED(rc)) {
        log_write("archive read failed: 0x%04X\n", rc);
        return -1;
    }

    reader->offset += bytes_read;
    *buff = reader->buf.data();
    return bytes_read;
}

auto ReaderSkip(struct archive*, void* client_data, int64_t request) -> int64_t {
    auto reader = static_cast<Reader*>(client_data);
    s64 size{};
    if (R_FAILED(reader->file.GetSize(&size))) {
        return -1;
    }

    const auto skip = std::min<s64>(std::max<s64>(request, 0), size - reader->offset);
    reader->offset += skip;
    return skip;
}

auto ReaderSeek(struct archive*, void* client_data, int64_t offset, int whence) -> int64_t {
    auto reader = static_cast<Reader*>(client_data);
    s64 size{};
    if (R_FAILED(reader->file.GetSize(&size))) {
        return -1;
    }

    s64 base{};
    switch (whence) {
        case SEEK_SET: base = 0; break;
        case SEEK_CUR: base = reader->offset; break;
        case SEEK_END: base = size; break;
        default: return -1;
    }

    const auto next = base + offset;
    if (next < 0 || next > size) {
        return -1;
    }

    // nothing is read ahead, so moving the offset is the whole seek.
    reader->offset = next;
    return next;
}

auto ReaderClose(struct archive*, void*) -> int {
    return ARCHIVE_OK;
}

// refuses anything that would end up outside of the output folder once the
// name is joined onto it, the same rules the github downloader uses.
auto IsSafeArchivePath(std::string_view path) -> bool {
    if (path.empty() || path.front() == '/' || path.size() >= PATH_MAX || path.find('\\') != std::string_view::npos) {
        return false;
    }

    std::size_t offset{};
    while (offset <= path.size()) {
        const auto slash = path.find('/', offset);
        const auto segment = path.substr(offset, slash == std::string_view::npos ? path.size() - offset : slash - offset);
        if (segment == "." || segment == ".." || segment.find(':') != std::string_view::npos
            || std::ranges::any_of(segment, [](unsigned char c){ return c < 0x20 || c == 0x7F; })) {
            return false;
        }
        if (slash == std::string_view::npos) {
            break;
        }
        offset = slash + 1;
    }

    return true;
}

auto GetErrorString(struct archive* a) -> std::string {
    if (const auto str = archive_error_string(a)) {
        return str;
    }
    // libarchive leaves this unset when it could not recognise the file at
    // all, which is what a truncated download or a renamed non-archive is.
    return "the file was not recognised as a supported archive";
}

// keeps libarchive's own message, it names the compression method that is
// missing or the part of the file that is broken.
void SetDetail(std::string* detail, struct archive* a) {
    if (detail) {
        *detail = GetErrorString(a);
    }
}

} // namespace

auto IsExtension(std::string_view ext) -> bool {
    return std::ranges::any_of(ARCHIVE_EXTENSIONS, [ext](auto& e){
        return ext.size() == e.size() && !strncasecmp(ext.data(), e.data(), e.size());
    });
}

Result ExtractAll(ui::ProgressBox* pbox, fs::Fs* fs, const fs::FsPath& in_path, const fs::FsPath& base_path, std::string* detail) {
    auto a = archive_read_new();
    R_UNLESS(a, Result_ArchiveNewFailed);
    ON_SCOPE_EXIT(archive_read_free(a));

    // every format libarchive reads. support_format_all() is deliberately not
    // used: it also enables the program filters, which fork() an external
    // decompressor, and a homebrew process on the switch cannot fork. these
    // are the in-process formats, listing them keeps the filters manual too.
    archive_read_support_format_7zip(a);
    archive_read_support_format_rar(a);
    archive_read_support_format_rar5(a);
    archive_read_support_format_zip(a);
    archive_read_support_format_tar(a);
    archive_read_support_format_xar(a);
    archive_read_support_format_cpio(a);
    archive_read_support_format_iso9660(a);
    archive_read_support_format_ar(a);
    archive_read_support_format_mtree(a);
    archive_read_support_format_raw(a);
    archive_read_support_format_empty(a);

    // gzip, bzip2, xz/lzma, lz4 and zstd are all built into the portlib.
    archive_read_support_filter_gzip(a);
    archive_read_support_filter_bzip2(a);
    archive_read_support_filter_xz(a);
    archive_read_support_filter_lzma(a);
    archive_read_support_filter_lz4(a);
    archive_read_support_filter_zstd(a);
    archive_read_support_filter_compress(a);

    // the archive is read through sphaira's fs, so this also works from every
    // mounted fs (sd, usb, http, ...) and not only the ones libarchive knows.
    Reader reader{};
    R_TRY(fs->OpenFile(in_path, fs::OpenMode_Read, &reader.file));

    R_UNLESS(ARCHIVE_OK == archive_read_set_seek_callback(a, ReaderSeek), Result_ArchiveOpenFailed);

    if (ARCHIVE_OK != archive_read_open2(a, &reader, ReaderOpen, ReaderRead, ReaderSkip, ReaderClose)) {
        log_write("archive open failed: %s\n", GetErrorString(a).c_str());
        SetDetail(detail, a);
        R_THROW(Result_ArchiveOpenFailed);
    }

    for (;;) {
        R_TRY(pbox->ShouldExitResult());

        struct archive_entry* entry{};
        const auto ret = archive_read_next_header(a, &entry);
        if (ret == ARCHIVE_EOF) {
            break;
        } else if (ret < ARCHIVE_WARN) {
            log_write("archive read header failed: %s\n", GetErrorString(a).c_str());
            SetDetail(detail, a);
            R_THROW(Result_ArchiveReadHeaderFailed);
        } else if (ret == ARCHIVE_WARN) {
            log_write("archive read header warning: %s\n", GetErrorString(a).c_str());
        }

        const auto raw_name = archive_entry_pathname(entry);
        if (!raw_name) {
            continue;
        }

        const std::string_view name{raw_name};
        if (!IsSafeArchivePath(name)) {
            log_write("skipping unsafe archive entry: %s\n", raw_name);
            continue;
        }

        // only files and folders are extracted, links and devices have no
        // meaning on the sd card. formats that store no type are files.
        const auto file_type = archive_entry_filetype(entry);
        const bool is_dir = file_type ? S_ISDIR(file_type) : (name.back() == '/');
        if (file_type && !S_ISDIR(file_type) && !S_ISREG(file_type)) {
            log_write("skipping non regular archive entry: %s type: %u\n", raw_name, file_type);
            continue;
        }

        auto path = fs::AppendPath(base_path, fs::FsPath{name});
        if (is_dir) {
            Result rc;
            if (R_FAILED(rc = fs->CreateDirectoryRecursively(path)) && rc != FsError_PathAlreadyExists) {
                log_write("failed to create folder: %s 0x%04X\n", path.s, rc);
                R_THROW(rc);
            }
            continue;
        }

        pbox->NewTransfer(std::string{name});

        // 7zip stores the size of every member in the header, so the progress
        // is sized per file. -1 means the size was not set.
        const auto entry_size = archive_entry_size_is_set(entry) ? std::max<s64>(archive_entry_size(entry), 0) : -1;

        Result rc;
        if (R_FAILED(rc = fs->CreateDirectoryRecursivelyWithPath(path)) && rc != FsError_PathAlreadyExists) {
            log_write("failed to create folder: %s 0x%04X\n", path.s, rc);
            R_THROW(rc);
        }

        if (R_FAILED(rc = fs->CreateFile(path, std::max<s64>(entry_size, 0), 0)) && rc != FsError_PathAlreadyExists) {
            log_write("failed to create file: %s 0x%04X\n", path.s, rc);
            R_THROW(rc);
        }

        fs::File f;
        R_TRY(fs->OpenFile(path, fs::OpenMode_Write, &f));

        // when overwriting, the old file may be larger than the new one.
        if (rc == FsError_PathAlreadyExists) {
            R_TRY(f.SetSize(0));
        }

        s64 offset{};
        std::vector<u8> buf(ARCHIVE_BUFFER_SIZE);

        for (;;) {
            R_TRY(pbox->ShouldExitResult());

            const auto bytes_read = archive_read_data(a, buf.data(), buf.size());
            if (bytes_read < 0) {
                log_write("archive read data failed: %s entry: %s\n", GetErrorString(a).c_str(), raw_name);
                SetDetail(detail, a);
                R_THROW(Result_ArchiveReadDataFailed);
            } else if (bytes_read == 0) {
                break;
            }

            R_TRY(f.Write(offset, buf.data(), bytes_read, FsWriteOption_None));
            offset += bytes_read;

            if (entry_size >= 0) {
                pbox->UpdateTransfer(std::min<s64>(offset, entry_size), entry_size);
            }
        }

        log_write("extracted %s (%lld bytes)\n", raw_name, offset);
    }

    R_SUCCEED();
}

} // namespace sphaira::archive
