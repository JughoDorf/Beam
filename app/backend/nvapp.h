#pragma once

#include <QSettings>

class NvApp
{
public:
    NvApp() {}
    explicit NvApp(QSettings& settings);

    bool operator==(const NvApp& other) const
    {
        return id == other.id &&
                name == other.name &&
                hdrSupported == other.hdrSupported &&
                isAppCollectorGame == other.isAppCollectorGame &&
                hidden == other.hidden &&
                directLaunch == other.directLaunch &&
                beamNumber == other.beamNumber &&
                beamAll == other.beamAll &&
                beamModel == other.beamModel &&
                beamWidth == other.beamWidth &&
                beamHeight == other.beamHeight &&
                beamRefresh == other.beamRefresh &&
                beamPrimary == other.beamPrimary &&
                beamX == other.beamX &&
                beamY == other.beamY &&
                beamVirtual == other.beamVirtual;
    }

    bool operator!=(const NvApp& other) const
    {
        return !operator==(other);
    }

    bool isInitialized()
    {
        // We use isNull() instead of isEmpty() here because we want
        // to detect cases where the name is unassigned, not empty.
        return id != 0 && !name.isNull();
    }

    void
    serialize(QSettings& settings) const;

    int id = 0;
    QString name;
    bool hdrSupported = false;
    bool isAppCollectorGame = false;
    bool hidden = false;
    bool directLaunch = false;

    // Beam: the "app" is a host display
    int beamNumber = 0;     // 1-based, left to right; 0 for "all screens"
    bool beamAll = false;   // every display composed into one picture
    QString beamModel;      // monitor model, e.g. "VG259QM" or "Встроенный экран"
    int beamWidth = 0;      // pixels
    int beamHeight = 0;
    int beamRefresh = 0;    // Hz
    bool beamPrimary = false;
    int beamX = 0;          // position on the host's desktop
    int beamY = 0;
    bool beamVirtual = false;  // 1280x720 virtual screen, created for the stream
};

Q_DECLARE_METATYPE(NvApp)
