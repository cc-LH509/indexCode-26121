#include "eval_runner.hpp"
#include <iostream>

int main(int argc,char** argv) {
  if (argc==1 || (argc==2 && std::string(argv[1])=="--help")) {
    deli_eval::print_help(std::cout);
    return argc==1 ? 1 : 0;
  }
  try {
    const auto config=deli_eval::parse_config(std::vector<std::string>(argv+1,argv+argc));
    const auto result=deli_eval::run(config,std::cout);
    return result.missing_ids || result.extra_ids ? 3 : 0;
  } catch (const std::exception& error) {
    std::cerr << "deli_bench: " << error.what() << '\n';
    return 1;
  }
}
