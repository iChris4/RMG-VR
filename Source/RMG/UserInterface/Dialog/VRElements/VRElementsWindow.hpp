/*
 * Rosalie's Mupen GUI - https://github.com/Rosalie241/RMG
 *  Copyright (C) 2026 iChris4
 *
 *  This program is free software: you can redistribute it and/or modify
 *  it under the terms of the GNU General Public License version 3.
 *  You should have received a copy of the GNU General Public License
 *  along with this program. If not, see <https://www.gnu.org/licenses/>.
 */
#ifndef VRELEMENTSWINDOW_HPP
#define VRELEMENTSWINDOW_HPP

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include <QImage>
#include <QPixmap>
#include <QWidget>

#include "VR/ElementSelector.hpp"

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QGroupBox;
class QLabel;
class QPushButton;
class QTabWidget;
class QTableWidget;
class QTimer;

namespace UserInterface
{
namespace Dialog
{
// The left eye's picture: a click gives the point (u, v from the top left, 0 to 1)
class EyePictureView : public QWidget
{
    Q_OBJECT

  public:
    explicit EyePictureView(QWidget* parent = nullptr);

    void SetPicture(const QImage& image);
    bool HasPicture() const { return !image.isNull(); }
    // the picked point, or none (u < 0)
    void SetMarker(float u, float v);

  signals:
    void PointClicked(float u, float v);

  protected:
    void paintEvent(QPaintEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;

  private:
    QRect imageRect() const;

    QImage image;
    float markerU = -1.0f;
    float markerV = -1.0f;
};

// System > VR Elements: the elements GLideN64-VR drew in the last frame (its numpad picker's list),
// how each is placed in the headset, and the user's rules for them, saved at once. The selected
// element blinks in the headset; Pick on Picture lists the elements under a point of the left eye's
// picture (the sky under the HUD too). The game's background and world scale settings apply live.
class VRElementsWindow : public QWidget
{
    Q_OBJECT

  public:
    explicit VRElementsWindow(QWidget* parent = nullptr);
    ~VRElementsWindow();

    void Open(void);

  protected:
    void showEvent(QShowEvent* event) override;
    void hideEvent(QHideEvent* event) override;

  private:
    QWidget* makeElementsTab(void);
    QWidget* makePickTab(void);
    QWidget* makeSelectedGroup(void);
    QWidget* makeSettingsGroup(void);

    void refresh(void);
    void updateStatus(const VR::SelectorState& state);
    void updateOptions(const VR::SelectorState& state);
    void updateElements(const VR::SelectorState& state);
    void updatePick(const VR::SelectorState& state);
    void updateSelected(const VR::SelectorState& state);
    void updateSettings(const VR::SelectorState& state);

    // the element's thumbnail (a checkerboard behind its alpha), or a null pixmap while it is fetched
    QPixmap thumbnail(const vragent_signature& signature, int size);
    void selectSignature(const vragent_signature& signature);
    void setPlacement(int placement);
    void setMatch(int match);
    void setDepth(int depth);
    void applySettings(void);

    bool acquired = false;
    uint64_t revision = 0;
    VR::SelectorState state;
    bool haveSelection = false;
    vragent_signature selected{};
    // the depth condition for a new rule
    int newRuleDepth = VRAGENT_DEPTH_ANY;
    uint32_t noticeSerial = 0;
    bool noticeSeen = false;
    QString notice;
    std::chrono::steady_clock::time_point noticeUntil{};
    // a change made here shows before the state has it: the state doesn't override it for a moment
    std::chrono::steady_clock::time_point optionsEdited{};
    std::chrono::steady_clock::time_point selectionEdited{};
    std::chrono::steady_clock::time_point ruleEdited{};
    std::chrono::steady_clock::time_point settingsEdited{};
    std::shared_ptr<const VR::EyePicture> shownPicture;
    bool picking = false;
    uint32_t pickAskedAfter = 0;
    std::chrono::steady_clock::time_point pickStarted{};
    std::string currentRom;

    // pixmaps by texture key and size, made from the selector's thumbnails
    struct CachedThumbnail
    {
        std::shared_ptr<const VR::Thumbnail> source;
        QPixmap pixmap;
    };
    std::map<std::pair<uint64_t, int>, CachedThumbnail> thumbnails;
    // the rows' signatures, to update them in place
    struct ElementRow
    {
        vragent_element element{};
        bool present = true; // in the last frame
        std::chrono::steady_clock::time_point lastSeen{};
    };
    std::vector<ElementRow> elementRows;
    std::vector<vragent_signature> pickRows;

    QTimer* timer = nullptr;
    QLabel* statusLabel = nullptr;
    QTabWidget* tabs = nullptr;

    QCheckBox* showAllBox = nullptr;
    QCheckBox* highlightBox = nullptr;
    QComboBox* highlightCombo = nullptr;
    QTableWidget* elementTable = nullptr;
    QLabel* elementsInfo = nullptr;

    QPushButton* pictureButton = nullptr;
    QLabel* pickInfo = nullptr;
    EyePictureView* pictureView = nullptr;
    QTableWidget* pickTable = nullptr;

    QGroupBox* selectedGroup = nullptr;
    QLabel* selectedThumbnail = nullptr;
    QLabel* selectedDetails = nullptr;
    QButtonGroup* placementButtons = nullptr;
    QComboBox* matchCombo = nullptr;
    QComboBox* depthCombo = nullptr;
    QLabel* ruleInfo = nullptr;

    QGroupBox* settingsGroup = nullptr;
    QComboBox* backgroundCombo = nullptr;
    QDoubleSpinBox* backgroundScaleSpin = nullptr;
    QDoubleSpinBox* worldScaleSpin = nullptr;
    QLabel* settingsInfo = nullptr;
};
} // namespace Dialog
} // namespace UserInterface

#endif // VRELEMENTSWINDOW_HPP
