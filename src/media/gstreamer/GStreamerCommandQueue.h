#pragma once

#include <algorithm>
#include <deque>
#include <utility>

namespace nearcast::media::gstreamer {

// Reinsert a submit that could not be handed to appsrc without overtaking a
// newer submit from the same media branch.  Other-branch submits and control
// commands may still run while the branch is backpressured.  Lifecycle
// commands are intentionally allowed to overtake when there is no later
// same-branch submit (for example Close must be able to flush a blocked AU).
// Returns true when the deferred item was inserted before an existing
// same-kind Submit (a newer item was present), and false when it was appended
// because no same-kind Submit was queued. Kept generic so the ordering rule
// can be regression-tested without pulling GStreamer or the backend's private
// Command type into a test executable.
template <typename Command, typename MediaKind, typename IsSubmit, typename GetMediaKind>
bool RequeueWouldBlockPreservingKind(
    std::deque<Command>& queue,
    Command command,
    const MediaKind& mediaKind,
    IsSubmit&& isSubmit,
    GetMediaKind&& getMediaKind)
{
    const auto it = std::find_if(
        queue.begin(), queue.end(),
        [&](const Command& queued) {
            return isSubmit(queued) && getMediaKind(queued) == mediaKind;
        });
    const bool insertedBeforeSameKindSubmit = it != queue.end();
    queue.insert(it, std::move(command));
    return insertedBeforeSameKindSubmit;
}

} // namespace nearcast::media::gstreamer
