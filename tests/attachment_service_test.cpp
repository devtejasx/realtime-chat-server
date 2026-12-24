#include "rtc/services/attachment_service.hpp"

#include <gtest/gtest.h>

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rtc/errors/exceptions.hpp"
#include "support/fake_conversation_repository.hpp"
#include "support/fake_message_repository.hpp"

namespace {

using rtc::errors::UnsupportedMediaTypeException;
using rtc::services::AttachmentService;

const std::string kPng = std::string("\x89PNG\r\n\x1A\n", 8) + "image data";
const std::string kScript = "#!/bin/sh\necho hi\n";

class InMemoryStorage final : public rtc::storage::IFileStorage {
  public:
    rtc::storage::StoredObject put(std::string_view key,
                                   std::string_view,
                                   const std::string& bytes) override {
        objects_[std::string(key)] = bytes;
        return {std::string(key), "memory", static_cast<std::int64_t>(bytes.size())};
    }
    std::optional<std::string> get(std::string_view key) override {
        const auto it = objects_.find(std::string(key));
        return it == objects_.end() ? std::nullopt : std::optional(it->second);
    }
    bool remove(std::string_view key) override { return objects_.erase(std::string(key)) > 0; }
    bool exists(std::string_view key) override { return objects_.count(std::string(key)) > 0; }
    std::string_view backend_name() const override { return "memory"; }

    [[nodiscard]] std::size_t size() const noexcept { return objects_.size(); }

  private:
    std::map<std::string, std::string> objects_;
};

// Only create() is reachable from upload(); the rest satisfy the interface.
class FakeAttachmentRepository final : public rtc::repositories::IAttachmentRepository {
  public:
    rtc::models::Attachment create(const rtc::repositories::NewAttachment& input) override {
        rtc::models::Attachment attachment;
        attachment.id = ++created_;
        attachment.owner_id = input.owner_id;
        attachment.storage_key = input.storage_key;
        attachment.original_filename = input.original_filename;
        attachment.content_type = input.content_type;
        attachment.kind = input.kind;
        attachment.byte_size = input.byte_size;
        return attachment;
    }
    std::optional<rtc::models::Attachment> find_by_id(std::int64_t) override {
        return std::nullopt;
    }
    std::vector<rtc::models::Attachment> list_for_message(std::int64_t) override { return {}; }
    std::size_t link_to_message(const std::vector<std::int64_t>&,
                                std::int64_t,
                                std::int64_t) override {
        return 0;
    }
    void update_media_meta(std::int64_t,
                           std::optional<int>,
                           std::optional<int>,
                           std::optional<std::string>) override {}
    bool remove(std::int64_t) override { return false; }

    [[nodiscard]] std::int64_t created() const noexcept { return created_; }

  private:
    std::int64_t created_ = 0;
};

class AttachmentServiceTest : public ::testing::Test {
  protected:
    rtc::models::Attachment upload(std::string filename, std::string type, std::string bytes) {
        return service_.upload({.owner_id = 1,
                                .filename = std::move(filename),
                                .declared_content_type = std::move(type),
                                .bytes = std::move(bytes)});
    }

    void expect_nothing_stored() const {
        EXPECT_EQ(storage_.size(), 0U) << "rejected bytes were written to storage";
        EXPECT_EQ(attachments_.created(), 0) << "a rejected upload was recorded";
    }

    FakeAttachmentRepository attachments_;
    rtc::testing::FakeMessageRepository messages_;
    rtc::testing::FakeConversationRepository conversations_;
    InMemoryStorage storage_;
    rtc::media::NoopImageProcessor images_;
    rtc::metrics::MetricsRegistry metrics_;
    rtc::jobs::BackgroundExecutor executor_{1};
    AttachmentService service_{attachments_,
                               messages_,
                               conversations_,
                               storage_,
                               images_,
                               executor_,
                               metrics_,
                               AttachmentService::Options{}};
};

TEST_F(AttachmentServiceTest, StoresAFileWhoseContentMatchesItsType) {
    const auto attachment = upload("photo.png", "image/png", kPng);
    EXPECT_EQ(attachment.content_type, "image/png");
    EXPECT_EQ(attachment.kind, rtc::models::AttachmentKind::kImage);
    EXPECT_EQ(storage_.get(attachment.storage_key), kPng);
}

TEST_F(AttachmentServiceTest, RejectsAScriptDeclaredAsAnImage) {
    EXPECT_THROW((void) upload("photo.png", "image/png", kScript), UnsupportedMediaTypeException);
    expect_nothing_stored();
}

TEST_F(AttachmentServiceTest, RejectsOneImageFormatDeclaredAsAnother) {
    EXPECT_THROW((void) upload("photo.jpg", "image/jpeg", kPng), UnsupportedMediaTypeException);
    expect_nothing_stored();
}

TEST_F(AttachmentServiceTest, ChecksContentWhenTheTypeComesFromTheExtension) {
    // Clients that do not know a type send octet-stream, and the extension
    // decides. That path must not skip the check.
    EXPECT_THROW((void) upload("photo.png", "application/octet-stream", kScript),
                 UnsupportedMediaTypeException);
    expect_nothing_stored();
    EXPECT_EQ(upload("photo.png", "application/octet-stream", kPng).content_type, "image/png");
}

TEST_F(AttachmentServiceTest, AcceptsPlainText) {
    EXPECT_EQ(upload("notes.txt", "text/plain", "hello").content_type, "text/plain");
}

}  // namespace
