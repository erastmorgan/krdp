// SPDX-FileCopyrightText: 2026 erastmorgan
// SPDX-License-Identifier: LGPL-2.1-only OR LGPL-3.0-only OR LicenseRef-KDE-Accepted-LGPL

#include <QTest>

#include "VideoStreamHelpers_p.h"

using namespace KRdp::Detail;

namespace
{
// Builds one NAL unit with a 4-byte start code and the given type.
QByteArray nal(int type, const QByteArray &payload = QByteArrayLiteral("\x11\x22\x33"))
{
    QByteArray unit = QByteArray::fromHex("00000001");
    unit.append(char(0x60 | type)); // nal_ref_idc = 3
    unit.append(payload);
    return unit;
}

// Same, with a 3-byte start code.
QByteArray nal3(int type, const QByteArray &payload = QByteArrayLiteral("\x44\x55"))
{
    QByteArray unit = QByteArray::fromHex("000001");
    unit.append(char(0x60 | type));
    unit.append(payload);
    return unit;
}

QList<int> types(const QByteArray &data)
{
    QList<int> result;
    for (const auto &unit : splitAnnexBNalUnits(data)) {
        result.append(nalUnitType(unit));
    }
    return result;
}

constexpr int Slice = 1;
constexpr int Idr = 5;
constexpr int Sps = 7;
constexpr int Pps = 8;
}

class VideoStreamHelpersTest : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void splitEmpty()
    {
        QVERIFY(splitAnnexBNalUnits({}).isEmpty());
        QVERIFY(splitAnnexBNalUnits(QByteArray::fromHex("0000")).isEmpty());
    }

    // Units start at the 3-byte start code; a 4-byte start code's extra zero
    // ends up as a trailing zero of the previous unit. Concatenating the
    // units must give back the input minus at most that very first zero.
    void splitKeepsAllBytes()
    {
        const QByteArray data = nal(Sps) + nal(Pps) + nal(Idr, QByteArray(100, 'x'));
        const auto units = splitAnnexBNalUnits(data);
        QCOMPARE(units.size(), 3);
        QByteArray joined;
        for (const auto &unit : units) {
            QVERIFY(unit.startsWith(QByteArray::fromHex("000001")));
            joined += unit;
        }
        QCOMPARE(joined, data.mid(1));
    }

    void splitMixedStartCodes()
    {
        const QByteArray data = nal(Sps) + nal3(Pps) + nal(Idr);
        QCOMPARE(types(data), (QList<int>{Sps, Pps, Idr}));
    }

    void idrDetection_data()
    {
        QTest::addColumn<QByteArray>("data");
        QTest::addColumn<bool>("idr");
        QTest::newRow("empty") << QByteArray() << false;
        QTest::newRow("p-slice") << nal(Slice) << false;
        QTest::newRow("sps+pps only") << (nal(Sps) + nal(Pps)) << false;
        QTest::newRow("idr alone") << nal(Idr) << true;
        QTest::newRow("idr 3-byte start code") << nal3(Idr) << true;
        QTest::newRow("full keyframe") << (nal(Sps) + nal(Pps) + nal(Idr)) << true;
        QTest::newRow("idr after slice") << (nal(Slice) + nal(Idr)) << true;
        // nal_ref_idc bits must be ignored when reading the type.
        QTest::newRow("idr ref_idc 0") << QByteArray::fromHex("0000000105aabb") << true;
        QTest::newRow("truncated header") << QByteArray::fromHex("00000001") << false;
    }
    void idrDetection()
    {
        QFETCH(QByteArray, data);
        QFETCH(bool, idr);
        QCOMPARE(containsIdrSlice(data), idr);
    }

    // Regression: the built-in seed must be exactly one SPS followed by one
    // PPS. A broken seed means a black screen on connect.
    void seedIsSpsPpsPair()
    {
        const auto seed = defaultParameterSetSeed();
        QVERIFY(!seed.isEmpty());
        QCOMPARE(types(seed), (QList<int>{Sps, Pps}));
    }

    // Regression for the black screen: an IDR frame without SPS/PPS gets the
    // cached pair prepended.
    void injectsIntoBareIdr()
    {
        ParameterSetCache cache(defaultParameterSetSeed());
        const QByteArray frame = nal(Idr);
        const auto result = cache.process(frame);
        QVERIFY(result.injected);
        QCOMPARE(result.data, defaultParameterSetSeed() + frame);
        QCOMPARE(types(result.data), (QList<int>{Sps, Pps, Idr}));
    }

    void leavesNonIdrUntouched()
    {
        ParameterSetCache cache(defaultParameterSetSeed());
        const QByteArray frame = nal(Slice);
        const auto result = cache.process(frame);
        QVERIFY(!result.injected);
        QCOMPARE(result.data, frame);
    }

    void leavesSelfContainedKeyframeUntouched()
    {
        ParameterSetCache cache(defaultParameterSetSeed());
        const QByteArray frame = nal(Sps) + nal(Pps) + nal(Idr);
        const auto result = cache.process(frame);
        QVERIFY(!result.injected);
        QCOMPARE(result.data, frame);
    }

    // A live pair replaces the seed and is used for later bare IDR frames.
    void learnsLivePair()
    {
        ParameterSetCache cache(defaultParameterSetSeed());
        const QByteArray livePair = nal(Sps, "\x01\x02") + nal(Pps, "\x03");
        cache.process(livePair + nal(Idr));
        QCOMPARE(types(cache.cached()), (QList<int>{Sps, Pps}));
        QVERIFY(cache.cached() != defaultParameterSetSeed());

        const auto result = cache.process(nal(Idr));
        QVERIFY(result.injected);
        QCOMPARE(result.data, cache.cached() + nal(Idr));
        QCOMPARE(types(result.data), (QList<int>{Sps, Pps, Idr}));
    }

    // A frame with only SPS or only PPS must not poison the cache.
    void ignoresPartialPair()
    {
        ParameterSetCache cache(defaultParameterSetSeed());
        cache.process(nal(Sps, "\x09") + nal(Idr));
        QCOMPARE(cache.cached(), defaultParameterSetSeed());
        cache.process(nal(Pps, "\x09"));
        QCOMPARE(cache.cached(), defaultParameterSetSeed());
    }

    // A frame with SPS only plus IDR still needs injection.
    void injectsWhenOnlySpsPresent()
    {
        ParameterSetCache cache(defaultParameterSetSeed());
        const QByteArray frame = nal(Sps, "\x09") + nal(Idr);
        const auto result = cache.process(frame);
        QVERIFY(result.injected);
        QCOMPARE(result.data, defaultParameterSetSeed() + frame);
    }

    void emptyCacheDoesNotInject()
    {
        ParameterSetCache cache;
        const QByteArray frame = nal(Idr);
        const auto result = cache.process(frame);
        QVERIFY(!result.injected);
        QCOMPARE(result.data, frame);
    }

    // Caps selection: 104 with AVC444 is preferred over newer versions.
    void capsPreferProven104()
    {
        QVERIFY(gfxCapsRank(true, true, RDPGFX_CAPVERSION_104) > gfxCapsRank(true, true, RDPGFX_CAPVERSION_107));
        QVERIFY(gfxCapsRank(true, true, RDPGFX_CAPVERSION_104) > gfxCapsRank(true, true, RDPGFX_CAPVERSION_103));
    }

    void capsAvc444AlwaysWins()
    {
        QVERIFY(gfxCapsRank(true, true, RDPGFX_CAPVERSION_107) > gfxCapsRank(false, false, RDPGFX_CAPVERSION_104));
        QVERIFY(gfxCapsRank(true, true, RDPGFX_CAPVERSION_8) > gfxCapsRank(true, false, RDPGFX_CAPVERSION_107));
    }

    void capsNewerWinsWithinGroup()
    {
        QVERIFY(gfxCapsRank(false, false, RDPGFX_CAPVERSION_107) > gfxCapsRank(false, false, RDPGFX_CAPVERSION_8));
        QVERIFY(gfxCapsRank(true, true, RDPGFX_CAPVERSION_107) > gfxCapsRank(true, true, RDPGFX_CAPVERSION_105));
    }

    // Same set of client caps as in the logs of the macOS Windows App: the
    // selection must land on 104.
    void capsMacClientSelection()
    {
        struct Caps {
            bool avc;
            bool yuv;
            uint32_t version;
        };
        const QList<Caps> offered{
            {false, false, RDPGFX_CAPVERSION_8},
            {false, false, RDPGFX_CAPVERSION_81},
            {false, false, RDPGFX_CAPVERSION_10},
            {false, false, RDPGFX_CAPVERSION_102},
            {false, false, RDPGFX_CAPVERSION_103},
            {true, true, RDPGFX_CAPVERSION_104},
            {true, true, RDPGFX_CAPVERSION_107},
        };
        const auto best = std::max_element(offered.begin(), offered.end(), [](const Caps &a, const Caps &b) {
            return gfxCapsRank(a.avc, a.yuv, a.version) < gfxCapsRank(b.avc, b.yuv, b.version);
        });
        QCOMPARE(best->version, uint32_t(RDPGFX_CAPVERSION_104));
    }
};

QTEST_GUILESS_MAIN(VideoStreamHelpersTest)

#include "videostreamhelperstest.moc"
