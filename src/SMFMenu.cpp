// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 hasaryo
//
// This file is part of Dynamic Helmet Hair and is licensed under the
// GNU General Public License v3.0 or later with the CommonLibSSE-NG
// Modding Exception. See LICENSE.txt and EXCEPTIONS.md for details.

#include "SMFMenu.h"

#include "HeadgearInspector.h"
#include "SKSEMenuFramework.h"
#include "Settings.h"

#include <array>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <string>

namespace DynamicHelmetHair::SMFMenu
{
	namespace
	{
		bool                                  g_buffersInitialized = false;
		std::array<char, 512>                 g_forceHideBuf{};
		std::array<char, 512>                 g_forceShowBuf{};
		std::chrono::steady_clock::time_point g_saveFeedbackTime{};
		bool                                  g_saveFeedbackOk = false;
		bool                                  g_showSaveFeedback = false;

		void SyncFilterBuffersFromSettings()
		{
			const auto hideStr = Settings::GetForceHideHairString();
			const auto showStr = Settings::GetForceShowHairString();
			std::snprintf(g_forceHideBuf.data(), g_forceHideBuf.size(), "%s", hideStr.c_str());
			std::snprintf(g_forceShowBuf.data(), g_forceShowBuf.size(), "%s", showStr.c_str());
			g_buffersInitialized = true;
		}

		void HelpText(const char* a_text)
		{
			ImGuiMCP::TextDisabled("%s", a_text);
		}

		void __stdcall RenderSettings()
		{
			if (!g_buffersInitialized) {
				SyncFilterBuffersFromSettings();
			}

			// --- General ---
			ImGuiMCP::SeparatorText("General");

			bool enabled = Settings::IsEnabled();
			if (ImGuiMCP::Checkbox("Enable Dynamic Helmet Hair", &enabled)) {
				HeadgearInspector::SetModEnabled(enabled);
			}
			HelpText("Master switch: keeps hair visible and prevents clipping under open helmets and hoods.");

			bool debugLog = Settings::IsDebugLogging();
			if (ImGuiMCP::Checkbox("Debug Logging", &debugLog)) {
				Settings::SetDebugLogging(debugLog);
			}
			HelpText("Writes detailed diagnostic traces to DynamicHelmetHair.log (keep off for normal play).");

			ImGuiMCP::Spacing();

			// --- NPC & Follower Support ---
			ImGuiMCP::SeparatorText("NPC & Follower Support");

			bool enableNPCs = Settings::IsEnableNPCs();
			if (ImGuiMCP::Checkbox("Enable for NPCs", &enableNPCs)) {
				HeadgearInspector::SetEnableNPCs(enableNPCs);
			}
			HelpText("Applies dynamic helmet hair fitting to nearby NPCs wearing open helmets or hoods.");

			bool followersOnly = Settings::IsFollowersOnly();
			if (ImGuiMCP::Checkbox("Followers Only", &followersOnly)) {
				HeadgearInspector::SetFollowersOnly(followersOnly);
			}
			HelpText("Restricts NPC hair fitting to active followers/teammates only.");

			float maxDist = Settings::GetMaxNPCDistance();
			if (ImGuiMCP::SliderFloat("Max NPC Distance", &maxDist, 256.0f, 8192.0f, "%.0f")) {
				Settings::SetMaxNPCDistance(maxDist);
			}
			HelpText("Maximum distance from the player (in Skyrim units) for NPC hair fitting (default: 2048).");

			ImGuiMCP::Spacing();

			// --- Open Helmet Fitting ---
			ImGuiMCP::SeparatorText("Open Helmet Fitting");

			bool fittingChanged = false;

			float pushMargin = Settings::GetPushMargin();
			if (ImGuiMCP::SliderFloat("Push Margin", &pushMargin, 0.0f, 5.0f, "%.2f")) {
				Settings::SetPushMargin(pushMargin);
				fittingChanged = true;
			}
			HelpText("Inward clearance beneath the helmet for standard/non-SMP hair (default: 0.45).");

			float smpPushMargin = Settings::GetSmpPushMargin();
			if (ImGuiMCP::SliderFloat("SMP Push Margin", &smpPushMargin, 0.0f, 5.0f, "%.2f")) {
				Settings::SetSmpPushMargin(smpPushMargin);
				fittingChanged = true;
			}
			HelpText("Extra inward clearance for HDT-SMP physics hair so movement won't clip out (default: 1.15).");

			bool lockCovered = Settings::IsLockCoveredSmpHair();
			if (ImGuiMCP::Checkbox("Lock SMP Hair Under Helmet", &lockCovered)) {
				Settings::SetLockCoveredSmpHair(lockCovered);
				fittingChanged = true;
			}
			HelpText("Physics stops moving HDT-SMP hair that an open helmet covers, so wind and movement can't swing it out through the helmet (default: on).");

			float lockBlend = Settings::GetSmpLockBlendDistance();
			if (ImGuiMCP::SliderFloat("Lock Blend Below Rim", &lockBlend, 0.0f, 20.0f, "%.2f")) {
				Settings::SetSmpLockBlendDistance(lockBlend);
				fittingChanged = true;
			}
			HelpText("Distance below the helmet rim over which locked SMP hair regains full physics (default: 3.00).");

			bool hideOutside = Settings::IsHideHairOutsideHelmet();
			if (ImGuiMCP::Checkbox("Hide Hair Poking Out of Helmet", &hideOutside)) {
				Settings::SetHideHairOutsideHelmet(hideOutside);
				fittingChanged = true;
			}
			HelpText("Hair under the helmet stays visible through its gaps; only hair that would still reach outside the helmet after tucking is hidden (default: on).");

			bool cullCovered = Settings::IsCullCoveredSmpHair();
			if (ImGuiMCP::Checkbox("Hide All SMP Hair Under Helmet", &cullCovered)) {
				Settings::SetCullCoveredSmpHair(cullCovered);
				fittingChanged = true;
			}
			HelpText("Hides all HDT-SMP hair under an open helmet; the scalp then shows through gaps in the helmet. Mainly for use with the SMP lock off (default: off).");

			float cullDepth = Settings::GetCoveredHairCullDepth();
			if (ImGuiMCP::SliderFloat("Covered Hair Cull Depth", &cullDepth, 0.0f, 10.0f, "%.2f")) {
				Settings::SetCoveredHairCullDepth(cullDepth);
				fittingChanged = true;
			}
			HelpText("Covered SMP hair within this distance of visible hair stays drawn so strands leave the rim without a gap (default: 1.00).");

			bool closeEars = Settings::IsCloseEarOpenings();
			if (ImGuiMCP::Checkbox("Close Helmet Ear Openings", &closeEars)) {
				Settings::SetCloseEarOpenings(closeEars);
				fittingChanged = true;
			}
			HelpText("Tucks hair into the ear slots at the sides of a helmet instead of letting it stick out through them (default: on).");

			float rimFeather = Settings::GetRimFeatherHeight();
			if (ImGuiMCP::SliderFloat("Rim Feather Height", &rimFeather, 0.0f, 10.0f, "%.2f")) {
				Settings::SetRimFeatherHeight(rimFeather);
				fittingChanged = true;
			}
			HelpText("Vertical transition band below the helmet rim for smooth hair exit (default: 1.80).");

			float rimSlope = Settings::GetRimSlopeFactor();
			if (ImGuiMCP::SliderFloat("Rim Slope Factor", &rimSlope, 0.0f, 5.0f, "%.2f")) {
				Settings::SetRimSlopeFactor(rimSlope);
				fittingChanged = true;
			}
			HelpText("Controls how smoothly long hair and ponytails transition out below the rim (default: 1.80).");

			if (fittingChanged) {
				HeadgearInspector::RefreshAllActiveActors();
			}

			ImGuiMCP::Spacing();

			// --- Hood Mode ---
			ImGuiMCP::SeparatorText("Hood Mode");

			const char* hoodItems[] = {
				"0 - Vanilla Bald (Hide hair under hoods)",
				"1 - Front Bangs & Trim Back (Default)",
				"2 - Open Helmet Mode (Full hair + raycast)"
			};
			int hoodMode = Settings::GetHoodHairMode();
			if (ImGuiMCP::Combo("Hood Hair Mode", &hoodMode, hoodItems, 3)) {
				Settings::SetHoodHairMode(hoodMode);
				HeadgearInspector::RefreshAllActiveActors();
			}
			HelpText("Controls how hair behaves under hoods, cowls, and hooded robes.");

			ImGuiMCP::Spacing();

			// --- Circlets ---
			ImGuiMCP::SeparatorText("Circlets (Experimental)");

			const char* circletItems[] = {
				"0 - Vanilla (no fitting)",
				"1 - Circlet Over Hair (tuck hair under it)",
				"2 - Circlet Under Hair (lay hair over it)"
			};
			int circletMode = Settings::GetCircletMode();
			if (ImGuiMCP::Combo("Circlet Mode", &circletMode, circletItems, 3)) {
				Settings::SetCircletMode(circletMode);
				HeadgearInspector::RefreshAllActiveActors();
			}
			HelpText("How hair meets a circlet (slot 42 only), worn alone or with an open helmet or hood (default: 0).");

			float circletFeather = Settings::GetCircletFeatherHeight();
			if (ImGuiMCP::SliderFloat("Circlet Feather Height", &circletFeather, 0.0f, 10.0f, "%.2f")) {
				Settings::SetCircletFeatherHeight(circletFeather);
				HeadgearInspector::RefreshAllActiveActors();
			}
			HelpText("Distance above and below the circlet over which hair eases back to its own shape (default: 3.00).");

			ImGuiMCP::Spacing();

			// --- Headgear Overrides ---
			ImGuiMCP::SeparatorText("Headgear Overrides");

			ImGuiMCP::InputText("Force Hide Hair", g_forceHideBuf.data(), g_forceHideBuf.size());
			HelpText("Comma-separated armor names or EditorIDs to always treat as closed helmets (hide hair).");

			ImGuiMCP::InputText("Force Show Hair", g_forceShowBuf.data(), g_forceShowBuf.size());
			HelpText("Comma-separated armor names or EditorIDs to always treat as open helmets (full hair).");

			if (ImGuiMCP::Button("Apply Filters")) {
				Settings::SetForceHideHairString(g_forceHideBuf.data());
				Settings::SetForceShowHairString(g_forceShowBuf.data());
				HeadgearInspector::RefreshAllActiveActors();
			}

			ImGuiMCP::Spacing();
			ImGuiMCP::Separator();
			ImGuiMCP::Spacing();

			// --- Persistence Actions ---
			if (ImGuiMCP::Button("Save Settings")) {
				Settings::SetForceHideHairString(g_forceHideBuf.data());
				Settings::SetForceShowHairString(g_forceShowBuf.data());
				g_saveFeedbackOk = Settings::Save();
				g_saveFeedbackTime = std::chrono::steady_clock::now();
				g_showSaveFeedback = true;
			}

			ImGuiMCP::SameLine();

			if (ImGuiMCP::Button("Reset to Defaults")) {
				Settings::ResetToDefaults();
				SyncFilterBuffersFromSettings();
				HeadgearInspector::SetModEnabled(Settings::IsEnabled());
				HeadgearInspector::SetEnableNPCs(Settings::IsEnableNPCs());
				HeadgearInspector::SetFollowersOnly(Settings::IsFollowersOnly());
				HeadgearInspector::RefreshAllActiveActors();
				g_saveFeedbackOk = Settings::Save();
				g_saveFeedbackTime = std::chrono::steady_clock::now();
				g_showSaveFeedback = true;
			}

			if (g_showSaveFeedback) {
				const double elapsed = std::chrono::duration<double>(
					std::chrono::steady_clock::now() - g_saveFeedbackTime).count();
				if (elapsed < 3.0) {
					ImGuiMCP::SameLine();
					if (g_saveFeedbackOk) {
						ImGuiMCP::TextColored(ImGuiMCP::ImVec4(0.4f, 1.0f, 0.4f, 1.0f), "Saved to DynamicHelmetHair.ini");
					} else {
						ImGuiMCP::TextColored(ImGuiMCP::ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "Failed to save INI!");
					}
				} else {
					g_showSaveFeedback = false;
				}
			}
		}
	}

	void Register()
	{
		if (!Settings::IsEnableSMFMenu()) {
			logs::info("SKSE Menu Framework registration skipped (bEnableSMFMenu=false)");
			return;
		}
		if (!SKSEMenuFramework::IsInstalled()) {
			logs::info("SKSE Menu Framework not detected; skipping ImGui menu registration");
			return;
		}

		SKSEMenuFramework::SetSection("Dynamic Helmet Hair");
		SKSEMenuFramework::AddSectionItem("Settings", RenderSettings);
		logs::info("Registered Dynamic Helmet Hair menu with SKSE Menu Framework");
	}
}
