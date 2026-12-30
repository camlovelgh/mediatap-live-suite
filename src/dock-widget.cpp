#include "dock-widget.hpp"
#include "modules/scene-playout.hpp"
#include <memory>
#include "plugin-support.hpp"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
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
#include <QPainter>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QResizeEvent>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTimer>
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
		list->append(QString::fromUtf8(name));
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

const char *kBadgeStandbyStyle =
	"QLabel { background-color: #E65100; color: #FFFFFF; font-weight: bold; "
	"font-size: 10px; padding: 2px 8px; border-radius: 9px; }";

const char *kBadgeOnAirStyle =
	"QLabel { background-color: #D32F2F; color: #FFFFFF; font-weight: bold; "
	"font-size: 10px; padding: 2px 8px; border-radius: 9px; }";

const char *kBadgePausedStyle =
	"QLabel { background-color: #F57C00; color: #FFFFFF; font-weight: bold; "
	"font-size: 10px; padding: 2px 8px; border-radius: 9px; }";

const char *kTransportBaseStyle =
	"QPushButton { background-color: #2C3240; color: #E8ECF2; font-size: 15px; "
	"font-weight: bold; padding: 7px 6px; border: 1px solid #394152; border-radius: 5px; }"
	"QPushButton:hover { background-color: #394152; }"
	"QPushButton:disabled { background-color: #20242E; color: #5B6374; border-color: #282D38; }";

const char *kTransportPlayReadyStyle =
	"QPushButton { background-color: #1E73E8; color: #FFFFFF; font-size: 15px; "
	"font-weight: bold; padding: 7px 6px; border: 1px solid #3B8AF5; border-radius: 5px; }"
	"QPushButton:hover { background-color: #2A82F8; }"
	"QPushButton:disabled { background-color: #20242E; color: #5B6374; border-color: #282D38; }";

const char *kTransportPlayStandbyStyle =
	"QPushButton { background-color: #2E7D32; color: #FFFFFF; font-size: 15px; "
	"font-weight: bold; padding: 7px 6px; border: 1px solid #43A047; border-radius: 5px; }"
	"QPushButton:hover { background-color: #388E3C; }";

const char *kTransportPlayOnAirStyle =
	"QPushButton { background-color: #D32F2F; color: #FFFFFF; font-size: 15px; "
	"font-weight: bold; padding: 7px 6px; border: 1px solid #EF5350; border-radius: 5px; }"
	"QPushButton:hover { background-color: #E53935; }";

const char *kTransportPauseActiveStyle =
	"QPushButton { background-color: #F57C00; color: #FFFFFF; font-size: 15px; "
	"font-weight: bold; padding: 7px 6px; border: 1px solid #FFA726; border-radius: 5px; }"
	"QPushButton:hover { background-color: #FB8C00; }";

const char *kReturnAfterActiveStyle =
	"QPushButton { background-color: #F57C00; color: #FFFFFF; font-weight: bold; "
	"padding: 4px 8px; border-radius: 4px; }";

const char *kRemainNormalStyle =
	"QLabel { color: #69F0AE; font-family: 'Consolas', 'Courier New', monospace; "
	"font-size: 16px; font-weight: bold; }";

const char *kRemainWarn5sStyle =
	"QLabel { color: #FFA726; font-family: 'Consolas', 'Courier New', monospace; "
	"font-size: 16px; font-weight: bold; }";

const char *kRemainWarn3sStyle =
	"QLabel { color: #FF5252; font-family: 'Consolas', 'Courier New', monospace; "
	"font-size: 16px; font-weight: bold; }";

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
	applyDockStyleSheet();
	refreshLists();
	loadPlaylistsFromConfig();
	updateTransportState();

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

	obs_frontend_remove_event_callback(&LiveSuiteDockWidget::onFrontendEvent, this);

	if (m_aiClipMixer) {
		m_aiClipMixer->shutdown();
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
				   event == OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED ||
				   event == OBS_FRONTEND_EVENT_SCENE_LIST_CHANGED ||
				   event == OBS_FRONTEND_EVENT_TRANSITION_LIST_CHANGED) {
				safeSelf->refreshLists();
			} else if (event == OBS_FRONTEND_EVENT_TRANSITION_STOPPED &&
				   safeSelf->m_aiClipMixer) {
				safeSelf->m_aiClipMixer->onTransitionStopped();
			}
		},
		Qt::QueuedConnection);
}

void LiveSuiteDockWidget::applyDockStyleSheet()
{
	setStyleSheet(QStringLiteral(
		"QWidget#playoutDock,QWidget#playoutContent,QWidget#playoutToolbar,QScrollArea {background:#10151B;color:#EDF2F7;}"
		"QPushButton,QComboBox,QSpinBox {background:#222A34;color:#EDF2F7;border:1px solid #3A4654;"
		"border-radius:4px;padding:4px 6px;font-size:12px;}"
		"QPushButton:hover,QComboBox:hover {border-color:#559F98;}"
		"QPushButton:disabled,QComboBox:disabled {color:#828D9C;background:#191F27;}"
		"QComboBox QAbstractItemView {background:#222A34;color:#EDF2F7;selection-background-color:#206B68;}"
		"QTableWidget {"
		"  background-color: #161A22;"
		"  alternate-background-color: #1B202A;"
		"  color: #E2E7F0;"
		"  gridline-color: #262C3A;"
		"  border: 1px solid #2A3140;"
		"  border-radius: 5px;"
		"  selection-background-color: #206b68;"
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

void LiveSuiteDockWidget::resizeEvent(QResizeEvent *event)
{
	QWidget::resizeEvent(event);
	updateDockLayout(event->size().width());
}

void LiveSuiteDockWidget::updateDockLayout(int width)
{
	if (!m_workspaceLayout || !m_playlistTable)
		return;
	const bool compact = width < 680;
	if (m_compactLayout == compact)
		return;
	m_compactLayout = compact;
	m_pauseResumeButton->setText(compact?QStringLiteral("Ⅱ"):QStringLiteral("일시정지"));
	m_totalRemainingLabel->setStyleSheet(compact?
		QStringLiteral("color:#69E8CB;font:bold 17px Consolas;"):
		QStringLiteral("color:#69E8CB;font:bold 27px Consolas;"));
	m_totalDurationLabel->setStyleSheet(compact?
		QStringLiteral("color:#EDF2F7;font:bold 16px Consolas;"):
		QStringLiteral("color:#EDF2F7;font:bold 19px Consolas;"));
	m_headlineLayout->setDirection(compact?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
	m_workspaceLayout->removeWidget(m_playlistPane);
	m_workspaceLayout->removeWidget(m_operationsPane);
	m_workspaceLayout->setDirection(compact?QBoxLayout::TopToBottom:QBoxLayout::LeftToRight);
	if(compact){
		m_operationsPane->setMaximumWidth(QWIDGETSIZE_MAX);
		m_workspaceLayout->addWidget(m_operationsPane);
		m_workspaceLayout->addWidget(m_playlistPane,1);
	}else{
		m_operationsPane->setMaximumWidth(350);
		m_workspaceLayout->addWidget(m_playlistPane,3);
		m_workspaceLayout->addWidget(m_operationsPane,2);
	}
	for(const int column:{kColIndex,kColTransition,kColTotal})
		m_playlistTable->setColumnHidden(column,compact);
}

void LiveSuiteDockWidget::setupUi()
{
	setMinimumSize(280, 220);
	setObjectName("playoutDock");
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Expanding);

	auto *outerLayout = new QVBoxLayout(this);
	outerLayout->setContentsMargins(0, 0, 0, 0);
	outerLayout->setSpacing(0);

	auto *scrollArea = new QScrollArea(this);
	scrollArea->setWidgetResizable(true);
	scrollArea->setFrameShape(QFrame::NoFrame);
	scrollArea->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	scrollArea->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);


	auto *contentWidget = new QWidget(scrollArea);
	contentWidget->setObjectName("playoutContent");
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

	m_settingsToggleButton = new QPushButton(QStringLiteral("⚙"), contentWidget);
	m_settingsToggleButton->setCheckable(true);
	m_settingsToggleButton->setChecked(false);
	m_settingsToggleButton->setFixedWidth(30);
	m_settingsToggleButton->setToolTip(
		QString::fromUtf8(mt_text("TooltipSettings", "복귀 씬 / 마이크 / 고급 설정 열기")));

	topBar->addWidget(plLabel);
	topBar->addWidget(m_playlistCombo, 1);
	topBar->addWidget(m_settingsToggleButton);
	auto *toolbar = new QWidget(this);
	toolbar->setObjectName("playoutToolbar");
	topBar->setContentsMargins(8,6,8,4);
	toolbar->setLayout(topBar);
	outerLayout->addWidget(toolbar);
	m_playlistCombo->setMinimumContentsLength(5);
	m_playlistCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);

	// 2) ON AIR Monitor Card
	auto *monitorCard = new QFrame(contentWidget);
	monitorCard->setStyleSheet(QStringLiteral(
		"QFrame#monitorCard { background-color: #131720; border: 1px solid #2A3140; "
		"border-radius: 0; }"));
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
	m_nowPlayingLabel->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);

	m_clipRepeatLabel = new QLabel(QString(), monitorCard);
	m_clipRepeatLabel->setStyleSheet(
		QStringLiteral("color: #B0BAC9; font-size: 11px; font-weight: bold;"));
	m_clipRepeatLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);

	monHeader->addWidget(m_onAirBadge);
	monHeader->addWidget(m_nowPlayingLabel, 1);
	monHeader->addWidget(m_clipRepeatLabel);
	auto *headline = new QWidget(monitorCard);
	m_headlineLayout = new QBoxLayout(QBoxLayout::LeftToRight,headline);
	m_headlineLayout->setContentsMargins(0,0,0,0);
	m_headlineLayout->addLayout(monHeader,1);
	monLayout->addWidget(headline);

	m_elapsedLabel = new QLabel(QStringLiteral("00:00:00"), monitorCard);
	m_elapsedLabel->setAlignment(Qt::AlignCenter);
	m_elapsedLabel->setStyleSheet(QStringLiteral(
		"QLabel { color: #FFFFFF; font-family: 'Consolas', 'Courier New', monospace; "
		"font-size: 16px; font-weight: bold; }"));

	m_countdownLabel = new QLabel(QStringLiteral("00:00:00"), monitorCard);
	m_countdownLabel->setAlignment(Qt::AlignCenter);
	m_countdownLabel->setStyleSheet(QString::fromUtf8(kRemainNormalStyle));

	m_elapsedLabel->hide();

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
	auto *nextTitle = new QLabel(QStringLiteral("다음"), monitorCard);
	nextTitle->setStyleSheet(
		QStringLiteral("color: #7E8899; font-size: 11px; font-weight: bold;"));
	m_nextClipLabel = new QLabel(QStringLiteral("-"), monitorCard);
	m_nextClipLabel->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
	m_nextClipLabel->setStyleSheet(QStringLiteral("color: #D6DCE6; font-size: 11px;"));
	nextRow->addWidget(nextTitle);
	nextRow->addWidget(m_nextClipLabel, 1);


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


	outerLayout->addWidget(monitorCard);
	outerLayout->addWidget(scrollArea,1);
	auto *workspace=new QWidget(contentWidget);
	m_workspaceLayout=new QBoxLayout(QBoxLayout::LeftToRight,workspace);
	m_workspaceLayout->setContentsMargins(0,0,0,0);
	m_workspaceLayout->setSpacing(10);
	mainLayout->addWidget(workspace,1);
	m_playlistPane=new QWidget(workspace);
	m_playlistPane->setObjectName("playoutPlaylistPane");
	auto *playlistLayout=new QVBoxLayout(m_playlistPane);
	playlistLayout->setContentsMargins(0,0,0,0);
	m_operationsPane=new QWidget(workspace);
	m_operationsPane->setObjectName("playoutOperationsPane");
	auto *operations=new QVBoxLayout(m_operationsPane);
	operations->setContentsMargins(0,0,0,0);
	operations->setSpacing(6);

	// 3) 5-Button Broadcast Transport Bar (⏮ ▶ ⏸ ⏹ ⏭)
	auto *transportLayout = new QHBoxLayout();
	transportLayout->setSpacing(5);

	m_prevButton = new QPushButton(QStringLiteral("⏮"), contentWidget);
	m_prevButton->setToolTip(QStringLiteral("이전 영상 (대기 시 첫 프레임 대기)"));
	m_prevButton->setStyleSheet(QString::fromUtf8(kTransportBaseStyle));

	m_videoCueButton = new QPushButton(QStringLiteral("재생"), contentWidget);
	m_videoCueButton->setToolTip(QStringLiteral("영상 송출 / 재생 시작"));
	m_videoCueButton->setStyleSheet(QString::fromUtf8(kTransportPlayReadyStyle));

	m_pauseResumeButton = new QPushButton(QStringLiteral("일시정지"), contentWidget);
	m_pauseResumeButton->setToolTip(QStringLiteral("일시정지 / 계속"));
	m_pauseResumeButton->setAccessibleName(QStringLiteral("일시정지 또는 계속"));
	m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kTransportBaseStyle));

	m_returnNowButton = new QPushButton(QStringLiteral("정지"), contentWidget);
	m_returnNowButton->setToolTip(QStringLiteral("정지 및 복귀 씬 전환"));
	m_returnNowButton->setStyleSheet(QString::fromUtf8(kTransportBaseStyle));

	m_nextButton = new QPushButton(QStringLiteral("⏭"), contentWidget);
	m_nextButton->setToolTip(QStringLiteral("다음 영상으로 전환"));
	m_nextButton->setStyleSheet(QString::fromUtf8(kTransportBaseStyle));

	for(auto *button:{m_prevButton,m_videoCueButton,m_pauseResumeButton,m_returnNowButton,m_nextButton})
		button->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);
	transportLayout->addWidget(m_prevButton, 1);
	transportLayout->addWidget(m_videoCueButton, 1);
	transportLayout->addWidget(m_pauseResumeButton, 1);
	transportLayout->addWidget(m_returnNowButton, 1);
	transportLayout->addWidget(m_nextButton, 1);
	auto *legacyTransport=new QWidget(m_operationsPane);
	transportLayout->setContentsMargins(0,0,0,0);
	legacyTransport->setLayout(transportLayout);
	operations->addWidget(legacyTransport);

	// 4) Compact Audio Routing & Pre-Play Level Strip
	auto *audioStrip = new QHBoxLayout();
	audioStrip->setSpacing(6);

	m_mediaAudioModeCombo = new QComboBox(contentWidget);
	m_mediaAudioModeCombo->addItem(
		QString::fromUtf8(mt_text("AudioModePaAndOutput", "PA + 방송")),
		QStringLiteral("pa_and_output"));
	m_mediaAudioModeCombo->addItem(
		QString::fromUtf8(mt_text("AudioModeOutputOnly", "방송만")),
		QStringLiteral("output_only"));
	m_mediaAudioModeCombo->addItem(
		QString::fromUtf8(mt_text("AudioModePaOnly", "PA만")),
		QStringLiteral("pa_only"));
	m_mediaAudioModeCombo->setMaximumWidth(115);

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
	operations->addLayout(audioStrip);
	operations->addWidget(m_audioMeterContainer);
	operations->addLayout(nextRow);

	auto *sourcePanel = new QWidget(m_operationsPane);
	auto *sourceLayout = new QVBoxLayout(sourcePanel);
	sourceLayout->setContentsMargins(0,0,0,0);
	auto *targets = new QComboBox(sourcePanel);
	targets->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	sourceLayout->addWidget(targets);
	auto *device = new QLabel(sourcePanel);
	device->setWordWrap(true);
	operations->insertWidget(operations->indexOf(m_audioMeterContainer),device);
	device->setToolTip(QStringLiteral("OBS 설정 → 오디오 → 고급 → 모니터링 장치"));
	device->setStyleSheet(QStringLiteral("color:#AEBBCB;font-size:12px;"));
	auto *buttons = new QHBoxLayout();
	auto *apply = new QPushButton(QStringLiteral("편성 적용"),sourcePanel);
	auto *play = new QPushButton(QStringLiteral("재생"),sourcePanel);
	auto *pause = new QPushButton(QStringLiteral("일시정지"),sourcePanel);
	auto *stop = new QPushButton(QStringLiteral("정지"),sourcePanel);
	play->setStyleSheet(QStringLiteral("QPushButton:enabled{background:#167B72;color:white;font-weight:bold;}"));
	for(auto *button:{play,pause,stop,apply}){button->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);buttons->addWidget(button);}
	sourceLayout->addLayout(buttons);
	operations->insertWidget(0,sourcePanel);
	operations->addStretch(1);
	auto selectedSource=[targets]{
		return std::unique_ptr<obs_source_t,decltype(&obs_source_release)>(
			obs_get_source_by_uuid(targets->currentData().toString().toUtf8().constData()),obs_source_release);
	};
	connect(apply,&QPushButton::clicked,this,[this,selectedSource]{
		auto source=selectedSource();
		if(!source||m_rows.empty()||m_aiClipMixer->isActive())return;
		const auto state=obs_source_media_get_state(source.get());
		if(state==OBS_MEDIA_STATE_PLAYING||state==OBS_MEDIA_STATE_PAUSED)return;
		QStringList paths;
		Repeats repeats;
		repeats.rounds=m_totalLoopCombo->currentData().toInt();
		for(const auto &row:m_rows){
			paths<<row.data.filePath;
			repeats.items<<row.data.repeatCount;
		}
		auto cfg=obs_data_create();
		storeList(cfg,paths,repeats);
		obs_source_update(source.get(),cfg);
		obs_data_release(cfg);
		applyPlayoutRoute(source.get(),m_mediaAudioModeCombo->currentData().toString());
	});
	connect(play,&QPushButton::clicked,this,[this,selectedSource]{
		auto source=selectedSource();
		if(source&&!m_aiClipMixer->isActive())obs_source_media_play_pause(source.get(),false);
	});
	connect(pause,&QPushButton::clicked,this,[selectedSource]{
		if(auto source=selectedSource())
			obs_source_media_play_pause(source.get(),obs_source_media_get_state(source.get())==OBS_MEDIA_STATE_PLAYING);
	});
	connect(stop,&QPushButton::clicked,this,[selectedSource]{if(auto source=selectedSource())obs_source_media_stop(source.get());});
	connect(m_mediaAudioModeCombo,&QComboBox::activated,this,[this,selectedSource](int){
		if(auto source=selectedSource())applyPlayoutRoute(source.get(),m_mediaAudioModeCombo->currentData().toString());
	});
	auto *timer=new QTimer(sourcePanel);
	connect(timer,&QTimer::timeout,this,[this,targets,device,apply,play,pause,stop,buttons,legacyTransport,selectedSource]{
		if(!targets->view()->isVisible()){
			const auto selected=targets->currentData();
			QSignalBlocker blocker(targets);
			targets->clear();
			targets->addItem(QStringLiteral("기존 독 송출"));
			obs_enum_sources([](void *data,obs_source_t *source){
				if(!strcmp(obs_source_get_id(source),"mediatap_playout_source"))
					static_cast<QComboBox*>(data)->addItem(QString::fromUtf8(obs_source_get_name(source)),
						QString::fromUtf8(obs_source_get_uuid(source)));
				return true;
			},targets);
			targets->setCurrentIndex(qMax(0,targets->findData(selected)));
		}
		const char *monitor=nullptr,*id=nullptr;
		obs_get_audio_monitoring_device(&monitor,&id);
		device->setText(QStringLiteral("PA 장치 · %1").arg(monitor?QString::fromUtf8(monitor):QStringLiteral("미설정")));
		auto source=selectedSource();
		const bool selectionChanged=m_sceneSourceSelected!=bool(source);
		m_sceneSourceSelected=bool(source);
		legacyTransport->setVisible(!source);
		for(int i=0;i<buttons->count();++i)buttons->itemAt(i)->widget()->setVisible(bool(source));
		if(selectionChanged&&!source){
			const QSignalBlocker blocker(m_mediaAudioModeCombo);
			m_mediaAudioModeCombo->setCurrentIndex(m_mediaAudioModeCombo->findData(m_aiClipMixer->config().mediaAudioMode));
			resetMonitorUi();
			updateRowVisuals();
			updateNextClipLabel();
			updateRuntimeTotals();
			onPlayStateChanged(m_aiClipMixer->playState());
		}
		if(source){
			auto cfg=obs_source_get_settings(source.get());
			Repeats repeats;
			const auto paths=playlist(cfg,&repeats);
			obs_data_release(cfg);
			QList<qint64> lengths;
			for(const auto &path:paths){
				const auto row=std::find_if(m_rows.cbegin(),m_rows.cend(),[&](const RuntimeRow &entry){return entry.data.filePath==path;});
				lengths<<(row!=m_rows.cend()&&row->data.durationMs>0?row->data.durationMs:unknown);
			}
			calldata_t cd{};
			proc_handler_call(obs_source_get_proc_handler(source.get()),"sj_status",&cd);
			const Cursor cursor{int(calldata_int(&cd,"index")),calldata_int(&cd,"play"),calldata_int(&cd,"round")};
			const auto peak=calldata_int(&cd,"peak");
			calldata_free(&cd);
			const auto state=obs_source_media_get_state(source.get());
			const bool samePlaylist=paths.size()==m_rows.size()&&std::equal(paths.cbegin(),paths.cend(),m_rows.cbegin(),
				[](const QString &path,const RuntimeRow &row){return path==row.data.filePath;});
			for(int row=0;row<m_playlistTable->rowCount();++row){
				const bool active=samePlaylist&&row==cursor.index&&
					(state==OBS_MEDIA_STATE_PLAYING||state==OBS_MEDIA_STATE_PAUSED);
				const bool done=samePlaylist&&(row<cursor.index||state==OBS_MEDIA_STATE_ENDED);
				if(auto *badge=m_playlistTable->item(row,kColStatus)){
					badge->setText(active?QStringLiteral("▶"):done?QStringLiteral("✓"):QString());
					badge->setForeground(QColor("#69E8CB"));
				}
				for(int col=0;col<kColCount;++col)
					if(auto *cell=m_playlistTable->item(row,col))cell->setBackground(active?QBrush(QColor("#16504D")):QBrush());
			}
			const auto position=obs_source_media_get_time(source.get());
			const bool ended=state==OBS_MEDIA_STATE_ENDED;
			const bool playing=state==OBS_MEDIA_STATE_PLAYING;
			const bool paused=state==OBS_MEDIA_STATE_PAUSED;
			m_onAirBadge->setText(playing?"● 송출 중":paused?"Ⅱ 일시정지":ended?"✓ 송출 완료":"○ 대기");
			m_onAirBadge->setStyleSheet(QString::fromUtf8(playing?kBadgeOnAirStyle:kBadgeReadyStyle));
			const auto name=QFileInfo(paths.value(cursor.index)).fileName();
			m_nowPlayingLabel->setText(name);
			m_nowPlayingLabel->setToolTip(name);
			auto upcoming=cursor;
			const bool hasNext=!ended&&!paths.empty()&&upcoming.advance(repeats);
			m_nextClipLabel->setText(hasNext?QFileInfo(paths.value(upcoming.index)).fileName():ended?"마지막 화면 유지":"—");
			m_clipRepeatLabel->setText(paths.empty()?QString():QString("%1회차").arg(cursor.play));
			const float db=playing&&peak>0?float(20*std::log10(peak/1000000.0)):-60.f;
			m_audioMeterBar->setLevelDb(db,db);
			m_audioPeakLabel->setText(db<=-60?QStringLiteral("−∞ dB"):QStringLiteral("%1 dB").arg(db,0,'f',1));
			{
				const QSignalBlocker blocker(m_mediaAudioModeCombo);
				const auto route=obs_source_get_monitoring_enabled(source.get())?
					(obs_source_get_audio_mixers(source.get())?"pa_and_output":"pa_only"):"output_only";
				m_mediaAudioModeCombo->setCurrentIndex(m_mediaAudioModeCombo->findData(QString::fromLatin1(route)));
			}
			const auto duration=obs_source_media_get_duration(source.get());
			if(cursor.index>=0&&cursor.index<lengths.size()&&duration>0)lengths[cursor.index]=duration;
			const auto times=calculate(lengths,repeats,cursor,obs_source_media_get_time(source.get()));
			auto display=[](qint64 ms){return ms==unlimited?QStringLiteral("∞"):ms<0?QStringLiteral("미확정"):formatHms(ms);};
			m_totalDurationLabel->setText(display(times.total));
			m_totalRemainingLabel->setText(display(ended?0:times.left));
			m_countdownLabel->setText(display(ended?0:times.playLeft));
			const int percent=duration>0?int(std::clamp<qint64>(position*100/duration,0,100)):0;
			m_progressBar->setValue(percent);
			m_progressPercentLabel->setText(QString("%1 %").arg(percent));
		}
		const auto state=source?obs_source_media_get_state(source.get()):OBS_MEDIA_STATE_NONE;
		const bool playing=state==OBS_MEDIA_STATE_PLAYING,paused=state==OBS_MEDIA_STATE_PAUSED;
		apply->setEnabled(bool(source)&&!playing&&!paused&&!m_rows.empty()&&!m_aiClipMixer->isActive());
		play->setEnabled(source&&obs_source_active(source.get())&&!playing&&!m_aiClipMixer->isActive());
		stop->setEnabled(bool(source)&&(playing||paused||state==OBS_MEDIA_STATE_ENDED));
		for(auto *button:{m_prevButton,m_videoCueButton,m_pauseResumeButton,m_returnNowButton,m_nextButton})
			if(m_sceneSourceSelected)button->setEnabled(false);
		if(!m_sceneSourceSelected)updateTransportState();
		pause->setEnabled(playing||paused);
		pause->setText(paused?QStringLiteral("계속"):QStringLiteral("일시정지"));
		m_mediaVolumeSlider->setVisible(!source);
		m_mediaVolumeLabel->setVisible(!source);
		play->setText(state==OBS_MEDIA_STATE_ENDED?QStringLiteral("다시 재생"):QStringLiteral("재생"));
	});
	timer->start(350);

	// 5) 7-Column Playlist Table
	m_playlistTable = new QTableWidget(0, kColCount, contentWidget);
	m_playlistTable->setHorizontalHeaderLabels({
		QString(),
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
	m_playlistTable->verticalHeader()->setDefaultSectionSize(25);

	QHeaderView *hdr = m_playlistTable->horizontalHeader();
	hdr->setSectionResizeMode(kColStatus, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColIndex, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColTitle, QHeaderView::Stretch);
	hdr->setSectionResizeMode(kColDuration, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColRepeat, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColTransition, QHeaderView::Fixed);
	hdr->setSectionResizeMode(kColTotal, QHeaderView::Fixed);
	m_playlistTable->setColumnWidth(kColStatus, 24);
	m_playlistTable->setColumnWidth(kColIndex, 34);
	m_playlistTable->setColumnWidth(kColDuration, 54);
	m_playlistTable->setColumnWidth(kColRepeat, 38);
	m_playlistTable->setColumnWidth(kColTransition, 54);
	m_playlistTable->setColumnWidth(kColTotal, 56);

	playlistLayout->addWidget(m_playlistTable, 1);
	m_playlistTable->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	m_playlistTable->setObjectName("playoutPlaylistTable");

	// 6) 6-Button Table Toolbar (+ 추가 | 🗑 삭제 | ↑ | ↓ | 복제 | 편집)
	auto *tableBar = new QHBoxLayout();
	tableBar->setSpacing(4);

	m_addClipButton = new QPushButton(QStringLiteral("+ 추가"), contentWidget);
	auto *addMenu = new QMenu(m_addClipButton);
	addMenu->addAction(QStringLiteral("영상 파일 추가..."), this, &LiveSuiteDockWidget::onAddFilesClicked);
	addMenu->addAction(QStringLiteral("폴더 전체 불러오기..."), this, &LiveSuiteDockWidget::onAddFolderClicked);
	m_addClipButton->setMenu(addMenu);

	m_deleteClipButton = new QPushButton(QStringLiteral("삭제"), contentWidget);
	m_moveUpButton = new QPushButton(QStringLiteral("↑"), contentWidget);
	m_moveUpButton->setFixedWidth(30);
	m_moveDownButton = new QPushButton(QStringLiteral("↓"), contentWidget);
	m_moveDownButton->setFixedWidth(30);
	m_duplicateClipButton = new QPushButton(QStringLiteral("복제"), contentWidget);
	m_editClipButton = new QPushButton(QStringLiteral("편집"), contentWidget);

	tableBar->addWidget(m_addClipButton);
	tableBar->addWidget(m_deleteClipButton);
	tableBar->addWidget(m_moveUpButton);
	tableBar->addWidget(m_moveDownButton);
	tableBar->addWidget(m_duplicateClipButton);
	tableBar->addWidget(m_editClipButton);
	playlistLayout->addLayout(tableBar);
	for(auto *button:{m_addClipButton,m_deleteClipButton,m_duplicateClipButton,m_editClipButton})
		button->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Fixed);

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


	// 8) Bottom Total Runtime Summary Bar
	auto *sumLayout = new QHBoxLayout();
	sumLayout->setSpacing(5);
	const auto addClock = [sumLayout,monitorCard](const QString &name,QLabel *value) {
		auto *cell=new QVBoxLayout();
		cell->setSpacing(2);
		auto *label=new QLabel(name,monitorCard);
		label->setAlignment(Qt::AlignCenter);
		label->setStyleSheet(QStringLiteral("color:#B8C4D3;font-size:11px;"));
		value->setAlignment(Qt::AlignCenter);
		cell->addWidget(label);
		cell->addWidget(value);
		sumLayout->addLayout(cell,1);
	};
	m_totalRemainingLabel=new QLabel(QStringLiteral("00:00:00"),monitorCard);
	m_totalRemainingLabel->setObjectName("playoutTotalRemaining");
	m_totalRemainingLabel->setStyleSheet(QStringLiteral("color:#69E8CB;font: bold 23px Consolas;"));
	m_totalDurationLabel=new QLabel(QStringLiteral("00:00:00"),monitorCard);
	m_totalDurationLabel->setStyleSheet(QStringLiteral("color:#EDF2F7;font: bold 18px Consolas;"));
	addClock(QStringLiteral("편성 전체 남음"),m_totalRemainingLabel);
	addClock(QStringLiteral("현재 영상 남음"),m_countdownLabel);
	addClock(QStringLiteral("편성 전체 길이"),m_totalDurationLabel);
	m_headlineLayout->addLayout(sumLayout,2);
	m_compactLayout=width()>=680;
	updateDockLayout(width());

	// 9) Collapsible Gear Settings Drawer (collapsed by default)
	m_settingsPanel = new QWidget(contentWidget);
	m_settingsPanel->setVisible(false);
	auto *settingsLayout = new QVBoxLayout(m_settingsPanel);
	settingsLayout->setContentsMargins(2, 4, 2, 2);
	settingsLayout->setSpacing(6);
	settingsLayout->addLayout(ctrlGrid);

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
	auto *newPlBtn = new QPushButton(QStringLiteral("+ 새 플레이리스트"), advGroup);
	auto *delPlBtn = new QPushButton(QStringLiteral("플레이리스트 삭제"), advGroup);
	plMgmtRow->addWidget(newPlBtn);
	plMgmtRow->addWidget(delPlBtn);
	advLayout->addLayout(plMgmtRow);

	auto *advForm = new QFormLayout();
	advForm->setContentsMargins(0, 0, 0, 0);
	advForm->setSpacing(5);
	m_overlaySourceCombo = new QComboBox(advGroup);
	advForm->addRow(QStringLiteral("영상틀 소스"), m_overlaySourceCombo);
	advLayout->addLayout(advForm);

	auto *advChkRow = new QHBoxLayout();
	m_showOverlayCheckBox = new QCheckBox(QStringLiteral("영상틀 표시"), advGroup);
	m_returnAfterCurrentButton = new QPushButton(QStringLiteral("현재 영상 후 복귀"), advGroup);
	m_returnAfterCurrentButton->setCheckable(true);
	advChkRow->addWidget(m_showOverlayCheckBox);
	advChkRow->addWidget(m_returnAfterCurrentButton);
	advLayout->addLayout(advChkRow);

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
	});
	connect(m_playlistCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
		this, &LiveSuiteDockWidget::onPlaylistSelected);
	connect(newPlBtn, &QPushButton::clicked, this, &LiveSuiteDockWidget::onNewPlaylistClicked);
	connect(delPlBtn, &QPushButton::clicked, this, &LiveSuiteDockWidget::onDeletePlaylistClicked);

	connect(m_prevButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onPrevClipClicked);
	connect(m_videoCueButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onPlayClicked);
	connect(m_pauseResumeButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onPauseResumeClicked);
	connect(m_returnNowButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onStopReturnClicked);
	connect(m_nextButton, &QPushButton::clicked, this, &LiveSuiteDockWidget::onNextClipClicked);

	connect(m_mediaAudioModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
		this, [this](int) { if(!m_sceneSourceSelected)onConfigChanged(); });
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

	connect(m_playlistTable, &QTableWidget::currentCellChanged,
		this, [this](int, int, int, int) { updateTransportState(); });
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
	updateModeHintLabel();
	updateTransportState();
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

	const bool isStandby = m_aiClipMixer && m_aiClipMixer->isStandby();
	const bool isActive = m_aiClipMixer && m_aiClipMixer->isActive();

	for (int i = 0; i < m_rows.size() && i < m_playlistTable->rowCount(); ++i) {
		const RuntimeRow &r = m_rows[i];
		const bool isPlaying = isActive && !m_playingItemId.isEmpty() &&
				       r.itemId == m_playingItemId;
		const bool isDone = m_completedItemIds.contains(r.itemId);

		QTableWidgetItem *stItem = m_playlistTable->item(i, kColStatus);
		if (stItem) {
			if (isPlaying) {
				stItem->setText(isStandby ? QStringLiteral("⏸") : QStringLiteral("▶"));
				stItem->setForeground(QBrush(QColor(isStandby ? "#FFA726" : "#42A5F5")));
			} else if (isDone) {
				stItem->setText(QStringLiteral("✔"));
				stItem->setForeground(QBrush(QColor("#69F0AE")));
			} else {
				stItem->setText(QString());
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
				cell->setBackground(QBrush(QColor("#16504D")));
			} else {
				cell->setBackground(QBrush());
			}
		}
	}

	const int activeRow = findRowById(m_playingItemId);
	if (m_nowPlayingLabel) {
		if (activeRow >= 0 && activeRow < m_rows.size()) {
			m_nowPlayingLabel->setText(
				QStringLiteral("%1  %2")
					.arg(activeRow + 1, 2, 10, QLatin1Char('0'))
					.arg(m_rows[activeRow].data.title));
		} else {
			m_nowPlayingLabel->setText(QStringLiteral("대기 중"));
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
	for (const RuntimeRow &r : m_rows) {
		onePassMs += std::max<int64_t>(0, r.data.durationMs) * std::max(1, r.data.repeatCount);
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
			remainingMs += std::max<int64_t>(0, m_rows[i].data.durationMs) *
				       std::max(1, m_rows[i].data.repeatCount);
		}
		if (loopCount > 1 && m_currentPlaylistLoopIndex < loopCount) {
			remainingMs += static_cast<int64_t>(loopCount - m_currentPlaylistLoopIndex) * onePassMs;
		}
	}

	if (m_totalRemainingLabel) {
		m_totalRemainingLabel->setText(formatHms(remainingMs));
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

	if (activeRow + 1 < m_rows.size()) {
		m_nextClipLabel->setText(m_rows[activeRow + 1].data.title);
		return;
	}

	const int loopCount = m_totalLoopCombo ? m_totalLoopCombo->currentData().toInt() : 1;
	if (loopCount == 0 || m_currentPlaylistLoopIndex < loopCount) {
		m_nextClipLabel->setText(m_rows[0].data.title + QStringLiteral(" (반복)"));
		return;
	}

	m_nextClipLabel->setText(
		m_endActionCombo ? QStringLiteral("(%1)").arg(m_endActionCombo->currentText())
				 : QStringLiteral("(종료)"));
}

void LiveSuiteDockWidget::onPlaylistSelected(int index)
{
	if (m_shuttingDown || !m_aiClipMixer || index < 0) {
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
	if (!m_aiClipMixer || !m_playlistCombo) {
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
	if (!m_aiClipMixer || !m_playlistCombo || m_playlistCombo->count() <= 1) {
		QMessageBox::information(this, QStringLiteral("플레이리스트"),
					 QStringLiteral("최소 1개의 플레이리스트가 필요합니다."));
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

void LiveSuiteDockWidget::onAddFilesClicked()
{
	const QString startDir = m_aiClipMixer && !m_aiClipMixer->config().clipFolder.isEmpty()
					 ? m_aiClipMixer->config().clipFolder
					 : QDir::homePath();
	const QStringList files = QFileDialog::getOpenFileNames(
		this, QStringLiteral("영상 파일 추가"), startDir,
		QStringLiteral("Video Files (*.mp4 *.mov *.mkv *.webm *.avi);;All Files (*.*)"));
	if (files.isEmpty()) {
		return;
	}

	for (const QString &file : files) {
		const QFileInfo fi(file);
		RuntimeRow row;
		row.itemId = QUuid::createUuid().toString(QUuid::WithoutBraces);
		row.data.title = fi.completeBaseName();
		row.data.filePath = fi.absoluteFilePath();
		row.data.durationMs = probeMediaDurationMs(row.data.filePath);
		row.data.repeatCount = 1;
		m_rows.append(row);
	}

	if (m_aiClipMixer) {
		AiClipConfig cfg = m_aiClipMixer->config();
		cfg.clipFolder = QFileInfo(files.first()).absolutePath();
		m_aiClipMixer->setConfig(cfg, false);
	}

	saveCurrentPlaylistToConfig(true);
	rebuildPlaylistTable();
	if (m_playlistTable && m_playlistTable->currentRow() < 0 && !m_rows.isEmpty()) {
		m_playlistTable->selectRow(0);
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
		QStringLiteral("*.mkv"), QStringLiteral("*.webm")
	};
	const QFileInfoList files = dir.entryInfoList(
		filters, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);

	for (const QFileInfo &fi : files) {
		RuntimeRow row;
		row.itemId = QUuid::createUuid().toString(QUuid::WithoutBraces);
		row.data.title = fi.completeBaseName();
		row.data.filePath = fi.absoluteFilePath();
		row.data.durationMs = probeMediaDurationMs(row.data.filePath);
		row.data.repeatCount = 1;
		m_rows.append(row);
	}

	if (m_aiClipMixer) {
		AiClipConfig cfg = m_aiClipMixer->config();
		cfg.clipFolder = folder;
		m_aiClipMixer->setConfig(cfg, false);
	}

	saveCurrentPlaylistToConfig(true);
	rebuildPlaylistTable();
	if (m_playlistTable && !m_rows.isEmpty()) {
		m_playlistTable->selectRow(0);
	}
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

	form->addRow(QStringLiteral("표시 이름"), titleEdit);
	form->addRow(QStringLiteral("반복 횟수"), repeatSpin);
	form->addRow(QStringLiteral("클립 전환"), trCombo);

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
		saveCurrentPlaylistToConfig(true);
		rebuildPlaylistTable();
		m_playlistTable->selectRow(row);
	}
}

void LiveSuiteDockWidget::onTableCellDoubleClicked(int row, int column)
{
	if (row < 0 || row >= m_rows.size()) {
		return;
	}
	if (column == kColRepeat || column == kColTransition) {
		onEditClipClicked();
		return;
	}
	if (!m_sceneSourceSelected && m_aiClipMixer && !m_aiClipMixer->isActive()) {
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
		if (sel >= 0 && sel < m_rows.size()) {
			return sel;
		}
	}
	return 0;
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

	// 1) Repeat current clip if repeatCount not yet reached
	if (m_currentClipRepeatIndex < std::max(1, m_rows[activeRow].data.repeatCount)) {
		return buildClipInfoForRow(activeRow);
	}

	// 2) Advance to next row in playlist
	if (activeRow + 1 < m_rows.size()) {
		return buildClipInfoForRow(activeRow + 1);
	}

	// 3) Loop entire playlist if total loop count allows
	const int loopCount = m_totalLoopCombo ? m_totalLoopCombo->currentData().toInt() : 1;
	if (loopCount == 0 || m_currentPlaylistLoopIndex < loopCount) {
		return buildClipInfoForRow(0);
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
		++m_currentClipRepeatIndex;
	} else {
		if (prevRow >= 0 && prevRow < m_rows.size()) {
			m_completedItemIds.insert(m_rows[prevRow].itemId);
		}
		if (prevRow >= 0 && nextRow == 0 && prevRow == m_rows.size() - 1) {
			++m_currentPlaylistLoopIndex;
			m_completedItemIds.clear();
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
	if (!m_aiClipMixer || row < 0 || row >= m_rows.size()) {
		return;
	}
	syncConfigFromUi(false);
	const std::string filePath = m_rows[row].data.filePath.toUtf8().toStdString();
	if (m_aiClipMixer->PlayClip(filePath)) {
		m_completedItemIds.clear();
		for (int i = 0; i < row; ++i) {
			m_completedItemIds.insert(m_rows[i].itemId);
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
	if(m_sceneSourceSelected)return;
	if (!m_aiClipMixer) {
		return;
	}

	const AiClipMixer::PlayState st = m_aiClipMixer->playState();
	if (st == AiClipMixer::PlayState::STANDBY) {
		syncConfigFromUi(false);
		m_aiClipMixer->PlayFromStandby();
		return;
	}
	if (m_aiClipMixer->isActive()) {
		if (m_aiClipMixer->isPaused()) {
			m_aiClipMixer->setPaused(false);
		} else {
			m_aiClipMixer->returnImmediately();
		}
		return;
	}

	const int row = targetStartRow();
	if (row >= 0) {
		startPlaybackAtRow(row);
	}
}

void LiveSuiteDockWidget::onPauseResumeClicked()
{
	if (!m_aiClipMixer) {
		return;
	}

	const AiClipMixer::PlayState st = m_aiClipMixer->playState();
	if (st == AiClipMixer::PlayState::IDLE || st == AiClipMixer::PlayState::STANDBY) {
		const int row = targetStartRow();
		if (row < 0 || row >= m_rows.size()) {
			return;
		}
		syncConfigFromUi(false);
		if (m_aiClipMixer->CueStandby(m_rows[row].data.filePath.toUtf8().toStdString())) {
			m_playingItemId = m_rows[row].itemId;
			m_currentClipRepeatIndex = 1;
			m_currentPlaylistLoopIndex = 1;
			updateRowVisuals();
			updateNextClipLabel();
			updateRuntimeTotals();
			updateTransportState();
		}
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

	const AiClipMixer::PlayState st = m_aiClipMixer->playState();
	if (st == AiClipMixer::PlayState::IDLE || st == AiClipMixer::PlayState::STANDBY) {
		onPauseResumeClicked();
		return;
	}

	const int activeRow = findRowById(m_playingItemId);
	const int prevRow = std::max(0, activeRow - 1);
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
	if (activeRow >= 0 && activeRow + 1 < m_rows.size()) {
		m_aiClipMixer->JumpToClip(buildClipInfoForRow(activeRow + 1));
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
		m_returnAfterCurrentButton->setStyleSheet(
			checked ? QString::fromUtf8(kReturnAfterActiveStyle) : QString());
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
	const bool hasRows = !m_rows.isEmpty();
	const bool hasSelection = m_playlistTable && m_playlistTable->currentRow() >= 0;
	const bool hasReturnScene = m_returnSceneCombo && !m_returnSceneCombo->currentText().isEmpty();
	const bool ready = hasRows && hasReturnScene;

	if (m_deleteClipButton) m_deleteClipButton->setEnabled(hasSelection);
	if (m_moveUpButton) m_moveUpButton->setEnabled(hasSelection && m_playlistTable->currentRow() > 0);
	if (m_moveDownButton) m_moveDownButton->setEnabled(hasSelection && m_playlistTable->currentRow() < m_rows.size() - 1);
	if (m_duplicateClipButton) m_duplicateClipButton->setEnabled(hasSelection);
	if (m_editClipButton) m_editClipButton->setEnabled(hasSelection);

	if (st == AiClipMixer::PlayState::RETURNING) {
		m_prevButton->setEnabled(false);
		m_videoCueButton->setEnabled(false);
		m_videoCueButton->setStyleSheet(QString::fromUtf8(kTransportBaseStyle));
		m_pauseResumeButton->setEnabled(false);
		m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kTransportBaseStyle));
		m_returnNowButton->setEnabled(false);
		m_nextButton->setEnabled(false);
		return;
	}

	if (st == AiClipMixer::PlayState::STANDBY) {
		m_prevButton->setEnabled(ready);
		m_videoCueButton->setEnabled(true);
		m_videoCueButton->setStyleSheet(QString::fromUtf8(kTransportPlayStandbyStyle));
		m_pauseResumeButton->setEnabled(ready);
		m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kTransportPauseActiveStyle));
		m_returnNowButton->setEnabled(true);
		m_nextButton->setEnabled(hasRows);
		return;
	}

	if (m_aiClipMixer->isActive()) {
		const bool paused = m_aiClipMixer->isPaused();
		m_prevButton->setEnabled(true);
		m_videoCueButton->setEnabled(true);
		m_videoCueButton->setStyleSheet(QString::fromUtf8(
			paused ? kTransportPlayReadyStyle : kTransportPlayOnAirStyle));
		m_pauseResumeButton->setEnabled(true);
		m_pauseResumeButton->setStyleSheet(QString::fromUtf8(
			paused ? kTransportPauseActiveStyle : kTransportBaseStyle));
		m_returnNowButton->setEnabled(true);
		const int activeRow = findRowById(m_playingItemId);
		m_nextButton->setEnabled(activeRow >= 0 && activeRow + 1 < m_rows.size());
		return;
	}

	// IDLE
	m_prevButton->setEnabled(ready);
	m_videoCueButton->setEnabled(ready);
	m_videoCueButton->setStyleSheet(QString::fromUtf8(kTransportPlayReadyStyle));
	m_pauseResumeButton->setEnabled(ready);
	m_pauseResumeButton->setStyleSheet(QString::fromUtf8(kTransportBaseStyle));
	m_returnNowButton->setEnabled(false);
	m_nextButton->setEnabled(hasRows);
}

void LiveSuiteDockWidget::resetMonitorUi()
{
	if (m_elapsedLabel) m_elapsedLabel->setText(QStringLiteral("00:00:00"));
	if (m_countdownLabel) {
		m_countdownLabel->setText(QStringLiteral("00:00:00"));
		m_countdownLabel->setStyleSheet(QString::fromUtf8(kRemainNormalStyle));
	}
	if (m_progressBar) m_progressBar->setValue(0);
	if (m_progressPercentLabel) m_progressPercentLabel->setText(QStringLiteral("0 %"));
	if (m_audioMeterBar) m_audioMeterBar->reset();
	if (m_audioPeakLabel) m_audioPeakLabel->setText(QStringLiteral("-inf dB"));
	if (m_audioMeterContainer) m_audioMeterContainer->setVisible(true);
}

void LiveSuiteDockWidget::onCountdownTick()
{
	if(m_sceneSourceSelected)return;
	if (m_shuttingDown || !m_aiClipMixer) {
		return;
	}

	float peakDb = -60.0f;
	float magDb = -60.0f;
	bool hasAudio = false;
	if (m_aiClipMixer->getActiveDeckAudioLevel(peakDb, magDb, hasAudio)) {
		if (m_audioMeterContainer) {
			m_audioMeterContainer->setVisible(true);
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
		m_countdownLabel->setText(formatHms(remainingMs + 999));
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

	case AiClipMixer::PlayState::STANDBY:
		if (m_countdownTimer && !m_countdownTimer->isActive()) {
			m_countdownTimer->start();
		}
		if (m_onAirBadge) {
			m_onAirBadge->setText(QStringLiteral("● STANDBY"));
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
		if (m_aiClipMixer->playState() == AiClipMixer::PlayState::STANDBY) {
			m_onAirBadge->setText(QStringLiteral("● STANDBY"));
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
