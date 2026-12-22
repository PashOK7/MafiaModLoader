#pragma once
#include <cstddef>
namespace host {
bool ScopeLensBind(void *texture, void *next, void *reticle, size_t vertices);
bool ScopeLensReady();
}
