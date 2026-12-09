#pragma once

#include <JuceHeader.h>
#include <functional>
#include "ButtonStyling.h"
#include "SessionManager.h"
#include "AppSettings.h"
#include "RoutingView.h"
#include "AdvancedRoutingView.h"
#include "MacroMappingsView.h"
#include "RecordingView.h"
#include "PointerControl.h"
#include "PluginCore.h"
#include "MidiMonitorWindow.h"
#include "MidiKeyboardPanel.h"

class PolyHostPluginProcessor;

class MainView : public juce::Component,
                 public juce::MenuBarModel,
                 public juce::FileDragAndDropTarget,
                 private juce::Timer
{
public:
    class MenuExtension
    {
    public:
        virtual ~MenuExtension() = default;

        virtual juce::StringArray getAdditionalMenuNames() const = 0;
        virtual juce::PopupMenu getAdditionalMenuForName(const juce::String& menuName) = 0;
        virtual void addAdditionalItemsToMenu(const juce::String& menuName,
                                              juce::PopupMenu& menu) = 0;
        virtual bool handleAdditionalMenuCommand(int menuItemID) = 0;

        virtual juce::Component* getMenuBarRightComponent()
        {
            return nullptr;
        }

        virtual int getMenuBarRightComponentWidth() const
        {
            return 0;
        }

        virtual int getMenuBarHeight() const
        {
            return 24;
        }

        virtual double getCurrentHostTempoBpm() const
        {
            return 120.0;
        }

        virtual double getDefaultHostTempoBpm() const
        {
            return 120.0;
        }

        virtual void setCurrentHostTempoBpm(double bpm)
        {
            juce::ignoreUnused(bpm);
        }
    };

    explicit MainView(PolyHostPluginProcessor& processorIn,
                      MenuExtension* menuExtensionIn = nullptr);
    ~MainView() override;

    AppSettings& getAppSettings() { return appSettings; }
    const AppSettings& getAppSettings() const { return appSettings; }
    PolyHostPluginProcessor& getProcessor() { return processor; }
    bool isShowingMacroMappingsView() const noexcept
    {
        return showingMacroMappingsView;
    }
    bool isShowingRoutingView() const noexcept
    {
        return showingRoutingView;
    }
    bool isShowingAdvancedRoutingView() const noexcept;
    juce::Point<int> getHostedEditorLocalPointFromScreen(juce::Point<int> screenPoint) const;
    juce::Point<int> getHostedEditorScreenPointFromLocal(juce::Point<int> localPoint) const;

    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

    bool openPluginPath(const juce::String& pluginPath,
                        bool openInNewTab);
    void toggleRecordingView();

    void paint(juce::Graphics& g) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void refreshHostedEditorForWindowReopen();
    void clearHostedEditorForWindowClose();
    void recoverCurrentTabAfterWindowReopen();
    void showTemporaryStatusMessage(const juce::String& text);
    void refreshPointerMapSelector();
    void selectAdjacentPointerMap(int direction);
    void closePointerEditOverlayFromMouse();
    juce::Component* getWindowCenterTarget() const;
    void mouseWheelMove(const juce::MouseEvent& event,
                        const juce::MouseWheelDetails& wheel) override;

    void setPointerEditGestureActive(bool shouldBeActive);
    bool isPointerEditGestureActive() const;

private:
    class DetachedPluginWindow;
    class PluginPresetsWindow;
    class PointerEditOverlayHost;
    class StatusMetersComponent;

    class TabButton final : public juce::Button
    {
    public:
        TabButton(const juce::String& textIn,
                  PluginSlotType typeIn,
                  bool selectedIn,
                  bool needsAttentionIn,
                  bool bypassedIn,
                  bool mutedBySoloIn)
            : juce::Button(textIn),
              tabText(textIn),
              tabType(typeIn),
              selected(selectedIn),
              needsAttention(needsAttentionIn),
              bypassed(bypassedIn),
              mutedBySolo(mutedBySoloIn)
        {
            setWantsKeyboardFocus(false);
            setMouseClickGrabsKeyboardFocus(false);
        }

        std::function<void()> onRightClick;
        std::function<void()> onToggleBypass;
        std::function<void()> onClose;
        std::function<void(const juce::MouseEvent&)> onDrag;
        std::function<void(const juce::MouseEvent&)> onDragEnd;

        void mouseEnter(const juce::MouseEvent& event) override
        {
            juce::Button::mouseEnter(event);
            updateCloseButtonHover(event.position.toInt());
        }

        void mouseMove(const juce::MouseEvent& event) override
        {
            juce::Button::mouseMove(event);
            updateCloseButtonHover(event.position.toInt());
        }

        void mouseExit(const juce::MouseEvent& event) override
        {
            juce::Button::mouseExit(event);

            if (closeButtonHovered)
            {
                closeButtonHovered = false;
                repaint(getCloseButtonBounds().expanded(2));
            }
        }

        void mouseDown(const juce::MouseEvent& event) override
        {
            dragCandidate = false;
            dragInProgress = false;

            if (event.mods.isRightButtonDown())
            {
                suppressNextMouseUp = true;

                if (onRightClick)
                    onRightClick();

                return;
            }

            if (event.mods.isLeftButtonDown()
                && getBypassLedBounds().contains(
                    event.position.toInt()))
            {
                suppressNextMouseUp = true;

                if (onToggleBypass)
                    onToggleBypass();

                return;
            }

            if (event.mods.isLeftButtonDown()
                && isMouseOver(true)
                && getCloseButtonBounds().contains(
                    event.position.toInt()))
            {
                suppressNextMouseUp = true;

                if (onClose)
                    onClose();

                return;
            }

            suppressNextMouseUp = false;
            dragCandidate = event.mods.isLeftButtonDown();
            juce::Button::mouseDown(event);
        }

        void mouseDrag(const juce::MouseEvent& event) override
        {
            if (suppressNextMouseUp
                || ! dragCandidate
                || ! event.mods.isLeftButtonDown())
            {
                juce::Button::mouseDrag(event);
                return;
            }

            if (! dragInProgress
                && event.getDistanceFromDragStart() >= 5)
            {
                dragInProgress = true;
            }

            if (dragInProgress)
            {
                if (onDrag)
                    onDrag(event);

                return;
            }

            juce::Button::mouseDrag(event);
        }

        void mouseUp(const juce::MouseEvent& event) override
        {
            if (suppressNextMouseUp)
            {
                suppressNextMouseUp = false;
                dragCandidate = false;
                dragInProgress = false;
                repaint();
                return;
            }

            if (dragInProgress)
            {
                dragCandidate = false;
                dragInProgress = false;
                setState(juce::Button::buttonNormal);
                repaint();

                if (onDragEnd)
                    onDragEnd(event);

                return;
            }

            dragCandidate = false;

            juce::Button::mouseUp(event);
        }

        void setTabState(PluginSlotType newType,
                         bool isSelected,
                         bool shouldNeedAttention,
                         bool shouldBeBypassed,
                         bool shouldBeMutedBySolo)
        {
            tabType = newType;
            selected = isSelected;
            needsAttention = shouldNeedAttention;
            bypassed = shouldBeBypassed;
            mutedBySolo = shouldBeMutedBySolo;
            repaint();
        }

        void paintButton(juce::Graphics& g,
                         bool isMouseOverButton,
                         bool isButtonDown) override
        {
            juce::ignoreUnused(isButtonDown);

            auto bounds = getLocalBounds().toFloat();

            auto baseColour = needsAttention ? juce::Colour(0xFFB3261E)
                                             : colourForType(tabType);
            auto fill = selected ? baseColour
                                 : baseColour.darker(0.60f);

            if (isMouseOverButton && ! selected)
                fill = fill.brighter(0.10f);

            juce::Path tabShape;
            const float radius = 5.0f;

            tabShape.startNewSubPath(0.0f, bounds.getBottom());
            tabShape.lineTo(0.0f, radius);
            tabShape.quadraticTo(0.0f, 0.0f, radius, 0.0f);
            tabShape.lineTo(bounds.getWidth() - radius, 0.0f);
            tabShape.quadraticTo(bounds.getWidth(), 0.0f, bounds.getWidth(), radius);
            tabShape.lineTo(bounds.getWidth(), bounds.getBottom());
            tabShape.closeSubPath();

            g.setColour(fill);
            g.fillPath(tabShape);

            g.setColour(fill.darker(0.35f));
            g.strokePath(tabShape, juce::PathStrokeType(1.0f));

            const auto bypassBounds =
                getBypassLedBounds().toFloat();
            g.setColour(bypassed
                            ? juce::Colour(0xFF8B2E2E)
                            : juce::Colour(0xFF1E854A));
            g.fillEllipse(bypassBounds);
            g.setColour(juce::Colours::black.withAlpha(0.55f));
            g.drawEllipse(bypassBounds, 1.0f);

            g.setColour((bypassed || mutedBySolo)
                            ? juce::Colours::white.withAlpha(0.42f)
                            : juce::Colours::white);
            g.setFont(juce::Font(juce::FontOptions(13.0f,
                                                   selected ? juce::Font::bold
                                                            : juce::Font::plain)));
            g.drawFittedText(tabText,
                             getLocalBounds()
                                 .withTrimmedLeft(16)
                                 .withTrimmedRight(16)
                                 .reduced(2, 2),
                             juce::Justification::centred,
                             1);

            if (isMouseOverButton)
            {
                const auto closeBounds =
                    getCloseButtonBounds().toFloat().reduced(3.0f);
                juce::Path closePath;
                closePath.startNewSubPath(closeBounds.getX(),
                                          closeBounds.getY());
                closePath.lineTo(closeBounds.getRight(),
                                 closeBounds.getBottom());
                closePath.startNewSubPath(closeBounds.getRight(),
                                          closeBounds.getY());
                closePath.lineTo(closeBounds.getX(),
                                 closeBounds.getBottom());
                g.setColour(closeButtonHovered
                                ? juce::Colour(0xFFE85D75)
                                : juce::Colours::white.withAlpha(0.78f));
                g.strokePath(closePath,
                             juce::PathStrokeType(1.5f));
            }
        }

    private:
        juce::Rectangle<int> getBypassLedBounds() const
        {
            return { 6,
                     juce::jmax(0, (getHeight() - 10) / 2),
                     10,
                     10 };
        }

        juce::Rectangle<int> getCloseButtonBounds() const
        {
            return { juce::jmax(0, getWidth() - 18),
                     juce::jmax(0, (getHeight() - 16) / 2),
                     16,
                     16 };
        }

        void updateCloseButtonHover(juce::Point<int> mousePosition)
        {
            const bool shouldHighlightClose =
                getCloseButtonBounds().contains(mousePosition);

            if (closeButtonHovered == shouldHighlightClose)
                return;

            closeButtonHovered = shouldHighlightClose;
            repaint(getCloseButtonBounds().expanded(2));
        }

        static juce::Colour colourForType(PluginSlotType t)
        {
            switch (t)
            {
                case PluginSlotType::Synth: return juce::Colour(0xFF3A7BD5);
                case PluginSlotType::FX:    return juce::Colour(0xFFE67E22);
                case PluginSlotType::Empty: return juce::Colour(0xFF555555);
            }

            return juce::Colour(0xFF555555);
        }

        juce::String tabText;
        PluginSlotType tabType = PluginSlotType::Empty;
        bool selected = false;
        bool needsAttention = false;
        bool bypassed = false;
        bool mutedBySolo = false;
        bool suppressNextMouseUp = false;
        bool closeButtonHovered = false;
        bool dragCandidate = false;
        bool dragInProgress = false;
    };

    class TabButtonsContainer final : public juce::Component
    {
    public:
        void showInsertionMarker(int x)
        {
            const int clampedX = juce::jlimit(2,
                                              juce::jmax(2, getWidth() - 2),
                                              x);

            if (insertionMarkerX == clampedX)
                return;

            insertionMarkerX = clampedX;
            repaint();
        }

        void hideInsertionMarker()
        {
            if (insertionMarkerX < 0)
                return;

            insertionMarkerX = -1;
            repaint();
        }

        void paintOverChildren(juce::Graphics& g) override
        {
            if (insertionMarkerX < 0)
                return;

            g.setColour(juce::Colour(0xFFFF3B30));
            g.fillRoundedRectangle(
                juce::Rectangle<float>(
                    (float) insertionMarkerX - 1.5f,
                    1.0f,
                    3.0f,
                    (float) juce::jmax(1, getHeight() - 2)),
                1.5f);
        }

    private:
        int insertionMarkerX = -1;
    };

    class AddTabButton final : public juce::Button
    {
    public:
        AddTabButton()
            : juce::Button("AddTab")
        {
        }

        void paintButton(juce::Graphics& g,
                         bool isMouseOverButton,
                         bool isButtonDown) override
        {
            auto bounds = getLocalBounds().toFloat();

            auto fill = juce::Colour(0xFF50545C);

            if (! isEnabled())
                fill = fill.darker(0.35f);
            else if (isButtonDown)
                fill = fill.brighter(0.15f);
            else if (isMouseOverButton)
                fill = fill.brighter(0.08f);

            juce::Path tabShape;
            const float radius = 5.0f;

            tabShape.startNewSubPath(0.0f, bounds.getBottom());
            tabShape.lineTo(0.0f, radius);
            tabShape.quadraticTo(0.0f, 0.0f, radius, 0.0f);
            tabShape.lineTo(bounds.getWidth() - radius, 0.0f);
            tabShape.quadraticTo(bounds.getWidth(), 0.0f, bounds.getWidth(), radius);
            tabShape.lineTo(bounds.getWidth(), bounds.getBottom());
            tabShape.closeSubPath();

            g.setColour(fill);
            g.fillPath(tabShape);

            g.setColour(fill.darker(0.35f));
            g.strokePath(tabShape, juce::PathStrokeType(1.0f));

            g.setColour(isEnabled() ? juce::Colours::white
                                    : juce::Colours::lightgrey.withAlpha(0.45f));
            g.setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
            g.drawFittedText(getButtonText(),
                             getLocalBounds(),
                             juce::Justification::centred,
                             1);
        }
    };

    class PointerMapComboBox final : public juce::ComboBox
    {
    public:
        std::function<void(const juce::MouseWheelDetails&)> onWheel;

        void mouseWheelMove(const juce::MouseEvent& event,
                            const juce::MouseWheelDetails& wheel) override
        {
            juce::ignoreUnused(event);

            if (onWheel)
                onWheel(wheel);
        }
    };

    class FixedWidthSpacer final : public juce::ToolbarItemComponent
    {
    public:
        FixedWidthSpacer(int itemId, int widthIn)
            : juce::ToolbarItemComponent(itemId, "Spacer", false),
              width(widthIn)
        {
        }

        bool getToolbarItemSizes(int toolbarDepth,
                                 bool isVertical,
                                 int& preferredSize,
                                 int& minSize,
                                 int& maxSize) override
        {
            juce::ignoreUnused(toolbarDepth, isVertical);
            preferredSize = width;
            minSize = width;
            maxSize = width;
            return true;
        }

        void paintButtonArea(juce::Graphics&, int, int, bool, bool) override {}
        void contentAreaChanged(const juce::Rectangle<int>&) override {}

    private:
        int width = 10;
    };

    class ToolbarFactory final : public juce::ToolbarItemFactory
    {
    public:
        explicit ToolbarFactory(MainView& ownerIn)
            : owner(ownerIn)
        {
        }

        enum ItemIds
        {
            routingToggle = 10001,
            spacer = 10002,
            pointerControlEdit = 10003,
            clearSolos = 10004,
            savePreset = 10005,
            savePresetAs = 10006,
            revertPreset = 10007,
            midiPanic = 10008,
            mapLastTouched = 10009,
            showMacroMappings = 10010,
            pluginPresets = 10011,
        };

        void getAllToolbarItemIds(juce::Array<int>& ids) override
        {
            ids.add(routingToggle);
            ids.add(spacer);
            ids.add(pointerControlEdit);
           #if defined(POLYHOST_32BIT_EDITION) && POLYHOST_32BIT_EDITION
            ids.add(pluginPresets);
           #endif
            ids.add(spacer);
            ids.add(mapLastTouched);
            ids.add(showMacroMappings);
            ids.add(spacer);
            ids.add(clearSolos);
            ids.add(spacer);
            ids.add(savePreset);
            ids.add(savePresetAs);
            ids.add(revertPreset);
            ids.add(spacer);
            ids.add(midiPanic);
        }

        void getDefaultItemSet(juce::Array<int>& ids) override
        {
            getAllToolbarItemIds(ids);
        }

        juce::ToolbarItemComponent* createItem(int itemId) override
        {
            if (itemId == routingToggle)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::routing(),
                    ButtonStyling::Glyphs::routing(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth(),
                    [this] { return owner.showingRoutingView; });

                button->onClick = [this] { owner.toggleRoutingView(); };
                return button;
            }

            if (itemId == pointerControlEdit)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::pointerControlEditMode(),
                    ButtonStyling::Glyphs::pointerControl(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth(),
                    [this] { return owner.pointerControlEditModeEnabled; });

                button->onClick = [this, button]
                {
                    owner.togglePointerControlEditMode();
                    button->setToggleState(owner.pointerControlEditModeEnabled,
                                           juce::dontSendNotification);
                    button->repaint();
                };

                button->setToggleState(owner.pointerControlEditModeEnabled,
                                       juce::dontSendNotification);
                return button;
            }

           #if defined(POLYHOST_32BIT_EDITION) && POLYHOST_32BIT_EDITION
            if (itemId == pluginPresets)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::pluginPresets(),
                    ButtonStyling::Glyphs::pluginPresets(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth(),
                    [this] { return owner.isPluginPresetsPopupOpen(); });

                owner.pluginPresetsToolbarButton = button;
                button->onClick = [this, button]
                {
                    owner.showPluginPresetsPopup(button);
                };
                return button;
            }
           #endif

            if (itemId == mapLastTouched)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::mapLastTouched(),
                    ButtonStyling::Glyphs::mapLastTouched(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth());

                button->onClick = [this] { owner.mapLastTouchedParameterToMacro(); };
                return button;
            }

            if (itemId == showMacroMappings)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::macroMappings(),
                    {},
                    ButtonStyling::ToolbarIconButton::ContentType::KnobIcon,
                    ButtonStyling::defaultButtonWidth(),
                    [this] { return owner.showingMacroMappingsView; });

                button->onClick = [this] { owner.showMacroMappingsView(); };
                return button;
            }

            if (itemId == clearSolos)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::clearSolos(),
                    ButtonStyling::Glyphs::clearSolo(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth(),
                    [this] { return ! owner.soloedTabIndices.isEmpty(); });

                button->onClick = [this]
                {
                    owner.clearAllSolos();
                };

                return button;
            }

            if (itemId == savePreset)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::savePreset(),
                    ButtonStyling::Glyphs::save(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth());

                owner.savePresetToolbarButton = button;
                button->onClick = [this] { owner.savePreset(); };
                return button;
            }

            if (itemId == savePresetAs)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::savePresetAs(),
                    ButtonStyling::Glyphs::saveAs(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth());

                owner.savePresetAsToolbarButton = button;
                button->onClick = [this] { owner.savePresetAs(); };
                return button;
            }

            if (itemId == revertPreset)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::revertPreset(),
                    ButtonStyling::Glyphs::revert(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth());

                button->onClick = [this] { owner.reloadCurrentPreset(); };
                return button;
            }

            if (itemId == midiPanic)
            {
                auto* button = new ButtonStyling::ToolbarIconButton(
                    itemId,
                    ButtonStyling::Tooltips::midiPanic(),
                    ButtonStyling::Glyphs::panic(),
                    ButtonStyling::ToolbarIconButton::ContentType::IconGlyph,
                    ButtonStyling::defaultButtonWidth(),
                    {},
                    ButtonStyling::destructiveBackground(),
                    1);

                button->onClick = [this] { owner.sendMidiPanic(); };
                return button;
            }

            if (itemId == spacer)
                return new FixedWidthSpacer(itemId, 2);

            return nullptr;
        }

    private:
        MainView& owner;
    };

    class MidiAssignmentsPopup final : public juce::Component,
                                       private juce::Button::Listener
    {
    public:
        MidiAssignmentsPopup(MainView& ownerIn,
                             int tabIndexIn);

        void refresh();
        void resized() override;
        void paint(juce::Graphics& g) override;

    private:
        void buttonClicked(juce::Button* button) override;

        MainView& owner;
        int tabIndex = -1;

        juce::OwnedArray<juce::ToggleButton> deviceButtons;
        juce::TextButton assignAllButton { "Assign All Enabled" };
        juce::TextButton clearAllButton { "Clear All" };
    };

    struct PluginProgramSnapshot
    {
        juce::String pluginName;
        juce::StringArray programNames;
        int currentProgram = -1;
    };

    class PluginPresetsPopup final : public juce::Component,
                                     private juce::ListBoxModel
    {
    public:
        explicit PluginPresetsPopup(MainView& ownerIn);

        void refresh();
        void resetListToTop();
        void resized() override;
        void paint(juce::Graphics& g) override;

    private:
        int getNumRows() override;
        void paintListBoxItem(int rowNumber,
                              juce::Graphics& g,
                              int width,
                              int height,
                              bool rowIsSelected) override;
        void selectedRowsChanged(int lastRowSelected) override;
        void rebuildFilter();
        void runFileOperation(bool saveOperation, bool bankOperation);
        juce::String getDisplayNameForProgram(int programIndex) const;

        MainView& owner;
        PluginProgramSnapshot snapshot;
        juce::Array<int> filteredProgramIndices;
        bool updatingSelection = false;

        juce::Label titleLabel;
        juce::Label pluginLabel;
        juce::Label currentProgramLabel;
        juce::TextButton previousButton { "Previous" };
        juce::TextButton nextButton { "Next" };
        juce::TextEditor searchEditor;
        juce::ListBox programList;
        juce::TextButton loadProgramButton { "Load Program" };
        juce::TextButton saveProgramButton { "Save Program" };
        juce::TextButton loadBankButton { "Load Bank" };
        juce::TextButton saveBankButton { "Save Bank" };
        juce::TextButton closeButton { "Close" };
    };

    enum MenuCommandIds
    {
        commandNewPreset = 2001,
        commandNewTab = 2002,
        commandCloseCurrentTab = 2003,
        commandSavePreset = 2004,
        commandSavePresetAs = 2005,
        commandLoadPreset = 2006,
        commandRefreshMidiDevices = 2007,
        commandMidiPanic = 2008,
        commandMidiMonitor = 2009,
        commandMidiOutputSettings = 2010,
        commandRecentPresetBase = 2100,
        commandDynamicPresetBase = 30000,
        commandDeleteCurrentPreset = 2200,
        commandOpenPresetsFolder = 2201,
        commandPresetBackup = 2205,
        commandLocateMissingPlugins = 2202,
        commandReplacePlugin = 2203,
        commandNewPlugin = 2204,
        commandTabContextNewTab = 2300,
        commandTabContextClearTab = 2301,
        commandTabContextCloseTab = 2302,
        commandTabContextReplacePlugin = 2303,
        commandTabContextReloadPlugin = 2304,
        commandTabContextDetachPlugin = 2305,
        commandPointerControlSettings = 2400,
        commandEnableDebugLogging = 2500,
        commandEnableAdvancedDebugLogging = 2501,
        commandClearDebugLogOnStartup = 2502,
        commandClearDebugLogNow = 2503,

        commandAutoSaveAfterPluginRepair = 2600,
        commandAddPluginScanFolder = 2601,
        commandShowPluginScanFolders = 2602,
        commandClearPluginScanFolders = 2603,
        commandLocateMissingPluginsNow = 2604,
        commandRecording = 2605,

        commandPresetLoadReport = 2700,
        commandInstructions = 2701,

        commandMidiKeyboardShow = 2800,
        commandMidiKeyboardFixedKeyWidth = 2801,
        commandMidiKeyboardNoteNames = 2802,
        commandMidiKeyboardOctavesBase = 2810,
        commandMidiKeyboardBendRangeBase = 2820
    };

    juce::StringArray getMenuBarNames() override;
    juce::PopupMenu getMenuForIndex(int topLevelMenuIndex,
                                    const juce::String& menuName) override;
    void menuItemSelected(int menuItemID,
                          int topLevelMenuIndex) override;
    void timerCallback() override;

    void refreshFromCore(bool preserveHostedEditor = false);
    void refreshMacroMappingsView();
    void refreshDirtyUiOnly();
    void refreshHostedEditor();
    void clearHostedEditor();
    void detachPluginEditor(int tabIndex);
    void returnDetachedPluginEditor(int tabIndex);
    void requestCloseDetachedPluginWindow(
        const juce::String& routingId);
    void closeDetachedPluginWindowForInstance(
        juce::AudioPluginInstance* instance,
        bool abandonWithoutCleanup,
        bool refreshSelectedTab);
    void closeAllDetachedPluginWindows(
        bool abandonWithoutCleanup = false);
    void handleHostedPluginWillBeDisposed(
        juce::AudioPluginInstance* instance,
        bool abandonWithoutCleanup);
    DetachedPluginWindow* findDetachedPluginWindow(
        juce::AudioPluginInstance* instance) const;
    DetachedPluginWindow* findDetachedPluginWindow(
        const juce::String& routingId) const;
    bool isPluginEditorDetached(
        juce::AudioPluginInstance* instance) const;
    void loadPluginIntoMainSlot();
    void handlePresetSelection();
    void resizeParentEditorToFitHostedPlugin();
    void monitorHostedEditorSizeChanges();
    void rebuildPresetDropdown();
    void rebuildPointerMapDropdown();
    void handlePointerMapSelection();
    void pollPointerMapMouseButtonSwitching();
    void rebuildTabButtons();
    void updateTabDrag(int sourceIndex,
                       const juce::MouseEvent& event);
    void finishTabDrag(int sourceIndex,
                       const juce::MouseEvent& event);
    void updateTabDragPosition();
    void cancelTabDrag();
    bool moveTabAndAssociatedState(int fromIndex,
                                   int toIndex,
                                   bool selectMovedTab);
    void rebuildRoutingView();
    void rebuildAdvancedRoutingView();
    void syncRoutingControlState(int tabIndex);
    void syncAllRoutingControlStates();
    void updateTabButtonStates();
    void toggleTabBypass(int tabIndex);
    void updateTabScrollButtonState();
    void selectTab(int tabIndex);
    void clearTab(int tabIndex);
    void closeTab(int tabIndex);
    void undoLastDeletedTab();
    void showTabContextMenuAsync(int tabIndex, juce::Component* anchor);
    void handleTabContextCommand(int commandId, int tabIndex);
    void showMidiAssignmentsPopup(int tabIndex, juce::Component* anchorComponent);
    void showPluginDiagnosticsDialog(int tabIndex);
    void dismissMidiAssignmentsPopup();
    void showPluginPresetsPopup(juce::Component* anchorComponent);
    void dismissPluginPresetsPopup();
    void requestClosePluginPresetsWindow();
    bool isPluginPresetsPopupOpen() const;
    bool isSelectedPluginVst2() const;
    bool getSelectedPluginProgramSnapshot(PluginProgramSnapshot& snapshot) const;
    bool selectSelectedPluginProgram(int programIndex);
    bool loadSelectedPluginPresetFile(bool bankOperation);
    bool saveSelectedPluginPresetFile(bool bankOperation);
    void updatePluginPresetsButtonState();
    juce::File getInitialPluginPresetDirectory(bool createIfMissing);
    void showPluginPresetError(const juce::String& title,
                               const juce::String& message);
    void toggleRoutingView();
    void showRoutingMode(RoutingMode mode);
    void handleToggleSolo(int tabIndex);
    void clearAllSolos();
    void mapLastTouchedParameterToMacro();
    void showMacroMappingsView();
    void hideRecordingView();
    void updateSaveButtonColours();
    void syncManualBypassStatesFromCore();
    void applyEffectiveBypassStates();

    void processPendingPointerMidi();
    void refreshPointerControlTarget();
    void showPointerControlSettingsDialog();
    void showMidiOutputSettingsDialog();
    void showSeqwencerTargetBrowser(int serialPairMask);
    void showAboutDialog();
    void buildAndStorePresetLoadReport(const juce::File& file,
                                       const SessionData& sessionData,
                                       const juce::StringArray& warnings,
                                       bool loadSucceeded,
                                       const juce::String& failureReason);
    void buildAndStoreCurrentSessionPresetLoadReport();
    void showPresetLoadReportDialog(bool manualRequest);

    void setPointerControlEditMode(bool shouldEnable);
    void togglePointerControlEditMode();
    void updatePointerEditOverlay();
    void hidePointerEditOverlay();

    void savePreset();
    void savePresetAs();
    void loadPresetFromFile();
    bool saveSessionToFile(const juce::File& file);
    bool loadSessionFromFile(const juce::File& file);
    void requestNewPreset();
    void createNewPreset(bool scheduleDeferredUiReset = true);
    void reloadCurrentPreset();
    void sendMidiPanic();
    void setMidiKeyboardWidthMode(int widthMode);
    void setMidiKeyboardBendRangeOctaves(int octaves);

    bool promptToSaveIfNeeded();
    void loadRecentPreset(int menuItemID);
    juce::PopupMenu buildDynamicPresetMenu();
    bool populateDynamicPresetMenu(juce::PopupMenu& menu,
                                   const juce::File& directory,
                                   juce::StringArray& visitedDirectories,
                                   int depth);
    void loadDynamicPreset(int menuItemID);

    void openPresetsFolder();
    void backupPresetsToZip();
    void deleteCurrentPreset();
    void replacePlugin();
    void newPlugin();
    void newTab();
    void closeCurrentTab();

    void addPluginScanFolder();
    void showPluginScanFolders();
    void clearPluginScanFolders();
    void locateMissingPluginsNow();
    bool tryRepairMissingPlugin(int tabIndex,
                                const juce::String& pluginName,
                                const juce::String& pluginStateBase64);

    PolyHostPluginProcessor& processor;
    MenuExtension* menuExtension = nullptr;

    AppSettings appSettings;
    PresetSessionController presetController;
    PresetFileDialogHelper presetFileHelper;
    RecentPresetMenuHelper recentPresetMenuHelper;
    juce::Array<juce::File> dynamicPresetMenuFiles;
    UnsavedChangesHelper unsavedChangesHelper;
    ToolbarFactory toolbarFactory;

    std::unique_ptr<StatusMetersComponent> statusMeters;
    std::unique_ptr<juce::MenuBarComponent> menuBar;
    juce::Component* menuBarRightComponent = nullptr;
    juce::TooltipWindow tooltipWindow { this };
    juce::Toolbar toolbar;
    ButtonStyling::ToolbarIconButton* savePresetToolbarButton = nullptr;
    ButtonStyling::ToolbarIconButton* savePresetAsToolbarButton = nullptr;
    ButtonStyling::ToolbarIconButton* pluginPresetsToolbarButton = nullptr;

    juce::ComboBox presetDropdown;
    PointerMapComboBox pointerMapDropdown;
    juce::Array<PluginCore::PointerMapChoice> pointerMapChoices;
    bool updatingPointerMapDropdown = false;
    bool pointerMapBackMouseButtonWasDown = false;
    bool pointerMapForwardMouseButtonWasDown = false;
    juce::uint32 lastPointerMapDropdownWheelMs = 0;
    juce::OwnedArray<TabButton> tabButtons;
    TabButtonsContainer tabButtonsContainer;
    juce::Viewport tabButtonsViewport;
    AddTabButton scrollTabsLeftButton;
    AddTabButton scrollTabsRightButton;
    AddTabButton addTabButton;
    juce::TextButton emptyLoadPluginButton;

    juce::Component editorHolder;
    std::unique_ptr<juce::AudioProcessorEditor> hostedEditor;
    juce::AudioPluginInstance* hostedEditorInstance = nullptr;
    juce::OwnedArray<DetachedPluginWindow> detachedPluginWindows;
    int lastObservedHostedEditorWidth = 0;
    int lastObservedHostedEditorHeight = 0;
    juce::uint32 lastHostedEditorAutoResizeMs = 0;
    juce::Label contentPlaceholder;
    juce::TextEditor pluginIssueMessageEditor;
    RoutingView routingView;
    AdvancedRoutingView advancedRoutingView;
    MacroMappingsView macroMappingsView;
    RecordingView recordingView;
    MidiKeyboardPanel midiKeyboardPanel;
    juce::Component::SafePointer<juce::CallOutBox> midiAssignmentsCallout;
    juce::Component::SafePointer<juce::Component> midiAssignmentsAnchor;
    int midiAssignmentsTabIndex = -1;
    std::unique_ptr<PluginPresetsWindow> pluginPresetsWindow;
    juce::AudioPluginInstance* pluginPresetsInstance = nullptr;
    juce::File lastPluginPresetDirectory;
    bool pluginPresetFileDialogActive = false;
    bool lastKnownPluginPresetsPopupOpen = false;
    std::unique_ptr<VstMidiMonitorWindow> midiMonitorWindow;
    bool showingRoutingView = false;
    bool showingMacroMappingsView = false;
    int draggedTabIndex = -1;
    int tabDragInsertionSlot = -1;
    juce::Point<int> tabDragScreenPosition;
    juce::Array<int> soloedTabIndices;
    juce::Array<bool> manualBypassStates;
    int deletedTabUndoIndex = -1;
    bool deletedTabUndoManualBypass = false;
    bool deletedTabUndoWasSoloed = false;
    bool deletedTabUndoUsedEmptyReplacement = false;

    PointerControl pointerControl;
    juce::Rectangle<int> lastPointerTargetBounds;
    int lastPointerTargetTabIndex = -1;
    int lastPointerJumpPointCount = -1;
    int lastPointerXccValue = -1;
    int lastPointerYccValue = -1;
    int lastPointerAdjustCcValue = -1;
    int lastPointerToleranceCcValue = -1;
    double lastPointerTabSwitchTimeMs = 0.0;
    juce::String temporaryStatusMessage;
    juce::uint32 temporaryStatusExpiryMs = 0;

    bool pointerControlEditModeEnabled = false;
    bool pointerEditGestureActive = false;
    std::unique_ptr<PointerEditOverlayHost> pointerEditOverlayHost;

    std::unique_ptr<juce::PluginDescription> choosePluginDescriptionForFile(const juce::File& file);
    bool loadPluginFileIntoSelectedTabWithShellChoice(const juce::File& file);
    bool handleDroppedPluginFile(const juce::File& file, int targetTabIndex);
    bool loadDroppedPluginInNewTab(const juce::File& file);
    int promptForDroppedPluginAction(const juce::File& droppedFile, int targetTabIndex) const;

    bool lastKnownDirtyState = false;
    bool lastKnownShowingState = true;
    int lastDisplayedCpuPercent = 0;
    juce::uint32 lastCpuDisplayUpdateMs = 0;
    int lastKnownStandaloneOutputPairCount = -2;
    bool pendingMissingPluginPrompt = false;
    int pendingMissingPluginPromptDelayTicks = 0;
    bool suppressEmptyEditorResize = false;
};
