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
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>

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
}

IssueReportWindow::~IssueReportWindow(void)
{
    this->joinThread();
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
    this->statusLabel = new QLabel(tr("Start a game, then press New Capture (or F6) where something looks wrong."),
                                   reportTab);
    this->statusLabel->setWordWrap(true);
    this->statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    topRow->addWidget(this->captureButton);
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
    QLabel* hint = new QLabel(tr("Click to pin a point, drag to pin a box. Click a pin to see its draw tinted, right "
                                 "click to remove it. Left and Right switch the eye."),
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
    this->fixedButton = new QPushButton(tr("Fixed"), listTab);
    this->fixedButton->setToolTip(tr("You tried the fix: the issue is gone (the status becomes confirmed)."));
    this->stillThereButton = new QPushButton(tr("Still There..."), listTab);
    this->stillThereButton->setToolTip(tr("You tried the fix: the issue is still there. Say what you saw."));
    this->openReportButton = new QPushButton(tr("Open report.md"), listTab);
    this->openReportFolderButton = new QPushButton(tr("Open Folder"), listTab);
    QPushButton* openAll = new QPushButton(tr("Open Reports Folder"), listTab);
    listButtons->addWidget(this->addNotesButton);
    listButtons->addWidget(this->loadStateButton);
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
    this->fixedButton->setObjectName(QStringLiteral("fixedButton"));
    this->stillThereButton->setObjectName(QStringLiteral("stillThereButton"));
    this->deleteReportAction->setObjectName(QStringLiteral("deleteReportAction"));

    this->bootTimer = new QTimer(this);
    this->bootTimer->setInterval(500);

    // ---- connections
    connect(this->captureButton, &QPushButton::clicked, this, [this] { this->startCapture(); });
    connect(this->pictureList, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this](int index) { this->showImage(index); });
    connect(this->view, &ReportImageView::PointPinned, this,
            [this](QPointF point) { this->addPin(point, std::nullopt); });
    connect(this->view, &ReportImageView::BoxPinned, this,
            [this](QPointF from, QPointF to) { this->addPin(from, to); });
    connect(this->view, &ReportImageView::PinSelected, this, [this](int number) { this->selectPin(number); });
    connect(this->view, &ReportImageView::PinRemoveRequested, this, [this](int number) { this->removePin(number); });
    connect(this->view, &ReportImageView::StepRequested, this, [this](int delta) {
        const int count = this->pictureList->count();
        if (count > 1)
        {
            this->pictureList->setCurrentIndex((this->pictureList->currentIndex() + delta + count) % count);
        }
    });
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
    if (this->busy.load())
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
    if (this->busy.load())
    {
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
    if (this->capture && !this->saved)
    {
        IssueReport::DiscardCapture(*this->capture);
    }
    this->setCapture(nullptr, std::nullopt);
    this->tabs->setCurrentIndex(0);
    this->busy.store(true);
    this->statusLabel->setText(tr("Capturing: pausing, saving a savestate, stepping to a picture GLideN64 maps draw "
                                  "by draw, reading the settings..."));
    this->updateButtons();
    this->runWorker([this] {
        std::string error;
        IssueReport::CaptureOptions options;
        std::shared_ptr<IssueReport::Capture> result = IssueReport::CaptureReport(options, &error);
        QMetaObject::invokeMethod(
            this, [this, result, error] { this->onCaptureDone(result, error); }, Qt::QueuedConnection);
    });
}

void IssueReportWindow::onCaptureDone(std::shared_ptr<IssueReport::Capture> result, std::string error)
{
    this->busy.store(false);
    if (!result)
    {
        this->statusLabel->setText(tr("Nothing was captured: %1").arg(ToQString(error)));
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
    this->statusLabel->setText(text);
    this->titleEdit->setFocus();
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
    {
        const QSignalBlocker blocker(this->pictureList);
        this->pictureList->clear();
        if (this->capture)
        {
            for (const IssueReport::Image& image : this->capture->images)
            {
                this->pictureList->addItem(ToQString(image.label));
            }
        }
    }
    this->showImage(0);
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
        if (a.note != b.note || a.eye != b.eye || a.u != b.u || a.v != b.v || a.box != b.box || a.u2 != b.u2 ||
            a.v2 != b.v2)
        {
            return true;
        }
    }
    return false;
}

void IssueReportWindow::showImage(int index)
{
    if (!this->capture || index < 0 || index >= static_cast<int>(this->capture->images.size()))
    {
        this->shownImage = 0;
        this->view->SetImage(QImage());
        this->view->SetPins({}, 0);
        this->view->SetHighlight(QImage());
        return;
    }
    this->shownImage = index;
    if (this->pictureList->currentIndex() != index)
    {
        const QSignalBlocker blocker(this->pictureList);
        this->pictureList->setCurrentIndex(index);
    }
    this->view->SetImage(ToQImage(this->capture->images[static_cast<size_t>(index)]));
    this->updatePins();
}

void IssueReportWindow::addPin(QPointF point, std::optional<QPointF> boxEnd)
{
    if (!this->capture || this->shownImage >= static_cast<int>(this->capture->images.size()))
    {
        return;
    }
    IssueReport::Pin pin;
    pin.number = static_cast<uint32_t>(this->pins.size() + 1);
    pin.eye = this->capture->images[static_cast<size_t>(this->shownImage)].eye;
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
    // a pin of the other eye: its picture is shown
    if (pin != this->pins.end() && this->capture)
    {
        for (size_t i = 0; i < this->capture->images.size(); i++)
        {
            if (this->capture->images[i].eye == pin->eye && static_cast<int>(i) != this->shownImage)
            {
                this->showImage(static_cast<int>(i));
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
        QString drawText = pin.draw >= 0 ? tr("#%1").arg(pin.draw) : tr("none");
        if (vr)
        {
            drawText += pin.eye == 0 ? tr(" (left)") : tr(" (right)");
        }
        QTableWidgetItem* draw = new QTableWidgetItem(drawText);
        draw->setFlags(draw->flags() & ~Qt::ItemIsEditable);
        draw->setToolTip(pin.draw >= 0 ? ToQString(pin.draw_row + "\nElement: " + pin.element)
                                       : tr("No draw there in the draw map (nothing drawn, or no map outside an "
                                            "immersive VR picture): the pin keeps its place only."));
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
    const uint32_t eye = this->capture && this->shownImage < static_cast<int>(this->capture->images.size())
                             ? this->capture->images[static_cast<size_t>(this->shownImage)].eye
                             : 0;
    for (const IssueReport::Pin& pin : this->pins)
    {
        if (pin.eye != eye)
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
    if (!this->capture || it == this->pins.end() || it->draw < 0 ||
        this->shownImage >= static_cast<int>(this->capture->images.size()))
    {
        this->view->SetHighlight(QImage());
        return;
    }
    const uint32_t eye = this->capture->images[static_cast<size_t>(this->shownImage)].eye;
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
    const bool working = this->busy.load();
    const bool hasCapture = this->capture != nullptr && !working;
    this->captureButton->setEnabled(!working);
    this->saveButton->setEnabled(hasCapture);
    this->saveResumeButton->setEnabled(hasCapture);
    this->discardButton->setEnabled(hasCapture && !this->saved);
    this->openFolderButton->setEnabled(hasCapture && this->saved.has_value());
    this->saveButton->setText(this->saved ? tr("Save Changes") : tr("Save"));

    const IssueReport::Report* report = this->getSelectedReport();
    this->addNotesButton->setEnabled(report != nullptr && !working);
    this->loadStateButton->setEnabled(report != nullptr && !working && !this->pendingLoad &&
                                      IssueReport::FileExists(report->folder + "/state.sav"));
    this->fixedButton->setEnabled(report != nullptr && report->status != IssueReport::Status::Confirmed);
    this->stillThereButton->setEnabled(report != nullptr);
    this->openReportButton->setEnabled(report != nullptr);
    this->openReportFolderButton->setEnabled(report != nullptr);
    this->deleteReportAction->setEnabled(report != nullptr && !working);
}

void IssueReportWindow::save(bool resume)
{
    if (!this->capture)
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
    if (!this->capture || this->saved)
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
        if (name == "Mode" || name == "Element rules")
        {
            text += "The report's " + name + ": " + value + "\n";
        }
    }
    this->reportDetails->setPlainText(ToQString(text));
}

void IssueReportWindow::addNotes(void)
{
    const IssueReport::Report* selected = this->getSelectedReport();
    if (selected == nullptr || this->busy.load())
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
    this->statusLabel->setText(
        tr("\"%1\" (%2): describe it and pin the spot, then Save Changes. The report stays in its folder.%3")
            .arg(ToQString(report.title), ToQString(report.created.substr(0, 16)),
                 loaded->draws ? QString() : tr(" It has no draw map: the pins keep their place only.")));
}

void IssueReportWindow::loadReportState(void)
{
    const IssueReport::Report* selected = this->getSelectedReport();
    if (selected == nullptr || this->busy.load())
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

    const std::string path = this->actions.findRom ? this->actions.findRom(report.md5) : std::string();
    if (path.empty() || !this->actions.boot)
    {
        this->listStatus->setText(tr("%1 is not in the ROM browser: start it yourself, then Load State.")
                                      .arg(ToQString(IssueReport::GetGameTitle(report))));
        return;
    }
    if (IsGameLoaded() &&
        QMessageBox::question(this, tr("Issue Report"),
                              tr("Another game runs. Stop it and start %1 to load the report's savestate?")
                                  .arg(ToQString(IssueReport::GetGameTitle(report)))) != QMessageBox::Yes)
    {
        return;
    }
    this->pendingLoad = report;
    this->bootWaits = 0;
    this->bootRunning = 0;
    this->listStatus->setText(tr("Starting %1...").arg(ToQString(IssueReport::GetGameTitle(report))));
    this->actions.boot(path);
    this->bootTimer->start();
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
        this->pendingLoad.reset();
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
        this->listStatus->setText(tr("%1 did not start within a minute: Load State again once it runs.")
                                      .arg(ToQString(IssueReport::GetGameTitle(*this->pendingLoad))));
        this->pendingLoad.reset();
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
    // a worker may be loading its savestate
    if (selected == nullptr || selected->folder.empty() || this->busy.load())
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
