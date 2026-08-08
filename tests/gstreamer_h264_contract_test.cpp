#include "media/gstreamer/GStreamerH264Contract.h"

#include <cstdlib>
#include <iostream>

namespace {

void require(bool condition, const char* message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

} // namespace

int main()
{
    using nearcast::media::EncodedMediaBytes;
    using nearcast::media::gstreamer::h264AccessUnitContainsBSlice;
    using nearcast::media::gstreamer::h264AccessUnitContainsIdr;
    using nearcast::media::gstreamer::h264AccessUnitContainsPps;
    using nearcast::media::gstreamer::h264AccessUnitContainsSps;

    // first_mb_in_slice=0 ("1"), slice_type=0/P ("1").
    const EncodedMediaBytes pSlice{
        0x00, 0x00, 0x00, 0x01, 0x41, 0xC0};
    require(!h264AccessUnitContainsBSlice(pSlice),
            "a P slice must satisfy the reorderDepth=0 contract");

    // first_mb_in_slice=0 ("1"), slice_type=1/B ("010").
    const EncodedMediaBytes bSlice{
        0x00, 0x00, 0x01, 0x41, 0xA0};
    require(h264AccessUnitContainsBSlice(bSlice),
            "slice_type=1 must be detected as a B picture");

    // slice_type=6 is the all-slices form of B.  The combined Exp-Golomb
    // prefix is first_mb=0 (1), slice_type=6 (00111).
    const EncodedMediaBytes allBSlice{
        0x00, 0x00, 0x01, 0x41, 0x9C};
    require(h264AccessUnitContainsBSlice(allBSlice),
            "slice_type=6 must be detected as a B picture");

    // An IDR with slice_type=2/I remains valid, including when SPS/PPS/AUD
    // NALs precede it in the same complete access unit.
    const EncodedMediaBytes idr{
        0x00, 0x00, 0x01, 0x09, 0xF0,
        0x00, 0x00, 0x01, 0x67, 0x42,
        0x00, 0x00, 0x01, 0x68, 0xCE,
        0x00, 0x00, 0x01, 0x65, 0xB0};
    require(!h264AccessUnitContainsBSlice(idr),
            "an I/IDR access unit must remain accepted");
    require(h264AccessUnitContainsIdr(idr),
            "a real type-5 NAL must be recognised as an IDR");
    require(h264AccessUnitContainsSps(idr) && h264AccessUnitContainsPps(idr),
            "the IDR contract must retain same-AU SPS/PPS evidence");
    require(!h264AccessUnitContainsIdr(pSlice),
            "an advisory/non-IDR P access unit must not become a random-access point");

    const EncodedMediaBytes malformed{
        0x00, 0x00, 0x01, 0x41};
    require(!h264AccessUnitContainsBSlice(malformed),
            "an incomplete slice header is not proof of reordering");

    return 0;
}
