#include "rtc/media/mime.hpp"

#include <algorithm>
#include <array>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace rtc::media {
namespace {

using models::AttachmentKind;

// Explicit allow-list → kind. Anything not present is rejected.
const std::unordered_map<std::string, AttachmentKind>& type_map() {
    static const std::unordered_map<std::string, AttachmentKind> kMap = {
        {"image/jpeg", AttachmentKind::kImage},
        {"image/png", AttachmentKind::kImage},
        {"image/gif", AttachmentKind::kImage},
        {"image/webp", AttachmentKind::kImage},
        {"application/pdf", AttachmentKind::kPdf},
        {"text/plain", AttachmentKind::kDocument},
        {"text/csv", AttachmentKind::kDocument},
        {"application/msword", AttachmentKind::kDocument},
        {"application/vnd.openxmlformats-officedocument.wordprocessingml.document",
         AttachmentKind::kDocument},
        {"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet",
         AttachmentKind::kDocument},
        {"video/mp4", AttachmentKind::kVideo},
        {"video/webm", AttachmentKind::kVideo},
        {"video/quicktime", AttachmentKind::kVideo},
        {"audio/mpeg", AttachmentKind::kAudio},
        {"audio/ogg", AttachmentKind::kAudio},
        {"audio/wav", AttachmentKind::kAudio},
        {"audio/webm", AttachmentKind::kAudio},
    };
    return kMap;
}

[[nodiscard]] std::string lower(std::string_view value) {
    std::string out(value);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

[[nodiscard]] std::string extension_of(std::string_view filename) {
    const auto dot = filename.find_last_of('.');
    if (dot == std::string_view::npos) {
        return {};
    }
    return lower(filename.substr(dot + 1));
}

using std::string_view_literals::operator""sv;

[[nodiscard]] bool has_at(std::string_view bytes, std::size_t offset, std::string_view expected) {
    return bytes.size() >= offset + expected.size() &&
           bytes.substr(offset, expected.size()) == expected;
}

[[nodiscard]] bool is_jpeg(std::string_view bytes) {
    return has_at(bytes, 0, "\xFF\xD8\xFF"sv);
}

[[nodiscard]] bool is_png(std::string_view bytes) {
    return has_at(bytes, 0, "\x89PNG\r\n\x1A\n"sv);
}

[[nodiscard]] bool is_gif(std::string_view bytes) {
    return has_at(bytes, 0, "GIF87a"sv) || has_at(bytes, 0, "GIF89a"sv);
}

// RIFF is a container shared by WebP and WAV; the form type at offset 8 tells
// them apart.
[[nodiscard]] bool is_webp(std::string_view bytes) {
    return has_at(bytes, 0, "RIFF"sv) && has_at(bytes, 8, "WEBP"sv);
}

[[nodiscard]] bool is_wav(std::string_view bytes) {
    return has_at(bytes, 0, "RIFF"sv) && has_at(bytes, 8, "WAVE"sv);
}

// Real PDFs sometimes carry a few stray bytes before the header, and readers
// accept it anywhere in the first 1024.
[[nodiscard]] bool is_pdf(std::string_view bytes) {
    return bytes.substr(0, 1024).find("%PDF-"sv) != std::string_view::npos;
}

// Legacy Office formats are OLE2 compound files.
[[nodiscard]] bool is_ole2(std::string_view bytes) {
    return has_at(bytes, 0, "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1"sv);
}

// .docx and .xlsx are ZIP archives. The content-types part is mandatory in them,
// and ZIP stores entry names uncompressed, so looking for it is enough to turn
// away an arbitrary archive.
[[nodiscard]] bool is_office_open_xml(std::string_view bytes) {
    return has_at(bytes, 0, "PK\x03\x04"sv) &&
           bytes.find("[Content_Types].xml"sv) != std::string_view::npos;
}

[[nodiscard]] bool is_mp4(std::string_view bytes) {
    return has_at(bytes, 4, "ftyp"sv);
}

// QuickTime predates `ftyp`; older files open directly with another atom.
[[nodiscard]] bool is_quicktime(std::string_view bytes) {
    return is_mp4(bytes) || has_at(bytes, 4, "moov"sv) || has_at(bytes, 4, "mdat"sv) ||
           has_at(bytes, 4, "wide"sv) || has_at(bytes, 4, "free"sv) || has_at(bytes, 4, "skip"sv);
}

[[nodiscard]] bool is_webm(std::string_view bytes) {
    return has_at(bytes, 0, "\x1A\x45\xDF\xA3"sv);  // EBML header
}

[[nodiscard]] bool is_ogg(std::string_view bytes) {
    return has_at(bytes, 0, "OggS"sv);
}

// An MP3 starts with an ID3 tag or directly with a frame: eleven sync bits, then
// the version and layer. Only layers II and III are accepted, because the bits
// for layer I also match a UTF-16 byte order mark and "reserved" matches AAC.
[[nodiscard]] bool is_mpeg_audio(std::string_view bytes) {
    if (has_at(bytes, 0, "ID3"sv)) {
        return true;
    }
    if (bytes.size() < 2 || static_cast<unsigned char>(bytes[0]) != 0xFFU) {
        return false;
    }
    const unsigned int second = static_cast<unsigned char>(bytes[1]);
    const unsigned int layer = second & 0x06U;
    return (second & 0xE0U) == 0xE0U && (layer == 0x02U || layer == 0x04U);
}

// Text never contains NUL, whereas practically every binary format does. UTF-16
// is the exception and announces itself with a byte order mark.
[[nodiscard]] bool is_text(std::string_view bytes) {
    return has_at(bytes, 0, "\xFF\xFE"sv) || has_at(bytes, 0, "\xFE\xFF"sv) ||
           bytes.find('\0') == std::string_view::npos;
}

}  // namespace

bool is_allowed_upload_type(std::string_view content_type) {
    return type_map().count(lower(content_type)) > 0;
}

AttachmentKind classify(std::string_view content_type) {
    const auto it = type_map().find(lower(content_type));
    return it == type_map().end() ? AttachmentKind::kOther : it->second;
}

std::string content_type_for_extension(std::string_view filename) {
    static const std::unordered_map<std::string, std::string> kByExt = {
        {"jpg", "image/jpeg"},
        {"jpeg", "image/jpeg"},
        {"png", "image/png"},
        {"gif", "image/gif"},
        {"webp", "image/webp"},
        {"pdf", "application/pdf"},
        {"txt", "text/plain"},
        {"csv", "text/csv"},
        {"mp4", "video/mp4"},
        {"webm", "video/webm"},
        {"mov", "video/quicktime"},
        {"mp3", "audio/mpeg"},
        {"ogg", "audio/ogg"},
        {"wav", "audio/wav"},
    };
    const auto it = kByExt.find(extension_of(filename));
    return it == kByExt.end() ? std::string{} : it->second;
}

bool content_matches_type(std::string_view content_type, std::string_view bytes) {
    using Matcher = bool (*)(std::string_view);
    // One entry per type in type_map().
    static const std::unordered_map<std::string, Matcher> kMatchers = {
        {"image/jpeg", is_jpeg},
        {"image/png", is_png},
        {"image/gif", is_gif},
        {"image/webp", is_webp},
        {"application/pdf", is_pdf},
        {"text/plain", is_text},
        {"text/csv", is_text},
        {"application/msword", is_ole2},
        {"application/vnd.openxmlformats-officedocument.wordprocessingml.document",
         is_office_open_xml},
        {"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", is_office_open_xml},
        {"video/mp4", is_mp4},
        {"video/webm", is_webm},
        {"video/quicktime", is_quicktime},
        {"audio/mpeg", is_mpeg_audio},
        {"audio/ogg", is_ogg},
        {"audio/wav", is_wav},
        {"audio/webm", is_webm},
    };
    const auto it = kMatchers.find(lower(content_type));
    return it != kMatchers.end() && it->second(bytes);
}

}  // namespace rtc::media
