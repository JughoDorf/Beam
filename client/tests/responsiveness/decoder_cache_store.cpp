#include "../../app/streaming/beamdecodercachestore.h"
#include <QCoreApplication>
#include <QSettings>
#include <QTemporaryDir>
#undef NDEBUG
#include <cassert>
#include <iostream>

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName("BeamTests");
    QCoreApplication::setApplicationName("WindowCapability");
    QTemporaryDir temporary;
    assert(temporary.isValid());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, temporary.path());
    const std::string first = "beam=2.3.4;gpu=first;driver=1;out=1920x1080";
    const std::string changed = "beam=2.3.4;gpu=first;driver=2;out=1920x1080";
    {
        QSettings settings;
        settings.setValue("beamstream/vulkanwindow", true); // Old transient failure is not a capability.
        settings.setValue("vsync", true);
        settings.sync();
        assert(settings.status() == QSettings::NoError);
        assert(settings.fileName().startsWith(temporary.path()));
    }
    assert(!BeamDecoderCacheStore::needsVulkanWindow(first));
    BeamDecoderCacheStore::rememberVulkanWindow("");
    assert(!BeamDecoderCacheStore::needsVulkanWindow(first));
    BeamDecoderCacheStore::rememberVulkanWindow(first);
    {
        QSettings settings;
        settings.sync();
        assert(!settings.contains("beamstream/vulkanwindow"));
        assert(settings.value("vsync").toBool());
        assert(settings.value("beamstream/vulkanwindowfingerprint").toString().toStdString() == first);
    }
    assert(BeamDecoderCacheStore::needsVulkanWindow(first));
    assert(!BeamDecoderCacheStore::needsVulkanWindow(changed));
    assert(!BeamDecoderCacheStore::needsVulkanWindow(""));
    BeamDecoderCacheStore::rememberVulkanWindow(changed);
    assert(!BeamDecoderCacheStore::needsVulkanWindow(first));
    assert(BeamDecoderCacheStore::needsVulkanWindow(changed));
    std::cout << "PASS: actual settings persistence, legacy failure ignored, unrelated preferences retained and fingerprint invalidation\n";
}
