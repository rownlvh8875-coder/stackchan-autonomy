// SPDX-License-Identifier: MIT
#include "lan_diag.hpp"

#include <cassert>

using namespace stackchan::standalone::lan;

int main() {
  constexpr uint32_t device = 0xc0a80111, laptop = 0xc0a80122, mask = 0xffffff00;
  assert(neighbor(laptop, device, mask));
  assert(!neighbor(device, device, mask));
  assert(!neighbor(0xc0a801ff, device, mask));
  assert(!neighbor(0xc0a80100, device, mask));
  assert(!neighbor(0xc0a80222, device, mask));
  assert(!neighbor(0x08080808, device, 0));
  assert(!neighbor(0x08080808, 0x08080809, mask));
  Gate gate;
  std::array<uint8_t, body> plain{0,0,0,100,192,168,1,34,1,1};
  std::array<uint8_t, nonce_size> iv{1};
  assert(!gate.accept(plain, iv, laptop, 258, 100, 1000));
  assert(!gate.accept(plain, iv, device, 257, 100, 1000));
  assert(!gate.accept(plain, iv, laptop, 257, 113, 1000));
  assert(!gate.accept(plain, iv, laptop, 257, 87, 1000));
  assert(gate.accept(plain, iv, laptop, 257, 100, 1000));
  assert(!gate.accept(plain, iv, laptop, 257, 101, 2000));
  for (unsigned i=2;i<=100;++i) {
    iv[0]=i;
    assert(!gate.accept(plain, iv, laptop, 257, 101, 1000+(i-1)*250-1));
    assert(gate.accept(plain, iv, laptop, 257, 101, 1000+(i-1)*250));
  }
  iv[0]=1;
  assert(!gate.accept(plain, iv, laptop, 257, 111, 27000));
}
