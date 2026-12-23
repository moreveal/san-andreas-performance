#pragma once

namespace sap_benchmark
{
// Experimental R3 input capture. Independent of SAP's enabled switch.
void CaptureGameInputs(unsigned gameFrame, float timeStep) noexcept;
}
