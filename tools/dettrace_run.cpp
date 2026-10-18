#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
  if (argc > 1 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) {
    std::printf("dettrace_run: graph execution is implemented in Step 2.\n");
    return 0;
  }
  std::printf("dettrace_run: not implemented yet\n");
  return 0;
}
