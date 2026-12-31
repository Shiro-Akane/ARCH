/** Linked only for a selected SRHD CUDA implementation. No toolkit headers
 * or device memory owners enter the CPU dispatcher.
 */
#pragma once
#include <memory>
#include "driver/srhd/Executor.h"

namespace arch::srhd {
std::unique_ptr<Executor> make_device_executor(const SimConfig&, const Material&, SrState, int device);
} // namespace arch::srhd
