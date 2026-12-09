#pragma once

#include <JuceHeader.h>
#include <functional>
#include <memory>
#include <vector>
#include "SessionManager.h"
#include "TabModel.h"
#include "SlotModel.h"
#include "BypassTransition.h"
#include "FeedbackReturn.h"

class PluginCore : private juce::AudioProcessorListener
{
public:
    PluginCore();
    ~PluginCore();

    void prepareToPlay(double sampleRate, int samplesPerBlock);
    void releaseResources();
    void processBlock(juce::AudioBuffer<float>& buffer,
                      juce::MidiBuffer& midiMessages,
                      juce::AudioPlayHead* playHead);
    const juce::AudioBuffer<float>& getAuxOutputBuffer(int auxIndex) const;

    const juce::String getSessionName() const;
    void setSessionName(const juce::String& newName);

    bool isDirty() const;
    bool hasAnyLoadedPlugin() const;
    void markDirty();
    void markClean();

    juce::String getStatusText() const;
    void setStatusText(const juce::String& newStatusText);

    SessionDocument& getSessionDocument();
    TabModel& getTabModel();

    int getNumTabs() const;
    int getSelectedTabIndex() const;
    void setSelectedTabIndex(int newIndex);
    bool addTab(const juce::String& tabName = {});
    bool closeTab(int tabIndex);
    bool hasClosedTabUndoState() const noexcept;
    bool undoLastClosedTab();
    void discardClosedTabUndoState();
    bool clearTab(int tabIndex);
    bool reloadTabPlugin(int tabIndex);
    void refreshTabModel();

    bool isTabBypassed(int tabIndex) const;
    void setTabBypassed(int tabIndex, bool shouldBeBypassed);
    float getTabOutputGainDb(int tabIndex) const;
    void setTabOutputGainDb(int tabIndex, float gainDb);
    bool canMoveTabUp(int tabIndex) const;
    bool canMoveTabDown(int tabIndex) const;
    bool moveTab(int fromIndex, int toIndex);
    bool moveTabUp(int tabIndex);
    bool moveTabDown(int tabIndex);
    int getTabPointerAdjustMethodOverride(int tabIndex) const;
    void setTabPointerAdjustMethodOverride(int tabIndex, int methodOverride);
    float getTabPointerLaneTolerance(int tabIndex) const;
    void setTabPointerLaneTolerance(int tabIndex, float tolerance);
    int getTabPointerAdjustSensitivity(int tabIndex) const;
    void setTabPointerAdjustSensitivity(int tabIndex, int sensitivity);
    bool tabHasGlobalPointerMap(int tabIndex) const;
    bool loadGlobalPointerMapForTab(int tabIndex);
    bool saveCurrentPointerMapToGlobalFile(int tabIndex, const juce::String& userLabel = {});
    bool saveCurrentPointerMapAsNewGlobalFile(int tabIndex,
                                              const juce::String& mapFileName,
                                              bool allowOverwriteExisting = false);
    bool pointerMapFileNameExists(const juce::String& mapFileName) const;
    bool deleteSelectedGlobalPointerMapFile(int tabIndex, juce::String* deletedMapName = nullptr);
    juce::String getActivePointerMapSourceText(int tabIndex) const;

    struct PointerMapChoice
    {
        juce::String displayName;
        juce::String fileName;
        juce::String relativePath;
        bool selected = false;
    };

    juce::Array<PointerMapChoice> getAvailableGlobalPointerMapsForTab(int tabIndex) const;
    bool loadGlobalPointerMapForTabByRelativePath(int tabIndex, const juce::String& relativePath);
    juce::String getSelectedGlobalPointerMapRelativePath(int tabIndex) const;
    juce::String getSelectedGlobalPointerMapDisplayName(int tabIndex) const;

    const juce::Array<SessionTabData::PointerJumpPoint>& getTabPointerJumpPoints(int tabIndex) const;
    void setTabPointerJumpPoints(int tabIndex, const juce::Array<SessionTabData::PointerJumpPoint>& points);
    bool tabHasPointerFreeZone(int tabIndex) const;
    bool tabHasPointerFreeZones(int tabIndex) const;
    juce::Rectangle<float> getTabPointerFreeZone(int tabIndex) const;
    const juce::Array<juce::Rectangle<float>>& getTabPointerFreeZones(int tabIndex) const;
    void setTabPointerFreeZone(int tabIndex, juce::Rectangle<float> freeZone);
    void setTabPointerFreeZones(int tabIndex, const juce::Array<juce::Rectangle<float>>& freeZones);
    void addTabPointerFreeZone(int tabIndex, juce::Rectangle<float> freeZone);
    bool removeTabPointerFreeZoneAt(int tabIndex, int freeZoneIndex);
    void clearTabPointerFreeZone(int tabIndex);
    juce::String getRoutingTooltipForTab(int tabIndex) const;
    bool tabNeedsAttention(int tabIndex) const;
    bool tabHasMissingPluginIssue(int tabIndex) const;
    bool tabHasFailedPluginIssue(int tabIndex) const;
    juce::String getTabAttentionTitle(int tabIndex) const;
    juce::String getTabAttentionMessage(int tabIndex) const;
    juce::String buildPluginDiagnosticsText(int tabIndex) const;
    void clearPluginQuarantine();
    juce::String getPluginQuarantineReport() const;

    void setLastPresetLoadReport(const juce::String& reportText, bool hadIssues);
    void clearLastPresetLoadReport();
    bool hasLastPresetLoadReport() const;
    bool lastPresetLoadReportHadIssues() const;
    juce::String getLastPresetLoadReport() const;

    const juce::StringArray& getAvailableMidiInputNames() const;
    int getTabMidiAssignmentCount(int tabIndex) const;
    bool isMidiInputAssignedToTab(int tabIndex, const juce::String& inputName) const;
    void setMidiInputAssignedToTab(int tabIndex, const juce::String& inputName, bool shouldBeAssigned);
    void toggleMidiInputAssignedToTab(int tabIndex, const juce::String& inputName);
    void refreshAvailableMidiInputs();
    void requestMidiReleaseReset();
    bool consumeMidiOutputResetRequested();
    void sendMidiPanic();

    void setRoutingViewSize(int width, int height);
    int getRoutingViewWidth() const;
    int getRoutingViewHeight() const;
    bool hasRoutingViewSize() const;

    static constexpr int advancedAuxOutputCount = 16;
    static const juce::String advancedAudioInputNodeId;
    static const juce::String advancedMainOutputNodeId;
    static juce::String getAdvancedAuxOutputNodeId(int auxIndex);

    struct AdvancedAudioBusInfo
    {
        int busIndex = 0;
        int processBufferChannelStart = 0;
        int channelCount = 0;
        juce::String name;
    };

    RoutingMode getRoutingMode() const noexcept;
    void setRoutingMode(RoutingMode mode);
    void ensureAdvancedRoutingInitialised();
    bool isAdvancedRoutingInitialised() const noexcept;
    juce::String getTabRoutingId(int tabIndex) const;
    juce::Array<AdvancedAudioBusInfo> getAdvancedInputBuses(
        int tabIndex) const;
    juce::Array<AdvancedAudioBusInfo> getAdvancedOutputBuses(
        int tabIndex) const;
    juce::Array<AdvancedRoutingConnection> getAdvancedRoutingConnections() const;
    juce::Array<AdvancedRoutingNodePosition> getAdvancedRoutingNodePositions() const;
    bool addAdvancedRoutingConnection(const juce::String& sourceNodeId,
                                      int sourceBusIndex,
                                      const juce::String& destinationNodeId,
                                      int destinationBusIndex,
                                      AdvancedRoutingConnectionType type,
                                      juce::String* errorMessage = nullptr);
    bool removeAdvancedRoutingConnection(const juce::String& sourceNodeId,
                                         int sourceBusIndex,
                                         const juce::String& destinationNodeId,
                                         int destinationBusIndex,
                                         AdvancedRoutingConnectionType type);
    bool reconnectAdvancedRoutingConnection(
        const juce::String& oldSourceNodeId,
        int oldSourceBusIndex,
        const juce::String& oldDestinationNodeId,
        int oldDestinationBusIndex,
        const juce::String& newSourceNodeId,
        int newSourceBusIndex,
        const juce::String& newDestinationNodeId,
        int newDestinationBusIndex,
        AdvancedRoutingConnectionType type,
        juce::String* errorMessage = nullptr);
    void setAdvancedFeedbackGain(const AdvancedRoutingConnection& connection, float gainDb);
    void setAdvancedFeedbackPosition(const AdvancedRoutingConnection& connection, juce::Point<int> position, bool userMoved);
    void clearAdvancedRoutingConnections();
    void setAdvancedRoutingNodePosition(const juce::String& nodeId,
                                        juce::Point<int> position);
    juce::Point<int> getAdvancedRoutingNodePosition(const juce::String& nodeId,
                                                    juce::Point<int> fallback) const;

    void setAdvancedRoutingViewSize(int width, int height);
    int getAdvancedRoutingViewWidth() const;
    int getAdvancedRoutingViewHeight() const;
    bool hasAdvancedRoutingViewSize() const;

    SlotModel& getMainSlot();
    const SlotModel& getMainSlot() const;

    bool scanPluginDescriptionsForFile(const juce::String& pluginPath,
                                       juce::OwnedArray<juce::PluginDescription>& typesFound,
                                       juce::String& errorMessage);
    bool loadMainSlotPluginFromDescription(const juce::PluginDescription& description);
    bool loadMainSlotPluginFromPath(const juce::String& pluginPath);
    void unloadMainSlotPlugin();
    void resetForNewPreset();

    juce::AudioPluginInstance* getMainPluginInstance() const;
    juce::AudioPluginInstance* getPluginInstanceForTab(int tabIndex) const;
    juce::String getMainSlotPluginPath() const;

    using HostedPluginWillBeDisposedCallback =
        std::function<void(juce::AudioPluginInstance* instance,
                           bool abandonWithoutCleanup)>;

    void setHostedPluginWillBeDisposedCallback(
        HostedPluginWillBeDisposedCallback callback);

    void getMainSlotPluginState(juce::MemoryBlock& destData) const;
    bool setMainSlotPluginState(const void* data, int sizeInBytes);

    SessionTabData buildMainTabSessionData() const;
    bool restoreMainTabFromSessionData(const SessionTabData& tabData,
                                       juce::StringArray& warnings);

    SessionData buildSessionData() const;
    bool restoreSessionData(const SessionData& sessionData,
                            juce::StringArray& warnings);

    struct LastTouchedParameter
    {
        int tabIndex = -1;
        juce::String pluginName;
        int parameterIndex = -1;
        juce::String parameterName;
        float lastValue = 0.0f;
        bool valid = false;
    };

    struct HostedParameterChoice
    {
        int tabIndex = -1;
        juce::String tabName;
        juce::String pluginName;
        int parameterIndex = -1;
        juce::String parameterName;
        int macroIndex = -1;
        bool mappingEnabled = false;
        std::array<bool, 8> targets {};
    };

    bool hasLastTouchedParameter() const;
    LastTouchedParameter getLastTouchedParameter() const;
    juce::String getLastTouchedParameterDescription() const;

    const juce::Array<SessionData::MacroMapping>& getMacroMappings() const;
    bool isMacroMapped(int macroIndex) const;
    int getNextFreeMacroIndex() const;
    bool assignLastTouchedToNextFreeMacro();
    bool replaceMacroMappingFromLastTouched(int macroIndex);
    bool clearMacroMapping(int macroIndex);
    void clearAllMacroMappings();
    bool moveMacroMappingUp(int macroIndex);
    bool moveMacroMappingDown(int macroIndex);
    bool moveMacroMapping(int fromMacroIndex, int toMacroIndex);
    bool undoLastMacroMappingsEdit();
    bool hasMacroMappingsUndoState() const;
    juce::Array<HostedParameterChoice> getHostedParameterChoices() const;
    bool mapHostedParameterToMacro(int macroIndex,
                                   int tabIndex,
                                   int parameterIndex,
                                   juce::String* errorMessage = nullptr);
    bool setHostedParameterMacroEnabled(
        int tabIndex,
        int parameterIndex,
        bool enabled,
        juce::String* errorMessage = nullptr);
    bool setSeqwencerTargetAssignment(int tabIndex,
                                      int parameterIndex,
                                      int lane,
                                      bool assigned,
                                      int serialPairMask,
                                      juce::String* errorMessage = nullptr);
    bool deleteSeqwencerTargetMacro(int tabIndex,
                                    int parameterIndex,
                                    juce::String* errorMessage = nullptr);
    bool hasLoadedSeqwencer() const noexcept;
    int getSeqwencerSerialPairMask() const noexcept
    {
        return seqwencerSerialPairMask.load(std::memory_order_acquire);
    }
    bool consumeSeqwencerTargetBrowserRequest(int& serialPairMask) noexcept
    {
        const auto requestedMode =
            seqwencerTargetBrowserRequestPending.exchange(
                -1, std::memory_order_acq_rel);
        if (requestedMode < 0)
            return false;

        serialPairMask = requestedMode;
        return true;
    }

    float getMacroCurrentValue(int macroIndex) const;
    void setMacroValueFromHost(int macroIndex, float normalizedValue);
    void setMacroCurrentValueFromPointerAutomation(int macroIndex,
                                                   float normalizedValue);

    using PointerAutomationCallback =
        std::function<void(int macroIndex, float normalizedValue)>;

    void setPointerAutomationCallback(
        PointerAutomationCallback callback);

    void armPointerAutomationCapture(int milliseconds);

    void suppressDirtyMarkingFor(int milliseconds);
    bool isDirtyMarkingSuppressed() const;

    float getInputMeterLevelL() const;
    float getInputMeterLevelR() const;
    float getOutputMeterLevelL() const;
    float getOutputMeterLevelR() const;

private:
    struct HostedTabState
    {
        juce::String routingId;
        std::unique_ptr<SlotModel> slot;
        std::unique_ptr<juce::AudioPluginInstance> pluginInstance;
        PluginSlotType pluginType = PluginSlotType::Empty;
        bool isSeqwencer = false;
        bool needsLegacyThornVst3Compatibility = false;
        int pluginInputChannelCount = 0;
        int pluginOutputChannelCount = 0;
        juce::Array<AdvancedAudioBusInfo> pluginInputBuses;
        juce::Array<AdvancedAudioBusInfo> pluginOutputBuses;
        bool pluginProducesMidi = false;
        bool pluginAcceptsMidi = false;
        juce::MidiBuffer midiScratchBuffer;
        juce::MidiBuffer midiInputScratchBuffer;
        juce::MidiBuffer advancedMidiPreviousOutputBuffer;
        bool advancedMidiPreviousOutputReady = false;
        bool hasProducedGeneratedMidi = false;
        bool midiRouteReadyThisBlock = false;
        bool midiPreprocessedThisBlock = false;
        std::atomic<bool> processingQuarantined { false };

        std::atomic<juce::uint32> diagnosticProcessCallsStarted { 0 };
        std::atomic<juce::uint32> diagnosticProcessCallsCompleted { 0 };
        std::atomic<juce::uint32> diagnosticParameterCallbacks { 0 };
        std::atomic<juce::uint32> diagnosticProcessorChangedCallbacks { 0 };
        std::atomic<juce::uint32> diagnosticLastBlockParameterCallbacks { 0 };
        std::atomic<juce::uint32> diagnosticLastBlockProcessorChangedCallbacks { 0 };

        std::atomic<int> diagnosticLastProcessMicros { 0 };
        std::atomic<int> diagnosticMaxProcessMicros { 0 };
        std::atomic<int> diagnosticLastMidiEventCount { 0 };
        std::atomic<int> diagnosticMaxMidiEventCount { 0 };
        std::atomic<int> diagnosticLastReleaseEventCount { 0 };
        std::atomic<int> diagnosticMaxReleaseEventCount { 0 };
        std::atomic<bool> diagnosticLastInvalidAudio { false };

        std::atomic<juce::uint32> diagnosticHostedPanicDetections { 0 };
        std::atomic<int> diagnosticPanicProcessMicros { 0 };
        std::atomic<int> diagnosticPanicMidiEventCount { 0 };
        std::atomic<int> diagnosticPanicReleaseEventCount { 0 };
        std::atomic<bool> diagnosticPanicInvalidAudio { false };
        std::atomic<juce::uint32> diagnosticPanicParameterCallbacks { 0 };
        std::atomic<juce::uint32> diagnosticPanicProcessorChangedCallbacks { 0 };
        std::atomic<juce::uint32> diagnosticProcessingFaultCount { 0 };

        juce::AudioBuffer<float> audioScratchBuffer;
        juce::AudioBuffer<float> audioBypassScratchBuffer;
        int audioScratchChannelCapacity = 2;
        int audioScratchSampleCapacity = 512;
        juce::String tabName;
        std::atomic<bool> bypassed { false };
        std::atomic<bool> bypassNeedsInitialisation { false };
        bool bypassedThisBlock = false;
        bool bypassReleasePending = false;
        phi::BypassTransition bypassTransition;
        std::atomic<float> outputGainDb { 0.0f };
        juce::SmoothedValue<float,
                            juce::ValueSmoothingTypes::Linear> outputGainLinear;
        int pointerAdjustMethodOverride = 0;
        juce::StringArray midiAssignedDeviceIdentifiers;
        juce::String selectedGlobalPointerMapRelativePath;
        juce::String selectedGlobalPointerMapName;
        juce::Array<SessionTabData::PointerJumpPoint> pointerJumpPoints;
        juce::Array<juce::Rectangle<float>> pointerFreeZones;
        float pointerLaneTolerance = 30.0f;
        int pointerAdjustSensitivity = 1;
        bool restoreIssueActive = false;
        bool restoreIssueMissingPlugin = false;
        bool restoreIssueFailedPlugin = false;
        juce::String restoreIssueTitle;
        juce::String restoreIssueMessage;
        PluginSlotType restoreIssueType = PluginSlotType::Empty;
        bool restoreIssueHasPluginData = false;
        SessionPluginData restoreIssuePluginData;
    };

    struct IndexedAdvancedConnection
    {
        int index = -1;
        AdvancedRoutingConnection connection;
    };

    struct IndexedMacroMapping
    {
        int index = -1;
        SessionData::MacroMapping mapping;
    };

    void audioProcessorParameterChanged(juce::AudioProcessor* processor,
                                        int parameterIndex,
                                        float newValue) override;
    void audioProcessorChanged(juce::AudioProcessor* processor,
                               const juce::AudioProcessorListener::ChangeDetails& details) override;

    void attachToHostedPlugin(juce::AudioPluginInstance* instance);
    void detachFromHostedPlugin(juce::AudioPluginInstance* instance);
    void refreshHostedPluginCapabilities(HostedTabState& tab);
    void resizeHostedTabScratchBuffers(HostedTabState& tab);
    void disposeHostedPluginInstance(HostedTabState& tab,
                                     const juce::String& diagnosticContext,
                                     bool releaseHealthyPluginResources = true);
    HostedTabState* getSelectedHostedTab();
    const HostedTabState* getSelectedHostedTab() const;

    SessionTabData buildSessionTabData(int tabIndex) const;
    bool restoreTabFromSessionData(int tabIndex,
                                   const SessionTabData& tabData,
                                   juce::StringArray& warnings);
    bool loadMainSlotPluginFromPathMatchingSessionData(const juce::String& pluginPath,
                                                       const SessionPluginData& pluginData);

    static juce::String makePluginQuarantineKey(const SessionPluginData& pluginData);
    static juce::String makePluginQuarantineDisplayName(const SessionPluginData& pluginData);
    bool isPluginQuarantined(const SessionPluginData& pluginData, juce::String* reason = nullptr) const;
    void quarantinePlugin(const SessionPluginData& pluginData, const juce::String& reason);
    void clearPluginQuarantine(const SessionPluginData& pluginData);
    void clearTabRestoreIssue(HostedTabState& tab);
    void setTabRestoreIssue(int tabIndex,
                            const SessionPluginData& pluginData,
                            bool isMissingPlugin,
                            const juce::String& message);
    void beginPluginLoadCrashMarker(const SessionPluginData& pluginData, int tabIndex);
    void clearPluginLoadCrashMarker();
    void importUnclosedPluginLoadCrashMarker(juce::StringArray& warnings);

    struct ResolvedAdvancedConnection
    {
        int sourceTabIndex = -1;      // -1 is AUDIO INPUT.
        int destinationTabIndex = -1; // -1 when routed to an output bus.
        int destinationOutputIndex = -1; // 0 MAIN, 1..16 AUX.
        int sourceChannelStart = 0;
        int sourceChannelCount = 0;
        int destinationChannelStart = 0;
        int destinationChannelCount = 0;
    };

    struct ResolvedAdvancedMidiConnection
    {
        int sourceTabIndex = -1;      // -1 is the host/controller input.
        int destinationTabIndex = -1;
    };

    struct ResolvedFeedbackConnection
    {
        ResolvedAdvancedConnection route;
        int modelIndex = -1;
        std::shared_ptr<phi::FeedbackReturn> state;
    };

    struct ResolvedAdvancedGraph
    {
        std::vector<ResolvedFeedbackConnection> feedbackConnections;
        std::vector<ResolvedAdvancedConnection> audioConnections;
        std::vector<ResolvedAdvancedMidiConnection> midiConnections;
    };

    void publishAdvancedRoutingGraph();
    void ensureAdvancedMidiRoutingInitialised();
    int findTabIndexForRoutingId(const juce::String& routingId) const;
    bool advancedConnectionWouldCreateCycle(const juce::String& sourceNodeId,
                                            const juce::String& destinationNodeId,
                                            bool audioOnly = false) const;
    bool isAdvancedSourcePort(const juce::String& nodeId,
                              int busIndex,
                              AdvancedRoutingConnectionType type) const;
    bool isAdvancedDestinationPort(const juce::String& nodeId,
                                   int busIndex,
                                   AdvancedRoutingConnectionType type) const;
    static const AdvancedAudioBusInfo* findAdvancedBus(
        const juce::Array<AdvancedAudioBusInfo>& buses,
        int busIndex);
    bool isAdvancedOutputNode(const juce::String& nodeId) const;
    int getAdvancedOutputIndex(const juce::String& nodeId) const;
    void removeAdvancedRoutingForNode(const juce::String& nodeId);

    void captureLastTouchedParameter(juce::AudioProcessor* processor,
                                     int parameterIndex,
                                     float newValue);
    void setMacroValueFromSeqwencerBridge(int macroIndex,
                                          float normalizedValue);
    void applySeqwencerLaneValue(int sourceLane,
                                 bool bipolar,
                                 bool active,
                                 float normalizedValue);
    int findHostedTabIndexForProcessor(const juce::AudioProcessor* processor) const;
    juce::String getHostedPluginDisplayName(int tabIndex) const;
    int findMacroMappingIndexByMacroSlot(int macroIndex) const;
    int findMacroMappingIndexByTarget(int tabIndex,
                                      int parameterIndex) const;

    void ensureValidSelectedTab();
    void rebuildTabModelFromHostedTabs();
    juce::String createDefaultTabName(int index) const;
    PluginSlotType getHostedTabType(int tabIndex) const;
    void preserveDefaultAdvancedPluginNodePositions();
    void moveHostedTab(int fromIndex, int toIndex);
    int findNextActiveFxTab(int startIndex) const;
    void buildMidiBufferForTab(
        int tabIndex,
        const juce::MidiBuffer& sourceMidi,
        juce::MidiBuffer& destMidi,
        bool releaseOnly = false) const;

    void updateMeterLevels(const juce::AudioBuffer<float>& inputBuffer,
                           const juce::AudioBuffer<float>& outputBuffer);
    static float computePeakLevel(const float* samples, int numSamples);
    static float smoothMeterLevel(float current, float target);

    static juce::File getPointerMapsDirectory();
    static juce::String makeSafePointerMapFileName(const juce::String& pluginName,
                                                   const juce::String& manufacturer);
    juce::Array<juce::File> findMatchingGlobalPointerMapFilesForTab(int tabIndex) const;
    juce::File getGlobalPointerMapFileForTab(int tabIndex) const;
    juce::File getWritableGlobalPointerMapFileForTab(int tabIndex,
                                                     const juce::String& userLabel = {}) const;
    bool loadPointerMapFileIntoTab(int tabIndex, const juce::File& file);

public:
    struct MissingPluginEntry
    {
        int tabIndex = -1;
        juce::String pluginName;
        juce::String pluginPath;
        juce::String pluginPathRelative;
        juce::String pluginPathDriveFlexible;
        juce::String pluginStateBase64;
        juce::String pluginFormatName;
        bool isInstrument = false;
        juce::String pluginManufacturer;
        juce::String pluginVersion;
    };

    const juce::Array<MissingPluginEntry>& getMissingPlugins() const { return missingPlugins; }
    void clearMissingPlugins() { missingPlugins.clear(); }

private:
    SessionDocument sessionDocument;
    TabModel tabModel;
    juce::OwnedArray<HostedTabState> hostedTabs;
    juce::Array<MissingPluginEntry> missingPlugins;
    std::unique_ptr<HostedTabState> closedTabUndoState;
    int closedTabUndoIndex = -1;
    bool closedTabUsedEmptyReplacement = false;
    juce::Array<IndexedAdvancedConnection>
        closedTabAdvancedConnections;
    bool closedTabHadAdvancedPosition = false;
    AdvancedRoutingNodePosition closedTabAdvancedPosition;
    juce::Array<IndexedMacroMapping> closedTabMacroMappings;
    LastTouchedParameter closedTabLastTouchedParameter;
    juce::StringPairArray pluginQuarantineReasons;
    juce::String lastPresetLoadReportText;
    bool lastPresetLoadReportHadProblems = false;
    int selectedTabIndex = 0;
    juce::String statusText { "Ready" };

    juce::AudioPluginFormatManager formatManager;
    bool pluginFormatsInitialised = false;
    void ensurePluginFormatsInitialised();

    double currentSampleRate = 44100.0;
    int currentBlockSize = 512;
    std::atomic<bool> playbackPrepared { false };
    std::atomic<bool> pendingMidiReleaseReset { false };
    std::atomic<bool> pendingMidiPanic { false };
    std::atomic<bool> midiOutputResetReady { false };

    static constexpr int hostBufferChannelCapacity = 2;
    int hostBufferSampleCapacity = 512;
    juce::AudioBuffer<float> hostInputScratchBuffer;
    juce::AudioBuffer<float> finalOutputScratchBuffer;
    std::array<juce::AudioBuffer<float>, advancedAuxOutputCount>
        advancedAuxOutputScratchBuffers;
    juce::MidiBuffer hostMidiInputScratchBuffer;
    juce::MidiBuffer advancedMidiMergeScratchBuffer;
    juce::MidiBuffer midiReleaseResetScratchBuffer;
    juce::MidiBuffer midiPanicScratchBuffer;
    juce::MidiMessage seqwencerPresenceMessage;
    juce::Array<int> fxIndexScratch;
    juce::Array<int> synthIndexScratch;
    juce::Array<int> midiProcessorIndexScratch;
    juce::Array<int> advancedFxOrderScratch;
    juce::Array<int> advancedFxPendingScratch;

    int routingViewWidth = 800;
    int routingViewHeight = 500;
    bool routingViewSizeValid = false;
    int advancedRoutingViewWidth = 1100;
    int advancedRoutingViewHeight = 700;
    bool advancedRoutingViewSizeValid = false;

    std::atomic<RoutingMode> routingMode { RoutingMode::Simple };
    bool advancedRoutingInitialised = false;
    bool advancedMidiRoutingInitialised = false;
    juce::Array<AdvancedRoutingConnection> advancedRoutingConnections;
    juce::Array<AdvancedRoutingNodePosition> advancedRoutingNodePositions;
    std::shared_ptr<const ResolvedAdvancedGraph> resolvedAdvancedGraph;

    juce::StringArray availableMidiInputNames { "MIDI Ch: All" };

    juce::Array<SessionData::MacroMapping> macroMappings;
    LastTouchedParameter lastTouchedParameter;
    void storeMacroMappingsUndoState();
    juce::Array<SessionData::MacroMapping> macroMappingsUndoSnapshot;
    bool hasMacroMappingsUndoSnapshot = false;
    std::array<float, 128> macroCurrentValues {};

    PointerAutomationCallback pointerAutomationCallback;
    HostedPluginWillBeDisposedCallback
        hostedPluginWillBeDisposedCallback;
    std::atomic<juce::uint32> pointerAutomationCaptureExpiryMs { 0 };
    std::atomic<bool> applyingMacroValueFromHost { false };
    std::atomic<bool> applyingSeqwencerBridgeValue { false };
    std::atomic<juce::uint32> seqwencerBridgeMessageCount { 0 };
    std::atomic<int> seqwencerTargetBrowserRequestPending { -1 };
    std::atomic<int> seqwencerSerialPairMask { 0 };
    struct SeqwencerLaneState
    {
        float normalizedValue = 0.0f;
        bool bipolar = false;
        bool active = false;
        bool received = false;
    };
    std::array<SeqwencerLaneState, 8> seqwencerLaneStates {};

    juce::uint32 dirtyMarkingResumeTimeMs = 0;

    std::atomic<float> inputMeterLevelL { 0.0f };
    std::atomic<float> inputMeterLevelR { 0.0f };
    std::atomic<float> outputMeterLevelL { 0.0f };
    std::atomic<float> outputMeterLevelR { 0.0f };

    std::atomic<int> lastInvalidAudioTabIndex { -1 };
    std::atomic<juce::uint32> invalidAudioBlockCount { 0 };
};
