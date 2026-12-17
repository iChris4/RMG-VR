/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#include "VRElementsWindow.hpp"

#include <algorithm>
#include <utility>

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

using namespace UserInterface::Dialog;
using namespace std::chrono_literals;

namespace
{
constexpr int ROW_THUMBNAIL = 40;
constexpr int SELECTED_THUMBNAIL = 192;
// how long a change made in the window wins over the state, until the emulation thread has it
constexpr auto EDIT_GRACE = 700ms;
// how long an element gone from the frame keeps its row
constexpr auto ROW_HOLD = 3s;

enum ElementColumn
{
    ElementThumbnail,
    ElementName,
    ElementDrawn,
    ElementDraws,
    ElementArea,
    ElementAutomatic,
    ElementRule,
    ElementColumns
};

enum PickColumn
{
    PickThumbnail,
    PickName,
    PickDrawn,
    PickPlacement,
    PickAutomatic,
    PickArea,
    PickColumns
};

bool SameSignature(const vragent_signature& a, const vragent_signature& b)
{
    return a.kind == b.kind && a.after_3d == b.after_3d && a.texture == b.texture && a.combiner == b.combiner;
}

QString Hex(uint64_t value, int digits)
{
    return QString("%1").arg(value, digits, 16, QChar('0')).toUpper();
}

QString KindName(int kind)
{
    switch (kind)
    {
    case VRAGENT_KIND_SCENE:
        return QObject::tr("3D scene");
    case VRAGENT_KIND_INSET:
        return QObject::tr("3D inset");
    case VRAGENT_KIND_FLAT:
        return QObject::tr("Flat triangles");
    case VRAGENT_KIND_TEXRECT:
        return QObject::tr("Texture rectangle");
    case VRAGENT_KIND_FILLRECT:
        return QObject::tr("Fill rectangle");
    default:
        return QObject::tr("Unknown");
    }
}

QString PlacementName(int placement)
{
    switch (placement)
    {
    case VRAGENT_PLACE_AUTO:
        return QObject::tr("Auto");
    case VRAGENT_PLACE_SCENE:
        return QObject::tr("3D in the world");
    case VRAGENT_PLACE_SCREEN:
        return QObject::tr("Screen");
    case VRAGENT_PLACE_BACKGROUND:
        return QObject::tr("Background");
    case VRAGENT_PLACE_WHOLE_VIEW:
        return QObject::tr("Whole view");
    case VRAGENT_PLACE_HIDDEN:
        return QObject::tr("Hidden");
    case VRAGENT_PLACE_BACKDROP:
        return QObject::tr("Backdrop");
    default:
        return QString::number(placement);
    }
}

QString MatchName(int match)
{
    switch (match)
    {
    case VRAGENT_MATCH_TEXTURE:
        return QObject::tr("its texture");
    case VRAGENT_MATCH_COMBINER:
        return QObject::tr("its combiner");
    default:
        return QObject::tr("its texture and combiner");
    }
}

QString DepthText(int depth)
{
    switch (depth)
    {
    case VRAGENT_DEPTH_ON:
        return QObject::tr(", draws comparing depth only");
    case VRAGENT_DEPTH_OFF:
        return QObject::tr(", draws not comparing depth only");
    default:
        return QString();
    }
}

QString DrawnText(const vragent_signature& signature)
{
    // a 3D scene draw is the 3D itself: GLideN64 always counts it after the 3D
    if (signature.kind == VRAGENT_KIND_SCENE)
    {
        return QObject::tr("In the 3D");
    }
    return signature.after_3d != 0 ? QObject::tr("After the 3D") : QObject::tr("Before the 3D");
}

QString FormatName(uint32_t format, uint32_t bits)
{
    static const char* const names[] = {"RGBA", "YUV", "CI", "IA", "I"};
    const QString name = format < 5 ? names[format] : QString::number(format);
    return name + QString::number(4u << std::min(bits, 3u));
}

QString TextureText(const vragent_signature& signature, const vragent_element* element)
{
    if (signature.kind == VRAGENT_KIND_FILLRECT)
    {
        return QObject::tr("fill colour %1").arg(Hex(signature.combiner & 0xFFFFFFFFu, 8));
    }
    if (signature.texture == 0)
    {
        return QObject::tr("no texture");
    }
    if (element == nullptr)
    {
        return QObject::tr("texture %1").arg(Hex(signature.texture, 16));
    }
    if (element->tex_frame_buffer != 0)
    {
        return QObject::tr("a frame buffer drawn by the game");
    }
    return QString("%1×%2 %3").arg(element->tex_width).arg(element->tex_height)
        .arg(FormatName(element->tex_format, element->tex_bits));
}

QString AreaText(const float bounds[4])
{
    return QString("%1, %2 – %3, %4  (%5×%6)")
        .arg(bounds[0], 0, 'f', 0)
        .arg(bounds[1], 0, 'f', 0)
        .arg(bounds[2], 0, 'f', 0)
        .arg(bounds[3], 0, 'f', 0)
        .arg(bounds[2] - bounds[0], 0, 'f', 0)
        .arg(bounds[3] - bounds[1], 0, 'f', 0);
}

QString RuleText(const vragent_element& element)
{
    if (element.rule == VRAGENT_PLACE_AUTO)
    {
        return QString();
    }
    QString text = PlacementName(element.rule);
    if (element.rule_exact == 0)
    {
        text += QObject::tr(" (a broader rule)");
    }
    if (element.rule_session != 0)
    {
        text += QObject::tr(" (unsaved)");
    }
    return text;
}

const vragent_element* FindElement(const VR::SelectorState& state, const vragent_signature& signature)
{
    for (const vragent_element& element : state.elements)
    {
        if (SameSignature(element.signature, signature))
        {
            return &element;
        }
    }
    return nullptr;
}

// sets a cell's text, making the item when there is none, and only when it changed
QTableWidgetItem* SetCell(QTableWidget* table, int row, int column, const QString& text,
                          const QString& toolTip = QString())
{
    QTableWidgetItem* item = table->item(row, column);
    if (item == nullptr)
    {
        item = new QTableWidgetItem();
        table->setItem(row, column, item);
    }
    if (item->text() != text)
    {
        item->setText(text);
    }
    if (item->toolTip() != toolTip)
    {
        item->setToolTip(toolTip);
    }
    return item;
}

// a row's thumbnail, once it is fetched
void SetThumbnailCell(QTableWidget* table, int row, const QPixmap& pixmap)
{
    QTableWidgetItem* item = table->item(row, 0);
    if (item == nullptr)
    {
        item = new QTableWidgetItem();
        table->setItem(row, 0, item);
    }
    const qint64 key = pixmap.isNull() ? 0 : pixmap.cacheKey();
    if (item->data(Qt::UserRole).toLongLong() != key)
    {
        item->setIcon(pixmap.isNull() ? QIcon() : QIcon(pixmap));
        item->setData(Qt::UserRole, key);
    }
}

QTableWidget* MakeTable(QWidget* parent, const QStringList& headers)
{
    auto* table = new QTableWidget(0, static_cast<int>(headers.size()), parent);
    table->setHorizontalHeaderLabels(headers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setWordWrap(false);
    table->setAlternatingRowColors(true);
    table->verticalHeader()->setVisible(false);
    table->verticalHeader()->setDefaultSectionSize(ROW_THUMBNAIL + 4);
    table->setIconSize(QSize(ROW_THUMBNAIL, ROW_THUMBNAIL));
    table->horizontalHeader()->setStretchLastSection(true);
    table->setColumnWidth(0, ROW_THUMBNAIL + 10);
    return table;
}

int SelectedRow(QTableWidget* table)
{
    const QList<QTableWidgetSelectionRange> ranges = table->selectedRanges();
    return ranges.isEmpty() ? -1 : ranges.first().topRow();
}
} // namespace

// ---------------------------------------------------------------- EyePictureView

EyePictureView::EyePictureView(QWidget* parent) : QWidget(parent)
{
    this->setMinimumSize(320, 180);
    this->setCursor(Qt::CrossCursor);
    this->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

void EyePictureView::SetPicture(const QImage& image)
{
    this->image = image;
    this->update();
}

void EyePictureView::SetMarker(float u, float v)
{
    if (u == this->markerU && v == this->markerV)
    {
        return;
    }
    this->markerU = u;
    this->markerV = v;
    this->update();
}

QRect EyePictureView::imageRect() const
{
    if (this->image.isNull())
    {
        return QRect();
    }
    const QSize size = this->image.size().scaled(this->size(), Qt::KeepAspectRatio);
    return QRect(QPoint((this->width() - size.width()) / 2, (this->height() - size.height()) / 2), size);
}

void EyePictureView::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.fillRect(this->rect(), QColor(24, 24, 24));
    if (this->image.isNull())
    {
        painter.setPen(QColor(200, 200, 200));
        painter.drawText(this->rect().adjusted(12, 12, -12, -12), Qt::AlignCenter | Qt::TextWordWrap,
                         tr("Show Picture reads the left eye's picture. Then click a point of it to list the "
                            "elements under it, the top one first."));
        return;
    }
    const QRect target = this->imageRect();
    painter.setRenderHint(QPainter::SmoothPixmapTransform);
    painter.drawImage(target, this->image);
    if (this->markerU >= 0.0f && this->markerV >= 0.0f)
    {
        const QPointF point(target.x() + this->markerU * target.width(), target.y() + this->markerV * target.height());
        painter.setRenderHint(QPainter::Antialiasing);
        for (int pass = 0; pass < 2; pass++)
        {
            painter.setPen(QPen(pass == 0 ? QColor(0, 0, 0) : QColor(255, 80, 200), pass == 0 ? 4.0 : 2.0));
            painter.setBrush(Qt::NoBrush);
            painter.drawEllipse(point, 10.0, 10.0);
            painter.drawLine(point - QPointF(18, 0), point - QPointF(6, 0));
            painter.drawLine(point + QPointF(6, 0), point + QPointF(18, 0));
            painter.drawLine(point - QPointF(0, 18), point - QPointF(0, 6));
            painter.drawLine(point + QPointF(0, 6), point + QPointF(0, 18));
        }
    }
}

void EyePictureView::mousePressEvent(QMouseEvent* event)
{
    const QRect target = this->imageRect();
    const QPointF position = event->position();
    if (event->button() != Qt::LeftButton || target.isEmpty() || !QRectF(target).contains(position))
    {
        QWidget::mousePressEvent(event);
        return;
    }
    const float u = static_cast<float>((position.x() - target.x()) / target.width());
    const float v = static_cast<float>((position.y() - target.y()) / target.height());
    emit this->PointClicked(std::clamp(u, 0.0f, 1.0f), std::clamp(v, 0.0f, 1.0f));
}

// ---------------------------------------------------------------- the window

VRElementsWindow::VRElementsWindow(QWidget* parent) : QWidget(parent)
{
    this->setWindowTitle(tr("VR Elements"));
    this->setWindowFlags(Qt::Window);
    this->resize(1280, 800);

    auto* layout = new QVBoxLayout(this);
    this->statusLabel = new QLabel(this);
    this->statusLabel->setWordWrap(true);
    this->statusLabel->setTextFormat(Qt::RichText);
    this->statusLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(this->statusLabel);

    auto* splitter = new QSplitter(Qt::Horizontal, this);
    this->tabs = new QTabWidget(splitter);
    this->tabs->addTab(this->makeElementsTab(), tr("Elements"));
    this->tabs->addTab(this->makePickTab(), tr("Pick on Picture"));

    auto* scroll = new QScrollArea(splitter);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* right = new QWidget(scroll);
    auto* rightLayout = new QVBoxLayout(right);
    rightLayout->setContentsMargins(0, 0, 0, 0);
    rightLayout->addWidget(this->makeSelectedGroup());
    rightLayout->addWidget(this->makeSettingsGroup());
    rightLayout->addStretch(1);
    scroll->setWidget(right);

    splitter->addWidget(this->tabs);
    splitter->addWidget(scroll);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    splitter->setSizes({780, 480});
    layout->addWidget(splitter, 1);

    // the picture is read when its tab first shows
    connect(this->tabs, &QTabWidget::currentChanged, this, [this](int index) {
        if (index == 1 && !this->pictureView->HasPicture() && this->state.vr && !this->state.pictureBusy)
        {
            VR::ElementSelector::Get().RequestPicture();
        }
    });

    // names for UI Automation (tests)
    this->setObjectName("VRElementsWindow");
    const std::pair<QObject*, const char*> names[] = {
        {this->statusLabel, "statusLabel"},          {this->tabs, "tabs"},
        {this->showAllBox, "showAllBox"},            {this->highlightBox, "highlightBox"},
        {this->highlightCombo, "highlightCombo"},    {this->elementTable, "elementTable"},
        {this->elementsInfo, "elementsInfo"},        {this->pictureButton, "pictureButton"},
        {this->pickInfo, "pickInfo"},                {this->pictureView, "pictureView"},
        {this->pickTable, "pickTable"},              {this->selectedDetails, "selectedDetails"},
        {this->matchCombo, "matchCombo"},            {this->depthCombo, "depthCombo"},
        {this->ruleInfo, "ruleInfo"},                {this->backgroundCombo, "backgroundCombo"},
        {this->backgroundScaleSpin, "backgroundScaleSpin"}, {this->worldScaleSpin, "worldScaleSpin"},
        {this->settingsInfo, "settingsInfo"},
    };
    for (const auto& [object, name] : names)
    {
        object->setObjectName(name);
    }
    for (QAbstractButton* button : this->placementButtons->buttons())
    {
        button->setObjectName(QString("placement%1").arg(this->placementButtons->id(button)));
    }

    this->timer = new QTimer(this);
    this->timer->setInterval(250);
    connect(this->timer, &QTimer::timeout, this, &VRElementsWindow::refresh);
}

VRElementsWindow::~VRElementsWindow()
{
    if (this->acquired)
    {
        VR::ElementSelector::Get().Release();
        this->acquired = false;
    }
}

void VRElementsWindow::Open(void)
{
    if (this->isMinimized())
    {
        this->showNormal();
    }
    this->show();
    this->raise();
    this->activateWindow();
}

void VRElementsWindow::showEvent(QShowEvent* event)
{
    QWidget::showEvent(event);
    // a window restored from the taskbar kept its selector
    if (event->spontaneous() || this->acquired)
    {
        return;
    }
    this->acquired = VR::ElementSelector::Get().Acquire();
    if (this->acquired)
    {
        // the element picked here blinks in the headset
        VR::ElementSelector::Get().SetHighlightOn(true);
        this->optionsEdited = std::chrono::steady_clock::now();
        this->highlightBox->setChecked(true);
    }
    this->noticeSeen = false;
    this->timer->start();
    this->refresh();
}

void VRElementsWindow::hideEvent(QHideEvent* event)
{
    QWidget::hideEvent(event);
    // minimized, it keeps its selector
    if (event->spontaneous())
    {
        return;
    }
    this->timer->stop();
    if (this->acquired)
    {
        VR::ElementSelector::Get().Release();
        this->acquired = false;
    }
}

QWidget* VRElementsWindow::makeElementsTab(void)
{
    auto* tab = new QWidget(this);
    auto* layout = new QVBoxLayout(tab);

    auto* options = new QHBoxLayout();
    this->showAllBox = new QCheckBox(tr("Show 3D elements"), tab);
    this->showAllBox->setToolTip(tr("List the game's 3D scene too (the numpad picker steps through it as well)"));
    this->highlightBox = new QCheckBox(tr("Highlight in the headset:"), tab);
    this->highlightBox->setToolTip(tr("Show the selected element in the headset this way"));
    this->highlightCombo = new QComboBox(tab);
    this->highlightCombo->addItem(tr("Blink"), VRAGENT_HIGHLIGHT_BLINK);
    this->highlightCombo->addItem(tr("Hide it"), VRAGENT_HIGHLIGHT_HIDE);
    this->highlightCombo->addItem(tr("Only this one"), VRAGENT_HIGHLIGHT_ONLY);
    this->highlightCombo->setToolTip(tr("Blink: hidden 0.2 s every 0.6 s. Hide it: not drawn. Only this one: "
                                        "everything else is hidden."));
    this->elementsInfo = new QLabel(tab);
    options->addWidget(this->showAllBox);
    options->addSpacing(16);
    options->addWidget(this->highlightBox);
    options->addWidget(this->highlightCombo);
    options->addStretch(1);
    options->addWidget(this->elementsInfo);
    layout->addLayout(options);

    this->elementTable = MakeTable(tab, {QString(), tr("Element"), tr("Drawn"), tr("Draws"),
                                         tr("Area (N64 pixels)"), tr("Automatic"), tr("Rule")});
    this->elementTable->setColumnWidth(ElementName, 220);
    this->elementTable->setColumnWidth(ElementDrawn, 95);
    this->elementTable->setColumnWidth(ElementDraws, 45);
    this->elementTable->setColumnWidth(ElementArea, 170);
    this->elementTable->setColumnWidth(ElementAutomatic, 95);
    layout->addWidget(this->elementTable, 1);

    connect(this->showAllBox, &QCheckBox::clicked, this, [this](bool checked) {
        this->optionsEdited = std::chrono::steady_clock::now();
        VR::ElementSelector::Get().SetShowAll(checked);
        this->updateElements(this->state);
    });
    connect(this->highlightBox, &QCheckBox::clicked, this, [this](bool checked) {
        this->optionsEdited = std::chrono::steady_clock::now();
        VR::ElementSelector::Get().SetHighlightOn(checked);
    });
    connect(this->highlightCombo, &QComboBox::activated, this, [this](int) {
        this->optionsEdited = std::chrono::steady_clock::now();
        VR::ElementSelector::Get().SetHighlight(this->highlightCombo->currentData().toInt());
    });
    connect(this->elementTable, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = SelectedRow(this->elementTable);
        if (row >= 0 && row < static_cast<int>(this->elementRows.size()))
        {
            this->selectSignature(this->elementRows[row].element.signature);
        }
    });
    return tab;
}

QWidget* VRElementsWindow::makePickTab(void)
{
    auto* tab = new QWidget(this);
    auto* layout = new QVBoxLayout(tab);

    auto* top = new QHBoxLayout();
    this->pictureButton = new QPushButton(tr("Show Picture"), tab);
    this->pictureButton->setToolTip(tr("Read the left eye's picture again (a paused game steps a frame)"));
    this->pickInfo = new QLabel(tab);
    this->pickInfo->setWordWrap(true);
    top->addWidget(this->pictureButton);
    top->addWidget(this->pickInfo, 1);
    layout->addLayout(top);

    auto* splitter = new QSplitter(Qt::Vertical, tab);
    this->pictureView = new EyePictureView(splitter);
    this->pickTable = MakeTable(splitter, {QString(), tr("Element"), tr("Drawn"), tr("In the headset"),
                                           tr("Automatic"), tr("Area (N64 pixels)")});
    this->pickTable->setColumnWidth(PickName, 220);
    this->pickTable->setColumnWidth(PickDrawn, 95);
    this->pickTable->setColumnWidth(PickPlacement, 135);
    this->pickTable->setColumnWidth(PickAutomatic, 95);
    splitter->addWidget(this->pictureView);
    splitter->addWidget(this->pickTable);
    splitter->setStretchFactor(0, 3);
    splitter->setStretchFactor(1, 2);
    layout->addWidget(splitter, 1);

    connect(this->pictureButton, &QPushButton::clicked, this, [this] {
        VR::ElementSelector::Get().RequestPicture();
        this->pictureButton->setEnabled(false);
    });
    connect(this->pictureView, &EyePictureView::PointClicked, this, [this](float u, float v) {
        this->pictureView->SetMarker(u, v);
        this->pickAskedAfter = this->state.havePick ? this->state.pick.id : 0;
        this->picking = true;
        this->pickStarted = std::chrono::steady_clock::now();
        VR::ElementSelector::Get().Pick(0, u, v);
        this->updatePick(this->state);
    });
    connect(this->pickTable, &QTableWidget::itemSelectionChanged, this, [this] {
        const int row = SelectedRow(this->pickTable);
        if (row >= 0 && row < static_cast<int>(this->pickRows.size()))
        {
            this->selectSignature(this->pickRows[row]);
        }
    });
    return tab;
}

QWidget* VRElementsWindow::makeSelectedGroup(void)
{
    this->selectedGroup = new QGroupBox(tr("Selected element"), this);
    auto* layout = new QVBoxLayout(this->selectedGroup);

    auto* top = new QHBoxLayout();
    this->selectedThumbnail = new QLabel(this->selectedGroup);
    this->selectedThumbnail->setFixedSize(SELECTED_THUMBNAIL + 4, SELECTED_THUMBNAIL + 4);
    this->selectedThumbnail->setAlignment(Qt::AlignCenter);
    this->selectedThumbnail->setFrameShape(QFrame::StyledPanel);
    this->selectedDetails = new QLabel(this->selectedGroup);
    this->selectedDetails->setWordWrap(true);
    this->selectedDetails->setAlignment(Qt::AlignLeft | Qt::AlignTop);
    this->selectedDetails->setTextInteractionFlags(Qt::TextSelectableByMouse);
    top->addWidget(this->selectedThumbnail, 0, Qt::AlignTop);
    top->addWidget(this->selectedDetails, 1);
    layout->addLayout(top);

    layout->addWidget(new QLabel(tr("In the headset:"), this->selectedGroup));
    auto* grid = new QGridLayout();
    this->placementButtons = new QButtonGroup(this);
    this->placementButtons->setExclusive(true);
    const struct
    {
        int placement;
        QString text;
        QString toolTip;
    } placements[] = {
        {VRAGENT_PLACE_AUTO, tr("Auto"), tr("No rule: placed automatically (removes this element's rule)")},
        {VRAGENT_PLACE_SCREEN, tr("Screen"), tr("On the virtual screen, with the game's 2D")},
        {VRAGENT_PLACE_BACKGROUND, tr("Background"),
         tr("At infinity behind the 3D, with the background mode's fill around it (a sky)")},
        {VRAGENT_PLACE_BACKDROP, tr("Backdrop"),
         tr("At infinity behind the 3D, without the background mode's fill around it")},
        {VRAGENT_PLACE_WHOLE_VIEW, tr("Whole view"), tr("Over the eye's whole view, as the game drew it")},
        {VRAGENT_PLACE_HIDDEN, tr("Hidden"), tr("Not drawn")},
    };
    int index = 0;
    for (const auto& placement : placements)
    {
        auto* button = new QPushButton(placement.text, this->selectedGroup);
        button->setCheckable(true);
        button->setToolTip(placement.toolTip);
        this->placementButtons->addButton(button, placement.placement);
        grid->addWidget(button, index / 3, index % 3);
        index++;
    }
    layout->addLayout(grid);

    auto* form = new QFormLayout();
    this->matchCombo = new QComboBox(this->selectedGroup);
    this->matchCombo->addItem(tr("Texture and combiner"), VRAGENT_MATCH_TEXTURE_COMBINER);
    this->matchCombo->addItem(tr("Texture"), VRAGENT_MATCH_TEXTURE);
    this->matchCombo->addItem(tr("Combiner"), VRAGENT_MATCH_COMBINER);
    this->matchCombo->setToolTip(tr("The draws its rule applies to: those with this texture and combiner, this "
                                    "texture, or this combiner (of the same kind, before or after the 3D)"));
    this->depthCombo = new QComboBox(this->selectedGroup);
    this->depthCombo->addItem(tr("Any draw"), VRAGENT_DEPTH_ANY);
    this->depthCombo->addItem(tr("Draws comparing depth"), VRAGENT_DEPTH_ON);
    this->depthCombo->addItem(tr("Draws not comparing depth"), VRAGENT_DEPTH_OFF);
    this->depthCombo->setToolTip(tr("Only the draws that compare depth, or only those that don't (when two "
                                    "elements share a texture or combiner)"));
    form->addRow(tr("Rule matches:"), this->matchCombo);
    form->addRow(tr("Depth:"), this->depthCombo);
    layout->addLayout(form);

    this->ruleInfo = new QLabel(this->selectedGroup);
    this->ruleInfo->setWordWrap(true);
    layout->addWidget(this->ruleInfo);

    connect(this->placementButtons, &QButtonGroup::idClicked, this, &VRElementsWindow::setPlacement);
    connect(this->matchCombo, &QComboBox::activated, this,
            [this](int) { this->setMatch(this->matchCombo->currentData().toInt()); });
    connect(this->depthCombo, &QComboBox::activated, this,
            [this](int) { this->setDepth(this->depthCombo->currentData().toInt()); });
    return this->selectedGroup;
}

QWidget* VRElementsWindow::makeSettingsGroup(void)
{
    this->settingsGroup = new QGroupBox(tr("This game's VR settings"), this);
    auto* form = new QFormLayout(this->settingsGroup);

    this->backgroundCombo = new QComboBox(this->settingsGroup);
    const struct
    {
        int mode;
        QString text;
        QString toolTip;
    } modes[] = {
        {VRAGENT_BACKGROUND_BLACK, tr("Black"), tr("Nothing around the background")},
        {VRAGENT_BACKGROUND_FILL, tr("Fill"), tr("The background's mean colour around it")},
        {VRAGENT_BACKGROUND_SCALE, tr("Scale"), tr("The background larger (its size below)")},
        {VRAGENT_BACKGROUND_STRETCH, tr("Stretch"), tr("The background's edges drawn out")},
        {VRAGENT_BACKGROUND_SPHERE, tr("Sphere"), tr("A dome continuing the background's rows")},
        {VRAGENT_BACKGROUND_TILE, tr("Tile"),
         tr("A background that repeats (a tiled sky) continued all around; else Sphere")},
    };
    for (const auto& mode : modes)
    {
        this->backgroundCombo->addItem(mode.text, mode.mode);
        this->backgroundCombo->setItemData(this->backgroundCombo->count() - 1, mode.toolTip, Qt::ToolTipRole);
    }
    this->backgroundScaleSpin = new QDoubleSpinBox(this->settingsGroup);
    this->backgroundScaleSpin->setRange(1.0, 8.0);
    this->backgroundScaleSpin->setDecimals(2);
    this->backgroundScaleSpin->setSingleStep(0.1);
    this->backgroundScaleSpin->setPrefix(QStringLiteral("×"));
    this->backgroundScaleSpin->setKeyboardTracking(false);
    this->worldScaleSpin = new QDoubleSpinBox(this->settingsGroup);
    this->worldScaleSpin->setRange(0.0, 100000.0);
    this->worldScaleSpin->setDecimals(2);
    this->worldScaleSpin->setStepType(QAbstractSpinBox::AdaptiveDecimalStepType);
    this->worldScaleSpin->setSuffix(tr(" units/m"));
    this->worldScaleSpin->setKeyboardTracking(false);
    this->worldScaleSpin->setToolTip(tr("Game units per metre: more makes the world smaller. 0: the VR settings' "
                                        "value."));
    this->settingsInfo = new QLabel(this->settingsGroup);
    this->settingsInfo->setWordWrap(true);

    form->addRow(tr("Background:"), this->backgroundCombo);
    form->addRow(tr("Background size:"), this->backgroundScaleSpin);
    form->addRow(tr("World scale:"), this->worldScaleSpin);
    form->addRow(this->settingsInfo);

    connect(this->backgroundCombo, &QComboBox::activated, this, [this](int) { this->applySettings(); });
    connect(this->backgroundScaleSpin, &QDoubleSpinBox::valueChanged, this, [this](double) { this->applySettings(); });
    connect(this->worldScaleSpin, &QDoubleSpinBox::valueChanged, this, [this](double) { this->applySettings(); });
    return this->settingsGroup;
}

// ---------------------------------------------------------------- refresh

void VRElementsWindow::refresh(void)
{
    this->state = VR::ElementSelector::Get().GetState();
    if (this->state.rom != this->currentRom)
    {
        // another game's textures
        this->currentRom = this->state.rom;
        this->thumbnails.clear();
        this->elementRows.clear();
    }

    const auto now = std::chrono::steady_clock::now();
    if (now - this->selectionEdited > EDIT_GRACE)
    {
        this->haveSelection = (this->state.pickerState.flags & VRAGENT_PICKER_SELECTION) != 0;
        if (this->haveSelection)
        {
            this->selected = this->state.pickerState.selected;
        }
    }

    this->updateStatus(this->state);
    this->updateOptions(this->state);
    this->updateElements(this->state);
    this->updatePick(this->state);
    this->updateSelected(this->state);
    this->updateSettings(this->state);
}

void VRElementsWindow::updateStatus(const VR::SelectorState& state)
{
    QString text;
    if (!this->acquired)
    {
        text = tr("The emulator core can't run the video plugin's picker (it has no agent tick).");
    }
    else if (!state.game)
    {
        text = tr("Start a game: its elements are listed while it runs in VR.");
    }
    else if (state.revision == 0)
    {
        text = tr("Reading the game's elements…");
    }
    else if (!state.picker)
    {
        text = tr("The video plugin has no element picker: GLideN64-VR is needed.");
    }
    else if (!state.vr && state.elements.empty())
    {
        text = tr("The game's elements are listed while it runs in VR: the headset doesn't show it now.");
    }
    else
    {
        text = QString::fromStdString(state.rom).toHtmlEscaped();
        if (!state.vr)
        {
            text += tr(" — the headset doesn't show the game now: the list is its last frame in VR");
        }
        if (state.rulesPath.empty())
        {
            text += tr(" — its rules can't be saved (no rules file)");
        }
        else
        {
            text += tr(" — rules: %1").arg(QString::fromStdString(state.rulesPath).toHtmlEscaped());
        }
    }

    // GLideN64's notices (a numpad key's change, an issue report), which it no longer draws in the eyes
    const auto now = std::chrono::steady_clock::now();
    if (state.picker && state.pickerState.notice_serial != this->noticeSerial)
    {
        this->noticeSerial = state.pickerState.notice_serial;
        if (this->noticeSeen && state.pickerState.notice[0] != 0)
        {
            this->notice = QString::fromUtf8(state.pickerState.notice);
            const auto duration = std::chrono::milliseconds(std::max<uint32_t>(state.pickerState.notice_ms, 3000));
            this->noticeUntil = now + duration;
        }
    }
    if (state.picker)
    {
        this->noticeSeen = true;
    }
    if (now < this->noticeUntil && !this->notice.isEmpty())
    {
        text += "<br>" + tr("Headset: %1").arg(this->notice.toHtmlEscaped());
    }
    if (!state.error.empty())
    {
        text += QString("<br><span style=\"color:#d33\">%1</span>")
                    .arg(QString::fromStdString(state.error).toHtmlEscaped());
    }
    if (this->statusLabel->text() != text)
    {
        this->statusLabel->setText(text);
    }

    const bool on = state.picker;
    this->tabs->setEnabled(on);
    this->settingsGroup->setEnabled(on && state.haveSettings);
}

void VRElementsWindow::updateOptions(const VR::SelectorState& state)
{
    if (!state.picker || std::chrono::steady_clock::now() - this->optionsEdited < EDIT_GRACE)
    {
        return;
    }
    const QSignalBlocker allBlocker(this->showAllBox);
    const QSignalBlocker onBlocker(this->highlightBox);
    const QSignalBlocker highlightBlocker(this->highlightCombo);
    this->showAllBox->setChecked((state.pickerState.flags & VRAGENT_PICKER_ALL) != 0);
    this->highlightBox->setChecked((state.pickerState.flags & VRAGENT_PICKER_ON) != 0);
    this->highlightCombo->setCurrentIndex(this->highlightCombo->findData(state.pickerState.highlight));
}

QPixmap VRElementsWindow::thumbnail(const vragent_signature& signature, int size)
{
    if (signature.texture == 0)
    {
        return QPixmap();
    }
    std::shared_ptr<const VR::Thumbnail> source = VR::ElementSelector::Get().GetThumbnail(signature.texture);
    if (source == nullptr || source->width == 0 || source->height == 0 ||
        source->rgba.size() < static_cast<size_t>(source->width) * source->height * 4)
    {
        return QPixmap();
    }
    const auto key = std::make_pair(signature.texture, size);
    const auto found = this->thumbnails.find(key);
    if (found != this->thumbnails.end() && found->second.source == source)
    {
        return found->second.pixmap;
    }

    const QImage image(source->rgba.data(), static_cast<int>(source->width), static_cast<int>(source->height),
                       static_cast<qsizetype>(source->width) * 4, QImage::Format_RGBA8888);
    QSize fit = image.size().scaled(size, size, Qt::KeepAspectRatio);
    // a strip (a sky's 64x1 gradient) is stretched to a band at most 4:1, or it shows as a line
    const int thinnest = std::max(1, size / 4);
    fit = QSize(std::max(fit.width(), thinnest), std::max(fit.height(), thinnest));
    const bool larger = fit.width() > image.width() || fit.height() > image.height();
    const QImage fitted = image.scaled(fit, Qt::IgnoreAspectRatio,
                                       larger ? Qt::FastTransformation : Qt::SmoothTransformation);
    QPixmap pixmap(size, size);
    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    const QRect target((size - fitted.width()) / 2, (size - fitted.height()) / 2, fitted.width(), fitted.height());
    // a checkerboard shows the texture's alpha
    const int cell = std::max(4, size / 12);
    for (int y = target.top(); y <= target.bottom(); y += cell)
    {
        for (int x = target.left(); x <= target.right(); x += cell)
        {
            const bool dark = (((x - target.left()) / cell) + ((y - target.top()) / cell)) % 2 != 0;
            painter.fillRect(QRect(x, y, cell, cell).intersected(target), dark ? QColor(96, 96, 96) : QColor(160, 160, 160));
        }
    }
    painter.drawImage(target.topLeft(), fitted);
    painter.end();
    this->thumbnails[key] = CachedThumbnail{source, pixmap};
    return pixmap;
}

void VRElementsWindow::updateElements(const VR::SelectorState& state)
{
    // The rows stay where they are while the game runs (animated sprites change their element every few
    // frames): an element new in the frame is inserted after the one drawn before it, and one gone
    // from the frame stays, greyed, for ROW_HOLD before its row goes.
    std::vector<const vragent_element*> frame;
    const bool all = this->showAllBox->isChecked();
    for (const vragent_element& element : state.elements)
    {
        if (all || element.signature.kind != VRAGENT_KIND_SCENE)
        {
            frame.push_back(&element);
        }
    }

    const auto now = std::chrono::steady_clock::now();
    bool changed = false;
    std::vector<bool> placed(frame.size(), false);
    for (ElementRow& row : this->elementRows)
    {
        row.present = false;
        for (size_t i = 0; i < frame.size(); i++)
        {
            if (!placed[i] && SameSignature(frame[i]->signature, row.element.signature))
            {
                row.element = *frame[i];
                row.present = true;
                row.lastSeen = now;
                placed[i] = true;
                break;
            }
        }
    }
    const size_t before = this->elementRows.size();
    this->elementRows.erase(std::remove_if(this->elementRows.begin(), this->elementRows.end(),
                                           [this, all, now](const ElementRow& row) {
                                               if (row.present)
                                               {
                                                   return false;
                                               }
                                               const bool selected =
                                                   this->haveSelection && SameSignature(row.element.signature, this->selected);
                                               return (!all && row.element.signature.kind == VRAGENT_KIND_SCENE) ||
                                                      (!selected && now - row.lastSeen > ROW_HOLD);
                                           }),
                            this->elementRows.end());
    changed = this->elementRows.size() != before;
    for (size_t i = 0; i < frame.size(); i++)
    {
        if (placed[i])
        {
            continue;
        }
        // after the row of the nearest element drawn before it
        size_t at = 0;
        for (size_t previous = i; previous-- > 0;)
        {
            const auto found = std::find_if(this->elementRows.begin(), this->elementRows.end(),
                                            [&](const ElementRow& row) {
                                                return SameSignature(row.element.signature, frame[previous]->signature);
                                            });
            if (found != this->elementRows.end())
            {
                at = static_cast<size_t>(found - this->elementRows.begin()) + 1;
                break;
            }
        }
        this->elementRows.insert(this->elementRows.begin() + static_cast<std::ptrdiff_t>(at),
                                 ElementRow{*frame[i], true, now});
        changed = true;
    }

    const QSignalBlocker blocker(this->elementTable);
    if (changed || this->elementTable->rowCount() != static_cast<int>(this->elementRows.size()))
    {
        // new rows, at the same scroll position
        const int scroll = this->elementTable->verticalScrollBar()->value();
        this->elementTable->clearContents();
        this->elementTable->setRowCount(static_cast<int>(this->elementRows.size()));
        this->elementTable->verticalScrollBar()->setValue(scroll);
    }

    int selectedRow = -1;
    const QBrush normal = this->elementTable->palette().brush(QPalette::Active, QPalette::Text);
    const QBrush gone = this->elementTable->palette().brush(QPalette::Disabled, QPalette::Text);
    for (int row = 0; row < static_cast<int>(this->elementRows.size()); row++)
    {
        const ElementRow& entry = this->elementRows[row];
        const vragent_element& element = entry.element;
        const vragent_signature& signature = element.signature;
        SetThumbnailCell(this->elementTable, row, this->thumbnail(signature, ROW_THUMBNAIL));
        const QString key = tr("texture %1, combiner %2").arg(Hex(signature.texture, 16), Hex(signature.combiner, 16));
        SetCell(this->elementTable, row, ElementName,
                KindName(signature.kind) + ", " + TextureText(signature, &element),
                entry.present ? key : key + "\n" + tr("Not in the last frame"));
        SetCell(this->elementTable, row, ElementDrawn, DrawnText(signature));
        SetCell(this->elementTable, row, ElementDraws, entry.present ? QString::number(element.draws) : QString("–"));
        SetCell(this->elementTable, row, ElementArea, AreaText(element.bounds));
        SetCell(this->elementTable, row, ElementAutomatic, PlacementName(element.automatic));
        SetCell(this->elementTable, row, ElementRule, RuleText(element),
                element.rule != VRAGENT_PLACE_AUTO ? tr("Matches %1%2").arg(MatchName(element.rule_match),
                                                                            DepthText(element.rule_depth))
                                                   : QString());
        for (int column = ElementName; column < ElementColumns; column++)
        {
            QTableWidgetItem* item = this->elementTable->item(row, column);
            const QBrush& brush = entry.present ? normal : gone;
            if (item != nullptr && item->foreground() != brush)
            {
                item->setForeground(brush);
            }
        }
        if (this->haveSelection && SameSignature(signature, this->selected))
        {
            selectedRow = row;
        }
    }

    const int current = SelectedRow(this->elementTable);
    if (current != selectedRow)
    {
        if (selectedRow >= 0)
        {
            this->elementTable->selectRow(selectedRow);
            // picked elsewhere (the numpad, a pick): show it
            if (std::chrono::steady_clock::now() - this->selectionEdited > EDIT_GRACE)
            {
                this->elementTable->scrollToItem(this->elementTable->item(selectedRow, ElementName));
            }
        }
        else
        {
            this->elementTable->clearSelection();
        }
    }

    QString info;
    if (state.picker)
    {
        info = tr("%1 elements in the last frame, %2 listed").arg(state.elements.size()).arg(frame.size());
    }
    if (this->elementsInfo->text() != info)
    {
        this->elementsInfo->setText(info);
    }
}

void VRElementsWindow::updatePick(const VR::SelectorState& state)
{
    if (state.picture != this->shownPicture)
    {
        this->shownPicture = state.picture;
        if (state.picture != nullptr && state.picture->width > 0 && state.picture->height > 0 &&
            state.picture->rgb.size() >= static_cast<size_t>(state.picture->width) * state.picture->height * 3)
        {
            const QImage image(state.picture->rgb.data(), state.picture->width, state.picture->height,
                               static_cast<qsizetype>(state.picture->width) * 3, QImage::Format_RGB888);
            this->pictureView->SetPicture(image.copy());
        }
    }
    this->pictureButton->setEnabled(state.vr && !state.pictureBusy);
    this->pictureButton->setText(state.pictureBusy ? tr("Reading the picture…") : tr("Show Picture"));

    const auto now = std::chrono::steady_clock::now();
    if (this->picking)
    {
        if (state.havePick && state.pick.id != this->pickAskedAfter && state.pick.state != VRAGENT_PICK_WAITING)
        {
            this->picking = false;
        }
        else if (now - this->pickStarted > 5s)
        {
            this->picking = false;
        }
    }

    QString info;
    if (this->picking)
    {
        info = tr("Picking: the point is read in the next picture of the headset…");
    }
    else if (!state.havePick)
    {
        info = tr("Click a point of the picture to list the elements under it, the top one first.");
    }
    else if (state.pick.state == VRAGENT_PICK_WAITING)
    {
        info = tr("Picking: the point is read in the next picture of the headset…");
    }
    else if (state.pick.state == VRAGENT_PICK_NO_PICTURE)
    {
        info = tr("No picture to pick in: the headset must show the game in 3D (not on the virtual screen).");
    }
    else
    {
        info = tr("%1 elements under the point (%2, %3 in N64 pixels) of %4 draws, top first. The pick took %5 ms.")
                   .arg(state.pickDraws.size())
                   .arg(state.pick.x, 0, 'f', 0)
                   .arg(state.pick.y, 0, 'f', 0)
                   .arg(state.pick.draws)
                   .arg(state.pick.microseconds / 1000.0, 0, 'f', 1);
    }
    if (this->pickInfo->text() != info)
    {
        this->pickInfo->setText(info);
    }
    if (!this->picking && state.havePick && state.pick.state == VRAGENT_PICK_DONE && state.pick.eye == 0)
    {
        this->pictureView->SetMarker(state.pick.u, state.pick.v);
    }

    // the pick's elements, kept while the next one is read
    if (this->picking || !state.havePick || state.pick.state == VRAGENT_PICK_WAITING)
    {
        return;
    }
    const std::vector<vragent_pick_draw>& draws = state.pickDraws;
    const QSignalBlocker blocker(this->pickTable);
    bool same = draws.size() == this->pickRows.size();
    for (size_t i = 0; same && i < draws.size(); i++)
    {
        same = SameSignature(draws[i].signature, this->pickRows[i]);
    }
    if (!same)
    {
        this->pickTable->clearContents();
        this->pickTable->setRowCount(static_cast<int>(draws.size()));
        this->pickRows.clear();
        for (const vragent_pick_draw& draw : draws)
        {
            this->pickRows.push_back(draw.signature);
        }
    }
    int selectedRow = -1;
    for (int row = 0; row < static_cast<int>(draws.size()); row++)
    {
        const vragent_pick_draw& draw = draws[row];
        const vragent_element* element = FindElement(state, draw.signature);
        SetThumbnailCell(this->pickTable, row, this->thumbnail(draw.signature, ROW_THUMBNAIL));
        SetCell(this->pickTable, row, PickName, KindName(draw.signature.kind) + ", " + TextureText(draw.signature, element),
                tr("texture %1, combiner %2").arg(Hex(draw.signature.texture, 16), Hex(draw.signature.combiner, 16)));
        SetCell(this->pickTable, row, PickDrawn, DrawnText(draw.signature));
        SetCell(this->pickTable, row, PickPlacement,
                PlacementName(draw.placement) + (draw.warped != 0 ? tr(", warped") : QString()),
                draw.warped != 0 ? tr("Its colour reached the point through the background's warp (the background "
                                      "drawn back at infinity)")
                                 : QString());
        SetCell(this->pickTable, row, PickAutomatic, PlacementName(draw.automatic));
        SetCell(this->pickTable, row, PickArea, AreaText(draw.bounds));
        if (this->haveSelection && SameSignature(draw.signature, this->selected))
        {
            selectedRow = row;
        }
    }
    if (SelectedRow(this->pickTable) != selectedRow)
    {
        if (selectedRow >= 0)
        {
            this->pickTable->selectRow(selectedRow);
        }
        else
        {
            this->pickTable->clearSelection();
        }
    }
}

void VRElementsWindow::updateSelected(const VR::SelectorState& state)
{
    this->selectedGroup->setEnabled(state.picker && this->haveSelection);
    const vragent_element* element = this->haveSelection ? FindElement(state, this->selected) : nullptr;

    QPixmap pixmap = this->haveSelection ? this->thumbnail(this->selected, SELECTED_THUMBNAIL) : QPixmap();
    const qint64 pixmapKey = pixmap.isNull() ? 0 : pixmap.cacheKey();
    if (this->selectedThumbnail->property("key").toLongLong() != pixmapKey)
    {
        this->selectedThumbnail->setPixmap(pixmap);
        this->selectedThumbnail->setProperty("key", pixmapKey);
    }

    QString details;
    if (!this->haveSelection)
    {
        details = tr("Select an element in the list, or pick one on the picture.");
    }
    else
    {
        const vragent_signature& signature = this->selected;
        details = KindName(signature.kind);
        if (signature.kind != VRAGENT_KIND_SCENE)
        {
            details += ", " + (signature.after_3d != 0 ? tr("drawn after the 3D") : tr("drawn before the 3D"));
        }
        details += "\n";
        details += tr("Texture: %1").arg(TextureText(signature, element)) + "\n";
        if (signature.texture != 0)
        {
            details += tr("Texture key: %1").arg(Hex(signature.texture, 16)) + "\n";
        }
        if (element != nullptr && element->tex_address != 0)
        {
            details += tr("Texture address: %1").arg(Hex(element->tex_address, 8)) + "\n";
        }
        details += tr("Combiner: %1").arg(Hex(signature.combiner, 16)) + "\n";
        if (element != nullptr)
        {
            details += tr("Drawn %n time(s) in the last frame", "", static_cast<int>(element->draws)) + "\n";
            details += tr("Area: %1").arg(AreaText(element->bounds)) + "\n";
            details += (element->depth_compare != 0 ? tr("Compares depth") : tr("Doesn't compare depth")) + "\n";
            details += tr("Automatic placement: %1").arg(PlacementName(element->automatic));
        }
        else
        {
            details += tr("Not drawn in the last frame.");
        }
    }
    if (this->selectedDetails->text() != details)
    {
        this->selectedDetails->setText(details);
    }

    QString rule;
    if (this->haveSelection && element == nullptr)
    {
        rule = tr("Its rule shows while it is drawn.");
    }
    else if (element != nullptr && element->rule == VRAGENT_PLACE_AUTO)
    {
        rule = tr("No rule: placed automatically (%1).").arg(PlacementName(element->automatic));
    }
    else if (element != nullptr && element->rule_exact != 0)
    {
        rule = tr("Its rule: %1, for the draws with %2%3%4.")
                   .arg(PlacementName(element->rule), MatchName(element->rule_match), DepthText(element->rule_depth),
                        element->rule_session != 0 ? tr(" (an unsaved agent edit)") : tr(", saved"));
    }
    else if (element != nullptr)
    {
        rule = tr("A broader rule places it: %1 (the draws with %2%3). A placement here adds a rule for this element.")
                   .arg(PlacementName(element->rule), MatchName(element->rule_match), DepthText(element->rule_depth));
    }
    if (this->ruleInfo->text() != rule)
    {
        this->ruleInfo->setText(rule);
    }

    if (std::chrono::steady_clock::now() - this->ruleEdited < EDIT_GRACE)
    {
        return;
    }
    // the placement buttons show its own rule, or Auto without one
    int placement = -1;
    if (element != nullptr)
    {
        placement = element->rule_exact != 0 ? element->rule : VRAGENT_PLACE_AUTO;
    }
    QAbstractButton* button = placement >= 0 ? this->placementButtons->button(placement) : nullptr;
    if (button != nullptr)
    {
        if (!button->isChecked())
        {
            button->setChecked(true);
        }
    }
    else if (this->placementButtons->checkedButton() != nullptr)
    {
        this->placementButtons->setExclusive(false);
        this->placementButtons->checkedButton()->setChecked(false);
        this->placementButtons->setExclusive(true);
    }

    const bool exact = element != nullptr && element->rule_exact != 0 && element->rule != VRAGENT_PLACE_AUTO;
    const int match = exact ? element->rule_match : state.pickerState.match;
    const int depth = exact ? element->rule_depth : this->newRuleDepth;
    const QSignalBlocker matchBlocker(this->matchCombo);
    const QSignalBlocker depthBlocker(this->depthCombo);
    this->matchCombo->setCurrentIndex(this->matchCombo->findData(match));
    this->depthCombo->setCurrentIndex(this->depthCombo->findData(depth));
}

void VRElementsWindow::updateSettings(const VR::SelectorState& state)
{
    if (!state.haveSettings || std::chrono::steady_clock::now() - this->settingsEdited < EDIT_GRACE)
    {
        return;
    }
    const vragent_game_settings& settings = state.settings;
    const QSignalBlocker modeBlocker(this->backgroundCombo);
    const QSignalBlocker scaleBlocker(this->backgroundScaleSpin);
    const QSignalBlocker worldBlocker(this->worldScaleSpin);
    this->backgroundCombo->setCurrentIndex(this->backgroundCombo->findData(settings.background_mode));
    // not while it is typed in
    if (!this->backgroundScaleSpin->hasFocus())
    {
        this->backgroundScaleSpin->setValue(settings.background_scale);
    }
    this->worldScaleSpin->setSpecialValueText(
        tr("Default (%1 units/m)").arg(settings.configured_units_per_meter, 0, 'g', 4));
    if (!this->worldScaleSpin->hasFocus())
    {
        this->worldScaleSpin->setValue(settings.units_per_meter);
    }

    QString info;
    switch (settings.stored)
    {
    case VRAGENT_STORED_CONFIG:
        info = tr("Saved in this game's settings, where its flat mode and camera are (Settings > VR for the game).");
        break;
    case VRAGENT_STORED_TEST_FILE:
        info = tr("Saved in the test rules file's [Game] section.");
        break;
    default:
        info = tr("For this session only: the game has no settings section.");
        break;
    }
    if (this->settingsInfo->text() != info)
    {
        this->settingsInfo->setText(info);
    }
}

// ---------------------------------------------------------------- changes

void VRElementsWindow::selectSignature(const vragent_signature& signature)
{
    if (this->haveSelection && SameSignature(signature, this->selected))
    {
        return;
    }
    this->haveSelection = true;
    this->selected = signature;
    this->selectionEdited = std::chrono::steady_clock::now();
    this->ruleEdited = std::chrono::steady_clock::time_point{};
    VR::ElementSelector::Get().Select(signature);
    this->updateElements(this->state);
    this->updateSelected(this->state);
}

void VRElementsWindow::setPlacement(int placement)
{
    if (!this->haveSelection)
    {
        return;
    }
    this->ruleEdited = std::chrono::steady_clock::now();
    VR::ElementSelector::Get().SetRule(this->selected, this->matchCombo->currentData().toInt(), placement,
                                       placement == VRAGENT_PLACE_AUTO ? VRAGENT_DEPTH_ANY
                                                                       : this->depthCombo->currentData().toInt());
}

void VRElementsWindow::setMatch(int match)
{
    if (!this->haveSelection)
    {
        return;
    }
    this->ruleEdited = std::chrono::steady_clock::now();
    VR::ElementSelector::Get().SetMatch(match);
    const vragent_element* element = FindElement(this->state, this->selected);
    if (element != nullptr && element->rule_exact != 0 && element->rule != VRAGENT_PLACE_AUTO)
    {
        VR::ElementSelector::Get().SetRule(this->selected, match, element->rule, element->rule_depth);
    }
}

void VRElementsWindow::setDepth(int depth)
{
    if (!this->haveSelection)
    {
        return;
    }
    this->ruleEdited = std::chrono::steady_clock::now();
    this->newRuleDepth = depth;
    const vragent_element* element = FindElement(this->state, this->selected);
    if (element != nullptr && element->rule_exact != 0 && element->rule != VRAGENT_PLACE_AUTO)
    {
        VR::ElementSelector::Get().SetRule(this->selected, element->rule_match, element->rule, depth);
    }
}

void VRElementsWindow::applySettings(void)
{
    this->settingsEdited = std::chrono::steady_clock::now();
    VR::ElementSelector::Get().SetGameSettings(this->backgroundCombo->currentData().toInt(),
                                               static_cast<float>(this->backgroundScaleSpin->value()),
                                               static_cast<float>(this->worldScaleSpin->value()));
}
