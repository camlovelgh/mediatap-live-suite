#pragma once

#include <QSet>
#include <QWidget>
#include <obs-frontend-api.h>
#include <obs-hotkey.h>
#include <string>

#include "modules/ai-clip-mixer.hpp"

class QBoxLayout;
class QResizeEvent;
class QCheckBox;
class QComboBox;
class QDragEnterEvent;
class QDropEvent;
class QLabel;
class QMimeData;
class QProgressBar;
class QPushButton;
class QSlider;
class QSpinBox;
class QTableWidget;
class QTableWidgetItem;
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
	void dragEnterEvent(QDragEnterEvent *event) override;
	void dropEvent(QDropEvent *event) override;

public slots:
	void refreshLists();

private slots:
	void onStandbyCueClicked();
	void onPlayClicked();
	void onPauseResumeClicked();
	void onStopReturnClicked();
	void onPrevClipClicked();
	void onNextClipClicked();
	void onEmergencyRecoverClicked();

	void onPlaylistSelected(int index);
	void onNewPlaylistClicked();
	void onDeletePlaylistClicked();
	void onExportPlaylistsClicked();
	void onImportPlaylistsClicked();

	void onAddFilesClicked();
	void onAddFolderClicked();
	void onDeleteClipClicked();
	void onMoveUpClicked();
	void onMoveDownClicked();
	void onDuplicateClipClicked();
	void onEditClipClicked();
	void onHeaderSectionClicked(int logicalIndex);
	void onTableItemChanged(QTableWidgetItem *item);
	void onTableCellDoubleClicked(int row, int column);
	void onTableContextMenuRequested(const QPoint &pos);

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
	static void onFrontendSave(obs_data_t *save_data, bool saving, void *private_data);
	static int64_t probeMediaDurationMs(const QString &filePath);
	static bool isSupportedVideoFile(const QString &filePath);
	static QString formatHms(int64_t ms);
	static QString formatMsShort(int64_t ms);

	void setupUi();
	void updateDockLayout(int width);
	obs_source_t *selectedPlayout() const;
	QBoxLayout *m_workspaceLayout=nullptr, *m_headlineLayout=nullptr;
	QWidget *m_playlistPane=nullptr, *m_operationsPane=nullptr;
	QComboBox *m_sceneTargets=nullptr;
	bool m_compactLayout=false, m_sceneSourceSelected=false;
	void registerHotkeys();
	void unregisterHotkeys();
	void updateMonitoringDeviceLabel();
	bool canAcceptExternalDrop(const QMimeData *mimeData) const;
	void handleExternalFileDrop(QDropEvent *event);
	void appendVideoFiles(const QStringList &filePaths);
	void movePlaylistRow(int fromRow, int targetRow);
	void openClipFileLocation(int row);
	bool isRowPlayable(int row) const;
	void applyDockStyleSheet();
	void loadPlaylistsFromConfig();
	void saveCurrentPlaylistToConfig(bool writeDisk);
	void rebuildPlaylistTable();
	void updateRowVisuals();
	void updateRuntimeTotals(int64_t activeCurrentMs = 0, int64_t activeDurationMs = 0);
	void updateNextClipLabel();
	void updateModeHintLabel();
	void updateBottomOptionsToggleText();
	void updateTransitionSpinBoxStates();
	void updateMediaVolumeLabel(double db);
	void syncConfigFromUi(bool save);
	void resetMonitorUi();
	void populateComboBox(QComboBox *combo, const QStringList &items, const QString &selected);

	int findRowById(const QString &itemId) const;
	int targetStartRow() const;
	QueuedClipInfo buildClipInfoForRow(int row) const;
	QueuedClipInfo peekNextClipForQueue() const;
	void commitNextClip(const QString &itemId);
	void cuePreviewAtRow(int row);
	void startPlaybackAtRow(int row);

	// Top header
	QComboBox *m_playlistCombo = nullptr;
	QPushButton *m_quickEmergencyButton = nullptr;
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

	// 2-row broadcast control bar
	QPushButton *m_standbyCueButton = nullptr;
	QPushButton *m_videoCueButton = nullptr;
	QPushButton *m_returnNowButton = nullptr;
	QPushButton *m_prevButton = nullptr;
	QPushButton *m_pauseResumeButton = nullptr;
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

	// Bottom 4-row playout settings (collapsible)
	QPushButton *m_bottomOptionsToggleBtn = nullptr;
	QWidget *m_bottomOptionsPanel = nullptr;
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

	// Collapsible settings drawer
	QWidget *m_settingsPanel = nullptr;
	QComboBox *m_returnSceneCombo = nullptr;
	QComboBox *m_bgmSourceCombo = nullptr;
	QSpinBox *m_activateDelaySpin = nullptr;
	QCheckBox *m_fullMuteCheckBox = nullptr;
	QLabel *m_paDeviceLabel = nullptr;
	QPushButton *m_newPlaylistBtn = nullptr;
	QPushButton *m_delPlaylistBtn = nullptr;
	QPushButton *m_exportPlaylistsBtn = nullptr;
	QPushButton *m_importPlaylistsBtn = nullptr;
	QPushButton *m_returnAfterCurrentButton = nullptr;
	QLabel *m_modeHintLabel = nullptr;

	QTimer *m_countdownTimer = nullptr;
	QTimer *m_volumeSaveTimer = nullptr;

	AiClipMixer *m_aiClipMixer = nullptr;
	QList<RuntimeRow> m_rows;
	QSet<QString> m_completedItemIds;
	QString m_playingItemId;
	int m_currentClipRepeatIndex = 1;
	int m_currentPlaylistLoopIndex = 1;
	obs_hotkey_id m_hkCueStandby = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id m_hkPlayStart = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id m_hkPauseToggle = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id m_hkReturnNow = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id m_hkNextClip = OBS_INVALID_HOTKEY_ID;
	obs_hotkey_id m_hkEmergency = OBS_INVALID_HOTKEY_ID;
	bool m_shuttingDown = false;
};

} // namespace mediatap
