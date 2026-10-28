#include "beamdecodercachestore.h"
#include "beamwindowpolicy.h"
#include "../beamversion.h"

#include <QSettings>
#include <QSysInfo>

#ifdef Q_OS_WIN32
#include <audioclient.h>
#include <dxgi1_6.h>
#include <mmdeviceapi.h>
#include <wrl/client.h>
#endif

namespace {
const char* const k_Group = "beamdecodercache";
}

bool BeamDecoderCacheStore::needsVulkanWindow(const std::string& fingerprint)
{
    return BeamWindowFallback::rememberedFor(fingerprint,
        QSettings().value("beamstream/vulkanwindowfingerprint").toString().toStdString());
}

void BeamDecoderCacheStore::rememberVulkanWindow(const std::string& fingerprint)
{
    if (!fingerprint.empty()) {
        QSettings settings;
        settings.setValue("beamstream/vulkanwindowfingerprint", QString::fromStdString(fingerprint));
        // Older versions remembered every failure globally, even a transient one.
        settings.remove("beamstream/vulkanwindow");
    }
}

std::string BeamDecoderCacheStore::systemFingerprint()
{
#ifdef Q_OS_WIN32
    using Microsoft::WRL::ComPtr;
    ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        return {};
    }

    QString text = QStringLiteral("beam=%1;os=%2").arg(QStringLiteral(BEAM_VERSION_STR), QSysInfo::kernelVersion());
    ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; i++) {
        DXGI_ADAPTER_DESC1 desc = {};
        LARGE_INTEGER driver = {};
        adapter->GetDesc1(&desc);
        // The user-mode driver version changes with every driver update.
        adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driver);
        text += QStringLiteral(";gpu=%1:%2:%3:%4:%5:%6")
                    .arg(desc.VendorId, 0, 16).arg(desc.DeviceId, 0, 16).arg(desc.SubSysId, 0, 16)
                    .arg(desc.Revision).arg(driver.QuadPart).arg(desc.Flags);

        ComPtr<IDXGIOutput> output;
        for (UINT j = 0; adapter->EnumOutputs(j, &output) != DXGI_ERROR_NOT_FOUND; j++) {
            DXGI_OUTPUT_DESC outputDesc = {};
            output->GetDesc(&outputDesc);
            int colorSpace = -1, bitsPerColor = 0;
            ComPtr<IDXGIOutput6> output6;
            DXGI_OUTPUT_DESC1 outputDesc1 = {};
            if (SUCCEEDED(output.As(&output6)) && SUCCEEDED(output6->GetDesc1(&outputDesc1))) {
                colorSpace = outputDesc1.ColorSpace;
                bitsPerColor = outputDesc1.BitsPerColor;
            }
            const RECT& r = outputDesc.DesktopCoordinates;
            text += QStringLiteral(";out=%1:%2,%3,%4,%5:%6:%7:%8")
                        .arg(QString::fromWCharArray(outputDesc.DeviceName))
                        .arg(r.left).arg(r.top).arg(r.right).arg(r.bottom)
                        .arg(outputDesc.Rotation).arg(colorSpace).arg(bitsPerColor);
            output.Reset();
        }
        adapter.Reset();
    }
    return text.toStdString();
#else
    return {};
#endif
}

std::string BeamDecoderCacheStore::defaultAudioEndpoint()
{
#ifdef Q_OS_WIN32
    using Microsoft::WRL::ComPtr;
    // SDL's WASAPI backend opens the default console render endpoint.
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    LPWSTR id = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) || FAILED(device->GetId(&id))) {
        return {};
    }
    QString text = QString::fromWCharArray(id);
    CoTaskMemFree(id);

    // A different speaker configuration keeps the endpoint ID but changes the mix format.
    ComPtr<IAudioClient> client;
    WAVEFORMATEX* format = nullptr;
    if (FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()))) ||
        FAILED(client->GetMixFormat(&format))) {
        return {};
    }
    text += QStringLiteral("|%1|%2").arg(format->nChannels).arg(format->nSamplesPerSec);
    CoTaskMemFree(format);
    return text.toStdString();
#else
    return {};
#endif
}

std::unique_ptr<BeamDecoderCache> BeamDecoderCacheStore::load()
{
    if (qEnvironmentVariable("BEAM_DECODER_CACHE") == QStringLiteral("0")) {
        return nullptr;
    }
    std::string fingerprint = systemFingerprint();
    if (fingerprint.empty()) {
        return nullptr;
    }

    QSettings settings;
    settings.beginGroup(k_Group);
    const std::string stored = settings.value("fingerprint").toString().toStdString();
    std::map<std::string, std::string> entries;
    settings.beginGroup("entries");
    for (const QString& key : settings.childKeys()) {
        entries[key.toStdString()] = settings.value(key).toString().toStdString();
    }
    return std::make_unique<BeamDecoderCache>(std::move(fingerprint), stored, std::move(entries));
}

void BeamDecoderCacheStore::save(BeamDecoderCache& cache)
{
    if (!cache.dirty()) {
        return;
    }
    QSettings settings;
    settings.remove(k_Group);
    settings.beginGroup(k_Group);
    settings.setValue("fingerprint", QString::fromStdString(cache.fingerprint()));
    settings.beginGroup("entries");
    for (const auto& entry : cache.entries()) {
        settings.setValue(QString::fromStdString(entry.first), QString::fromStdString(entry.second));
    }
    settings.endGroup();
    settings.endGroup();
    settings.sync();
    cache.saved();
}
