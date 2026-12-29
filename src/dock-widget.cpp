#include "dock-widget.hpp"
#include "plugin-support.hpp"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QDoubleSpinBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QMetaObject>
#include <QMimeData>
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
#include <QUrl>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shobjidl.h>
#include <propkey.h>
#endif

namespace mediatap {

class AudioMeterBar : public QWidget {
public:
	explicit AudioMeterBar(QWidget *parent = nullptr) : QWidget(parent)
	{
		setFixedHeight(10);
		setMinimumWidth(80);
	}

	void setLevelDb(float magDb, float peakDb)
	{
		const float clampedMag = std::clamp(magDb, -60.0f, 0.0f);
		const float clampedPeak = std::clamp(peakDb, -60.0f, 0.0f);
		if (std::abs(m_magDb - clampedMag) > 0.2f ||
		    std::abs(m_peakDb - clampedPeak) > 0.2f) {
			m_magDb = clampedMag;
			m_peakDb = clampedPeak;
			update();
		}
	}

	void reset()
	{
		m_magDb = -60.0f;
		m_peakDb = -60.0f;
		update();
	}

protected:
	void paintEvent(QPaintEvent *) override
	{
		QPainter p(this);
		const QRect r = rect();
		p.fillRect(r, QColor(0x16, 0x1A, 0x22));

		const float magNorm = (m_magDb + 60.0f) / 60.0f;
		const float peakNorm = (m_peakDb + 60.0f) / 60.0f;
		const int w = r.width();
		const int h = r.height();

		const int fillW = static_cast<int>(magNorm * w);
		if (fillW > 0) {
			const int greenEnd = static_cast<int>((40.0f / 60.0f) * w);
			const int yellowEnd = static_cast<int>((51.0f / 60.0f) * w);

			const int gW = std::min(fillW, greenEnd);
			if (gW > 0) {
				p.fillRect(0, 1, gW, h - 2, QColor(0x4C, 0xAF, 0x50));
			}
			if (fillW > greenEnd) {
				const int yW = std::min(fillW, yellowEnd) - greenEnd;
				if (yW > 0) {
					p.fillRect(greenEnd, 1, yW, h - 2, QColor(0xFF, 0xC1, 0x07));
				}
			}
			if (fillW > yellowEnd) {
				const int rW = fillW - yellowEnd;
				if (rW > 0) {
					p.fillRect(yellowEnd, 1, rW, h - 2, QColor(0xF4, 0x43, 0x36));
				}
			}
		}

		if (peakNorm > 0.01f) {
			const int px = std::clamp(static_cast<int>(peakNorm * w) - 1, 0, std::max(0, w - 2));
			p.fillRect(px, 0, 2, h, QColor(0xFF, 0xFF, 0xFF));
		}
	}

private:
	float m_magDb = -60.0f;
	float m_peakDb = -60.0f;
};

namespace {

enum TableCols {
	kColStatus = 0,
	kColIndex = 1,
	kColTitle = 2,
	kColDuration = 3,
	kColRepeat = 4,
	kColTransition = 5,
	kColTotal = 6,
	kColCount = 7
};

bool enumScenesCallback(void *param, obs_source_t *source)
{
	auto *list = static_cast<QStringList *>(param);
	if (!list || !source) {
		return true;
	}
	const char *name = obs_source_get_name(source);
	if (name && name[0] != '\0') {
		const QString qName = QString::fromUtf8(name);
		if (qName != QString::fromUtf8(AiClipMixer::kPublicPlayoutSceneName)) {
			list->append(qName);
		}
	}
	return true;
}

struct SourceLists {
	QStringList allSources;
	QStringList audioSources;
};

bool enumSourcesCallback(void *param, obs_source_t *source)
{
	auto *lists = static_cast<SourceLists *>(param);
	if (!lists || !source) {
		return true;
	}
	const char *name = obs_source_get_name(source);
	if (!name || name[0] == '\0') {
		return true;
	}
	const QString qName = QString::fromUtf8(name);
	lists->allSources.append(qName);

	const uint32_t flags = obs_source_get_output_flags(source);
	if ((flags & OBS_SOURCE_AUDIO) != 0) {
		lists->audioSources.append(qName);
	}
	return true;
}

const char *kBadgeReadyStyle =
	"QLabel { background-color: #2E3440; color: #A0AAB8; font-weight: bold; "
	"font-size: 10px; padding: 2px 8px; border-radius: 9px; }";

const char *kBadgePreviewStyle =
	"QLabel { background-color: #00796B; color: #FFFFFF; font-weight: bold; "
	"font-size: 10px; padding: 2px 8px; border-radius: 9px; }";

const char *kBadgeStandbyStyle =
	"QLabel { background-color: #E65100; color: #FFFFFF; font-weight: bold; "
	"font-size: 10px; padding: 2px 8px; border-radius: 9px; }";

const char *kBadgeOnAirStyle =
	"QLabel { background-color: #D32F2F; color: #FFFFFF; font-weight: bold; "
	"font-size: 10px; padding: 2px 8px; border-radius: 9px; }";

const char *kBadgePausedStyle =
	"QLabel { background-color: #F57C00; color: #FFFFFF; font-weight: bold; "
	"font-size: 10px; padding: 2px 8px; border-radius: 9px; }";

const char *kPrimaryBtnBaseStyle =
	"QPushButton { background-color: #2C3240; color: #E8ECF2; font-size: 12px; "
	"font-weight: bold; padding: 9px 8px; border: 1px solid #3B4457; border-radius: 5px; }"
	"QPushButton:hover { background-color: #394152; }"
	"QPushButton:disabled { background-color: #20242E; color: #5B6374; border-color: #282D38; }";

const char *kPrimaryStandbyActiveStyle =
	"QPushButton { background-color: #E65100; color: #FFFFFF; font-size: 12px; "
	"font-weight: bold; padding: 9px 8px; border: 1px solid #FF8F00; border-radius: 5px; }"
	"QPushButton:hover { background-color: #EF6C00; }";

const char *kPrimaryPreviewActiveStyle =
	"QPushButton { background-color: #00796B; color: #FFFFFF; font-size: 12px; "
	"font-weight: bold; padding: 9px 8px; border: 1px solid #26A69A; border-radius: 5px; }"
	"QPushButton:hover { background-color: #00897B; }";

const char *kPrimaryPlayReadyStyle =
	"QPushButton { background-color: #1E73E8; color: #FFFFFF; font-size: 13px; "
	"font-weight: bold; padding: 9px 10px; border: 1px solid #3B8AF5; border-radius: 5px; }"
	"QPushButton:hover { background-color: #2A82F8; }"
	"QPushButton:disabled { background-color: #20242E; color: #5B6374; border-color: #282D38; }";

const char *kPrimaryPlayStandbyStyle =
	"QPushButton { background-color: #2E7D32; color: #FFFFFF; font-size: 13px; "
	"font-weight: bold; padding: 9px 10px; border: 1px solid #43A047; border-radius: 5px; }"
	"QPushButton:hover { background-color: #388E3C; }";

const char *kPrimaryPlayOnAirStyle =
	"QPushButton { background-color: #D32F2F; color: #FFFFFF; font-size: 13px; "
	"font-weight: bold; padding: 9px 10px; border: 1px solid #EF5350; border-radius: 5px; }"
	"QPushButton:hover { background-color: #E53935; }";

const char *kPrimaryReturnStyle =
	"QPushButton { background-color: #4A2328; color: #FFCDD2; font-size: 12px; "
	"font-weight: bold; padding: 9px 8px; border: 1px solid #8E3A42; border-radius: 5px; }"
	"QPushButton:hover { background-color: #6B2A32; color: #FFFFFF; }"
	"QPushButton:disabled { background-color: #20242E; color: #5B6374; border-color: #282D38; }";

const char *kSubCtrlBaseStyle =
	"QPushButton { background-color: #252A36; color: #D6DCE6; font-size: 11px; "
	"font-weight: bold; padding: 6px 6px; border: 1px solid #343C4E; border-radius: 4px; }"
	"QPushButton:hover { background-color: #323949; color: #FFFFFF; }"
	"QPushButton:disabled { background-color: #1D212B; color: #565E6E; border-color: #262B36; }";

const char *kSubCtrlActiveStyle =
	"QPushButton { background-color: #F57C00; color: #FFFFFF; font-size: 11px; "
	"font-weight: bold; padding: 6px 6px; border: 1px solid #FFA726; border-radius: 4px; }"
	"QPushButton:hover { background-color: #FB8C00; }";

const char *kSettingsBtnStyle =
	"QPushButton { background-color: #2C3240; color: #D6DCE6; font-size: 11px; "
	"font-weight: bold; padding: 4px 10px; border: 1px solid #3B4457; border-radius: 4px; }"
	"QPushButton:hover { background-color: #394152; color: #FFFFFF; }"
	"QPushButton:checked { background-color: #1E73E8; color: #FFFFFF; border-color: #3B8AF5; }";

const char *kQuickEmergencyBtnStyle =
	"QPushButton { background-color: #3A1D22; color: #FFCDD2; font-size: 11px; "
	"font-weight: bold; padding: 4px 8px; border: 1px solid #8E3A42; border-radius: 4px; }"
	"QPushButton:hover { background-color: #6B2A32; color: #FFFFFF; }";

const char *kRemainNormalStyle =
	"QLabel { color: #69F0AE; font-family: 'Consolas', 'Courier New', monospace; "
	"font-size: 21pt; font-weight: bold; }";

const char *kRemainWarn5sStyle =
	"QLabel { color: #FFA726; font-family: 'Consolas', 'Courier New', monospace; "
	"font-size: 21pt; font-weight: bold; }";

const char *kRemainWarn3sStyle =
	"QLabel { color: #FF5252; font-family: 'Consolas', 'Courier New', monospace; "
	"font-size: 21pt; font-weight: bold; }";

} // namespace

int64_t LiveSuiteDockWidget::probeMediaDurationMs(const QString &filePath)
{
#ifdef _WIN32
	if (filePath.isEmpty()) {
		return 0;
	}
	const std::wstring wPath = QDir::toNativeSeparators(filePath).toStdWString();
	IPropertyStore *store = nullptr;
	HRESULT hr = SHGetPropertyStoreFromParsingName(
		wPath.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(&store));
	if (FAILED(hr) || !store) {
		return 0;
	}

	PROPVARIANT prop;
	PropVariantInit(&prop);
	int64_t durationMs = 0;
	if (SUCCEEDED(store->GetValue(PKEY_Media_Duration, &prop))) {
		if (prop.vt == VT_UI8) {
			durationMs = static_cast<int64_t>(prop.uhVal.QuadPart / 10000ULL);
		} else if (prop.vt == VT_I8) {
			durationMs = static_cast<int64_t>(prop.hVal.QuadPart / 10000LL);
		}
		PropVariantClear(&prop);
	}
	store->Release();
	return std::max<int64_t>(0, durationMs);
#else
	Q_UNUSED(filePath);
	return 0;
#endif
}

bool LiveSuiteDockWidget::isSupportedVideoFile(const QString &filePath)
{
	const QString ext = QFileInfo(filePath).suffix().toLower();
	return ext == QStringLiteral("mp4") || ext == QStringLiteral("mov") ||
	       ext == QStringLiteral("mkv") || ext == QStringLiteral("webm") ||
	       ext == QStringLiteral("avi");
}

QString LiveSuiteDockWidget::formatHms(int64_t ms)
{
	const int64_t totalSec = std::max<int64_t>(0, ms / 1000);
	const int64_t hrs = totalSec / 3600;
	const int64_t mins = (totalSec % 3600) / 60;
	const int64_t secs = totalSec % 60;
	return QStringLiteral("%1:%2:%3")
		.arg(hrs, 2, 10, QLatin1Char('0'))
		.arg(mins, 2, 10, QLatin1Char('0'))
		.arg(secs, 2, 10, QLatin1Char('0'));
}

QString LiveSuiteDockWidget::formatMsShort(int64_t ms)
{
	if (ms <= 0) {
		return QStringLiteral("--:--");
	}
	const int64_t totalSec = (ms + 500) / 1000;
	const int64_t hrs = totalSec / 3600;
	const int64_t mins = (totalSec % 3600) / 60;
	const int64_t secs = totalSec % 60;
	if (hrs > 0) {
		return QStringLiteral("%1:%2:%3")
			.arg(hrs, 2, 10, QLatin1Char('0'))
			.arg(mins, 2, 10, QLatin1Char('0'))
			.arg(secs, 2, 10, QLatin1Char('0'));
	}
	return QStringLiteral("%1:%2")
		.arg(mins, 2, 10, QLatin1Char('0'))
		.arg(secs, 2, 10, QLatin1Char('0'));
}

LiveSuiteDockWidget::LiveSuiteDockWidget(QWidget *parent)
	: QWidget(parent),
	  m_countdownTimer(new QTimer(this)),
	  m_volumeSaveTimer(new QTimer(this)),
	  m_aiClipMixer(new AiClipMixer(this))
{
	m_countdownTimer->setInterval(50);
	connect(m_countdownTimer, &QTimer::timeout,
		this, &LiveSuiteDockWidget::onCountdownTick);

	m_volumeSaveTimer->setSingleShot(true);
	m_volumeSaveTimer->setInterval(300);
	connect(m_volumeSaveTimer, &QTimer::timeout, this, [this]() {
		if (!m_shuttingDown && m_aiClipMixer && m_mediaVolumeSlider) {
			const double db = static_cast<double>(m_mediaVolumeSlider->value()) / 10.0;
			m_aiClipMixer->setMediaVolumeDb(db, true);
		}
	});

	m_aiClipMixer->setQueueCallbacks(
		[this]() { return peekNextClipForQueue(); },
		[this](const QString &itemId) { commitNextClip(itemId); });

	setupUi();
	setAcceptDrops(true);
	applyDockStyleSheet();
	refreshLists();
	loadPlaylistsFromConfig();
	updateTransportState();
	registerHotkeys();

	connect(m_aiClipMixer, &AiClipMixer::playStateChanged,
		this, &LiveSuiteDockWidget::onPlayStateChanged);
	connect(m_aiClipMixer, &AiClipMixer::pauseStateChanged,
		this, &LiveSuiteDockWidget::onPauseStateChanged);
	connect(m_aiClipMixer, &AiClipMixer::returnedToLive,
		this, &LiveSuiteDockWidget::onReturnedToLive);
	connect(m_aiClipMixer, &AiClipMixer::returnFailed, this, [this](const QString &reason) {
		if (m_modeHintLabel) {
			m_modeHintLabel->setText(QStringLiteral("오류: ") + reason);
			m_modeHintLabel->setStyleSheet(QStringLiteral("color: #FF5252; font-size: 11px;"));
		}
		if (m_nowPlayingLabel) {
			m_nowPlayingLabel->setText(reason);
		}
	});

	obs_frontend_add_event_callback(&LiveSuiteDockWidget::onFrontendEvent, this);
	obs_frontend_add_save_callback(&LiveSuiteDockWidget::onFrontendSave, this);
}

LiveSuiteDockWidget::~LiveSuiteDockWidget()
{
	shutdown();
}

void LiveSuiteDockWidget::shutdown()
{
	if (m_shuttingDown) {
		return;
	}
	m_shuttingDown = true;

	if (m_countdownTimer && m_countdownTimer->isActive()) {
		m_countdownTimer->stop();
	}
	if (m_volumeSaveTimer && m_volumeSaveTimer->isActive()) {
		m_volumeSaveTimer->stop();
	}

	obs_frontend_remove_save_callback(&LiveSuiteDockWidget::onFrontendSave, this);
	obs_frontend_remove_event_callback(&LiveSuiteDockWidget::onFrontendEvent, this);
	unregisterHotkeys();

	if (m_aiClipMixer) {
		m_aiClipMixer->shutdown();
	}
}

void LiveSuiteDockWidget::registerHotkeys()
{
	m_hkCueStandby = obs_hotkey_register_frontend(
		"mediatap_cue_standby",
		"[MediaTap] 프리뷰 대기 (첫 프레임 준비)",
		[](void *userData, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (!pressed || !userData) return;
			QPointer<LiveSuiteDockWidget> safe(static_cast<LiveSuiteDockWidget *>(userData));
			QMetaObject::invokeMethod(safe.data(), [safe]() {
				if (safe && !safe->m_shuttingDown) safe->onStandbyCueClicked();
			}, Qt::QueuedConnection);
		},
		this);

	m_hkPlayStart = obs_hotkey_register_frontend(
		"mediatap_play_start",
		"[MediaTap] 영상 송출 / 재생 시작",
		[](void *userData, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (!pressed || !userData) return;
			QPointer<LiveSuiteDockWidget> safe(static_cast<LiveSuiteDockWidget *>(userData));
			QMetaObject::invokeMethod(safe.data(), [safe]() {
				if (safe && !safe->m_shuttingDown) safe->onPlayClicked();
			}, Qt::QueuedConnection);
		},
		this);

	m_hkPauseToggle = obs_hotkey_register_frontend(
		"mediatap_pause_toggle",
		"[MediaTap] 첫 프레임 정지 / 다시 재생",
		[](void *userData, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (!pressed || !userData) return;
			QPointer<LiveSuiteDockWidget> safe(static_cast<LiveSuiteDockWidget *>(userData));
			QMetaObject::invokeMethod(safe.data(), [safe]() {
				if (safe && !safe->m_shuttingDown) safe->onPauseResumeClicked();
			}, Qt::QueuedConnection);
		},
		this);

	m_hkReturnNow = obs_hotkey_register_frontend(
		"mediatap_return_now",
		"[MediaTap] 즉시 복귀 (실사 씬 전환)",
		[](void *userData, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (!pressed || !userData) return;
			QPointer<LiveSuiteDockWidget> safe(static_cast<LiveSuiteDockWidget *>(userData));
			QMetaObject::invokeMethod(safe.data(), [safe]() {
				if (safe && !safe->m_shuttingDown) safe->onStopReturnClicked();
			}, Qt::QueuedConnection);
		},
		this);

	m_hkNextClip = obs_hotkey_register_frontend(
		"mediatap_next_clip",
		"[MediaTap] 다음 영상으로 전환",
		[](void *userData, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (!pressed || !userData) return;
			QPointer<LiveSuiteDockWidget> safe(static_cast<LiveSuiteDockWidget *>(userData));
			QMetaObject::invokeMethod(safe.data(), [safe]() {
				if (safe && !safe->m_shuttingDown) safe->onNextClipClicked();
			}, Qt::QueuedConnection);
		},
		this);

	m_hkEmergency = obs_hotkey_register_frontend(
		"mediatap_emergency_recover",
		"[MediaTap] 긴급 복구 / 마이크 즉시 원복",
		[](void *userData, obs_hotkey_id, obs_hotkey_t *, bool pressed) {
			if (!pressed || !userData) return;
			QPointer<LiveSuiteDockWidget> safe(static_cast<LiveSuiteDockWidget *>(userData));
			QMetaObject::invokeMethod(safe.data(), [safe]() {
				if (safe && !safe->m_shuttingDown) safe->onEmergencyRecoverClicked();
			}, Qt::QueuedConnection);
		},
		this);
}

void LiveSuiteDockWidget::unregisterHotkeys()
{
	auto unreg = [](obs_hotkey_id &id) {
		if (id != OBS_INVALID_HOTKEY_ID) {
			obs_hotkey_unregister(id);
			id = OBS_INVALID_HOTKEY_ID;
		}
	};
	unreg(m_hkCueStandby);
	unreg(m_hkPlayStart);
	unreg(m_hkPauseToggle);
	unreg(m_hkReturnNow);
	unreg(m_hkNextClip);
	unreg(m_hkEmergency);
}

void LiveSuiteDockWidget::onFrontendSave(obs_data_t *save_data, bool saving, void *private_data)
{
	auto *self = static_cast<LiveSuiteDockWidget *>(private_data);
	if (!self || self->m_shuttingDown || !save_data) {
		return;
	}

	struct Entry {
		const char *key;
		obs_hotkey_id id;
	};
	const Entry entries[] = {
		{"cue_standby", self->m_hkCueStandby},
		{"play_start", self->m_hkPlayStart},
		{"pause_toggle", self->m_hkPauseToggle},
		{"return_now", self->m_hkReturnNow},
		{"next_clip", self->m_hkNextClip},
		{"emergency_recover", self->m_hkEmergency}
	};

	if (saving) {
		obs_data_t *hkObj = obs_data_create();
		for (const Entry &e : entries) {
			if (e.id != OBS_INVALID_HOTKEY_ID) {
				obs_data_array_t *arr = obs_hotkey_save(e.id);
				obs_data_set_array(hkObj, e.key, arr);
				obs_data_array_release(arr);
			}
		}
		obs_data_set_obj(save_data, "mediatap_live_suite_hotkeys", hkObj);
		obs_data_release(hkObj);
	} else {
		obs_data_t *hkObj = obs_data_get_obj(save_data, "mediatap_live_suite_hotkeys");
		if (hkObj) {
			for (const Entry &e : entries) {
				if (e.id != OBS_INVALID_HOTKEY_ID) {
					obs_data_array_t *arr = obs_data_get_array(hkObj, e.key);
					obs_hotkey_load(e.id, arr);
					obs_data_array_release(arr);
				}
			}
			obs_data_release(hkObj);
		}
	}
}

void LiveSuiteDockWidget::dragEnterEvent(QDragEnterEvent *event)
{
	if (!event || !event->mimeData() || !event->mimeData()->hasUrls()) {
		return;
	}
	for (const QUrl &url : event->mimeData()->urls()) {
		if (!url.isLocalFile()) {
			continue;
		}
		const QFileInfo fi(url.toLocalFile());
		if (fi.isDir() || (fi.isFile() && isSupportedVideoFile(fi.filePath()))) {
			event->acceptProposedAction();
			return;
		}
	}
}

void LiveSuiteDockWidget::dropEvent(QDropEvent *event)
{
	if (!event || !event->mimeData() || !event->mimeData()->hasUrls()) {
		return;
	}

	QStringList collected;
	for (const QUrl &url : event->mimeData()->urls()) {
		if (!url.isLocalFile()) {
			continue;
		}
		const QFileInfo fi(url.toLocalFile());
		if (fi.isDir()) {
			QDir dir(fi.filePath());
			const QStringList filters = {
				QStringLiteral("*.mp4"), QStringLiteral("*.mov"),
				QStringLiteral("*.mkv"), QStringLiteral("*.webm"),
				QStringLiteral("*.avi")
			};
			const QFileInfoList files = dir.entryInfoList(
				filters, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);
			for (const QFileInfo &sub : files) {
				collected.append(sub.absoluteFilePath());
			}
		} else if (fi.isFile() && isSupportedVideoFile(fi.filePath())) {
			collected.append(fi.absoluteFilePath());
		}
	}

	if (!collected.isEmpty()) {
		appendVideoFiles(collected);
		event->acceptProposedAction();
	}
}

void LiveSuiteDockWidget::onFrontendEvent(enum obs_frontend_event event, void *data)
{
	auto *self = static_cast<LiveSuiteDockWidget *>(data);
	if (!self || self->m_shuttingDown) {
		return;
	}

	QPointer<LiveSuiteDockWidget> safeSelf(self);
	QMetaObject::invokeMethod(
		self,
		[safeSelf, event]() {
			if (!safeSelf || safeSelf->m_shuttingDown) {
				return;
			}

			if (event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING ||
			    event == OBS_FRONTEND_EVENT_EXIT) {
				if (safeSelf->m_aiClipMixer) {
					safeSelf->m_aiClipMixer->onSceneCollectionReset();
				}
			} else if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING ||
				   event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED) {
				if (safeSelf->m_aiClipMixer) {
					safeSelf->m_aiClipMixer->ensurePlayoutSceneReady();
				}
				safeSelf->refreshLists();
			} else if (event == OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED ||
				   event == OBS_FRONTEND_EVENT_TRANSITION_LIST_CHANGED) {
				safeSelf->refreshLists();
			} else if (event == OBS_FRONTEND_EVENT_STUDIO_MODE_ENABLED ||
				   event == OBS_FRONTEND_EVENT_STUDIO_MODE_DISABLED ||
				   event == OBS_FRONTEND_EVENT_PREVIEW_SCENE_CHANGED) {
				safeSelf->updateTransportState();
			} else if (event == OBS_FRONTEND_EVENT_TRANSITION_STOPPED &&
				   safeSelf->m_aiClipMixer) {
				safeSelf->m_aiClipMixer->onTransitionStopped();
			} else if (event == OBS_FRONTEND_EVENT_SCENE_CHANGED &&
				   safeSelf->m_aiClipMixer) {
				safeSelf->m_aiClipMixer->onExternalSceneChanged();
			}
		},
		Qt::QueuedConnection);
}

void LiveSuiteDockWidget::applyDockStyleSheet()
{
	setStyleSheet(QStringLiteral(
		"QTableWidget {"
		"  background-color: #161A22;"
		"  alternate-background-color: #1B202A;"
		"  color: #E2E7F0;"
		"  gridline-color: #262C3A;"
		"  border: 1px solid #2A3140;"
		"  border-radius: 5px;"
		"  selection-background-color: #1E62D0;"
		"  selection-color: #FFFFFF;"
		"  font-size: 12px;"
		"}"
		"QHeaderView::section {"
		"  background-color: #202531;"
		"  color: #A9B3C4;"
		"  border: none;"
		"  border-bottom: 1px solid #2E3545;"
		"  padding: 4px 4px;"
		"  font-weight: bold;"
		"  font-size: 11px;"
		"}"
		"QProgressBar {"
		"  background-color: #262C3A;"
		"  border: none;"
		"  border-radius: 4px;"
		"}"
		"QProgressBar::chunk {"
		"  background-color: #69F0AE;"
		"  border-radius: 4px;"
		"}"
	));
}

void LiveSuiteDockWidget::setupUi()
{
	setMinimumSize(280, 220);
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

	auto *outerLayout = new QVBoxLayout(this);
	outerLayout->setContentsMargins(0, 0, 0, 0);
	outerLayout->setSpacing(0);

	auto *scrollArea = new QScrollArea(this);
	scrollArea->setWidgetResizable(true);
	scrollArea->setFrameShape(QFrame::NoFrame);
	scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	outerLayout->addWidget(scrollArea);

	auto *contentWidget = new QWidget(scrollArea);
	scrollArea->setWidget(contentWidget);

	auto *mainLayout = new QVBoxLayout(contentWidget);
	mainLayout->setContentsMargins(8, 8, 8, 8);
	mainLayout->setSpacing(7);

	// 1) Top Playlist Selector + Gear Settings Toggle
	auto *topBar = new QHBoxLayout();
	topBar->setSpacing(6);
	auto *plLabel = new QLabel(
		QString::fromUtf8(mt_text("LabelPlaylist", "플레이리스트")), contentWidget);
	plLabel->setStyleSheet(QStringLiteral("font-weight: bold; color: #C5CDD9;"));

	m_playlistCombo = new QComboBox(contentWidget);
	m_playlistCombo->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

	m_quickEmergencyButton = new QPushButton(QStringLiteral("마이크 원복"), contentWidget);
	m_quickEmergencyButton->setStyleSheet(QString::fromUtf8(kQuickEmergencyBtnStyle));
	m_quickEmergencyButton->setToolTip(
		QStringLiteral("비상 시 즉시 마이크 음소거를 해제하고 복귀 씬으로 강제 복귀합니다"));

	m_settingsToggleButton = new QPushButton(QStringLiteral("설정"), contentWidget);
	m_settingsToggleButton->setCheckable(true);
	m_settingsToggleButton->setChecked(false);
	m_settingsToggleButton->setStyleSheet(QString::fromUtf8(kSettingsBtnStyle));
	m_settingsToggleButton->setToolTip(
		QString::fromUtf8(mt_text("TooltipSettings", "복귀 씬 / 마이크 / 고급 설정 열기")));

	topBar->addWidget(plLabel);
	topBar->addWidget(m_playlistCombo, 1);
	topBar->addWidget(m_quickEmergencyButton);
	topBar->addWidget(m_settingsToggleButton);
	mainLayout->addLayout(topBar);

	// 2) ON AIR Monitor Card
	auto *monitorCard = new QFrame(contentWidget);
	monitorCard->setStyleSheet(QStringLiteral(
		"QFrame#monitorCard { background-color: #131720; border: 1px solid #2A3140; "
		"border-radius: 6px; }"));
	monitorCard->setObjectName(QStringLiteral("monitorCard"));
	auto *monLayout = new QVBoxLayout(monitorCard);
	monLayout->setContentsMargins(10, 8, 10, 8);
	monLayout->setSpacing(5);

	auto *monHeader = new QHBoxLayout();
	monHeader->setSpacing(8);
	m_onAirBadge = new QLabel(QStringLiteral("● READY"), monitorCard);
	m_onAirBadge->setStyleSheet(QString::fromUtf8(kBadgeReadyStyle));
	m_onAirBadge->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

	m_nowPlayingLabel = new QLabel(
		QString::fromUtf8(mt_text("LabelNowPlayingNone", "대기 중")), monitorCard);
	m_nowPlayingLabel->setStyleSheet(
		QStringLiteral("color: #FFFFFF; font-size: 13px; font-weight: bold;"));
	m_nowPlayingLabel->setWordWrap(false);

	m_clipRepeatLabel = new QLabel(QString(), monitorCard);
	m_clipRepeatLabel->setStyleSheet(
		QStringLiteral("color: #B0BAC9; font-size: 11px; font-weight: bold;"));
	m_clipRepeatLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

	monHeader->addWidget(m_onAirBadge);
	monHeader->addWidget(m_nowPlayingLabel, 1);
	monHeader->addWidget(m_clipRepeatLabel);
	monLayout->addLayout(monHeader);

	auto *timeRow = new QHBoxLayout();
	timeRow->setSpacing(8);
	m_elapsedLabel = new QLabel(QStringLiteral("00:00:00"), monitorCard);
	m_elapsedLabel->setAlignment(Qt::AlignCenter);
	m_elapsedLabel->setStyleSheet(QStringLiteral(
		"QLabel { color: #FFFFFF; font-family: 'Consolas', 'Courier New', monospace; "
		"font-size: 21pt; font-weight: bold; }"));

	m_countdownLabel = new QLabel(QStringLiteral("-00:00:00"), monitorCard);
	m_countdownLabel->setAlignment(Qt::AlignCenter);
	m_countdownLabel->setStyleSheet(QString::fromUtf8(kRemainNormalStyle));

	timeRow->addWidget(m_elapsedLabel, 1);
	timeRow->addWidget(m_countdownLabel, 1);
	monLayout->addLayout(timeRow);

	auto *progRow = new QHBoxLayout();
	progRow->setSpacing(8);
	m_progressBar = new QProgressBar(monitorCard);
	m_progressBar->setRange(0, 100);
	m_progressBar->setValue(0);
	m_progressBar->setTextVisible(false);
	m_progressBar->setFixedHeight(8);

	m_progressPercentLabel = new QLabel(QStringLiteral("0 %"), monitorCard);
	m_progressPercentLabel->setFixedWidth(36);
	m_progressPercentLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	m_progressPercentLabel->setStyleSheet(
		QStringLiteral("color: #C5CDD9; font-size: 11px; font-family: 'Consolas', monospace;"));

	progRow->addWidget(m_progressBar, 1);
	progRow->addWidget(m_progressPercentLabel);
	monLayout->addLayout(progRow);

	auto *nextRow = new QHBoxLayout();
	nextRow->setSpacing(6);
	auto *nextTitle = new QLabel(QStringLiteral("NEXT"), monitorCard);
	nextTitle->setStyleSheet(
		QStringLiteral("color: #7E8899; font-size: 11px; font-weight: bold;"));
	m_nextClipLabel = new QLabel(QStringLiteral("-"), monitorCard);
	m_nextClipLabel->setStyleSheet(QStringLiteral("color: #D6DCE6; font-size: 11px;"));
	nextRow->addWidget(nextTitle);
	nextRow->addWidget(m_nextClipLabel, 1);
	monLayout->addLayout(nextRow);

	// Compact auto-showing audio meter inside monitor card
	m_audioMeterContainer = new QWidget(monitorCard);
	auto *meterLayout = new QHBoxLayout(m_audioMeterContainer);
	meterLayout->setContentsMargins(0, 2, 0, 0);
	meterLayout->setSpacing(6);
	auto *meterTitle = new QLabel(QStringLiteral("AUD"), m_audioMeterContainer);
	meterTitle->setStyleSheet(QStringLiteral("font-size: 10px; color: #7E8899; font-weight: bold;"));
	m_audioMeterBar = new AudioMeterBar(m_audioMeterContainer);
	m_audioPeakLabel = new QLabel(QStringLiteral("-inf dB"), m_audioMeterContainer);
	m_audioPeakLabel->setFixedWidth(52);
	m_audioPeakLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	m_audioPeakLabel->setStyleSheet(
		QStringLiteral("font-family: 'Consolas', monospace; font-size: 10px; color: #B0BAC9;"));
	meterLayout->addWidget(meterTitle);
	meterLayout->addWidget(m_audioMeterBar, 1);
	meterLayout->addWidget(m_audioPeakLabel);
	m_audioMeterContainer->setVisible(false);
	monLayout->addWidget(m_audioMeterContainer);

	mainLayout->addWidget(monitorCard);

	// 3) 2-Row Broadcast Control Bar (Row 1: Primary Playout, Row 2: Live Sub-Controls)
	auto *primaryBar = new QHBoxLayout();
	primaryBar->setSpacing(6);

	m_standbyCueButton = new QPushButton(QStringLiteral("프리뷰 대기"), contentWidget);
	m_standbyCueButton->setToolTip(
		QStringLiteral("라이브 카메라를 유지한 채 선택한 영상을 프리뷰(PVW) 창에 첫 프레임 정지 상태로 준비합니다\n"
			       "(이후 스트림덱의 스팅거/Cut/Fade 전환 버튼을 누르면 즉시 자동 재생됩니다)"));
	m_standbyCueButton->setStyleSheet(QString::fromUtf8(kPrimaryBtnBaseStyle));

	m_videoCueButton = new QPushButton(QStringLiteral("▶ 영상 송출"), contentWidget);
	m_videoCueButton->setToolTip(QStringLiteral("영상 송출 시작 (대기 중 클릭 시 즉시 재생)"));
	m_videoCueButton->setStyleSheet(QString::fromUtf8(kPrimaryPlayReadyStyle));

	m_returnNowButton = new QPushButton(QStringLiteral("즉시 복귀"), contentWidget);
	m_returnNowButton->setToolTip(QStringLiteral("재생/대기를 중단하고 복귀 씬으로 즉시 전환"));
	m_returnNowButton->setStyleSheet(QString::fromUtf8(kPrimaryReturnStyle));

	primaryBar->addWidget(m_standbyCueButton, 2);
	primaryBar->addWidget(m_videoCueButton, 3);
	primaryBar->addWidget(m_returnNowButton, 2);
	mainLayout->addLayout(primaryBar);

	auto *subCtrlBar = new QHBoxLayout();
	subCtrlBar->setSpacing(5);

	m_prevButton = new QPushButton(QStringLiteral("|◀ 이전"), contentWidget);
	m_prevButton->setToolTip(QStringLiteral("이전 영상으로 전환"));
	m_prevButton->setStyleSheet(QString::fromUtf8(kSubCtrlBaseStyle));

	m_pauseResumeButton = new QPushButton(QStringLiteral("|| 첫 프레임 정지"), contentWidget);
	m_pauseResumeButton->setToolTip(QStringLiteral("재생 중 첫 프레임(0초)으로 돌아가 일시정지 / 다시 재생"));
	m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kSubCtrlBaseStyle));

	m_nextButton = new QPushButton(QStringLiteral("다음 ▶|"), contentWidget);
	m_nextButton->setToolTip(QStringLiteral("다음 영상으로 즉시 전환"));
	m_nextButton->setStyleSheet(QString::fromUtf8(kSubCtrlBaseStyle));

	m_returnAfterCurrentButton = new QPushButton(QStringLiteral("현재 후 복귀"), contentWidget);
	m_returnAfterCurrentButton->setCheckable(true);
	m_returnAfterCurrentButton->setToolTip(QStringLiteral("남은 대기열을 무시하고 현재 영상 종료 후 바로 복귀"));
	m_returnAfterCurrentButton->setStyleSheet(QString::fromUtf8(kSubCtrlBaseStyle));

	subCtrlBar->addWidget(m_prevButton, 1);
	subCtrlBar->addWidget(m_pauseResumeButton, 2);
	subCtrlBar->addWidget(m_nextButton, 1);
	subCtrlBar->addWidget(m_returnAfterCurrentButton, 2);
	mainLayout->addLayout(subCtrlBar);

	// 4) Compact Audio Routing & Pre-Play Level Strip
	auto *audioStrip = new QHBoxLayout();
	audioStrip->setSpacing(6);

	m_mediaAudioModeCombo = new QComboBox(contentWidget);
	m_mediaAudioModeCombo->addItem(
		QString::fromUtf8(mt_text("AudioModePaAndOutput", "PA + 방송 동시 송출")),
		QStringLiteral("pa_and_output"));
	m_mediaAudioModeCombo->addItem(
		QString::fromUtf8(mt_text("AudioModeOutputOnly", "방송 송출만 (PA 끔)")),
		QStringLiteral("output_only"));
	m_mediaAudioModeCombo->addItem(
		QString::fromUtf8(mt_text("AudioModePaOnly", "PA 출력만 (방송 음소거)")),
		QStringLiteral("pa_only"));
	m_mediaAudioModeCombo->setSizeAdjustPolicy(QComboBox::AdjustToContents);
	m_mediaAudioModeCombo->setMinimumWidth(160);

	m_mediaVolumeSlider = new QSlider(Qt::Horizontal, contentWidget);
	m_mediaVolumeSlider->setRange(-600, 0);
	m_mediaVolumeSlider->setSingleStep(5);
	m_mediaVolumeSlider->setPageStep(30);
	m_mediaVolumeSlider->setValue(0);
	m_mediaVolumeSlider->setToolTip(
		QStringLiteral("재생 전/재생 중 영상 오디오 출력 레벨 조절 (-60 dB = 음소거)"));

	m_mediaVolumeLabel = new QLabel(QStringLiteral("0.0 dB"), contentWidget);
	m_mediaVolumeLabel->setFixedWidth(52);
	m_mediaVolumeLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	m_mediaVolumeLabel->setStyleSheet(
		QStringLiteral("font-family: 'Consolas', monospace; font-size: 11px; color: #C5CDD9;"));

	audioStrip->addWidget(m_mediaAudioModeCombo);
	audioStrip->addWidget(m_mediaVolumeSlider, 1);
	audioStrip->addWidget(m_mediaVolumeLabel);
	mainLayout->addLayout(audioStrip);

	// 5) 7-Column Playlist Table
	m_playlistTable = new QTableWidget(0, kColCount, contentWidget);
	m_playlistTable->setHorizontalHeaderLabels({
		QStringLiteral("선택"),
		QString::fromUtf8(mt_text("ColIndex", "번호")),
		QString::fromUtf8(mt_text("ColMedia", "미디어")),
		QString::fromUtf8(mt_text("ColDuration", "길이")),
		QString::fromUtf8(mt_text("ColRepeat", "횟수")),
		QString::fromUtf8(mt_text("ColTransition", "전환")),
		QString::fromUtf8(mt_text("ColTotal", "합계"))
	});
	m_playlistTable->verticalHeader()->setVisible(false);
	m_playlistTable->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_playlistTable->setSelectionMode(QAbstractItemView::SingleSelection);
	m_playlistTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_playlistTable->setAlternatingRowColors(true);
	m_playlistTable->setShowGrid(false);
	m_playlistTable->setMinimumHeight(140);
	m_playlistTable->verticalHeader()->setDefaultSectionSize(26);

	QHeaderView *hdr = m_playlistTable->horizontalHeader();
	hdr->setSectionResizeMode(kColStatus, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColIndex, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColTitle, QHeaderView::Stretch);
	hdr->setSectionResizeMode(kColDuration, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColRepeat, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColTransition, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColTotal, QHeaderView::Fixed);
	m_playlistTable->setColumnWidth(kColStatus, 36);
	m_playlistTable->setColumnWidth(kColIndex, 48);
	m_playlistTable->setColumnWidth(kColDuration, 54);
	m_playlistTable->setColumnWidth(kColRepeat, 38);
	m_playlistTable->setColumnWidth(kColTransition, 54);
	m_playlistTable->setColumnWidth(kColTotal, 56);
	if (auto *selHdr = m_playlistTable->horizontalHeaderItem(kColStatus)) {
		selHdr->setToolTip(QStringLiteral("클릭하여 전체 선택 / 전체 해제"));
	}

	mainLayout->addWidget(m_playlistTable, 1);

	// 6) 6-Button Table Toolbar (+ 추가 | 삭제 | ▲ 위로 | ▼ 아래로 | 복제 | 편집)
	auto *tableBar = new QHBoxLayout();
	tableBar->setSpacing(4);

	m_addClipButton = new QPushButton(QStringLiteral("+ 추가"), contentWidget);
	auto *addMenu = new QMenu(m_addClipButton);
	addMenu->addAction(QStringLiteral("영상 파일 추가..."), this, &LiveSuiteDockWidget::onAddFilesClicked);
	addMenu->addAction(QStringLiteral("폴더 전체 불러오기..."), this, &LiveSuiteDockWidget::onAddFolderClicked);
	m_addClipButton->setMenu(addMenu);

	m_deleteClipButton = new QPushButton(QStringLiteral("삭제"), contentWidget);
	m_moveUpButton = new QPushButton(QStringLiteral("▲ 위로"), contentWidget);
	m_moveUpButton->setToolTip(QStringLiteral("선택한 항목을 한 칸 위로 이동"));
	m_moveDownButton = new QPushButton(QStringLiteral("▼ 아래로"), contentWidget);
	m_moveDownButton->setToolTip(QStringLiteral("선택한 항목을 한 칸 아래로 이동"));
	m_duplicateClipButton = new QPushButton(QStringLiteral("복제"), contentWidget);
	m_editClipButton = new QPushButton(QStringLiteral("편집"), contentWidget);

	tableBar->addWidget(m_addClipButton);
	tableBar->addWidget(m_deleteClipButton);
	tableBar->addWidget(m_moveUpButton);
	tableBar->addWidget(m_moveDownButton);
	tableBar->addWidget(m_duplicateClipButton);
	tableBar->addWidget(m_editClipButton);
	mainLayout->addLayout(tableBar);

	// 7) Bottom 4-Row Control Panel (전체 반복 / 기본 전환 / 종료 동작 / 종료 전환)
	auto *ctrlGrid = new QGridLayout();
	ctrlGrid->setContentsMargins(0, 2, 0, 2);
	ctrlGrid->setHorizontalSpacing(6);
	ctrlGrid->setVerticalSpacing(5);

	m_totalLoopCombo = new QComboBox(contentWidget);
	m_totalLoopCombo->addItem(QStringLiteral("1회 (반복 없음)"), 1);
	m_totalLoopCombo->addItem(QStringLiteral("2회"), 2);
	m_totalLoopCombo->addItem(QStringLiteral("3회"), 3);
	m_totalLoopCombo->addItem(QStringLiteral("5회"), 5);
	m_totalLoopCombo->addItem(QStringLiteral("10회"), 10);
	m_totalLoopCombo->addItem(QStringLiteral("무한 반복"), 0);

	m_loopProgressLabel = new QLabel(QStringLiteral("현재 1 / 1"), contentWidget);
	m_loopProgressLabel->setStyleSheet(QStringLiteral("color: #C5CDD9; font-size: 11px;"));

	m_clipTransitionCombo = new QComboBox(contentWidget);
	m_clipTransitionMsSpin = new QSpinBox(contentWidget);
	m_clipTransitionMsSpin->setRange(0, 3000);
	m_clipTransitionMsSpin->setSingleStep(50);
	m_clipTransitionMsSpin->setSuffix(QStringLiteral(" ms"));
	m_clipTransitionMsSpin->setValue(400);

	m_endActionCombo = new QComboBox(contentWidget);
	m_endActionCombo->addItem(QStringLiteral("복귀 씬 전환"), QStringLiteral("return_scene"));
	m_endActionCombo->addItem(QStringLiteral("프리뷰 장면 전환"), QStringLiteral("preview_scene"));
	m_endActionCombo->addItem(QStringLiteral("마지막 프레임 정지"), QStringLiteral("hold_last_frame"));

	m_returnTransitionCombo = new QComboBox(contentWidget);
	m_returnTransitionMsSpin = new QSpinBox(contentWidget);
	m_returnTransitionMsSpin->setRange(0, 5000);
	m_returnTransitionMsSpin->setSingleStep(50);
	m_returnTransitionMsSpin->setSuffix(QStringLiteral(" ms"));
	m_returnTransitionMsSpin->setValue(500);

	ctrlGrid->addWidget(new QLabel(QStringLiteral("전체 반복"), contentWidget), 0, 0);
	ctrlGrid->addWidget(m_totalLoopCombo, 0, 1);
	ctrlGrid->addWidget(m_loopProgressLabel, 0, 2);

	ctrlGrid->addWidget(new QLabel(QStringLiteral("기본 전환"), contentWidget), 1, 0);
	ctrlGrid->addWidget(m_clipTransitionCombo, 1, 1);
	ctrlGrid->addWidget(m_clipTransitionMsSpin, 1, 2);

	ctrlGrid->addWidget(new QLabel(QStringLiteral("종료 동작"), contentWidget), 2, 0);
	ctrlGrid->addWidget(m_endActionCombo, 2, 1, 1, 2);

	ctrlGrid->addWidget(new QLabel(QStringLiteral("종료 전환"), contentWidget), 3, 0);
	ctrlGrid->addWidget(m_returnTransitionCombo, 3, 1);
	ctrlGrid->addWidget(m_returnTransitionMsSpin, 3, 2);

	ctrlGrid->setColumnStretch(1, 2);
	ctrlGrid->setColumnStretch(2, 1);
	mainLayout->addLayout(ctrlGrid);

	// 8) Bottom Total Runtime Summary Bar
	auto *summaryFrame = new QFrame(contentWidget);
	summaryFrame->setStyleSheet(QStringLiteral(
		"QFrame#summaryFrame { background-color: #131720; border: 1px solid #2A3140; "
		"border-radius: 5px; }"));
	summaryFrame->setObjectName(QStringLiteral("summaryFrame"));
	auto *sumLayout = new QHBoxLayout(summaryFrame);
	sumLayout->setContentsMargins(10, 6, 10, 6);
	sumLayout->setSpacing(8);

	auto *totTitle = new QLabel(QStringLiteral("전체 시간"), summaryFrame);
	totTitle->setStyleSheet(QStringLiteral("color: #9AA5B8; font-size: 11px;"));
	m_totalDurationLabel = new QLabel(QStringLiteral("00:00:00"), summaryFrame);
	m_totalDurationLabel->setStyleSheet(QStringLiteral(
		"color: #FFFFFF; font-family: 'Consolas', monospace; font-size: 14pt; font-weight: bold;"));

	auto *sep = new QFrame(summaryFrame);
	sep->setFrameShape(QFrame::VLine);
	sep->setStyleSheet(QStringLiteral("color: #343C4E;"));

	auto *remTitle = new QLabel(QStringLiteral("남은 시간"), summaryFrame);
	remTitle->setStyleSheet(QStringLiteral("color: #9AA5B8; font-size: 11px;"));
	m_totalRemainingLabel = new QLabel(QStringLiteral("-00:00:00"), summaryFrame);
	m_totalRemainingLabel->setStyleSheet(QStringLiteral(
		"color: #69F0AE; font-family: 'Consolas', monospace; font-size: 14pt; font-weight: bold;"));

	sumLayout->addWidget(totTitle);
	sumLayout->addWidget(m_totalDurationLabel);
	sumLayout->addStretch(1);
	sumLayout->addWidget(sep);
	sumLayout->addStretch(1);
	sumLayout->addWidget(remTitle);
	sumLayout->addWidget(m_totalRemainingLabel);
	mainLayout->addWidget(summaryFrame);

	// 9) Collapsible Gear Settings Drawer (collapsed by default)
	m_settingsPanel = new QWidget(contentWidget);
	m_settingsPanel->setVisible(false);
	auto *settingsLayout = new QVBoxLayout(m_settingsPanel);
	settingsLayout->setContentsMargins(2, 4, 2, 2);
	settingsLayout->setSpacing(6);

	auto *coreGroup = new QGroupBox(QStringLiteral("핵심 설정 (OBS 연동)"), m_settingsPanel);
	auto *coreLayout = new QVBoxLayout(coreGroup);
	coreLayout->setContentsMargins(8, 8, 8, 8);
	coreLayout->setSpacing(5);

	auto *coreForm = new QFormLayout();
	coreForm->setContentsMargins(0, 0, 0, 0);
	coreForm->setSpacing(5);
	m_returnSceneCombo = new QComboBox(coreGroup);
	m_bgmSourceCombo = new QComboBox(coreGroup);
	coreForm->addRow(QStringLiteral("복귀 씬"), m_returnSceneCombo);
	coreForm->addRow(QStringLiteral("제어 오디오 (마이크/BGM)"), m_bgmSourceCombo);
	coreLayout->addLayout(coreForm);

	m_fullMuteCheckBox = new QCheckBox(QStringLiteral("재생 중 완전 음소거 (호스트 마이크용)"), coreGroup);
	coreLayout->addWidget(m_fullMuteCheckBox);

	m_paDeviceLabel = new QLabel(coreGroup);
	m_paDeviceLabel->setWordWrap(true);
	m_paDeviceLabel->setStyleSheet(QStringLiteral("color: #B0BAC9; font-size: 11px;"));
	coreLayout->addWidget(m_paDeviceLabel);

	auto *coreBtnRow = new QHBoxLayout();
	m_refreshButton = new QPushButton(QStringLiteral("OBS 목록 새로고침"), coreGroup);
	m_emergencyRecoverButton = new QPushButton(QStringLiteral("긴급 복구 / 마이크 원복"), coreGroup);
	coreBtnRow->addWidget(m_refreshButton);
	coreBtnRow->addWidget(m_emergencyRecoverButton);
	coreLayout->addLayout(coreBtnRow);
	settingsLayout->addWidget(coreGroup);

	auto *advGroup = new QGroupBox(QStringLiteral("플레이리스트 / 고급 설정"), m_settingsPanel);
	auto *advLayout = new QVBoxLayout(advGroup);
	advLayout->setContentsMargins(8, 8, 8, 8);
	advLayout->setSpacing(5);

	auto *plMgmtRow = new QHBoxLayout();
	m_newPlaylistBtn = new QPushButton(QStringLiteral("+ 새 플레이리스트"), advGroup);
	m_delPlaylistBtn = new QPushButton(QStringLiteral("플레이리스트 삭제"), advGroup);
	plMgmtRow->addWidget(m_newPlaylistBtn);
	plMgmtRow->addWidget(m_delPlaylistBtn);
	advLayout->addLayout(plMgmtRow);

	auto *advForm = new QFormLayout();
	advForm->setContentsMargins(0, 0, 0, 0);
	advForm->setSpacing(5);
	m_overlaySourceCombo = new QComboBox(advGroup);
	advForm->addRow(QStringLiteral("영상틀 소스"), m_overlaySourceCombo);
	advLayout->addLayout(advForm);

	m_showOverlayCheckBox = new QCheckBox(QStringLiteral("영상틀 표시"), advGroup);
	advLayout->addWidget(m_showOverlayCheckBox);

	m_smartLoupeButton = new QPushButton(QStringLiteral("Smart Loupe ON/OFF"), advGroup);
	m_smartLoupeButton->setCheckable(true);
	advLayout->addWidget(m_smartLoupeButton);

	m_modeHintLabel = new QLabel(advGroup);
	m_modeHintLabel->setWordWrap(true);
	m_modeHintLabel->setStyleSheet(QStringLiteral("color: #9AA5B8; font-size: 11px;"));
	advLayout->addWidget(m_modeHintLabel);

	settingsLayout->addWidget(advGroup);
	mainLayout->addWidget(m_settingsPanel);

	// Signal connections
	connect(m_settingsToggleButton, &QPushButton::toggled, this, [this](bool expanded) {
		if (m_settingsPanel) {
			m_settingsPanel->setVisible(expanded);
		}
		if (expanded) {
			updateMonitoringDeviceLabel();
		}
	});
	connect(m_quickEmergencyButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onEmergencyRecoverClicked);
	connect(m_playlistCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
		this, &LiveSuiteDockWidget::onPlaylistSelected);
	connect(m_newPlaylistBtn, &QPushButton::clicked, this, &LiveSuiteDockWidget::onNewPlaylistClicked);
	connect(m_delPlaylistBtn, &QPushButton::clicked, this, &LiveSuiteDockWidget::onDeletePlaylistClicked);

	connect(m_standbyCueButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onStandbyCueClicked);
	connect(m_prevButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onPrevClipClicked);
	connect(m_videoCueButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onPlayClicked);
	connect(m_pauseResumeButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onPauseResumeClicked);
	connect(m_returnNowButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onStopReturnClicked);
	connect(m_nextButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onNextClipClicked);

	connect(m_mediaAudioModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
		this, [this](int) { onConfigChanged(); });
	connect(m_mediaVolumeSlider, &QSlider::valueChanged, this, [this](int value) {
		const double db = static_cast<double>(value) / 10.0;
		updateMediaVolumeLabel(db);
		if (m_aiClipMixer) {
			m_aiClipMixer->setMediaVolumeDb(db, false);
		}
		if (m_volumeSaveTimer) {
			m_volumeSaveTimer->start();
		}
	});
	connect(m_mediaVolumeSlider, &QSlider::sliderReleased, this, [this]() {
		if (m_volumeSaveTimer && m_volumeSaveTimer->isActive()) {
			m_volumeSaveTimer->stop();
		}
		if (m_aiClipMixer && m_mediaVolumeSlider) {
			const double db = static_cast<double>(m_mediaVolumeSlider->value()) / 10.0;
			m_aiClipMixer->setMediaVolumeDb(db, true);
		}
	});

	connect(m_playlistTable->horizontalHeader(), &QHeaderView::sectionClicked,
		this, &LiveSuiteDockWidget::onHeaderSectionClicked);
	connect(m_playlistTable, &QTableWidget::currentCellChanged,
		this, [this](int, int, int, int) { updateTransportState(); });
	connect(m_playlistTable, &QTableWidget::itemChanged,
		this, &LiveSuiteDockWidget::onTableItemChanged);
	connect(m_playlistTable, &QTableWidget::cellDoubleClicked,
		this, &LiveSuiteDockWidget::onTableCellDoubleClicked);

	connect(m_deleteClipButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onDeleteClipClicked);
	connect(m_moveUpButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onMoveUpClicked);
	connect(m_moveDownButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onMoveDownClicked);
	connect(m_duplicateClipButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onDuplicateClipClicked);
	connect(m_editClipButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onEditClipClicked);

	connect(m_totalLoopCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
		this, [this](int) { onConfigChanged(); updateRuntimeTotals(); });
	connect(m_clipTransitionCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_clipTransitionMsSpin, QOverload<int>::of(&QSpinBox::valueChanged),
		this, [this](int) { onConfigChanged(); });
	connect(m_endActionCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
		this, [this](int) { onConfigChanged(); });
	connect(m_returnTransitionCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_returnTransitionMsSpin, QOverload<int>::of(&QSpinBox::valueChanged),
		this, [this](int) { onConfigChanged(); });

	connect(m_returnSceneCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_bgmSourceCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_overlaySourceCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_fullMuteCheckBox, &QCheckBox::toggled,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_showOverlayCheckBox, &QCheckBox::toggled,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_returnAfterCurrentButton, &QPushButton::toggled,
		this, &LiveSuiteDockWidget::onReturnAfterCurrentToggled);
	connect(m_refreshButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::refreshLists);
	connect(m_emergencyRecoverButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onEmergencyRecoverClicked);
	connect(m_smartLoupeButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onSmartLoupeToggled);
}

void LiveSuiteDockWidget::populateComboBox(
	QComboBox *combo, const QStringList &items, const QString &selected)
{
	if (!combo) {
		return;
	}
	const QSignalBlocker blocker(combo);
	combo->clear();
	combo->addItems(items);

	if (!selected.isEmpty()) {
		const int idx = combo->findText(selected);
		if (idx >= 0) {
			combo->setCurrentIndex(idx);
			return;
		}
	}
	if (combo->count() > 0) {
		combo->setCurrentIndex(0);
	}
}

void LiveSuiteDockWidget::refreshLists()
{
	if (m_shuttingDown || !m_aiClipMixer) {
		return;
	}

	QStringList scenes;
	obs_enum_scenes(enumScenesCallback, &scenes);

	SourceLists sourceLists;
	obs_enum_sources(enumSourcesCallback, &sourceLists);

	QStringList returnTransitionItems;
	returnTransitionItems.append(QString::fromUtf8(AiClipMixer::kKeepTransitionLabel));

	QStringList clipTransitionItems;
	clipTransitionItems.append(QString::fromUtf8(AiClipMixer::kAutoFadeTransitionLabel));
	clipTransitionItems.append(QString::fromUtf8(AiClipMixer::kKeepTransitionLabel));

	obs_frontend_source_list transitions = {};
	obs_frontend_get_transitions(&transitions);
	for (size_t i = 0; i < transitions.sources.num; ++i) {
		obs_source_t *tr = transitions.sources.array[i];
		const char *name = tr ? obs_source_get_name(tr) : nullptr;
		if (name && name[0] != '\0') {
			const QString qName = QString::fromUtf8(name);
			returnTransitionItems.append(qName);
			clipTransitionItems.append(qName);
		}
	}
	obs_frontend_source_list_free(&transitions);

	QStringList audioItems;
	audioItems.append(QString::fromUtf8(AiClipMixer::kNoneAudioLabel));
	audioItems.append(sourceLists.audioSources);

	QStringList overlayItems;
	overlayItems.append(QString::fromUtf8(AiClipMixer::kNoneAudioLabel));
	overlayItems.append(sourceLists.allSources);

	const AiClipConfig &cfg = m_aiClipMixer->config();
	populateComboBox(m_returnSceneCombo, scenes, cfg.returnScene);
	populateComboBox(m_clipTransitionCombo, clipTransitionItems, cfg.clipTransition);
	populateComboBox(m_returnTransitionCombo, returnTransitionItems, cfg.returnTransition);
	populateComboBox(m_bgmSourceCombo, audioItems, cfg.bgmSource);
	populateComboBox(m_overlaySourceCombo, overlayItems, cfg.overlaySource);

	if (m_clipTransitionMsSpin) {
		const QSignalBlocker b(m_clipTransitionMsSpin);
		m_clipTransitionMsSpin->setValue(cfg.clipTransitionMs);
	}
	if (m_returnTransitionMsSpin) {
		const QSignalBlocker b(m_returnTransitionMsSpin);
		m_returnTransitionMsSpin->setValue(cfg.returnTransitionMs);
	}
	if (m_totalLoopCombo) {
		const QSignalBlocker b(m_totalLoopCombo);
		const int idx = m_totalLoopCombo->findData(cfg.playlistLoopCount);
		if (idx >= 0) {
			m_totalLoopCombo->setCurrentIndex(idx);
		}
	}
	if (m_endActionCombo) {
		const QSignalBlocker b(m_endActionCombo);
		const int idx = m_endActionCombo->findData(cfg.endAction);
		if (idx >= 0) {
			m_endActionCombo->setCurrentIndex(idx);
		}
	}
	if (m_mediaAudioModeCombo) {
		const QSignalBlocker b(m_mediaAudioModeCombo);
		const int idx = m_mediaAudioModeCombo->findData(cfg.mediaAudioMode);
		if (idx >= 0) {
			m_mediaAudioModeCombo->setCurrentIndex(idx);
		}
	}
	if (m_mediaVolumeSlider) {
		const QSignalBlocker b(m_mediaVolumeSlider);
		m_mediaVolumeSlider->setValue(
			std::clamp(static_cast<int>(std::lround(cfg.mediaVolumeDb * 10.0)), -600, 0));
	}
	updateMediaVolumeLabel(cfg.mediaVolumeDb);

	if (m_fullMuteCheckBox) {
		const QSignalBlocker b(m_fullMuteCheckBox);
		m_fullMuteCheckBox->setChecked(cfg.fullMute);
	}
	if (m_showOverlayCheckBox) {
		const QSignalBlocker b(m_showOverlayCheckBox);
		m_showOverlayCheckBox->setChecked(cfg.showOverlay);
	}

	syncConfigFromUi(false);
	updateMonitoringDeviceLabel();
	updateModeHintLabel();
	updateRowVisuals();
	updateTransportState();
}

void LiveSuiteDockWidget::updateMonitoringDeviceLabel()
{
	if (!m_paDeviceLabel) {
		return;
	}
	const char *monName = nullptr;
	const char *monId = nullptr;
	obs_get_audio_monitoring_device(&monName, &monId);
	const QString qName = monName ? QString::fromUtf8(monName).trimmed() : QString();
	const QString qId = monId ? QString::fromUtf8(monId).trimmed() : QString();

	if (qName.isEmpty() || qId.isEmpty() || qId.compare(QStringLiteral("default"), Qt::CaseInsensitive) == 0) {
		m_paDeviceLabel->setText(
			QStringLiteral("OBS PA 장치: 기본값 (%1) — 현장 PA 분리 시 OBS [설정 → 오디오 → 고급 → 모니터링 장치]를 지정하세요.")
				.arg(qName.isEmpty() ? QStringLiteral("기본 장치") : qName));
		m_paDeviceLabel->setStyleSheet(QStringLiteral("color: #FFB74D; font-size: 11px;"));
	} else {
		m_paDeviceLabel->setText(QStringLiteral("OBS PA(모니터링) 장치: %1").arg(qName));
		m_paDeviceLabel->setStyleSheet(QStringLiteral("color: #81C784; font-size: 11px;"));
	}
}

bool LiveSuiteDockWidget::isRowPlayable(int row) const
{
	if (row < 0 || row >= m_rows.size()) {
		return false;
	}
	return m_rows[row].data.enabled && QFileInfo::exists(m_rows[row].data.filePath);
}

void LiveSuiteDockWidget::loadPlaylistsFromConfig()
{
	if (!m_aiClipMixer || !m_playlistCombo) {
		return;
	}

	AiClipConfig cfg = m_aiClipMixer->config();

	// Backward compatibility: if playlists is empty, create default playlist (importing clipFolder if set)
	if (cfg.playlists.isEmpty()) {
		PlaylistData defPl;
		defPl.name = cfg.activePlaylist.isEmpty()
				     ? QStringLiteral("기본 플레이리스트")
				     : cfg.activePlaylist;
		if (!cfg.clipFolder.isEmpty()) {
			QDir dir(cfg.clipFolder);
			if (dir.exists()) {
				const QStringList filters = {
					QStringLiteral("*.mp4"), QStringLiteral("*.mov"),
					QStringLiteral("*.mkv"), QStringLiteral("*.webm")
				};
				const QFileInfoList files = dir.entryInfoList(
					filters, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);
				for (const QFileInfo &fi : files) {
					PlaylistItemData item;
					item.title = fi.completeBaseName();
					item.filePath = fi.absoluteFilePath();
					item.durationMs = probeMediaDurationMs(item.filePath);
					item.repeatCount = 1;
					defPl.items.append(item);
				}
			}
		}
		cfg.playlists.append(defPl);
		cfg.activePlaylist = defPl.name;
		m_aiClipMixer->setConfig(cfg, false);
	}

	const QSignalBlocker blocker(m_playlistCombo);
	m_playlistCombo->clear();
	int activeIdx = 0;
	for (int i = 0; i < cfg.playlists.size(); ++i) {
		m_playlistCombo->addItem(cfg.playlists[i].name);
		if (cfg.playlists[i].name == cfg.activePlaylist) {
			activeIdx = i;
		}
	}
	m_playlistCombo->setCurrentIndex(activeIdx);

	m_rows.clear();
	m_completedItemIds.clear();
	if (activeIdx >= 0 && activeIdx < cfg.playlists.size()) {
		for (const PlaylistItemData &item : cfg.playlists[activeIdx].items) {
			RuntimeRow row;
			row.itemId = QUuid::createUuid().toString(QUuid::WithoutBraces);
			row.data = item;
			if (row.data.durationMs <= 0 && QFileInfo::exists(row.data.filePath)) {
				row.data.durationMs = probeMediaDurationMs(row.data.filePath);
			}
			m_rows.append(row);
		}
	}

	rebuildPlaylistTable();
	if (!m_rows.isEmpty() && m_playlistTable) {
		m_playlistTable->selectRow(0);
	}
	updateNextClipLabel();
	updateRuntimeTotals();
}

void LiveSuiteDockWidget::saveCurrentPlaylistToConfig(bool writeDisk)
{
	if (!m_aiClipMixer || !m_playlistCombo) {
		return;
	}

	const QString curName = m_playlistCombo->currentText();
	if (curName.isEmpty()) {
		return;
	}

	AiClipConfig cfg = m_aiClipMixer->config();
	cfg.activePlaylist = curName;

	QList<PlaylistItemData> items;
	items.reserve(m_rows.size());
	for (const RuntimeRow &r : m_rows) {
		items.append(r.data);
	}

	bool found = false;
	for (PlaylistData &pl : cfg.playlists) {
		if (pl.name == curName) {
			pl.items = items;
			found = true;
			break;
		}
	}
	if (!found) {
		cfg.playlists.append(PlaylistData{curName, items});
	}

	m_aiClipMixer->setConfig(cfg, writeDisk);
}

void LiveSuiteDockWidget::rebuildPlaylistTable()
{
	if (!m_playlistTable) {
		return;
	}

	const int prevRow = m_playlistTable->currentRow();
	const QSignalBlocker blocker(m_playlistTable);
	m_playlistTable->setRowCount(m_rows.size());

	for (int i = 0; i < m_rows.size(); ++i) {
		const RuntimeRow &r = m_rows[i];

		auto *stItem = new QTableWidgetItem();
		stItem->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable);
		stItem->setCheckState(r.data.enabled ? Qt::Checked : Qt::Unchecked);
		stItem->setTextAlignment(Qt::AlignCenter);

		auto *idxItem = new QTableWidgetItem(
			QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0')));
		idxItem->setTextAlignment(Qt::AlignCenter);

		auto *titleItem = new QTableWidgetItem(r.data.title);
		titleItem->setToolTip(QDir::toNativeSeparators(r.data.filePath));

		auto *durItem = new QTableWidgetItem(formatMsShort(r.data.durationMs));
		durItem->setTextAlignment(Qt::AlignCenter);

		auto *repItem = new QTableWidgetItem(QString::number(r.data.repeatCount));
		repItem->setTextAlignment(Qt::AlignCenter);

		const QString trText = r.data.transition.isEmpty()
					       ? QStringLiteral("기본")
					       : r.data.transition;
		auto *trItem = new QTableWidgetItem(trText);
		trItem->setTextAlignment(Qt::AlignCenter);

		const int64_t totalMs = r.data.durationMs * std::max(1, r.data.repeatCount);
		auto *totItem = new QTableWidgetItem(formatMsShort(totalMs));
		totItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);

		m_playlistTable->setItem(i, kColStatus, stItem);
		m_playlistTable->setItem(i, kColIndex, idxItem);
		m_playlistTable->setItem(i, kColTitle, titleItem);
		m_playlistTable->setItem(i, kColDuration, durItem);
		m_playlistTable->setItem(i, kColRepeat, repItem);
		m_playlistTable->setItem(i, kColTransition, trItem);
		m_playlistTable->setItem(i, kColTotal, totItem);
	}

	if (prevRow >= 0 && prevRow < m_rows.size()) {
		m_playlistTable->selectRow(prevRow);
	}

	updateRowVisuals();
	updateNextClipLabel();
	updateRuntimeTotals();
	updateTransportState();
}

void LiveSuiteDockWidget::updateRowVisuals()
{
	if (!m_playlistTable) {
		return;
	}

	const bool isPreviewStandby = m_aiClipMixer && m_aiClipMixer->isPreviewStandby();
	const bool isStandby = m_aiClipMixer && m_aiClipMixer->isStandby();
	const bool isActive = m_aiClipMixer && m_aiClipMixer->isActive();

	const QSignalBlocker blocker(m_playlistTable);
	for (int i = 0; i < m_rows.size() && i < m_playlistTable->rowCount(); ++i) {
		const RuntimeRow &r = m_rows[i];
		const bool isPlaying = isActive && !m_playingItemId.isEmpty() &&
				       r.itemId == m_playingItemId;
		const bool isDone = m_completedItemIds.contains(r.itemId);
		const bool fileExists = QFileInfo::exists(r.data.filePath);

		QTableWidgetItem *stItem = m_playlistTable->item(i, kColStatus);
		if (stItem) {
			stItem->setCheckState(r.data.enabled ? Qt::Checked : Qt::Unchecked);
		}

		QTableWidgetItem *titleItem = m_playlistTable->item(i, kColTitle);
		if (titleItem) {
			QString disp = r.data.title;
			if (!fileExists) {
				disp = QStringLiteral("⚠ [파일 없음] ") + disp;
			} else if (std::abs(r.data.gainDb) >= 0.05) {
				disp += QStringLiteral(" (%1%2 dB)")
						.arg(r.data.gainDb > 0.0 ? QStringLiteral("+") : QString())
						.arg(r.data.gainDb, 0, 'f', 1);
			}
			titleItem->setText(disp);
		}

		QTableWidgetItem *durItem = m_playlistTable->item(i, kColDuration);
		if (durItem) {
			durItem->setText(fileExists ? formatMsShort(r.data.durationMs)
						    : QStringLiteral("없음"));
		}

		QTableWidgetItem *idxItem = m_playlistTable->item(i, kColIndex);
		if (idxItem) {
			const QString num = QStringLiteral("%1").arg(i + 1, 2, 10, QLatin1Char('0'));
			if (!fileExists) {
				idxItem->setText(QStringLiteral("⚠ ") + num);
				idxItem->setForeground(QBrush(QColor("#FF5252")));
			} else if (isPlaying) {
				if (isPreviewStandby) {
					idxItem->setText(QStringLiteral("PVW ") + num);
					idxItem->setForeground(QBrush(QColor("#26A69A")));
				} else {
					idxItem->setText((isStandby ? QStringLiteral("|| ") : QStringLiteral("▶ ")) + num);
					idxItem->setForeground(QBrush(QColor(isStandby ? "#FFA726" : "#42A5F5")));
				}
			} else if (isDone) {
				idxItem->setText(QStringLiteral("✔ ") + num);
				idxItem->setForeground(QBrush(QColor("#69F0AE")));
			} else {
				idxItem->setText(num);
				idxItem->setForeground(r.data.enabled ? QBrush() : QBrush(QColor("#6B7385")));
			}
		}

		for (int c = 0; c < kColCount; ++c) {
			QTableWidgetItem *cell = m_playlistTable->item(i, c);
			if (!cell) {
				continue;
			}
			QFont f = cell->font();
			f.setBold(isPlaying);
			cell->setFont(f);
			if (isPlaying) {
				cell->setBackground(QBrush(QColor("#1A3B6E")));
			} else {
				cell->setBackground(QBrush());
			}
			if (c != kColIndex) {
				if (!fileExists) {
					cell->setForeground(QBrush(QColor("#FF5252")));
				} else {
					cell->setForeground(r.data.enabled ? QBrush() : QBrush(QColor("#6B7385")));
				}
			}
		}
	}

	const int activeRow = findRowById(m_playingItemId);
	if (m_nowPlayingLabel) {
		if (activeRow >= 0 && activeRow < m_rows.size()) {
			m_nowPlayingLabel->setStyleSheet(
				QStringLiteral("color: #FFFFFF; font-size: 13px; font-weight: bold;"));
			m_nowPlayingLabel->setText(
				QStringLiteral("%1  %2")
					.arg(activeRow + 1, 2, 10, QLatin1Char('0'))
					.arg(m_rows[activeRow].data.title));
		} else {
			const bool hasReturnScene =
				m_returnSceneCombo && !m_returnSceneCombo->currentText().isEmpty();
			if (!hasReturnScene) {
				m_nowPlayingLabel->setStyleSheet(
					QStringLiteral("color: #FF8A80; font-size: 12px; font-weight: bold;"));
				m_nowPlayingLabel->setText(
					QStringLiteral("⚠ 우측 상단 [설정]에서 복귀 씬을 선택해 주세요"));
			} else if (targetStartRow() < 0) {
				m_nowPlayingLabel->setStyleSheet(
					QStringLiteral("color: #B0BAC9; font-size: 12px; font-weight: bold;"));
				m_nowPlayingLabel->setText(
					QStringLiteral("대기 중 (영상을 추가하거나 체크해 주세요)"));
			} else {
				m_nowPlayingLabel->setStyleSheet(
					QStringLiteral("color: #FFFFFF; font-size: 13px; font-weight: bold;"));
				m_nowPlayingLabel->setText(QStringLiteral("대기 중"));
			}
		}
	}
	if (m_clipRepeatLabel) {
		if (activeRow >= 0 && activeRow < m_rows.size()) {
			const int totalRep = std::max(1, m_rows[activeRow].data.repeatCount);
			m_clipRepeatLabel->setText(
				QStringLiteral("%1 / %2회").arg(m_currentClipRepeatIndex).arg(totalRep));
		} else {
			m_clipRepeatLabel->setText(QString());
		}
	}
}

void LiveSuiteDockWidget::updateRuntimeTotals(int64_t activeCurrentMs, int64_t activeDurationMs)
{
	int64_t onePassMs = 0;
	for (int i = 0; i < m_rows.size(); ++i) {
		if (!isRowPlayable(i)) {
			continue;
		}
		onePassMs += std::max<int64_t>(0, m_rows[i].data.durationMs) *
			     std::max(1, m_rows[i].data.repeatCount);
	}

	const int loopCount = m_totalLoopCombo ? m_totalLoopCombo->currentData().toInt() : 1;
	const int64_t totalAllMs = (loopCount == 0) ? onePassMs : (onePassMs * loopCount);

	if (m_loopProgressLabel) {
		if (loopCount == 0) {
			m_loopProgressLabel->setText(
				QStringLiteral("현재 %1 / ∞").arg(m_currentPlaylistLoopIndex));
		} else {
			m_loopProgressLabel->setText(
				QStringLiteral("현재 %1 / %2")
					.arg(std::min(m_currentPlaylistLoopIndex, loopCount))
					.arg(loopCount));
		}
	}

	if (m_totalDurationLabel) {
		m_totalDurationLabel->setText(formatHms(totalAllMs));
	}

	int64_t remainingMs = totalAllMs;
	const int activeRow = findRowById(m_playingItemId);
	if (m_aiClipMixer && m_aiClipMixer->isActive() &&
	    activeRow >= 0 && activeRow < m_rows.size()) {
		const int64_t clipDur = (activeDurationMs > 0)
						? activeDurationMs
						: m_rows[activeRow].data.durationMs;
		const int64_t curRem = std::max<int64_t>(0, clipDur - std::max<int64_t>(0, activeCurrentMs));
		const int remRepeats = std::max(0, m_rows[activeRow].data.repeatCount - m_currentClipRepeatIndex);
		remainingMs = curRem + (remRepeats * clipDur);

		for (int i = activeRow + 1; i < m_rows.size(); ++i) {
			if (!isRowPlayable(i)) {
				continue;
			}
			remainingMs += std::max<int64_t>(0, m_rows[i].data.durationMs) *
				       std::max(1, m_rows[i].data.repeatCount);
		}
		if (loopCount > 1 && m_currentPlaylistLoopIndex < loopCount) {
			remainingMs += static_cast<int64_t>(loopCount - m_currentPlaylistLoopIndex) * onePassMs;
		}
	}

	if (m_totalRemainingLabel) {
		m_totalRemainingLabel->setText(QStringLiteral("-") + formatHms(remainingMs));
	}
}

void LiveSuiteDockWidget::updateNextClipLabel()
{
	if (!m_nextClipLabel) {
		return;
	}

	if (m_rows.isEmpty()) {
		m_nextClipLabel->setText(QStringLiteral("-"));
		return;
	}

	if (m_returnAfterCurrentButton && m_returnAfterCurrentButton->isChecked()) {
		m_nextClipLabel->setText(QStringLiteral("(현재 영상 후 복귀)"));
		return;
	}

	const int activeRow = findRowById(m_playingItemId);
	if (activeRow < 0) {
		const int sel = targetStartRow();
		if (sel >= 0 && sel < m_rows.size()) {
			m_nextClipLabel->setText(m_rows[sel].data.title);
		} else {
			m_nextClipLabel->setText(QStringLiteral("-"));
		}
		return;
	}

	if (m_currentClipRepeatIndex < std::max(1, m_rows[activeRow].data.repeatCount)) {
		m_nextClipLabel->setText(
			QStringLiteral("%1 (%2/%3회)")
				.arg(m_rows[activeRow].data.title)
				.arg(m_currentClipRepeatIndex + 1)
				.arg(m_rows[activeRow].data.repeatCount));
		return;
	}

	for (int i = activeRow + 1; i < m_rows.size(); ++i) {
		if (isRowPlayable(i)) {
			m_nextClipLabel->setText(m_rows[i].data.title);
			return;
		}
	}

	const int loopCount = m_totalLoopCombo ? m_totalLoopCombo->currentData().toInt() : 1;
	if (loopCount == 0 || m_currentPlaylistLoopIndex < loopCount) {
		for (int i = 0; i < m_rows.size(); ++i) {
			if (isRowPlayable(i)) {
				m_nextClipLabel->setText(m_rows[i].data.title + QStringLiteral(" (반복)"));
				return;
			}
		}
	}

	m_nextClipLabel->setText(
		m_endActionCombo ? QStringLiteral("(%1)").arg(m_endActionCombo->currentText())
				 : QStringLiteral("(종료)"));
}

void LiveSuiteDockWidget::onPlaylistSelected(int index)
{
	if (m_shuttingDown || !m_aiClipMixer || index < 0 || m_aiClipMixer->isActive()) {
		return;
	}

	const AiClipConfig &cfg = m_aiClipMixer->config();
	if (index >= cfg.playlists.size()) {
		return;
	}

	AiClipConfig updated = cfg;
	updated.activePlaylist = cfg.playlists[index].name;
	m_aiClipMixer->setConfig(updated, true);

	m_rows.clear();
	m_completedItemIds.clear();
	m_playingItemId.clear();
	m_currentClipRepeatIndex = 1;
	m_currentPlaylistLoopIndex = 1;

	for (const PlaylistItemData &item : cfg.playlists[index].items) {
		RuntimeRow row;
		row.itemId = QUuid::createUuid().toString(QUuid::WithoutBraces);
		row.data = item;
		if (row.data.durationMs <= 0 && QFileInfo::exists(row.data.filePath)) {
			row.data.durationMs = probeMediaDurationMs(row.data.filePath);
		}
		m_rows.append(row);
	}

	rebuildPlaylistTable();
	if (!m_rows.isEmpty() && m_playlistTable) {
		m_playlistTable->selectRow(0);
	}
}

void LiveSuiteDockWidget::onNewPlaylistClicked()
{
	if (!m_aiClipMixer || !m_playlistCombo || m_aiClipMixer->isActive()) {
		return;
	}

	bool ok = false;
	const QString name = QInputDialog::getText(
		this, QStringLiteral("새 플레이리스트"),
		QStringLiteral("플레이리스트 이름:"), QLineEdit::Normal,
		QStringLiteral("행사 송출"), &ok).trimmed();
	if (!ok || name.isEmpty()) {
		return;
	}

	AiClipConfig cfg = m_aiClipMixer->config();
	for (const PlaylistData &pl : cfg.playlists) {
		if (pl.name == name) {
			QMessageBox::information(this, QStringLiteral("플레이리스트"),
						 QStringLiteral("이미 같은 이름의 플레이리스트가 있습니다."));
			return;
		}
	}

	cfg.playlists.append(PlaylistData{name, {}});
	cfg.activePlaylist = name;
	m_aiClipMixer->setConfig(cfg, true);

	const QSignalBlocker b(m_playlistCombo);
	m_playlistCombo->addItem(name);
	m_playlistCombo->setCurrentIndex(m_playlistCombo->count() - 1);

	m_rows.clear();
	m_completedItemIds.clear();
	rebuildPlaylistTable();
}

void LiveSuiteDockWidget::onDeletePlaylistClicked()
{
	if (!m_aiClipMixer || !m_playlistCombo || m_aiClipMixer->isActive() ||
	    m_playlistCombo->count() <= 1) {
		QMessageBox::information(this, QStringLiteral("플레이리스트"),
					 QStringLiteral("송출 중이 아니며 최소 2개 이상의 플레이리스트가 있을 때만 삭제할 수 있습니다."));
		return;
	}

	const int idx = m_playlistCombo->currentIndex();
	const QString name = m_playlistCombo->currentText();
	if (QMessageBox::question(this, QStringLiteral("플레이리스트 삭제"),
				  QStringLiteral("'%1' 플레이리스트를 삭제할까요?").arg(name)) !=
	    QMessageBox::Yes) {
		return;
	}

	AiClipConfig cfg = m_aiClipMixer->config();
	if (idx >= 0 && idx < cfg.playlists.size()) {
		cfg.playlists.removeAt(idx);
	}
	cfg.activePlaylist = cfg.playlists.first().name;
	m_aiClipMixer->setConfig(cfg, true);
	loadPlaylistsFromConfig();
}

void LiveSuiteDockWidget::appendVideoFiles(const QStringList &filePaths)
{
	if (filePaths.isEmpty()) {
		return;
	}

	for (const QString &file : filePaths) {
		const QFileInfo fi(file);
		if (!fi.exists() || !fi.isFile()) {
			continue;
		}
		RuntimeRow row;
		row.itemId = QUuid::createUuid().toString(QUuid::WithoutBraces);
		row.data.title = fi.completeBaseName();
		row.data.filePath = fi.absoluteFilePath();
		row.data.durationMs = probeMediaDurationMs(row.data.filePath);
		row.data.repeatCount = 1;
		row.data.gainDb = 0.0;
		row.data.enabled = true;
		m_rows.append(row);
	}

	if (m_aiClipMixer) {
		AiClipConfig cfg = m_aiClipMixer->config();
		cfg.clipFolder = QFileInfo(filePaths.first()).absolutePath();
		m_aiClipMixer->setConfig(cfg, false);
	}

	saveCurrentPlaylistToConfig(true);
	rebuildPlaylistTable();
	if (m_playlistTable && m_playlistTable->currentRow() < 0 && !m_rows.isEmpty()) {
		m_playlistTable->selectRow(0);
	}
}

void LiveSuiteDockWidget::onAddFilesClicked()
{
	const QString startDir = m_aiClipMixer && !m_aiClipMixer->config().clipFolder.isEmpty()
					 ? m_aiClipMixer->config().clipFolder
					 : QDir::homePath();
	const QStringList files = QFileDialog::getOpenFileNames(
		this, QStringLiteral("영상 파일 추가"), startDir,
		QStringLiteral("Video Files (*.mp4 *.mov *.mkv *.webm *.avi);;All Files (*.*)"));
	if (!files.isEmpty()) {
		appendVideoFiles(files);
	}
}

void LiveSuiteDockWidget::onAddFolderClicked()
{
	const QString startDir = m_aiClipMixer && !m_aiClipMixer->config().clipFolder.isEmpty()
					 ? m_aiClipMixer->config().clipFolder
					 : QDir::homePath();
	const QString folder = QFileDialog::getExistingDirectory(
		this, QStringLiteral("영상 폴더 불러오기"), startDir);
	if (folder.isEmpty()) {
		return;
	}

	QDir dir(folder);
	const QStringList filters = {
		QStringLiteral("*.mp4"), QStringLiteral("*.mov"),
		QStringLiteral("*.mkv"), QStringLiteral("*.webm"),
		QStringLiteral("*.avi")
	};
	const QFileInfoList files = dir.entryInfoList(
		filters, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);

	QStringList paths;
	paths.reserve(files.size());
	for (const QFileInfo &fi : files) {
		paths.append(fi.absoluteFilePath());
	}
	appendVideoFiles(paths);
}

void LiveSuiteDockWidget::onDeleteClipClicked()
{
	if (!m_playlistTable) {
		return;
	}
	const int row = m_playlistTable->currentRow();
	if (row < 0 || row >= m_rows.size()) {
		return;
	}

	if (m_aiClipMixer && m_aiClipMixer->isActive() && m_rows[row].itemId == m_playingItemId) {
		QMessageBox::warning(this, QStringLiteral("삭제 불가"),
				     QStringLiteral("현재 송출/대기 중인 항목은 삭제할 수 없습니다."));
		return;
	}

	m_completedItemIds.remove(m_rows[row].itemId);
	m_rows.removeAt(row);
	saveCurrentPlaylistToConfig(true);
	rebuildPlaylistTable();
	if (!m_rows.isEmpty()) {
		m_playlistTable->selectRow(std::min(row, static_cast<int>(m_rows.size()) - 1));
	}
}

void LiveSuiteDockWidget::onMoveUpClicked()
{
	if (!m_playlistTable) {
		return;
	}
	const int row = m_playlistTable->currentRow();
	if (row <= 0 || row >= m_rows.size()) {
		return;
	}
	m_rows.swapItemsAt(row, row - 1);
	saveCurrentPlaylistToConfig(true);
	rebuildPlaylistTable();
	m_playlistTable->selectRow(row - 1);
}

void LiveSuiteDockWidget::onMoveDownClicked()
{
	if (!m_playlistTable) {
		return;
	}
	const int row = m_playlistTable->currentRow();
	if (row < 0 || row >= m_rows.size() - 1) {
		return;
	}
	m_rows.swapItemsAt(row, row + 1);
	saveCurrentPlaylistToConfig(true);
	rebuildPlaylistTable();
	m_playlistTable->selectRow(row + 1);
}

void LiveSuiteDockWidget::onDuplicateClipClicked()
{
	if (!m_playlistTable) {
		return;
	}
	const int row = m_playlistTable->currentRow();
	if (row < 0 || row >= m_rows.size()) {
		return;
	}
	RuntimeRow copy = m_rows[row];
	copy.itemId = QUuid::createUuid().toString(QUuid::WithoutBraces);
	m_rows.insert(row + 1, copy);
	saveCurrentPlaylistToConfig(true);
	rebuildPlaylistTable();
	m_playlistTable->selectRow(row + 1);
}

void LiveSuiteDockWidget::onEditClipClicked()
{
	if (!m_playlistTable) {
		return;
	}
	const int row = m_playlistTable->currentRow();
	if (row < 0 || row >= m_rows.size()) {
		return;
	}

	QDialog dlg(this);
	dlg.setWindowTitle(QStringLiteral("클립 편집"));
	auto *form = new QFormLayout(&dlg);

	auto *titleEdit = new QLineEdit(m_rows[row].data.title, &dlg);
	auto *repeatSpin = new QSpinBox(&dlg);
	repeatSpin->setRange(1, 99);
	repeatSpin->setValue(std::max(1, m_rows[row].data.repeatCount));

	auto *trCombo = new QComboBox(&dlg);
	trCombo->addItem(QStringLiteral("기본 전환 사용"), QString());
	if (m_clipTransitionCombo) {
		for (int i = 0; i < m_clipTransitionCombo->count(); ++i) {
			const QString t = m_clipTransitionCombo->itemText(i);
			trCombo->addItem(t, t);
		}
	}
	const int trIdx = trCombo->findData(m_rows[row].data.transition);
	if (trIdx >= 0) {
		trCombo->setCurrentIndex(trIdx);
	}

	auto *gainSpin = new QDoubleSpinBox(&dlg);
	gainSpin->setRange(-24.0, 12.0);
	gainSpin->setSingleStep(0.5);
	gainSpin->setDecimals(1);
	gainSpin->setSuffix(QStringLiteral(" dB"));
	gainSpin->setValue(m_rows[row].data.gainDb);

	form->addRow(QStringLiteral("표시 이름"), titleEdit);
	form->addRow(QStringLiteral("반복 횟수"), repeatSpin);
	form->addRow(QStringLiteral("클립 전환"), trCombo);
	form->addRow(QStringLiteral("개별 볼륨 보정"), gainSpin);

	auto *buttons = new QDialogButtonBox(
		QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
	connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
	form->addRow(buttons);

	if (dlg.exec() == QDialog::Accepted) {
		const QString newTitle = titleEdit->text().trimmed();
		if (!newTitle.isEmpty()) {
			m_rows[row].data.title = newTitle;
		}
		m_rows[row].data.repeatCount = repeatSpin->value();
		m_rows[row].data.transition = trCombo->currentData().toString();
		m_rows[row].data.gainDb = gainSpin->value();
		saveCurrentPlaylistToConfig(true);
		rebuildPlaylistTable();
		m_playlistTable->selectRow(row);
	}
}

void LiveSuiteDockWidget::onHeaderSectionClicked(int logicalIndex)
{
	if (logicalIndex != kColStatus || m_rows.isEmpty() || m_shuttingDown) {
		return;
	}
	bool allEnabled = true;
	for (const RuntimeRow &r : m_rows) {
		if (!r.data.enabled) {
			allEnabled = false;
			break;
		}
	}
	const bool targetState = !allEnabled;
	for (RuntimeRow &r : m_rows) {
		r.data.enabled = targetState;
	}
	saveCurrentPlaylistToConfig(true);
	updateRowVisuals();
	updateNextClipLabel();
	updateRuntimeTotals();
	updateTransportState();
}

void LiveSuiteDockWidget::onTableItemChanged(QTableWidgetItem *item)
{
	if (!item || item->column() != kColStatus || m_shuttingDown) {
		return;
	}
	const int row = item->row();
	if (row < 0 || row >= m_rows.size()) {
		return;
	}
	const bool checked = (item->checkState() == Qt::Checked);
	if (m_rows[row].data.enabled == checked) {
		return;
	}
	m_rows[row].data.enabled = checked;
	saveCurrentPlaylistToConfig(true);
	updateRowVisuals();
	updateNextClipLabel();
	updateRuntimeTotals();
	updateTransportState();
}

void LiveSuiteDockWidget::onTableCellDoubleClicked(int row, int column)
{
	if (row < 0 || row >= m_rows.size()) {
		return;
	}
	if (column == kColStatus) {
		return;
	}
	if (column == kColRepeat || column == kColTransition) {
		onEditClipClicked();
		return;
	}
	if (m_aiClipMixer && !m_aiClipMixer->isActive() && isRowPlayable(row)) {
		startPlaybackAtRow(row);
	}
}

int LiveSuiteDockWidget::findRowById(const QString &itemId) const
{
	if (itemId.isEmpty()) {
		return -1;
	}
	for (int i = 0; i < m_rows.size(); ++i) {
		if (m_rows[i].itemId == itemId) {
			return i;
		}
	}
	return -1;
}

int LiveSuiteDockWidget::targetStartRow() const
{
	if (m_rows.isEmpty()) {
		return -1;
	}
	if (m_playlistTable) {
		const int sel = m_playlistTable->currentRow();
		if (isRowPlayable(sel)) {
			return sel;
		}
	}
	for (int i = 0; i < m_rows.size(); ++i) {
		if (isRowPlayable(i)) {
			return i;
		}
	}
	return -1;
}

QueuedClipInfo LiveSuiteDockWidget::buildClipInfoForRow(int row) const
{
	if (row < 0 || row >= m_rows.size()) {
		return {};
	}
	QueuedClipInfo info;
	info.itemId = m_rows[row].itemId;
	info.filePath = m_rows[row].data.filePath.toUtf8().toStdString();
	info.transitionOverride = m_rows[row].data.transition;
	info.transitionDurationMs =
		m_clipTransitionMsSpin ? m_clipTransitionMsSpin->value() : -1;
	info.gainDb = m_rows[row].data.gainDb;
	return info;
}

QueuedClipInfo LiveSuiteDockWidget::peekNextClipForQueue() const
{
	if (m_shuttingDown || m_rows.isEmpty()) {
		return {};
	}
	if (m_returnAfterCurrentButton && m_returnAfterCurrentButton->isChecked()) {
		return {};
	}

	const int activeRow = findRowById(m_playingItemId);
	if (activeRow < 0) {
		return {};
	}

	// 1) Repeat current clip if repeatCount not yet reached (and file still exists)
	if (isRowPlayable(activeRow) &&
	    m_currentClipRepeatIndex < std::max(1, m_rows[activeRow].data.repeatCount)) {
		return buildClipInfoForRow(activeRow);
	}

	// 2) Advance to next playable row in playlist
	for (int i = activeRow + 1; i < m_rows.size(); ++i) {
		if (isRowPlayable(i)) {
			return buildClipInfoForRow(i);
		}
	}

	// 3) Loop entire playlist if total loop count allows
	const int loopCount = m_totalLoopCombo ? m_totalLoopCombo->currentData().toInt() : 1;
	if (loopCount == 0 || m_currentPlaylistLoopIndex < loopCount) {
		for (int i = 0; i < m_rows.size(); ++i) {
			if (isRowPlayable(i)) {
				return buildClipInfoForRow(i);
			}
		}
	}

	return {};
}

void LiveSuiteDockWidget::commitNextClip(const QString &itemId)
{
	const int prevRow = findRowById(m_playingItemId);
	const int nextRow = findRowById(itemId);

	if (nextRow < 0) {
		return;
	}

	if (nextRow == prevRow) {
		if (prevRow >= 0 &&
		    m_currentClipRepeatIndex < std::max(1, m_rows[prevRow].data.repeatCount)) {
			++m_currentClipRepeatIndex;
		} else {
			// Single playable item in playlist wrapped around to next playlist loop
			++m_currentPlaylistLoopIndex;
			m_currentClipRepeatIndex = 1;
			m_completedItemIds.clear();
		}
	} else {
		if (prevRow >= 0 && nextRow < prevRow) {
			// Playlist wrapped from last playable item back to first playable item
			++m_currentPlaylistLoopIndex;
			m_completedItemIds.clear();
		} else if (prevRow >= 0 && prevRow < m_rows.size()) {
			m_completedItemIds.insert(m_rows[prevRow].itemId);
		}
		m_currentClipRepeatIndex = 1;
		m_playingItemId = itemId;
	}

	if (m_playlistTable) {
		const QSignalBlocker b(m_playlistTable);
		m_playlistTable->selectRow(nextRow);
	}
	updateRowVisuals();
	updateNextClipLabel();
	updateRuntimeTotals();
}

void LiveSuiteDockWidget::startPlaybackAtRow(int row)
{
	if (!m_aiClipMixer || !isRowPlayable(row)) {
		return;
	}
	syncConfigFromUi(false);
	const std::string filePath = m_rows[row].data.filePath.toUtf8().toStdString();
	if (m_aiClipMixer->PlayClip(filePath, m_rows[row].data.gainDb)) {
		m_completedItemIds.clear();
		for (int i = 0; i < row; ++i) {
			if (m_rows[i].data.enabled) {
				m_completedItemIds.insert(m_rows[i].itemId);
			}
		}
		m_playingItemId = m_rows[row].itemId;
		m_currentClipRepeatIndex = 1;
		m_currentPlaylistLoopIndex = 1;
		updateRowVisuals();
		updateNextClipLabel();
		updateRuntimeTotals();
	}
}

void LiveSuiteDockWidget::onPlayClicked()
{
	if (!m_aiClipMixer) {
		return;
	}

	const AiClipMixer::PlayState st = m_aiClipMixer->playState();
	if (st == AiClipMixer::PlayState::PREVIEW_STANDBY ||
	    st == AiClipMixer::PlayState::STANDBY) {
		syncConfigFromUi(false);
		m_aiClipMixer->PlayFromStandby();
		return;
	}
	if (m_aiClipMixer->isActive()) {
		// Safety lock: only resume if paused; do NOT abort ON AIR playback on accidental click
		// (dedicated [즉시 복귀] button handles intentional stop/return)
		if (m_aiClipMixer->isPaused()) {
			m_aiClipMixer->setPaused(false);
		}
		return;
	}

	const int row = targetStartRow();
	if (row >= 0) {
		startPlaybackAtRow(row);
	}
}

void LiveSuiteDockWidget::onStandbyCueClicked()
{
	if (!m_aiClipMixer) {
		return;
	}

	const AiClipMixer::PlayState st = m_aiClipMixer->playState();
	if (st != AiClipMixer::PlayState::IDLE &&
	    st != AiClipMixer::PlayState::PREVIEW_STANDBY &&
	    st != AiClipMixer::PlayState::STANDBY) {
		return;
	}

	const int row = targetStartRow();
	if (!isRowPlayable(row)) {
		return;
	}

	syncConfigFromUi(false);
	if (m_aiClipMixer->CuePreview(
		    m_rows[row].data.filePath.toUtf8().toStdString(),
		    m_rows[row].data.gainDb)) {
		// Sync auto-detected returnScene into combo if it was previously empty
		if (m_returnSceneCombo &&
		    !m_aiClipMixer->config().returnScene.isEmpty() &&
		    m_returnSceneCombo->currentText() != m_aiClipMixer->config().returnScene) {
			const QSignalBlocker b(m_returnSceneCombo);
			const int idx = m_returnSceneCombo->findText(m_aiClipMixer->config().returnScene);
			if (idx >= 0) {
				m_returnSceneCombo->setCurrentIndex(idx);
			}
		}
		m_playingItemId = m_rows[row].itemId;
		m_currentClipRepeatIndex = 1;
		m_currentPlaylistLoopIndex = 1;
		updateRowVisuals();
		updateNextClipLabel();
		updateRuntimeTotals();
		updateTransportState();
	}
}

void LiveSuiteDockWidget::onPauseResumeClicked()
{
	if (!m_aiClipMixer) {
		return;
	}

	const AiClipMixer::PlayState st = m_aiClipMixer->playState();
	if (st == AiClipMixer::PlayState::IDLE ||
	    st == AiClipMixer::PlayState::PREVIEW_STANDBY ||
	    st == AiClipMixer::PlayState::STANDBY) {
		onStandbyCueClicked();
		return;
	}

	m_aiClipMixer->togglePause();
}

void LiveSuiteDockWidget::onStopReturnClicked()
{
	if (m_aiClipMixer) {
		m_aiClipMixer->returnImmediately();
	}
}

void LiveSuiteDockWidget::onPrevClipClicked()
{
	if (!m_aiClipMixer || m_rows.isEmpty()) {
		return;
	}

	if (!m_aiClipMixer->isActive()) {
		if (m_playlistTable) {
			const int cur = m_playlistTable->currentRow();
			const int prevRow = (cur <= 0) ? (m_rows.size() - 1) : (cur - 1);
			m_playlistTable->selectRow(prevRow);
		}
		return;
	}

	const int activeRow = findRowById(m_playingItemId);
	int prevRow = -1;
	for (int i = activeRow - 1; i >= 0; --i) {
		if (isRowPlayable(i)) {
			prevRow = i;
			break;
		}
	}
	if (prevRow < 0) {
		prevRow = std::max(0, activeRow);
	}
	if (!isRowPlayable(prevRow)) {
		return;
	}
	m_currentClipRepeatIndex = 1;
	m_completedItemIds.remove(m_rows[prevRow].itemId);
	m_aiClipMixer->JumpToClip(buildClipInfoForRow(prevRow));
}

void LiveSuiteDockWidget::onNextClipClicked()
{
	if (!m_aiClipMixer || m_rows.isEmpty()) {
		return;
	}

	if (!m_aiClipMixer->isActive()) {
		if (m_playlistTable) {
			const int nextRow = (m_playlistTable->currentRow() + 1) % m_rows.size();
			m_playlistTable->selectRow(nextRow);
		}
		return;
	}

	const int activeRow = findRowById(m_playingItemId);
	for (int i = activeRow + 1; i < m_rows.size(); ++i) {
		if (isRowPlayable(i)) {
			m_aiClipMixer->JumpToClip(buildClipInfoForRow(i));
			return;
		}
	}
}

void LiveSuiteDockWidget::onEmergencyRecoverClicked()
{
	if (m_aiClipMixer) {
		m_aiClipMixer->emergencyRecover();
	}
}

void LiveSuiteDockWidget::onSmartLoupeToggled()
{
	m_smartLoupeActive = !m_smartLoupeActive;
	if (m_smartLoupeButton) {
		m_smartLoupeButton->setChecked(m_smartLoupeActive);
	}
}

void LiveSuiteDockWidget::onReturnAfterCurrentToggled(bool checked)
{
	if (m_aiClipMixer) {
		m_aiClipMixer->setReturnAfterCurrent(checked);
	}
	if (m_returnAfterCurrentButton) {
		m_returnAfterCurrentButton->setStyleSheet(QString::fromUtf8(
			checked ? kSubCtrlActiveStyle : kSubCtrlBaseStyle));
	}
	updateNextClipLabel();
}

void LiveSuiteDockWidget::syncConfigFromUi(bool save)
{
	if (m_shuttingDown || !m_aiClipMixer) {
		return;
	}

	AiClipConfig cfg = m_aiClipMixer->config();
	if (m_returnSceneCombo && !m_returnSceneCombo->currentText().isEmpty()) {
		cfg.returnScene = m_returnSceneCombo->currentText();
	}
	if (m_clipTransitionCombo && !m_clipTransitionCombo->currentText().isEmpty()) {
		cfg.clipTransition = m_clipTransitionCombo->currentText();
	}
	if (m_clipTransitionMsSpin) {
		cfg.clipTransitionMs = m_clipTransitionMsSpin->value();
	}
	if (m_returnTransitionCombo && !m_returnTransitionCombo->currentText().isEmpty()) {
		cfg.returnTransition = m_returnTransitionCombo->currentText();
	}
	if (m_returnTransitionMsSpin) {
		cfg.returnTransitionMs = m_returnTransitionMsSpin->value();
	}
	if (m_endActionCombo) {
		cfg.endAction = m_endActionCombo->currentData().toString();
	}
	if (m_totalLoopCombo) {
		cfg.playlistLoopCount = m_totalLoopCombo->currentData().toInt();
	}
	if (m_bgmSourceCombo && !m_bgmSourceCombo->currentText().isEmpty()) {
		cfg.bgmSource = m_bgmSourceCombo->currentText();
	}
	if (m_overlaySourceCombo && !m_overlaySourceCombo->currentText().isEmpty()) {
		cfg.overlaySource = m_overlaySourceCombo->currentText();
	}
	if (m_mediaAudioModeCombo) {
		const QString modeData = m_mediaAudioModeCombo->currentData().toString();
		if (!modeData.isEmpty()) {
			cfg.mediaAudioMode = modeData;
		}
	}
	if (m_mediaVolumeSlider) {
		cfg.mediaVolumeDb = static_cast<double>(m_mediaVolumeSlider->value()) / 10.0;
	}
	cfg.fullMute = m_fullMuteCheckBox ? m_fullMuteCheckBox->isChecked() : true;
	cfg.showOverlay = m_showOverlayCheckBox ? m_showOverlayCheckBox->isChecked() : true;

	m_aiClipMixer->setConfig(cfg, save);
}

void LiveSuiteDockWidget::onConfigChanged()
{
	if (m_shuttingDown || !m_aiClipMixer) {
		return;
	}
	syncConfigFromUi(true);
	if (m_aiClipMixer->isActive()) {
		m_aiClipMixer->applyOverlayVisibility();
	}
	updateModeHintLabel();
	updateRowVisuals();
	updateNextClipLabel();
	updateTransportState();
}

void LiveSuiteDockWidget::updateMediaVolumeLabel(double db)
{
	if (!m_mediaVolumeLabel) {
		return;
	}
	if (db <= -60.0) {
		m_mediaVolumeLabel->setText(QStringLiteral("-inf dB"));
	} else {
		m_mediaVolumeLabel->setText(QStringLiteral("%1 dB").arg(db, 0, 'f', 1));
	}
}

void LiveSuiteDockWidget::updateModeHintLabel()
{
	if (!m_modeHintLabel || !m_aiClipMixer) {
		return;
	}
	const QString returnScene = m_returnSceneCombo ? m_returnSceneCombo->currentText() : QString();
	if (returnScene.isEmpty()) {
		m_modeHintLabel->setText(QStringLiteral("안내: [⚙ 설정]에서 복귀 씬을 선택해 주세요."));
		m_modeHintLabel->setStyleSheet(QStringLiteral("color: #EF9A9A; font-size: 11px;"));
		return;
	}
	const ClipTransitionInfo trInfo = m_aiClipMixer->inspectClipTransition();
	if (trInfo.exists && trInfo.isFadeLike) {
		m_modeHintLabel->setText(
			QStringLiteral("내부 A/B 덱 '%1' (%2ms) 활성 — 짧은 클립(<2초)은 컷 폴백")
				.arg(trInfo.name)
				.arg(m_aiClipMixer->config().clipTransitionMs));
		m_modeHintLabel->setStyleSheet(QStringLiteral("color: #69F0AE; font-size: 11px;"));
	} else {
		m_modeHintLabel->setText(QStringLiteral("내부 A/B 덱 대기 중 (현재 OBS 전환 사용)"));
		m_modeHintLabel->setStyleSheet(QStringLiteral("color: #FFB74D; font-size: 11px;"));
	}
}

void LiveSuiteDockWidget::updateTransportState()
{
	if (!m_aiClipMixer) {
		return;
	}

	const AiClipMixer::PlayState st = m_aiClipMixer->playState();
	const bool isIdle = !m_aiClipMixer->isActive();
	const bool hasRows = !m_rows.isEmpty();
	const bool hasEnabledRows = (targetStartRow() >= 0);
	const bool hasSelection = m_playlistTable && m_playlistTable->currentRow() >= 0;
	const bool hasReturnScene = m_returnSceneCombo && !m_returnSceneCombo->currentText().isEmpty();
	const bool ready = hasEnabledRows && hasReturnScene;

	if (m_playlistCombo) m_playlistCombo->setEnabled(isIdle);
	if (m_newPlaylistBtn) m_newPlaylistBtn->setEnabled(isIdle);
	if (m_delPlaylistBtn) m_delPlaylistBtn->setEnabled(isIdle);
	if (m_deleteClipButton) m_deleteClipButton->setEnabled(hasSelection);
	if (m_moveUpButton) m_moveUpButton->setEnabled(hasSelection && m_playlistTable->currentRow() > 0);
	if (m_moveDownButton) m_moveDownButton->setEnabled(hasSelection && m_playlistTable->currentRow() < m_rows.size() - 1);
	if (m_duplicateClipButton) m_duplicateClipButton->setEnabled(hasSelection);
	if (m_editClipButton) m_editClipButton->setEnabled(hasSelection);

	if (st == AiClipMixer::PlayState::RETURNING) {
		m_standbyCueButton->setEnabled(false);
		m_standbyCueButton->setText(QStringLiteral("프리뷰 대기"));
		m_standbyCueButton->setStyleSheet(QString::fromUtf8(kPrimaryBtnBaseStyle));
		m_videoCueButton->setEnabled(false);
		m_videoCueButton->setText(QStringLiteral("복귀 전환 중..."));
		m_videoCueButton->setStyleSheet(QString::fromUtf8(kPrimaryBtnBaseStyle));
		m_returnNowButton->setEnabled(false);
		m_returnNowButton->setText(QStringLiteral("즉시 복귀"));
		m_prevButton->setEnabled(false);
		m_pauseResumeButton->setEnabled(false);
		m_pauseResumeButton->setText(QStringLiteral("|| 첫 프레임 정지"));
		m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kSubCtrlBaseStyle));
		m_nextButton->setEnabled(false);
		return;
	}

	if (st == AiClipMixer::PlayState::PREVIEW_STANDBY) {
		m_standbyCueButton->setEnabled(hasEnabledRows);
		m_standbyCueButton->setText(QStringLiteral("프리뷰 교체"));
		m_standbyCueButton->setStyleSheet(QString::fromUtf8(kPrimaryPreviewActiveStyle));
		m_videoCueButton->setEnabled(true);
		m_videoCueButton->setText(QStringLiteral("▶ 송출 전환"));
		m_videoCueButton->setToolTip(
			QStringLiteral("스트림덱의 스팅거/Cut/Fade 전환 버튼을 누르거나 이 버튼을 누르면 즉시 송출·재생됩니다"));
		m_videoCueButton->setStyleSheet(QString::fromUtf8(kPrimaryPlayStandbyStyle));
		m_returnNowButton->setEnabled(true);
		m_returnNowButton->setText(QStringLiteral("대기 해제"));
		m_prevButton->setEnabled(hasEnabledRows);
		m_pauseResumeButton->setEnabled(false);
		m_pauseResumeButton->setText(QStringLiteral("|| 첫 프레임 정지"));
		m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kSubCtrlBaseStyle));
		m_nextButton->setEnabled(hasRows);
		return;
	}

	if (st == AiClipMixer::PlayState::STANDBY) {
		m_standbyCueButton->setEnabled(ready);
		m_standbyCueButton->setText(QStringLiteral("대기 교체"));
		m_standbyCueButton->setStyleSheet(QString::fromUtf8(kPrimaryStandbyActiveStyle));
		m_videoCueButton->setEnabled(true);
		m_videoCueButton->setText(QStringLiteral("▶ 재생 시작"));
		m_videoCueButton->setStyleSheet(QString::fromUtf8(kPrimaryPlayStandbyStyle));
		m_returnNowButton->setEnabled(true);
		m_returnNowButton->setText(QStringLiteral("즉시 복귀"));
		m_prevButton->setEnabled(ready);
		m_pauseResumeButton->setEnabled(false);
		m_pauseResumeButton->setText(QStringLiteral("|| 첫 프레임 정지"));
		m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kSubCtrlBaseStyle));
		m_nextButton->setEnabled(hasRows);
		return;
	}

	if (m_aiClipMixer->isActive()) {
		const bool paused = m_aiClipMixer->isPaused();
		m_standbyCueButton->setEnabled(false);
		m_standbyCueButton->setText(QStringLiteral("프리뷰 대기"));
		m_standbyCueButton->setStyleSheet(QString::fromUtf8(kPrimaryBtnBaseStyle));

		m_videoCueButton->setEnabled(true);
		m_videoCueButton->setText(
			paused ? QStringLiteral("▶ 다시 재생")
			       : QStringLiteral("● 송출 중 (ON AIR)"));
		m_videoCueButton->setToolTip(
			paused ? QStringLiteral("일시정지된 영상을 다시 재생합니다")
			       : QStringLiteral("현재 송출 중입니다 (오클릭 중단 방지됨 — 복귀는 우측 [즉시 복귀] 사용)"));
		m_videoCueButton->setStyleSheet(QString::fromUtf8(
			paused ? kPrimaryPlayReadyStyle : kPrimaryPlayOnAirStyle));

		m_returnNowButton->setEnabled(true);
		m_returnNowButton->setText(QStringLiteral("즉시 복귀"));
		m_prevButton->setEnabled(true);
		m_pauseResumeButton->setEnabled(true);
		m_pauseResumeButton->setText(
			paused ? QStringLiteral("▶ 다시 재생")
			       : QStringLiteral("|| 첫 프레임 정지"));
		m_pauseResumeButton->setStyleSheet(QString::fromUtf8(
			paused ? kSubCtrlActiveStyle : kSubCtrlBaseStyle));
		const int activeRow = findRowById(m_playingItemId);
		bool hasNextPlayable = false;
		for (int i = activeRow + 1; i < m_rows.size(); ++i) {
			if (isRowPlayable(i)) {
				hasNextPlayable = true;
				break;
			}
		}
		m_nextButton->setEnabled(hasNextPlayable);
		return;
	}

	// IDLE
	m_standbyCueButton->setEnabled(hasEnabledRows);
	m_standbyCueButton->setText(QStringLiteral("프리뷰 대기"));
	m_standbyCueButton->setStyleSheet(QString::fromUtf8(kPrimaryBtnBaseStyle));

	m_videoCueButton->setEnabled(ready);
	m_videoCueButton->setText(QStringLiteral("▶ 영상 송출"));
	m_videoCueButton->setToolTip(QStringLiteral("영상 송출 시작 (프리뷰 대기 중 클릭 시 전환·재생)"));
	m_videoCueButton->setStyleSheet(QString::fromUtf8(kPrimaryPlayReadyStyle));

	m_returnNowButton->setEnabled(false);
	m_returnNowButton->setText(QStringLiteral("즉시 복귀"));
	m_prevButton->setEnabled(hasRows);
	m_pauseResumeButton->setEnabled(false);
	m_pauseResumeButton->setText(QStringLiteral("|| 첫 프레임 정지"));
	m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kSubCtrlBaseStyle));
	m_nextButton->setEnabled(hasRows);
}

void LiveSuiteDockWidget::resetMonitorUi()
{
	if (m_elapsedLabel) m_elapsedLabel->setText(QStringLiteral("00:00:00"));
	if (m_countdownLabel) {
		m_countdownLabel->setText(QStringLiteral("-00:00:00"));
		m_countdownLabel->setStyleSheet(QString::fromUtf8(kRemainNormalStyle));
	}
	if (m_progressBar) m_progressBar->setValue(0);
	if (m_progressPercentLabel) m_progressPercentLabel->setText(QStringLiteral("0 %"));
	if (m_audioMeterBar) m_audioMeterBar->reset();
	if (m_audioPeakLabel) m_audioPeakLabel->setText(QStringLiteral("-inf dB"));
	if (m_audioMeterContainer) m_audioMeterContainer->setVisible(false);
}

void LiveSuiteDockWidget::onCountdownTick()
{
	if (m_shuttingDown || !m_aiClipMixer) {
		return;
	}

	float peakDb = -60.0f;
	float magDb = -60.0f;
	bool hasAudio = false;
	if (m_aiClipMixer->getActiveDeckAudioLevel(peakDb, magDb, hasAudio)) {
		if (m_audioMeterContainer) {
			m_audioMeterContainer->setVisible(hasAudio);
		}
		if (hasAudio) {
			if (m_audioMeterBar) m_audioMeterBar->setLevelDb(magDb, peakDb);
			if (m_audioPeakLabel) {
				m_audioPeakLabel->setText(
					peakDb <= -59.5f ? QStringLiteral("-inf dB")
							 : QStringLiteral("%1 dB").arg(peakDb, 0, 'f', 1));
			}
		}
	}

	int64_t currentMs = 0;
	int64_t durationMs = 0;
	if (!m_aiClipMixer->getActiveDeckProgress(currentMs, durationMs)) {
		return;
	}

	// Update table row duration dynamically if it wasn't known beforehand
	const int activeRow = findRowById(m_playingItemId);
	if (activeRow >= 0 && activeRow < m_rows.size() &&
	    m_rows[activeRow].data.durationMs <= 0 && durationMs > 0) {
		m_rows[activeRow].data.durationMs = durationMs;
		if (m_playlistTable) {
			if (auto *dItem = m_playlistTable->item(activeRow, kColDuration)) {
				dItem->setText(formatMsShort(durationMs));
			}
			if (auto *tItem = m_playlistTable->item(activeRow, kColTotal)) {
				tItem->setText(formatMsShort(durationMs * std::max(1, m_rows[activeRow].data.repeatCount)));
			}
		}
	}

	const int64_t clampedTime = std::clamp<int64_t>(currentMs, 0, durationMs);
	const int64_t remainingMs = durationMs - clampedTime;

	if (m_elapsedLabel) {
		m_elapsedLabel->setText(formatHms(clampedTime));
	}
	if (m_countdownLabel) {
		m_countdownLabel->setText(QStringLiteral("-") + formatHms(remainingMs + 999));
		if (remainingMs <= 3000 && !m_aiClipMixer->isStandby()) {
			m_countdownLabel->setStyleSheet(QString::fromUtf8(kRemainWarn3sStyle));
		} else if (remainingMs <= 5000 && !m_aiClipMixer->isStandby()) {
			m_countdownLabel->setStyleSheet(QString::fromUtf8(kRemainWarn5sStyle));
		} else {
			m_countdownLabel->setStyleSheet(QString::fromUtf8(kRemainNormalStyle));
		}
	}

	const int percent = std::clamp(static_cast<int>((clampedTime * 100) / durationMs), 0, 100);
	if (m_progressBar) m_progressBar->setValue(percent);
	if (m_progressPercentLabel) {
		m_progressPercentLabel->setText(QStringLiteral("%1 %").arg(percent));
	}

	updateRuntimeTotals(clampedTime, durationMs);
}

void LiveSuiteDockWidget::onPlayStateChanged(AiClipMixer::PlayState state)
{
	switch (state) {
	case AiClipMixer::PlayState::IDLE:
		if (m_countdownTimer && m_countdownTimer->isActive()) {
			m_countdownTimer->stop();
		}
		m_playingItemId.clear();
		m_currentClipRepeatIndex = 1;
		m_currentPlaylistLoopIndex = 1;
		if (m_onAirBadge) {
			m_onAirBadge->setText(QStringLiteral("● READY"));
			m_onAirBadge->setStyleSheet(QString::fromUtf8(kBadgeReadyStyle));
		}
		resetMonitorUi();
		updateRowVisuals();
		updateNextClipLabel();
		updateRuntimeTotals();
		break;

	case AiClipMixer::PlayState::PREVIEW_STANDBY:
		if (m_countdownTimer && !m_countdownTimer->isActive()) {
			m_countdownTimer->start();
		}
		if (m_onAirBadge) {
			m_onAirBadge->setText(QStringLiteral("● PVW 대기"));
			m_onAirBadge->setStyleSheet(QString::fromUtf8(kBadgePreviewStyle));
		}
		updateRowVisuals();
		updateNextClipLabel();
		break;

	case AiClipMixer::PlayState::STANDBY:
		if (m_countdownTimer && !m_countdownTimer->isActive()) {
			m_countdownTimer->start();
		}
		if (m_onAirBadge) {
			m_onAirBadge->setText(QStringLiteral("● PGM 대기"));
			m_onAirBadge->setStyleSheet(QString::fromUtf8(kBadgeStandbyStyle));
		}
		updateRowVisuals();
		updateNextClipLabel();
		break;

	case AiClipMixer::PlayState::STARTING:
	case AiClipMixer::PlayState::PLAYING:
	case AiClipMixer::PlayState::CROSSFADING:
		if (m_countdownTimer && !m_countdownTimer->isActive()) {
			m_countdownTimer->start();
		}
		if (state == AiClipMixer::PlayState::PLAYING) {
			onCountdownTick();
		}
		if (m_onAirBadge) {
			const bool paused = m_aiClipMixer && m_aiClipMixer->isPaused();
			m_onAirBadge->setText(paused ? QStringLiteral("● PAUSED") : QStringLiteral("● ON AIR"));
			m_onAirBadge->setStyleSheet(QString::fromUtf8(
				paused ? kBadgePausedStyle : kBadgeOnAirStyle));
		}
		updateRowVisuals();
		updateNextClipLabel();
		break;

	case AiClipMixer::PlayState::RETURNING:
		if (m_countdownTimer && m_countdownTimer->isActive()) {
			m_countdownTimer->stop();
		}
		if (m_onAirBadge) {
			m_onAirBadge->setText(QStringLiteral("● RETURN"));
			m_onAirBadge->setStyleSheet(QString::fromUtf8(kBadgeReadyStyle));
		}
		resetMonitorUi();
		break;
	}

	updateTransportState();
}

void LiveSuiteDockWidget::onPauseStateChanged(bool paused)
{
	if (m_aiClipMixer && m_aiClipMixer->isActive() &&
	    m_aiClipMixer->playState() != AiClipMixer::PlayState::RETURNING &&
	    m_onAirBadge) {
		if (m_aiClipMixer->playState() == AiClipMixer::PlayState::PREVIEW_STANDBY) {
			m_onAirBadge->setText(QStringLiteral("● PVW 대기"));
			m_onAirBadge->setStyleSheet(QString::fromUtf8(kBadgePreviewStyle));
		} else if (m_aiClipMixer->playState() == AiClipMixer::PlayState::STANDBY) {
			m_onAirBadge->setText(QStringLiteral("● PGM 대기"));
			m_onAirBadge->setStyleSheet(QString::fromUtf8(kBadgeStandbyStyle));
		} else {
			m_onAirBadge->setText(paused ? QStringLiteral("● PAUSED") : QStringLiteral("● ON AIR"));
			m_onAirBadge->setStyleSheet(QString::fromUtf8(
				paused ? kBadgePausedStyle : kBadgeOnAirStyle));
		}
	}
	updateTransportState();
}

void LiveSuiteDockWidget::onReturnedToLive()
{
	if (m_returnAfterCurrentButton && m_returnAfterCurrentButton->isChecked()) {
		m_returnAfterCurrentButton->setChecked(false);
	}
	updateTransportState();
}

} // namespace mediatap
