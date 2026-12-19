#include "dock-widget.hpp"
#include "plugin-support.hpp"

#include <QAbstractItemView>
#include <QBrush>
#include <QCheckBox>
#include <QColor>
#include <QComboBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFont>
#include <QFormLayout>
#include <QFrame>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QMetaObject>
#include <QPointer>
#include <QProgressBar>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>
#include <QSignalBlocker>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

#include <algorithm>

namespace mediatap {

namespace {

constexpr int kFilePathRole = Qt::UserRole;
constexpr int kItemIdRole = Qt::UserRole + 1;
constexpr int kDisplayNameRole = Qt::UserRole + 2;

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

const char *kCueBtnReadyStyle =
	"QPushButton { background-color: #2B5B84; color: #FFFFFF; font-weight: bold; "
	"padding: 8px 12px; border-radius: 4px; }"
	"QPushButton:hover { background-color: #356EA0; }";

const char *kCueBtnOnAirStyle =
	"QPushButton { background-color: #D32F2F; color: #FFFFFF; font-weight: bold; "
	"padding: 8px 12px; border-radius: 4px; }"
	"QPushButton:hover { background-color: #E53935; }";

const char *kCueBtnDisabledStyle =
	"QPushButton { background-color: #3A3A3A; color: #888888; font-weight: bold; "
	"padding: 8px 12px; border-radius: 4px; }";

const char *kReturnAfterActiveStyle =
	"QPushButton { background-color: #F57C00; color: #FFFFFF; font-weight: bold; "
	"padding: 4px 8px; border-radius: 4px; }";

const char *kCountdownNormalStyle =
	"QLabel { background-color: #1E1E1E; color: #A5D6A7; "
	"font-family: 'Consolas', 'Courier New', monospace; font-size: 26pt; font-weight: bold; "
	"padding: 6px; border-radius: 4px; }";

const char *kCountdownWarn5sStyle =
	"QLabel { background-color: #F57C00; color: #FFFFFF; "
	"font-family: 'Consolas', 'Courier New', monospace; font-size: 26pt; font-weight: bold; "
	"padding: 6px; border-radius: 4px; }";

const char *kCountdownWarn3sStyle =
	"QLabel { background-color: #D32F2F; color: #FFFFFF; "
	"font-family: 'Consolas', 'Courier New', monospace; font-size: 26pt; font-weight: bold; "
	"padding: 6px; border-radius: 4px; }";

} // namespace

LiveSuiteDockWidget::LiveSuiteDockWidget(QWidget *parent)
	: QWidget(parent),
	  m_countdownTimer(new QTimer(this)),
	  m_aiClipMixer(new AiClipMixer(this))
{
	m_countdownTimer->setInterval(100);
	connect(m_countdownTimer, &QTimer::timeout,
		this, &LiveSuiteDockWidget::onCountdownTick);

	m_aiClipMixer->setQueueCallbacks(
		[this]() { return peekNextClipForQueue(); },
		[this](const QString &itemId) { commitNextClip(itemId); });

	setupUi();
	refreshLists();
	refreshVideoList();
	updateCueButtonState();

	connect(m_aiClipMixer, &AiClipMixer::playStateChanged,
		this, &LiveSuiteDockWidget::onPlayStateChanged);
	connect(m_aiClipMixer, &AiClipMixer::returnedToLive,
		this, &LiveSuiteDockWidget::onReturnedToLive);
	connect(m_aiClipMixer, &AiClipMixer::returnFailed, this, [this](const QString &reason) {
		updateStatusLabel(QStringLiteral("오류: ") + reason);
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

void LiveSuiteDockWidget::setupUi()
{
	setMinimumSize(180, 120);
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
	mainLayout->setContentsMargins(10, 10, 10, 10);
	mainLayout->setSpacing(6);

	// 1) Header + Folder & Refresh
	auto *headerLayout = new QHBoxLayout();
	auto *sectionLabel = new QLabel(
		QString::fromUtf8(mt_text("SectionVideoCue", "영상 자동 송출 (Video Cue)")),
		contentWidget);
	sectionLabel->setStyleSheet(QStringLiteral("font-weight: bold; font-size: 13px;"));

	m_refreshButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnRefreshLists", "목록 새로고침")), contentWidget);
	m_refreshButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

	headerLayout->addWidget(sectionLabel, 1);
	headerLayout->addWidget(m_refreshButton);
	mainLayout->addLayout(headerLayout);

	auto *folderLayout = new QHBoxLayout();
	m_selectFolderButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnSelectFolder", "영상 폴더 선택")), contentWidget);
	m_selectFolderButton->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);

	m_folderPathLabel = new QLabel(
		QString::fromUtf8(mt_text("LabelNoFolder", "폴더가 선택되지 않았습니다")), contentWidget);
	m_folderPathLabel->setWordWrap(true);
	m_folderPathLabel->setStyleSheet(QStringLiteral("color: #AAAAAA; font-size: 11px;"));

	folderLayout->addWidget(m_selectFolderButton);
	folderLayout->addWidget(m_folderPathLabel, 1);
	mainLayout->addLayout(folderLayout);

	// 2) Largest area: Checkable / Reorderable Video Queue
	m_clipListWidget = new QListWidget(contentWidget);
	m_clipListWidget->setMinimumHeight(110);
	m_clipListWidget->setDragDropMode(QAbstractItemView::InternalMove);
	m_clipListWidget->setDefaultDropAction(Qt::MoveAction);
	m_clipListWidget->setSelectionMode(QAbstractItemView::SingleSelection);
	mainLayout->addWidget(m_clipListWidget, 1);

	auto *listControlLayout = new QHBoxLayout();
	m_moveUpButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnMoveUp", "▲ 위로")), contentWidget);
	m_moveDownButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnMoveDown", "▼ 아래로")), contentWidget);
	m_toggleAllCheckButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnToggleAllCheck", "전체 선택/해제")), contentWidget);

	listControlLayout->addWidget(m_moveUpButton);
	listControlLayout->addWidget(m_moveDownButton);
	listControlLayout->addWidget(m_toggleAllCheckButton);
	mainLayout->addLayout(listControlLayout);

	auto *queueOptLayout = new QHBoxLayout();
	m_loopQueueCheckBox = new QCheckBox(
		QString::fromUtf8(mt_text("CheckLoopQueue", "선택 목록 루프 반복")),
		contentWidget);
	m_returnAfterCurrentButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnReturnAfterCurrent", "현재 영상 후 복귀")),
		contentWidget);
	m_returnAfterCurrentButton->setCheckable(true);

	queueOptLayout->addWidget(m_loopQueueCheckBox);
	queueOptLayout->addWidget(m_returnAfterCurrentButton);
	mainLayout->addLayout(queueOptLayout);

	// 3) Now Playing + Status + Mode Hint + Countdown + Progress Bar
	m_nowPlayingLabel = new QLabel(
		QString::fromUtf8(mt_text("LabelNowPlayingNone", "현재 재생: -")), contentWidget);
	m_nowPlayingLabel->setWordWrap(true);
	m_nowPlayingLabel->setStyleSheet(QStringLiteral("font-weight: bold;"));
	mainLayout->addWidget(m_nowPlayingLabel);

	m_statusLabel = new QLabel(
		QString::fromUtf8(mt_text("StatusReady", "상태: 대기")), contentWidget);
	m_statusLabel->setWordWrap(true);
	mainLayout->addWidget(m_statusLabel);

	m_modeHintLabel = new QLabel(contentWidget);
	m_modeHintLabel->setWordWrap(true);
	m_modeHintLabel->setStyleSheet(QStringLiteral("color: #AAAAAA; font-size: 11px;"));
	mainLayout->addWidget(m_modeHintLabel);

	m_countdownLabel = new QLabel(QStringLiteral("--:--"), contentWidget);
	m_countdownLabel->setAlignment(Qt::AlignCenter);
	m_countdownLabel->setStyleSheet(QString::fromUtf8(kCountdownNormalStyle));
	mainLayout->addWidget(m_countdownLabel);

	m_progressBar = new QProgressBar(contentWidget);
	m_progressBar->setRange(0, 100);
	m_progressBar->setValue(0);
	m_progressBar->setTextVisible(false);
	m_progressBar->setFixedHeight(10);
	mainLayout->addWidget(m_progressBar);

	// 4) Primary Operator Buttons: Play Cue, Return Now, Emergency Recover
	m_videoCueButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnVideoCueReady", "▶ 영상 송출 (자동 복귀)")),
		contentWidget);
	mainLayout->addWidget(m_videoCueButton);

	auto *returnActionLayout = new QHBoxLayout();
	m_returnNowButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnReturnNow", "즉시 복귀")),
		contentWidget);
	m_returnNowButton->setEnabled(false);

	m_emergencyRecoverButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnEmergencyRecover", "긴급 복구 / 마이크 원복")),
		contentWidget);

	returnActionLayout->addWidget(m_returnNowButton);
	returnActionLayout->addWidget(m_emergencyRecoverButton);
	mainLayout->addLayout(returnActionLayout);

	// 5) Collapsible Playback Settings Panel (collapsed by default)
	m_settingsToggleButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnSettingsCollapsed", "▶ 재생 설정")),
		contentWidget);
	m_settingsToggleButton->setCheckable(true);
	m_settingsToggleButton->setChecked(false);
	m_settingsToggleButton->setStyleSheet(
		QStringLiteral("QPushButton { text-align: left; font-weight: bold; padding: 5px 8px; }"));
	mainLayout->addWidget(m_settingsToggleButton);

	m_settingsPanel = new QWidget(contentWidget);
	m_settingsPanel->setVisible(false);
	auto *settingsLayout = new QVBoxLayout(m_settingsPanel);
	settingsLayout->setContentsMargins(4, 4, 4, 4);
	settingsLayout->setSpacing(8);

	// Core Settings Group
	auto *coreGroup = new QGroupBox(
		QString::fromUtf8(mt_text("GroupCoreSettings", "핵심 설정")), m_settingsPanel);
	auto *coreLayout = new QVBoxLayout(coreGroup);
	coreLayout->setContentsMargins(8, 8, 8, 8);
	coreLayout->setSpacing(6);

	auto *coreForm = new QFormLayout();
	coreForm->setContentsMargins(0, 0, 0, 0);
	coreForm->setSpacing(5);

	m_returnSceneCombo = new QComboBox(coreGroup);
	m_returnTransitionCombo = new QComboBox(coreGroup);
	m_bgmSourceCombo = new QComboBox(coreGroup);

	coreForm->addRow(
		QString::fromUtf8(mt_text("LabelReturnScene", "복귀 씬")),
		m_returnSceneCombo);
	coreForm->addRow(
		QString::fromUtf8(mt_text("LabelReturnTransition", "복귀 전환 효과")),
		m_returnTransitionCombo);
	coreForm->addRow(
		QString::fromUtf8(mt_text("LabelBgmSource", "제어 대상 오디오 (마이크/BGM)")),
		m_bgmSourceCombo);

	coreLayout->addLayout(coreForm);

	m_fullMuteCheckBox = new QCheckBox(
		QString::fromUtf8(mt_text("CheckFullMute", "재생 중 완전 음소거 (호스트 마이크용)")),
		coreGroup);
	coreLayout->addWidget(m_fullMuteCheckBox);
	settingsLayout->addWidget(coreGroup);

	// Advanced Settings Group
	auto *advGroup = new QGroupBox(
		QString::fromUtf8(mt_text("GroupAdvancedSettings", "고급 설정")), m_settingsPanel);
	auto *advLayout = new QVBoxLayout(advGroup);
	advLayout->setContentsMargins(8, 8, 8, 8);
	advLayout->setSpacing(6);

	auto *abExplainLabel = new QLabel(
		QString::fromUtf8(mt_text(
			"LabelAbExplain",
			"내부 A/B 덱이 현재·다음 영상 2개만 교대 준비해 OBS 400ms 페이드로 전환합니다 (사용자 씬 미수정).")),
		advGroup);
	abExplainLabel->setWordWrap(true);
	abExplainLabel->setStyleSheet(QStringLiteral("color: #BBBBBB; font-size: 11px;"));
	advLayout->addWidget(abExplainLabel);

	auto *advForm = new QFormLayout();
	advForm->setContentsMargins(0, 0, 0, 0);
	advForm->setSpacing(5);

	m_clipTransitionCombo = new QComboBox(advGroup);
	m_overlaySourceCombo = new QComboBox(advGroup);

	advForm->addRow(
		QString::fromUtf8(mt_text("LabelClipTransition", "클립 간 전환 효과")),
		m_clipTransitionCombo);
	advForm->addRow(
		QString::fromUtf8(mt_text("LabelOverlaySource", "영상틀 소스")),
		m_overlaySourceCombo);

	advLayout->addLayout(advForm);

	m_showOverlayCheckBox = new QCheckBox(
		QString::fromUtf8(mt_text("CheckShowOverlay", "영상틀 표시")),
		advGroup);
	advLayout->addWidget(m_showOverlayCheckBox);

	m_smartLoupeButton = new QPushButton(
		QString::fromUtf8(mt_text("BtnSmartLoupe", "Smart Loupe ON/OFF")),
		advGroup);
	m_smartLoupeButton->setCheckable(true);
	advLayout->addWidget(m_smartLoupeButton);

	settingsLayout->addWidget(advGroup);
	mainLayout->addWidget(m_settingsPanel);

	connect(m_settingsToggleButton, &QPushButton::toggled, this, [this](bool expanded) {
		if (m_settingsPanel) {
			m_settingsPanel->setVisible(expanded);
		}
		if (m_settingsToggleButton) {
			m_settingsToggleButton->setText(QString::fromUtf8(
				expanded ? mt_text("BtnSettingsExpanded", "▼ 재생 설정")
					 : mt_text("BtnSettingsCollapsed", "▶ 재생 설정")));
		}
	});

	connect(m_refreshButton, &QPushButton::clicked, this, [this]() {
		refreshLists();
		refreshVideoList();
	});
	connect(m_selectFolderButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onSelectFolderClicked);
	connect(m_clipListWidget, &QListWidget::currentItemChanged,
		this, [this](QListWidgetItem *, QListWidgetItem *) { updateCueButtonState(); });
	connect(m_clipListWidget, &QListWidget::itemClicked,
		this, [this](QListWidgetItem *) { updateCueButtonState(); });
	connect(m_clipListWidget, &QListWidget::itemChanged,
		this, [this](QListWidgetItem *) { updateCueButtonState(); });
	connect(m_clipListWidget, &QListWidget::itemDoubleClicked,
		this, &LiveSuiteDockWidget::onVideoItemDoubleClicked);

	connect(m_moveUpButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onMoveUpClicked);
	connect(m_moveDownButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onMoveDownClicked);
	connect(m_toggleAllCheckButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onToggleAllCheckClicked);
	connect(m_returnAfterCurrentButton, &QPushButton::toggled,
		this, &LiveSuiteDockWidget::onReturnAfterCurrentToggled);
	connect(m_returnNowButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onReturnNowClicked);

	connect(m_returnSceneCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_clipTransitionCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_returnTransitionCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_bgmSourceCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_overlaySourceCombo, &QComboBox::currentTextChanged,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_fullMuteCheckBox, &QCheckBox::toggled,
		this, &LiveSuiteDockWidget::onConfigChanged);
	connect(m_showOverlayCheckBox, &QCheckBox::toggled,
		this, &LiveSuiteDockWidget::onConfigChanged);

	connect(m_smartLoupeButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onSmartLoupeToggled);
	connect(m_videoCueButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onVideoCueClicked);
	connect(m_emergencyRecoverButton, &QPushButton::clicked,
		this, &LiveSuiteDockWidget::onEmergencyRecoverClicked);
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
	mt_info("Refreshed OBS lists: scenes=%lld, sources=%lld, transitions=%zu",
		static_cast<long long>(scenes.size()),
		static_cast<long long>(sourceLists.allSources.size()),
		transitions.sources.num);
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

	if (m_fullMuteCheckBox) {
		const QSignalBlocker blocker(m_fullMuteCheckBox);
		m_fullMuteCheckBox->setChecked(cfg.fullMute);
	}
	if (m_showOverlayCheckBox) {
		const QSignalBlocker blocker(m_showOverlayCheckBox);
		m_showOverlayCheckBox->setChecked(cfg.showOverlay);
	}

	syncConfigFromUi(false);
	updateModeHintLabel();
	updateCueButtonState();
}

void LiveSuiteDockWidget::refreshVideoList()
{
	if (m_shuttingDown || !m_aiClipMixer || !m_clipListWidget) {
		return;
	}

	const QString prevSelected = selectedVideoPath();
	QSet<QString> prevCheckedPaths;
	QString prevPlayingPath;
	for (int i = 0; i < m_clipListWidget->count(); ++i) {
		QListWidgetItem *item = m_clipListWidget->item(i);
		if (!item) {
			continue;
		}
		const QString path = item->data(kFilePathRole).toString();
		if (item->checkState() == Qt::Checked) {
			prevCheckedPaths.insert(path);
		}
		if (!m_playingItemId.isEmpty() &&
		    item->data(kItemIdRole).toString() == m_playingItemId) {
			prevPlayingPath = path;
		}
	}

	const QString folder = m_aiClipMixer->config().clipFolder;
	if (m_folderPathLabel) {
		if (folder.isEmpty()) {
			m_folderPathLabel->setText(
				QString::fromUtf8(mt_text("LabelNoFolder", "폴더가 선택되지 않았습니다")));
		} else {
			m_folderPathLabel->setText(QDir::toNativeSeparators(folder));
		}
	}

	const QSignalBlocker blocker(m_clipListWidget);
	m_clipListWidget->clear();

	if (!folder.isEmpty()) {
		QDir dir(folder);
		if (dir.exists()) {
			const QStringList filters = {
				QStringLiteral("*.mp4"),
				QStringLiteral("*.mov"),
				QStringLiteral("*.mkv"),
				QStringLiteral("*.webm")
			};
			const QFileInfoList files = dir.entryInfoList(
				filters, QDir::Files | QDir::Readable, QDir::Name | QDir::IgnoreCase);

			for (const QFileInfo &info : files) {
				auto *item = new QListWidgetItem(info.fileName(), m_clipListWidget);
				item->setFlags(item->flags() | Qt::ItemIsUserCheckable |
					       Qt::ItemIsDragEnabled | Qt::ItemIsSelectable |
					       Qt::ItemIsEnabled);
				const QString absPath = info.absoluteFilePath();
				const QString itemId =
					QUuid::createUuid().toString(QUuid::WithoutBraces);
				item->setData(kFilePathRole, absPath);
				item->setData(kItemIdRole, itemId);
				item->setData(kDisplayNameRole, info.fileName());
				item->setToolTip(QDir::toNativeSeparators(absPath));
				item->setCheckState(
					prevCheckedPaths.contains(absPath) ? Qt::Checked : Qt::Unchecked);

				if (absPath == prevSelected) {
					m_clipListWidget->setCurrentItem(item);
				}
				if (!prevPlayingPath.isEmpty() && absPath == prevPlayingPath) {
					m_playingItemId = itemId;
				}
			}
		}
	}

	updatePlayingItemHighlight();
	updateCueButtonState();
}

void LiveSuiteDockWidget::onSelectFolderClicked()
{
	if (m_shuttingDown || !m_aiClipMixer) {
		return;
	}

	const QString startDir = m_aiClipMixer->config().clipFolder.isEmpty()
					 ? QDir::homePath()
					 : m_aiClipMixer->config().clipFolder;

	const QString chosen = QFileDialog::getExistingDirectory(
		this,
		QString::fromUtf8(mt_text("BtnSelectFolder", "영상 폴더 선택")),
		startDir);

	if (chosen.isEmpty()) {
		return;
	}

	AiClipConfig cfg = m_aiClipMixer->config();
	cfg.clipFolder = chosen;
	m_aiClipMixer->setConfig(cfg, true);

	refreshVideoList();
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
	if (m_returnTransitionCombo && !m_returnTransitionCombo->currentText().isEmpty()) {
		cfg.returnTransition = m_returnTransitionCombo->currentText();
	}
	if (m_bgmSourceCombo && !m_bgmSourceCombo->currentText().isEmpty()) {
		cfg.bgmSource = m_bgmSourceCombo->currentText();
	}
	if (m_overlaySourceCombo && !m_overlaySourceCombo->currentText().isEmpty()) {
		cfg.overlaySource = m_overlaySourceCombo->currentText();
	}
	cfg.fullMute = m_fullMuteCheckBox ? m_fullMuteCheckBox->isChecked() : true;
	cfg.showOverlay = m_showOverlayCheckBox ? m_showOverlayCheckBox->isChecked() : true;

	m_aiClipMixer->setConfig(cfg, save);
}

void LiveSuiteDockWidget::updateModeHintLabel()
{
	if (!m_modeHintLabel || !m_aiClipMixer) {
		return;
	}

	const QString returnScene = m_returnSceneCombo ? m_returnSceneCombo->currentText() : QString();
	if (returnScene.isEmpty()) {
		m_modeHintLabel->setText(QString::fromUtf8(mt_text(
			"ModeNeedReturnScene",
			"안내: [재생 설정]에서 복귀 씬을 선택해 주세요")));
		m_modeHintLabel->setStyleSheet(
			QStringLiteral("color: #EF9A9A; font-size: 11px;"));
		return;
	}

	if (!m_aiClipMixer->isClipTransitionConfigured()) {
		m_modeHintLabel->setText(QString::fromUtf8(mt_text(
			"ModeInternalKeepTransition",
			"모드: 내부 A/B 자동 덱 — 현재 OBS 전환 유지 (짧은 클립 < 2초·오류 시 컷 폴백)")));
		m_modeHintLabel->setStyleSheet(
			QStringLiteral("color: #FFB74D; font-size: 11px;"));
		return;
	}

	const ClipTransitionInfo trInfo = m_aiClipMixer->inspectClipTransition();
	if (!trInfo.exists) {
		m_modeHintLabel->setText(
			QString::fromUtf8(mt_text(
				"ModeInternalTransitionMissing",
				"모드: 내부 A/B 자동 덱 — OBS 페이드/선택 전환('%1') 없음 (현재 OBS 전환 사용, < 2초 컷 폴백)"))
				.arg(m_aiClipMixer->config().clipTransition));
		m_modeHintLabel->setStyleSheet(
			QStringLiteral("color: #EF9A9A; font-size: 11px;"));
	} else if (trInfo.isFadeLike) {
		m_modeHintLabel->setText(
			QString::fromUtf8(mt_text(
				"ModeInternalFadeActive",
				"모드: 내부 A/B '%1' 400ms 페이드 활성 (짧은 클립 < 2초·오류 시 컷 폴백)"))
				.arg(trInfo.name));
		m_modeHintLabel->setStyleSheet(
			QStringLiteral("color: #81C784; font-size: 11px;"));
	} else {
		m_modeHintLabel->setText(
			QString::fromUtf8(mt_text(
				"ModeInternalOtherTransition",
				"모드: 내부 A/B '%1' 전환 사용 (400ms 요청, 짧은 클립 < 2초·오류 시 컷 폴백)"))
				.arg(trInfo.name));
		m_modeHintLabel->setStyleSheet(
			QStringLiteral("color: #FFB74D; font-size: 11px;"));
	}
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
	updateCueButtonState();
}

void LiveSuiteDockWidget::onMoveUpClicked()
{
	if (!m_clipListWidget) {
		return;
	}

	const int row = m_clipListWidget->currentRow();
	if (row <= 0) {
		return;
	}

	const QSignalBlocker blocker(m_clipListWidget);
	QListWidgetItem *item = m_clipListWidget->takeItem(row);
	m_clipListWidget->insertItem(row - 1, item);
	m_clipListWidget->setCurrentRow(row - 1);
}

void LiveSuiteDockWidget::onMoveDownClicked()
{
	if (!m_clipListWidget) {
		return;
	}

	const int row = m_clipListWidget->currentRow();
	if (row < 0 || row >= m_clipListWidget->count() - 1) {
		return;
	}

	const QSignalBlocker blocker(m_clipListWidget);
	QListWidgetItem *item = m_clipListWidget->takeItem(row);
	m_clipListWidget->insertItem(row + 1, item);
	m_clipListWidget->setCurrentRow(row + 1);
}

void LiveSuiteDockWidget::onToggleAllCheckClicked()
{
	if (!m_clipListWidget || m_clipListWidget->count() == 0) {
		return;
	}

	bool allChecked = true;
	for (int i = 0; i < m_clipListWidget->count(); ++i) {
		if (m_clipListWidget->item(i)->checkState() != Qt::Checked) {
			allChecked = false;
			break;
		}
	}

	const Qt::CheckState targetState = allChecked ? Qt::Unchecked : Qt::Checked;
	{
		const QSignalBlocker blocker(m_clipListWidget);
		for (int i = 0; i < m_clipListWidget->count(); ++i) {
			m_clipListWidget->item(i)->setCheckState(targetState);
		}
	}

	updateCueButtonState();
}

void LiveSuiteDockWidget::onReturnAfterCurrentToggled(bool checked)
{
	if (m_aiClipMixer) {
		m_aiClipMixer->setReturnAfterCurrent(checked);
	}
	if (!m_returnAfterCurrentButton) {
		return;
	}

	m_returnAfterCurrentButton->setStyleSheet(
		checked ? QString::fromUtf8(kReturnAfterActiveStyle) : QString());
}

QListWidgetItem *LiveSuiteDockWidget::findFirstCheckedItem() const
{
	if (!m_clipListWidget) {
		return nullptr;
	}

	for (int i = 0; i < m_clipListWidget->count(); ++i) {
		QListWidgetItem *item = m_clipListWidget->item(i);
		if (item && item->checkState() == Qt::Checked) {
			return item;
		}
	}
	return nullptr;
}

QListWidgetItem *LiveSuiteDockWidget::findItemById(const QString &itemId) const
{
	if (!m_clipListWidget || itemId.isEmpty()) {
		return nullptr;
	}

	for (int i = 0; i < m_clipListWidget->count(); ++i) {
		QListWidgetItem *item = m_clipListWidget->item(i);
		if (item && item->data(kItemIdRole).toString() == itemId) {
			return item;
		}
	}
	return nullptr;
}

QString LiveSuiteDockWidget::selectedVideoPath() const
{
	if (!m_clipListWidget) {
		return {};
	}
	QListWidgetItem *item = m_clipListWidget->currentItem();
	if (!item) {
		return {};
	}
	return item->data(kFilePathRole).toString();
}

QueuedClipInfo LiveSuiteDockWidget::peekNextClipForQueue() const
{
	if (!m_clipListWidget || m_shuttingDown) {
		return {};
	}

	if (m_returnAfterCurrentButton && m_returnAfterCurrentButton->isChecked()) {
		return {};
	}

	int currentRow = -1;
	if (!m_playingItemId.isEmpty()) {
		for (int i = 0; i < m_clipListWidget->count(); ++i) {
			QListWidgetItem *item = m_clipListWidget->item(i);
			if (item && item->data(kItemIdRole).toString() == m_playingItemId) {
				currentRow = i;
				break;
			}
		}
	}

	QListWidgetItem *nextItem = nullptr;
	for (int i = currentRow + 1; i < m_clipListWidget->count(); ++i) {
		QListWidgetItem *item = m_clipListWidget->item(i);
		if (item && item->checkState() == Qt::Checked) {
			nextItem = item;
			break;
		}
	}

	if (!nextItem && m_loopQueueCheckBox && m_loopQueueCheckBox->isChecked()) {
		nextItem = findFirstCheckedItem();
	}

	if (!nextItem) {
		return {};
	}

	return QueuedClipInfo{
		nextItem->data(kItemIdRole).toString(),
		nextItem->data(kFilePathRole).toString().toUtf8().toStdString()
	};
}

void LiveSuiteDockWidget::commitNextClip(const QString &itemId)
{
	m_playingItemId = itemId;
	updatePlayingItemHighlight();
}

void LiveSuiteDockWidget::updatePlayingItemHighlight()
{
	if (!m_clipListWidget) {
		return;
	}

	QString playingFileName;
	const QSignalBlocker blocker(m_clipListWidget);
	for (int i = 0; i < m_clipListWidget->count(); ++i) {
		QListWidgetItem *item = m_clipListWidget->item(i);
		if (!item) {
			continue;
		}

		const QString cleanName = item->data(kDisplayNameRole).toString();
		const bool isPlaying = !m_playingItemId.isEmpty() &&
				       item->data(kItemIdRole).toString() == m_playingItemId;

		QFont font = item->font();
		font.setBold(isPlaying);
		item->setFont(font);

		if (isPlaying) {
			playingFileName = cleanName;
			item->setText(QStringLiteral("▶ ") + cleanName);
			item->setBackground(QBrush(QColor(QStringLiteral("#2B5B84"))));
			item->setForeground(QBrush(QColor(QStringLiteral("#FFFFFF"))));
		} else {
			item->setText(cleanName);
			item->setBackground(QBrush());
			item->setForeground(QBrush());
		}
	}

	if (m_nowPlayingLabel) {
		if (playingFileName.isEmpty()) {
			m_nowPlayingLabel->setText(
				QString::fromUtf8(mt_text("LabelNowPlayingNone", "현재 재생: -")));
		} else {
			m_nowPlayingLabel->setText(
				QString::fromUtf8(mt_text("LabelNowPlaying", "현재 재생: %1"))
					.arg(playingFileName));
		}
	}
}

void LiveSuiteDockWidget::updateCueButtonState()
{
	if (!m_videoCueButton || !m_aiClipMixer) {
		return;
	}

	const AiClipMixer::PlayState state = m_aiClipMixer->playState();
	if (m_returnNowButton) {
		m_returnNowButton->setEnabled(
			m_aiClipMixer->isActive() && state != AiClipMixer::PlayState::RETURNING);
	}

	if (state == AiClipMixer::PlayState::RETURNING) {
		m_videoCueButton->setEnabled(false);
		m_videoCueButton->setText(
			QString::fromUtf8(mt_text("BtnVideoCueReturning", "복귀 전환 중...")));
		m_videoCueButton->setStyleSheet(QString::fromUtf8(kCueBtnDisabledStyle));
		return;
	}

	if (m_aiClipMixer->isActive()) {
		m_videoCueButton->setEnabled(true);
		m_videoCueButton->setText(
			QString::fromUtf8(mt_text("BtnVideoCueOnAir", "■ 영상 송출 중 (ON AIR)")));
		m_videoCueButton->setStyleSheet(QString::fromUtf8(kCueBtnOnAirStyle));
		return;
	}

	const QString returnScene = m_returnSceneCombo ? m_returnSceneCombo->currentText() : QString();
	const bool hasTargetVideo = (findFirstCheckedItem() != nullptr);
	const bool ready = hasTargetVideo && !returnScene.isEmpty();

	m_videoCueButton->setText(
		QString::fromUtf8(mt_text("BtnVideoCueReady", "▶ 영상 송출 (자동 복귀)")));
	m_videoCueButton->setEnabled(ready);
	m_videoCueButton->setStyleSheet(
		QString::fromUtf8(ready ? kCueBtnReadyStyle : kCueBtnDisabledStyle));
}

void LiveSuiteDockWidget::updateStatusLabel(const QString &statusText)
{
	if (m_statusLabel) {
		m_statusLabel->setText(statusText);
	}
}

void LiveSuiteDockWidget::onSmartLoupeToggled()
{
	m_smartLoupeActive = !m_smartLoupeActive;
	if (m_smartLoupeButton) {
		m_smartLoupeButton->setChecked(m_smartLoupeActive);
	}

	if (m_smartLoupeActive) {
		mt_info("Smart Loupe enabled");
		updateStatusLabel(QString::fromUtf8(
			mt_text("StatusSmartLoupeOn", "상태: Smart Loupe 활성화됨")));
	} else {
		mt_info("Smart Loupe disabled");
		updateStatusLabel(QString::fromUtf8(
			mt_text("StatusSmartLoupeOff", "상태: Smart Loupe 비활성화됨")));
	}
}

void LiveSuiteDockWidget::onVideoCueClicked()
{
	mt_info("onVideoCueClicked entered");
	if (!m_aiClipMixer) {
		return;
	}

	if (m_aiClipMixer->isActive()) {
		mt_info("Video Cue ON AIR button clicked; triggering immediate return");
		m_aiClipMixer->returnImmediately();
		return;
	}

	QListWidgetItem *startItem = findFirstCheckedItem();
	if (!startItem) {
		mt_warn("onVideoCueClicked: no checked item in queue");
		return;
	}

	const QString filePath = startItem->data(kFilePathRole).toString();
	if (filePath.isEmpty()) {
		mt_warn("onVideoCueClicked: checked item has empty file path");
		return;
	}

	syncConfigFromUi(false);

	mt_info("Video Cue button starting PlayClip: file=%s, return_scene=%s",
		filePath.toUtf8().constData(),
		m_aiClipMixer->config().returnScene.toUtf8().constData());
	if (m_aiClipMixer->PlayClip(filePath.toUtf8().toStdString())) {
		m_playingItemId = startItem->data(kItemIdRole).toString();
		updatePlayingItemHighlight();
	}
}

void LiveSuiteDockWidget::onVideoItemDoubleClicked(QListWidgetItem *item)
{
	mt_info("onVideoItemDoubleClicked entered");
	if (!item || !m_aiClipMixer) {
		return;
	}

	if (m_aiClipMixer->isActive()) {
		mt_info("onVideoItemDoubleClicked ignored while playback is active");
		return;
	}

	if (item->checkState() != Qt::Checked) {
		mt_info("onVideoItemDoubleClicked ignored: only checked items are playable");
		return;
	}

	const QString filePath = item->data(kFilePathRole).toString();
	if (filePath.isEmpty()) {
		mt_warn("onVideoItemDoubleClicked: item has empty file path");
		return;
	}

	syncConfigFromUi(false);

	mt_info("Video item double-clicked starting PlayClip: file=%s",
		filePath.toUtf8().constData());
	if (m_aiClipMixer->PlayClip(filePath.toUtf8().toStdString())) {
		m_playingItemId = item->data(kItemIdRole).toString();
		updatePlayingItemHighlight();
	}
}

void LiveSuiteDockWidget::onReturnNowClicked()
{
	mt_info("Return Now button clicked");
	if (m_aiClipMixer) {
		m_aiClipMixer->returnImmediately();
	}
}

void LiveSuiteDockWidget::onEmergencyRecoverClicked()
{
	mt_warn("Emergency Recover button clicked");
	if (m_aiClipMixer) {
		m_aiClipMixer->emergencyRecover();
	}
}

void LiveSuiteDockWidget::resetCountdownUi()
{
	if (m_countdownLabel) {
		m_countdownLabel->setText(QStringLiteral("--:--"));
		m_countdownLabel->setStyleSheet(QString::fromUtf8(kCountdownNormalStyle));
	}
	if (m_progressBar) {
		m_progressBar->setValue(0);
	}
}

void LiveSuiteDockWidget::onCountdownTick()
{
	if (m_shuttingDown || !m_aiClipMixer) {
		return;
	}

	int64_t currentMs = 0;
	int64_t durationMs = 0;
	if (!m_aiClipMixer->getActiveDeckProgress(currentMs, durationMs)) {
		return;
	}

	const int64_t clampedTime = std::clamp<int64_t>(currentMs, 0, durationMs);
	const int64_t remainingMs = durationMs - clampedTime;
	const int remainingSec = static_cast<int>((remainingMs + 999) / 1000);
	const int mins = remainingSec / 60;
	const int secs = remainingSec % 60;

	if (m_countdownLabel) {
		m_countdownLabel->setText(
			QStringLiteral("- %1:%2")
				.arg(mins, 2, 10, QLatin1Char('0'))
				.arg(secs, 2, 10, QLatin1Char('0')));

		if (remainingMs <= 3000) {
			m_countdownLabel->setStyleSheet(QString::fromUtf8(kCountdownWarn3sStyle));
		} else if (remainingMs <= 5000) {
			m_countdownLabel->setStyleSheet(QString::fromUtf8(kCountdownWarn5sStyle));
		} else {
			m_countdownLabel->setStyleSheet(QString::fromUtf8(kCountdownNormalStyle));
		}
	}

	if (m_progressBar) {
		const int percent = static_cast<int>((clampedTime * 100) / durationMs);
		m_progressBar->setValue(std::clamp(percent, 0, 100));
	}
}

void LiveSuiteDockWidget::onPlayStateChanged(AiClipMixer::PlayState state)
{
	switch (state) {
	case AiClipMixer::PlayState::IDLE:
		if (m_countdownTimer && m_countdownTimer->isActive()) {
			m_countdownTimer->stop();
		}
		m_playingItemId.clear();
		updatePlayingItemHighlight();
		resetCountdownUi();
		updateStatusLabel(QString::fromUtf8(
			mt_text("StatusReady", "상태: 대기")));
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
		updateStatusLabel(QString::fromUtf8(
			mt_text("StatusAiClipPlaying", "상태: 영상 송출 중")));
		break;
	case AiClipMixer::PlayState::RETURNING:
		if (m_countdownTimer && m_countdownTimer->isActive()) {
			m_countdownTimer->stop();
		}
		resetCountdownUi();
		updateStatusLabel(QString::fromUtf8(
			mt_text("StatusAiClipReturning", "상태: 복귀 전환 중")));
		break;
	}

	updateCueButtonState();
}

void LiveSuiteDockWidget::onReturnedToLive()
{
	if (m_returnAfterCurrentButton && m_returnAfterCurrentButton->isChecked()) {
		m_returnAfterCurrentButton->setChecked(false);
	}
	updateStatusLabel(QString::fromUtf8(
		mt_text("StatusAiClipReturned", "상태: 복귀 완료")));
	updateCueButtonState();
}

} // namespace mediatap
