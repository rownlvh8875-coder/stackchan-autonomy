// SPDX-License-Identifier: MIT
// Reads raw YUYV from stdin and writes a JPEG to stdout. The Python side decodes it.
#include "jpeg_encoder.hpp"

#undef NDEBUG
#include <cassert>
#include <cstdlib>
#include <iostream>
#include <iterator>

using namespace stackchan::standalone;

int main(int argc, char** argv) {
  assert(argc == 4);
  const std::vector<uint8_t> raw{std::istreambuf_iterator<char>(std::cin), {}};
  const auto width = static_cast<unsigned>(std::atoi(argv[1])), height = static_cast<unsigned>(std::atoi(argv[2]));
  const auto jpeg = encode_jpeg(raw, width, height, static_cast<unsigned>(std::atoi(argv[3])));
  assert(!jpeg.empty());
  assert(encode_jpeg(raw, width + 8, height, 60).empty() && encode_jpeg(raw, width, height + 8, 60).empty());
  assert(encode_jpeg(raw, 0, 0, 60).empty() && encode_jpeg(raw, width, height, 0).empty());
  std::cout.write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
}
