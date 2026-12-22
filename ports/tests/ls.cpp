// Second importer, independently checked by the file-service fixture.
#include "file_reader.h"
extern "C" __declspec(dllexport) char lsByte(const char *name) { return firstByte(name); }
