// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 hasaryo
//
// This file is part of Dynamic Helmet Hair and is licensed under the
// GNU General Public License v3.0 or later with the CommonLibSSE-NG
// Modding Exception. See LICENSE.txt and EXCEPTIONS.md for details.

#include "Settings.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <fstream>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace DynamicHelmetHair::Settings
{
	namespace
	{
		constexpr bool         kDefaultEnabled = true;
		constexpr bool         kDefaultEnableNPCs = true;
		constexpr bool         kDefaultFollowersOnly = false;
		constexpr float        kDefaultMaxNPCDistance = 2048.0f;
		constexpr float        kMinMaxNPCDistance = 256.0f;
		constexpr float        kMaxMaxNPCDistance = 16384.0f;
		constexpr float        kDefaultPushMargin = 0.45f;
		constexpr float        kMinPushMargin = 0.0f;
		constexpr float        kMaxPushMargin = 5.0f;
		constexpr float        kDefaultSmpPushMargin = 1.15f;
		constexpr float        kMinSmpPushMargin = 0.0f;
		constexpr float        kMaxSmpPushMargin = 5.0f;
		constexpr bool         kDefaultLockCoveredSmpHair = true;
		constexpr float        kDefaultSmpLockBlendDistance = 3.0f;
		constexpr float        kMinSmpLockBlendDistance = 0.0f;
		constexpr float        kMaxSmpLockBlendDistance = 20.0f;
		constexpr bool         kDefaultCullCoveredSmpHair = false;
		constexpr float        kDefaultCoveredHairCullDepth = 1.0f;
		constexpr float        kMinCoveredHairCullDepth = 0.0f;
		constexpr float        kMaxCoveredHairCullDepth = 10.0f;
		constexpr bool         kDefaultCloseEarOpenings = true;
		constexpr bool         kDefaultHideHairOutsideHelmet = true;
		constexpr float        kDefaultRimFeatherHeight = 1.8f;
		constexpr float        kMinRimFeatherHeight = 0.0f;
		constexpr float        kMaxRimFeatherHeight = 10.0f;
		constexpr float        kDefaultRimSlopeFactor = 1.8f;
		constexpr float        kMinRimSlopeFactor = 0.0f;
		constexpr float        kMaxRimSlopeFactor = 5.0f;
		constexpr std::int32_t kDefaultHoodHairMode = 1;
		constexpr std::int32_t kMinHoodHairMode = 0;
		constexpr std::int32_t kMaxHoodHairMode = 2;
		constexpr float        kDefaultHoodDrapeThresholdZ = -12.0f;
		constexpr float        kMinHoodDrapeThresholdZ = -40.0f;
		constexpr float        kMaxHoodDrapeThresholdZ = 0.0f;
		constexpr float        kDefaultHoodCutBottomOffsetZ = -8.0f;
		constexpr float        kMinHoodCutBottomOffsetZ = -30.0f;
		constexpr float        kMaxHoodCutBottomOffsetZ = 10.0f;
		constexpr float        kDefaultHoodCutBackOffsetY = -1.5f;
		constexpr float        kDefaultHoodCutBackOffsetZ = -1.5f;
		constexpr float        kMinHoodCutBackOffset = -20.0f;
		constexpr float        kMaxHoodCutBackOffset = 20.0f;
		constexpr float        kDefaultHoodCutFarBackOffsetY = -6.0f;
		constexpr float        kMinHoodCutFarBackOffsetY = -20.0f;
		constexpr float        kMaxHoodCutFarBackOffsetY = 0.0f;
		constexpr std::int32_t kDefaultCircletMode = 0;
		constexpr std::int32_t kMinCircletMode = 0;
		constexpr std::int32_t kMaxCircletMode = 2;
		constexpr float        kDefaultCircletFeatherHeight = 3.0f;
		constexpr float        kMinCircletFeatherHeight = 0.0f;
		constexpr float        kMaxCircletFeatherHeight = 10.0f;
		constexpr bool         kDefaultDebugLogging = false;
		constexpr bool         kDefaultFixFSMPHairPhysics = true;
		constexpr bool         kDefaultEnableSMFMenu = true;
		constexpr const char*  kIniPath = "Data/SKSE/Plugins/DynamicHelmetHair.ini";
		constexpr const char*  kMcmIniPath = "Data/MCM/Settings/DynamicHelmetHair.ini";
		constexpr const char*  kFsmpJsonPath = "Data/SKSE/Plugins/hdtSkinnedMeshConfigs/configs.json";
		constexpr const char*  kFsmpUserJsonPath = "Data/SKSE/Plugins/hdtSkinnedMeshConfigs/userconfigs.json";
		constexpr const char*  kFsmpXmlPath = "Data/SKSE/Plugins/hdtSkinnedMeshConfigs/configs.xml";

		std::atomic<bool>         g_enabled{ kDefaultEnabled };
		std::atomic<bool>         g_enableNPCs{ kDefaultEnableNPCs };
		std::atomic<bool>         g_followersOnly{ kDefaultFollowersOnly };
		std::atomic<float>        g_maxNPCDistance{ kDefaultMaxNPCDistance };
		std::atomic<float>        g_pushMargin{ kDefaultPushMargin };
		std::atomic<float>        g_smpPushMargin{ kDefaultSmpPushMargin };
		std::atomic<bool>         g_lockCoveredSmpHair{ kDefaultLockCoveredSmpHair };
		std::atomic<float>        g_smpLockBlendDistance{ kDefaultSmpLockBlendDistance };
		std::atomic<bool>         g_cullCoveredSmpHair{ kDefaultCullCoveredSmpHair };
		std::atomic<float>        g_coveredHairCullDepth{ kDefaultCoveredHairCullDepth };
		std::atomic<bool>         g_closeEarOpenings{ kDefaultCloseEarOpenings };
		std::atomic<bool>         g_hideHairOutsideHelmet{ kDefaultHideHairOutsideHelmet };
		std::atomic<float>        g_rimFeatherHeight{ kDefaultRimFeatherHeight };
		std::atomic<float>        g_rimSlopeFactor{ kDefaultRimSlopeFactor };
		std::atomic<std::int32_t> g_hoodHairMode{ kDefaultHoodHairMode };
		std::atomic<float>        g_hoodDrapeThresholdZ{ kDefaultHoodDrapeThresholdZ };
		std::atomic<float>        g_hoodCutBottomOffsetZ{ kDefaultHoodCutBottomOffsetZ };
		std::atomic<float>        g_hoodCutBackOffsetY{ kDefaultHoodCutBackOffsetY };
		std::atomic<float>        g_hoodCutBackOffsetZ{ kDefaultHoodCutBackOffsetZ };
		std::atomic<float>        g_hoodCutFarBackOffsetY{ kDefaultHoodCutFarBackOffsetY };
		std::atomic<std::int32_t> g_circletMode{ kDefaultCircletMode };
		std::atomic<float>        g_circletFeatherHeight{ kDefaultCircletFeatherHeight };
		std::atomic<bool>         g_debugLogging{ kDefaultDebugLogging };
		std::atomic<bool>         g_fixFSMPHairPhysics{ kDefaultFixFSMPHairPhysics };
		std::atomic<bool>         g_enableSMFMenu{ kDefaultEnableSMFMenu };

		std::mutex               g_listMutex;
		std::vector<std::string> g_forceHideTokens;
		std::vector<std::string> g_forceShowTokens;
		std::vector<std::string> g_wigKeywordTokens;

		std::string JoinCommaList(const std::vector<std::string>& a_tokens)
		{
			std::string out;
			for (std::size_t i = 0; i < a_tokens.size(); ++i) {
				if (i > 0) {
					out += ", ";
				}
				out += a_tokens[i];
			}
			return out;
		}

		std::string_view Trim(std::string_view a_sv) noexcept
		{
			constexpr std::string_view kWhitespace = " \t\r\n";
			const auto                 first = a_sv.find_first_not_of(kWhitespace);
			if (first == std::string_view::npos) {
				return {};
			}
			const auto last = a_sv.find_last_not_of(kWhitespace);
			return a_sv.substr(first, last - first + 1);
		}

		std::string ToLowerAscii(std::string_view a_sv)
		{
			std::string out(a_sv);
			for (char& ch : out) {
				ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
			}
			return out;
		}

		bool EqualsIgnoreCase(std::string_view a_lhs, std::string_view a_rhs) noexcept
		{
			if (a_lhs.size() != a_rhs.size()) {
				return false;
			}
			for (std::size_t i = 0; i < a_lhs.size(); ++i) {
				if (std::tolower(static_cast<unsigned char>(a_lhs[i])) !=
				    std::tolower(static_cast<unsigned char>(a_rhs[i]))) {
					return false;
				}
			}
			return true;
		}

		std::string_view StripComment(std::string_view a_line) noexcept
		{
			const auto semiPos = a_line.find(';');
			const auto hashPos = a_line.find('#');
			const auto cutPos = (std::min)(semiPos, hashPos);
			return (cutPos == std::string_view::npos) ? a_line : a_line.substr(0, cutPos);
		}

		bool TryParseBool(std::string_view a_val, bool& a_out) noexcept
		{
			if (EqualsIgnoreCase(a_val, "true") || a_val == "1" ||
			    EqualsIgnoreCase(a_val, "yes") || EqualsIgnoreCase(a_val, "on")) {
				a_out = true;
				return true;
			}
			if (EqualsIgnoreCase(a_val, "false") || a_val == "0" ||
			    EqualsIgnoreCase(a_val, "no") || EqualsIgnoreCase(a_val, "off")) {
				a_out = false;
				return true;
			}
			return false;
		}

		void ParseClampedFloatSetting(
			std::string_view a_val,
			const char*      a_keyName,
			std::size_t      a_lineNum,
			float            a_minVal,
			float            a_maxVal,
			float&           a_inOutTarget)
		{
			try {
				std::size_t idx = 0;
				const float parsed = std::stof(std::string(a_val), &idx);
				if (idx == a_val.size() && std::isfinite(parsed)) {
					if (parsed < a_minVal || parsed > a_maxVal) {
						const float clamped = std::clamp(parsed, a_minVal, a_maxVal);
						logs::warn(
							"INI line {}: {}={} out of range [{:.2f}, {:.2f}]; clamped to {:.2f}",
							a_lineNum,
							a_keyName,
							parsed,
							a_minVal,
							a_maxVal,
							clamped);
						a_inOutTarget = clamped;
					} else {
						a_inOutTarget = parsed;
					}
				} else {
					logs::warn("INI line {}: invalid {} value '{}'; keeping {:.2f}", a_lineNum, a_keyName, a_val, a_inOutTarget);
				}
			} catch (...) {
				logs::warn("INI line {}: failed to parse {} '{}'; keeping {:.2f}", a_lineNum, a_keyName, a_val, a_inOutTarget);
			}
		}

		void ParseClampedIntSetting(
			std::string_view a_val,
			const char*      a_keyName,
			std::size_t      a_lineNum,
			std::int32_t     a_minVal,
			std::int32_t     a_maxVal,
			std::int32_t&    a_inOutTarget)
		{
			try {
				std::size_t        idx = 0;
				const std::int32_t parsed = std::stoi(std::string(a_val), &idx);
				if (idx == a_val.size()) {
					if (parsed < a_minVal || parsed > a_maxVal) {
						const std::int32_t clamped = std::clamp(parsed, a_minVal, a_maxVal);
						logs::warn(
							"INI line {}: {}={} out of range [{}, {}]; clamped to {}",
							a_lineNum,
							a_keyName,
							parsed,
							a_minVal,
							a_maxVal,
							clamped);
						a_inOutTarget = clamped;
					} else {
						a_inOutTarget = parsed;
					}
				} else {
					logs::warn("INI line {}: invalid {} value '{}'; keeping {}", a_lineNum, a_keyName, a_val, a_inOutTarget);
				}
			} catch (...) {
				logs::warn("INI line {}: failed to parse {} '{}'; keeping {}", a_lineNum, a_keyName, a_val, a_inOutTarget);
			}
		}

		std::vector<std::string> ParseCommaList(std::string_view a_val)
		{
			std::vector<std::string> tokens;
			std::size_t              start = 0;
			while (start <= a_val.size()) {
				const auto comma = a_val.find(',', start);
				const auto part = (comma == std::string_view::npos)
				                      ? a_val.substr(start)
				                      : a_val.substr(start, comma - start);
				const auto trimmed = Trim(part);
				if (!trimmed.empty()) {
					tokens.push_back(ToLowerAscii(trimmed));
				}
				if (comma == std::string_view::npos) {
					break;
				}
				start = comma + 1;
			}
			return tokens;
		}

		bool ContainsToken(std::string_view a_haystack, const std::vector<std::string>& a_lowerTokens)
		{
			if (a_haystack.empty() || a_lowerTokens.empty()) {
				return false;
			}
			const std::string lowerHaystack = ToLowerAscii(a_haystack);
			for (const auto& token : a_lowerTokens) {
				if (!token.empty() && lowerHaystack.find(token) != std::string::npos) {
					return true;
				}
			}
			return false;
		}
	}

	void Load()
	{
		bool                     enabled = kDefaultEnabled;
		bool                     enableNPCs = kDefaultEnableNPCs;
		bool                     followersOnly = kDefaultFollowersOnly;
		float                    maxNPCDistance = kDefaultMaxNPCDistance;
		float                    pushMargin = kDefaultPushMargin;
		float                    smpPushMargin = kDefaultSmpPushMargin;
		bool                     lockCoveredSmpHair = kDefaultLockCoveredSmpHair;
		float                    smpLockBlendDistance = kDefaultSmpLockBlendDistance;
		bool                     cullCoveredSmpHair = kDefaultCullCoveredSmpHair;
		float                    coveredHairCullDepth = kDefaultCoveredHairCullDepth;
		bool                     closeEarOpenings = kDefaultCloseEarOpenings;
		bool                     hideHairOutsideHelmet = kDefaultHideHairOutsideHelmet;
		float                    rimFeatherHeight = kDefaultRimFeatherHeight;
		float                    rimSlopeFactor = kDefaultRimSlopeFactor;
		std::int32_t             hoodHairMode = kDefaultHoodHairMode;
		float                    hoodDrapeThresholdZ = kDefaultHoodDrapeThresholdZ;
		float                    hoodCutBottomOffsetZ = kDefaultHoodCutBottomOffsetZ;
		float                    hoodCutBackOffsetY = kDefaultHoodCutBackOffsetY;
		float                    hoodCutBackOffsetZ = kDefaultHoodCutBackOffsetZ;
		float                    hoodCutFarBackOffsetY = kDefaultHoodCutFarBackOffsetY;
		std::int32_t             circletMode = kDefaultCircletMode;
		float                    circletFeatherHeight = kDefaultCircletFeatherHeight;
		std::vector<std::string> forceHideTokens;
		std::vector<std::string> forceShowTokens;
		std::vector<std::string> wigKeywordTokens;
		bool                     debugLogging = kDefaultDebugLogging;
		bool                     fixFSMPHairPhysics = kDefaultFixFSMPHairPhysics;
		bool                     enableSMFMenu = kDefaultEnableSMFMenu;

		std::ifstream file(kIniPath);
		if (!file.is_open()) {
			g_enabled.store(enabled, std::memory_order_release);
			g_enableNPCs.store(enableNPCs, std::memory_order_release);
			g_followersOnly.store(followersOnly, std::memory_order_release);
			g_maxNPCDistance.store(maxNPCDistance, std::memory_order_release);
			g_pushMargin.store(pushMargin, std::memory_order_release);
			g_smpPushMargin.store(smpPushMargin, std::memory_order_release);
			g_lockCoveredSmpHair.store(lockCoveredSmpHair, std::memory_order_release);
			g_smpLockBlendDistance.store(smpLockBlendDistance, std::memory_order_release);
			g_cullCoveredSmpHair.store(cullCoveredSmpHair, std::memory_order_release);
			g_coveredHairCullDepth.store(coveredHairCullDepth, std::memory_order_release);
			g_closeEarOpenings.store(closeEarOpenings, std::memory_order_release);
			g_hideHairOutsideHelmet.store(hideHairOutsideHelmet, std::memory_order_release);
			g_rimFeatherHeight.store(rimFeatherHeight, std::memory_order_release);
			g_rimSlopeFactor.store(rimSlopeFactor, std::memory_order_release);
			g_hoodHairMode.store(hoodHairMode, std::memory_order_release);
			g_hoodDrapeThresholdZ.store(hoodDrapeThresholdZ, std::memory_order_release);
			g_hoodCutBottomOffsetZ.store(hoodCutBottomOffsetZ, std::memory_order_release);
			g_hoodCutBackOffsetY.store(hoodCutBackOffsetY, std::memory_order_release);
			g_hoodCutBackOffsetZ.store(hoodCutBackOffsetZ, std::memory_order_release);
			g_hoodCutFarBackOffsetY.store(hoodCutFarBackOffsetY, std::memory_order_release);
			g_circletMode.store(circletMode, std::memory_order_release);
			g_circletFeatherHeight.store(circletFeatherHeight, std::memory_order_release);
			g_debugLogging.store(debugLogging, std::memory_order_release);
			g_fixFSMPHairPhysics.store(fixFSMPHairPhysics, std::memory_order_release);
			g_enableSMFMenu.store(enableSMFMenu, std::memory_order_release);
			{
				std::scoped_lock lock(g_listMutex);
				g_forceHideTokens.clear();
				g_forceShowTokens.clear();
				g_wigKeywordTokens.clear();
			}
			logs::info(
				"INI not found at '{}'; using defaults (bEnabled={}, bEnableNPCs={}, bFollowersOnly={}, fMaxNPCDistance={:.0f}, fPushMargin={:.2f}, fSmpPushMargin={:.2f}, bLockCoveredSmpHair={}, fSmpLockBlendDistance={:.2f}, bCullCoveredSmpHair={}, fCoveredHairCullDepth={:.2f}, bCloseEarOpenings={}, bHideHairOutsideHelmet={}, fRimFeatherHeight={:.2f}, fRimSlopeFactor={:.2f}, iHoodHairMode={}, fHoodDrapeThresholdZ={:.1f}, fHoodCutBottomOffsetZ={:.1f}, fHoodCutBackOffset=({:.1f},{:.1f}), fHoodCutFarBackOffsetY={:.1f}, iCircletMode={}, fCircletFeatherHeight={:.2f}, bFixFSMPHairPhysics={}, bDebugLogging={})",
				kIniPath,
				enabled,
				enableNPCs,
				followersOnly,
				maxNPCDistance,
				pushMargin,
				smpPushMargin,
				lockCoveredSmpHair,
				smpLockBlendDistance,
				cullCoveredSmpHair,
				coveredHairCullDepth,
				closeEarOpenings,
				hideHairOutsideHelmet,
				rimFeatherHeight,
				rimSlopeFactor,
				hoodHairMode,
				hoodDrapeThresholdZ,
				hoodCutBottomOffsetZ,
				hoodCutBackOffsetY,
				hoodCutBackOffsetZ,
				hoodCutFarBackOffsetY,
				circletMode,
				circletFeatherHeight,
				fixFSMPHairPhysics,
				debugLogging);
			ReloadFromMCM();
			return;
		}

		std::string currentSection;
		std::string rawLine;
		std::size_t lineNum = 0;

		while (std::getline(file, rawLine)) {
			++lineNum;
			std::string_view line(rawLine);

			// Strip UTF-8 BOM on first line if present
			if (lineNum == 1 && line.size() >= 3 &&
			    static_cast<unsigned char>(line[0]) == 0xEF &&
			    static_cast<unsigned char>(line[1]) == 0xBB &&
			    static_cast<unsigned char>(line[2]) == 0xBF) {
				line.remove_prefix(3);
			}

			line = Trim(StripComment(line));
			if (line.empty()) {
				continue;
			}

			if (line.front() == '[' && line.back() == ']') {
				currentSection = ToLowerAscii(Trim(line.substr(1, line.size() - 2)));
				continue;
			}

			if (currentSection != "general") {
				continue;
			}

			const auto eqPos = line.find('=');
			if (eqPos == std::string_view::npos) {
				continue;
			}

			const auto key = ToLowerAscii(Trim(line.substr(0, eqPos)));
			const auto val = Trim(line.substr(eqPos + 1));

			if (key == "benabled") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					enabled = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bEnabled value '{}'; keeping {}", lineNum, val, enabled);
				}
			} else if (key == "benablenpcs") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					enableNPCs = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bEnableNPCs value '{}'; keeping {}", lineNum, val, enableNPCs);
				}
			} else if (key == "bfollowersonly") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					followersOnly = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bFollowersOnly value '{}'; keeping {}", lineNum, val, followersOnly);
				}
			} else if (key == "fmaxnpcdistance") {
				ParseClampedFloatSetting(val, "fMaxNPCDistance", lineNum, kMinMaxNPCDistance, kMaxMaxNPCDistance, maxNPCDistance);
			} else if (key == "fpushmargin") {
				ParseClampedFloatSetting(val, "fPushMargin", lineNum, kMinPushMargin, kMaxPushMargin, pushMargin);
			} else if (key == "fsmppushmargin") {
				ParseClampedFloatSetting(val, "fSmpPushMargin", lineNum, kMinSmpPushMargin, kMaxSmpPushMargin, smpPushMargin);
			} else if (key == "blockcoveredsmphair") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					lockCoveredSmpHair = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bLockCoveredSmpHair value '{}'; keeping {}", lineNum, val, lockCoveredSmpHair);
				}
			} else if (key == "fsmplockblenddistance") {
				ParseClampedFloatSetting(val, "fSmpLockBlendDistance", lineNum, kMinSmpLockBlendDistance, kMaxSmpLockBlendDistance, smpLockBlendDistance);
			} else if (key == "bcullcoveredsmphair") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					cullCoveredSmpHair = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bCullCoveredSmpHair value '{}'; keeping {}", lineNum, val, cullCoveredSmpHair);
				}
			} else if (key == "fcoveredhairculldepth") {
				ParseClampedFloatSetting(val, "fCoveredHairCullDepth", lineNum, kMinCoveredHairCullDepth, kMaxCoveredHairCullDepth, coveredHairCullDepth);
			} else if (key == "bcloseearopenings") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					closeEarOpenings = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bCloseEarOpenings value '{}'; keeping {}", lineNum, val, closeEarOpenings);
				}
			} else if (key == "bhidehairoutsidehelmet") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					hideHairOutsideHelmet = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bHideHairOutsideHelmet value '{}'; keeping {}", lineNum, val, hideHairOutsideHelmet);
				}
			} else if (key == "frimfeatherheight") {
				ParseClampedFloatSetting(val, "fRimFeatherHeight", lineNum, kMinRimFeatherHeight, kMaxRimFeatherHeight, rimFeatherHeight);
			} else if (key == "frimslopefactor") {
				ParseClampedFloatSetting(val, "fRimSlopeFactor", lineNum, kMinRimSlopeFactor, kMaxRimSlopeFactor, rimSlopeFactor);
			} else if (key == "ihoodhairmode") {
				ParseClampedIntSetting(val, "iHoodHairMode", lineNum, kMinHoodHairMode, kMaxHoodHairMode, hoodHairMode);
			} else if (key == "fhooddrapethresholdz") {
				ParseClampedFloatSetting(val, "fHoodDrapeThresholdZ", lineNum, kMinHoodDrapeThresholdZ, kMaxHoodDrapeThresholdZ, hoodDrapeThresholdZ);
			} else if (key == "fhoodcutbottomoffsetz") {
				ParseClampedFloatSetting(val, "fHoodCutBottomOffsetZ", lineNum, kMinHoodCutBottomOffsetZ, kMaxHoodCutBottomOffsetZ, hoodCutBottomOffsetZ);
			} else if (key == "fhoodcutbackoffsety") {
				ParseClampedFloatSetting(val, "fHoodCutBackOffsetY", lineNum, kMinHoodCutBackOffset, kMaxHoodCutBackOffset, hoodCutBackOffsetY);
			} else if (key == "fhoodcutbackoffsetz") {
				ParseClampedFloatSetting(val, "fHoodCutBackOffsetZ", lineNum, kMinHoodCutBackOffset, kMaxHoodCutBackOffset, hoodCutBackOffsetZ);
			} else if (key == "fhoodcutfarbackoffsety") {
				ParseClampedFloatSetting(val, "fHoodCutFarBackOffsetY", lineNum, kMinHoodCutFarBackOffsetY, kMaxHoodCutFarBackOffsetY, hoodCutFarBackOffsetY);
			} else if (key == "icircletmode") {
				ParseClampedIntSetting(val, "iCircletMode", lineNum, kMinCircletMode, kMaxCircletMode, circletMode);
			} else if (key == "fcircletfeatherheight") {
				ParseClampedFloatSetting(val, "fCircletFeatherHeight", lineNum, kMinCircletFeatherHeight, kMaxCircletFeatherHeight, circletFeatherHeight);
			} else if (key == "sforcehidehair") {
				forceHideTokens = ParseCommaList(val);
			} else if (key == "sforceshowhair") {
				forceShowTokens = ParseCommaList(val);
			} else if (key == "swigkeywords") {
				wigKeywordTokens = ParseCommaList(val);
			} else if (key == "bdebuglogging") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					debugLogging = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bDebugLogging value '{}'; keeping {}", lineNum, val, debugLogging);
				}
			} else if (key == "bfixfsmphairphysics") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					fixFSMPHairPhysics = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bFixFSMPHairPhysics value '{}'; keeping {}", lineNum, val, fixFSMPHairPhysics);
				}
			} else if (key == "benablesmfmenu") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					enableSMFMenu = parsedBool;
				} else {
					logs::warn("INI line {}: invalid bEnableSMFMenu value '{}'; keeping {}", lineNum, val, enableSMFMenu);
				}
			}
		}

		g_enabled.store(enabled, std::memory_order_release);
		g_enableNPCs.store(enableNPCs, std::memory_order_release);
		g_followersOnly.store(followersOnly, std::memory_order_release);
		g_maxNPCDistance.store(maxNPCDistance, std::memory_order_release);
		g_pushMargin.store(pushMargin, std::memory_order_release);
		g_smpPushMargin.store(smpPushMargin, std::memory_order_release);
		g_lockCoveredSmpHair.store(lockCoveredSmpHair, std::memory_order_release);
		g_smpLockBlendDistance.store(smpLockBlendDistance, std::memory_order_release);
		g_cullCoveredSmpHair.store(cullCoveredSmpHair, std::memory_order_release);
		g_coveredHairCullDepth.store(coveredHairCullDepth, std::memory_order_release);
		g_closeEarOpenings.store(closeEarOpenings, std::memory_order_release);
		g_hideHairOutsideHelmet.store(hideHairOutsideHelmet, std::memory_order_release);
		g_rimFeatherHeight.store(rimFeatherHeight, std::memory_order_release);
		g_rimSlopeFactor.store(rimSlopeFactor, std::memory_order_release);
		g_hoodHairMode.store(hoodHairMode, std::memory_order_release);
		g_hoodDrapeThresholdZ.store(hoodDrapeThresholdZ, std::memory_order_release);
		g_hoodCutBottomOffsetZ.store(hoodCutBottomOffsetZ, std::memory_order_release);
		g_hoodCutBackOffsetY.store(hoodCutBackOffsetY, std::memory_order_release);
		g_hoodCutBackOffsetZ.store(hoodCutBackOffsetZ, std::memory_order_release);
		g_hoodCutFarBackOffsetY.store(hoodCutFarBackOffsetY, std::memory_order_release);
		g_circletMode.store(circletMode, std::memory_order_release);
		g_circletFeatherHeight.store(circletFeatherHeight, std::memory_order_release);
		g_debugLogging.store(debugLogging, std::memory_order_release);
		g_fixFSMPHairPhysics.store(fixFSMPHairPhysics, std::memory_order_release);
		g_enableSMFMenu.store(enableSMFMenu, std::memory_order_release);
		{
			std::scoped_lock lock(g_listMutex);
			g_forceHideTokens = std::move(forceHideTokens);
			g_forceShowTokens = std::move(forceShowTokens);
			g_wigKeywordTokens = std::move(wigKeywordTokens);
		}

		std::size_t hideCount = 0;
		std::size_t showCount = 0;
		{
			std::scoped_lock lock(g_listMutex);
			hideCount = g_forceHideTokens.size();
			showCount = g_forceShowTokens.size();
		}

		logs::info(
			"Loaded settings from '{}' (bEnabled={}, bEnableNPCs={}, bFollowersOnly={}, fMaxNPCDistance={:.0f}, fPushMargin={:.2f}, fSmpPushMargin={:.2f}, bLockCoveredSmpHair={}, fSmpLockBlendDistance={:.2f}, bCullCoveredSmpHair={}, fCoveredHairCullDepth={:.2f}, bCloseEarOpenings={}, bHideHairOutsideHelmet={}, fRimFeatherHeight={:.2f}, fRimSlopeFactor={:.2f}, iHoodHairMode={}, fHoodDrapeThresholdZ={:.1f}, fHoodCutBottomOffsetZ={:.1f}, fHoodCutBackOffset=({:.1f},{:.1f}), fHoodCutFarBackOffsetY={:.1f}, iCircletMode={}, fCircletFeatherHeight={:.2f}, sForceHideHair={} token(s), sForceShowHair={} token(s), bFixFSMPHairPhysics={}, bDebugLogging={})",
			kIniPath,
			enabled,
			enableNPCs,
			followersOnly,
			maxNPCDistance,
			pushMargin,
			smpPushMargin,
			lockCoveredSmpHair,
			smpLockBlendDistance,
			cullCoveredSmpHair,
			coveredHairCullDepth,
			closeEarOpenings,
			hideHairOutsideHelmet,
			rimFeatherHeight,
			rimSlopeFactor,
			hoodHairMode,
			hoodDrapeThresholdZ,
			hoodCutBottomOffsetZ,
			hoodCutBackOffsetY,
			hoodCutBackOffsetZ,
			hoodCutFarBackOffsetY,
			circletMode,
			circletFeatherHeight,
			hideCount,
			showCount,
			fixFSMPHairPhysics,
			debugLogging);
		ReloadFromMCM();
	}

	bool ReloadFromMCM()
	{
		std::ifstream file(kMcmIniPath);
		if (!file.is_open()) {
			return false;
		}

		std::string currentSection;
		std::string rawLine;
		std::size_t lineNum = 0;
		bool        foundEnabled = false;
		bool        foundEnableNPCs = false;
		bool        foundFollowersOnly = false;
		bool        mcmEnabled = kDefaultEnabled;
		bool        mcmEnableNPCs = kDefaultEnableNPCs;
		bool        mcmFollowersOnly = kDefaultFollowersOnly;

		while (std::getline(file, rawLine)) {
			++lineNum;
			std::string_view line(rawLine);

			if (lineNum == 1 && line.size() >= 3 &&
			    static_cast<unsigned char>(line[0]) == 0xEF &&
			    static_cast<unsigned char>(line[1]) == 0xBB &&
			    static_cast<unsigned char>(line[2]) == 0xBF) {
				line.remove_prefix(3);
			}

			line = Trim(StripComment(line));
			if (line.empty()) {
				continue;
			}

			if (line.front() == '[' && line.back() == ']') {
				currentSection = ToLowerAscii(Trim(line.substr(1, line.size() - 2)));
				continue;
			}

			if (currentSection != "general") {
				continue;
			}

			const auto eqPos = line.find('=');
			if (eqPos == std::string_view::npos) {
				continue;
			}

			const auto key = ToLowerAscii(Trim(line.substr(0, eqPos)));
			const auto val = Trim(line.substr(eqPos + 1));

			if (key == "benabled") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					mcmEnabled = parsedBool;
					foundEnabled = true;
				} else {
					logs::warn("MCM INI line {}: invalid bEnabled value '{}'", lineNum, val);
				}
			} else if (key == "benablenpcs") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					mcmEnableNPCs = parsedBool;
					foundEnableNPCs = true;
				} else {
					logs::warn("MCM INI line {}: invalid bEnableNPCs value '{}'", lineNum, val);
				}
			} else if (key == "bfollowersonly") {
				bool parsedBool = false;
				if (TryParseBool(val, parsedBool)) {
					mcmFollowersOnly = parsedBool;
					foundFollowersOnly = true;
				} else {
					logs::warn("MCM INI line {}: invalid bFollowersOnly value '{}'", lineNum, val);
				}
			}
		}

		if (!foundEnabled && !foundEnableNPCs && !foundFollowersOnly) {
			return false;
		}

		bool anyChanged = false;
		if (foundEnabled) {
			const bool prev = g_enabled.load(std::memory_order_acquire);
			g_enabled.store(mcmEnabled, std::memory_order_release);
			if (mcmEnabled != prev) {
				anyChanged = true;
			}
		}
		if (foundEnableNPCs) {
			const bool prev = g_enableNPCs.load(std::memory_order_acquire);
			g_enableNPCs.store(mcmEnableNPCs, std::memory_order_release);
			if (mcmEnableNPCs != prev) {
				anyChanged = true;
			}
		}
		if (foundFollowersOnly) {
			const bool prev = g_followersOnly.load(std::memory_order_acquire);
			g_followersOnly.store(mcmFollowersOnly, std::memory_order_release);
			if (mcmFollowersOnly != prev) {
				anyChanged = true;
			}
		}

		if (anyChanged) {
			logs::info(
				"[MCM] Loaded from '{}' (bEnabled={}, bEnableNPCs={}, bFollowersOnly={})",
				kMcmIniPath,
				g_enabled.load(std::memory_order_acquire),
				g_enableNPCs.load(std::memory_order_acquire),
				g_followersOnly.load(std::memory_order_acquire));
		}
		return anyChanged;
	}

	void ApplyFSMPConfigCompatibility()
	{
		const bool fixEnabled = IsFixFSMPHairPhysics();

		auto writeFile = [](const char* a_path, const std::string& a_content) {
			std::ofstream out(a_path, std::ios::binary | std::ios::trunc);
			if (!out.is_open()) {
				return false;
			}
			out.write(a_content.data(), static_cast<std::streamsize>(a_content.size()));
			out.flush();
			return out.good();
		};

		auto patchJsonFile = [&](const char* a_path, bool a_insertIfMissing) {
			std::ifstream in(a_path, std::ios::binary);
			if (!in.is_open()) {
				return;
			}
			std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			in.close();

			bool modified = false;
			struct JsonKeySpec
			{
				std::string_view lowerKey;
				const char*      displayKey;
			};
			constexpr std::array<JsonKeySpec, 2> kKeys{ {
				{ "\"disablesmphairwhenwigequipped\"", "disableSMPHairWhenWigEquipped" },
				{ "\"hidesmphairwheninvisible\"", "hideSMPHairWhenInvisible" },
			} };

			for (const auto& spec : kKeys) {
				std::string lower = ToLowerAscii(content);
				const auto  keyPos = lower.find(spec.lowerKey);
				if (keyPos != std::string::npos) {
					std::size_t pos = keyPos + spec.lowerKey.size();
					while (pos < content.size() && (content[pos] == ' ' || content[pos] == '\t' || content[pos] == '\r' || content[pos] == '\n')) {
						++pos;
					}
					if (pos < content.size() && content[pos] == ':') {
						++pos;
						while (pos < content.size() && (content[pos] == ' ' || content[pos] == '\t' || content[pos] == '\r' || content[pos] == '\n')) {
							++pos;
						}
						const auto isIdentChar = [](char a_ch) {
							return std::isalnum(static_cast<unsigned char>(a_ch)) || a_ch == '_';
						};
						const bool isTrue =
							(lower.compare(pos, 4, "true") == 0 && (pos + 4 >= content.size() || !isIdentChar(content[pos + 4]))) ||
							(content[pos] == '1' && (pos + 1 >= content.size() || !isIdentChar(content[pos + 1])));
						const bool isFalse =
							(lower.compare(pos, 5, "false") == 0 && (pos + 5 >= content.size() || !isIdentChar(content[pos + 5]))) ||
							(content[pos] == '0' && (pos + 1 >= content.size() || !isIdentChar(content[pos + 1])));

						if (isTrue) {
							const std::size_t valLen = (lower.compare(pos, 4, "true") == 0) ? 4 : 1;
							if (fixEnabled) {
								content.replace(pos, valLen, "false");
								modified = true;
								logs::info(
									"[FSMP] Updated '{}' ({}: true -> false) so SMP hair physics stays active under open headgear",
									a_path,
									spec.displayKey);
							} else {
								logs::warn(
									"[FSMP] '{}' has {}=true; SMP hair will freeze under open headgear unless disabled in FSMP or bFixFSMPHairPhysics=true",
									a_path,
									spec.displayKey);
							}
						} else if (isFalse) {
							logs::info("[FSMP] '{}' already has {}=false", a_path, spec.displayKey);
						}
					}
				} else if (a_insertIfMissing && fixEnabled) {
					constexpr std::string_view kSmpKey = "\"smp\"";
					const auto                 smpPos = lower.find(kSmpKey);
					if (smpPos != std::string::npos) {
						const auto bracePos = content.find('{', smpPos + kSmpKey.size());
						if (bracePos != std::string::npos) {
							content.insert(bracePos + 1, std::format("\n    \"{}\": false,", spec.displayKey));
							modified = true;
							logs::info("[FSMP] Inserted \"{}\": false into '{}'", spec.displayKey, a_path);
						}
					}
				}
			}

			if (modified && !writeFile(a_path, content)) {
				logs::warn("[FSMP] Failed to write '{}' with updated FSMP compatibility settings", a_path);
			}
		};

		// 1. FSMP v4.x+ uses configs.json and optional userconfigs.json overrides
		patchJsonFile(kFsmpJsonPath, true);
		patchJsonFile(kFsmpUserJsonPath, false);

		// 2. FSMP v1.x/v2.x (common on 1.5.97) uses configs.xml
		{
			std::ifstream in(kFsmpXmlPath, std::ios::binary);
			if (in.is_open()) {
				std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
				in.close();

				bool modified = false;
				struct TagPair
				{
					std::string_view open;
					std::string_view close;
					const char*      label;
				};
				struct XmlGroup
				{
					std::array<TagPair, 2> variants;
					bool                   insertIfMissing;
				};
				constexpr std::array<XmlGroup, 2> kXmlGroups{ {
					{ { { { "<disablesmphairwhenwigequipped>", "</disablesmphairwhenwigequipped>", "disableSMPHairWhenWigEquipped" },
					      { "<disable-smp-hair-when-wig-equipped>", "</disable-smp-hair-when-wig-equipped>", "disable-smp-hair-when-wig-equipped" } } },
					  true },
					{ { { { "<hidesmphairwheninvisible>", "</hidesmphairwheninvisible>", "hideSMPHairWhenInvisible" },
					      { "<hide-smp-hair-when-invisible>", "</hide-smp-hair-when-invisible>", "hide-smp-hair-when-invisible" } } },
					  false },
				} };

				for (const auto& group : kXmlGroups) {
					const std::string lower = ToLowerAscii(content);
					bool              foundTag = false;
					for (const auto& tag : group.variants) {
						const auto openPos = lower.find(tag.open);
						if (openPos == std::string::npos) {
							continue;
						}
						const auto innerStart = openPos + tag.open.size();
						const auto closePos = lower.find(tag.close, innerStart);
						if (closePos == std::string::npos) {
							continue;
						}
						foundTag = true;
						const auto innerTrimmed = Trim(std::string_view(content).substr(innerStart, closePos - innerStart));
						if (EqualsIgnoreCase(innerTrimmed, "true") || innerTrimmed == "1") {
							if (fixEnabled) {
								content.replace(innerStart, closePos - innerStart, "false");
								modified = true;
								logs::info(
									"[FSMP] Updated '{}' ({}: true -> false) so SMP hair physics stays active under open headgear",
									kFsmpXmlPath,
									tag.label);
							} else {
								logs::warn(
									"[FSMP] '{}' has {}=true; SMP hair will freeze under open headgear unless disabled in FSMP or bFixFSMPHairPhysics=true",
									kFsmpXmlPath,
									tag.label);
							}
						} else if (EqualsIgnoreCase(innerTrimmed, "false") || innerTrimmed == "0") {
							logs::info("[FSMP] '{}' already has {}=false", kFsmpXmlPath, tag.label);
						}
						break;
					}

					if (!foundTag && group.insertIfMissing && fixEnabled) {
						const auto smpOpen = lower.find("<smp>");
						if (smpOpen != std::string::npos) {
							content.insert(smpOpen + 5, "\n    <disableSMPHairWhenWigEquipped>false</disableSMPHairWhenWigEquipped>");
							modified = true;
							logs::info("[FSMP] Inserted <disableSMPHairWhenWigEquipped>false</disableSMPHairWhenWigEquipped> into '{}'", kFsmpXmlPath);
						} else if (const auto cfgClose = lower.find("</configs>"); cfgClose != std::string::npos) {
							content.insert(cfgClose, "  <disableSMPHairWhenWigEquipped>false</disableSMPHairWhenWigEquipped>\n");
							modified = true;
							logs::info("[FSMP] Inserted <disableSMPHairWhenWigEquipped>false</disableSMPHairWhenWigEquipped> into '{}'", kFsmpXmlPath);
						}
					}
				}

				if (modified && !writeFile(kFsmpXmlPath, content)) {
					logs::warn("[FSMP] Failed to write '{}' with updated FSMP compatibility settings", kFsmpXmlPath);
				}
			}
		}
	}

	bool IsEnabled() noexcept
	{
		return g_enabled.load(std::memory_order_acquire);
	}

	void SetEnabled(bool a_enabled) noexcept
	{
		g_enabled.store(a_enabled, std::memory_order_release);
	}

	bool IsEnableNPCs() noexcept
	{
		return g_enableNPCs.load(std::memory_order_acquire);
	}

	void SetEnableNPCs(bool a_enabled) noexcept
	{
		g_enableNPCs.store(a_enabled, std::memory_order_release);
	}

	bool IsFollowersOnly() noexcept
	{
		return g_followersOnly.load(std::memory_order_acquire);
	}

	void SetFollowersOnly(bool a_followersOnly) noexcept
	{
		g_followersOnly.store(a_followersOnly, std::memory_order_release);
	}

	bool IsEnableSMFMenu() noexcept
	{
		return g_enableSMFMenu.load(std::memory_order_acquire);
	}

	void SetEnableSMFMenu(bool a_enabled) noexcept
	{
		g_enableSMFMenu.store(a_enabled, std::memory_order_release);
	}

	float GetMaxNPCDistance() noexcept
	{
		return g_maxNPCDistance.load(std::memory_order_acquire);
	}

	void SetMaxNPCDistance(float a_value) noexcept
	{
		g_maxNPCDistance.store(std::clamp(a_value, kMinMaxNPCDistance, kMaxMaxNPCDistance), std::memory_order_release);
	}

	float GetPushMargin() noexcept
	{
		return g_pushMargin.load(std::memory_order_acquire);
	}

	void SetPushMargin(float a_value) noexcept
	{
		g_pushMargin.store(std::clamp(a_value, kMinPushMargin, kMaxPushMargin), std::memory_order_release);
	}

	float GetSmpPushMargin() noexcept
	{
		return g_smpPushMargin.load(std::memory_order_acquire);
	}

	void SetSmpPushMargin(float a_value) noexcept
	{
		g_smpPushMargin.store(std::clamp(a_value, kMinSmpPushMargin, kMaxSmpPushMargin), std::memory_order_release);
	}

	bool IsLockCoveredSmpHair() noexcept
	{
		return g_lockCoveredSmpHair.load(std::memory_order_acquire);
	}

	void SetLockCoveredSmpHair(bool a_enabled) noexcept
	{
		g_lockCoveredSmpHair.store(a_enabled, std::memory_order_release);
	}

	float GetSmpLockBlendDistance() noexcept
	{
		return g_smpLockBlendDistance.load(std::memory_order_acquire);
	}

	void SetSmpLockBlendDistance(float a_value) noexcept
	{
		g_smpLockBlendDistance.store(std::clamp(a_value, kMinSmpLockBlendDistance, kMaxSmpLockBlendDistance), std::memory_order_release);
	}

	bool IsCullCoveredSmpHair() noexcept
	{
		return g_cullCoveredSmpHair.load(std::memory_order_acquire);
	}

	void SetCullCoveredSmpHair(bool a_enabled) noexcept
	{
		g_cullCoveredSmpHair.store(a_enabled, std::memory_order_release);
	}

	float GetCoveredHairCullDepth() noexcept
	{
		return g_coveredHairCullDepth.load(std::memory_order_acquire);
	}

	void SetCoveredHairCullDepth(float a_value) noexcept
	{
		g_coveredHairCullDepth.store(std::clamp(a_value, kMinCoveredHairCullDepth, kMaxCoveredHairCullDepth), std::memory_order_release);
	}

	bool IsCloseEarOpenings() noexcept
	{
		return g_closeEarOpenings.load(std::memory_order_acquire);
	}

	void SetCloseEarOpenings(bool a_enabled) noexcept
	{
		g_closeEarOpenings.store(a_enabled, std::memory_order_release);
	}

	bool IsHideHairOutsideHelmet() noexcept
	{
		return g_hideHairOutsideHelmet.load(std::memory_order_acquire);
	}

	void SetHideHairOutsideHelmet(bool a_enabled) noexcept
	{
		g_hideHairOutsideHelmet.store(a_enabled, std::memory_order_release);
	}

	float GetRimFeatherHeight() noexcept
	{
		return g_rimFeatherHeight.load(std::memory_order_acquire);
	}

	void SetRimFeatherHeight(float a_value) noexcept
	{
		g_rimFeatherHeight.store(std::clamp(a_value, kMinRimFeatherHeight, kMaxRimFeatherHeight), std::memory_order_release);
	}

	float GetRimSlopeFactor() noexcept
	{
		return g_rimSlopeFactor.load(std::memory_order_acquire);
	}

	void SetRimSlopeFactor(float a_value) noexcept
	{
		g_rimSlopeFactor.store(std::clamp(a_value, kMinRimSlopeFactor, kMaxRimSlopeFactor), std::memory_order_release);
	}

	std::int32_t GetHoodHairMode() noexcept
	{
		return g_hoodHairMode.load(std::memory_order_acquire);
	}

	void SetHoodHairMode(std::int32_t a_mode) noexcept
	{
		g_hoodHairMode.store(std::clamp(a_mode, kMinHoodHairMode, kMaxHoodHairMode), std::memory_order_release);
	}

	float GetHoodDrapeThresholdZ() noexcept
	{
		return g_hoodDrapeThresholdZ.load(std::memory_order_acquire);
	}

	float GetHoodCutBottomOffsetZ() noexcept
	{
		return g_hoodCutBottomOffsetZ.load(std::memory_order_acquire);
	}

	float GetHoodCutBackOffsetY() noexcept
	{
		return g_hoodCutBackOffsetY.load(std::memory_order_acquire);
	}

	float GetHoodCutBackOffsetZ() noexcept
	{
		return g_hoodCutBackOffsetZ.load(std::memory_order_acquire);
	}

	float GetHoodCutFarBackOffsetY() noexcept
	{
		return g_hoodCutFarBackOffsetY.load(std::memory_order_acquire);
	}

	std::int32_t GetCircletMode() noexcept
	{
		return g_circletMode.load(std::memory_order_acquire);
	}

	void SetCircletMode(std::int32_t a_mode) noexcept
	{
		g_circletMode.store(std::clamp(a_mode, kMinCircletMode, kMaxCircletMode), std::memory_order_release);
	}

	float GetCircletFeatherHeight() noexcept
	{
		return g_circletFeatherHeight.load(std::memory_order_acquire);
	}

	void SetCircletFeatherHeight(float a_value) noexcept
	{
		g_circletFeatherHeight.store(std::clamp(a_value, kMinCircletFeatherHeight, kMaxCircletFeatherHeight), std::memory_order_release);
	}

	std::string GetForceHideHairString()
	{
		std::scoped_lock lock(g_listMutex);
		return JoinCommaList(g_forceHideTokens);
	}

	void SetForceHideHairString(std::string_view a_csv)
	{
		auto parsed = ParseCommaList(a_csv);
		std::scoped_lock lock(g_listMutex);
		g_forceHideTokens = std::move(parsed);
	}

	std::string GetForceShowHairString()
	{
		std::scoped_lock lock(g_listMutex);
		return JoinCommaList(g_forceShowTokens);
	}

	void SetForceShowHairString(std::string_view a_csv)
	{
		auto parsed = ParseCommaList(a_csv);
		std::scoped_lock lock(g_listMutex);
		g_forceShowTokens = std::move(parsed);
	}

	std::string GetWigKeywordsString()
	{
		std::scoped_lock lock(g_listMutex);
		return JoinCommaList(g_wigKeywordTokens);
	}

	void SetWigKeywordsString(std::string_view a_csv)
	{
		auto parsed = ParseCommaList(a_csv);
		std::scoped_lock lock(g_listMutex);
		g_wigKeywordTokens = std::move(parsed);
	}

	bool MatchesForceHideHair(std::string_view a_name, std::string_view a_editorID)
	{
		std::scoped_lock lock(g_listMutex);
		return ContainsToken(a_name, g_forceHideTokens) || ContainsToken(a_editorID, g_forceHideTokens);
	}

	bool MatchesForceShowHair(std::string_view a_name, std::string_view a_editorID)
	{
		std::scoped_lock lock(g_listMutex);
		return ContainsToken(a_name, g_forceShowTokens) || ContainsToken(a_editorID, g_forceShowTokens);
	}

	bool MatchesCustomWigToken(std::string_view a_text)
	{
		std::scoped_lock lock(g_listMutex);
		return ContainsToken(a_text, g_wigKeywordTokens);
	}

	bool IsDebugLogging() noexcept
	{
		return g_debugLogging.load(std::memory_order_acquire);
	}

	void SetDebugLogging(bool a_enabled) noexcept
	{
		g_debugLogging.store(a_enabled, std::memory_order_release);
	}

	bool IsFixFSMPHairPhysics() noexcept
	{
		return g_fixFSMPHairPhysics.load(std::memory_order_acquire);
	}

	void ResetToDefaults()
	{
		g_enabled.store(kDefaultEnabled, std::memory_order_release);
		g_enableNPCs.store(kDefaultEnableNPCs, std::memory_order_release);
		g_followersOnly.store(kDefaultFollowersOnly, std::memory_order_release);
		g_maxNPCDistance.store(kDefaultMaxNPCDistance, std::memory_order_release);
		g_pushMargin.store(kDefaultPushMargin, std::memory_order_release);
		g_smpPushMargin.store(kDefaultSmpPushMargin, std::memory_order_release);
		g_lockCoveredSmpHair.store(kDefaultLockCoveredSmpHair, std::memory_order_release);
		g_smpLockBlendDistance.store(kDefaultSmpLockBlendDistance, std::memory_order_release);
		g_cullCoveredSmpHair.store(kDefaultCullCoveredSmpHair, std::memory_order_release);
		g_coveredHairCullDepth.store(kDefaultCoveredHairCullDepth, std::memory_order_release);
		g_closeEarOpenings.store(kDefaultCloseEarOpenings, std::memory_order_release);
		g_hideHairOutsideHelmet.store(kDefaultHideHairOutsideHelmet, std::memory_order_release);
		g_rimFeatherHeight.store(kDefaultRimFeatherHeight, std::memory_order_release);
		g_rimSlopeFactor.store(kDefaultRimSlopeFactor, std::memory_order_release);
		g_hoodHairMode.store(kDefaultHoodHairMode, std::memory_order_release);
		g_hoodDrapeThresholdZ.store(kDefaultHoodDrapeThresholdZ, std::memory_order_release);
		g_hoodCutBottomOffsetZ.store(kDefaultHoodCutBottomOffsetZ, std::memory_order_release);
		g_hoodCutBackOffsetY.store(kDefaultHoodCutBackOffsetY, std::memory_order_release);
		g_hoodCutBackOffsetZ.store(kDefaultHoodCutBackOffsetZ, std::memory_order_release);
		g_hoodCutFarBackOffsetY.store(kDefaultHoodCutFarBackOffsetY, std::memory_order_release);
		g_circletMode.store(kDefaultCircletMode, std::memory_order_release);
		g_circletFeatherHeight.store(kDefaultCircletFeatherHeight, std::memory_order_release);
		g_debugLogging.store(kDefaultDebugLogging, std::memory_order_release);
		g_fixFSMPHairPhysics.store(kDefaultFixFSMPHairPhysics, std::memory_order_release);
		{
			std::scoped_lock lock(g_listMutex);
			g_forceHideTokens.clear();
			g_forceShowTokens.clear();
			g_wigKeywordTokens.clear();
		}
	}

	bool Save()
	{
		std::ofstream out(kIniPath, std::ios::binary | std::ios::trunc);
		if (!out.is_open()) {
			logs::error("Failed to open '{}' for saving settings", kIniPath);
			return false;
		}

		const auto hideStr = GetForceHideHairString();
		const auto showStr = GetForceShowHairString();
		const auto wigStr = GetWigKeywordsString();

		out << "[General]\n";
		out << "bEnabled = " << (IsEnabled() ? "true" : "false") << "\n";
		out << "bEnableNPCs = " << (IsEnableNPCs() ? "true" : "false") << "\n";
		out << "bFollowersOnly = " << (IsFollowersOnly() ? "true" : "false") << "\n";
		out << "bEnableSMFMenu = " << (IsEnableSMFMenu() ? "true" : "false") << "\n";
		out << "fMaxNPCDistance = " << std::format("{:.1f}", GetMaxNPCDistance()) << "\n";
		out << "fPushMargin = " << std::format("{:.2f}", GetPushMargin()) << "\n";
		out << "fSmpPushMargin = " << std::format("{:.2f}", GetSmpPushMargin()) << "\n";
		out << "bLockCoveredSmpHair = " << (IsLockCoveredSmpHair() ? "true" : "false") << "\n";
		out << "fSmpLockBlendDistance = " << std::format("{:.2f}", GetSmpLockBlendDistance()) << "\n";
		out << "bCullCoveredSmpHair = " << (IsCullCoveredSmpHair() ? "true" : "false") << "\n";
		out << "fCoveredHairCullDepth = " << std::format("{:.2f}", GetCoveredHairCullDepth()) << "\n";
		out << "bCloseEarOpenings = " << (IsCloseEarOpenings() ? "true" : "false") << "\n";
		out << "bHideHairOutsideHelmet = " << (IsHideHairOutsideHelmet() ? "true" : "false") << "\n";
		out << "fRimFeatherHeight = " << std::format("{:.2f}", GetRimFeatherHeight()) << "\n";
		out << "fRimSlopeFactor = " << std::format("{:.2f}", GetRimSlopeFactor()) << "\n";
		out << "iHoodHairMode = " << GetHoodHairMode() << "\n";
		out << "fHoodDrapeThresholdZ = " << std::format("{:.1f}", GetHoodDrapeThresholdZ()) << "\n";
		out << "fHoodCutBottomOffsetZ = " << std::format("{:.1f}", GetHoodCutBottomOffsetZ()) << "\n";
		out << "fHoodCutBackOffsetY = " << std::format("{:.1f}", GetHoodCutBackOffsetY()) << "\n";
		out << "fHoodCutBackOffsetZ = " << std::format("{:.1f}", GetHoodCutBackOffsetZ()) << "\n";
		out << "fHoodCutFarBackOffsetY = " << std::format("{:.1f}", GetHoodCutFarBackOffsetY()) << "\n";
		out << "iCircletMode = " << GetCircletMode() << "\n";
		out << "fCircletFeatherHeight = " << std::format("{:.2f}", GetCircletFeatherHeight()) << "\n";
		out << "sForceHideHair = " << hideStr << "\n";
		out << "sForceShowHair = " << showStr << "\n";
		out << "sWigKeywords = " << wigStr << "\n";
		out << "bFixFSMPHairPhysics = " << (IsFixFSMPHairPhysics() ? "true" : "false") << "\n";
		out << "bDebugLogging = " << (IsDebugLogging() ? "true" : "false") << "\n";
		out.flush();

		logs::info("Saved settings to '{}'", kIniPath);
		return true;
	}
}
