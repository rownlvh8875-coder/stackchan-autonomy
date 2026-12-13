// Cross-language SCPS framing bytes: C++ codec emits deterministic hex only.
// No USB device, crypto key, microphone or secret data is ever used.
#include "scps_usb_wire.hpp"
#include "head_terminal_report.hpp"
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <vector>
using namespace stackchan::standalone::scpswire;

static void emit(Op op, const std::vector<uint8_t>& payload) {
  const auto packet=encode(op,payload);
  if(!packet) std::abort();
  for(const uint8_t b : *packet) std::printf("%02x",static_cast<unsigned>(b));
  std::printf("\n");
}
int main() {
  std::vector<uint8_t> hello(86);
  for(size_t i=0;i<hello.size();++i)hello[i]=static_cast<uint8_t>(i);
  std::vector<uint8_t> sealed(35);
  for(size_t i=0;i<sealed.size();++i)
    sealed[i]=static_cast<uint8_t>(0x90U+i);
  emit(Op::device_hello,hello);
  emit(Op::pc_hello,hello);
  emit(Op::sealed_credentials,sealed);
  emit(Op::completed,{});
  emit(Op::stop,{});
  emit(Op::local_setup_fault,{static_cast<uint8_t>(SetupFailure::sensor_read)});
  using namespace stackchan::standalone;
  const auto report = [](auto code, HeadInitEvidence evidence) {
    const auto packet = terminal_head_fault(code, evidence);
    if (!packet) std::abort();
    for (const auto byte : *packet) std::printf("%02x", unsigned(byte));
    std::printf("\n");
  };
  HeadInitEvidence ready{10, HeadInitOutcome::ready, {}, true, {5, 7}};
  report(SetupFailure::head_input, ready);
  ready.control_reads.settled_0x09.reset();
  report(SetupFailure::head_input, ready);
  report(SetupFailure::head_init_config,
         {8, HeadInitOutcome::config_failed,
          {HeadInitConfigPhase::initial_mode, HeadInitConfigIssue::mismatch, 9}, true, {0, {}}});
  if (terminal_head_fault(SetupFailure::owner_storage, ready) ||
      terminal_head_fault(SetupFailure::head_init_config, ready)) std::abort();
  ready.released = false;
  if (terminal_head_fault(SetupFailure::head_input, ready)) std::abort();
}
