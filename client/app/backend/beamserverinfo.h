#pragma once

#include <QHash>
#include <QSet>
#include <QXmlStreamReader>

// Parse the scalar host attributes once per poll, rather than restarting the
// XML reader for every field. Display modes retain the existing NvHTTP parser.
class BeamServerInfo
{
public:
    explicit BeamServerInfo(const QString& xml) : m_Xml(xml)
    {
        static const QSet<QString> fields = {
            QStringLiteral("hostname"), QStringLiteral("uniqueid"), QStringLiteral("mac"),
            QStringLiteral("ServerCodecModeSupport"), QStringLiteral("MaxLumaPixelsHEVC"),
            QStringLiteral("LocalIP"), QStringLiteral("HttpsPort"), QStringLiteral("ExternalPort"),
            QStringLiteral("ExternalIP"), QStringLiteral("state"), QStringLiteral("PairStatus"),
            QStringLiteral("currentgame"), QStringLiteral("appversion"), QStringLiteral("GfeVersion"),
            QStringLiteral("gputype"), QStringLiteral("BeamServer"), QStringLiteral("BeamVersion"), QStringLiteral("BeamUser"),
            QStringLiteral("BeamControl"), QStringLiteral("BeamGamepad"), QStringLiteral("BeamIndependentDisplays"),
            QStringLiteral("BeamPreviewSupported"), QStringLiteral("BeamActiveSessions"),
            QStringLiteral("BeamDrawingSupported"), QStringLiteral("BeamDrawing"), QStringLiteral("BeamDrawingProtocol")
        };
        m_Values.reserve(fields.size());
        QXmlStreamReader reader(xml);
        while (!reader.atEnd()) {
            if (reader.readNext() != QXmlStreamReader::StartElement) continue;
            const auto name = reader.name().toString();
            if (fields.contains(name) && !m_Values.contains(name))
                m_Values.insert(name, reader.readElementText());
        }
        m_Malformed = reader.hasError();
    }

    QString value(const QString& name) const
    {
        if (!m_Malformed) return m_Values.value(name);
        // Preserve the old first-match/partial-document behavior on malformed XML.
        QXmlStreamReader reader(m_Xml);
        while (!reader.atEnd()) {
            if (reader.readNext() == QXmlStreamReader::StartElement && reader.name() == name)
                return reader.readElementText();
        }
        return {};
    }

private:
    QString m_Xml;
    QHash<QString, QString> m_Values;
    bool m_Malformed = false;
};
