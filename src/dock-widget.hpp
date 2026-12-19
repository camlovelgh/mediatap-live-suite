#pragma once

#include <QWidget>
#include <obs-frontend-api.h>
#include <string>

#include "modules/ai-clip-mixer.hpp"

class QCheckBox;
class QComboBox;
class QLabel;
class QListWidget;
class QListWidgetItem;
class QProgressBar;
class QPushButton;
class QTimer;

namespace mediatap {

class LiveSuiteDockWidget : public QWidget {
	Q_OBJECT

public:
	explicit LiveSuiteDockWidget(QWidget *parent = nullptr);
	~LiveSuiteDockWidget() override;

	void shutdown();

public slots:
	void refreshLists();
	void refreshVideoList();

private slots:
	void onSmartLoupeToggled();
	void onVideoCueClicked();
	void onReturnNowClicked();
	void onEmergencyRecoverClicked();
	void onSelectFolderClicked();
	void onVideoItemDoubleClicked(QListWidgetItem *item);
	void onMoveUpClicked();
	void onMoveDownClicked();
	void onToggleAllCheckClicked();
	void onReturnAfterCurrentToggled(bool checked);
	void onPlayStateChanged(mediatap::AiClipMixer::PlayState state);
	void onReturnedToLive();
	void onConfigChanged();
	void updateCueButtonState();
	void onCountdownTick();

private:
	static void onFrontendEvent(enum obs_frontend_event event, void *data);

	void setupUi();
	void updateStatusLabel(const QString &statusText);
	void updateModeHintLabel();
	void syncConfigFromUi(bool save);
	void resetCountdownUi();
	void updatePlayingItemHighlight();
	void populateComboBox(QComboBox *combo, const QStringList &items, const QString &selected);

	QListWidgetItem *findFirstCheckedItem() const;
	QListWidgetItem *findItemById(const QString &itemId) const;
	QString selectedVideoPath() const;
	QueuedClipInfo peekNextClipForQueue() const;
	void commitNextClip(const QString &itemId);

	QLabel *m_statusLabel = nullptr;
	QLabel *m_nowPlayingLabel = nullptr;
	QPushButton *m_refreshButton = nullptr;
	QPushButton *m_settingsToggleButton = nullptr;
	QWidget *m_settingsPanel = nullptr;
	QComboBox *m_returnSceneCombo = nullptr;
	QComboBox *m_clipTransitionCombo = nullptr;
	QComboBox *m_returnTransitionCombo = nullptr;
	QComboBox *m_bgmSourceCombo = nullptr;
	QComboBox *m_overlaySourceCombo = nullptr;
	QLabel *m_modeHintLabel = nullptr;
	QCheckBox *m_showOverlayCheckBox = nullptr;
	QCheckBox *m_fullMuteCheckBox = nullptr;

	QPushButton *m_selectFolderButton = nullptr;
	QLabel *m_folderPathLabel = nullptr;
	QListWidget *m_clipListWidget = nullptr;
	QPushButton *m_moveUpButton = nullptr;
	QPushButton *m_moveDownButton = nullptr;
	QPushButton *m_toggleAllCheckButton = nullptr;

	QCheckBox *m_loopQueueCheckBox = nullptr;
	QPushButton *m_returnAfterCurrentButton = nullptr;
	QPushButton *m_returnNowButton = nullptr;

	QLabel *m_countdownLabel = nullptr;
	QProgressBar *m_progressBar = nullptr;
	QTimer *m_countdownTimer = nullptr;

	QPushButton *m_smartLoupeButton = nullptr;
	QPushButton *m_videoCueButton = nullptr;
	QPushButton *m_emergencyRecoverButton = nullptr;

	AiClipMixer *m_aiClipMixer = nullptr;
	QString m_playingItemId;
	bool m_smartLoupeActive = false;
	bool m_shuttingDown = false;
};

} // namespace mediatap
