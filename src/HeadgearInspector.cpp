// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 hasaryo
//
// This file is part of Dynamic Helmet Hair and is licensed under the
// GNU General Public License v3.0 or later with the CommonLibSSE-NG
// Modding Exception. See LICENSE.txt and EXCEPTIONS.md for details.

#include "HeadgearInspector.h"
#include "HeadgearAppearanceGuard.h"
#include "HairSolver.h"
#include "Settings.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <deque>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace DynamicHelmetHair
{
	namespace
	{
		using Slot = RE::BGSBipedObjectForm::BipedObjectSlot;
		using SlotMask = REX::TEnumSet<Slot, std::uint32_t>;

		constexpr std::uint32_t kHeadSlotMaskBits =
			std::to_underlying(Slot::kHead) |
			std::to_underlying(Slot::kHair) |
			std::to_underlying(Slot::kLongHair) |
			std::to_underlying(Slot::kCirclet);

		std::atomic<bool> g_updatePending{ false };
		std::atomic<bool> g_clearCachePending{ false };

		// Helmet 3D streaming retry constants
		constexpr std::uint32_t kMaxHelmetRetries = 20;
		constexpr double        kRetryIntervalMs = 25.0;

		// Hair-attach wait: on an equip the engine can detach the hair headpart and reattach it seconds later,
		// and no NiNodeUpdateEvent is guaranteed to follow. Poll for the hair instead of relying on that event.
		constexpr std::uint32_t kMaxHairAttachPolls = 50;
		constexpr double        kHairAttachPollIntervalMs = 200.0;

		// NPC performance & throttle constants
		constexpr std::size_t kMaxNPCsPerFrame = 2;
		constexpr double      kMaxNPCFrameBudgetMs = 2.0;
		constexpr std::size_t kMaxNPCQueueSize = 256;
		constexpr double      kNPCMaintenanceIntervalMs = 500.0;
		constexpr double      kNPCDiscoveryIntervalMs = 1500.0;

		// Deferred MCM Helper INI sync after JournalMenu (ESC) closes
		constexpr double                        kMcmSyncDelayMs = 100.0;
		std::atomic<bool>                       g_mcmSyncPending{ false };
		std::chrono::steady_clock::time_point   g_mcmSyncStartTime{};

		// 1-second physics bone transform probe state (sampled in OnVisible post-FSMP, bDebugLogging only)
		struct SmpProbeState
		{
			std::string                           stateLabel;
			std::string                           shapeName;
			std::string                           boneName;
			std::chrono::steady_clock::time_point startTime{};
			std::chrono::steady_clock::time_point lastSampleTime{};
			RE::NiPoint3                          startWorldPos;
			RE::NiPoint3                          startRelHeadPos;
			RE::NiPoint3                          prevRelHeadPos;
			float                                 maxDeltaRelHead{ 0.0f };
			float                                 maxDeltaWorld{ 0.0f };
			std::uint32_t                         frames{ 0 };
			std::uint32_t                         movingFrames{ 0 };
			bool                                  anchored{ false };
		};

		std::mutex        g_smpProbeMutex;
		std::atomic<bool> g_smpProbeActive{ false };
		SmpProbeState     g_smpProbe{};

		struct DismemberBackupRecord
		{
			RE::NiPointer<RE::BSGeometry> geom;
			std::vector<bool>             origPartitionVisible;
			bool                          origUnk98{ false };
		};

		struct ActorTrackState
		{
			bool                                       openHeadgearActive{ false };
			std::vector<RE::NiPointer<RE::BSGeometry>> trackedHairGeoms;
			std::vector<RE::NiPointer<RE::NiAVObject>> unculledNodesByUs;
			std::vector<DismemberBackupRecord>         dismemberBackups;
			std::vector<RE::NiPointer<RE::BSGeometry>> hoodCulledAccessories;

			bool                                  retryActive{ false };
			RE::FormID                            retryHeadgearFormID{ 0 };
			std::uint32_t                         retryAttempts{ 0 };
			std::chrono::steady_clock::time_point lastRetryTime{};

			bool                                  hairWaitActive{ false };
			RE::FormID                            hairWaitHeadgearFormID{ 0 };
			std::uint32_t                         hairWaitPolls{ 0 };
			std::chrono::steady_clock::time_point hairWaitLastPollTime{};

			RE::FormID                            activeHeadgearFormID{ 0 };  // the helmet/hood, or the circlet worn alone
			RE::FormID                            activeCircletFormID{ 0 };   // circlet fitted along with it (iCircletMode)
			std::uint64_t                         activeHeadgear3DFingerprint{ 0 };  // ComputeFitFingerprint of both
			bool                                  headgearHiddenByExternalMod{ false };
		};

		std::mutex                                         g_trackerMutex;
		std::unordered_map<RE::FormID, ActorTrackState>    g_actorTrackers;

		std::mutex                     g_npcQueueMutex;
		std::deque<RE::FormID>         g_npcPendingQueue;
		std::unordered_set<RE::FormID> g_npcPendingSet;

		std::chrono::steady_clock::time_point g_lastNPCMaintenanceTime{};
		std::chrono::steady_clock::time_point g_lastNPCDiscoveryTime{};

		void EnqueueNPCUpdate(RE::FormID a_actorID)
		{
			if (a_actorID == 0 || a_actorID == 0x14) {
				return;
			}
			std::scoped_lock lock(g_npcQueueMutex);
			if (g_npcPendingSet.size() >= kMaxNPCQueueSize || !g_npcPendingSet.insert(a_actorID).second) {
				return;
			}
			g_npcPendingQueue.push_back(a_actorID);
		}

		void ClearNPCQueue()
		{
			std::scoped_lock lock(g_npcQueueMutex);
			g_npcPendingQueue.clear();
			g_npcPendingSet.clear();
		}

		void RecordUnculledNode(ActorTrackState& a_track, RE::NiAVObject* a_node)
		{
			if (!a_node) {
				return;
			}
			for (const auto& existing : a_track.unculledNodesByUs) {
				if (existing.get() == a_node) {
					return;
				}
			}
			a_track.unculledNodesByUs.emplace_back(a_node);
		}

		void RecordDismemberBackup(
			ActorTrackState&                                a_track,
			RE::BSGeometry*                                 a_geom,
			const RE::BSDismemberSkinInstance::RUNTIME_DATA& a_rd)
		{
			if (!a_geom || !a_rd.partitions || a_rd.numPartitions <= 0 || a_rd.numPartitions >= 256) {
				return;
			}
			for (const auto& existing : a_track.dismemberBackups) {
				if (existing.geom.get() == a_geom) {
					return;
				}
			}
			DismemberBackupRecord rec;
			rec.geom.reset(a_geom);
			rec.origUnk98 = a_rd.unk98;
			rec.origPartitionVisible.reserve(static_cast<std::size_t>(a_rd.numPartitions));
			for (std::int32_t i = 0; i < a_rd.numPartitions; ++i) {
				rec.origPartitionVisible.push_back(a_rd.partitions[i].visible);
			}
			a_track.dismemberBackups.push_back(std::move(rec));
		}

		void ClearUnhiddenRecords(ActorTrackState& a_track) noexcept
		{
			a_track.unculledNodesByUs.clear();
			a_track.dismemberBackups.clear();
		}

		void RecordHoodCulledAccessory(ActorTrackState& a_track, RE::BSGeometry* a_geom)
		{
			if (!a_geom) {
				return;
			}
			for (const auto& existing : a_track.hoodCulledAccessories) {
				if (existing.get() == a_geom) {
					return;
				}
			}
			a_track.hoodCulledAccessories.emplace_back(a_geom);
		}

		void RestoreHoodCulledAccessories(ActorTrackState& a_track)
		{
			std::uint32_t restored = 0;
			for (const auto& geomPtr : a_track.hoodCulledAccessories) {
				if (geomPtr && geomPtr->GetAppCulled()) {
					geomPtr->SetAppCulled(false);
					++restored;
				}
			}
			if (restored > 0 && Settings::IsDebugLogging()) {
				logs::info("  [HoodMode] Restored {} culled hair accessory shape(s)", restored);
			}
			a_track.hoodCulledAccessories.clear();
		}

		void ClearHoodCulledAccessories(ActorTrackState& a_track) noexcept
		{
			a_track.hoodCulledAccessories.clear();
		}

		void CollectSceneObjects(RE::NiAVObject* a_object, std::unordered_set<const RE::NiAVObject*>& a_out, std::uint32_t a_depth = 0)
		{
			if (!a_object || a_depth > 128 || !a_out.insert(a_object).second) {
				return;
			}
			if (auto* node = a_object->AsNode()) {
				for (const auto& child : node->GetChildren()) {
					CollectSceneObjects(child.get(), a_out, a_depth + 1);
				}
			}
		}

		// Drops the records of hair objects that are no longer part of the actor's 3D. Other mods can rebuild an actor's
		// 3D every few seconds while the helmet stays on; each rebuild brings new hair objects, and the records of the old
		// ones (with their references) piled up until the helmet came off, keeping every old hair mesh and its GPU buffers
		// alive. Call with the hair geometries found in the current 3D.
		std::size_t PruneDetachedHairRecords(
			ActorTrackState&                    a_track,
			RE::Actor*                          a_actor,
			const std::vector<RE::BSGeometry*>& a_currentHairGeoms)
		{
			if (!a_actor || a_currentHairGeoms.empty() ||
			    (a_track.unculledNodesByUs.empty() && a_track.dismemberBackups.empty() && a_track.hoodCulledAccessories.empty())) {
				return 0;
			}

			// Usually every record is one of the current hair geometries or a parent of one (see UnhideHairGeometry).
			std::unordered_set<const RE::NiAVObject*> current;
			for (auto* geom : a_currentHairGeoms) {
				int depth = 0;
				for (const RE::NiAVObject* obj = geom; obj && depth < 6; obj = obj->parent, ++depth) {
					current.insert(obj);
				}
			}
			const bool allCurrent =
				std::ranges::all_of(a_track.unculledNodesByUs, [&](const auto& a_ptr) { return current.contains(a_ptr.get()); }) &&
				std::ranges::all_of(a_track.dismemberBackups, [&](const auto& a_rec) { return current.contains(a_rec.geom.get()); }) &&
				std::ranges::all_of(a_track.hoodCulledAccessories, [&](const auto& a_ptr) { return current.contains(a_ptr.get()); });
			if (allCurrent) {
				return 0;
			}

			// Otherwise keep whatever is still attached anywhere in the actor's 3D; only the rest is gone for good.
			std::unordered_set<const RE::NiAVObject*> attached;
			auto* root3P = a_actor->Get3D(false);
			auto* root1P = a_actor->Get3D(true);
			CollectSceneObjects(root3P, attached);
			if (root1P != root3P) {
				CollectSceneObjects(root1P, attached);
			}
			if (attached.empty()) {
				return 0;
			}

			std::size_t pruned = 0;
			pruned += std::erase_if(a_track.unculledNodesByUs, [&](const auto& a_ptr) { return !attached.contains(a_ptr.get()); });
			pruned += std::erase_if(a_track.dismemberBackups, [&](const auto& a_rec) { return !attached.contains(a_rec.geom.get()); });
			pruned += std::erase_if(a_track.hoodCulledAccessories, [&](const auto& a_ptr) { return !attached.contains(a_ptr.get()); });
			return pruned;
		}

		bool ShouldKeepCulledAsHoodAccessory(RE::BSGeometry* a_geom, bool a_inHoodMode)
		{
			return a_inHoodMode && a_geom && !HairSolver::HasHeadBone(a_geom);
		}

		void ClearTrackedHairGeoms(ActorTrackState& a_track) noexcept
		{
			a_track.openHeadgearActive = false;
			a_track.trackedHairGeoms.clear();
		}

		void CancelHelmetRetry(ActorTrackState& a_track) noexcept
		{
			a_track.retryActive = false;
			a_track.retryHeadgearFormID = 0;
			a_track.retryAttempts = 0;
		}

		// Returns the number of polls already made if a wait was running, so callers can log the outcome.
		std::uint32_t CancelHairAttachWait(ActorTrackState& a_track) noexcept
		{
			const std::uint32_t polls = a_track.hairWaitActive ? a_track.hairWaitPolls : 0;
			a_track.hairWaitActive = false;
			a_track.hairWaitHeadgearFormID = 0;
			a_track.hairWaitPolls = 0;
			return polls;
		}

		// Starts a wait for this headgear; returns false if one is already running for it, so polling from
		// the tick does not reset its own counter.
		bool ArmHairAttachWait(ActorTrackState& a_track, RE::FormID a_headgearFormID) noexcept
		{
			if (a_track.hairWaitActive && a_track.hairWaitHeadgearFormID == a_headgearFormID) {
				return false;
			}
			a_track.hairWaitActive = true;
			a_track.hairWaitHeadgearFormID = a_headgearFormID;
			a_track.hairWaitPolls = 0;
			a_track.hairWaitLastPollTime = std::chrono::steady_clock::now();
			return true;
		}

		struct Headgear3DFingerprint
		{
			std::uint64_t hash{ 0 };
			bool          hasVisibleClone{ false };
		};

		Headgear3DFingerprint ComputeHeadgear3DFingerprint(RE::Actor* a_actor, RE::TESObjectARMO* a_headgear)
		{
			Headgear3DFingerprint result;
			if (!a_actor || !a_headgear) {
				return result;
			}

			const auto& biped = a_actor->GetBiped(false);
			if (!biped) {
				return result;
			}

			std::uint64_t hash = 0xcbf29ce484222325ULL;
			auto mix = [&](std::uint64_t a_val) {
				hash ^= a_val;
				hash *= 0x100000001b3ULL;
			};

			for (std::uint32_t i = 0; i < RE::BIPED_OBJECTS::kEditorTotal; ++i) {
				const auto& bipObj = biped->objects[i];
				if (bipObj.item != a_headgear) {
					continue;
				}
				auto*      clone = bipObj.partClone.get();
				const bool visible = (clone != nullptr) && !clone->GetAppCulled();
				if (visible) {
					result.hasVisibleClone = true;
				}
				mix(i);
				mix(reinterpret_cast<std::uintptr_t>(bipObj.addon));
				mix(reinterpret_cast<std::uintptr_t>(clone));
				mix(static_cast<std::uint64_t>(visible));
			}

			result.hash = hash;
			return result;
		}

		// Fingerprint of the 3D a hair fit was built from: the helmet or hood and, when fitted too, the circlet.
		std::uint64_t ComputeFitFingerprint(RE::Actor* a_actor, RE::TESObjectARMO* a_headgear, RE::TESObjectARMO* a_circlet)
		{
			if (!a_headgear) {
				a_headgear = a_circlet;
				a_circlet = nullptr;
			}
			std::uint64_t hash = ComputeHeadgear3DFingerprint(a_actor, a_headgear).hash;
			if (a_circlet && a_circlet != a_headgear) {
				hash ^= ComputeHeadgear3DFingerprint(a_actor, a_circlet).hash * 0x9E3779B97F4A7C15ULL;
			}
			return hash;
		}

		std::uint64_t ComputeTrackedFitFingerprint(RE::Actor* a_actor, RE::TESObjectARMO* a_gear, RE::FormID a_circletID)
		{
			auto* circlet = a_circletID != 0 ? RE::TESForm::LookupByID<RE::TESObjectARMO>(a_circletID) : nullptr;
			return ComputeFitFingerprint(a_actor, a_gear, circlet);
		}

		struct ArmorHeadClassification
		{
			SlotMask                        armoMask;
			SlotMask                        armaUnionMask;
			SlotMask                        combinedMask;
			std::vector<RE::TESObjectARMA*> matchingAddons;
			bool                            hasAnyHeadSlot{ false };
			bool                            hasHeadSlot{ false };
			bool                            hasBodySlot{ false };
			bool                            hasLongHairSlot{ false };
			bool                            isWig{ false };
			bool                            isForceShow{ false };
			bool                            isPreHood{ false };
			bool                            isExcludedHeadgear{ false };
			bool                            isActiveHeadgear{ false };
			bool                            isCirclet{ false };  // slot 42 only: vanilla leaves hair drawn under it
		};

		bool HeadgearAppearanceReplaced(RE::Actor* actor, RE::TESObjectARMO* armor)
		{
			if (!actor || !armor) return false;
			const auto& biped = actor->GetBiped(false);
			if (!biped) return false;
			return Compatibility::AppearanceReplaced(biped->objects, armor,
				[armor](const RE::TESObjectARMA* addon) {
					return std::find(armor->armorAddons.begin(), armor->armorAddons.end(), addon) != armor->armorAddons.end();
				});
		}

		struct CurrentHeadgearState
		{
			bool                            hasHiddenHairHeadgear{ false };
			RE::TESObjectARMO*              activeHeadgear{ nullptr };
			RE::TESObjectARMO*              circlet{ nullptr };  // set only when iCircletMode is not 0
			bool                            isPreHood{ false };
			bool                            isForceOpen{ false };
			bool                            hasBodySlot{ false };
			std::vector<RE::TESObjectARMO*> wornHeadArmors;
			std::vector<RE::TESObjectARMO*> wornWigArmors;
		};

		// The armor the hair fit is tracked under: the helmet or hood, else a circlet worn on its own.
		RE::TESObjectARMO* FitGearOf(const CurrentHeadgearState& a_state) noexcept
		{
			return a_state.activeHeadgear ? a_state.activeHeadgear : a_state.circlet;
		}

		const char* SafeStr(const char* a_str)
		{
			return (a_str && a_str[0] != '\0') ? a_str : "<unnamed>";
		}

		bool ContainsCaseInsensitive(std::string_view a_haystack, std::string_view a_needle)
		{
			if (a_needle.empty() || a_haystack.size() < a_needle.size()) {
				return false;
			}
			const auto it = std::search(
				a_haystack.begin(),
				a_haystack.end(),
				a_needle.begin(),
				a_needle.end(),
				[](char a_c1, char a_c2) {
					return std::tolower(static_cast<unsigned char>(a_c1)) ==
					       std::tolower(static_cast<unsigned char>(a_c2));
				});
			return it != a_haystack.end();
		}

		bool HasHairDismemberSlot(RE::BSGeometry* a_geom)
		{
			if (!a_geom) {
				return false;
			}
			auto* skinInst = a_geom->GetGeometryRuntimeData().skinInstance.get();
			auto* dismember = netimmerse_cast<RE::BSDismemberSkinInstance*>(skinInst);
			if (!dismember) {
				return false;
			}
			const auto& rd = dismember->GetRuntimeData();
			if (!rd.partitions || rd.numPartitions <= 0 || rd.numPartitions >= 256) {
				return false;
			}
			for (std::int32_t i = 0; i < rd.numPartitions; ++i) {
				const std::uint16_t slot = rd.partitions[i].slot;
				if (slot == 31 || slot == 41 || slot == 131 || slot == 141) {
					return true;
				}
			}
			return false;
		}

		std::string FormatDismemberSlots(RE::BSGeometry* a_geom)
		{
			if (!a_geom) {
				return "none";
			}
			auto* skinInst = a_geom->GetGeometryRuntimeData().skinInstance.get();
			auto* dismember = netimmerse_cast<RE::BSDismemberSkinInstance*>(skinInst);
			if (!dismember) {
				return "none";
			}
			const auto& rd = dismember->GetRuntimeData();
			if (!rd.partitions || rd.numPartitions <= 0 || rd.numPartitions >= 256) {
				return "none";
			}
			std::string out;
			for (std::int32_t i = 0; i < rd.numPartitions; ++i) {
				if (i > 0) {
					out += ", ";
				}
				out += std::format("{}(vis={})", rd.partitions[i].slot, rd.partitions[i].visible ? 1 : 0);
			}
			return out;
		}

		std::string FormatExtraDataNames(const RE::NiObjectNET* a_obj, bool* a_outHasHdt = nullptr)
		{
			if (a_outHasHdt) {
				*a_outHasHdt = false;
			}
			if (!a_obj) {
				return "none";
			}
			const std::uint16_t count = a_obj->GetExtraDataSize();
			if (count == 0) {
				return "none";
			}
			std::string out;
			for (std::uint16_t i = 0; i < count; ++i) {
				auto* ed = a_obj->GetExtraDataAt(i);
				if (!ed) {
					continue;
				}
				if (!out.empty()) {
					out += ", ";
				}
				const char* edName = SafeStr(ed->GetName().c_str());
				if (a_outHasHdt && ContainsCaseInsensitive(edName, "HDT")) {
					*a_outHasHdt = true;
				}
				if (auto* strEd = netimmerse_cast<RE::NiStringExtraData*>(ed)) {
					const char* val = (strEd->value && strEd->value[0] != '\0') ? strEd->value : "<empty>";
					if (a_outHasHdt && ContainsCaseInsensitive(val, "HDT")) {
						*a_outHasHdt = true;
					}
					out += std::format("{}='{}'", edName, val);
				} else {
					out += edName;
				}
			}
			return out.empty() ? "none" : out;
		}

		bool IsTrackedPauseMenu(const RE::BSFixedString& a_menuName) noexcept
		{
			return a_menuName == RE::InventoryMenu::MENU_NAME ||
			       a_menuName == RE::Console::MENU_NAME ||
			       a_menuName == RE::FavoritesMenu::MENU_NAME ||
			       a_menuName == RE::TweenMenu::MENU_NAME ||
			       a_menuName == RE::ContainerMenu::MENU_NAME ||
			       a_menuName == RE::BarterMenu::MENU_NAME ||
			       a_menuName == RE::MagicMenu::MENU_NAME ||
			       a_menuName == RE::RaceSexMenu::MENU_NAME;
		}

		std::string FormatHeadSlots(SlotMask a_mask)
		{
			std::string result = "[";
			bool        first = true;

			auto appendIf = [&](Slot a_slot, const char* a_label) {
				if (a_mask.any(a_slot)) {
					if (!first) {
						result += ", ";
					}
					result += a_label;
					first = false;
				}
			};

			appendIf(Slot::kHead, "kHead(30)");
			appendIf(Slot::kHair, "kHair(31)");
			appendIf(Slot::kBody, "kBody(32)");
			appendIf(Slot::kLongHair, "kLongHair(41)");
			appendIf(Slot::kCirclet, "kCirclet(42)");

			if (first) {
				result += "none";
			}
			result += std::format("] (mask=0x{:08X})", a_mask.underlying());
			return result;
		}

		bool HasAnySubstring(std::string_view a_text, std::span<const std::string_view> a_needles)
		{
			if (a_text.empty()) {
				return false;
			}
			for (const auto needle : a_needles) {
				if (ContainsCaseInsensitive(a_text, needle)) {
					return true;
				}
			}
			return false;
		}

		std::string_view GetArmorEditorID(const RE::TESObjectARMO* a_armor)
		{
			if (!a_armor) {
				return {};
			}
			if (const char* rawEdid = a_armor->GetFormEditorID(); rawEdid && rawEdid[0] != '\0') {
				return rawEdid;
			}

			using GetFormEditorIDFn = const char* (*)(std::uint32_t);
			static const auto po3GetFormEditorID = []() -> GetFormEditorIDFn {
				if (const HMODULE mod = ::GetModuleHandleA("po3_Tweaks")) {
					return reinterpret_cast<GetFormEditorIDFn>(::GetProcAddress(mod, "GetFormEditorID"));
				}
				return nullptr;
			}();

			if (po3GetFormEditorID) {
				if (const char* po3Edid = po3GetFormEditorID(a_armor->GetFormID()); po3Edid && po3Edid[0] != '\0') {
					return po3Edid;
				}
			}
			return {};
		}

		bool IsWigArmor(const RE::TESObjectARMO* a_armor, RE::TESRace* a_race)
		{
			if (!a_armor) {
				return false;
			}

			const char*            rawName = a_armor->GetName();
			const std::string_view name = rawName ? rawName : "";
			const std::string_view edid = GetArmorEditorID(a_armor);

			if (Settings::MatchesForceHideHair(name, edid) || Settings::MatchesForceShowHair(name, edid)) {
				return false;
			}

			auto matchesWigText = [](std::string_view a_text) {
				if (a_text.empty()) {
					return false;
				}
				if (ContainsCaseInsensitive(a_text, "wig") && !ContainsCaseInsensitive(a_text, "twig")) {
					return true;
				}
				return Settings::MatchesCustomWigToken(a_text);
			};

			const std::uint32_t numKw = a_armor->GetNumKeywords();
			for (std::uint32_t i = 0; i < numKw; ++i) {
				const auto kw = a_armor->GetKeywordAt(i);
				if (kw && *kw && !(*kw)->formEditorID.empty()) {
					if (matchesWigText((*kw)->formEditorID.c_str())) {
						return true;
					}
				}
			}

			if (matchesWigText(name) || matchesWigText(edid)) {
				return true;
			}

			for (const auto* arma : a_armor->armorAddons) {
				if (!arma || (a_race && !arma->IsValidRace(a_race))) {
					continue;
				}
				const char* mPath = arma->bipedModels[RE::SEXES::kMale].GetModel();
				const char* fPath = arma->bipedModels[RE::SEXES::kFemale].GetModel();
				if ((mPath && matchesWigText(mPath)) || (fPath && matchesWigText(fPath))) {
					return true;
				}
			}

			return false;
		}

		ArmorHeadClassification ClassifyArmorHeadSlots(const RE::TESObjectARMO* a_armor, RE::TESRace* a_race)
		{
			ArmorHeadClassification info;
			if (!a_armor) {
				return info;
			}

			info.armoMask = a_armor->GetSlotMask();
			for (auto* arma : a_armor->armorAddons) {
				if (arma && (!a_race || arma->IsValidRace(a_race))) {
					info.matchingAddons.push_back(arma);
					info.armaUnionMask.set(arma->GetSlotMask().get());
				}
			}

			info.combinedMask = info.armoMask;
			info.combinedMask.set(info.armaUnionMask.get());

			info.hasAnyHeadSlot = (info.combinedMask.underlying() & kHeadSlotMaskBits) != 0;
			info.hasHeadSlot = info.combinedMask.any(Slot::kHead);
			info.hasBodySlot = info.combinedMask.any(Slot::kBody);
			info.hasLongHairSlot = info.combinedMask.any(Slot::kLongHair);
			info.isWig = IsWigArmor(a_armor, a_race);
			if (info.isWig) {
				return info;
			}

			const bool hasHairOrLongHair =
				info.combinedMask.any(Slot::kHair) || info.hasLongHairSlot;

			const char*            rawName = a_armor->GetName();
			const std::string_view name = rawName ? rawName : "";
			const std::string_view edid = GetArmorEditorID(a_armor);

			const bool isForceHide = Settings::MatchesForceHideHair(name, edid);
			const bool isForceShow = !isForceHide && Settings::MatchesForceShowHair(name, edid);
			const bool isHiddenBySlotOrForce = info.hasHeadSlot || isForceHide;

			constexpr std::array<std::string_view, 6> kHoodKeywords{
				"hood", "cowl", "robe", "cloak", "shroud", "mantle"
			};
			constexpr std::array<std::string_view, 7> kHelmetOverrideKeywords{
				"helmet", "helm", "hat", "cap", "circlet", "crown", "tiara"
			};

			bool isPreHood = false;
			if (!isHiddenBySlotOrForce && !isForceShow && hasHairOrLongHair) {
				if (info.hasBodySlot) {
					isPreHood = true;
				} else if (!HasAnySubstring(name, kHelmetOverrideKeywords)) {
					if (HasAnySubstring(name, kHoodKeywords) || HasAnySubstring(edid, kHoodKeywords)) {
						isPreHood = true;
					} else {
						for (const auto* arma : info.matchingAddons) {
							if (!arma) {
								continue;
							}
							const char* mPath = arma->bipedModels[RE::SEXES::kMale].GetModel();
							const char* fPath = arma->bipedModels[RE::SEXES::kFemale].GetModel();
							if ((mPath && HasAnySubstring(mPath, kHoodKeywords)) ||
							    (fPath && HasAnySubstring(fPath, kHoodKeywords))) {
								isPreHood = true;
								break;
							}
						}
					}
				}
			}

			const std::int32_t hoodMode = Settings::GetHoodHairMode();
			info.isForceShow = isForceShow;
			info.isPreHood = isPreHood;
			info.isExcludedHeadgear = isHiddenBySlotOrForce || (isPreHood && hoodMode == 0);
			info.isActiveHeadgear = !info.isExcludedHeadgear && hasHairOrLongHair;
			info.isCirclet = !isForceHide && !hasHairOrLongHair && !info.hasHeadSlot && !info.hasBodySlot &&
			                 info.combinedMask.any(Slot::kCirclet);
			return info;
		}

		CurrentHeadgearState FindCurrentHeadgearState(RE::Actor* a_actor)
		{
			CurrentHeadgearState state;
			if (!a_actor) {
				return state;
			}

			auto*                                        race = a_actor->GetRace();
			std::unordered_set<const RE::TESObjectARMO*> seen;
			const bool                                   fitCirclets = Settings::GetCircletMode() != 0;

			constexpr std::array<Slot, 4> kHeadSlots{
				Slot::kHead,
				Slot::kHair,
				Slot::kLongHair,
				Slot::kCirclet
			};

			for (const auto slot : kHeadSlots) {
				auto* worn = a_actor->GetWornArmor(slot);
				if (!worn || !seen.insert(worn).second) {
					continue;
				}

				const auto cls = ClassifyArmorHeadSlots(worn, race);
				if (cls.isWig) {
					state.wornWigArmors.push_back(worn);
					continue;
				}

				state.wornHeadArmors.push_back(worn);
				if (cls.isExcludedHeadgear) {
					state.hasHiddenHairHeadgear = true;
				} else if (cls.isActiveHeadgear && !state.activeHeadgear) {
					state.activeHeadgear = worn;
					state.isPreHood = cls.isPreHood;
					state.isForceOpen = cls.isForceShow;
					state.hasBodySlot = cls.hasBodySlot;
				} else if (cls.isCirclet && fitCirclets && !state.circlet && !HeadgearAppearanceReplaced(a_actor, worn)) {
					// A transmogged circlet shows another model under its identity: leave it vanilla.
					state.circlet = worn;
				}
			}

			if (const auto& biped = a_actor->GetBiped(false)) {
				for (std::uint32_t i = 0; i < RE::BIPED_OBJECTS::kEditorTotal; ++i) {
					auto* item = biped->objects[i].item;
					if (!item) {
						continue;
					}
					auto* armo = item->As<RE::TESObjectARMO>();
					if (!armo || seen.contains(armo)) {
						continue;
					}
					if (IsWigArmor(armo, race)) {
						seen.insert(armo);
						state.wornWigArmors.push_back(armo);
					}
				}
			}

			return state;
		}

		struct HairDiscoveryResult
		{
			std::vector<RE::BSGeometry*>        allGeoms;
			std::vector<RE::BSDynamicTriShape*> dynamicShapes;
			std::vector<RE::BSGeometry*>        staticGeoms;
			std::uint32_t                       skippedProxies{ 0 };
		};

		HairDiscoveryResult CollectActorHairGeometries(
			RE::Actor*                             a_actor,
			RE::BSFaceGenNiNode*                   a_faceNode,
			const std::vector<RE::TESObjectARMO*>& a_wornHeadArmors,
			const std::vector<RE::TESObjectARMO*>& a_wornWigArmors)
		{
			HairDiscoveryResult                         result;
			std::unordered_set<const RE::BSGeometry*>   seen;
			std::unordered_set<std::string>             hairPartNames;
			std::unordered_set<const RE::TESForm*>      wornArmorSet(a_wornHeadArmors.begin(), a_wornHeadArmors.end());

			if (!a_actor) {
				return result;
			}

			auto tryAddGeom = [&](RE::BSGeometry* a_geom) {
				if (!a_geom || !seen.insert(a_geom).second) {
					return;
				}
				if (HairSolver::IsCollisionProxyGeometry(a_geom)) {
					++result.skippedProxies;
					if (Settings::IsDebugLogging()) {
						logs::info(
							"  [HairDiscovery] Skipping collision proxy '{}' (shaderProp={})",
							SafeStr(a_geom->name.c_str()),
							a_geom->GetGeometryRuntimeData().shaderProperty.get() != nullptr);
					}
					return;
				}

				result.allGeoms.push_back(a_geom);
				if (auto* dyn = a_geom->AsDynamicTriShape()) {
					result.dynamicShapes.push_back(dyn);
				} else {
					result.staticGeoms.push_back(a_geom);
				}
			};

			const auto& curBiped = a_actor->GetCurrentBiped();
			const auto& thirdBiped = a_actor->GetBiped(false);

			if (!a_wornWigArmors.empty()) {
				std::unordered_set<const RE::TESForm*> wornWigSet(a_wornWigArmors.begin(), a_wornWigArmors.end());
				auto                                   scanWigBiped = [&](const RE::BSTSmartPointer<RE::BipedAnim>& a_biped) {
					if (!a_biped) {
						return;
					}
					for (std::uint32_t i = 0; i < RE::BIPED_OBJECTS::kEditorTotal; ++i) {
						const auto& bipObj = a_biped->objects[i];
						if (!bipObj.partClone || !bipObj.item || !wornWigSet.contains(bipObj.item)) {
							continue;
						}
						RE::BSVisit::TraverseScenegraphGeometries(bipObj.partClone.get(), [&](RE::BSGeometry* a_geom) {
							tryAddGeom(a_geom);
							return RE::BSVisit::BSVisitControl::kContinue;
						});
					}
				};
				scanWigBiped(curBiped);
				if (thirdBiped.get() != curBiped.get()) {
					scanWigBiped(thirdBiped);
				}
				if (!result.allGeoms.empty()) {
					return result;
				}
			}

			auto addPartAndExtras = [&](RE::BGSHeadPart* a_part) {
				if (!a_part) {
					return;
				}
				if (!a_part->formEditorID.empty()) {
					hairPartNames.emplace(a_part->formEditorID.c_str());
				}
				for (auto* extra : a_part->extraParts) {
					if (extra && !extra->formEditorID.empty()) {
						hairPartNames.emplace(extra->formEditorID.c_str());
					}
				}
			};

			if (auto* npc = a_actor->GetActorBase()) {
				addPartAndExtras(npc->GetCurrentHeadPartByType(RE::BGSHeadPart::HeadPartType::kHair));
				addPartAndExtras(npc->GetHeadPartByType(RE::BGSHeadPart::HeadPartType::kHair));

				if (npc->headParts && npc->numHeadParts > 0) {
					const int count = static_cast<int>(npc->numHeadParts);
					for (int i = 0; i < count; ++i) {
						auto* part = npc->headParts[i];
						if (part && part->type == RE::BGSHeadPart::HeadPartType::kHair) {
							addPartAndExtras(part);
						}
					}
				}

				if (npc->HasOverlays()) {
					auto*               overlays = npc->GetBaseOverlays();
					const std::uint32_t overlayCount = npc->GetNumBaseOverlays();
					if (overlays) {
						for (std::uint32_t i = 0; i < overlayCount; ++i) {
							auto* part = overlays[i];
							if (part && part->type == RE::BGSHeadPart::HeadPartType::kHair) {
								addPartAndExtras(part);
							}
						}
					}
				}
			}

			// Source A: Entire subtree of BSFaceGenNiNodeSkinned
			if (a_faceNode) {
				for (const auto& partName : hairPartNames) {
					if (auto* obj = a_faceNode->GetObjectByName(partName)) {
						if (auto* geom = obj->AsGeometry()) {
							tryAddGeom(geom);
						} else if (auto* node = obj->AsNode()) {
							RE::BSVisit::TraverseScenegraphGeometries(node, [&](RE::BSGeometry* a_geom) {
								tryAddGeom(a_geom);
								return RE::BSVisit::BSVisitControl::kContinue;
							});
						}
					}
				}

				RE::BSVisit::TraverseScenegraphGeometries(a_faceNode, [&](RE::BSGeometry* a_geom) {
					if (!a_geom || seen.contains(a_geom)) {
						return RE::BSVisit::BSVisitControl::kContinue;
					}
					const std::string gName = SafeStr(a_geom->name.c_str());
					if (HasHairDismemberSlot(a_geom) || hairPartNames.contains(gName)) {
						tryAddGeom(a_geom);
					}
					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}

			// Source B: BipedAnim kHair(1) and kLongHair(11) slots (excluding worn headgear armor)
			auto scanBiped = [&](const RE::BSTSmartPointer<RE::BipedAnim>& a_biped) {
				if (!a_biped) {
					return;
				}
				constexpr std::array<RE::BIPED_OBJECT, 2> kHairBipSlots{
					RE::BIPED_OBJECTS::kHair,
					RE::BIPED_OBJECTS::kLongHair
				};
				for (const auto bipIdx : kHairBipSlots) {
					const auto& bipObj = a_biped->objects[bipIdx];
					if (!bipObj.partClone) {
						continue;
					}
					if (bipObj.item && wornArmorSet.contains(bipObj.item)) {
						continue;
					}

					RE::BSVisit::TraverseScenegraphGeometries(bipObj.partClone.get(), [&](RE::BSGeometry* a_geom) {
						if (!a_geom || seen.contains(a_geom)) {
							return RE::BSVisit::BSVisitControl::kContinue;
						}
						const std::string gName = SafeStr(a_geom->name.c_str());
						if (HasHairDismemberSlot(a_geom) || !bipObj.item || hairPartNames.contains(gName)) {
							tryAddGeom(a_geom);
						}
						return RE::BSVisit::BSVisitControl::kContinue;
					});
				}
			};

			scanBiped(curBiped);
			if (thirdBiped.get() != curBiped.get()) {
				scanBiped(thirdBiped);
			}

			return result;
		}

		bool IsEligibleNPC(RE::Actor* a_actor, RE::PlayerCharacter* a_player, bool a_checkDistance = true)
		{
			if (!Settings::IsEnabled() || !Settings::IsEnableNPCs() || !a_actor || a_actor->IsPlayerRef()) {
				return false;
			}
			if (a_actor->IsDisabled() || a_actor->IsDeleted() || a_actor->IsDead()) {
				return false;
			}
			if (Settings::IsFollowersOnly() && !a_actor->IsPlayerTeammate()) {
				return false;
			}
			if (!a_actor->Get3D(false) || !a_actor->GetFaceNodeSkinned() || !a_actor->GetActorBase()) {
				return false;
			}
			auto* race = a_actor->GetRace();
			if (!race || !race->data.flags.any(RE::RACE_DATA::Flag::kFaceGenHead)) {
				return false;
			}
			if (a_checkDistance && a_player) {
				const float maxDist = Settings::GetMaxNPCDistance();
				if ((a_actor->GetPosition() - a_player->GetPosition()).SqrLength() > maxDist * maxDist) {
					return false;
				}
			}
			return true;
		}

		void DumpScenegraphRecursive(RE::NiAVObject* a_obj, int a_depth)
		{
			if (!a_obj || a_depth > 8) {
				return;
			}

			const std::string indent(static_cast<std::size_t>(a_depth) * 2, ' ');
			const auto*       rtti = a_obj->GetRTTI();
			const char*       rttiName = rtti ? rtti->GetName() : "<null>";
			const std::string extraStr = FormatExtraDataNames(a_obj);

			if (auto* geom = a_obj->AsGeometry()) {
				logs::info(
					"    {}[{}] '{}' culled={} dyn={} tri={} shader={} dismember=[{}] extra=[{}]",
					indent,
					rttiName,
					SafeStr(geom->name.c_str()),
					geom->GetAppCulled(),
					geom->AsDynamicTriShape() != nullptr,
					geom->AsTriShape() != nullptr,
					geom->GetGeometryRuntimeData().shaderProperty.get() != nullptr,
					FormatDismemberSlots(geom),
					extraStr);
			} else {
				logs::info(
					"    {}[{}] '{}' culled={} extra=[{}]",
					indent,
					rttiName,
					SafeStr(a_obj->name.c_str()),
					a_obj->GetAppCulled(),
					extraStr);
			}

			if (auto* node = a_obj->AsNode()) {
				for (const auto& child : node->GetChildren()) {
					if (child) {
						DumpScenegraphRecursive(child.get(), a_depth + 1);
					}
				}
			}
		}

		void DumpPlayerHairDiagnostics(RE::PlayerCharacter* a_player, RE::BSFaceGenNiNode* a_faceNode)
		{
			if (!a_player) {
				return;
			}

			logs::info("  [HairDump] === Full Player Hair/Headgear Dump (hairGeoms=0) ===");

			if (auto* npc = a_player->GetActorBase()) {
				auto* curHair = npc->GetCurrentHeadPartByType(RE::BGSHeadPart::HeadPartType::kHair);
				auto* baseHair = npc->GetHeadPartByType(RE::BGSHeadPart::HeadPartType::kHair);
				logs::info(
					"  [HairDump] TESNPC='{}' (0x{:08X}) curHair='{}' baseHair='{}' numHeadParts={}",
					SafeStr(npc->GetName()),
					npc->GetFormID(),
					curHair ? SafeStr(curHair->formEditorID.c_str()) : "<null>",
					baseHair ? SafeStr(baseHair->formEditorID.c_str()) : "<null>",
					npc->numHeadParts);

				if (npc->headParts && npc->numHeadParts > 0) {
					const int count = static_cast<int>(npc->numHeadParts);
					for (int i = 0; i < count; ++i) {
						auto* part = npc->headParts[i];
						if (!part) {
							continue;
						}
						logs::info(
							"    headPart[{}] type={} edid='{}' (0x{:08X}) isExtra={} model='{}' extraParts={}",
							i,
							static_cast<std::uint32_t>(part->type.get()),
							SafeStr(part->formEditorID.c_str()),
							part->GetFormID(),
							part->IsExtraPart(),
							SafeStr(part->GetModel()),
							part->extraParts.size());
						for (auto* ep : part->extraParts) {
							if (ep) {
								logs::info(
									"      extraPart edid='{}' (0x{:08X}) model='{}'",
									SafeStr(ep->formEditorID.c_str()),
									ep->GetFormID(),
									SafeStr(ep->GetModel()));
							}
						}
					}
				}
			}

			if (a_faceNode) {
				logs::info("  [HairDump] BSFaceGenNiNodeSkinned subtree:");
				DumpScenegraphRecursive(a_faceNode, 0);
			} else {
				logs::info("  [HairDump] BSFaceGenNiNodeSkinned = <null>");
			}

			const auto& biped = a_player->GetCurrentBiped();
			if (biped) {
				logs::info("  [HairDump] BipedAnim head slots:");
				constexpr std::array<std::pair<RE::BIPED_OBJECT, const char*>, 4> kHeadBip{ {
					{ RE::BIPED_OBJECTS::kHead, "kHead(0)" },
					{ RE::BIPED_OBJECTS::kHair, "kHair(1)" },
					{ RE::BIPED_OBJECTS::kLongHair, "kLongHair(11)" },
					{ RE::BIPED_OBJECTS::kCirclet, "kCirclet(12)" }
				} };
				for (const auto& [idx, label] : kHeadBip) {
					const auto& obj = biped->objects[idx];
					logs::info(
						"    {} item='{}' (0x{:08X}) partClone={}",
						label,
						obj.item ? SafeStr(obj.item->GetName()) : "<null>",
						obj.item ? obj.item->GetFormID() : 0,
						obj.partClone != nullptr);
					if (obj.partClone) {
						DumpScenegraphRecursive(obj.partClone.get(), 1);
					}
				}

				logs::info("  [HairDump] BipedAnim other slots with partClone:");
				for (std::uint32_t i = 0; i < RE::BIPED_OBJECTS::kEditorTotal; ++i) {
					if (i == RE::BIPED_OBJECTS::kHead || i == RE::BIPED_OBJECTS::kHair ||
					    i == RE::BIPED_OBJECTS::kLongHair || i == RE::BIPED_OBJECTS::kCirclet) {
						continue;
					}
					const auto& obj = biped->objects[i];
					if (obj.partClone) {
						logs::info(
							"    slot[{}] item='{}' (0x{:08X}) clone='{}'",
							i,
							obj.item ? SafeStr(obj.item->GetName()) : "<null>",
							obj.item ? obj.item->GetFormID() : 0,
							SafeStr(obj.partClone->name.c_str()));
					}
				}
			}

			logs::info("  [HairDump] === End Dump ===");
		}

		bool IsPhysicsBoneName(std::string_view a_name)
		{
			if (a_name.empty()) {
				return false;
			}
			// FSMP auto-renamed hair bones look like "hdtSSEPhysics_AutoRename_Head_00000001 ..."
			if (ContainsCaseInsensitive(a_name, "hdt")) {
				return true;
			}
			return !ContainsCaseInsensitive(a_name, "Head") &&
			       !ContainsCaseInsensitive(a_name, "Neck") &&
			       !ContainsCaseInsensitive(a_name, "Spine") &&
			       !ContainsCaseInsensitive(a_name, "Clavicle") &&
			       !ContainsCaseInsensitive(a_name, "Root") &&
			       !ContainsCaseInsensitive(a_name, "Pelvis") &&
			       !ContainsCaseInsensitive(a_name, "COM") &&
			       !ContainsCaseInsensitive(a_name, "Chest") &&
			       !ContainsCaseInsensitive(a_name, "UpperArm") &&
			       !ContainsCaseInsensitive(a_name, "Breast");
		}

		void InspectSmpHairAndStartProbe(
			RE::PlayerCharacter*                a_player,
			const std::vector<RE::BSGeometry*>& a_allHairGeoms,
			const std::string&                  a_stateLabel)
		{
			if (!Settings::IsDebugLogging() || !a_player || a_allHairGeoms.empty()) {
				return;
			}

			bool startedProbe = false;

			for (auto* geom : a_allHairGeoms) {
				if (!geom) {
					continue;
				}

				bool        hasHdtExtra = false;
				std::string extraSummary = FormatExtraDataNames(geom, &hasHdtExtra);
				for (auto* p = geom->parent; p && !netimmerse_cast<RE::BSFaceGenNiNode*>(p); p = p->parent) {
					bool              parentHdt = false;
					const std::string pExtra = FormatExtraDataNames(p, &parentHdt);
					if (parentHdt) {
						hasHdtExtra = true;
					}
					if (pExtra != "none") {
						if (extraSummary == "none") {
							extraSummary = std::format("{}[{}]", SafeStr(p->name.c_str()), pExtra);
						} else {
							extraSummary += std::format("; {}[{}]", SafeStr(p->name.c_str()), pExtra);
						}
					}
				}

				const auto*         skinInst = geom->GetGeometryRuntimeData().skinInstance.get();
				const auto*         skinData = skinInst ? skinInst->skinData.get() : nullptr;
				const std::uint32_t boneCount = (skinData && skinInst && skinInst->bones) ? skinData->GetBoneCount() : 0u;
				const std::uint32_t clampedBones = (std::min)(boneCount, 1024u);

				std::uint32_t            presentBones = 0;
				std::uint32_t            attachedBones = 0;
				std::string              first8;
				std::vector<std::string> physicsBones;

				if (clampedBones > 0 && skinInst->bones) {
					for (std::uint32_t i = 0; i < clampedBones; ++i) {
						const auto* bone = skinInst->bones[i];
						if (!bone) {
							continue;
						}
						++presentBones;
						if (bone->parent != nullptr) {
							++attachedBones;
						}
						const char* bName = SafeStr(bone->name.c_str());
						if (i < 8) {
							if (!first8.empty()) {
								first8 += ", ";
							}
							first8 += bName;
						}
						if (IsPhysicsBoneName(bName)) {
							physicsBones.emplace_back(bName);
						}
					}
				}

				if (clampedBones > 2 || hasHdtExtra) {
					logs::info(
						"  [SMPDiag] state='{}' shape='{}' extraData=[{}] bones={} present={} attached={} first8=[{}]",
						a_stateLabel,
						SafeStr(geom->name.c_str()),
						extraSummary,
						boneCount,
						presentBones,
						attachedBones,
						first8.empty() ? "none" : first8);

					if (!startedProbe && !physicsBones.empty()) {
						const std::string& chosenBone = (physicsBones.size() >= 3) ? physicsBones[2] : physicsBones.back();
						auto*              root3D = a_player->Get3D(false);
						auto*              faceNode = a_player->GetFaceNodeSkinned();
						auto*              boneObj = root3D ? root3D->GetObjectByName(chosenBone) : nullptr;
						if (!boneObj && faceNode) {
							boneObj = faceNode->GetObjectByName(chosenBone);
						}
						auto* headObj = root3D ? root3D->GetObjectByName("NPC Head [Head]") : nullptr;

						if (boneObj && headObj) {
							const RE::NiPoint3 worldPos = boneObj->world.translate;
							const RE::NiPoint3 relHead = headObj->world.Invert() * worldPos;

							{
								std::scoped_lock lock(g_smpProbeMutex);
								g_smpProbe = {};
								g_smpProbe.stateLabel = a_stateLabel;
								g_smpProbe.shapeName = SafeStr(geom->name.c_str());
								g_smpProbe.boneName = chosenBone;
								g_smpProbe.startTime = std::chrono::steady_clock::now();
								g_smpProbe.startWorldPos = worldPos;
								g_smpProbe.startRelHeadPos = relHead;
								g_smpProbe.prevRelHeadPos = relHead;
								g_smpProbe.anchored = false;
								g_smpProbeActive.store(true, std::memory_order_release);
							}
							startedProbe = true;

							logs::info(
								"  [SMPProbe:Queued] state='{}' shape='{}' bone='{}' (of {} physics bones) world=({:.3f}, {:.3f}, {:.3f}) relHead=({:.3f}, {:.3f}, {:.3f})",
								a_stateLabel,
								SafeStr(geom->name.c_str()),
								chosenBone,
								physicsBones.size(),
								worldPos.x, worldPos.y, worldPos.z,
								relHead.x, relHead.y, relHead.z);
						} else {
							logs::info(
								"  [SMPProbe:LookupFailed] state='{}' shape='{}' bone='{}' (root3D={}, boneObj={}, headObj={})",
								a_stateLabel,
								SafeStr(geom->name.c_str()),
								chosenBone,
								root3D != nullptr,
								boneObj != nullptr,
								headObj != nullptr);
						}
					}
				}
			}
		}

		void TickSmpBoneProbeLocked(RE::PlayerCharacter* a_player)
		{
			if (!a_player || !g_smpProbeActive.load(std::memory_order_acquire)) {
				return;
			}

			auto* root3D = a_player->Get3D(false);
			auto* faceNode = a_player->GetFaceNodeSkinned();
			auto* boneObj = root3D ? root3D->GetObjectByName(g_smpProbe.boneName) : nullptr;
			if (!boneObj && faceNode) {
				boneObj = faceNode->GetObjectByName(g_smpProbe.boneName);
			}
			auto* headObj = root3D ? root3D->GetObjectByName("NPC Head [Head]") : nullptr;
			if (!boneObj || !headObj) {
				logs::info(
					"  [SMPProbe:Aborted] state='{}' bone='{}' (root3D={}, bone={}, head={})",
					g_smpProbe.stateLabel,
					g_smpProbe.boneName,
					root3D != nullptr,
					boneObj != nullptr,
					headObj != nullptr);
				g_smpProbeActive.store(false, std::memory_order_release);
				return;
			}

			const RE::NiPoint3 curWorld = boneObj->world.translate;
			const RE::NiPoint3 curRelHead = headObj->world.Invert() * curWorld;
			const auto         now = std::chrono::steady_clock::now();

			if (!g_smpProbe.anchored) {
				g_smpProbe.anchored = true;
				g_smpProbe.startTime = now;
				g_smpProbe.lastSampleTime = now;
				g_smpProbe.startWorldPos = curWorld;
				g_smpProbe.startRelHeadPos = curRelHead;
				g_smpProbe.prevRelHeadPos = curRelHead;
				logs::info(
					"  [SMPProbe:Start] state='{}' shape='{}' bone='{}' culled={} world=({:.3f}, {:.3f}, {:.3f}) relHead=({:.3f}, {:.3f}, {:.3f})",
					g_smpProbe.stateLabel,
					g_smpProbe.shapeName,
					g_smpProbe.boneName,
					boneObj->GetAppCulled(),
					curWorld.x, curWorld.y, curWorld.z,
					curRelHead.x, curRelHead.y, curRelHead.z);
				return;
			}

			if (std::chrono::duration<double, std::milli>(now - g_smpProbe.lastSampleTime).count() < 4.0) {
				return;
			}
			g_smpProbe.lastSampleTime = now;

			const float deltaWorld = (curWorld - g_smpProbe.startWorldPos).Length();
			const float deltaRelHead = (curRelHead - g_smpProbe.startRelHeadPos).Length();
			const float stepRelHead = (curRelHead - g_smpProbe.prevRelHeadPos).Length();

			++g_smpProbe.frames;
			g_smpProbe.maxDeltaWorld = (std::max)(g_smpProbe.maxDeltaWorld, deltaWorld);
			g_smpProbe.maxDeltaRelHead = (std::max)(g_smpProbe.maxDeltaRelHead, deltaRelHead);
			if (stepRelHead > 1e-4f) {
				++g_smpProbe.movingFrames;
			}
			g_smpProbe.prevRelHeadPos = curRelHead;

			const double elapsedSec = std::chrono::duration<double>(now - g_smpProbe.startTime).count();
			if (elapsedSec >= 1.0 && g_smpProbe.frames >= 10) {
				logs::info(
					"  [SMPProbe:End] state='{}' shape='{}' bone='{}' elapsed={:.2f}s frames={} movingFrames={} maxDeltaRelHead={:.4f} endDeltaRelHead={:.4f} maxDeltaWorld={:.4f} endWorld=({:.3f}, {:.3f}, {:.3f})",
					g_smpProbe.stateLabel,
					g_smpProbe.shapeName,
					g_smpProbe.boneName,
					elapsedSec,
					g_smpProbe.frames,
					g_smpProbe.movingFrames,
					g_smpProbe.maxDeltaRelHead,
					deltaRelHead,
					g_smpProbe.maxDeltaWorld,
					curWorld.x, curWorld.y, curWorld.z);
				g_smpProbeActive.store(false, std::memory_order_release);
			}
		}

		bool UnhideHairGeometry(
			ActorTrackState*     a_track,
			RE::BSGeometry*      a_geom,
			RE::BSFaceGenNiNode* a_faceNode,
			RE::NiAVObject*      a_actorRoot,
			bool&                a_outDismember,
			bool&                a_outUnculled)
		{
			a_outDismember = false;
			a_outUnculled = false;

			if (!a_geom) {
				return false;
			}

			auto* skinInst = a_geom->GetGeometryRuntimeData().skinInstance.get();
			if (auto* dismember = netimmerse_cast<RE::BSDismemberSkinInstance*>(skinInst)) {
				auto& rd = dismember->GetRuntimeData();
				if (rd.partitions && rd.numPartitions > 0 && rd.numPartitions < 256) {
					bool backedUp = false;
					for (std::int32_t i = 0; i < rd.numPartitions; ++i) {
						if (!rd.partitions[i].visible) {
							if (a_track && !backedUp) {
								RecordDismemberBackup(*a_track, a_geom, rd);
								backedUp = true;
							}
							const std::uint16_t slotID = rd.partitions[i].slot;
							dismember->UpdateDismemberPartion(slotID, true);
							if (!rd.partitions[i].visible) {
								rd.partitions[i].visible = true;
							}
							a_outDismember = true;
						}
					}
				}
			}

			if (a_geom->GetAppCulled()) {
				a_geom->SetAppCulled(false);
				if (a_track) {
					RecordUnculledNode(*a_track, a_geom);
				}
				a_outUnculled = true;
			}

			int depth = 0;
			for (auto* p = a_geom->parent; p && depth < 4; p = p->parent, ++depth) {
				if (p == a_faceNode || p == a_actorRoot || netimmerse_cast<RE::BSFaceGenNiNode*>(p)) {
					break;
				}
				if (p->GetAppCulled()) {
					p->SetAppCulled(false);
					if (a_track) {
						RecordUnculledNode(*a_track, p);
					}
					a_outUnculled = true;
				}
			}

			return a_outDismember || a_outUnculled;
		}

		void UnhideActorHairSynchronously(RE::Actor* a_actor, const char* a_source)
		{
			if (!a_actor) {
				return;
			}

			const RE::FormID actorID = a_actor->GetFormID();
			const auto       state = FindCurrentHeadgearState(a_actor);
			if (state.hasHiddenHairHeadgear || !state.activeHeadgear || HeadgearAppearanceReplaced(a_actor, state.activeHeadgear)) {
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
					it->second.openHeadgearActive = false;
				}
				return;
			}

			const bool preHoodCullMode = state.isPreHood && !state.isForceOpen && (Settings::GetHoodHairMode() == 1);
			auto*      faceNode = a_actor->GetFaceNodeSkinned();
			auto*      actorRoot = a_actor->Get3D(false);
			if (!faceNode || !actorRoot) {
				return;
			}
			const auto discovery = CollectActorHairGeometries(a_actor, faceNode, state.wornHeadArmors, state.wornWigArmors);

			std::uint32_t dismemberCount = 0;
			std::uint32_t unculledCount = 0;
			std::size_t   prunedRecords = 0;
			{
				std::scoped_lock lock(g_trackerMutex);
				auto&            track = g_actorTrackers[actorID];
				prunedRecords = PruneDetachedHairRecords(track, a_actor, discovery.allGeoms);
				for (auto* geom : discovery.allGeoms) {
					if (ShouldKeepCulledAsHoodAccessory(geom, preHoodCullMode)) {
						continue;
					}
					bool dMod = false;
					bool cMod = false;
					if (UnhideHairGeometry(&track, geom, faceNode, actorRoot, dMod, cMod)) {
						if (dMod) {
							++dismemberCount;
						}
						if (cMod) {
							++unculledCount;
						}
					}
				}
			}

			if (prunedRecords > 0 && Settings::IsDebugLogging()) {
				logs::info(
					"  [SyncUnhide:{}] Actor 0x{:08X}: released {} record(s) of hair objects no longer in its 3D",
					a_source,
					actorID,
					prunedRecords);
			}
			if ((dismemberCount > 0 || unculledCount > 0) && Settings::IsDebugLogging()) {
				logs::info(
					"  [SyncUnhide:{}] Actor 0x{:08X}: Re-enabled dismember={} un-culled={} hair shape(s) synchronously",
					a_source,
					actorID,
					dismemberCount,
					unculledCount);
			}
		}

		std::uint32_t RehidePreviouslyUnhiddenHair(ActorTrackState& a_track, const std::vector<RE::BSGeometry*>& a_allGeoms)
		{
			if (a_track.unculledNodesByUs.empty() && a_track.dismemberBackups.empty()) {
				return 0;
			}

			if (Settings::IsDebugLogging()) {
				for (auto* geom : a_allGeoms) {
					if (geom) {
						logs::info(
							"  [DirectSwapRehide:Pre] '{}' culled={} dismember=[{}]",
							SafeStr(geom->name.c_str()),
							geom->GetAppCulled(),
							FormatDismemberSlots(geom));
					}
				}
			}

			std::uint32_t reCulledNodes = 0;
			for (const auto& nodePtr : a_track.unculledNodesByUs) {
				if (nodePtr && !nodePtr->GetAppCulled()) {
					nodePtr->SetAppCulled(true);
					++reCulledNodes;
				}
			}

			std::uint32_t reHidPartitions = 0;
			for (const auto& rec : a_track.dismemberBackups) {
				if (!rec.geom) {
					continue;
				}
				auto* skinInst = rec.geom->GetGeometryRuntimeData().skinInstance.get();
				auto* dismember = netimmerse_cast<RE::BSDismemberSkinInstance*>(skinInst);
				if (!dismember) {
					continue;
				}
				auto& rd = dismember->GetRuntimeData();
				if (!rd.partitions || rd.numPartitions <= 0 || rd.numPartitions >= 256) {
					continue;
				}
				const std::size_t count = (std::min)(
					static_cast<std::size_t>(rd.numPartitions),
					rec.origPartitionVisible.size());
				for (std::size_t i = 0; i < count; ++i) {
					const bool origVis = rec.origPartitionVisible[i];
					if (rd.partitions[i].visible != origVis) {
						dismember->UpdateDismemberPartion(rd.partitions[i].slot, origVis);
						rd.partitions[i].visible = origVis;
						if (!origVis) {
							++reHidPartitions;
						}
					}
				}
				rd.unk98 = rec.origUnk98;
			}

			if (Settings::IsDebugLogging()) {
				logs::info(
					"  [DirectSwapRehide] Re-culled {} node(s) and re-hid {} partition(s) for excluded hood/helmet",
					reCulledNodes,
					reHidPartitions);
			}
			return reHidPartitions;
		}

		void CleanupActorState(RE::FormID a_actorID, const char* a_reason, bool a_restoreIfAlive)
		{
			if (a_actorID == 0) {
				return;
			}

			ActorTrackState removedTrack;
			bool            hadTrack = false;
			{
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(a_actorID); it != g_actorTrackers.end()) {
					removedTrack = std::move(it->second);
					g_actorTrackers.erase(it);
					hadTrack = true;
				}
			}

			bool       needsEngine3DReset = false;
			RE::Actor* resetActor = nullptr;

			if (a_restoreIfAlive) {
				if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actorID)) {
					if (actor->Get3D(false) && !actor->IsDead()) {
						auto*      faceNode = actor->GetFaceNodeSkinned();
						const auto state = FindCurrentHeadgearState(actor);
						const auto discovery = CollectActorHairGeometries(actor, faceNode, state.wornHeadArmors, state.wornWigArmors);

						HairSolver::RestoreActorHair(a_actorID);
						if (hadTrack) {
							const std::uint32_t reHidPartitions = RehidePreviouslyUnhiddenHair(removedTrack, discovery.allGeoms);
							if (!state.activeHeadgear && !state.hasHiddenHairHeadgear) {
								RestoreHoodCulledAccessories(removedTrack);
							}
							if (reHidPartitions > 0 && (state.activeHeadgear || state.hasHiddenHairHeadgear)) {
								needsEngine3DReset = true;
								resetActor = actor;
							}
						}
					}
				}
			}

			removedTrack = {};
			HairSolver::CleanupActor(a_actorID);

			if (needsEngine3DReset && resetActor && resetActor->Get3D(false) && !resetActor->IsDead()) {
				resetActor->DoReset3D(false);
				if (Settings::IsDebugLogging()) {
					logs::info(
						"[CleanupActor:{}] Triggered DoReset3D(false) on 0x{:08X} to restore vanilla dismemberment visibility",
						a_reason,
						a_actorID);
				}
			}

			if (hadTrack && Settings::IsDebugLogging()) {
				logs::info("[CleanupActor:{}] Released tracked state for 0x{:08X}", a_reason, a_actorID);
			}
		}

		void CleanupAllNPCTrackers(RE::FormID a_playerFormID, bool a_restoreIfAlive)
		{
			std::vector<RE::FormID> npcIDs;
			{
				std::scoped_lock lock(g_trackerMutex);
				for (const auto& [id, _] : g_actorTrackers) {
					if (id != a_playerFormID) {
						npcIDs.push_back(id);
					}
				}
			}
			for (const auto id : npcIDs) {
				CleanupActorState(id, "CleanupAllNPCs", a_restoreIfAlive);
			}
			HairSolver::CleanupAllNPCs(a_playerFormID);
		}

		void ScanNearbyNPCs(RE::PlayerCharacter* a_player)
		{
			if (!a_player || !Settings::IsEnabled() || !Settings::IsEnableNPCs()) {
				return;
			}
			auto* processLists = RE::ProcessLists::GetSingleton();
			if (!processLists) {
				return;
			}

			for (const auto& handle : processLists->highActorHandles) {
				auto actorPtr = handle.get();
				auto* actor = actorPtr.get();
				if (!IsEligibleNPC(actor, a_player, true)) {
					continue;
				}

				const RE::FormID actorID = actor->GetFormID();
				{
					std::scoped_lock lock(g_trackerMutex);
					if (g_actorTrackers.contains(actorID)) {
						continue;
					}
				}

				if (actor->GetWornArmor(Slot::kHair) || actor->GetWornArmor(Slot::kLongHair) ||
				    (Settings::GetCircletMode() != 0 && actor->GetWornArmor(Slot::kCirclet))) {
					EnqueueNPCUpdate(actorID);
				}
			}
		}

		void DisableAndRestoreOnMainThread()
		{
			g_smpProbeActive.store(false, std::memory_order_release);
			ClearNPCQueue();

			std::vector<RE::FormID> trackedIDs;
			{
				std::scoped_lock lock(g_trackerMutex);
				for (const auto& [id, _] : g_actorTrackers) {
					trackedIDs.push_back(id);
				}
			}

			for (const auto id : trackedIDs) {
				CleanupActorState(id, "DisableMod", true);
			}

			HairSolver::ClearBackupCache();
		}

		void SyncSettingsFromMCM(const char* a_source)
		{
			const bool prevEnabled = Settings::IsEnabled();
			const bool prevNPCs = Settings::IsEnableNPCs();
			const bool prevFollowers = Settings::IsFollowersOnly();

			const bool changed = Settings::ReloadFromMCM();

			const bool curEnabled = Settings::IsEnabled();
			const bool curNPCs = Settings::IsEnableNPCs();
			const bool curFollowers = Settings::IsFollowersOnly();

			if (!changed && curEnabled == prevEnabled) {
				return;
			}

			if (curEnabled != prevEnabled) {
				logs::info("[MCM:{}] bEnabled toggled {} -> {}", a_source, prevEnabled, curEnabled);
				HeadgearInspector::SetModEnabled(curEnabled);
				return;
			}

			if (curEnabled) {
				if (curNPCs != prevNPCs) {
					logs::info("[MCM:{}] bEnableNPCs toggled {} -> {}", a_source, prevNPCs, curNPCs);
					HeadgearInspector::SetEnableNPCs(curNPCs);
				}
				if (curFollowers != prevFollowers) {
					logs::info("[MCM:{}] bFollowersOnly toggled {} -> {}", a_source, prevFollowers, curFollowers);
					HeadgearInspector::SetFollowersOnly(curFollowers);
				}
			}
		}
	}

	HeadgearInspector* HeadgearInspector::GetSingleton()
	{
		static HeadgearInspector singleton;
		return std::addressof(singleton);
	}

	void HeadgearInspector::Register()
	{
		HairSolver::InstallHooks();

		if (auto* holder = RE::ScriptEventSourceHolder::GetSingleton()) {
			holder->AddEventSink<RE::TESEquipEvent>(GetSingleton());
			holder->AddEventSink<RE::TESObjectLoadedEvent>(GetSingleton());
			holder->AddEventSink<RE::TESDeathEvent>(GetSingleton());
			logs::info("Registered TESEquipEvent, TESObjectLoadedEvent, TESDeathEvent sinks on ScriptEventSourceHolder");
		} else {
			logs::error("Failed to obtain ScriptEventSourceHolder singleton");
		}

		if (auto* niNodeSource = SKSE::GetNiNodeUpdateEventSource()) {
			niNodeSource->AddEventSink(GetSingleton());
			logs::info("Registered NiNodeUpdateEvent sink");
		} else {
			logs::warn("SKSE::GetNiNodeUpdateEventSource() returned null");
		}

		if (auto* ui = RE::UI::GetSingleton()) {
			ui->AddEventSink<RE::MenuOpenCloseEvent>(GetSingleton());
			logs::info("Registered MenuOpenCloseEvent sink on UI");
		} else {
			logs::warn("RE::UI::GetSingleton() returned null");
		}
	}

	void HeadgearInspector::OnPostLoadGame()
	{
		ClearNPCQueue();
		{
			std::scoped_lock lock(g_trackerMutex);
			g_actorTrackers.clear();
		}
		g_lastNPCMaintenanceTime = {};
		g_lastNPCDiscoveryTime = {};
		HairSolver::ClearBackupCache();
		Settings::ReloadFromMCM();
		if (!Settings::IsEnabled()) {
			return;
		}
		SchedulePlayerUpdate("kPostLoadGame", true);
	}

	void HeadgearInspector::OnNewGame()
	{
		ClearNPCQueue();
		{
			std::scoped_lock lock(g_trackerMutex);
			g_actorTrackers.clear();
		}
		g_lastNPCMaintenanceTime = {};
		g_lastNPCDiscoveryTime = {};
		HairSolver::ClearBackupCache();
		Settings::ReloadFromMCM();
		if (!Settings::IsEnabled()) {
			return;
		}
		SchedulePlayerUpdate("kNewGame", true);
	}

	void HeadgearInspector::SetModEnabled(bool a_enabled)
	{
		const bool prev = Settings::IsEnabled();
		Settings::SetEnabled(a_enabled);
		if (prev != a_enabled || Settings::IsDebugLogging()) {
			logs::info("[Settings] Runtime bEnabled set to {}", a_enabled);
		}

		if (auto* taskInterface = SKSE::GetTaskInterface()) {
			taskInterface->AddTask([a_enabled]() {
				if (!a_enabled) {
					DisableAndRestoreOnMainThread();
				} else if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					UpdateActorHeadgear(player, "SetModEnabled:true", false);
					if (Settings::IsEnableNPCs()) {
						ScanNearbyNPCs(player);
					}
				}
			});
		} else {
			logs::error("SKSE::GetTaskInterface() returned null; cannot apply SetModEnabled({})", a_enabled);
		}
	}

	void HeadgearInspector::SetEnableNPCs(bool a_enabled)
	{
		const bool prev = Settings::IsEnableNPCs();
		Settings::SetEnableNPCs(a_enabled);
		if (prev != a_enabled || Settings::IsDebugLogging()) {
			logs::info("[Settings] Runtime bEnableNPCs set to {}", a_enabled);
		}

		if (auto* taskInterface = SKSE::GetTaskInterface()) {
			taskInterface->AddTask([a_enabled]() {
				auto*            player = RE::PlayerCharacter::GetSingleton();
				const RE::FormID playerID = player ? player->GetFormID() : 0x14;
				if (!a_enabled) {
					ClearNPCQueue();
					CleanupAllNPCTrackers(playerID, true);
				} else if (Settings::IsEnabled() && player) {
					g_lastNPCDiscoveryTime = {};
					ScanNearbyNPCs(player);
				}
			});
		}
	}

	void HeadgearInspector::SetFollowersOnly(bool a_followersOnly)
	{
		const bool prev = Settings::IsFollowersOnly();
		Settings::SetFollowersOnly(a_followersOnly);
		if (prev != a_followersOnly || Settings::IsDebugLogging()) {
			logs::info("[Settings] Runtime bFollowersOnly set to {}", a_followersOnly);
		}

		if (auto* taskInterface = SKSE::GetTaskInterface()) {
			taskInterface->AddTask([a_followersOnly]() {
				auto*            player = RE::PlayerCharacter::GetSingleton();
				const RE::FormID playerID = player ? player->GetFormID() : 0x14;
				if (a_followersOnly) {
					ClearNPCQueue();
					std::vector<RE::FormID> toRemove;
					{
						std::scoped_lock lock(g_trackerMutex);
						for (const auto& [id, _] : g_actorTrackers) {
							if (id == playerID) {
								continue;
							}
							auto* actor = RE::TESForm::LookupByID<RE::Actor>(id);
							if (!actor || !actor->IsPlayerTeammate()) {
								toRemove.push_back(id);
							}
						}
					}
					for (const auto id : toRemove) {
						CleanupActorState(id, "FollowersOnly:true", true);
					}
				} else if (Settings::IsEnabled() && Settings::IsEnableNPCs() && player) {
					g_lastNPCDiscoveryTime = {};
					ScanNearbyNPCs(player);
				}
			});
		}
	}

	void HeadgearInspector::RefreshAllActiveActors()
	{
		if (auto* taskInterface = SKSE::GetTaskInterface()) {
			taskInterface->AddTask([]() {
				if (!Settings::IsEnabled()) {
					return;
				}
				auto* player = RE::PlayerCharacter::GetSingleton();
				if (player) {
					UpdateActorHeadgear(player, "SMF:Refresh", false);
				}
				if (Settings::IsEnableNPCs() && player) {
					std::vector<RE::FormID> npcIDs;
					const RE::FormID        playerID = player->GetFormID();
					{
						std::scoped_lock lock(g_trackerMutex);
						for (const auto& [id, _] : g_actorTrackers) {
							if (id != playerID) {
								npcIDs.push_back(id);
							}
						}
					}
					for (const auto id : npcIDs) {
						EnqueueNPCUpdate(id);
					}
					g_lastNPCDiscoveryTime = {};
					ScanNearbyNPCs(player);
				}
			});
		}
	}

	void HeadgearInspector::OnPlayerItemEquippedSync(RE::PlayerCharacter* a_player)
	{
		if (!Settings::IsEnabled()) {
			return;
		}
		UnhideActorHairSynchronously(a_player, "OnItemEquipped");
	}

	void HeadgearInspector::OnNPC3DAttached(RE::Character* a_npc)
	{
		if (a_npc && !a_npc->IsPlayerRef() && Settings::IsEnabled() && Settings::IsEnableNPCs()) {
			EnqueueNPCUpdate(a_npc->GetFormID());
		}
	}

	void HeadgearInspector::OnNPCItemEquipped(RE::Character* a_npc)
	{
		if (a_npc && !a_npc->IsPlayerRef() && Settings::IsEnabled() && Settings::IsEnableNPCs()) {
			EnqueueNPCUpdate(a_npc->GetFormID());
		}
	}

	void HeadgearInspector::OnActor3DDetaching(RE::FormID a_actorID)
	{
		if (a_actorID == 0) {
			return;
		}

		const auto cleanup = [](RE::FormID a_id) {
			bool tracked = false;
			{
				std::scoped_lock lock(g_trackerMutex);
				tracked = g_actorTrackers.contains(a_id);
			}
			if (tracked) {
				CleanupActorState(a_id, "Character::Set3D(null)", false);
			} else {
				HairSolver::CleanupActor(a_id);
			}
		};

		// The cleanup swaps TriShape buffer pointers back and Release()s our buffers, which must not
		// race the main-thread renderer. The detached 3D stays alive through the backups' NiPointers,
		// so deferring the restore to the main thread is safe.
		if (!HairSolver::IsOnMainThread()) {
			if (auto* taskInterface = SKSE::GetTaskInterface()) {
				HairSolver::WarnIfOffMainThread("Character::Set3D(null) cleanup (deferred to main thread)", a_actorID);
				taskInterface->AddTask([a_actorID, cleanup]() {
					cleanup(a_actorID);
					// New 3D may have been attached and solved before this task ran; re-queue so the
					// fresh solve this cleanup just undid is redone.
					auto* actor = RE::TESForm::LookupByID<RE::Actor>(a_actorID);
					if (actor && actor->Get3D(false) && Settings::IsEnabled() && Settings::IsEnableNPCs()) {
						EnqueueNPCUpdate(a_actorID);
					}
				});
				return;
			}
		}

		cleanup(a_actorID);
	}

	bool HeadgearInspector::IsSmpProbeActive() noexcept
	{
		return g_smpProbeActive.load(std::memory_order_acquire);
	}

	void HeadgearInspector::OnFaceGenOnVisibleForProbe(RE::BSFaceGenNiNode* a_faceNode)
	{
		if (!a_faceNode || !g_smpProbeActive.load(std::memory_order_acquire)) {
			return;
		}

		auto* player = RE::PlayerCharacter::GetSingleton();
		if (!player || a_faceNode != player->GetFaceNodeSkinned()) {
			return;
		}

		if (auto* ui = RE::UI::GetSingleton(); ui && ui->GameIsPaused()) {
			return;
		}

		std::scoped_lock lock(g_smpProbeMutex);
		if (!g_smpProbeActive.load(std::memory_order_acquire)) {
			return;
		}

		TickSmpBoneProbeLocked(player);
	}

	void HeadgearInspector::OnPlayerUpdateTick(RE::PlayerCharacter* a_player)
	{
		if (!a_player) {
			return;
		}

		const auto now = std::chrono::steady_clock::now();

		if (g_mcmSyncPending.load(std::memory_order_acquire)) {
			const double elapsedMs = std::chrono::duration<double, std::milli>(now - g_mcmSyncStartTime).count();
			if (elapsedMs >= kMcmSyncDelayMs) {
				g_mcmSyncPending.store(false, std::memory_order_release);
				SyncSettingsFromMCM("JournalMenu:CloseDeferred");
			}
		}

		if (!Settings::IsEnabled()) {
			return;
		}

		const RE::FormID playerID = a_player->GetFormID();

		// 1. Player visibility persistence & helmet streaming retry
		{
			std::vector<RE::NiPointer<RE::BSGeometry>> trackedGeomsCopy;
			bool                                       playerRetryDue = false;
			RE::FormID                                 retryGearID = 0;
			bool                                       hairWaitDue = false;
			bool                                       hairWaitExpired = false;
			RE::FormID                                 hairWaitGearID = 0;

			{
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(playerID); it != g_actorTrackers.end()) {
					auto& track = it->second;
					if (track.openHeadgearActive && !track.trackedHairGeoms.empty()) {
						trackedGeomsCopy = track.trackedHairGeoms;
					}
					if (track.retryActive) {
						const double elapsedMs = std::chrono::duration<double, std::milli>(now - track.lastRetryTime).count();
						if (elapsedMs >= kRetryIntervalMs) {
							playerRetryDue = true;
							retryGearID = track.retryHeadgearFormID;
						}
					} else if (track.hairWaitActive) {
						const double elapsedMs =
							std::chrono::duration<double, std::milli>(now - track.hairWaitLastPollTime).count();
						if (elapsedMs >= kHairAttachPollIntervalMs) {
							hairWaitGearID = track.hairWaitHeadgearFormID;
							if (track.hairWaitPolls >= kMaxHairAttachPolls) {
								CancelHairAttachWait(track);
								hairWaitExpired = true;
							} else {
								++track.hairWaitPolls;
								track.hairWaitLastPollTime = now;
								hairWaitDue = true;
							}
						}
					}
				}
			}

			if (!trackedGeomsCopy.empty()) {
				auto*         faceNode = a_player->GetFaceNodeSkinned();
				auto*         actorRoot = a_player->Get3D(false);
				std::uint32_t reDismember = 0;
				std::uint32_t reUnculled = 0;
				{
					std::scoped_lock lock(g_trackerMutex);
					if (auto it = g_actorTrackers.find(playerID); it != g_actorTrackers.end()) {
						for (const auto& geomPtr : trackedGeomsCopy) {
							if (!geomPtr) {
								continue;
							}
							bool dMod = false;
							bool cMod = false;
							if (UnhideHairGeometry(&it->second, geomPtr.get(), faceNode, actorRoot, dMod, cMod)) {
								if (dMod) {
									++reDismember;
								}
								if (cMod) {
									++reUnculled;
								}
							}
						}
					}
				}
				if ((reDismember > 0 || reUnculled > 0) && Settings::IsDebugLogging()) {
					logs::info(
						"  [VisibilityPersistence] Re-enabled dismember={} un-culled={} hair shape(s)",
						reDismember,
						reUnculled);
				}
			}

			if (playerRetryDue) {
				const auto state = FindCurrentHeadgearState(a_player);
				if (state.hasHiddenHairHeadgear || !FitGearOf(state) ||
				    FitGearOf(state)->GetFormID() != retryGearID) {
					std::scoped_lock lock(g_trackerMutex);
					if (auto it = g_actorTrackers.find(playerID); it != g_actorTrackers.end()) {
						CancelHelmetRetry(it->second);
					}
				} else {
					{
						std::scoped_lock lock(g_trackerMutex);
						if (auto it = g_actorTrackers.find(playerID); it != g_actorTrackers.end()) {
							++it->second.retryAttempts;
							it->second.lastRetryTime = now;
						}
					}
					UpdateActorHeadgear(a_player, "Retry:Helmet3D", true);
				}
			}

			if (hairWaitExpired && Settings::IsDebugLogging()) {
				logs::info(
					"[HairAttachWait] Hair never attached under headgear 0x{:08X} within {:.0f} ms; waiting for the next 3D update",
					hairWaitGearID,
					kMaxHairAttachPolls * kHairAttachPollIntervalMs);
			}

			if (hairWaitDue) {
				const auto state = FindCurrentHeadgearState(a_player);
				if (state.hasHiddenHairHeadgear || !FitGearOf(state) ||
				    FitGearOf(state)->GetFormID() != hairWaitGearID) {
					std::scoped_lock lock(g_trackerMutex);
					if (auto it = g_actorTrackers.find(playerID); it != g_actorTrackers.end()) {
						CancelHairAttachWait(it->second);
					}
				} else {
					UpdateActorHeadgear(a_player, "Retry:HairAttach", true);
				}
			}

			{
				RE::FormID    activeGearID = 0;
				RE::FormID    activeCircletID = 0;
				std::uint64_t savedFp = 0;
				bool          retryActive = false;
				{
					std::scoped_lock lock(g_trackerMutex);
					if (auto it = g_actorTrackers.find(playerID); it != g_actorTrackers.end()) {
						activeGearID = it->second.activeHeadgearFormID;
						activeCircletID = it->second.activeCircletFormID;
						savedFp = it->second.activeHeadgear3DFingerprint;
						retryActive = it->second.retryActive;
					}
				}

				if (activeGearID != 0 && !retryActive) {
					if (auto* gear = RE::TESForm::LookupByID<RE::TESObjectARMO>(activeGearID)) {
						const auto curFp = ComputeTrackedFitFingerprint(a_player, gear, activeCircletID);
						if (curFp != savedFp) {
							if (Settings::IsDebugLogging()) {
								logs::info(
									"[Biped3DMonitor] Actor 0x{:08X} headgear 3D changed (0x{:016X} -> 0x{:016X}) — refreshing",
									playerID,
									savedFp,
									curFp);
							}
							UpdateActorHeadgear(a_player, "Biped3DChanged", false);
						}
					}
				}
			}
		}

		if (!Settings::IsEnableNPCs()) {
			return;
		}

		// 2. Frame-budgeted NPC pending queue drain
		for (std::size_t processed = 0; processed < kMaxNPCsPerFrame; ++processed) {
			const double frameElapsedMs = std::chrono::duration<double, std::milli>(
				std::chrono::steady_clock::now() - now).count();
			if (processed > 0 && frameElapsedMs >= kMaxNPCFrameBudgetMs) {
				break;
			}

			RE::FormID nextNPC = 0;
			{
				std::scoped_lock lock(g_npcQueueMutex);
				if (g_npcPendingQueue.empty()) {
					break;
				}
				nextNPC = g_npcPendingQueue.front();
				g_npcPendingQueue.pop_front();
				g_npcPendingSet.erase(nextNPC);
			}

			auto* actor = RE::TESForm::LookupByID<RE::Actor>(nextNPC);
			if (IsEligibleNPC(actor, a_player, true)) {
				UpdateActorHeadgear(actor, "NPCQueue", false);
			} else {
				const bool aliveWith3D = actor && actor->Get3D(false) && !actor->IsDead();
				CleanupActorState(nextNPC, "NPCQueue:Ineligible", aliveWith3D);
			}
		}

		// 3. Periodic tracked-NPC maintenance (500 ms)
		if (g_lastNPCMaintenanceTime.time_since_epoch().count() == 0 ||
		    std::chrono::duration<double, std::milli>(now - g_lastNPCMaintenanceTime).count() >= kNPCMaintenanceIntervalMs) {
			g_lastNPCMaintenanceTime = now;

			std::vector<RE::FormID> trackedNPCs;
			{
				std::scoped_lock lock(g_trackerMutex);
				for (const auto& [id, _] : g_actorTrackers) {
					if (id != playerID) {
						trackedNPCs.push_back(id);
					}
				}
			}

			const float hysteresisDist = Settings::GetMaxNPCDistance() * 1.15f;
			const float hysteresisDistSq = hysteresisDist * hysteresisDist;

			for (const auto npcID : trackedNPCs) {
				auto* actor = RE::TESForm::LookupByID<RE::Actor>(npcID);
				if (!IsEligibleNPC(actor, a_player, false) ||
				    (actor->GetPosition() - a_player->GetPosition()).SqrLength() > hysteresisDistSq) {
					const bool aliveWith3D = actor && actor->Get3D(false) && !actor->IsDead();
					CleanupActorState(npcID, "NPCMaintenance:OutOfRangeOrInvalid", aliveWith3D);
					continue;
				}

				auto* faceNode = actor->GetFaceNodeSkinned();
				auto* actorRoot = actor->Get3D(false);

				bool          retryDue = false;
				bool          retryActive = false;
				RE::FormID    activeGearID = 0;
				RE::FormID    activeCircletID = 0;
				std::uint64_t savedFp = 0;
				{
					std::scoped_lock lock(g_trackerMutex);
					if (auto it = g_actorTrackers.find(npcID); it != g_actorTrackers.end()) {
						auto& track = it->second;
						if (track.openHeadgearActive && !track.trackedHairGeoms.empty()) {
							for (const auto& geomPtr : track.trackedHairGeoms) {
								if (!geomPtr) {
									continue;
								}
								bool dMod = false;
								bool cMod = false;
								UnhideHairGeometry(&track, geomPtr.get(), faceNode, actorRoot, dMod, cMod);
							}
						}
						if (track.retryActive) {
							const double elapsedMs = std::chrono::duration<double, std::milli>(now - track.lastRetryTime).count();
							if (elapsedMs >= kRetryIntervalMs) {
								++track.retryAttempts;
								track.lastRetryTime = now;
								retryDue = true;
							}
						}
						retryActive = track.retryActive;
						activeGearID = track.activeHeadgearFormID;
						activeCircletID = track.activeCircletFormID;
						savedFp = track.activeHeadgear3DFingerprint;
					}
				}

				if (faceNode) {
					HairSolver::ReapplyIfOverwritten("NPC:Tick", faceNode, true);
				}

				if (retryDue) {
					UpdateActorHeadgear(actor, "NPC:RetryHelmet3D", true);
				} else if (!retryActive && activeGearID != 0) {
					if (auto* gear = RE::TESForm::LookupByID<RE::TESObjectARMO>(activeGearID)) {
						const auto curFp = ComputeTrackedFitFingerprint(actor, gear, activeCircletID);
						if (curFp != savedFp) {
							if (Settings::IsDebugLogging()) {
								logs::info(
									"[Biped3DMonitor] Actor 0x{:08X} headgear 3D changed (0x{:016X} -> 0x{:016X}) — refreshing",
									npcID,
									savedFp,
									curFp);
							}
							UpdateActorHeadgear(actor, "NPC:Biped3DChanged", false);
						}
					}
				}
			}
		}

		// 4. Periodic nearby NPC discovery sweep (1500 ms)
		if (g_lastNPCDiscoveryTime.time_since_epoch().count() == 0 ||
		    std::chrono::duration<double, std::milli>(now - g_lastNPCDiscoveryTime).count() >= kNPCDiscoveryIntervalMs) {
			g_lastNPCDiscoveryTime = now;
			ScanNearbyNPCs(a_player);
		}
	}

	void HeadgearInspector::SchedulePlayerUpdate(const char* a_reason, bool a_clearCache)
	{
		if (a_clearCache) {
			g_clearCachePending.store(true, std::memory_order_release);
		}

		if (g_updatePending.exchange(true, std::memory_order_acq_rel)) {
			return;
		}

		if (auto* taskInterface = SKSE::GetTaskInterface()) {
			taskInterface->AddTask([a_reason]() {
				g_updatePending.store(false, std::memory_order_release);
				if (g_clearCachePending.exchange(false, std::memory_order_acq_rel)) {
					HairSolver::ClearBackupCache();
				}
				if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					UpdateActorHeadgear(player, a_reason, false);
				}
			});
		} else {
			g_updatePending.store(false, std::memory_order_release);
			logs::error("SKSE::GetTaskInterface() returned null; cannot schedule headgear update");
		}
	}

	RE::BSEventNotifyControl HeadgearInspector::ProcessEvent(
		const RE::TESEquipEvent* a_event,
		RE::BSTEventSource<RE::TESEquipEvent>*)
	{
		if (!Settings::IsEnabled() || !a_event || !a_event->actor) {
			return RE::BSEventNotifyControl::kContinue;
		}

		auto* actor = a_event->actor->As<RE::Actor>();
		if (!actor) {
			return RE::BSEventNotifyControl::kContinue;
		}

		if (!actor->IsPlayerRef()) {
			if (!Settings::IsEnableNPCs() || actor->IsDead()) {
				return RE::BSEventNotifyControl::kContinue;
			}
			const RE::FormID actorID = actor->GetFormID();
			bool             alreadyTracked = false;
			{
				std::scoped_lock lock(g_trackerMutex);
				alreadyTracked = g_actorTrackers.contains(actorID);
			}
			if (alreadyTracked) {
				EnqueueNPCUpdate(actorID);
				return RE::BSEventNotifyControl::kContinue;
			}
			if (auto* armor = RE::TESForm::LookupByID<RE::TESObjectARMO>(a_event->baseObject)) {
				const auto cls = ClassifyArmorHeadSlots(armor, actor->GetRace());
				if (cls.hasAnyHeadSlot || cls.isWig) {
					EnqueueNPCUpdate(actorID);
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		auto* armor = RE::TESForm::LookupByID<RE::TESObjectARMO>(a_event->baseObject);
		if (!armor) {
			if (auto* taskInterface = SKSE::GetTaskInterface()) {
				taskInterface->AddTask([]() {
					if (auto* player = RE::PlayerCharacter::GetSingleton()) {
						CheckHairPartitionsOnly(player, "TESEquipEvent(non-armor)");
					}
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		auto*      player = RE::PlayerCharacter::GetSingleton();
		auto*      race = player ? player->GetRace() : nullptr;
		const auto cls = ClassifyArmorHeadSlots(armor, race);

		if (!cls.hasAnyHeadSlot && !cls.isWig) {
			if (auto* taskInterface = SKSE::GetTaskInterface()) {
				taskInterface->AddTask([]() {
					if (auto* player = RE::PlayerCharacter::GetSingleton()) {
						CheckHairPartitionsOnly(player, "TESEquipEvent(non-head)");
					}
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		if (Settings::IsDebugLogging()) {
			logs::info(
				"[TESEquipEvent] {} '{}' (0x{:08X}, edid='{}') | active={} preHood={} excluded={} wig={} circlet={} | ARMO={} | ARMA={}",
				a_event->equipped ? "EQUIPPED" : "UNEQUIPPED",
				SafeStr(armor->GetName()),
				armor->GetFormID(),
				GetArmorEditorID(armor),
				cls.isActiveHeadgear,
				cls.isPreHood,
				cls.isExcludedHeadgear,
				cls.isWig,
				cls.isCirclet,
				FormatHeadSlots(cls.armoMask),
				FormatHeadSlots(cls.armaUnionMask));
		}

		if (a_event->equipped && cls.isActiveHeadgear && player) {
			UnhideActorHairSynchronously(player, "TESEquipEvent");
		}

		SchedulePlayerUpdate("TESEquipEvent", false);
		return RE::BSEventNotifyControl::kContinue;
	}

	RE::BSEventNotifyControl HeadgearInspector::ProcessEvent(
		const SKSE::NiNodeUpdateEvent* a_event,
		RE::BSTEventSource<SKSE::NiNodeUpdateEvent>*)
	{
		if (!Settings::IsEnabled() || !a_event || !a_event->reference) {
			return RE::BSEventNotifyControl::kContinue;
		}

		if (a_event->reference->IsPlayerRef()) {
			SchedulePlayerUpdate("NiNodeUpdateEvent", false);
		} else if (Settings::IsEnableNPCs()) {
			if (auto* actor = a_event->reference->As<RE::Actor>(); actor && !actor->IsDead()) {
				EnqueueNPCUpdate(actor->GetFormID());
			}
		}

		return RE::BSEventNotifyControl::kContinue;
	}

	RE::BSEventNotifyControl HeadgearInspector::ProcessEvent(
		const RE::MenuOpenCloseEvent* a_event,
		RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
	{
		if (!a_event) {
			return RE::BSEventNotifyControl::kContinue;
		}

		if (!a_event->opening && a_event->menuName == RE::JournalMenu::MENU_NAME) {
			g_mcmSyncStartTime = std::chrono::steady_clock::now();
			g_mcmSyncPending.store(true, std::memory_order_release);
			if (auto* taskInterface = SKSE::GetTaskInterface()) {
				taskInterface->AddTask([]() {
					SyncSettingsFromMCM("JournalMenu:Close");
				});
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		if (!Settings::IsEnabled() || !IsTrackedPauseMenu(a_event->menuName)) {
			return RE::BSEventNotifyControl::kContinue;
		}

		if (!a_event->opening && a_event->menuName == RE::RaceSexMenu::MENU_NAME) {
			if (Settings::IsDebugLogging()) {
				logs::info("[MenuOpenCloseEvent] RaceSexMenu closed — scheduling full headgear/hair refresh");
			}
			SchedulePlayerUpdate("RaceSexMenu:Close", true);
			return RE::BSEventNotifyControl::kContinue;
		}

		if (HairSolver::HasActiveDeformation()) {
			if (Settings::IsDebugLogging()) {
				logs::info(
					"[MenuOpenCloseEvent] '{}' {} — reapplying + scheduling deferred sentinel check",
					SafeStr(a_event->menuName.c_str()),
					a_event->opening ? "opened" : "closed");
			}

			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				HairSolver::ReapplyIfOverwritten(
					a_event->opening ? "Menu:Open" : "Menu:Close",
					player->GetFaceNodeSkinned(),
					false);
			}

			if (auto* taskInterface = SKSE::GetTaskInterface()) {
				const bool opening = a_event->opening;
				taskInterface->AddTask([opening]() {
					if (auto* player = RE::PlayerCharacter::GetSingleton()) {
						HairSolver::ReapplyIfOverwritten(
							opening ? "Menu:OpenDeferred" : "Menu:CloseDeferred",
							player->GetFaceNodeSkinned(),
							true);
					}
				});
			}
		}

		return RE::BSEventNotifyControl::kContinue;
	}

	RE::BSEventNotifyControl HeadgearInspector::ProcessEvent(
		const RE::TESObjectLoadedEvent* a_event,
		RE::BSTEventSource<RE::TESObjectLoadedEvent>*)
	{
		if (!a_event || a_event->formID == 0 || a_event->formID == 0x14) {
			return RE::BSEventNotifyControl::kContinue;
		}

		const RE::FormID formID = a_event->formID;
		if (!a_event->loaded) {
			bool isTracked = false;
			{
				std::scoped_lock lock(g_trackerMutex);
				isTracked = g_actorTrackers.contains(formID);
			}
			if (isTracked) {
				if (auto* taskInterface = SKSE::GetTaskInterface()) {
					taskInterface->AddTask([formID]() {
						CleanupActorState(formID, "TESObjectLoaded:Unload", false);
					});
				}
			}
			return RE::BSEventNotifyControl::kContinue;
		}

		if (Settings::IsEnabled() && Settings::IsEnableNPCs()) {
			if (auto* actor = RE::TESForm::LookupByID<RE::Actor>(formID);
			    actor && !actor->IsPlayerRef() && !actor->IsDead()) {
				EnqueueNPCUpdate(formID);
			}
		}

		return RE::BSEventNotifyControl::kContinue;
	}

	RE::BSEventNotifyControl HeadgearInspector::ProcessEvent(
		const RE::TESDeathEvent* a_event,
		RE::BSTEventSource<RE::TESDeathEvent>*)
	{
		if (!a_event || !a_event->actorDying || a_event->actorDying->IsPlayerRef()) {
			return RE::BSEventNotifyControl::kContinue;
		}

		const RE::FormID actorID = a_event->actorDying->GetFormID();
		if (actorID != 0) {
			if (auto* taskInterface = SKSE::GetTaskInterface()) {
				taskInterface->AddTask([actorID]() {
					CleanupActorState(actorID, "TESDeathEvent", false);
				});
			}
		}

		return RE::BSEventNotifyControl::kContinue;
	}

	void HeadgearInspector::CheckHairPartitionsOnly(RE::Actor* a_actor, const char* a_reason)
	{
		if (!Settings::IsEnabled() || !a_actor) {
			return;
		}

		const auto state = FindCurrentHeadgearState(a_actor);
		if (state.hasHiddenHairHeadgear || !state.activeHeadgear || HeadgearAppearanceReplaced(a_actor, state.activeHeadgear)) {
			return;
		}

		const bool preHoodCullMode = state.isPreHood && !state.isForceOpen && (Settings::GetHoodHairMode() == 1);
		auto*      faceNode = a_actor->GetFaceNodeSkinned();
		if (!faceNode) {
			return;
		}

		auto*      actorRoot = a_actor->Get3D(false);
		const auto discovery = CollectActorHairGeometries(a_actor, faceNode, state.wornHeadArmors, state.wornWigArmors);
		bool       anyReset = false;
		{
			std::scoped_lock lock(g_trackerMutex);
			auto&            track = g_actorTrackers[a_actor->GetFormID()];
			PruneDetachedHairRecords(track, a_actor, discovery.allGeoms);
			for (auto* geom : discovery.allGeoms) {
				if (ShouldKeepCulledAsHoodAccessory(geom, preHoodCullMode)) {
					continue;
				}
				bool dMod = false;
				bool cMod = false;
				if (UnhideHairGeometry(&track, geom, faceNode, actorRoot, dMod, cMod)) {
					anyReset = true;
				}
			}
		}

		if (anyReset) {
			logs::warn(
				"[PersistenceCheck:{}] Skyrim reset hair visibility under '{}' — re-enabled",
				a_reason,
				SafeStr(state.activeHeadgear->GetName()));
		}
	}

	void HeadgearInspector::UpdateActorHeadgear(RE::Actor* a_actor, const char* a_reason, bool a_fromRetry)
	{
		if (!Settings::IsEnabled()) {
			DisableAndRestoreOnMainThread();
			return;
		}

		if (!a_actor) {
			return;
		}

		const RE::FormID actorID = a_actor->GetFormID();
		const bool       isPlayer = a_actor->IsPlayerRef();

		auto* faceNode = a_actor->GetFaceNodeSkinned();
		auto* actorRoot = a_actor->Get3D(false);
		if (!faceNode || !actorRoot) {
			if (!isPlayer) {
				CleanupActorState(actorID, "UpdateActorHeadgear:No3D", false);
			}
			return;
		}

		const auto state = FindCurrentHeadgearState(a_actor);
		const auto discovery = CollectActorHairGeometries(a_actor, faceNode, state.wornHeadArmors, state.wornWigArmors);

		// A transmog system may preserve the real ARMO identity while staging a
		// different ARMA/model. Never use that replacement hair as a helmet shell.
		if (HeadgearAppearanceReplaced(a_actor, state.activeHeadgear)) {
			HairSolver::RestoreActorHair(actorID);
			const auto fp = ComputeHeadgear3DFingerprint(a_actor, state.activeHeadgear);
			bool changed = false;
			{
				std::scoped_lock lock(g_trackerMutex);
				auto& track = g_actorTrackers[actorID];
				changed = track.activeHeadgearFormID != state.activeHeadgear->GetFormID() ||
					track.activeHeadgear3DFingerprint != fp.hash || !track.headgearHiddenByExternalMod;
				RestoreHoodCulledAccessories(track);
				// Don't re-hide the hair we unhid: the engine already re-evaluated hair visibility when it attached
				// the replacement model. Dynamic Armor Variants variants such as Helmet Toggle 2 / Dynamic Lowered
				// Hoods use overrideHead=showAll, and re-hiding there left the character bald with the hood lowered.
				ClearUnhiddenRecords(track);
				ClearTrackedHairGeoms(track);
				CancelHelmetRetry(track);
				CancelHairAttachWait(track);
				// Retain the fingerprint monitor so normal fitting resumes when the
				// real headgear's own addon/model returns, without an equip event.
				track.activeHeadgearFormID = state.activeHeadgear->GetFormID();
				track.activeCircletFormID = 0;
				track.activeHeadgear3DFingerprint = fp.hash;
				track.headgearHiddenByExternalMod = true;
			}
			if (changed) logs::info("[OG-TRANSMOG-GUARD1] actor=0x{:08X} gear=0x{:08X} '{}' displayed addon does not belong to worn headgear; restored hair and suspended fitting until its model changes", actorID, state.activeHeadgear->GetFormID(), SafeStr(state.activeHeadgear->GetName()));
			return;
		}

		// A circlet worn alone (iCircletMode 1/2) is fitted too; vanilla leaves the hair drawn under it.
		auto* const fitGear = FitGearOf(state);
		const bool  shouldShowAndFitHair = (!state.hasHiddenHairHeadgear && fitGear != nullptr);

		if (Settings::IsDebugLogging() && !a_fromRetry) {
			logs::info(
				"[UpdateActorHeadgear:{}] actor=0x{:08X} player={} hasHiddenHairHeadgear={} headgear='{}' (0x{:08X}) circlet='{}' (0x{:08X}, iCircletMode={}) preHood={} forceOpen={} bodySlot={} hairGeoms={} (dyn={} static={} skippedProxies={}) active={}",
				a_reason,
				actorID,
				isPlayer,
				state.hasHiddenHairHeadgear,
				state.activeHeadgear ? SafeStr(state.activeHeadgear->GetName()) : "<none>",
				state.activeHeadgear ? state.activeHeadgear->GetFormID() : 0,
				state.circlet ? SafeStr(state.circlet->GetName()) : "<none>",
				state.circlet ? state.circlet->GetFormID() : 0,
				Settings::GetCircletMode(),
				state.isPreHood,
				state.isForceOpen,
				state.hasBodySlot,
				discovery.allGeoms.size(),
				discovery.dynamicShapes.size(),
				discovery.staticGeoms.size(),
				discovery.skippedProxies,
				shouldShowAndFitHair);
		}

		if (isPlayer && discovery.allGeoms.empty() && Settings::IsDebugLogging() && !a_fromRetry) {
			if (auto* player = RE::PlayerCharacter::GetSingleton()) {
				DumpPlayerHairDiagnostics(player, faceNode);
			}
		}

		if (!shouldShowAndFitHair) {
			HairSolver::RestoreActorHair(actorID);

			std::uint32_t reHidPartitions = 0;
			{
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
					auto& track = it->second;
					CancelHelmetRetry(track);
					CancelHairAttachWait(track);
					ClearTrackedHairGeoms(track);
					track.activeHeadgearFormID = 0;
					track.activeCircletFormID = 0;
					track.activeHeadgear3DFingerprint = 0;
					track.headgearHiddenByExternalMod = false;

					if (state.hasHiddenHairHeadgear) {
						reHidPartitions = RehidePreviouslyUnhiddenHair(track, discovery.allGeoms);
						ClearHoodCulledAccessories(track);
					} else {
						RestoreHoodCulledAccessories(track);
					}

					ClearUnhiddenRecords(track);
					if (!isPlayer) {
						g_actorTrackers.erase(it);
					}
				}
			}

			if (!isPlayer) {
				HairSolver::CleanupActor(actorID);
			}
			if (reHidPartitions > 0 && !a_actor->IsDead()) {
				if (isPlayer) {
					HairSolver::CleanupActor(actorID);
				}
				a_actor->DoReset3D(false);
			} else if (isPlayer && !a_fromRetry && !discovery.allGeoms.empty()) {
				if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					InspectSmpHairAndStartProbe(player, discovery.allGeoms, "UNEQUIPPED");
				}
			}
			return;
		}

		// Non-player actors with no hair geometry (e.g., bald or beast race without hair mesh) skip cleanly
		if (!isPlayer && discovery.allGeoms.empty()) {
			CleanupActorState(actorID, "UpdateActorHeadgear:NoHairGeoms", false);
			return;
		}

		const bool preHoodCullMode = state.isPreHood && !state.isForceOpen && (Settings::GetHoodHairMode() == 1);
		const auto fitFp = ComputeFitFingerprint(a_actor, state.activeHeadgear, state.circlet);

		std::uint32_t dismemberCount = 0;
		std::uint32_t unculledCount = 0;
		std::uint32_t culledAccessories = 0;
		RE::FormID    previousHeadgearID = 0;  // headgear the current hair fit (if any) was built for
		std::size_t   prunedRecords = 0;
		{
			std::scoped_lock lock(g_trackerMutex);
			auto&            track = g_actorTrackers[actorID];
			prunedRecords = PruneDetachedHairRecords(track, a_actor, discovery.allGeoms);
			previousHeadgearID = track.activeHeadgearFormID;
			track.activeHeadgearFormID = fitGear->GetFormID();
			track.activeCircletFormID = (state.circlet && state.circlet != fitGear) ? state.circlet->GetFormID() : 0;
			track.activeHeadgear3DFingerprint = fitFp;
			if (!preHoodCullMode) {
				RestoreHoodCulledAccessories(track);
			}

			track.trackedHairGeoms.clear();
			track.trackedHairGeoms.reserve(discovery.allGeoms.size());

			for (auto* geom : discovery.allGeoms) {
				if (ShouldKeepCulledAsHoodAccessory(geom, preHoodCullMode)) {
					if (!geom->GetAppCulled()) {
						geom->SetAppCulled(true);
						++culledAccessories;
					}
					RecordHoodCulledAccessory(track, geom);
					continue;
				}
				if (!state.activeHeadgear) {
					continue;  // a circlet alone does not hide hair: nothing to unhide or keep visible
				}

				track.trackedHairGeoms.emplace_back(geom);
				bool dMod = false;
				bool cMod = false;
				if (UnhideHairGeometry(&track, geom, faceNode, actorRoot, dMod, cMod)) {
					if (dMod) {
						++dismemberCount;
					}
					if (cMod) {
						++unculledCount;
					}
				}
			}
			track.openHeadgearActive = !track.trackedHairGeoms.empty();
		}

		if (prunedRecords > 0 && Settings::IsDebugLogging()) {
			logs::info(
				"  [Milestone1] Actor 0x{:08X} released {} record(s) of hair objects no longer in its 3D",
				actorID,
				prunedRecords);
		}
		if ((dismemberCount > 0 || unculledCount > 0 || culledAccessories > 0) && Settings::IsDebugLogging()) {
			logs::info(
				"  [Milestone1] Actor 0x{:08X} Unhid hair: dismember={} unculled={} culledAccessories={} (total geoms={})",
				actorID,
				dismemberCount,
				unculledCount,
				culledAccessories,
				discovery.allGeoms.size());
		}

		if (isPlayer && !a_fromRetry && Settings::IsDebugLogging()) {
			for (auto* staticGeom : discovery.staticGeoms) {
				HairSolver::LogStaticHairLayout(staticGeom);
			}
		}

		if (discovery.dynamicShapes.empty() && discovery.staticGeoms.empty()) {
			// Nothing to fit right now, so drop any fit left from earlier headgear (e.g. the previous hood in a
			// hood-to-hood swap); otherwise the reapply paths keep pushing that stale fit onto the hair.
			HairSolver::RestoreActorHair(actorID);

			bool armedHairWait = false;
			{
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
					CancelHelmetRetry(it->second);
					// No hair under the face node at all: the engine is still reattaching the headpart.
					if (isPlayer && discovery.allGeoms.empty()) {
						armedHairWait = ArmHairAttachWait(it->second, fitGear->GetFormID());
					} else {
						CancelHairAttachWait(it->second);
					}
				}
			}
			if (armedHairWait && Settings::IsDebugLogging()) {
				logs::info(
					"  [HairAttachWait] Hair not attached yet under '{}' — polling every {:.0f} ms for up to {:.0f} ms",
					SafeStr(fitGear->GetName()),
					kHairAttachPollIntervalMs,
					kMaxHairAttachPolls * kHairAttachPollIntervalMs);
			}
			if (isPlayer && !a_fromRetry && !discovery.allGeoms.empty()) {
				if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					InspectSmpHairAndStartProbe(
						player,
						discovery.allGeoms,
						std::format("EQUIPPED '{}'", SafeStr(fitGear->GetName())));
				}
			}
			return;
		}

		std::uint32_t hairWaitPolls = 0;
		{
			std::scoped_lock lock(g_trackerMutex);
			if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
				hairWaitPolls = CancelHairAttachWait(it->second);
			}
		}
		if (hairWaitPolls > 0 && Settings::IsDebugLogging()) {
			logs::info(
				"  [HairAttachWait] Hair attached under '{}' after {} poll(s) — fitting now",
				SafeStr(fitGear->GetName()),
				hairWaitPolls);
		}

		// A hair-attach poll also passes a_fromRetry (to keep its repeated calls quiet), but it is not a helmet
		// 3D retry: if the helmet has no triangles yet it must still start the helmet retry below.
		const bool fromHelmetRetry =
			a_fromRetry && !(a_reason && std::string_view(a_reason) == "Retry:HairAttach");

		const auto outcome = HairSolver::ApplyAntiClipping(
			a_actor,
			state.activeHeadgear,
			state.circlet,
			faceNode,
			discovery.dynamicShapes,
			discovery.staticGeoms,
			state.isPreHood,
			state.isForceOpen,
			state.hasBodySlot);

		if (outcome == HairSolver::SolveOutcome::kDegradedToHidden) {
			HairSolver::RestoreActorHair(actorID);
			std::uint32_t reHidPartitions = 0;
			{
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
					auto& track = it->second;
					CancelHelmetRetry(track);
					ClearTrackedHairGeoms(track);
					track.activeHeadgearFormID = 0;
					track.activeCircletFormID = 0;
					track.activeHeadgear3DFingerprint = 0;
					track.headgearHiddenByExternalMod = false;
					reHidPartitions = RehidePreviouslyUnhiddenHair(track, discovery.allGeoms);
					ClearHoodCulledAccessories(track);
					ClearUnhiddenRecords(track);
					if (!isPlayer) {
						g_actorTrackers.erase(it);
					}
				}
			}
			if (!isPlayer || reHidPartitions > 0) {
				HairSolver::CleanupActor(actorID);
			}
			if (reHidPartitions > 0 && !a_actor->IsDead()) {
				a_actor->DoReset3D(false);
			}
			if (Settings::IsDebugLogging()) {
				logs::info(
					"  [UpdateActorHeadgear] Actor 0x{:08X} '{}' degraded to hidden (iHoodHairMode=0)",
					actorID,
					SafeStr(fitGear->GetName()));
			}
			return;
		}

		if (outcome == HairSolver::SolveOutcome::kAppliedHoodMode ||
		    outcome == HairSolver::SolveOutcome::kAppliedOpenHelmet) {
			if (outcome == HairSolver::SolveOutcome::kAppliedHoodMode) {
				std::uint32_t postCulledAccessories = 0;
				{
					std::scoped_lock lock(g_trackerMutex);
					if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
						auto& track = it->second;
						std::erase_if(track.trackedHairGeoms, [&](const RE::NiPointer<RE::BSGeometry>& a_ptr) {
							auto* geom = a_ptr.get();
							if (!geom || HairSolver::HasHeadBone(geom)) {
								return false;
							}
							if (!geom->GetAppCulled()) {
								geom->SetAppCulled(true);
								++postCulledAccessories;
							}
							RecordHoodCulledAccessory(track, geom);
							return true;
						});
						track.openHeadgearActive = !track.trackedHairGeoms.empty();
					}
				}
				if (postCulledAccessories > 0 && Settings::IsDebugLogging()) {
					logs::info(
						"  [HoodMode] Culled {} no-head-bone accessory shape(s) after 3D hood detection",
						postCulledAccessories);
				}
			}

			std::uint32_t retryAttemptCount = 0;
			{
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
					retryAttemptCount = it->second.retryAttempts;
					it->second.headgearHiddenByExternalMod = false;
					CancelHelmetRetry(it->second);
				}
			}

			if (fromHelmetRetry && Settings::IsDebugLogging()) {
				logs::info(
					"  [HelmetRetry] Actor 0x{:08X} '{}' (0x{:08X}) 3D attached on attempt #{}; anti-clipping applied",
					actorID,
					SafeStr(fitGear->GetName()),
					fitGear->GetFormID(),
					retryAttemptCount);
			}

			if (isPlayer) {
				if (auto* player = RE::PlayerCharacter::GetSingleton()) {
					InspectSmpHairAndStartProbe(
						player,
						discovery.allGeoms,
						std::format("EQUIPPED '{}'", SafeStr(fitGear->GetName())));
				}
			}
			return;
		}

		// Helmet 3D returned 0 triangles (still streaming/attaching, or hidden by external mod like HT2/DAV)
		const bool fromBipedChange =
			a_reason && (std::string_view(a_reason).find("Biped3DChanged") != std::string_view::npos);
		if (!a_fromRetry && fromBipedChange) {
			HairSolver::RestoreActorHair(actorID);
			{
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
					auto& track = it->second;
					track.openHeadgearActive = false;
					track.headgearHiddenByExternalMod = true;
					RestoreHoodCulledAccessories(track);
					CancelHelmetRetry(track);
				}
			}
			if (Settings::IsDebugLogging()) {
				logs::info(
					"[Biped3DMonitor] Actor 0x{:08X} '{}' 3D hidden/empty — restored hair",
					actorID,
					SafeStr(fitGear->GetName()));
			}
			return;
		}

		std::uint32_t currentAttempts = 0;
		{
			std::scoped_lock lock(g_trackerMutex);
			auto&            track = g_actorTrackers[actorID];
			if (!fromHelmetRetry) {
				track.retryHeadgearFormID = fitGear->GetFormID();
				track.retryAttempts = 0;
				track.lastRetryTime = std::chrono::steady_clock::now();
				track.retryActive = true;
			}
			currentAttempts = track.retryAttempts;
		}

		if (!fromHelmetRetry) {
			// The solver bails out before touching the hair when the new headgear has no triangles yet, so a fit
			// built for different headgear (e.g. a hood's trim when switching to a helmet) would stay on the hair
			// for the whole retry window. Helmet Toggle 2 hides a newly equipped helmet straight away, so this
			// window can last until the retries give up. Drop that stale fit now.
			if (previousHeadgearID != 0 && previousHeadgearID != fitGear->GetFormID()) {
				HairSolver::RestoreActorHair(actorID);
				if (Settings::IsDebugLogging()) {
					logs::info(
						"  [HelmetRetry] Actor 0x{:08X} dropped hair fit from previous headgear 0x{:08X} while waiting for '{}' 3D",
						actorID,
						previousHeadgearID,
						SafeStr(fitGear->GetName()));
				}
			}
			if (Settings::IsDebugLogging()) {
				logs::info(
					"  [HelmetRetry] Actor 0x{:08X} '{}' (0x{:08X}) 3D not attached yet — scheduling up to {} retries (~500 ms)",
					actorID,
					SafeStr(fitGear->GetName()),
					fitGear->GetFormID(),
					kMaxHelmetRetries);
			}
		} else if (currentAttempts >= kMaxHelmetRetries) {
			const auto formID = fitGear->GetFormID();
			const auto gearName = SafeStr(fitGear->GetName());
			{
				std::scoped_lock lock(g_trackerMutex);
				if (auto it = g_actorTrackers.find(actorID); it != g_actorTrackers.end()) {
					auto& track = it->second;
					track.openHeadgearActive = false;
					track.headgearHiddenByExternalMod = true;
					RestoreHoodCulledAccessories(track);
					CancelHelmetRetry(track);
				}
			}
			HairSolver::RestoreActorHair(actorID);
			logs::warn(
				"[HelmetRetry] Gave up after {} attempts — no helmet triangles extracted for actor 0x{:08X} '{}' (0x{:08X}); restored hair",
				kMaxHelmetRetries,
				actorID,
				gearName,
				formID);
		}
	}
}
