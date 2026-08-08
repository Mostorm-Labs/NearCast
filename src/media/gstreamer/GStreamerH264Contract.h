#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "media/EncodedMedia.h"

namespace nearcast::media::gstreamer {
namespace detail {

inline std::optional<std::pair<std::size_t, std::size_t>> findAnnexBStartCode(
    const EncodedMediaBytes& bytes,
    std::size_t offset)
{
    for (std::size_t index = offset; index + 3 <= bytes.size(); ++index) {
        if (bytes[index] != 0 || bytes[index + 1] != 0) {
            continue;
        }
        if (bytes[index + 2] == 1) {
            return std::make_pair(index, std::size_t{3});
        }
        if (index + 4 <= bytes.size() && bytes[index + 2] == 0 &&
            bytes[index + 3] == 1) {
            return std::make_pair(index, std::size_t{4});
        }
    }
    return std::nullopt;
}

class H264SliceBitReader {
public:
    explicit H264SliceBitReader(std::vector<std::uint8_t> bytes)
        : bytes_(std::move(bytes))
    {
    }

    bool readUnsignedExpGolomb(std::uint32_t& value)
    {
        std::uint32_t leadingZeroes = 0;
        bool bit = false;
        while (readBit(bit) && !bit) {
            if (++leadingZeroes > 31) {
                return false;
            }
        }
        if (!bit) {
            return false;
        }

        std::uint32_t suffix = 0;
        for (std::uint32_t index = 0; index < leadingZeroes; ++index) {
            if (!readBit(bit)) {
                return false;
            }
            suffix = (suffix << 1U) | (bit ? 1U : 0U);
        }
        const auto base = leadingZeroes == 31
            ? 0x7FFFFFFFU
            : ((1U << leadingZeroes) - 1U);
        if (suffix > 0xFFFFFFFFU - base) {
            return false;
        }
        value = base + suffix;
        return true;
    }

private:
    bool readBit(bool& value)
    {
        if (bitOffset_ >= bytes_.size() * 8ULL) {
            return false;
        }
        const auto byte = bytes_[bitOffset_ / 8U];
        const auto shift = 7U - static_cast<unsigned>(bitOffset_ % 8U);
        value = ((byte >> shift) & 1U) != 0;
        ++bitOffset_;
        return true;
    }

    std::vector<std::uint8_t> bytes_;
    std::size_t bitOffset_ = 0;
};

inline std::vector<std::uint8_t> sliceRbsp(
    const EncodedMediaBytes& bytes,
    std::size_t payloadOffset,
    std::size_t payloadEnd)
{
    std::vector<std::uint8_t> rbsp;
    if (payloadOffset >= payloadEnd || payloadEnd > bytes.size()) {
        return rbsp;
    }
    rbsp.reserve(payloadEnd - payloadOffset);
    std::uint32_t zeroes = 0;
    for (std::size_t index = payloadOffset; index < payloadEnd; ++index) {
        const auto value = bytes[index];
        if (zeroes == 2 && value == 0x03) {
            zeroes = 0;
            continue;
        }
        rbsp.push_back(value);
        if (value == 0) {
            ++zeroes;
        } else {
            zeroes = 0;
        }
    }
    return rbsp;
}

} // namespace detail

// The first GStreamer HID release assigns DTS=PTS and therefore supports only
// streams with reorderDepth=0.  Axent's current fixed descriptor does not
// carry a reorder-depth field, so enforce the contract directly from each
// complete Annex-B access unit.  H.264 slice_type values 1 and 6 are B slices
// (the latter is the "all slices of this picture" form).
inline bool h264AccessUnitContainsBSlice(const EncodedMediaBytes& bytes)
{
    std::vector<std::pair<std::size_t, std::size_t>> starts;
    std::size_t offset = 0;
    while (const auto start = detail::findAnnexBStartCode(bytes, offset)) {
        starts.push_back(*start);
        offset = start->first + start->second;
    }

    for (std::size_t index = 0; index < starts.size(); ++index) {
        const auto nalOffset = starts[index].first + starts[index].second;
        const auto nalEnd = index + 1 < starts.size()
            ? starts[index + 1].first
            : bytes.size();
        if (nalOffset >= nalEnd) {
            continue;
        }
        const auto nalType = static_cast<std::uint8_t>(bytes[nalOffset] & 0x1FU);
        if (nalType < 1 || nalType > 5 || nalOffset + 1 >= nalEnd) {
            continue;
        }

        detail::H264SliceBitReader reader(
            detail::sliceRbsp(bytes, nalOffset + 1, nalEnd));
        std::uint32_t firstMbInSlice = 0;
        std::uint32_t sliceType = 0;
        if (!reader.readUnsignedExpGolomb(firstMbInSlice) ||
            !reader.readUnsignedExpGolomb(sliceType)) {
            // Malformed slice headers are left to h264parse/decoder error
            // handling; they are not evidence of a B picture by themselves.
            continue;
        }
        if ((sliceType % 5U) == 1U) {
            return true;
        }
    }
    return false;
}

// Return true when the complete Annex-B access unit contains the requested NAL
// type.  Keep this parser deliberately small and side-effect free: it is used
// on the MediaCore/GStreamer hand-off path to distinguish real parameter sets
// and IDR pictures from the transport's advisory KeyFrame bit.
inline bool h264AccessUnitContainsNalType(
    const EncodedMediaBytes& bytes,
    std::uint8_t wantedType)
{
    std::size_t offset = 0;
    while (const auto start = detail::findAnnexBStartCode(bytes, offset)) {
        const auto nalOffset = start->first + start->second;
        if (nalOffset < bytes.size() &&
            static_cast<std::uint8_t>(bytes[nalOffset] & 0x1FU) == wantedType) {
            return true;
        }
        offset = nalOffset;
    }
    return false;
}

// Return true only when the complete Annex-B access unit contains a real
// type-5 IDR NAL.  The transport KeyFrame bit is advisory; the HID recovery
// and GStreamer DISCONT policy must never treat an AU as a random-access
// point based on that bit alone.
inline bool h264AccessUnitContainsIdr(const EncodedMediaBytes& bytes)
{
    return h264AccessUnitContainsNalType(bytes, 5U);
}

inline bool h264AccessUnitContainsSps(const EncodedMediaBytes& bytes)
{
    return h264AccessUnitContainsNalType(bytes, 7U);
}

inline bool h264AccessUnitContainsPps(const EncodedMediaBytes& bytes)
{
    return h264AccessUnitContainsNalType(bytes, 8U);
}

} // namespace nearcast::media::gstreamer
