#pragma once
#include "mml/mml.h"
#include <memory>
#include <string>
#include <vector>

namespace compat32 {
struct Instance;
using Worker = std::shared_ptr<Instance>;
bool isWin32(const std::string &path, bool dll = true);
bool available();
std::vector<std::string> surface(const MmlHost &api);
bool start(Worker &worker, const MmlHost &api, MmlMod *owner, const std::string &path, std::string *error);
bool poll(const Worker &worker, std::string *error);
void stop(const Worker &worker, bool faulted);
void retire(const Worker &worker, const MmlEvent &ev);
void released(void *object);
uint32_t pid(const Worker &worker);
uint64_t entries(const Worker &worker);
uint64_t requests(const Worker &worker);
} // namespace compat32
