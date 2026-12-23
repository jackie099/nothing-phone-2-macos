// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Arm IHI 0062D.c, SMMU_CR0, p. 9-197. MemAttr [19:16] resets UNKNOWN.
// MTCFG [20] must stay clear, so bypass uses the default attributes.
// Ignore only this inactive field at handoff. Never change global CR0.
namespace PongSmmu {
constexpr unsigned ControlMask = ~(0xfu << 16);
constexpr unsigned Handoff = 0x200406u;
static_assert((ControlMask & (1u << 20)) && !(Handoff & (1u << 20)));
}
