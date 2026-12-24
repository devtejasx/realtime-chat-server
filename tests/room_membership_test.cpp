#include <gtest/gtest.h>

#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "rtc/dto/conversation_dto.hpp"
#include "rtc/models/conversation.hpp"
#include "rtc/notifications/notification_dispatcher.hpp"
#include "rtc/realtime/connection_manager.hpp"
#include "rtc/realtime/event_dispatcher.hpp"
#include "rtc/services/attachment_linker.hpp"
#include "rtc/services/conversation_service.hpp"
#include "rtc/services/message_service.hpp"
#include "rtc/services/presence_service.hpp"
#include "rtc/services/read_receipt_service.hpp"
#include "support/fake_cluster_bus.hpp"
#include "support/fake_conversation_repository.hpp"
#include "support/fake_message_repository.hpp"
#include "support/fake_read_receipt_repository.hpp"
#include "support/fake_user_repository.hpp"
#include "support/recording_connection.hpp"

// Rooms must follow conversation membership for as long as a connection is open,
// not just at the moment it opens. Observed through typing indicators, which are
// what rooms exist to route: a typing frame goes in through the dispatcher as a
// client would send it, and the assertions are about who receives one.

namespace {

using nlohmann::json;
using rtc::testing::RecordingConnection;

// The database, shared by every instance.
struct Store {
    rtc::testing::FakeConversationRepository conversations;
    rtc::testing::FakeUserRepository users;
    rtc::testing::FakeMessageRepository messages;
    rtc::testing::FakeReadReceiptRepository receipts;
};

// One server process: its own connections, with the real services on top.
struct Instance {
    explicit Instance(Store& store)
        : conversations(store.conversations, store.users, connections, notifications),
          messages(store.messages, store.conversations, connections, notifications, attachments),
          receipts(store.receipts, store.conversations, store.messages, connections) {}

    rtc::realtime::ConnectionManager connections;
    rtc::notifications::NullNotificationDispatcher notifications;
    rtc::services::NullAttachmentLinker attachments;
    rtc::services::PresenceService presence;
    rtc::services::ConversationService conversations;
    rtc::services::MessageService messages;
    rtc::services::ReadReceiptService receipts;
    rtc::realtime::EventDispatcher dispatcher{
        connections, presence, conversations, messages, receipts};
};

rtc::dto::CreateConversationRequest direct_with(std::int64_t other) {
    rtc::dto::CreateConversationRequest request;
    request.type = rtc::models::ConversationType::kDirect;
    request.participant_ids = {other};
    return request;
}

rtc::dto::CreateConversationRequest group_with(std::vector<std::int64_t> members) {
    rtc::dto::CreateConversationRequest request;
    request.type = rtc::models::ConversationType::kGroup;
    request.name = "team";
    request.participant_ids = std::move(members);
    return request;
}

std::string typing_frame(std::int64_t conversation_id) {
    return json{{"type", "typing.start"}, {"data", {{"conversation_id", conversation_id}}}}.dump();
}

class RoomMembershipTest : public ::testing::Test {
  protected:
    void SetUp() override {
        alice_ = make_user("alice");
        bob_ = make_user("bob");
        carol_ = make_user("carol");
        server_.dispatcher.on_open(alice_conn_, alice_, "alice");
        server_.dispatcher.on_open(bob_conn_, bob_, "bob");
        server_.dispatcher.on_open(carol_conn_, carol_, "carol");
    }

    std::int64_t make_user(const std::string& name) {
        return store_.users.create({name, name + "@example.com", "hash"}).id;
    }

    void alice_types_in(std::int64_t conversation_id) {
        server_.dispatcher.on_message(alice_conn_, typing_frame(conversation_id));
    }

    [[nodiscard]] static std::size_t typing_seen_by(const RecordingConnection& conn) {
        return conn.count("typing.start");
    }

    // Connections are declared before the server so they outlive its registries.
    RecordingConnection alice_conn_;
    RecordingConnection bob_conn_;
    RecordingConnection carol_conn_;
    Store store_;
    Instance server_{store_};
    std::int64_t alice_ = 0;
    std::int64_t bob_ = 0;
    std::int64_t carol_ = 0;
};

TEST_F(RoomMembershipTest, DirectChatCreatedAfterConnectingGetsTyping) {
    const auto chat = server_.conversations.create(alice_, direct_with(bob_));

    alice_types_in(chat.id);

    EXPECT_EQ(typing_seen_by(bob_conn_), 1U);
    EXPECT_EQ(typing_seen_by(alice_conn_), 0U) << "the sender must not get its own indicator";
    EXPECT_EQ(typing_seen_by(carol_conn_), 0U) << "carol is not in this conversation";
}

TEST_F(RoomMembershipTest, EveryDeviceOfAMemberJoins) {
    RecordingConnection bob_phone;
    server_.dispatcher.on_open(bob_phone, bob_, "bob");
    const auto chat = server_.conversations.create(alice_, direct_with(bob_));

    alice_types_in(chat.id);

    EXPECT_EQ(typing_seen_by(bob_conn_), 1U);
    EXPECT_EQ(typing_seen_by(bob_phone), 1U);
    server_.dispatcher.on_close(bob_phone);
}

TEST_F(RoomMembershipTest, MemberAddedLaterGetsTyping) {
    const auto group = server_.conversations.create(alice_, group_with({bob_}));
    alice_types_in(group.id);
    ASSERT_EQ(typing_seen_by(carol_conn_), 0U);

    (void) server_.conversations.add_member(alice_, group.id, carol_);
    alice_types_in(group.id);

    EXPECT_EQ(typing_seen_by(carol_conn_), 1U);
    EXPECT_EQ(typing_seen_by(bob_conn_), 2U) << "existing members must be unaffected";
}

TEST_F(RoomMembershipTest, RemovedMemberStopsGettingTyping) {
    const auto group = server_.conversations.create(alice_, group_with({bob_, carol_}));

    server_.conversations.remove_member(alice_, group.id, carol_);
    alice_types_in(group.id);

    EXPECT_EQ(carol_conn_.count("conversation.member_removed"), 1U) << "she is still told";
    EXPECT_EQ(typing_seen_by(carol_conn_), 0U);
    EXPECT_EQ(typing_seen_by(bob_conn_), 1U) << "only the removed member leaves the room";
}

TEST_F(RoomMembershipTest, MemberRemovedFromAGroupJoinedOnConnectStopsGettingTyping) {
    // The room here comes from on_open rather than from an event.
    const auto group = server_.conversations.create(alice_, group_with({bob_, carol_}));
    server_.dispatcher.on_close(carol_conn_);
    server_.dispatcher.on_open(carol_conn_, carol_, "carol");
    alice_types_in(group.id);
    ASSERT_EQ(typing_seen_by(carol_conn_), 1U);

    server_.conversations.remove_member(alice_, group.id, carol_);
    alice_types_in(group.id);

    EXPECT_EQ(typing_seen_by(carol_conn_), 1U);
}

TEST_F(RoomMembershipTest, MemberWhoLeavesStopsGettingTyping) {
    const auto group = server_.conversations.create(alice_, group_with({bob_, carol_}));

    server_.conversations.leave(bob_, group.id);
    alice_types_in(group.id);

    EXPECT_EQ(typing_seen_by(bob_conn_), 0U);
    EXPECT_EQ(typing_seen_by(carol_conn_), 1U);
}

TEST_F(RoomMembershipTest, DeletingAConversationEmptiesItsRoom) {
    const auto chat = server_.conversations.create(alice_, direct_with(bob_));
    ASSERT_EQ(server_.connections.rooms().connections_in_room(chat.id).size(), 2U);

    server_.conversations.remove(alice_, chat.id);

    EXPECT_TRUE(server_.connections.rooms().connections_in_room(chat.id).empty());
}

TEST_F(RoomMembershipTest, ClosingLeavesRoomsJoinedAfterConnecting) {
    const auto chat = server_.conversations.create(alice_, direct_with(bob_));

    server_.dispatcher.on_close(bob_conn_);

    const auto remaining = server_.connections.rooms().connections_in_room(chat.id);
    ASSERT_EQ(remaining.size(), 1U);
    EXPECT_EQ(remaining.front(), &alice_conn_);
}

TEST_F(RoomMembershipTest, UnrelatedOrMalformedEventsDoNotChangeRooms) {
    const auto chat = server_.conversations.create(alice_, direct_with(bob_));
    auto& connections = server_.connections;

    connections.publish({carol_}, "message.created", json{{"conversation_id", chat.id}});
    connections.publish({carol_}, "conversation.created", json::object());
    connections.publish({carol_}, "conversation.member_added", json{{"conversation_id", "x"}});
    connections.publish({bob_}, "conversation.member_removed", json{{"conversation_id", chat.id}});
    connections.publish({bob_}, "conversation.deleted", json::array());

    EXPECT_EQ(connections.rooms().connections_in_room(chat.id).size(), 2U);
}

// The change is made on one instance while the member is connected to another.
TEST(RoomMembershipAcrossInstances, RoomsFollowChangesMadeElsewhere) {
    auto fabric = std::make_shared<rtc::testing::ClusterFabric>();
    rtc::testing::FakeClusterBus bus_a(fabric, "node-a");
    rtc::testing::FakeClusterBus bus_b(fabric, "node-b");
    RecordingConnection alice_conn;
    RecordingConnection bob_conn;
    Store store;
    Instance a(store);
    Instance b(store);
    a.connections.set_cluster_bus(bus_a);
    b.connections.set_cluster_bus(bus_b);
    const auto alice = store.users.create({"alice", "alice@example.com", "hash"}).id;
    const auto bob = store.users.create({"bob", "bob@example.com", "hash"}).id;
    a.dispatcher.on_open(alice_conn, alice, "alice");
    b.dispatcher.on_open(bob_conn, bob, "bob");

    const auto group = a.conversations.create(alice, group_with({bob}));
    a.dispatcher.on_message(alice_conn, typing_frame(group.id));
    EXPECT_EQ(bob_conn.count("typing.start"), 1U);

    a.conversations.remove_member(alice, group.id, bob);
    a.dispatcher.on_message(alice_conn, typing_frame(group.id));
    EXPECT_EQ(bob_conn.count("typing.start"), 1U) << "removed on A, still in the room on B";
}

}  // namespace
