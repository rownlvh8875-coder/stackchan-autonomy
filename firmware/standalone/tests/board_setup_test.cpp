#include "board_setup.hpp"
#include <cassert>
#include <map>
#include <vector>

using namespace stackchan::standalone;

struct Board {
  std::map<std::pair<BoardChip, uint8_t>, uint8_t> regs;
  std::vector<uint8_t> writes; // register numbers
  int fail_write = -1;
  bool stuck = false;
  unsigned waited = 0;
  BoardSetupBefore before{};
  bool run() {
    return apply_board_settings(
        [&](BoardChip c, uint8_t r, uint8_t& v) { v = regs.at({c, r}); return true; },
        [&](BoardChip c, uint8_t r, uint8_t v) {
          // Never raise a level or a switch before what it depends on.
          if (c == BoardChip::expander && (r == 0x02 || r == 0x03)) {
            assert((regs.at({c, 0x05}) == 0x0c && regs.at({c, 0x04}) == 0x18));
            assert((regs.at({c, 0x11}) & 0x10) != 0);
          }
          if (c == BoardChip::pmic && r == 0x90) assert((regs.at({c, 0x94}) == 0x1c));
          if (int(writes.size()) == fail_write) return false;
          writes.push_back(r);
          if (!stuck) regs[{c, r}] = v;
          return true;
        },
        [&](unsigned ms) { waited += ms; }, before);
  }
};

Board november() {
  Board b;
  for (const auto& s : kBoardSettings) b.regs[{s.chip, s.reg}] = s.value;
  b.regs[{BoardChip::pmic, 0x90}] = 0xbf;
  b.regs[{BoardChip::expander, 0x02}] = 0x07;
  return b;
}

int main() {
  auto same = november();
  assert(same.run() && same.writes.empty() && same.waited == 0);

  Board cold;
  for (const auto& s : kBoardSettings) cold.regs[{s.chip, s.reg}] = 0;
  cold.regs[{BoardChip::pmic, 0x90}] = 0x83;
  cold.regs[{BoardChip::expander, 0x11}] = 0x03;
  assert(cold.run() && cold.waited >= 305);
  assert((cold.regs[{BoardChip::pmic, 0x90}] == 0xbf)); // backlight bit kept
  assert((cold.regs[{BoardChip::expander, 0x11}] == 0x13));
  assert((cold.regs[{BoardChip::expander, 0x02}] == 0x03)); // amplifier still in reset
  assert((cold.regs[{BoardChip::expander, 0x03}] == 0x83));
  assert(cold.before[3] == 0x83 && cold.before[9] == 0x03);

  auto partial = november();
  partial.regs[{BoardChip::expander, 0x03}] = 0x03;
  assert(partial.run() && partial.writes == std::vector<uint8_t>{0x03} && partial.waited == 0);

  auto stuck = november();
  stuck.regs[{BoardChip::expander, 0x03}] = 0x03;
  stuck.stuck = true;
  assert(!stuck.run() && stuck.writes.size() == 1);

  auto broken = november();
  broken.regs[{BoardChip::pmic, 0x30}] = 0;
  broken.fail_write = 0;
  assert(!broken.run() && broken.writes.empty());
}
