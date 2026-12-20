#pragma once

#include <obs-data.h>
#include <QString>

namespace BetterScreenshot {

struct Settings {
	QString format = QStringLiteral("png");
	int quality = 95;

	bool saveLocal = true;
	bool useRecordingFolder = false;
	QString savePath;
	QString filenamePrefix = QStringLiteral("Screenshot");

	bool autoSubfolder = true;
	QString gameFallback = QStringLiteral("Desktop");
	QString gameExclusions = QStringLiteral("explorer.exe, chrome.exe, msedge.exe, firefox.exe, Discord.exe");

	bool copyToClipboard = false;

	QString webhookUrl;
	QString webhookMessage;
	bool webhookUseCustomFormat = false;
	QString webhookFormat = QStringLiteral("jpg");

	void sanitize();

	bool wantsWebhook() const { return !webhookUrl.trimmed().isEmpty(); }
	bool hasAnyOutput() const { return saveLocal || copyToClipboard || wantsWebhook(); }
	QString effectiveWebhookFormat() const;

	static QString defaultSavePath();
	static QString normalizeFormat(const QString &format);
	static bool isLossy(const QString &format);
};

class SettingsStore {
public:
	static bool load(Settings &settings);
	static bool save(const Settings &settings);
	static bool importLegacy(obs_data_t *sceneCollectionData, Settings &settings);
	static void fromData(obs_data_t *data, Settings &settings);
	static void toData(const Settings &settings, obs_data_t *data);
};

} // namespace BetterScreenshot
