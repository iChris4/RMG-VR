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
#include "ReportImageView.hpp"

#include <QKeyEvent>
#include <QLineF>
#include <QMouseEvent>
#include <QPainter>

#include <algorithm>

using namespace UserInterface::Dialog;

namespace
{
constexpr double PIN_RADIUS = 11.0;
// a press that moves less than this is a click, not a box
constexpr double DRAG_THRESHOLD = 6.0;
const QColor PIN_COLOR(255, 230, 0);
const QColor SELECTED_COLOR(255, 80, 255);
} // namespace

ReportImageView::ReportImageView(QWidget* parent) : QWidget(parent)
{
    this->setMouseTracking(true);
    this->setMinimumSize(320, 240);
    this->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    this->setCursor(Qt::CrossCursor);
    // the arrow keys switch the picture once it has been clicked
    this->setFocusPolicy(Qt::StrongFocus);
}

void ReportImageView::SetImage(QImage image)
{
    this->image = std::move(image);
    this->update();
}

void ReportImageView::SetPlaceholder(QString text)
{
    this->placeholder = std::move(text);
    this->update();
}

void ReportImageView::SetPins(std::vector<ViewPin> pins, int selectedNumber)
{
    this->pins = std::move(pins);
    this->selected = selectedNumber;
    this->update();
}

void ReportImageView::SetHighlight(QImage highlight)
{
    this->highlight = std::move(highlight);
    this->update();
}

QSize ReportImageView::sizeHint() const
{
    return QSize(800, 600);
}

QRectF ReportImageView::getImageRect(void) const
{
    if (this->image.isNull())
    {
        return QRectF(this->rect());
    }
    const double scale = std::min(static_cast<double>(this->width()) / this->image.width(),
                                  static_cast<double>(this->height()) / this->image.height());
    const double w = this->image.width() * scale;
    const double h = this->image.height() * scale;
    return QRectF((this->width() - w) / 2.0, (this->height() - h) / 2.0, w, h);
}

QPointF ReportImageView::toImage(QPointF widgetPoint) const
{
    const QRectF r = this->getImageRect();
    return QPointF(std::clamp((widgetPoint.x() - r.left()) / r.width(), 0.0, 1.0),
                   std::clamp((widgetPoint.y() - r.top()) / r.height(), 0.0, 1.0));
}

QPointF ReportImageView::toWidget(QPointF imagePoint) const
{
    const QRectF r = this->getImageRect();
    return QPointF(r.left() + imagePoint.x() * r.width(), r.top() + imagePoint.y() * r.height());
}

int ReportImageView::findPinAt(QPointF widgetPoint) const
{
    for (auto it = this->pins.rbegin(); it != this->pins.rend(); ++it)
    {
        const QPointF centre = this->toWidget(it->point);
        if (QLineF(centre, widgetPoint).length() <= PIN_RADIUS + 3.0)
        {
            return it->number;
        }
        if (it->boxEnd)
        {
            const QRectF box = QRectF(centre, this->toWidget(*it->boxEnd)).normalized();
            // the box's frame, not its inside: a pin can go inside a box
            if (box.adjusted(-4, -4, 4, 4).contains(widgetPoint) && !box.adjusted(4, 4, -4, -4).contains(widgetPoint))
            {
                return it->number;
            }
        }
    }
    return 0;
}

void ReportImageView::paintEvent(QPaintEvent*)
{
    QPainter painter(this);
    painter.fillRect(this->rect(), QColor(32, 32, 32));
    if (this->image.isNull())
    {
        painter.setPen(Qt::gray);
        painter.drawText(this->rect().adjusted(20, 20, -20, -20), Qt::AlignCenter | Qt::TextWordWrap,
                         this->placeholder.isEmpty() ? tr("No picture") : this->placeholder);
        return;
    }
    const QRectF imageRect = this->getImageRect();
    painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
    painter.drawImage(imageRect, this->image);
    if (!this->highlight.isNull())
    {
        painter.setRenderHint(QPainter::SmoothPixmapTransform, false);
        painter.drawImage(imageRect, this->highlight);
    }

    painter.setRenderHint(QPainter::Antialiasing, true);
    QFont font = painter.font();
    font.setBold(true);
    painter.setFont(font);
    for (const ViewPin& pin : this->pins)
    {
        const QColor color = pin.number == this->selected ? SELECTED_COLOR : PIN_COLOR;
        const QPointF centre = this->toWidget(pin.point);
        QPointF labelAt = centre + QPointF(PIN_RADIUS, -PIN_RADIUS);
        if (pin.boxEnd)
        {
            const QRectF box = QRectF(centre, this->toWidget(*pin.boxEnd)).normalized();
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(Qt::black, 4));
            painter.drawRect(box);
            painter.setPen(QPen(color, 2));
            painter.drawRect(box);
            labelAt = box.topLeft() + QPointF(0, -4);
        }
        else
        {
            painter.setBrush(Qt::NoBrush);
            painter.setPen(QPen(Qt::black, 5));
            painter.drawEllipse(centre, PIN_RADIUS, PIN_RADIUS);
            painter.setPen(QPen(color, 2.5));
            painter.drawEllipse(centre, PIN_RADIUS, PIN_RADIUS);
            painter.setBrush(color);
            painter.drawEllipse(centre, 1.5, 1.5);
        }
        const QString text = QString::number(pin.number);
        const QRectF textRect =
            QRectF(painter.fontMetrics().boundingRect(text).adjusted(-4, -2, 4, 2)).translated(labelAt);
        painter.setPen(Qt::NoPen);
        painter.setBrush(QColor(0, 0, 0, 200));
        painter.drawRoundedRect(textRect, 3, 3);
        painter.setPen(color);
        painter.drawText(textRect, Qt::AlignCenter, text);
    }

    if (this->dragStart && QLineF(*this->dragStart, this->dragNow).length() >= DRAG_THRESHOLD)
    {
        painter.setBrush(Qt::NoBrush);
        painter.setPen(QPen(PIN_COLOR, 1.5, Qt::DashLine));
        painter.drawRect(QRectF(*this->dragStart, this->dragNow).normalized());
    }
}

void ReportImageView::keyPressEvent(QKeyEvent* event)
{
    switch (event->key())
    {
    case Qt::Key_Left:
        emit this->StepRequested(-1);
        return;
    case Qt::Key_Right:
        emit this->StepRequested(1);
        return;
    case Qt::Key_PageUp:
        emit this->StepRequested(-10);
        return;
    case Qt::Key_PageDown:
        emit this->StepRequested(10);
        return;
    case Qt::Key_Home:
        emit this->StepRequested(-STEP_ALL);
        return;
    case Qt::Key_End:
        emit this->StepRequested(STEP_ALL);
        return;
    default:
        QWidget::keyPressEvent(event);
    }
}

void ReportImageView::mousePressEvent(QMouseEvent* event)
{
    this->setFocus(Qt::MouseFocusReason);
    if (this->image.isNull())
    {
        return;
    }
    const QPointF position = event->position();
    if (event->button() == Qt::RightButton)
    {
        if (const int number = this->findPinAt(position))
        {
            emit this->PinRemoveRequested(number);
        }
        return;
    }
    if (event->button() != Qt::LeftButton)
    {
        return;
    }
    if (const int number = this->findPinAt(position))
    {
        emit this->PinSelected(number);
        return;
    }
    if (!this->getImageRect().contains(position))
    {
        return;
    }
    this->dragStart = position;
    this->dragNow = position;
}

void ReportImageView::mouseMoveEvent(QMouseEvent* event)
{
    if (!this->dragStart)
    {
        return;
    }
    this->dragNow = event->position();
    this->update();
}

void ReportImageView::mouseReleaseEvent(QMouseEvent* event)
{
    if (!this->dragStart || event->button() != Qt::LeftButton)
    {
        return;
    }
    const QPointF start = *this->dragStart;
    this->dragStart.reset();
    const QPointF end = event->position();
    if (QLineF(start, end).length() < DRAG_THRESHOLD)
    {
        emit this->PointPinned(this->toImage(start));
    }
    else
    {
        const QPointF a = this->toImage(start);
        const QPointF b = this->toImage(end);
        emit this->BoxPinned(QPointF(std::min(a.x(), b.x()), std::min(a.y(), b.y())),
                             QPointF(std::max(a.x(), b.x()), std::max(a.y(), b.y())));
    }
    this->update();
}
