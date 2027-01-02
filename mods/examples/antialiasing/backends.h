#pragma once
#include "selection.h"

struct MmlHost;
struct MmlMod;
struct MmlSideHost;
struct MmlSideMod;

namespace antialiasing {
int LoadFsr(const MmlHost *, MmlMod *);
void ConfigureFsr(unsigned quality);
Availability FsrStatus();
void UnloadFsr();
int LoadFsrSide(const MmlSideHost *, MmlSideMod *);
void UnloadFsrSide();

int LoadDlss(const MmlHost *, MmlMod *);
bool ConfigureDlss(bool selected, unsigned quality);
Availability DlssStatus();
void UnloadDlss();
int LoadDlssSide(const MmlSideHost *, MmlSideMod *);
void UnloadDlssSide();
}
