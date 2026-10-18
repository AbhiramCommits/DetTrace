#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
  if (argc > 1 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) {
    std::printf("dettrace_eval: fault-injection evaluation is implemented in Step 5.\n");
    return 0;
  }
  std::printf("dettrace_eval: use scripts/eval.py (implemented in Step 5)\n");
  return 0;
}
