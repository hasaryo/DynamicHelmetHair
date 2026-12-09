// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 hasaryo
//
// This file is part of Dynamic Helmet Hair and is licensed under the
// GNU General Public License v3.0 or later with the CommonLibSSE-NG
// Modding Exception. See LICENSE.txt and EXCEPTIONS.md for details.

#pragma once

#include <cstdint>

namespace DynamicHelmetHair::HairSolver
{
	enum class SolveOutcome : std::uint8_t
	{
		kNoHelmetGeometry,
		kAppliedOpenHelmet,
		kAppliedHoodMode,
		kDegradedToHidden
	};

	void InstallHooks();

	// Main-thread tracking: the hair VB/IB pointer swaps and their Release() calls must not race the
	// renderer, which reads TriShape buffer pointers on the main thread.
	void               NoteMainThread() noexcept;
	[[nodiscard]] bool IsOnMainThread() noexcept;  // true while the main thread is still unknown
	void               WarnIfOffMainThread(const char* a_where, RE::FormID a_actorID);

	[[nodiscard]] bool HasActiveDeformation() noexcept;

	void ClearBackupCache();
	void CleanupActor(RE::FormID a_actorID);
	void CleanupAllNPCs(RE::FormID a_playerFormID);

	[[nodiscard]] bool IsCollisionProxyGeometry(RE::BSGeometry* a_geom);
	[[nodiscard]] bool HasHeadBone(RE::BSGeometry* a_geom);
	void               LogStaticHairLayout(RE::BSGeometry* a_geom);

	// a_headgear: the open helmet or hood, or null when only a circlet is fitted. a_circlet: a worn circlet
	// (slot 42 only) to fit as iCircletMode says, or null.
	[[nodiscard]] SolveOutcome ApplyAntiClipping(
		RE::Actor*                                 a_actor,
		RE::TESObjectARMO*                         a_headgear,
		RE::TESObjectARMO*                         a_circlet,
		RE::BSFaceGenNiNode*                       a_faceNode,
		const std::vector<RE::BSDynamicTriShape*>& a_dynamicHairShapes,
		const std::vector<RE::BSGeometry*>&        a_staticHairGeoms,
		bool                                       a_isPreClassifiedHood,
		bool                                       a_forceOpenHelmet,
		bool                                       a_hasBodySlot);

	// Restores every hair shape this actor has deformed, including shapes the engine has since detached.
	void RestoreActorHair(RE::FormID a_actorID);

	void ReapplyIfOverwritten(
		const char*          a_source,
		RE::BSFaceGenNiNode* a_faceNode,
		bool                 a_checkDismember);
}
