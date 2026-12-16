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

#include "Agent/IssueReport/InputRecorder.hpp"
#include "Agent/IssueReport/RecordingFrames.hpp"
#include "Agent/IssueReport/ReportCapture.hpp"

class QAction;
class QComboBox;
class QLabel;
class QLineEdit;
class QMenu;
class QPlainTextEdit;
class QPushButton;
class QSlider;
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
// Report tab); follow the saved reports and retest them (the Saved Reports tab). Record (Shift+F6)
// records the controllers' input before the capture: its frames, drawn again one by one, come before
// the capture's pictures in the timeline, and pins can go on them. Ported from DolphinXR.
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
    // Record (its button, or the Record Issue hotkey outside a VR session): starts recording from a new
    // savestate while the game runs, or stops and captures the report with the recording (the window
    // shows itself, and draws the recording's frames).
    void ToggleRecording(void);
    // The Record Issue hotkey in a VR session: the first press starts recording (the headset says so),
    // the second saves the report with the recording at once (needs notes) and resumes; QuickReportDone
    // tells how it went.
    void ToggleQuickRecording(void);
    bool IsBusy(void) const;

  signals:
    void QuickReportDone(bool ok, QString message);

  protected:
    // Del in the Saved Reports list
    bool eventFilter(QObject* object, QEvent* event) override;

  private:
    // One picture of the timeline: a recording frame, or one of the capture's pictures.
    struct TimelineItem
    {
        // the capture's image, or -1: a recording frame
        int image = -1;
        // the recording frame (index in frames)
        size_t frame = 0;

        bool operator==(const TimelineItem& other) const
        {
            return image == other.image && frame == other.frame;
        }
    };

    void createWidgets(void);
    void startCapture(void);
    // capture (into the recording's folder when there is one); stop_recording: stops the recording first
    void runCapture(std::optional<IssueReport::RecordingSummary> recording, bool stop_recording);
    void startRecording(void);
    void stopRecordingAndCapture(void);
    void updateRecordingStatus(void);
    void onCaptureDone(std::shared_ptr<IssueReport::Capture> capture, std::string error);
    void setCapture(std::shared_ptr<IssueReport::Capture> capture, std::optional<IssueReport::Report> saved);
    bool hasUnsavedWork(void) const;
    // the capture's folder holds a recording
    bool hasRecording(void) const;
    // the recording's frames, then the capture's pictures; the picture list too. The picture shown stays.
    void rebuildTimeline(void);
    void showPosition(int position);
    // the slider, the step buttons, the picture list and the position's line, for the picture shown
    void updatePositionControls(void);
    void step(int delta);
    void onPictureChosen(int comboIndex);
    const TimelineItem* getShownItem(void) const;
    // whether a pin belongs on the picture shown
    bool isPinShown(const IssueReport::Pin& pin) const;
    QString describePosition(void) const;
    // the recording's frames, drawn again on a thread of their own (the game replays the recording)
    void startRenderingFrames(void);
    void stopRenderingFrames(void);
    void onFrameRendered(uint64_t generation, IssueReport::RecordedFrame frame);
    void onFramesProgress(uint64_t generation, double seconds, double total);
    void onFramesDone(uint64_t generation, std::optional<IssueReport::FramesSummary> summary, std::string error);
    void updateFramesControls(void);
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
    // the selected report's recording, from its start savestate (booting its game when another or none
    // runs); Stop Playback while it plays
    void playReportRecording(void);
    void playRecordingFrom(const IssueReport::Report& report);
    // starts the report's game from the ROM browser (after asking when another one runs), then loads its
    // savestate or plays its recording once it runs; false when it cannot
    bool bootReportGame(const IssueReport::Report& report, bool play);
    void updatePlaybackStatus(void);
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
    QPushButton* recordButton = nullptr;
    QTimer* recordTimer = nullptr;
    QComboBox* pictureList = nullptr;
    ReportImageView* view = nullptr;
    QPushButton* firstButton = nullptr;
    QPushButton* backButton = nullptr;
    QPushButton* previousButton = nullptr;
    QPushButton* nextButton = nullptr;
    QPushButton* forwardButton = nullptr;
    QPushButton* lastButton = nullptr;
    QSlider* slider = nullptr;
    QLabel* positionLabel = nullptr;
    QLabel* framesStatus = nullptr;
    // Draw Frames, or Stop while they are drawn
    QPushButton* framesButton = nullptr;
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
    QPushButton* playRecordingButton = nullptr;
    QTimer* playbackTimer = nullptr;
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
    // a stopped recording whose capture failed: the next capture takes it
    std::optional<IssueReport::RecordingSummary> unusedRecording;
    // the recording started here (not in the headset's quick mode): captured once it stops by itself
    bool captureWhenRecordingStops = false;

    // the recording's frames (recording/frames/), as they are drawn
    std::vector<IssueReport::RecordedFrame> frames;
    std::optional<IssueReport::FramesSummary> framesSummary;
    std::vector<TimelineItem> timeline;
    int position = -1;
    // the recording frame shown last (the picture list's "Recording" entry goes back to it)
    std::optional<TimelineItem> lastRecordingItem;
    bool updatingPosition = false;
    bool rebuildPending = false;
    std::thread framesThread;
    std::atomic<bool> stopFrames{false};
    bool renderingFrames = false;
    // the callbacks of an earlier drawing (stopped) are dropped
    uint64_t framesGeneration = 0;
    // set once the capture is saved (or opened from Saved Reports): later saves rewrite it
    std::optional<IssueReport::Report> saved;
    bool updatingPins = false;

    // a report whose game is booting, to load its savestate (or play its recording) once it runs
    std::optional<IssueReport::Report> pendingLoad;
    bool pendingPlay = false;
    // the recording the window plays (Play Recording): its title for the status line
    QString playbackTitle;
    int bootWaits = 0;
    // timer ticks the booted game has run
    int bootRunning = 0;

    std::thread thread;
    std::atomic<bool> busy{false};
};
} // namespace Dialog
} // namespace UserInterface

#endif // ISSUEREPORTWINDOW_HPP
