// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 hasaryo
//
// This file is part of Dynamic Helmet Hair and is licensed under the
// GNU General Public License v3.0 or later with the CommonLibSSE-NG
// Modding Exception. See LICENSE.txt and EXCEPTIONS.md for details.

#include "HairSolver.h"
#include "HeadgearInspector.h"
#include "SMFMenu.h"
#include "Settings.h"

namespace
{
	bool SetupLog()
	{
		auto path = logs::log_directory();
		if (!path) {
			return false;
		}

		*path /= "DynamicHelmetHair.log";

		auto sink = std::make_shared<spdlog::sinks::basic_file_sink_mt>(path->string(), true);
		auto logger = std::make_shared<spdlog::logger>("global", std::move(sink));

		logger->set_level(spdlog::level::info);
		logger->flush_on(spdlog::level::info);
		logger->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");

		spdlog::set_default_logger(std::move(logger));
		return true;
	}

	void OnSKSEMessage(SKSE::MessagingInterface::Message* a_msg)
	{
		if (!a_msg) {
			return;
		}

		switch (a_msg->type) {
		case SKSE::MessagingInterface::kDataLoaded:
			logs::info("SKSE event: kDataLoaded");
			DynamicHelmetHair::HairSolver::NoteMainThread();
			DynamicHelmetHair::HeadgearInspector::Register();
			DynamicHelmetHair::SMFMenu::Register();
			break;

		case SKSE::MessagingInterface::kPostLoadGame:
			logs::info("SKSE event: kPostLoadGame (success={})", a_msg->data != nullptr);
			if (a_msg->data != nullptr) {
				DynamicHelmetHair::HeadgearInspector::OnPostLoadGame();
			}
			break;

		case SKSE::MessagingInterface::kNewGame:
			logs::info("SKSE event: kNewGame");
			DynamicHelmetHair::HeadgearInspector::OnNewGame();
			break;

		default:
			break;
		}
	}

	bool Papyrus_GetEnabled(RE::StaticFunctionTag*)
	{
		return DynamicHelmetHair::Settings::IsEnabled();
	}

	void Papyrus_SetEnabled(RE::StaticFunctionTag*, bool a_enabled)
	{
		DynamicHelmetHair::HeadgearInspector::SetModEnabled(a_enabled);
	}

	bool Papyrus_GetEnableNPCs(RE::StaticFunctionTag*)
	{
		return DynamicHelmetHair::Settings::IsEnableNPCs();
	}

	void Papyrus_SetEnableNPCs(RE::StaticFunctionTag*, bool a_enabled)
	{
		DynamicHelmetHair::HeadgearInspector::SetEnableNPCs(a_enabled);
	}

	bool Papyrus_GetFollowersOnly(RE::StaticFunctionTag*)
	{
		return DynamicHelmetHair::Settings::IsFollowersOnly();
	}

	void Papyrus_SetFollowersOnly(RE::StaticFunctionTag*, bool a_followersOnly)
	{
		DynamicHelmetHair::HeadgearInspector::SetFollowersOnly(a_followersOnly);
	}

	bool RegisterPapyrusFunctions(RE::BSScript::IVirtualMachine* a_vm)
	{
		if (!a_vm) {
			return false;
		}
		a_vm->RegisterFunction("GetEnabled", "DynamicHelmetHair", Papyrus_GetEnabled, true);
		a_vm->RegisterFunction("SetEnabled", "DynamicHelmetHair", Papyrus_SetEnabled, true);
		a_vm->RegisterFunction("GetEnableNPCs", "DynamicHelmetHair", Papyrus_GetEnableNPCs, true);
		a_vm->RegisterFunction("SetEnableNPCs", "DynamicHelmetHair", Papyrus_SetEnableNPCs, true);
		a_vm->RegisterFunction("GetFollowersOnly", "DynamicHelmetHair", Papyrus_GetFollowersOnly, true);
		a_vm->RegisterFunction("SetFollowersOnly", "DynamicHelmetHair", Papyrus_SetFollowersOnly, true);
		logs::info("Registered Papyrus functions on 'DynamicHelmetHair'");
		return true;
	}
}

SKSE_PLUGIN_LOAD(const SKSE::LoadInterface* a_skse)
{
	SKSE::Init(a_skse, SKSE::InitInfo{ .log = false });

	if (!SetupLog()) {
		return false;
	}

	const auto runtimeVer = REL::Module::get().version();
	logs::info(
		"{} v{} loaded | Skyrim runtime v{}",
		SKSE::GetPluginName(),
		SKSE::GetPluginVersion().string("."),
		runtimeVer.string("."));

	DynamicHelmetHair::Settings::Load();
	DynamicHelmetHair::Settings::ApplyFSMPConfigCompatibility();

	if (const auto* messaging = SKSE::GetMessagingInterface()) {
		if (!messaging->RegisterListener(OnSKSEMessage)) {
			logs::error("Failed to register SKSE messaging listener");
			return false;
		}
		logs::info("Registered SKSE messaging listener");
	} else {
		logs::error("SKSE::GetMessagingInterface() returned null");
		return false;
	}

	if (const auto* papyrus = SKSE::GetPapyrusInterface()) {
		if (!papyrus->Register(RegisterPapyrusFunctions)) {
			logs::warn("Failed to register Papyrus functions");
		}
	} else {
		logs::warn("SKSE::GetPapyrusInterface() returned null");
	}

	return true;
}
