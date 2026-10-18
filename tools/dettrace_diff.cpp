#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
  if (argc > 1 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) {
    std::printf("dettrace_diff: divergence analysis is implemented in Step 3.\n");
    return 0;
  }
  std::printf("dettrace_diff: not implemented yet\n");
  return 0;
}
