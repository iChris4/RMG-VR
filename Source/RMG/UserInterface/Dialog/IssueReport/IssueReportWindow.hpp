/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *  Issue reports ported from DolphinXR (Copyright 2026 Dolphin Emulator Project, GPL-2.0-or-later)
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef ISSUEREPORTWINDOW_HPP
#define ISSUEREPORTWINDOW_HPP

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include <QWidget>

#include "Agent/IssueReport/ReportCapture.hpp"

class QAction;
class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTimer;

namespace UserInterface
{
namespace Dialog
{
class ReportImageView;

// System > Issue Report and the F6 hotkey: capture the frame where something looks wrong, pin the spot
// on the picture, describe it, and save it with a savestate, the pinned draws and the settings (the
// Report tab); follow the saved reports and retest them (the Saved Reports tab). Ported from DolphinXR.
class IssueReportWindow : public QWidget
{
    Q_OBJECT

  public:
    struct Actions
    {
        // the ROM browser's file with this MD5, or empty
        std::function<std::string(const std::string& md5)> findRom;
        // starts a ROM as the ROM browser does
        std::function<void(const std::string& path)> boot;
    };

    IssueReportWindow(Actions actions, QWidget* parent);
    ~IssueReportWindow(void);

    // Shows the window and captures the frame shown (on a thread of its own) when a game runs.
    void OpenAndCapture(void);
    // The hotkey in a VR session: saves a report at once (needs notes) and resumes; QuickReportDone
    // tells how it went.
    void StartQuickReport(void);
    bool IsBusy(void) const;

  signals:
    void QuickReportDone(bool ok, QString message);

  protected:
    // Del in the Saved Reports list
    bool eventFilter(QObject* object, QEvent* event) override;

  private:
    void createWidgets(void);
    void startCapture(void);
    void onCaptureDone(std::shared_ptr<IssueReport::Capture> capture, std::string error);
    void setCapture(std::shared_ptr<IssueReport::Capture> capture, std::optional<IssueReport::Report> saved);
    bool hasUnsavedWork(void) const;
    void showImage(int index);
    void addPin(QPointF point, std::optional<QPointF> boxEnd);
    void removePin(int number);
    void selectPin(int number);
    void updatePins(void);
    void updateHighlight(void);
    void updateButtons(void);
    void save(bool resume);
    void discard(void);
    void openPath(const std::string& path);

    void refreshReports(void);
    void fillReportTable(void);
    const IssueReport::Report* getSelectedReport(void) const;
    void showReportDetails(void);
    void addNotes(void);
    void loadReportState(void);
    void onLoadDone(bool ok, std::string text);
    void waitForBoot(void);
    void setSelectedStatus(IssueReport::Status status, const std::string& note);
    // moves the selected report's folder to the trash, after asking (right click or Del in the list)
    void deleteSelectedReport(void);
    void joinThread(void);
    // runs `work` on the worker thread
    void runWorker(std::function<void()> work);

    Actions actions;

    QTabWidget* tabs = nullptr;
    QLabel* statusLabel = nullptr;
    QPushButton* captureButton = nullptr;
    QComboBox* pictureList = nullptr;
    ReportImageView* view = nullptr;
    QLineEdit* titleEdit = nullptr;
    QLineEdit* whereEdit = nullptr;
    QPlainTextEdit* whatWrongEdit = nullptr;
    QPlainTextEdit* expectedEdit = nullptr;
    QTableWidget* pinTable = nullptr;
    QPushButton* saveButton = nullptr;
    QPushButton* saveResumeButton = nullptr;
    QPushButton* discardButton = nullptr;
    QPushButton* openFolderButton = nullptr;

    QComboBox* reportFilter = nullptr;
    QTableWidget* reportTable = nullptr;
    QPlainTextEdit* reportDetails = nullptr;
    QLabel* listStatus = nullptr;
    QPushButton* addNotesButton = nullptr;
    QPushButton* loadStateButton = nullptr;
    QPushButton* fixedButton = nullptr;
    QPushButton* stillThereButton = nullptr;
    QPushButton* openReportButton = nullptr;
    QPushButton* openReportFolderButton = nullptr;
    QAction* deleteReportAction = nullptr;
    // the list's right click menu
    QMenu* reportMenu = nullptr;
    QTimer* bootTimer = nullptr;

    std::vector<IssueReport::Report> reports;
    std::string selectedFolder;
    std::vector<size_t> shownReports;

    std::shared_ptr<IssueReport::Capture> capture;
    std::vector<IssueReport::Pin> pins;
    int selectedPin = 0;
    int shownImage = 0;
    // set once the capture is saved (or opened from Saved Reports): later saves rewrite it
    std::optional<IssueReport::Report> saved;
    bool updatingPins = false;

    // a report whose game is booting, to load its savestate once it runs
    std::optional<IssueReport::Report> pendingLoad;
    int bootWaits = 0;
    // timer ticks the booted game has run
    int bootRunning = 0;

    std::thread thread;
    std::atomic<bool> busy{false};
};
} // namespace Dialog
} // namespace UserInterface

#endif // ISSUEREPORTWINDOW_HPP
