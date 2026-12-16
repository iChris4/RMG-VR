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
#ifndef REPORTIMAGEVIEW_HPP
#define REPORTIMAGEVIEW_HPP

#include <optional>
#include <vector>

#include <QImage>
#include <QPointF>
#include <QString>
#include <QWidget>

namespace UserInterface
{
namespace Dialog
{
// A picture of an issue report, scaled to fit, with numbered pins. A click pins a point, a drag a box; a
// click on a pin selects it, a right click removes it. A highlight (the selected pin's draw) can be drawn
// over the picture. Left and Right ask for the other eye's picture.
class ReportImageView : public QWidget
{
    Q_OBJECT

  public:
    struct ViewPin
    {
        int number = 0;
        // fractions of the picture, 0,0 at the top left
        QPointF point;
        std::optional<QPointF> boxEnd;
    };

    explicit ReportImageView(QWidget* parent = nullptr);

    void SetImage(QImage image);
    // shown when there is no picture
    void SetPlaceholder(QString text);
    void SetPins(std::vector<ViewPin> pins, int selectedNumber);
    // drawn over the whole picture, scaled (a null image: none)
    void SetHighlight(QImage highlight);

    QSize sizeHint() const override;

    // StepRequested's delta for Home and End
    static constexpr int STEP_ALL = 1000000;

  signals:
    void PointPinned(QPointF point);
    void BoxPinned(QPointF from, QPointF to);
    void PinSelected(int number);
    void PinRemoveRequested(int number);
    // pictures to go back (negative) or forward: Left/Right 1, Page Up/Down 10, Home/End all of them
    // (STEP_ALL)
    void StepRequested(int delta);

  protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

  private:
    QRectF getImageRect(void) const;
    QPointF toImage(QPointF widgetPoint) const;
    QPointF toWidget(QPointF imagePoint) const;
    // the pin under a widget point, or 0
    int findPinAt(QPointF widgetPoint) const;

    QImage image;
    QString placeholder;
    QImage highlight;
    std::vector<ViewPin> pins;
    int selected = 0;
    std::optional<QPointF> dragStart;
    QPointF dragNow;
};
} // namespace Dialog
} // namespace UserInterface

#endif // REPORTIMAGEVIEW_HPP
