#pragma once

struct MmlHost;
struct MmlMod;
struct MmlSideHost;
struct MmlSideMod;

namespace antialiasing {
int LoadFsr(const MmlHost *, MmlMod *);
void ConfigureFsr(unsigned quality);
void UnloadFsr();
int LoadFsrSide(const MmlSideHost *, MmlSideMod *);
void UnloadFsrSide();

int LoadDlss(const MmlHost *, MmlMod *);
void ConfigureDlss(bool selected, unsigned quality);
void UnloadDlss();
int LoadDlssSide(const MmlSideHost *, MmlSideMod *);
void UnloadDlssSide();
}
