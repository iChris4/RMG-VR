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
#include "IssueReportWindow.hpp"
#include "ReportImageView.hpp"

#include <RMG-Core/Emulation.hpp>
#include <RMG-Core/RomSettings.hpp>
#include <RMG-Core/Settings.hpp>
#include <RMG-Core/Version.hpp>

#include <QAction>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSlider>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <utility>

using namespace UserInterface::Dialog;

namespace
{
QString ToQString(const std::string& text)
{
    return QString::fromUtf8(text.data(), static_cast<int>(text.size()));
}

std::string ToStd(const QString& text)
{
    return text.toUtf8().toStdString();
}

QImage ToQImage(const IssueReport::Image& image)
{
    return QImage(image.rgb.data(), static_cast<int>(image.width), static_cast<int>(image.height),
                  static_cast<int>(image.width) * 3, QImage::Format_RGB888)
        .copy();
}

enum PinColumn
{
    PIN_NUMBER,
    PIN_DRAW,
    PIN_NOTE,
    PIN_COLUMNS,
};

enum ReportColumn
{
    REPORT_MADE,
    REPORT_STATUS,
    REPORT_GAME,
    REPORT_WHERE,
    REPORT_TITLE,
    REPORT_BUILD,
    REPORT_COLUMNS,
};

// the filter's entries: every report, the ones that need notes, or one status
constexpr int FILTER_ALL = -1;
constexpr int FILTER_NEEDS_NOTES = -2;

// a game runs or is paused (RMG-Core's "running" excludes paused)
bool IsGameLoaded(void)
{
    return CoreIsEmulationRunning() || CoreIsEmulationPaused();
}

// the loaded game's MD5, or empty
std::string RunningMd5(void)
{
    CoreRomSettings settings;
    if (!IsGameLoaded() || !CoreGetCurrentRomSettings(settings))
    {
        return {};
    }
    return settings.MD5;
}

// the Record Issue hotkey, as set in Settings > Hotkeys
QString RecordKeyText(void)
{
    const QString key = QString::fromStdString(CoreSettingsGetStringValue(SettingsID::KeyBinding_RecordIssue));
    return key.isEmpty() ? QObject::tr("the Record Issue hotkey") : key;
}

QString StatusText(const IssueReport::Report& report)
{
    QString text = QString::fromUtf8(IssueReport::GetStatusName(report.status));
    if (report.needs_notes)
    {
        text += QObject::tr(", needs notes");
    }
    return text;
}
} // namespace

IssueReportWindow::IssueReportWindow(Actions actions, QWidget* parent) : QWidget(parent), actions(std::move(actions))
{
    this->setWindowTitle(tr("Issue Report"));
    this->setWindowFlags(Qt::Window);
    this->createWidgets();
    IssueReport::CleanPendingFolders();
    this->refreshReports();
    this->updateButtons();
    this->resize(1280, 760);
    this->recordTimer->start();
}

IssueReportWindow::~IssueReportWindow(void)
{
    // a drawing of frames stops (the frames so far stay)
    this->stopFrames.store(true);
    if (this->framesThread.joinable())
    {
        this->framesThread.join();
    }
    this->joinThread();
    if (!this->playbackTitle.isEmpty())
    {
        IssueReport::StopPlayback();
    }
    if (this->capture && !this->saved)
    {
        IssueReport::DiscardCapture(*this->capture);
    }
}

void IssueReportWindow::createWidgets(void)
{
    this->tabs = new QTabWidget(this);

    // ---- the Report tab
    QWidget* reportTab = new QWidget(this->tabs);
    QVBoxLayout* reportLayout = new QVBoxLayout(reportTab);

    QHBoxLayout* topRow = new QHBoxLayout();
    this->captureButton = new QPushButton(tr("New Capture"), reportTab);
    this->captureButton->setToolTip(tr("Pauses the game and captures the frame shown: a savestate, the picture (each "
                                       "eye in VR), the picture's draws and which one is on top where, the settings "
                                       "and the log."));
    this->recordButton = new QPushButton(tr("Record"), reportTab);
    this->recordButton->setToolTip(
        tr("Records the controllers from a new savestate while you play (up to %1 s): play to where the issue shows, "
           "then Stop Recording (or %2 again). The report keeps the recording: its frames come before the report's "
           "picture, one by one, and you can pin them.")
            .arg(IssueReport::MAX_RECORDING_SECONDS)
            .arg(RecordKeyText()));
    this->statusLabel = new QLabel(tr("Start a game, then press New Capture (or F6) where something looks wrong, or "
                                      "Record (%1) a moment before it shows.")
                                       .arg(RecordKeyText()),
                                   reportTab);
    this->statusLabel->setWordWrap(true);
    this->statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    topRow->addWidget(this->captureButton);
    topRow->addWidget(this->recordButton);
    topRow->addWidget(this->statusLabel, 1);
    reportLayout->addLayout(topRow);

    QSplitter* splitter = new QSplitter(Qt::Horizontal, reportTab);
    QWidget* pictureSide = new QWidget(splitter);
    QVBoxLayout* pictureLayout = new QVBoxLayout(pictureSide);
    pictureLayout->setContentsMargins(0, 0, 0, 0);
    QHBoxLayout* pictureRow = new QHBoxLayout();
    pictureRow->addWidget(new QLabel(tr("Picture:"), pictureSide));
    this->pictureList = new QComboBox(pictureSide);
    pictureRow->addWidget(this->pictureList, 1);
    pictureLayout->addLayout(pictureRow);
    this->view = new ReportImageView(pictureSide);
    this->view->SetPlaceholder(tr("No capture yet."));
    pictureLayout->addWidget(this->view, 1);

    // the timeline: the recording's frames, then the report's pictures
    QHBoxLayout* navigationRow = new QHBoxLayout();
    const auto makeStepButton = [pictureSide](const QString& text, const QString& tip) {
        QPushButton* button = new QPushButton(text, pictureSide);
        button->setToolTip(tip);
        // the picture keeps the keyboard (Left, Right...)
        button->setFocusPolicy(Qt::NoFocus);
        button->setMaximumWidth(button->fontMetrics().horizontalAdvance(QStringLiteral(">>|")) + 24);
        return button;
    };
    this->firstButton = makeStepButton(QStringLiteral("|<"), tr("The first picture (Home)"));
    this->backButton = makeStepButton(QStringLiteral("<<"), tr("10 pictures back (Page Up)"));
    this->previousButton = makeStepButton(QStringLiteral("<"), tr("The previous picture (Left)"));
    this->slider = new QSlider(Qt::Horizontal, pictureSide);
    this->slider->setPageStep(10);
    this->slider->setFocusPolicy(Qt::NoFocus);
    this->nextButton = makeStepButton(QStringLiteral(">"), tr("The next picture (Right)"));
    this->forwardButton = makeStepButton(QStringLiteral(">>"), tr("10 pictures forward (Page Down)"));
    this->lastButton = makeStepButton(QStringLiteral(">|"), tr("The last picture (End)"));
    navigationRow->addWidget(this->firstButton);
    navigationRow->addWidget(this->backButton);
    navigationRow->addWidget(this->previousButton);
    navigationRow->addWidget(this->slider, 1);
    navigationRow->addWidget(this->nextButton);
    navigationRow->addWidget(this->forwardButton);
    navigationRow->addWidget(this->lastButton);
    pictureLayout->addLayout(navigationRow);
    QHBoxLayout* positionRow = new QHBoxLayout();
    this->positionLabel = new QLabel(pictureSide);
    this->framesStatus = new QLabel(pictureSide);
    this->framesStatus->setWordWrap(true);
    this->framesStatus->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    this->framesButton = new QPushButton(tr("Draw Frames"), pictureSide);
    positionRow->addWidget(this->positionLabel, 1);
    positionRow->addWidget(this->framesStatus, 2);
    positionRow->addWidget(this->framesButton);
    pictureLayout->addLayout(positionRow);

    QLabel* hint = new QLabel(tr("Click to pin a point, drag to pin a box. Click a pin to see its draw tinted, right "
                                 "click to remove it. Left and Right step through the pictures (a recording's frames, "
                                 "then each eye's), Page Up and Page Down 10 at a time, Home and End to the ends."),
                              pictureSide);
    hint->setWordWrap(true);
    pictureLayout->addWidget(hint);

    QWidget* notesSide = new QWidget(splitter);
    QVBoxLayout* notesLayout = new QVBoxLayout(notesSide);
    notesLayout->setContentsMargins(0, 0, 0, 0);
    QFormLayout* form = new QFormLayout();
    this->titleEdit = new QLineEdit(notesSide);
    this->titleEdit->setPlaceholderText(tr("A short title (the folder's name)"));
    this->whereEdit = new QLineEdit(notesSide);
    this->whereEdit->setPlaceholderText(tr("Level, area, menu..."));
    this->whatWrongEdit = new QPlainTextEdit(notesSide);
    this->whatWrongEdit->setPlaceholderText(tr("What is wrong, and when (moving, turning your head, in a menu...)"));
    this->expectedEdit = new QPlainTextEdit(notesSide);
    this->expectedEdit->setPlaceholderText(tr("What it should look like"));
    form->addRow(tr("Title:"), this->titleEdit);
    form->addRow(tr("Where:"), this->whereEdit);
    form->addRow(tr("What is wrong:"), this->whatWrongEdit);
    form->addRow(tr("What I expected:"), this->expectedEdit);
    notesLayout->addLayout(form);
    notesLayout->addWidget(new QLabel(tr("Pins (double-click a note to edit it):"), notesSide));
    this->pinTable = new QTableWidget(0, PIN_COLUMNS, notesSide);
    this->pinTable->setHorizontalHeaderLabels({tr("#"), tr("Draw"), tr("Note")});
    this->pinTable->verticalHeader()->setVisible(false);
    this->pinTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    this->pinTable->setSelectionMode(QAbstractItemView::SingleSelection);
    this->pinTable->horizontalHeader()->setSectionResizeMode(PIN_NUMBER, QHeaderView::ResizeToContents);
    this->pinTable->horizontalHeader()->setSectionResizeMode(PIN_DRAW, QHeaderView::ResizeToContents);
    this->pinTable->horizontalHeader()->setSectionResizeMode(PIN_NOTE, QHeaderView::Stretch);
    notesLayout->addWidget(this->pinTable, 1);
    QHBoxLayout* saveRow = new QHBoxLayout();
    this->saveButton = new QPushButton(tr("Save"), notesSide);
    this->saveResumeButton = new QPushButton(tr("Save and Resume"), notesSide);
    this->discardButton = new QPushButton(tr("Discard"), notesSide);
    this->openFolderButton = new QPushButton(tr("Open Folder"), notesSide);
    saveRow->addWidget(this->saveButton);
    saveRow->addWidget(this->saveResumeButton);
    saveRow->addWidget(this->discardButton);
    saveRow->addStretch(1);
    saveRow->addWidget(this->openFolderButton);
    notesLayout->addLayout(saveRow);
    splitter->addWidget(pictureSide);
    splitter->addWidget(notesSide);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    reportLayout->addWidget(splitter, 1);
    this->tabs->addTab(reportTab, tr("Report"));

    // ---- the Saved Reports tab
    QWidget* listTab = new QWidget(this->tabs);
    QVBoxLayout* listLayout = new QVBoxLayout(listTab);
    QHBoxLayout* filterRow = new QHBoxLayout();
    filterRow->addWidget(new QLabel(tr("Show:"), listTab));
    this->reportFilter = new QComboBox(listTab);
    filterRow->addWidget(this->reportFilter);
    filterRow->addStretch(1);
    QPushButton* refresh = new QPushButton(tr("Refresh"), listTab);
    refresh->setToolTip(tr("Reads the reports again (the agent changes their status as it fixes them)."));
    filterRow->addWidget(refresh);
    listLayout->addLayout(filterRow);

    QSplitter* listSplitter = new QSplitter(Qt::Vertical, listTab);
    this->reportTable = new QTableWidget(0, REPORT_COLUMNS, listSplitter);
    this->reportTable->setHorizontalHeaderLabels({tr("Made"), tr("Status"), tr("Game"), tr("Where"), tr("Title"),
                                                  tr("Build")});
    this->reportTable->verticalHeader()->setVisible(false);
    this->reportTable->setSelectionBehavior(QAbstractItemView::SelectRows);
    this->reportTable->setSelectionMode(QAbstractItemView::SingleSelection);
    this->reportTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    this->reportTable->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    this->reportTable->horizontalHeader()->setSectionResizeMode(REPORT_TITLE, QHeaderView::Stretch);
    this->reportTable->setContextMenuPolicy(Qt::CustomContextMenu);
    // the list's right click menu; Del in the list goes through eventFilter (the shortcut is the menu's hint)
    this->deleteReportAction = new QAction(tr("Delete Report..."), this->reportTable);
    this->deleteReportAction->setShortcut(QKeySequence::Delete);
    this->deleteReportAction->setShortcutContext(Qt::WidgetShortcut);
    this->reportMenu = new QMenu(this->reportTable);
    this->reportMenu->addAction(this->deleteReportAction);
    this->reportTable->installEventFilter(this);
    this->reportDetails = new QPlainTextEdit(listSplitter);
    this->reportDetails->setReadOnly(true);
    this->reportDetails->setPlaceholderText(tr("Select a report: what is wrong, its history, how to retest it."));
    listSplitter->addWidget(this->reportTable);
    listSplitter->addWidget(this->reportDetails);
    listSplitter->setStretchFactor(0, 3);
    listSplitter->setStretchFactor(1, 2);
    listLayout->addWidget(listSplitter, 1);
    this->listStatus = new QLabel(listTab);
    this->listStatus->setWordWrap(true);
    listLayout->addWidget(this->listStatus);

    QHBoxLayout* listButtons = new QHBoxLayout();
    this->addNotesButton = new QPushButton(tr("Add Notes and Pins"), listTab);
    this->addNotesButton->setToolTip(tr("Opens the report in the Report tab: describe it and pin the spot, then "
                                        "Save Changes (a report made with F6 in the headset has no notes yet)."));
    this->loadStateButton = new QPushButton(tr("Load State"), listTab);
    this->loadStateButton->setToolTip(tr("Loads the report's savestate and steps to its picture (paused). Starts the "
                                         "report's game from the ROM browser when another one, or none, runs."));
    this->playRecordingButton = new QPushButton(tr("Play Recording"), listTab);
    this->playRecordingButton->setToolTip(tr("Plays the report's recording from its start savestate, as it was played "
                                             "(the game pauses at its end). Starts the report's game from the ROM "
                                             "browser when another one, or none, runs."));
    this->fixedButton = new QPushButton(tr("Fixed"), listTab);
    this->fixedButton->setToolTip(tr("You tried the fix: the issue is gone (the status becomes confirmed)."));
    this->stillThereButton = new QPushButton(tr("Still There..."), listTab);
    this->stillThereButton->setToolTip(tr("You tried the fix: the issue is still there. Say what you saw."));
    this->openReportButton = new QPushButton(tr("Open report.md"), listTab);
    this->openReportFolderButton = new QPushButton(tr("Open Folder"), listTab);
    QPushButton* openAll = new QPushButton(tr("Open Reports Folder"), listTab);
    listButtons->addWidget(this->addNotesButton);
    listButtons->addWidget(this->loadStateButton);
    listButtons->addWidget(this->playRecordingButton);
    listButtons->addWidget(this->fixedButton);
    listButtons->addWidget(this->stillThereButton);
    listButtons->addStretch(1);
    listButtons->addWidget(this->openReportButton);
    listButtons->addWidget(this->openReportFolderButton);
    listButtons->addWidget(openAll);
    listLayout->addLayout(listButtons);
    this->tabs->addTab(listTab, tr("Saved Reports"));

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->addWidget(this->tabs);

    // names for style sheets and UI automation
    this->setObjectName(QStringLiteral("IssueReportWindow"));
    this->tabs->setObjectName(QStringLiteral("tabs"));
    this->captureButton->setObjectName(QStringLiteral("captureButton"));
    this->recordButton->setObjectName(QStringLiteral("recordButton"));
    this->firstButton->setObjectName(QStringLiteral("firstButton"));
    this->backButton->setObjectName(QStringLiteral("backButton"));
    this->previousButton->setObjectName(QStringLiteral("previousButton"));
    this->nextButton->setObjectName(QStringLiteral("nextButton"));
    this->forwardButton->setObjectName(QStringLiteral("forwardButton"));
    this->lastButton->setObjectName(QStringLiteral("lastButton"));
    this->slider->setObjectName(QStringLiteral("timelineSlider"));
    this->positionLabel->setObjectName(QStringLiteral("positionLabel"));
    this->framesStatus->setObjectName(QStringLiteral("framesStatus"));
    this->framesButton->setObjectName(QStringLiteral("framesButton"));
    this->statusLabel->setObjectName(QStringLiteral("statusLabel"));
    this->pictureList->setObjectName(QStringLiteral("pictureList"));
    this->view->setObjectName(QStringLiteral("imageView"));
    this->titleEdit->setObjectName(QStringLiteral("titleEdit"));
    this->whereEdit->setObjectName(QStringLiteral("whereEdit"));
    this->whatWrongEdit->setObjectName(QStringLiteral("whatWrongEdit"));
    this->expectedEdit->setObjectName(QStringLiteral("expectedEdit"));
    this->pinTable->setObjectName(QStringLiteral("pinTable"));
    this->saveButton->setObjectName(QStringLiteral("saveButton"));
    this->saveResumeButton->setObjectName(QStringLiteral("saveResumeButton"));
    this->discardButton->setObjectName(QStringLiteral("discardButton"));
    this->openFolderButton->setObjectName(QStringLiteral("openFolderButton"));
    this->reportFilter->setObjectName(QStringLiteral("reportFilter"));
    this->reportTable->setObjectName(QStringLiteral("reportTable"));
    this->reportDetails->setObjectName(QStringLiteral("reportDetails"));
    this->listStatus->setObjectName(QStringLiteral("listStatus"));
    this->addNotesButton->setObjectName(QStringLiteral("addNotesButton"));
    this->loadStateButton->setObjectName(QStringLiteral("loadStateButton"));
    this->playRecordingButton->setObjectName(QStringLiteral("playRecordingButton"));
    this->fixedButton->setObjectName(QStringLiteral("fixedButton"));
    this->stillThereButton->setObjectName(QStringLiteral("stillThereButton"));
    this->deleteReportAction->setObjectName(QStringLiteral("deleteReportAction"));

    this->bootTimer = new QTimer(this);
    this->bootTimer->setInterval(500);
    // the Record button's seconds; a recording that stopped by itself is captured
    this->recordTimer = new QTimer(this);
    this->recordTimer->setInterval(500);
    this->playbackTimer = new QTimer(this);
    this->playbackTimer->setInterval(250);

    // ---- connections
    connect(this->captureButton, &QPushButton::clicked, this, [this] { this->startCapture(); });
    connect(this->recordButton, &QPushButton::clicked, this, [this] { this->ToggleRecording(); });
    connect(this->recordTimer, &QTimer::timeout, this, [this] {
        this->updateRecordingStatus();
        this->updateFramesControls();
        // a recording started here that stopped by itself (its limit, a savestate loaded): its report, there
        const std::string stopped = IssueReport::GetRecordingInterruption();
        if (!stopped.empty() && this->captureWhenRecordingStops && !this->busy.load() && !this->renderingFrames)
        {
            this->ToggleRecording();
            if (this->busy.load())
            {
                this->statusLabel->setText(tr("The recording stopped by itself (%1): capturing the report there...")
                                               .arg(ToQString(stopped)));
            }
        }
    });
    connect(this->pictureList, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int index) { this->onPictureChosen(index); });
    connect(this->firstButton, &QPushButton::clicked, this, [this] { this->step(-ReportImageView::STEP_ALL); });
    connect(this->backButton, &QPushButton::clicked, this, [this] { this->step(-10); });
    connect(this->previousButton, &QPushButton::clicked, this, [this] { this->step(-1); });
    connect(this->nextButton, &QPushButton::clicked, this, [this] { this->step(1); });
    connect(this->forwardButton, &QPushButton::clicked, this, [this] { this->step(10); });
    connect(this->lastButton, &QPushButton::clicked, this, [this] { this->step(ReportImageView::STEP_ALL); });
    connect(this->slider, &QSlider::valueChanged, this, [this](int value) {
        if (!this->updatingPosition)
        {
            this->showPosition(value);
        }
    });
    connect(this->framesButton, &QPushButton::clicked, this, [this] {
        if (this->renderingFrames)
        {
            this->stopRenderingFrames();
        }
        else
        {
            this->startRenderingFrames();
        }
    });
    connect(this->view, &ReportImageView::PointPinned, this,
            [this](QPointF point) { this->addPin(point, std::nullopt); });
    connect(this->view, &ReportImageView::BoxPinned, this,
            [this](QPointF from, QPointF to) { this->addPin(from, to); });
    connect(this->view, &ReportImageView::PinSelected, this, [this](int number) { this->selectPin(number); });
    connect(this->view, &ReportImageView::PinRemoveRequested, this, [this](int number) { this->removePin(number); });
    connect(this->view, &ReportImageView::StepRequested, this, [this](int delta) { this->step(delta); });
    connect(this->pinTable, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if (this->updatingPins || item->column() != PIN_NOTE || item->row() >= static_cast<int>(this->pins.size()))
        {
            return;
        }
        this->pins[static_cast<size_t>(item->row())].note = ToStd(item->text());
    });
    connect(this->pinTable, &QTableWidget::itemSelectionChanged, this, [this] {
        if (this->updatingPins)
        {
            return;
        }
        const QList<QTableWidgetItem*> items = this->pinTable->selectedItems();
        if (items.isEmpty())
        {
            return;
        }
        const int row = items.front()->row();
        if (row >= 0 && row < static_cast<int>(this->pins.size()) &&
            static_cast<int>(this->pins[static_cast<size_t>(row)].number) != this->selectedPin)
        {
            this->selectPin(static_cast<int>(this->pins[static_cast<size_t>(row)].number));
        }
    });
    connect(this->saveButton, &QPushButton::clicked, this, [this] { this->save(false); });
    connect(this->saveResumeButton, &QPushButton::clicked, this, [this] { this->save(true); });
    connect(this->discardButton, &QPushButton::clicked, this, [this] { this->discard(); });
    connect(this->openFolderButton, &QPushButton::clicked, this, [this] {
        if (this->saved)
        {
            this->openPath(this->saved->folder);
        }
    });

    connect(refresh, &QPushButton::clicked, this, [this] { this->refreshReports(); });
    connect(this->reportFilter, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int) { this->fillReportTable(); });
    connect(this->reportTable, &QTableWidget::itemSelectionChanged, this, [this] {
        const IssueReport::Report* report = this->getSelectedReport();
        this->selectedFolder = report != nullptr ? report->folder : std::string();
        this->showReportDetails();
        this->updateButtons();
    });
    connect(this->reportTable, &QTableWidget::cellDoubleClicked, this, [this](int, int) { this->addNotes(); });
    connect(this->reportTable, &QWidget::customContextMenuRequested, this, [this](const QPoint& position) {
        const QModelIndex index = this->reportTable->indexAt(position);
        if (!index.isValid())
        {
            return;
        }
        this->reportTable->selectRow(index.row());
        this->reportMenu->popup(this->reportTable->viewport()->mapToGlobal(position));
    });
    connect(this->deleteReportAction, &QAction::triggered, this, [this] { this->deleteSelectedReport(); });
    connect(this->addNotesButton, &QPushButton::clicked, this, [this] { this->addNotes(); });
    connect(this->loadStateButton, &QPushButton::clicked, this, [this] { this->loadReportState(); });
    connect(this->playRecordingButton, &QPushButton::clicked, this, [this] { this->playReportRecording(); });
    connect(this->playbackTimer, &QTimer::timeout, this, [this] { this->updatePlaybackStatus(); });
    connect(this->fixedButton, &QPushButton::clicked, this,
            [this] { this->setSelectedStatus(IssueReport::Status::Confirmed, ""); });
    connect(this->stillThereButton, &QPushButton::clicked, this, [this] {
        const IssueReport::Report* report = this->getSelectedReport();
        if (report == nullptr)
        {
            return;
        }
        bool ok = false;
        const QString note = QInputDialog::getMultiLineText(
            this, tr("Still There"),
            tr("\"%1\": what did you see? (Optional; the agent reads it.)").arg(ToQString(report->title)), QString(),
            &ok);
        if (ok)
        {
            this->setSelectedStatus(IssueReport::Status::StillThere, ToStd(note.trimmed()));
        }
    });
    connect(this->openReportButton, &QPushButton::clicked, this, [this] {
        if (const IssueReport::Report* report = this->getSelectedReport())
        {
            this->openPath(report->folder + "/report.md");
        }
    });
    connect(this->openReportFolderButton, &QPushButton::clicked, this, [this] {
        if (const IssueReport::Report* report = this->getSelectedReport())
        {
            this->openPath(report->folder);
        }
    });
    connect(openAll, &QPushButton::clicked, this, [this] {
        const std::string directory = IssueReport::GetReportsDirectory();
        IssueReport::WriteIndex(nullptr);
        this->openPath(directory);
    });
    connect(this->bootTimer, &QTimer::timeout, this, [this] { this->waitForBoot(); });
}

bool IssueReportWindow::eventFilter(QObject* object, QEvent* event)
{
    if (object == this->reportTable && event->type() == QEvent::KeyPress &&
        static_cast<QKeyEvent*>(event)->matches(QKeySequence::Delete))
    {
        if (this->deleteReportAction->isEnabled())
        {
            this->deleteSelectedReport();
        }
        return true;
    }
    return QWidget::eventFilter(object, event);
}

bool IssueReportWindow::IsBusy(void) const
{
    return this->busy.load();
}

void IssueReportWindow::OpenAndCapture(void)
{
    this->show();
    this->raise();
    this->activateWindow();
    if (IsGameLoaded() && !this->busy.load())
    {
        this->startCapture();
    }
    else if (!this->capture)
    {
        this->tabs->setCurrentIndex(1);
    }
}

void IssueReportWindow::StartQuickReport(void)
{
    if (this->busy.load() || this->renderingFrames)
    {
        emit this->QuickReportDone(false, tr("An issue report is already being made."));
        return;
    }
    this->busy.store(true);
    this->updateButtons();
    this->runWorker([this] {
        std::string message;
        std::string error;
        const bool ok = IssueReport::QuickReport(&message, &error);
        QMetaObject::invokeMethod(
            this,
            [this, ok, message, error] {
                this->busy.store(false);
                this->refreshReports();
                this->updateButtons();
                emit this->QuickReportDone(ok, ToQString(ok ? message : "Issue report failed: " + error));
            },
            Qt::QueuedConnection);
    });
}

void IssueReportWindow::ToggleRecording(void)
{
    if (IssueReport::IsRecording())
    {
        this->show();
        this->raise();
        this->activateWindow();
        this->stopRecordingAndCapture();
    }
    else
    {
        // the game keeps the keyboard: the window shows once the recording stops
        this->startRecording();
    }
}

void IssueReportWindow::ToggleQuickRecording(void)
{
    if (this->busy.load() || this->renderingFrames)
    {
        emit this->QuickReportDone(false, tr("An issue report is busy: try again in a moment."));
        return;
    }
    const bool stop = IssueReport::IsRecording();
    // saved by the second press, not by this window
    this->captureWhenRecordingStops = false;
    this->busy.store(true);
    this->updateButtons();
    const QString key = RecordKeyText();
    this->runWorker([this, stop, key] {
        std::string message;
        std::string error;
        bool ok = false;
        if (stop)
        {
            std::optional<IssueReport::RecordingSummary> recording = IssueReport::StopRecording(&error);
            if (recording)
            {
                ok = IssueReport::QuickReport(&message, &error, std::move(recording));
                message += " (its recording's frames are drawn when you open it: Saved Reports > Add Notes and Pins)";
            }
            else
            {
                // the report anyway, without its recording
                const std::string why = error;
                error.clear();
                ok = IssueReport::QuickReport(&message, &error);
                message += " (without its recording: " + why + ")";
            }
        }
        else
        {
            ok = IssueReport::StartRecording(true, &error);
        }
        QMetaObject::invokeMethod(
            this,
            [this, ok, stop, key, message, error] {
                this->busy.store(false);
                this->refreshReports();
                this->updateRecordingStatus();
                this->updateButtons();
                QString text;
                if (stop)
                {
                    text = ToQString(ok ? message : "Issue report failed: " + error);
                }
                else
                {
                    text = ok ? tr("Recording an issue (up to %1 s): %2 again saves it.")
                                    .arg(IssueReport::MAX_RECORDING_SECONDS)
                                    .arg(key)
                              : tr("Issue recording failed: %1").arg(ToQString(error));
                }
                emit this->QuickReportDone(ok, text);
            },
            Qt::QueuedConnection);
    });
}

void IssueReportWindow::startRecording(void)
{
    if (this->busy.load() || this->renderingFrames)
    {
        emit this->QuickReportDone(false, tr("An issue report is busy: try again in a moment."));
        return;
    }
    if (!IsGameLoaded())
    {
        this->statusLabel->setText(tr("No game is running: start one, then Record."));
        emit this->QuickReportDone(false, tr("Issue recording: no game is running."));
        return;
    }
    this->busy.store(true);
    this->statusLabel->setText(tr("Starting to record: pausing and saving the recording's savestate..."));
    this->updateButtons();
    this->runWorker([this] {
        std::string error;
        const bool ok = IssueReport::StartRecording(true, &error);
        QMetaObject::invokeMethod(
            this,
            [this, ok, error] {
                this->busy.store(false);
                this->captureWhenRecordingStops = ok;
                const QString text =
                    ok ? tr("Recording (up to %1 s): play to where the issue shows, then Stop Recording (or %2). The "
                            "report is captured there.")
                             .arg(IssueReport::MAX_RECORDING_SECONDS)
                             .arg(RecordKeyText())
                       : tr("Issue recording failed: %1").arg(ToQString(error));
                this->statusLabel->setText(text);
                this->updateRecordingStatus();
                this->updateButtons();
                emit this->QuickReportDone(ok, ok ? tr("Recording an issue (up to %1 s): %2 again stops it.")
                                                        .arg(IssueReport::MAX_RECORDING_SECONDS)
                                                        .arg(RecordKeyText())
                                                  : text);
            },
            Qt::QueuedConnection);
    });
}

void IssueReportWindow::stopRecordingAndCapture(void)
{
    if (this->busy.load() || this->renderingFrames || !IssueReport::IsRecording())
    {
        return;
    }
    // asked once: the timer does not capture it again meanwhile
    this->captureWhenRecordingStops = false;
    if (this->hasUnsavedWork() &&
        QMessageBox::question(this, tr("Issue Report"),
                              tr("The current report is not saved. Discard it and capture the recording's report?")) !=
            QMessageBox::Yes)
    {
        this->statusLabel->setText(tr("The recording goes on (up to %1 s): save or discard the current report, then "
                                      "Stop Recording.")
                                       .arg(IssueReport::MAX_RECORDING_SECONDS));
        return;
    }
    this->runCapture(std::nullopt, true);
}

void IssueReportWindow::updateRecordingStatus(void)
{
    const bool recording = IssueReport::IsRecording();
    if (recording)
    {
        this->recordButton->setText(
            tr("Stop Recording (%1 s)").arg(QString::number(IssueReport::GetRecordingSeconds(), 'f', 0)));
    }
    else
    {
        this->recordButton->setText(tr("Record"));
        this->captureWhenRecordingStops = false;
    }
    this->recordButton->setEnabled(!this->busy.load() && !this->renderingFrames && (recording || IsGameLoaded()));
}

void IssueReportWindow::joinThread(void)
{
    if (this->thread.joinable())
    {
        this->thread.join();
    }
}

void IssueReportWindow::runWorker(std::function<void()> work)
{
    this->joinThread();
    this->thread = std::thread(std::move(work));
}

void IssueReportWindow::startCapture(void)
{
    if (this->busy.load() || this->renderingFrames)
    {
        return;
    }
    // New Capture while recording: the recording's report
    if (IssueReport::IsRecording())
    {
        this->stopRecordingAndCapture();
        return;
    }
    if (!IsGameLoaded())
    {
        this->statusLabel->setText(tr("No game is running: start one, then press New Capture."));
        return;
    }
    if (this->hasUnsavedWork() &&
        QMessageBox::question(this, tr("Issue Report"),
                              tr("The current report is not saved. Discard it and capture a new one?")) !=
            QMessageBox::Yes)
    {
        return;
    }
    this->runCapture(std::exchange(this->unusedRecording, std::nullopt), false);
}

void IssueReportWindow::runCapture(std::optional<IssueReport::RecordingSummary> recording, bool stop_recording)
{
    if (this->capture && !this->saved)
    {
        IssueReport::DiscardCapture(*this->capture);
    }
    this->setCapture(nullptr, std::nullopt);
    this->tabs->setCurrentIndex(0);
    this->busy.store(true);
    this->statusLabel->setText((stop_recording ? tr("Stopping the recording. ") : QString()) +
                               tr("Capturing: pausing, saving a savestate, stepping to a picture GLideN64 maps draw "
                                  "by draw, reading the settings..."));
    this->updateButtons();
    this->runWorker([this, recording, stop_recording]() mutable {
        std::string error;
        std::string recordingError;
        if (stop_recording)
        {
            recording = IssueReport::StopRecording(&recordingError);
        }
        IssueReport::CaptureOptions options;
        options.recording = recording;
        std::shared_ptr<IssueReport::Capture> result = IssueReport::CaptureReport(options, &error);
        if (result && !recordingError.empty())
        {
            result->warnings.push_back("the recording (" + recordingError + ")");
        }
        QMetaObject::invokeMethod(
            this,
            [this, result, error, recording] {
                // its folder stays for the next capture
                if (!result)
                {
                    this->unusedRecording = recording;
                }
                this->onCaptureDone(result, error);
            },
            Qt::QueuedConnection);
    });
}

void IssueReportWindow::onCaptureDone(std::shared_ptr<IssueReport::Capture> result, std::string error)
{
    this->busy.store(false);
    if (!result)
    {
        this->statusLabel->setText(tr("Nothing was captured: %1").arg(ToQString(error)) +
                                   (this->unusedRecording ? tr("\nThe recording is kept: New Capture captures its report.")
                                                          : QString()));
        this->updateButtons();
        return;
    }
    this->setCapture(result, std::nullopt);
    QString text = tr("Captured at %1; the game is paused. Click the picture where the issue is, describe it, then "
                      "Save.")
                       .arg(ToQString(result->created.size() > 11 ? result->created.substr(11) : result->created));
    for (const std::string& warning : result->warnings)
    {
        text += QStringLiteral("\n") + tr("Not captured: %1").arg(ToQString(warning));
    }
    if (result->recording)
    {
        text += QStringLiteral("\n") +
                tr("Recording: %1. Its frames are drawn now: the game plays it again from its start, then comes back "
                   "to this picture (Save waits until then).")
                    .arg(ToQString(IssueReport::DescribeRecording(*result->recording)));
    }
    this->statusLabel->setText(text);
    this->titleEdit->setFocus();
    if (result->recording)
    {
        this->startRenderingFrames();
    }
}

void IssueReportWindow::setCapture(std::shared_ptr<IssueReport::Capture> capture,
                                   std::optional<IssueReport::Report> saved)
{
    this->capture = std::move(capture);
    this->saved = std::move(saved);
    this->pins = this->saved ? this->saved->pins : std::vector<IssueReport::Pin>();
    this->selectedPin = 0;
    this->titleEdit->setText(this->saved ? ToQString(this->saved->title) : QString());
    this->whereEdit->setText(this->saved ? ToQString(this->saved->where) : QString());
    this->whatWrongEdit->setPlainText(this->saved ? ToQString(this->saved->what_wrong) : QString());
    this->expectedEdit->setPlainText(this->saved ? ToQString(this->saved->expected) : QString());
    // a recording's frames, when they were drawn
    this->frames.clear();
    this->framesSummary.reset();
    this->lastRecordingItem.reset();
    this->timeline.clear();
    this->position = -1;
    if (this->capture && IssueReport::HasRecording(this->capture->folder))
    {
        this->frames = IssueReport::LoadRecordingFrames(this->capture->folder);
        this->framesSummary = IssueReport::LoadFramesSummary(this->capture->folder);
    }
    this->rebuildTimeline();
    this->updateButtons();
}

bool IssueReportWindow::hasUnsavedWork(void) const
{
    if (!this->capture)
    {
        return false;
    }
    // a capture not saved yet, or notes or pins changed since the save
    if (!this->saved)
    {
        return true;
    }
    const IssueReport::Report& saved = *this->saved;
    if (ToStd(this->titleEdit->text().trimmed()) != saved.title ||
        ToStd(this->whereEdit->text().trimmed()) != saved.where ||
        ToStd(this->whatWrongEdit->toPlainText()) != saved.what_wrong ||
        ToStd(this->expectedEdit->toPlainText()) != saved.expected || this->pins.size() != saved.pins.size())
    {
        return true;
    }
    for (size_t i = 0; i < this->pins.size(); ++i)
    {
        const IssueReport::Pin& a = this->pins[i];
        const IssueReport::Pin& b = saved.pins[i];
        if (a.note != b.note || a.eye != b.eye || a.frame != b.frame || a.u != b.u || a.v != b.v || a.box != b.box ||
            a.u2 != b.u2 || a.v2 != b.v2)
        {
            return true;
        }
    }
    return false;
}

bool IssueReportWindow::hasRecording(void) const
{
    return this->capture && IssueReport::HasRecording(this->capture->folder);
}

void IssueReportWindow::rebuildTimeline(void)
{
    const TimelineItem* shownItem = this->getShownItem();
    const std::optional<TimelineItem> shown = shownItem != nullptr ? std::optional(*shownItem) : std::nullopt;
    this->timeline.clear();
    for (size_t i = 0; i < this->frames.size(); ++i)
    {
        this->timeline.push_back({-1, i});
    }
    const size_t images = this->capture ? this->capture->images.size() : 0;
    for (size_t i = 0; i < images; ++i)
    {
        this->timeline.push_back({static_cast<int>(i), 0});
    }
    {
        const QSignalBlocker blocker(this->pictureList);
        this->pictureList->clear();
        if (!this->frames.empty())
        {
            this->pictureList->addItem(tr("Recording, frame by frame (%1 frames)")
                                           .arg(static_cast<qulonglong>(this->frames.size())),
                                       -1);
        }
        for (size_t i = 0; i < images; ++i)
        {
            this->pictureList->addItem(ToQString(this->capture->images[i].label), static_cast<int>(i));
        }
    }

    // the picture shown stays; else the report's (its first picture)
    int target = -1;
    if (shown)
    {
        const auto it = std::find(this->timeline.begin(), this->timeline.end(), *shown);
        target = it != this->timeline.end() ? static_cast<int>(it - this->timeline.begin()) : -1;
    }
    if (target >= 0 && shown && target == this->position)
    {
        this->updatePositionControls();
        return;
    }
    if (target < 0 && !this->timeline.empty())
    {
        target = images != 0 ? static_cast<int>(this->frames.size()) : 0;
    }
    this->showPosition(target);
}

void IssueReportWindow::showPosition(int newPosition)
{
    if (!this->capture || this->timeline.empty() || newPosition < 0)
    {
        this->position = -1;
        this->view->SetPlaceholder(tr("No capture yet."));
        this->view->SetImage(QImage());
        this->updatePositionControls();
        this->updatePins();
        return;
    }
    this->position = std::clamp(newPosition, 0, static_cast<int>(this->timeline.size()) - 1);
    const TimelineItem item = this->timeline[static_cast<size_t>(this->position)];
    if (item.image >= 0)
    {
        this->view->SetImage(ToQImage(this->capture->images[static_cast<size_t>(item.image)]));
    }
    else
    {
        this->lastRecordingItem = item;
        const IssueReport::RecordedFrame& frame = this->frames[item.frame];
        QImage picture;
        if (!frame.file.empty())
        {
            picture.load(ToQString(this->capture->folder + "/recording/frames/" + frame.file));
        }
        this->view->SetPlaceholder(
            tr("Frame %1 has no picture%2.")
                .arg(frame.number)
                .arg(frame.error.empty() ? QString() : QStringLiteral(" (%1)").arg(ToQString(frame.error))));
        this->view->SetImage(std::move(picture));
    }
    this->updatePositionControls();
    this->updatePins();
}

void IssueReportWindow::updatePositionControls(void)
{
    const int count = static_cast<int>(this->timeline.size());
    const TimelineItem* item = this->getShownItem();
    this->updatingPosition = true;
    this->slider->setRange(0, std::max(count - 1, 0));
    this->slider->setValue(std::max(this->position, 0));
    this->slider->setEnabled(count > 1);
    if (item != nullptr)
    {
        const int comboIndex = this->pictureList->findData(item->image);
        if (comboIndex >= 0 && comboIndex != this->pictureList->currentIndex())
        {
            const QSignalBlocker blocker(this->pictureList);
            this->pictureList->setCurrentIndex(comboIndex);
        }
    }
    this->updatingPosition = false;
    const bool back = item != nullptr && this->position > 0;
    const bool forward = item != nullptr && this->position < count - 1;
    this->firstButton->setEnabled(back);
    this->backButton->setEnabled(back);
    this->previousButton->setEnabled(back);
    this->nextButton->setEnabled(forward);
    this->forwardButton->setEnabled(forward);
    this->lastButton->setEnabled(forward);
    this->positionLabel->setText(this->describePosition());
}

void IssueReportWindow::step(int delta)
{
    if (this->timeline.empty())
    {
        return;
    }
    const long long target = static_cast<long long>(std::max(this->position, 0)) + delta;
    const int clamped =
        static_cast<int>(std::clamp<long long>(target, 0, static_cast<long long>(this->timeline.size()) - 1));
    if (clamped != this->position)
    {
        this->showPosition(clamped);
    }
}

void IssueReportWindow::onPictureChosen(int comboIndex)
{
    const QVariant data = this->pictureList->itemData(comboIndex);
    if (!data.isValid())
    {
        return;
    }
    const int image = data.toInt();
    // the recording: the frame shown last, else its first
    const TimelineItem wanted = image >= 0 ? TimelineItem{image, 0} : this->lastRecordingItem.value_or(TimelineItem{});
    const auto it = std::find(this->timeline.begin(), this->timeline.end(), wanted);
    this->showPosition(it != this->timeline.end() ? static_cast<int>(it - this->timeline.begin()) : 0);
}

const IssueReportWindow::TimelineItem* IssueReportWindow::getShownItem(void) const
{
    if (this->position < 0 || this->position >= static_cast<int>(this->timeline.size()))
    {
        return nullptr;
    }
    return &this->timeline[static_cast<size_t>(this->position)];
}

bool IssueReportWindow::isPinShown(const IssueReport::Pin& pin) const
{
    const TimelineItem* item = this->getShownItem();
    if (item == nullptr || !this->capture)
    {
        return false;
    }
    if (item->image < 0)
    {
        return pin.frame >= 0 && pin.frame == static_cast<std::int64_t>(this->frames[item->frame].number);
    }
    return pin.frame < 0 && pin.eye == this->capture->images[static_cast<size_t>(item->image)].eye;
}

QString IssueReportWindow::describePosition(void) const
{
    const TimelineItem* item = this->getShownItem();
    if (item == nullptr || !this->capture)
    {
        return QString();
    }
    if (item->image >= 0)
    {
        return tr("The report's picture: %1").arg(ToQString(this->capture->images[static_cast<size_t>(item->image)].label));
    }
    const IssueReport::RecordedFrame& frame = this->frames[item->frame];
    return tr("Recording frame %1 of %2, at %3 s")
        .arg(frame.number)
        .arg(this->frames.back().number)
        .arg(QString::number(frame.seconds, 'f', 2));
}

void IssueReportWindow::startRenderingFrames(void)
{
    if (!this->hasRecording() || this->renderingFrames || this->busy.load())
    {
        return;
    }
    if (this->capture->md5.empty() || RunningMd5() != this->capture->md5)
    {
        this->statusLabel->setText(tr("The recording's frames need the report's game running: start it (Saved Reports "
                                      "> Load State), then Draw Frames."));
        return;
    }
    if (IssueReport::IsRecording())
    {
        this->statusLabel->setText(tr("Stop the recording first: its frames come after."));
        return;
    }
    // the drawing plays the recording itself
    if (!this->playbackTitle.isEmpty())
    {
        IssueReport::StopPlayback();
        this->playbackTimer->stop();
        this->playbackTitle.clear();
    }
    if (this->framesThread.joinable())
    {
        this->framesThread.join();
    }
    this->renderingFrames = true;
    this->stopFrames.store(false);
    const uint64_t generation = ++this->framesGeneration;
    this->frames.clear();
    this->framesSummary.reset();
    this->lastRecordingItem.reset();
    this->rebuildTimeline();
    this->framesStatus->setText(tr("Drawing the recording's frames: the game plays it again from its start..."));
    this->updateButtons();

    IssueReport::FramesOptions options;
    options.restore_state = this->capture->folder + "/state.sav";
    options.restore_steps = std::max(this->capture->frames_to_picture, 0);
    const std::string folder = this->capture->folder;
    this->framesThread = std::thread([this, folder, options, generation] {
        std::string error;
        const std::optional<IssueReport::FramesSummary> summary = IssueReport::RenderRecordingFrames(
            folder, options,
            [this, generation](const IssueReport::RecordedFrame& frame) {
                QMetaObject::invokeMethod(
                    this, [this, generation, frame] { this->onFrameRendered(generation, frame); },
                    Qt::QueuedConnection);
            },
            [this, generation](double seconds, double total) {
                QMetaObject::invokeMethod(
                    this, [this, generation, seconds, total] { this->onFramesProgress(generation, seconds, total); },
                    Qt::QueuedConnection);
            },
            &this->stopFrames, &error);
        QMetaObject::invokeMethod(
            this, [this, generation, summary, error] { this->onFramesDone(generation, summary, error); },
            Qt::QueuedConnection);
    });
}

void IssueReportWindow::stopRenderingFrames(void)
{
    if (!this->renderingFrames)
    {
        return;
    }
    this->stopFrames.store(true);
    this->framesStatus->setText(tr("Stopping: the frames drawn stay, and the game goes back to the report's picture..."));
    this->framesButton->setEnabled(false);
}

void IssueReportWindow::onFrameRendered(uint64_t generation, IssueReport::RecordedFrame frame)
{
    if (generation != this->framesGeneration)
    {
        return;
    }
    this->frames.push_back(std::move(frame));
    // the timeline grows a few times a second
    if (!this->rebuildPending)
    {
        this->rebuildPending = true;
        QTimer::singleShot(250, this, [this] {
            this->rebuildPending = false;
            this->rebuildTimeline();
        });
    }
}

void IssueReportWindow::onFramesProgress(uint64_t generation, double seconds, double total)
{
    if (generation != this->framesGeneration || !this->renderingFrames || this->stopFrames.load())
    {
        return;
    }
    this->framesStatus->setText(tr("Drawing the recording's frames: %1 of %2 s, %3 frames. The game plays it "
                                   "meanwhile.")
                                    .arg(QString::number(seconds, 'f', 1), QString::number(total, 'f', 1))
                                    .arg(static_cast<qulonglong>(this->frames.size())));
}

void IssueReportWindow::onFramesDone(uint64_t generation, std::optional<IssueReport::FramesSummary> summary,
                                     std::string error)
{
    if (generation != this->framesGeneration)
    {
        return;
    }
    this->renderingFrames = false;
    this->framesSummary = summary;
    // as written (frames.jsonl)
    if (this->capture)
    {
        this->frames = IssueReport::LoadRecordingFrames(this->capture->folder);
    }
    this->rebuildTimeline();
    if (!summary)
    {
        this->statusLabel->setText(tr("The recording's frames could not be drawn: %1").arg(ToQString(error)));
    }
    else if (this->saved)
    {
        // a saved report: its pins on frames drawn on the new frames, and report.md lists them
        IssueReport::WriteFramePins(this->saved->folder, this->saved->pins);
        std::string writeError;
        IssueReport::WriteReport(*this->saved, &writeError);
    }
    this->updateButtons();
}

void IssueReportWindow::updateFramesControls(void)
{
    const bool recording = this->hasRecording();
    this->framesStatus->setVisible(recording);
    this->framesButton->setVisible(recording);
    if (!recording)
    {
        return;
    }
    if (this->renderingFrames)
    {
        this->framesButton->setText(tr("Stop"));
        this->framesButton->setToolTip(tr("Stops drawing the frames (the ones drawn stay); the game goes back to the "
                                          "report's picture."));
        this->framesButton->setEnabled(!this->stopFrames.load());
        return;
    }
    const bool gameRuns = !this->capture->md5.empty() && RunningMd5() == this->capture->md5;
    this->framesButton->setText(this->frames.empty() ? tr("Draw Frames") : tr("Draw Again"));
    this->framesButton->setEnabled(gameRuns && !this->busy.load() && !this->pendingLoad &&
                                   !IssueReport::IsRecording());
    this->framesButton->setToolTip(
        tr("Plays the recording again from its start savestate and keeps each picture (the left eye in VR, else the "
           "window). The game is taken over meanwhile, then goes back to the report's picture, paused.") +
        (gameRuns ? QString() : tr("\nStart the report's game first (Saved Reports > Load State).")));
    if (this->framesSummary)
    {
        this->framesStatus->setText(ToQString(IssueReport::DescribeFrames(*this->framesSummary)));
    }
    else if (!this->frames.empty())
    {
        this->framesStatus->setText(tr("%1 frames.").arg(static_cast<qulonglong>(this->frames.size())));
    }
    else
    {
        this->framesStatus->setText(gameRuns ? tr("The recording's frames are not drawn yet.")
                                             : tr("The recording's frames are not drawn yet (they need the report's "
                                                  "game running)."));
    }
}

void IssueReportWindow::addPin(QPointF point, std::optional<QPointF> boxEnd)
{
    const TimelineItem* item = this->getShownItem();
    if (!this->capture || item == nullptr)
    {
        return;
    }
    IssueReport::Pin pin;
    pin.number = static_cast<uint32_t>(this->pins.size() + 1);
    if (item->image < 0)
    {
        // a recording frame: no draw there
        pin.frame = this->frames[item->frame].number;
    }
    else
    {
        pin.eye = this->capture->images[static_cast<size_t>(item->image)].eye;
    }
    pin.u = static_cast<float>(point.x());
    pin.v = static_cast<float>(point.y());
    if (boxEnd)
    {
        pin.box = true;
        pin.u2 = static_cast<float>(boxEnd->x());
        pin.v2 = static_cast<float>(boxEnd->y());
    }
    IssueReport::ResolvePin(*this->capture, pin);
    this->pins.push_back(pin);
    this->selectedPin = static_cast<int>(pin.number);
    this->updatePins();
    // ready for its note
    const int row = static_cast<int>(this->pins.size()) - 1;
    this->pinTable->setCurrentCell(row, PIN_NOTE);
    this->pinTable->editItem(this->pinTable->item(row, PIN_NOTE));
}

void IssueReportWindow::removePin(int number)
{
    this->pins.erase(std::remove_if(this->pins.begin(), this->pins.end(),
                                    [number](const IssueReport::Pin& pin) { return static_cast<int>(pin.number) == number; }),
                     this->pins.end());
    // numbered 1 to n again
    for (size_t i = 0; i < this->pins.size(); ++i)
    {
        this->pins[i].number = static_cast<uint32_t>(i + 1);
    }
    this->selectedPin = 0;
    this->updatePins();
}

void IssueReportWindow::selectPin(int number)
{
    this->selectedPin = number;
    const auto pin = std::find_if(this->pins.begin(), this->pins.end(),
                                  [number](const IssueReport::Pin& p) { return static_cast<int>(p.number) == number; });
    // a pin of another picture (the other eye, a recording frame): that picture is shown
    if (pin != this->pins.end() && this->capture && !this->isPinShown(*pin))
    {
        for (size_t i = 0; i < this->timeline.size(); i++)
        {
            const TimelineItem& item = this->timeline[i];
            const bool there =
                item.image < 0
                    ? pin->frame >= 0 && pin->frame == static_cast<std::int64_t>(this->frames[item.frame].number)
                    : pin->frame < 0 && this->capture->images[static_cast<size_t>(item.image)].eye == pin->eye;
            if (there)
            {
                this->showPosition(static_cast<int>(i));
                return;
            }
        }
    }
    this->updatePins();
}

void IssueReportWindow::updatePins(void)
{
    this->updatingPins = true;
    this->pinTable->setRowCount(static_cast<int>(this->pins.size()));
    const bool vr = this->capture && this->capture->vr;
    for (size_t i = 0; i < this->pins.size(); ++i)
    {
        const IssueReport::Pin& pin = this->pins[i];
        const int row = static_cast<int>(i);
        QTableWidgetItem* number = new QTableWidgetItem(QString::number(pin.number));
        number->setFlags(number->flags() & ~Qt::ItemIsEditable);
        QString drawText;
        QString drawTip;
        if (pin.frame >= 0)
        {
            drawText = tr("frame %1").arg(pin.frame);
            drawTip = tr("A pin on frame %1 of the recording: no draw there (the draw map is the report picture's). "
                         "Saved drawn on the frame, in pins/frame-%2.png.")
                          .arg(pin.frame)
                          .arg(pin.frame, 6, 10, QLatin1Char('0'));
        }
        else
        {
            drawText = pin.draw >= 0 ? tr("#%1").arg(pin.draw) : tr("none");
            if (vr)
            {
                drawText += pin.eye == 0 ? tr(" (left)") : tr(" (right)");
            }
            drawTip = pin.draw >= 0 ? ToQString(pin.draw_row + "\nElement: " + pin.element)
                                    : tr("No draw there in the draw map (nothing drawn, or no map outside an "
                                         "immersive VR picture): the pin keeps its place only.");
        }
        QTableWidgetItem* draw = new QTableWidgetItem(drawText);
        draw->setFlags(draw->flags() & ~Qt::ItemIsEditable);
        draw->setToolTip(drawTip);
        this->pinTable->setItem(row, PIN_NUMBER, number);
        this->pinTable->setItem(row, PIN_DRAW, draw);
        this->pinTable->setItem(row, PIN_NOTE, new QTableWidgetItem(ToQString(pin.note)));
        if (static_cast<int>(pin.number) == this->selectedPin)
        {
            this->pinTable->selectRow(row);
        }
    }
    if (this->selectedPin == 0)
    {
        this->pinTable->clearSelection();
    }
    this->updatingPins = false;

    std::vector<ReportImageView::ViewPin> viewPins;
    for (const IssueReport::Pin& pin : this->pins)
    {
        if (!this->isPinShown(pin))
        {
            continue;
        }
        ReportImageView::ViewPin viewPin;
        viewPin.number = static_cast<int>(pin.number);
        viewPin.point = QPointF(pin.u, pin.v);
        if (pin.box)
        {
            viewPin.boxEnd = QPointF(pin.u2, pin.v2);
        }
        viewPins.push_back(viewPin);
    }
    this->view->SetPins(std::move(viewPins), this->selectedPin);
    this->updateHighlight();
    this->updateButtons();
}

void IssueReportWindow::updateHighlight(void)
{
    const auto it = std::find_if(this->pins.begin(), this->pins.end(), [this](const IssueReport::Pin& pin) {
        return static_cast<int>(pin.number) == this->selectedPin;
    });
    // the draw map is the report picture's: no tint on recording frames
    const TimelineItem* item = this->getShownItem();
    if (!this->capture || it == this->pins.end() || it->draw < 0 || it->frame >= 0 || item == nullptr ||
        item->image < 0)
    {
        this->view->SetHighlight(QImage());
        return;
    }
    const uint32_t eye = this->capture->images[static_cast<size_t>(item->image)].eye;
    if (it->eye != eye)
    {
        this->view->SetHighlight(QImage());
        return;
    }
    const IssueReport::DrawMask mask = IssueReport::GetDrawMask(*this->capture, eye, it->draw);
    if (mask.cells.empty())
    {
        this->view->SetHighlight(QImage());
        return;
    }
    QImage highlight(static_cast<int>(mask.width), static_cast<int>(mask.height), QImage::Format_ARGB32);
    highlight.fill(Qt::transparent);
    for (uint32_t y = 0; y < mask.height; ++y)
    {
        QRgb* line = reinterpret_cast<QRgb*>(highlight.scanLine(static_cast<int>(y)));
        for (uint32_t x = 0; x < mask.width; ++x)
        {
            if (mask.cells[static_cast<size_t>(y) * mask.width + x] != 0)
            {
                line[x] = qRgba(255, 0, 255, 130);
            }
        }
    }
    this->view->SetHighlight(std::move(highlight));
}

void IssueReportWindow::updateButtons(void)
{
    // the frames being drawn: their folder must stay where it is, and the game is theirs
    const bool working = this->busy.load() || this->renderingFrames;
    const bool hasCapture = this->capture != nullptr && !working;
    this->captureButton->setEnabled(!working);
    this->saveButton->setEnabled(hasCapture);
    this->saveResumeButton->setEnabled(hasCapture);
    this->discardButton->setEnabled(hasCapture && !this->saved);
    this->openFolderButton->setEnabled(this->capture != nullptr && this->saved.has_value());
    this->saveButton->setText(this->saved ? tr("Save Changes") : tr("Save"));
    this->updateRecordingStatus();
    this->updateFramesControls();

    const IssueReport::Report* report = this->getSelectedReport();
    const bool playing = !this->playbackTitle.isEmpty();
    this->addNotesButton->setEnabled(report != nullptr && !working);
    this->loadStateButton->setEnabled(report != nullptr && !working && !this->pendingLoad &&
                                      IssueReport::FileExists(report->folder + "/state.sav"));
    this->playRecordingButton->setText(playing ? tr("Stop Playback") : tr("Play Recording"));
    this->playRecordingButton->setEnabled(playing || (report != nullptr && !working && !this->pendingLoad &&
                                                      IssueReport::HasRecording(report->folder)));
    this->fixedButton->setEnabled(report != nullptr && report->status != IssueReport::Status::Confirmed);
    this->stillThereButton->setEnabled(report != nullptr);
    this->openReportButton->setEnabled(report != nullptr);
    this->openReportFolderButton->setEnabled(report != nullptr);
    this->deleteReportAction->setEnabled(report != nullptr && !working);
}

void IssueReportWindow::save(bool resume)
{
    if (!this->capture || this->renderingFrames)
    {
        return;
    }
    IssueReport::Report report = this->saved ? *this->saved : IssueReport::Report();
    report.title = ToStd(this->titleEdit->text().trimmed());
    report.where = ToStd(this->whereEdit->text().trimmed());
    report.what_wrong = ToStd(this->whatWrongEdit->toPlainText());
    report.expected = ToStd(this->expectedEdit->toPlainText());
    report.pins = this->pins;
    report.needs_notes = false;
    std::string error;
    if (!IssueReport::SaveReport(*this->capture, report, &error))
    {
        QMessageBox::critical(this, tr("Issue Report"), tr("The report could not be saved: %1").arg(ToQString(error)));
        return;
    }
    this->pins = report.pins;
    this->saved = std::move(report);
    // the title it got when there was none, and the trimmed fields
    this->titleEdit->setText(ToQString(this->saved->title));
    this->whereEdit->setText(ToQString(this->saved->where));
    this->selectedFolder = this->saved->folder;
    this->statusLabel->setText(tr("Saved in %1").arg(ToQString(this->saved->folder)));
    this->updatePins();
    this->refreshReports();
    if (resume && CoreIsEmulationPaused())
    {
        CoreResumeEmulation();
    }
}

void IssueReportWindow::discard(void)
{
    if (!this->capture || this->saved || this->renderingFrames)
    {
        return;
    }
    IssueReport::DiscardCapture(*this->capture);
    this->setCapture(nullptr, std::nullopt);
    this->statusLabel->setText(tr("Discarded. The game is still paused."));
}

void IssueReportWindow::openPath(const std::string& path)
{
    QDesktopServices::openUrl(QUrl::fromLocalFile(ToQString(path)));
}

void IssueReportWindow::refreshReports(void)
{
    this->reports = IssueReport::ListReports();
    IssueReport::RefreshIndex(this->reports);

    // the filter's entries with their counts; the one chosen stays
    const QVariant filter = this->reportFilter->currentData();
    size_t counts[4] = {};
    size_t needsNotes = 0;
    for (const IssueReport::Report& report : this->reports)
    {
        counts[std::min<size_t>(static_cast<size_t>(report.status), 3)]++;
        needsNotes += report.needs_notes ? 1 : 0;
    }
    const auto count = [&counts](IssueReport::Status status) {
        return static_cast<qulonglong>(counts[static_cast<size_t>(status)]);
    };
    {
        const QSignalBlocker blocker(this->reportFilter);
        this->reportFilter->clear();
        this->reportFilter->addItem(tr("All reports (%1)").arg(static_cast<qulonglong>(this->reports.size())),
                                    FILTER_ALL);
        this->reportFilter->addItem(tr("Needs notes (%1)").arg(static_cast<qulonglong>(needsNotes)),
                                    FILTER_NEEDS_NOTES);
        this->reportFilter->addItem(tr("To confirm: a fix is ready (%1)").arg(count(IssueReport::Status::FixReady)),
                                    static_cast<int>(IssueReport::Status::FixReady));
        this->reportFilter->addItem(tr("Open (%1)").arg(count(IssueReport::Status::Open)),
                                    static_cast<int>(IssueReport::Status::Open));
        this->reportFilter->addItem(tr("Still there (%1)").arg(count(IssueReport::Status::StillThere)),
                                    static_cast<int>(IssueReport::Status::StillThere));
        this->reportFilter->addItem(tr("Confirmed (%1)").arg(count(IssueReport::Status::Confirmed)),
                                    static_cast<int>(IssueReport::Status::Confirmed));
        const int index = filter.isValid() ? this->reportFilter->findData(filter) : 0;
        this->reportFilter->setCurrentIndex(std::max(index, 0));
    }
    QStringList parts;
    if (needsNotes != 0)
    {
        parts << tr("%1 need notes").arg(static_cast<qulonglong>(needsNotes));
    }
    if (count(IssueReport::Status::FixReady) != 0)
    {
        parts << tr("%1 to confirm").arg(count(IssueReport::Status::FixReady));
    }
    this->tabs->setTabText(1, parts.isEmpty() ? tr("Saved Reports")
                                              : tr("Saved Reports (%1)").arg(parts.join(QStringLiteral(", "))));
    this->fillReportTable();
}

void IssueReportWindow::fillReportTable(void)
{
    const QVariant filterData = this->reportFilter->currentData();
    const int filter = filterData.isValid() ? filterData.toInt() : FILTER_ALL;
    this->shownReports.clear();
    for (size_t i = 0; i < this->reports.size(); ++i)
    {
        const IssueReport::Report& report = this->reports[i];
        if (filter == FILTER_ALL || (filter == FILTER_NEEDS_NOTES && report.needs_notes) ||
            static_cast<int>(report.status) == filter)
        {
            this->shownReports.push_back(i);
        }
    }

    int selectedRow = -1;
    {
        const QSignalBlocker blocker(this->reportTable);
        this->reportTable->clearSelection();
        this->reportTable->setRowCount(static_cast<int>(this->shownReports.size()));
        for (size_t i = 0; i < this->shownReports.size(); ++i)
        {
            const IssueReport::Report& report = this->reports[this->shownReports[i]];
            const int row = static_cast<int>(i);
            this->reportTable->setItem(row, REPORT_MADE, new QTableWidgetItem(ToQString(report.created.substr(0, 16))));
            QTableWidgetItem* status = new QTableWidgetItem(StatusText(report));
            if (!report.history.empty())
            {
                const IssueReport::StatusChange& last = report.history.back();
                status->setToolTip(ToQString(last.date + ": " + IssueReport::GetStatusName(last.status) +
                                             (last.note.empty() ? std::string() : " - " + last.note)));
            }
            if (report.status == IssueReport::Status::FixReady || report.needs_notes)
            {
                QFont font = status->font();
                font.setBold(true);
                status->setFont(font);
            }
            this->reportTable->setItem(row, REPORT_STATUS, status);
            this->reportTable->setItem(
                row, REPORT_GAME, new QTableWidgetItem(ToQString(report.game_id + " " + IssueReport::GetGameTitle(report))));
            this->reportTable->setItem(row, REPORT_WHERE, new QTableWidgetItem(ToQString(report.where)));
            this->reportTable->setItem(row, REPORT_TITLE, new QTableWidgetItem(ToQString(report.title)));
            this->reportTable->setItem(row, REPORT_BUILD, new QTableWidgetItem(ToQString(report.build)));
            if (!this->selectedFolder.empty() && report.folder == this->selectedFolder)
            {
                selectedRow = row;
            }
        }
        if (selectedRow >= 0)
        {
            this->reportTable->selectRow(selectedRow);
        }
    }
    this->showReportDetails();
    this->updateButtons();
}

const IssueReport::Report* IssueReportWindow::getSelectedReport(void) const
{
    if (this->reportTable == nullptr || this->reportTable->selectionModel() == nullptr)
    {
        return nullptr;
    }
    const QModelIndexList rows = this->reportTable->selectionModel()->selectedRows();
    if (rows.isEmpty())
    {
        return nullptr;
    }
    const int row = rows.front().row();
    if (row < 0 || row >= static_cast<int>(this->shownReports.size()))
    {
        return nullptr;
    }
    return &this->reports[this->shownReports[static_cast<size_t>(row)]];
}

void IssueReportWindow::showReportDetails(void)
{
    const IssueReport::Report* report = this->getSelectedReport();
    if (report == nullptr)
    {
        this->reportDetails->clear();
        return;
    }
    std::string text = report->title + " - " + report->game_id + " " + IssueReport::GetGameTitle(*report) + "\n";
    if (!report->where.empty())
    {
        text += "Where: " + report->where + "\n";
    }
    text += "Made " + report->created + " with RMG " + report->build + "\n";
    if (report->needs_notes)
    {
        text += "Made with F6 in the headset: Add Notes and Pins to describe it.\n";
    }
    if (!report->what_wrong.empty())
    {
        text += "\nWhat is wrong:\n" + report->what_wrong + "\n";
    }
    if (!report->expected.empty())
    {
        text += "\nWhat I expected:\n" + report->expected + "\n";
    }
    text += std::string("\nStatus: ") + IssueReport::GetStatusName(report->status) + "\n";
    for (const IssueReport::StatusChange& change : report->history)
    {
        text += "- " + change.date + ": " + IssueReport::GetStatusName(change.status) +
                (change.note.empty() ? std::string() : " - " + change.note) + " (" + change.build + ")\n";
    }

    text += "\nRetest with this build (" + CoreGetVersion() + "):\n";
    if (IssueReport::FileExists(report->folder + "/state.sav"))
    {
        text += "- Load State: the game at the place of the issue (the report's savestate, stepped to its picture).\n";
    }
    if (IssueReport::HasRecording(report->folder))
    {
        text += "- Play Recording: the report's recording from its start savestate, as it was played (the game pauses "
                "at its end). Add Notes and Pins shows its frames one by one.\n";
    }
    if (RunningMd5() != report->md5 && this->actions.findRom && this->actions.findRom(report->md5).empty())
    {
        text += "- " + IssueReport::GetGameTitle(*report) + " is not in the ROM browser: start it yourself first.\n";
    }
    const std::string differences =
        IssueReport::DescribeSettingDifferences(*report, IssueReport::CollectSettings(report->md5));
    if (!differences.empty())
    {
        text += "Settings that differ from the report's (set them back to see it as reported):\n" + differences;
    }
    for (const auto& [name, value] : report->facts)
    {
        if (name == "Mode" || name == "Element rules" || name == "Recording")
        {
            text += "The report's " + name + ": " + value + "\n";
        }
    }
    this->reportDetails->setPlainText(ToQString(text));
}

void IssueReportWindow::addNotes(void)
{
    const IssueReport::Report* selected = this->getSelectedReport();
    if (selected == nullptr || this->busy.load() || this->renderingFrames)
    {
        return;
    }
    const IssueReport::Report report = *selected;
    if (this->hasUnsavedWork() &&
        QMessageBox::question(this, tr("Issue Report"),
                              tr("The current report is not saved. Discard it and open \"%1\"?")
                                  .arg(ToQString(report.title))) != QMessageBox::Yes)
    {
        return;
    }
    std::string error;
    std::shared_ptr<IssueReport::Capture> loaded = IssueReport::LoadCapture(report, &error);
    if (!loaded)
    {
        QMessageBox::critical(this, tr("Issue Report"), tr("The report could not be opened: %1").arg(ToQString(error)));
        return;
    }
    if (this->capture && !this->saved)
    {
        IssueReport::DiscardCapture(*this->capture);
    }
    this->setCapture(loaded, report);
    this->tabs->setCurrentIndex(0);
    QString text =
        tr("\"%1\" (%2): describe it and pin the spot, then Save Changes. The report stays in its folder.%3")
            .arg(ToQString(report.title), ToQString(report.created.substr(0, 16)),
                 loaded->draws ? QString() : tr(" It has no draw map: the pins keep their place only."));
    // a recording saved in the headset: its frames are drawn now, when its game runs
    if (this->hasRecording() && this->frames.empty() && !this->framesSummary)
    {
        if (!report.md5.empty() && RunningMd5() == report.md5)
        {
            text += QStringLiteral("\n") + tr("Its recording's frames are drawn now: the game plays it again from its "
                                               "start, then comes back to the report's picture (Save waits until then).");
            this->startRenderingFrames();
        }
        else
        {
            text += QStringLiteral("\n") + tr("Its recording's frames are not drawn yet: start the report's game (Saved "
                                               "Reports > Load State), then Draw Frames.");
        }
    }
    this->statusLabel->setText(text);
}

void IssueReportWindow::loadReportState(void)
{
    const IssueReport::Report* selected = this->getSelectedReport();
    if (selected == nullptr || this->busy.load() || this->renderingFrames)
    {
        return;
    }
    const IssueReport::Report report = *selected;
    const std::string running = RunningMd5();
    if (!report.md5.empty() && running == report.md5)
    {
        this->busy.store(true);
        this->listStatus->setText(tr("Loading the savestate of \"%1\"...").arg(ToQString(report.title)));
        this->updateButtons();
        this->runWorker([this, report] {
            std::string summary;
            std::string error;
            const bool ok = IssueReport::LoadReportState(report, true, false, &summary, &error);
            QMetaObject::invokeMethod(
                this, [this, ok, summary, error] { this->onLoadDone(ok, ok ? summary : error); }, Qt::QueuedConnection);
        });
        return;
    }
    this->bootReportGame(report, false);
}

bool IssueReportWindow::bootReportGame(const IssueReport::Report& report, bool play)
{
    const QString game = ToQString(IssueReport::GetGameTitle(report));
    const std::string path = this->actions.findRom ? this->actions.findRom(report.md5) : std::string();
    if (path.empty() || !this->actions.boot)
    {
        this->listStatus->setText(play ? tr("%1 is not in the ROM browser: start it yourself, then Play Recording.").arg(game)
                                       : tr("%1 is not in the ROM browser: start it yourself, then Load State.").arg(game));
        return false;
    }
    if (IsGameLoaded() &&
        QMessageBox::question(this, tr("Issue Report"),
                              play ? tr("Another game runs. Stop it and start %1 to play the report's recording?").arg(game)
                                   : tr("Another game runs. Stop it and start %1 to load the report's savestate?")
                                         .arg(game)) != QMessageBox::Yes)
    {
        return false;
    }
    this->pendingLoad = report;
    this->pendingPlay = play;
    this->bootWaits = 0;
    this->bootRunning = 0;
    this->listStatus->setText(tr("Starting %1...").arg(game));
    this->actions.boot(path);
    this->bootTimer->start();
    this->updateButtons();
    return true;
}

void IssueReportWindow::playReportRecording(void)
{
    // Stop Playback
    if (!this->playbackTitle.isEmpty())
    {
        IssueReport::StopPlayback();
        this->playbackTimer->stop();
        this->listStatus->setText(
            tr("\"%1\": the playback stopped; the controllers are yours again.").arg(this->playbackTitle));
        this->playbackTitle.clear();
        this->updateButtons();
        return;
    }
    const IssueReport::Report* selected = this->getSelectedReport();
    if (selected == nullptr || this->busy.load() || this->renderingFrames || this->pendingLoad ||
        !IssueReport::HasRecording(selected->folder))
    {
        return;
    }
    const IssueReport::Report report = *selected;
    if (!report.md5.empty() && RunningMd5() == report.md5)
    {
        this->playRecordingFrom(report);
        return;
    }
    this->bootReportGame(report, true);
}

void IssueReportWindow::playRecordingFrom(const IssueReport::Report& report)
{
    if (IssueReport::IsRecording())
    {
        this->listStatus->setText(tr("An issue recording is going on: stop it first."));
        return;
    }
    this->busy.store(true);
    this->listStatus->setText(tr("\"%1\": loading the recording's start savestate...").arg(ToQString(report.title)));
    this->updateButtons();
    this->runWorker([this, report] {
        std::string error;
        IssueReport::PlaybackOptions options;
        const bool ok = IssueReport::StartPlayback(report.folder, options, &error);
        QMetaObject::invokeMethod(
            this,
            [this, ok, error, title = ToQString(report.title)] {
                this->busy.store(false);
                if (!ok)
                {
                    this->listStatus->setText(tr("Play Recording failed: %1").arg(ToQString(error)));
                    this->updateButtons();
                    return;
                }
                this->playbackTitle = title;
                if (CoreIsEmulationPaused())
                {
                    CoreResumeEmulation();
                }
                this->playbackTimer->start();
                this->updatePlaybackStatus();
                // Stop Playback
                this->updateButtons();
            },
            Qt::QueuedConnection);
    });
}

void IssueReportWindow::updatePlaybackStatus(void)
{
    if (this->playbackTitle.isEmpty())
    {
        this->playbackTimer->stop();
        return;
    }
    const IssueReport::PlaybackStatus status = IssueReport::GetPlaybackStatus();
    if (status.playing)
    {
        this->listStatus->setText(
            tr("Playing \"%1\": %2 of %3 s, %4 of %5 controller commands. Stop Playback gives you the controllers back.")
                .arg(this->playbackTitle, QString::number(static_cast<double>(status.vis) / status.vi_rate, 'f', 1),
                     QString::number(static_cast<double>(status.recorded_vis) / status.vi_rate, 'f', 1))
                .arg(static_cast<qulonglong>(status.played))
                .arg(static_cast<qulonglong>(status.total)));
        return;
    }
    this->playbackTimer->stop();
    // the controllers are live again
    IssueReport::StopPlayback();
    this->listStatus->setText(tr("\"%1\" played. %2%3")
                                  .arg(this->playbackTitle, ToQString(IssueReport::DescribePlayback(status)),
                                       status.interrupted.empty() ? tr(" The game is paused at its end.") : QString()));
    this->playbackTitle.clear();
    this->updateButtons();
}

void IssueReportWindow::waitForBoot(void)
{
    if (!this->pendingLoad)
    {
        this->bootTimer->stop();
        return;
    }
    // a capture on the worker thread waits for this thread: never join it here
    if (this->busy.load())
    {
        return;
    }
    this->bootWaits++;
    // the game must run a little (2 s) before a savestate loads
    if (RunningMd5() == this->pendingLoad->md5 && !CoreIsEmulationPaused())
    {
        if (++this->bootRunning < 4)
        {
            return;
        }
        this->bootRunning = 0;
        this->bootTimer->stop();
        const IssueReport::Report report = *this->pendingLoad;
        const bool play = this->pendingPlay;
        this->pendingLoad.reset();
        this->pendingPlay = false;
        if (play)
        {
            this->playRecordingFrom(report);
            return;
        }
        this->busy.store(true);
        this->listStatus->setText(tr("Loading the savestate of \"%1\"...").arg(ToQString(report.title)));
        this->updateButtons();
        this->runWorker([this, report] {
            std::string summary;
            std::string error;
            const bool ok = IssueReport::LoadReportState(report, true, false, &summary, &error);
            QMetaObject::invokeMethod(
                this, [this, ok, summary, error] { this->onLoadDone(ok, ok ? summary : error); }, Qt::QueuedConnection);
        });
        return;
    }
    this->bootRunning = 0;
    if (this->bootWaits > 120)
    {
        this->bootTimer->stop();
        const QString game = ToQString(IssueReport::GetGameTitle(*this->pendingLoad));
        this->listStatus->setText(this->pendingPlay
                                      ? tr("%1 did not start within a minute: Play Recording again once it runs.").arg(game)
                                      : tr("%1 did not start within a minute: Load State again once it runs.").arg(game));
        this->pendingLoad.reset();
        this->pendingPlay = false;
        this->updateButtons();
    }
}

void IssueReportWindow::onLoadDone(bool ok, std::string text)
{
    this->busy.store(false);
    this->listStatus->setText(ok ? ToQString(text).trimmed() : tr("Load State failed: %1").arg(ToQString(text)));
    this->showReportDetails();
    this->updateButtons();
}

void IssueReportWindow::setSelectedStatus(IssueReport::Status status, const std::string& note)
{
    const IssueReport::Report* selected = this->getSelectedReport();
    if (selected == nullptr)
    {
        return;
    }
    IssueReport::Report report = *selected;
    std::string error;
    if (!IssueReport::SetStatus(report, status, note, &error))
    {
        QMessageBox::critical(this, tr("Issue Report"), tr("The status could not be saved: %1").arg(ToQString(error)));
        return;
    }
    if (this->saved && this->saved->folder == report.folder)
    {
        this->saved = report;
    }
    this->listStatus->setText(tr("\"%1\" is now %2.")
                                  .arg(ToQString(report.title), QString::fromUtf8(IssueReport::GetStatusName(status))));
    this->refreshReports();
}

void IssueReportWindow::deleteSelectedReport(void)
{
    const IssueReport::Report* selected = this->getSelectedReport();
    // a worker may be loading its savestate, or the frames being drawn in its folder
    if (selected == nullptr || selected->folder.empty() || this->busy.load() || this->renderingFrames)
    {
        return;
    }
    const IssueReport::Report report = *selected;
    const int row = this->reportTable->currentRow();
    const bool open = this->saved && this->saved->folder == report.folder;
    const QString folder = ToQString(report.folder);
#ifdef _WIN32
    const QString trash = tr("the Recycle Bin");
#else
    const QString trash = tr("the trash");
#endif
    QString question = tr("Delete the report \"%1\" (%2, made %3)?\n\nIts folder goes to %4:\n%5")
                           .arg(ToQString(report.title), ToQString(IssueReport::GetGameTitle(report)),
                                ToQString(report.created.substr(0, 16)), trash, QDir::toNativeSeparators(folder));
    if (open)
    {
        question += tr("\n\nIt is open in the Report tab, which closes it (changes not saved are lost).");
    }
    if (QMessageBox::question(this, tr("Delete Report"), question, QMessageBox::Yes | QMessageBox::No,
                              QMessageBox::No) != QMessageBox::Yes)
    {
        return;
    }

    if (!QFile::moveToTrash(folder))
    {
        QMessageBox::critical(this, tr("Delete Report"),
                              tr("\"%1\" could not be moved to %2 (a file of it may be open in another program):\n%3")
                                  .arg(ToQString(report.title), trash, QDir::toNativeSeparators(folder)));
        return;
    }
    // the game's folder goes too once it has no report left (rmdir removes only an empty folder)
    QDir().rmdir(QFileInfo(folder).path());

    if (open)
    {
        this->setCapture(nullptr, std::nullopt);
        this->statusLabel->setText(tr("\"%1\" was deleted.").arg(ToQString(report.title)));
    }
    if (this->pendingLoad && this->pendingLoad->folder == report.folder)
    {
        this->bootTimer->stop();
        this->pendingLoad.reset();
        this->pendingPlay = false;
    }
    this->listStatus->setText(tr("\"%1\" was moved to %2.").arg(ToQString(report.title), trash));
    this->selectedFolder.clear();
    this->refreshReports();
    // the report that took its place, so Del goes on down the list
    const int rows = this->reportTable->rowCount();
    if (rows > 0 && row >= 0)
    {
        this->reportTable->selectRow(std::min(row, rows - 1));
    }
}
