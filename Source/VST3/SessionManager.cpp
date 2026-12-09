#include "SessionManager.h"
#include "SeqwencerBridgeProtocol.h"
#include <cmath>

namespace
{
    bool writeXmlAtomically(const juce::XmlElement& xml,
                            const juce::File& targetFile)
    {
        juce::TemporaryFile temporaryFile(targetFile);

        if (! xml.writeTo(temporaryFile.getFile(), {}))
            return false;

        return temporaryFile.overwriteTargetFileWithTemporary();
    }

    juce::String slotTypeToString(PluginSlotType type)
    {
        switch (type)
        {
            case PluginSlotType::Synth: return "Synth";
            case PluginSlotType::FX:    return "FX";
            case PluginSlotType::Empty: return "Empty";
        }

        return "Empty";
    }

    PluginSlotType slotTypeFromString(const juce::String& type)
    {
        if (type == "Synth")
            return PluginSlotType::Synth;

        if (type == "FX")
            return PluginSlotType::FX;

        return PluginSlotType::Empty;
    }
}

std::unique_ptr<juce::XmlElement> SessionManager::createXmlFromSessionData(const SessionData& session)
{
    auto presetXml = std::make_unique<juce::XmlElement>("PolyHostPreset");
    presetXml->setAttribute("name", session.name);
    presetXml->setAttribute("hostTempoBpm", session.hostTempoBpm);
    presetXml->setAttribute("selectedTabIndex", session.selectedTabIndex);
    presetXml->setAttribute("routingMode",
                            session.routingMode == RoutingMode::Advanced
                                ? "Advanced"
                                : "Simple");
    presetXml->setAttribute("advancedRoutingInitialised",
                            session.advancedRoutingInitialised);
    presetXml->setAttribute("advancedMidiRoutingInitialised",
                            session.advancedMidiRoutingInitialised);
    presetXml->setAttribute("hasSimpleRoutingViewSize",
                            session.hasSimpleRoutingViewSize);
    presetXml->setAttribute("simpleRoutingViewWidth",
                            session.simpleRoutingViewWidth);
    presetXml->setAttribute("simpleRoutingViewHeight",
                            session.simpleRoutingViewHeight);
    presetXml->setAttribute("hasAdvancedRoutingViewSize",
                            session.hasAdvancedRoutingViewSize);
    presetXml->setAttribute("advancedRoutingViewWidth",
                            session.advancedRoutingViewWidth);
    presetXml->setAttribute("advancedRoutingViewHeight",
                            session.advancedRoutingViewHeight);

    for (auto& tab : session.tabs)
    {
        auto tabXml = std::make_unique<juce::XmlElement>("Tab");
        tabXml->setAttribute("index", tab.index);
        tabXml->setAttribute("routingId", tab.routingId);
        tabXml->setAttribute("type", slotTypeToString(tab.type));
        tabXml->setAttribute("tabName", tab.tabName);
        tabXml->setAttribute("bypassed", tab.bypassed);
        tabXml->setAttribute("outputGainDb", tab.outputGainDb);
        tabXml->setAttribute("hasSavedWindowBounds", tab.hasSavedWindowBounds);
        tabXml->setAttribute("savedWindowWidth", tab.savedWindowWidth);
        tabXml->setAttribute("savedWindowHeight", tab.savedWindowHeight);
        tabXml->setAttribute("pointerLaneTolerance", tab.pointerLaneTolerance);
        tabXml->setAttribute("pointerAdjustSensitivity", tab.pointerAdjustSensitivity);
        tabXml->setAttribute("pointerAdjustMethodOverride", tab.pointerAdjustMethodOverride);

        if (tab.selectedGlobalPointerMapRelativePath.trim().isNotEmpty())
            tabXml->setAttribute("selectedGlobalPointerMapRelativePath", tab.selectedGlobalPointerMapRelativePath.trim());

        if (tab.selectedGlobalPointerMapName.trim().isNotEmpty())
            tabXml->setAttribute("selectedGlobalPointerMapName", tab.selectedGlobalPointerMapName.trim());

        if (! tab.midiAssignedDeviceIdentifiers.isEmpty())
        {
            auto* midiAssignmentsXml = tabXml->createNewChildElement("MidiAssignments");

            for (auto& identifier : tab.midiAssignedDeviceIdentifiers)
            {
                auto* deviceXml = midiAssignmentsXml->createNewChildElement("Device");
                deviceXml->setAttribute("identifier", identifier);
            }
        }

        if (tab.hasPlugin)
        {
            tabXml->setAttribute("pluginName", tab.plugin.pluginName);
            tabXml->setAttribute("pluginDescriptiveName", tab.plugin.pluginDescriptiveName);
            tabXml->setAttribute("pluginPath", tab.plugin.pluginPath);
            tabXml->setAttribute("pluginPathRelative", tab.plugin.pluginPathRelative);
            tabXml->setAttribute("pluginPathDriveFlexible", tab.plugin.pluginPathDriveFlexible);
            tabXml->setAttribute("pluginState", tab.plugin.pluginStateBase64);
            tabXml->setAttribute("pluginFormatName", tab.plugin.pluginFormatName);
            tabXml->setAttribute("pluginFileOrIdentifier", tab.plugin.pluginFileOrIdentifier);
            tabXml->setAttribute("pluginUniqueId", tab.plugin.pluginUniqueId);
            tabXml->setAttribute("isInstrument", tab.plugin.isInstrument);
            tabXml->setAttribute("pluginManufacturer", tab.plugin.pluginManufacturer);
            tabXml->setAttribute("pluginVersion", tab.plugin.pluginVersion);
        }

        presetXml->addChildElement(tabXml.release());
    }

    if (session.advancedRoutingInitialised)
    {
        auto* routingXml =
            presetXml->createNewChildElement("AdvancedRouting");

        for (const auto& connection :
             session.advancedRoutingConnections)
        {
            auto* connectionXml =
                routingXml->createNewChildElement(connection.feedback && connection.type == AdvancedRoutingConnectionType::Audio
                    ? "FeedbackConnection" : "Connection");
            connectionXml->setAttribute("source",
                                        connection.sourceNodeId);
            connectionXml->setAttribute("destination",
                                        connection.destinationNodeId);
            connectionXml->setAttribute("sourceBus",
                                        connection.sourceBusIndex);
            connectionXml->setAttribute("destinationBus",
                                        connection.destinationBusIndex);

            if (connection.feedback && connection.type == AdvancedRoutingConnectionType::Audio)
            {
                connectionXml->setAttribute("feedbackGainDb", static_cast<double>(connection.feedbackGainDb));
                if (connection.feedbackX >= 0 && connection.feedbackY >= 0)
                {
                    connectionXml->setAttribute("feedbackX", connection.feedbackX);
                    connectionXml->setAttribute("feedbackY", connection.feedbackY);
                }
            }

            if (connection.type
                == AdvancedRoutingConnectionType::Midi)
            {
                connectionXml->setAttribute("type", "MIDI");
            }
        }

        for (const auto& position :
             session.advancedRoutingNodePositions)
        {
            auto* nodeXml = routingXml->createNewChildElement("Node");
            nodeXml->setAttribute("id", position.nodeId);
            nodeXml->setAttribute("x", position.x);
            nodeXml->setAttribute("y", position.y);
        }
    }

    if (! session.macroMappings.isEmpty())
    {
        auto* macroMappingsXml = presetXml->createNewChildElement("MacroMappings");

        for (auto& mapping : session.macroMappings)
        {
            auto* mappingXml = macroMappingsXml->createNewChildElement("Macro");
            mappingXml->setAttribute("macroIndex", mapping.macroIndex);
            mappingXml->setAttribute("label", mapping.label);
            mappingXml->setAttribute("tabIndex", mapping.tabIndex);
            mappingXml->setAttribute("pluginName", mapping.pluginName);
            mappingXml->setAttribute("parameterIndex", mapping.parameterIndex);
            mappingXml->setAttribute("parameterName", mapping.parameterName);
            mappingXml->setAttribute("enabled", mapping.enabled);
            mappingXml->setAttribute("seqwencerTargetMask",
                                     mapping.seqwencerTargetMask);
        }
    }

    return presetXml;
}

bool SessionManager::restoreSessionDataFromXml(const juce::XmlElement& xml,
                                               SessionData& session,
                                               juce::StringArray& warnings)
{
    warnings.clear();

    if (! xml.hasTagName("PolyHostPreset"))
        return false;

    session = {};
    session.name = xml.getStringAttribute("name", "Untitled");
    session.hostTempoBpm = xml.getDoubleAttribute("hostTempoBpm", 120.0);
    session.selectedTabIndex = juce::jmax(0, xml.getIntAttribute("selectedTabIndex", 0));
    session.routingMode =
        xml.getStringAttribute("routingMode", "Simple") == "Advanced"
            ? RoutingMode::Advanced
            : RoutingMode::Simple;
    session.advancedRoutingInitialised =
        xml.getBoolAttribute("advancedRoutingInitialised", false);
    session.advancedMidiRoutingInitialised =
        xml.getBoolAttribute(
            "advancedMidiRoutingInitialised",
            false);
    session.hasSimpleRoutingViewSize =
        xml.getBoolAttribute("hasSimpleRoutingViewSize", false);
    session.simpleRoutingViewWidth =
        juce::jmax(500,
                   xml.getIntAttribute("simpleRoutingViewWidth", 800));
    session.simpleRoutingViewHeight =
        juce::jmax(300,
                   xml.getIntAttribute("simpleRoutingViewHeight", 500));
    session.hasAdvancedRoutingViewSize =
        xml.getBoolAttribute("hasAdvancedRoutingViewSize", false);
    session.advancedRoutingViewWidth =
        juce::jmax(700,
                   xml.getIntAttribute("advancedRoutingViewWidth", 1100));
    session.advancedRoutingViewHeight =
        juce::jmax(450,
                   xml.getIntAttribute("advancedRoutingViewHeight", 700));

    for (auto* tabXml : xml.getChildIterator())
    {
        if (! tabXml->hasTagName("Tab"))
            continue;

        SessionTabData tab;
        tab.index = tabXml->getIntAttribute("index", session.tabs.size());
        tab.routingId = tabXml->getStringAttribute("routingId").trim();
        tab.type = slotTypeFromString(tabXml->getStringAttribute("type", "Empty"));
        tab.tabName = tabXml->getStringAttribute("tabName", "Empty");
        tab.bypassed = tabXml->getBoolAttribute("bypassed", false);
        tab.outputGainDb = juce::jlimit(-12.0f,
                                        12.0f,
                                        (float) tabXml->getDoubleAttribute("outputGainDb", 0.0));
        tab.hasSavedWindowBounds = tabXml->getBoolAttribute("hasSavedWindowBounds", false);
        tab.savedWindowWidth = tabXml->getIntAttribute("savedWindowWidth", 0);
        tab.savedWindowHeight = tabXml->getIntAttribute("savedWindowHeight", 0);
        tab.pointerLaneTolerance = (float) tabXml->getDoubleAttribute("pointerLaneTolerance", 30.0);
        tab.pointerAdjustSensitivity = juce::jlimit(1, 20,
            tabXml->getIntAttribute("pointerAdjustSensitivity", 1));
        tab.pointerAdjustMethodOverride = juce::jlimit(0, 2,
            tabXml->getIntAttribute("pointerAdjustMethodOverride", 0));
        tab.selectedGlobalPointerMapRelativePath =
            tabXml->getStringAttribute("selectedGlobalPointerMapRelativePath").trim();
        tab.selectedGlobalPointerMapName =
            tabXml->getStringAttribute("selectedGlobalPointerMapName").trim();


        if (auto* midiAssignmentsXml = tabXml->getChildByName("MidiAssignments"))
        {
            for (auto* deviceXml : midiAssignmentsXml->getChildIterator())
            {
                if (deviceXml->hasTagName("Device"))
                {
                    auto identifier = deviceXml->getStringAttribute("identifier").trim();

                    if (identifier.isNotEmpty())
                        tab.midiAssignedDeviceIdentifiers.addIfNotAlreadyThere(identifier);
                }
            }
        }

        tab.plugin.pluginName = tabXml->getStringAttribute("pluginName");
        tab.plugin.pluginDescriptiveName = tabXml->getStringAttribute("pluginDescriptiveName");
        tab.plugin.pluginPath = tabXml->getStringAttribute("pluginPath");
        tab.plugin.pluginPathRelative = tabXml->getStringAttribute("pluginPathRelative");
        tab.plugin.pluginPathDriveFlexible = tabXml->getStringAttribute("pluginPathDriveFlexible");
        tab.plugin.pluginStateBase64 = tabXml->getStringAttribute("pluginState");
        tab.plugin.pluginFormatName = tabXml->getStringAttribute("pluginFormatName");
        tab.plugin.pluginFileOrIdentifier = tabXml->getStringAttribute("pluginFileOrIdentifier");
        tab.plugin.pluginUniqueId = tabXml->getIntAttribute("pluginUniqueId", 0);
        tab.plugin.isInstrument = tabXml->getBoolAttribute("isInstrument", tab.type == PluginSlotType::Synth);
        tab.plugin.pluginManufacturer = tabXml->getStringAttribute("pluginManufacturer");
        tab.plugin.pluginVersion = tabXml->getStringAttribute("pluginVersion");

        tab.hasPlugin = tab.plugin.pluginPath.isNotEmpty()
                     || tab.plugin.pluginPathRelative.isNotEmpty()
                     || tab.plugin.pluginPathDriveFlexible.isNotEmpty();

        session.tabs.add(tab);
    }

    if (auto* routingXml = xml.getChildByName("AdvancedRouting"))
    {
        session.advancedRoutingInitialised = true;

        for (auto* childXml : routingXml->getChildIterator())
        {
            if (childXml->hasTagName("Connection") || childXml->hasTagName("FeedbackConnection"))
            {
                AdvancedRoutingConnection connection;
                connection.type =
                    childXml->getStringAttribute("type")
                            .equalsIgnoreCase("MIDI")
                        ? AdvancedRoutingConnectionType::Midi
                        : AdvancedRoutingConnectionType::Audio;

                if (connection.type
                    == AdvancedRoutingConnectionType::Midi)
                {
                    session.advancedMidiRoutingInitialised =
                        true;
                }
                connection.sourceNodeId =
                    childXml->getStringAttribute("source").trim();
                connection.destinationNodeId =
                    childXml->getStringAttribute("destination").trim();
                connection.sourceBusIndex =
                    juce::jmax(
                        0,
                        childXml->getIntAttribute("sourceBus", 0));
                connection.destinationBusIndex =
                    juce::jmax(
                        0,
                        childXml->getIntAttribute("destinationBus", 0));

                connection.feedback = connection.type == AdvancedRoutingConnectionType::Audio
                    && childXml->hasTagName("FeedbackConnection");
                const auto feedbackDb = childXml->getDoubleAttribute("feedbackGainDb", -100.0);
                connection.feedbackGainDb = std::isfinite(feedbackDb)
                    ? static_cast<float>(juce::jlimit(-100.0, 0.0, feedbackDb)) : -100.0f;
                if (connection.feedback)
                {
                    connection.feedbackX = juce::jlimit(-1, 1000000, childXml->getIntAttribute("feedbackX", -1));
                    connection.feedbackY = juce::jlimit(-1, 1000000, childXml->getIntAttribute("feedbackY", -1));
                }

                if (connection.sourceNodeId.isNotEmpty()
                    && connection.destinationNodeId.isNotEmpty())
                {
                    session.advancedRoutingConnections.add(connection);
                }
            }
            else if (childXml->hasTagName("Node"))
            {
                AdvancedRoutingNodePosition position;
                position.nodeId =
                    childXml->getStringAttribute("id").trim();
                position.x = childXml->getIntAttribute("x", 0);
                position.y = childXml->getIntAttribute("y", 0);

                if (position.nodeId.isNotEmpty())
                    session.advancedRoutingNodePositions.add(position);
            }
        }
    }

    if (auto* macroMappingsXml = xml.getChildByName("MacroMappings"))
    {
        for (auto* mappingXml : macroMappingsXml->getChildIterator())
        {
            if (! mappingXml->hasTagName("Macro"))
                continue;

            SessionData::MacroMapping mapping;
            mapping.macroIndex = mappingXml->getIntAttribute("macroIndex", -1);
            mapping.label = mappingXml->getStringAttribute("label");
            mapping.tabIndex = mappingXml->getIntAttribute("tabIndex", -1);
            mapping.pluginName = mappingXml->getStringAttribute("pluginName");
            mapping.parameterIndex = mappingXml->getIntAttribute("parameterIndex", -1);
            mapping.parameterName = mappingXml->getStringAttribute("parameterName");
            mapping.enabled = mappingXml->getBoolAttribute("enabled", true);
            mapping.seqwencerTargetMask = juce::jlimit(
                0,
                seqwencer_bridge::allTargetMasks,
                mappingXml->getIntAttribute("seqwencerTargetMask", 0));

            if (mapping.macroIndex >= 0)
                session.macroMappings.add(mapping);
        }
    }

    return true;
}

bool SessionManager::saveSessionToFile(const SessionData& session, const juce::File& file)
{
    auto presetXml = createXmlFromSessionData(session);

    if (presetXml == nullptr)
        return false;

    return writeXmlAtomically(*presetXml, file);
}

bool SessionManager::loadSessionFromFile(const juce::File& file,
                                         SessionData& session,
                                         juce::StringArray& warnings)
{
    warnings.clear();

    auto xml = juce::XmlDocument::parse(file);

    if (xml == nullptr)
        return false;

    return restoreSessionDataFromXml(*xml, session, warnings);
}
