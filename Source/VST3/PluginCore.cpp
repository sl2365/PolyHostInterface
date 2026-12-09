#include "PluginCore.h"
#include "DebugLog.h"
#include "HostedMidiRouting.h"
#include "SeqwencerBridgeProtocol.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_set>

#if JUCE_PLUGINHOST_VST3
#include <pluginterfaces/vst/ivstcomponent.h>
#endif

namespace
{
    using juce::int64;
    bool writeXmlAtomically(const juce::XmlElement& xml,
                            const juce::File& targetFile)
    {
        juce::TemporaryFile temporaryFile(targetFile);

        if (! xml.writeTo(temporaryFile.getFile(), {}))
            return false;

        return temporaryFile.overwriteTargetFileWithTemporary();
    }

    PluginSlotType slotTypeFromDescription(const juce::PluginDescription& description)
    {
        return description.isInstrument ? PluginSlotType::Synth
                                        : PluginSlotType::FX;
    }

    juce::String memoryBlockToBase64(const juce::MemoryBlock& block)
    {
        if (block.getSize() == 0)
            return {};

        return block.toBase64Encoding();
    }

    juce::String compactPluginIdentity(juce::String text)
    {
        return text.trim()
                   .toLowerCase()
                   .retainCharacters(
                       "abcdefghijklmnopqrstuvwxyz0123456789");
    }

    bool isPolyHostInterfaceVst3File(
        const juce::File& pluginFile)
    {
        if (! pluginFile.hasFileExtension(".vst3"))
            return false;

        return compactPluginIdentity(
                   pluginFile.getFileNameWithoutExtension())
            == "polyhostinterface";
    }

    bool isPolyHostInterfaceVst3Description(
        const juce::PluginDescription& description)
    {
        const juce::File pluginFile(
            description.fileOrIdentifier);

        const bool isVst3 =
            description.pluginFormatName
                .containsIgnoreCase("VST3")
            || pluginFile.hasFileExtension(".vst3");

        if (! isVst3)
            return false;

        return compactPluginIdentity(description.name)
                   == "polyhostinterface"
            || compactPluginIdentity(
                   description.descriptiveName)
                   == "polyhostinterface"
            || compactPluginIdentity(
                   pluginFile.getFileNameWithoutExtension())
                   == "polyhostinterface";
    }

    bool needsLegacyThornVst3Compatibility(
        const juce::PluginDescription& description)
    {
        const juce::File pluginFile(
            description.fileOrIdentifier);

        const bool isVst3 =
            description.pluginFormatName
                .containsIgnoreCase("VST3")
            || pluginFile.hasFileExtension(".vst3");

        if (! isVst3)
            return false;

        return compactPluginIdentity(description.name)
                   == "thornbeat"
            || compactPluginIdentity(
                   description.descriptiveName)
                   == "thornbeat"
            || compactPluginIdentity(
                   pluginFile.getFileNameWithoutExtension())
                   == "thornbeat";
    }

    bool reactivateLegacyThornVst3MidiInputBus(
        juce::AudioPluginInstance& instance)
    {
       #if JUCE_PLUGINHOST_VST3
        auto* vst3Client = instance.getVST3Client();
        auto* component = vst3Client != nullptr
            ? vst3Client->getIComponentPtr() : nullptr;

        if (component == nullptr)
            return false;

        const juce::MessageManagerLock messageManagerLock;
        if (! messageManagerLock.lockWasGained())
            return false;

        const auto result = component->activateBus(
            Steinberg::Vst::kEvent,
            Steinberg::Vst::kInput,
            0,
            1);

        return result == Steinberg::kResultTrue;
       #else
        juce::ignoreUnused(instance);
        return false;
       #endif
    }

    void prepareHostedPluginInstance(
        juce::AudioPluginInstance& instance,
        bool useLegacyThornVst3Compatibility,
        double sampleRate,
        int samplesPerBlock)
    {
        if (! useLegacyThornVst3Compatibility)
        {
            instance.enableAllBuses();
            instance.prepareToPlay(
                sampleRate,
                samplesPerBlock);
            return;
        }

        // Thorn BEAT's 2018 JUCE VST3 wrapper predates several VST3 bus fixes.
        // Use the normal public JUCE bus layout first, then address its known
        // event input both before and after the old wrapper's prepare cycle.
        instance.releaseResources();

        const bool audioBusesEnabled =
            instance.enableAllBuses();

        const bool midiEnabledBeforePrepare =
            reactivateLegacyThornVst3MidiInputBus(instance);

        instance.prepareToPlay(
            sampleRate,
            samplesPerBlock);

        const bool midiEnabledAfterPrepare =
            reactivateLegacyThornVst3MidiInputBus(instance);

        DebugLog::write(
            "[LegacyThornVST3] compatibility prepare"
            " | audioBusesEnabled="
            + juce::String(audioBusesEnabled ? "true" : "false")
            + " | midiBefore="
            + juce::String(midiEnabledBeforePrepare ? "true" : "false")
            + " | midiAfter="
            + juce::String(midiEnabledAfterPrepare ? "true" : "false")
            + " | acceptsMidi="
            + juce::String(instance.acceptsMidi() ? "true" : "false")
            + " | audioInputs="
            + juce::String(instance.getTotalNumInputChannels())
            + " | audioOutputs="
            + juce::String(instance.getTotalNumOutputChannels()));
    }

    juce::String makePluginQuarantineDisplayNameFromData(const SessionPluginData& pluginData)
    {
        auto name = pluginData.pluginName.trim();

        if (name.isEmpty())
            name = pluginData.pluginDescriptiveName.trim();

        if (name.isEmpty())
            name = juce::File(pluginData.pluginPath).getFileNameWithoutExtension();

        if (name.isEmpty())
            name = "Unknown Plugin";

        auto manufacturer = pluginData.pluginManufacturer.trim();

        if (manufacturer.isNotEmpty())
            return manufacturer + " - " + name;

        return name;
    }

    juce::String makeRestoreIssueTabTitle(const SessionPluginData& pluginData,
                                          const juce::String& fallbackName)
    {
        auto title = pluginData.pluginName.trim();

        if (title.isEmpty())
            title = pluginData.pluginDescriptiveName.trim();

        if (title.isEmpty())
            title = fallbackName.trim();

        if (title.isEmpty())
            title = juce::File(pluginData.pluginPath).getFileNameWithoutExtension();

        if (title.isEmpty())
            title = "Problem Plugin";

        return title;
    }

    juce::String sanitisePointerMapToken(juce::String text)
    {
        text = text.trim();

        if (text.isEmpty())
            text = "Unknown";

        text = text.replaceCharacter(':', '_')
                   .replaceCharacter('/', '_')
                   .replaceCharacter('\\', '_')
                   .replaceCharacter('*', '_')
                   .replaceCharacter('?', '_')
                   .replaceCharacter('"', '_')
                   .replaceCharacter('<', '_')
                   .replaceCharacter('>', '_')
                   .replaceCharacter('|', '_');

        return text;
    }

    bool pointerMapStringsMatch(const juce::String& a, const juce::String& b)
    {
        const auto lhs = a.trim();
        const auto rhs = b.trim();

        return lhs.isNotEmpty()
            && rhs.isNotEmpty()
            && lhs.equalsIgnoreCase(rhs);
    }

    bool isAsciiDigit(juce::juce_wchar c)
    {
        return c >= '0' && c <= '9';
    }

    int naturalCompareText(juce::juce_wchar c)
    {
        return c >= '0' && c <= '9';
    }

    int naturalCompareText(juce::String lhs, juce::String rhs)
    {
        lhs = lhs.trim().toLowerCase();
        rhs = rhs.trim().toLowerCase();

        int leftIndex = 0;
        int rightIndex = 0;

        while (leftIndex < lhs.length() && rightIndex < rhs.length())
        {
            const auto leftChar = lhs[leftIndex];
            const auto rightChar = rhs[rightIndex];

            const bool leftIsDigit = isAsciiDigit(leftChar);
            const bool rightIsDigit = isAsciiDigit(rightChar);

            if (leftIsDigit && rightIsDigit)
            {
                const int leftNumberStart = leftIndex;
                const int rightNumberStart = rightIndex;

                while (leftIndex < lhs.length() && isAsciiDigit(lhs[leftIndex]))
                    ++leftIndex;

                while (rightIndex < rhs.length() && isAsciiDigit(rhs[rightIndex]))
                    ++rightIndex;

                int leftSignificantStart = leftNumberStart;
                int rightSignificantStart = rightNumberStart;

                while (leftSignificantStart < leftIndex && lhs[leftSignificantStart] == '0')
                    ++leftSignificantStart;

                while (rightSignificantStart < rightIndex && rhs[rightSignificantStart] == '0')
                    ++rightSignificantStart;

                const int leftSignificantLength = leftIndex - leftSignificantStart;
                const int rightSignificantLength = rightIndex - rightSignificantStart;

                if (leftSignificantLength != rightSignificantLength)
                    return leftSignificantLength < rightSignificantLength ? -1 : 1;

                for (int i = 0; i < leftSignificantLength; ++i)
                {
                    const auto leftDigit = lhs[leftSignificantStart + i];
                    const auto rightDigit = rhs[rightSignificantStart + i];

                    if (leftDigit != rightDigit)
                        return leftDigit < rightDigit ? -1 : 1;
                }

                const int leftOriginalLength = leftIndex - leftNumberStart;
                const int rightOriginalLength = rightIndex - rightNumberStart;

                if (leftOriginalLength != rightOriginalLength)
                    return leftOriginalLength < rightOriginalLength ? -1 : 1;

                continue;
            }

            if (leftChar != rightChar)
                return leftChar < rightChar ? -1 : 1;

            ++leftIndex;
            ++rightIndex;
        }

        if (leftIndex == lhs.length() && rightIndex == rhs.length())
            return 0;

        return leftIndex < lhs.length() ? 1 : -1;
    }

    bool pluginDescriptionMatchesSessionPluginData(const juce::PluginDescription& description,
                                                   const SessionPluginData& pluginData)
    {
        const auto savedFormat = pluginData.pluginFormatName.trim();

        const bool formatMatches =
            savedFormat.isEmpty()
            || description.pluginFormatName.trim().isEmpty()
            || pointerMapStringsMatch(savedFormat, description.pluginFormatName);

        const bool uniqueIdMatches =
            pluginData.pluginUniqueId != 0
            && description.uniqueId != 0
            && pluginData.pluginUniqueId == description.uniqueId;

        if (uniqueIdMatches && formatMatches)
            return true;

        const bool nameMatches =
            pointerMapStringsMatch(pluginData.pluginName, description.name)
            || pointerMapStringsMatch(pluginData.pluginName, description.descriptiveName)
            || pointerMapStringsMatch(pluginData.pluginDescriptiveName, description.name)
            || pointerMapStringsMatch(pluginData.pluginDescriptiveName, description.descriptiveName);

        const bool manufacturerMatches =
            pluginData.pluginManufacturer.trim().isEmpty()
            || description.manufacturerName.trim().isEmpty()
            || pointerMapStringsMatch(pluginData.pluginManufacturer, description.manufacturerName);

        return formatMatches
            && manufacturerMatches
            && nameMatches;
    }

    juce::String getBestPointerMapPluginName(const juce::PluginDescription& description)
    {
        auto name = description.name.trim();
        const auto manufacturer = description.manufacturerName.trim();
        const auto descriptiveName = description.descriptiveName.trim();

        if (name.isEmpty() || name.equalsIgnoreCase(manufacturer))
        {
            if (descriptiveName.isNotEmpty() && ! descriptiveName.equalsIgnoreCase(manufacturer))
                name = descriptiveName;
            else
                name.clear();
        }

        if (name.isEmpty())
            name = "Unknown Plugin";

        return name;
    }

    juce::String getBestPointerMapManufacturerName(const juce::PluginDescription& description)
    {
        auto manufacturer = description.manufacturerName.trim();

        if (manufacturer.isEmpty())
            manufacturer = "Unknown Manufacturer";

        return manufacturer;
    }

    bool pointerMapDescriptionNeedsUserLabel(const juce::PluginDescription& description)
    {
        const auto manufacturer = description.manufacturerName.trim();
        const auto name = description.name.trim();
        const auto descriptiveName = description.descriptiveName.trim();

        const bool missingManufacturer = manufacturer.isEmpty();

        const bool badPluginName =
            name.isEmpty()
            || (manufacturer.isNotEmpty() && name.equalsIgnoreCase(manufacturer));

        const bool hasUsefulDescriptiveName =
            descriptiveName.isNotEmpty()
            && (manufacturer.isEmpty() || ! descriptiveName.equalsIgnoreCase(manufacturer));

        return missingManufacturer || (badPluginName && ! hasUsefulDescriptiveName);
    }

    juce::String makePointerMapIdentityText(const juce::PluginDescription& description,
                                            const juce::String& userLabel = {})
    {
        const auto trimmedUserLabel = userLabel.trim();

        if (trimmedUserLabel.isNotEmpty())
            return trimmedUserLabel;

        juce::String text = getBestPointerMapManufacturerName(description)
                          + " - "
                          + getBestPointerMapPluginName(description);

        if (description.pluginFormatName.isNotEmpty())
            text += " [" + description.pluginFormatName + "]";

        if (description.uniqueId != 0)
            text += " UID " + juce::String(description.uniqueId);

        return text;
    }

    bool pointerMapXmlHasPluginIdentity(const juce::XmlElement& xml)
    {
        return xml.hasAttribute("pluginName")
            || xml.hasAttribute("pluginDescriptiveName")
            || xml.hasAttribute("pluginManufacturer")
            || xml.hasAttribute("pluginFormatName")
            || xml.hasAttribute("pluginUniqueId")
            || xml.hasAttribute("userDisplayName");
    }

    bool pointerMapXmlMatchesDescription(const juce::XmlElement& xml,
                                         const juce::PluginDescription& description)
    {
        if (! pointerMapXmlHasPluginIdentity(xml))
            return false;

        const int savedUniqueId = xml.getIntAttribute("pluginUniqueId", 0);
        const auto savedFormat = xml.getStringAttribute("pluginFormatName").trim();

        const bool formatMatches =
            savedFormat.isEmpty()
            || description.pluginFormatName.trim().isEmpty()
            || pointerMapStringsMatch(savedFormat, description.pluginFormatName);

        const bool uniqueIdMatches =
            savedUniqueId != 0
            && description.uniqueId != 0
            && savedUniqueId == description.uniqueId;

        if (uniqueIdMatches && formatMatches)
            return true;

        const auto savedName = xml.getStringAttribute("pluginName").trim();
        const auto savedDescriptiveName = xml.getStringAttribute("pluginDescriptiveName").trim();
        const auto savedManufacturer = xml.getStringAttribute("pluginManufacturer").trim();

        const bool nameMatches =
            pointerMapStringsMatch(savedName, description.name)
            || pointerMapStringsMatch(savedName, description.descriptiveName)
            || pointerMapStringsMatch(savedDescriptiveName, description.name)
            || pointerMapStringsMatch(savedDescriptiveName, description.descriptiveName)
            || pointerMapStringsMatch(savedName, getBestPointerMapPluginName(description))
            || pointerMapStringsMatch(savedDescriptiveName, getBestPointerMapPluginName(description));

        const bool manufacturerMatches =
            savedManufacturer.isEmpty()
            || description.manufacturerName.trim().isEmpty()
            || pointerMapStringsMatch(savedManufacturer, description.manufacturerName)
            || pointerMapStringsMatch(savedManufacturer, getBestPointerMapManufacturerName(description));

        return formatMatches
            && manufacturerMatches
            && nameMatches;
    }

    void writePointerMapPluginIdentity(juce::XmlElement& xml,
                                       const juce::PluginDescription& description,
                                       const juce::String& userLabel)
    {
        const auto trimmedUserLabel = userLabel.trim();

        xml.setAttribute("schemaVersion", 3);
        xml.setAttribute("pluginName", description.name);
        xml.setAttribute("pluginDescriptiveName", description.descriptiveName);
        xml.setAttribute("pluginManufacturer", description.manufacturerName);
        xml.setAttribute("pluginFormatName", description.pluginFormatName);
        xml.setAttribute("pluginUniqueId", description.uniqueId);
        xml.setAttribute("pluginVersion", description.version);
        xml.setAttribute("isInstrument", description.isInstrument);
        xml.setAttribute("displayName", makePointerMapIdentityText(description, trimmedUserLabel));

        if (trimmedUserLabel.isNotEmpty())
            xml.setAttribute("userDisplayName", trimmedUserLabel);
    }

    std::unique_ptr<juce::XmlElement> parsePointerMapFile(const juce::File& file)
    {
        if (! file.existsAsFile())
            return {};

        std::unique_ptr<juce::XmlElement> xml(juce::XmlDocument::parse(file));

        if (xml == nullptr || ! xml->hasTagName("PointerMap"))
            return {};

        return xml;
    }

    juce::File findExistingPointerMapFileForDescription(const juce::File& mapsDir,
                                                        const juce::File& legacyFile,
                                                        const juce::PluginDescription& description)
    {
        if (mapsDir.isDirectory())
        {
            for (const auto& entry : juce::RangedDirectoryIterator(mapsDir,
                                                                   false,
                                                                   "*.xml",
                                                                   juce::File::findFiles))
            {
                const auto file = entry.getFile();

                if (auto xml = parsePointerMapFile(file))
                {
                    if (pointerMapXmlMatchesDescription(*xml, description))
                        return file;
                }
            }
        }

        if (legacyFile.existsAsFile())
        {
            if (auto legacyXml = parsePointerMapFile(legacyFile))
            {
                if (! pointerMapXmlHasPluginIdentity(*legacyXml)
                    || pointerMapXmlMatchesDescription(*legacyXml, description))
                {
                    return legacyFile;
                }
            }
        }

        return {};
    }

    juce::File getNonConflictingPointerMapFile(const juce::File& baseFile)
    {
        if (! baseFile.existsAsFile())
            return baseFile;

        const auto parent = baseFile.getParentDirectory();
        const auto baseName = baseFile.getFileNameWithoutExtension();
        const auto extension = baseFile.getFileExtension();

        for (int i = 2; i < 1000; ++i)
        {
            auto candidate = parent.getChildFile(baseName + " (" + juce::String(i) + ")")
                                   .withFileExtension(extension);

            if (! candidate.existsAsFile())
                return candidate;
        }

        return parent.getChildFile(baseName + " (" + juce::String(juce::Time::getMillisecondCounter()) + ")")
                     .withFileExtension(extension);
    }

    juce::File getWritablePointerMapFileForDescription(const juce::File& mapsDir,
                                                       const juce::File& defaultFile,
                                                       const juce::PluginDescription& description)
    {
        auto existingFile = findExistingPointerMapFileForDescription(mapsDir,
                                                                     defaultFile,
                                                                     description);

        if (existingFile.existsAsFile())
            return existingFile;

        return getNonConflictingPointerMapFile(defaultFile);
    }
    juce::String makePluginQuarantineKeyFromData(const SessionPluginData& pluginData)
    {
        juce::String key;
        key << pluginData.pluginFormatName.trim() << "|"
            << pluginData.pluginUniqueId << "|"
            << pluginData.pluginManufacturer.trim() << "|"
            << pluginData.pluginName.trim() << "|"
            << pluginData.pluginDescriptiveName.trim() << "|"
            << pluginData.pluginFileOrIdentifier.trim() << "|"
            << pluginData.pluginPath.trim();

        return key.toLowerCase();
    }

    juce::File getPluginLoadCrashMarkerFile()
    {
        auto settingsDir = AppSettings::getDataDirectory()
            .getChildFile("Settings");

        settingsDir.createDirectory();
        return settingsDir.getChildFile("plugin-load-marker.xml");
    }

    void writePluginDataToXml(juce::XmlElement& xml, const SessionPluginData& pluginData)
    {
        xml.setAttribute("pluginName", pluginData.pluginName);
        xml.setAttribute("pluginDescriptiveName", pluginData.pluginDescriptiveName);
        xml.setAttribute("pluginPath", pluginData.pluginPath);
        xml.setAttribute("pluginPathRelative", pluginData.pluginPathRelative);
        xml.setAttribute("pluginPathDriveFlexible", pluginData.pluginPathDriveFlexible);
        xml.setAttribute("pluginFormatName", pluginData.pluginFormatName);
        xml.setAttribute("pluginFileOrIdentifier", pluginData.pluginFileOrIdentifier);
        xml.setAttribute("pluginUniqueId", pluginData.pluginUniqueId);
        xml.setAttribute("isInstrument", pluginData.isInstrument);
        xml.setAttribute("pluginManufacturer", pluginData.pluginManufacturer);
        xml.setAttribute("pluginVersion", pluginData.pluginVersion);
    }

    SessionPluginData readPluginDataFromXml(const juce::XmlElement& xml)
    {
        SessionPluginData pluginData;
        pluginData.pluginName = xml.getStringAttribute("pluginName");
        pluginData.pluginDescriptiveName = xml.getStringAttribute("pluginDescriptiveName");
        pluginData.pluginPath = xml.getStringAttribute("pluginPath");
        pluginData.pluginPathRelative = xml.getStringAttribute("pluginPathRelative");
        pluginData.pluginPathDriveFlexible = xml.getStringAttribute("pluginPathDriveFlexible");
        pluginData.pluginFormatName = xml.getStringAttribute("pluginFormatName");
        pluginData.pluginFileOrIdentifier = xml.getStringAttribute("pluginFileOrIdentifier");
        pluginData.pluginUniqueId = xml.getIntAttribute("pluginUniqueId", 0);
        pluginData.isInstrument = xml.getBoolAttribute("isInstrument", false);
        pluginData.pluginManufacturer = xml.getStringAttribute("pluginManufacturer");
        pluginData.pluginVersion = xml.getStringAttribute("pluginVersion");
        return pluginData;
    }

    bool processHostedPluginCppGuard(
        juce::AudioPluginInstance& instance,
        juce::AudioBuffer<float>& audioBuffer,
        juce::MidiBuffer& midiMessages) noexcept
    {
        try
        {
            instance.processBlock(
                audioBuffer,
                midiMessages);

            return true;
        }
        catch (...)
        {
            return false;
        }
    }

    bool processHostedPluginCrashGuard(
        juce::AudioPluginInstance& instance,
        juce::AudioBuffer<float>& audioBuffer,
        juce::MidiBuffer& midiMessages) noexcept
    {
       #if JUCE_WINDOWS && defined(_MSC_VER)
        __try
        {
            return processHostedPluginCppGuard(
                instance,
                audioBuffer,
                midiMessages);
        }
        __except (1)
        {
            return false;
        }
       #else
        return processHostedPluginCppGuard(
            instance,
            audioBuffer,
            midiMessages);
       #endif
    }
}

const juce::String PluginCore::advancedAudioInputNodeId { "AUDIO_INPUT" };
const juce::String PluginCore::advancedMainOutputNodeId { "MAIN" };

PluginCore::PluginCore()
{
    const auto presencePacket =
        seqwencer_bridge::encodePhiPresence();

    seqwencerPresenceMessage =
        juce::MidiMessage::createSysExMessage(
            presencePacket.data(),
            static_cast<int>(presencePacket.size()));

    macroCurrentValues.fill(0.0f);

    sessionDocument.clear();
    statusText = "Ready";

    std::atomic_store_explicit(
        &resolvedAdvancedGraph,
        std::shared_ptr<const ResolvedAdvancedGraph>(
            std::make_shared<ResolvedAdvancedGraph>()),
        std::memory_order_release);

    addTab("Empty");
    setSelectedTabIndex(0);
    tabModel.selectTab(0);
    rebuildTabModelFromHostedTabs();
}

juce::String PluginCore::makePluginQuarantineKey(const SessionPluginData& pluginData)
{
    return makePluginQuarantineKeyFromData(pluginData);
}

juce::String PluginCore::makePluginQuarantineDisplayName(const SessionPluginData& pluginData)
{
    return makePluginQuarantineDisplayNameFromData(pluginData);
}

bool PluginCore::isPluginQuarantined(const SessionPluginData& pluginData, juce::String* reason) const
{
    const auto key = makePluginQuarantineKey(pluginData);

    if (key.trim().isEmpty())
        return false;

    const auto storedReason = pluginQuarantineReasons[key];

    if (storedReason.isEmpty())
        return false;

    if (reason != nullptr)
        *reason = storedReason;

    return true;
}

void PluginCore::quarantinePlugin(const SessionPluginData& pluginData, const juce::String& reason)
{
    const auto key = makePluginQuarantineKey(pluginData);

    if (key.trim().isEmpty())
        return;

    const auto displayName = makePluginQuarantineDisplayName(pluginData);
    const auto reasonToStore = reason.trim().isNotEmpty() ? reason.trim()
                                                          : "Plugin load/restore failed";

    pluginQuarantineReasons.set(key, reasonToStore);

    DebugLog::write("[PluginQuarantine] blocked for this session | plugin="
                    + displayName
                    + " | reason="
                    + reasonToStore);
}

void PluginCore::clearPluginQuarantine(const SessionPluginData& pluginData)
{
    const auto key = makePluginQuarantineKey(pluginData);

    if (key.trim().isNotEmpty())
        pluginQuarantineReasons.remove(juce::StringRef(key));
}

void PluginCore::clearPluginQuarantine()
{
    pluginQuarantineReasons.clear();
}

juce::String PluginCore::getPluginQuarantineReport() const
{
    juce::String report;

    for (int i = 0; i < pluginQuarantineReasons.size(); ++i)
    {
        report << pluginQuarantineReasons.getAllKeys()[i]
               << " | "
               << pluginQuarantineReasons.getAllValues()[i]
               << "\n";
    }

    return report;
}

void PluginCore::setLastPresetLoadReport(const juce::String& reportText, bool hadIssues)
{
    lastPresetLoadReportText = reportText;
    lastPresetLoadReportHadProblems = hadIssues;
}

void PluginCore::clearLastPresetLoadReport()
{
    lastPresetLoadReportText.clear();
    lastPresetLoadReportHadProblems = false;
}

bool PluginCore::hasLastPresetLoadReport() const
{
    return lastPresetLoadReportText.trim().isNotEmpty();
}

bool PluginCore::lastPresetLoadReportHadIssues() const
{
    return lastPresetLoadReportHadProblems;
}

juce::String PluginCore::getLastPresetLoadReport() const
{
    return lastPresetLoadReportText;
}

void PluginCore::clearTabRestoreIssue(HostedTabState& tab)
{
    tab.restoreIssueActive = false;
    tab.restoreIssueMissingPlugin = false;
    tab.restoreIssueFailedPlugin = false;
    tab.restoreIssueTitle.clear();
    tab.restoreIssueMessage.clear();
    tab.restoreIssueType = PluginSlotType::Empty;
    tab.restoreIssueHasPluginData = false;
    tab.restoreIssuePluginData = {};
}

void PluginCore::setTabRestoreIssue(int tabIndex,
                                    const SessionPluginData& pluginData,
                                    bool isMissingPlugin,
                                    const juce::String& message)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr)
        return;

    const auto title = makeRestoreIssueTabTitle(pluginData, tab->tabName);

    tab->restoreIssueActive = true;
    tab->restoreIssueMissingPlugin = isMissingPlugin;
    tab->restoreIssueFailedPlugin = ! isMissingPlugin;
    tab->restoreIssueTitle = title;
    tab->restoreIssueMessage = message.trim().isNotEmpty() ? message.trim()
                                                           : "This plugin could not be restored.";
    tab->restoreIssueType = pluginData.isInstrument ? PluginSlotType::Synth
                                                     : PluginSlotType::FX;
    tab->restoreIssueHasPluginData = true;
    tab->restoreIssuePluginData = pluginData;
    tab->tabName = title;
}

bool PluginCore::tabNeedsAttention(int tabIndex) const
{
    return juce::isPositiveAndBelow(tabIndex, hostedTabs.size())
        && hostedTabs[tabIndex] != nullptr
        && hostedTabs[tabIndex]->restoreIssueActive;
}

bool PluginCore::tabHasMissingPluginIssue(int tabIndex) const
{
    return tabNeedsAttention(tabIndex)
        && hostedTabs[tabIndex]->restoreIssueMissingPlugin;
}

bool PluginCore::tabHasFailedPluginIssue(int tabIndex) const
{
    return tabNeedsAttention(tabIndex)
        && hostedTabs[tabIndex]->restoreIssueFailedPlugin;
}

juce::String PluginCore::getTabAttentionTitle(int tabIndex) const
{
    if (! tabNeedsAttention(tabIndex))
        return {};

    return hostedTabs[tabIndex]->restoreIssueTitle;
}

juce::String PluginCore::getTabAttentionMessage(int tabIndex) const
{
    if (! tabNeedsAttention(tabIndex))
        return {};

    return hostedTabs[tabIndex]->restoreIssueMessage;
}

void PluginCore::beginPluginLoadCrashMarker(const SessionPluginData& pluginData, int tabIndex)
{
    juce::XmlElement marker("PolyHostPluginLoadMarker");
    marker.setAttribute("tabIndex", tabIndex);
    marker.setAttribute("displayName", makePluginQuarantineDisplayName(pluginData));
    marker.setAttribute("key", makePluginQuarantineKey(pluginData));
    marker.setAttribute("startedAt", juce::Time::getCurrentTime().toString(true, true));
    writePluginDataToXml(marker, pluginData);
    writeXmlAtomically(marker, getPluginLoadCrashMarkerFile());
}

void PluginCore::clearPluginLoadCrashMarker()
{
    getPluginLoadCrashMarkerFile().deleteFile();
}

void PluginCore::importUnclosedPluginLoadCrashMarker(juce::StringArray& warnings)
{
    auto markerFile = getPluginLoadCrashMarkerFile();

    if (! markerFile.existsAsFile())
        return;

    std::unique_ptr<juce::XmlElement> marker(juce::XmlDocument::parse(markerFile));
    markerFile.deleteFile();

    if (marker == nullptr || ! marker->hasTagName("PolyHostPluginLoadMarker"))
        return;

    const auto pluginData = readPluginDataFromXml(*marker);
    const auto displayName = marker->getStringAttribute("displayName",
                                                        makePluginQuarantineDisplayName(pluginData));
    const auto startedAt = marker->getStringAttribute("startedAt");

    juce::String reason = "Previous plugin load/restore did not complete";

    if (startedAt.isNotEmpty())
        reason << " (started " << startedAt << ")";

    quarantinePlugin(pluginData, reason);
    warnings.add("Quarantined plugin after previous interrupted load/restore: " + displayName);
}

void PluginCore::ensurePluginFormatsInitialised()
{
    if (pluginFormatsInitialised)
        return;

   #if JUCE_PLUGINHOST_VST3
    formatManager.addFormat(std::make_unique<juce::VST3PluginFormat>());
   #endif

   #if JUCE_PLUGINHOST_VST
    formatManager.addFormat(std::make_unique<juce::VSTPluginFormat>());
   #endif

    pluginFormatsInitialised = true;
}

PluginCore::~PluginCore()
{
    clearPluginLoadCrashMarker();
    playbackPrepared.store(false);
    discardClosedTabUndoState();

    for (auto* tab : hostedTabs)
    {
        if (tab == nullptr)
            continue;

        detachFromHostedPlugin(tab->pluginInstance.get());
        disposeHostedPluginInstance(*tab, "PluginCore destructor");
    }

    hostedTabs.clear();
}

void PluginCore::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    playbackPrepared.store(false);

    currentSampleRate = sampleRate;
    currentBlockSize = samplesPerBlock;

    hostBufferSampleCapacity =
        juce::jmax(1, samplesPerBlock);

    hostInputScratchBuffer.setSize(
        hostBufferChannelCapacity,
        hostBufferSampleCapacity,
        false,
        true,
        false);

    finalOutputScratchBuffer.setSize(
        hostBufferChannelCapacity,
        hostBufferSampleCapacity,
        false,
        true,
        false);

    hostInputScratchBuffer.clear();
    finalOutputScratchBuffer.clear();

    for (auto& auxBuffer : advancedAuxOutputScratchBuffers)
    {
        auxBuffer.setSize(hostBufferChannelCapacity,
                          hostBufferSampleCapacity,
                          false,
                          true,
                          false);
        auxBuffer.clear();
    }

    hostMidiInputScratchBuffer.clear();
    hostMidiInputScratchBuffer.ensureSize(
        64 * 1024);

    advancedMidiMergeScratchBuffer.clear();
    advancedMidiMergeScratchBuffer.ensureSize(
        64 * 1024);

    midiReleaseResetScratchBuffer.clear();
    midiReleaseResetScratchBuffer.ensureSize(
        8 * 1024);

    for (int channel = 1;
         channel <= 16;
         ++channel)
    {
        midiReleaseResetScratchBuffer.addEvent(
            juce::MidiMessage::controllerEvent(
                channel,
                64,
                0),
            0);

        midiReleaseResetScratchBuffer.addEvent(
            juce::MidiMessage::controllerEvent(
                channel,
                66,
                0),
            0);

        midiReleaseResetScratchBuffer.addEvent(
            juce::MidiMessage::controllerEvent(
                channel,
                67,
                0),
            0);

        midiReleaseResetScratchBuffer.addEvent(
            juce::MidiMessage::controllerEvent(
                channel,
                121,
                0),
            0);

        midiReleaseResetScratchBuffer.addEvent(
            juce::MidiMessage::controllerEvent(
                channel,
                123,
                0),
            0);

        midiReleaseResetScratchBuffer.addEvent(
            juce::MidiMessage::controllerEvent(
                channel,
                120,
                0),
            0);
    }

    midiPanicScratchBuffer.clear();
    midiPanicScratchBuffer.ensureSize(
        8 * 1024);

    midiPanicScratchBuffer.addEvents(
        midiReleaseResetScratchBuffer,
        0,
        1,
        0);

    pendingMidiReleaseReset.store(
        false,
        std::memory_order_relaxed);

    pendingMidiPanic.store(
        false,
        std::memory_order_relaxed);

    midiOutputResetReady.store(
        false,
        std::memory_order_relaxed);

    fxIndexScratch.clearQuick();
    fxIndexScratch.ensureStorageAllocated(
        hostedTabs.size());
    synthIndexScratch.clearQuick();
    synthIndexScratch.ensureStorageAllocated(
        hostedTabs.size());
    midiProcessorIndexScratch.clearQuick();
    midiProcessorIndexScratch.ensureStorageAllocated(
        hostedTabs.size());
    advancedFxOrderScratch.clearQuick();
    advancedFxOrderScratch.ensureStorageAllocated(hostedTabs.size());
    advancedFxPendingScratch.clearQuick();
    advancedFxPendingScratch.ensureStorageAllocated(hostedTabs.size());

    for (auto* tab : hostedTabs)
    {
        if (tab == nullptr)
            continue;

        tab->midiScratchBuffer.clear();
        tab->midiScratchBuffer.ensureSize(
            64 * 1024);

        tab->midiInputScratchBuffer.clear();
        tab->midiInputScratchBuffer.ensureSize(
            64 * 1024);

        tab->advancedMidiPreviousOutputBuffer.clear();
        tab->advancedMidiPreviousOutputBuffer.ensureSize(
            64 * 1024);
        tab->advancedMidiPreviousOutputReady = false;

        tab->hasProducedGeneratedMidi = false;

        const float outputGainLinear =
            juce::Decibels::decibelsToGain(
                tab->outputGainDb.load(
                    std::memory_order_acquire));

        tab->outputGainLinear.reset(
            sampleRate,
            0.02);

        tab->outputGainLinear.setCurrentAndTargetValue(
            outputGainLinear);
        tab->bypassedThisBlock = tab->bypassed.load(std::memory_order_acquire);
        tab->bypassTransition.reset(sampleRate, tab->bypassedThisBlock);
        tab->bypassReleasePending = false;
        tab->bypassNeedsInitialisation.store(false, std::memory_order_release);

        const bool pluginCanBeCalled =
            tab->pluginInstance != nullptr
            && ! tab->processingQuarantined.load(
                std::memory_order_acquire);

        if (pluginCanBeCalled)
        {
            prepareHostedPluginInstance(
                *tab->pluginInstance,
                tab->needsLegacyThornVst3Compatibility,
                sampleRate,
                samplesPerBlock);

            refreshHostedPluginCapabilities(*tab);
        }

        resizeHostedTabScratchBuffers(*tab);
    }

    if (advancedRoutingInitialised)
        publishAdvancedRoutingGraph();

    playbackPrepared.store(true);
}

void PluginCore::releaseResources()
{
    playbackPrepared.store(false);

    for (auto* tab : hostedTabs)
    {
        if (tab == nullptr)
            continue;

        if (tab->pluginInstance != nullptr
            && ! tab->processingQuarantined.load(
                std::memory_order_acquire))
        {
            tab->pluginInstance->releaseResources();
        }
    }
}

void PluginCore::processBlock(juce::AudioBuffer<float>& buffer,
                              juce::MidiBuffer& midiMessages,
                              juce::AudioPlayHead* playHead)
{
    const int numSamples = buffer.getNumSamples();
    const int hostChannels = buffer.getNumChannels();

    if (! playbackPrepared.load())
    {
        midiMessages.clear();
        return;
    }

    hostMidiInputScratchBuffer.clear();

    bool midiReleaseResetRequested = false;
    bool midiPanicRequested = false;

    if (numSamples > 0)
    {
        hostMidiInputScratchBuffer.addEvents(
            midiMessages,
            0,
            numSamples,
            0);

        midiReleaseResetRequested =
            pendingMidiReleaseReset.exchange(
                false,
                std::memory_order_acq_rel);

        // Snapshot the UI request once per block. Keep the legacy global MIDI
        // release only for a source that actually generates downstream MIDI.
        for (auto* tab : hostedTabs)
        {
            if (tab == nullptr)
                continue;
            tab->bypassedThisBlock = tab->bypassed.load(std::memory_order_acquire);
            if (tab->bypassNeedsInitialisation.exchange(false, std::memory_order_acq_rel))
            {
                tab->bypassTransition.reset(currentSampleRate, tab->bypassedThisBlock);
                tab->bypassReleasePending = false;
                continue;
            }
            if (! tab->bypassTransition.setBypassed(tab->bypassedThisBlock))
                continue;

            const bool midiOnly = tab->pluginInputChannelCount == 0
                               && tab->pluginOutputChannelCount == 0;
            if (tab->bypassedThisBlock
                && (tab->hasProducedGeneratedMidi || (midiOnly && tab->pluginProducesMidi)))
                midiReleaseResetRequested = true;

            if (midiOnly)
                tab->bypassTransition.reset(currentSampleRate, tab->bypassedThisBlock);

            tab->bypassReleasePending = tab->bypassedThisBlock && ! midiOnly
                && tab->pluginInstance != nullptr
                && (tab->pluginType == PluginSlotType::Synth
                    || tab->pluginAcceptsMidi);
        }

        midiPanicRequested =
            pendingMidiPanic.exchange(
                false,
                std::memory_order_acq_rel);

        if (midiPanicRequested
            || midiReleaseResetRequested)
        {
            midiOutputResetReady.store(
                true,
                std::memory_order_release);
        }

        if (midiPanicRequested)
        {
            hostMidiInputScratchBuffer.addEvents(
                midiPanicScratchBuffer,
                0,
                numSamples,
                0);
        }
        else if (midiReleaseResetRequested)
        {
            hostMidiInputScratchBuffer.addEvents(
                midiReleaseResetScratchBuffer,
                0,
                numSamples,
                0);
        }
    }

    midiMessages.clear();

    if (midiPanicRequested)
    {
        midiMessages.addEvents(
            midiPanicScratchBuffer,
            0,
            numSamples,
            0);
    }
    else if (midiReleaseResetRequested)
    {
        midiMessages.addEvents(
            midiReleaseResetScratchBuffer,
            0,
            numSamples,
            0);
    }

    if (hostedTabs.isEmpty())
        return;

    if (numSamples <= 0 || hostChannels <= 0)
        return;

    for (auto* tab : hostedTabs)
    {
        if (tab == nullptr)
            continue;

        tab->midiRouteReadyThisBlock = false;
        tab->midiPreprocessedThisBlock = false;
    }

    const bool usingAdvancedRouting =
        getRoutingMode() == RoutingMode::Advanced;

    const auto advancedGraph =
        std::atomic_load_explicit(
            &resolvedAdvancedGraph,
            std::memory_order_acquire);

    auto containsNonFiniteSamples =
        [](const juce::AudioBuffer<float>& audioBuffer) noexcept
        {
            for (int channel = 0;
                 channel < audioBuffer.getNumChannels();
                 ++channel)
            {
                const auto* samples =
                    audioBuffer.getReadPointer(channel);

                for (int sample = 0;
                     sample < audioBuffer.getNumSamples();
                     ++sample)
                {
                    if (! std::isfinite(samples[sample]))
                        return true;
                }
            }

            return false;
        };

    auto clearAndRecordInvalidAudio =
        [this, &containsNonFiniteSamples](
            juce::AudioBuffer<float>& audioBuffer,
            int tabIndex) noexcept -> bool
        {
            if (! containsNonFiniteSamples(audioBuffer))
                return false;

            audioBuffer.clear();

            lastInvalidAudioTabIndex.store(
                tabIndex,
                std::memory_order_relaxed);

            invalidAudioBlockCount.fetch_add(
                1,
                std::memory_order_relaxed);

            return true;
        };

    auto applyTabOutputGain =
        [numSamples](HostedTabState& tabState,
                     juce::AudioBuffer<float>& audioBuffer) noexcept
        {
            const float requestedGain =
                juce::Decibels::decibelsToGain(
                    tabState.outputGainDb.load(
                        std::memory_order_acquire));

            if (tabState.outputGainLinear.getTargetValue()
                != requestedGain)
            {
                tabState.outputGainLinear.setTargetValue(
                    requestedGain);
            }

            tabState.outputGainLinear.applyGain(
                audioBuffer,
                numSamples);
        };

    auto applyBypassMix =
        [numSamples](HostedTabState& tab, juce::AudioBuffer<float>& wet,
                     const juce::AudioBuffer<float>* dry)
        {
            auto& transition = tab.bypassTransition;
            if (transition.isFullyWet())
                return;
            if (transition.isFullyBypassed())
            {
                if (dry == nullptr)
                    wet.clear();
                else
                    for (int ch = 0; ch < wet.getNumChannels(); ++ch)
                        wet.copyFrom(ch, 0, *dry, ch, 0, numSamples);
                return;
            }
            for (int sample = 0; sample < numSamples; ++sample)
            {
                const float amount = transition.nextWet();
                for (int ch = 0; ch < wet.getNumChannels(); ++ch)
                {
                    const float drySample = dry != nullptr ? dry->getSample(ch, sample) : 0.0f;
                    wet.setSample(ch, sample, phi::BypassTransition::mix(
                        wet.getSample(ch, sample), drySample, amount));
                }
            }
        };

    auto releaseMutedTab =
        [this, numSamples](HostedTabState& tab, juce::MidiBuffer& midi)
        {
            if (tab.bypassReleasePending && tab.bypassTransition.isFullyBypassed())
            {
                // The tab is already silent/dry: hard note release can no
                // longer interrupt its audible fade, or affect other tabs.
                midi.addEvents(midiReleaseResetScratchBuffer, 0, numSamples, 0);
                tab.bypassReleasePending = false;
            }
        };

    auto midiEventsMatch =
        [](const auto& lhsMetadata,
           const auto& rhsMetadata) noexcept
        {
            if (lhsMetadata.samplePosition
                != rhsMetadata.samplePosition)
            {
                return false;
            }

            const auto& lhsMessage =
                lhsMetadata.getMessage();

            const auto& rhsMessage =
                rhsMetadata.getMessage();

            const int dataSize =
                lhsMessage.getRawDataSize();

            if (dataSize
                != rhsMessage.getRawDataSize())
            {
                return false;
            }

            if (dataSize <= 0)
                return true;

            return std::memcmp(
                       lhsMessage.getRawData(),
                       rhsMessage.getRawData(),
                       static_cast<size_t>(
                           dataSize))
                == 0;
        };

    auto isMidiReleaseMessage =
        [](const juce::MidiMessage& message) noexcept
        {
            if (message.isNoteOff())
                return true;

            if (! message.isController())
                return false;

            const int controller =
                message.getControllerNumber();

            const int value =
                message.getControllerValue();

            return (controller == 64 && value < 64)
                || (controller == 66 && value < 64)
                || (controller == 67 && value < 64)
                || controller == 120
                || controller == 121
                || controller == 123;
        };

    auto appendGeneratedMidiEvents =
        [this,
         &midiMessages,
         &midiEventsMatch,
         &isMidiReleaseMessage](
            const juce::MidiBuffer& processedMidi,
            const juce::MidiBuffer& inputMidi,
            auto& tabState) -> bool
        {
            int processedEventCount = 0;
            int releaseEventCount = 0;

            for (const auto metadata :
                 processedMidi)
            {
                ++processedEventCount;

                if (isMidiReleaseMessage(
                        metadata.getMessage()))
                {
                    ++releaseEventCount;
                }
            }

            tabState.diagnosticLastMidiEventCount.store(
                processedEventCount,
                std::memory_order_relaxed);

            tabState.diagnosticLastReleaseEventCount.store(
                releaseEventCount,
                std::memory_order_relaxed);

            int recordedMaxMidiEvents =
                tabState.diagnosticMaxMidiEventCount.load(
                    std::memory_order_relaxed);

            while (processedEventCount > recordedMaxMidiEvents
                   && ! tabState.diagnosticMaxMidiEventCount
                            .compare_exchange_weak(
                                recordedMaxMidiEvents,
                                processedEventCount,
                                std::memory_order_relaxed,
                                std::memory_order_relaxed))
            {
            }

            int recordedMaxReleaseEvents =
                tabState.diagnosticMaxReleaseEventCount.load(
                    std::memory_order_relaxed);

            while (releaseEventCount > recordedMaxReleaseEvents
                   && ! tabState.diagnosticMaxReleaseEventCount
                            .compare_exchange_weak(
                                recordedMaxReleaseEvents,
                                releaseEventCount,
                                std::memory_order_relaxed,
                                std::memory_order_relaxed))
            {
            }

            constexpr int hostedPanicBurstThreshold =
                64;

            const bool isHostedPanicBurst =
                releaseEventCount
                    >= hostedPanicBurstThreshold
                && releaseEventCount * 4
                    >= processedEventCount * 3;

            if (isHostedPanicBurst)
            {
                tabState.diagnosticHostedPanicDetections.fetch_add(
                    1,
                    std::memory_order_relaxed);

                tabState.diagnosticPanicProcessMicros.store(
                    tabState.diagnosticLastProcessMicros.load(
                        std::memory_order_relaxed),
                    std::memory_order_relaxed);

                tabState.diagnosticPanicMidiEventCount.store(
                    processedEventCount,
                    std::memory_order_relaxed);

                tabState.diagnosticPanicReleaseEventCount.store(
                    releaseEventCount,
                    std::memory_order_relaxed);

                tabState.diagnosticPanicInvalidAudio.store(
                    tabState.diagnosticLastInvalidAudio.load(
                        std::memory_order_relaxed),
                    std::memory_order_relaxed);

                tabState.diagnosticPanicParameterCallbacks.store(
                    tabState.diagnosticLastBlockParameterCallbacks.load(
                        std::memory_order_relaxed),
                    std::memory_order_relaxed);

                tabState.diagnosticPanicProcessorChangedCallbacks.store(
                    tabState.diagnosticLastBlockProcessorChangedCallbacks.load(
                        std::memory_order_relaxed),
                    std::memory_order_relaxed);

                midiOutputResetReady.store(
                    true,
                    std::memory_order_release);

                tabState.hasProducedGeneratedMidi =
                    false;

                return true;
            }

            int processedEventIndex = 0;

            for (const auto processedMetadata :
                 processedMidi)
            {
                const auto& message =
                    processedMetadata.getMessage();

                auto browserSerialPairMask = 0;
                if (message.isSysEx()
                    && seqwencer_bridge::decodeTargetBrowserRequest(
                        reinterpret_cast<const std::uint8_t*>(
                            message.getSysExData()),
                        static_cast<std::size_t>(
                            message.getSysExDataSize()),
                        browserSerialPairMask))
                {
                    seqwencerSerialPairMask.store(
                        browserSerialPairMask,
                        std::memory_order_release);
                    seqwencerTargetBrowserRequestPending.store(
                        browserSerialPairMask,
                        std::memory_order_release);
                    seqwencerBridgeMessageCount.fetch_add(
                        1,
                        std::memory_order_relaxed);
                    ++processedEventIndex;
                    continue;
                }

                int bridgeSourceLane = 0;
                int bridgeMacroIndex = 0;
                float bridgeValue = 0.0f;
                bool bridgeBipolar = false;
                bool bridgeActive = false;
                int bridgeSerialPairMask = 0;

                if (message.isSysEx()
                    && seqwencer_bridge::decodeLaneValue(
                        reinterpret_cast<const std::uint8_t*>(
                            message.getSysExData()),
                        static_cast<std::size_t>(
                            message.getSysExDataSize()),
                        bridgeSourceLane,
                        bridgeBipolar,
                        bridgeActive,
                        bridgeValue,
                        bridgeSerialPairMask))
                {
                    seqwencerSerialPairMask.store(
                        bridgeSerialPairMask,
                        std::memory_order_release);
                    applySeqwencerLaneValue(
                        bridgeSourceLane,
                        bridgeBipolar,
                        bridgeActive,
                        bridgeValue);
                    seqwencerBridgeMessageCount.fetch_add(
                        1,
                        std::memory_order_relaxed);
                    ++processedEventIndex;
                    continue;
                }

                if (message.isSysEx()
                    && seqwencer_bridge::decodeModulationValue(
                        reinterpret_cast<const std::uint8_t*>(
                            message.getSysExData()),
                        static_cast<std::size_t>(
                            message.getSysExDataSize()),
                        bridgeSourceLane,
                        bridgeMacroIndex,
                        bridgeValue))
                {
                    juce::ignoreUnused(bridgeSourceLane);
                    setMacroValueFromSeqwencerBridge(
                        bridgeMacroIndex,
                        bridgeValue);
                    seqwencerBridgeMessageCount.fetch_add(
                        1,
                        std::memory_order_relaxed);
                    ++processedEventIndex;
                    continue;
                }

                int matchingInputCount = 0;

                for (const auto inputMetadata :
                     inputMidi)
                {
                    if (midiEventsMatch(
                            processedMetadata,
                            inputMetadata))
                    {
                        ++matchingInputCount;
                    }
                }

                int matchingProcessedCount = 0;
                int comparisonIndex = 0;

                for (const auto comparisonMetadata :
                     processedMidi)
                {
                    if (comparisonIndex
                        > processedEventIndex)
                    {
                        break;
                    }

                    if (midiEventsMatch(
                            processedMetadata,
                            comparisonMetadata))
                    {
                        ++matchingProcessedCount;
                    }

                    ++comparisonIndex;
                }

                const bool isAdditionalEvent =
                    matchingProcessedCount
                    > matchingInputCount;

                if (isAdditionalEvent)
                {
                    tabState.hasProducedGeneratedMidi =
                        true;
                }

                const bool shouldAppend =
                    isAdditionalEvent
                    || (tabState.hasProducedGeneratedMidi
                        && isMidiReleaseMessage(message));

                if (shouldAppend)
                {
                    midiMessages.addEvent(
                        message,
                        processedMetadata.samplePosition);
                }

                ++processedEventIndex;
            }

            return false;
        };

    auto findSimpleMidiSourceBeforeTab =
        [this] (int tabIndex) -> const juce::MidiBuffer&
        {
            const int sourceIndex =
                phi_midi_routing::findLatestReadySourceBefore(
                    tabIndex,
                    [this] (int candidateIndex)
                    {
                        auto* sourceTab =
                            hostedTabs[candidateIndex];
                        return sourceTab != nullptr
                            && sourceTab->midiRouteReadyThisBlock;
                    });

            if (sourceIndex >= 0)
            {
                auto* sourceTab = hostedTabs[sourceIndex];

                if (phi_midi_routing::shouldUsePreservedInputForDownstream(
                        getHostedTabType(sourceIndex)
                            == PluginSlotType::Synth,
                        sourceTab->midiPreprocessedThisBlock,
                        sourceTab->hasProducedGeneratedMidi))
                {
                    return sourceTab->midiInputScratchBuffer;
                }

                return sourceTab->midiScratchBuffer;
            }

            return hostMidiInputScratchBuffer;
        };

    auto findMidiSourceForTab =
        [this,
         usingAdvancedRouting,
         &advancedGraph,
         &findSimpleMidiSourceBeforeTab]
        (int tabIndex) -> const juce::MidiBuffer&
        {
            if (! usingAdvancedRouting
                || advancedGraph == nullptr)
            {
                return findSimpleMidiSourceBeforeTab(
                    tabIndex);
            }

            advancedMidiMergeScratchBuffer.clear();

            for (const auto& connection :
                 advancedGraph->midiConnections)
            {
                if (connection.destinationTabIndex
                    != tabIndex)
                {
                    continue;
                }

                if (connection.sourceTabIndex < 0)
                {
                    advancedMidiMergeScratchBuffer.addEvents(
                        hostMidiInputScratchBuffer,
                        0,
                        -1,
                        0);
                    continue;
                }

                if (! juce::isPositiveAndBelow(
                        connection.sourceTabIndex,
                        hostedTabs.size()))
                {
                    continue;
                }

                const auto* sourceTab =
                    hostedTabs[connection.sourceTabIndex];

                if (sourceTab == nullptr)
                {
                    continue;
                }

                if (! sourceTab->midiRouteReadyThisBlock)
                {
                    if (sourceTab
                            ->advancedMidiPreviousOutputReady)
                    {
                        advancedMidiMergeScratchBuffer.addEvents(
                            sourceTab
                                ->advancedMidiPreviousOutputBuffer,
                            0,
                            -1,
                            0);
                    }

                    continue;
                }

                const auto& sourceMidi =
                    ! sourceTab->bypassedThisBlock && sourceTab->hasProducedGeneratedMidi
                        ? sourceTab->midiScratchBuffer
                        : sourceTab->midiInputScratchBuffer;

                advancedMidiMergeScratchBuffer.addEvents(
                    sourceMidi,
                    0,
                    -1,
                    0);
            }

            return advancedMidiMergeScratchBuffer;
        };

    auto isMidiOnlyProcessor =
        [this] (int tabIndex) noexcept
        {
            if (! juce::isPositiveAndBelow(
                    tabIndex,
                    hostedTabs.size()))
            {
                return false;
            }

            auto* tab = hostedTabs[tabIndex];

            if (tab == nullptr
                || tab->pluginInstance == nullptr
                || tab->bypassedThisBlock
                || tab->processingQuarantined.load(
                    std::memory_order_acquire))
            {
                return false;
            }

            return phi_midi_routing::isMidiOnlyProcessor(
                tab->bypassedThisBlock,
                tab->processingQuarantined.load(
                    std::memory_order_acquire),
                tab->pluginProducesMidi
                    || tab->hasProducedGeneratedMidi,
                tab->pluginInputChannelCount,
                tab->pluginOutputChannelCount);
        };

    if (hostChannels > hostBufferChannelCapacity
        || numSamples > hostBufferSampleCapacity)
    {
        return;
    }

    hostInputScratchBuffer.setSize(
        hostChannels,
        numSamples,
        false,
        false,
        true);

    finalOutputScratchBuffer.setSize(
        hostChannels,
        numSamples,
        false,
        false,
        true);

    auto& hostInput =
        hostInputScratchBuffer;

    auto& finalOutput =
        finalOutputScratchBuffer;

    hostInput.makeCopyOf(buffer, true);
    finalOutput.clear();

    for (auto& auxBuffer : advancedAuxOutputScratchBuffers)
    {
        auxBuffer.setSize(hostChannels,
                          numSamples,
                          false,
                          false,
                          true);
        auxBuffer.clear();
    }

    auto& fxIndices =
        fxIndexScratch;

    auto& synthIndices =
        synthIndexScratch;

    fxIndices.clearQuick();
    synthIndices.clearQuick();

    for (int i = 0; i < hostedTabs.size(); ++i)
    {
        auto* tab = hostedTabs[i];

        if (tab != nullptr
            && tab->pluginInstance != nullptr
            && getHostedTabType(i)
                   == PluginSlotType::Synth
            && ! tab->processingQuarantined.load(
                    std::memory_order_acquire))
        {
            synthIndices.add(i);
        }
    }

    for (int i = 0; i < hostedTabs.size(); ++i)
    {
        auto* tab = hostedTabs[i];

        if (tab == nullptr
            || (! usingAdvancedRouting
                && ((tab->bypassedThisBlock && tab->bypassTransition.isFullyBypassed()
                     && ! tab->bypassReleasePending)
                    || tab->processingQuarantined.load(
                        std::memory_order_acquire))))
        {
            continue;
        }

        if (getHostedTabType(i) != PluginSlotType::FX
            || tab->pluginInstance == nullptr)
        {
            continue;
        }

        const int totalInputChannels =
            tab->pluginInputChannelCount;

        const int totalOutputChannels =
            tab->pluginOutputChannelCount;

        const int processChannels =
            juce::jmax(
                hostChannels,
                juce::jmax(
                    totalInputChannels,
                    totalOutputChannels));

        if (processChannels
                > tab->audioScratchChannelCapacity
            || numSamples
                > tab->audioScratchSampleCapacity)
        {
            continue;
        }

        tab->audioScratchBuffer.setSize(
            processChannels,
            numSamples,
            false,
            false,
            true);

        tab->audioScratchBuffer.clear();

        tab->audioBypassScratchBuffer.setSize(
            processChannels,
            numSamples,
            false,
            false,
            true);

        tab->audioBypassScratchBuffer.clear();
        fxIndices.add(i);
    }

    if (usingAdvancedRouting
        && advancedGraph != nullptr
        && synthIndices.size() > 1)
    {
        auto& pendingSynths = advancedFxPendingScratch;
        auto& orderedSynths = advancedFxOrderScratch;
        pendingSynths.clearQuick();
        orderedSynths.clearQuick();
        pendingSynths.addArray(synthIndices);

        while (! pendingSynths.isEmpty())
        {
            int selectedPendingIndex = -1;

            for (int pendingIndex = 0;
                 pendingIndex < pendingSynths.size();
                 ++pendingIndex)
            {
                const int candidateTab =
                    pendingSynths[pendingIndex];
                bool hasUnprocessedMidiInput = false;

                for (const auto& connection :
                     advancedGraph->midiConnections)
                {
                    if (connection.destinationTabIndex
                            == candidateTab
                        && connection.sourceTabIndex >= 0
                        && pendingSynths.contains(
                            connection.sourceTabIndex))
                    {
                        hasUnprocessedMidiInput = true;
                        break;
                    }
                }

                if (! hasUnprocessedMidiInput)
                {
                    selectedPendingIndex = pendingIndex;
                    break;
                }
            }

            if (selectedPendingIndex < 0)
                selectedPendingIndex = 0;

            orderedSynths.add(
                pendingSynths.removeAndReturn(
                    selectedPendingIndex));
        }

        synthIndices.swapWith(orderedSynths);
    }

    if (usingAdvancedRouting
        && advancedGraph != nullptr
        && fxIndices.size() > 1)
    {
        auto& pendingFx = advancedFxPendingScratch;
        auto& orderedFx = advancedFxOrderScratch;
        pendingFx.clearQuick();
        orderedFx.clearQuick();
        pendingFx.addArray(fxIndices);

        while (! pendingFx.isEmpty())
        {
            int selectedPendingIndex = -1;

            for (int pendingIndex = 0;
                 pendingIndex < pendingFx.size();
                 ++pendingIndex)
            {
                const int candidateTab = pendingFx[pendingIndex];
                bool hasUnprocessedInput = false;

                for (const auto& connection :
                     advancedGraph->audioConnections)
                {
                    if (connection.destinationTabIndex
                            == candidateTab
                        && connection.sourceTabIndex >= 0
                        && pendingFx.contains(
                            connection.sourceTabIndex))
                    {
                        hasUnprocessedInput = true;
                        break;
                    }
                }

                if (! hasUnprocessedInput)
                {
                    for (const auto& connection :
                         advancedGraph->midiConnections)
                    {
                        if (connection.destinationTabIndex
                                == candidateTab
                            && connection.sourceTabIndex >= 0
                            && pendingFx.contains(
                                connection.sourceTabIndex))
                        {
                            hasUnprocessedInput = true;
                            break;
                        }
                    }
                }

                if (! hasUnprocessedInput)
                {
                    selectedPendingIndex = pendingIndex;
                    break;
                }
            }

            // Restored files are validated on editing, but this fallback also
            // keeps a manually edited cyclic preset from stalling audio.
            if (selectedPendingIndex < 0)
                selectedPendingIndex = 0;

            orderedFx.add(
                pendingFx.removeAndReturn(
                    selectedPendingIndex));
        }

        fxIndices.swapWith(orderedFx);
    }

    auto findNextPreparedFxTab =
        [&fxIndices](int startIndex) -> int
        {
            for (int i = 0;
                 i < fxIndices.size();
                 ++i)
            {
                const int tabIndex =
                    fxIndices[i];

                if (tabIndex > startIndex)
                    return tabIndex;
            }

            return -1;
        };

    auto addAudioBusToBuffer =
        [numSamples](juce::AudioBuffer<float>& destination,
                     int destinationChannelStart,
                     int destinationChannelCount,
                     const juce::AudioBuffer<float>& source,
                     int sourceChannelStart,
                     int sourceChannelCount)
        {
            const int availableDestinationChannels =
                juce::jmax(
                    0,
                    destination.getNumChannels()
                        - destinationChannelStart);
            const int availableSourceChannels =
                juce::jmax(
                    0,
                    source.getNumChannels()
                        - sourceChannelStart);
            const int channels =
                juce::jmin(
                    destinationChannelCount,
                    sourceChannelCount,
                    availableDestinationChannels,
                    availableSourceChannels);

            for (int channel = 0; channel < channels; ++channel)
            {
                destination.addFrom(destinationChannelStart + channel,
                                    0,
                                    source,
                                    sourceChannelStart + channel,
                                    0,
                                    numSamples);
            }
        };

    auto routeAdvancedAudio =
        [this,
         &advancedGraph,
         &finalOutput,
         &addAudioBusToBuffer, numSamples](
            int sourceTabIndex,
            const juce::AudioBuffer<float>& sourceBuffer)
        {
            if (advancedGraph == nullptr)
                return;

            for (const auto& feedback : advancedGraph->feedbackConnections)
            {
                const auto& c = feedback.route;
                if (c.sourceTabIndex != sourceTabIndex) continue;
                feedback.state->capture(numSamples, [&](int ch, int i)
                {
                    const int channel = c.sourceChannelStart + ch;
                    return channel < sourceBuffer.getNumChannels()
                        ? sourceBuffer.getSample(channel, i) : 0.0f;
                });
            }

            for (const auto& connection :
                 advancedGraph->audioConnections)
            {
                if (connection.sourceTabIndex != sourceTabIndex)
                    continue;

                if (connection.destinationOutputIndex == 0)
                {
                    addAudioBusToBuffer(
                        finalOutput,
                        connection.destinationChannelStart,
                        connection.destinationChannelCount,
                        sourceBuffer,
                        connection.sourceChannelStart,
                        connection.sourceChannelCount);
                }
                else if (connection.destinationOutputIndex > 0
                         && connection.destinationOutputIndex
                                <= advancedAuxOutputCount)
                {
                    addAudioBusToBuffer(
                        advancedAuxOutputScratchBuffers[
                            static_cast<size_t>(
                                connection.destinationOutputIndex - 1)],
                        connection.destinationChannelStart,
                        connection.destinationChannelCount,
                        sourceBuffer,
                        connection.sourceChannelStart,
                        connection.sourceChannelCount);
                }
                else if (juce::isPositiveAndBelow(
                             connection.destinationTabIndex,
                             hostedTabs.size()))
                {
                    auto* destinationTab =
                        hostedTabs[
                            connection.destinationTabIndex];

                    if (destinationTab != nullptr)
                    {
                        addAudioBusToBuffer(
                            destinationTab->audioScratchBuffer,
                            connection.destinationChannelStart,
                            connection.destinationChannelCount,
                            sourceBuffer,
                            connection.sourceChannelStart,
                            connection.sourceChannelCount);
                    }
                }
            }
        };

    // Delayed returns are injected before any FX executes, never into the
    // forward dependency graph. Missing destinations still consume their slots.
    if (usingAdvancedRouting && advancedGraph != nullptr)
        for (const auto& feedback : advancedGraph->feedbackConnections)
        {
            const auto& c = feedback.route;
            auto* tab = fxIndices.contains(c.destinationTabIndex)
                ? hostedTabs[c.destinationTabIndex] : nullptr;
            auto* dest = tab != nullptr ? &tab->audioScratchBuffer : nullptr;
            feedback.state->read(numSamples, [&](int ch, int i, float value)
            {
                const int channel = c.destinationChannelStart + ch;
                if (dest != nullptr && channel < dest->getNumChannels())
                    dest->addSample(channel, i, value);
            });
        }

    const int firstActiveFxTab =
        findNextPreparedFxTab(-1);

    if (usingAdvancedRouting)
    {
        routeAdvancedAudio(-1, hostInput);
    }
    else if (firstActiveFxTab >= 0)
    {
        auto* firstFxTab =
            hostedTabs[firstActiveFxTab];

        if (firstFxTab != nullptr)
        {
            auto& firstFxBuffer =
                firstFxTab->audioScratchBuffer;

            for (int ch = 0;
                 ch < hostChannels;
                 ++ch)
            {
                firstFxBuffer.addFrom(
                    ch,
                    0,
                    hostInput,
                    ch,
                    0,
                    numSamples);
            }
        }
    }
    else
    {
        finalOutput.makeCopyOf(
            hostInput,
            true);
    }

    // MIDI-only processors such as dedicated arpeggiators must run before the
    // synths beneath them.  Some legacy plug-ins identify themselves as
    // instruments rather than effects, so use their actual audio/MIDI
    // capabilities instead of their category.  They receive one MIDI-only
    // pass and are skipped by their normal synth/FX processing pass below.
    auto& midiProcessorIndices =
        midiProcessorIndexScratch;
    midiProcessorIndices.clearQuick();

    for (int i = 0; i < hostedTabs.size(); ++i)
    {
        if (isMidiOnlyProcessor(i))
            midiProcessorIndices.add(i);
    }

    if (usingAdvancedRouting
        && advancedGraph != nullptr
        && midiProcessorIndices.size() > 1)
    {
        auto& pendingProcessors = advancedFxPendingScratch;
        auto& orderedProcessors = advancedFxOrderScratch;
        pendingProcessors.clearQuick();
        orderedProcessors.clearQuick();
        pendingProcessors.addArray(midiProcessorIndices);

        while (! pendingProcessors.isEmpty())
        {
            int selectedPendingIndex = -1;

            for (int pendingIndex = 0;
                 pendingIndex < pendingProcessors.size();
                 ++pendingIndex)
            {
                const int candidateTab =
                    pendingProcessors[pendingIndex];
                bool hasUnprocessedInput = false;

                for (const auto& connection :
                     advancedGraph->midiConnections)
                {
                    if (connection.destinationTabIndex
                            == candidateTab
                        && connection.sourceTabIndex >= 0
                        && pendingProcessors.contains(
                            connection.sourceTabIndex))
                    {
                        hasUnprocessedInput = true;
                        break;
                    }
                }

                if (! hasUnprocessedInput)
                {
                    selectedPendingIndex = pendingIndex;
                    break;
                }
            }

            if (selectedPendingIndex < 0)
                selectedPendingIndex = 0;

            orderedProcessors.add(
                pendingProcessors.removeAndReturn(
                    selectedPendingIndex));
        }

        midiProcessorIndices.swapWith(
            orderedProcessors);
    }

    for (int midiProcessorListIndex = 0;
         midiProcessorListIndex
             < midiProcessorIndices.size();
         ++midiProcessorListIndex)
    {
        const int i =
            midiProcessorIndices[
                midiProcessorListIndex];

        auto* tab = hostedTabs[i];
        auto* instance = tab->pluginInstance.get();
        tab->midiPreprocessedThisBlock = true;

        auto& routedMidi = tab->midiScratchBuffer;
        buildMidiBufferForTab(
            i,
            findMidiSourceForTab(i),
            routedMidi);

        auto& inputMidi = tab->midiInputScratchBuffer;
        inputMidi.clear();
        inputMidi.addEvents(
            routedMidi,
            0,
            numSamples,
            0);

        auto& dummyAudio = tab->audioBypassScratchBuffer;
        dummyAudio.setSize(
            hostChannels,
            numSamples,
            false,
            false,
            true);
        dummyAudio.clear();

        const auto parameterCallbacksBefore =
            tab->diagnosticParameterCallbacks.load(
                std::memory_order_relaxed);
        const auto processorChangedCallbacksBefore =
            tab->diagnosticProcessorChangedCallbacks.load(
                std::memory_order_relaxed);

        instance->setPlayHead(playHead);
        tab->diagnosticProcessCallsStarted.fetch_add(
            1,
            std::memory_order_relaxed);

        const auto processStartTicks =
            juce::Time::getHighResolutionTicks();
        const bool processCompleted =
            processHostedPluginCrashGuard(
                *instance,
                dummyAudio,
                routedMidi);
        const auto processEndTicks =
            juce::Time::getHighResolutionTicks();

        if (! processCompleted)
        {
            tab->diagnosticProcessingFaultCount.fetch_add(
                1,
                std::memory_order_relaxed);
            instance->setPlayHead(nullptr);
            tab->processingQuarantined.store(
                true,
                std::memory_order_release);
            tab->hasProducedGeneratedMidi = false;
            routedMidi.clear();
            midiOutputResetReady.store(
                true,
                std::memory_order_release);
            continue;
        }

        const int processMicros =
            juce::roundToInt(
                juce::jlimit(
                    0.0,
                    2147483647.0,
                    juce::Time::highResolutionTicksToSeconds(
                        processEndTicks - processStartTicks)
                        * 1000000.0));
        tab->diagnosticLastProcessMicros.store(
            processMicros,
            std::memory_order_relaxed);

        int recordedMaxProcessMicros =
            tab->diagnosticMaxProcessMicros.load(
                std::memory_order_relaxed);

        while (processMicros > recordedMaxProcessMicros
               && ! tab->diagnosticMaxProcessMicros
                        .compare_exchange_weak(
                            recordedMaxProcessMicros,
                            processMicros,
                            std::memory_order_relaxed,
                            std::memory_order_relaxed))
        {
        }

        tab->diagnosticProcessCallsCompleted.fetch_add(
            1,
            std::memory_order_relaxed);
        tab->diagnosticLastBlockParameterCallbacks.store(
            tab->diagnosticParameterCallbacks.load(
                std::memory_order_relaxed)
                - parameterCallbacksBefore,
            std::memory_order_relaxed);
        tab->diagnosticLastBlockProcessorChangedCallbacks.store(
            tab->diagnosticProcessorChangedCallbacks.load(
                std::memory_order_relaxed)
                - processorChangedCallbacksBefore,
            std::memory_order_relaxed);

        if (midiPanicRequested)
            instance->reset();

        if (! midiPanicRequested
            && ! midiReleaseResetRequested)
        {
            const bool hostedPanicBurst =
                appendGeneratedMidiEvents(
                    routedMidi,
                    inputMidi,
                    *tab);

            if (hostedPanicBurst)
            {
                instance->reset();
                routedMidi.clear();
                continue;
            }
        }

        tab->midiRouteReadyThisBlock = true;
    }

    for (int synthListIndex = 0;
         synthListIndex < synthIndices.size();
         ++synthListIndex)
    {
        const int i = synthIndices[synthListIndex];
        auto* tab = hostedTabs[i];

        if (tab == nullptr
            || tab->pluginInstance == nullptr)
        {
            continue;
        }

        if (tab->midiPreprocessedThisBlock)
            continue;

        if (tab->processingQuarantined.load(
                std::memory_order_acquire))
        {
            continue;
        }

        auto* instance =
            tab->pluginInstance.get();

        auto& synthMidi =
            tab->midiScratchBuffer;

        buildMidiBufferForTab(
            i,
            findMidiSourceForTab(i),
            synthMidi,
            tab->bypassedThisBlock
                && ! usingAdvancedRouting);

        auto& synthInputMidi =
            tab->midiInputScratchBuffer;

        synthInputMidi.clear();
        synthInputMidi.addEvents(
            synthMidi,
            0,
            numSamples,
            0);

        if (tab->bypassedThisBlock)
        {
            if (usingAdvancedRouting && tab->bypassTransition.isFullyBypassed()
                && ! tab->bypassReleasePending)
            {
                tab->midiRouteReadyThisBlock = true;
                continue;
            }
            if (usingAdvancedRouting)
                buildMidiBufferForTab(i, findMidiSourceForTab(i), synthMidi, true);
            releaseMutedTab(*tab, synthMidi);
        }

        const int totalInputChannels =
            tab->pluginInputChannelCount;

        const int totalOutputChannels =
            tab->pluginOutputChannelCount;

        const int processChannels =
            juce::jmax(
                hostChannels,
                juce::jmax(
                    totalInputChannels,
                    totalOutputChannels));

        if (processChannels
                > tab->audioScratchChannelCapacity
            || numSamples
                > tab->audioScratchSampleCapacity)
        {
            continue;
        }

        tab->audioScratchBuffer.setSize(
            processChannels,
            numSamples,
            false,
            false,
            true);

        auto& synthBuffer =
            tab->audioScratchBuffer;

        synthBuffer.clear();

        const int inputChannelsToPreserve =
            juce::jlimit(
                0,
                synthBuffer.getNumChannels(),
                totalInputChannels > 0
                    ? totalInputChannels
                    : hostChannels);

        for (int ch = inputChannelsToPreserve; ch < synthBuffer.getNumChannels(); ++ch)
            synthBuffer.clear(ch, 0, numSamples);

        const auto parameterCallbacksBefore =
            tab->diagnosticParameterCallbacks.load(
                std::memory_order_relaxed);

        const auto processorChangedCallbacksBefore =
            tab->diagnosticProcessorChangedCallbacks.load(
                std::memory_order_relaxed);

        instance->setPlayHead(playHead);

        tab->diagnosticProcessCallsStarted.fetch_add(
            1,
            std::memory_order_relaxed);

        const auto processStartTicks =
            juce::Time::getHighResolutionTicks();

        const bool processCompleted =
            processHostedPluginCrashGuard(
                *instance,
                synthBuffer,
                synthMidi);

        const auto processEndTicks =
            juce::Time::getHighResolutionTicks();

        if (! processCompleted)
        {
            tab->diagnosticProcessingFaultCount.fetch_add(
                1,
                std::memory_order_relaxed);

            instance->setPlayHead(nullptr);

            tab->processingQuarantined.store(
                true,
                std::memory_order_release);

            tab->hasProducedGeneratedMidi =
                false;

            synthBuffer.clear();
            synthMidi.clear();

            midiOutputResetReady.store(
                true,
                std::memory_order_release);

            continue;
        }

        const int processMicros =
            juce::roundToInt(
                juce::jlimit(
                    0.0,
                    2147483647.0,
                    juce::Time::highResolutionTicksToSeconds(
                        processEndTicks
                        - processStartTicks)
                        * 1000000.0));

        tab->diagnosticLastProcessMicros.store(
            processMicros,
            std::memory_order_relaxed);

        int recordedMaxProcessMicros =
            tab->diagnosticMaxProcessMicros.load(
                std::memory_order_relaxed);

        while (processMicros > recordedMaxProcessMicros
               && ! tab->diagnosticMaxProcessMicros
                        .compare_exchange_weak(
                            recordedMaxProcessMicros,
                            processMicros,
                            std::memory_order_relaxed,
                            std::memory_order_relaxed))
        {
        }

        tab->diagnosticProcessCallsCompleted.fetch_add(
            1,
            std::memory_order_relaxed);

        const auto parameterCallbacksAfter =
            tab->diagnosticParameterCallbacks.load(
                std::memory_order_relaxed);

        const auto processorChangedCallbacksAfter =
            tab->diagnosticProcessorChangedCallbacks.load(
                std::memory_order_relaxed);

        tab->diagnosticLastBlockParameterCallbacks.store(
            parameterCallbacksAfter
                - parameterCallbacksBefore,
            std::memory_order_relaxed);

        tab->diagnosticLastBlockProcessorChangedCallbacks.store(
            processorChangedCallbacksAfter
                - processorChangedCallbacksBefore,
            std::memory_order_relaxed);

        if (midiPanicRequested)
            instance->reset();

        const bool invalidAudioDetected =
            clearAndRecordInvalidAudio(
                synthBuffer,
                i);

        tab->diagnosticLastInvalidAudio.store(
            invalidAudioDetected,
            std::memory_order_relaxed);

        if (tab->bypassedThisBlock && tab->bypassTransition.isFullyBypassed())
        {
            if (usingAdvancedRouting)
                tab->midiRouteReadyThisBlock = true;
            continue;
        }

        applyTabOutputGain(*tab, synthBuffer);
        applyBypassMix(*tab, synthBuffer, nullptr);

        if (! tab->bypassedThisBlock && ! midiPanicRequested
            && ! midiReleaseResetRequested)
        {
            const bool hostedPanicBurst =
                appendGeneratedMidiEvents(
                    synthMidi,
                    synthInputMidi,
                    *tab);

            if (hostedPanicBurst)
            {
                instance->reset();
                synthMidi.clear();
            }
            else
            {
                tab->midiRouteReadyThisBlock =
                    usingAdvancedRouting
                    || tab->pluginProducesMidi
                    || tab->hasProducedGeneratedMidi;
            }
        }

        if (usingAdvancedRouting
            && ! tab->midiRouteReadyThisBlock)
        {
            tab->midiRouteReadyThisBlock = true;
        }

        if (usingAdvancedRouting)
        {
            routeAdvancedAudio(i, synthBuffer);
        }
        else
        {
            const int nextFxTab =
                findNextPreparedFxTab(i);

            if (nextFxTab >= 0)
            {
                auto* targetTab =
                    hostedTabs[nextFxTab];

                if (targetTab != nullptr)
                {
                    auto& targetBuffer =
                        targetTab->audioScratchBuffer;

                    for (int ch = 0;
                         ch < hostChannels;
                         ++ch)
                    {
                        targetBuffer.addFrom(
                            ch,
                            0,
                            synthBuffer,
                            ch,
                            0,
                            numSamples);
                    }
                }
            }
            else
            {
                for (int ch = 0;
                     ch < hostChannels;
                     ++ch)
                {
                    finalOutput.addFrom(
                        ch,
                        0,
                        synthBuffer,
                        ch,
                        0,
                        numSamples);
                }
            }
        }
    }

    auto routeFxAudioOutput =
        [&] (int fxListIndex,
             juce::AudioBuffer<float>& fxBuffer)
        {
            if (usingAdvancedRouting)
            {
                if (juce::isPositiveAndBelow(
                        fxListIndex,
                        fxIndices.size()))
                {
                    routeAdvancedAudio(
                        fxIndices[fxListIndex],
                        fxBuffer);
                }

                return;
            }

            const int nextFxTab =
                fxListIndex + 1 < fxIndices.size()
                    ? fxIndices[fxListIndex + 1]
                    : -1;

            if (nextFxTab >= 0)
            {
                auto* targetTab = hostedTabs[nextFxTab];

                if (targetTab != nullptr)
                {
                    auto& targetBuffer =
                        targetTab->audioScratchBuffer;

                    for (int ch = 0;
                         ch < hostChannels;
                         ++ch)
                    {
                        targetBuffer.addFrom(
                            ch,
                            0,
                            fxBuffer,
                            ch,
                            0,
                            numSamples);
                    }
                }
            }
            else
            {
                for (int ch = 0;
                     ch < hostChannels;
                     ++ch)
                {
                    finalOutput.addFrom(
                        ch,
                        0,
                        fxBuffer,
                        ch,
                        0,
                        numSamples);
                }
            }
        };

    for (int fxListIndex = 0;
         fxListIndex < fxIndices.size();
         ++fxListIndex)
    {
        const int tabIndex =
            fxIndices[fxListIndex];

        auto* tab =
            hostedTabs[tabIndex];

        if (tab == nullptr
            || tab->pluginInstance == nullptr)
        {
            continue;
        }

        auto* instance =
            tab->pluginInstance.get();

        auto& fxBuffer =
            tab->audioScratchBuffer;

        if (usingAdvancedRouting
            && ((tab->bypassedThisBlock && tab->bypassTransition.isFullyBypassed()
                 && ! tab->bypassReleasePending)
                || tab->processingQuarantined.load(
                    std::memory_order_acquire)))
        {
            auto& bypassMidi = tab->midiScratchBuffer;
            buildMidiBufferForTab(
                tabIndex,
                findMidiSourceForTab(tabIndex),
                bypassMidi);
            tab->midiInputScratchBuffer.clear();
            tab->midiInputScratchBuffer.addEvents(
                bypassMidi,
                0,
                numSamples,
                0);
            tab->midiRouteReadyThisBlock = true;
            routeFxAudioOutput(fxListIndex, fxBuffer);
            continue;
        }

        if (tab->midiPreprocessedThisBlock)
        {
            applyTabOutputGain(*tab, fxBuffer);
            routeFxAudioOutput(fxListIndex, fxBuffer);
            continue;
        }

        auto& fxMidi =
            tab->midiScratchBuffer;

        buildMidiBufferForTab(
            tabIndex,
            findMidiSourceForTab(tabIndex),
            fxMidi);

        if (tab->isSeqwencer)
            fxMidi.addEvent(seqwencerPresenceMessage, 0);

        auto& fxInputMidi =
            tab->midiInputScratchBuffer;

        fxInputMidi.clear();
        fxInputMidi.addEvents(
            fxMidi,
            0,
            numSamples,
            0);

        if (tab->bypassedThisBlock)
        {
            buildMidiBufferForTab(tabIndex, findMidiSourceForTab(tabIndex), fxMidi, true);
            releaseMutedTab(*tab, fxMidi);
        }

        const int totalInputChannels =
            tab->pluginInputChannelCount;

        const int totalOutputChannels =
            tab->pluginOutputChannelCount;

        const int processChannels =
            juce::jmax(
                hostChannels,
                juce::jmax(
                    totalInputChannels,
                    totalOutputChannels));

        if (processChannels
                > tab->audioScratchChannelCapacity
            || numSamples
                > tab->audioScratchSampleCapacity)
        {
            continue;
        }

        auto& fxBypassBuffer =
            tab->audioBypassScratchBuffer;

        for (int ch = 0;
             ch < processChannels;
             ++ch)
        {
            fxBypassBuffer.copyFrom(
                ch,
                0,
                fxBuffer,
                ch,
                0,
                numSamples);
        }

        const int inputChannelsToPreserve =
            juce::jlimit(
                0,
                fxBuffer.getNumChannels(),
                totalInputChannels > 0
                    ? totalInputChannels
                    : hostChannels);

        for (int ch = inputChannelsToPreserve;
             ch < fxBuffer.getNumChannels();
             ++ch)
        {
            fxBuffer.clear(
                ch,
                0,
                numSamples);
        }

        const auto parameterCallbacksBefore =
            tab->diagnosticParameterCallbacks.load(
                std::memory_order_relaxed);

        const auto processorChangedCallbacksBefore =
            tab->diagnosticProcessorChangedCallbacks.load(
                std::memory_order_relaxed);

        instance->setPlayHead(playHead);

        tab->diagnosticProcessCallsStarted.fetch_add(
            1,
            std::memory_order_relaxed);

        const auto processStartTicks =
            juce::Time::getHighResolutionTicks();

        const bool processCompleted =
            processHostedPluginCrashGuard(
                *instance,
                fxBuffer,
                fxMidi);

        const auto processEndTicks =
            juce::Time::getHighResolutionTicks();

        if (! processCompleted)
        {
            tab->diagnosticProcessingFaultCount.fetch_add(
                1,
                std::memory_order_relaxed);

            instance->setPlayHead(nullptr);

            tab->processingQuarantined.store(
                true,
                std::memory_order_release);

            tab->hasProducedGeneratedMidi =
                false;

            for (int ch = 0;
                 ch < processChannels;
                 ++ch)
            {
                fxBuffer.copyFrom(
                    ch,
                    0,
                    fxBypassBuffer,
                    ch,
                    0,
                    numSamples);
            }

            fxMidi.clear();

            midiOutputResetReady.store(
                true,
                std::memory_order_release);
        }
        else
        {
            const int processMicros =
                juce::roundToInt(
                    juce::jlimit(
                        0.0,
                        2147483647.0,
                        juce::Time::highResolutionTicksToSeconds(
                            processEndTicks
                            - processStartTicks)
                            * 1000000.0));

            tab->diagnosticLastProcessMicros.store(
                processMicros,
                std::memory_order_relaxed);

            int recordedMaxProcessMicros =
                tab->diagnosticMaxProcessMicros.load(
                    std::memory_order_relaxed);

            while (processMicros > recordedMaxProcessMicros
                   && ! tab->diagnosticMaxProcessMicros
                            .compare_exchange_weak(
                                recordedMaxProcessMicros,
                                processMicros,
                                std::memory_order_relaxed,
                                std::memory_order_relaxed))
            {
            }

            tab->diagnosticProcessCallsCompleted.fetch_add(
                1,
                std::memory_order_relaxed);

            const auto parameterCallbacksAfter =
                tab->diagnosticParameterCallbacks.load(
                    std::memory_order_relaxed);

            const auto processorChangedCallbacksAfter =
                tab->diagnosticProcessorChangedCallbacks.load(
                    std::memory_order_relaxed);

            tab->diagnosticLastBlockParameterCallbacks.store(
                parameterCallbacksAfter
                    - parameterCallbacksBefore,
                std::memory_order_relaxed);

            tab->diagnosticLastBlockProcessorChangedCallbacks.store(
                processorChangedCallbacksAfter
                    - processorChangedCallbacksBefore,
                std::memory_order_relaxed);

            if (midiPanicRequested)
                instance->reset();

            const bool invalidAudioDetected =
                clearAndRecordInvalidAudio(
                    fxBuffer,
                    tabIndex);

            tab->diagnosticLastInvalidAudio.store(
                invalidAudioDetected,
                std::memory_order_relaxed);

            if (! tab->bypassedThisBlock && ! midiPanicRequested
                && ! midiReleaseResetRequested)
            {
                const bool hostedPanicBurst =
                    appendGeneratedMidiEvents(
                        fxMidi,
                        fxInputMidi,
                        *tab);

                if (hostedPanicBurst)
                {
                    instance->reset();
                    fxMidi.clear();
                }
                else
                {
                    tab->midiRouteReadyThisBlock =
                        usingAdvancedRouting
                        || tab->pluginProducesMidi
                        || tab->hasProducedGeneratedMidi;
                }
            }
        }

        if (usingAdvancedRouting
            && processCompleted
            && ! tab->midiRouteReadyThisBlock)
        {
            tab->midiRouteReadyThisBlock = true;
        }

        if (processCompleted)
        {
            applyTabOutputGain(*tab, fxBuffer);
            applyBypassMix(*tab, fxBuffer, &fxBypassBuffer);
        }

        routeFxAudioOutput(fxListIndex, fxBuffer);
    }

    for (auto* tab : hostedTabs)
    {
        if (tab == nullptr)
            continue;

        auto& previousOutput =
            tab->advancedMidiPreviousOutputBuffer;
        previousOutput.clear();

        if (! usingAdvancedRouting
            || ! tab->midiRouteReadyThisBlock)
        {
            tab->advancedMidiPreviousOutputReady = false;
            continue;
        }

        const auto& currentOutput =
            ! tab->bypassedThisBlock && tab->hasProducedGeneratedMidi
                ? tab->midiScratchBuffer
                : tab->midiInputScratchBuffer;
        previousOutput.addEvents(
            currentOutput,
            0,
            numSamples,
            0);
        tab->advancedMidiPreviousOutputReady = true;
    }

    buffer.makeCopyOf(finalOutput, true);
    updateMeterLevels(hostInput, finalOutput);
}

float PluginCore::computePeakLevel(const float* samples, int numSamples)
{
    if (samples == nullptr || numSamples <= 0)
        return 0.0f;

    float peak = 0.0f;

    for (int i = 0; i < numSamples; ++i)
        peak = juce::jmax(peak, std::abs(samples[i]));

    return peak;
}

float PluginCore::smoothMeterLevel(float current, float target)
{
    constexpr float attackCoeff = 0.6f;
    constexpr float releaseCoeff = 0.08f;

    const float coeff = target > current ? attackCoeff : releaseCoeff;
    return current + (target - current) * coeff;
}

juce::File PluginCore::getPointerMapsDirectory()
{
    auto dir = AppSettings::getDataDirectory().getChildFile("PointerMaps");
    dir.createDirectory();
    return dir;
}

juce::String PluginCore::makeSafePointerMapFileName(const juce::String& pluginName,
                                                    const juce::String& manufacturer)
{
    auto safePlugin = sanitisePointerMapToken(pluginName);
    auto safeManufacturer = sanitisePointerMapToken(manufacturer);

    return safeManufacturer + " - " + safePlugin;
}

juce::Array<juce::File> PluginCore::findMatchingGlobalPointerMapFilesForTab(int tabIndex) const
{
    juce::Array<juce::File> matches;

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return matches;

    const auto* hostedTab = hostedTabs[tabIndex];

    if (hostedTab == nullptr || hostedTab->pluginInstance == nullptr)
        return matches;

    juce::PluginDescription description;
    hostedTab->pluginInstance->fillInPluginDescription(description);

    const auto mapsDir = getPointerMapsDirectory();

    if (! mapsDir.isDirectory())
        return matches;

    const auto defaultFile = mapsDir
        .getChildFile(makeSafePointerMapFileName(getBestPointerMapPluginName(description),
                                                 getBestPointerMapManufacturerName(description)))
        .withFileExtension(".xml");

    for (const auto& entry : juce::RangedDirectoryIterator(mapsDir,
                                                           true,
                                                           "*.xml",
                                                           juce::File::findFiles))
    {
        const auto file = entry.getFile();

        if (auto xml = parsePointerMapFile(file))
        {
            const bool matchesIdentity = pointerMapXmlMatchesDescription(*xml, description);
            const bool legacyDefault =
                ! pointerMapXmlHasPluginIdentity(*xml)
                && file.getFileName().equalsIgnoreCase(defaultFile.getFileName());

            if (matchesIdentity || legacyDefault)
                matches.add(file);
        }
    }

    std::sort(matches.begin(), matches.end(),
              [&mapsDir](const juce::File& a, const juce::File& b)
              {
                  return a.getRelativePathFrom(mapsDir)
                          .compareIgnoreCase(b.getRelativePathFrom(mapsDir)) < 0;
              });

    return matches;
}

juce::File PluginCore::getGlobalPointerMapFileForTab(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return {};

    const auto* hostedTab = hostedTabs[tabIndex];

    if (hostedTab == nullptr || hostedTab->pluginInstance == nullptr)
        return {};

    const auto mapsDir = getPointerMapsDirectory();
    const auto files = findMatchingGlobalPointerMapFilesForTab(tabIndex);

    if (files.isEmpty())
        return {};

    const auto selectedRelativePath = hostedTab->selectedGlobalPointerMapRelativePath.trim();
    const auto selectedName = hostedTab->selectedGlobalPointerMapName.trim();

    if (selectedRelativePath.isNotEmpty())
    {
        for (const auto& file : files)
        {
            if (file.getRelativePathFrom(mapsDir).trim().equalsIgnoreCase(selectedRelativePath))
                return file;
        }
    }

    if (selectedName.isNotEmpty())
    {
        for (const auto& file : files)
        {
            if (file.getFileNameWithoutExtension().trim().equalsIgnoreCase(selectedName))
                return file;
        }
    }

    return files.getReference(0);
}

juce::File PluginCore::getWritableGlobalPointerMapFileForTab(int tabIndex,
                                                             const juce::String& userLabel) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return {};

    const auto* hostedTab = hostedTabs[tabIndex];

    if (hostedTab == nullptr || hostedTab->pluginInstance == nullptr)
        return {};

    const auto trimmedUserLabel = userLabel.trim();

    if (trimmedUserLabel.isEmpty())
    {
        auto selectedFile = getGlobalPointerMapFileForTab(tabIndex);

        if (selectedFile.existsAsFile())
            return selectedFile;
    }

    juce::PluginDescription description;
    hostedTab->pluginInstance->fillInPluginDescription(description);

    const auto mapsDir = getPointerMapsDirectory();

    juce::File defaultFile;

    if (trimmedUserLabel.isNotEmpty())
    {
        defaultFile = mapsDir
            .getChildFile(sanitisePointerMapToken(trimmedUserLabel))
            .withFileExtension(".xml");
    }
    else
    {
        defaultFile = mapsDir
            .getChildFile(makeSafePointerMapFileName(getBestPointerMapPluginName(description),
                                                     getBestPointerMapManufacturerName(description)))
            .withFileExtension(".xml");
    }

    return getWritablePointerMapFileForDescription(mapsDir,
                                                   defaultFile,
                                                   description);
}

void PluginCore::updateMeterLevels(const juce::AudioBuffer<float>& inputBuffer,
                                   const juce::AudioBuffer<float>& outputBuffer)
{
    const int inputSamples = inputBuffer.getNumSamples();
    const int outputSamples = outputBuffer.getNumSamples();

    float inL = 0.0f;
    float inR = 0.0f;
    float outL = 0.0f;
    float outR = 0.0f;

    if (inputBuffer.getNumChannels() > 0)
        inL = computePeakLevel(inputBuffer.getReadPointer(0), inputSamples);

    if (inputBuffer.getNumChannels() > 1)
        inR = computePeakLevel(inputBuffer.getReadPointer(1), inputSamples);
    else
        inR = inL;

    if (outputBuffer.getNumChannels() > 0)
        outL = computePeakLevel(outputBuffer.getReadPointer(0), outputSamples);

    if (outputBuffer.getNumChannels() > 1)
        outR = computePeakLevel(outputBuffer.getReadPointer(1), outputSamples);
    else
        outR = outL;

    inputMeterLevelL.store(smoothMeterLevel(inputMeterLevelL.load(std::memory_order_relaxed), inL),
                           std::memory_order_relaxed);
    inputMeterLevelR.store(smoothMeterLevel(inputMeterLevelR.load(std::memory_order_relaxed), inR),
                           std::memory_order_relaxed);
    outputMeterLevelL.store(smoothMeterLevel(outputMeterLevelL.load(std::memory_order_relaxed), outL),
                            std::memory_order_relaxed);
    outputMeterLevelR.store(smoothMeterLevel(outputMeterLevelR.load(std::memory_order_relaxed), outR),
                            std::memory_order_relaxed);
}

float PluginCore::getInputMeterLevelL() const
{
    return inputMeterLevelL.load(std::memory_order_relaxed);
}

float PluginCore::getInputMeterLevelR() const
{
    return inputMeterLevelR.load(std::memory_order_relaxed);
}

float PluginCore::getOutputMeterLevelL() const
{
    return outputMeterLevelL.load(std::memory_order_relaxed);
}

float PluginCore::getOutputMeterLevelR() const
{
    return outputMeterLevelR.load(std::memory_order_relaxed);
}

const juce::String PluginCore::getSessionName() const
{
    return sessionDocument.getDisplayName();
}

void PluginCore::setSessionName(const juce::String& newName)
{
    juce::ignoreUnused(newName);
}

bool PluginCore::isDirty() const
{
    return sessionDocument.isDirty();
}

bool PluginCore::hasAnyLoadedPlugin() const
{
    for (auto* tab : hostedTabs)
    {
        if (tab != nullptr && tab->pluginInstance != nullptr)
            return true;
    }

    return false;
}

void PluginCore::markDirty()
{
    if (! hasAnyLoadedPlugin() && ! sessionDocument.hasCurrentPresetFile())
        return;

    sessionDocument.markDirty();
}

void PluginCore::markClean()
{
    sessionDocument.markClean();
}

juce::String PluginCore::getStatusText() const
{
    if (const auto* selectedTab =
            getSelectedHostedTab())
    {
        if (selectedTab->processingQuarantined.load(
                std::memory_order_acquire))
        {
            return "Hosted plugin processing stopped after a fault";
        }
    }

    return statusText;
}

void PluginCore::setStatusText(const juce::String& newStatusText)
{
    statusText = newStatusText;
}

SessionDocument& PluginCore::getSessionDocument()
{
    return sessionDocument;
}

TabModel& PluginCore::getTabModel()
{
    return tabModel;
}

int PluginCore::getNumTabs() const
{
    return hostedTabs.size();
}

int PluginCore::getSelectedTabIndex() const
{
    return selectedTabIndex;
}

void PluginCore::setSelectedTabIndex(int newIndex)
{
    if (! juce::isPositiveAndBelow(newIndex, hostedTabs.size()))
        return;

    selectedTabIndex = newIndex;
    rebuildTabModelFromHostedTabs();
}

bool PluginCore::addTab(const juce::String& tabName)
{
    auto* tab = new HostedTabState();
    tab->routingId = juce::Uuid().toString();
    tab->slot = std::make_unique<SlotModel>();
    tab->slot->setSlotName("Main Slot");
    tab->slot->setPluginLoaded(false);
    tab->tabName = tabName.isNotEmpty() ? tabName
                                        : "Empty";

    tab->midiScratchBuffer.ensureSize(
        64 * 1024);

    tab->midiInputScratchBuffer.ensureSize(
        64 * 1024);

    tab->advancedMidiPreviousOutputBuffer.ensureSize(
        64 * 1024);

    tab->audioScratchChannelCapacity =
        hostBufferChannelCapacity;

    tab->audioScratchSampleCapacity =
        hostBufferSampleCapacity;

    tab->audioScratchBuffer.setSize(
        tab->audioScratchChannelCapacity,
        tab->audioScratchSampleCapacity,
        false,
        true,
        false);

    tab->audioScratchBuffer.clear();

    tab->midiAssignedDeviceIdentifiers
        .addIfNotAlreadyThere(
            "MIDI Ch: All");

    tab->pointerLaneTolerance = 30.0f;
    tab->pointerAdjustSensitivity = 1;
    tab->outputGainLinear.reset(currentSampleRate, 0.02);
    tab->outputGainLinear.setCurrentAndTargetValue(1.0f);
    tab->bypassTransition.reset(currentSampleRate, false);

    fxIndexScratch.ensureStorageAllocated(
        hostedTabs.size() + 1);
    synthIndexScratch.ensureStorageAllocated(
        hostedTabs.size() + 1);
    midiProcessorIndexScratch.ensureStorageAllocated(
        hostedTabs.size() + 1);
    advancedFxOrderScratch.ensureStorageAllocated(
        hostedTabs.size() + 1);
    advancedFxPendingScratch.ensureStorageAllocated(
        hostedTabs.size() + 1);

    hostedTabs.add(tab);
    publishAdvancedRoutingGraph();
    selectedTabIndex = hostedTabs.size() - 1;
    rebuildTabModelFromHostedTabs();
    markDirty();
    return true;
}

bool PluginCore::closeTab(int tabIndex)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    const int previousSelected = selectedTabIndex;
    discardClosedTabUndoState();

    closedTabUndoIndex = tabIndex;
    auto* tab = hostedTabs[tabIndex];
    const auto removedRoutingId = tab->routingId;

    for (int i = 0; i < advancedRoutingConnections.size(); ++i)
    {
        const auto& connection =
            advancedRoutingConnections.getReference(i);

        if (connection.sourceNodeId == removedRoutingId
            || connection.destinationNodeId == removedRoutingId)
        {
            IndexedAdvancedConnection indexedConnection;
            indexedConnection.index = i;
            indexedConnection.connection = connection;
            closedTabAdvancedConnections.add(indexedConnection);
        }
    }

    for (const auto& position : advancedRoutingNodePositions)
    {
        if (position.nodeId == removedRoutingId)
        {
            closedTabAdvancedPosition = position;
            closedTabHadAdvancedPosition = true;
            break;
        }
    }

    for (int i = macroMappings.size(); --i >= 0;)
    {
        auto& mapping = macroMappings.getReference(i);

        if (mapping.tabIndex == tabIndex)
        {
            IndexedMacroMapping indexedMapping;
            indexedMapping.index = i;
            indexedMapping.mapping = mapping;
            closedTabMacroMappings.insert(0, indexedMapping);
            macroMappings.remove(i);
        }
        else if (mapping.tabIndex > tabIndex)
        {
            --mapping.tabIndex;
        }
    }

    if (lastTouchedParameter.valid)
    {
        if (lastTouchedParameter.tabIndex == tabIndex)
        {
            closedTabLastTouchedParameter = lastTouchedParameter;
            lastTouchedParameter = {};
        }
        else if (lastTouchedParameter.tabIndex > tabIndex)
        {
            --lastTouchedParameter.tabIndex;
        }
    }

    for (int i = missingPlugins.size(); --i >= 0;)
    {
        auto& missingPlugin = missingPlugins.getReference(i);

        if (missingPlugin.tabIndex == tabIndex)
            missingPlugins.remove(i);
        else if (missingPlugin.tabIndex > tabIndex)
            --missingPlugin.tabIndex;
    }

    detachFromHostedPlugin(tab->pluginInstance.get());
    closedTabUndoState.reset(
        hostedTabs.removeAndReturn(tabIndex));
    removeAdvancedRoutingForNode(removedRoutingId);

    if (hostedTabs.isEmpty())
    {
        closedTabUsedEmptyReplacement = true;
        addTab("Empty");
    }

    publishAdvancedRoutingGraph();

    selectedTabIndex = previousSelected > tabIndex ? previousSelected - 1 : previousSelected;
    ensureValidSelectedTab();
    rebuildTabModelFromHostedTabs();
    markDirty();
    statusText = "Tab closed";
    return true;
}

bool PluginCore::hasClosedTabUndoState() const noexcept
{
    return closedTabUndoState != nullptr;
}

bool PluginCore::undoLastClosedTab()
{
    if (closedTabUndoState == nullptr)
        return false;

    if (closedTabUsedEmptyReplacement
        && hostedTabs.size() == 1
        && hostedTabs[0] != nullptr
        && hostedTabs[0]->pluginInstance == nullptr
        && ! hostedTabs[0]->restoreIssueActive
        && hostedTabs[0]->tabName == "Empty")
    {
        hostedTabs.remove(0);
    }

    const int restoredIndex = juce::jlimit(
        0,
        hostedTabs.size(),
        closedTabUndoIndex);

    for (auto& mapping : macroMappings)
        if (mapping.tabIndex >= restoredIndex)
            ++mapping.tabIndex;

    for (const auto& indexedMapping : closedTabMacroMappings)
    {
        bool macroSlotAlreadyUsed = false;

        for (const auto& existingMapping : macroMappings)
        {
            if (existingMapping.macroIndex
                == indexedMapping.mapping.macroIndex)
            {
                macroSlotAlreadyUsed = true;
                break;
            }
        }

        if (macroSlotAlreadyUsed)
            continue;

        macroMappings.insert(
            juce::jlimit(0,
                         macroMappings.size(),
                         indexedMapping.index),
            indexedMapping.mapping);
    }

    if (closedTabLastTouchedParameter.valid)
    {
        lastTouchedParameter = closedTabLastTouchedParameter;
    }
    else if (lastTouchedParameter.valid
             && lastTouchedParameter.tabIndex >= restoredIndex)
    {
        ++lastTouchedParameter.tabIndex;
    }

    auto* restoredTab = closedTabUndoState.release();
    hostedTabs.insert(restoredIndex, restoredTab);
    attachToHostedPlugin(restoredTab->pluginInstance.get());

    for (auto& missingPlugin : missingPlugins)
        if (missingPlugin.tabIndex >= restoredIndex)
            ++missingPlugin.tabIndex;

    if (restoredTab->restoreIssueActive
        && restoredTab->restoreIssueMissingPlugin
        && restoredTab->restoreIssueHasPluginData)
    {
        MissingPluginEntry entry;
        entry.tabIndex = restoredIndex;
        entry.pluginName =
            restoredTab->restoreIssuePluginData.pluginName;
        entry.pluginPath =
            restoredTab->restoreIssuePluginData.pluginPath;
        entry.pluginPathRelative =
            restoredTab->restoreIssuePluginData.pluginPathRelative;
        entry.pluginPathDriveFlexible =
            restoredTab->restoreIssuePluginData
                .pluginPathDriveFlexible;
        entry.pluginStateBase64 =
            restoredTab->restoreIssuePluginData.pluginStateBase64;
        entry.pluginFormatName =
            restoredTab->restoreIssuePluginData.pluginFormatName;
        entry.isInstrument =
            restoredTab->restoreIssuePluginData.isInstrument;
        entry.pluginManufacturer =
            restoredTab->restoreIssuePluginData.pluginManufacturer;
        entry.pluginVersion =
            restoredTab->restoreIssuePluginData.pluginVersion;
        missingPlugins.add(entry);
    }

    if (closedTabHadAdvancedPosition)
        advancedRoutingNodePositions.add(closedTabAdvancedPosition);

    for (const auto& indexedConnection :
         closedTabAdvancedConnections)
    {
        bool connectionAlreadyExists = false;

        for (const auto& existingConnection :
             advancedRoutingConnections)
        {
            if (existingConnection.sourceNodeId
                    == indexedConnection.connection.sourceNodeId
                && existingConnection.type
                    == indexedConnection.connection.type
                && existingConnection.sourceBusIndex
                    == indexedConnection.connection.sourceBusIndex
                && existingConnection.destinationNodeId
                    == indexedConnection.connection
                           .destinationNodeId
                && existingConnection.destinationBusIndex
                    == indexedConnection.connection
                           .destinationBusIndex)
            {
                connectionAlreadyExists = true;
                break;
            }
        }

        if (connectionAlreadyExists
            || (! indexedConnection.connection.feedback && advancedConnectionWouldCreateCycle(
                indexedConnection.connection.sourceNodeId,
                indexedConnection.connection.destinationNodeId)))
        {
            continue;
        }

        advancedRoutingConnections.insert(
            juce::jlimit(0,
                         advancedRoutingConnections.size(),
                         indexedConnection.index),
            indexedConnection.connection);
    }

    selectedTabIndex = restoredIndex;
    publishAdvancedRoutingGraph();
    rebuildTabModelFromHostedTabs();
    markDirty();
    statusText = "Deleted tab restored";

    discardClosedTabUndoState();
    return true;
}

bool PluginCore::clearTab(int tabIndex)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    auto previousSelected = selectedTabIndex;
    selectedTabIndex = tabIndex;

    auto* selectedTab = getSelectedHostedTab();

    if (selectedTab == nullptr)
    {
        selectedTabIndex = previousSelected;
        return false;
    }

    detachFromHostedPlugin(selectedTab->pluginInstance.get());
    disposeHostedPluginInstance(*selectedTab, "Clear tab");

    selectedTab->slot->clearPlugin();
    selectedTab->tabName = "Empty";
    selectedTab->bypassed = false;
    selectedTab->bypassNeedsInitialisation.store(true, std::memory_order_release);
    selectedTab->outputGainDb.store(0.0f,
                                    std::memory_order_release);
    selectedTab->pointerAdjustMethodOverride = 0;
    selectedTab->selectedGlobalPointerMapRelativePath.clear();
    selectedTab->selectedGlobalPointerMapName.clear();
    selectedTab->pointerJumpPoints.clear();
    selectedTab->pointerFreeZones.clear();
    selectedTab->pointerLaneTolerance = 30.0f;
    selectedTab->pointerAdjustSensitivity = 1;
    clearTabRestoreIssue(*selectedTab);
    selectedTab->midiAssignedDeviceIdentifiers.clear();
    selectedTab->midiAssignedDeviceIdentifiers.addIfNotAlreadyThere("MIDI Ch: All");
    removeAdvancedRoutingForNode(selectedTab->routingId);
    publishAdvancedRoutingGraph();

    selectedTabIndex = previousSelected;
    rebuildTabModelFromHostedTabs();
    markDirty();
    statusText = "Tab cleared";
    return true;
}

bool PluginCore::reloadTabPlugin(int tabIndex)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    auto previousSelected = selectedTabIndex;
    selectedTabIndex = tabIndex;

    auto* selectedTab = getSelectedHostedTab();

    if (selectedTab == nullptr)
    {
        selectedTabIndex = previousSelected;
        return false;
    }

    if (selectedTab->pluginInstance == nullptr || selectedTab->slot == nullptr)
    {
        selectedTabIndex = previousSelected;
        return false;
    }

    juce::PluginDescription previousDescription;
    selectedTab->pluginInstance->fillInPluginDescription(previousDescription);

    const auto pluginPath = selectedTab->slot->getPluginPath();

    if (pluginPath.isEmpty() && previousDescription.fileOrIdentifier.isEmpty())
    {
        selectedTabIndex = previousSelected;
        return false;
    }

    juce::MemoryBlock pluginState;
    selectedTab->pluginInstance->getStateInformation(pluginState);

    const auto tabName = selectedTab->tabName;
    const bool bypassed = selectedTab->bypassed.load(std::memory_order_acquire);
    const auto pointerAdjustMethodOverride = selectedTab->pointerAdjustMethodOverride;
    const auto pointerAdjustSensitivity = selectedTab->pointerAdjustSensitivity;
    const auto pointerJumpPoints = selectedTab->pointerJumpPoints;
    const auto pointerFreeZones = selectedTab->pointerFreeZones;
    const auto selectedGlobalPointerMapRelativePath = selectedTab->selectedGlobalPointerMapRelativePath;
    const auto selectedGlobalPointerMapName = selectedTab->selectedGlobalPointerMapName;
    const auto midiAssignments = selectedTab->midiAssignedDeviceIdentifiers;

    unloadMainSlotPlugin();

    if (! loadMainSlotPluginFromDescription(previousDescription))
    {
        selectedTab->tabName = tabName;
        selectedTab->bypassed = bypassed;
        selectedTab->pointerAdjustMethodOverride = pointerAdjustMethodOverride;
        selectedTab->pointerAdjustSensitivity = pointerAdjustSensitivity;
        selectedTab->pointerJumpPoints = pointerJumpPoints;
        selectedTab->pointerFreeZones = pointerFreeZones;
        selectedTab->selectedGlobalPointerMapRelativePath = selectedGlobalPointerMapRelativePath;
        selectedTab->selectedGlobalPointerMapName = selectedGlobalPointerMapName;
        selectedTab->midiAssignedDeviceIdentifiers = midiAssignments;

        selectedTabIndex = previousSelected;
        rebuildTabModelFromHostedTabs();
        statusText = "Plugin reload failed";
        return false;
    }

    if (pluginState.getSize() > 0)
        setMainSlotPluginState(pluginState.getData(), static_cast<int>(pluginState.getSize()));

    selectedTab->tabName = tabName;
    selectedTab->bypassed = bypassed;
    selectedTab->pointerAdjustMethodOverride = pointerAdjustMethodOverride;
    selectedTab->pointerAdjustSensitivity = pointerAdjustSensitivity;
    selectedTab->pointerJumpPoints = pointerJumpPoints;
    selectedTab->pointerFreeZones = pointerFreeZones;
    selectedTab->selectedGlobalPointerMapRelativePath = selectedGlobalPointerMapRelativePath;
    selectedTab->selectedGlobalPointerMapName = selectedGlobalPointerMapName;
    selectedTab->midiAssignedDeviceIdentifiers = midiAssignments;

    selectedTabIndex = previousSelected;
    rebuildTabModelFromHostedTabs();
    markDirty();
    statusText = "Plugin reloaded";
    return true;
}

void PluginCore::refreshTabModel()
{
    rebuildTabModelFromHostedTabs();
}

bool PluginCore::isTabBypassed(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    return hostedTabs[tabIndex]->bypassed;
}

void PluginCore::setTabBypassed(int tabIndex, bool shouldBeBypassed)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    if (hostedTabs[tabIndex]->bypassed.exchange(shouldBeBypassed,
                                               std::memory_order_acq_rel) == shouldBeBypassed)
        return;

    markDirty();
}

float PluginCore::getTabOutputGainDb(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return 0.0f;

    return hostedTabs[tabIndex]->outputGainDb.load(
        std::memory_order_acquire);
}

void PluginCore::setTabOutputGainDb(int tabIndex, float gainDb)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    const float clampedGainDb =
        juce::jlimit(-12.0f, 12.0f, gainDb);

    auto& storedGainDb =
        hostedTabs[tabIndex]->outputGainDb;

    if (storedGainDb.load(std::memory_order_acquire)
        == clampedGainDb)
    {
        return;
    }

    storedGainDb.store(clampedGainDb,
                       std::memory_order_release);
    markDirty();
}

bool PluginCore::canMoveTabUp(int tabIndex) const
{
    return juce::isPositiveAndBelow(tabIndex, hostedTabs.size()) && tabIndex > 0;
}

bool PluginCore::canMoveTabDown(int tabIndex) const
{
    return juce::isPositiveAndBelow(tabIndex, hostedTabs.size()) && tabIndex < hostedTabs.size() - 1;
}

void PluginCore::preserveDefaultAdvancedPluginNodePositions()
{
    if (! advancedRoutingInitialised)
        return;

    int visiblePluginRow = 0;

    for (int tabIndex = 0;
         tabIndex < hostedTabs.size();
         ++tabIndex)
    {
        if (getHostedTabType(tabIndex) == PluginSlotType::Empty)
            continue;

        const auto routingId = getTabRoutingId(tabIndex);
        bool hasSavedPosition = false;

        for (const auto& position : advancedRoutingNodePositions)
        {
            if (position.nodeId == routingId)
            {
                hasSavedPosition = true;
                break;
            }
        }

        if (! hasSavedPosition)
        {
            AdvancedRoutingNodePosition position;
            position.nodeId = routingId;
            position.x = 330;
            position.y = 50 + visiblePluginRow * 90;
            advancedRoutingNodePositions.add(position);
        }

        ++visiblePluginRow;
    }
}

void PluginCore::moveHostedTab(int fromIndex, int toIndex)
{
    if (! juce::isPositiveAndBelow(fromIndex, hostedTabs.size()))
        return;

    if (! juce::isPositiveAndBelow(toIndex, hostedTabs.size()))
        return;

    if (fromIndex == toIndex)
        return;

    discardClosedTabUndoState();

    // Advanced layout is independent of Simple tab order. Preserve any
    // automatically displayed positions before the tab indices change.
    preserveDefaultAdvancedPluginNodePositions();

    auto* moved = hostedTabs.removeAndReturn(fromIndex);
    hostedTabs.insert(toIndex, moved);
    publishAdvancedRoutingGraph();

    if (selectedTabIndex == fromIndex)
    {
        selectedTabIndex = toIndex;
    }
    else if (fromIndex < selectedTabIndex && toIndex >= selectedTabIndex)
    {
        --selectedTabIndex;
    }
    else if (fromIndex > selectedTabIndex && toIndex <= selectedTabIndex)
    {
        ++selectedTabIndex;
    }
}

bool PluginCore::moveTab(int fromIndex, int toIndex)
{
    if (! juce::isPositiveAndBelow(
            fromIndex,
            hostedTabs.size()))
    {
        return false;
    }

    if (! juce::isPositiveAndBelow(
            toIndex,
            hostedTabs.size()))
    {
        return false;
    }

    if (fromIndex == toIndex)
        return false;

    moveHostedTab(fromIndex, toIndex);
    rebuildTabModelFromHostedTabs();
    markDirty();
    statusText = "Tab reordered";
    return true;
}

bool PluginCore::moveTabUp(int tabIndex)
{
    if (! canMoveTabUp(tabIndex))
        return false;

    moveHostedTab(tabIndex, tabIndex - 1);
    rebuildTabModelFromHostedTabs();
    markDirty();
    statusText = "Tab moved up";
    return true;
}

bool PluginCore::moveTabDown(int tabIndex)
{
    if (! canMoveTabDown(tabIndex))
        return false;

    moveHostedTab(tabIndex, tabIndex + 1);
    rebuildTabModelFromHostedTabs();
    markDirty();
    statusText = "Tab moved down";
    return true;
}

int PluginCore::getTabPointerAdjustMethodOverride(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return 0;

    return hostedTabs[tabIndex]->pointerAdjustMethodOverride;
}

void PluginCore::setTabPointerAdjustMethodOverride(int tabIndex, int methodOverride)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    hostedTabs[tabIndex]->pointerAdjustMethodOverride = juce::jlimit(0, 2, methodOverride);
    markDirty();
}

float PluginCore::getTabPointerLaneTolerance(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return 30.0f;

    return hostedTabs[tabIndex]->pointerLaneTolerance;
}

void PluginCore::setTabPointerLaneTolerance(int tabIndex, float tolerance)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    hostedTabs[tabIndex]->pointerLaneTolerance = juce::jlimit(1.0f, 128.0f, tolerance);
    markDirty();
}

int PluginCore::getTabPointerAdjustSensitivity(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return 1;

    return hostedTabs[tabIndex]->pointerAdjustSensitivity;
}

bool PluginCore::tabHasGlobalPointerMap(int tabIndex) const
{
    auto file = getGlobalPointerMapFileForTab(tabIndex);
    return file.existsAsFile();
}

juce::Array<PluginCore::PointerMapChoice> PluginCore::getAvailableGlobalPointerMapsForTab(int tabIndex) const
{
    juce::Array<PointerMapChoice> choices;

    const auto mapsDir = getPointerMapsDirectory();
    auto files = findMatchingGlobalPointerMapFilesForTab(tabIndex);
    const auto selectedFile = getGlobalPointerMapFileForTab(tabIndex);

    std::sort(files.begin(), files.end(),
              [](const juce::File& a, const juce::File& b)
              {
                  const auto nameCompare = naturalCompareText(a.getFileNameWithoutExtension(),
                                                              b.getFileNameWithoutExtension());

                  if (nameCompare != 0)
                      return nameCompare < 0;

                  return a.getRelativePathFrom(a.getParentDirectory())
                          .compareIgnoreCase(b.getRelativePathFrom(b.getParentDirectory())) < 0;
              });

    for (int i = 0; i < files.size(); ++i)
    {
        const auto& file = files.getReference(i);
        const auto baseName = file.getFileNameWithoutExtension().trim();

        int duplicateIndex = 1;

        for (int j = 0; j < i; ++j)
        {
            if (files.getReference(j).getFileNameWithoutExtension().trim().equalsIgnoreCase(baseName))
                ++duplicateIndex;
        }

        PointerMapChoice choice;
        choice.fileName = baseName;
        choice.displayName = baseName;

        if (duplicateIndex > 1)
            choice.displayName << " (" << duplicateIndex << ")";

        choice.relativePath = file.getRelativePathFrom(mapsDir).trim();
        choice.selected = selectedFile == file;
        choices.add(choice);
    }

    return choices;
}

bool PluginCore::loadPointerMapFileIntoTab(int tabIndex, const juce::File& file)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    if (! file.existsAsFile())
        return false;

    std::unique_ptr<juce::XmlElement> xml(juce::XmlDocument::parse(file));

    if (xml == nullptr || ! xml->hasTagName("PointerMap"))
        return false;

    juce::Array<SessionTabData::PointerJumpPoint> points;

    for (auto* pointXml : xml->getChildIterator())
    {
        if (! pointXml->hasTagName("Point"))
            continue;

        SessionTabData::PointerJumpPoint point;
        point.x = (float) pointXml->getDoubleAttribute("x", 0.0);
        point.y = (float) pointXml->getDoubleAttribute("y", 0.0);
        points.add(point);
    }

    juce::Array<juce::Rectangle<float>> freeZones;

    if (auto* freeZonesXml = xml->getChildByName("PointerFreeZones"))
    {
        for (auto* freeZoneXml : freeZonesXml->getChildIterator())
        {
            if (! freeZoneXml->hasTagName("Zone"))
                continue;

            auto zone = juce::Rectangle<float>(
                (float) freeZoneXml->getDoubleAttribute("x", 0.0),
                (float) freeZoneXml->getDoubleAttribute("y", 0.0),
                (float) freeZoneXml->getDoubleAttribute("width", 0.0),
                (float) freeZoneXml->getDoubleAttribute("height", 0.0));

            if (! zone.isEmpty())
                freeZones.add(zone);
        }
    }

    if (freeZones.isEmpty())
    {
        if (auto* freeZoneXml = xml->getChildByName("PointerFreeZone"))
        {
            auto zone = juce::Rectangle<float>(
                (float) freeZoneXml->getDoubleAttribute("x", 0.0),
                (float) freeZoneXml->getDoubleAttribute("y", 0.0),
                (float) freeZoneXml->getDoubleAttribute("width", 0.0),
                (float) freeZoneXml->getDoubleAttribute("height", 0.0));

            if (! zone.isEmpty())
                freeZones.add(zone);
        }
    }

    auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr)
        return false;

    const auto mapsDir = getPointerMapsDirectory();

    tab->pointerJumpPoints = points;
    tab->pointerFreeZones = freeZones;
    tab->selectedGlobalPointerMapRelativePath = file.getRelativePathFrom(mapsDir).trim();
    tab->selectedGlobalPointerMapName = file.getFileNameWithoutExtension().trim();

    return true;
}

bool PluginCore::loadGlobalPointerMapForTabByRelativePath(int tabIndex, const juce::String& relativePath)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr)
        return false;

    const auto mapsDir = getPointerMapsDirectory();
    const auto files = findMatchingGlobalPointerMapFilesForTab(tabIndex);
    const auto targetRelativePath = relativePath.trim();

    juce::File selectedFile;

    if (targetRelativePath.isNotEmpty())
    {
        for (const auto& file : files)
        {
            if (file.getRelativePathFrom(mapsDir).trim().equalsIgnoreCase(targetRelativePath))
            {
                selectedFile = file;
                break;
            }
        }
    }

    if (selectedFile == juce::File())
        return false;

    if (! loadPointerMapFileIntoTab(tabIndex, selectedFile))
        return false;

    markDirty();
    return true;
}

juce::String PluginCore::getSelectedGlobalPointerMapRelativePath(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return {};

    const auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr)
        return {};

    return tab->selectedGlobalPointerMapRelativePath;
}

juce::String PluginCore::getSelectedGlobalPointerMapDisplayName(int tabIndex) const
{
    auto file = getGlobalPointerMapFileForTab(tabIndex);

    if (file.existsAsFile())
        return file.getFileNameWithoutExtension();

    if (juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
    {
        const auto* tab = hostedTabs[tabIndex];

        if (tab != nullptr && tab->selectedGlobalPointerMapName.trim().isNotEmpty())
            return tab->selectedGlobalPointerMapName.trim();
    }

    return {};
}

bool PluginCore::pointerMapFileNameExists(const juce::String& mapFileName) const
{
    auto safeName = sanitisePointerMapToken(mapFileName.trim());

    if (safeName.isEmpty())
        return false;

    if (safeName.endsWithIgnoreCase(".xml"))
        safeName = safeName.dropLastCharacters(4).trim();

    safeName = sanitisePointerMapToken(safeName);

    if (safeName.isEmpty())
        return false;

    return getPointerMapsDirectory()
        .getChildFile(safeName)
        .withFileExtension(".xml")
        .existsAsFile();
}

bool PluginCore::loadGlobalPointerMapForTab(int tabIndex)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    auto file = getGlobalPointerMapFileForTab(tabIndex);

    if (! file.existsAsFile())
        return false;

    return loadPointerMapFileIntoTab(tabIndex, file);
}

bool PluginCore::saveCurrentPointerMapToGlobalFile(int tabIndex,
                                                   const juce::String& userLabel)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    const auto* hostedTab = hostedTabs[tabIndex];

    if (hostedTab == nullptr || hostedTab->pluginInstance == nullptr)
        return false;

    auto file = getWritableGlobalPointerMapFileForTab(tabIndex, userLabel);

    if (file == juce::File())
        return false;

    juce::PluginDescription description;
    hostedTab->pluginInstance->fillInPluginDescription(description);

    const auto identityLabel = userLabel.trim().isNotEmpty()
        ? userLabel.trim()
        : file.getFileNameWithoutExtension().trim();

    juce::XmlElement xml("PointerMap");
    writePointerMapPluginIdentity(xml, description, identityLabel);

    for (auto& point : hostedTabs[tabIndex]->pointerJumpPoints)
    {
        auto* pointXml = xml.createNewChildElement("Point");
        pointXml->setAttribute("x", point.x);
        pointXml->setAttribute("y", point.y);
    }

    if (! hostedTab->pointerFreeZones.isEmpty())
    {
        auto* freeZonesXml = xml.createNewChildElement("PointerFreeZones");

        for (auto& zone : hostedTab->pointerFreeZones)
        {
            if (zone.isEmpty())
                continue;

            auto* freeZoneXml = freeZonesXml->createNewChildElement("Zone");
            freeZoneXml->setAttribute("x", zone.getX());
            freeZoneXml->setAttribute("y", zone.getY());
            freeZoneXml->setAttribute("width", zone.getWidth());
            freeZoneXml->setAttribute("height", zone.getHeight());
        }
    }

    const bool saved = writeXmlAtomically(xml, file);

    if (saved)
    {
        auto* tab = hostedTabs[tabIndex];

        if (tab != nullptr)
        {
            const auto mapsDir = getPointerMapsDirectory();
            tab->selectedGlobalPointerMapRelativePath = file.getRelativePathFrom(mapsDir).trim();
            tab->selectedGlobalPointerMapName = file.getFileNameWithoutExtension().trim();
            markDirty();
        }
    }

    return saved;
}


bool PluginCore::saveCurrentPointerMapAsNewGlobalFile(int tabIndex,
                                                      const juce::String& mapFileName,
                                                      bool allowOverwriteExisting)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    const auto* hostedTab = hostedTabs[tabIndex];

    if (hostedTab == nullptr || hostedTab->pluginInstance == nullptr)
        return false;

    auto safeName = sanitisePointerMapToken(mapFileName.trim());

    if (safeName.isEmpty())
        return false;

    if (safeName.endsWithIgnoreCase(".xml"))
        safeName = safeName.dropLastCharacters(4).trim();

    safeName = sanitisePointerMapToken(safeName);

    if (safeName.isEmpty())
        return false;

    const auto mapsDir = getPointerMapsDirectory();
    mapsDir.createDirectory();

    const auto requestedFile = mapsDir.getChildFile(safeName).withFileExtension(".xml");

    auto file = allowOverwriteExisting
        ? requestedFile
        : getNonConflictingPointerMapFile(requestedFile);

    juce::PluginDescription description;
    hostedTab->pluginInstance->fillInPluginDescription(description);

    juce::XmlElement xml("PointerMap");
    writePointerMapPluginIdentity(xml, description, file.getFileNameWithoutExtension());

    for (auto& point : hostedTab->pointerJumpPoints)
    {
        auto* pointXml = xml.createNewChildElement("Point");
        pointXml->setAttribute("x", point.x);
        pointXml->setAttribute("y", point.y);
    }

    if (! hostedTab->pointerFreeZones.isEmpty())
    {
        auto* freeZonesXml = xml.createNewChildElement("PointerFreeZones");

        for (auto& zone : hostedTab->pointerFreeZones)
        {
            if (zone.isEmpty())
                continue;

            auto* freeZoneXml = freeZonesXml->createNewChildElement("Zone");
            freeZoneXml->setAttribute("x", zone.getX());
            freeZoneXml->setAttribute("y", zone.getY());
            freeZoneXml->setAttribute("width", zone.getWidth());
            freeZoneXml->setAttribute("height", zone.getHeight());
        }
    }

    const bool saved = writeXmlAtomically(xml, file);

    if (saved)
    {
        auto* tab = hostedTabs[tabIndex];

        if (tab != nullptr)
        {
            tab->selectedGlobalPointerMapRelativePath = file.getRelativePathFrom(mapsDir).trim();
            tab->selectedGlobalPointerMapName = file.getFileNameWithoutExtension().trim();
            markDirty();
        }
    }

    return saved;
}

bool PluginCore::deleteSelectedGlobalPointerMapFile(int tabIndex, juce::String* deletedMapName)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr || tab->pluginInstance == nullptr)
        return false;

    auto file = getGlobalPointerMapFileForTab(tabIndex);

    if (! file.existsAsFile())
        return false;

    const auto mapsDir = getPointerMapsDirectory();
    const auto deletedName = file.getFileNameWithoutExtension().trim();

    if (deletedMapName != nullptr)
        *deletedMapName = deletedName;

    if (! file.deleteFile())
        return false;

    tab->selectedGlobalPointerMapRelativePath.clear();
    tab->selectedGlobalPointerMapName.clear();
    tab->pointerJumpPoints.clear();
    tab->pointerFreeZones.clear();

    const auto remainingFiles = findMatchingGlobalPointerMapFilesForTab(tabIndex);

    if (! remainingFiles.isEmpty())
        loadPointerMapFileIntoTab(tabIndex, remainingFiles.getReference(0));

    markDirty();
    return true;
}


juce::String PluginCore::getActivePointerMapSourceText(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return "None";

    const auto selectedMap = getSelectedGlobalPointerMapDisplayName(tabIndex);
    return selectedMap.isNotEmpty() ? selectedMap : "None";
}
void PluginCore::setTabPointerAdjustSensitivity(int tabIndex, int sensitivity)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    hostedTabs[tabIndex]->pointerAdjustSensitivity = juce::jlimit(1, 20, sensitivity);
    markDirty();
}

const juce::Array<SessionTabData::PointerJumpPoint>& PluginCore::getTabPointerJumpPoints(int tabIndex) const
{
    static const juce::Array<SessionTabData::PointerJumpPoint> emptyPoints;

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return emptyPoints;

    return hostedTabs[tabIndex]->pointerJumpPoints;
}

void PluginCore::setTabPointerJumpPoints(int tabIndex,
                                         const juce::Array<SessionTabData::PointerJumpPoint>& points)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    hostedTabs[tabIndex]->pointerJumpPoints = points;
    markDirty();
}

bool PluginCore::tabHasPointerFreeZone(int tabIndex) const
{
    return tabHasPointerFreeZones(tabIndex);
}

bool PluginCore::tabHasPointerFreeZones(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    const auto* tab = hostedTabs[tabIndex];
    return tab != nullptr && ! tab->pointerFreeZones.isEmpty();
}

juce::Rectangle<float> PluginCore::getTabPointerFreeZone(int tabIndex) const
{
    const auto& zones = getTabPointerFreeZones(tabIndex);

    if (zones.isEmpty())
        return {};

    return zones.getReference(0);
}

const juce::Array<juce::Rectangle<float>>& PluginCore::getTabPointerFreeZones(int tabIndex) const
{
    static const juce::Array<juce::Rectangle<float>> emptyZones;

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return emptyZones;

    const auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr)
        return emptyZones;

    return tab->pointerFreeZones;
}

void PluginCore::setTabPointerFreeZone(int tabIndex, juce::Rectangle<float> freeZone)
{
    juce::Array<juce::Rectangle<float>> zones;

    if (! freeZone.isEmpty())
        zones.add(freeZone);

    setTabPointerFreeZones(tabIndex, zones);
}

void PluginCore::setTabPointerFreeZones(int tabIndex, const juce::Array<juce::Rectangle<float>>& freeZones)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    auto* tab = hostedTabs[tabIndex];

    tab->pointerFreeZones.clear();

    for (int i = 0; i < freeZones.size(); ++i)
    {
        const auto& zone = freeZones.getReference(i);

        if (zone.getWidth() < 4.0f || zone.getHeight() < 4.0f)
            continue;

        tab->pointerFreeZones.add(zone);

        if (tab->pointerFreeZones.size() >= 8)
            break;
    }

    markDirty();
}

void PluginCore::addTabPointerFreeZone(int tabIndex, juce::Rectangle<float> freeZone)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    if (freeZone.getWidth() < 4.0f || freeZone.getHeight() < 4.0f)
        return;

    auto zones = getTabPointerFreeZones(tabIndex);

    if (zones.size() >= 8)
        zones.remove(0);

    zones.add(freeZone);
    setTabPointerFreeZones(tabIndex, zones);
}

bool PluginCore::removeTabPointerFreeZoneAt(int tabIndex, int freeZoneIndex)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr || ! juce::isPositiveAndBelow(freeZoneIndex, tab->pointerFreeZones.size()))
        return false;

    tab->pointerFreeZones.remove(freeZoneIndex);
    markDirty();
    return true;
}

void PluginCore::clearTabPointerFreeZone(int tabIndex)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr)
        return;

    tab->pointerFreeZones.clear();
    markDirty();
}

PluginSlotType PluginCore::getHostedTabType(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return PluginSlotType::Empty;

    const auto* hostedTab = hostedTabs[tabIndex];

    if (hostedTab == nullptr
        || hostedTab->pluginInstance == nullptr)
    {
        return PluginSlotType::Empty;
    }

    return hostedTab->pluginType;
}

int PluginCore::findNextActiveFxTab(int startIndex) const
{
    for (int i = startIndex + 1; i < hostedTabs.size(); ++i)
    {
        if (hostedTabs[i] == nullptr || hostedTabs[i]->bypassed)
            continue;

        if (getHostedTabType(i) == PluginSlotType::FX && hostedTabs[i]->pluginInstance != nullptr)
            return i;
    }

    return -1;
}

juce::String PluginCore::getRoutingTooltipForTab(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return {};

    const auto thisType = getHostedTabType(tabIndex);

    if (thisType == PluginSlotType::Synth)
    {
        for (int i = tabIndex + 1; i < hostedTabs.size(); ++i)
        {
            if (getHostedTabType(i) == PluginSlotType::FX)
                return "Audio routes into downstream FX:\n" + tabModel.getTab(i).name;
        }

        return "Audio routes directly to output";
    }

    if (thisType == PluginSlotType::FX)
    {
        juce::StringArray synthNames;

        for (int i = 0; i < tabIndex; ++i)
        {
            if (getHostedTabType(i) == PluginSlotType::Synth)
                synthNames.add(tabModel.getTab(i).name);
        }

        if (synthNames.isEmpty())
            return "No synths currently route into this FX";

        return "Receiving audio from:\n" + synthNames.joinIntoString(", ");
    }

    return "Empty tab";
}


juce::String PluginCore::buildPluginDiagnosticsText(int tabIndex) const
{
    auto boolText = [](bool value) -> juce::String
    {
        return value ? "Yes" : "No";
    };

    auto typeText = [](PluginSlotType type) -> juce::String
    {
        switch (type)
        {
            case PluginSlotType::Synth: return "Synth";
            case PluginSlotType::FX:    return "FX";
            case PluginSlotType::Empty: return "Empty";
        }

        return "Unknown";
    };

    juce::String text;

    auto addLine = [&text](const juce::String& label, const juce::String& value)
    {
        text << label << ": " << (value.isNotEmpty() ? value : "-") << "\n";
    };

    auto addSection = [&text](const juce::String& title)
    {
        if (text.isNotEmpty())
            text << "\n";

        text << title << "\n";
        text << juce::String::repeatedString("-", title.length()) << "\n";
    };

    addSection("Tab");
    addLine("Tab Index", juce::String(tabIndex));

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
    {
        addLine("Status", "Invalid tab index");
        return text;
    }

    const auto* hostedTab = hostedTabs[tabIndex];

    if (hostedTab == nullptr)
    {
        addLine("Status", "Missing internal tab state");
        return text;
    }

    addLine("Tab Name", hostedTab->tabName);
    addLine("Bypassed", boolText(hostedTab->bypassed));
    addLine("MIDI Assignments", juce::String(hostedTab->midiAssignedDeviceIdentifiers.size()));
    addLine("Pointer Map Source", getActivePointerMapSourceText(tabIndex));
    addLine("Routing", getRoutingTooltipForTab(tabIndex).replace("\n", "  "));

    auto* instance = hostedTab->pluginInstance.get();

    if (instance == nullptr)
    {
        addSection("Plugin");
        addLine("Loaded", "No");

        if (hostedTab->slot != nullptr)
        {
            addLine("Slot Name", hostedTab->slot->getSlotName());
            addLine("Slot Plugin Name", hostedTab->slot->getLoadedPluginName());
            addLine("Slot Plugin Path", hostedTab->slot->getPluginPath());
            addLine("Last Error", hostedTab->slot->getLastError());
        }

        return text;
    }

    juce::PluginDescription description;
    instance->fillInPluginDescription(description);

    juce::MemoryBlock pluginState;
    instance->getStateInformation(pluginState);

    const juce::File pluginFile(description.fileOrIdentifier);

    addSection("Plugin Identity");
    addLine("Loaded", "Yes");
    addLine("Plugin Name", description.name);
    addLine("Descriptive Name", description.descriptiveName);
    addLine("Manufacturer", description.manufacturerName);
    addLine("Version", description.version);
    addLine("Format", description.pluginFormatName);
    addLine("Unique ID", juce::String(description.uniqueId));
    addLine("Shell / Subplugin Name", description.name);
    addLine("Is Instrument", boolText(description.isInstrument));
    addLine("Tab Type", typeText(slotTypeFromDescription(description)));

    addSection("Audio / MIDI");
    addLine("Input Channels", juce::String(instance->getTotalNumInputChannels()));
    addLine("Output Channels", juce::String(instance->getTotalNumOutputChannels()));
    addLine("Accepts MIDI", boolText(instance->acceptsMidi()));
    addLine("Produces MIDI", boolText(instance->producesMidi()));
    addLine(
        "Routes MIDI To Later Tabs",
        boolText(
            ! hostedTab->bypassed
            && ! hostedTab->processingQuarantined.load(
                std::memory_order_acquire)
            && instance->producesMidi()
            && (hostedTab->pluginType == PluginSlotType::Synth
                || phi_midi_routing::isMidiOnlyProcessor(
                    false,
                    false,
                    true,
                    instance->getTotalNumInputChannels(),
                    instance->getTotalNumOutputChannels()))));
    addLine("Latency Samples", juce::String(instance->getLatencySamples()));
    addLine("Tail Length Seconds", juce::String(instance->getTailLengthSeconds(), 3));
    addLine("Parameter Count", juce::String(instance->getParameters().size()));

    addSection("Hosted Runtime Diagnostics");
    addLine(
        "Seqwencer Bridge Packets Received",
        juce::String(
            (juce::int64) seqwencerBridgeMessageCount.load(
                std::memory_order_relaxed)));

    addLine(
        "Process Calls Started",
        juce::String(
            (int64) hostedTab
                ->diagnosticProcessCallsStarted.load(
                    std::memory_order_relaxed)));

    addLine(
        "Process Calls Completed",
        juce::String(
            (int64) hostedTab
                ->diagnosticProcessCallsCompleted.load(
                    std::memory_order_relaxed)));

    addLine(
        "Last Process Time us",
        juce::String(
            hostedTab
                ->diagnosticLastProcessMicros.load(
                    std::memory_order_relaxed)));

    addLine(
        "Maximum Process Time us",
        juce::String(
            hostedTab
                ->diagnosticMaxProcessMicros.load(
                    std::memory_order_relaxed)));

    addLine(
        "Last MIDI Event Count",
        juce::String(
            hostedTab
                ->diagnosticLastMidiEventCount.load(
                    std::memory_order_relaxed)));

    addLine(
        "Maximum MIDI Event Count",
        juce::String(
            hostedTab
                ->diagnosticMaxMidiEventCount.load(
                    std::memory_order_relaxed)));

    addLine(
        "Last Release Event Count",
        juce::String(
            hostedTab
                ->diagnosticLastReleaseEventCount.load(
                    std::memory_order_relaxed)));

    addLine(
        "Maximum Release Event Count",
        juce::String(
            hostedTab
                ->diagnosticMaxReleaseEventCount.load(
                    std::memory_order_relaxed)));

    addLine(
        "Last Invalid Audio",
        boolText(
            hostedTab
                ->diagnosticLastInvalidAudio.load(
                    std::memory_order_relaxed)));

    addLine(
        "Parameter Callbacks Total",
        juce::String(
            (int64) hostedTab
                ->diagnosticParameterCallbacks.load(
                    std::memory_order_relaxed)));

    addLine(
        "Processor Changed Callbacks Total",
        juce::String(
            (int64) hostedTab
                ->diagnosticProcessorChangedCallbacks.load(
                    std::memory_order_relaxed)));

    addLine(
        "Last Block Parameter Callbacks",
        juce::String(
            (int64) hostedTab
                ->diagnosticLastBlockParameterCallbacks.load(
                    std::memory_order_relaxed)));

    addLine(
        "Last Block Processor Changed Callbacks",
        juce::String(
            (int64) hostedTab
                ->diagnosticLastBlockProcessorChangedCallbacks.load(
                    std::memory_order_relaxed)));

    addLine(
        "Hosted Panic Detections",
        juce::String(
            (int64) hostedTab
                ->diagnosticHostedPanicDetections.load(
                    std::memory_order_relaxed)));

    addLine(
        "Panic Process Time us",
        juce::String(
            hostedTab
                ->diagnosticPanicProcessMicros.load(
                    std::memory_order_relaxed)));

    addLine(
        "Panic MIDI Event Count",
        juce::String(
            hostedTab
                ->diagnosticPanicMidiEventCount.load(
                    std::memory_order_relaxed)));

    addLine(
        "Panic Release Event Count",
        juce::String(
            hostedTab
                ->diagnosticPanicReleaseEventCount.load(
                    std::memory_order_relaxed)));

    addLine(
        "Panic Invalid Audio",
        boolText(
            hostedTab
                ->diagnosticPanicInvalidAudio.load(
                    std::memory_order_relaxed)));

    addLine(
        "Panic Parameter Callbacks",
        juce::String(
            (int64) hostedTab
                ->diagnosticPanicParameterCallbacks.load(
                    std::memory_order_relaxed)));

    addLine(
        "Panic Processor Changed Callbacks",
        juce::String(
            (int64) hostedTab
                ->diagnosticPanicProcessorChangedCallbacks.load(
                    std::memory_order_relaxed)));

    addLine(
        "Processing Faults Caught",
        juce::String(
            (int64) hostedTab
                ->diagnosticProcessingFaultCount.load(
                    std::memory_order_relaxed)));

    addLine(
        "Processing Quarantined",
        boolText(
            hostedTab
                ->processingQuarantined.load(
                    std::memory_order_acquire)));

    addSection("Location / State");
    addLine("Loaded Path", hostedTab->slot != nullptr ? hostedTab->slot->getPluginPath() : juce::String());
    addLine("File / Identifier", description.fileOrIdentifier);
    addLine("Resolved File Path", pluginFile.getFullPathName());
    addLine("State Size Bytes", juce::String((int64) pluginState.getSize()));
    addLine("Current Pointer Map", getActivePointerMapSourceText(tabIndex));

    return text;
}

void PluginCore::buildMidiBufferForTab(
    int tabIndex,
    const juce::MidiBuffer& sourceMidi,
    juce::MidiBuffer& destMidi,
    bool releaseOnly) const
{
    static constexpr const char*
        midiChannelNames[16] =
        {
            "MIDI Ch: 1",
            "MIDI Ch: 2",
            "MIDI Ch: 3",
            "MIDI Ch: 4",
            "MIDI Ch: 5",
            "MIDI Ch: 6",
            "MIDI Ch: 7",
            "MIDI Ch: 8",
            "MIDI Ch: 9",
            "MIDI Ch: 10",
            "MIDI Ch: 11",
            "MIDI Ch: 12",
            "MIDI Ch: 13",
            "MIDI Ch: 14",
            "MIDI Ch: 15",
            "MIDI Ch: 16"
        };

    destMidi.clear();

    if (! juce::isPositiveAndBelow(
            tabIndex,
            hostedTabs.size()))
    {
        return;
    }

    auto* hostedTab =
        hostedTabs[tabIndex];

    if (hostedTab == nullptr)
        return;

    const auto& assignments =
        hostedTab->midiAssignedDeviceIdentifiers;

    const bool acceptsAllChannels =
        assignments.contains("MIDI Ch: All");

    for (const auto metadata : sourceMidi)
    {
        const auto& message =
            metadata.getMessage();

        if (releaseOnly)
        {
            bool isReleaseMessage =
                message.isNoteOff();

            if (message.isController())
            {
                const int controller =
                    message.getControllerNumber();

                const int value =
                    message.getControllerValue();

                isReleaseMessage =
                    isReleaseMessage
                    || (controller == 64
                        && value < 64)
                    || (controller == 66
                        && value < 64)
                    || controller == 120
                    || controller == 121
                    || controller == 123;
            }

            if (! isReleaseMessage)
                continue;
        }

        if (acceptsAllChannels)
        {
            destMidi.addEvent(
                message,
                metadata.samplePosition);

            continue;
        }

        const int channel =
            message.getChannel();

        if (channel < 1 || channel > 16)
            continue;

        if (assignments.contains(
                midiChannelNames[channel - 1]))
        {
            destMidi.addEvent(
                message,
                metadata.samplePosition);
        }
    }
}

const juce::StringArray& PluginCore::getAvailableMidiInputNames() const
{
    return availableMidiInputNames;
}

int PluginCore::getTabMidiAssignmentCount(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return 0;

    return hostedTabs[tabIndex]->midiAssignedDeviceIdentifiers.size();
}

bool PluginCore::isMidiInputAssignedToTab(int tabIndex, const juce::String& inputName) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    return hostedTabs[tabIndex]->midiAssignedDeviceIdentifiers.contains(inputName);
}

void PluginCore::setMidiInputAssignedToTab(int tabIndex,
                                           const juce::String& inputName,
                                           bool shouldBeAssigned)
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    auto& assignments = hostedTabs[tabIndex]->midiAssignedDeviceIdentifiers;

    if (shouldBeAssigned)
    {
        assignments.addIfNotAlreadyThere(inputName);
    }
    else
    {
        assignments.removeString(inputName);
    }

    markDirty();
}

void PluginCore::toggleMidiInputAssignedToTab(int tabIndex, const juce::String& inputName)
{
    const bool isAssigned = isMidiInputAssignedToTab(tabIndex, inputName);
    setMidiInputAssignedToTab(tabIndex, inputName, ! isAssigned);
}

void PluginCore::refreshAvailableMidiInputs()
{
    availableMidiInputNames.clear();
    availableMidiInputNames.add("MIDI Ch: All");

    for (int ch = 1; ch <= 16; ++ch)
        availableMidiInputNames.add("MIDI Ch: " + juce::String(ch));
}

void PluginCore::setRoutingViewSize(int width, int height)
{
    routingViewWidth = juce::jmax(100, width);
    routingViewHeight = juce::jmax(100, height);
    routingViewSizeValid = true;
}

int PluginCore::getRoutingViewWidth() const
{
    return routingViewWidth;
}

int PluginCore::getRoutingViewHeight() const
{
    return routingViewHeight;
}

bool PluginCore::hasRoutingViewSize() const
{
    return routingViewSizeValid;
}

const juce::AudioBuffer<float>& PluginCore::getAuxOutputBuffer(
    int auxIndex) const
{
    static const juce::AudioBuffer<float> emptyBuffer;

    if (! juce::isPositiveAndBelow(
            auxIndex,
            advancedAuxOutputCount))
    {
        return emptyBuffer;
    }

    return advancedAuxOutputScratchBuffers[
        static_cast<size_t>(auxIndex)];
}

juce::String PluginCore::getAdvancedAuxOutputNodeId(int auxIndex)
{
    return "AUX_" + juce::String(auxIndex + 1);
}

RoutingMode PluginCore::getRoutingMode() const noexcept
{
    return routingMode.load(std::memory_order_acquire);
}

void PluginCore::setRoutingMode(RoutingMode mode)
{
    if (mode == RoutingMode::Advanced)
    {
        ensureAdvancedRoutingInitialised();
        ensureAdvancedMidiRoutingInitialised();
        if (getRoutingMode() != mode)
            for (const auto& c : advancedRoutingConnections)
                if (c.feedback) { publishAdvancedRoutingGraph(); break; }
    }

    if (routingMode.exchange(mode, std::memory_order_acq_rel) != mode)
        markDirty();
}

bool PluginCore::isAdvancedRoutingInitialised() const noexcept
{
    return advancedRoutingInitialised;
}

juce::String PluginCore::getTabRoutingId(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size())
        || hostedTabs[tabIndex] == nullptr)
    {
        return {};
    }

    return hostedTabs[tabIndex]->routingId;
}

juce::Array<PluginCore::AdvancedAudioBusInfo>
PluginCore::getAdvancedInputBuses(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size())
        || hostedTabs[tabIndex] == nullptr)
    {
        return {};
    }

    return hostedTabs[tabIndex]->pluginInputBuses;
}

juce::Array<PluginCore::AdvancedAudioBusInfo>
PluginCore::getAdvancedOutputBuses(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size())
        || hostedTabs[tabIndex] == nullptr)
    {
        return {};
    }

    return hostedTabs[tabIndex]->pluginOutputBuses;
}

const PluginCore::AdvancedAudioBusInfo*
PluginCore::findAdvancedBus(
    const juce::Array<AdvancedAudioBusInfo>& buses,
    int busIndex)
{
    for (const auto& bus : buses)
        if (bus.busIndex == busIndex)
            return &bus;

    return nullptr;
}

int PluginCore::findTabIndexForRoutingId(
    const juce::String& routingIdToFind) const
{
    for (int i = 0; i < hostedTabs.size(); ++i)
    {
        const auto* tab = hostedTabs[i];

        if (tab != nullptr && tab->routingId == routingIdToFind)
            return i;
    }

    return -1;
}

bool PluginCore::isAdvancedOutputNode(const juce::String& nodeId) const
{
    return getAdvancedOutputIndex(nodeId) >= 0;
}

int PluginCore::getAdvancedOutputIndex(const juce::String& nodeId) const
{
    if (nodeId == advancedMainOutputNodeId)
        return 0;

    for (int auxIndex = 0;
         auxIndex < advancedAuxOutputCount;
         ++auxIndex)
    {
        if (nodeId == getAdvancedAuxOutputNodeId(auxIndex))
            return auxIndex + 1;
    }

    return -1;
}

bool PluginCore::isAdvancedSourcePort(
    const juce::String& nodeId,
    int busIndex,
    AdvancedRoutingConnectionType type) const
{
    if (type == AdvancedRoutingConnectionType::Midi)
    {
        return busIndex == 0
            && (nodeId == advancedAudioInputNodeId
                || findTabIndexForRoutingId(nodeId) >= 0);
    }

    if (nodeId == advancedAudioInputNodeId)
        return busIndex == 0;

    const int tabIndex = findTabIndexForRoutingId(nodeId);

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size())
        || hostedTabs[tabIndex] == nullptr)
    {
        return false;
    }

    return findAdvancedBus(
               hostedTabs[tabIndex]->pluginOutputBuses,
               busIndex)
           != nullptr;
}

bool PluginCore::isAdvancedDestinationPort(
    const juce::String& nodeId,
    int busIndex,
    AdvancedRoutingConnectionType type) const
{
    if (type == AdvancedRoutingConnectionType::Midi)
    {
        return busIndex == 0
            && findTabIndexForRoutingId(nodeId) >= 0;
    }

    if (isAdvancedOutputNode(nodeId))
        return busIndex == 0;

    const int tabIndex = findTabIndexForRoutingId(nodeId);

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size())
        || hostedTabs[tabIndex] == nullptr
        || getHostedTabType(tabIndex) != PluginSlotType::FX)
    {
        return false;
    }

    return findAdvancedBus(
               hostedTabs[tabIndex]->pluginInputBuses,
               busIndex)
           != nullptr;
}

juce::Array<AdvancedRoutingConnection>
PluginCore::getAdvancedRoutingConnections() const
{
    return advancedRoutingConnections;
}

juce::Array<AdvancedRoutingNodePosition>
PluginCore::getAdvancedRoutingNodePositions() const
{
    return advancedRoutingNodePositions;
}

bool PluginCore::advancedConnectionWouldCreateCycle(
    const juce::String& sourceNodeId,
    const juce::String& destinationNodeId,
    bool audioOnly) const
{
    if (sourceNodeId == advancedAudioInputNodeId
        || isAdvancedOutputNode(destinationNodeId))
    {
        return false;
    }

    if (sourceNodeId == destinationNodeId)
        return true;

    std::function<bool(const juce::String&,
                       std::unordered_set<std::string>&)> canReachSource;

    canReachSource =
        [this, &sourceNodeId, &canReachSource, audioOnly](
            const juce::String& current,
            std::unordered_set<std::string>& visited) -> bool
        {
            if (current == sourceNodeId)
                return true;

            const auto key = current.toStdString();
            if (! visited.insert(key).second)
                return false;

            for (const auto& connection :
                 advancedRoutingConnections)
            {
                if (! connection.feedback && connection.sourceNodeId == current
                    && (! audioOnly || connection.type == AdvancedRoutingConnectionType::Audio)
                    && ! isAdvancedOutputNode(
                        connection.destinationNodeId)
                    && canReachSource(
                        connection.destinationNodeId,
                        visited))
                {
                    return true;
                }
            }

            return false;
        };

    std::unordered_set<std::string> visited;
    return canReachSource(destinationNodeId, visited);
}

void PluginCore::publishAdvancedRoutingGraph()
{
    auto graph = std::make_shared<ResolvedAdvancedGraph>();
    graph->audioConnections.reserve(
        static_cast<size_t>(advancedRoutingConnections.size()));
    graph->midiConnections.reserve(
        static_cast<size_t>(advancedRoutingConnections.size()));

    for (int modelIndex = 0; modelIndex < advancedRoutingConnections.size(); ++modelIndex)
    {
        const auto& connection = advancedRoutingConnections.getReference(modelIndex);
        if (connection.type
            == AdvancedRoutingConnectionType::Midi)
        {
            ResolvedAdvancedMidiConnection resolvedMidi;
            resolvedMidi.sourceTabIndex =
                connection.sourceNodeId
                        == advancedAudioInputNodeId
                    ? -1
                    : findTabIndexForRoutingId(
                          connection.sourceNodeId);
            resolvedMidi.destinationTabIndex =
                findTabIndexForRoutingId(
                    connection.destinationNodeId);

            const bool sourceValid =
                connection.sourceBusIndex == 0
                && (connection.sourceNodeId
                        == advancedAudioInputNodeId
                    || resolvedMidi.sourceTabIndex >= 0);
            const bool destinationValid =
                connection.destinationBusIndex == 0
                && resolvedMidi.destinationTabIndex >= 0;

            if (sourceValid && destinationValid)
            {
                graph->midiConnections.push_back(
                    resolvedMidi);
            }

            continue;
        }

        ResolvedAdvancedConnection resolved;
        resolved.sourceTabIndex =
            connection.sourceNodeId == advancedAudioInputNodeId
                ? -1
                : findTabIndexForRoutingId(connection.sourceNodeId);

        resolved.destinationOutputIndex =
            getAdvancedOutputIndex(connection.destinationNodeId);

        if (resolved.destinationOutputIndex < 0)
        {
            resolved.destinationTabIndex =
                findTabIndexForRoutingId(
                    connection.destinationNodeId);
        }

        bool sourcePortValid = false;

        if (connection.sourceNodeId == advancedAudioInputNodeId)
        {
            sourcePortValid = connection.sourceBusIndex == 0;
            resolved.sourceChannelStart = 0;
            resolved.sourceChannelCount = 2;
        }
        else if (juce::isPositiveAndBelow(
                     resolved.sourceTabIndex,
                     hostedTabs.size()))
        {
            const auto* sourceTab =
                hostedTabs[resolved.sourceTabIndex];
            const auto* sourceBus =
                sourceTab != nullptr
                    ? findAdvancedBus(
                          sourceTab->pluginOutputBuses,
                          connection.sourceBusIndex)
                    : nullptr;

            if (sourceBus != nullptr)
            {
                sourcePortValid = true;
                resolved.sourceChannelStart =
                    sourceBus->processBufferChannelStart;
                resolved.sourceChannelCount =
                    sourceBus->channelCount;
            }
        }

        bool destinationPortValid = false;

        if (resolved.destinationOutputIndex >= 0)
        {
            destinationPortValid =
                connection.destinationBusIndex == 0;
            resolved.destinationChannelStart = 0;
            resolved.destinationChannelCount = 2;
        }
        else if (juce::isPositiveAndBelow(
                     resolved.destinationTabIndex,
                     hostedTabs.size()))
        {
            const auto* destinationTab =
                hostedTabs[resolved.destinationTabIndex];
            const auto* destinationBus =
                destinationTab != nullptr
                    ? findAdvancedBus(
                          destinationTab->pluginInputBuses,
                          connection.destinationBusIndex)
                    : nullptr;

            if (destinationBus != nullptr)
            {
                destinationPortValid = true;
                resolved.destinationChannelStart =
                    destinationBus->processBufferChannelStart;
                resolved.destinationChannelCount =
                    destinationBus->channelCount;
            }
        }

        const bool sourceValid =
            connection.sourceNodeId == advancedAudioInputNodeId
            || resolved.sourceTabIndex >= 0;

        const bool destinationValid =
            resolved.destinationOutputIndex >= 0
            || resolved.destinationTabIndex >= 0;

        if (sourceValid
            && destinationValid
            && sourcePortValid
            && destinationPortValid)
        {
            if (! connection.feedback)
                graph->audioConnections.push_back(resolved);
            else if (resolved.sourceTabIndex >= 0 && resolved.destinationTabIndex >= 0
                     && getHostedTabType(resolved.sourceTabIndex) == PluginSlotType::FX
                     && getHostedTabType(resolved.destinationTabIndex) == PluginSlotType::FX)
            {
                const int channels = juce::jmin(resolved.sourceChannelCount, resolved.destinationChannelCount);
                if (channels > 0)
                    graph->feedbackConnections.push_back({ resolved, modelIndex,
                        std::make_shared<phi::FeedbackReturn>(channels, hostBufferSampleCapacity,
                            currentSampleRate, connection.feedbackGainDb) });
            }
        }
    }

    std::atomic_store_explicit(
        &resolvedAdvancedGraph,
        std::shared_ptr<const ResolvedAdvancedGraph>(graph),
        std::memory_order_release);
}

void PluginCore::ensureAdvancedRoutingInitialised()
{
    if (advancedRoutingInitialised)
        return;

    advancedRoutingConnections.clearQuick();

    juce::Array<int> fxTabs;
    for (int i = 0; i < hostedTabs.size(); ++i)
    {
        if (getHostedTabType(i) == PluginSlotType::FX)
            fxTabs.add(i);
    }

    auto addDefaultConnection =
        [this](const juce::String& source,
               const juce::String& destination)
        {
            AdvancedRoutingConnection connection;
            connection.sourceNodeId = source;
            connection.destinationNodeId = destination;
            advancedRoutingConnections.add(connection);
        };

    auto findNextFx = [&fxTabs](int afterIndex)
    {
        for (const auto fxIndex : fxTabs)
            if (fxIndex > afterIndex)
                return fxIndex;
        return -1;
    };

    const int firstFx = findNextFx(-1);
    addDefaultConnection(
        advancedAudioInputNodeId,
        firstFx >= 0
            ? getTabRoutingId(firstFx)
            : advancedMainOutputNodeId);

    for (int tabIndex = 0;
         tabIndex < hostedTabs.size();
         ++tabIndex)
    {
        const auto type = getHostedTabType(tabIndex);

        if (type == PluginSlotType::Synth)
        {
            const int nextFx = findNextFx(tabIndex);
            addDefaultConnection(
                getTabRoutingId(tabIndex),
                nextFx >= 0
                    ? getTabRoutingId(nextFx)
                    : advancedMainOutputNodeId);
        }
        else if (type == PluginSlotType::FX)
        {
            const int nextFx = findNextFx(tabIndex);
            addDefaultConnection(
                getTabRoutingId(tabIndex),
                nextFx >= 0
                    ? getTabRoutingId(nextFx)
                    : advancedMainOutputNodeId);
        }
    }

    advancedRoutingInitialised = true;
    publishAdvancedRoutingGraph();
}

void PluginCore::ensureAdvancedMidiRoutingInitialised()
{
    if (advancedMidiRoutingInitialised)
        return;

    juce::String sourceNodeId = advancedAudioInputNodeId;

    for (int tabIndex = 0;
         tabIndex < hostedTabs.size();
         ++tabIndex)
    {
        if (getHostedTabType(tabIndex)
            == PluginSlotType::Empty)
        {
            continue;
        }

        const auto destinationNodeId =
            getTabRoutingId(tabIndex);

        if (destinationNodeId.isEmpty())
            continue;

        AdvancedRoutingConnection connection;
        connection.type =
            AdvancedRoutingConnectionType::Midi;
        connection.sourceNodeId = sourceNodeId;
        connection.destinationNodeId = destinationNodeId;
        advancedRoutingConnections.add(connection);

        const auto* tab = hostedTabs[tabIndex];
        if (tab != nullptr
            && (tab->pluginProducesMidi
                || tab->hasProducedGeneratedMidi))
        {
            sourceNodeId = destinationNodeId;
        }
    }

    advancedMidiRoutingInitialised = true;
    publishAdvancedRoutingGraph();
}

bool PluginCore::addAdvancedRoutingConnection(
    const juce::String& sourceNodeId,
    int sourceBusIndex,
    const juce::String& destinationNodeId,
    int destinationBusIndex,
    AdvancedRoutingConnectionType type,
    juce::String* errorMessage)
{
    ensureAdvancedRoutingInitialised();
    ensureAdvancedMidiRoutingInitialised();

    if (! isAdvancedSourcePort(sourceNodeId,
                               sourceBusIndex,
                               type)
        || ! isAdvancedDestinationPort(destinationNodeId,
                                        destinationBusIndex,
                                        type))
    {
        if (errorMessage != nullptr)
            *errorMessage = "That connection is not available.";
        return false;
    }

    if (sourceNodeId == destinationNodeId)
    {
        if (errorMessage != nullptr)
            *errorMessage = "A block cannot be connected to itself.";
        return false;
    }

    for (const auto& connection : advancedRoutingConnections)
    {
        if (connection.sourceNodeId == sourceNodeId
            && connection.type == type
            && connection.sourceBusIndex == sourceBusIndex
            && connection.destinationNodeId == destinationNodeId
            && connection.destinationBusIndex == destinationBusIndex)
        {
            return false;
        }
    }

    const bool cycle = advancedConnectionWouldCreateCycle(sourceNodeId, destinationNodeId);
    const bool feedback = cycle && type == AdvancedRoutingConnectionType::Audio
        && getHostedTabType(findTabIndexForRoutingId(sourceNodeId)) == PluginSlotType::FX
        && getHostedTabType(findTabIndexForRoutingId(destinationNodeId)) == PluginSlotType::FX
        && advancedConnectionWouldCreateCycle(sourceNodeId, destinationNodeId, true);
    if (cycle && ! feedback)
    {
        if (errorMessage != nullptr)
            *errorMessage = "That cable would create a routing feedback loop.";
        return false;
    }

    AdvancedRoutingConnection connection;
    connection.type = type;
    connection.sourceNodeId = sourceNodeId;
    connection.sourceBusIndex = sourceBusIndex;
    connection.destinationNodeId = destinationNodeId;
    connection.destinationBusIndex = destinationBusIndex;
    connection.feedback = feedback;
    advancedRoutingConnections.add(connection);
    publishAdvancedRoutingGraph();
    markDirty();
    return true;
}

bool PluginCore::removeAdvancedRoutingConnection(
    const juce::String& sourceNodeId,
    int sourceBusIndex,
    const juce::String& destinationNodeId,
    int destinationBusIndex,
    AdvancedRoutingConnectionType type)
{
    for (int i = advancedRoutingConnections.size(); --i >= 0;)
    {
        const auto& connection = advancedRoutingConnections.getReference(i);

        if (connection.sourceNodeId == sourceNodeId
            && connection.type == type
            && connection.sourceBusIndex == sourceBusIndex
            && connection.destinationNodeId == destinationNodeId
            && connection.destinationBusIndex == destinationBusIndex)
        {
            advancedRoutingConnections.remove(i);
            publishAdvancedRoutingGraph();
            markDirty();
            return true;
        }
    }

    return false;
}

bool PluginCore::reconnectAdvancedRoutingConnection(
    const juce::String& oldSourceNodeId,
    int oldSourceBusIndex,
    const juce::String& oldDestinationNodeId,
    int oldDestinationBusIndex,
    const juce::String& newSourceNodeId,
    int newSourceBusIndex,
    const juce::String& newDestinationNodeId,
    int newDestinationBusIndex,
    AdvancedRoutingConnectionType type,
    juce::String* errorMessage)
{
    ensureAdvancedRoutingInitialised();
    ensureAdvancedMidiRoutingInitialised();

    int originalIndex = -1;
    for (int i = 0; i < advancedRoutingConnections.size(); ++i)
    {
        const auto& connection =
            advancedRoutingConnections.getReference(i);
        if (connection.sourceNodeId == oldSourceNodeId
            && connection.type == type
            && connection.sourceBusIndex == oldSourceBusIndex
            && connection.destinationNodeId == oldDestinationNodeId
            && connection.destinationBusIndex == oldDestinationBusIndex)
        {
            originalIndex = i;
            break;
        }
    }

    if (originalIndex < 0)
    {
        if (errorMessage != nullptr)
            *errorMessage = "The original cable is no longer available.";
        return false;
    }

    if (oldSourceNodeId == newSourceNodeId
        && oldSourceBusIndex == newSourceBusIndex
        && oldDestinationNodeId == newDestinationNodeId
        && oldDestinationBusIndex == newDestinationBusIndex)
    {
        return true;
    }

    if (! isAdvancedSourcePort(newSourceNodeId,
                               newSourceBusIndex,
                               type)
        || ! isAdvancedDestinationPort(newDestinationNodeId,
                                        newDestinationBusIndex,
                                        type))
    {
        if (errorMessage != nullptr)
            *errorMessage = "That connection is not available.";
        return false;
    }

    if (newSourceNodeId == newDestinationNodeId)
    {
        if (errorMessage != nullptr)
            *errorMessage = "A block cannot be connected to itself.";
        return false;
    }

    for (int i = 0; i < advancedRoutingConnections.size(); ++i)
    {
        if (i == originalIndex)
            continue;

        const auto& connection =
            advancedRoutingConnections.getReference(i);
        if (connection.sourceNodeId == newSourceNodeId
            && connection.type == type
            && connection.sourceBusIndex == newSourceBusIndex
            && connection.destinationNodeId == newDestinationNodeId
            && connection.destinationBusIndex == newDestinationBusIndex)
        {
            if (errorMessage != nullptr)
                *errorMessage = "That cable already exists.";
            return false;
        }
    }

    const auto originalConnection =
        advancedRoutingConnections.getReference(originalIndex);
    advancedRoutingConnections.remove(originalIndex);

    const bool cycle = advancedConnectionWouldCreateCycle(newSourceNodeId, newDestinationNodeId);
    const bool feedback = cycle && type == AdvancedRoutingConnectionType::Audio
        && getHostedTabType(findTabIndexForRoutingId(newSourceNodeId)) == PluginSlotType::FX
        && getHostedTabType(findTabIndexForRoutingId(newDestinationNodeId)) == PluginSlotType::FX
        && advancedConnectionWouldCreateCycle(newSourceNodeId, newDestinationNodeId, true);
    if (cycle && ! feedback)
    {
        advancedRoutingConnections.insert(originalIndex,
                                          originalConnection);
        if (errorMessage != nullptr)
            *errorMessage =
                "That cable would create a routing feedback loop.";
        return false;
    }

    AdvancedRoutingConnection replacement;
    replacement.type = type;
    replacement.sourceNodeId = newSourceNodeId;
    replacement.sourceBusIndex = newSourceBusIndex;
    replacement.destinationNodeId = newDestinationNodeId;
    replacement.destinationBusIndex = newDestinationBusIndex;
    replacement.feedback = feedback;
    // Reconnected feedback starts muted, including when moving an existing return.
    advancedRoutingConnections.insert(originalIndex, replacement);
    publishAdvancedRoutingGraph();
    markDirty();
    return true;
}

void PluginCore::setAdvancedFeedbackGain(const AdvancedRoutingConnection& key, float gainDb)
{
    if (! std::isfinite(gainDb)) return;
    gainDb = juce::jlimit(-100.0f, 0.0f, gainDb);
    for (int i = 0; i < advancedRoutingConnections.size(); ++i)
    {
        auto& c = advancedRoutingConnections.getReference(i);
        if (! c.feedback || c.type != key.type || c.sourceNodeId != key.sourceNodeId
            || c.destinationNodeId != key.destinationNodeId || c.sourceBusIndex != key.sourceBusIndex
            || c.destinationBusIndex != key.destinationBusIndex) continue;
        if (c.feedbackGainDb == gainDb) return;
        c.feedbackGainDb = gainDb;
        const auto graph = std::atomic_load_explicit(&resolvedAdvancedGraph, std::memory_order_acquire);
        if (graph != nullptr)
            for (const auto& feedback : graph->feedbackConnections)
                if (feedback.modelIndex == i) feedback.state->setGainDb(gainDb);
        markDirty();
        return;
    }
}

void PluginCore::setAdvancedFeedbackPosition(const AdvancedRoutingConnection& key, juce::Point<int> position, bool userMoved)
{
    for (auto& c : advancedRoutingConnections)
    {
        if (! c.feedback || c.type != key.type || c.sourceNodeId != key.sourceNodeId
            || c.destinationNodeId != key.destinationNodeId || c.sourceBusIndex != key.sourceBusIndex
            || c.destinationBusIndex != key.destinationBusIndex) continue;
        if (c.feedbackX == position.x && c.feedbackY == position.y) return;
        c.feedbackX = position.x;
        c.feedbackY = position.y;
        // A visual move must not rebuild the audio graph or clear feedback history.
        // Automatic placement on session load is not an edit by the user.
        if (userMoved) markDirty();
        return;
    }
}

void PluginCore::clearAdvancedRoutingConnections()
{
    ensureAdvancedRoutingInitialised();
    advancedRoutingConnections.clearQuick();
    publishAdvancedRoutingGraph();
    markDirty();
}

void PluginCore::removeAdvancedRoutingForNode(
    const juce::String& nodeId)
{
    for (int i = advancedRoutingConnections.size(); --i >= 0;)
    {
        const auto& connection = advancedRoutingConnections.getReference(i);
        if (connection.sourceNodeId == nodeId
            || connection.destinationNodeId == nodeId)
        {
            advancedRoutingConnections.remove(i);
        }
    }

    for (int i = advancedRoutingNodePositions.size(); --i >= 0;)
        if (advancedRoutingNodePositions.getReference(i).nodeId == nodeId)
            advancedRoutingNodePositions.remove(i);
}

void PluginCore::setAdvancedRoutingNodePosition(
    const juce::String& nodeId,
    juce::Point<int> position)
{
    for (auto& nodePosition : advancedRoutingNodePositions)
    {
        if (nodePosition.nodeId == nodeId)
        {
            if (nodePosition.x == position.x
                && nodePosition.y == position.y)
            {
                return;
            }

            nodePosition.x = position.x;
            nodePosition.y = position.y;
            markDirty();
            return;
        }
    }

    AdvancedRoutingNodePosition nodePosition;
    nodePosition.nodeId = nodeId;
    nodePosition.x = position.x;
    nodePosition.y = position.y;
    advancedRoutingNodePositions.add(nodePosition);
    markDirty();
}

juce::Point<int> PluginCore::getAdvancedRoutingNodePosition(
    const juce::String& nodeId,
    juce::Point<int> fallback) const
{
    for (const auto& nodePosition : advancedRoutingNodePositions)
        if (nodePosition.nodeId == nodeId)
            return { nodePosition.x, nodePosition.y };

    return fallback;
}

void PluginCore::setAdvancedRoutingViewSize(int width, int height)
{
    advancedRoutingViewWidth = juce::jmax(700, width);
    advancedRoutingViewHeight = juce::jmax(450, height);
    advancedRoutingViewSizeValid = true;
}

int PluginCore::getAdvancedRoutingViewWidth() const
{
    return advancedRoutingViewWidth;
}

int PluginCore::getAdvancedRoutingViewHeight() const
{
    return advancedRoutingViewHeight;
}

bool PluginCore::hasAdvancedRoutingViewSize() const
{
    return advancedRoutingViewSizeValid;
}

SlotModel& PluginCore::getMainSlot()
{
    auto* tab = getSelectedHostedTab();
    jassert(tab != nullptr);
    return *tab->slot;
}

const SlotModel& PluginCore::getMainSlot() const
{
    auto* tab = getSelectedHostedTab();
    jassert(tab != nullptr);
    return *tab->slot;
}

void PluginCore::attachToHostedPlugin(juce::AudioPluginInstance* instance)
{
    if (instance != nullptr)
        instance->addListener(this);
}

void PluginCore::detachFromHostedPlugin(juce::AudioPluginInstance* instance)
{
    if (instance != nullptr)
        instance->removeListener(this);
}

void PluginCore::refreshHostedPluginCapabilities(
    HostedTabState& tab)
{
    tab.pluginInputBuses.clearQuick();
    tab.pluginOutputBuses.clearQuick();

    if (tab.pluginInstance == nullptr)
    {
        tab.pluginInputChannelCount = 0;
        tab.pluginOutputChannelCount = 0;
        tab.pluginProducesMidi = false;
        tab.pluginAcceptsMidi = false;
        return;
    }

    if (tab.processingQuarantined.load(
            std::memory_order_acquire))
    {
        return;
    }

    tab.pluginInputChannelCount =
        juce::jmax(
            0,
            tab.pluginInstance
                ->getTotalNumInputChannels());

    tab.pluginOutputChannelCount =
        juce::jmax(
            0,
            tab.pluginInstance
                ->getTotalNumOutputChannels());

    tab.pluginProducesMidi =
        tab.pluginInstance->producesMidi();
    tab.pluginAcceptsMidi = tab.pluginInstance->acceptsMidi();

    auto cacheBuses = [&tab](bool isInput)
    {
        auto& destination = isInput
                                ? tab.pluginInputBuses
                                : tab.pluginOutputBuses;
        const int busCount =
            tab.pluginInstance->getBusCount(isInput);

        for (int busIndex = 0;
             busIndex < busCount;
             ++busIndex)
        {
            auto* bus = tab.pluginInstance->getBus(
                isInput,
                busIndex);

            if (bus == nullptr || ! bus->isEnabled())
                continue;

            const int channelCount =
                juce::jmax(0, bus->getNumberOfChannels());

            if (channelCount <= 0)
                continue;

            AdvancedAudioBusInfo info;
            info.busIndex = busIndex;
            info.processBufferChannelStart =
                tab.pluginInstance
                    ->getChannelIndexInProcessBlockBuffer(
                        isInput,
                        busIndex,
                        0);
            info.channelCount = channelCount;
            info.name = bus->getName().trim();

            if (info.name.isEmpty())
            {
                info.name =
                    juce::String(isInput ? "Input " : "Output ")
                    + juce::String(busIndex + 1);
            }

            destination.add(info);
        }
    };

    cacheBuses(true);
    cacheBuses(false);
}

void PluginCore::resizeHostedTabScratchBuffers(
    HostedTabState& tab)
{
    tab.audioScratchChannelCapacity =
        juce::jmax(
            hostBufferChannelCapacity,
            juce::jmax(
                tab.pluginInputChannelCount,
                tab.pluginOutputChannelCount));

    tab.audioScratchSampleCapacity =
        hostBufferSampleCapacity;

    tab.audioScratchBuffer.setSize(
        tab.audioScratchChannelCapacity,
        tab.audioScratchSampleCapacity,
        false,
        true,
        false);

    tab.audioScratchBuffer.clear();

    if (tab.pluginType == PluginSlotType::FX)
    {
        tab.audioBypassScratchBuffer.setSize(
            tab.audioScratchChannelCapacity,
            tab.audioScratchSampleCapacity,
            false,
            true,
            false);

        tab.audioBypassScratchBuffer.clear();
    }
}

void PluginCore::disposeHostedPluginInstance(
    HostedTabState& tab,
    const juce::String& diagnosticContext,
    bool releaseHealthyPluginResources)
{
    tab.isSeqwencer = false;
    tab.needsLegacyThornVst3Compatibility = false;
    tab.pluginInputChannelCount = 0;
    tab.pluginOutputChannelCount = 0;
    tab.pluginProducesMidi = false;
    tab.pluginAcceptsMidi = false;

    if (tab.pluginInstance == nullptr)
    {
        tab.processingQuarantined.store(
            false,
            std::memory_order_release);
        return;
    }

    const bool abandonWithoutCleanup =
        tab.processingQuarantined.load(
            std::memory_order_acquire);

    if (hostedPluginWillBeDisposedCallback)
    {
        hostedPluginWillBeDisposedCallback(
            tab.pluginInstance.get(),
            abandonWithoutCleanup);
    }

    if (abandonWithoutCleanup)
    {
        const auto pluginName =
            tab.slot != nullptr
                ? tab.slot->getLoadedPluginName()
                : juce::String();

        auto* abandonedInstance =
            tab.pluginInstance.release();

        tab.processingQuarantined.store(
            false,
            std::memory_order_release);

        DebugLog::write(
            juce::String(
                "[PluginQuarantine] faulted instance abandoned without cleanup"
                " | context=")
            + diagnosticContext
            + " | plugin="
            + (pluginName.isNotEmpty()
                   ? pluginName
                   : juce::String("Unknown")));

        juce::ignoreUnused(abandonedInstance);
        return;
    }

    if (releaseHealthyPluginResources)
        tab.pluginInstance->releaseResources();

    tab.pluginInstance.reset();
    tab.processingQuarantined.store(
        false,
        std::memory_order_release);
}

void PluginCore::discardClosedTabUndoState()
{
    if (closedTabUndoState != nullptr)
    {
        disposeHostedPluginInstance(
            *closedTabUndoState,
            "Discard deleted-tab undo");
        closedTabUndoState.reset();
    }

    closedTabUndoIndex = -1;
    closedTabUsedEmptyReplacement = false;
    closedTabAdvancedConnections.clearQuick();
    closedTabHadAdvancedPosition = false;
    closedTabAdvancedPosition = {};
    closedTabMacroMappings.clearQuick();
    closedTabLastTouchedParameter = {};
}

PluginCore::HostedTabState* PluginCore::getSelectedHostedTab()
{
    if (! juce::isPositiveAndBelow(selectedTabIndex, hostedTabs.size()))
        return nullptr;

    return hostedTabs[selectedTabIndex];
}

const PluginCore::HostedTabState* PluginCore::getSelectedHostedTab() const
{
    if (! juce::isPositiveAndBelow(selectedTabIndex, hostedTabs.size()))
        return nullptr;

    return hostedTabs[selectedTabIndex];
}

int PluginCore::findHostedTabIndexForProcessor(const juce::AudioProcessor* processor) const
{
    if (processor == nullptr)
        return -1;

    for (int i = 0; i < hostedTabs.size(); ++i)
    {
        const auto* tab = hostedTabs[i];

        if (tab != nullptr && tab->pluginInstance.get() == processor)
            return i;
    }

    return -1;
}

juce::String PluginCore::getHostedPluginDisplayName(int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return {};

    const auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr)
        return {};

    if (tab->pluginInstance != nullptr)
    {
        juce::PluginDescription description;
        tab->pluginInstance->fillInPluginDescription(description);

        if (description.name.isNotEmpty())
            return description.name;
    }

    if (tab->slot != nullptr)
    {
        auto loadedName = tab->slot->getLoadedPluginName().trim();

        if (loadedName.isNotEmpty())
            return loadedName;
    }

    return tab->tabName;
}

int PluginCore::findMacroMappingIndexByMacroSlot(int macroIndex) const
{
    for (int i = 0; i < macroMappings.size(); ++i)
    {
        if (macroMappings.getReference(i).macroIndex == macroIndex)
            return i;
    }

    return -1;
}

int PluginCore::findMacroMappingIndexByTarget(
    int tabIndex,
    int parameterIndex) const
{
    for (int i = 0; i < macroMappings.size(); ++i)
    {
        const auto& mapping =
            macroMappings.getReference(i);

        if (mapping.tabIndex == tabIndex
            && mapping.parameterIndex == parameterIndex)
        {
            return i;
        }
    }

    return -1;
}

void PluginCore::captureLastTouchedParameter(juce::AudioProcessor* processor,
                                             int parameterIndex,
                                             float newValue)
{
    const int tabIndex = findHostedTabIndexForProcessor(processor);

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return;

    auto* tab = hostedTabs[tabIndex];

    if (tab == nullptr || tab->pluginInstance == nullptr)
        return;

    if (! juce::isPositiveAndBelow(parameterIndex, tab->pluginInstance->getParameters().size()))
        return;

    auto* parameter = tab->pluginInstance->getParameters()[parameterIndex];

    if (parameter == nullptr)
        return;

    lastTouchedParameter.tabIndex = tabIndex;
    lastTouchedParameter.pluginName = getHostedPluginDisplayName(tabIndex);
    lastTouchedParameter.parameterIndex = parameterIndex;
    lastTouchedParameter.parameterName = parameter->getName(128);
    lastTouchedParameter.lastValue = newValue;
    lastTouchedParameter.valid = true;
}

bool PluginCore::scanPluginDescriptionsForFile(const juce::String& pluginPath,
                                               juce::OwnedArray<juce::PluginDescription>& typesFound,
                                               juce::String& errorMessage)
{
    typesFound.clear();
    errorMessage.clear();

    const juce::File pluginFile(pluginPath);

    DebugLog::write("[PluginLoadDiagnostic] 01 scan begin | path="
                    + pluginFile.getFullPathName());

    if (! pluginFile.exists())
    {
        errorMessage = "Plugin file does not exist";
        DebugLog::write("[PluginLoadDiagnostic] 02 scan rejected | reason="
                        + errorMessage);
        return false;
    }

    const bool isVST3 =
        pluginFile.hasFileExtension(".vst3");

    const bool isVST2 =
        pluginFile.hasFileExtension(".dll");

    if (! isVST3 && ! isVST2)
    {
        errorMessage = "Unsupported plugin format";
        DebugLog::write("[PluginLoadDiagnostic] 02 scan rejected | reason="
                        + errorMessage);
        return false;
    }

    if (isVST3
        && isPolyHostInterfaceVst3File(pluginFile))
    {
        errorMessage =
            "PolyHostInterface cannot host its own VST3 "
            "recursively.\n\n"
            "The load request was blocked to prevent a crash.";

        DebugLog::write(
            "[Plugin] blocked recursive PolyHostInterface "
            "VST3 scan | path="
            + pluginFile.getFullPathName());

        return false;
    }

   #if ! JUCE_PLUGINHOST_VST3
    if (isVST3)
    {
        errorMessage = "VST3 hosting is not enabled";
        return false;
    }
   #endif

   #if ! JUCE_PLUGINHOST_VST
    if (isVST2)
    {
        errorMessage = "VST2 hosting is not enabled";
        return false;
    }
   #endif

    ensurePluginFormatsInitialised();

    for (int i = 0; i < formatManager.getNumFormats(); ++i)
    {
        auto* format = formatManager.getFormat(i);

        if (format == nullptr)
            continue;

        const bool formatIsVST3 = format->getName().containsIgnoreCase("VST3");
        const bool formatIsVST2 = format->getName().containsIgnoreCase("VST")
                                  && ! formatIsVST3;

        if (isVST3 && formatIsVST3)
        {
            DebugLog::write("[PluginLoadDiagnostic] 03 format scan call begin | format="
                            + format->getName());
            format->findAllTypesForFile(typesFound, pluginPath);
            DebugLog::write("[PluginLoadDiagnostic] 04 format scan call returned | types="
                            + juce::String(typesFound.size()));
            break;
        }

        if (isVST2 && formatIsVST2)
        {
            DebugLog::write("[PluginLoadDiagnostic] 03 format scan call begin | format="
                            + format->getName());
            format->findAllTypesForFile(typesFound, pluginPath);
            DebugLog::write("[PluginLoadDiagnostic] 04 format scan call returned | types="
                            + juce::String(typesFound.size()));
            break;
        }
    }

    if (typesFound.isEmpty())
    {
        errorMessage = "No plugin type found in file";
        DebugLog::write("[PluginLoadDiagnostic] 05 scan failed | reason="
                        + errorMessage);
        return false;
    }

    DebugLog::write("[PluginLoadDiagnostic] 06 scan complete | types="
                    + juce::String(typesFound.size())
                    + " | firstName="
                    + typesFound[0]->name
                    + " | firstFormat="
                    + typesFound[0]->pluginFormatName);

    return true;
}

bool PluginCore::loadMainSlotPluginFromDescription(const juce::PluginDescription& description)
{
    DebugLog::write("[PluginLoadDiagnostic] 10 core load begin | name="
                    + description.name
                    + " | format="
                    + description.pluginFormatName
                    + " | path="
                    + description.fileOrIdentifier);

    auto* selectedTab =
        getSelectedHostedTab();

    if (selectedTab == nullptr)
    {
        DebugLog::write("[PluginLoadDiagnostic] 11 core load stopped | reason=no selected tab");
        return false;
    }

    if (isPolyHostInterfaceVst3Description(
            description))
    {
        const juce::String errorMessage =
            "PolyHostInterface cannot host its own VST3 "
            "recursively. The load request was blocked "
            "to prevent a crash.";

        if (selectedTab->slot != nullptr)
        {
            selectedTab->slot->setPluginPath(
                description.fileOrIdentifier);

            selectedTab->slot->setLastError(
                errorMessage);
        }

        statusText =
            "Load blocked: recursive PolyHostInterface "
            "hosting is not allowed";

        DebugLog::write(
            "[Plugin] blocked recursive PolyHostInterface "
            "VST3 load | path="
            + description.fileOrIdentifier);

        return false;
    }

    DebugLog::write("[PluginLoadDiagnostic] 12 previous plugin unload begin");
    unloadMainSlotPlugin();
    DebugLog::write("[PluginLoadDiagnostic] 13 previous plugin unload returned");

    selectedTab = getSelectedHostedTab();

    if (selectedTab == nullptr)
    {
        DebugLog::write("[PluginLoadDiagnostic] 14 core load stopped | reason=selected tab lost after unload");
        return false;
    }

    juce::String errorMessage;

    const double sampleRateToUse = (currentSampleRate > 0.0) ? currentSampleRate : 44100.0;
    const int blockSizeToUse = (currentBlockSize > 0) ? currentBlockSize : 512;

    const juce::File pluginFile(description.fileOrIdentifier);

    const bool descriptionFormatIsVST3 = description.pluginFormatName.containsIgnoreCase("VST3");
    const bool descriptionFormatIsVST2 = description.pluginFormatName.containsIgnoreCase("VST")
                                      && ! descriptionFormatIsVST3;

    const bool isVST3 = descriptionFormatIsVST3 || pluginFile.hasFileExtension(".vst3");
    const bool isVST2 = descriptionFormatIsVST2 || pluginFile.hasFileExtension(".dll");
    const bool useLegacyThornVst3Compatibility =
        needsLegacyThornVst3Compatibility(
            description);

    ensurePluginFormatsInitialised();

    std::unique_ptr<juce::AudioPluginInstance> instance;

    for (int i = 0; i < formatManager.getNumFormats(); ++i)
    {
        auto* format = formatManager.getFormat(i);

        if (format == nullptr)
            continue;

        const bool formatIsVST3 = format->getName().containsIgnoreCase("VST3");
        const bool formatIsVST2 = format->getName().containsIgnoreCase("VST")
                                  && ! formatIsVST3;

        if (isVST3 && ! formatIsVST3)
            continue;

        if (isVST2 && ! formatIsVST2)
            continue;

        DebugLog::write("[PluginLoadDiagnostic] 20 instance creation call begin | format="
                        + format->getName()
                        + " | sampleRate="
                        + juce::String(sampleRateToUse, 2)
                        + " | blockSize="
                        + juce::String(blockSizeToUse));

        instance = format->createInstanceFromDescription(description,
                                                         sampleRateToUse,
                                                         blockSizeToUse,
                                                         errorMessage);

        DebugLog::write("[PluginLoadDiagnostic] 21 instance creation call returned | success="
                        + juce::String(instance != nullptr ? "true" : "false")
                        + " | error="
                        + errorMessage);

        if (instance != nullptr)
            break;
    }

    if (instance == nullptr)
    {
        juce::String fullError = errorMessage.isNotEmpty() ? errorMessage
                                                           : "Unknown instantiation failure";

        selectedTab->slot->clearPlugin();
        selectedTab->slot->setPluginPath(description.fileOrIdentifier);
        selectedTab->slot->setLastError(fullError);
        statusText = "Load failed: " + fullError;
        DebugLog::write("[PluginLoadDiagnostic] 22 core load failed | reason="
                        + fullError);
        return false;
    }

    instance->enableAllBuses();

    if (playbackPrepared.load())
    {
        DebugLog::write("[PluginLoadDiagnostic] 30 prepareToPlay call begin");
        prepareHostedPluginInstance(
            *instance,
            useLegacyThornVst3Compatibility,
            currentSampleRate,
            currentBlockSize);
        DebugLog::write("[PluginLoadDiagnostic] 31 prepareToPlay call returned");
    }
    else
    {
        DebugLog::write("[PluginLoadDiagnostic] 31 prepareToPlay skipped | playback not prepared");
    }

    selectedTab->pluginType =
        slotTypeFromDescription(description);
    selectedTab->isSeqwencer =
        description.name.equalsIgnoreCase("Seqwencer");
    selectedTab->needsLegacyThornVst3Compatibility =
        useLegacyThornVst3Compatibility;

    DebugLog::write("[PluginLoadDiagnostic] 40 channel query begin");

    const int totalInputChannels =
        instance->getTotalNumInputChannels();

    const int totalOutputChannels =
        instance->getTotalNumOutputChannels();

    selectedTab->pluginInputChannelCount =
        juce::jmax(0, totalInputChannels);

    selectedTab->pluginOutputChannelCount =
        juce::jmax(0, totalOutputChannels);

    selectedTab->pluginProducesMidi =
        instance->producesMidi();
    selectedTab->pluginAcceptsMidi = instance->acceptsMidi();

    DebugLog::write("[PluginLoadDiagnostic] 41 channel query returned | inputs="
                    + juce::String(totalInputChannels)
                    + " | outputs="
                    + juce::String(totalOutputChannels));

    selectedTab->audioScratchChannelCapacity =
        juce::jmax(
            hostBufferChannelCapacity,
            juce::jmax(
                juce::jmax(0, totalInputChannels),
                juce::jmax(0, totalOutputChannels)));

    selectedTab->audioScratchSampleCapacity =
        hostBufferSampleCapacity;

    DebugLog::write("[PluginLoadDiagnostic] 42 scratch buffer allocation begin | channels="
                    + juce::String(selectedTab->audioScratchChannelCapacity)
                    + " | samples="
                    + juce::String(selectedTab->audioScratchSampleCapacity));

    selectedTab->audioScratchBuffer.setSize(
        selectedTab->audioScratchChannelCapacity,
        selectedTab->audioScratchSampleCapacity,
        false,
        true,
        false);

    selectedTab->audioScratchBuffer.clear();

    if (selectedTab->pluginType == PluginSlotType::FX)
    {
        selectedTab->audioBypassScratchBuffer.setSize(
            selectedTab->audioScratchChannelCapacity,
            selectedTab->audioScratchSampleCapacity,
            false,
            true,
            false);

        selectedTab->audioBypassScratchBuffer.clear();
    }

    DebugLog::write("[PluginLoadDiagnostic] 43 scratch buffer allocation returned");

    DebugLog::write("[PluginLoadDiagnostic] 50 instance ownership transfer begin");
    selectedTab->processingQuarantined.store(
        false,
        std::memory_order_release);
    selectedTab->pluginInstance =
        std::move(instance);
    refreshHostedPluginCapabilities(*selectedTab);
    resizeHostedTabScratchBuffers(*selectedTab);
    DebugLog::write("[PluginLoadDiagnostic] 51 instance ownership transfer returned");

    DebugLog::write("[PluginLoadDiagnostic] 52 listener attach begin");
    attachToHostedPlugin(
        selectedTab->pluginInstance.get());
    DebugLog::write("[PluginLoadDiagnostic] 53 listener attach returned");

    selectedTab->slot->setPluginLoaded(true);
    selectedTab->slot->setLoadedPluginName(description.name);
    selectedTab->slot->setPluginPath(description.fileOrIdentifier);
    selectedTab->slot->setLastError({});

    selectedTab->pointerJumpPoints.clear();
    selectedTab->pointerFreeZones.clear();
    loadGlobalPointerMapForTab(selectedTabIndex);

    clearTabRestoreIssue(*selectedTab);

    if (advancedRoutingInitialised)
    {
        if (selectedTab->pluginType == PluginSlotType::Synth)
        {
            for (int i = advancedRoutingConnections.size(); --i >= 0;)
            {
                if (advancedRoutingConnections
                        .getReference(i)
                        .type
                        == AdvancedRoutingConnectionType::Audio
                    && (advancedRoutingConnections.getReference(i).destinationNodeId == selectedTab->routingId
                        || (advancedRoutingConnections.getReference(i).feedback
                            && advancedRoutingConnections.getReference(i).sourceNodeId == selectedTab->routingId)))
                {
                    advancedRoutingConnections.remove(i);
                }
            }
        }

        bool hasAudioOutputConnection = false;

        for (const auto& connection : advancedRoutingConnections)
        {
            if (connection.type
                    == AdvancedRoutingConnectionType::Audio
                && ! connection.feedback
                && connection.sourceNodeId
                    == selectedTab->routingId)
            {
                hasAudioOutputConnection = true;
                break;
            }
        }

        if (! hasAudioOutputConnection)
        {
            AdvancedRoutingConnection connection;
            connection.sourceNodeId = selectedTab->routingId;
            connection.destinationNodeId =
                advancedMainOutputNodeId;
            advancedRoutingConnections.add(connection);
        }

        if (advancedMidiRoutingInitialised)
        {
            bool hasMidiInputConnection = false;

            for (const auto& connection :
                 advancedRoutingConnections)
            {
                if (connection.type
                        == AdvancedRoutingConnectionType::Midi
                    && connection.destinationNodeId
                        == selectedTab->routingId)
                {
                    hasMidiInputConnection = true;
                    break;
                }
            }

            if (! hasMidiInputConnection)
            {
                AdvancedRoutingConnection connection;
                connection.type =
                    AdvancedRoutingConnectionType::Midi;
                connection.sourceNodeId =
                    advancedAudioInputNodeId;
                connection.destinationNodeId =
                    selectedTab->routingId;
                advancedRoutingConnections.add(connection);
            }
        }

        publishAdvancedRoutingGraph();
    }

    statusText = "Plugin instantiated";
    DebugLog::write("[PluginLoadDiagnostic] 60 core load complete");
    markDirty();
    suppressDirtyMarkingFor(1500);
    return true;
}

bool PluginCore::loadMainSlotPluginFromPath(const juce::String& pluginPath)
{
    juce::OwnedArray<juce::PluginDescription> typesFound;
    juce::String errorMessage;

    if (! scanPluginDescriptionsForFile(pluginPath, typesFound, errorMessage))
    {
        auto* selectedTab = getSelectedHostedTab();

        if (selectedTab != nullptr && selectedTab->slot != nullptr)
        {
            selectedTab->slot->setPluginPath(pluginPath);
            selectedTab->slot->setLastError(errorMessage);
        }

        statusText = "Load failed: " + errorMessage;
        return false;
    }

    return loadMainSlotPluginFromDescription(*typesFound[0]);
}

bool PluginCore::loadMainSlotPluginFromPathMatchingSessionData(const juce::String& pluginPath,
                                                               const SessionPluginData& pluginData)
{
    juce::OwnedArray<juce::PluginDescription> typesFound;
    juce::String errorMessage;

    if (! scanPluginDescriptionsForFile(pluginPath, typesFound, errorMessage))
    {
        auto* selectedTab = getSelectedHostedTab();

        if (selectedTab != nullptr && selectedTab->slot != nullptr)
        {
            selectedTab->slot->setPluginPath(pluginPath);
            selectedTab->slot->setLastError(errorMessage);
        }

        quarantinePlugin(pluginData, "Plugin scan failed: " + errorMessage);
        statusText = "Load failed: " + errorMessage;
        return false;
    }

    auto tryLoadDescription = [this, &pluginData](const juce::PluginDescription& description)
    {
        if (loadMainSlotPluginFromDescription(description))
        {
            clearPluginQuarantine(pluginData);
            return true;
        }

        juce::String reason = "Plugin instantiation failed";

        if (auto* selectedTab = getSelectedHostedTab())
            if (selectedTab->slot != nullptr && selectedTab->slot->getLastError().isNotEmpty())
                reason << ": " << selectedTab->slot->getLastError();

        quarantinePlugin(pluginData, reason);
        return false;
    };

    for (int i = 0; i < typesFound.size(); ++i)
    {
        if (pluginDescriptionMatchesSessionPluginData(*typesFound[i], pluginData))
            return tryLoadDescription(*typesFound[i]);
    }

    return tryLoadDescription(*typesFound[0]);
}

void PluginCore::unloadMainSlotPlugin()
{
    auto* selectedTab = getSelectedHostedTab();

    if (selectedTab == nullptr)
        return;

    detachFromHostedPlugin(selectedTab->pluginInstance.get());
    disposeHostedPluginInstance(*selectedTab, "Unload main slot");

    selectedTab->slot->clearPlugin();
    dirtyMarkingResumeTimeMs = 0;
}

void PluginCore::resetForNewPreset()
{
    discardClosedTabUndoState();

    DebugLog::write("[PresetTeardown] 11 core reset entered | tabs="
                    + juce::String(hostedTabs.size()));

    for (int tabIndex = 0;
         tabIndex < hostedTabs.size();
         ++tabIndex)
    {
        auto* tab = hostedTabs[tabIndex];

        if (tab == nullptr)
            continue;

        DebugLog::write("[PresetTeardown] 12 listener detach begin | tab="
                        + juce::String(tabIndex));
        detachFromHostedPlugin(tab->pluginInstance.get());
        DebugLog::write("[PresetTeardown] 13 listener detach returned | tab="
                        + juce::String(tabIndex));

        DebugLog::write("[PresetTeardown] 14 plugin disposal begin | tab="
                        + juce::String(tabIndex));
        disposeHostedPluginInstance(
            *tab,
            "New preset tab " + juce::String(tabIndex));
        DebugLog::write("[PresetTeardown] 17 plugin disposal returned | tab="
                        + juce::String(tabIndex));
    }

    DebugLog::write("[PresetTeardown] 18 hosted tabs clear begin");
    hostedTabs.clear();
    DebugLog::write("[PresetTeardown] 18 hosted tabs clear returned");
    selectedTabIndex = 0;

    sessionDocument.clear();
    clearLastPresetLoadReport();
    statusText = "Ready";
    macroMappings.clear();
    lastTouchedParameter = {};
    macroCurrentValues.fill(0.0f);
    seqwencerTargetBrowserRequestPending.store(
        -1,
        std::memory_order_release);
    seqwencerSerialPairMask.store(0, std::memory_order_release);
    for (auto& state : seqwencerLaneStates)
        state = {};
    dirtyMarkingResumeTimeMs = 0;
    routingViewWidth = 800;
    routingViewHeight = 500;
    routingViewSizeValid = false;
    advancedRoutingViewWidth = 1100;
    advancedRoutingViewHeight = 700;
    advancedRoutingViewSizeValid = false;
    advancedRoutingConnections.clearQuick();
    advancedRoutingNodePositions.clearQuick();
    advancedRoutingInitialised = false;
    advancedMidiRoutingInitialised = false;
    routingMode.store(RoutingMode::Simple,
                      std::memory_order_release);
    publishAdvancedRoutingGraph();

    addTab("Empty");
    markClean();

    DebugLog::write("[PresetTeardown] 18 core reset complete");
}

juce::AudioPluginInstance* PluginCore::getMainPluginInstance() const
{
    auto* selectedTab = getSelectedHostedTab();
    return selectedTab != nullptr ? selectedTab->pluginInstance.get() : nullptr;
}

juce::AudioPluginInstance* PluginCore::getPluginInstanceForTab(
    int tabIndex) const
{
    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return nullptr;

    auto* tab = hostedTabs[tabIndex];
    return tab != nullptr ? tab->pluginInstance.get() : nullptr;
}

void PluginCore::setHostedPluginWillBeDisposedCallback(
    HostedPluginWillBeDisposedCallback callback)
{
    hostedPluginWillBeDisposedCallback =
        std::move(callback);
}

juce::String PluginCore::getMainSlotPluginPath() const
{
    auto* selectedTab = getSelectedHostedTab();
    return selectedTab != nullptr ? selectedTab->slot->getPluginPath()
                                  : juce::String();
}

void PluginCore::getMainSlotPluginState(juce::MemoryBlock& destData) const
{
    destData.reset();

    auto* selectedTab = getSelectedHostedTab();

    if (selectedTab == nullptr || selectedTab->pluginInstance == nullptr)
        return;

    selectedTab->pluginInstance->getStateInformation(destData);
}

bool PluginCore::setMainSlotPluginState(const void* data, int sizeInBytes)
{
    auto* selectedTab = getSelectedHostedTab();

    if (selectedTab == nullptr || selectedTab->pluginInstance == nullptr)
        return false;

    if (data == nullptr || sizeInBytes <= 0)
        return false;

    selectedTab->pluginInstance->setStateInformation(data, sizeInBytes);
    selectedTab->pluginInstance->enableAllBuses();
    refreshHostedPluginCapabilities(*selectedTab);
    resizeHostedTabScratchBuffers(*selectedTab);

    if (advancedRoutingInitialised)
        publishAdvancedRoutingGraph();

    return true;
}

SessionTabData PluginCore::buildSessionTabData(int tabIndex) const
{
    SessionTabData tabData;
    tabData.index = tabIndex;
    tabData.tabName = createDefaultTabName(tabIndex);
    tabData.type = PluginSlotType::Empty;
    tabData.bypassed = false;
    tabData.outputGainDb = 0.0f;
    tabData.hasSavedWindowBounds = routingViewSizeValid;
    tabData.savedWindowWidth = routingViewWidth;
    tabData.savedWindowHeight = routingViewHeight;
    tabData.pointerLaneTolerance = 30.0f;
    tabData.pointerAdjustMethodOverride = 0;
    tabData.hasPlugin = false;

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return tabData;

    auto* hostedTab = hostedTabs[tabIndex];
    tabData.routingId = hostedTab->routingId;
    tabData.tabName = hostedTab->tabName;
    tabData.bypassed = hostedTab->bypassed;
    tabData.outputGainDb = hostedTab->outputGainDb.load(
        std::memory_order_acquire);
    tabData.pointerAdjustMethodOverride = hostedTab->pointerAdjustMethodOverride;
    tabData.pointerLaneTolerance = hostedTab->pointerLaneTolerance;
    tabData.pointerAdjustSensitivity = hostedTab->pointerAdjustSensitivity;
    tabData.selectedGlobalPointerMapRelativePath = hostedTab->selectedGlobalPointerMapRelativePath;
    tabData.selectedGlobalPointerMapName = hostedTab->selectedGlobalPointerMapName;
    tabData.midiAssignedDeviceIdentifiers = hostedTab->midiAssignedDeviceIdentifiers;

    auto* instance = hostedTab->pluginInstance.get();

    if (instance == nullptr)
    {
        if (hostedTab->restoreIssueActive && hostedTab->restoreIssueHasPluginData)
        {
            tabData.type = hostedTab->restoreIssueType;
            tabData.hasPlugin = true;
            tabData.plugin = hostedTab->restoreIssuePluginData;
        }

        return tabData;
    }

    juce::MemoryBlock pluginState;
    instance->getStateInformation(pluginState);

    juce::PluginDescription description;
    instance->fillInPluginDescription(description);

    const juce::File pluginFile(description.fileOrIdentifier);

    tabData.type = slotTypeFromDescription(description);
    tabData.hasPlugin = true;

    tabData.plugin.pluginName = description.name;
    tabData.plugin.pluginDescriptiveName = description.descriptiveName;
    tabData.plugin.pluginPath = pluginFile.getFullPathName();
    tabData.plugin.pluginPathRelative = AppSettings::makePathPortable(pluginFile);
    tabData.plugin.pluginPathDriveFlexible = AppSettings::getDriveFlexiblePath(pluginFile);
    tabData.plugin.pluginStateBase64 = memoryBlockToBase64(pluginState);
    tabData.plugin.pluginFormatName = description.pluginFormatName;
    tabData.plugin.pluginFileOrIdentifier = description.fileOrIdentifier;
    tabData.plugin.pluginUniqueId = description.uniqueId;
    tabData.plugin.isInstrument = description.isInstrument;
    tabData.plugin.pluginManufacturer = description.manufacturerName;
    tabData.plugin.pluginVersion = description.version;

    return tabData;
}

SessionTabData PluginCore::buildMainTabSessionData() const
{
    return buildSessionTabData(selectedTabIndex);
}

bool PluginCore::restoreTabFromSessionData(int tabIndex,
                                           const SessionTabData& tabData,
                                           juce::StringArray& warnings)
{
    warnings.clear();

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return false;

    auto previousSelected = selectedTabIndex;
    selectedTabIndex = tabIndex;

    auto* selectedTab = getSelectedHostedTab();
    if (selectedTab == nullptr)
    {
        selectedTabIndex = previousSelected;
        return false;
    }

    if (tabData.routingId.trim().isNotEmpty())
        selectedTab->routingId = tabData.routingId.trim();

    selectedTab->tabName = tabData.tabName.isNotEmpty() ? tabData.tabName
                                                        : "Empty";
    clearTabRestoreIssue(*selectedTab);
    selectedTab->bypassed = tabData.bypassed;
    selectedTab->bypassNeedsInitialisation.store(true, std::memory_order_release);
    selectedTab->outputGainDb.store(
        juce::jlimit(-12.0f, 12.0f, tabData.outputGainDb),
        std::memory_order_release);
    selectedTab->pointerAdjustMethodOverride = tabData.pointerAdjustMethodOverride;
    selectedTab->pointerLaneTolerance = tabData.pointerLaneTolerance;
    selectedTab->pointerAdjustSensitivity = juce::jlimit(1, 20, tabData.pointerAdjustSensitivity);
    selectedTab->selectedGlobalPointerMapRelativePath = tabData.selectedGlobalPointerMapRelativePath;
    selectedTab->selectedGlobalPointerMapName = tabData.selectedGlobalPointerMapName;
    selectedTab->pointerJumpPoints.clear();
    selectedTab->pointerFreeZones.clear();

    const auto requestedGlobalPointerMapRelativePath = selectedTab->selectedGlobalPointerMapRelativePath.trim();
    const auto requestedGlobalPointerMapName = selectedTab->selectedGlobalPointerMapName.trim();
    const bool shouldCheckRequestedGlobalPointerMap =
        (requestedGlobalPointerMapRelativePath.isNotEmpty() || requestedGlobalPointerMapName.isNotEmpty());

    selectedTab->midiAssignedDeviceIdentifiers = tabData.midiAssignedDeviceIdentifiers;

    if (selectedTab->midiAssignedDeviceIdentifiers.isEmpty())
        selectedTab->midiAssignedDeviceIdentifiers.add("MIDI Ch: All");

    if (tabData.hasSavedWindowBounds
        && tabData.savedWindowWidth > 0
        && tabData.savedWindowHeight > 0)
    {
        routingViewWidth = tabData.savedWindowWidth;
        routingViewHeight = tabData.savedWindowHeight;
        routingViewSizeValid = true;
    }

    unloadMainSlotPlugin();

    if (! tabData.hasPlugin)
    {
        rebuildTabModelFromHostedTabs();
        selectedTabIndex = previousSelected;
        return true;
    }

    juce::String quarantineReason;

    if (isPluginQuarantined(tabData.plugin, &quarantineReason))
    {
        const auto displayName = makePluginQuarantineDisplayName(tabData.plugin);

        juce::String message;
        message << "This plugin was skipped because it is quarantined for this session.\n\n";
        message << "Plugin: " << displayName << "\n";
        message << "Reason: " << quarantineReason << "\n\n";
        message << "The plugin was not loaded to protect the preset restore process. "
                   "Use Replace Plugin or reload the preset after restarting PolyHost to try again.";

        setTabRestoreIssue(tabIndex, tabData.plugin, false, message);

        warnings.add("Skipped quarantined plugin for tab: "
                     + getTabAttentionTitle(tabIndex)
                     + " ("
                     + displayName
                     + "): "
                     + quarantineReason);

        if (selectedTab->slot != nullptr)
        {
            selectedTab->slot->setPluginPath(tabData.plugin.pluginPath);
            selectedTab->slot->setLastError("Quarantined: " + quarantineReason);
        }

        rebuildTabModelFromHostedTabs();
        statusText = "Skipped quarantined plugin";
        selectedTabIndex = previousSelected;
        return false;
    }

    const auto resolvedPluginFile = AppSettings::resolvePluginPath(
        tabData.plugin.pluginPath,
        tabData.plugin.pluginPathRelative,
        tabData.plugin.pluginPathDriveFlexible);

    if (! resolvedPluginFile.existsAsFile())
    {
        const auto displayName = makePluginQuarantineDisplayName(tabData.plugin);

        juce::String message;
        message << "This plugin is missing and could not be restored.\n\n";
        message << "Plugin: " << displayName << "\n";
        message << "Saved path: " << tabData.plugin.pluginPath << "\n\n";
        message << "Use the button above or File > Locate Missing Plugins... to locate the plugin.";

        setTabRestoreIssue(tabIndex, tabData.plugin, true, message);

        warnings.add("Could not locate plugin for tab: " + getTabAttentionTitle(tabIndex));
        statusText = "Plugin file missing";

        MissingPluginEntry entry;
        entry.tabIndex = tabIndex;
        entry.pluginName = tabData.plugin.pluginName;
        entry.pluginPath = tabData.plugin.pluginPath;
        entry.pluginPathRelative = tabData.plugin.pluginPathRelative;
        entry.pluginPathDriveFlexible = tabData.plugin.pluginPathDriveFlexible;
        entry.pluginStateBase64 = tabData.plugin.pluginStateBase64;
        entry.pluginFormatName = tabData.plugin.pluginFormatName;
        entry.isInstrument = tabData.plugin.isInstrument;
        entry.pluginManufacturer = tabData.plugin.pluginManufacturer;
        entry.pluginVersion = tabData.plugin.pluginVersion;
        missingPlugins.add(entry);

        rebuildTabModelFromHostedTabs();
        selectedTabIndex = previousSelected;
        return false;
    }

    beginPluginLoadCrashMarker(tabData.plugin, tabIndex);

    if (! loadMainSlotPluginFromPathMatchingSessionData(resolvedPluginFile.getFullPathName(),
                                                       tabData.plugin))
    {
        clearPluginLoadCrashMarker();

        juce::String failureReason = "Plugin load failed";

        if (selectedTab->slot != nullptr && selectedTab->slot->getLastError().isNotEmpty())
            failureReason = selectedTab->slot->getLastError();

        const auto displayName = makePluginQuarantineDisplayName(tabData.plugin);

        juce::String message;
        message << "This plugin file was found, but PolyHost could not load it.\n\n";
        message << "Plugin: " << displayName << "\n";
        message << "Reason: " << failureReason << "\n\n";
        message << "The plugin has been quarantined for this session so preset restore will not keep retrying it. "
                   "You can replace it manually using the load button below.";

        setTabRestoreIssue(tabIndex, tabData.plugin, false, message);

        warnings.add("Failed to load plugin for tab: "
                     + getTabAttentionTitle(tabIndex)
                     + " (quarantined for this session)");

        rebuildTabModelFromHostedTabs();
        selectedTabIndex = previousSelected;
        return false;
    }

    if (shouldCheckRequestedGlobalPointerMap)
        loadGlobalPointerMapForTab(tabIndex);

    if (shouldCheckRequestedGlobalPointerMap)
    {
        const auto mapsDir = getPointerMapsDirectory();
        const auto selectedMapFile = getGlobalPointerMapFileForTab(tabIndex);
        const auto selectedMapRelativePath = selectedMapFile.existsAsFile()
            ? selectedMapFile.getRelativePathFrom(mapsDir).trim()
            : juce::String();
        const auto selectedMapName = selectedMapFile.existsAsFile()
            ? selectedMapFile.getFileNameWithoutExtension().trim()
            : juce::String();

        auto tabDisplayName = tabData.plugin.pluginName.trim();

        if (tabDisplayName.isEmpty())
            tabDisplayName = tabData.plugin.pluginDescriptiveName.trim();

        if (tabDisplayName.isEmpty())
            tabDisplayName = tabData.tabName.trim();

        if (tabDisplayName.isEmpty())
            tabDisplayName = "Tab " + juce::String(tabIndex + 1);

        auto requestedDisplayName = requestedGlobalPointerMapName;

        if (requestedDisplayName.isEmpty())
            requestedDisplayName = juce::File(requestedGlobalPointerMapRelativePath).getFileNameWithoutExtension();

        if (requestedDisplayName.isEmpty())
            requestedDisplayName = "selected external pointer map";

        if (! selectedMapFile.existsAsFile())
        {
            warnings.add("External pointer map not found for tab: "
                         + tabDisplayName
                         + " | requested="
                         + requestedDisplayName
                         + (requestedGlobalPointerMapRelativePath.isNotEmpty()
                              ? " | saved relative path=" + requestedGlobalPointerMapRelativePath
                              : juce::String()));
        }
        else if (requestedGlobalPointerMapRelativePath.isNotEmpty()
                 && ! selectedMapRelativePath.equalsIgnoreCase(requestedGlobalPointerMapRelativePath))
        {
            int sameNameMatchCount = 0;

            if (requestedGlobalPointerMapName.isNotEmpty())
            {
                const auto matchingFiles = findMatchingGlobalPointerMapFilesForTab(tabIndex);

                for (const auto& file : matchingFiles)
                    if (file.getFileNameWithoutExtension().trim().equalsIgnoreCase(requestedGlobalPointerMapName))
                        ++sameNameMatchCount;
            }

            if (requestedGlobalPointerMapName.isNotEmpty()
                && selectedMapName.equalsIgnoreCase(requestedGlobalPointerMapName)
                && sameNameMatchCount == 1)
            {
                warnings.add("External pointer map moved for tab: "
                             + tabDisplayName
                             + " | requested="
                             + requestedDisplayName
                             + " | saved relative path="
                             + requestedGlobalPointerMapRelativePath
                             + " | loaded="
                             + selectedMapRelativePath);
            }
            else if (requestedGlobalPointerMapName.isNotEmpty()
                     && selectedMapName.equalsIgnoreCase(requestedGlobalPointerMapName)
                     && sameNameMatchCount > 1)
            {
                warnings.add("External pointer map path changed and filename is duplicated for tab: "
                             + tabDisplayName
                             + " | requested="
                             + requestedDisplayName
                             + " | saved relative path="
                             + requestedGlobalPointerMapRelativePath
                             + " | loaded="
                             + selectedMapRelativePath
                             + " | matching filenames="
                             + juce::String(sameNameMatchCount));
            }
            else
            {
                warnings.add("External pointer map fallback used for tab: "
                             + tabDisplayName
                             + " | requested="
                             + requestedDisplayName
                             + " | saved relative path="
                             + requestedGlobalPointerMapRelativePath
                             + " | loaded="
                             + selectedMapRelativePath);
            }
        }
    }

    if (tabData.plugin.pluginStateBase64.isNotEmpty())
    {
        juce::MemoryBlock pluginState;

        if (pluginState.fromBase64Encoding(tabData.plugin.pluginStateBase64))
        {
            if (! setMainSlotPluginState(pluginState.getData(),
                                         static_cast<int>(pluginState.getSize())))
            {
                warnings.add("Failed to restore plugin state for tab: " + tabData.tabName);
            }
        }
        else
        {
            warnings.add("Invalid plugin state data for tab: " + tabData.tabName);
        }
    }

    clearPluginLoadCrashMarker();

    rebuildTabModelFromHostedTabs();
    selectedTabIndex = previousSelected;
    return true;
}

bool PluginCore::restoreMainTabFromSessionData(const SessionTabData& tabData,
                                               juce::StringArray& warnings)
{
    return restoreTabFromSessionData(selectedTabIndex, tabData, warnings);
}

SessionData PluginCore::buildSessionData() const
{
    SessionData sessionData;
    sessionData.name = getSessionName();
    sessionData.hostTempoBpm = 120.0;
    sessionData.selectedTabIndex = selectedTabIndex;
    sessionData.routingMode = getRoutingMode();
    sessionData.advancedRoutingInitialised = advancedRoutingInitialised;
    sessionData.advancedMidiRoutingInitialised =
        advancedMidiRoutingInitialised;
    sessionData.hasSimpleRoutingViewSize = routingViewSizeValid;
    sessionData.simpleRoutingViewWidth = routingViewWidth;
    sessionData.simpleRoutingViewHeight = routingViewHeight;
    sessionData.hasAdvancedRoutingViewSize = advancedRoutingViewSizeValid;
    sessionData.advancedRoutingViewWidth = advancedRoutingViewWidth;
    sessionData.advancedRoutingViewHeight = advancedRoutingViewHeight;

    for (int i = 0; i < hostedTabs.size(); ++i)
        sessionData.tabs.add(buildSessionTabData(i));

    sessionData.advancedRoutingConnections = advancedRoutingConnections;
    sessionData.advancedRoutingNodePositions = advancedRoutingNodePositions;
    sessionData.macroMappings = macroMappings;
    return sessionData;
}

bool PluginCore::restoreSessionData(const SessionData& sessionData,
                                    juce::StringArray& warnings)
{
    discardClosedTabUndoState();

    warnings.clear();
    missingPlugins.clear();
    importUnclosedPluginLoadCrashMarker(warnings);

    DebugLog::write("[PresetTeardown] 11 preset restore teardown entered | tabs="
                    + juce::String(hostedTabs.size()));

    for (int tabIndex = 0;
         tabIndex < hostedTabs.size();
         ++tabIndex)
    {
        auto* tab = hostedTabs[tabIndex];

        if (tab == nullptr)
            continue;

        DebugLog::write("[PresetTeardown] 12 listener detach begin | tab="
                        + juce::String(tabIndex));
        detachFromHostedPlugin(tab->pluginInstance.get());
        DebugLog::write("[PresetTeardown] 13 listener detach returned | tab="
                        + juce::String(tabIndex));

        DebugLog::write("[PresetTeardown] 14 plugin disposal begin | tab="
                        + juce::String(tabIndex));
        disposeHostedPluginInstance(
            *tab,
            "Preset restore tab " + juce::String(tabIndex));
        DebugLog::write("[PresetTeardown] 17 plugin disposal returned | tab="
                        + juce::String(tabIndex));
    }

    DebugLog::write("[PresetTeardown] 18 hosted tabs clear begin");
    hostedTabs.clear();
    DebugLog::write("[PresetTeardown] 18 hosted tabs clear returned");
    selectedTabIndex = 0;
    routingViewWidth = 800;
    routingViewHeight = 500;
    routingViewSizeValid = false;
    advancedRoutingViewWidth = 1100;
    advancedRoutingViewHeight = 700;
    advancedRoutingViewSizeValid = false;
    advancedRoutingConnections.clearQuick();
    advancedRoutingNodePositions.clearQuick();
    advancedRoutingInitialised = false;
    advancedMidiRoutingInitialised = false;
    routingMode.store(RoutingMode::Simple,
                      std::memory_order_release);
    publishAdvancedRoutingGraph();
    macroMappings.clear();
    lastTouchedParameter = {};
    macroCurrentValues.fill(0.0f);

    if (sessionData.tabs.isEmpty())
    {
        addTab("Empty");
        statusText = "Preset loaded";
        markClean();
        suppressDirtyMarkingFor(1500);
        return true;
    }

    for (int i = 0; i < sessionData.tabs.size(); ++i)
    {
        auto tabName = sessionData.tabs.getReference(i).tabName;
        addTab(tabName.isNotEmpty() ? tabName : createDefaultTabName(i));
    }

    markClean();

    for (int i = 0; i < sessionData.tabs.size(); ++i)
    {
        juce::StringArray tabWarnings;
        restoreTabFromSessionData(i, sessionData.tabs.getReference(i), tabWarnings);
        warnings.addArray(tabWarnings);
    }

    selectedTabIndex = juce::jlimit(0,
                                    juce::jmax(0, hostedTabs.size() - 1),
                                    sessionData.selectedTabIndex);

    macroMappings = sessionData.macroMappings;

    advancedRoutingConnections = sessionData.advancedRoutingConnections;
    advancedRoutingNodePositions = sessionData.advancedRoutingNodePositions;
    advancedRoutingInitialised = sessionData.advancedRoutingInitialised;
    advancedMidiRoutingInitialised =
        sessionData.advancedMidiRoutingInitialised;

    if (sessionData.routingMode == RoutingMode::Advanced)
    {
        ensureAdvancedRoutingInitialised();
        ensureAdvancedMidiRoutingInitialised();
    }

    if (sessionData.hasSimpleRoutingViewSize)
    {
        routingViewWidth = sessionData.simpleRoutingViewWidth;
        routingViewHeight = sessionData.simpleRoutingViewHeight;
        routingViewSizeValid = true;
    }

    if (sessionData.hasAdvancedRoutingViewSize)
    {
        advancedRoutingViewWidth = sessionData.advancedRoutingViewWidth;
        advancedRoutingViewHeight = sessionData.advancedRoutingViewHeight;
        advancedRoutingViewSizeValid = true;
    }

    routingMode.store(sessionData.routingMode,
                      std::memory_order_release);
    publishAdvancedRoutingGraph();

    rebuildTabModelFromHostedTabs();
    statusText = "Preset loaded";
    markClean();
    suppressDirtyMarkingFor(1500);
    return true;
}

void PluginCore::ensureValidSelectedTab()
{
    if (hostedTabs.isEmpty())
    {
        selectedTabIndex = 0;
        return;
    }

    selectedTabIndex = juce::jlimit(0, hostedTabs.size() - 1, selectedTabIndex);
}

void PluginCore::rebuildTabModelFromHostedTabs()
{
    tabModel.clear();

    for (int i = 0; i < hostedTabs.size(); ++i)
    {
        auto* hostedTab = hostedTabs[i];

        PluginSlotType tabType = PluginSlotType::Empty;
        juce::String tabName = "Empty";

        if (hostedTab->tabName.isNotEmpty())
            tabName = hostedTab->tabName;

        if (hostedTab->restoreIssueActive)
        {
            if (hostedTab->restoreIssueTitle.isNotEmpty())
                tabName = hostedTab->restoreIssueTitle;

            tabType = hostedTab->restoreIssueType;
        }
        else if (hostedTab->slot != nullptr && hostedTab->slot->isPluginLoaded())
        {
            if (hostedTab->pluginInstance != nullptr)
            {
                juce::PluginDescription description;
                hostedTab->pluginInstance->fillInPluginDescription(description);

                tabType = description.isInstrument ? PluginSlotType::Synth
                                                   : PluginSlotType::FX;

                if (description.name.isNotEmpty())
                    tabName = description.name;
            }
        }

        tabModel.addTab(tabName, tabType, i == selectedTabIndex);
    }

    ensureValidSelectedTab();

    if (tabModel.getNumTabs() > 0)
        tabModel.selectTab(selectedTabIndex);
}

juce::String PluginCore::createDefaultTabName(int index) const
{
    juce::ignoreUnused(index);
    return "Empty";
}

void PluginCore::suppressDirtyMarkingFor(int milliseconds)
{
    dirtyMarkingResumeTimeMs = juce::Time::getMillisecondCounter()
                             + (juce::uint32) juce::jmax(0, milliseconds);
}

bool PluginCore::isDirtyMarkingSuppressed() const
{
    return dirtyMarkingResumeTimeMs != 0
        && juce::Time::getMillisecondCounter() < dirtyMarkingResumeTimeMs;
}

bool PluginCore::hasLastTouchedParameter() const
{
    return lastTouchedParameter.valid;
}

PluginCore::LastTouchedParameter PluginCore::getLastTouchedParameter() const
{
    return lastTouchedParameter;
}

juce::String PluginCore::getLastTouchedParameterDescription() const
{
    if (! lastTouchedParameter.valid)
        return "None";

    juce::String tabText = "Tab " + juce::String(lastTouchedParameter.tabIndex + 1);
    juce::String pluginText = lastTouchedParameter.pluginName.isNotEmpty()
                                ? lastTouchedParameter.pluginName
                                : "Unknown Plugin";
    juce::String parameterText = lastTouchedParameter.parameterName.isNotEmpty()
                                ? lastTouchedParameter.parameterName
                                : ("Parameter " + juce::String(lastTouchedParameter.parameterIndex));

    return tabText + " / " + pluginText + " / " + parameterText;
}

const juce::Array<SessionData::MacroMapping>& PluginCore::getMacroMappings() const
{
    return macroMappings;
}

bool PluginCore::isMacroMapped(int macroIndex) const
{
    return findMacroMappingIndexByMacroSlot(macroIndex) >= 0;
}

int PluginCore::getNextFreeMacroIndex() const
{
    constexpr int maxMacroCount = 128;

    for (int macroIndex = 0; macroIndex < maxMacroCount; ++macroIndex)
    {
        if (! isMacroMapped(macroIndex))
            return macroIndex;
    }

    return -1;
}

bool PluginCore::assignLastTouchedToNextFreeMacro()
{
    if (! lastTouchedParameter.valid)
        return false;

    for (int i = 0; i < macroMappings.size(); ++i)
    {
        const auto& existing = macroMappings.getReference(i);

        if (existing.tabIndex == lastTouchedParameter.tabIndex
            && existing.parameterIndex == lastTouchedParameter.parameterIndex)
        {
            return false;
        }
    }

    const int macroIndex = getNextFreeMacroIndex();

    if (macroIndex < 0)
        return false;

    SessionData::MacroMapping mapping;
    mapping.macroIndex = macroIndex;
    mapping.tabIndex = lastTouchedParameter.tabIndex;
    mapping.pluginName = lastTouchedParameter.pluginName;
    mapping.parameterIndex = lastTouchedParameter.parameterIndex;
    mapping.parameterName = lastTouchedParameter.parameterName;
    mapping.enabled = true;

    if (mapping.pluginName.isNotEmpty() && mapping.parameterName.isNotEmpty())
        mapping.label = mapping.pluginName + " " + mapping.parameterName;
    else if (mapping.parameterName.isNotEmpty())
        mapping.label = mapping.parameterName;
    else
        mapping.label = "Macro " + juce::String(macroIndex + 1);

    macroMappings.add(mapping);
    markDirty();
    return true;
}

bool PluginCore::replaceMacroMappingFromLastTouched(int macroIndex)
{
    if (! lastTouchedParameter.valid)
        return false;

    const int mappingIndex = findMacroMappingIndexByMacroSlot(macroIndex);

    if (mappingIndex < 0)
        return false;

    for (int i = 0; i < macroMappings.size(); ++i)
    {
        if (i == mappingIndex)
            continue;

        const auto& existing = macroMappings.getReference(i);

        if (existing.tabIndex == lastTouchedParameter.tabIndex
            && existing.parameterIndex == lastTouchedParameter.parameterIndex)
        {
            return false;
        }
    }

    auto mapping = macroMappings.getReference(mappingIndex);

    if (mapping.tabIndex == lastTouchedParameter.tabIndex
        && mapping.parameterIndex == lastTouchedParameter.parameterIndex)
    {
        return false;
    }

    storeMacroMappingsUndoState();

    mapping.tabIndex = lastTouchedParameter.tabIndex;
    mapping.pluginName = lastTouchedParameter.pluginName;
    mapping.parameterIndex = lastTouchedParameter.parameterIndex;
    mapping.parameterName = lastTouchedParameter.parameterName;
    mapping.enabled = true;

    if (mapping.pluginName.isNotEmpty() && mapping.parameterName.isNotEmpty())
        mapping.label = mapping.pluginName + " " + mapping.parameterName;
    else if (mapping.parameterName.isNotEmpty())
        mapping.label = mapping.parameterName;
    else
        mapping.label = "Macro " + juce::String(macroIndex + 1);

    macroMappings.set(mappingIndex, mapping);
    markDirty();
    return true;
}

bool PluginCore::clearMacroMapping(int macroIndex)
{
    const int mappingIndex = findMacroMappingIndexByMacroSlot(macroIndex);

    if (mappingIndex < 0)
        return false;

    storeMacroMappingsUndoState();
    macroMappings.remove(mappingIndex);
    markDirty();
    return true;
}

void PluginCore::storeMacroMappingsUndoState()
{
    macroMappingsUndoSnapshot = macroMappings;
    hasMacroMappingsUndoSnapshot = true;
}

bool PluginCore::hasMacroMappingsUndoState() const
{
    return hasMacroMappingsUndoSnapshot;
}

bool PluginCore::hasLoadedSeqwencer() const noexcept
{
    for (const auto* tab : hostedTabs)
    {
        if (tab != nullptr
            && tab->pluginInstance != nullptr
            && tab->isSeqwencer)
        {
            return true;
        }
    }

    return false;
}

juce::Array<PluginCore::HostedParameterChoice>
PluginCore::getHostedParameterChoices() const
{
    juce::Array<HostedParameterChoice> choices;

    for (int tabIndex = 0; tabIndex < hostedTabs.size(); ++tabIndex)
    {
        const auto* tab = hostedTabs[tabIndex];
        if (tab == nullptr || tab->pluginInstance == nullptr)
            continue;

        juce::PluginDescription description;
        tab->pluginInstance->fillInPluginDescription(description);
        const auto pluginName = getHostedPluginDisplayName(tabIndex).trim();

        // Seqwencer is the modulation source, not a destination. Omitting it
        // also prevents accidental self-modulation feedback.
        if (description.name.equalsIgnoreCase("Seqwencer")
            || pluginName.equalsIgnoreCase("Seqwencer"))
        {
            continue;
        }

        auto tabName = tab->tabName.trim();
        if (tabName.isEmpty())
            tabName = "Tab " + juce::String(tabIndex + 1);

        const auto& parameters = tab->pluginInstance->getParameters();
        for (int parameterIndex = 0;
             parameterIndex < parameters.size();
             ++parameterIndex)
        {
            auto* parameter = parameters[parameterIndex];
            if (parameter == nullptr || ! parameter->isAutomatable())
                continue;

            auto parameterName = parameter->getName(256).trim();
            if (parameterName.isEmpty())
            {
                parameterName = "Parameter "
                              + juce::String(parameterIndex + 1);
            }

            HostedParameterChoice choice;
            choice.tabIndex = tabIndex;
            choice.tabName = tabName;
            choice.pluginName = pluginName.isNotEmpty()
                ? pluginName : tabName;
            choice.parameterIndex = parameterIndex;
            choice.parameterName = parameterName;

            const auto mappingIndex = findMacroMappingIndexByTarget(
                tabIndex,
                parameterIndex);
            if (mappingIndex >= 0)
            {
                const auto& mapping =
                    macroMappings.getReference(mappingIndex);
                choice.macroIndex = mapping.macroIndex;
                choice.mappingEnabled = mapping.enabled;
                for (int lane = 0;
                     lane < seqwencer_bridge::sequencerLaneCount; ++lane)
                {
                    choice.targets[static_cast<std::size_t> (lane)] =
                        (mapping.seqwencerTargetMask & (1 << lane)) != 0;
                }
            }

            choices.add(std::move(choice));
        }
    }

    return choices;
}

bool PluginCore::mapHostedParameterToMacro(
    int macroIndex,
    int tabIndex,
    int parameterIndex,
    juce::String* errorMessage)
{
    const auto fail = [errorMessage](const juce::String& message)
    {
        if (errorMessage != nullptr)
            *errorMessage = message;
        return false;
    };

    if (macroIndex < 0 || macroIndex >= (int) macroCurrentValues.size())
        return fail("The requested PHI macro is invalid.");

    if (! juce::isPositiveAndBelow(tabIndex, hostedTabs.size()))
        return fail("The selected PHI tab is no longer available.");

    auto* tab = hostedTabs[tabIndex];
    if (tab == nullptr || tab->pluginInstance == nullptr)
        return fail("The selected plug-in is no longer loaded.");

    auto& parameters = tab->pluginInstance->getParameters();
    if (! juce::isPositiveAndBelow(parameterIndex, parameters.size())
        || parameters[parameterIndex] == nullptr)
    {
        return fail("The selected parameter is no longer available.");
    }

    auto* parameter = parameters[parameterIndex];
    if (! parameter->isAutomatable())
        return fail("The selected parameter cannot be automated.");

    const int duplicateMappingIndex =
        findMacroMappingIndexByTarget(tabIndex, parameterIndex);
    const int existingMacroMappingIndex =
        findMacroMappingIndexByMacroSlot(macroIndex);

    if (duplicateMappingIndex >= 0
        && duplicateMappingIndex != existingMacroMappingIndex)
    {
        const auto existingMacro =
            macroMappings.getReference(duplicateMappingIndex).macroIndex + 1;
        return fail("That parameter is already assigned to Macro "
                    + juce::String(existingMacro).paddedLeft('0', 3)
                    + ".");
    }

    const auto pluginName = getHostedPluginDisplayName(tabIndex).trim();
    auto parameterName = parameter->getName(256).trim();
    if (parameterName.isEmpty())
        parameterName = "Parameter " + juce::String(parameterIndex + 1);

    SessionData::MacroMapping mapping;
    if (existingMacroMappingIndex >= 0)
        mapping = macroMappings.getReference(existingMacroMappingIndex);

    if (existingMacroMappingIndex >= 0
        && mapping.tabIndex == tabIndex
        && mapping.parameterIndex == parameterIndex
        && mapping.enabled)
    {
        if (errorMessage != nullptr)
            errorMessage->clear();
        return true;
    }

    storeMacroMappingsUndoState();
    mapping.macroIndex = macroIndex;
    mapping.tabIndex = tabIndex;
    mapping.pluginName = pluginName;
    mapping.parameterIndex = parameterIndex;
    mapping.parameterName = parameterName;
    mapping.enabled = true;
    mapping.label = pluginName.isNotEmpty()
        ? pluginName + " " + parameterName
        : parameterName;

    if (existingMacroMappingIndex >= 0)
        macroMappings.set(existingMacroMappingIndex, mapping);
    else
        macroMappings.add(mapping);

    macroCurrentValues[(size_t) macroIndex] = parameter->getValue();
    markDirty();

    if (errorMessage != nullptr)
        errorMessage->clear();
    return true;
}

bool PluginCore::setHostedParameterMacroEnabled(
    int tabIndex,
    int parameterIndex,
    bool enabled,
    juce::String* errorMessage)
{
    auto mappingIndex = findMacroMappingIndexByTarget(
        tabIndex,
        parameterIndex);

    if (mappingIndex < 0)
    {
        if (! enabled)
        {
            if (errorMessage != nullptr)
                errorMessage->clear();
            return true;
        }

        const auto freeMacroIndex = getNextFreeMacroIndex();
        if (freeMacroIndex < 0)
        {
            if (errorMessage != nullptr)
                *errorMessage = "All 128 PHI macros are already assigned.";
            return false;
        }

        return mapHostedParameterToMacro(
            freeMacroIndex,
            tabIndex,
            parameterIndex,
            errorMessage);
    }

    auto mapping = macroMappings.getReference(mappingIndex);
    if (mapping.enabled == enabled)
    {
        if (errorMessage != nullptr)
            errorMessage->clear();
        return true;
    }

    storeMacroMappingsUndoState();
    mapping.enabled = enabled;
    macroMappings.set(mappingIndex, mapping);
    markDirty();

    if (errorMessage != nullptr)
        errorMessage->clear();
    return true;
}

bool PluginCore::setSeqwencerTargetAssignment(
    int tabIndex,
    int parameterIndex,
    int lane,
    bool assigned,
    int serialPairMask,
    juce::String* errorMessage)
{
    const auto fail = [errorMessage](const juce::String& message)
    {
        if (errorMessage != nullptr)
            *errorMessage = message;
        return false;
    };

    if (lane < 0 || lane >= seqwencer_bridge::sequencerLaneCount)
        return fail("The requested Seqwencer lane is invalid.");

    auto mappingIndex = findMacroMappingIndexByTarget(
        tabIndex,
        parameterIndex);
    auto createdMapping = false;

    if (mappingIndex < 0)
    {
        if (! assigned)
        {
            if (errorMessage != nullptr)
                errorMessage->clear();
            return true;
        }

        const auto macroIndex = getNextFreeMacroIndex();
        if (macroIndex < 0)
            return fail("All 128 PHI macros are already assigned.");

        if (! mapHostedParameterToMacro(
                macroIndex,
                tabIndex,
                parameterIndex,
                errorMessage))
        {
            return false;
        }

        mappingIndex = findMacroMappingIndexByTarget(
            tabIndex,
            parameterIndex);
        if (mappingIndex < 0)
            return fail("PHI could not create the macro mapping.");
        createdMapping = true;
    }

    auto mapping = macroMappings.getReference(mappingIndex);
    const auto newMask = seqwencer_bridge::updateTargetMask(
        mapping.seqwencerTargetMask,
        lane,
        assigned,
        (serialPairMask & (1 << (lane / 2))) != 0);

    if (newMask != mapping.seqwencerTargetMask || (assigned && ! mapping.enabled))
    {
        if (! createdMapping)
            storeMacroMappingsUndoState();
        mapping.seqwencerTargetMask = juce::jlimit(
            0, seqwencer_bridge::allTargetMasks, newMask);
        if (assigned)
            mapping.enabled = true;
        macroMappings.set(mappingIndex, mapping);
        markDirty();
    }

    if (errorMessage != nullptr)
        errorMessage->clear();
    return true;
}

bool PluginCore::deleteSeqwencerTargetMacro(
    int tabIndex,
    int parameterIndex,
    juce::String* errorMessage)
{
    const auto mappingIndex = findMacroMappingIndexByTarget(
        tabIndex,
        parameterIndex);
    if (mappingIndex < 0)
    {
        if (errorMessage != nullptr)
            *errorMessage = "That parameter no longer has a PHI macro mapping.";
        return false;
    }

    const auto macroIndex = macroMappings.getReference(mappingIndex).macroIndex;
    if (! clearMacroMapping(macroIndex))
    {
        if (errorMessage != nullptr)
            *errorMessage = "PHI could not delete that macro mapping.";
        return false;
    }

    if (errorMessage != nullptr)
        errorMessage->clear();
    return true;
}

bool PluginCore::undoLastMacroMappingsEdit()
{
    if (! hasMacroMappingsUndoSnapshot)
        return false;

    macroMappings = macroMappingsUndoSnapshot;
    hasMacroMappingsUndoSnapshot = false;
    markDirty();
    return true;
}

void PluginCore::clearAllMacroMappings()
{
    if (macroMappings.isEmpty())
        return;

    storeMacroMappingsUndoState();
    macroMappings.clear();
    markDirty();
}

bool PluginCore::moveMacroMappingUp(int macroIndex)
{
    if (macroIndex <= 0)
        return false;

    const int currentIndex = findMacroMappingIndexByMacroSlot(macroIndex);
    const int previousIndex = findMacroMappingIndexByMacroSlot(macroIndex - 1);

    if (currentIndex < 0 || previousIndex < 0)
        return false;

    auto current = macroMappings.getReference(currentIndex);
    auto previous = macroMappings.getReference(previousIndex);

    const int currentMacroSlot = current.macroIndex;
    const int previousMacroSlot = previous.macroIndex;

    current.macroIndex = previousMacroSlot;
    previous.macroIndex = currentMacroSlot;

    macroMappings.set(currentIndex, previous);
    macroMappings.set(previousIndex, current);

    markDirty();
    return true;
}

bool PluginCore::moveMacroMappingDown(int macroIndex)
{
    constexpr int maxMacroCount = 128;

    if (macroIndex < 0 || macroIndex >= maxMacroCount - 1)
        return false;

    const int currentIndex = findMacroMappingIndexByMacroSlot(macroIndex);
    const int nextIndex = findMacroMappingIndexByMacroSlot(macroIndex + 1);

    if (currentIndex < 0 || nextIndex < 0)
        return false;

    auto current = macroMappings.getReference(currentIndex);
    auto next = macroMappings.getReference(nextIndex);

    const int currentMacroSlot = current.macroIndex;
    const int nextMacroSlot = next.macroIndex;

    current.macroIndex = nextMacroSlot;
    next.macroIndex = currentMacroSlot;

    macroMappings.set(currentIndex, next);
    macroMappings.set(nextIndex, current);

    markDirty();
    return true;
}

bool PluginCore::moveMacroMapping(
    int fromMacroIndex,
    int toMacroIndex)
{
    if (fromMacroIndex == toMacroIndex)
        return false;

    auto orderedMappings = macroMappings;

    if (orderedMappings.size() > 1)
    {
        std::sort(orderedMappings.begin(),
                  orderedMappings.end(),
                  [](const SessionData::MacroMapping& first,
                     const SessionData::MacroMapping& second)
                  {
                      return first.macroIndex < second.macroIndex;
                  });
    }

    juce::Array<int> macroSlots;
    int sourceIndex = -1;
    int destinationIndex = -1;

    for (int index = 0;
         index < orderedMappings.size();
         ++index)
    {
        const int macroIndex =
            orderedMappings.getReference(index).macroIndex;

        macroSlots.add(macroIndex);

        if (macroIndex == fromMacroIndex)
            sourceIndex = index;

        if (macroIndex == toMacroIndex)
            destinationIndex = index;
    }

    if (sourceIndex < 0 || destinationIndex < 0)
        return false;

    storeMacroMappingsUndoState();

    const auto movedMapping =
        orderedMappings.getReference(sourceIndex);

    orderedMappings.remove(sourceIndex);
    orderedMappings.insert(destinationIndex, movedMapping);

    for (int index = 0;
         index < orderedMappings.size();
         ++index)
    {
        orderedMappings.getReference(index).macroIndex =
            macroSlots.getReference(index);
    }

    macroMappings = orderedMappings;
    markDirty();
    return true;
}

float PluginCore::getMacroCurrentValue(int macroIndex) const
{
    if (macroIndex < 0
        || macroIndex >= (int) macroCurrentValues.size())
    {
        return 0.0f;
    }

    return macroCurrentValues[(size_t) macroIndex];
}

void PluginCore::setPointerAutomationCallback(
    PointerAutomationCallback callback)
{
    pointerAutomationCallback = callback;
}

void PluginCore::armPointerAutomationCapture(
    int milliseconds)
{
    pointerAutomationCaptureExpiryMs.store(
        juce::Time::getMillisecondCounter()
            + (juce::uint32) juce::jmax(1, milliseconds),
        std::memory_order_release);
}

void PluginCore::setMacroCurrentValueFromPointerAutomation(
    int macroIndex,
    float normalizedValue)
{
    if (macroIndex < 0
        || macroIndex >= (int) macroCurrentValues.size())
    {
        return;
    }

    macroCurrentValues[(size_t) macroIndex] =
        juce::jlimit(0.0f, 1.0f, normalizedValue);
}

void PluginCore::setMacroValueFromHost(
    int macroIndex,
    float normalizedValue)
{
    if (macroIndex < 0
        || macroIndex >= (int) macroCurrentValues.size())
    {
        return;
    }

    normalizedValue =
        juce::jlimit(0.0f, 1.0f, normalizedValue);

    macroCurrentValues[(size_t) macroIndex] =
        normalizedValue;

    const int mappingIndex =
        findMacroMappingIndexByMacroSlot(macroIndex);

    if (mappingIndex < 0)
        return;

    const auto& mapping =
        macroMappings.getReference(mappingIndex);

    if (! mapping.enabled)
        return;

    if (! juce::isPositiveAndBelow(
            mapping.tabIndex,
            hostedTabs.size()))
    {
        return;
    }

    auto* tab = hostedTabs[mapping.tabIndex];

    if (tab == nullptr
        || tab->pluginInstance == nullptr)
    {
        return;
    }

    auto& parameters =
        tab->pluginInstance->getParameters();

    if (! juce::isPositiveAndBelow(
            mapping.parameterIndex,
            parameters.size()))
    {
        return;
    }

    if (auto* parameter =
            parameters[mapping.parameterIndex])
    {
        const bool previousApplyingState =
            applyingMacroValueFromHost.exchange(
                true,
                std::memory_order_acq_rel);

        parameter->setValueNotifyingHost(
            normalizedValue);

        applyingMacroValueFromHost.store(
            previousApplyingState,
            std::memory_order_release);
    }
}

void PluginCore::setMacroValueFromSeqwencerBridge(
    int macroIndex,
    float normalizedValue)
{
    const bool previousApplyingState =
        applyingSeqwencerBridgeValue.exchange(
            true,
            std::memory_order_acq_rel);

    setMacroValueFromHost(
        macroIndex,
        normalizedValue);

    applyingSeqwencerBridgeValue.store(
        previousApplyingState,
        std::memory_order_release);
}

void PluginCore::applySeqwencerLaneValue(
    int sourceLane,
    bool bipolar,
    bool active,
    float normalizedValue)
{
    normalizedValue = juce::jlimit(0.0f, 1.0f, normalizedValue);

    if (sourceLane == seqwencer_bridge::serialLane)
    {
        if (! active)
            return;

        for (const auto& mapping : macroMappings)
        {
            if (mapping.enabled
                && (mapping.seqwencerTargetMask
                    & seqwencer_bridge::targetMaskA) != 0)
            {
                setMacroValueFromSeqwencerBridge(
                    mapping.macroIndex,
                    normalizedValue);
            }
        }
        return;
    }

    if (sourceLane < seqwencer_bridge::sequencerALane
        || sourceLane > seqwencer_bridge::sequencerHLane)
        return;

    auto& laneState = seqwencerLaneStates[static_cast<std::size_t>(sourceLane)];
    laneState.normalizedValue = normalizedValue;
    laneState.bipolar = bipolar;
    laneState.active = active;
    laneState.received = true;

    const auto serialPairMask = seqwencerSerialPairMask.load(
        std::memory_order_acquire);

    for (const auto& mapping : macroMappings)
    {
        if (! mapping.enabled)
            continue;

        auto hasRoutedValue = false;
        auto routedValue = 0.0f;
        auto routedBipolar = false;
        const auto considerLane = [&] (int lane)
        {
            const auto& state = seqwencerLaneStates[
                static_cast<std::size_t>(lane)];
            if (! state.received || ! state.active)
                return;
            if (! hasRoutedValue
                || seqwencer_bridge::distanceFromZero(
                       state.normalizedValue, state.bipolar)
                   > seqwencer_bridge::distanceFromZero(
                       routedValue, routedBipolar))
            {
                routedValue = state.normalizedValue;
                routedBipolar = state.bipolar;
                hasRoutedValue = true;
            }
        };

        for (int pair = 0;
             pair < seqwencer_bridge::sequencerPairCount; ++pair)
        {
            const auto firstLane = pair * 2;
            if ((serialPairMask & (1 << pair)) != 0)
            {
                if ((mapping.seqwencerTargetMask & (1 << firstLane)) != 0)
                    considerLane(firstLane);
            }
            else
            {
                for (int localLane = 0; localLane < 2; ++localLane)
                {
                    const auto lane = firstLane + localLane;
                    if ((mapping.seqwencerTargetMask & (1 << lane)) != 0)
                        considerLane(lane);
                }
            }
        }

        if (! hasRoutedValue)
            continue;

        setMacroValueFromSeqwencerBridge(
            mapping.macroIndex,
            routedValue);
    }
}

void PluginCore::audioProcessorParameterChanged(
    juce::AudioProcessor* processor,
    int parameterIndex,
    float newValue)
{
    const bool isSeqwencerBridgeChange =
        applyingSeqwencerBridgeValue.load(
            std::memory_order_acquire);

    if (! isSeqwencerBridgeChange)
    {
        captureLastTouchedParameter(
            processor,
            parameterIndex,
            newValue);
    }

    const int tabIndex =
        findHostedTabIndexForProcessor(processor);

    if (! juce::isPositiveAndBelow(
            tabIndex,
            hostedTabs.size()))
    {
        return;
    }

    auto* tab =
        hostedTabs[tabIndex];

    if (tab == nullptr)
        return;

    tab->diagnosticParameterCallbacks.fetch_add(
        1,
        std::memory_order_relaxed);

    if (isSeqwencerBridgeChange)
        return;

    const auto captureExpiry =
        pointerAutomationCaptureExpiryMs.load(
            std::memory_order_acquire);

    const auto currentTime =
        juce::Time::getMillisecondCounter();

    const bool pointerCaptureActive =
        captureExpiry != 0
        && currentTime <= captureExpiry;

    if (pointerCaptureActive
        && ! applyingMacroValueFromHost.load(
            std::memory_order_acquire)
        && pointerAutomationCallback)
    {
        const int mappingIndex =
            findMacroMappingIndexByTarget(
                tabIndex,
                parameterIndex);

        if (juce::isPositiveAndBelow(
                mappingIndex,
                macroMappings.size()))
        {
            const auto& mapping =
                macroMappings.getReference(mappingIndex);

            if (mapping.enabled
                && mapping.macroIndex >= 0
                && mapping.macroIndex < 128)
            {
                pointerAutomationCallback(
                    mapping.macroIndex,
                    juce::jlimit(
                        0.0f,
                        1.0f,
                        newValue));
            }
        }
    }

    if (isDirtyMarkingSuppressed())
        return;

    markDirty();
}

void PluginCore::audioProcessorChanged(
    juce::AudioProcessor* processor,
    const juce::AudioProcessorListener::ChangeDetails& details)
{
    juce::ignoreUnused(details);

    const bool isSeqwencerBridgeChange =
        applyingSeqwencerBridgeValue.load(
            std::memory_order_acquire);

    const int tabIndex =
        findHostedTabIndexForProcessor(
            processor);

    if (juce::isPositiveAndBelow(
            tabIndex,
            hostedTabs.size()))
    {
        if (auto* tab = hostedTabs[tabIndex])
        {
            tab->diagnosticProcessorChangedCallbacks.fetch_add(
                1,
                std::memory_order_relaxed);
        }
    }

    if (isSeqwencerBridgeChange)
        return;

    auto* selectedTab =
        getSelectedHostedTab();

    if (selectedTab == nullptr
        || processor
            != selectedTab->pluginInstance.get())
    {
        return;
    }

    if (isDirtyMarkingSuppressed())
        return;

    markDirty();
}

void PluginCore::requestMidiReleaseReset()
{
    pendingMidiReleaseReset.store(
        true,
        std::memory_order_release);
}

bool PluginCore::consumeMidiOutputResetRequested()
{
    return midiOutputResetReady.exchange(
        false,
        std::memory_order_acq_rel);
}

void PluginCore::sendMidiPanic()
{
    pendingMidiPanic.store(
        true,
        std::memory_order_release);

    setStatusText(
        "MIDI Panic queued");
}
