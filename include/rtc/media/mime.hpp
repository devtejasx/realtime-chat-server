#pragma once

#include <string>
#include <string_view>

#include "rtc/models/attachment.hpp"

namespace rtc::media {

// MIME allow-list and classification for uploads.
//
// Security posture (OWASP): only an explicit allow-list of content types is
// accepted; everything else is rejected with 415. Both the declared type and the
// filename are chosen by the uploader, so the attachment service also checks the
// type against the file's leading bytes. Classification maps an accepted type to
// an AttachmentKind.

// Returns true if the content type is on the upload allow-list.
[[nodiscard]] bool is_allowed_upload_type(std::string_view content_type);

// Maps an (allowed) content type to its AttachmentKind.
[[nodiscard]] models::AttachmentKind classify(std::string_view content_type);

// Best-effort content type inferred from a filename extension ("" if unknown).
[[nodiscard]] std::string content_type_for_extension(std::string_view filename);

// Returns true if `bytes` carries the signature of `content_type`. This confirms
// the kind of file, not that it is well formed. Plain text has no signature, so
// text types are accepted unless the content is evidently binary. A type that is
// not on the allow-list never matches.
[[nodiscard]] bool content_matches_type(std::string_view content_type, std::string_view bytes);

}  // namespace rtc::media
