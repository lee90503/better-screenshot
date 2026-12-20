#pragma once

#include "settings.hpp"

#include <QDialog>

class QCheckBox;
class QComboBox;
class QLineEdit;
class QPlainTextEdit;
class QPushButton;
class QSpinBox;

namespace BetterScreenshot {

class SettingsDialog : public QDialog {
	Q_OBJECT

public:
	SettingsDialog(const Settings &settings, QWidget *parent = nullptr);
	Settings result() const;

protected:
	void accept() override;

private:
	void updateEnabledState();
	Settings collect() const;

	QComboBox *formatCombo = nullptr;
	QSpinBox *qualitySpin = nullptr;

	QCheckBox *saveLocalCheck = nullptr;
	QCheckBox *useRecordingFolderCheck = nullptr;
	QLineEdit *pathEdit = nullptr;
	QPushButton *browseButton = nullptr;
	QLineEdit *prefixEdit = nullptr;

	QCheckBox *autoSubfolderCheck = nullptr;
	QLineEdit *gameFallbackEdit = nullptr;
	QLineEdit *gameExclusionsEdit = nullptr;

	QCheckBox *clipboardCheck = nullptr;

	QLineEdit *webhookEdit = nullptr;
	QCheckBox *webhookFormatCheck = nullptr;
	QComboBox *webhookFormatCombo = nullptr;
	QPlainTextEdit *messageEdit = nullptr;
};

} // namespace BetterScreenshot
