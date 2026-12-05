// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 hasaryo
//
// This file is part of Dynamic Helmet Hair and is licensed under the
// GNU General Public License v3.0 or later with the CommonLibSSE-NG
// Modding Exception. See LICENSE.txt and EXCEPTIONS.md for details.

#include "HairSolver.h"
#include "HeadgearInspector.h"
#include "Settings.h"

#include "REX/W32/D3D11.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <queue>
#include <shared_mutex>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace DynamicHelmetHair::HairSolver
{
	namespace
	{
		constexpr float kMinRayDist = 1.0f;
		constexpr float kMinHitDist = 1.5f;
		constexpr float kMinRadius = 2.0f;
		constexpr float kTwoPi = 6.28318530717958647692f;
		constexpr float kHalfPi = 1.57079632679489661923f;

		const char* SafeStr(const char* a_str)
		{
			return (a_str && a_str[0] != '\0') ? a_str : "<unnamed>";
		}

		float HalfToFloat(std::uint16_t a_h) noexcept
		{
			const std::uint32_t sign = static_cast<std::uint32_t>(a_h & 0x8000u) << 16;
			const std::uint32_t exp = (a_h >> 10) & 0x1Fu;
			const std::uint32_t mant = a_h & 0x03FFu;

			std::uint32_t outBits = 0;
			if (exp == 0) {
				if (mant == 0) {
					outBits = sign;
				} else {
					std::uint32_t m = mant;
					std::uint32_t e = 127 - 14;
					while ((m & 0x0400u) == 0) {
						m <<= 1;
						--e;
					}
					m &= 0x03FFu;
					outBits = sign | (e << 23) | (m << 13);
				}
			} else if (exp == 31) {
				outBits = sign | 0x7F800000u | (mant << 13);
			} else {
				outBits = sign | ((exp + (127 - 15)) << 23) | (mant << 13);
			}
			return std::bit_cast<float>(outBits);
		}

		std::uint16_t FloatToHalf(float a_f) noexcept
		{
			const std::uint32_t bits = std::bit_cast<std::uint32_t>(a_f);
			const std::uint16_t sign = static_cast<std::uint16_t>((bits >> 16) & 0x8000u);
			const std::int32_t  exp = static_cast<std::int32_t>((bits >> 23) & 0xFFu) - 127 + 15;
			std::uint32_t       mant = bits & 0x007FFFFFu;

			if (exp <= 0) {
				if (exp < -10) {
					return sign;
				}
				mant |= 0x00800000u;
				const std::uint32_t shift = static_cast<std::uint32_t>(14 - exp);
				std::uint32_t       halfMant = mant >> shift;
				if ((mant >> (shift - 1)) & 1u) {
					halfMant += 1u;
				}
				return static_cast<std::uint16_t>(sign | halfMant);
			}
			if (exp >= 31) {
				return static_cast<std::uint16_t>(sign | 0x7BFFu);
			}
			return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exp) << 10) | (mant >> 13));
		}

		struct AABB
		{
			RE::NiPoint3 min{
				(std::numeric_limits<float>::max)(),
				(std::numeric_limits<float>::max)(),
				(std::numeric_limits<float>::max)()
			};
			RE::NiPoint3 max{
				(std::numeric_limits<float>::lowest)(),
				(std::numeric_limits<float>::lowest)(),
				(std::numeric_limits<float>::lowest)()
			};

			void Expand(const RE::NiPoint3& a_p) noexcept
			{
				min.x = (std::min)(min.x, a_p.x);
				min.y = (std::min)(min.y, a_p.y);
				min.z = (std::min)(min.z, a_p.z);
				max.x = (std::max)(max.x, a_p.x);
				max.y = (std::max)(max.y, a_p.y);
				max.z = (std::max)(max.z, a_p.z);
			}

			void Expand(const AABB& a_other) noexcept
			{
				if (!a_other.IsValid()) {
					return;
				}
				Expand(a_other.min);
				Expand(a_other.max);
			}

			[[nodiscard]] bool IsValid() const noexcept
			{
				return min.x <= max.x && min.y <= max.y && min.z <= max.z;
			}

			[[nodiscard]] RE::NiPoint3 Centroid() const noexcept
			{
				return RE::NiPoint3(
					0.5f * (min.x + max.x),
					0.5f * (min.y + max.y),
					0.5f * (min.z + max.z));
			}

			[[nodiscard]] int LongestAxis() const noexcept
			{
				const float dx = max.x - min.x;
				const float dy = max.y - min.y;
				const float dz = max.z - min.z;
				if (dx >= dy && dx >= dz) {
					return 0;
				}
				return (dy >= dz) ? 1 : 2;
			}

			[[nodiscard]] bool IntersectRay(
				const RE::NiPoint3& a_orig,
				const RE::NiPoint3& a_invDir,
				float               a_tMax,
				float&              a_outTEntry) const noexcept
			{
				float tmin = 0.0f;
				float tmax = a_tMax;

				for (int axis = 0; axis < 3; ++axis) {
					const float invD = a_invDir[axis];
					float       t0 = (min[axis] - a_orig[axis]) * invD;
					float       t1 = (max[axis] - a_orig[axis]) * invD;
					if (invD < 0.0f) {
						std::swap(t0, t1);
					}
					tmin = t0 > tmin ? t0 : tmin;
					tmax = t1 < tmax ? t1 : tmax;
					if (tmax < tmin) {
						return false;
					}
				}

				a_outTEntry = tmin;
				return true;
			}

			[[nodiscard]] bool IntersectRayRange(
				const RE::NiPoint3& a_orig,
				const RE::NiPoint3& a_invDir,
				float               a_tMin,
				float               a_tMax,
				float&              a_outTEntry,
				float&              a_outTExit) const noexcept
			{
				float tmin = a_tMin;
				float tmax = a_tMax;

				for (int axis = 0; axis < 3; ++axis) {
					const float invD = a_invDir[axis];
					float       t0 = (min[axis] - a_orig[axis]) * invD;
					float       t1 = (max[axis] - a_orig[axis]) * invD;
					if (invD < 0.0f) {
						std::swap(t0, t1);
					}
					tmin = t0 > tmin ? t0 : tmin;
					tmax = t1 < tmax ? t1 : tmax;
					if (tmax < tmin) {
						return false;
					}
				}

				a_outTEntry = tmin;
				a_outTExit = tmax;
				return true;
			}
		};

		struct Triangle
		{
			RE::NiPoint3 v0;
			RE::NiPoint3 v1;
			RE::NiPoint3 v2;
			RE::NiPoint3 centroid;
			AABB         bounds;
		};

		struct BVHNode
		{
			AABB          bounds;
			std::uint32_t leftFirst{ 0 };
			std::uint32_t triCount{ 0 };
		};

		bool IntersectTriangleDoubleSided(
			const RE::NiPoint3& a_orig,
			const RE::NiPoint3& a_dir,
			const Triangle&     a_tri,
			float               a_tMin,
			float               a_tMax,
			float&              a_outT) noexcept
		{
			constexpr float kDetEps = 1e-8f;
			constexpr float kBaryEps = 1e-5f;

			const RE::NiPoint3 e1 = a_tri.v1 - a_tri.v0;
			const RE::NiPoint3 e2 = a_tri.v2 - a_tri.v0;
			const RE::NiPoint3 pvec = a_dir.Cross(e2);
			const float        det = e1.Dot(pvec);

			if (std::abs(det) < kDetEps) {
				return false;
			}

			const float        invDet = 1.0f / det;
			const RE::NiPoint3 tvec = a_orig - a_tri.v0;
			const float        u = tvec.Dot(pvec) * invDet;
			if (u < -kBaryEps || u > 1.0f + kBaryEps) {
				return false;
			}

			const RE::NiPoint3 qvec = tvec.Cross(e1);
			const float        v = a_dir.Dot(qvec) * invDet;
			if (v < -kBaryEps || (u + v) > 1.0f + kBaryEps) {
				return false;
			}

			const float t = e2.Dot(qvec) * invDet;
			if (t <= a_tMin || t >= a_tMax) {
				return false;
			}

			a_outT = t;
			return true;
		}

		class HelmetBVH
		{
		public:
			void Build(std::vector<Triangle> a_tris)
			{
				_tris = std::move(a_tris);
				_nodes.clear();
				if (_tris.empty()) {
					return;
				}

				_nodes.reserve(_tris.size() * 2);
				_nodes.emplace_back();
				BuildRecursive(0, 0, static_cast<std::uint32_t>(_tris.size()));
			}

			[[nodiscard]] bool Empty() const noexcept { return _nodes.empty(); }

			[[nodiscard]] bool IntersectClosest(
				const RE::NiPoint3& a_orig,
				const RE::NiPoint3& a_dir,
				float               a_tMin,
				float               a_tMax,
				float&              a_outT) const noexcept
			{
				if (_nodes.empty()) {
					return false;
				}

				const RE::NiPoint3 invDir(
					std::abs(a_dir.x) > 1e-12f ? (1.0f / a_dir.x) : 1e30f,
					std::abs(a_dir.y) > 1e-12f ? (1.0f / a_dir.y) : 1e30f,
					std::abs(a_dir.z) > 1e-12f ? (1.0f / a_dir.z) : 1e30f);

				float rootEntry = 0.0f;
				if (!_nodes[0].bounds.IntersectRay(a_orig, invDir, a_tMax, rootEntry)) {
					return false;
				}

				std::uint32_t stack[64]{};
				std::uint32_t sp = 0;
				stack[sp++] = 0;

				float closestT = a_tMax;
				bool  hit = false;

				while (sp > 0) {
					const auto& node = _nodes[stack[--sp]];
					if (node.triCount > 0) {
						const std::uint32_t end = node.leftFirst + node.triCount;
						for (std::uint32_t i = node.leftFirst; i < end; ++i) {
							float t = 0.0f;
							if (IntersectTriangleDoubleSided(a_orig, a_dir, _tris[i], a_tMin, closestT, t)) {
								closestT = t;
								hit = true;
							}
						}
						continue;
					}

					const std::uint32_t leftIdx = node.leftFirst;
					const std::uint32_t rightIdx = node.leftFirst + 1;

					float      tLeft = 0.0f;
					float      tRight = 0.0f;
					const bool hitLeft = _nodes[leftIdx].bounds.IntersectRay(a_orig, invDir, closestT, tLeft);
					const bool hitRight = _nodes[rightIdx].bounds.IntersectRay(a_orig, invDir, closestT, tRight);

					if (hitLeft && hitRight) {
						if (tLeft < tRight) {
							if (sp < 64) stack[sp++] = rightIdx;
							if (sp < 64) stack[sp++] = leftIdx;
						} else {
							if (sp < 64) stack[sp++] = leftIdx;
							if (sp < 64) stack[sp++] = rightIdx;
						}
					} else if (hitLeft) {
						if (sp < 64) stack[sp++] = leftIdx;
					} else if (hitRight) {
						if (sp < 64) stack[sp++] = rightIdx;
					}
				}

				if (hit) {
					a_outT = closestT;
				}
				return hit;
			}

			[[nodiscard]] bool IntersectFarthest(
				const RE::NiPoint3& a_orig,
				const RE::NiPoint3& a_dir,
				float               a_tMin,
				float               a_tMax,
				float&              a_outT) const noexcept
			{
				if (_nodes.empty()) {
					return false;
				}

				const RE::NiPoint3 invDir(
					std::abs(a_dir.x) > 1e-12f ? (1.0f / a_dir.x) : 1e30f,
					std::abs(a_dir.y) > 1e-12f ? (1.0f / a_dir.y) : 1e30f,
					std::abs(a_dir.z) > 1e-12f ? (1.0f / a_dir.z) : 1e30f);

				float rootEntry = 0.0f;
				float rootExit = 0.0f;
				if (!_nodes[0].bounds.IntersectRayRange(a_orig, invDir, a_tMin, a_tMax, rootEntry, rootExit)) {
					return false;
				}

				std::uint32_t stack[64]{};
				std::uint32_t sp = 0;
				stack[sp++] = 0;

				float farthestT = a_tMin;
				bool  hit = false;

				while (sp > 0) {
					const auto& node = _nodes[stack[--sp]];
					if (node.triCount > 0) {
						const std::uint32_t end = node.leftFirst + node.triCount;
						for (std::uint32_t i = node.leftFirst; i < end; ++i) {
							float t = 0.0f;
							if (IntersectTriangleDoubleSided(a_orig, a_dir, _tris[i], farthestT, a_tMax, t)) {
								farthestT = t;
								hit = true;
							}
						}
						continue;
					}

					const std::uint32_t leftIdx = node.leftFirst;
					const std::uint32_t rightIdx = node.leftFirst + 1;

					float      lEntry = 0.0f, lExit = 0.0f;
					float      rEntry = 0.0f, rExit = 0.0f;
					const bool hitLeft = _nodes[leftIdx].bounds.IntersectRayRange(a_orig, invDir, farthestT, a_tMax, lEntry, lExit);
					const bool hitRight = _nodes[rightIdx].bounds.IntersectRayRange(a_orig, invDir, farthestT, a_tMax, rEntry, rExit);

					if (hitLeft && hitRight) {
						if (lExit > rExit) {
							if (sp < 64) stack[sp++] = rightIdx;
							if (sp < 64) stack[sp++] = leftIdx;
						} else {
							if (sp < 64) stack[sp++] = leftIdx;
							if (sp < 64) stack[sp++] = rightIdx;
						}
					} else if (hitLeft) {
						if (sp < 64) stack[sp++] = leftIdx;
					} else if (hitRight) {
						if (sp < 64) stack[sp++] = rightIdx;
					}
				}

				if (hit) {
					a_outT = farthestT;
				}
				return hit;
			}

		private:
			void BuildRecursive(std::uint32_t a_nodeIdx, std::uint32_t a_first, std::uint32_t a_count)
			{
				AABB nodeBounds;
				AABB centroidBounds;
				for (std::uint32_t i = a_first; i < a_first + a_count; ++i) {
					nodeBounds.Expand(_tris[i].bounds);
					centroidBounds.Expand(_tris[i].centroid);
				}

				_nodes[a_nodeIdx].bounds = nodeBounds;

				if (a_count <= 4) {
					_nodes[a_nodeIdx].leftFirst = a_first;
					_nodes[a_nodeIdx].triCount = a_count;
					return;
				}

				const int axis = centroidBounds.LongestAxis();
				if (centroidBounds.max[axis] - centroidBounds.min[axis] < 1e-6f) {
					_nodes[a_nodeIdx].leftFirst = a_first;
					_nodes[a_nodeIdx].triCount = a_count;
					return;
				}

				const std::uint32_t mid = a_first + (a_count / 2);
				std::nth_element(
					_tris.begin() + a_first,
					_tris.begin() + mid,
					_tris.begin() + a_first + a_count,
					[axis](const Triangle& a_a, const Triangle& a_b) {
						return a_a.centroid[axis] < a_b.centroid[axis];
					});

				const std::uint32_t leftIdx = static_cast<std::uint32_t>(_nodes.size());
				_nodes.emplace_back();
				_nodes.emplace_back();

				_nodes[a_nodeIdx].leftFirst = leftIdx;
				_nodes[a_nodeIdx].triCount = 0;

				BuildRecursive(leftIdx, a_first, mid - a_first);
				BuildRecursive(leftIdx + 1, mid, (a_first + a_count) - mid);
			}

			std::vector<Triangle> _tris;
			std::vector<BVHNode>  _nodes;
		};

		struct HairBackup
		{
			std::string                            shapeName;
			RE::NiPointer<RE::BSDynamicTriShape>   shapeRef;
			const void*                            dynamicDataPtr{ nullptr };
			std::uint32_t                          vertexCount{ 0 };
			std::vector<RE::NiPoint3>              originalPositions;
			std::vector<float>                     originalW;
			std::vector<std::array<float, 4>>      deformedVec4;
			std::uint32_t                          sentinelIndex{ 0 };
			bool                                   isDeformed{ false };
			bool                                   hasActiveDeformation{ false };
		};

		struct StaticHairVBBackup
		{
			std::string                            shapeName;
			RE::NiPointer<RE::BSGeometry>          shapeRef;
			REX::W32::ID3D11Buffer*                origVB{ nullptr };
			REX::W32::ID3D11Buffer*                deformedVB{ nullptr };
			std::vector<RE::BSGraphics::TriShape*> patchedTriShapes;
		};

		struct HairIBBackup
		{
			std::string                   shapeName;
			RE::NiPointer<RE::BSGeometry> shapeRef;
			REX::W32::ID3D11Buffer*       origIB{ nullptr };
			REX::W32::ID3D11Buffer*       culledIB{ nullptr };
			RE::BSGraphics::TriShape*     triShape{ nullptr };
		};

		struct ActorSolverState
		{
			RE::BSFaceGenNiNode*                                        faceNode{ nullptr };
			std::unordered_map<const RE::BSDynamicTriShape*, HairBackup> dynamicBackups;
			std::vector<StaticHairVBBackup>                             staticBackups;
			std::vector<HairIBBackup>                                   ibBackups;
			bool                                                        hasActiveDynamicDeformation{ false };
		};

		std::shared_mutex                                               g_cacheMutex;
		std::unordered_map<RE::FormID, ActorSolverState>                g_actorStates;
		std::unordered_map<const RE::BSFaceGenNiNode*, RE::FormID>      g_activeFaceNodeToActor;
		std::unordered_map<const RE::BSGraphics::TriShape*, RE::FormID> g_patchedStaticVBToActor;
		std::unordered_map<const RE::BSGraphics::TriShape*, RE::FormID> g_patchedIBToActor;
		std::atomic<std::uint32_t>                                      g_activeDeformationCount{ 0 };
		std::atomic<const RE::BSFaceGenNiNode*>                         g_singleActiveFaceNode{ nullptr };

		// Captured from hooks that only run on the game's main thread; default-constructed until first seen.
		std::atomic<std::thread::id> g_mainThreadId{};
		std::atomic<std::uint32_t>   g_offMainThreadWarnings{ 0 };
		constexpr std::uint32_t      kMaxOffMainThreadWarnings = 20;

		std::mutex                            g_logMutex;
		std::uint64_t                         g_totalSentinelTriggers{ 0 };
		std::uint64_t                         g_summaryTriggerCount{ 0 };
		std::chrono::steady_clock::time_point g_lastSummaryTime = std::chrono::steady_clock::now();
		const char*                           g_lastSummaryHook{ "" };
		float                                 g_lastSummaryDelta{ 0.0f };

		void RefreshActiveFaceNodeIndexLocked()
		{
			g_activeFaceNodeToActor.clear();
			std::uint32_t        activeCount = 0;
			RE::BSFaceGenNiNode* singleNode = nullptr;

			for (auto& [actorID, state] : g_actorStates) {
				bool anyActive = false;
				for (const auto& [_, entry] : state.dynamicBackups) {
					if (entry.hasActiveDeformation) {
						anyActive = true;
						break;
					}
				}
				state.hasActiveDynamicDeformation = anyActive;
				if (anyActive && state.faceNode) {
					g_activeFaceNodeToActor.emplace(state.faceNode, actorID);
					singleNode = state.faceNode;
					++activeCount;
				}
			}

			g_singleActiveFaceNode.store(activeCount == 1 ? singleNode : nullptr, std::memory_order_release);
			g_activeDeformationCount.store(activeCount, std::memory_order_release);
		}

		void RestoreActorStaticHairLocked(
			RE::FormID                                        a_actorID,
			ActorSolverState&                                 a_state,
			std::vector<std::pair<std::string, std::size_t>>& a_outLogs)
		{
			if (!a_state.staticBackups.empty()) {
				WarnIfOffMainThread("RestoreActorStaticHair", a_actorID);
			}
			for (auto& entry : a_state.staticBackups) {
				for (auto* td : entry.patchedTriShapes) {
					if (td && td->vertexBuffer == entry.deformedVB) {
						td->vertexBuffer = entry.origVB;
					}
					if (td) {
						auto it = g_patchedStaticVBToActor.find(td);
						if (it != g_patchedStaticVBToActor.end() && it->second == a_actorID) {
							g_patchedStaticVBToActor.erase(it);
						}
					}
				}
				if (entry.deformedVB) {
					entry.deformedVB->Release();
					entry.deformedVB = nullptr;
				}
				if (entry.origVB) {
					entry.origVB->Release();
					entry.origVB = nullptr;
				}
				a_outLogs.emplace_back(std::move(entry.shapeName), entry.patchedTriShapes.size());
				entry.shapeRef.reset();
			}
			a_state.staticBackups.clear();
		}

		void RestoreActorIBsLocked(
			RE::FormID                a_actorID,
			ActorSolverState&         a_state,
			std::vector<std::string>& a_outLogs)
		{
			if (!a_state.ibBackups.empty()) {
				WarnIfOffMainThread("RestoreActorIBs", a_actorID);
			}
			for (auto& entry : a_state.ibBackups) {
				if (entry.triShape && entry.triShape->indexBuffer == entry.culledIB) {
					entry.triShape->indexBuffer = entry.origIB;
				}
				if (entry.triShape) {
					auto it = g_patchedIBToActor.find(entry.triShape);
					if (it != g_patchedIBToActor.end() && it->second == a_actorID) {
						g_patchedIBToActor.erase(it);
					}
				}
				if (entry.culledIB) {
					entry.culledIB->Release();
					entry.culledIB = nullptr;
				}
				if (entry.origIB) {
					entry.origIB->Release();
					entry.origIB = nullptr;
				}
				if (!entry.shapeName.empty()) {
					a_outLogs.push_back(std::move(entry.shapeName));
				}
				entry.shapeRef.reset();
			}
			a_state.ibBackups.clear();
		}

		bool IsAttachedUnderNode(const RE::NiNode* a_root, const RE::NiAVObject* a_target, int a_depth = 0) noexcept
		{
			if (!a_root || !a_target || a_depth > 4) {
				return false;
			}
			for (const auto& child : a_root->GetChildren()) {
				const auto* obj = child.get();
				if (!obj) {
					continue;
				}
				if (obj == a_target) {
					return true;
				}
				if (const auto* childNode = const_cast<RE::NiAVObject*>(obj)->AsNode()) {
					if (IsAttachedUnderNode(childNode, a_target, a_depth + 1)) {
						return true;
					}
				}
			}
			return false;
		}

		bool FindHeadBoneSkinToBone(RE::BSGeometry* a_geom, RE::NiTransform& a_outSkinToBone)
		{
			if (!a_geom) {
				return false;
			}

			const auto* skinInst = a_geom->GetGeometryRuntimeData().skinInstance.get();
			const auto* skinData = skinInst ? skinInst->skinData.get() : nullptr;
			if (!skinInst || !skinData || !skinInst->bones) {
				return false;
			}

			const std::uint32_t boneCount = skinData->GetBoneCount();
			if (boneCount == 0 || boneCount >= 1024) {
				return false;
			}

			for (std::uint32_t i = 0; i < boneCount; ++i) {
				const auto* bone = skinInst->bones[i];
				if (bone && bone->name == "NPC Head [Head]") {
					a_outSkinToBone = skinData->GetBoneDataSkinToBone(i);
					return true;
				}
			}

			return false;
		}

		std::uint32_t ComputePositionByteWidth(RE::BSGraphics::VertexDesc& a_vdesc, std::uint32_t a_stride)
		{
			using Attr = RE::BSGraphics::Vertex::Attribute;
			const std::uint32_t posOff = a_vdesc.GetAttributeOffset(Attr::VA_POSITION);
			std::uint32_t       nextOff = a_stride;

			constexpr std::array<Attr, 7> kOtherAttrs{
				Attr::VA_TEXCOORD0,
				Attr::VA_TEXCOORD1,
				Attr::VA_NORMAL,
				Attr::VA_BINORMAL,
				Attr::VA_COLOR,
				Attr::VA_SKINNING,
				Attr::VA_EYEDATA
			};

			for (const auto attr : kOtherAttrs) {
				// Offsets of absent attributes are not meaningful; only present ones bound the position slot.
				if (!a_vdesc.HasFlag(static_cast<RE::BSGraphics::Vertex::Flags>(1u << static_cast<std::uint32_t>(attr)))) {
					continue;
				}
				const std::uint32_t off = a_vdesc.GetAttributeOffset(attr);
				if (off > posOff && off < nextOff) {
					nextOff = off;
				}
			}

			return (nextOff > posOff) ? (nextOff - posOff) : 0u;
		}

		// The measured slot width is authoritative: an 8-byte slot holds half-float x/y/z/w even on a
		// VF_SKINNED shape, and reading 12 bytes as floats would run into the next attribute (UVs).
		// Only when the width cannot be measured fall back to the vertex-format flags.
		bool IsFloatPositionLayout(const RE::BSGraphics::VertexDesc& a_vdesc, std::uint32_t a_posByteWidth)
		{
			if (a_posByteWidth >= 12) {
				return true;
			}
			if (a_posByteWidth >= 6) {
				return false;
			}
			return a_vdesc.HasFlag(RE::BSGraphics::Vertex::VF_FULLPREC) ||
			       a_vdesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED);
		}

		// Returns a_idxCount shape-global vertex indices for one skin partition, or an empty vector when
		// they cannot be derived safely. rawIndexData is the GPU index data itself (already global). The
		// NiSkinPartition triList is partition-local and must go through vertexMap; it is only treated as
		// already-global when some index is outside the partition's local range. Every derived index is
		// bounds-checked against a_vertCount, the vertex count of the shape's vertex buffer.
		std::vector<std::uint16_t> BuildGlobalPartitionIndices(
			const std::uint16_t* a_rawIndexData,
			const std::uint16_t* a_triList,
			const std::uint16_t* a_vertexMap,
			std::uint32_t        a_partVerts,
			std::uint32_t        a_idxCount,
			std::uint32_t        a_vertCount)
		{
			std::vector<std::uint16_t> out;
			if (a_idxCount == 0) {
				return out;
			}

			if (a_rawIndexData) {
				out.assign(a_rawIndexData, a_rawIndexData + a_idxCount);
				return out;
			}

			if (!a_triList || a_vertCount == 0) {
				return out;
			}

			bool isLocal = a_vertexMap != nullptr && a_partVerts > 0;
			if (isLocal) {
				for (std::uint32_t k = 0; k < a_idxCount; ++k) {
					if (a_triList[k] >= a_partVerts) {
						isLocal = false;
						break;
					}
				}
			}

			out.resize(a_idxCount);
			for (std::uint32_t k = 0; k < a_idxCount; ++k) {
				const std::uint16_t idx = isLocal ? a_vertexMap[a_triList[k]] : a_triList[k];
				if (idx >= a_vertCount) {
					out.clear();
					return out;
				}
				out[k] = idx;
			}
			return out;
		}

		void ExtractShapeTriangles(
			RE::BSGeometry*                                      a_geom,
			const RE::NiTransform&                               a_skinToHeadBone,
			bool                                                 a_filterBodySlotTriangles,
			std::unordered_set<const RE::BSGraphics::TriShape*>& a_seenTriShapes,
			std::vector<Triangle>&                               a_outTris,
			AABB&                                                a_outAABB)
		{
			const auto* skinInst = a_geom->GetGeometryRuntimeData().skinInstance.get();
			const auto* skinPart = skinInst ? skinInst->skinPartition.get() : nullptr;
			if (!skinPart || !skinPart->partitions.data() || skinPart->numPartitions == 0) {
				return;
			}

			const auto*         parts = skinPart->partitions.data();
			const std::uint32_t numParts = (std::min)(skinPart->numPartitions, 256u);

			for (std::uint32_t p = 0; p < numParts; ++p) {
				const auto& part = parts[p];
				auto*       td = part.buffData;
				if (!td || !a_seenTriShapes.insert(td).second) {
					continue;
				}

				if (!td->rawVertexData) {
					logs::warn(
						"  [HelmetExtract] '{}' part[{}] has rawVertexData=null — skipping",
						SafeStr(a_geom->name.c_str()),
						p);
					continue;
				}

				auto          vdesc = td->vertexDesc;
				std::uint32_t actualStride = vdesc.GetSize();
				std::uint32_t vbBytes = 0;
				if (td->vertexBuffer) {
					REX::W32::D3D11_BUFFER_DESC vbDesc{};
					td->vertexBuffer->GetDesc(&vbDesc);
					vbBytes = vbDesc.byteWidth;
				}

				std::uint32_t vertCount = skinPart->vertexCount > 0 ? skinPart->vertexCount : static_cast<std::uint32_t>(part.vertices);
				if (vertCount == 0 && actualStride > 0 && vbBytes > 0) {
					vertCount = vbBytes / actualStride;
				}
				if (vertCount > 0 && vbBytes > 0 && (vbBytes % vertCount) == 0) {
					actualStride = vbBytes / vertCount;
				}

				if (vertCount == 0 || actualStride < 6) {
					continue;
				}

				const std::uint32_t posOff = vdesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_POSITION);
				const std::uint32_t posByteWidth = ComputePositionByteWidth(vdesc, actualStride);
				const bool          isFloatPos = IsFloatPositionLayout(vdesc, posByteWidth);

				if ((isFloatPos && posOff + 12 > actualStride) || (!isFloatPos && posOff + 6 > actualStride)) {
					logs::warn(
						"  [HelmetExtract] '{}' invalid vertex layout stride={} posOff={} isFloat={}",
						SafeStr(a_geom->name.c_str()),
						actualStride,
						posOff,
						isFloatPos);
					continue;
				}

				std::uint32_t triCount = part.triangles;
				if (td->rawIndexData && td->indexBuffer) {
					REX::W32::D3D11_BUFFER_DESC ibDesc{};
					td->indexBuffer->GetDesc(&ibDesc);
					if (ibDesc.byteWidth >= 6) {
						triCount = ibDesc.byteWidth / (sizeof(std::uint16_t) * 3);
					}
				}

				// triList is partition-local; map it to the shape-global indices headVerts is built from.
				const std::vector<std::uint16_t> partIndices = BuildGlobalPartitionIndices(
					td->rawIndexData,
					part.triList,
					part.vertexMap,
					part.vertices,
					triCount * 3u,
					vertCount);
				if (triCount == 0 || partIndices.size() != static_cast<std::size_t>(triCount) * 3u) {
					continue;
				}
				const std::uint16_t* idxPtr = partIndices.data();

				std::vector<RE::NiPoint3> headVerts(vertCount);
				std::vector<bool>         validVert(vertCount, false);
				const auto*               vtxBase = td->rawVertexData;

				for (std::uint32_t v = 0; v < vertCount; ++v) {
					const auto* vp = vtxBase + static_cast<std::size_t>(v) * actualStride + posOff;
					float       x = 0.0f, y = 0.0f, z = 0.0f;
					if (isFloatPos) {
						std::memcpy(&x, vp + 0, sizeof(float));
						std::memcpy(&y, vp + 4, sizeof(float));
						std::memcpy(&z, vp + 8, sizeof(float));
					} else {
						std::uint16_t hx = 0, hy = 0, hz = 0;
						std::memcpy(&hx, vp + 0, sizeof(std::uint16_t));
						std::memcpy(&hy, vp + 2, sizeof(std::uint16_t));
						std::memcpy(&hz, vp + 4, sizeof(std::uint16_t));
						x = HalfToFloat(hx);
						y = HalfToFloat(hy);
						z = HalfToFloat(hz);
					}

					if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
						headVerts[v] = a_skinToHeadBone * RE::NiPoint3(x, y, z);
						validVert[v] = true;
					}
				}

				std::uint32_t addedTris = 0;
				for (std::uint32_t t = 0; t < triCount; ++t) {
					const std::uint16_t i0 = idxPtr[t * 3 + 0];
					const std::uint16_t i1 = idxPtr[t * 3 + 1];
					const std::uint16_t i2 = idxPtr[t * 3 + 2];
					if (i0 >= vertCount || i1 >= vertCount || i2 >= vertCount) {
						continue;
					}
					if (!validVert[i0] || !validVert[i1] || !validVert[i2]) {
						continue;
					}

					const auto& p0 = headVerts[i0];
					const auto& p1 = headVerts[i1];
					const auto& p2 = headVerts[i2];
					if (a_filterBodySlotTriangles &&
					    p0.z < -24.0f && p1.z < -24.0f && p2.z < -24.0f) {
						continue;
					}
					if ((p1 - p0).Cross(p2 - p0).SqrLength() < 1e-10f) {
						continue;
					}

					Triangle tri;
					tri.v0 = p0;
					tri.v1 = p1;
					tri.v2 = p2;
					tri.centroid = RE::NiPoint3(
						(p0.x + p1.x + p2.x) * (1.0f / 3.0f),
						(p0.y + p1.y + p2.y) * (1.0f / 3.0f),
						(p0.z + p1.z + p2.z) * (1.0f / 3.0f));
					tri.bounds.Expand(p0);
					tri.bounds.Expand(p1);
					tri.bounds.Expand(p2);

					a_outAABB.Expand(tri.bounds);
					a_outTris.push_back(tri);
					++addedTris;
				}

				if (Settings::IsDebugLogging()) {
					logs::info(
						"  [HelmetExtract] '{}' part[{}] verts={} trisAdded={}/{} stride={} posOff={} posBytes={} floatPos={} v0Head=({:.2f}, {:.2f}, {:.2f})",
						SafeStr(a_geom->name.c_str()),
						p,
						vertCount,
						addedTris,
						triCount,
						actualStride,
						posOff,
						posByteWidth,
						isFloatPos,
						headVerts[0].x,
						headVerts[0].y,
						headVerts[0].z);
				}
			}
		}

		std::vector<Triangle> ExtractHelmetTrianglesInHeadSpace(
			RE::Actor*         a_actor,
			RE::TESObjectARMO* a_openHeadgear,
			bool               a_filterBodySlotTriangles,
			AABB&              a_outHelmetAABB)
		{
			std::vector<Triangle> tris;
			if (!a_actor || !a_openHeadgear) {
				return tris;
			}

			const auto& biped = a_actor->GetBiped(false);
			if (!biped) {
				return tris;
			}

			std::unordered_set<const RE::NiAVObject*>           seenClones;
			std::unordered_set<const RE::BSGraphics::TriShape*> seenTriShapes;

			for (std::uint32_t i = 0; i < RE::BIPED_OBJECTS::kEditorTotal; ++i) {
				const auto& bipObj = biped->objects[i];
				if (bipObj.item != a_openHeadgear || !bipObj.partClone) {
					continue;
				}

				auto* clone = bipObj.partClone.get();
				if (!seenClones.insert(clone).second) {
					continue;
				}

				RE::BSVisit::TraverseScenegraphGeometries(clone, [&](RE::BSGeometry* a_geom) {
					if (!a_geom || a_geom->GetAppCulled()) {
						return RE::BSVisit::BSVisitControl::kContinue;
					}

					RE::NiTransform skinToHeadBone;
					if (!FindHeadBoneSkinToBone(a_geom, skinToHeadBone)) {
						if (Settings::IsDebugLogging()) {
							logs::info(
								"  [HelmetExtract] '{}' has no 'NPC Head [Head]' bone — skipping",
								SafeStr(a_geom->name.c_str()));
						}
						return RE::BSVisit::BSVisitControl::kContinue;
					}

					ExtractShapeTriangles(
						a_geom,
						skinToHeadBone,
						a_filterBodySlotTriangles,
						seenTriShapes,
						tris,
						a_outHelmetAABB);
					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}

			return tris;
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

		RE::NiPoint3 BuildHeadContextInHeadSpace(
			RE::Actor*           a_actor,
			RE::BSFaceGenNiNode* a_faceNode,
			const AABB&          a_helmetAABB,
			HelmetBVH&           a_outHeadBVH,
			std::size_t&         a_outHeadTriCount)
		{
			a_outHeadTriCount = 0;
			RE::BSDynamicTriShape* headShape = nullptr;

			if (a_actor && a_faceNode) {
				if (auto* npc = a_actor->GetActorBase()) {
					auto* facePart = npc->GetCurrentHeadPartByType(RE::BGSHeadPart::HeadPartType::kFace);
					if (!facePart) {
						facePart = npc->GetHeadPartByType(RE::BGSHeadPart::HeadPartType::kFace);
					}
					if (facePart) {
						if (auto* obj = a_faceNode->GetObjectByName(facePart->formEditorID)) {
							headShape = obj->AsDynamicTriShape();
						}
					}
				}

				if (!headShape) {
					for (const auto& child : a_faceNode->GetChildren()) {
						if (!child) {
							continue;
						}
						if (auto* dyn = child->AsDynamicTriShape()) {
							if (ContainsCaseInsensitive(SafeStr(dyn->name.c_str()), "Head")) {
								headShape = dyn;
								break;
							}
						}
					}
				}
			}

			if (headShape) {
				RE::NiTransform skinToHeadBone;
				if (FindHeadBoneSkinToBone(headShape, skinToHeadBone)) {
					const auto                vertCount = headShape->GetTrishapeRuntimeData().vertexCount;
					auto&                     dynData = headShape->GetDynamicTrishapeRuntimeData();
					AABB                      headAABB;
					std::vector<RE::NiPoint3> headVerts;
					std::vector<bool>         validVert;

					{
						RE::BSSpinLockGuard locker(dynData.lock);
						if (dynData.dynamicData && vertCount > 0 &&
						    dynData.dataSize >= static_cast<std::uint32_t>(vertCount) * 16u) {
							headVerts.resize(vertCount);
							validVert.resize(vertCount, false);
							const auto* floats = static_cast<const float*>(dynData.dynamicData);
							for (std::uint16_t i = 0; i < vertCount; ++i) {
								const float x = floats[i * 4 + 0];
								const float y = floats[i * 4 + 1];
								const float z = floats[i * 4 + 2];
								if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
									const RE::NiPoint3 pHead = skinToHeadBone * RE::NiPoint3(x, y, z);
									headVerts[i] = pHead;
									validVert[i] = true;
									headAABB.Expand(pHead);
								}
							}
						}
					}

					if (!headVerts.empty()) {
						std::vector<Triangle>                               headTris;
						std::unordered_set<const RE::BSGraphics::TriShape*> seenHeadTD;

						const auto appendHeadTriangles = [&](
															 const RE::BSGraphics::TriShape* a_td,
															 const std::uint16_t*            a_triList,
															 const std::uint16_t*            a_vertexMap,
															 std::uint16_t                   a_partVerts,
															 std::uint16_t                   a_partTris) {
							if (!a_td || !seenHeadTD.insert(a_td).second) {
								return;
							}

							const std::uint16_t* idxPtr = nullptr;
							std::uint32_t        triCount = a_partTris;
							bool                 useVertexMap = false;

							if (a_td->rawIndexData) {
								idxPtr = a_td->rawIndexData;
								if (a_td->indexBuffer) {
									REX::W32::D3D11_BUFFER_DESC ibDesc{};
									reinterpret_cast<REX::W32::ID3D11Buffer*>(a_td->indexBuffer)->GetDesc(&ibDesc);
									if (ibDesc.byteWidth >= 6) {
										triCount = ibDesc.byteWidth / (sizeof(std::uint16_t) * 3);
									}
								}
							} else if (a_triList && a_partTris > 0) {
								idxPtr = a_triList;
								if (a_vertexMap && a_partVerts > 0 && headVerts.size() > a_partVerts) {
									bool allInPart = true;
									for (std::uint32_t k = 0; k < static_cast<std::uint32_t>(a_partTris) * 3u; ++k) {
										if (idxPtr[k] >= a_partVerts) {
											allInPart = false;
											break;
										}
									}
									useVertexMap = allInPart;
								}
							}

							if (!idxPtr || triCount == 0) {
								return;
							}

							for (std::uint32_t t = 0; t < triCount; ++t) {
								const std::uint16_t r0 = idxPtr[t * 3 + 0];
								const std::uint16_t r1 = idxPtr[t * 3 + 1];
								const std::uint16_t r2 = idxPtr[t * 3 + 2];
								const std::uint16_t i0 = useVertexMap ? a_vertexMap[r0] : r0;
								const std::uint16_t i1 = useVertexMap ? a_vertexMap[r1] : r1;
								const std::uint16_t i2 = useVertexMap ? a_vertexMap[r2] : r2;
								if (i0 >= headVerts.size() || i1 >= headVerts.size() || i2 >= headVerts.size()) {
									continue;
								}
								if (!validVert[i0] || !validVert[i1] || !validVert[i2]) {
									continue;
								}

								const auto& p0 = headVerts[i0];
								const auto& p1 = headVerts[i1];
								const auto& p2 = headVerts[i2];
								if ((p1 - p0).Cross(p2 - p0).SqrLength() < 1e-10f) {
									continue;
								}

								Triangle tri;
								tri.v0 = p0;
								tri.v1 = p1;
								tri.v2 = p2;
								tri.centroid = RE::NiPoint3(
									(p0.x + p1.x + p2.x) * (1.0f / 3.0f),
									(p0.y + p1.y + p2.y) * (1.0f / 3.0f),
									(p0.z + p1.z + p2.z) * (1.0f / 3.0f));
								tri.bounds.Expand(p0);
								tri.bounds.Expand(p1);
								tri.bounds.Expand(p2);
								headTris.push_back(tri);
							}
						};

						const auto& geomData = headShape->GetGeometryRuntimeData();
						const auto* skinInst = geomData.skinInstance.get();
						const auto* skinPart = skinInst ? skinInst->skinPartition.get() : nullptr;
						if (skinPart && skinPart->partitions.data() && skinPart->numPartitions > 0) {
							const auto*         parts = skinPart->partitions.data();
							const std::uint32_t numParts = (std::min)(skinPart->numPartitions, 256u);
							for (std::uint32_t p = 0; p < numParts; ++p) {
								const auto& part = parts[p];
								appendHeadTriangles(part.buffData, part.triList, part.vertexMap, part.vertices, part.triangles);
							}
						}
						if (geomData.rendererData) {
							const auto& tsData = headShape->GetTrishapeRuntimeData();
							appendHeadTriangles(geomData.rendererData, nullptr, nullptr, tsData.vertexCount, tsData.triangleCount);
						}

						a_outHeadTriCount = headTris.size();
						a_outHeadBVH.Build(std::move(headTris));
					}

					if (headAABB.IsValid()) {
						const RE::NiPoint3 origin(
							0.5f * (headAABB.min.x + headAABB.max.x),
							0.5f * (headAABB.min.y + headAABB.max.y),
							headAABB.min.z + 0.55f * (headAABB.max.z - headAABB.min.z));
						if (Settings::IsDebugLogging()) {
							logs::info(
								"  [HairSolver] Skull origin O=({:.3f}, {:.3f}, {:.3f}) from '{}' headTris={} headBoneSpaceAABB min=({:.2f}, {:.2f}, {:.2f}) max=({:.2f}, {:.2f}, {:.2f})",
								origin.x, origin.y, origin.z,
								SafeStr(headShape->name.c_str()),
								a_outHeadTriCount,
								headAABB.min.x, headAABB.min.y, headAABB.min.z,
								headAABB.max.x, headAABB.max.y, headAABB.max.z);
						}
						return origin;
					}
				}
			}

			const RE::NiPoint3 fallback = a_helmetAABB.IsValid() ? a_helmetAABB.Centroid() : RE::NiPoint3(0.0f, 0.0f, 0.0f);
			logs::warn(
				"  [HairSolver] Head mesh not found; using helmet AABB centroid fallback O=({:.3f}, {:.3f}, {:.3f})",
				fallback.x, fallback.y, fallback.z);
			return fallback;
		}

		bool IsPhysicsBoneName(std::string_view a_name)
		{
			if (a_name.empty()) {
				return false;
			}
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

		bool HasSmpPhysicsBones(RE::BSGeometry* a_geom)
		{
			if (!a_geom) {
				return false;
			}
			const auto* skinInst = a_geom->GetGeometryRuntimeData().skinInstance.get();
			const auto* skinData = skinInst ? skinInst->skinData.get() : nullptr;
			if (!skinInst || !skinData || !skinInst->bones) {
				return false;
			}
			const std::uint32_t boneCount = (std::min)(skinData->GetBoneCount(), 1024u);
			for (std::uint32_t i = 0; i < boneCount; ++i) {
				const auto* bone = skinInst->bones[i];
				if (bone && IsPhysicsBoneName(bone->name.c_str())) {
					return true;
				}
			}
			return false;
		}

		// Helmet envelope over the solver's ray directions. Rays start on the skull axis: from O itself
		// above O.z (spherical) and horizontally from (O.x, O.y, z) below O.z (cylindrical). Each cell
		// holds the distance to the first helmet surface along its ray. The envelope is that field made
		// slope-limited over the head surface, a distance transform:
		//     envelope(c) = min over c' of hit(c') + slope * surfaceDistance(c, c')
		// Hair is fitted against the envelope rather than against raw per-vertex hits, so:
		//  - rays that slip through gaps (eye slits, gaps between fins or spikes) or that only meet a
		//    protrusion far out (horns, crests, wings) inherit the nearby shell distance plus a bounded
		//    slope, instead of leaving neighbouring hair unfitted and stretching the mesh between them;
		//  - below the lower rim the limit eases outward at the same slope, so hair hanging well clear of
		//    the helmet (ponytails, long back hair) is no longer dragged onto a vertical cylinder.
		struct HelmetEnvelope
		{
			static constexpr std::uint32_t kAzBins = 180;          // 2 degrees per column
			static constexpr std::uint32_t kElevRows = 45;         // 2 degrees per row, 0..90 above O.z
			static constexpr float         kZStep = 0.5f;          // row height below O.z
			static constexpr float         kRefRadius = 8.0f;      // radius at which angular steps are measured
			static constexpr float         kBelowRimExtent = 32.0f;  // rows kept below the helmet's lowest point
			static constexpr std::uint32_t kMaxLowerRows = 320;
			static constexpr float         kNoHit = 1.0e4f;

			RE::NiPoint3       origin;
			std::uint32_t      lowerRows{ 0 };
			std::uint32_t      rows{ 0 };
			std::vector<float> rawHit;
			std::vector<float> envelope;
			std::uint32_t      hitCells{ 0 };
			bool               valid{ false };

			static constexpr float AzStep() noexcept { return kTwoPi / static_cast<float>(kAzBins); }
			static constexpr float ElevStep() noexcept { return kHalfPi / static_cast<float>(kElevRows); }

			[[nodiscard]] std::size_t Cell(std::uint32_t a_row, std::uint32_t a_az) const noexcept
			{
				return static_cast<std::size_t>(a_row) * kAzBins + a_az;
			}

			[[nodiscard]] bool IsUpper(std::uint32_t a_row) const noexcept { return a_row >= lowerRows; }

			[[nodiscard]] float RowElevation(std::uint32_t a_row) const noexcept
			{
				return (static_cast<float>(a_row - lowerRows) + 0.5f) * ElevStep();
			}

			[[nodiscard]] float RowZ(std::uint32_t a_row) const noexcept
			{
				return origin.z - (static_cast<float>(lowerRows) - 0.5f - static_cast<float>(a_row)) * kZStep;
			}

			// Surface length of one azimuth step on this row.
			[[nodiscard]] float HorizontalStep(std::uint32_t a_row) const noexcept
			{
				if (IsUpper(a_row)) {
					return (std::max)(kRefRadius * std::cos(RowElevation(a_row)) * AzStep(), 1e-3f);
				}
				return kRefRadius * AzStep();
			}

			// Surface length between row a_row and row a_row + 1.
			[[nodiscard]] float VerticalStep(std::uint32_t a_row) const noexcept
			{
				const float upperStep = kRefRadius * ElevStep();
				if (a_row + 1 < lowerRows) {
					return kZStep;
				}
				if (a_row >= lowerRows) {
					return upperStep;
				}
				return 0.5f * (kZStep + upperStep);
			}

			void CellRay(std::uint32_t a_row, std::uint32_t a_az, RE::NiPoint3& a_outOrigin, RE::NiPoint3& a_outDir) const noexcept
			{
				const float az = (static_cast<float>(a_az) + 0.5f) * AzStep();
				if (IsUpper(a_row)) {
					const float elev = RowElevation(a_row);
					const float c = std::cos(elev);
					a_outOrigin = origin;
					a_outDir = RE::NiPoint3(c * std::cos(az), c * std::sin(az), std::sin(elev));
				} else {
					a_outOrigin = RE::NiPoint3(origin.x, origin.y, RowZ(a_row));
					a_outDir = RE::NiPoint3(std::cos(az), std::sin(az), 0.0f);
				}
			}

			struct Ray
			{
				RE::NiPoint3 rayOrigin;
				RE::NiPoint3 dir;
				float        dist{ 0.0f };
				float        azF{ 0.0f };
				float        rowF{ 0.0f };
			};

			// The same continuous ray model the cells use: spherical above O.z, horizontal below it.
			[[nodiscard]] bool MakeRay(const RE::NiPoint3& a_vHead, Ray& a_out) const noexcept
			{
				a_out.rayOrigin = RE::NiPoint3(origin.x, origin.y, (std::min)(origin.z, a_vHead.z));
				const RE::NiPoint3 vec = a_vHead - a_out.rayOrigin;
				a_out.dist = vec.Length();
				if (a_out.dist < kMinRayDist || rows == 0) {
					return false;
				}
				a_out.dir = vec / a_out.dist;

				const float dx = a_vHead.x - origin.x;
				const float dy = a_vHead.y - origin.y;
				float       az = std::atan2(dy, dx);
				if (az < 0.0f) {
					az += kTwoPi;
				}
				a_out.azF = az / AzStep() - 0.5f;

				float rowF = 0.0f;
				if (a_vHead.z >= origin.z) {
					const float horiz = std::sqrt(dx * dx + dy * dy);
					const float elev = std::atan2(a_vHead.z - origin.z, horiz);
					rowF = static_cast<float>(lowerRows) + elev / ElevStep() - 0.5f;
				} else {
					rowF = static_cast<float>(lowerRows) - 0.5f - (origin.z - a_vHead.z) / kZStep;
				}
				a_out.rowF = std::clamp(rowF, 0.0f, static_cast<float>(rows - 1));
				return true;
			}

			[[nodiscard]] float Sample(const std::vector<float>& a_field, float a_azF, float a_rowF) const noexcept
			{
				const float   azFloor = std::floor(a_azF);
				const float   fa = a_azF - azFloor;
				constexpr int kBins = static_cast<int>(kAzBins);
				const int     a0 = ((static_cast<int>(azFloor) % kBins) + kBins) % kBins;
				const int     a1 = (a0 + 1) % kBins;

				const float         rowFloor = std::floor(a_rowF);
				const float         fr = a_rowF - rowFloor;
				const std::uint32_t r0 = static_cast<std::uint32_t>(rowFloor);
				const std::uint32_t r1 = (std::min)(r0 + 1, rows - 1);

				const float v00 = a_field[Cell(r0, static_cast<std::uint32_t>(a0))];
				const float v01 = a_field[Cell(r0, static_cast<std::uint32_t>(a1))];
				const float v10 = a_field[Cell(r1, static_cast<std::uint32_t>(a0))];
				const float v11 = a_field[Cell(r1, static_cast<std::uint32_t>(a1))];
				const float lo = v00 + (v01 - v00) * fa;
				const float hi = v10 + (v11 - v10) * fa;
				return lo + (hi - lo) * fr;
			}
		};

		// a_holdHeight keeps hair tucked at the rim distance for that many units below each column's
		// lowest helmet hit before the envelope starts easing out. a_slope is the radial growth allowed
		// per unit of head-surface distance.
		HelmetEnvelope BuildHelmetEnvelope(
			const HelmetBVH&    a_helmetBVH,
			const RE::NiPoint3& a_origin,
			const AABB&         a_helmetAABB,
			float               a_holdHeight,
			float               a_slope,
			bool                a_debugLog)
		{
			using Env = HelmetEnvelope;

			Env env;
			env.origin = a_origin;
			if (a_helmetBVH.Empty() || !a_helmetAABB.IsValid()) {
				return env;
			}

			const auto startTime = std::chrono::steady_clock::now();

			const float zBottom = (std::min)(a_helmetAABB.min.z, a_origin.z) - Env::kBelowRimExtent;
			const auto  lowerRowsF = std::ceil((a_origin.z - zBottom) / Env::kZStep);
			env.lowerRows = static_cast<std::uint32_t>(std::clamp(lowerRowsF, 1.0f, static_cast<float>(Env::kMaxLowerRows)));
			env.rows = env.lowerRows + Env::kElevRows;
			env.rawHit.assign(static_cast<std::size_t>(env.rows) * Env::kAzBins, Env::kNoHit);

			// Rows whose horizontal ray lies entirely below the helmet cannot hit it.
			const float         zCastMin = a_helmetAABB.min.z - Env::kZStep;
			std::uint32_t       firstCastRow = 0;
			while (firstCastRow < env.lowerRows && env.RowZ(firstCastRow) < zCastMin) {
				++firstCastRow;
			}
			const std::uint32_t castRows = env.rows - firstCastRow;

			const auto castRow = [&](std::uint32_t a_row) {
				for (std::uint32_t a = 0; a < Env::kAzBins; ++a) {
					RE::NiPoint3 rayOrig;
					RE::NiPoint3 dir;
					env.CellRay(a_row, a, rayOrig, dir);
					float hitT = 0.0f;
					if (a_helmetBVH.IntersectClosest(rayOrig, dir, kMinHitDist, 64.0f, hitT)) {
						env.rawHit[env.Cell(a_row, a)] = hitT;
					}
				}
			};

			std::size_t threadCount = 1;
			if (castRows * Env::kAzBins >= 4000) {
				const std::size_t hw = static_cast<std::size_t>(std::thread::hardware_concurrency());
				threadCount = (std::min)((std::max)(std::size_t{ 1 }, hw / 2), std::size_t{ 6 });
			}
			if (threadCount > 1) {
				std::atomic<std::uint32_t> nextRow{ firstCastRow };
				const auto                 workerLoop = [&]() {
					for (;;) {
						const std::uint32_t r = nextRow.fetch_add(1, std::memory_order_relaxed);
						if (r >= env.rows) {
							break;
						}
						castRow(r);
					}
				};
				std::vector<std::thread> workers;
				workers.reserve(threadCount - 1);
				for (std::size_t t = 1; t < threadCount; ++t) {
					workers.emplace_back(workerLoop);
				}
				workerLoop();
				for (auto& w : workers) {
					w.join();
				}
			} else {
				for (std::uint32_t r = firstCastRow; r < env.rows; ++r) {
					castRow(r);
				}
			}

			for (const float h : env.rawHit) {
				if (h < Env::kNoHit) {
					++env.hitCells;
				}
			}
			if (env.hitCells == 0) {
				return env;
			}

			// Seeds: raw hits, plus each column's rim distance held for a_holdHeight below its lowest hit.
			std::vector<float> seed = env.rawHit;
			const auto         holdRows = static_cast<std::uint32_t>((std::max)(0.0f, std::round(a_holdHeight / Env::kZStep)));
			if (holdRows > 0) {
				for (std::uint32_t a = 0; a < Env::kAzBins; ++a) {
					std::uint32_t rimRow = env.rows;
					for (std::uint32_t r = 0; r < env.rows; ++r) {
						if (env.rawHit[env.Cell(r, a)] < Env::kNoHit) {
							rimRow = r;
							break;
						}
					}
					if (rimRow == env.rows || rimRow == 0) {
						continue;
					}
					const float         rimDist = env.rawHit[env.Cell(rimRow, a)];
					const std::uint32_t stop = rimRow > holdRows ? rimRow - holdRows : 0;
					for (std::uint32_t r = stop; r < rimRow; ++r) {
						seed[env.Cell(r, a)] = rimDist;
					}
				}
			}

			// Exact slope-limited distance transform over the 8-connected cell grid (azimuth wraps).
			env.envelope = std::move(seed);
			using QItem = std::pair<float, std::uint32_t>;
			std::priority_queue<QItem, std::vector<QItem>, std::greater<QItem>> queue;
			for (std::uint32_t c = 0; c < static_cast<std::uint32_t>(env.envelope.size()); ++c) {
				if (env.envelope[c] < Env::kNoHit) {
					queue.emplace(env.envelope[c], c);
				}
			}

			std::vector<float> hStep(env.rows);
			for (std::uint32_t r = 0; r < env.rows; ++r) {
				hStep[r] = env.HorizontalStep(r);
			}

			while (!queue.empty()) {
				const auto [d, c] = queue.top();
				queue.pop();
				if (d > env.envelope[c]) {
					continue;
				}
				const std::uint32_t r = c / Env::kAzBins;
				const std::uint32_t a = c % Env::kAzBins;
				for (int dr = -1; dr <= 1; ++dr) {
					if ((dr < 0 && r == 0) || (dr > 0 && r + 1 >= env.rows)) {
						continue;
					}
					const std::uint32_t nr = static_cast<std::uint32_t>(static_cast<int>(r) + dr);
					const float         v = dr == 0 ? 0.0f : env.VerticalStep((std::min)(r, nr));
					const float         h = dr == 0 ? hStep[r] : 0.5f * (hStep[r] + hStep[nr]);
					for (int da = -1; da <= 1; ++da) {
						if (dr == 0 && da == 0) {
							continue;
						}
						constexpr int       kBins = static_cast<int>(Env::kAzBins);
						const std::uint32_t na = static_cast<std::uint32_t>((static_cast<int>(a) + da + kBins) % kBins);
						const float         hLen = da == 0 ? 0.0f : h;
						const float         len = std::sqrt(hLen * hLen + v * v);
						const std::size_t   nc = env.Cell(nr, na);
						const float         cand = d + a_slope * len;
						if (cand < env.envelope[nc]) {
							env.envelope[nc] = cand;
							queue.emplace(cand, static_cast<std::uint32_t>(nc));
						}
					}
				}
			}

			env.valid = true;

			if (a_debugLog) {
				std::uint32_t eased = 0;
				for (std::size_t c = 0; c < env.envelope.size(); ++c) {
					if (env.envelope[c] < env.rawHit[c] - 0.05f) {
						++eased;
					}
				}
				const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - startTime).count();
				logs::info(
					"  [HairSolver] Envelope: {}x{} cells ({} lower rows, {} cast), hit={} eased={} | slope={:.2f} hold={:.2f} | {} thread(s) in {:.2f} ms",
					env.rows,
					Env::kAzBins,
					env.lowerRows,
					castRows,
					env.hitCells,
					eased,
					a_slope,
					a_holdHeight,
					threadCount,
					ms);
			}

			return env;
		}

		struct VertexPushResult
		{
			RE::NiPoint3 newHeadPos;
			float        pushDist{ 0.0f };
			bool         pushed{ false };
			bool         eased{ false };
			bool         skullClamped{ false };
		};

		// Width of the band just inside the limit into which out-of-bounds hair is compressed. Mapping
		// everything past the limit onto one radius flattened layered hair into a single z-fighting sheet;
		// the soft knee keeps the layers in their original order.
		constexpr float kSoftBand = 1.0f;

		VertexPushResult EvaluateVertexPush(
			const RE::NiPoint3&   a_vHead,
			const HelmetEnvelope& a_envelope,
			const HelmetBVH&      a_headBVH,
			float                 a_activeMargin)
		{
			VertexPushResult res;
			if (!a_envelope.valid) {
				return res;
			}

			HelmetEnvelope::Ray ray;
			if (!a_envelope.MakeRay(a_vHead, ray)) {
				return res;
			}

			const float hit = a_envelope.Sample(a_envelope.envelope, ray.azF, ray.rowF);
			if (hit >= 0.5f * HelmetEnvelope::kNoHit) {
				return res;
			}
			const float limit = (std::max)(hit - a_activeMargin, kMinRadius);
			if (ray.dist <= limit - kSoftBand) {
				return res;
			}

			// Never pull hair inside the skull/neck: floor at the head mesh's far surface along this ray.
			float      tHeadMax = 0.0f;
			const bool hasHeadHit = !a_headBVH.Empty() &&
			                        a_headBVH.IntersectFarthest(ray.rayOrigin, ray.dir, kMinHitDist, 64.0f, tHeadMax);
			float floorDist = kMinRadius;
			if (hasHeadHit && ray.dist >= tHeadMax && hit > tHeadMax + 0.08f) {
				floorDist = (std::min)(tHeadMax + 0.05f, hit - 0.08f);
			}

			const float band = std::clamp((limit - floorDist) * 0.5f, 0.0f, kSoftBand);
			const float knee = limit - band;
			if (ray.dist <= knee) {
				return res;
			}

			float target = band > 1e-3f ? knee + band * (1.0f - std::exp(-(ray.dist - knee) / band)) : limit;
			if (target < floorDist) {
				target = floorDist;
				res.skullClamped = true;
			}
			target = (std::min)(target, ray.dist);

			const float pushDist = ray.dist - target;
			if (pushDist > 1e-4f) {
				res.newHeadPos = ray.rayOrigin + ray.dir * target;
				res.pushDist = pushDist;
				res.pushed = true;
				res.eased = a_envelope.Sample(a_envelope.rawHit, ray.azF, ray.rowF) > hit + 0.05f;
			}
			return res;
		}

		void ApplyHoodIndexBufferTrim(
			RE::FormID                                 a_actorID,
			const std::vector<RE::BSDynamicTriShape*>& a_dynamicHairShapes,
			const std::vector<RE::BSGeometry*>&        a_staticHairGeoms,
			const RE::NiPoint3&                        a_origin,
			bool                                       a_debugLog)
		{
			auto* device = RE::BSGraphics::Renderer::GetDevice();
			if (!device) {
				logs::warn("  [HairSolver:HoodTrim] Renderer::GetDevice() returned null — skipping IB trim");
				return;
			}

			const float cutBottomZ = a_origin.z + Settings::GetHoodCutBottomOffsetZ();
			const float cutBackY = a_origin.y + Settings::GetHoodCutBackOffsetY();
			const float cutBackZ = a_origin.z + Settings::GetHoodCutBackOffsetZ();
			const float cutFarBackY = a_origin.y + Settings::GetHoodCutFarBackOffsetY();

			std::vector<RE::BSGeometry*> geoms;
			geoms.reserve(a_dynamicHairShapes.size() + a_staticHairGeoms.size());
			std::unordered_set<const RE::BSGeometry*> seenGeoms;
			for (auto* s : a_dynamicHairShapes) {
				if (s && !IsCollisionProxyGeometry(s) && seenGeoms.insert(s).second) {
					geoms.push_back(s);
				}
			}
			for (auto* g : a_staticHairGeoms) {
				if (g && !IsCollisionProxyGeometry(g) && seenGeoms.insert(g).second) {
					geoms.push_back(g);
				}
			}

			struct IBTarget
			{
				RE::BSGraphics::TriShape* td{ nullptr };
				const std::uint16_t*      triList{ nullptr };
				const std::uint16_t*      vertexMap{ nullptr };
				std::uint16_t             partVerts{ 0 };
				std::uint16_t             partTris{ 0 };
			};

			std::unordered_set<const RE::BSGraphics::TriShape*> seenTriShapes;
			std::uint32_t                                       totalCulledAll = 0;
			std::uint32_t                                       totalTrisAll = 0;
			std::uint32_t                                       swappedIBsAll = 0;

			for (auto* geom : geoms) {
				RE::NiTransform skinToHeadBone;
				if (!FindHeadBoneSkinToBone(geom, skinToHeadBone)) {
					continue;
				}

				const std::string shapeName = SafeStr(geom->name.c_str());
				const auto&       geomData = geom->GetGeometryRuntimeData();
				const auto*       skinInst = geomData.skinInstance.get();
				const auto*       skinPart = skinInst ? skinInst->skinPartition.get() : nullptr;

				std::vector<IBTarget> targets;
				std::unordered_set<const RE::BSGraphics::TriShape*> geomSeenTD;

				if (skinPart && skinPart->partitions.data() && skinPart->numPartitions > 0) {
					const auto*         parts = skinPart->partitions.data();
					const std::uint32_t numParts = (std::min)(skinPart->numPartitions, 256u);
					for (std::uint32_t p = 0; p < numParts; ++p) {
						const auto& part = parts[p];
						auto*       td = part.buffData;
						if (td && td->indexBuffer && geomSeenTD.insert(td).second && seenTriShapes.insert(td).second) {
							targets.push_back({ td, part.triList, part.vertexMap, part.vertices, part.triangles });
						}
					}
				}

				if (auto* rd = geomData.rendererData;
				    rd && rd->indexBuffer && geomSeenTD.insert(rd).second && seenTriShapes.insert(rd).second) {
					targets.push_back({ rd, nullptr, nullptr, 0, 0 });
				}

				if (targets.empty()) {
					continue;
				}

				std::vector<bool> hidden;
				if (auto* dyn = geom->AsDynamicTriShape()) {
					std::vector<RE::NiPoint3> origPos;
					{
						std::scoped_lock lock(g_cacheMutex);
						if (auto actorIt = g_actorStates.find(a_actorID); actorIt != g_actorStates.end()) {
							if (auto it = actorIt->second.dynamicBackups.find(dyn); it != actorIt->second.dynamicBackups.end()) {
								origPos = it->second.originalPositions;
							}
						}
					}
					if (!origPos.empty()) {
						hidden.resize(origPos.size(), false);
						for (std::size_t v = 0; v < origPos.size(); ++v) {
							const RE::NiPoint3 V = skinToHeadBone * origPos[v];
							hidden[v] = (V.z < cutBottomZ) ||
							            (V.y < cutBackY && V.z < cutBackZ) ||
							            (V.y < cutFarBackY);
						}
					}
				} else {
					for (const auto& t : targets) {
						auto* td = t.td;
						if (!td || !td->rawVertexData) {
							continue;
						}
						auto          vdesc = td->vertexDesc;
						std::uint32_t actualStride = vdesc.GetSize();
						std::uint32_t vbBytes = 0;
						if (td->vertexBuffer) {
							REX::W32::D3D11_BUFFER_DESC vbDesc{};
							reinterpret_cast<REX::W32::ID3D11Buffer*>(td->vertexBuffer)->GetDesc(&vbDesc);
							vbBytes = vbDesc.byteWidth;
						}
						std::uint32_t vertCount = skinPart ? skinPart->vertexCount : 0u;
						if (vertCount == 0) {
							vertCount = t.partVerts;
						}
						if (vertCount > 0 && vbBytes > 0 && (vbBytes % vertCount) == 0) {
							actualStride = vbBytes / vertCount;
						} else if (actualStride > 0 && vbBytes > 0 && (vbBytes % actualStride) == 0) {
							vertCount = vbBytes / actualStride;
						}
						if (vertCount == 0 || actualStride < 6) {
							continue;
						}

						const std::uint32_t posOff = vdesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_POSITION);
						const std::uint32_t posByteWidth = ComputePositionByteWidth(vdesc, actualStride);
						const bool          isFloatPos = IsFloatPositionLayout(vdesc, posByteWidth);

						if ((isFloatPos && posOff + 12 > actualStride) || (!isFloatPos && posOff + 6 > actualStride)) {
							continue;
						}

						hidden.resize(vertCount, false);
						const auto* vtxBase = td->rawVertexData;
						for (std::uint32_t v = 0; v < vertCount; ++v) {
							const auto* vp = vtxBase + static_cast<std::size_t>(v) * actualStride + posOff;
							float       x = 0.0f, y = 0.0f, z = 0.0f;
							if (isFloatPos) {
								std::memcpy(&x, vp + 0, sizeof(float));
								std::memcpy(&y, vp + 4, sizeof(float));
								std::memcpy(&z, vp + 8, sizeof(float));
							} else {
								std::uint16_t hx = 0, hy = 0, hz = 0;
								std::memcpy(&hx, vp + 0, sizeof(std::uint16_t));
								std::memcpy(&hy, vp + 2, sizeof(std::uint16_t));
								std::memcpy(&hz, vp + 4, sizeof(std::uint16_t));
								x = HalfToFloat(hx);
								y = HalfToFloat(hy);
								z = HalfToFloat(hz);
							}
							if (std::isfinite(x) && std::isfinite(y) && std::isfinite(z)) {
								const RE::NiPoint3 V = skinToHeadBone * RE::NiPoint3(x, y, z);
								hidden[v] = (V.z < cutBottomZ) ||
								            (V.y < cutBackY && V.z < cutBackZ) ||
								            (V.y < cutFarBackY);
							}
						}
						break;
					}
				}

				if (hidden.empty()) {
					continue;
				}

				std::uint32_t geomCulledTris = 0;
				std::uint32_t geomTotalTris = 0;
				std::uint32_t geomSwappedIBs = 0;

				for (const auto& target : targets) {
					auto* td = target.td;
					auto* origIB = td->indexBuffer;
					if (!origIB) {
						continue;
					}
					{
						std::scoped_lock lock(g_cacheMutex);
						if (auto ibIt = g_patchedIBToActor.find(td);
						    ibIt != g_patchedIBToActor.end() && ibIt->second != a_actorID) {
							continue;
						}
					}

					REX::W32::D3D11_BUFFER_DESC origDesc{};
					origIB->GetDesc(&origDesc);
					const std::uint32_t ibBytes = origDesc.byteWidth;
					if (ibBytes < 6 || (ibBytes % sizeof(std::uint16_t)) != 0) {
						continue;
					}

					const std::uint32_t totalIdxCount = ibBytes / sizeof(std::uint16_t);
					const std::uint32_t triCount = totalIdxCount / 3u;
					if (triCount == 0) {
						continue;
					}

					// The replacement IB is read by the GPU against the whole shape's vertex buffer, so it must hold
					// shape-global indices. triList is partition-local; BuildGlobalPartitionIndices maps it through
					// vertexMap and rejects anything out of range, in which case this IB is left untouched.
					const std::uint16_t* triList =
						(target.triList && static_cast<std::uint32_t>(target.partTris) * 3u >= totalIdxCount) ? target.triList : nullptr;
					std::vector<std::uint16_t> newIndices = BuildGlobalPartitionIndices(
						td->rawIndexData,
						triList,
						target.vertexMap,
						target.partVerts,
						totalIdxCount,
						static_cast<std::uint32_t>(hidden.size()));
					if (newIndices.size() != totalIdxCount) {
						if (a_debugLog) {
							logs::info(
								"  [HairSolver:HoodTrim] '{}' skipped IB (rawIndexData={}, triList={}, partVerts={}, partTris={}, idxCount={}, verts={}): no safe shape-global indices",
								shapeName,
								td->rawIndexData != nullptr,
								target.triList != nullptr,
								target.partVerts,
								target.partTris,
								totalIdxCount,
								hidden.size());
						}
						continue;
					}

					std::uint32_t culledTris = 0;
					for (std::uint32_t t = 0; t < triCount; ++t) {
						const std::uint16_t i0 = newIndices[t * 3 + 0];
						const std::uint16_t i1 = newIndices[t * 3 + 1];
						const std::uint16_t i2 = newIndices[t * 3 + 2];

						if ((i0 < hidden.size() && hidden[i0]) ||
						    (i1 < hidden.size() && hidden[i1]) ||
						    (i2 < hidden.size() && hidden[i2])) {
							newIndices[t * 3 + 0] = 0;
							newIndices[t * 3 + 1] = 0;
							newIndices[t * 3 + 2] = 0;
							++culledTris;
						}
					}

					geomTotalTris += triCount;
					geomCulledTris += culledTris;

					if (culledTris == 0) {
						continue;
					}

					REX::W32::D3D11_BUFFER_DESC newDesc{};
					newDesc.byteWidth = ibBytes;
					newDesc.usage = REX::W32::D3D11_USAGE_DEFAULT;
					newDesc.bindFlags = REX::W32::D3D11_BIND_INDEX_BUFFER;
					newDesc.cpuAccessFlags = 0;
					newDesc.miscFlags = 0;
					newDesc.structureByteStride = origDesc.structureByteStride;

					REX::W32::D3D11_SUBRESOURCE_DATA initData{};
					initData.sysMem = newIndices.data();
					initData.sysMemPitch = 0;
					initData.sysMemSlicePitch = 0;

					REX::W32::ID3D11Buffer* culledIB = nullptr;
					const auto               hr = device->CreateBuffer(&newDesc, &initData, &culledIB);
					if (hr < 0 || !culledIB) {
						logs::warn(
							"  [HairSolver:HoodTrim] CreateBuffer failed for '{}' (hr=0x{:08X}, bytes={})",
							shapeName,
							static_cast<std::uint32_t>(hr),
							ibBytes);
						continue;
					}

					{
						std::scoped_lock lock(g_cacheMutex);
						origIB->AddRef();

						HairIBBackup ibBackup;
						ibBackup.shapeName = shapeName;
						ibBackup.shapeRef.reset(geom);
						ibBackup.origIB = origIB;
						ibBackup.culledIB = culledIB;
						ibBackup.triShape = td;

						if (td->indexBuffer == origIB) {
							td->indexBuffer = culledIB;
						}

						g_patchedIBToActor[td] = a_actorID;
						g_actorStates[a_actorID].ibBackups.push_back(std::move(ibBackup));
					}

					++geomSwappedIBs;
				}

				totalTrisAll += geomTotalTris;
				totalCulledAll += geomCulledTris;
				swappedIBsAll += geomSwappedIBs;

				if (a_debugLog && geomTotalTris > 0) {
					logs::info(
						"  [HairSolver:HoodTrim] '{}': culled {}/{} tris | swappedIBs={}",
						shapeName,
						geomCulledTris,
						geomTotalTris,
						geomSwappedIBs);
				}
			}

			if (a_debugLog) {
				logs::info(
					"  [HairSolver:HoodTrim] Summary: culled {}/{} tris across {} swapped IB(s) (cutBottomZ={:.2f}, cutBackY={:.2f}, cutBackZ={:.2f}, cutFarBackY={:.2f})",
					totalCulledAll,
					totalTrisAll,
					swappedIBsAll,
					cutBottomZ,
					cutBackY,
					cutBackZ,
					cutFarBackY);
			}
		}

		HairBackup* EnsureBackupLocked(
			ActorSolverState&      a_state,
			RE::BSDynamicTriShape* a_shape,
			bool&                  a_outNewlyCached)
		{
			a_outNewlyCached = false;
			if (!a_shape) {
				return nullptr;
			}

			const auto        vertCount = a_shape->GetTrishapeRuntimeData().vertexCount;
			auto&             dynData = a_shape->GetDynamicTrishapeRuntimeData();
			const std::string name = SafeStr(a_shape->name.c_str());

			if (vertCount == 0) {
				return nullptr;
			}

			auto it = a_state.dynamicBackups.find(a_shape);
			if (it != a_state.dynamicBackups.end()) {
				RE::BSSpinLockGuard locker(dynData.lock);
				if (it->second.vertexCount == vertCount &&
				    it->second.dynamicDataPtr == dynData.dynamicData &&
				    it->second.shapeName == name) {
					it->second.shapeRef.reset(a_shape);
					return std::addressof(it->second);
				}
			}

			HairBackup backup;
			backup.shapeName = name;
			backup.shapeRef.reset(a_shape);
			backup.vertexCount = vertCount;

			bool captured = false;
			{
				RE::BSSpinLockGuard locker(dynData.lock);
				if (dynData.dynamicData &&
				    dynData.dataSize >= static_cast<std::uint32_t>(vertCount) * 16u &&
				    (dynData.dataSize / vertCount) == 16u) {
					backup.dynamicDataPtr = dynData.dynamicData;
					backup.originalPositions.resize(vertCount);
					backup.originalW.resize(vertCount);
					const auto* floats = static_cast<const float*>(dynData.dynamicData);
					for (std::uint16_t i = 0; i < vertCount; ++i) {
						backup.originalPositions[i] = RE::NiPoint3(
							floats[i * 4 + 0],
							floats[i * 4 + 1],
							floats[i * 4 + 2]);
						backup.originalW[i] = floats[i * 4 + 3];
					}
					captured = true;
				}
			}

			if (!captured) {
				return nullptr;
			}

			auto [insertedIt, _] = a_state.dynamicBackups.insert_or_assign(a_shape, std::move(backup));
			a_outNewlyCached = true;
			return std::addressof(insertedIt->second);
		}

		REL::Relocation<void (*)(RE::BSFaceGenNiNode*, RE::NiCullingProcess&, std::int32_t)> g_origFaceGenOnVisible;
		REL::Relocation<void (*)(RE::PlayerCharacter*, float)>                              g_origPlayerUpdate;
		REL::Relocation<void (*)(RE::PlayerCharacter*, bool)>                               g_origPlayerOnItemEquipped;
		REL::Relocation<void (*)(RE::Character*, RE::NiAVObject*, bool)>                    g_origCharacterSet3D;
		REL::Relocation<void (*)(RE::Character*, bool)>                                     g_origCharacterOnItemEquipped;

		void Hook_FaceGenOnVisible(RE::BSFaceGenNiNode* a_this, RE::NiCullingProcess& a_process, std::int32_t a_alphaGroupIndex)
		{
			const auto activeCount = g_activeDeformationCount.load(std::memory_order_acquire);
			if (a_this && activeCount > 0) {
				if (activeCount != 1 || a_this == g_singleActiveFaceNode.load(std::memory_order_acquire)) {
					ReapplyIfOverwritten("BSFaceGenNiNode::OnVisible", a_this, false);
				}
			}

			if (a_this && HeadgearInspector::IsSmpProbeActive()) {
				HeadgearInspector::OnFaceGenOnVisibleForProbe(a_this);
			}

			g_origFaceGenOnVisible(a_this, a_process, a_alphaGroupIndex);
		}

		void Hook_PlayerUpdate(RE::PlayerCharacter* a_this, float a_delta)
		{
			g_origPlayerUpdate(a_this, a_delta);
			NoteMainThread();

			if (a_this) {
				HeadgearInspector::OnPlayerUpdateTick(a_this);
			}
		}

		void Hook_PlayerOnItemEquipped(RE::PlayerCharacter* a_this, bool a_playAnim)
		{
			g_origPlayerOnItemEquipped(a_this, a_playAnim);

			if (a_this && Settings::IsEnabled()) {
				HeadgearInspector::OnPlayerItemEquippedSync(a_this);
			}
		}

		void Hook_CharacterSet3D(RE::Character* a_this, RE::NiAVObject* a_object, bool a_queue3DTasks)
		{
			if (a_this && a_object == nullptr && !a_this->IsPlayerRef()) {
				HeadgearInspector::OnActor3DDetaching(a_this->GetFormID());
			}

			g_origCharacterSet3D(a_this, a_object, a_queue3DTasks);

			if (a_this && a_object != nullptr && !a_this->IsPlayerRef() &&
			    Settings::IsEnabled() && Settings::IsEnableNPCs()) {
				HeadgearInspector::OnNPC3DAttached(a_this);
			}
		}

		void Hook_CharacterOnItemEquipped(RE::Character* a_this, bool a_playAnim)
		{
			g_origCharacterOnItemEquipped(a_this, a_playAnim);

			if (a_this && !a_this->IsPlayerRef() &&
			    Settings::IsEnabled() && Settings::IsEnableNPCs()) {
				HeadgearInspector::OnNPCItemEquipped(a_this);
			}
		}
	}

	void InstallHooks()
	{
		static std::atomic<bool> installed{ false };
		if (installed.exchange(true, std::memory_order_acq_rel)) {
			return;
		}

		const std::size_t faceGenOnVisibleSlot = REL::Relocate(0x34, 0x34, 0x35);
		const std::size_t playerUpdateSlot = REL::Relocate(0x0AD, 0x0AD, 0x0AF);
		const std::size_t onItemEquippedSlot = REL::Relocate(0x0B2, 0x0B2, 0x0B4);
		constexpr std::size_t characterSet3DSlot = 0x06C;

		REL::Relocation<std::uintptr_t> faceGenVtbl{ RE::BSFaceGenNiNode::VTABLE[0] };
		g_origFaceGenOnVisible = faceGenVtbl.write_vfunc(faceGenOnVisibleSlot, Hook_FaceGenOnVisible);

		REL::Relocation<std::uintptr_t> playerVtbl{ RE::PlayerCharacter::VTABLE[0] };
		g_origPlayerUpdate = playerVtbl.write_vfunc(playerUpdateSlot, Hook_PlayerUpdate);
		g_origPlayerOnItemEquipped = playerVtbl.write_vfunc(onItemEquippedSlot, Hook_PlayerOnItemEquipped);

		REL::Relocation<std::uintptr_t> characterVtbl{ RE::Character::VTABLE[0] };
		g_origCharacterSet3D = characterVtbl.write_vfunc(characterSet3DSlot, Hook_CharacterSet3D);
		g_origCharacterOnItemEquipped = characterVtbl.write_vfunc(onItemEquippedSlot, Hook_CharacterOnItemEquipped);

		logs::info(
			"[HairSolver] Installed vtable hooks: BSFaceGenNiNode::OnVisible(0x{:X} -> 0x{:X}), PlayerCharacter::Update(0x{:X} -> 0x{:X}), PlayerCharacter::OnItemEquipped(0x{:X} -> 0x{:X}), Character::Set3D(0x{:X} -> 0x{:X}), Character::OnItemEquipped(0x{:X} -> 0x{:X})",
			faceGenOnVisibleSlot,
			g_origFaceGenOnVisible.address(),
			playerUpdateSlot,
			g_origPlayerUpdate.address(),
			onItemEquippedSlot,
			g_origPlayerOnItemEquipped.address(),
			characterSet3DSlot,
			g_origCharacterSet3D.address(),
			onItemEquippedSlot,
			g_origCharacterOnItemEquipped.address());
	}

	bool HasActiveDeformation() noexcept
	{
		return g_activeDeformationCount.load(std::memory_order_acquire) > 0;
	}

	void NoteMainThread() noexcept
	{
		g_mainThreadId.store(std::this_thread::get_id(), std::memory_order_relaxed);
	}

	bool IsOnMainThread() noexcept
	{
		const auto mainId = g_mainThreadId.load(std::memory_order_relaxed);
		return mainId == std::thread::id{} || mainId == std::this_thread::get_id();
	}

	void WarnIfOffMainThread(const char* a_where, RE::FormID a_actorID)
	{
		if (IsOnMainThread()) {
			return;
		}
		const auto count = g_offMainThreadWarnings.fetch_add(1, std::memory_order_relaxed);
		if (count >= kMaxOffMainThreadWarnings) {
			return;
		}
		logs::warn(
			"[HairSolver] {} for actor 0x{:08X} ran off the main thread (thread hash 0x{:X}); hair GPU buffer swaps may race the renderer{}",
			a_where ? a_where : "<unknown>",
			a_actorID,
			std::hash<std::thread::id>{}(std::this_thread::get_id()),
			count + 1 == kMaxOffMainThreadWarnings ? " (further warnings suppressed)" : "");
	}

	void ClearBackupCache()
	{
		std::vector<std::pair<std::string, std::size_t>> staticLogs;
		std::vector<std::string>                         ibLogs;
		{
			std::scoped_lock lock(g_cacheMutex);
			for (auto& [actorID, state] : g_actorStates) {
				RestoreActorStaticHairLocked(actorID, state, staticLogs);
				RestoreActorIBsLocked(actorID, state, ibLogs);
			}
			g_actorStates.clear();
			g_activeFaceNodeToActor.clear();
			g_patchedStaticVBToActor.clear();
			g_patchedIBToActor.clear();
			g_singleActiveFaceNode.store(nullptr, std::memory_order_release);
			g_activeDeformationCount.store(0, std::memory_order_release);
		}
		if (Settings::IsDebugLogging()) {
			for (const auto& [name, partCount] : staticLogs) {
				logs::info(
					"  [HairSolver:Static] Restored original VB on '{}' ({} partition(s))",
					name,
					partCount);
			}
			for (const auto& name : ibLogs) {
				logs::info("  [HairSolver:HoodTrim] Restored original IB on '{}'", name);
			}
			logs::info("[HairSolver] Cleared hair vertex backup cache");
		}
	}

	void CleanupActor(RE::FormID a_actorID)
	{
		if (a_actorID == 0) {
			return;
		}
		std::vector<std::pair<std::string, std::size_t>> staticLogs;
		std::vector<std::string>                         ibLogs;
		bool                                             removed = false;
		{
			std::scoped_lock lock(g_cacheMutex);
			if (auto it = g_actorStates.find(a_actorID); it != g_actorStates.end()) {
				RestoreActorStaticHairLocked(a_actorID, it->second, staticLogs);
				RestoreActorIBsLocked(a_actorID, it->second, ibLogs);
				g_actorStates.erase(it);
				RefreshActiveFaceNodeIndexLocked();
				removed = true;
			}
		}
		if (removed && Settings::IsDebugLogging()) {
			logs::info("[HairSolver] Cleaned up cached state for actor 0x{:08X} (staticRestored={}, ibRestored={})",
				a_actorID, staticLogs.size(), ibLogs.size());
		}
	}

	void CleanupAllNPCs(RE::FormID a_playerFormID)
	{
		std::vector<std::pair<std::string, std::size_t>> staticLogs;
		std::vector<std::string>                         ibLogs;
		std::size_t                                      removedCount = 0;
		{
			std::scoped_lock lock(g_cacheMutex);
			for (auto it = g_actorStates.begin(); it != g_actorStates.end();) {
				if (it->first != a_playerFormID) {
					RestoreActorStaticHairLocked(it->first, it->second, staticLogs);
					RestoreActorIBsLocked(it->first, it->second, ibLogs);
					it = g_actorStates.erase(it);
					++removedCount;
				} else {
					++it;
				}
			}
			if (removedCount > 0) {
				RefreshActiveFaceNodeIndexLocked();
			}
		}
		if (removedCount > 0 && Settings::IsDebugLogging()) {
			logs::info("[HairSolver] Cleaned up {} NPC actor state(s)", removedCount);
		}
	}

	void RestoreActorHair(RE::FormID a_actorID)
	{
		struct RestoreLog
		{
			std::string   name;
			std::uint32_t verts{ 0 };
		};
		std::vector<RestoreLog>                          restoredLogs;
		std::vector<std::pair<std::string, std::size_t>> staticLogs;
		std::vector<std::string>                         ibLogs;

		{
			std::scoped_lock lock(g_cacheMutex);
			auto             actorIt = g_actorStates.find(a_actorID);
			if (actorIt == g_actorStates.end()) {
				return;
			}

			auto& actorState = actorIt->second;
			RestoreActorStaticHairLocked(a_actorID, actorState, staticLogs);
			RestoreActorIBsLocked(a_actorID, actorState, ibLogs);

			// Restore through each backup's own NiPointer rather than the shapes currently found under the face
			// node: on an armor change the engine can detach the hair before this runs, and skipping those
			// shapes would leave the hood-fitted positions in place when the same shape is reattached.
			for (auto& [shapeKey, backup] : actorState.dynamicBackups) {
				const bool wasModified = backup.isDeformed || backup.hasActiveDeformation;
				backup.hasActiveDeformation = false;
				backup.deformedVec4.clear();

				auto* shape = backup.shapeRef.get();
				if (!wasModified || !shape || shape != shapeKey) {
					continue;
				}

				const auto vertCount = shape->GetTrishapeRuntimeData().vertexCount;
				auto&      dynData = shape->GetDynamicTrishapeRuntimeData();

				if (vertCount != backup.vertexCount || backup.originalPositions.size() < vertCount) {
					continue;
				}

				bool restored = false;
				{
					RE::BSSpinLockGuard locker(dynData.lock);
					if (dynData.dynamicData &&
					    dynData.dynamicData == backup.dynamicDataPtr &&
					    dynData.dataSize >= static_cast<std::uint32_t>(vertCount) * 16u) {
						auto* floats = static_cast<float*>(dynData.dynamicData);
						for (std::uint16_t i = 0; i < vertCount; ++i) {
							floats[i * 4 + 0] = backup.originalPositions[i].x;
							floats[i * 4 + 1] = backup.originalPositions[i].y;
							floats[i * 4 + 2] = backup.originalPositions[i].z;
							// Strictly preserve floats[i * 4 + 3] (w)
						}
						dynData.frameCount = 0;
						restored = true;
					}
				}

				if (restored) {
					backup.isDeformed = false;
					restoredLogs.push_back({ backup.shapeName, vertCount });
				}
			}

			// Clear all dynamic backups (including any shapes already detached/replaced by the engine)
			// so no stale/orphaned BSDynamicTriShape entry or NiPointer can linger after unequip.
			actorState.dynamicBackups.clear();
			RefreshActiveFaceNodeIndexLocked();
		}

		if (Settings::IsDebugLogging()) {
			for (const auto& entry : restoredLogs) {
				logs::info(
					"  [HairSolver] Restored {} original vertices on '{}'",
					entry.verts,
					entry.name);
			}
			for (const auto& [name, partCount] : staticLogs) {
				logs::info(
					"  [HairSolver:Static] Restored original VB on '{}' ({} partition(s))",
					name,
					partCount);
			}
			for (const auto& name : ibLogs) {
				logs::info("  [HairSolver:HoodTrim] Restored original IB on '{}'", name);
			}
		}
	}

	bool HasHeadBone(RE::BSGeometry* a_geom)
	{
		RE::NiTransform dummy;
		return FindHeadBoneSkinToBone(a_geom, dummy);
	}

	bool IsCollisionProxyGeometry(RE::BSGeometry* a_geom)
	{
		if (!a_geom) {
			return true;
		}

		const char* name = a_geom->name.c_str();
		if (name && name[0] != '\0') {
			constexpr std::string_view kPrefix = "Virtual";
			std::string_view             sv(name);
			if (sv.size() >= kPrefix.size()) {
				bool startsWithVirtual = true;
				for (std::size_t i = 0; i < kPrefix.size(); ++i) {
					if (std::tolower(static_cast<unsigned char>(sv[i])) !=
					    std::tolower(static_cast<unsigned char>(kPrefix[i]))) {
						startsWithVirtual = false;
						break;
					}
				}
				if (startsWithVirtual) {
					return true;
				}
			}
		}

		if (a_geom->GetGeometryRuntimeData().shaderProperty.get() == nullptr) {
			return true;
		}

		return false;
	}

	void LogStaticHairLayout(RE::BSGeometry* a_geom)
	{
		if (!a_geom) {
			return;
		}

		const auto* rtti = a_geom->GetRTTI();
		const char* rttiName = rtti ? rtti->GetName() : "<null>";
		const auto& geomData = a_geom->GetGeometryRuntimeData();
		const auto* shader = geomData.shaderProperty.get();
		const char* shaderRtti = (shader && shader->GetRTTI()) ? shader->GetRTTI()->GetName() : "<null>";

		std::uint16_t vtxCount = 0;
		std::uint16_t triCount = 0;
		if (auto* triShape = a_geom->AsTriShape()) {
			const auto& tsData = triShape->GetTrishapeRuntimeData();
			vtxCount = tsData.vertexCount;
			triCount = tsData.triangleCount;
		}

		std::string dismemberInfo = "none";
		if (auto* dismember = netimmerse_cast<RE::BSDismemberSkinInstance*>(geomData.skinInstance.get())) {
			const auto& rd = dismember->GetRuntimeData();
			if (rd.partitions && rd.numPartitions > 0 && rd.numPartitions < 256) {
				dismemberInfo.clear();
				for (std::int32_t i = 0; i < rd.numPartitions; ++i) {
					if (i > 0) {
						dismemberInfo += ", ";
					}
					dismemberInfo += std::format("{}(vis={})", rd.partitions[i].slot, rd.partitions[i].visible ? 1 : 0);
				}
			}
		}

		RE::NiTransform headBoneTransform;
		const bool      hasHeadBone = FindHeadBoneSkinToBone(a_geom, headBoneTransform);

		const auto* skinInst = geomData.skinInstance.get();
		const auto* skinPart = skinInst ? skinInst->skinPartition.get() : nullptr;

		logs::info(
			"  [StaticHairLayout] '{}' rtti={} culled={} verts={} tris={} shader={} headBone={} dismember=[{}] skinPart={} rendererData={}",
			SafeStr(a_geom->name.c_str()),
			rttiName,
			a_geom->GetAppCulled(),
			vtxCount,
			triCount,
			shaderRtti,
			hasHeadBone,
			dismemberInfo,
			skinPart != nullptr,
			geomData.rendererData != nullptr);

		if (skinPart && skinPart->partitions.data() && skinPart->numPartitions > 0) {
			const auto*         parts = skinPart->partitions.data();
			const std::uint32_t numParts = (std::min)(skinPart->numPartitions, 32u);
			for (std::uint32_t p = 0; p < numParts; ++p) {
				const auto& part = parts[p];
				auto*       td = part.buffData;
				if (!td) {
					logs::info(
						"    part[{}] buffData=null verts={} tris={} triList={}",
						p,
						part.vertices,
						part.triangles,
						part.triList != nullptr);
					continue;
				}

				auto                vdesc = td->vertexDesc;
				const std::uint32_t stride = vdesc.GetSize();
				const std::uint32_t posOff = vdesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_POSITION);
				const std::uint32_t posBytes = ComputePositionByteWidth(vdesc, stride);
				std::uint32_t       vbBytes = 0;
				std::uint32_t       ibBytes = 0;
				if (td->vertexBuffer) {
					REX::W32::D3D11_BUFFER_DESC vbDesc{};
					td->vertexBuffer->GetDesc(&vbDesc);
					vbBytes = vbDesc.byteWidth;
				}
				if (td->indexBuffer) {
					REX::W32::D3D11_BUFFER_DESC ibDesc{};
					td->indexBuffer->GetDesc(&ibDesc);
					ibBytes = ibDesc.byteWidth;
				}

				logs::info(
					"    part[{}] rawVtx={} rawIdx={} triList={} stride={} posOff={} posBytes={} fullPrec={} skinned={} vbBytes={} ibBytes={} verts={} tris={}",
					p,
					td->rawVertexData != nullptr,
					td->rawIndexData != nullptr,
					part.triList != nullptr,
					stride,
					posOff,
					posBytes,
					vdesc.HasFlag(RE::BSGraphics::Vertex::VF_FULLPREC),
					vdesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED),
					vbBytes,
					ibBytes,
					part.vertices,
					part.triangles);
			}
		}
	}

	SolveOutcome ApplyAntiClipping(
		RE::Actor*                                 a_actor,
		RE::TESObjectARMO*                         a_headgear,
		RE::BSFaceGenNiNode*                       a_faceNode,
		const std::vector<RE::BSDynamicTriShape*>& a_dynamicHairShapes,
		const std::vector<RE::BSGeometry*>&        a_staticHairGeoms,
		bool                                       a_isPreClassifiedHood,
		bool                                       a_forceOpenHelmet,
		bool                                       a_hasBodySlot)
	{
		if (!a_actor || !a_headgear || (a_dynamicHairShapes.empty() && a_staticHairGeoms.empty())) {
			return a_isPreClassifiedHood && !a_forceOpenHelmet && Settings::GetHoodHairMode() == 1
			           ? SolveOutcome::kAppliedHoodMode
			           : SolveOutcome::kAppliedOpenHelmet;
		}

		const RE::FormID actorID = a_actor->GetFormID();
		const auto       startTime = std::chrono::steady_clock::now();
		const float      basePushMargin = Settings::GetPushMargin();
		const float      smpPushMargin = Settings::GetSmpPushMargin();
		const bool       debugLog = Settings::IsDebugLogging();

		AABB helmetAABB;
		auto helmetTris = ExtractHelmetTrianglesInHeadSpace(a_actor, a_headgear, a_hasBodySlot, helmetAABB);
		if (helmetTris.empty()) {
			return SolveOutcome::kNoHelmetGeometry;
		}

		const std::int32_t hoodModeSetting = Settings::GetHoodHairMode();
		const bool         drapeHood = !a_forceOpenHelmet && (helmetAABB.min.z < Settings::GetHoodDrapeThresholdZ());
		const bool         detectedAsHood = !a_forceOpenHelmet && (a_isPreClassifiedHood || drapeHood);

		if (detectedAsHood && hoodModeSetting == 0) {
			if (debugLog) {
				logs::info(
					"  [HairSolver] Headgear '{}' detected as hood (pre={} drape={} minZ={:.2f}) with iHoodHairMode=0 — hiding hair",
					SafeStr(a_headgear->GetName()),
					a_isPreClassifiedHood,
					drapeHood,
					helmetAABB.min.z);
			}
			return SolveOutcome::kDegradedToHidden;
		}

		const bool  activeHoodMode = detectedAsHood && (hoodModeSetting == 1);
		// Hood mode culls hair below the hood instead of tucking it, so it gets no rim hold. The slope is
		// matched to the steepest part of the old smoothstep feather (1.5 / fRimSlopeFactor).
		const float rimHoldHeight = activeHoodMode ? 0.0f : Settings::GetRimFeatherHeight();
		const float envelopeSlope = 1.5f / (std::max)(Settings::GetRimSlopeFactor(), 0.1f);

		{
			std::vector<std::pair<std::string, std::size_t>> prevStaticLogs;
			std::vector<std::string>                         prevIBLogs;
			{
				std::scoped_lock lock(g_cacheMutex);
				auto&            actorState = g_actorStates[actorID];
				actorState.faceNode = a_faceNode;
				RestoreActorStaticHairLocked(actorID, actorState, prevStaticLogs);
				RestoreActorIBsLocked(actorID, actorState, prevIBLogs);
				RefreshActiveFaceNodeIndexLocked();
			}
		}

		const auto totalHelmetTris = helmetTris.size();
		if (debugLog) {
			logs::info(
				"  [HairSolver] Actor 0x{:08X} Helmet '{}' totalTris={} hood={} (pre={} drape={} mode={}) headBoneSpaceAABB min=({:.2f}, {:.2f}, {:.2f}) max=({:.2f}, {:.2f}, {:.2f})",
				actorID,
				SafeStr(a_headgear->GetName()),
				totalHelmetTris,
				activeHoodMode,
				a_isPreClassifiedHood,
				drapeHood,
				hoodModeSetting,
				helmetAABB.min.x, helmetAABB.min.y, helmetAABB.min.z,
				helmetAABB.max.x, helmetAABB.max.y, helmetAABB.max.z);
		}

		HelmetBVH bvh;
		bvh.Build(std::move(helmetTris));

		HelmetBVH           headBVH;
		std::size_t         headTriCount = 0;
		const RE::NiPoint3  origin = BuildHeadContextInHeadSpace(a_actor, a_faceNode, helmetAABB, headBVH, headTriCount);
		const HelmetEnvelope envelope = BuildHelmetEnvelope(bvh, origin, helmetAABB, rimHoldHeight, envelopeSlope, debugLog);

		// Prune any dynamic backups for shapes no longer present on this actor before solving
		{
			std::unordered_set<const RE::BSDynamicTriShape*> liveShapes(
				a_dynamicHairShapes.begin(),
				a_dynamicHairShapes.end());
			std::scoped_lock lock(g_cacheMutex);
			if (auto it = g_actorStates.find(actorID); it != g_actorStates.end()) {
				bool pruned = false;
				for (auto bIt = it->second.dynamicBackups.begin(); bIt != it->second.dynamicBackups.end();) {
					if (!liveShapes.contains(bIt->first)) {
						bIt = it->second.dynamicBackups.erase(bIt);
						pruned = true;
					} else {
						++bIt;
					}
				}
				if (pruned) {
					RefreshActiveFaceNodeIndexLocked();
				}
			}
		}

		for (auto* shape : a_dynamicHairShapes) {
			if (!shape || IsCollisionProxyGeometry(shape)) {
				continue;
			}

			std::string               shapeName;
			const void*               expectedDataPtr = nullptr;
			std::uint32_t             vertCount = 0;
			std::vector<RE::NiPoint3> originalPositions;
			bool                      newlyCached = false;

			{
				std::scoped_lock lock(g_cacheMutex);
				auto&            actorState = g_actorStates[actorID];
				actorState.faceNode = a_faceNode;
				HairBackup* backup = EnsureBackupLocked(actorState, shape, newlyCached);
				if (!backup) {
					logs::warn(
						"  [HairSolver] Failed to capture original vertices for '{}'",
						SafeStr(shape->name.c_str()));
					continue;
				}
				shapeName = backup->shapeName;
				expectedDataPtr = backup->dynamicDataPtr;
				vertCount = backup->vertexCount;
				originalPositions = backup->originalPositions;
			}

			if (newlyCached && debugLog) {
				logs::info(
					"  [HairSolver] Cached {} original vertices for '{}' (actor=0x{:08X})",
					vertCount,
					shapeName,
					actorID);
			}

			RE::NiTransform skinToHeadBone;
			if (!FindHeadBoneSkinToBone(shape, skinToHeadBone)) {
				if (debugLog) {
					logs::info(
						"  [HairSolver] Hair '{}' has no 'NPC Head [Head]' bone — skipping",
						shapeName);
				}
				continue;
			}

			const RE::NiTransform     headBoneToSkin = skinToHeadBone.Invert();
			std::vector<RE::NiPoint3> solvedRaw = originalPositions;

			const bool  isSmp = HasSmpPhysicsBones(shape);
			const float activeMargin = isSmp ? smpPushMargin : basePushMargin;

			std::uint32_t pushedVerts = 0;
			std::uint32_t easedVerts = 0;
			std::uint32_t skullClampedVerts = 0;
			std::uint32_t maxPushIdx = 0;
			float         maxPushDist = 0.0f;

			for (std::uint32_t i = 0; i < vertCount; ++i) {
				const RE::NiPoint3 V = skinToHeadBone * originalPositions[i];
				const auto         push = EvaluateVertexPush(
					V,
					envelope,
					headBVH,
					activeMargin);
				if (push.pushed) {
					solvedRaw[i] = headBoneToSkin * push.newHeadPos;
					++pushedVerts;
					if (push.eased) {
						++easedVerts;
					}
					if (push.skullClamped) {
						++skullClampedVerts;
					}
					if (push.pushDist > maxPushDist) {
						maxPushDist = push.pushDist;
						maxPushIdx = i;
					}
				}
			}

			bool wrote = false;
			bool activeDeform = false;
			{
				std::scoped_lock lock(g_cacheMutex);
				auto             actorIt = g_actorStates.find(actorID);
				if (actorIt != g_actorStates.end()) {
					auto& actorState = actorIt->second;
					actorState.faceNode = a_faceNode;
					auto it = actorState.dynamicBackups.find(shape);
					if (it != actorState.dynamicBackups.end() &&
					    it->second.dynamicDataPtr == expectedDataPtr &&
					    it->second.vertexCount == vertCount &&
					    it->second.originalW.size() == vertCount) {
						std::vector<std::array<float, 4>> packed(vertCount);
						for (std::uint32_t i = 0; i < vertCount; ++i) {
							packed[i][0] = solvedRaw[i].x;
							packed[i][1] = solvedRaw[i].y;
							packed[i][2] = solvedRaw[i].z;
							packed[i][3] = it->second.originalW[i];
						}

						auto& dynData = shape->GetDynamicTrishapeRuntimeData();
						{
							RE::BSSpinLockGuard locker(dynData.lock);
							if (dynData.dynamicData &&
							    dynData.dynamicData == expectedDataPtr &&
							    dynData.dataSize >= vertCount * 16u) {
								std::memcpy(dynData.dynamicData, packed.data(), static_cast<std::size_t>(vertCount) * 16u);
								dynData.frameCount = 0;
								wrote = true;
							}
						}

						if (wrote) {
							activeDeform = (pushedVerts > 0 && maxPushDist > 0.1f);
							it->second.deformedVec4 = std::move(packed);
							it->second.sentinelIndex = maxPushIdx;
							it->second.isDeformed = (pushedVerts > 0);
							it->second.hasActiveDeformation = activeDeform;
							RefreshActiveFaceNodeIndexLocked();
						}
					}
				}
			}

			if (wrote) {
				if (debugLog) {
					logs::info(
						"  [HairSolver] '{}': pushed {}/{} verts (eased={} skullClamped={}) | margin={:.2f} (smp={}) | maxPush={:.3f} | sentinelIdx={} | active={}",
						shapeName,
						pushedVerts,
						vertCount,
						easedVerts,
						skullClampedVerts,
						activeMargin,
						isSmp,
						maxPushDist,
						maxPushIdx,
						activeDeform);
				}
			} else {
				logs::warn(
					"  [HairSolver] '{}': failed to write dynamicData (pointer mismatch or null)",
					shapeName);
			}
		}

		if (!a_staticHairGeoms.empty()) {
			auto* device = RE::BSGraphics::Renderer::GetDevice();
			if (!device) {
				logs::warn("  [HairSolver:Static] Renderer::GetDevice() returned null — skipping static hair shapes");
			} else {
				const auto staticStartTime = std::chrono::steady_clock::now();

				struct StaticHairJob
				{
					std::string                            shapeName;
					RE::BSGeometry*                        geom{ nullptr };
					REX::W32::ID3D11Buffer*                origVB{ nullptr };
					REX::W32::D3D11_BUFFER_DESC            origDesc{};
					std::vector<RE::BSGraphics::TriShape*> triShapes;

					RE::NiTransform           skinToHeadBone;
					RE::NiTransform           headBoneToSkin;
					float                     activeMargin{ 0.45f };
					bool                      isSmp{ false };
					std::uint32_t             vertCount{ 0 };
					std::uint32_t             actualStride{ 0 };
					std::uint32_t             posOff{ 0 };
					std::uint32_t             vbBytes{ 0 };
					bool                      isFloatPos{ false };
					std::vector<std::uint8_t> deformedBytes;

					std::uint32_t pushedVerts{ 0 };
					std::uint32_t easedVerts{ 0 };
					std::uint32_t skullClampedVerts{ 0 };
					float         maxPushDist{ 0.0f };
				};

				struct StaticHairChunk
				{
					std::size_t   jobIndex{ 0 };
					std::uint32_t startVert{ 0 };
					std::uint32_t endVert{ 0 };
					std::uint32_t pushedVerts{ 0 };
					std::uint32_t easedVerts{ 0 };
					std::uint32_t skullClampedVerts{ 0 };
					float         maxPushDist{ 0.0f };
				};

				// Phase 1 (Main Thread): Snapshot geometry transforms and raw vertex bytes
				std::vector<StaticHairJob>   jobs;
				std::vector<StaticHairChunk> chunks;
				std::uint32_t                totalStaticVerts = 0;

				constexpr std::uint32_t kChunkVerts = 2048;

				for (auto* geom : a_staticHairGeoms) {
					if (!geom || IsCollisionProxyGeometry(geom) || geom->AsDynamicTriShape() != nullptr) {
						continue;
					}

					const std::string shapeName = SafeStr(geom->name.c_str());
					const bool        isSmp = HasSmpPhysicsBones(geom);
					const float       activeMargin = isSmp ? smpPushMargin : basePushMargin;

					RE::NiTransform skinToHeadBone;
					if (!FindHeadBoneSkinToBone(geom, skinToHeadBone)) {
						if (debugLog) {
							logs::info(
								"  [HairSolver:Static] Hair '{}' has no 'NPC Head [Head]' bone — skipping",
								shapeName);
						}
						continue;
					}
					const RE::NiTransform headBoneToSkin = skinToHeadBone.Invert();

					const auto* skinInst = geom->GetGeometryRuntimeData().skinInstance.get();
					const auto* skinPart = skinInst ? skinInst->skinPartition.get() : nullptr;
					if (!skinPart || !skinPart->partitions.data() || skinPart->numPartitions == 0) {
						continue;
					}

					const auto*         parts = skinPart->partitions.data();
					const std::uint32_t numParts = (std::min)(skinPart->numPartitions, 256u);

					std::unordered_map<REX::W32::ID3D11Buffer*, std::vector<RE::BSGraphics::TriShape*>> vbGroups;
					std::vector<REX::W32::ID3D11Buffer*>                                              vbOrder;

					for (std::uint32_t p = 0; p < numParts; ++p) {
						auto* td = parts[p].buffData;
						if (!td || !td->vertexBuffer || !td->rawVertexData) {
							continue;
						}
						{
							std::scoped_lock lock(g_cacheMutex);
							if (auto vbIt = g_patchedStaticVBToActor.find(td);
							    vbIt != g_patchedStaticVBToActor.end() && vbIt->second != actorID) {
								continue;
							}
						}
						auto* origVB = td->vertexBuffer;
						auto& group = vbGroups[origVB];
						if (group.empty()) {
							vbOrder.push_back(origVB);
						}
						if (std::find(group.begin(), group.end(), td) == group.end()) {
							group.push_back(td);
						}
					}

					for (auto* origVB : vbOrder) {
						auto& triShapes = vbGroups[origVB];
						if (triShapes.empty()) {
							continue;
						}

						auto* primaryTD = triShapes.front();

						REX::W32::D3D11_BUFFER_DESC origDesc{};
						origVB->GetDesc(&origDesc);
						const std::uint32_t vbBytes = origDesc.byteWidth;

						auto          vdesc = primaryTD->vertexDesc;
						std::uint32_t actualStride = vdesc.GetSize();
						std::uint32_t vertCount = skinPart->vertexCount;

						if (vertCount > 0 && vbBytes > 0 && (vbBytes % vertCount) == 0) {
							actualStride = vbBytes / vertCount;
						} else if (actualStride > 0 && vbBytes > 0 && (vbBytes % actualStride) == 0) {
							vertCount = vbBytes / actualStride;
						}

						if (vertCount == 0 || actualStride < 6 ||
						    static_cast<std::size_t>(vertCount) * actualStride != vbBytes) {
							logs::warn(
								"  [HairSolver:Static] '{}' invalid VB geometry (vbBytes={} stride={} vertCount={})",
								shapeName,
								vbBytes,
								actualStride,
								vertCount);
							continue;
						}

						const std::uint32_t posOff = vdesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_POSITION);
						const std::uint32_t posByteWidth = ComputePositionByteWidth(vdesc, actualStride);
						const bool          isFloatPos = IsFloatPositionLayout(vdesc, posByteWidth);

						if ((isFloatPos && posOff + 12 > actualStride) || (!isFloatPos && posOff + 6 > actualStride)) {
							logs::warn(
								"  [HairSolver:Static] '{}' invalid vertex layout (stride={} posOff={} isFloat={})",
								shapeName,
								actualStride,
								posOff,
								isFloatPos);
							continue;
						}

						StaticHairJob job;
						job.shapeName = shapeName;
						job.geom = geom;
						job.origVB = origVB;
						job.origDesc = origDesc;
						job.triShapes = std::move(triShapes);
						job.skinToHeadBone = skinToHeadBone;
						job.headBoneToSkin = headBoneToSkin;
						job.activeMargin = activeMargin;
						job.isSmp = isSmp;
						job.vertCount = vertCount;
						job.actualStride = actualStride;
						job.posOff = posOff;
						job.vbBytes = vbBytes;
						job.isFloatPos = isFloatPos;
						job.deformedBytes.resize(vbBytes);
						std::memcpy(job.deformedBytes.data(), primaryTD->rawVertexData, vbBytes);

						const std::size_t jobIndex = jobs.size();
						jobs.push_back(std::move(job));
						totalStaticVerts += vertCount;

						for (std::uint32_t s = 0; s < vertCount; s += kChunkVerts) {
							StaticHairChunk chunk;
							chunk.jobIndex = jobIndex;
							chunk.startVert = s;
							chunk.endVert = (std::min)(s + kChunkVerts, vertCount);
							chunks.push_back(chunk);
						}
					}
				}

				// Phase 2 (Worker Threads): Pure CPU raycasting over disjoint vertex chunks
				std::size_t threadCount = 1;
				if (totalStaticVerts >= 3000 && chunks.size() > 1) {
					const std::size_t hw = static_cast<std::size_t>(std::thread::hardware_concurrency());
					const std::size_t maxWorkers = (std::min)((std::max)(std::size_t{ 1 }, hw / 2), std::size_t{ 6 });
					threadCount = (std::min)(maxWorkers, chunks.size());
				}

				const auto processChunk = [&](std::size_t a_chunkIdx) {
					auto& chunk = chunks[a_chunkIdx];
					auto& job = jobs[chunk.jobIndex];

					for (std::uint32_t i = chunk.startVert; i < chunk.endVert; ++i) {
						auto* vp = job.deformedBytes.data() + static_cast<std::size_t>(i) * job.actualStride + job.posOff;
						float x = 0.0f, y = 0.0f, z = 0.0f;

						if (job.isFloatPos) {
							std::memcpy(&x, vp + 0, sizeof(float));
							std::memcpy(&y, vp + 4, sizeof(float));
							std::memcpy(&z, vp + 8, sizeof(float));
						} else {
							std::uint16_t hx = 0, hy = 0, hz = 0;
							std::memcpy(&hx, vp + 0, sizeof(std::uint16_t));
							std::memcpy(&hy, vp + 2, sizeof(std::uint16_t));
							std::memcpy(&hz, vp + 4, sizeof(std::uint16_t));
							x = HalfToFloat(hx);
							y = HalfToFloat(hy);
							z = HalfToFloat(hz);
						}

						if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) {
							continue;
						}

						const RE::NiPoint3 V = job.skinToHeadBone * RE::NiPoint3(x, y, z);
						const auto         push = EvaluateVertexPush(
							V,
							envelope,
							headBVH,
							job.activeMargin);
						if (push.pushed) {
							const RE::NiPoint3 vNewRaw = job.headBoneToSkin * push.newHeadPos;
							if (job.isFloatPos) {
								std::memcpy(vp + 0, &vNewRaw.x, sizeof(float));
								std::memcpy(vp + 4, &vNewRaw.y, sizeof(float));
								std::memcpy(vp + 8, &vNewRaw.z, sizeof(float));
							} else {
								const std::uint16_t hx = FloatToHalf(vNewRaw.x);
								const std::uint16_t hy = FloatToHalf(vNewRaw.y);
								const std::uint16_t hz = FloatToHalf(vNewRaw.z);
								std::memcpy(vp + 0, &hx, sizeof(std::uint16_t));
								std::memcpy(vp + 2, &hy, sizeof(std::uint16_t));
								std::memcpy(vp + 4, &hz, sizeof(std::uint16_t));
							}
							++chunk.pushedVerts;
							if (push.eased) {
								++chunk.easedVerts;
							}
							if (push.skullClamped) {
								++chunk.skullClampedVerts;
							}
							chunk.maxPushDist = (std::max)(chunk.maxPushDist, push.pushDist);
						}
					}
				};

				if (threadCount > 1) {
					std::atomic<std::size_t> nextChunk{ 0 };
					auto                     workerLoop = [&]() {
						for (;;) {
							const std::size_t idx = nextChunk.fetch_add(1, std::memory_order_relaxed);
							if (idx >= chunks.size()) {
								break;
							}
							processChunk(idx);
						}
					};

					std::vector<std::thread> workers;
					workers.reserve(threadCount - 1);
					for (std::size_t t = 1; t < threadCount; ++t) {
						workers.emplace_back(workerLoop);
					}
					workerLoop();
					for (auto& w : workers) {
						w.join();
					}
				} else {
					for (std::size_t c = 0; c < chunks.size(); ++c) {
						processChunk(c);
					}
				}

				for (const auto& chunk : chunks) {
					auto& job = jobs[chunk.jobIndex];
					job.pushedVerts += chunk.pushedVerts;
					job.easedVerts += chunk.easedVerts;
					job.skullClampedVerts += chunk.skullClampedVerts;
					job.maxPushDist = (std::max)(job.maxPushDist, chunk.maxPushDist);
				}

				// Phase 3 (Main Thread): Create D3D11 vertex buffers & swap pointers
				std::uint32_t totalStaticPushed = 0;
				std::uint32_t totalStaticEased = 0;
				std::uint32_t totalStaticSkullClamped = 0;
				std::uint32_t staticSwappedBuffers = 0;

				for (auto& job : jobs) {
					if (job.pushedVerts == 0) {
						continue;
					}

					REX::W32::D3D11_BUFFER_DESC newDesc{};
					newDesc.byteWidth = job.vbBytes;
					newDesc.usage = REX::W32::D3D11_USAGE_DEFAULT;
					newDesc.bindFlags = REX::W32::D3D11_BIND_VERTEX_BUFFER;
					newDesc.cpuAccessFlags = 0;
					newDesc.miscFlags = 0;
					newDesc.structureByteStride = job.origDesc.structureByteStride;

					REX::W32::D3D11_SUBRESOURCE_DATA initData{};
					initData.sysMem = job.deformedBytes.data();
					initData.sysMemPitch = 0;
					initData.sysMemSlicePitch = 0;

					REX::W32::ID3D11Buffer* deformedVB = nullptr;
					const auto               hr = device->CreateBuffer(&newDesc, &initData, &deformedVB);
					if (hr < 0 || !deformedVB) {
						logs::warn(
							"  [HairSolver:Static] CreateBuffer failed for '{}' (hr=0x{:08X}, bytes={})",
							job.shapeName,
							static_cast<std::uint32_t>(hr),
							job.vbBytes);
						continue;
					}

					{
						std::scoped_lock lock(g_cacheMutex);
						job.origVB->AddRef();

						StaticHairVBBackup backup;
						backup.shapeName = job.shapeName;
						backup.shapeRef.reset(job.geom);
						backup.origVB = job.origVB;
						backup.deformedVB = deformedVB;
						backup.patchedTriShapes = job.triShapes;

						for (auto* td : job.triShapes) {
							if (td && td->vertexBuffer == job.origVB) {
								td->vertexBuffer = deformedVB;
								g_patchedStaticVBToActor[td] = actorID;
							}
						}

						g_actorStates[actorID].staticBackups.push_back(std::move(backup));
					}

					totalStaticPushed += job.pushedVerts;
					totalStaticEased += job.easedVerts;
					totalStaticSkullClamped += job.skullClampedVerts;
					++staticSwappedBuffers;

					if (debugLog) {
						logs::info(
							"  [HairSolver:Static] '{}': pushed {}/{} verts (eased={} skullClamped={}) | margin={:.2f} (smp={}) | maxPush={:.3f} | swapped {} partition(s) ({} bytes)",
							job.shapeName,
							job.pushedVerts,
							job.vertCount,
							job.easedVerts,
							job.skullClampedVerts,
							job.activeMargin,
							job.isSmp,
							job.maxPushDist,
							job.triShapes.size(),
							job.vbBytes);
					}
				}

				if (debugLog) {
					const auto   staticEndTime = std::chrono::steady_clock::now();
					const double staticMs = std::chrono::duration<double, std::milli>(staticEndTime - staticStartTime).count();
					logs::info(
						"  [HairSolver:Static] Summary: pushed {}/{} verts (eased={} skullClamped={}) across {} swapped VB(s) using {} thread(s) in {:.2f} ms",
						totalStaticPushed,
						totalStaticVerts,
						totalStaticEased,
						totalStaticSkullClamped,
						staticSwappedBuffers,
						threadCount,
						staticMs);
				}
			}
		}

		if (activeHoodMode) {
			ApplyHoodIndexBufferTrim(actorID, a_dynamicHairShapes, a_staticHairGeoms, origin, debugLog);
		}

		if (debugLog) {
			const auto   endTime = std::chrono::steady_clock::now();
			const double solveMs = std::chrono::duration<double, std::milli>(endTime - startTime).count();
			logs::info("  [HairSolver] Solve complete in {:.2f} ms", solveMs);
		}

		return activeHoodMode ? SolveOutcome::kAppliedHoodMode : SolveOutcome::kAppliedOpenHelmet;
	}

	void ReapplyIfOverwritten(
		const char*          a_source,
		RE::BSFaceGenNiNode* a_faceNode,
		bool                 a_checkDismember)
	{
		if (!Settings::IsEnabled() || g_activeDeformationCount.load(std::memory_order_acquire) == 0 || !a_faceNode) {
			return;
		}

		struct TriggerRecord
		{
			std::string   shapeName;
			std::uint32_t sentinelIdx{ 0 };
			std::uint32_t vertCount{ 0 };
			float         delta{ 0.0f };
		};

		const bool debugLog = Settings::IsDebugLogging();
		std::vector<TriggerRecord> triggers;
		std::uint32_t              dismemberReenabled = 0;
		std::uint32_t              unculledCount = 0;

		{
			std::shared_lock lock(g_cacheMutex);
			const auto       faceIt = g_activeFaceNodeToActor.find(a_faceNode);
			if (faceIt == g_activeFaceNodeToActor.end()) {
				return;
			}

			const auto actorIt = g_actorStates.find(faceIt->second);
			if (actorIt == g_actorStates.end()) {
				return;
			}

			for (const auto& [shapePtr, backup] : actorIt->second.dynamicBackups) {
				if (!backup.hasActiveDeformation ||
				    !backup.shapeRef ||
				    backup.shapeRef.get() != shapePtr ||
				    backup.deformedVec4.size() != backup.vertexCount ||
				    backup.sentinelIndex >= backup.vertexCount) {
					continue;
				}

				if (!IsAttachedUnderNode(a_faceNode, shapePtr)) {
					continue;
				}

				auto* shape = const_cast<RE::BSDynamicTriShape*>(shapePtr);
				if (shape->GetTrishapeRuntimeData().vertexCount != backup.vertexCount) {
					continue;
				}

				auto& dynData = shape->GetDynamicTrishapeRuntimeData();
				{
					RE::BSSpinLockGuard locker(dynData.lock);
					if (dynData.dynamicData &&
					    dynData.dynamicData == backup.dynamicDataPtr &&
					    dynData.dataSize >= backup.vertexCount * 16u) {
						const auto*         floats = static_cast<const float*>(dynData.dynamicData);
						const std::uint32_t si = backup.sentinelIndex;
						const auto&         def = backup.deformedVec4[si];

						const float dx = floats[si * 4 + 0] - def[0];
						const float dy = floats[si * 4 + 1] - def[1];
						const float dz = floats[si * 4 + 2] - def[2];
						const float distSq = dx * dx + dy * dy + dz * dz;

						if (distSq > 0.001f) {
							std::memcpy(
								dynData.dynamicData,
								backup.deformedVec4.data(),
								static_cast<std::size_t>(backup.vertexCount) * 16u);
							dynData.frameCount = 0;
							if (debugLog) {
								triggers.push_back({ backup.shapeName, si, backup.vertexCount, std::sqrt(distSq) });
							}
						}
					}
				}

				if (a_checkDismember) {
					auto* skinInst = shape->GetGeometryRuntimeData().skinInstance.get();
					auto* dismember = netimmerse_cast<RE::BSDismemberSkinInstance*>(skinInst);
					if (dismember) {
						auto& rd = dismember->GetRuntimeData();
						if (rd.partitions && rd.numPartitions > 0 && rd.numPartitions < 256) {
							for (std::int32_t i = 0; i < rd.numPartitions; ++i) {
								if (!rd.partitions[i].visible) {
									dismember->UpdateDismemberPartion(rd.partitions[i].slot, true);
									if (!rd.partitions[i].visible) {
										rd.partitions[i].visible = true;
									}
									++dismemberReenabled;
								}
							}
						}
					}

					if (shape->GetAppCulled()) {
						shape->SetAppCulled(false);
						++unculledCount;
					}
					int depth = 0;
					for (auto* p = shape->parent; p && depth < 4; p = p->parent, ++depth) {
						if (p == a_faceNode || netimmerse_cast<RE::BSFaceGenNiNode*>(p)) {
							break;
						}
						if (p->GetAppCulled()) {
							p->SetAppCulled(false);
							++unculledCount;
						}
					}
				}
			}
		}

		if (!debugLog || (triggers.empty() && dismemberReenabled == 0 && unculledCount == 0)) {
			return;
		}

		{
			std::scoped_lock logLock(g_logMutex);
			const auto       now = std::chrono::steady_clock::now();

			for (const auto& rec : triggers) {
				++g_totalSentinelTriggers;
				if (g_totalSentinelTriggers <= 5) {
					logs::info(
						"[SentinelTrigger #{}/5] hook='{}' shape='{}' sentinelIdx={} delta={:.4f} -> re-applied {} deformed verts",
						g_totalSentinelTriggers,
						a_source,
						rec.shapeName,
						rec.sentinelIdx,
						rec.delta,
						rec.vertCount);
					g_lastSummaryTime = now;
				} else {
					++g_summaryTriggerCount;
					g_lastSummaryHook = a_source;
					g_lastSummaryDelta = rec.delta;
				}
			}

			if (g_summaryTriggerCount > 0) {
				const double elapsedSec = std::chrono::duration<double>(now - g_lastSummaryTime).count();
				if (elapsedSec >= 30.0) {
					logs::info(
						"[SentinelSummary] {} overwrites caught in last {:.1f}s (total={}, lastHook='{}', lastDelta={:.4f})",
						g_summaryTriggerCount,
						elapsedSec,
						g_totalSentinelTriggers,
						g_lastSummaryHook,
						g_lastSummaryDelta);
					g_summaryTriggerCount = 0;
					g_lastSummaryTime = now;
				}
			}
		}

		if (dismemberReenabled > 0 || unculledCount > 0) {
			logs::info(
				"[SentinelUnhide] hook='{}' re-enabled dismember={} un-culled={}",
				a_source,
				dismemberReenabled,
				unculledCount);
		}
	}
}
