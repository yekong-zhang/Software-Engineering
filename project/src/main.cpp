#include <exception>
#include <iostream>

#include "evently/application.hpp"

int main(int argc, char** argv) {
  try {
    return evently::runCli(argc, argv);
  } catch (const evently::Error& error) {
    std::cerr << evently::Json{{"error", error.code()}, {"message", error.what()}}.dump(2) << '\n';
    return 2;
  } catch (const nlohmann::json::exception& error) {
    std::cerr << evently::Json{{"error", "INVALID_JSON"}, {"message", error.what()}}.dump(2)
              << '\n';
    return 2;
  } catch (const std::exception& error) {
    std::cerr << evently::Json{{"error", "SYSTEM_ERROR"}, {"message", error.what()}}.dump(2)
              << '\n';
    return 1;
  }
}
