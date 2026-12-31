#pragma once

#include <QList>
#include <memory>
#include <QObject>
#include <QString>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <obs-module.h>
#include <string>

class QTimer;

namespace mediatap {

class PaOutput;
class PlayoutAudio;

struct PlaylistItemData {
	QString title;
	QString filePath;
	int64_t durationMs = 0;
	int repeatCount = 1;
	QString transition; // empty = default transition
	double gainDb = 0.0;
	bool enabled = true;
};

struct PlaylistData {
	QString name;
	QList<PlaylistItemData> items;
};

struct AiClipConfig {
	QString clipFolder;
	QString clipTransition = QStringLiteral("fade"); // "fade" | "cut"
	int clipTransitionMs = 400;
	QString returnScene;
	QString returnTransition = QStringLiteral("[현재 전환 유지]");
	int returnTransitionMs = 500;
	int activateDelayMs = 0; // 0..1500 ms (Stinger transition playback start delay)
	bool bottomOptionsExpanded = true;
	QString endAction = QStringLiteral("return_scene"); // return_scene | preview_scene | hold_last_frame
	int playlistLoopCount = 1; // 0 = infinite, 1..N = finite
	QString activePlaylist = QStringLiteral("기본 플레이리스트");
	QList<PlaylistData> playlists;
	QString bgmSource = QStringLiteral("[없음]");
	QString mediaAudioMode = QStringLiteral("pa_and_output");
	double mediaVolumeDb = 0.0;
	QString paDevice;
	double paVolumeDb = 0.0;
	bool fullMute = true;
	double duckDb = -18.0;
	int fadeMs = 300;
};

struct QueuedClipInfo {
	QString itemId;
	std::string filePath;
	QString transitionOverride;
	int transitionDurationMs = -1;
	double gainDb = 0.0;
};

class AiClipMixer : public QObject {
	Q_OBJECT

public:
	enum class PlayState {
		IDLE,
		PREVIEW_STANDBY,
		STANDBY,
		STARTING,
		PLAYING,
		CROSSFADING,
		RETURNING
	};
	Q_ENUM(PlayState)

	using PeekNextClipCallback = std::function<QueuedClipInfo()>;
	using CommitNextClipCallback = std::function<void(const QString &itemId)>;

	static constexpr const char *kNoneAudioLabel = "[없음]";
	static constexpr const char *kKeepTransitionLabel = "[현재 전환 유지]";
	static constexpr const char *kPublicPlayoutSceneName = "[MediaTap] 영상 플레이어";

	static QString normalizeClipTransitionMode(const QString &raw, bool allowEmpty = false);
	static bool isCutClipTransition(const QString &modeOrName);

	explicit AiClipMixer(QObject *parent = nullptr);
	~AiClipMixer() override;

	bool loadPresets();
	bool savePresets() const;

	const AiClipConfig &config() const { return m_config; }
	void setConfig(const AiClipConfig &config, bool save = true);
	void setMediaVolumeDb(double db, bool save = false);
	void setQueueCallbacks(PeekNextClipCallback peekCb, CommitNextClipCallback commitCb);
	void setReturnAfterCurrent(bool enabled);
	bool isReturnAfterCurrent() const { return m_returnAfterCurrent; }

	bool isPublicPlayoutSceneInPreview() const;
	bool isPublicPlayoutSceneOnProgram() const;
	bool waitingForReturnScene() const { return m_waitingForReturnScene; }
	bool restorePreviewScene();
	bool seekActiveDeck(int64_t targetMs);
	bool getActiveDeckProgress(int64_t &outCurrentMs, int64_t &outDurationMs) const;
	bool getActiveDeckAudioLevel(float &outPeakDb, float &outMagDb, bool &outHasAudio) const;
	bool isActive() const { return m_playState != PlayState::IDLE; }
	bool isPreviewStandby() const { return m_playState == PlayState::PREVIEW_STANDBY; }
	bool isStandby() const
	{
		return m_playState == PlayState::STANDBY ||
		       m_playState == PlayState::PREVIEW_STANDBY;
	}
	bool isPaused() const { return m_isPaused; }
	PlayState playState() const { return m_playState; }

	bool ensurePlayoutSceneReady();
	bool CuePreview(const std::string &file_path, double gainDb = 0.0);
	void CancelPreviewStandby();
	bool CueStandby(const std::string &file_path, double gainDb = 0.0);
	bool PlayFromStandby();
	bool PlayClip(const std::string &file_path, double gainDb = 0.0);
	bool JumpToClip(const QueuedClipInfo &clip);
	void togglePause();
	void setPaused(bool paused);
	void triggerCue();
	void returnImmediately();
	void emergencyRecover();
	void shutdown();

public slots:
	void onTransitionStopped();
	void onExternalSceneChanged();
	void onSceneCollectionReset();
	void restoreSavedTransition();

signals:
	void playStateChanged(mediatap::AiClipMixer::PlayState state);
	void pauseStateChanged(bool paused);
	void returnedToLive();
	void returnFailed(const QString &reason);

private slots:
	void handleMediaEnded(uint64_t sessionId,
			      std::shared_ptr<obs_weak_source_t> emittedWeak);
	void handlePublicSceneActivated();
	void handlePublicSceneDeactivated();
	void onFadeTimerTick();
	void onPlayoutTimerTick();

private:
	enum class FadeMode {
		None,
		FadeOutToMute,
		FadeOutToDuck,
		FadeInRestore
	};

	static void onMediaEnded(void *data, calldata_t *cd);
	static void onPublicSceneActivateSignal(void *data, calldata_t *cd);
	static void onPublicSceneDeactivateSignal(void *data, calldata_t *cd);
	static void onVolmeterUpdated(void *param, const float magnitude[MAX_AUDIO_CHANNELS],
				      const float peak[MAX_AUDIO_CHANNELS],
				      const float input_peak[MAX_AUDIO_CHANNELS]);
	static float dbToMul(double db);
	static double mulToDb(float mul);
	static bool isNoneLabel(const QString &name);
	static bool isKeepTransitionLabel(const QString &name);

	int64_t msSinceLastSwitch() const;
	bool isHardLocked() const;
	void markSwitchTimestamp();

	int activeDeckIndex() const { return m_activeIsB ? 1 : 0; }
	int standbyDeckIndex() const { return m_activeIsB ? 0 : 1; }
	obs_source_t *activeDeckSource() const { return m_deckSource[activeDeckIndex()]; }
	obs_source_t *standbyDeckSource() const { return m_deckSource[standbyDeckIndex()]; }
	obs_scene_t *activeDeckScene() const { return m_deckScene[activeDeckIndex()]; }
	obs_scene_t *standbyDeckScene() const { return m_deckScene[standbyDeckIndex()]; }

	bool ensureInternalDecks();
	void syncDeckCanvasBounds();
	void applyMediaAudioRouting();
	void applyMediaVolume();
	void resetPauseState();
	void attachVolmeterToDeck(obs_source_t *deck);
	void detachVolmeter();
	void destroyVolmeter();
	void releaseInternalDecks();
	void cancelActivateDelayTimer(bool restoreAudioIfPending);

	QString resolveReadPresetPath() const;
	bool writeJsonToFile(const QString &filePath, const QByteArray &jsonBytes) const;
	bool updateClipSourceSettings(obs_source_t *clip, const std::string &file_path,
				      QByteArray &outNormalizedUtf8,
				      bool closeWhenInactive = true,
				      bool restartOnActivate = true) const;

	void connectPublicSceneSignals(obs_source_t *publicSceneSource);
	void disconnectPublicSceneSignals();
	bool startPlaybackFromCuedDeckA();

	void applyTemporaryTransition(const QString &transitionName, int overrideDurationMs);
	void handleActiveClipEnded();
	void beginReturnToLive(bool forceUnmuteIfIdle, bool forceReturnScene = false);
	void completeReturnToLive();
	void onReturnFallbackTimeout();
	QString resolveTargetReturnScene(bool forceReturnScene) const;
	bool isCurrentSceneReturnScene() const;

	void connectMediaEnded(obs_source_t *clipSource);
	void disconnectMediaEnded();
	void startControlledAudioFadeOut();
	void startVolumeFade(const QString &sourceName, float startMul, float targetMul,
			     int durationMs, FadeMode mode);
	void restoreAudioImmediate(bool forceUnmuteIfIdle);
	bool switchToScene(const QString &sceneName);
	bool switchToSceneSource(obs_source_t *sceneSource);
	void setPlayState(PlayState newState);

	AiClipConfig m_config;
	PeekNextClipCallback m_peekNextClipCallback;
	CommitNextClipCallback m_commitNextClipCallback;

	// Public playout scene (visible in OBS Scene List for Studio Mode Preview & Stream Deck)
	// + internal private fade_transition mixer and A/B playout decks
	obs_scene_t *m_publicPlayoutScene = nullptr;
	obs_source_t *m_abMixer = nullptr;
	obs_source_t *m_playoutInput = nullptr;
	std::unique_ptr<PlayoutAudio> m_broadcastAudio;
	obs_sceneitem_t *m_abMixerItem = nullptr;
	obs_weak_source_t *m_connectedPublicSceneWeak = nullptr;

	obs_scene_t *m_deckScene[2] = {nullptr, nullptr};
	std::unique_ptr<PaOutput> m_paOutput;
	static void forwardPaAudio(void *, obs_source_t *, const audio_data *, bool);
	void updatePaMix();
	unsigned m_paRate = 0;
	bool m_paStereo = false;

	obs_source_t *m_deckSource[2] = {nullptr, nullptr};
	obs_sceneitem_t *m_deckItem[2] = {nullptr, nullptr};
	double m_deckGainDb[2] = {0.0, 0.0};

	PlayState m_playState = PlayState::IDLE;
	std::atomic<uint64_t> play_session_id_{0};
	std::chrono::steady_clock::time_point last_switch_time_{};

	bool m_shuttingDown = false;
	bool m_activeIsB = false;
	bool m_isPaused = false;
	bool m_standbyHoldPending = false;
	bool m_standbyPauseRequested = false;
	bool m_standbySeekRequested = false;
	bool m_playWhenReady = false;
	bool m_rewoundPlayback = false;
	bool m_waitingForReturnScene = false;
	bool m_activateDelayPending = false;
	bool m_returnAfterCurrent = false;
	int64_t m_cuedSeekMs = 0;

	bool next_preloaded_ = false;
	std::string preloaded_file_path_;
	QString preloaded_item_id_;

	bool m_pendingClipEnd = false;
	uint64_t m_pendingClipEndSession = 0;
	int m_returnRetryCount = 0;
	QString m_activeReturnTargetScene;

	obs_weak_source_t *m_connectedClipWeak = nullptr;
	obs_weak_source_t *m_savedTransitionWeak = nullptr;
	int m_savedTransitionDurationMs = -1;
	bool m_restoreTransitionPending = false;

	obs_volmeter_t *m_volmeter = nullptr;
	std::atomic<float> m_audioPeakDb{-60.0f};
	std::atomic<float> m_audioMagDb{-60.0f};
	std::atomic<bool> m_audioHasSignal{false};

	QTimer *m_fadeTimer = nullptr;
	QTimer *m_playoutTimer = nullptr;
	QTimer *m_broadcastTimer = nullptr;
	QTimer *m_returnFallbackTimer = nullptr;
	QTimer *m_activateDelayTimer = nullptr;

	FadeMode m_fadeMode = FadeMode::None;
	bool m_audioControlled = false;
	QString m_controlledAudioSource;
	float m_originalBgmMul = 1.0f;
	bool m_originalBgmMuted = false;

	float m_fadeStartMul = 1.0f;
	float m_fadeTargetMul = 1.0f;
	int m_fadeElapsedMs = 0;
	int m_fadeDurationMs = 0;
};

} // namespace mediatap
