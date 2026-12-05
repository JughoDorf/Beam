#pragma once

#include <memory>
#include <vector>

#ifndef FILE_DEVICE_UNKNOWN
#define FILE_DEVICE_UNKNOWN 0x00000022
#endif

#include <ddk/d4iface.h>
#include <ddk/d4drvif.h>
#include <sudovda/sudovda.h>

namespace VDISPLAY {
	enum class DRIVER_STATUS {
		UNKNOWN              = 1,
		OK                   = 0,
		FAILED               = -1,
		VERSION_INCOMPATIBLE = -2,
		WATCHDOG_FAILED      = -3
	};

	DRIVER_STATUS driverStatus();
	DRIVER_STATUS ensureDriver();
	void shutdownDriver();
	bool setRenderAdapterByName(const std::wstring& adapterName);
	struct monitor_t;
	struct release_monitor_t {
		void operator()(monitor_t*) const noexcept;
	};
	using monitor_ptr = std::unique_ptr<monitor_t, release_monitor_t>;
	const std::wstring& displayName(const monitor_t& monitor);
	LONG configureMonitor(const monitor_t& monitor, uint32_t width, uint32_t height, uint32_t refresh_millihz, bool isolated);
	monitor_ptr createVirtualDisplay(
		const char* s_client_uid,
		const char* s_client_name,
		uint32_t width,
		uint32_t height,
		uint32_t fps,
		const GUID& guid
	);
}
