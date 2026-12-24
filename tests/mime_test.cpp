#include "rtc/media/mime.hpp"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <vector>

#include "rtc/models/attachment.hpp"

namespace {

using rtc::media::content_matches_type;
using rtc::models::AttachmentKind;
using std::string_view_literals::operator""sv;

struct Sample {
    std::string_view type;
    std::string_view bytes;
};

// The opening bytes of a real file, for every type on the allow-list.
const std::vector<Sample>& samples() {
    static const std::vector<Sample> kSamples = {
        {"image/jpeg", "\xFF\xD8\xFF\xE0\x00\x10JFIF"sv},
        {"image/png", "\x89PNG\r\n\x1A\n\x00\x00\x00\rIHDR"sv},
        {"image/gif", "GIF89a\x01\x00\x01\x00"sv},
        {"image/webp", "RIFF\x24\x00\x00\x00WEBPVP8 "sv},
        {"application/pdf", "%PDF-1.7\n%\xE2\xE3\xCF\xD3\n\x00"sv},
        {"text/plain", "hello, world\n"sv},
        {"text/csv", "id,name\n1,ada\n"sv},
        {"application/msword", "\xD0\xCF\x11\xE0\xA1\xB1\x1A\xE1\x00\x00"sv},
        {"application/vnd.openxmlformats-officedocument.wordprocessingml.document",
         "PK\x03\x04\x14\x00\x06\x00[Content_Types].xml"sv},
        {"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet",
         "PK\x03\x04\x14\x00\x06\x00[Content_Types].xml"sv},
        {"video/mp4",
         "\x00\x00\x00\x18"
         "ftypmp42"sv},
        {"video/webm", "\x1A\x45\xDF\xA3\x01\x00"sv},
        {"video/quicktime",
         "\x00\x00\x00\x14"
         "ftypqt  "sv},
        {"audio/mpeg", "ID3\x04\x00\x00"sv},
        {"audio/ogg", "OggS\x00\x02"sv},
        {"audio/wav", "RIFF\x24\x00\x00\x00WAVEfmt "sv},
        {"audio/webm", "\x1A\x45\xDF\xA3\x01\x00"sv},
    };
    return kSamples;
}

TEST(MimeTest, AllowsKnownTypes) {
    EXPECT_TRUE(rtc::media::is_allowed_upload_type("image/png"));
    EXPECT_TRUE(rtc::media::is_allowed_upload_type("application/pdf"));
    EXPECT_TRUE(rtc::media::is_allowed_upload_type("video/mp4"));
}

TEST(MimeTest, RejectsUnknownAndDangerousTypes) {
    EXPECT_FALSE(rtc::media::is_allowed_upload_type("application/x-msdownload"));
    EXPECT_FALSE(rtc::media::is_allowed_upload_type("text/html"));
    EXPECT_FALSE(rtc::media::is_allowed_upload_type(""));
}

TEST(MimeTest, ClassifiesByType) {
    EXPECT_EQ(rtc::media::classify("image/jpeg"), AttachmentKind::kImage);
    EXPECT_EQ(rtc::media::classify("application/pdf"), AttachmentKind::kPdf);
    EXPECT_EQ(rtc::media::classify("audio/mpeg"), AttachmentKind::kAudio);
    EXPECT_EQ(rtc::media::classify("video/webm"), AttachmentKind::kVideo);
}

TEST(MimeTest, IsCaseInsensitive) {
    EXPECT_TRUE(rtc::media::is_allowed_upload_type("IMAGE/PNG"));
    EXPECT_EQ(rtc::media::classify("Image/Png"), AttachmentKind::kImage);
}

TEST(MimeTest, InfersTypeFromExtension) {
    EXPECT_EQ(rtc::media::content_type_for_extension("photo.JPG"), "image/jpeg");
    EXPECT_EQ(rtc::media::content_type_for_extension("doc.pdf"), "application/pdf");
    EXPECT_EQ(rtc::media::content_type_for_extension("noext"), "");
}

TEST(MimeTest, ContentMatchesItsOwnType) {
    // Also guards the allow-list and the signature table against drifting apart:
    // an allowed type without a signature would reject every upload of it.
    for (const auto& sample : samples()) {
        EXPECT_TRUE(rtc::media::is_allowed_upload_type(sample.type)) << sample.type;
        EXPECT_TRUE(content_matches_type(sample.type, sample.bytes)) << sample.type;
    }
}

TEST(MimeTest, ContentOfOneTypeDoesNotPassAsAnother) {
    // Pairs that share a container format cannot be told apart by signature.
    const auto same_format = [](std::string_view a, std::string_view b) {
        const auto family = [](std::string_view type) {
            if (type == "text/csv")
                return "text/plain"sv;
            if (type == "audio/webm")
                return "video/webm"sv;
            if (type == "video/quicktime")
                return "video/mp4"sv;
            if (type.find("openxmlformats") != std::string_view::npos)
                return "ooxml"sv;
            return type;
        };
        return family(a) == family(b);
    };
    for (const auto& declared : samples()) {
        for (const auto& actual : samples()) {
            if (!same_format(declared.type, actual.type)) {
                EXPECT_FALSE(content_matches_type(declared.type, actual.bytes))
                    << actual.type << " content passed as " << declared.type;
            }
        }
    }
}

TEST(MimeTest, RejectsScriptsEmptyAndTruncatedContent) {
    for (const auto& sample : samples()) {
        if (sample.type.substr(0, 5) == "text/") {
            continue;
        }
        EXPECT_FALSE(content_matches_type(sample.type, "#!/bin/sh\necho hi\n")) << sample.type;
        EXPECT_FALSE(content_matches_type(sample.type, "")) << sample.type;
        EXPECT_FALSE(content_matches_type(sample.type, sample.bytes.substr(0, 2))) << sample.type;
    }
}

TEST(MimeTest, AcceptsLessCommonButValidContent) {
    EXPECT_TRUE(content_matches_type("IMAGE/PNG", "\x89PNG\r\n\x1A\n"sv));
    EXPECT_TRUE(content_matches_type("image/gif", "GIF87a"sv));
    EXPECT_TRUE(content_matches_type("application/pdf", "\r\n\r\n%PDF-1.4"sv));
    EXPECT_TRUE(content_matches_type("audio/mpeg", "\xFF\xFB\x90\x64"sv)) << "MP3 with no ID3 tag";
    EXPECT_TRUE(content_matches_type("video/quicktime", "\x00\x00\x00\x08wide"sv));
    EXPECT_TRUE(content_matches_type("text/plain", "\xFF\xFEh\x00i\x00"sv)) << "UTF-16 text";
}

TEST(MimeTest, RejectsLookalikes) {
    EXPECT_FALSE(content_matches_type(
        "application/vnd.openxmlformats-officedocument.wordprocessingml.document",
        "PK\x03\x04\x14\x00\x00\x00payload.exe"sv))
        << "an ordinary ZIP is not a Word document";
    EXPECT_FALSE(content_matches_type("text/plain", "MZ\x90\x00\x03\x00"sv)) << "Windows binary";
    EXPECT_FALSE(content_matches_type("audio/mpeg", "\xFF\xF1\x50\x80"sv)) << "AAC";
    EXPECT_FALSE(content_matches_type("text/html", "<html>"sv)) << "not on the allow-list";
}

}  // namespace
