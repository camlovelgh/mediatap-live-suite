#pragma once

#include <QSet>
#include <QWidget>
#include <obs-frontend-api.h>
#include <string>

#include "modules/ai-clip-mixer.hpp"

class QBoxLayout;
class QResizeEvent;
class QCheckBox;
class QComboBox;
class QLabel;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class QTableWidget;
class QTimer;

namespace mediatap {

class AudioMeterBar;

class LiveSuiteDockWidget : public QWidget {
	Q_OBJECT

public:
	explicit LiveSuiteDockWidget(QWidget *parent = nullptr);
	~LiveSuiteDockWidget() override;

	void shutdown();

protected:
	void resizeEvent(QResizeEvent *event) override;

public slots:
	void refreshLists();

private slots:
	void onSmartLoupeToggled();
	void onPlayClicked();
	void onPauseResumeClicked();
	void onStopReturnClicked();
	void onPrevClipClicked();
	void onNextClipClicked();
	void onEmergencyRecoverClicked();

	void onPlaylistSelected(int index);
	void onNewPlaylistClicked();
	void onDeletePlaylistClicked();

	void onAddFilesClicked();
	void onAddFolderClicked();
	void onDeleteClipClicked();
	void onMoveUpClicked();
	void onMoveDownClicked();
	void onDuplicateClipClicked();
	void onEditClipClicked();
	void onTableCellDoubleClicked(int row, int column);

	void onReturnAfterCurrentToggled(bool checked);
	void onPlayStateChanged(mediatap::AiClipMixer::PlayState state);
	void onPauseStateChanged(bool paused);
	void onReturnedToLive();
	void onConfigChanged();
	void updateTransportState();
	void onCountdownTick();

private:
	struct RuntimeRow {
		QString itemId;
		PlaylistItemData data;
	};

	static void onFrontendEvent(enum obs_frontend_event event, void *data);
	static int64_t probeMediaDurationMs(const QString &filePath);
	static QString formatHms(int64_t ms);
	static QString formatMsShort(int64_t ms);

	void setupUi();
	void updateDockLayout(int width);
	QBoxLayout *m_workspaceLayout = nullptr;
	QBoxLayout *m_headlineLayout = nullptr;
	QWidget *m_playlistPane = nullptr;
	QWidget *m_operationsPane = nullptr;
	bool m_compactLayout = false;
	void applyDockStyleSheet();
	void loadPlaylistsFromConfig();
	void saveCurrentPlaylistToConfig(bool writeDisk);
	void rebuildPlaylistTable();
	void updateRowVisuals();
	void updateRuntimeTotals(int64_t activeCurrentMs = 0, int64_t activeDurationMs = 0);
	void updateNextClipLabel();
	void updateModeHintLabel();
	void updateMediaVolumeLabel(double db);
	void syncConfigFromUi(bool save);
	void resetMonitorUi();
	void populateComboBox(QComboBox *combo, const QStringList &items, const QString &selected);

	int findRowById(const QString &itemId) const;
	int targetStartRow() const;
	QueuedClipInfo buildClipInfoForRow(int row) const;
	QueuedClipInfo peekNextClipForQueue() const;
	void commitNextClip(const QString &itemId);
	void startPlaybackAtRow(int row);

	// Top header
	QComboBox *m_playlistCombo = nullptr;
	QPushButton *m_settingsToggleButton = nullptr;

	// ON AIR monitor card
	QLabel *m_onAirBadge = nullptr;
	QLabel *m_nowPlayingLabel = nullptr;
	QLabel *m_clipRepeatLabel = nullptr;
	QLabel *m_elapsedLabel = nullptr;
	QLabel *m_countdownLabel = nullptr;
	QProgressBar *m_progressBar = nullptr;
	QLabel *m_progressPercentLabel = nullptr;
	QLabel *m_nextClipLabel = nullptr;
	QWidget *m_audioMeterContainer = nullptr;
	AudioMeterBar *m_audioMeterBar = nullptr;
	QLabel *m_audioPeakLabel = nullptr;

	// 5-button transport bar
	QPushButton *m_prevButton = nullptr;
	QPushButton *m_videoCueButton = nullptr;
	QPushButton *m_pauseResumeButton = nullptr;
	QPushButton *m_returnNowButton = nullptr;
	QPushButton *m_nextButton = nullptr;

	// Pre-play audio strip
	QComboBox *m_mediaAudioModeCombo = nullptr;
	QSlider *m_mediaVolumeSlider = nullptr;
	QLabel *m_mediaVolumeLabel = nullptr;

	// Playlist table + toolbar
	QTableWidget *m_playlistTable = nullptr;
	QPushButton *m_addClipButton = nullptr;
	QPushButton *m_deleteClipButton = nullptr;
	QPushButton *m_moveUpButton = nullptr;
	QPushButton *m_moveDownButton = nullptr;
	QPushButton *m_duplicateClipButton = nullptr;
	QPushButton *m_editClipButton = nullptr;

	// Bottom 4-row playout settings
	QComboBox *m_totalLoopCombo = nullptr;
	QLabel *m_loopProgressLabel = nullptr;
	QComboBox *m_clipTransitionCombo = nullptr;
	QSpinBox *m_clipTransitionMsSpin = nullptr;
	QComboBox *m_endActionCombo = nullptr;
	QComboBox *m_returnTransitionCombo = nullptr;
	QSpinBox *m_returnTransitionMsSpin = nullptr;

	// Bottom runtime totals
	QLabel *m_totalDurationLabel = nullptr;
	QLabel *m_totalRemainingLabel = nullptr;

	// Collapsible settings drawer (gear button)
	QWidget *m_settingsPanel = nullptr;
	QComboBox *m_returnSceneCombo = nullptr;
	QComboBox *m_bgmSourceCombo = nullptr;
	QCheckBox *m_fullMuteCheckBox = nullptr;
	QComboBox *m_overlaySourceCombo = nullptr;
	QCheckBox *m_showOverlayCheckBox = nullptr;
	QPushButton *m_returnAfterCurrentButton = nullptr;
	QPushButton *m_refreshButton = nullptr;
	QPushButton *m_emergencyRecoverButton = nullptr;
	QPushButton *m_smartLoupeButton = nullptr;
	QLabel *m_modeHintLabel = nullptr;

	QTimer *m_countdownTimer = nullptr;
	QTimer *m_volumeSaveTimer = nullptr;

	AiClipMixer *m_aiClipMixer = nullptr;
	QList<RuntimeRow> m_rows;
	QSet<QString> m_completedItemIds;
	QString m_playingItemId;
	int m_currentClipRepeatIndex = 1;
	int m_currentPlaylistLoopIndex = 1;
	bool m_smartLoupeActive = false;
	bool m_shuttingDown = false;
	bool m_sceneSourceSelected = false;
};

} // namespace mediatap
