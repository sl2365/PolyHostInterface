#include "DebugLog.h"
#include "MainView.h"
#include "PluginProcessor.h"
#include "PluginEditor.h"
#include "PointerSettingsDialogue.h"
#include "Instructions.h"
#include <algorithm>
#include <cstddef>
#include <cstring>
#include <functional>
#include <limits>
#include <utility>

#if JUCE_WINDOWS
 #ifndef WIN32_LEAN_AND_MEAN
  #define WIN32_LEAN_AND_MEAN
 #endif
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace
{
   #if JUCE_WINDOWS
    static constexpr int polyHostVkXButton1 = 0x05; // Mouse Back
    static constexpr int polyHostVkXButton2 = 0x06; // Mouse Forward
   #endif

    class ScopedPresetProcessingSuspension final
    {
    public:
        ScopedPresetProcessingSuspension(
            PolyHostPluginProcessor& processorIn,
            const juce::String& operationNameIn)
            : processor(processorIn),
              operationName(operationNameIn),
              wasAlreadySuspended(processorIn.isSuspended())
        {
            DebugLog::write("[PresetSafety] processing suspension begin | operation="
                            + operationName);

            if (! wasAlreadySuspended)
                processor.suspendProcessing(true);

            callbackLock =
                std::make_unique<juce::ScopedLock>(
                    processor.getCallbackLock());

            DebugLog::write("[PresetSafety] callback lock acquired | operation="
                            + operationName);
        }

        ~ScopedPresetProcessingSuspension()
        {
            DebugLog::write("[PresetSafety] callback lock release begin | operation="
                            + operationName);
            callbackLock.reset();
            DebugLog::write("[PresetSafety] callback lock release returned | operation="
                            + operationName);

            if (! wasAlreadySuspended)
            {
                DebugLog::write("[PresetSafety] processing resume call begin | operation="
                                + operationName);
                processor.suspendProcessing(false);
                DebugLog::write("[PresetSafety] processing resume call returned | operation="
                                + operationName);
            }

            DebugLog::write("[PresetSafety] processing resumed | operation="
                            + operationName);
        }

    private:
        PolyHostPluginProcessor& processor;
        juce::String operationName;
        bool wasAlreadySuspended = false;
        std::unique_ptr<juce::ScopedLock> callbackLock;
    };

    enum class Vst2PresetFileKind
    {
        invalid,
        program,
        bank
    };

    Vst2PresetFileKind identifyVst2PresetFile(const juce::MemoryBlock& data)
    {
        if (data.getSize() < 12)
            return Vst2PresetFileKind::invalid;

        const auto* bytes = static_cast<const char*>(data.getData());

        if (std::memcmp(bytes, "CcnK", 4) != 0)
            return Vst2PresetFileKind::invalid;

        if (std::memcmp(bytes + 8, "FxCk", 4) == 0
            || std::memcmp(bytes + 8, "FPCh", 4) == 0)
        {
            return Vst2PresetFileKind::program;
        }

        if (std::memcmp(bytes + 8, "FxBk", 4) == 0
            || std::memcmp(bytes + 8, "FBCh", 4) == 0)
        {
            return Vst2PresetFileKind::bank;
        }

        return Vst2PresetFileKind::invalid;
    }

    juce::uint32 readVst2PresetPluginId(const juce::MemoryBlock& data)
    {
        if (data.getSize() < 20)
            return 0;

        const auto* bytes = static_cast<const juce::uint8*>(data.getData());

        return (static_cast<juce::uint32>(bytes[16]) << 24)
             | (static_cast<juce::uint32>(bytes[17]) << 16)
             | (static_cast<juce::uint32>(bytes[18]) << 8)
             | static_cast<juce::uint32>(bytes[19]);
    }

    bool writeBinaryAtomically(const juce::MemoryBlock& data,
                               const juce::File& targetFile)
    {
        if (data.getSize() == 0)
            return false;

        if (targetFile.getParentDirectory().createDirectory().failed())
            return false;

        juce::TemporaryFile temporaryFile(targetFile);
        auto stream = temporaryFile.getFile().createOutputStream();

        if (stream == nullptr
            || ! stream->write(data.getData(), data.getSize()))
        {
            return false;
        }

        stream->flush();

        if (stream->getStatus().failed())
            return false;

        stream.reset();
        return temporaryFile.overwriteTargetFileWithTemporary();
    }

    class AboutDialogContent final : public juce::Component
    {
    public:
        AboutDialogContent()
        {
            titleLabel.setText("PolyHostInterface", juce::dontSendNotification);
            titleLabel.setJustificationType(juce::Justification::centred);
            titleLabel.setFont(juce::Font(juce::FontOptions(24.0f, juce::Font::bold)));
            titleLabel.setColour(juce::Label::textColourId, juce::Colours::white);
            addAndMakeVisible(titleLabel);

            versionLabel.setText("Version " + juce::String(POLYHOST_VERSION_STRING),
                                 juce::dontSendNotification);
            versionLabel.setJustificationType(juce::Justification::centred);
            versionLabel.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
            addAndMakeVisible(versionLabel);

           #if defined(POLYHOST_32BIT_EDITION) && POLYHOST_32BIT_EDITION
            infoLabel.setText("A lightweight tabbed plugin host for:\nVST2 and VST3 x86.\n\nCLAP support planned when fully supported by JUCE.\n\nBuilt with JUCE.\n\n- sl23 -",
           #else
            infoLabel.setText("A lightweight tabbed plugin host for:\nVST2 and VST3 x64.\n\nCLAP support planned when fully supported by JUCE.\n\nBuilt with JUCE.\n\n- sl23 -",
           #endif
                              juce::dontSendNotification);
            infoLabel.setJustificationType(juce::Justification::centred);
            infoLabel.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
            addAndMakeVisible(infoLabel);

            closeButton.setButtonText("Close");
            closeButton.onClick = [this]
            {
                if (auto* parent = findParentComponentOfClass<juce::DialogWindow>())
                    parent->exitModalState(0);
            };
            addAndMakeVisible(closeButton);

            const int dialogWidth = 360;
            const int topMargin = 20;
            const int bottomMargin = 20;
            const int closeButtonHeight = 30;
            const int closeButtonGap = 12;
            const int titleHeight = 34;
            const int versionHeight = 22;
            const int titleGap = 14;

            auto infoFont = juce::Font(juce::FontOptions(15.0f));
            infoLabel.setFont(infoFont);

            const int textLineCount = juce::jmax(1, juce::StringArray::fromLines(infoLabel.getText()).size());
            const int infoHeight = juce::jmax(80,
                (int) std::ceil(infoFont.getHeight() * 1.35f * (float) textLineCount));

            const int dialogHeight = topMargin
                                   + titleHeight
                                   + versionHeight
                                   + titleGap
                                   + infoHeight
                                   + closeButtonGap
                                   + closeButtonHeight
                                   + bottomMargin;

            setSize(dialogWidth, dialogHeight);
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(juce::Colour(0xFF1D2230));
        }

        void resized() override
        {
            auto area = getLocalBounds().reduced(20);

            titleLabel.setBounds(area.removeFromTop(34));
            versionLabel.setBounds(area.removeFromTop(22));
            area.removeFromTop(14);

            const int closeButtonHeight = 30;
            const int closeButtonGap = 12;
            const int reservedForButton = closeButtonGap + closeButtonHeight;

            infoLabel.setBounds(area.removeFromTop(juce::jmax(80, area.getHeight() - reservedForButton)));
            area.removeFromTop(closeButtonGap);
            closeButton.setBounds(area.removeFromTop(closeButtonHeight).withSizeKeepingCentre(90, closeButtonHeight));
        }

    private:
        juce::Label titleLabel;
        juce::Label versionLabel;
        juce::Label infoLabel;
        juce::TextButton closeButton;
    };

    class SeqwencerTargetBrowserContent final : public juce::Component,
                                                 private juce::TableListBoxModel
    {
    public:
        using Choice = PluginCore::HostedParameterChoice;
        using RefreshCallback = std::function<juce::Array<Choice>()>;
        using TargetCallback =
            std::function<bool(const Choice&, int, bool, juce::String&)>;
        using DeleteCallback =
            std::function<bool(const Choice&, juce::String&)>;

        SeqwencerTargetBrowserContent(
            juce::Array<Choice> choicesIn,
            int serialPairMaskIn,
            RefreshCallback refreshCallbackIn,
            TargetCallback targetCallbackIn,
            DeleteCallback deleteCallbackIn)
            : choices(std::move(choicesIn)),
              serialPairMask(juce::jlimit(0, 15, serialPairMaskIn)),
              refreshCallback(std::move(refreshCallbackIn)),
              targetCallback(std::move(targetCallbackIn)),
              deleteCallback(std::move(deleteCallbackIn))
        {
            titleLabel.setText("Seqwencer Targets", juce::dontSendNotification);
            titleLabel.setFont(
                juce::Font(juce::FontOptions(20.0f, juce::Font::bold)));
            titleLabel.setColour(juce::Label::textColourId,
                                 juce::Colours::white);
            addAndMakeVisible(titleLabel);

            helpLabel.setText(
                serialPairMask != 0
                    ? "A-H form four pairs. Each SERIAL pair mirrors its two "
                      "buttons; Parallel assignments remain saved."
                    : "Tick A-H independently. Header clicks sort only; click "
                      "the X beside a Macro to delete it.",
                juce::dontSendNotification);
            helpLabel.setColour(juce::Label::textColourId,
                                juce::Colours::lightgrey);
            addAndMakeVisible(helpLabel);

            searchEditor.setTextToShowWhenEmpty(
                "Search tabs, plug-ins or parameters...",
                juce::Colours::grey);
            searchEditor.setColour(juce::TextEditor::backgroundColourId,
                                   juce::Colour(0xFF151A23));
            searchEditor.setColour(juce::TextEditor::textColourId,
                                   juce::Colours::white);
            searchEditor.setColour(juce::TextEditor::outlineColourId,
                                   juce::Colours::white.withAlpha(0.25f));
            searchEditor.onTextChange = [this] { rebuildFilter(); };
            addAndMakeVisible(searchEditor);

            parameterTable.setModel(this);
            parameterTable.setRowHeight(28);
            parameterTable.setHeaderHeight(28);
            parameterTable.setOutlineThickness(1);
            parameterTable.setMultipleSelectionEnabled(false);
            parameterTable.setColour(juce::ListBox::backgroundColourId,
                                     juce::Colour(0xFF151A23));
            parameterTable.setColour(juce::ListBox::outlineColourId,
                                     juce::Colours::white.withAlpha(0.18f));
            auto& header = parameterTable.getHeader();
            header.addColumn("Tab", tabColumn, 58, 48, 90);
            header.addColumn("Plugin", pluginColumn, 235, 120, 420);
            header.addColumn("Parameter", parameterColumn, 365, 150, 600);
            header.addColumn("Targets", targetsColumn, 304, 272, 360);
            header.addColumn("Macro", macroColumn, 104, 92, 130);
            header.setSortColumnId(tabColumn, true);
            addAndMakeVisible(parameterTable);

            countLabel.setColour(juce::Label::textColourId,
                                 juce::Colours::lightgrey);
            addAndMakeVisible(countLabel);

            closeButton.setButtonText("Close");
            closeButton.onClick = [this] { closeDialog(); };
            addAndMakeVisible(closeButton);

            rebuildFilter();
            setSize(1120, 520);
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(juce::Colour(0xFF1D2230));

            if (filteredChoiceIndices.isEmpty())
            {
                g.setColour(juce::Colours::lightgrey);
                g.setFont(juce::Font(juce::FontOptions(14.0f)));
                g.drawFittedText(
                    choices.isEmpty()
                        ? "No automatable parameters are available. Load a "
                          "synth or effect into PHI first."
                        : "No parameters match this search.",
                    parameterTable.getBounds().reduced(20),
                    juce::Justification::centred,
                    3);
            }
        }

        void resized() override
        {
            auto area = getLocalBounds().reduced(16);
            titleLabel.setBounds(area.removeFromTop(30));
            helpLabel.setBounds(area.removeFromTop(24));
            area.removeFromTop(8);
            searchEditor.setBounds(area.removeFromTop(32));
            area.removeFromTop(10);

            auto footer = area.removeFromBottom(30);
            closeButton.setBounds(footer.removeFromRight(90));
            countLabel.setBounds(footer);
            area.removeFromBottom(10);
            parameterTable.setBounds(area);
        }

    private:
        enum ColumnIds
        {
            tabColumn = 1,
            pluginColumn,
            parameterColumn,
            targetsColumn,
            macroColumn
        };

        class TargetsCell final : public juce::Component
        {
        public:
            explicit TargetsCell(SeqwencerTargetBrowserContent& ownerIn)
                : owner(ownerIn)
            {
                for (int lane = 0; lane < 8; ++lane)
                {
                    auto button = std::make_unique<juce::ToggleButton>();
                    configureButton(
                        *button,
                        juce::String::charToString(
                            static_cast<juce::juce_wchar>('A' + lane)),
                        juce::Colour((lane & 1) == 0
                                         ? 0xFF57D6D0 : 0xFFFFA24C));
                    button->onClick = [this, lane]
                    {
                        owner.changeTarget(
                            choice, lane,
                            buttons[static_cast<std::size_t>(lane)]
                                ->getToggleState());
                    };
                    addAndMakeVisible(*button);
                    buttons[static_cast<std::size_t>(lane)] =
                        std::move(button);
                }
            }

            void paint(juce::Graphics& g) override
            {
                g.setColour(juce::Colours::white.withAlpha(0.16f));
                g.drawVerticalLine(getWidth() - 1,
                                   2.0f,
                                   (float) getHeight() - 2.0f);
            }

            void setChoice(const Choice& newChoice, int serialPairMask)
            {
                choice = newChoice;
                for (int lane = 0; lane < 8; ++lane)
                {
                    const auto pair = lane / 2;
                    const auto serial = (serialPairMask & (1 << pair)) != 0;
                    const auto storedLane = serial ? pair * 2 : lane;
                    auto* button = buttons[static_cast<std::size_t>(lane)].get();
                    button->setToggleState(
                        choice.targets[static_cast<std::size_t>(storedLane)],
                        juce::dontSendNotification);
                    const auto laneName = juce::String::charToString(
                        static_cast<juce::juce_wchar>('A' + lane));
                    button->setTooltip(serial
                        ? "Shared Seqwencer SERIAL pair target"
                        : "Seqwencer " + laneName + " target");
                }
            }

            void resized() override
            {
                auto area = getLocalBounds().reduced(4, 1);
                for (int lane = 0; lane < 8; ++lane)
                {
                    const auto remaining = 8 - lane;
                    const auto width = remaining > 1
                        ? area.getWidth() / remaining : area.getWidth();
                    buttons[static_cast<std::size_t>(lane)]->setBounds(
                        area.removeFromLeft(width));
                }
            }

        private:
            static void configureButton(juce::ToggleButton& button,
                                        const juce::String& text,
                                        juce::Colour accent)
            {
                button.setButtonText(text);
                button.setClickingTogglesState(true);
                button.setColour(juce::ToggleButton::textColourId,
                                 juce::Colours::white);
                button.setColour(juce::ToggleButton::tickColourId, accent);
                button.setColour(juce::ToggleButton::tickDisabledColourId,
                                 accent.withAlpha(0.35f));
            }

            SeqwencerTargetBrowserContent& owner;
            Choice choice;
            std::array<std::unique_ptr<juce::ToggleButton>, 8> buttons;
        };

        class MacroCell final : public juce::Component
        {
        public:
            explicit MacroCell(SeqwencerTargetBrowserContent& ownerIn)
                : owner(ownerIn)
            {
                deleteButton.setTooltip("Delete this PHI macro mapping");
                deleteButton.onClick = [this]
                {
                    if (choice.macroIndex >= 0)
                        owner.confirmDelete(choice);
                };
                addAndMakeVisible(deleteButton);
            }

            void setChoice(const Choice& newChoice)
            {
                choice = newChoice;
                const auto mapped = choice.macroIndex >= 0;
                deleteButton.setVisible(mapped);
                deleteButton.setTooltip(mapped
                    ? "Delete Macro "
                        + juce::String(choice.macroIndex + 1)
                              .paddedLeft('0', 3)
                        + " mapping"
                    : juce::String());
                repaint();
            }

            void paint(juce::Graphics& g) override
            {
                if (choice.macroIndex >= 0)
                {
                    g.setColour(juce::Colour(0xFF61D9C7));
                    g.setFont(juce::Font(juce::FontOptions(
                        12.5f, juce::Font::bold)));
                    g.drawFittedText(
                        juce::String(choice.macroIndex + 1)
                            .paddedLeft('0', 3),
                        getLocalBounds().withTrimmedRight(27).reduced(5, 1),
                        juce::Justification::centred,
                        1);
                }

                g.setColour(juce::Colours::white.withAlpha(0.10f));
                g.drawVerticalLine(getWidth() - 1,
                                   2.0f,
                                   (float) getHeight() - 2.0f);
            }

            void resized() override
            {
                deleteButton.setBounds(getWidth() - 27, 3, 23,
                                       juce::jmax(0, getHeight() - 6));
            }

        private:
            class DeleteButton final : public juce::Button
            {
            public:
                DeleteButton() : juce::Button("Delete Macro")
                {
                    setMouseCursor(juce::MouseCursor::PointingHandCursor);
                }

                void paintButton(juce::Graphics& g,
                                 bool highlighted,
                                 bool down) override
                {
                    auto colour = juce::Colour(0xFFE8A0A0);
                    if (highlighted || down)
                        colour = colour.brighter(0.25f);

                    const auto centre = getLocalBounds().toFloat().getCentre();
                    const auto radius = down ? 3.2f : 3.7f;
                    g.setColour(colour);
                    g.drawLine(centre.x - radius, centre.y - radius,
                               centre.x + radius, centre.y + radius, 1.5f);
                    g.drawLine(centre.x + radius, centre.y - radius,
                               centre.x - radius, centre.y + radius, 1.5f);
                }
            };

            SeqwencerTargetBrowserContent& owner;
            Choice choice;
            DeleteButton deleteButton;
        };

        int getNumRows() override
        {
            return filteredChoiceIndices.size();
        }

        const Choice* getChoiceForRow(int rowNumber) const
        {
            if (! juce::isPositiveAndBelow(
                    rowNumber, filteredChoiceIndices.size()))
            {
                return nullptr;
            }

            const auto choiceIndex = filteredChoiceIndices[rowNumber];
            return juce::isPositiveAndBelow(choiceIndex, choices.size())
                ? &choices.getReference(choiceIndex) : nullptr;
        }

        void paintRowBackground(juce::Graphics& g,
                                int rowNumber,
                                int width,
                                int height,
                                bool rowIsSelected) override
        {
            juce::ignoreUnused(width);
            if (rowIsSelected)
                g.fillAll(juce::Colour(0xFF385A72));
            else if ((rowNumber & 1) != 0)
                g.fillAll(juce::Colours::white.withAlpha(0.025f));

            g.setColour(juce::Colours::white.withAlpha(0.08f));
            g.drawHorizontalLine(height - 1, 0.0f, (float) width);
        }

        void paintCell(juce::Graphics& g,
                       int rowNumber,
                       int columnId,
                       int width,
                       int height,
                       bool) override
        {
            const auto* choice = getChoiceForRow(rowNumber);
            if (choice == nullptr || columnId == targetsColumn
                || columnId == macroColumn)
                return;

            juce::String text;
            auto justification = juce::Justification::centredLeft;
            if (columnId == tabColumn)
            {
                text = juce::String(choice->tabIndex + 1);
                justification = juce::Justification::centred;
            }
            else if (columnId == pluginColumn)
            {
                text = choice->pluginName;
            }
            else if (columnId == parameterColumn)
            {
                text = choice->parameterName;
            }
            g.setColour(juce::Colours::white);
            g.setFont(juce::Font(juce::FontOptions(
                12.5f, juce::Font::plain)));
            g.drawFittedText(text,
                             juce::Rectangle<int>(0, 0, width, height)
                                 .reduced(8, 1),
                             justification,
                             1);

            g.setColour(juce::Colours::white.withAlpha(0.06f));
            g.drawVerticalLine(width - 1, 2.0f, (float) height - 2.0f);
        }

        juce::Component* refreshComponentForCell(
            int rowNumber,
            int columnId,
            bool,
            juce::Component* existingComponentToUpdate) override
        {
            if (columnId != targetsColumn && columnId != macroColumn)
                return nullptr;

            if (columnId == targetsColumn)
            {
                auto* cell = dynamic_cast<TargetsCell*>(existingComponentToUpdate);
                if (cell == nullptr)
                {
                    delete existingComponentToUpdate;
                    cell = new TargetsCell(*this);
                }

                if (const auto* choice = getChoiceForRow(rowNumber))
                    cell->setChoice(*choice, serialPairMask);
                return cell;
            }

            auto* cell = dynamic_cast<MacroCell*>(existingComponentToUpdate);
            if (cell == nullptr)
            {
                delete existingComponentToUpdate;
                cell = new MacroCell(*this);
            }

            if (const auto* choice = getChoiceForRow(rowNumber))
                cell->setChoice(*choice);
            return cell;
        }

        void sortOrderChanged(int newSortColumnId,
                              bool isForwards) override
        {
            sortColumn = juce::jlimit(static_cast<int>(tabColumn),
                                      static_cast<int>(macroColumn),
                                      newSortColumnId);
            sortForwards = isForwards;
            rebuildFilter();
        }

        int compareChoices(const Choice& first,
                           const Choice& second) const
        {
            auto result = 0;
            if (sortColumn == tabColumn)
                result = first.tabIndex - second.tabIndex;
            else if (sortColumn == pluginColumn)
                result = first.pluginName.compareNatural(second.pluginName);
            else if (sortColumn == parameterColumn)
                result = first.parameterName.compareNatural(second.parameterName);
            else if (sortColumn == targetsColumn)
            {
                const auto visibleMask = [this](const Choice& choice)
                {
                    auto mask = 0;
                    for (int lane = 0; lane < 8; ++lane)
                    {
                        const auto pair = lane / 2;
                        const auto storedLane =
                            (serialPairMask & (1 << pair)) != 0
                                ? pair * 2 : lane;
                        if (choice.targets[static_cast<std::size_t>(storedLane)])
                            mask |= 1 << lane;
                    }
                    return mask;
                };
                const auto firstMask = visibleMask(first);
                const auto secondMask = visibleMask(second);
                result = firstMask - secondMask;
            }
            else if (sortColumn == macroColumn)
            {
                const auto firstMacro = first.macroIndex >= 0
                    ? first.macroIndex : 1000;
                const auto secondMacro = second.macroIndex >= 0
                    ? second.macroIndex : 1000;
                result = firstMacro - secondMacro;
            }

            if (result == 0)
                result = first.pluginName.compareNatural(second.pluginName);
            if (result == 0)
                result = first.parameterName.compareNatural(second.parameterName);
            if (result == 0)
                result = first.parameterIndex - second.parameterIndex;
            return sortForwards ? result : -result;
        }

        void rebuildFilter()
        {
            filteredChoiceIndices.clearQuick();
            const auto query = searchEditor.getText().trim().toLowerCase();

            for (int choiceIndex = 0; choiceIndex < choices.size(); ++choiceIndex)
            {
                const auto& choice = choices.getReference(choiceIndex);
                const auto searchable =
                    (juce::String(choice.tabIndex + 1) + " "
                     + choice.tabName + " " + choice.pluginName + " "
                     + choice.parameterName).toLowerCase();
                if (query.isEmpty() || searchable.contains(query))
                    filteredChoiceIndices.add(choiceIndex);
            }

            std::sort(filteredChoiceIndices.begin(),
                      filteredChoiceIndices.end(),
                      [this](int firstIndex, int secondIndex)
                      {
                          return compareChoices(
                                     choices.getReference(firstIndex),
                                     choices.getReference(secondIndex)) < 0;
                      });

            countLabel.setText(
                juce::String(filteredChoiceIndices.size())
                    + (filteredChoiceIndices.size() == 1
                           ? " parameter" : " parameters"),
                juce::dontSendNotification);
            parameterTable.updateContent();
            repaint();
        }

        void refreshChoices()
        {
            if (refreshCallback)
                choices = refreshCallback();
            rebuildFilter();
        }

        void changeTarget(const Choice& choice, int lane, bool assigned)
        {
            if (! targetCallback)
                return;

            juce::String errorMessage;
            if (! targetCallback(choice, lane, assigned, errorMessage))
            {
                showError(errorMessage.isNotEmpty()
                    ? errorMessage
                    : "PHI could not change that Seqwencer target.");
            }
            refreshChoices();
        }

        void confirmDelete(const Choice& choice)
        {
            juce::Component::SafePointer<SeqwencerTargetBrowserContent>
                safeThis(this);
            juce::AlertWindow::showOkCancelBox(
                juce::MessageBoxIconType::WarningIcon,
                "Delete Macro Mapping",
                "Delete Macro "
                    + juce::String(choice.macroIndex + 1).paddedLeft('0', 3)
                    + " from " + choice.pluginName + " / "
                    + choice.parameterName + "?\n\nThis also removes its "
                      "Seqwencer A and B assignments.",
                "Delete",
                "Cancel",
                nullptr,
                juce::ModalCallbackFunction::create(
                    [safeThis, choice](int result)
                    {
                        if (safeThis == nullptr || result == 0)
                            return;

                        juce::String errorMessage;
                        if (! safeThis->deleteCallback
                            || ! safeThis->deleteCallback(choice, errorMessage))
                        {
                            safeThis->showError(errorMessage.isNotEmpty()
                                ? errorMessage
                                : "PHI could not delete that macro mapping.");
                        }
                        safeThis->refreshChoices();
                    }));
        }

        void showError(const juce::String& message)
        {
            juce::AlertWindow::showMessageBoxAsync(
                juce::MessageBoxIconType::WarningIcon,
                "Seqwencer Targets",
                message);
        }

        void closeDialog()
        {
            if (auto* parent = findParentComponentOfClass<juce::DialogWindow>())
                parent->exitModalState(0);
        }

        juce::Array<Choice> choices;
        juce::Array<int> filteredChoiceIndices;
        int serialPairMask = 0;
        int sortColumn = tabColumn;
        bool sortForwards = true;
        RefreshCallback refreshCallback;
        TargetCallback targetCallback;
        DeleteCallback deleteCallback;
        juce::Label titleLabel;
        juce::Label helpLabel;
        juce::TextEditor searchEditor;
        juce::TableListBox parameterTable;
        juce::Label countLabel;
        juce::TextButton closeButton;
    };

    class PluginDiagnosticsDialogContent final : public juce::Component
    {
    public:
        explicit PluginDiagnosticsDialogContent(const juce::String& diagnosticsTextIn)
            : diagnosticsText(diagnosticsTextIn)
        {
            titleLabel.setText("Plugin Diagnostics", juce::dontSendNotification);
            titleLabel.setJustificationType(juce::Justification::centredLeft);
            titleLabel.setFont(juce::Font(juce::FontOptions(18.0f, juce::Font::bold)));
            titleLabel.setColour(juce::Label::textColourId, juce::Colours::white);
            addAndMakeVisible(titleLabel);

            diagnosticsEditor.setMultiLine(true);
            diagnosticsEditor.setReadOnly(true);
            diagnosticsEditor.setScrollbarsShown(true);
            diagnosticsEditor.setCaretVisible(false);
            diagnosticsEditor.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xFF161B24));
            diagnosticsEditor.setColour(juce::TextEditor::textColourId, juce::Colours::white);
            diagnosticsEditor.setColour(juce::TextEditor::outlineColourId, juce::Colours::white.withAlpha(0.22f));
            diagnosticsEditor.setText(diagnosticsText, juce::dontSendNotification);
            diagnosticsEditor.applyFontToAllText(juce::Font(juce::FontOptions(13.0f)));
            addAndMakeVisible(diagnosticsEditor);

            copyButton.setButtonText("Copy");
            copyButton.onClick = [this]
            {
                juce::SystemClipboard::copyTextToClipboard(diagnosticsText);
            };
            addAndMakeVisible(copyButton);

            closeButton.setButtonText("Close");
            closeButton.onClick = [this]
            {
                if (auto* parent = findParentComponentOfClass<juce::DialogWindow>())
                    parent->exitModalState(0);
            };
            addAndMakeVisible(closeButton);

            setSize(640, 500);
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(juce::Colour(0xFF1D2230));
        }

        void resized() override
        {
            auto area = getLocalBounds().reduced(14);

            titleLabel.setBounds(area.removeFromTop(28));
            area.removeFromTop(8);

            auto buttonRow = area.removeFromBottom(30);
            closeButton.setBounds(buttonRow.removeFromRight(90));
            buttonRow.removeFromRight(8);
            copyButton.setBounds(buttonRow.removeFromRight(90));

            area.removeFromBottom(10);
            diagnosticsEditor.setBounds(area);
        }

    private:
        juce::String diagnosticsText;
        juce::Label titleLabel;
        juce::TextEditor diagnosticsEditor;
        juce::TextButton copyButton;
        juce::TextButton closeButton;
    };

    class PresetLoadReportDialogContent final : public juce::Component
    {
    public:
        PresetLoadReportDialogContent(const juce::String& reportTextIn,
                                      bool showLocateButtonIn,
                                      std::function<void()> locateMissingCallbackIn)
            : reportText(reportTextIn),
              showLocateButton(showLocateButtonIn),
              locateMissingCallback(std::move(locateMissingCallbackIn))
        {
            titleLabel.setText("Preset Load Report", juce::dontSendNotification);
            titleLabel.setJustificationType(juce::Justification::centredLeft);
            titleLabel.setFont(juce::Font(juce::FontOptions(18.0f, juce::Font::bold)));
            titleLabel.setColour(juce::Label::textColourId, juce::Colours::white);
            addAndMakeVisible(titleLabel);

            reportEditor.setMultiLine(true);
            reportEditor.setReadOnly(true);
            reportEditor.setScrollbarsShown(true);
            reportEditor.setCaretVisible(false);
            reportEditor.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xFF161B24));
            reportEditor.setColour(juce::TextEditor::textColourId, juce::Colours::white);
            reportEditor.setColour(juce::TextEditor::outlineColourId, juce::Colours::white.withAlpha(0.22f));
            reportEditor.setText(reportText, juce::dontSendNotification);
            reportEditor.applyFontToAllText(juce::Font(juce::FontOptions(13.0f)));
            addAndMakeVisible(reportEditor);

            if (showLocateButton)
            {
                locateMissingButton.setButtonText("Locate Missing Plugins");
                locateMissingButton.onClick = [this]
                {
                    auto callback = locateMissingCallback;

                    if (auto* parent = findParentComponentOfClass<juce::DialogWindow>())
                        parent->exitModalState(0);

                    if (callback)
                        callback();
                };
                addAndMakeVisible(locateMissingButton);
            }

            copyButton.setButtonText("Copy");
            copyButton.onClick = [this]
            {
                juce::SystemClipboard::copyTextToClipboard(reportText);
            };
            addAndMakeVisible(copyButton);

            closeButton.setButtonText("Close");
            closeButton.onClick = [this]
            {
                if (auto* parent = findParentComponentOfClass<juce::DialogWindow>())
                    parent->exitModalState(0);
            };
            addAndMakeVisible(closeButton);

            setSize(680, 540);
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(juce::Colour(0xFF1D2230));
        }

        void resized() override
        {
            auto area = getLocalBounds().reduced(14);

            titleLabel.setBounds(area.removeFromTop(28));
            area.removeFromTop(8);

            auto buttonRow = area.removeFromBottom(30);
            closeButton.setBounds(buttonRow.removeFromRight(90));
            buttonRow.removeFromRight(8);
            copyButton.setBounds(buttonRow.removeFromRight(90));

            if (showLocateButton)
            {
                buttonRow.removeFromRight(8);
                locateMissingButton.setBounds(buttonRow.removeFromRight(170));
            }

            area.removeFromBottom(10);
            reportEditor.setBounds(area);
        }

    private:
        juce::String reportText;
        bool showLocateButton = false;
        std::function<void()> locateMissingCallback;
        juce::Label titleLabel;
        juce::TextEditor reportEditor;
        juce::TextButton locateMissingButton;
        juce::TextButton copyButton;
        juce::TextButton closeButton;
    };

    class MidiOutputSettingsDialogContent final
        : public juce::Component
    {
    public:
        explicit MidiOutputSettingsDialogContent(
            PolyHostPluginProcessor& processorIn)
            : processor(processorIn)
        {
            setOpaque(true);
            setSize(480, 250);

            const auto textColour =
                juce::Colours::white;

            outputGroup.setText(
                "MIDI Output to Host");

            outputGroup.setColour(
                juce::GroupComponent::textColourId,
                textColour);

            outputGroup.setColour(
                juce::GroupComponent::outlineColourId,
                juce::Colours::white.withAlpha(0.18f));

            addAndMakeVisible(outputGroup);

            sendGeneratedButton.setButtonText(
                "Send generated MIDI to host");

            sendGeneratedButton.setClickingTogglesState(
                true);

            sendGeneratedButton.setToggleState(
                processor.getSendGeneratedMidiToHost(),
                juce::dontSendNotification);

            sendGeneratedButton.setColour(
                juce::ToggleButton::textColourId,
                textColour);

            sendGeneratedButton.setTooltip(
                "Return MIDI created or changed by hosted plugins to the DAW.");

            sendGeneratedButton.onClick = [this]
            {
                processor.setSendGeneratedMidiToHost(
                    sendGeneratedButton.getToggleState());
            };

            addAndMakeVisible(sendGeneratedButton);

            midiThruButton.setButtonText(
                "MIDI Thru");

            midiThruButton.setClickingTogglesState(
                true);

            midiThruButton.setToggleState(
                processor.getMidiThruEnabled(),
                juce::dontSendNotification);

            midiThruButton.setColour(
                juce::ToggleButton::textColourId,
                textColour);

            midiThruButton.setTooltip(
                "Forward incoming DAW MIDI back to PHI's MIDI output.");

            midiThruButton.onClick = [this]
            {
                processor.setMidiThruEnabled(
                    midiThruButton.getToggleState());
            };

            addAndMakeVisible(midiThruButton);

            informationLabel.setText(
                "Generated MIDI is produced by hosted arpeggiators, "
                "sequencers and MIDI effects. MIDI Thru also forwards "
                "the original MIDI received from the DAW and may create "
                "duplicate notes if the DAW routes that output back to PHI.",
                juce::dontSendNotification);

            informationLabel.setJustificationType(
                juce::Justification::topLeft);

            informationLabel.setColour(
                juce::Label::textColourId,
                juce::Colours::lightgrey);

            addAndMakeVisible(informationLabel);

            closeButton.setButtonText("Close");

            closeButton.onClick = [this]
            {
                if (auto* parent =
                        findParentComponentOfClass<
                            juce::DialogWindow>())
                {
                    parent->exitModalState(0);
                }
            };

            addAndMakeVisible(closeButton);
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(juce::Colour(0xFF4A4A4A));

            auto panelArea =
                outputGroup.getBounds().toFloat();

            panelArea.removeFromTop(10.0f);
            panelArea.removeFromLeft(4.0f);
            panelArea.removeFromRight(4.0f);
            panelArea.removeFromBottom(4.0f);

            g.setColour(juce::Colour(0xFF575757));
            g.fillRoundedRectangle(
                panelArea,
                4.0f);
        }

        void resized() override
        {
            auto area =
                getLocalBounds().reduced(14);

            auto buttonArea =
                area.removeFromBottom(30);

            closeButton.setBounds(
                buttonArea.removeFromRight(90));

            area.removeFromBottom(10);

            outputGroup.setBounds(area);

            auto groupArea =
                area.reduced(14);

            groupArea.removeFromTop(8);

            sendGeneratedButton.setBounds(
                groupArea.removeFromTop(28));

            midiThruButton.setBounds(
                groupArea.removeFromTop(28));

            groupArea.removeFromTop(8);

            informationLabel.setBounds(
                groupArea);
        }

    private:
        PolyHostPluginProcessor& processor;
        juce::GroupComponent outputGroup;
        juce::ToggleButton sendGeneratedButton;
        juce::ToggleButton midiThruButton;
        juce::Label informationLabel;
        juce::TextButton closeButton;
    };

    class PointerEditOverlayContent final : public juce::Component,
                                            private juce::Timer
    {
    public:
        explicit PointerEditOverlayContent(MainView& ownerIn)
            : owner(ownerIn)
        {
            setInterceptsMouseClicks(true, true);
            setWantsKeyboardFocus(false);
            setMouseClickGrabsKeyboardFocus(false);

           #if JUCE_WINDOWS
            startTimerHz(60);
           #endif

            snapXEnabled = owner.getAppSettings().getPointerControlSnapXEnabled();
            snapYEnabled = owner.getAppSettings().getPointerControlSnapYEnabled();

            addAndMakeVisible(saveGlobalButton);
            addAndMakeVisible(saveAsGlobalButton);
            addAndMakeVisible(deleteMapButton);

            saveGlobalButton.setTooltip("Save current pointer map to the selected map");
            saveAsGlobalButton.setTooltip("Save current pointer map as a new map file");
            deleteMapButton.setTooltip("Delete the selected pointer map file");

            saveGlobalButton.onHoverStart = [this]
            {
                owner.showTemporaryStatusMessage("Save current pointer map to the selected map");
            };

            saveAsGlobalButton.onHoverStart = [this]
            {
                owner.showTemporaryStatusMessage("Save current pointer map as a new map file");
            };

            deleteMapButton.onHoverStart = [this]
            {
                owner.showTemporaryStatusMessage("Delete the selected pointer map file");
            };

            saveGlobalButton.onHoverEnd = [] {};
            saveAsGlobalButton.onHoverEnd = [] {};
            deleteMapButton.onHoverEnd = [] {};

            saveGlobalButton.onClick = [this]
            {
                auto& core = owner.getProcessor().getCore();
                const int tabIndex = core.getSelectedTabIndex();

                if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                    return;

                if (! core.tabHasGlobalPointerMap(tabIndex))
                {
                    if (core.saveCurrentPointerMapToGlobalFile(
                            tabIndex))
                    {
                        owner.showTemporaryStatusMessage(
                            "New pointer map saved: "
                            + core.getSelectedGlobalPointerMapDisplayName(
                                tabIndex));

                        owner.refreshPointerMapSelector();
                    }
                    else
                    {
                        owner.showTemporaryStatusMessage(
                            "Failed to save new pointer map");
                    }

                    repaint();
                    return;
                }

                auto mapName = core.getSelectedGlobalPointerMapDisplayName(tabIndex).trim();
                const auto relativePath = core.getSelectedGlobalPointerMapRelativePath(tabIndex).trim();

                if (mapName.isEmpty())
                    mapName = "selected pointer map";

                juce::String message;
                message << "Overwrite this pointer map file?\n\n";
                message << "Map: " << mapName;

                if (relativePath.isNotEmpty())
                    message << "\nFile: " << relativePath;

                const bool confirmed = juce::AlertWindow::showOkCancelBox(
                    juce::AlertWindow::WarningIcon,
                    "Overwrite Pointer Map",
                    message,
                    "Overwrite",
                    "Cancel",
                    owner.getWindowCenterTarget());

                if (! confirmed)
                {
                    owner.showTemporaryStatusMessage("Pointer map save cancelled");
                    repaint();
                    return;
                }

                if (core.saveCurrentPointerMapToGlobalFile(tabIndex))
                {
                    owner.showTemporaryStatusMessage("Pointer map saved: "
                                                     + core.getSelectedGlobalPointerMapDisplayName(tabIndex));
                    owner.refreshPointerMapSelector();
                }
                else
                {
                    owner.showTemporaryStatusMessage("Failed to save pointer map");
                }

                repaint();
            };

            saveAsGlobalButton.onClick = [this]
            {
                auto& core = owner.getProcessor().getCore();
                const int tabIndex = core.getSelectedTabIndex();

                if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                    return;

                auto suggestedName = core.getSelectedGlobalPointerMapDisplayName(tabIndex).trim();

                if (suggestedName.isEmpty())
                    suggestedName = "New Pointer Map";

                for (;;)
                {
                    juce::AlertWindow namePrompt("Save New Pointer Map",
                                                 "Enter a filename for the new external pointer map.\n\n"
                                                 "Example: Sylenth1 - Original Skin\n\n"
                                                 "The file will be saved in the PointerMaps folder.",
                                                 juce::AlertWindow::QuestionIcon);

                    namePrompt.addTextEditor("mapFileName", suggestedName, "Filename:");
                    namePrompt.addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
                    namePrompt.addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

                    if (namePrompt.runModalLoop() != 1)
                    {
                        owner.showTemporaryStatusMessage("New pointer map save cancelled");
                        repaint();
                        return;
                    }

                    const auto mapFileName = namePrompt.getTextEditorContents("mapFileName").trim();

                    if (mapFileName.isEmpty())
                    {
                        owner.showTemporaryStatusMessage("Pointer map filename cannot be empty");
                        suggestedName = "New Pointer Map";
                        continue;
                    }

                    const bool fileAlreadyExists = core.pointerMapFileNameExists(mapFileName);
                    bool allowOverwriteExisting = false;

                    if (fileAlreadyExists)
                    {
                        juce::String message;
                        message << "A pointer map file with this name already exists:\n\n";
                        message << mapFileName << "\n\n";
                        message << "Overwrite the existing file?";

                        const bool confirmedOverwrite = juce::AlertWindow::showOkCancelBox(
                            juce::AlertWindow::WarningIcon,
                            "Overwrite Existing Pointer Map",
                            message,
                            "Overwrite",
                            "Choose Another Name",
                            owner.getWindowCenterTarget());

                        if (! confirmedOverwrite)
                        {
                            suggestedName = mapFileName;
                            continue;
                        }

                        allowOverwriteExisting = true;
                    }

                    if (core.saveCurrentPointerMapAsNewGlobalFile(tabIndex,
                                                                  mapFileName,
                                                                  allowOverwriteExisting))
                    {
                        owner.showTemporaryStatusMessage((allowOverwriteExisting ? "Pointer map overwritten: "
                                                                                 : "New pointer map saved: ")
                                                         + core.getSelectedGlobalPointerMapDisplayName(tabIndex));
                        owner.refreshPointerMapSelector();
                    }
                    else
                    {
                        owner.showTemporaryStatusMessage("Failed to save new pointer map");
                    }

                    repaint();
                    return;
                }
            };

            deleteMapButton.onClick = [this]
            {
                auto& core = owner.getProcessor().getCore();
                const int tabIndex = core.getSelectedTabIndex();

                if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                    return;

                auto mapName = core.getSelectedGlobalPointerMapDisplayName(tabIndex).trim();
                const auto relativePath = core.getSelectedGlobalPointerMapRelativePath(tabIndex).trim();

                if (mapName.isEmpty())
                    mapName = "selected pointer map";

                juce::String message;
                message << "Delete this pointer map file?\n\n";
                message << "Map: " << mapName;

                if (relativePath.isNotEmpty())
                    message << "\nFile: " << relativePath;

                message << "\n\nThis permanently deletes the map XML file from the PointerMaps folder.";

                const bool confirmed = juce::AlertWindow::showOkCancelBox(
                    juce::AlertWindow::WarningIcon,
                    "Delete Pointer Map",
                    message,
                    "Delete Map",
                    "Cancel",
                    owner.getWindowCenterTarget());

                if (! confirmed)
                    return;

                juce::String deletedMapName;

                if (core.deleteSelectedGlobalPointerMapFile(tabIndex, &deletedMapName))
                {
                    owner.showTemporaryStatusMessage("Pointer map deleted: "
                                                     + (deletedMapName.isNotEmpty() ? deletedMapName : mapName));
                    owner.refreshPointerMapSelector();
                    owner.repaint();
                }
                else
                {
                    owner.showTemporaryStatusMessage("No selected pointer map file was deleted");
                }

                repaint();
            };
        }

        void resized() override
        {
            saveGlobalButton.setBounds(getSaveGlobalButtonBounds());
            saveAsGlobalButton.setBounds(getSaveAsGlobalButtonBounds());
            deleteMapButton.setBounds(getDeleteMapButtonBounds());
        }

        void paint(juce::Graphics& g) override
        {
            saveGlobalButton.setBounds(getSaveGlobalButtonBounds());
            saveAsGlobalButton.setBounds(getSaveAsGlobalButtonBounds());
            deleteMapButton.setBounds(getDeleteMapButtonBounds());

            auto& core = owner.getProcessor().getCore();
            const int tabIndex = core.getSelectedTabIndex();

            saveGlobalButton.setActiveState(core.tabHasGlobalPointerMap(tabIndex));

            const auto overlayAlpha = (juce::uint8) juce::jlimit(0, 150,
                owner.getAppSettings().getPointerControlOverlayTransparency());

            g.fillAll(juce::Colour::fromRGBA(0, 0, 0, overlayAlpha));

            auto bounds = getLocalBounds();
            auto banner = bounds.removeFromTop(24);

            g.setColour(juce::Colours::black.withAlpha(0.45f));
            g.fillRect(banner);

            g.setColour(juce::Colours::white);
            g.setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
            g.drawText("Pointer Control Edit Mode",
                       banner.reduced(8, 0),
                       juce::Justification::centred);

            if (juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
            {
                const auto& zones = core.getTabPointerFreeZones(tabIndex);

                for (int i = 0; i < zones.size(); ++i)
                    drawFreeZone(g, zones.getReference(i), false);
            }

            if (freeZonePreviewActive)
                drawFreeZone(g, getCurrentFreeZonePreview(), true);

            if (owner.getAppSettings().getPointerControlShowCrosshair() && hasHoverPosition)
            {
                const auto crosshairPos = previewActive ? previewPosition : hoverPosition;

                const int crossX = juce::jlimit(0, getWidth() - 1, (int) std::round(crosshairPos.x));
                const int crossY = juce::jlimit(0, getHeight() - 1, (int) std::round(crosshairPos.y));

                g.setColour(owner.getAppSettings().getPointerControlCrosshairColour());
                g.fillRect(0, crossY, getWidth(), 1);
                g.fillRect(crossX, 0, 1, getHeight());
            }

            if (juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
            {
                const auto& points = core.getTabPointerJumpPoints(tabIndex);

                g.setColour(owner.getAppSettings().getPointerControlPointColour());

                for (int i = 0; i < points.size(); ++i)
                {
                    const auto& point = points.getReference(i);

                    const float pointSize = (float) owner.getAppSettings().getPointerControlPointSize();
                    const float halfSize = pointSize * 0.5f;

                    auto r = juce::Rectangle<float>(point.x - halfSize,
                                                    point.y - halfSize,
                                                    pointSize,
                                                    pointSize);
                    g.fillRect(r);
                }
            }

            if (previewActive)
            {
                const float pointSize = (float) owner.getAppSettings().getPointerControlPointSize();
                const float previewSize = pointSize + 2.0f;
                const float previewHalfSize = previewSize * 0.5f;

                g.setColour(owner.getAppSettings().getPointerControlPreviewColour().withAlpha(0.9f));

                auto previewRect = juce::Rectangle<float>(previewPosition.x - previewHalfSize,
                                                          previewPosition.y - previewHalfSize,
                                                          previewSize,
                                                          previewSize);
                g.fillRect(previewRect);
            }

            auto bottomBar = getBottomBarBounds();

            g.setColour(juce::Colours::black.withAlpha(0.45f));
            g.fillRect(bottomBar);

            drawSnapButton(g, getSnapXButtonBounds(), "Snap X", snapXEnabled);
            drawSnapButton(g, getSnapYButtonBounds(), "Snap Y", snapYEnabled);

            const int selectedTabIndex = tabIndex;
            float currentTolerance = 30.0f;

            if (juce::isPositiveAndBelow(selectedTabIndex, core.getNumTabs()))
                currentTolerance = core.getTabPointerLaneTolerance(selectedTabIndex);

            g.setColour(juce::Colours::white.withAlpha(0.85f));
            g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::plain)));

            const juce::String infoText =
                "Free Zones: " + juce::String(core.getTabPointerFreeZones(selectedTabIndex).size())
                + "  |  Tol (CC"
                + juce::String(owner.getAppSettings().getPointerControlToleranceCcNumber())
                + "): " + juce::String(currentTolerance, 1);

            auto textLayoutBar = bottomBar.reduced(8, 0);
            auto infoArea = textLayoutBar.removeFromRight(230);

            g.drawText(infoText,
                       infoArea,
                       juce::Justification::centredRight,
                       true);
        }

        void mouseMove(const juce::MouseEvent& event) override
        {
            hoverPosition = event.position;
            hasHoverPosition = true;

            const auto mousePos = event.position.toInt();
            const bool overSnapX = getSnapXButtonBounds().contains(mousePos);
            const bool overSnapY = getSnapYButtonBounds().contains(mousePos);

            if (overSnapX)
            {
                if (! hoverShowingSnapXHelp)
                {
                    owner.showTemporaryStatusMessage("Snap X: align new points to the X positions of nearby saved points");
                    hoverShowingSnapXHelp = true;
                    hoverShowingSnapYHelp = false;
                }
            }
            else if (overSnapY)
            {
                if (! hoverShowingSnapYHelp)
                {
                    owner.showTemporaryStatusMessage("Snap Y: align new points to the Y positions of nearby saved points");
                    hoverShowingSnapYHelp = true;
                    hoverShowingSnapXHelp = false;
                }
            }
            else
            {
                hoverShowingSnapXHelp = false;
                hoverShowingSnapYHelp = false;

                owner.showTemporaryStatusMessage("Position: X="
                                                 + juce::String((int) std::round(event.position.x))
                                                 + " Y="
                                                 + juce::String((int) std::round(event.position.y)));
            }

            repaint();
        }

        void mouseExit(const juce::MouseEvent&) override
        {
            hasHoverPosition = false;
            hoverShowingSnapXHelp = false;
            hoverShowingSnapYHelp = false;
            repaint();
        }

        void mouseWheelMove(const juce::MouseEvent& event,
                            const juce::MouseWheelDetails& wheel) override
        {
            if (getLocalBounds().contains(event.position.toInt()))
            {
                const float delta = wheel.deltaY != 0.0f ? wheel.deltaY : wheel.deltaX;

                if (delta != 0.0f)
                    owner.selectAdjacentPointerMap(delta < 0.0f ? 1 : -1);

                return;
            }

            juce::Component::mouseWheelMove(event, wheel);
        }

        void timerCallback() override
        {
           #if JUCE_WINDOWS
            const bool backButtonDown = (GetAsyncKeyState(polyHostVkXButton1) & 0x8000) != 0;
            const bool forwardButtonDown = (GetAsyncKeyState(polyHostVkXButton2) & 0x8000) != 0;

            if (backButtonDown && ! backMouseButtonWasDown)
            {
                snapYEnabled = ! snapYEnabled;
                owner.getAppSettings().setPointerControlSnapYEnabled(snapYEnabled);
                owner.showTemporaryStatusMessage("Snap Y " + juce::String(snapYEnabled ? "enabled" : "disabled"));
                repaint();
            }

            if (forwardButtonDown && ! forwardMouseButtonWasDown)
            {
                snapXEnabled = ! snapXEnabled;
                owner.getAppSettings().setPointerControlSnapXEnabled(snapXEnabled);
                owner.showTemporaryStatusMessage("Snap X " + juce::String(snapXEnabled ? "enabled" : "disabled"));
                repaint();
            }

            backMouseButtonWasDown = backButtonDown;
            forwardMouseButtonWasDown = forwardButtonDown;
           #endif
        }

        void mouseDown(const juce::MouseEvent& event) override
        {
            if (event.mods.isMiddleButtonDown())
            {
                owner.closePointerEditOverlayFromMouse();
                return;
            }

            if (getSnapXButtonBounds().contains(event.position.toInt()))
            {
                snapXEnabled = !snapXEnabled;
                owner.getAppSettings().setPointerControlSnapXEnabled(snapXEnabled);
                repaint();
                return;
            }

            if (getSnapYButtonBounds().contains(event.position.toInt()))
            {
                snapYEnabled = !snapYEnabled;
                owner.getAppSettings().setPointerControlSnapYEnabled(snapYEnabled);
                repaint();
                return;
            }

            if (getBottomBarBounds().contains(event.position.toInt()))
                return;

            constexpr float hitRadius = 6.0f;

            hoverPosition = event.position;
            hasHoverPosition = true;
            previewPosition = event.position;
            previewActive = false;
            pendingDeletePointIndex = -1;

            if (event.mods.isRightButtonDown())
            {
                auto& core = owner.getProcessor().getCore();
                const int tabIndex = core.getSelectedTabIndex();

                owner.setPointerEditGestureActive(true);
                freeZoneDragActive = true;
                freeZonePreviewActive = true;
                freeZoneClearCandidate = false;
                freeZoneClearIndex = -1;
                freeZoneStart = event.position;
                freeZoneEnd = event.position;

                if (juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                    freeZoneClearIndex = findFreeZoneAt(event.position);

                if (freeZoneClearIndex >= 0)
                {
                    freeZoneClearCandidate = true;
                    owner.showTemporaryStatusMessage("Right-click release clears this free zone. Drag to add another zone.");
                }
                else
                {
                    owner.showTemporaryStatusMessage("Right-drag to add a pointer free zone");
                }

                repaint();
                return;
            }

            if (event.mods.isLeftButtonDown())
            {
                owner.setPointerEditGestureActive(true);
                pendingDeletePointIndex = findPointAt(event.position, hitRadius);
                previewActive = true;
                repaint();
            }
        }

        void mouseDrag(const juce::MouseEvent& event) override
        {
            if (freeZoneDragActive)
            {
                freeZoneEnd = event.position;
                hoverPosition = event.position;
                hasHoverPosition = true;

                if (freeZoneStart.getDistanceFrom(freeZoneEnd) > 4.0f)
                    freeZoneClearCandidate = false;

                const auto zone = getCurrentFreeZonePreview();
                owner.showTemporaryStatusMessage("Free Zone: "
                                                 + juce::String((int) std::round(zone.getWidth()))
                                                 + " x "
                                                 + juce::String((int) std::round(zone.getHeight())));
                repaint();
                return;
            }

            if (! previewActive)
                return;

            previewPosition = applySnapToPosition(event.position);
            hoverPosition = event.position;
            hasHoverPosition = true;

            owner.showTemporaryStatusMessage("Position: X="
                                             + juce::String((int) std::round(previewPosition.x))
                                             + " Y="
                                             + juce::String((int) std::round(previewPosition.y)));
            repaint();
        }

        void mouseUp(const juce::MouseEvent& event) override
        {
            owner.setPointerEditGestureActive(false);

            auto& core = owner.getProcessor().getCore();
            const int tabIndex = core.getSelectedTabIndex();

            if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
            {
                previewActive = false;
                pendingDeletePointIndex = -1;
                freeZoneDragActive = false;
                freeZonePreviewActive = false;
                freeZoneClearCandidate = false;
                freeZoneClearIndex = -1;
                repaint();
                return;
            }

            if (freeZoneDragActive)
            {
                const float dragDistance = freeZoneStart.getDistanceFrom(freeZoneEnd);

                if (freeZoneClearCandidate && dragDistance <= 4.0f && freeZoneClearIndex >= 0)
                {
                    if (core.removeTabPointerFreeZoneAt(tabIndex, freeZoneClearIndex))
                        owner.showTemporaryStatusMessage("Pointer free zone removed");
                    else
                        owner.showTemporaryStatusMessage("No pointer free zone removed");
                }
                else
                {
                    auto zone = getCurrentFreeZonePreview();

                    if (zone.getWidth() >= 8.0f && zone.getHeight() >= 8.0f)
                    {
                        core.addTabPointerFreeZone(tabIndex, zone);
                        owner.showTemporaryStatusMessage("Pointer free zone added");
                    }
                    else
                    {
                        owner.showTemporaryStatusMessage("Pointer free zone needs a larger drag area");
                    }
                }

                freeZoneDragActive = false;
                freeZonePreviewActive = false;
                freeZoneClearCandidate = false;
                freeZoneClearIndex = -1;
                repaint();
                return;
            }

            auto points = core.getTabPointerJumpPoints(tabIndex);
            constexpr float hitRadius = 6.0f;

            if (previewActive)
            {
                const auto snappedReleasePosition = applySnapToPosition(event.position);

                if (pendingDeletePointIndex >= 0)
                {
                    const int releaseIndex = findPointAt(event.position, hitRadius);

                    if (releaseIndex == pendingDeletePointIndex
                        && juce::isPositiveAndBelow(releaseIndex, points.size()))
                    {
                        points.remove(releaseIndex);
                    }
                    else
                    {
                        SessionTabData::PointerJumpPoint point;
                        point.x = snappedReleasePosition.x;
                        point.y = snappedReleasePosition.y;
                        points.add(point);
                    }
                }
                else
                {
                    SessionTabData::PointerJumpPoint point;
                    point.x = snappedReleasePosition.x;
                    point.y = snappedReleasePosition.y;
                    points.add(point);
                }

                core.setTabPointerJumpPoints(tabIndex, points);
            }

            previewActive = false;
            pendingDeletePointIndex = -1;
            repaint();
        }

    private:
        class OverlayActionButton final : public juce::Button
        {
        public:
            OverlayActionButton(const juce::String& buttonName,
                                const juce::String& glyphText,
                                const juce::String& labelText,
                                bool destructiveIn = false)
                : juce::Button(buttonName),
                  glyph(glyphText),
                  label(labelText),
                  destructive(destructiveIn)
            {
            }

            void setActiveState(bool shouldBeActive)
            {
                if (active != shouldBeActive)
                {
                    active = shouldBeActive;
                    repaint();
                }
            }

            std::function<void()> onHoverStart;
            std::function<void()> onHoverEnd;

            void mouseEnter(const juce::MouseEvent& event) override
            {
                juce::Button::mouseEnter(event);

                if (onHoverStart)
                    onHoverStart();
            }

            void mouseExit(const juce::MouseEvent& event) override
            {
                juce::Button::mouseExit(event);

                if (onHoverEnd)
                    onHoverEnd();
            }

            void paintButton(juce::Graphics& g,
                             bool isMouseOverButton,
                             bool isButtonDown) override
            {
                auto bounds = getLocalBounds().toFloat();

                auto fill = destructive ? juce::Colour(0xFF6A2E2E)
                                        : (active ? juce::Colour(0xFF2E7D32)
                                                  : juce::Colour(0xFF2A2A2A));

                if (isButtonDown)
                    fill = fill.brighter(0.15f);
                else if (isMouseOverButton)
                    fill = fill.brighter(0.08f);

                g.setColour(fill);
                g.fillRoundedRectangle(bounds, 6.0f);

                g.setColour(fill.brighter(0.25f).withAlpha(0.65f));
                g.drawRoundedRectangle(bounds.reduced(0.5f), 6.0f, 1.0f);

                g.setColour(juce::Colours::white);
                g.setFont(ButtonStyling::iconFont(14.0f));

                if (label.isEmpty())
                {
                    g.drawText(glyph,
                               getLocalBounds().translated(1, 1),
                               juce::Justification::centred,
                               false);
                }
                else
                {
                    auto textArea = getLocalBounds().reduced(8, 0);
                    auto glyphArea = textArea.removeFromLeft(18);
                    auto labelArea = textArea;

                    g.drawText(glyph,
                               glyphArea,
                               juce::Justification::centredLeft,
                               false);

                    g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
                    g.drawText(label,
                               labelArea,
                               juce::Justification::centredLeft,
                               false);
                }
            }

        private:
            juce::String glyph;
            juce::String label;
            bool destructive = false;
            bool active = false;
        };

        juce::Rectangle<int> getBottomBarBounds() const
        {
            auto area = getLocalBounds();
            return area.removeFromBottom(26);
        }

        juce::Rectangle<int> getSnapXButtonBounds() const
        {
            auto bar = getBottomBarBounds();
            bar.removeFromLeft(5);
            auto bounds = bar.removeFromLeft(66);
            return bounds.reduced(0, 3);
        }

        juce::Rectangle<int> getSnapYButtonBounds() const
        {
            auto bar = getBottomBarBounds();
            bar.removeFromLeft(76);
            auto bounds = bar.removeFromLeft(66);
            return bounds.reduced(0, 3);
        }

        juce::Rectangle<int> getSaveGlobalButtonBounds() const
        {
            auto bar = getBottomBarBounds();
            bar.removeFromLeft(152);
            auto bounds = bar.removeFromLeft(24);
            return bounds.reduced(0, 2);
        }

        juce::Rectangle<int> getSaveAsGlobalButtonBounds() const
        {
            auto bar = getBottomBarBounds();
            bar.removeFromLeft(181);
            auto bounds = bar.removeFromLeft(24);
            return bounds.reduced(0, 2);
        }

        juce::Rectangle<int> getDeleteMapButtonBounds() const
        {
            auto bar = getBottomBarBounds();
            bar.removeFromLeft(210);
            auto bounds = bar.removeFromLeft(24);
            return bounds.reduced(0, 2);
        }

        juce::String getSnapModeText() const
        {
            if (snapXEnabled && snapYEnabled)
                return "Snap X + Y";
            if (snapXEnabled)
                return "Snap X";
            if (snapYEnabled)
                return "Snap Y";
            return "Free";
        }

        void drawSnapButton(juce::Graphics& g,
                            juce::Rectangle<int> bounds,
                            const juce::String& text,
                            bool isActive)
        {
            g.setColour(isActive ? juce::Colour(0xFF3E6FB0)
                                 : juce::Colour(0xFF2A2A2A));
            g.fillRoundedRectangle(bounds.toFloat(), 6.0f);

            g.setColour(isActive ? juce::Colours::white
                                 : juce::Colours::lightgrey);
            g.drawRoundedRectangle(bounds.toFloat(), 6.0f, 1.0f);

            g.setFont(juce::Font(juce::FontOptions(13.0f, juce::Font::bold)));
            g.drawText(text, bounds, juce::Justification::centred);
        }

        juce::Rectangle<float> getEditablePluginAreaBounds() const
        {
            auto area = getLocalBounds();
            area.removeFromBottom(26);
            return area.toFloat();
        }

        juce::Rectangle<float> makeFreeZoneRect(juce::Point<float> a, juce::Point<float> b) const
        {
            auto zone = juce::Rectangle<float>::leftTopRightBottom(
                juce::jmin(a.x, b.x),
                juce::jmin(a.y, b.y),
                juce::jmax(a.x, b.x),
                juce::jmax(a.y, b.y));

            return zone.getIntersection(getEditablePluginAreaBounds());
        }

        juce::Rectangle<float> getCurrentFreeZonePreview() const
        {
            return makeFreeZoneRect(freeZoneStart, freeZoneEnd);
        }

        void drawFreeZone(juce::Graphics& g, juce::Rectangle<float> zone, bool preview)
        {
            if (zone.isEmpty())
                return;

            const auto baseColour = owner.getAppSettings().getPointerControlFreeZoneColour();
            const float baseAlpha = baseColour.getFloatAlpha();

            const auto fillColour = baseColour.withAlpha(baseAlpha * (preview ? 0.33f : 0.13f));
            const auto lineColour = (preview ? baseColour.brighter(0.12f) : baseColour).withAlpha(baseAlpha);

            g.setColour(fillColour);
            g.fillRect(zone);
            g.setColour(lineColour);
            g.drawRect(zone, 2.0f);
        }

        int findFreeZoneAt(juce::Point<float> position) const
        {
            auto& core = owner.getProcessor().getCore();
            const int tabIndex = core.getSelectedTabIndex();

            if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                return -1;

            const auto& zones = core.getTabPointerFreeZones(tabIndex);
            int bestIndex = -1;
            float bestArea = (std::numeric_limits<float>::max)();

            for (int i = 0; i < zones.size(); ++i)
            {
                const auto& zone = zones.getReference(i);

                if (! zone.contains(position))
                    continue;

                const float area = zone.getWidth() * zone.getHeight();

                if (area < bestArea
                    || (juce::approximatelyEqual(area, bestArea) && i > bestIndex))
                {
                    bestArea = area;
                    bestIndex = i;
                }
            }

            return bestIndex;
        }

        bool isPointInsideAnyFreeZone(const SessionTabData::PointerJumpPoint& point) const
        {
            auto& core = owner.getProcessor().getCore();
            const int tabIndex = core.getSelectedTabIndex();

            if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                return false;

            const auto& zones = core.getTabPointerFreeZones(tabIndex);

            for (int i = 0; i < zones.size(); ++i)
            {
                if (zones.getReference(i).contains(point.x, point.y))
                    return true;
            }

            return false;
        }

        juce::Point<float> applySnapToPosition(juce::Point<float> position) const
        {
            auto& core = owner.getProcessor().getCore();
            const int tabIndex = core.getSelectedTabIndex();

            if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                return position;

            const auto& freeZones = core.getTabPointerFreeZones(tabIndex);

            for (int i = 0; i < freeZones.size(); ++i)
            {
                if (freeZones.getReference(i).contains(position))
                    return position;
            }

            const auto& points = core.getTabPointerJumpPoints(tabIndex);

            constexpr float rowTolerance = 14.0f;
            constexpr float columnTolerance = 14.0f;

            if (points.isEmpty() || (!snapXEnabled && !snapYEnabled))
                return position;

            if (snapXEnabled)
            {
                float bestDelta = rowTolerance + 1.0f;
                float snappedY = position.y;
                bool matched = false;

                for (int i = 0; i < points.size(); ++i)
                {
                    const auto& point = points.getReference(i);

                    if (isPointInsideAnyFreeZone(point))
                        continue;

                    const float delta = std::abs(point.y - position.y);

                    if (delta <= rowTolerance && delta < bestDelta)
                    {
                        bestDelta = delta;
                        snappedY = point.y;
                        matched = true;
                    }
                }

                if (matched)
                    position.y = snappedY;
            }

            if (snapYEnabled)
            {
                float bestDelta = columnTolerance + 1.0f;
                float snappedX = position.x;
                bool matched = false;

                for (int i = 0; i < points.size(); ++i)
                {
                    const auto& point = points.getReference(i);

                    if (isPointInsideAnyFreeZone(point))
                        continue;

                    const float delta = std::abs(point.x - position.x);

                    if (delta <= columnTolerance && delta < bestDelta)
                    {
                        bestDelta = delta;
                        snappedX = point.x;
                        matched = true;
                    }
                }

                if (matched)
                    position.x = snappedX;
            }

            return position;
        }

        int findPointAt(juce::Point<float> position, float hitRadius) const
        {
            auto& core = owner.getProcessor().getCore();
            const int tabIndex = core.getSelectedTabIndex();

            if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                return -1;

            const auto& points = core.getTabPointerJumpPoints(tabIndex);
            const float hitRadiusSq = hitRadius * hitRadius;

            for (int i = 0; i < points.size(); ++i)
            {
                const auto& point = points.getReference(i);
                const float dx = point.x - position.x;
                const float dy = point.y - position.y;
                const float distSq = dx * dx + dy * dy;

                if (distSq <= hitRadiusSq)
                    return i;
            }

            return -1;
        }

        MainView& owner;
        OverlayActionButton saveGlobalButton { "SaveGlobal",
                                               ButtonStyling::Glyphs::save(),
                                               "" };
        OverlayActionButton saveAsGlobalButton { "SaveAsGlobal",
                                                 ButtonStyling::Glyphs::saveAs(),
                                                 "" };
        OverlayActionButton deleteMapButton { "DeleteMap",
                                                ButtonStyling::Glyphs::close(),
                                                "",
                                                true };
        juce::Point<float> hoverPosition;
        juce::Point<float> previewPosition;
        bool hasHoverPosition = false;
        bool previewActive = false;
        int pendingDeletePointIndex = -1;
        bool freeZoneDragActive = false;
        bool freeZonePreviewActive = false;
        bool freeZoneClearCandidate = false;
        int freeZoneClearIndex = -1;
        juce::Point<float> freeZoneStart;
        juce::Point<float> freeZoneEnd;
        bool snapXEnabled = false;
        bool snapYEnabled = false;
        bool hoverShowingSnapXHelp = false;
        bool hoverShowingSnapYHelp = false;
        bool backMouseButtonWasDown = false;
        bool forwardMouseButtonWasDown = false;
    };
}

class MainView::StatusMetersComponent final : public juce::Component,
                                              private juce::Timer
{
public:
    explicit StatusMetersComponent(MainView& ownerIn)
        : owner(ownerIn)
    {
        startTimerHz(24);
    }

    void paint(juce::Graphics& g) override
    {
        g.fillAll(juce::Colour(0xFF0F3460));

        auto area = getLocalBounds().reduced(4, 4);

        constexpr int rowHeight = 7;
        constexpr int rowGap = 3;

        auto& core = owner.getProcessor().getCore();

        drawMeterRow(g, area.removeFromTop(rowHeight), "IN",
                     juce::jmax(core.getInputMeterLevelL(), core.getInputMeterLevelR()));

        area.removeFromTop(rowGap);

        drawMeterRow(g, area.removeFromTop(rowHeight), "OUT",
                     juce::jmax(core.getOutputMeterLevelL(), core.getOutputMeterLevelR()));
    }

private:
    void timerCallback() override
    {
        repaint();
    }

    void drawMeterRow(juce::Graphics& g,
                      juce::Rectangle<int> row,
                      const juce::String& label,
                      float level)
    {
        auto labelArea = row.removeFromLeft(24);

        auto meterArea = row;
        const int meterHeight = 6;
        meterArea = meterArea.withSizeKeepingCentre(meterArea.getWidth(), meterHeight);

        g.setColour(juce::Colours::lightgrey.withAlpha(0.85f));
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::plain)));
        g.drawText(label, labelArea, juce::Justification::centredLeft);

        g.setColour(juce::Colour(0xFF0F3460).darker(0.35f));
        g.fillRect(meterArea);

        const auto innerMeterArea = meterArea.reduced(1, 1);

        const float clamped = juce::jlimit(0.0f, 1.0f, level);
        auto fillWidth = (int) std::round((float) innerMeterArea.getWidth() * clamped);

        if (fillWidth > 0)
        {
            auto fill = innerMeterArea.withWidth(fillWidth);

            juce::ColourGradient meterGradient(
                juce::Colour(0xFF42D96B), (float) innerMeterArea.getX(),     (float) innerMeterArea.getCentreY(),
                juce::Colour(0xFFFF4545), (float) innerMeterArea.getRight(), (float) innerMeterArea.getCentreY(),
                false);

            meterGradient.clearColours();
            meterGradient.addColour(0.00, juce::Colour(0xFF42D96B));
            meterGradient.addColour(0.55, juce::Colour(0xFF42D96B));
            meterGradient.addColour(0.72, juce::Colour(0xFFE6E64A));
            meterGradient.addColour(0.84, juce::Colour(0xFFFFB347));
            meterGradient.addColour(0.92, juce::Colour(0xFFFF7A3A));
            meterGradient.addColour(0.97, juce::Colour(0xFFFF4A3A));
            meterGradient.addColour(1.00, juce::Colour(0xFFFF3B3B));

            g.setGradientFill(meterGradient);
            g.fillRect(fill);
        }

        g.setColour(juce::Colours::white.withAlpha(0.18f));
        g.drawRect(meterArea, 1);
    }

    MainView& owner;
};

class MainView::PointerEditOverlayHost final : public juce::Component
{
public:
    explicit PointerEditOverlayHost(MainView& ownerIn)
        : owner(ownerIn), content(ownerIn)
    {
        setOpaque(false);
        setWantsKeyboardFocus(false);
        setMouseClickGrabsKeyboardFocus(false);
        addAndMakeVisible(content);
    }

    void resized() override
    {
        content.setBounds(getLocalBounds());
    }

    void paint(juce::Graphics&) override
    {
    }

    void refresh()
    {
        content.repaint();
    }

private:
    MainView& owner;
    PointerEditOverlayContent content;
};

class MainView::DetachedPluginWindow final
    : public juce::DocumentWindow
{
public:
    DetachedPluginWindow(
        MainView& ownerIn,
        juce::String routingIdIn,
        const juce::String& tabName,
        juce::AudioPluginInstance& pluginInstanceIn,
        std::unique_ptr<juce::AudioProcessorEditor> editorIn)
        : juce::DocumentWindow(
              tabName + " - PHI",
              juce::Colour(0xFF23283A),
              juce::DocumentWindow::closeButton),
          owner(ownerIn),
          routingId(std::move(routingIdIn)),
          pluginInstance(&pluginInstanceIn),
          editor(std::move(editorIn))
    {
        setUsingNativeTitleBar(true);
        setDropShadowEnabled(true);
        setAlwaysOnTop(false);

        if (editor != nullptr)
        {
            setResizable(editor->isResizable(), false);
            setContentNonOwned(editor.get(), true);
        }

        associateWithPhiHostWindow();

        centreAroundComponent(
            owner.getWindowCenterTarget(),
            juce::jmax(1, getWidth()),
            juce::jmax(1, getHeight()));

        setVisible(true);
        toFront(true);
    }

    ~DetachedPluginWindow() override
    {
        clearContentComponent();

        if (pluginInstance != nullptr && editor != nullptr)
            pluginInstance->editorBeingDeleted(editor.get());

        editor.reset();
    }

    void closeButtonPressed() override
    {
        setVisible(false);
        owner.requestCloseDetachedPluginWindow(routingId);
    }

    juce::AudioPluginInstance* getPluginInstance() const noexcept
    {
        return pluginInstance;
    }

    const juce::String& getRoutingId() const noexcept
    {
        return routingId;
    }

    void bringToFront()
    {
        setVisible(true);
        toFront(true);
        grabKeyboardFocus();
    }

    void abandonPluginEditor()
    {
        clearContentComponent();
        editor.release();
        pluginInstance = nullptr;
    }

private:
    void associateWithPhiHostWindow()
    {
       #if JUCE_WINDOWS
        auto* detachedPeer = getPeer();
        auto* phiPeer = owner.getPeer();

        if (detachedPeer == nullptr || phiPeer == nullptr)
        {
            DebugLog::write(
                "[DetachedEditor] native owner unavailable; using independent window");
            return;
        }

        auto* detachedHandle =
            static_cast<HWND>(detachedPeer->getNativeHandle());
        auto* phiHandle =
            static_cast<HWND>(phiPeer->getNativeHandle());

        if (detachedHandle == nullptr
            || phiHandle == nullptr
            || ! IsWindow(detachedHandle)
            || ! IsWindow(phiHandle))
        {
            DebugLog::write(
                "[DetachedEditor] invalid native owner; using independent window");
            return;
        }

        auto* hostOwner = GetAncestor(phiHandle, GA_ROOTOWNER);

        if (hostOwner == nullptr || ! IsWindow(hostOwner))
            hostOwner = GetAncestor(phiHandle, GA_ROOT);

        if (hostOwner == nullptr
            || ! IsWindow(hostOwner)
            || hostOwner == detachedHandle)
        {
            DebugLog::write(
                "[DetachedEditor] host owner could not be resolved; using independent window");
            return;
        }

        SetLastError(ERROR_SUCCESS);
        const auto previousOwner = SetWindowLongPtr(
            detachedHandle,
            GWLP_HWNDPARENT,
            reinterpret_cast<LONG_PTR>(hostOwner));
        const auto ownerError = GetLastError();

        if (previousOwner == 0 && ownerError != ERROR_SUCCESS)
        {
            DebugLog::write(
                "[DetachedEditor] failed to associate native owner; using independent window"
                " | error=" + juce::String(static_cast<int>(ownerError)));
            return;
        }

        DebugLog::write(
            "[DetachedEditor] associated with PHI host window");
       #endif
    }

    MainView& owner;
    juce::String routingId;
    juce::AudioPluginInstance* pluginInstance = nullptr;
    std::unique_ptr<juce::AudioProcessorEditor> editor;
};

class MainView::PluginPresetsWindow final
    : public juce::DocumentWindow
{
public:
    PluginPresetsWindow(MainView& ownerIn,
                        std::unique_ptr<PluginPresetsPopup> contentIn)
        : juce::DocumentWindow(
              "Plugin Presets - PHI",
              juce::Colour(0xFF1E2430),
              juce::DocumentWindow::closeButton),
          owner(ownerIn)
    {
        setUsingNativeTitleBar(true);
        setDropShadowEnabled(true);
        setAlwaysOnTop(false);
        setResizable(false, false);
        setContentOwned(contentIn.release(), true);

        associateWithPhiHostWindow();

        centreAroundComponent(
            owner.getWindowCenterTarget(),
            juce::jmax(1, getWidth()),
            juce::jmax(1, getHeight()));

        setVisible(true);
        toFront(true);
    }

    void closeButtonPressed() override
    {
        setVisible(false);
        owner.requestClosePluginPresetsWindow();
    }

    void bringToFront()
    {
        setVisible(true);
        toFront(true);
        grabKeyboardFocus();
    }

    void refreshForSelectedPlugin()
    {
        if (auto* content =
                dynamic_cast<PluginPresetsPopup*>(getContentComponent()))
        {
            content->refresh();
            content->resetListToTop();
        }
    }

    void resetListToTop()
    {
        if (auto* content =
                dynamic_cast<PluginPresetsPopup*>(getContentComponent()))
        {
            content->resetListToTop();
        }
    }

private:
    void associateWithPhiHostWindow()
    {
       #if JUCE_WINDOWS
        auto* browserPeer = getPeer();
        auto* phiPeer = owner.getPeer();

        if (browserPeer == nullptr || phiPeer == nullptr)
        {
            DebugLog::write(
                "[PluginPresets] native owner unavailable; using independent window");
            return;
        }

        auto* browserHandle =
            static_cast<HWND>(browserPeer->getNativeHandle());
        auto* phiHandle =
            static_cast<HWND>(phiPeer->getNativeHandle());

        if (browserHandle == nullptr
            || phiHandle == nullptr
            || ! IsWindow(browserHandle)
            || ! IsWindow(phiHandle))
        {
            DebugLog::write(
                "[PluginPresets] invalid native owner; using independent window");
            return;
        }

        auto* hostOwner = GetAncestor(phiHandle, GA_ROOTOWNER);

        if (hostOwner == nullptr || ! IsWindow(hostOwner))
            hostOwner = GetAncestor(phiHandle, GA_ROOT);

        if (hostOwner == nullptr
            || ! IsWindow(hostOwner)
            || hostOwner == browserHandle)
        {
            DebugLog::write(
                "[PluginPresets] host owner could not be resolved; using independent window");
            return;
        }

        SetLastError(ERROR_SUCCESS);
        const auto previousOwner = SetWindowLongPtr(
            browserHandle,
            GWLP_HWNDPARENT,
            reinterpret_cast<LONG_PTR>(hostOwner));
        const auto ownerError = GetLastError();

        if (previousOwner == 0 && ownerError != ERROR_SUCCESS)
        {
            DebugLog::write(
                "[PluginPresets] failed to associate native owner; using independent window"
                " | error=" + juce::String(static_cast<int>(ownerError)));
            return;
        }

        DebugLog::write(
            "[PluginPresets] associated with PHI host window");
       #endif
    }

    MainView& owner;
};

MainView::MidiAssignmentsPopup::MidiAssignmentsPopup(MainView& ownerIn,
                                                     int tabIndexIn)
    : owner(ownerIn),
      tabIndex(tabIndexIn)
{
    assignAllButton.addListener(this);
    clearAllButton.addListener(this);

    assignAllButton.setColour(juce::TextButton::buttonColourId, ButtonStyling::defaultBackground());
    assignAllButton.setColour(juce::TextButton::buttonOnColourId, ButtonStyling::defaultBackground());
    assignAllButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);

    clearAllButton.setColour(juce::TextButton::buttonColourId, ButtonStyling::defaultBackground());
    clearAllButton.setColour(juce::TextButton::buttonOnColourId, ButtonStyling::defaultBackground());
    clearAllButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);

    addAndMakeVisible(assignAllButton);
    addAndMakeVisible(clearAllButton);

    refresh();
}

void MainView::MidiAssignmentsPopup::refresh()
{
    deviceButtons.clear();

    auto& core = owner.processor.getCore();
    const auto& inputNames = core.getAvailableMidiInputNames();
    const bool allEnabled = core.isMidiInputAssignedToTab(tabIndex, "MIDI Ch: All");

    for (int i = 0; i < inputNames.size(); ++i)
    {
        const auto& inputName = inputNames[i];

        auto* button = deviceButtons.add(new juce::ToggleButton(inputName));
        button->setToggleState(core.isMidiInputAssignedToTab(tabIndex, inputName),
                               juce::dontSendNotification);
        button->addListener(this);
        button->setColour(juce::ToggleButton::textColourId, juce::Colours::white);
        button->setClickingTogglesState(false);
        button->setSize(200, 20);
        button->setWantsKeyboardFocus(false);
        button->setTooltip(inputName);

        const bool isAllButton = (inputName == "MIDI Ch: All");
        if (! isAllButton && allEnabled)
            button->setEnabled(false);
        else
            button->setEnabled(true);

        addAndMakeVisible(button);
    }

    resized();
    repaint();
}

void MainView::MidiAssignmentsPopup::resized()
{
    auto area = getLocalBounds().reduced(12);

    for (int i = 0; i < deviceButtons.size(); ++i)
    {
        deviceButtons[i]->setBounds(area.removeFromTop(20));
        area.removeFromTop(3);
    }

    area.removeFromTop(8);

    auto buttonsArea = area.removeFromTop(28);
    assignAllButton.setBounds(buttonsArea.removeFromLeft(140));
    buttonsArea.removeFromLeft(8);
    clearAllButton.setBounds(buttonsArea.removeFromLeft(80));
}

void MainView::MidiAssignmentsPopup::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    g.setColour(ButtonStyling::defaultBackground());
    g.fillRoundedRectangle(bounds, 10.0f);
}

void MainView::MidiAssignmentsPopup::buttonClicked(juce::Button* button)
{
    auto& core = owner.processor.getCore();
    const auto& inputNames = core.getAvailableMidiInputNames();

    if (button == &assignAllButton)
    {
        DebugLog::write("[MIDI] Assign All Enabled | tabIndex=" + juce::String(tabIndex));

        for (int i = 0; i < inputNames.size(); ++i)
            core.setMidiInputAssignedToTab(tabIndex, inputNames[i], true);

        refresh();
        owner.syncRoutingControlState(tabIndex);
        owner.repaint();
        return;
    }

    if (button == &clearAllButton)
    {
        DebugLog::write("[MIDI] Clear All assignments | tabIndex=" + juce::String(tabIndex));

        for (int i = 0; i < inputNames.size(); ++i)
            core.setMidiInputAssignedToTab(tabIndex, inputNames[i], false);

        refresh();
        owner.syncRoutingControlState(tabIndex);
        owner.repaint();
        return;
    }

    for (int i = 0; i < deviceButtons.size(); ++i)
    {
        if (button == deviceButtons[i])
        {
            DebugLog::write("[MIDI] Toggle assignment | tabIndex="
                            + juce::String(tabIndex)
                            + " | input="
                            + inputNames[i]);

            core.toggleMidiInputAssignedToTab(tabIndex, inputNames[i]);
            refresh();
            owner.syncRoutingControlState(tabIndex);
            owner.repaint();
            return;
        }
    }
}

MainView::PluginPresetsPopup::PluginPresetsPopup(MainView& ownerIn)
    : owner(ownerIn),
      programList("VST2 Programs", this)
{
    titleLabel.setText("Plugin Presets", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(juce::FontOptions(19.0f, juce::Font::bold)));
    titleLabel.setColour(juce::Label::textColourId, juce::Colours::white);
    titleLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(titleLabel);

    pluginLabel.setFont(juce::Font(juce::FontOptions(13.0f, juce::Font::bold)));
    pluginLabel.setColour(juce::Label::textColourId, juce::Colour(0xFF7FB3F0));
    pluginLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(pluginLabel);

    currentProgramLabel.setFont(juce::Font(juce::FontOptions(13.0f)));
    currentProgramLabel.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
    currentProgramLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(currentProgramLabel);

    auto styleButton = [] (juce::TextButton& button)
    {
        button.setColour(juce::TextButton::buttonColourId,
                         ButtonStyling::defaultBackground());
        button.setColour(juce::TextButton::buttonOnColourId,
                         ButtonStyling::activeBackground());
        button.setColour(juce::TextButton::textColourOffId,
                         juce::Colours::white);
        button.setWantsKeyboardFocus(false);
    };

    styleButton(previousButton);
    styleButton(nextButton);
    styleButton(loadProgramButton);
    styleButton(saveProgramButton);
    styleButton(loadBankButton);
    styleButton(saveBankButton);
    styleButton(closeButton);

    previousButton.onClick = [this]
    {
        if (snapshot.currentProgram > 0
            && owner.selectSelectedPluginProgram(snapshot.currentProgram - 1))
        {
            refresh();
        }
    };

    nextButton.onClick = [this]
    {
        if (snapshot.currentProgram >= 0
            && snapshot.currentProgram + 1 < snapshot.programNames.size()
            && owner.selectSelectedPluginProgram(snapshot.currentProgram + 1))
        {
            refresh();
        }
    };

    loadProgramButton.onClick = [this] { runFileOperation(false, false); };
    saveProgramButton.onClick = [this] { runFileOperation(true, false); };
    loadBankButton.onClick = [this] { runFileOperation(false, true); };
    saveBankButton.onClick = [this] { runFileOperation(true, true); };
    closeButton.onClick = [this]
    {
        owner.requestClosePluginPresetsWindow();
    };

    addAndMakeVisible(previousButton);
    addAndMakeVisible(nextButton);
    addAndMakeVisible(loadProgramButton);
    addAndMakeVisible(saveProgramButton);
    addAndMakeVisible(loadBankButton);
    addAndMakeVisible(saveBankButton);
    addAndMakeVisible(closeButton);

    searchEditor.setTextToShowWhenEmpty("Search programs...",
                                        juce::Colours::grey);
    searchEditor.setColour(juce::TextEditor::backgroundColourId,
                           juce::Colour(0xFF151A24));
    searchEditor.setColour(juce::TextEditor::textColourId,
                           juce::Colours::white);
    searchEditor.setColour(juce::TextEditor::outlineColourId,
                           juce::Colours::white.withAlpha(0.16f));
    searchEditor.setColour(juce::TextEditor::focusedOutlineColourId,
                           juce::Colour(0xFF3A7BD5));
    searchEditor.onTextChange = [this] { rebuildFilter(); };
    addAndMakeVisible(searchEditor);

    programList.setRowHeight(24);
    programList.setMultipleSelectionEnabled(false);
    programList.setColour(juce::ListBox::backgroundColourId,
                          juce::Colour(0xFF151A24));
    programList.setColour(juce::ListBox::outlineColourId,
                          juce::Colours::white.withAlpha(0.16f));
    programList.setOutlineThickness(1);
    addAndMakeVisible(programList);

    refresh();
}

void MainView::PluginPresetsPopup::refresh()
{
    PluginProgramSnapshot newSnapshot;

    if (owner.getSelectedPluginProgramSnapshot(newSnapshot))
        snapshot = std::move(newSnapshot);
    else
        snapshot = {};

    pluginLabel.setText(snapshot.pluginName.isNotEmpty()
                            ? snapshot.pluginName
                            : "No VST2 plug-in selected",
                        juce::dontSendNotification);

    if (juce::isPositiveAndBelow(snapshot.currentProgram,
                                 snapshot.programNames.size()))
    {
        currentProgramLabel.setText(
            "Program " + juce::String(snapshot.currentProgram + 1)
                + " of " + juce::String(snapshot.programNames.size())
                + "  -  " + snapshot.programNames[snapshot.currentProgram],
            juce::dontSendNotification);
    }
    else
    {
        currentProgramLabel.setText("No programs reported",
                                    juce::dontSendNotification);
    }

    previousButton.setEnabled(snapshot.currentProgram > 0);
    nextButton.setEnabled(snapshot.currentProgram >= 0
                          && snapshot.currentProgram + 1
                                 < snapshot.programNames.size());

    const bool pluginAvailable = snapshot.pluginName.isNotEmpty();
    loadProgramButton.setEnabled(pluginAvailable);
    saveProgramButton.setEnabled(pluginAvailable);
    loadBankButton.setEnabled(pluginAvailable);
    saveBankButton.setEnabled(pluginAvailable);

    rebuildFilter();
}

void MainView::PluginPresetsPopup::resetListToTop()
{
    if (auto* viewport = programList.getViewport())
        viewport->setViewPosition(0, 0);

    programList.repaint();
}

void MainView::PluginPresetsPopup::resized()
{
    auto area = getLocalBounds().reduced(14);

    titleLabel.setBounds(area.removeFromTop(25));
    pluginLabel.setBounds(area.removeFromTop(20));
    currentProgramLabel.setBounds(area.removeFromTop(22));
    area.removeFromTop(7);

    auto navigationArea = area.removeFromTop(29);
    const int navigationGap = 8;
    const int navigationWidth = (navigationArea.getWidth() - navigationGap) / 2;
    previousButton.setBounds(navigationArea.removeFromLeft(navigationWidth));
    navigationArea.removeFromLeft(navigationGap);
    nextButton.setBounds(navigationArea);

    area.removeFromTop(8);
    searchEditor.setBounds(area.removeFromTop(27));
    area.removeFromTop(8);

    auto closeArea = area.removeFromBottom(29);
    closeButton.setBounds(closeArea.removeFromRight(110));

    area.removeFromBottom(8);
    auto fileButtonsArea = area.removeFromBottom(66);
    area.removeFromBottom(8);
    programList.setBounds(area);

    const int buttonGap = 8;
    const int buttonWidth = (fileButtonsArea.getWidth() - buttonGap) / 2;

    auto programButtons = fileButtonsArea.removeFromTop(29);
    loadProgramButton.setBounds(programButtons.removeFromLeft(buttonWidth));
    programButtons.removeFromLeft(buttonGap);
    saveProgramButton.setBounds(programButtons);

    fileButtonsArea.removeFromTop(8);
    auto bankButtons = fileButtonsArea.removeFromTop(29);
    loadBankButton.setBounds(bankButtons.removeFromLeft(buttonWidth));
    bankButtons.removeFromLeft(buttonGap);
    saveBankButton.setBounds(bankButtons);
}

void MainView::PluginPresetsPopup::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(0xFF1E2430));

    g.setColour(juce::Colours::white.withAlpha(0.16f));
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f),
                           8.0f,
                           1.0f);
}

int MainView::PluginPresetsPopup::getNumRows()
{
    return filteredProgramIndices.size();
}

void MainView::PluginPresetsPopup::paintListBoxItem(int rowNumber,
                                                    juce::Graphics& g,
                                                    int width,
                                                    int height,
                                                    bool rowIsSelected)
{
    if (! juce::isPositiveAndBelow(rowNumber,
                                   filteredProgramIndices.size()))
    {
        return;
    }

    if (rowIsSelected)
    {
        g.fillAll(juce::Colour(0xFF3A7BD5));
    }
    else if ((rowNumber & 1) != 0)
    {
        g.fillAll(juce::Colours::white.withAlpha(0.025f));
    }

    const int programIndex = filteredProgramIndices[rowNumber];
    g.setColour(rowIsSelected ? juce::Colours::white
                              : juce::Colours::lightgrey);
    g.setFont(juce::Font(juce::FontOptions(13.0f)));
    g.drawFittedText(getDisplayNameForProgram(programIndex),
                     8,
                     0,
                     juce::jmax(0, width - 16),
                     height,
                     juce::Justification::centredLeft,
                     1);
}

void MainView::PluginPresetsPopup::selectedRowsChanged(int lastRowSelected)
{
    if (updatingSelection
        || ! juce::isPositiveAndBelow(lastRowSelected,
                                      filteredProgramIndices.size()))
    {
        return;
    }

    const int programIndex = filteredProgramIndices[lastRowSelected];

    if (programIndex == snapshot.currentProgram)
        return;

    if (owner.selectSelectedPluginProgram(programIndex))
        refresh();
}

void MainView::PluginPresetsPopup::rebuildFilter()
{
    filteredProgramIndices.clearQuick();
    const auto query = searchEditor.getText().trim();

    for (int i = 0; i < snapshot.programNames.size(); ++i)
    {
        const auto displayName = getDisplayNameForProgram(i);

        if (query.isEmpty() || displayName.containsIgnoreCase(query))
            filteredProgramIndices.add(i);
    }

    programList.updateContent();

    updatingSelection = true;
    const int selectedRow = filteredProgramIndices.indexOf(
        snapshot.currentProgram);

    if (selectedRow >= 0)
    {
        programList.selectRow(selectedRow, true, true);
        programList.scrollToEnsureRowIsOnscreen(selectedRow);
    }
    else
    {
        programList.deselectAllRows();
    }

    updatingSelection = false;
    programList.repaint();
}

void MainView::PluginPresetsPopup::runFileOperation(bool saveOperation,
                                                     bool bankOperation)
{
    juce::Component::SafePointer<PluginPresetsPopup> safeThis(this);

    if (saveOperation)
        owner.saveSelectedPluginPresetFile(bankOperation);
    else
        owner.loadSelectedPluginPresetFile(bankOperation);

    if (safeThis != nullptr)
        safeThis->refresh();
}

juce::String MainView::PluginPresetsPopup::getDisplayNameForProgram(
    int programIndex) const
{
    if (! juce::isPositiveAndBelow(programIndex,
                                   snapshot.programNames.size()))
    {
        return {};
    }

    return juce::String(programIndex + 1).paddedLeft('0', 3)
        + "  " + snapshot.programNames[programIndex];
}

MainView::MainView(PolyHostPluginProcessor& processorIn,
                   MenuExtension* menuExtensionIn)
    : processor(processorIn),
      menuExtension(menuExtensionIn),
      presetController(appSettings, processor.getCore().getSessionDocument()),
      presetFileHelper(appSettings, presetController),
      recentPresetMenuHelper(presetController),
      toolbarFactory(*this),
      recordingView(processorIn.getAudioRecordingController(),
                    processorIn.getMidiRecordingController(),
                    appSettings),
      midiKeyboardPanel(processorIn.getMidiKeyboardState())
{
    processor.getCore().setHostedPluginWillBeDisposedCallback(
        [this](juce::AudioPluginInstance* instance,
               bool abandonWithoutCleanup)
        {
            handleHostedPluginWillBeDisposed(
                instance,
                abandonWithoutCleanup);
        });

    // Diagnostic build: basic logging is intentionally always enabled so a
    // plug-in load that terminates PHI leaves a useful final phase marker.
    DebugLog::setEnabled(true);
    DebugLog::setAdvancedEnabled(appSettings.getAdvancedDebugLoggingEnabled());

    if (appSettings.getClearDebugLogOnStartup())
        DebugLog::clear();

    DebugLog::write("[PluginLoadDiagnostic] 00 diagnostic build startup | baseline="
                    + juce::String(POLYHOST_VERSION_STRING));

    menuBar = std::make_unique<juce::MenuBarComponent>(this);
    menuBar->setColour(juce::PopupMenu::backgroundColourId, juce::Colour(0xFF1E2430));
    addAndMakeVisible(*menuBar);

    if (menuExtension != nullptr)
    {
        menuBarRightComponent =
            menuExtension->getMenuBarRightComponent();

        if (menuBarRightComponent != nullptr)
            addAndMakeVisible(*menuBarRightComponent);
    }

    setWantsKeyboardFocus(true);

    tooltipWindow.setOpaque(false);

    toolbar.addDefaultItems(toolbarFactory);
    toolbar.setColour(juce::Toolbar::backgroundColourId, juce::Colour(0xFF1D2230));
    addAndMakeVisible(toolbar);

    addAndMakeVisible(presetDropdown);
    presetDropdown.setTextWhenNothingSelected("Untitled");
    presetDropdown.onChange = [this] { handlePresetSelection(); };

    addAndMakeVisible(pointerMapDropdown);
    pointerMapDropdown.setTextWhenNothingSelected("Map: None");
    pointerMapDropdown.setTooltip("Select the external pointer map for the current plugin");
    pointerMapDropdown.setScrollWheelEnabled(false);
    pointerMapDropdown.onWheel = [this] (const juce::MouseWheelDetails& wheel)
    {
        const float delta = wheel.deltaY != 0.0f ? wheel.deltaY : wheel.deltaX;

        if (delta == 0.0f)
            return;

        const auto now = juce::Time::getMillisecondCounter();

        if (now - lastPointerMapDropdownWheelMs < 120)
            return;

        lastPointerMapDropdownWheelMs = now;
        selectAdjacentPointerMap(delta < 0.0f ? 1 : -1);
    };
    pointerMapDropdown.onChange = [this] { handlePointerMapSelection(); };

    tabButtonsViewport.setViewedComponent(&tabButtonsContainer, false);
    tabButtonsViewport.setScrollBarsShown(false, false);
    tabButtonsViewport.setWantsKeyboardFocus(false);
    addAndMakeVisible(tabButtonsViewport);

    addAndMakeVisible(scrollTabsLeftButton);
    scrollTabsLeftButton.setButtonText("<");
    scrollTabsLeftButton.onClick = [this]
    {
        auto pos = tabButtonsViewport.getViewPosition();
        tabButtonsViewport.setViewPosition(juce::jmax(0, pos.getX() - 120), pos.getY());
        updateTabScrollButtonState();
    };

    addAndMakeVisible(scrollTabsRightButton);
    scrollTabsRightButton.setButtonText(">");
    scrollTabsRightButton.onClick = [this]
    {
        auto pos = tabButtonsViewport.getViewPosition();
        tabButtonsViewport.setViewPosition(pos.getX() + 120, pos.getY());
        updateTabScrollButtonState();
    };

    addAndMakeVisible(addTabButton);
    addTabButton.setButtonText("+");
    addTabButton.onClick = [this] { newTab(); };

    addAndMakeVisible(emptyLoadPluginButton);
    emptyLoadPluginButton.setButtonText("Click to Load Plugin...");
    emptyLoadPluginButton.onClick = [this]
    {
        auto& core = processor.getCore();
        const int tabIndex = core.getSelectedTabIndex();

        if (core.tabHasMissingPluginIssue(tabIndex))
        {
            locateMissingPluginsNow();
            return;
        }

        loadPluginIntoMainSlot();
    };
    emptyLoadPluginButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF5A5A64));
    emptyLoadPluginButton.setColour(juce::TextButton::textColourOffId, juce::Colours::whitesmoke);

    addAndMakeVisible(editorHolder);

    addAndMakeVisible(routingView);
    routingView.setVisible(false);

    addAndMakeVisible(advancedRoutingView);
    advancedRoutingView.setVisible(false);

    addAndMakeVisible(macroMappingsView);
    macroMappingsView.setVisible(false);

    addAndMakeVisible(recordingView);
    recordingView.setVisible(false);
    recordingView.onCloseView = [this] { hideRecordingView(); };
    recordingView.onStatusChanged = [this] { repaint(); };

    midiKeyboardPanel.setWidthMode(appSettings.getMidiKeyboardWidthMode());
    midiKeyboardPanel.setNoteNamesVisible(
        appSettings.getMidiKeyboardNoteNamesVisible());
    processor.setMidiKeyboardPitchBendRangeOctaves(
        appSettings.getMidiKeyboardBendRangeOctaves());
    midiKeyboardPanel.onPitchBendChanged = [this](int value)
    {
        processor.queueMidiKeyboardPitchBend(value);
    };
    midiKeyboardPanel.onModulationChanged = [this](int value)
    {
        processor.queueMidiKeyboardModulation(value);
    };
    addAndMakeVisible(midiKeyboardPanel);

    addAndMakeVisible(contentPlaceholder);
    contentPlaceholder.setJustificationType(juce::Justification::centred);
    contentPlaceholder.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
    contentPlaceholder.setFont(juce::Font(juce::FontOptions(18.0f, juce::Font::bold)));
    contentPlaceholder.setInterceptsMouseClicks(false, false);

    addAndMakeVisible(pluginIssueMessageEditor);
    pluginIssueMessageEditor.setMultiLine(true, true);
    pluginIssueMessageEditor.setReadOnly(true);
    pluginIssueMessageEditor.setScrollbarsShown(false);
    pluginIssueMessageEditor.setCaretVisible(false);
    pluginIssueMessageEditor.setJustification(juce::Justification::centred);
    pluginIssueMessageEditor.setColour(juce::TextEditor::backgroundColourId, juce::Colours::transparentBlack);
    pluginIssueMessageEditor.setColour(juce::TextEditor::outlineColourId, juce::Colours::transparentBlack);
    pluginIssueMessageEditor.setColour(juce::TextEditor::focusedOutlineColourId, juce::Colours::transparentBlack);
    pluginIssueMessageEditor.setColour(juce::TextEditor::textColourId, juce::Colour(0xFFFF6B6B));
    pluginIssueMessageEditor.applyFontToAllText(juce::Font(juce::FontOptions(15.0f, juce::Font::bold)));
    pluginIssueMessageEditor.setInterceptsMouseClicks(false, false);
    pluginIssueMessageEditor.setVisible(false);

    statusMeters = std::make_unique<StatusMetersComponent>(*this);
    addAndMakeVisible(*statusMeters);

    routingView.onSelectTab = [this](int tabIndex)
    {
        if (! juce::isPositiveAndBelow(tabIndex, processor.getCore().getNumTabs()))
            return;

        showingRoutingView = false;
        selectTab(tabIndex);
    };

    routingView.onCloseTab = [this](int tabIndex)
    {
        closeTab(tabIndex);
    };

    routingView.onMove = [this](int fromIndex, int toIndex)
    {
        moveTabAndAssociatedState(fromIndex,
                                  toIndex,
                                  false);
    };

    routingView.onToggleBypass = [this](int tabIndex)
    {
        toggleTabBypass(tabIndex);
    };

    routingView.onToggleSolo = [this](int tabIndex)
    {
        handleToggleSolo(tabIndex);
    };

    routingView.onShowMidiAssignments = [this](int tabIndex, juce::Component* anchorComponent)
    {
        showMidiAssignmentsPopup(tabIndex, anchorComponent);
    };

    routingView.onShowPluginInfo = [this](int tabIndex, juce::Component*)
    {
        showPluginDiagnosticsDialog(tabIndex);
    };

    routingView.onRefreshMidiDevices = [this]
    {
        processor.getCore().refreshAvailableMidiInputs();
        refreshFromCore();
        repaint();
    };

    routingView.onShowAdvanced = [this]
    {
        showRoutingMode(RoutingMode::Advanced);
    };

    routingView.onUndoDelete = [this]
    {
        undoLastDeletedTab();
    };

    routingView.onSetPointerAdjustMethodOverride = [this](int tabIndex, int methodOverride)
    {
        processor.getCore().setTabPointerAdjustMethodOverride(tabIndex, methodOverride);
        syncRoutingControlState(tabIndex);
        repaint();
    };

    routingView.onSetOutputGainDb = [this](int tabIndex, float gainDb)
    {
        processor.getCore().setTabOutputGainDb(tabIndex, gainDb);
        syncRoutingControlState(tabIndex);
    };

    advancedRoutingView.onShowSimple = [this]
    {
        showRoutingMode(RoutingMode::Simple);
    };

    advancedRoutingView.onUndoDelete = [this]
    {
        undoLastDeletedTab();
    };

    advancedRoutingView.onSelectTab = [this](int tabIndex)
    {
        if (! juce::isPositiveAndBelow(
                tabIndex,
                processor.getCore().getNumTabs()))
        {
            return;
        }

        showingRoutingView = false;
        selectTab(tabIndex);
    };

    advancedRoutingView.onCloseTab = [this](int tabIndex)
    {
        closeTab(tabIndex);
    };

    advancedRoutingView.onToggleBypass = [this](int tabIndex)
    {
        toggleTabBypass(tabIndex);
    };

    advancedRoutingView.onToggleSolo = [this](int tabIndex)
    {
        handleToggleSolo(tabIndex);
    };

    advancedRoutingView.onShowMidiAssignments =
        [this](int tabIndex, juce::Component* anchorComponent)
        {
            showMidiAssignmentsPopup(tabIndex, anchorComponent);
        };

    advancedRoutingView.onShowPluginInfo =
        [this](int tabIndex, juce::Component*)
        {
            showPluginDiagnosticsDialog(tabIndex);
        };

    advancedRoutingView.onSetPointerAdjustMethodOverride =
        [this](int tabIndex, int methodOverride)
        {
            processor.getCore()
                .setTabPointerAdjustMethodOverride(
                    tabIndex,
                    methodOverride);
            syncRoutingControlState(tabIndex);
            repaint();
        };

    advancedRoutingView.onSetOutputGainDb =
        [this](int tabIndex, float gainDb)
        {
            processor.getCore().setTabOutputGainDb(
                tabIndex,
                gainDb);
            syncRoutingControlState(tabIndex);
        };

    advancedRoutingView.onSetFeedbackGain = [this](const AdvancedRoutingConnection& connection, float db)
    {
        processor.getCore().setAdvancedFeedbackGain(connection, db);
    };

    advancedRoutingView.onFeedbackMoved = [this](const AdvancedRoutingConnection& connection, juce::Point<int> position, bool userMoved)
    {
        processor.getCore().setAdvancedFeedbackPosition(connection, position, userMoved);
    };

    advancedRoutingView.onAddConnection =
        [this](const juce::String& sourceNodeId,
               int sourceBusIndex,
               const juce::String& destinationNodeId,
               int destinationBusIndex,
               AdvancedRoutingConnectionType type,
               juce::String& errorMessage)
        {
            const bool added =
                processor.getCore().addAdvancedRoutingConnection(
                    sourceNodeId,
                    sourceBusIndex,
                    destinationNodeId,
                    destinationBusIndex,
                    type,
                    &errorMessage);

            if (added)
            {
                rebuildAdvancedRoutingView();
                repaint();
            }

            return added;
        };

    advancedRoutingView.onRemoveConnection =
        [this](const juce::String& sourceNodeId,
               int sourceBusIndex,
               const juce::String& destinationNodeId,
               int destinationBusIndex,
               AdvancedRoutingConnectionType type)
        {
            if (processor.getCore().removeAdvancedRoutingConnection(
                    sourceNodeId,
                    sourceBusIndex,
                    destinationNodeId,
                    destinationBusIndex,
                    type))
            {
                rebuildAdvancedRoutingView();
                repaint();
            }
        };

    advancedRoutingView.onReconnectConnection =
        [this](const juce::String& oldSourceNodeId,
               int oldSourceBusIndex,
               const juce::String& oldDestinationNodeId,
               int oldDestinationBusIndex,
               const juce::String& newSourceNodeId,
               int newSourceBusIndex,
               const juce::String& newDestinationNodeId,
               int newDestinationBusIndex,
               AdvancedRoutingConnectionType type,
               juce::String& errorMessage)
        {
            const bool reconnected =
                processor.getCore().reconnectAdvancedRoutingConnection(
                    oldSourceNodeId,
                    oldSourceBusIndex,
                    oldDestinationNodeId,
                    oldDestinationBusIndex,
                    newSourceNodeId,
                    newSourceBusIndex,
                    newDestinationNodeId,
                    newDestinationBusIndex,
                    type,
                    &errorMessage);

            if (reconnected)
            {
                rebuildAdvancedRoutingView();
                repaint();
            }

            return reconnected;
        };

    advancedRoutingView.onClearConnections = [this]
    {
        processor.getCore().clearAdvancedRoutingConnections();
        rebuildAdvancedRoutingView();
        showTemporaryStatusMessage(
            "Advanced routing cables cleared");
        repaint();
    };

    advancedRoutingView.onNodeMoved =
        [this](const juce::String& nodeId,
               juce::Point<int> position)
        {
            processor.getCore().setAdvancedRoutingNodePosition(
                nodeId,
                position);
        };

    advancedRoutingView.onAutoLayout = [this]
    {
        auto& core = processor.getCore();
        core.setAdvancedRoutingNodePosition(
            PluginCore::advancedAudioInputNodeId,
            { 20, 20 });

        int pluginRow = 0;
        for (int i = 0; i < core.getNumTabs(); ++i)
        {
            if (core.getTabModel().getTab(i).type
                == PluginSlotType::Empty)
            {
                continue;
            }

            core.setAdvancedRoutingNodePosition(
                core.getTabRoutingId(i),
                { 330, 50 + pluginRow * 90 });
            ++pluginRow;
        }

        core.setAdvancedRoutingNodePosition(
            PluginCore::advancedMainOutputNodeId,
            { 905, 20 });

        rebuildAdvancedRoutingView();
        repaint();
    };

    advancedRoutingView.onStatusMessage =
        [this](const juce::String& message)
        {
            showTemporaryStatusMessage(message);
            repaint();
        };

    macroMappingsView.onSetMappingEnabled =
        [this](const MacroMappingsView::ParameterEntry& entry,
               bool enabled,
               juce::String& errorMessage)
    {
        auto& core = processor.getCore();
        if (! core.setHostedParameterMacroEnabled(
                entry.tabIndex,
                entry.parameterIndex,
                enabled,
                &errorMessage))
        {
            return false;
        }

        showTemporaryStatusMessage(
            enabled
                ? (entry.macroIndex < 0
                       ? "Assigned next free Macro: "
                       : "Resumed Macro mapping: ")
                    + entry.pluginName + " / " + entry.parameterName
                : "Paused Macro mapping: "
                    + entry.pluginName + " / " + entry.parameterName);
        refreshMacroMappingsView();
        refreshDirtyUiOnly();
        macroMappingsView.repaint();
        return true;
    };

    macroMappingsView.onSetSeqwencerTarget =
        [this](const MacroMappingsView::ParameterEntry& entry,
               int lane,
               bool assigned,
               juce::String& errorMessage)
    {
        auto& core = processor.getCore();
        if (! core.setSeqwencerTargetAssignment(
                entry.tabIndex,
                entry.parameterIndex,
                lane,
                assigned,
                core.getSeqwencerSerialPairMask(),
                &errorMessage))
        {
            return false;
        }

        showTemporaryStatusMessage(
            juce::String(assigned ? "Seqwencer target enabled: "
                                  : "Seqwencer target paused: ")
            + entry.pluginName + " / " + entry.parameterName);
        refreshMacroMappingsView();
        refreshDirtyUiOnly();
        macroMappingsView.repaint();
        return true;
    };

    macroMappingsView.onDeleteMapping = [this](int macroIndex)
    {
        auto& core = processor.getCore();

        if (core.clearMacroMapping(macroIndex))
        {
            showTemporaryStatusMessage("Deleted Macro "
                                       + juce::String(macroIndex + 1).paddedLeft('0', 3));
            refreshMacroMappingsView();
            refreshDirtyUiOnly();
            macroMappingsView.repaint();
        }
    };

    macroMappingsView.onReplaceMapping = [this](int macroIndex)
    {
        auto& core = processor.getCore();

        if (! core.hasLastTouchedParameter())
        {
            showTemporaryStatusMessage("No last touched parameter detected");
            refreshDirtyUiOnly();
            repaint();
            return;
        }

        const auto description = core.getLastTouchedParameterDescription();

        if (core.replaceMacroMappingFromLastTouched(macroIndex))
        {
            showTemporaryStatusMessage("Replaced Macro "
                                       + juce::String(macroIndex + 1).paddedLeft('0', 3)
                                       + " with "
                                       + description);
            refreshMacroMappingsView();
            refreshDirtyUiOnly();
            macroMappingsView.repaint();
            return;
        }

        showTemporaryStatusMessage("That parameter is already mapped for this tab");
        refreshDirtyUiOnly();
        repaint();
    };

    macroMappingsView.onUndoLastEdit = [this]
    {
        auto& core = processor.getCore();

        if (core.undoLastMacroMappingsEdit())
        {
            showTemporaryStatusMessage("Restored previous macro mappings");
            refreshMacroMappingsView();
            refreshDirtyUiOnly();
            macroMappingsView.repaint();
        }
    };

    macroMappingsView.onClearAllMappings = [this]
    {
        auto& core = processor.getCore();

        if (core.getMacroMappings().isEmpty())
            return;

        const bool confirmed = juce::AlertWindow::showOkCancelBox(
            juce::AlertWindow::WarningIcon,
            "Clear All Macro Mappings",
            "Delete all macro mappings?",
            "Clear All",
            "Cancel",
            getWindowCenterTarget());

        if (! confirmed)
            return;

        core.clearAllMacroMappings();
        showTemporaryStatusMessage("Cleared all macro mappings");
        refreshMacroMappingsView();
        refreshDirtyUiOnly();
        macroMappingsView.repaint();
    };

    lastKnownDirtyState = processor.getCore().isDirty();
    lastKnownShowingState = isShowing();

    pointerControl.setSnapWeights(appSettings.getPointerControlXSnapWeight(),
                                  appSettings.getPointerControlYSnapWeight());
    pointerControl.setLaneTolerance(30.0f);

    processor.getCore().refreshAvailableMidiInputs();

    startTimer(60);
    refreshFromCore();
    syncManualBypassStatesFromCore();
    updateSaveButtonColours();

    // Prompt for restore issues that were detected before the editor was opened
    // (happens when the host restores plugin state before the UI exists).
    bool hasDeferredRestoreIssues = ! processor.getCore().getMissingPlugins().isEmpty();

    for (int i = 0; i < processor.getCore().getNumTabs(); ++i)
    {
        if (processor.getCore().tabNeedsAttention(i))
        {
            hasDeferredRestoreIssues = true;
            break;
        }
    }

    if (hasDeferredRestoreIssues)
    {
        buildAndStoreCurrentSessionPresetLoadReport();
        pendingMissingPluginPrompt = true;
        pendingMissingPluginPromptDelayTicks = 0;
    }
}

MainView::~MainView()
{
    DebugLog::write("[MainView] destructor | shutting down");

    stopTimer();

    dismissPluginPresetsPopup();

    if (menuBar != nullptr)
        menuBar->setModel(nullptr);

    hidePointerEditOverlay();
    closeAllDetachedPluginWindows();
    clearHostedEditor();
    processor.getCore()
        .setHostedPluginWillBeDisposedCallback({});
    pointerEditOverlayHost.reset();

    savePresetToolbarButton = nullptr;
    savePresetAsToolbarButton = nullptr;
    pluginPresetsToolbarButton = nullptr;

    DebugLog::write("[MainView] destructor complete");
}

juce::Point<int> MainView::getHostedEditorLocalPointFromScreen(juce::Point<int> screenPoint) const
{
    if (hostedEditor == nullptr)
        return {};

    return hostedEditor->getLocalPoint(nullptr, screenPoint);
}

juce::Point<int> MainView::getHostedEditorScreenPointFromLocal(juce::Point<int> localPoint) const
{
    if (hostedEditor == nullptr)
        return {};

    return hostedEditor->localPointToGlobal(localPoint);
}

juce::StringArray MainView::getMenuBarNames()
{
    juce::StringArray names;
    names.add("File");
    names.add("Presets");

    if (menuExtension != nullptr)
    {
        for (const auto& name : menuExtension->getAdditionalMenuNames())
        {
            if (name.isNotEmpty() && ! names.contains(name))
                names.add(name);
        }
    }

    names.add("MIDI");
    names.add("Options");
    names.add("Help");
    return names;
}

juce::PopupMenu MainView::getMenuForIndex(int topLevelMenuIndex,
                                          const juce::String& menuName)
{
    juce::ignoreUnused(topLevelMenuIndex);

    juce::PopupMenu menu;

    if (menuName == "File")
    {
        auto recentMenu = recentPresetMenuHelper.buildRecentPresetMenu(commandRecentPresetBase);

        menu.addItem(commandNewPreset, "New Preset");
        menu.addSeparator();
        menu.addItem(commandNewTab, "New Tab");
        menu.addItem(commandCloseCurrentTab, "Close Current Tab",
                     processor.getCore().getNumTabs() > 0);
        menu.addSeparator();
        menu.addItem(commandReplacePlugin, "Replace Plugin...");
        menu.addItem(commandNewPlugin, "New Plugin...");
        menu.addSeparator();
        menu.addItem(commandSavePreset, "Save Preset");
        menu.addItem(commandSavePresetAs, "Save Preset As...");
        menu.addItem(commandLoadPreset, "Load Preset...");
        menu.addSubMenu("Recent Presets", recentMenu);
        menu.addItem(commandLocateMissingPluginsNow, "Locate Missing Plugins...");
        menu.addItem(commandDeleteCurrentPreset,
                     "Delete Current Preset",
                     presetController.hasCurrentFile());
        menu.addSeparator();
        menu.addItem(commandOpenPresetsFolder, "Open Presets Folder");
        menu.addItem(commandPresetBackup, "Presets Backup");

        if (menuExtension != nullptr)
            menuExtension->addAdditionalItemsToMenu(menuName, menu);

        return menu;
    }

    if (menuName == "Presets")
        return buildDynamicPresetMenu();

    if (menuExtension != nullptr
        && menuExtension->getAdditionalMenuNames().contains(menuName))
    {
        return menuExtension->getAdditionalMenuForName(menuName);
    }

    if (menuName == "MIDI")
    {
        if (menuExtension != nullptr)
        {
            menuExtension->addAdditionalItemsToMenu(
                menuName,
                menu);
        }
        else
        {
            menu.addItem(
                commandMidiOutputSettings,
                "MIDI Settings...");

            menu.addSeparator();
        }

        menu.addItem(commandMidiMonitor, "MIDI Monitor");
        menu.addItem(commandRefreshMidiDevices, "Refresh MIDI Devices");
        menu.addSeparator();
        menu.addItem(commandMidiPanic, "Panic!   \t(Ctrl+Shift+P)");
        return menu;
    }

    if (menuName == "Options")
    {
        if (menuExtension != nullptr)
            menuExtension->addAdditionalItemsToMenu(menuName, menu);

        juce::PopupMenu keyboardWidthMenu;
        const int keyboardWidthMode = appSettings.getMidiKeyboardWidthMode();

        keyboardWidthMenu.addItem(commandMidiKeyboardFixedKeyWidth,
                                  "Keys",
                                  true,
                                  keyboardWidthMode == MidiKeyboardPanel::fixedKeyWidthMode);

        for (int octaves = 3; octaves <= 8; ++octaves)
        {
            keyboardWidthMenu.addItem(commandMidiKeyboardOctavesBase + octaves,
                                      juce::String(octaves),
                                      true,
                                      keyboardWidthMode == octaves);
        }

        juce::PopupMenu keyboardMenu;
        keyboardMenu.addItem(commandMidiKeyboardShow,
                             "Show",
                             true,
                             appSettings.getMidiKeyboardVisible());
        keyboardMenu.addItem(commandMidiKeyboardNoteNames,
                             "Notes",
                             true,
                             appSettings.getMidiKeyboardNoteNamesVisible());
        keyboardMenu.addSubMenu("Width", keyboardWidthMenu);

        juce::PopupMenu keyboardBendRangeMenu;
        const int keyboardBendRangeOctaves =
            appSettings.getMidiKeyboardBendRangeOctaves();

        for (int octaves = 1; octaves <= 4; ++octaves)
        {
            keyboardBendRangeMenu.addItem(
                commandMidiKeyboardBendRangeBase + octaves,
                juce::String(octaves)
                    + (octaves == 1 ? " Octave" : " Octaves"),
                true,
                keyboardBendRangeOctaves == octaves);
        }

        keyboardMenu.addSubMenu("Bend Range",
                                keyboardBendRangeMenu);
        menu.addSubMenu("Keyboard", keyboardMenu);

        menu.addItem(commandPointerControlSettings, "Pointer Control Settings");

        if (menuExtension != nullptr)
        {
            menu.addItem(commandRecording,
                         "Recording",
                         true,
                         recordingView.isVisible());
        }

        menu.addSeparator();

        juce::PopupMenu pluginRepairsMenu;
        pluginRepairsMenu.addItem(commandAutoSaveAfterPluginRepair,
                                  "Auto-Save Preset After Plugin Repair",
                                  true,
                                  appSettings.getAutoSaveAfterPluginRepair());
        pluginRepairsMenu.addSeparator();
        pluginRepairsMenu.addItem(commandAddPluginScanFolder,
                                  "Add Plugin Scan Folder...");
        pluginRepairsMenu.addItem(commandShowPluginScanFolders,
                                  "Show Plugin Scan Folders");
        pluginRepairsMenu.addItem(commandClearPluginScanFolders,
                                  "Clear Plugin Scan Folders",
                                  appSettings.getPluginScanFolders().size() > 0);

        menu.addSubMenu("Plugin Repairs", pluginRepairsMenu);
        menu.addSeparator();

        juce::PopupMenu debugMenu;
        debugMenu.addItem(commandEnableDebugLogging,
                          "Enable Debug Logging",
                          true,
                          appSettings.getDebugLoggingEnabled());
        debugMenu.addItem(commandEnableAdvancedDebugLogging,
                          "Enable Advanced Debug Logging",
                          appSettings.getDebugLoggingEnabled(),
                          appSettings.getAdvancedDebugLoggingEnabled());
        debugMenu.addItem(commandClearDebugLogOnStartup,
                          "Clear Debug Log On Startup",
                          true,
                          appSettings.getClearDebugLogOnStartup());
        debugMenu.addItem(commandClearDebugLogNow,
                          "Clear Debug Log Now");

        menu.addSubMenu("Debug", debugMenu);
        return menu;
    }

    if (menuName == "Help")
    {
        menu.addItem(commandInstructions, "Instructions");
        menu.addItem(commandPresetLoadReport, "Preset Load Report");
        menu.addSeparator();
        menu.addItem(9005, "About");
    }

    return menu;
}

void MainView::menuItemSelected(int menuItemID,
                                int topLevelMenuIndex)
{
    juce::ignoreUnused(topLevelMenuIndex);

    if (menuExtension != nullptr
        && menuExtension->handleAdditionalMenuCommand(menuItemID))
    {
        return;
    }

    if (recentPresetMenuHelper.isRecentPresetItemId(menuItemID, commandRecentPresetBase))
    {
        loadRecentPreset(menuItemID);
        return;
    }

    const int dynamicPresetIndex = menuItemID - commandDynamicPresetBase;

    if (juce::isPositiveAndBelow(dynamicPresetIndex, dynamicPresetMenuFiles.size()))
    {
        loadDynamicPreset(menuItemID);
        return;
    }

    const int requestedKeyboardOctaves =
        menuItemID - commandMidiKeyboardOctavesBase;

    if (requestedKeyboardOctaves >= 3
        && requestedKeyboardOctaves <= 8)
    {
        setMidiKeyboardWidthMode(requestedKeyboardOctaves);
        return;
    }

    const int requestedKeyboardBendRange =
        menuItemID - commandMidiKeyboardBendRangeBase;

    if (requestedKeyboardBendRange >= 1
        && requestedKeyboardBendRange <= 4)
    {
        setMidiKeyboardBendRangeOctaves(
            requestedKeyboardBendRange);
        return;
    }

    switch (menuItemID)
    {
        case commandNewPreset:
            if (promptToSaveIfNeeded())
                requestNewPreset();
            break;

        case commandNewTab:
            newTab();
            break;

        case commandCloseCurrentTab:
            closeCurrentTab();
            break;

        case commandSavePreset:
            savePreset();
            break;

        case commandSavePresetAs:
            savePresetAs();
            break;

        case commandLoadPreset:
            if (promptToSaveIfNeeded())
                loadPresetFromFile();
            break;

        case commandMidiOutputSettings:
            showMidiOutputSettingsDialog();
            break;

        case commandMidiMonitor:
            if (midiMonitorWindow == nullptr)
                midiMonitorWindow = std::make_unique<VstMidiMonitorWindow>(processor,
                                                                          appSettings,
                                                                          getWindowCenterTarget());

            midiMonitorWindow->setVisible(true);
            midiMonitorWindow->toFront(true);
            break;

        case commandRefreshMidiDevices:
            processor.getCore().refreshAvailableMidiInputs();
            refreshFromCore();
            repaint();
            break;

        case commandMidiPanic:
            sendMidiPanic();
            break;

        case commandDeleteCurrentPreset:
            deleteCurrentPreset();
            break;

        case commandOpenPresetsFolder:
            openPresetsFolder();
            break;

        case commandPresetBackup:
            backupPresetsToZip();
            break;

        case commandReplacePlugin:
            replacePlugin();
            break;

        case commandNewPlugin:
            newPlugin();
            break;

        case commandPointerControlSettings:
            showPointerControlSettingsDialog();
            break;

        case commandRecording:
            toggleRecordingView();
            break;

        case commandMidiKeyboardShow:
        {
            const bool shouldShow = ! appSettings.getMidiKeyboardVisible();

            if (! shouldShow)
                midiKeyboardPanel.releaseAllOwnedNotes();

            appSettings.setMidiKeyboardVisible(shouldShow);

            if (auto* parentEditor =
                    findParentComponentOfClass<PolyHostPluginEditor>())
            {
                parentEditor->updateMidiKeyboardVisibility();

                if (! showingRoutingView
                    && ! showingMacroMappingsView
                    && ! recordingView.isVisible())
                {
                    resizeParentEditorToFitHostedPlugin();
                }
            }

            resized();
            repaint();
            break;
        }

        case commandMidiKeyboardNoteNames:
        {
            const bool shouldShow =
                ! appSettings.getMidiKeyboardNoteNamesVisible();
            appSettings.setMidiKeyboardNoteNamesVisible(shouldShow);
            midiKeyboardPanel.setNoteNamesVisible(shouldShow);
            break;
        }

        case commandMidiKeyboardFixedKeyWidth:
            setMidiKeyboardWidthMode(MidiKeyboardPanel::fixedKeyWidthMode);
            break;

        case commandAutoSaveAfterPluginRepair:
            appSettings.setAutoSaveAfterPluginRepair(! appSettings.getAutoSaveAfterPluginRepair());
            break;

        case commandAddPluginScanFolder:
            addPluginScanFolder();
            break;

        case commandShowPluginScanFolders:
            showPluginScanFolders();
            break;

        case commandClearPluginScanFolders:
            clearPluginScanFolders();
            break;

        case commandLocateMissingPluginsNow:
            locateMissingPluginsNow();
            break;

        case commandEnableDebugLogging:
        {
            auto enabled = !appSettings.getDebugLoggingEnabled();
            appSettings.setDebugLoggingEnabled(enabled);
            DebugLog::setEnabled(enabled);

            if (!enabled)
            {
                appSettings.setAdvancedDebugLoggingEnabled(false);
                DebugLog::setAdvancedEnabled(false);
            }

            DebugLog::write("Debug logging " + juce::String(enabled ? "enabled" : "disabled"));
            refreshDirtyUiOnly();
            repaint();
            break;
        }

        case commandEnableAdvancedDebugLogging:
        {
            if (!appSettings.getDebugLoggingEnabled())
                break;

            auto advancedEnabled = !appSettings.getAdvancedDebugLoggingEnabled();
            appSettings.setAdvancedDebugLoggingEnabled(advancedEnabled);
            DebugLog::setAdvancedEnabled(advancedEnabled);
            DebugLog::write("Advanced debug logging "
                            + juce::String(advancedEnabled ? "enabled" : "disabled"));
            refreshDirtyUiOnly();
            repaint();
            break;
        }

        case commandClearDebugLogOnStartup:
        {
            auto shouldClear = !appSettings.getClearDebugLogOnStartup();
            appSettings.setClearDebugLogOnStartup(shouldClear);
            refreshDirtyUiOnly();
            repaint();
            break;
        }

        case commandClearDebugLogNow:
            DebugLog::clear();
            DebugLog::write("Debug log cleared");
            refreshDirtyUiOnly();
            repaint();
            break;

        case commandInstructions:
            PolyHostInstructions::show(getWindowCenterTarget());
            break;

        case commandPresetLoadReport:
            showPresetLoadReportDialog(true);
            break;

        case 9005:
            showAboutDialog();
            break;

        default:
            break;
    }
}

bool MainView::keyPressed(const juce::KeyPress& key)
{
    if (key == juce::KeyPress('P',
                              juce::ModifierKeys::ctrlModifier
                                  | juce::ModifierKeys::shiftModifier,
                              0))
    {
        sendMidiPanic();
        return true;
    }

    if (! pointerControlEditModeEnabled
        && ! showingRoutingView && ! showingMacroMappingsView
        && ! recordingView.isVisible() && ! isPluginPresetsPopupOpen()
        && ! key.getModifiers().isAnyModifierKeyDown())
    {
        const int code = key.getKeyCode();
        const int dx = (code == juce::KeyPress::rightKey ? 1 : 0)
                     - (code == juce::KeyPress::leftKey ? 1 : 0);
        const int dy = (code == juce::KeyPress::downKey ? 1 : 0)
                     - (code == juce::KeyPress::upKey ? 1 : 0);
        if ((dx != 0 || dy != 0) && pointerControl.jumpToAdjacentPoint(dx, dy))
            return true;
    }

    return false;
}

void MainView::timerCallback()
{
    if (draggedTabIndex >= 0)
        updateTabDragPosition();

    processor.sampleSuspensionDiagnostics();

    const int standaloneOutputPairCount =
        processor.getStandalonePhysicalOutputPairCount();

    if (standaloneOutputPairCount
            != lastKnownStandaloneOutputPairCount)
    {
        lastKnownStandaloneOutputPairCount =
            standaloneOutputPairCount;

        if (isShowingAdvancedRoutingView())
            rebuildAdvancedRoutingView();
    }

    auto controllerDisplayValue = 0;
    if (processor.consumeMidiKeyboardPitchBendDisplay(
            controllerDisplayValue))
    {
        midiKeyboardPanel.displayExternalPitchBend(
            controllerDisplayValue);
    }
    if (processor.consumeMidiKeyboardModulationDisplay(
            controllerDisplayValue))
    {
        midiKeyboardPanel.displayExternalModulation(
            controllerDisplayValue);
    }

    auto seqwencerSerialPairMask = 0;
    if (processor.getCore().consumeSeqwencerTargetBrowserRequest(
            seqwencerSerialPairMask))
    {
        showSeqwencerTargetBrowser(seqwencerSerialPairMask);
    }

    const auto currentTimeMs =
        juce::Time::getMillisecondCounter();

    if (lastCpuDisplayUpdateMs == 0
        || currentTimeMs - lastCpuDisplayUpdateMs >= 1000u)
    {
        lastCpuDisplayUpdateMs = currentTimeMs;

        const int currentCpuPercent =
            juce::jlimit(
                0,
                100,
                juce::roundToInt(
                    processor.getAudioCpuUsagePercent()));

        if (currentCpuPercent != lastDisplayedCpuPercent)
        {
            lastDisplayedCpuPercent = currentCpuPercent;
            repaint();
        }
    }

    const bool pluginPresetsPopupOpen = isPluginPresetsPopupOpen();

    if (pluginPresetsPopupOpen != lastKnownPluginPresetsPopupOpen)
    {
        lastKnownPluginPresetsPopupOpen = pluginPresetsPopupOpen;
        toolbar.repaint();

        if (pluginPresetsPopupOpen)
        {
            pointerControl.clearTarget();
            hidePointerEditOverlay();
        }
        else
        {
            pluginPresetsInstance = nullptr;
            updatePointerEditOverlay();
        }
    }

    processPendingPointerMidi();
    pointerControl.handleExternalMouseMove();
    pointerControl.releaseDragIfIdle((double) appSettings.getPointerControlDragReturnDelayMs());

    if (pointerControlEditModeEnabled && ! pointerEditGestureActive)
        updatePointerEditOverlay();

    pollPointerMapMouseButtonSwitching();

    monitorHostedEditorSizeChanges();

    auto currentDirtyState = processor.getCore().isDirty();

    if (currentDirtyState != lastKnownDirtyState)
    {
        DebugLog::writeAdvanced("[MainView] timerCallback | dirty state changed | dirty="
                                + juce::String(currentDirtyState ? "true" : "false"));

        lastKnownDirtyState = currentDirtyState;

        if (pointerControlEditModeEnabled)
        {
            updateSaveButtonColours();
            repaint();
        }
        else
        {
            refreshDirtyUiOnly();
        }
    }

    if (temporaryStatusExpiryMs != 0
        && juce::Time::getMillisecondCounter() >= temporaryStatusExpiryMs)
    {
        temporaryStatusExpiryMs = 0;
        temporaryStatusMessage.clear();

        if (pointerControlEditModeEnabled)
        {
            repaint();
        }
        else
        {
            refreshDirtyUiOnly();
            repaint();
        }
    }

    if (pendingMissingPluginPrompt && isShowing())
    {
        // Wait ~2 seconds (timer fires at ~60ms, so 33 ticks ≈ 2 seconds).
        // This lets the host finish opening the editor before the report panel appears.
        if (pendingMissingPluginPromptDelayTicks < 33)
        {
            ++pendingMissingPluginPromptDelayTicks;
        }
        else
        {
            pendingMissingPluginPrompt = false;
            pendingMissingPluginPromptDelayTicks = 0;

            if (! processor.getCore().hasLastPresetLoadReport())
                buildAndStoreCurrentSessionPresetLoadReport();

            if (processor.getCore().lastPresetLoadReportHadIssues())
                showPresetLoadReportDialog(false);
        }
    }

    const bool currentShowingState = isShowing();

    if (currentShowingState != lastKnownShowingState)
    {
        DebugLog::write("[Window] timerCallback | visibility changed | isShowing="
                        + juce::String(currentShowingState ? "true" : "false"));

        lastKnownShowingState = currentShowingState;

        if (currentShowingState)
        {
            if (hostedEditor == nullptr)
                refreshHostedEditorForWindowReopen();
            else
                DebugLog::write("[Window] show already has hosted editor; plugin reload skipped");
        }
        else
        {
            clearHostedEditorForWindowClose();
        }
    }
}

MainView::DetachedPluginWindow*
MainView::findDetachedPluginWindow(
    juce::AudioPluginInstance* instance) const
{
    if (instance == nullptr)
        return nullptr;

    for (auto* window : detachedPluginWindows)
        if (window != nullptr
            && window->getPluginInstance() == instance)
        {
            return window;
        }

    return nullptr;
}

MainView::DetachedPluginWindow*
MainView::findDetachedPluginWindow(
    const juce::String& routingId) const
{
    for (auto* window : detachedPluginWindows)
        if (window != nullptr
            && window->getRoutingId() == routingId)
        {
            return window;
        }

    return nullptr;
}

bool MainView::isPluginEditorDetached(
    juce::AudioPluginInstance* instance) const
{
    return findDetachedPluginWindow(instance) != nullptr;
}

void MainView::detachPluginEditor(int tabIndex)
{
    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    auto* instance = core.getPluginInstanceForTab(tabIndex);

    if (instance == nullptr || ! instance->hasEditor())
    {
        showTemporaryStatusMessage(
            "This plugin does not provide an editor");
        return;
    }

    if (auto* existingWindow =
            findDetachedPluginWindow(instance))
    {
        existingWindow->bringToFront();
        return;
    }

    setPointerControlEditMode(false);
    pointerControl.clearTarget();
    clearHostedEditor();

    if (instance->getActiveEditor() != nullptr)
    {
        DebugLog::write(
            "[DetachedEditor] editor creation blocked by an existing active editor");
        showTemporaryStatusMessage(
            "Plugin editor is already open");
        refreshFromCore();
        return;
    }

    auto detachedEditor =
        std::unique_ptr<juce::AudioProcessorEditor>(
            instance->createEditorAndMakeActive());

    if (detachedEditor == nullptr)
    {
        DebugLog::write(
            "[DetachedEditor] plugin failed to create an editor");
        showTemporaryStatusMessage(
            "Plugin editor could not be opened");
        refreshFromCore();
        return;
    }

    const auto routingId = core.getTabRoutingId(tabIndex);
    const auto tabName =
        core.getTabModel().getTab(tabIndex).name;

    auto* window = detachedPluginWindows.add(
        new DetachedPluginWindow(
            *this,
            routingId,
            tabName,
            *instance,
            std::move(detachedEditor)));

    DebugLog::write(
        "[DetachedEditor] opened | tabIndex="
        + juce::String(tabIndex)
        + " | routingId="
        + routingId);

    showTemporaryStatusMessage(
        "Plugin editor opened in a new window");
    refreshFromCore();

    if (window != nullptr)
        window->bringToFront();
}

void MainView::returnDetachedPluginEditor(int tabIndex)
{
    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    auto* instance = core.getPluginInstanceForTab(tabIndex);

    if (findDetachedPluginWindow(instance) == nullptr)
        return;

    closeDetachedPluginWindowForInstance(
        instance,
        false,
        false);

    DebugLog::write(
        "[DetachedEditor] returned to PHI | tabIndex="
        + juce::String(tabIndex));

    showTemporaryStatusMessage(
        "Plugin editor returned to PHI");
    refreshFromCore();
}

void MainView::requestCloseDetachedPluginWindow(
    const juce::String& routingId)
{
    juce::MessageManager::callAsync(
        [safe = juce::Component::SafePointer<MainView>(this),
         routingId]
        {
            if (safe == nullptr)
                return;

            auto* window =
                safe->findDetachedPluginWindow(routingId);

            if (window == nullptr)
                return;

            safe->closeDetachedPluginWindowForInstance(
                window->getPluginInstance(),
                false,
                true);
        });
}

void MainView::closeDetachedPluginWindowForInstance(
    juce::AudioPluginInstance* instance,
    bool abandonWithoutCleanup,
    bool refreshSelectedTab)
{
    if (instance == nullptr)
        return;

    const bool selectedTabUsesInstance =
        processor.getCore().getMainPluginInstance()
            == instance;

    for (int i = detachedPluginWindows.size();
         --i >= 0;)
    {
        auto* window = detachedPluginWindows[i];

        if (window == nullptr
            || window->getPluginInstance() != instance)
        {
            continue;
        }

        if (abandonWithoutCleanup)
            window->abandonPluginEditor();

        detachedPluginWindows.remove(i, true);

        if (refreshSelectedTab
            && selectedTabUsesInstance
            && isShowing())
        {
            refreshFromCore();
            repaint();
        }

        return;
    }
}

void MainView::closeAllDetachedPluginWindows(
    bool abandonWithoutCleanup)
{
    while (! detachedPluginWindows.isEmpty())
    {
        auto* window = detachedPluginWindows.getLast();

        if (window != nullptr && abandonWithoutCleanup)
            window->abandonPluginEditor();

        detachedPluginWindows.remove(
            detachedPluginWindows.size() - 1,
            true);
    }
}

void MainView::handleHostedPluginWillBeDisposed(
    juce::AudioPluginInstance* instance,
    bool abandonWithoutCleanup)
{
    JUCE_ASSERT_MESSAGE_MANAGER_IS_LOCKED

    if (instance == nullptr)
        return;

    if (pluginPresetsInstance == instance)
        dismissPluginPresetsPopup();

    if (hostedEditor != nullptr
        && hostedEditorInstance == instance)
    {
        if (abandonWithoutCleanup)
        {
            editorHolder.removeChildComponent(
                hostedEditor.get());
            hostedEditor.release();
            hostedEditorInstance = nullptr;
            pointerControl.clearTarget();
            hidePointerEditOverlay();
        }
        else
        {
            clearHostedEditor();
        }
    }

    closeDetachedPluginWindowForInstance(
        instance,
        abandonWithoutCleanup,
        false);
}

void MainView::clearHostedEditor()
{
    DebugLog::write("[PresetTeardown] 01 editor clear entered | hasEditor="
                    + juce::String(hostedEditor != nullptr ? "true" : "false"));

    if (hostedEditor != nullptr)
    {
        DebugLog::writeAdvanced("[HostedEditor] clearing hosted editor");

        if (hostedEditorInstance != nullptr)
        {
            DebugLog::write("[PresetTeardown] 02 editorBeingDeleted call begin");
            hostedEditorInstance->editorBeingDeleted(
                hostedEditor.get());
            DebugLog::write("[PresetTeardown] 03 editorBeingDeleted call returned");
        }
        else
        {
            DebugLog::write("[PresetTeardown] 03 editorBeingDeleted skipped | no plugin instance");
        }

        DebugLog::write("[PresetTeardown] 04 editor detach begin");
        editorHolder.removeChildComponent(hostedEditor.get());
        DebugLog::write("[PresetTeardown] 05 editor detach returned");

        DebugLog::write("[PresetTeardown] 06 editor delete begin");
        hostedEditor.reset();
        DebugLog::write("[PresetTeardown] 07 editor delete returned");
    }

    hostedEditorInstance = nullptr;

    lastObservedHostedEditorWidth = 0;
    lastObservedHostedEditorHeight = 0;
    lastHostedEditorAutoResizeMs = 0;

    contentPlaceholder.setVisible(true);
    updatePointerEditOverlay();

    DebugLog::write("[PresetTeardown] 08 editor clear complete");
}

bool MainView::promptToSaveIfNeeded()
{
    auto& core = processor.getCore();

    DebugLog::write("[Preset] promptToSaveIfNeeded | dirty="
                    + juce::String(core.isDirty() ? "true" : "false"));

    if (! core.isDirty())
        return true;

    auto decision = unsavedChangesHelper.promptToSaveChanges(getWindowCenterTarget());

    if (decision == UnsavedChangesHelper::Decision::cancel)
    {
        DebugLog::write("[Preset] promptToSaveIfNeeded | user chose cancel");
        return false;
    }

    if (decision == UnsavedChangesHelper::Decision::discard)
    {
        DebugLog::write("[Preset] promptToSaveIfNeeded | user chose discard");
        return true;
    }

    if (decision == UnsavedChangesHelper::Decision::save)
    {
        DebugLog::write("[Preset] promptToSaveIfNeeded | user chose save");
        savePreset();
        return ! core.isDirty();
    }

    return true;
}

void MainView::requestNewPreset()
{
    DebugLog::write("[Preset] New Preset operation queued");

    juce::MessageManager::callAsync(
        [safeThis = juce::Component::SafePointer<MainView>(this)]
        {
            if (safeThis == nullptr)
                return;

            DebugLog::write("[Preset] queued New Preset operation begin");
            safeThis->createNewPreset();
        });
}

void MainView::createNewPreset(bool scheduleDeferredUiReset)
{
    DebugLog::write("[Preset] createNewPreset requested");

    ScopedPresetProcessingSuspension presetProcessingSuspension(
        processor,
        "New Preset");

    DebugLog::write("[PresetTeardown] 00 New Preset teardown begin");
    clearHostedEditor();
    DebugLog::write("[PresetTeardown] 09 editor clear returned to New Preset");
    soloedTabIndices.clear();
    manualBypassStates.clear();

    auto& core = processor.getCore();
    DebugLog::write("[PresetTeardown] 10 core reset begin");
    core.resetForNewPreset();
    DebugLog::write("[PresetTeardown] 19 core reset returned");
    presetController.clearForNewPreset();

    if (menuExtension != nullptr)
    {
        menuExtension->setCurrentHostTempoBpm(
            menuExtension->getDefaultHostTempoBpm());
    }

    pendingMissingPluginPrompt = false;
    pendingMissingPluginPromptDelayTicks = 0;
    showingRoutingView = false;

    if (! scheduleDeferredUiReset)
    {
        DebugLog::write(
            "[PresetTeardown] 20 deferred UI reset skipped | caller will refresh");
        return;
    }

    DebugLog::write("[PresetTeardown] 20 deferred UI reset scheduled");

    juce::MessageManager::callAsync(
        [safeThis = juce::Component::SafePointer<MainView>(this)]
        {
            if (safeThis == nullptr)
                return;

            DebugLog::write("[PresetTeardown] 21 deferred UI reset begin");
            DebugLog::write("[PresetTeardown] 22 refreshFromCore begin");

            {
                const juce::ScopedValueSetter<bool> suppressResize(
                    safeThis->suppressEmptyEditorResize,
                    true);

                safeThis->refreshFromCore();
            }

            DebugLog::write("[PresetTeardown] 23 refreshFromCore returned");

            safeThis->repaint();
            safeThis->syncManualBypassStatesFromCore();

            DebugLog::write("[PresetTeardown] 24 delayed default editor resize scheduled");

            juce::Timer::callAfterDelay(
                150,
                [safeThis]
                {
                    if (safeThis == nullptr)
                        return;

                    if (safeThis->recordingView.isVisible())
                    {
                        DebugLog::write(
                            "[PresetTeardown] 25 delayed default editor resize skipped | Recording View visible");
                        return;
                    }

                    auto& core = safeThis->processor.getCore();

                    if (core.getMainPluginInstance() != nullptr
                        || core.getNumTabs() != 1)
                    {
                        DebugLog::write(
                            "[PresetTeardown] 25 delayed default editor resize skipped | state changed");
                        return;
                    }

                    DebugLog::write(
                        "[PresetTeardown] 25 delayed default editor resize begin");
                    safeThis->resizeParentEditorToFitHostedPlugin();
                    DebugLog::write(
                        "[PresetTeardown] 25 delayed default editor resize returned");
                });

            DebugLog::write("[PresetTeardown] 26 deferred UI reset complete");
        });
}

void MainView::rebuildPresetDropdown()
{
    auto currentText = presetDropdown.getText();

    presetDropdown.clear(juce::dontSendNotification);
    presetDropdown.addItem("New Preset", 1);
    presetDropdown.addSeparator();

    auto recentPresetPaths = presetController.getRecentPresetPaths();
    juce::StringArray presetNames;

    for (int i = 0; i < recentPresetPaths.size(); ++i)
    {
        juce::File presetFile(recentPresetPaths[i]);

        if (presetFile.existsAsFile())
            presetNames.addIfNotAlreadyThere(presetFile.getFileNameWithoutExtension());
    }

    DebugLog::writeAdvanced("[Preset] rebuildPresetDropdown | recentPresetCount="
                            + juce::String(presetNames.size()));

    presetNames.sort(true);

    int itemId = 2;
    for (int i = 0; i < presetNames.size(); ++i)
    {
        presetDropdown.addItem(presetNames[i], itemId);
        ++itemId;
    }

    presetDropdown.setText(currentText, juce::dontSendNotification);
}

void MainView::rebuildPointerMapDropdown()
{
    auto& core = processor.getCore();
    const int tabIndex = core.getSelectedTabIndex();

    updatingPointerMapDropdown = true;
    pointerMapDropdown.clear(juce::dontSendNotification);
    pointerMapChoices.clear();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs())
        || core.getMainPluginInstance() == nullptr)
    {
        pointerMapDropdown.setEnabled(false);
        pointerMapDropdown.setText("Map: None", juce::dontSendNotification);
        updatingPointerMapDropdown = false;
        return;
    }

    pointerMapDropdown.setEnabled(true);

    int selectedId = 0;

    pointerMapChoices = core.getAvailableGlobalPointerMapsForTab(tabIndex);

    for (int i = 0; i < pointerMapChoices.size(); ++i)
    {
        const auto& choice = pointerMapChoices.getReference(i);
        const int itemId = 100 + i;

        pointerMapDropdown.addItem(choice.displayName, itemId);

        if (choice.selected)
            selectedId = itemId;
    }

    if (pointerMapDropdown.getNumItems() == 0)
    {
        const auto activeMapText = core.getActivePointerMapSourceText(tabIndex);
        pointerMapDropdown.setEnabled(false);
        pointerMapDropdown.setText(activeMapText.isNotEmpty() && activeMapText != "None"
                                       ? ("Map: " + activeMapText)
                                       : "Map: None",
                                   juce::dontSendNotification);
    }
    else if (selectedId > 0)
    {
        pointerMapDropdown.setSelectedId(selectedId, juce::dontSendNotification);
    }
    else
    {
        const auto activeMapText = core.getActivePointerMapSourceText(tabIndex);
        pointerMapDropdown.setText(activeMapText.isNotEmpty() ? activeMapText : "Map: None",
                                   juce::dontSendNotification);
    }

    updatingPointerMapDropdown = false;
}

void MainView::handlePointerMapSelection()
{
    if (updatingPointerMapDropdown)
        return;

    auto& core = processor.getCore();
    const int tabIndex = core.getSelectedTabIndex();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    const int selectedId = pointerMapDropdown.getSelectedId();

    const int choiceIndex = selectedId - 100;

    if (! juce::isPositiveAndBelow(choiceIndex, pointerMapChoices.size()))
        return;

    const auto choice = pointerMapChoices.getReference(choiceIndex);

    if (core.loadGlobalPointerMapForTabByRelativePath(tabIndex, choice.relativePath))
    {
        showTemporaryStatusMessage("Pointer map selected: " + choice.displayName);
        refreshPointerControlTarget();
        updatePointerEditOverlay();
        refreshDirtyUiOnly();
        repaint();
    }
    else
    {
        showTemporaryStatusMessage("Failed to load pointer map: " + choice.displayName);
        rebuildPointerMapDropdown();
        repaint();
    }
}

void MainView::pollPointerMapMouseButtonSwitching()
{
   #if JUCE_WINDOWS
    const bool backButtonDown = (GetAsyncKeyState(polyHostVkXButton1) & 0x8000) != 0;
    const bool forwardButtonDown = (GetAsyncKeyState(polyHostVkXButton2) & 0x8000) != 0;

    const bool shouldIgnore =
        ! isShowing()
        || pointerControlEditModeEnabled
        || pointerEditGestureActive
        || showingRoutingView
        || showingMacroMappingsView
        || hostedEditor == nullptr
        || ! hostedEditor->isShowing();

    if (shouldIgnore)
    {
        pointerMapBackMouseButtonWasDown = backButtonDown;
        pointerMapForwardMouseButtonWasDown = forwardButtonDown;
        return;
    }

    const bool backPressed = backButtonDown && ! pointerMapBackMouseButtonWasDown;
    const bool forwardPressed = forwardButtonDown && ! pointerMapForwardMouseButtonWasDown;

    if (backPressed != forwardPressed)
        selectAdjacentPointerMap(backPressed ? -1 : 1);

    pointerMapBackMouseButtonWasDown = backButtonDown;
    pointerMapForwardMouseButtonWasDown = forwardButtonDown;
   #endif
}

void MainView::selectAdjacentPointerMap(int direction)
{
    if (direction == 0)
        return;

    auto& core = processor.getCore();
    const int tabIndex = core.getSelectedTabIndex();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs())
        || core.getMainPluginInstance() == nullptr)
    {
        return;
    }

    pointerMapChoices = core.getAvailableGlobalPointerMapsForTab(tabIndex);

    const int numChoices = pointerMapChoices.size();

    if (numChoices < 2)
        return;

    int currentIndex = -1;

    for (int i = 0; i < numChoices; ++i)
    {
        if (pointerMapChoices.getReference(i).selected)
        {
            currentIndex = i;
            break;
        }
    }

    if (currentIndex < 0)
    {
        const int selectedId = pointerMapDropdown.getSelectedId();
        const int comboIndex = selectedId - 100;

        if (juce::isPositiveAndBelow(comboIndex, numChoices))
            currentIndex = comboIndex;
    }

    int nextIndex = 0;

    if (currentIndex >= 0)
        nextIndex = (currentIndex + direction + numChoices) % numChoices;
    else
        nextIndex = direction < 0 ? numChoices - 1 : 0;

    if (! juce::isPositiveAndBelow(nextIndex, numChoices))
        return;

    const auto choice = pointerMapChoices.getReference(nextIndex);

    if (core.loadGlobalPointerMapForTabByRelativePath(tabIndex, choice.relativePath))
    {
        showTemporaryStatusMessage("Pointer map: " + choice.displayName);
        rebuildPointerMapDropdown();
        refreshPointerControlTarget();
        updatePointerEditOverlay();
        refreshDirtyUiOnly();
        repaint();
    }
    else
    {
        showTemporaryStatusMessage("Failed to load pointer map: " + choice.displayName);
        rebuildPointerMapDropdown();
        repaint();
    }
}

void MainView::handlePresetSelection()
{
    auto selectedId = presetDropdown.getSelectedId();

    DebugLog::write("[Preset] handlePresetSelection | selectedId=" + juce::String(selectedId));

    if (selectedId == 1)
    {
        DebugLog::write("[Preset] New Preset selected from dropdown");

        if (promptToSaveIfNeeded())
            requestNewPreset();

        return;
    }

    if (selectedId <= 1)
        return;

    auto recentPresetPaths = presetController.getRecentPresetPaths();
    juce::Array<juce::File> validFiles;
    juce::StringArray presetNames;

    for (int i = 0; i < recentPresetPaths.size(); ++i)
    {
        juce::File presetFile(recentPresetPaths[i]);

        if (! presetFile.existsAsFile())
            continue;

        auto presetName = presetFile.getFileNameWithoutExtension();

        if (! presetNames.contains(presetName))
        {
            presetNames.add(presetName);
            validFiles.add(presetFile);
        }
    }

    juce::Array<int> sortedIndices;
    for (int i = 0; i < presetNames.size(); ++i)
        sortedIndices.add(i);

    std::sort(sortedIndices.begin(), sortedIndices.end(),
              [&presetNames](int a, int b)
              {
                  return presetNames[a].compareIgnoreCase(presetNames[b]) < 0;
              });

    int recentIndex = selectedId - 2;

    if (! juce::isPositiveAndBelow(recentIndex, sortedIndices.size()))
        return;

    auto selectedFile = validFiles.getReference(sortedIndices.getReference(recentIndex));
    DebugLog::write("[Preset] Dropdown preset selected | file=" + selectedFile.getFullPathName());

    if (! promptToSaveIfNeeded())
    {
        refreshDirtyUiOnly();
        return;
    }

    loadSessionFromFile(selectedFile);
}

void MainView::reloadCurrentPreset()
{
    DebugLog::write("[Preset] reloadCurrentPreset requested");

    dismissMidiAssignmentsPopup();

    auto currentFile = presetController.getCurrentFile();

    if (! currentFile.existsAsFile())
    {
        DebugLog::write("[Preset] reloadCurrentPreset | no saved preset file exists");
        processor.getCore().setStatusText("No saved preset to reload");
        refreshDirtyUiOnly();
        repaint();
        return;
    }

    const auto message =
        "Discard all unsaved changes and reload this preset?\n\n\""
        + currentFile.getFileNameWithoutExtension()
        + "\"";

    if (! juce::AlertWindow::showOkCancelBox(
            juce::AlertWindow::WarningIcon,
            "Revert Preset",
            message,
            "Revert Changes",
            "Cancel",
            getWindowCenterTarget()))
    {
        DebugLog::write("[Preset] reloadCurrentPreset | user cancelled");
        return;
    }

    DebugLog::write("[Preset] reloadCurrentPreset | user confirmed | file="
                    + currentFile.getFullPathName());

    loadSessionFromFile(currentFile);
}

void MainView::sendMidiPanic()
{
    DebugLog::write("[MIDI] sendMidiPanic requested");

    dismissMidiAssignmentsPopup();
    midiKeyboardPanel.releaseAllOwnedNotes();
    processor.getCore().sendMidiPanic();
    refreshDirtyUiOnly();
    repaint();
}

void MainView::setMidiKeyboardWidthMode(int widthMode)
{
    appSettings.setMidiKeyboardWidthMode(widthMode);
    midiKeyboardPanel.setWidthMode(appSettings.getMidiKeyboardWidthMode());
    resized();
    repaint();
}

void MainView::setMidiKeyboardBendRangeOctaves(int octaves)
{
    appSettings.setMidiKeyboardBendRangeOctaves(octaves);
    processor.setMidiKeyboardPitchBendRangeOctaves(
        appSettings.getMidiKeyboardBendRangeOctaves());
}

void MainView::showTemporaryStatusMessage(const juce::String& text)
{
    temporaryStatusMessage = text;
    temporaryStatusExpiryMs = juce::Time::getMillisecondCounter() + 5000;
    repaint();
}

juce::Component* MainView::getWindowCenterTarget() const
{
    if (auto* parentEditor = findParentComponentOfClass<PolyHostPluginEditor>())
        return parentEditor;

    return const_cast<MainView*>(this);
}

void MainView::closePointerEditOverlayFromMouse()
{
    if (! pointerControlEditModeEnabled)
        return;

    setPointerControlEditMode(false);
    showTemporaryStatusMessage("Pointer Control Edit Mode closed");
}

void MainView::setPointerEditGestureActive(bool shouldBeActive)
{
    pointerEditGestureActive = shouldBeActive;
}

bool MainView::isPointerEditGestureActive() const
{
    return pointerEditGestureActive;
}

void MainView::setPointerControlEditMode(bool shouldEnable)
{
    pointerControlEditModeEnabled = shouldEnable;

    if (auto* item = toolbar.getItemComponent(ToolbarFactory::pointerControlEdit))
        item->repaint();

    updatePointerEditOverlay();
    repaint();
}

void MainView::togglePointerControlEditMode()
{
    setPointerControlEditMode(! pointerControlEditModeEnabled);
}

void MainView::hidePointerEditOverlay()
{
    pointerEditGestureActive = false;

    if (pointerEditOverlayHost != nullptr)
        pointerEditOverlayHost->setVisible(false);
}

void MainView::updatePointerEditOverlay()
{
    if (! pointerControlEditModeEnabled)
    {
        hidePointerEditOverlay();
        return;
    }

    if (showingRoutingView
        || showingMacroMappingsView
        || recordingView.isVisible()
        || isPluginPresetsPopupOpen()
        || hostedEditor == nullptr
        || ! hostedEditor->isShowing())
    {
        hidePointerEditOverlay();
        return;
    }

    auto screenBounds = hostedEditor->getScreenBounds();

    if (screenBounds.isEmpty())
    {
        hidePointerEditOverlay();
        return;
    }

    auto overlayBounds = screenBounds;
    constexpr int pointerOverlayControlStripHeight = 26;
    overlayBounds.setBottom(screenBounds.getBottom() + pointerOverlayControlStripHeight);

    if (pointerEditOverlayHost == nullptr)
    {
        pointerEditOverlayHost = std::make_unique<PointerEditOverlayHost>(*this);
        pointerEditOverlayHost->addToDesktop(juce::ComponentPeer::windowIsTemporary
                                             | juce::ComponentPeer::windowIgnoresKeyPresses);
    }

    pointerEditOverlayHost->setBounds(overlayBounds);
    pointerEditOverlayHost->setVisible(true);
    pointerEditOverlayHost->toFront(false);
    pointerEditOverlayHost->refresh();
}

void MainView::refreshPointerControlTarget()
{
    if (showingRoutingView
        || recordingView.isVisible()
        || isPluginPresetsPopupOpen())
    {
        pointerControl.clearTarget();
        lastPointerTargetBounds = {};
        lastPointerTargetTabIndex = -1;
        lastPointerJumpPointCount = -1;
        lastPointerXccValue = -1;
        lastPointerYccValue = -1;
        DebugLog::writeAdvanced("[PointerControl] refreshPointerControlTarget | skipped, showing non-plugin view");
        return;
    }

    if (hostedEditor == nullptr || ! hostedEditor->isShowing())
    {
        pointerControl.clearTarget();
        lastPointerTargetBounds = {};
        lastPointerTargetTabIndex = -1;
        lastPointerJumpPointCount = -1;
        lastPointerXccValue = -1;
        lastPointerYccValue = -1;
        DebugLog::writeAdvanced("[PointerControl] refreshPointerControlTarget | skipped, no hosted editor");
        return;
    }

    auto targetBounds = hostedEditor->getScreenBounds();

    if (targetBounds.isEmpty())
    {
        pointerControl.clearTarget();
        lastPointerTargetBounds = {};
        lastPointerTargetTabIndex = -1;
        lastPointerJumpPointCount = -1;
        lastPointerXccValue = -1;
        lastPointerYccValue = -1;
        DebugLog::writeAdvanced("[PointerControl] refreshPointerControlTarget | skipped, empty bounds");
        return;
    }

    auto& core = processor.getCore();
    const int tabIndex = core.getSelectedTabIndex();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
    {
        pointerControl.clearTarget();
        lastPointerTargetBounds = {};
        lastPointerTargetTabIndex = -1;
        lastPointerJumpPointCount = -1;
        lastPointerXccValue = -1;
        lastPointerYccValue = -1;
        DebugLog::writeAdvanced("[PointerControl] refreshPointerControlTarget | skipped, invalid tab index");
        return;
    }

    const auto& storedPoints = core.getTabPointerJumpPoints(tabIndex);

    const bool boundsChanged = (targetBounds != lastPointerTargetBounds);
    const bool tabChanged = (tabIndex != lastPointerTargetTabIndex);
    const bool pointCountChanged = (storedPoints.size() != lastPointerJumpPointCount);
    juce::ignoreUnused(tabChanged, pointCountChanged);

    const bool shouldRefreshPoints = true;

    if (boundsChanged || tabChanged || ! pointerControl.hasTarget())
    {
        if (tabChanged)
            pointerControl.clearTarget();
        DebugLog::writeAdvanced("[PointerControl] refreshPointerControlTarget | bounds changed | tabIndex="
                                + juce::String(tabIndex)
                                + " | bounds="
                                + targetBounds.toString()
                                + " | points="
                                + juce::String(storedPoints.size()));

        pointerControl.setTargetScreenBounds(targetBounds);
        lastPointerTargetBounds = targetBounds;
    }

    pointerControl.setSnapWeights(appSettings.getPointerControlXSnapWeight(),
                                  appSettings.getPointerControlYSnapWeight());
    pointerControl.setLaneTolerance(core.getTabPointerLaneTolerance(tabIndex));

    if (shouldRefreshPoints)
    {
        juce::Array<PointerControl::JumpPoint> convertedPoints;

        for (int i = 0; i < storedPoints.size(); ++i)
        {
            const auto& stored = storedPoints.getReference(i);

            PointerControl::JumpPoint point;
            point.x = stored.x;
            point.y = stored.y;
            convertedPoints.add(point);
        }

        pointerControl.setJumpPoints(convertedPoints, hostedEditor->getLocalBounds());
        pointerControl.setFreeZones(core.getTabPointerFreeZones(tabIndex),
                                    hostedEditor->getLocalBounds());
        lastPointerTargetTabIndex = tabIndex;
        lastPointerJumpPointCount = storedPoints.size();
    }
}

void MainView::processPendingPointerMidi()
{
    if (pointerEditGestureActive || isPluginPresetsPopupOpen())
    {
        PolyHostPluginProcessor::PointerMidiEvent ignoredEvent;

        while (processor.popNextPointerMidiEvent(ignoredEvent))
        {
        }

        return;
    }

    auto* thisWindow = findParentComponentOfClass<juce::TopLevelWindow>();
    juce::ignoreUnused(thisWindow);

    refreshPointerControlTarget();

    auto getRelativeDeltaForMode = [](int mode, int ccValue)
    {
        if (mode == 2)
        {
            if (ccValue == 127)
                return -1;
            if (ccValue == 1)
                return 1;
        }
        else if (mode == 3)
        {
            if (ccValue == 63)
                return -1;
            if (ccValue == 65)
                return 1;
        }
        else if (mode == 4)
        {
            if (ccValue == 15)
                return -1;
            if (ccValue == 17)
                return 1;
        }

        return 0;
    };

    PolyHostPluginProcessor::PointerMidiEvent event;

    while (processor.popNextPointerMidiEvent(event))
    {
        if (! event.valid)
            continue;

        const int cc = event.controllerNumber;
        const int value = event.controllerValue;

        const int pointerXcc = appSettings.getPointerControlXccNumber();
        const int pointerYcc = appSettings.getPointerControlYccNumber();
        const int pointerAdjustCc = appSettings.getPointerControlAdjustCcNumber();
        const int pointerTabCc = appSettings.getPointerControlTabCcNumber();
        const int pointerLeftMouseCc = appSettings.getPointerControlLeftMouseCcNumber();
        const int pointerMiddleMouseCc = appSettings.getPointerControlMiddleMouseCcNumber();
        const int pointerRightMouseCc = appSettings.getPointerControlRightMouseCcNumber();
        const int pointerCursorUpKeyCc = appSettings.getPointerControlCursorUpKeyCcNumber();
        const int pointerCursorDownKeyCc = appSettings.getPointerControlCursorDownKeyCcNumber();
        const int pointerEnterKeyCc = appSettings.getPointerControlEnterKeyCcNumber();
        const int pointerToleranceCc = appSettings.getPointerControlToleranceCcNumber();
        const int pointerSensitivityCc = appSettings.getPointerControlSensitivityCcNumber();
        const int pointerCcMode = appSettings.getPointerControlAdjustCcMode();

        if (cc == pointerXcc)
        {
            DebugLog::writeAdvanced("[PointerControl] MIDI X | cc="
                                    + juce::String(cc)
                                    + " | value="
                                    + juce::String(value));

            if (pointerCcMode == 1)
            {
                pointerControl.panX(value);
                lastPointerXccValue = value;
            }
            else
            {
                const int delta = getRelativeDeltaForMode(pointerCcMode, value);

                if (delta != 0)
                    pointerControl.panXRelative(delta);

                lastPointerXccValue = -1;
            }
        }
        else if (cc == pointerYcc)
        {
            DebugLog::writeAdvanced("[PointerControl] MIDI Y | cc="
                                    + juce::String(cc)
                                    + " | value="
                                    + juce::String(value));

            if (pointerCcMode == 1)
            {
                pointerControl.panY(value);
                lastPointerYccValue = value;
            }
            else
            {
                const int delta = getRelativeDeltaForMode(pointerCcMode, value);

                if (delta != 0)
                    pointerControl.panYRelative(delta);

                lastPointerYccValue = -1;
            }
        }
        else if (cc == pointerTabCc)
        {
            auto& core = processor.getCore();
            const int numTabs = core.getNumTabs();

            if (numTabs <= 0)
                continue;

            int targetTabIndex = core.getSelectedTabIndex();
            bool acceptedRelativeTabStep = false;

            if (pointerCcMode == 1)
            {
                targetTabIndex = juce::jlimit(0,
                                              numTabs - 1,
                                              (value * numTabs) / 128);
            }
            else
            {
                const int delta = getRelativeDeltaForMode(pointerCcMode, value);

                if (delta == 0)
                    continue;

                const int cooldownMs = appSettings.getPointerControlTabSwitchCooldownMs();
                const double nowMs = juce::Time::getMillisecondCounterHiRes();

                if (cooldownMs > 0
                    && lastPointerTabSwitchTimeMs > 0.0
                    && (nowMs - lastPointerTabSwitchTimeMs) < (double) cooldownMs)
                {
                    continue;
                }

                targetTabIndex = juce::jlimit(0, numTabs - 1, targetTabIndex + delta);
                acceptedRelativeTabStep = true;
            }

            if (targetTabIndex != core.getSelectedTabIndex())
            {
                if (acceptedRelativeTabStep)
                    lastPointerTabSwitchTimeMs = juce::Time::getMillisecondCounterHiRes();

                DebugLog::writeAdvanced("[PointerControl] tab select | cc="
                                        + juce::String(cc)
                                        + " | value="
                                        + juce::String(value)
                                        + " | tabIndex="
                                        + juce::String(targetTabIndex));

                selectTab(targetTabIndex);
                showTemporaryStatusMessage("Selected tab "
                                           + juce::String(targetTabIndex + 1)
                                           + " of "
                                           + juce::String(numTabs));
            }
        }
        else if (cc == pointerLeftMouseCc)
        {
            const bool shouldBeDown = (value >= 10);

            DebugLog::writeAdvanced("[PointerControl] left mouse CC | cc="
                                    + juce::String(cc)
                                    + " | value="
                                    + juce::String(value)
                                    + " | down="
                                    + juce::String(shouldBeDown ? "true" : "false"));

            pointerControl.setMouseButtonState(PointerControl::MouseButton::left, shouldBeDown);
        }
        else if (cc == pointerMiddleMouseCc)
        {
            const bool shouldBeDown = (value >= 10);

            DebugLog::writeAdvanced("[PointerControl] middle mouse CC | cc="
                                    + juce::String(cc)
                                    + " | value="
                                    + juce::String(value)
                                    + " | down="
                                    + juce::String(shouldBeDown ? "true" : "false"));

            pointerControl.setMouseButtonState(PointerControl::MouseButton::middle, shouldBeDown);
        }
        else if (cc == pointerRightMouseCc)
        {
            const bool shouldBeDown = (value >= 10);

            DebugLog::writeAdvanced("[PointerControl] right mouse CC | cc="
                                    + juce::String(cc)
                                    + " | value="
                                    + juce::String(value)
                                    + " | down="
                                    + juce::String(shouldBeDown ? "true" : "false"));

            pointerControl.setMouseButtonState(PointerControl::MouseButton::right, shouldBeDown);
        }
        else if (cc == pointerCursorUpKeyCc)
        {
            const bool shouldBeDown = (value >= 10);

            DebugLog::writeAdvanced("[PointerControl] cursor up key CC | cc="
                                    + juce::String(cc)
                                    + " | value="
                                    + juce::String(value)
                                    + " | down="
                                    + juce::String(shouldBeDown ? "true" : "false"));

            pointerControl.setKeyboardKeyState(PointerControl::KeyboardKey::cursorUp, shouldBeDown);
        }
        else if (cc == pointerCursorDownKeyCc)
        {
            const bool shouldBeDown = (value >= 10);

            DebugLog::writeAdvanced("[PointerControl] cursor down key CC | cc="
                                    + juce::String(cc)
                                    + " | value="
                                    + juce::String(value)
                                    + " | down="
                                    + juce::String(shouldBeDown ? "true" : "false"));

            pointerControl.setKeyboardKeyState(PointerControl::KeyboardKey::cursorDown, shouldBeDown);
        }
        else if (cc == pointerEnterKeyCc)
        {
            const bool shouldBeDown = (value >= 10);

            DebugLog::writeAdvanced("[PointerControl] enter key CC | cc="
                                    + juce::String(cc)
                                    + " | value="
                                    + juce::String(value)
                                    + " | down="
                                    + juce::String(shouldBeDown ? "true" : "false"));

            pointerControl.setKeyboardKeyState(PointerControl::KeyboardKey::enter, shouldBeDown);
        }
        else if (cc == pointerAdjustCc)
        {
            const int adjustMode = pointerCcMode;
            int delta = 0;

            if (adjustMode == 2)
            {
                if (value == 127)
                    delta = -1;
                else if (value == 1)
                    delta = 1;
            }
            else if (adjustMode == 3)
            {
                if (value == 63)
                    delta = -1;
                else if (value == 65)
                    delta = 1;
            }
            else if (adjustMode == 4)
            {
                if (value == 15)
                    delta = -1;
                else if (value == 17)
                    delta = 1;
            }
            else
            {
                if (lastPointerAdjustCcValue >= 0)
                {
                    delta = value - lastPointerAdjustCcValue;

                    if (delta > 64)
                        delta -= 128;
                    else if (delta < -64)
                        delta += 128;
                }

                lastPointerAdjustCcValue = value;
            }

            if (delta != 0)
            {
                int adjustMethod =
                    appSettings.getPointerControlAdjustMethod();

                auto& core = processor.getCore();
                const int tabIndex =
                    core.getSelectedTabIndex();

                if (juce::isPositiveAndBelow(
                        tabIndex,
                        core.getNumTabs()))
                {
                    const int methodOverride =
                        core.getTabPointerAdjustMethodOverride(
                            tabIndex);

                    if (methodOverride == 1)
                        adjustMethod = 1;
                    else if (methodOverride == 2)
                        adjustMethod = 2;
                }

                int sensitivity = 1;

                if (juce::isPositiveAndBelow(
                        tabIndex,
                        core.getNumTabs()))
                {
                    sensitivity =
                        core.getTabPointerAdjustSensitivity(
                            tabIndex);
                }

                const int direction =
                    delta > 0 ? 1 : -1;

                const int repeatCount =
                    std::abs(delta) * sensitivity;

                core.armPointerAutomationCapture(350);

                if (adjustMethod == 2)
                {
                    pointerControl.dragAdjust(
                        direction * repeatCount);
                }
                else
                {
                    pointerControl.wheelAdjust(
                        direction * repeatCount);
                }
            }

            if (adjustMode != 1)
                lastPointerAdjustCcValue = -1;
        }
        else if (cc == pointerToleranceCc)
        {
            int delta = 0;

            if (! pointerControlEditModeEnabled)
            {
                lastPointerToleranceCcValue = (pointerCcMode == 1 ? value : -1);
                continue;
            }

            if (pointerCcMode == 1)
            {
                if (lastPointerToleranceCcValue >= 0)
                {
                    delta = value - lastPointerToleranceCcValue;

                    if (delta > 64)
                        delta -= 128;
                    else if (delta < -64)
                        delta += 128;
                }

                lastPointerToleranceCcValue = value;
            }
            else
            {
                delta = getRelativeDeltaForMode(pointerCcMode, value);
                lastPointerToleranceCcValue = -1;
            }

            if (delta != 0)
            {
                auto& core = processor.getCore();
                const int tabIndex = core.getSelectedTabIndex();

                if (juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                {
                    float tolerance = core.getTabPointerLaneTolerance(tabIndex) + (float) delta;
                    tolerance = juce::jlimit(1.0f, 128.0f, tolerance);

                    DebugLog::writeAdvanced("[PointerControl] tolerance changed | delta="
                                            + juce::String(delta)
                                            + " | newTolerance="
                                            + juce::String(tolerance, 1));

                    pointerControl.setLaneTolerance(tolerance);
                    core.setTabPointerLaneTolerance(tabIndex, tolerance);
                    core.setStatusText("Pointer tolerance: " + juce::String(tolerance, 1));
                    showTemporaryStatusMessage("Pointer tolerance: " + juce::String(tolerance, 1));

                    if (pointerEditOverlayHost != nullptr)
                        pointerEditOverlayHost->refresh();
                }
            }
        }
        else if (cc == pointerSensitivityCc)
        {
            auto& core = processor.getCore();
            const int tabIndex = core.getSelectedTabIndex();

            if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
                continue;

            int mappedSensitivity = core.getTabPointerAdjustSensitivity(tabIndex);

            if (pointerCcMode == 1)
            {
                mappedSensitivity = juce::jlimit(1, 20, 1 + (value * 19) / 127);
            }
            else
            {
                const int delta = getRelativeDeltaForMode(pointerCcMode, value);

                if (delta == 0)
                    continue;

                mappedSensitivity = juce::jlimit(1, 20, mappedSensitivity + delta);
            }

            DebugLog::writeAdvanced("[PointerControl] sensitivity changed | ccValue="
                                    + juce::String(value)
                                    + " | mappedSensitivity="
                                    + juce::String(mappedSensitivity));

            core.setTabPointerAdjustSensitivity(tabIndex, mappedSensitivity);
            core.setStatusText("Adjust sensitivity: " + juce::String(mappedSensitivity));
            showTemporaryStatusMessage("Adjust sensitivity: " + juce::String(mappedSensitivity));
        }
    }
}

void MainView::rebuildTabButtons()
{
    const auto previousViewPosition = tabButtonsViewport.getViewPosition();

    cancelTabDrag();
    tabButtons.clear();

    auto& core = processor.getCore();
    auto& tabModel = core.getTabModel();

    DebugLog::writeAdvanced("[Tabs] rebuildTabButtons | tabCount="
                            + juce::String(tabModel.getNumTabs()));

    for (int i = 0; i < tabModel.getNumTabs(); ++i)
    {
        const auto& tab = tabModel.getTab(i);

        const bool manualBypassed =
            juce::isPositiveAndBelow(i,
                                     manualBypassStates.size())
                ? manualBypassStates[i]
                : core.isTabBypassed(i);
        const bool isSoloed = soloedTabIndices.contains(i);
        const bool isMutedBySolo =
            ! soloedTabIndices.isEmpty()
            && ! isSoloed
            && ! manualBypassed;

        auto* button = tabButtons.add(new TabButton(tab.name,
                                                   tab.type,
                                                   tab.selected,
                                                   core.tabNeedsAttention(i),
                                                   manualBypassed,
                                                   isMutedBySolo));

        button->onClick = [this, i]
        {
            selectTab(i);
        };

        button->onRightClick = [this, i, button]
        {
            showTabContextMenuAsync(i, button);
        };

        button->onToggleBypass = [this, i]
        {
            toggleTabBypass(i);
        };

        button->onClose =
            [safeThis = juce::Component::SafePointer<MainView>(this), i]
            {
                juce::MessageManager::callAsync(
                    [safeThis, i]
                    {
                        if (safeThis != nullptr)
                            safeThis->closeTab(i);
                    });
            };

        button->onDrag = [this, i](const juce::MouseEvent& event)
        {
            updateTabDrag(i, event);
        };

        button->onDragEnd = [this, i](const juce::MouseEvent& event)
        {
            finishTabDrag(i, event);
        };

        tabButtonsContainer.addAndMakeVisible(button);
    }

    addAndMakeVisible(tabButtonsViewport);
    addAndMakeVisible(scrollTabsLeftButton);
    addAndMakeVisible(scrollTabsRightButton);
    addAndMakeVisible(addTabButton);

    tabButtonsViewport.setViewPosition(previousViewPosition);

    updateTabScrollButtonState();
}

void MainView::updateTabDrag(int sourceIndex,
                             const juce::MouseEvent& event)
{
    if (! juce::isPositiveAndBelow(sourceIndex,
                                   tabButtons.size()))
    {
        cancelTabDrag();
        return;
    }

    if (draggedTabIndex != sourceIndex)
    {
        cancelTabDrag();
        draggedTabIndex = sourceIndex;
    }

    tabDragScreenPosition = event.getScreenPosition();
    updateTabDragPosition();
}

void MainView::updateTabDragPosition()
{
    if (! juce::isPositiveAndBelow(draggedTabIndex,
                                   tabButtons.size())
        || tabButtons.isEmpty())
    {
        cancelTabDrag();
        return;
    }

    const auto viewportPoint =
        tabButtonsViewport.getLocalPoint(
            nullptr,
            tabDragScreenPosition);
    const int viewportWidth = tabButtonsViewport.getWidth();

    if (viewportWidth > 0)
    {
        const int edgeZone = juce::jmin(32,
                                        juce::jmax(12,
                                                   viewportWidth / 3));
        int scrollDelta = 0;

        if (viewportPoint.x < edgeZone)
            scrollDelta = -14;
        else if (viewportPoint.x > viewportWidth - edgeZone)
            scrollDelta = 14;

        if (scrollDelta != 0)
        {
            const int maximumViewX =
                juce::jmax(0,
                           tabButtonsContainer.getWidth()
                               - viewportWidth);
            const int newViewX =
                juce::jlimit(0,
                             maximumViewX,
                             tabButtonsViewport
                                     .getViewPosition()
                                     .x
                                 + scrollDelta);

            tabButtonsViewport.setViewPosition(newViewX, 0);
            updateTabScrollButtonState();
        }
    }

    const auto containerPoint =
        tabButtonsContainer.getLocalPoint(
            nullptr,
            tabDragScreenPosition);

    int insertionSlot = tabButtons.size();

    for (int i = 0; i < tabButtons.size(); ++i)
    {
        if (containerPoint.x
            < tabButtons[i]->getBounds().getCentreX())
        {
            insertionSlot = i;
            break;
        }
    }

    int markerX = 0;

    if (insertionSlot <= 0)
    {
        markerX = tabButtons.getFirst()->getX();
    }
    else if (insertionSlot >= tabButtons.size())
    {
        markerX = tabButtons.getLast()->getRight() + 1;
    }
    else
    {
        markerX = (tabButtons[insertionSlot - 1]->getRight()
                   + tabButtons[insertionSlot]->getX())
                  / 2;
    }

    tabDragInsertionSlot = insertionSlot;
    tabButtonsContainer.showInsertionMarker(markerX);
}

void MainView::finishTabDrag(int sourceIndex,
                             const juce::MouseEvent& event)
{
    if (draggedTabIndex == sourceIndex)
    {
        tabDragScreenPosition = event.getScreenPosition();
        updateTabDragPosition();
    }

    const int insertionSlot = tabDragInsertionSlot;
    const int tabCount = tabButtons.size();

    cancelTabDrag();

    if (! juce::isPositiveAndBelow(sourceIndex, tabCount)
        || insertionSlot < 0
        || insertionSlot > tabCount)
    {
        return;
    }

    int destinationIndex = insertionSlot;

    if (destinationIndex > sourceIndex)
        --destinationIndex;

    destinationIndex = juce::jlimit(0,
                                     tabCount - 1,
                                     destinationIndex);

    if (destinationIndex == sourceIndex)
        return;

    const auto safeThis =
        juce::Component::SafePointer<MainView>(this);

    juce::MessageManager::callAsync(
        [safeThis, sourceIndex, destinationIndex]
        {
            if (safeThis != nullptr)
            {
                safeThis->moveTabAndAssociatedState(
                    sourceIndex,
                    destinationIndex,
                    true);
            }
        });
}

void MainView::cancelTabDrag()
{
    draggedTabIndex = -1;
    tabDragInsertionSlot = -1;
    tabButtonsContainer.hideInsertionMarker();
}

bool MainView::moveTabAndAssociatedState(int fromIndex,
                                         int toIndex,
                                         bool selectMovedTab)
{
    auto& core = processor.getCore();

    while (manualBypassStates.size() < core.getNumTabs())
        manualBypassStates.add(false);

    if (! core.moveTab(fromIndex, toIndex))
        return false;

    if (juce::isPositiveAndBelow(fromIndex,
                                 manualBypassStates.size())
        && juce::isPositiveAndBelow(toIndex,
                                    manualBypassStates.size()))
    {
        const bool movedBypassState =
            manualBypassStates[fromIndex];

        manualBypassStates.remove(fromIndex);
        manualBypassStates.insert(toIndex,
                                  movedBypassState);
    }

    for (int i = 0; i < soloedTabIndices.size(); ++i)
    {
        const int soloIndex = soloedTabIndices[i];

        if (soloIndex == fromIndex)
        {
            soloedTabIndices.set(i, toIndex);
        }
        else if (fromIndex < toIndex
                 && soloIndex > fromIndex
                 && soloIndex <= toIndex)
        {
            soloedTabIndices.set(i, soloIndex - 1);
        }
        else if (fromIndex > toIndex
                 && soloIndex >= toIndex
                 && soloIndex < fromIndex)
        {
            soloedTabIndices.set(i, soloIndex + 1);
        }
    }

    applyEffectiveBypassStates();

    if (selectMovedTab)
        selectTab(toIndex);
    else
        refreshFromCore();

    repaint();
    return true;
}

void MainView::handleToggleSolo(int tabIndex)
{
    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    if (soloedTabIndices.contains(tabIndex))
        soloedTabIndices.removeFirstMatchingValue(tabIndex);
    else
        soloedTabIndices.addIfNotAlreadyThere(tabIndex);

    applyEffectiveBypassStates();
    syncAllRoutingControlStates();
    toolbar.repaint();
    repaint();
}

void MainView::clearAllSolos()
{
    if (soloedTabIndices.isEmpty())
        return;

    soloedTabIndices.clear();
    applyEffectiveBypassStates();
    syncAllRoutingControlStates();
    toolbar.repaint();
    repaint();
}

void MainView::mapLastTouchedParameterToMacro()
{
    auto& core = processor.getCore();

    if (! core.hasLastTouchedParameter())
    {
        showTemporaryStatusMessage("No last touched parameter detected");
        refreshDirtyUiOnly();
        updateSaveButtonColours();
        repaint();
        return;
    }

    const int nextFreeMacro = core.getNextFreeMacroIndex();

    if (nextFreeMacro < 0)
    {
        showTemporaryStatusMessage("No free macro slots available");
        refreshDirtyUiOnly();
        repaint();
        return;
    }

    const auto description = core.getLastTouchedParameterDescription();

    if (core.assignLastTouchedToNextFreeMacro())
    {
        showTemporaryStatusMessage("Mapped " + description
                                   + " to Macro "
                                   + juce::String(nextFreeMacro + 1).paddedLeft('0', 3));
        refreshDirtyUiOnly();
        repaint();
        return;
    }

    showTemporaryStatusMessage("That parameter is already mapped for this tab");
    refreshDirtyUiOnly();
    repaint();
}

void MainView::showMacroMappingsView()
{
    dismissMidiAssignmentsPopup();
    recordingView.setVisible(false);

    if (showingMacroMappingsView)
    {
        showingMacroMappingsView = false;
        refreshFromCore();
        repaint();
        resizeParentEditorToFitHostedPlugin();
        updatePointerEditOverlay();
        return;
    }

    showingRoutingView = false;
    showingMacroMappingsView = true;
    refreshFromCore();
    repaint();

    if (auto* parentEditor = findParentComponentOfClass<PolyHostPluginEditor>())
        parentEditor->resizeToMacroMappingsView();

    updatePointerEditOverlay();
}

void MainView::toggleRecordingView()
{
    if (menuExtension == nullptr)
        return;

    if (recordingView.isVisible())
    {
        hideRecordingView();
        return;
    }

    DebugLog::write("[Recording] Recording View opened");

    dismissMidiAssignmentsPopup();
    hidePointerEditOverlay();
    showingRoutingView = false;
    showingMacroMappingsView = false;
    toolbar.repaint();
    routingView.setVisible(false);
    advancedRoutingView.setVisible(false);
    macroMappingsView.setVisible(false);
    editorHolder.setVisible(false);

    recordingView.refreshNow();
    recordingView.setVisible(true);
    recordingView.toFront(false);
    resized();
    repaint();

    if (auto* parentEditor = findParentComponentOfClass<PolyHostPluginEditor>())
        parentEditor->resizeToRecordingView();
}

void MainView::hideRecordingView()
{
    if (! recordingView.isVisible())
        return;

    DebugLog::write("[Recording] Recording View closed");

    recordingView.setVisible(false);

    if (! showingRoutingView && ! showingMacroMappingsView)
    {
        editorHolder.setVisible(true);

        if (hostedEditor == nullptr)
            refreshFromCore();
        else
            resizeParentEditorToFitHostedPlugin();
    }

    resized();
    repaint();
    updatePointerEditOverlay();
}

void MainView::syncManualBypassStatesFromCore()
{
    auto& core = processor.getCore();
    manualBypassStates.clearQuick();

    for (int i = 0; i < core.getNumTabs(); ++i)
        manualBypassStates.add(core.isTabBypassed(i));
}

void MainView::applyEffectiveBypassStates()
{
    auto& core = processor.getCore();

    while (manualBypassStates.size() < core.getNumTabs())
        manualBypassStates.add(false);

    if (soloedTabIndices.isEmpty())
    {
        for (int i = 0; i < core.getNumTabs(); ++i)
            core.setTabBypassed(i, manualBypassStates[i]);
    }
    else
    {
        for (int i = 0; i < core.getNumTabs(); ++i)
        {
            const bool isSoloed = soloedTabIndices.contains(i);

            // During solo:
            // - soloed tabs are always audible
            // - non-soloed tabs are always bypassed
            const bool effectiveBypassed = ! isSoloed;
            core.setTabBypassed(i, effectiveBypassed);
        }
    }
}

void MainView::mouseDown(const juce::MouseEvent& event)
{
    juce::ignoreUnused(event);
    grabKeyboardFocus();
}

void MainView::mouseWheelMove(const juce::MouseEvent& event,
                              const juce::MouseWheelDetails& wheel)
{
    if (tabButtonsViewport.getBounds().contains(event.position.toInt()))
    {
        auto pos = tabButtonsViewport.getViewPosition();
        const int delta = (int) std::round((wheel.deltaX != 0.0f ? wheel.deltaX : wheel.deltaY) * 80.0f);
        tabButtonsViewport.setViewPosition(juce::jmax(0, pos.getX() - delta), pos.getY());
        updateTabScrollButtonState();
        return;
    }

    juce::Component::mouseWheelMove(event, wheel);
}

void MainView::updateTabScrollButtonState()
{
    const int viewX = tabButtonsViewport.getViewPositionX();
    const int viewWidth = tabButtonsViewport.getViewWidth();
    const int contentWidth = tabButtonsContainer.getWidth();

    const bool canScrollLeft = viewX > 0;
    const bool canScrollRight = (viewX + viewWidth) < contentWidth;

    scrollTabsLeftButton.setEnabled(canScrollLeft);
    scrollTabsRightButton.setEnabled(canScrollRight);

    scrollTabsLeftButton.repaint();
    scrollTabsRightButton.repaint();
}

bool MainView::isShowingAdvancedRoutingView() const noexcept
{
    return showingRoutingView
        && processor.getCore().getRoutingMode()
               == RoutingMode::Advanced;
}

void MainView::showRoutingMode(RoutingMode mode)
{
    auto& core = processor.getCore();
    const auto previousMode = core.getRoutingMode();

    if (previousMode == mode)
        return;

    if (auto* parentEditor =
            findParentComponentOfClass<PolyHostPluginEditor>())
    {
        const int keyboardExtraHeight =
            appSettings.getMidiKeyboardVisible()
                ? MidiKeyboardPanel::preferredHeight + 8
                : 0;
        const int contentHeight =
            parentEditor->getHeight() - keyboardExtraHeight;

        if (previousMode == RoutingMode::Advanced)
        {
            appSettings.setAdvancedRoutingWindowSize(
                parentEditor->getWidth(),
                contentHeight);
            core.setAdvancedRoutingViewSize(
                parentEditor->getWidth(),
                contentHeight);
        }
        else
        {
            appSettings.setRoutingWindowSize(
                parentEditor->getWidth(),
                contentHeight);
            core.setRoutingViewSize(
                parentEditor->getWidth(),
                contentHeight);
        }
    }

    core.setRoutingMode(mode);
    rebuildAdvancedRoutingView();
    routingView.setVisible(
        showingRoutingView
        && mode == RoutingMode::Simple);
    advancedRoutingView.setVisible(
        showingRoutingView
        && mode == RoutingMode::Advanced);
    resized();
    repaint();

    if (showingRoutingView)
        if (auto* parentEditor =
                findParentComponentOfClass<PolyHostPluginEditor>())
            parentEditor->resizeToRoutingView();
}

void MainView::toggleRoutingView()
{
    DebugLog::write("[Routing] toggleRoutingView requested | current="
                    + juce::String(showingRoutingView ? "true" : "false"));

    dismissMidiAssignmentsPopup();
    recordingView.setVisible(false);
    showingRoutingView = ! showingRoutingView;

    if (showingRoutingView)
        showingMacroMappingsView = false;

    toolbar.repaint();

    DebugLog::write("[Routing] toggleRoutingView new state="
                    + juce::String(showingRoutingView ? "true" : "false"));

    refreshFromCore();
    repaint();

    if (auto* parentEditor = findParentComponentOfClass<PolyHostPluginEditor>())
    {
        if (showingRoutingView)
            parentEditor->resizeToRoutingView();
        else
        {
            resizeParentEditorToFitHostedPlugin();
        }
    }

    updatePointerEditOverlay();
}

void MainView::rebuildRoutingView()
{
    juce::Array<RoutingView::ModuleEntry> modules;
    auto& core = processor.getCore();
    auto& tabModel = core.getTabModel();

    DebugLog::writeAdvanced("[Routing] rebuildRoutingView | tabCount="
                            + juce::String(tabModel.getNumTabs()));

    for (int i = 0; i < tabModel.getNumTabs(); ++i)
    {
        const auto& tab = tabModel.getTab(i);

        RoutingView::ModuleEntry entry;
        entry.tabIndex = i;
        entry.name = tab.name;
        entry.type = tab.type;

        const bool isSoloed =
            soloedTabIndices.contains(i);

        const bool manualBypassed =
            juce::isPositiveAndBelow(
                i,
                manualBypassStates.size())
                ? manualBypassStates[i]
                : core.isTabBypassed(i);

        entry.isBypassed = manualBypassed;
        entry.isSoloed = isSoloed;
        entry.isMutedBySolo =
            ! soloedTabIndices.isEmpty()
            && ! isSoloed
            && ! manualBypassed;

        entry.outputGainDb =
            core.getTabOutputGainDb(i);

        entry.midiAssignmentCount =
            core.getTabMidiAssignmentCount(i);

        if (core.isMidiInputAssignedToTab(
                i,
                "MIDI Ch: All"))
        {
            entry.midiAssignmentsTooltip =
                "MIDI Ch: All";
        }
        else
        {
            juce::StringArray assignedChannels;

            for (int channel = 1;
                 channel <= 16;
                 ++channel)
            {
                const auto assignmentName =
                    "MIDI Ch: "
                    + juce::String(channel);

                if (core.isMidiInputAssignedToTab(
                        i,
                        assignmentName))
                {
                    assignedChannels.add(
                        juce::String(channel));
                }
            }

            if (assignedChannels.isEmpty())
            {
                entry.midiAssignmentsTooltip =
                    "MIDI Ch: None";
            }
            else
            {
                const auto lastChannel =
                    assignedChannels[
                        assignedChannels.size() - 1];

                assignedChannels.remove(
                    assignedChannels.size() - 1);

                entry.midiAssignmentsTooltip =
                    "MIDI Ch: ";

                if (! assignedChannels.isEmpty())
                {
                    entry.midiAssignmentsTooltip +=
                        assignedChannels.joinIntoString(", ")
                        + " and ";
                }

                entry.midiAssignmentsTooltip +=
                    lastChannel;
            }
        }

        entry.routingTooltip =
            core.getRoutingTooltipForTab(i);

        entry.pointerAdjustMethodOverride =
            core.getTabPointerAdjustMethodOverride(i);

        entry.needsAttention =
            core.tabNeedsAttention(i);

        entry.isMissingPlugin =
            core.tabHasMissingPluginIssue(i);

        entry.attentionMessage =
            core.getTabAttentionMessage(i);

        modules.add(entry);
    }

    routingView.setModules(modules);
}

void MainView::rebuildAdvancedRoutingView()
{
    auto& core = processor.getCore();
    const int standaloneOutputPairCount =
        processor.getStandalonePhysicalOutputPairCount();

    auto outputBusIsAvailable =
        [standaloneOutputPairCount](int outputBusIndex)
        {
            return standaloneOutputPairCount < 0
                   || outputBusIndex
                          < standaloneOutputPairCount;
        };

    if (! core.isAdvancedRoutingInitialised())
    {
        advancedRoutingView.setModel({}, {});
        return;
    }

    juce::Array<AdvancedRoutingView::NodeEntry> nodes;

    AdvancedRoutingView::NodeEntry inputNode;
    inputNode.id = PluginCore::advancedAudioInputNodeId;
    inputNode.label = "AUDIO INPUT";
    inputNode.subtitle = "Standalone / host input";
    inputNode.kind = AdvancedRoutingView::NodeKind::AudioInput;
    inputNode.producesOutput = true;
    inputNode.producesMidi = true;
    inputNode.position = core.getAdvancedRoutingNodePosition(
        inputNode.id,
        { 20, 20 });
    nodes.add(inputNode);

    int visiblePluginRow = 0;
    auto& tabModel = core.getTabModel();

    for (int tabIndex = 0;
         tabIndex < tabModel.getNumTabs();
         ++tabIndex)
    {
        const auto& tab = tabModel.getTab(tabIndex);
        if (tab.type == PluginSlotType::Empty)
            continue;

        AdvancedRoutingView::NodeEntry pluginNode;
        pluginNode.id = core.getTabRoutingId(tabIndex);
        pluginNode.label = tab.name;
        pluginNode.tabIndex = tabIndex;
        pluginNode.subtitle =
            tab.type == PluginSlotType::Synth
                ? "SYNTH"
                : "FX";
        pluginNode.kind =
            tab.type == PluginSlotType::Synth
                ? AdvancedRoutingView::NodeKind::Synth
                : AdvancedRoutingView::NodeKind::Effect;
        pluginNode.acceptsMidi = true;
        pluginNode.producesMidi = true;

        auto appendPorts = [](
            const juce::Array<PluginCore::AdvancedAudioBusInfo>& buses,
            juce::Array<AdvancedRoutingView::NodeEntry::AudioPort>& ports)
        {
            for (const auto& bus : buses)
            {
                AdvancedRoutingView::NodeEntry::AudioPort port;
                port.busIndex = bus.busIndex;
                port.name = bus.name;
                port.channelCount = bus.channelCount;
                ports.add(port);
            }
        };

        if (tab.type == PluginSlotType::FX)
        {
            appendPorts(core.getAdvancedInputBuses(tabIndex),
                        pluginNode.inputPorts);
        }

        appendPorts(core.getAdvancedOutputBuses(tabIndex),
                    pluginNode.outputPorts);

        pluginNode.acceptsInput =
            ! pluginNode.inputPorts.isEmpty();
        pluginNode.producesOutput =
            ! pluginNode.outputPorts.isEmpty();

        const bool isSoloed =
            soloedTabIndices.contains(tabIndex);
        const bool manualBypassed =
            juce::isPositiveAndBelow(
                tabIndex,
                manualBypassStates.size())
                ? manualBypassStates[tabIndex]
                : core.isTabBypassed(tabIndex);

        pluginNode.isBypassed = manualBypassed;
        pluginNode.isSoloed = isSoloed;
        pluginNode.isMutedBySolo =
            ! soloedTabIndices.isEmpty()
            && ! isSoloed
            && ! manualBypassed;
        pluginNode.outputGainDb =
            core.getTabOutputGainDb(tabIndex);

        if (core.isMidiInputAssignedToTab(
                tabIndex,
                "MIDI Ch: All"))
        {
            pluginNode.midiAssignmentsTooltip =
                "MIDI Ch: All";
        }
        else
        {
            juce::StringArray assignedChannels;

            for (int channel = 1; channel <= 16; ++channel)
            {
                const auto assignmentName =
                    "MIDI Ch: " + juce::String(channel);

                if (core.isMidiInputAssignedToTab(
                        tabIndex,
                        assignmentName))
                {
                    assignedChannels.add(juce::String(channel));
                }
            }

            if (assignedChannels.isEmpty())
            {
                pluginNode.midiAssignmentsTooltip =
                    "MIDI Ch: None";
            }
            else
            {
                const auto lastChannel =
                    assignedChannels[
                        assignedChannels.size() - 1];
                assignedChannels.remove(
                    assignedChannels.size() - 1);

                pluginNode.midiAssignmentsTooltip =
                    "MIDI Ch: ";

                if (! assignedChannels.isEmpty())
                {
                    pluginNode.midiAssignmentsTooltip +=
                        assignedChannels.joinIntoString(", ")
                        + " and ";
                }

                pluginNode.midiAssignmentsTooltip +=
                    lastChannel;
            }
        }

        pluginNode.routingTooltip =
            core.getRoutingTooltipForTab(tabIndex);
        pluginNode.pointerAdjustMethodOverride =
            core.getTabPointerAdjustMethodOverride(tabIndex);
        pluginNode.needsAttention =
            core.tabNeedsAttention(tabIndex);
        pluginNode.attentionMessage =
            core.getTabAttentionMessage(tabIndex);
        pluginNode.position = core.getAdvancedRoutingNodePosition(
            pluginNode.id,
            { 330, 50 + visiblePluginRow * 90 });
        nodes.add(pluginNode);
        ++visiblePluginRow;
    }

    AdvancedRoutingView::NodeEntry mainNode;
    mainNode.id = PluginCore::advancedMainOutputNodeId;
    mainNode.label = "MAIN";
    mainNode.subtitle = "Primary stereo output";
    mainNode.kind = AdvancedRoutingView::NodeKind::Output;
    mainNode.acceptsInput = true;
    mainNode.available = outputBusIsAvailable(0);
    mainNode.outputBusIndex = 0;
    mainNode.position = core.getAdvancedRoutingNodePosition(
        mainNode.id,
        { 905, 20 });
    nodes.add(mainNode);

    const int visibleAuxOutputCount =
        standaloneOutputPairCount < 0
            ? PluginCore::advancedAuxOutputCount
            : juce::jlimit(
                  0,
                  PluginCore::advancedAuxOutputCount,
                  standaloneOutputPairCount - 1);

    for (int auxIndex = 0;
         auxIndex < visibleAuxOutputCount;
         ++auxIndex)
    {
        AdvancedRoutingView::NodeEntry auxNode;
        auxNode.id =
            PluginCore::getAdvancedAuxOutputNodeId(auxIndex);
        auxNode.label = "AUX " + juce::String(auxIndex + 1);
        auxNode.subtitle = "Stereo output bus";
        auxNode.kind = AdvancedRoutingView::NodeKind::Output;
        auxNode.acceptsInput = true;
        auxNode.available =
            outputBusIsAvailable(auxIndex + 1);
        auxNode.outputBusIndex = auxIndex + 1;
        auxNode.position = mainNode.position;
        nodes.add(auxNode);
    }

    advancedRoutingView.setModel(
        nodes,
        core.getAdvancedRoutingConnections());
}

void MainView::syncRoutingControlState(int tabIndex)
{
    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex,
                                   core.getNumTabs()))
    {
        return;
    }

    const bool isSoloed =
        soloedTabIndices.contains(tabIndex);

    const bool manualBypassed =
        juce::isPositiveAndBelow(
            tabIndex,
            manualBypassStates.size())
            ? manualBypassStates[tabIndex]
            : core.isTabBypassed(tabIndex);

    const bool isMutedBySolo =
        ! soloedTabIndices.isEmpty()
        && ! isSoloed
        && ! manualBypassed;

    juce::String midiAssignmentsTooltip;

    if (core.isMidiInputAssignedToTab(
            tabIndex,
            "MIDI Ch: All"))
    {
        midiAssignmentsTooltip = "MIDI Ch: All";
    }
    else
    {
        juce::StringArray assignedChannels;

        for (int channel = 1; channel <= 16; ++channel)
        {
            if (core.isMidiInputAssignedToTab(
                    tabIndex,
                    "MIDI Ch: " + juce::String(channel)))
            {
                assignedChannels.add(juce::String(channel));
            }
        }

        if (assignedChannels.isEmpty())
        {
            midiAssignmentsTooltip = "MIDI Ch: None";
        }
        else
        {
            const auto lastChannel =
                assignedChannels[
                    assignedChannels.size() - 1];

            assignedChannels.remove(
                assignedChannels.size() - 1);

            midiAssignmentsTooltip = "MIDI Ch: ";

            if (! assignedChannels.isEmpty())
            {
                midiAssignmentsTooltip +=
                    assignedChannels.joinIntoString(", ")
                    + " and ";
            }

            midiAssignmentsTooltip += lastChannel;
        }
    }

    const float outputGainDb =
        core.getTabOutputGainDb(tabIndex);

    const int pointerAdjustMethodOverride =
        core.getTabPointerAdjustMethodOverride(tabIndex);

    routingView.updateModuleControlState(
        tabIndex,
        manualBypassed,
        isSoloed,
        isMutedBySolo,
        outputGainDb,
        core.getTabMidiAssignmentCount(tabIndex),
        midiAssignmentsTooltip,
        pointerAdjustMethodOverride);

    advancedRoutingView.updateNodeControlState(
        tabIndex,
        manualBypassed,
        isSoloed,
        isMutedBySolo,
        outputGainDb,
        midiAssignmentsTooltip,
        pointerAdjustMethodOverride);
}

void MainView::syncAllRoutingControlStates()
{
    const int tabCount = processor.getCore().getNumTabs();

    for (int tabIndex = 0;
         tabIndex < tabCount;
         ++tabIndex)
    {
        syncRoutingControlState(tabIndex);
    }

    updateTabButtonStates();
}

void MainView::updateTabButtonStates()
{
    auto& core = processor.getCore();
    auto& tabModel = core.getTabModel();
    const int tabCount = juce::jmin(tabButtons.size(),
                                    tabModel.getNumTabs());

    for (int tabIndex = 0;
         tabIndex < tabCount;
         ++tabIndex)
    {
        const auto& tab = tabModel.getTab(tabIndex);
        const bool manualBypassed =
            juce::isPositiveAndBelow(
                tabIndex,
                manualBypassStates.size())
                ? manualBypassStates[tabIndex]
                : core.isTabBypassed(tabIndex);
        const bool isSoloed =
            soloedTabIndices.contains(tabIndex);
        const bool isMutedBySolo =
            ! soloedTabIndices.isEmpty()
            && ! isSoloed
            && ! manualBypassed;

        tabButtons[tabIndex]->setTabState(
            tab.type,
            tab.selected,
            core.tabNeedsAttention(tabIndex),
            manualBypassed,
            isMutedBySolo);
    }
}

void MainView::toggleTabBypass(int tabIndex)
{
    auto& core = processor.getCore();

    while (manualBypassStates.size() < core.getNumTabs())
        manualBypassStates.add(false);

    if (! juce::isPositiveAndBelow(
            tabIndex,
            manualBypassStates.size()))
    {
        return;
    }

    manualBypassStates.set(
        tabIndex,
        ! manualBypassStates[tabIndex]);
    applyEffectiveBypassStates();
    syncAllRoutingControlStates();
    repaint();
}

void MainView::selectTab(int tabIndex)
{
    DebugLog::write("[Tabs] selectTab | tabIndex=" + juce::String(tabIndex));

    dismissMidiAssignmentsPopup();
    hidePointerEditOverlay();
    recordingView.setVisible(false);

    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    if (showingRoutingView)
        showingRoutingView = false;

    if (showingMacroMappingsView)
        showingMacroMappingsView = false;

    core.setSelectedTabIndex(tabIndex);
    core.getTabModel().selectTab(tabIndex);

    refreshFromCore();

    if (auto* detachedWindow =
            findDetachedPluginWindow(
                core.getMainPluginInstance()))
    {
        detachedWindow->bringToFront();
    }

    showTemporaryStatusMessage("Adjust sensitivity: "
                               + juce::String(core.getTabPointerAdjustSensitivity(tabIndex)));

    repaint();
    updatePointerEditOverlay();
}

void MainView::showTabContextMenuAsync(int tabIndex, juce::Component* anchor)
{
    DebugLog::write("[Tabs] showTabContextMenuAsync | tabIndex=" + juce::String(tabIndex));

    auto& core = processor.getCore();
    const bool canCloseTab = core.getNumTabs() > 1;
    const bool canReloadPlugin = juce::isPositiveAndBelow(tabIndex, core.getNumTabs())
                              && ! core.tabNeedsAttention(tabIndex)
                              && core.getTabModel().getTab(tabIndex).type != PluginSlotType::Empty;
    auto* instance =
        core.getPluginInstanceForTab(tabIndex);
    const bool editorIsDetached =
        isPluginEditorDetached(instance);
    const bool canDetachEditor =
        canReloadPlugin
        && instance != nullptr
        && (editorIsDetached || instance->hasEditor());

    juce::PopupMenu menu;
    menu.addItem(commandTabContextNewTab, "New Tab");
    menu.addItem(commandTabContextReplacePlugin, "Replace Plugin...");
    menu.addItem(commandTabContextReloadPlugin, "Reload Plugin", canReloadPlugin);
    menu.addItem(commandTabContextDetachPlugin,
                 editorIsDetached
                     ? "Return Plugin to PHI"
                     : "Open Plugin in New Window",
                 canDetachEditor);
    menu.addSeparator();
    menu.addItem(commandTabContextClearTab, "Clear Tab");
    menu.addItem(commandTabContextCloseTab, "Close Tab", canCloseTab);

    juce::PopupMenu::Options opts;
    if (anchor != nullptr)
        opts = opts.withTargetComponent(anchor);

    menu.showMenuAsync(opts, [safe = juce::Component::SafePointer<MainView>(this), tabIndex](int result)
    {
        if (safe == nullptr || result == 0)
            return;

        safe->handleTabContextCommand(result, tabIndex);
    });
}

void MainView::handleTabContextCommand(int commandId, int tabIndex)
{
    DebugLog::write("[Tabs] handleTabContextCommand | commandId="
                    + juce::String(commandId)
                    + " | tabIndex="
                    + juce::String(tabIndex));

    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    core.setSelectedTabIndex(tabIndex);
    core.getTabModel().selectTab(tabIndex);

    switch (commandId)
    {
        case commandTabContextNewTab:
            newTab();
            return;

        case commandTabContextReplacePlugin:
            refreshFromCore();
            repaint();
            replacePlugin();
            return;

        case commandTabContextReloadPlugin:
        {
            clearHostedEditor();

            if (! core.reloadTabPlugin(tabIndex))
            {
                DebugLog::write("[Plugin] context reload failed | tabIndex=" + juce::String(tabIndex));
                core.setStatusText("Plugin reload failed");
            }
            else
            {
                DebugLog::write("[Plugin] context reload succeeded | tabIndex=" + juce::String(tabIndex));
            }

            core.getTabModel().selectTab(core.getSelectedTabIndex());
            refreshFromCore();
            repaint();
            return;
        }

        case commandTabContextDetachPlugin:
            if (isPluginEditorDetached(
                    core.getPluginInstanceForTab(tabIndex)))
            {
                returnDetachedPluginEditor(tabIndex);
            }
            else
            {
                detachPluginEditor(tabIndex);
            }
            return;

        case commandTabContextClearTab:
            DebugLog::write("[Tabs] context clear tab | tabIndex=" + juce::String(tabIndex));
            clearHostedEditor();
            core.clearTab(tabIndex);
            soloedTabIndices.removeFirstMatchingValue(tabIndex);

            if (juce::isPositiveAndBelow(tabIndex, manualBypassStates.size()))
                manualBypassStates.set(tabIndex, false);

            applyEffectiveBypassStates();
            core.getTabModel().selectTab(core.getSelectedTabIndex());
            refreshFromCore();
            repaint();
            return;

        case commandTabContextCloseTab:
            DebugLog::write("[Tabs] context close tab | tabIndex=" + juce::String(tabIndex));

            if (core.getNumTabs() <= 1)
                return;

            closeTab(tabIndex);
            return;

        default:
            return;
    }
}

void MainView::clearTab(int tabIndex)
{
    DebugLog::write("[Tabs] clearTab | tabIndex=" + juce::String(tabIndex));

    dismissMidiAssignmentsPopup();
    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    core.clearTab(tabIndex);
    soloedTabIndices.removeFirstMatchingValue(tabIndex);

    if (juce::isPositiveAndBelow(tabIndex, manualBypassStates.size()))
        manualBypassStates.set(tabIndex, false);

    applyEffectiveBypassStates();

    if (tabIndex == core.getSelectedTabIndex())
        clearHostedEditor();

    refreshFromCore();
    repaint();
}

void MainView::closeTab(int tabIndex)
{
    DebugLog::write("[Tabs] closeTab | tabIndex=" + juce::String(tabIndex));

    dismissMidiAssignmentsPopup();
    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    closeDetachedPluginWindowForInstance(
        core.getPluginInstanceForTab(tabIndex),
        false,
        false);

    const bool closingSelectedTab = tabIndex == core.getSelectedTabIndex();

    const bool deletedManualBypass =
        juce::isPositiveAndBelow(
            tabIndex,
            manualBypassStates.size())
            ? manualBypassStates[tabIndex]
            : core.isTabBypassed(tabIndex);
    const bool deletedWasSoloed =
        soloedTabIndices.contains(tabIndex);
    const bool deletedWasOnlyTab = core.getNumTabs() == 1;

    // The previous Undo item is no longer visible to the audio thread, so it
    // can be released before taking the callback lock.  The current tab is
    // then removed at an audio-block boundary without suspending PHI.
    core.discardClosedTabUndoState();

    bool tabClosed = false;

    {
        const juce::ScopedLock callbackLock(
            processor.getCallbackLock());
        tabClosed = core.closeTab(tabIndex);
    }

    if (tabClosed)
    {
        deletedTabUndoIndex = tabIndex;
        deletedTabUndoManualBypass = deletedManualBypass;
        deletedTabUndoWasSoloed = deletedWasSoloed;
        deletedTabUndoUsedEmptyReplacement = deletedWasOnlyTab;

        juce::Array<int> updatedSoloIndices;

        for (int i = 0; i < soloedTabIndices.size(); ++i)
        {
            const int soloIndex = soloedTabIndices.getReference(i);

            if (soloIndex == tabIndex)
                continue;

            if (soloIndex > tabIndex)
                updatedSoloIndices.add(soloIndex - 1);
            else
                updatedSoloIndices.add(soloIndex);
        }

        soloedTabIndices = updatedSoloIndices;

        if (juce::isPositiveAndBelow(tabIndex, manualBypassStates.size()))
            manualBypassStates.remove(tabIndex);

        applyEffectiveBypassStates();
        core.getTabModel().selectTab(core.getSelectedTabIndex());
        if (closingSelectedTab)
            clearHostedEditor();
        refreshFromCore(! closingSelectedTab);
        repaint();
    }
}

void MainView::undoLastDeletedTab()
{
    auto& core = processor.getCore();

    if (! core.hasClosedTabUndoState())
        return;

    const bool emptyReplacementWillBeRemoved =
        deletedTabUndoUsedEmptyReplacement
        && core.getNumTabs() == 1
        && core.getTabModel().getTab(0).type
               == PluginSlotType::Empty
        && core.getTabModel().getTab(0).name == "Empty"
        && ! core.tabNeedsAttention(0);

    dismissMidiAssignmentsPopup();

    clearHostedEditor();

    bool tabRestored = false;

    {
        const juce::ScopedLock callbackLock(
            processor.getCallbackLock());
        tabRestored = core.undoLastClosedTab();
    }

    if (! tabRestored)
        return;

    const int restoredIndex = juce::jlimit(
        0,
        juce::jmax(0, core.getNumTabs() - 1),
        deletedTabUndoIndex);

    for (auto& soloIndex : soloedTabIndices)
        if (soloIndex >= restoredIndex)
            ++soloIndex;

    if (deletedTabUndoWasSoloed)
        soloedTabIndices.addIfNotAlreadyThere(restoredIndex);

    if (emptyReplacementWillBeRemoved
        && manualBypassStates.size() == 1)
    {
        manualBypassStates.remove(0);
    }

    manualBypassStates.insert(
        juce::jlimit(0,
                     manualBypassStates.size(),
                     restoredIndex),
        deletedTabUndoManualBypass);

    deletedTabUndoIndex = -1;
    deletedTabUndoManualBypass = false;
    deletedTabUndoWasSoloed = false;
    deletedTabUndoUsedEmptyReplacement = false;

    applyEffectiveBypassStates();
    core.getTabModel().selectTab(core.getSelectedTabIndex());
    showTemporaryStatusMessage("Restored deleted tab");
    refreshFromCore();
    repaint();
}

void MainView::newTab()
{
    DebugLog::write("[Tabs] newTab requested");

    auto& core = processor.getCore();
    core.addTab();
    core.getTabModel().selectTab(core.getSelectedTabIndex());

    manualBypassStates.add(false);
    applyEffectiveBypassStates();
    refreshFromCore();
    repaint();
}

void MainView::closeCurrentTab()
{
    DebugLog::write("[Tabs] closeCurrentTab requested");

    auto& core = processor.getCore();
    closeTab(core.getSelectedTabIndex());
}

std::unique_ptr<juce::PluginDescription> MainView::choosePluginDescriptionForFile(const juce::File& file)
{
    auto& core = processor.getCore();

    juce::OwnedArray<juce::PluginDescription> descriptions;
    juce::String errorMessage;

    if (! core.scanPluginDescriptionsForFile(file.getFullPathName(), descriptions, errorMessage))
    {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "Plugin Load Failed",
            errorMessage.isNotEmpty() ? errorMessage : "No plugin type found in file.",
            "OK",
            getWindowCenterTarget());

        return {};
    }

    if (descriptions.size() == 1)
        return std::make_unique<juce::PluginDescription>(*descriptions[0]);

    juce::AlertWindow pluginChooser("Select Shell Plugin",
                                    "This plugin file contains multiple plugins.\n\nChoose which one to load:",
                                    juce::AlertWindow::QuestionIcon);

    juce::StringArray emptyItems;
    pluginChooser.addComboBox("pluginChoice", emptyItems, "Plugin:");

    auto* combo = pluginChooser.getComboBoxComponent("pluginChoice");

    if (combo == nullptr)
        return std::make_unique<juce::PluginDescription>(*descriptions[0]);

    for (int i = 0; i < descriptions.size(); ++i)
    {
        const auto& description = *descriptions[i];

        juce::String displayName = description.name.trim();

        if (displayName.isEmpty())
            displayName = description.descriptiveName.trim();

        if (displayName.isEmpty())
            displayName = "Plugin " + juce::String(i + 1);

        if (description.manufacturerName.trim().isNotEmpty()
            && ! displayName.startsWithIgnoreCase(description.manufacturerName.trim()))
        {
            displayName = description.manufacturerName.trim() + " - " + displayName;
        }

        displayName += description.isInstrument ? " [Synth]" : " [FX]";

        if (description.pluginFormatName.trim().isNotEmpty())
            displayName += " [" + description.pluginFormatName.trim() + "]";

        combo->addItem(displayName, i + 1);
    }

    combo->setSelectedId(1, juce::dontSendNotification);

    pluginChooser.addButton("Load", 1, juce::KeyPress(juce::KeyPress::returnKey));
    pluginChooser.addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    pluginChooser.centreAroundComponent(getWindowCenterTarget(), 400, 300);

    if (pluginChooser.runModalLoop() != 1)
        return {};

    const int selectedIndex = combo->getSelectedId() - 1;

    if (! juce::isPositiveAndBelow(selectedIndex, descriptions.size()))
        return {};

    return std::make_unique<juce::PluginDescription>(*descriptions[selectedIndex]);
}

bool MainView::loadPluginFileIntoSelectedTabWithShellChoice(const juce::File& file)
{
    DebugLog::write("[PluginLoadDiagnostic] 70 UI load begin | path="
                    + file.getFullPathName());

    auto description = choosePluginDescriptionForFile(file);

    if (description == nullptr)
    {
        DebugLog::write("[PluginLoadDiagnostic] 71 UI load stopped | no description selected");
        return false;
    }

    DebugLog::write("[PluginLoadDiagnostic] 72 description selected | name="
                    + description->name
                    + " | format="
                    + description->pluginFormatName);

    DebugLog::write("[PluginLoadDiagnostic] 73 hosted editor clear begin");
    clearHostedEditor();
    DebugLog::write("[PluginLoadDiagnostic] 74 hosted editor clear returned");

    DebugLog::write("[PluginLoadDiagnostic] 75 core load call begin");
    const bool loaded =
        processor.getCore().loadMainSlotPluginFromDescription(*description);
    DebugLog::write("[PluginLoadDiagnostic] 76 core load call returned | success="
                    + juce::String(loaded ? "true" : "false"));
    return loaded;
}

void MainView::loadPluginIntoMainSlot()
{
    DebugLog::write("[Plugin] loadPluginIntoMainSlot opened chooser");

    juce::String fileFilter = "*.vst3";

   #if JUCE_PLUGINHOST_VST
    fileFilter += ";*.dll";
   #endif

    juce::FileChooser chooser("Select a plugin to associate with the current tab",
                              {},
                              fileFilter,
                              true,
                              false,
                              getWindowCenterTarget());

    if (chooser.browseForFileToOpen())
    {
        auto chosenFile = chooser.getResult();
        auto& core = processor.getCore();

        const bool ok = loadPluginFileIntoSelectedTabWithShellChoice(chosenFile);

        if (ok)
        {
            core.refreshTabModel();
            core.getTabModel().selectTab(core.getSelectedTabIndex());
        }
        else
        {
            core.markDirty();
        }

        refreshFromCore();
        repaint();
    }
}

void MainView::replacePlugin()
{
    DebugLog::write("[Plugin] replacePlugin requested");
    loadPluginIntoMainSlot();
}

void MainView::newPlugin()
{
    DebugLog::write("[Plugin] newPlugin requested");

    auto& core = processor.getCore();

    core.addTab();
    core.getTabModel().selectTab(core.getSelectedTabIndex());

    manualBypassStates.add(false);
    applyEffectiveBypassStates();
    refreshFromCore();
    repaint();

    loadPluginIntoMainSlot();
}

void MainView::openPresetsFolder()
{
    DebugLog::write("[Preset] openPresetsFolder requested");
    AppSettings::getPresetsDirectory().startAsProcess();
}

void MainView::backupPresetsToZip()
{
    auto presetsDir = AppSettings::getPresetsDirectory();

    if (! presetsDir.isDirectory())
    {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                               "Presets Backup",
                                               "The Presets folder could not be found.",
                                               "OK",
                                               getWindowCenterTarget());
        return;
    }

    auto presetFiles = presetsDir.findChildFiles(juce::File::findFiles,
                                                 true,
                                                 "*.xml");

    if (presetFiles.isEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon,
                                               "Presets Backup",
                                               "No preset XML files were found in:\n\n"
                                                   + presetsDir.getFullPathName(),
                                               "OK",
                                               getWindowCenterTarget());
        return;
    }

    const auto timestamp = juce::Time::getCurrentTime().formatted("%Y-%m-%d %H-%M-%S");
    auto zipFile = presetsDir.getChildFile("PolyHost Presets Backup " + timestamp + ".zip");

    juce::ZipFile::Builder builder;

    for (const auto& presetFile : presetFiles)
    {
        auto storedPath = presetFile.getRelativePathFrom(presetsDir)
            .replaceCharacter('\\', '/');

        if (storedPath.isEmpty() || juce::File::isAbsolutePath(storedPath))
            storedPath = presetFile.getFileName();

        builder.addFile(presetFile, 9, storedPath);
    }

    juce::TemporaryFile tempFile(zipFile);

    {
        auto output = tempFile.getFile().createOutputStream();

        if (output == nullptr || ! output->openedOk())
        {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                   "Presets Backup Failed",
                                                   "Could not create the backup file:\n\n"
                                                       + zipFile.getFullPathName(),
                                                   "OK",
                                                   getWindowCenterTarget());
            return;
        }

        if (! builder.writeToStream(*output, nullptr))
        {
            juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                                   "Presets Backup Failed",
                                                   "The ZIP file could not be written.",
                                                   "OK",
                                                   getWindowCenterTarget());
            return;
        }

        output->flush();
    }

    if (! tempFile.overwriteTargetFileWithTemporary())
    {
        juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::WarningIcon,
                                               "Presets Backup Failed",
                                               "The completed backup could not replace the selected file:\n\n"
                                                   + zipFile.getFullPathName(),
                                               "OK",
                                               getWindowCenterTarget());
        return;
    }

    showTemporaryStatusMessage("Presets backup saved");

    juce::AlertWindow::showMessageBoxAsync(juce::AlertWindow::InfoIcon,
                                           "Presets Backup Complete",
                                           "Backed up " + juce::String(presetFiles.size())
                                               + " preset file"
                                               + juce::String(presetFiles.size() == 1 ? "" : "s")
                                               + " to:\n\n"
                                               + zipFile.getFullPathName(),
                                           "OK",
                                           getWindowCenterTarget());
}


void MainView::deleteCurrentPreset()
{
    auto currentFile = presetController.getCurrentFile();

    if (! currentFile.existsAsFile())
        return;

    DebugLog::write("[Preset] deleteCurrentPreset requested | file=" + currentFile.getFullPathName());

    juce::AlertWindow alert("Delete Current Preset",
                            "Delete preset file?\n\n" + currentFile.getFullPathName(),
                            juce::AlertWindow::WarningIcon);

    alert.addButton("Delete", 1, juce::KeyPress(juce::KeyPress::returnKey));
    alert.addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    alert.centreAroundComponent(getWindowCenterTarget(), 460, 220);

    if (alert.runModalLoop() != 1)
        return;

    if (currentFile.deleteFile())
    {
        DebugLog::write("[Preset] deleteCurrentPreset success");

        ScopedPresetProcessingSuspension presetProcessingSuspension(
            processor,
            "Delete Preset");

        clearHostedEditor();

        presetController.forgetFile(currentFile);
        appSettings.removeMissingRecentPresetPaths();

        auto& core = processor.getCore();
        core.resetForNewPreset();
        pendingMissingPluginPrompt = false;
        pendingMissingPluginPromptDelayTicks = 0;
        core.setStatusText("Preset deleted");

        resizeParentEditorToFitHostedPlugin();

        refreshFromCore();
        repaint();
    }
    else
    {
        DebugLog::write("[Preset] deleteCurrentPreset failed");

        processor.getCore().setStatusText("Preset delete failed");
        refreshDirtyUiOnly();
    }
}

void MainView::savePreset()
{
    DebugLog::write("[Preset] savePreset requested");

    if (presetController.hasCurrentFile())
    {
        saveSessionToFile(presetController.getCurrentFile());
        refreshDirtyUiOnly();
        return;
    }

    savePresetAs();
}

void MainView::savePresetAs()
{
    DebugLog::write("[Preset] savePresetAs requested");

    auto initialDirectory = presetFileHelper.getDefaultPresetDirectory();
    auto suggestedName = presetFileHelper.getSuggestedSaveName();

    juce::File initialFile = suggestedName.isNotEmpty()
        ? initialDirectory.getChildFile(suggestedName).withFileExtension(".xml")
        : initialDirectory.getChildFile("Untitled").withFileExtension(".xml");

    juce::FileChooser chooser("Save PolyHost preset",
                              initialFile,
                              "*.xml",
                              true,
                              false,
                              getWindowCenterTarget());

    if (chooser.browseForFileToSave(true))
    {
        auto file = presetFileHelper.withXmlExtension(chooser.getResult());
        const bool saved = saveSessionToFile(file);

        DebugLog::write("[Preset] savePresetAs completed | success="
                        + juce::String(saved ? "true" : "false")
                        + " | hosted editor preserved");
    }
}

void MainView::updateSaveButtonColours()
{
    const auto colour = processor.getCore().isDirty()
                            ? juce::Colour(0xFF3A7BD5)
                            : ButtonStyling::defaultBackground();

    if (savePresetToolbarButton != nullptr)
        savePresetToolbarButton->setBackgroundColour(colour);

    if (savePresetAsToolbarButton != nullptr)
        savePresetAsToolbarButton->setBackgroundColour(colour);

    toolbar.repaint();
}

void MainView::loadPresetFromFile()
{
    DebugLog::write("[Preset] loadPresetFromFile chooser opened");

    juce::FileChooser chooser("Load PolyHost preset",
                              presetFileHelper.getDefaultPresetDirectory(),
                              "*.xml",
                              true,
                              false,
                              getWindowCenterTarget());

    if (chooser.browseForFileToOpen())
        loadSessionFromFile(chooser.getResult());
}

void MainView::loadRecentPreset(int menuItemID)
{
    DebugLog::write("[Preset] loadRecentPreset | menuItemID=" + juce::String(menuItemID));

    if (! promptToSaveIfNeeded())
        return;

    auto file = recentPresetMenuHelper.getRecentPresetFileForItemId(menuItemID,
                                                                    commandRecentPresetBase);

    if (file.existsAsFile())
    {
        DebugLog::write("[Preset] loadRecentPreset | file=" + file.getFullPathName());
        loadSessionFromFile(file);
    }
}

juce::PopupMenu MainView::buildDynamicPresetMenu()
{
    dynamicPresetMenuFiles.clear();

    juce::PopupMenu menu;
    menu.addItem(commandNewPreset, "New Preset");
    menu.addSeparator();

    auto presetsDirectory = AppSettings::getPresetsDirectory();

    DebugLog::writeAdvanced("[PresetMenu] rebuild begin | root="
                            + presetsDirectory.getFullPathName());

    if (! presetsDirectory.isDirectory())
    {
        menu.addItem(commandDynamicPresetBase,
                     "(Presets Folder Not Found)",
                     false,
                     false);
        DebugLog::write("[PresetMenu] rebuild stopped | presets folder not found");
        return menu;
    }

    juce::StringArray visitedDirectories;
    const bool addedAnyPresets =
        populateDynamicPresetMenu(menu,
                                  presetsDirectory,
                                  visitedDirectories,
                                  0);

    if (! addedAnyPresets)
    {
        menu.addItem(commandDynamicPresetBase,
                     "(No Presets Found)",
                     false,
                     false);
    }

    DebugLog::writeAdvanced("[PresetMenu] rebuild complete | presets="
                            + juce::String(dynamicPresetMenuFiles.size()));
    return menu;
}

bool MainView::populateDynamicPresetMenu(juce::PopupMenu& menu,
                                         const juce::File& directory,
                                         juce::StringArray& visitedDirectories,
                                         int depth)
{
    constexpr int maximumFolderDepth = 32;

    if (depth > maximumFolderDepth || ! directory.isDirectory())
        return false;

    const auto directoryPath = directory.getFullPathName();

    if (visitedDirectories.contains(directoryPath, true))
        return false;

    visitedDirectories.add(directoryPath);

    auto childDirectories =
        directory.findChildFiles(juce::File::findDirectories, false);

    std::sort(childDirectories.begin(),
              childDirectories.end(),
              [](const juce::File& first, const juce::File& second)
              {
                  return first.getFileName().compareIgnoreCase(second.getFileName()) < 0;
              });

    bool addedAnyPresets = false;

    for (const auto& childDirectory : childDirectories)
    {
        juce::PopupMenu subMenu;

        if (populateDynamicPresetMenu(subMenu,
                                      childDirectory,
                                      visitedDirectories,
                                      depth + 1))
        {
            menu.addSubMenu(childDirectory.getFileName(), subMenu);
            addedAnyPresets = true;
        }
    }

    auto presetFiles =
        directory.findChildFiles(juce::File::findFiles, false, "*.xml");

    std::sort(presetFiles.begin(),
              presetFiles.end(),
              [](const juce::File& first, const juce::File& second)
              {
                  return first.getFileName().compareIgnoreCase(second.getFileName()) < 0;
              });

    for (const auto& presetFile : presetFiles)
    {
        const int menuItemID =
            commandDynamicPresetBase + dynamicPresetMenuFiles.size();

        dynamicPresetMenuFiles.add(presetFile);
        menu.addItem(menuItemID,
                     presetFile.getFileNameWithoutExtension(),
                     true,
                     presetController.isCurrentFile(presetFile));
        addedAnyPresets = true;
    }

    return addedAnyPresets;
}

void MainView::loadDynamicPreset(int menuItemID)
{
    const int presetIndex = menuItemID - commandDynamicPresetBase;

    if (! juce::isPositiveAndBelow(presetIndex, dynamicPresetMenuFiles.size()))
        return;

    const auto presetFile = dynamicPresetMenuFiles.getReference(presetIndex);

    if (! presetFile.existsAsFile())
    {
        DebugLog::write("[PresetMenu] selected preset no longer exists | file="
                        + presetFile.getFullPathName());

        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "Preset Not Found",
            "This preset file no longer exists:\n\n"
                + presetFile.getFullPathName(),
            "OK",
            getWindowCenterTarget());
        return;
    }

    DebugLog::write("[PresetMenu] preset selected | file="
                    + presetFile.getFullPathName());

    if (promptToSaveIfNeeded())
        loadSessionFromFile(presetFile);
}

void MainView::refreshPointerMapSelector()
{
    rebuildPointerMapDropdown();
}

bool MainView::saveSessionToFile(const juce::File& file)
{
    DebugLog::write("[Preset] saveSessionToFile | file=" + file.getFullPathName());

    auto& core = processor.getCore();

    if (showingRoutingView)
    {
        if (auto* parentEditor = findParentComponentOfClass<PolyHostPluginEditor>())
        {
            const int keyboardExtraHeight =
                appSettings.getMidiKeyboardVisible()
                    ? MidiKeyboardPanel::preferredHeight + 8
                    : 0;
            if (core.getRoutingMode() == RoutingMode::Advanced)
            {
                core.setAdvancedRoutingViewSize(
                    parentEditor->getWidth(),
                    parentEditor->getHeight()
                        - keyboardExtraHeight);
            }
            else
            {
                core.setRoutingViewSize(
                    parentEditor->getWidth(),
                    parentEditor->getHeight()
                        - keyboardExtraHeight);
            }
        }
    }

    // Saving is a read-only snapshot. Suspending the complete PHI processor
    // here created an audible gap in otherwise uninterrupted playback.
    SessionData sessionData = core.buildSessionData();

    sessionData.name = file.getFileNameWithoutExtension();

    if (menuExtension != nullptr)
    {
        sessionData.hostTempoBpm =
            menuExtension->getCurrentHostTempoBpm();
    }

    if (SessionManager::saveSessionToFile(sessionData, file))
    {
        DebugLog::write("[Preset] saveSessionToFile success");

        presetController.handleSuccessfulSave(file);
        core.setStatusText("Preset saved");
        core.markClean();
        core.suppressDirtyMarkingFor(2500);
        lastKnownDirtyState = core.isDirty();
        refreshDirtyUiOnly();
        return true;
    }

    DebugLog::write("[Preset] saveSessionToFile failed");

    core.setStatusText("Preset save failed");
    refreshDirtyUiOnly();
    return false;
}

bool MainView::loadSessionFromFile(const juce::File& file)
{
    DebugLog::write("[Preset] loadSessionFromFile | file=" + file.getFullPathName());

    SessionData sessionData;
    juce::StringArray warnings;

    if (! SessionManager::loadSessionFromFile(file, sessionData, warnings))
    {
        DebugLog::write("[Preset] loadSessionFromFile failed during parse/load");

        buildAndStorePresetLoadReport(file,
                                      sessionData,
                                      warnings,
                                      false,
                                      "The preset file could not be read or was not a valid PolyHost preset.");

        processor.getCore().setStatusText("Preset load failed");
        refreshDirtyUiOnly();

        juce::Component::SafePointer<MainView> safeThis(this);
        juce::MessageManager::callAsync([safeThis]
        {
            if (safeThis != nullptr)
                safeThis->showPresetLoadReportDialog(false);
        });

        return false;
    }

    const bool keepRecordingViewVisible = recordingView.isVisible();

    dismissMidiAssignmentsPopup();
    showingRoutingView = false;
    showingMacroMappingsView = false;
    toolbar.repaint();
    soloedTabIndices.clear();
    manualBypassStates.clear();

    emptyLoadPluginButton.setVisible(false);
    contentPlaceholder.setText("Loading Preset...\n\nPlease wait...", juce::dontSendNotification);
    contentPlaceholder.setVisible(! keepRecordingViewVisible);
    editorHolder.setVisible(! keepRecordingViewVisible);
    routingView.setVisible(false);
    advancedRoutingView.setVisible(false);
    macroMappingsView.setVisible(false);

    if (keepRecordingViewVisible)
        recordingView.toFront(false);

    resized();
    repaint();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(10);

    juce::StringArray restoreWarnings;
    bool restoreSucceeded = false;
    bool shouldShowLoadReport = false;

    {
        ScopedPresetProcessingSuspension presetProcessingSuspension(
            processor,
            "Load Preset");

        clearHostedEditor();

        restoreSucceeded = processor.getCore().restoreSessionData(sessionData, restoreWarnings);
        warnings.addArray(restoreWarnings);

        if (restoreSucceeded)
        {
            if (menuExtension != nullptr)
                menuExtension->setCurrentHostTempoBpm(sessionData.hostTempoBpm);

            buildAndStorePresetLoadReport(file, sessionData, warnings, true, {});

            if (warnings.size() > 0)
                DebugLog::write("[Preset] loadSessionFromFile success with warnings | count=" + juce::String(warnings.size()));
            else
                DebugLog::write("[Preset] loadSessionFromFile success");

            presetController.rememberLoadedFile(file);

            if (warnings.size() > 0)
                processor.getCore().setStatusText("Preset loaded with warnings");
            else
                processor.getCore().setStatusText("Preset loaded");

            lastKnownDirtyState = processor.getCore().isDirty();
            shouldShowLoadReport = processor.getCore().lastPresetLoadReportHadIssues();
        }
        else
        {
            DebugLog::write("[Preset] loadSessionFromFile failed during restoreSessionData");

            buildAndStorePresetLoadReport(file,
                                          sessionData,
                                          warnings,
                                          false,
                                          "The preset was parsed, but the session could not be restored.");

            processor.getCore().setStatusText("Preset load failed");
            shouldShowLoadReport = true;
        }
    }

    DebugLog::write("[Preset] deferred preset UI refresh queued | success="
                    + juce::String(restoreSucceeded ? "true" : "false"));
    juce::Component::SafePointer<MainView> safeThis(this);
    juce::MessageManager::callAsync([safeThis, restoreSucceeded, shouldShowLoadReport]
    {
        if (safeThis == nullptr)
            return;

        DebugLog::write("[Preset] deferred preset UI refresh begin | success="
                        + juce::String(restoreSucceeded ? "true" : "false"));

        safeThis->refreshFromCore();
        safeThis->repaint();

        if (restoreSucceeded)
        {
            safeThis->syncManualBypassStatesFromCore();
            safeThis->pendingMissingPluginPrompt = false;
            safeThis->pendingMissingPluginPromptDelayTicks = 0;
        }

        DebugLog::write("[Preset] deferred preset UI refresh complete | success="
                        + juce::String(restoreSucceeded ? "true" : "false"));

        if (shouldShowLoadReport)
            safeThis->showPresetLoadReportDialog(false);
    });

    return restoreSucceeded;
}

void MainView::refreshDirtyUiOnly()
{
    auto& core = processor.getCore();

    DebugLog::writeAdvanced("[MainView] refreshDirtyUiOnly | sessionName="
                            + core.getSessionName()
                            + " | dirty="
                            + juce::String(core.isDirty() ? "true" : "false"));

    rebuildPresetDropdown();

    juce::String displayName = core.getSessionName();

    if (core.isDirty())
        displayName += " *";

    presetDropdown.setSelectedId(0, juce::dontSendNotification);
    presetDropdown.setText(displayName, juce::dontSendNotification);

    updateSaveButtonColours();
    repaint();
}

void MainView::resizeParentEditorToFitHostedPlugin()
{
    auto* parentEditor = findParentComponentOfClass<PolyHostPluginEditor>();

    if (parentEditor == nullptr)
        return;

    constexpr int sharedMenuBarHeight = 24;

    const int extraMenuBarHeight =
        menuExtension != nullptr
            ? juce::jmax(0,
                         menuExtension->getMenuBarHeight()
                             - sharedMenuBarHeight)
            : 0;

    const int keyboardExtraHeight =
        appSettings.getMidiKeyboardVisible()
            ? MidiKeyboardPanel::preferredHeight + 8
            : 0;

    if (hostedEditor == nullptr)
    {
        DebugLog::writeAdvanced(
            "[HostedEditor] resizeParentEditorToFitHostedPlugin | "
            "no hosted editor, using default 800x"
            + juce::String(500
                           + extraMenuBarHeight
                           + keyboardExtraHeight));

        parentEditor->setSize(
            800,
            500 + extraMenuBarHeight + keyboardExtraHeight);

        return;
    }

    int editorWidth = hostedEditor->getWidth();
    int editorHeight = hostedEditor->getHeight();

    if (editorWidth <= 0)
        editorWidth = 800;

    if (editorHeight <= 0)
        editorHeight = 500;

    DebugLog::writeAdvanced(
        "[HostedEditor] resizeParentEditorToFitHostedPlugin | size="
        + juce::String(editorWidth)
        + "x"
        + juce::String(editorHeight
                       + extraMenuBarHeight
                       + keyboardExtraHeight));

    parentEditor->resizeToFitContent(
        editorWidth,
        editorHeight
            + extraMenuBarHeight
            + keyboardExtraHeight);
}

void MainView::monitorHostedEditorSizeChanges()
{
    if (hostedEditor == nullptr || ! hostedEditor->isShowing())
    {
        lastObservedHostedEditorWidth = 0;
        lastObservedHostedEditorHeight = 0;
        lastHostedEditorAutoResizeMs = 0;
        return;
    }

    if (! isShowing()
        || showingRoutingView
        || showingMacroMappingsView
        || recordingView.isVisible()
        || isPluginPresetsPopupOpen()
        || pointerControlEditModeEnabled
        || pointerEditGestureActive)
    {
        return;
    }

    const int editorWidth = hostedEditor->getWidth();
    const int editorHeight = hostedEditor->getHeight();

    if (editorWidth <= 0 || editorHeight <= 0)
        return;

    if (lastObservedHostedEditorWidth <= 0 || lastObservedHostedEditorHeight <= 0)
    {
        lastObservedHostedEditorWidth = editorWidth;
        lastObservedHostedEditorHeight = editorHeight;
        return;
    }

    const int deltaW = std::abs(editorWidth - lastObservedHostedEditorWidth);
    const int deltaH = std::abs(editorHeight - lastObservedHostedEditorHeight);

    if (deltaW <= 2 && deltaH <= 2)
        return;

    const auto now = juce::Time::getMillisecondCounter();

    if (lastHostedEditorAutoResizeMs != 0
        && (now - lastHostedEditorAutoResizeMs) < 180)
    {
        return;
    }

    DebugLog::writeAdvanced("[HostedEditor] detected hosted editor size change | old="
                            + juce::String(lastObservedHostedEditorWidth)
                            + "x"
                            + juce::String(lastObservedHostedEditorHeight)
                            + " | new="
                            + juce::String(editorWidth)
                            + "x"
                            + juce::String(editorHeight));

    lastObservedHostedEditorWidth = editorWidth;
    lastObservedHostedEditorHeight = editorHeight;
    lastHostedEditorAutoResizeMs = now;

    resizeParentEditorToFitHostedPlugin();
    resized();
    repaint();
}

void MainView::refreshHostedEditor()
{
    DebugLog::write("[PluginLoadDiagnostic] 80 editor refresh begin");

    if (showingRoutingView
        || showingMacroMappingsView
        || recordingView.isVisible())
    {
        DebugLog::write(
            "[PluginLoadDiagnostic] 80 editor refresh skipped | non-plugin view visible");
        return;
    }

    clearHostedEditor();

    DebugLog::write("[PluginLoadDiagnostic] 81 editor clear returned");

    auto* instance = processor.getCore().getMainPluginInstance();

    if (instance == nullptr)
    {
        DebugLog::write("[PluginLoadDiagnostic] 82 editor refresh stopped | no plugin instance");

        if (suppressEmptyEditorResize)
        {
            DebugLog::write(
                "[PluginLoadDiagnostic] 82 parent editor resize deferred | New Preset reset");
        }
        else
        {
            DebugLog::write(
                "[PluginLoadDiagnostic] 82 default parent editor resize begin");
            resizeParentEditorToFitHostedPlugin();
            DebugLog::write(
                "[PluginLoadDiagnostic] 82 default parent editor resize returned");
        }

        return;
    }

    if (isPluginEditorDetached(instance))
    {
        DebugLog::writeAdvanced(
            "[HostedEditor] selected plugin editor is detached");
        resizeParentEditorToFitHostedPlugin();
        updatePointerEditOverlay();
        return;
    }

    DebugLog::write("[PluginLoadDiagnostic] 83 hasEditor call begin");
    const bool hasPluginEditor = instance->hasEditor();
    DebugLog::write("[PluginLoadDiagnostic] 84 hasEditor call returned | hasEditor="
                    + juce::String(hasPluginEditor ? "true" : "false"));

    if (! hasPluginEditor)
    {
        resizeParentEditorToFitHostedPlugin();
        return;
    }

    if (instance->getActiveEditor() != nullptr)
    {
        DebugLog::write(
            "[HostedEditor] editor refresh skipped | plugin already has an active editor");
        resizeParentEditorToFitHostedPlugin();
        updatePointerEditOverlay();
        return;
    }

    DebugLog::write("[PluginLoadDiagnostic] 90 createEditorAndMakeActive call begin");
    auto* createdEditor = instance->createEditorAndMakeActive();
    DebugLog::write("[PluginLoadDiagnostic] 91 createEditorAndMakeActive call returned | success="
                    + juce::String(createdEditor != nullptr ? "true" : "false"));
    hostedEditor.reset(createdEditor);
    hostedEditorInstance =
        hostedEditor != nullptr ? instance : nullptr;
    DebugLog::write("[PluginLoadDiagnostic] 92 editor ownership transfer returned");

    if (hostedEditor != nullptr)
    {
        DebugLog::write("[PluginLoadDiagnostic] 93 editor attach begin");

        editorHolder.addAndMakeVisible(hostedEditor.get());
        hostedEditor->setTopLeftPosition(0, 0);
        hostedEditor->setVisible(true);
        hostedEditor->toFront(true);

        DebugLog::write("[PluginLoadDiagnostic] 94 editor attach returned | width="
                        + juce::String(hostedEditor->getWidth())
                        + " | height="
                        + juce::String(hostedEditor->getHeight()));

        lastObservedHostedEditorWidth = hostedEditor->getWidth();
        lastObservedHostedEditorHeight = hostedEditor->getHeight();
        lastHostedEditorAutoResizeMs = 0;

        contentPlaceholder.setVisible(false);
        pluginIssueMessageEditor.setVisible(false);
        emptyLoadPluginButton.setVisible(false);

        juce::MessageManager::callAsync([safePtr = juce::Component::SafePointer<MainView>(this)]
        {
            if (safePtr == nullptr)
                return;

            if (safePtr->showingRoutingView
                || safePtr->showingMacroMappingsView
                || safePtr->recordingView.isVisible())
            {
                return;
            }

            if (safePtr->hostedEditor != nullptr)
            {
                safePtr->hostedEditor->setTopLeftPosition(0, 0);
                safePtr->hostedEditor->setVisible(true);
                safePtr->hostedEditor->toFront(true);
            }

            safePtr->resizeParentEditorToFitHostedPlugin();
            safePtr->resized();
            safePtr->repaint();
        });
    }
    else
    {
        resizeParentEditorToFitHostedPlugin();
    }

    updatePointerEditOverlay();
    DebugLog::write("[PluginLoadDiagnostic] 99 editor refresh complete");
}

void MainView::clearHostedEditorForWindowClose()
{
    dismissMidiAssignmentsPopup();
    closeAllDetachedPluginWindows();
    clearHostedEditor();
    resized();
    repaint();
}

void MainView::recoverCurrentTabAfterWindowReopen()
{
    DebugLog::write("[Window] recoverCurrentTabAfterWindowReopen requested");

    if (showingRoutingView
        || showingMacroMappingsView
        || recordingView.isVisible())
        return;

    auto& core = processor.getCore();
    const int tabIndex = core.getSelectedTabIndex();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        return;

    if (core.tabNeedsAttention(tabIndex)
        || core.getTabModel().getTab(tabIndex).type == PluginSlotType::Empty)
    {
        DebugLog::writeAdvanced("[Window] selected tab is empty or needs attention, refreshing hosted editor only");
        refreshHostedEditorForWindowReopen();
        return;
    }

    clearHostedEditor();

    juce::MessageManager::callAsync([safePtr = juce::Component::SafePointer<MainView>(this), tabIndex]
    {
        if (safePtr == nullptr)
            return;

        if (safePtr->showingRoutingView
            || safePtr->showingMacroMappingsView
            || safePtr->recordingView.isVisible())
            return;

        auto& core = safePtr->processor.getCore();

        if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
            return;

        core.setSelectedTabIndex(tabIndex);
        core.getTabModel().selectTab(tabIndex);

        if (! core.reloadTabPlugin(tabIndex))
        {
            DebugLog::write("[Window] plugin reload failed after window reopen");
            core.setStatusText("Plugin reload failed after window reopen");
        }
        else
        {
            DebugLog::writeAdvanced("[Window] plugin reload succeeded after window reopen");
        }

        safePtr->refreshFromCore();
        safePtr->repaint();
    });
}

void MainView::refreshHostedEditorForWindowReopen()
{
    DebugLog::writeAdvanced("[Window] refreshHostedEditorForWindowReopen requested");

    if (showingRoutingView
        || showingMacroMappingsView
        || recordingView.isVisible())
        return;

    clearHostedEditor();

    juce::MessageManager::callAsync([safePtr = juce::Component::SafePointer<MainView>(this)]
    {
        if (safePtr == nullptr)
            return;

        if (safePtr->showingRoutingView
            || safePtr->showingMacroMappingsView
            || safePtr->recordingView.isVisible())
            return;

        safePtr->refreshHostedEditor();
        safePtr->resized();
        safePtr->repaint();
    });
}

void MainView::refreshMacroMappingsView()
{
    auto& core = processor.getCore();
    juce::Array<MacroMappingsView::ParameterEntry> parameterEntries;

    for (const auto& choice : core.getHostedParameterChoices())
    {
        MacroMappingsView::ParameterEntry entry;
        entry.tabIndex = choice.tabIndex;
        entry.tabName = choice.tabName;
        entry.pluginName = choice.pluginName;
        entry.parameterIndex = choice.parameterIndex;
        entry.parameterName = choice.parameterName;
        entry.macroIndex = choice.macroIndex;
        entry.mappingEnabled = choice.mappingEnabled;
        entry.targets = choice.targets;
        parameterEntries.add(std::move(entry));
    }

    macroMappingsView.setParameters(
        parameterEntries,
        core.hasLoadedSeqwencer(),
        core.getSeqwencerSerialPairMask());
    macroMappingsView.setUndoAvailable(core.hasMacroMappingsUndoState());
}

void MainView::refreshFromCore(bool preserveHostedEditor)
{
    DebugLog::writeAdvanced("[MainView] refreshFromCore | showingRoutingView="
                            + juce::String(showingRoutingView ? "true" : "false")
                            + " | dirty="
                            + juce::String(processor.getCore().isDirty() ? "true" : "false")
                            + " | selectedTab="
                            + juce::String(processor.getCore().getSelectedTabIndex()));

    auto& core = processor.getCore();

    if (pluginPresetsWindow != nullptr
        && pluginPresetsInstance != core.getMainPluginInstance())
    {
        pluginPresetsInstance = core.getMainPluginInstance();
        pluginPresetsWindow->refreshForSelectedPlugin();
    }

    if (! showingRoutingView)
        dismissMidiAssignmentsPopup();

    rebuildPresetDropdown();
    rebuildTabButtons();
    rebuildRoutingView();
    rebuildAdvancedRoutingView();
    const bool deleteUndoAvailable =
        core.hasClosedTabUndoState();
    routingView.setDeleteUndoAvailable(deleteUndoAvailable);
    advancedRoutingView.setDeleteUndoAvailable(deleteUndoAvailable);
    rebuildPointerMapDropdown();

    refreshMacroMappingsView();

    while (manualBypassStates.size() < core.getNumTabs())
        manualBypassStates.add(false);

    if (recordingView.isVisible())
    {
        DebugLog::writeAdvanced(
            "[MainView] refreshFromCore | hosted editor refresh deferred while Recording View is visible");
    }
    else if (! showingRoutingView && ! showingMacroMappingsView)
    {
        if (! preserveHostedEditor || hostedEditor == nullptr
            || hostedEditorInstance != core.getMainPluginInstance())
            refreshHostedEditor();
    }
    else
        clearHostedEditor();

    auto& slot = core.getMainSlot();

    juce::String contentText;
    juce::String pluginIssueText;

    if (showingRoutingView
        || showingMacroMappingsView
        || recordingView.isVisible())
    {
        emptyLoadPluginButton.setVisible(false);
        pluginIssueMessageEditor.setVisible(false);
        contentPlaceholder.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
        contentText.clear();
    }
    else if (slot.isPluginLoaded())
    {
        emptyLoadPluginButton.setVisible(false);
        pluginIssueMessageEditor.setVisible(false);

        if (hostedEditor == nullptr)
        {
            contentPlaceholder.setColour(juce::Label::textColourId, juce::Colours::lightgrey);

            if (isPluginEditorDetached(
                    core.getMainPluginInstance()))
            {
                contentText =
                    "Plugin editor is open in a separate window\n\n"
                    "Right-click this tab and choose Return Plugin to PHI "
                    "to place it back here.\n\n"
                    "Pointer Control is unavailable while detached.";
            }
            else
            {
                contentText = "Hosted plugin instantiated\n\n"
                              "Slot: " + slot.getSlotName() + "\n"
                              "Status: " + slot.getStatusText() + "\n\n"
                              "This plugin does not provide an editor.";
            }
        }
        else
        {
            contentText.clear();
        }
    }
    else
    {
        const int selectedTab = core.getSelectedTabIndex();

        emptyLoadPluginButton.setVisible(true);
        emptyLoadPluginButton.toFront(false);

        if (core.tabHasMissingPluginIssue(selectedTab))
        {
            emptyLoadPluginButton.setButtonText("Locate Missing Plugin...");
            contentPlaceholder.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
            contentText = "Missing plugin - locate to repair";
            pluginIssueText = core.getTabAttentionMessage(selectedTab);
        }
        else if (core.tabHasFailedPluginIssue(selectedTab))
        {
            emptyLoadPluginButton.setButtonText("Click to Load Plugin...");
            contentPlaceholder.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
            contentText = "Empty slot - drop or click to load";
            pluginIssueText = core.getTabAttentionMessage(selectedTab);
        }
        else
        {
            emptyLoadPluginButton.setButtonText("Click to Load Plugin...");
            contentPlaceholder.setColour(juce::Label::textColourId, juce::Colours::lightgrey);
            contentText = "Empty slot - drop or click to load";
        }
    }

    contentPlaceholder.setText(contentText, juce::dontSendNotification);
    pluginIssueMessageEditor.setText(pluginIssueText, juce::dontSendNotification);
    pluginIssueMessageEditor.applyFontToAllText(juce::Font(juce::FontOptions(15.0f, juce::Font::bold)));
    pluginIssueMessageEditor.setVisible(pluginIssueText.isNotEmpty());

    const bool showingAdvancedRouting =
        showingRoutingView
        && core.getRoutingMode() == RoutingMode::Advanced;
    routingView.setVisible(
        showingRoutingView && ! showingAdvancedRouting);
    advancedRoutingView.setVisible(showingAdvancedRouting);
    macroMappingsView.setVisible(showingMacroMappingsView);
    editorHolder.setVisible(! showingRoutingView
                            && ! showingMacroMappingsView
                            && ! recordingView.isVisible());

    if (recordingView.isVisible())
        recordingView.toFront(false);

    refreshDirtyUiOnly();
    updatePluginPresetsButtonState();
    resized();
    toolbar.repaint();
    updatePointerEditOverlay();
}

void MainView::paint(juce::Graphics& g)
{
    auto toolbarBackground = juce::Colour(0xFF1D2230);

    g.fillAll(juce::Colour(0xFF23283A));

    auto bounds = getLocalBounds();

    const int menuBarHeight =
        menuExtension != nullptr
            ? juce::jmax(24, menuExtension->getMenuBarHeight())
            : 24;

    auto menuBarArea = bounds.removeFromTop(menuBarHeight);
    g.setColour(juce::Colour(0xFF1E2430));
    g.fillRect(menuBarArea);

    auto topToolbarArea = bounds.removeFromTop(28);
    g.setColour(toolbarBackground);
    g.fillRect(topToolbarArea);

    auto statusArea = bounds.removeFromBottom(24);
    g.setColour(juce::Colour(0xFF0F3460));
    g.fillRect(statusArea);

    statusArea.removeFromRight(150);

    const auto audioRecordingStatus =
        processor.getAudioRecordingController().getStatus();
    const auto midiRecordingStatus =
        processor.getMidiRecordingController().getStatus();
    const bool midiRecordingActive =
        midiRecordingStatus.recording;
    const bool recordingActive =
        audioRecordingStatus.recording
        || midiRecordingActive;

    if (recordingActive)
    {
        const double recordingSampleRate =
            midiRecordingActive
                ? midiRecordingStatus.sampleRate
                : audioRecordingStatus.sampleRate;
        const juce::int64 recordedSampleCount =
            midiRecordingActive
                ? midiRecordingStatus.recordedSamples
                : audioRecordingStatus.recordedSamples;
        const int totalSeconds =
            recordingSampleRate > 0.0
                ? static_cast<int>(recordedSampleCount
                                   / recordingSampleRate)
                : 0;
        const int hours = totalSeconds / 3600;
        const int minutes = (totalSeconds / 60) % 60;
        const int seconds = totalSeconds % 60;
        const auto elapsed =
            juce::String(hours).paddedLeft('0', 2)
            + ":"
            + juce::String(minutes).paddedLeft('0', 2)
            + ":"
            + juce::String(seconds).paddedLeft('0', 2);

        auto recordingIndicatorArea =
            statusArea.removeFromRight(juce::jmin(138, statusArea.getWidth() / 2))
                .reduced(4, 3);

        g.setColour(juce::Colour(0xFFB31F32));
        g.fillRoundedRectangle(recordingIndicatorArea.toFloat(), 4.0f);
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
        g.drawText((midiRecordingActive ? "MIDI REC  " : "REC  ")
                       + elapsed,
                   recordingIndicatorArea,
                   juce::Justification::centred,
                   false);
    }

    auto& core = processor.getCore();
    juce::String statusSource = temporaryStatusMessage.isNotEmpty() ? temporaryStatusMessage
                                                                    : core.getStatusText();
    juce::String statusText =
        "CPU: "
        + juce::String(lastDisplayedCpuPercent)
        + "%  |  "
        + statusSource;

    g.setColour(juce::Colours::lightgrey);
    g.setFont(juce::Font(juce::FontOptions(14.0f)));
    g.drawText(statusText,
               statusArea.reduced(8, 0),
               juce::Justification::centredLeft,
               true);

    auto mainArea = bounds.reduced(2, 2);
    g.setColour(juce::Colour(0xFF2C3E58));
    g.fillRect(mainArea);

    g.setColour(juce::Colour(0xFF3E556F));
    g.drawRect(mainArea, 1);

    auto tabBarArea = mainArea.removeFromTop(30);
    g.setColour(toolbarBackground);
    g.fillRect(tabBarArea);

    g.setColour(juce::Colour(0xFF31445E));
    g.drawLine((float) tabBarArea.getX(),
               (float) tabBarArea.getBottom() - 0.5f,
               (float) tabBarArea.getRight(),
               (float) tabBarArea.getBottom() - 0.5f,
               1.0f);
}

void MainView::resized()
{
    auto area = getLocalBounds();

    const int menuBarHeight =
        menuExtension != nullptr
            ? juce::jmax(24, menuExtension->getMenuBarHeight())
            : 24;

    auto menuBarArea = area.removeFromTop(menuBarHeight);

    if (menuBarRightComponent != nullptr
        && menuExtension != nullptr)
    {
        const int componentWidth = juce::jlimit(
            0,
            menuBarArea.getWidth(),
            menuExtension->getMenuBarRightComponentWidth());

        auto componentArea =
            menuBarArea.removeFromRight(componentWidth);

        menuBarRightComponent->setBounds(componentArea);
    }

    if (menuBar != nullptr)
    {
        auto menuBounds = menuBarArea;

        if (menuBarHeight > 24)
        {
            menuBounds =
                menuBounds.withSizeKeepingCentre(
                    menuBounds.getWidth(),
                    24);
        }

        menuBar->setBounds(menuBounds);
    }

    auto topRow = area.removeFromTop(28);

    auto presetArea = topRow.removeFromLeft(220);
    presetArea.removeFromLeft(8);
    presetArea.removeFromRight(6);

    auto presetBounds = presetArea.reduced(2);
    presetBounds = presetBounds.withSizeKeepingCentre(
        presetBounds.getWidth(),
        topRow.getHeight() - 8);
    presetDropdown.setBounds(presetBounds);

    auto pointerMapArea = topRow.removeFromRight(158);
    pointerMapArea.removeFromRight(8);

    auto pointerMapBounds = pointerMapArea.reduced(2);
    pointerMapBounds = pointerMapBounds.withSizeKeepingCentre(
        pointerMapBounds.getWidth(),
        topRow.getHeight() - 8);
    pointerMapDropdown.setBounds(pointerMapBounds);

    toolbar.setBounds(topRow);

    auto statusArea = area.removeFromBottom(24);
    auto metersArea = statusArea.removeFromRight(150);

    if (statusMeters != nullptr)
        statusMeters->setBounds(metersArea);

    auto contentOuter = area.reduced(12, 8);

    auto tabBarArea = contentOuter.removeFromTop(30);

    const int buttonHeight = 24;
    const int buttonY = tabBarArea.getY() - 1;
    const int arrowButtonWidth = 24;
    const int plusButtonWidth = 24;
    const int controlsGap = 2;
    const int tabGap = 2;

    auto rightControlsArea = tabBarArea.removeFromRight((arrowButtonWidth * 2)
                                                        + plusButtonWidth
                                                        + (controlsGap * 2)
                                                        + 6);

    auto leftArrowBounds = rightControlsArea.removeFromLeft(arrowButtonWidth);
    leftArrowBounds.setY(buttonY);
    leftArrowBounds.setHeight(buttonHeight);
    scrollTabsLeftButton.setBounds(leftArrowBounds);
    rightControlsArea.removeFromLeft(controlsGap);

    auto rightArrowBounds = rightControlsArea.removeFromLeft(arrowButtonWidth);
    rightArrowBounds.setY(buttonY);
    rightArrowBounds.setHeight(buttonHeight);
    scrollTabsRightButton.setBounds(rightArrowBounds);
    rightControlsArea.removeFromLeft(controlsGap);

    auto addButtonBounds = rightControlsArea.removeFromLeft(plusButtonWidth);
    addButtonBounds.setY(buttonY);
    addButtonBounds.setHeight(buttonHeight);
    addTabButton.setBounds(addButtonBounds);

    auto viewportBounds = tabBarArea.reduced(4, 0);
    viewportBounds.translate(0, -1);
    tabButtonsViewport.setBounds(viewportBounds);

    int x = 0;
    int h = buttonHeight;
    const auto tabTextFont = juce::Font(
        juce::FontOptions(13.0f, juce::Font::bold));

    for (int i = 0; i < tabButtons.size(); ++i)
    {
        auto* button = tabButtons[i];
        const int tabTextWidth =
            juce::GlyphArrangement::getStringWidthInt(
                tabTextFont,
                button->getName());
        const int w = juce::jlimit(66,
                                  250,
                                  tabTextWidth + 36);
        button->setBounds(x, 0, w, h);
        x += w + tabGap;
    }

    tabButtonsContainer.setSize(juce::jmax(viewportBounds.getWidth(), x), h);
    updateTabScrollButtonState();

    const bool shouldDisplayMidiKeyboard =
        appSettings.getMidiKeyboardVisible()
        && ! recordingView.isVisible();

    if (! shouldDisplayMidiKeyboard && midiKeyboardPanel.isVisible())
        midiKeyboardPanel.releaseAllOwnedNotes();

    midiKeyboardPanel.setVisible(shouldDisplayMidiKeyboard);

    if (shouldDisplayMidiKeyboard)
    {
        auto keyboardBounds =
            contentOuter.removeFromBottom(MidiKeyboardPanel::preferredHeight);
        contentOuter.removeFromBottom(8);
        midiKeyboardPanel.setBounds(keyboardBounds.reduced(8, 0));
        midiKeyboardPanel.toFront(false);
    }
    else
    {
        midiKeyboardPanel.setBounds({});
    }

    auto contentBounds = contentOuter.reduced(8);
    editorHolder.setBounds(contentBounds);
    routingView.setBounds(contentBounds);
    advancedRoutingView.setBounds(contentBounds);
    macroMappingsView.setBounds(contentBounds);
    recordingView.setBounds(contentBounds);

    auto emptyLayoutArea = contentBounds.reduced(24, 0);

    const bool isLoadingPresetMessage =
        contentPlaceholder.getText().containsIgnoreCase("Loading Preset");

    const int placeholderHeight = isLoadingPresetMessage ? 110 : 32;
    const int buttonGap = 12;
    const int emptyButtonHeight = 42;
    const int issueGap = pluginIssueMessageEditor.isVisible() ? 16 : 0;
    const int issueHeight = pluginIssueMessageEditor.isVisible() ? 150 : 0;
    const int emptyGroupHeight = placeholderHeight
                                 + buttonGap
                                 + emptyButtonHeight
                                 + issueGap
                                 + issueHeight;
    const int groupTop =
        emptyLoadPluginButton.isVisible()
            ? contentBounds.getCentreY() - emptyGroupHeight / 2
            : contentBounds.getCentreY()
                  - (isLoadingPresetMessage ? 60 : 115);

    auto emptyTextBounds = juce::Rectangle<int>(emptyLayoutArea.getX(),
                                                groupTop,
                                                emptyLayoutArea.getWidth(),
                                                placeholderHeight);
    contentPlaceholder.setBounds(emptyTextBounds);

    auto centredButtonBounds = juce::Rectangle<int>(240, 42)
        .withCentre(juce::Point<int>(contentBounds.getCentreX(),
                                     groupTop + placeholderHeight
                                         + buttonGap
                                         + emptyButtonHeight / 2));
    emptyLoadPluginButton.setBounds(centredButtonBounds);

    auto issueMessageBounds = juce::Rectangle<int>(emptyLayoutArea.getX() + 20,
                                                   groupTop + placeholderHeight
                                                       + buttonGap
                                                       + emptyButtonHeight
                                                       + issueGap,
                                                   emptyLayoutArea.getWidth() - 40,
                                                   150);
    pluginIssueMessageEditor.setBounds(issueMessageBounds);

    if (hostedEditor != nullptr)
        hostedEditor->setTopLeftPosition(0, 0);
}

void MainView::dismissMidiAssignmentsPopup()
{
    if (midiAssignmentsCallout != nullptr)
    {
        DebugLog::writeAdvanced("[MIDI] dismissMidiAssignmentsPopup | dismissing open callout");
        midiAssignmentsCallout->dismiss();
    }

    midiAssignmentsCallout = nullptr;
    midiAssignmentsAnchor = nullptr;
    midiAssignmentsTabIndex = -1;
}

void MainView::showMidiAssignmentsPopup(int tabIndex, juce::Component* anchorComponent)
{
    DebugLog::write("[MIDI] showMidiAssignmentsPopup | tabIndex=" + juce::String(tabIndex));

    auto previousAnchor = midiAssignmentsAnchor;
    auto previousTabIndex = midiAssignmentsTabIndex;
    const bool wasOpen = (midiAssignmentsCallout != nullptr);

    if (wasOpen)
        dismissMidiAssignmentsPopup();

    if (wasOpen && previousAnchor == anchorComponent && previousTabIndex == tabIndex)
    {
        DebugLog::writeAdvanced("[MIDI] showMidiAssignmentsPopup | dismissed same popup, not reopening");
        return;
    }

    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
    {
        DebugLog::write("[MIDI] showMidiAssignmentsPopup | invalid tabIndex, aborting");
        return;
    }

    core.refreshAvailableMidiInputs();

    auto popup = std::make_unique<MidiAssignmentsPopup>(*this, tabIndex);

    const int popupWidth = 290;
    const int numInputs = core.getAvailableMidiInputNames().size();
    const int popupHeight = 24 + (numInputs * 23) + 8 + 28 + 12;
    popup->setSize(popupWidth, popupHeight);

    DebugLog::writeAdvanced("[MIDI] showMidiAssignmentsPopup | availableInputs="
                            + juce::String(numInputs));

    juce::Rectangle<int> anchorArea;

    if (anchorComponent != nullptr)
        anchorArea = anchorComponent->getScreenBounds();
    else
        anchorArea = getScreenBounds().withSizeKeepingCentre(1, 1);

    midiAssignmentsAnchor = anchorComponent;
    midiAssignmentsTabIndex = tabIndex;

    auto& callout = juce::CallOutBox::launchAsynchronously(std::move(popup),
                                                            anchorArea,
                                                            nullptr);

    midiAssignmentsCallout = &callout;
}

void MainView::showPluginPresetsPopup(juce::Component* anchorComponent)
{
   #if defined(POLYHOST_32BIT_EDITION) && POLYHOST_32BIT_EDITION
    juce::ignoreUnused(anchorComponent);

    if (pluginPresetsWindow != nullptr)
    {
        pluginPresetsWindow->bringToFront();
        return;
    }

    if (! isSelectedPluginVst2())
    {
        showTemporaryStatusMessage(
            "Plugin Presets is available for hosted VST2 plugins");
        updatePluginPresetsButtonState();
        return;
    }

    dismissMidiAssignmentsPopup();
    pointerControl.clearTarget();
    hidePointerEditOverlay();

    auto popup = std::make_unique<PluginPresetsPopup>(*this);
    popup->setSize(440, 467);

    pluginPresetsInstance = processor.getCore().getMainPluginInstance();
    pluginPresetsWindow =
        std::make_unique<PluginPresetsWindow>(*this,
                                               std::move(popup));

    juce::MessageManager::callAsync(
        [safe = juce::Component::SafePointer<MainView>(this)]
        {
            if (safe != nullptr
                && safe->pluginPresetsWindow != nullptr)
            {
                safe->pluginPresetsWindow->resetListToTop();
            }
        });

    lastKnownPluginPresetsPopupOpen = true;
    toolbar.repaint();
   #else
    juce::ignoreUnused(anchorComponent);
   #endif
}

void MainView::dismissPluginPresetsPopup()
{
    pluginPresetsWindow.reset();
    pluginPresetsInstance = nullptr;
    lastKnownPluginPresetsPopupOpen = false;
    toolbar.repaint();
}

void MainView::requestClosePluginPresetsWindow()
{
    juce::MessageManager::callAsync(
        [safe = juce::Component::SafePointer<MainView>(this)]
        {
            if (safe != nullptr)
                safe->dismissPluginPresetsPopup();
        });
}

bool MainView::isPluginPresetsPopupOpen() const
{
    return pluginPresetsWindow != nullptr
        || pluginPresetFileDialogActive;
}

bool MainView::isSelectedPluginVst2() const
{
    auto* instance = processor.getCore().getMainPluginInstance();

    return instance != nullptr && instance->getVSTClient() != nullptr;
}

bool MainView::getSelectedPluginProgramSnapshot(
    PluginProgramSnapshot& snapshot) const
{
    snapshot = {};

    if (! isSelectedPluginVst2())
        return false;

    auto* instance = processor.getCore().getMainPluginInstance();

    if (instance == nullptr)
        return false;

    juce::PluginDescription description;
    instance->fillInPluginDescription(description);
    snapshot.pluginName = description.name.trim();

    if (snapshot.pluginName.isEmpty())
        snapshot.pluginName = instance->getName().trim();

    const int numPrograms = juce::jlimit(0,
                                         8192,
                                         instance->getNumPrograms());

    for (int i = 0; i < numPrograms; ++i)
    {
        auto name = instance->getProgramName(i).trim();

        if (name.isEmpty())
            name = "Program " + juce::String(i + 1).paddedLeft('0', 3);

        snapshot.programNames.add(name);
    }

    if (numPrograms > 0)
    {
        snapshot.currentProgram = juce::jlimit(0,
                                               numPrograms - 1,
                                               instance->getCurrentProgram());
    }

    return true;
}

bool MainView::selectSelectedPluginProgram(int programIndex)
{
    if (! isSelectedPluginVst2())
        return false;

    auto* instance = processor.getCore().getMainPluginInstance();

    if (instance == nullptr)
        return false;

    const int numPrograms = juce::jlimit(0,
                                         8192,
                                         instance->getNumPrograms());

    if (! juce::isPositiveAndBelow(programIndex, numPrograms))
        return false;

    if (programIndex == instance->getCurrentProgram())
        return true;

    {
        const juce::ScopedLock callbackLock(processor.getCallbackLock());
        instance->setCurrentProgram(programIndex);
    }

    processor.getCore().markDirty();
    processor.getCore().setStatusText(
        "Plugin program " + juce::String(programIndex + 1));

    if (auto* activeEditor = instance->getActiveEditor())
        activeEditor->repaint();

    refreshDirtyUiOnly();
    return true;
}

juce::File MainView::getInitialPluginPresetDirectory(bool createIfMissing)
{
    if (lastPluginPresetDirectory.isDirectory())
        return lastPluginPresetDirectory;

    auto directory = AppSettings::getDataDirectory()
                         .getChildFile("PluginPresets");

    if (createIfMissing)
        directory.createDirectory();

    if (! directory.isDirectory())
        directory = AppSettings::getAppDirectory();

    lastPluginPresetDirectory = directory;
    return directory;
}

void MainView::showPluginPresetError(const juce::String& title,
                                     const juce::String& message)
{
    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::WarningIcon,
        title,
        message,
        "OK",
        getWindowCenterTarget());
}

bool MainView::loadSelectedPluginPresetFile(bool bankOperation)
{
    pluginPresetFileDialogActive = true;
    pointerControl.clearTarget();
    hidePointerEditOverlay();
    toolbar.repaint();

    const bool loaded = [this, bankOperation]
    {
        if (! isSelectedPluginVst2())
            return false;

        const auto extension = bankOperation ? ".fxb" : ".fxp";
        const auto title = bankOperation ? "Load VST2 Bank"
                                         : "Load VST2 Program";

        juce::FileChooser chooser(title,
                                  getInitialPluginPresetDirectory(false),
                                  juce::String("*") + extension,
                                  true,
                                  false,
                                  getWindowCenterTarget());

        if (! chooser.browseForFileToOpen())
            return false;

        const auto file = chooser.getResult();
        lastPluginPresetDirectory = file.getParentDirectory();

        juce::MemoryBlock data;

        if (! file.loadFileAsData(data)
            || data.getSize() > static_cast<size_t>(std::numeric_limits<int>::max()))
        {
            showPluginPresetError(
                "Preset Load Failed",
                "The selected file could not be read.");
            return false;
        }

        const auto expectedKind = bankOperation
                                      ? Vst2PresetFileKind::bank
                                      : Vst2PresetFileKind::program;
        const auto actualKind = identifyVst2PresetFile(data);

        if (actualKind != expectedKind)
        {
            showPluginPresetError(
                "Invalid VST2 Preset File",
                bankOperation
                    ? "The selected file is not a valid VST2 bank (.fxb)."
                    : "The selected file is not a valid VST2 program (.fxp).");
            return false;
        }

        auto* instance = processor.getCore().getMainPluginInstance();

        if (instance == nullptr)
            return false;

        auto* vstClient = instance->getVSTClient();

        if (vstClient == nullptr)
            return false;

        juce::PluginDescription description;
        instance->fillInPluginDescription(description);

        const auto filePluginId = readVst2PresetPluginId(data);
        const auto selectedPluginId = static_cast<juce::uint32>(
            description.uniqueId);

        if (filePluginId != 0
            && selectedPluginId != 0
            && filePluginId != selectedPluginId)
        {
            showPluginPresetError(
                "Preset Does Not Match Plugin",
                "This file belongs to a different VST2 plugin and was not loaded.");
            return false;
        }

        juce::MemoryBlock rollbackState;
        instance->getStateInformation(rollbackState);

        bool restoreSucceeded = false;

        try
        {
            ScopedPresetProcessingSuspension presetProcessingSuspension(
                processor,
                bankOperation ? "Load VST2 Bank" : "Load VST2 Program");

            const auto* bytes = static_cast<const std::byte*>(data.getData());
            restoreSucceeded = vstClient->loadFromFXBFile(
                juce::Span<const std::byte>(bytes, data.getSize()));

            if (! restoreSucceeded && rollbackState.getSize() > 0)
            {
                instance->setStateInformation(
                    rollbackState.getData(),
                    static_cast<int>(rollbackState.getSize()));
            }
        }
        catch (...)
        {
            if (rollbackState.getSize() > 0)
            {
                const juce::ScopedLock callbackLock(processor.getCallbackLock());
                instance->setStateInformation(
                    rollbackState.getData(),
                    static_cast<int>(rollbackState.getSize()));
            }

            showPluginPresetError(
                "Preset Load Failed",
                "The hosted plugin could not restore the selected file.");
            return false;
        }

        if (! restoreSucceeded)
        {
            showPluginPresetError(
                "Preset Load Failed",
                "The hosted plugin rejected the selected VST2 preset file.");
            return false;
        }

        processor.getCore().markDirty();
        processor.getCore().setStatusText(
            bankOperation ? "Plugin bank loaded"
                          : "Plugin program loaded");

        if (auto* activeEditor = instance->getActiveEditor())
            activeEditor->repaint();

        refreshDirtyUiOnly();
        return true;
    }();

    pluginPresetFileDialogActive = false;
    toolbar.repaint();

    if (! isPluginPresetsPopupOpen())
        updatePointerEditOverlay();

    return loaded;
}

bool MainView::saveSelectedPluginPresetFile(bool bankOperation)
{
    pluginPresetFileDialogActive = true;
    pointerControl.clearTarget();
    hidePointerEditOverlay();
    toolbar.repaint();

    const bool saved = [this, bankOperation]
    {
        if (! isSelectedPluginVst2())
            return false;

        auto* instance = processor.getCore().getMainPluginInstance();

        if (instance == nullptr)
            return false;

        juce::PluginDescription description;
        instance->fillInPluginDescription(description);

        juce::MemoryBlock data;
        auto* vstClient = instance->getVSTClient();

        if (vstClient == nullptr
            || ! vstClient->saveToFXBFile(data, bankOperation))
        {
            showPluginPresetError(
                "Preset Save Failed",
                bankOperation
                    ? "The hosted plugin could not create a VST2 bank."
                    : "The hosted plugin could not create a VST2 program.");
            return false;
        }

        const auto expectedKind = bankOperation
                                      ? Vst2PresetFileKind::bank
                                      : Vst2PresetFileKind::program;

        if (data.getSize() == 0 || identifyVst2PresetFile(data) != expectedKind)
        {
            showPluginPresetError(
                "Preset Save Failed",
                bankOperation
                    ? "The hosted plugin did not provide a valid VST2 bank."
                    : "The hosted plugin did not provide a valid VST2 program.");
            return false;
        }

        auto suggestedName = description.name.trim();

        if (suggestedName.isEmpty())
            suggestedName = instance->getName().trim();

        if (bankOperation)
        {
            suggestedName += " Bank";
        }
        else
        {
            const int currentProgram = instance->getCurrentProgram();
            auto programName = instance->getProgramName(currentProgram).trim();

            if (programName.isNotEmpty())
                suggestedName += " - " + programName;
        }

        suggestedName = juce::File::createLegalFileName(suggestedName);

        if (suggestedName.isEmpty())
            suggestedName = bankOperation ? "Plugin Bank" : "Plugin Program";

        const auto extension = bankOperation ? ".fxb" : ".fxp";
        const auto initialFile = getInitialPluginPresetDirectory(true)
                                     .getChildFile(suggestedName)
                                     .withFileExtension(extension);

        juce::FileChooser chooser(bankOperation ? "Save VST2 Bank"
                                                : "Save VST2 Program",
                                  initialFile,
                                  juce::String("*") + extension,
                                  true,
                                  false,
                                  getWindowCenterTarget());

        if (! chooser.browseForFileToSave(true))
            return false;

        auto file = chooser.getResult().withFileExtension(extension);
        lastPluginPresetDirectory = file.getParentDirectory();

        if (! writeBinaryAtomically(data, file))
        {
            showPluginPresetError(
                "Preset Save Failed",
                "The preset file could not be written.");
            return false;
        }

        processor.getCore().setStatusText(
            bankOperation ? "Plugin bank saved"
                          : "Plugin program saved");
        showTemporaryStatusMessage(
            bankOperation ? "Plugin bank saved"
                          : "Plugin program saved");
        return true;
    }();

    pluginPresetFileDialogActive = false;
    toolbar.repaint();

    if (! isPluginPresetsPopupOpen())
        updatePointerEditOverlay();

    return saved;
}

void MainView::updatePluginPresetsButtonState()
{
    if (pluginPresetsToolbarButton == nullptr)
        return;

    pluginPresetsToolbarButton->setEnabled(isSelectedPluginVst2());
    pluginPresetsToolbarButton->repaint();
}

void MainView::buildAndStorePresetLoadReport(const juce::File& file,
                                             const SessionData& sessionData,
                                             const juce::StringArray& warnings,
                                             bool loadSucceeded,
                                             const juce::String& failureReason)
{
    auto& core = processor.getCore();

    const int tabCount = loadSucceeded ? core.getNumTabs()
                                       : sessionData.tabs.size();

    int savedPluginCount = 0;
    int loadedPluginCount = 0;
    int missingPluginCount = 0;
    int failedPluginCount = 0;
    int externalPointerMapCount = 0;
    int noPointerMapCount = 0;
    int freeZoneCount = 0;

    for (int i = 0; i < tabCount; ++i)
    {
        const bool tabExistsInSavedData = juce::isPositiveAndBelow(i, sessionData.tabs.size());
        const bool savedHadPlugin = tabExistsInSavedData && sessionData.tabs.getReference(i).hasPlugin;

        if (savedHadPlugin)
            ++savedPluginCount;

        if (loadSucceeded && juce::isPositiveAndBelow(i, core.getNumTabs()))
        {
            const bool missing = core.tabHasMissingPluginIssue(i);
            const bool failed = core.tabHasFailedPluginIssue(i);

            if (missing)
                ++missingPluginCount;

            if (failed)
                ++failedPluginCount;

            if (savedHadPlugin && ! missing && ! failed)
                ++loadedPluginCount;

            const auto pointerMapSource = core.getActivePointerMapSourceText(i);

            if (pointerMapSource == "None")
                ++noPointerMapCount;
            else
                ++externalPointerMapCount;

            freeZoneCount += core.getTabPointerFreeZones(i).size();
        }
    }

    missingPluginCount = juce::jmax(missingPluginCount, core.getMissingPlugins().size());

    const bool hasIssues = ! loadSucceeded
                        || missingPluginCount > 0
                        || failedPluginCount > 0
                        || warnings.size() > 0;

    auto getTabName = [&sessionData](int tabIndex)
    {
        if (juce::isPositiveAndBelow(tabIndex, sessionData.tabs.size()))
        {
            const auto& tab = sessionData.tabs.getReference(tabIndex);

            if (tab.hasPlugin)
            {
                auto pluginName = tab.plugin.pluginName.trim();

                if (pluginName.isEmpty())
                    pluginName = tab.plugin.pluginDescriptiveName.trim();

                if (pluginName.isEmpty())
                    pluginName = juce::File(tab.plugin.pluginPath).getFileNameWithoutExtension();

                if (pluginName.isNotEmpty())
                    return pluginName;
            }

            auto name = tab.tabName.trim();

            if (name.isNotEmpty()
                && ! name.equalsIgnoreCase("Main")
                && ! name.startsWithIgnoreCase("Tab ")
                && ! name.equalsIgnoreCase("Empty"))
            {
                return name;
            }
        }

        return juce::String("Tab ") + juce::String(tabIndex + 1);
    };

    auto makeMissingPluginName = [](const PluginCore::MissingPluginEntry& entry)
    {
        auto name = entry.pluginName.trim();

        if (name.isEmpty())
            name = juce::File(entry.pluginPath).getFileNameWithoutExtension();

        if (name.isEmpty())
            name = "Unknown Plugin";

        auto manufacturer = entry.pluginManufacturer.trim();

        if (manufacturer.isNotEmpty())
            return manufacturer + " - " + name;

        return name;
    };

    juce::String report;
    report << "Preset Load Report\n";
    report << "==================\n\n";

    if (file.existsAsFile())
        report << "Preset: " << file.getFullPathName() << "\n";
    else if (file.getFullPathName().isNotEmpty())
        report << "Preset: " << file.getFullPathName() << "\n";
    else
        report << "Preset: Current host/session state\n";

    if (loadSucceeded)
        report << "Result: " << (hasIssues ? "Loaded with issues" : "Loaded cleanly") << "\n\n";
    else
        report << "Result: Load failed\n\n";

    report << "Summary\n";
    report << "-------\n";
    report << "Tabs loaded: " << tabCount << "\n";
    report << "Plugins in preset: " << savedPluginCount << "\n";

    if (loadSucceeded)
        report << "Plugins loaded: " << loadedPluginCount << "\n";

    report << "Missing plugins: " << missingPluginCount << "\n";
    report << "Failed/quarantined plugins: " << failedPluginCount << "\n";
    report << "External pointer maps used: " << externalPointerMapCount << "\n";
    report << "Tabs with no pointer map: " << noPointerMapCount << "\n";
    report << "Pointer free zones: " << freeZoneCount << "\n";
    report << "Warnings: " << warnings.size() << "\n";

    if (! loadSucceeded && failureReason.trim().isNotEmpty())
    {
        report << "\nFailure\n";
        report << "-------\n";
        report << failureReason.trim() << "\n";
    }

    if (! core.getMissingPlugins().isEmpty())
    {
        report << "\nMissing Plugins\n";
        report << "---------------\n";

        const auto& missing = core.getMissingPlugins();

        for (int i = 0; i < missing.size(); ++i)
        {
            const auto& entry = missing.getReference(i);
            report << "- Tab " << (entry.tabIndex + 1) << ": " << makeMissingPluginName(entry) << "\n";

            if (entry.pluginPath.trim().isNotEmpty())
                report << "  Saved path: " << entry.pluginPath.trim() << "\n";
        }
    }

    if (failedPluginCount > 0)
    {
        report << "\nFailed / Quarantined Plugins\n";
        report << "----------------------------\n";

        for (int i = 0; i < core.getNumTabs(); ++i)
        {
            if (! core.tabHasFailedPluginIssue(i))
                continue;

            auto title = core.getTabAttentionTitle(i).trim();

            if (title.isEmpty())
                title = getTabName(i);

            report << "- Tab " << (i + 1) << ": " << title << "\n";

            auto message = core.getTabAttentionMessage(i).trim();

            if (message.isNotEmpty())
                report << "  " << message.replace("\n", "\n  ") << "\n";
        }
    }

    if (externalPointerMapCount > 0 || noPointerMapCount > 0)
    {
        report << "\nPointer Maps\n";
        report << "------------\n";

        for (int i = 0; i < core.getNumTabs(); ++i)
        {
            const auto source = core.getActivePointerMapSourceText(i);

            if (source == "None")
                continue;

            report << "- Tab " << (i + 1) << " (" << getTabName(i) << "): " << source << "\n";
        }
    }

    if (warnings.size() > 0)
    {
        report << "\nWarnings\n";
        report << "--------\n";

        for (int i = 0; i < warnings.size(); ++i)
            report << "- " << warnings[i].trim().replace("\n", "\n  ") << "\n";
    }

    if (! hasIssues)
    {
        report << "\nNo restore issues were detected.\n";
    }
    else
    {
        report << "\nUse Help > Preset Load Report... to reopen this report until another preset is loaded or a new preset is created.\n";
    }

    core.setLastPresetLoadReport(report, hasIssues);
}

void MainView::buildAndStoreCurrentSessionPresetLoadReport()
{
    juce::StringArray warnings;
    buildAndStorePresetLoadReport(presetController.getCurrentFile(),
                                  processor.getCore().buildSessionData(),
                                  warnings,
                                  true,
                                  {});
}

void MainView::showPresetLoadReportDialog(bool manualRequest)
{
    DebugLog::write("[UI] showPresetLoadReportDialog requested | manual="
                    + juce::String(manualRequest ? "true" : "false"));

    auto& core = processor.getCore();

    if (manualRequest && ! core.hasLastPresetLoadReport())
    {
        DebugLog::write("[UI] showPresetLoadReportDialog | no stored report, building current-session report");
        buildAndStoreCurrentSessionPresetLoadReport();
    }

    auto reportText = core.getLastPresetLoadReport();

    if (reportText.trim().isEmpty())
    {
        reportText = "Preset Load Report\n"
                     "==================\n\n"
                     "No preset load report is available yet.\n\n"
                     "Load or restore a preset first.";
    }

    const bool canLocateMissingPlugins = ! core.getMissingPlugins().isEmpty();
    juce::Component::SafePointer<MainView> safeThis(this);

    auto content = std::make_unique<PresetLoadReportDialogContent>(
        reportText,
        canLocateMissingPlugins,
        [safeThis]
        {
            if (safeThis != nullptr)
                safeThis->locateMissingPluginsNow();
        });

    const int dialogWidth = content->getWidth();
    const int dialogHeight = content->getHeight();

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(content.release());
    options.dialogTitle = "Preset Load Report";
    options.dialogBackgroundColour = juce::Colour(0xFF1D2230);
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.componentToCentreAround = getWindowCenterTarget();

    if (auto* window = options.launchAsync())
        window->centreAroundComponent(getWindowCenterTarget(), dialogWidth, dialogHeight);
}

void MainView::showPluginDiagnosticsDialog(int tabIndex)
{
    DebugLog::write("[UI] showPluginDiagnosticsDialog requested | tabIndex=" + juce::String(tabIndex));

    auto diagnosticsText =
        processor.getCore()
            .buildPluginDiagnosticsText(
                tabIndex);

    diagnosticsText
        << "\n\n"
        << processor
            .buildProcessorDiagnosticsText();

    auto content =
        std::make_unique<
            PluginDiagnosticsDialogContent>(
                diagnosticsText);

    const int dialogWidth =
        content->getWidth();

    const int dialogHeight =
        content->getHeight();

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(content.release());
    options.dialogTitle = "Plugin Diagnostics";
    options.dialogBackgroundColour = juce::Colour(0xFF1D2230);
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    options.componentToCentreAround = getWindowCenterTarget();

    if (auto* window = options.launchAsync())
    {
        window->centreAroundComponent(
            getWindowCenterTarget(),
            dialogWidth,
            dialogHeight);
    }
}

void MainView::showSeqwencerTargetBrowser(int serialPairMask)
{
    juce::ignoreUnused(serialPairMask);

    // Seqwencer's TARGET request now opens the same integrated parameter
    // table as PHI's Macro Mappings toolbar button. The bridge packet has
    // already updated the core's current Parallel/SERIAL state.
    dismissMidiAssignmentsPopup();
    recordingView.setVisible(false);
    showingRoutingView = false;
    showingMacroMappingsView = true;
    refreshFromCore();
    repaint();

    if (auto* parentEditor = findParentComponentOfClass<PolyHostPluginEditor>())
        parentEditor->resizeToMacroMappingsView();

    updatePointerEditOverlay();
}

void MainView::showAboutDialog()
{
    DebugLog::write("[UI] showAboutDialog requested");

    auto content = std::make_unique<AboutDialogContent>();
    const int dialogWidth = content->getWidth();
    const int dialogHeight = content->getHeight();

    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned(content.release());
    options.dialogTitle = "About PolyHostInterface";
    options.dialogBackgroundColour = juce::Colour(0xFF1D2230);
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = false;
    options.componentToCentreAround = getWindowCenterTarget();

    if (auto* window = options.launchAsync())
        window->centreAroundComponent(getWindowCenterTarget(), dialogWidth, dialogHeight);
}

bool MainView::isInterestedInFileDrag(const juce::StringArray& files)
{
    DebugLog::write("[DragDrop] isInterestedInFileDrag called | count=" + juce::String(files.size()));

    for (auto& path : files)
    {
        const juce::File file(path);
        DebugLog::writeAdvanced("[DragDrop] candidate path=" + path);

        if (file.hasFileExtension(".vst3"))
        {
            DebugLog::write("[DragDrop] accepted .vst3 file");
            return true;
        }

       #if JUCE_PLUGINHOST_VST
        if (file.hasFileExtension(".dll"))
        {
            DebugLog::write("[DragDrop] accepted .dll file");
            return true;
        }
       #endif
    }

    DebugLog::writeAdvanced("[DragDrop] no accepted files");
    return false;
}

void MainView::filesDropped(const juce::StringArray& files, int x, int y)
{
    DebugLog::write("[DragDrop] filesDropped called | count=" + juce::String(files.size())
                    + " | x=" + juce::String(x)
                    + " | y=" + juce::String(y));

    auto& core = processor.getCore();
    int targetTabIndex = core.getSelectedTabIndex();

    if (! juce::isPositiveAndBelow(targetTabIndex, core.getNumTabs()))
        targetTabIndex = 0;

    for (auto& path : files)
    {
        const juce::File file(path);
        DebugLog::writeAdvanced("[DragDrop] dropped path=" + path);

        if (handleDroppedPluginFile(file, targetTabIndex))
        {
            DebugLog::write("[DragDrop] handled successfully");
            return;
        }
    }

    DebugLog::write("[DragDrop] filesDropped received, but nothing handled");
}

bool MainView::openPluginPath(const juce::String& pluginPath,
                              bool openInNewTab)
{
    const juce::File file(pluginPath.trim().unquoted());

    const bool isAcceptedFormat =
        file.hasFileExtension(".vst3")
       #if JUCE_PLUGINHOST_VST
        || file.hasFileExtension(".dll")
       #endif
        ;

    if (! isAcceptedFormat || ! file.exists())
    {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::WarningIcon,
            "Plugin Open Failed",
            "PolyHost could not open this plugin path:\n\n"
                + file.getFullPathName(),
            "OK",
            getWindowCenterTarget());

        return false;
    }

    DebugLog::write("[ExternalOpen] plugin path="
                    + file.getFullPathName()
                    + " | openInNewTab="
                    + juce::String(openInNewTab ? "true" : "false"));

    if (openInNewTab)
        return loadDroppedPluginInNewTab(file);

    createNewPreset(false);

    auto& core = processor.getCore();
    core.setSelectedTabIndex(0);
    core.getTabModel().selectTab(0);

    const bool loaded =
        loadPluginFileIntoSelectedTabWithShellChoice(file);

    if (loaded)
    {
        core.refreshTabModel();
        core.getTabModel().selectTab(
            core.getSelectedTabIndex());
    }
    else
    {
        core.markDirty();
    }

    refreshFromCore();
    repaint();
    return loaded;
}

int MainView::promptForDroppedPluginAction(const juce::File& droppedFile, int targetTabIndex) const
{
    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(targetTabIndex, core.getNumTabs()))
        return 0;

    const auto& tab = core.getTabModel().getTab(targetTabIndex);

    if (tab.type == PluginSlotType::Empty)
        return 1;

    auto currentPluginName = tab.name.trim();

    if (currentPluginName.isEmpty())
        currentPluginName = "Current Plugin";

    juce::String message;
    message << "Replace this tab's plugin:\n"
            << currentPluginName
            << "\n\nWith dropped plugin:\n"
            << droppedFile.getFileName()
            << "\n\nWhat would you like to do?";

    juce::AlertWindow w("Plugin Drop",
                        message,
                        juce::AlertWindow::QuestionIcon);

    w.addButton("Open New Tab", 1);
    w.addButton("Replace Plugin", 2);
    w.addButton("Cancel", 0);

    w.centreAroundComponent(getWindowCenterTarget(), 460, 250);
    return w.runModalLoop();
}

bool MainView::loadDroppedPluginInNewTab(const juce::File& file)
{
    auto& core = processor.getCore();

    core.addTab();
    core.getTabModel().selectTab(core.getSelectedTabIndex());

    manualBypassStates.add(false);
    applyEffectiveBypassStates();
    refreshFromCore();
    repaint();

    if (loadPluginFileIntoSelectedTabWithShellChoice(file))
    {
        core.refreshTabModel();
        core.getTabModel().selectTab(core.getSelectedTabIndex());
        refreshFromCore();
        repaint();
        return true;
    }

    refreshFromCore();
    repaint();
    return false;
}

bool MainView::handleDroppedPluginFile(const juce::File& file, int targetTabIndex)
{
    const bool isAcceptedFormat = file.hasFileExtension(".vst3")
                               #if JUCE_PLUGINHOST_VST
                                || file.hasFileExtension(".dll")
                               #endif
                                ;

    if (! isAcceptedFormat)
    {
        DebugLog::writeAdvanced("[DragDrop] rejected unsupported file: " + file.getFullPathName());
        return false;
    }

    DebugLog::write("[DragDrop] handleDroppedPluginFile | file=" + file.getFullPathName()
                    + " | targetTabIndex=" + juce::String(targetTabIndex));

    auto& core = processor.getCore();

    if (! juce::isPositiveAndBelow(targetTabIndex, core.getNumTabs()))
    {
        DebugLog::write("[DragDrop] invalid target tab index");
        return false;
    }

    const auto& tab = core.getTabModel().getTab(targetTabIndex);

    if (tab.type == PluginSlotType::Empty)
    {
        DebugLog::write("[DragDrop] target tab is empty, loading directly");

        core.setSelectedTabIndex(targetTabIndex);
        core.getTabModel().selectTab(targetTabIndex);

        if (loadPluginFileIntoSelectedTabWithShellChoice(file))
        {
            DebugLog::write("[DragDrop] plugin loaded into empty tab");
            core.refreshTabModel();
            core.getTabModel().selectTab(core.getSelectedTabIndex());
            refreshFromCore();
            repaint();
            return true;
        }

        DebugLog::write("[DragDrop] failed to load plugin into empty tab");
        refreshFromCore();
        repaint();
        return false;
    }

    const int action = promptForDroppedPluginAction(file, targetTabIndex);

    if (action == 1)
    {
        DebugLog::write("[DragDrop] user chose Open New Tab");
        return loadDroppedPluginInNewTab(file);
    }

    if (action == 2)
    {
        DebugLog::write("[DragDrop] user chose Replace Plugin");

        core.setSelectedTabIndex(targetTabIndex);
        core.getTabModel().selectTab(targetTabIndex);

        if (loadPluginFileIntoSelectedTabWithShellChoice(file))
        {
            DebugLog::write("[DragDrop] plugin replaced successfully");
            core.refreshTabModel();
            core.getTabModel().selectTab(core.getSelectedTabIndex());
            refreshFromCore();
            repaint();
            return true;
        }

        DebugLog::write("[DragDrop] plugin replace failed");
        refreshFromCore();
        repaint();
        return false;
    }

    DebugLog::write("[DragDrop] user cancelled drop action");
    return false;
}

void MainView::addPluginScanFolder()
{
    juce::FileChooser chooser("Select Plugin Scan Folder",
                              juce::File::getSpecialLocation(juce::File::userHomeDirectory),
                              "*",
                              true,
                              false,
                              getWindowCenterTarget());

    if (! chooser.browseForDirectory())
        return;

    auto folder = chooser.getResult();

    if (! folder.isDirectory())
        return;

    appSettings.addPluginScanFolder(folder.getFullPathName());

    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::InfoIcon,
        "Plugin Scan Folder Added",
        "Added:\n" + folder.getFullPathName(),
        "OK",
        getWindowCenterTarget());
}

void MainView::showPluginScanFolders()
{
    auto folders = appSettings.getPluginScanFolders();

    if (folders.isEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon,
            "Plugin Scan Folders",
            "No plugin scan folders have been configured.",
            "OK",
            getWindowCenterTarget());
        return;
    }

    juce::String message = "Configured plugin scan folders:\n\n";

    for (int i = 0; i < folders.size(); ++i)
        message += folders[i] + "\n";

    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::InfoIcon,
        "Plugin Scan Folders",
        message.trimEnd(),
        "OK",
        getWindowCenterTarget());
}

void MainView::clearPluginScanFolders()
{
    if (appSettings.getPluginScanFolders().isEmpty())
        return;

    const bool confirmed = juce::AlertWindow::showOkCancelBox(
        juce::AlertWindow::WarningIcon,
        "Clear Plugin Scan Folders",
        "Remove all configured plugin scan folders?",
        "Clear All",
        "Cancel",
        getWindowCenterTarget());

    if (! confirmed)
        return;

    appSettings.setPluginScanFolders({});

    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::InfoIcon,
        "Plugin Scan Folders",
        "All plugin scan folders have been cleared.",
        "OK",
        getWindowCenterTarget());
}

bool MainView::tryRepairMissingPlugin(int tabIndex,
                                      const juce::String& pluginName,
                                      const juce::String& pluginStateBase64)
{
    auto& core = processor.getCore();

    // Build start directory from scan folders or app directory
    juce::File startDir = AppSettings::getAppDirectory();
    auto scanFolders = appSettings.getPluginScanFolders();

    if (! scanFolders.isEmpty())
        startDir = juce::File(scanFolders[0]);

    // Let user browse for the replacement file
    juce::FileChooser chooser("Locate Plugin: " + pluginName,
                              startDir,
                              "*.vst3;*.dll",
                              true,
                              false,
                              getWindowCenterTarget());

    if (! chooser.browseForFileToOpen())
        return false;

    auto replacementFile = chooser.getResult();

    if (! replacementFile.existsAsFile())
        return false;

    // Confirm with user
    const bool confirmed = juce::AlertWindow::showOkCancelBox(
        juce::AlertWindow::QuestionIcon,
        "Confirm Replacement Plugin",
        "Use this file as the replacement for:\n"
            + pluginName
            + "\n\nSelected:\n"
            + replacementFile.getFullPathName(),
        "Use Replacement",
        "Cancel",
        getWindowCenterTarget());

    if (! confirmed)
        return false;

    // Switch to the affected tab and load the replacement
    auto previousSelected = core.getSelectedTabIndex();
    core.setSelectedTabIndex(tabIndex);
    core.getTabModel().selectTab(tabIndex);

    if (! loadPluginFileIntoSelectedTabWithShellChoice(replacementFile))
    {
        core.setSelectedTabIndex(previousSelected);
        core.getTabModel().selectTab(previousSelected);
        return false;
    }

    // Restore plugin state if available
    if (pluginStateBase64.isNotEmpty())
    {
        juce::MemoryBlock state;
        if (state.fromBase64Encoding(pluginStateBase64))
            core.setMainSlotPluginState(state.getData(), static_cast<int>(state.getSize()));
    }

    core.refreshTabModel();
    core.getTabModel().selectTab(core.getSelectedTabIndex());
    refreshFromCore();
    repaint();

    return true;
}

void MainView::locateMissingPluginsNow()
{
    auto& core = processor.getCore();
    const auto& missing = core.getMissingPlugins();

    if (missing.isEmpty())
    {
        juce::AlertWindow::showMessageBoxAsync(
            juce::AlertWindow::InfoIcon,
            "Locate Missing Plugins",
            "There are no unresolved missing plugins.",
            "OK",
            getWindowCenterTarget());
        return;
    }

    juce::StringArray restored;
    juce::StringArray skipped;

    // Work on a copy so we can modify the live list as we go
    auto missingCopy = missing;

    for (int i = 0; i < missingCopy.size(); ++i)
    {
        const auto& entry = missingCopy.getReference(i);

        juce::String message;
        message << "Missing plugin " << (i + 1) << " of " << missingCopy.size() << ":\n\n";
        message << "Name: " << entry.pluginName << "\n";

        if (entry.pluginManufacturer.isNotEmpty())
            message << "Manufacturer: " << entry.pluginManufacturer << "\n";

        if (entry.pluginFormatName.isNotEmpty())
            message << "Format: " << entry.pluginFormatName << "\n";

        message << "\nWould you like to locate this plugin now?";

        const int action = juce::AlertWindow::showYesNoCancelBox(
            juce::AlertWindow::WarningIcon,
            "Repair Missing Plugin",
            message,
            "Locate",
            "Skip",
            "Cancel",
            getWindowCenterTarget());

        if (action == 0) // Cancel
        {
            skipped.add(entry.pluginName + " (cancelled)");
            break;
        }

        if (action == 2) // Skip
        {
            skipped.add(entry.pluginName);
            continue;
        }

        // Locate
        if (tryRepairMissingPlugin(entry.tabIndex,
                                   entry.pluginName,
                                   entry.pluginStateBase64))
        {
            restored.add(entry.pluginName);
            core.clearMissingPlugins(); // rebuilt on next load
        }
        else
        {
            skipped.add(entry.pluginName + " (not located)");
        }
    }

    if (restored.isEmpty() && skipped.isEmpty())
        return;

    // Build summary
    juce::String summary;

    if (! restored.isEmpty())
    {
        summary += "Restored:\n";
        for (auto& name : restored)
            summary += "  - " + name + "\n";
        summary += "\n";
    }

    if (! skipped.isEmpty())
    {
        summary += "Not repaired:\n";
        for (auto& name : skipped)
            summary += "  - " + name + "\n";
        summary += "\n";
    }

    if (! restored.isEmpty())
    {
        if (appSettings.getAutoSaveAfterPluginRepair())
        {
            summary += "Preset was saved automatically.";
            savePreset();

            juce::AlertWindow::showMessageBoxAsync(
                juce::AlertWindow::InfoIcon,
                "Plugin Repair Complete",
                summary.trimEnd(),
                "OK",
                getWindowCenterTarget());
            return;
        }

        summary += "Save the preset now to store the repaired plugin paths.";

        const bool saveNow = juce::AlertWindow::showOkCancelBox(
            juce::AlertWindow::InfoIcon,
            "Plugin Repair Complete",
            summary.trimEnd(),
            "Save Now",
            "Later",
            getWindowCenterTarget());

        if (saveNow)
            savePreset();

        return;
    }

    juce::AlertWindow::showMessageBoxAsync(
        juce::AlertWindow::InfoIcon,
        "Plugin Repair Complete",
        summary.trimEnd(),
        "OK",
        getWindowCenterTarget());
}

void MainView::showMidiOutputSettingsDialog()
{
    auto content =
        std::make_unique<
            MidiOutputSettingsDialogContent>(
                processor);

    const int dialogWidth =
        content->getWidth();

    const int dialogHeight =
        content->getHeight();

    juce::DialogWindow::LaunchOptions options;

    options.content.setOwned(
        content.release());

    options.dialogTitle =
        "MIDI Settings";

    options.dialogBackgroundColour =
        juce::Colour(0xFF4A4A4A);

    options.escapeKeyTriggersCloseButton =
        true;

    options.useNativeTitleBar = true;
    options.resizable = false;

    options.componentToCentreAround =
        getWindowCenterTarget();

    if (auto* window = options.launchAsync())
    {
        window->centreAroundComponent(
            getWindowCenterTarget(),
            dialogWidth,
            dialogHeight);
    }
}

void MainView::showPointerControlSettingsDialog()
{
    float currentTolerance = 30.0f;
    auto& core = processor.getCore();
    const int tabIndex = core.getSelectedTabIndex();

    if (juce::isPositiveAndBelow(tabIndex, core.getNumTabs()))
        currentTolerance = core.getTabPointerLaneTolerance(tabIndex);

    PointerSettingsDialogue::show(appSettings, currentTolerance, getWindowCenterTarget());
}
