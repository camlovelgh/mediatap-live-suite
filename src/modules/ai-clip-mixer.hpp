#pragma once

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

struct AiClipConfig {
	QString clipFolder;
	QString clipTransition = QStringLiteral("[자동 페이드 400ms]");
	QString returnScene;
	QString returnTransition = QStringLiteral("[현재 전환 유지]");
	QString bgmSource = QStringLiteral("[없음]");
	QString overlaySource = QStringLiteral("[없음]");
	bool showOverlay = true;
	bool fullMute = true;
	double duckDb = -18.0;
	int fadeMs = 300;
};

struct QueuedClipInfo {
	QString itemId;
	std::string filePath;
};

struct ClipTransitionInfo {
	bool exists = false;
	bool isFadeLike = false;
	bool isAutoFade = false;
	QString name;
};

class AiClipMixer : public QObject {
	Q_OBJECT

public:
	enum class PlayState {
		IDLE,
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
	static constexpr const char *kAutoFadeTransitionLabel = "[자동 페이드 400ms]";

	explicit AiClipMixer(QObject *parent = nullptr);
	~AiClipMixer() override;

	bool loadPresets();
	bool savePresets() const;

	const AiClipConfig &config() const { return m_config; }
	void setConfig(const AiClipConfig &config, bool save = true);
	void setQueueCallbacks(PeekNextClipCallback peekCb, CommitNextClipCallback commitCb);
	void setReturnAfterCurrent(bool enabled);
	bool isReturnAfterCurrent() const { return m_returnAfterCurrent; }
	void applyOverlayVisibility();

	bool isClipTransitionConfigured() const;
	ClipTransitionInfo inspectClipTransition() const;
	bool getActiveDeckProgress(int64_t &outCurrentMs, int64_t &outDurationMs) const;
	bool isActive() const { return m_playState != PlayState::IDLE; }
	PlayState playState() const { return m_playState; }

	bool PlayClip(const std::string &file_path);
	void triggerCue();
	void returnImmediately();
	void emergencyRecover();
	void shutdown();

public slots:
	void onTransitionStopped();
	void onSceneCollectionReset();
	void restoreSavedTransition();

signals:
	void playStateChanged(mediatap::AiClipMixer::PlayState state);
	void returnedToLive();
	void returnFailed(const QString &reason);

private slots:
	void handleMediaEnded(uint64_t sessionId,
			      std::shared_ptr<obs_weak_source_t> emittedWeak);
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
	static float dbToMul(double db);
	static double mulToDb(float mul);
	static bool isNoneLabel(const QString &name);
	static bool isKeepTransitionLabel(const QString &name);
	static bool isAutoFadeTransitionLabel(const QString &name);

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
	void releaseInternalDecks();
	void syncOverlayOnDeckScenes();
	void clearOverlayFromDeckScenes();

	QString resolveReadPresetPath() const;
	bool writeJsonToFile(const QString &filePath, const QByteArray &jsonBytes) const;
	bool updateClipSourceSettings(obs_source_t *clip, const std::string &file_path,
				      QByteArray &outNormalizedUtf8) const;

	void applyTemporaryTransition(const QString &transitionName, int overrideDurationMs);
	void handleActiveClipEnded();
	void beginReturnToLive(bool forceUnmuteIfIdle);
	void completeReturnToLive();
	void onReturnFallbackTimeout();
	bool isCurrentSceneReturnScene() const;

	void connectMediaEnded(obs_source_t *clipSource);
	void disconnectMediaEnded();
	void startVolumeFade(const QString &sourceName, float startMul, float targetMul,
			     int durationMs, FadeMode mode);
	void restoreAudioImmediate(bool forceUnmuteIfIdle);
	bool switchToScene(const QString &sceneName);
	bool switchToSceneSource(obs_source_t *sceneSource);
	void setPlayState(PlayState newState);

	AiClipConfig m_config;
	PeekNextClipCallback m_peekNextClipCallback;
	CommitNextClipCallback m_commitNextClipCallback;

	// Plugin-owned private A/B playout decks (never added to user Scene Collection)
	obs_scene_t *m_deckScene[2] = {nullptr, nullptr};
	obs_source_t *m_deckSource[2] = {nullptr, nullptr};
	obs_sceneitem_t *m_deckItem[2] = {nullptr, nullptr};
	obs_sceneitem_t *m_overlayItem[2] = {nullptr, nullptr};
	QString m_attachedOverlayName;

	PlayState m_playState = PlayState::IDLE;
	std::atomic<uint64_t> play_session_id_{0};
	std::chrono::steady_clock::time_point last_switch_time_{};

	bool m_shuttingDown = false;
	bool m_activeIsB = false;
	bool m_returnAfterCurrent = false;

	bool next_preloaded_ = false;
	std::string preloaded_file_path_;
	QString preloaded_item_id_;

	bool m_pendingClipEnd = false;
	uint64_t m_pendingClipEndSession = 0;
	int m_returnRetryCount = 0;

	obs_weak_source_t *m_connectedClipWeak = nullptr;
	obs_weak_source_t *m_savedTransitionWeak = nullptr;
	int m_savedTransitionDurationMs = -1;
	bool m_restoreTransitionPending = false;

	QTimer *m_fadeTimer = nullptr;
	QTimer *m_playoutTimer = nullptr;
	QTimer *m_returnFallbackTimer = nullptr;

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
