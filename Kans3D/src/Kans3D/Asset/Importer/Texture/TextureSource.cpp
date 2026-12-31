#include "kspch.h"
#include "TextureSource.h"
#include "Kans3D/Asset/Product/TextureProduct.h"
#include "Kans3D/Asset/Runtime/TextureBlocks.h"
#include "Kans3D/Asset/Storage/ProductFiles.h"
#include "CubeLutSource.h"

#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <string_view>

namespace
{
    bool IsCubeSourceFile(const std::filesystem::path& file)
    {
        auto extension = file.extension().u8string();
        for (auto& c : extension)
            c = char(std::tolower(static_cast<unsigned char>(c)));
        return extension == ".cube";
    }
    constexpr size_t    DecoderBudget = size_t(1024) * 1024 * 1024;
    thread_local size_t decoderBytes  = 0;
    struct alignas(std::max_align_t) AllocationHeader
    {
        size_t Size;
    };
    void* ImageAllocate(size_t size)
    {
        if (size > DecoderBudget - decoderBytes ||
            size > (std::numeric_limits<size_t>::max)() - sizeof(AllocationHeader))
            return nullptr;
        auto* header = static_cast<AllocationHeader*>(std::malloc(sizeof(AllocationHeader) + size));
        if (!header)
            return nullptr;
        header->Size = size;
        decoderBytes += size;
        return header + 1;
    }
    void ImageFree(void* pointer)
    {
        if (!pointer)
            return;
        auto* header = static_cast<AllocationHeader*>(pointer) - 1;
        decoderBytes -= header->Size;
        std::free(header);
    }
    void* ImageResize(void* pointer, size_t size)
    {
        if (!pointer)
            return ImageAllocate(size);
        auto*        previous = static_cast<AllocationHeader*>(pointer) - 1;
        const size_t oldSize  = previous->Size;
        if (size > DecoderBudget - (decoderBytes - oldSize) ||
            size > (std::numeric_limits<size_t>::max)() - sizeof(AllocationHeader))
            return nullptr;
        auto* next = static_cast<AllocationHeader*>(std::realloc(previous, sizeof(AllocationHeader) + size));
        if (!next)
            return nullptr;
        next->Size   = size;
        decoderBytes = decoderBytes - oldSize + size;
        return next + 1;
    }
} // namespace

// Private linkage is essential: legacy callers mutate the public stb decoder.
// Do not call any stb configuration setters in this translation unit.
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_TGA
#define STBI_ONLY_HDR
#define STBI_MAX_DIMENSIONS 16384
#define STBI_MALLOC(size) ImageAllocate(size)
#define STBI_REALLOC_SIZED(pointer, oldSize, size) ImageResize(pointer, size)
#define STBI_FREE(pointer) ImageFree(pointer)
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <stb_image.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

namespace Kans
{
    namespace
    {
        constexpr uint64_t SourceBudget = 256 * 1024 * 1024;
        constexpr uint64_t PixelBudget  = 512 * 1024 * 1024 - 48;

        uint32_t Big32(const unsigned char* data)
        {
            return uint32_t(data[0]) << 24 | uint32_t(data[1]) << 16 | uint32_t(data[2]) << 8 | data[3];
        }
        uint32_t PngCRC(const unsigned char* data, size_t size)
        {
            static const auto table = [] {
                std::array<uint32_t, 256> result {};
                for (uint32_t i = 0; i < result.size(); ++i)
                {
                    uint32_t value = i;
                    for (unsigned bit = 0; bit < 8; ++bit)
                        value = (value >> 1) ^ ((value & 1) ? 0xedb88320u : 0u);
                    result[i] = value;
                }
                return result;
            }();
            uint32_t crc = 0xffffffffu;
            for (size_t i = 0; i < size; ++i)
                crc = table[(crc ^ data[i]) & 255] ^ (crc >> 8);
            return crc ^ 0xffffffffu;
        }

        std::variant<std::monostate, AssetError> CheckExif(const unsigned char* data, size_t size)
        {
            if (size < 8 || !((data[0] == 'I' && data[1] == 'I') || (data[0] == 'M' && data[1] == 'M')))
                return AssetError {AssetErrorCode::InvalidData, "Malformed image EXIF header"};
            const bool little = data[0] == 'I';
            const auto read16 = [&](size_t at) {
                return little ? uint16_t(data[at] | uint16_t(data[at + 1]) << 8) :
                                uint16_t(uint16_t(data[at]) << 8 | data[at + 1]);
            };
            const auto read32 = [&](size_t at) {
                return little ? uint32_t(read16(at)) | uint32_t(read16(at + 2)) << 16 :
                                uint32_t(read16(at)) << 16 | read16(at + 2);
            };
            if (read16(2) != 42)
                return AssetError {AssetErrorCode::InvalidData, "Malformed image EXIF signature"};
            const uint32_t offset = read32(4);
            if (offset > size - 2)
                return AssetError {AssetErrorCode::InvalidData, "Malformed image EXIF directory"};
            const size_t count = read16(offset);
            if (count > (size - offset - 2) / 12)
                return AssetError {AssetErrorCode::InvalidData, "Truncated image EXIF entries"};
            for (size_t i = 0; i < count; ++i)
            {
                const size_t at = offset + 2 + i * 12;
                if (read16(at) != 274)
                    continue;
                if (read16(at + 2) != 3 || read32(at + 4) != 1)
                    return AssetError {AssetErrorCode::InvalidData, "Malformed EXIF orientation"};
                if (read16(at + 8) != 1)
                    return AssetError {AssetErrorCode::NotImplemented,
                                       "EXIF rotation/reflection import is not supported"};
            }
            return std::monostate {};
        }

        struct TextureMetadata
        {
            std::optional<TextureColorSpace> Space;
            std::string                      Warning;
        };

        TextureMetadata IgnoredIccProfile(const std::string& kind)
        {
            return {{}, "Embedded ICC profile (" + kind + ") was ignored. No color conversion was performed."};
        }

        uint16_t IccUInt16(const char* data) { return uint16_t((uint16_t(uint8_t(data[0])) << 8) | uint8_t(data[1])); }

        uint32_t Big32(const char* data) { return Big32(reinterpret_cast<const unsigned char*>(data)); }

        double IccFixed(const char* data)
        {
            const auto value = Big32(data);
            // ICC s15Fixed16 is signed two's complement, including on big-endian hosts.
            return value < 0x80000000u ? value / 65536.0 : (double(value) - 4294967296.0) / 65536.0;
        }

        enum class IccCurve
        {
            Invalid,
            Other,
            Linear,
            SRGB
        };

        IccCurve ClassifyIccGamma(double gamma)
        {
            if (gamma <= 0.0)
                return IccCurve::Invalid;
            if (std::abs(gamma - 1.0) <= 0.01)
                return IccCurve::Linear;
            return std::abs(gamma - 2.2) <= 0.05 ? IccCurve::SRGB : IccCurve::Other;
        }

        template<typename Sample>
        IccCurve ClassifyIccSamples(size_t count, const Sample& sample)
        {
            constexpr double tolerance = 0.006;
            bool             linear = true, srgb = true, gamma22 = true;
            for (size_t i = 0; i < count; ++i)
            {
                const double x = double(i) / double(count - 1);
                const double y = sample(i, x);
                if (!std::isfinite(y))
                    return IccCurve::Invalid;
                linear = linear && std::abs(y - x) <= tolerance;
                srgb =
                    srgb && std::abs(y - (x <= 0.04045 ? x / 12.92 : std::pow((x + 0.055) / 1.055, 2.4))) <= tolerance;
                gamma22 = gamma22 && std::abs(y - std::pow(x, 2.2)) <= tolerance;
                if (!linear && !srgb && !gamma22)
                    return IccCurve::Other;
            }
            return linear ? IccCurve::Linear : IccCurve::SRGB;
        }

        IccCurve ReadIccCurve(std::string_view tag)
        {
            if (tag.size() < 12)
                return IccCurve::Invalid;
            if (tag.substr(0, 4) == "curv")
            {
                const auto count = Big32(tag.data() + 8);
                if (count > (tag.size() - 12) / 2)
                    return IccCurve::Invalid;
                if (count == 0)
                    return IccCurve::Linear;
                if (count == 1)
                    return ClassifyIccGamma(IccUInt16(tag.data() + 12) / 256.0);
                // Check every stored knot. Also sample the segments of short tables,
                // whose endpoints alone can fit both a linear and a nonlinear curve.
                const size_t subdivisions = count < 257 ? 256 / (count - 1) + 1 : 1;
                return ClassifyIccSamples((count - 1) * subdivisions + 1, [tag, count, subdivisions](size_t i, double) {
                    const size_t index = i / subdivisions;
                    const auto   first = IccUInt16(tag.data() + 12 + index * 2);
                    if (i % subdivisions == 0 || index + 1 == count)
                        return first / 65535.0;
                    const auto next = IccUInt16(tag.data() + 14 + index * 2);
                    return (first + (double(next) - first) * double(i % subdivisions) / double(subdivisions)) / 65535.0;
                });
            }
            if (tag.substr(0, 4) != "para")
                return IccCurve::Invalid;
            constexpr std::array<size_t, 5> parameterCounts {1, 3, 4, 5, 7};
            const auto                      type = IccUInt16(tag.data() + 8);
            if (type >= parameterCounts.size() || parameterCounts[type] > (tag.size() - 12) / 4)
                return IccCurve::Invalid;
            std::array<double, 7> parameters {};
            for (size_t i = 0; i < parameterCounts[type]; ++i)
                parameters[i] = IccFixed(tag.data() + 12 + i * 4);
            if (type == 0)
                return ClassifyIccGamma(parameters[0]);
            if (parameters[0] <= 0.0 || parameters[1] <= 0.0)
                return IccCurve::Invalid;
            return ClassifyIccSamples(257, [type, parameters](size_t, double x) {
                const auto& [g, a, b, c, d, e, f] = parameters;
                if (type <= 2)
                {
                    const double offset = type == 2 ? c : 0.0;
                    return std::clamp((x >= -b / a ? std::pow((std::max)(0.0, a * x + b), g) : 0.0) + offset, 0.0, 1.0);
                }
                return std::clamp(x >= d ? std::pow(a * x + b, g) + e : c * x + f, 0.0, 1.0);
            });
        }

        using IccXYZ = std::array<double, 3>;

        std::optional<IccXYZ> ReadIccXYZ(std::string_view tag)
        {
            if (tag.size() < 20 || tag.substr(0, 4) != "XYZ ")
                return std::nullopt;
            return IccXYZ {IccFixed(tag.data() + 8), IccFixed(tag.data() + 12), IccFixed(tag.data() + 16)};
        }

        bool MatchesIccXYZ(const IccXYZ& value, const IccXYZ& reference)
        {
            // Allow for fixed-point rounding and small differences in chromatic adaptation.
            constexpr double tolerance = 0.005;
            for (size_t i = 0; i < value.size(); ++i)
                if (std::abs(value[i] - reference[i]) > tolerance)
                    return false;
            return true;
        }

        void AppendIccCodePoint(std::string& text, uint32_t codePoint)
        {
            if (codePoint < 0x20 || codePoint == 0x7f)
                return;
            if (codePoint < 0x80)
                text += char(codePoint);
            else if (codePoint < 0x800)
            {
                text += char(0xc0 | (codePoint >> 6));
                text += char(0x80 | (codePoint & 63));
            }
            else
            {
                if (codePoint >= 0x10000)
                    text += char(0xf0 | (codePoint >> 18));
                text += char((codePoint < 0x10000 ? 0xe0 : 0x80) | ((codePoint >> 12) & 63));
                text += char(0x80 | ((codePoint >> 6) & 63));
                text += char(0x80 | (codePoint & 63));
            }
        }

        std::optional<std::string> IccDescription(std::string_view tag)
        {
            constexpr size_t descriptionLimit = 128;
            std::string      name;
            if (tag.empty())
                return name;
            if (tag.size() >= 12 && tag.substr(0, 4) == "desc")
            {
                const auto size = Big32(tag.data() + 8);
                if (size == 0 || size > tag.size() - 12 || tag[12 + size - 1] != '\0')
                    return std::nullopt;
                for (const unsigned char c : tag.substr(12, (std::min)(descriptionLimit, size_t(size - 1))))
                    AppendIccCodePoint(name, c);
                return name;
            }
            if (tag.size() < 16 || tag.substr(0, 4) != "mluc" || Big32(tag.data() + 12) != 12)
                return std::nullopt;
            const auto count = Big32(tag.data() + 8);
            if (count > (tag.size() - 16) / 12)
                return std::nullopt;
            const size_t     recordsEnd = 16 + size_t(count) * 12;
            std::string_view label;
            bool             english = false;
            for (size_t at = 16; at < recordsEnd; at += 12)
            {
                const auto length = Big32(tag.data() + at + 4);
                const auto offset = Big32(tag.data() + at + 8);
                if (offset < recordsEnd || offset > tag.size() || length > tag.size() - offset || length % 2 != 0)
                    return std::nullopt;
                if (length && (label.empty() || (!english && tag.substr(at, 2) == "en")))
                {
                    label   = tag.substr(offset, length);
                    english = tag.substr(at, 2) == "en";
                }
            }
            for (size_t at = 0; at < label.size() && at < descriptionLimit * 2; at += 2)
            {
                uint32_t cp = IccUInt16(label.data() + at);
                if (cp >= 0xd800 && cp <= 0xdbff && label.size() - at >= 4)
                {
                    const uint32_t trailing = IccUInt16(label.data() + at + 2);
                    if (trailing >= 0xdc00 && trailing <= 0xdfff)
                    {
                        cp = 0x10000 + ((cp - 0xd800) << 10) + trailing - 0xdc00;
                        at += 2;
                    }
                }
                AppendIccCodePoint(name, cp >= 0xd800 && cp <= 0xdfff ? 0xfffd : cp);
            }
            return name;
        }

        TextureMetadata ReadIccProfile(std::string_view profile)
        {
            const auto       malformed      = [] { return IgnoredIccProfile("malformed or truncated"); };
            constexpr size_t directoryStart = 132;
            if (profile.size() < directoryStart || Big32(profile.data()) != profile.size() ||
                profile.substr(36, 4) != "acsp")
                return malformed();
            const auto count = Big32(profile.data() + 128);
            if (count > (profile.size() - directoryStart) / 12)
                return malformed();
            const size_t directoryEnd = directoryStart + size_t(count) * 12;
            enum Tag
            {
                RedXYZ,
                GreenXYZ,
                BlueXYZ,
                WhiteXYZ,
                Adaptation,
                RedTRC,
                GreenTRC,
                BlueTRC,
                GrayTRC,
                Desc
            };
            constexpr std::array<std::string_view, 10> signatures {
                "rXYZ", "gXYZ", "bXYZ", "wtpt", "chad", "rTRC", "gTRC", "bTRC", "kTRC", "desc"};
            std::array<std::string_view, signatures.size()> tags {};
            for (size_t at = directoryStart; at < directoryEnd; at += 12)
            {
                const auto offset = Big32(profile.data() + at + 4);
                const auto size   = Big32(profile.data() + at + 8);
                if (offset < directoryEnd || offset > profile.size() || size < 8 || size > profile.size() - offset)
                    return malformed();
                const auto found = std::find(signatures.begin(), signatures.end(), profile.substr(at, 4));
                if (found != signatures.end())
                {
                    auto& tag = tags[size_t(found - signatures.begin())];
                    if (!tag.empty())
                        return malformed();
                    tag = profile.substr(offset, size);
                }
            }

            const auto deviceSpace = profile.substr(16, 4);
            const auto pcs         = profile.substr(20, 4);
            const auto description = IccDescription(tags[Desc]);
            if (!description)
                return malformed();
            const std::string kind        = !description->empty() ? *description :
                                            deviceSpace == "RGB " ? "RGB" :
                                            deviceSpace == "GRAY" ? "Gray" :
                                            deviceSpace == "CMYK" ? "CMYK" :
                                                                    "unsupported color space";
            const auto        invalidTags = [&kind] { return IgnoredIccProfile("malformed or truncated " + kind); };
            if (deviceSpace == "GRAY" && (pcs == "XYZ " || pcs == "Lab "))
            {
                if (tags[GrayTRC].empty())
                    return IgnoredIccProfile(kind);
                const auto curve = ReadIccCurve(tags[GrayTRC]);
                if (curve == IccCurve::Invalid)
                    return invalidTags();
                if (curve == IccCurve::SRGB)
                    return {TextureColorSpace::SRGB, {}};
                return IgnoredIccProfile(kind);
            }
            if (deviceSpace != "RGB " || pcs != "XYZ ")
                return IgnoredIccProfile(kind);

            const auto              white = ReadIccXYZ(tags[WhiteXYZ]);
            std::array<IccXYZ, 3>   colorants {};
            std::array<IccCurve, 3> curves {};
            for (size_t channel = 0; channel < colorants.size(); ++channel)
            {
                // Other ICC profile types can describe RGB with a LUT instead of matrix/TRC tags.
                if (tags[RedXYZ + channel].empty() || tags[RedTRC + channel].empty())
                    return IgnoredIccProfile(kind);
                const auto xyz  = ReadIccXYZ(tags[RedXYZ + channel]);
                curves[channel] = ReadIccCurve(tags[RedTRC + channel]);
                if (!xyz || curves[channel] == IccCurve::Invalid)
                    return invalidTags();
                colorants[channel] = *xyz;
            }
            if (!white)
                return invalidTags();

            constexpr std::array<IccXYZ, 3> srgbD50 {
                {{0.43607, 0.22249, 0.01392}, {0.38506, 0.71689, 0.09708}, {0.14308, 0.06062, 0.71410}}};
            constexpr IccXYZ d50 {0.9642, 1.0, 0.8249};
            constexpr IccXYZ d65 {0.95047, 1.0, 1.08883};
            const auto       matchesSrgb = [&srgbD50](const auto& xyz) {
                return std::equal(xyz.begin(), xyz.end(), srgbD50.begin(), MatchesIccXYZ);
            };
            bool matching = matchesSrgb(colorants) && (MatchesIccXYZ(*white, d50) || MatchesIccXYZ(*white, d65));
            if (!tags[Adaptation].empty())
            {
                const auto chad = tags[Adaptation];
                if (chad.size() < 44 || chad.substr(0, 4) != "sf32")
                    return invalidTags();
                if (!matching)
                {
                    // Some profiles store native XYZ values alongside their adaptation matrix.
                    const auto adapt = [chad](const IccXYZ& xyz) {
                        IccXYZ result {};
                        for (size_t y = 0; y < 3; ++y)
                            for (size_t x = 0; x < 3; ++x)
                                result[y] += IccFixed(chad.data() + 8 + (y * 3 + x) * 4) * xyz[x];
                        return result;
                    };
                    for (auto& xyz : colorants)
                        xyz = adapt(xyz);
                    matching =
                        matchesSrgb(colorants) && (MatchesIccXYZ(*white, d50) || MatchesIccXYZ(adapt(*white), d50));
                }
            }
            if (matching && curves[0] == curves[1] && curves[0] == curves[2])
            {
                if (curves[0] == IccCurve::Linear)
                    return {TextureColorSpace::Linear, {}};
                if (curves[0] == IccCurve::SRGB)
                    return {TextureColorSpace::SRGB, {}};
            }
            return IgnoredIccProfile(kind);
        }

        TextureMetadata ReadPngIccProfile(std::string_view chunk)
        {
            const auto   malformed = [] { return IgnoredIccProfile("malformed or truncated"); };
            const size_t separator = chunk.find('\0');
            if (separator == std::string_view::npos || separator == 0 || separator > 79 ||
                chunk.size() - separator < 8 || chunk[separator + 1] != 0)
                return malformed();
            const auto compressed = chunk.substr(separator + 2);
            // Bound inflation independently of the raster. The limit also covers the
            // largest profile that can fit in JPEG's 255 ICC APP2 segments.
            constexpr int profileBudget = 16 * 1024 * 1024;
            auto          profile       = std::unique_ptr<char[]>(new char[profileBudget]);
            const int     length        = stbi_zlib_decode_buffer(
                profile.get(), profileBudget, compressed.data(), static_cast<int>(compressed.size()));
            if (length < 0)
                return malformed();
            // stb's inflate does not verify the zlib Adler-32 trailer.
            uint32_t a = 1, b = 0;
            for (int i = 0; i < length; ++i)
            {
                a = (a + uint8_t(profile[i])) % 65521u;
                b = (b + a) % 65521u;
            }
            if ((b << 16 | a) != Big32(compressed.data() + compressed.size() - 4))
                return malformed();
            return ReadIccProfile({profile.get(), size_t(length)});
        }

        struct JpegIccProfile
        {
            std::array<std::string_view, 255> Parts {};
            size_t                            Count     = 0;
            size_t                            Received  = 0;
            size_t                            Size      = 0;
            bool                              Malformed = false;

            void Add(std::string_view segment)
            {
                if (segment.size() <= 14)
                {
                    Malformed = true;
                    return;
                }
                const size_t sequence = uint8_t(segment[12]);
                const size_t count    = uint8_t(segment[13]);
                if (sequence == 0 || sequence > count || (Count != 0 && Count != count) || !Parts[sequence - 1].empty())
                {
                    Malformed = true;
                    return;
                }
                Count = count;
                ++Received;
                Parts[sequence - 1] = segment.substr(14);
                Size += segment.size() - 14;
            }

            TextureMetadata Read() const
            {
                if (Malformed || Received != Count)
                    return IgnoredIccProfile("malformed or truncated JPEG segments");
                if (Count == 0)
                    return {};
                if (Count == 1)
                    return ReadIccProfile(Parts[0]);
                std::string joined;
                joined.reserve(Size);
                for (size_t i = 0; i < Count; ++i)
                    joined += Parts[i];
                return ReadIccProfile(joined);
            }
        };

        std::variant<TextureMetadata, AssetError>
        CheckMetadata(const unsigned char* bytes, size_t size, const TextureImportSettings& settings)
        {
            TextureMetadata                  metadata;
            const bool                       color = settings.Usage == TextureUsage::Color;
            const unsigned char              signature[8] {137, 80, 78, 71, 13, 10, 26, 10};
            if (size >= 8 && std::memcmp(bytes, signature, 8) == 0)
            {
                size_t                  offset = 8;
                bool                    first = true, ended = false, srgb = false;
                std::optional<uint32_t> gamma;
                std::optional<std::string_view> icc;
                bool                            duplicateIcc = false;
                while (offset < size)
                {
                    if (size - offset < 12)
                        return AssetError {AssetErrorCode::InvalidData, "Truncated PNG chunk"};
                    const uint32_t length = Big32(bytes + offset);
                    if (length > size - offset - 12)
                        return AssetError {AssetErrorCode::InvalidData, "PNG chunk length exceeds source"};
                    const auto* type = bytes + offset + 4;
                    const auto* data = type + 4;
                    if (PngCRC(type, size_t(length) + 4) != Big32(data + length))
                        return AssetError {AssetErrorCode::InvalidData, "PNG chunk CRC mismatch"};
                    if (first && (std::memcmp(type, "IHDR", 4) != 0 || length != 13))
                        return AssetError {AssetErrorCode::InvalidData, "PNG must start with IHDR"};
                    first = false;
                    if (std::memcmp(type, "CgBI", 4) == 0 || std::memcmp(type, "acTL", 4) == 0)
                        return AssetError {AssetErrorCode::NotImplemented, "CgBI/animated PNG import is not supported"};
                    if (color && std::memcmp(type, "iCCP", 4) == 0)
                    {
                        duplicateIcc = icc.has_value();
                        icc          = std::string_view {reinterpret_cast<const char*>(data), length};
                    }
                    if (std::memcmp(type, "cICP", 4) == 0 && settings.Usage == TextureUsage::Color)
                        return AssetError {AssetErrorCode::NotImplemented, "PNG cICP conversion is not supported"};
                    if (std::memcmp(type, "cHRM", 4) == 0)
                    {
                        if (length != 32)
                            return AssetError {AssetErrorCode::InvalidData, "Invalid PNG chromaticity metadata"};
                        constexpr std::array<uint32_t, 8> standard {
                            31270, 32900, 64000, 33000, 30000, 60000, 15000, 6000};
                        // cHRM stores xy coordinates in units of 1/100000. Allow
                        // one unit for tools that round/truncate sRGB/Rec.709
                        // primaries and the D65 white point differently.
                        constexpr uint32_t tolerance = 1;
                        for (size_t i = 0; i < standard.size(); ++i)
                        {
                            const auto value      = Big32(data + i * 4);
                            const auto difference = value > standard[i] ? value - standard[i] : standard[i] - value;
                            if (settings.Usage == TextureUsage::Color && difference > tolerance)
                                return AssetError {AssetErrorCode::NotImplemented,
                                                   "Non-sRGB PNG primaries are not supported"};
                        }
                    }
                    if (std::memcmp(type, "eXIf", 4) == 0)
                    {
                        auto checked = CheckExif(data, length);
                        if (const auto* error = std::get_if<AssetError>(&checked))
                            return *error;
                    }
                    if (std::memcmp(type, "sRGB", 4) == 0)
                    {
                        if (length != 1 || data[0] > 3)
                            return AssetError {AssetErrorCode::InvalidData, "Invalid PNG sRGB metadata"};
                        srgb = true;
                    }
                    if (std::memcmp(type, "gAMA", 4) == 0)
                    {
                        if (length != 4 || Big32(data) == 0)
                            return AssetError {AssetErrorCode::InvalidData, "Invalid PNG gamma metadata"};
                        gamma = Big32(data);
                    }
                    offset += size_t(length) + 12;
                    if (std::memcmp(type, "IEND", 4) == 0)
                    {
                        if (length != 0 || offset != size)
                            return AssetError {AssetErrorCode::InvalidData, "Invalid PNG end/trailing bytes"};
                        ended = true;
                        break;
                    }
                }
                if (!ended)
                    return AssetError {AssetErrorCode::InvalidData, "Missing PNG end chunk"};
                if (icc)
                    return duplicateIcc ? IgnoredIccProfile("malformed (multiple PNG profiles)") :
                                          ReadPngIccProfile(*icc);
                if (srgb)
                    metadata.Space = TextureColorSpace::SRGB;
                else if (gamma == 100000)
                    metadata.Space = TextureColorSpace::Linear;
                else if (gamma == 45455)
                    metadata.Space = TextureColorSpace::SRGB;
                else if (gamma && settings.Usage == TextureUsage::Color && !settings.ColorSpace)
                    return AssetError {AssetErrorCode::NotImplemented,
                                       "PNG gamma requires an explicit supported color_space"};
            }
            else if (size >= 2 && bytes[0] == 255 && bytes[1] == 216)
            {
                size_t at    = 2;
                bool   ended = false;
                JpegIccProfile icc;
                while (at < size)
                {
                    if (bytes[at++] != 255)
                        return AssetError {AssetErrorCode::InvalidData, "Malformed JPEG marker"};
                    while (at < size && bytes[at] == 255)
                        ++at;
                    if (at == size)
                        return AssetError {AssetErrorCode::InvalidData, "Truncated JPEG marker"};
                    const unsigned marker = bytes[at++];
                    if (marker == 217)
                    {
                        if (at != size)
                            return AssetError {AssetErrorCode::InvalidData, "Trailing JPEG bytes"};
                        ended = true;
                        break;
                    }
                    if (marker == 216 || marker == 1 || (marker >= 208 && marker <= 215))
                        continue;
                    if (size - at < 2)
                        return AssetError {AssetErrorCode::InvalidData, "Truncated JPEG segment"};
                    const size_t length = size_t(bytes[at]) * 256 + bytes[at + 1];
                    if (length < 2 || length > size - at)
                        return AssetError {AssetErrorCode::InvalidData, "Invalid JPEG segment size"};
                    const auto*  data    = bytes + at + 2;
                    const size_t payload = length - 2;
                    if (color && marker == 226 && payload >= 12 && std::memcmp(data, "ICC_PROFILE\0", 12) == 0)
                        icc.Add({reinterpret_cast<const char*>(data), payload});
                    if (marker == 225 && payload >= 6 && std::memcmp(data, "Exif\0\0", 6) == 0)
                    {
                        auto checked = CheckExif(data + 6, payload - 6);
                        if (const auto* error = std::get_if<AssetError>(&checked))
                            return *error;
                    }
                    if ((marker == 192 || marker == 193 || marker == 194) && payload >= 6 && data[5] == 4)
                        return AssetError {AssetErrorCode::NotImplemented, "CMYK/YCCK JPEG import is not supported"};
                    at += length;
                    if (marker == 218)
                    {
                        while (at < size)
                        {
                            if (bytes[at] != 255)
                            {
                                ++at;
                                continue;
                            }
                            const size_t markerStart = at++;
                            while (at < size && bytes[at] == 255)
                                ++at;
                            if (at == size)
                                break;
                            if (bytes[at] == 0 || (bytes[at] >= 208 && bytes[at] <= 215))
                            {
                                ++at;
                                continue;
                            }
                            at = markerStart;
                            break;
                        }
                    }
                }
                if (!ended)
                    return AssetError {AssetErrorCode::InvalidData, "Missing JPEG end marker"};
                return icc.Read();
            }
            return metadata;
        }

        std::variant<std::monostate, AssetError>
        CheckRasterPayload(const unsigned char* bytes, size_t size, int width, int height, bool hdr)
        {
            const auto truncated = [] {
                return AssetError {AssetErrorCode::InvalidData, "Truncated or invalid raster payload"};
            };
            const auto little16 = [&](size_t at) { return uint32_t(bytes[at]) | uint32_t(bytes[at + 1]) << 8; };
            const auto little32 = [&](size_t at) { return little16(at) | little16(at + 2) << 16; };
            if (size >= 2 && bytes[0] == 'B' && bytes[1] == 'M')
            {
                if (size < 26)
                    return truncated();
                const uint32_t offset = little32(10), header = little32(14);
                if (header != 12 && header != 40 && header != 56 && header != 108 && header != 124)
                    return AssetError {AssetErrorCode::NotImplemented, "Unsupported BMP header"};
                if (header > size - 14 || offset < header + 14 || offset > size)
                    return truncated();
                const uint32_t bits = little16(header == 12 ? 24 : 28);
                const uint64_t row  = (uint64_t(width) * bits + 31) / 32 * 4;
                if (!bits || row * uint64_t(height) > size - offset)
                    return truncated();
                if (bits < 16)
                {
                    if (bits != 1 && bits != 4 && bits != 8)
                        return truncated();
                    const uint32_t palette = (offset - header - 14) / (header == 12 ? 3 : 4);
                    if (!palette || palette > 256)
                        return truncated();
                    for (uint32_t y = 0; y < uint32_t(height); ++y)
                        for (uint32_t x = 0; x < uint32_t(width); ++x)
                        {
                            const unsigned packed = bytes[offset + y * row + uint64_t(x) * bits / 8];
                            const unsigned shift  = 8 - bits - ((x * bits) % 8);
                            if (((packed >> shift) & ((1u << bits) - 1)) >= palette)
                                return truncated();
                        }
                }
            }
            else if (hdr)
            {
                // stb supports modern scanline RLE and raw RGBE. Validate every
                // packet before decoding; its raw fallback otherwise accepts EOF.
                size_t at    = 0;
                bool   blank = false;
                while (at < size)
                {
                    const size_t start = at;
                    while (at < size && bytes[at] != '\n')
                        ++at;
                    if (at == size)
                        return truncated();
                    const size_t line = at++ - start;
                    if (blank)
                        break; // resolution line
                    blank = line == 0 || (line == 1 && bytes[start] == '\r');
                }
                if (!blank || at == size)
                    return truncated();
                if (width < 8 || width >= 32768 || size - at < 4 || bytes[at] != 2 || bytes[at + 1] != 2 ||
                    (bytes[at + 2] & 128))
                {
                    if (uint64_t(width) * height * 4 > size - at)
                        return truncated();
                }
                else
                    for (int y = 0; y < height; ++y)
                    {
                        if (size - at < 4 || bytes[at] != 2 || bytes[at + 1] != 2 ||
                            uint32_t(bytes[at + 2]) * 256 + bytes[at + 3] != uint32_t(width))
                            return truncated();
                        at += 4;
                        for (unsigned channel = 0; channel < 4; ++channel)
                        {
                            uint32_t produced = 0;
                            while (produced < uint32_t(width))
                            {
                                if (at == size)
                                    return truncated();
                                const unsigned packet   = bytes[at++];
                                const unsigned count    = packet > 128 ? packet - 128 : packet;
                                const unsigned consumed = packet > 128 ? 1 : count;
                                if (!count || count > uint32_t(width) - produced || consumed > size - at)
                                    return truncated();
                                produced += count;
                                at += consumed;
                            }
                        }
                    }
            }
            else if (!(size >= 8 && bytes[0] == 137 && bytes[1] == 'P') &&
                     !(size >= 2 && bytes[0] == 255 && bytes[1] == 216))
            {
                // TGA is the remaining enabled decoder (no reliable magic).
                if (size < 18)
                    return truncated();
                if (bytes[17] & 0xd0)
                    return AssetError {AssetErrorCode::NotImplemented, "Right-origin/interleaved TGA is not supported"};
                const unsigned type = bytes[2], bits = bytes[16];
                if (!bits || bits > 32)
                    return truncated();
                if ((bits == 15 || bits == 16) && (bytes[17] & 15) && type != 3 && type != 11)
                    return AssetError {AssetErrorCode::NotImplemented, "Packed TGA alpha import is not supported"};
                size_t at = 18 + bytes[0];
                if (at > size)
                    return truncated();
                if (bytes[1])
                {
                    if (little16(3) != 0)
                        return AssetError {AssetErrorCode::NotImplemented,
                                           "Nonzero TGA palette origin is not supported"};
                    if (!little16(5))
                        return truncated();
                    const size_t palette = little16(5) * ((bytes[7] + 7) / 8);
                    if (palette > size - at)
                        return truncated();
                    at += palette;
                }
                const unsigned stride       = (bits + 7) / 8;
                const auto     validIndices = [&](size_t offset, size_t count) {
                    if (!bytes[1])
                        return true;
                    for (size_t i = 0; i < count; ++i)
                    {
                        const auto index = bits == 8 ? uint32_t(bytes[offset + i]) : little16(offset + i * stride);
                        if (index >= little16(5))
                            return false;
                    }
                    return true;
                };
                uint64_t remaining = uint64_t(width) * height;
                if (type < 8)
                {
                    if (remaining * stride > size - at)
                        return truncated();
                    if (!validIndices(at, static_cast<size_t>(remaining)))
                        return truncated();
                }
                else
                    while (remaining)
                    {
                        if (at == size)
                            return truncated();
                        const unsigned packet   = bytes[at++];
                        const unsigned count    = (packet & 127) + 1;
                        const unsigned consumed = (packet & 128) ? stride : count * stride;
                        if (count > remaining || consumed > size - at)
                            return truncated();
                        if (!validIndices(at, (packet & 128) ? 1 : count))
                            return truncated();
                        at += consumed;
                        remaining -= count;
                    }
            }
            return std::monostate {};
        }

        float ToLinear(float value)
        {
            return value <= 0.04045f ? value / 12.92f : std::pow((value + 0.055f) / 1.055f, 2.4f);
        }
        float ToSRGB(float value)
        {
            return value <= 0.0031308f ? value * 12.92f : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
        }
        void AppendFloat(std::vector<std::byte>& bytes, float value)
        {
            static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559,
                          "Texture source floats require IEEE binary32");
            uint32_t bits;
            std::memcpy(&bits, &value, sizeof(bits));
            for (unsigned shift = 0; shift < 32; shift += 8)
                bytes.push_back(static_cast<std::byte>((bits >> shift) & 255));
        }
    } // namespace

    namespace
    {
        bool IsDds(const std::filesystem::path& file)
        {
            auto ext = file.extension().u8string();
            for (auto& c : ext)
                c = char(std::tolower(static_cast<unsigned char>(c)));
            return ext == ".dds";
        }

        std::variant<TextureData, AssetError>
        ReadDds(const std::vector<std::byte>& bytes, const TextureImportSettings& settings, int* channels)
        {
            using F   = TexturePixelFormat;
            using C   = TextureCompression;
            auto fail = [](const char* message) { return AssetError {AssetErrorCode::InvalidData, message}; };
            auto word = [&](size_t offset) {
                uint32_t value = 0;
                for (unsigned j = 0; j < 4; ++j)
                    value |= uint32_t(bytes[offset + j]) << (8 * j);
                return value;
            };
            if (bytes.size() < 128 || word(0) != 0x20534444 || word(4) != 124 || word(76) != 32)
                return fail("Invalid or truncated DDS header");
            if ((word(112) & 0x20fe00) || word(24) > 1 || (word(8) & 0x800000))
                return fail("DDS cubes and volumes are unsupported");
            TextureData t;
            t.Width               = word(16);
            t.Height              = word(12);
            const unsigned levels = (std::max)(1u, word(28));
            if (!t.Width || !t.Height || t.Width > 16384 || t.Height > 16384 || levels > 15 ||
                !((t.Width | t.Height) >> (levels - 1)))
                return fail("Invalid DDS dimensions or mip count");
            size_t   offset = 128;
            unsigned dxgi   = 0;
            if (word(80) & 4)
            {
                switch (word(84))
                {
                    case 0x31545844:
                        dxgi = 71;
                        break; // DXT1
                    case 0x35545844:
                        dxgi = 77;
                        break; // DXT5
                    case 0x55344342:
                    case 0x31495441:
                        dxgi = 80;
                        break;
                    case 0x55354342:
                    case 0x32495441:
                        dxgi = 83;
                        break;
                    case 0x30315844:
                        if (bytes.size() < 148)
                            return fail("Truncated DDS DX10 header");
                        if (word(132) != 3 || (word(136) & 4) || word(140) != 1)
                            return fail("DDS requires a single 2D image, no cube, array or volume");
                        offset = 148;
                        dxgi   = word(128);
                        break;
                }
            }
            else if (word(88) == 32 && word(96) == 0xff00 && word(104) == 0xff000000)
            {
                if (word(92) == 255 && word(100) == 0xff0000)
                    dxgi = 28;
                if (word(100) == 255 && word(92) == 0xff0000)
                    dxgi = 87;
            }
            else if (word(88) == 8 && word(92) == 255)
                dxgi = 61;
            C compression = C::None;
            switch (dxgi)
            {
                case 71:
                case 72:
                    t.Format    = F::BC1;
                    compression = C::BC1;
                    break;
                case 77:
                case 78:
                    t.Format    = F::BC3;
                    compression = C::BC3;
                    break;
                case 80:
                    t.Format    = F::BC4;
                    compression = C::BC4;
                    break;
                case 83:
                    t.Format    = F::BC5;
                    compression = C::BC5;
                    break;
                case 98:
                case 99:
                    t.Format    = F::BC7;
                    compression = C::BC7;
                    break;
                case 28:
                case 29:
                case 87:
                case 91:
                case 61:
                    t.Format = F::RGBA8;
                    break;
                default:
                    return fail("Unsupported DDS pixel format");
            }
            const int count = dxgi == 61 || dxgi == 80 ? 1 : dxgi == 83 ? 2 : 4;
            if (channels)
                *channels = count;
            t.Usage      = settings.Usage;
            t.ColorSpace = settings.ColorSpace.value_or(
                count == 4 && t.Usage == TextureUsage::Color ? TextureColorSpace::SRGB : TextureColorSpace::Linear);
            t.AlphaMode =
                count < 4 ? TextureAlphaMode::Opaque : settings.AlphaMode.value_or(TextureAlphaMode::Straight);
            t.Filter        = settings.Filter;
            t.Wrap          = settings.Wrap;
            t.Origin        = settings.FlipY ? TextureOrigin::BottomLeft : TextureOrigin::TopLeft;
            t.TopDownBlocks = IsBlockCompressed(t.Format) && !settings.FlipY;
            // Older writers align luminance rows to DWORD boundaries.
            const bool pitched  = !IsBlockCompressed(t.Format) && (word(8) & 8);
            const auto rowBytes = t.Width * (dxgi == 61 ? 1u : 4u);
            bool       aligned  = pitched && word(20) != rowBytes;
            if (aligned && word(20) != ((rowBytes + 3u) & ~3u))
                return fail("Unsupported DDS row pitch");
            if (dxgi == 61)
            {
                // A multiple-of-four base row is ambiguous. Smaller mip rows distinguish the two layouts.
                uint64_t tight = 0, padded = 0;
                for (unsigned level = 0; level < levels; ++level)
                {
                    const auto width  = (std::max)(1u, t.Width >> level);
                    const auto height = (std::max)(1u, t.Height >> level);
                    tight += uint64_t(width) * height;
                    padded += uint64_t((width + 3u) & ~3u) * height;
                }
                const auto payload = bytes.size() - offset;
                if (payload == padded && (!pitched || word(20) == ((rowBytes + 3u) & ~3u)))
                    aligned = true;
                else if (payload != tight || aligned)
                    return fail("DDS luminance mip sizes do not match the row pitch");
            }
            uint64_t total = 0;
            for (unsigned level = 0; level < levels; ++level)
            {
                auto size = TextureMipByteSize(t, level);
                if (auto error = std::get_if<AssetError>(&size))
                    return *error;
                const auto length = std::get<uint64_t>(size);
                const auto width  = (std::max)(1u, t.Width >> level);
                const auto height = (std::max)(1u, t.Height >> level);
                const auto stride = aligned ? (width + 3u) & ~3u : width;
                const auto stored = dxgi == 61 ? uint64_t(stride) * height : length;
                if (stored > bytes.size() - offset)
                    return fail("Truncated DDS mip chain");
                if (level == 0 || settings.GenerateMips)
                {
                    total += length;
                    if (total > 512ull * 1024 * 1024 - 48)
                        return fail("DDS exceeds pixel budget");
                    auto& pixels = t.Mips.emplace_back().Pixels;
                    if (dxgi == 61)
                    {
                        pixels.resize(length, std::byte {255});
                        for (size_t y = 0; y < height; ++y)
                            for (size_t x = 0; x < width; ++x)
                                std::fill_n(pixels.data() + 4 * (y * width + x), 3, bytes[offset + y * stride + x]);
                    }
                    else
                        pixels.assign(bytes.data() + offset, bytes.data() + offset + stored);
                    if (dxgi == 87 || dxgi == 91)
                        for (size_t j = 0; j < length; j += 4)
                            std::swap(pixels[j], pixels[j + 2]);
                }
                offset += stored;
            }
            const bool resize      = settings.MaxSize && (std::max)(t.Width, t.Height) > settings.MaxSize;
            const bool premultiply = t.AlphaMode == TextureAlphaMode::Premultiplied;
            if (IsBlockCompressed(t.Format))
            {
                if (!settings.NormalFlipY && !resize && !premultiply && TextureCompressionEnabled() &&
                    (settings.Compression == C::Auto || settings.Compression == compression))
                    return t;
                auto decoded = DecodeTextureBlocks(t);
                if (auto error = std::get_if<AssetError>(&decoded))
                    return *error;
                t = std::get<TextureData>(std::move(decoded));
            }
            if (settings.NormalFlipY || premultiply)
                for (auto& mip : t.Mips)
                    for (size_t j = 0; j < mip.Pixels.size(); j += 4)
                    {
                        auto* p = mip.Pixels.data() + j;
                        if (settings.NormalFlipY)
                            p[1] ^= std::byte {255};
                        if (premultiply)
                            for (unsigned k = 0; k < 3; ++k)
                            {
                                const bool srgb  = t.ColorSpace == TextureColorSpace::SRGB;
                                float      value = unsigned(p[k]) / 255.f;
                                if (srgb)
                                    value = ToLinear(value);
                                value *= unsigned(p[3]) / 255.f;
                                if (srgb)
                                    value = ToSRGB(value);
                                p[k] = std::byte(std::lround(std::clamp(value, 0.f, 1.f) * 255));
                            }
                    }
            if (resize)
            {
                auto resized = ResizeTexture(t, settings.MaxSize);
                if (auto error = std::get_if<AssetError>(&resized))
                    return *error;
                if (settings.GenerateMips)
                    return GenerateTextureMips(std::get<TextureData>(resized));
                return resized;
            }
            return t;
        }
    } // namespace

    std::variant<SourceInventory, AssetError> InspectTextureSource(const std::filesystem::path& file)
    {
        if (!file.is_absolute())
            return AssetError {AssetErrorCode::InvalidArgument, "Inspection requires an absolute source path"};
        auto read = ReadProductFile(file, SourceBudget);
        if (auto* error = std::get_if<AssetError>(&read))
            return *error;
        const auto& bytes = std::get<std::vector<std::byte>>(read);
        if (IsDds(file))
        {
            SourceInventory       result;
            auto&                 info     = result.Texture.emplace();
            int                   channels = 0;
            TextureImportSettings settings;
            settings.GenerateMips = false;
            auto parsed           = ReadDds(bytes, settings, &channels);
            if (auto error = std::get_if<AssetError>(&parsed))
                return *error;
            auto& t       = std::get<TextureData>(parsed);
            info.Width    = t.Width;
            info.Height   = t.Height;
            info.Channels = channels;
            info.BitDepth = 8;
            info.Format   = "DDS";
            return result;
        }
        if (file.extension() == ".ktex")
        {
            auto texture = DecodeTextureProduct(bytes.data(), bytes.size());
            if (auto error = std::get_if<AssetError>(&texture)) return *error;
            const auto& cube = std::get<TextureData>(texture);
            SourceInventory result;
            result.Texture.emplace();
            result.Texture->Width = cube.Width;
            result.Texture->Height = cube.Height;
            result.Texture->Channels = 4;
            result.Texture->BitDepth = 16;
            result.Texture->Format = cube.Kind == TextureKind::Volume3D ? "Irradiance volume" : "Reflection probe cube";
            return result;
        }
        if (bytes.empty())
            return AssetError {AssetErrorCode::InvalidData, "Texture source is empty"};
        if (IsCubeSourceFile(file))
        {
            const auto parsed = ParseCubeLutSource({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
            if (const auto* error = std::get_if<AssetError>(&parsed))
                return *error;
            const auto&     cube = std::get<CubeLutSource>(parsed);
            SourceInventory result;
            result.Texture.emplace();
            result.Texture->Width = result.Texture->Height = cube.Size;
            result.Texture->Channels                       = 3;
            result.Texture->BitDepth                       = 32;
            result.Texture->Format                         = "CUBE 3D LUT";
            return result;
        }
        const auto* data = reinterpret_cast<const unsigned char*>(bytes.data());
        int         w = 0, h = 0, c = 0;
        if (!stbi_info_from_memory(data, int(bytes.size()), &w, &h, &c) || w <= 0 || h <= 0 || w > 16384 || h > 16384)
            return AssetError {AssetErrorCode::InvalidData, "Unsupported or malformed Texture source"};
        const bool       hdr = stbi_is_hdr_from_memory(data, int(bytes.size())) != 0;
        InspectedTexture texture;
        texture.Width    = w;
        texture.Height   = h;
        texture.Channels = c;
        texture.BitDepth = hdr ? 32 : stbi_is_16_bit_from_memory(data, int(bytes.size())) ? 16 : 8;
        texture.HasAlpha = c == 2 || c == 4;
        texture.Format   = bytes.size() >= 8 && data[0] == 137 && data[1] == 'P' ? "PNG" :
                           bytes.size() >= 2 && data[0] == 255 && data[1] == 216 ? "JPEG" :
                           bytes.size() >= 2 && data[0] == 'B' && data[1] == 'M' ? "BMP" :
                           hdr                                                   ? "HDR" :
                                                                                   "TGA";
        std::string name = file.stem().u8string();
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        texture.LikelyNormalMap    = name.find("normal") != std::string::npos ||
                                     (name.size() >= 2 && name.compare(name.size() - 2, 2, "_n") == 0) ||
                                     (name.size() >= 4 && name.compare(name.size() - 4, 4, "_nrm") == 0);
        texture.NormalMapHeuristic = "Filename contains normal or ends with _n / _nrm (case-insensitive).";
        SourceInventory result;
        result.Texture = std::move(texture);
        return result;
    }

    std::variant<std::vector<std::byte>, AssetError> ReadTextureSourceBytes(const std::filesystem::path& file)
    {
        if (!file.is_absolute())
            return AssetError {AssetErrorCode::InvalidArgument, "Texture source path must be absolute"};
        std::error_code error;
        const auto      status = std::filesystem::status(file, error);
        if (status.type() == std::filesystem::file_type::not_found)
            return AssetError {AssetErrorCode::NotFound, "Texture source not found: " + file.u8string()};
        if (error)
            return AssetError {AssetErrorCode::IoError, "Cannot inspect Texture source: " + error.message()};
        if (!std::filesystem::is_regular_file(status))
            return AssetError {AssetErrorCode::InvalidArgument, "Texture source must be a regular file"};
        return ReadProductFile(file, SourceBudget);
    }

    std::variant<TextureData, AssetError> ParseTextureSource(const std::filesystem::path& file,
                                                             const TextureImportSettings& settings,
                                                             std::vector<std::string>*    warnings,
                                                             int*                         sourceChannels)
    {
        if (const auto checked = ValidateTextureImportSettings(settings); std::holds_alternative<AssetError>(checked))
            return std::get<AssetError>(checked);
        auto read = ReadTextureSourceBytes(file);
        if (const auto* failure = std::get_if<AssetError>(&read))
            return *failure;
        const auto& owned = std::get<std::vector<std::byte>>(read);
        return ParseTextureBytes(file, owned, settings, warnings, sourceChannels);
    }

    std::variant<TextureData, AssetError> ParseTextureBytes(const std::filesystem::path& file,
        const std::vector<std::byte>& owned, const TextureImportSettings& settings,
        std::vector<std::string>* warnings, int* sourceChannels)
    {
        if (owned.size() > SourceBudget)
            return AssetError {AssetErrorCode::InvalidData, "Texture exceeds source budget"};
        if (IsDds(file))
            return ReadDds(owned, settings, sourceChannels);
        if (file.extension()==".ktex")
            return DecodeTextureProduct(owned.data(),owned.size());
        if (owned.empty())
            return AssetError {AssetErrorCode::InvalidData, "Texture source is empty"};
        if (IsCubeSourceFile(file))
        {
            const auto parsed = ParseCubeLutSource({reinterpret_cast<const char*>(owned.data()), owned.size()});
            if (const auto* error = std::get_if<AssetError>(&parsed))
                return *error;
            const auto& cube = std::get<CubeLutSource>(parsed);
            TextureData texture;
            texture.Kind       = TextureKind::Volume3D;
            texture.Format     = TexturePixelFormat::RGBA32Float;
            texture.ColorSpace = TextureColorSpace::Linear;
            texture.Usage      = TextureUsage::Data;
            texture.AlphaMode  = TextureAlphaMode::Opaque;
            texture.Wrap       = TextureWrap::Clamp;
            texture.Width = texture.Height = texture.Depth = cube.Size;
            texture.Mips.resize(1);
            auto& pixels = texture.Mips[0].Pixels;
            pixels.reserve(size_t(cube.Size) * cube.Size * cube.Size * 16);
            // Bake the source domain into normalized [0,1] coordinates. This keeps
            // the runtime texture self-contained and preserves Adobe red-fast ordering.
            const auto sample = [&](uint32_t r, uint32_t g, uint32_t b) {
                return cube.Values[(size_t(b) * cube.Size + g) * cube.Size + r];
            };
            for (uint32_t b = 0; b < cube.Size; ++b)
                for (uint32_t g = 0; g < cube.Size; ++g)
                    for (uint32_t r = 0; r < cube.Size; ++r)
                    {
                        auto coordinate  = (glm::vec3(r, g, b) / float(cube.Size - 1) - cube.DomainMin) /
                                           (cube.DomainMax - cube.DomainMin);
                        coordinate       = glm::clamp(coordinate, glm::vec3(0), glm::vec3(1)) * float(cube.Size - 1);
                        const auto lo    = glm::uvec3(glm::floor(coordinate));
                        const auto hi    = glm::min(lo + 1u, glm::uvec3(cube.Size - 1));
                        const auto t     = coordinate - glm::vec3(lo);
                        const auto lower = glm::mix(glm::mix(sample(lo.x, lo.y, lo.z), sample(hi.x, lo.y, lo.z), t.x),
                                                    glm::mix(sample(lo.x, hi.y, lo.z), sample(hi.x, hi.y, lo.z), t.x),
                                                    t.y);
                        const auto upper = glm::mix(glm::mix(sample(lo.x, lo.y, hi.z), sample(hi.x, lo.y, hi.z), t.x),
                                                    glm::mix(sample(lo.x, hi.y, hi.z), sample(hi.x, hi.y, hi.z), t.x),
                                                    t.y);
                        const glm::vec4 value(glm::mix(lower, upper, t.z), 1);
                        for (int channel = 0; channel < 4; ++channel)
                        {
                            uint32_t word;
                            std::memcpy(&word, &value[channel], 4);
                            for (unsigned shift = 0; shift < 32; shift += 8)
                                pixels.push_back(std::byte((word >> shift) & 255));
                        }
                    }
            return texture;
        }
        const auto* bytes    = reinterpret_cast<const unsigned char*>(owned.data());
        const int   length   = static_cast<int>(owned.size());
        auto        metadata = CheckMetadata(bytes, owned.size(), settings);
        if (const auto* failure = std::get_if<AssetError>(&metadata))
            return *failure;
        int width = 0, height = 0, channels = 0;
        if (!stbi_info_from_memory(bytes, length, &width, &height, &channels) || width <= 0 || height <= 0)
            return AssetError {AssetErrorCode::InvalidData, "Unsupported or malformed Texture source"};
        if (sourceChannels)
            *sourceChannels = channels;
        const bool hdr  = stbi_is_hdr_from_memory(bytes, length) != 0;
        const bool wide = !hdr && stbi_is_16_bit_from_memory(bytes, length) != 0;
        if (const auto checked = CheckRasterPayload(bytes, owned.size(), width, height, hdr);
            std::holds_alternative<AssetError>(checked))
            return std::get<AssetError>(checked);
        if (hdr && settings.ColorSpace == TextureColorSpace::SRGB)
            return AssetError {AssetErrorCode::InvalidArgument, "HDR source must use linear color_space"};
        const auto sourceSpace = settings.ColorSpace.value_or(
            hdr || settings.Usage != TextureUsage::Color ?
                TextureColorSpace::Linear :
                std::get<TextureMetadata>(metadata).Space.value_or(TextureColorSpace::SRGB));
        TextureData result;
        result.Width      = static_cast<uint32_t>(width);
        result.Height     = static_cast<uint32_t>(height);
        result.Format     = hdr || wide ? TexturePixelFormat::RGBA32Float : TexturePixelFormat::RGBA8;
        result.ColorSpace = hdr || wide ? TextureColorSpace::Linear : sourceSpace;
        result.Usage      = settings.Usage;
        result.Filter     = settings.Filter;
        result.Wrap       = settings.Wrap;
        result.AlphaMode  = settings.AlphaMode.value_or(channels == 2 || channels == 4 ? TextureAlphaMode::Straight :
                                                                                        TextureAlphaMode::Opaque);
        // FlipY reverses decoded rows below. Changing their origin too would undo it on upload.
        result.Origin     = TextureOrigin::TopLeft;
        auto baseSize     = TextureMipByteSize(result, 0);
        if (const auto* failure = std::get_if<AssetError>(&baseSize))
            return *failure;
        uint64_t total = 0;
        for (uint32_t level = 0;; ++level)
        {
            auto size = TextureMipByteSize(result, level);
            if (const auto* failure = std::get_if<AssetError>(&size))
                return *failure;
            const uint64_t count = std::get<uint64_t>(size);
            if (count > PixelBudget - total)
                return AssetError {AssetErrorCode::InvalidData, "Generated Texture chain exceeds pixel budget"};
            total += count;
            if (!settings.GenerateMips || ((result.Width >> level) <= 1 && (result.Height >> level) <= 1))
                break;
        }
        struct DecodedPixels
        {
            void* Value;
            ~DecodedPixels() { stbi_image_free(Value); }
        } decoded {hdr  ? static_cast<void*>(stbi_loadf_from_memory(bytes, length, &width, &height, &channels, 4)) :
                   wide ? static_cast<void*>(stbi_load_16_from_memory(bytes, length, &width, &height, &channels, 4)) :
                          static_cast<void*>(stbi_load_from_memory(bytes, length, &width, &height, &channels, 4))};
        if (!decoded.Value)
        {
            const char* reason = stbi_failure_reason();
            return AssetError {AssetErrorCode::InvalidData,
                               file.u8string() +
                                   ": Texture decode failed: " + (reason ? reason : "unknown decoder error")};
        }
        if (width != static_cast<int>(result.Width) || height != static_cast<int>(result.Height))
            return AssetError {AssetErrorCode::InvalidData, "Texture decode dimensions changed"};
        result.Mips.resize(1);
        auto& pixels = result.Mips[0].Pixels;
        pixels.reserve(static_cast<size_t>(std::get<uint64_t>(baseSize)));
        for (uint32_t y = 0; y < result.Height; ++y)
            for (uint32_t x = 0; x < result.Width; ++x)
            {
                const size_t at = (size_t(settings.FlipY ? result.Height - y - 1 : y) * result.Width + x) * 4;
                float        values[4];
                for (unsigned c = 0; c < 4; ++c)
                    values[c] = hdr  ? static_cast<const float*>(decoded.Value)[at + c] :
                                wide ? static_cast<const stbi_us*>(decoded.Value)[at + c] / 65535.0f :
                                       static_cast<const stbi_uc*>(decoded.Value)[at + c] / 255.0f;
                if (settings.NormalFlipY)
                    values[1] = 1.0f - values[1];
                if (sourceSpace == TextureColorSpace::SRGB &&
                    (wide || result.AlphaMode == TextureAlphaMode::Premultiplied))
                    for (unsigned c = 0; c < 3; ++c)
                        values[c] = ToLinear(values[c]);
                if (result.AlphaMode == TextureAlphaMode::Premultiplied)
                    for (unsigned c = 0; c < 3; ++c)
                        values[c] *= values[3];
                if (!hdr && !wide && sourceSpace == TextureColorSpace::SRGB &&
                    result.AlphaMode == TextureAlphaMode::Premultiplied)
                    for (unsigned c = 0; c < 3; ++c)
                        values[c] = ToSRGB(values[c]);
                for (float value : values)
                {
                    if (hdr || wide)
                        AppendFloat(pixels, value);
                    else
                        pixels.push_back(static_cast<std::byte>(
                            static_cast<unsigned>((std::clamp)(std::round(value * 255.0f), 0.0f, 255.0f))));
                }
            }
        if (const auto checked = ValidateTextureData(result); std::holds_alternative<AssetError>(checked))
            return std::get<AssetError>(checked);
        if (settings.MaxSize && std::max(result.Width, result.Height) > settings.MaxSize)
        {
            auto resized = ResizeTexture(result, settings.MaxSize);
            if (auto* failure = std::get_if<AssetError>(&resized))
                return *failure;
            result = std::get<TextureData>(std::move(resized));
        }
        std::variant<TextureData, AssetError> output =
            settings.GenerateMips ? GenerateTextureMips(result) : std::move(result);
        auto& warning = std::get<TextureMetadata>(metadata).Warning;
        if (warnings && !warning.empty() && std::holds_alternative<TextureData>(output))
            warnings->push_back(std::move(warning));
        return output;
    }
} // namespace Kans
