// SPDX-License-Identifier: MIT
#include "lan_update.hpp"
#include <cassert>
#include <array>

using namespace stackchan::standalone::lan::update;
int main() {
  static_assert(slot_ok(0,0x20000,slot_bytes) && slot_ok(1,0x510000,slot_bytes));
  static_assert(!slot_ok(2,0x510000,slot_bytes) && !slot_ok(1,0x20000,slot_bytes));
  static_assert(!slot_ok(0,0x20000,slot_bytes+1));
  static_assert(address(1)+max_image == 0x9ff000);
  std::array<uint8_t,header_bytes> h{};
  auto put=[&](unsigned offset,uint32_t n) {
    for (int i=3; i>=0; --i,n>>=8) h[offset+i]=uint8_t(n);
  };
  std::memcpy(h.data(),"JOT1",4);
  put(4,123456789);
  h[8]='I';
  std::memcpy(h.data()+9,"aaaaaaaabbbb111122223333",24);
  put(33,sector);
  h[37]=42;
  Request r;
  auto valid = [&] { return r.parse(h,"aaaaaaaabbbb",123456789); };
  assert(valid());
  assert(!r.parse(h,"aa00aaaabbbb",123456789));
  assert(!r.parse(h,"aaaaaaaabbbb",123456789+13));
  assert(!r.parse(std::span(h).first(69),"aaaaaaaabbbb",123456789));
  for (auto n : {0U,sector-1,sector+1,max_image+16,slot_bytes}) {
    put(33,n);
    assert(!valid());
  }
  put(33,max_image);
  assert(valid());
  std::array<uint8_t,sector> b{};
  b[0]=0xe9; b[1]=4; b[12]=9; b[23]=1;
  b[32]=0x32; b[33]=0x54; b[34]=0xcd; b[35]=0xab;
  std::memcpy(b.data()+48,"111122223333",12);
  std::memcpy(b.data()+80,"k151_conversation_review",24);
  assert(r.first_block(b));
  for (unsigned i : {0,12,23,32,48,60,80}) {
    b[i]^=1; assert(!r.first_block(b)); b[i]^=1;
  }
  std::copy_n(h.data()+9,12,h.data()+21);
  assert(!valid());
  h[8]='C';
  assert(!valid());
  put(33,0);
  h[37]=0;
  assert(valid());
  h[8]='S'; assert(valid());
  h[8]='X'; assert(!valid());
}
