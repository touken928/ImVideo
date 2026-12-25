#include "playback/packet_queue.hpp"

#include <doctest/doctest.h>

namespace {

imvideo::AvPacketPtr packet_with_value(int value) {
    auto packet = imvideo::make_av_packet();
    REQUIRE(packet != nullptr);
    REQUIRE(av_new_packet(packet.get(), 1) == 0);
    packet->pts = value;
    packet->data[0] = static_cast<unsigned char>(value);
    return packet;
}

} // namespace

TEST_SUITE("internal/packet_queue") {

    TEST_CASE("preserves FIFO order across wraparound and rejects overflow") {
        imvideo::PacketQueue queue;
        auto output = imvideo::make_av_packet();
        REQUIRE(output != nullptr);
        REQUIRE_FALSE(queue.pop(output.get()));

        for (int value = 0; value < static_cast<int>(queue.capacity); ++value) {
            auto packet = packet_with_value(value);
            REQUIRE(queue.push(packet.get()));
            CHECK(packet->data == nullptr);
        }
        REQUIRE(queue.full());

        auto overflow = packet_with_value(123);
        REQUIRE_FALSE(queue.push(overflow.get()));
        CHECK(overflow->data[0] == 123);

        for (int value = 0; value < 32; ++value) {
            REQUIRE(queue.pop(output.get()));
            CHECK(output->pts == value);
            CHECK(output->data[0] == value);
        }
        for (int value = 64; value < 96; ++value) {
            auto packet = packet_with_value(value);
            REQUIRE(queue.push(packet.get()));
        }
        for (int value = 32; value < 96; ++value) {
            REQUIRE(queue.pop(output.get()));
            CHECK(output->pts == value);
            CHECK(output->data[0] == value);
        }
        CHECK(queue.empty());
    }

    TEST_CASE("clear releases payloads and permits a new seek generation") {
        imvideo::PacketQueue queue;
        auto packet = packet_with_value(7);
        AVBufferRef *observer = av_buffer_ref(packet->buf);
        REQUIRE(observer != nullptr);
        REQUIRE(queue.push(packet.get()));
        const int retained = av_buffer_get_ref_count(observer);
        queue.clear();
        const int cleared = av_buffer_get_ref_count(observer);
        av_buffer_unref(&observer);
        CHECK(retained == 2);
        CHECK(cleared == 1);
        CHECK(queue.empty());

        auto next = packet_with_value(8);
        REQUIRE(queue.push(next.get()));
        REQUIRE_FALSE(queue.empty());
        REQUIRE(queue.pop(packet.get()));
        CHECK(packet->pts == 8);
    }

    TEST_CASE("large packets stop read-ahead until consumed or cleared") {
        imvideo::PacketQueue queue;
        auto packet = imvideo::make_av_packet();
        REQUIRE(packet != nullptr);
        REQUIRE(av_new_packet(packet.get(), imvideo::PacketQueue::byte_limit) == 0);
        REQUIRE(queue.push(packet.get()));
        CHECK(queue.full());
        REQUIRE(queue.pop(packet.get()));
        CHECK_FALSE(queue.full());
        REQUIRE(queue.push(packet.get()));
        queue.clear();
        CHECK_FALSE(queue.full());
    }

} // TEST_SUITE
