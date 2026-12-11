// SPDX-License-Identifier: GPL-3.0-or-later
//
// D3D12 input layouts to Vulkan vertex input (vertex_input.hpp).

#include "larpvk/translate/vertex_input.hpp"

#include "larpvk/translate/format.hpp"

#include <algorithm>
#include <cctype>
#include <map>

namespace larpvk::translate {

namespace {

bool same_semantic(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
               return std::toupper(static_cast<unsigned char>(x)) == std::toupper(static_cast<unsigned char>(y));
           });
}

VertexInput failed(std::string why) {
    VertexInput v;
    v.error = std::move(why);
    return v;
}

} // namespace

VertexInput vertex_input(const std::vector<InputElement>& layout, const std::vector<ProgramInput>& inputs) {
    // Each element's offset: kAppendAligned is the end of the slot's
    // previous element, in declaration order (read by the program or not).
    std::vector<uint32_t> offsets(layout.size());
    std::map<uint32_t, uint32_t> end; // slot -> end of its last element
    for (size_t i = 0; i < layout.size(); ++i) {
        const InputElement& e = layout[i];
        const Format f = format(e.format);
        if (f.vk == VK_FORMAT_UNDEFINED || f.block != 1 || f.bytes == 0)
            return failed("element " + e.semantic + std::to_string(e.semantic_index) + ": format " +
                          std::to_string(e.format) + " is not a vertex format");
        offsets[i] = e.offset == kAppendAligned ? end[e.slot] : e.offset;
        end[e.slot] = offsets[i] + f.bytes;
    }
    VertexInput v;
    std::map<uint32_t, const InputElement*> slots; // slot -> first element read from it
    for (const ProgramInput& in : inputs) {
        if (in.semantic.size() >= 3 && same_semantic(in.semantic.substr(0, 3), "SV_")) continue;
        size_t i = 0;
        while (i < layout.size() && !(same_semantic(layout[i].semantic, in.semantic) &&
                                       layout[i].semantic_index == in.semantic_index))
            ++i;
        if (i == layout.size())
            return failed("the program reads " + in.semantic + std::to_string(in.semantic_index) +
                          ", which the layout does not have");
        const InputElement& e = layout[i];
        const auto [it, fresh] = slots.emplace(e.slot, &e);
        if (!fresh && (it->second->per_instance != e.per_instance ||
                       (e.per_instance && it->second->step_rate != e.step_rate)))
            return failed("slot " + std::to_string(e.slot) + " mixes per-vertex and per-instance elements");
        v.attributes.push_back({in.location, e.slot, format(e.format).vk, offsets[i]});
    }
    for (const auto& [slot, e] : slots) {
        v.bindings.push_back({slot, 0, e->per_instance ? VK_VERTEX_INPUT_RATE_INSTANCE : VK_VERTEX_INPUT_RATE_VERTEX});
        if (e->per_instance && e->step_rate != 1) v.divisors.push_back({slot, e->step_rate});
    }
    std::sort(v.attributes.begin(), v.attributes.end(),
              [](const auto& a, const auto& b) { return a.location < b.location; });
    return v;
}

} // namespace larpvk::translate
