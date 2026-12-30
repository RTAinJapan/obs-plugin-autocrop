#include "crop-bar.hpp"
#include "grabber.hpp"

#include <obs-frontend-api.h>
#include <obs-module.h>

#include <QApplication>
#include <QEvent>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-plugin-autocrop", "ja-JP")

namespace {

// フィルタ画面が開かれたら操作欄を差し込む。OBS にはこの画面を拡張する API が無い。
class DialogWatcher : public QObject {
public:
	using QObject::QObject;

protected:
	bool eventFilter(QObject *object, QEvent *event) override
	{
		if (event->type() == QEvent::Show && object->isWidgetType() &&
		    object->objectName() == QLatin1String("OBSBasicFilters"))
			CropBar::install(static_cast<QWidget *>(object));
		return false;
	}
};

DialogWatcher *watcher = nullptr;

void releaseAll()
{
	for (QWidget *top : QApplication::topLevelWidgets()) {
		if (auto *bar = top->findChild<QWidget *>(QStringLiteral("autoCropBar")))
			static_cast<CropBar *>(bar)->release();
	}
}

void onFrontendEvent(obs_frontend_event event, void *)
{
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		Grabber::removeStaleProbes();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_EXIT:
		releaseAll();
		break;
	default:
		break;
	}
}

} // namespace

bool obs_module_load(void)
{
	Grabber::registerProbe();
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	watcher = new DialogWatcher(qApp);
	qApp->installEventFilter(watcher);
	blog(LOG_INFO, "[obs-plugin-autocrop] loaded (version %s)", PLUGIN_VERSION);
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
	if (qApp && watcher)
		qApp->removeEventFilter(watcher);
	delete watcher;
	watcher = nullptr;
}
