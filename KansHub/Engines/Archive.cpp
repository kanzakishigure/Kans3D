#include <fstream>
#include "Kans3D/Project/ProjectFile.h"
#include "Internal.h"
#include "Paths.h"
#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES
#define MINIZ_NO_DEFLATE_APIS
#define MINIZ_NO_STDIO
#include <miniz.h>

namespace Kans::Hub
{
    namespace
    {
        struct Reader
        {
            mz_zip_archive Zip {};
            std::ifstream  Input;

            explicit Reader(const fs::path& path) : Input(path, std::ios::binary)
            {
                Zip.m_pIO_opaque = &Input;
                Zip.m_pRead      = [](void* opaque, mz_uint64 offset, void* buffer, size_t count) -> size_t {
                    auto& input = *static_cast<std::ifstream*>(opaque);
                    input.seekg(std::streamoff(offset));
                    input.read(static_cast<char*>(buffer), std::streamsize(count));
                    return size_t(input.gcount());
                };
                if (!Input || !mz_zip_reader_init(&Zip, fs::file_size(path), 0))
                    throw Error(Code::Invalid, "Cannot read ZIP " + path.u8string());
            }
            ~Reader() { mz_zip_reader_end(&Zip); }

            fs::path Name(mz_uint index)
            {
                auto        count = mz_zip_reader_get_filename(&Zip, index, nullptr, 0);
                std::string name(count, '\0');
                if (count <= 1 || mz_zip_reader_get_filename(&Zip, index, name.data(), count) != count)
                    throw Error(Code::Invalid, "Invalid ZIP filename");
                name.pop_back();
                if (name.back() == '/')
                    name.pop_back();
                auto path = fs::u8path(name);
                if (path.empty() || path.has_root_path() || name.find('\\') != std::string::npos)
                    throw Error(Code::Invalid, "Unsafe ZIP path " + name);
                for (const auto& component : path)
                    if (!IsValidProjectName(component.u8string()))
                        throw Error(Code::Invalid, "Unsafe ZIP filename " + name);
                return path;
            }
        };

        struct Writer
        {
            std::ofstream      Output;
            ContentHasher      Hash;
            const Callback&    Report;
            Progress           Status;
            std::exception_ptr Failure;
            Writer(const fs::path& path, uint64_t total, const Callback& report) :
                Output(path, std::ios::binary), Report(report), Status {"unpack", path.u8string(), 0, total}
            {
                if (!Output)
                    throw Error(Code::Io, "Cannot create " + Status.File);
            }

            static size_t Append(void* opaque, mz_uint64 offset, const void* buffer, size_t count)
            {
                auto& writer = *static_cast<Writer*>(opaque);
                auto& status = writer.Status;
                try
                {
                    if (offset != status.Bytes || count > status.Total - offset)
                        throw Error(Code::Invalid, "Invalid ZIP length for " + status.File);
                    if (!writer.Output.write(static_cast<const char*>(buffer), std::streamsize(count)))
                        throw Error(Code::Io, "Cannot unpack " + status.File);
                    writer.Hash.Update(buffer, count);
                    status.Bytes += count;
                    Notify(writer.Report, status);
                    return count;
                }
                catch (...)
                {
                    writer.Failure = std::current_exception();
                    return 0;
                }
            }
        };
    } // namespace

    void Extract(const fs::path& archive, const fs::path& stage, uint64_t unpacked, Json& files, const Callback& report)
    {
        Reader reader(archive);
        for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&reader.Zip); ++i)
        {
            mz_zip_archive_file_stat entry {};
            if (!mz_zip_reader_file_stat(&reader.Zip, i, &entry) || entry.m_is_encrypted ||
                ((entry.m_external_attr >> 16) & 0170000) == 0120000 || entry.m_uncomp_size > unpacked)
                throw Error(Code::Invalid, "Unsupported ZIP entry or incorrect size in " + archive.u8string());
            auto name = reader.Name(i);
            auto path = Absolute(stage / name);
            if (entry.m_is_directory)
            {
                fs::create_directories(path);
                continue;
            }
            Notify(report, {"unpack", path.u8string(), 0, entry.m_uncomp_size});
            fs::create_directories(path.parent_path());
            if (fs::exists(path))
                throw Error(Code::Invalid, "Duplicate ZIP file " + name.u8string());
            Writer writer(path, entry.m_uncomp_size, report);
            auto   ok = mz_zip_reader_extract_to_callback(&reader.Zip, i, Writer::Append, &writer, 0);
            if (writer.Failure)
                std::rethrow_exception(writer.Failure);
            writer.Output.close();
            if (!writer.Output)
                throw Error(Code::Io, "Cannot finish " + path.u8string());
            if (!ok || writer.Status.Bytes != entry.m_uncomp_size)
                throw Error(Code::Invalid, "Damaged ZIP entry " + name.u8string());
#ifndef _WIN32
            if ((entry.m_external_attr >> 16) & 0111)
                fs::permissions(path, fs::perms::owner_exec, fs::perm_options::add);
#endif
            files[name.generic_u8string()] = {{"size", entry.m_uncomp_size}, {"sha256", writer.Hash.Finish()}};
            unpacked -= entry.m_uncomp_size;
        }
        if (unpacked)
            throw Error(Code::Invalid, "Unpacked size does not match " + archive.u8string());
    }
} // namespace Kans::Hub
