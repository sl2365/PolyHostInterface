#include "AdvancedRoutingView.h"
#include "ButtonStyling.h"
#include "FeedbackModulePlacement.h"

namespace
{
    constexpr auto backgroundColour = 0xFF111A2A;
    constexpr auto canvasColour = 0xFF172338;
    constexpr auto nodeColour = 0xFF26364D;
    constexpr auto nodeBorderColour = 0xFF6B819E;
    constexpr auto inputNodeColour = 0xFF284B3A;
    constexpr auto inputNodeBorderColour = 0xFF4F8B68;
    constexpr auto effectNodeColour = 0xFF4B3726;
    constexpr auto effectNodeBorderColour = 0xFF96704A;
    constexpr auto outputNodeColour = 0xFF4A3040;
    constexpr auto outputNodeBorderColour = 0xFF98556F;
    constexpr auto inputPortColour = inputNodeBorderColour;
    constexpr auto outputPortColour = outputNodeBorderColour;
    constexpr auto cableColour = 0xFF3A7BD5;
    constexpr auto midiColour = 0xFFE67E22;
    constexpr auto feedbackColour = 0xFFDD6DF1;

    // Rotary geometry and neutral colours from Template v0.1.41.
    class FeedbackKnobLookAndFeel final : public juce::LookAndFeel_V4
    {
    public:
        void drawRotarySlider(juce::Graphics& g, int x, int y, int width, int height,
                              float position, float startAngle, float endAngle, juce::Slider& slider) override
        {
            const auto radius = static_cast<float>(juce::jmin(width, height)) * 0.40f + 2.0f;
            const auto centre = juce::Point<float>(static_cast<float>(x + width) * 0.5f,
                                                   static_cast<float>(y + height) * 0.5f);
            const auto angle = startAngle + position * (endAngle - startAngle);
            auto indicator = juce::Colour(feedbackColour);
            if (slider.isMouseOverOrDragging()) indicator = indicator.brighter(0.10f);
            const juce::PathStrokeType stroke(2.0f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded);
            juce::Path track;
            track.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, startAngle, endAngle, true);
            g.setColour(juce::Colour(0xff343940));
            g.strokePath(track, stroke);
            if (std::abs(angle - startAngle) > 0.0001f)
            {
                juce::Path fill;
                fill.addCentredArc(centre.x, centre.y, radius, radius, 0.0f, startAngle, angle, true);
                g.setColour(indicator);
                g.strokePath(fill, stroke);
            }
            g.setColour(juce::Colour(0xff2b3036));
            g.fillEllipse(centre.x - radius * 0.72f, centre.y - radius * 0.72f,
                          radius * 1.44f, radius * 1.44f);
            g.setColour(indicator);
            g.drawLine(centre.x, centre.y, centre.x + std::sin(angle) * radius * 0.58f,
                       centre.y - std::cos(angle) * radius * 0.58f, 2.0f);
        }
    };

    bool sameFeedbackConnection(const AdvancedRoutingConnection& a, const AdvancedRoutingConnection& b)
    {
        return a.feedback && b.feedback && a.type == b.type
            && a.sourceNodeId == b.sourceNodeId && a.destinationNodeId == b.destinationNodeId
            && a.sourceBusIndex == b.sourceBusIndex && a.destinationBusIndex == b.destinationBusIndex;
    }

}

class AdvancedRoutingView::Canvas::NodeControls final
    : public juce::Component
{
public:
    explicit NodeControls(AdvancedRoutingView& ownerIn)
        : owner(ownerIn),
          midiButton(ButtonStyling::defaultBackground(), 3.0f),
          bypassButton(ButtonStyling::Glyphs::activeTick(),
                       ButtonStyling::Glyphs::bypassCross(),
                       ButtonStyling::bypassActiveBackground(),
                       ButtonStyling::bypassInactiveBackground(),
                       3.0f,
                       12.5f,
                       0),
          soloButton(ButtonStyling::Glyphs::solo(),
                     ButtonStyling::Glyphs::solo(),
                     juce::Colour(0xFFB8860B),
                     ButtonStyling::defaultBackground(),
                     3.0f,
                     11.5f,
                     0)
    {
        setInterceptsMouseClicks(false, true);

        typeButton.setColour(juce::TextButton::textColourOffId,
                             juce::Colours::white);
        typeButton.setTooltip(ButtonStyling::Tooltips::viewTab());
        typeButton.setWantsKeyboardFocus(false);
        typeButton.onClick = [this]
        {
            if (owner.onSelectTab)
                owner.onSelectTab(entry.tabIndex);
        };
        addAndMakeVisible(typeButton);

        configureLabel(volumeLabel, "VOL", 8.0f,
                       juce::Colours::lightgrey);
        configureLabel(volumeValueLabel, "0", 8.0f,
                       juce::Colours::white);
        configureLabel(adjustLabel, "ADJ", 8.0f,
                       juce::Colours::lightgrey);
        configureLabel(adjustMethodValueLabel, "Global", 8.0f,
                       juce::Colours::white);
        addAndMakeVisible(volumeLabel);
        addAndMakeVisible(volumeValueLabel);
        addAndMakeVisible(adjustLabel);
        addAndMakeVisible(adjustMethodValueLabel);

        configureKnob(volumeSlider);
        volumeSlider.setRange(-12.0, 12.0, 0.1);
        volumeSlider.setDoubleClickReturnValue(true, 0.0);
        volumeSlider.setTooltip(
            "Set this tab's output volume from -12 dB to +12 dB\n"
            "Double-click to reset to 0 dB");
        volumeSlider.onValueChange = [this]
        {
            updateVolumeValueLabel();

            if (owner.onSetOutputGainDb)
            {
                owner.onSetOutputGainDb(
                    entry.tabIndex,
                    static_cast<float>(volumeSlider.getValue()));
            }
        };

        configureKnob(adjustMethodSlider);
        adjustMethodSlider.setRange(0.0, 2.0, 1.0);
        adjustMethodSlider.setDoubleClickReturnValue(true, 1.0);
        adjustMethodSlider.setMouseDragSensitivity(60);
        adjustMethodSlider.setVelocityBasedMode(false);
        adjustMethodSlider.setTooltip(
            "Set the Pointer Control adjustment method\n"
            "Left: Scroll  Centre: Global  Right: Drag\n"
            "Double-click to reset to Global");
        adjustMethodSlider.onValueChange = [this]
        {
            updateAdjustMethodValueLabel();

            if (owner.onSetPointerAdjustMethodOverride)
            {
                owner.onSetPointerAdjustMethodOverride(
                    entry.tabIndex,
                    knobValueToAdjustMethod(
                        adjustMethodSlider.getValue()));
            }
        };

        addAndMakeVisible(volumeSlider);
        addAndMakeVisible(adjustMethodSlider);
        addAndMakeVisible(midiButton);
        addAndMakeVisible(bypassButton);
        addAndMakeVisible(soloButton);

        midiButton.setTooltip(ButtonStyling::Tooltips::midiAssignments());
        bypassButton.setTooltip(ButtonStyling::Tooltips::toggleBypass());
        soloButton.setTooltip(ButtonStyling::Tooltips::toggleSolo());

        midiButton.onClick = [this]
        {
            if (owner.onShowMidiAssignments)
            {
                owner.onShowMidiAssignments(entry.tabIndex,
                                            &midiButton);
            }
        };

        bypassButton.onClick = [this]
        {
            if (owner.onToggleBypass)
                owner.onToggleBypass(entry.tabIndex);
        };

        soloButton.onClick = [this]
        {
            if (owner.onToggleSolo)
                owner.onToggleSolo(entry.tabIndex);
        };

        for (auto* button : { static_cast<juce::Button*>(&midiButton),
                              static_cast<juce::Button*>(&bypassButton),
                              static_cast<juce::Button*>(&soloButton) })
        {
            button->setWantsKeyboardFocus(false);
        }
    }

    ~NodeControls() override
    {
        volumeSlider.setLookAndFeel(nullptr);
        adjustMethodSlider.setLookAndFeel(nullptr);
    }

    void setNode(const NodeEntry& newEntry)
    {
        entry = newEntry;

        if (entry.kind == NodeKind::Synth)
        {
            typeButton.setButtonText(ButtonStyling::Labels::synth());
            typeButton.setColour(juce::TextButton::buttonColourId,
                                 juce::Colour(0xFF3A7BD5));
        }
        else
        {
            typeButton.setButtonText(ButtonStyling::Labels::fx());
            typeButton.setColour(juce::TextButton::buttonColourId,
                                 juce::Colour(0xFFE67E22));
        }

        midiButton.setTooltip(
            entry.midiAssignmentsTooltip.isNotEmpty()
                ? entry.midiAssignmentsTooltip
                : "MIDI Ch: None");

        bypassButton.setVisualState(! entry.isBypassed);
        soloButton.setVisualState(entry.isSoloed);

        volumeSlider.setValue(entry.outputGainDb,
                              juce::dontSendNotification);
        adjustMethodSlider.setValue(
            adjustMethodToKnobValue(
                entry.pointerAdjustMethodOverride),
            juce::dontSendNotification);
        updateVolumeValueLabel();
        updateAdjustMethodValueLabel();
        repaint();
    }

    const juce::String& getNodeId() const noexcept
    {
        return entry.id;
    }

    void resized() override
    {
        typeButton.setBounds(11, 5, 42, 19);

        volumeLabel.setBounds(4, 24, 31, 7);
        volumeSlider.setBounds(8, 31, 23, 23);
        volumeValueLabel.setBounds(4, 54, 31, 9);

        adjustLabel.setBounds(33, 24, 38, 7);
        adjustMethodSlider.setBounds(41, 31, 23, 23);
        adjustMethodValueLabel.setBounds(32, 54, 40, 9);

        midiButton.setBounds(74, 31, 26, 22);
        bypassButton.setBounds(104, 31, 26, 22);
        soloButton.setBounds(134, 31, 26, 22);
    }

private:
    class CompactKnobLookAndFeel final : public juce::LookAndFeel_V4
    {
    public:
        void drawRotarySlider(juce::Graphics& g,
                              int x,
                              int y,
                              int width,
                              int height,
                              float sliderPosition,
                              float rotaryStartAngle,
                              float rotaryEndAngle,
                              juce::Slider& slider) override
        {
            auto dialArea = juce::Rectangle<float>(
                static_cast<float>(x),
                static_cast<float>(y),
                static_cast<float>(width),
                static_cast<float>(height)).reduced(1.0f);
            const auto centre = dialArea.getCentre();
            const float radius = 0.5f
                * juce::jmin(dialArea.getWidth(),
                             dialArea.getHeight());
            const float angle = rotaryStartAngle
                + sliderPosition
                    * (rotaryEndAngle - rotaryStartAngle);
            const float opacity = slider.isEnabled() ? 1.0f
                                                      : 0.38f;

            const auto knobColour =
                ButtonStyling::resolveBackgroundColour(
                    ButtonStyling::defaultBackground(),
                    slider.isMouseOverOrDragging(),
                    slider.isMouseButtonDown(),
                    false);

            g.setColour(knobColour.withMultipliedAlpha(opacity));
            g.fillEllipse(dialArea);

            const auto borderColour =
                ButtonStyling::outlineColour()
                    .withAlpha(0.38f)
                    .withMultipliedAlpha(opacity);

            g.setColour(borderColour);
            g.drawEllipse(dialArea.reduced(0.5f), 1.0f);

            const auto pointerEnd = centre
                + juce::Point<float>(std::sin(angle),
                                     -std::cos(angle))
                    * (radius * 0.67f);

            g.drawLine(juce::Line<float>(centre, pointerEnd), 1.4f);
        }
    };

    static void configureLabel(juce::Label& label,
                               const juce::String& text,
                               float fontHeight,
                               juce::Colour colour)
    {
        label.setText(text, juce::dontSendNotification);
        label.setJustificationType(juce::Justification::centred);
        label.setColour(juce::Label::textColourId, colour);
        label.setFont(ButtonStyling::textFont(fontHeight, true));
        label.setInterceptsMouseClicks(false, false);
    }

    void configureKnob(juce::Slider& slider)
    {
        slider.setSliderStyle(
            juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle(juce::Slider::NoTextBox,
                               false,
                               0,
                               0);
        slider.setRotaryParameters(
            juce::MathConstants<float>::pi * 1.25f,
            juce::MathConstants<float>::pi * 2.75f,
            true);
        slider.setLookAndFeel(&knobLookAndFeel);
        slider.setWantsKeyboardFocus(false);
    }

    static double adjustMethodToKnobValue(int methodOverride)
    {
        switch (methodOverride)
        {
            case 1:  return 0.0;
            case 2:  return 2.0;
            case 0:
            default: return 1.0;
        }
    }

    static int knobValueToAdjustMethod(double knobValue)
    {
        switch (juce::jlimit(0,
                             2,
                             juce::roundToInt(knobValue)))
        {
            case 0:  return 1;
            case 2:  return 2;
            case 1:
            default: return 0;
        }
    }

    void updateVolumeValueLabel()
    {
        const double value = volumeSlider.getValue();
        const int wholeValue = juce::roundToInt(value);
        const bool isWholeValue =
            std::abs(value - static_cast<double>(wholeValue))
                < 0.001;
        juce::String displayValue =
            isWholeValue ? juce::String(wholeValue)
                         : juce::String(value, 1);

        if (value > 0.0)
            displayValue = "+" + displayValue;

        volumeValueLabel.setText(displayValue,
                                 juce::dontSendNotification);
    }

    void updateAdjustMethodValueLabel()
    {
        juce::String displayValue;

        switch (knobValueToAdjustMethod(
            adjustMethodSlider.getValue()))
        {
            case 1:  displayValue = "Scroll"; break;
            case 2:  displayValue = "Drag";   break;
            case 0:
            default: displayValue = "Global"; break;
        }

        adjustMethodValueLabel.setText(
            displayValue,
            juce::dontSendNotification);
    }

    AdvancedRoutingView& owner;
    NodeEntry entry;
    CompactKnobLookAndFeel knobLookAndFeel;
    ButtonStyling::TypeBadgeButton typeButton;
    juce::Label volumeLabel;
    juce::Slider volumeSlider;
    juce::Label volumeValueLabel;
    juce::Label adjustLabel;
    juce::Slider adjustMethodSlider;
    juce::Label adjustMethodValueLabel;
    ButtonStyling::MidiConnectorIconButton midiButton;
    ButtonStyling::StatusIconButton bypassButton;
    ButtonStyling::StatusIconButton soloButton;
};

class AdvancedRoutingView::Canvas::FeedbackControls final : public juce::Component
{
public:
    FeedbackControls(Canvas& canvasIn, int index, float gainDb)
        : canvas(canvasIn), connectionIndex(index)
    {
        setInterceptsMouseClicks(false, true);
        knob.setLookAndFeel(&lookAndFeel);
        knob.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        knob.setRange(-100.0, 0.0, 0.1);
        knob.setDoubleClickReturnValue(true, -100.0);
        knob.setWantsKeyboardFocus(false);
        knob.setTooltip("FEEDBACK GAIN | Adjust the returned signal level; double-click to mute");
        knob.setValue(gainDb, juce::dontSendNotification);
        knob.onValueChange = [this]
        {
            if (! juce::isPositiveAndBelow(connectionIndex, canvas.connectionEntries.size())) return;
            auto& connection = canvas.connectionEntries.getReference(connectionIndex);
            connection.feedbackGainDb = static_cast<float>(knob.getValue());
            if (canvas.owner.onSetFeedbackGain)
                canvas.owner.onSetFeedbackGain(connection, connection.feedbackGainDb);
            canvas.repaint();
        };
        addAndMakeVisible(knob);
    }
    ~FeedbackControls() override { knob.setLookAndFeel(nullptr); }
    int getConnectionIndex() const noexcept { return connectionIndex; }
    void resized() override { knob.setBounds((getWidth() - 62) / 2, 25, 62, 62); }
private:
    Canvas& canvas;
    int connectionIndex;
    FeedbackKnobLookAndFeel lookAndFeel;
    juce::Slider knob;
};

class AdvancedRoutingView::Canvas::DragOverlay final
    : public juce::Component
{
public:
    explicit DragOverlay(Canvas& ownerIn)
        : owner(ownerIn)
    {
        setInterceptsMouseClicks(false, false);
    }

    void paint(juce::Graphics& g) override
    {
        owner.paintDraggedNodeOverlay(g);
    }

private:
    Canvas& owner;
};

AdvancedRoutingView::Canvas::Canvas(AdvancedRoutingView& ownerIn)
    : owner(ownerIn),
      dragOverlay(std::make_unique<DragOverlay>(*this))
{
    setWantsKeyboardFocus(true);
    addChildComponent(dragOverlay.get());
    setSize(1800, 1200);
}

AdvancedRoutingView::Canvas::~Canvas() = default;

void AdvancedRoutingView::Canvas::resized()
{
    dragOverlay->setBounds(getLocalBounds());
}

void AdvancedRoutingView::Canvas::setModel(
    const juce::Array<NodeEntry>& nodes,
    const juce::Array<AdvancedRoutingConnection>& connections)
{
    nodeEntries = nodes;
    connectionEntries = connections;

    outputBusCount = 0;

    for (const auto& node : nodeEntries)
        if (node.kind == NodeKind::Output)
            ++outputBusCount;

    outputBusCount = juce::jmax(1, outputBusCount);

    auto hasPort = [](const NodeEntry& node,
                      int busIndex,
                      bool isInput,
                      AdvancedRoutingConnectionType type)
    {
        if (type == AdvancedRoutingConnectionType::Midi)
        {
            return busIndex == 0
                && (isInput ? node.acceptsMidi
                            : node.producesMidi);
        }

        const auto& ports = isInput ? node.inputPorts
                                    : node.outputPorts;

        if (ports.isEmpty())
            return busIndex == 0
                   && (isInput ? node.acceptsInput
                               : node.producesOutput);

        for (const auto& port : ports)
            if (port.busIndex == busIndex)
                return true;

        return false;
    };

    for (int connectionIndex = connectionEntries.size();
         --connectionIndex >= 0;)
    {
        const auto& connection =
            connectionEntries.getReference(connectionIndex);
        const int sourceIndex =
            findNodeIndex(connection.sourceNodeId);
        const int destinationIndex =
            findNodeIndex(connection.destinationNodeId);

        if (! juce::isPositiveAndBelow(sourceIndex,
                                       nodeEntries.size())
            || ! juce::isPositiveAndBelow(destinationIndex,
                                           nodeEntries.size())
            || ! hasPort(nodeEntries.getReference(sourceIndex),
                         connection.sourceBusIndex,
                         false,
                         connection.type)
            || ! hasPort(nodeEntries.getReference(destinationIndex),
                         connection.destinationBusIndex,
                         true,
                         connection.type))
        {
            connectionEntries.remove(connectionIndex);
        }
    }

    selectedConnectionIndex = -1;
    selectedNodeIndex = -1;
    hoveredConnectionIndex = -1;
    reconnectConnectionIndex = -1;
    reconnectEnd = ReconnectEnd::None;
    draggedNodeIndex = -1;
    hasValidDragPosition = false;
    dragOverlay->setVisible(false);

    appendFeedbackNodes();
    rebuildNodeControls();
    updateCanvasSizeFromNodes();
    repaint();
}

void AdvancedRoutingView::Canvas::updateNodeControlState(
    int tabIndex,
    bool isBypassed,
    bool isSoloed,
    bool isMutedBySolo,
    float outputGainDb,
    const juce::String& midiAssignmentsTooltip,
    int pointerAdjustMethodOverride)
{
    for (auto& node : nodeEntries)
    {
        if (node.tabIndex != tabIndex)
            continue;

        node.isBypassed = isBypassed;
        node.isSoloed = isSoloed;
        node.isMutedBySolo = isMutedBySolo;
        node.outputGainDb = outputGainDb;
        node.midiAssignmentsTooltip = midiAssignmentsTooltip;
        node.pointerAdjustMethodOverride =
            pointerAdjustMethodOverride;

        for (auto* controls : nodeControls)
        {
            if (controls != nullptr
                && controls->getNodeId() == node.id)
            {
                controls->setNode(node);
                break;
            }
        }

        repaint(getNodeBounds(node));
        return;
    }
}

void AdvancedRoutingView::Canvas::appendFeedbackNodes()
{
    for (int i = 0; i < connectionEntries.size(); ++i)
    {
        auto& connection = connectionEntries.getReference(i);
        if (! connection.feedback) continue;
        const auto source = getNodeBounds(nodeEntries.getReference(findNodeIndex(connection.sourceNodeId)));
        const auto destination = getNodeBounds(nodeEntries.getReference(findNodeIndex(connection.destinationNodeId)));
        NodeEntry node;
        node.kind = NodeKind::Feedback;
        node.feedbackConnectionIndex = i;
        node.label = "FEEDBACK";
        const auto preferred = connection.feedbackX >= 0 && connection.feedbackY >= 0
            ? juce::Point<int>(connection.feedbackX, connection.feedbackY)
            : juce::Point<int>((source.getCentreX() + destination.getCentreX() - feedbackWidth) / 2,
                               juce::jmax(source.getBottom(), destination.getBottom()) + 35);
        node.position = snapPositionToGrid(preferred);
        nodeEntries.add(node);
        const int index = nodeEntries.size() - 1;
        auto& placed = nodeEntries.getReference(index);
        const auto origin = placed.position;
        int bottom = 0;
        for (int j = 0; j < index; ++j)
            bottom = juce::jmax(bottom, getNodeBounds(nodeEntries.getReference(j)).getBottom());
        const auto fallback = snapPositionToGrid({ origin.x, bottom + moduleGap + gridSnapSize });
        const auto free = phi::findFeedbackModulePosition({ origin.x, origin.y }, gridSnapSize, fallback.y,
            [this, index](phi::FeedbackModulePosition candidate)
            {
                return isNodePositionOverlapping(index, { candidate.x, candidate.y });
            });
        placed.position = { free.x, free.y };
        if (connection.feedbackX != free.x || connection.feedbackY != free.y)
        {
            connection.feedbackX = free.x;
            connection.feedbackY = free.y;
            if (owner.onFeedbackMoved) owner.onFeedbackMoved(connection, placed.position, false);
        }
    }
}

int AdvancedRoutingView::Canvas::findFeedbackNodeIndex(const AdvancedRoutingConnection& connection) const
{
    if (! connection.feedback) return -1;
    for (int i = 0; i < nodeEntries.size(); ++i)
    {
        const auto& node = nodeEntries.getReference(i);
        if (node.kind == NodeKind::Feedback
            && juce::isPositiveAndBelow(node.feedbackConnectionIndex, connectionEntries.size())
            && sameFeedbackConnection(connection, connectionEntries.getReference(node.feedbackConnectionIndex)))
            return i;
    }
    return -1;
}

void AdvancedRoutingView::Canvas::rebuildNodeControls()
{
    nodeControls.clear();
    feedbackControls.clear();

    for (const auto& node : nodeEntries)
    {
        if (node.kind == NodeKind::Feedback)
        {
            auto* controls = feedbackControls.add(new FeedbackControls(*this, node.feedbackConnectionIndex,
                connectionEntries.getReference(node.feedbackConnectionIndex).feedbackGainDb));
            addAndMakeVisible(controls);
            continue;
        }
        if (node.kind != NodeKind::Synth
            && node.kind != NodeKind::Effect)
        {
            continue;
        }

        auto* controls = nodeControls.add(
            new NodeControls(owner));
        controls->setNode(node);
        addAndMakeVisible(controls);
    }

    updateNodeControlBounds();
}

void AdvancedRoutingView::Canvas::updateNodeControlBounds()
{
    for (auto* controls : feedbackControls)
        for (const auto& node : nodeEntries)
            if (node.kind == NodeKind::Feedback && node.feedbackConnectionIndex == controls->getConnectionIndex())
                controls->setBounds(getNodeBounds(node));
    for (auto* controls : nodeControls)
    {
        const int nodeIndex = findNodeIndex(
            controls->getNodeId());

        if (juce::isPositiveAndBelow(nodeIndex,
                                     nodeEntries.size()))
        {
            controls->setBounds(
                getNodeBounds(
                    nodeEntries.getReference(nodeIndex)));
        }
    }
}

void AdvancedRoutingView::Canvas::updateCanvasSizeFromNodes(
    bool allowShrink)
{
    int requiredWidth = minimumCanvasWidth;
    int requiredHeight = minimumCanvasHeight;

    for (const auto& node : nodeEntries)
    {
        const auto bounds = getNodeBounds(node);
        requiredWidth = juce::jmax(requiredWidth,
                                   bounds.getRight()
                                       + canvasContentPadding);
        requiredHeight = juce::jmax(requiredHeight,
                                    bounds.getBottom()
                                        + canvasContentPadding);
    }

    if (! allowShrink)
    {
        requiredWidth = juce::jmax(requiredWidth, getWidth());
        requiredHeight = juce::jmax(requiredHeight, getHeight());
    }

    if (getWidth() != requiredWidth
        || getHeight() != requiredHeight)
    {
        setSize(requiredWidth, requiredHeight);
    }
}

juce::Point<int> AdvancedRoutingView::Canvas::snapPositionToGrid(
    juce::Point<int> position)
{
    auto snapValue = [](int value)
    {
        return ((value + gridSnapSize / 2) / gridSnapSize)
               * gridSnapSize;
    };

    return {
        juce::jmax(minimumNodePosition, snapValue(position.x)),
        juce::jmax(minimumNodePosition, snapValue(position.y))
    };
}

juce::Point<int> AdvancedRoutingView::Canvas::constrainNodePosition(
    int movingNodeIndex,
    juce::Point<int> desiredPosition) const
{
    if (! juce::isPositiveAndBelow(movingNodeIndex,
                                   nodeEntries.size()))
    {
        return snapPositionToGrid(desiredPosition);
    }

    const auto& movingNode = nodeEntries.getReference(movingNodeIndex);
    const auto currentBounds = getNodeBounds(movingNode);
    const juce::Point<int> movingSize(currentBounds.getWidth(),
                                      currentBounds.getHeight());
    juce::Array<juce::Rectangle<int>> obstacles;
    bool outputModuleAdded = false;

    for (int i = 0; i < nodeEntries.size(); ++i)
    {
        const auto& node = nodeEntries.getReference(i);

        if (node.kind == NodeKind::Output)
        {
            if (movingNode.kind == NodeKind::Output
                || outputModuleAdded)
                continue;

            obstacles.add(getOutputModuleBounds());
            outputModuleAdded = true;
            continue;
        }

        if (i != movingNodeIndex)
            obstacles.add(getNodeBounds(node));
    }

    const auto position = snapPositionToGrid(desiredPosition);
    const juce::Rectangle<int> movingBounds(position, movingSize);
    auto bestPosition = position;
    int bestSnapDistance = moduleSnapDistance + 1;

    for (const auto& obstacle : obstacles)
    {
        const bool verticallyAligned =
            movingBounds.getBottom() > obstacle.getY()
            && movingBounds.getY() < obstacle.getBottom();

        if (verticallyAligned)
        {
            const int leftOfObstacle =
                snapPositionToGrid({
                    obstacle.getX() - moduleGap - movingSize.x,
                    position.y }).x;
            const int rightOfObstacle =
                snapPositionToGrid({
                    obstacle.getRight() + moduleGap,
                    position.y }).x;
            const int leftDistance =
                std::abs(position.x - leftOfObstacle);
            const int rightDistance =
                std::abs(position.x - rightOfObstacle);

            if (leftOfObstacle >= minimumNodePosition
                && leftDistance < bestSnapDistance)
            {
                const juce::Point<int> candidate(leftOfObstacle,
                                                 position.y);
                if (! isNodePositionOverlapping(movingNodeIndex,
                                                candidate))
                {
                    bestSnapDistance = leftDistance;
                    bestPosition = candidate;
                }
            }

            if (rightDistance < bestSnapDistance)
            {
                const juce::Point<int> candidate(rightOfObstacle,
                                                 position.y);
                if (! isNodePositionOverlapping(movingNodeIndex,
                                                candidate))
                {
                    bestSnapDistance = rightDistance;
                    bestPosition = candidate;
                }
            }
        }

        const bool horizontallyAligned =
            movingBounds.getRight() > obstacle.getX()
            && movingBounds.getX() < obstacle.getRight();

        if (horizontallyAligned)
        {
            const int aboveObstacle =
                snapPositionToGrid({
                    position.x,
                    obstacle.getY() - moduleGap - movingSize.y }).y;
            const int belowObstacle =
                snapPositionToGrid({
                    position.x,
                    obstacle.getBottom() + moduleGap }).y;
            const int aboveDistance =
                std::abs(position.y - aboveObstacle);
            const int belowDistance =
                std::abs(position.y - belowObstacle);

            if (aboveObstacle >= minimumNodePosition
                && aboveDistance < bestSnapDistance)
            {
                const juce::Point<int> candidate(position.x,
                                                 aboveObstacle);
                if (! isNodePositionOverlapping(movingNodeIndex,
                                                candidate))
                {
                    bestSnapDistance = aboveDistance;
                    bestPosition = candidate;
                }
            }

            if (belowDistance < bestSnapDistance)
            {
                const juce::Point<int> candidate(position.x,
                                                 belowObstacle);
                if (! isNodePositionOverlapping(movingNodeIndex,
                                                candidate))
                {
                    bestSnapDistance = belowDistance;
                    bestPosition = candidate;
                }
            }
        }
    }

    return bestPosition;
}

bool AdvancedRoutingView::Canvas::isNodePositionOverlapping(
    int movingNodeIndex,
    juce::Point<int> position) const
{
    if (! juce::isPositiveAndBelow(movingNodeIndex,
                                   nodeEntries.size()))
    {
        return false;
    }

    const auto& movingNode = nodeEntries.getReference(movingNodeIndex);
    const auto currentBounds = getNodeBounds(movingNode);
    const juce::Rectangle<int> movingBounds(
        position.x,
        position.y,
        currentBounds.getWidth(),
        currentBounds.getHeight());
    bool outputModuleChecked = false;

    for (int i = 0; i < nodeEntries.size(); ++i)
    {
        const auto& node = nodeEntries.getReference(i);

        if (node.kind == NodeKind::Output)
        {
            if (movingNode.kind == NodeKind::Output
                || outputModuleChecked)
            {
                continue;
            }

            outputModuleChecked = true;
            if (movingBounds.intersects(getOutputModuleBounds()))
                return true;

            continue;
        }

        if (i != movingNodeIndex
            && movingBounds.intersects(getNodeBounds(node)))
        {
            return true;
        }
    }

    return false;
}

juce::Rectangle<int>
AdvancedRoutingView::Canvas::getNodeBounds(const NodeEntry& node) const
{
    if (node.kind == NodeKind::Output)
        return getOutputModuleBounds();
    if (node.kind == NodeKind::Feedback)
        return { node.position.x, node.position.y, feedbackWidth, feedbackHeight };

    return { node.position.x,
             node.position.y,
             getNodeWidth(node),
             nodeHeight };
}

int AdvancedRoutingView::Canvas::getNodeWidth(
    const NodeEntry& node) const
{
    if (node.kind != NodeKind::Synth
        && node.kind != NodeKind::Effect)
    {
        return nodeWidth;
    }

    const int largestAuxiliaryPortRow =
        juce::jmax(countAuxiliaryPorts(node.inputPorts),
                   countAuxiliaryPorts(node.outputPorts));

    return juce::jmax(
        nodeWidth,
        (largestAuxiliaryPortRow + 1)
            * auxiliaryPortSpacing);
}

int AdvancedRoutingView::Canvas::getOutputModuleHeight() const noexcept
{
    return outputHeaderHeight
           + outputRowHeight * outputBusCount
           + outputBottomPadding;
}

juce::Rectangle<int>
AdvancedRoutingView::Canvas::getOutputModuleBounds() const
{
    const int anchorIndex = findOutputAnchorIndex();

    if (juce::isPositiveAndBelow(anchorIndex, nodeEntries.size()))
    {
        const auto position =
            nodeEntries.getReference(anchorIndex).position;
        return { position.x,
                 position.y,
                 outputModuleWidth,
                 getOutputModuleHeight() };
    }

    return {};
}

juce::Point<float>
AdvancedRoutingView::Canvas::getInputPort(
    const NodeEntry& node,
    int busIndex) const
{
    const auto bounds = getNodeBounds(node).toFloat();

    if (node.kind == NodeKind::Output
        && juce::isPositiveAndBelow(node.outputBusIndex,
                                    outputBusCount))
    {
        return {
            bounds.getX(),
            bounds.getY()
                + static_cast<float>(outputHeaderHeight)
                + (static_cast<float>(node.outputBusIndex) + 0.5f)
                    * static_cast<float>(outputRowHeight)
        };
    }

    const int auxiliaryPortCount =
        countAuxiliaryPorts(node.inputPorts);
    const int ordinal = findPortOrdinal(node.inputPorts,
                                        busIndex);

    if (busIndex != 0
        && ordinal >= 0
        && auxiliaryPortCount > 0)
    {
        const float spacing =
            bounds.getWidth()
            / static_cast<float>(auxiliaryPortCount + 1);
        return { bounds.getX()
                     + spacing * static_cast<float>(ordinal + 1),
                 bounds.getY() };
    }

    return { bounds.getX(), bounds.getCentreY() };
}

juce::Point<float>
AdvancedRoutingView::Canvas::getOutputPort(
    const NodeEntry& node,
    int busIndex) const
{
    const auto bounds = getNodeBounds(node).toFloat();

    const int auxiliaryPortCount =
        countAuxiliaryPorts(node.outputPorts);
    const int ordinal = findPortOrdinal(node.outputPorts,
                                        busIndex);

    if (busIndex != 0
        && ordinal >= 0
        && auxiliaryPortCount > 0)
    {
        const float spacing =
            bounds.getWidth()
            / static_cast<float>(auxiliaryPortCount + 1);
        return { bounds.getX()
                     + spacing * static_cast<float>(ordinal + 1),
                 bounds.getBottom() };
    }

    return { bounds.getRight(), bounds.getCentreY() };
}

juce::Point<float>
AdvancedRoutingView::Canvas::getMidiInputPort(
    const NodeEntry& node) const
{
    const auto bounds = getNodeBounds(node).toFloat();
    return { bounds.getX(), bounds.getY() + 11.0f };
}

juce::Point<float>
AdvancedRoutingView::Canvas::getMidiOutputPort(
    const NodeEntry& node) const
{
    const auto bounds = getNodeBounds(node).toFloat();
    return { bounds.getRight(), bounds.getY() + 11.0f };
}

juce::Point<float>
AdvancedRoutingView::Canvas::getInputPortDirection(
    const NodeEntry& node,
    int busIndex) const
{
    juce::ignoreUnused(node);
    return busIndex == 0 ? juce::Point<float> { -1.0f, 0.0f }
                         : juce::Point<float> { 0.0f, -1.0f };
}

juce::Point<float>
AdvancedRoutingView::Canvas::getOutputPortDirection(
    const NodeEntry& node,
    int busIndex) const
{
    juce::ignoreUnused(node);
    return busIndex == 0 ? juce::Point<float> { 1.0f, 0.0f }
                         : juce::Point<float> { 0.0f, 1.0f };
}

int AdvancedRoutingView::Canvas::findPortOrdinal(
    const juce::Array<NodeEntry::AudioPort>& ports,
    int busIndex)
{
    int ordinal = 0;

    for (const auto& port : ports)
    {
        if (port.busIndex == 0)
            continue;

        if (port.busIndex == busIndex)
            return ordinal;

        ++ordinal;
    }

    return -1;
}

int AdvancedRoutingView::Canvas::countAuxiliaryPorts(
    const juce::Array<NodeEntry::AudioPort>& ports)
{
    int count = 0;

    for (const auto& port : ports)
        if (port.busIndex != 0)
            ++count;

    return count;
}

int AdvancedRoutingView::Canvas::findNodeIndex(
    const juce::String& id) const
{
    for (int i = 0; i < nodeEntries.size(); ++i)
        if (nodeEntries.getReference(i).id == id)
            return i;

    return -1;
}

int AdvancedRoutingView::Canvas::findOutputAnchorIndex() const
{
    for (int i = 0; i < nodeEntries.size(); ++i)
    {
        const auto& node = nodeEntries.getReference(i);
        if (node.kind == NodeKind::Output
            && node.outputBusIndex == 0)
        {
            return i;
        }
    }

    for (int i = 0; i < nodeEntries.size(); ++i)
        if (nodeEntries.getReference(i).kind == NodeKind::Output)
            return i;

    return -1;
}

juce::Path AdvancedRoutingView::Canvas::makeCablePath(
    juce::Point<float> start,
    juce::Point<float> end,
    juce::Point<float> startDirection,
    juce::Point<float> endDirection)
{
    juce::Path path;
    const float controlDistance =
        juce::jmax(42.0f,
                   start.getDistanceFrom(end) * 0.36f);

    path.startNewSubPath(start);
    path.cubicTo(start.x
                     + startDirection.x * controlDistance,
                 start.y
                     + startDirection.y * controlDistance,
                 end.x
                     + endDirection.x * controlDistance,
                 end.y
                     + endDirection.y * controlDistance,
                 end.x,
                 end.y);
    return path;
}

juce::Path AdvancedRoutingView::Canvas::makeConnectionPath(
    const AdvancedRoutingConnection& connection) const
{
    const int sourceIndex = findNodeIndex(connection.sourceNodeId);
    const int destinationIndex =
        findNodeIndex(connection.destinationNodeId);

    if (! juce::isPositiveAndBelow(sourceIndex, nodeEntries.size())
        || ! juce::isPositiveAndBelow(destinationIndex,
                                      nodeEntries.size()))
    {
        return {};
    }

    const int feedbackNodeIndex = findFeedbackNodeIndex(connection);
    if (feedbackNodeIndex >= 0)
    {
        const auto& source = nodeEntries.getReference(sourceIndex);
        const auto& destination = nodeEntries.getReference(destinationIndex);
        const auto bounds = getNodeBounds(nodeEntries.getReference(feedbackNodeIndex)).toFloat();
        const juce::Point<float> input(bounds.getRight(), bounds.getCentreY());
        const juce::Point<float> output(bounds.getX(), bounds.getCentreY());
        auto path = makeCablePath(getOutputPort(source, connection.sourceBusIndex), input,
                                 getOutputPortDirection(source, connection.sourceBusIndex), { 1.0f, 0.0f });
        path.addPath(makeCablePath(output, getInputPort(destination, connection.destinationBusIndex),
                                   { -1.0f, 0.0f }, getInputPortDirection(destination, connection.destinationBusIndex)));
        return path;
    }

    return makeCablePath(
        connection.type == AdvancedRoutingConnectionType::Midi
            ? getMidiOutputPort(
                  nodeEntries.getReference(sourceIndex))
            : getOutputPort(
                  nodeEntries.getReference(sourceIndex),
                  connection.sourceBusIndex),
        connection.type == AdvancedRoutingConnectionType::Midi
            ? getMidiInputPort(
                  nodeEntries.getReference(destinationIndex))
            : getInputPort(
                  nodeEntries.getReference(destinationIndex),
                  connection.destinationBusIndex),
        connection.type == AdvancedRoutingConnectionType::Midi
            ? juce::Point<float> { 1.0f, 0.0f }
            : getOutputPortDirection(
                  nodeEntries.getReference(sourceIndex),
                  connection.sourceBusIndex),
        connection.type == AdvancedRoutingConnectionType::Midi
            ? juce::Point<float> { -1.0f, 0.0f }
            : getInputPortDirection(
                  nodeEntries.getReference(destinationIndex),
                  connection.destinationBusIndex));
}

int AdvancedRoutingView::Canvas::findNodeAt(
    juce::Point<float> position) const
{
    const int outputAnchorIndex = findOutputAnchorIndex();
    if (juce::isPositiveAndBelow(outputAnchorIndex,
                                 nodeEntries.size())
        && getOutputModuleBounds().toFloat().contains(position))
    {
        return outputAnchorIndex;
    }

    for (int i = nodeEntries.size(); --i >= 0;)
    {
        const auto& node = nodeEntries.getReference(i);
        if (node.kind != NodeKind::Output
            && getNodeBounds(node)
                .toFloat().contains(position))
        {
            return i;
        }
    }

    return -1;
}

AdvancedRoutingView::Canvas::PortHit
AdvancedRoutingView::Canvas::findInputPortAt(
    juce::Point<float> position) const
{
    for (int i = 0; i < nodeEntries.size(); ++i)
    {
        const auto& node = nodeEntries.getReference(i);

        if (node.acceptsMidi
            && getMidiInputPort(node)
                   .getDistanceFrom(position) <= 10.0f)
        {
            return { i,
                     0,
                     AdvancedRoutingConnectionType::Midi };
        }

        if (! node.acceptsInput)
            continue;

        if (node.kind == NodeKind::Output)
        {
            if (getInputPort(node, 0)
                    .getDistanceFrom(position) <= 9.0f)
            {
                return { i, 0 };
            }

            continue;
        }

        if (node.inputPorts.isEmpty())
        {
            if (getInputPort(node, 0)
                    .getDistanceFrom(position) <= 13.0f)
            {
                return { i, 0 };
            }

            continue;
        }

        for (const auto& port : node.inputPorts)
        {
            const float hitRadius =
                port.busIndex == 0 ? 13.0f : 9.0f;

            if (getInputPort(node, port.busIndex)
                    .getDistanceFrom(position) <= hitRadius)
            {
                return { i, port.busIndex };
            }
        }
    }

    return {};
}

AdvancedRoutingView::Canvas::PortHit
AdvancedRoutingView::Canvas::findOutputPortAt(
    juce::Point<float> position) const
{
    for (int i = 0; i < nodeEntries.size(); ++i)
    {
        const auto& node = nodeEntries.getReference(i);

        if (node.producesMidi
            && getMidiOutputPort(node)
                   .getDistanceFrom(position) <= 10.0f)
        {
            return { i,
                     0,
                     AdvancedRoutingConnectionType::Midi };
        }

        if (! node.producesOutput)
            continue;

        if (node.outputPorts.isEmpty())
        {
            if (getOutputPort(node, 0)
                    .getDistanceFrom(position) <= 13.0f)
            {
                return { i, 0 };
            }

            continue;
        }

        for (const auto& port : node.outputPorts)
        {
            const float hitRadius =
                port.busIndex == 0 ? 13.0f : 9.0f;

            if (getOutputPort(node, port.busIndex)
                    .getDistanceFrom(position) <= hitRadius)
            {
                return { i, port.busIndex };
            }
        }
    }

    return {};
}

int AdvancedRoutingView::Canvas::findConnectionAt(
    juce::Point<float> position) const
{
    for (int i = connectionEntries.size(); --i >= 0;)
    {
        const auto& connection = connectionEntries.getReference(i);
        const auto path = makeConnectionPath(connection);
        juce::Path hitPath;
        juce::PathStrokeType(10.0f).createStrokedPath(hitPath, path);


        if (hitPath.contains(position))
            return i;
    }

    return -1;
}

juce::Colour AdvancedRoutingView::Canvas::getCableBaseColour(
    AdvancedRoutingConnectionType type)
{
    return juce::Colour(
        type == AdvancedRoutingConnectionType::Midi
            ? midiColour
            : cableColour);
}

bool AdvancedRoutingView::Canvas::isConnectionAttachedToSelectedNode(
    const AdvancedRoutingConnection& connection) const
{
    if (! juce::isPositiveAndBelow(selectedNodeIndex,
                                   nodeEntries.size()))
    {
        return false;
    }

    const auto& selectedNode =
        nodeEntries.getReference(selectedNodeIndex);

    if (selectedNode.kind == NodeKind::Feedback)
        return juce::isPositiveAndBelow(selectedNode.feedbackConnectionIndex, connectionEntries.size())
            && sameFeedbackConnection(connection, connectionEntries.getReference(selectedNode.feedbackConnectionIndex));

    if (selectedNode.kind != NodeKind::Output)
    {
        return connection.sourceNodeId == selectedNode.id
               || connection.destinationNodeId == selectedNode.id;
    }

    const int destinationIndex =
        findNodeIndex(connection.destinationNodeId);
    return juce::isPositiveAndBelow(destinationIndex,
                                    nodeEntries.size())
           && nodeEntries.getReference(destinationIndex).kind
                  == NodeKind::Output;
}

void AdvancedRoutingView::Canvas::paintNode(
    juce::Graphics& g,
    const NodeEntry& node) const
{
    const auto bounds = getNodeBounds(node).toFloat();
    if (node.kind == NodeKind::Feedback)
    {
        g.setColour(juce::Colour(0xff302237));
        g.fillRoundedRectangle(bounds, 8.0f);
        g.setColour(juce::Colour(feedbackColour));
        g.drawRoundedRectangle(bounds, 8.0f, 1.5f);
        g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        g.drawText("FEEDBACK GAIN", bounds.withHeight(24.0f).toNearestInt(), juce::Justification::centred);
        g.setColour(juce::Colours::lightgrey);
        g.setFont(juce::Font(juce::FontOptions(12.0f)));
        const auto db = connectionEntries.getReference(node.feedbackConnectionIndex).feedbackGainDb;
        g.drawText(juce::String(db, 1) + " dB", bounds.withTop(bounds.getBottom() - 22.0f).toNearestInt(),
                   juce::Justification::centred);
        return;
    }
    juce::Colour fill(nodeColour);
    juce::Colour border(nodeBorderColour);

    if (node.kind == NodeKind::AudioInput)
    {
        fill = juce::Colour(inputNodeColour);
        border = juce::Colour(inputNodeBorderColour);
    }
    else if (node.kind == NodeKind::Effect)
    {
        fill = juce::Colour(effectNodeColour);
        border = juce::Colour(effectNodeBorderColour);
    }

    const bool isPluginNode =
        node.kind == NodeKind::Synth
        || node.kind == NodeKind::Effect;
    const bool isInactive =
        node.isMutedBySolo
        || (node.isBypassed && ! node.isSoloed);

    if (isPluginNode && node.needsAttention)
    {
        fill = juce::Colour(0xFF4A1F1F);
        border = juce::Colour(0xFFFF6B6B).withAlpha(0.80f);
    }
    else if (isPluginNode && isInactive)
    {
        fill = fill.darker(0.35f);
        border = border.withAlpha(0.55f);
    }

    g.setColour(fill);
    g.fillRoundedRectangle(bounds, 8.0f);
    g.setColour(border);
    g.drawRoundedRectangle(bounds, 8.0f, 1.5f);

    if (isPluginNode)
    {
        g.setColour(
            node.needsAttention
                ? juce::Colour(0xFFFF6B6B)
                : (isInactive
                       ? juce::Colours::lightgrey.withAlpha(0.65f)
                       : juce::Colours::white));
        g.setFont(juce::Font(
            juce::FontOptions(12.0f, juce::Font::bold)));
        g.drawFittedText(
            node.label,
            juce::Rectangle<float>(bounds.getX() + 57.0f,
                                   bounds.getY() + 5.0f,
                                   bounds.getWidth() - 61.0f,
                                   19.0f).toNearestInt(),
            juce::Justification::centredLeft,
            1);
    }
    else
    {
        auto textBounds = bounds.reduced(14.0f, 9.0f);
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(
            juce::FontOptions(15.0f, juce::Font::bold)));
        g.drawFittedText(
            node.label,
            textBounds.removeFromTop(24.0f).toNearestInt(),
            juce::Justification::centredLeft,
            1);

        g.setColour(juce::Colours::lightgrey);
        g.setFont(juce::Font(juce::FontOptions(11.5f)));
        g.drawFittedText(node.subtitle,
                         textBounds.toNearestInt(),
                         juce::Justification::centredLeft,
                         1);
    }

    if (node.acceptsInput)
    {
        g.setColour(juce::Colour(inputPortColour));

        auto drawInputPort = [&g, this, &node](int busIndex)
        {
            const auto port = getInputPort(node, busIndex);
            const float radius = busIndex == 0
                                     ? portRadius
                                     : auxiliaryPortRadius;
            g.fillEllipse(port.x - radius,
                          port.y - radius,
                          radius * 2.0f,
                          radius * 2.0f);
        };

        if (node.inputPorts.isEmpty())
            drawInputPort(0);
        else
            for (const auto& port : node.inputPorts)
                drawInputPort(port.busIndex);
    }

    if (node.producesOutput)
    {
        g.setColour(
            juce::Colour(node.kind == NodeKind::AudioInput
                             ? inputPortColour
                             : outputPortColour));

        auto drawOutputPort = [&g, this, &node](int busIndex)
        {
            const auto port = getOutputPort(node, busIndex);
            const float radius = busIndex == 0
                                     ? portRadius
                                     : auxiliaryPortRadius;
            g.fillEllipse(port.x - radius,
                          port.y - radius,
                          radius * 2.0f,
                          radius * 2.0f);
        };

        if (node.outputPorts.isEmpty())
            drawOutputPort(0);
        else
            for (const auto& port : node.outputPorts)
                drawOutputPort(port.busIndex);
    }

    g.setColour(juce::Colour(midiColour));

    if (node.acceptsMidi)
    {
        const auto port = getMidiInputPort(node);
        g.fillEllipse(port.x - midiPortRadius,
                      port.y - midiPortRadius,
                      midiPortRadius * 2.0f,
                      midiPortRadius * 2.0f);
    }

    if (node.producesMidi)
    {
        const auto port = getMidiOutputPort(node);
        g.fillEllipse(port.x - midiPortRadius,
                      port.y - midiPortRadius,
                      midiPortRadius * 2.0f,
                      midiPortRadius * 2.0f);
    }
}

void AdvancedRoutingView::Canvas::paintOutputModule(
    juce::Graphics& g) const
{
    const auto outputBounds = getOutputModuleBounds().toFloat();

    if (outputBounds.isEmpty())
        return;

    g.setColour(juce::Colour(outputNodeColour));
    g.fillRoundedRectangle(outputBounds, 8.0f);
    g.setColour(juce::Colour(outputNodeBorderColour));
    g.drawRoundedRectangle(outputBounds, 8.0f, 1.5f);

    g.setColour(juce::Colours::white);
    g.setFont(juce::Font(juce::FontOptions(13.5f,
                                           juce::Font::bold)));
    g.drawFittedText(
        "OUTPUTS",
        juce::Rectangle<float>(outputBounds.getX() + 14.0f,
                               outputBounds.getY() + 4.0f,
                               outputBounds.getWidth() - 28.0f,
                               24.0f).toNearestInt(),
        juce::Justification::centredLeft,
        1);

    g.setColour(
        juce::Colour(outputNodeBorderColour).withAlpha(0.45f));
    g.drawHorizontalLine(
        juce::roundToInt(outputBounds.getY()
                         + outputHeaderHeight),
        outputBounds.getX() + 10.0f,
        outputBounds.getRight() - 10.0f);

    for (int busIndex = 0;
         busIndex < outputBusCount;
         ++busIndex)
    {
        const NodeEntry* outputNode = nullptr;

        for (const auto& node : nodeEntries)
        {
            if (node.kind == NodeKind::Output
                && node.outputBusIndex == busIndex)
            {
                outputNode = &node;
                break;
            }
        }

        if (outputNode == nullptr)
            continue;

        const auto port = getInputPort(*outputNode, 0);
        g.setColour(
            outputNode->available
                ? juce::Colour(outputPortColour)
                : juce::Colour(outputNodeBorderColour)
                      .withAlpha(0.45f));
        g.fillEllipse(port.x - portRadius,
                      port.y - portRadius,
                      portRadius * 2.0f,
                      portRadius * 2.0f);

        g.setColour(
            outputNode->available
                ? (busIndex == 0
                       ? juce::Colours::white
                       : juce::Colours::lightgrey)
                : juce::Colour(outputNodeBorderColour)
                      .withAlpha(0.55f));
        g.setFont(juce::Font(
            juce::FontOptions(busIndex == 0 ? 11.5f : 10.5f,
                              busIndex == 0
                                  ? juce::Font::bold
                                  : juce::Font::plain)));
        g.drawFittedText(
            outputNode->label,
            juce::Rectangle<float>(
                outputBounds.getX() + 16.0f,
                port.y
                    - static_cast<float>(outputRowHeight) * 0.5f,
                outputBounds.getWidth() - 28.0f,
                static_cast<float>(outputRowHeight)).toNearestInt(),
            juce::Justification::centredLeft,
            1);

        if (busIndex < outputBusCount - 1)
        {
            g.setColour(
                juce::Colour(outputNodeBorderColour)
                    .withAlpha(0.16f));
            g.drawHorizontalLine(
                juce::roundToInt(port.y
                                 + outputRowHeight * 0.5f),
                outputBounds.getX() + 12.0f,
                outputBounds.getRight() - 10.0f);
        }
    }
}

void AdvancedRoutingView::Canvas::paintDraggedNodeOverlay(
    juce::Graphics& g)
{
    if (! juce::isPositiveAndBelow(draggedNodeIndex,
                                   nodeEntries.size()))
    {
        return;
    }

    const auto& draggedNode =
        nodeEntries.getReference(draggedNodeIndex);

    if (draggedNode.kind == NodeKind::Output)
        paintOutputModule(g);
    else
        paintNode(g, draggedNode);

    if (draggedNode.kind == NodeKind::Feedback)
    {
        for (auto* controls : feedbackControls)
        {
            if (controls->getConnectionIndex() != draggedNode.feedbackConnectionIndex) continue;
            juce::Graphics::ScopedSaveState savedState(g);
            g.addTransform(juce::AffineTransform::translation(static_cast<float>(controls->getX()),
                                                               static_cast<float>(controls->getY())));
            controls->paintEntireComponent(g, true);
            break;
        }
        return;
    }
    if (draggedNode.kind != NodeKind::Synth
        && draggedNode.kind != NodeKind::Effect)
    {
        return;
    }

    for (auto* controls : nodeControls)
    {
        if (controls->getNodeId() != draggedNode.id)
            continue;

        juce::Graphics::ScopedSaveState savedState(g);
        g.addTransform(juce::AffineTransform::translation(
            static_cast<float>(controls->getX()),
            static_cast<float>(controls->getY())));
        controls->paintEntireComponent(g, true);
        break;
    }
}

void AdvancedRoutingView::Canvas::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(canvasColour));

    const auto clip = g.getClipBounds();
    const int firstMinorX =
        (clip.getX() / gridSnapSize) * gridSnapSize;
    const int firstMinorY =
        (clip.getY() / gridSnapSize) * gridSnapSize;
    const int firstMajorX =
        (clip.getX() / majorGridSize) * majorGridSize;
    const int firstMajorY =
        (clip.getY() / majorGridSize) * majorGridSize;

    g.setColour(juce::Colour(0x0C6B819E));
    for (int x = firstMinorX;
         x <= clip.getRight();
         x += gridSnapSize)
    {
        g.drawVerticalLine(x,
                           static_cast<float>(clip.getY()),
                           static_cast<float>(clip.getBottom()));
    }
    for (int y = firstMinorY;
         y <= clip.getBottom();
         y += gridSnapSize)
    {
        g.drawHorizontalLine(y,
                             static_cast<float>(clip.getX()),
                             static_cast<float>(clip.getRight()));
    }

    g.setColour(juce::Colour(0x246B819E));
    for (int x = firstMajorX;
         x <= clip.getRight();
         x += majorGridSize)
    {
        g.drawVerticalLine(x,
                           static_cast<float>(clip.getY()),
                           static_cast<float>(clip.getBottom()));
    }
    for (int y = firstMajorY;
         y <= clip.getBottom();
         y += majorGridSize)
    {
        g.drawHorizontalLine(y,
                             static_cast<float>(clip.getX()),
                             static_cast<float>(clip.getRight()));
    }

    for (int i = 0; i < connectionEntries.size(); ++i)
    {
        if (i == reconnectConnectionIndex)
            continue;

        const auto& connection = connectionEntries.getReference(i);
        const bool isSelected =
            i == selectedConnectionIndex
            || isConnectionAttachedToSelectedNode(connection);
        const bool isHovered = i == hoveredConnectionIndex;
        auto colour = connection.feedback ? juce::Colour(feedbackColour) : getCableBaseColour(connection.type);
        float strokeWidth = 2.5f;

        if (isHovered)
        {
            colour = colour.brighter(0.22f);
            strokeWidth = 4.2f;
        }
        else if (isSelected)
        {
            strokeWidth = 3.8f;
        }
        else
        {
            colour = colour.darker(0.60f);
        }

        g.setColour(colour);
        const auto path = makeConnectionPath(connection);
        g.strokePath(path,
                     juce::PathStrokeType(
                         strokeWidth,
                         juce::PathStrokeType::curved,
                         juce::PathStrokeType::rounded));

    }

    if (juce::isPositiveAndBelow(cableSourceNodeIndex,
                                 nodeEntries.size()))
    {
        const auto& sourceNode =
            nodeEntries.getReference(cableSourceNodeIndex);
        const auto start =
            cableSourceType == AdvancedRoutingConnectionType::Midi
                ? getMidiOutputPort(sourceNode)
                : getOutputPort(sourceNode,
                                cableSourceBusIndex);
        g.setColour(getCableBaseColour(cableSourceType));
        g.strokePath(makeCablePath(
                         start,
                         cableEnd,
                         cableSourceType
                                 == AdvancedRoutingConnectionType::Midi
                             ? juce::Point<float> { 1.0f, 0.0f }
                             : getOutputPortDirection(
                                   sourceNode,
                                   cableSourceBusIndex),
                         { -1.0f, 0.0f }),
                     juce::PathStrokeType(3.0f,
                                          juce::PathStrokeType::curved,
                                          juce::PathStrokeType::rounded));
    }

    if (juce::isPositiveAndBelow(reconnectConnectionIndex,
                                 connectionEntries.size()))
    {
        const auto& connection =
            connectionEntries.getReference(reconnectConnectionIndex);
        const int sourceIndex = findNodeIndex(connection.sourceNodeId);
        const int destinationIndex =
            findNodeIndex(connection.destinationNodeId);

        if (juce::isPositiveAndBelow(sourceIndex, nodeEntries.size())
            && juce::isPositiveAndBelow(destinationIndex,
                                        nodeEntries.size()))
        {
            const auto& sourceNode =
                nodeEntries.getReference(sourceIndex);
            const auto& destinationNode =
                nodeEntries.getReference(destinationIndex);
            auto start = connection.type
                             == AdvancedRoutingConnectionType::Midi
                ? getMidiOutputPort(sourceNode)
                : getOutputPort(sourceNode,
                                connection.sourceBusIndex);
            auto end = connection.type
                           == AdvancedRoutingConnectionType::Midi
                ? getMidiInputPort(destinationNode)
                : getInputPort(destinationNode,
                               connection.destinationBusIndex);
            auto startDirection = connection.type
                                      == AdvancedRoutingConnectionType::Midi
                ? juce::Point<float> { 1.0f, 0.0f }
                : getOutputPortDirection(
                      sourceNode,
                      connection.sourceBusIndex);
            auto endDirection = connection.type
                                    == AdvancedRoutingConnectionType::Midi
                ? juce::Point<float> { -1.0f, 0.0f }
                : getInputPortDirection(
                      destinationNode,
                      connection.destinationBusIndex);

            if (reconnectEnd == ReconnectEnd::Source)
            {
                start = cableEnd;
                startDirection = { 1.0f, 0.0f };
            }
            else if (reconnectEnd == ReconnectEnd::Destination)
            {
                end = cableEnd;
                endDirection = { -1.0f, 0.0f };
            }

            g.setColour(connection.feedback ? juce::Colour(feedbackColour) : getCableBaseColour(connection.type));
            juce::Path preview;
            const int feedbackIndex = findFeedbackNodeIndex(connection);
            if (feedbackIndex >= 0)
            {
                const auto bounds = getNodeBounds(nodeEntries.getReference(feedbackIndex)).toFloat();
                preview = makeCablePath(start, { bounds.getRight(), bounds.getCentreY() }, startDirection, { 1.0f, 0.0f });
                preview.addPath(makeCablePath({ bounds.getX(), bounds.getCentreY() }, end, { -1.0f, 0.0f }, endDirection));
            }
            else
                preview = makeCablePath(start, end, startDirection, endDirection);
            g.strokePath(preview,
                         juce::PathStrokeType(
                             3.8f,
                             juce::PathStrokeType::curved,
                             juce::PathStrokeType::rounded));
        }
    }

    for (int nodeIndex = 0;
         nodeIndex < nodeEntries.size();
         ++nodeIndex)
    {
        const auto& node = nodeEntries.getReference(nodeIndex);

        if (node.kind == NodeKind::Output)
            continue;

        if (nodeIndex != draggedNodeIndex)
            paintNode(g, node);
    }

    paintOutputModule(g);
}

void AdvancedRoutingView::Canvas::mouseMove(
    const juce::MouseEvent& event)
{
    auto describePort = [this](const PortHit& hit,
                               bool isOutput) -> juce::String
    {
        if (! hit.isValid()
            || ! juce::isPositiveAndBelow(hit.nodeIndex,
                                          nodeEntries.size()))
        {
            return {};
        }

        const auto& node = nodeEntries.getReference(hit.nodeIndex);

        if (hit.type == AdvancedRoutingConnectionType::Midi)
        {
            return isOutput
                ? "MIDI output - drag to an orange MIDI input"
                : "MIDI input - accepts an orange MIDI cable";
        }

        if (node.kind == NodeKind::AudioInput)
            return "Audio input - drag from this output";

        if (node.kind == NodeKind::Output)
            return node.label + " - connect to this output bus";

        const auto& ports = isOutput ? node.outputPorts
                                     : node.inputPorts;

        for (const auto& port : ports)
        {
            if (port.busIndex != hit.busIndex)
                continue;

            juce::String description =
                isOutput ? "Output: " : "Input: ";
            description += port.name;
            description += " (" + juce::String(port.channelCount)
                           + (port.channelCount == 1
                                  ? " channel)"
                                  : " channels)");
            return description;
        }

        return {};
    };

    const auto outputPort = findOutputPortAt(event.position);
    const auto inputPort = findInputPortAt(event.position);

    if (outputPort.isValid())
        setTooltip(describePort(outputPort, true));
    else if (inputPort.isValid())
        setTooltip(describePort(inputPort, false));
    else
        setTooltip({});

    const int newHoveredConnectionIndex =
        findNodeAt(event.position) >= 0
            ? -1
            : findConnectionAt(event.position);

    if (! outputPort.isValid() && ! inputPort.isValid()
        && juce::isPositiveAndBelow(newHoveredConnectionIndex, connectionEntries.size())
        && connectionEntries.getReference(newHoveredConnectionIndex).feedback)
        setTooltip("Feedback return | Adjust gain on module; right-click cable to remove");

    if (hoveredConnectionIndex != newHoveredConnectionIndex)
    {
        hoveredConnectionIndex = newHoveredConnectionIndex;
        repaint();
    }
}

void AdvancedRoutingView::Canvas::mouseExit(
    const juce::MouseEvent& event)
{
    juce::ignoreUnused(event);
    setTooltip({});

    if (hoveredConnectionIndex >= 0)
    {
        hoveredConnectionIndex = -1;
        repaint();
    }
}

void AdvancedRoutingView::Canvas::mouseDown(
    const juce::MouseEvent& event)
{
    grabKeyboardFocus();
    const auto position = event.position;
    const int nodeIndexAtPosition = findNodeAt(position);
    const int connectionIndex = findConnectionAt(position);

    if (event.mods.isPopupMenu())
    {
        if (juce::isPositiveAndBelow(nodeIndexAtPosition,
                                     nodeEntries.size()))
        {
            const auto& node =
                nodeEntries.getReference(nodeIndexAtPosition);

            if (node.kind == NodeKind::Feedback)
            {
                selectedConnectionIndex = node.feedbackConnectionIndex;
                selectedNodeIndex = -1;
                removeSelectedConnection();
                return;
            }
            if (node.kind == NodeKind::Synth
                || node.kind == NodeKind::Effect)
            {
                selectedConnectionIndex = -1;
                selectedNodeIndex = nodeIndexAtPosition;
                hoveredConnectionIndex = -1;
                repaint();

                constexpr int infoItemId = 1;
                constexpr int closeItemId = 2;
                juce::PopupMenu menu;
                menu.addItem(infoItemId, "Info");
                menu.addSeparator();
                menu.addItem(closeItemId, "Close");

                const int tabIndex = node.tabIndex;
                const auto screenPosition =
                    event.getScreenPosition();
                juce::Component::SafePointer<Canvas> safeCanvas(this);

                menu.showMenuAsync(
                    juce::PopupMenu::Options()
                        .withTargetScreenArea(
                            { screenPosition.x,
                              screenPosition.y,
                              1,
                              1 }),
                    [safeCanvas,
                     tabIndex,
                     infoItemId,
                     closeItemId](int selectedItemId)
                    {
                        if (safeCanvas == nullptr)
                            return;

                        if (selectedItemId == infoItemId)
                        {
                            if (safeCanvas->owner.onShowPluginInfo)
                            {
                                safeCanvas->owner.onShowPluginInfo(
                                    tabIndex,
                                    safeCanvas.getComponent());
                            }
                        }
                        else if (selectedItemId == closeItemId)
                        {
                            if (safeCanvas->owner.onCloseTab)
                                safeCanvas->owner.onCloseTab(tabIndex);
                        }
                    });
            }
        }
        else if (juce::isPositiveAndBelow(connectionIndex,
                                          connectionEntries.size()))
        {
            const auto connection =
                connectionEntries.getReference(connectionIndex);
            if (owner.onRemoveConnection)
                owner.onRemoveConnection(connection.sourceNodeId,
                                         connection.sourceBusIndex,
                                         connection.destinationNodeId,
                                         connection.destinationBusIndex,
                                         connection.type);
        }
        return;
    }

    const auto outputPort = findOutputPortAt(position);
    cableSourceNodeIndex =
        outputPort.isValid()
        && (nodeIndexAtPosition < 0
            || outputPort.nodeIndex == nodeIndexAtPosition)
            ? outputPort.nodeIndex
            : -1;
    cableSourceBusIndex = outputPort.busIndex;
    cableSourceType = outputPort.type;

    if (cableSourceNodeIndex >= 0)
    {
        selectedConnectionIndex = -1;
        selectedNodeIndex = -1;
        hoveredConnectionIndex = -1;
        cableEnd = position;
        repaint();
        return;
    }

    if (nodeIndexAtPosition >= 0)
    {
        draggedNodeIndex = nodeIndexAtPosition;
        selectedConnectionIndex = nodeEntries.getReference(draggedNodeIndex).feedbackConnectionIndex;
        selectedNodeIndex = draggedNodeIndex;
        hoveredConnectionIndex = -1;
        const auto& node = nodeEntries.getReference(draggedNodeIndex);
        dragOffset = position.toInt()
                     - getNodeBounds(node).getPosition();
        dragStartPosition = node.position;
        lastValidDragPosition = node.position;
        hasValidDragPosition = ! isNodePositionOverlapping(
            draggedNodeIndex,
            node.position);
        dragOverlay->setVisible(true);
        dragOverlay->toFront(false);
        dragOverlay->repaint();
        repaint();
        return;
    }

    if (juce::isPositiveAndBelow(connectionIndex,
                                 connectionEntries.size()))
    {
        const auto& connection =
            connectionEntries.getReference(connectionIndex);
        const int sourceIndex = findNodeIndex(connection.sourceNodeId);
        const int destinationIndex =
            findNodeIndex(connection.destinationNodeId);

        if (juce::isPositiveAndBelow(sourceIndex, nodeEntries.size())
            && juce::isPositiveAndBelow(destinationIndex,
                                        nodeEntries.size()))
        {
            const auto sourcePosition =
                connection.type
                        == AdvancedRoutingConnectionType::Midi
                    ? getMidiOutputPort(
                          nodeEntries.getReference(sourceIndex))
                    : getOutputPort(
                          nodeEntries.getReference(sourceIndex),
                          connection.sourceBusIndex);
            const auto destinationPosition =
                connection.type
                        == AdvancedRoutingConnectionType::Midi
                    ? getMidiInputPort(
                          nodeEntries.getReference(destinationIndex))
                    : getInputPort(
                          nodeEntries.getReference(destinationIndex),
                          connection.destinationBusIndex);

            reconnectConnectionIndex = connectionIndex;
            reconnectEnd =
                position.getDistanceFrom(sourcePosition)
                        <= position.getDistanceFrom(destinationPosition)
                    ? ReconnectEnd::Source
                    : ReconnectEnd::Destination;
            const int feedbackIndex = findFeedbackNodeIndex(connection);
            if (feedbackIndex >= 0)
            {
                const auto bounds = getNodeBounds(nodeEntries.getReference(feedbackIndex)).toFloat();
                const auto sourcePath = makeCablePath(sourcePosition, { bounds.getRight(), bounds.getCentreY() },
                    getOutputPortDirection(nodeEntries.getReference(sourceIndex), connection.sourceBusIndex), { 1.0f, 0.0f });
                const auto destPath = makeCablePath({ bounds.getX(), bounds.getCentreY() }, destinationPosition,
                    { -1.0f, 0.0f }, getInputPortDirection(nodeEntries.getReference(destinationIndex), connection.destinationBusIndex));
                juce::Point<float> nearSource, nearDest;
                sourcePath.getNearestPoint(position, nearSource);
                destPath.getNearestPoint(position, nearDest);
                reconnectEnd = position.getDistanceFrom(nearSource) <= position.getDistanceFrom(nearDest)
                    ? ReconnectEnd::Source : ReconnectEnd::Destination;
            }
            cableEnd = reconnectEnd == ReconnectEnd::Source
                           ? sourcePosition
                           : destinationPosition;
            selectedConnectionIndex = connectionIndex;
            selectedNodeIndex = -1;
            hoveredConnectionIndex = -1;
            repaint();
            return;
        }
    }

    selectedConnectionIndex = -1;
    selectedNodeIndex = -1;
    hoveredConnectionIndex = -1;

    repaint();
}

void AdvancedRoutingView::Canvas::mouseDrag(
    const juce::MouseEvent& event)
{
    if (reconnectEnd != ReconnectEnd::None)
    {
        cableEnd = event.position;
        hoveredConnectionIndex = -1;
        repaint();
        return;
    }

    if (cableSourceNodeIndex >= 0)
    {
        hoveredConnectionIndex = -1;
        cableEnd = event.position;
        repaint();
        return;
    }

    if (! juce::isPositiveAndBelow(draggedNodeIndex,
                                   nodeEntries.size()))
    {
        return;
    }

    auto& node = nodeEntries.getReference(draggedNodeIndex);
    hoveredConnectionIndex = -1;
    const auto requestedPosition =
        event.position.toInt() - dragOffset;
    const auto newPosition = snapPositionToGrid(
        requestedPosition);
    const auto snappedPosition = constrainNodePosition(
        draggedNodeIndex,
        newPosition);
    const bool snappedPositionIsValid =
        ! isNodePositionOverlapping(draggedNodeIndex,
                                    snappedPosition);

    bool hasFeedbackModule = false;
    for (const auto& entry : nodeEntries)
        if (entry.kind == NodeKind::Feedback) { hasFeedbackModule = true; break; }
    const auto displayPosition = hasFeedbackModule
        ? (snappedPositionIsValid ? snappedPosition : lastValidDragPosition)
        : newPosition;
    if (node.kind == NodeKind::Output)
    {
        for (auto& outputNode : nodeEntries)
            if (outputNode.kind == NodeKind::Output)
                outputNode.position = displayPosition;
    }
    else
    {
        node.position = displayPosition;
    }

    if (snappedPositionIsValid)
    {
        lastValidDragPosition = snappedPosition;
        hasValidDragPosition = true;
    }

    updateNodeControlBounds();
    updateCanvasSizeFromNodes(false);
    dragOverlay->repaint();
    repaint();
}

void AdvancedRoutingView::Canvas::mouseUp(
    const juce::MouseEvent& event)
{
    if (reconnectEnd != ReconnectEnd::None
        && juce::isPositiveAndBelow(reconnectConnectionIndex,
                                    connectionEntries.size()))
    {
        const auto oldConnection =
            connectionEntries.getReference(reconnectConnectionIndex);
        const auto endBeingMoved = reconnectEnd;
        PortHit target;

        if (endBeingMoved == ReconnectEnd::Source)
            target = findOutputPortAt(event.position);
        else
            target = findInputPortAt(event.position);

        reconnectConnectionIndex = -1;
        reconnectEnd = ReconnectEnd::None;

        if (target.isValid()
            && target.type == oldConnection.type
            && juce::isPositiveAndBelow(target.nodeIndex,
                                        nodeEntries.size())
            && owner.onReconnectConnection)
        {
            juce::String errorMessage;
            const auto& targetNode =
                nodeEntries.getReference(target.nodeIndex);
            const auto newSourceNodeId =
                endBeingMoved == ReconnectEnd::Source
                    ? targetNode.id
                    : oldConnection.sourceNodeId;
            const int newSourceBusIndex =
                endBeingMoved == ReconnectEnd::Source
                    ? target.busIndex
                    : oldConnection.sourceBusIndex;
            const auto newDestinationNodeId =
                endBeingMoved == ReconnectEnd::Destination
                    ? targetNode.id
                    : oldConnection.destinationNodeId;
            const int newDestinationBusIndex =
                endBeingMoved == ReconnectEnd::Destination
                    ? target.busIndex
                    : oldConnection.destinationBusIndex;

            if (! owner.onReconnectConnection(
                    oldConnection.sourceNodeId,
                    oldConnection.sourceBusIndex,
                    oldConnection.destinationNodeId,
                    oldConnection.destinationBusIndex,
                    newSourceNodeId,
                    newSourceBusIndex,
                    newDestinationNodeId,
                    newDestinationBusIndex,
                    oldConnection.type,
                    errorMessage)
                && errorMessage.isNotEmpty()
                && owner.onStatusMessage)
            {
                owner.onStatusMessage(errorMessage);
            }
        }

        repaint();
        return;
    }

    if (cableSourceNodeIndex >= 0)
    {
        const auto destinationPort =
            findInputPortAt(event.position);

        if (destinationPort.isValid()
            && destinationPort.type == cableSourceType
            && juce::isPositiveAndBelow(
                destinationPort.nodeIndex,
                nodeEntries.size())
            && destinationPort.nodeIndex != cableSourceNodeIndex
            && owner.onAddConnection)
        {
            juce::String errorMessage;
            const auto& source =
                nodeEntries.getReference(cableSourceNodeIndex);
            const auto& destination =
                nodeEntries.getReference(destinationPort.nodeIndex);

            if (! owner.onAddConnection(source.id,
                                        cableSourceBusIndex,
                                        destination.id,
                                        destinationPort.busIndex,
                                        cableSourceType,
                                        errorMessage)
                && errorMessage.isNotEmpty()
                && owner.onStatusMessage)
            {
                owner.onStatusMessage(errorMessage);
            }
        }

        cableSourceNodeIndex = -1;
        cableSourceBusIndex = 0;
        cableSourceType =
            AdvancedRoutingConnectionType::Audio;
        repaint();
    }

    if (juce::isPositiveAndBelow(draggedNodeIndex,
                                 nodeEntries.size()))
    {
        auto& node = nodeEntries.getReference(draggedNodeIndex);
        const auto snappedDropPosition = node.position == dragStartPosition
            ? dragStartPosition
            : constrainNodePosition(draggedNodeIndex, node.position);
        const bool snappedDropPositionIsValid =
            ! isNodePositionOverlapping(draggedNodeIndex,
                                        snappedDropPosition);
        const auto finalPosition =
            snappedDropPositionIsValid
                ? snappedDropPosition
                : (hasValidDragPosition
                       ? lastValidDragPosition
                       : dragStartPosition);

        if (node.kind == NodeKind::Output)
        {
            for (auto& outputNode : nodeEntries)
                if (outputNode.kind == NodeKind::Output)
                    outputNode.position = finalPosition;
        }
        else
        {
            node.position = finalPosition;
        }

        const auto movedNodeId = node.id;
        const auto movedNodePosition = node.position;

        updateNodeControlBounds();
        updateCanvasSizeFromNodes();
        draggedNodeIndex = -1;
        hasValidDragPosition = false;
        dragOverlay->setVisible(false);
        repaint();

        if (node.kind == NodeKind::Feedback)
        {
            auto& connection = connectionEntries.getReference(node.feedbackConnectionIndex);
            connection.feedbackX = movedNodePosition.x;
            connection.feedbackY = movedNodePosition.y;
            if (owner.onFeedbackMoved) owner.onFeedbackMoved(connection, movedNodePosition, true);
        }
        else if (owner.onNodeMoved)
            owner.onNodeMoved(movedNodeId, movedNodePosition);

        return;
    }

    draggedNodeIndex = -1;
    hasValidDragPosition = false;
    dragOverlay->setVisible(false);
}

void AdvancedRoutingView::Canvas::removeSelectedConnection()
{
    if (! juce::isPositiveAndBelow(selectedConnectionIndex,
                                   connectionEntries.size()))
    {
        return;
    }

    const auto connection =
        connectionEntries.getReference(selectedConnectionIndex);
    selectedConnectionIndex = -1;

    if (owner.onRemoveConnection)
        owner.onRemoveConnection(connection.sourceNodeId,
                                 connection.sourceBusIndex,
                                 connection.destinationNodeId,
                                 connection.destinationBusIndex,
                                 connection.type);
}

bool AdvancedRoutingView::Canvas::keyPressed(
    const juce::KeyPress& key)
{
    if (key == juce::KeyPress::deleteKey
        || key == juce::KeyPress::backspaceKey)
    {
        removeSelectedConnection();
        return true;
    }

    return false;
}

AdvancedRoutingView::AdvancedRoutingView()
    : canvas(*this)
{
    titleLabel.setText("Advanced Routing",
                       juce::dontSendNotification);
    titleLabel.setJustificationType(juce::Justification::centredLeft);
    titleLabel.setFont(juce::Font(juce::FontOptions(22.0f,
                                                   juce::Font::bold)));
    titleLabel.setColour(juce::Label::textColourId,
                         juce::Colours::white);
    addAndMakeVisible(titleLabel);

    helpLabel.setText(
        "Blue = audio; orange = MIDI; purple = feedback. Drag an output dot to an input; drag a cable to reconnect.\n"
        "Right-click cables to remove; drag feedback modules by their heading. Right-click plugins for Info/Close.",
        juce::dontSendNotification);
    helpLabel.setJustificationType(juce::Justification::centredLeft);
    helpLabel.setColour(juce::Label::textColourId,
                        juce::Colours::lightgrey);
    helpLabel.setFont(juce::Font(juce::FontOptions(13.0f)));
    addAndMakeVisible(helpLabel);

    simpleButton.onClick = [this]
    {
        if (onShowSimple)
            onShowSimple();
    };
    addAndMakeVisible(simpleButton);

    undoDeleteButton.setEnabled(false);
    undoDeleteButton.setTooltip(
        "Restore the most recently deleted tab");
    undoDeleteButton.onClick = [this]
    {
        if (onUndoDelete)
            onUndoDelete();
    };
    addAndMakeVisible(undoDeleteButton);

    autoLayoutButton.onClick = [this]
    {
        if (onAutoLayout)
            onAutoLayout();
    };
    addAndMakeVisible(autoLayoutButton);

    clearButton.onClick = [this]
    {
        juce::Component::SafePointer<AdvancedRoutingView> safeThis(
            this);

        juce::AlertWindow::showOkCancelBox(
            juce::AlertWindow::QuestionIcon,
            "Clear Advanced Routing",
            "Remove every cable from the Advanced routing graph?",
            "Clear",
            "Cancel",
            this,
            juce::ModalCallbackFunction::create(
                [safeThis](int result)
                {
                    if (result != 0
                        && safeThis != nullptr
                        && safeThis->onClearConnections)
                    {
                        safeThis->onClearConnections();
                    }
                }));
    };
    addAndMakeVisible(clearButton);

    viewport.setViewedComponent(&canvas, false);
    viewport.setScrollBarsShown(true, true);
    viewport.setSingleStepSizes(24, 24);
    addAndMakeVisible(viewport);
}

void AdvancedRoutingView::setModel(
    const juce::Array<NodeEntry>& nodes,
    const juce::Array<AdvancedRoutingConnection>& connections)
{
    canvas.setModel(nodes, connections);
}

void AdvancedRoutingView::updateNodeControlState(
    int tabIndex,
    bool isBypassed,
    bool isSoloed,
    bool isMutedBySolo,
    float outputGainDb,
    const juce::String& midiAssignmentsTooltip,
    int pointerAdjustMethodOverride)
{
    canvas.updateNodeControlState(
        tabIndex,
        isBypassed,
        isSoloed,
        isMutedBySolo,
        outputGainDb,
        midiAssignmentsTooltip,
        pointerAdjustMethodOverride);
}

void AdvancedRoutingView::setDeleteUndoAvailable(
    bool shouldBeAvailable)
{
    undoDeleteButton.setEnabled(shouldBeAvailable);
}

void AdvancedRoutingView::paint(juce::Graphics& g)
{
    g.fillAll(juce::Colour(backgroundColour));
}

void AdvancedRoutingView::resized()
{
    auto area = getLocalBounds().reduced(14);
    auto header = area.removeFromTop(36);
    titleLabel.setBounds(header.removeFromLeft(250));

    clearButton.setBounds(header.removeFromRight(104).reduced(2));
    header.removeFromRight(6);
    autoLayoutButton.setBounds(header.removeFromRight(94).reduced(2));
    header.removeFromRight(6);
    undoDeleteButton.setBounds(header.removeFromRight(70).reduced(2));
    header.removeFromRight(6);
    simpleButton.setBounds(header.removeFromRight(80).reduced(2));

    helpLabel.setBounds(area.removeFromTop(38));
    area.removeFromTop(6);
    viewport.setBounds(area);
}
