#include "core/timezone.h"

#include <QTest>

#include <limits>

using namespace Qt::StringLiterals;
using namespace whatsie::core;

class TestTimeZone : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void formatsPositiveOffsets()
    {
        QCOMPARE(formatUtcOffset(5 * 60 * 60 + 30 * 60), u"+05:30"_s);
        QCOMPARE(formatUtcOffset(60 * 60), u"+01:00"_s);
        QCOMPARE(formatUtcOffset(0), u"+00:00"_s);
    }

    void formatsNegativeOffsets()
    {
        QCOMPARE(formatUtcOffset(-7 * 60 * 60), u"-07:00"_s);
        QCOMPARE(formatUtcOffset(-3 * 60 * 60 - 30 * 60), u"-03:30"_s);
    }

    void unavailableOffsetsAreGraceful()
    {
        QCOMPARE(formatUtcOffset(std::nullopt), u"unavailable"_s);
        QCOMPARE(formatUtcOffset(1), u"unavailable"_s);
        QCOMPARE(formatUtcOffset(25 * 60 * 60), u"unavailable"_s);
        QCOMPARE(formatUtcOffset(std::numeric_limits<int>::min()), u"unavailable"_s);
    }

    // Only a zone Qt knows becomes an override; anything else leaves TZ alone,
    // so Chromium keeps following /etc/localtime.
    void overrideIdNeedsAValidZone()
    {
        QCOMPARE(timeZoneOverrideId(QString()), QByteArray());
        QCOMPARE(timeZoneOverrideId(u"   "_s), QByteArray());
        QCOMPARE(timeZoneOverrideId(u"Not/AZone"_s), QByteArray());
        QCOMPARE(timeZoneOverrideId(u"/etc/localtime"_s), QByteArray());
        QCOMPARE(timeZoneOverrideId(u" America/Regina "_s), QByteArray("America/Regina"));
    }

    void overrideExportsTzOnlyWhenSet()
    {
        const bool wasSet = qEnvironmentVariableIsSet("TZ");
        const QByteArray original = qgetenv("TZ");
        const QByteArray desktop = systemTimeZoneId();

        QCOMPARE(applyTimeZoneOverride(QString()), QByteArray());
        QCOMPARE(applyTimeZoneOverride(u"Not/AZone"_s), QByteArray());
        QCOMPARE(qEnvironmentVariableIsSet("TZ"), wasSet);
        QCOMPARE(qgetenv("TZ"), original);

        QCOMPARE(applyTimeZoneOverride(u"America/Regina"_s), QByteArray("America/Regina"));
        QCOMPARE(qgetenv("TZ"), QByteArray("America/Regina"));
        // The desktop's own zone is still reported, not the override.
        QCOMPARE(systemTimeZoneId(), desktop);

        if (wasSet) {
            qputenv("TZ", original);
        } else {
            qunsetenv("TZ");
        }
    }
};

QTEST_GUILESS_MAIN(TestTimeZone)
#include "tst_timezone.moc"
