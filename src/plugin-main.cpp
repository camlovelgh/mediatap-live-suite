#include <obs-module.h>
#include <obs-frontend-api.h>

#include <QMainWindow>
#include <QPointer>

#include "dock-widget.hpp"
#include "modules/scene-playout.hpp"
#include "plugin-support.hpp"

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE(PLUGIN_NAME, "en-US")

namespace {
constexpr const char *kDockId = "mediatap-live-suite-dock";
QPointer<mediatap::LiveSuiteDockWidget> g_dock_widget;
} // namespace

bool obs_module_load(void)
{
	mt_info("Loading plugin (version %s)", PLUGIN_VERSION);

	auto *main_window = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	auto *dock_widget = new mediatap::LiveSuiteDockWidget(main_window);

	const char *dock_title = mediatap::mt_text("DockTitle", "MediaTap Live Suite");
	if (!obs_frontend_add_dock_by_id(kDockId, dock_title, dock_widget)) {
		mt_error("Failed to register dock widget (id: %s)", kDockId);
		delete dock_widget;
		return false;
	}

	g_dock_widget = dock_widget;
	mediatap::registerScenePlayout();
	mt_info("Plugin loaded successfully");
	return true;
}

void obs_module_unload(void)
{
	mediatap::stopScenePlayout();
	if (g_dock_widget) {
		g_dock_widget->shutdown();
		g_dock_widget.clear();
	}

	obs_frontend_remove_dock(kDockId);
	mt_info("Plugin unloaded");
}
