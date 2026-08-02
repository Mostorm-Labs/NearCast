#include "media/gstreamer/GStreamerCommandQueue.h"

#include <cstdint>
#include <deque>
#include <iostream>

namespace {

enum class Kind { Video, Audio };

struct Item {
    std::uint32_t sequence = 0;
    Kind kind = Kind::Video;
    bool submit = true;
};

bool expect(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << message << '\n';
    }
    return condition;
}

} // namespace

int main()
{
    using nearcast::media::gstreamer::RequeueWouldBlockPreservingKind;

    // A blocked video AU must remain before a newer video AU, while audio and
    // control work may continue ahead of it.
    std::deque<Item> queue{
        {20, Kind::Audio, true},
        {30, Kind::Video, true},
        {40, Kind::Video, true},
    };
    const auto reordered = RequeueWouldBlockPreservingKind(
        queue,
        Item{10, Kind::Video, true},
        Kind::Video,
        [](const Item& item) { return item.submit; },
        [](const Item& item) { return item.kind; });
    if (!expect(reordered, "same-kind requeue should report an insertion before a newer Submit") ||
        !expect(queue.size() == 4, "requeue changed queue size") ||
        !expect(queue[0].sequence == 20 && queue[1].sequence == 10 &&
                    queue[2].sequence == 30 && queue[3].sequence == 40,
                "blocked video AU overtook or was overtaken by same-kind AU")) {
        return 1;
    }

    // A Close must still overtake a blocked AU when there is no later submit
    // for that branch, so a permanently full appsrc cannot pin shutdown.
    queue = {
        {20, Kind::Audio, true},
        {90, Kind::Video, false},
    };
    const auto appended = RequeueWouldBlockPreservingKind(
        queue,
        Item{10, Kind::Video, true},
        Kind::Video,
        [](const Item& item) { return item.submit; },
        [](const Item& item) { return item.kind; });
    if (!expect(!appended, "requeue without a same-kind Submit should append") ||
        !expect(queue.size() == 3, "lifecycle requeue changed queue size") ||
        !expect(queue[0].sequence == 20 && queue[1].sequence == 90 &&
                    queue[2].sequence == 10,
                "blocked AU prevented lifecycle command from overtaking")) {
        return 1;
    }

    std::cout << "GStreamer command queue tests passed\n";
    return 0;
}
