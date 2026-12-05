// SPDX-License-Identifier: GPL-3.0-or-later
// Compatibility addition for Dynamic Helmet Hair, upstream copyright hasaryo.
#pragma once
namespace DynamicHelmetHair::Compatibility {
// Missing/streaming models are unknown, not a transmog mismatch. Any positively
// identified foreign addon with a model under this owner's identity is unsafe.
template<class Objects, class Owner, class OwnsAddon>
bool AppearanceReplaced(const Objects& objects, const Owner* owner, OwnsAddon ownsAddon) {
    if (!owner) return false;
    for (const auto& object : objects) {
        if (object.item == owner && object.partClone && object.addon && !ownsAddon(object.addon)) return true;
    }
    return false;
}
}
