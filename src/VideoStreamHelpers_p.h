// SPDX-FileCopyrightText: 2026 erastmorgan
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#pragma once

#include <cstdint>
#include <utility>

#include <QByteArray>
#include <QList>
#include <QMutex>
#include <QMutexLocker>

#include <freerdp/channels/rdpgfx.h>

namespace KRdp::Detail
{

// Splits an Annex-B byte stream into its NAL units. Every unit starts at a
// 3-byte start code (00 00 01), so its NAL header is always at index 3. For a
// 4-byte start code (00 00 00 01) the extra leading zero stays at the end of
// the previous unit (or is dropped before the first unit); H.264 allows such
// trailing zero bytes, and callers only concatenate units or read headers.
inline QList<QByteArray> splitAnnexBNalUnits(const QByteArray &data)
{
    QList<int> starts;
    for (int i = 0; i + 2 < data.size(); ++i) {
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            starts.append(i);
        }
    }

    QList<QByteArray> units;
    units.reserve(starts.size());
    for (int i = 0; i < starts.size(); ++i) {
        const int begin = starts[i];
        const int end = (i + 1 < starts.size()) ? starts[i + 1] : data.size();
        units.append(data.mid(begin, end - begin));
    }
    return units;
}

// NAL unit type of a unit returned by splitAnnexBNalUnits(), or -1 if the
// unit is too short to carry a header.
inline int nalUnitType(const QByteArray &unit)
{
    if (unit.size() <= 3) {
        return -1;
    }
    return static_cast<uint8_t>(unit[3]) & 0x1F;
}

// Whether this frame's data contains an IDR slice (NAL type 5) anywhere.
inline bool containsIdrSlice(const QByteArray &data)
{
    for (const auto &unit : splitAnnexBNalUnits(data)) {
        if (nalUnitType(unit) == 5) {
            return true;
        }
    }
    return false;
}

// The encoder (KPipeWire's PipeWireEncodedStream) does not reliably repeat the
// H.264 SPS/PPS parameter sets with every keyframe. A strict RDPGFX client has
// no other way to obtain them, so it fails to decode every frame of that
// connection and the screen stays black. This cache remembers the last
// complete SPS+PPS pair and splices it in front of any IDR frame that lacks
// its own.
//
// It deliberately looks at the actual NAL unit types rather than trusting
// VideoFrame::isKeyFrame: that flag does not reliably line up with the frame
// that carries the IDR slice.
class ParameterSetCache
{
public:
    explicit ParameterSetCache(QByteArray seed = {})
        : m_cached(std::move(seed))
    {
    }

    struct Result {
        QByteArray data;
        bool injected = false;
    };

    Result process(const QByteArray &frameData)
    {
        bool hasIdr = false;
        bool hasSps = false;
        bool hasPps = false;
        QByteArray parameterSets;
        for (const auto &unit : splitAnnexBNalUnits(frameData)) {
            const int type = nalUnitType(unit);
            if (type == 5) {
                hasIdr = true;
            } else if (type == 7 || type == 8) {
                hasSps = hasSps || type == 7;
                hasPps = hasPps || type == 8;
                parameterSets += unit;
            }
        }

        if (hasSps && hasPps) {
            // Only ever replace the cache with a complete pair captured from
            // the same frame: a partial set would poison it for every later
            // connection.
            QMutexLocker locker(&m_mutex);
            m_cached = parameterSets;
        }

        if (!hasIdr || (hasSps && hasPps)) {
            return {frameData, false};
        }

        QByteArray cached;
        {
            QMutexLocker locker(&m_mutex);
            cached = m_cached;
        }
        if (cached.isEmpty()) {
            return {frameData, false};
        }
        return {cached + frameData, true};
    }

    QByteArray cached() const
    {
        QMutexLocker locker(&m_mutex);
        return m_cached;
    }

private:
    mutable QMutex m_mutex;
    QByteArray m_cached;
};

// Known-good SPS/PPS pair captured from a session where the encoder did emit
// them, matching this server's fixed encoding configuration (1440x900, H.264
// Constrained Baseline, level 6.1). It is only used until a genuine pair is
// captured live from the stream. Without it, sessions where no keyframe ever
// carries its own headers (observed to be the common case) would stay black.
inline QByteArray defaultParameterSetSeed()
{
    return QByteArray::fromHex(
        "0000016742c03dda01681cfe784000000300400001f423c2010a8000"
        "00000168ce0fc8");
}

// Ranking used to pick the RDPGFX capability set to confirm. Sets with full
// AVC444 support (AVC + YUV420) always win; among those, the proven
// RDPGFX_CAPVERSION_104 or lower is preferred over newer versions, which
// misbehaved with some clients. Within a group, the higher version wins.
inline std::pair<int, uint32_t> gfxCapsRank(bool avcSupported, bool yuv420Supported, uint32_t version)
{
    if (!(avcSupported && yuv420Supported)) {
        return {0, version};
    }
    return {version <= RDPGFX_CAPVERSION_104 ? 2 : 1, version};
}

}
